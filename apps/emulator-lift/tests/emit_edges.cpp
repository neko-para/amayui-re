// emulator-lift · **发射形状守卫**：同分量边直连（D1）+ 目标 D 体的跨分量出口分类
//
// ★ 判据（红了意味着什么）：`emitModule`（目标模式）对合成图吐出的 IR 文本里：
//   ① 同分量本地 jcc/jmp 目标 ⇒ `br label %bb_<EA>`（D1）；**这一条也是既有 mutation
//      `lift-emit-edges`（删 `FnEmit::labelFor` 的 localBlockEdge 分支）的守卫面**；
//   ② 跨分量目标按 C1b 目标入口模型分类：
//        · D root ⇒ 同帧真转移 `@g_<target>_s`（`bb_tail_`；不查表、不 HANDOFF）；
//        · host hook（显式边界）⇒ HANDOFF Hook（`bb_exit_`）；
//        · dropped / 外部非 root（没有表行）⇒ `@lift_entry_miss` 停站点（`bb_stop_`）；
//   ③ 生成物无 `@lift_cc_` / `@lift_old_` / `@lift_enter`，D host entry 是 `@lift_d_<root>`。
// ★ 合成 `GenComponent`（不读 PE / `.lst` / clang）：毫秒级，缺资产照跑。
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gen/lift_gen_emit.h"
#include "check.h"
#include "core/insn.h"

namespace {

using lift::Cond;
using lift::Insn;
using lift::Op;
using lift::OpKind;
using lift::aot::GenBlock;
using lift::aot::GenClosureStats;
using lift::aot::GenComponent;
using lift::aot::GenEmitStats;
using lift::aot::GenIrTarget;
using lift::aot::GenStructure;
using lift::aot::GenUnsupported;

std::uint32_t rel32(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    const std::int64_t rel = static_cast<std::int64_t>(target) -
                             (static_cast<std::int64_t>(ea) + static_cast<std::int64_t>(len));
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(rel));
}

Insn mkInsn(std::uint32_t ea, std::uint8_t len, Op op) {
    Insn in{};
    in.ea = ea;
    in.length = len;
    in.op = op;
    in.mnemonic = "synthetic";
    return in;
}

Insn mkRel(std::uint32_t ea, std::uint8_t len, Op op, std::uint32_t target) {
    Insn in = mkInsn(ea, len, op);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, len, target);
    return in;
}

Insn mkJcc(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    Insn in = mkRel(ea, len, Op::Jcc, target);
    in.cc = Cond::E;
    return in;
}

Insn mkJmp(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    return mkRel(ea, len, Op::Jmp, target);
}

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

void putBlock(GenComponent* c, std::uint32_t ea, Insn term) {
    GenBlock b;
    b.ea = ea;
    b.terminated = true;
    b.insns.push_back(term);
    c->blocks.emplace(ea, std::move(b));
}

std::string lineWith(const std::string& text, const std::string& needle) {
    std::size_t at = text.find(needle);
    if (at == std::string::npos) return std::string();
    std::size_t lo = text.rfind('\n', at);
    lo = (lo == std::string::npos) ? 0 : lo + 1;
    std::size_t hi = text.find('\n', at);
    if (hi == std::string::npos) hi = text.size();
    return text.substr(lo, hi - lo);
}

std::size_t countOf(const std::string& text, const std::string& needle) {
    if (needle.empty()) return 0;
    std::size_t n = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
    return n;
}

std::string dec(std::uint32_t v) { return std::to_string(static_cast<std::int32_t>(v)); }

bool has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

}  // namespace

