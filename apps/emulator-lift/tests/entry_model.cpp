// emulator-lift · C1 目标入口模型的 pure 契约守卫 `lift-entry-model`（IR 形状）
//
// ★ 判据（红了意味着什么）：
//   ① 唯一 policy（`src/gen/lift_entry_policy.h`）的 4 个 U 例外 root / kind 漂移；
//   ② 普通 D root 被误判成 U 例外，或 U root 被判成普通 D；0x4BB51C 不是 root；
//   ③ 目标符号面（`lift_d_` / `u_`）与 `genFunctionName` 漂移；
//   ④ **入口表行 / `@lookup_entry` 的唯一来源**：D 分量只有 root 一行（表 `@lift_d_`，lookup kind0
//      `@g_`），U 例外每个 entry 一行（表 / lookup 都是 `@u_`，kind1）；非 root entry **0 行**；
//   ⑤ D host entry `@lift_d_<root>` 的 `%ea != root` ⇒ `@lift_entry_miss` 点名 + `-2`；status 四支
//      （0 / HANDOFF / BAIL 用 `status & 0x7fffffff` / halt）都在；⛔ 无 `@lift_enter` / `@lookup_entry`；
//   ⑥ D 控制流内化：静态外部非 root / dropped ⇒ `@lift_entry_miss` 停站点（生成期不 fail）；
//      call resume 外部非 root ⇒ 停站点；动态 call/jmp 走 stub → lookup → kind0/kind1/miss ladder；
//      mixed 跳表保留 local case switch + default ladder；
//   ⑦ U 例外 U 体存在（`@u_<root>`），普通 D 分量无 U 体；U→D 走 `@lift_d_`；D→U 走 `@u_`；
//      生成物里无 `@lift_cc_` / `@lift_old_` / `@lift_enter`；
//   ⑧ 合成 D→U→D 的 D 调用点有 BAIL 匹配（`& 0x7fffffff` == ret）；U 体调 D root 发 `@lift_d_`。
// ⛔ 不读生成物 / 资产：只 include generator 公共 API；缺资产不适用、不 skip。
// ⛔ 本测试只证明 IR 形状；运行期 ABI 语义在 `lift-entry-abi`（链接 amayui-runtime）。
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "core/insn.h"
#include "core/seh.h"
#include "gen/lift_entry_policy.h"
#include "gen/lift_gen_emit.h"

namespace {

using lift::Insn;
using lift::Op;
using lift::OpKind;
using lift::Reg;
using lift::aot::AotEntryRow;
using lift::aot::GenBlock;
using lift::aot::GenClosureStats;
using lift::aot::GenComponent;
using lift::aot::GenEmitStats;
using lift::aot::GenIrTarget;
using lift::aot::GenStructure;
using lift::aot::GenUnsupported;

Insn mkInsn(std::uint32_t ea, std::uint8_t len, Op op) {
    Insn in{};
    in.ea = ea;
    in.length = len;
    in.op = op;
    in.mnemonic = "synthetic";
    return in;
}

std::uint32_t rel32(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    const std::int64_t rel = static_cast<std::int64_t>(target) -
                             (static_cast<std::int64_t>(ea) + static_cast<std::int64_t>(len));
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(rel));
}

Insn mkCallRel(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, len, target);
    return in;
}

Insn mkJmpRel(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    Insn in = mkInsn(ea, len, Op::Jmp);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, len, target);
    return in;
}

Insn mkCallReg(std::uint32_t ea, std::uint8_t len, Reg r) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].size = 4;
    in.ops[0].reg = r;
    return in;
}

Insn mkJmpReg(std::uint32_t ea, std::uint8_t len, Reg r) {
    Insn in = mkInsn(ea, len, Op::Jmp);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].size = 4;
    in.ops[0].reg = r;
    return in;
}

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

