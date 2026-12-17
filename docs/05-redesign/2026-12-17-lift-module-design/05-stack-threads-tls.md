# 05-stack-threads-tls — 栈 / 线程 / TLS / PTD 模块设计

> **性质**：设计文档，不是实现；落点预计在 `apps/` 下的新目录（名称未定）。
> **日期**：2026-12-17（Asia/Shanghai）。
> **依据**：`../2026-12-17-lift-verification/{decisions,summary,stack-arena,threads,tls-lifecycle,startup-loading,special-stack-forms,seh-bridge,cost-eh,cost-fault-bridge,fp-persistent}.md` 与 `../2026-12-17-lift-technical-plan.md`；本文件不重做核实，只把结论落成设计。
> **平台口径**：win x64 与 macOS arm64 **同等重要**（`decisions.md` D1）；所有 guest 可见 Win32 接口都由 shim 实现、不透传宿主（D2）；线程范围只支持 **DirectSound + WinMM**（D4），**真线程**（D12）；异常在 Stage 0 统一 terminate，完整集另由 06/07 设计（D + 方案 §1.6）。
> **标签**：`[已核]` = 引用核实报告的本轮读数；`[推断]` = 由已核事实推出；`[待核]` = 需实验/运行期/另一平台；`[设计选择]` = 本模块在未决项上给出的主方案（附选项与影响，见 §8）。
> **硬边界**：本模块**不**设计 ABI/函数表（02）、指令生成（03）、内存/allocator（04，只定接口要求）、C++ EH/SEH4 语义（06）、硬件 fault/translator 桥（07）、shim API 本体（10）、CRT helper 本体（11）。

---

## 复核修订（2026-12-17，按 `RESOLUTIONS.md` A1–A32 与 `review-a.md`/`review-b.md`）

本小节仅记录本次对 `05` 的修订；正文相应处已同步。标 `[已落]` = 已在正文落实；`[待确认]` = 仍待父级/跨模块确认（不静默裁决）。

| 条目 | 裁决/要求 | 本次处理（位置） |
|---|---|---|
| **A3**（review-a H2、review-b M15①） | **05 不提供 guest FS/GS 基址**；只提供 `GuestThreadCtx`/guest TEB 数据对象 + arena 栈；**PEB 归 01**，05 只存 PEB handle；**guest 段选择子常量归 01**（`GuestEnvProfile`/启动常量）；03/06 把 `fs:0` 当已识别/改写形态（Stage 0 丢弃、完整集走 06/07）；若生成期出现其它 guest 段访问 → 响亮 abort。 | [已落] §1.1/§3.9.2/§3.10/§4.1.2（新增 `peb_handle`）/§4.3（01 行）。05 不再要求/声明 PEB、FS/GS 视图；01 已按 A3 修订（PEB 归 01、FS/GS 不提供），无待同步项。 |
| **A8**（review-a M2；review-a-post P4） | 04 增加 **`StackRegion`/`reserveStack`**（`base`=guard 起点，`usable_low=base+guard_bytes`，另含 `guard_base`/`top`/`host_base`/`host_top`）；05 的栈描述符**消费** 04 结果，`usable_low` 取 `StackRegion.usable_low`（**不是 base**）。 | [已落] §3.2/§4.1.1/§4.2.1/§4.3（04 行）/§4.5 第 5 项/§8.3 S1。`StackDesc` 映射：`region_low=base`（guard 起）、`usable_low=usable_low`、`top=top`、`host_base=host_base`、`host_top=host_top`；TEB `StackLimit=usable_low`、`StackBase=top`；guard 不计入可用栈。 |
| **P5（review-a-post）** | 05 若引用故障策略：用 07 的 `FaultPolicy` 与 12 `Mode` 的投影（Stage0→`FaultPolicy::Stage0_Terminate` / `Mode=Stage0` / `CheckPolicy=Unchecked`；Full→`FaultPolicy::Full` / `Mode=Full` / `CheckPolicy=Checked`）；07 的 `FaultPolicy` 是 12 `Mode` 的投影（FB-D5）；`StackQuery` 与 07 一致。 | [已落] §3.5 增补“故障策略投影”段；§4.3 07/12 行引用 `FaultPolicy`/`Mode`；05 不自建第二套策略/模式，不把 `CheckPolicy` 当独立真源。 |
| **review-b-post** | **`EhThreadState`（06）与 `ThreadExceptionState`（07）已冻结为两个独立对象**，分别放 `eh_state*`/`fault_state*` 槽；05 只负责槽位置空/初始化与退出 hooks；PTD 仍归 11/guest CRT；07 的 translator 状态在 `fault_state`/07 host 状态或 07 访问器，05 不存真值。 | [已落] §3.10（删除该项待确认及同对象条目，改为独立对象/唯一生命周期）、§4.1.2（两槽注释）、§4.3（06/07 行）、§4.5（第 6 项）、附录对齐行；顶部“仍待确认”表删除该项。 |
| **final-check（同步清理）** | 04 `StackRegion`/`usable_low`、01 PEB/FS/GS/FLS、06/07 独立对象、10 `ThreadControl`/`MessagePort`、11 PTD accessor、12 profile/T-EH 均已由对应模块修订；05 不再要求别模块“按 A… 对账”。 | [已落] 删除 §4.5 原第 12 项（A3 对账）；§3.9.2/顶部 A3 行去除“01 需同步”；§4.5 第 5/6/7/9/10/11 项改为“已对齐/已修订、不再待确认”或保留真实剩余；顶部仍待确认 = FLS/DLL_THREAD_DETACH 顺序、WinMM `GuestCallFrame`/`WinmmFire`、`FpEnvState` M2、U1/U2/U3/U12。 |
| **A9**（review-a H10、N8；review-b-post 冻结） | PTD 是 guest 对象，**归 11/guest CRT**（分配/释放/FLS 回调）；05 不分配/不写 PTD。05 的 `GuestThreadCtx` 提供明确槽：**`eh_state*`、`fault_state*`** + init/exit hooks；**06/07 已冻结：`EhThreadState`（06）与 `ThreadExceptionState`（07）是两个独立对象**，分别放 `eh_state*`/`fault_state*`；05 只负责槽位初始化（置空）/退出 hooks 调用；07 的 `ptd_ea` 经 **11 的 accessor**；06/07 的 PTD 字段读写经 11 的访问器。 | [已落] §3.10/§4.1.2/§4.3（06/07/11 行）/§4.5 第 6–8 项。`GuestThreadCtx` 去掉泛化 `exception_slot`/`translator_slot`，改为 `eh_state`/`fault_state`/`fp_env` + 可选 `module_state`；§3.10 加映射表。**05 不提供 PTD**。**独立对象/唯一生命周期已冻结，不再列为待确认**。 |
| **A10**（review-a H11、review-b M6） | **默认 `GuestEnvProfile` 导出并真实实现 4 个 `Fls*`**（目标 CRTs 走 FLS、`_freefls` 释放 PTD）；05 提供每线程值/线程退出 FLS 回调；01 启动答案确定；10 catalog 导出；11 `__mtinit`/`_freefls`；12 pin/验证 profile。XP/缺 FLS 仅作**显式 profile 变体**：11 登记 TLS fallback、`_freefls` 不执行、PTD 释放差异、验证矩阵；10 不得把“必须导出”和“XP absent”当同一默认。 | [已落] §3.9.1/§4.3（01/10/11/12 行）/§4.5 第 11 项/§8.1 U4（改为“默认导出已定，XP 变体显式”）。05 的 FLS 值/回调能力两 profile 共用。 |
| **A16**（review-a M3、review-b M21、N5/N7） | **10 负责 Win32 API/参数校验/错误码/线程句柄创建（经 04 handle table）与返回**；**05 负责 02 的 start 解析、`ThreadControl`、`GuestThreadCtx`、arena 栈与线程生命周期**。10 先请 05 `prepare`，再分配 handle；约定回滚顺序；**05 返回 `ThreadControl`，10 返回 handle**。`MsgWaitForMultipleObjects`/线程端口：**10 的消息服务/`MessagePort` 负责队列与唤醒，05 负责线程等待接入**。 | [已落] §3.7.2（重写为 10/05 分工与 prepare→handle→start 顺序）/§3.7.4（MessagePort/ThreadWait 接口）/§4.2.1（伪代码拆分）/§4.3（02/10 行及表后 `ThreadWait`/`MessagePort` 约定）/§4.5 第 9 项。WinMM 边界统一用 02 的 `GuestCallFrame` + 共享 `WinmmFire`；`run_on_guest_stack` 与 10 的 `invoke_on_current_stack` 为同一操作的不同命名（05 为唯一实现）。 |
| **A25**（review-b M7） | 05 的“shim 帧 `noexcept`”**只适用于不在 guest 异常传播路径上的帧**；完整集同线程可传播 guest 异常的 shim 帧必须可展开、**不得 `noexcept`、不得 `catch(...)`**（除声明过的终止边界）；异线程/线程入口/FLS 边界终止；Stage 0 全 terminate；与 10/06/07 的 `ShimBoundary` 统一。 | [已落] §3.6 第 6 条（限定）、§5.3/§8 风险表措辞同步；§4.3（10 行）引用。 |
| **A30**（review-b M14） | Stage 0 生成 TU 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`）；仅 S0-6B 单函数/TU 子配置可保留最小 host try；**完整集/可传播 guest 异常的生成函数不得 `-fno-exceptions`**。05 的线程入口/回调边界在 runtime/shim TU；Stage 0 生成 TU 无 host EH 不等于 runtime/shim 没有终止边界；边界不得把 host 异常变成 guest catch。 | [已落] §3.3.2/§3.12（新增“Stage 0 host EH 边界”段）/§5.4；与 06/12 的 `T-EH` 判据对齐。 |
| **A19**（review-b H5/§5.4） | 完整集默认显式 fault 检查；宿主 trap 兜底；Stage 0 可 trap/terminate。栈 guard/溢出：Stage 0 terminate；完整集由 07 的 fault 边界/`FaultRecord` 处理（不恢复）。05 提供 stack guard/栈界分类接口给 07。 | [已落] §3.5（新增 `StackQuery`/07 分类接口）/§4.3（07 行）/§5.2；05 不构造 ER/CONTEXT/translator。 |
| review-a **L1** | 若 M2 保留，09 需要 05 的 `FpEnvState` 槽/访问器；M1 默认无 per-thread CW/MXCSR。 | [已落] §3.10 加 `fp_env` 槽与 M1/M2 说明；§4.1.2 `GuestThreadCtx.fp_env`；§4.3 新增 09 行；§4.5 加 09 项。09 定义 init/reset，05 只给槽位/生命周期。 |
| review-a **L3** | DShow async pin 当前不在支持范围；07/10/05 一致。 | [已落] §2.1/§3.13 保留“当前支持声明外”；若 10 的 DShow shim 不调 `IAsyncReader::Request` 则不创建；通用 `CreateThread` 不把它纳入验收。 |
| 其他中/低 | 04 `StackRegion`（M2）、`CreateThread`/`MsgWait`（M3）、`FpEnvState`（L1）、N5/N7（WinMM/`run_on_guest_stack` 命名）；review-b M7/M15/M21；H2/H10/H11 已在 A3/A9/A10 处理。 | [已落] 见上各行及 §4.5；未处理的跨模块项列在 §4.5 与本节末尾。 |

**本次仍 `[待确认]`（不替父级/别模块裁决）**：
1. FLS 回调与 `DLL_THREAD_DETACH` 的顺序：Vista+ 公开实现是 FLS 回调先于 DllMain thread detach；目标行为需 01/11 确认；WinMM 系统线程在目标是否通知 DllMain [待核]。
2. WinMM `GuestCallFrame`/`WinmmFire` 的字段/命名以 02/10 最终冻结为准（本次已按共享边界写，具体字段名待 02/10 对齐）。
3. `FpEnvState` 仅在用户选择 M2/保留 guest FP 数学代码时需要；M1 默认 `fp_env=null`。
4. Stage 0 线程核心状态选项 U3、`DynamicStack` vs host alloca U12、win64 W1–W17 实验均保持原未决（§8.1）。

**已冻结（不再待确认）**：`EhThreadState`（06）与 `ThreadExceptionState`（07）为**两个独立对象**，分别占据 05 的 `eh_state*`/`fault_state*` 槽；05 只做槽位置空/初始化与退出 hooks 调用，不拥有、不解释、不共享两者；生命周期 owner 分别是 06/07。

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块负责

1. **宿主执行栈在 4G arena**：每 guest 线程一个 arena 内栈；栈布局/对齐/大小/guard/预提交；宿主 SP 在栈上的切换；`__chkstk`/`___chkstk_darwin` 的落点；栈溢出/guard fault 的处置约束。
2. **栈形态的识别与边界**：`__alloca_probe*`/动态 alloca/fuzzy-sp/显式 ESP、guest 帧 helper、host 编译器 probe、`&local`/`&arg` 的 arena 位置。**指令模式/序言 lowering 归 03（业务）与 06/11（CRT/EH helper）**；本模块负责**函数帧的运行时形态**：`FramePlan`、稳定 frame handle、参数物化、`frame_alloca`/`frame_restore` 动态栈 helper（§3.4.1）；并给出识别清单、平台约束和接口。
3. **线程模型**：主线程、DirectSound feeder（guest `CreateThread`）、WinMM 回调线程、host-only mixer/control 线程；guest `CreateThread`/`ResumeThread`/`ExitThread` 的**线程生命周期语义**（Win32 API 外壳/参数/last-error/句柄创建归 10，A16）与线程句柄等待接入；**WinMM 回调的堆栈来源**（本模块核心）。
4. **host 回调与回调进入 guest**：同线程回调不切栈；异步/跨线程回调必须显式进入绑定线程且有边界；**异常不能跨手动栈切换**（与 06/07 的接口）。
5. **每线程 guest 状态**：`GuestThreadCtx`、guest TEB 布局与初始化、TLS/FLS 值/索引与线程退出回调、PTD 的每线程归属与**释放触发**（PTD 对象/释放由 11/guest CRT；05 只提供 FLS 值与退出回调）、per-thread `eh_state`/`fault_state`/`fp_env` 槽位与生命周期（语义由 06/07/09/11 实现）。
6. **线程退出清理**：start routine 返回、`ExitThread`、FLS callback（修复旧 AOT 丢弃回调的问题）、线程句柄 signaled、进程退出时的宿主线程收尾（不做 guest 清理）。

### 1.2 本模块不负责（交给其他模块）

| 内容 | 归属 |
|---|---|
| `guest_fn32` 类型、ABI 签名分类、thread proc/TimeProc/FLS callback 的签名判定与调用 lowering | 02 |
| 函数 prologue/epilogue 生成、动态 alloca 的站点识别/调用发射、`fs:0`/`__alloca_probe*` 指令模式改写、`__chkstk` 的 host 生成（05 提供 `FramePlan`/动态栈 helper/栈与对齐合同） | 03 |
| arena 分配器、页提交/保护、handle table、TEB/TLS 页的物理分配、栈区的分配 API | 04（本模块只提 `StackRegion`/`reserveStack` 接口要求） |
| PEB 的创建/初始化、guest 段选择子常量、`GuestEnvProfile`/启动常量表 | 01（05 只在 `GuestThreadCtx` 保存 PEB handle；不创建 PEB；不提供 guest FS/GS；段常量由 07 的 CONTEXT 消费） |
| C++ throw/catch、cleanup、`Command_Exit_Exception` 正常退出的处理、SEH4、`exception_ptr` 对象模型 | 06（本模块只定 per-thread 槽位、线程入口边界与正常退出接口） |
| 硬件 fault 捕获（VEH/SEH/signal/Mach）、guest ER/CONTEXT、translator 调用、per-thread translator 语义、栈溢出的异常码 | 07（本模块只定栈界、guard、不跨切换和 per-thread 槽位） |
| `CreateThread`/`timeSetEvent`/`Tls*`/`Fls*`/Wait*/同步原语等 shim API 的参数校验、last-error、返回码 | 10（本模块提供语义/状态/回调执行机制） |
| CRT 的 `__mtinit`/`__getptd`/`__beginthreadex`/`_threadstartex`/`_endthreadex`/`_freefls`/`_set_se_translator` 本体与替换决策、PTD 字段语义 | 11 |
| 编译参数/展开信息、构建、W 实验的 harness、两端验证 | 12 |

### 1.3 前提（引用，不重做核实）

| # | 前提 | 证据 |
|---|---|---|
| P1 | macOS arm64 已实测**同栈子集**：手动 SP 切进 arena、256 KiB 大帧（`___chkstk_darwin`）、17 层 C++ throw/catch、host shim 回调、4 个 pthread 各自 arena 栈，**30 checks / 0 failures**；自定义栈**不会自动增长**；guard 访问是 SIGBUS(10)；**异常不能跨手动栈切换**（exit 134）。win64 的 W1–W12 **未运行**。 | `stack-arena.md` §0/§1.3/§1.4 |
| P2 | 正常发行资产可靠触发的 guest 线程只有 **DirectSound feeder**（`CreateThread` 0x4B5FE4，start 0x4B5AA0，`CREATE_SUSPENDED`，`ResumeThread` 0x4B5FF1，`SetThreadPriority` 0x4B6000；关机等待线程句柄 0x4B6522）；**WinMM 定时器**（`timeSetEvent` 0x4CFB61，fptc 0x4D5E40）是条件路径（`Delay>=50ms` 才 arm，0x4D5EAB）；DShow 异步 pin（0x40261A/0x402380）取决于 DShow shim 是否调 `IAsyncReader::Request`（+0x10）；MF/CRT-`__beginthreadex`/ConcRT/计时器队列/UMS 只在 WMV/MP4 或未证实路径。 | `threads.md` §0/§1.2/§5.4 |
| P3 | TEB/TLS/FLS/PTD：PE 无 TLS 目录、无 `fs:2C`；`fs:` 2,332 条全是 `fs:0`；CRT 有两个 OS 索引（`0x55A234` getter 槽、`0x55A230` PTD 槽；正常走 **FLS**，不可用才回退 TLS），FLS 回调是 `_freefls` 0x4F0B48；PTD 0x214 字节、guest `__calloc_crt` 分配、主线程 `__mtinit` 0x4F0CE5 / CRT 线程 `__beginthreadex` / 任意线程懒分配 `__getptd_noexit` 0x4F0AB5 三条路径；DirectSound/WinMM/DShow 是 raw `CreateThread`，创建时无 PTD；`_set_se_translator` 只有主线程 2 个安装/复位点（0x4122CE/0x41389C），新线程不继承（`_threadstartex` 不复制 `+0x80`）。 | `tls-lifecycle.md` §0/§1.2–§1.5；`startup-loading.md` §1.1/§1.2 |
| P4 | 栈形态：动态 `__alloca_probe_16` 38 点/21 函数、固定 `__alloca_probe` 11 点/11 函数（**合计 49 点/31 函数**）；业务动态 alloca 全在 Ogg/Vorbis 音频簇；`fuzzy-sp` 2 业务 + 3 CRT；`and esp` 14、`mov esp,[mem]` 16；`__chkstk` 符号 0（目标用 `__alloca_probe` 家族）；GS cookie 1,144 个 epilogue 检查（含 collapsed 后 1,273）等。 | `special-stack-forms.md` §0/§1.1–§1.4 |
| P5 | 旧 AOT 现状：guest `CreateThread` 是**伪线程**（只发句柄）；音频 feeder 是 host 线程但只执行 `sub_4B6C30`（不执行 0x4B5AA0 线程体），且与主线程**共用主 TLS 数组/主 PTD**；winmm 有第二 `X86`（guest 模拟栈 + 自己的 TEB/TLS/`Seh`），回调帧由 `WinmmContext::beginFrame` 手工铺；`FlsAlloc` 回调被丢弃、没有 per-thread teardown（`_freefls` 从不执行）；`ExitThread` 等是 unimplemented；`WaitForMultipleObjects` 未 signaled 且 timeout≠0 直接 abort（并有一个针对 `sub_4D5710` 的合成特例）。 | `threads.md` §1.4；`tls-lifecycle.md` §1.5；`stack-arena.md` §1.1 |
| P6 | 旧 AOT 的宿主栈是 OS 栈（`HostCallDepth` 深度守卫；没有 host RSP→arena）；`thread-model-feasibility.md` 是旧前提（只剩音频 feeder、单线程/单令牌、伪线程、进程一份 TLS）下的评估。 | `stack-arena.md` §1.1.3；`thread-model-feasibility.md` §1 |
| P7 | 正常退出本身用 C++ 异常：`sub_412290` 在 `GetMessageA==0` 时 `0x4123C4 __CxxThrowException(Command_Exit_Exception)`、同函数 0x413551 catch；Stage 0 若不处理会退不出；`_InitBadAllocException` 启动/退出无条件执行。 | `cost-eh.md` §9.2；`startup-loading.md` §1.4.3 |
| P8 | 平台机制差异：win64 TEB 的 host 字段是 GS+0x08 `StackBase`、+0x10 `StackLimit`、+0x1478 `DeallocationStack`（未公开）；**不是** guest x86 TEB 的 +0x04/+0x08；macOS 无 TEB/SEH；两端页大小不同（macOS 16 KiB，win 通常 4 KiB）。 | `stack-arena.md` §1.2.1/§1.2.7 |

### 1.4 本模块的基线选择（设计选择，不替用户裁决）

- **主方案**：host RSP 在 4G arena 的每线程栈上；**不**为普通局部维护 arena 侧平行栈，**不**保留 guest ESP/EBP 寄存器状态。动态 alloca 的每线程 `DynamicStack`（§3.4.1）只承载动态大小块，不是普通帧的平行 ESP；是否采用该 helper 形态见 §8 U12。
- **线程**：guest 线程 = 真宿主线程（1:1）；**支持场景**是 P2 的 A 档（DirectSound，必需）和 B 档 winmm（条件）；**主方案**给通用 `CreateThread` 语义，但 MF/ConcRT/计时器队列/UMS 不实现、由 01/10 的组件门控挡住（见 §3.14）。
- **栈切换**：只在**线程入口**（主线程启动、新建 guest 线程、WinMM 回调入口）发生；**同线程 host→guest 回调不切栈**；**不在异常传播路径中切栈**；**不做嵌套的不同 guest 线程栈切换**（§3.6）。
- **每线程状态**：每个 guest 线程有独立 `GuestThreadCtx`/TEB/TLS/FLS 值/PTD 归属/last-error；**修复旧 AOT 的 TLS 共享与 FLS 回调丢弃**。
- **Stage 0**：栈/线程/TLS/FLS/PTD 生命周期**现在就做**；per-thread translator/异常状态**不做**（只留槽位与接口）；任何 guest throw/硬件 fault（包括栈溢出/线程内未捕获异常）→ terminate；正常退出由 06 决定（本模块只接进程退出）。

---

## 2. 识别策略

### 2.0 两层：构建期清单 + 运行期机制

- **构建期**（分析器，不是运行时控制流）：从 PE/IAT/vtable/调用图得到**线程/回调站点清单**与**栈形态清单**，用于：诊断、验证函数表是否覆盖被取址的 start/callback、确认哪些路径属于 A/B/C 档、给出 W/验收探针的 EA 列表。**清单不是实现开关**：运行时一律由 guest 调 `CreateThread`/`timeSetEvent`/`Tls*`/`Fls*` 等 shim 触发，**不按 EA 特判线程行为**（`decisions.md` D10、方案 §1.5/§1.8）。
- **运行期**：shim 把创建/回调请求引到本模块；本模块按 02 的函数表把 `StartAddress`/`fptc` 解析为 host 函数指针；找不到 → 响亮 abort（§5）。
- **输入数据**：PE 字节（IAT/调用/折叠块重解码）；`.lst`/`.c` 只作定位线索（D5）。构建期清单需可重生成（EA 锚，不锚 `.c` 行号）。

### 2.1 线程/回调站点清单（构建期产出，供诊断/门控）

> EA 与分类全部来自 `threads.md` §1.1.2/§5.4；本表只是设计要求的“机器可读清单”的字段示例。

| # | 线程/回调 | 创建/调度点（EA） | start/callback | 正常路径/门控 | 档 | 本模块动作 |
|---:|---|---|---|---|---|---|
| 1 | DirectSound feeder | `CreateThread` **0x4B5FE4**（`sub_4B5CF0`）；`ResumeThread` 0x4B5FF1；`SetThreadPriority` 0x4B6000 | **0x4B5AA0**；param=Sound | 启动成功路径（`_WinMain→…→0x406D86→0x4B5CF0`）；唯一必触发 | **A** | 真 guest 线程；`CreateThread` 通用语义；线程句柄可等待（0x4B6522） |
| 2 | WinMM 定时器回调 | `timeSetEvent` **0x4CFB61**（`sub_4CFB20`） | **0x4D5E40**（`fptc`） | 渲染器 EOS 分支 `Delay>=50ms`（0x4D5EAB）；当前 AOT 正常路 0 次 arm | **B** | 专用 guest 回调线程上下文 + **回调栈切换**（§3.8） |
| 3 | DShow 异步 pin | `CreateThread` **0x40261A**（`sub_4025F0`） | **0x402380** | 仅当 DShow shim 调 `IAsyncReader::Request`（+0x10 → 0x402DA0）时创建 | **B（不属于当前支持声明）** | 若 shim 不调 +0x10 则不创建；若创建，通用 `CreateThread` 可跑，但 DShow 的线程/事件契约归 10；本模块不承诺支持 |
| 4 | MF session / CRT 线程 | `__beginthreadex` **0x47B407** → CRT `CreateThread` 0x4EA437 | `_threadstartex` 0x4EA35D → 0x47B200 | 仅 `[+0x43C]==1`（WMV/MP4）；发行 MPG 不进入 | **C（不支持）** | 不实现 MF；门控见 §3.14 |
| 5 | ConcRT 调度器/线程池 | `CreateThread` **0x4EC7C8**（`LoadLibraryAndCreateThread`，9 个 start） | 0x4FC63D 等 | 仅 ConcRT；MPG 不进入 | **C** | 不实现；门控见 §3.14 |
| 6 | ConcRT 计时器队列 | `CreateTimerQueue` 0x4EF4D7、`CreateTimerQueueTimer` 0x4EF9ED | 0x4EF6E3 | 仅 ConcRT `event::wait_for_multiple` | **C** | shim 不提供真实服务；触发即响亮失败（10） |
| 7 | ConcRT UMS | 动态 `CreateRemoteThreadEx` **0x50D63E**（`[0x55F19C]`） | 0x51194F | 仅 ConcRT UMS | **C** | 不支持（10/05） |
| 8 | user32 `SetTimer`/`WM_TIMER` | 0x4B9BBB/0x4BB50B | 主线程 WndProc | 主线程消息循环；`lpTimerFunc=NULL` | **非线程** | 不得计入线程；回调仍在主线程栈上（§3.6） |
| 9 | `sub_4D5710` 渲染等待 | `WaitForMultipleObjects(2,10s)` @0x4D5743 | 无 guest 线程 | 正常 Receive；事件 +0x58/+0x54 | **非线程/宿主事件依赖** | 不新建线程；事件/时钟语义归 10；**不继承**旧的 `WaitForMultipleObjects` 0x4D5710 合成特例 |

**清单要求字段**：`kind`（创建/定时器/回调）、`api`、`site_ea`、`owner_fn_ea`、`start_ea`/`callback_ea`、`flags`（如 CREATE_SUSPENDED）、`category`（必触发/条件/不支持/非线程）、`gate`（例如 DShow 的 vtable 槽）、`evidence`（报告章节）。运行时不需要该清单决定行为；清单必须与运行期日志（线程创建/退出）可对账。

### 2.2 正常路径判定（用于验证与门控，不做运行时特判）

- **A 档（必须支持）**：DirectSound。它自身已足以否定单线程假设（`threads.md` §1.5.1）；**不能**保留旧 AOT 的“只跑 `sub_4B6C30`”特例。
- **B 档（条件）**：WinMM。需要真实 Timer 服务线程 + guest 回调上下文 + 回调栈（本模块核心）；是否进入取决于目标 `Delay` 与未来 host 的 EOS/时钟语义（10）；本模块提供能力，不把它写成“正常必然线程”。
- **C 档（不支持）**：MF/CRT `__beginthreadex`/ConcRT/UMS/计时器队列；WMV/MP4 文件路径需在 **MFSession ctor 之前**被 01/10 的门控挡住（因为 ctor 里的 ConcRT 线程可能先于 `MFStartup` 创建，`threads.md` §5.1）。**本模块提供通用 `CreateThread`，不会凭 start EA 拒绝**；拒绝必须在组件级（见 §3.14、§4.3 待确认）。
- **非线程**：`SetTimer`/`WM_TIMER`、`WndProc`、`EnumFontFamiliesExA` 等回调只能在当前 guest 线程栈上执行；不是本模块的线程。

**shim 路由（共同约定）**：
- `CreateThread`（IAT 0x51D164）/`ResumeThread`/`CreateThread` 相关 API → 10 的参数校验/句柄外壳 → 本模块 `ThreadManager`；`_beginthreadex` 的静态 guest CRT 实现（0x4EA3C2）由 11 处理（它自己调 `CreateThread`），IAT 的 `_beginthreadex` 不属于目标 MF 路径。
- `timeSetEvent`（IAT 0x51D438）→ 10 的 timer API 外壳 → 本模块 `WinmmCallbackRunner.ensurePrepared()` + 10 的 timer 服务；`timeKillEvent` 不触碰本模块栈。
- `TlsAlloc/TlsGetValue/TlsSetValue/TlsFree`、`Fls*` → 10 的 API 外壳 → 本模块 `TlsService`/`FlsService`（每线程值/callback）；**不得**把 FLS 路由到 TLS。
- `WaitForSingleObject`/`WaitForMultipleObjects` 等 → 10 的同步实现；线程句柄的可等待状态/唤醒由本模块 `ThreadControl` 提供（§3.7.4）。
- 未支持的线程/回调 API（`CreateRemoteThread*`、`CreateTimerQueue*`、`SuspendThread`/`TerminateThread` 等）→ 10 响亮失败；不落到本模块的伪实现。

### 2.3 raw `CreateThread` vs `_beginthreadex` / CRT 线程

- 目标中的 `__beginthreadex` 是**静态 CRT 的 guest 函数**（0x4EA3C2），内部 `CreateThread` @0x4EA437，start 传 `_threadstartex`（0x4EA35D）；**不是** IAT 导入的 `_beginthreadex`。IAT `_beginthreadex` 当前 AOT 未实现，且目标正常路径不经过它（`tls-lifecycle.md` §1.3.1 注）。
- 目标的 DirectSound、DShow、WinMM 回调、ConcRT 都**不**经过 `_threadstartex`；它们是 raw `CreateThread` 或 OS timer 回调；新线程 PTD 由 guest CRT 懒分配（`__getptd_noexit`）。
- 新设计：
  - `CreateThread` 实现**通用真线程**语义；`START_ADDRESS` 一定是被取址的 guest 函数（在 02 函数表中）；解析不到 → abort（不是静默返回）。
  - `__beginthreadex`（guest 静态代码）照常由 11 翻译/替换；它在 `CreateThread` 之前自己分配临时 PTD、之后由 `_threadstartex` 安装到本线程 FLS/TLS；本模块只保证新线程的 FLS 值是“初始 0、索引进程共享、退出回调”，让这套 CRT 代码能正常工作；**不**在 `CreateThread` 里替 guest 预建 PTD。
  - `_beginthreadex` 的 IAT shim（若某些模块使用）归 10/11；不把它作为目标 MF 线程的前提。

### 2.4 识别 TEB / TLS / FLS / PTD 索引与初始化

- **不要硬编码索引**：`0x55A230`/`0x55A234` 是关闭本 PE 的 CRT 全局（`__mtinit` 运行时写入），不是宿主的接口常量。新设计的 shim 提供进程级分配器；guest CRT 自行 `TlsAlloc`/`FlsAlloc` 得到索引。`0x55EF58` 等 ConcRT 索引在 C 档路径，不支持。
- **FLS 选路必须在运行期走 FLS**：目标 `__mtinit` 用 `GetProcAddress(KERNEL32, "FlsAlloc"/"FlsGetValue"/"FlsSetValue"/"FlsFree")`（0x4F0D09..0x4F0D2B）；**四个都非空 ⇒ 走 FLS 路径，FLS 回调是 `_freefls`**（`tls-lifecycle.md` §1.1.3）。新 shim 两端都必须让这四个导出可解析并**真实实现 FLS**（否则 guest 自动回退 TLS，PTD 释放语义改变）。这是 01/10 的 GetProcAddress/导出责任，本模块提供 FLS 值与回调服务。
- **主线程初始化**：01 在进入 guest 之前建立主 `GuestThreadCtx`/TEB/TLS 数组；FLS 索引/回调在 guest `__mtinit` 执行时（启动路径）由 10 的 shim 分配；PTD 由 guest `__mtinit` 用 guest 堆分配并写入 FLS 值。
- **raw 线程**：创建时 TEB/TLS 数组全 0、FLS 值全 0；若 guest 调到 CRT 的 `__getptd_noexit`，它用**进程级 FLS 索引**在本线程槽上懒分配 PTD；线程退出时 FLS 回调 `_freefls` 0x4F0B48 释放它。
- **PTD 字段识别**：本模块不解析 PTD 字段；只按 `tls-lifecycle.md` §1.2.2 给出数据的引用（§4.4 表），读写归 06/07/11。`_threadstartex` 只复制 `+0x54/+0x58/+0x04`、**不**复制 `+0x80`（translator）——新线程 translator 默认 NULL 是目标语义，不是特例。
- **构建期清单**用于：确认 `__mtinit` 确实会经 GetProcAddress 走 FLS；确认 `_set_se_translator` 只有主线程安装点；确认 `_freefls` 是 FLS 回调；确认 raw 线程 start 闭包没有直接 `__getptd`（静态下界，运行期可懒分配）。这用于验证/探针，不用于运行时分支。

### 2.5 栈形态识别清单（本模块的“栈侧”识别；lowering 归属另注）

| 形态 | 事实/数量（引用） | 归属 | 本模块要求/处理 |
|---|---|---|---|
| 固定 `__alloca_probe`（0x4E7480） | 11 点；每站 `mov eax,imm`；函数序言 | 03 发射；05 的 host 帧/探测处理 | 视为 guest 帧分配/探测模式，**不**把 helper 本体当普通过程翻译；映射到 host 帧/宿主编译器 probe；host 栈在 arena |
| 动态 `__alloca_probe_16`（0x4EEB20） | 38 点/21 函数；EAX 运行时计算；13 个业务函数在 Ogg/Vorbis | 03 发射；**05 动态栈 helper**（`frame_alloca`/`frame_restore`，§3.4.1） | 16 字节对齐、循环累积、`mov reg,esp` 取新缓冲地址；**不能用**“全函数一个 alloca”；host 栈/DynamicStack 在 arena（本模块） |
| `fuzzy-sp` 模板 | 2 业务（`sub_479A80`/`sub_4B0360`）+ 3 CRT（`__except1/2`/`__87except`）；`and esp,-16`/`mov esp,ebx`/`mov ebp,[ebx+4]`；`sub_4B0360` 取 `lea [ebx+8]` | 03（业务）、06/11（CRT）；05 的 FramePlan/物化 | 机械识别并重写为 host 对齐帧；`&arg` 经 `frame_materialize_arg` 物化到 arena（本模块保证栈在 arena/16 字节对齐） |
| 显式 `mov esp,[mem]`/`xchg esp`/`and esp` | 16 个 `mov esp,[mem]`（EH/CRT）、`__alloca_probe` 的 `xchg`、14 个 `and esp` | 06/11（EH/CRT helper）；业务 only fuzzy-sp | 不模拟 guest ESP；由 03 拒绝未识别业务形态；06/11 替换相应 helper |
| GS cookie（`0x559A68`、`sub_4E73EB` 1,144+） | 业务自洽；`cookie ^ EBP`；无外部语义 | 03/04/11 | 建议稳定 frame base handle（不能用动态 alloca 后的 RSP）；是否保留 GS abort 归 03/11；本模块只保证 frame base 在 arena |
| host 编译器 probe | win64 `call __chkstk`；macOS `call ___chkstk_darwin`（`special-stack-forms.md` §1.7） | 03/12（编译参数） | host 栈在 arena + 正确 host TEB/栈界，probe 必须能跑（W3） |
| 回调/帧 helper | 该目标没有调用 `__chkstk` 符号；帧由 EH/SEH helper、fuzzy-sp、alloca 形成 | 06/11/03 | host 栈帧是 host ABI 帧；不保留 guest 返回地址/EBP 链的语义（除 03 识别的取址） |

**识别口径**：
- 构建期用调用目标/模式识别（`call 0x4E7480/0x4EEB20`、`and esp,imm`、`mov esp,<reg/mem>`、`pushad/popad` 等）产出**站点清单**；站点按“函数 + 形态”归类，**不按单个 EA 特判**（D10/方案 §1.8）。
- 对“未识别/不支持的栈形态”：03 在**生成期**响亮 abort（不是运行时静默）。本模块接受 03 的 `StackSurface` 报告：若任何被生成的函数需要 guest ESP/EBP 状态、或需要未物化的取址参数，必须在该报告里失败，不在本模块运行时兜底。
- 取址：`&local`/`&arg`/`this`/varargs/按值结构体/编译器临时物化由 03 按 `&` 需求生成到 host 栈（arena）或 arena 固定物化区；本模块保证 host 帧在 arena，**低 32 位即 guest handle**（4G 对齐由 04/01 保证，本模块不决定基址）。
- 元数据要求：`StackSurface` 需要知道（a）哪些函数有动态 alloca/固定 probe/fuzzy-sp/显式 ESP；（b）哪些局部/参数被取址；（c）函数是否 EH 可见对象。这些由 02/03 提供；05 不需要理解 C++ 类型。

### 2.6 平台差异（识别侧）

| 项 | win x64 | macOS arm64 |
|---|---|---|
| host 栈界元数据 | host TEB（GS）+0x08 StackBase/+0x10 StackLimit/+0x1478 DeallocationStack；**不能**用 guest x86 TEB 的 +0x04/+0x08 | 无 TEB；仅本模块 `StackDesc` 与 host 线程栈/信号 |
| 编译器 stack probe | `__chkstk`（依赖 host StackLimit；W3/W10） | `___chkstk_darwin`（本机实测可在自定义栈上跑） |
| 栈溢出/guard fault | PAGE_NOACCESS → AV（未提交）；PAGE_GUARD → 0x80000001（本模块**不用**它自动增长）；异常 dispatch 的 TEB 栈界检查（Wine/DynamoRIO 证据，正式 Windows 待 W4/W10） | PROT_NONE/未提交 → SIGBUS（实测）；signal/`sigaltstack` 由 07 |
| 异常/展开 | host C++ x64 表驱动；guest SEH/translator 由 06/07 承载 | libc++abi/libunwind DWARF/compact unwind；无 SEH；guest SEH/translator 由 06/07 承载 |
| 4G 基址 | 原型 `0x100000000` 可用（未复跑）；可 `VirtualAlloc2` 对齐 | 本机 `0x100000000`/`0x200000000` 不可用，`0x300000000` 可用；不能硬编码 |
| 页大小 | 通常 4 KiB | 16 KiB（guard/栈对齐按 OS 页） |

---

## 3. 生成 / 运行期设计

### 3.1 总体形态

- 生成代码 = host C++ 函数（02/03）；**没有 guest ESP/EBP**。宿主编译器分配 host 帧；因为 host RSP 位于 arena，普通局部/取址局部都在 arena，`&local` 的低 32 位天然是 guest handle（`stack-arena.md` §1.3 方向、`special-stack-forms.md` §1.7）。
- 一个 guest 线程 = 一个 host 线程 + 一个 **arena 执行栈** + 一个 guest TEB + TLS/FLS 值 + 可选的 guest CRT 对象（PTD 等）。
- host 线程在**进入 guest 之前**的栈是自己的 OS 栈；进入 guest 后宿主 RSP 在 arena 栈。**OS 栈只在 thread wrapper/服务循环/主线程启动前使用**，不在其上执行 guest 代码。
- 需要 host 回调进入 guest 时：
  - 若当前 host 线程已绑定同一个 `GuestThreadCtx` 且当前 RSP 已在该栈上：**普通 host 函数调用，不切栈**；
  - 否则必须由**绑定了 guest 线程的宿主线程**通过显式入口切栈进入；入口是异常边界（§3.6）。
- 不使用 guest `fs`/`gs` 基址作为运行时机制（§3.9 的 TEB 处理；`fs:0` 的 EH 注册由 03/06 处理）。

### 3.2 栈布局、大小、guard、预提交、增长

**布局**（每线程一个 block；全部在 4G arena 内，4G 基址由 04 提供）：

```
        high address
        ┌──────────────────────────────┐  stack_top           （16 字节对齐；TEB.StackBase）
        │       usable stack            │  ← host RSP 从这里向下
        │  (pre-committed, R/W)         │
        │                               │
        ├──────────────────────────────┤  usable_low          （TEB.StackLimit）
        │       guard                   │  PROT_NONE / PAGE_NOACCESS（≥1 OS 页，默认 64 KiB）
        ├──────────────────────────────┤  region_low（host TEB DeallocationStack 候选）
        │  (可选未提交/保留间隙)         │
        └──────────────────────────────┘
        low address
