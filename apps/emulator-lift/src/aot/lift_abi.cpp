// emulator-lift · Shape A 原型阶段 A 的 ABI 薄层（实现；只转发，不写语义）
//
// ★ 本文件是 `lift_abi.h` 里那些 `extern "C"` 符号的**唯一**定义点。
// ★ `offsetof` 断言放这里（ABI TU）**并且**在 `tests/lift_abi_probe.cpp` 里再放一份
//   （复审 §5.3 的"两侧都放"）：这里守着 `.ll` 编译期的偏移假设，测试守着"改布局会红"。
#include "aot/lift_abi.h"
#include "aot/guest_state.h"

#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <string>

#include "core/decode.h"
#include "core/exec.h"
#include "core/guest_atomic.h"
#include "core/guest_call.h"
#include "core/guest_token.h"
#include "core/fault_state.h"  // ★ P2b-5：宿主入口把 canonical 登记进本线程的 fault 现场
#include "core/host_services.h"
#include "core/lift_instrument.h"
#include "core/memory.h"  // `LIFT_WATCH_BUILD` / watchOn（guest store 观察；OFF 档整段不编）
#include "core/seh.h"     // `kSehHandlerReturnEa`（P2b-4 的 ④ 入口校验：宿主合成 EA）
#include "aot/rep_bulk.h"
#include "aot/host_hook.h"  // ★ P2b-6 / M45-3：`::lift_host_hook` 的 D-ABI 包装
#include "host/instr_hook.h"  // ★ P2b-6 / M45-4：`::lift_instr_hook` 的 D-ABI 包装（只读 0 B）
#include "aot/shim_clock_fast.h"
#include "core/shim_fast.h"
#include "aot/shim_peek_fast.h"
#include "core/shims.h"
#include "core/x86.h"
#include "core/x87_layout.h"

// ★ `lift_instr_hook` 的声明不在 `host/instr_hook.h`（那个头只有注入点/契约），定义在
//   `src/host/instr_hook.cpp:1585`。这里只为自己调用它补一个 `extern "C"` 原型。
extern "C" void lift_instr_hook(void* cpu);

// ★ 2026-12-09（P1b）：`regsAliasCpu` 已删 —— helper 不再收 `st`，寄存器现场的唯一来源就是
//   `cpu.r[]`（生成物入口把 `%st` 派生到同一块内存）⇒ 别名判据连同两处物化 / 回读一起结构性消失。

// `.ll` 里硬编码的偏移假设（`tests/ir/lift_436D00.ll` 只用 LiftRegs，不用 X86；
// 下面这组是**搬运函数**的对照面 —— 它们一旦漂了，搬运函数的逐字段实现仍然对，
// 但"`LiftRegs` 和 `X86` 头部逐字节同布局"这条前提就变了，必须显式看见）。
// ★ A′（2026-11-20）：`eip` 与 `eflags` 互换 ⇒ `r[8]@0..31 / eflags@32 / eip@36`；`seg@40` 不变。
static_assert(offsetof(lift::X86, r) == 0, "X86.r 必须在 +0");
static_assert(offsetof(lift::X86, eflags) == 32, "X86.eflags 必须在 +32（LiftRegs 的 eflags）");
static_assert(offsetof(lift::X86, eip) == 36, "X86.eip 必须在 +36（紧跟在 LiftRegs 之后）");
static_assert(sizeof(lift::X86::r) == 32, "X86.r 必须是 8 个 dword");
// ★ 防重叠 / 别名契约：`LiftRegs`（r + eflags = 36 B）必须**恰好**覆盖到 `eip` 为止，`eip` 再占
//   4 B 到 `seg`。设计单写的单条 `offsetof(r) + sizeof(LiftRegs) == offsetof(seg)` 少算了 `eip`
//   的 4 B（0+36=36 != 40）⇒ 拆成两条等价判据（既钉"无重叠"，也钉"中间没有填充"）。
static_assert(offsetof(lift::X86, r) + sizeof(LiftRegs) == offsetof(lift::X86, eip),
              "LiftRegs 必须恰好覆盖到 eip（AOT 别名 `%st` 的前 36 B）");
static_assert(offsetof(lift::X86, r) + sizeof(LiftRegs) + sizeof(lift::X86::eip) ==
                  offsetof(lift::X86, seg),
              "eip 之后必须紧跟 seg（无填充 ⇒ `%st` 别名 `cpu_` 的布局前提）");

// ★ D49 / 检查点 2：**x87 状态偏移是生成代码契约**（唯一一份常量在 `runtime/x87_layout.h`）。
//   发射器把 x87 状态读写发成 `getelementptr i8, ptr %cpu, i64 <kXxx>` ⇒ 这里的每个常量都必须
//   等于真实的 `offsetof(X86, fpu) + offsetof(X87State, …)`。⚠ 这组断言**就是**那份契约的判据：
//   改动 `x86.h` 的 `X87State` 而不改 `x87_layout.h` ⇒ 这里编译期红（不是运行期静默错字段）。
static_assert(lift::x87layout::kRegs ==
                  offsetof(lift::X86, fpu) + offsetof(lift::X87State, regs),
              "x87 槽起点漂了：同步 runtime/x87_layout.h 的 kRegs");
static_assert(lift::x87layout::kControl ==
                  offsetof(lift::X86, fpu) + offsetof(lift::X87State, control),
              "x87 控制字偏移漂了：同步 runtime/x87_layout.h 的 kControl");
static_assert(lift::x87layout::kStatus ==
                  offsetof(lift::X86, fpu) + offsetof(lift::X87State, status),
              "x87 状态字偏移漂了：同步 runtime/x87_layout.h 的 kStatus");
static_assert(lift::x87layout::kTop == offsetof(lift::X86, fpu) + offsetof(lift::X87State, top),
              "x87 TOP 偏移漂了：同步 runtime/x87_layout.h 的 kTop");
static_assert(lift::x87layout::kTag == offsetof(lift::X86, fpu) + offsetof(lift::X87State, tag),
              "x87 tag 偏移漂了：同步 runtime/x87_layout.h 的 kTag");
static_assert(lift::x87layout::kSlotSize == sizeof(double), "x87 槽宽度必须是 sizeof(double)");
static_assert(sizeof(lift::X87State::regs) == 8 * sizeof(double), "x87 槽必须是 8 个 double");

// ★ 2026-11-15（本轮：`lift_one` → 0）：`fs:`/`gs:` 与 SSE 状态也进了同一份**生成代码契约**。
//   理由与上面那组逐字相同：发射器只拿到 `ptr %cpu` ⇒ 偏移必须是唯一一份常量 + 编译期断言。
static_assert(lift::x87layout::kFsBase == offsetof(lift::X86, fs_base),
              "fs_base 偏移漂了：同步 runtime/x87_layout.h 的 kFsBase");
static_assert(lift::x87layout::kGsBase == offsetof(lift::X86, gs_base),
              "gs_base 偏移漂了：同步 runtime/x87_layout.h 的 kGsBase");
static_assert(lift::x87layout::kXmm == offsetof(lift::X86, xmm),
              "xmm 偏移漂了：同步 runtime/x87_layout.h 的 kXmm");
static_assert(lift::x87layout::kXmmStride == sizeof(lift::X86::xmm[0]),
              "xmm 槽宽度漂了：同步 runtime/x87_layout.h 的 kXmmStride");
static_assert(lift::x87layout::kMxcsr == offsetof(lift::X86, mxcsr),
              "mxcsr 偏移漂了：同步 runtime/x87_layout.h 的 kMxcsr");
static_assert(lift::x87layout::kSeg == offsetof(lift::X86, seg),
              "seg 偏移漂了：同步 runtime/x87_layout.h 的 kSeg");
static_assert(lift::x87layout::kSegStride == sizeof(lift::X86::seg[0]),
              "seg 槽宽度漂了：同步 runtime/x87_layout.h 的 kSegStride");
// ★ 2026-12-04（REQ-01M90KQJEGZ32MG7AAQG0BEDW3）：C2 原子闸的**两个 bool** 也是生成代码契约。
//   生成代码直接 load `%cpu + <常量>` 判"主线程 / 音频 feeder"⇒ 常量与真实字段必须逐位对齐。
static_assert(lift::x87layout::kGuestThreadIsMain == offsetof(lift::X86, guest_thread_is_main),
              "guest_thread_is_main 偏移漂了：同步 runtime/x87_layout.h 的 kGuestThreadIsMain");
static_assert(lift::x87layout::kAudioFeeder == offsetof(lift::X86, audio_feeder),
              "audio_feeder 偏移漂了：同步 runtime/x87_layout.h 的 kAudioFeeder");
// ★ 2026-12-09（P2a）：`flushTick()` 的内联 load/add/store 直接读写 `%cpu + kInsns` ⇒ 这里钉住
//   "常量偏移 == 真实字段" + "i64 宽度" + "与 `%st` 的 36 B 不重叠"。
//   ⛔ 宽度必须是 8 B：IR 用 `load i64 / add i64 / store i64`，写成 i32 会把 `insns` 高 32 位写坏。
static_assert(lift::x87layout::kInsns == offsetof(lift::X86, insns),
              "insns 偏移漂了：同步 runtime/x87_layout.h 的 kInsns");
static_assert(sizeof(lift::X86::insns) == 8, "insns 必须是 uint64_t（IR 用 i64）");
// ★ 2026-12-09（P1a）：生成物入口 `lift_cc_<EA>` 不再收 `%st`（它从 `%cpu` 派生
//   `%st = getelementptr i8, ptr %cpu, i64 0`）⇒ 下面这条 36 B 不重叠断言是**结构性判据**：
//   `%st` 只覆盖 `r@0..31 + eflags@32`，`insns`（以及 x87 / seg / xmm）都在它之后。
static_assert(sizeof(LiftRegs) == 36, "LiftRegs 必须 36 B（`%st` 的派生跨度）");
static_assert(offsetof(lift::X86, r) + sizeof(LiftRegs) <= offsetof(lift::X86, insns),
              "%st 的 36 B 不能与 insns 重叠");

extern "C" void lift_note_write(void* cpu, std::uint32_t ea, std::uint32_t n) {
    assert(cpu != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物恒传 `&AotRunner::cpu_`；release 零代码
    // ★ opt-in 的 guest **写观察**（`LIFT_WATCH`；BUG-32 的"谁在 P-8 写了那 16 字节"）。
    //   编译期档位：`LIFT_WATCH_BUILD=OFF`（产品 / 体验档缺省）⇒ 下面两行**整段不编**
    //   （header 的 `watchOn()` 也已是 `constexpr false`）；ON 档热路径只有一次 `watchOn()`。
    //   必须在 store **之前**（生成代码在 store 前 call 本函数）⇒ follow 的 pending 靠
    //   "下一次写在 store 之后开头补读"才拿得到新值（契约见 `runtime/memory.h`）。
    //   `cpu->eip` = 当前块 EA（lifted 代码不逐条更新 eip）⇒ 打出来就是 `lift_cc_<块EA>`。
    // ★ 2026-12-10（P0 产品面清理）：这里原来还有 `lift::noteGuestWrite(...)` 的 **SMC 半边**
    //   （解释器块缓存的失效记账）。块缓存随批次 4A 退役后 AOT 上它恒为 no-op ⇒ 已删，
    //   本函数只剩 watch 半边。`declare` 属性（`argmemonly nounwind willreturn`）**不动**：
    //   `LIFT_AOT_NOTE_WRITE` 缺省 OFF ⇒ 默认产品 IR 里根本没有这条 declare，动属性只会撞
    //   `lift-aot-ir-target-attrs` 与 LTO 内联行为，收益为零。
#if LIFT_WATCH_BUILD
    if (lift::watchOn()) lift::watchGuestWrite(static_cast<lift::X86*>(cpu)->eip, ea, n);
#endif
}

// ★ `rep movs*` / `rep stos*` 的整段快路径（AOT 臂）：判 + 执行 + 计数 = `lift::repBulkTry`。
//   ⛔ 这里**不许**出现第二套闸门（`CrossBoundary` / `Uncommitted` / 方向×重叠 全在 `repBulkPlan`）；
//   本函数只做搬运之外的一件事：拼一个 `Insn`（闸门要读 `rep` / `op`）。
//   ★ `Insn` 只填闸门真读的四个字段（`ea` / `rep` / `op` / `opsz`）—— 其余字段是解码产物，
//     快路径一个都不读（`repBulkPlan` 只读 `in.rep` / `in.op`）。填 `rep = 0xF3` 与 `0xF2` 等价，见闸门 ⓪。
//   ★ P1b（2026-12-09）：不再有 `st` 参数 ⇒ 别名判据与调用前后的物化 / 回读**整条删除**；
//     寄存器现场就是 `cpu.r[]`（生成物入口把 `%st` 派生到同一块内存）。
extern "C" bool lift_rep_bulk(void* cpu_ptr, std::uint32_t ea, std::uint32_t kind,
                              std::uint32_t size) {
    // 前置条件（`lift_abi.h` 文件头）：唯一调用方是生成物 / 夹具，且都恒传有效状态。
    assert(cpu_ptr != nullptr);
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    lift::Insn in;
    in.ea = ea;
    in.opsz = static_cast<std::uint8_t>(size);
    in.rep = 0xF3;  // `F3` / `F2` 对 movs/stos 是同一条循环（`exec_string.cpp` 的闸门 ⓪）
    in.op = (kind == kLiftRepStos) ? lift::Op::Stos : lift::Op::Movs;
    const bool done = lift::repBulkTry(cpu, in, static_cast<std::uint8_t>(size));
    return done;
}

// ---------------------------------------------------------------------------------------
// ① lift_tick —— 只记条数（D2b：时钟 = wall clock ⇒ 不推进虚拟时间）
// ---------------------------------------------------------------------------------------
// ★ I6（宿主 call 深度守卫）—— **只在 `-DLIFT_AOT_HOST_DEPTH_GUARD=ON` 的构建里编**。
//   缺省 OFF ⇒ 下面整段（含 `lift_tick` 里的探针）不存在 ⇒ `lift_tick` 逐字回到"只加 insns"，
//   默认档的 `__text` / 指令数与"只有传染解除、没有探针"的那一档相同（设计依据见 `runtime/host_depth.h`）。
#if defined(LIFT_AOT_HOST_DEPTH_GUARD) && LIFT_AOT_HOST_DEPTH_GUARD
// ★ 越限的**唯一**出口：一行点名 `depth` / `EA` / `limit`，然后 `_Exit(70)`。
//   ⛔ 不静默、⛔ 不等到"能优雅停"（`lift_tick` 返回 void，生成代码在它之后还会继续跑 ⇒ 那一段就是
//   溢出窗口）。与 `lift_one` / `lift_rep_bulk` 空指针路径同一条纪律。设计依据：`runtime/host_depth.h`。
namespace lift {
void hostCallDepthOverflow(const HostCallDepth& s, std::uintptr_t frame, std::uint32_t ea) {
    const std::uint64_t depth = static_cast<std::uint64_t>(s.base - frame);
    std::fprintf(stderr,
                 "[aot] 停机原因 host-call-depth：宿主 call 深度越限 depth=%lluB ≥ limit=%uB @ EA=%08X"
                 "（`lift_cc_*` 宿主 call 嵌套太深；再往下就是宿主栈溢出，⛔ 不是可接的 guest fault）\n",
                 static_cast<unsigned long long>(depth), static_cast<unsigned>(s.limit), ea);
    std::fprintf(stderr,
                 "      I6 守卫（runtime/host_depth.h）⇒ exit %d；LIFT_AOT_HOST_DEPTH_LIMIT=<字节> 可调，"
                 "0 = 关\n",
                 kHostCallDepthExitCode);
    std::fflush(stderr);
    std::_Exit(kHostCallDepthExitCode);
}

// ★ 慢路径（`noinline`）：只有"打破最深深度的记录"才会进来 ⇒ 逐 tick 的跟踪 / 读数不额外花钱。
//   顺序：先记读数（这样越限那一刻的 `max` 已经等于 `depth`），再判上限。
void hostCallDepthDeeper(HostCallDepth& s, std::uintptr_t frame, std::uint32_t ea) {
    if (s.track) {
        s.low = frame;
        s.used_max = static_cast<std::uint64_t>(s.base - frame);
        s.max_ea = ea;
    }
    if (s.limit_addr != 0 && frame < s.limit_addr) hostCallDepthOverflow(s, frame, ea);
}
}  // namespace lift
#endif  // LIFT_AOT_HOST_DEPTH_GUARD

extern "C" void lift_tick(void* cpu_ptr, std::uint32_t n) {
    // ★ 2026-12-09（P2a）：**缺省档的生成物已不再 call 本函数** —— `lift_gen_emit.cpp` 的
    //   `flushTick()` 在 `--tick-inline`（CMake：`NOT LIFT_AOT_HOST_DEPTH_GUARD`）下发
    //   `load i64 / add i64 / store i64 %cpu.insns`。本函数**保留**，因为：
    //   · `LIFT_AOT_HOST_DEPTH_GUARD=ON` 时 CMake **不传** `--tick-inline` ⇒ 生成物仍走 call，
    //     探针（下面那个 `#if`）也就仍挂在这个调用点上；
    //   · 历史 ABI / 夹具 / 手工 `.ll` 还能直接调它。
    //   两档都是 `cpu.insns += n`（含回绕）⇒ 逐位等价。
    // ★ 2026-11-17：**移除**空指针分支（用户裁决），改 Debug 档 `assert`。
    //   · 为什么可以删：唯一调用方是**生成物**（`lift_gen_emit.cpp` 发的 `call void @lift_tick`），
    //     trampoline 恒传 `&AotRunner::cpu_`；`runtime/` 与 `tests/` 零调用，也没有任何测试
    //     断言过 `cpu == nullptr` 时的行为（旧口径因此没有消费者）。
    //   · 为什么用 `assert` 而不是静默：Release/NDEBUG 下它**零代码、零分支**；Debug 档仍会在
    //     解引用之前**点名** `cpu_ptr == nullptr`（而不是把编程错误变成一个没有名字的段错误）。
    //   · 为什么值得：这一条 `cbz` 落在 **10 万级** tick 站点上（IR 实测 104,949 个；
    //     历史 native 口径 101,765 —— 每个块边界 / 每次宿主调用前一次），是发射面最大的
    //     单一固定成本之一。
    //   ⛔ 本入口之后（2026-12-08）其它 ABI 入口的纯指针判空也已按同一裁决清掉
    //     （`lift_one` / `lift_shim` / `lift_rep_bulk` … 改为入口 `assert`；见 `lift_abi.h` 前置条件）。
    assert(cpu_ptr != nullptr);
#if defined(LIFT_AOT_HOST_DEPTH_GUARD) && LIFT_AOT_HOST_DEPTH_GUARD
    // ★ I6（宿主 call 深度守卫）：`AotHost::run` 安装（`host_call_depth.low != 0`）。
    //   为什么探针在这里：`lift_tick` 是**每个块边界**都会调的宿主函数（发射器 `flushTick()`），
    //   而且它是在**最深的那一帧里**被调的 ⇒ 它的宿主帧地址就是当前 `lift_cc_*` 嵌套的直接读数。
    //   ⛔ 未安装时只付一次 load + 比较（`low == 0` ⇒ 恒假）；状态挂在 `%cpu` 上是为了守住
    //   `declare void @lift_tick(ptr, i32) argmemonly`（只许读写参数所指内存）。
    //   ⛔ 不要在这里再加第二次比较：本函数会被 LTO 内联进 74,691 个站点（一条比较 ≈ 0.9 MB `__text`）。
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    cpu.insns += n;
    lift::hostCallDepthProbe(cpu.host_call_depth, LIFT_HOST_FRAME_ADDRESS(), cpu.eip);
#else
    // ★ 缺省档（`LIFT_AOT_HOST_DEPTH_GUARD=OFF`）：与"没有 I6 探针"的那一档逐字相同 ——
    //   一个 `+=`，没有任何比较 / 帧地址读取。⛔ 不要在这里留"零成本的一次判空"。
    static_cast<lift::X86*>(cpu_ptr)->insns += n;
#endif
}

// ---------------------------------------------------------------------------------------
// ②b lift_stop —— 生成代码的**停机原语**（本轮：`lift_one` 调用点 → 0）
// ---------------------------------------------------------------------------------------
// ★ 它**不执行**任何 guest 指令：只把解释器在同一个停机点上做的两件事照做 ——
//   `cpu.running = false` + `cpu.stop_why = <同一句字符串>`。语义真源逐条写在
//   `lift_abi.h` 的 `LiftStopKind` 旁（`exec_control.cpp:62-72` / `exec.cpp:209-210` /
//   `exec.cpp:339-371` 的 `unimplemented` / `exec_integer.cpp:273-326` 的 `cpuFault`）。
//   ⇒ AOT 的 trampoline 收到随后的 `kLiftHalt` 时走的是**同一条** `hostStopReason` 判据。
// ★ 为什么不再走 `lift_one`：那条路径在 `.ll` 里是 `call i1 @lift_one`（一次解码 +
//   `execInsn` 的完整往返），而这五类**恒**返回 false —— 它换来的是"生成物里没有解释器"
//   这条判据的破产，而不是任何语义。⛔ 不是"保留解释器"，是"把停机面表达出来"。
extern "C" void lift_stop(void* cpu_ptr, std::uint32_t ea, std::uint32_t kind) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物恒传有效 `%cpu`
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    const char* why = "";
    switch (kind) {
        case kLiftStopHlt: why = "hlt"; break;
        case kLiftStopInt3:
            why = "int 3（调试陷阱；M1 不做 SEH / 调试器，plan §9 R1）";
            break;
        case kLiftStopInt: why = "软件中断（M1 不建模中断表）"; break;
        case kLiftStopOther: why = "助记符认识但 M1a 没有实现这条语义"; break;
        case kLiftStopInvalid: why = "解码得到 Invalid"; break;
        case kLiftStopDivZero: why = "除零（#DE）"; break;
        case kLiftStopDivOverflow: why = "div 商溢出（#DE）"; break;
        case kLiftStopIdivOverflow: why = "idiv 商溢出（#DE）"; break;
        case kLiftStopSseAlign:
            why = "MOVAPS/MOVDQA 的 m128 操作数未按 16 字节对齐（SDM：对齐违例 #GP）";
            break;
        case kLiftStopAtomic:
            // ★ C2 闸的语义**唯一一份**在 `runtime/guest_atomic.h`（本 case 不另写判据）：
            //   · 主线程 / 音频 feeder ⇒ 放行（生成代码的正常路径**不会**跳到这里）；
            //   · 其它执行流（winmm 第二上下文）⇒ 置停 + 静态 stop_why + 一行 stderr。
            //   ⇒ 走到这里而闸放行 = 生成代码与布局契约不一致（宿主自身 bug）⇒ 响亮退出。
            if (lift::guestAtomicGate(cpu, ea, lift::GuestAtomicKind::LockPrefix, nullptr)) {
                std::fprintf(stderr,
                             "[lift_stop] kLiftStopAtomic 但 C2 闸放行（主线程 / feeder）@ %08X ⇒ "
                             "宿主自身 bug\n",
                             ea);
                std::fflush(stderr);
                std::_Exit(4);
            }
            return;
        default:
            std::fprintf(stderr, "[lift_stop] 未知 kind=%u @ %08X ⇒ 宿主自身 bug\n", kind, ea);
            std::fflush(stderr);
            std::_Exit(4);
    }
    // 诊断面（⛔ 不进任何判据）：与解释器的 `unimplemented` / `trapInt` / `cpuFault` 同一档信息量。
    std::fprintf(stderr, "\n=== guest stop (lifted) ===\n  why : %s\n  ea  : %08X\n", why, ea);
    lift::dumpAtEa(cpu, ea, stderr);
    lift::dumpRegisters(cpu, stderr);
    std::fflush(stderr);
    cpu.running = false;
    cpu.stop_why = why;
}

