# 2026-12-17 lift redesign — 模块技术方案（设计文档）

> **性质**：设计文档，不是实现；每份文档写一个模块的**识别策略 / 生成策略 / 数据模型 / 接口 / 诊断边界 / 验证方式**。
> **前提**：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（方案）+
> `docs/05-redesign/2026-12-17-lift-verification/`（核实、成本、澄清、决策，先读 `decisions.md` 与 `summary.md`）。
> **日期**：2026-12-17。**实现落点**：后续预计在 `apps/` 下的**新目录**（名称未定），本目录只写设计。
>
> **2026-12-21 三审修订**：当前目标是真 C++ 语义输出、双架构（win x64 + macOS arm64）；方向为大规模自动翻译 + 少量局部手动，识别而非模拟，C++ 无法直接表达的语义用编译器 intrinsic/项目 soft；无 guest 寄存器/EFLAGS/FENV，调用是 typed C++，vtable/函数指针走动态 typed 分派；ABI 探测、C++ 不可直接表达语义的识别、host stack in arena/LEA 为额外分析；不追求通用反汇编器，不设 90/95 固定门槛；不再以 `emulator-lift` 的 x86 AOT 为 codegen 基线。现行范围见 [2026-12-21-lift-technical-plan-revision.md](../2026-12-21-lift-technical-plan-revision.md) 与 [2026-12-21-lift-plan-audit.md](../2026-12-21-lift-plan-audit.md)。本目录中与“完整 C++ 语义编译器/01–12 独立引擎/guest 寄存器-flags 输出”相关的细则与修订冲突处，不属当前最小目标，实施前须按修订重审。

## 1. 固定口径（来自 `decisions.md`，设计必须遵守）

- **平台**：win x64 与 macOS arm64 **同等重要**；两端都要写清差异/实现路径。
- **shim**：所有 guest 可见的 Win32 接口都由 shim 实现，**不透传宿主系统**；平台差异只在 shim 内部。
- **路线**：guest x86-32 按 C++ 可见语义翻译成**低层 C++**，由宿主 C++ 编译器编译；guest 函数是 host ABI 函数；
  4G arena + 32 位 handle；host C++ EH/unwinder；shim 是真正的 host call。
- **RTTI**：直接支持（Live2D 正常路径需要）。
- **线程**：当前只考虑支持 **DirectSound + WinMM**（WinMM 的 shim 要解决回调堆栈）；MF/ConcRT/计时器队列/UMS 及 WMV/MP4 路径先不支持。真线程。
- **签名**：以标准 x86 ABI 为准设计分类判定；`.c`/`.lst` 只是线索，语料不一致再特判。
- **验收**：不设独立 oracle；用**存档跑已知测试路径**；不做完全一致的状态比较。
- **IAT**：静态导入编译期已知，可在构建期绑定；运行时注册只给 `LoadLibrary`/`GetProcAddress`/COM 等动态目标。
- **EFLAGS 跨函数**：CRT/标准库 helper 内部约定，可手动标识，不影响业务代码生成。
- **FP**：x87→double；47 个 `fldcw`/`fistp` 是标准 C++ 强制转换的编译器样板（不是持久 fenv）；UB 转换可自行选择或 crash；
  标准/文档接口可逐个按情况实现/转发 host helper；PC=53 是 binary64 精度、PC=64 是 x87 扩展；`IsProcessorFeaturePresent` 两端取同一值（实现细节）。
- **异常**：完整集与 **Stage 0**（识别/保留正常帧、正常清理、启动对象模型，其余异常语义 terminate；正常退出 `Command_Exit_Exception` 的处理需明确）分开设计；不得把 Stage 0 当作完整集。
- **旧代码复用**：可参考/复用/复制 `apps/emulator-lift` 的 shim 等实现，但 ⛔ 不能因为“旧实现如此/依赖了某物”就把它当成新方案前提；每条复用要按新方案重新论证。

