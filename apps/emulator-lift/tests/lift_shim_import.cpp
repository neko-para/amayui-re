// emulator-lift · B2′（`call [IAT 槽]` 生成期直呼）+ C（`timeGetTime` 全内联）的守卫
//
// ★ 判据（红了意味着什么）：
//   ① **IR 形状**（合成 `GenComponent`，不读 PE / 不用 clang）：
//      · 命中 `GenStructure::import_slots` 的 `call [绝对槽]` ⇒ `call i32 @lift_shim_import(i32 idx,
//        i32 slot_ea, ptr %st, ptr %cpu)` + `declare`，且**不发** `@lift_dyn`、**不读槽**（少一次 load）；
//      · 未命中 / 表被关 ⇒ 原样 `@lift_dyn`（槽照读）；
//      · `--no-s7`（`enabled=false`）⇒ `ret i32 %dyn`，且全文 == `enable_shim_import=false` 的全文
//        （新机制在那一档**完全不出现**，逐字节）；
//      · 脚本派发 EA ⇒ `lift_instr_hook` 仍在，且**在** `@lift_shim_import` 之前（两条分支都发）。
//   ② **运行期逐位差分**（合成 `PeImage` + **真** `bind()`；8 GPR + EFLAGS + `%st` 镜像 + insns +
//      eip + `esp` + guest 内存 + `call_count`）：新路 `lift_shim_import` 与老路
//      （`lift_shim_id` / `lift_dyn`）在**同一条 trampoline 裁决**之后到达同一个状态。
//      覆盖：ClockMs 快路径 / 定时器闸门 / `--no-shim-clock-fast` / `def.fast` 被改回 None /
//      普通 stdcall 1 参 shim / `take_control` / `fn == nullptr` / 槽被改写 / 槽改成另一个桩 /
//      idx 越界 / `shims == nullptr` / `cpu.mem == nullptr`。
//   ③ **审计**：本文件顺带把「`img.imports[i]` ⇔ `bind()` 第 i 个槽」变成实测判据
//      （生成期写进 IR 的 `idx` 就是这个下标）。
//
// ★ 为什么必须同时有 ① 与 ②：
//   · ① 抓"发射形状"（改回 `lift_dyn` 之后 guest 可见语义一个字都不变 ⇒ 只有文本抓得住）；
//   · ② 抓"直呼与老路等价"（`idx` 错位 / 槽闸门短路 / 快路径前提丢失都只在**运行期**显形）。
//
// ★ 档位 = **pure**（顶层无条件 `add_test`；不读 PE / `.lst` / clang ⇒ 毫秒级，`AGENTS.md` §12.4）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "aot/lift_gen_emit.h"
#include "check.h"
#include "runtime/image.h"
#include "runtime/guest_token.h"  // M2′ 的令牌不变量（`shim.invoke` 检查点）
#include "runtime/insn.h"
#include "runtime/control_input.h"    // M4：控制层在快路径上仍要走读点
#include "runtime/host_window.h"      // M4：消息队列 / 读点观察者
#include "runtime/lift_abi.h"
#include "runtime/machine.h"
#include "runtime/read_point.h"       // M4：插件观察者的令牌用例
#include "runtime/shim_clock_fast.h"  // M2′：trampoline shim 分支的判据 + 执行叶子
#include "runtime/shim_peek_fast.h"   // M4：PeekMessageA 直呼快路径（判据 + 执行叶子）
#include "runtime/shims.h"
#include "runtime/x86.h"
#include "shims/register.h"

namespace {

using lift::Cond;
using lift::Conv;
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

// ---------------------------------------------------------------------------------------
// ① 合成 IR 夹具（照 `tests/emit_edges.cpp` 的形状；EA 都是编造的）
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kRoot = 0x00401000u;
constexpr std::uint32_t kResume = 0x00401006u;
constexpr std::uint32_t kSlot = 0x0045A0C0u;
constexpr std::uint32_t kImportIdx = 7u;

Insn mkInsn(std::uint32_t ea, std::uint8_t len, Op op) {
    Insn in{};
    in.ea = ea;
    in.length = len;
    in.op = op;
    in.mnemonic = "synthetic";
    return in;
}

// `call [abs]`：绝对 IAT 槽形态（`decode.cpp` 的 `absolute` = base/index 都空 + 只有 disp）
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

std::vector<GenComponent> mkComps(std::uint32_t root, std::uint32_t resume, std::uint8_t call_len) {
    std::vector<GenComponent> comps(1);
    GenComponent& c = comps[0];
    c.root = root;
    c.entries = {root, resume};
    GenBlock call_block;
    call_block.ea = root;
    call_block.terminated = true;
    call_block.insns.push_back(mkCallAbs(root, call_len, kSlot));
    c.blocks.emplace(root, std::move(call_block));
    GenBlock ret_block;
    ret_block.ea = resume;
    ret_block.terminated = true;
    ret_block.insns.push_back(mkInsn(resume, 1, Op::Ret));
    c.blocks.emplace(resume, std::move(ret_block));
    return comps;
}

GenStructure mkStructure() {
    GenStructure s;
    s.enabled = true;
    s.structured_roots = {kRoot};
    s.import_slots = {{kSlot, kImportIdx}};
    s.enable_shim_import = true;
    return s;
}

std::string emitOne(const std::vector<GenComponent>& comps, const GenStructure& structure,
                    GenEmitStats* stats) {
    std::set<std::uint32_t> entries;
    for (const GenComponent& c : comps) entries.insert(c.entries.begin(), c.entries.end());
    std::vector<GenUnsupported> unsupported;
    std::string ir;
    const bool ok = lift::aot::emitModule(comps, entries, /*dropped=*/{}, GenClosureStats{}, structure,
                                         &ir, stats, &unsupported);
    LIFT_CHECK(ok);
    LIFT_CHECK(unsupported.empty());
    return ir;
}

std::size_t countOf(const std::string& text, const std::string& needle) {
    if (needle.empty()) return 0;
    std::size_t n = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
    return n;
}

void caseIrShape() {
    lift_test::g_current_case = "lift-shim-import/ir-hit";
    // ---- 组 1：命中 ⇒ 一条直呼 + declare，且不读槽、不发 lift_dyn ----
    GenEmitStats st_hit;
    const std::string ir_hit = emitOne(mkComps(kRoot, kResume, 6), mkStructure(), &st_hit);
    const std::string hit_call =
        "call i32 @lift_shim_import(i32 7, i32 4563136, ptr %st, ptr %cpu)";
    LIFT_CHECK(ir_hit.find(hit_call) != std::string::npos);
    LIFT_CHECK(ir_hit.find("declare i32 @lift_shim_import(i32, i32, ptr, ptr)") != std::string::npos);
    LIFT_CHECK(ir_hit.find("@lift_dyn") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_hit.s7_call_import), 1);
    LIFT_CHECK(st_hit.used_lift_shim_import);

    lift_test::g_current_case = "lift-shim-import/ir-miss";
    // ---- 组 2：表里没有该槽 ⇒ 仍 `lift_dyn`（槽照读；比组 1 多**一次** load）----
    GenStructure miss_structure = mkStructure();
    miss_structure.import_slots.clear();
    GenEmitStats st_miss;
    const std::string ir_miss = emitOne(mkComps(kRoot, kResume, 6), miss_structure, &st_miss);
    LIFT_CHECK(ir_miss.find("call i32 @lift_dyn(ptr %cpu, ptr %st, i32 ") != std::string::npos);
    LIFT_CHECK(ir_miss.find("declare i32 @lift_dyn(ptr, ptr, i32)") != std::string::npos);
    LIFT_CHECK(ir_miss.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_miss.s7_call_import), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(countOf(ir_hit, "load i32, ptr")) + 1,
                      static_cast<std::int64_t>(countOf(ir_miss, "load i32, ptr")));

    lift_test::g_current_case = "lift-shim-import/ir-no-s7";
    // ---- 组 3：`--no-s7` ⇒ 旧形状，且全文 == `enable_shim_import=false` 的全文（逐字节）----
    GenStructure no_s7 = mkStructure();
    no_s7.enabled = false;
    GenEmitStats st_no_s7;
    const std::string ir_no_s7 = emitOne(mkComps(kRoot, kResume, 6), no_s7, &st_no_s7);
    LIFT_CHECK(ir_no_s7.find("ret i32 %") != std::string::npos);
    LIFT_CHECK(ir_no_s7.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_no_s7.s7_call_import), 0);

    GenStructure import_off = mkStructure();
    import_off.enabled = false;             // 同一档（`--no-s7`）里只翻新机制的开关
    import_off.enable_shim_import = false;
    GenEmitStats st_off;
    const std::string ir_off = emitOne(mkComps(kRoot, kResume, 6), import_off, &st_off);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ir_no_s7.size()),
                      static_cast<std::int64_t>(ir_off.size()));
    LIFT_CHECK(ir_no_s7 == ir_off);  // 逐字节：新机制在 `--no-s7` 档完全不出现
    LIFT_CHECK(ir_off.find("@lift_shim_import") == std::string::npos);
    LIFT_CHECK(ir_off.find("ret i32 %") != std::string::npos);

    lift_test::g_current_case = "lift-shim-import/ir-instr-hook";
    // ---- 组 4：脚本派发 EA（`kScriptDispatchEas[1]`）⇒ 钩子在直呼**之前** ----
    constexpr std::uint32_t kDispatchEa = 0x0041284Au;
    constexpr std::uint32_t kDispatchResume = 0x00412850u;
    GenStructure hook_structure = mkStructure();
    hook_structure.structured_roots = {kDispatchEa};
    GenEmitStats st_hook;
    const std::string ir_hook = emitOne(mkComps(kDispatchEa, kDispatchResume, 2), hook_structure, &st_hook);
    const std::size_t at_hook = ir_hook.find("call void @lift_instr_hook(ptr %cpu)");
    const std::size_t at_import = ir_hook.find("@lift_shim_import(i32 7,");
    LIFT_CHECK(at_hook != std::string::npos);
    LIFT_CHECK(at_import != std::string::npos);
    LIFT_CHECK(at_hook < at_import);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st_hook.s7_instr_hook_sites), 1);
    LIFT_CHECK(st_hook.used_instr_hook);
    std::printf("IR: hit=%zu load / miss=%zu load / no-s7==off=%d / hook@%zu<import@%zu\n",
                countOf(ir_hit, "load i32, ptr"), countOf(ir_miss, "load i32, ptr"),
                static_cast<int>(ir_no_s7 == ir_off), at_hook, at_import);
}