// ---------------------------------------------------------------------------------------
// ③ 段基址（诊断接口；生成器已把 `fs:`/`gs:` inline —— `eaOf` 直接读 `%cpu` 的 fs_base/gs_base）
// ---------------------------------------------------------------------------------------
extern "C" std::uint32_t lift_fs_base(void* cpu_ptr) {
    // 前置条件 `cpu_ptr != nullptr`（`lift_abi.h` 文件头）；本轮生成器 inline `fs:`/`gs:` ⇒ 当前零调用点。
    return static_cast<lift::X86*>(cpu_ptr)->fs_base;
}

extern "C" std::uint32_t lift_gs_base(void* cpu_ptr) {
    // 同上：前置条件在文件头，当前零调用点（`.ll` 侧仍可能 declare，⛔ 不要顺手删函数）。
    return static_cast<lift::X86*>(cpu_ptr)->gs_base;
}

// ---------------------------------------------------------------------------------------
// ④ lift_x87_sem —— 生成代码的 x87 宿主 helper（检查点 2 / D49）
// ---------------------------------------------------------------------------------------
// ★ 发射器把**超越函数族**（fsin/fcos/fsincos/fptan/fpatan/fyl2x/fyl2xp1/f2xm1）与
//   fprem/fprem1/fscale/fxtract/fxam 发成 `call void @lift_x87_sem(ptr %cpu, i32 <Op>)`。
//   理由：它们在本语料合计 <100 次/300 帧，而语义是"libm + 一堆边界"，内联不划算。
// ★ **语义只有一处**：这里转给 `execX87NoOperand`（`exec_fpu.cpp`）⇒ 就是解释器那条路径。
//   ⛔ 不许在这里另写一份公式（那会造出第二个模型）。
// ★ 无属性声明（`.ll` 里是 `declare void @lift_x87_sem(ptr, i32)`）：它读写 `%cpu` 指向的
//   状态对象（两层指针），与 `lift_one` 同一条理由 —— `argmemonly` / `readnone` 会变成
//   "可以被 LLVM 合法利用的假前提"。
extern "C" void lift_x87_sem(void* cpu_ptr, std::uint32_t op) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；只由超越函数站点发
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    if (!lift::execX87NoOperand(cpu, static_cast<lift::Op>(op))) {
        // `execX87NoOperand` 只在"op 需要操作数"这类生成器内部不一致时失败 ⇒ 当作停机上报。
        std::fprintf(stderr, "[lift_x87_sem] op=%u 的单指令语义失败 @ eip=%08X ⇒ %s\n", op, cpu.eip,
                     cpu.stop_why != nullptr ? cpu.stop_why : "(未登记理由)");
        std::fflush(stderr);
        if (cpu.running) {
            cpu.running = false;
            cpu.stop_why = "lift_x87_sem: execX87NoOperand 返回 false 但没有置停";
        }
    }
}

namespace {

// ★ `lift_shim` / `lift_shim_id` 的**同一份**实现（见 lift_abi.h 的两个入口契约）。
//   `id_plus_one == 0` ⇒ 不知道 id ⇒ 走"注册表反查"的老路（`lift_shim` 的路径）；
//   `id_plus_one != 0` ⇒ AOT 的派发循环已经把 id 解析好了 ⇒ **零反查**（不拿 shims 锁、不扫 defs_）。
//   ★ P1b：没有 `st` —— 寄存器现场就是 `cpu.r[]`。
std::uint32_t liftShimCommon(std::uint32_t id_plus_one, std::uint32_t stub_ea, void* cpu_ptr) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）：调用方 = trampoline / 夹具
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    assert(cpu.shims != nullptr);  // 前置条件（文件头）：`AotHost::prepare` 无条件装
    assert(cpu.mem != nullptr);    // 同上
    // ① 寄存器现场就是 `cpu.r[]`（生成物入口把 `%st` 派生到同一块内存）⇒ **没有物化这一步**。
    //    `invoke` 第一条就 `mem->rd32(cpu.esp())` 取返回地址；eip 只是诊断面，但口径要与解释器
    //    一致 —— dispatcher 命中 shim 块时 cpu.eip 就是这个桩 EA。
    cpu.eip = stub_ea;
    // ② 桩 EA → id。★ 为什么**不**用 `(stub_ea - 桩页) >> 2`（任务书 §2.1 的字面公式）：
    //    id 是**注册序**（`shims.cpp:169/238`），stub 槽是**导入序 / 发号序**（`shims.cpp:319/340`），
    //    两者在真机上本来就不一定相等；夹具（`tests/fixture.h:24` 的 `kStubBase = 0x7FFE2000`
    //    + `use()` 自己发号）更是明确不等。字面公式在这里会拿到一个错的 id ⇒ 调错 shim。
    //    ⇒ 唯一来源是**注册表**（`ShimRegistry::idForStub` / `byStubEa`）。
    //    2026-12-10（P0 产品面清理）：原先还有一条"块缓存里 `installShim(ea, id)` 记下的
    //    `shim_id`"来源；块缓存随解释器退役后那条路已删 ⇒ 现在只有注册表反查这一条回落路径。
    std::uint32_t id = 0;
    bool found = false;
    if (id_plus_one != 0) {
        // ★ AOT 快路径：id 已经由调用方解析（`lift_shim_id`），这里**不再**反查。
        id = id_plus_one - 1u;
        found = true;
    }
    if (!found) {
        id = cpu.shims->idForStub(stub_ea);
        // id 0 是合法登记；只有"反查不到"才该响亮失败
        found = (id != 0) || (cpu.shims->byStubEa(stub_ea) != nullptr);
    }
    if (!found) {
        // 与"未实现的导入"共用**同一个**响亮停机点（不新增静默路径）：running=false +
        // stop_kind/stop_why 已写 ⇒ 下面的 kLiftHalt 会让 trampoline 停下来报。
        const std::uint32_t ret_ea = cpu.mem->rd32(cpu.esp());
        lift::trapUnimplemented(cpu, "(lift)", "lift_shim", "桩 EA 不在 shim 注册表里", ret_ea, stub_ea);
    } else if (!cpu.shims->invokeById(cpu, id)) {
        const std::uint32_t ret_ea = cpu.mem->rd32(cpu.esp());
        lift::trapUnimplemented(cpu, "(lift)", "lift_shim", "invokeById 找不到这个 id", ret_ea, stub_ea);
    }
    // ③ shim 体直接改 `cpu.r[]`（`QueryPerformanceCounter` 自己写的 EDX 就在同一份现场里）
    //    ⇒ **没有回读这一步**（P1b 之前那是"整块回读到 `*st`"，而 `st` 现在就是 `cpu.r[]`）。
    // ④ running == false ⇒ 停机哨兵（trampoline 负责报 stop_kind / stop_why）
    return cpu.running ? cpu.eip : ::kLiftHalt;
}

// =========================================================================================
// ★ 时钟读数的**唯一一份**宿主叶子（M2′ 用；B2′ 直呼不再有快路径）
// =========================================================================================
// `lift_now_ms` = `Clock::nowMs()` 的同一次读数（⛔ 不在这里复制时钟公式；`shimTimeGetTime`
// 走的是同一个 `Clock::nowMs()`，两条路只在"谁调用它"上不同）。
//   ★ 为什么必须是**本 TU** 的叶子：LTO 是唯一形状（2026-12-04 起），`lift_abi.cpp` **恒**编 bitcode
//     （`src/CMakeLists.txt` 的 source file properties）⇒ 只有本 TU 的叶子才可能被内联；
//     `shims/*.cpp` 只有 `LIFT_AOT_LTO_RUNTIME=ON`（默认 OFF）时才进 LTO 单元。
//   ★ 匿名 namespace 的 static（不是 `extern "C"`）：ABI 面不扩大。
std::uint32_t lift_now_ms(lift::X86& cpu) { return cpu.clock->nowMs(); }

}  // namespace

extern "C" std::uint32_t lift_shim(std::uint32_t stub_ea, void* cpu_ptr) {
    return liftShimCommon(0u, stub_ea, cpu_ptr);
}

extern "C" std::uint32_t lift_shim_id(std::uint32_t id_plus_one, std::uint32_t stub_ea,
                                      void* cpu_ptr) {
    return liftShimCommon(id_plus_one, stub_ea, cpu_ptr);
}

// ---------------------------------------------------------------------------------------
// ★ B2′（2026-11-29）：`lift_shim_import` —— AOT 在 `call [IAT 槽]` 站点**直呼**的那一条
//
// 判定顺序（**照设计单 §3.1**，每一步对应今天的一个行为；⛔ 不要重排）：
//   ⓪  调用方契约（空指针 ⇒ 入口 `assert`；Release/NDEBUG 下是 UB，由平台 fault handler 接成
//       `=== host fault` + `_Exit(4)` —— 2026-12-08 起不再有各入口自己的 `_Exit(4)` 判空块）。
//   ⓪′ 内存没装配 ⇒ `assert(cpu.mem)`（生产由 `aot_run` 无条件装配；不再走 `lift_dyn` 的响亮停）。
//   ①  表没建 / idx 越界 / 关档 ⇒ **返回槽值**（= 今天 `call [IAT]` → `lift_dyn(槽值)` 未命中的契约）。
//   ②  槽值 != 这个导入的桩 EA ⇒ **返回槽值**（`call [IAT]` 是真间接调用；交回同一段 trampoline 裁决）。
//      ★ 静态证明（`.tmp/iat-static/report.md`）显示 AGE.EXE 的 guest 代码 0 处写 IAT 槽 ⇒ 这一格
//        今天恒等；它保留的唯一理由是"漂了就退化成逐位等价的回退"。
//   ③  命中且槽值 sane ⇒ **返回桩 EA**（交回 trampoline 跑 shim + 后置段；`fn == nullptr` 同一格，
//      由 `invokeById` 走同一条 `trapUnimplemented`）。
//
// ★★ 2026-11-29 收窄（复审 `.tmp/m1-review/report.md` 的 S1-1）：本函数**从不碰寄存器镜像**。
//   原先这里有一条"ClockMs 全内联"（把 `st` 当 `LiftRegs&` 写 EAX/ESP）——生产 AOT 的 `%st` 是
//   `cpu.r[0]` 的**别名**，而 `lift_abi.h` 的 `liftRegsView` 注记明令禁止形成指向 `X86` 的
//   `LiftRegs*`（严格别名 UB，LTO 下可能把回写重排掉）。⇒ 那条快路径整条删除（`timeGetTime` 的
//   执行改挂在 `aot/shim_clock_fast.h` 的 `liftClockMsShimFast`，驱动的是真 `X86`，不产生任何
//   `LiftRegs*`）。★ 2026-12-10 起该叶子只由 direct helper 调用（trampoline 的 M2′ 分支已删）。
//   ★ 2026-12-09（P1b）：连 `st` 参数都没有了 —— 这条收窄从"参数保留但不用"变成结构性事实。
//
// ⛔ 不拿 shims 锁；⛔ 不改 `liftShimCommon` 的 id 判定顺序（它只被 `lift_shim` / `lift_shim_id` 调）。
// ---------------------------------------------------------------------------------------
// ⛔ 导入直呼闸门的运行期开关（`liftShimImportOff` / `--no-shim-import`）已于记录项 6 收尾删除：
//   想回退整段直呼就 `-DLIFT_SHIM_IMPORT=OFF` 重配 + 重建（`core/shim_fast.h` 的 `kShimImport`）。
// ★ trace 的运行期开关（启动期写、运行期只读；见 `lift_abi.h`）。
//   ★ direct 的 A/B 已改编译期（`-DLIFT_CLOCK_DIRECT=OFF` / `-DLIFT_SHIM_DIRECT=OFF`）⇒ 这里
//     不再有 direct 的运行期开关。
bool lift::liftAotShimTrace = false;
// ★ 后置段量法（设计 §5.2，opt-in）：默认关 ⇒ helper 只付一次 bool 判空；trampoline 只付一次
//   `last != 0` 判空（默认档 last 恒 0）。
std::atomic<bool> lift::liftClockDirectGapOn{false};
std::atomic<std::uint64_t> lift::liftClockDirectLastInsns{0};
std::atomic<std::uint64_t> lift::liftClockDirectMaxGapInsns{0};
std::atomic<std::uint64_t> lift::liftClockDirectMaxGapCount{0};

