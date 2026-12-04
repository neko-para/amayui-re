// emulator-lift · A（`mov r32,[IAT 槽]` + `call r` → `@lift_shim_reg`）的守卫
//
// ★ 判据（红了意味着什么）：
//   ① **IR 形状**（合成 `GenComponent`；不读 PE / 不用 clang）：
//      · `ir-hit`：`mov ebx,[slot]` → `call ebx` ⇒ `call i32 @lift_shim_reg(i32 idx, i32 slot_ea,
//        i32 %regv, ptr %st, ptr %cpu)` + `declare`，且**不发** `@lift_dyn`；
//      · `ir-kill`：中间插 `xor ebx,ebx` ⇒ **不**发 `@lift_shim_reg`（走 `lift_dyn`）。
//        ★ 这是"must 格清位"的**唯一文本判据**：运行期闸门会把语义错误悄悄兜成"能跑、没收益"，
//          任何差分 / 指纹都看不见 ⇒ 只有这条断言抓得住"xor 之后还直呼导入"。
//      · `ir-off`：`enable_shim_import=false` ⇒ 与"站点表为空"的生成物**逐字节相同**，
//        且两条导入直呼都不出现（`@lift_shim_import` / `@lift_shim_reg` 均为 0 次）。
//   ② **运行期闸门**（合成 `PeImage` + 真 `bind()`）：
//      · `regv == slot == stub` ⇒ 返回 stub、`generic++`、**不**转 `lift_dyn`；
//      · `regv != slot` / 槽被改写 / idx 越界 / 关档 ⇒ 失败 ⇒ **唯一**回退 `lift_dyn(cpu, st, regv)`
//        （本夹具把 `liftDynLookup` 设成假的：返回已知值并记录收到的 EA）。
//      ★ "命中"与"回退值恰好等于 stub"必须由 `hit` 标志区分 —— 本用例的 (b) 就是 `regv` = 另一个桩。
//   ③ **must 格的分析口径**（`analyzeStructure`）：
//      · 循环携带事实必须被认到（"初始化成空集再求交"会在这里红：回边永远收敛不到该事实）；
//      · **未定义前驱不参与 meet**（不可达块做前驱时不许把事实杀掉）；
//      · diamond 交汇：一路清位 ⇒ 交汇后**不**再是事实（meet 求交，不并集）。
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

#include "gen/lift_gen_emit.h"
#include "gen/lift_struct.h"
#include "check.h"
#include "runtime/guest_token.h"
#include "runtime/image.h"
#include "runtime/insn.h"
#include "runtime/lift_abi.h"
#include "interp/machine.h"
#include "core/shims.h"
#include "win32-shim/register.h"

namespace {

using lift::Cond;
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

// ---------------------------------------------------------------------------------------
// 夹具构造
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kRoot = 0x00401000u;
constexpr std::uint32_t kResume = 0x00401008u;
constexpr std::uint32_t kSlot = 0x0045A0C0u;
constexpr std::uint32_t kImportIdx = 7u;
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

Insn mkMovRegAbs(std::uint32_t ea, std::uint8_t len, Reg reg, std::uint32_t slot) {
    Insn in = mkInsn(ea, len, Op::Mov);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = reg;
    in.ops[0].size = 4;
    in.ops[1].kind = OpKind::Mem;
    in.ops[1].size = 4;
    in.ops[1].mem.absolute = true;
    in.ops[1].mem.base = Reg::None;
    in.ops[1].mem.index = Reg::None;
    in.ops[1].mem.size = 4;
    in.ops[1].mem.disp = slot;
    return in;
}

Insn mkCallReg(std::uint32_t ea, std::uint8_t len, Reg reg) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = reg;
    in.ops[0].size = 4;
    return in;
}

// `call [abs IAT 槽]`：B2′ / Peek direct 的绝对槽形态。
Insn mkCallAbs(std::uint32_t ea, std::uint8_t len, std::uint32_t slot) {
    Insn in = mkInsn(ea, len, Op::Call);
    in.ops[0].kind = OpKind::Mem;
    in.ops[0].size = 4;
    in.ops[0].mem.absolute = true;
    in.ops[0].mem.base = Reg::None;
    in.ops[0].mem.index = Reg::None;
    in.ops[0].mem.size = 4;
    in.ops[0].mem.disp = slot;
    return in;
}

Insn mkXorReg(std::uint32_t ea, std::uint8_t len, Reg reg) {
    Insn in = mkInsn(ea, len, Op::Xor);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = reg;
    in.ops[0].size = 4;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].reg = reg;
    in.ops[1].size = 4;
    return in;
}

Insn mkRelBranch(std::uint32_t ea, std::uint8_t len, Op op, std::uint32_t target,
                 Cond cc = Cond::None) {
    Insn in = mkInsn(ea, len, op);
    in.cc = cc;
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].imm = static_cast<std::uint32_t>(static_cast<std::int32_t>(target) -
                                               static_cast<std::int32_t>(ea + len));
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

// 分析结论 → 发射器输入（与 `lift_gen.cpp` 的映射同一口径：站点 → (idx, slot)）。
GenStructure mkStructureFrom(const std::vector<GenComponent>& comps, const StructResult& sr,
                             std::uint32_t slot = kSlot, std::uint32_t idx = kImportIdx) {
    GenStructure s;
    s.enabled = true;
    s.import_slots = {{slot, idx}};
    s.enable_shim_import = true;
    for (const GenComponent& c : comps) s.structured_roots.insert(c.root);
    for (const auto& kv : sr.import_call_sites) {
        const auto it = s.import_slots.find(kv.second);
        if (it == s.import_slots.end()) continue;
        s.import_call_sites.emplace(kv.first, std::make_pair(it->second, kv.second));
    }
    return s;
}

