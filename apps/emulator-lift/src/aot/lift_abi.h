// emulator-lift · Shape A 原型阶段 A 的 IR ↔ runtime ABI（**唯一一份** C 链接面）
//
// ★ 为什么需要它：`.ll` 不能 `declare` C++ 修饰名（`shims.h` 也在 `namespace lift` 里）
//   ⇒ 契约面必须是 `extern "C"` 的薄层，语义一行不写、只转发
//   （`runtime-contract.md` §0-1 与 §7.0）。
// ★ 字段集合闭合（复审 §5.2）：lifted 代码**只许**碰 8 GPR + EFLAGS。`X86` 里还有
//   `mem` / `shims` / `running` / `stop_kind` / 服务指针 —— 在 `.ll` 里一个下标算错就是
//   **静默**改宿主状态。用 POD 把"可碰的东西"变成**类型**，不靠纪律。
// ★ 搬运函数**逐字段**写（正确性与布局无关）；下面的 `offsetof` 断言只保护"`.ll` 里的偏移假设"。
//   ⛔ 不要把正确性押在 `offsetof` 上：它只钉"当前布局"，钉不住"搬运写对了"。
// ★ lifted 代码的宿主调用只有这几个（每个都只转发，语义一行不写）：
//   · `lift_note_write`（opt-in 的 guest 写观察 `LIFT_WATCH`；SMC 失效那半边随块缓存一起删于
//     2026-12-10）、
//   · `lift_tick` / `lift_fs_base`（T1c，见下）：计数、段基址；
//   · `lift_shim`（阶段 B）：走进一个导入桩。
#pragma once

// =====================================================================================
// ★★ ABI 前置条件（2026-11-30 用户裁决 / REQ-01M8P4WMQ19KF308X3044M6VET）
//
//   本文件声明的 `extern "C"` 入口（实现见 `lift_abi.cpp`）要求调用方保证：
//     ① `cpu != nullptr`，且 `cpu->mem` / `cpu->shims` 已装配
//        （AOT 产品臂 = `AotHost::prepare` 的 `cpu_.mem = &mem_; cpu_.shims = &shims_;`，
//         `aot_host.cpp:81-85`；夹具 / feeder 走同一组字段）；
//     ② `lift::liftDynLookup != nullptr`（`AotHost::run` 开头无条件安装，`aot_run.cpp:268`）；
//     ③ 服务指针（只在两条 direct helper 上收窄成前置条件）：
//        · `cpu->clock != nullptr`（`lift_clock_ms_direct`；`AotHost::init` / `BareFixture`
//          无条件装配，winmm 第二上下文整份拷贝同一个 `Clock` 指针）；
//        · `cpu->windows != nullptr || !cpu->guest_thread_is_main`（`lift_peek_direct`）。
//          ⚠ winmm 第二上下文**故意** `windows = nullptr`（`winmm_context.cpp`，
//          `guest_thread_is_main = false`）：它的 UI 入口由 `hostThreadGate` 在 shim 体内先拦
//          （`host_thread_gate.h`）。⛔ 不要为让断言成立给它接 WindowManager。
//   ★ 2026-12-09（P1a）：生成物入口 `lift_cc_<EA>`（`lift::LiftFn`，文件末尾）的 ABI 已
//     **去掉 `%st` 参数** —— 它自己从 `%cpu` 派生 `%st = getelementptr i8, ptr %cpu, i64 0`。
//   ★ 2026-12-09（P1b）：**helper 也一并去掉 `st`** —— `lift_shim*` / `lift_rep_bulk` /
//     `lift_dyn` / `lift_clock_ms_direct` / `lift_peek_direct` 只收 `cpu`。寄存器现场的唯一来源
//     就是 `cpu.r[0..7] + eflags`（生成物入口派生的 `%st` 与它是同一块内存）。
//     ⛔ 不要再加回一个 `st` 参数：P1a 已把"`%st` 是 `cpu.r[0]` 的别名"变成结构事实，P1b 只是
//     把这个恒等式从运行期参数降级（0 处搬运、0 处指针比较）。测试夹具要 `LiftRegs` 镜像时
//     自己 `liftRegsToCpu` / `liftCpuToRegs`（与 `tests/lift_fn_call.h` 的 `callLifted` 同口径）。
//   违反任一条 = **未定义行为**：release（`NDEBUG`）直接解引用空指针（见下方“release 行为”）；
//   Debug 档由各入口的 `assert` 点名。⚠ `assert` 在 RelWithDebInfo（CMake 的 `NDEBUG`）下**不启用**。
//   release 解引用空指针不是裸 segfault：本仓已装的平台 fault handler（`GuestMemory::reserve` 的
//   `installPlatformFaultHandler()`）会接成 `=== host fault` 报告 + `_Exit(4)`（退出码仍是 4，
//   丢的是“哪个入口 / 哪个指针为空”的那一句点名）。
//   ⛔ 不要把这些判空加回来：它们曾是**诊断层**（整块 `fprintf` + `_Exit(4)`，或置停 + `kLiftHalt`），
//      不是 guest 可见语义；生产装配就是上面三处，且都是无条件赋值。
//   ★ 为什么不再 loud-stop（2026-11-30 用户裁决）：调用方必须传有效状态，违背约束直接 crash 可接受。
//      旧检查的用例（`lift-shim-import/no-registry` / `no-mem`）是“跟着检查写的”自证，不是生产路径证据。
//   ★ 保留、不在此列的语义检查：`def == nullptr` / idx 越界 / `slotv != def->stub_ea` /
//      `regv != slotv` / `fn == nullptr` / `def->fast` 登记降级 / `LIFT_WATCH` /
//      `take_control` / `kLiftHalt` / stop。
// =====================================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "core/x86.h"  // X86 的完整类型（`liftRegsView` 的内联定义需要它）
#include "aot/guest_state.h"  // P2a 原型的 `GuestRet` / protoDabiStats（⛔ 不是生产 ABI）

namespace lift {
struct X86;
}

// r[0..7] = EAX,ECX,EDX,EBX,ESP,EBP,ESI,EDI（== GprIndex）；eflags 用**真位位置**
struct LiftRegs {
    std::uint32_t r[8];
    std::uint32_t eflags;
};
static_assert(sizeof(LiftRegs) == 36, "LiftRegs 必须 36 B");
static_assert(offsetof(LiftRegs, r) == 0, "LiftRegs.r 必须在 +0（.ll 的偏移假设）");
static_assert(offsetof(LiftRegs, eflags) == 32, "LiftRegs.eflags 必须在 +32（.ll 的偏移假设）");
static_assert(std::is_trivially_copyable_v<LiftRegs>, "LiftRegs 必须可平凡拷贝（跨 ABI）");

// ★ A′（2026-11-20）：AOT 臂把 `%st` **直接指到** `cpu_.r[0]`（`X86` 的前 36 B 与 `LiftRegs`
//   逐字节同布局：r@0 / eflags@32，eip 在 +36 之后）。⇒ 每派发那两次整块搬运（22 条）结构上消失。
//   ★ 为什么返回 `void*` 而不是 `LiftRegs*`：`reinterpret_cast<LiftRegs*>(&cpu)` 之后由 C++ 解引用
//     是**严格别名 UB**（`X86` 不是 standard-layout，没有 common initial sequence）。返回 `void*`
//     ⇒ **不形成任何指向 `X86` 的 `LiftRegs*`**（A′ 的别名判据曾是两个 `void*` 的比较，P1b 删掉
//     `st` 参数后连比较都不存在了；严格别名红线本身不变）。
//   ★ P1b（2026-12-09）：helper 不再收 `st` ⇒ A′ 时代的"非别名调用方先物化 / 回读"整条删除；
//     `liftRegsView` 只留给测试 / 诊断（产品侧零调用）。
namespace lift {
inline void* liftRegsView(X86& c) { return static_cast<void*>(&c.r[0]); }
}  // namespace lift

// guest 写观察点（opt-in `LIFT_WATCH`；SMC 半边已于 2026-12-10 删除）；前置条件 `cpu != nullptr`（见文件头）。
extern "C" void lift_note_write(void* cpu, std::uint32_t ea, std::uint32_t n);