namespace {
std::atomic<std::uint64_t> g_importGeneric{0};
std::atomic<std::uint64_t> g_importFallback{0};
// ★ ClockMs 叶子（`liftClockMsShimFast`）执行次数。2026-12-10 起 trampoline 的 M2′ 分支已删
//   ⇒ 它的唯一调用方是 `lift_clock_ms_direct` ⇒ 与 `g_clockDirect` 同值（两栏互为自证）。
std::atomic<std::uint64_t> g_clockFastCalls{0};
// ★ Peek 叶子（`liftPeekShimFast`）执行次数。M4 trampoline 分支已删 ⇒ 唯一调用方是
//   `lift_peek_direct` ⇒ 与 `g_peekDirect` 同值。
std::atomic<std::uint64_t> g_peekFastCalls{0};
// ★ direct-clock（2026-11-30）：生成物 direct 站点真的执行了快叶子的次数 / gate 命中但返回 stub 的次数。
std::atomic<std::uint64_t> g_clockDirect{0};
std::atomic<std::uint64_t> g_clockDirectSlow{0};
// ★ Peek direct（2026-11-30）：生成物绝对槽 direct 站点真的执行了 `liftPeekShimFast` 的次数 /
//   gate 命中但返回 stub 的次数（与 `clock-direct` 两栏同口径）。
std::atomic<std::uint64_t> g_peekDirect{0};
std::atomic<std::uint64_t> g_peekDirectSlow{0};

// ★ A（2026-11-30）：导入槽闸门 —— `lift_shim_import`（绝对槽）与 `lift_shim_reg`（寄存器来源）
//   **共用这一段**（⛔ 不写第二套 dispatch / 不复制 `rd32` + `stub_ea` 比较）。
//
//   成功判据：`def` 存在 && `rd32(slot_ea) == def->stub_ea`。
//   失败判据：表没建 / idx 越界 / 编译期关档（`-DLIFT_SHIM_IMPORT=OFF`）⇒ 失败；
//             槽值 != 该导入的桩 EA ⇒ 失败（真间接调用 / guest 改写过槽）。
//   回退值**参数化**：`slot_fallback` = true ⇒ 回退槽的当前值（`lift_shim_import` 的今天契约）；
//                       false ⇒ 回退 `reg_fallback`（`lift_shim_reg` 的 `regv`）。
//   ★ 命中与失败必须由 `hit` 区分，⛔ 不能拿"返回值 == 回退值"猜（回退值可能恰好等于桩 EA）。
//   ★ direct-clock（2026-11-30）：本函数改成**纯判定**（不再自增 `generic` / `fallback`），由三个
//     调用方各自记账（`lift_shim_import` / `lift_shim_reg` 记 generic / fallback，direct 记
//     `clock_direct` / `clock_direct_slow` / `fallback`）⇒ ⛔ 不双计。`def` 同时返回给 direct
//     复用（避免二次 `byImportIndex`）。
struct ImportGateResult {
    bool hit = false;
    std::uint32_t value = 0;  // hit ⇒ 桩 EA；否则 = 回退值
    const lift::ShimDef* def = nullptr;  // hit ⇒ 那个导入的登记项；否则 nullptr
};

ImportGateResult importGate(lift::X86& cpu, std::uint32_t import_index, std::uint32_t slot_ea,
                            std::uint32_t reg_fallback, bool slot_fallback, bool require_reg) {
    assert(cpu.shims != nullptr);  // 前置条件（`lift_abi.h` 文件头）：`AotHost::prepare` 无条件装
    assert(cpu.mem != nullptr);    // 同上
    // ① 表没建 / idx 越界 / 编译期关档（`LIFT_SHIM_IMPORT=OFF`）
    //   ★ 记录项 6：运行期 bool（`liftShimImportOff` / `--no-shim-import`）已删；OFF 档
    //     `if constexpr` 让 `byImportIndex` 整段不编 ⇒ `def` 恒空 ⇒ 直接走 miss（返回槽值 / `regv`）。
    const lift::ShimDef* def = nullptr;
    if constexpr (lift::kShimImport) {
        def = cpu.shims->byImportIndex(import_index);
    }
    if (def == nullptr) {
        return ImportGateResult{false, slot_fallback ? cpu.mem->rd32(slot_ea) : reg_fallback, nullptr};
    }
    // ② 槽值一致性闸门（唯一的等价性载体）：槽里不是这个导入的桩 ⇒ 这是一次真间接调用
    const std::uint32_t slotv = cpu.mem->rd32(slot_ea);
    if (slotv != def->stub_ea) {
        return ImportGateResult{false, slot_fallback ? slotv : reg_fallback, nullptr};
    }
    // ②′（仅寄存器来源）：静态分析可能多说了一个站点 ⇒ 寄存器真值必须**等于**槽值。
    //   ⛔ 这一条是"静态分析只决定候选、运行期闸门决定语义"的落点；少了它，(b) 用例会误直呼。
    if (require_reg && reg_fallback != slotv) {
        return ImportGateResult{false, reg_fallback, nullptr};
    }
    // ③ 命中且槽值 sane ⇒ 把桩 EA 交回（⛔ 不在这里执行 shim、⛔ 不在这里计数 `call_count`：
    //   `invokeById` 会记，重复就是双计）。
    return ImportGateResult{true, def->stub_ea, def};
}
}  // namespace

extern "C" std::uint32_t lift_shim_import(std::uint32_t import_index, std::uint32_t slot_ea,
                                          void* cpu_ptr) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物恒传有效状态
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    // ⓪′ 内存 / 注册表没装配是**前置条件**（文件头）：`importGate` 入口的 `assert` 覆盖这一格。
    // ①–③ 交给**共用**的导入槽闸门（见上方的 `importGate`）：本函数回退**槽值**
    //   （= 今天 `call [IAT]` → `lift_dyn(槽值)` 未命中的契约）。
    //   ★ direct-clock 起闸门是**纯判定**：本函数自己记账（命中 = generic，失败 = fallback）。
    const ImportGateResult gate = importGate(cpu, import_index, slot_ea, /*reg_fallback=*/0u,
                                             /*slot_fallback=*/true, /*require_reg=*/false);
    if (gate.hit) {
#if LIFT_INSTRUMENT
        g_importGeneric.fetch_add(1u, std::memory_order_relaxed);  // 热路径 ⇒ OFF 档编译期消失
#endif
    } else {
        // ★ `fallback` **恒开**：冷路径（闸门失败 / 降级），是"直呼闸门还在生效"的唯一信号。
        g_importFallback.fetch_add(1u, std::memory_order_relaxed);
    }
    return gate.value;
}

// ★ A（2026-11-30）：寄存器来源的导入直呼（`mov r32,[IAT 槽]` + `call r`）。
//   ⛔ 判据只有"共用闸门"那三步（见 `lift_abi.h` 的契约）；失败**唯一**的回退是 `lift_dyn`。
extern "C" std::uint32_t lift_shim_reg(std::uint32_t import_index, std::uint32_t slot_ea,
                                       std::uint32_t regv, void* cpu_ptr) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物恒传有效状态
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    // ⓪′ 内存没装配是**前置条件**（文件头）：`importGate` 入口的 `assert` 覆盖这一格。
    // ①②③ 共用闸门；失败回退 `regv`（不是槽值：寄存器来源的语义就是"寄存器里是什么"）。
    //   ★ direct-clock 起闸门是**纯判定**：本函数自己记账（命中 = generic，失败 = fallback）。
    const ImportGateResult gate = importGate(cpu, import_index, slot_ea, /*reg_fallback=*/regv,
                                             /*slot_fallback=*/false, /*require_reg=*/true);
    if (gate.hit) {
#if LIFT_INSTRUMENT
        g_importGeneric.fetch_add(1u, std::memory_order_relaxed);  // 热路径 ⇒ OFF 档编译期消失
#endif
        return gate.value;  // == def->stub_ea（交回 trampoline 跑 shim）
    }
    g_importFallback.fetch_add(1u, std::memory_order_relaxed);
    // ★ 失败的唯一回退：今天 `call reg` 那条路（`lift_dyn` 查派发表 + 尾调用）。
    //   ⛔ 不在这里执行 shim / 不复制 dispatch（AGENTS §12.8 第 1 条：执行来源只有 IR 与 shim）。
    return ::lift_dyn(cpu_ptr, regv);
}

// ---------------------------------------------------------------------------------------
// ★ direct-clock（2026-11-30）：A 站点表里 `def->fast == ClockMs` 的那些站点（今天 3 个
//   `timeGetTime` 热站）的直呼。判据顺序与 `lift_shim_reg` **逐字相同**（共用闸门，⛔ 不重排），
//   只在"命中"之后多一步：能快就**执行既有叶子** `liftClockMsShimFast`，不能快就返回 `stub_ea`
//   交回 trampoline（`[aot-shim]` / 后置段 / `requireClock` 诊断全部保留）。
//
//   ⛔ 本函数**不写时钟语义**：`nowMs()` / `shimNoteCall` / EAX/ESP/EIP 的写法（以及"为什么这个叶子
//      **不取 `GuestToken`**："只读 Clock + 自己的 `[esp]`，不碰容器"）全在 `liftClockMsShimFast` 里（唯一一份）。
//   ⛔ 不复制 dispatch：gate 失败仍只有 `lift_dyn(cpu, regv)` 这一条回退。
//   ★ 2026-12-10：trampoline 的 M2′ 快分支已删；direct 的 A/B 改**编译期**
//     （`-DLIFT_CLOCK_DIRECT=OFF` ⇒ 生成期不发 `@lift_clock_ms_direct`，本 helper 不被调用）。
// ---------------------------------------------------------------------------------------
namespace {
// ★ 变异锚（`tools/mutate-check.mjs` 的 `direct ClockMs 的 regv` 条目）：把 direct 自己的
//   `regv == slotv` 闸门关掉 —— `lift_shim_reg` 那次调用仍是 true（A 的守卫不受影响）。
constexpr bool kDirectRequireReg = true;
}  // namespace

extern "C" std::uint32_t lift_clock_ms_direct(std::uint32_t import_index, std::uint32_t slot_ea,
                                              std::uint32_t regv, void* cpu_ptr) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物恒传有效状态
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    // ⓪ 服务前置条件（`lift_abi.h` 文件头）：`cpu.clock` 由 `AotHost::init` / `BareFixture`
    //   **无条件**装配（winmm 第二上下文也整份拷贝同一个 Clock 指针）。
    assert(cpu.clock != nullptr);
    // ⓪′ 内存没装配是**前置条件**（文件头）：`importGate` 入口的 `assert` 覆盖这一格。
    // ①②③ 共用闸门；失败**唯一**回退 `lift_dyn`（与 `lift_shim_reg` 逐位相同）。
    const ImportGateResult gate = importGate(cpu, import_index, slot_ea,
                                             /*reg_fallback=*/regv, /*slot_fallback=*/false,
                                             /*require_reg=*/kDirectRequireReg);
    if (!gate.hit) {
        g_importFallback.fetch_add(1u, std::memory_order_relaxed);
        return ::lift_dyn(cpu_ptr, regv);
    }
    const lift::ShimDef* const def = gate.def;  // == byImportIndex(idx)，bind 后稳定
    // ④ trace（仅 `LIFT_INSTRUMENT` 档）/ `def->fast != ClockMs`（登记降级）⇒ 返回 stub，
    //    让 trampoline 的**既有** shim 分支执行（诊断 / 后置段一行不丢）。
    bool trace = false;
    if constexpr (lift::kInstrument) {
        trace = lift::liftAotShimTrace || cpu.shims->trace();
    }
    if (!lift::clockMsShimFastAllowed(def, trace)) {
        g_clockDirectSlow.fetch_add(1u, std::memory_order_relaxed);
        return def->stub_ea;  // `%next != resume` ⇒ 生成代码 `ret i32` 交回 trampoline
    }
    // ⑤ 真 direct：寄存器现场就是 `cpu.r[]`（P1b：没有 `st`，没有物化 / 回读）。
#if LIFT_INSTRUMENT
    g_clockDirect.fetch_add(1u, std::memory_order_relaxed);  // 热路径 ⇒ OFF 档编译期消失
#endif
    // ★ 后置段量法（opt-in）：`flushTick` 已在宿主调用前把挂账条数 flush 掉 ⇒ 这个数是精确的。
    //   ★ 只记**区间内第一次** direct 命中（`last == 0` 才写）—— 这样 gap 量的是"从第一次
    //     未被 trampoline 观测到的 direct 到下一次块边界"，⛔ 不会被同区间后续 direct 覆盖成低估。
    if (lift::liftClockDirectGapOn.load(std::memory_order_relaxed)) {
        std::uint64_t expected = 0;
        lift::liftClockDirectLastInsns.compare_exchange_strong(expected, cpu.insns,
                                                              std::memory_order_relaxed,
                                                              std::memory_order_relaxed);
    }
    const std::uint32_t ret = lift::liftClockMsShimFast(cpu, *def);
    return ret;  // == 调用前的 [esp] = resume EA
}

// ---------------------------------------------------------------------------------------
// ★ Peek direct（2026-11-30，通用 shim 第二例）：`PeekMessageA` 的**绝对 IAT 槽**直呼。
//   判定顺序照 `lift_shim_import` / `lift_clock_ms_direct`（⛔ 不重排）：
//     ⓪ 调用方契约 → ⓪′ 内存没装配 → ①②③ 共用 `importGate`（失败**返回槽值**，与
//     `lift_shim_import` 逐位相同）→ ④ 能快吗（trace / fast / LIFT_WATCH）→
//     ⑤ 执行**既有叶子** `liftPeekShimFast`。
//   ★ 新增的语义只有一条（设计 §4.2 的硬点）：叶子**不看** `cpu.running`（trampoline 紧接着查）；
//     `writeMsg` 的 guest 缓冲 fault 会置 `running=false` ⇒ 这里必须返回 `kLiftHalt`，
//     否则生成代码会把一次 fault 当成"resume"，**继续跑 guest**。
//   ★ 没有 `st`（P1b）：寄存器现场就是 `cpu.r[]`，执行前后不需要任何物化 / 回读。
//   ⛔ 不复制消息队列语义（只有 `shimPeekMessageA` 一份）；⛔ 不重复记账（叶子内 `shimNoteCall`）。
//   ★ 2026-12-10：trampoline 的 M4 快分支已删；direct 的 A/B 改**编译期**
//     （`-DLIFT_SHIM_DIRECT=OFF` ⇒ 生成期不发 `@lift_peek_direct`，本 helper 不被调用）。
// ---------------------------------------------------------------------------------------
extern "C" std::uint32_t lift_peek_direct(std::uint32_t import_index, std::uint32_t slot_ea,
                                          void* cpu_ptr) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物恒传有效状态
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    // ⓪ 服务前置条件（`lift_abi.h` 文件头）：主线程上下文由 `AotHost::init` / `BareFixture`
    //   无条件装配 `windows`；winmm 第二上下文**故意** `windows = nullptr`（`winmm_context.cpp`），
    //   它的 UI 入口由 `hostThreadGate` 在 shim 体内先拦。⛔ 不要给它接 WindowManager。
    assert(cpu.windows != nullptr || !cpu.guest_thread_is_main);
    // ⓪′ 内存没装配是**前置条件**（文件头）：`importGate` 入口的 `assert` 覆盖这一格。
    // ①②③ 共用闸门；失败**返回槽值**（= 今天 `lift_shim_import` 的契约；⛔ 不转 `lift_dyn`）。
    //   ★ 与 `lift_shim_import` 同一栏 `fallback`：direct 替换了那个站点的调用，每个失败事件只记一次。
    const ImportGateResult gate = importGate(cpu, import_index, slot_ea, /*reg_fallback=*/0u,
                                             /*slot_fallback=*/true, /*require_reg=*/false);
    if (!gate.hit) {
        g_importFallback.fetch_add(1u, std::memory_order_relaxed);
        return gate.value;  // == rd32(slot_ea)，逐位等同 lift_shim_import
    }
    const lift::ShimDef* const def = gate.def;  // == byImportIndex(idx)，bind 后稳定
    // ④ trace（仅 `LIFT_INSTRUMENT` 档）/ `def->fast != PeekDirect` / `fn == nullptr`（登记降级）/
    //    `LIFT_WATCH` 开档 ⇒ 返回 stub，让 trampoline 的**既有** shim 分支执行
    //    （诊断 / 后置段 / 停因分类一行不丢）。
    bool trace = false;
    if constexpr (lift::kInstrument) {
        trace = lift::liftAotShimTrace || cpu.shims->trace();
    }
    if (!lift::peekShimFastAllowed(def, trace)) {
        g_peekDirectSlow.fetch_add(1u, std::memory_order_relaxed);  // 冷路径、恒开
        return def->stub_ea;  // `%next != resume` ⇒ 生成代码 `ret i32` 交回 trampoline
    }
    // ⑤ 真 direct：寄存器现场就是 `cpu.r[]`（P1b：没有 `st`，没有物化 / 回读）。