// direct-clock：在 A 站点表上再标出 `ClockMs` 子集（与 `lift_gen.cpp` 的
// `fastShimFor(module,name) == ClockMs` 同一口径；夹具里直接按站点 EA 标，不读 PE）。
void markClockDirect(GenStructure* s, const std::vector<GenComponent>& comps) {
    for (const GenComponent& c : comps)
        for (const auto& bkv : c.blocks)
            for (const Insn& in : bkv.second.insns)
                if (in.op == Op::Call && in.op0().kind == OpKind::Reg) s->clock_direct_sites.insert(in.ea);
}

// ir-hit / ir-kill 共用的单块夹具：`<prologue...>` 后跟 `call ebx`（块最后一条）。
std::vector<GenComponent> mkCallFixture(bool kill) {
    GenComponent c;
    c.root = kRoot;
    c.entries = {kRoot, kResume};
    GenBlock b;
    b.ea = kRoot;
    b.terminated = true;
    b.insns.push_back(mkMovRegAbs(kRoot, 6, Reg::EBX, kSlot));
    if (kill) b.insns.push_back(mkXorReg(kRoot + 6, 2, Reg::EBX));
    const std::uint32_t call_ea = kRoot + (kill ? 8u : 6u);
    b.insns.push_back(mkCallReg(call_ea, 2, Reg::EBX));
    c.blocks.emplace(b.ea, b);
    GenBlock retb;
    retb.ea = kResume;
    retb.terminated = true;
    retb.insns.push_back(mkInsn(kResume, 1, Op::Ret));
    c.blocks.emplace(retb.ea, retb);
    std::vector<GenComponent> comps;
    comps.push_back(std::move(c));
    return comps;
}

// ---------------------------------------------------------------------------------------
// ① IR 形状
// ---------------------------------------------------------------------------------------
void caseIrShape() {
    // ---- ir-hit：`mov ebx,[slot]` → `call ebx` ----
    lift_test::g_current_case = "lift-shim-import-reg/ir-hit";
    const std::vector<GenComponent> hit_comps = mkCallFixture(/*kill=*/false);
    const StructResult hit_sr = analyze(hit_comps);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(hit_sr.import_call_sites.size()), 1);
    LIFT_CHECK(hit_sr.import_call_sites.count(kRoot + 6) != 0);
    if (hit_sr.import_call_sites.count(kRoot + 6) != 0)
        LIFT_CHECK_EQ_U32(hit_sr.import_call_sites.at(kRoot + 6), kSlot);

    GenEmitStats st_hit;
    const std::string ir_hit = emitOne(hit_comps, mkStructureFrom(hit_comps, hit_sr), &st_hit);
    const std::string hit_call = "call i32 @lift_shim_reg(i32 7, i32 4563136, i32 %";
    LIFT_CHECK(ir_hit.find(hit_call) != std::string::npos);
    LIFT_CHECK(ir_hit.find("declare i32 @lift_shim_reg(i32, i32, i32, ptr, ptr)") !=
               std::string::npos);
    LIFT_CHECK(ir_hit.find("@lift_dyn") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_hit.s7_call_import_reg), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_hit.s7_call_lift_dyn), 0);
    LIFT_CHECK(st_hit.used_lift_shim_reg);

    // ---- ir-kill：中间 `xor ebx,ebx` ⇒ 事实被清掉，必须走 `lift_dyn` ----
    lift_test::g_current_case = "lift-shim-import-reg/ir-kill";
    const std::vector<GenComponent> kill_comps = mkCallFixture(/*kill=*/true);
    const StructResult kill_sr = analyze(kill_comps);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(kill_sr.import_call_sites.size()), 0);
    GenEmitStats st_kill;
    const std::string ir_kill = emitOne(kill_comps, mkStructureFrom(kill_comps, kill_sr), &st_kill);
    LIFT_CHECK(ir_kill.find("@lift_shim_reg") == std::string::npos);
    LIFT_CHECK(ir_kill.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK(ir_kill.find("call i32 @lift_dyn(ptr %cpu, ptr %st, i32 ") != std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_kill.s7_call_import_reg), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_kill.s7_call_lift_dyn), 1);

    // ---- ir-off：`enable_shim_import=false` ⇒ 与"站点表为空"逐字节相同 ----
    lift_test::g_current_case = "lift-shim-import-reg/ir-off";
    GenStructure off_struct = mkStructureFrom(hit_comps, hit_sr);
    off_struct.enable_shim_import = false;
    GenEmitStats st_off;
    const std::string ir_off = emitOne(hit_comps, off_struct, &st_off);
    GenStructure none_struct = mkStructureFrom(hit_comps, hit_sr);
    none_struct.import_call_sites.clear();  // 等价于"没有识别到站点"的今天产物
    GenEmitStats st_none;
    const std::string ir_none = emitOne(hit_comps, none_struct, &st_none);
    LIFT_CHECK(ir_off == ir_none);
    LIFT_CHECK(ir_off.find("@lift_shim_reg") == std::string::npos);
    LIFT_CHECK(ir_off.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK(ir_off.find("call i32 @lift_dyn(ptr %cpu, ptr %st, i32 ") != std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.s7_call_import_reg), 0);

    std::printf("IR: hit shim_reg=%zu dyn=%zu / kill dyn=%zu / off==none=%d\n",
                countOf(ir_hit, "@lift_shim_reg"), countOf(ir_hit, "@lift_dyn"),
                countOf(ir_kill, "@lift_dyn"), static_cast<int>(ir_off == ir_none));
}

