# 07 — 硬件异常 / translator 桥（fault-bridge）

> **性质**：模块设计文档（不是实现）。平台：win x64 与 macOS arm64 同等重要。
> **绑定**：`../2026-12-17-lift-technical-plan.md`、`../2026-12-17-lift-verification/{decisions,summary}.md`、核实报告 `seh-bridge.md`、`cost-fault-bridge.md`、`tls-lifecycle.md`、`stack-arena.md`、`eh-patterns.md`、`rtti-exception.md`、`fp-persistent.md`、`threads.md`、`abi-signature.md`、`cost-eh.md` §9。
> **锚点**：EA 均为核实报告里的锚；本文件不重做清点。标签沿用报告口径：`[已核]`（报告已核）、`[推断]`、`[待核]`、`[估]`。
> **只写设计**：不改归档/方案/代码；不构建、不跑测试、不 commit、不起子代理。

---

## 0. 速览（读 §1–§8 之前）

本模块回答三件事：**故障从哪来、变成什么 guest 对象、按什么顺序交给谁**。

- **Stage 0**：两端最小宿主 fault 捕获 → 固定日志 + 退出码 + 安全终止。不构造 guest `EXCEPTION_RECORD`/`CONTEXT`/`SE_Exception`，不维护 translator/PTD 异常字段，不做 SEH4 接缝。成本 **2–5 人日**（接受裸崩溃 0–2，`cost-fault-bridge.md` §4 / `cost-eh.md` §9.6）。
- **完整集**：硬件/OS SEH 异常 → guest x86 `EXCEPTION_RECORD`（0x50）+ `CONTEXT`（0x2CC）+ `_EXCEPTION_POINTERS` →（在正确的 frame/顺序上）SEH4 filter → C++ frame foreign 分支 → translator `sub_4539B0` → guest 构造 `SE_Exception`（828 B）→ 06 的 host 异常/unwinder → 译后的 `catch(SE_Exception)`。成本 **40–71 人日**（最小 M 11–19，M+ 24–40；`cost-fault-bridge.md` §0/§3），与 06 有 **10–18 人日**重叠。
- **最关键的设计点**：**不能**在故障点「有 translator 就调译者」。目标是在 `fs:[0]` 链上**搜索阶段**先让内层 SEH4 filter 看到异常、再在 C++ frame handler 的 foreign 分支调 translator；新模型没有 guest 链，所以在 **host 展开之前**必须有一个由 06 生成、07 驱动的 **frame 描述符搜索阶段**（§3.5）。若不做搜索阶段而直接把异常当 host 异常抛、靠 landing pad/catch 处理，内层 filter 的副作用、filter 返回 `-1`（继续执行）、以及「内层清理先看到哪个异常码」都会与目标不同（§5.2 / §8.1）。
- **故障来源双轨**：**显式检查为主**（03/04 生成的访存 helper + 非访存 trap 的显式 lowering；两端同构），**宿主 trap 为兜底**（win64 VEH；macOS signal/ucontext；两端 handler 内都不 throw，只记录 POD + 安全转移，§3.3）。
- **异常对象构造归属**：ER/CONTEXT/`_EXCEPTION_POINTERS` 由 07 放进 guest arena；**`SE_Exception` 由被翻译的 guest translator 自己构造**（复制 0x50+0x2CC，再 `__CxxThrowException`）。只有 11 替换了 translator/CRT 时，才由 11/07 的等价 helper 构造同样 0x33C 布局。

---

## 1. 范围 / 非目标 / 前提

### 1.1 范围

**本文档负责**：

1. 宿主硬件 fault/OS 异常（AV、非法指令、除法、FP 码、断点、栈溢出、GS/`__call_reportfault`/UEF 等终止路径）到 **guest 可见异常语义** 的桥：
   - 发现/捕获（显式 helper 失败 + 宿主 trap）；
   - guest x86 `EXCEPTION_RECORD` 0x50、`CONTEXT` 0x2CC、`_EXCEPTION_POINTERS` 的合成与字段来源；
   - `SE_Exception` 828 B 的使能（由 translator 构造；或替换路径提供 helper）。
2. **SEH filter / translator 的分派顺序**（内层先看到 fault；SEH4 filter 先于/按内层顺序与 C++ foreign 分支交错；translator 只在目标会调它的地方调）。
3. **显式 `RaiseException`**（4 个 IAT 调用点，`seh-bridge.md` §1.4.1）的 shim 语义、**FP 源**（`__raise_exc_ex`/`__except1/2`/`__XcptFilter`）、**GS/UEF/终止**、**`int 3`**、**`RtlUnwind` 的边界**（不作为异常源，见 §3.6）。
4. **per-thread translator/异常状态**：guest PTD `+0x80`、主循环安装/复位（`0x4122CE`/`0x41389C`）、worker 不安装（`_threadstartex` 不复制 `+0x80`）、线程入口/退出、raw 线程、WinMM 回调、`std::current_exception`/`exception_ptr` 所需的线程状态接口。
5. **SEH4 filter 接缝**：把硬件异常视图暴露给 06 翻译的 SEH4 filter；`0x4F1290` 的 `0xE06D7363` 清理接缝的接口。
6. **Stage 0 模式**：宿主 fault → 安全 terminate/诊断；与完整集的显式切换。
7. 复用评估、验证/探针、成本与实验切片。

**Stages**：

| | Stage 0 | 完整集 |
|---|---|---|
| 宿主 fault 捕获 | 必须（两端；安全 terminate + 诊断） | 必须（显式检查 + trap 兜底 + 安全转移） |
| 宿主 handler → guest 语义 | 否 | 是 |
| guest ER/CONTEXT/EP | **否** | 是（近似或精确；见 §3.4） |
| `SE_Exception`/translator | **否**（`_set_se_translator` 的安装可作为普通 guest 代码保留/无操作） | 是 |
| SEH4 filter/translator 顺序 | **否** | 是（§3.5） |
| per-thread translator/PTD 异常字段 | **否** | 是 |
| 显式 `RaiseException`/FP/GS/UEF | 终止桩 + 日志 | 按 §3.6 分源处理 |
| 与 06 的接口 | 只共享 `GuestThrow` 桩的终止策略（`cost-eh.md` §9.3 的 S0-3；06 §3.1.2/§5.2） | 完整接口（§4） |

### 1.2 非目标（由别的模块负责，本文只写接口）

- **C++ EH/SEH4 翻译**：`FuncInfo`/`TryBlockMap`/`HandlerType`→host try/catch/cleanup/landing pad、SEH4 scope table/filter/handler 的翻译或 CRT 替换、`__SEH_prolog4`/`__SEH_epilog4`、`__CxxThrowException` 的替换、catch 对象 copy/dtor、rethrow/嵌套/同帧、`exception_ptr` 对象模型 → **06 / 08 / 11**。
- **RTTI 实现**（`___RTtypeid`/`___RTDynamicCast`、TypeDescriptor/TypeInfo、catch 类型匹配）→ **08**。
- **指令生成/SSA/故障点元数据的具体生成** → **03**；**ABI 签名/函数表/ translator 的 host 调用 lowering** → **02**。
- **栈机制**（host 栈在 4G arena、SP/TEB/stack limit、`__chkstk`、回调栈、跨 switch 约束的具体实现）→ **05**。
- **FP 语义/fenv/x87→double/数学 helper** → **09**；**CRT 翻译 vs 替换清单** → **11**；**shim 本体**（`RaiseException` 等 API 的参数/返回/last-error）→ **10**。
- **AGERC/跨模块**：延后。

### 1.3 已核前提（证据在核实报告，本文不重做）

1. **translator/安装**：`_set_se_translator` 实现 `0x4E8C80` 读/写 `__getptd()` 的 `+0x80`；全镜像只有 2 个调用点：`0x4122CE`（主循环 `sub_412290` 入口，装 `sub_4539B0`）与 `0x41389C`（退出复位 0）。`_threadstartex` 只复制 `+0x54/+0x58/+0x4`，不复制 `+0x80`。translator `sub_4539B0` 忽略 code 参数，取 `_EXCEPTION_POINTERS*` 的第 2 参数，把 ER 0x50 + CONTEXT 0x2CC 整块复制到 0x33C 对象，以 `__TI1?AVSE_Exception@@` 调 `__CxxThrowException`。（`seh-bridge.md` §1.1/§1.3；`tls-lifecycle.md` §1.4）
2. **`SE_Exception` 布局**：`+0x00` ER 0x50、`+0x50` CONTEXT 0x2CC、`+0x31C` `char desc[0x20]`，总长 0x33C（828）。`desc` 不在 translator 里填；catch handler 路径才调 `sub_4538B0` 写异常码名。（§1.1.3）
3. **14 个 `catch(SE_Exception)` handler / 20 条 catch 子句** 读同一组 **15 个** CONTEXT 偏移：`0x8C/0x90/0x94/0x98/0x9C/0xA0/0xA4/0xA8/0xAC/0xB0/0xB4/0xBC/0xC0/0xC4/0xC8`（GS/FS/ES/DS/EDI/ESI/EBX/EDX/ECX/EAX/EBP/CS/EFLAGS/ESP/SS）；**不读 EIP（0xB8）与 ContextFlags（0x00）**。`EXEC_ADDRESS` 来自 ER `+0x0C`；AV 方向/地址来自 ER `+0x14/+0x18`。（§1.1.4/§1.2）
4. **translator 的调用条件**：不是 `RaiseException` 直接调；是 `__CxxFrameHandler3`/`__InternalCxxFrameHandler`（`0x4F085B`）→ `FindHandler` → `FindHandlerForForeignException`（`0x4F03C2`）；translator 非空才走 `_CallSETranslator`（`0x4E70FD`）。排除 C++ 码 `0xE06D7363`/`0x80000026`；排除 CLR 码 `0xE0434F4D`/`0xE0434352`；`EHFlags & 1` 的帧在 `0x4F089C` 跳过 foreign 路径；`__InternalCxxFrameHandler` 还读 PTD `+0x20C`（含义未定，`[待核]`）。（§1.3.1/§1.3.2）
5. **异常源清点**：`RaiseException` IAT `0x51D1DC` 的 4 个 `FF 15` 调用点：`0x47F8A5`（AV，静态死分支）、`0x4E8AB0`（`_CxxThrowException`，`0xE06D7363`）、`0x50567A`（`__raise_exc_ex`，FP 码）、`0x50C5A9`（`__ExceptionPtr::_RethrowException`）；GS 失败 `0x4F0F4F`（`0xC0000409`，走 UEF，不是 RaiseException）；`__call_reportfault` `0x4F142E`；`int 3` `0x4EF312`（唯一）；`RtlUnwind` 3 处（`0x4E7066`/`0x506071`/`0x5068E3`）；`__alloca_probe*` 39 处；`SetUnhandledExceptionFilter` 3 个、`UnhandledExceptionFilter` 2 个。（§1.4）
6. **SEH4**：39 个帧 = 38 个 `__SEH_prolog4` + 1 个 inline `0x505240`；39 scope table、47 record（**14 filtered + 33 filter=0**）；全部 CRT/STL/ConcRT，无业务 `sub_*`；共享 handler `0x4F1290`，除 `0xE06D7363` 特判（`__IsNonwritableInCurrentImage` + `___DestructExceptionObject`）外按 filter 处理，**不调 translator**。直接检查码的 filter：`___RTtypeid`（`0x4EE4EF`，AV）、`___RTDynamicCast`（`0x4EE8B6`，AV）、`___set_fpsr_sse2`（`0x505D65`，AV 或 `0xC000001D`）、`__IsNonwritableInCurrentImage`（`0x5052CB`，AV）；调 `__XcptFilter`（`0x4FA18A`）捕 FP/signal 的 filter：`__callthreadstartex`（`0x4EA33D`）、`___tmainCRTStartup`（`0x4EDBA0`）。**`__except1`/`__except2` 是 FP 数学 helper，不是 SEH4 filter**（调用点 `_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`；`__raise_exc_ex` 的 FP 码出口）。（§1.9）
7. **线程/TLS/PTD**：PTD 0x214，guest `__calloc_crt` 分配；异常相关字段 `+0x80` translator、`+0x88` 当前异常记录、`+0x8c` 当前 context、`+0x90` uncaught/nesting、`+0x94` 异常规格、`+0x98` 待析构异常对象链、`+0x20c` rethrow/catch 标志。raw `CreateThread` 线程（DirectSound `0x4B5FE4`、WinMM fptc `0x4D5E40`；**DShow `0x40261A` 仅在 10 的 DShow shim 调 `IAsyncReader::Request` 时存在，当前不支持、不在验收范围**，review-a L3）创建时无 PTD、translator 初值 NULL；CRT `__beginthreadex` 线程（仅 MF/WMV/MP4）走 `_threadstartex`，仍不复制 `+0x80`。（`tls-lifecycle.md` §1.2–§1.4）
8. **宿主栈/异常**：macOS arm64 实测：同 arena 栈内 C++ throw/catch、17 层、host shim 回调、4 pthread 可工作；**异常不能跨手动栈切换**（exit 134）；arena guard/未提交页是 **SIGBUS**；自定义栈不自动增长。win64 未测（`stack-arena.md` §0/§1.3）。**`__CxxThrowException` 在目标里走 `RaiseException(0xE06D7363)`**，新方案由 06 改为 host throw（计划 §1.6）。
9. **正常启动无条件**：`_InitBadAllocException`（XCU `0x51D560` → `0x51C2A9`）每次启动执行，不读 PTD `+0x88/+0x90`，使用 guest `ThrowInfo`/CTA/`_CallCopyCtor`/`__ExceptionPtr`，退出 atexit `0x51C423`；Stage 0 仍需保留或 stub（`cost-eh.md` §9.2；`rtti-exception.md` §1.4）。**正常退出是 C++ 异常**：`sub_412290` 的 `GetMessageA==0` → `0x4123C4` 抛 `Command_Exit_Exception`，同函数 catch `0x413551`（`cost-eh.md` §9.2）——是否特判由 06/用户裁决，本文不处理。

### 1.4 本文自行确定的设计裁决（跨模块部分标「待确认」）

| # | 裁决 | 理由 / 影响 |
|---|---|---|
| FB-D1 | **完整集默认启用显式 fault 检查、宿主 trap 为兜底**（A19）：03/04 的 helper 产生精确 `FaultRecord`（guest EA/方向/大小/站点），宿主 trap 只覆盖未过 helper 的意外 trap；Stage 0 默认可用 trap/terminate（检查可关）。`MemCheck`/`checks` 是 **Mode 驱动的实现策略**，不是只用于验证的开关；04/12 的 Mode 开关与 07 的 `FaultPolicy` 同投影。 | 显式检查在正常 C++ 调用上下文构造 guest 异常，故障点/方向/guest 指令 EA 精确；不依赖信号/VEH 安全转移的可证明性；覆盖目标可达源的清单在 03 的 lowering 里可穷举。Full 默认关闭检查会与语义前提冲突（A19）；trap 兜底只负责「未经过 helper 的意外 trap」与诊断（不可恢复时 terminate）。 |
| FB-D2 | **A1：搜索先于展开是唯一模型**。07 在故障点按 06 生成/登记的 `GuestFrameDesc`/`GuestFrameNode` 链（内→外）驱动 **`guest_dispatch_search(view)`**（canonical；内部别名 `search`），评估 SEH4 filter / C++ frame foreign translator / `/EHa` catch-all；选中 handler 后由 06 的 `throw_selected(handler_id, view)` 进入 host 展开。07 只引用/别名 06 的描述符类型（不重复定义）；`call_filter` 为 4 参 canonical（`rec` 是 `GuestScopeDesc` 索引）。06 的 `raise_foreign` 不再作为替代入口。 | 目标 SEH 是**搜索先于展开**；否则内层 filter 副作用、`__finally` 看到的异常码、`CONTINUE_EXECUTION` 都与目标不同。描述符链是**宿主侧**（不写 guest `fs:[0]`、不写 guest 内存），不恢复 guest SEH 链；C++ 异常传播仍全部由 host unwinder 负责。A1 已冻结 06/07 分工与类型（§4）。 |
| FB-D3 | **ER/CONTEXT/`_EXCEPTION_POINTERS` 块放 guest arena**（32 位 handle），由 07 的 per-thread 异常块池提供；**`SE_Exception` 不由 07 常规构造**，由翻译后的 guest translator 构造（11 若替换 translator/CRT，则由等价 helper 构造同一布局）。 | 目标 translator 的指针参数是 guest `_EXCEPTION_POINTERS*`，`SE_Exception` 由 guest 代码 copy；不重造 guest 异常对象模型（06/08 所有）。块必须在 filter/translator 仍会读它时有效。 |
| FB-D4 | **translator 存储按 11 已选方案 A（11 C5/11-D3）**：`_set_se_translator` 为 T，规范位置是 guest PTD `+0x80`；对外只有 `get_translator/set_translator` 访问器，经 **11 的 PTD accessor** 读/写。仅当 11 改选 B 时，规范位置才是 `ThreadExceptionState.translator`（host 字段）。两种都必须「默认 NULL、每 guest 线程一份、不继承、返回旧值」。 | 目标语义是 per-thread；主循环安装/复位由 guest 代码/shim 驱动；07 不把 host TLS 或 PTD 写死进 guest 可见语义。PTD 是 guest 对象、归 11/guest CRT（A9）；07 不拥有 PTD。 |
| FB-D5 | **Stage 0 / 完整是 12 `Mode`（B3）的显式投影**：07 的 `FaultPolicy` 只承载「终止 vs 完整桥」策略，不自建第二套 mode。Stage 0 不分配 guest 异常块、不初始化 translator/异常字段、不建 frame 描述符搜索；完整集不得静默退化到 Stage 0 语义。 | 防止把「最小/Stage 0」伪装成完整集；`decisions.md` 与 `cost-eh.md` §9 要求分开设计。review N11：07 的 `FaultOrigin` 只用于 07 日志，12 的 `exit_kind`/`category` 另列，二者不混用。 |
| FB-D6 | **filter 返回 `CONTINUE_EXECUTION`（-1）的处理**：搜索阶段直接返回给故障来源；*显式 RaiseException* → 从 shim 正常返回；*显式访存检查* → helper 可重试访问（不重装 guest 状态）；若 filter 改了 guest CONTEXT 且来源需要状态应用，而 03 没有 state-apply 能力 → **响亮 terminate**（不能假装修复）。*宿主 trap* 来源仅在 P0 证明可恢复时支持，否则 terminate。 | 目标通过「加载 CONTEXT 继续」；新模型无 guest 寄存器现场。把 -1 当 0/1 会静默错。是否支持 state-apply 与 trap 恢复是 P0（§8.2）。 |
| FB-D7 | **统一终止/退出合同（A28 对齐 12）**：运行退出 **0=正常**、**2=启动/pin/配置失败**（归 01 负责；07 的合同包含 2 的归属，07 不自行产生 2）、**3=guest trap/terminate（含 guest 硬件 fault/未处理 guest 异常）**、**4=宿主内部失败/宿主 bug**。若 guest `TerminateProcess(code)` 被走到，日志记完整 32 位 guest code，宿主进程退出状态按宿主平台能力映射（win64 可保留 32 位；macOS 仅 8 位，采用约定映射并日志），其 guest 可见失败分层按 01/10 合同。 | 两端有可判的终止；Stage 0 与完整集共用同一诊断入口；3/4 与 12 §5.3 对齐（沿用旧 AOT 的 3/4 编号只是可用惯例，**不是继承旧语义**，见 §7）。具体的平台映射/guest 失败分层待 01/10/12 确认。 |

> 未裁决项（Stage 0 是否首阶段、完整范围/预算、FP M1/M2 的最终落地、精确 CONTEXT 是否硬要求、平台窗口次序等）见 §8.4；**已定**：11 的 translator 方案 A、PTD 归 11/guest CRT、`__XcptFilter` owner=11+09+06、A19 Mode 默认、A28 退出码 2/3/4、A32 默认 N。本文不替用户裁决仍开放项。

---

## 2. 识别策略

### 2.1 输入与权威

- **构建期输入**：PE 原始字节（`.text`/`.data`/IAT）；PE 解析出的调用图与数据（脚本可重跑）；06 的 EH/SEH4 元数据扫描；03 的指令/故障点扫描；02 的签名/函数表；11 的 CRT 翻译 vs 替换清单。
- **线索**：`.lst`/`.c` 只用来定位/交叉检查，**不是**权威（`.lst` 对 collapsed 函数不可读；`.c` 无地址）。EA 才是锚。
- **不可用于 guest 语义**：宿主 Windows 的 SEH/TEB/`_set_se_translator`/`CONTEXT`、宿主 `type_info`、宿主 `__try/__except`；这些只可能是 shim/07 内部的宿主设施（D2 口径）。

### 2.2 要识别的对象（构建期清单）

| 类别 | 识别内容 | 已知锚/读数（核实报告） | 谁消费 |
|---|---|---|---|
| 异常源 | `RaiseException` IAT 调用点、`RtlUnwind` 调用点、GS/UEF/`__call_reportfault`/`abort`/无效参数、`int 3`、`__alloca_probe*` | IAT `0x51D1DC` 4 点；`RtlUnwind` 3 点；GS `0x4F0F4F`；reportfault `0x4F142E`；int3 `0x4EF312`；39 probes | 03/10/11 的实现清单 + 07 的源分类 |
| 显式 guest 异常 | `_CxxThrowException`（`0x4E8A6E`）与 374 个 call（288 visible + 86 hidden；4 dual-use） | `seh-bridge.md` §1.4.1；`cost-eh.md` §9.1 | 06（替换为 host throw）；07 不处理 C++ throw 本体 |
| FP 路径 | `__raise_exc_ex` `0x505456`（出口 `0x50567A`）、`__raise_exc`、`__except1` `0x505AF0`/`__except2` `0x505BBA`、`__XcptFilter` `0x4FA18A` | 5/1 个 `__except1/2` 调用点；FP 码集合（§2.3） | **A17**：`__XcptFilter` owner=11 T(full)+09 码表+06 调用；07 只提供 `FaultRecord`/异常视图；`__except1/2` 不是 filter，M1 下不生成（直接到达 trap/terminate） |
| SEH4 | prolog/epilog/inline 帧、scope table/record、共享 handler `0x4F1290`、filter 行为分类 | 39 帧/39 表/47 record（14+33）；14 个 filter 行为（§1.9.4） | 06（scope/filter/handler 翻译或替换）+ 07（顺序/接缝） |
| C++ frame foreign | `FuncInfo` 的 `EHFlags`、magic、`__InternalCxxFrameHandler` 路径、CLR 码排除、`FindHandlerForForeignException` | `0x4F085B`/`0x4F089C`/`0x4F03C2`/`0x4F03E0`；544 FuncInfo（362 EHFlags=0、182=1） | 06（frame 描述符）+ 07（translator 调用） |
| translator | `_set_se_translator` 实现、translator 函数 EA、安装/复位点、per-thread 存储（PTD+0x80；11 已选 A）、签名 | `0x4E8C80`、`0x4122CE`/`0x41389C`、`0x4539B0`、`0x4E718D` | 11（CRT 策略 A）+ 02（ABI/函数表）+ 07（调用） |
| 故障点 | 每个可能 fault 的 guest 指令、访存方向/大小、guest 指令 EA、状态快照/可用字段 | 由 03 产出；旧 AOT 的 `eip` 是块 EA，不能当逐指令锚（`guest-fault-report.md`） | 03 → 07 |
| 宿主代码范围 | 生成 guest 代码、guest helper、宿主运行时/shim 的函数地址区间；trap PC → guest EA 映射 | 03 生成表；win64/macOS 待实测 | 07（guest/host fault 分类） |
| 阶段/策略 | 当前构建是 Stage 0 还是完整；支持异常码集合；是否要求精确 CONTEXT | 12 的 `Mode` 构建配置（B3）；07 投影为 `FaultPolicy`；§5 | 07 |

