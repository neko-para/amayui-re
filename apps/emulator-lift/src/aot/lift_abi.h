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
//   · `lift_note_write`（SMC 失效）→ `lift::noteGuestWrite`（`x86.h:46` / `x86.cpp:263`），
//     与解释器 `X86::writeMem` 同一份语义；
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
//     ② `st != nullptr`（AOT 臂 = `liftRegsView(cpu_)` 的别名；夹具 / feeder = 真 `LiftRegs`）；
//     ③ `lift::liftDynLookup != nullptr`（`AotHost::run` 开头无条件安装，`aot_run.cpp:268`）。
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
//      `regv != slotv` / `fn == nullptr` / `cpu.clock == nullptr` / `regsAliasCpu` /
//      `take_control` / `kLiftHalt` / stop。
//   ★ `lift_intrinsic_memcpy_*` 的实现在 `lift_intrinsics.cpp`，**不在**本契约内
//      （它的 `st` 可以为空：`tests/lift_intrinsics.cpp` 明确传 `nullptr`）。
// =====================================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "core/x86.h"  // X86 的完整类型（`liftRegsView` 的内联定义需要它）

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
//     ⇒ **不形成任何指向 `X86` 的 `LiftRegs*`**，别名判据退化成两个 `void*` 的比较（无对象访问）。
//   ★ 非别名调用方（生成物夹具 / 音频 feeder）用的是自己的真 `LiftRegs` ⇒ 搬运路径逐字不变。
namespace lift {
inline void* liftRegsView(X86& c) { return static_cast<void*>(&c.r[0]); }
}  // namespace lift

// SMC 失效（转 x86.h 的 noteGuestWrite）；前置条件 `cpu != nullptr`（见文件头）。
extern "C" void lift_note_write(void* cpu, std::uint32_t ea, std::uint32_t n);

// ★ `rep movs*` / `rep stos*` 的**整段快路径**（AOT 臂的入口；闸门 = `runtime/rep_bulk.h` 的
//   `repBulkPlan`，**唯一真源**，这里一个字都不重写）。
//   ① 生成代码在 `rep` 站点发**一次**调用，`kind ∈ {movs, stos}`、`size` = 元素宽度（1/2/4）；
//   ② `true`  = 闸门放行 ⇒ ECX / ESI / EDI / guest 内存都已写好（EFLAGS 未动）⇒ **跳过逐元素 IR**；
//      `false` = 闸门拒绝 ⇒ 生成代码照旧跑逐元素 IR（那条路与改动前逐字节相同）。
//   ③ `st` 与 `lift_one` 同口径：AOT 臂 = `liftRegsView(cpu)`（别名 ⇒ 搬运跳过）；夹具 / feeder 是
//      真 `LiftRegs` ⇒ 调用前后整块物化 / 回读（否则会在过期寄存器上判、再把结果丢掉）。
//   ④ **不**改 `insns`（计数只由 `lift_tick` 负责；`rep` 在两条臂上都算**一条**，见 `lift_tick` 注）。
//   ⑤ 声明**无属性**（⛔ `argmemonly` / `readnone`）：它经由 `cpu->mem` 读写 guest 内存（两层指针），
//      与 `lift_one` / `lift_x87_sem` 同一条理由。
//   ⚠ 拒绝路径不写 guest 状态（`rep_bulk.h` 的 `repBulkTry` 契约）⇒ 生成代码在合并点之后读到的是
//      调用前的寄存器。但发射器仍选择"慢路径重新 `loadReg`"（见 `lift_gen_emit.cpp` 的 `emitString`）。
extern "C" bool lift_rep_bulk(void* cpu, void* st, std::uint32_t ea, std::uint32_t kind,
                              std::uint32_t size);
// `kind` 的闭集合（⛔ 不要用 `Op` 的枚举值：那是 runtime 内部编号，改了就会静默对不上）。
inline constexpr std::uint32_t kLiftRepMovs = 0;
inline constexpr std::uint32_t kLiftRepStos = 1;