// ---------------------------------------------------------------------------------------
// ② must 格的分析口径（循环携带 / 未定义前驱 / diamond）
// ---------------------------------------------------------------------------------------
void caseAnalysisMeet() {
    // ---- A. 循环携带：`mov ebx,[slot]` 在循环外，循环体 `call ebx`（自环）----
    //   "初始化成空集再求交" 会在这条红：回边把事实交没了，站点永远认不到。
    lift_test::g_current_case = "lift-shim-import-reg/analysis-loop-carried";
    {
        std::vector<GenComponent> comps;
        comps.push_back(mkComp(kRoot,
                               {mkBlock(kRoot, {mkMovRegAbs(kRoot, 6, Reg::EBX, kSlot),
                                                mkRelBranch(kRoot + 6, 2, Op::Jmp, 0x401008)}),
                                mkBlock(0x401008, {mkCallReg(0x401008, 2, Reg::EBX),
                                                   mkRelBranch(0x40100A, 2, Op::Jmp, 0x401008)})}));
        const StructResult sr = analyze(comps);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sr.import_call_sites.size()), 1);
        LIFT_CHECK(sr.import_call_sites.count(0x401008) != 0);
        if (sr.import_call_sites.count(0x401008) != 0)
            LIFT_CHECK_EQ_U32(sr.import_call_sites.at(0x401008), kSlot);
    }

    // ---- B. 未定义前驱不参与 meet：不可达块 U 也指向 D ----
    //   若把 U 的 OUT 当成"空事实"参与求交，D 的 `call ebx` 会被误杀。
    lift_test::g_current_case = "lift-shim-import-reg/analysis-undef-pred";
    {
        std::vector<GenComponent> comps;
        comps.push_back(mkComp(
            kRoot, {mkBlock(kRoot, {mkMovRegAbs(kRoot, 6, Reg::EBX, kSlot),
                                    mkRelBranch(kRoot + 6, 2, Op::Jmp, 0x40100A)}),
                    mkBlock(0x401020, {mkRelBranch(0x401020, 2, Op::Jmp, 0x40100A)}),  // 不可达
                    mkBlock(0x40100A, {mkCallReg(0x40100A, 2, Reg::EBX),
                                       mkInsn(0x40100C, 1, Op::Ret)})}));
        const StructResult sr = analyze(comps);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sr.import_call_sites.size()), 1);
        LIFT_CHECK(sr.import_call_sites.count(0x40100A) != 0);
    }

    // ---- C. diamond 交汇：一路清位 ⇒ 交汇后不再是事实（meet = 求交，⛔ 不是并集）----
    lift_test::g_current_case = "lift-shim-import-reg/analysis-diamond-kill";
    {
        std::vector<GenComponent> comps;
        comps.push_back(mkComp(
            kRoot,
            {mkBlock(kRoot, {mkMovRegAbs(kRoot, 6, Reg::EBX, kSlot),
                             mkRelBranch(kRoot + 6, 2, Op::Jcc, 0x401010, Cond::E)}),
             mkBlock(0x401008, {mkCallReg(0x401008, 2, Reg::EBX),
                                mkRelBranch(0x40100A, 2, Op::Jmp, 0x401014)}),
             mkBlock(0x401010, {mkXorReg(0x401010, 2, Reg::EBX),
                                mkRelBranch(0x401012, 2, Op::Jmp, 0x401014)}),
             mkBlock(0x401014, {mkCallReg(0x401014, 2, Reg::EBX),
                                mkInsn(0x401016, 1, Op::Ret)})}));
        const StructResult sr = analyze(comps);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sr.import_call_sites.size()), 1);
        LIFT_CHECK(sr.import_call_sites.count(0x401008) != 0);   // 清位之前 ⇒ 事实
        LIFT_CHECK(sr.import_call_sites.count(0x401014) == 0);   // 交汇后 ⇒ 不是事实
    }
}

// ---------------------------------------------------------------------------------------
// ③ 运行期闸门：合成 PeImage + 真 bind()
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kImageBase = 0x00400000u;
constexpr std::uint32_t kIatEa = kImageBase + 0x10000u;
constexpr std::uint32_t kStubPage = 0x7FFE2000u;
constexpr std::uint32_t kShimSlots = 64u;
constexpr std::uint32_t kFakeDynValue = 0x0BADF00Du;

std::uint32_t g_dyn_ea = 0;
int g_dyn_calls = 0;

std::uint32_t fakeDynFn(void*, std::uint8_t*, std::uint32_t ea, void*) {
    g_dyn_ea = ea;
    ++g_dyn_calls;
    return kFakeDynValue;
}
lift::LiftFn fakeDynLookup(std::uint32_t ea) {
    g_dyn_ea = ea;
    return &fakeDynFn;
}