// ★ `rep movs*` / `rep stos*` 的**整段快路径**（AOT 臂的入口；闸门 = `runtime/rep_bulk.h` 的
//   `repBulkPlan`，**唯一真源**，这里一个字都不重写）。
//   ① 生成代码在 `rep` 站点发**一次**调用，`kind ∈ {movs, stos}`、`size` = 元素宽度（1/2/4）；
//   ② `true`  = 闸门放行 ⇒ ECX / ESI / EDI / guest 内存都已写好（EFLAGS 未动）⇒ **跳过逐元素 IR**；
//      `false` = 闸门拒绝 ⇒ 生成代码照旧跑逐元素 IR（那条路与改动前逐字节相同）。
//   ③ **没有 `st` 参数**（P1b）：寄存器现场就是 `cpu.r[]`。生成物入口已把 `%st` 派生到同一块
//      内存 ⇒ 调用前后不需要任何物化 / 回读（夹具要镜像时自己做，见 `tests/lift_fn_call.h`）。
//   ④ **不**改 `insns`（计数只由 `lift_tick` 负责；`rep` 在两条臂上都算**一条**，见 `lift_tick` 注）。
//   ⑤ 声明**无属性**（⛔ `argmemonly` / `readnone`）：它经由 `cpu->mem` 读写 guest 内存（两层指针），
//      与 `lift_one` / `lift_x87_sem` 同一条理由。
//   ⚠ 拒绝路径不写 guest 状态（`rep_bulk.h` 的 `repBulkTry` 契约）⇒ 生成代码在合并点之后读到的是
//      调用前的寄存器。但发射器仍选择"慢路径重新 `loadReg`"（见 `lift_gen_emit.cpp` 的 `emitString`）。
extern "C" bool lift_rep_bulk(void* cpu, std::uint32_t ea, std::uint32_t kind,
                              std::uint32_t size);
// `kind` 的闭集合（⛔ 不要用 `Op` 的枚举值：那是 runtime 内部编号，改了就会静默对不上）。
inline constexpr std::uint32_t kLiftRepMovs = 0;
inline constexpr std::uint32_t kLiftRepStos = 1;

// =====================================================================================
// T1c 的三个宿主原语（父级裁决 D2 / D2b / D10-P2 / D11）
// ★ 共同口径：`.ll` 里**没有任何解释器类型**，只有一次 C 调用；语义一行不写、只转发。
// =====================================================================================

// ① 指令计数（`cpu->insns += n`）。
//   ★ 为什么需要它：解释器是**逐条** `++cpu_.insns`（`machine.cpp:1727`），而一次 `LiftFn` 调用
//     执行**动态条数**的 guest 指令 ⇒ `.ll` 自己数出来的只是"静态条数"，且 `LiftRegs`（36 B）
//     不可扩。生成器在**块边界**发一次静态条数、在**任何宿主调用之前**把挂账的先 flush 掉，
//     于是任何观测点（一次 shim 调用 = guest 读时钟）看到的 `insns` 都是精确的。
//   ★ D2b：时钟 = **wall clock** ⇒ 这里**只**记条数，⛔ 不推进虚拟时间（那部分是恒等操作）。
//   ★ `rep` 类按**1 条**算（口径沿用已退役解释器：`execString` 在一条 `Insn` 里循环元素、
//     `machine.cpp` 的 `++cpu_.insns` 一条一次；`execString` / `Machine` 均已随批次 4 删除，
//     但 AOT 的计数口径**不变**）。
//   `cpu` **必须非空**；Debug 档 `assert` 点名，Release/NDEBUG 下零代码零分支。
//   ★ 2026-11-17 用户裁决：旧的"`cpu == nullptr` ⇒ 响亮退出"分支已删 —— 唯一调用方是生成物
//     （恒传 `&AotRunner::cpu_`），`runtime/` 与 `tests/` 零调用，也没有测试断言过 null 行为。
//     ⛔ 不要把这个判空加回来：它在 10 万级 tick 站点上是一条热路径 `cbz`。
extern "C" void lift_tick(void* cpu, std::uint32_t n);

// ② 单指令宿主原语 `lift_one` —— **已删除**（REQ-01M90KQJEGZ32MG7AAQG0BEDW3 的 A 部分）。
//   五类 guest 原子 RMW 改成 inline 发射 + C2 闸（`kLiftStopAtomic`）；其余曾走它的形态
//   改成生成期硬失败（发射器 `fail()` ⇒ lift-gen exit 1）。执行路径不再解码 / 解释执行。
//   `decode_cache` 模块随之删除（它只服务这个入口）；`HostServices::decoder()` 只留作诊断。

// ②b 停机原语（2026-11-15，本轮：`lift_one` 调用点 → 0）。
//   § 为什么需要它：`Hlt` / `Int3` / `Int` / `Op::Other`（助记符认识但没实现）在解释器里
//     **恒**走"响亮停"（`exec_control.cpp:62-72` 的 `hlt`/`trapInt`、`exec.cpp:339-371` 的
//     `unimplemented`）⇒ 它们不需要"解释执行一条指令"，只需要**把同一条停机面表达出来**。
//     以前它们走 `lift_one`（一次宿主调用 + 一次解码 + `execInsn` → 立刻 false），
//     生成的 `.ll` 里因此留下 `call i1 @lift_one` —— 而这条路径的语义**不是**"翻译"。
//   § 停机面**逐字**照解释器（唯一判据）：`running = false` + `stop_why = <同一句字符串>`
//     （`cpuFault` / `trapInt` / `unimplemented` 都是这两步）。⛔ 不写 `stop_kind`
//     （解释器也不写 ⇒ AOT 的 `hostStopReason` 归到 `Stopped`，与今天**逐位相同**）。
//   § 打印：只打一行 `=== guest stop ===` + why + EA（诊断面；⛔ 不进任何判据）。
//   § 返回：`void`。发射器随后发 `ret i32 kLiftHalt`（trampoline 的停机口径不变）。
//   `kind` ∈ `LiftStopKind`（闭集合，与解释器的停机点一一对应，见 `.cpp`）。
enum LiftStopKind : std::uint32_t {
    kLiftStopHlt = 0,        // `exec_control.cpp:63-65`：stop_why = "hlt"
    kLiftStopInt3 = 1,       // `exec_control.cpp:67-69` → trapInt
    kLiftStopInt = 2,        // `exec_control.cpp:70-72` → trapInt
    kLiftStopOther = 3,      // `exec.cpp:210` → unimplemented（助记符认识但没实现）
    kLiftStopInvalid = 4,    // `exec.cpp:209` → unimplemented（解码得到 Invalid）
    kLiftStopDivZero = 5,    // `exec_integer.cpp:273/278` → cpuFault("除零（#DE）")
    kLiftStopDivOverflow = 6,    // `exec_integer.cpp:312/319/326` → cpuFault("div 商溢出（#DE）")
    kLiftStopIdivOverflow = 7,   // `exec_integer.cpp:281/290/293/300/303` → cpuFault("idiv 商溢出（#DE）")
    // MOVAPS/MOVDQA 的 m128 未按 16 字节对齐（`exec_fpu.cpp:1010-1016` → unimplemented）
    kLiftStopSseAlign = 8,
    // guest 原子 RMW（`lock xadd` / `lock cmpxchg` / `xchg [mem]` / `lock or` / `lock and`）：
    // 生成代码已经 inline 了 RMW，但 C2 闸判"这不是主线程 / 音频 feeder"⇒ 停在 RMW **之前**。
    // 语义**唯一一份**在 `runtime/guest_atomic.h`（`lift_stop` 的这个 case 直接调它）。
    kLiftStopAtomic = 9,
};
extern "C" void lift_stop(void* cpu, std::uint32_t ea, std::uint32_t kind);

// ③ 段基址（`fs:` / `gs:` 覆盖的 EA 计算要用）。解释器臂的真源是 `X86::fs_base` / `gs_base`
//   （`x86.cpp` 的 `eaOf`：`ea = base[index] + disp + …`）。
//   ★ 与生成器同口径：本轮生成器已把 `fs:`/`gs:` inline（`eaOf` 直接读 `%cpu` 的 fs_base/gs_base）
//     ⇒ 这两个入口**当前零调用点**（`.ll` 侧仍可能 declare，⛔ 不要顺手删函数）。
//     它们的前置条件与其余入口相同：`cpu != nullptr`（见文件头），不再有 loud-stop 分支。
extern "C" std::uint32_t lift_fs_base(void* cpu);
extern "C" std::uint32_t lift_gs_base(void* cpu);

