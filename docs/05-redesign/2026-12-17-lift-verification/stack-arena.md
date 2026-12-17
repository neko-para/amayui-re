# stack-arena — 栈机制（宿主 RSP / 4G arena）平台可行性核实报告（2026-12-17）

> 范围：`docs/05-redesign/2026-12-17-lift-technical-plan.md` §1.3、§3.1 第 3 项；
> `docs/05-redesign/2026-12-17-lift-plan-audit.md` §3.1、§4、§5.1 第 4 点、§5.2 第 4 项、§5.3 第 1 项。
> 环境：macOS 26.3.1 / arm64（Apple M3 Pro），页面大小 16384；**没有 win64 / wine 运行环境**。
> 本报告同时把 **win x64** 与 **macOS arm64** 当作两个独立平台核实；任何一端的结果都不冒充另一端。
> 标签：`[已核·代码]` 本次读代码；`[已核·本机实测]` 本机实际编译/运行；`[已核·公开文档]` 本次读到的微软/公开文档；
> `[已核·第三方]` 本次读到的第三方实现/报告；`[已核·审计附件]` 审计附件里的记录、本次未复跑；`[推断]` 由已核事实推出；
> `[待核]` 没有核到、必须实验或别的设备确认。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| 仓库里是否已有“宿主 RSP 切进 4G arena”的实现/实验？ | **否**（[已核·代码]）。现有 lift/AOT 的栈都是 **guest 模拟栈**：guest ESP/EBP 在 guest 内存里，host 栈仍是 OS 栈。 | `setupProcessStructures()`（`apps/emulator-lift/src/core/image.cpp`）只提交 guest 栈并写 guest TEB；`AotHost::prepare()` 只设 `cpu_.esp()`/`cpu_.fs_base`；`AudioEngine::setupFeederContext()` 有真 host 线程，但 feeder guest 栈仍是 guest 内存。审计附件原型报告明写“宿主栈保持 OS 栈”“未做宿主 RSP 切进 arena 实验”。 |
| macOS arm64 能否拿到 4G 对齐的 4 GB arena？ | **能，但基址不能硬编码**（[已核·本机实测]）：`mmap` 固定 `0x100000000` 失败（ENOMEM），`0x200000000` 失败（EACCES），`0x300000000`、`0x400000000` 成功且 4G 对齐。 | 2026-12-17 `./probe_mmap2`（见 §3）；macOS 页大小 16384。 |
| macOS arm64 能否把宿主 SP 切进 arena 执行 C++ 代码？ | **能（同栈子集）**（[已核·本机实测]）：手动 SP 切换、256 KiB 大帧（编译期 `___chkstk_darwin`）、17 层 C++ throw/catch + 析构、host shim 回调、4 个 pthread 各自自定义栈，**30 checks / 0 failures**。 | `./arena_stack_test`（`arena_stack_test.out`，2026-12-17）；§1.3。 |
| macOS arm64 的 guard / 栈溢出行为？ | 自定义 arena 栈 **不会自动增长**（[已核·本机实测]）；直接访问 guard 页得到 **SIGBUS(10)**（不是 SIGSEGV(11)）；只提交顶部、大帧探到未提交页也得到 SIGBUS。 | `arena_stack_test.out`：`guard page access sig=10`、`partial-stack large frame sig=10 fault_addr=0x3057dffc0`。 |
| macOS arm64 的异常能否跨“手动栈切换”传播？ | **不能**（[已核·本机实测]）：在 switch 外层 catch，结果是 `libc++abi: terminating due to uncaught exception`，退出 134。 | `./cross_switch_test`（`cross_switch_test.out`，2026-12-17）；§1.3。 |
| win64 的 TEB 约束是什么？ | **高风险、必须 win64 实测**（[推断]/[待核]）：Wine 的 x64 实现显示异常 dispatch 会检查 TEB `StackBase/StackLimit`（Windows 实际行为待测）；`__chkstk` 依赖 `StackLimit` 不变式；Win8.1+ 会检查非 app 栈；此外还有 **`DeallocationStack`（GS:[0x1478]）**。 | 微软 x64 EH/线程栈文档；Wine `call_stack_handlers`；DynamoRIO Win8.1 commit；OpenJDK/V8；V8 `platform-win32.cc`；StackOverflow 回答。见 §1.2。 |
| win64 能不能依赖“系统自动增长 arena 栈”？ | **不应假设**（[推断]）：自动 commit/guard 是系统创建的 thread/fiber 栈机制；手动 `VirtualAlloc` 栈不是 system stack；`PAGE_GUARD` 只是 one-shot 异常、不自动 commit。 | 微软 Thread Stack Size / Creating Guard Pages / `GetCurrentThreadStackLimits`；macOS 实测；StackOverflow 自定义栈回答。见 §1.2.4。 |
| win64 的 4G 对齐 arena 分配？ | 审计附件记录 `VirtualAlloc(0x100000000, 4GB, MEM_RESERVE)` 成功（[已核·审计附件]，**本次未复跑**）；Windows 另有 `VirtualAlloc2` + `MEM_ADDRESS_REQUIREMENTS.Alignment`。基址可移植性需 win64 当前机复测。 | 审计附件 `prototype/system-lib/REPORT.md`；[VirtualAlloc2 文档](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2)；macOS 实测 `0x100000000` 不可用。 |
| win64 的每线程栈 / host 回调？ | **需实验**（[待核]）：`CreateThread` 不能指定栈基址/4G 对齐；需要线程入口 wrapper 手动切 SP 和 TEB，或 fiber（但 fiber 不提供 arena 内指定基址）；回调若跨栈切换，C++ 异常不能透明传播。 | `CreateThread`/Stack Size、Fibers、`SetThreadStackGuarantee` 文档；StackOverflow 回答；macOS 实测（同栈回调可、跨 switch 不可）。 |
| 审计 §3.1 / §5.2 是否仍成立？ | 方向仍成立：**优先 host 栈在 arena；结论出来前不决定 fallback 范围**。macOS 结果支持“同栈子集”，但 win64 未测，**不能据此关闭 §5.2 的栈机制项**；本报告只给实验矩阵和子情形，不决定 fallback。 | 审计 §3.1/§5.2/§5.3；本报告 §1.4。 |
| 与审计明显不一致/缺项？ | ① 审计只列 TEB `StackBase/Limit`，**漏了 `DeallocationStack`**（及 `GetCurrentThreadStackLimits`/`SetThreadStackGuarantee` 的行为）；② “win64 优先 / 宿主 x64”的措辞与 2026-12-17 用户更正“win x64 与 macOS arm64 同等重要”不一致；③ 当前仓库的 guest TEB 是 32 位偏移（+0x04/+0x08），**不能直接用于 x64 宿主 TEB**（+0x08/+0x10）；④ macOS 上 `0x100000000` 不可用，win64 原型基址不能照搬。 | 见 §1.5、§1.2；`context.md` 的平台口径更正；`image.cpp`/V8/StackOverflow。 |

---

## 1. 逐项核实

### 1.1 仓库现状：guest 栈 / host 栈 / TEB 到底在哪设（[已核·代码]）

#### 1.1.1 guest 栈是 guest 内存里的模拟栈，不是 host RSP

- `GuestLayout`（`apps/emulator-lift/src/core/image.h`）定义：
  - `stack_top = 0x00130000`、`stack_size = 0x00100000`、`stack_guard = 0x00001000`
  - `teb_ea = 0x7FFD0000`、`peb_ea`、`tls_array_ea`
  - 还有 feeder / winmm 的 `feeder_teb`、`feeder_stack_top/size`、`winmm_teb`、`winmm_stack_top/size`
  - 这些是**guest 地址空间**的布局模型（注释写明“真机参考/模型选择”），不是宿主虚拟地址。
- `setupProcessStructures()`（`apps/emulator-lift/src/core/image.cpp`）：
  - `mem.commitZeroed(out->stack_bottom, layout.stack_size, RegionKind::Stack, "guest-stack")`；
  - 在 `out->stack_bottom - layout.stack_guard` 标注 `RegionKind::StackGuard`；
  - 写 guest TEB：`mem.wr32(layout.teb_ea + 0x04, layout.stack_top)`（StackBase）、`+0x08`（StackLimit）、`+0x18`（Self）、`+0x24`（UniqueThread）、`+0x2C`（TLS 数组）、`+0x30`（PEB）。
  - **注意：+0x04/+0x08 是 x86 guest TEB 偏移**，不是宿主 Windows x64 TEB 的偏移（见 §1.2.1）。
- `AotHost::prepare()`（`apps/emulator-lift/src/aot/aot_host.cpp`）：
  - `cpu_.fs_base = setup_.teb;`
  - `cpu_.esp() = setup_.stack_top - 4u;`
  - `mem_.wr32(cpu_.esp(), 0xFFFFFFFFu);`
  - 这里的 `cpu_` 是 guest `X86` 上下文；`esp()` 是 guest 栈指针，不是宿主 RSP。`X86::fs_base`（`src/core/x86.h`）也是**guest 模拟段基址**，`fs:` 访问走 guest TEB，不是宿主 `fs`/`gs`。
