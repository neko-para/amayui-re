# cost-fault-bridge — 「完整 SEH/硬件异常语义」成本评估（2026-12-17）

> **slice B**：硬件异常 / OS SEH → guest 语义的桥 + per-thread translator / 异常运行时。
> 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，无 `dev` worktree）。
> 性质：**只读成本评估**；不是实现方案，不做产品裁决。所有数字是**增量估算**（相对新 lift 尚未实现、但底座与 C++ EH 翻译另有人做）。
> 口径：win x64 与 macOS arm64 **同等重要**；所有 guest 可见 Win32 都走 shim、不透传宿主；真线程（DirectSound + WinMM；WinMM shim 负责回调栈）已定；x87→double 已定；RTTI 已接受支持；签名以标准 x86 ABI 为准；验收不另设 oracle；AGERC 延后。
> 标签：`[已核]` = 本次读到/机械检查；`[推断]` = 由已核事实推出但未直接观测；`[估]` = 人日/置信度/范围；`[待核]` = 需运行期或另一平台实验。引用其他 slice 的结论时写清「报告说 / 本次复核」。

---

## 0. 结论摘要（预算先看这个）

| 口径 | 人日（单工程师，含实现+自测） | 中位 | 置信度 | 包含 / 不包含（详见 §1/§4） |
|---|---:|---:|---|---|
| **最小集 M** | **11–19** | ~15 | 低–中 | 仅 AV/非法指令（或显式 RaiseException）→ translator → `SE_Exception` → 译后的 `catch(SE_Exception)`；CONTEXT 只做最小/近似；显式访存检查；主线程；不含 FP/GS/SEH4 接缝/`exception_ptr`/宿主 trap |
| **中间档 M+**（可选） | **24–40** | ~32 | 低–中 | M + target 可达的 FP/GS/UEF 源 + SEH4 接缝（与 cost-eh 对接）+ 真线程生命周期（raw 线程、WinMM 回调）；CONTEXT 仍不作 15 字段全精确 |
| **完整集 F** | **40–71** | ~55 | 低 | 全部 target 可达硬件/OS 异常源 + 精确 15 个 CONTEXT 字段（需 base translator 配合）+ 宿主 trap 兜底 + `exception_ptr`/跨线程 + SEH4 优先级接缝 + 两端自测/文档 |

补充：

- **P0 去风险实验另计 3–6 人日**（建议前置，不计入上表）：两端各做最小的「故障捕获→安全转移」「translated code 故障点 guest 状态可恢复性」「SEH4/translator 先后」「arena 栈上的异常/回调」探针。若 P0 发现显式检查覆盖不了 target 可达源，F 取上沿；若 base translator 不给故障点契约，精确 CONTEXT 可能要另加 5–10 人日（应记到 base translator / cost-eh，不在本 slice）。
- **以上都不含**：基础翻译器（含访存 helper 生成、故障点元数据、非法指令/除法等 lowering）、C++ EH 元数据翻译、SEH4 scope/handler/filter 的翻译或替换、RTTI、ABI 签名、栈机制本身、线程/同步基础设施、CRT 启动/装载、产品级验收。这是**增量**口径。
- 最大的成本驱动（按影响排序）：
  1. **精确还原 15 个 CONTEXT 字段**（新模型里 guest 寄存器被 SSA 化/变成 host 值，故障点没有天然 guest 寄存器）；
  2. **宿主 trap 的安全转移点**（signal/VEH 里不能直接 throw；要么显式检查，要么做「改 ucontext/VEH context 后在正常上下文 throw」的实验）；
  3. **SEH4 filter 与 translator 的先后/内层优先级**（target 的 39 个 SEH4 帧中有 4 个直接捕 AV/非法指令、2 个 `__XcptFilter` 捕 FP；不能简单「有 translator 就调 translator」）；
  4. **per-thread/PTD/exception_ptr 生命周期**（raw CreateThread 线程、WinMM 回调、主循环安装/复位、启动期 `__ExceptionPtr`）；
  5. **双平台同价交付**（win x64 的 VEH/SEH 与 macOS arm64 的 signal/Mach 都要做；不能一端做另一端点「待核」）。

---

## 1. 范围定义

### 1.1 本报告说的「完整 SEH/硬件异常语义」是什么

按用户口径，指**目标程序在其 guest 可见语义下**，对下列硬件/OS 异常的处理与 Windows x86 目标一致：

1. **异常源**：硬件访问违例（AV，读/写/执行）、非法指令、断点/int3、单步、数据类型未对齐、整数除零/溢出、FP 异常码（target 实际会产生的：`0xC000008D/8E/8F/90/91/93` 等，经 `__raise_exc_ex`/FP 数学 helper/`__XcptFilter`）、栈溢出、GS 失败、非连续异常；以及 guest 显式 `RaiseException(code, flags, nargs, args)`。
2. **guest 可见的异常结构**：`EXCEPTION_RECORD`（0x50）、x86 `CONTEXT`（0x2CC）、`_EXCEPTION_POINTERS`、`SE_Exception`（0x33C = ER+CONTEXT+desc[0x20]）。结构内的值必须是 guest 形态（32 位指针/handle、guest EA），不是宿主 x64 结构。
3. **同样的判定顺序**：SEH4 filter、C++ frame handler 的 foreign 分支（→ translator）、C++ 异常码直达路径、`__XcptFilter`、UEF/terminate，按 target 的内层到外层顺序处理；translator 只在原目标会调它的地方调。
4. **同样的 per-thread 语义**：translator 存在 guest PTD `+0x80`、每 guest 线程一份、新线程不继承；主循环 `0x4122CE` 安装 / `0x41389C` 复位；worker 不安装。
5. **同样的异常对象/生命周期**：`SE_Exception` 拷贝、catch 对象物化、异常对象析构、`std::current_exception` / `exception_ptr` / rethrow 在 target 会走的路径上保持 guest 可见结果。
6. **两端同一 guest 合同**：win x64 与 macOS arm64 上 guest 看到的行为相同；平台差异只发生在 shim/宿主运行时内部。

**不是**「任意 x86 机器码的所有硬件异常都模拟」：新方案 §0 明确不要求模拟 UB 与编译器不会生成的任意指令序列。所以「完整」应以**目标二进制实际可达/期望的 SEH 行为**为界（target 可达源清单见 §2.3）；对任意 guest 代码的通用 SEH 不是本预算口径。

### 1.2 本 slice 包含

- 宿主故障/异常捕获的**接入层**：显式访存检查的「失败 → guest 异常」路径、宿主 trap（VEH/signal/Mach）兜底、故障点到 guest EA 的映射、安全转移点。
- guest x86 `EXCEPTION_RECORD` / `CONTEXT` / `_EXCEPTION_POINTERS` / `SE_Exception` 的构造与填充（含故障方向/地址、ER.ExceptionAddress）。
- translator 的调用与 **per-thread translator 状态**；translator 产出的 `SE_Exception` 抛到 host 异常运行时（由 cost-eh 接管 catch/展开）的接口。
- 显式 `RaiseException` 这一 guest 可见 Win32 API 的 shim、以及 FP/GS/UEF/terminate 等**异常源**的接线。
- per-thread 异常运行时状态：translator、当前异常/上下文、uncaught/nesting 计数、rethrow 标志、pending fault 等；与 guest PTD 字段的同步或替换决策。
- 真线程入口/退出/回调栈（DirectSound、WinMM）在**异常状态**层面的初始化/清理；raw 线程初始无 PTD、translator=NULL 的语义。
- `std::current_exception`/`exception_ptr`/rethrow 在异常状态层面的接口（是否由 host 等价实现接管，见 §7）。
- SEH4 **接缝**：硬件异常对象如何被 cost-eh 翻译出的 SEH4 filter/guard 看到；优先级/内层顺序；`0xE06D7363` 清理路径的接口。
- 双平台故障捕获实现差异、测试/探针/文档。

### 1.3 不包含（本 slice 不估）

- **C++ EH 元数据翻译**：`FuncInfo`/`UnwindMap`/`TryBlockMap`/`HandlerType` → host try/catch/cleanup/landing pad；同帧 cleanup+catch；共享 FuncInfo/handler 的按父函数生成；rethrow 与 exception object copy/dtor 的完整规则；`catch(SE_Exception)` 类型匹配与 catch 对象物化。→ **cost-eh**。
- **SEH4 scope table / handler / filter 的翻译（或替换）**：`__SEH_prolog4`/`__SEH_epilog4`、`0x4F1290`、`0x54Cxxx` scope record、14 个 filter 的语义、`_EH4_*` 的等价 host 实现。→ **cost-eh**。
- **基础翻译器**：指令 lowering、访存 helper 生成、函数边界、ABI、SSA、异常点元数据的具体生成方式。
- **RTTI**（`___RTtypeid`/`___RTDynamicCast` 的实现语义）、**ABI 签名推断**、**栈机制本身**（host 栈在 arena、TEB/栈界、guard、`__chkstk`）。
- **线程/同步基础设施**（CreateThread 真线程、句柄、等待、TLS/FLS 槽、线程上下文基础设施）；本 slice 只估异常状态/translator 在这些线程上的接线。
- **CRT 启动/装载/CRT 函数整体替换清单**（`_setlocale`、`_printf`、`__write` 等）；本 slice 只对这些函数在异常桥上的接缝负责。
- **AGERC**（延后）、COM/DirectShow 对象模型、验收 oracle、产品级错误消息验收。

### 1.4 与 cost-eh 的边界（一句话版）

**cost-eh 负责「异常怎么沿 guest 逻辑展开并被 catch/清理」；本 slice 负责「硬件/OS 异常怎么变成 guest 异常对象、在哪个线程/状态/顺序上交给它」。** 两者在「SE_Exception 对象 / catch 匹配」「SEH4 filter 与 translator 的顺序」「同一异常的清理/析构」「`exception_ptr`/`current_exception`」上有重叠；**建议接口见 §7，估算是按「cost-eh 提供这些共享件」假设的**。

---

## 2. 机制选项（事实 + 代价；不裁决）

### 2.1 宿主故障捕获