void putBlock(GenComponent* c, std::uint32_t ea, Insn term) {
    GenBlock b;
    b.ea = ea;
    b.terminated = true;
    b.insns.push_back(term);
    c->blocks.emplace(ea, std::move(b));
}

GenComponent mkComp(std::uint32_t root, std::vector<std::uint32_t> entries) {
    GenComponent c;
    c.root = root;
    c.entries = std::move(entries);
    return c;
}

std::string dec(std::uint32_t v) { return std::to_string(static_cast<std::int32_t>(v)); }

bool has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::string trimLine(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    return s;
}

std::string functionBody(const std::string& ir, const std::string& name) {
    const std::string def = "define i32 @" + name + "(";
    const std::size_t at = ir.find(def);
    if (at == std::string::npos) return std::string();
    const std::size_t end = ir.find("\n}", at);
    if (end == std::string::npos) return ir.substr(at);
    return ir.substr(at, end - at + 2);
}

struct EmitResult {
    bool ok = false;
    std::string ir;
    GenEmitStats stats;
    std::vector<GenUnsupported> unsupported;
};

EmitResult emitTarget(const std::vector<GenComponent>& comps, const GenStructure& structure,
                      const std::set<std::uint32_t>& dropped) {
    EmitResult r;
    std::set<std::uint32_t> entries;
    for (const GenComponent& c : comps) entries.insert(c.entries.begin(), c.entries.end());
    entries.insert(dropped.begin(), dropped.end());
    GenIrTarget target;
    target.proto_dabi_target_mode = true;
    r.ok = lift::aot::emitModule(comps, entries, dropped, GenClosureStats{}, structure, &r.ir,
                                 &r.stats, &r.unsupported, target);
    return r;
}

GenStructure baseStructure() {
    GenStructure s;
    s.enabled = true;
    s.shim_begin = 0x7FFE0000u;
    s.shim_end = 0x7FFE8000u;
    return s;
}

}  // namespace