### 2.3 规则/分类器（可实现的识别）

#### 2.3.1 异常源的识别

- **`RaiseException`**：按 `FF 15 <iat>`（IAT `0x51D1DC`）扫 `.text`（含 collapsed），并对每个调用点读前驱指令取 `code/flags/nargs/args`（常量传播；拿不到标 `unknown`）。4 个已核点按语义分类：
  - `0x47F8A5`：`sub_47F890` 的 null 防御分支；4 个直接调用点均前置非空检查 ⇒ 静态不可达，但**仍在 shim 一般语义范围内**（不特判删除）。
  - `0x4E8AB0`：`_CxxThrowException` 的 `0xE06D7363`；新方案由 06 替换为 host throw，不经 `RaiseException` shim。
  - `0x50567A`：`__raise_exc_ex` 的 FP 码；是否走到取决于 11 保留/替换数学 helper（§3.6）。
  - `0x50C5A9`：`__ExceptionPtr::_RethrowException` 保存的码（C++ 重抛）；08/11 决定是否替换；若未替换，07 的 `RaiseException` shim 引用 **06 的 `raise_cxx_from_record`**（A32；06 定义/默认 N 不提供，07 显式 gate，不留“若提供”悬空）。
- **`RtlUnwind`**：**不是异常源**；3 个调用点都在 guest C++ EH 运行时（`0x4E7066`/`0x506071`/`0x5068E3`）。识别出来是为了**否定**：新方案不实现 `RtlUnwind`；若 11 未替换的 guest 路径仍调用它 → 运行期响亮失败（`unimplemented`），不假装成功。
- **GS/UEF/终止**：识别 `sub_4E73EB`（GS cookie 检查）→ `___report_gsfailure`（代号 `0x4F0F4F`；cookie 不匹配时 jmp 进入）→ `SetUnhandledExceptionFilter(0)` / `UnhandledExceptionFilter` / `TerminateProcess`；`__call_reportfault`、`_abort`、`__invalid_parameter`。它们**不进入 translator**（`__CxxUnhandledExceptionFilter` 只对 `0xE06D7363` 且 magic 合规调 terminate）。新方案把它们归类为「guest 终止路径」，由 10 的 shim + 07 的 unhandled 接口承接（§3.6）。
- **`int 3`**：`.text` 精确 `0xCC`（排除数据区/立即数），已知 `0x4EF312`。构建期把它标为“可能产生 breakpoint 的 guest 指令”；03 必须 lower 成显式 `raise_breakpoint()`；不知来源的 `0xCC`（真机不可达）标 `[待核]`/不静默。
- **FP**：识别 `__except1/2` 的 5/1 个 call（**不是 filter**，见 §2.3.3）与 `__raise_exc_ex` 的 FP 码出口；FP 码集合来自 `__XcptFilter` 的映射：`0xC000008D`（denormal）、`0xC000008E`（div0）、`0xC000008F`（inexact）、`0xC0000090`（invalid）、`0xC0000091`（overflow）、`0xC0000092`（stack check）、`0xC0000093`（underflow）、`0xC00002B4`/`0xC00002B5`（multiple faults/traps）。**A17**：`__XcptFilter` 的唯一 owner 是 **11 T(full)** + **09 的 `FpExceptionMap` 码表** + **06 调用**；各码返回 disposition 由该 owner 的 P0/实测落地，**07 不重复 disposition**。M1 下 `__except1/2`/`__raise_exc*` 不生成（若直接到达则 trap/terminate）；M2/保留 guest 数学时才按 06 的 per-owner 表保留。
- **AV/非法指令/除法/断点**：不靠扫描源，靠 03 的 lowering + 宿主 trap 映射（§2.2/§3.3）；构建期只需统计/验证可能 fault 的指令集合与 helper 覆盖。

#### 2.3.2 translator 的识别

- **不需要**在运行期识别安装点 EA；只需要在构建期：
  1. 确认 `_set_se_translator` 存在/位置（`0x4E8C80`），以及它的读/写 PTD `+0x80` 行为（11 已选 A；用作 `get/set_translator` 与 11 的 PTD accessor 测试）；
  2. 记录 2 个调用点（`0x4122CE`/`0x41389C`）作为“安装/复位”锚，供测试/诊断与 11 的 shim 等价验证；
  3. 记录 translator 函数 EA（`sub_4539B0`）与其 ABI（`cdecl (unsigned, _EXCEPTION_POINTERS*)`，按标准 x86 ABI/02 确认）；
  4. 在 02 的函数表里给它一个 **ABI tag**（call convention/参数/返回/noreturn/可变返回）；运行期按该 ABI 调；查不到 → 响亮失败（不静默当 NULL）。
- 运行期读 translator 一律走 `translator_ea(thread)` 访问器（§3.7）；**不**在 07 里再缓存一份可能过期的副本。
- 安装/复位是 guest 代码行为；07 不 hook 调用点（除非 11 把它 shim 化）。

#### 2.3.3 SEH4 / filter 的识别与分类

- **SEH4 frame 识别**（与 C++ EH 区分）：
  - prolog 形态：`call 0x4F1230`（`__SEH_prolog4`）且后接 frame_size/scope_table；或 inline 的 `push -2; push scope; push 0x4F1290; ... fs:[0]`（`0x505240`）。
  - 从 `EstablisherFrame+8 ^ cookie` / scope table 读 `GSCookieOffset/EHCookieOffset` 与 record 数组。
  - **名称计数不可用**：`_except_handler3/4` 符号为 0，但实际有 39 帧；不得按名字判断。
  - `__except1/2` 调用点**不是** SEH4 filter（无 prolog/scope；是 FP 数学 helper）。构建期分类器必须排除它们，否则会伪造 5/1 个不存在的 scope record（`seh-bridge.md` §1.9.5）。
- **filter 分类**（为 06 的翻译/替换与语义校验；07 的顺序只按链位置，不按类别特判）：从 filter 函数体读常量/调用：
  1. `DIRECT_AV`：code == `0xC0000005`（`___RTtypeid` `0x4EE4EF`、`___RTDynamicCast` `0x4EE8B6`、`__IsNonwritableInCurrentImage` `0x5052CB`、`___set_fpsr_sse2` 的 AV 分支）；
  2. `DIRECT_AV_ILLEGAL`：AV 或 `0xC000001D`（`___set_fpsr_sse2` `0x505D65` 整体）；
  3. `XCPT_FILTER_FP`：调用 `__XcptFilter`（`0x4FA18A`）（`__callthreadstartex` `0x4EA33D`、`___tmainCRTStartup` `0x4EDBA0`）；
  4. `CPP_CODE_GUARD`：检查 `0xE06D7363` 并可能 `terminate`/清 PTD（`__ArrayUnwind` `0x4E7834`、`___FrameUnwindToState` `0x4EFDB6`）；
  5. `CATCH_ALL`：恒 1（`___BuildCatchObject*`、`terminate`、`_inconsistency` 等）；
  6. `OTHER`：其余（`___DestructExceptionObject`、`CallCatchBlock` 的 filter、`__callthreadstartex`/`___tmainCRTStartup` 之外的行为等）。`OTHER` 不猜语义：由 06 决定翻译/替换；07 只把 EP 交给它并读 disposition。
- 产出：每个 frame 的 record 表（顺序、`FilterFunc`/`HandlerFunc` EA、filter 类别、是否 `__XcptFilter`、是否 catch-all），供 06 生成 descriptor；同时给出「哪些直接捕 AV/非法指令」「哪些 FP」「不是 filter」的校验清单。
- **A17**：`___set_fpsr_sse2`（`0x505D65`）的帧/filter 是否存在由 **11/09 的 route 决定**（M1 下替换/不生成，06 per-owner 表登记其消失）；`__except1/2`/`__raise_exc*` 在 M1 下不生成（不是 filter、不能误删/误当 filter；直接到达 → trap/terminate）；07 只提供 record/视图，不替 11/09 决定这些 route。
- **`__XcptFilter` 的 PTD 依赖**：它读 `PTD+0x5c`（异常动作表）、`+0x60/+0x64`（过滤/raise 状态）、可能调 `_raise`（`0x505004`）。**A17**：唯一 owner 是 **11 T(full) + 09 码表 + 06 调用**；PTD 字段经 11 的 PTD accessor 读写；07 只保证 `FaultRecord`/异常视图与线程状态存在，**不重复 disposition**。各 FP 码的返回 disposition 由 11/09/06 的 P0/实测落地（`[待核]`，07 不替它裁）。
- **0x4F1290 的 `0xE06D7363` 接缝**：handler 在 C++ 码时调 `__IsNonwritableInCurrentImage`（`0x505240`，自身是 inline SEH4 帧）+ `___DestructExceptionObject`。它**不是 translator**；07 不替换它。要保证 C++ 异常（含 translator 抛的 `SE_Exception`）传入 06 的 SEH4 翻译时携带 **code = `0xE06D7363`** 的 guest record 视图，且析构/清理只发生一次（§3.5.6）。

#### 2.3.4 故障点/状态识别

- 03 在生成期产出 **`FaultSiteDesc`**（每个可能 fault 的 guest 指令/访存/非访存 trap 一个 id）：
  - `guest_instr_ea`（逐指令，不是块 EA）；
  - 操作类别（memory read/write/execute；或 `div`/`int3`/FP 显式 raise 等）；
  - 访问大小/方向（若静态可知）；
  - 是否携带 **state thunk**（下面）以及 thunk 能提供的字段位图。
- 03 还要保证**所有 guest 有效访存**都经过 helper（这是 03/04 的契约，不是 07 的假设）；宿主 shim 对 guest 指针的读写用同一套经过校验的 helper，不靠 trap。
- 故障点需要的信息（给 ER/CONTEXT）：
  - 精确：`guest_instr_ea`（ER.ExceptionAddress / CONTEXT.Eip）、fault guest EA、访问方向、异常码（由操作类别决定）、`RaiseException` 的 code/flags/nargs/args。
  - 近似/需要 03 契约：15 个被读 CONTEXT 字段（GPR/ESP/EBP/EFLAGS/段选择子）。来源是 **SSA 值**：03 在可能 fault 的 op 处提供 **`state_thunk(FaultSiteId site_id, GuestStateSnapshot*)` 调度器**（由 `FaultSiteDesc.state_thunk_id` 映射；见 §4.1/§4.5），把当时架构寄存器/EFLAGS 的 SSA 值物化；**做不到的字段必须标 `Unknown`**，07 不得编造「看起来像寄存器」的值（§3.4）。
  - `ESP/EBP` 的额外来源：05 若采用 host 栈在 arena，可用 host SP/FP 低 32 位近似（guest handle 语义）——这是**派生值**，不是精确值；精确仍需 03 的 guest 栈指针值或 site state。
  - 段选择子：**A3**：由 **01 的 `GuestEnvProfile`/启动常量表定义并消费**（模型值；x86 flat 段模型），07 的 CONTEXT 引用同一表；**05 不提供 FS/GS**，07 不使用 host GS 当 guest FS；PEB 归 01、TEB 数据对象归 05；具体模型值以 01 的表为准。
  - `ContextFlags`、`CONTEXT.Eip` 目标不读（§1.3 第 3 条），但仍按标准布局填（Eip 用 site EA；ContextFlags 用标准 x86 `CONTEXT_FULL` 常量，`[待核]` 是否有人读）。

#### 2.3.5 构建期 vs 运行期

| 工作 | 构建期 | 运行期 |
|---|---|---|
| 异常源/translator/SEH4/filter 清点 | 扫描/分类，产出表；无法分类的形态 → 生成期响亮错误或交 06 决定 | — |
| 故障点表、state thunk、host PC 表 | 03 生成；与函数表/ABI 绑定 | 查表/调 thunk |
| frame 描述符、filter/handler thunk、translator ABI | 06/02/03 生成（或由 11 的替换物提供等价描述） | 07 按描述符链搜索 |
| guest ER/CONTEXT/EP、`SE_Exception` 构造 | — | 07（ER/CONTEXT/EP）；guest translator 或 11 的 helper（SE_Exception） |
| per-thread translator/PTD/线程状态 | 线程入口/退出由 05 生成/提供（`eh_state*`/`fault_state*` 槽，A9）；PTD 由 11/guest CRT | 07 的 `ThreadExceptionState` 放 05 `fault_state*` 槽；PTD 字段经 11 accessor；translator 按 A 经 11 accessor |
| 宿主 fault 捕获/分类/安全转移 | 平台代码编译；guest/host 代码范围表生成 | 平台 handler 记录 POD；07 分类/路由 |
| Stage 0/完整策略 | 12 `Mode`（B3）构建配置；07 投影为 `FaultPolicy` | 单一 `FaultPolicy` 分支；不得运行期偷偷切换语义 |

### 2.4 误判/歧义/缺失的处理

- **未知 filter 类别**：不猜；交 06 的翻译/替换；07 在运行期只按 disposition 处理。若 06 也没有等价物 → **生成期**登记为不支持并明确 abort 边界。
- **`RaiseException` 的 code/flags/nargs 拿不到常量**：按运行期实际寄存器值读取（shim 接收参数），不依赖静态猜测；静态清点用于分类/风险，不用于裁决。
- **translator 函数 EA 不在函数表 / 签名不符**：构建期对已知安装值校验；运行期遇到未知值 → 响亮失败（不是当成 NULL 继续）。
- **故障点缺 state thunk / 字段 Unknown**：按 §3.4 填 0/派生值并标质量；**如果当前模式声明「精确 CONTEXT」而字段 Unknown，则视为不符合完整集**（构建期可配置为错误；运行期日志记 deviation，不静默）。
- **宿主 trap 的 PC 不在任何 guest/代码范围**：宿主内部 fault → 走 4 号终止；只有能归因到 guest 生成代码/helper 的 trap 才进 guest 语义。
- **未实现的 guest 调用**（`RtlUnwind`、未替换的 guest EH 运行时）：运行期 `unimplemented` 响亮失败，不走「假设没发生」。

---

## 3. 生成 / 运行期设计

### 3.1 总体结构

```
[guest x86 op]
   │  (03 生成)
   ├─ 访存 / div / int3 / FP 显式 lowering ──> 显式检查 helper
   │      失败 ──> GuestFaultRecord (site, code, fault ea, direction, state)
   │
   └─ 宿主 trap（未过 helper 的意外）──> 平台 handler POD ──> transfer/terminate
                                                       │
                          [Stage 0] ──> 诊断 + _exit(3/4)
                                                       │
                    [完整] guest_dispatch_search(view)（frame chain；canonical）
                       │            ├─ SEH4 filter 0/1/-1
                       │            ├─ C++ frame foreign：translator_ea → guest translator
                       │            │        └─ 抛 GuestThrow(SE_Exception) → 06 host EH
                       │            └─ C++ /EHa catch-all（translator 空/返回时）
                       ├─ 选中 SEH4/ C++ handler ──> 06 的 selected-handler throw → host unwind
                       ├─ CONTINUE_EXECUTION ──> 返回来源（retry / RaiseException 返回）
                       └─ 无 handler ──> UEF（guest 回调/shims）→ 终止
```

数据流：`FaultRecord`（宿主 POD）→ `GuestExceptionBlock`（guest arena 里的 ER 0x50 + CONTEXT 0x2CC + EP 8）→ `GuestExceptionView`（宿主视图）→ 06 的 filter/handler 描述符与 host 异常对象。

### 3.2 故障来源（显式为主）

**3.2.1 访存 helper 失败路径**（03/04 生成，两端同构）：

```cpp
// 伪代码：guest_load32 等 helper 里（site id 编译期常量）
if (!valid_guest_range(ea, size, committed)) {
  FaultRecord fr = make_access_fault(site, ea, size, READ);
  fault_bridge_raise(fr);      // 正常 C++ 调用上下文；可能不返回
  // 若返回：表示 filter 返回 CONTINUE_EXECUTION 且可重试
  retry: 重新检查/执行访问
}
return *(u32*)(base + ea);
```

- **哪些失败算 AV**：目标 x86 在本会 fault 的访问（未提交页/越界/非法权限/未映射）——这是**机器 fault 语义**，不是「任意 UB 都模拟」。悬垂指针/竞态/任意算术 UB 是否也归为 guest AV 是 **待裁决**（§5.2）；默认：03/04 只对「目标会 fault 的 guest 地址访问」产生 AV；其余 UB 按计划 abort/终止（可由构建配置选）。
- 方向（读/写/执行）与 fault EA 由 helper 直接知道，不依赖宿主信号上下文。
- `guest_instr_ea` 来自 site id；若一个 guest 指令对应多访存/多 fault site，id 仍精确到指令 EA，访问序号可另存诊断字段。
- **非访存显式 lowering**：
  - 整数除零/溢出：helper 检查除数/边界 → `0xC0000094`/`0xC0000095`（是否产生代码按标准 x86 语义 lowering；03 实现）。
  - `int 3`：显式 `raise_breakpoint()` → `0x80000003`。
  - 非法指令：03 无法 lower 的指令形态 → 显式 `raise_illegal()` 或生成期 abort（不能让它变成宿主随机行为）。
  - FP：见 §3.6；不把宿主 FP trap 当作 guest FP 码来源（默认 fenv 掩码 + x87→double 下不会有目标码；目标码来自 CRT 显式 `__raise_exc_ex`）。
  - 栈溢出：由 05/03 的栈探测/边界检查或 guard 页产生；**目标无 `_resetstkoflw`**，不恢复，终止（§3.3.4）。
- 显式路径的**优点**：在正常 host C++ 调用上下文 → 可直接 `throw`（host EH 展开从 helper 调用点开始，不需要信号安全转移）；故障点/方向/指令 EA 精确；两端共用。

**3.2.2 宿主 trap 兜底**（见 §3.3）：只处理没有经过显式检查的硬件 trap（宿主编译器/运行时生成的访问、未覆盖的指令、栈 guard、第三方代码）。它**不是**正常 guest 访存的语义来源。

**3.2.3 `RaiseException` 显式 raise**：见 §3.6.1；它不从硬件 trap 来，但走同一条「构造 guest 异常 → 搜索 → 选中/继续」的路。

### 3.3 宿主 fault 捕获（两端）

#### 3.3.1 公共结构（两端的宿主捕获层内部接口）

```cpp
enum class HostFaultKind : uint8_t { GuestCode, GuestHelper, HostRuntime, HostSystem };
struct HostTrapRecord {          // POD；per-thread；handler 只写它（零分配）
  uint8_t class_;                // 见上；由 PC 范围表 + fault address 判
  uint32_t host_pc;              // win: Rip；mac: PC
  uintptr_t host_sp;
  uintptr_t fault_addr;          // siginfo.si_addr / ExceptionInformation[1]
  uint8_t access;                // read/write/execute/unknown
  uint16_t host_code;            // win code 或 mac signal
  // 不在 handler 里构造 guest 对象
};
```

**handler 内禁止**：C++ throw、`new`/`malloc`、`std::string`、锁、guest 分配器、guest 代码执行、翻译器/过滤器调用。只允许：读固定表、写 `thread_local` POD、`write(2)`（macOS）/`OutputDebugString`/等极有限动作（win VEH 上下文稍宽，也按同一约束）、终止。

**guest/host 分类**：
1. 先看 **fault address**：`base <= addr < base + 4G`（4G 对齐：`(addr - base) < 0x100000000`）→ 可能是 guest 地址；fault guest EA = `(uint32_t)(addr - base)`。
2. 再看 **faulting host PC**：在 03 生成的 guest 代码或 guest helper 范围 → `GuestCode`/`GuestHelper`；在宿主运行时/shim/宿主库 → `HostRuntime`。
3. 结合：`GuestCode/GuestHelper` + guest 地址 → guest fault；`HostRuntime` → host fault（即使地址在 arena，例如宿主 bug 访问了 arena）。shim 内的 guest 指针错误必须由 shim 先校验并返回 Win32 错误，**不能**靠 trap 变成 guest AV（10 的边界合同）。
4. **代码范围表**由 03 生成（guest 函数/helper 的 host 地址区间；trap PC→guest 指令 EA 映射需要逐指令信息，P0 验证；显式路径不需要它）。未覆盖的 PC → 不乱归因：host fault 终止 + 诊断，并在日志写明「PC 未在 guest 范围」。

#### 3.3.2 win64：VEH（辅以 host SEH 只作内部）

- 使用 **`AddVectoredExceptionHandler(1, ...)` 第一机会**捕获：AV `0xC0000005`、in-page `0xC0000006`、非法指令 `0xC000001D`、整数除零/溢出 `0xC0000094/0x95`、FP 码（§2.3.1）、栈溢出 `0xC00000FD`、断点 `0x80000003`、单步 `0x80000004`、对齐 `0x80000002` 等宿主/guest 码。**host Windows 的 `_set_se_translator`、host SEH、host `CONTEXT`、TEB/FS 都不是 guest 语义来源**（D2）；guest 32 位结构由 07 合成。
- 不把 `__try/__except` 包住 guest 入口当 guest handler：它先按 host 帧展开，会丢掉 guest 内层捕获/清理顺序（`cost-fault-bridge.md` §2.1）。
- **Stage 0**：在 VEH 里区分 guest/host、填/打印固定诊断、`TerminateProcess`/`_exit`（退出码 3/4）。不返回去执行 guest；不构造 ER/CONTEXT；不翻译。栈溢出等无法安全运行时直接终止（不要试图在栈上用 C++）。
- **完整集（显式为主时）**：VEH 只作诊断兜底 + 可选的 trap 安全转移（P0）。转移方式见 §3.3.4；未证明前，兜底 trap 走 Stage 0 式终止（日志标 `origin=host-trap`）。
- VEH 的 `ExceptionAddress`/`Rip` 是 **host** 地址；不能写进 guest ER。guest 指令 EA 只能来自 03 的 PC 表或显式 site（§3.3.1）。
- 注意：调试器/ASAN/其他 VEH 可能先看到异常。旧 AOT 的 `LIFT_VEH_PASSTHROUGH` 是诊断开关（不是语义）；新实现必用同样的「非 guest 范围让给下一位 handler」原则，但不提供 guest 可见行为。

#### 3.3.3 macOS arm64：signal + `sigaltstack` + `ucontext`（Mach 为选项）