// ★ **停机哨兵**（阶段 B）：`lift_shim` 返回它 = 宿主 shim 报了停机（`cpu.running == false`，
//   例如未实现导入 / 条件 trap）。trampoline 见到它**必须停**并把 `cpu.stop_kind` / `stop_why`
//   报出来，⛔ 不许静默当成"跑完了"（那会把一次响亮停机变成一次假绿）。
//   与"回到 trampoline 的哨兵" 0xFFFFFFFF 区分开：那个是**正常**结局（guest 自己 ret 到栈哨兵）。
inline constexpr std::uint32_t kLiftHalt = 0xFFFFFFFEu;
// ★ P2b-2 过渡：specialized body 在非 D→D 边界把控制交回宿主（`detail` = 下一 EA），
//   host 用它继续旧 body；⛔ 不是 v14 的 status 闭集合。
inline constexpr std::uint32_t kProtoHandoff = 0x40000000u;
// ★ P2b-4：`lift_proto_step` 的 mode 1（嵌套一步 / 同步调用续接）miss 哨兵 ——
//   `lift_dyn` 在"目标不在派发表"时会**原样返回目标 EA**（那是它的契约：交回 trampoline 裁决），
//   但嵌套循环不能再把同一个 EA 喂回去（会空转到上界）⇒ 这一步必须能区分"执行过"与"没这条入口"。
//   选 0xFFFFFFFD（= -3）：`kLiftHalt` 是 0xFFFFFFFE、栈哨兵是 0xFFFFFFFF，三者互不重叠；
//   它**不是** guest EA（guest EA 只到镜像 / 桩页范围），只出现在 IR 内部。
inline constexpr std::uint32_t kProtoNotDispatched = 0xFFFFFFFDu;

// =====================================================================================
// ★ S7（D53）：**动态入口** `lift_dyn(cpu, ea)` —— 查派发表 + **尾调用**进目标，
//   ⛔ 不回宿主主循环。
//   生成代码只在"目标运行期才知道"的站点发它（间接 `jmp` / 间接 `call reg|mem`）：
//     · 间接 `jmp`：`%r = tail call i32 @lift_dyn(...)` + `ret i32 %r` ⇒ 真尾调用（LLVM 落成 jmp）；
//     · 间接 `call`：`%r = call i32 @lift_dyn(...)`（★ **普通 call**，⛔ 不是 `tail`：`%r` 要被
//       `emitCallReturnCheck` 的 `icmp` 使用 ⇒ 该点不在尾位置），`%r == resume EA` 才在本宿主帧里
//       继续（见 `lift_gen_emit.cpp` 的 `emitCallReturnCheck`：guest `ret` 弹的就是我们压的那一格
//       ⇒ 判据就是"返回 EA == resume"）。**进入目标**的那一跳仍由本函数内部的 `return fn(...)` 完成。
//   ★ 返回 = 目标的返回值（= 下一个 guest EA）；目标不在派发表 ⇒ 响亮停并返回 `kLiftHalt`。
//   ★ 声明**无属性**（⛔ `argmemonly` / `noalias` / `readnone`）：它经由 `cpu->mem` 读写 guest
//     内存（"参数里**存的**指针"那一层），与 `lift_one` 同一条理由。
//   ★ 实现里最后一步必须是**尾调用**（`return fn(...)`）：否则每个 `lift_dyn` 站点都多一个宿主
//     栈帧 ⇒ 深递归会爆栈，"tail call 站点"这个读数也会失真。⚠ P1b 仍**不加** `[[clang::musttail]]`：
//     `lift_dyn(cpu, ea)` 与 `LiftFn(cpu, mem, ea)` 的形参个数不同（2 vs 3），兼容性检查会拒；
//     TCO 继续由 objdump 复核（`lift_dyn` 结尾必须是 `jmp`，不是 `call` + `ret`）。那是独立的
//     可选性能项，本单不做。
extern "C" std::uint32_t lift_dyn(void* cpu, std::uint32_t ea);

// ★ 窗口 profile 的 `lift_dyn` 计数（AGENTS §12.8 第 3 条：缺省零成本 ⇒ 闸门是一个 bool）。
//   ★ 为什么只报**次数**、不报时间：`lift_dyn` 是**尾调用**（`return fn(...)`）⇒ 它的区间
//     含目标函数体，与 `lift` 桶重复 ⇒ 报时间会双计。计数则是**精确**的（每次调用一次 `++`）。
//   ★ 为什么今天必须有它：S7 之前 `lift_dyn` 是"完全无读数"的（不计 dispatch、不进 liftone 采样）
//     ⇒ 间接跳转那一大批派发在任何表里都没有一行。
//   ★ 为什么是 `std::atomic`：`lift_dyn` 可能在**两条宿主线程**上执行（主线程 + 音频 feeder 的
//     IR 执行器）；而 `liftDynCountOn` 由主线程的窗口 profile 在**运行中**开/关
//     （`AotHost::beginWindow/endWindow`）⇒ 读写都必须原子（relaxed：它只是计数，不是同步点）。
//     ⛔ 不要改回裸 `bool` / `uint64_t`：窗口 profile 与音频同开是既有用法（`sn0000.plan`）。
extern std::atomic<bool> liftDynCountOn;
extern std::atomic<std::uint64_t> liftDynCalls;

// 走进一个 shim（阶段 B 的 ④）。语义**全部**在 `lift_abi.cpp`，这里只钉契约：
//   ① **没有 `st` 参数**（P1b）：寄存器现场就是 `cpu.r[]`（生成物入口把 `%st` 派生到同一块内存）。
//      `cpu.eip = stub_ea`，与解释器 dispatcher 命中 shim 块时同一口径 —— 因为 `invoke` 第一条
//      就读 `[esp]` 取返回地址、`ShimCall::u32` 全部基于 ESP；
//   ② 用**桩 EA 反查 id**（`ShimRegistry::byStubEa` / `idForStub` —— 唯一来源；原来还有一条
//      "块缓存里 `installShim` 记下的 id"的快路，已随批次 4 删除），再
//      `ShimRegistry::invokeById(id, cpu)` —— ⛔ 不要自己新建
//      `ShimCall`：invoke 自己读 `[esp]` 当返回地址、弹参、置 eip；
//   ③ shim 体直接改 `cpu.r[]`（`QueryPerformanceCounter` 会自己写 EDX，落的就是同一份现场）——
//      P1b 之前这里还有一次"回读到 `*st`"，现在 `st` 与 `cpu.r[]` 是同一块内存，那一步结构性消失；
//   ④ 返回 `cpu.running ? cpu.eip : kLiftHalt`。
// 失败面：桩 EA 不在注册表 / id 失效 ⇒ 走 `trapUnimplemented`（响亮停机）⇒ 返回 `kLiftHalt`。
extern "C" std::uint32_t lift_shim(std::uint32_t stub_ea, void* cpu);

// ★ **AOT 专用入口**（S3 性能修，2026-11-15）：调用方（AOT 的派发循环）**已经把桩 EA 解析成了
//   `ShimRegistry::id`**（槽位索引表），⇒ 这里不再反查（不 `cache->peek`、不 `idForStub`、
//   不再拿 shims 锁）。语义与 `lift_shim` **逐字相同**的唯一差别就是"id 从哪来"：
//   · `id_plus_one != 0` ⇒ id = `id_plus_one - 1`，**直接**当已解析的登记项用；
//   · `id_plus_one == 0` ⇒ 不知道 ⇒ 走 `lift_shim` 的**同一条**反查路径（块缓存 → 注册表）。
//     （0 是合法 id ⇒ 用 +1 编码"有 id"，⛔ 不要把 0 当"没有 id"。）
//   ★ 为什么必须由调用方递 id（⛔ 不要改成"槽号 = id"）：id 是**注册序**，桩槽是**导入序 /
//     发号序**（`shims.cpp` 的 bind/addRuntime），两者本来就不一定相等（夹具更明确不等）
//     ⇒ `(stub_ea - 桩页) >> 2` 不是 id。判据：`lift-shim-stub-index`（`tests/shim_stub_index.cpp`）。
//   ★ 解释器臂不调这个入口（它的 dispatcher 有块缓存，走 `peek` 那条），行为不变。
extern "C" std::uint32_t lift_shim_id(std::uint32_t id_plus_one, std::uint32_t stub_ea, void* cpu);

