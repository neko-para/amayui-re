# 新 lift 技术方案设计复审（R1）

> 注：报告中的一次性分析脚本、工作上下文与生成物是 2026-12-17 的临时验证资料，未入库；相关路径仅记录当时使用位置。

- 评审对象：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（下称“方案”）
- 性质：独立设计复审（只读）；不构建、不跑全量测试、不提交、不改产品/文档；本会话未开子代理。
- 日期：2026-12-17。

## 结论一句话

方案的**核心路线**（按 C++ 可见语义翻译成低层 C++，函数是真正的 host 函数，异常交给宿主 ABI/unwinder）**没有发现必然自我否定的结构性错误，可以保留**；但**当前文本还不是可实施的合同**：程序装载/启动、函数 host ABI/签名、函数地址表与 shim 句柄、C++ EH/SEH 翻译机制、验收基线等关键面没有定义；并且我对目标二进制 `.lst` 的只读抽查已经直接挑战方案的两个前提（“异常只在标准库/非 C++ SEH 除 Quit 外无需支持”和“唯一简单线程/固定模块集”）。因此**不能按“只想改措辞、策略原样通过”直接放行到原型生成**；需要先做一批 A 类补充，并对 B 类前提给出判定。判据是下面 §4/§5/§6，不是“方案读起来顺”。

---

## 1. 方法与范围

### 1.1 已读

- 审计时的共享上下文/二进制基线/纪律（当时工作区文档，未入库）。
- `docs/05-redesign/2026-12-17-lift-technical-plan.md`（方案）
- `docs/05-redesign/README.md`
- `docs/03-emulator/v13/README.md`、`docs/03-emulator/architecture.md`、`AGENTS.md` §12（只作为历史坑/边界线索，未当成本方案的 premise）
- `apps/emulator-lift/src/core/shims.h`（只用于看“现有 shim 接口形状与衔接成本”，旧模型不作为设计前提）

### 1.2 只读抽查（`[已核]`，但不是完整二进制核实）

