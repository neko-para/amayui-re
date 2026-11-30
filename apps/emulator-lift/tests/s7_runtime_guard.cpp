// emulator-lift · X（`LIFT_S7_RUNTIME_GUARD`）的守卫：运行期 ESP 守卫 + 回边 checkpoint
//
// ★ 判据（红了意味着什么）：
//   ① **分析侧**（`analyzeStructure`；本 target **强制** `LIFT_S7_RUNTIME_GUARD=1`，与
//      `lift-s7-iat` 同一个手法 —— 夹具钉的是"机制打开时"的语义）：
//      · `ret` 处 esp 未知的单元 ⇒ `ret_esp_unknown` 里**有**它、并且它仍进 `structured`；
//      · 调用它、且调用者自己的 esp 已知、`C_expected` 可与 callee 的唯一 `retn imm16` 对上
//        ⇒ `guarded_call_sites` 有该站点、值 = 期望的 esp 增量；
//      · 调用者 esp 未知 / callee 的 ret esp 已知 ⇒ **不进表**（逐站点回退，⛔ 不是"全转"）。
//   ② **发射侧形状**（合成 `GenComponent`，不读 PE / 不用 clang）：
//      · 命中站点 ⇒ `%r == resume` ∧ `%st.esp == 调用前 esp + C` ⇒ `and i1` + 两个 `icmp`；
//      · 守卫失败路径 = **今天那条** `ret i32 %r`（同一个 `%r`）；
//      · `C_expected` 缺失 ⇒ **不许**发宿主 `call`（回退 `ret i32 <目标>`）；
//      · `runtime_guard=false` ⇒ 两张表**完全不可见**（与空表逐字节相同的 IR）。
//   ③ **checkpoint**：只在本单元**后边**且目标是**可派发入口**（`comp_.entries`）时发；
//      目标不可派发的后边**不许**发（否则 `ret i32 <非 entry>` 会让 trampoline 找不到执行源）。
//
// ★ 档位 = **pure**（顶层无条件 `add_test`；不读 PE / `.lst` / clang ⇒ 毫秒级，AGENTS.md §12.4）。
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "aot/lift_gen_emit.h"
#include "aot/lift_struct.h"
#include "check.h"
#include "runtime/insn.h"

namespace {

using lift::Insn;
using lift::Op;
using lift::OpKind;
using lift::Reg;
using lift::aot::GenBlock;
using lift::aot::GenClosureStats;
using lift::aot::GenComponent;
using lift::aot::GenEmitStats;
using lift::aot::GenStructure;
using lift::aot::GenUnsupported;
using lift::aot::StructResult;

constexpr std::uint32_t kShimBegin = 0x7FFE2000u;
constexpr std::uint32_t kShimEnd = kShimBegin + 1024u * 4u;

Insn mkInsn(std::uint32_t ea, std::uint8_t len, Op op) {
    Insn in{};
    in.ea = ea;
    in.length = len;
    in.op = op;
    in.mnemonic = "synthetic";
    return in;
}

Insn mkPushReg(std::uint32_t ea, Reg reg) {
    Insn in = mkInsn(ea, 1, Op::Push);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = reg;
    in.ops[0].size = 4;
    return in;
}

Insn mkPushImm(std::uint32_t ea, std::uint8_t len, std::uint32_t v) {
    Insn in = mkInsn(ea, len, Op::Push);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].imm = v;
    in.ops[0].size = 4;
    return in;
}

Insn mkCallReg(std::uint32_t ea, std::uint8_t len, Reg reg) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = reg;
    in.ops[0].size = 4;
    return in;
}

Insn mkCallRel(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].imm = static_cast<std::uint32_t>(static_cast<std::int32_t>(target) -
                                               static_cast<std::int32_t>(ea + len));
    return in;
}

Insn mkJmpRel(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    Insn in = mkInsn(ea, len, Op::Jmp);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].imm = static_cast<std::uint32_t>(static_cast<std::int32_t>(target) -
                                               static_cast<std::int32_t>(ea + len));
    return in;
}