// =====================================================================================
// ★ 构建期**库内建函数**（v1：静态 CRT 的 `_memcpy` @ 0x004E74B0；`aot/intrinsics.txt`）
//
// 形状 = 单元入口的**带闸门快路径 + 回退到原 lifted 函数体**（与 `lift_rep_bulk` 同一类，
// ⛔ 不是运行期 override）：
//   ① 生成代码在 `_memcpy` 的单元根入口把 `dst/[esp+4]`、`src/[esp+8]`、`n/[esp+12]` 读出来，
//      发**一次** `@lift_intrinsic_memcpy_gate(cpu, st, dst, src, n)`；
//   ② `true`  ⇒ 发 `@lift_intrinsic_memcpy_do(cpu, dst, src, n)`（宿主 `memmove`），
//      然后由 **IR** 写 `EAX = dst`、`resume = mem32[esp]`、`esp += 4`，`ret i32 %resume`；
//      `false` ⇒ `br` 到原函数的入口块（逐字节不变的原 lifted 函数体）。
//   ③ 闸门**只读**（不写任何 guest 状态）；`--no-intrinsics` 只让它返回 false（A/B 与诊断）。
//   ④ ⛔ ECX / EDX 的残留值**不拟合**：cdecl 调用者不依赖被调方留下的它们（显式裁决，见
//      `runtime/lift_intrinsics.h` 的头注）。`EBX/ESI/EDI/EBP` 不动；`ESP` 只 `+4`；`EFLAGS` 不碰。
// =====================================================================================
extern "C" bool lift_intrinsic_memcpy_gate(void* cpu, void* st, std::uint32_t dst,
                                           std::uint32_t src, std::uint32_t n);
extern "C" void lift_intrinsic_memcpy_do(void* cpu, std::uint32_t dst, std::uint32_t src,
                                         std::uint32_t n);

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
//   ★ `rep` 类按**1 条**算（与解释器同一口径：`execString` 在一条 `Insn` 里循环元素，
//     `machine.cpp` 的 `++cpu_.insns` 一条一次）。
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

// =====================================================================================
// ★ S7（D53）：**动态入口** `lift_dyn(cpu, st, ea)` —— 查派发表 + **尾调用**进目标，
//   ⛔ 不回宿主主循环。
//   生成代码只在"目标运行期才知道"的站点发它（间接 `jmp` / 间接 `call reg|mem`）：
//     · 间接 `jmp`：`%r = tail call i32 @lift_dyn(...)` + `ret i32 %r` ⇒ 真尾调用（LLVM 落成 jmp）；
//     · 间接 `call`：`%r = call i32 @lift_dyn(...)`（★ **普通 call**，⛔ 不是 `tail`：`%r` 要被
//       `emitCallReturnCheck` 的 `icmp` 使用 ⇒ 该点不在尾位置），`%r == resume EA` 才在本宿主帧里
//       继续（见 `lift_gen_emit.cpp` 的 `emitCallReturnCheck`：guest `ret` 弹的就是我们压的那一格
//       ⇒ 判据就是"返回 EA == resume"）。**进入目标**的那一跳仍由本函数内部的 `return fn(...)` 完成，
//       那一处才是真尾调用（见 .cpp 的 musttail 注记）。
//   ★ 返回 = 目标的返回值（= 下一个 guest EA）；目标不在派发表 ⇒ 响亮停并返回 `kLiftHalt`。
//   ★ 声明**无属性**（⛔ `argmemonly` / `noalias` / `readnone`）：它经由 `cpu->mem` 读写 guest
//     内存（"参数里**存的**指针"那一层），与 `lift_one` 同一条理由。
//   ★ 实现里最后一步必须是**尾调用**（`[[clang::musttail]]`，见 .cpp）：否则每个 `lift_dyn`
//     站点都多一个宿主栈帧 ⇒ 深递归会爆栈，"tail call 站点"这个读数也会失真。
extern "C" std::uint32_t lift_dyn(void* cpu, void* st, std::uint32_t ea);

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
//   ① `liftRegsToCpu(*st, cpu)`（8 GPR + eflags 物化；`cpu.eip = stub_ea`，与解释器 dispatcher
//      命中 shim 块时同一口径）—— 因为 `invoke` 第一条就读 `[esp]` 取返回地址、`ShimCall::u32`
//      全部基于 ESP；★ A′ 之后 `st == liftRegsView(cpu)`（AOT 臂）时这一步**跳过**（自拷贝）；
//   ② 用**桩 EA 反查 id**（块缓存里的 `installShim` 记录，与 dispatcher 同一个来源；缺块时回退
//      `ShimRegistry::idForStub`），再 `ShimRegistry::invokeById(id, cpu)` —— ⛔ 不要自己新建
//      `ShimCall`：invoke 自己读 `[esp]` 当返回地址、弹参、置 eip；
//   ③ `liftCpuToRegs(cpu, *st)`（**整块回读** —— `QueryPerformanceCounter` 会自己写 EDX）；
//   ④ 返回 `cpu.running ? cpu.eip : kLiftHalt`。
// 失败面：桩 EA 不在注册表 / id 失效 ⇒ 走 `trapUnimplemented`（响亮停机）⇒ 返回 `kLiftHalt`。
extern "C" std::uint32_t lift_shim(std::uint32_t stub_ea, void* st, void* cpu);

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
extern "C" std::uint32_t lift_shim_id(std::uint32_t id_plus_one, std::uint32_t stub_ea, void* st,
                                      void* cpu);