// ---------------------------------------------------------------------------------------
// ② 运行期差分：合成 PeImage + 真 bind()
// ---------------------------------------------------------------------------------------
constexpr std::uint32_t kImageBase = 0x00400000u;
constexpr std::uint32_t kIatRva0 = 0x10000u;  // ⇒ IAT 槽 EA = 0x00410000
constexpr std::uint32_t kIatEa = kImageBase + kIatRva0;
constexpr std::uint32_t kStubPage = 0x7FFE2000u;
constexpr std::uint32_t kShimSlots = 1024u;   // ★ 不是 64：bind 还会给所有"已登记但没桩"的条目发 extras
// ★ 栈顶**跟随 `GuestLayout`**（不是合成夹具自己的地址）：本夹具走 `Machine::prepareStack()`，
//   提交的就是生产栈区间；旧字面量 `0x70000000` 在栈下移后成了**未提交页**（写 [esp] 即 fault）。
constexpr std::uint32_t kStackTop = lift::GuestLayout{}.stack_top;
constexpr std::uint32_t kResumeEa = 0x00401456u;
constexpr std::uint32_t kRewritten = 0x00401234u;
// ★ M4：`PeekMessageA` 的出参缓冲（28 B = WinMessage 的 7 个 dword）+ 两个 hwnd。
constexpr std::uint32_t kMsgEa = 0x00420000u;
constexpr std::uint8_t kMsgSentinel = 0xA5u;
constexpr std::uint32_t kHwndA = 0x00010001u;
constexpr std::uint32_t kHwndB = 0x00010002u;
constexpr std::uint32_t kWmApp = 0x8000u;
constexpr std::uint32_t kWmQuitMsg = 0x0012u;

// 假时钟（`setRawNowForTest`）：固定读数 ⇒ 两臂读到同一个 ms。
std::uint64_t fixedRawNow100ns() { return 12345678901234ull; }

// `take_control` 导入：自己安排下一条 esp / eip（`invokePrepared` 不再弹参 / 不写 eip）。
void shimTakeCtl(lift::X86& cpu, lift::ShimCall& call) {
    call.result = 0xA5A5A5A5u;
    call.take_control = true;
    cpu.esp() = 0x00600000u;
    cpu.eip = 0x00ABCDEFu;
}

// ★ Peek direct 的两个桩（替换 `PeekMessageA` 的 `fn`，`fast` 仍是 `PeekDirect`）：
//   ① take_control：直接返回 `cpu.eip` 那条分支（旧路 `invokePrepared` 同序）；
//   ② fault：把 `running` 置 false（= `writeMsg` 的 guest 缓冲 fault 那一条）。契约要求
//      `lift_peek_direct` 返回 `kLiftHalt`（⛔ 不是 resume —— 那是"fault 之后继续跑 guest"）。
void shimPeekTakeCtl(lift::X86& cpu, lift::ShimCall& call) {
    call.result = 0x5A5A5A5Au;
    call.take_control = true;
    cpu.esp() = 0x00600010u;
    cpu.eip = 0x00ABCDF0u;
}

void shimPeekFault(lift::X86& cpu, lift::ShimCall&) {
    cpu.running = false;
    cpu.stop_why = "fixture: peek writeMsg fault";
}

// 新路（"返回桩 EA"）之后 trampoline 的那**一步**（形状照 `aot_run.cpp:877-963`）。
std::uint32_t trampolineStep(lift::ShimRegistry& shims, lift::X86& cpu, LiftRegs* regs,
                             std::uint32_t ea) {
    if (ea == ::kLiftHalt) return ea;
    const std::uint32_t off = ea - shims.stubPage();
    if (off < shims.stubSlots() * 4u) {
        const lift::ShimDef* d = shims.byStubEa(ea);
        const std::uint32_t id1 = d != nullptr ? d->id + 1u : 0u;
        return ::lift_shim_id(id1, ea, regs, &cpu);
    }
    return ea;  // 派发表之外 ⇒ 生产里是 decode-error；本用例只为比较"同一条裁决"
}

struct Snap {
    std::uint32_t next_ea = 0;
    std::uint32_t r[8] = {};
    std::uint32_t eflags = 0;
    std::uint32_t eip = 0;
    std::uint64_t insns = 0;
    bool running = false;
    unsigned stop_kind = 0;
    std::string stop_why;
    std::uint64_t call_count = 0;
    std::uint32_t lr[8] = {};  // `%st`（LiftRegs 镜像）—— 非别名调用方拿到的就是它
    std::uint32_t leflags = 0;
    std::vector<std::uint32_t> mem;  // IAT 4 槽 + 栈窗口 8 dword
};

struct Rig {
    lift::Machine m;
    std::string err;
    lift::PeImage img;
    std::uint32_t slot[5] = {};
    std::uint64_t calls_at_arm = 0;  // 每臂开始时的 `winmm!timeGetTime` 调用数（差分用）
};

void snapshot(const Rig& rig, const LiftRegs& regs, std::uint32_t next_ea, Snap* out) {
    const lift::X86& cpu = rig.m.cpu();
    out->next_ea = next_ea;
    for (int i = 0; i < 8; ++i) {
        out->r[i] = cpu.r[i];
        out->lr[i] = regs.r[i];
    }
    out->eflags = cpu.eflags;
    out->leflags = regs.eflags;
    out->eip = cpu.eip;
    out->insns = cpu.insns;
    out->running = cpu.running;
    out->stop_kind = static_cast<unsigned>(cpu.stop_kind);
    out->stop_why = cpu.stop_why != nullptr ? cpu.stop_why : "";
    const lift::ShimDef* d0 = rig.m.shims().byImportIndex(0);
    out->call_count = d0 != nullptr ? lift::shimCallCount(*d0) - rig.calls_at_arm : 0;
    out->mem.clear();
    for (int i = 0; i < 5; ++i) out->mem.push_back(rig.m.mem().rd32(kIatEa + 4u * static_cast<std::uint32_t>(i)));
    for (int i = 0; i < 8; ++i) {
        out->mem.push_back(rig.m.mem().rd32(kStackTop - 0x40u + 4u * static_cast<std::uint32_t>(i)));
    }
}

void expectSame(const char* label, const Snap& o, const Snap& n) {
    bool ok = o.next_ea == n.next_ea && o.eflags == n.eflags && o.leflags == n.leflags &&
              o.eip == n.eip && o.insns == n.insns && o.running == n.running &&
              o.stop_kind == n.stop_kind && o.stop_why == n.stop_why &&
              o.call_count == n.call_count && o.mem == n.mem;
    for (int i = 0; i < 8; ++i) ok = ok && o.r[i] == n.r[i] && o.lr[i] == n.lr[i];
    if (!ok) {
        std::fprintf(stderr,
                     "  [%s] old next=%08X eax=%08X esp=%08X eip=%08X insns=%llu run=%d why=%s calls=%llu\n"
                     "  [%s] new next=%08X eax=%08X esp=%08X eip=%08X insns=%llu run=%d why=%s calls=%llu\n",
                     label, o.next_ea, o.r[0], o.r[4], o.eip,
                     static_cast<unsigned long long>(o.insns), static_cast<int>(o.running),
                     o.stop_why.c_str(), static_cast<unsigned long long>(o.call_count), label,
                     n.next_ea, n.r[0], n.r[4], n.eip, static_cast<unsigned long long>(n.insns),
                     static_cast<int>(n.running), n.stop_why.c_str(),
                     static_cast<unsigned long long>(n.call_count));
    }
    LIFT_CHECK(ok);  // 一条断言：任一格不同就红，并打出两边的完整状态
}