```

- **`StackDesc`**：`region_low`、`guard_bytes`、`usable_low`、`top`、`usable_bytes`、`guarantee_bytes`、`host_base`、`host_top`、`owner`；由 04 分配/释放。**04 接口（A8）**：`Arena::reserveStack({usable_bytes, guard_bytes, align}, &StackRegion)` 返回 **`StackRegion{base, guard_base, usable_low, top, usable_bytes, guard_bytes, host_base, host_top}`**（04 的 `reserveRegion`/`commit`/`protect` 是底层实现；05 **消费** `StackRegion`，不自行从 base 推算）。**P4 映射**：`base` 是 **guard 起点**（`guard_base == base`），`usable_low = base + guard_bytes`；`StackDesc.region_low = StackRegion.base`（guard 起，只用于 guard/protect/DeallocationStack 候选）、`StackDesc.usable_low = StackRegion.usable_low`、`top = StackRegion.top`、`usable_bytes = StackRegion.usable_bytes`、`host_base = StackRegion.host_base`、`host_top = StackRegion.host_top`。**TEB `StackLimit` = `usable_low`（不是 base）；`StackBase` = `top`；guard 不计入可用栈**（§3.3.3/§3.9.2）。host 指针只在宿主结构里，绝不进入 guest 可见结构/guest 内存。动态 alloca 另用每线程 `DynamicStack`（§3.4.1），同样由 04 在 arena 内分配（可与栈区分开申请、单独 guard/容量检查）。
- **大小**：
  - 主线程 reserve = 01 从 PE OptionalHeader `SizeOfStackReserve` 取（本文件不硬编码；旧布局的 1 MiB 只是线索）。
  - `CreateThread(dwStackSize=0)` ⇒ 用 PE 默认栈大小（Win32 语义）；`dwStackSize!=0` 时用请求值决定栈块的大小（本模块把整个 usable 预提交；`STACK_SIZE_PARAM_IS_A_RESERVATION` 0x10000 的“初始提交/预留”区别在预提交模型下主要落到失败点/错误码，10 按文档解释并向本模块传参）；保证 ≥ 实现下限 `kMinStackBytes`。目标实际调用 `dwStackSize=0`。
  - **host 帧余量**：宿主 ABI 帧可能比 guest x86 帧大（保存寄存器/shadow/对齐/helper 内联）。设计分配 `effective_usable = align_up(max(requested, kMinStackBytes), os_page) + kHostFrameSlack`；`kHostFrameSlack` 默认 `256 KiB`（[设计选择]，以 W3/W8 校准；可改为 0）。**TEB StackBase/Limit 与 guest `GetCurrentThreadStackLimits` 均报告 effective 的边界**；这意味着 guest 实际可用的栈比 Windows 上同样请求略大——只影响栈溢出错误路径，正常路径无目标依赖，登记为显式偏差。**不**把 host 余量放在 guest StackLimit 之下（避免 guest 的 StackLimit 与真实可用区不一致）。
  - 栈上限：不设固定硬上限；04 分配失败 ⇒ `CreateThread` 返回 0 并设 `ERROR_NOT_ENOUGH_MEMORY`（或 04 定义的错误），不 abort（除非内部不变量失败）。W9 可校准。
- **对齐**：`top` 16 字节对齐（win64 与 AAPCS64 都要求 16）；栈区起址按 OS 页对齐。生成的 host 帧由宿主编译器按 ABI 对齐；guest 语义需要的 16 字节对齐（fuzzy-sp/D3DX/Wow 等）由 03 在 lowering 中保证，本模块保证栈本身和对齐不破坏（`special-stack-forms.md` §1.2.4/§1.7）。
- **guard**：底部 `guard_bytes = max(os_page, 64 KiB)` 的 **NOACCESS**（win `PAGE_NOACCESS`，mac `PROT_NONE`）；**不使用 `PAGE_GUARD`**（它是一次性异常且不自动 commit；本模块不做系统式增长）。guard 之下/之外是 arena 的未提交/保留空间；相邻线程栈之间各有自己的 guard（04 布局时不得让两个栈紧贴成一个 guard）。
- **预提交**：整个 `usable` 区一次性 commit + 可读写（V8 自定义栈做法）。**不依赖 OS 自动增长**；不响应 guard fault 去 `mprotect`/commit 下一页。`usable` 内所有页在 04 中登记为 `RegionKind::Stack` 且 committed（guest 指针经访存 helper 访问这些页时不会因“未提交”被拒）。
- **释放**：只有线程完全退出（不在此栈上执行）、且无外部 guest 引用时才释放（§3.7）。主线程栈到进程结束；WinMM 上下文到服务停止/进程退出。
- **统计**：栈的 address space 预占在 4G arena 内；物理页按触达；04 负责 4G 基址与区域账本。**不**在栈上放 host 的 `alloca` 之外的特殊区（guest frame 元信息属于 host ABI 帧，不是 guest 可见对象；方案 §1.3 的限定）。
- **不使用 OS 栈作 guest 栈**：不允许“主线程继续在 OS 栈、只给新线程 arena 栈”的混合（那会让 `&local` 在非 arena 的线程上不是 handle，破坏语义）；主线程也在启动前切到 arena（本机 macOS 同栈子集已验证）。

### 3.3 宿主 SP 切换与 host 栈界（win64 / macOS）

#### 3.3.1 切换点（有限且显式）

| 入口 | 从 | 到 | 是否异常边界 | 备注 |
|---|---|---|---|---|
| 主线程启动 | OS 启动栈 | 主线程 arena 栈 | 是（顶层；异常 → terminate） | 在 01 完成装载/宿主初始化、进入 guest entry 之前 |
| 新建 guest 线程（`CreateThread`） | 新 host 线程的 OS 栈 | 该线程 arena 栈 | 是（线程入口；未捕获异常 → terminate） | host 线程 wrapper 先等挂起门（OS 栈），再切栈运行 start+FLS |
| WinMM 回调入口（§3.8） | Timer 服务线程 OS 栈 | WinMM guest 回调上下文 arena 栈 | 是（回调入口；未捕获异常/fault → terminate） | 每次回调一次进入/退出 |
| 线程退出/回调返回 | arena 栈 | 原 OS 栈 | 是（退出边界） | 先跑 FLS，再切回；切回后释放栈 |
| 同线程 host→guest 回调 | 当前 arena 栈 | 同一栈 | 否（普通 host 调用） | 例如 WndProc、COM vtable、shim 同步回调 |

**不做**：
- 不在异常传播路径中切换；
- 不在 `catch`/cleanup/landing pad/析构中切换；
- 不在信号/VEH 处理器中切到别的栈再继续执行（07 只在故障栈/altstack 上做安全终止或按 06/07 合同恢复；不能把“切栈”当作异常恢复机制）；
- 不做“从 guest 线程 A 的 arena 栈直接切到 guest 线程 B 的 arena 栈”的嵌套切换；跨线程的 guest 回调应投递到 B 自己的宿主线程执行（WinMM 是专用线程；其他组件另行设计），否则响亮失败（§3.6）。

#### 3.3.2 切换机制

- **host 栈切换原语**：`HostStackSwitch::enter(StackDesc, entry, arg)` 保存宿主 callee-saved 寄存器/返回栈指针，切到 `stack.top`，按 ABI 建立调用（win64 shadow space）并调用 `entry(arg)`；返回时恢复。实现为平台汇编 stub（win64 保存 RBX/RBP/RDI/RSI/R12–R15/XMM6–XMM15；arm64 保存 x19–x28、d8–d15，见 `stack-arena.md` §1.3.2/§1.4.1）；在 stub 之外不依赖 unwind 穿越切换点。
- **为什么用显式 stub（两端）**：新建 guest 线程可以（macOS）用 `pthread_attr_setstack` 把 OS 线程直接建在 arena 栈上（`stack-arena.md` 实验用过；本设计**不**把它作为主路径，因为主线程与回调仍要切栈，统一一种模型更少分支）；win64 的 `CreateThread` 不能指定栈基址。macOS 若后续把“新建线程”改用 `pthread_attr_setstack`，是纯实现优化，不改变 guest 语义（仍须处理 FLS/退出/句柄）。
- **切换的栈对齐**：entry 调用前 `SP` 按平台 ABI 对齐（win64 调用前 16、arm64 16）；stub 内 `sub rsp,32` shadow space（win64）。**TEB StackBase/Limit 设置的是 usable 区**（不含 guard）。
- **异常边界**：`HostStackSwitch::enter` 的 `entry` 必须是**非传播/终止边界**（可 `noexcept`；这只允许用于这种不在 guest 异常传播路径上的边界，A25）；完整集里任何逃出的 host/guest C++ 异常都在**arena 栈内**被捕获 → 统一 terminate/诊断（Stage 0 生成 TU 关闭 host C++ EH、由 06/07 终止桩处理，见 §3.12；完整集按 06/07 对“未捕获异常”的语义处理；**不得**让 host unwinder 去穿过栈切换）。在 macOS 上这就是 `cross_switch_test` 的边界约束（实测 exit 134）。
- **主线程**：01 调 `ThreadManager::acquireMain` 建 ctx/TEB/栈；`HostStackSwitch::enter` 后调用 guest entry。guest entry 正常结束（若返回）则退出栈切换并进入宿主进程退出；正常路径由 `ExitProcess` 直接结束，不回到 OS 栈做 guest 清理。
- **线程退出边界**：start routine 返回后仍在 arena 栈上依次做 FLS 回调、记录退出码、通知句柄；然后 `HostStackSwitch::leave` 回到 OS 栈，**再**释放栈/TEB/TLS；不能让 arena 栈的帧在栈释放后被引用。

#### 3.3.3 host TEB 栈字段（win64 专属）

- while RSP 在 arena 栈上（或被切到 arena 栈后），必须在 **host 的 GS 指向的 TEB** 里设置：
  - `+0x08 StackBase = stack.top`；
  - `+0x10 StackLimit = stack.usable_low`；
  - `+0x1478 DeallocationStack = stack.region_low`（**未公开字段**；以 W10 结果为准；若 W10 证明应取 `usable_low`/其它地址，只改 `HostStackBounds` 的填充）。
- 进入时保存原值，退出（回 OS 栈）时恢复。**主线程若一直待在 arena 栈至进程结束，则无需恢复**；但任何回调/线程退出都必须恢复，且必须有断言（恢复后等于保存值，`stack-arena.md` §1.4.1 W2）。
- 这三个字段**只属于 host TEB**；**不要**把 guest x86 TEB 的 +0x04/+0x08 常量抄到 host（`stack-arena.md` §1.5 第 5 点，旧 `image.cpp` 的 32 位偏移是 guest TEB）。
- 为什么需要：`__chkstk` 的 `StackLimit` 不变式、异常 dispatch 的 `EstablisherFrame ∈ [StackLimit, StackBase]` 检查（Wine 旧实现与 DynamoRIO/Win8.1 证据，**Windows 实际行为待 W4/W10**）。不设置可能使 host C++ EH/SEH 在 arena 栈上被拒（`EH_STACK_INVALID`）或 `__chkstk` 探测错范围。
- **guest TEB 与 host TEB 是两份**：guest TEB（§3.9/§4）在 arena 里、只给 guest 可见 API/上下文；host TEB 是 OS 的。两者字段名相同但偏移不同，必须由不同结构/常量表管理（防止再次混淆）。
- **macOS**：无 TEB；host 栈界由本模块的 `StackDesc` 维护；`___chkstk_darwin` 不依赖 TEB（本机实测可运行）；异常/unwind 用当前 RSP/展开表。

#### 3.3.4 `GetCurrentThreadStackLimits` / `SetThreadStackGuarantee`

- 作为 **guest 可见 Win32 API**（D2），由 10 的 shim 实现，**不**透传宿主系统：
  - `GetCurrentThreadStackLimits(Low,High)`：写当前 guest 线程 `StackDesc` 的 `usable_low`/`top`（effective 边界）；host 该 API 返回系统栈边界（`stack-arena.md` §1.2.6），不能透传。
  - `SetThreadStackGuarantee`：按文档解释输入/返回先前值；只记录 `guarantee_bytes`（用于 guest 可见返回值/错误），**不**用它保护 arena（预提交+guard）；若请求大于栈可用大小按 Win32 文档返回失败/不修改。目标正常路径未调用这两个 API（静态下界，[待核]），但 shim 语义必须自洽，防止未来路径或探针读到宿主 OS 栈。
- **本模块内部不调用 host 的 `GetCurrentThreadStackLimits`/`SetThreadStackGuarantee`** 来验证 arena 栈；如果 host 库调用它们，结果可能仍是 OS 栈（W12 记录），这不影响 guest 语义，但要在 W12 评估是否有宿主库依赖。

### 3.4 `__chkstk` / `___chkstk_darwin` / alloca / fuzzy-sp（本模块的约束）

- 目标二进制**没有** `__chkstk` 符号；它的固定/动态探测是 `__alloca_probe`/`__alloca_probe_16`（`special-stack-forms.md` §1.3）。**宿主编译器**会为大帧/ `alloca` 生成 `__chkstk`（win64）/`___chkstk_darwin`（macOS）；两者都要在 arena 栈上可用（W3；macOS 已在 `stack-arena.md` §1.3.3 测过 256 KiB 帧）。
- **alloca**：
  - 03 识别动态 `__alloca_probe_16` + 后续 `mov reg,esp`，通过 05 的 `frame_alloca`/`frame_restore`（§3.4.1）得到 16 字节对齐的 guest handle；固定 probe 由 03 丢弃/映射到 host 帧，host 编译器按需发 probe。
  - 动态 alloca 块放在 arena 的每线程 `DynamicStack`（bump 区，预提交/容量检查），不是普通局部帧的平行 ESP，也不保留 guest ESP 状态；循环内/多次 alloca 累积，函数退出 `frame_restore`。
  - 若 03/09 不能对某站点 lowering，生成期 abort；**本模块不提供“平行 ESP”兜底**（除非 §8 的 fallback 被选中）。
- **fuzzy-sp**：03 重写序言/尾声，保持 16 字节对齐和 `&arg` 物化；本模块不模拟 EBX/EBP 保存的栈指针；`mov esp,ebx` 等不保留为 guest 状态。
- **显式 ESP/EBP**：EH/CRT helper 的 `mov esp,[mem]`/`xchg` 等由 06/11 替换/内建；业务中若出现未识别形态，03 abort。**不**在运行时维护 guest ESP/EBP。
- **GS cookie**：不是本模块语义；若 03/11 保留 `cookie ^ frame_base`，frame base 必须是**稳定**的 arena handle（入口捕获；不能在动态 alloca 后取 RSP）；本模块保证 frame base 在栈内且不移动（除 alloca 动态下移；稳定 handle 取入口值）。
- **host stack protector**（`___stack_chk_guard`/`/GS`）：是 host 自己的保护，不是 guest cookie；12 决定编译参数；若保留，它只在 host 栈破坏时 terminate，不影响 guest 语义。不要把它当作 guest GS。
- **栈探测与 guard 的交互**：预提交时 host probe 不会命中未提交页；若超过 usable 底部，probe 命中 NOACCESS guard → host fault。host `__chkstk` 的 `StackLimit` 设置见 §3.3.3；W3/W9/W10 验证。

#### 3.4.1 `FramePlan` 与动态栈 helper（与 03 的接口；05 拥有运行时行为）

03 草案把帧计划与动态栈 helper 交给 05（`03` §3.9/§4.2 的 `frame_base`/`frame_alloca`/`frame_restore`/`frame_materialize_arg`）。本模块按此分工给出设计，**不**在 05 里做 C++ 类型/SSA；只提供帧布局、稳定性、对齐和 arena 物化。

- **普通帧**：host C++ 帧在 arena 栈；guest 的 `[ebp+disp]` 由 03 按 `FramePlan` 映射为 SSA 值/物化槽；`[esp+disp]` 在分析期归一化为帧槽/参数槽（`03` §3.9）。生成物没有 guest ESP/EBP 变量；`[esp+disp]` 不产生 guest 栈写。
- **`FramePlan`（05 规划、03 消费）字段**（与 03 草案一致，具体命名由实现定）：`extent_lo/extent_hi`、物化槽集合（`Ssa`/`Materialized`/`ArgMaterialized`）、稳定 `fh` 获取方式、对齐（`max(guest 要求, 宿主 ABI 16)`，含 fuzzy-sp 16）、参数物化（`&arg`）、动态栈 `mark/restore`、主方案/fallback 标志。**`extent` 是包络**：覆盖声明栈分配 + 所有被发射 code region 的 EBP/ESP 访问 + 06/11 helper 自身栈效应；`frame_size` 不是完整帧大小（`__SEH_prolog4` 的 `push 0x14` 不是 `[ebp-0x24]` 的上界，`cost-eh.md` §9.3）。
- **稳定 frame handle `fh`**：函数入口捕获、整个函数生命周期内不变（动态 alloca/循环不改变）的 32 位 handle；用于 GS cookie 自洽检查与物化槽偏移。主方案用宿主栈上的一个 `FrameAnchor`：03 在函数入口声明（或由 05 的 `frame_base` 返回）；**不能**用动态 alloca 后的 host RSP 作 `fh`。03 草案写 `frame_base()`；若需显式 anchor 参数，签名与 03/12 确认（见 §4.5）。
- **动态 alloca**：`frame_alloca(size, align)` 返回 16 字节对齐的 guest handle；重复/循环调用**累积**；`frame_restore(mark)` 在函数退出（或 03 指定的作用域）恢复。实现采用**每线程一个 `DynamicStack`（arena 内、04 分配、预提交 + 容量/guard 检查）的 bump 区**，`mark` 是调用前的游标。它**不是**普通局部帧的平行 ESP，也不保留 guest ESP 寄存器状态：只服务动态 alloca 块，普通局部/取址局部仍用 host 栈。溢出/越界 → Stage 0 terminate；完整性归失败/07；不支持 `_resetstkoflw` 式恢复。该区在函数/线程生命周期上由 `FramePlan` 的 mark/restore 和线程退出释放。
  - **备选**（需 03/12 明确，未采用为主方案）：若允许在生成函数内使用宿主 `alloca`/VLA intrinsic（host 栈在 arena，函数返回自动恢复），则不需要 `DynamicStack`；但这与 03 当前“禁止 host alloca/VLA”的生成约束冲突，且“在辅助函数里 alloca 返回后失效”是一个真实陷阱。本文件按 03 的 helper 分工采用 `DynamicStack`（§8 U12）。
- **参数物化**：`frame_materialize_arg(...)` 由 05 提供；`&arg`（含 fuzzy-sp `sub_4B0360` 的 `lea [ebx+8]`）必须在 arena 内有稳定、对齐的副本；生命周期=本次调用；返回槽/按值结构体/varargs 的物化与 02/03 共同定义（`03` §3.9；`special-stack-forms.md` §1.2.4）。
- **固定 probe**：03 丢弃 guest `__alloca_probe` 探调用；host 帧按 extent/声明的栈用量保留（避免宿主把大帧缩得太小）；host 编译器的 `__chkstk`/`___chkstk_darwin` 仍需在 arena 栈上可跑（§3.3-§3.4）。
- **07 对 guest SP/FP/BP 的表示**：主方案不保留 guest ESP/EBP 寄存器；07 的 `CONTEXT` 若需要 guest ESP/EBP，可把 host SP/FP 的低 32 位当**派生近似**（同栈模型下是宿主栈/宿主 frame 的值，不是精确 guest 值）；精确值由 03 的 state thunk/site 信息提供。05 不另设 guest SP/FP/BP 状态；这与 07 §4.4/§3.4 的“Exact/Derived/Unknown”分级对齐。
- **与 06 的帧 extent**：06 的 EH handler/cleanup 若保留，其 EBP 访问也进 `FramePlan`；05 负责 frame extent 包络、稳定 `fh`、eventual `frame_alloca`/`frame_restore` 的顺序；06 的 prologue helper 栈效应（`__SEH_prolog4` 等）计入 extent，05/06 确认（`06` §3.9/§4.4）。

### 3.5 栈溢出 / guard fault / 终止

- 因为栈是手动 arena 栈，**不存在**系统式“从保留区自动 commit + 移动 guard”的行为；**不实现 grow**。溢出表现是：host 访问/探测 guard（NOACCESS）或未提交页 → 宿主 fault（win AV；mac SIGBUS，实测；PAGE_GUARD 不用）。
- **Stage 0**：guard/溢出是**终止事件**。允许的最简实现是让宿主裸崩溃（`cost-eh.md` §9.6 的 0–2 人日档），但本模块要求至少保证 guard 页存在、不会静默写坏相邻区域；若 07 提供了最小 fault 捕获，则按统一退出码/日志终止（诊断属于 07，不在本模块造异常对象）。
- **完整集（A19）**：目标没有 `_resetstkoflw`；栈溢出在目标 Windows 通常走 `EXCEPTION_STACK_OVERFLOW`/UEF，不能恢复。本设计仍把 arena 栈溢出视为 fatal；07 的完整集默认显式 fault 检查（`FaultRecord`/`FaultSiteDesc`）与宿主 trap 兜底；若 07 想把 guard fault 合成 `0xC00000FD` 给 UEF/诊断，本模块只提供 `StackDesc`/guard 识别所需的边界；**不**承诺恢复。提示：在 guard 上运行的 fault handler 需要 `sigaltstack`/VEH 安全路径，归 07（`cost-fault-bridge.md` §2.5/§3）。
- **05→07 的栈分类接口（推荐 `StackQuery`）**：给定 fault 的 guest/host 地址，05 回答：是否落在某 guest 线程的 guard（→ stack overflow，Stage 0 终止 / 完整集走 07 的 `FaultRecord`）、usable 栈、或非栈；返回所属线程/`StackDesc` 边界/guard 地址范围。结果 kind 与 07 的 `FaultClass` 对齐（`NotStack` / `StackUsable` / `StackGuard`；`StackGuard` → 07 `FaultClass::StackGuard`），07 用它填 `FaultRecord`/分类并决定终止；05 **不**构造 guest ER/CONTEXT/异常对象、不决定异常码（除提供 guard/栈界）。Stage 0 的 guard/溢出直接终止；完整集也不恢复。
- **故障策略投影（P5）**：05 不自建 `Mode`/`FaultPolicy`/`CheckPolicy` 真源。若需要读取：**Stage 0** = 07 `FaultPolicy::Stage0_Terminate`、12 `Mode=Stage0`、`CheckPolicy=Unchecked`（默认）/可显式覆盖；**Full** = 07 `FaultPolicy::Full`、12 `Mode=Full`、`CheckPolicy=Checked`（默认）。07 的 `FaultPolicy` 是 12 `Mode` 的投影（07 FB-D5）；05 的 `StackQuery` 在两种投影下都只返回 guard/usable/非栈地址分类，是否构造 `FaultRecord`/如何终止由 07 的 `FaultPolicy` 决定；05 不因 `Mode` 改变栈分类。
- **阈值偏差**：host 帧 + `kHostFrameSlack` 可能使实际溢出点与目标 Windows 的 1 MiB/请求大小不同；这是错误路径偏差，登记（§8 U6）。
- **非栈内存 fault**（guest 非法指针）归 07；本模块不拦截。**stack 页的可访问性**由 04 的提交账本 + guard 保护；访存 helper 访问栈应通过（注册为 Stack region）。

### 3.6 host 回调与回调进入 guest（异常边界）

**回调分类**：

| 类型 | 例子 | 当前 RSP | 本模块处理 |
|---|---|---|---|
| **同线程 host→guest 回调** | `DispatchMessageA` → WndProc 0x4B92F0；COM/vtable 回调；`EnumFontFamiliesExA` 回调 0x45EAC0；shim 内调用 guest callback | 已在当前 guest 线程 arena 栈 | **不切栈**；普通 host call；host unwinder 可穿过 host shim 帧（06/10 保证 shim 帧有展开信息且不误吞）；guest 异常最终由同线程的 guest EH 处理或到线程入口 terminate |
| **异线程/异步回调** | WinMM `TimeProc`（服务线程）；未来可能由 host 服务线程回调 guest | Timer 服务线程 OS 栈 | 目标 guest 线程必须有**已绑定**的 `GuestThreadCtx`；在入口**切到该线程 arena 栈**；入口为异常边界；**不接受**从另一个 guest 线程的 arena 栈内嵌套切到本线程 |
| **线程 entry** | `CreateThread` 起点；主线程入口 | OS 栈 | 同上：切栈；入口是线程顶层边界 |
| **host-only 线程** | 音频 mixer、control WS 等 | OS 栈 | **不得执行 guest 代码**；`currentThreadCtx()==nullptr`；若要回调 guest，必须由绑定了 guest ctx 的线程执行或明确投递到其线程 |

**规则**（必须由 10 的 shim 调用点遵守）：
1. 回调的**归属 guest 线程**由 shim API/对象语义明确指定（例如 WndProc 属于主线程；WinMM 属于 WinMM 回调上下文）。不能“当前是谁就在谁上面跑”地猜。
2. 同线程回调不切栈；若 host 调用者不在该 guest 线程的栈上（例如 host-only 线程），**不能**直接调，必须投递/拒绝（D2 下 host 系统回调不代表 guest 线程语义）。
3. 异线程回调进入前：`ThreadManager::enterBoundThread(ctx, fn)`；若当前 host 线程已绑定另一个 guest ctx、或 RSP 已在另一个 guest 线程栈上 ⇒ **响亮失败/abort**（不做嵌套 arena→arena 切换）。WinMM 服务线程只绑定 WinMM ctx；回调期间 `currentThreadCtx()` 指向它，返回后清空（服务循环自己不在 guest ctx 下）。
4. **异常边界（A30 相关）**：异线程/线程入口的 `enter` 在 arena 栈内是终止边界（线程入口/异线程回调不返回异常给 OS 栈）。Stage 0：生成 guest TU **关闭 host C++ EH**（12/06 的 `T-EH`）；guest throw/fault 由 06/07 的终止桩处理，不经 host throw；边界在 runtime/shim TU（若该 TU 也关闭 host EH，则用平台终止、无 C++ catch；若保留 host EH，只捕获 host 内部异常并终止，**不得**转成 guest catch）。完整集：生成 TU 不得 `-fno-exceptions`；边界捕获未捕获的 guest 异常族并终止，不向 OS 栈传播；**不要在更外层（OS 栈）catch 后继续**。
5. **不跨切换**：`enter` 返回时其调用栈必须完整（正常返回/已终止）；不允许用 C++ 异常跨 `enter` 返回，也不允许 06 的 landing pad 把 `enter` 的调用者当作可展开帧。06/07 的异常端点必须都在同一栈内（同线程）或终止（异线程）。
6. **host shim 的异常隔离与 `noexcept` 边界（A25）**：host shim 自身抛出的 `std::bad_alloc`/宿主异常不得被 guest `catch(...)` 接住（方案 §1.6/`cost-fault-bridge.md` §2.5）。**`noexcept` 只允许用于不在 guest 异常传播路径上的 shim 帧**（host-only 服务、异线程入口/FLS/线程退出边界、Stage 0 全 terminate 路径）；**完整集同线程可传播 guest 异常的 shim 帧必须可展开、不得 `noexcept`、不得 `catch(...)`**（除声明过的终止边界）；10 的 `ShimBoundary` 与 06/07 统一。这需要 10 的生成/手写 shim 遵守，05 只提出契约。
7. **调用者返回地址**：host 回调/线程 entry 的返回地址是 host 地址，不是 guest EA；不能把 host 栈帧当作 guest 可观察的返回地址/EBP 链。`&arg` 等由 03 物化；fuzzy-sp 的 retaddr 副本不保留语义（`special-stack-forms.md` §1.2.2）。
8. **信号/VEH**：07 的 fault handler 不得把“切栈”当异常恢复；如果终止，须在故障线程/altstack 上安全终止，不能回到 OS 栈继续（§3.5、§3.3.1）。
9. **WinMM 回调**：按异线程规则；见 §3.8（这是本模块的核心实现）。

### 3.7 线程模型与生命周期

#### 3.7.1 线程种类

| 种类 | 谁创建 | guest 执行 | 是否 guest 线程（有 ctx/TEB） | 生命周期 |
|---|---|---|---|---|
| 主线程 | 进程/宿主启动 | 从 `entry` 到 `ExitProcess`（或返回） | 是（`is_main=true`） | 进程 |
| DirectSound feeder | guest `CreateThread` 0x4B5FE4 | 线程体 0x4B5AA0 / `sub_4B6C30` | 是 | 创建→`ResumeThread`→运行→返回（句柄 signaled）→主线程等待/关闭 |
| WinMM 回调 | guest `timeSetEvent`（10） | `fptc` 0x4D5E40 | 是（专用 `GuestThreadCtx`，稳定跨回调） | 首次 arm 时 prepare（调用者线程）→每次回调切栈→服务停止/进程退出 |
| DShow 异步 pin | guest `CreateThread` 0x40261A | 0x402380 | 若被创建则是；**当前支持范围外** | 由 DShow shim 契约决定（10） |
| MF/CRT/ConcRT/UMS | guest 代码 | — | **不支持** | 门控 |
| host-only mixer/control WS/SDL | 宿主 | 否 | 否（`currentThreadCtx()==null`） | 宿主管理；不得调 guest |

#### 3.7.2 guest `CreateThread` 语义（A16：10 做 API/句柄，05 做 start 解析/ThreadControl/ctx/生命周期）

**分工（A16，强约束）**：
- **10**：Win32 API 语义、参数校验（`lpThreadAttributes`/`dwStackSize`/`lpStartAddress`/`lpParameter`/`dwCreationFlags`/`lpThreadId`）、错误码/LastError、**经 04 handle table 创建 guest 线程句柄**并返回 handle。
- **05**：02 的 start address 解析、`ThreadControl`、`GuestThreadCtx`、arena 栈（`StackRegion`）、TEB/TLS/FLS、线程生命周期。
- 顺序：**10 先请 05 `prepareGuestThread` → 05 返回 `ThreadControl*` → 10 再分配 handle → 10 调 05 `startGuestThread` → 10 返回 handle**。任一步失败按约定回滚。
- `lpStartAddress` 的解析归 05（02 提供 `guest_fn32`/签名）；解析不到 → 按 02/03 的“未知目标=abort”原则**响亮 abort**（带 start EA/线程信息），不是普通返回失败（§5.2）；`lpThreadId`/返回值/句柄由 10 写回/返回。

**05 接口（建议名；实现名由 12/05 定）**：
```text
Result<ThreadControl*> ThreadManager::prepareGuestThread(
    const ThreadPrepareRequest& req);   // req: start_guest_fn32, param, stack_size, flags(flags 由 10 校验后传), tid...