// =====================================================================================
// ★ B2′（2026-11-29）：生成期直呼导入 —— `call [IAT 槽]` 在**生成期**被认出来，站点发这一条
//   宿主调用（不再 `load 槽` + `lift_dyn(槽值)` + trampoline 一圈）。
//
//   参数：`import_index` = `PeImage::imports` 的下标（`ShimRegistry::bind()` 按同一顺序分槽）；
//         `slot_ea`      = 那个 IAT 槽的 guest EA（常量；判定顺序的第 ② 步要读**这个槽**）；
//         `cpu`          = 与 `lift_shim` 同口径（寄存器现场就是 `cpu.r[]`；P1b 起没有 `st`）。
//
//   ★ 返回值只有三种语义（判定顺序保证），IR 侧统一用**既有** `emitCallReturnCheck` 续接：
//     ① == 某个桩 EA               ⇒ 与今天 `lift_dyn` 未命中**同一个数** ⇒ trampoline 跑 shim；
//     ② == 槽里当前的值（原样）    ⇒ 与今天 `call [IAT]` 读槽 → `lift_dyn(槽值)` → 未命中原样返回
//        逐位相同（含 IAT 被 guest 改写这一情形）。
//
//   ★★ 2026-11-29 收窄（复审 S1-1）：本函数**从来不碰寄存器镜像**。
//     生产 AOT 的 `%st` 是 `cpu.r[0]` 的别名，把它当 `LiftRegs&` 解引用是 `lift_abi.h` 的
//     `liftRegsView` 注记明令禁止的严格别名 UB ⇒ 原先的 "ClockMs 自己执行完" 分支已整条删除；
//     `timeGetTime` 的执行改挂在 `aot/shim_clock_fast.h` 的 `liftClockMsShimFast`（驱动真 `X86`；
//     2026-12-10 起只由 `lift_clock_ms_direct` 调用，trampoline 的 M2′ 分支已删）。
//     ★ 2026-12-09（P1b）：连 `st` 参数都没有了 —— 这条收窄从"参数保留但不用"变成结构性事实。
//
//   ★ 锁：整条路径**不拿** shims 的 `recursive_mutex`。依据：`import_defs_` 在 `bind()` 之后不再改；
//     `def` 指向 `defs_`（`std::deque`，引用稳定）里已存在的元素；`fn/conv/argc/stub_ea/fast`
//     登记后不再改写；`called` / `call_count` 走 `shimNoteCall()`（`atomic_ref`）。
// =====================================================================================
extern "C" std::uint32_t lift_shim_import(std::uint32_t import_index, std::uint32_t slot_ea,
                                          void* cpu);

// =====================================================================================
// ★ A（2026-11-30）：寄存器来源的导入直呼 —— `mov r32, [IAT 槽]`（中间无写 r）之后的 `call r`
//   在**生成期**被 must 格认出来，站点发这一条宿主调用（多带 `regv`）。
//
//   参数：`import_index` / `slot_ea` / `cpu` 与 `lift_shim_import` 同口径（同一张
//         `PeImage::imports` 下标表、同一个 `ShimRegistry`；P1b 起没有 `st`）；
//         `regv` = `call r` 那条指令**寄存器里的值**（生成期读出来当参数；既是闸门输入，
//         也是失败时的回退目标）。
//
//   ★ 判据（与 `lift_shim_import` **共用同一个 gate**，只换回退值；⛔ 不写第二套 dispatch）：
//       def = byImportIndex(idx)                     失败 → 回退 `regv`
//       slotv = rd32(slot_ea)；slotv != def->stub_ea  失败 → 回退 `regv`
//       regv != slotv                                 失败 → 回退 `regv`
//       命中（`regv == slotv == def->stub_ea`）⇒ 返回 `def->stub_ea`（交回 trampoline 跑 shim）
//   ★ 失败的唯一回退 = `return lift_dyn(cpu, regv)`（今天 `call reg` 那条路；⛔ 不在这里
//     执行 shim、⛔ 不复制 dispatch）。静态分析只决定"候选"，语义由这个闸门兜住。
//   ★ 返回值要能区分"命中 stub"与"回退值恰好等于 stub" ⇒ 内部用 `hit` 标志，⛔ 不按值猜。
// =====================================================================================
extern "C" std::uint32_t lift_shim_reg(std::uint32_t import_index, std::uint32_t slot_ea,
                                       std::uint32_t regv, void* cpu);

// =====================================================================================
// ★ direct-clock（2026-11-30）：A 的站点表里 `def->fast == FastShim::ClockMs` 的那些站点
//   （今天 = 3 个 `timeGetTime` 热站）在**生成期**再分一档，发这条宿主调用。
//
//   参数与 `lift_shim_reg` 逐字相同（同一张 `PeImage::imports` 下标表 / 同一个 `ShimRegistry`；
//   `regv` 在生成代码 `pushValue` 之前读）。区别只在**命中之后**：
//     · `lift_shim_reg` 命中 ⇒ 返回 `def->stub_ea`（交回 trampoline 的 shim 分支）；
//     · `lift_clock_ms_direct` 命中且 `clockMsShimFastAllowed` ⇒ **执行既有叶子**
//       `liftClockMsShimFast`（⛔ 不写第二套时钟语义），返回 = 调用前的 `[esp]`（= resume EA）
//       ⇒ 生成代码的 `%next == resume` 成立，**同一个宿主帧里继续**，不经过 trampoline。
//
//   ★ 命中但"不该快"（trace（仅 `LIFT_INSTRUMENT` 档）/ `def->fast != ClockMs`（登记降级））
//     ⇒ **返回 `def->stub_ea`**，让 trampoline 的**既有** shim 分支执行
//     （`[aot-shim]` 行 / `classifyShimStop` / `requireClock` 诊断一行不丢）。
//   ★ gate 失败（表没建 / idx 越界 / 运行期关档 / 槽漂移 / `regv` 漂移）⇒ **唯一**回退
//     `lift_dyn(cpu, regv)`，与 `lift_shim_reg` 逐位相同。
//   ★ A/B 是**编译期**：`-DLIFT_CLOCK_DIRECT=OFF` ⇒ 生成期不发 `@lift_clock_ms_direct`
//     （`cmake/options.cmake` + `src/gen/CMakeLists.txt`），本 helper 不被调用。
//   ★ 前置条件：`cpu->clock != nullptr`（文件头 ③；入口 `assert`）。
//   ★ 没有 `st` 参数（P1b）：寄存器现场就是 `cpu.r[]`，执行前后**不需要任何物化 / 回读**
//     （严格别名红线见 `liftRegsView` 的注记；夹具要镜像时自己做）。
// =====================================================================================
extern "C" std::uint32_t lift_clock_ms_direct(std::uint32_t import_index, std::uint32_t slot_ea,
                                              std::uint32_t regv, void* cpu);