// 每次（两臂各自）都要把"调用前状态"铺成同一份。
void armState(Rig& rig, LiftRegs* regs) {
    lift::X86& cpu = rig.m.cpu();
    for (int i = 0; i < 8; ++i) cpu.r[i] = 0x11000000u + 0x1111u * static_cast<std::uint32_t>(i);
    cpu.eflags = 0x246u;             // CF/IF（不碰 FPU/EFLAGS 的那条判据）
    cpu.eip = 0x00DEAD00u;
    cpu.insns = 777;
    cpu.running = true;
    cpu.stop_kind = lift::HostStopKind::None;
    cpu.stop_why = nullptr;
    cpu.shim.timers.clear();
    cpu.esp() = kStackTop - 0x40u;
    rig.m.mem().wr32(cpu.esp(), kResumeEa);       // [esp] = 返回地址
    rig.m.mem().wr32(cpu.esp() + 4u, 0u);         // [esp+4] = stdcall 第 1 参（timeBeginPeriod）
    for (int i = 2; i < 16; ++i) rig.m.mem().wr32(cpu.esp() + 4u * static_cast<std::uint32_t>(i), 0u);
    for (int i = 0; i < 5; ++i) {
        const lift::ShimDef* d = rig.m.shims().byImportIndex(static_cast<std::uint32_t>(i));
        rig.m.mem().wr32(rig.slot[i], d != nullptr ? d->stub_ea : 0u);
    }
    for (int i = 0; i < 8; ++i) regs->r[i] = cpu.r[i];
    regs->eflags = cpu.eflags;
    const lift::ShimDef* d0 = rig.m.shims().byImportIndex(0);
    rig.calls_at_arm = d0 != nullptr ? lift::shimCallCount(*d0) : 0;
}

bool setupRig(Rig* rig) {
    if (!rig->m.initBare(&rig->err) || !rig->m.prepareStack(&rig->err)) return false;
    // ★ 只注册时间族（`winmm!timeGetTime` / `timeBeginPeriod` …）+ 两条合成项。
    //   ⛔ 不调 `registerAotShims`（`add` 不幂等；这里要的是可追踪的最小集）。
    lift::registerTimeShims(rig->m.shims());
    // ★ M4：`PeekMessageA` 的真 shim 体（5 参 stdcall）+ 同族的窗口 / 消息泵条目。
    lift::registerUser32WindowShims(rig->m.shims());
    rig->m.shims().add("test", "TakeCtl", Conv::Stdcall, 0, &shimTakeCtl);
    rig->m.shims().addUnimplemented("test", "Gap", "lift-shim-import 夹具：未实现导入");
    // 合成导入表：下标 = 槽序号（`bind()` 按这条顺序分槽）。
    rig->img.image_base = kImageBase;
    rig->img.imports.resize(5);
    rig->img.imports[0].module = "WINMM.dll";
    rig->img.imports[0].name = "timeGetTime";
    rig->img.imports[0].iat_rva = kIatRva0 + 0u;
    rig->img.imports[1].module = "test";
    rig->img.imports[1].name = "TakeCtl";
    rig->img.imports[1].iat_rva = kIatRva0 + 4u;
    rig->img.imports[2].module = "test";
    rig->img.imports[2].name = "Gap";
    rig->img.imports[2].iat_rva = kIatRva0 + 8u;
    rig->img.imports[3].module = "WINMM.dll";
    rig->img.imports[3].name = "timeBeginPeriod";
    rig->img.imports[3].iat_rva = kIatRva0 + 12u;
    // ★ M4：`PeekMessageA`（下标 4 ⇒ 槽 4）。
    rig->img.imports[4].module = "USER32.dll";
    rig->img.imports[4].name = "PeekMessageA";
    rig->img.imports[4].iat_rva = kIatRva0 + 16u;
    for (int i = 0; i < 5; ++i) rig->slot[i] = kIatEa + 4u * static_cast<std::uint32_t>(i);
    const std::uint32_t zeros[5] = {0, 0, 0, 0, 0};
    if (!rig->m.placeData(kIatEa, zeros, sizeof(zeros), &rig->err)) return false;
    return rig->m.shims().bind(rig->m.mem(), rig->img, kStubPage, kShimSlots, &rig->err);
}