| 选项 | 已核事实 | 桥侧代价 / 风险 |
|---|---|---|
| **显式访存检查**（生成的访存 helper 先判 guest 有效性/权限/提交状态，失败时在正常 host 调用上下文里构造 guest 异常并 throw） | 新方案 §1.8 本来就要求访存走 arena+handle 的 helper；原型 `guest_rt` 的 `ld/st` 已对 committed 做边界检查，越界直接 abort/`_Exit` [已核·原型报告 §2.1；旧 AOT memory.cpp:1336-1353]。`seh-bridge` §1.6.1 把它列为选项 A：两端同构、不依赖 signal/VEH、确定性好 [报告说] | 两端共用一份逻辑（便宜）；但只覆盖经过 helper 的访问，非访存 trap（除零/FP/int3/栈溢出）要另外显式 lowering；与「UB 不要求模拟」的口径冲突，需要裁决「哪些本来属 UB 的访存也要变成 guest SE_Exception」；每次访问多检查（性能另计） |
| **win64 VEH / host SEH** | 目标 `_set_se_translator` 是 guest CRT 静态函数；宿主 win64 的 `_set_se_translator`/`CONTEXT` 是 host x64，不是 guest x86 [已核·seh-bridge §1.6.2]。目标 host 当前 AOT 的 VEH 只做诊断 `_Exit(3/4)`，没有可恢复语义 [已核·memory.cpp:914/978]。VEH 是内部实现，不是 guest 可见 Win32 来源（guest 可见 `RaiseException`/`SetUnhandledExceptionFilter` 仍必须 shim） | 需要在故障线程捕获、记录 fault/context/方向、区分 guest/host；handler 里不能 C++ throw；必须设计安全转移点；host x64 `CONTEXT` 不能直接当 guest x86；`__try/__except` 若包住 guest 入口，会先展开 host 帧，可能丢掉 guest 捕获/清理（[推断]）。两端只有这一端有现成机制 |
| **macOS arm64 signal**（SIGSEGV/SIGBUS/SIGFPE/SIGILL/SIGTRAP + `sigaltstack`） | 栈实验里 arena 栈 guard/未提交页命中是 **SIGBUS(10)**（不是 SIGSEGV）；同栈 C++ throw/catch 可行，但**异常不能跨手动栈切换**（负面对照 exit 134）[已核·stack-arena §1.3.3/§1.3.4]。当前 AOT 的 `segvHandler`（memory.cpp:1072）只装 SIGSEGV/SIGBUS、只诊断；POSIX 侧 guest 分支不打 ucontext [已核·seh-bridge §1.5] | signal handler 里不能 throw；要有每线程 alt stack、ucontext 读取（arm64）、guest/host 区分、安全转移；Mach exception 更底层但端口/权限/线程状态/回复更重，[待核]。栈溢出/guard 可能再次 fault，须单独处理 |
| **macOS Mach exception ports** | 无 SEH/TEB；Mach exception 通过 task/thread port 捕获 `EXC_BAD_ACCESS` 等，需设置端口、读取 thread state、回复 [已核·seh-bridge §1.6.3 列选项，未实测] | 机制更底层，但实现/生命周期/权限成本显著高于 signal/显式检查；[待核]，不建议作为最小集前提 |
| **宿主 SEH（win64 `__try/__except`）包住 guest 入口** | host x64 SEH 是表驱动、与 host C++ EH/unwind 交互；guest 的 `fs:[0]`/scope table 是 guest 内存/ABI [已核·seh-bridge §1.9.7] | 若在入口处捕获，会先展开到入口的 `__except`，无法保留 guest 内层翻译帧的 catch/cleanup 顺序；除非入口就是唯一安全点并接受偏差（[推断]）。不能替代 guest SEH 语义 |

**「安全转移点」是共同难点**（两端都适用）[推断]：

- 从 VEH/signal handler **直接 `throw` host C++ 异常不允许**：异常只会从 handler 自己的帧展开，不会沿 guest 帧。`seh-bridge` §1.6.1 第 5 条也明确要求「捕获 → 设 per-thread pending → 在安全点抛 / 或用宿主机制恢复」。
- 可选转移方式：
  1. **显式检查**：在正常 host 调用上下文里 throw（没有以上问题），代价是只有检查过的源能触发；
  2. **改 context/ucontext 落到恢复 stub**：trap 后把宿主 PC 指向一个正常函数 stub、SP 保持故障点栈，恢复执行后在 stub 里调用 translator/throw。这样不跨手动栈切换、保留故障点之上的 host 帧（可被 host unwinder 展开），但需要两端分别实验（win64 VEH 改 RIP/RSP；macOS signal 改 ucontext 的 pc/sp）。[待核]
  3. **`longjmp`/`siglongjmp` 到边界**：实现简单，但跳过中间 host 帧，guest 内层 catch/cleanup 不会执行，不能算完整语义（[推断]）；
  4. **每故障点/每函数 landing pad**：需要 base translator 配合；等于把安全点铺到每个可能故障点，成本高但与 SSA 不冲突。
- **栈溢出**：目标没有 `_resetstkoflw`（seh-bridge §1.4.2 的 grep 无）；guard 页 fault 在 macOS 是 SIGBUS。完整语义要么把栈溢出交给 handler/UEF，要么明确 abort/终止；arena 栈不自动增长 [已核·stack-arena §0/§1.3.3]，因此栈溢出恢复本身不现实，建议预算里按「捕获/诊断 + 显式终止」而非「可恢复」来估。

**代价对照**：显式检查的桥侧成本最低、两端可共代码，但把「故障点/guest 状态」契约推给 base translator；trap 兜底可覆盖不经过 helper 的硬件 trap，但两端各写一套、安全转移点未证、且与 host C++ EH 的栈/帧模型要协调。完整集在预算中按「显式检查为主 + 至少一个平台的 trap 实验结论」计；若要求 trap 覆盖全部源，取上沿。

### 2.2 guest `EXCEPTION_RECORD` / `CONTEXT` 与 translator

**已核事实（引用报告 + 本次抽看字节）**：

- 异常结构：`EXCEPTION_RECORD` 0x50、x86 `CONTEXT` 0x2CC、`SE_Exception` 0x33C（ER + CONTEXT + `desc[0x20]`）[已核·seh-bridge §1.1.3；本次 `node tools/disasm.mjs --at --ea 0x4539B0 --lines 35` 看到 `sub_4539B0` 拷贝 `0xCF` 个 dword = 0x33C、`sub_453830` 复制 `0x14`+`0xB3` 个 dword = 0x50+0x2CC]。
- `desc[0x20]` 不是 translator 填的：`sub_4539B0` 只从栈缓冲区 `rep movsd` 0x33C（有效拷贝 0x31C，尾部 0x20 在原栈缓冲区里未初始化；原型报告 §4.1/§6 也记录）；catch handler 里才调 `sub_4538B0` 写异常码名（本次 `disasm-fn.mjs callers 0x4538B0` 见 `sub_429460` ×1、`sub_43E9F0` ×12，另有 `0x413765` 调用；均在 catch handler 路径）。[已核]
- **14 个 catch(SE_Exception) handler 全部读同一组 15 个 CONTEXT 偏移**：`0x8C/0x90/0x94/0x98/0x9C/0xA0/0xA4/0xA8/0xAC/0xB0/0xB4/0xBC/0xC0/0xC4/0xC8`（GS/FS/ES/DS/EDI/ESI/EBX/EDX/ECX/EAX/EBP/CS/EFLAGS/ESP/SS）；**不读 EIP（0xB8）**、不读 `ContextFlags`；`ExceptionAddress` 来自 ER `+0x0C`，AV 方向和地址来自 ER `+0x14/+0x18` [已核·seh-bridge §1.1.4/§1.2]。
  - ⚠ 原型报告 §4.3 说 handler「读 CONTEXT 的 Eip/Esp/Esi/Ebp」；独立复核（seh-bridge 的逐条扫描）显示**不读 Eip**。本报告采用 `seh-bridge` 的逐条结果；差异本身说明「需以逐条扫描为准」。
- translator 本体：忽略 code 参数，复制 ER+CONTEXT，以 `__TI1?AVSE_Exception@@` 调 `__CxxThrowException` [已核·seh-bridge §1.1.2]；`sub_4539B0` 是普通 guest 函数，在新模型里它是**被翻译的 guest 代码**（由 base translator 翻），不是本 slice 要重写的业务函数。
- 调用链：`FindHandlerForForeignException`（`0x4F03C2`）从 PTD `+0x80` 取 translator，非空且不是 CLR 码则调 `_CallSETranslator`（`0x4E70FD`）→ `translator(code, &{ExceptionRecord, ContextRecord})`；`0xE06D7363`/`0x80000026` 不走 foreign 分支；`EHFlags & 1` 的帧跳过（`0x4F089C`）[已核·seh-bridge §1.3.1]。
- 主循环安装/复位只有 `0x4122CE`/`0x41389C`；worker/线程 start 不安装；`_threadstartex` 不复制 `+0x80` [已核·seh-bridge §1.3.3；tls-lifecycle §1.4.1]。

**CONTEXT 的 15 个字段在新模型里的来源**（核心成本）：

| 字段组 | 目标是否用于控制流 | 新模型可选来源 | 代价 |
|---|---|---|---|
| `ER.ExceptionAddress` / `CONTEXT.Eip` | ER 只用于格式化 `EXEC_ADDRESS`；15 个 catch handler 不读 CONTEXT.Eip [已核] | 显式故障点：编译期 site id（guest EA）；trap：host PC→guest EA 表 | site id 便宜（传给 helper 的常量/每线程当前 site）；trap 映射要额外表/调试信息（2–4 人日） |
| `ESP`/`EBP` | 仅错误文本（15 字段打印） | host 栈若在 arena：可用 host SP/FP 近似；guest EBP 在 SSA 后不一定存在 | 近似便宜；精确要 base translator 保留/物化（5–10 人日，跨 slice） |
| `EFLAGS` | 仅错误文本 | 按需 SSA 化后的 EFLAGS 可能不可恢复 | 近似/置 0 便宜；精确要 flags checkpoint |
| `EAX..EDI`（GPR） | 仅错误文本 | SSA 值；故障点可能已死/未物化 | 近似（0/最近值）便宜；精确要 shadow 或 per-site 元数据 |
| `CS/SS/DS/ES/FS/GS` 段选择子 | 仅错误文本 | guest 无真 TEB/段（无 `fs:2C`）；可按 guest 模型给常量 | 便宜（常量/近似） |
| `EIP`/`ContextFlags` | 目标不读 | — | 低 |

选项/代价（不裁决）：