void ThreadManager::commitThreadHandle(ThreadControl*, u32 guest_handle); // 10 分配 handle 后回填
Result<void> ThreadManager::startGuestThread(ThreadControl*);             // 05 建/启动 host 线程
void ThreadManager::rollbackPreparedThread(ThreadControl*);              // 10 handle 分配失败/start 失败
```
- `prepareGuestThread` 在**调用者线程**执行；只分配 ctx/栈/`DynamicStack`/TEB/TLS 页与 `ThreadControl`（不含 guest 句柄、不建 host 线程）；失败不留半成品。
- `commitThreadHandle` 由 10 在 handle table 成功后调用；`startGuestThread` 由 10 在 handle/成功路径调用（`CREATE_SUSPENDED` 时 host 线程等待 `suspend_count` 门；`ResumeThread` 由 10 调 05 的挂起/恢复）。
- 回滚顺序：若 10 分配 handle 失败 → 10 不启动 host 线程，调 05 `rollbackPreparedThread` 释放栈/ctx；若 05 start 失败 → 10 关闭/回滚已创建的 handle（或让 05 将 `ThreadControl` 标为失败），再调 05 rollback；10 负责 `SetLastError`/返回 NULL。**不得泄漏 handle/栈/线程**。

**05 内部执行（被 10 调起后）**：
1. `prepareGuestThread` 解析 start（02）→ 分配 tid（进程级单调；见 §4.6）、`ThreadControl`、`GuestThreadCtx`、arena 栈（`StackRegion`）、`DynamicStack`（若 `FramePlan` 需要）、TEB 页、TLS 数组页；初始化 TEB/TLS/FLS 空值；`ThreadControl` 记录 suspend 计数。
2. `startGuestThread` 建 host 线程（`std::thread` 或平台等价）；wrapper 先等在 `suspend_count` 门（若 `CREATE_SUSPENDED`，初始 1；否则 0）。
3. wrapper 被放行后：`HostStackSwitch::enter` 到 arena 栈 → 绑定 `thread_local` ctx → **01 的 loader 钩子 `notify_thread_attach(ctx)`（DLL_THREAD_ATTACH=2；对已加载的 guest DLL）** → 调用 guest start（host ABI，参数 `lpParameter`，返回值存 `exit_code`）→ 运行 FLS 回调（§3.9）→ **loader 钩子 `notify_thread_detach(ctx)`（DLL_THREAD_DETACH=3）** → `ctx.hooks.exit`（06/07/09/11）→ 标记退出/句柄 signaled → 解绑 → 切回 OS 栈 → 释放栈/TEB/TLS（按生命周期规则）。
4. 外层 `ThreadControl` 在句柄关闭且线程退出后才释放；句柄本身由 10/04 的引用计数管理。线程的生命周期/退出清理（FLS 回调/loader detach/hooks）归 05；API 返回码/失败回滚的**外部表现**归 10。

**挂起/恢复/优先级**：
- `SuspendThread`/`ResumeThread`：挂起计数。`ResumeThread` 返回旧计数并减；计数 0 放行。目标只用 `ResumeThread`（0x4B5FF1）一次，初始 `CREATE_SUSPENDED`（flags=4）。`SuspendThread` 目标正常路径不调用；若要实现（暂停正在运行的 guest 线程）需要真正的暂停机制，**超出当前范围**：10 设 unimplemented/响亮失败，或后续加“停止在安全点”设计。不要在 Windows 上用 `SuspendThread` 直接挂起 host 线程却让 guest 锁/栈处于不一致态。
- `SetThreadPriority`/`GetThreadPriority`：记录到 `ThreadControl`/ctx，返回旧值/成功；**不映射**到宿主调度优先级（两端实现不同、不是 guest 可见语义；目标仅 0x4B6000 一次调用，无已核依赖）。登记偏差。
- `ExitThread(dwExitCode)`：**完整集/后续**可按“线程退出协议”实现；Stage 0 不支持（目标正常路径不用）。实现方式见 §3.7.3；不允许它返回 guest 代码。
- `TerminateThread`/`CreateRemoteThread`/`FreeLibraryAndExitThread`/`GetThreadContext`/`SetThreadContext`/`QueueUserAPC`：目标正常路径不使用；10 设 unimplemented/响亮失败（除非后续需求另行设计）。

#### 3.7.3 线程退出与清理（`_endthreadex` 与 `ExitThread`）

- **正常返回**（目标 DirectSound 线程 `retn 4`，`threads.md` §1.2.1）：start routine 返回 ⇒ 线程终止。顺序：
  1. 记录返回值；
  2. **运行 FLS 回调**（§3.9；如果线程有非空 FLS 值和回调；raw 线程若有懒分配 PTD，这里会调 `_freefls`）；
  3. **loader 钩子 `notify_thread_detach(ctx)`（DLL_THREAD_DETACH=3）**（01 提供；Vista+ 的公开顺序是 FLS 回调先于 DllMain thread detach（[公开实现注释](https://github.com/danmoseley/coreclr/blob/e14f9e5a6eacdc1ae0ff51a23d192cf457f7f5cc/src/vm/corhost.cpp)；[待核] 以 01/11 对目标行为的确认））；Stage 0 若 AGERC/CRT 未需要可退化为 no-op，但钩子存在；
  4. 通知 06/07/09/11 的 per-thread 清理钩子（完整集；Stage 0 仅 CRT/必要 hooks；`eh_state`/`fault_state`/`fp_env` 槽在此后清空）——在 ctx 仍有效、仍在 arena 栈上时；
  5. 标记线程 dead/exit_code、线程句柄 signaled（等待者被唤醒）——**在所有清理完成之后**；
  6. 在 arena 栈上解绑 ctx → 切回 OS 栈 → 释放栈/TEB/TLS（或延迟到安全点）。
- **`ExitThread`（如果实现）**：
  - Windows 语义是终止当前线程（不运行 guest C++ 析构）。设计用**host 内部终止协议**：`ExitThread` shim 记录退出码并抛出一个**host 私有、guest 不可捕获的** `ThreadExitRequest`（或等同的“非局部跳转”）到线程入口边界；06 的异常翻译必须保证该标记不能被 guest `catch(...)` 接住（`catch(...)` 只接 guest 异常；host 标记的隔离由 06/10 契约）；线程入口边界捕获后执行上述 FLS/退出步骤。
  - 这会运行 host shim 帧的 RAII 但**不**运行 guest 析构（与 Windows 的“不 unwinding”相比多了 host 清理，属宿主实现细节；guest 可见析构不执行——需在偏差登记）。若 06 不能提供不可捕获标记，退路：`ExitThread` 不在 Stage 0 支持，直接 abort；完整集另行设计。
  - 目标正常路径无 `ExitThread`；MF 的 `_endthreadex` 会先 `__freeptd` 再调 `ExitThread`（`tls-lifecycle.md` §1.3.2），但 MF 不支持。
- **`_endthreadex`**（MF/CRT 路径）：guest 代码（11 翻译）先 `__freeptd`（清 FLS 槽并 `_freefls`），再 `ExitThread`；若我们实现 `ExitThread`，它按上面顺序；此时 FLS 值已清，不会再跑回调。**MF 不支持**，但保留接口。
- **进程退出**：`ExitProcess`（10）结束进程；**不**对其它线程执行 guest FLS 回调（Windows 进程终止语义；目标正常退出也不调 `__mtterm`）。主线程的 arena 栈不再恢复；若 `ExitProcess` 是 guest 调用，执行栈在 arena，直接 host `_Exit`/`TerminateProcess` 或等价终断；先保证 diagnostics flush（可在 arena 栈做）。不要在进程退出时等待可能永不结束的 guest 线程。
- **线程句柄 signaled 时机**：在 FLS 回调完成、线程真正终止之后。直接照 Windows 语义（等待线程句柄 = 等线程结束）。目标关机路径 `0x4B6522` 等 feeder；feeder 的 `sub_4B5AA0` 返回即可。
- **loader 的 DllMain 线程通知（与 01 的接口）**：01 §3.5 要求 05 在创建/退出 guest 线程时调用 `notify_thread_attach/detach`；本模块按上述顺序调用（attach 在线程入口 guest start 前、ctx/TEB/TLS 已建立之后；detach 在线程退出、FLS 之后/线程 teardown 之前）。进程退出**不**对其它线程发 detach（进程终止语义）。WinMM 回调上下文按 guest 线程处理，进入/销毁时也走同一钩子（系统 winmm 线程在目标里是否收到通知 [待核]）。
- **宿主的服务线程停止**：WinMM 的 timer 服务在场景收口/进程退出时停止；停止前等待在飞回调返回（`TIME_KILL_SYNCHRONOUS` 已在 10 的服务中）；若在进程中显式销毁 WinMM ctx，要按线程退出顺序运行 FLS 回调（若不销毁，随进程退出则不跑）。

#### 3.7.4 同步对象与等待（与 10 的接口，不做透传）

- **原则**：所有 guest 可见的 Event/Semaphore/Mutex/CriticalSection/线程句柄等的等待语义由 10 的 shim 在宿主原语上实现；**不透传**宿主对象（D2）；本模块只提供“线程句柄是可等待对象”的 `ThreadControl` 状态、每线程阻塞/唤醒接入（`ThreadWaitState`）和等待时不得持有 arena/服务锁的要求。
- **要求**：
  - `WaitForSingleObject(thread)`/`WaitForMultipleObjects` 必须能真正阻塞并唤醒（不能沿用旧 AOT 的“未 signaled 且 timeout≠0 = abort”）；自动复位/手动复位语义、超时、`WaitAll` 给 10。
  - 线程退出时 `ThreadControl` 置 signaled 并 notify；等待者由 10 的 CV 唤醒。**关闭线程句柄**不终止线程；句柄关闭后对象由内部引用保持到线程退出。
  - 9 处目标正常路径需要：61 个 event 的 `WaitForMultipleObjects`（0x4B5AB6）、主线程等待 feeder（0x4B6522）、以及 DSound 通知事件。**这些必须真阻塞**，否则 DSound 线程会行为错误。`sub_4D5710` 的 `WaitForMultipleObjects(2,10s)` 不应再有 0x4D5710 专用合成（属 10/DShow 的 clock/事件契约）。
  - 等待期间不得持任何本模块锁；不得持 guest 内存提交锁（04）；由 10 选择锁粒度。
  - 不能依赖 GIL/单令牌：new plan 真线程；guest 代码并行执行，内存顺序/原子由 03/04 负责，本模块不提供全局执行令牌。同步原语的阻塞/唤醒和内存可见性由 10 的宿主 mutex/CV/atomic 提供（`thread-model-feasibility.md` 的问题是真实缺口，但本设计不沿用其 GIL/单令牌方案）。

**`MsgWaitForMultipleObjects` / 线程端口（A16）**：
- **10 负责**：消息队列/`MessagePort`（每 guest 线程一个，或由 10 的窗口/消息服务维护）、队列与唤醒、`wakeMask`/消息匹配、`WaitMessage`/`MsgWait*` 的 Win32 语义、以及同步对象（事件/信号量/互斥体的 signaled 状态）。
- **05 负责**：每线程等待接入：`ThreadControl.wait_state` 提供阻塞/被唤醒的宿主条件；`GuestThreadCtx.message_port` 保存 10 的 MessagePort handle（不透明）；05 提供 `ThreadWait::wait(ThreadControl&, WaitPredicate, timeout)` 与 `ThreadWait::wake(ThreadControl&)`（**只做阻塞/唤醒，不做消息语义**）。
- **调用形状**（与 10 对齐）：10 在 `MsgWaitForMultipleObjects` 里构造“对象 + MessagePort”的等待；10 的唤醒/谓词判断（对象 signaled、消息到达、wakeMask 匹配）决定返回；05 在等待期间让出宿主线程（CV/条件等待），并在 10 调 `wake` 或超时后返回。05 **不持有/不解释**消息队列；10 不能把消息语义塞进 05 的线程等待。
- 线程端口的生命周期/线程归属、`PostMessage`/`SendMessage` 的跨线程唤醒、`GetQueueStatus` 等全部归 10；05 只保证 guest 线程的 `wait_state` 与 `ThreadControl` 生命周期正确，线程退出时唤醒等待者/清理。
  - `Sleep`/`SleepEx` 的时间语义归 10；线程挂起/唤醒的请求不能让 guest 栈处于未受保护状态。

### 3.8 WinMM 回调的堆栈 shim（核心设计）

**职责切分**：
- **10**：`timeSetEvent`/`timeKillEvent` 的参数校验、timer 表、id、一次性/周期、`TIME_KILL_SYNCHRONOUS`、等待/取消、时间源、返回码（MMRESULT），以及 `WinmmTimerService` 的调度/锁逻辑（可复用旧 `winmm_timers` 的部分，见 §7）。
- **05**：为 WinMM 提供一个**绑定的 guest 回调线程上下文**（`GuestThreadCtx` + arena 栈 + TEB/TLS/FLS/PTD 归属），以及**每次回调的栈切换与异常边界**。05 不解释 timer 语义，不定义 `uDelay`/`TIME_PERIODIC`。

**上下文**：
- 一个持久 `GuestThreadCtx`（`kind=WinmmCallback`，`is_main=false`），不是每回调新建；有稳定 tid（使同一 timer 服务线程上的回调共享 TLS/FLS 状态，目标正常路径不依赖跨回调身份，但保持语义一致）。**不**是 guest `CreateThread` 的线程（无 guest 线程句柄）；`GetCurrentThread` 返回伪句柄 `-2`，`GetCurrentThreadId` 返回本 ctx 的 tid。
- 首次 `timeSetEvent`（或第一次需要服务）在**调用者（guest）线程**的准备调用中创建：分配 arena 栈/TEB/TLS 页，建立 ctx；避免在 timer 服务线程第一次回调时再分配（可能持有服务锁/时间紧）；10 的 `timeSetEvent` 把 `prepare` 失败映射为返回 0（与旧 AOT 服务一致，10 定）。
- 服务停止/进程退出时销毁 ctx：若显式销毁且服务不在回调中，按线程退出顺序（FLS 回调可选/按进程退出规则）在 ctx 栈上执行；进程退出不执行 guest FLS。
- `WinmmTimerService::thread` 是 **host-only 服务线程**（不绑定 guest ctx）；它平时在 OS 栈上等 timer；只有回调期间通过 `enterBoundThread` 绑定/切栈，返回后解绑。**服务循环的 host 代码不得在 guest ctx 运行时调 guest**。

**一次回调的流程**（在 10 的到期触发后、不持服务锁）：

1. 10 构造共享 `WinmmFire { id, proc=guest fptc EA, user, period, msg, dw1, dw2 }` 与 02 的 `GuestCallFrame`；调用 05 的 `WinmmCallbackRunner::invoke(const GuestCallFrame&, const WinmmFire&)`（10 的 `ThreadManager::invoke_winmm_callback` 为同一 10 侧外壳；N5/N7）。
2. 05 解析 `proc` 为 02 的 host 函数（`TimeProc` 的 ABI：Win32 `void CALLBACK TimeProc(UINT uID, UINT uMsg, DWORD_PTR dwUser, DWORD_PTR dw1, DWORD_PTR dw2)`，stdcall 5 参；02 必须给出可用的 host 入口；`uMsg`/`dw1`/`dw2` 的具体值由 10 按 Win32 定义传入）。
3. 若当前线程没有 `Winmm` ctx/或不在服务线程：按绑定规则；在 `HostStackSwitch::enter(winmm_ctx.stack)` 内：
   - 设置 `GuestThreadCtx` 为当前 `thread_local`（若之前未绑定）；
   - **设置 host 栈界**（win64 TEB 三字段；mac 无）；
   - 调 guest `TimeProc`（host ABI；参数按 02 的 lowering 传 32 位值；不要手工铺 guest x86 帧，**不**走旧的 `WinmmContext::beginFrame`）；
   - 回调返回后验证栈完整（host 栈指针回到栈顶附近/边界；`stack-top` 由 switch stub 保证；不依赖 guest `retn 14h` 的栈清理——host ABI 由编译器处理）；
   - 若有逃出的 host/guest 异常：在边界内捕获 → terminate（Stage 0/完整集按未捕获线程异常语义）；不向服务线程传播；
   - 解绑 ctx、恢复 host 栈界、切回 OS 栈。
4. 10 在返回值后更新 timer 表（one-shot 删除/周期续约/取消），并唤醒 `TIME_KILL_SYNCHRONOUS` 的等待者。回调里可重入 `timeSetEvent`/`timeKillEvent`：05 的 `invoke` 不持服务锁；10 的锁纪律不变（旧 `winmm_timers` 的“调 runner 不持锁”可复用）。
5. 回调内 `timeKillEvent(本 id, TIME_KILL_SYNCHRONOUS)`：服务线程自己调 kill 时不等待自己（旧逻辑）；回调返回后才删记录（同步 kill 需要找到）。05 不改变这些。

**栈与寄存器**：
- 使用 WinMM ctx 的专用 arena 栈（大小按 §3.2 的设计，默认同 PE/最小栈+slack；目标回调只用一个小帧）。回调在 guest 线程的 host 栈帧上运行；`&local` 是 arena handle。
- TEB/TLS/FLS：每次回调沿用同一 ctx 的 TEB/栈/TLS/FLS 值；raw 回调线程没有预建 PTD；若回调调 CRT，`__getptd_noexit` 在这个 ctx 的 FLS 值上懒分配，跨回调保留（同一 ctx）；服务停止/进程退出按生命周期处理。
- `translator`：目标未给 winmm 线程装 translator；新线程/本 ctx 默认 NULL；Stage 0 无 translator；完整集 07 读 per-thread 状态时同样为 NULL（不继承主线程）。
- `uMsg` 等标量是 32 位值；`dwUser` 等按 guest 32 位 ABI 传；02 负责把 stdcall 调用降到 host ABI。05 不设计签名分类。

**异常/终止**：
- 回调线程上的未捕获 guest C++ 异常/硬件 fault：目标（无 translator、无 catch）会走 UEF/terminate；本设计在回调边界统一 terminate（Stage 0 由 06 的 throw/fault terminate；完整集按 06/07），**不能**被主线程的 catch 接住或让服务线程继续。
- 不把回调执行在 Timer 服务线程的 OS 栈上；否则 `&local` 不在 arena、`__chkstk`/栈界与 TEB 不一致、异常还可能被服务线程的 host 框架误接。

**为什么这也解决“WinMM 的 shim 要解决回调堆栈”**：回调由专属 guest 栈承载，TEB 栈界/栈指针/tls/异常状态与 guest 一致；服务线程 OS 栈与 guest 栈之间有明确的切换边界；不依赖宿主 WinMM 的系统 timer 线程语义（两端都由自己的 timer 服务 + 本模块的栈实现）。

### 3.9 每线程 TEB / TLS / FLS / PTD 的状态与生命周期

#### 3.9.1 索引/值模型

- **进程级**：TLS 索引空间（0..63，设计选择：64 个可用槽；目标正常使用 CRT 2 个 + 可能 ConcRT 4 个）、FLS 索引空间（独立 0..63）；每个 FLS 索引有 `callback`（guest 函数句柄，匿名回调为 null）。索引分配器受进程锁保护。
- **默认 profile（A10）**：默认 `GuestEnvProfile` 导出并真实实现 4 个 `Fls*`（`FlsAlloc/FlsGetValue/FlsSetValue/FlsFree`），使目标 `__mtinit` 走 FLS、`_freefls` 作为线程退出回调；10 的 shim catalog 导出、01 启动答案确定、11 `__mtinit`/`_freefls`、12 pin/验证 profile。若保留 XP/缺 FLS 的显式 profile 变体：`__mtinit` 走 TLS fallback、`_freefls` 不执行、PTD 释放差异由 11 登记/验证；05 的 TLS 值/每线程数组仍可用，FLS 值/回调无消费者；10 不得把“必须导出”与 XP absent 当同一默认；05 只提供值/回调服务，不选 profile。
- **每线程**：
  - `tls_values[64]`：宿主侧真值，线程创建时全 0；`TlsAlloc` 返回新索引时**所有现存线程**该槽置 0（及未来线程零初始化）；`TlsFree` 释放索引（不再自动改其它线程值；下次分配时清零）。
  - `fls_values[64]`：宿主侧真值；同理清零；`FlsFree` 释放并移除回调（目标正常只用 1 个 FLS 索引即 PTD）。
  - TEB `+0x2C` 指向 arena 内的镜像 TLS 数组；为规范 TEB 保留（目标不直接读 `fs:2C`；当前 PE 无 `fs:2C` 访问）。**真值在 `GuestThreadCtx`**；每次 `TlsSetValue` 同步写镜像（不需要 host 锁，单线程拥有自己的值；跨线程竞争是 guest UB，若提供 TlsSetValue 的并发语义则按 Win32 线程私有）。是否保留镜像/是否直接以 arena 为真值是可调实现细节（§8 U4）。
  - `last_error`：ctx 中真值，镜像到 guest TEB+0x34（guest 不直接读；`GetLastError`/`SetLastError` 由 10 shim 读写 ctx）；`TlsGetValue`/`FlsGetValue` 成功时清 last error 的语义由 10 保留（旧 shim 的相关逻辑可参考）。
- **TLS/FLS 索引的进程级语义**：`TlsAlloc` 成功后新索引在所有线程的值为 0；目标 CRT `__mtinit` 的 `TlsSetValue` 测试/自测行为依赖它。FLS 同样。
- **不共享**：主线程/feeder/WinMM 各是独立 `tls_values`/`fls_values`；**禁止**旧 AOT 的“主线程与 feeder 共用一个 TLS 数组/一个 PTD”。主线程 `__mtinit` 产生的 PTD 只属于主线程；feeder 懒分配自己的 PTD；WinMM 回调上下文若用 CRT 则自己的 PTD。 
- **FLS 回调**：
  - `FlsAlloc(callback)` 保存 guest 回调（`FlsAlloc` 在 `__mtinit` 中，callback=0x4F0B48 `_freefls`）。
  - 线程退出（start 返回 / `ExitThread` / 显式终止）时，在**该线程 ctx 仍有效、RSP 仍在其 arena 栈**上，按 FLS 索引顺序（设计选择：升序；目标只有一个索引；多个索引的顺序 [待核]）对每个 `fls_values[i] != 0 && callback[i] != 0` 调用 guest 回调 `callback[i](value)`（02 的 stdcall 1 参 guest 函数）。回调内可以调用 guest 代码；其异常/故障 → 线程退出边界 terminate。
  - 回调运行在**该线程的上下文**（TID/TEB/TLS 正确、current ctx 已绑定）；不能在服务/主线程的栈上代跑。
  - FLS 回调运行完再销毁 TEB/TLS/栈；线程句柄 signaled 在回调之后（§3.7.3）。
  - **进程退出不跑**（§3.7.3）。`FlsFree` 不自动跑回调。
  - **旧 AOT 的 `FlsAlloc` 丢弃 callback / 无 per-thread teardown 的偏差不继承**；新设计必须执行回调（`tls-lifecycle.md` §1.6.2 的必做项）。
  - FLS 回调本身可能调 `FlsGetValue/SetValue`、堆释放；外部锁状态：调用时线程已不在 guest 主业务锁内？由 10 的锁设计保证不在持全局锁时退出线程；本模块不保证。
- **PTD**：
  - PTD 仍是 guest 内存对象（0x214 字节，guest `__calloc_crt` 分配）；本模块不分配/不写它的字段。主线程 `__mtinit` 建；raw 线程 `__getptd_noexit` 懒建；CRT 线程 `__beginthreadex` 在创建前建临时块（MF 不支持）。
  - 每线程的 PTD 通过 FLS 索引（guest 运行时全局 `0x55A230`）取得；目标 `_threadstartex` 只复制 `+0x54/+0x58/+0x04`，不复制 `+0x80`。本模块只保证 FLS 值每线程独立及退出回调；`__getptd`/`__initptd`/`_freefls` 由 11（如果保留/翻译）或替换运行时负责。**06/07 取 `ptd_ea` 与读写 PTD 字段一律经 11 的 accessor（A9）**；05 不提供 `ptd_ea`，不改 PTD。
  - 真实 guest 堆分配器（04）必须支持 `__calloc_crt`/`_free` 在本线程执行；线程退出时 FLS 回调 `_freefls` 释放 PTD。
  - 若 11 选择替换 CRT 运行时并把 PTD 挪到 host `thread_local`（Option T2 of `cost-fault-bridge.md`），则本模块的 FLS 服务仍可用，但 PTD 可能不再存在；11 决定，本模块接口不变（每线程槽/生命周期在 05）。
- **PTD 字段（引用；05 不使用）**：见 §4.4；`+0x80` translator、`+0x88/+0x8c` 当前异常/context、`+0x90` 未捕获/嵌套计数、`+0x94` 异常规格、`+0x98` frame info 链、`+0x20c` rethrow/catch 标志；读写归 06/07/11。

#### 3.9.2 TEB 布局（guest x86 TEB，arena 内）

- 每个 guest 线程一个 TEB 页（04 的 `RegionKind::Teb`）；另有一页 TLS 数组镜像。字段是 guest x86 TEB 规范/目标使用的子集；**不是** Windows x64 TEB，也**不是** host TEB。

| 偏移 | 字段 | 初值/说明 |
|---:|---|---|
| 0x00 | `ExceptionList`（fs:0） | `0xFFFFFFFF`；新方案**不**用 guest SEH 链做运行时分发（EH 由 06 用 host 机制）；保留供规范/未替换的 guest CRT 判断，03/06 抛弃/改写相应注册 |
| 0x04 | `StackBase` | 本线程栈 effective top（arena handle） |
| 0x08 | `StackLimit` | 本线程栈 effective `usable_low`（= `StackRegion.usable_low`，不含 guard；**不是 base**；arena handle） |
| 0x0C | `SubSystemTib` | 0 |
| 0x10 | `FiberData` | 0（不用 fiber） |
| 0x14 | `ArbitraryUserPointer` | 0 |
| 0x18 | `Self` | TEB 的 guest handle |
| 0x1C | `EnvironmentPointer` | 0 |
| 0x20 | `ClientId.UniqueProcess` | 01 的 PID |
| 0x24 | `ClientId.UniqueThread` | 本线程 tid |
| 0x28 | `ActiveRpcHandle` | 0 |
| 0x2C | `ThreadLocalStoragePointer` | TLS 镜像数组的 guest handle |
| 0x30 | `ProcessEnvironmentBlock` | **01 创建/初始化的 PEB handle**（A3；05 只保存 handle 并写入 TEB 字段，不创建 PEB） |
| 0x34 | `LastErrorValue` | `ctx.last_error` 的镜像（真值在 ctx） |
| 其余 | — | 0；未列出的字段不构成 guest 契约（目标只有 fs:0 访问） |

- **`fs`/`gs` 基址（A3）**：新方案**不维护 guest 分段基址**（方案 §1.3/§1.4 无 guest ESP/EBP；`tls-lifecycle.md` 证实目标只有 fs:0，且无 PE TLS 目录）。guest 代码里 `fs:0` 的 EH 注册由 03 丢弃/06 映射（Stage 0 丢弃；完整集走 06/07 的宿主播描述符链）；任何需要真实 guest FS/GS 的指令若被生成 = 03/06 的未处理形态（生成期响亮 abort），本模块不提供 guest FS/GS。TEB 是**上下文/API 数据对象**，不是靠 guest FS 访问。若后续发现需要“guest 读 TEB”的路径，必须由 10 提供访问 API 或重新评估；不能偷偷把 host GS 当 guest FS。**PEB 归 01**（05 只存 handle）；**guest 段选择子常量归 01 的 `GuestEnvProfile`/启动常量表**（07 的 CONTEXT 消费）；05 不再要求/声明创建 PEB/FS/GS 视图（A3）。
- **`GetCurrentThreadId`/`GetCurrentProcessId`/`TlsGetValue` 等**：shim 从 `GuestThreadCtx` 取值，不读 guest FS；TEB 字段同步写只是规范镜像。
- **`ThreadLocalStoragePointer` 镜像**：真值在 ctx；是否保留 guest 数组镜像见 §8 U4。TEB+0x2C 必须指向已提交的 arena 页（04），否则 10 读取/写入会 fault。

### 3.10 per-thread translator / 异常状态（与 06/07/09 的接口；A9/L1）

- **槽位对齐（A9；review-b-post 已冻结）**：05 在 `GuestThreadCtx` 提供明确的 **`eh_state*`**、**`fault_state*`** 两个槽（及可选的稳定 `module_state` 映射），05 只负责槽位的**初始化为空/生命周期/退出 hooks 调用**；**06 在其 `eh_state` 放 `EhThreadState`、07 在其 `fault_state` 放 `ThreadExceptionState`——两者是独立对象**（不是同一对象/投影，不再列为待确认）。线程入口 05 置空槽并调用 06/07 的 init hooks（由 06/07 构造各自对象；Stage 0 槽为空、不建状态）；线程退出调用 exit hooks（由 06/07 清理各自对象）；05 不解释字段。**05 不另存 translator 真值**：translator 由 07 的访问器在 guest PTD `+0x80` 或 07 的 host 状态中读写（07/11 定，`07` FB-D4）。
- **PTD 归属（A9）**：PTD 是 guest 对象，**归 11/guest CRT**（`0x214`；分配/释放/FLS 回调由 11/guest CRT）；**05 不分配/不写 PTD**；**07 的 `ptd_ea` 与 06/07 的 PTD 字段读写都经 11 的 accessor**（`+0x80/+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`）。
- **per-thread 槽映射（05/06/07/09/11）**：

| 槽/对象 | 所有者 | 内容 | 05 的职责 |
|---|---|---|---|
| `GuestThreadCtx::eh_state` | 06 | `EhThreadState`（06 的 host 异常状态；`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 的 host 侧镜像/状态） | 05 置空槽/生命周期/调 06 init/exit hooks；不读写字段/对象由 06 构造/清理 |
| `GuestThreadCtx::fault_state` | 07 | `ThreadExceptionState`（translator、异常块池、pending trap、搜索状态） | 05 置空槽/生命周期/调 07 init/exit hooks；不读写字段/对象由 07 构造/清理 |
| `GuestThreadCtx::fp_env` | 09（仅 M2） | `FpEnvState`（x87 CW/MXCSR/状态）；M1 默认 `nullptr` | 05 置空槽/生命周期/调 09 hooks；不模拟 FP |
| PTD（guest 0x214） | 11/guest CRT | `+0x80` translator、`+0x88`…等 | 05 只提供 FLS 值/线程退出回调；不分配/不写 PTD；06/07 经 11 accessor 访问 |
| `module_state[kThreadAuxSlots]` | 06/07/09/11（可选稳定映射） | 若不用显式槽，使用固定模块表 | 提供稳定索引/生命周期；具体字段归对应模块 |