// =====================================================================================
// ★ B2′（2026-11-29）：生成期直呼导入 —— `call [IAT 槽]` 在**生成期**被认出来，站点发这一条
//   宿主调用（不再 `load 槽` + `lift_dyn(槽值)` + trampoline 一圈）。
//
//   参数：`import_index` = `PeImage::imports` 的下标（`ShimRegistry::bind()` 按同一顺序分槽）；
//         `slot_ea`      = 那个 IAT 槽的 guest EA（常量；判定顺序的第 ② 步要读**这个槽**）；
//         `st` / `cpu`   = 与 `lift_shim` 同口径（AOT 臂 `st == liftRegsView(cpu)`）。
//
//   ★ 返回值只有三种语义（判定顺序保证），IR 侧统一用**既有** `emitCallReturnCheck` 续接：
//     ① == 某个桩 EA               ⇒ 与今天 `lift_dyn` 未命中**同一个数** ⇒ trampoline 跑 shim；
//     ② == 槽里当前的值（原样）    ⇒ 与今天 `call [IAT]` 读槽 → `lift_dyn(槽值)` → 未命中原样返回
//        逐位相同（含 IAT 被 guest 改写这一情形）。
//
//   ★★ 2026-11-29 收窄（复审 S1-1）：本函数**完全不碰 `st`**（参数只为 ABI 一致性保留；`(void)st`）。
//     生产 AOT 的 `st` 是 `liftRegsView(cpu)`（别名），把它当 `LiftRegs&` 解引用是 `lift_abi.h:39-46`
//     明令禁止的严格别名 UB ⇒ 原先的 "ClockMs 自己执行完" 分支已整条删除；`timeGetTime` 全内联改挂在
//     trampoline 的 shim 分支（`runtime/shim_clock_fast.h`，驱动真 `X86`）。
//
//   ★ 锁：整条路径**不拿** shims 的 `recursive_mutex`。依据：`import_defs_` 在 `bind()` 之后不再改；
//     `def` 指向 `defs_`（`std::deque`，引用稳定）里已存在的元素；`fn/conv/argc/stub_ea/fast`
//     登记后不再改写；`called` / `call_count` 走 `shimNoteCall()`（`atomic_ref`）。
// =====================================================================================
extern "C" std::uint32_t lift_shim_import(std::uint32_t import_index, std::uint32_t slot_ea, void* st,
                                         void* cpu);

