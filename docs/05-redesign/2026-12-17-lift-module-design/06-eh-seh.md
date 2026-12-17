# 06 — C++ EH + SEH4（lift 模块设计）

> **日期**：2026-12-17。**性质**：模块设计，不是实现；实现落点与构建形态由后续 `apps/` 新目录决定。
> **范围**：C++ EH 与 C++ 语境下的 SEH4（MSVC x86-32 `FuncInfo` / try / cleanup / SEH4 scope）以及 **Stage 0**。
> **前提**：`../2026-12-17-lift-technical-plan.md`、`../2026-12-17-lift-verification/decisions.md`、`summary.md`，以及各核实报告（下文以 `[eh-patterns]`、`[seh-bridge]`、`[cost-eh]`、`[rtti-exception]`、`[tls-lifecycle]`、`[abi-signature]`、`[stack-arena]`、`[special-stack-forms]` 引用，均为 `2026-12-17-lift-verification/` 下文件）。
> **口径**：win x64 与 macOS arm64 同等重要；guest 可见 Win32 接口全部由 shim 实现、不透传宿主系统；RTTI 直接支持；验收不设独立 oracle，按存档跑已知测试路径。
> **标签**：`[已核]` 取自核实报告或本设计直接引用的 PE/EA 事实；`[推断]` 由已核事实推出、尚未做宿主实验；`[待核]` 需要实验/运行期；`待其他模块确认` 见 §4.6。本文不替 07/08/11 裁决；只定义接口、约束与本模块的设计。
>
> **复核修订（2026-12-17）**：已按 `RESOLUTIONS.md` A1–A32、`review-a.md`/`review-b.md` 与 `review-a-post`（P1/P2/P3）修订；处理项、裁决与仍待确认项见 **§9**。本文以“搜索先于展开”（A1）、07 的 `FaultRecord`/`GuestExceptionView`（A2）、08 的 `type_match`（A6）为冻结接口。

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块覆盖

1. **Stage 0**：只做**识别 + 正常路径保留 + 异常路径终止**。
   - 在 **02 发现的 EH 窗口/入口集合**上识别 C++ EH / SEH4 语义结构（元数据、状态槽、throw 点、scope table、filter/cleanup 分类、启动 `exception_ptr` 对象模型、正常退出 throw）；入口/窗口的发现与归属归 02（A15）。
   - 保留正常帧/局部/寄存器/栈探测/正常析构/正常 cleanup；`__EH_prolog3*`/`__EH_epilog3` 与 `__SEH_prolog4`/`__SEH_epilog4` 的正常帧分配/恢复**不得删除**，只丢异常注册与语义。
   - 保留 SEH4 正常路径会直接调用的 cleanup 代码（33 个直接 call 目标，见 §2.8）与正常 `__finally`/清理指令。
   - 启动 `_InitBadAllocException`/`__ExceptionPtr` 对象模型：**保留 guest 对象模型或显式 stub**（§2.10），不能静默忽略。
   - 任何 guest throw、SEH4 filter/handler、共享 handler `0x4F1290`、`___CxxFrameHandler3`、`RtlUnwind`、显式 `RaiseException` 的 guest 异常语义、硬件 fault → **统一 terminate**；硬件 fault 的抓捕接口交 07（§4.5）。
   - 正常退出 `Command_Exit_Exception`：**特判**或**接受退出即 abort**（§2.9 列选项与影响，不替用户裁决）。
   - **不做**：CFG/状态恢复、try 区结构化、host try/catch/landing pad、catch 类型匹配、异常对象 copy/dtor（unwind 用）、rethrow/嵌套/同帧、SEH4 filter/scope/handler 语义、`exception_ptr`/PTD/`current_exception`、translator、CRT 替换。

2. **完整集**（Stage 0 之外的独立设计，不把 Stage 0 当完整集）：
   - guest C++ EH 元数据 → host C++ try/catch/RAII/landing pad/cleanup；
   - `nIPMapEntries=0` 状态槽 + CFG 数据流 → try 状态区间 → 结构化控制流；
   - typed/catch-all 匹配、按值/引用/const、`HT_IsStdDotDot`、foreign catch；
   - 异常对象 layout/copy/dtor、`ThrowInfo.pmfnUnwind`、CTA/CT、`__BuildCatchObject` 规则、catch 副本析构；
   - rethrow、嵌套 try、catch-in-handler、同帧 cleanup+catch、共享 FuncInfo/chunk、handler 出口/续延；
   - SEH4 39 帧 / 47 scope record / 14 filter / 33 cleanup 的翻译、替换或显式 abort（与 11 的 per-owner 路线）；
   - `exception_ptr` 启动/退出对象模型与 EH 状态接口（实现主体由 08）；
   - 两端宿主 ABI（MSVC x64 / Itanium）与生成 C++ 的异常表/展开接口。

### 1.2 非目标（由其他模块负责）

| 不做 | 归属 / 说明 |
|---|---|
| 硬件 fault 捕获（VEH/SEH、signal/Mach）、故障点→guest EA、`ER`/`CONTEXT`/`SE_Exception` 合成、per-thread translator 安装/调用、安全转移点 | **07**；07 的 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)` 是运行时唯一记录/搜索驱动；06 提供 frame 描述符、filter 回调、`throw_selected`、C++ 异常视图和消费侧接口（A1/A2） |
| translator 本身（`sub_4539B0`、`_set_se_translator`、PTD `+0x80`）的完整运行时 | **07**（状态/调用）与 **05/11**（PTD/CRT）；06 负责其 guest 代码翻译后 `__CxxThrowException` 的 host 投递、`SE_Exception` catch 匹配 |
| RTTI 实现本身（`___RTtypeid`/`___RTDynamicCast`、COL/TypeDescriptor 访问、`type_info::operator==`、`type_match`、`exception_ptr` 对象/启动/跨线程实现） | **08**；06 只调用 08 的 `td_name`/`td_equal`/`type_match`，不做 RTTI 实现 |
| 指令解码/IR/低层 C++ 发射/函数 prologue 通用 lowering | **03**；06 给 `EhEmitPlan` 与 prologue/epilogue 保弃语义；帧 shape 由 03 生成（A15/L4） |
| 函数发现/ABI 签名推断/函数表、**EH 窗口/入口的发现与归属** | **02**（A15：`EhRef`/`EhWindow`/`EhFuncletDesc` 的发现/owner/parent/alias/非可调用窗口）；06 只消费并补语义计划；06 不重复发现入口/窗口 |
| 栈机制、host RSP→arena、线程/TLS/FLS/PTD 基础设施、guard/溢出 | **05**；06 的 host 状态放 05 的 `eh_state*` 槽，PTD 归 11/guest CRT（A9）；线程/栈接口见 §4.4 |
| FP 语义、`fldcw`/x87/SSE、`__XcptFilter` 的 FP 语义、`__except1/2`/`__raise_exc*` 的数学语义、`___set_fpsr_sse2` 路由 | **09**（与 11/07）；06 只识别“不是 filter”/消费异常码表；默认 M1 route 由 11/09 定（A17） |
| Win32 shim 架构、`RaiseException`/`RtlUnwind` shim、`EncodePointer`/`DecodePointer`、回调边界 | **10**（与 07/11）；10 的异常边界引用同一 `GuestFrameDesc`/`GuestExceptionView` 模型（A1） |
| CRT/STL 替换 vs 翻译的总策略、函数级 `CrtRoute` 五值表、`CrtCallOverride` 引用 | **11**；**EH runtime 实现由 06 拥有**（`eh_runtime`/`__CxxThrowException`/异常对象/匹配/SEH4）；11 只登记 route/owner/声明（A21） |
| 构建管线、诊断/退出码/测试注册、两平台构建参数、`-fno-exceptions` 的 TU 配置 | **12**；Stage 0 生成 TU 关闭 host C++ EH，S0-6B 是显式窄 EH 子配置（A30） |

### 1.3 前提事实与证据基线（不重做核实）

| 事实 | 关键读数 / 锚 | 引用 |
|---|---|---|
| C++ EH 规模 | 817 EH 函数（707 标准 + 110 `__EH_prolog3*`=95/11/3/1）、544 FuncInfo（magic `0x19930522`，bbtFlags=0）、75 个 try 函数、108 TryBlockMap、146 HandlerType（94 catch-all + 52 typed）、742 cleanup-only；`nIPMapEntries=0` 544/544；`pIPToStateMap=0`、`pESTypeList=0` 全部 | `[eh-patterns §0/§1.1]` |
| 序言/尾声 | 标准 EH 序言 707；`__EH_epilog3` 107 个 call；`__SEH_prolog4` 38 / `__SEH_epilog4` 36；SEH4 帧 39（+inline 0x505240）；`___tmainCRTStartup` 的帧包住 `_WinMain` | `[eh-patterns §1.1/§1.2]`、`[seh-bridge §1.9]` |
| 状态槽 | `[ebp-4]`；816/817 函数有写、75/75 try 函数有写；2853 写 = 2279 立即数 + 574 寄存器/其他；6 个 try 函数需常量传播；guest 直接读 0 | `[eh-patterns §1.4]` |
| 异常转移 | 22 个 try 函数有非空 Unwind action；14 函数/16 try 块在 try 状态范围有 action；try-in-try 1 函数（0x4ECB59），catch-in-handler 4 函数/15 handler→tryLow；`0x43E9F0` 有 24 个 try 块 | `[eh-patterns §1.2.3/§1.2.4]` |
| throw/rethrow | `__CxxThrowException` 374 个直接 call（288 visible + 86 hidden = 85 FUNCTION + 1 CHUNK）；330 typed + 44 零参 rethrow（36 literal + 8 zeroed-reg）；4 个 handler 以 `jmp` 跳共享 call 点（dual-use，rethrow 路径 ≥48）；`__catch$` 20；544 handler stub，78 chunk-only | `[eh-patterns §0/§1.2]` |
| 共享元数据 | 94 个 FuncInfo 被 367 个函数共享（最多 21 个父函数）；544 stub 与 FI 1:1；handler/action 不能当独立 guest 函数入口；1464 非空 Unwind 条目 / 1463 个不同 action 地址 | `[eh-patterns §1.1/§1.4.4]` |
| handler 出口 | 146 个 handler 中 42 个首 ret 前有 `mov eax,imm`（续延）；其余 104 个未分类（有 `__EH_epilog3`、共享 rethrow、新 throw 等） | `[eh-patterns §1.4.3]` |
| 异常对象/类型 | 35 ThrowInfo、65 CT；CTA 计数 1/2/3 = 8/24/3；`pmfnUnwind` 26/35 非空且非 `nullsub_1`；`copyFunction` 55/65；`attributes=0`、`pForwardCompat=0`、CT 全部 `(mdisp,pdisp,vdisp)=(0,-1,0)`；无基类/MI handler 样本；19 个 `__TI2PAD` | `[eh-patterns §1.2.2/§1.2.5/§1.2.6/§1.2.7]` |
| SEH4 | 39 帧（38 `__SEH_prolog4` + 1 inline `0x505240`）；39 scope table；47 record = 14 filtered + 33 filter=0；共享 handler `0x4F1290`（无 `_except_handler4` 符号）；`___tmainCRTStartup`/`__callthreadstartex` filter 调 `__XcptFilter`；`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 捕 AV/非法指令；`__except1/2` 是 FP 数学 helper（5/1 个 call，不是 filter）；全部 owner 为 CRT/STL/ConcRT，无业务 `sub_*` 自有帧 | `[seh-bridge §1.9/§1.7]` |
| SEH4 正常路径 | 27/38 个 prolog 函数内有 33 个直接 call 到自己的 filter=0 cleanup 目标；`_setlocale`/`_printf`/`_fflush`/`__onexit`/`_flsall` 等正常可达；`__SEH_prolog4` 的 frame_size 参数不是完整帧大小（`_setlocale` 0x14 vs `[ebp-0x24]`，`_printf` 0xc vs `[ebp-0x1c]`） | `[cost-eh §9.1.2/§9.3]`、`[seh-bridge §1.9.1]` |
| 启动 exception_ptr | XCU `0x51D560 = 0x51C2A9` → `_InitBadAllocException 0x50CBB1` → `_CopyException 0x50CA1F` → `__ExceptionPtr 0x50C332` → `_CallCopyCtor 0x50C2BA`；退出 atexit `0x51C423`；不读 PTD `+0x88/+0x90`、不调 `current_exception`；`EncodePointer`/`DecodePointer` 经 IAT/shim；正常启动无条件执行 | `[rtti-exception §1.4/§5.4]`、`[tls-lifecycle §1.4.2]` |
| 正常退出 | `sub_412290` 在 `GetMessageA==0` 时 `0x4123C4 __CxxThrowException(Command_Exit_Exception)`；同函数 catch `0x413551`；`0x41389C` 复位 translator；`_WinMain` 在 `0x4BB517` 调 `sub_412290`，try 从 `0x4BB51C` 开始；Quit 不是 WndProc SEH、不是 `_WinMain` catch 捕获 | `[cost-eh §9.2/§9.7]`、`[seh-bridge §1.7]`、`[cross-review §6]` |
| 宿主 ABI | win64 为表驱动 SEH + MSVC ABI；macOS arm64 为 Itanium/DWARF + libc++abi；guest 类型匹配不能用宿主 `type_info`；`type_info::name()` 在 AGE 内不存在；通用 catch 匹配按 08 的 `type_match`（TD+8+CT/HT/TI 约束位），`type_info::operator==`（TD+9）只用于异常规格/`FindHandler` 分支；`___TypeMatch` 为 11 R(08)/08 helper canonical（A6） | `[rtti-exception §1.3/§1.5/§1.7]`、`[eh-patterns §1.5]`、`08 §3.2` |
| 搜索/记录 runtime | 07 的 `FaultRecord`/`GuestExceptionView` 是唯一 fault/foreign 记录；搜索先于展开（07 `guest_dispatch_search(view)`，06 提供 frame 描述符/`throw_selected`） | A1/A2；06 不定义 `FaultInfo`/`ForeignRecord` |

> 注意两个反证：`fs:0` 注册节点 `+8` 是 **SEH state**，不是 FuncInfo（旧 `aot-function-abi-design.md` 的 M33 反证）；`__SEH_prolog4` 的 frame_size 参数不是完整帧大小（`[cost-eh §9.1.2]`）。设计不得把旧口径当新前提。

---

## 2. 识别策略

### 2.1 输入、两阶段与输出

- **输入**：PE 原始字节（真源）+ 反汇编语料 `.lst`（只作定位/线索；折叠区须按 PE 字节重解码）。不把 `.c` 作为锚。
- **构建期识别，运行期不解析 FuncInfo**：`FuncInfo`/`TryBlockMap`/`HandlerType`/`UnwindMap`/`ThrowInfo`/CTA/CT 只在构建期读；运行期只使用生成的 `Eh*Plan`/静态表 + guest TypeDescriptor/ThrowInfo（动态值）。旧 `seh.h` 的“运行期不解析”是旧模型，不是本设计前提；反过来，**本设计也不在运行期扫描 `fs:0` 链/调 guest EH runtime 来查表**。
- **两阶段分开**：
  - **Stage 0 识别**：识别结构、给每条结构一个 `Stage0Disposition`（保留正常/丢弃注册/保留 cleanup/终止桩/启动对象模型/正常退出特判），**不做状态范围恢复和 try 区结构化**；不生成 host try/catch（S0-6 的唯一特例见 §2.9）。
  - **完整集识别**：在 Stage 0 清单之上，额外做状态数据流、try 区结构化、handler 出口分类、SEH4 scope 状态恢复、异常对象/类型表。
- **入口/窗口归属（A15）**：**02 负责发现和归属**哪些 EA 是 EH handler/chunk/funclet、owner/parent/alias、非可调用窗口（`EhRef`/`EhWindow`/`EhFuncletDesc`）；**06 只消费** 02 的窗口集合，按 EA 关联，补 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 的 `role/exit/state/try` 语义字段；06 不再重复发现入口/窗口。03 提供 prologue/epilogue/FramePlan 的结构事实（L4）；06 给语义保弃/plan。
- **识别顺序（消费 02/03 的输入）**：
  1. 消费 02 的 EH 窗口/归属（handler stub、`__catch$` chunk、action/handler/filter/cleanup funclet、`pmfnUnwind`/`copyFunction` 种子等；见 §4.6）；
  2. 消费 03 的序言/epilogue/帧结构事实，按 06 的语义规格生成 `EhPlan`/prologue/epilogue 保弃；
  3. 关联 FuncInfo ↔ handler stub ↔ 父函数（共享 FI 展开；按 02 的 owner/parent 关联）；
  4. 解析 ThrowInfo/CTA/CT、throw 点、rethrow/dual-use；
  5. 状态槽/状态写识别（Stage 0 只记录地址与写；完整集做数据流）；
  6. try 区/UnwindMap/HandlerType、funclet 入口与 handler 出口（完整集）；
  7. SEH4 scope table/filter/cleanup/共享 handler（Stage 0 分类；完整集做状态/范围）；
  8. 启动 exception_ptr、正常退出、`_set_se_translator`/`_set_new_handler`、RTTI/stdio/locale 正常调用的 SEH4 帧；
  9. 生成 `Stage0Manifest` 与（完整集）`EhFunctionPlan`；诊断/abort。

### 2.2 函数入口/序言/epilogue 的结构消费（入口/窗口统归 02/03）

> **归属**：入口/窗口的发现/归属归 02（A15）；本节列的是 06 需要从 02/03 结构事实中消费的语义形态；`__EH_prolog3*`/`__SEH_prolog4` 的帧 shape 由 03 按 06 的 plan 生成（L4），06 给保弃/语义规格。06 不重新枚举入口/窗口。

| 形态 | 计数 | 识别特征（02/03 结构事实） | Stage 0 | 完整集 |
|---|---:|---|---|---|
| 标准 EH 序言 | 707 | `push ebp; mov ebp,esp; push -1; push handler; mov eax,fs:0; push eax; ...; lea eax,[ebp-0xC]; mov fs:0,eax`；注册节点 `[ebp-0xC]`，state `[ebp-4]` | 保留普通帧；丢弃 `push -1`/`push handler`/`fs:0` 链与 state 初始化；帧 extent 保留（含 EH 槽） | 同样保留帧；state 变 host 变量/帧槽；注册丢弃 |
| `__EH_prolog3` 变体 | 110（95/11/3/1） | call 目标 `0x4EFA56/0x4EFA89/0x4EFABF/0x4EFAF5`；caller 先压 frame_size/参数（例：`push 0xC; mov eax,<FuncInfo?>; call`） | **不得删除 call**；替换为等价正常帧 setup/teardown；丢弃 fs:0/异常注册/state 初始化；保留保存/恢复寄存器、frame extent、GS 由 03/05 处理 | 同上；异常路径由 host 映射 |
| `__EH_epilog3` | 107 call | call `0x4EFB2E`；恢复 fs:0/寄存器/EBP 并返回 | 保留等价正常 epilogue；去掉 fs:0 恢复 | 同上 |
| `__SEH_prolog4` | 38（38 个不同 owner） | call `0x4F1230`；caller 先 `push <frame_size>; push <scope_table>; call`；helper 硬编码 handler `0x4F1290`（`68 90 12 4F 00`） | **不得删除**；替换为正常帧 setup；保留完整 EBP 负偏移范围/保存寄存器；丢弃 fs:0/scope/cookie/SEH state 关联 | 同上 + scope 映射（§2.8） |
| `__SEH_epilog4` | 36 call（34 FUNCTION + 2 CHUNK：`_setlocale` 0x4E9B6F、`__setmbcp` 0x4F3EBC） | call `0x4F1275`；恢复 fs:0/寄存器/ESP/EBP | 保留等价正常 epilogue；去 fs:0 | 同上 |
| inline SEH4 帧 | 1（`__IsNonwritableInCurrentImage` 0x505240） | 直接 `push -2; push 0x54D420; push 0x4F1290; fs:0` 链，不经 prolog4 | 若只有异常路径（被 `0x4F1290` 调）可跳过正常生成；若正常调用须保留正常代码 | 翻译/替换（§2.8） |
| 无 epilog 的 SEH4 帧 | 2（`__callthreadstartex`、`_inconsistency`） | noreturn 路径；无正常 `ret` 调 epilog | 确认不生成回退；保留 noreturn 语义 | 同上 |
| 普通无 EH 函数 | — | 无 FI/无 EH 注册 | 正常翻译；host unwinder 仍可穿过其 host 帧 | 同左 |

**规则**：
- 02/03 的结构识别必须支持 collapsed FUNCTION/CHUNK（`.lst` 看不见的 78 个 handler stub、2 个 epilog chunk 等）；只用 `.lst` 文本扫描会漏。06 消费 02 的窗口集合；窗口缺失/与 06 语义计划不一致 → 构建期 abort（不重复发现）。
- **帧 extent**：对含 EH/SEH4 prologue 的函数，extent = `max(body 访问的最大 EBP 负偏移, helper 压入/保留的槽, frame_size 参数, state/cookie 槽)`；不能只用 helper 的 frame_size 参数（`_setlocale` 0x14 参数 vs `[ebp-0x24]`；`_printf` 0xc vs `[ebp-0x1c]`）。该 extent/帧 shape 由 03 的 `FramePlan` 生成、06 提供 helper 总栈效应与语义保弃；Stage 0 默认保留整个原帧布局（EH 槽即使不用也占位），避免偏移变化。
- **`fs:0` 注册节点 `+8` 是 state，不是 FuncInfo**：state 槽由注册节点/序言推导（本镜像 `[ebp-4]`），不得把节点内容当 FuncInfo。
- 未识别的序言/helper 形态 → 构建期 `EhAbortKind::UnknownPrologue`，不静默跳过。
- `__EH_prolog3_GS`/`__EH_prolog3_catch_GS`/`__SEH_prolog4` 的 guest cookie/GS 检查与 EH 无关，由 03/05 按 `[special-stack-forms §1.4]` 的独立口径决定保留或偏差；**不能把“丢弃 EH”顺手写成“丢弃 GS 检查”**。

### 2.3 C++ EH 元数据识别（FuncInfo / UnwindMap / TryBlockMap / HandlerType）

- **FuncInfo**（36 字节）：`magicNumber:29 + bbtFlags:3`（全部 `0x19930522`/bbtFlags=0）、`maxState`、`pUnwindMap`、`nTryBlocks`、`pTryBlockMap`、`nIPMapEntries`、`pIPToStateMap`、`pESTypeList`、`EHFlags`（0/1）。`nIPMapEntries>0`/`bbtFlags!=0`/未知 `EHFlags` 位 → abort（当前 544/544 为 0）。
- **UnwindMap**（8 字节/项 `{toState, action}`，按 `maxState` 读）；**TryBlockMap**（20 字节 `{tryLow,tryHigh,catchHigh,nCatches,pHandlerArray}`）；**HandlerType**（16 字节 `{adjectives,pType,dispCatchObj,addressOfHandler}`，`pType=0` 为 catch-all，否则指向 guest TypeDescriptor）。
- **函数↔FI**：由序言 handler stub 的 `mov eax, FuncInfo; jmp ___CxxFrameHandler3`（544 个，1:1）关联；共享 FI（94 个/367 函数）必须展开为**逐父函数计划**，不能按 FI 生成一份运行期实例。
- **`EHFlags`**：观测 362/182；`EHFlags & 1` 参与 `___InternalCxxFrameHandler` 的 foreign 路径门控（`0x4F089C`）；13 个 `adj=0x40`（`HT_IsStdDotDot`）catch-all 全在 `EHFlags=1` 帧，81 个 `adj=0` 在 `EHFlags=0` 帧。**语义仍以数据关联+公开 /EH 文档为口径**，构建期按 `EHFlags` / `adjectives` 记录，不在识别阶段擅自把 `/EHa` 当成宿主行为。
- **HandlerType 可支持位**：观测 `adjectives` = `{0,8,9,0x40}`（按值、引用、const 引用、std catch-all）；其他位（volatile/指针/未出现位）当前语料无样本 → abort（完整集可按公开位语义扩展，但需显式测试）。
- **类型数据**：`ThrowInfo`（16B：`{attributes,pmfnUnwind,pForwardCompat,pCatchableTypeArray}`）；CTA `{n,ptr...}`；CT 28B `{properties,pType,mdisp,pdisp,vdisp,sizeOrCopyOffset,copyFunction}`。当前 TI attributes 全 0、pForwardCompat 全 0、CT properties 0/1、CT 全 `(0,-1,0)`、CTA 1/2/3 项；`27` 个 TI 有 >1 CT。**通用 CTA/PMD 支持按数据（§3.3）实现；非零 PMD/虚基/未知 properties 无样本 → abort/实验**（`[eh-patterns §1.2.2/§1.2.7]`）。
- **类型匹配接口只消费 guest 数据**：pType 指向 guest TypeDescriptor（名字在 `+8`，`.?AV...`）；**通用 catch 匹配调用 08 的 `rtti::type_match(handler.handler_type_ea, ct_ea, thrown_ti_ea)`**（`handler.handler_type_ea` 是 `HandlerType*` 的 EA，不是 `pType`）（`___TypeMatch` 语义：TD+8 名字 + CT.properties/HT.adjectives/TI.attributes 约束位）；`td_equal`（`type_info::operator==`，TD+9）只用于 `FindHandler` 异常规格/其它 `operator==` 用途；不建宿主类型、不用宿主 `type_info`；`___TypeMatch` 的 route = **11 R(08)/08 helper canonical**（A6，详见 §2.7/§3.8/§4.6）。