Insn mkRet(std::uint32_t ea, std::uint16_t imm = 0) {
    Insn in = mkInsn(ea, 1, Op::Ret);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].imm = imm;
    return in;
}

GenBlock mkBlock(std::uint32_t ea, std::initializer_list<Insn> insns) {
    GenBlock b;
    b.ea = ea;
    b.terminated = true;
    b.insns.assign(insns.begin(), insns.end());
    return b;
}

GenComponent mkComp(std::uint32_t root, std::initializer_list<GenBlock> blocks,
                    std::vector<std::uint32_t> entries = {}) {
    GenComponent c;
    c.root = root;
    if (entries.empty()) entries = {root};
    c.entries = std::move(entries);
    for (const GenBlock& b : blocks) c.blocks.emplace(b.ea, b);
    return c;
}

std::set<std::uint32_t> entriesOf(const std::vector<GenComponent>& comps) {
    std::set<std::uint32_t> entries;
    for (const GenComponent& c : comps) entries.insert(c.entries.begin(), c.entries.end());
    return entries;
}

StructResult analyze(const std::vector<GenComponent>& comps) {
    std::map<std::uint32_t, std::uint32_t> entry_owner;
    for (const GenComponent& c : comps)
        for (const std::uint32_t ea : c.entries) entry_owner.emplace(ea, c.root);
    return lift::aot::analyzeStructure(comps, entry_owner, /*dropped=*/{}, kShimBegin, kShimEnd,
                                       /*iat=*/nullptr);
}

std::string emitOne(const std::vector<GenComponent>& comps, const GenStructure& structure,
                    GenEmitStats* stats) {
    std::vector<GenUnsupported> unsupported;
    std::string ir;
    const bool ok = lift::aot::emitModule(comps, entriesOf(comps), /*dropped=*/{},
                                          GenClosureStats{}, structure, &ir, stats, &unsupported);
    LIFT_CHECK(ok);
    LIFT_CHECK(unsupported.empty());
    return ir;
}

std::size_t countOf(const std::string& text, const std::string& needle) {
    if (needle.empty()) return 0;
    std::size_t n = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
        ++n;
    return n;
}

bool hasLine(const std::string& text, const std::string& needle) {
    return countOf(text, needle) != 0;
}

// ---------------------------------------------------------------------------------------
// 夹具：一个 callee（A）+ 三个 caller + 一个干净 leaf（D）+ 它的 caller（E）
//
//   A @0x401000 : push eax / call eax        ← 间接 call ⇒ 之后 esp = kUnknown
//       0x401003 : ret 4                     ← ret 在 esp 未知处 ⇒ ret_esp_unknown
//   B @0x402000 : push 0 / call A            ← caller esp 已知、压 4 字节、后面**没有** add esp
//       0x402006 : ret                       ⇒ C_expected = 4（与 A 的 retn 4 一致）
//   C @0x403000 : call eax                   ← caller esp 先被打成未知
//       0x403002 : push 0 / call A           ⇒ C_expected 推不出 ⇒ **不进表**
//   D @0x404000 : ret                        ← 干净 leaf（esp == 0）
//   E @0x405000 : call D                     ← callee 不在 ret_esp_unknown ⇒ 无守卫
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kCalleeA = 0x00401000u;
constexpr std::uint32_t kCalleeAResume = 0x00401003u;
constexpr std::uint32_t kCallerB = 0x00402000u;
constexpr std::uint32_t kCallerBResume = 0x00402006u;
constexpr std::uint32_t kCallerC = 0x00403000u;
constexpr std::uint32_t kCallerCResume0 = 0x00403002u;
constexpr std::uint32_t kCallerCResume = 0x00403008u;
constexpr std::uint32_t kLeafD = 0x00404000u;
constexpr std::uint32_t kCallerE = 0x00405000u;
constexpr std::uint32_t kCallerEResume = 0x00405005u;