// =====================================================================================
// ★ Peek direct（2026-11-30，通用 shim 第二例）：**绝对 IAT 槽**站点的 `PeekMessageA` 直呼。
//
//   参数与 `lift_shim_import` 逐字相同（同一张 `PeImage::imports` 下标表 / 同一个
//   `ShimRegistry`；`slot_ea` = 那个 IAT 槽的 guest EA）—— **没有 `regv`**：绝对槽站点的语义
//   就是"槽里是什么"，生成代码在 `call [槽]` 站点**不读槽**（B2′ 已如此）⇒ 多一个 `regv`
//   就是多一条 IR + 一条假闸门。
//
//   ★ 判据（与 `lift_shim_import` **共用同一个 `importGate`**；⛔ 不写第二套 dispatch）：
//       def / 槽一致 ⇒ gate.hit；失败 ⇒ **返回槽值**（与 `lift_shim_import` 逐位相同）。
//   ★ 命中但"不该快"（trace（仅 `LIFT_INSTRUMENT` 档）/ `fast` 降级 / `fn == nullptr` /
//     `LIFT_WATCH`）⇒ 返回 `def->stub_ea`，让 trampoline 的**既有** shim 分支执行
//     （`[aot-shim]` 行 / 后置段 / 停因分类一行不丢）；`peek_direct_slow` +1。
//   ★ 命中且快 ⇒ 执行**既有叶子** `liftPeekShimFast`（⛔ 不写第二套消息队列语义），返回 resume EA
//     （同一宿主帧继续）；`take_control` 时叶子返回 `cpu.eip`（≠ resume ⇒ 生成代码 `ret i32`）。
//   ★★ **硬点**：`liftPeekShimFast` 不看 `cpu.running`（trampoline 紧接着查）。`shimPeekMessageA`
//     的 `writeMsg` 写 guest 缓冲可能 fault（`running=false`）⇒ 本 helper **必须**
//     `return cpu.running ? ret : ::kLiftHalt`；少了这一行就是"在一次 guest fault 之后继续跑"。
//   ★ A/B 是**编译期**：`-DLIFT_SHIM_DIRECT=OFF` ⇒ 生成期不发 `@lift_peek_direct`，本 helper
//     不被调用。
//   ★ 前置条件：`cpu->windows != nullptr || !cpu->guest_thread_is_main`（文件头 ③；入口 `assert`）。
//   ★ 没有 `st` 参数（P1b）：寄存器现场就是 `cpu.r[]`，执行前后**不需要任何物化 / 回读**
//     （严格别名红线见 `liftRegsView` 的注记；夹具要镜像时自己做）。
// =====================================================================================
extern "C" std::uint32_t lift_peek_direct(std::uint32_t import_index, std::uint32_t slot_ea,
                                          void* cpu);

// ★ 运行期开关（**启动期写、运行期只读**）。
//   · 导入直呼闸门**没有**运行期开关了（记录项 6 收尾）：A/B 改**编译期**
//     `-DLIFT_SHIM_IMPORT=OFF`（`core/shim_fast.h` 的 `kShimImport`；OFF ⇒ `importGate` 编译期
//     当 miss，返回槽值 / `regv`）⇒ 两臂 IR 不同，要对比就重配 + 重建。
//     ⛔ 与 `lift-gen --no-shim-import`（**生成期**参数）不同层：那个决定发不发 `@lift_shim_import`。
//   · `liftAotShimTrace`：`LIFT_AOT_SHIM_TRACE` 的静态 bool 在 run 开头抄一份（helper 在
//     `runtime` 库，不能反向依赖 `aot_run.cpp` 的 static）⇒ trace 时 helper 返回 stub，
//     `[aot-shim]` 行照旧。★ direct 的 A/B 已改编译期（见上方两条 helper 的注记）。
namespace lift {

extern bool liftAotShimTrace;

// ★ 最长"无 trampoline 区间"的量法（设计 §5.2，**opt-in**；默认档 helper 只付一次 bool 判空）。
//   · `liftClockDirectGapOn`：`--profile` 或 `LIFT_CLOCK_DIRECT_GAP=1` 时由 `AotHost::run` 打开；
//   · `liftClockDirectLastInsns`：direct 命中时记 `cpu.insns`（宿主调用前已 flushTick ⇒ 精确）。
//     只记**区间内第一次**命中（非零不再覆盖）⇒ gap = 第一次 direct 到下一次块边界；
//   · trampoline 在块边界取差值、更新 max / samples，然后把 last 清 0。
//   ★ 一个区间里 `samples` 只 +1（不是每次 direct 都 +1）；`max_insns` 是最长的一段。
extern std::atomic<bool> liftClockDirectGapOn;
extern std::atomic<std::uint64_t> liftClockDirectLastInsns;
extern std::atomic<std::uint64_t> liftClockDirectMaxGapInsns;
extern std::atomic<std::uint64_t> liftClockDirectMaxGapCount;

// ★ 一次性读数（run 收口时打**一行**；⛔ 不周期打）。计数器**恒开**（缺省档也要有真读数）：
//   每次导入直呼多一次 relaxed `fetch_add`，相对 200+ ns 的调用链可忽略。
//   ⚠ 收窄后**没有** `fast` / `timers_max` / `timer_fires`：直呼不再执行 shim（也不再有定时器闸门），
//     那三个字段会恒 0 ⇒ 删掉（⛔ 不留"永远 0"的读数面，它会被误读成"快路径没走到"）。
struct ShimImportReadout {
    std::uint64_t generic = 0;      // 命中表且槽值 sane ⇒ 返回桩 EA，交回 trampoline 跑 shim
    std::uint64_t fallback = 0;     // 没命中 / 槽值被改写 / `LIFT_SHIM_IMPORT=OFF` ⇒ 返回**槽值**
                                    // ★ A：`lift_shim_reg` 的失败也记在这里（回退目标是 `regv`）
    // ★ ClockMs 叶子（`liftClockMsShimFast`）执行次数。2026-12-10 起 trampoline 的 M2′ 分支已删
    //   ⇒ 唯一调用方是 `lift_clock_ms_direct` ⇒ 与 `clock_direct` 同值（互为自证）。
    std::uint64_t clock_fast = 0;
    // ★ Peek 叶子（`liftPeekShimFast`）执行次数。M4 trampoline 分支已删 ⇒ 唯一调用方是
    //   `lift_peek_direct` ⇒ 与 `peek_direct` 同值。
    //   `call_count(PeekMessageA)` 与这一栏**两臂相同**（直呼补了 `shimNoteCall`），
    //   ⛔ 不要拿 `clock_fast` 判 Peek（它是另一个分类）。
    std::uint64_t peek_fast = 0;
    // ★ direct-clock（2026-11-30）：生成物 direct 站点**真的执行了快叶子**的次数。
    //   ⚠ 与 `clock_fast` **同值**（M2′ 删除后没有第二条执行路径）⇒ 两栏互为自证。
    //   ⛔ direct 命中**不再记 `generic`**（A 路径会记）⇒ A 的 `generic/clock_fast` 比值不可再用。
    std::uint64_t clock_direct = 0;
    // ★ gate 命中但**没执行快叶子**（trace（仅 `LIFT_INSTRUMENT` 档）/ `def->fast != ClockMs`）
    //   ⇒ 返回 `def->stub_ea` 交回 trampoline 的次数。⛔ 这不是 `fallback`：没有转 `lift_dyn`。
    std::uint64_t clock_direct_slow = 0;
    // ★ Peek direct（2026-11-30）：绝对槽 direct 站点**真的执行了** `liftPeekShimFast` 的次数。
    //   ⚠ 与 `peek_fast` **同值**（M4 删除后没有第二条执行路径）。
    //   ⛔ direct 命中**不再记 `generic`**（A 路径会记）。
    std::uint64_t peek_direct = 0;
    // ★ Peek direct 命中但没执行快叶子（trace（仅 `LIFT_INSTRUMENT` 档）/ fast 降级 / LIFT_WATCH）
    //   ⇒ 返回 `def->stub_ea` 交回 trampoline 的次数。⛔ 不是 `fallback`（没有转 `lift_dyn`）。
    std::uint64_t peek_direct_slow = 0;
};

ShimImportReadout shimImportReadout();

}  // namespace lift