### 2.4 状态槽、状态写与 try 区恢复（完整集；Stage 0 不做）

- **状态槽定位**：由序言注册节点/`__EH_prolog3` 推导（本镜像 `[ebp-4]`；一般不得硬编码，读节点+8）。`__EH_prolog3` helper 也无条件写 state；`sub_4BF940`（`FI 0x54ae0c`）是唯一无 state 写的 EH 函数（只由 prologue 初始化）。**state 槽与 GS cookie 槽不要混用**：GS cookie 位置随 `/GS`/prologue 变，不能假设 EH 函数的 cookie 也在 `[ebp-4]`（`[special-stack-forms §1.4]`）。
- **直接读 0，不等于可丢**：817 EH 函数内 `[ebp-4]` 的非目标直接读为 0；但注册节点地址可能被取用/泄露，未证明无间接读（`[eh-patterns §1.4]`）。因此：
  - **Stage 0 默认**：把 state 写保留为普通内存写（帧槽仍在），不删、不做数据流；这样无需证明无间接读，也不改变正常控制流。
  - **完整集**：把 state 槽映射为 host 局部变量（除非取址/被 funclet 读取则放物化帧）；状态写翻译为赋值；guard/catch 直接读该变量。转换前做全量状态写分类。
- **状态写数据流（完整集）**：
  1. 建 CFG（03 提供）；入口 state = 序言初始化值（本镜像 -1）；每个 handler/action funclet 入口是独立根，按元数据给定 state 域继续数据流。
  2. 常量传播：`mov [state], imm` 直接常量；`mov [state], reg` 追寄存器常量（`xor r,r`→0；`mov`/`or`/`and` 等）；本镜像 2853 写 = 2279 立即数 + 574 寄存器/其他；**6 个 try 函数需要此步**（`0x4bc120,0x483940,0x4ec964,0x512454,0x47c4f0,0x47ce00`）；574 非立即数须逐条定性（`[待核]`：全量是否都能静态确定）。
  3. 若某块输入 state 未知/汇合后不一致 → 构建期 `EhAbortKind::UnresolvedState`（不得静默按“未知”生成 try）。**不采用运行期动态 state 分派作为主方案**（会重新引入 guest EH 运行时/动态 landing pad）。
  4. `try 区 = state ∈ [tryLow, tryHigh] 的可达块`；`catchHigh` 用于 catch 状态上界；handler 入口不是普通 CFG 边；catch-in-handler 的 handler chunk 作为新根继续数据流（`0x43E9F0` 的 12 个 handler→tryLow 是样本）。
  5. **结构化检查**：try 区必须形成嵌套/不相交的层状族（并检查无“从外跳入 try/从 try 跳到外部 handler”的 CFG）；不满足 → 构建期 abort（备选 landing-pad 方案见 §3.2；不默认）。当前语料有 try-in-try（`0x4ECB59`）和 catch-in-handler（15 个 handler→tryLow），要求支持嵌套/重新进入；没有证据证明全部 75 个函数都可结构化（`[待核]`）。
- **UnwindMap 语义**：按 MSVC 的 `while (state > target) { action[state]; state = toState[state]; }`（target 由离开作用域/进入 catch 决定）；Stage 0 不执行；完整集生成 `run_unwind_to_state` 并映射到 guard（§3.2）。
- **action 地址**：1464 非空条目 / 1463 个不同 action，全部在 `.text`；正常路径不通过 action 包装做清理（直接 E8/E9 命中 0）；Stage 0 可视为异常专用，但正常显式析构调用必须保留（§2.9）。

### 2.5 handler/cleanup funclet 与出口/续延

- handler funclet（`addressOfHandler`）与 UnwindMap action 不是 guest 函数入口；构建期按父函数生成内部片段（不注册到函数表，不被 02 当入口，见 §4.6）。共享 FI/共享 action 的代码作为翻译输入；默认**逐父函数**生成，保留各自 frame/state/guard 实例（共享 chunk 不独立成入口）。
- 可访问的帧槽：funclet 通过 `[ebp+offset]` 读写 owner 的局部/对象；因此 owner 函数中所有可能被 funclet 访问的槽必须物化到 guest frame blob（首版可整帧物化，见 §3.1）。
- **handler continuation**：已核 42/146 形态为 `mov eax, offset loc_X; retn`（`eax` = 续延地址；不是普通函数返回）。完整集必须先把 146 个出口全部归类：
  - 已知 42：映射为 host catch/fragment 结束 `goto cont_label`；
  - 其余 104：样本含 `__EH_epilog3`（如 `0x50CA0C`）、`jmp` 共享 rethrow（如 `0x4EB879→0x4EB7E3`）、新 throw（如 `0x429604`）、直接 `ret` 等；**逐个分类**；`__EH_epilog3` 出口 → 走 owner 的正常 epilogue/返回；共享 rethrow/新 throw → host throw/rethrow；不能识别 → abort（`[eh-patterns §1.4.3]`）。
  - **Stage 0 不需要 handler 出口分类**（handler 不生成）；但 Stage 0 清单仍标出其存在/分类未知，供完整集接手。
- **handler 内的 try**：把 handler 片段当新入口继续状态数据流，生成的 catch/handler 代码内仍可包含嵌套 host try/catch（§3.2）。
- `retn imm` 在 EH handler 中是**续延/返回运行时**约定，不能当调用约定清栈依据；ABI 分析（02）不得把它算入正常 `ret n`（`[abi-signature §0/§1]`）。

### 2.6 throw / rethrow 站点识别

- **以函数本体为统一入口**：识别 `__CxxThrowException@8`（`0x4E8A6E`）函数本体及全部直接 call 点（374，含 86 hidden/1 chunk），但**替换/改写函数本体**而不是逐 call 点替换（Stage 0 terminate 桩也覆盖隐藏/间接/dual-use 路径）。`__CxxThrowException` 的 route 为 **11 R(06)**；06 拥有其 host 实现/入口（A21），11 只登记 route/owner。
- **typed vs rethrow**：typed 调用点传 `(pExceptionObject, pThrowInfo)`；零参数调用点传 `(0,0)`（36 `push 0;push 0` + 8 `xor reg; push reg;push reg`）；4 个 handler 通过 `jmp` 到共享 call 点，路径上 args 仍为 0（dual-use 的 call 点同时被 typed 路径使用）。**本设计由函数本体按实参判定**：两实参均为 0 → `throw;`/rethrow；否则 typed throw。这样不依赖对 4 个共享 call 点做静态路径拆分；但仍须在识别中标记这 4 个点并验证“typed 路径的两个实参非零、rethrow 路径都是 0”（`[已核]` 数据支持；`[待核]` 运行时/全量验证）。
- **rethrow 的活跃异常**：host runtime 维护 per-thread 活跃异常栈；`throw_cxx(0,0)` 若无活跃异常 → `EhAbortKind::RethrowWithoutException`（target 相应行为可能 terminate/异常；此处按 loud abort，待实验）。
- **非 C++ throw（`__TI2PAD` 19 个）**：typed throw 的对象是 4 字节简单量（字符串字面量指针等）；CTA `.PAD`/`.PAX` properties=1；无 handler 捕获简单类型。完整集按 CTA 通用匹配；Stage 0 一样走 terminate 桩。
- **显式 `RaiseException`**：`0x4E8AB0` 在 `__CxxThrowException` 内部（被本体替换后不再走）；另 3 处（FP helper、`__ExceptionPtr::_RethrowException`、`0x47F8A5` 的静态不可达 null 分支）归 07/08/11；06 只在 Stage 0 清单中列出、要求其 terminate，不设计路径。`RtlUnwind` 3 个调用点属 guest EH 运行时；完整集被 host 运行时替代后不应执行（若仍执行 → abort/接口 11）。
- **address-taken/indirect throw**：`__CxxThrowException` 是符号引用；函数本体替换覆盖间接调用；无需枚举所有 call 点作为生成入口。仍需为清单/验证枚举 374 点（含 hidden）。

### 2.7 异常对象与类型数据的识别（与 08 的接口）

- **ThrowInfo/CTA/CT** 的地址与字段由构建期识别；**运行期按 guest 指针读取**（动态 throw 的 TI 可能不是构建期表内已知项）。`pmfnUnwind`/`copyFunction` 目标须被 02 作为函数发现种子（从 `.data` 引用进入；可能是 thunk/subroutine，不一定是普通 call 目标）。
- **类型名**：`pType` → TypeDescriptor；名字是 MSVC 装饰名（`.?AV...`）。比较规则：
  - `___TypeMatch` 语义（**通用 catch 匹配**）：从 TypeDescriptor `+8` 比较名字，并检查 `CT.properties & 2 → HT.adjectives & 8`、`TI.attributes & 1/2 → HT.adjectives & 1/2` 等约束位；指针相同为快速路径；
  - `type_info::operator==` 语义（**只用于** `FindHandler` 异常规格分支/`_Get_deleter` 等）：跳过首字符 `.` 后从 `+9` 做 `_strcmp`；**不是**通用 catch 匹配；
  - 不比较地址；跨模块同名类型可比较相等（`[rtti-exception §1.3/§1.5/§5.5]`、`08 §3.2`）。