- **独立对象与生命周期（已冻结，review-b-post）**：`EhThreadState`（06，`eh_state`）与 `ThreadExceptionState`（07，`fault_state`）是**两个独立对象**，各有唯一生命周期 owner（06/07）；05 不共享、不合并、不解释；仅初始化槽为空并在 init/exit hooks 中调用对应 owner。**此点已冻结，不再列为待确认。**
- **`fp_env`（L1）**：09 的 M1（默认）不保留 per-thread CW/MXCSR ⇒ 05 的 `fp_env=null`、不调用 09 的 FP env helper；如果用户选 M2/保留 guest FP 数学代码 ⇒ 09 定义 `FpEnvState` 的 init/reset，05 提供每线程 `fp_env` 槽与线程退出时机。05 不实现 x87/SSE 数学/控制字。
- **归属**：
  - translator（`PTD+0x80` 或 host 侧等价）语义归 **07**（安装/调用/跨线程不继承）与 **11**（`_set_se_translator` 实现/替换）。
  - `current_exception`/`uncaught`/`rethrow` 状态（PTD `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`）归 **06**（C++ EH）/~07（fault 桥）；本模块不写这些字段。
  - 本模块做：每线程 ctx 的隔离；`thread_local` 当前 ctx；线程创建/退出时调用注册的 per-thread hooks（供 06/07/09 清理）并保证默认值（translator=NULL、无 pending 异常、`fp_env` 默认空）；**不**提供跨线程传播（C++/Win32 异常只在本线程）。