std::vector<GenComponent> mkGuardFixture() {
    std::vector<GenComponent> comps;
    comps.push_back(mkComp(kCalleeA,
                           {
                               mkBlock(kCalleeA, {mkPushReg(kCalleeA, Reg::EAX),
                                                  mkCallReg(kCalleeA + 1, 2, Reg::EAX)}),
                               mkBlock(kCalleeAResume, {mkRet(kCalleeAResume, 4)}),
                           },
                           {kCalleeA, kCalleeAResume}));
    comps.push_back(mkComp(kCallerB,
                           {
                               mkBlock(kCallerB, {mkPushImm(kCallerB, 1, 0),
                                                  mkCallRel(kCallerB + 1, 5, kCalleeA)}),
                               mkBlock(kCallerBResume, {mkRet(kCallerBResume)}),
                           },
                           {kCallerB, kCallerBResume}));
    comps.push_back(mkComp(kCallerC,
                           {
                               mkBlock(kCallerC, {mkCallReg(kCallerC, 2, Reg::EAX)}),
                               mkBlock(kCallerCResume0, {mkPushImm(kCallerCResume0, 1, 0),
                                                         mkCallRel(kCallerCResume0 + 1, 5, kCalleeA)}),
                               mkBlock(kCallerCResume, {mkRet(kCallerCResume)}),
                           },
                           {kCallerC, kCallerCResume0, kCallerCResume}));
    comps.push_back(mkComp(kLeafD, {mkBlock(kLeafD, {mkRet(kLeafD)})}, {kLeafD}));
    comps.push_back(mkComp(kCallerE,
                           {
                               mkBlock(kCallerE, {mkCallRel(kCallerE, 5, kLeafD)}),
                               mkBlock(kCallerEResume, {mkRet(kCallerEResume)}),
                           },
                           {kCallerE, kCallerEResume}));
    return comps;
}

GenStructure baseStructure(const std::vector<GenComponent>& comps) {
    GenStructure s;
    s.enabled = true;
    s.shim_begin = kShimBegin;
    s.shim_end = kShimEnd;
    for (const GenComponent& c : comps) s.structured_roots.insert(c.root);
    return s;
}

// ---------------------------------------------------------------------------------------
// ① 分析侧：ret_esp_unknown 的正例 / 反例 + guarded_call_sites 的逐站点推导
// ---------------------------------------------------------------------------------------
void caseAnalysis() {
    const std::vector<GenComponent> comps = mkGuardFixture();
    const StructResult sr = analyze(comps);

    lift_test::g_current_case = "lift-s7-runtime-guard/ret-unknown-positive";
    // 正例：A（ret 在 esp 未知处）与 C（间接 call 之后自己也在未知处 ret）
    LIFT_CHECK(sr.ret_esp_unknown.count(kCalleeA) != 0);
    LIFT_CHECK(sr.ret_esp_unknown.count(kCallerC) != 0);
    // 它们仍必须进 structured（否则守卫没有意义）
    LIFT_CHECK(sr.structured.count(kCalleeA) != 0);
    LIFT_CHECK(sr.structured.count(kCallerC) != 0);

    lift_test::g_current_case = "lift-s7-runtime-guard/ret-unknown-negative";
    // 反例：esp 干净的单元**不许**进这张表（否则每个调用点都要多付一次检查）
    LIFT_CHECK(sr.ret_esp_unknown.count(kLeafD) == 0);
    LIFT_CHECK(sr.ret_esp_unknown.count(kCallerB) == 0);
    LIFT_CHECK(sr.ret_esp_unknown.count(kCallerE) == 0);

    lift_test::g_current_case = "lift-s7-runtime-guard/guard-site-c-expected";
    // B 的站点：caller esp 已知、压了 4、下一条不是 add esp、callee 的 retn imm = 4 ⇒ C = 4
    const auto git = sr.guarded_call_sites.find(kCallerB + 1);
    LIFT_CHECK(git != sr.guarded_call_sites.end());
    if (git != sr.guarded_call_sites.end()) LIFT_CHECK_EQ_I64(git->second, 4);

    lift_test::g_current_case = "lift-s7-runtime-guard/guard-site-skipped";
    // C 的站点：caller esp 未知 ⇒ 推不出 ⇒ **不进表**（发射器那里回退派发）
    LIFT_CHECK(sr.guarded_call_sites.count(kCallerCResume0 + 1) == 0);
    // E 的站点：callee（D）的 ret esp 已知 ⇒ 不需要守卫 ⇒ 不进表
    LIFT_CHECK(sr.guarded_call_sites.count(kCallerE) == 0);
    LIFT_CHECK(sr.stats.guard_sites_skipped_noesp >= 1);
}