void caseRuntimeGate() {
    lift_test::g_current_case = "lift-shim-import-reg/runtime-gate";
    lift::Machine m;
    std::string err;
    LIFT_CHECK(m.initBare(&err));
    LIFT_CHECK(m.prepareStack(&err));
    if (!err.empty()) std::fprintf(stderr, "setup: %s\n", err.c_str());
    lift::registerTimeShims(m.shims());
    lift::PeImage img;
    img.image_base = kImageBase;
    img.imports.resize(2);
    img.imports[0].module = "WINMM.dll";
    img.imports[0].name = "timeGetTime";
    img.imports[0].iat_rva = kIatEa - kImageBase + 0u;
    img.imports[1].module = "WINMM.dll";
    img.imports[1].name = "timeBeginPeriod";
    img.imports[1].iat_rva = kIatEa - kImageBase + 4u;
    const std::uint32_t zeros[2] = {0u, 0u};
    LIFT_CHECK(m.placeData(kIatEa, zeros, sizeof(zeros), &err));
    LIFT_CHECK(m.shims().bind(m.mem(), img, kStubPage, kShimSlots, &err));
    const lift::ShimDef* d0 = m.shims().byImportIndex(0);
    const lift::ShimDef* d1 = m.shims().byImportIndex(1);
    LIFT_CHECK(d0 != nullptr && d1 != nullptr);
    if (d0 == nullptr || d1 == nullptr) return;
    const std::uint32_t slot0 = kIatEa;
    const std::uint32_t slot1 = kIatEa + 4u;

    // `lift_dyn` 的查找：假的（返回已知值 + 记录 EA）。失败回退必须走到这里。
    lift::liftDynLookup = &fakeDynLookup;
    lift::X86& cpu = m.cpu();
    LiftRegs regs{};

    // ---- (a) regv == slotv == stub ⇒ 命中：返回 stub，不转 lift_dyn ----
    m.mem().wr32(slot0, d0->stub_ea);
    m.mem().wr32(slot1, d1->stub_ea);
    g_dyn_calls = 0;
    g_dyn_ea = 0;
    lift::ShimImportReadout r0 = lift::shimImportReadout();
    const std::uint32_t hit = ::lift_shim_reg(0u, slot0, d0->stub_ea, &regs, &cpu);
    const lift::ShimImportReadout r1 = lift::shimImportReadout();
    LIFT_CHECK_EQ_U32(hit, d0->stub_ea);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.generic - r0.generic), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback - r0.fallback), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_calls), 0);

    // ---- (b) regv != slotv（regv = 另一个导入的桩）⇒ 回退 lift_dyn(regv) ----
    g_dyn_calls = 0;
    g_dyn_ea = 0;
    r0 = lift::shimImportReadout();
    const std::uint32_t fb1 = ::lift_shim_reg(0u, slot0, d1->stub_ea, &regs, &cpu);
    const lift::ShimImportReadout r2 = lift::shimImportReadout();
    LIFT_CHECK_EQ_U32(fb1, kFakeDynValue);
    LIFT_CHECK_EQ_U32(g_dyn_ea, d1->stub_ea);  // 回退目标 = regv，不是槽值 / 不是 idx 的桩
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_calls), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r2.fallback - r0.fallback), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r2.generic - r0.generic), 0);

    // ---- (c) 槽被改写成另一个导入的桩 ⇒ 回退（regv 仍是 idx 的桩）----
    m.mem().wr32(slot0, d1->stub_ea);
    g_dyn_calls = 0;
    g_dyn_ea = 0;
    r0 = lift::shimImportReadout();
    const std::uint32_t fb2 = ::lift_shim_reg(0u, slot0, d0->stub_ea, &regs, &cpu);
    const lift::ShimImportReadout r3 = lift::shimImportReadout();
    LIFT_CHECK_EQ_U32(fb2, kFakeDynValue);
    LIFT_CHECK_EQ_U32(g_dyn_ea, d0->stub_ea);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_calls), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r3.fallback - r0.fallback), 1);

    // ---- (d) idx 越界（def == nullptr）⇒ 回退 regv ----
    m.mem().wr32(slot0, d0->stub_ea);
    g_dyn_calls = 0;
    g_dyn_ea = 0;
    r0 = lift::shimImportReadout();
    const std::uint32_t fb3 = ::lift_shim_reg(999u, slot0, d0->stub_ea, &regs, &cpu);
    const lift::ShimImportReadout r4 = lift::shimImportReadout();
    LIFT_CHECK_EQ_U32(fb3, kFakeDynValue);
    LIFT_CHECK_EQ_U32(g_dyn_ea, d0->stub_ea);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_calls), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r4.fallback - r0.fallback), 1);

    // ---- (e) 运行期关档（`--no-shim-import`）⇒ 回退 ----
    lift::liftShimImportOff = true;
    g_dyn_calls = 0;
    g_dyn_ea = 0;
    r0 = lift::shimImportReadout();
    const std::uint32_t fb4 = ::lift_shim_reg(0u, slot0, d0->stub_ea, &regs, &cpu);
    const lift::ShimImportReadout r5 = lift::shimImportReadout();
    lift::liftShimImportOff = false;
    LIFT_CHECK_EQ_U32(fb4, kFakeDynValue);
    LIFT_CHECK_EQ_U32(g_dyn_ea, d0->stub_ea);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_calls), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r5.fallback - r0.fallback), 1);

    lift::liftDynLookup = nullptr;
}