// =====================================================================================
// ★ A（2026-11-30）：寄存器来源的导入直呼 —— `mov r32, [IAT 槽]`（中间无写 r）之后的 `call r`
//   在**生成期**被 must 格认出来，站点发这一条宿主调用（多带 `regv`）。
//
//   参数：`import_index` / `slot_ea` / `st` / `cpu` 与 `lift_shim_import` 同口径（同一张
//         `PeImage::imports` 下标表、同一个 `ShimRegistry`）；
//         `regv` = `call r` 那条指令**寄存器里的值**（生成期读出来当参数；既是闸门输入，
//         也是失败时的回退目标）。
//
//   ★ 判据（与 `lift_shim_import` **共用同一个 gate**，只换回退值；⛔ 不写第二套 dispatch）：
//       def = byImportIndex(idx)                     失败 → 回退 `regv`
//       slotv = rd32(slot_ea)；slotv != def->stub_ea  失败 → 回退 `regv`
//       regv != slotv                                 失败 → 回退 `regv`
//       命中（`regv == slotv == def->stub_ea`）⇒ 返回 `def->stub_ea`（交回 trampoline 跑 shim）
//   ★ 失败的唯一回退 = `return lift_dyn(cpu, st, regv)`（今天 `call reg` 那条路；⛔ 不在这里
//     执行 shim、⛔ 不复制 dispatch）。静态分析只决定"候选"，语义由这个闸门兜住。
//   ★ 返回值要能区分"命中 stub"与"回退值恰好等于 stub" ⇒ 内部用 `hit` 标志，⛔ 不按值猜。
// =====================================================================================
extern "C" std::uint32_t lift_shim_reg(std::uint32_t import_index, std::uint32_t slot_ea,
                                       std::uint32_t regv, void* st, void* cpu);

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
//   ★ 命中但"不该快"（trace / `--no-clock-direct` / `--no-shim-clock-fast` / `clock == nullptr` /
//     `def->fast != ClockMs`）⇒ **返回 `def->stub_ea`**，让 trampoline 的**既有** shim 分支执行
//     （`[aot-shim]` 行 / `classifyShimStop` / `requireClock` 诊断一行不丢）。
//   ★ gate 失败（表没建 / idx 越界 / 运行期关档 / 槽漂移 / `regv` 漂移）⇒ **唯一**回退
//     `lift_dyn(cpu, st, regv)`，与 `lift_shim_reg` 逐位相同。
//   ★ 非别名调用方（测试夹具 / feeder）先 `st → cpu`，执行完 `cpu → st`；AOT 臂（`st ==
//     liftRegsView(cpu)`）两步都跳过（严格别名红线见 `liftRegsView` 的注记）。
// =====================================================================================
extern "C" std::uint32_t lift_clock_ms_direct(std::uint32_t import_index, std::uint32_t slot_ea,
                                              std::uint32_t regv, void* st, void* cpu);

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
//   ★ 命中但"不该快"（trace / `--no-shim-direct` / `--no-shim-peek-fast` / `windows==nullptr` /
//     `fast` 降级 / `LIFT_WATCH`）⇒ 返回 `def->stub_ea`，让 trampoline 的**既有** shim 分支执行
//     （`[aot-shim]` 行 / 后置段 / 停因分类一行不丢）；`peek_direct_slow` +1。
//   ★ 命中且快 ⇒ 执行**既有叶子** `liftPeekShimFast`（⛔ 不写第二套消息队列语义），返回 resume EA
//     （同一宿主帧继续）；`take_control` 时叶子返回 `cpu.eip`（≠ resume ⇒ 生成代码 `ret i32`）。
//   ★★ **硬点**：`liftPeekShimFast` 不看 `cpu.running`（trampoline 紧接着查）。`shimPeekMessageA`
//     的 `writeMsg` 写 guest 缓冲可能 fault（`running=false`）⇒ 本 helper **必须**
//     `return cpu.running ? ret : ::kLiftHalt`；少了这一行就是"在一次 guest fault 之后继续跑"。
//   ★ 非别名调用方（测试夹具 / feeder）先 `st → cpu`，执行完 `cpu → st`；AOT 臂
//     （`st == liftRegsView(cpu)`）两步都跳过（严格别名红线见 `liftRegsView` 的注记）。
// =====================================================================================
extern "C" std::uint32_t lift_peek_direct(std::uint32_t import_index, std::uint32_t slot_ea, void* st,
                                          void* cpu);