int main() {
    using namespace lift_test;
    using lift::aot::UExceptionKind;

    g_current_case = "lift-entry-model";

    struct ExpectRoot {
        std::uint32_t root;
        UExceptionKind kind;
        const char* tag;
    };
    const ExpectRoot expected[] = {
        {0x0041389Au, UExceptionKind::Seh, "U-seh"},
        {0x00513B90u, UExceptionKind::Seh, "U-seh"},
        {0x004BA6B0u, UExceptionKind::Hook, "U-hook"},
        {0x004BA890u, UExceptionKind::Hook, "U-hook"},
    };
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sizeof(expected) / sizeof(expected[0])), 4);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::aot::kUExceptionCount), 4);

    for (const ExpectRoot& e : expected) {
        LIFT_CHECK(lift::aot::isUExceptionRoot(e.root));
        LIFT_CHECK(lift::aot::uExceptionKind(e.root) == e.kind);
        LIFT_CHECK(std::string(lift::aot::uExceptionTag(lift::aot::uExceptionKind(e.root))) == e.tag);
        LIFT_CHECK(std::string(lift::aot::entryNamePrefix(e.root)) == lift::aot::kUEntryPrefix);
        LIFT_CHECK(std::string(lift::aot::entryNamePrefix(e.root)) == "u_");
    }
    const std::set<std::uint32_t>& roots = lift::aot::uExceptionRoots();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(roots.size()), 4);
    for (const std::uint32_t r : roots) LIFT_CHECK(lift::aot::isUExceptionRoot(r));
    for (const ExpectRoot& e : expected) LIFT_CHECK(roots.count(e.root) == 1);

    LIFT_CHECK(!lift::aot::isUExceptionRoot(0x00401000u));
    LIFT_CHECK(lift::aot::uExceptionKind(0x00401000u) == UExceptionKind::None);
    LIFT_CHECK(std::string(lift::aot::entryNamePrefix(0x00401000u)) == "lift_d_");
    LIFT_CHECK(!lift::aot::isUExceptionRoot(0x004BB51Cu));
    LIFT_CHECK(!lift::aot::isInUExceptionComponent(0x004BB51Cu));

    const std::vector<std::uint32_t> u_entries = {0x004BA890u, 0x004BAA33u, 0x004BB51Cu};
    const std::vector<std::uint32_t> d_entries = {0x00401000u, 0x00401010u};
    LIFT_CHECK(lift::aot::isUExceptionEntry(0x004BB51Cu, 0x004BA890u, u_entries));
    LIFT_CHECK(lift::aot::isUExceptionEntry(0x004BA890u, 0x004BA890u, u_entries));
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x00401000u, 0x004BA890u, u_entries));
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x00401000u, 0x00401000u, d_entries));
    LIFT_CHECK(!lift::aot::isUExceptionEntry(0x004BB51Cu, 0x004BA890u, d_entries));

    // 目标符号面（C1b-2+3 起 `genFunctionName` 也走 policy）。
    LIFT_CHECK(lift::aot::genHostDEntryName(0x00401000u) == "lift_d_401000");
    LIFT_CHECK(lift::aot::genUEntryName(0x004BA890u) == "u_4BA890");
    LIFT_CHECK(lift::aot::entryNameFor(0x00401000u) == "lift_d_401000");
    LIFT_CHECK(lift::aot::entryNameFor(0x004BA890u) == "u_4BA890");
    LIFT_CHECK(lift::aot::genFunctionName(0x00401000u) == "lift_d_401000");
    LIFT_CHECK(lift::aot::genFunctionName(0x004BA890u) == "u_4BA890");

    // =====================================================================================
    // ① 行集合 + host entry 四支 + lookup kind0/kind1 + U 体/无 U 体
    // =====================================================================================
    {
        g_current_case = "lift-entry-model/rows-host-entry-lookup";
        std::vector<GenComponent> comps;
        GenComponent d = mkComp(0x401000u, {0x401000u, 0x401010u});
        putBlock(&d, 0x401000u, mkJmpRel(0x401000u, 5, 0x401010u));
        putBlock(&d, 0x401010u, mkRet(0x401010u));
        comps.push_back(std::move(d));
        GenComponent u = mkComp(0x41389Au, {0x41389Au, 0x41389Bu, 0x41389Cu});
        putBlock(&u, 0x41389Au, mkRet(0x41389Au));
        putBlock(&u, 0x41389Bu, mkRet(0x41389Bu));
        putBlock(&u, 0x41389Cu, mkRet(0x41389Cu));
        comps.push_back(std::move(u));

        const std::vector<AotEntryRow> rows = lift::aot::buildAotEntryRows(comps);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rows.size()), 4);
        bool saw_d = false, saw_u = false;
        for (const AotEntryRow& row : rows) {
            if (row.ea == 0x401000u) {
                saw_d = true;
                LIFT_CHECK(!row.u_exception);
                LIFT_CHECK(row.owner_root == 0x401000u);
                LIFT_CHECK(lift::aot::aotTableEntryFunctionName(row) == "lift_d_401000");
                LIFT_CHECK(lift::aot::aotLookupEntryFunctionName(row) == "g_401000");
            } else if (row.ea == 0x41389Bu) {
                saw_u = true;
                LIFT_CHECK(row.u_exception);
                LIFT_CHECK(row.owner_root == 0x41389Au);
                LIFT_CHECK(lift::aot::aotTableEntryFunctionName(row) == "u_41389A");
                LIFT_CHECK(lift::aot::aotLookupEntryFunctionName(row) == "u_41389A");
            } else if (row.ea == 0x401010u) {
                LIFT_CHECK(false);
            }
        }
        LIFT_CHECK(saw_d);
        LIFT_CHECK(saw_u);
        for (const AotEntryRow& row : rows) {
            if (row.owner_root == 0x41389Au) LIFT_CHECK(row.u_exception);
        }

        const EmitResult r = emitTarget(comps, baseStructure(), {});
        LIFT_CHECK(r.ok);
        LIFT_CHECK(r.unsupported.empty());
        const std::string& ir = r.ir;
        LIFT_CHECK(has(ir, "define i32 @lift_d_401000(ptr %cpu, ptr %mem, i32 %ea)"));
        LIFT_CHECK(has(ir, "define i32 @u_41389A(ptr %cpu, ptr %mem, i32 %ea)"));
        LIFT_CHECK(!has(ir, "define i32 @lift_d_41389A"));
        LIFT_CHECK(!has(ir, "define i32 @u_401000"));
        LIFT_CHECK(!has(ir, "@lift_cc_"));
        LIFT_CHECK(!has(ir, "@lift_old_"));
        LIFT_CHECK(!has(ir, "@lift_enter"));
        // lookup：D root kind0 / @g_；U entries kind1 / @u_；D 非 root 无 case。
        LIFT_CHECK(has(ir, "i32 4198400, label %le_hit_401000\n"));
        LIFT_CHECK(has(ir, "i32 4274330, label %le_hit_41389A\n"));
        LIFT_CHECK(has(ir, "i32 4274331, label %le_hit_41389B\n"));
        LIFT_CHECK(has(ir, "i32 4274332, label %le_hit_41389C\n"));
        LIFT_CHECK(!has(ir, "le_hit_401010"));
        LIFT_CHECK(has(ir, "ret %LiftEntry { i32 0, ptr @g_401000 }"));
        LIFT_CHECK(has(ir, "ret %LiftEntry { i32 1, ptr @u_41389A }"));
        // host entry：%ea != root 点名；直调 @g_；四支状态映射。
        const std::string host = functionBody(ir, "lift_d_401000");
        LIFT_CHECK(!host.empty());
        LIFT_CHECK(has(host, "icmp eq i32 %ea, 4198400"));
        LIFT_CHECK(has(host, "call %GuestRet @lift_entry_miss(ptr "));
        LIFT_CHECK(has(host, ", i32 %ea, i32 3)"));
        LIFT_CHECK(has(host, "ret i32 -2"));
        LIFT_CHECK(has(host, "call %GuestRet @g_401000(ptr "));
        LIFT_CHECK(has(host, ", 1073741824"));   // HANDOFF 分支
        LIFT_CHECK(has(host, "icmp slt i32 "));   // BAIL 分支
        LIFT_CHECK(has(host, ", 2147483647"));    // BAIL = status & 0x7fffffff
        LIFT_CHECK(has(host, "icmp eq i32 "));    // status 0 分支
        LIFT_CHECK(!has(host, "@lookup_entry"));
        LIFT_CHECK(!has(host, "@lift_enter"));
        // 只有 D 分量有 support；U 体不带 %g_ 类型定义。
        LIFT_CHECK(has(ir, "%g_401000_in = type"));
        LIFT_CHECK(!has(ir, "%g_41389A_in = type"));
        // sync 回调入口仍只看 kind0（U 例外 callee ⇒ sync_not_dabi）。
        LIFT_CHECK(has(ir, "call void @lift_proto_sync_not_dabi(ptr %host, i32 %callee)"));
    }

    // =====================================================================================
    // ② 静态外部非 root / dropped ⇒ 生成期不 fail，停站点；不产生派发/尾转
    // =====================================================================================
    {
        g_current_case = "lift-entry-model/static-external-stop";
        std::vector<GenComponent> comps;
        GenComponent a = mkComp(0x401000u, {0x401000u});
        putBlock(&a, 0x401000u, mkJmpRel(0x401000u, 5, 0x402100u));
        comps.push_back(std::move(a));
        GenComponent b = mkComp(0x403000u, {0x403000u, 0x402100u});
        putBlock(&b, 0x403000u, mkRet(0x403000u));
        putBlock(&b, 0x402100u, mkRet(0x402100u));
        comps.push_back(std::move(b));
        GenComponent c = mkComp(0x401100u, {0x401100u});
        putBlock(&c, 0x401100u, mkJmpRel(0x401100u, 5, 0x402200u));
        comps.push_back(std::move(c));

        const std::set<std::uint32_t> dropped = {0x402200u};
        const EmitResult r = emitTarget(comps, baseStructure(), dropped);
        LIFT_CHECK(r.ok);
        LIFT_CHECK(r.unsupported.empty());
        const std::string& ir = r.ir;
        // 0x402100 = D 非 root entry（有 owner、不在 D root 集）⇒ 停站点。
        LIFT_CHECK(has(ir, "call %GuestRet @lift_entry_miss(ptr %host, i32 4202752, i32 3)"));
        // 0x402200 = dropped（无表/无块）⇒ 停站点。
        LIFT_CHECK(has(ir, "call %GuestRet @lift_entry_miss(ptr %host, i32 4203008, i32 3)"));
        LIFT_CHECK(!has(ir, "@g_402100"));
        LIFT_CHECK(!has(ir, "@g_402200"));
        LIFT_CHECK(!has(ir, "bb_exit_402100"));
        LIFT_CHECK(!has(ir, "bb_tail_402100"));
        LIFT_CHECK(!has(ir, "bb_exit_402200"));
        LIFT_CHECK(!has(ir, "bb_tail_402200"));
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff"));
    }

    // =====================================================================================
    // ③ 静态 call resume 外部非 root ⇒ 成功臂停站点（点名 resume EA）
    // =====================================================================================
    {
        g_current_case = "lift-entry-model/call-resume-external-stop";
        std::vector<GenComponent> comps;
        GenComponent a = mkComp(0x404000u, {0x404000u});
        putBlock(&a, 0x404000u, mkCallRel(0x404000u, 5, 0x405000u));  // ret = 0x404005（无块/无 entry）
        comps.push_back(std::move(a));
        GenComponent b = mkComp(0x405000u, {0x405000u});
        putBlock(&b, 0x405000u, mkRet(0x405000u));
        comps.push_back(std::move(b));

        const EmitResult r = emitTarget(comps, baseStructure(), {});
        LIFT_CHECK(r.ok);
        LIFT_CHECK(r.unsupported.empty());
        const std::string& ir = r.ir;
        LIFT_CHECK(has(ir, "call %g_405000_out @g_405000_s(ptr %host, ptr %mem, i32 4210693, "));
        LIFT_CHECK(has(ir, "call %GuestRet @lift_entry_miss(ptr %host, i32 4210693, i32 3)"));
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff"));
    }

    // =====================================================================================
    // ④ 动态 call / jmp 的 in-frame ladder（stub → lookup → kind0/kind1/miss）
    // =====================================================================================
    {
        g_current_case = "lift-entry-model/dynamic-call-ladder";
        std::vector<GenComponent> comps;
        GenComponent a = mkComp(0x406000u, {0x406000u, 0x406002u});
        putBlock(&a, 0x406000u, mkCallReg(0x406000u, 2, Reg::EAX));
        putBlock(&a, 0x406002u, mkRet(0x406002u));
        comps.push_back(std::move(a));
        const EmitResult r = emitTarget(comps, baseStructure(), {});
        LIFT_CHECK(r.ok);
        const std::string& ir = r.ir;
        const std::size_t p_stub = ir.find("@lift_proto_in_stub_page");
        const std::size_t p_lookup = ir.find("call %LiftEntry @lookup_entry(i32 ");
        const std::size_t p_guest = ir.find("call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr ");
        LIFT_CHECK(p_stub != std::string::npos);
        LIFT_CHECK(p_lookup != std::string::npos);
        LIFT_CHECK(p_guest != std::string::npos);
        LIFT_CHECK(p_stub < p_lookup && p_lookup < p_guest);
        // 动态 call 的 resume = 调用点静态 ret（0x406002），不是 %ret_ea。
        LIFT_CHECK(has(ir, "i32 4218882)"));
        LIFT_CHECK(has(ir, ", i32 4218882)"));
        // miss：kind 2 停站点（必在 ladder 内）。
        LIFT_CHECK(has(ir, "call %GuestRet @lift_entry_miss(ptr %host, i32 "));
        LIFT_CHECK(has(ir, ", i32 2)"));
        LIFT_CHECK(has(ir, "icmp eq i32 "));
        LIFT_CHECK(has(ir, "i32 1073741824, i32 "));  // next 编码的 HANDOFF
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff"));
        // SEH 哨兵必须显式比较（正数哨兵不是“负数包含 SEH”）。
        LIFT_CHECK(has(ir, std::to_string(lift::kSehDispatchEa)));
    }

    {
        g_current_case = "lift-entry-model/dynamic-jmp-ladder";
        std::vector<GenComponent> comps;
        GenComponent a = mkComp(0x407000u, {0x407000u});
        putBlock(&a, 0x407000u, mkJmpReg(0x407000u, 2, Reg::EAX));
        comps.push_back(std::move(a));
        const EmitResult r = emitTarget(comps, baseStructure(), {});
        LIFT_CHECK(r.ok);
        const std::string& ir = r.ir;
        LIFT_CHECK(has(ir, "@lift_proto_in_stub_page"));
        LIFT_CHECK(has(ir, "call %LiftEntry @lookup_entry(i32 "));
        LIFT_CHECK(has(ir, "call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr "));
        LIFT_CHECK(has(ir, ", i32 %ret_ea)"));
        LIFT_CHECK(has(ir, "@lift_entry_miss(ptr %host, i32 "));
        LIFT_CHECK(has(ir, ", i32 2)"));
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff"));
        LIFT_CHECK(has(ir, std::to_string(lift::kSehDispatchEa)));
        // ★ M1：U 体 guest ret 不更新 cpu.eip（helper 入向也不拷 eip），而 host entry 的 status 0
        //   出口（pd_ok）返回 canonical.eip ⇒ dyn_u_* 必须把 %GuestOut 的 next 写回 %st+36。
        {
            const std::string call_needle = "call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr ";
            const std::size_t call_at = ir.find(call_needle);
            LIFT_CHECK(call_at != std::string::npos);
            const std::size_t call_line = ir.rfind('\n', call_at) + 1;
            const std::size_t call_eq = ir.find(" = ", call_line);
            LIFT_CHECK(call_eq != std::string::npos && call_eq < call_at);
            const std::string call_ssa = trimLine(ir.substr(call_line, call_eq - call_line));
            LIFT_CHECK(!call_ssa.empty() && call_ssa[0] == '%');
            const std::size_t nx_at =
                ir.find(" = extractvalue %GuestOut " + call_ssa + ", 1");
            LIFT_CHECK(nx_at != std::string::npos);
            const std::size_t nx_line = ir.rfind('\n', nx_at) + 1;
            const std::size_t nx_eq = ir.find(" = ", nx_line);
            LIFT_CHECK(nx_eq != std::string::npos && nx_eq == nx_at);
            const std::string nx_ssa = trimLine(ir.substr(nx_line, nx_eq - nx_line));
            LIFT_CHECK(!nx_ssa.empty() && nx_ssa[0] == '%');
            std::vector<std::string> eip_geps;
            const std::string gep_def = " = getelementptr i8, ptr %st, i64 36";
            for (std::size_t p = ir.find(gep_def); p != std::string::npos;
                 p = ir.find(gep_def, p + 1)) {
                const std::size_t ls = ir.rfind('\n', p) + 1;
                std::string g = trimLine(ir.substr(ls, p - ls));
                if (!g.empty() && g[0] == '%') eip_geps.push_back(std::move(g));
            }
            bool wrote_eip = false;
            for (const std::string& g : eip_geps) {
                if (has(ir, "store i32 " + nx_ssa + ", ptr " + g + ", align 4")) wrote_eip = true;
            }
            LIFT_CHECK(wrote_eip);
        }
    }

    // =====================================================================================
    // ⑤ mixed 跳表：local case switch 保留；default 走 ladder（⛔ 不再是 Dyn HANDOFF）
    // =====================================================================================
    {
        g_current_case = "lift-entry-model/mixed-jumptable";
        std::vector<GenComponent> comps;
        GenComponent a = mkComp(0x408000u, {0x408000u});
        putBlock(&a, 0x408000u, mkJmpReg(0x408000u, 2, Reg::EAX));
        putBlock(&a, 0x408100u, mkRet(0x408100u));
        comps.push_back(std::move(a));
        GenStructure s = baseStructure();
        s.jmptab_devirt[0x408000u] = {0x408100u};
        const EmitResult r = emitTarget(comps, s, {});
        LIFT_CHECK(r.ok);
        const std::string& ir = r.ir;
        LIFT_CHECK(has(ir, "switch i32 "));
        LIFT_CHECK(has(ir, "i32 4227328, label %bb_408100"));
        LIFT_CHECK(has(ir, "pd_jmptab_fb_"));
        LIFT_CHECK(has(ir, "@lift_proto_in_stub_page"));
        LIFT_CHECK(has(ir, "call %LiftEntry @lookup_entry(i32 "));
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff(ptr %host, i32 1)"));  // 无 Dyn HANDOFF
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff"));
    }

    // =====================================================================================
    // ⑥ 合成 D→U→D：D 调 U（@u_）有 BAIL 匹配；U 体调 D root 发 @lift_d_
    // =====================================================================================
    {
        g_current_case = "lift-entry-model/du-bail-u-d-call";
        std::vector<GenComponent> comps;
        GenComponent d = mkComp(0x401000u, {0x401000u, 0x401005u});
        putBlock(&d, 0x401000u, mkCallRel(0x401000u, 5, 0x41389Bu));  // rev=0x401005
        putBlock(&d, 0x401005u, mkRet(0x401005u));
        comps.push_back(std::move(d));
        GenComponent u = mkComp(0x41389Au, {0x41389Au, 0x41389Bu, 0x4138A0u});
        putBlock(&u, 0x41389Au, mkRet(0x41389Au));
        putBlock(&u, 0x41389Bu, mkCallRel(0x41389Bu, 5, 0x401000u));  // rev=0x4138A0
        putBlock(&u, 0x4138A0u, mkRet(0x4138A0u));
        comps.push_back(std::move(u));
        GenStructure s = baseStructure();
        s.structured_roots = {0x401000u, 0x41389Au};  // 让 U 体走 host call（@lift_d_）
        const EmitResult r = emitTarget(comps, s, {});
        LIFT_CHECK(r.ok);
        const std::string& ir = r.ir;
        // D→U（fn @u_41389A） + 调用点 BAIL 匹配（status & 0x7fffffff == ret 0x401005）。
        LIFT_CHECK(has(ir, "call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @u_41389A, i32 4274331, i32 4198405)"));
        LIFT_CHECK(has(ir, ", 2147483647"));
        LIFT_CHECK(has(ir, "i32 4198405"));
        // U→D：U 体直接调 D host entry @lift_d_（⛔ 不是 @lift_old_ / @lift_cc_）。
        LIFT_CHECK(has(ir, "call i32 @lift_d_401000(ptr %cpu, ptr %mem, i32 4198400)"));
        LIFT_CHECK(!has(ir, "@lift_old_"));
        LIFT_CHECK(!has(ir, "@lift_cc_"));
    }

    return finish("lift-entry-model");
}