#if LIFT_INSTRUMENT
    g_peekDirect.fetch_add(1u, std::memory_order_relaxed);  // 热路径 ⇒ OFF 档编译期消失
#endif
    const std::uint32_t ret = lift::liftPeekShimFast(cpu, *def);  // 唯一一份 shim 体
    // ★★ 硬点（设计 §4.2）：叶子不看 `running`；`writeMsg` 的 fault 已经把它置 false
    //   ⇒ 这里必须复现旧路 `liftShimCommon` 的 `cpu.running ? eip : kLiftHalt`。
    //   ⛔ 不要"直接 return ret"：那会让生成代码把一次 guest fault 当成 resume（静默继续）。
    return cpu.running ? ret : ::kLiftHalt;
}

namespace lift {
ShimImportReadout shimImportReadout() {
    ShimImportReadout r;
    r.generic = g_importGeneric.load(std::memory_order_relaxed);
    r.fallback = g_importFallback.load(std::memory_order_relaxed);
    r.clock_fast = g_clockFastCalls.load(std::memory_order_relaxed);
    r.peek_fast = g_peekFastCalls.load(std::memory_order_relaxed);
    r.clock_direct = g_clockDirect.load(std::memory_order_relaxed);
    r.clock_direct_slow = g_clockDirectSlow.load(std::memory_order_relaxed);
    r.peek_direct = g_peekDirect.load(std::memory_order_relaxed);
    r.peek_direct_slow = g_peekDirectSlow.load(std::memory_order_relaxed);
    return r;
}
}  // namespace lift

namespace lift {

// ★ ClockMs 叶子（2026-11-29）：`lift_clock_ms_direct` 用的执行叶子（契约 / 判据见
//   `shim_clock_fast.h`）。**唯一调用方** = `lift_clock_ms_direct`（trampoline 的 M2′ 分支已于
//   2026-12-10 删除）。
//   这是**同一个** `timeGetTime`（`shims/kernel32_time.cpp` 的 `shimTimeGetTime`）的等价执行：
//   它只做 `call.result = cpu.clock->nowMs()` 一件事，`invokePrepared` 再把它搬进 EAX、`+4` ESP、置 EIP。
//   ⛔ 不要在这里补"shim 后置段"的任何一项（帧读数 / 停机归类 / 定时器）：那些仍由 `aot_run.cpp`
//     的同一条分支在**调用之后**做 —— 本函数只是"怎么执行 shim"，不是"执行完做什么"。
std::uint32_t liftClockMsShimFast(X86& cpu, const ShimDef& def) {
    assert(cpu.mem != nullptr);  // 前置条件（`lift_abi.h` 文件头）：生产装配恒非空
#if LIFT_INSTRUMENT
    g_clockFastCalls.fetch_add(1u, std::memory_order_relaxed);  // 热路径 ⇒ OFF 档编译期消失
#endif
    // 记账：绕开了 `invokeById` ⇒ `prepareLocked` 那两笔在这里补（与 trampoline 老路同一口径）。
    //   ★ `called`/`call_count` 由 `shimNoteCall` 用 `std::atomic_ref` 写（与 `prepareLocked` 同一对字段）
    //     ⇒ 本身不依赖令牌。
    shimNoteCall(def);
    // ★★ 本叶子**不取 `GuestToken`**（2026-12-09 用户裁决：「获取时间本来就不需要 token」）：
    //   它只做两件**只读**事 —— ① 读**本执行流自己**栈顶的返回地址（`[esp]`：上面那条 `call` 刚 push 的，
    //   别的执行流不写同一份栈）；② `lift_now_ms(cpu)` = `Clock::nowMs()`。
    //   · `Clock` 的暂停三字段由 `seq_` 的 **seqlock** 包成一次一致快照（`core/clock.h` 的 `snap()`），
    //     读者本来就可以与 `Control::serve` 的 freeze/unfreeze 并发 —— winmm 的第二执行流就是这么读的
    //     ⇒ 跨线程一致性**不靠令牌**，靠 seqlock（旧注释「前提是暂停三字段原子化」早已落地）。
    //   · 它**不碰**任何 guest 可见共享容器（GuestHeap / HandleTable / Vfs / ComRegistry / SurfaceArena /
    //     guest 内存账本 —— `GuestToken` 的不变式只覆盖这些，见 `core/guest_token.h` 文件头），
    //     也不跑观察者 / 消息队列（那是 `liftPeekShimFast`，令牌照旧）。
    //   ⛔ 不要"为了对称"把令牌加回来：主线程块边界已持有时这里只是多一对重入取/放；feeder 上则是
    //      真的抢一次 mutex ⇒ 两处都是纯税，且没有任何容器访问需要它保护。
    //   ⚠ `rd32` 与 guest 指令的普通读是**同一个入口**（直接 `memcpy`；`LIFT_SAFE_MEMORY=1` 时多一次
    //     只读的 `committed()` 检查）⇒ 它不是容器访问：令牌从来不是 guest 内存读的保护。
    const std::uint32_t ret = cpu.mem->rd32(cpu.esp());  // = `invokePrepared` 的第一条
    const std::uint32_t ms = lift_now_ms(cpu);           // 唯一一份时钟读数（⛔ 不复制公式）
    cpu.eax() = ms;
    cpu.esp() += 4u;  // stdcall 0 参 ⇒ 只弹返回地址
    cpu.eip = ret;
    return ret;  // = 老路的 `cpu.running ? cpu.eip : kLiftHalt`
}

// ★ Peek 叶子（2026-11-30）：`lift_peek_direct` 用的 `PeekMessageA` 执行叶子（契约 / 判据见
//   `shim_peek_fast.h`）。**唯一调用方** = `lift_peek_direct`（trampoline 的 M4 分支已于
//   2026-12-10 删除）。**直呼同一个 `shimPeekMessageA`**（消息队列 / 过滤 / `WM_QUIT` /
//   控制层 / 读点观察者全由它处理），只把 `invokeById` + `invokePrepared` 的**框架税**换成这里：
//   · 不拿 shims 锁、不建 `prepareLocked` 的 48 B POD（`def` 已是稳定登记项）；
//   · 仍**照 invokePrepared 的顺序**建 `ShimCall`（含 `call.def` 的栈上 POD 视图）、取 `GuestToken`
//     + `check("shim.invoke")`、写 EAX、`take_control` 短路、弹参、置 EIP、返回返回地址。
//   ⛔ 不要在这里补"shim 后置段"（帧读数 / 停机归类 / 定时器）—— 那仍由 `aot_run.cpp` 的同一条
//      分支在**调用之后**做；本函数只是"怎么执行 shim"，不是"执行完做什么"。
std::uint32_t liftPeekShimFast(X86& cpu, const ShimDef& def) {
    assert(cpu.mem != nullptr);  // 前置条件（`lift_abi.h` 文件头）：生产装配恒非空
#if LIFT_INSTRUMENT
    g_peekFastCalls.fetch_add(1u, std::memory_order_relaxed);  // 热路径 ⇒ OFF 档编译期消失
#endif
    // 记账：绕开了 `invokeById` ⇒ `prepareLocked` 那两笔在这里补（与 trampoline 老路同一口径）。
    shimNoteCall(def);
    const std::uint32_t ret_ea = cpu.mem->rd32(cpu.esp());  // = `invokePrepared` 的第一条

    // ★ `ShimCall::def` 的类型是 `const ShimCallDef*`（热路径 POD 视图）⇒ 这里按 `prepareLocked`
    //   的同一组字段建一份栈上视图（`fn` 返回即失效，与老路同寿命）。Peek 的 shim 体今天不读它，
    //   但"等价于 invokePrepared"包括这一格 ⇒ 不省。
    ShimCallDef local;
    local.module = def.module.c_str();
    local.name = def.name.c_str();
    local.reason = def.reason;
    local.fn = def.fn;
    local.stub_ea = def.stub_ea;
    local.id = def.id;
    local.conv = def.conv;
    local.argc = def.argc;

    ShimCall call;
    call.cpu = &cpu;
    call.conv = def.conv;
    call.argc = def.argc;
    call.ret_ea = ret_ea;
    call.def = &local;
    // 式子照 `invokePrepared:619`：对已过 `bind()` 硬检的 `PeekMessageA` 恒为 5*4 = 20。
    call.stdcall_bytes = (def.conv == Conv::Stdcall) ? static_cast<std::uint32_t>(def.argc) * 4u : 0u;

    {
        // ★ 令牌**必须取**（⛔ 不豁免）：`invokePrepared` 的不变量是"每次 shim 调用都持 `GuestToken`"，
        //   本函数只换"怎么执行"，不换这条纪律。插件观察者（`onReadPoint`）可能碰 guest 共享容器
        //   ⇒ 观察者用例直接读 `heldByCurrentThread()`（`tests/lift_shim_import.cpp` 的 peek/observer-token）。
        GuestToken::Guard peek_token(guestToken());
        guestToken().check("shim.invoke");  // 与 `invokePrepared:667` 同一个检查点
        def.fn(cpu, call);
    }
    cpu.eax() = call.result;
    // ★ 与 `invokePrepared:698-704` 逐字同序：接管控制流的 shim 自己安排了 esp/eip ⇒ 不许再弹参。
    if (call.take_control) return cpu.eip;
    cpu.esp() += 4u + call.stdcall_bytes;
    cpu.eip = ret_ea;
    // ★ = 老路的 `cpu.running ? cpu.eip : kLiftHalt`，但**"Peek 不置停"已经不是真话**：
    //   Peek 的 shim 体内可能置停 —— UI 硬闸（`host_thread_gate.h` 的 LoudStop）与非主线程 /
    //   关窗后的 `noteHostStopIfRequested`（`host_window.cpp`，Peek 空队列泵之后）都会写
    //   `cpu.running = false`。⇒ 直呼 site 的 `lift_peek_direct` 里
    //   `return cpu.running ? ret_ea : ::kLiftHalt` 这条兜底**不能删**（删了 = 置停被当成正常返回）。
    return ret_ea;
}

}  // namespace lift

// ---------------------------------------------------------------------------------------
// ⑤ lift_dyn —— S7 的动态入口（间接 jmp / 间接 call）：查派发表 + **尾调用**进目标
// ---------------------------------------------------------------------------------------
// ★ 为什么需要它：D53 的目标形态里"目标运行期才知道"的站点（`jmp reg/mem` / `call reg|mem`）
//   不再回宿主主循环，而是**尾巴跳**进派发表查到的那个生成函数。`lift_dyn` 就是那一跳的宿主
//   侧落点：它做一次 `EA → LiftFn` 查表，然后 `return fn(cpu_ptr, cpu.mem->host(0), ea)` ——
//   **尾调用**（P1a：`LiftFn` 的 `%st` 参数已删，生成物入口自己从 `%cpu` 派生）。
//   ★ 最后一步必须是**尾调用**（`return fn(...)`）：不是"希望编译器优化"，而是行为要求。理由有两条：
//     ① 每个站点若多一个宿主帧，深递归（间接调用链）会先把宿主栈吃掉；
//        `tail call` 站点数就会与实际栈行为不符；
//     ② 间接 `call` 的 continuation 判据（`%r == resume`）要求目标的 `ret` 直接回到**调用者**。
//   ⚠ P1b **没有**上 `[[clang::musttail]]`（父级裁决）：`lift_dyn(cpu, ea)` 与
//     `LiftFn(cpu, mem, ea)` 的形参个数不同（2 vs 3）⇒ clang 的兼容性检查会拒。TCO 仍由
//     objdump 复核保证（`llvm-objdump -d` 里 `lift_dyn` 结尾必须是 `jmp`，不是 `call` + `ret`）；
//     "对齐签名 + musttail"是独立的可选性能项，本单不做。
// ★ 查表失败（EA 不在派发表 / 没装查找）：**响亮停**（`running=false` + `stop_why`）并返回
//   `kLiftHalt`，与 trampoline 的"EA 不在表里"同一档（⛔ 不静默当成"跑完了"）。
// ★ 语义边界：这里**一行 guest 语义都不写** —— 目标函数的语义在生成代码里，查表只是路由。
namespace lift {
LiftDynLookup liftDynLookup = nullptr;
// ★ 2026-12-14：`lift_dyn` 的 miss 目标（派发环的 `src` 归因用它；理由与"一次提示"口径见头文件）。
//   relaxed 够用：它只是"上一次 miss 的目标是谁"这一个 32 位事实，不与其他内存建立同步。
std::atomic<std::uint32_t> liftDynPendingEa{0};
// ★ 2026-12-14：proto 面"EA 不是可派发项"的一次性现场接缝（缺省未装 ⇒ 零成本；见头文件）。
DispatchDumpFn liftDispatchDump = nullptr;
void* liftDispatchDumpCtx = nullptr;
// ★ 2026-12-14：guest fault 报告末尾的派发现场接缝（信号上下文专用；口径见头文件）。
DispatchFaultDumpFn liftDispatchFaultDump = nullptr;
void* liftDispatchFaultDumpCtx = nullptr;
}  // namespace lift

// ★ 窗口 profile 的计数（缺省关 ⇒ `lift_dyn` 里只多一次 relaxed load）。
//   ⚠ 定义在**全局**作用域：声明在 `lift_abi.h` 的 `extern "C" lift_dyn` 旁边（同名一处）。
//   ★ 原子：`lift_dyn` 可能在主线程与音频 feeder 的 IR 执行器上**并发**执行，而
//     `liftDynCountOn` 由主线程的窗口 profile 在运行中开/关（见 lift_abi.h 的注记）。
std::atomic<bool> liftDynCountOn{false};
std::atomic<std::uint64_t> liftDynCalls{0};

extern "C" std::uint32_t lift_dyn(void* cpu_ptr, std::uint32_t ea) {
    assert(cpu_ptr != nullptr);  // 前置条件（`lift_abi.h` 文件头）；生成物 / 夹具恒传有效状态
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    // ★ 窗口 profile：只计数（闸门是 atomic<bool> ⇒ 缺省档一次 relaxed load）。位置在查表**之前**
    //   —— 查表失败（EA 不在表里 ⇒ 原样返回给 trampoline 裁决）那次也算一次动态入口。
    if (liftDynCountOn.load(std::memory_order_relaxed)) {
        liftDynCalls.fetch_add(1, std::memory_order_relaxed);
    }
    const lift::LiftDynLookup lookup = lift::liftDynLookup;
    // 安装点 = `AotHost::run` 开头（无条件）；启动期一次检查在 `AotWinmmRunner::prepare`。
    // ⛔ 不要在这里加回运行期判空（`lift_dyn` 的每次间接跳转都会付一次）。
    assert(lookup != nullptr);
    const lift::LiftFn fn = lookup(ea);
    if (fn == nullptr) {
        // ★ **原样返回目标 EA**（= "这个 EA 不是生成函数的入口，请由 trampoline 裁决"）。
        //   为什么这是对的行为：间接跳转的最大一类目标是 **shim 桩 EA**（Win32 调用经
        //   `poly` 的 `j_XXX: jmp ds:__imp_XXX` ⇒ IAT 槽里是桩 EA）—— 桩由 trampoline 的 shim 分支
        //   执行，语义（`[esp]` = 返回地址、shim 自己弹参、置 eip）全在 `lift_shim` 里。
        //   ⇒ 这里**不执行** shim，也不写停：把 EA 交回去，与 S7 之前的 `ret i32 <目标>` 同一形状。
        //   ⛔ 这不是"回到派发主循环"的块出口：生成代码的下一条仍是 `ret i32 %r`（guest `ret`
        //      同形状），只是这一个 EA 由宿主裁决。真正不认识的 EA 会在 trampoline 里响亮停
        //      （那里会打印 EA 并区分"栈哨兵 / 不在表里"）。
        //   ★ 2026-12-14：**只多一次 relaxed store**（不取时、不分配、不加分支）—— 派发环靠它把
        //     "这个 EA 由 `lift_dyn` 交回"与"某个 lifted 块自己的 `next`"分开（见 `liftDynPendingEa`）。
        lift::liftDynPendingEa.store(ea, std::memory_order_relaxed);
        return ea;
    }
    assert(cpu.mem != nullptr);  // 前置条件（`lift_abi.h` 文件头）：生产装配恒非空
#if defined(__clang__)
    // ★ 尾调用：形状上写成 `return fn(...)`（同返回类型 + 立即 return ⇒ 后端可做 sibling call）。
    //   ⚠ 为什么**不能**用 `[[clang::musttail]]`：`lift_dyn(cpu, ea)` 是 2 参、`LiftFn(cpu, mem, ea)`
    //   是 3 参 ⇒ clang 的 musttail 兼容性检查会拒。也**不能**改 `lift_dyn` 的签名去凑：它是
    //   `.ll` 里的 ABI（`call i32 @lift_dyn(ptr %cpu, i32 %ea)`）。
    //   ⇒ TCO 由**构建期/收工前的 objdump 复核**保证（`llvm-objdump -d` 里 `lift_dyn` 的
    //   结尾必须是 `jmp`，不是 `call` + `ret`）；读数与判据见 S7 的报告 / defect 台账。
    //   ★ P1b：第二参 `st` 已删（父级裁决 = 备选 B）。它与 `mem` 的"对齐签名"是独立的可选性能项。
    return fn(cpu_ptr, cpu.mem->host(0), ea);
#else
    return fn(cpu_ptr, cpu.mem->host(0), ea);
#endif
}