- 现有 AOT 的 host 栈在 OS 栈上：`docs/03-emulator/aot-host-depth-guard.md`（2026-12-10 win32）记录 `host-depth: max=1472 B limit=1048576 B`，`src/core/host_depth.h` 的 `HostCallDepth` 由 `lift_tick` 探测；这是旧 AOT 的宿主 C 栈深度守卫，说明旧实现确实用 OS 栈，且没有把 RSP 指向 arena。
- **本树没有 `src/core/machine.cpp`**（解释器已退役；`find apps/emulator-lift/src -name machine.cpp` 无命中）。用户 prompt 里提到的 `machine.cpp` 在当前树不存在；宿主 AOT 路径的对应位置是 `AotHost::prepare()`，`Machine::prepare` 只作为注释/旧 AOT 口径出现。

#### 1.1.2 真 host 线程存在，但 guest 栈仍是 guest 模拟栈

- `AudioEngine::setupFeederContext()`（`src/host/audio.cpp`）：
  - 提交 feeder 的 guest 栈：`mem_->commitZeroed(audio_stack_top_ - feeder_stack_size_, feeder_stack_size_, RegionKind::Stack, ...)`；
  - 写 feeder TEB：`audio_stack_top_`（StackBase）、`audio_stack_top_ - feeder_stack_size_`（StackLimit）、Self、UniqueThread；`audio_cpu_.fs_base = feeder_teb`；
  - `audio_cpu_.esp() = audio_stack_top_ - 8u`（`audio.cpp`，feeder 入口）；
  - `feeder_thread_ = std::thread(&AudioEngine::feederThreadMain, this)`（`audio.cpp:1621`，行号仅提示；稳定锚是 `AudioEngine::feederThreadMain`）；`mix_thread_ = std::thread(&AudioEngine::mixLoop, this)`。
  - 结论：feeder 是**真宿主线程**，但它执行 guest 代码时用的是 guest 模拟 ESP/栈；**宿主 RSP 仍是 OS 线程栈**。
- `WinmmContext::prepare()`（`src/win32-obj/winmm_context.cpp`）：
  - `stack_top_ = layout.winmm_stack_top`、`stack_size_ = layout.winmm_stack_size`；提交 `[stack_bottom, stack_top)`；
  - 写 winmm TEB：`kTebStackBaseOff=0x04`、`kTebStackLimitOff=0x08`；`winmm_cpu_.fs_base = winmm_teb_`；`winmm_cpu_.esp() = stack_top_ - 4u`；
  - 该文件没有 `std::thread` 命中；这是第二个 guest 上下文（有自己的 guest 栈/TEB），不是“宿主 RSP 指向 arena”的实现。
- `apps/emulator-lift/docs/thread-model-feasibility.md`（2026-12-03）是旧设计评估：真 host 线程只有音频相关路径，通用 guest `CreateThread` 仍是伪线程；它列出的每线程 guest 栈/TEB/TLS/每线程 `fs_base` 需求是**旧设计缺口**，不是新方案 host 栈机制的实现证据。该文档末尾也标注通用真线程/TSO 尚未实施。

#### 1.1.3 现有原型/审计没有做过 host RSP→arena 实验

- `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/system-lib/REPORT.md`：
  - §4 表：“宿主栈/物化 | 宿主栈保持 OS 栈；`BumpAllocator` 区分 scoped 物化区与 EH 对象区；`&local` 由显式 slot 产生 handle”；
  - §5 输出：`== 7. host stack stays OS stack; explicit arena materialization ==`；
  - 同文件：“未做‘宿主 RSP 切进 arena’实验（任务可选）；原型默认并验证了‘宿主栈留在 OS 栈 + 显式物化’。”
- `prototype/threads-dynamic/REPORT.md` §3.1：4G arena 内每个 guest 线程有 64 KB guest stack，`std::thread` 创建真 host 线程，但宿主栈仍是 OS 栈；没有 host RSP 切换。
- `docs/05-redesign/2026-12-17-lift-plan-audit.md` §4 明确：“‘宿主 RSP 切进 arena’未实验；本轮原型按 OS 栈 + 显式物化做，但这不是最终推荐（见 §3.1）；该实验已列为下一步优先项。”
- `review-r1-plan.md` F5 曾建议**不要**把 host 栈放进 arena（改为显式物化）；随后用户 2026-12-17 意见把方向改为**优先 host 栈在 arena**（审计 §3.1/§5.1 第 4 点）。这是“旧评审建议 vs 新裁决”的差异，不是实现事实。

**判断**：新方案的“host RSP 位于 4G arena”是一个**尚未实现的新机制**。现有代码只有 guest 模拟栈；现有原型只有 OS 栈 + 显式物化。不能把现有 `GuestLayout::stack_*`/TEB 写入当成 host 栈机制的证据。

---

### 1.2 Windows x64 机制逐条（公开文档 / 第三方 / 推断 / 待核分开）

#### 1.2.1 Windows x64 TEB 的栈字段与偏移（[已核·公开文档]/[已核·第三方]）