- **A. 近似/最小 CONTEXT**：ER 的 code/address/AV 方向+地址和 `CONTEXT.Eip/Esp` 尽量填；其余 15 字段中的 GPR/EFLAGS/段填 0/合成常量，登记「错误消息中的寄存器值不可信」。代价低（约 2–4 人日），控制流不变；失去的是错误文本里的寄存器/标志显示（catch handler 会格式化，可能显示给用户）。
- **B. 维护 shadow guest 寄存器状态**：在每线程/每函数保留 guest GPR/ESP/EBP/EFLAGS，故障点直接读。实现相对简单（3–5 人日），但与新方案「取消 guest 寄存器状态/SSA」冲突、全程序开销大、且要决定哪些值是真的（已死寄存器在 guest 也可能是垃圾）。[推断]
- **C. 逐故障点检查点（checkpoint）**：base translator 在可能 fault 的访问/指令处保留所需值（或生成 site metadata，让桥按 SSA 值恢复）。代价落在 base translator（5–10+ 人日）与本 slice 的接口/测试（2–4 人日），但最符合新模型。需要 P0 验证 SSA 值在故障点是否可恢复。
- **D. 按需重建**：只对 translator/错误路径（按函数/站点）重建，需编译期映射到 host 栈位置/恢复点。代价取决于 base translator，风险类似 C。
- 对 target 的 15 个字段，**精确**主要影响错误文本，不影响是否 catch；因此存在「先近似、以后补齐」的切分（见 §4）。但若用户把完整语义定义为出错时显示与目标一致，则 A 不够，要走 B/C/D。

**故障点/方向/地址的合成**：

- 显式 helper 天然知道「guest handle、访问大小、读/写/执行、越界/未提交」；这些映射到 ER `ExceptionCode=0xC0000005`、`NumberParameters=2`、`ExceptionInformation[0]=0/1/8`、`[1]=fault guest EA`（[已核] 目标 handler 读 `+0x14/+0x18`；`sub_453880/sub_453890`）。需要 base translator/helper 把访问信息传给桥（或每个访问站点给常量）。
- trap 路径从 host `siginfo`/`EXCEPTION_POINTERS` 得 fault address、access 类型（macOS 需要 `si_code`/`mcontext` 判断读/写；x64 VEH 的 `ExceptionInformation`），再映射回 guest EA；host fault 地址可能是 `base+handle`，需减基址；指向 host 内部（shim/运行时）的 fault 必须区分，不能当作 guest 异常（否则 guest catch 会吞掉 host 错误）。
- ER 的 `ExceptionAddress` 必须是**guest 指令 EA**，不能是 host PC；AV 的 fault address 必须是 **guest EA**（32 位 handle 语义），不能把 host 指针写进 guest 结构 [已核·seh-bridge §1.6.1]。

**translator 调用与「只在正确的帧调」**：

- 目标语义：translator 不是由 `RaiseException` 直接调用，而是 C++ frame handler 的 foreign 分支在搜索 try 时调用；`EHFlags&1` 的帧跳过；translator 每个有 try 的帧调用一次（文档），但目标 translator 无副作用且总是 throw [已核·seh-bridge §1.3.1/§1.3.2；MS 文档口径]。
- **便宜路径**：故障点判断 per-thread translator 非空，直接以 `(code, EP)` 调 translator；它抛 `SE_Exception`，host unwinder 去匹配 `catch(SE_Exception)`。对主循环而言，translator 的安装括号 `0x4122CE..0x41389C` 与 `sub_412290` 的 try 几乎重合；若故障在 main loop 的try范围内，直接调用与「在第一个有 try 的帧调用」在控制流上等价（translator 无副作用）[推断，需核]。
- **精确路径**：cost-eh 的 translated frame/landing pad 在每个对应 guest C++ frame handler 的位置调用桥的 `maybeTranslate`/使用 per-frame 标志，跳过 `EHFlags&1` 帧，并让 SEH4 filter 先于/按内层顺序执行。代价更高，但能保留 `/EHs` 帧、SEH4 内层 filter、以及「没有 try 帧时不应调 translator」的差异。
- **差异**：便宜路径会把本应被内层 SEH4 filter 接走的 AV（例如 `___RTtypeid` 内的 AV）直接变成 `SE_Exception`；若 target 的 SEH4 filter 先接走，控制流/错误文本会不同。主循环内 translator 通常非空，所以这是一个真实的可观察差异 [推断]。
- 结论（事实/选项）：**translator 调用本身和 `SE_Exception` 对象很小；成本主要在「在哪一层判断 translator / 谁先接」**。这需要与 cost-eh 的 landing pad/SEH4 守卫接口协同。

**translator 之后进入 guest C++ EH 的接口**：translator 的 `__CxxThrowException` 由 cost-eh 映射为 host throw；`SE_Exception` 类型描述（`__TI1?AVSE_Exception@@`）与 828 字节对象在 guest arena；catch 匹配/对象复制由 cost-eh；本 slice 负责让 translator 的调用与对象构造发生在正确线程/状态，并保证对象布局/内容。原型 T7 只做了合成 `_EXCEPTION_POINTERS` 的 `dispatch_seh`，没有真实硬件异常 [已核·prototype §4/§5；未触发真实 fault]。

### 2.3 异常源、`__XcptFilter`/FP/`__except1/2`、SEH4 filter 的优先级与接缝

**已核的 target 事实**：

- `RaiseException` IAT `0x51D1DC` 的 4 个调用点：`0x47F8A5`（AV，静态死分支）、`0x4E8AB0`（`_CxxThrowException`，`0xE06D7363`，由 cost-eh 替换）、`0x50567A`（FP 码）、`0x50C5A9`（`exception_ptr` 重抛）[已核·seh-bridge §1.4.1]。
- `__except1/2` 是 FP 数学 helper（`_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`），不是 SEH4 filter；它们调 `__raise_exc_ex` 抛 FP 码 [已核·seh-bridge §1.9.5]。
- 39 个 SEH4 帧（38 个 `__SEH_prolog4` + 1 个 inline `0x505240`）、47 条 scope record（14 filtered + 33 cleanup）；全部在 CRT/STL/ConcRT；无业务 `sub_*` 自有帧；共享 handler `0x4F1290` 不调 translator，除 `0xE06D7363` 特判（`__IsNonwritableInCurrentImage` + `___DestructExceptionObject`）外按 filter 处理 [已核·seh-bridge §1.9.2–1.9.4]。
- 直接捕 AV/非法指令的 filter：`___RTtypeid`（AV）、`___RTDynamicCast`（AV）、`___set_fpsr_sse2`（AV 或 `0xC000001D`）、`__IsNonwritableInCurrentImage`（AV）；`__XcptFilter` 捕 FP/signal 码（`__callthreadstartex` 与 `___tmainCRTStartup` 帧）[已核·seh-bridge §1.9.4]。
- SEH4 handler≠translator：translator 由 `__CxxFrameHandler3`/`__FindHandlerForForeignException` 调；SEH4 filter 直接检查 code。两条是并行的 handler 路径；AV 落在有 filter 的 CRT 函数里会先被 SEH4 接走 [已核·seh-bridge §1.9.7]。

**在 target 的 fs:[0] 链上，内层记录先于外层**；C++ frame handler 与 SEH4 记录交错。新模型把帧变成 host 帧后，host unwinder 的展开顺序必须映射为 target 的嵌套顺序；这在 cost-eh 的结构化/landing pad 翻译里决定，本 slice 需要提供「异常对象能被 SEH4 守卫和 translator 路径看到」以及优先级接口 [推断]。

**选项**：

1. **统一 `GuestHardwareException` 对象**（携带 code/ER/CONTEXT/flags/fault 信息）作为 host throw 类型；SEH4 守卫、C++ catch/translator 路径都识别它。这样顺序由 cost-eh 的 host 结构（host try/catch/守卫）自然给出，语义最接近 target；本 slice 成本在构造/对象生命周期/`maybeTranslate`，但要求 cost-eh 配合。
2. **故障点直接调 translator**（见 §2.2）：实现便宜，但绕过 SEH4 内层 filter/`EHFlags` 细节；适合最小集，全语义不够。
3. **由本 slice 先走一遍 guest 的 SEH4/translator 判定再 throw**：需要重现 fs:[0] 链或等价表，和新方案「不维护 guest SEH 链」冲突；不建议（[推断]），除非 cost-eh 的翻译不覆盖这些 frame。
4. **替换 CRT 函数**：把 `___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage`/`__XcptFilter`/`_setlocale`/`_printf` 等替换为 host 等价实现，把它们的 filter 语义写进替换物；这样不需要逐帧 SEH4 翻译，但替换物必须保持 filter 的 **可观察行为**（AV 时转成返回值/错误而不是崩溃）。这属于 cost-eh/CRT 替换决策；本 slice 只要求替换物与桥的异常对象/线程状态一致。

**`0xE06D7363` 清理接缝**：SEH4 handler 在 C++ 异常码时调 `___DestructExceptionObject`（经 `__IsNonwritableInCurrentImage`）并可能执行 `__finally`；这在 target 是**异常对象清理**，不是 translator。新模型由 host 异常对象生命周期 + cost-eh 的 cleanup 表处理；本 slice 负责让 translator 产生的 `SE_Exception` 与 host 异常对象是同一个逻辑异常、`ExceptionRecord`/`ExceptionCode` 保持可判，避免重复析构或漏析构 [已核路径 + 推断]。若 cost-eh 把 `___DestructExceptionObject`/`__finally` 也替换掉，需契约 §7。

**FP 源**：x87→double、默认 fenv 后，x87/SSE 不会自然产生 target 的 FP 异常码；target 的 FP 异常来自 CRT math helper 的显式 `__raise_exc_ex`/`__XcptFilter` 路径 [已核·seh-bridge §1.4.1/§1.9.5；fp-rounding 报告说未保留 x87 CW/默认 fenv]。因此「完整 FP 语义」本质上是**是否保留/替换这些 CRT 数学/signal helper，并让它们产生正确的 FP 码/SE_Exception**；若数学函数整体用宿主 libm 替换，FP 码路径会消失，需要显式偏差或补齐显式检查（成本较低但语义取舍大）。若要求完整，需在 `__raise_exc_ex`/`__XcptFilter`/`__except1/2` 或替换物上做（约 2–4 人日 + 与 CRT 替换决策耦合）。