// ---------------------------------------------------------------------------------------
// ④ direct-clock（2026-11-30）：IR 形状 + 三个回退档
// ---------------------------------------------------------------------------------------
void caseDirectIrShape() {
    const std::vector<GenComponent> comps = mkCallFixture(/*kill=*/false);
    const StructResult sr = analyze(comps);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sr.import_call_sites.size()), 1);
    const std::uint32_t call_ea = kRoot + 6;

    GenStructure a_only = mkStructureFrom(comps, sr);  // = 今天 A 的产物（@lift_shim_reg）
    GenStructure direct = a_only;
    markClockDirect(&direct, comps);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(direct.clock_direct_sites.size()), 1);
    LIFT_CHECK(direct.clock_direct_sites.count(call_ea) != 0);

    // ---- direct-ir-hit：ClockMs 子集 ⇒ `@lift_clock_ms_direct` + `declare`，不发 A / lift_dyn ----
    lift_test::g_current_case = "lift-shim-import-reg/direct-ir-hit";
    GenEmitStats st_direct;
    const std::string ir_direct = emitOne(comps, direct, &st_direct);
    LIFT_CHECK(ir_direct.find("call i32 @lift_clock_ms_direct(i32 7, i32 4563136, i32 %") !=
               std::string::npos);
    LIFT_CHECK(ir_direct.find("declare i32 @lift_clock_ms_direct(i32, i32, i32, ptr, ptr)") !=
               std::string::npos);
    LIFT_CHECK(ir_direct.find("@lift_shim_reg") == std::string::npos);
    LIFT_CHECK(ir_direct.find("@lift_dyn") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_direct.s7_call_clock_direct), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_direct.s7_call_import_reg), 0);
    LIFT_CHECK(st_direct.used_lift_clock_ms_direct);

    // ---- direct-ir-off：清空 `clock_direct_sites` ⇒ 与 A-only **逐字节相同** ----
    lift_test::g_current_case = "lift-shim-import-reg/direct-ir-off";
    GenStructure off = direct;
    off.clock_direct_sites.clear();
    GenEmitStats st_off;
    const std::string ir_off = emitOne(comps, off, &st_off);
    GenEmitStats st_a;
    const std::string ir_a = emitOne(comps, a_only, &st_a);
    LIFT_CHECK(ir_off == ir_a);
    LIFT_CHECK(ir_off.find("@lift_clock_ms_direct") == std::string::npos);
    LIFT_CHECK(ir_off.find("@lift_shim_reg") != std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.s7_call_clock_direct), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.s7_call_import_reg), 1);

    // ---- direct-no-s7 / direct-no-import：两条回退档都不发 direct ----
    lift_test::g_current_case = "lift-shim-import-reg/direct-no-s7";
    GenStructure no_s7 = direct;
    no_s7.enabled = false;
    GenStructure no_s7_a = a_only;
    no_s7_a.enabled = false;
    GenEmitStats st_ns7, st_ns7a;
    const std::string ir_ns7 = emitOne(comps, no_s7, &st_ns7);
    const std::string ir_ns7a = emitOne(comps, no_s7_a, &st_ns7a);
    LIFT_CHECK(ir_ns7 == ir_ns7a);
    LIFT_CHECK(ir_ns7.find("@lift_clock_ms_direct") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_ns7.s7_call_clock_direct), 0);

    lift_test::g_current_case = "lift-shim-import-reg/direct-no-import";
    GenStructure no_imp = direct;
    no_imp.enable_shim_import = false;
    GenStructure no_imp_a = a_only;
    no_imp_a.enable_shim_import = false;
    GenEmitStats st_ni, st_nia;
    const std::string ir_ni = emitOne(comps, no_imp, &st_ni);
    const std::string ir_nia = emitOne(comps, no_imp_a, &st_nia);
    LIFT_CHECK(ir_ni == ir_nia);
    LIFT_CHECK(ir_ni.find("@lift_clock_ms_direct") == std::string::npos);
    LIFT_CHECK(ir_ni.find("@lift_shim_reg") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_ni.s7_call_clock_direct), 0);

    std::printf("IR(direct): hit direct=%zu reg=%zu dyn=%zu / off==A=%d / no-s7==A=%d / no-import==A=%d\n",
                countOf(ir_direct, "@lift_clock_ms_direct"), countOf(ir_direct, "@lift_shim_reg"),
                countOf(ir_direct, "@lift_dyn"), static_cast<int>(ir_off == ir_a),
                static_cast<int>(ir_ns7 == ir_ns7a), static_cast<int>(ir_ni == ir_nia));
}

// ---------------------------------------------------------------------------------------
// ④b Peek direct（2026-11-30）：**绝对槽**站点的 `@lift_peek_direct` IR 形状与四个回退档
// ---------------------------------------------------------------------------------------
std::vector<GenComponent> mkCallAbsFixture() {
    constexpr std::uint32_t kAbsResume = kRoot + 6u;  // = call 的 resume（len=6）
    std::vector<GenComponent> comps(1);
    GenComponent& c = comps[0];
    c.root = kRoot;
    c.entries = {kRoot, kAbsResume};
    GenBlock call_block;
    call_block.ea = kRoot;
    call_block.terminated = true;
    call_block.insns.push_back(mkCallAbs(kRoot, 6, kSlot));
    c.blocks.emplace(kRoot, std::move(call_block));
    GenBlock ret_block;
    ret_block.ea = kAbsResume;
    ret_block.terminated = true;
    ret_block.insns.push_back(mkInsn(kAbsResume, 1, Op::Ret));
    c.blocks.emplace(kAbsResume, std::move(ret_block));
    return comps;
}

// 与 `lift_gen.cpp` 的填表同一口径（只认 import 下标；夹具里直接给下标）。
void markPeekDirect(GenStructure* s, std::uint32_t idx = kImportIdx) {
    s->peek_direct_imports.insert(idx);
}