void caseDifferential() {
    Rig rig;
    lift_test::g_current_case = "lift-shim-import/bind-synthetic";
    LIFT_CHECK(setupRig(&rig));
    if (!rig.err.empty()) std::fprintf(stderr, "setup: %s\n", rig.err.c_str());
    lift::ShimRegistry& shims = rig.m.shims();
    lift::X86& cpu = rig.m.cpu();
    cpu.clock = &rig.m.clock();
    rig.m.clock().setRawNowForTest(&fixedRawNow100ns);
    // `lift_dyn` 的查找：本夹具要的是"EA 不在派发表 ⇒ 原样返回"那一条契约。
    lift::liftDynLookup = [](std::uint32_t) -> lift::LiftFn { return nullptr; };

    // ---- 审计：`img.imports[i]` ⇔ `bind()` 第 i 个槽（生成期写进 IR 的 idx 就是这个下标）----
    const lift::ShimDef* d0 = shims.byImportIndex(0);
    const lift::ShimDef* d1 = shims.byImportIndex(1);
    const lift::ShimDef* d2 = shims.byImportIndex(2);
    const lift::ShimDef* d3 = shims.byImportIndex(3);
    const lift::ShimDef* d4 = shims.byImportIndex(4);  // M4：PeekMessageA（下标 4）
    LIFT_CHECK(d0 != nullptr && d1 != nullptr && d2 != nullptr && d3 != nullptr && d4 != nullptr);
    LIFT_CHECK(shims.byImportIndex(5) == nullptr);
    LIFT_CHECK(d0->name == "timeGetTime");
    LIFT_CHECK(d1->name == "TakeCtl");
    LIFT_CHECK(d2->name == "Gap" && d2->fn == nullptr);
    LIFT_CHECK(d3->name == "timeBeginPeriod");
    LIFT_CHECK(d4->name == "PeekMessageA");
    LIFT_CHECK_EQ_U32(d0->stub_ea, kStubPage + 0u);
    LIFT_CHECK_EQ_U32(d1->stub_ea, kStubPage + 4u);
    LIFT_CHECK_EQ_U32(d2->stub_ea, kStubPage + 8u);
    LIFT_CHECK_EQ_U32(d3->stub_ea, kStubPage + 12u);
    LIFT_CHECK_EQ_U32(d4->stub_ea, kStubPage + 16u);
    LIFT_CHECK(d0->fast == lift::FastShim::ClockMs);   // 登记期分类（`fastShimFor`）真的落到了 def 上
    LIFT_CHECK(d1->fast == lift::FastShim::None);
    LIFT_CHECK(d4->fast == lift::FastShim::PeekDirect);  // M4：5 参 stdcall 也过了 bind 的登记期检查
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(shims.importCount()), 5);

    LiftRegs regs{};
    Snap oldv;
    Snap newv;

    // ---- A. ClockMs 导入 ⇒ `lift_shim_import` **不执行** shim（2026-11-29 收窄后），
    //         只交回桩 EA；与老路（`lift_shim_id`）在同一个 trampoline 裁决后到达同一状态 ----
    lift_test::g_current_case = "lift-shim-import/clock-ms-generic";
    {
        armState(rig, &regs);
        const std::uint32_t old_ret = ::lift_shim_id(d0->id + 1u, d0->stub_ea, &regs, &cpu);
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t inner = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(inner, d0->stub_ea);            // 只交回桩 EA（⛔ 不在这里跑 shim）
        LIFT_CHECK_EQ_U32(regs.r[4], kStackTop - 0x40u);  // 不碰 ESP
        LIFT_CHECK_EQ_U32(regs.r[0], 0x11000000u);        // 不碰 EAX
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.generic),
                          static_cast<std::int64_t>(r0.generic) + 1);
        const std::uint32_t new_ret = trampolineStep(shims, cpu, &regs, inner);
        snapshot(rig, regs, new_ret, &newv);
        expectSame("clock-ms-generic", oldv, newv);
    }

    // ---- A2. 复审 S1-1：`st == liftRegsView(cpu)`（生产 AOT 的**别名**形态）⇒ 完全不碰 st ----
    //   红了意味着什么：`lift_shim_import` 又把 `st` 当 `LiftRegs&` 解引用（严格别名 UB）。
    lift_test::g_current_case = "lift-shim-import/alias-st";
    {
        armState(rig, &regs);
        std::uint32_t r_before[8] = {};
        for (int i = 0; i < 8; ++i) r_before[i] = cpu.r[i];
        const std::uint32_t eflags_before = cpu.eflags;
        const std::uint32_t eip_before = cpu.eip;
        const std::uint64_t insns_before = cpu.insns;
        const std::uint64_t calls_before = lift::shimCallCount(*d0);
        const std::uint32_t slot_before = rig.m.mem().rd32(rig.slot[0]);
        const std::uint32_t ret = ::lift_shim_import(0, rig.slot[0], lift::liftRegsView(cpu), &cpu);
        LIFT_CHECK_EQ_U32(ret, d0->stub_ea);
        for (int i = 0; i < 8; ++i) LIFT_CHECK_EQ_U32(cpu.r[i], r_before[i]);
        LIFT_CHECK_EQ_U32(cpu.eflags, eflags_before);
        LIFT_CHECK_EQ_U32(cpu.eip, eip_before);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(cpu.insns), static_cast<std::int64_t>(insns_before));
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d0)),
                          static_cast<std::int64_t>(calls_before));
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(rig.slot[0]), slot_before);
        // 毒化的 `LiftRegs`：如果实现仍然解引用 / 写 st，这 36 B 会被改（或读到垃圾）
        LiftRegs poison{};
        for (int i = 0; i < 8; ++i) poison.r[i] = 0xDEADBEEFu;
        poison.eflags = 0xDEADBEEFu;
        const std::uint32_t ret2 = ::lift_shim_import(0, rig.slot[0], &poison, &cpu);
        LIFT_CHECK_EQ_U32(ret2, d0->stub_ea);
        for (int i = 0; i < 8; ++i) LIFT_CHECK_EQ_U32(poison.r[i], 0xDEADBEEFu);
        LIFT_CHECK_EQ_U32(poison.eflags, 0xDEADBEEFu);
    }

    // ---- B. `def.fast` 被改回 None ⇒ `lift_shim_import` 根本不看它（结果逐位相同）----
    lift_test::g_current_case = "lift-shim-import/fast-ignored";
    {
        armState(rig, &regs);
        const std::uint32_t base = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        const std::uint32_t esp_after = regs.r[4];
        armState(rig, &regs);
        lift::ShimDef* m0 = shims.findMutable("winmm", "timeGetTime");
        LIFT_CHECK(m0 != nullptr && m0 == d0);
        m0->fast = lift::FastShim::None;
        const std::uint32_t off = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        m0->fast = lift::FastShim::ClockMs;
        LIFT_CHECK_EQ_U32(off, base);
        LIFT_CHECK_EQ_U32(regs.r[4], esp_after);
        LIFT_CHECK_EQ_U32(off, d0->stub_ea);
    }

    // ---- E. 普通 stdcall 1 参 shim（`timeBeginPeriod`）⇒ 通用路 + trampoline ----
    lift_test::g_current_case = "lift-shim-import/generic-argc1";
    {
        armState(rig, &regs);
        const std::uint32_t old_ret = ::lift_shim_id(d3->id + 1u, d3->stub_ea, &regs, &cpu);
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        const std::uint32_t inner = ::lift_shim_import(3, rig.slot[3], &regs, &cpu);
        LIFT_CHECK_EQ_U32(inner, d3->stub_ea);
        const std::uint32_t new_ret = trampolineStep(shims, cpu, &regs, inner);
        snapshot(rig, regs, new_ret, &newv);
        expectSame("generic-argc1", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.r[4], kStackTop - 0x40u + 8u);  // stdcall 1 参：弹返回地址 + 4
    }

    // ---- F. `take_control`：直呼**不碰** esp，交回 trampoline 跑同一条路 ----
    lift_test::g_current_case = "lift-shim-import/take-control";
    {
        armState(rig, &regs);
        const std::uint32_t old_ret = ::lift_shim_id(d1->id + 1u, d1->stub_ea, &regs, &cpu);
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        const std::uint32_t inner = ::lift_shim_import(1, rig.slot[1], &regs, &cpu);
        LIFT_CHECK_EQ_U32(inner, d1->stub_ea);
        LIFT_CHECK_EQ_U32(regs.r[4], kStackTop - 0x40u);  // 没绕过去 ⇒ 不许自己弹参
        const std::uint32_t new_ret = trampolineStep(shims, cpu, &regs, inner);
        snapshot(rig, regs, new_ret, &newv);
        expectSame("take-control", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.eip, 0x00ABCDEFu);
        LIFT_CHECK_EQ_U32(newv.r[0], 0xA5A5A5A5u);
    }

    // ---- G. `fn == nullptr`：两边进同一条 `trapUnimplemented` ----
    lift_test::g_current_case = "lift-shim-import/unimplemented";
    {
        armState(rig, &regs);
        const std::uint32_t old_ret = ::lift_shim_id(d2->id + 1u, d2->stub_ea, &regs, &cpu);
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        const std::uint32_t inner = ::lift_shim_import(2, rig.slot[2], &regs, &cpu);
        LIFT_CHECK_EQ_U32(inner, d2->stub_ea);
        const std::uint32_t new_ret = trampolineStep(shims, cpu, &regs, inner);
        snapshot(rig, regs, new_ret, &newv);
        expectSame("unimplemented", oldv, newv);
        LIFT_CHECK(!newv.running);
        LIFT_CHECK(!newv.stop_why.empty());
    }

    // ---- H. 槽被改写 ⇒ **返回槽值**（= 今天 `lift_dyn` 的 miss 契约）----
    lift_test::g_current_case = "lift-shim-import/slot-rewritten";
    {
        armState(rig, &regs);
        rig.m.mem().wr32(rig.slot[0], kRewritten);
        const std::uint32_t old_ret = ::lift_dyn(&cpu, &regs, kRewritten);
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        rig.m.mem().wr32(rig.slot[0], kRewritten);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t new_ret = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        snapshot(rig, regs, new_ret, &newv);
        LIFT_CHECK_EQ_U32(new_ret, kRewritten);
        LIFT_CHECK_EQ_U32(old_ret, kRewritten);
        expectSame("slot-rewritten", oldv, newv);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback),
                          static_cast<std::int64_t>(r0.fallback) + 1);
    }

    // ---- I. 槽被改成**另一个**导入的桩 ⇒ 返回那个桩 EA（同一条 trampoline 裁决）----
    lift_test::g_current_case = "lift-shim-import/slot-other-stub";
    {
        armState(rig, &regs);
        rig.m.mem().wr32(rig.slot[0], d3->stub_ea);
        const std::uint32_t old_ret = ::lift_dyn(&cpu, &regs, d3->stub_ea);
        LIFT_CHECK_EQ_U32(old_ret, d3->stub_ea);
        const std::uint32_t old_final = trampolineStep(shims, cpu, &regs, old_ret);
        snapshot(rig, regs, old_final, &oldv);
        armState(rig, &regs);
        rig.m.mem().wr32(rig.slot[0], d3->stub_ea);
        const std::uint32_t inner = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        LIFT_CHECK_EQ_U32(inner, d3->stub_ea);
        const std::uint32_t new_final = trampolineStep(shims, cpu, &regs, inner);
        snapshot(rig, regs, new_final, &newv);
        expectSame("slot-other-stub", oldv, newv);
    }

    // ---- J. idx 越界 ⇒ 返回槽值，不崩 ----
    lift_test::g_current_case = "lift-shim-import/idx-out-of-range";
    {
        armState(rig, &regs);
        const std::uint32_t old_ret = ::lift_dyn(&cpu, &regs, rig.m.mem().rd32(rig.slot[0]));
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        const std::uint32_t new_ret = ::lift_shim_import(999, rig.slot[0], &regs, &cpu);
        snapshot(rig, regs, new_ret, &newv);
        LIFT_CHECK_EQ_U32(new_ret, d0->stub_ea);
        expectSame("idx-out-of-range", oldv, newv);
    }

    // ---- K. `shims == nullptr` ⇒ 返回槽值，不崩 ----
    lift_test::g_current_case = "lift-shim-import/no-registry";
    {
        armState(rig, &regs);
        const std::uint32_t old_ret = ::lift_dyn(&cpu, &regs, rig.m.mem().rd32(rig.slot[0]));
        snapshot(rig, regs, old_ret, &oldv);
        armState(rig, &regs);
        lift::ShimRegistry* saved = cpu.shims;
        cpu.shims = nullptr;
        const std::uint32_t new_ret = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        cpu.shims = saved;
        snapshot(rig, regs, new_ret, &newv);
        LIFT_CHECK_EQ_U32(new_ret, d0->stub_ea);
        expectSame("no-registry", oldv, newv);
    }

    // ---- L. `cpu.mem == nullptr` ⇒ 与 `lift_dyn` 同一档响亮停（同一条措辞内核）----
    lift_test::g_current_case = "lift-shim-import/no-mem";
    {
        // 老路要走到 `lift_dyn` 的 mem 检查 ⇒ 查找必须**命中**（这里用一个假 LiftFn）。
        lift::liftDynLookup = [](std::uint32_t) -> lift::LiftFn {
            return [](void*, std::uint8_t*, std::uint32_t, void*) -> std::uint32_t { return 0u; };
        };
        armState(rig, &regs);
        lift::GuestMemory* saved_mem = cpu.mem;
        cpu.mem = nullptr;
        const std::uint32_t old_ret = ::lift_dyn(&cpu, &regs, d0->stub_ea);
        const bool old_running = cpu.running;
        const std::string old_why = cpu.stop_why != nullptr ? cpu.stop_why : "";
        cpu.mem = saved_mem;
        lift::liftDynLookup = [](std::uint32_t) -> lift::LiftFn { return nullptr; };

        armState(rig, &regs);
        saved_mem = cpu.mem;
        cpu.mem = nullptr;
        const std::uint32_t new_ret = ::lift_shim_import(0, rig.slot[0], &regs, &cpu);
        const bool new_running = cpu.running;
        const std::string new_why = cpu.stop_why != nullptr ? cpu.stop_why : "";
        cpu.mem = saved_mem;

        LIFT_CHECK_EQ_U32(old_ret, ::kLiftHalt);
        LIFT_CHECK_EQ_U32(new_ret, ::kLiftHalt);
        LIFT_CHECK(!old_running);
        LIFT_CHECK(!new_running);
        // 两条停机面**同一句话的内核**（前辍点名各自的入口；`lift_shim_import` 不复制 `lift_dyn`
        // 的诊断串，见 `lift_abi.cpp` 的注释）。
        const std::string core = "宿主没有装配 guest 内存";
        LIFT_CHECK(old_why.find(core) != std::string::npos);
        LIFT_CHECK(new_why.find(core) != std::string::npos);
        std::printf("stop why: old=[%s] new=[%s]\n", old_why.c_str(), new_why.c_str());
    }

    std::printf("differential: 11 groups, EAX/ESP/EIP/insns/call_count/mem 逐位相同\n");
}