- 安装 `sigaction`（`SA_SIGINFO | SA_ONSTACK`）处理 **SIGSEGV(11)、SIGBUS(10)、SIGFPE(8)、SIGILL(4)、SIGTRAP(5)**；每线程 `sigaltstack`（栈溢出/guard 时仍能运行诊断）。旧 AOT 只装 SIGSEGV/SIGBUS、guest 分支未接 ucontext——**重建**，不是复用。
- 读取：`siginfo_t.si_addr`（fault addr）、`si_code`、arm64 `ucontext` 的 `mcontext->__ss`（`__pc`/`__sp`/`__lr`/`__fp`/`__x[]`）、异常状态 `__es`（ESR 用于判读写，**P0 验证**；拿不到则 `unknown`）。`fault_addr` 经 4G 对齐基址减出 guest EA。
- **guard/未提交页**实测是 **SIGBUS**；栈 guard/未提交是栈溢出或栈访问 fault。分类：地址在 05 的 stack guard 区域 → stack overflow（终止）；否则 AV/in-page 类。**不能自动增长**（05）。
- **Stage 0**：handler 用固定缓冲 `write(2)` + `_exit(3/4)`；信号本身不可安全返回去执行 guest。
- **完整集**：显式路径不需要 signal；signal 只捕获未过 helper 的 trap。安全转移见 §3.3.4；未证明前 trap 走终止。
- **Mach exception ports**（选项，不作为最小集前提）：task/thread port 捕获 `EXC_BAD_ACCESS` 等，需设置端口/读取 thread state/回复；权限与线程状态成本高，`[待核]`。它不改变「不能从 handler 直接 throw」和「host 结构需自建」；仅作为 signal 不可行时的备选。

#### 3.3.4 安全转移点（两端；P0 门槛）

**问题**：handler 内不能 throw；host C++ 异常只能从正常调用上下文抛出。目标需要内层 catch/cleanup，所以不能只 longjmp 到入口或直接 terminate（除 Stage 0）。

**转移方案 T-A（推荐，P0 验证）：合成调用 + 在故障栈上进入 trampoline**

- 目标：让 host unwinder 从「trampoline 的 throw」开始，穿过故障帧，到达 guest 的 catch/cleanup；且不跨手动栈切换。
- **win64**：
  1. VEH 保存 `ContextRecord` 的 `Rip`/`Rsp`（以及需恢复的非易失状态）到 per-thread POD；写 `HostTrapRecord`；
  2. 在 **当前故障栈** 的 `Rsp - 8`（保持 ABI 的 16 字节调用对齐条件）放一个「返回地址 = 故障 PC」，把 `ContextRecord.Rip` 改为 `fault_trap_trampoline`、`Rsp -= 8`；返回 `EXCEPTION_CONTINUE_EXECUTION`；
  3. trampoline（普通 host 函数，带 host 展开信息；必要时用汇编/naked + 显式 unwind info）调用 `fault_bridge_on_trap()`（正常 C++），后者读 POD、构造 guest ER/CONTEXT（现在可分配）、按 §3.5 搜索/抛；
  4. trampoline 的「返回地址」是故障 PC：host unwinder 解开 trampoline 帧后落在故障 PC、`Rsp` 恢复为故障 `Rsp`，然后按该函数的 `.pdata` 正常 unwind。
  - **必须验证**：故障发生在**序言中间**（部分栈调整）时，`UNWIND_INFO` 能否从故障 PC 正确恢复；故障 `Rsp` 是否可写（栈未到 guard/已提交）；trampoline 对齐；host unwinder 是否接受合成返回地址。**P0**；失败则该 trap 源只能终止或改为每 site landing pad。
- **macOS arm64**：
  1. signal handler 保存 `ucontext` 的 `__ss.__pc/__sp/__lr/...` 到 per-thread POD；
  2. 修改 `ucontext`：`__ss.__pc = fault_trap_trampoline`、`__ss.__sp = fault_sp - 32`（16 字节对齐，预留 trampoline 帧）、`__ss.__lr = fault_pc`（合成「由故障 PC 调用」）；`__ss.__x29` 等按 trampoline 约定处理；从 handler 返回；
  3. 线程在故障栈上的 trampoline 恢复执行，调用 `fault_bridge_on_trap()`；它 throw 后，unwinder 解开 trampoline（其 prologue 保存的 LR=故障 PC、SP=故障 SP），再按故障 PC 的 compact unwind/DWARF 解开故障帧。
  - **必须验证**：arm64 Apple EH 对合成 `LR`/`SP` 的接受；mid-prologue fault；trampoline 帧在 `fault_sp-32` 是否可写（接近栈界时终止）；`SIGBUS` 与栈溢出区分。**P0**。
- **备选 T-B（不推荐用于完整语义）**：`longjmp`/`siglongjmp` 到边界 / 每函数 landing pad / 只在外层入口捕获。前者跳过内层 cleanup/catch（除非 P0 证明可接受）；后者改变捕获顺序（只能当 Stage 0/兜底）。
- **备选 T-C**：平台允许在 trap handler 内修改 context 到「每 site 的恢复点」再在该点抛出（等同每 site landing pad）；成本高，与 03 的 site 表强耦合；P0 再评估。
- **无论哪种**：handler 都不构造 guest 对象、不调 translator/filter；所有 guest 语义在正常 C++ 上下文完成。

**Stage 0 不实现 T-A**：直接终止。Stage 0 的 trap 捕获只是「发现 → 记录 → 退出」，不恢复。

#### 3.3.5 arena 栈与跨切换

- 05 把 host 栈放进 arena 后，**guest fault 的宿主栈也是 guest 地址空间的一部分**：宿主栈 bug 与 guest 栈 faul 在同一地址空间，必须按 §3.3.1 的 PC 分类，不能只看地址。栈 guard fault 归 05 的栈模型（stack overflow），不当作可恢复 AV。
- **异常不跨手动栈切换**（macOS 实测 exit 134；win64 待 W11）：07 的 host 异常只在**同一栈**内展开。所有 guest 入口若切换栈（05），边界必须用 `try/catch`（或等价）截住 `GuestThrow`/`GuestHardwareException`，在**切换回宿主栈之前**处理/终止；绝不能把 host 异常跨 switch 传出。
  - 线程入口（OS 栈→arena 栈）：catch 边界 → `guest_unhandled` → 终止；
  - host→guest 回调（WinMM 回调栈、shim 回调）：回调 wrapper 在进入/退出处设边界；guest 异常若逃出 guest 回调 → 按目标（无 translator、无 handler）走 UEF/终止，不返回宿主线程的上层；
  - 显式检查路径在同栈内 throw；trap 转移（T-A）保持故障栈，不引入新的 switch。
- 栈溢出：目标无 `_resetstkoflw`，且 guard/未提交在 macOS 是 SIGBUS、不自动增长；**两端按「捕获/诊断 + 终止」**，不承诺恢复（`cost-fault-bridge.md` §2.1/§2.7）。若后续要支持恢复，必须另开语义与栈机制单。

### 3.4 guest ER / CONTEXT / `_EXCEPTION_POINTERS` 与 `SE_Exception`

#### 3.4.1 异常块（放 guest arena）

```cpp
// 全部在 guest arena；32 位 handle；宿主只通过 04 的 base+ea 读写
struct GuestExceptionBlock {          // 宿主侧描述；guest 侧布局固定
  uint32_t er_ea;                     // 0x50 bytes: EXCEPTION_RECORD
  uint32_t ctx_ea;                    // 0x2CC bytes: x86 CONTEXT
  uint32_t ep_ea;                     // 8 bytes: { ExceptionRecord*, ContextRecord* }
  // 可选：诊断/生命周期元数据（不写进 guest 可见区）
};
```

- **位置/分配**：per-thread **异常块池**（建议 4–8 个，0x340 字节/块，从 guest arena 的异常区或 05 的栈区由 04 分配；线程初始化时准备）。异常发生取一个，释放归还；耗尽 → 响亮终止（`exception block exhausted`），不递归分配。**不得**在信号/trap handler 内分配；显式路径在正常上下文分配；trap T-A 在 trampoline 内分配。嵌套异常/重抛用池中不同块。
- **生命周期**：块由当前 `GuestHardwareException`（或其替代的 host 对象）持有；SEH4 filter 在搜索阶段读它，翻译器在调用期间读它；选中 handler 后随 host 异常对象存活到 handler 结束/异常对象析构；translator 抛 `SE_Exception` 后硬件块可释放（`SE_Exception` 已复制），但若仍在搜索/其它 filter 使用则保持。
- **`_EXCEPTION_POINTERS`**：8 字节 guest 结构 `{er_ea, ctx_ea}`，translator 的参数 `arg_4` 指向它；translator 自己 `[ep]`/`[ep+4]` 取 ER/CONTEXT。ep 必须在 guest 内存中（guest 代码会读）。
- CONTEXT block 清零后按 §3.4.3 填；ER 见 §3.4.2。

#### 3.4.2 `EXCEPTION_RECORD`（0x50）映射

| 偏移 | 字段 | 来源 |
|---:|---|---|
| 0x00 | `ExceptionCode` | 显式/源的 guest 码：AV `0xC0000005`、非法指令 `0xC000001D`、整数除零 `0xC0000094`、溢出 `0xC0000095`、断点 `0x80000003`、单步 `0x80000004`、对齐 `0x80000002`、FP 码（§2.3.1）、栈溢出 `0xC00000FD`、GS `0xC0000409`、`RaiseException(code)` 原样；C++ 码 `0xE06D7363`/`0x80000026` 由 06 的 C++ 视图提供，不在这里伪造 |
| 0x04 | `ExceptionFlags` | 硬件/显式：来自源（AV 等一般 0；`RaiseException` 透传 flags，含 `EXCEPTION_NONCONTINUABLE=1`）；展开视图由 06 生成（置 `EXCEPTION_UNWINDING=2`，§3.5.6） |
| 0x08 | `ExceptionRecord`（嵌套链） | 显式 `RaiseException` 无嵌套时为 0；嵌套/嵌套异常按目标语义填（`[待核]` 是否有 guest 读；不编造） |
| 0x0C | `ExceptionAddress` | **guest 指令 EA**：显式 site 的 `guest_instr_ea`；`RaiseException` 用 guest 调用点延续 EA（target 返回点语义，`[待核]`）；**永不**用 host PC |
| 0x10 | `NumberParameters` | AV=2；`RaiseException`=nargs（≤15，超出拒/截断按 10 的 shim 文档）；其它硬件码按 Win32 语义（0 或已知参数） |
| 0x14 | `ExceptionInformation[0]` | AV：0=读、1=写、8=执行（显式 helper 直接知道；trap 从平台判，未知不折叠） |
| 0x18 | `ExceptionInformation[1]` | AV：fault **guest** EA（32 位 handle）；其它码=0 |
| 0x1C..0x50 | 其余 info | 0；`RaiseException` 按 args 填；`0xC0000409`/FP 按目标所需参数（`[待核]` 目标是否读） |

- `sub_4538B0` 的已知 code 名集合包括 AV/单步/断点/对齐/数组越界/FP 各码/INT 除零/INT 溢出/PRIV_INSTRUCTION/Unknown；我们的 code 集合须落在这个集合里（目标错误文本才好看）；未知码走 `Unknown`。

#### 3.4.3 x86 `CONTEXT`（0x2CC）：目标读的 15 字段与来源

目标 `catch(SE_Exception)` 只读这 15 个偏移（`seh-bridge.md` §1.1.4）：

| CONTEXT 偏移 | 字段 | 目标读 | 主来源 | 质量标签 |
|---:|---|---|---|---|
| 0x00 | `ContextFlags` | 否 | 标准 `CONTEXT_FULL` 常量或 0（不影响目标；按 Win32 x86 常量填，`[待核]`） | — |
| 0x8C | `SegGs` | 是 | 01 `GuestEnvProfile` 段常量（A3） | Derived |
| 0x90 | `SegFs` | 是 | 同上 | Derived |
| 0x94 | `SegEs` | 是 | 同上 | Derived |
| 0x98 | `SegDs` | 是 | 同上 | Derived |
| 0x9C | `Edi` | 是 | 03 state thunk（SSA 值） | Exact / Unknown |
| 0xA0 | `Esi` | 是 | 同上 | Exact / Unknown |
| 0xA4 | `Ebx` | 是 | 同上 | Exact / Unknown |
| 0xA8 | `Edx` | 是 | 同上 | Exact / Unknown |
| 0xAC | `Ecx` | 是 | 同上 | Exact / Unknown |
| 0xB0 | `Eax` | 是 | 同上 | Exact / Unknown |
| 0xB4 | `Ebp` | 是 | 03 state thunk 的 guest EBP；或 05 的 host FP/帧派生 | Exact / Derived / Unknown |
| 0xB8 | `Eip` | **否** | site 的 `guest_instr_ea`（精确；translator 整块复制） | Exact |
| 0xBC | `SegCs` | 是 | 01 `GuestEnvProfile` 段常量（A3） | Derived |
| 0xC0 | `EFlags` | 是 | 03 state thunk（按需 SSA 化的 EFLAGS）；不可恢复则 Unknown | Exact / Unknown |
| 0xC4 | `Esp` | 是 | 03 state thunk 的 guest ESP；或 05 的 host SP 低 32 位派生（同栈模型下为派生近似） | Exact / Derived / Unknown |
| 0xC8 | `SegSs` | 是 | 01 `GuestEnvProfile` 段常量（A3） | Derived |

- **质量标签不写进 guest 结构**（guest 只看到数值）；只在 07 的宿主诊断/日志里记录，用于判定是否达到「完整集精确 CONTEXT」口径、以及定位错误文本差异。
- **未知字段填 0**（不是随机/栈垃圾）；这是显式偏差，日志标 `context_quality`。目标错误消息里的寄存器/标志显示可能不同——**不改变是否 catch**（控制流只用 ER code/address/info 与 filter 判定），这一点必须写进偏差表。
- **`ExceptionAddress` 与 `CONTEXT.Eip` 必须是 guest EA**，不能是 host PC（§3.3 的 trap 路径即使拿不到精确 Eip，也用 site/映射；拿不到就 0 + Unknown，不写 host 地址）。
- 精确 CONTEXT 的硬要求（**A5** 已冻结接口）：15 个字段（除段选择子由 01 的 `GuestEnvProfile` 给出）要 `Exact`；03 提供 `FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk` 与 `state_fields` bitmask，07 消费；需要 03 在**每个可能 fault 的指令**保留全部架构 GPR/EFLAGS/guest SP/FP 值（§8.2 P0-1 验证可恢复性）。**Stage 0 可按模式不生成 state thunk**（类型/接口保留），精确字段标 Unknown；完整集必须 `Exact`，若 03 实测不能提供，完整集只能以「近似 + 明确偏差」收口，不能宣称精确。

#### 3.4.4 `SE_Exception`（828 B）的构造

- **常规路径**：被翻译的 guest translator（`sub_4539B0`）执行自己的逻辑：
  1. 从 guest 栈/本地缓冲复制 ER 0x50 + CONTEXT 0x2CC（`sub_453830`）；
  2. 构造本地 0x33C 对象（尾 0x20 未初始化是目标行为；不替它初始化）；
  3. 以 `__TI1?AVSE_Exception@@`（类型描述符 08/02 提供）调 `__CxxThrowException` → 06 映射成 host throw（`GuestThrow` 携带 guest 类型描述符/异常对象 handle）。
- **07 只负责**：保证 translator 调用期间 ER/CONTEXT/EP guest 内存有效；按 ABI 调 translator；不自己 copy、不自己填 `desc`。`desc` 由 catch handler 路径的 `sub_4538B0` 写（若该 guest 代码被翻译）；07 不参与。
- **替换路径（11 决定）**：若 translator/`_set_se_translator` 被 shim，等价 helper 必须产出**同一 828 B 布局**（ER 0x50、CONTEXT 0x2CC、desc 0x20，总 0x33C），类型描述符同一 `SE_Exception`，通过 06 的 throw 抛出；`SE_Exception` 的 `getContext()` 返回 +0x50 等行为不能变。07 提供 `build_se_exception_block(block)` 的接口（是谁实现由 11 确认）。
- **catch 匹配**：`catch(SE_Exception)` 的类型匹配由 06/08 按 guest TypeDescriptor/CTA 做；07 不依赖 host `type_info`。`__TI1?AVSE_Exception@@` 的 handle 由 02/08 提供。

### 3.5 分派顺序：搜索阶段、SEH4、translator、host 展开

#### 3.5.1 frame 描述符链（宿主侧，不是 guest `fs:[0]`）

```cpp
// A1/P1 冻结：06 拥有并定义 GuestScopeDesc / GuestFrameDesc / GuestFrameNode（06 §4.2）；
// 07 只引用/别名 06 的类型，不重复定义任何字段（不在此处重述结构体）。
// 07 侧只使用以下别名：
using GuestFrameDesc = eh::GuestFrameDesc;   // 06 的定义（唯一 owner）
using GuestFrameNode = eh::GuestFrameNode;   // 06 的定义（唯一 owner）

// canonical call_filter（06 拥有；4 参；rec 是 GuestScopeDesc 的 scope record 索引，
// 不是 GuestScopeDesc 对象；ep_ea 是 guest _EXCEPTION_POINTERS* 的 handle；
// establisher_ea 是 guest EstablisherFrame handle）：
//   int (*call_filter)(void* frame_ctx, uint16_t rec,
//                      uint32_t ep_ea, uint32_t establisher_ea);
// GuestExceptionView 只用于 throw_selected(handler_id, view)/搜索/记录；
// 不替代 call_filter 的 rec/ep_ea/establisher 三个实参。
```

- **push/pop 的位置**：06/03 在目标会注册 EH handler 的函数/scope 处生成；`node` 是 host 栈局部 RAII，正常返回/异常展开都会 pop；不写 guest `fs:[0]`、不写 guest 内存。**不需要**为无 EH 元数据的函数建 node（host unwinder 照常卸载它们）。**A1**：`GuestFrameDesc`/`GuestFrameNode` 及其 `foreign_eligible`/`call_filter`/`throw_selected` 由 06 生成/登记；06 的 `raise_foreign` 不再作为替代入口（删除/只作内部别名）。
- **为什么是搜索链**：目标在 `fs:[0]` 链上**先搜索、后展开**；filter 会在搜索阶段执行（带副作用/返回值），translator 也在搜索阶段被调。host C++ EH 的 landing pad/catch 在 **phase 2 展开时**才运行，若只靠它，会出现：
  - 内层 `__finally` 先看到「硬件异常码」而不是 translator 抛出的 `SE_Exception`（`0xE06D7363`）；
  - 内层 SEH4 filter 的返回 `-1`（继续执行）无法表达；
  - 内层 filter 的副作用（如 `__XcptFilter` 调 signal handler/PTD 修改）发生得太晚或顺序不对。
  因此 **07 在故障点先走描述符搜索**；只有选中 handler 才调用 06 的 `throw_selected(handler_id, view)`，由 host unwinder 做 phase 2（cleanup/unwind）。这**不是**恢复 guest SEH 链：链是宿主侧的元数据/状态，不是 guest `fs:[0]`，C++ 异常仍全部走 host EH。
- **A1 已冻结**：搜索先于展开是唯一模型；不再接受「仅靠 host unwinder 自然展开」或由 06 以 `raise_foreign` 替代搜索入口。仍待实现的细节（descriptor 生成规则/push-pop 位置、`call_filter` 的 guest 寄存器/establisher 准备、`throw_selected` 的 host 类型机制）见 §4.7。

#### 3.5.2 搜索算法（07 提供驱动；语义按目标顺序）

```text
guest_dispatch_search(view):   # canonical 公共名（B3）；内部别名 search
  for node in tls.frame_chain from innermost to outermost:
    d = node.desc
    if d.kind == CxxFrame:
      if d.foreign_eligible(node.frame_ctx):            # FuncInfo magic / EHFlags / state
        if code not in {0xE06D7363, 0x80000026, CLR codes}:
          t = translator_ea(thread)
          if t != 0:
            call_guest_translator(t, code, view.ep_ea) # 02 ABI；正常不返回
            # 返回（自定义 translator）→ 继续本 frame 的 C++ 匹配
      if d.flags & catch_all_foreign and catch_all_allowed(d, node):
        return Selected(d, HandlerId_catchall)
    else if d.kind == Seh4Frame:
      for rec_index in 0..d.scope_count-1:             # rec_index: GuestScopeDesc 的 scope record 索引
        sc = d.scopes[rec_index]
        if sc.filter == 0: continue                    # filter=0 只参与 unwind 清理
        # P1：canonical 4 参；rec 是 rec_index，不是 GuestScopeDesc 对象
        disp = d.call_filter(node.frame_ctx, rec_index, view.ep_ea, establisher_ea)
        if disp < 0: return ContinueExecution(view)     # -1
        if disp > 0: return Selected(d, sc.handler_id)
        # 0: continue
  return Unhandled
```

- **`call_filter` 实参（P1）**：`rec_index` 是当前 `GuestScopeDesc` 的 scope record 索引（`uint16_t`），不是 `GuestScopeDesc` 结构体；`view.ep_ea` 是 guest `_EXCEPTION_POINTERS*` handle；`establisher_ea` 是 guest EstablisherFrame handle。`GuestExceptionView` 只用于 `throw_selected`/搜索/记录，不替代 `rec`/`ep_ea`/`establisher_ea`。
- **公共名字（B3）**：搜索函数的 canonical 公共名是 **`guest_dispatch_search(const GuestExceptionView&)`**；06/08/11/12 一律调用该名字。本文的 `search(view)` 只是内部别名/简写，不再作为唯一对外名。