**待决项**（`decisions.md` §D）不要在设计里静默裁决：FP 模型 M1 vs 保留 guest x87/SSE 数学代码；Stage 0 是否首阶段/正常退出处理；SEH4/异常完整范围；完整预算与排期；win64 arena 栈实验；实现目录名；动态目标的运行时注册范围。设计里应采用「主方案 + 选项/影响」并标出。

## 2. 模块切分

| 文档 | 模块 | 主责 | 主要接口 |
|---|---|---|---|
| `01-loader-modules-startup.md` | 装载 / 模块 / 启动 | PE 映射/基址、导入导出、IAT 编译期绑定、静态初始化/atexit、CRT 启动、`_WinMain`、AGERC/动态模块、模块句柄、CPU 特征、初始 TEB/TLS/FLS | 02 函数表、05 线程/TLS、10 shim 地址、11 CRT |
| `02-function-abi.md` | 函数发现 / ABI 签名 / 函数表 | 函数入口集合（proc/collapsed/address-taken/EH chunk/非 proc）、标准 x86 ABI 签名分类与特判、调用点/liveness、间接目标（vtable/COM/回调/GetProcAddress/EncodePointer）、`guest_fn32`、ABI tag、运行时注册 | 01、03、07/08、10 |
| `03-instruction-codegen.md` | 指令解码 / IR / 低层 C++ 生成 | 解码、SSA/控制流/flags、访存 helper、指令簇与 helper 边界、函数 prologue/epilogue、生成形状/编译/诊断、Stage 0 结构 | 02、04、05、06、09、11、12 |
| `04-memory-arena.md` | 地址空间 / arena / 堆 / 句柄 | 4G base+handle、arena 分配/对齐、内存 helper 与 fault/UB 边界、guest 堆/allocator、handle table、COM/guest 对象、模块镜像地址 | 01、02、03、05、07、10、11 |
| `05-stack-threads-tls.md` | 栈 / 线程 / TLS / PTD | host 栈在 arena、SP/TEB/栈界/guard/`__chkstk`、host 回调、跨 switch 异常约束；DSound+WinMM 真线程、WinMM 回调栈；每线程 TEB/TLS/FLS/PTD/translator 状态 | 01、04、06、07、10、11 |
| `06-eh-seh.md` | C++ EH + SEH4 | Stage 0（识别/正常帧/正常清理/启动对象模型/terminate）；完整 EH 元数据→host try/catch/cleanup、状态范围、异常对象/类型匹配/copy/dtor/rethrow/嵌套/同帧、SEH4 scope/handler/filter、`exception_ptr` 启动对象模型 | 02、03、05、07、08、11 |
| `07-fault-bridge.md` | 硬件异常 / translator 桥 | win64 VEH/SEH 与 macOS Mach/signal、ER/CONTEXT/`SE_Exception`、per-thread translator、SEH4 filter 内层优先级、GS/FP/`RaiseException`、Stage 0 terminate | 05、06、08、11 |
| `08-rtti-exceptionptr.md` | RTTI / exception_ptr | Live2D 正常路径、`typeid`/`dynamic_cast`、TypeDescriptor/TypeInfo、异常类型匹配、`exception_ptr` 对象/启动/跨线程、`current_exception` 条件路径、host RTTI 隔离 | 06、07、11 |
| `09-fp.md` | FP / x87 / SSE / fenv | cast idiom 识别（47 对）、3 个 nearest `fistp`/`__ftol2`、标准数学/fenv 接口替换/转发、PC=53/64、MXCSR、`_control87`、`IsProcessorFeaturePresent`、UB 口径、两端 | 01、03、11 |
| `10-win32-shim.md` | Win32 shim 架构 | shim registry/ABI/参数读取/句柄/回调/重入/异常边界/线程安全/last error；导入/导出/动态加载；COM/vtable；平台实现；旧 shim 复用评估 | 01、02、04、05、07、11 |
| `11-crt-stl-runtime.md` | CRT/STL 运行时与 helper 替换 | 翻译 vs 替换 vs 转发 host；`__CxxThrowException`/`__CxxFrameHandler3`/`_EH4_*`/`__CI*`/`__ftol2*`/`__CIsqrt`/`wsprintfA`/`_sprintf_s`/malloc/new/PTD/TLS/FLS/exception 对象；标准/可观察行为；两端 | 01、03、06、07、08、09、10 |
| `12-build-validation.md` | 构建 / 生成管线与验证 | 分析→生成→宿主编译→运行；平台目标/编译参数；增量/分区/诊断；错误/abort；存档已知路径验证；Stage 0→完整；日志/实验 | 全部 |