// ---------------------------------------------------------------------------------------
// ③ M2′：**trampoline 的 shim 分支**里的 `timeGetTime` 快路径
//   判据 = `runtime/shim_clock_fast.h` 的 `clockMsShimFastAllowed`（五个前提）；
//   执行 = `liftClockMsShimFast`（AOT 臂的真实形状：`%st` 是 `liftRegsView(cpu)` 的**别名**）。
//   守的是两件事：① 前提表（任一不成立必须回退）；② 执行结果与 `lift_shim_id` 逐位相同。
// ---------------------------------------------------------------------------------------
void caseTrampolineClockFast() {
    Rig rig;
    lift_test::g_current_case = "lift-shim-import/m2-setup";
    LIFT_CHECK(setupRig(&rig));
    lift::X86& cpu = rig.m.cpu();
    cpu.clock = &rig.m.clock();
    rig.m.clock().setRawNowForTest(&fixedRawNow100ns);
    lift::ShimRegistry& shims = rig.m.shims();
    const lift::ShimDef* d0 = shims.byImportIndex(0);
    const lift::ShimDef* d1 = shims.byImportIndex(1);  // test!TakeCtl（fast == None）
    LIFT_CHECK(d0 != nullptr && d1 != nullptr);

    lift_test::g_current_case = "lift-shim-import/m2-predicate";
    LIFT_CHECK(lift::clockMsShimFastAllowed(cpu, d0, /*trace=*/false, /*no_fast=*/false));
    LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, nullptr, false, false));   // 没解析出 def
    LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, d1, false, false));        // fast != ClockMs
    LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, d0, /*trace=*/true, false));  // --shim-trace ⇒ 回退
    LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, d0, false, /*no_fast=*/true));  // --no-shim-clock-fast
    {
        lift::Clock* saved = cpu.clock;
        cpu.clock = nullptr;
        LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, d0, false, false));  // 没有 Clock ⇒ 回退
        cpu.clock = saved;
    }
    {
        // 登记期不变量被破坏（fast 漂成 None）⇒ 不许静默快
        lift::ShimDef* m0 = shims.findMutable("winmm", "timeGetTime");
        LIFT_CHECK(m0 != nullptr);
        m0->fast = lift::FastShim::None;
        LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, m0, false, false));
        m0->fast = lift::FastShim::ClockMs;
    }

    lift_test::g_current_case = "lift-shim-import/m2-diff";
    // 老路 = `aot_run.cpp` 里那一跳（`st` 传 `liftRegsView(cpu)`，与 AOT 臂逐字同形）。
    LiftRegs shadow{};
    Snap oldv;
    Snap newv;
    armState(rig, &shadow);
    const std::uint32_t old_ret = ::lift_shim_id(d0->id + 1u, d0->stub_ea, lift::liftRegsView(cpu), &cpu);
    snapshot(rig, shadow, old_ret, &oldv);

    armState(rig, &shadow);
    const lift::ShimImportReadout r0 = lift::shimImportReadout();
    const std::uint32_t new_ret = lift::liftClockMsShimFast(cpu, *d0);
    const lift::ShimImportReadout r1 = lift::shimImportReadout();
    snapshot(rig, shadow, new_ret, &newv);

    LIFT_CHECK_EQ_U32(new_ret, kResumeEa);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.clock_fast - r0.clock_fast), 1);
    expectSame("m2-trampoline-fast", oldv, newv);
    LIFT_CHECK_EQ_U32(newv.r[0], 1234567890u);            // EAX = 注入时钟的 ms
    LIFT_CHECK_EQ_U32(newv.r[4], kStackTop - 0x40u + 4u);  // ESP 只 +4
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.insns), 777);
    // ★ 复审 S1-2：快路径**必须**持 `GuestToken`（并在持有时过 `shim.invoke` 检查点）。
    //   没有 Guard 的 `check()` 会记一次 violation ⇒ 这条会红。
    {
        lift::guestToken().arm(/*profile=*/false);
        const std::uint64_t v0 = lift::guestToken().violations();
        armState(rig, &shadow);
        (void)lift::liftClockMsShimFast(cpu, *d0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::guestToken().violations()),
                          static_cast<std::int64_t>(v0));
        lift::guestToken().disarm();
    }
    std::printf("M2': clock_fast +1, EAX=%08X ESP=%08X EIP=%08X\n", newv.r[0], newv.r[4], newv.eip);
}

// ---------------------------------------------------------------------------------------
// ④ 复审 S2-1：`bind()` 的登记期检查**不 abort** —— 分类不成立就降级成 `None` + warn。
//    `winmm!timeGetTime` 只 `addUnimplemented`（`fn == nullptr`）⇒ 必须仍走"stub ⇒ trap"的原路。
// ---------------------------------------------------------------------------------------
void caseBindDegradeFast() {
    Rig rig;
    lift_test::g_current_case = "lift-shim-import/bind-degrade";
    LIFT_CHECK(rig.m.initBare(&rig.err) && rig.m.prepareStack(&rig.err));
    rig.m.shims().addUnimplemented("winmm", "timeGetTime", "夹具：未实现的 timeGetTime");
    rig.img.image_base = kImageBase;
    rig.img.imports.resize(1);
    rig.img.imports[0].module = "WINMM.dll";
    rig.img.imports[0].name = "timeGetTime";
    rig.img.imports[0].iat_rva = kIatRva0;
    rig.slot[0] = kIatEa;
    const std::uint32_t zeros[4] = {0, 0, 0, 0};
    LIFT_CHECK(rig.m.placeData(kIatEa, zeros, sizeof(zeros), &rig.err));
    // ★ 若实现回到 `std::abort()`，这一行会把测试进程打死 ⇒ 用例红（响亮）。
    LIFT_CHECK(rig.m.shims().bind(rig.m.mem(), rig.img, kStubPage, kShimSlots, &rig.err));
    const lift::ShimDef* d = rig.m.shims().byImportIndex(0);
    LIFT_CHECK(d != nullptr);
    LIFT_CHECK(d->fn == nullptr);
    LIFT_CHECK(d->fast == lift::FastShim::None);  // 降级（不是 abort、也不是保留 ClockMs）
    lift::X86& cpu = rig.m.cpu();
    cpu.clock = &rig.m.clock();
    LIFT_CHECK(!lift::clockMsShimFastAllowed(cpu, d, false, false));  // M2′ 必须拒绝
    // B2′ 直呼只交回桩 EA（随后 trampoline 的 `invokeById` 会走同一条 trap）。
    const std::uint32_t ret = ::lift_shim_import(0, rig.slot[0], lift::liftRegsView(cpu), &cpu);
    LIFT_CHECK_EQ_U32(ret, d->stub_ea);
}

// ---------------------------------------------------------------------------------------
// ④ M4：`PeekMessageA` 的 **trampoline 内直呼**快路径（`runtime/shim_peek_fast.h`）
//
// 判据 = `peekShimFastAllowed`（def/fast/windows/trace/no-flag）；执行 = `liftPeekShimFast`。
// 守的是三件事：
//   ① 前提表（任一不成立必须回退到 `lift_shim_id`）；
//   ② 执行结果与慢路（`lift_shim_id` → `invokePrepared`）**逐位相同**：EAX / ESP / EIP / insns /
//      `call_count` / 队列内容 / `msg` 缓冲 28 B；
//   ③ 快路径仍走**真 shim 体**（PM_NOREMOVE / 非零过滤 / WM_QUIT / 控制层读点 / 观察者令牌）。
// ---------------------------------------------------------------------------------------
struct QueueSnap {
    std::size_t size = 0;
    bool quit = false;
    bool has_front = false;
    lift::WinMessage front{};
};

struct PeekArm {
    Snap snap;
    std::uint32_t ret = 0;
    std::vector<std::uint8_t> msg;
    QueueSnap queue;
    std::uint64_t calls_delta = 0;       // Peek 的 `call_count` 增量
    std::uint64_t peek_fast_delta = 0;   // `shim-import: peek_fast` 增量
    std::uint64_t peek_direct_delta = 0;       // `peek-direct: hits` 增量
    std::uint64_t peek_direct_slow_delta = 0;  // `peek-direct: slow` 增量
};

struct PeekScenario {
    std::uint32_t msg_ea = kMsgEa;
    std::uint32_t hwnd = 0;
    std::uint32_t min_msg = 0;
    std::uint32_t max_msg = 0;
    bool remove = false;
    bool post = false;
    lift::WinMessage posted{};
    bool quit = false;
    std::uint32_t quit_code = 0;
};

void resetWm(Rig& rig) {
    lift::WindowManager& wm = *rig.m.cpu().windows;
    lift::WinMessage m;
    while (wm.peek(&m, true)) {
    }
}

std::vector<std::uint8_t> readMsgBuf(Rig& rig) {
    std::vector<std::uint8_t> v(28);
    rig.m.mem().readBytes(kMsgEa, v.data(), v.size());
    return v;
}

QueueSnap snapQueue(Rig& rig) {
    lift::WindowManager& wm = *rig.m.cpu().windows;
    QueueSnap q;
    q.size = wm.queueSize();
    q.quit = wm.quitPosted();
    q.has_front = q.size != 0 && wm.peekAt(0, &q.front);
    return q;
}

void armPeek(Rig& rig, LiftRegs* shadow, const PeekScenario& s) {
    armState(rig, shadow);
    lift::X86& cpu = rig.m.cpu();
    rig.m.mem().wr32(cpu.esp() + 4u, s.msg_ea);
    rig.m.mem().wr32(cpu.esp() + 8u, s.hwnd);
    rig.m.mem().wr32(cpu.esp() + 12u, s.min_msg);
    rig.m.mem().wr32(cpu.esp() + 16u, s.max_msg);
    rig.m.mem().wr32(cpu.esp() + 20u, s.remove ? 1u : 0u);
}