namespace lift {

// ★ 逐字段（8 个 GPR + eflags）：**不**用 memcpy / offsetof 当正确性依据 ——
//   正确性只取决于这一对函数本身，与 `X86` 的布局无关。
void liftRegsToCpu(const LiftRegs& st, X86& cpu) {
    cpu.r[0] = st.r[0];
    cpu.r[1] = st.r[1];
    cpu.r[2] = st.r[2];
    cpu.r[3] = st.r[3];
    cpu.r[4] = st.r[4];
    cpu.r[5] = st.r[5];
    cpu.r[6] = st.r[6];
    cpu.r[7] = st.r[7];
    cpu.eflags = st.eflags;
}

void liftCpuToRegs(const X86& cpu, LiftRegs& st) {
    st.r[0] = cpu.r[0];
    st.r[1] = cpu.r[1];
    st.r[2] = cpu.r[2];
    st.r[3] = cpu.r[3];
    st.r[4] = cpu.r[4];
    st.r[5] = cpu.r[5];
    st.r[6] = cpu.r[6];
    st.r[7] = cpu.r[7];
    st.eflags = cpu.eflags;
}

}  // namespace lift

// =====================================================================================
// P2a：单函数 D-ABI 原型的 canonical HostCtx（**原型，不是生产 ABI**）
//
// 设计 v10/v11 §3.7 / §3.8 / §4.3 的 host 边界：`%host` 不透明、canonical 在 `host+0`。
// 本轮只切 `lift_cc_42C74E` 一个 define：旧 ABI wrapper 在每次 dispatch 时
//   `cpu 0..267 → state`（268 B）→ `@lift_enter` → `state → cpu 0..267`（268 B）
// ⇒ 536 B 拷贝 / 1,072 B 流量 / dispatch（与 P1 的 `@lift_enter` 读数同一分母）。
//
// ⛔ 这不是 `HostCtx`：没有服务指针 / 计数器 / 返回哨兵；`thread_local` 只保证
//    feeder / winmm 的第二上下文不会互踩。正式 P2 的 `HostCtx` 见设计 §4.3。
// =====================================================================================
namespace lift {
namespace proto {

namespace {
// ★ 每个执行线程一份：主循环 / feeder / winmm 各有自己的 `cpu`（P2b-5 的「三份上下文」=
//   三条宿主线程各一份 `thread_local HostCtx`）。`state` 在 +0（`@guest_state(%host)`）。
thread_local HostCtx g_proto_host{};
thread_local bool g_proto_stats_init = false;

// ★ P2b-6：计数器**按 role 分栏**（v14 §4.3 M36 的 per-context 口径；review m12）。
//   `g_proto_ctr[HostCtxRole][Ctr]` 是聚合真源；`protoCount()` 用**本线程**的 role 索引
//   ⇒ 主 / feeder / winmm / SEH 各一栏。⛔ `state` 仍是线程私有的，本数组只是**计数**。
enum Ctr : std::size_t {
    kCtrDispatches = 0,   // `lift_proto_host` 进入次数（= host dispatch）
    kCtrFullCopies,       // 268 B memcpy 次数（`lift_proto_begin/end`；v1 = 0）
    kCtrD2dCalls,         // D→D 站点进入
    kCtrD2dOk,            // D→D 站点 status 0 返回
    kCtrBridgeCalls,      // 调用点第一次派发（`lift_proto_step` mode 0 命中；S5a 后无发射点）
    kCtrBridgeBytes,      // 上述的 2×40 B
    kCtrShimBytes,        // ③ 桩页 / `%ShimOut` 壳的 2×40 B
    kCtrRepBulk,          // rep 快路径调用
    kCtrRepBytes,         // rep 的 2×40 B
    kCtrFaultStateStore,  // ★ P2b-6：fault 冷块提交次数
    kCtrHostBytes,        // ★ P2b-6：host 边界单向同步字节（40 B/次）
    kCtrHostIn,           // ★ P2b-6：canonical → cpu 次数
    kCtrHostOut,          // ★ P2b-6：cpu → canonical 次数
    kCtrShimShell,        // ★ S1b：`%ShimOut` 薄壳真的执行了（判据 2）
    kCtrShimShellEspBad,  // ★ S1b/S2：`%ShimOut.esp` != sp + `ShimOutcome::cleanup`（判据 3）
    kCtrSyncCall,         // ★ S4a：宿主 → guest 同步调用发起次数（入口判据之前）
    kCtrSyncCallOk,       // ★ S4a：同步调用 status 0（callee 真的 `ret` 到哨兵）
    kCtrSyncCallStop,     // ★ S4a：同步调用非 0 上行（Stop / SEH / HANDOFF / BAIL）
    // ★ 2026-12-14（D 体静态跨分量转移 / S1）：HANDOFF 按来源分桶（编号与
    //   `lift_gen_emit.h` 的 `HandoffKind` **逐项一致**；⛔ 不可重排）。只在 LIFT_PROTO_DABI_STATS
    //   打开时写原子（与其它 `g_proto_ctr` 同一 opt-in 门）。
    kCtrHandoffHook,        // 0 = 宿主语义钩子
    kCtrHandoffDyn,         // 1 = 动态 / 间接调用目标
    kCtrHandoffResumeD2d,   // 2 = D→D resume 在分量外
    kCtrHandoffResumeShell, // 3 = %ShimOut 壳 resume 在分量外
    kCtrHandoffResumeDu,    // 4 = D→U 真调用 resume 在分量外
    kCtrHandoffCycleKeep,   // 5 = 静态环闸口保留（S2 起）
    kCtrHandoffOther,       // 6 = 其余
    kCtrCount
};
std::atomic<std::uint64_t> g_proto_ctr[kCtrCount];
std::atomic<std::uint64_t> g_proto_role_ctr[4][kCtrCount];
// ★ 三条线程的 role 位图（一次性；不受 stats 门限）。
std::atomic<std::uint32_t> g_proto_roles{0};

// ★ 计数器 opt-in 的统一入口。`stats == false` ⇒ 一次可预测分支 + 不写原子。
inline void protoCount(Ctr c) {
    if (!g_proto_host.stats) return;
    const auto r = static_cast<std::uint32_t>(g_proto_host.role) & 3u;
    g_proto_ctr[c].fetch_add(1, std::memory_order_relaxed);
    g_proto_role_ctr[r][c].fetch_add(1, std::memory_order_relaxed);
}
inline void protoCountBy(Ctr c, std::uint64_t n) {
    if (!g_proto_host.stats) return;
    const auto r = static_cast<std::uint32_t>(g_proto_host.role) & 3u;
    g_proto_ctr[c].fetch_add(n, std::memory_order_relaxed);
    g_proto_role_ctr[r][c].fetch_add(n, std::memory_order_relaxed);
}
inline std::uint64_t ctr(Ctr c) { return g_proto_ctr[c].load(std::memory_order_relaxed); }

// ★ P2b-6：canonical ↔ cpu 的单向 40 B 同步（**方向写死**）。`host_bytes` 只在这里记账
//   （⛔ 不并进 `shim_bytes`；分母不同）。40 B 而不是 268：canonical 只有 `GuestRegs` 是活镜像。
inline void protoSyncIn(HostCtx& h) {  // canonical → cpu
    assert(h.cpu != nullptr);
    std::memcpy(static_cast<void*>(h.cpu), &h.state, sizeof(GuestRegs));
    protoCountBy(kCtrHostBytes, sizeof(GuestRegs));
    protoCount(kCtrHostIn);
}
inline void protoSyncOut(HostCtx& h) {  // cpu → canonical
    assert(h.cpu != nullptr);
    std::memcpy(&h.state, static_cast<const void*>(h.cpu), sizeof(GuestRegs));
    protoCountBy(kCtrHostBytes, sizeof(GuestRegs));
    protoCount(kCtrHostOut);
}
}  // namespace

HostCtx& protoHost() { return g_proto_host; }

void setHostCtxRole(HostCtxRole role) {
    g_proto_host.role = role;
    // ★ 一次性（每个宿主入口一次）⇒ 不受 stats 门限：`roles` 只是"哪几条线程登记过"的读数。
    g_proto_roles.fetch_or(1u << static_cast<std::uint32_t>(role), std::memory_order_relaxed);
}

HostCtxRole hostCtxRole() { return g_proto_host.role; }

bool protoStatsEnabled() { return g_proto_host.stats; }

ProtoDabiStats protoDabiStats() {
    const std::uint64_t c = ctr(kCtrFullCopies);
    ProtoDabiStats s{};
    s.dispatches = ctr(kCtrDispatches);
    s.copies = c;
    s.bytes = kSyncBytes * c;
    s.d2d_calls = ctr(kCtrD2dCalls);
    s.d2d_ok = ctr(kCtrD2dOk);
    s.bridge_calls = ctr(kCtrBridgeCalls);
    s.bridge_bytes = ctr(kCtrBridgeBytes);
    s.shim_bytes = ctr(kCtrShimBytes);
    s.shim_shell = ctr(kCtrShimShell);
    s.shim_shell_esp_bad = ctr(kCtrShimShellEspBad);
    s.rep_bulk = ctr(kCtrRepBulk);
    s.rep_bytes = ctr(kCtrRepBytes);
    s.fault_state_store = ctr(kCtrFaultStateStore);
    s.host_bytes = ctr(kCtrHostBytes);
    s.host_syncs_in = ctr(kCtrHostIn);
    s.host_syncs_out = ctr(kCtrHostOut);
    s.sync_call = ctr(kCtrSyncCall);
    s.sync_call_ok = ctr(kCtrSyncCallOk);
    s.sync_call_stop = ctr(kCtrSyncCallStop);
    s.handoff_hook = ctr(kCtrHandoffHook);
    s.handoff_dyn = ctr(kCtrHandoffDyn);
    s.handoff_resume_d2d = ctr(kCtrHandoffResumeD2d);
    s.handoff_resume_shell = ctr(kCtrHandoffResumeShell);
    s.handoff_resume_du = ctr(kCtrHandoffResumeDu);
    s.handoff_cycle_keep = ctr(kCtrHandoffCycleKeep);
    s.handoff_other = ctr(kCtrHandoffOther);
    s.roles = g_proto_roles.load(std::memory_order_relaxed);
    for (int r = 0; r < 4; ++r) {
        s.by_role[r].dispatches = g_proto_role_ctr[r][kCtrDispatches].load(std::memory_order_relaxed);
        s.by_role[r].shim_bytes = g_proto_role_ctr[r][kCtrShimBytes].load(std::memory_order_relaxed);
        s.by_role[r].rep_bulk = g_proto_role_ctr[r][kCtrRepBulk].load(std::memory_order_relaxed);
        s.by_role[r].fault_state_store =
            g_proto_role_ctr[r][kCtrFaultStateStore].load(std::memory_order_relaxed);
    }
    return s;
}

// ★ P2b v1 的 host 边界入口：**只设 thread-local 的 `cpu` 指针，不做任何整块拷贝**。
//   旧 ABI wrapper 的 live-in / live-out 字段同步是生成的 IR（按字段、按方向）；
//   `lift_tick_host(host, n)` 仍然需要 `HostCtx.cpu`。
//   ★ P2b-5：每个线程第一次进来读一次 `LIFT_PROTO_DABI_STATS`（计数器 opt-in）；并把 canonical
//     地址登记进本线程的 `GuestFaultSite`（v14 §4.6 的「每个宿主入口登记一次」——不是每块物化）。
extern "C" void* lift_proto_host(void* cpu_ptr) {
    assert(cpu_ptr != nullptr);
    if (!g_proto_stats_init) {
        g_proto_stats_init = true;
        g_proto_host.stats = std::getenv("LIFT_PROTO_DABI_STATS") != nullptr;
        // ★ `role` 由宿主入口（feeder / winmm）在第一次派发**之前**设；这里只登记当前 role 的位。
        g_proto_roles.fetch_or(1u << static_cast<std::uint32_t>(g_proto_host.role),
                               std::memory_order_relaxed);
    }
    g_proto_host.cpu = static_cast<X86*>(cpu_ptr);
    protoCount(kCtrDispatches);
    lift::updateGuestFaultState(&g_proto_host.state);
    return &g_proto_host;
}

// ★ 下面是 P2a（v0b 形状）的整块同步 helper：v1 的生成物**不再调用**它们；保留是为了让
//   P2a scaffold 的回退路径 / 旧读数仍可解释。⛔ 不要在新生成物里重新接上（那会覆盖 cpu_ 现场）。
extern "C" void* lift_proto_begin(void* cpu_ptr) {
    assert(cpu_ptr != nullptr);
    X86& cpu = *static_cast<X86*>(cpu_ptr);
    g_proto_host.cpu = &cpu;
    // 0..267 = `%GuestState`（§3.1 第二层断言在下面）；272.. 的 host-only 区**不搬**。
    std::memcpy(&g_proto_host.state, cpu_ptr, kSyncBytes);
    protoCount(kCtrDispatches);
    protoCount(kCtrFullCopies);
    return &g_proto_host;
}

extern "C" void lift_proto_end(void* host) {
    assert(host != nullptr);
    ProtoHost& h = *static_cast<ProtoHost*>(host);
    assert(h.cpu != nullptr);
    // ★ 显式转 `void*`：`X86` 不是 trivially copyable（含 `std::string`），但 0..267 是
    //   POD 区（§3.1 的布局断言钉住）；⛔ 这不是对整份 `X86` 做 memcpy。
    std::memcpy(static_cast<void*>(h.cpu), &h.state, kSyncBytes);
    protoCount(kCtrFullCopies);
}

// ★ D 函数里的 tick：IR 只认 `%host`，⛔ 不把 `X86.insns=1664` 写回 `.ll`（§8.2 的 gate）。
extern "C" void lift_tick_host(void* host, std::uint32_t n) {
    ProtoHost& h = *static_cast<ProtoHost*>(host);
    assert(h.cpu != nullptr);
    h.cpu->insns += n;
}


// ★ P2b-2：闭包的停机面。只写宿主状态（running / stop_why），不搬 guest 状态。
extern "C" void lift_proto_stop(void* host, std::uint32_t ea, std::uint32_t kind) {
    ProtoHost& h = *static_cast<ProtoHost*>(host);
    assert(h.cpu != nullptr);
    ::lift_stop(h.cpu, ea, kind);
}

// ★ P2b-2：D→D 站点的观察计数（原型读数；⛔ 不是产品税）。
extern "C" void lift_proto_d2d(void* host) {
    (void)host;
    protoCount(kCtrD2dCalls);
}

// ★ P2b-3：D→D 站点里 callee **status 0 返回**（调用方的 `pd_d2d_ok` 块）。
//   ⛔ 不是"站点进入"：HANDOFF / BAIL / halt 只 +`d2d-calls`。
extern "C" void lift_proto_d2d_ok(void* host) {
    (void)host;
    protoCount(kCtrD2dOk);
}

// ★ 2026-12-14（S1）：D 体 HANDOFF 的**按来源动态计数**（`emitProtoHandoffImpl` 的唯一 funnel 发
//   `call void @lift_proto_handoff(ptr %host, i32 <kind>)`）。`kind` 编号 = `HandoffKind`。
//   ⛔ 默认档（LIFT_PROTO_DABI_STATS 未设）`protoCount` 一次可预测分支后直接返回 ⇒ 0 输出 / 0 原子写。
extern "C" void lift_proto_handoff(void* host, std::uint32_t kind) {
    (void)host;
    switch (kind) {
        case 0: protoCount(kCtrHandoffHook); break;
        case 1: protoCount(kCtrHandoffDyn); break;
        case 2: protoCount(kCtrHandoffResumeD2d); break;
        case 3: protoCount(kCtrHandoffResumeShell); break;
        case 4: protoCount(kCtrHandoffResumeDu); break;
        case 5: protoCount(kCtrHandoffCycleKeep); break;
        case 6: protoCount(kCtrHandoffOther); break;
        default: protoCount(kCtrHandoffOther); break;
    }
}

// ★ P2b-3：D↔old 桥 —— 闭包 body 里的**直接静态 guest call** 不再 HANDOFF 出 v1 帧，而是在同一个
//   D 帧里做**宿主本来就要做的那一次普通派发**（`lift_dyn` = 同一张派发表 + 尾调用）。
//   同步口径：canonical 的 40 B（r0..7 + eflags + eip）→ `cpu`，派发，`cpu` → canonical 40 B。
//   ⛔ 不是 268 B 整块（`full-copies` 保持 0）；`bridge_bytes` 只数 helper 自己搬的 80 B，
//   发射器侧的 40 B store + 36 B load 单列在报告里（分母不同）。
//
// ★ P2b-4：它是**一次派发原语**（`mode` 参数区分两个调用面），不自己循环 / 不自己判 resume ——
//   `mode` 只决定 miss 的返回哨兵（调用方都据此自己收口）：
//     · `mode == 0`（调用点第一次派发）：miss ⇒ **返回 target**（调用方把"没执行"原样交给自己的
//       分类出口）；计数 `bridge_calls/bridge_bytes`（与 P2b-3 同口径：一次 40 B 单向 ×2）。
//       ★ S5a 删掉五分类 IR adapter 后**没有发射点**（读数恒 0，列保留是为了与旧 run 对账）。
//     · `mode == 1`（泵内入口降级 / 同步调用续接）：miss ⇒ `kProtoNotDispatched`（⇒ 响亮停，
//       ⛔ 不把同一个 EA 喂回循环）。
//   两条都**不**改 guest 语义：`lift_dyn` 就是 trampoline 对同一个 EA 会做的那一跳。
namespace {
// ★ P2b-4：走一步（`mode` 见上）。40 B 同步口径与 P2b-3 的桥**逐字相同**。
std::uint32_t protoStepOnce(ProtoHost& h, std::uint32_t target, std::uint32_t mode) {
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    assert(cpu.mem != nullptr);
    // 40 B = GuestRegs（r[8] + eflags + eip）；与 `X86` 前 40 B 同布局（第二层静态断言在下面）。
    std::memcpy(static_cast<void*>(&cpu), &h.state, sizeof(GuestRegs));
    // ★ 派发表查找的**唯一安装点**是 `lift::liftDynLookup`（`AotHost::run` 无条件装）。
    //   这里先查一次是为了区分"没这条入口"（miss）与"执行过"（`lift_dyn` 的 miss 原样返回
    //   目标 EA 会让嵌套循环把同一个 EA 再喂回去 ⇒ 空转到上界才响亮停）。
    const lift::LiftDynLookup lookup = lift::liftDynLookup;
    assert(lookup != nullptr);  // 前置条件同 `lift_dyn`：生成代码只在装好之后跑
    const lift::LiftFn fn = lookup(target);
    std::uint32_t next = target;
    if (fn == nullptr) {
        if (mode == 1) {
            static const bool trace_miss = std::getenv("LIFT_PROTO_DABI_TRACE") != nullptr;
            if (trace_miss) std::fprintf(stderr, "[step-miss] target=%08X\n", target);
            std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
            return kProtoNotDispatched;
        }
        // mode 0：把目标原样交回调用方（miss 分支本身不置停）。
    } else {
        // ★ 诊断（`LIFT_PROTO_DABI_TRACE=1`；缺省一次 getenv，冷路径）：**进入 `fn` 之前**的
        //   canonical 40 B（GPR + eflags + eip）—— 这是"续接循环里的一步从哪份状态起跑"的唯一读数。
        //   ⛔ 不进判据。
        static const bool trace_in = std::getenv("LIFT_PROTO_DABI_TRACE") != nullptr;
        if (trace_in) {
            std::fprintf(stderr,
                         "[step-in] mode=%u target=%08X eip=%08X eax=%08X ecx=%08X edx=%08X ebx=%08X "
                         "esp=%08X ebp=%08X esi=%08X edi=%08X eflags=%08X insns=%llu\n",
                         mode, target, cpu.eip, cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3], cpu.r[4],
                         cpu.r[5], cpu.r[6], cpu.r[7], cpu.eflags,
                         static_cast<unsigned long long>(cpu.insns));
        }
        next = fn(&cpu, cpu.mem->host(0), target);
        if (mode == 0) {
            protoCount(kCtrBridgeCalls);
            protoCountBy(kCtrBridgeBytes, 2 * sizeof(GuestRegs));
        }
        // ★ 2026-12-14（D-ABI 真续接）：**canonical.eip 必须与 `next` 绑定**，与宿主派发循环
        //   每块顶的 `cpu_.eip = ea`（`aot_run.cpp`）同一口径。`fn` 只把"下一个 PC"放进返回值
        //   （U-ABI body 不写 eip），而 wrapper 的 status 0 出口（`pd_ok`）返回的**就是**
        //   canonical.eip ⇒ 不推进它，续接命中 `%ret_ea` 时宿主会拿到陈旧的 target。
        //   ⛔ 只对**真 EA** 成立：负值全是哨兵（`kLiftHalt` = -2 / `kProtoNotDispatched` = -3 /
        //   栈哨兵 0xFFFFFFFF = -1），写进 eip 会把"停机"变成"跳到 0xFFFFFFFE"。
        //   `fn == nullptr` 的 miss 分支不走到这里（mode 1 提前 return / mode 0 原样交回 target）。
        if (next != ::kLiftHalt && next != kProtoNotDispatched &&
            static_cast<std::int32_t>(next) >= 0) {
            cpu.eip = next;
        }
    }
    // ★ 诊断（`LIFT_PROTO_DABI_TRACE=1`；缺省一次 getenv，冷路径）：把"嵌套派发的每一步"打出来
    //   —— 这是"`_malloc` → `_callnewh` → `DecodePointer` → resume"链条的唯一逐站点读数。
    //   ⛔ 不进判据。
    static const bool trace = std::getenv("LIFT_PROTO_DABI_TRACE") != nullptr;
    if (trace) {
        std::fprintf(stderr,
                     "[step] mode=%u target=%08X next=%08X eip=%08X eax=%08X esp=%08X ebp=%08X insns=%llu\n",
                     mode, target, next, cpu.eip, cpu.r[0], cpu.esp(), cpu.r[5],
                     static_cast<unsigned long long>(cpu.insns));
    }
    std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
    return next;
}
}  // namespace

extern "C" std::uint32_t lift_proto_step(void* host, void* mem, std::uint32_t target, std::uint32_t mode) {
    (void)mem;  // `lift_dyn` 走 `cpu.mem->host(0)`（与派发器同一条来源）
    assert(host != nullptr);
    return protoStepOnce(*static_cast<ProtoHost*>(host), target, mode);
}

// =====================================================================================
// ★ D→U 直接调用（`emitProtoCallGuest` 发射；`A′`：静态 callee 由 IR 传函数指针）
//
//   `@lift_call_guest(host, mem, fn, target, ret_ea) -> %GuestOut`
//     · 入向 canonical → cpu **36 B**（`r[8]` + `eflags`）：⛔ **不拷 eip**。
//       D 体入口的 canonical.eip 是陈旧值（wrapper 只同步 9 槽）；OFF 的 in-frame U 调用也
//       不改 `cpu.eip` ⇒ 拷贝 40 B 会把停点/下一块起跑弄偏。
//     · `fn` = 生成期解析出的 `@lift_cc_<owner>`；**不查派发表**（⛔ 不碰 `liftDynLookup`）。
//     · 出向 cpu → canonical **40 B**（含 callee 最终 `eip`）。
//     · 返回值闭集合：`next == ret_ea` ⇒ `{0, ret_ea}`；其余一切（含 `kLiftHalt` /
//       `kSehDispatchEa` / 任意 EA）⇒ `{kProtoHandoff, next}` —— 由 D wrapper 的 `pd_handoff`
//       与 trampoline 按既有形状收口。⛔ 不返回 status 3（D wrapper 没有 status-3 臂，
//       3 会落进 `pd_halt` 把 SEH 吞成停机）；⛔ 不检查 `cpu.running`（OFF 的 U call 点也不查）。
// =====================================================================================
extern "C" GuestOut lift_call_guest(void* host, void* mem, lift::LiftFn fn, std::uint32_t target,
                                    std::uint32_t ret_ea) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    assert(fn != nullptr);
    X86& cpu = *h.cpu;
    static_assert(offsetof(GuestRegs, eip) == 36, "入向拷贝必须恰好是 r[8] + eflags = 36 B");
    // 入：只拷 36 B（canonical → cpu），保留 cpu.eip。
    std::memcpy(static_cast<void*>(&cpu), &h.state, offsetof(GuestRegs, eip));
    const std::uint32_t next = fn(&cpu, static_cast<std::uint8_t*>(mem), target);
    // 出：拷 40 B（cpu → canonical，含 callee 最终 eip），与 OFF 的 `ret i32 next` 后现场一致。
    std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
    GuestOut o{};
    // ★ C1b-2+3（M2/M4）：状态契约（D 调用点据此做 BAIL 匹配 / HANDOFF 上抛）：
    //   next == ret_ea ⇒ status 0（正常返回）；
    //   next == kSehDispatchEa（正数哨兵）⇒ HANDOFF + detail next（显式分支，⛔ 不能落进 BAIL）；
    //   next 为负 ⇒ HANDOFF + detail next（halt / SEH 语义保持）；
    //   其它非负且 != ret_ea ⇒ BAIL|next（target 在 status 低位）。
    if (next == ret_ea) {
        o.status = 0u;
    } else if (next == kSehDispatchEa) {
        o.status = kProtoHandoff;
    } else if (static_cast<std::int32_t>(next) < 0) {
        o.status = kProtoHandoff;
    } else {
        o.status = 0x80000000u | next;
    }
    o.next = next;
    for (int s = 0; s < 8; ++s) o.r[s] = cpu.r[s];
    o.r[8] = cpu.eflags;
    return o;
}