void casePeekDirectIrShape() {
    const std::vector<GenComponent> comps = mkCallAbsFixture();
    const StructResult sr = analyze(comps);
    // 绝对槽站点不在 A 的 `call r` 表里（两张表互不覆盖）。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sr.import_call_sites.size()), 0);

    GenStructure base = mkStructureFrom(comps, sr);  // = 今天 B2′ 的产物（@lift_shim_import）
    GenStructure direct = base;
    markPeekDirect(&direct);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(direct.peek_direct_imports.size()), 1);

    // ---- peek-direct-ir-hit：绝对槽 + 下标命中 ⇒ `@lift_peek_direct` + `declare`，不发 import/dyn ----
    lift_test::g_current_case = "lift-shim-import-reg/peek-direct-ir-hit";
    GenEmitStats st_direct;
    const std::string ir_direct = emitOne(comps, direct, &st_direct);
    LIFT_CHECK(ir_direct.find("call i32 @lift_peek_direct(i32 7, i32 4563136, ptr %st, ptr %cpu)") !=
               std::string::npos);
    LIFT_CHECK(ir_direct.find("declare i32 @lift_peek_direct(i32, i32, ptr, ptr)") !=
               std::string::npos);
    LIFT_CHECK(ir_direct.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK(ir_direct.find("@lift_dyn") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_direct.s7_call_peek_direct), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_direct.s7_call_import), 0);
    LIFT_CHECK(st_direct.used_lift_peek_direct);

    // ---- peek-direct-ir-off：清空集合 ⇒ 与 B2′-only **逐字节相同** ----
    lift_test::g_current_case = "lift-shim-import-reg/peek-direct-ir-off";
    GenStructure off = direct;
    off.peek_direct_imports.clear();
    GenEmitStats st_off;
    const std::string ir_off = emitOne(comps, off, &st_off);
    GenEmitStats st_base;
    const std::string ir_base = emitOne(comps, base, &st_base);
    LIFT_CHECK(ir_off == ir_base);
    LIFT_CHECK(ir_off.find("@lift_peek_direct") == std::string::npos);
    LIFT_CHECK(ir_off.find("@lift_shim_import") != std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.s7_call_peek_direct), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_off.s7_call_import), 1);

    // ---- peek-direct-ir-not-in-set：集合里是别的下标 ⇒ 仍走 @lift_shim_import（选择器不是"所有槽"）----
    lift_test::g_current_case = "lift-shim-import-reg/peek-direct-ir-not-in-set";
    GenStructure other = base;
    markPeekDirect(&other, kImportIdx + 1u);
    GenEmitStats st_other;
    const std::string ir_other = emitOne(comps, other, &st_other);
    LIFT_CHECK(ir_other == ir_base);
    LIFT_CHECK(ir_other.find("@lift_peek_direct") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_other.s7_call_peek_direct), 0);

    // ---- peek-direct-ir-no-s7 / -no-import：两条回退档都不发 direct（逐字节 == A-only 同档）----
    lift_test::g_current_case = "lift-shim-import-reg/peek-direct-ir-no-s7";
    GenStructure no_s7 = direct;
    no_s7.enabled = false;
    GenStructure no_s7_base = base;
    no_s7_base.enabled = false;
    GenEmitStats st_ns7, st_ns7b;
    const std::string ir_ns7 = emitOne(comps, no_s7, &st_ns7);
    const std::string ir_ns7b = emitOne(comps, no_s7_base, &st_ns7b);
    LIFT_CHECK(ir_ns7 == ir_ns7b);
    LIFT_CHECK(ir_ns7.find("@lift_peek_direct") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_ns7.s7_call_peek_direct), 0);

    lift_test::g_current_case = "lift-shim-import-reg/peek-direct-ir-no-import";
    GenStructure no_imp = direct;
    no_imp.enable_shim_import = false;
    GenStructure no_imp_base = base;
    no_imp_base.enable_shim_import = false;
    GenEmitStats st_ni, st_nib;
    const std::string ir_ni = emitOne(comps, no_imp, &st_ni);
    const std::string ir_nib = emitOne(comps, no_imp_base, &st_nib);
    LIFT_CHECK(ir_ni == ir_nib);
    LIFT_CHECK(ir_ni.find("@lift_peek_direct") == std::string::npos);
    LIFT_CHECK(ir_ni.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_ni.s7_call_peek_direct), 0);

    std::printf("IR(peek direct): hit peek=%zu import=%zu dyn=%zu / off==B2'=%d / other==B2'=%d "
                "/ no-s7==B2'=%d / no-import==B2'=%d\n",
                countOf(ir_direct, "@lift_peek_direct"), countOf(ir_direct, "@lift_shim_import"),
                countOf(ir_direct, "@lift_dyn"), static_cast<int>(ir_off == ir_base),
                static_cast<int>(ir_other == ir_base), static_cast<int>(ir_ns7 == ir_ns7b),
                static_cast<int>(ir_ni == ir_nib));
}

// ---------------------------------------------------------------------------------------
// ⑤ direct-clock：运行期（合成 PeImage + 真 bind()；`lift_shim_id` 作差分对照）
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kDirectMarkerEa = kImageBase + 0x11000u;
constexpr std::uint32_t kDirectRetEa = 0x00402000u;