**GS/UEF/终止**：`___report_gsfailure`（`0x4F0F4F`）走 `SetUnhandledExceptionFilter`/`UnhandledExceptionFilter` 后 `TerminateProcess`，不是 SEH 链，也不是 translator [已核·seh-bridge §1.4.2]；`__call_reportfault`/`_abort`/`__invalid_parameter` 类似；`SetUnhandledExceptionFilter` 3 个 `FF 15` 调用点、`UnhandledExceptionFilter` 2 个（审计说 4 处未复现，[待核]）。这些路径的 guest 可见结果主要是终止/错误消息；若无 oracle，可先以 host fatal/终止 + 诊断近似，成本 1–3 人日；完整则要复现 guest UEF 回调（`__CxxUnhandledExceptionFilter` 只在 C++ 码时 terminate）和终止码。

### 2.4 每线程 PTD/TLS/translator 生命周期

**已核事实**：

- PTD 0x214 字节、guest `__calloc_crt` 分配；正常主线程 `__mtinit`、CRT 线程 `__beginthreadex`、任意线程懒分配 `__getptd_noexit` 三条路径；`__initptd` 初始化；`_freefls`/`__freeptd` 释放 [已核·tls-lifecycle §1.2.1]。
- 异常相关字段：`+0x80` translator、`+0x88` 当前异常记录、`+0x8c` 当前 context、`+0x90` uncaught/nesting、`+0x94` 异常规格、`+0x98` 待析构异常链、`+0x20c` rethrow/catch 标志；直接读 PTD 的 39 个函数全是 CRT/ConcRT，没有业务函数 [已核·tls-lifecycle §1.2.2]。
- 主线程安装/复位仅 2 点；新线程不继承 `+0x80`；raw CreateThread 的 DirectSound 线程（`0x4B5FE4`/start `0x4B5AA0`）、WinMM 回调（`0x4CFB61`/fptc `0x4D5E40`）、DShow 线程（`0x40261A`）初始没有 PTD；MF/`__beginthreadex` 才走 `_threadstartex`，仅 WMV/MP4 [已核·tls-lifecycle §1.4/§1.2；threads §5.4]。
- `std::current_exception` 的 `_CurrentException` 读 PTD `+0x88/+0x90`；**启动期 `_InitBadAllocException`/`_CopyException` 不读 PTD**，且每次启动无条件执行；`exception_ptr` 是 guest 堆 `0x54` 字节 shared_ptr 形态，可跨线程转移 [已核·rtti-exception §1.4/§1.5；tls-lifecycle §1.4.2]。
- 当前 AOT 没有宿主持久 PTD/translator；`FlsAlloc` 回调参数被丢弃（`_freefls` 不执行），主线程/feeder/winmm 的 TLS 数组情况不同 [已核·tls-lifecycle §1.5]。新方案是真线程，不能照搬。

**选项**：

- **Option T1：保留 guest CRT 的 `_set_se_translator`/`std::current_exception`/`__getptd` 等，PTD 继续是 guest 内存对象**。桥在故障线程读 guest PTD `+0x80`（或每线程 shadow），在 host throw/catch 时同步 `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`，线程退出走 guest FLS 回调/`__freeptd`。优点：guest 现有 CRT 代码无需重写、`current_exception` 可直接工作；缺点：故障路径可能要访问/分配 guest 内存/FLS（在 trap 上下文不安全）、需要 guest FLS/TLS/线程退出顺序、字段同步点多；成本估算 5–9 人日（不含线程/TLS 基础设施）。
- **Option T2：替换这些 CRT 函数为 host 等价运行时，translator/异常状态放 host `thread_local`**。优点：桥简单、per-thread 清晰、不依赖 guest PTD；缺点：`std::exception_ptr` 的对象布局/返回给 guest 的 `shared_ptr` 需兼容、`__ExceptionPtr` 启动路径需替换、guest 可见行为要逐项对齐；成本：桥侧 2–4 人日 + cost-eh/CRT 替换成本（不计入本 slice）。
- **混合**：translator 用 host thread_local（shim `_set_se_translator`），`current_exception`/`exception_ptr` 若 guest CRT 保留则只同步需要的字段；需明确哪些函数替换。

**线程生命周期**：

- 每个 guest 线程（主线程、DirectSound feeder、WinMM 回调、DShow 若支持）都要有独立异常状态：translator 默认 NULL、当前异常、pending fault；**不能继承主线程 translator** [已核·`_threadstartex` 不复制，[推断] raw 线程 NULL]。
- raw CreateThread 的线程若 guest 代码调用 `__getptd` 会懒分配 PTD；新模型若真线程 1:1，线程入口 wrapper 要先建立异常状态/必要时 PTD；线程退出要按 target 语义跑 FLS 回调（如果 shim 导出 Fls*，`__mtinit` 会走 FLS 路径；若不导出 Fls*，target 走 TLS fallback、没有 FLS 回调 ⇒ PTD 释放语义不同）[已核·tls-lifecycle §1.6.2；当前 AOT 日志走 FLS]。
- WinMM 回调栈：回调在 timer 线程执行，target 回调无 translator、无 EH 序言；若在回调内发生硬件异常，target 会 UEF/终止而不是被主循环 catch。新模型必须让回调在**它自己的 guest 栈/上下文**上运行，且异常不能跨「宿主线程 → 回调 guest 栈」的手动切换；边界处要么捕获后终止/有明确定义，要么让回调不切栈（取决于栈方案）。成本 2–4 人日（不含 WinMM 线程服务本身）。
- DirectSound feeder 类似：raw 线程、无 translator；其实现通常只做音频填充，不应依赖主线程异常状态。

**`std::exception_ptr` / 跨线程**：

- 若保留 guest `__ExceptionPtr` 代码：host throw 必须在 guest 侧构造/保存 `EHExceptionRecord` 才能让 `__ExceptionPtr::_CurrentException` 拿到；当前异常经 `+0x88/+0x90` 读取；跨线程转移是 guest shared_ptr 语义。若替换为 host `std::exception_ptr`：guest 返回的 `shared_ptr<__ExceptionPtr>` 类型/layout 要由 host 替换层维持，或所有 `std::current_exception`/rethrow 调用都被重定向。**这是与 cost-eh 最重的重叠项之一**。本 slice 的成本按「host 运行时接管 + 桥提供当前线程异常状态」估 3–6 人日；若保留 guest 实现则加 2–4 人日。
- 启动期 `_InitBadAllocException` 无条件执行；若其代码仍被翻译，必须能工作（不读 PTD 读 guest `__ExceptionPtr`/ThrowInfo 构造）；若替换，需启动期注入等价的 `bad_alloc` exception_ptr 状态。**不能因为「业务没直接调 current_exception」就跳过** [已核·rtti-exception §1.4；tls-lifecycle §1.4.2]。

### 2.5 栈在 arena 的约束、host C++ EH 与 guest SEH 的分层、跨 shim/回调

- **同一栈内可传播、不能跨手动栈切换**：macOS arm64 实测：arena 栈内 17 层 throw/catch 与 host shim 回调可工作；在 arena 栈内 throw、catch 在切换外 ⇒ `libc++abi: terminating due to uncaught exception`、exit 134 [已核·stack-arena §1.3.3/§1.3.4]。win64 的异常/SEH 在 arena 栈上行为 **未测**（W 矩阵）[待核]。
- **含义**：本 slice 的故障/异常桥不能把「手动 SP 切换」放在异常传播路径中间。如果 guest 函数/回调/线程入口入口处切换栈，那么该入口要么是 try/catch 边界（异常在边界内被处理），要么不能跨越。尤其：
  - 从 host 线程（WinMM timer、DirectSound）进入 guest 回调若切到 guest 栈，guest 异常/硬件 fault 必须在**该栈内**处理或终止；不能传播回 host 线程的栈再被主线程 catch（本来也不跨线程）。
  - shutdown/清理/异常处理中的栈切换也要避免；信号 altstack → 恢复 stub 的 SP 选择要回到 faulting 栈（见 §2.1）。