// ★ P2b-4 ③：桩页判据（★ S4b 复审 R6 更正：唯一的活调用是 S4a 同步调用的 `cs_cont_body2`
//   —— 死回调泵已在 ⑥a 删除，⛔ 不再是"回调泵的 ③ 分支"）—— 与 `AotHost::run` 的
//   `stub_off < stub_span` **同一份来源**（`ShimRegistry::stubPage()/stubSlots()`，⛔ 不取 layout_、
//   ⛔ 不写字面量）。
extern "C" std::uint32_t lift_proto_in_stub_page(void* host, std::uint32_t ea) {
    assert(host != nullptr);
    ProtoHost& h = *static_cast<ProtoHost*>(host);
    assert(h.cpu != nullptr);
    assert(h.cpu->shims != nullptr);  // 前置条件：`AotHost::prepare` 无条件装
    const std::uint32_t page = h.cpu->shims->stubPage();
    const std::uint32_t span = h.cpu->shims->stubSlots() * 4u;
    return (ea - page) < span ? 1u : 0u;  // 无符号减法：ea < page ⇒ 巨大值 ⇒ 页外
}

// ★ P2b-4 ③：在 `cpu_` 上跑**整条** shim（与 trampoline 的 `lift_shim` 同一份实现，⛔ 不复制语义）。
//   同步 = **40 B**（`GuestRegs`：r0..7 + eflags + eip）：本原型的 canonical（`ProtoHost.state`）只有
//   这 40 B 是活的镜像，40..267（x87 / XMM / mxcsr / seg / fs_base / gs_base）**没有**镜像值。
//   ⇒ ⛔ 不许在这里做 268 B：那会把 canonical 的 40..267（全零）盖进 `cpu`，**清掉 guest 的 x87 /
//   XMM / fs·gs 基址**（2026-12-13 实测：boot 立即 0xC0000005 写未提交页 —— gs 基址被清）。
//   v14 §3.7 的 `@shim_stub` = 2×268 B 成立的前提是**canonical 是 268 B 全镜像**（`HostCtx`，
//   P2b-1 / P2b-6）⇒ 那两件事同批落地，本轮用 40 B（与 P2b-3 的桥**同一口径**），`shim_bytes` 按 2×40 记。
//   返回 `lift_shim` 的 next（= `cpu.eip`，或 `kLiftHalt`）。
extern "C" std::uint32_t lift_proto_shim_stub(void* host, void* mem, std::uint32_t stub_ea) {
    assert(host != nullptr);
    ProtoHost& h = *static_cast<ProtoHost*>(host);
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    assert(cpu.mem != nullptr);
    (void)mem;
    std::memcpy(static_cast<void*>(&cpu), &h.state, sizeof(GuestRegs));
    const std::uint32_t next = ::lift_shim(stub_ea, &cpu);
    std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
    // ★ 诊断（`LIFT_PROTO_DABI_TRACE=1`）：③ 每次的 stub / 返回槽 / next（⛔ 不进判据）。
    static const bool trace_stub = std::getenv("LIFT_PROTO_DABI_TRACE") != nullptr;
    if (trace_stub) {
        std::fprintf(stderr,
                     "[stub] stub=%08X next=%08X eax=%08X esp=%08X ebp=%08X insns=%llu\n",
                     stub_ea, next, cpu.r[0], cpu.esp(), cpu.r[5],
                     static_cast<unsigned long long>(cpu.insns));
    }
    protoCountBy(kCtrShimBytes, 2u * sizeof(GuestRegs));
    return next;
}

// =====================================================================================
// ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：`%ShimOut` 薄壳的**唯一** runtime 面
//
//   IR 侧形状（`lift_gen_emit.cpp` 的 `emitProtoShimShells` / `emitProtoCallShell`）：
//     %ShimOut = type { i32 status, i32 next, i32×9(槽), i64 st0, <2 x i64> xmm0 }
//       字段 = 0 status / 1 next / 2+s = canonical 的槽 s（EAX..EFLAGS，s = 0..8）/ 11 st0 / 12 xmm0
//     @shim_p0_<slot>(ptr %host, ptr %mem, i32 %sp) -> %ShimOut
//   `%sp` = 调用点**压完返回地址之后**的 guest esp（`[%sp]` = 返回地址）。
//
//   顺序（⛔ 不要重排；每一步对应旧路径的一个既有事实）：
//     ① canonical → cpu 40 B（与 ③ 的 `lift_proto_shim_stub` **同一口径**，⛔ 不是 268 B）；
//     ② `cpu.esp = %sp`、`cpu.eip = 该导入的桩 EA`（与 `liftShimCommon` 的入口口径逐字相同）；
//     ③ 槽一致性闸（与 `importGate` 同一条判据 `rd32(slot_ea) == def->stub_ea`）：
//        不成立 ⇒ **响亮停 + Stop**（⛔ 不静默改道 —— 那是另一条控制流，S1 不发明）；
//     ④ `invokeByIdOutcome`（S1a 的四档；⛔ 薄壳里不比较 `cpu.eip`）；
//     ⑤ cpu → canonical 40 B（esc 出口 / 下一次边界要看到 shim 写完的现场）；
//     ⑥ 填 `%ShimOut`：status 按 §3.3 的闭集合，**canonical 的 9 槽 + st0/xmm0** 从 `X86` 取。
//
//   ★ S3a（REQ-01M9R2K74MHJKSTDXH7976KS4G）：9 槽（EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS）**全部**
//     带回，调用点也**全部**落回 SSA ⇒ "某个 shim 会不会写 ECX/EBX/ESI/EDI/EBP/EFLAGS" 不再是一条
//     经验契约：漏带的槽在 IR 里根本没有来源，是**构建期**错误而不是静默回滚（S0 复审点名的缺口）。
//     ⛔ 不许改回"只带 eax/edx/esp"。
//
//   ⚠ `st0` 的口径 = ST(0) 的 64 位 IEEE 位型（本仓 x87 的寄存器模型就是 `double`，见
//     `core/x86.h` 的 `X87State`）；`xmm0` = `cpu.xmm[0]` 的 16 字节。★ D 体在生成期就拒绝
//     x87 / SSE，且本镜像**没有任何 shim 写 ST0 / XMM0 当返回值**（S3 报告 §4 的筛选读数）
//     ⇒ 调用点**不消费**这两个字段（值在 `cpu` 里已是真值）；返回值通道的浮点/sret 面见 S3 报告。
//
//   ⚠ **esp 断言**（需求单判据 3）：Normal 档下 `out->r[4]` 必须 == `sp + 本次实际弹掉的字节`
//     = `sp + oc.cleanup`（唯一来源 = `prepareLocked` 的 `ShimCallDef::cleanup`；Varargs 的槽是 4）。
//     · 判定本身**不是零成本**：每 Normal 调用一次 `want` 计算 + 一次比较（`shimShellAssertOn()`
//       的一次性 `getenv` 只在那一支里）；
//     · 违反 ⇒ 计数 `g_proto_ctr[kCtrShimShellEspBad]` **无条件** +1（⛔ 不受 stats 门限）；
//     · 读数面 = **默认零输出**：0 次时一行都不打；非 0 ⇒ run 结束时 `run_app` 无条件打一行
//       （⛔ 不受 `LIFT_PROTO_DABI_STATS` / `--log-level` 门限）；stats 档的汇总行也带这两栏；
//     · `LIFT_PROTO_DABI_SHELL_ASSERT=1` ⇒ 当场打印细节 + `std::abort()`（只用于取证，默认关）。
// =====================================================================================
namespace {

// 与 IR 的 `%ShimOut` **逐字段同形**（80 B；`r[9]` = canonical 的 9 槽，`i64`/`<2 x i64>` 的对齐
// ⇒ st0 在 +48、xmm0 在 +64）。★ 唯一权威是 `emitProtoShimShells` 里那行 `%ShimOut = type { … }`；
// 两边的**任何**漂移（字段数 / 偏移 / **status↔next 次序**）都由这里的 `static_assert`（或生成端
// `kShimOut*` 的 `static_assert`、IR 的 `extractvalue` 越界）在构建期拦下（⛔ 不静默）。
//   ★ 为什么要单独断言 `status`/`next` 的 `offsetof`：`offsetof(r) == 8` 与 `sizeof == 80` 对这两个
//     4 B 字段**换序是对称的**（换序后那几条全过）⇒ 只钉 r/st0/xmm0 挡不住"字段 0/1 谁是谁"。
//     S3 复审实测：换序后旧断言全绿、构建绿，而 IR 仍把字段 0 当 status ⇒ 每站点把 ret_ea 当 status。
//   `alignas(16)` 照抄 IR 的 `<2 x i64>`（128-bit vector 的自然对齐）：C 侧默认只给 8 ⇒ 不加就会
//   让 xmm0 落到 +56（与 IR 的 +64 差 8 B），`static_assert` 会红。
struct alignas(16) ShimOutRaw {
    std::uint32_t status;
    std::uint32_t next;
    std::uint32_t r[9];  // EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS（槽号 = canonical `%st` 的 0..8）
    std::uint64_t st0;
    alignas(16) std::uint64_t xmm0[2];
};
static_assert(sizeof(ShimOutRaw) == 80, "%ShimOut 必须 80 B（与 IR 的 { i32×11, i64, <2 x i64> } 同形）");
static_assert(offsetof(ShimOutRaw, status) == 0, "%ShimOut.status 必须 +0（IR 字段 0）");
static_assert(offsetof(ShimOutRaw, next) == 4, "%ShimOut.next 必须 +4（IR 字段 1）");
static_assert(offsetof(ShimOutRaw, r) == 8, "%ShimOut.r 必须 +8（status/next 各 4 B）");
static_assert(offsetof(ShimOutRaw, st0) == 48, "%ShimOut.st0 必须 +48（i64 对齐）");
static_assert(offsetof(ShimOutRaw, xmm0) == 64, "%ShimOut.xmm0 必须 +64（<2 x i64> 的 16 B 对齐）");

// 一次性硬断言（缺省**关**：默认档一个字节都不打）。⚠ 它**不是零成本**：每次 Normal 调用都有
// 一次 `out->r[4] != want` 的比较；这里只是"不打印 / 不 abort"，见上面 esp 断言那一段。
bool shimShellAssertOn() {
    static const bool on = std::getenv("LIFT_PROTO_DABI_SHELL_ASSERT") != nullptr;
    return on;
}

// `status` 编码 = 设计单 §3.3 的闭集合（⛔ 不在这里自造编码）。
std::uint32_t shimShellStatus(ShimOutcomeKind k) {
    switch (k) {
        case ShimOutcomeKind::Normal: return 0u;
        case ShimOutcomeKind::Redirect: return 0x40000000u;
        case ShimOutcomeKind::Stop: return 1u;
        case ShimOutcomeKind::Seh: return 3u;
    }
    return 1u;
}

// 把 `cpu` 的可见现场写进 `%ShimOut`（status/next 由调用方给）。
// ★ S3a：**canonical 的 9 槽全部带回**（EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS）。调用点据此把 9 槽
//   一个不漏地落回 SSA ⇒ 这里少填一个槽在 IR 侧就是"那个槽没有来源"（构建期红），⛔ 不是静默回滚。
void shellFillPayload(const X86& cpu, ShimOutcomeKind kind, std::uint32_t next, ShimOutRaw* out) {
    out->status = shimShellStatus(kind);
    out->next = next;
    for (int s = 0; s < 8; ++s) out->r[s] = cpu.r[s];
    out->r[8] = cpu.eflags;
    // ST(0) = `regs[top]`（x87 寄存器栈模型见 `core/x86.h`）；`i64` 装的是 64 位 IEEE 位型。
    const double st0 = cpu.fpu.regs[cpu.fpu.top & 7u];
    std::memcpy(&out->st0, &st0, sizeof(std::uint64_t));
    std::memcpy(out->xmm0, cpu.xmm[0], 16);
}

}  // namespace