目标语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`。执行的是只读检索与函数归属解析；**完整函数/数据清点、唯一函数数、可达性仍由二进制核实代理负责**。

| 检索/读数 | 结果 | 说明 |
|---|---:|---|
| `rg -c 'jmp\s+ds:jpt_'` | 56 | switch jump table（例：`0x418BC7 jmp ds:jpt_418BC7[esi*4]`，函数 `sub_418B90`） |
| `rg -c 'call\s+__CxxThrowException@8'` | 288 | C++ throw 站点 |
| `rg -c '___CxxFrameHandler3'` | 467 | 引用/标签数，**不是唯一函数数** |
| `rg -c 'call\s+__alloca_probe'` | 39 | 例：`0x401116`（`sub_401100`）、`0x43EA07`（`sub_43E9F0`） |
| `rg -c 'FUNCTION CHUNK'` | 1832 | IDA 函数 chunk 标记；多数可能为 EH funclet，需分类 |
| `rg -c 'proc near'`（解析脚本） | 3810 | `.lst` 的函数起点标签数（含碎片，不等于权威函数数） |
| `rg -c 'CreateThread'` / `'__beginthreadex'` | 6 / 2 | 含 `.data`/`.idata` 名称；**call 站点**见 §3 F3 |
| `rg -c 'LoadLibraryA'` / `'LoadLibraryW'` / `'GetProcAddress'` | 26 / 5 / 38 | 含 `.data`/`.idata` 名称；call 站点是子集 |
| `rg -c 'TlsGetValue'` / `'TlsSetValue'` / `'TlsAlloc'` | 4 / 5 / 4 | 含定义/导入名；需按调用点复核 |
| `rg -c 'Concurrency::'` | 2385 | 大量 ConcRT/并发库符号（不等于都可达/都执行） |
| `rg -c 'jmp\s+ds:jpt_'` 之外的 `_except_handler3` / `_except_handler4` | 0 / 0 | 仅“按这些名称检索”为 0；不等于不存在其他 SEH/filter 形态 |
| `catch(...)` 注释 | 106 | IDA `.lst` 注释数，非唯一 catch 块 |
| `catch(T)` 注释中的自定义类型 | 见 F2 | `SE_Exception` 20、`BadAlloc_Exception` 19、`Command_ShowMessage_Exception` 9、`ATL::CAtlException` 9、`Generic_Exception` 3 等 |

脚本（只读输入）：
- `docs/05-redesign/2026-12-17-lift-plan-audit/tools/review-r1-fnlookup.mjs`：按 `.lst` 的 `proc near` 起点找给定 EA 的最近外层函数。
- `docs/05-redesign/2026-12-17-lift-plan-audit/tools/review-r1-catchtypes.mjs`：抽取 `.lst` 中 `catch(...)` / `catch(T)` 的类型与注释数。

函数归属/调用方交叉核对：
```
node tools/disasm-fn.mjs callers 0x412290
node tools/disasm-fn.mjs callers 0x48E730
node tools/disasm-fn.mjs callers 0x4539B0
node tools/disasm-fn.mjs callers 0x4025F0
node tools/disasm-fn.mjs callers 0x4B5CF0
```
读数：`sub_412290` 与 `sub_48E730` 均由 `_WinMain@16` 直接调用；`sub_4539B0` 无直接 caller，但有“取址证据”指向 `sub_412290`；`sub_4025F0`/`sub_4B5CF0` 在直接 call 边上可追到 `sub_402650` / `sub_406CE0`，但**到 `_WinMain` 的完整可达性仍 `[待核]`**（工具明确说闭包只是下界，动态分派未计入）。

### 1.3 没做什么

- 没有构建 `apps/emulator-lift`、没有跑 CTest、没有修改产品/文档/语料、没有提交。
- 没有把旧 AOT/interpreter/v13 结论当作本方案的正确性前提；旧文档只用于提示“已知坑/接口形状”。
- 没有做完整二进制形态核实（唯一函数数、所有间接目标、完整 EH 元数据、所有模块/导出、运行期线程数等）。本报告的二进制读数均为**抽查**，可与二进制核实代理的结果交叉核对；冲突时以完整核实为准并显式记录差异。

---

## 2. 先给结论：五项链能否同时成立

用户点名要核的五项链，逐项判定如下（这是本方案最核心的结构问题）：

| 项 | 我的判定 | 条件/问题 |
|---|---|---|
| 4G 基址 + 32 位 handle | **可以**，但必须补地址空间布局 | 基址要 4G 对齐；模块/全局/堆/栈/TLS/shim 句柄在同一扁平空间如何分配必须先定义。模块应落在原 EAs（否则 .data/vtable 里的绝对地址全错）。 |
| host 栈指针指向 4G 区域 | **不必，且当前写法有风险** | 只为“取本地变量地址→低 32 位 handle”而把宿主栈搬进 arena，可用“显式把 guest 可见对象物化到 arena”替代。宿主栈进 arena 会牵涉 TEB 栈界/栈探测（如 `__chkstk` 类生成物）、guard page、宿主线程栈、异常展开等平台假设；而且 64 位宿主返回地址会**物理上**落在 guest 4G 内存里，与 §1.1 的“不把 64 位宿主指针存进 guest 内存”字面冲突。详见 F5。 |
| 取 host 地址低 32 位作 handle | **只在“对象确实在 4G 对齐 arena 内”的子集成立** | 若对象显式物化到 arena 且基址 4G 对齐，可行。但**函数句柄**不是 host 函数地址的低 32 位；shim、Win32 HANDLE、模块句柄、堆分配句柄是不同命名空间。必须分开命名，不能都叫 handle。 |
| host ABI 参数/返回值 | **当前文本不成立/未定义** | “calling convention 属性”不等于“host 函数签名”。host x64 ABI 分整数/浮点/结构体/sret/可变参；未知间接调用处必须在编译期选出正确的 host 函数类型；与 §1.9 的“翻译器不以理解 C++ 类型为输入”直接冲突。见 F1。 |
| 异常由宿主 unwinder 展开 | **在 host 函数/host shim 帧上成立；但当前异常边界不覆盖目标** | 宿主 unwinder 能处理宿主 C++ EH；但目标有自定义 C++ 异常、`_set_se_translator` + `SE_Exception` 的 SEH→C++ 翻译、`catch(...)`；宿主 SEH 硬件异常不会自动变成 guest 的 `SE_Exception`。见 F2/F7。 |

**结论**：五项链在**修改后**可以成立（推荐：宿主栈留在 OS 栈、guest 可见对象显式物化进 arena、明确 ABI 签名合同、宿主 unwinder 只承担 host C++ EH，guest SEH/异常转换单列设计），但**按当前文字不能无条件同时成立**；其中“宿主栈进 arena”建议直接撤回，而不是验证到能用为止。

---

## 3. 发现（按严重度）

标记：`[已核]` 来自上面只读抽查/方案原文；`[待核]` 需要完整二进制或运行期/编译实验。

### S1：阻塞原型 / 可能改方案范围的发现

#### F1（S1，逻辑矛盾，B 候选）host ABI 的“函数签名”没有定义

**现象（方案原文）**
- §1.2：按调用点分析参数位置/返回方式/栈清理，lower 成 host ABI 调用；“分析结果是函数的调用约定属性”。
- §1.9：翻译器不以理解 C++ 类型/对象布局为输入；访存按字节，调用按 ABI。
- §1.5：未知间接目标运行时用 guest EA → native 函数指针的机械查表；调用本身是 host ABI 调用。
- §1.8：每个 guest 函数 → 一个 host ABI 的 C++ 函数。

**为什么是逻辑矛盾**
1. host ABI 不是“calling convention 名字”一件事：还至少要确定每个参数的**机器类**（整数/指针/浮点/结构体）、参数个数、返回值类、是否有隐藏 sret 指针、是否可变参。MSVC x86 的 `int`/`float`/结构体参数/返回值与 host x64 的寄存器/栈分配并不相同（这里不展开具体寄存器表，属 host 编译器 ABI 细节，`[待核]` 由工具链实测）。
2. 对**未知间接调用**（`call [eax]` / vtable / 函数指针 / COM），调用点必须在编译期选择“以什么 host 函数类型调用”。函数地址表只给出 `native function pointer`，它没有签名；若用错误的 host 类型 cast 后调用，在宿主 C++ 中是 UB，宿主编译器可以按错误签名生成代码。
3. 同一 guest 函数可能有多个调用点，调用点推断与函数体推断必须一致；没有直接直呼者、参数未使用、参数按地址使用、可变参、仅通过回调进入的函数会破坏“按调用点推断”的闭合性。
4. 方案没有定义**“每个 guest 函数的 host 签名”**如何建立、如何保证 callee 与所有 caller 一致、查表时如何校验。只有“调用约定属性”是不够的。

**目标里的现实证据（`[已核]` 抽查）**
- `wsprintfA` 是可变参 Win32 导入，在 `.lst` 中大量出现（例：`0x4016AF`、`0x401857` 等）。
- 存在把导入函数地址取出后**间接调用**的形态：`sub_48C950` 内 `0x48CC3B mov edi, wsprintfA`、随后 `call edi`。这同时踩到：函数指针句柄、可变参调用 lowering、shim 边界。
- `_sprintf_s` 调用也非常密集（`.lst` 检索 250 条时几乎全是它）；如果它是静态链进目标的 CRT（`[待核]` 是否在镜像内定义），那么连“把 CRT 换成 host 运行时”也不能消除 guest 侧可变参 call site 的 lowering 问题。

**影响**
- 不是“某个函数难翻译”，而是 §1.2/§1.5/§1.8/§1.9 之间的核心合同缺失：不补它，任何带间接调用、回调、可变参、sret/浮点返回的业务函数都无法保证正确，原型即使能编译也可能静默错。

**建议（不裁决方案）**
- 在方案里新增“host 函数签名/ABI”定义，至少三选一：
  (a) **全程序签名/ABI 推断**：从调用点 + 函数体 + 回调/API 声明建立每个函数的参数/返回类，做跨调用点一致性检查；不可判定处 fail。
  (b) **规范 lifted ABI 兜底**：参数/返回统一走 guest 可表示的槽位/arena 参数块，只在 ABI 已知处优化成 typed host call；这能统一处理未知间接调用与可变参，但部分收窄“每个参数都是 host ABI 参数”的字面承诺。
  (c) **混合**：明确哪些函数/调用点可 typed，哪些走 canonical；表项带 ABI 标签。
- 明确 sret、float/double 返回、结构体按值、`__fastcall`/`thiscall`、`ret n`、可变参的 lowering；把“一致性检查”变成生成期硬闸。
- **归类**：B 候选（逻辑上对“所有 guest 函数都是真 host ABI 函数”的反证）；若接受 (b)/(c)，可归入 A（细化/加边界），整体翻译路线不变。

#### F2（S1，前提被静态证据挑战，B 候选）异常不是“只在标准库”，而且目标使用 SEH→C++ 翻译

**方案原文**
- §1.6：“目标二进制里预期只有 C++ 库/标准库使用异常，且是高度规范化、固定化的代码”；“非 C++ 的 SEH/硬件异常……除 WndProc 的特殊退出路径（Quit 路径）保留支持外，其余触发即 crash”。
- §3.1.1：要求清点“异常只在标准库是否成立”。

**静态证据（`[已核]` 抽查）**
1. **游戏自身有自定义 C++ 异常类型并被 catch**（不是只有标准库/CRT）：
   - `catch(Command_ShowMessage_Exception)`：例 `0x40F6FF`、`0x410CF5`、`0x411323`、`0x413568`；
   - `catch(Command_Exit_Exception)`：`0x413551`；
   - `catch(Command_Type_Exception)`：`0x4135C1`；
   - `catch(BadAlloc_Exception)`：`0x4137D6`、`0x43ECB3` 等（注释计数 19）；
   - `catch(Draw_ReadBMP_Exception)`：`0x429604`；
   - `catch(Generic_Exception)`：`0x441D7A`；
   - `catch(ATL::CAtlException)`：`0x47CDC7` 等（ATL/COM 代码也会抛）；
   - `catch(SE_Exception)`：20 处（见下）。
   `Command_*`、`BadAlloc_Exception`、`Draw_ReadBMP_Exception`、`Generic_Exception` 不是 stdlib/C++ 库异常；它们出现意味着 **C++ EH 是业务控制流/错误处理的一部分**。C++ `catch` 类型匹配必须按 guest RTTI（含用户类）做，方案里“按类型描述匹配”不是可选的细节。
2. **存在 `_set_se_translator` + `SE_Exception` 的 SEH→C++ 异常翻译**：
   - 主函数 `sub_412290`（由 `_WinMain@16` 直接调用）在 `0x4122CE` 调 `_set_se_translator`，传入 translator `sub_4539B0`；
   - `sub_4539B0` 在 `0x4539D6` 以 `__TI1?AVSE_Exception@@`（`SE_Exception` 的 ThrowInfo）调用 `__CxxThrowException@8`，它从 `_EXCEPTION_POINTERS` 参数构造 `SE_Exception` 对象；
   - 安装点还在 `0x41389C`；`catch(SE_Exception)` 遍布 `0x413628`、`0x42966A`、`0x43EB7A`、`0x43F0E7`、`0x43F2A9` 等；`sub_4539B0` 的取址证据指向 `sub_412290`。
   - `_except_handler3` / `_except_handler4` 按名称检索为 0，不等于没有 SEH/filter；`__except` 2 处、`SetUnhandledExceptionFilter` 4 处、`UnhandledExceptionFilter` 9 处。但 **`_set_se_translator` + `SE_Exception` 已经是明确的非 C++ SEH→C++ 转换层**，不能按“非 C++ SEH 除 Quit 外一律 crash”处理。
3. 规模（`[已核]` 抽查计数，非唯一函数）：`call __CxxThrowException@8` 288；`___CxxFrameHandler3` 引用 467；`__catch$` 20；`catch(...)` 注释 106；`TryBlockMap` 109、`HandlerType` 147、`FuncInfo` 551；`FUNCTION CHUNK` 1832（多数可能为 EH funclet，待分类）。这些数字只说明 EH 面很大，不能当唯一函数数。

**影响**
- 若只按“标准库固定模式”做 EH 识别，业务异常/ATL 异常会漏；若按现行边界让 SEH 硬件异常直接 crash，`SE_Exception` 的 catch 逻辑不会按原程序运行。
- 方案把“非 C++ SEH”当作近似不存在的边角，静态证据显示它至少是**主线上的错误/控制路径**；这会影响异常翻译机制、shim 边界（`_set_se_translator`、`_CxxThrowException`）以及验收。
- `SE_Exception` 的 catch 路径到底在正常游玩中是否触发需要运行期证据；但“只有 Quit”肯定不是事实。

**建议**
- 把 §1.6/§3.1.1 的前提改为“C++ EH 在业务代码中广泛使用（含自定义类型）；SEH→C++ translator 已被安装”；把 `_set_se_translator` + `SE_Exception` 作为单独机制列入 §1.6/§3.2，给出选项：宿主 SEH 桥接/翻译（需提供 guest `_EXCEPTION_POINTERS`/CONTEXT 语义）、把它登记为显式行为差异、或通过 shim 替换但明确损失。不要静默归入“crash”。
- 用实际业务函数（如 `sub_412290` 的 catch 链、`sub_4539B0`）做原型，验证 catch 类型匹配、SEH translator 调用链、`__CxxThrowException` 拦截。
- **归类**：B 候选（前提反证；策略中的 host unwinder 可保留，但 EH 范围/SEH 桥需要扩展或显式裁决）。

#### F3（S1，前提被静态证据挑战，B 候选）唯一简单线程 / 固定模块集

**方案原文**
- §1.4：“目标程序只有唯一一个简单线程（本轮前提）”；§1.10 只给 guest ctx `thread_local` 的泛泛描述。
- §1.5：未知调用目标来自函数地址表；§1.10 shim 是 host 函数。

**静态证据（`[已核]` 抽查）**
- `sub_4025F0`（`CreateThread` 调用在 `0x40261A`）创建线程，起始地址 `StartAddress`，使用对象 `[esi+7Ch]` 的 event、`[esi+80h]` 保存 thread handle；调用链 `sub_4025F0 <- sub_402650 <- sub_4027F0`（到 WinMain 的完整可达性 `[待核]`）。
- `sub_4B5CF0` 连续创建 61 个 event，`0x4B5FE4 call CreateThread`（start `sub_4B5AA0`），随后 `ResumeThread`/`SetThreadPriority`；调用链 `sub_4B5CF0 <- sub_406CE0 <- sub_417800`（可达性 `[待核]`）。
- `sub_47B3A0` 在 `0x47B407` 调 `__beginthreadex`（start `sub_47B200`），是 CRT 线程包装。
- `TlsAlloc` / `TlsGetValue` / `TlsSetValue` 有引用；`Concurrency::` 符号 2385 处（大量 ConcRT/并发库代码；是否执行 `[待核]`）；`EnterCriticalSection` 115 处引用、`Interlocked` 75 处引用（含符号/导入/静态数据）。
- 这些不能证明“运行期必然多线程”（可能是库代码/死路径），但足以推翻“从静态就能断言唯一简单线程”。新方案的 `thread_local` 只是一句，未定义 guest 线程创建、等待、同步、TLS、每线程栈/上下文、host 线程回调 guest 的规则。

**影响**
- 若确实有 guest 线程：§1.4 的原子/内存序简化、§1.10 的 GlobalAlloc、每线程 x87/SSE 临时状态、异常与 TLS、函数地址表/分配器锁、宿主线程回调 guest 全部要改；这是策略范围变化，不是措辞。
- 即使不创建 guest 线程，host shim 自身线程（现有产品历史上有 main/feeder/winmm 上下文）若调用 guest 回调，也进入多线程 guest 执行；方案没有定义“host 线程→guest 上下文”的边界。此处只作为历史线索，不作为前提。

**建议**
- 把“唯一简单线程”标注为**待运行期确认的前提**，并先取证：运行期实际 guest 线程数、`CreateThread`/`__beginthreadex` 的调用栈/触发时机、是否走到 `sub_4025F0`/`sub_4B5CF0`/`sub_47B3A0`、host 回调线程集合。
- 若确认多线程：扩展 §1.4/§1.10，定义每 guest 线程上下文（栈/TLS/异常/FP temp）、同步 API（events/thread handle/Resume/Wait/priority/TLS）、内存序与原子；`thread_local` 不能代替设计。
- 若确认单线程：记录证据（命令/读数/运行期），并明确“禁止 host 线程直接进入 guest；回调回到主线程”的规则。
- **归类**：B 候选（若成立需扩展线程模型）；否则 A（登记前提+边界）。

#### F4（S1，A 类大缺口）整个程序如何装载/启动没有设计

**方案原文**
- 方案 §0/§1.3/§1.10 只有“目标程序”“guest 内存”“shim/runtime”抽象；没有程序装载/启动章节。
- 方案 §3.1 的 7 项**没有**“模块装载/IAT/CRT init/入口”这一项。

**缺失的具体面（至少）**
1. 如何把 `AGE.EXE`、`AGERC.DLL` 放进 4G arena：原有 imagebase、节映射、PE 头、`.text/.rdata/.data/.idata/.tls`、重定位、文件头/资源、只读页；是否在原 EAs 装载（否则 .data/vtable 中的绝对地址、函数指针、字符串/全局对象全部需重定位）。
2. IAT/导入导出：每个导入如何落到 shim/翻译函数句柄；`AGERC.DLL` 的导出如何暴露；`LoadLibrary`/`GetProcAddress` 返回值如何成为可调用句柄；`HINSTANCE`/`HMODULE` 如何表示；DllMain/导出 thunk。
3. CRT 启动：入口点是 `mainCRTStartup`/`WinMainCRTStartup` 还是直接跳 `WinMain`；`.CRT$XCU`/`__initterm`、C++ global ctors、`atexit`/`_onexit`、`_set_new_handler`、TLS 回调、`_set_se_translator`、environment/argv/工作目录；DllMain 与版本检查。
4. 静态初始化/全局对象/字符串字面量：`.rdata`/`.data` 映射后如何初始化；全局对象构造/析构；C++ 静态对象的 `this` 是 guest handle；字符串/常量指针是 guest handle。
5. 入口/WinMain/命令分发：`WinMain` 参数、`hInstance`、`AGERC.DLL` 的加载/校验（`sub_48E730` 在 WinMain 调用路径上）、`_WinMain@16` 的直接调用点；启动失败/退出码。
6. 模块身份与 pin：`AGE.EXE` 与 `AGERC.DLL` 的路径/版本/哈希；`AGERC` 有 `GetFileVersionInfo`/版本校验（`0x48E65E` 附近的调用），`dist/install/AGE.EXE` 与语料基线不同（context 已提醒）；不 pin 会静默跑错代码。

**静态证据（`[已核]` 抽查）**
- `sub_48E730`（由 `_WinMain@16` 直接调用）：`0x48E74B call LoadLibraryA`，参数 `"AGERC.DLL"`；随后 `0x48E7A8`/`0x48E7BA`/`0x48E7CC` 三次 `GetProcAddress` 取 `_GetInstance@0`、`_ShowDialog@12`、`_OperateMenu@16`，存入对象 `[esi+8/0Ch/10h]`；RCDLL vtable 在 `sub_48E720`。
- `0x48E640` 附近用 `GetFileVersionInfoSizeA`/`GetFileVersionInfoA`/`VerQueryValueA` 读取 `AGERC.DLL` 的 FileVersion 并格式化/比较。
- 动态模块非只有 AGERC：`DSOUND.DLL` 被 `LoadLibraryA` 加载（例 `0x4B5C64` 附近），`d3d9.dll`/`d3dx9_43.dll` 在 `.idata` 导入；`LoadLibraryA/W`、`GetProcAddress` 还有多处调用点（例 `0x452F54`、`0x4BB442`、`0x4BB482`、`0x508151`）。
- 方案 §1.5 的“所有未知间接目标来自前面取函数地址”对 `GetProcAddress` 返回的地址也成立，但需要**运行时注册/表项**；方案没有该机制。

**影响**
- 不补这些，翻译出来的函数无法组成可执行程序；IAT/模块/入口/CRT init 任何一处不定义，`AGE.EXE` 都跑不到业务函数。
- 动态模块：新方案是 build-time 翻译；若 `AGERC.DLL` 或其他运行时 DLL 含**要执行的 guest 代码**，必须在构建期预翻译并登记，`LoadLibrary` 返回预置模块/句柄；对未知代码模块只能 abort。若 AGERC 只提供 3 个可 shim 的导出，则需明确“AGERC 不翻译/只 shim”及理由（旧实现曾把它的导出当 stub，但旧实现不是前提）。
- 方案缺“程序装载”会让 §3.1 的验证清单没有 host 侧运行的基础。

**建议**
- 新增“模块装载与程序启动”章节（与 §1.1/§1.10 并列），列出：内存布局、模块/base、节/重定位/IAT 填充、导出/导入、TLS 目录、CRT 起点/global ctors/atexit、DllMain、入口参数、动态模块/GetProcAddress 规则、hash/version pin。
- 明确 `AGERC.DLL` 的处置（翻译/只 shim/混合）与理由；给 `LoadLibrary`/`GetProcAddress` 的返回值/句柄空间定义；未预翻译的代码模块 abort 而非运行期翻译。
- 把 `AGE.EXE` 与 `AGERC.DLL` 的基线 SHA/版本写入 pin（并与 context 的语料基线一致）。
- **归类**：A 类（不改变翻译路线，但必须补，且是原型能跑的前提）；其中“运行时出现未预翻译的代码模块”可作为 B 候选。

---

### S2：主要设计缺口（需要先定/补定义）

#### F5（S2 / B 机制候选）宿主栈进 arena + low32 handle + “guest 内存不含 64 位宿主指针”

**方案原文**
- §1.1：“所有 guest 指针/地址都是 32 位 handle……不把 64 位宿主指针存进 guest 内存”。
- §1.3：“栈帧放在 4G 区域内（进入 lifted 代码前让宿主栈指针指向该区域）”；“取 host 地址的低 32 位作为 guest handle（要求 4G 基址 4G 对齐，且 guest 可见对象都在 arena 内）”；“host ABI 帧维护信息不是 guest 可见对象”。

**问题**
1. 如果宿主栈在 arena 内，宿主 ABI 的返回地址、保存寄存器等 64 位宿主指针**物理上**就在 arena（guest 4G 地址空间）里；它们不是 guest 可见对象，但与 §1.1 的字面“不把 64 位宿主指针存进 guest 内存”冲突。应把“guest 内存”改成“guest 可见对象/guest 指针可达区域”，或不要把宿主栈放进 arena。
2. 把 RSP 切到 arena 不是可移植 C++ 能表达的；需要汇编/平台 stub。Windows x64 的栈界/TEB、栈探测（大栈帧的 `__chkstk` 类生成物）、guard page、异常 dispatch 可能都假设 RSP 在 OS 线程栈内；宿主线程/回调线程还各需栈。调用线程创建/栈切换需单独设计。以上 `[待核]`，但方案不能当成“设一下栈指针”就成立。
3. “取 host 地址低 32 位”只对 arena 内对象成立；宿主栈若不在 arena、宿主函数指针、shim 函数、Win32 HANDLE、模块句柄都不适用。方案把“所有 guest 地址=handle”和“host 地址低32位=handle”并排，容易让实现者误用。
4. 宿主栈进 arena 并无必要：真正需要 guest 可见地址的只有被取址/被 EH/被 varargs/被 alloca 的局部；把这些对象**显式物化**到 arena 即可，其余 host 局部可留在 OS 栈（不取 guest 地址）。这能避免 2 的平台风险，也避免 host 帧与 guest 对象混在一起。

**影响**
- 如果把该句照字面实现，可能出现：栈探测/TEB 不匹配、线程栈不可用、栈溢出行为异常、64 位宿主指针暴露在 guest 4G 范围；而收益（自动取址）可以用显式物化替代。
- 这不是“只能验证不能改”的策略；可以删除该子机制而不动整体翻译路线。

**建议**
- 方案 §1.3 改为：宿主栈保持 OS 栈；只有 guest 可见的取址/参数/this/EH/varargs/alloca 对象在 arena 中分配稳定槽；为这些槽定义 16/8/4 字节对齐、生命周期、低 32 位地址即 handle 的限制。若坚持宿主栈进 arena，则新增平台实验/设计（TEB 栈界、栈探测、guard、异常 dispatch、线程栈、切换汇编）并把它列为 B 类前置。
- **归类**：B 机制候选（只反证“宿主栈进 arena”子机制；不反证总体策略）；修法 = 删除/改写 §1.3，A 类即可。

#### F6（S2，A 大缺口）函数地址表/shims 的句柄机制没有定义；与“无入口表/trampoline”需要区分

**方案原文**
- §1.5：未知调用目标通过 guest EA → native 函数指针的机械查表；回调经函数地址表/host call；§1.10 shim 是真正的 host 函数；§1.8 “shim/函数指针/COM 的调用目标解析按 §1.5 的函数地址表；调用本身是 host ABI 调用”。
- 方案未定义：shim 函数在 guest 世界里的地址/handle 是什么；IAT 槽里放什么；COM vtable 中的函数指针如何表示；`GetProcAddress` 返回什么；函数表何时/由谁构建；动态模块如何登记。

**静态/现有代码证据（只作衔接线索）**
- 目标中大量 `GetProcAddress` 和函数指针：`sub_48E730` 把 3 个 AGERC 导出存进对象；`0x48E7A8/BA/CC`；`0x452F54` 等；`sub_48C950` 把 `wsprintfA` 导入地址取出再 `call edi`（`0x48CC3B`）。
- 现有 `apps/emulator-lift/src/core/shims.h` 的机制是：每个导入/COM 槽分一个**唯一 guest EA**（桩页），IAT 写这个 EA；`byStubEa` 反查；`ShimCall` 从 guest 栈读参数；`ShimOutcome` 分 Normal/Redirect/Stop/Seh；`take_control` 处理回调续延。这只用于说明“旧 shim 与 guest 栈/X86 现场耦合”，不作为新方案前提；但它表明**shim 需要 guest 可调用地址**这个事实。

**问题**
1. 如果函数表只登记“被取过地址的 guest 函数”，vtable/静态函数指针表/IAT/`GetProcAddress`/COM host 方法都无法覆盖；如果只登记翻译函数，shim 句柄无表项。
2. 直接调用已知导入时，翻译器可以生成真正的 host 直接调用（无需 trampoline）；但 guest 代码把 IAT 槽值当函数指针存/传/间接调用时，必须有一个可查表的 guest handle。因此需要 **guest 函数句柄命名空间**（翻译函数用原 EA；shim 用合成 EA；动态模块按注册规则），以及运行时注册机制。
3. COM host 对象需要 guest 可见 vtable（32 位句柄指向 shim 方法）；guest 实现的 COM 对象 vtable 指向 guest 函数；两种都要表项。这与“调用本身是 host ABI”并不矛盾，但需要 shim ABI/签名（与 F1 相关）。
4. “不经过 trampoline/入口表转发”容易与上述机制冲突。应区分：**旧的逐函数入口派发表/状态转发** 被去掉；**数据侧函数地址表（EA→host 函数指针）** 是保留的，且需要 shim 项。不要把两者混为一谈。

**建议**
- 定义 `guest_fn32` 句柄空间与注册规则；表 = 所有翻译函数的入口 EA + 每个 shim 方法的合成 EA + 动态解析结果（`GetProcAddress`/DLL 导出）；直接已知调用可绕过表，但地址取值/间接调用必须查表；无表项响亮 abort。
- 明确 IAT/导出表/`LoadLibrary`/`GetProcAddress`/COM vtable 的填充与生命周期；函数表由生成期静态表 + 运行期可注册表组成，还是全部运行期；是否允许动态模块提前翻译。
- 给 shim 方法/回调定义 host 签名（与 F1 的 ABI 合同配套）；现有 `X86&`/guest 栈 shim 需要适配层，不能直接沿用。
- **归类**：A（机制缺口）；若坚持“所有未知目标必须来自先前取址、没有合成 shim 句柄”，则 B（不可实现）。

#### F7（S2，A）EH 翻译机制仍是“或”的未决选择，细节不足

**方案原文**
- §1.6：“catch 类型匹配可映射成宿主 C++ 异常类型，或用统一的 guest 异常对象 + catch-all/手工匹配/重抛”；`std::exception_ptr`/current_exception/rethrow 在宿主异常运行时中映射；guest cleanup 通过 EH 元数据/unwind funclet 调用链；funclet 按 frame offset 访问对象需映射。
- 方案未选择其一，也未定义实现；与 F2 的广泛自定义异常叠加后更关键。

**需要定义（至少）**
1. **catch 类型匹配**：按 guest RTTI 的 `TypeDescriptor`/`_CatchableType`/`CatchableTypeArray` 结构做吗？基类/多继承/虚基的指针调整（PMD）怎么算？`catch(...)`、`catch(T)`、按值/引用/指针、const、rethrow 怎么处理？`type_info` 对象和 `type_info::name()` 的可观察行为是否一致？
2. **异常对象生命周期**：guest `_CxxThrowException` 传入的异常对象在 guest 内存；宿主异常包装对象放哪；谁析构/何时析构；`current_exception`/`exception_ptr`/`rethrow_exception` 跨 catch 保存时怎么保证对象存活。
3. **cleanup/funclet**：`__CxxFrameHandler3` 的 `TryBlockMap`/`HandlerType`/`__state` 状态机如何重建为宿主 try/catch 或 landing pad；`__catch$`/funclet（计数见 F2）如何内联/调用；`__unwindfunclet$` 名称在 `.lst` 里 0 条（可能别的命名），需要确认；guest 的 `__state` 局部变量与宿主局部如何对应。
4. **异常类型边界**：宿主 shim 自己抛的 C++ 异常（如 `std::bad_alloc`、容器异常）会不会被 guest `catch(...)` 接住？必须区分“guest 异常”和“宿主异常”；shim 要 `noexcept`/转换/过滤。guest 异常穿过 shim 时宿主 shim 的 RAII 如何展开、哪些 `catch(...)` 会误吞；shim 是否允许跨线程。
5. **SEH/Quit**：`_set_se_translator`/`SE_Exception` 见 F2；Quit 路径，以及 `SetUnhandledExceptionFilter`/`__report_gsfailure`/`__except` 的边界。
6. **生成期覆盖**：每个有 EH 元数据的函数是否有完成的 host landing pad/cleanup；识别不了的模式是生成期 fail 还是运行期 abort；如何避免静默跳过。

**建议**
- 选定一种映射（宿主类型 vs 统一 guest 异常 wrapper + 手工 RTTI 匹配），写出状态机/元数据到 C++ 的映射规则；为 `SE_Exception`/自定义类型提供样例。
- 定义 host 异常与 guest 异常的类型隔离、shim 的异常契约、线程/回调边界。
- 把 `std::exception_ptr`/rethrow/current_exception 作为独立子系统列风险，不要只写“在宿主异常运行时映射”。
- **归类**：A（必须补）；若模式无法对业务自定义异常泛化，则 B（需改变 EH 支持范围/机制）。

#### F8（S2，A）物化规则与 EH/varargs/alloca 冲突：不能只物化“取地址”的局部

**方案原文**
- §1.3：只有“取地址”的局部变量/参数/this 在 arena 有稳定位置；其余局部完全 SSA。
- §1.6：cleanup 来源是 guest EH 元数据/unwind funclet；funclet 按 frame offset 访问对象，翻译时映射到 host 局部/物化对象。
- §1.3：alloca/VLA、va_list/变参、inline asm、stack probe、显式 ESP/EBP 需要机械识别；不支持的 abort/单独评估。

**问题**
- 带析构函数/在 try 作用域内的对象即使源代码不取地址，也需要在异常展开时被 cleanup funclet 访问；必须按 EH 元数据把相关对象物化到 arena（或其稳定槽）。方案只说“取地址”，会漏。
- `va_list`/可变参需要按 guest 栈参数块物化；`__alloca_probe`/VLA 需要动态 guest 栈对象；编译器生成的临时对象/按值结构体/返回值槽/隐藏 sret 指针也可能需要地址。方案没有把它们纳入“取址物化”规则。
- 目标有 39 处 `call __alloca_probe`（如 `0x401116`、`0x43EA07`、`0x454A36`、`0x457CF6`、`0x45F1C6`、`0x484776` 等）和大量可变参调用（`wsprintfA`/`_sprintf_s`）；这些不能默认归入“识别不了就 abort”的边角（见 F10）。

**建议**
- 把物化条件扩展为：源程序取址 ∪ EH 元数据/cleanup/catch 需要 ∪ 可变参/va_list ∪ alloca/VLA ∪ 按值结构体/sret/返回槽 ∪ 任何被 shim 以 guest 地址观察的临时对象；给出对齐/生命周期/是否进入 SSA 的规则。
- 若宿主栈保留在 OS 栈，这些物化对象一律在 arena 分配；不依赖宿主栈地址的 low32。
- **归类**：A（与 §1.3/§1.6 直接相关的定义补充）。

#### F9（S2，B 候选到“中段进入”前提）控制流：switch 跳表/函数 chunk/尾调用/函数发现

**方案原文**
- §1.5：不在函数中段随意跳转；唯一规范化的中段进入是 EH landing pad/funclet。
- §1.8：基本块用 `goto`/`switch` 表达。

**静态证据（`[已核]` 抽查）**
- 56 个 `jmp ds:jpt_*` switch 跳表（例 `0x418BC7` in `sub_418B90`，表 `0x418C94 jpt_418BC7`）。这是**函数内**的 computed jump，不是“进入函数中段”的外部入口，但字面“不在函数中段跳转”仍不成立；必须明确区分“函数内跳表”和“从外部进入中段”。
- 1832 个 `FUNCTION CHUNK` 标记；如 `sub_401100` 有 chunk 到 `0x513410`、`sub_401FA0` 有 chunk 到 `0x401C90`/`0x5134E0`。大多可能为 EH funclet，但需分类；若存在非 EH chunk（冷块/尾块/其他），§1.5 的“唯一中段入口”需扩展。
- 3810 个 `proc near` 起点；函数发现/边界来源未定义（目标无 PDB，`.c` 是 Hex-Rays 改写视图，不是边界真源）。尾调用（`jmp` 到另一函数）、thunk、跳表、ICF/COMDAT、导入 thunk、EH funclet 都影响“函数地址表/一个 guest 函数一个 host 函数”。

**建议**
- 新增“函数发现与控制流分类”：函数起点清单从何而来、如何验证（call/jmp 目标、数据中的函数地址、vtable、导出表、EH chunk、跳表）；明确哪些内部跳转支持（switch 跳表→host `switch`/goto），哪些外部中段进入 abort，哪些是 EH landing pad/funclet/chunk 并关联到函数；处理尾调用/thunk。
- 将 `FUNCTION CHUNK` 分类结果作为 §3.1 的门；若 chunk 里出现非 EH 中段入口，再评估。
- **归类**：A（机制补充）；若方案原意是“任何函数中段目标都不支持”，则 B（与 §1.8 的 switch 及目标 56 个跳表直接冲突）。

#### F10（S2，A/B）可变参、alloca/VLA、va_list 不是边角

**方案原文**
- §1.3：`alloca`/VLA、`va_list`/变参……需要机械识别；“不属于编译器规范模式或识别不了的，abort/单独评估”。
- §3.2：把 `va_list`/`alloca`/显式栈指针的出现列为待裁决边。

**静态证据（`[已核]` 抽查）**
- `call __alloca_probe` 39 处；`wsprintfA`、`_sprintf_s` 大量调用；`sub_48C950` 有 `mov edi, wsprintfA; call edi` 的间接可变参调用。
- 若这些函数在正常路径执行（很可能；至少 CRT 的 vsnprintf/格式化函数内部大量使用 va_list；需完整清点），按“abort”处理会直接让程序跑不到业务。
- 可变参 lowering 与 host ABI 强耦合：宿主 x64 的可变参需要知道每个实参的类型；guest x86 把实参放在 guest 栈上。统一 host 函数签名无法同时表达 guest-defined varargs 函数和任意 Win32 variadic shim；可能需要“guest 参数块 + host wrapper”的专用 ABI。方案未定义。

**建议**
- 在 §1.2/§1.3 将 varargs/alloca/VLA 升级为一等支持面：定义 guest 栈参数块、`va_list` 表示、host 调用 lowering、shim 入口、`__alloca_probe` 的动态栈/arena 处理；无支持则在 §3.1 先证明可达站点为 0。
- 对 `_sprintf_s` 等：先决定 CRT 是翻译还是替换；两种路径下都要有 varargs 方案。
- **归类**：A（必须补）；若目标站点不可绕开，属于 B（现边界不可行）。

#### F11（S2，A）CRT/STL/运行时边界没有决定：翻译还是替换

**方案原文**
- §1.2：“guest 的 CRT/STL 代码按目标代码处理；必要时由我们提供 handle-aware 的等价运行时，但这不是翻译器的前提。”
- §1.10：GlobalAlloc/堆在 arena 返回句柄；shim 是 host 函数。

**问题**
- 目标静态包含大量 CRT/ATL/ConcRT 代码与符号（`[已核]` 抽查：`_sprintf_s`、`_CxxThrowException`、`__CxxFrameHandler3`、`__beginthreadex`、`_set_se_translator`、`_set_new_handler`、TLS API、`__RTtypeid`/`__RTDynamicCast`、`__report_gsfailure`、cookie 校验等）。翻译它们意味着必须翻译架构相关/EH/TLS/线程/SEH 启动代码；替换它们意味着必须给 guest 可见的等价 ABI/语义，并与镜像里已存在的静态定义协调（不能调用重复的 guest CRT，也不能让 guest 直接调用到未替换的旧版本）。
- 方案没有给出“哪些函数被替换、哪些被翻译”的名单/判据，也没有定义：`__CxxThrowException`/`_set_se_translator` 拦截、`operator new`/new handler/`bad_alloc`、`atexit`/全局析构、`type_info`/RTTI 运行时、TLS/线程、GS cookie、security cookie check、stdio/locale/time 等。
- 这是“运行期前必须先定”的架构面，不是“必要时再评估”。例如 `_set_se_translator` 被主函数调用，不能同时让 guest 执行旧 CRT 的 SEH 机制。

**证据（`[已核]`，函数名/EAs；调用点需完整清点）**
- `_set_se_translator` 调用在 `0x4122CE`/`0x41389C`；`_set_new_handler` 在 `0x4122D8`；`__CxxThrowException@8` 288 处；`__CxxFrameHandler3` 引用 467；`TlsAlloc/Get/Set` 有引用；函数尾声 `0x48E711 call sub_4E73EB`（在 guest cookie `xor ecx, ebp` 后）类似 GS cookie check，`0x4E73F5 jmp ___report_gsfailure`；`0x4E7094` 是 `___CxxFrameHandler3`；`__RTtypeid`/`__RTDynamicCast` 有引用。

**建议**
- 新增“运行时边界表”：guest 函数/CRT 符号 → 翻译或替换，替换函数的 host 签名/guest 可见语义/错误/异常/TLS/内存；`_set_se_translator`/`_CxxThrowException`/`__CxxFrameHandler3`/new handler/RTTI/startup 必须逐项决定。
- 选择“翻译 CRT”或“handle-aware 运行时”作为设计主线（或明确混合规则），并说明如何避免两份定义/重复初始化/ABI 不一致。
- **归类**：A（大）。

#### F12（S2，A）内存模型/线程/TLS/fs/gs 仅有一句，缺 guest TEB/PEB 与同步语义

**方案原文**
- §1.4：目标唯一简单线程；guest ctx `thread_local`；基址/系统上下文全局；内存序/原子可在单线程前提简化，但 volatile/显式原子访问的 C++ 可见语义仍保留。
- §1.10：线程 guest ctx `thread_local`；系统上下文/4G 基址全局；单线程前提下的内存序简化是显式前提。

**问题**
- 目标有 `TlsAlloc`/`TlsGetValue`/`TlsSetValue`、`CreateThread`/`__beginthreadex`、`EnterCriticalSection`/`Interlocked` 引用（`[已核]` 名称计数，含 `.idata`/`.data`/符号；不是调用点数）。即使最终单线程，也必须把 guest 线程/TLS API 的语义（TLS 索引、TEB、GetLastError、Fls、线程 handle、事件、临界区/互斥）实现或证明可达站点为 0。
- guest 代码有 `fs:0` SEH 链读写（例：`0x407D59 mov large fs:0, ecx`、`0x4122A1/0x4122B8`）；方案说不维护 SEH 链，但必须**机械识别并丢弃/映射这些访问**；不能当普通内存访问。`fs`/`gs` 段、TEB self、PEB、StackBase/StackLimit 如何表示未定义。
- 如果宿主 shim 线程调用 guest 回调，单线程简化失效；volatile/原子/内存序、每线程 fp temp/异常状态/TLS、分配器锁都受影响。`thread_local` 的 host 初始化时机/线程退出/异常状态也要定义。
- `_set_se_translator` 本身是 per-thread 的；若有多线程，每个 guest 线程的 SEH translator 需要建模（见 F2/F3）。

**建议**
- 定义 guest 线程上下文（栈、TLS、TEB/PEB、last error、exception/SEH translator、FP temp）；明确单线程前提与 fallback；把 `fs/gs` 访存与 SEH prologue 单独列为模式。
- 给 host 线程/回调的规则：是否允许、如何切换上下文、内存序/原子/volatile 如何保；TLS API/同步 API 的 shim 语义。
- **归类**：A；若线程前提被推翻则 B（F3）。

#### F13（S2，A）浮点/宿主编译器：偏离需要登记，host 代码生成还需 UB 安全合同

**方案原文**
- §1.7：浮点统一退化为 double；不保留 x87 80 位/控制字；默认 fenv；对象宽度按 MSVC x86；`long double` 8；x87/SSE 临时状态 per-thread。
- §3.2：浮点存储宽度细节仍列为“待裁决”。

**问题/建议**
- 把 x87 80 位→double、忽略 `fldcw`/控制字/MXCSR/舍入/异常标志、`long double` 宽度作为**显式偏差**登记（AGENTS §12.6 要求，不能只写“默认保持”）；§3.2 不应再把它列为“仍待决定”，若尚未裁决就标 pending。
- 宿主编译器的 FP 合同未定义：`/fp:strict`/`-ffp-contract=off` 等是否禁用 FMA/收缩、NaN/比较语义、宿主 `long double` 在非 Windows 主机是 16 字节（生成代码不得用 host `long double` 表示 guest `long double`，应固定用 64 位 double）；x87 栈内临时状态若非必须，尽量函数内 SSA；per-thread 临时状态不能成为跨函数隐式通道。
- 统计 guest `fldcw`/`_controlfp`/`_mm_setcsr` 等控制字写入（`[待核]`）及业务数学结果是否对精度敏感；作为 §3.1 的清点项。
- 低层 C++ 生成物的 UB 安全：用 `memcpy`/`uint8_t*`/显式偏移而非 host 类型双关；避免 signed overflow、越界指针运算、无效对齐访问；指定宿主编译器 flags（`-fno-strict-aliasing`、`-fwrapv` 等，具体按编译器验证）；确认 arena 作为 4G 分配区的 C++ 对象模型/生命周期。否则高优化下可能被宿主编译器按 UB 优化。
- **归类**：A；若业务数学依赖 x87 精度/控制字，需 B 判据（用户显式裁决或提供证据）。

#### F14（S2，A）翻译器工程形状/诊断/覆盖/增量/自检未定义

**方案原文**
- §1.8 只给产物形态（每函数一个 host 函数、goto/switch、helper、shim/函数指针表）；没有输入阶段、输出布局、增量策略、覆盖/自检、abort 语义。

**问题/建议**
- 明确阶段：读 PE/模块 → 函数发现/地址表 → 反汇编/CFG → ABI 签名/EH 元数据 → 低层 C++ 生成 → host 编译/链接/表注册 → 启动。每阶段产物、输入 hash、失败点。
- 明确“翻译哪些函数”：全部 `proc near`（本次 3810 标签）还是闭包/可达集？未翻译函数被调用如何 abort；是否允许“未用/不可达函数带不支持形态”而不阻塞构建；表必须包含所有可能被取址/回调的函数。
- 增量：按函数/模块/TU 拆分、输出确定性、重生成条件、编译时间/内存；`AGERC.DLL` 是否同时生成；与现有构建系统/CMake 的关系。
- 诊断/abort：生成期 fail 应带 **EA + 函数名/范围 + 原因 + 模式**；运行期 miss/abort 应带 guest 函数/站点，退出码/日志面明确；不要只 `abort()`/crash dialog。旧模型的 `@lift_entry_miss` 角色不再有，需新的名字/语义（见 F19）。
- 自检：生成期覆盖清单、表项完整性、ABI 一致性、EH 映射完整性；生成 C++ 的语法/编译结果；是否可生成最小测试 harness。pin：输入 PE SHA/模块版本（AGE/AGERC）、生成器版本。
- **归类**：A。

#### F15（S2，A）可测试性/验收/语义基线没有设计

**方案原文**
- §3.1 是“先行验证/裁决”的 7 项，但没有“如何证明生成代码符合 C++ 可见语义”的验收方法、没有 oracle、没有基线。

**问题/建议**
- 目标程序没有真值：旧解释器已删、旧 AOT 是旧模型、`apps/emulator-cxx` 是 spec 对照实现（不是 guest x86 语义 oracle）。必须明确选一个 oracle/基线，选项：
  (a) 保留旧 AOT 作为**测试专用**参考（不进入新方案前提/产品），在同一输入状态下对单函数做差分；需掩掉已接受偏差（FP 80→double、UB、栈/异常表示）；
  (b) 一个测试专用 x86-32 参考执行器（仅测试，不进产品；与 AGENTS 的“产品执行源只有两个”不冲突但需立项）；
  (c) 只做端到端行为（弱，不足以证明生成代码语义）；
  (d) 编译小型 MSVC x86 测试用例并对照（测试翻译器 pattern，不是目标程序语义）。
- 定义“C++ 可见语义”测试矩阵：全局/静态构造析构、虚函数/多重继承/this 调整、RTTI/catch 类型匹配、异常 cleanup/funclet/嵌套/重抛/`exception_ptr`、可变参、浮点偏差、allocator 对齐/失败/new handler、TLS、线程/回调、函数指针/成员函数指针、COM/shim 边界、switch 跳表、结构体按值/sret、volatile/原子。
- 结构门（可先于运行期）：函数覆盖/表覆盖/ABI 一致性/EH 覆盖/不支持模式零或具名；运行期行为门：具名函数差分、关键路径。不要把“编译通过/跑起来”当语义证明。
- 旧读数复用：见 §1.3/§7；旧 `%st`/canonical/入口表/组件 root/table misses 等不可直接复用；输入脚本/UI/save/音频等应用级基线可复用（需在新运行时上重录）。
- **归类**：A（必须补；否则无法判断原型是否成功）。

#### F16（S2，A）宿主编译器/平台/4G 对齐/host 栈条件未定义

**方案原文**
- §0/§1.8：host 是 x64，宿主 C++ 编译器负责 codegen/异常/展开，默认 host ABI；§3.1.3 列 4G 对齐/宿主栈验证。
- 未指定 clang-cl 还是 MSVC、版本、C++ 标准、异常/RTTI/栈探测/优化 flags、是否 LTO、支持哪些宿主平台（项目仓支持 win32/mac/linux，但方案只写 x64）。

**问题/建议**
- 宿主工具链合同：编译器/版本、C++ ABI（Windows x64 Microsoft ABI；跨平台 SysV）、C++ EH personality/type_info 兼容、`/EHs` 或 `-fexceptions`、RTTI、`/GS`/栈探测、`/Ob`/LTO、优化级别；生成代码与产品 shim 必须同一 C++ ABI/EH 运行时。
- 4G 对齐：现有 4G guest 预留（旧 `core/memory.h` 的模型）不等价于“host base 低 32 位=0”；必须实际验证 Windows x64 上 4G 对齐预留/提交、是否要多预留后对齐、mac/linux 是否支持；`base+handle` 的 host C++ 安全写法。
- host 栈进 arena 的可行性（若保留）：TEB/StackBase/Limit、栈探测/guard page、宿主线程/回调、异常 dispatch、栈切换 stub、四平台差异；建议先做最小实验（不构建产品，可在临时工作区做）。
- **归类**：A；host 栈子机制为 B（见 F5）。

#### F17（S2，A）与现有 shim/COM 的衔接没有合同

**方案原文**
- §1.10：shim 是真正 host 函数；host ABI 传参/返回；guest 内存经 4G 基址；shim 不得把宿主标准库容器/64 位指针当 guest 可见对象；与 guest 交换只能 32 位 handle + guest 兼容结构。

**问题**
- 现有 `apps/emulator-lift/src/core/shims.h` 的 `ShimFn = void(*)(X86&, ShimCall&)`、`ShimCall` 从 guest 栈读参数、`ShimOutcome`/`take_control`/stub page/guest return EIP 等全部围绕旧执行模型；新方案需要新的 shim 接口合同（参数是 32 位 handle/guest 内存读写 helper；回调 guest 的函数指针类型；异常/停止/线程语义；返回值/清理）。
- 现有 shim 语义（Win32 API 合同测试）可作为线索/复用对象，但 `X86&`/guest 栈接口不能直接沿用；COM 对象的 vtable 句柄（F6）、回调、异常（F7）、线程（F3）都要重定义。
- 方案没有给出“哪些 shim 保留/重写/需要 host ABI 包装”的迁移计划；这会影响原型能否调用真实 Win32 API。
- **建议**：新增 shim ABI 章节；定义 handle 类型、guest 内存访问 helper、回调签名/函数表、错误/异常/停止、线程/重入；列出现有 shim 的迁移分层（纯参数搬运/COM/回调/线程/异常敏感）。
- **归类**：A。

### S3：文字/边界/术语的明确化（不改变策略，但会直接影响实现正确性）

#### F18（S3，A）`handle` 一词的命名空间与不变量没有统一

- 方案 §1.1 把 guest 指针/地址、函数地址、模块句柄、Windows HANDLE 等统称为“32 位 handle”；§1.3 又用“host 地址低 32 位”定义 handle；§1.10 的 shim 用“32 位 handle 类型”。这三处混用了**内存地址**、**函数入口 EA**、**主机对象句柄**、**Win32 内核句柄**。
- 结果是：实现者可能把 host 函数地址低 32 位当 guest 函数句柄、把 `HANDLE` 当地址、把 shim 方法当地址。建议用不同 typedef/名称并在方案中定义派生规则；把“guest 可见对象在 arena”“host 栈帧不在 guest 可见范围”“函数句柄=guest EA/shim 合成 EA”写成 invariant。
- **归类**：A（文字/定义；但漏了会导致实现错误）。

#### F19（S3，A）旧机制/旧读数的“重定义”没有落成表

- 方案 §2 只说“旧机制不再作为模型；需要保留的诊断/读物按新模型重新定义，不能直接沿用旧形状”，但没有给映射表。实现/验收阶段很容易把旧 `table misses`、`frames`、`stop @ EA`、arena 三元组等直接拿来用，或反过来不知道新模型该测什么。建议直接采用本报告 §7 的表（或等价的“删除/重定义/仅测试 oracle/应用级基线”四类）。
- **归类**：A。

#### F20（S3，A）§3.1 是“验证清单”，还不是“通过判据”

- §3.1 七项只写“验证/确认”，没有每项的命令/读数/期望输出/失败处理；§3.2 是待裁决项，但和 §3.1 混在一起，容易在实现中“到时候再看”。建议每项至少给：谁做（生成器/二进制核实/运行期原型）、用什么输入、产出什么文件/读数、什么算过、不过怎么办。
- **归类**：A。

---

## 4. 方案需细化/明确（A 类，策略不变）

> 下面每条都对应上面的发现；目的不是改策略，而是让方案成为可实施合同。

- **A1（§1.1/§1.2/§1.3/§1.8，F1/F5/F18）**：新增“地址空间/句柄命名空间/ABI 签名”定义。
  - `guest_addr32`（guest 内存地址，arena 内偏移）、`guest_fn32`（guest 函数入口 EA）、`win_handle32`（内核对象句柄）、host 内部指针分开命名；禁止把 host 函数地址低 32 位当 guest 句柄。
  - 4G 基址 4G 对齐 + 所有 guest 可见对象在 arena；模块在原 EAs；null/gap 页策略；低 32 位 handle 仅限 arena 对象。
  - 每个 guest 函数的 host 签名/ABI 类/可变参/sret/返回值类；调用点与函数体的一致性；函数表项的签名/ABI 标签；未知间接调用的 canonical fallback（选项见 F1）。
  - 宿主栈保留 OS 栈；显式物化 guest 可见对象（见 A5）。若坚持 host 栈进 arena，单列平台设计与实验，不要隐含。
- **A2（§0/§1.4/§1.10，F4）**：新增“模块装载/程序启动”章节：模块清单/原 base/节/重定位/IAT/导出/导入/TLS/CRT init/global ctors/atexit/DllMain/入口/WinMain/argv-env/动态模块/`GetProcAddress`/版本 hash pin。明确 AGERC 的翻译/只 shim/混合及理由。
- **A3（§1.5/§1.8，F6/F9/F17）**：新增“函数发现 + 函数地址表 + shim 句柄登记”章节：
  - 函数起点来源与验证；`proc near`/chunk/导出/数据/vtable/开关表/尾调用/thunk/ICF；所有 chunk 分类；
  - 表项 = 翻译函数 + shim 方法 + 动态解析；直接调用/间接调用路径；`GetProcAddress`/COM/IAT 填充；miss 的响亮 abort；
  - 说明“无 trampoline/旧入口派发表”与“数据侧函数表/合成 shim 句柄”的区别。
- **A4（§1.6/§3.1.1，F2/F7/F11）**：修正 EH/SEH 前提与机制：
  - 承认业务自定义 C++ 异常；EH 覆盖所有 guest C++ EH，非只 stdlib；catch 类型匹配/cleanup/funclet/异常对象生命周期/exception_ptr/重抛定义；
  - `_set_se_translator`/`SE_Exception`/硬件 SEH 单列：支持或显式行为差异；Quit 路径精确定义；
  - 宿主异常与 guest 异常隔离；shim 异常契约；生成期 EH 覆盖 gate。
- **A5（§1.3/§1.6，F8）**：物化条件从“取地址”扩为“取址 ∪ EH 可见 ∪ varargs/alloca/返回槽/按值结构体/编译器临时”；给对齐/生命周期/是否 SSA 的规则；EH funclet frame offset 到 host 局部/arena 槽的映射表。
- **A6（§1.2/§1.3，F1/F10）**：可变参/va_list/alloca/VLA/stack probe/GS cookie/SEH prologue 作为一等模式：
  - 可变参 guest 函数/导入的 host lowering（guest 参数块/va_list 表示/shim 入口），`__alloca_probe` 的动态栈/arena 处理；
  - 栈探测/安全 cookie/SEH 链写入（如 `fs:0`）识别与丢弃/映射；
  - 用 §3.1 证明可达站点或支持它们。
- **A7（§1.4/§1.10，F3/F12）**：把“唯一简单线程”标为待运行期确认前提；定义 guest 线程/TLS/TEB/PEB/fs/gs/last error/异常 translator/同步 API；host 线程回调规则；单线程 fallback 与多线程扩展路径；volatile/原子/内存序。
- **A8（§1.7/§3.2，F13）**：把 FP 偏差登记为显式裁决（x87 80→double、控制字/MXCSR/fenv、FP contraction、`long double` 8）；指定 host 编译器 FP flags；禁止 host `long double`/host 类型透传；统计控制字写入。
- **A9（§1.8，F14）**：定义翻译器工程形状：阶段/产物/文件布局/增量/覆盖清单/自检/诊断 abort（EA+函数+原因）/输入版本 pin/构建集成；“运行时不能解码执行 guest 指令”的 invariant（新模型等价物）。
- **A10（§3.1/§3.2，F15/F20）**：把 7 项清单变成 gate matrix：每项有命令/读数/通过判据/负责人/输出；补齐模块装载、EH 自定义/SEH、线程/TLS、varargs/alloca、CRT 边界、host 栈/4G、host 编译器/ABI、验收 oracle。
- **A11（§1.8/§1.10，F16/F17）**：宿主工具链/ABI/平台合同；shim ABI 迁移；4G 对齐/栈实验；生成代码 UB 安全规则/flags。
- **A12（§2，F19）**：把旧机制/旧读数与新模型的对应关系写成表（哪些删除、哪些改名、哪些仅作测试 oracle、哪些保留应用级基线）。
- **A13（§1.9/§1.2，F11）**：明确“不以 C++ 类型为输入”与“需要 ABI/RTTI/EH 结构知识”的边界；CRT/STL 替换边界（见 A4/A11）；host 结构体/容器不得承载 guest 对象。

---

## 5. 硬反证 / 可能推翻策略的候选（B 类）

> 每条写：为什么可能反证、需要什么证据判定、对策略的影响。不是裁决；“成立”也需要 parent/用户判定。

### B1（最强，已在文本层面成立）host ABI/签名的逻辑矛盾

- **为什么**：§1.2 声称按调用点分析并 lower 成 host ABI 调用，§1.9 声称翻译器不输入 C++ 类型/布局，§1.5 又要求未知间接目标经函数地址表做 host ABI 调用。三者缺少“每个函数的 host 签名”这一环；未知间接调用点没有 callee 类型，虚拟/回调/可变参/结构体返回都会暴露。若没有 canonical ABI 或全程序一致性推断，则“每个 guest 函数都是真 host ABI 函数”不成立。
- **判定所需**：是否接受 canonical lifted ABI（参数/返回槽）；是否能从调用点+函数体建立一致的 ABI 分类；用 F1 中 `wsprintfA`（可变参）/sret/结构体返回/未知 vtable 调用做原型验证。
- **影响**：可能需要修改 §1.2/§1.8 的“真 host ABI 函数”表述；整体翻译路线可保留。若既不补签名又不接受 canonical，则策略不可实现。**建议归入“必须先裁决”的 B。**

### B2（强，静态前提反证）异常范围与 SEH translator

- **为什么**：§1.6 的“只有标准库异常、非 C++ SEH 除 Quit 外无”与目标证据冲突：业务自定义异常（`Command_*`、`BadAlloc_Exception`、`Draw_ReadBMP_Exception`、`Generic_Exception`、`ATL::CAtlException`）+ `_set_se_translator`/`SE_Exception` 全局转换。若这些 catch 路径在正常/错误路径执行，宿主 unwinder 不能单独承担；需要 SEH 桥/自定义 RTTI 匹配。
- **判定所需**：完整 EH 清单（唯一函数数/类型/可达性）；运行期实际触发的异常类型/SEH 路径，特别是 `SE_Exception` 与 `Command_*`；是否在 boot/正常流程/错误路径上触发。
- **影响**：扩大 EH 支持范围；可能新增 SEH translator 子系统。host unwinder 路线可保留，但“只标准库/只 Quit”的前提必须改。

### B3（强，静态前提挑战）单线程/guest 线程

- **为什么**：静态上 `sub_4025F0`/`sub_4B5CF0`/`sub_47B3A0` 有 `CreateThread`/`__beginthreadex` 调用；TLS/ConcRT/锁/Interlocked 符号存在。若运行期确实有 guest 或 host 回调线程，§1.4/§1.10 的单线程简化不成立。
- **判定所需**：运行期线程清单/触发栈；这些函数是否可达/是否在正常游戏路径创建线程；host shim 线程是否调用 guest 回调；`CreateThread` 的 start routine 是否是 guest 代码。
- **影响**：需 guest 线程模型、每线程上下文/TLS/异常/FP、同步 API、原子/内存序、线程安全的分配器/函数表；这是范围扩展，非 A 类措辞。

### B4（强，静态证据）动态模块/AGERC 的构建期翻译边界

- **为什么**：`sub_48E730`（WinMain 调用）动态 `LoadLibraryA("AGERC.DLL")` 并解析 3 个导出；其他 `LoadLibrary`/`GetProcAddress` 多。若 AGERC（或运行时加载的其他模块）含需执行的 guest 代码，新方案没有运行期翻译，必须在构建期预翻译并拦截 `LoadLibrary`；对未知模块不可行。
- **判定所需**：AGERC 的代码/数据/导出清单；3 个导出的实际实现（是否只是 stub/对话框）；运行期还加载哪些含 guest 代码的 DLL；`LoadLibrary` 的模块句柄/导出语义。
- **影响**：若是 guest 代码模块，需将 AGERC 纳入翻译源并定义动态模块句柄；若不是，需把“只 shim 的 DLL 清单”写入方案。对未知代码模块只能 abort。

### B5（中等，平台机制）宿主栈进 arena

- **为什么**：§1.3 的“host stack in 4G + low32 handle”与 Windows x64 TEB/栈探测/guard/异常 dispatch、线程栈、C++ 规范外栈切换相冲突；且与 §1.1 的 64 位宿主指针禁入 guest 内存字面冲突。若坚持该机制，必须有平台/编译器实验。
- **判定所需**：Windows x64 上实际切换 RSP 到 arena 后：大栈帧/栈探测、guard/栈溢出、C++ 异常展开、宿主线程/回调；host 栈切换 stub；与 4G 对齐。
- **影响**：只需撤回/改写该子机制（建议显式物化），不改变翻译策略；若实现者坚持，可能阻塞。

### B6（中等，静态范围）可变参/alloca 等“abort 边界”

- **为什么**：目标有大量可变参调用与 39 处 `__alloca_probe`；若这些在正常路径执行，§1.3 的“识别不了就 abort/单独评估”会让程序不可运行。
- **判定所需**：所有 varargs/alloca/va_list/stack probe 站点及其可达性；CRT 翻译/替换选择；可变参 host ABI 方案。
- **影响**：必须新增支持面/降低范围；不影响翻译路线但阻塞原型/完整运行。

### B7（较弱/主要是措辞）中段进入前提

- **为什么**：56 个 switch 跳表是函数内 computed jump；EG “唯一中段进入 EH funclet”若指所有中段目标则被反证；§1.8 的 switch 又表示要支持；1832 个 chunk 需分类。
- **判定所需**：所有非 EH chunk 的性质；函数内跳表/跨函数中段入口/尾调用/尾调用的分类。
- **影响**：主要是 §1.5 的文字/分类；不推翻策略。若方案真的不支持 computed goto，则策略需要改。

### B8（较弱/机制）函数地址表覆盖前提

- **为什么**：§1.5 把“未知目标都来自前面取函数地址”作为前提；实际有静态 vtable/数据函数指针、IAT、`GetProcAddress`、COM host 方法、shim 合成地址；需要在编译期/运行期建表。“取函数地址”需要扩展为“所有函数地址值/句柄的注册”。
- **判定所需**：数据中的函数指针/vtable/IAT/GetProcAddress 的完整清单；函数表覆盖规则。
- **影响**：补机制即可（表 = 所有函数 + shim 句柄）；若坚持不建表/不登记则不行。

---

## 6. 待核实前提（二进制/运行期/工具链）

> 以下每一项都需要完整工具/运行期读数；本报告的 `[已核]` 只是 `.lst` 抽查。建议二进制核实代理和原型代理分别回填。

### P1 异常/SEH
- 唯一函数中带 `FuncInfo`/`TryBlockMap`/`HandlerType` 的数量；288 `__CxxThrowException` 的源码级来源（业务/CRT/STL）；业务自定义 catch 的完整清单。
- `SE_Exception` 的抛出/捕获是否在正常/错误路径可达；`_set_se_translator` 安装点（0x4122CE、0x41389C）是否覆盖所有线程；`sub_4539B0` 的 `_EXCEPTION_POINTERS` 使用范围。
- `_except_handler3/4` 按名称未见；是否有其他 SEH handler/filter/`__try` 形态；`__except`/`SetUnhandledExceptionFilter`/`__report_gsfailure` 的可达路径。
- `__unwindfunclet$` 名称在 `.lst` 中 0 条：确认 MSVC 版本的 cleanup funclet 命名/形态；`__catch$` 20 与实际 catch 块对应；`__state` 状态机规模。
- `std::exception_ptr`/`current_exception`/rethrow/`std::terminate` 在 guest 中的实际引用；`type_info`/`dynamic_cast`/`__RTDynamicCast`/`__RTtypeid` 的实际站点。

### P2 线程/TLS
- 运行期 guest 线程数/创建栈；`sub_4025F0`、`sub_4B5CF0`、`sub_47B3A0` 是否可达；`CreateThread` start routine 是否是 guest 代码；host shim 线程是否回调 guest。
- `TlsAlloc/TlsGetValue/TlsSetValue` 实际调用点；是否使用静态 TLS/TLS 目录/`__declspec(thread)`；`fs/gs` 的 TEB/PEB/SEH 链访问范围；`_set_se_translator` 的每线程语义。
- `Concurrency::` 2,385 处符号的可达子集；`EnterCriticalSection`/`Interlocked` 的实际 guest 调用；是否只是静态库/未用代码。
- 进程退出/线程退出时的清理（atexit/TLS destructors）语义。

### P3 模块/装载
- `AGERC.DLL` 的节/导出/导入/代码内容；3 个导出（`_GetInstance@0`、`_ShowDialog@12`、`_OperateMenu@16`）的实现；是否可作为 shim；它自身是否使用 CRT/线程/EH/TLS。
- 运行期加载的全部模块（`LoadLibraryA/W` 的参数、`GetProcAddress` 的模块/名字）；哪些含 guest 代码；`d3d9.dll`/`d3dx9_43.dll`/`DSOUND.DLL` 等是否纯 shim。
- 主模块与 AGERC 的 preferred base/relocation/版本/hash；`AGE.EXE` 是否会在加载后 self-modify/relocate；`dist/install/AGE.EXE` 与语料基线的差异（context 已提醒）。
- IAT 填充/导出解析在 guest 中的可见值；`HINSTANCE/HMODULE`/文件版本检查语义。

### P4 函数边界/控制流
- 权威函数起点清单（3810 个 `proc near` 标签含碎片；需去重/去 chunk）；1832 个 `FUNCTION CHUNK` 中非 EH 的数量/性质；`sub_401100`/`sub_401FA0` 的 chunk 是否 EH。
- 所有间接调用/跳转目标：vtable、数据函数指针、IAT、`GetProcAddress`、尾调用、thunk、ICF/COMDAT、`__alloca_probe` 等；每个目标的函数入口是否在表；中段进入是否有 EH 以外。
- switch 跳表 56 的函数归属；表项是否都在本函数；是否存在跨函数跳表/间接尾跳。
- 函数内联/折叠/优化对函数边界/地址唯一性的影响。

### P5 ABI/可变参/alloca/栈
- 目标使用的 calling convention（cdecl/stdcall/fastcall/thiscall/其他）与函数签名；参数个数/类；sret/结构体按值/float-double 返回；是否存在未使用参数、仅间接调用函数。
- 所有 varargs 站点（`wsprintfA`、`_sprintf_s` 等）的实际调用/可达性；`va_list`/`va_start` 的 guest 代码；`__alloca_probe` 39 处是否为 alloca/VLA/栈探测；`__chkstk`/安全 cookie/SEH prologue 的数量与模式。
- `__security_check_cookie`/`__report_gsfailure` 的实际形态（`.lst` 中 `sub_4E73EB` 性质待核）；`_set_new_handler` 之后 new 失败语义。
- 栈对齐/局部对象对齐要求（MSVC x86 的 4/8/16 字节）；结构体按值传递的临时对象/返回槽。

### P6 浮点
- x87/SSE 使用比例；`fldcw`/`_controlfp`/`_mm_setcsr` 等控制字写入站点；业务数学对 80 位中间精度/舍入/NaN/denormal 的依赖；x87 栈跨调用使用模式。
- `long double` 使用；`float`/`double` 对象宽度的实际代码；`_controlfp`/`_set_controlfp` 等。

### P7 宿主/4G/工具链
- Windows x64 上 4G 对齐 arena 的可用性/实现方式；现有 `GuestMemory` 4G 预留（旧 `core/memory.h`）的低 32 位/对齐值；4G 区域的提交/保护/guard。
- 宿主栈进 arena 的最小实验：C++ 异常/SEH 展开、TEB/栈探测、guard page、线程栈；宿主编译器（MSVC/clang-cl）的 `/GS`/栈探测/异常模型/flags。
- 宿主支持的平台（win32/mac/linux?）与 ABI 差异；是否需要跨平台生成物；宿主编译器版本/LTO/优化级别。

### P8 运行时/验收
- 当前旧 AOT/interpreter/`apps/emulator-cxx` 哪个可以作为测试 oracle；旧 AOT 在新方案下是否仍可构建/运行；是否接受测试专用参考器。
- 旧语义指纹/读数在新模型下的对应；输入脚本/UI/save/音频基线的可复用范围；新模型是否需要重录。
- `AGENTS.md §12.6` 的显式 FP 偏差登记是否已完成；本方案 §1.7 是否只是设计草案而非用户裁决。

---

## 7. 旧方案读数/机制的可复用性（供验收设计）

> 旧方案不是本方案前提；这里只列“哪些可当测试线索、哪些不能照搬”。

| 旧项 | 新模型处置 | 说明 |
|---|---|---|
| `%st`/canonical、逐函数输入输出载荷 | **不适用/删除** | 新模型局部 SSA + host ABI；x87/SSE 临时状态仅函数内/per-thread 辅助，不应恢复全局寄存器状态通道。 |
| 入口派发表、`@lookup_entry`/kind、`@lift_entry_miss` | **不适用/重定义** | 新模型是函数地址表；miss 需新名字/新语义（guest EA→host fn 查不到、函数中段入口）。 |
| 组件分区、root/promote、非 root entry、ownership/缩表、共享块/续接 | **不适用/删除** | 函数级模型；不再用组件切分。 |
| D→D/D→U 尾转、BAIL/HANDOFF、`lift_call_guest` | **不适用/删除** | 真正的 host 调用/返回与 host 异常展开替代；不再有跨函数状态契约。 |
| trampoline、逐函数入口转发、旧入口表/节点表 | **不适用/删除** | 但要保留数据侧的函数地址表（以及 shim 句柄表）；别把两者混同。 |
| `compute jump`/旧计算跳转 | **重定义** | 函数内 switch 跳表要支持（goto/switch）；跨函数中段/尾跳规则见 F9。 |
| `table misses`/派发环/停点 EA/frames | **重定义** | 新模型可定义函数表 miss/异常/停止点；frames 不再等于 guest 调用帧，需重新定义或丢弃。 |
| `insns` 计数、逐帧 hash（已删） | **不作语义判据/不可用** | `insns` 有墙钟抖动；frame hash 已删；新模型需新指纹/基线。 |
| 旧 AOT 的 exit/stop 指纹、arena 三元组 | **谨慎复用** | 仅在与新模型语义一致且掩掉已知偏差时可作回归读数；arena 布局/宿主栈变化后不能直接比。 |
| 旧解释器 | **不可用** | P0b 已删除；不能作为差分 oracle。 |
| 旧 shim 的 X86/guest 栈接口 | **不可直接用** | shim 语义合同（Win32 文档/测试）可复用；接口必须按新 host ABI 重做。 |
| 输入脚本/UI 场景/save/音频/截图 | **可复用（需重录）** | 应用级行为基线；不证明函数级语义。 |
| 旧 EH/SEH/`fs/gs`/shim 分析 | **只能作为线索** | 不能当结论；本报告已给出与旧结论不同的静态证据（EH 自定义/SEH translator 等），需重新清点。 |
| 旧 closure/root/函数清单 | **可作函数发现线索** | 不是权威函数边界；新方案需按函数发现规则重新验证/建表。 |

**验收建议（A 类，需写进方案）**
1. 生成期：函数发现清单 + 每函数翻译/跳过状态；ABI 签名/表项/EH 覆盖 gate；不支持模式零或具名；所有可达函数有 host 代码；表项完整。
2. 单函数差分：对具名函数（含业务/系统库）在相同 guest arena 输入下，对比旧 AOT（或测试参考器）的输出/内存效果；掩掉已登记偏差（FP/UB/异常表示）。必须定义“相同输入状态”的构造与比较范围。
3. 语义测试矩阵：F15 列出的 C++ 特性；特别是自定义 catch 类型、`SE_Exception`/SEH translator、`catch(...)`、cleanup、`exception_ptr`、可变参、alloca、switch 跳表、函数指针、COM/shim、TLS/线程（若存在）。
4. 端到端：启动/存档/输入脚本/音频等应用级基线；不要用“全量 CTest 绿”替代语义差分（AGENTS §18）。
5. 原型 gate：先跑通最小竖切（arena + 函数表 + shim 句柄 + 1-2 个函数），再扩到 F 报告中的候选；每个原型函数记录覆盖形态和读数。

---

## 8. 修改建议（按方案 §，尽量精确）

> 仅建议，不替用户裁决；不直接改方案文件。可把下面作为下一版方案的最小补丁清单。

### §0 / §1.1（地址空间/句柄）
- 增加“地址空间布局”：4G arena 基址 4G 对齐；模块在原始 imagebase（或定义重定位规则）；堆/栈/TLS/shim 句柄页/guard/null 页分区；所有 guest 可见对象在 arena 的 invariant。
- 增加句柄命名空间：`guest_addr32` / `guest_fn32` / `win_handle32` / host 指针；明确“low32 of host address = handle”只用于 arena 内对象；“function handle”是 guest EA 或 shim 合成 EA，不是 host 函数地址低 32 位。
- 把 §1.1 的“不把 64 位宿主指针存进 guest 内存”改成“不存进 guest 可见对象/guest 可见字段/句柄”；若保留 host stack in arena，说明宿主帧不算 guest 可见对象（但建议删除该机制，见 §1.3）。

### §1.2（函数/ABI）
- 增加“函数签名/ABI”定义：calling convention + 参数类/个数 + 返回类 + sret + varargs；给出 host 调用 lowering 表；未知间接调用的 canonical fallback/全程序一致性要求；函数表项的 ABI 标签；`ret n`/栈清理的 host 映射。
- 明确“翻译器不输入 C++ 类型”与“需要 ABI 类/RTTI/EH 结构”的界限；不要仅用“调用约定属性”覆盖签名。

### §1.3（栈/物化）
- 建议删除“host stack pointer→4G”或改为可选项；默认宿主栈在 OS 栈。
- 把物化条件改为“取址 ∪ EH cleanup/catch 可见 ∪ varargs/alloca/返回槽/按值结构体/编译器临时”；定义 arena 槽的对齐/生命周期/低 32 位 handle 规则；说明 guest 编译器生成的临时对象。
- 把 `alloca`/VLA、栈探测、GS cookie、SEH prologue（`fs:0`）列入“识别/丢弃/支持”表；给出 `__alloca_probe`/`__chkstk`/安全 cookie 处理。
- 明确 host frame 与 guest 可见槽的隔离；禁止把 host stack/64 位返回地址暴露给 guest 可见访问。

### §1.4（寄存器/线程）
- 把“唯一简单线程”标注为待验证前提；写 fallback：guest 线程/host 回调线程存在时的每线程上下文、TLS/TEB/PEB、fs/gs、last error、异常 translator、FP temp、原子/volatile/内存序、分配器/表锁。
- 说明 `thread_local` 的初始化/销毁/跨线程语义；x87/SSE 临时状态只作函数内/per-thread 辅助，不能作为跨函数语义通道。

### §1.5（函数边界/函数表）
- 新增函数发现来源与验证；明确被调用函数入口、数据/LST 函数地址、vtable、导出、EH chunk、thunk、ICF、尾调用、switch 跳表的处理。
- 表 = 所有翻译函数入口 EA + 所有 shim 可调用句柄（合成 EA）+ 动态解析结果；运行时注册；miss/中段入口 abort；区分“函数内 computed goto”和“跨函数中段入口”；说明与旧入口派发表的差别。
- 回调/COM/vtable/IAT/`GetProcAddress` 的句柄/签名/填充规则；与 F1 的 ABI 合同配套。

### §1.6（异常）
- 删除“预期只有标准库/非 C++ SEH 除 Quit 外”的断言或改成待核实；按 F2 证据扩范围：
  - 业务自定义 C++ 异常类型；完整 RTTI catch 匹配/调整；`catch(...)`；cleanup/funclet/`__state`；rethrow/`exception_ptr`/current_exception；异常对象生命周期/析构；
  - `_set_se_translator`/`SE_Exception`/硬件 SEH 的选项（宿主 SEH 桥/显式差异/替换）；Quit 路径精确化；
  - 宿主异常 vs guest 异常的隔离；shim 线程/异常契约；
  - 生成期 EH 覆盖 gate（每个有 EH 元数据的函数有 landing pad/cleanup 或生成期 fail）。
- 选定 catch 机制（宿主类型 vs 统一 wrapper + 手工 RTTI），不要留“或”。

### §1.7（浮点）
- 把偏差登记为显式裁决；指定宿主 FP 编译 flags（含 FMA/contraction、NaN、舍入）；明确不得使用 host `long double`；x87/SSE 临时状态范围；统计 `fldcw`/MXCSR/controlfp 写入。

### §1.8（生成）
- 增加翻译器 pipeline/输出/文件布局/增量/确定性/覆盖清单/自检/诊断 abort/输入 pin；明确生成代码的 host 编译器/标准/flags/UB 安全规则；说明“运行时不解释 guest 指令”的新 invariant。
- 对“abort”给出可发现的诊断格式/退出码/日志面；区分生成期 vs 运行期 abort。

### §1.9（对象模型）
- 明确“类型无关翻译”在 ABI/EH/RTTI 结构上的边界；CRT/STL 替换边界；host 结构体/容器不得承载 guest 对象；`type_info`/`dynamic_cast`/RTTI 运行时的处置；`new`/`delete`/new handler。

### §1.10（shim/运行时）
- 增加 shim ABI 合同：32 位 handle 参数/返回；guest 内存读写 helper；回调函数指针/签名；异常/停止/线程/重入；COM vtable/handle 表；错误码 vs 宿主异常；shim 迁移分层。
- 增加模块加载/`LoadLibrary`/`GetProcAddress`/AGERC 处置；GlobalAlloc 对齐/生命周期/failure/new handler；TLS/同步 API；host 线程规则。

### §2（与旧方案关系）
- 增加“旧机制/旧读数映射表”（见 §7）；明确**不能**把旧入口表/调度状态/`%st` 等带回来；说明新函数地址表与旧入口表的区别；声明“唯一执行源 = 生成代码 + helper/shim（运行时不解释 guest 指令)”的 invariant。

### §3.1/§3.2（进入实现的验证）
- 把 7 项变成 gate matrix：每项给工具/命令/读数/通过判据/输出文件/负责人；补：模块装载/启动/AGERC、EH 自定义/SEH translator、线程/TLS、varargs/alloca、CRT 边界、host 栈/4G、host 工具链/ABI、验收 oracle。
- §3.2 增加未决：host ABI/canonical、EH 匹配机制、SEH translator、CRT 替换边界、host 栈、动态模块、线程、验收 oracle；不要把这些留到实现中“到时候再说”。

### 新增建议章节
1. 地址空间/句柄/ABI 合同
2. 模块装载/启动
3. 函数发现/函数地址表/shim 句柄
4. EH/SEH 翻译
5. shim ABI/迁移
6. 宿主工具链/平台
7. 翻译器工程形状/诊断/覆盖
8. 验收/基线

---

## 9. 原型候选（供后续原型阶段，EA/函数名待二进制代理复核）

> 目标：覆盖“系统库 + 不同业务区域 + 不同形态”，不追求大函数；先能编译/调用，再覆盖 EH/SEH/线程/动态模块。下列 EAs 来自 `.lst` 与 `disasm-fn.mjs callers` 抽查，**不是完整函数边界结论**。

| 候选 | EA / 站点 | 为什么有代表性 | 需要覆盖的形态 |
|---|---|---|---|
| `sub_412290` | `0x412290`（由 `_WinMain@16` 调用） | 业务主函数/命令分发；`_set_se_translator`（`0x4122CE`）、`_set_new_handler`（`0x4122D8`）、多个 catch（`Command_*`/`SE_Exception`/`BadAlloc`）、`__unwind`、大栈帧 | SEH translator、自定义 EH、catch 类型匹配、CRT shim、全局/对象 |
| `sub_4539B0` | `0x4539B0`（取址于 `sub_412290`） | SEH translator：从 `_EXCEPTION_POINTERS` 构造 `SE_Exception` 并 `__CxxThrowException`（`0x4539D6`） | SEH→C++ 桥、guest 异常对象、ThrowInfo |
| `sub_40ED40`（或 owner `0x40ED90` 的 catch） | catch `0x40F6FF` `Command_ShowMessage_Exception` | 业务异常 catch 类型（非 stdlib） | RTTI catch 匹配、cleanup、业务异常 |
| `sub_418B90` | `0x418BC7` / `jpt_418BC7` | 56 个 switch 跳表之一 | 函数内 computed goto/switch、基本块 |
| `sub_401100` | `0x401100`（`__alloca_probe` 0x401116；chunk 0x513410） | 业务/CTL 函数，3 参数 thiscall；和 alloca/chunk | `alloca`/动态栈、function chunk、EH/this |
| `sub_48C950` | `0x48C950`（`0x48CC3B mov edi, wsprintfA; call edi`） | 间接调用 + 可变参导入 | 函数指针句柄、shim 句柄、可变参 lowering |
| `sub_48E730` | `0x48E730`（`0x48E74B LoadLibraryA("AGERC.DLL")`；GetProcAddress 0x48E7A8/BA/CC） | 动态模块/AGERC、`GetProcAddress` 返回函数句柄；WinMain 可达 | 模块装载、导出/函数句柄、COM/RCDLL 对象 |
| `sub_4025F0` | `0x4025F0`（CreateThread 0x40261A） | guest 线程创建 | 线程模型、event/TLS、每线程上下文（若前提成立） |
| `sub_4B5CF0` | `0x4B5CF0`（CreateThread 0x4B5FE4，start `sub_4B5AA0`） | 61 个 event + 线程；更强的多线程证据 | 线程/同步/句柄，可能较复杂 |
| `sub_47B3A0` | `0x47B3A0`（`__beginthreadex` 0x47B407） | CRT 线程包装 | CRT/线程 API、TLS |
| `sub_4E73EB` / `0x4E7094` | cookie check / `___CxxFrameHandler3` | 系统库/CRT 生成形态（若选择翻译 CRT） | GS cookie、EH runtime 替换边界 |
| `sub_43E9F0` | `0x43E9F0`（`__alloca_probe` 0x43EA07） | 另一处 alloca | 动态栈/物化 |

**原型前置建议**：至少先有一个“最小竖切”——arena + 内存 helper + 函数表 + 至少一个 shim 句柄 + 一个无 EH 的业务函数直呼；然后再加入 `sub_418B90`（switch）、`sub_48C950`（varargs/间接 shim）、`sub_401100`（alloca/chunk）、`sub_40ED40`（自定义 catch）、`sub_412290`/`sub_4539B0`（SEH/EH）。不要在 ABI/EH/模块定义未定时直接选一个大函数全量生成。

---

## 10. 限制

1. **二进制核实是抽查而非完整**：函数唯一数、EH 唯一函数数、全部间接目标、AGERC 导出实现、运行期线程/异常可达性都未完整核实；`__CxxFrameHandler3`/catch 计数是 `.lst` 引用/注释计数，不是唯一函数/块数。完整结论以二进制核实代理为准；若与我的读数冲突，请显式记录（不要静默覆盖）。
2. **未做编译/运行实验**：host stack in arena、4G 对齐、TEB/栈探测/异常展开、host 编译器 ABI/flags、4G 分配都只做设计分析，`[待核]`；本报告不声称这些已经不可行。
3. **未做产品构建/全量测试**：没有验证现有产品的构建/测试状态；没有对 `apps/emulator-lift` 做任何运行。
4. **未读 AGERC.DLL 的完整代码**：只确认了 AGE 侧 `LoadLibraryA("AGERC.DLL")` + 3 个导出解析的调用形态；AGERC 是否有代码执行、如何处理，`[待核]`。
5. **未审旧实现细节**：`shims.h` 只用于看现有 shim 接口形状；旧 AOT/v13 的具体机制不作为新方案前提，也不在本报告被评价。
6. **没有替用户裁决**：EH/SEH 支持范围、线程支持、AGERC 翻译/只 shim、host stack 方案、host ABI 方案、验收 oracle 都是选项；本报告只给证据/影响/代价，最终取舍由用户/parent 决定。
7. **报告没有修改方案文件**：本文件只记录 review；任何方案改动由父级/用户决定。

---

## 11. 给父级的一句话

**可保留整体策略，不建议按“仅措辞细化”直接进入原型**：先补 A1–A13（尤其 A1 ABI/句柄、A2 程序装载、A3 函数表/shim 句柄、A4 EH/SEH、A5 物化），同时把 B1–B8 的判据补齐；其中 B1（host ABI 签名）必须在原型前定，B2（业务自定义 EH + SEH translator）、B3（线程）、B4（动态 AGERC）需要用完整二进制/运行期证据判定。若这些前提最终被证实为“边缘/不可达”，则 A 类修订就足够，策略不变；否则需要扩大方案范围。