- **顺序规则**：链必须按 **实际调用嵌套**（内→外）排列；同一 frame 内 SEH4 record 按 scope table 顺序（目标 `0x4F1290` 的 `0x4F13xx` 遍历顺序）；`filter=0` 不参搜索。链的 push/pop 由 06 生成的 RAII node 保证（A1）。
  - 已知例：`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 的 AV 在内层 frame 被直接接走，**不会**先到外层 C++ frame 的 translator；`__callthreadstartex`/`___tmainCRTStartup` 的 `__XcptFilter` FP filter 也按它在链上的位置先/后于 C++ frame；若 translator 在更内层的 C++ frame，FP 先被翻译（target 实际由谁先接取决于链，不能由 07 猜）。
- **translator 调用的条件**：`code` 排除集合 + `06` 的 `foreign_eligible`；`EHFlags&1` 的帧不进入 foreign；`FindHandler`/`FuncInfo` 的 active-try 判定由 06 的 `foreign_eligible` 负责（目标 `0x4F089C` 的 gate、magic ≥ `0x19930522` 等）。07 不自行复制这些条件。
- **translator 参数**：`(code, ep_ea)`，其中 `code` 来自 `view.code`（`RaiseException` 原样码；硬件码），`ep_ea` 指向 guest `_EXCEPTION_POINTERS`。translator 返回（非目标默认；自定义）时，按目标「translator 返回 0 继续搜索」继续本 frame 的 C++ 匹配。
- **translator 抛异常**：它是 guest 代码，会走 `__CxxThrowException`（06 host throw `GuestThrow`）；host unwinder 从 translator 调用点展开。此时内层帧仍在栈上（搜索阶段未展开），因此 `SE_Exception` 会像目标一样先经过内层帧，再被译后的 `catch(SE_Exception)` 接住。**这是搜索必须发生在 host 展开之前的另一理由**（若用 catch/landing pad 调 translator，内层帧已被展开，cleanup 看到的异常码/次数就不对）。
- 目标文档说 translator「每个有 try 的栈帧调用一次」；由于目标 translator 总抛，实际第一个可调用帧就结束。07 的行为一致：调用后若返回则继续；不额外缓存/跳过。
- **嵌套**：target 可能有嵌套异常/translator 内再抛；07 用 per-thread search 状态栈（只存 POD/索引，不分配）支持重入；超过深度上限（如 8）→ 响亮失败（不静默丢）。`tls-lifecycle` 的 PTD `+0x90` 等字段由 06/08 维护（§3.7）。

#### 3.5.3 选中 handler 的转移（与 06 的 host 形状）

- 搜索返回 `Selected(frame, handler_id)` 后：
  - **SEH4 handler**：06 的 `throw_selected(handler_id, view)` 抛一个由 06 定义的 host 异常（实现可通过**每个 handler 唯一类型**或经 P0 验证的等价机制），使 host unwinder 直接落到该 frame 的译后 handler catch；期间内层帧正常 phase 2 cleanup/unwind（目标在选中 handler 时也会展开内层帧）。07 提供 `view`（含 ER/CONTEXT/EP handles）并保证块存活。
  - **C++ `/EHa` catch-all（foreign）**：同理由 06 的 `throw_selected` 进入对应 catch；07 只在 `translator_ea == 0` 或 translator 正常返回时通过 `foreign_eligible` 继续走这项。
  - **host 展开的语义**：内层 cleanups 在展开时执行**一次**（host unwinder 负责）；SEH4 `filter=0`/`__finally` 的 cleanup 由 06 的译后 cleanup 执行（不是 07 调 `0x4F1290`）。
- **07 不**在选中后自己再调 filter/translator；也不重复执行 SEH4 handler 的搜索。
- **不要**用 `longjmp`/直接跳过来替代 host unwinder 完成选中转移（会丢内层 cleanup/catch 顺序）；除非是 §3.3.4 的 trap 恢复特例。

#### 3.5.4 `CONTINUE_EXECUTION`（-1）的具体处理

- 搜索返回 `ContinueExecution(view)`，此时**没有 host 异常被抛出、没有帧展开**：
  - 来源 **显式访存检查**：07 返回「继续」给 helper；helper **重试**该访问（可以因为 filter 修了内存/提交页而成功）。若 filter 修改了 guest 寄存器且需要应用到 guest SSA 状态：需要 03 的 site state-apply（`pending`）；没有则记录「CONTEXT 修改未应用」并终止（不能静默忽略）。目标的重试语义对 AV filter 是「重执行 fault 指令」；对只改内存的 filter 等价。
  - 来源 **显式 `RaiseException`**：`RaiseException` shim 正常返回（如果 filter 没改 guest 状态；若有修改同上）。返回后 guest 继续下一条指令；07 不重放 `RaiseException`。
  - 来源 **显式 `int3`/除零/非法指令**：重试无意义（除非 filter 修改了 guest 状态来避免 trap，需要 state-apply）；一般按 terminate/`state-apply` 支持处理。
  - 来源 **宿主 trap T-A**：只有 P0 证明「保存的 trap context 可恢复 + filter 改写可应用」时才支持；否则 terminate（并登记 trap 源的 -1 偏差）。
- filter 返回 0/1 的常规路径不涉及此分支。
- **目标可达性**：直接 AV/非法指令的 4 个 filter 已核返回 1；`__XcptFilter` 的逐码 disposition 由 **11/09/06 的唯一 owner**（A17：11 T(full)+09 码表+06 调用）在 P0/实测中落地，07 不重复 disposition。M1 默认下数学/转换入口替换/转发 host，`__except1/2`/`__raise_exc*` 不生成（直接到达则 trap/terminate）；若 11/09 选择 M2/保留 guest 数学，则按 06 的 per-owner 表保留并提供 `__XcptFilter`。若目标 FP 路径会返回 -1 而实现没有对应的 route，则此路径不存在于实现中，但必须登记为偏差（§5）。

#### 3.5.5 `RaiseException` 的搜索与返回

- `RaiseException(code, flags, nargs, args)` 的 shim 构造 ER（`ExceptionAddress` = 调用者延续 EA；`nargs`/args 按 guest 指针读出，`nargs ≤ 15`）后，走同一 `guest_dispatch_search(view)`；与硬件异常的区别：
  - **来源是显式 raise**，没有可重执行的硬件指令；`CONTINUE_EXECUTION` = 从 shim 返回；`EXECUTE_HANDLER` = 选中 handler 后 host 展开（handler 返回后按目标 `__except` 的 continuation，不是回到 RaiseException 的调用点）；无 handler = UEF/终止（不返回）。
  - **`flags & EXCEPTION_NONCONTINUABLE`**：按目标，filter/处理器不能要求继续；若发生 → 07 响亮停止（不继续执行、不静默忽略）。目标真机改抛 `0xC0000025` 的二次派发旧 AOT 也不做（`seh.h` 硬口径 5）；新方案同样只做响亮终止（登记偏差）。
- 对 `0xE06D7363`/`0x80000026` 的 `RaiseException`（若 `__CxxThrowException` 未被 06 替换、或 `__ExceptionPtr::_RethrowException` 走到）：
  - 07 不把它当 foreign 走 translator（目标 C++ 码也不走 foreign）；
  - **A32**：引用 **06 定义的 `raise_cxx_from_record(g32 record_ea, ...)`**（06 在 §4.3 定义其所有权/调用/返回值；**默认 N 不提供**，若 `current_exception` G/H 默认 N）。07 显式 gate：06 报告不提供（默认 N）→ 运行期响亮失败（`RaiseException C++ code not supported (A32 gate)`），**不写成“若提供”的悬空分支**；若 06 提供则调用同一入口。08 的 G/H 重抛、11 的 `_RethrowException` 引用同一入口。
- CLR 码 `0xE0434F4D`/`0xE0434352`：跳过 translator（目标排除）；07 不解释 CLR 语义，若无 handler → 终止。
- 非连续异常、`ExceptionRecord` 嵌套链：不猜；07 只填已核字段（§3.4.2）。

#### 3.5.6 `0xE06D7363` 清理接缝与 SEH4

- **C++ 异常视图**：06 的 `GuestThrow`（含 `SE_Exception`）进入 SEH4 帧时，07 通过 06 提供 `cpp_exception_view() -> GuestExceptionView` 暴露 **`ExceptionCode = 0xE06D7363`** 与 `ExceptionInformation`（magic/pObject/pThrowInfo 由 06/08 填）的 guest ER；SEH4 filter 若要检查 code（`CPP_CODE_GUARD`）或 handler 的 `0x4F1290` 逻辑都要看到这个码，而不是硬件的原始 code（硬件异常已由 translator 变成 `SE_Exception`，是 C++ 异常）。
- **`0x4F1290` 的 `0xE06D7363` 特判（A22/M2 拆分）**：它调用 `__IsNonwritableInCurrentImage`（自身是 SEH4 帧）+ `___DestructExceptionObject`。**分工冻结**：
  - **`__finally`/正常 guest 清理**（filter=0 scope 的正常可达清理、C++ cleanup 的 guest 代码）由 **06 的 T 路线翻译**并执行；
  - **异常对象销毁的 host 生命周期**由 **06 唯一 owner** 负责（包括 `___DestructExceptionObject` 钩子的语义与「清理恰一次」）；06 不得再另外调用 guest 的 `0x4F1290` 钩子作为第二套；
  - 07 的接口只保证：视图 code/info 正确（`0xE06D7363`）；选中/展开语义由 06 做；不把 SEH4 清理当 translator（`0x4F1290` 本身不调 translator）。
- **不重复析构/漏析构**：`SE_Exception` 对象在 06 的 host `GuestThrow` 生命周期内；`__finally`/正常 guest 清理由 06 的译后代码执行；异常对象析构由 06 的 host 生命周期唯一承担（A22）；07 释放 hardware block 的时机必须晚于所有读它的 filter/translator、早于/独立于 `SE_Exception` 复制（§3.4.1）。
- 若 11 用 host 等价物替换 `___DestructExceptionObject`，它只作为 06 的异常对象生命周期实现的一部分（06 唯一 owner），07 不再另采一套（A22）。

#### 3.5.7 未处理异常 / UEF

- 搜索返回 `Unhandled` 时，目标路径是 OS 未处理异常过滤器：`SetUnhandledExceptionFilter`（目标在 `0x503E03` 装 `__CxxUnhandledExceptionFilter`，另有 `0x4F101F`/`0x4F1522` 置 NULL）→ `UnhandledExceptionFilter`。07 的 unhandled 流程：
  1. 取/造 guest `_EXCEPTION_POINTERS`（硬件异常用本模块的 ER/CONTEXT block；C++ 用 06 的 C++ 视图 block）；
  2. 若 proc 级 UEF 为 guest 回调（`SetUnhandledExceptionFilter` shim 保存的 guest EA，10 实现），按 02 ABI 调它（guarded；它可能返回/终止）；
  3. 返回 `EXCEPTION_CONTINUE_SEARCH`/`EXCEPTION_EXECUTE_HANDLER` → 终止（写日志 + guest exception code；是否调 `TerminateProcess` 等价物/退出码见 FB-D7）；若返回 `CONTINUE_EXECUTION`（目标可能允许，`[待核]`）→ 若来源可继续则按 -1 处理，否则终止；
  4. 无 UEF 回调 → 默认终止。
- 目标 `__CxxUnhandledExceptionFilter` 只对 C++ 码 + magic 合规调 `terminate`；其它码返回 0。07 不重写它的语义：若 guest 代码被翻译/保留，则它作为普通 guest 回调由 UEF 入口调用；若 11 替换，则 11 提供等价。
- **Stage 0**：不调用 UEF（或 UEF shim 只做终止记录），直接退出（`cost-eh.md` §9.3 S0-3）。
- `___report_gsfailure`/`__call_reportfault`/`_abort`/`__invalid_parameter` 的路径：它们自己构造全局/局部 ER/CONTEXT 再调 `SetUnhandledExceptionFilter`/`UnhandledExceptionFilter`/`TerminateProcess`；07 提供 `UnhandledExceptionFilter` shim 的 guest 入口（若这些 guest 代码保留）与终止日志。**不是 translator 路径，也不是本模块的异常源**。
- **线程未处理**：逃出 guest 线程入口/handler 的 `GuestThrow`/`GuestHardwareException` → 07 的边界 catch → `guest_unhandled` → **终止整个进程**（Windows 默认；不是只杀线程）。工作线程 translator=NULL、无 handler 时因此终止，不会跨线程被主循环 catch。

### 3.6 各异常源的处置

| 源 | 目标路径（已核） | 完整集处置 | Stage 0 处置 |
|---|---|---|---|
| 硬件 AV（显式/宿主 trap） | 搜索：内层 SEH4 filter / C++ foreign → translator；`catch(SE_Exception)` | §3.5 搜索；ER code `0xC0000005`、info 读/写/执行 + fault EA；无 handler → UEF/终止 | 终止（3），不构造 guest 对象 |
| 非法指令、整数除零/溢出、单步/对齐 | 同上（代码面） | 显式 lowering（03）；码表 §3.4.2；无 handler 终止 | 同上 |
| `int 3`（`0x4EF312`） | 断点 `0x80000003`；目标无处理（Concurrency 防御 stub） | 显式 `raise_breakpoint`；搜索/终止 | 终止 |
| `RaiseException` 4 点 | 见 `seh-bridge.md` §1.4.1 | 一般 shim（通用 code/flags/nargs/args）；C++ 码交 06/08（§3.5.5）；FP 码走 FP 路径 | 终止桩 + 日志（不翻译） |
| `_CxxThrowException`（`0x4E8A6E`，374 call） | `RaiseException(0xE06D7363)` | **不由 07 管**：06 的 host throw（`GuestThrow`）；07 提供其 C++ 异常视图给 SEH4（§3.5.6） | 06 的 terminate 桩（S0-3） |
| FP 码（`__raise_exc_ex` 等） | `RaiseException` FP 码 → SEH4 `__XcptFilter`（启动/线程 frame）/ translator（C++ foreign） | **A17**：M1 默认下 `__except1/2`/`__raise_exc*` 不生成（若直接到达 → trap/terminate）；`__XcptFilter` 由 **11 T(full)+09 码表+06 调用**；07 只提供 `FaultRecord`/视图，不重复 disposition。若 11/09 选 M2/保留 guest 数学，则按 06 per-owner 表保留并走 07 的同一搜索；显式 FP 码 `raise_exception(fp_code)` 进同一搜索 | 终止（经 RaiseException 桩）；M1 下不生成 FP helper；`__except1/2` **不是 filter**、不误删/不误当 filter；直接到达按 09/11 的 route trap/terminate |
| GS 失败（`0xC0000409`） | `___report_gsfailure` → UEF/`TerminateProcess`，不走 SEH 链/translator | 保留 guest 序列（若翻译）或 11 替身；10 的 `SetUnhandledExceptionFilter`/`UnhandledExceptionFilter`/`TerminateProcess` shim；07 unhandled 入口 | 终止 + 日志（可经 guest 序列或直接近似） |
| `__call_reportfault`/`_abort`/`__invalid_parameter` | UEF/终止 | 同上；不实现完整 UEF 时按 FB-D7 终止 + 偏差登记 | 终止 |
| 栈溢出/guard | 目标无 `_resetstkoflw`；可能 SEH/UEF | 捕获/诊断 + 终止（不恢复；§3.3.5）；`__XcptFilter` 是否处理 StackOverflow 待核 | 终止 |
| `RtlUnwind` | guest C++ EH 原语，非源 | **不实现**；若未替换的 guest 代码调用 → `unimplemented` 响亮失败 | 同（若走到） |
| CLR 码 | 被 foreign 搜索排除 | 不解释；无 handler 终止 | 终止 |

**FP 归属提醒**：默认 fenv（x87→double、控制字屏蔽）下，硬件 FP trap 不会自然产生目标 FP 码；目标 FP 码来自 CRT 数学 helper 的显式 `RaiseException`/`__XcptFilter`（`fp-persistent.md` §1.5）。**A17**：09 的 **M1 为默认**（数学/转换入口替换/转发 host）；`__XcptFilter` 唯一 owner = 11 T(full)+09 `FpExceptionMap`+06 调用；`___set_fpsr_sse2` 由 11/09 的 route 决定（M1 下替换/不生成，06 per-owner 表登记其消失），07 只提供 record/视图，不重复 disposition。若 11/09 选择 M2/保留 guest 数学，则相关 helper 按 06 per-owner 表保留。07 不把宿主的 `SIGFPE`/FP 异常映射成 guest FP 码（否则会错）；若 11 用 host libm 替换，FP 异常码/`_matherr`/信号路径消失，需在偏差表写明。

### 3.7 per-thread 状态、translator、PTD、线程生命周期

#### 3.7.1 `ThreadExceptionState`（per-thread 宿主对象，放在 05 `GuestThreadCtx::fault_state*` 槽；与每 guest 线程 1:1）

```cpp
struct ThreadExceptionState {
  // A9：本体在 05 提供的 per-thread fault_state 槽；05 只初始化/退出，不解释字段
  uint32_t ptd_ea;                 // guest PTD handle（若无 PTD = 0）；经 11 的 PTD accessor 取得，不归 07/05
  uint32_t translator;             // 仅 B 回退时使用；A 下规范位置是 guest PTD+0x80（11 已选 A）
  // 异常块池 / 搜索状态（POD/索引）
  GuestExceptionBlock blocks[N];   // 或 host 侧索引，guest 地址由 04 给
  uint8_t  block_used;
  SearchFrame search_stack[8];     // 嵌套搜索深度（只存索引/句柄）
  HostTrapRecord pending_trap;     // trap handler 写、trampoline 读
  // 给 06/08 的异常生命周期字段（A9：规范 PTD 字段经 11 accessor；此处只作缓存/句柄，不双轨）
  uint32_t current_exception_record; // 对应 PTD +0x88（经 11 accessor 访问）
  uint32_t current_context;          // +0x8c
  uint32_t uncaught_count;           // +0x90
  uint32_t exception_spec;           // +0x94
  uint32_t pending_destroy_chain;    // +0x98
  uint32_t rethrow_flag;             // +0x20c
  bool     in_guest_execution;       // 供宿主/guest 分类与边界（不作为 guest 语义）
};
```

- **槽位/所有权（A9）**：05 的 `GuestThreadCtx` 提供明确的 `eh_state*`/`fault_state*` 槽（或稳定 `module_state` 索引）；**07 把 `ThreadExceptionState` 放在 `fault_state*` 槽**，由 05 初始化/退出；06 的状态在 `eh_state*`。07 不是独立的 host `thread_local` 全局，也不把 `fault_state` 归 05 解释。05 不分配/不写 PTD（PTD 是 guest 对象、归 11/guest CRT）。
- **PTD（A9）**：`ptd_ea` 通过 **11 的 accessor** 取得；**不**从 01/05 索取 PTD。PTD 的分配/初始化/释放/FLS 回调由 11/guest CRT 负责；07 不主动创建 PTD。
- **翻译器存储（FB-D4/11 已选 A）**：`get_translator`/`set_translator` 是唯一访问器；A 下读/写 guest PTD `+0x80` 经 11 的 PTD accessor（`_set_se_translator` 为 T；guest 代码写、07 读同一位置；若 11 把 `_set_se_translator` shim 化则 shim 经 accessor 写并返回旧值）。线程无 PTD：返回 0，**不**懒分配（目标 `FindHandlerForForeignException` 会 `__getptd` 懒分配 PTD → 显式偏差：不因 foreign 搜索创建 PTD；仅影响 guest 堆/FLS 观察，不改变 translator=NULL 的结果；运行期核）。**仅当 11 改选 B** 时 `ThreadExceptionState.translator`（host 字段）成为规范位置。**07 的搜索只调 `get_translator`**。
- **PTD `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`**：06/08 对这些 guest PTD 字段的读写**通过 11 的 PTD accessor**（A9）；07 不为它们另建一套规范存储。`+0x20C` 语义未定（`__InternalCxxFrameHandler` 读，`ExFilterRethrow` 写）→ `[待核]`。
- **translator 安装/复位**：main loop `0x4122CE`/`0x41389C` 是 guest 代码；07 不需要 hook。07 测试要验证：进入 main loop 后 `get_translator()==0x4539B0`（A）；退出复位为 0；worker 新线程为 0；`_set_se_translator` 返回旧值。
- **异常块池**：与 `ThreadExceptionState` 同生命周期；线程退出时归还/释放 guest 区（由 05 的槽生命周期 + 11 的 PTD/FLS 释放顺序决定；见下）。

#### 3.7.2 线程入口/退出与回调

- **每 guest 线程 1:1 host 线程**（真线程，05）；线程入口 wrapper（05）：
  1. 建立 guest TEB 数据对象/TLS/FLS（若 guest CRT 保留）与 `ThreadExceptionState`（放在 05 `fault_state*` 槽；默认 translator 0、无 pending trap、无异常块占用）；05 负责槽生命周期（A9）；
  2. 切到 guest 栈（若 05 采用）并在**同栈**执行 guest 入口；入口处有边界 catch（§3.3.5）；
  3. 线程正常返回/`ExitThread`/`_endthreadex`：先执行 guest FLS 回调（`_freefls`）/`__freeptd`（若保留；05/11 提供），期间异常状态仍有效；再释放异常块/状态；任何未捕获 guest 异常 → `guest_unhandled`（终止进程），不跨线程传播。
- **raw 线程**（DirectSound `0x4B5FE4`、WinMM fptc `0x4D5E40`；**DShow `0x40261A` 仅在 10 的 DShow shim 调 `IAsyncReader::Request` 时存在，当前不支持/不在验收范围**——review-a L3）：创建时无 guest PTD；`translator=0`；不继承主线程。若运行期调用到 guest CRT 需要 PTD，按 11/guest CRT 的懒分配；**07 不主动创建 PTD**（偏差见上）。WinMM 回调依赖 05 的回调栈；回调 wrapper 必须建/复用该线程的 `ThreadExceptionState`（放在 05 的 `fault_state` 槽；默认 translator 0），并把调用包在边界 catch 内：guest 回调无 handler/translator，异常 → UEF/终止，不返回宿主线程上层。DirectSound feeder 同样；其正常路径不应依赖异常状态。
- **`_threadstartex` 不复制 `+0x80`**：若 `__beginthreadex`/`_threadstartex` 被翻译，字段复制行为保持（07 不复制）；若被替换，11 的等价物同样不继承 translator。
- **`exception_ptr` 跨线程**：guest `__ExceptionPtr` 是 guest 堆 0x54 对象（`rtti-exception.md` §1.4），构造后不依赖原线程 PTD；07 的 `current_exception_record/context/uncaught` 只是**构造来源**；08 负责对象 copy/转移/析构和类型匹配。跨线程转移不要求先在目标线程安装 translator；也不把 `SE_Exception` 对象变成跨线程共享句柄（按 guest C++ 语义）。启动期 `_InitBadAllocException` 无条件，但**不读 PTD**、成功不抛（`rtti-exception.md` §1.4）→ 07 不因启动而初始化异常状态之外的字段；Stage 0 按 `cost-eh` S0-5 保留或 stub。
- **`std::current_exception`**：仅 PPL/WMV/MP4 条件路径（`T_Command` play-movie 仅非 MPG 进入；本安装 MPG 正常路径不进入），但启动对象模型无条件；07 提供字段/句柄，08 决定是否替换/保留。
- **线程退出清理**：不允许在宿主 `thread_local` 析构里跑 guest FLS 回调（需要 guest 上下文/栈）；05/11 在退出钩子中先跑 guest FLS 回调，再销毁宿主状态。若回调中发生未处理异常 → `guest_unhandled`（终止），不静默丢回调。

#### 3.7.3 主线程安装/复位与 `/EHa`

- 目标业务相关函数 `FuncInfo EHFlags=0`（`sub_412290` `0x5447B4`、`sub_429460` `0x544D80`、`_WinMain` `0x54AB0C`）；`EHFlags&1` 的 182 个帧不触发 translator（`seh-bridge.md` §1.3.2）。`/EHa` 是**推断**（未从 PE 读编译参数）；完整集按 06 的 `foreign_eligible` 处理，不因推断 `/EHa` 而省略 `EHFlags` 判定。
- 主循环装了 translator 并不意味着所有 frame 都会调 translator：`EHFlags&1` 跳过；C++ 码/CLR 码跳过；内层 SEH4 filter 可能先接走（§3.5）。
- 主线程的 `catch(SE_Exception)`（`0x413628` 等）不跨线程；worker 的 `catch` 不会接主线程异常（C++ 标准/Win32 SEH 都是线程内）。

### 3.8 Stage 0 的运行期设计

- **模式**：`FaultPolicy::Stage0_Terminate`（构建期/运行期显式；是 12 `Mode` 的投影，FB-D5）。初始化时**不**创建异常块池、**不**初始化 translator/异常字段、**不**安装 frame 描述符搜索；`fault_bridge_raise` 在 Stage 0 等价于 `terminate_guest_fault(const FaultRecord&)`。**A19**：Stage 0 默认可用 trap/terminate，显式检查可关闭；完整集默认开启显式检查（04/12 Mode）。
- **宿主 fault 捕获**（两端）：与完整集共用 `HostFaultCapture` 脚手架（同一分类/PC 表可选），但 handler/封装只做：
  - 判定 guest/host（§3.3.1；若没有 PC 表，至少按地址区域 + 「当前是否在 guest 代码」粗分类，日志说明精度）；`FaultRecord` 与完整集同一类型（A2），只填 Stage 0 所需的分类字段；
  - 固定字段日志（见 §6.2）：`mode=stage0 origin=... code=... host_pc=... fault_ea=... guest_ea?=... thread=...`；
  - 安全终止：`_exit(3/4)`（POSIX）/`TerminateProcess`（Windows）；不 unwinding、不跑 guest/宿主析构、不分配；两端的输出通道用信号安全写入。`FaultRecord` 走 04 的 `FaultSink`（`void(*)(const FaultRecord&)`，由 07 安装，A2）到本终止路径。**A28**：运行码 2 属于 01 的启动/pin/配置失败，不由 07 的 fault 终止路径产生（07 的合同包含其归属，不与之冲突）。
- **安全终止的硬要求**：不构造任何 guest 对象（ER/CONTEXT/SE_Exception）；不调用 translator/filter；不访问未验证的 guest 页做格式化（日志只读已提交/宿主安全区域）；栈溢出/altstack 场景下也要能写日志；递归 fault 保护（`in_fault_handler` per-thread，重入则静默 `_exit`，避免无限嵌套）。
- **guest throw**：**不在本模块**——06 的 `__CxxThrowException` 终止桩（`cost-eh.md` §9.3 S0-3）；**A2**：06 的 Stage 0 terminate 使用同一 `FaultRecord` 或 07 的 `terminate_guest_fault`。07 保证「显式 `RaiseException` shim / FP helper 的 RaiseException 出口 / GS/abort/UEF 终止」都与 06 的 terminate 走**同一个终止合同**（同日志格式、同退出码策略 2/3/4 见 FB-D7）。正常退出 `Command_Exit_Exception`：06/用户决定（S0-6）；07 不参与，但 Stage 0 文档必须写清其后果（若 06 选择 abort，退出时会 abort，见 `cost-eh.md` §9.2）。
- **`_set_se_translator`/`_set_new_handler` 安装**：正常路径会执行；Stage 0 可保留 guest 函数（写 guest PTD，不做桥）或 no-op shim（返回旧值）；**不**初始化 translator 桥，也不调用 translator；`+0x80` 可写但**无消费者**（review-b §5-5）。
- **SEH4**：Stage 0 不需要 filter/scope/handler 语义（06 保留正常帧/清理，丢弃 filter/scope）；07 的 SEH4 接缝不启用。
- **Stage 0 的 state 接口**：**A5**：Stage 0 可按模式不生成 `state_thunk`（类型/接口保留）；不得用 exact CONTEXT 作 Stage 0 前提。完整集才要求精确（§3.4.3）。
- **从 Stage 0 切到完整集**：不是在运行期切语义；应重新构建/配置（全新 `Mode`/`FaultPolicy` 构建）。Stage 0 的宿主捕获脚手架可继续使用，但完整集需要重新实现 P2/P3 的 ER/CONTEXT/转译器状态，不能把 Stage 0 当预付款（`cost-eh.md` §9.6）。Stage 0 的偏差必须在文档里列明（所有 guest 硬件 fault/throw 终止、错误恢复不复现、SEH4 filter 不复现、FP/UEF/translator 不复现等）。

### 3.9 宿主异常与 guest 异常的隔离

- **guest 异常族**（07 的 `GuestHardwareException`/06 的 `GuestThrow`/`SE_Exception`）只能被 06 的 guest catch/landing pad 和 07 的边界 catch 识别；**host 内部异常**（宿主 `std::bad_alloc`、宿主容器/库错误、shim bug）必须被 shim 边界/宿主运行时捕获并转为宿主 fatal（退出码 4），不能被 guest `catch(...)` 接住（`cost-fault-bridge.md` §2.5；prototype §7.1#9）。
- **shim 边界合同（10；A25）**：**完整集同线程可传播 guest 异常的 shim 帧**必须可展开、不得 `noexcept`、不得 `catch(...)` 吞掉 guest 异常——它们位于 guest 异常传播路径上，由 host unwinder 展开；只有**不位于 guest 异常传播路径**的 shim 帧才可 `noexcept`/边界 catch（05 的 `noexcept` 措辞按此限定）。**异线程/线程入口/FLS 回调边界**：guest 异常不得跨线程/跨手动栈切换；这些边界 catch 后按 UEF/终止（`guest_unhandled`），不返回宿主线程上层。**Stage 0**：一律 terminate（不建异常桥）。shim 入口的宿主异常仍按宿主 fatal 处理（不穿透 guest 栈）；10 的 `ShimBoundary` 与 06/07 使用同一规则。
- **07 的边界 catch**（线程入口/回调/栈切换）只捕获 guest 异常族；host 异常让它走宿主 fatal（不当作 guest 异常处理）。`guest_unhandled` 只处理 guest 异常族；宿主异常不调 guest UEF 回调。
- **`catch(...)` 翻译**：06 的 `/EHa` catch-all 对 foreign 的匹配由描述符/06 决定；07 的搜索返回 `Selected` 后交 06 的 exact handler throw，不让宿主 `catch(...)`（宿主平台行为不同，MSVC `/EHa` vs Itanium 无 SEH）决定 guest 语义（`eh-patterns.md` §1.5）。
- **宿主 C++ EH 开关/ABI**：生成代码必须由宿主编译器带展开信息（计划 §1.8）；win64 用 MSVC 兼容 EH 表、macOS 用 Itanium/libc++abi（06 负责）；07 的合成调用/转移只依赖宿主展开信息存在，不依赖哪套 ABI；不得把 host `type_info`/`CONTEXT`/`_set_se_translator` 当 guest 语义。

---

## 4. 数据模型与跨模块接口

### 4.1 07 拥有的数据模型（定义/语义）

```cpp
// ---- 构建期/生成期表（由 03/06 填，07 读）----
// A1/P1：GuestFrameDesc/GuestFrameNode/GuestScopeDesc 归 06；07 只引用/别名 06 的定义（不重复字段）。
// canonical call_filter（06 拥有）：int (*call_filter)(void* frame_ctx, uint16_t rec,
//   uint32_t ep_ea, uint32_t establisher_ea)，rec = GuestScopeDesc 的 scope record 索引。
// A1/B3：搜索 canonical 公共名 = guest_dispatch_search(view)（见 §4.2；内部别名 search）。