namespace lift {
// 入口 = **resume EA**（复审裁决 1a）：`sub_436D00` 的两条 `call` 返回点 0x436D14 / 0x436D19
// 都在函数中段 ⇒ 一个 `.ll` 导出**一个**函数，函数体开头按 `%ea` 分派到对应入口块。
// ★ 2026-12-09（P1a）：入口 ABI **去掉 `%st` 参数**。生成物自己派生
//   `%st = getelementptr i8, ptr %cpu, i64 0`（= `cpu_.r[0]` 的别名），所有 `%st` use 逐字不变。
//   ★ 为什么这样更好：`%st` 现在是 `%cpu` 的**同基址常量偏移**（`%st+0..32` vs `%cpu+kInsns`），
//     LLVM 的 BasicAA 可以按偏移证明不 alias，不再需要假设两个独立 `ptr` 可能重叠。
//     ⚠ `getelementptr i8, ptr %cpu, i64 0` 在优化后会折叠成 `%cpu`（零偏移 i8 GEP 是恒等）⇒
//     "IR 文本里看得到 `%st = gep`"只在未优化 `.ll` 层成立；⛔ 不要改成非零偏移（会读错字段）。
//   ^cpu    X86*（`%st` 由它派生；**helper 也只用它** —— P1b 起 helper 不再收 `st`）
//   ^mem    guest EA 0 的宿主基址（`GuestMemory::host(0)`；4 GiB 预留后不搬迁）
//   ^ea     **resume EA**（本函数 = 0x436D00 / 0x436D14 / 0x436D19）
//   返回    下一个 guest EA；0xFFFFFFFF = 回 trampoline 的哨兵
//   ★ 测试夹具要 `LiftRegs` 镜像时走 `tests/lift_fn_call.h` 的 `callLifted(fn, regs, mem, ea, cpu)`
//     （先 `liftRegsToCpu`、调 `fn(&cpu, mem, ea)`、再 `liftCpuToRegs`）——那只是测试账本，
//     ⛔ 不是产品路径。
using LiftFn = std::uint32_t (*)(void* cpu, std::uint8_t* mem, std::uint32_t ea);

// ★ P2a / P2b 原型（单函数 D-ABI）的 host 边界 helper —— 只有 `--proto-dabi` 的生成物会调：
//   P2b v1 的 wrapper 用 `@lift_proto_host`（只设 thread-local `ProtoHost.cpu`，**0 次整块拷贝**）；
//   `@lift_proto_begin` / `@lift_proto_end` 是 P2a（v0b）的 268 B 双向同步，v1 生成物**不再调用**。
//   ⛔ 这不是生产 ABI：正式 P2 的 `@lift_enter` / `@lift_tick` / `HostCtx` 见设计 §3.7。
extern "C" void* lift_proto_host(void* cpu);                        // 设 `ProtoHost.cpu`（无拷贝）
extern "C" void* lift_proto_begin(void* cpu);                       // P2a：返回 `proto::ProtoHost*`（268 B in）
extern "C" void lift_proto_end(void* host);                         // P2a：canonical → cpu_（268 B out）
extern "C" void lift_tick_host(void* host, std::uint32_t n);        // 只 `cpu->insns += n`
extern "C" proto::GuestRet lift_entry_miss(void* host, std::uint32_t target, std::uint32_t kind);
// ★ P2b-2 小闭包：非 D→D 边界交给宿主一次普通派发（HANDOFF）；停机走 `lift_proto_stop`；
//   `lift_proto_d2d` 是 D→D 站点的观察计数（⛔ 不是产品税；closure 原型才调）。
// ★ P2b-3：`lift_proto_d2d_ok` = callee status 0 返回。
// ★ P2b-4：P2b-3 的 `lift_proto_call_old`（D↔old 桥）已被 `lift_proto_step` 取代 —— 桥只做
//   **一次派发**；五分类 IR adapter 已在 S5a 删除。★ S4b 复审 R6 更正：今天的承接者是
//   `emitProtoCallGuestSync`（③ 桩页 = `cs_cont_body2` 的 `in_stub_page` / `shim_stub`，
//   ⑤ 一步派发 = `cs_cont_step`）；④「回调活动 ⇒ 整帧交回宿主」已随 S5a 退役；
//   死回调泵已在 ⑥a 整段删除（⛔ 不再是"回调泵承接"）。⛔ 不在 C++ 复制。
extern "C" void lift_proto_stop(void* host, std::uint32_t ea, std::uint32_t kind);
extern "C" void lift_proto_d2d(void* host);
extern "C" void lift_proto_d2d_ok(void* host);
// ★ P2b-4：五分类 IR adapter 的 runtime 面（S5a 删掉 adapter 后，这几个仍被保留的生成物使用）。
//   五分类本身**曾**在生成的 IR 里；这里只提供"必须落到 C++"的动作 + 一个"走一步"的原语：
//     · `lift_proto_in_stub_page` —— `ShimRegistry` 的页内判据（`stubPage` / `stubSlots`，与 trampoline 同源）；
//                                   ★ 仍由 S4a 同步调用的 `cs_cont_stub` 分支调用。
//     · `lift_proto_shim_stub`   —— 在 `cpu_` 上跑**整条** shim（`::lift_shim`），
//                                  `canonical → cpu` / `cpu → canonical` **各 40 B**（`GuestRegs`；
//                                  ⛔ 本原型的 canonical 只有这 40 B 是活镜像 —— 268 B 会清掉 x87/XMM/fs·gs）；
//                                  ★ 仍由 S4a 同步调用的 `cs_cont_stub` 分支调用。
//     · `lift_proto_step` —— 一次 `lift_dyn` 步（40 B 同步）+ 目标查找。
//                                  `mode == 1`（嵌套 / 同步调用续接）：miss 返回 `kProtoNotDispatched`（⇒ 响亮停）。
//   ⛔ 这不是生产 ABI；正式 P2 的 `@in_stub_page` / `@shim_stub` / `@lift_dyn` 见 §3.7 / §4.2。
extern "C" std::uint32_t lift_proto_in_stub_page(void* host, std::uint32_t ea);
extern "C" std::uint32_t lift_proto_shim_stub(void* host, void* mem, std::uint32_t stub_ea);
// ★ P2b-5：rep 快路径的 D-ABI 版本（D 闭包签名没有 `%cpu` 形参；局部 `%cpu` 只在按需 prelude 后存在）—— canonical ↔ cpu 各 40 B，
//   闸门 / 执行仍是**唯一一份** `::lift_rep_bulk`；返回 true = 整段已搬完。
extern "C" bool lift_proto_rep_bulk(void* host, std::uint32_t ea, std::uint32_t kind, std::uint32_t size);
// ★ P2b-6：跨分量出口的真续接（`@lift_proto_step` mode 1 + 收口判定**都在 IR 里**；收口判据 =
//   target 的最后一条 `ret` 落到本函数的 `%ret_ea`）。⛔ 不是新语义：`@lift_proto_step` 就是
//   trampoline 对同一个 EA 的那一跳。
// ★ P2b-6：fault 冷块提交（`emitProtoStop` 的 fault 类停机在 `@lift_proto_stop` 之前调）：
//   `cpu → canonical` 40 B（当前现场）+ `fault_state_store` 计数。⛔ 正常路径不发；
//   ⛔ 不是 v14 的 `@guest_exception` / `@guest_exit_u`（那两条 = P4 + SEH，本轮不实现）。
extern "C" void lift_proto_fault_commit(void* host);
// ★ P2b-6 / M45：谓词 P 的 5 个 helper 的 **D-ABI 包装**（canonical ↔ cpu 40 B；instr hook 只读 0 B）。
//   ⛔ 不改本体（`lift_clock_ms_direct` / `lift_peek_direct` / `lift_host_hook` / `lift_instr_hook`）；
//   本原型的 canonical 只有 40 B 活镜像 ⇒ 仍是 40 B（⛔ 不是 v14 的 2×268 B）。
extern "C" std::uint32_t lift_proto_clock_ms_direct(void* host, std::uint32_t import_index,
                                                    std::uint32_t slot_ea, std::uint32_t regv);
extern "C" std::uint32_t lift_proto_peek_direct(void* host, std::uint32_t import_index,
                                                std::uint32_t slot_ea);
extern "C" void lift_proto_host_hook(void* host, std::uint32_t id);
extern "C" void lift_proto_instr_hook(void* host);
extern "C" std::uint32_t lift_proto_step(void* host, void* mem, std::uint32_t target, std::uint32_t mode);
// ★ AOT v13 / S1b（`REQ-01M9R2K5NYTBZAGJEP1G009TA1`）：`%ShimOut` 薄壳的**唯一** runtime 面。
//   IR 侧形状（生成期）：
//     `%ShimOut = type { i32 status, i32 next, i32×9(槽), i64 st0, <2 x i64> xmm0 }`
//       （0 = status / 1 = next / 2+s = canonical 的槽 s：EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS；
//        11 = st0 / 12 = xmm0；0/1 的次序由 `kShimOutStatus/kShimOutNext` 与 `offsetof` 断言双向钉住）
//     `@shim_p0_<slot>(ptr %host, ptr %mem, i32 %sp) -> %ShimOut`
//   `out` 指向 80 B 的 `%ShimOut` 槽（字段顺序 / 偏移见 `lift_abi.cpp` 的 `ShimOutRaw` 断言）。
//   语义：canonical → cpu 40 B → `invokeByIdOutcome` 四档 → cpu → canonical 40 B → 填 payload。
//   ★ S3a：9 槽**全部**带回 ⇒ 调用点是类型保证（⛔ 不是"这个槽恰好不写 ECX/EBX/…"的经验契约）。
extern "C" void lift_proto_shim_shell(void* host, std::uint32_t import_index, std::uint32_t slot_ea,
                                      std::uint32_t sp, void* out);
// ★ S4a：`@lift_call_guest_sync` 的**响亮停**（设计 §13.3.4）。生产者只有一处：
//   入口判据 `@lookup_entry(%callee).kind != 0`（callee 不是 D-ABI 入口，`cs_bad`）。
//   ⛔ 不静默退回 resume 风格；置停后 IR 返回 status 1（发起方按 Stop 上行）。
//   ★ S4b / ④（复审 R6 的"两处共用一句"）：HANDOFF 续接失败**不再**共用本消息 —— 那是
//     `lift_proto_sync_lost`（见下）。⛔ 不要把两件事再压回一句话。
extern "C" void lift_proto_sync_not_dabi(void* host, std::uint32_t callee);
// ★ S4b / ④：`@lift_call_guest_sync` 的 **HANDOFF 续接失败**（生产者 = 生成物的 `cs_lost` 三条边）。
//   `cause`：0 = 64 步预算耗尽；1 = 派发表 miss（`@lift_proto_step` 返回 `kProtoNotDispatched`）；
//   2 = 其它负数（非停机的负返回）。三条**不同**文案，每条点名 `%08X` EA；置停方式与
//   `lift_proto_sync_not_dabi` 同（Trap + stop_why + running=false，IR 返回 status 1）。
extern "C" void lift_proto_sync_lost(void* host, std::uint32_t ea, std::uint32_t cause);

// =====================================================================================
// ★ AOT v13 / S4a（`REQ-01M9R2K7WSF01NZ7FY34ZSXH1B`；设计 §13.3.4 / §13.7 的 S4）
//
//   **宿主 → guest 的同步调用**：shim（宿主 C++）在一个 guest 堆栈环境里把 callee 跑到
//   它**自己的 `ret`**，然后拿回返回值继续跑自己的宿主续延。它取代的是历史上的
//   "`GuestCallStack::start` + 续延哨兵 + resume"（那条路的退役是 S4b，⛔ 本段不删）。
//
//   IR 侧（生成期，`emitProtoSupport` / `emitProtoCallGuestSync`）：
//     `%GuestOut = type { i32 status, i32 next, i32×9(槽), i64 st0, <2 x i64> xmm0 }`（80 B）
//     `%GuestOut @lift_call_guest_sync(ptr %host, ptr %mem, i32 %callee, i32 %ret_sentinel,
//                                      i32 %argc, ptr %args)`
//       · 先 `@lookup_entry(%callee)`；`kind != 0` ⇒ `@lift_proto_sync_not_dabi(host, %callee)`
//         （**响亮停并点名 EA**）+ status 1（⛔ 不静默退回 resume 风格）。
//       · 然后把 `%argc` 个参数与 **桩页发号的哨兵**压到**当前 guest 栈**（`[esp]` = 哨兵），
//         真调 `@g_<callee>` thunk（`%ret_ea = 哨兵`）。status 0 = 那个 thunk 的 `ret`
//         真的从 `[esp]` 弹出了哨兵（**事实**，不是 §13.1 的"next == 哨兵"推断）。
//       · 9 槽从 canonical 带回（EAX/EDX/ESP/…）；`st0/xmm0` 由 C++ 边界从 `cpu` 现填
//         （S3b：本镜像没有 shim 用浮点通道返回；⛔ 不放宽 x87/SSE）。
//
//   ★ **C++ → IR 的接缝 = 链接期符号（复审 P0 修正，2026-12-14）**：
//     ON 生成物**定义** `lift_call_guest_sync`（+ 探针 `lift_call_guest_sync_present`），
//     C++ **直接调用**它（⛔ 不用 ctor + 函数指针 + 全局 hook —— 那条在接缝被丢时是**静默**
//     退回旧路，实验 C 的证据见 `.tmp/radical-aot/p35/review-s4.md` §3.1）。
//     OFF 构建 / 没有生成物的消费方（157 个测试 exe 都链 `aot.lib`）由 **弱符号 stub**
//     （`aot/lift_sync_stub.cpp`）链接占位；ON 生成物的强定义在链接期覆盖它（lld-link 实测）
//     ⇒ 缺接缝时 `lift_call_guest_sync_present()` 返回 0，`runApp` **启动即响亮停**
//     （`LIFT_AOT_HAS_PROTO_DABI` 门内；OFF 合法缺席）。
// =====================================================================================
namespace proto {

// `@lift_call_guest_sync` 的返回值（与 IR 的 `%GuestOut` / `%ShimOut` **逐字段同形**，80 B；
//   布局断言在 `lift_abi.cpp` 与 `aot/lift_sync_stub.cpp` 两侧）。
//   ★ 刻意**不带** default member initializer：`extern "C"` 函数的返回类型必须是 C 兼容的
//     aggregate（Clang 的 `-Wreturn-type-c-linkage` + 本仓 `-Werror`）。
struct alignas(16) GuestOut {
    std::uint32_t status;   // 字段 0（§3.3 的闭集合）
    std::uint32_t next;     // 字段 1
    std::uint32_t r[9];     // 字段 2..10 = canonical 的 9 槽（EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS）
    std::uint64_t st0;      // 字段 11（IR 恒 0；C++ 边界从 `cpu` 现填）
    alignas(16) std::uint64_t xmm0[2];  // 字段 12（同上）
};
static_assert(sizeof(GuestOut) == 80, "GuestOut 必须 80 B（与 IR 的 { i32×11, i64, <2 x i64> } 同形）");
static_assert(offsetof(GuestOut, status) == 0, "GuestOut.status 必须 +0");
static_assert(offsetof(GuestOut, next) == 4, "GuestOut.next 必须 +4");
static_assert(offsetof(GuestOut, r) == 8, "GuestOut.r 必须 +8");
static_assert(offsetof(GuestOut, st0) == 48, "GuestOut.st0 必须 +48");
static_assert(offsetof(GuestOut, xmm0) == 64, "GuestOut.xmm0 必须 +64");
static_assert(std::is_trivially_copyable_v<GuestOut>, "GuestOut 必须可平凡拷贝（跨 ABI）");

// ★ D→U 直接调用的**唯一** runtime helper（`emitProtoCallGuest` 发射）：
//   `@lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>, i32 target, i32 ret_ea) -> %GuestOut`
//   · 入向 canonical → cpu **36 B（r[8] + eflags）**：⛔ 不碰 `cpu.eip`（D 体入口不同步 canonical.eip，
//     且 OFF 的 in-frame U 调用也不改 eip ⇒ 与 OFF 现场一致）。
//   · `fn(&cpu, mem, target)` = 静态解析出的 `@lift_cc_<owner>`（U 体 / D 非 root 走 `pd_old`）；
//     **不查派发表**（`fn` 由生成期已知，`A′`）。
//   · 出向 cpu → canonical **40 B（含 callee 最终 eip）**；返回 `{status, next, 9 槽}`。
//   · 闭集合：`next == ret_ea` ⇒ `{0, ret_ea}`；**其余一切 next**（含 `kLiftHalt` / `kSehDispatchEa`）
//     ⇒ `{kProtoHandoff, next}`（由现有 D wrapper / trampoline 收口；⛔ 不返回 status 3）。
//   ⛔ 不查 `liftDynLookup`、⛔ 不检查 `cpu.running`、⛔ 不改 U 体 ABI / canonical 布局。
extern "C" GuestOut lift_call_guest(void* host, void* mem, lift::LiftFn fn, std::uint32_t target,
                                    std::uint32_t ret_ea);

// 同步调用的唯一实现（ON：生成物 `@lift_call_guest_sync`；OFF/测试：弱符号 stub）。
//   ⛔ 签名必须与 IR 逐字一致（`ptr, ptr, i32, i32, i32, ptr` → `%GuestOut`）。
extern "C" GuestOut lift_call_guest_sync(void* host, void* mem, std::uint32_t callee,
                                         std::uint32_t ret_sentinel, std::uint32_t argc,
                                         const std::uint32_t* args);
// 接缝探针：ON 生成物返回 1；弱符号 stub 返回 0。`runApp` 在 ON 构建里启动时硬检查它。
extern "C" std::int32_t lift_call_guest_sync_present(void);
// 本构建的同步调用原语是否真的在场（= 生成物定义了接缝）。
inline bool guestSyncAvailable() { return lift_call_guest_sync_present() == 1; }

// 一次同步调用的结局（§4.4 ④ 的四档 + BAIL；`Unavailable` = 本构建没有该原语）。
enum class GuestSyncKind : std::uint8_t {
    Unavailable = 0,  // 本构建没有生成物（OFF / 测试夹具）⇒ 发起方保持旧路
    Normal = 1,       // status 0：callee 真的 `ret` 到哨兵；`eax` 有效
    Stop = 2,         // status 1（`cpu.running` 已置 false）
    Seh = 3,          // status 3：`next` = `kSehDispatchEa`（调用点必须立即交给 SEH 泵）
                      //   ★ S4b / ⑤-1 → sync-SEH：同步帧**没有被注销**——整条同步链被 retain，
                      //   活到哨兵被派发（`shimGuestSyncReturn` 分类停）或 run reset；⛔ 不在
                      //   `seh_.busy()` 转 false 时 pop（`ContinueExecution` 后回调可能继续执行）。
    Redirect = 4,     // status 0x4000_0000：`next` = 下一个 EA（本帧放弃）
    Bail = 5,         // status 0x8000_0000|EA：`next` = 弹出的 `ret` 目标
};
struct GuestSyncResult {
    GuestSyncKind kind = GuestSyncKind::Unavailable;
    std::uint32_t next = 0;
    std::uint32_t eax = 0;
};

// 桩页发号的哨兵返回地址（懒登记 `lift!__guest_sync_return`，`addRuntime` 发号；
//   §12.8 第 2 条：⛔ 不写字面量）。哨兵被**派发** = 回调没有正常 `ret` / 栈被动过 ⇒ 那个
//   shim 的实现是响亮停。返回 0 + `*why` ⇒ 这台 cpu 没有可用桩页 / 注册表。
std::uint32_t guestSyncSentinel(X86& cpu, const char** why);

// 在当前 guest 栈上压 `args` + 哨兵，真调用 `@g_<callee>` thunk 到它自己的 `ret`。
//   `api` = 帧登记里的诊断名（字符串字面量）。`ret_sentinel` 必须来自 `guestSyncSentinel`。
//   status 0 ⇒ 9 槽（含 ESP = 入口值）已写回 `cpu`，`eax` = 返回值；发起方按 Normal 收口。
//   非 0 ⇒ **原样上行**（`kind` / `next`），⛔ 不吞。`Unavailable` ⇒ 发起方保持旧路。
//   ★ S4b / ⑤-1 → sync-SEH：status 3 ⇒ 9 槽（含 ESP）已回写 `cpu`，**整条同步链被 retain**
//     （`GuestCallStack`；含叠加的内层 sync 帧）；链活到哨兵被派发或 run reset；
GuestSyncResult callGuestSync(X86& cpu, const char* api, std::uint32_t callee,
                              std::uint32_t ret_sentinel, const std::uint32_t* args,
                              std::uint32_t argc);

}  // namespace proto


// ★ S7：`lift_dyn` 的派发表查找**唯一安装点**。运行期由执行臂 / 生成物夹具设成
//   `lift::aot::lookup`（见 `aot_dispatch.h`）。
//   ★ 为什么用函数指针而不是让 `lift_abi.cpp` 直接调 `aot::lookup`：`lift_abi.cpp` 属于
//     `emulator-lift-runtime`（**所有**测试 exe 都链它），而派发表在 `aot_dispatch.cpp`
//     （只有 AOT 臂 / 生成物夹具带）⇒ 直接依赖会给 ~100 个测试 exe 各加一个 undefined symbol。
//   ★ 缺省 `nullptr` = **未安装**：安装点是 `AotHost::run` 开头（无条件），启动期一次检查在
//     `AotWinmmRunner::prepare`；`lift_dyn` 运行期不再判空（见文件头的 ABI 前置条件 ②）。
//   ★ 解释器臂（`emulator-lift`）不装、也不需要：生成代码才用得到它。
using LiftDynLookup = LiftFn (*)(std::uint32_t ea);
extern LiftDynLookup liftDynLookup;

// ★ 2026-12-14：`lift_dyn` 的 **miss 目标**（`lift_dyn` 查到 `fn == nullptr` 时写一个 relaxed 值）。
//   `lift_dyn` 的 miss 契约就是"把目标 EA 原样交回 trampoline 裁决"（见本文件 `lift_dyn` 的声明段与
//   `lift_abi.cpp` 的实现），所以那个 EA 在派发环里的 `src` 应该记成 `lift_dyn`，而不是
//   "某个 lifted 块的 `next`"。0 = 没有待消费的标记（执行循环会把它清 0）。
//   ⚠ 这是**一次提示**、不是判据：音频 feeder 的第二上下文也会走 `lift_dyn`，
//     它写的标记可能让主循环的那一格 `src` 文字变成 `lift_dyn`（只影响诊断文字，⚠ 不改任何语义）。
extern std::atomic<std::uint32_t> liftDynPendingEa;

// ★ 2026-12-14（`AMAYUI_DISPATCH_RING`）：**"EA 不是可派发项"这一类响亮停**的一次性现场接缝。
//   与 `liftDynLookup` 同一条口径（缺省 nullptr ⇒ `lift_abi.cpp` 不直接依赖执行臂的 TU：
//   那会给 ~100 个测试 exe 各加一个 undefined symbol）。安装点 = `AotHost::run`（收口摘掉）。
//   调用点只有冷路径：`lift_proto_sync_lost(cause == 1)` / `lift_proto_sync_not_dabi`。
//   ⛔ 回调只读：⛔ 不改 `cpu`、⛔ 不改 `stop_why` / `stop_kind` / `running`、⛔ 不继续执行。
//   `why` = 停因名字（点名的来源）；`cpu` = 停点的 guest 状态（`AotHost::cpu_` 或 feeder 的副本）。
using DispatchDumpFn = void (*)(void* ctx, void* cpu, std::uint32_t ea, const char* why);
extern DispatchDumpFn liftDispatchDump;
extern void* liftDispatchDumpCtx;

// ★ 2026-12-14（`AMAYUI_DISPATCH_RING` · guest fault）：**guest fault 报告末尾**的同一个派发现场。
//   为什么单开一条而不是复用 `liftDispatchDump`：`guestFault` 跑在 SIGSEGV 处理器里
//   （`core/memory.h` 的 `FaultHook` 注释）⇒ 实现必须**只读 POD 快照 + fprintf**
//   （⛔ 不拿 `shims_` 锁 / ⛔ 不构造 `std::string`）；而 `liftDispatchDump` 是冷路径上的完整现场
//   （会 `byId` 取名字、枚举派发表邻项）。两条共享**同一组段落打印函数**（⛔ 不复制格式）。
//   安装点 = `AotHost::run`（收口摘掉）；调用点 = `core/fault_state.cpp` 的 `aotFaultHook`
//   （在 `printGuestFaultSite` **之后** ⇒ 追加在报告末尾）。
//   `fault_ea` / `fault_ea_known` = `fault ea` 行的同一个换算结果（safe-mode / 非平台路径 ⇒ known=false）。
//   ⛔ 回调只读：⛔ 不改 `cpu`、⛔ 不改任何停机字段、⛔ 不分配 / 不加锁。
using DispatchFaultDumpFn = void (*)(void* ctx, void* cpu, std::uint32_t fault_ea,
                                     bool fault_ea_known);
extern DispatchFaultDumpFn liftDispatchFaultDump;
extern void* liftDispatchFaultDumpCtx;

void liftRegsToCpu(const LiftRegs&, X86&);  // 逐字段 8 行 + eflags，⛔ 不用 memcpy/offsetof 当正确性依据
void liftCpuToRegs(const X86&, LiftRegs&);  // 同上
}  // namespace lift