- **host C++ EH 与 guest SEH 分层**：新方案用 host unwinder 承担逐帧展开；guest SEH 语义（filter 的 3 值返回、`__except` 继续执行、`__finally`、`/EHa` catch(...) 接 foreign）必须由 cost-eh 翻译成 host 结构/守卫。本 slice 提供一个统一的 guest 异常对象/类型，**不能让 host 自身的异常被 guest `catch(...)` 误接**：proto §7.9 已指出 shim 里的 host `std::bad_alloc` 会被 guest `catch(...)` 吞；需要异常类型隔离与 shim 的「不抛/转换/noexcept」契约 [已核·prototype §7.1#9；推断]。
- **跨 shim**：所有 guest 可见 Win32 API（`RaiseException`、`SetUnhandledExceptionFilter`、`UnhandledExceptionFilter`、`Tls*`/`Fls*`）在两端都是 shim；shim 内部可以调用宿主 VEH/signal，但不能把宿主异常/指针暴露给 guest。`RaiseException` 本身是异常源，不是普通返回；其 shim 应把 code/flags/nargs/args 转成 guest 异常对象，通过 host 展开交给 SEH4/translator/C++ catch。旧 AOT 的 `Seh` 状态机（630 行）是「沿 guest fs:[0] 链调 handler」的模型；新方案如果不保留 guest fs:[0] 链，**不能用它做运行时分发**（只能参考布局/语义）[推断]。
- **跨 shim 的翻译器调用**：translator 是 guest 代码，由 host 调用；其内部 throw/cleanup 与 host unwind 在同一栈；shim 栈帧需要可展开（或明确的边界合同），否则 host unwinder 穿不过。若 shim 是在非 arena 栈上被调用，异常传播要保证栈一致。成本在 P6 中计 1–3 人日。

### 2.6 两端实现差异与公共部分

| 维度 | win x64 | macOS arm64 | 公共部分 |
|---|---|---|---|
| 硬件故障捕获 | VEH / host SEH；host x64 `CONTEXT`；TEB/FS | signal（SIGSEGV/SIGBUS/SIGFPE/SIGILL/SIGTRAP）+ `sigaltstack`/`ucontext`；Mach exception 可选；无 TEB/SEH | 故障记录、线程状态、guest 结构、异常对象、语义判定 |
| 故障点→guest EA | host PC 映射/显式 site；VEH 的 `ExceptionAddress`/context | ucontext PC / siginfo；显式 site | 同一 site 表/接口 |
| 宿主栈 | OS 栈在 arena 的 win64 未测（TEB StackBase/Limit/DeallocationStack）[待核] | arena 同栈子集已实测，异常不跨手动切换 | 「不跨切换、回调边界」设计 |
| 宿主 C++ EH ABI | MSVC x64（`_CxxThrowException`/表驱动） | Itanium/libc++abi（`__cxa_*`/DWARF） | 统一 guest 异常类型/句柄；不依赖宿主 `type_info` |
| 平台系统组件 | 不得用 host `_set_se_translator`/host SEH 作为 guest 语义来源 | 无 SEH/TEB，必须自建 | 所有 guest Win32 走 shim；平台差异只在 shim/宿主设施内部 |
| 栈页/基址 | 4G 对齐 arena 可 `VirtualAlloc`（原型成功）[已核·审计附件/未复跑]；TEB 字段需正确设置 | `0x100000000` 不可用，需 `0x300000000` 候选/对齐申请；16 KiB 页；页提交粒度影响 fault 观察 [已核·stack-arena] | 基址不能硬编码；显式提交/权限判断 |

**公共代码占比** [估]：guest 结构/异常对象/translator 状态/优先级/线程生命周期/测试契约约 70–80%；平台故障捕获/安全转移/宿主 API 约 20–30%。把平台部分写成内部接口（`HostFaultCapture`/`HostThread`），两端各自实现，guest 语义共用。

### 2.7 哪些可以先用显式 abort/偏差顶住；何时翻译 vs 替换 CRT 函数

**可以暂缓、但必须写清偏差的项**（不裁决，仅给影响与边际成本）：

| 项 | 若暂缓的处置 | 失去的 target 行为 | 边际成本（若以后补） |
|---|---|---|---:|
| worker 线程（raw CreateThread/DirectSound/WinMM）上的硬件异常 | translator=NULL（正确）；捕获后直接 abort/终止（模拟 target 无 handler 的 UEF/terminate 近似） | target 的 UEF/`__XcptFilter`/异常消息/清理；但 target 这些线程本来多数无 EH，实际接近终止 | 1–3 人日（若无需 SEH4 恢复） |
| FP 异常源 | 默认 fenv + 替换/不保留 CRT FP raise → 不产生 FP SE_Exception；记录偏差 | `__raise_exc_ex`/`__except1/2`/`__XcptFilter` 的 FP Code/消息/信号处理；错误路径 | 2–4 人日 + CRT 替换决策 |
| GS 失败 / `__call_reportfault` / `_abort` / `__invalid_parameter` | host fatal/terminate + 诊断；不实现 guest UEF 回调 | target 的终止码/UEF 回调/错误消息；正常路径不应触发 | 1–3 人日 |
| int3（`0x4EF312`，Concurrency stub，静态 dead） | 遇到即断点/abort | 仅防御性 stub；无已核正常路径 | <1 人日 |
| 栈溢出 | 捕获/诊断 + 终止；不恢复 | target 无 `_resetstkoflw`，本身不恢复；失去 `__XcptFilter`/UEF 细节 | 1–3 人日 |
| SEH4 filter 接缝（AV/非法指令/FP 的直接 filter） | 若 CRT 函数被替换，替换物需自行处理 AV；若不替换，AV 可能错进 translator/abort | `___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 的 AV 处理、`__XcptFilter` 的 FP 处理；错误路径 | 3–6 人日（依赖 cost-eh/CRT 替换） |
| 精确 15 个 CONTEXT 字段 | 近似/置 0（见 §2.2 A） | 错误文本里的寄存器/段/EFLAGS；控制流不变（target 15 字段只用于格式化） | 4–8 人日（+ base translator 契约） |
| `std::current_exception`/`exception_ptr` | 只保证启动期/替换路径；PPL `_RaisedException` 的异常路径可先不支持 | WMV/MP4 条件路径与启动期 `__ExceptionPtr` 语义；启动无条件初始化必须处理，不能简单跳过 | 3–6 人日（+ cost-eh 对象模型） |
| 显式 `RaiseException`（4 点，含 FP/异常重抛） | 若 CRT 相关函数被替换，只有 dead AV 点需要；可先不接 | FP/exception_ptr 重抛的 SEH 语义；`0x47F8A5` 静态 dead | 1–3 人日 |
| WinMM 回调栈 | 不实现 WinMM 或触发即 abort | WinMM 定时器回调的正常执行（当前 AOT 正常路 0 次 arm，条件路径） | 2–4 人日（本 slice 异常面；不含 WinMM 服务本身） |

**翻译 vs 替换 CRT 函数的判断点（事实/代价，不裁决）**：

| 函数/组件 | 为什么是判断点 | 翻译的代价/风险 | 替换的代价/风险 |
|---|---|---|---|
| `_set_se_translator` (`0x4E8C80`) | guest CRT 函数，写 guest PTD `+0x80`；每线程；返回旧值 | 保留 guest PTD/TLS/FLS 路径；桥要读 PTD 并在 trap 危机下避免分配 | shim 到 host `thread_local`；需保证 guest 可见返回/失败语义、不继承；成本低（2–3 人日） |
| `_CallSETranslator` (`0x4E70FD`) / `FindHandlerForForeignException` (`0x4F03C2`) | guest C++ EH 运行时的一部分；规则简单但调用点与 frame 搜索绑定 | 若保留，需要每帧/每 EH handler 调度、`EHFlags`、PTD 读取，与 cost-eh 的 host EH 并行 | 由 cost-eh 的 landing pad/守卫接管；本 slice 提供 `maybeTranslate`；推荐方式（但需接口） |
| `__CxxThrowException` (`0x4E8A6E`) | `_CxxThrowException` 内部通过 `RaiseException(0xE06D7363)`；新方案已定为 host throw | 若保留，要支持 `0xE06D7363` 的 SEH 路径/异常对象/展开，代价大且与 guest EH 元数据翻译重复 | 由 cost-eh 替换为 host throw；translator 的 SE_Exception 也走它；本 slice 只需保证对象/类型 |
| `RaiseException` (IAT `0x51D1DC`) | guest 可见 Win32 API；4 个调用点 | 不能透传 host；需要在 host 层重现 guest 异常派发/translator/SEH4 | 必须 shim；本 slice 负责 |
| `__XcptFilter` (`0x4FA18A`) / `__except1/2` (`0x505AF0`/`0x505BBA`) | CRT 的 FP/signal/数学错误路径；target 的 FP 异常码来源 | 翻译则要保留 guest 数学 helper/信号语义、PTD 状态；与 x87→double 的偏差耦合 | 替换 libm/signal 处理会丢 target FP 码语义；需显式偏差或显式检查 |
| `___report_gsfailure` (`0x4F0F4F`) / `__call_reportfault` (`0x4F142E`) / `_abort` | 非 SEH 的终止/UEF 路径 | 翻译则要模拟 GS/UEF/终止码；不是 translator | host fatal/终止近似；成本低，偏差可登记 |
| `SetUnhandledExceptionFilter`/`UnhandledExceptionFilter` | guest 可见 Win32；目标装 `__CxxUnhandledExceptionFilter` | 必须 shim 并调用 guest 回调；不能透传 host | 需要 guest callback 调用/线程上下文；与本 slice 的 unhandled 路径协同 |
| `___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` | 含直接捕 AV/非法指令的 SEH4 filter；在 CRT 里正常/错误路径可达 | 翻译其 SEH4 filter/cleanup 是 cost-eh 的大项 | 替换为 host 等价实现需保留 filter 可观察行为；可能减少 SEH4 接缝成本，但需与 RTTI/FP 语义对齐 |
| `std::current_exception`/`__ExceptionPtr::_CurrentException`/`_RethrowException` | 读 guest PTD `+0x88/+0x90`；启动期 `_InitBadAllocException` 不读 PTD | 保留则要同步 guest PTD/guests shared_ptr/ThrowInfo；与 cost-eh host 异常对象双轨 | 替换为 host exception_ptr；需保持 guest 返回的 `shared_ptr<__ExceptionPtr>` 对象/类型兼容；由 cost-eh 主导 |
| `RtlUnwind` | guest EH 运行时 primitive，不是异常源 | 若保留 guest EH 运行时需要 guest SEH 链/上下文；新方案已不翻译 guest EH 运行时 | host unwinder 接替；若还有翻译的 guest SEH4 代码调用它，需 cost-eh 映射/替换 |

**建议的最小集切法**：只做「显式内存故障 → ER/CONTEXT 近似 + translator（主线程，host thread_local）→ `__CxxThrowException`/host throw → cost-eh catch(SE_Exception)」；不动 guest C++ EH 运行时/SEH4/C++ 码路径。其余用显式 abort/偏差顶住（见 §4）。完整集再把上表逐项补全。

---

## 3. 工作分解与成本（单工程师，人日，含实现+自测）

> 估算口径：**增量**；不含 §1.3 的底座；**两端都做**；不含产品级验收；不含「等待/协调/返工」之外的管理成本。范围是 §1.1 的 target 可达语义，不是任意 x86 SEH 模拟器。

| 包 | 内容 | 最小集 M | 完整集 F | 依赖 | 主要风险/未知 |
|---|---|---:|---:|---|---|
| **P1 故障捕获与故障点映射** | 显式访存检查接桥（含访问方向/地址/站点）、非访存硬件 trap 的显式 lowering/检查、宿主 trap 兜底（VEH/signal/Mach）、altstack/ucontext、guest/host 区分、安全转移点 | 3–5 | 10–18 | base translator 访存 helper/site 契约；栈方案 | 宿主 trap 安全转移两端未实测；SSA 故障点恢复；栈溢出；与 host C++ EH 的栈/展开交互 |
| **P2 ER/CONTEXT + `SE_Exception` + translator 调用** | ER 0x50、CONTEXT 0x2CC（最小/精确两种）、`_EXCEPTION_POINTERS`、SE_Exception 0x33C、translator 调用/throw 接口、代码/方向/地址字段 | 4–6 | 9–15 | base translator（fault site/guest state）、cost-eh（GuestThrow/catch/对象） | 15 字段精确性；translator 调用层次（每帧 vs 故障点）；desc/对象构造细节；`ExceptionAddress` 必须是 guest EA |
| **P3 per-thread 状态与线程生命周期** | per-thread translator/current exception/uncaught/rethrow/pending fault；主循环安装/复位；raw CreateThread 初始 NULL；线程入口/退出；WinMM 回调上下文；PTD 同步或替换；`exception_ptr`/`current_exception` 接口 | 1–2 | 7–12 | 真线程基础设施；TLS/FLS/PTD（若保留 guest CRT）；cost-eh 异常对象 | 线程/回调栈；FLS 回调/PTD 释放；启动 `_InitBadAllocException`；跨线程 `exception_ptr`；是否替换 CRT 的决定 |
| **P4 SEH4 接缝与优先级** | 把 guest 硬件异常对象暴露给 cost-eh 的 SEH4 filter/guard；AV/非法指令/FP filter 的内层顺序；与 translator 的先后；`0xE06D7363` 清理路径接口 | 0 | 3–6 | cost-eh 翻译 SEH4 scope/filter/handler（或 CRT 替换决策）；P2/P3 | 顺序/续延语义；filter 返回值；host unwinder 与 guest 嵌套顺序；不要与 cost-eh 重复实现 |
| **P5 异常源：RaiseException/FP/GS/UEF** | `RaiseException` shim（4 点及 flags/nargs/args）、FP 码/`__raise_exc_ex`/`__XcptFilter` 接线、`__except1/2` 语义、GS/UEF/terminate 路径 | 1–2 | 4–7 | shim 框架；CRT 替换/翻译决策；P2 | FP 默认 fenv 与 x87→double；UEF 第 4 处未复现；GS/终止行为 |
| **P6 双平台集成/arena 栈/回调** | win/mac 故障捕获适配、安全转移实验落地、每线程栈/回调边界、异常不跨手动切换、跨 shim 展开 | 0–1 | 3–6 | stack slice 结论；threads slice；P1 | win64 VEH/SEH on arena 未测；macOS 跨 switch 不行；WinMM/DirectSound 栈；两端 C++ EH ABI 差异 |
| **P7 测试/探针/文档** | 故障注入探针（两端）、ER/CONTEXT/translator 单测、per-thread/raw/WinMM 回调/`exception_ptr` 测试、SEH4 顺序回归、偏差登记、文档 | 2–3 | 4–7 | 上面各包；不另设 oracle | 无 oracle 只能用合成/已知路径；真实故障触发频率未核；不要用测试替代产品验收 |
| **合计** | | **11–19** | **40–71** | | |

**总范围**：最小集 **11–19 人日（中位 ~15）**；完整集 **40–71 人日（中位 ~55）**。置信度：**低–中**（最小集）/ **低**（完整集）；主要因为新 lift 尚未实现、base translator 的故障点/guest 状态契约未知、宿主 trap 安全转移与 SEH4 顺序未实测。

**这套估算的假设**（若任一不成立，数字变化方向见 §6）：

1. base translator 已经以 helper 方式翻译访存，能给出**故障点 guest EA 和/或每站点操作数/寄存器信息**（至少知道故障发生在哪个 guest 指令/站点）；若没有，需要 base translator 加契约（本 slice 之外，可能 +5–15 人日）。
2. cost-eh 完成 guest C++ EH 元数据→host try/catch/cleanup 的翻译，提供统一的异常对象/类型匹配、throw/catch、`SE_Exception` 对象与 catch 对象复制/析构接口；SEH4 scope/filter/handler 的翻译或 CRT 替换由 cost-eh 决定并实现（本 slice 只对接缝/对象/顺序负责）。
3. 栈方案采用 host 栈在 4G arena（或等价同栈方案），**异常传播路径上不做手动 SP 切换**；WinMM 回调有独立的 guest 栈/上下文。
4. 真线程按 1:1 guest 线程实现，线程入口/退出/FLS 基础设施由 threads/startup slice 提供；本 slice 只接异常状态。
5. target 可达异常源按现有报告（seh-bridge/threads/eh-patterns/fp-rounding/instruction-census）清点；不要求对任意 guest 代码的任意硬件异常做完整 x86 模拟；不要求另设验收 oracle。
6. 不把性能作为本 slice 的目标（显式检查的每访问开销另计）；「完整」包含 target 实际会显示/依赖的错误消息字段，不包含未出现在 target 的通用 SEH 语义（例如任意第三方模块的 `__try/__except`）。
7. 双平台按同样的功能范围交付：win64 与 macOS arm64 各自实现俘获/转入，但不把一端的实验当另一端的结论。

**与 cost-eh 的重叠/依赖（估算上已按「共享件由 cost-eh 提供」减负）**：

- 粗估本 slice 的 F 中约 **10–18 人日** 的分量（SE_Exception 对象/catch 匹配、异常对象生命周期、exception_ptr、SEH4 filter 对接、per-frame translator 判定）与 cost-eh 共享或边界模糊；如果 cost-eh 不提供这些，需并入本 slice 重估（可能显著超出上表）。
- 反过来，本 slice 的 ER/CONTEXT、故障源、per-thread translator 状态、UEF/GS/FP 源、异常对象/源接口，是 cost-eh 测试 landing pad/SEH4 filter 的前置条件；建议先定 §7 的接口再并行，避免两边重复造异常对象/线程状态。

---

## 4. 分阶段建议

> 这里只给「怎么切、切了会失去什么」的选项，不替用户裁决「完整语义」是否要现在全做。

### 阶段 0（建议前置，3–6 人日，不计入上表）

- 两端各做一个**故障注入探针**：显式 helper 路径（读/写/执行/越界/未提交）、trap 路径（win64 VEH、macOS signal/ucontext/sigaltstack）、安全转移方式（改 context 落到 stub、长跳、每站点 landing pad 各自实验一次）。
- 用一段**被翻译的（或手工模拟的）guest C++** 验证：故障点 SSA/guest 状态能否恢复（尤其 15 字段）、translator→host throw→catch 的链路、`__CxxThrowException` 替换后是否正常。
- 与 cost-eh 做一个最小 SEH4 filter/translator 顺序原型（一个 `___RTtypeid` 类 AV filter 或 `__XcptFilter` 的简化版），确认「异常对象/guard」接口。
- 读数/结论写回本目录或方案文档，用来收紧 §6 的范围。

### 最小集 M（11–19 人日，建议作为首个可交付）

**包含**：

- 显式访存故障（AV）与一条非法指令路径 → ER/CONTEXT（最小/近似）→ per-thread translator（主线程/PTD 或 host thread_local）→ `SE_Exception` → host throw → cost-eh 的 `catch(SE_Exception)`。
- 显式 `RaiseException` 的最小 shim（至少 AV/非法指令/可能 FP 码经 translator），是否包含 FP 视用户预算；不含 SEH4/FP/UEF/`exception_ptr` 的完整路径。
- 线程：主线程 + raw 线程 translator=NULL 的语义；DirectSound/WinMM 只要不碰异常状态即可（回调栈/线程服务由 threads slice 提供）。
- 两端故障捕获的**显式检查**路径（trap 兜底可先不做）；测试/文档。

**明确偏差/abort 边界**：

- 未覆盖的硬件码（FP/GS/int3/栈溢出/其他）触发即诊断/abort；worker 线程的硬件异常同样终止；SEH4 filter 不接或未完整接（依赖 cost-eh/替换物）；CONTEXT 里的 GPR/EFLAGS/段不保证与 target 相同（错误文本可能差异）；不实现 `exception_ptr` 跨线程同步（启动期 `_InitBadAllocException` 用 cost-eh/替换处理，否则必须处理）。

**不做的损失**：只保留「主循环内 AV/非法指令→SE_Exception→业务 catch」这一条主恢复路径；失去 target 的 FP/GS/UEF/int3/栈溢出处理、SEH4 filter 的 AV/非法指令捕获、`exception_ptr`/`current_exception` 语义、错误文本寄存器值、worker 上的 UEF 行为。对用户的可见影响主要集中在**错误/异常路径**，不是正常路径；但 target 恰好在 BMP/AGF 等错误路径上使用 `catch(SE_Exception)` 显示日文错误消息并重抛。

### 中间档 M+（24–40 人日，可选）

在 M 上补：

- target 可达的 FP/GS/UEF/终止路径；`__XcptFilter`/FP 码映射；`RaiseException` 完整 4 点；SEH4 filter 接缝（与 cost-eh）及优先级；真线程的异常状态生命周期（raw 线程、WinMM 回调、FLS 回调/PTD 释放）；`exception_ptr`/`current_exception` 的基本同步或替换。
- 仍可不追：15 个 CONTEXT 全精确、宿主 trap 兜底全源、所有 SEH4/CRT 函数的完整翻译（取决于 cost-eh/CRT 替换）。

### 完整集 F（40–71 人日）

在 M+ 上补：

- 15 个 CONTEXT 字段的精确保留（需要 base translator 的 checkpoint/shadow 契约；若 base translator 做不到，则只能以显式偏差收口，不能宣称完整）。
- 宿主 trap 兜底与安全转移的完整实现/实验（两端）；非访存硬件 trap 的完整源；栈溢出/guard 行为；host 异常与 guest 异常的隔离；SEH4/`0xE06D7363` 清理接缝完整；`exception_ptr`/`current_exception`/rethrow 完整；全线程/回调；完整自测/探针/文档。

### 建议的排期顺序

1. 先做 §7 的接口与 P0 实验，特别是 base translator 的「故障点/guest 状态」契约与 cost-eh 的「异常对象/SEH4 guard」契约；否则 M/F 都可能返工。
2. 做 M（最小纵向切片），用合成故障注入保证不依赖真实游戏错误路径；在两端各跑一次。
3. 只在对「完整语义」有明确预算时推进 M+/F；M+ 与 F 的分界主要是**精确 CONTEXT、宿主 trap、`exception_ptr`、全线程**。
4. 所有未做项都按 §2.7/§4 的偏差表登记到方案/需求单；不要用「未发现正常路径触发」代替「没有做」。

---

## 5. 估算依据 / 校准

### 5.1 现有材料与读数（本次读/抽看）

| 参照物 | 读数/事实 | 对估算的用处 |
|---|---|---|
| 旧 AOT `apps/emulator-lift/src/core/seh.cpp` | 630 行；只实现 guest `RaiseException`/`RtlUnwind` 两 OS 原语，沿 guest `fs:[0]` 链调 handler；不解析 FuncInfo/RTTI；**明确不做「把宿主 fault 变成 guest SEH」**（`seh.h:56`） | 说明「OS SEH 原语 + guest 结构」本身是一个不小板块；但它同样**不含**本文的 translator/故障源/每线程状态；新模型下它的访客链分发、`RtlUnwind` 状态机不直接复用（参考布局/语义） |
| 旧 AOT `tests/seh.cpp` / `seh_boundary.cpp` / `seh_second_context.cpp` | 433 / 630 / 189 行；CTest `seh`/`seh-boundary`/`seh-second-context`；第二上下文测试证明 guest SEH 状态机可每线程一份 | 说明 per-thread/第二上下文测试的体量；但它是 guest 链模型，新桥的测试是**另一种**（故障注入/translator/host throw） |
| 旧 AOT `src/core/memory.cpp` | 1370 行；Windows `vectoredHandler`（914）、POSIX `segvHandler`（1072）只做诊断 `guestFault`→`_Exit(3/4)`；`guestFault` 在 710；`committed()` 检查在 1336-1353；POSIX guest 分支不接 ucontext | 说明「故障捕获 + 诊断」已有代码基础（可参考 VEH/signal 脚手架，约 100–200 行量级），但**没有可恢复桥**；因此新增的是「语义路由/转移/结构/线程」，不是从零写信号处理 |
| `docs/03-emulator/guest-fault-report.md` | `eip` 是块 EA（不是逐指令），`fault ea` 才是本次；regs 是最后一次 flush 快照 | 证明**故障点 guest EA 映射**是独立缺口（本 slice P1/P2 的成本来源），也说明旧 AOT 的 fault 诊断不能当新模型的精确 fault site |
| 原型 eh-seh 报告（`docs/05-redesign/.../prototype/eh-seh/REPORT.md`） | 手写翻译 4 个函数；translator `sub_4539B0`/`sub_453830` 用合成 `_EXCEPTION_POINTERS` 测试通过（T7）；68/68 断言；明确未触发真实硬件异常、单线程、无 per-thread/SEH4/multi-thread；§4.3 列 6 项宿主侧必要条件 | 证明 **translator 本体/SE_Exception/catch 可表达**（小成本、happy path 已证）；成本在真实 fault、guest CONTEXT、per-thread、SEH4 顺序/线程（与本文 P1/P2/P3/P4 对应）；原型代码未入库，不能直接复用 |
| `seh-bridge.md` | guest 源/SEH4/translator 的完整清点；§1.6 给了两端机制选项；§2 列两端待实验；§1.9 新发现 39 个 SEH4 帧 | 本报告事实基础；尤其说明 SEH4 与 translator **互不替代**，直接决定 P4 的存在与成本 |
| `tls-lifecycle.md` / `threads.md` | PTD 0x214 + 字段；raw 线程无 PTD；DirectSound/WinMM 回调无 `_threadstartex`；当前 AOT 的 TLS/FLS 现状；首版线程集合（A/B/C 档） | 本 slice 的 P3 规模依据；说明不要把「真线程基础设施」和「异常状态生命周期」混在一笔预算里；WinMM 回调栈是条件路径 |
| `eh-patterns.md` / `rtti-exception.md` | 544 FuncInfo/817 EH 函数、75 try、146 HandlerType；`exception_ptr` 启动无条件/`current_exception` 条件；`std::bad_alloc` 等有 dtor/copy；host ABI 差异 | cost-eh 的工作量与接口；说明 `exception_ptr` 不能完全略过（启动期）；host C++ EH 与 guest EH 的映射边界 |
| `stack-arena.md` | macOS arm64 实测：同栈子集 30 checks/0 fail；跨手动栈切换异常 exit 134；guard 是 SIGBUS；win64 未测；arena 基址不能硬编码 | P6/约束；证明「显式检查/同栈」比「跨栈 trap 恢复」安全；win64 仍是待核项 |
| 当前 AOT 代码/日志 | 没有 host fault→guest SEH 桥；`FlsAlloc` 回调被丢弃；`_Exit(3/4)`；guest `Seh` 仅 guest Raise/RtlUnwind；`seh.cpp:251-263` 拒绝嵌套 | 确认基线：本 slice 的增量几乎全是新功能，不存在可复用的成品桥；旧实现只能参考/验证语义 |
| 新方案正文/审计 | 方案 §1.6 原写「非 C++ SEH/硬件异常除 Quit 外 crash」；审计 §5.2 把它列为待裁决；审计 §2.3「无 `__try/__except`」已被 seh-bridge 推翻 | 预算 scope 以「完整语义」为目标时，必须把 translator/SEH4 纳入，不能按原方案「crash」口径；本文范围/成本据此给出 |

### 5.2 增量基线的说明

新 lift **尚未实现**，所以不存在「在现有新 lift 上少改几行」的基线；本文的人日是**从零新增本 slice 的桥/运行时**（假设底座/cost-eh 的接口存在）。旧 AOT 不是「可减去的实现」：它的 guest 链模型/诊断代码与新方案不同，能提供的只是布局/语义验证与少量脚手架经验。旧 AOT 中已有的 `memory.cpp` 故障诊断可减少平台 VEH/signal 代码的摸索（约节省 1–2 人日），但其 `_Exit` 路径不能直接变成可恢复路径。

### 5.3 为什么是范围而不是精确数

- 没有 oracle、没有真实运行期故障频率；无法用「已知测试路径」校准每条错误路径。
- 新模型的最大不确定项是 **SSA 后故障点 guest 状态**：它决定「精确 CONTEXT」的 4–8 人日是否成立，甚至决定是否需要改变 base translator；这不是本 slice 单独能控制。
- host trap 的安全转移（win64 VEH/arena 栈、macOS signal/ucontext）未实测；若不可行，P1 的 trap 部分可能被迫改为显式检查或缩小范围，成本方向取决于用户要求的源覆盖。
- SEH4/translator 的顺序/续延与 cost-eh 的翻译形态强耦合；若 cost-eh 选择替换 CRT 函数，P4 可能变小（但 CRT 替换成本转移到 cost-eh）；若选择全部翻译，P4 变大。
- 因此给**范围 + 置信度**，不把中位当承诺；建议把 P0 实验与 §7 接口作为预算闸门。

---

## 6. 未核 / 会改变估算的因素

1. **SSA/无 guest 寄存器时的 CONTEXT 恢复**（最高影响）：15 字段中 GPR/ESP/EBP/EFLAGS 能否在故障点按站点恢复取决于 base translator；若不能，精确 CONTEXT 只能选 shadow（性能/架构冲突）或显式偏差。影响：P2/P3 的 +2 至 +8 人日；若必须改 base translator，另算。
2. **Windows VEH/SEH 在 arena 栈上的行为**：stack-arena 只测了 macOS arm64；win64 的 TEB `StackBase/StackLimit/DeallocationStack`、`__chkstk`、异常 dispatch 对 arena 帧的检查、VEH 改 context 恢复、host SEH 展开与 guest 顺序均 `[待核]`。影响：P1/P6 上沿 +2 至 +6 人日；可能迫使采用显式检查或分阶段。
3. **macOS 异常转移/信号安全性**：signal handler 内 `sigaltstack`/`ucontext` 修改并恢复、SIGBUS（guard）与 SIGSEGV 区分、是否使用 Mach exception、Python/C++ 运行时的信号安全；`[待核]`。影响 P1/P6 上沿。
4. **宿主 x64 / arm64 故障 API 差异**：win64 VEH 与 macOS signal/Mach 的 API/context 布局/QEMU/Rosetta 场景；host x64（Rosetta）未测。影响两侧各自工作量与测试矩阵。
5. **translator 与 SEH4 filter 的先后/续延**：target 内层 SEH4 可能先接走 AV/非法指令/FP；新模型如果按故障点直接调 translator 会改变行为。cost-eh 的 landing pad/守卫是否提供 per-frame 判定，决定 P4 是 3–6 人日还是更大/需另设计。
6. **raw CreateThread 线程的 per-thread 状态/translator/PTD**：DirectSound 线程是正常启动路径；WinMM 回调是条件路径；这些线程初始无 PTD、translator=NULL；新模型 thread wrapper 与 guest CRT 懒分配/FLS 回调的交互 `[待核]`。影响 P3。
7. **`std::exception_ptr` 跨线程与启动期**：`_InitBadAllocException` 启动无条件；`_CurrentException` 读 PTD；`_RethrowException` 保存/重抛；host exception_ptr 与 guest shared_ptr/`ThrowInfo` 的兼容 `[待核]`。若 cost-eh 选择 host 接管，接口成本高；若保留 guest，需字段同步。影响 P3 +2–5 人日。
8. **Stack arena 展开/异常顺序**：host 栈在 arena 时，win64 `.pdata`/arm64 DWARF 对 guest 帧（含 EH/SEH4）的展开是否完整；host unwinder 能否穿过 shim/回调；异常跨手动栈切换在两端都禁止（macOS 已证；win64 `[待核]`）。影响 P6 / 整体可行性。
9. **RS4/COM/EH、AGERC 与跨模块**：AGERC 自己的 CRT/EH（含 `__except_handler4`）未研究；COM/DShow 回调跨 shim 的异常传播；AGERC 动态加载后的跨模块异常/RTTI。AGERC 本轮延后，但其存在使「完整语义」的边界不能只看 AGE 的 544 FuncInfo。影响：若后续要求 AGERC/跨模块，本 slice 可能需扩围。
10. **CRT 替换 vs 翻译决策**：`_set_se_translator`/`current_exception`/`__XcptFilter`/SEH4 CRT 函数由 cost-eh 决定；替换量越大，本 slice 的 P3/P4/P5 越小或越大（取决于谁写等价实现）。这是**预算归属**的最大变量；需要在 cost-eh 报告中确认。
11. **`/EHa`/`EHFlags`、`catch(...)` 与 foreign 异常**：目标 362 个 `EHFlags=0`、182 个 `EHFlags=1`；`/EHa` 的 catch-all 可能接 hardware/fault；新模型用 host catch(...) 在 win64/macOS 语义不同 [已核·eh-patterns §1.5；推断]。影响 translator 调用位置与 P4。
12. **真实故障触发频率/错误路径**：BMP/AGF 错误、缺文件、越界在正常游玩是否触发未核；这不改变实现成本，但影响「先做哪条」与是否需要完整错误文本。
13. **FP 控制字/默认 fenv 的最终选择**：若保留 per-thread CW/FP 异常，FP 源成本上升；若默认 fenv，FP 码路径本身可能只能靠显式 CRT helper 保留（与 fp-rounding 报告的二选一耦合）。影响 P5。
14. **安全/审计：宿主 VEH/信号是否被允许在两端生产环境使用**、是否影响调试器/崩溃收集；宿主 `--user-run` lock 对崩溃诊断的影响（非语义，但影响验收方式）。
15. **测试/验收方式**：无 oracle；只能用合成故障注入、已知路径、旧 AOT 次级参考；真实 Windows 参考环境 unavailable。影响 P7 与验收标准，不直接改变实现量。

---

## 7. 与 cost-eh 的接口（本 slice 需要 cost-eh 提供什么 / 互相交付什么）

> 这是边界/共享组件清单，不是已定 API；建议在实现前落成一份接口约定（可写进 cost-eh 报告/需求单）。

### 7.1 本 slice 需要 cost-eh 提供

1. **统一的 guest 异常对象模型**：
   - `GuestThrow`（或等价）的类型描述符 handle、异常对象 handle/size、ThrowInfo/CatchableType 信息、catch 匹配规则（按 guest TypeDescriptor/CTA，不依赖 host `type_info`）；
   - `throw_guest`/`rethrow`/`catch` 对象复制/析构、`SE_Exception` 对象（0x33C）的 arena 绑定/生命周期；
   - 对应的 host `try/catch` 翻译与 landing pad（guest C++ 帧的 `catch`/cleanup）。
2. **per-frame 的 translator 判定钩子**：
   - 在每个对应 guest `__CxxFrameHandler3`/`TryBlockMap` 的 host 帧/守卫处，按 guest 语义调用本 slice 的 `maybe_translate(thread_state, code, er, ctx, frame_meta)`；跳过 `EHFlags&1` 的帧/不符合的异常码（`0xE06D7363`/`0x80000026`）；能返回「未翻译，继续搜索」。
   - 若 cost-eh 不提供此钩子，本 slice 只能走「故障点直接调 translator」的便宜路径（见 §2.2），需登记顺序偏差。
3. **SEH4 filter/guard 的翻译接口**：
   - cost-eh 负责把 39 个 SEH4 帧的 scope table/filter/handler 翻译/替换；需要能接收本 slice 产出的 `GuestHardwareException`（含 code/ER/CONTEXT），执行 filter（含返回 0/1/-1 的 disposition），并在决定 execute handler 后进入正确的 handler/续延；`___DestructExceptionObject`/`__finally` 的清理与顺序。
   - 明确哪些 filter 由翻译后的 guest 代码执行、哪些由替换的 CRT 函数直接实现（`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage`/`__XcptFilter`）。
4. **`0xE06D7363`/C++ 异常的对象清理**：`___DestructExceptionObject`、异常对象析构、`__CreateFrameInfo`/PTD `+0x98` 链的等价；保证 translator 抛出的 `SE_Exception` 与 host 异常对象是同一逻辑对象、不重复/漏析构。
5. **`__CxxThrowException`/`_CallSETranslator`/`FindHandlerForForeignException` 的替换归属**：新方案 §1.6 已定 `_CxxThrowException` → host throw；请明确 `_CallSETranslator`/`FindHandlerForForeignException` 是否也由 cost-eh 替换，以及 translator 的调用由谁落点（本 slice 提供 translator 状态/调用函数/异常对象）。
6. **`std::current_exception`/`exception_ptr`/rethrow 的归属**：启动期 `_InitBadAllocException`（无条件）、`_CurrentException` 读 PTD `+0x88/+0x90`、`_RethrowException` 依赖 guest EH；请明确是 cost-eh 用 host 异常运行时替换，还是本 slice 同步 guest PTD 字段（或混合）。
7. **异常对象/类型与 guest RTTI 的衔接**：catch 匹配依赖 RTTI/TypeDescriptor；请确认 `SE_Exception` 的 type descriptor 与 `SE_Exception` 对象的 catch 匹配在 host 翻译的 catch 中如何被调用（本 slice 提供对象内容与构造）。
8. **`/EHa` 与 `catch(...)` 的 foreign 语义**：cost-eh 的 host 翻译需决定 guest `EHFlags=0` 的 `catch(...)` 是否接收 `GuestHardwareException`；本 slice 需知道哪些 host catch 会接它，避免 translator/SEH4/外层 C++ catch 顺序错误。
9. **SEH4/CRT 替换清单**：若 cost-eh 替换 `_setlocale`/`_printf`/`_fflush`/`__write`/... 或 SEH4 函数，需通知本 slice；这些函数是 `__XcptFilter`/AV filter/`0xE06D7363` 清理的宿主。

### 7.2 本 slice 提供给 cost-eh / 共享件

1. **故障源 → guest 异常对象**：`GuestHardwareException`（code、flags、ER handle、CONTEXT handle、fault EA、访问方向/地址、来源 site）以及构造这些结构的 helper；显式访存检查/宿主 trap 的接入点。
2. **per-thread 异常状态**：translator handle（host thread_local 或 guest PTD 映射）、当前异常/上下文/uncaught 计数/rethrow 标志的读写 API；线程入口/退出/回调（WinMM/DirectSound）初始化/清理接口；`maybe_translate` 的实现。
3. **`RaiseException` shim 与 FP/GS/UEF 源接线**：`RaiseException(code, flags, nargs, args)` 进入统一 guest 异常对象；FP/`__raise_exc_ex`/`__XcptFilter`/`__except1/2` 的异常码源；`___report_gsfailure`/UEF/terminate 的 host 处理。
4. **测试注入接口**：可无需真实故障地注入「AV/FP/非法指令/SEH4 AV/0xE06D7363 传播」等 guest 异常对象，供 cost-eh 测 landing pad/SEH4 顺序；反之 cost-eh 的测试需要本 slice 提供 fake fault/thread state。
5. **平台能力**：win64 VEH/SEH、macOS signal/Mach 的捕获适配（内部）；对外只暴露「可发起故障/可读 guest 异常结构」的 guest 合同；所有 guest 可见 Win32 仍 shim。
6. **文档/偏差表**：本 slice 的覆盖列表（哪些码/线程/字段）、未做/abort 边界、两端差异；与 cost-eh 的偏差表合并到方案/需求单。

### 7.3 建议的接口检验点（验收前）

- 在**没有真实硬件异常**的情况下，用注入的 `GuestHardwareException` 验证：
  - translator 被恰好在正确的 guest frame 调用（`EHFlags`、C++ 码跳过、CLR 码排除）；
  - SEH4 filter 与 translator 的顺序、filter 返回值、handler/续延；
  - `SE_Exception` 对象在 guest 内存的布局/字段（含 15 个 CONTEXT 偏移）与 catch 对象复制；
  - `std::current_exception` 在 host throw 后的行为（启动/条件路径）；
  - worker 线程 translator=NULL 且主线程 catch 不接住。
- 在**两端**分别用真实/模拟故障（显式 helper 失败、信号/VEH 注入）验证故障点映射、方向/地址、线程状态与安全转移。
- 这些测试不需要产品验收 oracle；可用合成 guest 异常 + 已知路径，结果作为「实现自测」而非「目标真机等价」的证明。

---

## 8. 证据、命令与边界

### 8.1 本次读过的文件/报告（只读）

- `.tmp/redesign-verify/context.md`、`summary.md`、`seh-bridge.md`、`tls-lifecycle.md`、`rtti-exception.md`、`stack-arena.md`、`eh-patterns.md`、`fp-rounding.md`、`threads.md`（相关章节）、`abi-signature.md`（标题/相关）、`cross-review.md`（仅目录/检索）。
- `docs/05-redesign/2026-12-17-lift-technical-plan.md`（§0–§4）、`2026-12-17-lift-plan-audit.md`（§2.1/§2.2/§2.3/§2.4/§5.2/§5.3）、`prototype/eh-seh/REPORT.md`（§2–§8）。
- `apps/emulator-lift/src/core/seh.h`、`seh.cpp`（行数/接口/关键注释）、`memory.cpp`（故障处理关键行）、`tests/{seh,seh_boundary,seh_second_context}.cpp`（行数）、`kernel32_error_tls.cpp`（行数/注释）、`docs/03-emulator/guest-fault-report.md`。
- 反汇编抽看：`node tools/disasm.mjs --at --ea 0x4539B0 --lines 35`、`--at --ea 0x453830 --lines 45`；`node tools/disasm-fn.mjs callers 0x4538B0`。

### 8.2 本次命令/读数（2026-12-17，macOS arm64）

```text
wc -l .tmp/redesign-verify/*.md（各报告行数；仅用于定位/引用）
wc -l apps/emulator-lift/src/core/seh.h src/core/seh.cpp src/core/memory.cpp
   => seh.h 196 / seh.cpp 630 / memory.cpp 1370
wc -l apps/emulator-lift/tests/seh.cpp tests/seh_boundary.cpp tests/seh_second_context.cpp
   => 433 / 630 / 189
grep -n '把宿主 fault 变成 guest SEH' apps/emulator-lift/src/core/seh.h
   => 56（明确不做）
grep -n '=== guest memory fault ===\|void guestFault\|LONG CALLBACK vectoredHandler\|void segvHandler\|void installPlatformFaultHandler' apps/emulator-lift/src/core/memory.cpp
   => 712 / 710 / 914 / 1072 / 978,1122
node tools/disasm.mjs --at --ea 0x4539B0 --lines 35
   => 0x4539D6..0x4539EF：push __TI1?AVSE_Exception@@；0xCF dwords（0x33C）rep movsd；call __CxxThrowException
node tools/disasm.mjs --at --ea 0x453830 --lines 45
   => 0x45383C: 0x14 dwords；0x45384B: 0xB3 dwords（0x50 + 0x2CC；不含 desc）
node tools/disasm-fn.mjs callers 0x4538B0
   => 13 个调用点（catch handler / 0x413765），translator 本身不调用
```

报告尾部：`git status --porcelain` 收口为空；本次只写 `.tmp/redesign-verify/cost-fault-bridge.md` 与 `.tmp/redesign-verify/cost-fault-bridge/evidence.md`（未跟踪、被 `.gitignore` 覆盖的 `.tmp`），未改任何 tracked 文件。

### 8.3 边界与未做

- **只读**：没有构建产品、没有跑全部或部分测试/ctest、没有 commit、没有起子代理；没有改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`。
- **没有真实运行实验**：本 slice 未在 win64 或 macOS 上制造真实硬件异常；§6 的待核项都保持 `[待核]`；上面的 host trap/安全转移/VEH/arena 栈结论均为报告引用或推断。
- **没有重做**：seh-bridge 的 EA 级清点、eh-patterns 的 EH 计数、threads/tls 的线程/PTD 清点、fp-rounding 的 FP 清点；本报告按 context 要求以其为已核事实核对/引用。
- **没有裁决**：是否保留 translator、支持哪些异常码、宿主 trap vs 显式检查、CRT 翻译 vs 替换、precise CONTEXT 是否要求——都只列事实/选项/代价，留给用户/父级。
- **估算不是承诺**：人日为范围+置信度；新 lift 未实现、§7 接口未定、P0 未做；需以 P0/接口结论收紧。