- **CTA 驱动匹配（A6）**：typed handler 的 `pType` 与 thrown `ThrowInfo` 的 CTA 逐项比较；**每个 CT 调用 08 的 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`**；命中项携带 `mdisp/pdisp/vdisp/size/copyFunction`，用于调整指针/构造 catch 对象。`type_match` 的 `handler_type_ea` 是 **HandlerType 的 EA（`HandlerType*`；`pType@+4`/`adjectives@+0`）**，不是 `pType`（TypeDescriptor 地址）；`ct_ea` 是 CTA 项，`thrown_ti_ea` 是 thrown ThrowInfo；06 不把匹配简化为 `td_equal` 名字比较。当前所有 CT 为 `(0,-1,0)`，无基类/MI handler 样本，但 27 个 TI 有多 CT；完整集实现通用 CTA（含 base/PMD），无样本路径需实验/显式 abort。
- **catch-all/HT/EHFlags 仍由 06 负责**：`pType==0` 的 catch-all、`HT_IsStdDotDot`、`EHFlags bit0`、foreign 可接条件不与 `type_match` 的 CT/TI 位测试混在一起（A6）。
- **`pESTypeList=0`**（全部）：异常规格未启用；`FindHandler` 的 `std::bad_exception` 特别比较（`0x4F05F8`）只在非空异常规格/`PTD+0x94` 分支；当前静态不可达；若将来出现非零规格 → 由 06/08 另立接口（当前不进第一期）。
- **接口（A6，08 提供/06 消费）**：`td_name(g32)`、`td_equal(g32,g32)`（`type_info::operator==` 语义，仅异常规格/其它 `operator==`）、**`type_match(g32 ht, g32 ct, g32 ti)`（`___TypeMatch` 语义，通用 catch 匹配；`ht` 是 **`HandlerType*` EA**，不是 `pType`/TypeDescriptor 地址）**。06 不调用宿主 `typeid`/`type_info`、不生成宿主异常类层次。`___TypeMatch` 的 route = **11 R(08)**（08 helper 为 canon；若保留 guest T 版本必须与 helper 逐位等价并由夹具锁定，默认不需要）。`___RTtypeid`/`___RTDynamicCast` 的实现是 08 的；它们的 SEH4 帧归 §2.8 的 per-owner 决策。

### 2.8 SEH4 识别（scope table / filter / cleanup / 正常路径）

- **帧**：38 个 `__SEH_prolog4` + 1 inline；36 个 `__SEH_epilog4`；39 scope table；handler 硬编码 `0x4F1290`。识别 call 目标、scope table 立即数、scope table 头部 4 个 cookie dword、record `{EnclosingLevel, FilterFunc, HandlerFunc}`。
- **record 分类**：`FilterFunc != 0` → filtered（14；`__except` 形状）；`FilterFunc == 0` → cleanup（33；`__finally` 形状）。`EnclosingLevel` 链决定嵌套；`[ebx+0xC]`（EstablisherFrame 状态）由 handler 读，**状态写/作用域范围需完整集补齐清点**（当前报告未给 SEH4 state 写计数；`[待核]`，见 §7）。
- **共享 handler `0x4F1290`**：不在 guest 正常入口；分析其语义（cookie 校验、unwind 分支、`[ebx+0xC]` state、scope 遍历、filter 返回值、`_EH4_*`、`0xE06D7363` 时 `__IsNonwritableInCurrentImage` + `___DestructExceptionObject` 钩子）。Stage 0 不生成；完整集由 host 运行时等价实现（§2.8/§3.3）。
- **正常路径 vs 异常路径**：
  - prologue/epilogue **每次调用都执行**（正常帧）；
  - filter/handler 仅异常派发/展开执行；
  - **filter=0 cleanup 代码的正常路径**：27/38 个 prolog 函数内有 33 个直接 call 到自己的 filter=0 handler（0–9 字节近邻；无任何指向 filtered handler 的直接 call）；例 `_setlocale`、`_printf`、`_fflush`、`__onexit`、`_flsall`。这些是正常指令流，**不能删**；Stage 0 保留，完整集翻译为可被正常调用/guard 调用的片段。
  - 11 个无内部直接 call 的函数要逐个确认正常清理形态（`[cost-eh §9.4 S0-4]`）；不能假定“无直接 call = 无正常清理”。
  - **`__except1`/`__except2` 不是 filter**：5/1 个调用点在 `_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`，是 FP 数学错误 helper。**默认 M1（09/11）route 为 R(09)，不生成；若被直接到达则 trap/terminate**；M2/保留 guest 数学时按 09/11 route 保留为 FP 数学 helper（A17）。06 只保留“不是 SEH4 filter、不得误删为 filter”的识别，不无条件“保留为普通 FP 代码”。
  - **`___tmainCRTStartup` 帧**：normal prologue/epilogue 包住 `_WinMain` 调用；filter `0x4EDBA0` 调 `__XcptFilter`；Stage 0 保留帧、filter 变 terminate；完整集按 per-owner 路线（§3.3/§4.6）。
  - **`__callthreadstartex` 帧**：同理（线程启动；正常路径若进入线程）；filter 也是 `__XcptFilter`。
  - **inline 帧** `__IsNonwritableInCurrentImage`：只由 `0x4F1290` 的 C++ 异常码路径调用（异常专用）；Stage 0 可跳过；完整集若保留 guest `0x4F1290` 路径才需要翻译它/替换它（与 §3.3 的钩子归属一起处理）。
- **`__SEH_prolog4` 参数不是完整帧**：`push frame_size` 只是 helper 的显式部分；helper 还压入 EH/cookie/state/保存寄存器/scope table；函数体使用的 `[ebp-负偏移]` 可能更大。必须按 §2.2 的 extent 规则。
- **SEH4 filter 语义分类**（逐条为完整集必须实现或交给替换路线）：
  | 类别 | 帧/filter（EA） | 行为 | 06 处理 |
  |---|---|---|---|
  | AV/非法指令 | `___RTtypeid` 0x4EE4EF、`___RTDynamicCast` 0x4EE8B6、`___set_fpsr_sse2` 0x505D65、inline `__IsNonwritableInCurrentImage` 0x5052CB | 直接检查异常码 `0xC0000005` / `0xC000001D` | 读取 07 提供的 record；匹配则进 handler；不匹配继续搜索 |
  | FP/signal | `__callthreadstartex` 0x4EA33D、`___tmainCRTStartup` 0x4EDBA0 | 调 `__XcptFilter`（FP 码映射） | `__XcptFilter` 唯一 owner = **11 T(full)** + **09 提供 FP 码表** + **06 调用/消费**（A17）；07 只提供 record/视图；逐步 disposition 由 owner 落 P0；Stage 0 filter 终止/不生成 |
  | CLR/异常规格 | `___FrameUnwindToState` 0x4EFDB6、`CallCatchBlock` 0x4F0037 | CLR 码/规格检查；`0xE06D7363` 分支 | host 运行时替代这两个 guest EH runtime 函数；其 SEH4 帧随之消失（§2.8/§4.6） |
  | 恒真/防御 | `___DestructExceptionObject` 0x4EFE9C、`___BuildCatchObjectHelper` 0x4F02AE、`___BuildCatchObject` 0x4F0347、`terminate` 0x4F0E80、`_inconsistency` 0x4F0ED0 | 直接返回 1/按第二参数 | 按 host 运行时语义替代或翻译；不得静默跳过 |
  | C++ 码防御 | `__ArrayUnwind` 0x4E7834 | C++ 码 → terminate，其他 0 | 同上 |

  以上 14 个非零 filter 全部在 §3.3.3 的异常码表内；`__except1/2` 不在此表。
- **per-owner route（A21）**：每个 SEH4 frame owner 标 06 三值 `EhOwnerRoute {T,R,A}`，映射到 11 的五值 `CrtRoute {T,R,F,S,Abort}`：`T→T`、`R→R/F/S`（具体 kind 由 11 `CrtEntry.route`/`owner` 决定）、`A→Abort`；11 的五值路由是生成/运行期真源，06 存三值并引用 11 route。`T` 翻译该 owner 的 SEH4 帧；`R` 表示不翻译（由 11 的 R/F/S 实现承接，替换实现必须承接该 owner 的正常 prologue/epilogue、filter/cleanup 可观察行为或显式登记差异）；`A` 用于 Stage 0/未支持路线，必须在生成物/诊断中响亮。**不得同一 owner 同时 T/R 产生双重清理**。
- **A17/A21 的 per-owner 登记（06 只登记消失/保留，不替 11/09 裁决）**：

| 符号/族 | route | owner / 06 处理 |
|---|---|---|
| `__CxxThrowException` | 11 **R(06)**（函数级） | 06 拥有 host 入口/Stage 0 终止；guest body 不生成 |
| EH runtime（`___CxxFrameHandler3`/`FindHandler`/`CallCatchBlock`/`__BuildCatchObject*`/`___DestructExceptionObject`/`___FrameUnwindToState`/`_EH4_*`/`0x4F1290`） | 11 **R(06/07/08)** | 06 拥有 EH runtime 实现（A21）；不生成 guest 版本 |
| `___TypeMatch` | 11 **R(08)** | 08 helper canonical；06 调用 `type_match`（A6） |
| `__XcptFilter` | 11 **T(full)** + 09 码表 | 06 在 SEH4 filter 中调用/消费；Stage 0 不生成、filter 终止（A17） |
| `___set_fpsr_sse2` | 11/09 route；M1 = R(09)/不可达 | M1 帧消失（06 per-owner 表记 `NotGenerated`）；M2 = T 且带 SEH4 AV/ILL filter |
| `__except1`/`__except2`/`__raise_exc*`/`__handle_exc`/`__87except` 等 | 11/09 route；M1 = R(09)/不生成 | M1 若直接到达 trap/terminate；M2 保留为 FP 数学 helper；06 只确认“不是 filter” |
| `___tmainCRTStartup`/`_setlocale`/`_printf`/`_fflush`/`___RTtypeid`/`___RTDynamicCast` 等 SEH4 owner | per-owner T/R/A | 06 按 11 route 生成/不生成；正常帧/清理见 §2.9；RTTI 的 AV filter 路线待 08/11 |

  上表的 `NotGenerated` 只表示 06 不生成其 SEH4 帧；它必须与 11 的 route 表一致性校验，不能出现“11 说 R、06 仍生成”或反之。

### 2.9 正常路径 class 分类（Stage 0 清单的核心）

| 结构/函数 | 正常路径依赖？ | Stage 0 处理 | 依据 |
|---|---|---|---|
| 707 标准 EH 序言的注册段 | 否 | 丢弃 `push -1`/handler/`fs:0`；保留帧/局部/保存寄存器/探测 | `[cost-eh §9.1.1]` |
| `__EH_prolog3*`/`__EH_epilog3` | **是**（帧分配/恢复） | 保留 call 的等价正常 setup/teardown；丢 fs:0/state/异常注册 | 110/107；helper 字节 |
| `[ebp-4]` state 写 | 否（直接读 0） | 默认保留为普通内存写（帧槽在）；不删；不数据流 | 2853 写；间接读未证伪 |
| 标准/SEH4 的 handler、catch funclet、Unwind action | 否（正常析构显式调用） | 不生成为正常入口；Stage 0 异常路径 terminate | 1609 个 action/handler 地址直接 E8/E9 命中 0 |
| `__CxxThrowException` 本体与 374 call | 否（除正常退出） | 函数本体替换为 terminate 桩；不逐点改 | 86 hidden/4 dual-use；函数本体覆盖 |
| `__CxxFrameHandler3`/544 stub/`__catch$` 20 | 否 | 不生成/不调用；若执行 terminate | 异常派发用 |
| SEH4 scope table/47 record/`0x4F1290`/14 filter | 否（filter/handler 仅异常） | 不生成/不调用；`0x4F1290`/filter 若执行 terminate | `[seh-bridge §1.9.6]` |
| SEH4 prologue/epilogue | **是** | 保留等价正常帧；去 fs:0/scope/cookie 关联 | §2.2 |
| SEH4 filter=0 cleanup 代码（27/38 函数内 33 直接 call） | **是（正常 call）** | 保留正常可达代码与调用；只删 scope/filter 注册与异常派发；11 个无 call 函数逐个确认 | `[cost-eh §9.1.2]` |
| 正常显式析构、`__ArrayUnwind`/eh vector 清理 | **是** | 保留；不得因丢 EH 元数据而删 | `[cost-eh §9.1.1]` |
| `__except1`/`__except2`/`__raise_exc*` | **M1 默认否**（数学入口 R(09) 后不可达） | M1 不生成/若直接到达 trap/terminate；M2/保留 guest 数学时按 09/11 route 保留；06 只保证不误删为 filter（A17） | `[seh-bridge §1.9.5]`、`09 §3.8`、`11 §3.2.3` |
| `___set_fpsr_sse2` | M1 默认否（route R(09) 不可达）；M2 是（启动设置） | 按 11/09 route；M1 帧消失（per-owner 表记 NotGenerated）；M2 T 且带 SEH4 AV/ILL filter；正常帧/清理按需（A17） | `[seh-bridge §1.9.6]`、`11 §3.2.2/§3.10` |
| `_setlocale`/`_printf`/`_fflush`/`___RTtypeid`/`___RTDynamicCast` 等 SEH4 函数 | 部分/正常可达 | 若正常被调，保留正常帧/清理；filter 异常语义 Stage 0 terminate；不能当“只在启动”；per-owner route 按 11 五值表 | `[seh-bridge §1.9.6]`、`11 §3.10.3` |
| `__XcptFilter` | 完整集 filter 路径；Stage 0 否 | 11 T(full)+09 码表+06 调用；Stage 0 不生成、filter 终止；不是数学入口（A17） | `11 §3.2.2/§3.10.2` |
| `___TypeMatch` | 否（08 helper canonical） | 11 R(08)/08 helper；06 调 `type_match`；不生成 guest 版本（A6） | `08 §3.2`、`11 §3.2.2` |
| `_set_se_translator`/`_set_new_handler` 安装（0x4122CE/0x41389C） | **是**（主循环入口/退出） | 保留 guest 函数或按返回值语义 stub；不维护 translator；不桥接异常 | `[seh-bridge §1.3]`、`[tls-lifecycle §1.4]` |
| `_InitBadAllocException`/`__ExceptionPtr` 启动/退出 | **是（无条件）** | 由 08/11 的 `StartupExceptionPtrRoute`（默认 Keep）派生的 `Stage0Disposition`（RetainStartupModel/StubStartupModel）；06 不独立裁决（A13） | XCU 0x51D560；atexit 0x51C423 |
| `Command_Exit_Exception` 正常退出 throw/catch | **是**（若验证路径含退出） | 06 唯一拥有 `NormalExitSpecialOverride`（call_ea 0x4123C4+owner+handler+Stage0 disposition）；S0-6A/B 待决；11 `CrtCallOverride` 引用、03 消费、12 验证、01 接缝（A12） | 0x4123C4/0x413551 |
| 硬件 fault | 正常不应触发 | 07 捕获 → Stage 0 terminate；不构造 guest ER/CONTEXT/`SE_Exception`、不调 translator | `[cost-eh §9.6]` |

**分类原则**：一个函数/块若存在正常路径调用（直接 call、寄存器间接/取址后可证）必须是 `KeepNormal`；只有证明所有入口均为异常路径才可 `ExceptionOnly`。不能因为“它在 EH 元数据里”就删；不能因为“名称里没有 `__try`”就认为没有 SEH4。

### 2.10 启动 `exception_ptr` 与正常退出

#### 2.10.1 启动 `_InitBadAllocException`/`__ExceptionPtr`

- 识别锚：XCU 初始化表 `0x51D560 = 0x51C2A9`；`__cinit` 遍历；`_InitBadAllocException 0x50CBB1` → `_CopyException 0x50CA1F`（构造 `EHExceptionRecord`：`0xE06D7363`、magic `0x19930520`/`0x1994000`、`ThrowInfo`）→ `__ExceptionPtr` 构造 `0x50C332` → `_CallCopyCtor 0x50C2BA`；退出 atexit `0x51C423` → `__ExceptionPtr::~`/`_DeleteExceptionPtr`；`EncodePointer`/`DecodePointer` IAT（shim）。
- **对象模型**：guest `__ExceptionPtr` 是 guest 堆对象（0x54 字节，`shared_ptr<__ExceptionPtr>` 形态），由 guest `CT.copyFunction` 独立复制/拥有（A23）；启动期使用 guest `ThrowInfo`/`CTA`/copy ctor/dtor；**不读 PTD `+0x88/+0x90`，不调 `std::current_exception`**；成功路径不抛，失败路径（malloc 失败等）抛 `bad_alloc` → Stage 0 终止。
- **唯一 route 来源（A13）**：由 **08/11 给出 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep）**；06 的 Stage0 disposition 从它派生（`Keep → RetainStartupModel`，`Stub → StubStartupModel`），01 manifest 布尔、12 构建标记/验证也从同一 route 派生；**06 不独立裁决 Keep/Stub**。若 route 缺失 / `Stub` 但 08/11 未提供等价物 → 构建期 abort（`ExceptionPtrStubUnproven`）。
  - **Keep**：`_InitBadAllocException`/`_CopyException`/`__ExceptionPtr`/`_CallCopyCtor`/atexit 作为普通 guest 代码运行；保留 ThrowInfo/CTA/guest 对象数据与 guest 堆；正常帧按 §2.2；成功路径不依赖 host EH/`__CxxFrameHandler3`/PTD；失败路径 hit throw 桩 → terminate；退出析构正常。需要 08 确认对象模型/启动路径、04 确认 guest 堆、11 确认这些函数不被替换。
  - **Stub**：替换 XCU `0x51D560` 与 atexit `0x51C423` 的调用，不构造 `m_badAllocExceptionPtr`；必须登记 `_BadAllocException` 回退/new 失败路径的显式差异，并由 08/11 提供等价物。不能无操作地“忽略”后仍让依赖它的代码运行。
- **完整集**：**`__ExceptionPtr` 是独立的 guest 对象**（CTA copy/dtor；与 06 的 thrown-object/`ExceptionState` 不是同一对象，A23）；由 08/11 负责其对象模型、启动/退出与析构；**06 不替它释放**。06 只提供 `EhThreadState` 的异常事件/可选 guest record 接口（§3.4/§4.4）；`on_exception_copy/release` 钩子仅用于 `current_exception` G/H（若支持）或显式 host `exception_ptr` 引用，不改变启动 Keep 对象模型。`std::current_exception` 只在 PPL 条件路径（WMV/MP4 的 MFSession；本安装 171 部影片全 `.MPG`，正常路径不进入）——若支持该条件路径，才需要 guest PTD `+0x88/+0x8c/+0x90` 同步或替换 `_CurrentException`；当前正常 MPG 路径按 0/N gate 处理（`[rtti-exception §5.3/§5.4]`、`08 §3.5/§3.6`）。**不设计 exception_ptr 实现本身（08）**。

#### 2.10.2 正常退出 `Command_Exit_Exception`

- 事实：`sub_412290` 主循环在 `GetMessageA` 返回 0 时 `0x4123B8 push __TI1?AVCommand_Exit_Exception@@`、`0x4123C4 call __CxxThrowException@8`；同函数 catch `0x413551`；`0x41389A` 做 `_set_se_translator(0)`/`_set_new_handler(0)` 并返回；`_WinMain` 在 `0x4BB517` 调 `sub_412290`，之后才进入 `0x4BB51C` try（`catch(...)` 在 `0x4BB564`）。Quit = `PostQuitMessage` → 主循环退出；不是 WndProc SEH（`[seh-bridge §1.7]`、`[cross-review §6]`）。
- **唯一数据项（A12）**：06 定义 **`NormalExitSpecialOverride`**（`call_ea=0x4123C4`、`owner=0x412290`、`handler_ea=0x413551`、`Stage0Disposition::NormalExitSpecial`、S0-6A/B 使能标志；见 §4.1）；11 的 `CrtCallOverride` **引用**它（不另造字段），03 消费它生成该 call 点的分支，12 验证，01 只接退出接缝；`ThrowPlan.exit_normal` 已删除（不再有第二真源；正常退出只由 `NormalExitSpecialOverride` 表示）。S0-6A（接受 abort）vs S0-6B（特判/最小 host try）仍为待决项，两种路径都保留数据支持。
- **Stage 0 选项（不裁决）**：
  - **S0-6A 接受 abort**：所有 throw 走桩，正常退出在 `0x4123C4` terminate；必须写“退出即 abort”偏差。若已知验证路径只跑到某屏后外部杀进程，可能看不到；若路径含关闭窗口/正常退出，必须接受此偏差。
  - **S0-6B 特判**：把 `0x4123C4` 这一处（及同函数 catch `0x413551`）标为正常退出路径（`NormalExitSpecialOverride`），在生成期改写为**不抛异常的控制转移**（跳至 catch handler 的正常继续块，或按 `CrtCallOverride` 的最小 host try 子配置）或对该函数生成一个**最小 host try/catch**（只覆盖这一个函数/这一个 try，需恢复该函数 try 区；不扩散为 Stage 0 通用能力，且按 A30 作为显式单函数/TU 子配置）。必须验证：
    1. catch handler 是否读取 catch 对象（`Command_Exit_Exception` 对象字段）；若读取，需要构造/保留对象或用最小 host catch 物化；
    2. throw 到 catch 之间的正常局部清理（`[ebp+var_75C]` 等）是否被跳过；
    3. `0x41389A..` 的 `_set_se_translator(0)`/`_set_new_handler(0)`、返回、`_WinMain` 清理段是否照常执行（`_WinMain` 的 try 在其后，不会捕获本异常）。
  - 影响：A 最省（不做 S0-6，省去其 0–3 人日）；B 需要构建期/实验（`[cost-eh §9.4 S0-6]`，约 0–3 人日）。**完整集**自然用 host throw/catch 处理 `Command_Exit_Exception`，无需特判；不要因此把 Stage 0 的 S0-6 当作完整集已实现。

### 2.11 误判/缺失/歧义的统一处理

- 所有“识别不了”的情况都必须产生带 EA/原因的诊断，且默认 **构建期 abort**（不静默降级、不静默删）：未知序言/helper 形态、未知 `EHFlags`/bbtFlags、`nIPMapEntries>0`、`pESTypeList!=0`、未知 `HandlerType.adjectives`/CT properties/非零 PMD、未知 handler 出口、非结构化 try 区、状态写不可静态化、共享 FI 无父函数、SEH4 scope table 不合法、`__SEH_prolog4` 类型未知、SEH4 state 未知、未知 owner route、重复 owner route、跨栈切换的异常路径、`throw`/rethrow 缺失活跃异常、host 编译器拒绝生成形态等。
- 运行期遇到未生成/未识别入口（例如调用了本应被替换的 `0x4F1290`/`___CxxFrameHandler3`/`RtlUnwind`）→ 响亮 terminate（带 guest EA、线程、原因），不静默继续。

---

## 3. 生成 / 运行期设计

### 3.1 Stage 0 生成形态

**目标**：只生成正常路径；不生成 host try/catch/landing pad（S0-6B 的唯一函数特例除外）；不执行 guest EH/SEH4 派发。

#### 3.1.1 生成规则

| 输入 | Stage 0 输出 |
|---|---|
| 标准 EH 序言 | 普通 C++ 函数帧（host 局部/帧 blob）；删除注册段；state 槽保留为帧内普通内存；不放 fs:0 链 |
| `__EH_prolog3*`/`__EH_epilog3` call | 展开为等价正常帧 setup/teardown（保存/恢复 EBX/ESI/EDI/EBP、frame extent、栈调整）；去 fs:0/state 注册；GS 按 03/05 的决定 |
| `__SEH_prolog4`/`__SEH_epilog4` call | 同上；保留完整 EBP 负偏移范围；去 scope table/cookie/EH state 与 `0x4F1290` 关联 |
| EH/SEH4 handler、action、filter、handler stub、`__catch$` | 不生成；若被直接调用（正常可达的 cleanup 代码除外）→ 转到统一终止路径 |
| `__CxxThrowException` 本体 | 生成 terminate 桩：记录实参（对象/TI/EA）/线程/调用点，然后 `eh::stage0::terminate(EhAbortKind::GuestThrow,...)`；374 call 点（含 hidden/dual-use）自动覆盖 |
| `RaiseException`/`RtlUnwind`/`0x4F1290`/`___CxxFrameHandler3` | 若执行 → terminate（Stage 0 不维护 guest SEH 链/translator）；其 shim 入口由 07/10 提供 |
| 硬件 fault | 07 捕获 → 07 的 `terminate_guest_fault(FaultRecord, "stage0")`（A2；06 不自定义 `FaultInfo`/`ForeignRecord`）；无 guest ER/CONTEXT/`SE_Exception`/translator |
| SEH4 filter=0 cleanup（正常可达） | 保留正常指令与直接调用；其代码作为 owner 内片段/普通调用目标；不因删 scope 而删 |
| 启动 exception_ptr | 由 08/11 `StartupExceptionPtrRoute`（默认 Keep）派生：Keep 保留 guest 路径 / Stub 显式替换；06 不独立裁决（A13） |
| FP 数学错误 helper（`__except1/2`/`__raise_exc*` 等） | 默认 M1：11/09 R(09)、不生成；若直接到达 trap/terminate；M2/保留 guest 数学时按 09/11 route 保留（A17） |
| 正常退出 `Command_Exit_Exception` | S0-6A 终止；S0-6B 使用 06 的 `NormalExitSpecialOverride`（EA 0x4123C4 + owner）+ `CrtCallOverride` 引用，03 消费、12 验证；S0-6B 是显式窄 EH 子配置（A12/A30） |
| 正常 RTTI/stdio/locale/FP SEH4 帧 | 保留正常帧/清理；filter 语义终止；`__XcptFilter` 由 11 T(full)+09 码表+06 调用，Stage 0 不生成 |

#### 3.1.2 终桩与诊断合同（Stage 0）

`eh::stage0` 提供**唯一** guest-throw 终止入口；硬件 fault 不定义 06 自有类型，直接使用 07 的 `FaultRecord`/`terminate_guest_fault`（A2）。具体退出码/日志格式由 12 定；不得两端不一致：

```cpp
enum class EhAbortKind : uint8_t {
  GuestThrow, GuestRethrow, GuestCatch, GuestCleanup,
  Seh4Filter, Seh4Handler, Seh4SharedHandler, GuestHardwareFault,
  GuestSEHChain, UnknownEhPattern, HostInternalException
};
struct EhAbortSite {
  g32 ea;            // guest EA（构建期已知则填；运行期按调用点填）
  g32 owner;         // 所属 guest 函数入口（已知则填）
  const char* name;  // 符号/可读名（没有则 "sub_XXXXXX"）
  uint32_t thread;   // guest 线程号
  const char* detail; // 如 "throw TI=0x... obj=0x..."
};
namespace eh::stage0 {
  void terminate(EhAbortKind, const EhAbortSite&); // guest throw/Stage0 终止
  // hardware fault: 07::terminate_guest_fault(const FaultRecord&, const char* why)
  // 06 不定义 FaultInfo/ForeignRecord（A2）；Stage 0 不构造 guest 记录。
}
```

- 记录：guest EA/函数名、线程、调用点、异常类型名（若可从 TI/TypeDescriptor 安全读取）；硬件 fault 的日志字段/摘要由 07 的 `FaultRecord` 提供，06 不另定义记录；不 dump 大块 guest 内存。
- 退出：`std::_Exit`/`abort` 的选择与退出码由 12 统一（与 07 的终止合同一致）；两端一致；不允许静默忽略。
- 生成代码**不**捕获/吞掉 host 内部异常：host 运行时/shim 的错误不能被 guest 当成异常；Stage 0 生成函数不依赖 host try/catch。
- **编译设置（A30/L5）**：Stage 0 生成 TU 默认**关闭 host C++ EH**（`-fno-exceptions`/不传 `/EH*`，按 12 B8）；仅 **S0-6B 的显式单函数/TU 子配置**保留最小 host try；完整集/可传播 guest 异常的生成函数**不得** `-fno-exceptions`。`T-EH` 判据是“无 host C++ EH landing pad/异常处理器”，不是“无 `.pdata`/unwind 表”；生成 TU 关闭 host EH 不等于 runtime/shim 不保有宿主内部异常边界 catch（其边界 catch 只捕获 host 内部异常，不能把 host 异常变成 guest catch）。

#### 3.1.3 帧/局部与 Stage 0 的边界

- 含 EH/SEH4 prologue 的函数：默认保留完整 guest 帧布局（或至少保留所有可能被 cleanup/funclet 访问的槽）作为 host 内的 guest frame blob；guest `[ebp+offset]` 映射到该 blob；host 栈帧维护信息不暴露给 guest。**Stage 0 不需要判断哪些槽可 SSA**——保留整帧是本阶段的合法简化；后续完整集/03 可优化（必须保持 handler/cleanup 可访问的槽）。
- 正常显式析构、`__ArrayUnwind`/eh vector 清理：正常调用照常生成；不依赖 UnwindMap action 的异常包装。
- 动态 alloca/fuzzy-sp/GS：属于 03/05 的帧 lowering；06 只要求保持 EBP 偏移与帧 extent 正确，并为后续 funclet 访问保留槽；不在这里解决。

### 3.2 完整集：C++ EH → host C++ 异常

#### 3.2.1 总体结构

- 生成代码以 **host C++ 的 try/catch + RAII 清理 + 宿主编译器生成的 unwind/landing pad** 表达 guest C++ EH；宿主 unwinder 逐帧展开；不维护 guest `fs:0` 链、不执行 guest `___CxxFrameHandler3`/`RtlUnwind`、不按 IP 查 FuncInfo。
- **搜索先于展开（A1）**：完整集的异常路径分为两阶段：07 驱动的 **search 阶段**（`guest_dispatch_search(view)`，评估 SEH4 filter / C++ frame foreign translator / `/EHa` catch-all；见 §3.7）与 host unwinder 的 **phase 2**（清理/展开/进入选中 handler/C++ typed catch 匹配）。host landing pad/catch 不得用来替代 search 阶段的 filter/translator 副作用；06 生成/登记 `GuestFrameDesc`/`GuestFrameNode`，提供 `call_filter`/`foreign_eligible`/`throw_selected`。C++ typed/catch-all 的 catch 选择仍由 06 的 host catch 在 phase 2 完成；两者的 `GuestExceptionView` 由 07 统一（C++ 视图由 06 `cpp_exception_view()` 提供）。
- **guest 异常类型不映射为宿主类型层次**：统一 host 异常类 `eh::GuestThrow`（仅承载 `ex_id` 句柄），catch 用 `catch (const eh::GuestThrow&)`；类型匹配全部按 guest TypeDescriptor/CTA 手工完成（typed 匹配调用 08 `type_match`，A6）。这样 MSVC x64 与 Itanium/AAPCS64 两端 guest 语义一致，不引入宿主 `type_info`/名称。
- **EH runtime 归属（A21）**：`eh_runtime`/`__CxxThrowException`/异常对象/匹配/SEH4 语义由 **06** 实现；11 只登记 `CrtRoute`/owner/声明，07/08 引用 06 的接口（不再写“EH runtime 待 11”）。
- **构建期静态表**：`EhFunctionPlan` 中的 UnwindMap/TryBlockMap/HandlerType 以生成期已知的 host 静态数组/函数指针保存；运行期不再读 guest FuncInfo。动态数据（ThrowInfo/CTA/TypeDescriptor/异常对象）仍经 guest 句柄读取。
- **帧**：含 EH/SEH4 的函数把 guest frame blob（arena 内）作为 `FrameHandle`；handler/action/filter/catch 对象通过 EBP 偏移访问同一 blob；host 局部变量仅在证明不被 funclet/地址取用，或首版直接全部物化。`dispCatchObj` 是 EBP 负偏移，写入 blob。
- **状态**：state 槽变 host 变量（或 blob 内的槽），guest 的状态写翻译为赋值；guard/handler 读同一状态；`nIPMapEntries=0` 不再需要运行期 IP map。

#### 3.2.2 生成函数形状（伪代码）

```cpp
void lift_4B5090(FrameHandle guest_ebp /* host ABI 参数按 02/03 */) {
  eh::FrameFrame f{guest_ebp};             // 物化帧（或 host 局部 + 帧句柄）
  uint32_t state = 0xFFFFFFFF;             // 由序言初始化；或 blob 槽
  eh::FrameGuard fg{f, fi_4B5090, &state}; // 离开本帧时 run_unwind_to(-1)

  // 正常基本块（由 03 按 CFG 生成；state 写入 = 赋值）
  ...
  state = 0;                               // 原 mov [ebp-4],0（进入 try）
  try {
    eh::TryGuard tg{f, fi_4B5090, 0, &state}; // 析构：run_unwind_to(tryLow-1)
    ... try 区基本块（state ∈ [tryLow,tryHigh]）...
    // 正常离开 try：guest 自己的 state 写/显式清理（保留）
    state = 0xFFFFFFFF;
  } catch (const eh::GuestThrow& ex) {
    if (!eh::dispatch_handlers<float...(handler meta)>(ex, f, fi, tb, &state)) {
      throw;                                // 没有 handler 命中 → 继续 host 展开
    }
    // dispatch_handlers 命中时：
    //  1) run_unwind_to(f, frame, tryLow - 1)（若尚未由 tg 做）
    //  2) 按 CTA/HandlerType 物化 catch 对象到 f + dispCatchObj（或按引用存指针）
    //  3) 进入 handler 片段（原 guest handler 代码内联）；handler 内 state 写照常
    //  4) 出口通过 goto cont_label 或 return/throw（按 146 分类）
    //  5) end_catch：释放本 catch 对异常状态的引用（可能触发 pmfnUnwind）
  }
  // 其它 try 块/catch-in-handler 按状态范围嵌套生成
  ...
}
```

**要点**：

1. **guard 的语义**：`run_unwind_to_state(frame, target)` 按 guest 的 `while (state > target) { action[state]; state = next[state]; }` 实现，调用生成的 action 片段；guard 在正常路径也会析构，但因为 guest 的正常代码已把 state 写到范围外/已执行显式清理，guard 只清理仍处于范围内的状态——这与原型 `[prototype eh-seh §3.2]` 的做法一致，避免双清。**正常显式清理与 guard 必须共用 state 的同一套写点**。
2. **try/catch 清理前先 unwinds to tryLow-1**：同帧 cleanup+catch（14 函数/16 try 块）要求 catch 前先执行 try 内的 Unwind action；由 try 作用域的 guard/try 入口处理，不能只做函数级 guard（`[eh-patterns §1.4.3]`；样本 `0x50C912` 状态 2 的 action 在 catch 前执行）。
3. **`_WinMain` 的 try** 从 `0x4BB51C` 开始、在 `sub_412290` 调用之后：按状态范围生成，不得把主循环调用包进 `_WinMain` 的 catch；`0x4BA890` 的函数级 cleanup（state 0..3）覆盖异常离开本帧，与 try 的 state 4/catchHigh 5 分开。
4. **嵌套**：try-in-try（`0x4ECB59`）与 catch-in-handler（4 函数）以 host 嵌套 try/catch 表达；handler 内再次进入 try 时，把 handler chunk 当根继续状态数据流。
5. **非结构化/不可规约**：若 try 区不能被 C++ 词法结构表达，首选 **构建期 abort**；备选（需单独设计/不默认）是函数切分/显式 landing-pad 表，成本与风险不在此承诺（`[cost-eh §6 因素1]`）。
6. **共享 FuncInfo/chunk**：每个父函数生成自己的 `EhFunctionPlan` 实例（frame/state/guard/handler 不共享运行期状态）；共享的只是构建期元数据/guest 片段代码。不得把 chunk 地址注册成 guest 函数入口（02 接口）。
7. **C++ 控制流与状态**：状态写是 guest 代码的一部分；在生成 host try 后，正常路径的 `goto` 可能跨越 try 边界（只允许向外/同层，不允许跳到 try 内或 catch 内）；03 生成 CFG 时必须保证；否则 abort。

#### 3.2.3 状态区间 → 结构化控制流（算法接口）

1. 03 提供每函数 CFG（基本块、前驱/后继、指令范围、switch/jump 目标）。
2. 06 用 §2.4 的数据流给每个块赋 state（常量/未知）；把 `state ∈ [tryLow,tryHigh]` 的块标为属于该 TryBlockMap；检查每个 try 区在 CFG 上是否有正常入口/出口、handler 入口是否为独立根；检查嵌套/不相交。
3. 06 输出 `EmitPlan`：
   - 每个 try 区的块集合、`tryLow/tryHigh/catchHigh`、handler 列表（顺序即匹配顺序）；
   - 每个 handler 的入口 chunk、`dispCatchObj`、`adjectives`、类型、出口（continuation/return/throw/rethrow）；
   - 每个 cycle 的 UnwindMap action 与目标 state；
   - 每个 state 写的 block/value 结果（或指令级改写）。
4. 03 按 `EmitPlan` 发射 host `try/catch`、guard、`goto` 标签；06 提供/审核行号/EA 映射供诊断与差分行。**分发集成方式（06 输出计划还是直接输出 EH 代码）待 03 确认**（§4.6）。
5. 若某块 state 未知或结构不满足 → 构建期 abort，不生成“部分 try”。

#### 3.2.4 catch 类型匹配与 catch 对象

```
match(ex, handler):
  if handler.type_desc == 0:                     # catch(...)（HandlerType.pType==0）
     if !ex.foreign: return true                  # guest C++ 异常
     # foreign：只有 EHFlags bit0==0 且 HT_IsStdDotDot 未置位时可由 guest /EHa catch-all 接
     return ex.foreign && frame.ehflags_bit0==0 && !(handler.adjectives & 0x40)
  if ex.foreign: return false                    # typed catch 不接 foreign
  for ct_ea in ex.throw_info.catchable_types:    # CTA 顺序
     if rtti::type_match(handler.handler_type_ea, ct_ea, ex.throw_info_ea):
        return ct_ea
  return false

build_catch(ex, ct_ea, handler, frame):
  if handler.adjectives & 0x8:                   # 引用/const 引用
     frame.store32(handler.disp_catch_obj, adjust(ex.obj, ct_ea))
  else if handler.disp_catch_obj != 0:
     dst = frame.ebp + handler.disp_catch_obj
     if ct.copyFunction != 0: call_guest_fn(ct.copyFunction, dst, adjust(ex.obj, ct_ea))
     else if ct.properties & 0x1:              # CT_IsSimpleType
          memcpy(dst, adjust(ex.obj, ct_ea), ct.sizeOrCopyOffset)
     else: abort(UnsupportedCatchCopy)          # 需先实验确认 __BuildCatchObject 规则