extern "C" void lift_proto_shim_shell(void* host, std::uint32_t import_index,
                                      std::uint32_t slot_ea, std::uint32_t sp, void* out_ptr) {
    assert(host != nullptr);
    assert(out_ptr != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    assert(cpu.mem != nullptr);
    assert(cpu.shims != nullptr);
    ShimOutRaw* out = static_cast<ShimOutRaw*>(out_ptr);
    // ① canonical → cpu 40 B（与 ③ `lift_proto_shim_stub` **同一口径 / 同一笔记账**；
    //    ⛔ 268 B 会把 40..267 的全零盖进 cpu ⇒ 清掉 x87 / fs·gs 基址）。
    //    ★ 为什么不用 `protoSyncIn`：那会把这次同步记进 `host_bytes`（host 边界桶）。壳替的是 ③，
    //      所以按 ③ 的口径记 `shim_bytes`（2×40/次），⛔ 不双计、⛔ 不改 host 桶的语义。
    std::memcpy(static_cast<void*>(&cpu), &h.state, sizeof(GuestRegs));
    const auto shellSyncOut = [&h, &cpu]() {
        std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
        protoCountBy(kCtrShimBytes, 2u * sizeof(GuestRegs));
    };
    // ② 入口口径（逐字照 `liftShimCommon`：dispatcher 命中 shim 块时 cpu.eip 就是这个桩 EA）。
    cpu.esp() = sp;
    const ShimDef* def = cpu.shims->byImportIndex(import_index);
    if (def == nullptr || def->fn == nullptr) {
        // 与 `liftShimCommon` / 未实现导入**同一个**响亮停（⛔ 不新增静默路径）。
        // ★ B6：`fn == nullptr` 的 SCOPE trap 槽也入壳后，诊断必须保留 import 身份 ——
        //   module/name 取 def 的真实登记名（`def == nullptr` 保留原 `(lift)` 诊断）。
        //   `stop_why` 仍是 `trapUnimplemented` 的固定字面量 `"unimplemented import"`，分类仍是
        //   `stop_kind = Trap`（⛔ 不改语义；`tests/user32_window.cpp` 的既有断言依赖该字面量）。
        const std::uint32_t ret_ea = cpu.mem->rd32(sp);
        const char* trap_module = def != nullptr ? def->module.c_str() : "(lift)";
        const char* trap_name = def != nullptr ? def->name.c_str() : "lift_proto_shim_shell";
        lift::trapUnimplemented(cpu, trap_module, trap_name,
                                def == nullptr ? "byImportIndex 找不到这个导入"
                                               : "登记的 fn 为空（未实现导入）",
                                ret_ea, slot_ea);
        shellSyncOut();
        shellFillPayload(cpu, ShimOutcomeKind::Stop, 0u, out);
        protoCount(kCtrShimShell);
        return;
    }
    cpu.eip = def->stub_ea;
    // ③ 槽一致性闸：`call [IAT 槽]` 是真间接调用 —— 槽里不是这个导入的桩 ⇒ 与今天一样**不能**
    //    当成"调这个 shim"（静态证明 AGE.EXE 0 处写 IAT 槽，所以这条不会被走到；走到就是响亮停）。
    const std::uint32_t slotv = cpu.mem->rd32(slot_ea);
    if (slotv != def->stub_ea) {
        const std::uint32_t ret_ea = cpu.mem->rd32(sp);
        lift::trapUnimplemented(cpu, "(lift)", "lift_proto_shim_shell",
                                "IAT 槽值 != 该导入的桩 EA（槽被改写 / 表没 bind）", ret_ea, slot_ea);
        shellSyncOut();
        shellFillPayload(cpu, ShimOutcomeKind::Stop, 0u, out);
        protoCount(kCtrShimShell);
        return;
    }
    // ④ 四档（S1a 的**唯一**收口点；⛔ 壳里不比较 eip / 不重判调用约定）。
    const ShimOutcome oc = cpu.shims->invokeByIdOutcome(cpu, def->id);
    // ⑤ cpu → canonical 40 B（esc 出口逐槽 load、下一次边界都靠它）。
    shellSyncOut();
    // ⑥ payload + 判据 3 的 esp 断言。
    shellFillPayload(cpu, oc.kind, oc.next, out);
    if (oc.kind == ShimOutcomeKind::Normal) {
        // ★ S2（REQ-01M9R2K6CWMNJJGFZN3T8K86SE）：esp 断言只读 `oc.cleanup` —— 它是
        //   `invokePrepared` **实际**弹掉的栈字节，唯一来源 = `prepareLocked` 的 `ShimCallDef::cleanup`
        //   （= `4 + (Stdcall ? argc*4 : 0)`）。本槽 Varargs ⇒ cleanup = 4 ⇒ `want = sp + 4`。
        //   ⛔ 这里**不**按 `Conv/argc` 现推第二份式子（那是 S1 的旧形状）。
        const std::uint32_t want = sp + oc.cleanup;
        if (out->r[4] != want) {
            // ★ 复审 P2：这一笔**无条件**记账（⛔ 不过 `protoCount` 的 `g_proto_host.stats` 门）——
            //   判据 3 的不变量违反必须在**默认档**也留得下痕迹（正常路径 0 次写入 ⇒ 零结构成本）。
            //   读数面：run 结束时 `run_app` 无条件打一行（0 次一行都不打）；stats 档的汇总行也带它。
            g_proto_ctr[kCtrShimShellEspBad].fetch_add(1, std::memory_order_relaxed);
            if (shimShellAssertOn()) {
                std::fprintf(stderr,
                             "[shim-shell] ⛔ esp 断言失败：slot=%08X %s!%s sp=%08X cleanup=%u "
                             "want=%08X got=%08X\n",
                             slot_ea, def->module.c_str(), def->name.c_str(), sp, oc.cleanup, want,
                             out->r[4]);
                std::fflush(stderr);
                std::abort();
            }
        }
    }
    protoCount(kCtrShimShell);
}

// =====================================================================================
// ★ AOT v13 / S4a（`REQ-01M9R2K7WSF01NZ7FY34ZSXH1B`）：宿主 → guest 的**同步调用**
//   （设计 §13.3.4；§13.7 的 S4 第一步）。IR 侧 = `@lift_call_guest_sync`（生成期，
//   `emitProtoCallGuestSync`）；本文件只提供"必须落 C++"的三件事：
//     ① 帧登记（`GuestCallStack::pushSyncFrame` / `popSyncFrame`）—— 边界槽里写**桩页哨兵**，
//        `pumpSeh` 的"展开不跨宿主帧"判据改用它（⛔ 不再扫 `kContinuationEa`）；
//     ② 桩页发号的哨兵（`addRuntime("lift","__guest_sync_return",…)`；被派发 = 响亮停）；
//     ③ 入口判据失败的响亮停（`@lift_proto_sync_not_dabi`）。
//     ④ HANDOFF 续接失败的响亮停（`@lift_proto_sync_lost`；S4b 按成因分档，⛔ 不与入口共用文案）。
//   ★ S4b / ⑤-1 → sync-SEH（`REQ-01M9V0ENYTWBNYF4HTQW875CNJ`）：status 3 逃出时**不 pop 帧登记**，
//     按本次调用 depth 调 `GuestCallStack::retainSyncFramesForSeh()` 保留整条同步链；保留帧活到
//     哨兵被派发（`shimGuestSyncReturn` 分类停）或 run reset。⚠ SEH 状态机 `busy()` 转 false
//     **不** pop（`ContinueExecution` 后 guest 回调可能继续执行 / 再抛 SEH）。
//     ⚠ status 3 时 `%GuestOut` 的 9 槽 = canonical（**含 ESP**），shim 只改 eip ⇒ ⛔ 这里不弹参
//     （那条 C++ 帧已经没了）。
//   ⛔ 不在这里写第二套调用语义：压参 / 真调 thunk / 收 9 槽都在生成的 IR 里
//     （只有 IR 能按 EA 取 `@g_<callee>` thunk —— C++ 拿不到 `@lookup_entry` 的表）。
// =====================================================================================
namespace {

// 哨兵被**派发** = 同步调用没有正常 `ret`（guest 栈被动过 / 回调改道）⇒ 响亮停。
//   ⛔ 正常路径上没人派发它（哨兵只该被 callee 的 `ret` 从 `[esp]` 弹出、不执行）。
//   ★ sync-SEH：先按**最内层保留帧**（哨兵槽 + 入口 ESP + episode resolved）分类，再给**准确**
//     的命名停因：
//       · PostSehResolved：SEH 已处理 / 状态机收口后回到哨兵 ⇒ 显式差异停（旧 resume 续延的
//         宿主 C++ 帧已在 status 3 退出，⛔ 不伪造 Normal 续延 / ⛔ 不补执行 producer 副作用）；
//       · PostSehPending：SEH 尚未收口时哨兵被派发 ⇒ 命名停；
//       · EspMismatch：槽值匹配但 ESP 没回到登记入口 ⇒ 命名停；
//       · None：没有匹配的保留帧 ⇒ **保留原来的 generic 文案**（⛔ 不把所有哨兵派发都误标成 SEH）。
//     运行已停 ⇒ 匹配到保留帧时把整条保留链原子注销（失败仍打 stderr，⛔ 不静默）。
//     **不改** shim 的调用约定 / 不重建 Normal 返回：置 running=false / Trap 后由 invokePrepared
//     按既有 Stop 口径收口（与旧 handler 一致）。
void shimGuestSyncReturn(X86& cpu, ShimCall& call) {
    const std::uint32_t sentinel = call.def != nullptr ? call.def->stub_ea : 0u;
    const char* api = nullptr;
    std::uint32_t entry_esp = 0;
    std::size_t depth = 0;
    SyncSentinelClass cls = SyncSentinelClass::None;
    if (cpu.calls != nullptr && sentinel != 0u) {
        cls = cpu.calls->classifySyncSentinel(sentinel, cpu.esp(), &api, &entry_esp, &depth);
    }
    // ★ 稳定存储：thread_local 缓冲（⛔ 不指向局部 std::string / 栈上临时）。
    static thread_local char why[384];
    switch (cls) {
        case SyncSentinelClass::PostSehResolved:
            std::snprintf(why, sizeof(why),
                          "proto-dabi: 同步调用 %s 的哨兵在 SEH 已处理 / 状态机收口后被派发："
                          "status 3 返回时宿主 C++ 续延帧已退出，旧 resume 续延无法恢复（显式差异）"
                          "⇒ 响亮停",
                          api != nullptr ? api : "?");
            break;
        case SyncSentinelClass::PostSehPending:
            std::snprintf(why, sizeof(why),
                          "proto-dabi: 同步调用 %s 的哨兵在 SEH 尚未收口时被派发"
                          "（保留帧仍在，depth=%zu）⇒ 响亮停",
                          api != nullptr ? api : "?", depth);
            break;
        case SyncSentinelClass::EspMismatch:
            std::snprintf(why, sizeof(why),
                          "proto-dabi: 同步调用 %s 的 SEH 回哨兵 ESP 不等于入口 ESP"
                          "（期望 %08X 实际 %08X，depth=%zu）⇒ 响亮停",
                          api != nullptr ? api : "?", entry_esp, cpu.esp(), depth);
            break;
        case SyncSentinelClass::None:
        default:
            // ★ 只有这里（无匹配保留帧）才说 "callee 没有 ret / guest 栈被动过"。
            std::snprintf(why, sizeof(why), "%s",
                          "proto-dabi: 同步调用的哨兵返回地址被派发（callee 没有 `ret` 回哨兵 / "
                          "guest 栈被动过）");
            break;
    }
    cpu.running = false;
    cpu.stop_kind = HostStopKind::Trap;
    cpu.stop_why = why;
    call.result = 0;
    if (cls != SyncSentinelClass::None && cpu.calls != nullptr) {
        std::string pop_err;
        if (!cpu.calls->popRetainedSehFrame(&pop_err)) {
            // 分类已证明链顶匹配 retained 帧；仍不静默吞失败（stderr 可见）。
            std::fprintf(stderr, "[sync-call] ⛔ 保留链注销失败：%s\n", pop_err.c_str());
        }
    }
    std::fprintf(stderr, "[sync-call] ⛔ %s（eip=%08X esp=%08X）\n", why, cpu.eip, cpu.esp());
}

// ★ 2026-12-14（`AMAYUI_DISPATCH_RING`）：**"EA 不是可派发项"这一类响亮停**的一次性现场。
//   与 trampoline 的 decode-error 同一份（接缝 = `lift::liftDispatchDump`；安装点 = `AotHost::run`）。
//   ⛔ 只读：不改停因 / 不改文案 / 不改 `cpu` 的任何字段 / ⛔ 不继续执行那个 EA。
//   没装钩子（测试夹具 / 没有 AotHost 的消费方）⇒ 一次判空 + 直接返回（零成本）。
void noteNotDispatchableStop(X86& cpu, std::uint32_t ea, const char* why) {
    const ::lift::DispatchDumpFn dump = ::lift::liftDispatchDump;
    if (dump == nullptr) return;
    dump(::lift::liftDispatchDumpCtx, &cpu, ea, why);
}

}  // namespace

// ★ 复审 P0 修正（2026-12-14）：接缝 = **链接期符号**。
//   ON 生成物（`emitProtoCallGuestSync`）**定义** `lift_call_guest_sync`（强符号）与
//   `lift_call_guest_sync_present`（返回 1）；OFF / 没有生成物的消费方由弱符号 stub
//   （`aot/lift_sync_stub.cpp`）占位。`callGuestSync` **直接调用**该符号（⛔ 没有 ctor /
//   函数指针 / 全局 hook —— 那条在接缝被丢时是静默退回旧路，实验 C 的证据）。
//   缺接缝 ⇒ 探针返回 0 ⇒ `runApp` 在 ON 构建里**启动即响亮停**（`LIFT_AOT_HAS_PROTO_DABI` 门内）。

std::uint32_t guestSyncSentinel(X86& cpu, const char** why) {
    if (why != nullptr) *why = nullptr;
    assert(cpu.shims != nullptr);
    ShimDef* d = cpu.shims->findMutable("lift", "__guest_sync_return");
    if (d == nullptr || d->stub_ea == 0) {
        // `addRuntime` 是幂等的（复用同一条登记、不改 id）；桩页没配置时它拒绝发号 ⇒ 返回 0。
        d = cpu.shims->addRuntime("lift", "__guest_sync_return", Conv::Stdcall, 0,
                                  &shimGuestSyncReturn);
    }
    if (d == nullptr || d->stub_ea == 0) {
        if (why != nullptr)
            *why = "桩页没有给 `lift!__guest_sync_return` 发号（bind 没跑过 / 没有可用桩页）";
        return 0;
    }
    return d->stub_ea;
}

extern "C" void lift_proto_sync_not_dabi(void* host, std::uint32_t callee) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    // 点名 EA（§13.3.4 的"响亮停并点名"）；置停由生成物返回 status 1 收口。
    //   ★ S4b / ④（复审 R6）：本消息**只**讲入口判据。HANDOFF 续接失败是另一件事
    //   （`lift_proto_sync_lost`）——⛔ 不要再把两件事压进一句（旧文案就是那样说谎的）。
    static thread_local char buf[224];
    std::snprintf(buf, sizeof(buf),
                  "proto-dabi: @lift_call_guest_sync 的 EA %08X 不是可派发的入口"
                  "（入口判据 `@lookup_entry.kind != 0`）⇒ 响亮停",
                  callee);
    cpu.stop_why = buf;
    cpu.stop_kind = HostStopKind::Trap;
    cpu.running = false;
    // ★ 2026-12-14（`AMAYUI_DISPATCH_RING`）：这一类 = "EA 不是可派发项" ⇒ 与 trampoline 的
    //   decode-error 打**同一份**一次性现场（`AGENTS.md §12.8-3`：一次性输出不许收）。
    //   ⛔ 不改上面三行 / 不改 buf 文案；⛔ 不继续执行 `callee`。
    noteNotDispatchableStop(cpu, callee, "proto-entry-not-dispatchable");
    std::fprintf(stderr, "[sync-call] ⛔ %s（⛔ 不退回 resume 风格）\n", buf);
}