## 2.1 复核与裁决记录（非模块文档）

| 文件 | 内容 |
|---|---|
| `RESOLUTIONS.md` | 父级冻结的跨模块裁决 A1–A32（各模块作者据此修订） |
| `review-a.md` / `review-b.md` | 初版独立复核（01–06 / 07–12）：H/M/L 项、stale refs、decisions 对齐 |
| `review-a-post.md` / `review-b-post.md` | 修订后的后复核：A1–A32 与 H/M 项 fixed/partial/open、剩余阻塞 B1–B4/P1–P6/R 项 |
| `final-check.md` | 最终一致性确认（B1–B4/P1–P6/A1/A6/A7/A18、旧名/残留、decisions、能否并行实现） |

这些是**复核记录**，不是第 13+/额外模块；模块接口以 01–12 与 `RESOLUTIONS.md` 为准。

## 3. 每个模块文档必须写清

1. **范围 / 非目标 / 前提**（引用归档报告或 EA；不重做核实）。
2. **识别策略**：输入数据（PE/.lst/.c 只作线索）、规则/算法、标准 x86 ABI 基线、语料不一致的特判、构建期 vs 运行期、误判/歧义/缺失时的处理、要求哪些元数据。
3. **生成 / 运行期设计**：低层 C++ 的生成形态、helper/内联/表/标签、ABI lowering、函数表、内存/句柄、线程/平台差异；给出具体数据结构和伪代码/表格。
4. **数据模型与跨模块接口**：入口点/函数表/ABI 描述、handle、per-thread ctx、异常/SEH 对象、shim 调用、helper 清单；标明由谁提供、谁消费。
5. **错误 / UB / abort / 分阶段**：哪些是生成期 abort、哪些运行期 trap、哪些按用户 UB 口径选择；哪些属于 Stage 0、哪些可延后到完整集。
6. **验证 / 观测**：如何用存档/已知测试路径验证（不设 oracle、不做完全一致比较）；单元/探针/诊断；两端如何验证；哪些需 win64/macOS 实验。
7. **复用评估**：`apps/emulator-lift`（及其他现有代码）里可复用/复制/必须重写的候选（文件/符号），改造点；**列出不继承的旧假设**（旧 AOT 的 `%st`/canonical、入口派发表、旧 `Conv` 三值、旧 TLS 共享、VEH 只诊断等）。
8. **风险 / 未决 / 实验 / 工作量切片**：依赖哪些未决项、需要什么实验、建议的实现顺序/切片（必要时给 `[估]` 人日）。

## 4. 约束

- 只写本目录下自己的模块文档；不改 `docs/05-redesign/2026-12-17-lift-verification/`、方案/审计、`apps/**`、`tools/**`、`corpus/**`、`data/**`。
- 不写实现代码、不构建、不跑全量测试、不 commit、不起子代理。
- 先读 `../2026-12-17-lift-verification/decisions.md` 与 `summary.md`，再读本模块相关核实报告（`../2026-12-17-lift-verification/*.md`）。
- 允许读 `apps/emulator-lift` 的源码作为复用素材；⛔ 不要把旧实现当需求来源。
- 每条结论尽量带 EA / 报告位置；设计里的推断与待核要标出。
- 同一模块内给出可执行的设计决策（生成期做什么/运行期做什么/失败怎么办）；跨模块未定的接口列成 `待其他模块确认` 清单，不擅自替别模块裁决。