- **新线程默认**：`_threadstartex` 不复制 `+0x80`；因此任何新 guest 线程（DSound、WinMM、DShow 若支持）默认无 translator；主线程 `_set_se_translator` 的安装不影响 worker。本模块不在线程启动时复制任何主线程异常/translator 状态。
- **Stage 0**：不实现 per-thread translator/异常状态；`_set_se_translator` 即使由 guest CRT 执行也只是写 guest PTD 的函数指针，`+0x80` 不被消费；线程上的 throw/fault 一律 terminate（由 06/07 的最小终止）。
- **完整集**：06/07 使用 ctx 的 per-thread 槽/guest PTD；00 异常对象与 `std::exception_ptr` 的跨线程语义仍按 guest 对象（guest 堆 shared_ptr）处理，本模块不序列化/不迁移。
- **per-thread hooks**：`GuestThreadHooks { init(ctx), exit(ctx) }`；`init` 在 ctx 建立后、guest start 前（可在调用者线程/OS 栈调用，不能调用 guest 代码）；`exit` 在 FLS 回调后、ctx 销毁前（在 arena 栈上），供 06/07/09 清理 host 侧异常状态/translator 记录/FP env。注册表由 06/07/09/11 在启动时注册；无注册时默认 no-op。若 `exit` 抛异常 → terminate。异常块池/异常状态的释放也在这里（06/07 的生命周期，05 只给时机）。

### 3.11 平台差异（实现侧汇总）

| 面 | win x64 | macOS arm64 | 公共 |
|---|---|---|---|
| 栈切换 | 平台汇编 stub（保存 callee-saved/XMM6–15、shadow space）；OS 栈→arena；host TEB 栈字段设置/恢复 | 平台汇编 stub（x19–x28/d8–d15）；OS 栈→arena；无 TEB；`pthread_attr_setstack` 可作为新建线程优化（非必需） | `HostStackSwitch`/`StackDesc`；切换点与异常边界一致 |
| host 栈界 | TEB GS +0x08/+0x10/+0x1478（W2/W10）；`__chkstk` | 无 host TEB；`StackDesc`；`___chkstk_darwin`（已测） | 栈界由 `StackDesc` 表示；guest API 由 shim 返回 guest 栈界 |
| fault/guard | AV/VEH/SEH（07）；NOACCESS guard；不自动增长 | SIGBUS/SIGSEGV + sigaltstack/Mach（07）；PROT_NONE；不自动增长 | guard 必在；溢出 fatal；不恢复；不跨切换 |
| 异常/host EH | host C++ x64 表驱动 + TEB 检查（W4/W10）；guest SEH4/translator 由 06/07 | libc++abi/libunwind；无 SEH；guest SEH4/translator 由 06/07 | host/guest 异常隔离（06/10）；不跨切换 |
| 线程 | `CreateThread` 无指定栈基址 ⇒ wrapper 手动切栈；host 线程句柄可等待 | 可 `pthread_attr_setstack`（验证过）或同样手动切栈；`pthread` 线程；host 线程句柄是内部对象（guest 句柄由 10/04 定义） | 1:1 guest/host 线程；`CreateThread`/Resume/等待/退出语义一致 |
| 时钟/timer 服务 | 10 的 `WinmmTimerService`（host 线程；可复用旧逻辑） | 同 | 05 提供 guest stack/ctx；10 提供时间/表 |
| 页大小/guard | 4 KiB 页；guard ≥64 KiB | 16 KiB 页；guard ≥64 KiB | 04 分配；本模块不依赖具体页大小 |

**两端同等交付**：win64 与 macOS 各自跑 W/线程/TLS/FLS 测试；macOS arm64 的已验证子集**不能**代替 win64 的 TEB/SEH/`__chkstk`/线程栈结论（`stack-arena.md` §2.1）；macOS x64（Rosetta）未测 [待核]。

### 3.12 Stage 0 与完整集

> Stage 0 的正常帧/清理（标准 EH 序言、110/107 `__EH_prolog3*`/`__EH_epilog3`、38/36 `__SEH_prolog4`/`__SEH_epilog4`、33 个共享 cleanup、正常 RTTI/stdio/locale 帧）**归 06**（`cost-eh.md` §9.3）；本模块不删这些帧/cleanup，只提供它们运行的 arena 栈、线程上下文和异常边界。Stage 0 下这些正常帧/cleanup 必须能运行；guest throw/硬件 fault 的终止由 06/07 的统一桩执行。

| 项 | Stage 0（本模块） | 完整集（与 06/07/11 合） |
|---|---|---|
| arena 栈/pre-commit/guard/切换 | **做** | 同 |
| 主线程/DSound feeder/WinMM 回调线程 | **做**（DSound 必需；WinMM 能力提供，是否 arm 看 10/目标） | 同 |
| 线程创建/恢复/等待/句柄 signaled/退出清理 | **做**（目标正常路径；`SuspendThread`/`TerminateThread` 等不支持） | 同；`ExitThread` 按 §3.7.3（若需要） |
| TEB/TLS/FLS 值/索引/FLS 回调/PTD 归属 | **做**（修复旧 AOT 回调丢弃） | 同；11 可能替换 CRT/PTD |
| per-thread translator / 异常状态 / fault 桥 | **不做**（`eh_state`/`fault_state` 槽为空；不读/不写 PTD 异常字段；`_set_se_translator` 可执行但无消费者） | 06 放 `EhThreadState`、07 放 `ThreadExceptionState`；05 只提供槽位/生命周期与 guest PTD 的 11 accessor 边界 |
| guest throw / 硬件 fault / 栈溢出 / 线程内未捕获异常 | **统一 terminate**（由 06/07 的最小终止；05 的 runtime 边界只捕获 host 内部异常/平台边界并终止，不转 guest catch） | 06/07 的完整语义；未捕获/栈溢出仍 terminate，不跨线程/切换 |
| 正常退出 `Command_Exit_Exception` | **仅接口**：本模块不拥有翻译；06 决定特判或终止；05 只保证主线程 ctx 与进程退出收尾（宿主线程不跑 guest FLS） | 06 的正常退出；同进程退出规则 |
| 异常对象/`exception_ptr`/SEH4 | 06/07 | 06/07；本模块不拥有 |

**Stage 0 / 完整集的 host EH 编译边界（A30；与 06/12 对齐）**：
- **Stage 0 生成 TU**：按 12 的 `T-EH` 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`；无 host C++ EH landing pad/异常处理器，但**不是**“无 unwind 表”——平台 `.pdata`/unwind 可存在）。guest C++ throw/SEH4/fault 不依赖 host throw；由 06/07 的终止桩处理。
- **05 的边界（线程入口/异线程回调）位于 runtime/shim TU**，不是生成 TU。Stage 0 若 runtime/shim TU 同样 `-fno-exceptions`，则边界用平台终止（无 C++ catch）；若保留 host EH，它只捕获 **host 内部异常**（shim 错误）并终止，不能把 host 异常变成 guest `catch`。完整集 runtime/shim 的边界可捕获未捕获的 guest 异常族并终止（线程/异线程无外层 catch）；生成 TU 不得 `-fno-exceptions`，同线程可传播 guest 异常的 shim 帧必须可展开（A25）。
- S0-6B 的“最小 host try”是 06/12 的**显式子配置**（单函数/TU）；05 不把普通 Stage 0 路径假设为有 host EH。

Stage 0 线程状态的**选项**见 §8 U3（最小/完整/延迟 FLS）。主方案 A：Stage 0 即做完整每线程核心状态（TEB/TLS/FLS/PTD/LastError/线程生命周期），异常槽位留空；理由：DSound 线程是正常路径且会调 guest CRT（潜在懒分配 PTD）；先做可避免旧 AOT 的 TLS 共享/PTD 丢失/FLS 不回调，且后续完整集无需重构 ctx。

### 3.13 不支持项与门控（边界）

- **MF/ConcRT/计时器队列/UMS**：不支持；10 对应的 guest 可见 API（如 `CreateTimerQueue*`、`CreateRemoteThreadEx` 动态解析）不得透传/系统调用；触发应为响亮失败/不加载。
- **WMV/MP4 的 MF 路径**：必须在 **MFSession ctor 之前**挡住（因为 ctor 内 `_TaskCollection` 可能在 `MFStartup` 前创建 ConcRT 线程，`threads.md` §5.1）。本模块提供通用 `CreateThread`，**不会**替 01/10 做“按文件名/EA 拒绝”；这是跨模块待确认项（§4.3）。
- **DShow 异步 pin**：当前支持声明外（与 10 §2.6/§3.7、07 §3.7 一致）；若 10 的 DShow shim 不调 `IAsyncReader::Request`，则不创建；若创建，通用 `CreateThread` 可执行，但 DShow 的并发/事件语义不在本模块支持/验收范围。
- **线程 API**：`SuspendThread`/`TerminateThread`/`CreateRemoteThread*`/`QueueUserAPC`/`UMS` 相关：不支持/响亮失败（10）；`ExitThread` 的 Stage 0 处置见 §3.7.3。
- **host 系统线程/WinMM 系统 timer/DirectShow 系统线程**：不得作为 guest 语义来源（D2）；本模块的线程/回调都在自己的宿主线程/栈上。

---

## 4. 数据模型与跨模块接口

> 下面的结构是**设计草图**（字段/归属/生命周期），不是实现代码；类型名/布局由实现定，但跨模块字段语义以本表为准。

### 4.1 核心数据结构

#### 4.1.1 `StackDesc` / `HostStackBounds`

```text
StackDesc {                         // 每 guest 线程一块（05 封装 04 StackRegion；04 分配/释放）
  region_low      : u32             // = StackRegion.base：arena 最低/guard 起点  [host DeallocationStack 候选]
  guard_bytes     : u32             // = StackRegion.guard_bytes（NOACCESS；≥1 OS 页，默认 64 KiB）
  usable_low      : u32             // = StackRegion.usable_low（= base + guard_bytes；TEB.StackLimit；不含 guard）
  top             : u32             // = StackRegion.top（TEB.StackBase；16 字节对齐）
  usable_bytes    : u32             // = StackRegion.usable_bytes（不含 guard）
  guarantee_bytes : u32             // guest SetThreadStackGuarantee 的每线程记录
  host_base       : uintptr_t       // = StackRegion.host_base（区域/guard 起点的宿主地址；不入 guest 结构）
  host_top        : uintptr_t       // = StackRegion.host_top（SP 切换目标）
  region_kind     : Stack (04)
  owner           : GuestThreadCtx* // 仅诊断
}

DynamicStackDesc {                  // 每线程动态 alloca bump 区（§3.4.1；04 分配）
  base            : u32             // arena 内
  limit           : u32             // base + capacity
  sp              : u32             // bump 游标
  // mark/restore 使用调用前的 sp；函数退出由 FramePlan/frame_restore 归还
}

FramePlan {                         // 05 规划、03 消费（§3.4.1）；每函数
  extent_lo, extent_hi : i32        // guest EBP 偏移包络（含 helper 栈效应）
  materialized slots   : ...        // Ssa / Materialized / ArgMaterialized
  fh                   : u32        // 稳定 frame handle（函数入口捕获）
  align                : u32        // max(guest 要求, 宿主 ABI)
  dynamic_stack        : bool       // 是否有动态 alloca（→ frame_alloca/restore）
  arg_materialized     : ...
  arena_stack          : bool       // 主方案 true；fallback false（显式物化）
}

StackQueryResult {                  // 05→07（A19/P5；fault 地址分类，与 07 FaultClass 对齐）
  kind            : {NotStack, StackUsable, StackGuard} // StackGuard → 07 FaultClass::StackGuard
  owner_tid       : u32             // 所属 guest 线程（找不到 = 0）
  desc            : StackDesc*      // 所属线程的栈描述（若在栈区）
  // 07 填 FaultRecord/分类；05 不构造 ER/CONTEXT
}

HostStackBounds {                   // 仅 win64 用；进入/退出 arena 栈时保存/恢复
  saved_stack_base   : u64
  saved_stack_limit  : u64
  saved_dealloc_stack: u64          // 非公开字段（+0x1478）
  set_for_arena      : bool
}
```

#### 4.1.2 `GuestThreadCtx`

```text
GuestThreadCtx {
  tid                 : u32
  handle              : u32           // guest thread handle（10 在 handle 表分配后回填；WinMM ctx 无句柄 = 0）
  kind                : {Main, GuestCreate, WinmmCallback}
  is_main             : bool
  control             : ThreadControl*   // 05 拥有；10 的 handle 指向它（A16）
  peb_handle          : u32           // 01 创建/初始化的 PEB；05 只保存 handle（A3）
  stack               : StackDesc       // 消费 04 StackRegion（A8）
  teb                 : u32            // guest TEB handle（arena；RegionKind::Teb）
  tls_array           : u32            // TEB+0x2C 指向的镜像数组 handle
  tls_values[64]      : u32            // 宿主侧真值
  fls_values[64]      : u32            // 宿主侧真值
  last_error          : u32            // 真值（TEB+0x34 镜像）
  ptd_handle          : u32            // 仅由 11 accessor 解析/缓存；本模块不写（可为 0）
  eh_state            : void*          // 06 放 EhThreadState（A9；Stage 0 为空）
  fault_state         : void*          // 07 放 ThreadExceptionState（A9；Stage 0 为空）
  fp_env              : void*          // 09 的 FpEnvState（仅 M2；M1 默认空；L1）
  module_state        : void* [kThreadAuxSlots] // 可选：06/07/09/11 的稳定 module_state 映射（若不用显式槽）
  hooks               : GuestThreadHooks* // init/exit（06/07/11 注册）
  dynamic_stack       : DynamicStackDesc   // 动态 alloca（§3.4.1；无常量分配时可为空）
  message_port        : u32            // 10 的 MessagePort/线程端口 handle（不透明；05 不解释消息语义）
  child_ctx           : bool            // 是否是回调线程（WinMM）而非 handle 线程
}
```

- **`tls_values`/`fls_values` 是宿主侧真值**；`tls_array` 是对 TEB+0x2C 的 guest 兼容镜像。若后续选择“以 guest 数组为真值”，只需改变 `TlsGet/Set` 的读写路径，不改接口（§8 U4）。
- **`eh_state`/`fault_state`（A9；review-b-post 已冻结）**：两个**明确、独立的槽**；06 在其 `eh_state` 放 `EhThreadState`、07 在其 `fault_state` 放 `ThreadExceptionState`——**两个独立对象，不共享/不投影**。Stage 0 两者为空；05 只负责槽初始化为空/生命周期 hooks，不解释字段。**05 不另存 translator 真值**；translator 由 07 的访问器在 guest PTD `+0x80` 或 07 的 host 状态中读写（07/11 定）。**本模块不读写 PTD 异常字段**。
- **`fp_env`（L1）**：M1（09 默认）不保留 per-thread x87 CW/MXCSR，`fp_env=null`；若用户选择 M2/保留 guest FP 数学代码，09 在该槽放 `FpEnvState`，由 09 定义 init/reset，05 负责每线程槽位与线程退出时机。
- **`module_state`（可选）**：若 06/07/09/11 选择稳定的 module_state 索引而非显式槽，使用固定模块表；显式 `eh_state`/`fault_state`/`fp_env` 是主映射（A9 要求稳定映射）。
- **per-thread hooks**：`init(ctx)` 在 ctx 建立后、start 之前（不得调用 guest 代码）；`exit(ctx)` 在 FLS 回调之后、销毁之前（在 arena 栈上）。用于 06/07/09/11 清理 host 侧状态；若异常 → terminate。
- **`ptd_handle`**：仅 11 的 accessor 可解析/缓存；本模块不硬编码 `0x55A230`，也不分配/写 PTD。
- **`message_port`**：10 的 MessagePort/线程端口 handle；05 只保存、不解释队列/消息，等待接入见 §3.7.4（A16）。

#### 4.1.3 `ThreadControl` / `ThreadTable`

```text
ThreadControl {                      // 05 的线程控制对象；10 的 handle payload 引用它
  tid              : u32
  owner_ctx        : GuestThreadCtx* // 线程存活期间有效；退出后仅保留 exit_code 等
  suspend_count    : atomic<u32>     // CREATE_SUSPENDED 初始 1；Resume 减
  state            : {Created, Suspended, Running, Exiting, Dead}
  exit_signaled    : atomic<bool>    // FLS 回调完成后置位
  exit_code        : atomic<u32>
  priority         : i32
  handle_refs      : u32             // 句柄表引用计数（10/04；05 不建 guest 句柄）
  wait_state       : ThreadWaitState // 05 的阻塞/唤醒接入（10 的 Wait*/MessagePort 用；A16）
}
ThreadTable {                        // 进程级；mutex 保护
  live: map<tid, ThreadControl*>
  next_tid: atomic<u32>              // 例如 0x1000 起、步进 4（实现选择）
}
```

- `ThreadTable` 的锁只保护表/生命周期字段；**不**在持锁时调用 guest 代码或等线程。创建/退出/TLS 索引清零的锁序需与 04/TLS 分配器约定（§4.3）。
- `ThreadControl` 由 **05 准备/返回**（A16）；**10 用 04 handle table 创建 guest 句柄并回填 `handle`/`handle_refs`**，再返回 handle。`ThreadControl` 在主线程/回调 ctx 中的 `control` 可空（WinMM 无句柄）；等待/退出码 API 主要对 `GuestCreate` 线程。
- `wait_state` 只表示“这个 guest 线程在等待/可被唤醒”的宿主同步接入（CV/条件）；**等待对象语义、消息队列、MessagePort 归 10**（§3.7.4、A16）。`ThreadWaitState` 由 05 持有：宿主 mutex/CV + waiting/超时标志/唤醒原因；10 的 `MessagePort`/同步实现构造谓词并在事件到达时调 `ThreadWait::wake`；`WaitRequest`、返回码、`wakeMask` 归 10。05 不解释消息/对象。

#### 4.1.4 TLS/FLS 表

```text
TlsService {                         // 进程级（05；10 暴露 API）
  used_mask    : u64                 // 0..63
  values       : per-thread[64]      // 真值在 GuestThreadCtx
  mutex        : lock
}
FlsService {
  used_mask    : u64
  callbacks[64]: guest_fn32          // FlsAlloc(callback)
  values       : per-thread[64]      // 真值在 GuestThreadCtx
  mutex        : lock
}
```

- `TlsAlloc/FlsAlloc` 返回索引入 [0,63]；无效/全满返回 `TLS_OUT_OF_INDEXES`/`FLS_OUT_OF_INDEXES` 并设 last error（10 按文档）。
- **新索引清零所有现存线程**：在分配器锁内遍历 `ThreadTable.live`，在每线程 `tls_values`/`fls_values` 写 0；线程创建时全 0。必须按一致锁序；新线程创建与索引分配并发时通过锁序/二阶段避免漏清（见 §4.3 待确认）。
- 释放索引：清除 `used_mask` 与 `callbacks`；**不**清零其它线程现有值（下次分配时清零）。`TlsFree`/`FlsFree` 的并发/文档语义由 10 定义。
- **不把 FLS 映射到 TLS**（旧 AOT 偏差 4 不继承）：两个索引空间独立、两个数组。

#### 4.1.5 PTD（宿主侧视图；对象在 guest 内存，由 11 分派）

```text
PtdView {                            // guest 0x214 字节；字段偏移见 §4.4
  handle : u32                       // guest handle（0 = 无）
  size   : 0x214
}
```

- 05 **不**创建/初始化/释放/写 PTD；11 或 guest CRT 做。05 只提供：每线程 FLS 值/索引、FLS 回调（`_freefls`）、线程生命周期；11 用 `PtdView`/accessor 读/写字段；**06/07 的 `ptd_ea` 与 PTD 字段读写一律经 11 的 accessor（A9）**；06/07 的 host 状态放在 05 的 `eh_state`/`fault_state` 槽（§3.10）。
- `PtdView` 字段访问视为 guest 内存访问（04 的 helper），需在 guest 线程上下文内进行。

#### 4.1.6 `GuestTeb`（guest x86 TEB；与 host TEB 无关）

- 字段表见 §3.9.2；`self`、`stack_base`、`stack_limit`、`unique_thread`、`tls_array`、`peb`、`last_error` 等。偏移常量放进单一 `GuestTebOffsets` 表；**host TEB 的偏移放进独立 `HostTebOffsets` 表**（不同文件/类型），避免再次混淆（`stack-arena.md` §1.5）。

### 4.2 伪代码（关键路径）

#### 4.2.1 `CreateThread`（A16：10 API/handle，05 prepare/ThreadControl/生命周期）

```text
# 10 侧外壳（API 语义/参数校验/错误码/返回 handle）
CreateThread(args):
  if lpStart == 0: return 0 + ERROR_INVALID_PARAMETER
  # 10 先做 Win32 参数校验；不解析 start（05 做）
  Result<ThreadControl*> r = ThreadManager.prepareGuestThread({
        start_guest_fn32=lpStart, param=lpParameter, stack_size=dwStackSize,
        flags=dwCreationFlags, attributes=..., tid_out=... })
  if r.failed(): return 0 + last_error(10 mapping)                # 05 已回滚 ctx/栈
  ThreadControl* ctrl = *r
  handle = HandleTable.add(Thread, ctrl)                          # 10 经 04 创建 guest 句柄
  if handle == 0:
      ThreadManager.rollbackPreparedThread(ctrl)                  # 05 释放栈/ctx
      return 0 + ERROR_NOT_ENOUGH_MEMORY                         # 10 的错误码
  ThreadManager.commitThreadHandle(ctrl, handle)                  # 10 回填
  *lpThreadId = ctrl.tid                                         # 10 写回
  if ThreadManager.startGuestThread(ctrl).failed():               # 05 建 host 线程；suspend gate 在 wrapper
      HandleTable.close(handle)                                   # 10 回滚 handle
      ThreadManager.rollbackPreparedThread(ctrl)
      return 0 + last_error(10)
  return handle