int main() {
    using namespace lift_test;

    g_current_case = "lift-emit-edges";

    // 合成图（EA 编造，与真实 guest 无关）：
    //   A 0x401000：local jcc / local jmp / 跨分量 jcc（D root B/C、hook D、dropped）
    //   B 0x402000 / C 0x403000：D root（structured_roots 只含 B，但目标 D 体直呼不看 S7）
    //   D 0x404000：host hook 边界
    //   E 0x405000：intrinsic root（本分量自身）
    std::vector<GenComponent> comps(5);
    comps[0].root = 0x401000u;
    comps[0].entries = {0x401000u, 0x401010u};
    putBlock(&comps[0], 0x401000u, mkJcc(0x401000u, 6, 0x401010u));
    putBlock(&comps[0], 0x401006u, mkJmp(0x401006u, 5, 0x401000u));
    putBlock(&comps[0], 0x401010u, mkRet(0x401010u));
    putBlock(&comps[0], 0x401020u, mkJcc(0x401020u, 6, 0x402000u));
    putBlock(&comps[0], 0x401026u, mkRet(0x401026u));
    putBlock(&comps[0], 0x401030u, mkJcc(0x401030u, 6, 0x403000u));
    putBlock(&comps[0], 0x401036u, mkRet(0x401036u));
    putBlock(&comps[0], 0x401040u, mkJcc(0x401040u, 6, 0x404000u));
    putBlock(&comps[0], 0x401046u, mkRet(0x401046u));
    putBlock(&comps[0], 0x401050u, mkJcc(0x401050u, 6, 0x406000u));
    putBlock(&comps[0], 0x401056u, mkRet(0x401056u));

    comps[1].root = 0x402000u;
    comps[1].entries = {0x402000u};
    putBlock(&comps[1], 0x402000u, mkRet(0x402000u));

    comps[2].root = 0x403000u;
    comps[2].entries = {0x403000u};
    putBlock(&comps[2], 0x403000u, mkRet(0x403000u));

    comps[3].root = 0x404000u;
    comps[3].entries = {0x404000u};
    putBlock(&comps[3], 0x404000u, mkRet(0x404000u));

    comps[4].root = 0x405000u;
    comps[4].entries = {0x405000u};
    putBlock(&comps[4], 0x405000u, mkRet(0x405000u));

    std::set<std::uint32_t> entry_set;
    for (const GenComponent& c : comps) entry_set.insert(c.entries.begin(), c.entries.end());
    entry_set.insert(0x406000u);
    const std::set<std::uint32_t> dropped = {0x406000u};

    GenStructure structure;
    structure.enabled = true;
    structure.structured_roots = {0x401000u, 0x402000u, 0x404000u};
    structure.hook_eas = {0x404000u};
    structure.intrinsic_roots = {{0x405000u, "memcpy"}};
    structure.shim_begin = 0x7FFE0000u;
    structure.shim_end = 0x7FFE8000u;

    GenIrTarget target;
    target.proto_dabi_target_mode = true;

    GenEmitStats stats;
    std::vector<GenUnsupported> unsupported;
    std::string ir;
    const bool ok = lift::aot::emitModule(comps, entry_set, dropped, GenClosureStats{}, structure,
                                          &ir, &stats, &unsupported, target);
    LIFT_CHECK(ok);
    LIFT_CHECK(unsupported.empty());

    // 目标入口符号面：5 个 @lift_d_，无旧 ABI 符号。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "define i32 @lift_d_")), 5);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "define i32 @u_")), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "@lift_cc_")), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "@lift_old_")), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "@lift_enter")), 0);

    // D1 ①：同分量 jcc 目标 0x401010 / fallthrough 0x401006 ⇒ 两臂都直连（mutation 守卫面）。
    {
        const std::string line = lineWith(ir, "label %bb_401010, label %bb_401006");
        LIFT_CHECK(!line.empty());
        LIFT_CHECK(line.find("br i1 ") != std::string::npos);
        LIFT_CHECK(!has(ir, "bb_exit_401010:"));
        std::printf("D1-a (local jcc → bb_<EA>): %s\n", line.c_str());
    }
    // D1 ②：同分量 jmp 目标 = 根 0x401000 ⇒ 直连。
    {
        LIFT_CHECK(has(ir, "br label %bb_401000"));
        LIFT_CHECK(!has(ir, "bb_exit_401000:"));
        LIFT_CHECK(!has(ir, "bb_tail_401000"));
    }
    // D2 ①：跨分量 D root（B / C）⇒ 同帧真转移 @g_<target>_s（不查表、不 HANDOFF）。
    {
        LIFT_CHECK(has(ir, "call %g_402000_out @g_402000_s(ptr %host, ptr %mem, i32 %ret_ea, "));
        LIFT_CHECK(has(ir, "call %g_403000_out @g_403000_s(ptr %host, ptr %mem, i32 %ret_ea, "));
        LIFT_CHECK(!has(ir, "bb_exit_402000:"));
        LIFT_CHECK(!has(ir, "bb_exit_403000:"));
        LIFT_CHECK(has(ir, "bb_tail_402000_"));
        LIFT_CHECK(has(ir, "bb_tail_403000_"));
        std::printf("D2-a (cross-component D root → @g_*_s): ok（B/C 都直呼）\n");
    }
    // D2 ②：host hook 是显式边界 ⇒ HANDOFF Hook（kind=0），不直呼 D body。
    {
        LIFT_CHECK(has(ir, "bb_exit_404000_"));
        LIFT_CHECK(has(ir, "call void @lift_proto_handoff(ptr %host, i32 0)"));
        LIFT_CHECK(!has(ir, "bb_tail_404000_"));
    }
    // D2 ③：dropped（没有表行 / 没有块）⇒ @lift_entry_miss 停站点（bb_stop_，⛔ bb_exit_/bb_tail_）。
    {
        LIFT_CHECK(has(ir, "call %GuestRet @lift_entry_miss(ptr %host, i32 " + dec(0x406000u) +
                          ", i32 3)"));
        LIFT_CHECK(has(ir, "bb_stop_406000_"));
        LIFT_CHECK(!has(ir, "bb_exit_406000_"));
        LIFT_CHECK(!has(ir, "bb_tail_406000_"));
        LIFT_CHECK(!has(ir, "%bb_406000"));
        LIFT_CHECK(!has(ir, "call void @lift_proto_handoff(ptr %host, i32 1)"));
    }
    // intrinsic root E：自身块是 D body 的 lintr_entry 入口（memmove 快路径），不因"同为块"而降级。
    {
        LIFT_CHECK(has(ir, "lintr_entry_405000:"));
        LIFT_CHECK(has(ir, "call void @llvm.memmove.p0.p0.i32"));
    }

    std::printf("stats: proto_tail_mode=%d candidates-droot=%llu droot-sites=%llu\n",
                static_cast<int>(stats.proto_tail_mode),
                static_cast<unsigned long long>(stats.proto_tail_candidates_droot),
                static_cast<unsigned long long>(stats.proto_tail_droot_sites));
    LIFT_CHECK(stats.proto_tail_mode);
    LIFT_CHECK(stats.proto_tail_droot_sites >= 2);  // B / C 两条静态尾转（⛔ 不写死精确数）

    return finish("lift-emit-edges");
}