// ---------------------------------------------------------------------------------------
// ② 发射侧：守卫形状 / 失败路径 / 无 expected ⇒ 回退 / OFF 档表不可见
// ---------------------------------------------------------------------------------------
void caseEmitShape() {
    const std::vector<GenComponent> comps = mkGuardFixture();
    GenStructure s = baseStructure(comps);
    s.runtime_guard = true;
    s.ret_esp_unknown = {kCalleeA, kCallerC};
    s.guarded_call_sites = {{kCallerB + 1, 4}};
    GenEmitStats stats;
    const std::string ir = emitOne(comps, s, &stats);

    lift_test::g_current_case = "lift-s7-runtime-guard/ir-guard-shape";
    // 守卫 = `%r == resume` ∧ `%st.esp == 调用前 esp + 4` ⇒ 一条 `and i1` + 两条 `icmp eq i32`
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "= and i1 ")), 1);
    LIFT_CHECK(hasLine(ir, "= icmp eq i32 "));
    LIFT_CHECK(hasLine(ir, "getelementptr i8, ptr %st, i64 16"));  // %st.esp 的新鲜 load
    LIFT_CHECK(hasLine(ir, "= add i32 %t"));                       // esp_before + C
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(stats.s7_guard_sites), 1);
    // C 的站点（callee 未知 ret esp、但站点的 C_expected 推不出）⇒ 记一次回退
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(stats.s7_guard_fallback), 1);

    lift_test::g_current_case = "lift-s7-runtime-guard/ir-guard-escape-is-ret-r";
    // 失败路径 = 今天那条 `ret i32 %r`：`s7_esc_<n>:` 之后的第一条 `ret` 必须就是 `ret i32 <call 结果>`
    {
        const std::size_t at = ir.find("= call i32 @lift_cc_401000");
        LIFT_CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            const std::size_t eq = ir.rfind('=', at);
            const std::size_t name_start = ir.rfind('%', eq);
            std::string r = ir.substr(name_start, eq - name_start);
            while (!r.empty() && (r.back() == ' ' || r.back() == '\t')) r.pop_back();
            const std::size_t esc = ir.find("s7_esc_", at);  // 本调用点自己的逃生标签（别的站点也有）
            LIFT_CHECK(esc != std::string::npos);
            if (esc != std::string::npos) {
                const std::size_t first_ret = ir.find("ret i32 ", esc);
                const std::size_t body = ir.find("ret i32 " + r + "\n", esc);
                LIFT_CHECK(body != std::string::npos && body == first_ret);
            }
        }
    }

    lift_test::g_current_case = "lift-s7-runtime-guard/ir-no-expected-falls-back";
    // C 的站点没有 C_expected ⇒ callee 的 ret esp 未知 ⇒ **不许**发宿主 call
    {
        GenStructure s2 = baseStructure(comps);
        s2.runtime_guard = true;
        s2.ret_esp_unknown = {kCalleeA};
        s2.guarded_call_sites.clear();
        GenEmitStats st2;
        const std::string ir2 = emitOne(comps, s2, &st2);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir2, "call i32 @lift_cc_401000")), 0);
        LIFT_CHECK(hasLine(ir2, "ret i32 4198400"));  // 0x401000 = 4198400 ⇒ 今天的派发形状
        LIFT_CHECK(st2.s7_guard_fallback >= 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir2, "= and i1 ")), 0);
    }

    lift_test::g_current_case = "lift-s7-runtime-guard/ir-off-tables-invisible";
    // `runtime_guard=false` ⇒ 两张表**完全不可见**：与"空表"逐字节相同的 IR（OFF 档的回退判据）
    {
        GenStructure off = baseStructure(comps);
        off.runtime_guard = false;
        off.ret_esp_unknown = {kCalleeA, kCallerC};
        off.guarded_call_sites = {{kCallerB + 1, 4}};
        GenEmitStats st_off;
        const std::string ir_off = emitOne(comps, off, &st_off);
        GenStructure empty = baseStructure(comps);
        GenEmitStats st_empty;
        const std::string ir_empty = emitOne(comps, empty, &st_empty);
        LIFT_CHECK(ir_off == ir_empty);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir_off, "= and i1 ")), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir_off, "s7_ck_")), 0);
    }
}