bool setupDirectMachine(lift::Machine& m, const lift::ShimDef** d0, const lift::ShimDef** d1) {
    std::string err;
    LIFT_CHECK(m.initBare(&err));
    LIFT_CHECK(m.prepareStack(&err));
    lift::registerTimeShims(m.shims());
    lift::PeImage img;
    img.image_base = kImageBase;
    img.imports.resize(2);
    img.imports[0].module = "WINMM.dll";
    img.imports[0].name = "timeGetTime";
    img.imports[0].iat_rva = kIatEa - kImageBase;
    img.imports[1].module = "WINMM.dll";
    img.imports[1].name = "timeBeginPeriod";
    img.imports[1].iat_rva = kIatEa - kImageBase + 4u;
    const std::uint32_t zeros[2] = {0u, 0u};
    LIFT_CHECK(m.placeData(kIatEa, zeros, sizeof(zeros), &err));
    LIFT_CHECK(m.placeData(kDirectMarkerEa, zeros, sizeof(zeros), &err));
    LIFT_CHECK(m.shims().bind(m.mem(), img, kStubPage, kShimSlots, &err));
    *d0 = m.shims().byImportIndex(0);
    *d1 = m.shims().byImportIndex(1);
    LIFT_CHECK(*d0 != nullptr && *d1 != nullptr);
    return *d0 != nullptr && *d1 != nullptr;
}

struct CpuSnap {
    std::uint32_t r[8];
    std::uint32_t eflags;
    std::uint32_t eip;
    std::uint64_t insns;
    LiftRegs regs;
};

CpuSnap snapOf(const lift::X86& cpu, const LiftRegs& regs) {
    CpuSnap s{};
    for (int i = 0; i < 8; ++i) s.r[i] = cpu.r[i];
    s.eflags = cpu.eflags;
    s.eip = cpu.eip;
    s.insns = cpu.insns;
    s.regs = regs;
    return s;
}

void checkSameSnap(const CpuSnap& a, const CpuSnap& b) {
    for (int i = 0; i < 8; ++i) LIFT_CHECK_EQ_U32(a.r[i], b.r[i]);
    LIFT_CHECK_EQ_U32(a.eflags, b.eflags);
    LIFT_CHECK_EQ_U32(a.eip, b.eip);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(a.insns), static_cast<std::int64_t>(b.insns));
    for (int i = 0; i < 8; ++i) LIFT_CHECK_EQ_U32(a.regs.r[i], b.regs.r[i]);
    LIFT_CHECK_EQ_U32(a.regs.eflags, b.regs.eflags);
}