bool sameFront(const QueueSnap& a, const QueueSnap& b) {
    if (a.has_front != b.has_front) return false;
    if (!a.has_front) return true;
    return a.front.hwnd == b.front.hwnd && a.front.message == b.front.message &&
           a.front.wparam == b.front.wparam && a.front.lparam == b.front.lparam &&
           a.front.time == b.front.time && a.front.pt_x == b.front.pt_x &&
           a.front.pt_y == b.front.pt_y;
}

PeekArm peekArm(Rig& rig, LiftRegs* shadow, const lift::ShimDef* def, bool fast,
                const PeekScenario& s) {
    // 两臂各自从**同一份**队列 / 出参缓冲 / 寄存器起步。
    resetWm(rig);
    lift::WindowManager& wm = *rig.m.cpu().windows;
    if (s.post) wm.post(s.posted);
    if (s.quit) wm.postQuit(s.quit_code);
    std::uint8_t sentinel[28];
    std::memset(sentinel, kMsgSentinel, sizeof(sentinel));
    rig.m.mem().writeBytes(kMsgEa, sentinel, sizeof(sentinel));

    armPeek(rig, shadow, s);
    lift::X86& cpu = rig.m.cpu();
    const std::uint64_t c0 = lift::shimCallCount(*def);
    const lift::ShimImportReadout r0 = lift::shimImportReadout();
    PeekArm out;
    out.ret = fast
                  ? lift::liftPeekShimFast(cpu, *def)
                  : ::lift_shim_id(def->id + 1u, def->stub_ea, lift::liftRegsView(cpu), &cpu);
    const lift::ShimImportReadout r1 = lift::shimImportReadout();
    snapshot(rig, *shadow, out.ret, &out.snap);
    out.msg = readMsgBuf(rig);
    out.queue = snapQueue(rig);
    out.calls_delta = lift::shimCallCount(*def) - c0;
    out.peek_fast_delta = r1.peek_fast - r0.peek_fast;
    return out;
}

// Peek direct（绝对槽入口）：与 `peekArm` 同形，只把"谁执行 shim"换成 `lift_peek_direct`。
// `st` 缺省 = AOT 臂的别名（`liftRegsView(cpu)`）；给真 `LiftRegs` 时覆盖非别名搬运。
PeekArm peekDirectArm(Rig& rig, LiftRegs* shadow, std::uint32_t idx, const lift::ShimDef* def,
                      const PeekScenario& s, void* st = nullptr) {
    resetWm(rig);
    lift::WindowManager& wm = *rig.m.cpu().windows;
    if (s.post) wm.post(s.posted);
    if (s.quit) wm.postQuit(s.quit_code);
    std::uint8_t sentinel[28];
    std::memset(sentinel, kMsgSentinel, sizeof(sentinel));
    rig.m.mem().writeBytes(kMsgEa, sentinel, sizeof(sentinel));

    armPeek(rig, shadow, s);
    lift::X86& cpu = rig.m.cpu();
    const std::uint64_t c0 = lift::shimCallCount(*def);
    const lift::ShimImportReadout r0 = lift::shimImportReadout();
    PeekArm out;
    out.ret = ::lift_peek_direct(idx, rig.slot[idx], st != nullptr ? st : lift::liftRegsView(cpu), &cpu);
    const lift::ShimImportReadout r1 = lift::shimImportReadout();
    snapshot(rig, *shadow, out.ret, &out.snap);
    out.msg = readMsgBuf(rig);
    out.queue = snapQueue(rig);
    out.calls_delta = lift::shimCallCount(*def) - c0;
    out.peek_fast_delta = r1.peek_fast - r0.peek_fast;
    out.peek_direct_delta = r1.peek_direct - r0.peek_direct;
    out.peek_direct_slow_delta = r1.peek_direct_slow - r0.peek_direct_slow;
    return out;
}

// 快路 vs 慢路：**逐位相同** + 每臂 `call_count` 各 +1 + `peek_fast` 只在快臂 +1。
void expectPeekSame(const char* label, const PeekArm& oldv, const PeekArm& newv) {
    expectSame(label, oldv.snap, newv.snap);
    bool same = oldv.ret == newv.ret && oldv.msg == newv.msg &&
                oldv.queue.size == newv.queue.size && oldv.queue.quit == newv.queue.quit &&
                sameFront(oldv.queue, newv.queue) && oldv.calls_delta == newv.calls_delta;
    if (!same) {
        std::fprintf(stderr, "  [%s] peek old ret=%08X msg=%zu q=%zu/%d new ret=%08X msg=%zu q=%zu/%d\n",
                     label, oldv.ret, oldv.msg.size(), oldv.queue.size,
                     static_cast<int>(oldv.queue.quit), newv.ret, newv.msg.size(),
                     newv.queue.size, static_cast<int>(newv.queue.quit));
    }
    LIFT_CHECK(same);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(oldv.calls_delta), 1);  // 慢路由 prepareLocked 记
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.calls_delta), 1);  // 快路由 shimNoteCall 补
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(oldv.peek_fast_delta), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.peek_fast_delta), 1);
}

class FakeReadPoint final : public lift::ReadPointObserver {
public:
    int calls = 0;
    bool held = false;
    void onReadPoint(lift::WindowManager&, lift::InputPoint) override {
        ++calls;
        held = lift::guestToken().heldByCurrentThread();
    }
};