```

- **类型匹配规则（A6）**：**通用 typed catch 用 08 的 `rtti::type_match(handler.handler_type_ea, ct_ea, thrown_ti_ea)`**（`___TypeMatch` 语义：TD+8 + CT.properties/HT.adjectives/TI.attributes 约束位）；不能用 `td_equal`（`type_info::operator==` 的 TD+9 语义，只用于 `FindHandler` 异常规格/其它 `operator==`）。CTA 逐项（不假设 primary-only）；`adjectives` 按 §2.3 支持位；`dispCatchObj` 仅影响对象物化，不影响匹配；**catch-all 规则按 `EHFlags`/`HT_IsStdDotDot` 由 06 负责**，不与 `type_match` 的 CT/TI 位测试混在一起。`___TypeMatch` 为 11 R(08)/08 helper canonical；06 不生成 guest 版本。
- **catch 对象 size/布局**：由 CT 的 `sizeOrCopyOffset`/`copyFunction`/simple 属性决定；不能一律 `memcpy`（`bad_alloc` 等 55/65 有 copyFunction；`Command_ShowMessage_Exception` 的 CT copyFunction=0、size 8 等价 memcpy）。`__BuildCatchObject`/`__BuildCatchObjectHelper` 的完整分支未逆向（`[待核]`）；**完整集实现前必须补实验**（用 `bad_alloc`/`Command_ShowMessage_Exception`/`SE_Exception`/PAD 样本验证）。
- **catch 副本析构**：target 的 handler 代码自己会调用析构（`0x50C9DD`/`0x50CB3E` 对 `dispCatchObj` 调 `std::exception::~exception`）；06 翻译 handler 代码照常保留，不自动为 catch 副本额外析构（否则双析构）。handler 若因续延/重新抛出跳过析构，需按 target 的同一路径处理（实验/出口分类）。
- **异常对象本身析构**：由 `eh.end_catch`/异常状态最终释放调用 `ThrowInfo.pmfnUnwind`（若非空且非 `nullsub_1`）；`nullsub_1` 业务 7 类/`CAtlException`/PAD 的 0 按 target 无析构。**唯一 owner 规则**：host EH runtime 负责；SEH4 翻译不得再调 `0x4F1290` 的 `___DestructExceptionObject` 钩子（§3.3）。06 负责实现该规则并验证无漏/无双重析构。
- **引用/const/volatile**：当前语料只有按值(0)/引用(8)/const 引用(9)/catch-all(0/0x40)；volatile/指针/其他位无样本 → abort（或后续扩展）。
- **`__TI2PAD`**：simple type，size 4，copyFunction=0；按 CT_IsSimpleType 拷贝；typed 无 handler。

#### 3.2.5 rethrow / 嵌套 / 同帧 / 共享 call 点

- **rethrow**：`throw_cxx(0,0)` / dual-use 共享 call 点的零实参路径 → `eh::rethrow_current()`：取 per-thread 活跃异常 id，**抛出新的 `GuestThrow{ex_id}`（引用同一异常状态）**，不调用宿主 `throw;` 的语法限制；若无活跃异常 → abort。这样可在任意生成函数/处理函数中实现，且保留异常对象身份与析构计数。
- **嵌套**：host 嵌套 try/catch 与 handler 内 try 按 §3.2.2；异常对象状态用 per-thread 栈 + refcount，支持 catch 内再次 throw / catch-in-handler。
- **同帧 cleanup+catch**：try 作用域 guard 先 `run_unwind_to(tryLow-1)`，再进入 catch 匹配；函数级 guard 只覆盖离开本帧的状态。`0x50C912`/`0x50CA1F`/`0x43E9F0`/`0x4BA890` 为样本；`0x4BA890` 的 try 在 state 4、cleanup 在 0..3（不在 try 内）→ 函数级 guard；样本覆盖两种组合。
- **typed/rethrow dual-use**：由函数本体按实参判定（§2.6）；4 个共享 call 点仍标出做验证；不要求每个 call 点静态拆路径。若未来发现 typed 抛点存在 `(0,0)`（当前无），需重新评估。
- **共享 `__catch$` chunk**：20 个 `__catch$` 在 `.data` 的 HandlerType 操作数中；不生成独立 guest 入口；handler 片段按父函数生成；若某 chunk 同时被正常代码直接调用，按正常可达片段保留（§2.9）。
- **handler 出口**：146 个全部先分类（§2.5）；42 个已知 continuation、其余逐一（`__EH_epilog3`/共享 rethrow/新 throw/return）；生成 `goto cont`/`return`/`throw`/`rethrow`；未知 → abort。

#### 3.2.6 未捕获/terminate

- host 异常到达函数边界仍无 handler：按 guest 语义走 `terminate`/`__CxxUnhandledExceptionFilter` 的等价路径。**默认 11 将 `terminate`/`_inconsistency` 标 R(06)、不生成 guest 版本**，由 06 的 host `terminate`（§4.3）负责；若未来 11 选择保留 guest `terminate`（T），06 可调用翻译后的 guest `terminate` 以保留可观察副作用。`__CxxUnhandledExceptionFilter`（`0x503DBC`）由 07/10 的 UEF 入口调用（T），只对 C++ 异常码/magic 调 `terminate`；不要求照搬 Windows UEF 机制（无宿主 SEH）。Stage 0 不调用 guest UEF，直接终止。
- host 内部异常（非 `GuestThrow`）到达 guest 边界：视为实现错误，终止并报告（不得被 guest catch(...) 吞掉）。shim/回调边界合同见 §4.6。
- 异常规格（`pESTypeList=0`）当前不触发；若未来非零，另行实现 `unexpected`/规格检查，不在本期。

### 3.3 SEH4 → host 映射

#### 3.3.1 路线选项（06 三值 → 11 五值；A21）

| 06 三值 `EhOwnerRoute` | 11 五值 `CrtRoute`（真源） | 形态 |
|---|---|---|
| **T 翻译帧**（本模块默认设计） | `Translate` | prologue/epilogue 正常帧；scope/filter/cleanup 映射为 host 搜索/guard；filter 通过 07 search 的 **4 参 `call_filter`**（`frame_ctx, uint16_t rec, ep_ea, establisher_ea`）调用 guest filter 片段；cleanup 调 guest cleanup 片段；`0x4F1290` 由 host 等价调度替代 |
| **R 非翻译 owner** | `Replace` / `Forward` / `Shim`（由 11 `CrtEntry.route`/`owner` 决定） | 06 不生成该 owner 的 SEH4 帧；由 11 的 R/F/S 实现承接；06 提供该 owner 的行为合同（正常 prologue/epilogue、filter/cleanup 可观察语义、异常码） |
| **A abort/显式偏差** | `Abort` | 生成期/运行期终止；登记偏差；Stage 0 固定 A |

**不替 11 裁决**：11 的五值路由表是生成/运行期真源；06 存三值并引用 11 route；`Seh4FramePlan::route` 只表达 06 是否翻译，不推断 “R = 11 自己实现”。具体 kind（R/F/S）由 11 决定；**同 owner 不得同时 T/R 产生双重清理**。Stage 0 默认按 A（06 不生成异常语义）。

#### 3.3.2 翻译设计（T 路线）

- **帧/正常代码**：按 §2.2/§3.1 保留正常帧、cleanup 直接调用和正常代码；prologue/epilogue helper 展开为正常 setup/teardown；drop fs:0/scope table/`0x4F1290` 注册。
- **scope 映射（搜索先于展开，A1）**：
  - 从 scope table 恢复 record/enclosing；每个 scope 的 `__try` 区由 `[establisher+0xC]` state 写 + CFG 数据流恢复（同 §2.4；当前缺 SEH4 state 写清点，列为实验）。
  - `FilterFunc=0` 的 cleanup record：**不参与 search**；06 T 路线翻译 `__finally`/正常 guest cleanup 代码（正常路径直接 call + state 更新），并在 phase 2 生成 guard/清理片段，异常穿过其 scope 时执行一次；handler 片段同时可服务正常直接 call（§3.1 的 33 个目标）。
  - `FilterFunc!=0` 的 filtered record：06 生成 **`GuestFrameDesc`/`GuestScopeDesc` + `call_filter`**，由 **07 `guest_dispatch_search(view)`** 在搜索阶段按内层→外层、scope table 顺序评估（见 §3.7）；filter 返回 `>0` 时 07 返回 `Selected`，06 用 **`throw_selected(handler_id, view)`** 进入 host phase 2；`0` 继续搜索；`<0`（CONTINUE_EXECUTION）由 07 处理（可恢复时 resume，否则终止/登记）。**06 不把 filter 放进 host catch/guard 来替代搜索**。
  - **cleanup 顺序**：目标 `0x4F1290` 在 unwind 阶段按 `EnclosingLevel` 链调 `_EH4_LocalUnwind`；06 T 路线用嵌套 guard 的析构顺序对齐；每个 record 的 cleanup 只在异常穿越其 scope 时执行一次（搜索阶段不执行 cleanup，cleanup 在 phase 2）。
  - **handler transfer**：搜索选中后，`throw_selected` 抛 06 定义的 host 异常（按 handler 唯一类型或等价 marker；见 §3.7）触发 host unwinder phase 2；内层帧先执行 cleanup/unwind，再进入选中 frame 的译后 handler 片段；handler 正常结束后的继续点按 guest 正常控制流/状态写生成。
  - **`0x4F1290` 的 C++ 对象析构钩子（A22）**：target 在 `ExceptionCode==0xE06D7363` 且 `off_530390` 非空时调 `__IsNonwritableInCurrentImage` + `___DestructExceptionObject`。**06 拥有异常对象销毁的 host 生命周期（唯一 owner）；T 路线生成的 SEH4 帧不再调用该钩子**（否则与 host `end_catch`/最终释放双析构）；`___DestructExceptionObject` route = R(06)，不生成 guest 版本。**SEH4 正常 `__finally`/guest cleanup 仍由 06 T 路线翻译**；07 §3.5.6 与本分工对齐（07 只保证 view/code/搜索，不另采销毁）。若某 owner 仍保留 guest `0x4F1290`（非 T/R 混合），必须把钩子与 host 生命周期的唯一 owner 写进接口（§4.6）并实验验证。`__IsNonwritableInCurrentImage` 的 inline 帧 route = R(06)，06 需要时用 host 检查（§2.8）。
  - **`__ArrayUnwind`/eh vector/`___DestructExceptionObject`/`CallCatchBlock`/`___FrameUnwindToState`/`___BuildCatchObject*`**：`___DestructExceptionObject`/`CallCatchBlock`/`___FrameUnwindToState`/`___BuildCatchObject*` 属 EH runtime，11 route = R(06/07/08)、不生成 guest 版本，由 06 host runtime 承接；`__ArrayUnwind`/eh vector iterator 的正常 cleanup 保留 **T**（不能删；异常 side 由 06 host EH），其 SEH4 帧按 T 路线处理；`__IsNonwritableInCurrentImage`/`0x4F1290`/`_EH4_*` 不生成 guest 版本（R(06)）。以 per-owner 决定避免“既替换又翻译”。
- **filter 调用合同（4 参 canonical，P1）**：`_EH4_CallFilterFunc` 将 EBP 设为 EstablisherFrame 后 `call ecx`（已核）；filter 使用 owner 的 EBP 局部。**`GuestFrameDesc::call_filter` 的唯一 canonical 为 4 参**：`int call_filter(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`；`rec` 是当前 `GuestScopeDesc` 的 scope record 索引（`uint16_t`）；**06 唯一定义 `GuestFrameDesc`/`GuestFrameNode`**，07 删除其重复定义并改为 4 参调用；不保留 3 参版本。06 在内部按已核的 `_EH4_CallFilterFunc` 寄存器/栈合同准备 owner frame、EP 和 establisher 并调用翻译后的 filter 片段（具体寄存器/参数顺序 `[待核]`：需 P0 实验/字节分析 `0x506032`）。filter 不是 guest 函数入口，不在正常函数表。
- **filter 返回值 `<0`（CONTINUE_EXECUTION）**：属于 07 搜索的 `ContinueExecution` 路径（搜索阶段未展开，可重试/恢复）；06 的 `call_filter` 只返回 disposition，不自行 resume；若 07 无法恢复（state-apply/P0 未支持）则 07 终止并登记。对纯 C++ 视图，filter 不返回负值；若出现且 07 不支持 → `eh::terminate(UnsupportedFilterDisposition)`（06 可提供该终止入口）。

#### 3.3.3 SEH4 的异常码与 filter 表（与 07/09 的接口）

- SEH4 14 filter 的交易码覆盖：`0xC0000005`（AV）、`0xC000001D`（非法指令）、FP 码（`0xC000008D/8E/8F/90/91/92/93/0xC00002B4/0xC00002B5`，由 `__XcptFilter` 处理）、CLR 码 `0xE0434352/0xE0434F4D`、C++ 码 `0xE06D7363`。
- 06 只负责按 07 的 `GuestExceptionView`（含 code/flags/record/block）执行 filter 判定与调度；**AV/FP/非法指令的捕获、`FaultRecord`/`GuestExceptionView`/`ER`/`CONTEXT`/安全点**由 07 负责；**`__XcptFilter` 唯一 owner = 11 T(full) + 09 FP 码表 + 06 调用/消费**（A17）；06 不合成 `ER`/`CONTEXT`。
- `__XcptFilter` 的逐码返回值/disposition `[待核]`（`[seh-bridge §2.2]`）；由 11/09 的 owner 落 P0，06 按 guest 代码调用/消费其结果；不能凭猜测硬编码。07 只提供 record/视图，不拥有 `__XcptFilter` 实现。
- 14 filter 的 handler 目标与 33 cleanup handler 的分段/共享；若 owner 被替换，这些语义转嫁到 11 的替换实现，06 提供合同表（§3.3.4 的 `Seh4FramePlan`）。

#### 3.3.4 不做业务自有 SEH4 帧

39 帧 owner 全部是 CRT/STL/ConcRT（无业务 `sub_*`）；06 仍以通用 `Seh4FramePlan` 处理（不按 owner 名特判）；若未来模块（AGERC/新数据）出现业务 SEH4 帧，按同一 plan；AGERC 本轮延后。

### 3.4 异常对象模型（完整集）

#### 3.4.1 Guest 对象与宿主包装

- **thrown object**：由 throw 点提供，位于 guest 地址空间（栈/全局/guest 堆）；`_CxxThrowException` 本身不分配（`[tls-lifecycle §1.4.2]`）。06 在 host `GuestThrow` 中保存 **guest 句柄**（obj/TI/TypeDescriptor），不把宿主指针写入 guest 内存；不移动/重新解释 guest 对象。
- **异常状态**（host 运行时表，非 guest 可见或按需在 arena 物化 `EHExceptionRecord`）：

```cpp
struct ExceptionState {
  g32 obj;            // 被抛对象（guest handle）
  g32 throw_info;     // guest ThrowInfo
  g32 type_desc;      // primary TypeDescriptor（可选缓存）
  uint32_t refs;      // host 引用计数（活跃 catch/重抛/G-H host exception_ptr；不含独立 __ExceptionPtr）
  uint32_t flags;     // foreign/C++/rethrow 等
  g32 guest_record;   // 可选：guest EHExceptionRecord（PTD/08 需要时）
  g32 ctx;            // 可选：上下文（硬件/translator 相关，由 07 提供）
};
```

- **guest record 的物化**：只有当保留的 guest 代码要读（`PTD+0x88`、`__ExceptionPtr::_CurrentException`、translator 的 `_EXCEPTION_POINTERS` 等）时才构造/维护 guest `EHExceptionRecord`（至少 `0xE06D7363`、flags、nargs=3、info[0]=magic、info[1]=obj、info[2]=TI；完整布局按 §1.3 报告）；其他路径只用 host `ExceptionState`。`guest_record` 的存储/释放由 04/08/06 协商（§4.6），不能把 host 指针塞进 guest 结构。
- **宿主异常对象 `GuestThrow`**：只含 `ex_id`（+ 可能的 flags），可平凡复制；持有一份 `ExceptionState` 引用。宿主 unwinder 只展开宿主帧；不依赖 guest `fs:0`。
- **`RaiseException(0xE06D7363)` / exception_ptr rethrow（A32）**：`__CxxThrowException` 本体替换后，C++ throw 不经 RaiseException；`__ExceptionPtr::_RethrowException` 若保留 guest 代码，其 `RaiseException` 需转为 host 异常或替换为 host 入口。06 定义 **`eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view = nullptr)`**（接口/所有权见 §4.3）：解析 guest `EHExceptionRecord`（code `0xE06D7363`、info[0]=magic、info[1]=pExceptionObject、info[2]=ThrowInfo）构造 `ExceptionState`/`GuestThrow` 并抛出；**仅在显式 host `exception_ptr`/`current_exception` 支持（G/H）或 07 的 `RaiseException(0xE06D7363)` 路径被门控启用时提供**；默认 `current_exception = N` 下 **不提供该入口**，07/08/11 必须显式 gate（不得留“若提供”悬空）；未提供时到达 → `eh::terminate(UnsupportedCxxRecordRethrow)`。`__ExceptionPtr::_CopyException` 构造的 guest record 与 06 的 record 关系由 08 统一（A23：`__ExceptionPtr` 是独立 guest 对象）。

#### 3.4.2 copy / dtor / 生命周期规则

1. **throw 时**：不复制 thrown object（保持 guest 语义）；创建 `ExceptionState{obj,TI,refs=1}`；`GuestThrow` 持引用；未捕获 → `terminate`。
2. **catch 时**：按 §3.2.4 进行匹配与 catch 对象物化（copyFunction/simple/引用）。catch 副本的析构由翻译后的 handler 代码执行（target 语义）；06 不额外析构。
3. **catch 结束**：`end_catch` 释放 catch 对 `ExceptionState` 的引用；无重抛且无其它 host 引用（仅 G/H/显式 host exception_ptr 的引用；**guest `__ExceptionPtr` 是独立复制对象，不计入此 refcount**，A23）时，最终释放调用 `ThrowInfo.pmfnUnwind(obj)`（若存在且非 `nullsub_1`）；之后释放对象状态。**只调用一次**。
4. **rethrow**：增加引用并投递新的 `GuestThrow` 指向同一 `ExceptionState`；不复制对象、不析构；最终处理结束时释放。
5. **`__ExceptionPtr` 独立对象（A23）**：`__ExceptionPtr` 是用 `CT.copyFunction` 独立复制的 guest 对象，与 06 的 thrown-object/`ExceptionState` 不是同一对象；**06 不替它释放**；由 08/11 的独立 guest 对象模型负责构造/复制/析构；启动 Keep 对象模型不变。06 的 `on_exception_copy/on_exception_release` hooks 仅用于 `current_exception` G/H（若支持）或显式 host exception_ptr 引用，不改变启动对象模型。
6. **嵌套/捕获内新抛**：新旧 `ExceptionState` 独立；活跃异常栈按 host catch 层级恢复；`__uncaught_exception` 计数由 host 维护并可选经 11 的 PTD accessor 同步到 guest PTD `+0x90`（A9）。
7. **SEH4 的 `0xE06D7363` 钩子（A22）**：按 §3.3.2，异常对象销毁由 host 生命周期唯一承担；T 路线禁止 SEH4 片段再调 `___DestructExceptionObject`；SEH4 正常 `__finally`/guest cleanup 仍由 06 T 翻译；若替换/混合路线需要 target 的钩子，必须指定唯一 owner 并实验验证无漏/双析构。`___DestructExceptionObject` route = R(06)，guest 版本不生成。
8. **对象布局**：异常对象本体完全按 guest 布局（size/字段由目标程序决定）；06 不生成宿主 C++ 类类型；CTA/CT/ThrowInfo 只用于匹配/调整/复制/析构。

### 3.5 `exception_ptr` 与 EH 状态接口（实现归 08/11；`__ExceptionPtr` 独立对象，A23）

- **启动/退出（A13/A23）**：08/11 给出唯一 `StartupExceptionPtrRoute {Keep, Stub}`（默认 Keep）；06 的 Stage0 disposition 从它派生；`__ExceptionPtr` 是独立 guest 对象（CTA copy/dtor），不是 06 的 thrown-object/`ExceptionState`；06 不替它释放。完整集由 08/11 负责 `__ExceptionPtr`/`shared_ptr`/`_InitBadAllocException`/atexit/对象生命周期；`EncodePointer`/`DecodePointer` 由 10 的 shim 提供。06 只提供：异常状态事件、可选 guest record、`ThrowInfo/CTA` 读取辅助。
- **`std::current_exception`（PPL 条件路径，默认 N gate）**：08 负责 `_CurrentException`；若保留 guest 实现，需 guest PTD `+0x88`（当前异常记录）与 `+0x90`（uncaught/nesting=0）可见；06 的 host 异常边界若支持 G/H，须经 **11 的 PTD accessor**（A9）同步或让 08 替换该读取。当前正常 MPG 不进入 PPL（`[rtti-exception §5.3/§5.4]`）；默认 `current_exception = N` 不提供，08 在 `current_exception`/重抛入口 gate terminate；条件路径之外不强制实现。
- **`std::rethrow_exception`/`__ExceptionPtrRethrow`**：默认 N 下 08/11 必须 gate；若支持 G/H 并通过 `current_exception`，从保存 record 到 host `GuestThrow` 的投递统一走 **`eh::raise_cxx_from_record(record_ea, view)`**（§3.4.1/§4.3；A32）；若 08 替换为 host 实现，则保持 guest 可见语义（对象/TI/copy/dtor）。**08 裁决，06 只提供接口/入口（G/H 时）。**
- **`std::type_info::operator==` / `what()` / `name()`**：`name()` 未链接；`what()` 是 guest vtable 数据；08 负责保持 guest 数据，不用宿主字面量替代。

### 3.6 宿主 ABI（win64 MSVC vs macOS arm64 Itanium）

| 面 | 本设计 | 两端差异/约束 |
|---|---|---|
| 异常投递/展开 | 生成 host C++ `try/catch` + RAII；宿主 unwinder 负责逐帧展开；所有生成函数带宿主 unwind 信息 | win64 表驱动（`.pdata`/`UNWIND_INFO`，MSVC/clang-cl ABI）；macOS arm64 DWARF compact unwind/LSDA（Itanium/libc++abi）；均由宿主编译器产生，06 不手写表 |
| 抛出类型 | 统一 `eh::GuestThrow`（宿主内部类）；guest 类型匹配手工做 | 两端同一个 host 类型；不依赖宿主 `type_info`/RTTI 名称；宿主 RTTI 仅可能用于内部异常类型的 ABI 需要，绝不把宿主 `type_info`/`name()` 暴露给 guest |
| 宿主异常包装 | `GuestThrow` 只含句柄；需可复制/可析构安全 | MSVC/Itanium 的异常对象复制/分配由宿主 ABI 管理；句柄设计避免 guest 指针进入宿主异常对象 |
| `catch(...)` | 不使用宿主 `catch(...)` 表达 guest catch-all；guest catch-all 用 `catch(const GuestThrow&)` + 手工判断 | Windows `/EHa` 下宿主 catch(...) 可接 SEH 的差异**不进入本设计**；不依赖 `/EHa`；host `catch(...)` 仅在明确 host 边界用于隔离内部错误 |
| SEH4 | 不使用宿主 SEH/`__try`/`__except`；用 host C++ 异常/guard 模拟 guest scope | win64 的 host SEH 与 guest SEH4 不是同一语义（`fs:0`/scope table/`0x4F1290` 是 guest 结构）；macOS 无 SEH |
| 编译 flags（A30） | 完整集/可传播 guest 异常的生成函数需要 host C++ 异常（`-fexceptions`/`/EHsc` 等，按 12 定），**不得** `-fno-exceptions`；Stage 0 生成 TU 按 12 B8 **关闭** host C++ EH（`-fno-exceptions`/不传 `/EH*`），仅 S0-6B 的单函数/TU 子配置保留最小 host try；`T-EH` 判据是“无 host C++ EH landing pad/异常处理器”，不是“无 `.pdata`/unwind 表”；host RTTI 关闭（08/12），不把 `noexcept` 放到生成函数/可传播异常的 shim 边界 | win64 MSVC 兼容；macOS Apple Clang；`noexcept`/`extern "C"` 会截断展开；`-fno-exceptions` 在完整集禁用；Stage 0 的 runtime/shim 内部异常边界 catch 与生成 TU 的关闭区分 |
| 跨模块/CRT | 生成函数与 runtime/shim 必须用同一宿主 C++ 异常 ABI；跨 DLL/共享库的异常边界需统一 runtime | 两端都得验证；不能因 Windows 有 SEH 就用系统 SEH 代替 guest 语义 |
| 栈 | host 栈在 arena（05）；异常只能在**同一栈**传播；手动 SP 切换点不得位于传播路径；host 回调进入 guest 前切换到目标 guest 线程栈 | macOS 实测同栈 17 层 EH/17 cleanup 通过、跨手动 switch 失败（exit 134）；win64 待 W4/W5/W7/W11 实验；两端分别验证 |

**结论**：guest 可见合同由 06（metadata+matching+对象）与 08（TypeDescriptor/RTTI 数据）定义；宿主 ABI 只提供“如何展开/如何传播 host 异常”的后端，两端行为必须由同一个 `GuestThrow`/host runtime 保持相同。

### 3.7 与 07 的 fault/translator 接口：搜索 → 展开（A1/A2）

**本模块不设计 07 的捕获/搜索驱动/translator 机制**；以下为冻结的接口与语义分工（A1；07 §3.5/§4.1/§4.2）。

#### 3.7.1 frame 描述符链（06 生成/登记，07 驱动）

- 06 为每个“在目标里注册了 EH 的 function/scope”生成**宿主侧** `GuestFrameDesc`（不写 guest `fs:[0]`、不写 guest 内存），并由 03/06 在函数入口/出口 push/pop `GuestFrameNode`（host 栈 RAII；正常返回与异常展开都 pop）。无 EH 元数据的函数不建 node，宿主 unwinder 照常穿过其 host 帧。
- **`GuestFrameDesc`/`GuestFrameNode` 由 06 唯一定义（P1）**，与 07 搜索契约对齐（07 删除重复定义并改为 4 参调用）：至少含 `kind {CxxFrame, Seh4Frame}`、`func_ea`、`flags`（bit0: C++ foreign translator 路径可能可达；bit1: `/EHa` catch-all foreign）、`scopes`/`scope_count`（SEH4 record，按目标序；`filter=0` 跳过）、`bool (*foreign_eligible)(void* frame_ctx)`、**`int (*call_filter)(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`（4 参 canonical；`rec` 是当前 `GuestScopeDesc` 的 scope record 索引）**、`void (*throw_selected)(HandlerId id, const GuestExceptionView& ex)`；`frame_ctx` 是 06 的物化帧/establisher/state 上下文。`HandlerId` 由 06 定义（含 SEH4 record id 与 `/EHa` catch-all handler）。`GuestExceptionView` 仍用于 search 与 `throw_selected`。
- `foreign_eligible` 由 06 按 FuncInfo magic/EHFlags/active-try state 等计算（目标 `0x4F089C` 的 gate、magic ≥ `0x19930522` 等）；07 不复制这些条件。`call_filter` 由 06 的 SEH4 T 路线生成（§3.3.2），07 在搜索阶段调用；`throw_selected` 由 06 实现（§3.7.2）。
- `GuestFrameNode` 的 push/pop 位置与 materialized 帧由 03 按 06 的 `EmitPlan` 生成；`GuestExceptionView` 由 07 提供（§4.2），06 不定义 `ForeignRecord`。

#### 3.7.2 搜索阶段（07 驱动）

1. **入口**：07 在故障/foreign/显式 `RaiseException` 的**正常调用上下文**驱动 `guest_dispatch_search(view)`（07 §3.5.2）；它从 `tls.frame_chain` 的**最内层向外层**遍历 `GuestFrameNode`。`Search` 结果：`Unhandled` / `Selected(frame, handler_id)` / `ContinueExecution(view)`。**guest C++ throw（typed/rethrow）** 在进入 host phase 2 前也以 `cpp_exception_view()` 的 `GuestExceptionView` 走同一 search 的 SEH4 filter/`/EHa` 部分（A1；07 的 search 不选 typed C++ catch，C++ typed/catch-all 由 06 的 phase 2 host catch 选择）。若出现“内层 C++ typed catch + 外层 SEH4 filter”组合，search 的停止条件（外层 filter 不应看到已由内层 C++ catch 接住的异常）按 07 §3.5 的 descriptor 语义确认，列入 P0-4/待 07 确认；06 不新增第二套搜索接口。
2. **SEH4 frame**：对 scope record 按 scope table 顺序（`filter=0` 跳过）调 06 的 `call_filter(frame_ctx, rec, view.ep_ea, establisher)`；`disp>0` → `Selected(handler_id)`；`disp==0` → 继续搜索；`disp<0` → `ContinueExecution`（`-1` 的继续执行/状态恢复由 07 负责；06 的 filter 只返回 disposition，不自行 resume）。
3. **CxxFrame**：若 `view` 是 foreign 码且 `foreign_eligible` 为真，07 在 C++ frame 的 foreign 分支调用 translator（`get_translator`/per-thread 状态由 07 维护；translator 是 guest 函数 `sub_4539B0` 等的翻译，按 02 ABI 调用）；translator 正常返回 → 该 frame 继续 `/EHa` catch-all foreign 搜索；translator 抛出 `SE_Exception`（`__CxxThrowException`）→ 06 的 host throw；translator 路径不跳过内层帧。目标 C++ 码/CLR 码不走 translator（条件由 07 与 06 的 `foreign_eligible` 共同保证）。
4. **`/EHa` catch-all foreign**：`flags & bit1` 且 07 的 `catch_all_allowed` 为真时返回 `Selected(CxxFrame, catch_all_handler_id)`；typed C++ catch 不接 foreign。C++ typed/catch-all 的普通 C++ 异常匹配由 06/host catch 在 phase 2 完成（§3.2.4）；06 通过 `cpp_exception_view()` 向 07 提供 C++ `GuestExceptionView`（code `0xE06D7363`、magic/pObject/pThrowInfo、ER/EP handles；§3.7.4）。
5. **顺序**：链按实际调用嵌套（内→外）排列；同一 frame 内 SEH4 record 按目标 `0x4F1290` 的 scope 顺序。目标例：`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 的 AV 在内层 frame 被直接接走，不会先到外层 C++ frame 的 translator；`__callthreadstartex`/`___tmainCRTStartup` 的 `__XcptFilter` FP filter 按它在链上的位置处理。**不能**用“仅 host unwinder 自然展开”替代 search（A1 否决）。
6. **SEH4 不调用 translator**：目标 `0x4F1290` 不调 translator；06 的 SEH4 `call_filter`/search 路径也不调用 translator（translator 只在 CxxFrame 的 foreign 点由 07 调用）。
7. **无 handler**：`Unhandled` 归 07 的 UEF/终止合同（§3.2.6 只给 terminate 语义）；Stage 0 不走 search（07 直接 `terminate_guest_fault(FaultRecord, "stage0")`，A2）。

#### 3.7.3 选中后的展开（`throw_selected`，phase 2）

- **`Selected` 后**：07 调用 06 的 `throw_selected(handler_id, view)`；06 抛一个 **由 06 定义的 host 异常**（实现可采用 `SelectedThrow`：携带 `handler_id` + `view` 的句柄，或每个 handler 唯一类型；`view`/块生命周期由 07 保证到 handler 执行）。该异常在**正常调用上下文**抛出，进入 host unwinder 的 phase 2。
- **phase 2**：host unwinder 从抛出点展开，内层帧先执行其 cleanup（SEH4 filter=0/`__finally` 由 06 T 路线译后代码执行；C++ UnwindMap 由 guard 执行）；到达**选中 frame** 的译后 handler catch（按 `handler_id` 精确匹配）后执行对应 handler 片段；`SelectedThrow` 不被其他 frame 的普通 `GuestThrow` catch 误接（类型/标记隔离）。
- **内层 cleanup 一次**：搜索阶段未展开，phase 2 才展开；内层 filter/translator 在搜索阶段已经执行过（副作用/结果保持），cleanup 在 phase 2 只执行一次。**不用** `longjmp`/直接跳过替代 host unwinder（除非 07 §3.3.4 的 trap 恢复特例）。
- **C++ `/EHa` catch-all（foreign）**：同样走 `throw_selected` 进入对应 catch（06 生成的 catch 按 `catch_all_handler_id` 匹配）；`/EHa` catch-all 的 `/EHs`/`HT_IsStdDotDot` 条件由 06 的匹配规则处理。
- **C++ typed/catch-all（普通 C++ 异常）**：由 06 的 host try/catch 在 phase 2 匹配（§3.2.4），不经 `throw_selected`；`GuestThrow`（code `0xE06D7363`）穿过 SEH4 时 06 提供 `cpp_exception_view()`，07 的 SEH4 搜索/清理按该视图的 code/record 处理；`SE_Exception` 同样由 06 的 catch 匹配。
- **`ContinueExecution`**：搜索返回 `ContinueExecution` 时**没有 host 异常被抛出、没有帧展开**；07 按 §3.5.4 重试/恢复；06 只生成 `call_filter` 和 handler 描述符；无法恢复 → 07/06 走统一 terminate（§4.3 `eh::terminate(UnsupportedFilterDisposition)`）。
- **`raise_foreign` 删除**：06 不再提供 `raise_foreign(ForeignRecord)`（或仅作为内部别名，不得作为 07 的替代入口）；07 的搜索入口是 `guest_dispatch_search(view)`，选中后调用 06 `throw_selected`。06 不再有 `ForeignRecord`/`FaultInfo` 类型（A1/A2）。

#### 3.7.4 C++ 异常视图、translator 与记录

- **记录**：07 的 `FaultRecord` 与 `GuestExceptionView` 是唯一运行时记录（A2）；06 不定义同名/平行结构。Stage 0 的硬件 fault 由 07 `terminate_guest_fault(record, "stage0")` 终止；06 的 `stage0::terminate` 只处理 guest throw/未被替换的 guest EH runtime 入口。
- **C++ 视图**：06/08 提供 `cpp_exception_view(ex) -> GuestExceptionView`，使 SEH4 filter/handler 看到 `ExceptionCode=0xE06D7363` 与 `ExceptionInformation`（magic/pObject/pThrowInfo）——不是硬件原始 code；07 只消费该视图/保证块存活。06 不伪造 guest `ER`/`CONTEXT`/`SE_Exception`；`_set_se_translator` 的 translator 构造 `SE_Exception` 828B 对象后调 `__CxxThrowException` → 06 的 host throw/catch 负责 `SE_Exception` 类型匹配/复制/析构和 14 个 `catch(SE_Exception)` handler。
- **translator 调用**：07 按 `get_translator`/per-thread `ThreadExceptionState`（在 05 `fault_state*`，A9）与 02 ABI 调用；06 不维护 translator 状态；translator 的 guest 代码翻译后 throw 走 06。translator 返回时按目标继续本 frame 的 C++ 匹配。
- **显式 `RaiseException`/`RtlUnwind`**：`RaiseException` 4 点中的 FP/exception_ptr/AV-null、`RtlUnwind` 3 点（guest EH runtime）；Stage 0 全部 terminate；完整集不走 guest EH runtime（`RtlUnwind` 不执行，若执行则 abort）。`RaiseException(0xE06D7363)` 的 C++ 重抛入口见 §3.4.1/§4.3（默认 N 不提供、07/08/11 gate）。
- **跨线程/栈切换**：异常只在故障线程/同一栈；跨手动栈切换不可靠（05/07 负责把执行切到目标 guest 线程的 arena 栈并保持同一栈）；07 给出 `FaultRecord`/`GuestExceptionView`/搜索；06 提供 descriptors/`call_filter`/`throw_selected`/C++ 视图。

#### 3.7.5 与 Stage 0 的关系

Stage 0 **不**初始化 translator/异常块池/frame 描述符搜索（07 §3.8）；06 不生成 `GuestFrameDesc`/`call_filter` 的完整语义（只保留正常帧/正常 cleanup）。Stage 0 的 guest throw 走 `eh::stage0::terminate`；硬件 fault 走 07 `terminate_guest_fault`；不构造 guest `ER`/`CONTEXT`/`SE_Exception`。Stage 0 的 `__CxxThrowException` 终止桩由 11 的 R(06) 入口指向；正常退出 S0-6B 是 call-site override（§2.10.2）。**Loader entry / DllMain 异常边界见 §3.11（A20）**。

### 3.8 与 08 的类型匹配接口（A6）

- **06 消费（A6）**：`td_name(g32)`、`td_equal(g32,g32)`（`type_info::operator==` 语义/`+9`，仅异常规格/`FindHandler` 等 `operator==` 用途）、**`type_match(g32 ht, g32 ct, g32 ti)`（`___TypeMatch` 语义：TD+8 + CT properties/HT adjectives/TI attributes 约束位；`ht` 必须是 `HandlerType*` EA，**不是** `pType`/TypeDescriptor 地址；P2）**。
- **CTA 遍历**：06 对 thrown `ThrowInfo` 的 CTA 每项调用 `rtti::type_match(handler.handler_type_ea, ct_ea, thrown_ti_ea)`；命中后由 06 处理 `dispCatchObj`、PMD、`__BuildCatchObject`/copy、adjectives、catch-all 规则；**06 不把通用匹配简化成 `td_equal` 名字比较**（A6）。`thrown_ti_ea` 是 thrown ThrowInfo（即异常记录 `+0x1C` 的指针）。
- **catch-all/HT/EHFlags**：`pType==0`（`handler.type_desc==0`）、`HT_IsStdDotDot`、`EHFlags bit0`、foreign 可接条件仍由 06 负责；不与 `type_match` 的 CT/TI 位测试混在一起。
- **`___TypeMatch` 路由**：11 标 **R(08)**，08 helper 为 canonical；06 不调用 guest `___TypeMatch` 函数本体（若保留 guest T 版本，必须与 helper 逐位等价并由 08 夹具锁定，默认不需要）。`type_info::operator==` 为 08 的 `td_equal`（+9）；两者不能混用。
- **RTTI 函数**：`___RTtypeid`/`___RTDynamicCast` 的实现是 08 的；08 不向 06 提供宿主 `type_info`/host RTTI 名称；06 不把 guest 异常转成宿主异常类层次。它们的 SEH4 AV filter：若 08/11 选择替换实现，则由 08/11 承接 AV/非法指令行为或登记差异；若翻译，则进入 §3.3 的 T 路线；owner 路线待 08/11 确认（A17/A21）。
- **`exception_ptr`/启动对象模型**：实现归 08/11；`__ExceptionPtr` 是独立 guest 对象（A23）；06 提供 §3.4/§3.5 接口与 §3.4.1 的 `raise_cxx_from_record`（G/H 时；A32）。
- **`std::bad_exception`**：只能在 `pESTypeList!=0` 时出现；当前 544/544 为 0；不把该路径纳入第一期，保留观察项（若出现非零 → 06/08 接口扩展）。

### 3.9 与 11 的 CRT 翻译 vs 替换接口（A17/A21）

- **06 拥有 EH runtime 实现（A21）**：`eh_runtime`、`__CxxThrowException`、异常对象/类型匹配/SEH4 语义、`___CxxFrameHandler3`/`FindHandler`/`FindHandlerForForeignException`/`CallCatchBlock`/`___BuildCatchObject*`/`___DestructExceptionObject`/`___FrameUnwindToState`/`_EH4_*`/`0x4F1290`/`terminate`/`_inconsistency` 的等价语义由 **06** 实现；11 的 route 表对 `__CxxThrowException` 标 **R(06)**，对 EH runtime 符号标 R(06/07/08)、不生成 guest 版本；11/07/08 **引用** 06 的实现，不再写“EH runtime 待 11”。`__CxxThrowException` 的 Stage 0 入口是 06 的 `eh::stage0::terminate`；完整集入口是 `eh::throw_cxx(obj, ti)`（R(06)）；不生成 guest body（含 0x4E8AB0 的 RaiseException 调用）。
- **被翻译的普通 guest 函数**：含 SEH4 帧的 CRT/STL/ConcRT 函数（`_setlocale`、`_printf`、`_fflush`、`_fclose`、`__write`、`__commit`、`__close`、`__lseeki64`、`__onexit`、`_flsall`、`__ArrayUnwind`/vector 等）按 per-owner/去函数 route；若 T，其 SEH4 帧按 T 路线（A1/A22）；若 R/F/S，其正常/异常行为由 11 的替换实现承接。`__ArrayUnwind`/vector 正常 cleanup 保留 T（不能删）；EH runtime 符号不生成。
- **接口**：11 提供五值 `CrtRoute { Translate, Replace, Forward, Shim, Abort }`/`CrtEntry`/`CrtManifest`/`CrtCallOverride`（11 为生成/运行期真源）；06 的 per-owner 三值 `EhOwnerRoute {T,R,A}` 按 §2.8 映射（T→T，R→R/F/S，A→Abort）；06 提供：
  - `eh_runtime` 的行为合同/接口（§3.2–§3.5）与所需 guest 元数据/对象访问；
  - `Seh4FramePlan` 与 filter/cleanup 行为表（供 T 路线或 11 的替换参考）；
  - 对 11 的硬约束：若替换 EH runtime 符号，不得留下仍会走 guest `fs:0`/`___CxxFrameHandler3`/`RtlUnwind` 的路径；若替换某 SEH4 owner，必须显式承接或登记 filter/cleanup/正常 prologue 差异；若 `_InitBadAllocException`/`__ExceptionPtr*` route 为 Stub，必须有 08/11 等价或显式差异（§2.10）。
- **A17 的 FP/过滤器 route**：`__except1/2`/`__raise_exc*` 默认 M1 = R(09)/不生成（到达 trap/terminate；M2 T）；`__XcptFilter` = 11 T(full)+09 码表+06 调用；`___set_fpsr_sse2` 按 11/09 route（M1 不生成/帧消失；M2 T 带 AV/ILL filter）；`___TypeMatch` = R(08) helper。06 的 per-owner 表登记消失/保留，不替 11/09 裁决。
- **`terminate`/`_inconsistency`**：默认 11 R(06)（06 的 host terminate）；若 11 选择保留 guest 版本（T），06 可调用翻译后的 guest 版本以保留可观察副作用（§3.2.6）。
- **06 不决定 11 的替换范围**：`_setlocale`/`_printf`/locale/stdio/ConcRT 等 per-owner 替换由 11（与 09/01）裁决；06 只校验 route 一致性与语义合同。**Loader entry / DllMain 异常边界见 §3.11（A20）**；loader 不 catch、不吞 guest 异常。

### 3.10 栈在 arena 与宿主展开的约束

- 宿主栈在 arena（05）：`host unwinder` 只认宿主 ABI 展开信息；生成函数必须由宿主编译器生成普通 host 帧，不得在异常传播路径上手工切 SP/重建栈（现有 macOS 实测：同栈 17 层 EH 通过，跨手动 switch 失败 exit 134；win64 W4/W5/W7/W11 待实验）。
- 所有完整集生成函数都带宿主 unwind 信息；**可传播 guest 异常的生成函数不得 `noexcept`/`extern "C"`/`-fno-exceptions`**；Stage 0 生成 TU 按 A30 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`），仅 S0-6B 显式子配置保留最小 host try；`catch(...)` 不得放在 shim/回调中（除非明确终止/边界合同）。
- 回调：guest → host shim → guest callback 在同一 arena 栈上时，宿主异常可穿过 host shim 帧（macOS 同栈实验通过）；若来自非 arena 宿主线程的异步回调，进入 guest 前切到 arena 栈（05/10/07）；异常穿出手动栈切换不可依赖标准 unwinder（需显式桥，05/07 设计）。
- 动态 alloca/`fuzzy-sp`/显式 ESP/EBP 由 03/05 按其模块处理；EH/SEH4 函数若含动态 alloca，帧 blob/可展开性需与 03/05 单独验证；当前 49 个 probe 点/31 函数（`[special-stack-forms §0]`）中与 EH owner 可能重叠（如 `sub_43E9F0`、`sub_401100`）需实验。

### 3.11 Loader entry / DllMain 异常边界（A20）

- `Loader` 调 guest PE entry / `DllMain` / entry 是**普通 host 调用**（01 §5.5/§5.7）；01 不改变其 calling convention。
- **完整集**：同线程 guest 异常（`GuestThrow`/`SelectedThrow`）**可沿 guest 调用链传播**；**loader 不 catch、不吞、不把 guest 异常转成 `LoadLibrary` 的普通失败**。若异常到达线程入口仍无 handler，由 07 的边界 catch/`guest_unhandled` 终止整个进程（不跨线程，不返回宿主调用者）。loader lock 使用 RAII，异常展开/abort 时释放；`DllMain` 中的 guest throw 不应被 loader 的 `catch(...)` 吞掉（不得因此把 `LoadLibrary` 当成功/普通失败）；01 若在 06 的边界外捕获 host 内部异常，仅用于 host fatal（退出码 4），不得变成 guest catch。
- **Stage 0**：entry/`DllMain` 内任何 guest throw/硬件 fault **统一 terminate**（06/07 的 Stage 0 终止；A20），不进入 guest catch。
- 06 的 `GuestFrameDesc`/`GuestFrameNode` 在 entry/DllMain 的 guest 函数内按普通函数 push/pop；loader 本身不 push guest frame descriptor。01/03 只消费该边界；异常语义由 06 定义（本模块），不把 loader 当异常屏障。

---

## 4. 数据模型与跨模块接口

### 4.1 构建期模型（06 输出/管理）

```cpp
struct EhAbort {
  EhAbortKind kind;
  g32 ea; g32 owner; std::string detail;
};

enum class PrologueKind : uint8_t {
  None, StandardEh, EhProlog3, EhProlog3Catch, EhProlog3GS, EhProlog3CatchGS,
  SehProlog4, Seh4Inline, Other
};

struct EhUnwindEntry { int32_t to_state; g32 action; bool has_action; };
struct EhHandler {
  uint16_t adjectives;
  g32 handler_type_ea;                    // HandlerType*（EA；adjectives@+0、pType@+4）；type_match 的 ht（P2）
  g32 type_desc;                          // HandlerType.pType（TypeDescriptor 地址）；仅 catch-all 判零/诊断用
  int32_t disp_catch_obj; g32 address;
  bool catch_all; bool is_std_dotdot;
};
struct EhTryBlock {
  int32_t try_low, try_high, catch_high; std::vector<EhHandler> handlers;
};
struct StateWrite { g32 ea; int32_t value; bool is_known; uint8_t width; };

enum class EhRole : uint8_t { None, CxxCleanupOnly, CxxTryCatch, Seh4Owner }; // 06 语义 role；02 的 window/归属关联（A15）
struct EhFunctionPlan {
  g32 entry; std::string name; PrologueKind prologue; EhRole role;
  g32 eh_ref_id;                          // 02 的 EhRef/EhWindow 关联 id/EA（A15；06 不重复发现入口/窗口）
  g32 func_info; uint8_t eh_flags; int32_t max_state;
  bool has_eh; bool has_seh4;
  std::vector<EhUnwindEntry> unwind;
  std::vector<EhTryBlock> tries;
  std::vector<StateWrite> state_writes;
  std::vector<ThrowPlan> throws;          // 视需要；本体替换覆盖运行时
  std::vector<FuncletPlan> funclets;      // action/handler/filter/cleanup 片段
  std::vector<CleanupCall> normal_cleanups;
  struct Frame { int32_t extent; bool state_in_frame; int32_t state_offset; ... } frame;
  Seh4FramePlan* seh4;                    // 仅 SEH4 owner
  Stage0Disposition stage0;
  std::vector<EhAbort> diagnostics;
};

struct Seh4FramePlan {
  g32 owner, prolog_ea, epilog_ea, scope_table;
  g32 eh_window_id;                       // 02 的 EhWindow/EhRef（A15）
  g32 handler;                            // 0x4F1290（本镜像）
  bool inline_frame; int32_t frame_extent;
  std::vector<Seh4Scope> scopes;          // {enclosing, filter, handler, kind, state?}
  EhOwnerRoute route;                     // 06 三值；具体 R/F/S 由 11 五值 route 决定（A21）
};

enum class Seh4ScopeKind : uint8_t { Cleanup /*filter==0*/, Filtered };
struct Seh4Scope {
  int32_t enclosing; g32 filter; g32 handler;
  Seh4ScopeKind kind;
  int32_t state_low, state_high;          // 完整集状态范围；Stage 0 不填
};

enum class EhOwnerRoute : uint8_t { T, R, A }; // 06 三值；11 CrtRoute{T,R,F,S,Abort} 为生成/运行期真源
enum class Stage0Disposition : uint8_t {
  KeepNormalFrame, DropEhRegistration, KeepCleanupFragment, TerminateStub,
  RetainStartupModel, StubStartupModel, NormalExitSpecial, ExceptionOnly, Unsupported
};
// A13：唯一起点在 08/11；06 的 Stage0Disposition 从它派生（Keep→RetainStartupModel / Stub→StubStartupModel）
enum class StartupExceptionPtrRoute : uint8_t { Keep, Stub };

struct ThrowPlan {
  g32 ea; bool is_rethrow; bool is_dual_use;
  g32 type_info;                          // typed 时；rethrow 为 0
  bool hidden;                            // FUNCTION/CHUNK 解码命中
  std::vector<g32> continuation_ea;       // dual-use 的路径目标（诊断用）
  // 注意：正常退出不使用本字段；唯一数据项是 NormalExitSpecialOverride（A12）。
};
struct NormalExitSpecialOverride {        // A12：06 唯一拥有；11 CrtCallOverride 引用、03 消费、12 验证
  g32 call_ea;                            // 0x4123C4
  g32 owner_ea;                           // sub_412290
  g32 handler_ea;                         // 0x413551
  Stage0Disposition stage0;               // NormalExitSpecial
  bool enabled;                           // S0-6B 才启用；S0-6A=false（待决）
};
struct FuncletPlan {
  g32 ea; g32 owner; g32 eh_window_id;     // 02 的 EhFuncletDesc/EhWindow 关联（A15）
  enum class Kind : uint8_t { UnwindAction, Handler, Filter, CleanupHandler } kind;
  std::vector<g32> shared_parents;        // 共享 FI/action 的父函数列表
  enum class Exit : uint8_t { Continuation, FunctionReturn, NewThrow, Rethrow, Unknown } exit_kind;
  g32 continuation_ea;                    // Continuation 时
};
struct CleanupCall {
  g32 call_ea; g32 target_ea; g32 owner_ea;
  bool target_is_filter0_handler;         // 27/38 的 33 个直接 call
  bool normal_reachable;                  // 是否与正常路径共存（Stage 0 保留依据）
};
```

（`ThrowPlan` 的 `is_rethrow`/`is_dual_use` 只作识别与验证；运行期由 `__CxxThrowException` 本体按实参判定，见 §2.6。`FuncletPlan::Exit::Unknown` 在完整集是构建期 abort 原因；Stage 0 不要求分类。）

```cpp
struct Stage0Manifest {
  uint32_t version; std::string module_sha256;
  std::vector<EhFunctionPlan> functions;          // 每条含 stage0 disposition / prologue / fi
  std::vector<ThrowPlan> throws;                   // 374（含 hidden/dual-use）
  std::vector<Seh4FramePlan> seh4;                 // 39 帧；route 按 11 route 生成
  std::vector<CleanupCall> normal_cleanups;        // 33 个直接 call
  std::vector<g32> startup_exception_ptr;          // 0x51C2A9/0x50CBB1/0x50CA1F/0x50C332/0x51C423...
  StartupExceptionPtrRoute startup_exception_ptr_route; // 从 08/11 的唯一 route 派生（A13）
  NormalExitSpecialOverride normal_exit;           // 06 唯一数据项（A12）；S0-6A/B 由 enabled/待决
  std::vector<g32> translator_install_sites;        // 0x4122CE/0x41389C...
  std::vector<EhAbort> diagnostics;                // 构建期错误/未识别
};
```

`Stage0Manifest` 的计数由构建期生成，不手写进文档/代码；`Stage0Disposition` 的每个值都对应 §2.9 表的一类处理。

### 4.2 运行期生成表 / 描述符

生成的 host 静态描述符只描述**已翻译的结构**，不直接复用 guest FuncInfo 结构：

```cpp
struct RtUnwind { int32_t to; void (*action)(FrameHandle); };
struct RtHandler {
  uint16_t adjectives; g32 type_desc;
  void (*handle)(FrameHandle, uint32_t ex_id); // 内联 handler 片段的入口（按父函数）
  int32_t disp_catch_obj;
};
struct RtTry { int32_t low, high, catch_high; const RtHandler* h; uint32_t n; };
struct RtFunc { uint32_t flags; const RtUnwind* u; uint32_t n_u;
                const RtTry* t; uint32_t n_t; };
```
- `RtFunc`/`RtUnwind`/`RtTry` 由 03 与 06 生成的代码引用；`action`/`handle` 为父函数内的 host 函数/标签包装（不暴露 guest 地址）。共享 FI 的 guest 数据可复用，但 `RtFunc` 实例按父函数/帧生成（若 layout/state 不同则不能共享）。
- 运行期读取的 guest 侧数据：ThrowInfo/CTA/CT/TypeDescriptor（句柄）、异常对象（句柄）、可选 guest `EHExceptionRecord`；由 04 的 arena 访存 helper 访问；不在 guest 内存写宿主指针。

**07 搜索链描述符（A1；06 生成/登记，07 驱动）**：

```cpp
// 与 07 §3.5.1 对齐；node 是 host 栈 RAII，不写 guest fs:[0]/guest 内存
struct GuestScopeDesc {                 // 来自 Seh4FramePlan.scopes
  uint16_t kind;                        // cleanup(filter==0) / filtered
  uint32_t filter_ea; uint32_t handler_ea;
  HandlerId handler_id;                 // 06 定义的 handler 标识（含 catch-all）
  int32_t enclosing;                    // EnclosingLevel
  int32_t state_low, state_high;
};
struct GuestFrameDesc {
  enum Kind : uint8_t { CxxFrame, Seh4Frame } kind;
  uint32_t func_ea; uint8_t flags;      // bit0: C++ foreign translator 路径可能可达；bit1: /EHa catch-all
  const GuestScopeDesc* scopes; uint16_t scope_count; // SEH4；filter=0 不参与 search
  bool (*foreign_eligible)(void* frame_ctx);          // 06 按 FuncInfo/EHFlags/state 判
  int (*call_filter)(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea);
  void (*throw_selected)(HandlerId id, const GuestExceptionView& ex);
};
struct GuestFrameNode { const GuestFrameDesc* desc; void* frame_ctx; GuestFrameNode* prev; };
```

- 06 为每个在目标里注册 EH 的 function/scope 生成 `GuestFrameDesc`；03/06 在入口/出口 push/pop `GuestFrameNode`（RAII）。无 EH 元数据的函数不建 node。`call_filter`/`throw_selected` 的生成代码按父函数/owner 实例化；共享 FI 不共享运行期 frame 状态。
- 07 的 `guest_dispatch_search(view)` 从 `tls.frame_chain` 内→外遍历该链；06 不自己再走 `fs:[0]`/guest 内存链。
- 06 提供 `cpp_exception_view()` 把 `GuestThrow` 映射为 `GuestExceptionView`（code `0xE06D7363`、magic/pObject/pThrowInfo、ER/EP handles）；07 提供 `GuestExceptionView`/`FaultRecord`，06 不定义 `ForeignRecord`/`FaultInfo`（A1/A2）。

### 4.3 运行期 API（建议由 `eh_runtime` 提供）

```cpp
namespace eh {
  // 投递/重抛
  void throw_cxx(g32 obj, g32 throw_info); // obj==0 && ti==0 → rethrow
  void rethrow_current();
  // A1：07 搜索选中后再展开；06 定义 host 异常（SelectedThrow/handler marker，A1）
  [[noreturn]] void throw_selected(HandlerId id, const GuestExceptionView& view);
  // A1：C++ 异常视图（06 -> 07 的 SEH4 filter/搜索）
  GuestExceptionView cpp_exception_view(const GuestThrow& ex);
  // catch 处理
  bool dispatch_handlers(const GuestThrow&, FrameHandle, const RtFunc&, const RtTry&, int32_t* state);
  void build_catch_object(const GuestThrow&, const RtHandler&, FrameHandle);
  void end_catch(const GuestThrow&);        // 引用释放/可能 pmfnUnwind（异常对象唯一 owner）
  // unwind
  void run_unwind_to_state(FrameHandle, const RtFunc&, int32_t target, int32_t* state);
  // 终止（host terminate；A21）
  void terminate(EhAbortKind, const EhAbortSite&);
  // A32：按 guest record 重抛；仅 G/H/显式 host exception_ptr 支持时提供；默认 N 不提供
  [[noreturn]] void raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view = nullptr);
  // Stage 0
  namespace stage0 {
    void terminate(EhAbortKind, const EhAbortSite&); // guest throw/Stage0
    // hardware fault 用 07::terminate_guest_fault(const FaultRecord&, const char* why)（A2）
  }
  // 08/05 接口（A9/A23）
  void on_exception_copy(const GuestThrow&);     // 仅 G/H/显式 host exception_ptr 引用
  void on_exception_release(const GuestThrow&);  // 同上；不释放 __ExceptionPtr 独立 guest 对象
  void sync_guest_ptd(...);                      // 经 11 PTD accessor；仅保留 guest 读者/支持 G/H 时
}
```

（具体签名/命名由 03/11/12 对齐；`dispatch_handlers` 可采用“每 handler 一个生成 catch 分支”的实现，不要求统一函数。`throw_selected` 不得用 `longjmp` 代替 host unwinder；`SelectedThrow` 是 host 内部类型，不进入 guest 内存。）

### 4.4 线程状态 / PTD 同步字段（A9）

- **存储归属（A9）**：**PTD 是 guest 对象，归 11/guest CRT**（0x214；分配/释放/FLS 回调由 11/guest CRT）；**05 不分配/不写 PTD**。05 的 `GuestThreadCtx` 提供 `eh_state*` 与 `fault_state*` 槽：**06 在 `eh_state*` 放 `EhThreadState`**（host 异常状态），**07 在 `fault_state*` 放 `ThreadExceptionState`**（fault/translator/search 状态）；05 负责初始化/退出 hooks。06 不要求 05 建 PTD 或 `EhThreadState` 本体。**06 不再把 PTD 存储推给 05**。
- **PTD 字段读写（A9）**：06/07 对 guest PTD `+0x80/+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 等**经 11 的 PTD accessor** 读写（11 的 PTD owner 表是唯一来源）；06 不直接写偏移、不维护第二份 PTD。是否写 guest PTD 取决于 11 是否保留 guest CRT/guest 读者；若 11 全替换，06 只用 host `EhThreadState`。
- `EhThreadState`（host；05 `eh_state*` 槽）至少含：`active_exception`（活跃 `ExceptionState` id）、`rethrow_depth`、`handler_depth`、`eh_mode`（stage0/full）、`eh_search`/frame chain 根（或由 07 提供）、`guest_ptd_handle`（经 11 accessor 取/可为 0）；`uncaught` 计数在 host 与（若保留 guest 读者）guest PTD `+0x90` 之间经 11 accessor 同步。`ThreadExceptionState`（07，`fault_state*`）不属于 06。
- 与 guest 可见的字段（`[tls-lifecycle §1.2.2]`）：