- x64 的 TEB 通过 **GS** 访问；TEB 开头是 `NT_TIB`，用户态 64 位偏移是：
  - `StackBase` = **+0x08**（线程栈高地址），
  - `StackLimit` = **+0x10**（当前已提交栈的低地址），
  - 32 位 TEB 则是 +0x04 / +0x08。
  - 来源：[Microsoft archive: StackBase and StackLimit offsets](https://learn.microsoft.com/de-de/archive/blogs/andrew_richards/stackbase-and-stacklimit-offsets)（文中 `dt nt!_TEB NtTib.Stack*`：64bit +0x008 / +0x010，32bit +0x004 / +0x008）。
- 第三个字段 **`DeallocationStack`**（TEB +0x1478 on x64，未公开文档化）是整块栈预留虚拟内存的最低地址；V8 的 `platform-win32.cc` 用它取“reserved stack limit”，并注明 `StackLimit` 是“committed so far”的动态值、`DeallocationStack` 是绝对预留下界、偏移 0x1478 长期以来稳定但无公开符号；StackOverflow 回答也说 Windows fiber 会设置它，不设置它会在“栈应该增长时”偶发 `PAGE_GUARD` violation。
  - 来源：[V8 `platform-win32.cc`（commit 19ace7c…）](https://chromium.googlesource.com/v8/v8/+/19ace7c05db2ccce9a169564f64e4be8b7f68c75)；[StackOverflow: Replacing the call-stack of an application](https://stackoverflow.com/questions/77895587/replacing-the-call-stack-of-an-application)（答案 77896688）。
- `GetCurrentThreadStackLimits()` 返回的是**系统为该线程创建的栈**边界（LowLimit/HighLimit）；文档备注说“用户态代码可能在系统创建线程时分配的区域之外的栈内存中执行；调用者可以用它检查当前 SP 是否在所返回的范围内”。
  - 来源：[GetCurrentThreadStackLimits](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getcurrentthreadstacklimits)。
- **对方案的含意**：
  - 当前仓库 `image.cpp` 的 guest TEB 偏移（+0x04/+0x08）是 x86 guest 的；host x64 要把 `StackBase/StackLimit` 写到 **+0x08/+0x10**（GS 基址的 TEB），不能照抄。
  - 只写 StackBase/StackLimit 可能不是全部：`DeallocationStack` 在自定义栈/guard 语义里需要专门实验（见 §1.4 的 W9/W10）。[推断]/[待核]
  - 切到 arena 栈后在返回 OS 栈前必须恢复这些字段；每个 host 线程各自一份。

#### 1.2.2 异常 dispatch / 展开是否依赖 TEB（[已核·公开文档]/[已核·第三方]/[推断]/[待核]）

- 公开文档描述 x64 异常为**表驱动**：每个非叶函数有 `RUNTIME_FUNCTION`（`.pdata`）指向 `UNWIND_INFO`（`.xdata`），unwind codes 记录 prologue 对 RSP/非易失寄存器的效果；`RtlVirtualUnwind`/异常 dispatch 按当前 RIP 查函数表，用 context 的 RSP 恢复返回地址和寄存器；C++ EH 通过语言相关 handler（如 `__CxxFrameHandler3`）实现。文档描述中没有 TEB 栈界作为 `RtlVirtualUnwind` 的输入。
  - 来源：[x64 exception handling](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64?view=msvc-170)；[x64 stack usage](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170)。
  - 我们对 Windows 目标的编译也确认 host C++ 编译器生成表驱动元数据：`eh_win64.s` 中 `eh_probe` 有 `.seh_proc`、`.seh_handler __CxxFrameHandler3, @unwind, @except`、`.seh_stackalloc`、`.seh_setframe`；`.xdata` 中有 handler map/CTA。命令见 §3。这证明“宿主编译器会为生成函数生成展开信息”这一前提在工具链层面成立。
- 但异常 **dispatch** 在 Wine 的 x64 实现里有明确的 TEB 栈界检查：
  - `call_stack_handlers()`（Wine 旧版 `dlls/ntdll/signal_x86_64.c`）：
    ```
    if ((dispatch.EstablisherFrame & 7) ||
        dispatch.EstablisherFrame < (ULONG64)NtCurrentTeb()->Tib.StackLimit ||
        dispatch.EstablisherFrame > (ULONG64)NtCurrentTeb()->Tib.StackBase) {
        rec->ExceptionFlags |= EH_STACK_INVALID;
        break;
    }
    ```
    同一文件 `dispatch_exception()` 也有同样的检查。
  - 来源：[Wine x64 signal source（18ae 某个旧提交）](https://raw.githubusercontent.com/wine-mirror/wine/c02b63fb60458ec750e5991a7491235861c40061/dlls/ntdll/signal_x86_64.c)。
  - [推断]：如果 host RSP 在 arena 但 TEB 的 StackBase/StackLimit 仍指向 OS 栈，`EstablisherFrame` 落在 arena 时会触发 `EH_STACK_INVALID`，C++/SEH handler 可能不被调用。**这是 win64 实验要正面验证的点。**
- DynamoRIO 的 Win8.1 代码变更也写明：“The latest Win8.1 now thwarts use of non-app stacks when a fault comes in. We thus have to swap the TEB stack fields on every context switch.” 并说明 x64 必须交换 `TEB.StackLimit`，Win8.1 还要求交换 `StackBase`。
  - 来源：[DynamoRIO commit 019b8a5d](https://github.com/DynamoRIO/dynamorio/commit/019b8a5d2f2b4003e101adbceaf9cbb6607603e8)；后续 [commit 37921b89](https://github.com/DynamoRIO/dynamorio/commit/37921b89646600955f42f52db2164eddcde1fc0a) 调整 `StackLimit` 交换策略。
  - [推断]：Windows 对“当前栈必须与 TEB 栈界一致”的假设在 Win8.1+ 更严格，不能用冷门旧系统行为外推。
- [待核]：实际 Windows 的 `RtlVirtualUnwind`/`RtlUnwindEx`/`RtlDispatchException` 是否也有文档外的栈界检查、对 `DeallocationStack` 的使用细节、以及不同 Windows 版本的差异，必须在 win64 上实测（见 §1.4 W4/W6/W10）。
- **跨栈切换的异常**（不是在 arena 内 catch，而是从 arena 栈 throw 到 switch 外层的 OS 栈 catch）：公开 x64 unwind 模型只能按 prologue 的固定偏移重建 RSP；没有“从内存恢复被保存的旧 RSP”的通用 unwind code。StackOverflow 回答也明确：不能把旧栈的帧指针寄存器当作普通帧指针用，否则 unwind handler 会混乱；并说“不会得到切换前的调用栈，这与 WinAPI SwitchFiber 一致”，需要在自定义的 Rtl exception handler 里手动恢复栈。本机 macOS 实验也直接观察到跨手动 switch 的异常 abort（§1.3.4）。
  - [推断]：win64 上若在 host→guest 的栈切换点外面 catch 异常，不能依赖宿主标准 unwinder 自动穿过 switch；设计必须让异常在 arena 栈内被处理，或实现显式的异常桥（且要恢复 TEB/栈）。[待核] 具体行为需 win64 负面对照验证。

#### 1.2.3 `__chkstk` / 栈探测 / guard（[已核·公开文档]/[已核·第三方]/[推断]/[待核]）

- 微软文档：`__chkstk` 是 C 编译器 helper；x86 帧超过 4K 时调用，**x64 是 8K**；从 `kernelbase.dll` 导出。
  - 来源：[__chkstk Routine](https://learn.microsoft.com/en-us/windows/win32/devnotes/-win32-__chkstk)。
- 我们对 Windows 目标的编译（`probe_win64.s`）显示 256 KiB 帧的函数序言确实：
  ```
  movl $262184, %eax
  callq __chkstk
  subq %rax, %rsp
  .seh_stackalloc 262184
  ```
  （命令/日期见 §3）。所以“大帧触发 `__chkstk`”在工具链层面前提成立。
- 第三方证据说明 `__chkstk` 与 TEB `StackLimit` 的耦合：
  - OpenJDK RFR 8394484：HotSpot 用 `VirtualAlloc(MEM_COMMIT)` 提交栈页但**不更新 TEB StackLimit**，会让 SP 低于 StackLimit，破坏 `__chkstk()` 期望的不变式；修复是逐页 touch 并更新 StackLimit。
    - [OpenJDK build-dev thread](https://mail.openjdk.org/archives/list/build-dev@openjdk.org/thread/3YNXUW247GLMW6ZCOFUEGDGHNWIYT347/)
  - V8 commit 19ace7c：“Returning to the central stack then restored a stale pre-growth StackLimit, causing Windows `__chkstk` to probe and zero live caller frames across already-committed stack pages.”
    - [V8 commit](https://chromium.googlesource.com/v8/v8/+/19ace7c05db2ccce9a169564f64e4be8b7f68c75)
  - [推断]：`__chkstk`（至少在这些实现/系统中）使用或依赖 TEB.StackLimit 来界定“要探到哪”；如果 arena 栈的 StackLimit 不是实际已提交栈底，可能探到旧/错误范围，造成写坏调用者帧或异常。**win64 W3/W10 要验证。**
- macOS 的对应物是 `___chkstk_darwin`（我们 `probe_macos_arm64.s` 中 256 KiB 帧序言调用），它没有 TEB 概念；macOS 实测在预提交 arena 栈上可正常运行（§1.3）。不能把 macOS 的 `___chkstk_darwin` 行为当作 Windows `__chkstk` 的 TEB 依赖证据。
- Guard/自动增长见 §1.2.4；`__chkstk` 的“试探”与 guard 的“系统自动 commit”是两件事，不能混同。

#### 1.2.4 Guard page / 栈自动增长 / 溢出（[已核·公开文档]/[已核·第三方]/[推断]/[待核]）

- 微软 Thread Stack Size 文档：每个 thread/fiber 有自己的栈（reserved + initially committed）；系统在需要时从 reserved 中提交更多页，直到栈到达 reserved size 减一页（一页作为 guard page 防止栈溢出）；也可用 `CreateThread`/`CreateFiberEx` 参数调整 commit/reserve；`SetThreadStackGuarantee` 设置栈溢出异常期间保留的最小栈。
  - 来源：[Thread Stack Size](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)。
  - 这说明“自动 commit/移动 guard”是**系统对 thread/fiber 栈**的行为；不能自动假设它适用于 `VirtualAlloc` 出来、塞进 arena 的内存。
- `PAGE_GUARD` 文档：访问 guard 页会提升 `STATUS_GUARD_PAGE_VIOLATION (0x80000001)`，系统**清除该页的 PAGE_GUARD**；该页的底层保护生效；文档明确说“本示例不展示如何用 guard page fault 来‘增长’栈”。
  - 来源：[Creating Guard Pages](https://learn.microsoft.com/en-us/windows/win32/memory/creating-guard-pages)；[Memory Protection Constants](https://learn.microsoft.com/en-us/windows/win32/memory/memory-protection-constants)。
  - [推断]：手动建 guard 页只能得到一次异常；要“增长”必须自己处理异常、提交下一页、重设 guard 和更新 TEB（及可能的 DeallocationStack）。不是设一下 `PAGE_GUARD` 就完。
- 社区/第三方证据（**不是官方规范**）：
  - StackOverflow 自定义栈回答：必须设置 StackBase/StackLimit，并还有第三个字段（`DeallocationStack`，TEB+0x1478）；不设置它会在“栈应该增长时”偶发 `PAGE_GUARD` violation；此外还要保证 shadow space 和 16 字节对齐；并警告不要用帧指针指向旧栈。答案末尾说恢复栈/异常传播需要在自定义 exception handler 里做，且不会得到切换前的调用栈。
    - 来源：[StackOverflow answer 77896688](https://stackoverflow.com/questions/77895587/replacing-the-call-stack-of-an-application)；[answer 50594430](https://stackoverflow.com/questions/50575559/correct-context-switching-under-x86-64-windows) 也说明每个 fiber 要有自己的 `NT_TIB`，切换 StackBase/StackLimit 等，否则“exception handle 和 reserved→committed/移动 guard page 都不工作”，并提到 `RtlCreateUserStack` 创建带 reserve/commit/guard 的用户栈。
  - V8 的自定义 `StackMemory`（`src/wasm/stacks.cc`）：在栈区前后各保留一个 guard page（`AllocatePages(... kNoAccess)`），然后把整个栈段 `SetPermissions(..., kReadWrite)`，并在 Windows 上切换 TEB 的 StackBase/StackLimit；这证明“自定义栈 + TEB 更新”在真实产品里可行，但它也选择**预提交整段栈**，而不是依赖自动增长。
    - 来源：[V8 `src/wasm/stacks.cc`](https://chromium.googlesource.com/v8/v8/+/19ace7c05db2ccce9a169564f64e4be8b7f68c75)；`platform-win32.cc` 的 `SetCurrentThreadStackBounds`。
  - 一个社区报告（覆盖栈/协程）描述：只提交第一页、设了 TEB StackBase/Limit 的自定义栈，会在“增长”时半随机收到 `STATUS_GUARD_PAGE_VIOLATION`；改用 `CreateFiberEx`（整段提交）或整段提交后消失。虽然来源是第三方，但与“系统只对自己的 thread/fiber 栈做自动增长”一致。
    - 来源：[火山引擎译文：Windows 自定义栈半随机触发 0x80000001](https://www.volcengine.com/article/1288320)（原文来自 StackOverflow；仅作线索，不作规范）。
  - 社区回答还提到 `RtlCreateUserStack`（ntdll，**未公开**）可创建带 reserve/commit/guard 的用户栈；但它自己选地址，不能指定在已预留的 4G arena 内，因此不能直接解决本方案“栈必须在 arena”的要求。若要利用它的 guard/增长语义，必须另行研究其地址选择是否能落进 arena，属于额外实验项。
    - 来源：[StackOverflow answer 50594430](https://stackoverflow.com/questions/50575559/correct-context-switching-under-x86-64-windows)。[推断]/[待核]
- macOS 实测补充：我们的自定义 `mmap` 栈 **没有任何自动增长**：只提交顶部 128 KiB 时，256 KiB 帧在未提交页直接 SIGBUS；整段提交时大帧正常；guard 页访问直接 SIGBUS，且没有系统替我们提交下一页。见 §1.3。
- **对方案的含意**：如果栈放在 arena，必须明确选择：
  1. **预提交整段 guest 栈**（V8 的做法）：不依赖 OS 增长；溢出时靠 guard/未提交页得到 fatal 异常，自己决定是否可恢复；
  2. 自己实现 grow：处理 guard exception、commit 下一页、移动 guard、更新 TEB/DeallocationStack；
  3. 把宿主栈留在 OS 栈，arena 只做显式物化（审计的 fallback 选项）。
  这些是设计选项，不在本报告裁决。[待核] win64 的具体 guard 异常码和是否会被 OS 特殊处理。
- `SetThreadStackGuarantee`（[文档](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee)）：设置调用线程/fiber 的“栈溢出异常期间可用”最小栈；不能超过 reserved stack size；对 fiber 要在 `SwitchToFiber` 后调用。它不能把 arena 栈变成系统栈；其行为在自定义栈上需实测（W9 记录项）。

#### 1.2.5 4G 对齐的 4G arena 分配（[已核·公开文档]/[已核·本机实测]/[待核]）

- Windows：
  - `VirtualAlloc2` + `MEM_ADDRESS_REQUIREMENTS` 支持为映射指定 **power-of-2 alignment**；文档说不能同时给非全零的 `MEM_ADDRESS_REQUIREMENTS` 和显式 `BaseAddress`（要显式基址就必须把 requirements 清零）。`VirtualAlloc2` 最低 Windows 10 1803。
    - 来源：[VirtualAlloc2](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2)；[The Old New Thing: custom alignment](https://devblogs.microsoft.com/oldnewthing/20231229-00/?p=109204)。
  - 审计附件原型记录：`VirtualAlloc((void*)0x100000000, 4GB, MEM_RESERVE, PAGE_NOACCESS)` 成功；失败回退 0x200000000/0x300000000/0x400000000（未走到）；`base mod 4GB = 0`；`base+handle` 低 32 位 = handle。
    - 来源：[prototype/system-lib/REPORT.md](docs/05-redesign/2026-12-17-lift-plan-audit/prototype/system-lib/REPORT.md) §3/§4；[audit.md] §4。**这是审计附件记录，本次未在 win64 复跑**（[已核·审计附件]）。
  - 对方案：基址不一定要是 `0x100000000`，但必须 **4G 对齐**；如果 guest 镜像/绝对地址依赖特定基址，基址选择是另一个设计约束（本 slice 不展开）。Windows 上应测试两种路径：① `VirtualAlloc2` 要求 4G 对齐；② 显式 `VirtualAlloc` 候选基址扫描并回退。
- macOS arm64（[已核·本机实测]）：`mmap` 固定 `0x100000000` 失败、`0x200000000` 失败、`0x300000000` 成功；`0x400000000` 也成功；4 GiB 映射在 arm64 macOS 上可以做到 4G 对齐。不能把 win64 原型的 `0x100000000` 当成跨平台常量。见 §3。

#### 1.2.6 每线程栈、host 回调、`CreateThread`/fiber/栈保证（[已核·公开文档]/[推断]/[待核]）

- `CreateThread`/`CreateRemoteThread` 的 `dwStackSize`、`STACK_SIZE_PARAM_IS_A_RESERVATION` 只能调 reserve/commit 大小；`CreateFiberEx` 有 `dwStackReserveSize`/`dwStackCommitSize`；这些 API 都**不提供栈基址/4G 对齐**。每个新 thread/fiber 由系统分配自己的栈（[Thread Stack Size](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)）。所以“每 guest 线程一个 arena 栈”不能靠 `CreateThread` 参数实现；需要线程入口 wrapper 手动切 SP/TEB，或 fiber（但 fiber 栈不在可指定基址的 arena 里）。[已核·公开文档 + 推断]
- `SwitchToFiber` 由系统保存/恢复寄存器并切换栈；`CreateFiber` 的栈由系统分配；`SetThreadStackGuarantee` 对 fiber 需在 `SwitchToFiber` 之后设置（[Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers)、[SetThreadStackGuarantee](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee)）。这些都不解决“栈必须在 4G arena 内”的要求。
- Host 回调：
  - 如果 guest 代码调用 host shim（例如 `DispatchMessage`），且线程的 RSP 已经在 arena，那么 user32/宿主 shim 以及其回调 guest 的帧都在 arena 栈上；异常可以在同一栈内由 host unwinder 穿过（macOS 实测同栈 host shim 异常成功；win64 待测）。这是“host 回调”在方案里最相关的形态。
  - 如果回调来自一个**不在 arena 栈上**的 host 线程（例如 OS 异步回调线程），进入 guest 前必须切到该 guest 线程的 arena 栈；而“异常穿出 guest 回到原 OS 栈调用者”需要显式栈桥（标准 unwinder 不能恢复旧 RSP）。StackOverflow 回答与我们的 macOS 负面对照都指向这一边界。[推断]/[待核]
- `GetCurrentThreadStackLimits` 在 arena 栈上调用时仍返回**系统分配的 OS 栈边界**（按文档语义）；host 库/运行时若用它验证 SP，可能把 arena 栈误判为栈外。win64 实验应记录它的返回值（W12），并评估宿主库是否有此假设。[推断]/[待核]
- `SetThreadStackGuarantee` 只对当前线程/fiber 的 system stack 有意义；在 arena 栈上调用可能改的是系统栈的保证，不应指望它保护 arena 栈（W9 记录）。[推断]/[待核]

#### 1.2.7 macOS arm64 与 Windows x64 的机制差异（[已核·公开文档]/[已核·本机实测]）

| 机制 | macOS arm64 | Windows x64 |
|---|---|---|
| 栈界元数据 | 无 TEB/`NT_TIB`；无 `StackBase/StackLimit` 用户态字段（用 `pthread` 属性/OS 栈） | GS 指向 TEB；`StackBase` +0x08、`StackLimit` +0x10、`DeallocationStack` +0x1478（未公开） |
| 异常/展开 | C++ EH 走 libc++abi/libunwind（DWARF/compact unwind）；无 SEH | 表驱动 SEH；`RtlVirtualUnwind`/`RUNTIME_FUNCTION`/`UNWIND_INFO`；C++ EH 通过 `__CxxFrameHandler3` |
| 异常 dispatch 栈界检查 | 未发现与 TEB 等价的用户栈界检查；实测同栈 catch 正常 | Wine 实现显示 `RtlDispatchException` 会检查 `EstablisherFrame ∈ [StackLimit, StackBase]`；Win8.1+ 有额外检查（DynamoRIO） |
| 栈探测 | 编译器发 `___chkstk_darwin`；无 TEB | 编译器发 `__chkstk`；与 TEB `StackLimit` 有耦合（OpenJDK/V8 证据） |
| 系统自动增长 | 系统 thread/pthread 栈有 OS 管理；自定义 `mmap` 栈不会自动增长（本机实测） | 系统 thread/fiber 栈有 reserve/commit/guard 机制；手动 `VirtualAlloc` 栈不应假设自动增长 |
| guard 异常 | `PROT_NONE` guard 访问得到 **SIGBUS(10)**（本机实测；不是 SIGSEGV(11)） | `PAGE_GUARD` 访问得到 `STATUS_GUARD_PAGE_VIOLATION (0x80000001)`；未提交页通常 `STATUS_ACCESS_VIOLATION (0xC0000005)` |
| 4G 对齐 4GB 映射 | 本机 `mmap` 在 0x300000000/0x400000000 成功；0x100000000 失败 | 原型记录 `VirtualAlloc(0x100000000,4GB)` 成功；`VirtualAlloc2` 可要求 alignment；**本次未运行** |
| 当前线程自定义栈 | `pthread_attr_setstack` 可用（本机用 4 个线程验证） | 无 pthread 原生接口；需手动切 TEB/RSP 或 fiber；`CreateThread` 不能指定基址 |
| 页面大小 | 16384 | 通常 4096（分配粒度 64 KiB） |
| ABI/对齐 | AAPCS64（arm64）；本报告只测 arm64 | Win64（x64）：调用前 16-byte 对齐、无 red zone、shadow space 32B |

**结论**：macOS 的实验能证明“自定义栈 + SP 切换 + C++ EH + host 回调 + 多线程 + 无自动增长的 guard”这些**通用机制**在 arm64 macOS 上可行；不能证明 Windows 的 TEB/SEH/`__chkstk`/`DeallocationStack`/系统栈检查等机制。反过来，win64 的实验也不能代替 macOS 的 arm64 ABI/信号/`pthread` 行为。

---

### 1.3 macOS arm64 实测（[已核·本机实测]）

#### 1.3.1 环境

- 2026-12-17：`sw_vers` → macOS 26.3.1（build 25D2128）；`uname -m` → arm64；`clang --version` → Apple clang 17.0.0；`sysconf(_SC_PAGESIZE)` → 16384。
- 运行 `ulimit -c 0`，避免负面对照产生 core。
- 所有一次性代码/脚本/输出在 `.tmp/redesign-verify/stack-arena/`；**没有改任何 tracked 文件**。

#### 1.3.2 4G 对齐 arena 映射

命令（2026-12-17）：

```sh
./probe_mmap2
```

输出：

```text
fixed 0x100000000 FAIL errno=12 (Cannot allocate memory)
fixed 0x200000000 FAIL errno=13 (Permission denied)
fixed 0x300000000 OK got=0x300000000 align4g=yes
fixed 0x400000000 OK got=0x400000000 align4g=yes
unfixed NULL OK got=0x300000000 align4g=yes
```

- 4 GiB `mmap` reserve `MAP_PRIVATE|MAP_ANON|MAP_NORESERVE` 可以做到 4G 对齐，但 `0x100000000`/`0x200000000` 在本机不可用；`0x300000000` 及更高可用。
- 这次 `unfixed NULL` 返回 0x300000000 是因为前面刚释放了该地址；**不能据此认为非固定分配必然 4G 对齐**。要保证对齐，需固定候选或要求对齐的分配接口（Windows 对应 `VirtualAlloc2`）。

#### 1.3.3 主实验：SP 切进 arena + 大帧 + C++ EH + host 回调 + 多线程

构建命令（2026-12-17，`cwd=.tmp/redesign-verify/stack-arena`）：

```sh
clang++ -std=c++17 -O2 -fno-omit-frame-pointer -fno-optimize-sibling-calls -pthread \
  arena_stack_test.cpp switch_arm64.S -o arena_stack_test
./arena_stack_test
```

输出（完整在 `arena_stack_test.out`，2026-12-17）：

```text
platform: macOS arm64, pagesize=16384
arena base=0x300000000 size=4294967296 align4g=YES low32=00000000
main arena stack: [0x301000000, 0x301800000) committed=8372224 guard=16384
main switched sp=0x301800000 handle=01800000 in_arena=1 low32_eq_offset=1
big frame result=0 sp=0x3017fffe0 in_arena=1
throw/catch result=1234 cleanups=17 deepest_sp=0x3017fffb0 in_arena=1
host callback: caught_by_host=1077 caught_by_guest=77 sp=0x3017fffe0 in_arena=1
thread[0] sp=0x3027fffa0 handle=027fffa0 in=1 thrown=1234 hostcb=1077 outer=77 big=0 big_sp_ok=1
... (thread[1..3] 同样通过；栈顶分别在 0x303000000/0x303800000/0x304000000) ...
guard page access: sig=10 fault_addr=0x301000000 in_guard=1
partial-stack large frame: sig=10 fault_addr=0x3057dffc0 in_stack=1 below_committed=1
SUMMARY: 30 checks, 0 failures, arena base 0x300000000
```

逐项断言（全部 PASS）：

| # | 测试 | 读数 / 断言 |
|---|---|---|
| 1 | 4G 对齐 arena | `arena base=0x300000000`，`align4g=YES`，低 32 位 0；30 checks 中 2 条 |
| 2 | 手动 SP 切换 | `sp=0x301800000`（栈顶），`handle=0x01800000`，`low32_eq_offset=1`；`in_arena=1`（栈顶边界包含） |
| 3 | 大帧 / 栈探测 | 256 KiB 局部数组函数在 arena 栈上 `result=0`；`sp=0x3017fffe0`，`in_arena=1`；编译产物 `nm -u` 有 `___chkstk_darwin` |
| 4 | C++ throw/catch 跨 17 层 | `result=1234`；`cleanups=17`（每层 RAII 析构执行）；`deepest_sp=0x3017fffb0` 在 arena |
| 5 | host shim 回调 | guest 回调 throw 被 host `host_invoke_catch` 捕获得 `1077`；host 不 catch、guest 外层 catch 得 `77`；`sp=0x3017fffe0` 在 arena |
| 6 | 每线程 arena 栈 | 4 个 pthread 用 `pthread_attr_setstack` 指向各自 arena 栈；每线程 SP 在各自栈内，`handle` 正确，throw/catch、host 回调、大帧全部通过 |
| 7 | guard 页 | 访问 `PROT_NONE` guard 页：`sig=10`（SIGBUS），`fault_addr=0x301000000` 在 guard 内；无自动增长 |
| 8 | 部分提交栈 | 只提交顶部 128 KiB，运行 256 KiB 帧：`sig=10`，`fault_addr=0x3057dffc0`，在栈内且低于已提交区；无自动增长 |

**代码层证据**：
- `switch_arm64.S` 保存/恢复 callee-saved GPR + d8-d15，切换 SP，调用 entry，再恢复旧 SP；`uintptr_t current_sp()` 读真实 SP。
- 栈区大小 8 MiB，guard 一页；`pthread_attr_setstack` 传入去掉 guard 的可用区。
- 注意 `main switched sp=0x301800000` 是栈的**上界（top）**，SP 允许等于 top（空栈），真正第一帧在 top 以下；所以 `in_stack_region` 用 `low <= p <= top`，而不是 `< top`。读数为 `in_arena=1` 是在这个口径下。

#### 1.3.4 负面对照：异常跨手动栈切换（[已核·本机实测]）

命令（2026-12-17）：

```sh
clang++ -std=c++17 -O2 -fno-omit-frame-pointer -fno-optimize-sibling-calls \
  cross_switch_test.cpp switch_arm64.S -o cross_switch_test
ulimit -c 0; ./cross_switch_test; echo EXIT=$?
```

输出：

```text
in arena stack sp=0x3017fffe0
EXIT=134
[stderr] libc++abi: terminating due to uncaught exception of type int
```

含义：在 arena 栈内 throw，而 catch 在 `arena_switch` 外层（旧 OS 栈），unwinder 不能穿过手动栈切换，异常未被捕获，进程 abort。**这不是说 arena 栈内的 throw/catch 不行**（§1.3.3 #4/#5 是通过的）；它说的是**不能把栈切换点放在异常传播路径中间**。Windows 上要作为 W11 负面对照验证。[推断]/[待核]

#### 1.3.5 编译产物与栈探测证据

- macOS arm64：`probe_macos_arm64.s`（由 `clang++ -O2 -S probe_probe.cpp` 生成）中 `big_frame`：
  ```text
  adrp x16, ___chkstk_darwin@GOTPAGE
  ldr  x16, [x16, ___chkstk_darwin@GOTPAGEOFF]
  blr  x16
  sub  sp, sp, #64, lsl #12   ; 262144
  ```
  `nm -u arena_stack_test | grep chkstk` → `___chkstk_darwin`。
- Windows target（交叉编译，仅静态检查，未运行）：`clang++ --target=x86_64-pc-windows-msvc -O2 -S probe_probe.cpp -o probe_win64.s`：
  ```text
  movl $262184, %eax
  callq __chkstk
  subq %rax, %rsp
  .seh_stackalloc 262184
  ```
- Windows target C++ EH 元数据（`clang++ --target=x86_64-pc-windows-msvc -O2 -fcxx-exceptions -fexceptions -S eh_probe.cpp -o eh_win64.s`）：
  ```text
  .seh_proc eh_probe
  .seh_handler __CxxFrameHandler3, @unwind, @except
  ...
  .seh_stackalloc 64
  .seh_setframe %rbp, 64
  ```
  说明宿主编译器会为非叶函数生成 `.pdata/.xdata` 与 `__CxxFrameHandler3`；这是 win64 host unwinder 的前提，不是运行验证。

#### 1.3.6 macOS 实验能证明 / 不能证明

**能证明（[已核·本机实测]）**：
- 4G 对齐 4GB 映射可在本机某些基址成功；4G 对齐 + 低 32 位 = 句柄的算术成立。
- 宿主 SP 可以手动切进 arena；C++ 调用、大帧、栈探测、C++ EH、host shim 回调、`pthread` 自定义栈、多线程各自栈都可以在这个栈上工作。
- 自定义 mmap 栈**不自动增长**；guard/未提交页访问是信号异常，必须由程序处理。
- 异常可以在同一 arena 栈内跨 host shim 帧传播；但**不能**在手动 switch 的边界外 catch。

**边界说明**：C++ EH 实验用 `throw int`/`catch(int)` 验证**展开路径**，不验证 guest 异常对象布局、类型匹配/`HandlerType`（那是 EH slice）；host 回调是合成的 C++ host shim 帧，不是具体 Win32/DShow 回调。

**不能证明（[待核]）**：
- Windows x64 的 TEB `StackBase/StackLimit/DeallocationStack`、异常 dispatch 的 TEB 检查、`__chkstk` 对 `StackLimit` 的依赖、Win8.1+ 检查、SEH、`GetCurrentThreadStackLimits`/`SetThreadStackGuarantee`、`CreateThread`/fiber 语义。
- macOS 上运行的是 arm64 ABI，不是 x64 宿主 ABI；本报告没有在 macOS x64（Rosetta）上跑同一实验。
- 没有测试完整的 4GB arena 用满、动态 `alloca`/VLA、真实长递归栈溢出恢复、异步 host 回调/APC、调试器栈回溯、`longjmp` 跨栈等；这些应放到后续/别的 slice。

---

### 1.4 win64 最小实验（设计；本次未运行）

> 目标：在 **win64** 上判定“host RSP 位于 4G arena”可行到什么子集，并把失败限制到最小机制面；**不预先决定 fallback 范围**（对齐审计 §5.2）。
> 说明：以下为供父级/实现者在 Windows 上执行的协议；本报告没有 win64/wine，不能把 macOS 结果当成它的答案。`switch_x64.s` 已在本机用 `clang --target=x86_64-pc-windows-msvc -c` 做语法/汇编检查（exit 0）；C++ harness 未编译（缺少 Windows SDK/运行环境）。

#### 1.4.1 公共设置

1. **工具链**：建议优先用与审计原型相同的 clang 22.1.2（`x86_64-pc-windows-msvc`）或 MSVC `cl`；用 `cl /EHa` 才能同时支持 C++ EH 和 `__try/__except`（若用 clang-cl，SEH case 若工具链不支持可改用 MSVC 编译该 case）。`/O2`，保留默认 `/GS` 与展开信息。记录 `cl /Bv`、clang `--version`、Windows build（`winver`/`cmd /c ver`）、CPU。
2. **arena**：4 GiB `MEM_RESERVE`，`PAGE_NOACCESS`。
   - 路径 A：`VirtualAlloc2(nullptr, nullptr, 4GB, MEM_RESERVE, PAGE_NOACCESS, &param, 1)`，`MEM_ADDRESS_REQUIREMENTS.Alignment = 4GB`（不要同时设 `BaseAddress`，文档不允许非零 requirements + 显式基址）。
   - 路径 B：依次 `VirtualAlloc((void*)0x100000000, 4GB, MEM_RESERVE, PAGE_NOACCESS)`、然后 0x200000000 / 0x300000000 / 0x400000000；记录成功 base。
   - 断言：`base != nullptr`；`(base & 0xFFFFFFFF) == 0`；`VirtualQuery(base,...)` 为 `MEM_RESERVE`；在 `base+0x10000000` 提交一页并写读；`base+handle` 的低 32 位 == handle。失败时记录 `GetLastError` 和已占用区间（`VirtualQuery` 扫描）。
3. **栈区**：在 arena 内取 `stack_low = base + 0x01000000`、`stack_size = 8MB`（或 1MB，按测试），`top = stack_low + size`，16 字节对齐。
   - `VirtualAlloc(stack_low, size, MEM_COMMIT, PAGE_READWRITE)` 提交整段（预提交方案）。
   - guard：底部一页（或几页）`VirtualProtect(stack_low, page, PAGE_READWRITE | PAGE_GUARD)`，或留 `PAGE_NOACCESS`/未提交；两者分开测。
   - 预留/提交/guard 的地址写入实验日志。
4. **TEB 保存/设置**（每个线程，切栈前）：
   - 通过 `NT_TIB* tib = (NT_TIB*)NtCurrentTeb()`（或 `__readgsqword(0x30)` 再转 `NT_TIB*`）取当前 TEB；x64 字段：
     `tib->StackBase = (PVOID)top; tib->StackLimit = (PVOID)committed_low;`
     `DeallocationStack` 通过 `*(void**)((char*)tib + 0x1478) = stack_low;`（**非公开字段**，需记录 Windows 版本；W10 分“设置/不设置”两档）。
   - 保存旧值，切回 OS 栈后恢复；断言恢复后的 `StackBase/StackLimit` 等于原系统值。
   - 注意：当前仓库 `image.cpp` 写的是 guest x86 TEB 的 +0x04/+0x08；**不要**把这两个常数用到 host x64 TEB。
5. **切换 stub**：用 `switch_x64.s`（`.tmp/redesign-verify/stack-arena/switch_x64.s`，GNU/LLVM 注释语法，已用 `clang --target=x86_64-pc-windows-msvc -c` 做 COFF 汇编检查；MSVC `ml64` 使用前需转 MASM 语法）：
   - `SwitchCtx { new_sp, entry, arg, old_sp }`；`new_sp` 16 字节对齐；
   - 保存/恢复 RBX/RBP/RDI/RSI/R12-R15/XMM6-XMM15；
   - 切到新栈后 `sub rsp, 32`（shadow space），`rcx = arg`，`call entry`；
   - 每个线程自己的 `SwitchCtx`（不能共享全局 `old_sp`），entry 返回后按 `old_sp` 恢复再返回。
   - 若不用汇编 stub，可先用 `CreateFiberEx` 做对照（但 fiber 栈不在 arena，不能作为 arena 方案；仅作行为参考）。
6. **进程隔离**：每个 case 用单独子进程（`arena_stack_test.exe --case Wn`），父脚本检查退出码/输出；避免一个失败 case 崩溃导致后续无读数。负面对照也放在独立子进程。
7. **日志**：`win64/<case>.log`，记录 Windows build、工具链、base、stack 地址/保护、TEB 旧/新值、异常码、`GetLastError`、断言结果。

#### 1.4.2 测试矩阵

| ID | 测试 / 断言 | 通过判据 | 若失败，涉及的 fallback/限制（**结果出来再裁决**） |
|---|---|---|---|
| W1 | 4G 对齐 4GB arena；`VirtualAlloc2` 或候选 `VirtualAlloc`；提交/读写一页；低 32 位=handle | 得到 base 且 `(base&0xFFFFFFFF)==0`；读写成功；`base+handle` 低 32 位等于 handle | 若是 arena 映射本身失败：不是“栈” fallback 能修的，需先解决 §1.1 地址空间/基址；若是基址选择问题，改候选/对齐 |
| W2 | 手动切 SP + 设置 TEB（StackBase/StackLimit，分设/不设 DeallocationStack）；entry 读 SP、局部地址、TEB 字段；返回后恢复 TEB | 不崩溃；SP 与局部地址在栈内；TEB 字段与栈一致；返回后 TEB 恢复；局部地址低 32 位=handle | 切换问题；检查对齐/shadow space/TEB 偏移/恢复；不直接推断所有局部需 fallback |
| W3 | 大帧（256KB/1MB，另加接近 8KB 阈值）调用 `__chkstk`；预提交栈；静态确认 `.s`/objdump 有 `call __chkstk` | 返回值/模式正确；无 AV/破坏调用者帧；断点/日志确认进入 `__chkstk`（可选） | 仅“大帧/栈探测”类；可考虑预提交+正确 StackLimit，或对超阈值函数单独处理；不等于所有局部都要物化 |
| W4 | C++ throw/catch 跨 17 层（带 RAII 析构）；TEB 设置 | catch 正确、析构计数正确；`EstablisherFrame` 不触发 `EH_STACK_INVALID` | 异常 dispatch/展开在 arena 帧上的问题；影响抛出/被展开路径；范围待 W5/W6/W10 结果确定，不能现在全量回退 |
| W5 | host shim 帧（不 catch）夹在 guest 外层 catch 与 guest 回调之间，回调 throw | guest 外层 catch 捕获；host 帧被正常展开；析构正确 | 仅 shim 边界异常传播；可限制“跨 shim 传播”或改边界策略；不等于普通 guest 调用失败 |
| W6 | SEH：`__try { RaiseException(0x12345678,...); } __except(EXCEPTION_EXECUTE_HANDLER) {...}`；可选 AV 触发；在 arena 栈上 | handler 执行；异常码/标志符合预期；无 `EH_STACK_INVALID`/unhandled | 非 C++ SEH 子集；注意 C++ EH 与 SEH 共用 dispatch，需结合 W4 判断；Quit 路径另论 |
| W7 | 同栈 host 回调：guest->host->guest，callback throw；host catch / guest catch 各一次 | 两个方向 catch 正确；SP 在 arena；无崩溃 | 与 W4/W5 同类的异常路径；检查是否只是 host 回调边界 |
| W8 | 4 个 OS 线程，每线程在入口 wrapper 切到自己的 arena 栈；每线程跑 W3/W4/W5/W6；记录 `CreateThread` 线程切换前的 TEB（应为系统栈） | 各线程 SP/TEB 独立且正确；所有子断言通过；线程 join 干净 | 仅多线程/每线程栈；可限制线程范围或改用每线程 OS 栈；对目标多线程路径影响大，需单独立项 |
| W9 | guard/overflow：① `PAGE_GUARD` 页访问→`STATUS_GUARD_PAGE_VIOLATION` 且 guard 位清除；② 仅预留未提交页+大帧→AV/guard 且**不自动 commit**；③ 记录 `SetThreadStackGuarantee`/`GetCurrentThreadStackLimits` 返回值 | ①/② 可被 SEH/VEH 捕获且无静默改写；未提交页仍保持未提交（`VirtualQuery`）；不出现“无异常但页被改” | 仅 guard/自动增长/溢出处理；可改为预提交+溢出 fatal/abort；不要求普通局部物化 |
| W10 | TEB 依赖负面对照：同一 C++ EH/SEH/大帧测试，分别 ①只设 StackBase/Limit ②再设 DeallocationStack ③完全不变（独立子进程） | 正确档通过；缺失/错误档**确实失败**（如 `EH_STACK_INVALID`/unhandled/崩溃）；若不设 TEB 仍通过，如实记录、不要假设不需要 | 若缺 DeallocationStack 才失败：把该字段写进平台合同/版本检查；若完全不变也通过：TEB 依赖比预期弱（但不要据旧系统外推新系统） |
| W11 | 跨手动栈切换的异常负面对照：arena 内 throw，switch 外层 OS 栈 catch（独立子进程） | **预期失败/abort**；记录行为。成功反而是意外（说明 unwinder 能穿）；无论哪种，记录边界 | 这是架构边界，不是“局部物化”能解决的；设计上要么同栈 catch，要么显式异常桥；不能依赖标准 unwinder 穿 switch |
| W12 | host API/回溯：在 arena 栈上调用 `GetCurrentThreadStackLimits`、`RtlCaptureStackBackTrace`/`CaptureStackBackTrace`、`SetThreadStackGuarantee(0)`、`VirtualQuery`；记录返回值 | 不崩溃；记录 `GetCurrentThreadStackLimits` 是否仍返回系统栈；`CaptureStackBackTrace` 是否能枚举 arena 帧；`SetThreadStackGuarantee` 返回值 | 信息项；若发现宿主流依赖系统栈，需评估是否隔离 host 库/避免在 arena 栈调用某些 API |

**整体通过判据**：W1–W9 正向通过；W10 负面对照按预期失败（证明 TEB/字段必要性）；W11 按预期失败或记录边界。只要正向中某一项失败，**先按该子集定位**，不要宣布“整个方案不成立”；也不要现在预设 fallback 范围。最终按审计 §5.2，等 W1–W12 结果后再写 §1.3 最终措辞。

#### 1.4.3 命令（供 Windows 执行）

假设源码/汇编放在 `win64/`，测试 exe 为 `arena_stack_test.exe`；`--case` 由 harness 解析：

```powershell
# 1) 汇编 stub（LLVM 集成汇编器；switch_x64.s 是 GNU 注释语法，已用 clang 检查）
clang --target=x86_64-pc-windows-msvc -c win64\switch_x64.s -o win64\switch_x64.obj
# 2) 编译 harness（clang-cl；与审计原型同工具链；SEH case 若不支持可单独用 cl /EHa）
clang-cl /nologo /std:c++17 /O2 /EHsc /Fe:win64\arena_stack_test.exe ^
   win64\arena_stack_test.cpp win64\switch_x64.obj
# 2b) 若改用 MSVC：先把 switch_x64.s 转成 MASM 语法（// 注释改 ;、去掉 .intel_syntax noprefix），
#     然后 ml64 /nologo /c /Fo:win64\switch_x64.obj win64\switch_x64.asm
#     cl /nologo /std:c++17 /O2 /EHa /Fe:win64\arena_stack_test.exe ^
#        win64\arena_stack_test.cpp win64\switch_x64.obj
# 3) 静态确认大帧真的调 __chkstk（两种工具皆可）
dumpbin /disasm win64\arena_stack_test.exe | findstr /i "__chkstk"
# 或 llvm-objdump -d win64\arena_stack_test.exe | findstr __chkstk
# 4) 逐 case 跑（每个独立进程；父脚本检查退出码/日志）
foreach ($c in 1..12) {
  $p = Start-Process -FilePath win64\arena_stack_test.exe -ArgumentList "--case","W$c" `
        -NoNewWindow -Wait -PassThru -RedirectStandardOutput "win64\W$c.out" `
        -RedirectStandardError "win64\W$c.err"
  "W$c exit=$($p.ExitCode)"
}
```

- 若用 `clang-cl` 且需要 `__try/__except`，确认 clang 版本支持；否则 W6 用 `cl /EHa` 单独编译链接。
- 若链接 `__chkstk` 未解析：MSVC CRT 通常带 `chkstk.obj`；也可链接 `ntdll.lib`/`kernelbase` 的导出（文档说 `__chkstk` 从 `kernelbase.dll` 导出）；按实际工具链记录，不要为了绕过链接改变栈机制。

#### 1.4.4 对 fallback 范围的对应关系（只做映射，不裁决）

- **仅 W3 失败**：问题在宿主编译器生成的大帧 stack probe；可只对超阈值函数采用不同栈/探测策略，不代表所有 local 要平行物化。
- **仅 W4/W5 失败**：异常路径；需要区分“所有 C++ EH 帧”与“只跨 shim/回调”后再决定，可能只需改边界/异常桥，不一定回退到所有局部物化。
- **仅 W6 失败**：非 C++ SEH；方案本来只保留 Quit 路径，其余可 abort；需检查 C++ EH 是否也受影响。
- **仅 W8 失败**：多线程/每线程栈；可先单线程或每线程 OS 栈，但目标有多线程代码，需单独立项。
- **仅 W9 失败**：guard/溢出语义；可预提交整个栈并让溢出 fatal/abort；不影响普通局部 SSA/寄存器。
- **W11 失败**：栈切换是异常边界；设计上让异常在 arena 内 catch，或写显式桥；这不是“物化”的替代，而是 host 回调契约。
- **W1 失败**：arena 地址空间本身不可得；与栈机制无关，必须先解决地址空间/基址。
- **W10 结果**：决定 TEB 字段合同（是否必须 `DeallocationStack`、是否必须每线程恢复）；若是版本相关，必须写版本 gate。

---

### 1.5 与审计/方案的异同（明确写出）

1. **审计 §3.1 方向 vs 现有实现**：审计说“优先 host 栈在 4G arena”；但仓库里没有实现，现有原型/旧 AOT 全是 OS 栈 + 显式物化。[已核·代码]/[已核·审计附件]
2. **审计 §5.2 的“结论前不决定 fallback 范围”必须保留**：本报告只给 win64 矩阵和子情形映射；macOS 结果不能关闭 win64 栈机制项。macOS 已发现的“无自动增长”“跨 switch 异常失败”是**约束/边界**，不是已经证明需要全量物化。[推断]/[待核]
3. **审计只列 TEB StackBase/Limit**：本报告找到 `DeallocationStack`（GS:[0x1478]）是 Windows fiber/栈增长/guard 相关字段（V8/StackOverflow 证据）；audit 未列。需要把“设置/不设置 DeallocationStack”作为 W10 的变量；同时注意它是**未公开字段**，偏移可能随 Windows 版本变化。[已核·第三方]/[待核]
4. **平台口径差异**：`docs/05-redesign/2026-12-17-lift-technical-plan.md` §0 写“宿主：x64”；audit §5.2/§5.3 的下一步写“win64 最小实验”；2026-12-17 用户更正（见 `.tmp/redesign-verify/context.md`）说 **win x64 与 macOS arm64 同等重要、没有优先 x64/win64**。本报告按后者处理；方案/审计正文的措辞需要在后续文档修订时对齐（本报告不改正文）。
5. **guest TEB 偏移 vs host TEB 偏移**：当前 `image.cpp` 写的是 x86 guest TEB（StackBase +0x04、StackLimit +0x08）；x64 宿主 TEB 是 +0x08/+0x10（GS）。审计说“设 TEB 栈界”但未写偏移；实现时若照抄 guest 常量会写错字段。这是本报告新增的具体风险。[已核·代码]/[已核·公开文档]
6. **原型基址**：win64 原型用 `0x100000000`；macOS 该基址不可用（0x300000000 起可用）。跨平台不能硬编码 0x100000000；应使用对齐请求/候选回退。审计未把它列为跨平台问题。[已核·本机实测]/[已核·审计附件]
7. **§1.1 “不把 64 位宿主指针存进 guest 内存”**：若 host RSP 在 arena，返回地址/保存寄存器物理上在 arena（review-r1 F5 已指出）。建议方案措辞限定为“guest 可见对象/guest 指针可达区域”，或明确 host frame 维护信息不属于 guest 对象；这是文字/契约问题，不是平台阻断。[已核·代码/文档]
8. **`__alloca_probe_16`/VLA**：本 slice 用固定大帧验证栈探测；动态 alloca/VLA 未在 macOS 上专门测（target 有 29 个动态 alloca；另一个 slice）。审计已把它列为单独项，本报告不冒充已验证。[待核]
9. **`fuzzy-sp`/GS cookie/fs:0**：与 host RSP 机制正交；本报告不展开；仍按审计/方案的其他 slice 处理。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. **win64 整个矩阵 W1–W12**：尤其是 TEB `StackBase/StackLimit/DeallocationStack` 的正确设置与恢复、`RtlDispatchException` 对 arena 帧的检查、`__chkstk` 的 `StackLimit` 不变式、Win8.1+ 的 TEB 检查、C++ EH/SEH 在 arena 栈上的 handler 调用、guard/自动增长、每线程栈与 `CreateThread`、跨 switch 异常。没有 win64 运行环境，本次全部 `[待核]`。
2. **Windows 版本差异**：TEB 偏移（`DeallocationStack` 0x1478）、Win8.1 的额外检查、`VirtualAlloc2` 最低版本（Win10 1803）、不同 build 的栈增长/guard 行为；至少在一台目标 Windows 机 + 一版记录。
3. **macOS arm64 后续**：动态 `alloca`/VLA、真实深递归自然溢出（而不只是直接 guard 访问/部分提交大帧）、异步 host 回调/APC-like 场景、调试器/backtrace 在 arena 栈上的行为、`longjmp` 跨栈、完整 4GB arena 使用、页面大小/已提交范围的上限；本报告只做了最小矩阵。
4. **macOS x64（Rosetta）/Linux x64**：本报告没做；目标方案的“宿主 x64”在 macOS 上还有 x64 ABI 变体，需要另跑（或有 win64 结果再看）。本机 Rosetta 可用（`arch -x86_64 /usr/bin/true` exit 0；`hello_x64` 可运行），但本次没有把 arena 实验移植到 x64。用户更正将 macOS arm64 列为同等平台，arm64 已实测；x64 宿主由 win64 W 矩阵覆盖，但 macOS x64 仍 `[待核]`。
5. **目标二进制本身的栈/取址形态**：`&local`/`&arg` 高频、varargs、`alloca` 39 点、EH 可见对象、fuzzy-sp 2 函数等；本 slice 只看平台栈机制，不重做指令/EH 清点（审计 §2 已有）。
6. **宿主流/库在自定义栈上的行为**：32 位 guest 对象不放进宿主 STL 容器是方案原则；是否还有其他宿主库会调用 `GetCurrentThreadStackLimits`/依赖系统栈，需要在实际 shim/运行时路径上核对。

---

## 3. 复跑命令与读数清单（2026-12-17，均为本次本机）

| 平台/对象 | 命令 | 读数/结果 |
|---|---|---|
| macOS 环境 | `sw_vers; uname -m; clang --version; sysconf(_SC_PAGESIZE)（程序内）; ulimit -s` | macOS 26.3.1 (25D2128); arm64; Apple clang 17.0.0; page 16384; `ulimit -s` 8176；`hw.memsize` 38654705664 |
| macOS 4G 映射 | `clang -O2 -o probe_mmap2 probe_mmap2.c && ./probe_mmap2` | 0x100000000 FAIL errno=12；0x200000000 FAIL errno=13；0x300000000/0x400000000 OK align4g=yes（见 `probe_mmap2.out`） |
| macOS 主实验构建 | `clang++ -std=c++17 -O2 -fno-omit-frame-pointer -fno-optimize-sibling-calls -pthread arena_stack_test.cpp switch_arm64.S -o arena_stack_test` | 构建成功；`arena_stack_test` 52,656 bytes（2026-12-17） |
| macOS 主实验运行 | `ulimit -c 0; ./arena_stack_test` | `SUMMARY: 30 checks, 0 failures, arena base 0x300000000`（`arena_stack_test.out`） |
| macOS 负面对照 | `clang++ ... cross_switch_test.cpp switch_arm64.S -o cross_switch_test; ulimit -c 0; ./cross_switch_test; echo EXIT=$?` | `libc++abi: terminating due to uncaught exception of type int`; EXIT=134 |
| macOS 探测证据 | `nm -u arena_stack_test \| grep chkstk`; `grep -n chkstk probe_macos_arm64.s` | `___chkstk_darwin`；`probe_macos_arm64.s` 中 `big_frame` 序言 `blr x16`（chkstk）后 `sub sp,sp,#262144` |
| macOS 代码生成 | `clang++ -O2 -fno-omit-frame-pointer -S probe_probe.cpp -o probe_macos_arm64.s` | 见 §1.3.5：`___chkstk_darwin` 调用 |
| Windows target 代码生成 | `clang++ --target=x86_64-pc-windows-msvc -O2 -S probe_probe.cpp -o probe_win64.s` | `callq __chkstk`; `subq %rax,%rsp`; `.seh_stackalloc 262184` |
| Windows target EH 元数据 | `clang++ --target=x86_64-pc-windows-msvc -O2 -fcxx-exceptions -fexceptions -S eh_probe.cpp -o eh_win64.s` | `.seh_proc eh_probe`; `.seh_handler __CxxFrameHandler3, @unwind, @except`; `.seh_stackalloc 64` |
| Windows stub 语法检查 | `clang --target=x86_64-pc-windows-msvc -c switch_x64.s -o switch_x64.obj` | exit 0；对象 493 bytes（**仅汇编语法检查，未链接/运行**） |
| 仓库事实 | `rg -n "VirtualAlloc2\|SetCurrentThreadStackBounds\|GetCommittedStackLimit\|NtCurrentTeb\|SwitchToFiber\|__chkstk" apps/emulator-lift/src` | 无命中（旧代码没有 host 栈切换/`__chkstk`/TEB API） |
| 仓库事实 | `rg -n "setupProcessStructures\|setupFeederContext\|WinmmContext::prepare" apps/emulator-lift/src` | 命中 `image.cpp` / `audio.cpp` / `winmm_context.cpp`（见 §1.1） |
| 仓库状态 | `git status --porcelain` | 开始时无 tracked 改动；结束时根目录有并发 slice 产生的未跟踪文件（`refs.err`/`refs.txt`，以及后来出现的 `vcall4.err`/`vcall4.txt`，**非本 slice 写入，未触碰**） |

### 引用来源（公开）

- Microsoft: [x64 exception handling](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64?view=msvc-170)；[x64 stack usage](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170)
- Microsoft: [Thread Stack Size](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)；[Creating Guard Pages](https://learn.microsoft.com/en-us/windows/win32/memory/creating-guard-pages)；[Memory Protection Constants](https://learn.microsoft.com/en-us/windows/win32/memory/memory-protection-constants)
- Microsoft: [`__chkstk` Routine](https://learn.microsoft.com/en-us/windows/win32/devnotes/-win32-__chkstk)；[`GetCurrentThreadStackLimits`](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getcurrentthreadstacklimits)；[`SetThreadStackGuarantee`](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee)
- Microsoft: [VirtualAlloc2](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2)；[The Old New Thing: custom alignment](https://devblogs.microsoft.com/oldnewthing/20231229-00/?p=109204)
- Microsoft: [Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers)；[Archive: StackBase/StackLimit offsets](https://learn.microsoft.com/de-de/archive/blogs/andrew_richards/stackbase-and-stacklimit-offsets)
- Third-party: [Wine x64 signal source](https://raw.githubusercontent.com/wine-mirror/wine/c02b63fb60458ec750e5991a7491235861c40061/dlls/ntdll/signal_x86_64.c)；[DynamoRIO Win8.1 TEB commit](https://github.com/DynamoRIO/dynamorio/commit/019b8a5d2f2b4003e101adbceaf9cbb6607603e8)；[DynamoRIO follow-up](https://github.com/DynamoRIO/dynamorio/commit/37921b89646600955f42f52db2164eddcde1fc0a)
- Third-party: [V8 commit 19ace7c](https://chromium.googlesource.com/v8/v8/+/19ace7c05db2ccce9a169564f64e4be8b7f68c75)；V8 `platform-win32.cc` / `src/wasm/stacks.cc`；[OpenJDK RFR 8394484](https://mail.openjdk.org/archives/list/build-dev@openjdk.org/thread/3YNXUW247GLMW6ZCOFUEGDGHNWIYT347/)
- Third-party/community（仅作线索，不作规范）：[StackOverflow 77895587](https://stackoverflow.com/questions/77895587/replacing-the-call-stack-of-an-application)（answer 77896688）；[StackOverflow 50575559](https://stackoverflow.com/questions/50575559/correct-context-switching-under-x86-64-windows)（answer 50594430）；[火山引擎译文：自定义栈 guard](https://www.volcengine.com/article/1288320)
- 仓内：`docs/05-redesign/2026-12-17-lift-plan-audit.md` §3.1/§4/§5；`prototype/system-lib/REPORT.md`；`prototype/threads-dynamic/REPORT.md`；`review-r1-plan.md` F5；`apps/emulator-lift/docs/thread-model-feasibility.md`；`docs/03-emulator/aot-host-depth-guard.md`；`apps/emulator-lift/src/core/image.h`、`image.cpp`、`aot_host.cpp`、`host/audio.cpp`、`win32-obj/winmm_context.cpp`。

---

## 4. 边界与未做

- **只读 tracked 文件**：没有改 `apps/**`、`docs/**`、`data/**`、`corpus/**`、`tools/**`；没有构建产品、没有跑 `pnpm test`/`ctest`、没有 commit、没有启动子代理。
- 只写了 `.tmp/redesign-verify/stack-arena.md` 与 `.tmp/redesign-verify/stack-arena/` 下的一次性脚本/源码/二进制/日志：
  - `arena_stack_test.cpp`、`switch_arm64.S`、`cross_switch_test.cpp`、`probe_probe.cpp`、`probe_mmap2.c`、`run_macos.sh`、`switch_x64.s`（win64 stub 语法检查对象）等；
  - 输出：`arena_stack_test.out`、`cross_switch_test.out`、`probe_mmap2.out`、`run_macos.log`、`probe_macos_arm64.s`、`probe_win64.s`、`eh_win64.s`；
  - 下载的参考源码/文档片段（V8、Wine、DynamoRIO diff、StackOverflow JSON 等）也在该目录，仅作取证线索。
- **没有**在 win64/wine 上运行；没有 macOS x64/Rosetta 实验；没有完整产品运行；没有动态 alloca/VLA 专项；没有实现新的 stack 机制。
- 仓库根目录出现的 `refs.err`/`refs.txt`（以及后来出现的 `vcall4.err`/`vcall4.txt`）是其他并发 slice 的未跟踪文件（`refs.*` 创建时间 11:57，早于本 slice 的写入，内容看起来是 RTTI refs 分析）；本 slice 未创建、未修改、未删除。`git status --porcelain` 因此与开始时不完全相同，但**本 slice 没有改任何 tracked 文件**。