void casePeekFast() {
    Rig rig;
    lift_test::g_current_case = "lift-shim-import/peek-setup";
    LIFT_CHECK(setupRig(&rig));
    if (!rig.err.empty()) std::fprintf(stderr, "setup: %s\n", rig.err.c_str());
    lift::ShimRegistry& shims = rig.m.shims();
    lift::X86& cpu = rig.m.cpu();
    cpu.clock = &rig.m.clock();
    rig.m.clock().setRawNowForTest(&fixedRawNow100ns);
    lift::WindowManager& wm = *cpu.windows;
    LIFT_CHECK(cpu.windows != nullptr);
    const lift::ShimDef* d0 = shims.byImportIndex(0);  // ClockMs（不是 Peek）
    const lift::ShimDef* d4 = shims.byImportIndex(4);  // PeekMessageA
    LIFT_CHECK(d0 != nullptr && d4 != nullptr);
    LIFT_CHECK_EQ_U32(d4->stub_ea, kStubPage + 16u);
    LIFT_CHECK(d4->name == "PeekMessageA");
    LIFT_CHECK(d4->conv == Conv::Stdcall);
    LIFT_CHECK_EQ_I64(d4->argc, 5);
    LIFT_CHECK(d4->fn != nullptr);
    LIFT_CHECK(d4->fast == lift::FastShim::PeekDirect);  // `fastShimFor` 真的落到了 def 上
    LIFT_CHECK_EQ_I64(lift::fastShimArity(lift::FastShim::PeekDirect), 5);
    std::uint8_t init[28];
    std::memset(init, kMsgSentinel, sizeof(init));
    LIFT_CHECK(rig.m.placeData(kMsgEa, init, sizeof(init), &rig.err));

    LiftRegs shadow{};

    // ---- 前提表：任一不成立都必须回退（反例逐条点名）----
    lift_test::g_current_case = "lift-shim-import/peek-predicate";
    LIFT_CHECK(lift::peekShimFastAllowed(cpu, d4, /*trace=*/false, /*no_flag=*/false));
    LIFT_CHECK(!lift::peekShimFastAllowed(cpu, nullptr, false, false));
    LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d0, false, false));  // fast != PeekDirect
    LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d4, /*trace=*/true, false));   // trace ⇒ 回退
    LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d4, false, /*no_flag=*/true));  // --no-shim-peek-fast
    {
        lift::WindowManager* saved = cpu.windows;
        cpu.windows = nullptr;
        LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d4, false, false));  // 没装配 wm ⇒ 回退
        cpu.windows = saved;
    }
    {
        // 登记期不变量被破坏（fast 漂成 None）⇒ 不许静默快
        lift::ShimDef* m4 = shims.findMutable("user32", "PeekMessageA");
        LIFT_CHECK(m4 != nullptr);
        m4->fast = lift::FastShim::None;
        LIFT_CHECK(!lift::peekShimFastAllowed(cpu, m4, false, false));
        m4->fast = lift::FastShim::PeekDirect;
    }

    // ---- 1) 空队列：EAX=0、ESP +24、不写 msg、队列原样；与慢路逐位相同 ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-empty";
    {
        PeekScenario s;  // 全零过滤 / PM_NOREMOVE
        const PeekArm oldv = peekArm(rig, &shadow, d4, false, s);
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        expectPeekSame("peek-direct-empty", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.ret, kResumeEa);
        LIFT_CHECK_EQ_U32(newv.snap.r[0], 0u);  // EAX = 0
        LIFT_CHECK_EQ_U32(newv.snap.r[4], kStackTop - 0x40u + 24u);  // 返回地址 + 5 参
        LIFT_CHECK_EQ_U32(newv.snap.eip, kResumeEa);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.snap.insns), 777);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.queue.size), 0);
        // ⛔ 空队列不写 msg：28 B 全哨兵
        const std::vector<std::uint8_t> sentinel(28, kMsgSentinel);
        LIFT_CHECK(newv.msg == sentinel);
    }

    // ---- 2) 有消息 + PM_REMOVE：EAX=1、msg 写好、队列清空；msg 缓冲逐字节相同 ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-message";
    {
        PeekScenario s;
        s.post = true;
        s.posted.hwnd = kHwndA;
        s.posted.message = kWmApp;
        s.posted.wparam = 0x1234u;
        s.posted.lparam = 0x5678u;
        s.posted.time = 999u;
        s.posted.pt_x = -3;
        s.posted.pt_y = 7;
        s.remove = true;
        const PeekArm oldv = peekArm(rig, &shadow, d4, false, s);
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        expectPeekSame("peek-direct-message", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.snap.r[0], 1u);
        LIFT_CHECK_EQ_U32(newv.snap.r[4], kStackTop - 0x40u + 24u);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.queue.size), 0);
        LIFT_CHECK(newv.msg != std::vector<std::uint8_t>(28, kMsgSentinel));
        // 出参 7 个 dword = 投进去的那条（逐字读，⛔ 不靠 `readMsg` 再解释一遍）
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 0u), kHwndA);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 4u), kWmApp);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 8u), 0x1234u);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 12u), 0x5678u);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 16u), 999u);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 20u), 0xFFFFFFFDu);  // pt_x = -3
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 24u), 7u);
    }

    // ---- 3a) PM_NOREMOVE：EAX=1、msg 写好、队列**还在**；与慢路相同 ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-noremove";
    {
        PeekScenario s;
        s.post = true;
        s.posted.hwnd = kHwndA;
        s.posted.message = kWmApp;
        s.posted.wparam = 0xBEEFu;
        s.remove = false;
        const PeekArm oldv = peekArm(rig, &shadow, d4, false, s);
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        expectPeekSame("peek-direct-noremove", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.snap.r[0], 1u);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.queue.size), 1);
        LIFT_CHECK_EQ_U32(newv.queue.front.message, kWmApp);
        LIFT_CHECK_EQ_U32(newv.queue.front.wparam, 0xBEEFu);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 4u), kWmApp);
    }

    // ---- 3b) 非零过滤值：只 post hwnd=B，用 hwnd=A 过滤 ⇒ EAX=0、消息**仍在队列** ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-filter";
    {
        PeekScenario s;
        s.post = true;
        s.posted.hwnd = kHwndB;
        s.posted.message = kWmApp;
        s.hwnd = kHwndA;  // 非零 hwnd 过滤
        s.min_msg = 0x0400u;
        s.max_msg = 0x07FFu;  // 同时给非零范围（kWmApp 不在范围内）
        const PeekArm oldv = peekArm(rig, &shadow, d4, false, s);
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        expectPeekSame("peek-direct-filter", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.snap.r[0], 0u);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.queue.size), 1);
        LIFT_CHECK_EQ_U32(newv.queue.front.hwnd, kHwndB);
        const std::vector<std::uint8_t> sentinel(28, kMsgSentinel);
        LIFT_CHECK(newv.msg == sentinel);  // 没命中 ⇒ 不写 msg
    }

    // ---- 3c) WM_QUIT（队尾虚拟项）：EAX=1、message=WM_QUIT、wParam=退出码、PM_REMOVE 消费 ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-quit";
    {
        PeekScenario s;
        s.quit = true;
        s.quit_code = 0x1234u;
        s.remove = true;
        const PeekArm oldv = peekArm(rig, &shadow, d4, false, s);
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        expectPeekSame("peek-direct-quit", oldv, newv);
        LIFT_CHECK_EQ_U32(newv.snap.r[0], 1u);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 4u), kWmQuitMsg);
        LIFT_CHECK_EQ_U32(rig.m.mem().rd32(kMsgEa + 8u), 0x1234u);
        LIFT_CHECK(!newv.queue.quit);  // PM_REMOVE 消费掉虚拟项
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.queue.size), 0);
    }

    // ---- 4a) 控制层：快路径仍走真 shim 体 ⇒ `atPoint(PeekMsg)` 照常触发 ----
    lift_test::g_current_case = "lift-shim-import/peek-control-point";
    {
        lift::ControlInput ci;
        wm.setControlInput(&ci);
        PeekScenario s;
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ci.deliverCalls(lift::InputPoint::PeekMsg)), 1);
        LIFT_CHECK(ci.readPoints() >= 1u);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.peek_fast_delta), 1);
        LIFT_CHECK_EQ_U32(newv.snap.r[0], 0u);
        wm.setControlInput(nullptr);
    }

    // ---- 4b) 读点观察者：快路径**必须**持 `GuestToken`（观察者直接读 `heldByCurrentThread()`）----
    lift_test::g_current_case = "lift-shim-import/peek-observer-token";
    {
        FakeReadPoint obs;
        wm.setReadPointObserver(&obs);
        lift::guestToken().arm(/*profile=*/false);
        const std::uint64_t v0 = lift::guestToken().violations();
        PeekScenario s;
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        const std::uint64_t v1 = lift::guestToken().violations();
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(obs.calls), 1);
        LIFT_CHECK(obs.held);  // ★ 变异 `peek_token` 去掉后这一条红
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(v1), static_cast<std::int64_t>(v0));
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.peek_fast_delta), 1);
        lift::guestToken().disarm();
        wm.setReadPointObserver(nullptr);
    }

    // ---- 5a) `--shim-trace`（trace_on）⇒ 前提为假，回退慢路；慢路仍逐位正确 ----
    lift_test::g_current_case = "lift-shim-import/peek-trace-fallback";
    {
        LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d4, /*trace=*/true, false));
        PeekScenario s;
        s.post = true;
        s.posted.hwnd = kHwndA;
        s.posted.message = kWmApp;
        s.remove = true;
        const PeekArm slow = peekArm(rig, &shadow, d4, false, s);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(slow.calls_delta), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(slow.peek_fast_delta), 0);
        LIFT_CHECK_EQ_U32(slow.snap.r[0], 1u);
    }

    // ---- 5b) `--no-shim-peek-fast`：前提为假，回退慢路且结果与快路逐位相同 ----
    lift_test::g_current_case = "lift-shim-import/peek-no-fast";
    {
        LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d4, false, /*no_flag=*/true));
        PeekScenario s;
        s.post = true;
        s.posted.hwnd = kHwndA;
        s.posted.message = kWmApp;
        s.remove = true;
        const PeekArm oldv = peekArm(rig, &shadow, d4, false, s);  // = --no-shim-peek-fast 臂
        const PeekArm newv = peekArm(rig, &shadow, d4, true, s);
        expectPeekSame("peek-no-fast", oldv, newv);
    }

    // ---- 5c) `cpu.windows == nullptr`：前提为假（快路不替 shim 体兜底；慢路今天会崩）----
    lift_test::g_current_case = "lift-shim-import/peek-windows-null";
    {
        lift::WindowManager* saved = cpu.windows;
        cpu.windows = nullptr;
        LIFT_CHECK(!lift::peekShimFastAllowed(cpu, d4, false, false));
        cpu.windows = saved;
    }

    std::printf("M4: peek_fast predicate 7 条 / 差分 6 组 / msg 28 B 逐字节 / 观察者持令牌\n");
}

// ---------------------------------------------------------------------------------------
// ⑤ Peek direct（2026-11-30）：**绝对 IAT 槽**入口 `lift_peek_direct(idx, slot, st, cpu)`
//
// 判据（红了意味着什么）：
//   · 与老路（`lift_shim_id`，即 trampoline 的 shim 分支）**逐位相同**：EAX/ESP/EIP/EFLAGS/
//     `%st`/`call_count`/guest 内存（msg 28 B + IAT + 栈窗口）/队列；
//   · gate 失败 ⇒ **返回槽值**（= `lift_shim_import` 的契约）、`fallback` +1、不执行 shim；
//   · 命中但"不该快" ⇒ `stub_ea` + `peek_direct_slow` +1、寄存器不动；
//   · `take_control` ⇒ 返回 `cpu.eip`（≠ resume）、ESP 不变；
//   · **fault** ⇒ `running=false` 时返回 `kLiftHalt`（⛔ 不是 resume —— 设计 §4.2 的硬点）。
// ---------------------------------------------------------------------------------------
int g_dyn_lookup_calls = 0;
lift::LiftFn countedDynLookup(std::uint32_t) {
    ++g_dyn_lookup_calls;
    return nullptr;
}