| PTD 偏移 | 含义 | 06 的接口责任（A9） |
|---:|---|---|
| `+0x80` | translator 函数指针 | **07** 安装/调用（`get/set_translator`）；06 不维护。Stage 0 不维护 |
| `+0x88` | 当前异常记录（`EHExceptionRecord*`） | 06 在 host throw/catch/rethrow/释放边界维护 host `EhThreadState`；若保留 guest 读者/支持 G/H，经 **11 accessor** 同步 guest PTD；06 不拥有 PTD |
| `+0x8c` | 当前异常 context | 同上；context 由 07/08 提供，06 不伪造 |
| `+0x90` | uncaught/nesting 计数 | 06 host 异常边界维护；若 guest 代码读则经 11 accessor 同步；`+0x90` 不是 context（cross-review 更正） |
| `+0x94` | 异常规格 | 当前 `pESTypeList=0`；未启用；保留接口 |
| `+0x98` | 待析构异常对象链 | 06 host 生命周期替代或按 11/08 accessor 同步；避免与 host `end_catch` 双重析构；`__ExceptionPtr` 独立对象不在此链由 06 所有（A23） |
| `+0x20c` | rethrow/catch 标志 | 06 host 运行时替代；若保留 guest 读者则经 11 accessor 同步 |

- 设计原则：**guest 可见对象仍在 guest 内存（arena）**；host 状态通过句柄/镜像字段与 guest 代码交互；不能把 host 异常对象/指针写进 guest 内存。`EhThreadState` 是 host 每线程状态（05 `eh_state*`），与 guest PTD（11）通过 11 accessor 关联；**不是** `ThreadExceptionState` 的别名（后者在 07 的 `fault_state*`）。具体 `EhThreadState` 字段/初始化/退出由 06 负责，05 只调用 hooks。