// A5/P5：FaultSiteId（03 fault_sites 索引 = 04 Site.site_id 的同值域；与 03 FaultSiteDesc 对齐）
//          StateThunkId（03 StateThunkDesc.id；0 = 无 thunk）。
using FaultSiteId = uint32_t;
using StateThunkId = uint32_t;

struct FaultSiteDesc {       // 03 提供；07 消费（字段按 03 §4.1）
  // FaultSiteId site_id 不单独存：= 本项在 03 fault_sites 的索引（与 04 Site.site_id 同值）
  uint32_t guest_instr_ea;   // 逐指令 guest EA
  uint8_t  op_kind;          // Memory / Divide / Int3 / Illegal / FpRaise ...
  uint8_t  access;           // read/write/execute/unknown（memory 时）
  uint8_t  access_size;
  uint8_t  state_fields;     // bitmask: 哪些 GuestStateSnapshot 字段有精确值
  StateThunkId state_thunk_id; // 0 = 无（近似/Unknown）
};

struct GuestStateSnapshot {   // 由 03 的 state_thunk 填；与 CONTEXT 15 字段对应
  uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
  uint32_t eip, eflags;
  uint32_t cs, ds, es, fs, gs, ss;
  uint32_t valid_mask;        // 位图；Unknown 字段填 0
};
// P5/A5：03 提供调度器 void state_thunk(FaultSiteId site_id, GuestStateSnapshot* out)
// （只由 07 在正常 C++ 上下文调用；不得在信号/VEH handler 内）。
// 07 按 FaultSiteDesc.state_thunk_id != 0 判定存在，再用 site_id 调该调度器；
// FaultSiteId → StateThunkId 的映射由 03 的 FaultSiteDesc.state_thunk_id / StateThunkDesc.id 给出
// （0 = 无；Stage0 可不生成实体但保留类型/接口）；07 不再只保留 state_thunk_id 而无调度器。

// ---- 运行期宿主对象（07 拥有；错误/生命周期）----
enum class FaultOrigin : uint8_t { ExplicitCheck, ExplicitLowering, HostTrap, GuestRaise, GuestBreakpoint, FpRaise };
// A2/P3：04 的页/访问分类改名为 FaultAccessClass；04 拥有 Site/FaultSiteInfo/FaultClassification，
// 07 不重复定义这些字段；07 的 FaultRecord 嵌入 04 的分类子结构（由 classifyHostFault 填）。
// 07 保留高层 FaultClass {Guest,Host,StackGuard,Unknown}（不再是 04 的页/访问分类名）。
enum class FaultClass : uint8_t { Guest, Host, StackGuard, Unknown };
enum class FieldQuality : uint8_t { Exact, Derived, Unknown };

// 04 定义（07 只引用，不在这里定义字段）：
//   enum class FaultAccessClass { Ok, NullPage, SystemWindow, NotCommitted, Guard, NoAccess,
//                                 Protection, MisalignedAtomic, HostOutsideArena };  // 04 页/访问分类
//   struct Site { guest_instr_ea, site_id, access, access_size };
//   struct FaultSiteInfo { Site site; ... };        // 04 定义；含 Site
//   struct FaultClassification { FaultAccessClass cls; FaultOrigin origin; Site site;
//                                RegionKind region; };  // 04 定义；FaultOrigin 引 07 的 enum
// 07 的 FaultRecord 嵌入上述 04 类型；双方用同一字段定义，不再有第二个同名 FaultClass/FaultInfo/Site。

struct FaultRecord {          // A2：运行时唯一记录；宿主 POD（诊断 + 构造输入）；不写进 guest
  uint32_t code;
  uint32_t flags;
  uint32_t guest_instr_ea;    // ER.ExceptionAddress
  uint32_t fault_guest_ea;
  uint32_t number_parameters;
  uint32_t exception_information[15];
  FaultClass            fault_class;      // 07 高层分类（Guest/Host/StackGuard/Unknown）
  FaultClassification   classification;   // 04 类型：FaultAccessClass/origin/Site/region（嵌入）
  FaultSiteInfo         site;             // 04 类型：含 Site（嵌入，与 classification 同一字段定义）
  uint32_t host_pc;           // 仅诊断
  uint8_t  context_quality;   // 汇总质量（诊断）
  uint32_t thread_id;         // 诊断/线程归属（可选）
};

// A2：04 的唯一 sink（全局；07 安装；04 不构造 ER/CONTEXT/translator）
using FaultSink = void (*)(const FaultRecord&);
// 07 安装 setFaultSink(&on_fault_record)（启动完成、guest 执行前，一次性）；on_fault_record：
//   - 显式检查/Stage 0：读 record.fault_class 与 record.classification.origin 走 terminate_guest_fault / guest_dispatch_search；
//   - 不得在信号/trap handler 内调用（handler 只写 per-thread POD，见 §3.3）；
//   - 安装/清理由 07 的启动/收口负责；04 只存这个函数指针（进程级一个；线程安全：读不变）。

struct GuestExceptionBlockHandle { uint32_t er_ea, ctx_ea, ep_ea; }; // guest arena 地址

struct GuestExceptionView {   // 给 06 的 filter/handler / translator 搜索
  uint32_t code;
  uint32_t flags;
  GuestExceptionBlockHandle block;   // 硬件异常必填；C++ 视图由 06/08 提供
  FaultOrigin origin;
  uint32_t guest_instr_ea;
  FaultRecord record;         // 诊断副本
};

// ---- 搜索/分派结果 ----
enum class SearchOutcome : uint8_t { Unhandled, Selected, ContinueExecution };
struct SelectedHandler { uint32_t handler_id; uint32_t frame_id; }; // 06 定义的 id
struct DispatchResult { SearchOutcome outcome; SelectedHandler selected; };

// ---- 07 对外/对 06 的入口 ----
// 构造 guest ER/CONTEXT/EP 并填（正常上下文；block 来自池）
GuestExceptionBlockHandle make_guest_exception_block(const FaultRecord&);
void release_guest_exception_block(GuestExceptionBlockHandle);
// 显式 raise（RaiseException shim / FP / int3 也经此）
[[noreturn]] void fault_bridge_raise(FaultRecord);          // 若有返回：CONTINUE 由特定接口表示
// A1/B3：搜索（正常上下文；可能调 translator/filter，可能返回 ContinueExecution/选中）
//   canonical 公共名 = guest_dispatch_search(view)（06/08/11/12 都调用这个名字）；
//   search(view) 只是内部别名/简写。
//   ！06 提供 GuestFrameDesc/GuestFrameNode + throw_selected；06 的 raise_foreign 不再作为入口。
DispatchResult guest_dispatch_search(const GuestExceptionView& view);
inline DispatchResult search(const GuestExceptionView& v) { return guest_dispatch_search(v); } // alias
// A7/B4：trap/fault API 统一归 07；03/09/11 的 guest_trap/kTrap*/guest_terminate 是生成期/helper 包装：
enum class TrapKind : uint8_t { AbiMiss, JumpTableMiss, Breakpoint, Illegal, DivZero, DivOverflow, FpMathError, FpConversion, Other };
// B4：10 的非搜索终止入口 —— guest_trap(TrapKind::Other, ea, site_id) 与 guest_terminate(record, why) 可直接调用：
//   guest_trap：非搜索 trap/终止（不进入 guest_dispatch_search）；内部构造 FaultRecord 并转 terminate；
//   guest_terminate：显式终止（等价 terminate_guest_fault）；两者都带日志/退出码合同（2/3/4，FB-D7）。
[[noreturn]] void guest_trap(TrapKind kind, uint32_t guest_ea, uint32_t site_id); // 10 可用；wraps fault_bridge_raise/terminate
[[noreturn]] void guest_terminate(const FaultRecord& record, const char* why);    // 10 可用；== terminate_guest_fault
// translator 状态访问器（A：guest PTD+0x80 经 11 accessor；B 回退 host 字段）
uint32_t get_translator(ThreadExceptionState&);
uint32_t set_translator(ThreadExceptionState&, uint32_t new_ea); // 返回旧值
// stage 0 统一终止（A2：06 的 Stage 0 terminate 也走同一 FaultRecord/入口）
[[noreturn]] void terminate_guest_fault(const FaultRecord&, const char* why);
// A32：06 定义 raise_cxx_from_record(g32 record_ea, ...)；默认 N 不提供。
//   07 的 RaiseException(0xE06D7363) 分支只引用该入口：06 报告 N/不可用 → 响亮失败（07 gate）。