# 05 侧 prepare（调用者线程；不含 handle、不建 host 线程）
prepareGuestThread(req):
  fn = FunctionTable.resolve(req.start_guest_fn32)                # 05 调 02；缺 → 按 §5.2 abort
  if !ThreadTable.canAdd(): return Error(...)                     # 资源失败 → 10 映射错误码
  stack = 04.reserveStack({usable_bytes=req.stack_size, guard_bytes=..., align=...})  # StackRegion (A8)
  # P4: base=guard 起点；usable_low=base+guard_bytes；TEB StackLimit=usable_low、StackBase=top
  ctx = new GuestThreadCtx(tid=newTid(), kind=GuestCreate, peb_handle=01.peb,
                           stack=stack, dynamic_stack=04.reserveStack(... if FramePlan),
                           teb=04.allocPinned(Teb), tls_array=04.allocPinned(Teb))
  ctx.initTeb(pid, tid, stack, tls_array, peb)                     # 05 写 TEB 数据对象；不建 PEB
  ctx.hooks.init(ctx)                                              # 06/07/09/11；Stage 0 可空
  ctrl = new ThreadControl(tid, ctx, suspend=(req.flags & CREATE_SUSPENDED))
  return ctrl

# 05 侧 wrapper（startGuestThread 后；host 线程 OS 栈）
hostThreadMain(ctrl):
  wait until ctrl.suspend_count == 0
  HostStackSwitch.enter(ctx.stack, [] {
      bind current = ctx                              # thread_local
      apply HostStackBounds(win64)
      01.notify_thread_attach(ctx)                    # DLL_THREAD_ATTACH（ctx/TEB/TLS 已建立）
      result = fc(ctx)                                # host ABI call to guest start(parameter)
      runFlsCallbacks(ctx)                            # §3.9 on arena stack
      01.notify_thread_detach(ctx)                    # DLL_THREAD_DETACH（FLS 之后；§3.7.3）
      ctx.hooks.exit(ctx)                             # 06/07/09/11 host cleanup; may terminate
      ctrl.exit_code = result
      ctrl.exit_signaled = true; notify waiters      # only after FLS + hooks
  })                                                  # boundary: Stage0 terminate / 完整集 terminate
  unbind; restore HostStackBounds
  release stack/TEB/TLS; ctrl owns exit_code
```

#### 4.2.2 线程退出与 FLS 回调

```text
onThreadExit(ctx, code):
  # already on ctx arena stack, current ctx bound
  runFlsCallbacks(ctx):
    for i in 0..63:
      cb = FlsService.callbacks[i]
      if cb != 0 and ctx.fls_values[i] != 0:
          call guest cb(ctx.fls_values[i])            # 02 stdcall 1 arg
          # exception/fault -> terminate (uncaught thread exception)
  01.notify_thread_detach(ctx)                         # DLL_THREAD_DETACH（FLS 之后；§3.7.3）
  ctx.hooks.exit(ctx)                                  # 06/07/09/11 host cleanup
  mark ctrl dead/signaled; notify; bind/unbind handled by switch
```

#### 4.2.3 WinMM 回调入口（10 的服务线程调 05）

```text
WinmmCallbackRunner.invoke(const GuestCallFrame& call, const WinmmFire& fire):
  ctx = winmmCtx                                    # prepared at first timeSetEvent (guest thread)
  if currentGuestCtx != null: abort                  # no nested arena->arena
  HostStackSwitch.enter(ctx.stack, [] {
      bind current = ctx
      apply HostStackBounds(win64)
      fn = FunctionTable.resolve(fire.proc)           # 02 TimeProc (stdcall 5 args)
      fn(fire.id, fire.msg, fire.user, fire.dw1, fire.dw2)   # host ABI call
  })                                                  # any escape -> terminate
  unbind; restore HostStackBounds
  return to service thread
```

- 10 的 `WinmmFire` / 02 的 `GuestCallFrame` 字段以 10/02/05 最终冻结为准（N5）；05 拥有 `WinmmCallbackRunner`，10 调它。

- `timeSetEvent` shim 在读参数/校验后先 `WinmmCallbackRunner.ensurePrepared()`（调用者线程；分配栈/TEB/TLS/ctx；失败 → 返回 0 + MMRESULT），再把 timer 登记到 10 的服务；`timeKillEvent` 不触碰本模块的栈。
- 回调返回后服务线程更新 timer 记录（one-shot/periodic/cancel）并唤醒同步 kill；`invoke` 期间不持服务锁。10 的 timer 服务线程可以复用旧 `WinmmTimerService` 的调度/锁结构（§7）。

### 4.3 跨模块接口清单

| 对方 | 本模块**需要**对方提供 | 本模块**提供**给对方 |
|---|---|---|
| **01 装载/启动** | 进入 guest 前的字节/基址/**PEB（01 创建/初始化）**/PID；主线程 PE `SizeOfStackReserve`；进程退出路径；模块/导出（Fls* 四个，**按 profile**）；**loader 的 DllMain 线程通知钩子**（`notify_thread_attach/detach`）；入口调用的 `EntryInvoker` | `acquireMainThread()`（建主 ctx/栈/TEB；**不建 PEB**；PEB 只存 handle；返回 handle/entry 前状态）；`onProcessExit()`（不跑 guest FLS，停止宿主服务）；**`run_on_guest_stack(ctx, fn)`**（01 的 `EntryInvoker` 用它进入 guest 栈；主线程启动也走它）；TEB 数据对象 + PEB handle（不创建 PEB）；线程表；线程创建/退出时调 01 的 DllMain 钩子 |
| **02 函数/ABI** | `guest_fn32` 类型与调用：thread proc `DWORD f(LPVOID)`（stdcall 1 参）、TimeProc 5 参 stdcall、FLS callback `void f(PVOID)`、WndProc/COM 回调；**函数表/ABI 类型**；签名分类覆盖；type-erased `GuestCallFrame`/arg_area | **start 解析归 05（A16）**：05 查 02 的函数表/ABI；未知目标按 §5.2 abort；本模块提供 ctx/栈/线程、回调 entry（02 的 `GuestCallFrame` 的 **arg_area 物化在目标 guest 线程的 arena 栈/临时区**，生命周期到调用返回；跨线程回调在目标 ctx 栈上）；不设计签名 |
| **03 指令/生成** | 无 guest ESP/EBP/guest FS/GS 的生成（A3：03/06 把 `fs:0` 当识别/改写形态；其它段访问生成期 abort）；函数 prologue/epilogue；`FramePlan` 的 SSA/物化槽划分；alloca/probe/fuzzy-sp 的 lowering；`fs:0`/EH 注册的丢弃/映射；host 调用/返回；异常不跨切换；host 展开信息 | **`FramePlan`+`frame_base`/`frame_alloca`/`frame_restore`/`frame_materialize_arg`**（§3.4.1）；arena 栈/栈界/16 对齐；`DynamicStack`；`StackSurface` 识别侧清单（§2.5）；线程入口/回调边界 |
| **04 内存/arena** | **`Arena::reserveStack(StackRequest{usable_bytes,guard_bytes,align}, &StackRegion)` → `StackRegion{base(guard 起),guard_base,usable_low(=base+guard_bytes),top,usable_bytes,guard_bytes,host_base,host_top}`（A8/P4）**；guard/预提交/页面登记为 Stack；TEB/TLS 页 pin；`DynamicStack` 区分配；handle table（**10 建 thread handle**）；进程级锁；访存提交账本 | 栈/`DynamicStack` 请求/释放需求（§3.2/§3.4.1）；TEB/TLS 页需求；`ThreadControl` 的 signaled/等待状态；线程表锁序约定；arena 栈区不得与其他区域重叠 |
| **06 EH** | **06 提供/拥有 per-thread `EhThreadState`（独立对象）**（放 05 的 `eh_state` 槽；05 只给槽/hooks）；`Command_Exit_Exception` 正常退出处理；host/guest 异常隔离；线程入口/回调边界的未捕获异常语义；FLS 回调中的异常；host 展开穿过 host shim 帧的约定；prologue helper 栈效应进 `FramePlan.extent` | 每线程 `GuestThreadCtx::eh_state`/hooks；线程入口与回调**异常边界**（不跨切换）；同线程回调不切栈；主线程/worker 的隔离；Stage 0 的 terminate 接口 |
| **07 故障桥** | **07 提供/拥有 per-thread `ThreadExceptionState`（独立对象，与 06 的 `EhThreadState` 分开）**（放 05 的 `fault_state` 槽）；两端 host fault 捕获（VEH/signal/Mach）、故障线程 ctx、栈界；栈溢出/guard 的识别/终止（可映射异常码）；translator（11 的 PTD accessor）；**`FaultPolicy`**（12 `Mode` 的投影，FB-D5）；不跨切换、不复活到 OS 栈；signal altstack；guest SP/FP 的派生口径 | `StackDesc`/guard 边界 + **`StackQuery`（guard/usable/所属线程）**；每线程 `fault_state`；线程入口/回调边界；不切栈的异常路径约束；Stage 0 的最小终止点；host SP/FP 低 32 位可作派生近似（精确需 03 state thunk） |
| **09 FP** | M1 默认无 per-thread FP env；M2 时定义 `FpEnvState` 的 init/reset/语义，使用 05 的 `fp_env` 槽（L1） | `GuestThreadCtx::fp_env` 槽位/生命周期（M1 为空）；05 不实现 FP 数学/控制字 |
| **10 shim** | `CreateThread`/`ResumeThread`/`SetThreadPriority`/`ExitThread`/Wait*/Tls*/Fls*/`timeSetEvent`/`timeKillEvent` 的 **API 外壳、参数校验、last-error、句柄创建（经 04）**、同步原语、**MessagePort/消息队列/唤醒**；不透传；host 异常隔离；`ShimBoundary`（A25）；线程安全；主线程限定 API 的检查 | **`prepareGuestThread`/`startGuestThread`/`rollbackPreparedThread`（A16）**、`ThreadControl`、ctx/栈/回调 runner；TLS/FLS 服务；FLS 回调/PTD 归属（11）；线程句柄唤醒/等待状态；**`ThreadWait` 接入（给 10 的 MessagePort/同步使用）**；WinMM 回调栈；异步回调入口与异常边界；`currentThreadCtx()`；Fls* 导出按 profile |
| **11 CRT/PTD** | `__mtinit`/`__getptd*`/`__beginthreadex`/`_threadstartex`/`_endthreadex`/`_freefls`/`_set_se_translator` 的保留或替换；**PTD（guest 0x214）的分配/初始化/字段读写/释放与访问器（A9）**；FLS 回调由 guest 代码实现；CRT 是否替换的决定；PTD 懒分配/释放；`GuestEnvProfile` 的 FLS/TLS 选路 | 每线程 FLS/TLS 值/索引服务；FLS 回调调度与线程退出；TEB 布局/TLS 镜像；线程 id/last error；线程生命周期；**PTD 仍为 guest 对象（05 不分配/不写字段）**；06/07 经 11 的 PTD accessor；`PtdView` 访问在 guest ctx 内 |
| **12 构建/验证** | 两端编译（展开信息、stack protector 选择、Stage 0 生成 TU 关闭 host C++ EH / 完整集不得 `-fno-exceptions`（A30））；`GuestEnvProfile`/FLS 导出面 pin（A10）；**`Mode`/`CheckPolicy`（Full=Checked、Stage0=Unchecked/可显式；与 07 `FaultPolicy` 同投影）**；W1–W12 + W13–W17 实验；测试 harness；不设 oracle | 栈/线程/TLS 的验证锚点/诊断读数；W 实验所需本模块接口；Stage0/完整集边界；两端同价交付 |

**`run_on_guest_stack` / arg_area 约定（与 01/02/10）**：
- 01 的 `EntryInvoker::call_entry` 进入 guest 入口时用 05 的 `run_on_guest_stack`（主线程：切到 arena 栈并调用 02 的 typed entry；之后的线程/回调走同一入口语义）。
- 02 的 type-erased 回调（`GuestCallFrame` + invoker）需要 05/04 在**目标 guest 线程的 arena 栈**（或本次调用的临时物化区）提供 arg_area；`arg_area` 的 32 位地址是 guest handle，写入的 32 位值由 02 给；生命周期到调用返回；同线程回调不切栈（§3.6），跨线程回调由 `enterBoundThread` 切到目标 ctx 栈后物化。
- `run_on_guest_stack` 与 §3.6 的规则一致：同线程/同 ctx 直接调用；异线程/无 ctx 需绑定并切栈；不能从另一个 guest 线程的 arena 栈嵌套切；入口是异常边界（§3.6）。
- **与 10 的命名统一（N7）**：10 的 `invoke_on_current_stack` 是 `run_on_guest_stack(currentCtx, fn)` 在“当前 ctx 已在栈上”的别名；**05 为唯一实现**，不为它另建路径。10 的 `ThreadManager::invoke_winmm_callback(GuestCall&, const WinmmFire&)` 是 WinMM 边界的 10 侧外壳，05 的 `WinmmCallbackRunner` 是执行体；两者共享 02 的 `GuestCallFrame` + `WinmmFire`（N5，字段以 05/10 对齐为准）。

**`ThreadWait` / `MessagePort`（A16）**：
- 05 提供 `ThreadControl.wait_state` 与 `ThreadWait::wait(ThreadControl&, WaitPredicate, timeout)`/`ThreadWait::wake(ThreadControl&)`：阻塞当前 guest 线程的宿主线程，不解释对象/消息。
- 10 提供 `MessagePort`（队列/唤醒/`wakeMask`）、同步对象状态与 `MsgWaitForMultipleObjects` 语义；10 构造等待、在到达/超时时调 05 的 wake/等待返回；`GuestThreadCtx.message_port` 只保存 handle。
- **谁拥有队列/唤醒**：10（消息服务）；**谁拥有线程阻塞**：05（线程等待接入）；与 A16 一致。05 不把消息语义放进线程等待，也不透传宿主消息。

### 4.4 PTD 字段引用（05 不读写；供 06/07/11 对齐）

> 来源：`tls-lifecycle.md` §1.2.2；PTD 0x214 字节，guest `__calloc_crt` 分配。

| 偏移 | 用途（引用） | 主要使用者（新方案归属） |
|---:|---|---|
| +0x00 | tid | 11（guest `__initptd`/`_threadstartex` 写） |
| +0x04 | 启动/临时块字段；`_threadstartex` 复制 | 11（MF 才用；当前不支持） |
| +0x08/+0x0c | errno / doserrno | 11 |
| +0x14 | rand seed | 11 |
| +0x54/+0x58 | CRT 线程 start / arg | 11（`__beginthreadex`/`_threadstartex`；MF 不支持） |
| +0x5c | 异常动作表 | 11/06 |
| +0x68/+0x6c | locale（mbcinfo/locinfo） | 11 |
| +0x78/+0x7c | terminate/unexpected handler 指针 | 11 |
| **+0x80** | **SEH translator 函数指针**（main 安装/复位；新线程不继承） | **07**（调用语义）/11（`_set_se_translator` 实现） |
| **+0x88** | 当前异常记录（`EHExceptionRecord*`） | **06/07** |
| **+0x8c** | 当前 exception context 指针 | **06/07** |
| **+0x90** | 未捕获/嵌套异常计数（`current_exception`/`uncaught`） | **06** |
| **+0x94** | 异常规格 | **06** |
| **+0x98** | 待析构异常对象链（frame info list） | **06** |
| **+0x20c** | rethrow/catch 状态标志 | **06** |

- 本模块**不**写这些字段；Stage 0 它们即使由 guest CRT 写成初值也无人消费；完整集 06/07 按上表使用，生命周期挂钩在 05 的 per-thread hooks/FLS 回调里。
- 新线程 translator 初值 NULL（`__initptd` 不写 +0x80，`_threadstartex` 不复制）——这是目标语义；05 不继承主线程的 translator。

### 4.5 待其他模块确认的接口（未定项）

1. **01/10/12**：WMV/MP4/MF 的拒绝点在 **MFSession ctor 之前**（否则通用 `CreateThread` 会忠实跑 ConcRT）；由谁实现文件名/组件门控？本模块不按 start EA 拒绝。
2. **10**：DShow shim 是否调用 `IAsyncReader::Request`（决定 0x402380 线程是否存在）；当前支持声明不含它；本模块通用 `CreateThread` 可执行 raw 线程但 DShow 的事件/并发契约不在本模块。
3. **02**：thread proc/TimeProc/FLS callback/WndProc 的 `guest_fn32` 类型与调用约定；`FunctionTable.resolve` 的稳定入口；运行时解析失败按 §5.2 响亮 abort（不是普通错误码）——需 02 给诊断/EA 上下文。
4. **03**：Host 编译器 flags（unwind 信息、stack protector、Stage 0 生成 TU 关闭 host C++ EH/完整集不得 `-fno-exceptions`）；`FramePlan` 的 extent/物化槽划分与 `frame_base` 的签名（03 草案 `frame_base()` vs 需要显式 `FrameAnchor`）；`frame_alloca`/`frame_restore` 的动态栈实现（本模块默认 `DynamicStack`；03 当前禁止 host alloca/VLA，不能两文档各指一边，见 §8 U12）；`__alloca_probe*`/fuzzy-sp/`fs:0` 是否全部可生成；host 帧大小/余量；`&arg` 物化；**`FaultSiteDesc`/`state_thunk`/host PC→guest EA 表（A5/H5）**——05 的 guest SP/FP 派生依赖它。若 03 无法在 arena 栈上生成某形态，必须生成期 abort（不能运行时掏 guest ESP）。
5. **04**：04 已按 A8/P4 修订 `StackRegion`/`reserveStack`（`base`=guard 起、`usable_low=base+guard_bytes`），05 已消费（`usable_low` 取 `StackRegion.usable_low`）；**接口已对齐，无待确认**。剩余实现协调：TLS 分配器与线程表的锁序、进程退出时栈释放、`DynamicStack` 区分配（04 已含）；基址/4G 对齐由 01/04。
6. **06/07**：per-thread hooks 的调用时机与异常语义；06 的“host 私有 ThreadExitRequest 不可被 guest catch”能力（若实现 `ExitThread`）；07 的栈溢出/guard 终止与异常码 + `StackQuery` 接口；per-thread translator（07 访问器，11 的 PTD accessor）；guest SP/FP 的派生口径；不跨切换的强制。
7. **11**：CRT 是否替换、FLS 回调（`_freefls`）的保留/替换、`_set_se_translator` 的 host/shim、`__beginthreadex`/`_endthreadex` 的保留；若替换，05 的 FLS 服务/线程 hooks 仍需正确（不依赖 guest PTD）。**PTD owner/accessor、FLS 默认 profile（A9/A10）已按对应模块修订，不再列为待确认。**
8. **11**：`_freefls`/FLS 回调与 PTD 释放的顺序；`__freeptd`（`_endthreadex` 路径）与 05 的 FLS 回调顺序不要重复释放；MF 不支持时该路径走不到，但接口保留。
9. **10**：**A16 分工、`ThreadControl`/`MessagePort`/`ThreadWait` 已按 10 修订（无待确认）**；剩余：`ThreadPrepareRequest`/回滚顺序/失败错误码映射的最终字段；`ExitThread`/`SuspendThread` 的 Stage 0/完整集语义；线程句柄等待/超时/`WaitAll`；TLS/FLS 失败返回码；宿主 shim 帧的展开/异常隔离（A25）。
10. **12**：W1–W12 + 本模块 W13–W17；两端编译（展开信息、stack protector）与测试设施；是否用 `pthread_attr_setstack`（mac 新建线程）作为实现优化；**`T-EH`/`GuestEnvProfile` pin（A30/A10）已按 12 修订，不再列为待确认。**
11. **01/10/11/12**：XP/缺 FLS 的显式 profile 变体（`AbsentXp`）开关/验证矩阵与 `GetProcAddress` 在该 profile 下的答案；C++ 运行时/宿主库在 arena 栈上的调用是否被允许（W12）。
12. **10/01**：`run_on_guest_stack` 的调用方（01 EntryInvoker/02 callback/10 回调）与 `notify_thread_attach/detach` 的顺序/线程安全；**FLS 回调与 DLL_THREAD_DETACH 顺序（Vista+ 公开实现为 FLS 先；目标待 01/11 核）**；WinMM 系统线程在目标是否通知 DllMain（[待核]）。
13. **09**：M1 默认 `fp_env=null`；若选 M2/保留 guest FP 数学代码，09 需定义 `FpEnvState` 的 init/reset/线程退出语义（L1）。05 只给槽位/生命周期。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期（构建）abort（由 03/06/11 执行，本模块提出要求）

- 未识别的线程/回调入口：`StartAddress`/`fptc`/FLS callback 在被取址/立即数传入处应为 02 函数表成员；若构建期发现站点调用 `CreateThread`/`timeSetEvent` 的 start 不在函数表 → 生成期报告（或运行时 abort，见下）。
- 未识别的栈形态：需要 guest ESP/EBP、不能降低的 `__alloca_probe*`/fuzzy-sp/显式 ESP；没有可物化的 `&arg`；guest `fs`/`gs` 实际访问（除已处理的 fs:0 模式）→ 生成期 abort。
- 不支持的线程 API 被引用的路径（MF/ConcRT 等）在生成期标注；若入口不可达可排除（按闭包/组件门控），不要悄悄生成一个假线程。
- 栈/线程生成要求（host 栈 arena、异常不跨切换、shim 帧可展开）无法满足 → 生成配置错误。

### 5.2 运行期

| 情形 | 处置 |
|---|---|
| `CreateThread` 参数非法/资源不足 | 按 Win32 语义返回 0 + `last_error`（10）；不产生半初始化线程；栈/句柄回滚 |
| `CreateThread` 的 start 解析失败/未知间接目标 | **响亮 abort**（不是返回失败；02/03 的“未知目标=abort”原则）；带 EA/线程信息 |
| guest 线程内部未捕获的 C++ 异常/硬件 fault | 线程入口边界 catch → **terminate**（目标无 catch）；不跨线程；不向 OS 栈传播；06/07 定诊断/退出码 |
| WinMM 回调内未捕获异常/fault | 同上，在回调边界 terminate；服务线程不继续、不被主线程 catch |
| 栈溢出/guard fault | fatal terminate（Stage 0）；完整集按 07 的终止/异常码（不恢复）；不得写坏相邻栈/内存 |
| FLS 回调内异常/fault | 线程退出边界 terminate；不让线程“半退出”后继续 |
| `ExitThread`（未支持时） | Stage 0 响亮失败/abort；不忽略；见 §3.7.3 |
| 不支持线程 API（SuspendThread/TerminateThread/CreateRemoteThread/CreateTimerQueue*/UMS） | 10：响亮失败/abort；不静默 no-op；不把宿主对象透传 |
| `timeSetEvent` 参数非法 | 10 按 Win32 返回 MMRESULT/0（不创建 timer）；prepare 失败返回 0 |
| `TlsAlloc`/`FlsAlloc` 索引耗尽 | 返回 `*_OUT_OF_INDEXES` + last_error（10）；不越界写 |
| `TlsSetValue`/`FlsSetValue` 非法索引 | 返回 FALSE + last_error（10） |
| 线程退出时 `ThreadControl` 被等待/关闭 | 句柄等待 signaled；关闭句柄不杀线程；对象引用计数 |
| 使用已退出线程/无效句柄 | Win32 语义/10 的错误码；本模块不让栈/TEB 悬垂被运行时访问 |
| 进程退出时 host-only 工作线程/服务仍在 | `onProcessExit` 请求停止；不等可能永不结束的 guest 线程；不跑 guest FLS；进程终止 |

### 5.3 UB / 用户口径

- guest 用非法指针/悬垂指针/数据竞争访问栈或 TEB：属 UB（方案 §1.1），不要求模拟；可能触发 host fault/损坏；Stage 0 终止。不要为这些加特殊检查。
- 将 host 栈帧/64 位地址当作 guest 对象读取：UB；正常生成的代码不会把 host ABI 帧当 guest 对象（方案 §1.3 的限定）。
- 把 guest 线程栈/句柄地址传给宿主系统或作为宿主指针使用：不支持；shim 只接收 32 位 handle。
- host 异常被 guest `catch(...)` 接住：不允许（混合边界）；06/10/07 必须隔离；本模块的终止边界（线程入口/异线程回调）不把 host 异常转成 guest 异常；Stage 0 生成 TU 无 host C++ EH（A30）。
- 优先级/宿主调度不保证；不算语义。线程竞争时序不保证。
- UB 选择（如 guest float→int 越界等）属 09，与本模块无关。

### 5.4 分阶段（与 06/07/11 的接口）

- **Stage 0**：按 §3.12 表；不提供/不消费 per-thread translator 与异常状态（`eh_state`/`fault_state` 空）；`__CxxThrowException`/硬件 fault 的 terminate 由 06/07 的最小实现；**Stage 0 生成 TU 关闭 host C++ EH（A30）**；05 的 runtime/shim 边界若保留 host EH 只捕获 host 内部异常并终止（不转 guest catch），若也 `-fno-exceptions` 则平台终止；`Command_Exit_Exception` 处理归 06（若 06 不特判，正常退出会在 0x4123C4 terminate；本模块不替它决定）。
- **完整集**：06/07 接入 per-thread 异常/translator；05 的 ctx/栈/线程/回调机制不变；生成 TU 不得 `-fno-exceptions`；同线程可传播 guest 异常的 shim 帧可展开（A25）；若 11 替换 CRT，PTD/FLS/回调归属由 11 决定；05 仍提供每线程生命周期/hook。
- **Stage 0 线程状态选项**见 §8 U3；本文件主方案是“核心状态现在就做，异常槽位留空”。

---

## 6. 验证 / 观测

### 6.1 原则

- 不设独立 oracle（D6）；验收通过**存档跑已知测试路径**，不做完全一致状态比较。本模块的验证重点是**不变量/负面对照/两端一致**，不是“游戏跑多远”。
- 只有改动面需要回归才跑具名用例（AGENTS.md §18）；不把全量 ctest 当验证。
- 观察必须带命令/平台/日期；读数不进测试断言（AGENTS.md §10）。
- 两端分别验证；macOS arm64 结果不替代 win64。

### 6.2 已核实验（macOS arm64，2026-12-17）

| 实验 | 读数 | 本模块用法 |
|---|---|---|
| 4G 对齐 arena | `0x100000000`/`0x200000000` 失败；`0x300000000`/`0x400000000` 成功（`probe_mmap2`） | 基址由 01/04 选择，不硬编码（本模块只用 04 给的栈地址） |
| 手动 SP 切换/大帧/throw-catch/host 回调/4 threads | 30 checks / 0 failures；大帧走 `___chkstk_darwin`；`sp` 在 arena | 支持“主方案可行”的 macOS 子集；不代表 win64 |
| 跨手动切换异常 | `libc++abi: terminating due to uncaught exception`；exit 134 | 必须“不跨切换”；本模块边界/06 的设计约束 |
| guard/部分提交 | 访问 guard/未提交 → SIGBUS(10)，无自动增长 | guard/预提交/终止设计 |
| 尚无 | 动态 alloca/VLA 在自定义栈上的专项；真实深递归溢出；异步回调/APC；调试器/backtrace；longjmp | 列入后续（§6.4） |

### 6.3 本模块需要的探针/测试（两端，各自平台）

**A. 栈/切换**
1. `StackDesc`/TEB 字段断言：`stack` 在 arena；`top`/`usable_low` 对齐；TEB Self/StackBase/StackLimit/TLS 镜像；host（win64）TEB 字段设置/恢复后等于原值。
2. 大帧 `__chkstk`/`___chkstk_darwin` 在 arena 栈上的正确性（256 KiB/接近阈值）。
3. guard/未提交访问：进程以终止结尾（负面对照）；不产生静默写；不自动增长。
4. 跨手动切换 throw/catch 负面对照：预期 abort/terminate（记录，不把它当“待修”）；同栈内的 17 层 throw/catch 正向通过（mac 已测）。
5. host shim 帧/同栈回调的异常传播（正向/负向）；shim 不得吞 guest 异常（由 06/10 的夹具）。
6. `GetCurrentThreadStackLimits`/`SetThreadStackGuarantee` 的 shim 语义（返回 guest 栈界/记录 guarantee；不返回 host OS 栈）。
7. `FramePlan`/动态 alloca（与 03 的夹具）：`frame_base` 在函数入口捕获且不被动态 alloca 移动；`frame_alloca` 16 字节对齐、循环累积、`frame_restore` 归位；`&arg` 物化为 arena handle；fuzzy-sp `sub_479A80`/`sub_4B0360` 的 16 字节对齐与 `lea [ebx+8]` 可用；固定 probe 的 host 帧量保留。

**B. 线程/回调**
7. `CreateThread` + `CREATE_SUSPENDED` + `ResumeThread` + 线程句柄等待（模拟 DSound 的 61 event 等待/退出事件）；句柄在 FLS 后 signaled。
8. 4+ 个 guest 线程各自 arena 栈；每线程 TLS 值隔离；线程退出后 TLS/PTD 被清理/不受影响。
9. WinMM：`timeSetEvent` → timer 服务线程 → 回调在 WinMM ctx arena 栈上执行；返回后 host 栈恢复；回调内 `timeSetEvent`/`timeKillEvent` 重入；`TIME_KILL_SYNCHRONOUS` 等待；回调 throw/fault 终止。
10. 主线程/DSound/WinMM 三者的 TLS/FLS/PTD 相互隔离；主线程 translator 不影响 worker；新线程 PTD 懒分配与 FLS 回调（`_freefls`）实际执行。
11. `ExitThread`（若实现）：终止当前线程、FLS 顺序、不返回 guest；若 Stage 0 不支持，确认触发为响亮失败。
12. host-only 线程（mixer/control）`currentThreadCtx()==null`；从 host-only 线程调 guest 回调被拒（负面对照）。

### 6.4 需要运行期/别平台验证（[待核]）

- **win64 W1–W12**（协议与断言见 `stack-arena.md` §1.4；本表只写“本模块看哪条”与失败的选项）：

| W | 实验（摘要） | 本模块/设计看什么 | 失败时选项 |
|---|---|---|---|
| W1 | 4G 对齐 arena；`VirtualAlloc2` 或候选 `VirtualAlloc` | 栈/线程地址是否在 4G 对齐 arena；低 32 位=handle | 地址空间/基址问题（01/04）；与栈机制无关，不据此降级 |
| W2 | 手动切 SP + host TEB `StackBase/StackLimit`（分设/不设 `DeallocationStack`）；返回后恢复 | `HostStackBounds`/切换 stub/字段保存恢复 | 切栈或 TEB 字段合同问题；按 W10 决定 `DeallocationStack`；修正 `StackDesc`/字段 |
| W3 | 大帧（256 KiB/1 MiB，8 KiB 阈值）调用 `__chkstk`；预提交 | 预提交/`StackLimit`/host 余量/对齐 | 仅大帧/探测类：调栈大小/余量/探测策略；不是所有局部 fallback |
| W4 | C++ throw/catch 跨 17 层（含析构）；TEB 设置 | host unwinder 在 arena 栈上的 dispatch/`EstablisherFrame` 检查 | 异常路径/06 输入；若因 TEB 字段，按 W10 修；不是普通调用失败 |
| W5 | host shim 帧夹在 guest catch 之间；回调 throw 被 guest 捕获 | 同栈 host shim 帧可展开、不吞异常；06/10 契约 | 仅 shim 边界异常传播；限制跨 shim 策略/改 10 帧 |
| W6 | SEH `__try/__except`/`RaiseException`（07/06） | guest SEH 在 arena 栈上（07 范围；05 提供栈/TEB 界） | 非 C++ SEH 子集；与 W4 结合；本模块不独占 |
| W7 | 同栈 host 回调（guest→host→guest）两方向 catch | 同线程回调不切栈；异常边界 | 与 W4/W5 同类；检查是否只是回调边界 |
| W8 | 4 个 OS 线程各自切到 arena 栈（每线程跑 W3–W6） | 每线程栈/TEB/线程入口 wrapper/句柄 | 仅多线程/每线程栈；可限制线程范围/改用每线程 OS 栈，但目标 DSound 线程要求需单独立项 |
| W9 | guard/溢出：PAGE_GUARD vs NOACCESS、仅预留未提交、`SetThreadStackGuarantee`/`GetCurrentThreadStackLimits` 返回值 | 本模块的 guard/预提交/无自动增长/终止；shim 语义 | 仅 guard/溢出：改为预提交+溢出 fatal；不需普通局部物化 |
| W10 | 同一 C++ EH/SEH/大帧测试：只设 StackBase/Limit / 再设 DeallocationStack / 完全不设 | host TEB 字段合同、版本 gate、恢复 | 若缺 `DeallocationStack` 才失败 ⇒ 写进平台合同/版本检查；若全不变也通过 ⇒ TEB 依赖弱但不得据旧系统外推 |
| W11 | arena 内 throw、switch 外层 OS 栈 catch（独立子进程） | 预期 abort；验证“不跨手动切换”的边界 | 架构边界，不是 fallback 能修；须保持“同栈处理或终止” |
| W12 | host API/回溯：`GetCurrentThreadStackLimits`、`CaptureStackBackTrace`、`SetThreadStackGuarantee(0)`、`VirtualQuery` | host 库是否依赖系统栈；本模块内部不调用这些 host API | 信息项；若宿主库依赖系统栈 ⇒ 评估隔离/避免在 arena 栈调某些 API |

- **本模块追加 W13–W17**（同一 harness）：
  - W13：raw guest 线程（非 `_beginthreadex`）懒分配 PTD 后正常退出；FLS 回调 `_freefls` 在该线程 arena 栈上执行，PTD 释放；线程句柄 signaled 在回调之后。
  - W14：两个 guest 线程各自 TLS/FLS/PTD 隔离；`TlsAlloc` 新索引在所有线程初值 0；`main` 安装的 translator 不出现在 worker。
  - W15：WinMM 服务线程 → guest 回调的栈切换（含 TEB 栈界/退出恢复）；回调内调用 CRT 懒分配本 ctx 的 PTD；回调异常边界 terminate；服务线程 OS 栈不被 guest 使用。
  - W16：`CreateThread`（`CREATE_SUSPENDED`/Resume/线程句柄等待/关机）在两端；无遗漏的栈/TEB/句柄释放。
  - W17：主线程从 guest entry 起点切到 arena 栈后 `__mtinit` 的 Fls* GetProcAddress/FLS 路径/PTD 建立（与 01/10/11 的集成）；正常退出/进程终止时宿主服务收尾不挂死。
- **macOS arm64 后续**：动态 alloca/VLA、真实深递归栈溢出（非直接 guard 访问）、异步 host 回调/APC-like、调试器/backtrace、`longjmp`（目标无 setjmp）、完整 4G arena 使用、`SetThreadStackGuarantee`/`GetCurrentThreadStackLimits` host 库调用（W12）。
- **macOS x64（Rosetta）**：未做；本设计按 arm64 与 win64 两端；mac x64 需另跑 [待核]。
- **运行期计数**：DSound `0x4B5FE4` 必命中（真机/新 lift 各一次）；WinMM `0x4CFB61`/`0x4D5EAB` 的 arm 率（真机/时长/EOS 路径）；DShow `0x402DA0`/`0x40261A`；这些用于确认支持范围，不影响本模块的通用语义。
- **FLS 回调**：目标真实 Windows 上 `_freefls` 在 raw 线程返回/`_endthreadex` 的调用时机（`tls-lifecycle.md` §2.3）；新实现按设计执行，但仍需真机/两端原型验证。
- **DShow/MF 门控**：由 01/10/12 验证；本模块只提供通用线程能力。
- **A16 CreateThread/MsgWait 集成**：10 API 外壳 + 05 prepare→handle→start/rollback 的失败注入（handle 表失败、host 线程创建失败、start 解析失败按 §5.2 abort）；`MsgWaitForMultipleObjects` 由 10 消息队列/`MessagePort` 唤醒 + 05 `ThreadWait` 阻塞的端到端夹具；两端。
- **A19 栈分类**：07 用 05 的 `StackQuery` 对 guard/usable/非栈地址分类（Stage 0 终止；完整集 `FaultRecord`），不构造 ER/CONTEXT 的 05 侧测试。
- **A30 Stage 0 host EH 边界**：Stage 0 生成 TU 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`）时，05 的线程入口/回调 runtime 边界不依赖 C++ throw；完整集生成 TU 可传播；与 06/12 的 `T-EH` 探针按 TU 区分；S0-6B 窄 host try 仅作显式子配置。