### 4.5 与 07 的硬件 fault 接口（A2：只用 07 类型）

- **06 不定义 fault/foreign 记录**：删除 06 自有的 `FaultInfo`/`ForeignRecord`；运行时唯一记录是 **07 的 `FaultRecord` / `GuestExceptionView`**（07 §4.1）。06 只引用/消费它们。
- **Stage 0**：07 捕获 → `FaultRecord` → **07 的 `terminate_guest_fault(record, "stage0")`**（A2）；06 的 `eh::stage0::terminate` 只处理 guest throw/未被替换的 guest EH runtime 入口；不要求 guest ER/CONTEXT/`SE_Exception`/translator。若 07 尚无捕获能力，Stage 0 可接受裸崩溃但必须登记偏差（`[cost-eh §9.6]` 2–5 人日）。
- **完整集**：07 在故障线程/故障帧的正常调用上下文驱动 `guest_dispatch_search(view)`（`GuestExceptionView`，含 code/flags/block/origin/guest_instr_ea/record；见 07 §4.1）；搜索选中后 06 `throw_selected(handler_id, view)` 进入 host phase 2（§3.7）。`FaultRecord`/`GuestExceptionView` 的构造/释放由 07 负责；06 不合成 ER/CONTEXT、不定义 `FaultInfo`。
- **搜索顺序**见 §3.7；**不替 07 设计** VEH/signal/Mach/安全点/translator/`FaultRecord` 字段。06 不引用 `FaultClass`/`FaultPolicy`/`state_thunk`/`FaultSite`/`GuestStateSnapshot`；若未来引用，按 canonical：`FaultClass` 归 07（Guest/Host/StackGuard/Unknown）、04 的页/访问分类为 `FaultAccessClass`、03 的 `state_thunk(FaultSiteId, GuestStateSnapshot*)` 调度器（07 调用）（P3/P5）。

### 4.6 跨模块接口清单（含 `待其他模块确认`）

| 模块 | 06 需要对方提供 | 06 提供给对方 | 待确认 |
|---|---|---|---|
| **02 函数/ABI** | **EH 窗口/入口的发现与归属**（`EhRef`/`EhWindow`/`EhFuncletDesc`：哪些 EA 是 handler/chunk/funclet、owner/parent/alias、非可调用窗口）；函数表不把 funclet/chunk 当入口；从数据引用发现 `pmfnUnwind`/`copyFunction` 种子；EH runtime/translator/回调的 canonical ABI 条目（L2：`__CxxThrowException@8`、`_set_se_translator`、translator、`RaiseException` 等） | 按 EA 关联的 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 语义计划（role/exit/state/try）；`__CxxThrowException` R(06) 的 host 入口/Stage0 终止；EH funclet/chunk 不可作为正常入口；handler 续延地址不是函数入口 | 02 的窗口字段/关联 id 与 06 的计划如何对接；02 是否把 prologue helper/`0x4F1290` 列入函数表；间接调用/取址到 funclet；`pmfnUnwind`/`copyFunction` 发现覆盖；EH runtime/translator ABI 条目 |
| **03 指令/CFG/生成** | CFG/基本块/指令 EA 映射；`FramePlan`/帧/局部/EBP 物化；prologue/epilogue 结构事实；host C++ `try/catch`/guard/goto 标签发射；`GuestFrameNode` push/pop 发射；Stage0/S0-6B 编译配置 | `EhFunctionPlan`/`EmitPlan`（块集合、状态值、try 区、handler 列表、funclet 出口、normal cleanup）；`GuestFrameDesc`/`GuestScopeDesc`/`GuestFrameNode` 生成规格；frame extent/state 槽偏移；Stage0 disposition；诊断/abort | 06 输出计划 vs 直接输出 EH 代码的集成方式；03 能否保证非结构化 CFG 的 abort/结构化证明；Stage 0 是否允许保留整帧；host 异常编译开关（A30）；prologue 由 03 生成帧 shape、06 给语义（L4） |
| **05 栈/线程/TLS/PTD** | arena 栈/宿主帧；不弱化跨手动栈切换约束；`GuestThreadCtx` 的 **`eh_state*` 槽**与 `fault_state*`（07）及线程 init/exit hooks；TLS/FLS 回调顺序；回调进入 guest 的栈切换；线程退出清理（A9） | 在 `eh_state*` 放 `EhThreadState`（06 不要求 05 建 PTD/本体）；异常状态字段使用约定；Stage 0 不做 per-thread translator/异常状态；PTD 归 11/guest CRT，06 经 11 accessor 读写 | `eh_state*`/`fault_state*` 初始化/退出 hook 时机；FLS callback 与 guest EH 清理顺序；跨回调异常合同；PTD 字段 owner（11）与 06 同步范围 |
| **07 fault/translator** | `FaultRecord`/`GuestExceptionView`（唯一记录）；`guest_dispatch_search(view)` 搜索驱动；`get/set_translator`/per-thread `ThreadExceptionState`（`fault_state*`）；安全点/record/context/UEF；`terminate_guest_fault`；translator 调用时机；SEH4 filter vs translator 顺序 | `GuestFrameDesc`/`GuestFrameNode`（`foreign_eligible`/`call_filter`/`throw_selected`）；`throw_selected(handler_id, view)` 的 host 异常/phase 2 转移；`cpp_exception_view()`；C++ EH/SEH4 frame 的 filter/catch 判定与执行；SEH4 不调 translator；异常对象/catch/`SE_Exception` 匹配；Stage 0 terminate 策略 | 搜索阶段对 C++ typed catch 与外层 SEH4 filter 的停止条件（§3.7.2；P0-4）；`_EH4_CallFilterFunc`/`call_filter` ABI；continue-execution/resume；record/context 生命周期；translator 抛出后的 host 注入；`0xE06D7363` `___DestructExceptionObject` 唯一 owner（A22） |
| **08 RTTI/exception_ptr** | `td_name`/`td_equal`/`type_match`（A6；`ht` 是 `HandlerType*` EA，P2）；`___RTtypeid`/`___RTDynamicCast` 实现与 SEH4 帧路线；`__ExceptionPtr`/`shared_ptr`/`_InitBadAllocException`/`_CopyException`/`_CallCopyCtor`/`_CurrentException`/`_RethrowException`/`current_exception` 对象/启动/生命周期；`current_exception` 条件路径支持；`StartupExceptionPtrRoute`（A13） | 异常状态事件/句柄；`GuestExceptionView` 的 C++ 视图；CTA/ThrowInfo 读取语义；catch 匹配调用约定；可选 guest `EHExceptionRecord`；`raise_cxx_from_record`（仅 G/H，A32）；SEH4 frame plan；`__ExceptionPtr` 独立对象（06 不释放，A23） | `type_match(g32 ht, g32 ct, g32 ti)` 的 `ht`=`HandlerType*` EA（P2）/`___TypeMatch` R(08) route；`guest_record` owner（仅 G/H）；`_CurrentException` 的 11 PTD 同步 vs 替换；`__ExceptionPtr` 独立对象/refcount；PPL/WMV/MP4 条件路径是否纳入；`current_exception` 默认 N 的 gate |
| **11 CRT/STL** | 五值 `CrtRoute {T,R,F,S,Abort}`/`CrtEntry`/`CrtManifest`/`CrtCallOverride`；`StartupExceptionPtrRoute`（08/11 唯一来源）；`__CxxThrowException` R(06)、EH runtime R(06/07/08) 的 route/owner 登记；SEH4 owner per-owner route；`_InitBadAllocException`/`__ExceptionPtr` route；`terminate`/`_inconsistency` route；`EncodePointer`/`DecodePointer` shim（10）；替换实现 | `eh_runtime` 实现（**06 拥有**，A21：`__CxxThrowException`/异常对象/匹配/SEH4/`terminate` 等）与行为合同；`Seh4FramePlan`/filter/cleanup 表；`NormalExitSpecialOverride`（11 `CrtCallOverride` 引用，A12）；三值→五值映射；`__ArrayUnwind`/正常 cleanup 保留 | route 表实际填写/owner；SEH4 R/F/S 选项与语义承接；`terminate` T/R；`__XcptFilter` T(full)+09 码表（A17）；`__except1/2`/`___set_fpsr_sse2` M1/M2（A17）；启动 exception_ptr Keep/Stub（A13）；PTD 字段 accessor 接口 |
| **09 FP** | `__XcptFilter` 的 FP 码表/返回 disposition（09 提供；11 T(full)+06 调用，A17）；`__except1/2`/`__raise_exc*` M1/M2 与数学语义；`___set_fpsr_sse2` 正常/异常 route；FP 异常码是否投递到 07 | SEH4 filter 中 FP 码的消费表；`__except1/2` 不是 filter 的识别；Stage 0 的 M1 终止行为 | M1/M2 裁决（默认 M1）；`__XcptFilter` 逐码 disposition（P0）；`___set_fpsr_sse2` 的 T/R 与 SEH4 帧消失/保留 |
| **10 shim** | `EncodePointer`/`DecodePointer`（启动 exception_ptr）；`RaiseException`/`RtlUnwind` 的 guest 入口（若保留）；回调/shim 不吞 guest 异常；shim 异常边界引用同一 `GuestFrameDesc`/`GuestExceptionView` 模型（A1）；host 系统 SEH/`_set_se_translator` 不透传 | 异常边界合同；Stage 0 终止入口（07 `terminate_guest_fault`）；guest 异常/宿主内部异常隔离；shim 必须可被宿主 unwinder 穿过 | 哪些 shim 回调可能传播 guest 异常；`RaiseException` shim 的 Stage 0/完整集路由；`RtlUnwind` 是否完全不调用；`Encode/Decode` 数据/函数值域（M9） |
| **12 构建/验证** | 构建期 abort/诊断/退出码合同；manifest 输出；两平台编译 flags；Stage0 TU `-fno-exceptions`、S0-6B 显式窄 EH 子配置、T-EH 判据（A30）；测试/探针注册；Stage 0/完整集切片 gate | `Stage0Manifest`/`EhFunctionPlan`/`NormalExitSpecialOverride`/`StartupExceptionPtrRoute` 字段；诊断字段；Stage 0/完整集切换点；失败模式枚举 | 退出码/日志格式统一（与 07 的 2/3/4 对齐）；生成物 unwind/T-EH 检查；Stage0/S0-6B 构建配置；测试注册档位；`__CxxThrowException` R(06) 覆盖验证 |
| **04 内存/arena** | guest 堆/arena 分配（异常对象/可选 guest record）；访存 helper 边界；guest 堆失败异常语义；`FaultRecord` 的分类子结构（A2 后 04 不复制 ER/CONTEXT） | 异常对象句柄使用；guest record 分配/释放需求 | guest `EHExceptionRecord` 存储归属/释放（仅 G/H）；Record 在 arena 的分配方式；与 07 `FaultRecord` 的边界 |
| **01 装载/模块** | 函数地址/模块基址/跨模块（AGERC）；IAT/模块装载；entry/DllMain 调用上下文/loader lock（A20） | **Loader entry / DllMain 异常边界**（§3.11）：完整集同线程 guest 异常可沿 guest 调用链传播、loader 不 catch；Stage 0 terminate；DllMain 不被 `catch(...)` 吞；loader lock RAII | 01 引用 §3.11 的 loader 异常策略；正常退出只接退出接缝（`NormalExitSpecialOverride`，§2.10.2）；AGERC 的 EH 元数据/跨模块异常传播本轮延后；模块边界 TypeDescriptor 同名比较 |

**`待其他模块确认` 汇总（按用户要求单列）**：