// ---------------------------------------------------------------------------------------
// ③ checkpoint：后边 + 目标可派发 ⇒ 发；目标不可派发 ⇒ **不发**（否则 trampoline 找不到执行源）
// ---------------------------------------------------------------------------------------
void caseCheckpoint() {
    constexpr std::uint32_t kLoop = 0x00406000u;
    constexpr std::uint32_t kLoopBody = 0x00406010u;
    constexpr std::uint32_t kLoop2 = 0x00407000u;
    constexpr std::uint32_t kLoop2Body = 0x00407010u;
    constexpr std::uint32_t kLoop2Tail = 0x00407020u;
    std::vector<GenComponent> comps;
    comps.push_back(mkComp(kLoop,
                           {
                               mkBlock(kLoop, {mkJmpRel(kLoop, 2, kLoopBody)}),
                               mkBlock(kLoopBody, {mkJmpRel(kLoopBody, 2, kLoop)}),
                           },
                           {kLoop}));
    comps.push_back(mkComp(kLoop2,
                           {
                               mkBlock(kLoop2, {mkJmpRel(kLoop2, 2, kLoop2Body)}),
                               mkBlock(kLoop2Body, {mkJmpRel(kLoop2Body, 2, kLoop2Tail)}),
                               mkBlock(kLoop2Tail, {mkJmpRel(kLoop2Tail, 2, kLoop2Body)}),
                           },
                           {kLoop2}));
    GenStructure s = baseStructure(comps);
    s.runtime_guard = true;
    s.periodic_checkpoint = true;
    s.checkpoint_stride = 4096;
    GenEmitStats stats;
    const std::string ir = emitOne(comps, s, &stats);

    lift_test::g_current_case = "lift-s7-runtime-guard/checkpoint-emitted";
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(stats.s7_checkpoint_edges), 1);
    // 一次 checkpoint = `br … label %s7_ck_N` + `s7_ck_N:` 两处出现
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "s7_ck_")), 2);
    LIFT_CHECK(hasLine(ir, "= and i64 "));           // cpu.insns & (K-1)
    LIFT_CHECK(hasLine(ir, ", 4095"));
    LIFT_CHECK(hasLine(ir, "getelementptr i8, ptr %cpu, i64 1760"));  // aot/lift_cpu_layout.h 的契约
    LIFT_CHECK(hasLine(ir, "= load i64, ptr "));

    lift_test::g_current_case = "lift-s7-runtime-guard/checkpoint-target-must-be-dispatchable";
    // 第二个环的后边目标是 0x407010（**不是** entry EA）⇒ ⛔ 不许发 `ret i32 4222992`
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir, "ret i32 4222992")), 0);
    LIFT_CHECK(hasLine(ir, "br label %bb_407010"));
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "lift-s7-runtime-guard";
    caseAnalysis();
    caseEmitShape();
    caseCheckpoint();
    return finish("lift-s7-runtime-guard");
}