// ★ S4b / ④：HANDOFF 续接失败的**分档**响亮停（生成物 `cs_lost` 的三条边）。
//   `cause`：0 = 64 步预算耗尽（`cs_cont_hdr` 的 `%over`）；1 = 派发表 miss
//   （`@lift_proto_step` 返回 `kProtoNotDispatched`）；2 = 其它负数（非停机的负返回）。
//   三条文案**逐条不同**、每条都点名 `%08X` EA；置停方式与 `lift_proto_sync_not_dabi` 同。
extern "C" void lift_proto_sync_lost(void* host, std::uint32_t ea, std::uint32_t cause) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    static thread_local char buf[256];
    switch (cause) {
        case 0u:
            std::snprintf(buf, sizeof(buf),
                          "proto-dabi: @lift_call_guest_sync 的 HANDOFF 续接在 64 步预算内没有回到哨兵"
                          "（最后一步 EA %08X）⇒ 响亮停",
                          ea);
            break;
        case 1u:
            std::snprintf(buf, sizeof(buf),
                          "proto-dabi: @lift_call_guest_sync 的 HANDOFF 续接 miss：EA %08X 不在派发表里"
                          "（`@lift_proto_step` 返回 -3）⇒ 响亮停",
                          ea);
            break;
        case 2u:
            std::snprintf(buf, sizeof(buf),
                          "proto-dabi: @lift_call_guest_sync 的 HANDOFF 续接返回了非停机负数"
                          "（EA %08X）⇒ 响亮停",
                          ea);
            break;
        default:
            std::snprintf(buf, sizeof(buf),
                          "proto-dabi: @lift_call_guest_sync 的 HANDOFF 续接返回了非停机负数"
                          "（EA %08X，未知成因 cause=%u）⇒ 响亮停",
                          ea, cause);
            break;
    }
    cpu.stop_why = buf;
    cpu.stop_kind = HostStopKind::Trap;
    cpu.running = false;
    // ★ 2026-12-14（`AMAYUI_DISPATCH_RING`）：**只给 cause == 1**（= `@lift_proto_step` 的派发表
    //   miss，`kProtoNotDispatched`）打现场 —— 这一类才是"EA 不是可派发项"。
    //   cause 0（64 步预算耗尽）/ 2（其它负数）是**别的**面，⛔ 不在这里混进来。
    //   ⛔ 不改上面三行 / 不改 buf 文案；⛔ 不继续执行 `ea`。
    if (cause == 1u) noteNotDispatchableStop(cpu, ea, "proto-step-miss");
    std::fprintf(stderr, "[sync-call] ⛔ %s（⛔ 不退回 resume 风格）\n", buf);
}

GuestSyncResult callGuestSync(X86& cpu, const char* api, std::uint32_t callee,
                              std::uint32_t ret_sentinel, const std::uint32_t* args,
                              std::uint32_t argc) {
    GuestSyncResult out;
    // OFF 构建 / 没有生成物 ⇒ 原语不存在（发起方保持旧路；⛔ 不是入口判据的静默回退）。
    if (!guestSyncAvailable()) return out;
    assert(cpu.mem != nullptr);
    assert(cpu.shims != nullptr);
    if (cpu.calls == nullptr || callee == 0 ||
        ret_sentinel == 0 || (argc != 0 && args == nullptr)) {
        return out;
    }
    const std::uint32_t need = 4u * (argc + 1u);
    // ★ sync-SEH：入口 ESP = 压参数 / 哨兵**之前**的 guest ESP（shim 入口）。它与边界槽
    //   `frame_esp` 分开登记：哨兵被 callee 的 `ret` 弹出后 ESP 应回到它，供哨兵 handler 分类。
    const std::uint32_t entry_esp = cpu.esp();
    if (entry_esp < need) return out;
    const std::uint32_t frame_esp = entry_esp - need;
    if (!cpu.mem->committed(frame_esp, need)) return out;

    // ① 本线程的 canonical 与 cpu 对齐。从 D-ABI 上下文里进来时两者本来就一致；从旧 ABI
    //    （trampoline）进来时这一步就是"一次临时宿主边界"（⛔ 不记 `host_bytes`：分母不同，
    //    且它不是 v14 的 2×268 B 边界同步）。
    HostCtx& h = g_proto_host;
    h.cpu = &cpu;
    if (!g_proto_stats_init) {
        g_proto_stats_init = true;  // 与 `lift_proto_host` 的同一条一次性门（同一份 env）
        h.stats = std::getenv("LIFT_PROTO_DABI_STATS") != nullptr;
        g_proto_roles.fetch_or(1u << static_cast<std::uint32_t>(h.role), std::memory_order_relaxed);
    }
    std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
    ::lift::updateGuestFaultState(&h.state);

    // ② 帧登记（api 名 + 边界槽地址；槽里 = 桩页哨兵，⛔ 不是 kContinuationEa）
    const char* name = api != nullptr ? api : "guest-sync-call";
    std::string err;
    if (!cpu.calls->pushSyncFrame(cpu, api, frame_esp, entry_esp, ret_sentinel, &err)) {
        std::fprintf(stderr, "[sync-call] %s：帧登记失败（%s）⇒ 本段保持旧路\n", name, err.c_str());
        return out;
    }
    // ★ sync-SEH：本次调用自己的帧深度（push 之后）。status 3 时从它到栈顶整链保留：
    //   不能用返回时的 depth（嵌套内层 status 3 后会在上面留下内层帧；外层必须把自己的 depth
    //   记下来，才能把整条链的 base 扩到底）。
    const std::size_t own_depth = cpu.calls->depth();
    // 边界槽先写一遍（IR 会再写一次，同值幂等）⇒ 登记里"槽值"在任何时刻都成立。
    cpu.mem->wr32(frame_esp, ret_sentinel);

    protoCount(kCtrSyncCall);
    // ★ 接缝 = 链接期符号：直接调（ON = 生成物的强定义；OFF/夹具 = 弱符号 stub，但上面的
    //   `guestSyncAvailable()` 已经把 OFF 挡在旧路上了）。
    const GuestOut r =
        lift_call_guest_sync(&h, static_cast<void*>(cpu.mem->host(0)), callee, ret_sentinel, argc, args);
    const std::uint32_t st = r.status;
    // ★ S4b / ⑤-1 → sync-SEH：status 3（SEH-PENDING）⇒ **延后注销**。
    //   为什么不能当场 pop：SEH 派发发生在本次调用返回**之后**（`AotHost` 的块边界），
    //   而 `pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据要在整个展开期间看见这条边界槽。
    //   ⇒ 从 `own_depth` 到栈顶**整链**标 `seh_retained`；链保留到哨兵被派发（哨兵 handler
    //     分类停）或 run reset。⚠ `seh.busy()` 转 false **不** pop（`ContinueExecution` 后
    //     回调可能继续执行 / 再抛 SEH）。
    //   ⚠ status 3 时 `%GuestOut` 的 9 槽 = canonical（含 ESP），shim 只改 eip
    //     ⇒ ⛔ 不弹参、⛔ 不重建帧（那条宿主 C++ 帧已经没了）。
    if (st == 3u) {
        std::string rerr;
        if (!cpu.calls->retainSyncFramesForSeh(own_depth, &rerr)) {
            // 与 ③ 同一个"响亮停"形态（RelWithDebInfo 里 `assert` 是死码 ⇒ 只有置停能被看见）。
            cpu.running = false;
            cpu.stop_kind = HostStopKind::Trap;
            static thread_local char retain_why[224];
            std::snprintf(retain_why, sizeof(retain_why), "%s", rerr.c_str());
            cpu.stop_why = retain_why;
            protoCount(kCtrSyncCallStop);
            std::fprintf(stderr, "[sync-call] ⛔ %s\n", retain_why);
            out.kind = GuestSyncKind::Stop;
            return out;
        }
    } else {
        // ★ S4b / ③：注销同步帧失败（栈空 / 顶帧不是同步帧）⇒ **响亮停**（⛔ 不是静默 no-op：
        //   以前这里是 `void popSyncFrame()`，没人知道它没弹 ⇒ 同步帧泄漏、`innermostBoundary` 指死帧）。
        //   `assert` 在 RelWithDebInfo 里是死码（`-DNDEBUG`）⇒ 只有 bool + err 能被看见。
        std::string perr;
        if (!cpu.calls->popSyncFrame(&perr)) {
            cpu.running = false;
            cpu.stop_kind = HostStopKind::Trap;
            static thread_local char pop_why[192];
            std::snprintf(pop_why, sizeof(pop_why), "%s", perr.c_str());
            cpu.stop_why = pop_why;
            protoCount(kCtrSyncCallStop);
            std::fprintf(stderr, "[sync-call] ⛔ %s\n", pop_why);
            out.kind = GuestSyncKind::Stop;
            return out;
        }
    }

    // ③ 9 槽回写 cpu（status 0 时 ESP = 入口值；非 0 时 = body 提交的最终现场）。
    for (int s = 0; s < 8; ++s) cpu.r[s] = r.r[s];
    cpu.eflags = r.r[8];

    if (st == 0u) {
        protoCount(kCtrSyncCallOk);
        out.kind = GuestSyncKind::Normal;
        out.next = r.next;
        out.eax = r.r[0];
        return out;
    }
    protoCount(kCtrSyncCallStop);
    if (st == 1u) {
        out.kind = GuestSyncKind::Stop;
        out.next = 0;
        return out;
    }
    if (st == 3u) {
        // SEH-PENDING：调用点必须立即交给 SEH 泵（§6.1）⇒ next 是派发哨兵，不是 detail。
        //   ★ S4b / ⑤-1：帧登记已在上面 retain（**没有** pop）⇒ 展开期间的边界判据还看得见它。
        out.kind = GuestSyncKind::Seh;
        out.next = kSehDispatchEa;
        return out;
    }
    if (st == kProtoHandoff) {
        out.kind = GuestSyncKind::Redirect;
        out.next = r.next;
        return out;
    }
    if ((st & 0x80000000u) != 0u) {
        out.kind = GuestSyncKind::Bail;
        out.next = st & 0x7FFFFFFFu;
        return out;
    }
    // 闭集合之外（宿主自身 bug）⇒ 响亮停（⛔ 不猜语义）。
    cpu.running = false;
    cpu.stop_kind = HostStopKind::Trap;
    static thread_local char bad[160];
    std::snprintf(bad, sizeof(bad),
                  "proto-dabi: @lift_call_guest_sync 返回了闭集合之外的 status %08X（宿主 bug）", st);
    cpu.stop_why = bad;
    std::fprintf(stderr, "[sync-call] ⛔ %s\n", bad);
    out.kind = GuestSyncKind::Stop;
    return out;
}

// ★ P2b-5：rep 快路径的 **D-ABI 版本**（v1 闭包签名没有 `%cpu` 形参；局部 `%cpu` 只在按需 prelude 后存在）。与 `@lift_rep_bulk` 同一条
//   `repBulkTry` 闸门 / 实现（⛔ 不复制第二套），只负责 canonical ↔ cpu 的同步：
//     canonical `→ cpu` 40 B → `::lift_rep_bulk`（判 + 执行）→ `cpu → canonical` 40 B。
//   ★ 为什么是 40 B 而不是 v14 的 2×268：本原型的 canonical 只有 40 B 是活镜像（同 ③ 的注记）；
//     2×268 会把 40..267 的全零盖进 cpu ⇒ 清 x87 / fs·gs 基址。2×268 与 canonical 全镜像同批落地。
//   ★ 读数按来源：`rep-bulk` 次数 / `rep-bytes` = 2×40/次；⛔ 不并进 ③ 的 `shim_bytes`。
extern "C" bool lift_proto_rep_bulk(void* host, std::uint32_t ea, std::uint32_t kind,
                                    std::uint32_t size) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    std::memcpy(static_cast<void*>(&cpu), &h.state, sizeof(GuestRegs));
    const bool done = ::lift_rep_bulk(&cpu, ea, kind, size);
    std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(GuestRegs));
    protoCount(kCtrRepBulk);
    protoCountBy(kCtrRepBytes, 2u * sizeof(GuestRegs));
    static const bool trace_rep = std::getenv("LIFT_PROTO_DABI_TRACE") != nullptr;
    if (trace_rep) {
        std::fprintf(stderr, "[rep] ea=%08X kind=%u size=%u done=%d ecx=%08X esi=%08X edi=%08X\n", ea, kind,
                     size, done ? 1 : 0, cpu.r[1], cpu.r[6], cpu.r[7]);
    }
    return done;
}

// ★ P2b-6：fault 冷块提交。只从 fault 类停机（hlt/int3/int/invalid）的冷块调用 ⇒ 正常路径 0。
//   `cpu → canonical` 40 B（精确当前现场）+ `fault_state_store` 计数；⛔ 不写 x87/XMM。
extern "C" void lift_proto_fault_commit(void* host) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    protoSyncOut(h);
    protoCount(kCtrFaultStateStore);
    static const bool trace = std::getenv("LIFT_PROTO_DABI_TRACE") != nullptr;
    if (trace) {
        std::fprintf(stderr, "[fault-commit] eip=%08X esp=%08X\n", h.state.r.eip, h.state.r.r[4]);
    }
}

// ★ P2b-6 / M45：谓词 P 的 5 个 helper 的 D-ABI 包装（canonical ↔ cpu 各 40 B）。
//   ⛔ 本体一行不改；`@lift_instr_hook` 是只读契约 ⇒ 0 B（M45-4 的判据 = 调用前后 canonical 逐字节相同）。
extern "C" std::uint32_t lift_proto_clock_ms_direct(void* host, std::uint32_t import_index,
                                                    std::uint32_t slot_ea, std::uint32_t regv) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    protoSyncIn(h);
    const std::uint32_t ret = ::lift_clock_ms_direct(import_index, slot_ea, regv, h.cpu);
    protoSyncOut(h);
    return ret;
}

extern "C" std::uint32_t lift_proto_peek_direct(void* host, std::uint32_t import_index,
                                                std::uint32_t slot_ea) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    protoSyncIn(h);
    const std::uint32_t ret = ::lift_peek_direct(import_index, slot_ea, h.cpu);
    protoSyncOut(h);
    return ret;
}

extern "C" void lift_proto_host_hook(void* host, std::uint32_t id) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    protoSyncIn(h);
    ::lift_host_hook(static_cast<int>(id), h.cpu);
    protoSyncOut(h);
}

extern "C" void lift_proto_instr_hook(void* host) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    ::lift_instr_hook(h.cpu);  // 只读契约：⛔ 不做任何同步（M45-4 判据 = canonical 逐字节相同）
}

// ★ C1b-2+3（M4）：D 控制流 / host entry 的未知 EA 停站点。点亮名 target EA + kind 文本，
//   置 stop_kind = Trap，返回 `{1, target}`（本帧 status 1 结束）。
extern "C" GuestRet lift_entry_miss(void* host, std::uint32_t target, std::uint32_t kind) {
    ProtoHost& h = *static_cast<ProtoHost*>(host);
    assert(h.cpu != nullptr);
    X86& cpu = *h.cpu;
    static thread_local char buf[256];
    const char* kind_text = "unknown";
    switch (kind) {
        case 2u: kind_text = "dynamic lookup miss"; break;
        case 3u: kind_text = "static external / host-entry mismatch"; break;
        default: kind_text = "entry target not callable"; break;
    }
    std::snprintf(buf, sizeof(buf),
                  "proto-dabi: @lift_entry_miss target EA %08X (kind=%u: %s) ⇒ 响亮停（无本地调用机制）",
                  target, kind, kind_text);
    cpu.stop_why = buf;
    cpu.stop_kind = HostStopKind::Trap;
    cpu.running = false;
    return GuestRet{1u, target};
}

// ---- 第二层布局断言（§3.1：对真实 `X86` 的 offsetof；win32 / mac 用 kStringAbiSkew）----
static_assert(offsetof(X86, r) == 0, "X86.r 必须 +0");
static_assert(offsetof(X86, eflags) == 32, "X86.eflags 必须 +32");
static_assert(offsetof(X86, eip) == 36, "X86.eip 必须 +36");
static_assert(offsetof(X86, seg) == 40, "X86.seg 必须 +40");
static_assert(offsetof(X86, fs_base) == 52, "X86.fs_base 必须 +52");
static_assert(offsetof(X86, gs_base) == 56, "X86.gs_base 必须 +56");
static_assert(offsetof(X86, fpu) == 64, "X86.fpu 必须 +64");
static_assert(offsetof(X86, xmm) == 136, "X86.xmm 必须 +136");
static_assert(offsetof(X86, mxcsr) == 264, "X86.mxcsr 必须 +264");
static_assert(offsetof(X86, mxcsr) + 4 == 268, "268 之前没有未归类字节");
static_assert(offsetof(X86, shim) == 272, "X86.shim 必须 +272（host-only 起点）");
static_assert(sizeof(X86) == 1784 + x87layout::kStringAbiSkew, "sizeof(X86) 必须 1784 + kStringAbiSkew");
static_assert(offsetof(X86, running) > 268, "X86.running 必须是 host-only");
static_assert(offsetof(X86, insns) > 268, "X86.insns 必须是 host-only");
static_assert(offsetof(X86, stop_why) > 268, "X86.stop_why 必须是 host-only");
static_assert(sizeof(GuestState) == 272 && alignof(GuestState) == 8, "GuestState 272/8");
static_assert(sizeof(GuestRet) == 8, "GuestRet 8 B");
static_assert(sizeof(LiftEntry) == 16 && alignof(LiftEntry) == 8, "LiftEntry 16/8");
static_assert(offsetof(ProtoHost, state) == 0, "ProtoHost.state 必须在 +0（kHostCtxStateOff）");

}  // namespace proto
}  // namespace lift