1. **02**：EH 窗口/入口发现与归属的字段/关联 id（A15）；EH funclet/chunk/共享 handler 不作为函数入口的机制；`pmfnUnwind`/`copyFunction` 种子发现；EH runtime/translator/回调 canonical ABI 条目（L2）。
2. **03**：`EhFunctionPlan`/`EmitPlan` → 生成代码的集成点；CFG/状态数据流接口；prologue/epilogue 帧 shape/FramePlan（03 生成，06 给语义，L4）；`GuestFrameNode` push/pop；host try/catch/guard/goto 与 `throw_selected` 发射；Stage 0/S0-6B 生成形态与编译 flags（A30）。
3. **05**：host 栈/跨 switch 约束；`GuestThreadCtx` 的 `eh_state*`/`fault_state*` 槽与 init/exit hooks（A9）；线程退出/FLS 回调；回调栈切换。
4. **07**：Stage 0 fault 终止入口（`FaultRecord`/`terminate_guest_fault`，A2）；完整集故障帧安全点/`guest_dispatch_search(view)`；record/context 字段与生命周期；translator 调用时机/per-thread 状态；SEH4 filter 与 translator 搜索顺序；搜索阶段对 C++ typed catch 与外层 SEH4 filter 的停止条件（P0-4）；`call_filter` ABI/continue-execution；`throw_selected` host 类型/marker。
5. **08**：`td_name`/`td_equal`/`type_match`（A6）与 `___TypeMatch` R(08) route；RTTI 函数 SEH4 路线；`__ExceptionPtr`/启动对象模型/`current_exception` 条件路径；`guest EHExceptionRecord`/11 PTD accessor/owner；`raise_cxx_from_record`（G/H，A32）；`__ExceptionPtr` 独立对象（A23）。
6. **11**：五值 `CrtRoute`/`CrtEntry`/`CrtManifest`/`CrtCallOverride` 实际 route；EH runtime 实现归 06（A21）；`__CxxThrowException` R(06)；SEH4 owner 三值→五值映射（A21）；`StartupExceptionPtrRoute`（A13）；`__XcptFilter` T(full)+09 码表+06 调用（A17）；`terminate`/`_inconsistency` T/R；PTD accessor。
7. **09**：FP 码表/`__XcptFilter` 逐码 disposition；`__except1/2`/`__raise_exc*` M1（R(09)/不生成）vs M2（T）；`___set_fpsr_sse2` route（A17）；FP 异常是否投递到 07。
8. **10**：shim 异常边界/回调引用同一模型（A1）；`EncodePointer`/`DecodePointer`；`RaiseException`/`RtlUnwind` shim 的 Stage0/完整集路由。
9. **12**：Stage 0/完整集切换与诊断/退出码；`-fno-exceptions` 的 Stage0 TU 与 S0-6B 子配置、T-EH 判据（A30）；`NormalExitSpecialOverride`/`StartupExceptionPtrRoute` 验证；`__CxxThrowException` R(06) 覆盖。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 构建期 abort（不生成/不静默）

| 类别 | 例子 | 处理 |
|---|---|---|
| 未知序言/helper | 未识别标准/pro3/SEH4/enclosing 形态；inline frame 形态异常 | `UnknownPrologue`，带 EA/owner |
| 元数据未知 | `nIPMapEntries>0`、bbtFlags!=0、未知 EHFlags、`pESTypeList!=0`、未知 HT adjectives、未知 CT properties、非零 PMD/虚基无样本 | `UnsupportedEhMetadata`，列字段/EA；完整集可按 §7 实验扩展 |
| 状态不可静态化 | 574 非立即数中无法常量传播；6 个 try 函数失败；join 不一致 | `UnresolvedState`（完整集）；Stage 0 保留普通写，不 abort |
| 非结构化 CFG | try 区非层状、从外跳入 try/跳入 handler、不可规约 | `UnstructuredTry`（完整集）；不默认生成 landing-pad |
| handler 出口 | 104 中未分类/未知出口；续延地址不在函数内 | `UnknownHandlerExit`（完整集） |
| SEH4 | scope table/enclosing 无效；SEH4 state 不可恢复；未知 owner route/双 route；`filter<0` 的 resume 由 07 处理，07 不支持则终止（不是 06 的构建期 abort） | `UnsupportedSeh4`（完整集）；Stage 0 不恢复 scope，只需保留正常帧 |
| 异常对象 | copyFunction=0 非 simple；对象 size 越界；`pmfnUnwind`/copyFunction 无法解析；未知属性 | `UnsupportedCatchCopy`/`UnsupportedExceptionObject` |
| 生成形态 | host 编译器拒绝结构化 try/catch；栈切换点在传播路径；帧 extent 不匹配 | `CodegenRejected` / `CrossStackEh` |
| 跨模块 | AGERC 等未研究模块的 EH 元数据 | 延后/abort；不并入 AGE 清单 |
| 地址歧义 | 间接目标为 funclet/中段地址；函数表缺项 | 02/06 共同 abort，不按“入口派发表”兜底 |

### 5.2 Stage 0 的终止（运行期）

- 任何 guest throw（含 hidden/间接/dual-use）、rethrow 无活跃异常、SEH4 filter/handler/共享 `0x4F1290`、`___CxxFrameHandler3`/handler stub、`RtlUnwind`、C++ EH runtime 入口被错误执行 → `eh::stage0::terminate`；硬件 fault（经 07 捕获）→ **07 的 `terminate_guest_fault(FaultRecord, "stage0")`**（A2）；统一日志/退出码（12 定）。
- **正常退出**：S0-6A 则在 `0x4123C4` 终止；S0-6B 则按识别路径正常退出（仅此一处特判，需实验确认）。
- **启动 exception_ptr**：保留路径的失败 throw → 终止；stub 路径的差异须登记。

### 5.3 完整集的运行期/UB 边界

- **host 内部异常**（非 `GuestThrow`）不得被 guest catch；到 guest 边界即失败终止；shim 不得用 `catch(...)` 吞掉 guest `GuestThrow`（边界合同）。
- **未捕获 guest 异常**：按 §3.2.6；`terminate` 语义优先 guest 实现（若保留），否则统一终止。
- **未知 guest 异常类型/模式**：无匹配 handler → 继续 host 展开 → 未捕获终止；不按“捕获所有”兜底。
- **UB/非法指针/越界**：不属于本模块；按 04/07 的 UB/故障口径；本模块不模拟硬件异常（07 提供时消费）。
- **Stage 0 vs 完整集不能混用**：Stage 0 生成物不包含 try/catch/类型匹配/异常对象；完整集生成物不能偷偷回落到 guest EH runtime/`fs:0`；切换由构建模式决定，不能运行时降级。
- **跨手动栈切换**：若异常传播穿越该点 → 终止/明确不支持（不要依赖 unwinder 穿 switch）。
- **AGERC/跨模块**：本轮延后；不能把 AGE 的 544 FI/817 函数外推到 AGERC。

### 5.4 分阶段/验收门槛

- **Stage 0 门槛（若作为首阶段）**：正常启动/已知路径；正常帧（含 707/110/107/38/36/1 inline 的处理）、正常 cleanup（33）、启动 exception_ptr、正常 RTTI/stdio/locale 帧；guest throw/硬件 fault 统一终止；正常退出按 S0-6A/B 的登记；两端一致。
- **完整集门槛**：755+（实际 75 try/108 TBM/146 HT）EH 模式映射；同帧/嵌套/rethrow/handler 出口全分类；SEH4 per-owner 三值→11 五值 route 逐 owner 确认且有行为测试；异常对象 copy/dtor/类型匹配（`type_match`）；A1 search→`throw_selected` 顺序；两端 host 生成物展开/跨 shim/栈实验通过；无静默降级。
- 分阶段不要求把 Stage 0 当完整集；完整集预算不减去 Stage 0（§8）。

---

## 6. 验证 / 观测

### 6.1 验收口径

- **不设独立 oracle**；不做完全一致状态比较；按**存档跑已知测试路径**；不把窗口/画面“看起来对”当 EH 语义证明。Stage 0 的验证重点是“正常路径不因删 EH 而破坏 + 异常路径响亮终止”；完整集重点是“模式矩阵 + 两端生成物展开/行为 + 错误路径可诊断”。
- 不构造/修改 `saves/`；运行用复制/私有 appdata（仓库纪律）。
- 测试/探针是改动面的具名回归，不默认全量跑（AGENTS §18）。

### 6.2 构建期静态检查（可做单元/探针）

1. **清单完整性**：`Stage0Manifest` 覆盖 817 EH 函数、544 FI、374 throw 点（含 hidden/dual-use）、39 SEH4 帧/47 record、33 cleanup call、启动对象模型点、正常退出点；所有 `Stage0Disposition` 有理由；无未分类 EH owner/序言。
2. **不变量**：每条 `__CxxThrowException` call 点/函数本体有桩（R(06)，含 hidden/dual-use）；无 handler/filter/`0x4F1290` 被生成成正常入口；正常 cleanup 目标被保留；`__except1/2`/`__raise_exc*` 在 M1 不生成（按 09/11 route；不是 filter），M2 才按 09/11 route 保留；`___set_fpsr_sse2` 按 11/09 route 登记消失/保留；prologue helper 的 frame extent 覆盖最大 EBP 负偏移（可用样本 `_setlocale`/`_printf` 验证）。
3. **完整集**：所有 try 区状态数据流都有定义；75 try/108 TBM/146 HT 的映射表计数与报告一致；handler 出口分类 146/146；SEH4 per-owner `EhOwnerRoute` 无缺失/重复且与 11 五值 route 一致（A21）；所有 abort 原因都有 EA/诊断；类型匹配表（11 类型/52 typed）可静态导出；`type_match` 用于 CTA 循环（A6）。
4. **与 02/03/07 的接口断言**：02 的 EH 窗口/入口发现被消费且不重复（A15）；EH funclet/chunk 不出现在函数表可调用入口；`pmfnUnwind`/`copyFunction` 种子被扫描；生成函数带宿主 unwind 信息（可由 12 的构建检查/objdump/`.pdata`/LSDA 探针验证，具体归 12）；`GuestFrameDesc`/`GuestFrameNode`/`call_filter`/`throw_selected` 与 07 的 `guest_dispatch_search` 一致（A1）；`T-EH` 判据按 A30。
5. 旧的 `.tmp` 分析脚本可作复跑参考（`ehmeta.py`/`structure.py`/`seh4map.py` 等），**不是生产解析器**；生产解析器要有自己的规范化/诊断/版本。

### 6.3 运行期探针/夹具（建议，具体注册归 12）

**Stage 0**：
- 正常启动 + 已知路径（不退出 / 退出各一），确认正常帧/stdio/locale/RTTI Live2D 帧不因丢 EH 而崩；
- 注入 `__CxxThrowException`（含 typed/rethrow/共享 call 点）→ 统一 terminate（日志/退出码两端一致）；不进入 catches；
- 注入硬件 fault（如可控 AV）→ 07 的 Stage 0 terminate（不构造 SE_Exception/不调 translator）；
- SEH4 共享 cleanup 正常路径：`_setlocale`/`_printf`/`_fflush`/`__onexit` 等的正常清理仍执行（可通过行为/探针）；
- 启动/退出 exception_ptr 路径：保留模式下 `0x51C2A9`/`0x50CBB1`/`0x50CA1F`/`0x50C332` 命中，退出 `0x51C423`/`0x50C46C` 命中；stub 模式确认差异登记；
- 正常退出：S0-6A 在 `0x4123C4` 终止；S0-6B 确认能走 `0x413551`/`0x41389A`/`_WinMain` 清理并正常退出（`_set_se_translator(0)`/`_set_new_handler(0)` 保留）；
- 帧回归：110/107 pro3、38/36/1 SEH4、标准 707 的帧布局/局部偏移/保存寄存器/栈探测；`_setlocale`/`_printf` 的 EBP 负偏移样本。

**完整集**（建议按模式矩阵，不要求一次全覆盖）：
- 15 个 synth/真实模式：cleanup-only（`sub_401100`）、typed catch（`sub_4B5090`）、catch-all（`_WinMain` 切片/`0x441410`）、按值析构（`std::bad_alloc` 0x50C9DD/0x50CB3E）、引用/const 引用（`CAtlException`/`task_canceled`）、rethrow（`0x40B510`、4 个 dual-use）、同帧 cleanup+catch（`0x50C912`/`0x50CA1F`/`0x43E9F0`/`0x4BA890`）、try-in-try（`0x4ECB59`）、catch-in-handler、共享 FI/action（13/21 父函数）、`__EH_prolog3*`/GS 变体、SEH4 cleanup（`_setlocale`/`_printf`/`_fflush`）、SEH4 filter（AV/非法/FP/恒真/terminate）、`___tmainCRTStartup` 帧、`__ArrayUnwind`/vector 清理、`__TI2PAD`、`exception_ptr` 启动/退出、`SE_Exception`/translator（07 提供 record 后）。
- **异常对象**：catch 副本构造/析构（`bad_alloc`）；`pmfnUnwind` 恰好一次；引用槽/const 引用；`copyFunction` 路径 vs simple；CTA>1/base（若实验启用）；双析构检查（与 SEH4 `0x4F1290` 钩子）。
- **SEH4 filter 返回值**：`>0`/`0`/`<0` 的行为（搜索阶段由 07 处理；`<0` continue-execution/resume/终止）；`__XcptFilter` 各 FP 码（11 T(full)+09 码表）；`__IsNonwritableInCurrentImage`/`0x4F1290` 钩子归属验证（A17/A22）。
- **宿主 ABI**：win64（clang-cl/MSVC）与 macOS arm64 的生成物编译/展开；跨 17 层/RAII；host shim 回调；跨手动栈切换负面对照；`noexcept`/`catch(...)` 边界。
- **异常搜索顺序（A1）**：07 `guest_dispatch_search(view)` 从内层到外层；SEH4 filter 内层优先于 translator；translator 不被 `0x4F1290` 调用；C++ catch-all `/EHa` 与 `HT_IsStdDotDot`；`throw_selected` 后 phase 2 只展开/清理一次；`ContinueExecution`（`-1`）的恢复/终止；搜索阶段对 C++ typed catch 与外层 SEH4 filter 的停止条件（P0-4）。

### 6.4 需要两端实验的清单（从报告继承，不在这里重做）

- **宿主生成物**：`[eh-patterns §2]` / `[cost-eh §6]`：两端编译器是否接受生成形状、landing pad/异常表、跨 shim/回调、arena 栈展开；win64 W4/W5/W7/W11；macOS arm64 同栈已验证（30 checks/0 fail），跨 switch 失败（134）。
- **状态/出口**：6 个 try 函数寄存器写、574 非立即数全量定性；104 handler 出口分类；574 状态写的结构化；try 区域全量结构化可行性。
- **对象/匹配**：`__BuildCatchObject`/`__BuildCatchObjectHelper` 完整分支；CTA 多 CT/基类/PMD 规则（无样本）；`pmfnUnwind` 析构时机与 SEH4 hook 的唯一 owner；catch 副本析构；`__TI2PAD`。
- **SEH4**：`_EH4_CallFilterFunc` 完整 ABI → **06 canonical 4 参 `call_filter(frame_ctx, uint16_t rec, ep_ea, establisher_ea)`**（当前只核 EBP=EstablisherFrame+call ecx；不保留 3 参版本）；SEH4 state 写；正常 cleanup 11 函数；`0x4F1290` 等价行为；filter 返回值/`__XcptFilter` disposition；39 帧中每个 owner 的三值→11 五值 route 与替换等价性。
- **启动/退出**：08/11 `StartupExceptionPtrRoute`（Keep 主方案/Stub 需等价）两端；正常退出 S0-6A/B（`NormalExitSpecialOverride`，A12）；`_set_se_translator`/`_set_new_handler` 保留/stub；`EncodePointer`/`DecodePointer` shim。
- **07 协同**：安全点、故障帧定位、translator per-thread/调用时机、handler 搜索顺序、continue-execution。
- **AGERC/跨模块**：延后。
- 以上实验**不使用 oracle**；输出为行为/日志/控制流命中/构建产物检查；实验结果写入需求/缺陷/设计复核文档（不在本设计里伪造读数）。

---

## 7. 复用评估

### 7.1 `apps/emulator-lift` 的 `core/seh.*`

| 候选 | 可复用？ | 说明 |
|---|---|---|
| `src/core/seh.h`/`seh.cpp` 的 `Seh` 状态机（`RaiseException`/`RtlUnwind`、沿 `fs:0` 链派发、x86 `EXCEPTION_RECORD`/`CONTEXT` 布局常量） | **不继承为模型；可作参考/07 的素材** | 它明确“宿主不解析 FuncInfo/RTTI/TryBlockMap/HandlerType”，只做 OS 两原语；新方案是构建期解析元数据 + host C++ EH，不是让 guest 跑 EH。其 x86 ER/CONTEXT 布局/样本可作为 **07** 的布局参考；Stage 0 不维护 guest SEH 链；完整集也不走 guest `fs:0`/`RtlUnwind`。 |
| `seh.cpp` 的 `beginRaise` 嵌套限制、`SehStep`、`kSehDispatchEa`/`kSehHandlerReturnEa`、同步泵/`SehBoundary` | **不继承** | 旧 AOT 的同步 SEH 泵/边界模型基于 guest ESP/EBP/逐帧续接；新方案不由 guest 调 EH runtime。`seh_boundary`/`guest_call` 的 retained SEH 帧也不要照搬。 |
| `src/aot/seh_boundary.*`、`aot_run.cpp` 的 `pumpSeh`、旧测试 `tests/seh*.cpp` | **不继承；可参考测试场景** | 旧边界三态/旧测试不是新语义判据；不能把旧测试当 EH 元数据/SEH4 测试。 |
| 旧 AOT 文档 `docs/03-emulator/v13/sync-seh/*`/SCOPE 的“SEH 仅 Quit/硬错误” | **不继承** | 旧裁决/旧状态；新方案需支持 RTTI/SEH4/完整集（或显式 Stage 0 偏差），不能引用旧结论。 |
| 旧实现的反证价值 | **保留** | `pRN+8` 是 state 不是 FuncInfo；`retn` 在 EH handler 中不是调用约定；这些教训影响 02/06 的识别，必须保留。 |

### 7.2 `aot-function-abi-design.md`

- **不作为新需求前提**：其“运行期解析 FuncInfo/TryBlockMap/HandlerType 是非目标”是旧方案立场；本方案是**翻译期**解析 + host EH。
- **可复用的事实/方法**：`retn imm` 的 EH catch 续延不是普通清栈依据；`@seh_probe` 只认 `0x513B90` 的旧做法不能用于新方案（也不应继承）；旧 ABI 的 `retn` 清理推导/降级思路可作为 02/03 的素材，但 EH 续延需单列。
- **不继承**：旧 `%st`/canonical、入口派发表/中段进入、BAIL/HANDOFF、`seh_pump`/同步 SEH 帧、旧 `Conv` 三值、旧 TLS 共享、VEH 只诊断、trampoline 等；旧 AOT 的“SEH 仅 Quit”也不继承。

### 7.3 原型 `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh`

- **可参考/验证过的形态**：`nIPMapEntries=0` 状态槽、`UnwindMap → guard`、`TryBlockMap → host try/catch`、统一 `GuestThrow`、handler 续延；13 组测试/68 断言只证明源码级形态可表达（[prototype §0/§6]）。**注意**：原型用名字比较做匹配，生产必须用 08 `type_match`（A6）；原型没有 07 搜索/`GuestFrameDesc`/`throw_selected`（A1）。
- **不能继承的假设**：手工写 try 范围；只覆盖 4 个函数 + 切片；整帧 blob（这是原型为 EH funclet 做的保守选择，首版可借用，但需明确不是优化结论）；`materialize_catch` 仅 memcpy（未覆盖 `copyFunction`）；无 SEH4/`exception_ptr`/基类/PMD/嵌套/同帧/共享 FI；host 栈保持 OS 栈（未验证 arena 栈）。
- **复用判断**：不直接把原型代码当实现；把它当“形状可行”的证据与测试思想来源（例如 fixture 设计）。

### 7.4 分析脚本/工具

- `.tmp/redesign-verify/{eh-patterns,seh-bridge,cost-eh,rtti-exception,tls-lifecycle}/` 的 parser/扫描脚本是**分析参考**，不是生产管线；生产解析器要重写（带诊断、版本、共享 FI 展开、hidden/chunk 解码、不依赖 `.lst` 文本）。
- 现有仓库 `.lst`/PE 工具（`tools/disasm*.mjs`）可用于取证，不作为运行期依赖。

### 7.5 不继承的旧假设汇总

| 旧假设 | 新设计 |
|---|---|
| 宿主不解析 FuncInfo/RTTI/TryBlockMap/HandlerType（`seh.h` 头注） | 构建期解析；运行期只用生成的 host 表 |
| 运行期 `__CxxFrameHandler3`/`RtlUnwind`/guest `fs:0` 链展开 | 07 驱动搜索（SEH4 filter/foreign translator/`/EHa`）+ host unwinder phase 2；guest EH runtime 由 06 拥有/不生成 |
| guest ESP/EBP/逐帧续接/BAIL/HANDOFF/`seh_pump` | 无 guest ESP/EBP；函数 = host ABI；帧 blob 只为取址/funclet；host 栈在 arena |
| SEH 只用于 Quit、其余硬错误 | SEH4 实际 39 帧；Stage 0/完整集按 §2.8/§3.3；Quit 是 C++ catch 不是 SEH |
| `.lst` 可见计数即全量 / `__catch$`=0 / 无 SEH4 | 用 PE 字节+CHUNK/FUNCTION 重解码；20 `__catch$`；39 SEH4 帧 |
| SEH4 共享 cleanup 可随 handler 一起删 | 27/38 函数内 33 个正常直接 call；必须保留；正常 `__finally`/guest cleanup 由 06 T 翻译（A22） |
| `__SEH_prolog4` 的 frame_size 参数=完整帧 | 参数只是部分；按 body/helper extent 恢复 |
| `__except1/2` 是 filter | 是 FP 数学 helper（5/1 call） |
| 正常退出不会抛异常 | `Command_Exit_Exception` 正常退出是 C++ 异常；Stage 0 需 S0-6A/B |
| `std::exception_ptr` 只见定义/可忽略 | 启动 `_InitBadAllocException` 无条件；由 08/11 `StartupExceptionPtrRoute`（Keep 默认/Stub 等价）决定；`__ExceptionPtr` 独立 guest 对象（A23） |
| 宿主 `type_info`/宿主 catch/`catch(...)` 可代表 guest 类型 | 06 调 08 `type_match`（通用）与 `td_equal`（仅 operator==）；catch-all/HT/EHFlags 由 06；不用宿主 RTTI/`/EHa` |
| `__CxxThrowException` 逐 call 点改即可（或只 visible） | 替换函数本体；覆盖 374/hidden/dual-use |
| VEH/SEH 只诊断、旧 TLS 共享、入口派发表 | 07 单独设计；05/TLS 真线程；函数表 host call |

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 成本引用（[估]，来自 `cost-eh.md`，不是承诺）

| 范围 | 人日 | 引用 |
|---|---:|---|
| C++ EH + SEH4 完整集 A1（元数据→host EH + 39 SEH4 帧 + exception_ptr/PTD 同步；不做整套 CRT 替换） | 50–90（点估 65–75） | `[cost-eh §0/§3]` |
| └ 最小可用集 M（cleanup-only + typed/catch-all + rethrow + 同帧 cleanup+catch；不含 SEH4/exception_ptr/通用 CTA/嵌套） | 30–55（点估 ~40） | `[cost-eh §4.1]` |
| └ SEH4 包 E6（完整） | 6–12（只做 33 cleanup：5–9） | `[cost-eh §3/§4.3]` |
| ├ SEH4 所属 CRT 函数全部替换（方案 C2，额外） | 30–70（且跨 slice） | `[cost-eh §0/§2(c)]` |
| └ 自实现/翻译 guest EH runtime 替代 host EH（方案 B） | 80–150+，低置信度 | `[cost-eh §2(b)]` |
| **Stage 0**（独立早期阶段；含干净退出/启动异常对象；不含基础翻译器/产品验收） | **16–30**（点估 ~20–22） | `[cost-eh §9.4]` |
| Stage 0 与 cost-fault 的关系：只需安全 terminate（约 2–5）；可省其最小集约 7–14 | [估] | `[cost-eh §9.6]`、`[summary §7.1]` |
| 与 07 完整集重叠/合并 | EH 50–90 + fault 40–71，净约 72–151（中位 ~110），重叠 10–18 | `[summary §7]` |