// ★ 运行期开关（**启动期写、运行期只读**）。
//   · `--no-shim-import` ⇒ `liftShimImportOff = true`：每条直呼都"返回槽值"（= 今天
//     `call [IAT]` → trampoline 的裁决面）⇒ 生成物不变、执行与今天等价（多一次空宿主调用）。
//   · `--no-shim-clock-fast` 由 `AotRunOptions::no_shim_clock_fast` 传给 **M2′**（派发循环的
//     shim 分支）；B2′ 直呼**没有**快路径（收窄后），所以这里不再有 `liftShimClockFast`。
namespace lift {

extern bool liftShimImportOff;

// ★ direct-clock（2026-11-30）的两个运行期开关（与 `liftShimImportOff` 同口径：启动期写、
//   运行期只读）：
//   · `liftClockDirectOff`：`--no-clock-direct`（同一二进制 A/B）或 `--no-shim-clock-fast`
//     （快叶子被关 ⇒ direct 也不该执行）⇒ gate 命中后返回 stub，走 trampoline 的 M2′ / 原路。
//   · `liftAotShimTrace`：`LIFT_AOT_SHIM_TRACE` 的静态 bool 在 run 开头抄一份（helper 在
//     `runtime` 库，不能反向依赖 `aot_run.cpp` 的 static）⇒ trace 时返回 stub，`[aot-shim]` 行照旧。
extern bool liftClockDirectOff;
extern bool liftAotShimTrace;
// ★ Peek direct（2026-11-30）的运行期开关：`--no-shim-direct`（同一二进制 A/B）或
//   `--no-shim-peek-fast`（快叶子被关 ⇒ direct 也没有意义）⇒ gate 命中后返回 stub，走 trampoline
//   的 M4 / 原路。与 `liftClockDirectOff` 同口径（启动期写、运行期只读，唯一写点在 `AotHost::run`）。
extern bool liftShimDirectOff;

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
    std::uint64_t fallback = 0;     // 没命中 / 槽值被改写 / `--no-shim-import` ⇒ 返回**槽值**
                                    // ★ A：`lift_shim_reg` 的失败也记在这里（回退目标是 `regv`）
    // ★ M2′（2026-11-29）：**trampoline 的 shim 分支**走 `ClockMs` 快路径的次数
    //   （`lift::liftClockMsShimFast`；`--no-shim-clock-fast` 关 ⇒ 恒 0）。
    //   ⚠ 这是"派发循环里的 `call reg` 站点"（`timeGetTime` 的热路径），与 B2′ 无关。
    std::uint64_t clock_fast = 0;
    // ★ M4（2026-11-30）：**trampoline 的 shim 分支**走 `PeekDirect` 直呼快路径的次数
    //   （`lift::liftPeekShimFast`；`--no-shim-peek-fast` 关 / 没进快路径 ⇒ 恒 0）。
    //   `call_count(PeekMessageA)` 与这一栏**两臂相同**（快路补了 `shimNoteCall`），
    //   ⛔ 不要拿 `clock_fast` 判 Peek（它是另一个分类）。
    std::uint64_t peek_fast = 0;
    // ★ direct-clock（2026-11-30）：生成物 direct 站点**真的执行了快叶子**的次数。
    //   ⚠ `clock_fast` = **所有** `liftClockMsShimFast` 执行次数（trampoline M2′ + direct），
    //     `clock_direct` 是它的**子集** ⇒ 两者**不可相加**；`clock_fast − clock_direct` = 仍从
    //     trampoline 走的 ClockMs 次数。
    //   ⛔ direct 命中**不再记 `generic`**（A 路径会记）⇒ A 的 `generic/clock_fast` 比值不可再用。
    std::uint64_t clock_direct = 0;
    // ★ gate 命中但**没执行快叶子**（trace / off / clock==null / `def->fast != ClockMs`）⇒ 返回
    //   `def->stub_ea` 交回 trampoline 的次数。⛔ 这不是 `fallback`：没有转 `lift_dyn`。
    std::uint64_t clock_direct_slow = 0;
    // ★ Peek direct（2026-11-30）：绝对槽 direct 站点**真的执行了** `liftPeekShimFast` 的次数。
    //   ⚠ `peek_fast` = **所有** `liftPeekShimFast` 执行次数（trampoline M4 + direct），
    //     `peek_direct` 是它的**子集** ⇒ 两者**不可相加**；`peek_fast − peek_direct` = 仍从
    //     trampoline 走的 Peek。⛔ direct 命中**不再记 `generic`**（A 路径会记）。
    std::uint64_t peek_direct = 0;
    // ★ Peek direct 命中但没执行快叶子（trace / off / windows==null / fast 降级 / LIFT_WATCH）
    //   ⇒ 返回 `def->stub_ea` 交回 trampoline 的次数。⛔ 不是 `fallback`（没有转 `lift_dyn`）。
    std::uint64_t peek_direct_slow = 0;
};