void caseDirectRuntime() {
    // ---- direct-diff：同状态两臂 = `lift_shim_id` vs `lift_clock_ms_direct` ----
    lift_test::g_current_case = "lift-shim-import-reg/direct-diff";
    lift::Machine m;
    const lift::ShimDef* d0 = nullptr;
    const lift::ShimDef* d1 = nullptr;
    if (!setupDirectMachine(m, &d0, &d1)) return;
    const std::uint32_t slot0 = kIatEa;
    const std::uint32_t slot1 = kIatEa + 4u;
    m.mem().wr32(slot0, d0->stub_ea);
    m.mem().wr32(slot1, d1->stub_ea);
    lift::X86& cpu = m.cpu();
    const std::uint32_t stack_ea = m.layout().stack_top - 8u;

    auto reset = [&](LiftRegs& regs) {
        cpu.r[0] = 0x11111111u;
        cpu.r[1] = 0x22222222u;
        cpu.r[2] = 0x33333333u;
        cpu.r[3] = 0x44444444u;
        cpu.r[4] = stack_ea;
        cpu.r[5] = 0x66666666u;
        cpu.r[6] = 0x77777777u;
        cpu.r[7] = 0x88888888u;
        cpu.eflags = 0x246u;
        cpu.eip = 0x00402FFFu;
        cpu.insns = 1000u;
        cpu.running = true;
        cpu.stop_why = nullptr;
        for (int i = 0; i < 8; ++i) regs.r[i] = cpu.r[i];
        regs.eflags = cpu.eflags;
        m.mem().wr32(stack_ea, kDirectRetEa);
        m.mem().wr32(kDirectMarkerEa, 0xA5A5A5A5u);
    };

    cpu.clock->freeze();  // 两臂的 `nowMs()` 逐位相同（差分判据的前提）
    const std::uint64_t cc0 = lift::shimCallCount(*d0);
    LiftRegs regs_a{};
    reset(regs_a);
    const std::uint32_t ret_a = ::lift_shim_id(d0->id + 1u, d0->stub_ea, &regs_a, &cpu);
    const CpuSnap snap_a = snapOf(cpu, regs_a);
    const std::uint32_t mem_a = m.mem().rd32(kDirectMarkerEa);
    const std::uint32_t stack_a = m.mem().rd32(stack_ea);

    LiftRegs regs_b{};
    reset(regs_b);
    const lift::ShimImportReadout rb0 = lift::shimImportReadout();
    lift::guestToken().arm(false);  // 令牌判据：direct 仍必须取 GuestToken
    const std::uint32_t ret_b =
        ::lift_clock_ms_direct(0u, slot0, d0->stub_ea, &regs_b, &cpu);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::guestToken().violations()), 0);
    lift::guestToken().disarm();
    const lift::ShimImportReadout rb1 = lift::shimImportReadout();
    const CpuSnap snap_b = snapOf(cpu, regs_b);
    const std::uint32_t mem_b = m.mem().rd32(kDirectMarkerEa);
    const std::uint32_t stack_b = m.mem().rd32(stack_ea);
    cpu.clock->unfreeze();

    LIFT_CHECK_EQ_U32(ret_a, kDirectRetEa);
    LIFT_CHECK_EQ_U32(ret_b, kDirectRetEa);
    checkSameSnap(snap_a, snap_b);
    LIFT_CHECK_EQ_U32(mem_a, mem_b);
    LIFT_CHECK_EQ_U32(stack_a, stack_b);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d0) - cc0), 2);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rb1.clock_direct - rb0.clock_direct), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rb1.clock_fast - rb0.clock_fast), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rb1.clock_direct_slow - rb0.clock_direct_slow), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rb1.generic - rb0.generic), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rb1.fallback - rb0.fallback), 0);

    // ---- direct-gate-mismatch：闸门拒绝 ⇒ 唯一回退 `lift_dyn(regv)` ----
    lift_test::g_current_case = "lift-shim-import-reg/direct-gate-mismatch";
    lift::liftDynLookup = &fakeDynLookup;
    auto expectFallback = [&](std::uint32_t idx, std::uint32_t slot, std::uint32_t regv) {
        LiftRegs regs{};
        reset(regs);
        g_dyn_calls = 0;
        g_dyn_ea = 0;
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got = ::lift_clock_ms_direct(idx, slot, regv, &regs, &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, kFakeDynValue);
        LIFT_CHECK_EQ_U32(g_dyn_ea, regv);  // 回退目标 = regv，不是槽值 / 不是 idx 的桩
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_calls), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback - r0.fallback), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.clock_direct - r0.clock_direct), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.clock_direct_slow - r0.clock_direct_slow), 0);
    };
    expectFallback(0u, slot0, d1->stub_ea);  // regv != slotv
    m.mem().wr32(slot0, d1->stub_ea);        // 槽漂移
    expectFallback(0u, slot0, d0->stub_ea);
    m.mem().wr32(slot0, d0->stub_ea);
    expectFallback(999u, slot0, d0->stub_ea);  // idx 越界
    lift::liftShimImportOff = true;            // 运行期关档
    expectFallback(0u, slot0, d0->stub_ea);
    lift::liftShimImportOff = false;
    lift::liftDynLookup = nullptr;

    // ---- direct-slow-*：gate 命中但不执行快叶子 ⇒ 返回 stub、寄存器一字不动 ----
    auto expectSlow = [&](std::uint32_t idx, std::uint32_t slot, std::uint32_t regv,
                          std::uint32_t expected_stub) {
        LiftRegs regs{};
        reset(regs);
        const CpuSnap before = snapOf(cpu, regs);
        const std::uint64_t cc_before = lift::shimCallCount(*d0);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got = ::lift_clock_ms_direct(idx, slot, regv, &regs, &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, expected_stub);
        checkSameSnap(before, snapOf(cpu, regs));
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d0) - cc_before), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.clock_direct_slow - r0.clock_direct_slow), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.clock_direct - r0.clock_direct), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback - r0.fallback), 0);
    };

    lift_test::g_current_case = "lift-shim-import-reg/direct-slow-trace";
    lift::liftAotShimTrace = true;
    expectSlow(0u, slot0, d0->stub_ea, d0->stub_ea);
    lift::liftAotShimTrace = false;

    lift_test::g_current_case = "lift-shim-import-reg/direct-slow-no-fast";
    lift::liftClockDirectOff = true;
    expectSlow(0u, slot0, d0->stub_ea, d0->stub_ea);
    lift::liftClockDirectOff = false;

    lift_test::g_current_case = "lift-shim-import-reg/direct-slow-clock-null";
    cpu.clock = nullptr;
    expectSlow(0u, slot0, d0->stub_ea, d0->stub_ea);
    cpu.clock = &m.clock();

    // `def->fast != ClockMs`（timeBeginPeriod）⇒ 同一个慢路（交回 trampoline 走 generic shim）。
    lift_test::g_current_case = "lift-shim-import-reg/direct-slow-fast-none";
    expectSlow(1u, slot1, d1->stub_ea, d1->stub_ea);

    // ---- direct-nonalias：`st` 是真 LiftRegs ⇒ 调用前 st→cpu、调用后 cpu→st ----
    lift_test::g_current_case = "lift-shim-import-reg/direct-nonalias";
    {
        LiftRegs regs{};
        reset(regs);
        // 故意让 st 与 cpu 不同 ⇒ "只碰 cpu、不搬运"会在这里红。
        regs.r[3] = 0xAAAAAAAAu;
        cpu.r[3] = 0xBBBBBBBBu;
        regs.eflags = 0x0111u;
        cpu.eflags = 0x0222u;
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got = ::lift_clock_ms_direct(0u, slot0, d0->stub_ea, &regs, &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, kDirectRetEa);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.clock_direct - r0.clock_direct), 1);
        LIFT_CHECK_EQ_U32(cpu.r[3], 0xAAAAAAAAu);  // st→cpu 发生了
        LIFT_CHECK_EQ_U32(cpu.eflags, 0x0111u);
        LIFT_CHECK_EQ_U32(regs.r[0], cpu.eax());  // cpu→st 发生了
        LIFT_CHECK_EQ_U32(regs.r[4], cpu.esp());
        LIFT_CHECK_EQ_U32(regs.eflags, cpu.eflags);
    }

    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::liftClockDirectMaxGapCount.load()), 0);
}

}  // namespace

int main() {
    using namespace lift_test;

    g_current_case = "lift-shim-import-reg";
    caseIrShape();
    caseAnalysisMeet();
    caseRuntimeGate();
    caseDirectIrShape();
    casePeekDirectIrShape();
    caseDirectRuntime();

    return finish("lift-shim-import-reg");
}