void casePeekDirect() {
    Rig rig;
    lift_test::g_current_case = "lift-shim-import/peek-direct-setup";
    LIFT_CHECK(setupRig(&rig));
    if (!rig.err.empty()) std::fprintf(stderr, "setup: %s\n", rig.err.c_str());
    lift::ShimRegistry& shims = rig.m.shims();
    lift::X86& cpu = rig.m.cpu();
    cpu.clock = &rig.m.clock();
    rig.m.clock().setRawNowForTest(&fixedRawNow100ns);
    LIFT_CHECK(cpu.windows != nullptr);
    const lift::ShimDef* d4 = shims.byImportIndex(4);  // USER32!PeekMessageA
    const lift::ShimDef* d3 = shims.byImportIndex(3);
    LIFT_CHECK(d4 != nullptr && d3 != nullptr);
    if (d4 == nullptr || d3 == nullptr) return;
    LIFT_CHECK(d4->fast == lift::FastShim::PeekDirect);
    lift::ShimDef* m4 = shims.findMutable("user32", "PeekMessageA");
    LIFT_CHECK(m4 != nullptr && m4 == d4);
    if (m4 == nullptr) return;
    const lift::ShimFn saved_fn = m4->fn;

    constexpr std::uint32_t kPeekIdx = 4u;  // = `img.imports` 里 PeekMessageA 的下标
    const std::uint32_t slot = rig.slot[kPeekIdx];
    std::uint8_t init[28];
    std::memset(init, kMsgSentinel, sizeof(init));
    LIFT_CHECK(rig.m.placeData(kMsgEa, init, sizeof(init), &rig.err));

    // `lift_dyn` 的查找：本用例要求"直接命中时一次都不调它"。
    g_dyn_lookup_calls = 0;
    lift::liftDynLookup = &countedDynLookup;

    LiftRegs shadow{};

    // ---- peek-direct-diff：与老路逐位相同（空队列 / 有消息 + PM_REMOVE）----
    auto diffOne = [&](const char* label, const PeekScenario& s) {
        lift_test::g_current_case = label;
        const PeekArm oldv = peekArm(rig, &shadow, d4, /*fast=*/false, s);
        const PeekArm newv = peekDirectArm(rig, &shadow, kPeekIdx, d4, s);
        expectPeekSame(label, oldv, newv);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(oldv.peek_direct_delta), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.peek_direct_delta), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(newv.peek_direct_slow_delta), 0);
    };
    {
        PeekScenario s;  // 空队列 / PM_NOREMOVE
        diffOne("lift-shim-import/peek-direct-diff-empty", s);
    }
    {
        PeekScenario s;
        s.post = true;
        s.posted.hwnd = kHwndA;
        s.posted.message = kWmApp;
        s.posted.wparam = 0x1234u;
        s.posted.lparam = 0x5678u;
        s.remove = true;
        diffOne("lift-shim-import/peek-direct-diff-message", s);
    }

    // ---- peek-direct-gate-mismatch：槽被改写 ⇒ 返回槽值 + fallback +1，不执行 shim ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-gate-mismatch";
    {
        const PeekScenario s;
        armPeek(rig, &shadow, s);
        rig.m.mem().wr32(slot, d3->stub_ea);  // 槽漂移（不是 PeekMessageA 的桩）
        const std::uint64_t cc0 = lift::shimCallCount(*d4);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got =
            ::lift_peek_direct(kPeekIdx, slot, lift::liftRegsView(cpu), &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, d3->stub_ea);  // == rd32(slot)
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d4) - cc0), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback - r0.fallback), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct - r0.peek_direct), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct_slow - r0.peek_direct_slow), 0);
        // 与 `lift_shim_import` 逐位相同（同一个 gate、同一条回退值）。
        const std::uint32_t import_ret =
            ::lift_shim_import(kPeekIdx, slot, lift::liftRegsView(cpu), &cpu);
        LIFT_CHECK_EQ_U32(got, import_ret);
        rig.m.mem().wr32(slot, d4->stub_ea);
    }

    // ---- peek-direct-gate-off：`--no-shim-import` ⇒ 返回槽值（同上一条契约）----
    lift_test::g_current_case = "lift-shim-import/peek-direct-gate-off";
    {
        const PeekScenario s;
        armPeek(rig, &shadow, s);
        const std::uint64_t cc0 = lift::shimCallCount(*d4);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        lift::liftShimImportOff = true;
        const std::uint32_t got =
            ::lift_peek_direct(kPeekIdx, slot, lift::liftRegsView(cpu), &cpu);
        lift::liftShimImportOff = false;
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, d4->stub_ea);  // = rd32(slot)
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d4) - cc0), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback - r0.fallback), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct - r0.peek_direct), 0);
    }

    // ---- peek-direct-slow-*：gate 命中但不执行叶子 ⇒ stub + slow +1，寄存器不动 ----
    auto expectSlow = [&](const char* label) {
        lift_test::g_current_case = label;
        const PeekScenario s;
        armPeek(rig, &shadow, s);
        const std::uint64_t cc0 = lift::shimCallCount(*d4);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got =
            ::lift_peek_direct(kPeekIdx, slot, lift::liftRegsView(cpu), &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, d4->stub_ea);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d4) - cc0), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct - r0.peek_direct), 0);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct_slow - r0.peek_direct_slow), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.fallback - r0.fallback), 0);
    };

    lift::liftAotShimTrace = true;
    expectSlow("lift-shim-import/peek-direct-slow-trace");
    lift::liftAotShimTrace = false;

    lift::liftShimDirectOff = true;  // `--no-shim-direct`
    expectSlow("lift-shim-import/peek-direct-slow-off");
    lift::liftShimDirectOff = false;

    // `--no-shim-peek-fast` 在 `AotHost::run` 里合成到同一个 `liftShimDirectOff`（这里是它的等价面）。
    lift::liftShimDirectOff = true;
    expectSlow("lift-shim-import/peek-direct-slow-no-fast");
    lift::liftShimDirectOff = false;

    {
        lift::WindowManager* saved = cpu.windows;
        cpu.windows = nullptr;
        expectSlow("lift-shim-import/peek-direct-slow-windows-null");
        cpu.windows = saved;
    }

    m4->fast = lift::FastShim::None;  // `fast` 降级（登记期不变量被破坏）
    expectSlow("lift-shim-import/peek-direct-slow-fast-none");
    m4->fast = lift::FastShim::PeekDirect;

    // ---- peek-direct-take-control：返回 cpu.eip（≠ resume）、ESP 不变（不弹参）----
    lift_test::g_current_case = "lift-shim-import/peek-direct-take-control";
    {
        m4->fn = &shimPeekTakeCtl;
        const PeekScenario s;
        armPeek(rig, &shadow, s);
        const std::uint32_t esp_before = cpu.esp();
        const std::uint64_t cc0 = lift::shimCallCount(*d4);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got =
            ::lift_peek_direct(kPeekIdx, slot, lift::liftRegsView(cpu), &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        m4->fn = saved_fn;
        LIFT_CHECK_EQ_U32(got, 0x00ABCDF0u);
        LIFT_CHECK_EQ_U32(cpu.eip, 0x00ABCDF0u);
        LIFT_CHECK_EQ_U32(cpu.esp(), 0x00600010u);  // 接管者自己安排的 esp
        LIFT_CHECK(cpu.esp() != esp_before + 24u);  // 没有走"返回地址 + 5 参"
        LIFT_CHECK(cpu.running);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(lift::shimCallCount(*d4) - cc0), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct - r0.peek_direct), 1);
    }

    // ---- peek-direct-fault（★ 设计 §4.2 的反例）：shim 置 running=false ⇒ 必须返回 kLiftHalt ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-fault";
    {
        m4->fn = &shimPeekFault;
        const PeekScenario s;
        armPeek(rig, &shadow, s);
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got =
            ::lift_peek_direct(kPeekIdx, slot, lift::liftRegsView(cpu), &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, ::kLiftHalt);  // ⛔ 不是 kResumeEa
        LIFT_CHECK(!cpu.running);
        LIFT_CHECK(cpu.stop_why != nullptr && *cpu.stop_why != '\0');
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct - r0.peek_direct), 1);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct_slow - r0.peek_direct_slow), 0);
        // 老路（`lift_shim_id` → `invokePrepared`）在同一个桩上也返回 kLiftHalt（参考面）。
        armPeek(rig, &shadow, s);
        const std::uint32_t old_ret =
            ::lift_shim_id(d4->id + 1u, d4->stub_ea, lift::liftRegsView(cpu), &cpu);
        m4->fn = saved_fn;
        LIFT_CHECK_EQ_U32(old_ret, ::kLiftHalt);
        cpu.running = true;
        cpu.stop_why = nullptr;
    }

    // ---- peek-direct-nonalias：`st` 是真 LiftRegs ⇒ 调用前 st→cpu、调用后 cpu→st ----
    lift_test::g_current_case = "lift-shim-import/peek-direct-nonalias";
    {
        LiftRegs real{};
        resetWm(rig);
        std::uint8_t sentinel[28];
        std::memset(sentinel, kMsgSentinel, sizeof(sentinel));
        rig.m.mem().writeBytes(kMsgEa, sentinel, sizeof(sentinel));
        armPeek(rig, &real, PeekScenario{});
        // 故意让 st 与 cpu 不同 ⇒ "只碰 cpu、不搬运"会在这里红。
        real.r[3] = 0xAAAAAAAAu;
        cpu.r[3] = 0xBBBBBBBBu;
        const lift::ShimImportReadout r0 = lift::shimImportReadout();
        const std::uint32_t got = ::lift_peek_direct(kPeekIdx, slot, &real, &cpu);
        const lift::ShimImportReadout r1 = lift::shimImportReadout();
        LIFT_CHECK_EQ_U32(got, kResumeEa);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(r1.peek_direct - r0.peek_direct), 1);
        LIFT_CHECK_EQ_U32(cpu.r[3], 0xAAAAAAAAu);  // st→cpu 发生了
        LIFT_CHECK_EQ_U32(real.r[0], cpu.eax());   // cpu→st 发生了
        LIFT_CHECK_EQ_U32(real.r[4], cpu.esp());
        LIFT_CHECK_EQ_U32(real.eflags, cpu.eflags);
    }

    // 直接命中路径一次都不该调 `lift_dyn`（gate 失败也不调：它返回槽值）。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(g_dyn_lookup_calls), 0);
    lift::liftDynLookup = nullptr;
    std::printf("Peek direct: 差分 2 组 / gate 2 / slow 5 / take_control / fault=kLiftHalt / nonalias\n");
}

}  // namespace

int main() {
    using namespace lift_test;

    g_current_case = "lift-shim-import";
    caseIrShape();
    caseDifferential();
    caseTrampolineClockFast();
    caseBindDegradeFast();
    casePeekFast();
    casePeekDirect();

    return finish("lift-shim-import");
}