ShimImportReadout shimImportReadout();

}  // namespace lift

namespace lift {
// 入口 = **resume EA**（复审裁决 1a）：`sub_436D00` 的两条 `call` 返回点 0x436D14 / 0x436D19
// 都在函数中段 ⇒ 一个 `.ll` 导出**一个**函数，函数体开头按 `%ea` 分派到对应入口块。
//   ^st     void*（AOT 臂 = `liftRegsView(cpu_)`，即 `cpu_.r[0]` 的别名；夹具 / feeder = 真
//           `LiftRegs`。**不产生指向 `X86` 的 `LiftRegs*`** ⇒ 无严格别名 UB）
//   ^mem    guest EA 0 的宿主基址（`GuestMemory::host(0)`；4 GiB 预留后不搬迁）
//   ^resume 下一个 guest EA（本函数 = 0x436D00 / 0x436D14 / 0x436D19）
//   ^cpu    只给 lift_note_write 用
//   返回    下一个 guest EA；0xFFFFFFFF = 回 trampoline 的哨兵
using LiftFn = std::uint32_t (*)(void*, std::uint8_t*, std::uint32_t, void*);

// ★ S7：`lift_dyn` 的派发表查找**唯一安装点**。运行期由执行臂 / 生成物夹具设成
//   `lift::aot::lookup`（见 `aot_dispatch.h`）。
//   ★ 为什么用函数指针而不是让 `lift_abi.cpp` 直接调 `aot::lookup`：`lift_abi.cpp` 属于
//     `emulator-lift-runtime`（**所有**测试 exe 都链它），而派发表在 `aot_dispatch.cpp`
//     （只有 AOT 臂 / 生成物夹具带）⇒ 直接依赖会给 ~100 个测试 exe 各加一个 undefined symbol。
//   ★ 缺省 `nullptr` = **未安装**：安装点是 `AotHost::run` 开头（无条件），启动期一次检查在
//     `AotWinmmRunner::prepare`；`lift_dyn` 运行期不再判空（见文件头的 ABI 前置条件 ③）。
//   ★ 解释器臂（`emulator-lift`）不装、也不需要：生成代码才用得到它。
using LiftDynLookup = LiftFn (*)(std::uint32_t ea);
extern LiftDynLookup liftDynLookup;

void liftRegsToCpu(const LiftRegs&, X86&);  // 逐字段 8 行 + eflags，⛔ 不用 memcpy/offsetof 当正确性依据
void liftCpuToRegs(const X86&, LiftRegs&);  // 同上
}  // namespace lift