### 6.5 诊断读数（默认/一次性，避免周期输出）

- 一次性启动 readout：主线程栈界/arena 基址/是否走 host 栈（调试级）；线程创建/退出日志（调试级/opt-in；不要每次回调都打）；guard/fault 终止报告（一次性，含 tid/栈界/SP/EA；EA 映射归 07）。周期性输出禁止（AGENTS.md §12.8）。
- 运行期探针：线程表的 live 计数、TLS/FLS 索引使用、FLS 回调执行计数、WinMM arm/fire 计数（与旧 AOT 的读数对照时注意平台/日期）；这些是诊断，不作正确性判据/不设 oracle。
- 两端日志字段一致：tid、kind、stack low/top、TEB handle、是否 arena、退出码、terminate 原因。退出码由 06/07 的统一策略定（本模块不定义业务终止码）。

---

## 7. 复用评估（对 `apps/emulator-lift` 的素材与旧假设）

> 原则（D10）：旧实现只是素材，**不能**作为新设计前提；每条复用按新方案重新论证。旧解释器已退役、旧 AOT 的 `X86` 可执行模型不回归；旧 `Machine`/`AotHost` 的 X86 上下文不用于新线程。

### 7.1 可复用/复制/改造候选

| 旧文件/符号 | 用途 | 处置 | 必须改造/重新论证的点 |
|---|---|---|---|
| `src/win32-obj/winmm_timers.{h,cpp}`（`WinmmTimerService`、`WinmmRunner`、`WinmmTimerFire`） | timer 表/一次性/周期/kill 同步/停止上界/锁纪律 | **可复制/改造**：保留调度/锁/有界 join/`TIME_KILL_SYNCHRONOUS` 逻辑；`WinmmRunner` 改为 05 的回调 runner；时间和写入者由 10 提供 | 去掉旧 `WinmmRunStats`/动态调用统计（解释器时代）；去掉与 guest 令牌/解释器相关注释；锁纪律必须保持“调 runner 不持锁”；时钟源（旧 `Clock`）要按 10/时间模块重接；异常/停止语义按新模型；不再由它自己铺 guest 帧 |
| `src/win32-obj/winmm_context.{h,cpp}`（`WinmmContext`） | 旧 WinMM 第二 guest 上下文（自己的 TEB/栈/TLS/`Seh`） | **不继承为 guest 上下文**；只保留 TEB 偏移常量/“每线程 TEB/TLS”教训；重写为 `GuestThreadCtx` + host 栈 + 回调 runner | 旧 `X86` 寄存器/guest ESP/手工 `beginFrame`/`endFrame`/拷贝主 TEB/进程级位图共享等都不适用于新 ABI/真线程；FLS 回调/PTD 生命周期缺失；`Seh` 状态机由 06/07 取代 |
| `src/aot/aot_winmm.cpp`（`AotWinmmRunner`） | 旧 runner（`pumpSeh`/`beginFrame`/执行 guest） | **不继承**；仅作为 timer 服务接线的参考 | 不再有 guest `X86`/`Seh`/块缓存/入口派发；改为 02 的 host 函数调用 + 05 的切栈/异常边界 |
| `src/host/audio.cpp`（`AudioEngine`、`mixLoop`、`setupFeederContext`、`registerFeeder`/`resumeFeeder`、`feederThreadMain`/`runAotFeederGuest`） | 音频设备/mixer/ring、feeder 的旧专用 host 线程 | **host-only mixer/设备/ring 可复用**；“音频 feeder 是 host 线程且只跑 `sub_4B6C30` / 按 start EA 0x4B5AA0 接管”的机制**不继承** | 新方案中 DirectSound 线程是 guest 通过 `CreateThread` 创建的真线程，执行完整 0x4B5AA0（等 61 events）；必须由 10/DSound shim 真实投递事件；旧 `setupFeederContext` 复制 `X86`/guest 模拟栈/TEB 共享不适用；`AudioEngine` 的音频线程只做 host 侧（不执行 guest 代码）；`HostCallDepth`/令牌相关假设不继承 |
| `src/win32-shim/kernel32_sync.cpp`（`shimCreateThread`、`PseudoThread`、`Wait*`、CS/事件/互斥） | 旧线程/同步 shim | **不继承伪线程/等待 abort/旧 `sub_4D5710` 合成**；API 参数读取/错误码/句柄验证/部分事件/信号量语义可参考；同步原语必须改宿主 mutex/CV 真阻塞 | 线程句柄需可等待；`TryEnterCriticalSection` 必须真 try；等待不再 abort；`ResumeThread` 启真线程；`ExitThread`/`_beginthreadex`/定时器队列等未支持项保持响亮；不把 guest 令牌/单线程假设带过来 |
| `src/win32-shim/kernel32_error_tls.cpp`（TLS/FLS、LastError） | 旧 TLS/FLS shim | **数据模型重写**；可保留索引校验/last-error 清空/`TLS_OUT_OF_INDEXES` 等文档语义；FLS 不再转 TLS、回调不再丢弃 | 旧“进程级位图 + 主/feeder 共享 TLS 数组 + FLS→TLS 同表”全部不继承；需每线程值、独立 FLS 索引空间/回调、线程退出回调、并发清零；LastError 放 per-thread ctx |
| `src/core/image.{h,cpp}`（`GuestLayout`、TEB 字段写入） | guest x86 TEB 偏移常量/栈大小概念/guard 概念 | **仅复用 TEB 偏移（+0x04/+0x08/+0x18/+0x24/+0x2C 等）与“每线程 TEB”思路**；地址布局（0x130000、0x7FFD0000、feeder/winmm 固定地址）**不继承** | 新地址由 04/01 在 arena 分配；旧 TEB 页与栈的固定地址/共享方式不适用；host x64 TEB 字段另用独立常量（`stack-arena` 风险） |
| `src/core/seh.{h,cpp}`、`src/core/host_depth.h` | 旧 guest `fs:0` SEH 链/OS 栈深度守卫 | **不继承** | guest SEH4/EH 由 06/07（host 机制）承担；`HostCallDepth` 是旧 OS 栈模型的产物，新模型用 arena guard/预提交；旧 `Seh` 状态机不用于运行时 |
| `src/win32-obj/winmm_*` 的测试（`winmm-second-context` 等） | 旧第二上下文测试思路 | 可作“要测什么”的线索；**不**作为新模型证据 | 新测试测 ctx/栈切换/TLS/PTD，不测旧 `X86`/`Seh` 状态；旧 CTest 不继承 |
| `docs/thread-model-feasibility.md` | 每线程/共享项清单、同步对象缺口、TSO/原子讨论 | **参考清单**；**不继承其前提/结论**（单线程/单令牌/GIL、方案 D、旧 AOT 栈模型、进程一份 TLS/旧 PTD） | 新方案真线程、host 栈在 arena、无 guest ESP/EBP、TLS/FLS 每线程、FLS 回调要求；其“方案 D/native override”与“伪线程”不作为新设计选项；其“ARM64 弱序漏”提醒 03/04 必须真原子 |
| `src/aot/aot_host.cpp`（`prepare`/`HostCallDepth`）、解释器/块缓存相关 | 旧执行/宿主上下文 | **不继承** | 新 AOT/生成模型无 interpreter、无 guest `X86`；新宿主上下文是 `GuestThreadCtx`；旧 `HostCallDepth` 不复用 |
| 旧 `tests/` 的 `shims-core`/`winmm-second-context`/`seh-second-context`/`audio-feeder-teb-is-own` | 旧测试 | 只作为行为线索；新测试要重写 | 旧断言建立在不共享 TLS/独立 TEB 等旧设计上，可能正好反了新要求（每线程 TLS）；不得照抄断言 |

### 7.2 明确**不继承**的旧假设（列表）