// P5/A19：FaultPolicy 是 12 Mode 的投影（不另建第二套 mode）；与 04/12 的 Mode/CheckPolicy 同投影：
enum class FaultPolicy : uint8_t { Stage0_Terminate, Full };
//   12 Mode::Stage0 -> FaultPolicy::Stage0_Terminate；默认 CheckPolicy::Unchecked（可显式 Checked）
//   12 Mode::Full   -> FaultPolicy::Full；            默认 CheckPolicy::Checked
//   CheckPolicy::Auto 由 Mode 派生；Stage0 的检查可关（A19）；04 的 checked/unchecked helper 按 CheckPolicy。
//   FaultPolicy 只控制 07 的“终止 vs 完整桥”；不得运行期切换语义。
```

**P5/A19：`FaultPolicy`（07 定义）与 12 `Mode` / `CheckPolicy` 的投影**

| 12 `Mode` | 12 `CheckPolicy`（Auto 解析） | 07 `FaultPolicy` | 04/03 helper 选择 |
|---|---|---|---|
| `Stage0` | `Unchecked`（默认；可显式 `Checked`） | `Stage0_Terminate` | 默认 unchecked/trap+terminate；显式 Checked 才启用检查 |
| `Full` | `Checked`（默认） | `Full` | checked helper + 03 站点（A19）；trap 兜底 |

- `CheckPolicy::Auto` 由 `Mode` 派生；`FaultPolicy` 只控制 07 的「终止 vs 完整桥」，不是第二套 mode；三者（12 `Mode`/`CheckPolicy`、04 helper 选择、07 `FaultPolicy`）必须同投影（12 构建门会检查）。
- 04 的页/访问分类为 `FaultAccessClass`；04 定义 `FaultClassification`/`FaultSiteInfo`（含 `Site`）并由 07 `FaultRecord` 嵌入；07 的 `FaultClass {Guest,Host,StackGuard,Unknown}` 是高层分类，二者不混用。

### 4.2 07 提供给其他模块的接口

| 接口 | 提供者 | 消费者 | 语义/约束 |
|---|---|---|---|
| `FaultRecord` / `GuestExceptionView` / `FaultSink` | 07（唯一运行时记录；A2/P3） | 04/06/08/10 | `FaultClass` 归 07（`{Guest,Host,StackGuard,Unknown}`）；04 的页/访问分类为 `FaultAccessClass`，04 定义 `FaultClassification`/`FaultSiteInfo`（含 `Site`）并由 07 `FaultRecord` **嵌入**（不重复定义）；04 的 `FaultSink=void(*)(const FaultRecord&)` 由 07 安装；06/08/10 引用 07 类型，不再定义自有 `FaultInfo`/`ForeignRecord` |
| `make_guest_exception_block` / `release` / guest 视图 | 07 | 06/11 | 块在 guest arena；搜索/filter/translator 期间有效；生命周期由异常对象持有；嵌套用池 |
| `get_translator/set_translator` | 07（A：经 11 accessor 读写 guest PTD+0x80；B 回退 host 字段） | 06/11/08 | 默认 0；per-thread；返回旧值；worker 不继承（11 已选 A） |
| **`guest_dispatch_search(view)`**（canonical；A1/B3） | 07（驱动）+ 06 的 `GuestFrameDesc`/`GuestFrameNode`（06 唯一 owner） | 06/08/11/12/故障来源 | 搜索先于展开；返回 Unhandled/Selected/Continue；translator 调用于 C++ foreign 点；06 以 `throw_selected` 进入 host 展开，不再以 `raise_foreign` 替代。**06/08/11/12 调用此名**；`search(view)` 只是内部别名。`call_filter` 为 4 参 canonical（`rec` 是 `GuestScopeDesc` 索引） |
| `guest_trap` / `guest_terminate`（B4；10 的非搜索终止入口） | 07 | 10/03/09/11 | `guest_trap(TrapKind kind, uint32_t guest_ea, uint32_t site_id)`：**不进入搜索**，构造 `FaultRecord` 后转 `terminate_guest_fault`（10 可用 `TrapKind::Other`）；`guest_terminate(const FaultRecord&, const char*)`：显式终止，等价 `terminate_guest_fault`；均遵守 2/3/4 日志/退出码合同（FB-D7）。**不再说“非搜索终止入口待确认”** |
| `fault_bridge_raise` / `raise_exception` shim 入口 | 07 + 10 | 03/10/11/FP helper | 正常上下文；构造 ER；来源 `GuestRaise`/`ExplicitCheck`/`ExplicitLowering`/`FpRaise`/`HostTrap`；A7：03/09/11 的 `guest_trap`/`guest_terminate` 映射到 07 |
| `terminate_guest_fault` / `guest_unhandled` / `guest_terminate` | 07 | 06/05/10 | 同日志/退出码（2/3/4，FB-D7）；Stage 0 与完整共用；A2：06 的 Stage 0 terminate 使用同一 `FaultRecord`/入口；不构造 guest 对象（Stage 0） |
| `FaultPolicy`（P5/A19） | 07（12 `Mode` 的投影） | 04/03/05/12 | `{Stage0_Terminate, Full}`；12 `Mode::Stage0`→`Stage0_Terminate`（默认 `CheckPolicy::Unchecked`，可显式 Checked）、`Mode::Full`→`Full`（默认 `CheckPolicy::Checked`）；04 的 checked/unchecked helper 按 `CheckPolicy`；三者同投影，不做运行期切换 |
| 线程状态初始化/退出钩子 | 05（槽 `eh_state*`/`fault_state*`）；07 提供 `ThreadExceptionState` 字段 | 05/06/07/10 | 07 的 state 在 05 `fault_state*` 槽（A9）；05 初始化/退出；清 guest FLS 回调之后；不跨线程传播异常 |
| host fault 捕获 API（平台内部） | 07 | 05/12/10 | 只安装/分类/记录；不暴露 guest 可见 Win32；`guest/host` 分类见 §3.3.1 |
| `raise_cxx_from_record`（A32） | 06（定义/默认 N 不提供） | 07/08/11 | 07 的 `RaiseException(0xE06D7363)` 引用同一入口；06 报 N 则 07 显式 gate/响亮失败 |

### 4.3 07 对 06 的接口（A1/A2/A22/A32 已冻结；剩余实现细节待确认）

1. **`GuestThrow`/异常对象模型**（06/08）：类型描述符 handle、异常对象 handle/size、ThrowInfo/CatchableType、catch 匹配、对象 copy/dtor；`SE_Exception` 0x33C 的 arena 绑定/生命周期；host throw 类型与 guest catch 的映射。**A2**：06 不再定义自有 `FaultInfo`/`ForeignRecord`（删除或只作 07 类型的别名）；引用 07 的 `FaultRecord`/`GuestExceptionView`；Stage 0 terminate 使用 07 的 `FaultRecord` 或 `terminate_guest_fault`。
2. **C++ frame 描述符（A1/P1）**：06 生成/登记 `GuestScopeDesc`/`GuestFrameDesc`/`GuestFrameNode`（06 唯一 owner；07 只引用/别名，不重复定义字段）；字段按 06 §4.2：`func_ea`、`EHFlags`/magic/active-try 的 `foreign_eligible`、是否 `/EHa` catch-all foreign 可接、SEH4 的 scope records（`scopes`/`scope_count`）、canonical **4 参** `call_filter(frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`（`rec` 为 `GuestScopeDesc` 索引，不是结构体）、`throw_selected(handler_id, view)`；在目标会注册 EH 的 frame 上 push/pop node（RAII）。**06 的 `raise_foreign` 不再作为入口**（删除/内部别名）；搜索由 07 的 `guest_dispatch_search(view)` 驱动。
3. **SEH4 描述**：scope record 顺序、filter 0 跳过、filter thunk（把 guest filter 调成 host 可调、按需要准备 EBP/establisher frame、返回 disposition）、handler 选择/转移。**A22**：`__finally`/正常 guest 清理由 06 T 路线翻译并执行；异常对象析构的 host 生命周期由 06 唯一 owner（`___DestructExceptionObject` 钩子）承担；07 不再另采一套。
4. **搜索/展开的分工（A1/B3）**：**唯一模型**是「07 `guest_dispatch_search(view)` → 选中后 06 `throw_selected` 进入 host 展开」；07 不提供替代的「仅靠 host unwinder 自然展开」路径，06 不得以 `raise_foreign` 替代。07 提供 canonical `guest_dispatch_search(view)`/`GuestExceptionView`（`search` 为内部别名）；06 按 A1 生成/登记 `GuestFrameDesc`/`GuestFrameNode` 并提供 `throw_selected`（不再有第二套搜索实现）；06/08/11/12 调用 `guest_dispatch_search(view)`。
5. **C++ 异常视图**：对 `GuestThrow`（含 `SE_Exception`）提供 code `0xE06D7363`、`ExceptionInformation`（magic/pObject/pThrowInfo）、guest ER/EP 句柄给 SEH4 filter。**A32**：06 在 §4.3 定义 `raise_cxx_from_record(g32 record_ea, ...)` 的接口/所有权；**默认 N 不提供**（若 `current_exception` G/H 默认 N）；07 的 `RaiseException(0xE06D7363)` 分支引用同一入口并显式 gate，不留“若提供”悬空。
6. **`__CxxThrowException` 替换**：06 接管；07 只保证 translator 的 guest throw 走 06 host throw。
7. **Stage 0（A2）**：06 的 throw/硬件 throw 终止桩使用同一 `FaultRecord` / `terminate_guest_fault` / 终止合同（2/3/4，FB-D7）。
8. **06 的异常生命周期与 07 的 view**：06 提供 `cpp_exception_view()`（或等价）把 `GuestThrow` 映成 07 的 `GuestExceptionView`；08 引用同一 `GuestExceptionView`（A1/A2），不是 06 的 `ForeignRecord`。

### 4.4 07 对 05 的接口（A3/A9/A25 已冻结；实现细节待确认）

- host 栈在 arena 的布局、每线程栈边界/guard、`__chkstk` 行为、栈溢出分类接口（05 告诉 07 哪些地址是 stack guard / 栈界）；
- 线程入口 wrapper（05 建 `GuestThreadCtx`/guest 栈/TEB 数据对象、TLS/FLS、切栈）与线程退出钩子（guest FLS 回调顺序、槽销毁）；每 guest 线程 1:1 host 线程。**A3**：05 **不提供 guest FS/GS 基址**；`fs:0` 由 03/06 作为已识别/改写形态处理（Stage0 丢弃、完整集走 06/07 宿主描述符链）；若生成期发现其它 guest 段访问 → 03 生成期响亮 abort；05 不把 host GS 当 guest FS；
- **A9**：05 的 `GuestThreadCtx` 提供 `eh_state*`、`fault_state*` 槽（或稳定 `module_state` 索引）；06 放 `EhThreadState`、07 放 `ThreadExceptionState`；05 初始化/退出、不解释字段、不建/不写 PTD；**PTD 的 `ptd_ea` 由 07 经 11 accessor 取得**（05 只提供 PEB handle/上下文，不建 PEB；PEB 归 01）；
- 回调（WinMM/DirectSound；DShow 异步 pin 仅 10 的 DShow shim 调 `IAsyncReader::Request` 时存在，当前不支持/不在验收范围）的栈与上下文切换点：每个「宿主→guest」入口必须能放边界 catch；若 05 切栈，异常不得跨 switch（§3.3.5）；
- guest **FP/SP/BP** 的表示（guest ESP/EBP 是否可从 host SP/FP 派生；site 精确值交给 03）；**guest 段选择子常量由 01 的 `GuestEnvProfile` 定义并消费（A3）**，05 不提供；
- 跨 switch 异常的负面对照（macOS 已证；win64 W11）；05 的 shim 帧 `noexcept` 仅限不位于 guest 异常传播路径的帧（A25）。

### 4.5 07 对 03 的接口（A5 已冻结；实现/P0 待确认）

- **A5/P5 已冻结**：03 提供 **`FaultSiteDesc`/`GuestStateSnapshot`/`StateThunkDesc`/`state_thunk`**（字段按 §4.1/03 §4.1：`FaultSiteId site_id`、`guest_instr_ea`、操作/访问方向/大小、`state_fields` bitmask、`StateThunkId state_thunk_id`、host PC→guest EA 表）；**07 消费**；**Stage 0 可按模式不生成 state thunk**（类型/接口保留），完整集要求精确 CONTEXT。
- **P5：03 提供调度器 `void state_thunk(FaultSiteId site_id, GuestStateSnapshot* out)`**；07 按 `FaultSiteDesc.state_thunk_id != 0` 判定存在，再用 `site_id` 调用该调度器（`FaultSiteId` = `03 fault_sites` 索引 = `04 Site.site_id`；`StateThunkId` = `03 StateThunkDesc.id`；映射由 `FaultSiteDesc.state_thunk_id` 给出，0=无）；`state_thunk` 只在正常 C++ 上下文调用（不得在信号 handler 内），由 03 负责按 `state_fields` 填 `GuestStateSnapshot`；**07 不再只保留 `state_thunk_id` 而无调度器**。
- 所有可能 fault 的 guest 操作都经过显式 helper 或显式 lowering（A19：完整集默认开启显式检查；Mode 由 04/12 驱动）；非访存 trap 的 lowering（整数除零/溢出、`int3`、非法指令、FP 显式源）与栈溢出/site landing pad（若选 T-C）；
- `state_thunk` 在故障点恢复架构 GPR/EFLAGS/guest SP/FP（精确 CONTEXT 的前提）；能/不能的字段用 `state_fields` bitmask/质量标签声明；
- **host PC → guest EA/代码范围表**由 03 的生成物提供（07 消费、12 只接 link/验证）；生成代码的展开信息（供 host unwinder）；
- `guest stack pointer/FP` 的语义与 05 同栈模型的配合；`CONTEXT` 的 `Esp`/`Ebp` 取值口径；`GuestEnvProfile` 段常量（01）与 07 的表一致；
- 生成期对「不可表达/不支持的 fault 形态」响亮 abort，不静默。

### 4.6 07 对 11/10/08/02/01/04/12 的接口（A1–A32 冻结口径；剩余细节待确认）

| 模块 | 需求/已冻结口径 |
|---|---|
| 11 | **已定**：`_set_se_translator` 为 T、方案 A（guest PTD `+0x80`）；PTD 是 guest 对象归 11/guest CRT；`__XcptFilter` 唯一 owner = **11 T(full) + 09 码表 + 06 调用**；M1 下 `__except1/2`/`__raise_exc*` 不生成（直接到达 trap/terminate）；`___set_fpsr_sse2` 按 11/09 route；`_CxxThrowException` R(06)/`__CxxThrowException` R(06)；启动 exception_ptr Keep/T。**07 需要**：PTD 字段 accessor（`ptd_ea`、`+0x80/+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`）；`SE_Exception` 替换时的等价 helper；`__CxxUnhandledExceptionFilter`/`___report_gsfailure`/`__call_reportfault`/`_abort`/`__invalid_parameter`/`__ExceptionPtr` 的路线；SEH4 相关 CRT（`___RTtypeid`/`___RTDynamicCast`/`__IsNonwritableInCurrentImage`/`___set_fpsr_sse2`/`_setlocale` 等）是否保留帧/filter；**待确认**：`__XcptFilter` 逐码 disposition 的实测、`__except1/2` 直接到达时的具体处理 |
| 10 | **已定**：shim 边界按 A25（完整集同线程可传播 guest 异常的 shim 帧不得 `noexcept`/吞异常；异线程/线程入口/FLS 终止；Stage 0 全 terminate）；`RaiseException`/`SetUnhandledExceptionFilter`/`UnhandledExceptionFilter`/`TerminateProcess`/`ExitThread`/`Fls*` shim；UEF 回调；guest 回调/栈；不把 host 异常/指针暴露给 guest；DShow 异步 pin 仅 `IAsyncReader::Request` 时存在、当前不支持。**B4**：非搜索终止入口由 07 提供——`guest_trap(TrapKind::Other, ea, site_id)` 与 `guest_terminate(record, why)`（10 可直接调用；不进入搜索）；日志/参数/退出码按 07 §4.1/§4.2。**待确认**：`RaiseException` 参数读取/15 上限/last-error/返回语义、UEF 返回值的进程级语义、`TerminateProcess` 跨端映射 |
| 08 | `SE_Exception`/异常类型匹配的 TypeDescriptor/CTA；`exception_ptr`/`current_exception`/rethrow 语义；**A1/A2**：引用 07 的 `GuestExceptionView`（不是 06 的 `ForeignRecord`）；**A9**：PTD 字段经 11 accessor；**A32**：G/H 重抛引用 06 的 `raise_cxx_from_record`（默认 N gate）；跨线程转移；`_InitBadAllocException` 启动路径 |
| 02 | translator/回调的 canonical ABI 条目（A7/L2）：`__CxxThrowException@8`（cdecl 2 参）、`_set_se_translator`（cdecl 1 参）、translator（cdecl 2 参）、UEF（stdcall 1 参）、`RaiseException`（stdcall 4 参）；guest function EA→host 可调用的 thunk；异常类型描述符表；guest 函数地址表对 UEF/`RaiseException` 回调的可调用性；guest 函数指针参数读取；**待确认**：函数表/`AbiId` 条目的最终字段 |
| 01 | **A3**：guest 段选择子常量由 01 的 `GuestEnvProfile`/启动常量表定义并消费（07 CONTEXT 引用）；PEB 归 01；初始 TEB 数据对象由 01 调 05 建；**A28**：启动/pin/配置失败=2 归 01；**A10**：默认导出 4 个 `Fls*`（11/05 实现、10 导出）；**A12**：正常退出 S0-6 的 `NormalExitSpecial` 引 06；线程/模块加载；`SetUnhandledExceptionFilter` 进程级/模块级归属待确认 |
| 04 | **A2/P3**：04 的页/访问分类为 `FaultAccessClass`；04 定义 `FaultClassification`/`FaultSiteInfo`（含 `Site`）并由 07 `FaultRecord` **嵌入**；07 保留其高层 `FaultClass {Guest,Host,StackGuard,Unknown}`；04 不重复定义同名 `FaultClass`/`FaultInfo`/`Site`；`FaultSink=void(*)(const FaultRecord&)` 由 07 安装；04 不构造 ER/CONTEXT/translator；**A19/P5**：完整集默认显式检查（`MemCheck` = Mode 驱动的语义策略），Stage 0 可 trap/terminate；04 的 `Mode`/`CheckPolicy` 与 07 `FaultPolicy` 同投影（Stage0→Stage0_Terminate/Unchecked，Full→Full/Checked）；04/07 `classifyHostFault` 填 04 分类子结构；arena 基址/主地址换算（`base+ea`、4G 对齐）；异常块池的分配区/对齐；安全写 ER/CONTEXT；栈 guard 区域标记；**待确认**：异常块池的分配接口/池容量 |
| 12 | **B3/N11**：`Mode` 投影到 07 `FaultPolicy`；**A19**：`checks` 按 Mode（Full 默认开、Stage0 可关）；**A28**：运行退出码 0/2/3/4 与 01/07/10 对齐；**A30**：Stage 0 生成 TU 关闭 host C++ EH，S0-6B 窄子配置；**A5**：Stage 0 可无 state thunk；日志字段按 07 §6.2（`guest_instr_ea`/`fault_guest_ea`/`code`/`access`/`origin`；12 的 `exit_kind`/`category` 另列）；N12；平台编译（host EH 展开信息/异常开关）；诊断/日志 flags；构建期清点/校验接入 |

### 4.7 待其他模块确认（汇总清单；已冻结项不再列为待确认）

**已冻结（不再讨论）**：A1 搜索先于展开/`GuestFrameDesc`/`GuestFrameNode`/`search`/`throw_selected`（06 生成，07 驱动，06 不以 `raise_foreign` 替代）；A2 `FaultRecord`/`GuestExceptionView` 唯一记录、04 `FaultInfo` 子结构、`FaultSink` 07 安装、06 删除自有 `FaultInfo`/`ForeignRecord`；A3 段选择子归 01、05 不提供 FS/GS、PEB 归 01；A5 03 的 `FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`；A9 05 `fault_state*` 槽/PTD 归 11；A17 `__XcptFilter` owner=11+09+06、M1 `__except1/2` 不生成；A19 显式检查按 Mode（Full 默认开）；A25 shim 边界；A28 退出码 2/3/4；A32 `raise_cxx_from_record` 06 定义/默认 N gate。

1. **06**：**仍待确认/实现细节**：descriptor 生成规则与 push/pop RAII 位置；`call_filter(frame_ctx, rec, ep_ea, establisher_ea)`（4 参 canonical；`rec` 为 `GuestScopeDesc` 索引）的 guest 寄存器/establisher 准备；`throw_selected` 的 host 类型机制；`0xE06D7363` 清理（`__finally` T 翻译 + 异常对象析构 host 生命周期 owner 06，A22）；`cpp_exception_view()` 字段；`raise_cxx_from_record` 的签名/返回值/默认 N 的 gate 形态（A32）；`__CxxThrowException`/STL runtime 归属（11 R(06)）。
2. **03**：**A5 已冻结字段**；仍待确认/实现：`state_thunk` 的精确字段可恢复性（P0-1）、非访存 lowering、host PC 表、栈探测/site landing pad、生成期 abort 边界。
3. **05**：栈边界/guard 分类、线程入口/退出/回调边界、跨 switch 约束、`eh_state*`/`fault_state*` 槽初始化/退出（A9）、TEB 数据对象、派生 SP（不含 PTD/FS/GS/PEB）。
4. **11**：**A/Keep 已选**（C5/11-D3；`_set_se_translator` T，PTD+0x80）；PTD accessor API/字段读写归属；`SE_Exception` 构造归属（translator 替换时）；`__XcptFilter` 逐码 disposition 的实测（owner 11，09 码表，06 调用）；`__except1/2` 直接到达时的 trap/terminate 处理；UEF/GS 源；M1/M2 的最终落地。
5. **10**：`RaiseException`/UEF/终止 API shim 的精确参数/返回/旧值/进程级语义；异常隔离；回调；`TerminateProcess` 跨端映射（A28）。
6. **08**：异常类型/`exception_ptr`/rethrow 与 07 `GuestExceptionView`/线程字段；G/H 与 `raise_cxx_from_record` 的引用（A32）。
7. **02**：translator/回调 canonical ABI 调用（L2）；函数表与类型描述符。
8. **01/04**：01 段常量/PEB/FLS 导出（A3/A10）；04 `FaultInfo` 收敛/FaultSink/Mode（A2/A19）；arena 分配与异常块池、栈 guard。
9. **12**：Mode ↔ FaultPolicy、日志字段（N12）、退出码 2/3/4（A28）、平台构建与实验集成。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期（构建期）错误（响亮 abort，不静默）

- 有 guest EH 注册、但 06 无法给出 frame 描述/filter 分类的形态（且 11 不替换）→ 构建期错误；
- 03 无法为某可能 fault 的操作提供 `guest_instr_ea`/访问信息，或该操作没有走显式 helper → 构建期错误；
- translator 的函数表条目缺失/签名不符（对已知安装点/函数）→ 构建期错误；
- 声称「精确 CONTEXT」模式但 03 的 state thunk 对 15 字段之一为 Unknown → 可配置为构建期错误（或运行期 deviation，必须明确选一种；不得声称精确而静默降级）；
- Stage 0 构建被配置成仍引用 guest 异常对象/搜索描述符 → 配置错误；
- 未支持的异常码/路径若被静态确认为正常可达 → 构建期登记，不放任静默；
- 任何把宿主 Windows 系统 SEH/TEB/`_set_se_translator` 当 guest 语义的生成（禁止）。

### 5.2 运行期 trap / UB / 偏差

| 情形 | 处置 | 备注 |
|---|---|---|
| 预期内的 guest AV（显式检查）→ 搜索/捕获 | 完整集语义；无 handler → UEF/终止 | §3.5 |
| 未过 helper 的宿主 trap（guest 代码内） | 完整集：P0 验证 T-A 后可转 guest 异常；未验证/失败 → 诊断 + 终止（3）；Stage 0 → 终止 | 不得假装是普通 AV 捕获 |
| 宿主内部 fault（PC 不在 guest/helper 范围） | 诊断 + 终止（4）；不调 guest UEF/translator | §3.3.1 |
| 栈溢出/guard | 终止（3/诊断）；不恢复 | 目标无重载；`[待核]` 是否可能被 `__XcptFilter` 处理 |
| 非法/未支持异常码 | 无 handler → UEF/终止；不构造错误语义 | 列表见 §2.3.1；未知码日志记 full code |
| filter 返回 `-1` 且无法状态应用/重试 | 响亮终止（不返回） | FB-D6；§3.5.4 |
| `EXCEPTION_NONCONTINUABLE` + 要求继续 | 响亮停止（不改抛 `0xC0000025` 二次派发；登记偏差） | 沿用旧 AOT 硬口径（`seh.h` 注释），但按新模型公开 |
| 嵌套/重入搜索超过上限 | 响亮终止（不丢异常/不递归崩） | 目标可达性低；上限可配 |
| 未替换的 `RtlUnwind`/guest EH 运行时被调用 | `unimplemented` 响亮失败 | 06/11 不应留下 |
| 异常块池耗尽 | 响亮终止 | 池大小可调；不在 handler 中分配 |
| 段/PTD 状态缺失（无 PTD 的 raw 线程） | translator=0；不懒分配；日志 §6.2 | 偏差登记 |
| 宿主异常穿透 guest | 不接；宿主 fatal（4） | §3.9 |
| 显式 `RaiseException` 的 `nargs>15`/非法 args | 按 10 的 Win32 shim 文档（拒绝/错误），不越界读 guest | `[待核]` 目标实际调用均 ≤3 |
| guest `TerminateProcess`/`_exit` | 记录完整 code；进程终止（映射见 FB-D7/10） | 不经 host 异常 |

**UB 口径**：计划 §0/§1.1 不要求模拟任意 UB；`decisions.md` D9 允许 FP UB 自行选择/crash。对「非法 guest 指针/悬垂/越界」是否当作 guest AV：
- **推荐选项（需用户确认）**：只对**目标机器会 fault 的访问**（未提交/越界/无权限）产生 guest AV（这是 SEH 语义本体，非“任意 UB”）；对其它 UB（指针算术产生的非目标可达地址/竞态/未定义 FP 转换）按计划终止或选择稳定行为，不伪造成 `catch(SE_Exception)` 的错误恢复。若用户要求“所有非法指针都走 guest AV”，成本/风险上升（把 UB 契约也变成 guest 语义），需单列裁决。

### 5.3 Stage 0 vs 完整集（分阶段矩阵）

| 能力 | Stage 0 | 最小 M（11–19 人日） | M+（24–40） | 完整集（40–71） |
|---|---|---|---|---|
| 两端宿主 fault 捕获/诊断/终止 | 必须（2–5 人日；裸崩溃 0–2） | 必须（显式为主，可无 trap 恢复） | 同 M + 平台适配 | 完整 + trap 兜底/安全转移（P0 后） |
| 显式访存/非访存 lowering 接桥 | 否 | 是（AV/非法指令/部分显式） | 是 | 是（全部目标可达源） |
| ER/CONTEXT/EP | 否 | 近似/最小（控制流所需精确；15 字段可近似） | 近似（可部分精确） | 精确 15 字段（需 03 契约） |
| translator/per-thread | 否（安装仅普通 guest 代码/no-op） | 主线程 + PTD `+0x80`（11 方案 A，经 11 accessor）；raw 线程 NULL | + 线程生命周期/回调 | 完整（PTD/线程/回调/`/EHa`） |
| `SE_Exception`/catch(SE_Exception) | 否 | 是（translator guest 代码 + 06 catch） | 是 | 是（全部 14 handler/20 catch） |
| SEH4 filter 顺序/接缝 | 否 | 否（A1 模型不变；缺 descriptor 不声称完整，**不用直调 translator 冒充**） | 接缝（与 06） | 完整（内层优先、`__XcptFilter`、`0xE06D7363` 清理） |
| `RaiseException` 4 点/FP/GS/UEF/int3 | 终止桩 | AV/非法/显式 Raise 最小；FP/GS/UEF 可偏差 | 目标可达 FP/GS/UEF；`RaiseException` 全 4 点 | 完整（含 FP disposition/UEF） |
| `exception_ptr`/current_exception/跨线程 | 否（启动对象模型由 06 保留/stub） | 启动按 06；条件路径可延后 | 基本同步/替换 | 完整（跨线程/重抛） |
| 宿主 trap 安全转移 | 否（终止） | 可无（显式为主） | 可无或部分 | 两端实现/实验（T-A） |
| 失败/偏差登记 | 所有 guest 异常终止 | 未覆盖源终止；CONTEXT 近似；SEH4 顺序偏差 | 未覆盖项显式 | 未实现/实验失败项显式 |

---

## 6. 验证 / 观测

### 6.1 原则

- **无独立 oracle**（D6）：主要用存档跑已知测试路径；不做完全一致状态比较。
- **合成故障注入优先**：不依赖真实游戏错误路径；不把“没在正常路径触发”当“没做”。
- **不跑全量测试当保险**（AGENTS §18）；本模块测试/探针只为改动面的回归与平台实验。
- 只断言用户可见不变量/合同（终止码、日志包含字段、guest 可见异常对象布局/字段、顺序），不断言墙钟/数字快照。

### 6.2 诊断与观测（统一字段/退出码）

- 日志（必须零分配；信号上下文用 `write(2)`/定长缓冲）：
  - `mode`（stage0/full）、`origin`（explicit/host-trap/guest-raise/fp/gs...）、`code`（guest 码）、`thread`（宿主 tid/guest tid）、`guest_instr_ea`、`fault_guest_ea`、`access`、`host_pc`（仅诊断）、`context_quality`（exact/derived/unknown 汇总）、`translator`（EA/0）、`action`（translate/selected-filter/continue/unhandled/terminate）、`block`/pool 状态（诊断）、`reason`。
  - 宿主的 host fault：`host_pc`/`fault_addr`/是否在 guest 范围/PC 范围；退出码 4。
  - Stage 0：不打印 guest 结构（没有构造）；只打印能安全拿到的字段。
- 退出码合同（FB-D7/A28）：**0 正常；2 启动/pin/配置失败（归 01，07 的合同包含其归属）；3 guest trap/terminate（含 guest 硬件 fault/未处理 guest 异常）；4 宿主内部失败/宿主 bug**；guest `TerminateProcess` 的码按 10 的映射并日志。3/4 与 12 §5.3 对齐。
- **不**把诊断字段写进 guest 可见内存；不因诊断改变 guest 语义。

### 6.3 测试/探针（建议清单；不是验收 oracle）

| 层 | 用例/探针 | 断言（合同） |
|---|---|---|
| 布局 | `EXCEPTION_RECORD` 0x50 / x86 `CONTEXT` 0x2CC / `_EXCEPTION_POINTERS` / `SE_Exception` 0x33C 的偏移与字段 | 与标准布局、与目标读的 15 字段一致；不读 Eip/ContextFlags（目标行为记录）；ER code/address/AV info 映射正确 |
| 状态 | 03 state thunk 输出与 site 的精确/派生/Unknown；`Esp/Ebp` 口径 | 质量位与日志一致；Unknown 不伪造 |
| translator | `_set_se_translator` 方案 A（11 已选 A）：返回值、旧值、默认 NULL、新线程不继承、主循环 install/reset（0x4122CE/0x41389C 行为）、worker NULL；B 只在 11 改选时测 | 访问器/PTD accessor 语义；`_threadstartex` 不复制；主线程 catch 不接 worker |
| 顺序 | 合成嵌套 frame：内层 SEH4 直接 AV filter vs 外层 C++ translator；反向；`EHFlags&1`；CLR 码排除；`0xE06D7363` 不 foreign；`__XcptFilter` FP filter 位置 | 内层先被看到；translator 只在 foreign 点调；不变量（不无条件先调 translator） |
| 转移 | 搜索 `Selected` → 06 处理；selected handler 的内层 cleanup 运行一次；filter `-1` 的 continue/retry；`NONCONTINUABLE` 停止 | 顺序/次数/异常码可见性；-1 不误当 0/1 |
| Raise | 4 个调用点语义（含静态死 AV、C++ 重抛、FP）经 shim；nargs/args；返回 vs 终止 | 覆盖表；`0xE06D7363` 路径按 06/08 合同 |
| SEH4 接缝 | C++ 异常穿过 SEH4：`__finally`/正常 guest 清理由 06 T 译后执行；异常对象析构由 06 host 生命周期唯一承担（A22）；只一次；`0x4F1290` 不调 translator；`__except1/2` 不是 filter（M1 不生成/直接到达 trap） | 不重复/漏清理；不是 filter |
| FP/GS/UEF | FP 码/`__XcptFilter`（11 T(full)+09 码表+06 调用；M1/M2 按 A17）；GS/abort/UEF 终止码/宿主回调；`__CxxUnhandledExceptionFilter` 行为；`__except1/2` 直接到达策略由 09/11 | 目标可达路径在实现中可触发；未实现显式登记 |
| 线程/生命周期 | raw 线程、WinMM 回调、DirectSound、线程退出/FLS 回调、异常块池、exception_ptr 跨线程（08） | 状态默认值/清理/边界 catch；不跨线程/不跨 switch |
| 平台（需 win64/macOS 真机/探针） | 显式 fault 路径两端；trap 捕获/分类；T-A 转移（合成调用/unwind/mid-prologue/栈界）；SIGBUS/guard；altstack；win VEH/arena 栈/W 矩阵 | P0 判据（§8.2）；一端的结论不推断另一端 |
| Stage 0 | 明确触发 guest fault/throw → 终止码 3/4 + 日志；不分配 guest 块；正常启动/已知路径；退出（取决于 06 S0-6） | 无 guest 对象；不静默；两端同合同 |
| 宿主隔离 | shim 抛宿主异常/guest catch(...) 不接；guest 异常穿 shim 不吞；host fault 不调 UEF | 类型隔离合同 |

- 测试注入接口（只测试/开发构建）：`test_inject_guest_fault(FaultRecord)` 绕过平台直接走搜索；可注入 AV/FP/非法/SEH4-AV/`0xE06D7363` 传播（供 06/08 测 landing pad/filter 顺序）。**不**为产品路径提供 guest 可见的注入 API；生产代码不含 fake fault 分支（或编译期剔除）。
- 已知测试路径（存档）：正常启动 → 读档 → 到主循环/画面；若能触发 BMP/AGF 错误更好，但不作为必需（目标错误路径未核）；验证日志/退出行为而不是画面内容。
- **平台实验必须分别做**：macOS 结果不推出 win64（反之亦然）；W1–W12（stack-arena）与 §8.2 的 P0 是前置。

---

## 7. 复用评估（`apps/emulator-lift` 及其他现有代码）

> 口径（D10）：旧实现只是素材，每条复用按新方案重新论证；旧实现依赖不作为新方案前提。

### 7.1 候选清单

| 旧文件/符号 | 现有行为（已核） | 复用/重建 | 按新方案的理由/改造点 |
|---|---|---|---|
| `src/core/memory.cpp`：`vectoredHandler`（914）、`segvHandler`（1072）、`installPlatformFaultHandler`（978/1122）、`captureHostFaultCtx`（1005）、`inGuestSpace`、`guestFault`（710）/`hostFault`（859） | VEH 只处理 AV/IN_PAGE/STACK_OVERFLOW（Windows），POSIX 只装 SIGSEGV/SIGBUS；guest 分支 `guestFault` → `_Exit(3)`，host 分支 `_Exit(4)`；POSIX guest 分支未接 ucontext；**不在 handler 里构造 guest 结构/恢复**；有零分配/`_Exit` 诊断纪律 | **部分复用/重建**：平台捕获脚手架（注册、信号表、fault 地址/方向读取、guest/host 分类函数、诊断缓冲纪律）可复制改造；**不能**复用其“只诊断/退出”的语义；需加 SIGFPE/SIGILL/SIGTRAP、altstack、per-thread 记录、ucontext guest 分支、安全转移（T-A）、PC 范围分类、Stage0/full 策略 | 旧假设风险最大（§7.3）；可省约 1–2 人日摸索（`cost-fault-bridge.md` §5.2），但远不是可恢复桥 |
| `src/core/seh.h/.cpp`：`Seh` 状态机、`beginRaise`/`beginUnwind`/`step`、`snapshotContext`/`loadContext`、0x50/0x2CC/0x40 结构布局、`kSehDispatchEa`/`kSehHandlerReturnEa`、`kSehChainEnd` | 只处理 guest 调用的 `RaiseException`/`RtlUnwind`；在 guest 栈铺 ER 0x50 + CONTEXT 0x2CC + `DISPATCHER_CONTEXT` 0x40；沿 guest `fs:[0]` 链逐帧调 handler；`beginRaise` levels 非空即拒绝嵌套；明确不做 host fault→guest SEH | **仅复用布局/常量知识/测试场景**（0x50/0x2CC 字段偏移、非连续异常规则、结构深拷贝/重铺模式）；**不继承**其运行时分发（新模型 host unwinder；不维护 guest `fs:[0]`；不实现 `RtlUnwind`；不拒绝嵌套）。老的 `DISPATCHER_CONTEXT` 在新模型里无需给 guest。第二上下文测试（`tests/seh_second_context.cpp`）只作 per-thread 概念参考 | 新 §1.6 已定 guest EH 运行时由 06 替换；旧状态机是 guest EH 运行时模型，不能当桥 |
| `src/core/fault_state.{h,cpp}`：`GuestFaultSite`（cpu/regs/block_ea/stub/state）、`set/clearGuestFaultSite`、`printGuestFaultSite`、`installAotFaultHook` | AOT 专用：读 `X86`/`LiftRegs`/块 EA/脚本现场；`eip` 是块 EA 不是逐指令；只读/零分配/只写 `thread_local` POD | **复用纪律**：per-thread POD、零分配诊断、不修改 guest 状态；**不复用**数据结构（依赖 X86/LiftRegs/`LiftRegs` 别名/canonical），替换为 `FaultRecord`/`HostTrapRecord`/`GuestStateSnapshot` | 新模型无 guest `cpu_`；块 EA 不够；需 site EA |
| `src/core/fault_diag.*`（若读取） | 诊断格式化/种子 | 可参考诊断格式；不依赖 | 新日志字段/退出码合同不同 |
| `src/win32-shim/kernel32_bootstrap.cpp`：`shimRaiseException`（1050）/`shimRtlUnwind`（1070） | 只搬参数 + 交 `kSehDispatchEa` 状态机；RtlUnwind 支持 TargetIp/TargetFrame | **`RaiseException` shim 参数读取/校验可复用**；**RtlUnwind 不支持**（若 guest 未替换路径调用 → unimplemented）；`RaiseException` 语义改为 07 的 guest 异常构造/搜索 | 旧 shim 语义是 guest SEH 链，不是新桥 |
| `src/win32-shim/kernel32_error_tls.cpp`：TLS/FLS shim；`FlsAlloc` 丢弃 callback；TEB TLS 数组 | 旧 AOT 的 TLS/FLS 值在 guest TEB+0x2C；FlsAlloc callback 丢弃、无 per-thread teardown；`ExitThread` 未实现 | **不直接复用**：新方案真线程/多 guest 线程/每线程 FLS 回调（05/11）；07 只依赖 05 的 `fault_state*` 槽/线程生命周期与 11 的 PTD accessor | 旧假设“TLS/PTD 共享/FLS 回调丢弃”不能继承（`tls-lifecycle.md` §1.5/§1.6） |
| `src/win32-obj/host_thread_gate.h`、`apps/emulator-lift/docs/thread-model-feasibility.md` | 旧通用 guest CreateThread 伪线程；音频 feeder/winmm 第二上下文；guest 模拟栈 | **不继承**：新方案真线程 1:1、host 栈在 arena、每线程 guest 状态（05）；07 只接异常状态/边界 catch | 旧模型的 bool gate/共享 TLS 不再适用 |
| 旧 `tests/seh.cpp`（433）、`seh_boundary.cpp`（630）、`seh_second_context.cpp`（189） | 旧的 guest 链/状态机测试 | 可参考**场景**（结构布局、非连续、两上下文/per-thread），**不移植**断言/模型；新测试是注入/顺序/线程/平台合同 | 新测试的判据不同（§6.3） |
| 原型 eh-seh（`.tmp`，不入库） | T7 用合成 `_EXCEPTION_POINTERS` 测 translator/SE_Exception（68/68 asserted；未触发真实硬件 fault、单线程、无 per-thread/SEH4） | 只作“translator/SE_Exception 可表达”的证据；不直接复用代码 | 无法证明真实 fault/线程/顺序 |

### 7.2 明确不继承的旧假设（对照 `decisions.md` D10 / README §3.7）

1. **VEH/signal 只诊断、guest fault = `_Exit(3)`**：新方案完整集必须有 guest 语义/可恢复路径；`_Exit` 只是 Stage 0/终止合同。
2. **`Seh` 只处理 guest `RaiseException`/`RtlUnwind`、沿 guest `fs:[0]` 链派发**：新方案不维护 guest SEH 链；C++ 异常用 host unwinder；SEH4 由 06 翻译；`RtlUnwind` 不实现。
3. **`beginRaise` 拒绝嵌套**（levels 非空即停）：translator 在 handler 搜索里抛 `SE_Exception` 正是嵌套；新模型必须支持嵌套（host EH 的搜索/新 throw），用搜索深度上限而非禁止。
4. **旧 `Seh` 硬口径“宿主不造 guest 结构之外的东西”/`kSeh*` 桩页**：新模型不再通过合成 EA 调用 guest handler；不用 `kSehDispatchEa`/`kSehHandlerReturnEa`。
5. **guest 寄存器是显式 `X86` 状态/`cpu_`、`%st`/canonical**：新模型 SSA/无 guest CPU；CONTEXT 只能从 site state 恢复或近似；旧 `AotHost::cpu_`/`LiftRegs` 不存在。
6. **故障 `eip` = 块 EA**：新模型需要逐指令 `guest_instr_ea`（site id）；块 EA 不足。
7. **POSIX 只装 SIGSEGV/SIGBUS、guest 分支无 ucontext**：新模型需 SIGFPE/SIGILL/SIGTRAP、altstack、ucontext guest 分支、安全转移。
8. **VEH 只三类码**：新模型按可达码集合（§2.3.1）分类；但也不把任意码都当 guest 异常。
9. **`FlsAlloc` callback 丢弃/无 per-thread teardown/`ExitThread` 未实现**：新模型真线程 + FLS 回调 + PTD 生命周期（05/11）。
10. **TLS 共享（主线程/feeder 共用）**：新模型 per-thread；translator per-thread、不继承。
11. **旧 AOT 的 `guest TEB` x86 偏移（+0x04/+0x08）可用于 host**：不；win64 host TEB 是 +0x08/+0x10（stack-arena）；guest TEB 是 guest 对象。
12. **旧 AOT 的 `_Exit(3/4)` 码直接作为新语义合同**：只沿用编号作为 Stage0/终止策略的可用惯例（FB-D7），不沿用“所有 guest fault 都 3/4”的语义。
13. **旧 AOT 的 `SetUnhandledExceptionFilter`/UEF 缺失/宿主 UEF**：新方案需要 guest UEF 回调语义（10/07），不能透传宿主。
14. **原型 `dispatch_seh` 的合成路径**：不是硬件 fault 路径；不能证明安全转移/线程/SEH4 顺序。
15. **“Windows 系统 SEH 自动提供 guest 语义”**：D2 明确禁止；两端都自建 guest 合同。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 风险（按影响）

| # | 风险 | 影响 | 缓解/判据 |
|---|---|---|---|
| R1 | **03 的 SSA 故障点状态恢复不了 15 字段** | 完整集的“精确 CONTEXT”不成立；错误文本与目标不同；成本上沿 | P0-1（§8.2）；退路是近似+显式偏差；不能宣称精确 |
| R2 | **06 的 host EH 形状不支持“搜索先于展开”** | 内层 filter/`-1`/cleanup 看到的异常码顺序错；完整 SEH 语义不成立 | P0-4 + §4.3 接口；退路是 M/M+ 的受限语义并登记；不能以 landing pad 近似冒充完整 |
| R3 | **宿主 trap 安全转移在两端不成立**（synthetic call/unwind/栈界/mid-prologue） | 未过 helper 的 trap 只能终止；trap 覆盖的源/栈溢出/宿主兼容性受限 | P0-2/P0-3；显式检查为主保证目标可达源；trap 源偏差显式 |
| R4 | **macOS signal 安全/altstack/SIGBUS 语义** | 诊断/转移可能二次 fault；栈溢出行为 | P0-3；只用 async-signal-safe 子集；负面对照 |
| R5 | **filter `-1` / `__XcptFilter` 逐码 disposition 未知** | 某些 FP/异常路径不能继续；错误路径差异 | P0-4/运行期核；**A17 owner=11+09+06**；登记偏差 |
| R6 | **CRT 路线仍有落地细节**（A/Keep/M1 已定） | `__XcptFilter` 逐码 disposition、`SE_Exception` 替换 helper、`__except1/2` 直接到达策略仍待 11/09/06 落地；07 的接口不变 | §4.6；11 已选 A/M1/Keep；B 仅作为 11 改选时的回退 |
| R7 | **`exception_ptr`/PTD 字段同步/启动对象模型** | 启动/退出/条件路径差异；双轨风险 | 08/06/11 接口；启动无条件不可跳过；Stage0 S0-5 |
| R8 | **线程/回调（raw、WinMM、DirectSound）与栈切换** | 异常跨 switch 终止/丢回调；worker 错接主线程状态 | 05 接口；边界 catch；P0/线程探针 |
| R9 | **宿主/guest 分类与 PC 表** | trap 误归因；宿主 bug 被 guest catch 吞 | 03 PC 表；shim 校验；边界测试；未知 PC 不归因 guest |
| R10 | **未支持码/`RtlUnwind`/嵌套/非连续** | 静默错或崩 | 生成期/运行期响亮失败；偏差表 |
| R11 | **无 oracle/真实故障频率未知** | 错误路径测试覆盖有限；`0x47F8A5` 等可达性 | 合成注入；不把静态不可达当绝对；文档标 `[待核]` |
| R12 | **平台差异（win64 未测、Rosetta 未测、16 KiB 页）** | 结论不能互换 | 两端分别 P0/实验；不互相推断 |
| R13 | **`0x4F1290`/SEH4 清理与 06 接口重复/漏清理** | 异常对象析构错误 | **A22**：`__finally` T 翻译归 06，异常对象析构 host 生命周期 06 唯一 owner；§3.5.6 契约；测试 cleanup 次数 |
| R14 | **退出码/终止状态映射** | 用户可见/自动化判据不一致 | FB-D7 合同；10/12 确认；两端分别测试 |

### 8.2 P0 去风险实验（建议前置，**3–6 人日**；引用 `cost-fault-bridge.md` §4 / `summary.md` §7）

| 实验 | 内容 | 判据/产出 | 风险归属 |
|---|---|---|---|
| **P0-1 SSA CONTEXT 可恢复性** | 选 3–5 个真实可能 fault 的 guest 指令（AV/非法/除零/FP 显式），由 03 生成 state thunk；在故障点能否恢复 8 GPR + EFLAGS + guest SP/FP + EIP；测 live/materialize 对 codegen 的影响 | 能给出精确字段集合与不能给出的字段；给出 03 契约/成本；若不能 → 完整集“精确”不可承诺（R1） | 03 + 07 |
| **P0-2 win64 arena 栈 VEH/SEH** | 在 host RSP 位于 arena 的自定义栈上：VEH 捕获 AV/ILLEGAL；T-A 合成调用转移并 host unwinder 穿过生成帧到 guest catch；mid-prologue fault；TEB `StackBase/Limit/DeallocationStack`；栈溢出；W4/W6/W10/W11 相关 | 能否在 arena 栈上安全转移+展开；失败形态与限制；判据写回报告 | 05 + 07 + 03 |
| **P0-3 macOS 安全转移** | signal/ucontext/altstack；PC/SP/LR 合成调用；SIGBUS/guard；mid-prologue；跨 switch 负面对照（已知 exit 134）；arm64 展开 | 同 P0-2（macOS 侧）；不能从 win 推断 | 05 + 07 |
| **P0-4 translator/SEH4 顺序** | 用 06 生成的最小 frame 描述符/两个嵌套 frame：内层直接 AV filter vs 外层 C++ translator；反向；`EHFlags=1`；CLR 码；`__XcptFilter` FP；filter `-1`；translator 抛出后内层 cleanup 看到 `0xE06D7363` | 搜索先于展开是否可行；disposition/继续语义；06/07 接口是否够 | 06 + 07 |

- P0 也可加一个小项：**宿主 trap 分类/PC 表**（显式路径之外）与 **guest/host 异常类型隔离**；如时间紧可并入 P0-2/3。
- P0 结果决定 M/M+/F 的边界（例如若 P0-1 失败 → 完整集需改口径；若 P0-2/3 失败 → trap 只终止；若 P0-4 不成立 → 完整集 SEH4 语义需重设计或扩成本）。

### 8.3 成本与切片（引用，不重估）

| 范围 | 人日 [估] | 本文对应内容 |
|---|---:|---|
| **Stage 0（本模块部分）** | **2–5**（裸崩溃 0–2） | 两端宿主 fault 捕获 + 终止/诊断 + 日志/退出码；不含 translator/ER/CONTEXT/SEH4；Stage 0 总成本 16–30 见 `cost-eh.md` §9（含 06 的识别/帧/清理/启动对象模型） |
| **最小集 M** | **11–19**（中位 ~15） | 显式 AV/非法/显式 Raise → ER/CONTEXT（近似/最小）→ 主线程 translator（A：PTD `+0x80` 经 11 accessor）→ `SE_Exception` → 06 catch；raw 线程 translator NULL；不含 FP/GS/SEH4/`exception_ptr` |
| **M+（可选）** | **24–40**（中位 ~32） | + 目标可达 FP/GS/UEF/终止、`RaiseException` 4 点、SEH4 接缝/顺序、真线程/回调生命周期、`exception_ptr`/current_exception 基本 |
| **完整集 F** | **40–71**（中位 ~55） | + 精确 15 字段（需 03 契约）、宿主 trap 兜底/安全转移、全部可达非访存源、栈溢出、UEF guest 回调、全线程/回调、`exception_ptr` 跨线程、完整测试/文档 |
| **P0** | **3–6**（前置，不计入上表） | §8.2 |
| **与 06 重叠** | **10–18** | SE_Exception 对象/catch 匹配、异常生命周期、exception_ptr、SEH4 filter 对接、per-frame translator 判定；合并净成本见 `summary.md` §7（约 72–151 人日，中位 ~110） |

- 这些都是 `[估]`，非承诺；按语料全部形态估计，未按运行期可达性打折；P0 结果会收紧/改变范围（R1–R4）。
- 不重复计：06 的 C++ EH/SEH4 完整集（50–90）、08 的 RTTI/exception_ptr、11 的 CRT 替换、05 的栈/线程、02 的 ABI、03 的生成。

### 8.4 未决 / 需用户或父级裁决

1. **Stage 0 是否作为首阶段实现**；正常退出 `Command_Exit_Exception` 是特判还是接受 abort（`cost-eh.md` §9.2/§9.7；S0-6 0–3 人日）。
2. **完整集的范围/预算/排期**（合并净约 72–151 人日；是否先 M/M+ 再 F；P0 是否做）。
3. **精确 CONTEXT 的实现可行性**（A5 已要求完整集精确；若 P0-1 证明 03 的 SSA 状态不能恢复全部 15 字段，需用户/父级决定是否接受降级近似；当前设计不把 Unknown 当精确）。
4. **平台交付次序/强制要求**：两端同等重要；但 P0/实现可以并行或先一端？本文默认两端都要，不能一端做另一端点 `[待核]`；具体排期由父级定。
5. **异常码范围**：至少 AV；是否完整包含 FP 码集合、非法指令、除法、断点、栈溢出、GS/UEF；未包含的码如何终止/登记。
6. **CRT/translator 路线（已定，不再作为开放项）**：11 已选 `_set_se_translator` T/A（PTD `+0x80`）；启动 exception_ptr Keep/T；M1 默认；`__XcptFilter` owner=11+09+06；PTD 归 11/guest CRT。**仍待落地**：`__XcptFilter` 逐码 disposition 实测、`__except1/2` 直接到达时的 trap/terminate、translator 替换时的 `SE_Exception` helper、`__CxxUnhandledExceptionFilter`/`___report_gsfailure`/`__call_reportfault`/`_abort`/`__invalid_parameter`/`__ExceptionPtr` 的路线；若 11 改选 B 则回退 host TLS。详见 §4.6/§4.7。
7. **FP 模型**：09/11 的 **M1 为默认**（x87→double、替换/转发数学 helper；`__except1/2`/`__raise_exc*` 不生成，直接到达 trap）；**M2（保留 guest x87/SSE 数学代码）仍为可选**，若用户后续裁决 M2 则按 06 per-owner 表保留。
8. **UB 口径**：非法/悬垂/越界 guest 访问是否全部当 guest AV（§5.2），还是只对目标会 fault 的访问。
9. **filter `-1`/`CONTINUE_EXECUTION` 与 state-apply**：是否实现 guest CONTEXT 修改的应用（需 03 契约）；`__XcptFilter` 各码 disposition 由 11/09/06 owner 实测后落地（07 不重复）。
10. **trap 安全转移（T-A）是否要求**：若 P0 失败，trap 只终止是否可接受；每 site landing pad（T-C）是否考虑。
11. **`/EHa`** 的真实编译证据（当前只由 FuncInfo EHFlags=0 + 代码路径推断）；`catch(...)` 接 foreign 的 host 语义边界。
12. **AGERC/跨模块**：AGERC 自己的 EH/CRT 未研究；若后续要求跨模块异常/RTTI，范围可能扩大。
13. **PTD `+0x20C`** 的语义（`__InternalCxxFrameHandler` 读/`ExFilterRethrow` 写）与是否需要镜像；raw 线程是否懒分配 PTD（本文不懒分配为偏差）。
14. **`SetUnhandledExceptionFilter` 第 4 处未复现**（审计 4 vs 复现 3）；`0x47F8A5` 静态死分支的运行期确认。
15. **退出码的跨端映射/guest 失败分层**（FB-D7/A28：0/2/3/4 归属已定；具体 `TerminateProcess` 平台映射、10 的 guest-visible 失败分层待 10/12 确认）。
16. **`RaiseException` 的 `ExceptionAddress` 精确语义**（调用点/返回点/API 地址）与目标 `EXEC_ADDRESS` 显示；`[待核]`。
17. **FP/浮点宿主 trap**：是否允许宿主 `SIGFPE` 映射为 guest FP 码（本文不映射；由 11 显式源）。

### 8.5 建议实现顺序（切片）

1. **接口对接与 P0**（A1/A2/A3/A5/A9/A17/A19/A25/A28/A32 已冻结；实现前做 P0-1/4 原型）：03 的 state thunk、06 的 descriptor/`throw_selected`、05 的 `fault_state*` 槽、11 的 PTD accessor；否则 M/F 返工（`cost-fault-bridge.md` §4 建议）。
2. **Stage 0 最小**（2–5）：两端宿主捕获/分类/终止/日志；与 06 的终止合同/`FaultRecord` 对齐（A2/A19/A28）；不构造 guest 对象。可先用 §6.3 的 Stage 0 用例 + 两端探针验证。
3. **最小 M**（11–19）：显式 AV/非法/显式 Raise → 07 的 ER/CONTEXT/EP（最小/近似）→ 主线程 translator（11 方案 A：PTD `+0x80` 经 11 accessor）→ 06 的 `SE_Exception`/catch；raw 线程 NULL；两端显式路径；无 trap 恢复（trap 终止）；SEH4 缺 descriptor 时显式登记、不冒充完整（A1）。
4. **M+**：补齐目标可达 FP/GS/UEF、`RaiseException` 4 点、SEH4 接缝/顺序（依赖 06 的 descriptor；若 P0-4 未做先做）、真线程/回调、`exception_ptr` 基本同步/替换、UEF guest 回调；trap 兜底至少诊断/终止。
5. **F**：精确 15 字段（P0-1 结论 + 03 实现）、宿主 trap 安全转移 T-A（P0-2/3）、全部非访存源、栈溢出合同、`exception_ptr` 跨线程/重抛、全线程/回调、完整测试/文档/偏差表。
6. 每步都写清「未做/偏差」；不要用正常路径未触发来掩盖未实现项。

---

### 附：本文引用的关键 EA 索引（便于复核；细节见核实报告）

| 主题 | EA |
|---|---|
| `_set_se_translator` | 实现 `0x4E8C80`；安装 `0x4122CE`；复位 `0x41389C` |
| translator / SE_Exception | `0x4539B0`（translator）、`0x453830`（拷贝 ER/CONTEXT）、`0x4539A0`（getContext）、`0x4538B0`（code 名/desc）、`0x54605C`（SE_Exception 828）、`__TI1?AVSE_Exception@@` |
| 调用链 | `__CxxFrameHandler3` `0x4E7094` → `0x4F085B`；EHFlags gate `0x4F089C`；`FindHandler` `0x4F04C9` → `FindHandlerForForeignException` `0x4F03C2`；translator 读取 `0x4E718D`；`_CallSETranslator` `0x4E70FD` |
| 异常源 | `RaiseException` IAT `0x51D1DC`：`0x47F8A5`、`0x4E8AB0`、`0x50567A`、`0x50C5A9`；GS `0x4F0F4F`；cookie 检查 `0x4E73EB`；reportfault `0x4F142E`；int3 `0x4EF312`；`RtlUnwind` thunk `0x5130B4` → `0x4E7066`/`0x506071`/`0x5068E3` |
| UEF | `SetUnhandledExceptionFilter` `0x4F101F`/`0x4F1522`/`0x503E03`；`UnhandledExceptionFilter` `0x4F102A`/`0x4F152F`；`__CxxUnhandledExceptionFilter` `0x503DBC` |
| SEH4 | prolog `0x4F1230`；epilog `0x4F1275`；handler `0x4F1290`；inline frame `0x505240`；`__except1` `0x505AF0`；`__except2` `0x505BBA`；`__XcptFilter` `0x4FA18A` |
| 直接 AV/非法 filter | `___RTtypeid` `0x4EE4EF`；`___RTDynamicCast` `0x4EE8B6`；`___set_fpsr_sse2` `0x505D65`；`__IsNonwritableInCurrentImage` `0x5052CB` |
| `__XcptFilter` filter 帧 | `__callthreadstartex` `0x4EA33D`；`___tmainCRTStartup` `0x4EDBA0` |
| `catch(SE_Exception)` | 14 handler：`0x413628`、`0x42966A`、`0x43EB7A`、`0x43F0E7`、`0x43F2A9`、`0x43F46B`、`0x43F62D`、`0x43F7EF`、`0x43F9B1`、`0x43FB73`、`0x43FD35`、`0x43FF24`、`0x4400E6`、`0x4402A8` |
| PTD/线程 | PTD 0x214；`__initptd` `0x4F0A01`；`__mtinit` `0x4F0CE5`；`_threadstartex` `0x4EA35D`；`_freefls` `0x4F0B48`；`__getptd` `0x4F0B2E`；`_CurrentException` `0x50C912`；`_InitBadAllocException` `0x50CBB1`；XCU `0x51D560`/`0x51C2A9`；atexit `0x51C423` |
| C++ throw/异常 | `_CxxThrowException` `0x4E8A6E`；`__CxxThrowException` 374 call；`Command_Exit_Exception` throw `0x4123C4`/catch `0x413551` |

---

## 复核修订（2026-12-17）

> 依据：`RESOLUTIONS.md`（A1–A32）、`review-a.md`、`review-b.md`。**本节只列本轮对 07 的处理/裁决/待确认**；正文已按此更新。未改其他文件/代码，未构建/测试/commit、未起子代理。

### 处理 / 裁决（按 RESOLUTIONS）

| 条目 | 处理 | 落点 |
|---|---|---|
| **A1**（review-a H1；review-b H2） | **搜索先于展开为唯一模型**：06 生成/登记、**拥有** `GuestFrameDesc`/`GuestFrameNode`/`GuestScopeDesc`（含 `foreign_eligible`/`call_filter`/`throw_selected`）；07 只引用/别名，不重复定义字段。07 驱动 canonical **`guest_dispatch_search(view)`**（`search` 内部别名）；选中后 06 `throw_selected(handler_id, view)` 进入 host 展开。06 的 `raise_foreign` 不再作为入口（删除/内部别名）；删除了 07 原文中“若 06 不采用 descriptor 链 / 自定义 personality”的替代路径。**`call_filter` canonical 为 4 参**：`int (*call_filter)(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`；`rec` 是 `GuestScopeDesc` 的 scope record 索引，不是结构；`GuestExceptionView` 只用于 `throw_selected`/搜索/记录。 | §0、FB-D2、§3.5.1/§3.5.2/§3.5.3、§4.1、§4.2、§4.3、§4.7、§5.3、§8.2 P0-4 |
| **A2**（review-a H7；review-b H1） | **`FaultRecord`/`GuestExceptionView` 为运行时唯一记录**：04 的 `FaultInfo` 收敛为 `FaultClassification`（04 类型：`FaultAccessClass`/`FaultOrigin`/`Site`/`region`）与 `FaultSiteInfo`（04 类型，含 `Site`），由 07 `FaultRecord` **嵌入**；07 保留高层 `FaultClass {Guest,Host,StackGuard,Unknown}`；04 页/访问分类改名 `FaultAccessClass`；不再有同名 `FaultClass`/`FaultInfo`/`Site` 的不兼容结构。**P3**：`classifyHostFault` 填 04 的 `FaultClassification`；`FaultSink = void(*)(const FaultRecord&)` 由 07 在启动完成/guest 执行前安装（进程级一个；不在信号 handler 调用；收口清除）；04 不构造 ER/CONTEXT/translator。06 删除自有 `FaultInfo`/`ForeignRecord`，引用 07 类型；06 的 Stage 0 terminate 使用同一 `FaultRecord` 或 07 `terminate_guest_fault`；08/10 引用 07 类型。 | §1.1、§3.8、§4.1、§4.2、§4.3、§4.6、§4.7、§6.2 |
| **A3**（review-a H2） | guest 段选择子常量由 **01 的 `GuestEnvProfile`/启动常量表定义并消费**（07 CONTEXT 引用同一表）；05 **不提供 FS/GS**，07 不使用 host GS 当 guest FS；PEB 归 01、05 只存 PEB handle；05 提供 `GuestThreadCtx`/guest TEB 数据对象 + arena 栈；07 不再写“01/05 提供”的模糊来源。 | §1.3 第 7 条、§2.3.4、§3.4.3、§4.4、§4.6、§4.7 |
| **A5**（review-a H5；review-b H5） | 03 提供 **`FaultSiteDesc`/`GuestStateSnapshot`/`StateThunkDesc`/`state_thunk`**（字段/质量标签按 07 §4.1/§4.5：`guest_instr_ea`、访问方向/大小、`state_fields` bitmask、`StateThunkId state_thunk_id`、host PC→guest EA 表；`FaultSiteId` = `fault_sites` 索引 = 04 `Site.site_id`），07 消费；**Stage 0 可按模式不生成 state thunk**（类型/接口保留）；**完整集要求精确** 15 字段；P0-1 验证 SSA 可恢复性。**P5：03 提供调度器 `void state_thunk(FaultSiteId site_id, GuestStateSnapshot*)`**；07 按 `state_thunk_id != 0` 判定存在，用 `site_id` 调用；`StateThunkId` = 03 `StateThunkDesc.id`，映射由 `FaultSiteDesc.state_thunk_id` 给出。03 的 `AbiFacts` 不在本模块消费（A5 给 02）。 | §2.3.4、§3.4.3、§3.8、§4.1、§4.5、§4.6、§8.2 |
| **A9**（review-a H10） | `ThreadExceptionState` 放在 05 `GuestThreadCtx` 的 **`fault_state*`** 槽（06 的 `EhThreadState` 在 `eh_state*`）；05 初始化/退出、不解释字段；**PTD 是 guest 对象归 11/guest CRT**；07 的 `ptd_ea` 经 **11 的 PTD accessor** 取得；translator 按 11 已选 A（guest PTD `+0x80`，经 11 accessor），仅 11 改选 B 时用 host 字段；PTD `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 经 11 accessor。07 不再是独立 host `thread_local` 全局。 | §3.7.1、§3.7.2、§4.4、§4.6、§4.7 |
| **A17**（review-a M4；review-b M4/M13） | `__XcptFilter` 唯一 owner = **11 T(full) + 09 `FpExceptionMap` 码表 + 06 调用**；07 只提供 `FaultRecord`/异常视图，**不重复 disposition**。`__except1/2`/`__raise_exc*` **不是 filter**；M1 默认下不生成（直接到达 → trap/terminate），M2 才按 06 per-owner 保留；`___set_fpsr_sse2` 按 11/09 route（M1 替换/不生成，06 per-owner 登记其消失）。Stage 0 默认 M1：数学错误路径不生成/terminate。 | §2.2、§2.3.1、§2.3.3、§3.5.4、§3.6、§4.6、§6.3、§8.1 R6、§8.4 |
| **A19**（review-b H1） | **完整集默认启用显式 fault 检查**（03/04 helper 产生精确 `FaultRecord`）；宿主 trap 为兜底；**Stage 0 默认可用 trap/terminate**（检查可关）；`MemCheck`/`checks` 是 Mode 驱动的实现策略；**P5**：07 明确定义 `enum class FaultPolicy { Stage0_Terminate, Full }`，是 12 `Mode` 的投影；`Mode::Stage0`→`Stage0_Terminate`（默认 `CheckPolicy::Unchecked`，可显式 Checked）、`Mode::Full`→`Full`（默认 `CheckPolicy::Checked`）；04/03 helper 选择按 `CheckPolicy`；三者同投影（FB-D5），07 不自建第二套 mode。 | FB-D1/FB-D5、§2.3.5、§3.2、§3.8、§4.1、§4.2、§4.6、§5.3、§8.5 |
| **A25**（review-b M7） | shim 帧异常边界：**完整集同线程可传播 guest 异常的 shim 帧**必须可展开、不得 `noexcept`/`catch(...)` 吞异常；**异线程/线程入口/FLS 边界**终止；**Stage 0 全 terminate**；与 10 的 `ShimBoundary`/06 规则一致；05 的 `noexcept` 限定为不位于 guest 异常传播路径的帧。 | §3.9、§4.4、§4.6、§5.2 |
| **A28**（review-b M11） | FB-D7 补运行退出码 **2=启动/pin/配置失败**（归 01；07 的合同包含其归属）；3=guest trap/terminate；4=宿主内部失败；0=正常；与 12 §5.3 对齐。§6.2 同步；guest `TerminateProcess` 的跨端映射/01/10 失败分层仍待确认。 | FB-D7、§6.2、§8.4-15 |
| **A22/M2**（review-b M2） | 拆分 `__finally`/正常 guest 清理（**06 T 路线翻译/执行**）与异常对象析构 hook（**06 host 生命周期唯一 owner**，`___DestructExceptionObject`）；07 不再另采一套，只提供视图/块生命周期；§3.5.6 与 06 分工一致。 | §2.3.3、§3.5.6、§4.3、§4.6、§6.3 |
| **A32**（review-b M22） | 06 定义 `raise_cxx_from_record(g32 record_ea, ...)`/所有权；**默认 N 不提供**；07 的 `RaiseException(0xE06D7363)` 只引用同一入口并显式 gate（N/不可用 → 响亮失败），不再写“若提供”悬空；08 G/H、11 `_RethrowException` 同入口。 | §2.3.1、§3.5.5、§4.2、§4.3、§4.6、§4.7 |
| **A7**（review-b H4/N8，相关） | 07 明确 `fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled` 为 canonical trap/fault API；新增 `guest_trap(TrapKind,…)`/`guest_terminate` 包装；03/09/11 的 `guest_trap`/`kTrap*`/`guest_terminate` 映射到 07，不另造终止语义。 | §4.1、§4.2、§4.6 |
| **review-a L3** | DShow raw 线程 `0x40261A` 改为“仅在 10 的 DShow shim 调 `IAsyncReader::Request` 时存在，当前不支持/不在验收范围”；05/10 支持声明一致。 | §1.3、§3.7.2、§4.4、§4.6 |
| **review-b S14** | 关闭 translator A/B 选择：11 已选 A（C5/11-D3；`_set_se_translator` T，guest PTD `+0x80`）；B 只作为 11 改选时的回退；`__XcptFilter`/`SE_Exception` 等真正未决项保留在 §4.7。 | FB-D4、§3.7.1、§4.6、§4.7、§8.4-6 |
| **review-b S18 / N11 / N12** | 修正 `06 §9.3` 错引为 `cost-eh.md §9.3`（§1.1 表）；`FaultPolicy` 明示是 12 `Mode` 的投影，07 的 `FaultOrigin` 只用于 07 日志，12 的 `exit_kind`/`category` 另列；日志字段名以 07 §6.2 为准、12 表按此落（N12）。 | §0 表、FB-D5、§4.6、§6.2 |

### review-a-post / review-b-post 追加（P1/P3/P5、B1/B3/B4）

| 条目 | 处理 | 落点 |
|---|---|---|
| **P1 / B1（`call_filter` + descriptor 定义）** | canonical 采用 06 的 **4 参** `int (*call_filter)(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`；`rec` 是当前 `GuestScopeDesc` 的 scope record 索引（`uint16_t`），不是结构体。07 的 `GuestFrameDesc`/`GuestFrameNode` **只引用/别名 06 的定义，不再重复定义字段**（06 唯一 owner）；§3.5.1/§3.5.2 的 3 参签名与把结构体当 `rec` 的调用改为 4 参 `call_filter(node.frame_ctx, rec_index, view.ep_ea, establisher_ea)`。`GuestExceptionView` 只用于 `throw_selected`/搜索/记录，不替代 `rec`/`ep_ea`/establisher。review-b-post 的 3 参 view 建议被取代。 | §3.5.1、§3.5.2、§4.1、§4.2、§4.3、§4.7 |
| **P3（`FaultClass` 同名异义）** | 07 保留 `FaultClass {Guest,Host,StackGuard,Unknown}`；04 的页/访问分类改名 `FaultAccessClass`；04 定义 `FaultClassification`（`FaultAccessClass cls`/`FaultOrigin origin`/`Site site`/`RegionKind region`）与 `FaultSiteInfo`（含 `Site`）并由 07 `FaultRecord` **嵌入**；07 不再定义另一套 `FaultSiteInfo`/`Site` 字段；`FaultSink=void(*)(const FaultRecord&)` 由 07 安装；04 `classifyHostFault` 填 04 分类子结构。 | §4.1、§4.2、§4.3、§4.6、§4.7 |
| **P5 / A19（`FaultPolicy` + `state_thunk`）** | 07 明确定义 **`enum class FaultPolicy { Stage0_Terminate, Full }`**，是 12 `Mode` 的投影；映射：`Mode::Stage0`→`Stage0_Terminate`（默认 `CheckPolicy::Unchecked`，可显式 Checked）、`Mode::Full`→`Full`（默认 `CheckPolicy::Checked`）；04/03 helper 选择按 `CheckPolicy`；三者同投影。03 提供 **`void state_thunk(FaultSiteId site_id, GuestStateSnapshot* out)`** 调度器；07 按 `FaultSiteDesc.state_thunk_id != 0` 判定存在，用 `site_id` 调用；声明 `FaultSiteId`（03 `fault_sites` 索引 = 04 `Site.site_id`）/`StateThunkId`（03 `StateThunkDesc.id`）映射（`FaultSiteDesc.state_thunk_id`，0=无）；07 不再只保留 `state_thunk_id` 而无调度器。 | §4.1、§4.2、§4.5、§4.6、§4.7、§3.8 |
| **B3（搜索函数名）** | canonical 公共名改为 **`guest_dispatch_search(const GuestExceptionView&)`**；`search(view)` 保留为内部别名/简写；§4.2 接口表注明 06/08/11/12 调用 `guest_dispatch_search`（06/08 不需因名字再改；`call_filter` 仍按 P1 4 参）。 | §3.5.2、§4.1、§4.2、§4.3、§4.7 |
| **B4（非搜索终止入口）** | 明确 10 可调用 **`guest_trap(TrapKind::Other, ea, site_id)`**（非搜索 trap/终止：构造 `FaultRecord` 后转 `terminate_guest_fault`，不进入 `guest_dispatch_search`）与 **`guest_terminate(const FaultRecord&, const char*)`**（等价 `terminate_guest_fault`）；参数/日志/退出码合同（2/3/4，FB-D7）明确；不再留“07 非搜索终止入口待确认”。 | §4.1、§4.2、§4.6 |
| **已确认的其他项** | `FaultClass` 归 07；`FaultClassification`/`FaultSiteInfo`/`Site` 与 04 对齐并由 07 嵌入；`state_thunk` 调度器由 03 提供；`FaultPolicy` enum 已在 §4.1 定义；`guest_dispatch_search` 作为 canonical 名；06 仍独占 `GuestFrameDesc`/`GuestFrameNode`/`GuestScopeDesc` 定义。 | §4.1–§4.7 |

### 仍待确认 / 未处理（已冻结项不在此列）

- **06**：`GuestScopeDesc`/`GuestFrameDesc`/`GuestFrameNode` 的 owner 与 4 参 `call_filter` 签名已冻结；仍待实现：descriptor 生成规则与 push/pop RAII 位置、`call_filter` 的 guest 寄存器/establisher 准备、`throw_selected` 的 host 类型机制、`cpp_exception_view()` 字段、`raise_cxx_from_record` 的签名/返回值/默认 N 的 gate 形态（A32）、`0xE06D7363` 清理分工（A22 已定，仍需 06 实现）。
- **03**：A5 字段与 **P5 调度器 `state_thunk(FaultSiteId, GuestStateSnapshot*)`** 已冻结；仍待实现：`state_thunk` 的 SSA 精确可恢复性（P0-1）、非访存 lowering、host PC 表、栈探测/site landing pad、生成期 abort 边界。
- **11**：`__XcptFilter` 逐码 disposition 的实测（owner 11/09/06）；`__except1/2` 直接到达时的 trap/terminate；translator 替换时的 `SE_Exception` 等价 helper；`__CxxUnhandledExceptionFilter`/`___report_gsfailure`/`__call_reportfault`/`_abort`/`__invalid_parameter`/`__ExceptionPtr` 的路线；A/B 仅 B 为回退。
- **10**：`RaiseException` 参数/15 上限/last-error/返回语义、UEF 返回值的进程级语义、`TerminateProcess` 跨端映射（A28 未决部分）、shim boundary 实现（A25）。
- **05**：`eh_state*`/`fault_state*` 槽的实际字段/初始化/退出（A9 已在 07 侧落位）；PEB handle；TEB 数据对象；A25 的 noexcept 限定需 05/10 文本同步。
- **01/04/12**：01 的 `GuestEnvProfile` 段常量表/PEB/FLS 导出（A3/A10）；04 的 `FaultAccessClass`/`FaultClassification`/`FaultSiteInfo`（含 `Site`）/`FaultSink`/Mode（A2/P3/A19）落表与字段对齐；12 的 `Mode`/`CheckPolicy`/`FaultPolicy` 投影、退出码/日志字段落表（A19/A28/N11/N12）。
- **02**：translator/`RaiseException`/UEF 等 canonical ABI 条目（L2）的最终字段。
- **P0**：P0-1 SSA CONTEXT 可恢复性、P0-2 win64 arena 栈 VEH/SEH、P0-3 macOS 安全转移、P0-4 translator/SEH4 顺序（A1 的搜索模型需 P0-4 先验）；仍按 §8.2 执行。
- **用户/父级未决**：Stage 0 是否首阶段、完整预算/排期、精确 CONTEXT 若 P0-1 不可恢复时的降级、平台交付次序、异常码范围、UB 口径（非法指针）、filter `-1` state-apply、trap 安全转移 T-A 是否强制、`/EHa` 证据、AGERC/跨模块、`RaiseException` 的 `ExceptionAddress` 精确语义、PTD `+0x20C`、`0x47F8A5`/`SetUnhandledExceptionFilter` 第 4 处运行期确认。
- 本模块复核发现的**未解决风险**仍按 §8.1 R1–R14 跟踪；R6（CRT 落地细节）已改为“A/Keep/M1 已定，剩余细节待 11/09/06 落地”，不再是“CRT 翻译 vs 替换未定”。