- Stage 0 **不是完整集的预付款**：识别/清单/正常帧/共享 cleanup 分析可复用（粗估 8–15 人日工作量），但 abort/丢弃策略要返工；完整集仍按 50–90 量级准备（`[cost-eh §9.4]`）。
- 成本口径不按运行期可达性打折；本设计不重估这些数字，只引用。
- **与 08/07 的成本边界（review-b M18）**：06 的 50–90 含 EH runtime/SEH4/异常对象/catch 匹配/`exception_ptr` 接口与 PTD 同步接口；07 的 40–71 含 fault/translator/SEH4 接口，二者重叠 10–18 已在摘要列出；08 的 8–19 以其 `exception_ptr` 对象模型/类型匹配/集成验证为主，与 06 的接口/验证不重复计入（06 不把 08 的对象模型实现算入自己的 50–90）；10/12 的 runner/记录模板不计入 06。

### 8.2 未决事项（不替父级/用户裁决）

1. **Stage 0 是否作为首阶段**：本文已给独立可交付的 Stage 0 设计；是否首阶段/是否在 Stage 0 后投入完整集由父级/用户按预算决定。Stage 0 的 16–30 与完整 50–90 是两条范围组合，不是简单相加。
2. **正常退出 `Command_Exit_Exception`**：S0-6A（接受退出即 abort）vs S0-6B（特判/最小 host try-catch，0–3 人日，需实验验证对象/清理）；若已知验证路径含退出，必须先裁决/实验，否则会被掩盖。
3. **SEH4 路线**：per-owner T（翻译）/R（11 替换）/A（abort）与整体预算；完整集是否全翻译、替换哪些 owner（`_setlocale`/`_printf`/stdio/RTTI/ConcRT）；`___tmainCRTStartup` 帧保留/替换；AV/FP filter 的对外行为是否要求与 target 一致。
4. **完整集范围/排期**：是否先 M（30–55）后 F（50–90）；是否把 `exception_ptr`/`current_exception`/PPL 条件路径/嵌套/handler 出口纳入首版；CRT 替换是否采用（额外 30–70）。
5. **07 的 fault/translator 边界**：是否保留 translator/`catch(SE_Exception)` 错误恢复；A1 搜索/`throw_selected`/`call_filter` 接口与 C++ typed catch 停止条件（P0-4）；故障帧安全点/continue-execution 可行性；Stage 0 是否接受裸崩溃或花 2–5 人日安全终止。
6. **08 的 `exception_ptr`/RTTI 范围**：`StartupExceptionPtrRoute`（默认 Keep）；`current_exception` 默认 N gate/G/H 与 PTD 同步；RTTI 函数替换对 SEH4 AV filter 的影响；`raise_cxx_from_record` 的 G/H gate（A32）。
7. **11 的 CRT 归属**：EH runtime 由 06 实现（A21，已关闭“谁实现”）；11 五值 route 的实际填写/owner；哪些 SEH4 owner 替换；`terminate`/`_inconsistency`、`_setlocale`/`_printf` 等是否保留 guest 实现。
8. **两端栈实验**：win64 W1–W12（尤其 W4/W5/W7/W11）、macOS arm64 已做同栈/跨 switch 负面对照；host 栈在 arena 的最终选择影响 EH 可行性。
9. **FP 模型/`__XcptFilter`**：09 的 FP 语义/码表与逐码 disposition；`__except1/2`/`___set_fpsr_sse2` M1/M2 route（A17）；`__XcptFilter` 11 T(full)/06 调用。
10. **AGERC/跨模块**：延后；不把 AGE 估算外推。

### 8.3 需实验/验证项（不使用 oracle；存档已知路径）

**P0 去风险（建议前置，具体排期由父级）**：
1. 两端生成物形状：低层 C++ 的 `try/catch`/RAII/guard + 跨 shim/回调的 host unwinder；检查 `.pdata`/DWARF/LSDA；`noexcept`/`catch(...)` 边界；win64 表驱动 SEH vs host C++ EH 的实际编译。
2. 栈：win64 W4/W5/W7/W11（arena 栈上的 C++ EH/SEH? host 栈/回调/跨 switch）；macOS 同栈/跨 switch 已知；确认 host 栈在 arena 时生成函数 EH 行为。
3. 状态数据流：75 个 try 函数全量 CFG + 状态传播 + 结构化试验；6 个寄存器写 + 574 非立即数全量分类；104 handler 出口分类。
4. SEH4：`_EH4_CallFilterFunc` ABI；SEH4 state/scope 结构；14 filter 返回值；`0x4F1290` 等价/钩子归属；39 owner 的路线实验（注入 record/异常）。
5. 对象/类型：`__BuildCatchObject` 分支；catch copy/dtor（bad_alloc）；CTA 多 CT/PMD（若纳入）；`pmfnUnwind` 与 SEH4 hook 唯一 owner。
6. 07 协同：fault 在故障帧安全点→host 展开；translator 调用时机；SEH4 filter 优先于 translator；`_set_se_translator` 仅主线程/worker NULL 的运行期确认（`[tls-lifecycle §2]`）。
7. 启动/退出：`_InitBadAllocException` 保留/stub；S0-6B；`EncodePointer`/`DecodePointer`；`_set_se_translator`/`_set_new_handler`。
8. 正常路径：`_setlocale`/`_printf`/`_fflush`/`__onexit` 等 SEH4 正常 cleanup；RTTI Live2D 正常路径；Stage 0 帧/局部偏移回归。

**已知路径**：每个阶段至少验证“正常启动→已知测试路径→正常退出/终止”的端到端路径；错误路径（BMP/AGF/压缩、分配失败、RTTI 失败、硬件 AV/FP）在 Stage 0 应终止、在完整集按模式矩阵；不要靠正常路径 0 命中证明错误路径不存在（`[cost-eh §9.2]`）。

### 8.4 建议实现顺序/切片（不承诺日期；对应 `[cost-eh §3/§4]` 的 E/S0 包）

1. **识别/清单**（E1/S0-1）：消费 02 的 EH 窗口/归属 + 语义解析器 + manifest + 诊断；Stage 0/完整集共用。
2. **正常帧/prologue/epilogue lowering**（S0-2/E3 前置）：03 按 06 plan 生成标准/pro3/SEH4/inline 的帧 shape；frame extent；Stage 0 与完整集共同基础（L4）。
3. **Stage 0 终止桩/正常 cleanup 保留/启动对象模型/正常退出**（S0-3/S0-4/S0-5/S0-6）：按 §3.1。
4. **完整集元数据/状态/结构化**（E2/E3）：状态数据流、try 区、handler 分类、guard。
5. **异常对象/类型匹配/copy/dtor/rethrow/嵌套/同帧**（E4/E5）。
6. **SEH4 T 路线**（E6）：scope/filter/cleanup/共享 handler/`0x4F1290`；`GuestFrameDesc`/`call_filter`/`throw_selected`（A1）；per-owner 三值→11 五值对齐（A21）。
7. **`exception_ptr`/启动对象模型/PTD 同步**（E7；08/11 主导；`__ExceptionPtr` 独立对象 A23）；**宿主 ABI/两端**（E8）与测试/文档（E9）。
- 顺序可在 Stage 0 后先做 M（cleanup-only + typed/catch-all + rethrow + 同帧）再补齐；是否选 Stage 0 首阶段/是否做 M/F 由父级裁决。

### 8.5 主要风险表

| 风险 | 影响 | 缓解/需实验 |
|---|---|---|
| CFG/状态不可结构化 | host try/catch 无法表达 guest try 区；完整集 E2/E3 成本上移 | P0 全量结构化试验；不可结构化 → abort/备选 landing-pad（不默认） |
| handler 出口 104 未分类 | 生成出错的续延/清理；运行时错跳 | 先分类再生成；未知 abort；用样本验证 |
| SEH4 正常 cleanup 误删 | `_setlocale`/`_printf` 等正常清理丢失 | Stage 0 保留 33 个直接 call；11 个无 call 函数逐个确认 |
| `0x4F1290`/`SE_Exception` 钩子与 host 生命周期双析构/漏析构 | 对象/资源语义错 | 唯一 owner 规则 + 注入测试；T 路线禁用钩子 |
| `copyFunction`/`__BuildCatchObject` 规则未完整逆向 | 按值 catch 错误/漏析构 | 逆向/实验；非 simple/无 copyFunction 先 abort |
| 两端 host ABI/arena 栈 EH 未验证 | 生成物无法展开/跨回调失败 | W4/W5/W7/W11 + macOS 已做同栈；负面对照 |
| 07 安全点不在故障帧 | 内层 SEH4/C++ handler 被跳过 | 接口约束；实验验证；否则显式不支持 |
| `exception_ptr` 启动无条件 + 08/11 归属未定 | 启动失败/对象语义错 | 保留优先；stub 需 08/11 等价；两端验证 |
| 正常退出 Stage 0 abort | 已知路径含退出时失败 | S0-6A/B 裁决与实验；提前告知 |
| 成本/排期低估（`cost-eh` 中低置信度） | 50–90 上界/缓冲 | 按 `[cost-eh §5.3]` 上界+缓冲；P0 去风险 |
| AGERC/跨模块 | 未纳入清单/跨模块类型/异常传播 | 延后；不把 AGE 结论外推 |

---

### 附：本文明确遵守的边界

- 只写 `06-eh-seh.md`；不改 `2026-12-17-lift-verification/`、方案/审计、`apps/**`、`tools/**`、`corpus/**`、`data/**`。
- 不设计 07 的捕获/translator、08 的 RTTI/exception_ptr 实现、11 的 CRT 总策略、03 的指令生成、05 的线程栈、02 的 ABI 推断、09 的 FP 语义、10 的 shim；只在 §4 列接口与 `待其他模块确认`。
- 不把旧 AOT/原型的实现当新需求；复用/不继承见 §7。

---

## 9. 2026-12-17 复核修订（RESOLUTIONS A1–A32 / review-a / review-b）

> **范围**：只修改本文件 `06-eh-seh.md`；不改其他模块/归档/方案/代码；未构建、未跑全量测试、未 commit、未起子代理。
> **依据**：`RESOLUTIONS.md`（父级裁决）+ `review-a.md`（01–06）+ `review-b.md`（07–12）+ 核实报告。以下列处理/裁决与仍待确认；与 `RESOLUTIONS.md` 冲突之处以 `RESOLUTIONS.md` 为准。

### 9.1 已处理的复核项 / 裁决

| 复核项 / 裁决 | 本文件处理 | 落点 |
|---|---|---|
| **A1**（review-a H1；review-b H2）：搜索先于展开、frame 描述符链 | 采用 07 模型：06 生成/登记 `GuestFrameDesc`/`GuestFrameNode`，提供 `foreign_eligible`/`call_filter`/`throw_selected`；07 驱动 `guest_dispatch_search(view)`；06 提供 `throw_selected(handler_id, view)`、`cpp_exception_view()`；删除 `raise_foreign` 入口（不作替代路径）；08/10 引 `GuestExceptionView`；§3.7 重写为“搜索→展开”。 | §3.2.1、§3.7、§4.2、§4.3、§4.5、§4.6 |
| **A2**（review-a H7）：fault 记录统一 | 删除 06 自有 `FaultInfo`/`ForeignRecord`；只引用 07 的 `FaultRecord`/`GuestExceptionView`；Stage 0 硬件 fault 用 07 `terminate_guest_fault(record, "stage0")`；06 的 `stage0::terminate` 只处理 guest throw/未被替换的 guest EH runtime 入口。 | §1.2、§3.1.2、§3.7、§4.5、§4.6 |
| **A6**（review-a H6；review-b H3）：`type_match` | 通用 catch/CTA 匹配改为 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`；`td_equal`（TD+9）仅用于 `FindHandler` 异常规格/`operator==`；catch-all/HT/EHFlags 仍由 06；`___TypeMatch` 为 11 R(08)/08 helper canonical。 | §2.3、§2.7、§3.2.4、§3.8、§4.6 |
| **A9**（review-a H10）：PTD / 每线程状态 | PTD 归 11/guest CRT；05 提供 `GuestThreadCtx::eh_state*`/`fault_state*` 槽；06 在 `eh_state*` 放 `EhThreadState`，07 在 `fault_state*` 放 `ThreadExceptionState`；06 的 PTD 字段读写经 11 accessor；删除“05 建 PTD/EhThreadState”措辞。 | §3.5、§4.4、§4.6 |
| **A12**（review-a M8）：正常退出唯一数据项 | 06 定义唯一 `NormalExitSpecialOverride`（call_ea 0x4123C4 + owner 0x412290 + handler 0x413551 + Stage0 disposition + enabled）；11 的 `CrtCallOverride` 引用、03 消费、12 验证、01 接缝；删除 `ThrowPlan.exit_normal`（不再有第二真源）；S0-6A/B 仍待决。 | §2.9、§2.10.2、§3.1.1、§4.1 |
| **A13**（review-a M9）：启动 exception_ptr 单一 route | 由 08/11 给出唯一 `StartupExceptionPtrRoute {Keep, Stub}`（默认 Keep）；06 的 `Stage0Disposition` 从它派生（Keep→RetainStartupModel / Stub→StubStartupModel），01/12 同源；06 不独立裁决。 | §2.9、§2.10.1、§3.1.1、§4.1、§4.6 |
| **A15**（review-a M6、L4）：EH 窗口发现/归属 | 02 负责发现/归属 EH handler/chunk/funclet/owner/parent/alias/non-callable window；06 只消费并按 EA 关联，补 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 的 role/exit/state/try；不再重复发现入口/窗口；prologue/epilogue 帧 shape 由 03 按 06 plan 生成（06 给语义保弃）。 | §1.1、§1.2、§2.1、§2.2、§2.5、§4.1、§4.6 |
| **A17**（review-a M4；review-b M4/M13）：FP/SEH4/CRT route | 默认 M1：`__except1/2`/`__raise_exc*` 由 09/11 R(09)、不生成；直接到达 trap/terminate；M2 才 T；`__XcptFilter` = 11 T(full)+09 码表+06 调用；`___set_fpsr_sse2` 按 11/09 route（M1 不生成/帧消失，M2 T 带 AV/ILL filter）；06 的 per-owner 表登记消失/保留；不再无条件“保留 `__except1/2`”。 | §2.8、§2.9、§3.3.3、§3.9、§4.6 |
| **A20**（review-a M5）：loader entry / DllMain 边界 | 新增 §3.11：entry/DllMain 是普通 host 调用；完整集同线程 guest 异常可沿 guest 调用链传播、loader 不 catch、不吞、不转成 LoadLibrary 普通失败；未处理则 07 终止；Stage 0 一律 terminate；01 只接接缝/loader lock RAII。 | §3.11、§4.6 |
| **A21**（review-b M1）：三值→五值、EH runtime owner | 06 的 `EhOwnerRoute {T,R,A}` 映射 11 五值 `CrtRoute {T,R,F,S,Abort}`（T→T、R→R/F/S、A→Abort）；11 五值为真源；**06 拥有 EH runtime 实现**（`eh_runtime`/`__CxxThrowException`/异常对象/匹配/SEH4）；`__CxxThrowException` = 11 R(06)；删除“EH runtime 待 11”。 | §2.8、§3.2.1、§3.9、§4.1、§4.6 |
| **A22**（review-b M2）：SEH4 正常清理 vs 对象析构钩子 | SEH4 正常 `__finally`/guest cleanup 由 06 T 翻译；异常对象销毁的 host 生命周期由 06 唯一 owner（`___DestructExceptionObject` route R(06)，T 路线不生成/不调用该钩子）；07 只保证 view/code/搜索；`0x4F1290`/`_EH4_*` 不生成；07 §3.5.6 与此对齐。 | §3.3.2、§3.4.2、§3.8、§4.6 |
| **A23**（review-b M3）：`__ExceptionPtr` 独立对象 | `__ExceptionPtr` 是用 `CT.copyFunction` 独立复制的 guest 对象，不是 06 的 thrown-object/`ExceptionState`；06 不替它释放；08/11 负责独立对象模型；06 的 `on_exception_copy/release` hooks 仅在 current_exception G/H 或显式 host exception_ptr 引用时使用；启动 Keep 对象模型不变。 | §2.10.1、§3.4.2、§3.5、§4.3、§4.6 |
| **A30**（review-a L5；review-b M14）：`-fno-exceptions` / Stage0 | Stage 0 生成 TU 默认关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`，按 12 B8）；仅 S0-6B 显式单函数/TU 子配置保留最小 host try；完整集/可传播 guest 异常的生成函数不得 `-fno-exceptions`；`T-EH` 判据为无 host C++ EH landing pad/异常处理器，不是无 unwind 表。 | §3.1.2、§3.6、§3.10、§4.6 |
| **A32**（review-b M22）：`raise_cxx_from_record` | 06 定义 `eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view)`（解析 `EHExceptionRecord` 的 C++ code/magic/object/TI 并构造 `ExceptionState`/`GuestThrow`）；**仅 G/H/显式 host exception_ptr 支持时提供**；默认 `current_exception = N` 不提供，07 的 `RaiseException(0xE06D7363)`、08 的 G/H 重抛、11 的 `_RethrowException` 必须显式 gate；未提供时到达 terminate。 | §3.4.1、§3.5、§4.3、§4.6 |
| **L2**（review-a）：EH runtime/translator canonical ABI | 在 §4.6 02 行明确要求 02 给出 `__CxxThrowException@8`、`_set_se_translator`、translator、`RaiseException` 等 canonical ABI 条目；06/07/11 引用同一 `AbiId`（具体条目由 02 填）。 | §4.6 |
| **N8**（review-a/review-b 命名）：`EhThreadState`/`ThreadExceptionState`/`exception_slot` | 按 A9 统一：06 `EhThreadState` 放 05 `eh_state*`；07 `ThreadExceptionState` 放 `fault_state*`；PTD 归 11/guest CRT；`05` 不再保存 06/07 异常状态本体。 | §4.4、§4.6 |
| **review-a S15 / review-b S15**：06 仍写 EH runtime 待 11 | 删除；A21 明确 06 拥有 EH runtime 实现。 | §1.2、§3.9、§4.6 |

### 9.2 未处理 / 不适用于 06 的复核项

- **review-b M8**（04/03/11 的 memory helper `mem::copy`/`move`/`fill` 命名与 overlap）不涉及 06，本文件不改。
- review-a M1/M2/M3/M7/M10/M11/M12、L1/L3/L6 与 review-b M5/M6/M7/M9/M10/M11/M12/M15–M17/M19–M21 等不涉及 06 的语义/接口，未在本文件改动（按 RESOLUTIONS 由对应 owner 处理）；review-b M18 的 06 侧成本边界已在 §8.1 补明（08/07/10/12 侧仍由各自文档处理）。
- **review-a L4** 的 03 侧措辞（03 §4.4 的“由 03 还是 06 主责”）属于 03 文档；06 已在 §2.1/§2.2/§4.6 明确“03 按 06 plan 生成帧 shape、06 给语义/保弃”，需 03 侧同步关闭该开放项。
- **review-a H2/H3/H4/H5/H8/H9/H11/H12、review-b H1/H4/H5/H6** 等不涉及 06（或已由 A1/A2/A6/A9/A21 在本文件落实）。

### 9.3 仍待确认（不替父级/用户裁决）

1. **S0-6A/B**：正常退出接受 abort vs 特判/最小 host try（`NormalExitSpecialOverride` 数据已就绪；enabled 由裁决/实验定）；Stage 0 是否首阶段仍待用户。
2. **A1 的 C++ typed catch 停止点**：07 的 `search` 目前只选 SEH4 filter/foreign translator/`/EHa` catch-all；若“内层 C++ typed catch + 外层 SEH4 filter”组合出现，搜索停止条件需 07/06 按 P0-4 确认（本文件不新增第二套搜索接口）。
3. **`_EH4_CallFilterFunc` → `call_filter` 完整 ABI**（当前只核 EBP=EstablisherFrame + `call ecx`）；`ContinueExecution`/resume 与 filter 逐码 disposition（`__XcptFilter`）由 07/11/09 的 P0 落地。
4. **SEH4 per-owner route**：11 五值表的逐 owner 填写/SEH4 R/F/S 选项；`___set_fpsr_sse2` M1/M2；`__XcptFilter` 逐码 disposition（11 T(full)+09 码表+06 调用）。
5. **对象/类型细节**：`__BuildCatchObject`/`__BuildCatchObjectHelper` 完整分支；`ct.copyFunction`/simple/PMD 样本；`__TI2PAD`；`0x4F1290` 钩子与 host 生命周期无漏/双析构的注入验证（A22 已定唯一 owner，行为仍需实验）。
6. **`__ExceptionPtr`/`current_exception`**：默认 N gate；G/H 支持范围、`raise_cxx_from_record` 的 gate 与 `guest_record` 物化/生命周期（A32/A23）；`StartupExceptionPtrRoute` 的 08/11 实际取值（默认 Keep）。
7. **handler 出口 104 个、574 非立即状态写、6 个 try 函数常量传播**：完整集实现前需全量分类/实验（既有 `[待核]`，不因本次修订改变）。
8. **两端 host ABI/arena 栈**：win64 W4/W5/W7/W11、macOS 同栈/跨 switch 已知；07 的搜索/安全点/record；Stage 0 是否接受裸崩溃或 2–5 人日安全终止。
9. **AGERC/跨模块**：本轮延后；不把 AGE 的 544 FI/817 函数外推。

### 9.4 一致性说明

- 本次修订未发现 `RESOLUTIONS.md` 与归档/核实证据冲突的条目；对仍无法由现有证据闭合的项，均保留在 §9.3/§4.6 的 `待确认`，未静默裁决。
- 本文件只改 06；07/08/10/11/12 的对应段落仍需各自 owner 按 RESOLUTIONS 同步（例如 07 §3.5.6 对齐 A22、07 §3.5 对齐 A1、08 §3.2/§3.3 对齐 A6、10 §4.3 引 `GuestExceptionView`）。
- 本文件仍遵守原边界：不设计 07 的捕获/搜索驱动/translator、08 的 RTTI/`exception_ptr` 实现、11 的 CRT 总策略、03 的指令生成、05 的线程栈、02 的 ABI 推断、09 的 FP 语义、10 的 shim；只定义接口/约束与本模块设计。

### 9.5 review-a-post 追加修订（P1/P2/P3，2026-12-17）

| 追加项 | 处理 | 落点 |
|---|---|---|
| **P1 `call_filter` 4 参 canonical** | 确认并统一采用 **4 参**：`int (*call_filter)(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`；`rec` 是当前 `GuestScopeDesc` 的 scope record 索引（`uint16_t`）。**06 是 `GuestFrameDesc`/`GuestFrameNode` 的唯一定义者**；07 将把它的 3 参签名/调用改为该 4 参，并删除 07 内重复定义的 `GuestFrameDesc`/`GuestFrameNode`。06 文档中所有 `call_filter` 定义/调用/示例（§3.3.2、§3.7.2、§4.2、§6.4、§9）一致为 4 参，不保留 3 参版本；`GuestExceptionView` 仍只用于 search/`throw_selected`。 | §3.3.1、§3.3.2、§3.7.2、§4.2、§6.4、§9.1 |
| **P2 `type_match` 传 HandlerType EA** | `EhHandler` 新增 **`handler_type_ea`**（`HandlerType*` EA；`adjectives@+0`/`pType@+4`）；06 所有 CTA/catch 匹配例子/伪代码改为 `rtti::type_match(handler.handler_type_ea, ct_ea, thrown_ti_ea)`，**不再传 `handler.pType`（TypeDescriptor 地址）**；`handler.type_desc`（`pType`）只用于 catch-all 判零/诊断。08 将明确其 `type_match(g32 ht, g32 ct, g32 ti)` 的 `ht` 是 `HandlerType*`。 | §2.3、§2.7、§3.2.4、§3.8、§4.1、§4.6、§9.1 |
| **P3/P5 未对齐引用核查** | 06 正文**没有** `FaultClass`/`FaultPolicy`/`state_thunk`/`FaultSite`/`GuestStateSnapshot`/`FaultAccessClass` 的引用；不存在未对齐引用。06 只引用 07 的 `FaultRecord`/`GuestExceptionView`。若将来需要引用，canonical 名为：**`FaultClass` 归 07（Guest/Host/StackGuard/Unknown）**、**04 的页/访问分类为 `FaultAccessClass`**、**`state_thunk(FaultSiteId, GuestStateSnapshot*)` 归 03 的调度器（07 调用）**；06 不重复定义。 | §4.5、§9.1、§9.3 |

**说明**：本轮只修订 `06-eh-seh.md`；07/08 对应段落由各自 owner 按 P1/P2 同步（07 删除重复的 `GuestFrameDesc`/`GuestFrameNode` 并改 4 参；08 明确 `type_match` 的 `ht`=`HandlerType*`）。