1. **旧 guest 栈模型**：guest ESP/EBP 在 guest 内存，host 用 OS 栈（`image.cpp`/`AotHost::prepare` 的 guest 模拟栈）；新方案 host RSP 在 arena，无 guest ESP/EBP。
2. **旧 host 栈/深度守卫**：OS 栈 + `HostCallDepth` 1 MiB 限制；新方案预提交 arena 栈 + guard/终止；不保留 `HostCallDepth`。
3. **TLS 共享**：主线程与音频 feeder 共用主 TLS 数组/主 PTD；新方案每线程独立（主/DSound/WinMM）。
4. **FLS 回调丢弃**：`FlsAlloc` 把回调丢掉、无 per-thread teardown（`_freefls` 不执行）；新方案必须执行 FLS 回调、线程退出清理。
5. **FLS→TLS 同表/同索引**：旧偏差 4；新方案独立 FLS 索引空间和数组。
6. **伪线程**：`CreateThread` 只发句柄、不执行 start；新方案真线程；句柄在退出后 signaled。
7. **音频 feeder 特殊接管**：按 start EA 0x4B5AA0 接管、只跑 `sub_4B6C30`、不跑 0x4B5AA0 线程体；新方案让 guest 线程执行完整线程体；通用 `CreateThread`，不按 EA 特判。
8. **WinMM 第二 `X86`/手工 guest 帧**：`WinmmContext` 的 guest 模拟栈/`beginFrame`/复制主 TEB；新方案专用 guest ctx + host 栈 + host ABI 回调 + 栈切换；guest 帧由宿主 ABI/编译器产生。
9. **旧 per-thread `Seh` 状态机**：`fs:0` 链式 guest SEH 分发（`core/seh`）；新方案 guest EH/SEH4 由 06（host 机制）/07 处理；05 不沿 guest 链分发。
10. **单线程/单令牌/GIL**：`thread-model-feasibility` 的单令牌方案、`Wait*` 必须交令牌、单线程原子简化；新方案真并行，03/04 提供原子/内存序，同步由 10 的宿主原语；05 不引入全局执行令牌。
11. **旧“唯一简单线程”前提/方案 D（native override 喂料线程）**：目标有 DirectSound 等线程（`threads.md`），方案 D/native override 已不是路线；不能把 DSound/WinMM 回调做成主循环里的确定性泵来回避真线程（D4/D12）。
12. **`WaitForMultipleObjects` 的 `sub_4D5710` 合成特例 / 未 signaled 就 abort**：新方案必须真阻塞/唤醒；DShow/clock 的事件语义归 10，不作为线程模块的合成。
13. **共享/进程一份的 TLS/PTD**（`thread-model-feasibility` 的旧描述，后来 winmm 已部分修正）：新方案一律每线程。
14. **`FlsAlloc` 被当作 `TlsAlloc`、`_beginthreadex` IAT 未实现**：新方案 Fls* 真实实现；`_beginthreadex` 不是目标 MF 路径（静态 CRT）前提。
15. **宿主系统线程/系统 WinMM/DirectShow 作为 guest 语义来源**（D2）：不继承；平台差异只在 shim 内部。
16. **旧 `thread-model-feasibility` 的“只考虑音频 feeder 一个 guest 线程”/“进程一份 TLS”**：已被 `threads.md`/`tls-lifecycle.md` 的核实推翻，新设计按核实后的范围。
17. **旧 `X86::shim.last_error`/`thread_id` 随机器走、每 `X86` 一份**：新方案 `GuestThreadCtx` 每线程独立，宿主不再有 X86 上下文。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 未决项（给选项/影响；本文件采用主方案但不替用户裁决）

#### U1 — win64 栈/线程实验（W1–W12 / 追加 W13–W17）

- **状态**：全部未运行；macOS arm64 仅同栈子集。**影响**：主方案“host 栈在 arena”在 win64 是否成立；TEB 三字段（尤其 `DeallocationStack`）是否必要；`__chkstk` 依赖 `StackLimit`；异常 dispatch 的 TEB 检查；线程入口切换；guard/溢出。
- **选项**：(a) W1–W12 全通过 ⇒ 按本设计实现，win64 主方案成立；(b) 仅某子集失败 ⇒ 按 `stack-arena.md` §1.4.4 映射到局部限制/fallback（如仅 W3 失败：大帧/探测策略；仅 W4/W5：异常边界；仅 W8：线程栈；仅 W9：guard/溢出；W10：TEB 字段合同/版本 gate；W11：异常边界），**不**宣布整个方案不成立、不预设全量物化；(c) W1 失败 ⇒ 地址空间/基址问题（04/01），与栈机制无关。
- **影响面**：本模块的 `HostStackBounds`/切换/栈大小/guard 选项；03/04/06/07 的输入；若 win64 的 C++ EH 需要 `DeallocationStack`，加版本/平台 gate；若完全不需要 TEB，仍保留设置/恢复以兼容（W10 记录）。

#### U2 — 是否用宿主标准/OS 栈 fallback

- **主方案**：host RSP 在 arena（本文件 §3）。
- **fallback 选项**：
  1. **仅子集 fallback**（推荐在 W 结果后按子情形）：例如只对某平台/某类栈探测/某类异常边界保留 arena，其余走 OS 栈 + 显式物化；代价/语义见下。
  2. **全量 OS 栈 + 显式物化**：host RSP 留 OS 栈；所有取址局部/参数/EH 可见对象/varargs 在 arena 显式物化（frame handle/parallel stack）；`&local` 由物化区 handle 提供；回调/线程的 guest 栈与 host 栈分离。**影响**：需要 arena 侧平行帧/ESP（03/04 大改）、每函数边界物化/回读写；`alloca`/fuzzy-sp 需要专门处理；guest 栈/TEB StackBase/Limit 与 host 栈不一致；异常在该模型下也要保证不跨手动切换；06/07 受影响；**这正是审计复核后不愿引入的成本**（`lift-plan-audit.md` §3.1）。
  3. **混合**：主线程 OS 栈 + 新线程 arena 栈（或相反）——**不推荐**：同一程序内 `&local` 的 handle 语义不一致、`__chkstk`/TEB 语义分叉；如选会导致 03/05 双路径；只有在 W 证明“主线程切换不可行但新线程可行”时才考虑，且要登记。
- **影响/判据**：以 W1–W12 为准；本模块不自行选 fallback；floor 是“普通局部取址在 arena/可见语义一致”。主方案不可行时先局部限制（子集）而不是全量物化。

#### U3 — Stage 0 的线程状态做到哪一层

- **选项 A（主方案，推荐）**：Stage 0 就做**完整每线程核心状态**：TEB/TLS/FLS 值/索引/回调、PTD 归属（PTD 由 guest CRT 产生）、LastError、线程表/句柄/退出清理、DSound/WinMM 栈切换；per-thread translator/异常状态槽位留空。**影响**：成本较高但避免旧 AOT 的 TLS 共享/PTD 丢失/FLS 不回调；后续完整集不重构 ctx；DSound 正常路径安全；Stage 0 仍不含 EH/fault 语义，throw/fault terminate。
- **选项 B（最小）**：Stage 0 只做主线程 + DSound 真线程 + WinMM 回调栈；TLS/FLS/PTD/FLS 回调延后（或只做 TLS 值，不做 FLS 回调）。**影响**：与旧 AOT 类似，可能 PTD 不释放/TLS 共享；正常 DSound 线程若调用 CRT 懒分配 PTD 会暴露；Stage 0 的可信度下降；后续需要改线程/PTD 路径并重测。不推荐。
- **选项 C（折中）**：Stage 0 做 TEB/TLS/FLS 值与线程生命周期，但 FLS 回调/PTD 清理留到完整集；**影响**：raw 线程 PTD 泄漏/PTD 每线程不全；只能用于“不退出/不调 CRT”的早期探针；与目标 Windows FLS 行为偏差必须显式登记；不推荐作为验收路径。
- **判据**：Stage 0 是否需要跑带退出/存档的已知路径、DSound 线程是否触发 CRT 懒分配（[待核]）；完整集是否会在 Stage 0 之后立刻接上。本文件主方案 A；选定 B/C 需要在下游 06/11 的排期与偏差登记里体现。

#### U4 — FLS 导出/profile（A10 已定默认）与 TLS 真值/镜像

- **FLS 导出（A10 已裁决）**：默认 `GuestEnvProfile` 导出并**真实实现** 4 个 `Fls*`（匹配目标 Windows：`__mtinit` 走 FLS，`_freefls` 是回调）；01 启动答案确定、10 catalog 导出、11 使用、12 pin。**若保留 XP/缺 FLS 的显式 profile 变体**：单列为偏差——`__mtinit` 走 TLS fallback、`_freefls` 不执行、PTD 释放差异（11 登记）、验证矩阵（12）；10 不得把“必须导出”和“XP absent”当同一默认；05 的 TLS 值仍可用、FLS 服务无消费者。**不再把“不导出 FLS”作为默认选项**。
- **TLS 真值/镜像**：主方案：ctx 持有真值，TEB+0x2C 指向 arena 镜像（目标不直接访问）；选项：arena 数组为真值（更“规范”，但每次 Tls 访问走 guest 内存；当前无直接访问需求）；选项：不分配 TEB 镜像（仅 ctx，TEB+0x2C=0）——会破坏 TEB 规范/将来 API，需要 10 保证没人读；**不推荐**。影响：性能/实现复杂度/与未来 guest 直接读 TEB 的兼容性。

#### U5 — WinMM 回调线程的身份/持久性

- **主方案**：一个稳定的 WinMM `GuestThreadCtx`（每个 timer 服务线程一份；回调共享 TLS/FLS/PTD）；服务停止/进程退出时销毁。**影响**：跨回调的 TLS/PTD 保留；符合“同一 timer 线程”的近似；若目标/宿主 Windows 的 timer 回调线程每次不同（线程池/动态线程），TLS/PTD 语义会有差异；目标回调闭包不依赖该身份（静态下界）[待核]。
- **选项 B**：每回调一个新 ctx（新 tid/TLS/PTD）——更接近“每次是独立 OS 线程”的可能性，但每次分配栈/TEB/TLS、PTD 懒分配后需 FLS 回调；开销/时序；若回调短且频繁，成本高。
- **选项 C**：绑定到 10 的 timer 服务线程池（若 10 将来用多线程服务），每服务线程一个 ctx；影响锁/生命周期。本文件取 A；需 10 的 timer 服务线程模型确认。

#### U6 — 栈大小/guard/host 余量/可调参数

- **选项**：`kHostFrameSlack` 0 / 256 KiB / 更大；`guard_bytes` 1 OS 页 / 64 KiB / 更多；`kMinStackBytes`（1 MiB 或更小）；是否 cap 请求大小；`DynamicStack` 容量（每个 guest 线程预提交多少；动态 alloca 业务集中在 Ogg/Vorbis 13 函数，最坏用量 [待核]）。**影响**：内存/提交量（每线程预提交 + DynamicStack）；溢出阈值偏差（错误路径）；host 大帧/递归场景是否先炸；W3/W8/W9 决定。主方案：guard 64 KiB、slack 256 KiB、min 按 PE/1 MiB；`DynamicStack` 容量按 04 可用量与 Ogg/Vorbis 实测（先按 1 MiB/线程量级预留、可调）；可调。

#### U7 — `ExitThread` 是否实现（及 guest/host 清理语义）

- **选项 A**：现在只做“不支持/Stage 0 响亮失败”，完整集需要时再实现；**影响**：目标正常路径无（DirectSound 返回），MF 不支持；但 `_endthreadex`/CRT 线程若将来支持则必须。
- **选项 B**：按 §3.7.3 的 host 内部终止协议实现（运行 host RAII/hook，不运行 guest 析构；FLS 先跑）；**影响**：需要 06 提供不可被 guest catch 的终止标记、10 的 shim 不返回、线程 ctx 清理；更接近完整线程语义。本文件设计 §3.7.3，Stage 0 可先不做。

#### U8 — `SetThreadPriority`/调度

- **选项**：只记录（主方案，无 guest 可见依赖）vs 映射 host 优先级（win `SetThreadPriority`/mac `pthread_setschedparam`）；**影响**：时序/性能可能变化、两端差异、权限/失败处理；不改变 guest 语义。主方案只记录，登记。

#### U9 — MF/ConcRT/DShow 门控位置（跨模块）

- **选项**：01/10 在**文件名/组件入口**拒绝 WMV/MP4/MF（推荐；在 MFSession ctor 前）；或在 `CreateThread` 按 start EA 拒绝 ConcRT/CRT（不推荐：EA 特判、且通用 `CreateThread` 语义被破坏）；或允许它们运行但由各自 shim 失败（风险：ConcRT 线程可能在 MF 失败前已启动，`threads.md` §5.1）。**影响**：不支持路径的可预测性；本模块提供通用线程，不替该决定。

#### U10 — 嵌套/跨线程 guest 回调

- **选项**：不支持“从 guest 线程 A 的 arena 栈直接切到 B 的 arena 栈”（主方案；要求投递到 B 线程/绑定线程）；或实现嵌套切栈（异常边界更复杂，仍不能跨切换）。**影响**：未来 host 服务线程回调任意 guest 线程时需排队/专用线程；当前 WinMM/DSound 不需要；05 建议保持单向。

#### U11 — 正常退出（`Command_Exit_Exception`）与线程收尾

- **归属 06**；本模块的选项：若 06 在 Stage 0 不特判 ⇒ 正常退出 terminate（进程结束，host 线程随进程终止）；若 06 处理正常退出 ⇒ 主线程继续到 cleanup/ExitProcess，本模块进程退出不跑其它线程的 guest FLS/不等待。**影响**：验收路径是否含退出（`cost-eh.md` §9.2/§9.7）；本模块不裁定。

#### U12 — `FramePlan`/动态 alloca 的 helper 实现（03 约束 vs 报告建议）

- **事实**：03 的生成约束写“禁止 host `alloca`/VLA … 作为 guest 值来源”，并把动态栈交给 05 的 `frame_alloca`/`frame_restore`；`special-stack-forms.md` §1.7.1 的选项 1 则建议“alloca 站点用 host `alloca`/_alloca”（因为 host 栈已在 arena）。两者在**由谁分配**上不一致。
- **选项 A（本文件主方案）**：05 提供每线程 `DynamicStack` bump 区，03 发 `frame_alloca`/`frame_restore`；不引入 host alloca 到生成代码；符合 03 的 helper 分工，但多一块每线程 arena 区（不是普通帧的平行 ESP）。
- **选项 B**：03 在生成函数内使用宿主 `alloca` intrinsic（host 栈在 arena，函数返回自动恢复；`frame_restore` 退化为无操作）；无需 `DynamicStack`；但需改 03 的“禁止 host alloca/VLA”约束，且必须保证在生成函数本体（不是辅助函数）分配、循环累积、16 字节对齐；`frame_base` 仍稳定。
- **选项 C**：对 13 个业务动态 alloca 函数（Ogg/Vorbis）替换/不翻译；成本高（重写解码器）且旧 native override 已删除，不推荐。
- **影响**：选项决定 03 的生成形态、05 是否要分配/保护/清理 `DynamicStack`、栈用量与溢出路径；需 03/12 明确。本文件默认 A，但设计上的接口 `frame_alloca`/`frame_restore` 两种都兼容（B 时 helper 可为 inline/无状态）。

#### U13 — M2 的 `FpEnvState` 槽（L1）

- **M1（09 默认）**：05 的 `GuestThreadCtx.fp_env` 为空，不分配/不初始化 x87 CW/MXCSR；线程初始化/退出不调用 FP env helper。
- **M2（用户显式选择保留 guest FP 数学代码时）**：09 定义 `FpEnvState` 的 init/reset/线程退出语义；05 提供每线程 `fp_env` 槽与生命周期 hook（`init` 时由 09 初始化默认；`exit` 时由 09 清理/归还），并在 `ThreadWait`/线程退出路径中按 09 的接口调用；05 不实现 FP 数学。
- **影响**：仅 M2 构建多一块每线程状态/初始化；M1 无成本。需 09 给出 `FpEnvState` 接口（`09` §3.10/§4.3）与 12 的 M1/M2 构建 flag；05 只改 `fp_env` 槽/hook 接线。

### 8.2 风险表

| 风险 | 影响 | 缓解/待验证 |
|---|---|---|
| win64 W1–W12 未测；TEB 栈界/`DeallocationStack`/异常 dispatch 检查 | 主方案在 win64 可能需局部限制/字段 gate | 先在 win64 跑 W2/W3/W4/W5/W7/W8/W9/W10/W11/W12；按 §8.1 U1 映射；不预设全量 fallback |
| host 库/宿主 C++ RT 在 arena 栈上的假设（`GetCurrentThreadStackLimits`、backtrace、TLS、stack protector） | 宿主库行为不对/崩溃 | W12 记录；必要时隔离或调整；**内部不调用**这些 host API 做判断 |
| DSound 线程现在执行完整 `0x4B5AA0`（61 events）而不是旧只跑 `sub_4B6C30` | 若 10 的 DSound 事件不真实投递，feeder 等待/关机挂住或行为错 | 10/audio 实现真正事件/等待；被 W16/存档路径验证；旧 AOT 的合成/特例不继承 |
| FLS 回调/PTD 生命周期旧 AOT 从未执行 | `_freefls` 与 guest 堆/CRT 交互的首次运行风险；异常/释放顺序 | W13/W14/W17；11 的 CRT 保留/替换决定；FLS 回调在退出边界 terminate 规则 |
| WinMM 服务线程切栈/异常边界/回调身份/时间源 | 回调挂住、异常串线、时序错 | 05 timer runner + 10 服务锁纪律；W15；时间源由 10 定义；回调内重入/kill 同步测试；每回调前 prepare 的竞态处理 |
| 线程表/TLS/FLS 索引/清零的并发与锁序 | 新线程漏清零/漏回调/竞态；创建/退出与 TlsAlloc 并发 | 明确锁序（ThreadTable ↔ Tls/FlsService）；W14；不持锁调 guest；创建时零初始化 |
| 栈溢出/host 帧大小与 target 不同 | 溢出错误路径偏差；可能 host 先溢出 | 增加 host 余量、W3/W8；登记为偏差；不承诺恢复 |
| host 栈在 arena 的 4G 基址选择/低 32 位 handle | 基址不可用/低 32 位不等于 handle | 01/04 提供 4G 对齐基址（mac 无 0x100000000）；05 不硬编码 |
| `FramePlan`/动态 alloca 的归属（03 禁止 host alloca vs 报告建议） | 两模块各指一边：要么 03 生成不出动态栈，要么 05 多一块 `DynamicStack` 未实现 | §8 U12 先定；05 的 `frame_alloca`/`frame_restore` 接口两种实现都兼容；W3/W8 验证 |
| 不支持的 MF/ConcRT 线程被通用 `CreateThread` 真跑 | 进入未实现路径/失败不可预测 | 01/10 在 MFSession ctor 前门控（§8.1 U9）；`CreateTimerQueue*`/UMS 不实现 |
| 主线程栈切换/宿主调试器/栈回溯 | 调试/观测变难；宿主库假设 | W12；允许调试口径差异（方案 §1.3 不要求栈回溯） |
| 未捕获异常/host 异常隔离 | host `catch(...)` 吞 guest 异常/guest catch 接 host 异常 | 06/10/07 契约；切换边界 catch/terminate；同栈 shim 帧可展开 |
| 旧假设混入（TLS 共享/FLS 丢弃/guest ESP/OS 栈/伪线程） | 重蹈旧缺陷 | §7.2 清单作为评审检查项 |
| macOS x64/Rosetta 未测、macOS 页 16 KiB、SIGBUS | macOS 子集的边界 | W 矩阵与 mac 后续实验；页大小按 OS 页；不把 arm64 结果当 x64 |
| 栈/线程/PTD 与 11 的 CRT 替换决策耦合 | 若 11 替换 CRT，PTD/FLS 路径可能不存在/迁移 | 05 接口保持“FLS/TLS 服务 + 线程生命周期”；11 决定 PTD；hooks/接口不依赖 guest PTD |

### 8.3 工作量切片建议（[估]，单人，含实现+两端自测；不含 03/04/06/07/10/11 被调用部分）

| 切片 | 内容 | [估] 人日 |
|---|---|---:|
| S1 栈/切换/TEB 栈界 | `StackDesc`/04 `reserveStack`+`StackRegion`（A8）、arena 栈申请/预提交/guard、host 切换 stub（win/mac）、win64 host TEB 三字段保存/恢复、主线程/线程入口接线；W2/W3/W4/W5/W7/W8/W9/W10/W11 的接入 | 4–7 |
| S1b `FramePlan`/动态栈 helper | `FramePlan` 字段/extent/稳定 `fh`/`frame_base`/`frame_materialize_arg`、`DynamicStack`（或 U12 选项 B 的无状态 helper）；与 03 的联调 | 2–4（若 04 的块区另算则 1–3） |
| S2 线程模型/生命周期 | `GuestThreadCtx`/`ThreadControl`/`ThreadTable`；`CreateThread`/`ResumeThread`/句柄等待/退出/资源释放；DSound 线程路径；`ExitThread` 支持（可选） | 4–7 |
| S3 TLS/FLS/PTD 生命周期 | 进程级索引/回调表；每线程值/镜像；新索引清零；FLS 回调/线程退出；PTD 由 11 归属的接口；W13/W14 | 3–5 |
| S4 WinMM 回调栈服务 | WinMM ctx prepare/销毁；5 参 host ABI 回调；切栈/异常边界；与 10 timer 服务的接线；W15 | 3–5 |
| S5 异常/translator 接口（不实现语义） | per-thread hooks/slots；06/07/11 接口；Stage 0/完整集切换点；`Command_Exit_Exception` 接口；W17 | 1–2 |
| S6 两端验证/文档/探针 | W harness 两端、负面对照、诊断读数、偏差登记；macOS 补充（alloca/深递归/异步回调） | 3–6 |
| **合计** |  | **20–36**（低–中置信度；W1–W12 实验本身另计 3–6 人日的平台工作，按分摊） |

- Stage 0 子集：S1/S1b–S4 + S6 的 Stage 0 部分（不含完整 06/07 语义）[估] 约 14–24 人日；若选 U3 的 B/C 可更低但偏差/后续成本见 §8.1。
- 依赖：03/04/06/07/10/11 的接口先定（尤其 04 的栈/`DynamicStack` 分配、03 的 `FramePlan`/动态栈归属、02 的 thread/TimeProc 类型、10 的 shim/同步）；W 实验最好先行（`stack-arena.md` §1.4），否则 S1 可能返工。
- 建议顺序：W/P0 → S1/S1b/S2（能让 DSound 线程跑）→ S3（FLS/PTD）→ S4（WinMM 回调）→ S5 接口/完整集 hook → S6 验证。每步用合成/夹具验证，不以“全量测试绿”替代目标路径。

---

## 附：本文件引用的关键事实/锚点（便于横向复核）

- 线程站点/可达性：`threads.md` §1.1.2/§1.2/§5.1/§5.4：DirectSound `0x4B5FE4`/0x4B5AA0；WinMM `0x4CFB61`/0x4D5E40（`0x4D5EAB` 门控）；DShow `0x40261A`/0x402380；MF `0x47B407`→0x4EA437；ConcRT 0x4EC7C8；计时器队列 0x4EF4D7/0x4EF9ED；UMS 0x50D63E；`SetTimer` 0x4B9BBB/0x4BB50B。
- TLS/FLS/PTD：`tls-lifecycle.md` §1.1–§1.3：`__mtinit` 0x4F0CE5；Fls* GetProcAddress 0x4F0D09..0x4F0D2B；`0x55A230`/`0x55A234`；FLS callback `_freefls` 0x4F0B48；PTD 0x214；`__getptd_noexit` 0x4F0AB5；`_threadstartex` 0x4EA35D；`_set_se_translator` 0x4E8C80（0x4122CE/0x41389C）；PTD `+0x80/0x88/0x8c/0x90/0x94/0x98/0x20c`。
- 栈形态：`special-stack-forms.md` §1.1：`__alloca_probe` 0x4E7480 / `_16` 0x4EEB20；49 点/31 函数；`fuzzy-sp` `sub_479A80`/`sub_4B0360`（+ `__except1`/`__except2`/`__87except`）；`and esp` 14、`mov esp,[mem]` 16；`__chkstk` 0。
- 栈机制/平台：`stack-arena.md` §1.2/§1.3/§1.4：macOS 30 checks/0 failures；跨切换 exit 134；guard SIGBUS；win64 TEB `+0x08/+0x10/+0x1478`；W1–W12 协议。
- 正常退出/Stage 0：`cost-eh.md` §9.2：`0x4123C4` throw `Command_Exit_Exception`、`0x413551` catch；Stage 0 16–30 人日、正常退出需 06 决定。
- 旧 AOT：`threads.md` §1.4（伪线程、音频 feeder、Winmm 第二上下文）；`tls-lifecycle.md` §1.5（TLS 共享、FLS 回调丢弃）；`stack-arena.md` §1.1（旧 guest 栈/OS 栈）。
- 与相邻模块草案的对齐（复核修订后）：04 的 `StackRegion`/`reserveStack`（A8/P4；04 的 `reserveRegion`/`commit`/`protect` 为底层）；03 的 `FramePlan`/`frame_base`/`frame_alloca`/`frame_restore`/`frame_materialize_arg`（03 §3.9/§4.2，动态 alloca 归属按本文件 §8 U12）；06 的 `EhThreadState` 放 `GuestThreadCtx::eh_state`、07 的 `ThreadExceptionState` 放 `fault_state`（A9；**两个独立对象**，review-b-post 冻结；06 §4.4、07 §3.7/§4.1）；11 的 PTD owner/accessor；01 的 PEB/段选择子/FLS profile/CreateThread 句柄（A3/A10/A16）；07 期望的“不跨切换/线程入口/回调边界”与本文件一致。
