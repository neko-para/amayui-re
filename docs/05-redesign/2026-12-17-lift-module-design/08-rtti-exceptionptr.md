# 08 — RTTI / exception_ptr（lift 模块设计）

> **日期**：2026-12-17。**性质**：模块设计，不是实现；实现落点与构建形态由后续 `apps/` 新目录决定。
> **范围**：guest RTTI（`typeid` / `dynamic_cast` / TypeDescriptor / COL / 类型匹配）与 `std::exception_ptr`（启动/退出对象模型、条件路径 `current_exception`/rethrow、跨线程对象）。
> **前提**：`../2026-12-17-lift-technical-plan.md`、`../2026-12-17-lift-verification/decisions.md`、`summary.md`，以及各核实报告（下文以 `[rtti-exception]`、`[eh-patterns]`、`[seh-bridge]`、`[cost-eh]`、`[tls-lifecycle]`、`[abi-signature]` 引用，均为 `2026-12-17-lift-verification/` 下文件）。
> **口径**：win x64 与 macOS arm64 同等重要；所有 guest 可见 Win32 接口由 shim 实现、不透传宿主系统；用户已定 **RTTI 直接支持**；线程只做 DirectSound + WinMM（Concurrency/PPL/WMV/MP4 条件路径不支持）；验收不设独立 oracle、按存档跑已知路径；Stage 0 与完整集分开，不把 Stage 0 当完整集。
> **标签**：`[已核]` 取自核实报告或本文直接按 PE 字节复核的事实；`[推断]` 由已核事实推出、尚未做宿主实验；`[待核]` 需要运行期/实验；`待其他模块确认` 见 §4.6。本文不替 06/07/11 裁决；只定义本模块设计、接口与约束。
> **复核修订（2026-12-17）**：已按 `RESOLUTIONS.md` A1–A32 与 `review-a.md`/`review-b.md` 修订；处理项、裁决与仍待确认项见 **§9**。**review-a-post P2**：`type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea)` 的第一参是 **HandlerType* 的 guest EA**（`pType@+4`/`adjectives@+0`），不是 TypeDescriptor*/`handler.pType`；06 传 `handler.handler_type_ea`。冻结接口：`___TypeMatch` = 08 helper canonical（11 route **R(08)**，A6）；06 的 catch 匹配调用 `rtti::type_match`（A6）；07 的 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)` 是唯一 fault/记录/搜索契约（A1/A2）；PTD 归 11/guest CRT、经 11/07 accessor（A9）；启动 `exception_ptr` 路由唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep，A13）；`__ExceptionPtr` 是独立 guest 对象（A23）；`EncodePointer`/`DecodePointer` 是 32 位不透明值、数据/函数边界按 A27；G/H 重抛引用 06 的 `raise_cxx_from_record`（A32，默认 N 不提供）。

---

## 0. 摘要（先看）

1. **RTTI 不需要另造一套宿主类型系统。** guest 的 RTTI 就是 guest 镜像里的 MSVC x86-32 数据（TypeDescriptor / COL / CHD / BCA / BCD）与已经链接进镜像的 CRT 代码（`___RTtypeid` / `___RTDynamicCast` / `type_info::operator==` / `___TypeMatch`）。**主方案**：`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 及辅助/ctors 作为普通 guest 函数翻译（T 默认；08 可改 R）；**`___TypeMatch` 由 08 的 `type_match` helper 作为 canonical（11 route = R(08)，A6；默认不生成 guest T 版本）**；它们的 `__CxxThrowException` 由 06 的 host throw 承载、SEH4 帧由 06/07 的搜索/展开处理；**不使用宿主 `type_info`/宿主 RTTI**。Stage 0 同样走 T：正常成功路径照常执行，失败 throw/AV 走 06/07 的终止合同。
2. **08 自己的“RTTI 表示”只有两类**：① 构建期的 `RttiModuleManifest`（数据图 + 运行时操作站点 + 诊断；**不用于决定运行期行为**）；② 运行期只读 guest 数据的类型名/匹配 helper（`td_name`/`td_equal`/`type_match`，`type_match` 是 06 通用 catch 匹配的 canonical 谓词，`td_equal` 只对应 `type_info::operator==`/异常规格）。**运行期没有 TypeDescriptor 注册表**；未知类型、跨模块（AGERC）类型按 guest 名字在 arena 里比较，天然可用。
3. **备选 R 路线**（仅当 11 把 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 列入 CRT `replace` 名单时；`___TypeMatch` 恒为 R(08)）：由 08 提供 guest 数据驱动的 `rt_typeid`/`rt_dynamic_cast`/`td_equal` 等价 helper；必须保留 `bad_typeid`/`bad_cast`/`__non_rtti_object` 的 guest 对象与 ThrowInfo，并显式登记 AV→`__non_rtti_object` 的 SEH4 filter 行为差异（§3.3）。
4. **`std::exception_ptr`**：guest 实现是 guest 堆上的 `std::tr1::shared_ptr<__ExceptionPtr>`（`__ExceptionPtr` 0x54 字节，独立 guest 对象，A23）。启动/退出无条件执行 `_InitBadAllocException`（XCU `0x51D560` → `0x51C2A9`）与 atexit `0x51C423`，**不读 PTD、不调 `current_exception`**。主方案：**保留 guest 对象模型，作为普通 guest 代码翻译执行**；启动/退出路由是唯一的 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep，08/11 来源，A13；06/01/12 派生）；`EncodePointer`/`DecodePointer` 由 10 的 shim 提供，其值是 32 位不透明值（A27，`__ExceptionPtr` 编码的是数据地址）。
5. **`std::current_exception` / rethrow**：guest `std::current_exception`（`0x4FE7B9`）唯一调用点 `0x4FE85D` 在 PPL `_TaskCollectionBase::_RaisedException`；PPL 只由 WMV/MP4 的 MFSession 构造，本安装 171 部影片全 `.MPG` ⇒ 正常路径不进入。默认策略（Stage 0 与完整集都适用）：**不支持该条件路径（N），在 guest exception_ptr 的 current/rethrow 入口加响亮 gate（terminate）**；若将来选 G/H，重抛统一引用 06 的 `eh::raise_cxx_from_record`（A32；默认 N 下 06 不提供、07/08/11 显式 gate），详见 §3.6/§9。
6. **PTD 的异常字段**（`+0x88` 当前异常记录 / `+0x8c` 当前 context / `+0x90` uncaught 计数 / `+0x98` 待析构链 / `+0x20c` rethrow 标志）**是 guest 对象、归 11/guest CRT**（A9）；05 的 `GuestThreadCtx` 只提供 `eh_state*`（06 `EhThreadState`）与 `fault_state*`（07 `ThreadExceptionState`）槽。06/07 对 PTD 字段经 11 的 accessor 读写；**08 不自行读写 PTD**（默认 N 不碰；G/H 只经 11/07 的接口，不直接访问字段）。
7. **两端**：guest 数据/名字/布局完全相同；宿主 MSVC x64 与 Itanium/AAPCS64 的差异只影响宿主侧编译与展开，不进入 guest 语义。所有 guest 指针/句柄用 32 位 `g32`，不用宿主指针；**12 B7 已定生成源默认关闭宿主 RTTI**（`/GR-`、`-fno-rtti`），08 要求关闭并由 12 做构建期符号检查（§3.10）。

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块覆盖

1. **guest RTTI 数据**：`??_R0` TypeDescriptor、`??_R4` Complete Object Locator、`??_R3` Class Hierarchy Descriptor、`??_R2` Base Class Array、`??_R1` Base Class Descriptor、`??_7type_info@@6B@` 与多态类 `vtable[-1]` 的 RTTI 指针；识别它们、校验指针图、保证原样保留（**原文**，不重建）。
2. **guest RTTI 运行时操作**：`___RTtypeid`、`___RTDynamicCast`、`type_info::operator==`（T 默认，08 可改 R）及依赖的 `FindCompleteObject`/`PMDtoOffset`/`FindMITargetTypeInstance`/`FindVITargetTypeInstance`/`_strcmp`/`bad_typeid`/`bad_cast`/`__non_rtti_object` 构造函数的识别、翻译/替换边界、失败语义（null、无 RTTI 数据、AV、`isReference`）；**`___TypeMatch` 固定为 08 helper canonical（11 route R(08)）**，其 guest T 版本默认不生成（A6）。
3. **异常类型匹配接口（给 06）**：按 guest TypeDescriptor 名字与 guest 元数据（ThrowInfo/CTA/CT/HandlerType）的匹配原语和完整谓词；明确 `type_info::operator==` 与 `___TypeMatch` 是**两个不同谓词**（+9 vs +8、CT properties/HT adjectives/TI attributes 约束），**通用 catch 匹配用 `type_match`（canonical）**，`td_equal` 只用于 `type_info::operator==`/异常规格。
4. **`std::exception_ptr` 对象模型**：guest `__ExceptionPtr`（0x54 B）/`shared_ptr` 的构造/拷贝/析构/复制、`_CopyException`/`_CallCopyCtor`、`_InitBadAllocException`、启动 XCU 与 atexit、`_BadAllocException` 回退、`EncodePointer`/`DecodePointer` 依赖；启动/退出与 Guest EH 运行时/ThrowInfo/CTA 的接口。
5. **条件路径**：`std::current_exception`（`0x4FE7B9`）/rethrow 包装（`0x4FE7D1`）/`__ExceptionPtr::_CurrentException`/`_RethrowException` 的识别、默认不支持时的响亮 gate、以及“若将来支持”的 PTD 同步/替换选项。
6. **宿主 RTTI 隔离与两端**：guest 可见路径不使用宿主 `type_info`/`typeid`/`dynamic_cast`/`name()`/`what()`；win x64 与 macOS arm64 的宿主 ABI 差异只在实现侧；SSE/NEON 与 RTTI 无关。
7. **验证/观测**：构建期静态检查、运行期探针（EA 见 §6.3）、存档已知路径（Live2D/TITLE/ADV）验证；无 oracle、不做完全一致状态比较。

### 1.2 非目标（由其他模块负责）

| 不做 | 归属 / 说明 |
|---|---|
| 硬件 fault 捕获、故障点→guest EA、`ER`/`CONTEXT`/`SE_Exception` 合成、per-thread translator、安全转移点、`FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)` | **07**；08 只引用 07 的 `FaultRecord`/`GuestExceptionView`（不定义 `ForeignRecord`/`FaultInfo`；A1/A2），不实现搜索/捕获 |
| C++ EH 元数据→host try/catch/landing pad、catch 对象 copy/dtor、rethrow/嵌套/同帧、SEH4 scope/filter/cleanup/`0x4F1290`、`__CxxThrowException`/`___CxxFrameHandler3` 的替换 | **06**；本模块只提供 TypeDescriptor 名字/匹配谓词、异常对象类型接口、`exception_ptr` 接口 |
| RTTI/exception_ptr 相关指令的解码/IR/低层 C++ 生成、函数入口发现/ABI 签名/函数表 | **03 / 02**；本模块只给“哪些函数/数据是什么”的清单与约束 |
| 栈机制、host RSP→arena、线程/TLS/FLS 基础设施、`GuestThreadCtx::eh_state*`/`fault_state*` 槽、线程生命周期；PTD（guest 对象）本体/分配/访问器 | **05**（槽/生命周期）与 **11/guest CRT**（PTD owner/accessor）；08 不读写 PTD（A9） |
| ABI（含 guest ABI 的 host lowering）、指令生成中的 `typeid`/`dynamic_cast` 表达式（不应出现） | **02 / 03** |
| Win32 shim 架构、`EncodePointer`/`DecodePointer`/`RaiseException`/`RtlUnwind` 的具体实现、回调边界 | **10**（与 07/11） |
| CRT/STL 的翻译 vs 替换总策略、`__CxxThrowException`/EH runtime 符号归属、`_InitBadAllocException`/`__ExceptionPtr` 的CRT 清单、`_strcmp`/`_CallCopyCtor` 等 helper 的最终归属 | **11**；本模块给行为合同与建议 |
| 硬件 fault/translator 的 Stage 0 终止、`FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`；`__XcptFilter` 的 FP/CRT 语义 | **07**（fault/搜索/记录）、**09**（FP 码表/`__XcptFilter` 语义）、**11 T(full)**（`__XcptFilter` 唯一 owner）、**06**（SEH4 filter 中调用/消费）；**A17**。08 只消费、不实现 |
| 构建管线、诊断/退出码/测试注册、两平台构建参数 | **12** |
| AGERC/跨模块 RTTI 的独立研究（本轮延后） | **01/04/06**（后续）；本模块只保证“按名字比较”的运行时机制与接口预留 |

### 1.3 前提事实与证据基线（不重做核实）

| 事实 | 关键读数 / 锚 | 引用 |
|---|---|---|
| Live2D 正常路径需要 RTTI | `sub_4C4320` draw 循环 → `IDrawData` vtable+0x14 = `DDTexture` 槽 `0x4C87B0`；其体内 `0x4C87EF ___RTtypeid`、`0x4C87FD type_info::operator==`、`0x4C8815 ___RTDynamicCast`；238/238 `.MOC` 含 type 70 `DDTexture`（合计 5047）；TITLE/ADV 已有 Live2D 运行记录 | `[rtti-exception §0/§5.1/§5.2]`、`[summary §1]` |
| `sub_4C87B0` 归属 | `live2d::DDTexture` vtable `0x52EDF8` 第 5 槽（+0x14）；IDA 的 Concurrency 名来自 13 字节 setter 的假符号 | `[rtti-exception §1.1]` |
| RTTI 运行时入口/调用点 | `___RTtypeid` = `0x4EE490`（0x7D 字节，折叠）、`___RTDynamicCast` = `0x4EE7A5`（0x140，折叠）；`___RTtypeid` 调用点 1 处（`0x4C87EF`）；`___RTDynamicCast` 2 处（`0x4C8815`、`0x50DF1E` 条件）；`type_info::operator==` 3 处（`0x4C87FD`、`0x4F05F8`、`0x50C5FD`）；`___TypeMatch` 2 处（`0x4EFF2F`、`0x4F06F2`） | `[rtti-exception §1.1/§0]`；`___TypeMatch` 调用点本文按 PE 字节复核 |
| `___RTtypeid` 语义（按 PE 字节复核） | `inptr==0` → 构造 `std::bad_typeid`（TI `0x54C90C`，消息 `0x5302E0`）；否则 `vt=*p; col=*(vt-4); td=*(col+0xC)`；`td==0` → 构造 `std::__non_rtti_object`（TI `0x54C8FC`，消息 `0x5302BC`）；返回 `td`；AV 由 SEH4 filter `0x4EE4EF` 接走，handler `0x4EE503` 构造 `__non_rtti_object`（消息 `0x530298`）并抛出；成功路径 `__SEH_epilog4`、返回 | 本文按 PE 字节复核（`0x4EE490`..`0x4EE50B`）；`[seh-bridge §1.9.3/§1.9.4]` |
| `___RTDynamicCast` 语义（按 PE 字节复核） | `inptr==0` → 返回 0；否则读 COL/CHD，简单路径在 BCA 中先找 **TargetType**（`[ebp+0x14]`），再从其后找 **SrcType**（`[ebp+0x10]`）；找到 → `complete + PMD(targetBCD)` 返回；失败且 `isReference` → 构造 `std::bad_cast`（TI `0x54C990`，消息 `0x530304`）并抛出，否则返回 0；AV → `__non_rtti_object`（消息 `0x530298`）；CHD attributes bit0 走 MI/虚基 helper（`0x4EE547`/`0x4EE64F`） | 本文按 PE 字节复核（`0x4EE7A5`..`0x4EE8E3`）；`[rtti-exception §1.1]` |
| RTTI 数据量 | `??_R0` 365 个定义、`??_R4` 336、`??_R3` 345、`??_R2` 345、`??_R1` 413、`??_7type_info@@6B@` 1；`??_R0` 对象 `+0` = `??_7type_info@@6B@`、`+4` = 0、`+8` = 内联名字（`.?AV...`）；vtable 前 4 字节（`vtable[-1]`）指向 COL | `[rtti-exception §1.3]`；本文按 `dd` 定义计数（2026-12-17） |
| `type_info::operator==` | `0x4E6FE7`（0x20 字节）：对 `this+9` 与 `arg+9` 做 `_strcmp`，返回相等布尔；**从 +9 开始（名字首字符之后）** | 本文按 PE 字节复核；`[rtti-exception §1.3]` |
| `___TypeMatch` | `0x4EFC8A`（0x5F 字节）：`(HandlerType*, CatchableType*, ThrowInfo*)`；`pType==0`（catch-all）→ 1；否则比较两个 TypeDescriptor 名字（都从 `+8` 起，指针相等或 `_strcmp`）；`CT.properties & 2` 要求 `HT.adjectives & 8`；`TI.attributes & 1/2` 要求 `HT.adjectives & 1/2`；失败返回 0 | 本文按 PE 字节复核（调用点 `0x4EFF2F`/`0x4F06F2` 传 `[record+0x1C]` = ThrowInfo） |
| `type_info::name()` 不存在 | 全镜像无符号、无调用；`type_info` vtable `0x52FD5C` 只有 scalar deleting dtor（`0x4E6FC6`），没有 `name()`/`operator==` 虚槽 | `[rtti-exception §1.3/§1.6]` |
| `exception::what()` | 定义 `0x4E8782`（0xD 字节）：`return this[+4] ? this[+4] : 0x52FDB0("Unknown exception")`；`.lst` 里 29 行全是 `.data` vtable 槽引用，**无直接 call**；虚拟调用未完全排除 | `[rtti-exception §1.6]` |
| 启动/退出 exception_ptr 无条件 | XCU 表 `0x51D560 = 0x51C2A9`，`__cinit` 遍历；`0x51C2A9` → `_InitBadAllocException 0x50CBB1` → `_CopyException 0x50CA1F`（构 `EHExceptionRecord`：`0xE06D7363`、magic `0x19930520`/`0x1994000`、ThrowInfo `0x544044`）→ `__ExceptionPtr(EHExceptionRecord*,bool) 0x50C332`（0x54 B）→ `_CallCopyCtor 0x50C2BA`；退出 atexit `0x51C423` → `~__ExceptionPtr 0x50C46C` → `_DeleteExceptionPtr 0x50C66C`；**不读 PTD `+0x88/+0x90`、不调 `current_exception`**；成功路径不抛；失败（malloc 等）抛 `bad_alloc` | `[rtti-exception §1.4/§5.4]`、`[tls-lifecycle §1.4.2]` |
| `__ExceptionPtr` 对象模型（按字节复核） | 0x54 B：`+0x00..+0x4F` 是 0x50 B 的 `EHExceptionRecord` 拷贝（`+0x14` info[0]=magic、`+0x18` info[1]=拷贝后对象指针、`+0x1C` info[2]=`EncodePointer(ThrowInfo)`）；`+0x50` = 构造第二参数（0/1）；构造校验 `code/nargs/magic` 不合法 → terminate；`+0x18` 对象由 `operator new`/`_malloc_crt` 分配并按 CT 的 size/copyFunction 复制；析构 `DecodePointer(+0x1C)` 取 ThrowInfo、调 `pmfnUnwind`、再 `_free(+0x18)` | 本文按 PE 字节复核（`0x50C332`..`0x50C46C`）；`[rtti-exception §1.4]` |
| `current_exception`/rethrow | `std::current_exception 0x4FE7B9`，唯一调用点 `0x4FE85D`（`_TaskCollectionBase::_RaisedException 0x4FE813`，PPL）；`__ExceptionPtr::_CurrentException 0x50C912` 读 PTD `+0x88`（记录）与 `+0x90`（uncaught 必须 0）；无 `std::rethrow_exception`/`make_exception_ptr`/`nested_exception`/`std::exception_ptr` 符号；重抛包装 `0x4FE7D1`（`__ExceptionPtrRethrow 0x50C694` + Destroy），`_RethrowException 0x50C4D0` 经 `RaiseException` IAT（`0x50C5A9`） | `[rtti-exception §1.4/§5.4]`、`[tls-lifecycle §1.4.2]` |
| PPL 条件路径 | `sub_487A80` 按影片名含 `"WMV"`/`"MP4"` 置 `this[271]`；`sub_488DC0` 仅 `this[271]==1` 才建 MFSession `0x485620`（`0x485681 _TaskCollection`）；本安装 171 部影片全 `.MPG`，实跑走 DirectShow、MF 调用 0；`CreateOversubscriber` `0x50DEFE`/`0x50DF1E` 需 PPL scheduler + oversubscribe | `[rtti-exception §5.3/§5.4]`、`[summary §1]` |
| `FindHandler` 的 `type_info::operator==` | `0x4F05F8` 只在异常规格违例分支（PTD `+0x94` 非空）；544 个 FuncInfo 的 `pESTypeList` 全 0 ⇒ 静态不可达 | `[rtti-exception §5.5]`、`[eh-patterns]` |
| `_Get_deleter` 的 `type_info::operator==` | `0x50C5FD`，控制块 vtable 方法；无调用证据；仅 `get_deleter` 触发 | `[rtti-exception §5.5]` |
| PTD 异常字段 | `+0x88` 当前 `EHExceptionRecord*`、`+0x8c` 当前 context、`+0x90` uncaught/nesting、`+0x94` 异常规格、`+0x98` 待析构异常对象链、`+0x20c` rethrow/catch 标志；`+0x80` 是 translator | `[tls-lifecycle §1.2.2]`、`[rtti-exception §1.5]` |
| 镜像与基址 | imagebase `0x400000`，无 `.reloc`（DataDirectory[5]=0/0）；RTTI/vtable 内是 32 位**绝对 guest 地址**；**本版固定基址：AGE `0x400000`、AGERC `0x10000000`，不做运行期/构建期 `.reloc` 重定位；冲突即启动 abort**（A4）；重定位是未来独立设计（需同时处理 `.reloc` + 生成代码地址物化） | 本文按 PE 头复核；`[rtti-exception §1.5]`、`[04 §4.10]`、A4 |
| 旧假设反证 | `exception_ptr` 不是“只见定义”（有启动/退出真实执行与 PPL 调用点）；RTTI 不是“只在 Concurrency”（Live2D 正常路径）；`type_info::name()` 在 AGE 不存在；`___RTtypeid`/`___RTDynamicCast` 不是“只在 Concurrency” | `[rtti-exception §0/§4/§5.7]` |
| 路由/裁决（2026-12-17） | 通用 catch 匹配 = 08 `type_match`（canonical）；`___TypeMatch` = 11 **R(08)**，`td_equal` 仅 `type_info::operator==`/异常规格（A6）；启动 exception_ptr 唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep，A13）；PTD 归 11/guest CRT（A9）；`__ExceptionPtr` 独立 guest 对象（A23）；`EncodePointer`/`DecodePointer` 32 位不透明值（A27）；G/H 重抛引用 06 `raise_cxx_from_record`（A32，默认 N 不提供） | `RESOLUTIONS.md` A6/A9/A13/A23/A27/A32 |

> 注意两处设计陷阱，本文显式纠正：
> 1. **`type_info::operator==` 与 `___TypeMatch` 不是同一个比较**：前者比较 `TD+9`，后者比较 `TD+8`，且后者还有 CT/HT/TI 的引用/const/volatile 约束。通用 catch 匹配用 `___TypeMatch` 语义，不能拿 `type_info::operator==` 代理。
> 2. **`exception_ptr` 启动/退出与 `current_exception` 是两条路径**：启动/退出不读 PTD、不调 `current_exception`；不能因为“启动无条件需要 exception_ptr”就推出“PTD/current_exception 必须在正常路径支持”。

---

## 2. 识别策略

### 2.1 输入、构建期/运行期分工与产物

- **输入**：PE 原始字节（真源）+ 反汇编语料 `.lst`/符号名（**只作线索**；折叠区必须按 PE 字节重解码）。不把 `.c` 行号当锚。
- **两阶段**：
  - **Stage 0 识别**：找出 RTTI 数据/操作、exception_ptr 启动/退出/条件入口，确定 Stage 0 disposition（保留正常路径/失败 terminate/启动对象模型由 `StartupExceptionPtrRoute` 决定（默认 Keep）/条件路径 gate），并给 manifest。
  - **完整集识别**：在同一清单上补上 RTTI 运行时函数的“翻译/替换”路由（`___TypeMatch` 固定 R(08)；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认、08 可改 R）、类型匹配站点、SEH4 帧（与 06 的 per-owner 路由）、`exception_ptr` 与条件路径支持范围（PTD 归 11/guest CRT，A9）。
- **构建期**：解析 RTTI 数据图、识别运行时操作/入口、解析 exception_ptr 站点、生成 `RttiModuleManifest`/`ExceptionPtrSiteTable` 与诊断。**构建期不把 RTTI 图当作 ABI/函数发现依据**；它只作诊断、路由、验证清单。
- **运行期**：**不解析 RTTI 数据图、不建类型注册表**；所有类型查询按 guest 地址直接读 arena 数据（经 04 的访存 helper）；RTTI 运行时函数若走 T 路线就是普通翻译代码。唯一需要运行期“表”的是类型名/匹配 helper 的代码本身（读 guest 内存），以及（若 R 路线）构建期解析出的坏类型 ThrowInfo/构造器/消息地址。
- **输出**：
  - `RttiModuleManifest`：RTTI 数据条目（地址/种类/名字/图）、运行时操作站点（EA/函数/调用点/Throw 类型）、异常类型匹配站点（06 用）、`exception_ptr` 站点、**Stage 0/完整集路由配置**、诊断。
  - `ExceptionPtrSiteTable`：启动 XCU/atexit、坏分配对象模型、条件路径入口与 gate 集合；启动保留/stub 由唯一 `StartupExceptionPtrRoute { Keep, Stub }`（A13）给出。
  - 可选 `RttiRuntimeSites`（仅 R 路线）：坏类型 ThrowInfo、异常构造器、消息字面量、TD 等构建期解析地址；`___TypeMatch` 恒走 08 helper，不需要 guest T 站点。

### 2.2 RTTI 数据的识别信号

数据布局的完整定义见 §4.1；识别只依赖以下字段与不变量（**不依赖宿主 RTTI**）：

| 数据 | 识别信号（构建期读 guest 字节） | 备注 |
|---|---|---|
| TypeDescriptor（`??_R0`） | 4 字节对齐；`+0` = `??_7type_info@@6B@` 地址；`+4` = 0（运行时内部引用）；`+8` 是 NUL 结尾名字（观察到的类名以 `.` 开头，如 `.?AVDDTexture@live2d@@`；简单类型名如 `.PAD`） | 名字是**内联**，不是指针；`operator==` 比较 `+9`，`___TypeMatch` 比较 `+8` |
| Complete Object Locator（`??_R4`） | `+0` signature（本镜像 0）；`+4` offset；`+8` cdOffset；`+0xC` 指向有效 TypeDescriptor；`+0x10` 指向有效 CHD；`+0x14` 不存在（x86 无 pSelf） | 多态类 vtable 的 `vtable[-1]` 指向它 |
| Class Hierarchy Descriptor（`??_R3`） | `+0` signature；`+4` attributes；`+8` `numBaseClasses`；`+0xC` 指向 BCA；BCA 的 `numBaseClasses` 项都指向有效 BCD | 本镜像观察 attributes=0（无 MI/虚基样本） |
| Base Class Array（`??_R2`） | `numBaseClasses` 个 `g32` 指向 BCD；顺序为 most-derived first | 例：`DrawParam_D3D` = {DrawParam_D3D, DrawParam, LDObject} |
| Base Class Descriptor（`??_R1`） | `+0` 指向 TypeDescriptor；`+4` numContainedBaseClasses；`+8` mdisp；`+0xC` pdisp；`+0x10` vdisp；`+0x14` attributes；`+0x18` 指向 CHD | 本镜像 CT/BCD 的 PMD 全 `(0,-1,0)`；BCD attributes 观察 `0x40` |
| vtable RTTI 槽 | vtable 起始地址前 4 字节 = COL 地址；vtable 本身在 02 的 vtable 扫描中已识别 | `vtable[-1]` 不是函数入口；02 不得把它当代码 |
| ThrowInfo/CTA/CT | 由 06/08 共用识别：ThrowInfo 16 B `{attributes,pmfnUnwind,pForwardCompat,pCatchableTypeArray}`；CTA `{n, ptr...}`；CT 28 B `{properties,pType,mdisp,pdisp,vdisp,sizeOrCopyOffset,copyFunction}` | 35 TI、65 CT；CTA 1/2/3 = 8/24/3；`pType` 指向 TypeDescriptor |

**判定规则**：
- **TypeDescriptor 的种子**可以用符号名提示（`??_R0...`、`??_7type_info@@6B@`）——仅作**线索**；必须用上述结构校验（`+0` 指向 type_info vtable、`+8` 名字在映射区内且有 NUL、指针落在镜像窗口内）。符号名缺失/错误不影响正确性，只影响诊断与表条目覆盖；若提示与结构不符，记 `rtti_hint_mismatch`，以结构为准。
- **COL/CHD/BCA/BCD** 同样按指针图从 TypeDescriptor/COL 种子展开，而不是只按符号名；图中指针必须落在已映射模块窗口（01/04 提供），越界/未对齐/成环/自引用 → 诊断（不静默当有效）。
- **vtable RTTI 指针**：对 02 已识别的每个 vtable，读 `vtable[-1]`；若它是已校验 COL，则记录 `COL→vtable` 反向关系；若它不在 COL 表中，记录 `vtable_without_rtti`（**不是错误**：并非所有多态 vtable 都有 RTTI 数据/可能落在 RTTI 表外；运行期 guest 自己会处理）。
- **数据与代码分开**：`??_R0`/`??_R4`/`??_R3`/`??_R2`/`??_R1` 与 vtable 数据都是**数据**；其值可能指向函数（`copyFunction`、`pmfnUnwind`、vtable 槽）或函数入口的地址取用，这些由 02/06 的函数发现负责；**08 不把数据地址注册成函数入口**。
- **镜像基址（A4）**：RTTI 中全是 32 位绝对 guest 地址。**本版固定基址：AGE `0x400000`、AGERC `0x10000000`，不做 `.reloc` 重定位；冲突即启动 abort**；重定位是未来独立设计（需同时处理 `.reloc` + 生成代码地址物化），本版不在运行期修正 RTTI/vtable 绝对指针，也**不得**把 RTTI 指针重写成宿主指针。
- **数据/函数入口边界（review-b M19）**：`??_R0`/`??_R4`/`??_R3`/`??_R2`/`??_R1`、`ThrowInfo`/CTA/CT、RTTI 名字/基类数组都是**数据**，不是函数入口；vtable 扫描不依赖 RTTI 类型（02 按 `??_7`/COL/槽/对象构造识别，不读/比较 TypeDescriptor）；RTTI 运行时/折叠 helper（`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`/`___TypeMatch`/`Find*`/ctors）才是函数，按 02 的根清单补根。`___TypeMatch` 走 08 helper（R(08)），不生成 guest T 默认；数据中的 `pmfnUnwind`/`copyFunction`/vtable 槽按 02 的 T-FNPTR/T-EH 分类，不是 08 的根。

### 2.3 运行时操作/入口的识别

**识别目的**：清单/诊断、Stage 0 的 gate、完整集的路由、与 02 的入口覆盖对账。`___TypeMatch` 固定 R(08) helper（A6）；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 默认 T、08 可改 R。T 路线下识别失败只影响诊断/路由；R 路线（含 `___TypeMatch`）失败则构建期 abort（§5.1）。

**主识别规则（语义锚，不按 EA 硬编码）**：

1. 找到 TypeDescriptor 名字 ∈ {`.?AVbad_typeid@std@@`, `.?AVbad_cast@std@@`, `.?AV__non_rtti_object@std@@`}（名字是数据，不是符号名）。
2. 找到 CTA 主项指向这些 TypeDescriptor 的 ThrowInfo（例如 `0x54C90C` bad_typeid、`0x54C990` bad_cast、`0x54C8FC` non_rtti）。
3. 找到 `__CxxThrowException`（06 已识别函数本体）的直接调用点，其 ThrowInfo 实参（压栈立即数/已解析常量）是上述 ThrowInfo 之一；**包含该调用点的函数**即 RTTI 运行时候选：
   - 同时引用 `bad_typeid` 与 `non_rtti` 类型、且对 `inptr` 判空 → `___RTtypeid` 候选；
   - 同时引用 `bad_cast` 与 `non_rtti`、有 5 个参数（`inptr,VfDelta,Src,Tgt,isRef`）→ `___RTDynamicCast` 候选；
   - 函数体读取 vtable/COL（`*(*p-4)`）与 TypeDescriptor（`+8/+9` 名字比较）→ 结构校验。
4. 统计到候选数量（本镜像预期 1 / 2）与调用点（`0x4C87EF`/`0x4C8815`/`0x50DF1E`）作为 manifest 读数；**不把“数量等于 1/2”写成运行期断言**（不同模块/AGERC 可不同）。
5. `type_info::operator==` 候选：函数体对 `this+9` 与 `arg+9` 做 `_strcmp` 并返回布尔（`0x4E6FE7` 的形状）；`___TypeMatch` 候选：读取 `(HT*.pType, CT*.pType, TI*)` 并按 §3.2 的约束做名字比较/属性判定（`0x4EFC8A` 的形状）。二者用**结构校验**（调用点/偏移/常量）而不是仅名字；`_strcmp` 是共同依赖的 CRT 函数。**路由**：`type_info::operator==` 默认 T（08 可 R）；`___TypeMatch` 固定 **R(08)/helper canonical**（A6）——识别它只用于清单/对账；默认不生成 guest `___TypeMatch`；若保留 guest T 版本，必须与 helper 逐位等价并由 08 夹具锁定（默认不需要）。
6. 辅助函数（`FindCompleteObject`/`PMDtoOffset`/`FindMITargetTypeInstance`/`FindVITargetTypeInstance`）由 `___RTDynamicCast` 的直接调用边（解码后）发现；它们（以及 `bad_typeid`/`bad_cast`/`__non_rtti_object` 构造器）是 02 的普通函数根；若 02 无法从 `___RTDynamicCast` 的折叠体解出调用边，则把它们列入 08 的 **要求清单**，由 02 从 PE 字节/数据引用补根。
7. 无法满足结构校验的“提示候选”只记诊断，不伪造；若 R 路线被选中而关键元数据（坏类型 TD/TI、构造器）解析失败 → 构建期 abort（§5.1）。

**Live2D 正常路径的识别（用于验证/路由，不用于运行期特判）**：

- 02/03 的调用图/虚调用解析应能给出：`sub_412290`/`sub_4B4040`/`sub_4B06D0`/`sub_4B0360`/`sub_4783D0`（Live2D 帧绘制封装）→ `Live2DModelD3D` vtable+0xC = `0x4BD060` → `sub_4C4320` → `IDrawData` vtable+0x14 的候选（`IDrawData` 唯一实现 `DDTexture` 的槽 = `0x4C87B0`）。
- `0x4C87B0` 内三条 RTTI 操作（`0x4C87EF`/`0x4C87FD`/`0x4C8815`）与参数类型：
  - `___RTtypeid(p)`，`p` 的实际动态类型应为 `DrawParam_D3D`；
  - `type_info::operator==(typeid(*p), &typeid(DrawParam_D3D))`（`0x4C87FD`）；
  - `___RTDynamicCast(p, 0, &TD(DrawParam), &TD(DrawParam_D3D), 1)`（`0x4C8815`；Src=DrawParam，Target=DrawParam_D3D，isReference=1）。
- 数据层验证：238/238 `.MOC` 含 type 70 `DDTexture`（`[rtti-exception §5.2]`）；`ModelContext.this[12]`/`[15]` 配对；draw 循环只在可见 `IDrawContext` 上调用 `IDrawData` vtable+0x14。
- **不要按 EA 特判**；上述链是 02 的虚调用/调用图证据 + 08 的数据验证清单，用于 manifest 与探针选择。

**条件路径（Concurrency）的识别**：
- 第二处 `___RTDynamicCast` 调用在 `SchedulerProxy::CreateOversubscriber 0x50DEFE`（`0x50DF1E`）；该函数只由 `ISchedulerProxy`/`UMSSchedulerProxy` vtable 槽间接调用（`0x53A6EC`/`0x53A734`），属 oversubscription。普通 MPG 路径不构造 MFSession/PPL scheduler ⇒ 正常为 0；这属于“条件路径/线程范围外”，按 D4 不支持，manifest 只登记，运行期触发走 gate/不支持路径（§3.6）。

### 2.4 `type_info::name()` / `what()` / `exception_ptr` / `current_exception` 的符号与调用点识别

| 对象 | 识别方式 | 本镜像结论 | 处理 |
|---|---|---|---|
| `type_info::name()` | 符号/名字或 vtable 槽扫描 | 无符号、无调用；`type_info` vtable 只有 dtor | **不实现、不引入**；若其他模块/后续出现，必须新增接口并复核（§8.2） |
| `exception::what()` | vtable 数据引用/直接 call 扫描 | 定义 `0x4E8782`；29 个 `.data` vtable 槽引用；无直接 call；虚拟调用未完全排除 | 保留 guest 对象与 vtable；不替换为宿主 `what()`（§3.10） |
| `std::exception_ptr` | 符号扫描 | 无独立符号（VS2010 别名 `std::tr1::shared_ptr<__ExceptionPtr>`） | 保持 guest 表示；不引入宿主 `std::exception_ptr` |
| `std::current_exception` | 符号/调用点 | `0x4FE7B9`；唯一调用点 `0x4FE85D`（PPL） | 默认不支持 + gate；见 §3.6 |
| `std::rethrow_exception` | 符号扫描 | 无符号；重抛包装 `0x4FE7D1`（`unknown_libname_18`）、`_RethrowException 0x50C4D0`、`__ExceptionPtrRethrow 0x50C694` | 同 current_exception；默认 gate |
| `_InitBadAllocException` | XCU 初始化表条目 + 语义 | `0x51D560=0x51C2A9`，无条件；`0x51C2A9` 调 `_InitBadAllocException`，登记 atexit `0x51C423` | 由 `StartupExceptionPtrRoute`（默认 Keep，A13）决定；Stub 需等价证明（§3.5/§5.4） |
| `__ExceptionPtr` API 集 | 语义/调用图：`0x50C332` ctor、`0x50C46C` dtor、`0x50CA1F` `_CopyException`、`0x50C2BA` `_CallCopyCtor`、`0x50C912` `_CurrentException`、`0x50C4D0` `_RethrowException`、`0x50C67F/0x50C86A/0x50C8E1/0x50C694/0x50CB73` create/destroy/copy/rethrow/current、`0x50C66C` `_DeleteExceptionPtr`、`0x50C8BC` `_BadAllocException` | 启动/退出路径与 PPL 路径 | 保留 guest 代码；条件入口 gate |

**异常类型匹配站点（A6）**：06 的 `FindHandler`/`CallCatchBlock`（做 CTA 遍历）与 `___TypeMatch`（`0x4EFC8A`）是 guest EH 运行时的一部分；06 完整集的 host 匹配循环对 CTA 每项调用 **08 的 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`**（canonical；`handler_type_ea` 是 **HandlerType* 的 guest EA**（`pType@+4`/`adjectives@+0`），不是 `handler.pType`/TypeDescriptor*）；`___TypeMatch` 的 11 route 为 **R(08)**，默认不生成 guest T 版本（若保留 guest T 版本必须与 helper 逐位等价并由夹具锁定，默认不需要）。`td_equal`（`type_info::operator==` 的 +9 语义）只用于 `FindHandler` 异常规格/其它 `operator==`，不用于通用 catch 匹配（§3.2）。

### 2.5 构建期 vs 运行期、误判/缺失/歧义

- **构建期**只做“识别/路由/清单/校验”；不把 RTTI 名字比较结果编译成“已知类型枚举”，也不生成 `typeid` 表。原因是：类型描述符是数据、可来自不同模块、可被运行期对象引用；按地址预计算表会在 AGERC/未知模块上失效。**按名字比较**是 guest 语义本身（`_strcmp`），保留它。
- **运行期查询**：`td_name(td)` 返回 guest 名字首址；`td_equal`/`type_match` 直接读 guest 字节。未知类型（不在构建期表）照样工作；表只用于诊断/核对。
- **未知/失败**：
  - RTTI 数据缺失/损坏：guest 代码自己处理（`___RTtypeid`/`___RTDynamicCast` 的 `td==0`/AV 路径 → `__non_rtti_object`）；T 路线原样保留；Stage 0 这些 throw 走 terminate；完整集按 06 的 host throw/SEH4 处理。构建期不要因为某个未被使用的 `??_R0` 图不完整而 abort（365 个 TD 中可能有不参与运行的类型）；只记诊断。**若某个被识别为 RTTI 操作的数据目标解析失败**，仍只记诊断（T 路线）；R 路线才 abort。
  - 运行时操作识别缺失：T 路线无影响；R 路线（含固定 R(08) 的 `___TypeMatch`）fail-closed（§5.1）：`___TypeMatch` 的 helper 是 canonical，不依赖识别 guest 函数；若 11/02 的根/route 表把 `___TypeMatch` 标成 T 造成双实现，构建期 abort（§5.1）。
  - 条件路径 gate 识别缺失：见 §3.6/§5.1，不能静默；优先依赖 05/10 的 PPL/MF 模块边界 gate，并记诊断。
  - RTTI 数据/函数入口边界按 02 §2.2.5：数据不是入口、vtable 扫描不依赖 RTTI 类型、host RTTI 关闭（§3.10）。

---

## 3. 生成 / 运行期设计

### 3.1 总体结构与主方案（T 路线）

```
guest 代码 (03 翻译)                           host runtime
  ___RTtypeid, ___RTDynamicCast,               rtti::td_name / td_equal / type_match   (08)
  type_info::operator==, FindCompleteObject,   （type_match = ___TypeMatch canonical, R(08)）
  PMDtoOffset, ...                        ──►   eh::throw_cxx / catch matching / SEH4      (06)
  bad_typeid/bad_cast/non_rtti ctors            FaultRecord / GuestExceptionView / guest_dispatch_search(view) (07)
  __ExceptionPtr / shared_ptr / startup    ──►  guest heap / shim                       (04/05/10/11)
```

- **主方案**：正常 RTTI 运行时（`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` + 辅助/ctors）与 exception_ptr 函数**作为普通 guest 函数翻译**（T 默认）；**`___TypeMatch` 不翻译，由 08 `rtti::type_match` helper 作为 canonical（11 route = R(08)，A6）**；03 不为 RTTI 生成任何宿主 `typeid`/`dynamic_cast` 表达式；06 的 host EH/SEH4（经 07 的 `guest_dispatch_search(view)`/`throw_selected`）接管 throw/搜索/展开；07 负责 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)` 与 AV；04 提供 guest 访存/guest 堆；10 提供 `EncodePointer`/`DecodePointer`/`RaiseException` shim；11 决定 CRT 函数 T/R（**建议 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`/exception_ptr 启动保留 T；`___TypeMatch` 恒 R(08)**）。
- **08 的运行时职责**：
  1. 提供只读 guest 数据的 `rtti::td_valid`/`td_name`/`td_equal`/`type_match`；**`type_match` 是 06 通用 catch 匹配的 canonical（`___TypeMatch` 语义，R(08)）；`td_equal` 只对应 `type_info::operator==`/异常规格**（A6）。
  2. 提供构建期生成的 `RttiModuleManifest`/门控配置消费接口（gate、诊断、路由）；启动路由 `StartupExceptionPtrRoute` 的唯一来源（A13）。
  3. 提供（仅 R 路线）`rt_typeid`/`rt_dynamic_cast` 等价 helper（`___TypeMatch` 的 helper 恒存在，不算可选）。
  4. 提供（仅支持条件路径时）`current_exception`/rethrow 的接口或 gate；G/H 重抛引用 06 的 `eh::raise_cxx_from_record`（A32）。
- **08 不**：不创建宿主 `type_info`、不注册类型、不把 guest 类型映射成宿主 C++ 类层次、不替换异常对象 copy/dtor（06）、不实现 SEH4/translator（06/07）。

**Build-time 数据模型**（详见 §4.2）：`RttiDataEntry`、`RttiRuntimeSite`、`ExceptionPtrSite`、`RttiModuleManifest`。**Runtime API**（详见 §4.3）：`rtti::*`。**路由配置**：`RttiRoute = T|R08`（`___TypeMatch` 恒 R08；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认、可选 R08）、`current_exception = Unsupported|HostSynced|GuestPTD`（默认 Unsupported）、**`StartupExceptionPtrRoute startup_exception_ptr_route = Keep|Stub`（默认 Keep；唯一来源，A13）**；由构建期按 06/11/12 的选择生成，**不能运行期降级**。

### 3.2 类型名比较与异常类型匹配接口

#### 3.2.1 两个谓词的精确语义（本文按 PE 字节复核）

```cpp
// TypeDescriptor: +0 vfptr, +4 spare, +8 inline name; guest 地址、32 位指针
// 所有读取经 04 的 guest memory helper（越界 = 读失败，不直接解引用宿主指针）

// 1) type_info::operator== (0x4E6FE7) 语义：
//    比较 this+9 与 arg+9 的 NUL 结尾字符串；相等返回 true。
//    （名字首字符被无条件跳过；本镜像所有名字以 '.' 开头，但不做“条件去点”）
bool td_equal(g32 a, g32 b) {
  if (!a || !b) return false;              // 宿主侧防御；guest 原码不判空
  return guest_strcmp_bounded(a + 9, b + 9) == 0;
}

// 2) type_info::name() 不存在：不要实现这个 helper；td_name 只返回 guest 名字首址（+8）
g32 td_name(g32 td) {                      // 0 = 无效/不可读
  if (!td || !guest_readable(td + 8)) return 0;
  return td + 8;
}

// 3) ___TypeMatch (0x4EFC8A) 语义：通用 catch 匹配谓词
//    08 canonical 原型（A6/P2）：
//      bool type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea);
//    handler_type_ea = **HandlerType* 的 guest EA**（不是 TypeDescriptor*，不是 handler.pType！）
//      HandlerType 布局：adjectives@+0, pType@+4, dispCatchObj@+8, addressOfHandler@+0xC
//    ct_ea = CatchableType* 的 guest EA：properties@+0, pType@+4, mdisp@+8, ...
//    thrown_ti_ea = thrown ThrowInfo* 的 guest EA：attributes@+0
//      （调用点传 exception record 的 Info[2] / record+0x1C）
bool type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea) {
  g32 ht_td = rd32(handler_type_ea + 4);   // HandlerType.pType（HT+4）
  if (ht_td == 0) return true;             // catch(...) / 无类型
  if (rd8(ht_td + 8) == 0) return true;    // 原码 0x4EFC9E 的边分支（空名字）
  g32 ct_td = rd32(ct_ea + 4);             // CatchableType.pType（CT+4）
  if (ct_td == 0) return false;            // 防御；原码会对 0 解引用
  if (ht_td != ct_td && guest_strcmp_bounded(ht_td + 8, ct_td + 8) != 0)
    return false;
  if ((rd8(ct_ea + 0) & 2) && !(rd8(handler_type_ea + 0) & 8)) return false;  // CT 要求引用
  uint32_t ti_attrs = rd32(thrown_ti_ea + 0);  // ThrowInfo.attributes（TI+0）
  if ((ti_attrs & 1) && !(rd8(handler_type_ea + 0) & 1)) return false;     // const
  if ((ti_attrs & 2) && !(rd8(handler_type_ea + 0) & 2)) return false;     // volatile
  return true;
}
```

- **实参契约（P2）**：`handler_type_ea` 是 **`HandlerType*` 的 guest EA**（`adjectives@+0`、`pType@+4`、`dispCatchObj@+8`、`addressOfHandler@+0xC`）；**不是 TypeDescriptor*，也不是 `handler.pType`**。`ct_ea` 是 CTA 项 `CatchableType*` 的 guest EA（`properties@+0`/`pType@+4`）；`thrown_ti_ea` 是 thrown `ThrowInfo*` 的 guest EA（`attributes@+0`；调用点 = record 的 `Info[2]`/record+0x1C）。`type_match` 读 guest 内存，不把任何指针转成宿主类型；**不得从 TypeDescriptor+4 取 pType**。**06 的 CTA 遍历**是：对 thrown `ThrowInfo.pCatchableTypeArray` 的每个 CT，调用 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`；命中后由 06 处理 `dispCatchObj`、PMD、`__BuildCatchObject`/copy、adjectives 等（§4.3 的 06 接口）。
- `type_info::operator==` **只**用于 `FindHandler` 的异常规格分支（`0x4F05F8`，当前 `pESTypeList=0` 静态不可达）与 `_Get_deleter`（`0x50C5FD`）；**不是通用 catch 匹配**。不要把通用匹配实现成 `td_equal`（差在 +9/+8 与约束）。
- `HT.adjectives` 观察值 0/8/9/0x40；`CT.properties` 观察 0/1（bit1 未出现）；`TI.attributes` 本镜像全 0。故上述约束在当前语料一般只表现为名字相等；**实现仍必须保留完整谓词**，以后出现基类/const/volatile/引用约束才有依据。
- 上面对 `CT.properties`/`HT.adjectives`/`TI.attributes` 各 bit 的命名（引用/const/volatile）是按 MSVC x86 RTTI ABI 的解释；**判据是位测试本身**，名字 `[待核]`。本镜像 `CT.properties` 只有 0/1、`TI.attributes` 全 0、`HT.adjectives` 只出现 0/8/9/0x40，因此当前实际只需要名字相等 + 0x40 catch-all；仍按位完整实现，避免未来语料/AGERC 出现约束位时错配。
- **名字比较的边界**：名字是 guest 内存中的 NUL 结尾字符串；`guest_strcmp_bounded` 必须在映射区边界内逐字节比较并限制长度（防止损坏数据导致宿主越界扫描）；比较结果与 `_strcmp` 相同（仅字节差/相等语义；不依赖 locale）。
- **失败语义**：`td_name` 无效返回 0；`td_equal` 无效返回 false；`type_match` 的 `handler_type_ea`/`ct_ea`/`thrown_ti_ea` 必须在调用前由 06 保证是有效元数据（构建期已知 HandlerType/CT；运行期 thrown TI 来自 throw）。若运行期读到无效元数据，06 的异常/诊断边界处理（不静默匹配、不把无效当 catch-all）。`HandlerType.pType==0`（`rd32(handler_type_ea+4)==0`）的 catch-all 是 guest 语义（不是“读失败”）；二者必须分开判断。

#### 3.2.2 与 06 §2.7/§3.8 的接口更新

06 原列为 `td_name`/`td_equal`；本文明确：

- **06 需要 08 提供**：`td_name`、`td_equal`（**仅** `type_info::operator==`/异常规格语义，+9）、**`type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea)`（完整谓词，canonical；+8 + CT properties/HT adjectives/TI attributes 约束）**。06 不应把通用匹配简化成名字比较；**第一参必须是 `HandlerType*` 的 guest EA（06 传 `handler.handler_type_ea`/等价 HT EA，不得传 `handler.pType`/TypeDescriptor*）**；第二参是 CTA 项 CT EA；第三参是 thrown ThrowInfo（`record+0x1C`）。06 的调用点对应 guest `___TypeMatch` 的 `0x4EFF2F`/`0x4F06F2`。06 的 `EhHandler`/HandlerType 表需保留 `handler_type_ea`（P2）；若只存 pType，必须补 HT EA，不能靠 reinterpret 把 TD 当 HT。
- 06 仍负责：CTA 遍历顺序、`dispCatchObj`、`HT.adjectives` 的 catch-all/`HT_IsStdDotDot` 语义、PMD 调整、catch 对象 copy/dtor、`__non_rtti_object`/`bad_typeid`/`bad_cast` 的 CTA 匹配结果消费；`type_info::operator==`/`td_equal` 只用于 `FindHandler` 异常规格/其它 `operator==`。
- **归属/路由（A6）**：`type_match` 的语义由 08 定义并实现（读 guest 数据）；**`___TypeMatch` 的 11 route = R(08)**，08 helper 为 canonical，**06 不调用 guest `___TypeMatch` 函数本体，默认不生成 guest T 版本**；06 不改 08 的 Predicate 语义。若未来保留 guest T 版本，必须与 helper 逐位等价并由 08 夹具锁定（默认不需要）。**不默认提供 `(pType, adjectives)` 重载**；如 06 无法保留 HT EA，须与 08 另立显式重载并同步改 `EhHandler`/夹具（P2）。

### 3.3 RTTI 运行时函数的等价实现

#### 3.3.1 T 路线（主方案）：翻译 guest 实现

**做法（A6 后的 T 列表）**：`___RTtypeid 0x4EE490`、`___RTDynamicCast 0x4EE7A5`、`type_info::operator== 0x4E6FE7` 以及 `FindCompleteObject`/`PMDtoOffset`/`FindMITargetTypeInstance`/`FindVITargetTypeInstance`/`_strcmp`/`bad_typeid`/`bad_cast`/`__non_rtti_object` 构造器等作为**普通 guest 函数**由 03 翻译、02 给入口/ABI、06 处理其 EH/SEH4、07 处理其 AV/foreign、04 提供访存。**`___TypeMatch 0x4EFC8A` 不在 T 列表**：它由 08 `type_match` helper 作为 canonical（11 route R(08)），默认不生成 guest T 版本；若保留 guest T 版本，必须与 helper 逐位等价并由 08 夹具锁定（默认不需要）。`type_info::operator==`（+9，`td_equal`）与 `type_match`（+8+约束）语义不同，不能混用。

- **为什么主推 T**：
  1. 语义逐位保留：null、`td==0`、AV 三个失败分支的消息/ThrowInfo/`isReference` 行为、MI/虚基 helper、BCD attributes 检查、`what()` 行为与构造器，全部由 guest 代码自己决定；
  2. 异常对象生命周期与 guest 语义一致（在原函数帧里构造、throw、由 06 的异常对象模型接管；见 §3.7 的“抛对象寿命”待确认）；
  3. 跨模块（AGERC/后续模块）的 RTTI 函数若同样被翻译，行为自然按同一格式；
  4. 不需要 08 实现一整套 `FindMITargetTypeInstance`/PMD/虚基调整（这些是完整集成本，且无样本可验证）。
- **代价/依赖**：
  - 它们的 SEH4 帧（`___RTtypeid`/`___RTDynamicCast` 各 1 条 AV filter；`type_info::_Type_info_dtor` cleanup 等）按 06 的 per-owner 路线处理；若 11 选择替换这些 CRT 函数，T 路线不适用，转 R。
  - 它们的失败 throw 走 06 的 `__CxxThrowException` 替换；Stage 0 走 terminate 桩（这是期望行为）。
  - 它们依赖 guest `_strcmp`/`_CxxThrowException`/构造器等函数也被翻译（或由 11 等价替换）。
- **T 路线的运行期契约**：函数体正常执行；任何 `__CxxThrowException` 调用被 06 替换为 host throw；AV 由 07 的 `FaultRecord`/`GuestExceptionView` 经 `guest_dispatch_search(view)` 送入内层 SEH4 filter（06 生成 `GuestFrameDesc`/`call_filter`），选中后由 06 `throw_selected(handler_id, view)` 进入 host 展开 → 构造 `__non_rtti_object` 的 guest 对象 → throw；Stage 0 按 07 的 `terminate_guest_fault`/06 的 terminate 合同终止（A1/A2）。**08 不插入额外 helper**；`type_match` helper 仅用于 06 的 host catch 循环（`___TypeMatch` 默认不生成 guest T 版本，A6）。

#### 3.3.2 R 路线（备选）：08 提供 guest 数据驱动的等价 helper

**何时用**：11 把 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 列入 CRT `replace`；或 06 的 SEH4 T 路线明确不收这些帧；或为了去掉这两个 SEH4 AV filter 而接受登记差异。**`___TypeMatch` 恒为 R(08)/`type_match` helper canonical（A6），不属于本节的“可选 R”；本节 R 路线只覆盖 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 的替换。**

**通用要求**：
- helper 只读 guest 内存（04 helper），所有 guest 指针为 `g32`；**不使用宿主 RTTI/dynamic_cast/typeid**。
- 构造的异常对象必须是 **guest 对象**（guest 布局/vtable/消息指针），ThrowInfo 必须是 guest 数据里的那份（`bad_typeid`/`bad_cast`/`__non_rtti_object`）；调用 guest 构造器（或按相同布局写入）后，经 06 的 `eh::throw_cxx(obj, TI)` 抛出。消息字面量（guest 地址）由构建期从原函数的 `push imm` 解析（`0x5302E0`/`0x5302BC`/`0x530298`/`0x530304`），**不在 host 源码里写字符串字面量**。
- 对象存储：必须有一个**有 guest 地址、寿命覆盖到 catch 复制/析构**的槽。候选：① 05 的 host 栈在 arena 时，helper 的栈局部变量本身有 guest 地址，按 06 的一般 thrown-object 寿命规则处理；② 06/04 提供 runtime-owned arena 缓冲并在结束时释放；③ 构建期/运行期向 guest 堆申请。**必须由 05/06/04 确认**（§4.6）；不能把对象放在宿主堆再传指针。
- 失败语义必须逐分支对齐（下表）；`__non_rtti_object` 派生自 `bad_typeid`（CTA 3 项），由 06 的 catch 匹配自然处理。

**`rt_typeid(obj)` 语义（对齐 `0x4EE490`）**：

```
if (obj == 0) throw_guest(bad_typeid, msg_0x5302E0);      // "Attempted a typeid of NULL pointer!"
vt  = checked_read32(obj);                                // 读失败(AV) → throw non_rtti(msg_0x530298)
col = checked_read32(vt - 4);                             // 读失败(AV) → non_rtti(msg_0x530298)
td  = checked_read32(col + 0xC);                          // 读失败(AV) → non_rtti(msg_0x530298)
if (td == 0) throw_guest(non_rtti, msg_0x5302BC);         // "Bad read pointer - no RTTI data!"
return td;                                                // 返回 guest TypeDescriptor 地址
```

- 注意：目标在 AV 时由 SEH4 filter 接走、handler 构造 `__non_rtti_object` 并抛出；R helper 用 checked read 直接产生**同一 guest 异常类型/消息**（不产生 host fault），这是语义等价的关键；若 06/07 还希望有 translator/UEF 观察，则 R 路线不同（filter 在函数内已接走，外层看不到，**不应**调用 translator）。`bad_typeid`/`non_rtti` 的 ThrowInfo 与构造函数由 `RttiRuntimeSites` 提供（构建期按类型名解析）。

**`rt_dynamic_cast(inptr, vfdelta, src_td, target_td, is_ref)` 语义（对齐 `0x4EE7A5`）**：

```
if (inptr == 0) return 0;
complete = find_complete_object(inptr);                    // 读 vtable/COL；失败(AV) → non_rtti(msg_0x530298)
vt  = checked_read32(inptr);                               // 原码从 inptr 取 vtable（不是 complete）
col = checked_read32(vt - 4);
chd = checked_read32(col + 0x10);
if (chd.attributes & 1) {                                  // MI/虚基路径
    // 对齐原码 0x4EE853：按 attributes bit1 选 FindMITargetTypeInstance /
    // FindVITargetTypeInstance；实参顺序（complete、src、`inptr - vfdelta - complete`、target）；无样本、需单独验证
    bcd = mirror_find_mi_or_vi(...);
} else {
    n   = chd.numBaseClasses; bca = chd.baseClassArray;
    i   = first index with bca[i].pTypeDescriptor == target_td (ptr 或 name@+8 相等)
    if (none) -> fail
    for j = i+1 .. n-1:
        if (bca[j].attributes & 4) -> fail             // 原码 0x4EE829 的提前失败
        if bca[j].pTypeDescriptor == src_td (ptr 或 name@+8 相等):
            bcd = bca[i]; break
    if (no break) -> fail
}
if (!bcd) fail:
    if (is_ref) throw_guest(bad_cast, msg_0x530304);        // "Bad dynamic_cast!"
    else return 0;
off = pmd_to_offset(bcd, complete);                         // pdisp<0: mdisp；否则 mdisp + pdisp + *(*(complete+pdisp)+vdisp)
return complete + off;                                      // 与 0x4EE87F 的 `add eax,[ebp-0x1C]` 对齐
```

- **方向**：原码先找 **TargetType**（`[ebp+0x14]`），再从其后找 **SrcType**（`[ebp+0x10]`）——即要求 Target 在动态类的基类表里位于 Src 之前（Target 派生自 Src），符合下行 `dynamic_cast< Derived* >(Base*)`；`sub_4C87B0` 的 Src=DrawParam、Target=DrawParam_D3D 会命中。
- 本语料 `(mdisp,pdisp,vdisp)` 全 `(0,-1,0)`、CHD attributes=0、没有 MI/虚基样本 ⇒ 简单路径退化为 `complete==inptr`（`offset=cdOffset=0`）、`off==0`、返回 `inptr`；**仍按原码实现完整检查**，遇到 MI/虚基样本需实验（§8.3）。
- `find_complete_object` 对齐 `0x4EE50D`：`vt=*p; col=*(vt-4); adj = p - col.offset - (col.cdOffset ? *(p - col.cdOffset) : 0)`；本语料 `offset=cdOffset=0`。
- `pmd_to_offset` 对齐 `0x4EE523`（参数为 BCD+8 / complete）：`pdisp < 0` → 返回 `mdisp`；否则取 `*(complete + pdisp)` 的 vbtable、读 `[vbtable + vdisp]`，返回 `mdisp + pdisp + 该值`（无样本）。
- 失败/AV 的异常类型与上表一致；`isReference=0` 失败返回 0，不抛。

**`type_info::operator==` / `___TypeMatch` 的 R 替换（A6）**：`___TypeMatch` 恒由 §3.2 的 `type_match` 承担（11 route **R(08)**，canonical；默认不生成 guest T 版本，06 不调用 guest `___TypeMatch` 本体）；`type_info::operator==` 默认 T，若 11 将其列入 replace 则映射到 `td_equal`（+9 语义）。

**SEH4/AV 差异登记（R 路线必须写）**：
- 原函数内的 AV filter（`0x4EE4EF`/`0x4EE8B6`）不再存在；R helper 用 checked read 把“AV”变成 `__non_rtti_object`（与目标 handler 的可见结果一致），但**不会**产生 guest `EXCEPTION_RECORD`/`CONTEXT`、不会进入 07 的 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)` 或 translator 搜索，也不会触发与该 handler 相关的任何副作用。对正常成功路径无影响；对该错误路径，**声明按异常类型/消息对齐，不保证 CONTEXT/记录级一致**。
- 若 06/07 将来需要“RTTI 函数内 AV 被 translator 看到”的行为（目标 filter 已在函数内接走，正常不应看到），必须另立设计；当前登记为不支持。

**R 路线构建期需求**：解析 `RttiRuntimeSites`（坏类型 TD/TI、异常构造器、消息字面量、`bad_typeid`/`bad_cast`/`non_rtti` 的 TD 名）；任一缺失 → 构建期 abort（`RttiEquivalenceUnavailable`），不得静默退化为“返回 0/空”。

#### 3.3.3 T vs R 对照

| 面 | T（主方案） | R（备选） |
|---|---|---|
| 正常成功路径 | 翻译后逐位一致 | 按语义重写；需测试 |
| 失败异常类型/消息 | guest 构造器/ThrowInfo 原样 | 调 guest 构造器/TI + 解析的 guest 消息地址 |
| AV 行为 | SEH4 filter/handler 原样（完整集）；Stage 0 terminate | checked read → `__non_rtti_object`；无 filter/translator 交互 |
| 对象生命周期 | 同一般 guest throw（06 模型） | 需 runtime-owned/arena 槽，寿命/释放需 05/06/04 定 |
| SEH4 成本 | 进入 06 的 SEH4 per-owner 范围 | 去掉这两个 SEH4 帧（少 2 个 owner） |
| 跨模块/未样本 | 翻译覆盖（MI/虚基由 guest 代码） | 需自己实现 MI/虚基/PMD，无样本 |
| 代码量 | 几乎零新增（03/06 已有） | 4–8 人日 `[估]` + 测试 |
| `___TypeMatch` 路由 | 不适用：固定 R(08)/08 helper canonical（A6） | 同左（helper 恒存在；非本节可选 R） |

### 3.4 Live2D draw 路径（正常路径的具体形态）

- 生成后的形态：`sub_4C4320` 是翻译后的 host 函数；对 `IDrawData` 元素做虚调用，目标 `0x4C87B0` 翻译为 host 函数；其体内调用 `___RTtypeid`/`type_info::operator==`/`___RTDynamicCast` 都是普通 host 调用（T 路线）。
- 成功路径：`___RTtypeid(p)` 返回 `&TD(DrawParam_D3D)`（guest 地址），`operator==` 与静态 `&TD(DrawParam_D3D)` 比较为真（+9 字符串比较）；`___RTDynamicCast(p,0,&TD(DrawParam),&TD(DrawParam_D3D),1)` 在动态类 BCA 中找到 Target=DrawParam_D3D（index 0）与 Src=DrawParam（index 1），返回 `p`；`sub_4C87B0` 继续绘制。**不需要 08 运行期 helper 参与**（除 06 的 catch 匹配通路外）。
- 失败路径：
  - `p` 为 null → `___RTtypeid` 抛 `bad_typeid`（Stage 0 terminate；完整集进入 06 的 host throw / guest catch）；
  - TD 缺失/AV → `__non_rtti_object`；
  - 类型不是 `DrawParam_D3D` → `type_info::operator==` 为假（`sub_4C87B0` 可能据此走别的分支；不抛）；或者 `___RTDynamicCast` 失败 → `bad_cast`（`isReference=1`）。
- **Stage 0**：上述失败都经 `__CxxThrowException` terminate 桩（或 SEH4 filter/handler 被 06 的 Stage 0 terminate 取代）；正常成功路径不受影响。
- **完整集**：失败进入 guest EH；若 `sub_4C87B0` 或上层没有对应 catch，最终按 06 的未捕获异常 terminate。不要为 Live2D 特判 EA；验证用探针（§6.3）。

### 3.5 `std::exception_ptr` 对象模型与生命周期

**主方案：保留 guest 对象模型，所有 `__ExceptionPtr` 代码作为普通 guest 代码翻译执行。** 理由：无条件启动/退出、guest 对象布局/ThrowInfo/CTA 依赖、以及“业务没有直接调用 ≠ 可忽略”的事实（`[rtti-exception §5.7]`）。**`__ExceptionPtr` 是独立 guest 对象（A23）**；启动/退出路由由唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 `Keep`，A13）决定。

#### 3.5.1 Guest 对象布局（0x54 B，按字节复核）

```cpp
// guest 堆对象；32 位 guest 地址；与 MSVC x86 VS2010 的 __ExceptionPtr 一致
struct GuestExceptionPtrObject {
  uint8_t record[0x50];  // 0x50 B 的 EXCEPTION_RECORD 拷贝
                         //   +0x00 code (0xE06D7363), +0x04 flags, +0x08 next,
                         //   +0x0C address, +0x10 NumberParameters(=3),
                         //   +0x14 info[0] (magic 0x19930520/21/22 或 0x1994000),
                         //   +0x18 info[1] (构造后改为拷贝后的对象指针),
                         //   +0x1C info[2] (构造后改为 EncodePointer(ThrowInfo))
  uint8_t flag;          // +0x50：构造第二参数（0/1；观察到用于选择 new/malloc 路径，语义 [待核]）
  uint8_t pad[3];
};                       // sizeof = 0x54
// std::exception_ptr 在 guest = std::tr1::shared_ptr<__ExceptionPtr>；另有一个 guest 堆控制块
// 全局 m_badAllocExceptionPtr = 0x55F170（shared_ptr 形态，两 g32）
```

**构造/复制/析构（按字节复核）**：

| 操作 | guest 行为 | 备注 |
|---|---|---|
| `__ExceptionPtr ctor(record*, bool)` `0x50C332` | 构造 record 拷贝（拷 `code/flags/NumberParameters/ExceptionInformation`，`Next/ExceptionAddress` 置 0）；校验 `code=0xE06D7363`、`nargs=3`、`info[0] ∈ {0x19930520,21,22,0x1994000}`；非法 → terminate；否则取 `info[2]`=ThrowInfo、CTA 第一项 CT、按 CT.size 分配拷贝对象，调 `_CallCopyCtor` 复制；`info[1]` 改为新对象、`info[2]` 改为 `EncodePointer(ThrowInfo)`；+0x50 存 bool；分配失败 → 构造 `bad_alloc` 并 `__CxxThrowException` | 校验失败/分配失败的行为是 guest 语义；Stage 0 后者 terminate |
| 拷贝 | `shared_ptr` 引用计数拷贝（不深拷对象） | 控制块在 guest 堆；跨线程共享由 guest 引用计数语义决定 |
| `_CopyException(obj, TI, ...)` `0x50CA1F` | 在栈上构造 `EHExceptionRecord`（`0xE06D7363`、magic、ThrowInfo、对象指针）后调 ctor；失败返回/使用 `_BadAllocException` | 启动 `_InitBadAllocException` 用它；不读 PTD |
| 析构 `~__ExceptionPtr` `0x50C46C` | 校验 record；`DecodePointer(+0x1C)` 取 ThrowInfo；若 `pmfnUnwind` 非空且 `+0x18` 非空，调 dtor（经 `0x4E7039`）并 `_free(+0x18)` | `_DeleteExceptionPtr 0x50C66C` 再 `_free` 本对象 |
| `_InitBadAllocException` `0x50CBB1` | 在栈上构造 `std::bad_alloc`（vtable `0x51DD7C`、消息 `0x52E2D0` "bad allocation"），`_CopyException(..., TI 0x544044, ..., 0)`；成功后写 `m_badAllocExceptionPtr`；失败 throw `bad_alloc` | 成功路径不抛；不读 PTD |
| 启动 XCU `0x51C2A9` | 调 `_InitBadAllocException(&0x55F170)`，登记 `_atexit(0x51C423)` | `__cinit` 遍历 `0x51D520..0x51D564`；`0x51D560=0x51C2A9` |
| atexit `0x51C423` | 销毁全局 `shared_ptr<__ExceptionPtr>`；最后引用释放时调析构/`_DeleteExceptionPtr` | 退出顺序由 01/11 的 atexit 机制保持 |
| `EncodePointer`/`DecodePointer` | ctor 存 `EncodePointer(ThrowInfo)`；dtor `DecodePointer` 取回；IAT `0x51D264`/`0x51D260` | **10 的 shim**；两端一致；**A27**：32 位不透明值，`ThrowInfo` 是**数据地址**（不是函数），Decode 结果不得被 02 当函数表入口；见 §3.10 |

#### 3.5.2 生命周期与归属

- 对象本体的分配/释放全在 **guest 堆**（04 + guest CRT `operator new`/`_free`）；`m_badAllocExceptionPtr` 是 guest 全局 `shared_ptr`；08/06/主机不得在宿主堆另建一份。
- **A23（独立对象）**：`__ExceptionPtr` 由 `CT.copyFunction` 独立复制异常对象，保存自己的 record/对象/TI，并使用 guest 析构（`pmfnUnwind`/`_free`）；它与 06 的 thrown-object/`ExceptionState` **不是同一对象**，06 不得替它释放。启动 Keep 对象模型不变。`on_exception_copy`/`on_exception_release` 钩子（若 host 边界需要计数/record）**只用于 `current_exception` G/H 或显式 host `exception_ptr` 引用**，默认 N 不导出/不调用；启动/退出不经过它们。
- 启动时 `__cinit` 的顺序保证在 `_WinMain` 前 `m_badAllocExceptionPtr` 已构造；`_BadAllocException 0x50C8BC` 返回该全局（用于 `_CurrentException`/`_CopyException` 失败回退）。若 11 替换了 `__ExceptionPtr` 相关函数或 `StartupExceptionPtrRoute=Stub`，必须保证该回退**仍有等价物**（否则登记差异，不能静默；§5.4）。
- **跨线程**：`__ExceptionPtr`+`shared_ptr` 构造后不依赖原线程 PTD；理论可跨线程复制/转移（guest 对象）。本镜像只有 PPL `_TaskCollection` 在任务之间搬运 exception_ptr（`0x4FE996/0x4FE9C7`），而 PPL 属不支持范围。若将来支持：guest `shared_ptr` 引用计数须线程安全（guest 代码自身；`[待核]`），08 不序列化/不迁移，05/07 不替换为宿主对象。
- **PTD**：启动/退出路径**不读 PTD**；`exception_ptr` 对象本身也不保存 PTD 指针（只保存 record/对象/TI）。PTD 归 11/guest CRT（A9），08 不读写；若 G/H 支持 current_exception，记录/对象的来源见 §3.6/§3.9。

#### 3.5.3 Stage 0 处理：保留 vs stub

| 选项 | 行为 | 差异/前提 |
|---|---|---|
| **`StartupExceptionPtrRoute::Keep`（默认/主方案）** | XCU `0x51C2A9` 与 atexit `0x51C423` 作为普通 guest 代码执行；`_InitBadAllocException`/`_CopyException`/`__ExceptionPtr`/`_CallCopyCtor` 全翻译；成功不抛、失败 throw → 06 terminate 桩/完整集 host throw；退出析构正常 | 需要 `EncodePointer`/`DecodePointer` shim、guest 堆、`bad_alloc` ThrowInfo/CTA/构造器、`_CallCopyCtor` 翻译；不读 PTD；01 的 `has_init_bad_alloc_exception` 由该 route 派生（A13） |
| **`StartupExceptionPtrRoute::Stub`** | 11 跳过/替换 `0x51C2A9` 与 `0x51C423`；不构造 `m_badAllocExceptionPtr` | 必须登记 `_BadAllocException` 回退、`new` 失败路径、错误路径差异；需要 08/11 的等价物；**不推荐**，只在翻译被阻塞时用；01/06/12 的标记从 route 派生 |

- **唯一起点（A13）**：`StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep）由 **08/11** 给出；06 的 `Stage0Disposition`（`Keep→RetainStartupModel` / `Stub→StubStartupModel`）、01 的 `has_init_bad_alloc_exception` 标记、12 的构建标记/验证都从它派生；08 不再另写独立 `startup_exception_ptr_keep`/`startup_stub` bool。01 的 loader 不代它构造对象（`[01 §2.6/§3.7]`）；08 的意见是 Keep。
- 完整集也保持 Keep；`__CxxThrowException` 的替换只影响失败抛出的去向，不影响成功路径的对象模型。

### 3.6 `current_exception` / rethrow 条件路径

**事实**（§1.3）：唯一 `current_exception` 调用点 `0x4FE85D` 在 PPL `_TaskCollectionBase::_RaisedException`；PPL 由 WMV/MP4 的 MFSession 构造；本安装正常 MPG 不构造；`_RethrowException` 经 `RaiseException` IAT；无 `std::rethrow_exception` 符号。`_CurrentException` 读 PTD `+0x88`（必须非 0）与 `+0x90`（必须 0），检查 CLR 码后以 record 构造 `__ExceptionPtr`；失败抛 `bad_alloc`。

**默认策略（Stage 0 与完整集）**：

- `current_exception = Unsupported`（默认 N）：**不实现**该条件路径。为“不能静默错误”，在 guest exception_ptr 的读取/重抛入口加 **gate**：入口被替换为 `rtti::unsupported_current_exception()` → `eh::terminate(UnsupportedCurrentException)`（06 的 terminate 合同/日志）。gate 集合（构建期识别，按语义/符号校验）：
  - `std::current_exception 0x4FE7B9`（顶层）、`__ExceptionPtrCurrentException 0x50CB73`、`__ExceptionPtr::_CurrentException 0x50C912`；
  - 重抛：`__ExceptionPtrRethrow 0x50C694`、`__ExceptionPtr::_RethrowException 0x50C4D0`、`__ExceptionPtrCopy` 不需 gate（拷贝本身无 PTD 读取；但若作为重抛链的一部分可保留）。
- **注意**：gate 不能破坏启动/退出（它们不走这些入口）与 `_InitBadAllocException`（不读 PTD/current_exception）；gate 入口仅被条件路径调用。**A32**：默认 N 下 06 **不提供** `raise_cxx_from_record`；07 的 `RaiseException(0xE06D7363)` 分支与 08/11 的 G/H 重抛都显式 gate/响亮失败，不留“若提供”悬空分支；只有支持 G/H 时才引用同一 06 入口（见 §3.8）。
- 同时，PPL/MF/WMV/MP4 线程/模块本就在 05/10 的不支持范围（只做 DSound+WinMM；MF COM 未实现/线程未支持）；gate 是纵深防御，**不替代** 05/10 的模块边界 gate。若 PPL 路径被触发（例如未来出现 WMV/MP4 影片），应先在 05/10 的线程/MF 边界响亮失败，再由本 gate 兜底。
- **识别失败时**：若构建期无法可靠识别 current/rethrow 入口，**不能假设“不会调用”而继续**；记录 `exception_ptr_gate_unresolved`，并把该模块的 PPL/MF 路径按不支持处理（05/10 边界必须响）；在支持该路径前不得验收含 WMV/MP4 的输入。默认 MPG 路径本来不进入，故不阻塞已知路径验收，但必须在文档/诊断中显式。

**若将来支持（选项；不裁决）**：

| 选项 | 做法 | 需要 |
|---|---|---|
| **G：保留 guest `_CurrentException`，同步 PTD** | 06 在 host throw/catch/rethrow/释放边界**经 11 的 PTD accessor**（A9）写 `+0x88`（当前 `EHExceptionRecord*`）/`+0x8c`（context，若 07 有）/`+0x90`（uncaught 计数）；guest `_CurrentException` 读取 guest 代码；`_RethrowException` 经 `RaiseException(0xE06D7363)` → **06 `eh::raise_cxx_from_record(record_ea, view)`**（A32） | 11/guest CRT 的 PTD owner/accessor；06/07 的 record 物化与 lifetime（04/06）；07 的 context/view；05 的 `eh_state*`/`fault_state*` 槽与线程退出清理；08 不直接读写 PTD |
| **H：替换 `_CurrentException`/`_RethrowException` 为 host-synced helper** | 08 用 06 的当前 `ExceptionState`/`guest_record`（经 `GuestExceptionView`）构造 guest `__ExceptionPtr`（通过 guest `_CopyException` 或 guest ctor）；重抛走 **06 `eh::raise_cxx_from_record(record_ea, view)`**（A32）；PTD 不必为 08 同步（`__uncaught_exception`/其他 guest 读者仍可能需 11/06 的字段访问器） | 06 提供当前异常状态/record 句柄/`raise_cxx_from_record`；08 负责 guest 对象构造；仍需 05/07 的线程状态与 11 的 PTD accessor（如需 guest 读者） |
| **N：不支持（默认）** | 本节默认 gate；06 默认不提供 `raise_cxx_from_record`（A32） | 依赖 05/10 的 PPL 边界；已知路径不含 WMV/MP4 |

**建议**：首版选 N（并保留 G/H 的接口位）；不要为了一个本安装不可达的路径先承担 PTD 同步/record 物化成本。若产品未来要求 WMV/MP4，再按 G 或 H 评估（并与 05/06/07 的线程/异常状态一起做）。

### 3.7 与 06 的接口（异常对象 / ThrowInfo/CTA / 记录 / 类型匹配 / exception_ptr）

**06 → 08（本模块消费或提供）**：

1. **类型匹配**：06 的 host catch 循环调用 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`（§3.2；`handler_type_ea` 是 **HandlerType* 的 guest EA**，不是 `handler.pType`/TypeDescriptor*）；06 继续使用 guest `ThrowInfo`/CTA/CT/HandlerType 数据；08 不依赖 06 的 host `GuestThrow` 内部布局。
2. **异常对象**：06 的 `ExceptionState.obj`/`throw_info` 是 guest 句柄；08 的 R 路线（若有）通过 06 的 `eh::throw_cxx(obj, ti)` 投递；08 不拥有 `GuestThrow`/host unwind。
3. **guest record**：若支持 G/H，需要 guest `EHExceptionRecord` 的物化/释放（06 拥有 `ExceptionState` 与可选 `guest_record`，04 分配），并由 06 的 `eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view)` 消费；**默认 N 下 06 不提供该入口**，08/07/11 显式 gate（A32）。默认不支持 current_exception 时**不需要**物化 record（除 `__ExceptionPtr` 自带/启动合成记录外）。
4. **exception_ptr 与异常对象引用（A23）**：`__ExceptionPtr` 是**独立 guest 对象**（由 CT.copyFunction 独立复制异常对象、用自己的 guest dtor/`_free`），与 06 的 thrown-object/`ExceptionState` 不是同一个对象；`pmfnUnwind`/析构各自由 guest 代码调用。06 不得替 `__ExceptionPtr` 释放；08 的启动/退出路径不改 06 的 `ExceptionState`。`on_exception_copy`/`on_exception_release` 钩子仅用于 G/H 的 current_exception 或显式 host `exception_ptr` 引用，默认 N 不调用；启动 Keep 对象模型不变。
5. **PTD（A9）**：默认不写；若 G/H 支持 current_exception，06 **经 11 的 accessor** 写 `+0x88`/`+0x8c`/`+0x90`/`+0x98`/`+0x20c`（06 §4.4 的接口），08 在 H 只读 06 的 `ExceptionState`/`GuestExceptionView`（不直接读 PTD）；PTD 归 11/guest CRT，05 只提供 `eh_state*`/`fault_state*` 槽（§3.9）。
6. **启动/退出**：`_InitBadAllocException` 等为普通 guest 代码；06 只通过 `__CxxThrowException` 替换/终止桩影响其**失败**路径；成功路径无需 06。`bad_alloc` 的 ThrowInfo/CTA 数据由 06/08 共用；06 不得删；`_CallCopyCtor`/CT.copyFunction 的 guest 函数需翻译（02 发现种子由 06/08 提供）。启动路由由唯一 `StartupExceptionPtrRoute` 派生（A13）；06 不独立选择 Keep/Stub。
7. **`raise_cxx_from_record`（A32）**：06 定义 `eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view = nullptr)` 的接口/所有权（解析 guest `EHExceptionRecord` 构造 `ExceptionState`/`GuestThrow` 并抛出）；**默认 N 不提供**，到达即 `eh::terminate(UnsupportedCxxRecordRethrow)`；07 的 `RaiseException(0xE06D7363)`、08 的 G/H 重抛、11 的 `_RethrowException` 引用同一入口；默认 N 下三者必须显式 gate。

**08 → 06**：`td_name`/`td_equal`（仅 `type_info::operator==`/异常规格）/`type_match`（canonical）；`RttiModuleManifest` 中与类型匹配/异常类型相关的站点；gate 入口的 terminate 请求；若选 R：`rt_typeid` 的坏类型 ThrowInfo/构造器地址由构建期给 06/02；`raise_cxx_from_record` 仅在 G/H 时由 06 提供/被 08 引用。

**待 06 确认（A6/A32 后剩余）**：`guest_record` 的 owner/分配（仅 G/H）；`raise_cxx_from_record` 的最终签名/返回值/所有权与默认 N 的 gate 形态；`__ExceptionPtr` 的复制对象与 `ExceptionState` 的引用隔离（A23）；抛对象寿命（原函数栈对象 vs host unwind）；`current_exception` 是否首版支持（建议否）；`on_exception_copy`/`on_exception_release` 在 G/H 的接口形状。**已冻结**：06 的通用 catch 匹配调 `type_match`；`___TypeMatch` = R(08)/08 helper canonical，不调用 guest 本体；`td_equal` 只用于 `type_info::operator==`/异常规格。

### 3.8 与 07 的接口（硬件 fault / AV / record）

- **唯一记录/搜索模型（A1/A2）**：07 的 **`FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`** 是运行时唯一 fault/记录/搜索接口；08 只引用 `GuestExceptionView`（**不定义 `ForeignRecord`/`FaultInfo`**）。06 生成/登记 `GuestFrameDesc`/`GuestFrameNode`（含 `foreign_eligible`/`call_filter`/`throw_selected`），由 07 从最内层向外层搜索 SEH4 filter / C++ frame foreign translator / `/EHa` catch-all；选中后 06 `throw_selected(handler_id, view)` 进入 host phase 2。**08 不实现搜索、不定义记录、不调用 translator**。07 的公共名统一为 **`guest_dispatch_search(view)`**；08 仅引用该公共名，不实现搜索、不定义别名。
- **RTTI 函数的 SEH4 AV filter（T 路线）**：`___RTtypeid` filter `0x4EE4EF`、`___RTDynamicCast` filter `0x4EE8B6`，检查 `0xC0000005`（AV）。07 捕获/构造 `FaultRecord` 与 `GuestExceptionView`，经 `guest_dispatch_search(view)` 送入**内层** 06 的 SEH4 `call_filter`；这是 target 行为（filter 在该函数内先接走 AV，**RTTI 函数不是 translator 目标**）。Stage 0：07 `terminate_guest_fault(FaultRecord, "stage0")`（A2）；不构造 guest `ER`/`CONTEXT`/`SE_Exception`、不调用 translator。
- **AV 的期望语义**：在 `___RTtypeid`/`___RTDynamicCast` 内的 AV 应被本函数 SEH4 handler 转成 `__non_rtti_object`（消息 "Access violation - no RTTI data!"），不是交给外层 C++ frame 的 translator；因此 07 必须按 A1 保持**内层 filter 优先**，不能直接把 AV 给 translator。
- **R 路线**：helper 自己 checked read，不产生 07 的 `FaultRecord`/AV；登记差异（§3.3.2）。不要为了让 R 路线“也有 AV”而故意制造 host fault。
- **`RaiseException` 重抛（A32）**：`__ExceptionPtr::_RethrowException` 经 `RaiseException(0xE06D7363)`；07 的该分支引用 **06 的 `eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view)`**（06 定义接口/所有权）。**默认 N 下 06 不提供该入口**：07 遇 C++ 码显式 gate/响亮失败；08/11 的 G/H 重抛仅在支持时引用同一入口；不留“若提供”的悬空分支（§3.6）。
- **跨线程**：07 的 `ThreadExceptionState` 放在 05 的 `fault_state*` 槽（A9），是当前线程的；`exception_ptr` 对象本身可在 guest 堆跨线程；07 不序列化、不迁移对象（`[07 §3.7.1]`）。G/H 支持时按 guest C++ 语义；默认 N 不支持。
- **`SE_Exception`/catch 类型匹配**：06/08 的 TypeDescriptor/CTA 匹配（08 的 `type_match`）；07 不依赖 host `type_info`（`[07 §2.3.3/§4.6]`）。07 的 `raise_foreign` 已删除/不作入口（A1）。

### 3.9 PTD 字段与 05/06/07/11 接口

> **A9 冻结**：PTD 是 **guest 对象（0x214 B），归 11/guest CRT**（分配/释放/FLS 回调）；05 不分配/不写 PTD，只提供 `GuestThreadCtx` 的 **`eh_state*`/`fault_state*`** 槽（+ 生命周期 hooks）：06 在 `eh_state*` 放 `EhThreadState`，07 在 `fault_state*` 放 `ThreadExceptionState`。06/07 对 PTD 字段经 **11 的 accessor** 读写；**08 不自行读写 PTD、不直接访问任何 PTD 字段**。

| PTD 偏移 | 含义 | 默认（N）08 是否需要 | 谁提供/写（A9） |
|---:|---|---|---|
| `+0x80` | translator 函数指针 | 不需要 | 07 经 11 accessor/其 host 字段；与 08 无关 |
| `+0x88` | 当前异常 `EHExceptionRecord*` | 否 | 11/guest CRT 拥有 PTD+accessor；06 在 host throw/catch 边界经 11 accessor 写；11/06 为 guest `_CurrentException` 读者服务；08 不直接读/写；H 只读 06 `ExceptionState` |
| `+0x8c` | 当前异常 context | 否 | 07 提供 `GuestExceptionView`/context；06 经 11 accessor 写（若保留 guest 读者）；08 不伪造 |
| `+0x90` | uncaught/nesting 计数 | 否 | 06 维护、经 11 accessor 写/读；`_CurrentException` 要求 0；`__uncaught_exception` 可能读；08 不直接读/写 |
| `+0x94` | 异常规格（`_s_ESTypeList*`） | 否 | 当前 544/544 `pESTypeList=0`、静态不可达；06/11 保留接口 |
| `+0x98` | 待析构异常对象链 | 否 | 06/11 的 host 生命周期或经 11 accessor 同步；08 不参与 |
| `+0x20c` | rethrow/catch 标志 | 否 | 06/11；语义 `[待核]`；经 11 accessor/07 状态 |
| `+0x00`/errno/locale/… | 其他 PTD 字段 | 否 | 05/11/09；无关 |

- **归属口径（对齐 05 §4.1.2/§4.5、07 §3.7.1、11 §4.5）**：PTD 本体/分配/释放/FLS 回调归 **11/guest CRT**；05 只提供 `GuestThreadCtx` 槽（`eh_state*`/`fault_state*`）和 init/exit hooks；06 的 `EhThreadState` 在 `eh_state*`，07 的 `ThreadExceptionState` 在 `fault_state*`；06/07 的 PTD 字段访问经 11 accessor；08 不维护 PTD/不另建字段副本。**不允许 08/06/07 各自维护一份互不同步的 PTD 异常字段。**
- 默认 N 下，08 不碰 PTD；启动/退出 exception_ptr 也不碰 PTD。`__uncaught_exception` 等 guest 读者是否仍存在取决于 11 是否替换 EH runtime/CRT；由 06/11 定（§8.2）。若 G（保留 guest `_CurrentException`），06 经 11 accessor 同步 `+0x88/+0x90`（+0x8c 视 07 上下文）；若 H，08 只消费 06 的 `ExceptionState`/`GuestExceptionView`，不读 PTD。
- PTD 对象是 guest 内存（`__calloc_crt` 分配），不是 host 结构；07 的 `ThreadExceptionState`/06 的 `EhThreadState` 是 host 状态，是否镜像/写回 guest PTD 由 11 的 owner 表与“CRT 是否保留”决定（A9）。

### 3.10 宿主 RTTI 隔离与两端

| 面 | win x64（MSVC 兼容） | macOS arm64（Itanium/AAPCS64） | guest 语义影响 |
|---|---|---|---|
| host `typeid`/`dynamic_cast` | 编译器可能生成 MSVC x64 RTTI/`__RTtypeid` 等 | 生成 Itanium `typeinfo`/`__dynamic_cast` | **不使用**：guest 类型由 guest 数据表示，不在 host 声明 |
| host `type_info::name()` | MSVC 装饰名/实现相关 | libc++abi mangled (`_Z...`) | 不暴露；guest `name()` 不存在；若未来需要，返回 guest 名字 |
| host catch 类型匹配 | 宿主 EH 类型系统（SEH x64 表） | Itanium `.gcc_except_table`/personality | 不用；guest 匹配走 06 + 08 `type_match` |
| host `std::exception_ptr` | vcruntime，per-thread EH 状态 | libc++abi `__cxa_eh_globals` | 不用；guest 用 `shared_ptr<__ExceptionPtr>`（guest 堆） |
| `what()` | 宿主字符串不同 | 宿主字符串不同 | 保留 guest 对象/vtable，guest 字符串（`0x52FDB0` 等） |
| 编译选项 | `/GR-`（12 B7 默认关闭 RTTI）；host C++ EH 仍开 | `-fno-rtti`（12 B7 默认）；host C++ EH 仍开 | 12 B7 已定关闭；08 要求 + 12 构建期符号检查（无宿主 RTTI） |
| 指针宽度 | 所有 guest 地址用 `g32`（32 位） | 同左 | host 指针不得写入 guest 内存；helper 签名只用 `g32` |
| FP/SSE/NEON | 无关 | 无关 | RTTI 比较是整数/字符串；无浮点 |
| 基址/重定位 | guest 镜像固定基址（AGE `0x400000`/AGERC `0x10000000`；A4）；本版不重定位 | 同左 | RTTI 数据是 guest 数据；不写宿主指针；重定位是未来独立设计 |

- **实现规则**：
  1. guest 可见路径（生成代码、shim、runtime helper）中**不得出现**宿主 `typeid`/`dynamic_cast`/`type_info`/`name()`/`what()`/`std::exception_ptr`/`std::current_exception`/`std::rethrow_exception`。
  2. **12 B7 已定**生成物/runtime 默认关闭宿主 RTTI（`/GR-` / `-fno-rtti`）；08 要求关闭并由 12 做构建期符号/产物检查：生成对象中不得有宿主 RTTI 符号（`__RTtypeid`/`__RTDynamicCast`/`_ZTI`/`typeinfo for` 等）且不得有 `typeid`/`dynamic_cast` 的发射；检查失败即构建 abort（`HostRttiLeaked`）。若工具链必须开启，开启是显式登记例外，仍必须通过无泄漏检查。
  3. 所有 helper API 用 `g32`；类型名比较只在 guest 内存上进行；不把 guest 字符串转成宿主 `std::string` 来决定类型标识（可临时复制做日志/诊断，不参与匹配）。
  4. 两端行为必须相同；用同一 guest EA 探针（§6.3）在两端各验一次；不因宿主编译器/平台不同而分支 RTTI 语义。
  5. `EncodePointer`/`DecodePointer` 是 guest 可见 Win32 API，必须 10 的 shim 两端实现（建议进程内稳定双射；旧 shim 的恒等实现可复用但需按新方案论证；见 §7）。不得透传宿主 `EncodePointer`/`DecodePointer`。**A27**：它们的值是 **32 位不透明值**，可为数据（如 `ThrowInfo`）或函数（如 `GetProcAddress` 结果）；**只有函数值进 02 函数表**；`__ExceptionPtr` 的 Decode 结果是 guest 数据地址，02 不得把它解析为函数/入口。
  6. 宿主 `std::bad_alloc`/宿主异常只可能在 host runtime 内部；不得被 guest `catch(...)` 接住，不得把宿主 `what()` 暴露给 guest（06/07 的 host 异常隔离合同同样适用）。
  7. **RTTI 数据/函数入口边界（review-b M19）**：TypeDescriptor/`??_R0`/`??_R4`/`ThrowInfo`/CTA/CT/COL 是数据，不是函数入口；vtable 扫描不依赖 RTTI 类型（02 按 `??_7`/COL/槽/对象构造）；08 的 `RttiModuleManifest` 的 `data` 段不产生函数表项，只有 `runtime` 段（`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`/`Find*`/ctors）是函数根；`___TypeMatch` 走 helper R(08)，不生成 guest T。

### 3.11 诊断/日志口径

- **构建期**：RTTI 数据计数（TD/COL/CHD/BCA/BCD/vtable 映射）、运行时操作站点清单、不匹配/未解析诊断、路由配置、gate 集合；每条带 guest EA/原因。**不要**把 `.lst` 行号/EA 硬编码当断言；计数是读数，不是运行期规则。
- **运行期**：默认不周期性输出；只在以下一次性/事件点打印：启动时 `exception_ptr` 启动对象模型（保留/stub）路由、gate 命中（终止原因）、R 路线不可用（构建期已 abort 则不运行）、未知 type 名比较失败（可选诊断，带 TD 地址）。避免每个 RTTI 操作都打日志（Live2D 每帧调用）。
- 诊断/退出码格式归 12；08 只给出字段（EA、TD 名、ThrowInfo、路由、原因）。

---

## 4. 数据模型与跨模块接口

### 4.1 Guest 数据布局（保留原文）

> 以下均为 **guest x86-32 MSVC RTTI** 的布局；`g32` = 32 位 guest 地址；所有指针是绝对 guest 地址。**保留原文**：不在宿主重建/重新序列化；运行期直接读。

```cpp
struct GuestTypeDescriptor {         // ??_R0
  g32 vfptr;                         // +0x00 = ??_7type_info@@6B@ 地址
  g32 spare;                         // +0x04 = 0（观察到）
  char name[];                       // +0x08 = 内联 NUL 结尾名字（.?AV... / .PAD）
};

struct GuestCompleteObjectLocator {  // ??_R4（x86 无 pSelf；0x14 B）
  uint32_t signature;                // +0x00（本镜像 0）
  uint32_t offset;                   // +0x04（本 vtable 在完整类中的偏移）
  uint32_t cdOffset;                 // +0x08（构造位移）
  g32 type_descriptor;               // +0x0C -> GuestTypeDescriptor
  g32 class_hierarchy;               // +0x10 -> GuestClassHierarchyDescriptor
};

struct GuestClassHierarchyDescriptor { // ??_R3（0x10 B）
  uint32_t signature;                // +0x00
  uint32_t attributes;               // +0x04（bit0 MI、bit1 virtual；本镜像 0）
  uint32_t num_base_classes;         // +0x08
  g32 base_class_array;              // +0x0C -> g32[num_base_classes]（??_R2）
};

struct GuestBaseClassDescriptor {    // ??_R1（0x1C B）
  g32 type_descriptor;               // +0x00 -> GuestTypeDescriptor
  uint32_t num_contained;            // +0x04
  int32_t mdisp;                     // +0x08
  int32_t pdisp;                     // +0x0C（-1 = 非虚基）
  int32_t vdisp;                     // +0x10
  uint32_t attributes;               // +0x14（本镜像观察 0x40）
  g32 class_hierarchy;               // +0x18 -> GuestClassHierarchyDescriptor
};

// 多态类 vtable：vtable[-1] = g32 COL 地址；vtable 内容为 g32 函数入口。
// 本镜像观察：DDTexture vtable 0x52EDF8；vtable[-1]=0x52EDF4=??_R4DDTexture；COL TD=??_R0?AVDDTexture；CHD 等见 §1.3。

struct GuestThrowInfo {              // 06/08 共用（16 B）
  uint32_t attributes;               // +0x00（本镜像全 0；___TypeMatch 第三参测试其 bit0/1）
  g32 pmfn_unwind;                   // +0x04（26/35 非空且非 nullsub_1）
  g32 forward_compat;                // +0x08（全 0）
  g32 catchable_type_array;          // +0x0C -> GuestCatchableTypeArray
};
struct GuestCatchableTypeArray {     // CTA
  uint32_t n;                        // +0x00
  g32 ct[];                          // +0x04..
};
struct GuestCatchableType {          // 28 B
  uint32_t properties;               // +0x00（本镜像 0/1）
  g32 type_descriptor;               // +0x04 -> GuestTypeDescriptor
  int32_t mdisp, pdisp, vdisp;       // +0x08/+0x0C/+0x10（本镜像全 (0,-1,0)）
  uint32_t size_or_copy_offset;      // +0x14
  g32 copy_function;                 // +0x18（55/65 非空）
};

// type_info 对象就是 GuestTypeDescriptor；其 vtable ??_7type_info@@6B@ 只有 1 槽（scalar deleting dtor）。
// 没有 name()/operator== 虚槽（operator== 是非虚成员，0x4E6FE7）。
```

**名字比较原语**：`GuestTypeDescriptor.name` 是内联 UTF-8/ASCII 字节串，不是指针。`type_info::operator==` 比较 `name+1`（即 TD+9）；`___TypeMatch` 比较 `name`（TD+8）。名字是 guest 内存，比较须在映射区内有界进行。

**A27 值域**：`EncodePointer`/`DecodePointer` 是 **32 位不透明值**；可为数据（`ThrowInfo`、`__ExceptionPtr` 内的 `+0x1C`）或函数（`GetProcAddress` 结果）。只有函数值进 02 函数表；`__ExceptionPtr` 的 Decode 结果是 guest **数据**地址（`ThrowInfo*`），02 不得把它解析为函数/入口；生成代码/表也不得把该解码值当调用目标（A27）。

**Exception_ptr 对象布局**（详见 §3.5.1）：

```cpp
struct GuestExceptionPtrObject {     // guest 堆，0x54 B
  uint8_t record[0x50];              // EXCEPTION_RECORD 拷贝；+0x14 magic / +0x18 对象 / +0x1C EncodePointer(TI)
  uint8_t flag;                      // +0x50
  uint8_t pad[3];
};
// std::exception_ptr（guest）= std::tr1::shared_ptr<__ExceptionPtr>，
// 控制块是另一个 guest 堆对象；全局 m_badAllocExceptionPtr = 0x55F170。
```

### 4.2 构建期模型（08 输出/管理；与 01/02/06 对账）

```cpp
enum class RttiDataKind : uint8_t {
  TypeDescriptor, CompleteObjectLocator, ClassHierarchy, BaseClassArray,
  BaseClassDescriptor, TypeInfoVTable
};

struct RttiDataEntry {
  g32 ea; RttiDataKind kind;
  g32 section;                  // 所在模块/节（诊断）
  std::string raw_name;         // TypeDescriptor: guest 名字原文（可含非 ASCII，按字节）
  g32 vfptr;                    // TD: ??_7type_info 地址
  g32 col, chd, bca;            // 图关系（按种类填）
  std::vector<g32> bases;       // BCA/BCD 解析结果（TD 地址）
  std::vector<g32> vtables;     // 由 vtable[-1] 反查到的 vtable 地址
};

enum class RttiOpKind : uint8_t {
  TypeId, DynamicCast, TypeInfoEqual, TypeMatch,
  ThrowBadTypeId, ThrowBadCast, ThrowNonRtti, // 诊断用
};
enum class RttiRoute : uint8_t { T, R08 };   // T = guest 函数翻译；R08 = 08 helper canonical
// A6：___TypeMatch 恒为 R08；___RTtypeid/___RTDynamicCast/type_info::operator== 默认 T、可选 R08。
enum class StartupExceptionPtrRoute : uint8_t { Keep, Stub }; // A13：08/11 唯一来源，默认 Keep；06 §4.1 引用同一类型（不另立语义）；01/12 派生

struct RttiRuntimeSite {
  g32 op_ea;                    // 调用点/指令 EA
  g32 caller_func;              // 所在函数入口
  RttiOpKind kind;
  g32 runtime_func;             // ___RTtypeid / ___RTDynamicCast / operator== / ___TypeMatch 入口
  std::vector<g32> arg_td;      // 静态 TypeDescriptor 实参（仅 TypeId/DynamicCast，如 Target/Src；**不是 TypeMatch 的 ht**）
  std::vector<g32> arg_throw_info; // 静态 ThrowInfo 实参（诊断）
  bool conditional;             // 条件路径（Concurrency/PPL 等）
};

struct RttiTypeMatchArgs {         // A6/P2：type_match 的 guest EA 实参契约
  g32 handler_type_ea;            // HandlerType* guest EA：adjectives@+0, pType@+4, dispCatchObj@+8, addressOfHandler@+0xC
  g32 ct_ea;                      // CatchableType* guest EA：properties@+0, pType@+4, ...
  g32 thrown_ti_ea;               // thrown ThrowInfo* guest EA：attributes@+0（record+0x1C）
};
// type_match(handler_type_ea, ct_ea, thrown_ti_ea)；第一参不是 TypeDescriptor*/handler.pType。

struct RttiRuntimeFunction {
  g32 ea; RttiOpKind kind;      // TypeId / DynamicCast / TypeInfoEqual / TypeMatch
  bool collapsed;               // .lst 折叠，需按 PE 字节
  RttiRoute route;              // TypeMatch 固定 R08（A6）；其余默认 T、08 可改 R08
  std::vector<g32> call_sites;  // 调用点
  std::vector<g32> helpers;     // FindCompleteObject/PMD/...（动态发现）
  // 仅 R 路线：
  g32 bad_typeid_ti, bad_cast_ti, non_rtti_ti;
  g32 bad_typeid_ctor, bad_cast_ctor, non_rtti_ctor;
  g32 msg_bad_typeid, msg_bad_cast, msg_non_rtti_badread, msg_non_rtti_av;
};

enum class ExceptionPtrSiteKind : uint8_t {
  XcuInit, InitBadAlloc, CopyException, PtrCtor, CallCopyCtor, PtrDtor,
  DeleteExceptionPtr, AtExitDtor, BadAllocGlobal, BadAllocFallback,
  CurrentException, CurrentExceptionEntry, CurrentExceptionHelper,
  RethrowEntry, RethrowHelper, StdCurrentException, StdRethrowWrapper,
};
struct ExceptionPtrSite {
  g32 ea; ExceptionPtrSiteKind kind; g32 func; bool startup_unconditional;
  bool in_ppl_condition;        // 入口是否仅条件路径可达（诊断）
  bool gated;                   // 默认 N 模式下是否被 gate
};

struct RttiModuleManifest {
  uint32_t version; std::string module_sha256; g32 image_base;
  std::vector<RttiDataEntry> data;
  std::vector<RttiRuntimeSite> ops;
  // A6/P2：06 的 host catch 匹配实参见 RttiTypeMatchArgs（handler_type_ea = HandlerType* EA，不是 TD/pType）
  std::vector<RttiRuntimeFunction> runtime;
  std::vector<ExceptionPtrSite> exception_ptr;
  // 配置（由构建期按 06/11/12 决定；运行期不降级）：
  RttiRoute type_match_route;   // 固定 R08（A6）；写 T 即构建期 abort
  bool current_exception_supported; // 默认 false（N）
  StartupExceptionPtrRoute startup_exception_ptr_route; // 唯一来源（A13）；默认 Keep；06/01/12 派生
  bool host_rtti_forbidden;     // 12 B7 默认关闭 + 符号检查；建议/要求 true
  std::vector<std::string> diagnostics;
};
```

### 4.3 运行期 API（08 提供；06/07/其他模块消费）

```cpp
namespace rtti {
  // ---- guest 数据读取（04 helper；返回 guest 地址/布尔；不创建宿主类型对象） ----
  bool td_valid(g32 td);                  // 可读 && name 有 NUL（有界）
  g32  td_name(g32 td);                   // TD+8 的 guest 地址；0 = 无效
  bool td_equal(g32 a, g32 b);            // 0x4E6FE7 语义：比较 a+9 / b+9
  bool type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea); // 0x4EFC8A 语义（§3.2.1）；第一参 = HandlerType* guest EA（pType@+4/adjectives@+0），不是 TD/handler.pType

  // `type_match` 是 06 通用 catch 匹配的 canonical（A6）；`___TypeMatch` 为 11 R(08)，默认不生成 guest T。
  // `td_equal` 仅对应 `type_info::operator==`/异常规格；`type_info::operator==` 默认 T（08 可选 R08）。

  // ---- 可选 R 路线（仅当 runtime function.route == R08；___TypeMatch 除外，恒有 helper） ----
  g32 rt_typeid(g32 obj);                 // guest TD 地址；失败经 06 throw
  g32 rt_dynamic_cast(g32 inptr, int32_t vfdelta, g32 src_td, g32 dst_td, bool is_ref);

  // ---- 条件路径 gate（默认 N；A32：06 默认不提供 raise_cxx_from_record） ----
  [[noreturn]] void unsupported_current_exception(g32 site_ea);
  [[noreturn]] void unsupported_rethrow(g32 site_ea);

  // ---- G/H 或显式 host exception_ptr 才使用的钩子；默认 N 不导出/不调用（A23/A32） ----
  // 接口形状由 06/08 在 G/H 实现时冻结；启动 Keep 对象模型不经过它们。
  void on_exception_copy(g32 record_ea);
  void on_exception_release(g32 record_ea);

  // ---- 可选诊断 ----
  const char* kind_name(RttiOpKind);      // 日志用；不参与匹配
}
```

- **不做**类型注册、不做 type→id 表、不做宿主 `type_info` 缓存；`td_name` 不复制到宿主字符串供匹配。
- `type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea)`：`handler_type_ea` 是 **`HandlerType*` 的 guest EA**（`adjectives@+0`/`pType@+4`），**不是 TypeDescriptor*，也不是 `handler.pType`**；`ct_ea` 是 CTA 项 CT 地址；`thrown_ti_ea` 是 thrown ThrowInfo 地址。06 传 `handler.handler_type_ea`（HT EA）；08 内部从 `ht+4` 取 pType、从 `ht+0` 取 adjectives。**不默认提供 `(pType, adjectives)` 重载**；06 若只存 pType 必须补 HT EA（P2）。`type_match` 是 `___TypeMatch` 的 canonical 实现，06 的 CTA 循环必须调用它；`td_equal` 只用于 `type_info::operator==`/异常规格。
- R 路线的 `throw_guest`/异常构造由 06/08 接口完成（见 §3.3.2/§3.7）；`rtti` 不直接调用 06 的 host `throw` 类型细节。
- G/H 的重抛统一走 06 的 `eh::raise_cxx_from_record(record_ea, view)`（A32）；默认 N 下 06 不提供、`rtti` 只导出 gate。08 不读写 PTD（A9）。

### 4.4 PTD 与线程状态

见 §3.9 与 **A9**。PTD 是 guest 对象（0x214 B），**归 11/guest CRT**（owner/分配/释放/FLS 回调/accessor）；05 的 `GuestThreadCtx` 只提供 **`eh_state*`**（06 `EhThreadState`）与 **`fault_state*`**（07 `ThreadExceptionState`）槽及生命周期 hooks。06/07 的 PTD 字段访问经 11 accessor；**08 不读写 PTD、不维护 PTD 镜像/副本**。G/H 支持 current_exception 时，G 由 06 经 11 accessor 写 `+0x88/+0x8c/+0x90`，H 由 08 消费 06 的 `ExceptionState`/`GuestExceptionView`（不直接读 PTD）。默认 N 下 08 不碰 PTD。

### 4.5 跨模块接口表

| 模块 | 08 需要对方提供 | 08 提供给对方 | 待确认 |
|---|---|---|---|
| **01 装载/启动** | 固定基址（AGE `0x400000`/AGERC `0x10000000`；本版不重定位，冲突 abort，A4）；模块窗口、节映射、`image_base`；`StartupTableManifest` 的 XCU/atexit 条目；`_InitBadAllocException` 标记（由 `StartupExceptionPtrRoute` 派生，A13）；函数根（init table/atexit 目标进 02） | RTTI 数据校验/清单（只读诊断）；`StartupExceptionPtrRoute`（08/11 唯一来源，默认 Keep）；异常指针 manifest 中的站点 | **01 §4.1 已补 08 行（`StartupExceptionPtrRoute`/`StartupTableManifest`/`init_bad_alloc_site`/`ModuleScope`；已对齐）**；动态模块 RTTI 表是否纳入构建期分析（本轮延后）；固定基址下 RTTI 绝对指针原样可用（A4） |
| **02 函数/ABI** | RTTI 运行时/折叠 helper 与 `__ExceptionPtr` 函数作为函数入口（含 XCU/atexit 地址取用、`bad_typeid` 等 ctors、`pmfnUnwind`/`copyFunction` 种子）；调用点/ABI（`___RTtypeid` 1 参、`___RTDynamicCast` 5 参）；vtable 槽与虚调用解析；折叠体按 PE 字节解码；`EncodePointer` 值域按 A27 | RTTI 数据地址清单（**不是函数根**；TypeDescriptor/ThrowInfo/CTA/CT/COL/`??_R0`/`??_R4` 不是入口）；运行时函数清单/入口要求；**`___TypeMatch` 11 R(08)/08 helper canonical（不设 guest T 根）**；`type_match` 等 helper 是 host 调用；无 RTTI 依赖 ABI | `___TypeMatch` 等不双实现（A6）；折叠 helper 根补全；vtable 扫描不依赖 RTTI 类型（确认；02 §2.2.5 已定）；EncodePointer 数据/函数边界（A27） |
| **03 指令/生成** | 完整翻译 guest RTTI（除 `___TypeMatch` 之外）/`exception_ptr` 函数；不发射宿主 `typeid`/`dynamic_cast`；EA→host 标签/探针；异常对象栈槽/帧物化（与 06/05）；类型实参 `push imm` 解析（02/03） | 哪些 EA 是 RTTI 操作（诊断/验证）；R 路线替换清单；**`___TypeMatch` 不生成 guest T（R(08)）**；gate 清单 | 编译选项按 12 B7（host RTTI 关闭）；`___RTtypeid` 等折叠函数翻译覆盖；`push imm` 类型实参只是 `g32` 数据（M19） |
| **04 内存/arena** | guest 访存 helper（有界读/字符串比较、指针有效性）；guest 堆（`__ExceptionPtr`/shared_ptr/对象复制）；arena 映射窗口 | RTTI 数据只读访问约定；`__ExceptionPtr` 在 guest 堆；R 路线异常对象存储请求 | 异常对象存储/寿命（05/06）；RTTI/vtable 绝对指针在固定基址 arena 的地址映射；无效读的报告 |
| **05 栈/线程/TLS** | host 栈在 arena 与否（影响 R 路线对象地址）；`GuestThreadCtx` 的 `eh_state*`/`fault_state*` 槽与生命周期（A9）；线程退出清理；FLS；`exception_ptr` 跨线程的 guest 堆可用性 | 08 不进行线程栈切换/不迁移 exception_ptr；不读写 PTD；G/H 的异常字段只经 11 accessor/06-07 状态 | R 路线对象能否放 host 栈（若在 arena）；线程退出时 exception_ptr/全局 shared_ptr 清理；FLS 顺序；`eh_state`/`fault_state`（A9） |
| **06 EH/SEH** | **06 的 catch 匹配调用 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`（A6；第一参 = HandlerType* guest EA，不是 `handler.pType`/TD）**；`GuestExceptionView`/`FaultRecord`（07 提供，08 只引用）；CTA/ThrowInfo 数据；对象 copy/dtor；`raise_cxx_from_record`（A32；默认 N 不提供）；`__ExceptionPtr` 独立对象/不替它释放（A23）；启动 route 派生（A13） | `td_name`/`td_equal`（仅 operator==/规格）/`type_match`（canonical）；RTTI 异常类型/TI/构造器/消息（R 路线）；gate→terminate；`__ExceptionPtr`/current/rethrow 的接口 | `guest_record` owner（G/H）；`raise_cxx_from_record` 签名/所有权；`on_exception_copy/release` 形状；抛对象寿命；SEH4 T 路由是否含 RTTI 函数（T 默认）；`current_exception` 支持范围；`__ExceptionPtr` 与 `ExceptionState` 隔离（A23 已定） |
| **07 fault/translator** | `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`（A1/A2）；SEH4 filter 搜索先于 translator；`RaiseException` 重抛引用 06 `raise_cxx_from_record`（A32）；`ThreadExceptionState` 放在 05 `fault_state*`（A9）；`GuestExceptionBlockHandle` | RTTI 函数内 AV 的期望（filter→`__non_rtti_object`）；`exception_ptr` 对象跨线程语义；`SE_Exception` 类型匹配；08 不定义 record、不实现 `guest_dispatch_search(view)` | R 路线无 filter 的差异；`RaiseException(0xE06D7363)` 的 C++ 码 gate（默认 N）；跨线程 exception_ptr |
| **09 FP** | 无（RTTI/exception_ptr 不涉及 FP）；FP 异常码/`__XcptFilter` 的 owner 按 **A17**：**11 T(full) + 09 码表 + 06 调用/消费**；07 只提供 `FaultRecord`/`GuestExceptionView`；08 只消费、不实现 | RTTI 函数内 filter 是 AV/非法指令，不是 FP | 无（确认 `___RTtypeid`/`___RTDynamicCast` 的 filter 不检查 FP；`___set_fpsr_sse2` 等非本模块） |
| **10 shim** | `EncodePointer`/`DecodePointer`（启动 exception_ptr 必需；A27 32 位不透明值/数据或函数）；`RaiseException`（G/H 重抛，默认 N gate）；`RtlUnwind` 不被 08 使用；shim 不吞 guest 异常；回调边界 | 需要 shim 的 API 清单/语义；`__ExceptionPtr` 的 Decode 是数据地址（不得被 02 当函数） | `EncodePointer` 恒等 vs 随机双射（建议恒等可接受；10 定）；`DecodePointer` 非编码值语义；`RaiseException` 默认 gate |
| **11 CRT/STL** | 逐函数 `CrtRoute`/五值路由：RTTI 运行时（`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认、08 可 R；`___TypeMatch` 恒 R(08)）；exception_ptr 启动 T/条件 R；`_CurrentException`/`_RethrowException` 不 T（条件 R(08) 或 gate）；`StartupExceptionPtrRoute`；`EncodePointer`/`DecodePointer` shim；PTD owner/accessor（A9） | 行为合同/接口；R 路线等价实现；`td_equal`/`type_match` 语义；gate 清单；启动 Keep/Stub 建议（由 route） | **11 已修订/已登记**：`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 默认 T（08 可改 R）；`___TypeMatch` R(08)；启动 T / 条件 current R(08)/gate；仅剩“上述三项最终 T vs R（若改 R 的 08 helper 交接）”；`_CallCopyCtor`/`copyFunction`/`_BadAllocException` 保留、`type_info::name` 不引入、`what()` 不替换已对齐 |
| **12 构建/验证** | manifest 输出/诊断/退出码/路由配置；编译 flags（**12 B7 默认关闭 host RTTI** + 符号检查）；探针注册；两端构建 | `RttiModuleManifest`/`RttiRuntimeSite`/`ExceptionPtrSite` 结构；R 路线构建 abort 原因；gate 原因；探针 EA 清单；host RTTI off 要求 | host RTTI 已定关闭（12 B7；08 要求 + 符号检查）；符号扫描工具/失败条件；Stage 0/完整集构建模式；探针档位；12 消费 manifest/ExceptionPtr 表（H6） |

### 4.6 `待其他模块确认`（汇总清单）

1. **01**：固定基址（AGE `0x400000`/AGERC `0x10000000`，无 `.reloc` 重定位，A4）是否保证 RTTI/vtable 绝对指针原样；`StartupExceptionPtrRoute`（08/11）派生的 `has_init_bad_alloc_exception` 标记；**01 §4.1 已补 08 行（已对齐）**；动态模块 RTTI 表纳入构建期分析（后续）。
2. **02**：RTTI 数据/TypeDescriptor/ThrowInfo/CTA/CT 指针**不是**函数入口；XCU/atexit 条目产生的 RTTI/exception_ptr 根（`0x51C2A9`/`0x51C423` 等）进根；折叠 RTTI 函数内的辅助函数根补全；vtable 扫描不依赖 RTTI 类型；**`___TypeMatch` R(08)/08 helper canonical、不与 guest T 双实现（A6）**；EncodePointer 数据/函数 A27；RTTI 函数 ABI。
3. **03**：RTTI/exception_ptr 函数按 11 route 翻译（`___TypeMatch` 不生成 guest T；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认）；不发射宿主 RTTI/`typeid`/`dynamic_cast`；EA→host 标签/探针；`push imm` 类型实参解析；生成物关闭宿主 RTTI（12 B7）。
4. **04**：guest 访存/字符串比较 helper 的有界语义；`__ExceptionPtr`/shared_ptr 的 guest 堆；R 路线异常对象存储/寿命；无效 RTTI 读的错误报告。
5. **05**：host 栈在 arena（影响 R 路线对象地址/寿命）；`GuestThreadCtx` 的 `eh_state*`/`fault_state*` 槽（A9）；线程退出与 FLS；`exception_ptr` 跨线程 guest 堆可用性；08 不读写 PTD。
6. **06**：`type_match(handler_type_ea, ct_ea, thrown_ti_ea)` 集成（canonical，A6 已定；第一参是 **HandlerType* guest EA**（`pType@+4`/`adjectives@+0`），06 传 `handler.handler_type_ea`，**不得传 `handler.pType`/TD**；P2）；`raise_cxx_from_record`（A32；默认 N 不提供）；`__ExceptionPtr` 独立对象/不替它释放（A23）；`on_exception_copy/release` 仅 G/H 或显式 host exception_ptr；`guest_record` owner（仅 G/H）；抛对象寿命；SEH4 T 路由是否包含 RTTI 函数；`current_exception` 支持范围；`__CxxThrowException` 替换与启动成功路径无关。
7. **07**：A1/A2 唯一 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`（08 不定义 `ForeignRecord`/`FaultInfo`）；RTTI 函数 AV filter/SEH4 搜索顺序（内层优先）；`RaiseException` 重抛走 06 `raise_cxx_from_record`（A32）；PTD 字段经 11 accessor（默认 N 下 08 不碰）；`SE_Exception` 类型匹配。
8. **10**：A27 `EncodePointer`/`DecodePointer` 32 位不透明值（数据/函数；只有函数值进 02 表）；`__ExceptionPtr` 的 Decode 是数据地址；`RaiseException`（G/H；默认 N gate）；shim 不吞 guest 异常；`SetUnhandledExceptionFilter` 不属 08。
9. **11（已修订，已对齐）**：`___TypeMatch` R(08)/08 helper canonical（不双实现）；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认/可 R；`StartupExceptionPtrRoute`（A13）；PTD owner/accessor（A9）；`_CallCopyCtor`/`copyFunction`/`_BadAllocException` 保留；`type_info::name` 不引入；`what()` 不替换；`_CurrentException` 不 T。仅保留最终 T vs R 选择（11 默认 T、08 可 R）及若改 R 的 helper 交接。
10. **12**：host RTTI 已定关闭（B7）+ 08 要求符号检查；消费 `RttiModuleManifest`/`ExceptionPtrSiteTable`（H6）；manifest/探针/退出码；两端构建；Stage 0/完整集模式。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 构建期错误/abort

| 情况 | 处理 |
|---|---|
| 符号提示与结构不符（`??_R0` 地址不是 TD、名字不可读等） | 诊断 `rtti_hint_mismatch`；**以结构为准**；不因为一个未使用的类型 abort |
| RTTI 数据图内指针越界/未对齐/成环 | 诊断 `rtti_bad_graph`（带 EA）；不生成运行期断言；**若该条目被 R 路线引用**则 abort |
| 运行时操作候选无法结构校验（T 路线） | 只诊断；不阻塞翻译；若因此无法生成 gate 且 `current_exception = Unsupported` → 见下 |
| `current_exception = Unsupported` 但 gate 入口无法识别 | 诊断 `exception_ptr_gate_unresolved`；要求 05/10 的 PPL/MF 边界响；在支持前不得验收含该路径输入（不要静默） |
| 11/02 route 把 `___TypeMatch` 标成 T（与 A6/11 的 R(08) 冲突），或保留 guest T 版本却无 08 逐位等价夹具 | **构建期 abort** `RttiTypeMatchRouteConflict`（不得双实现/双语义；`___TypeMatch` 恒为 08 helper canonical） |
| R 路线被选中但坏类型 TD/TI/构造器/消息字面量解析失败 | **构建期 abort** `RttiEquivalenceUnavailable`（带缺失项/EA） |
| `StartupExceptionPtrRoute::Stub` 但 08/11 未提供等价物 | 构建期 abort `ExceptionPtrStubUnproven`（不能静默跳过；Keep 为默认） |
| 生成物出现宿主 RTTI 符号（在禁止时） | **构建期 abort** `HostRttiLeaked`（符号/对象/来源） |
| 02/03 未把 RTTI 运行时函数/辅助纳入翻译（T 路线，`___TypeMatch` 除外） | 诊断/构建失败 `RttiFunctionNotTranslated`（应是 01/02 根清单问题）；不生成空 stub；`___TypeMatch` 应有 08 helper，不需要 guest 根 |
| `SetUnhandledExceptionFilter`/`RaiseException` 等非本模块接口被误接 | 不处理；诊断归属错误 |

### 5.2 Stage 0 的运行期行为

- **RTTI 成功路径**：照常运行（Live2D draw 的 typeid/operator==/dynamic_cast 成功，不依赖 host RTTI）；探针应命中。
- **RTTI 失败**：
  - `typeid` null/`td==0`/AV → guest 代码经 `__CxxThrowException`（06 的 Stage 0 桩）→ **terminate**（至少带终止原因；EA/异常类型/消息可得则一并带）；
  - `dynamic_cast` 失败且 `isReference` → `bad_cast` throw → terminate；`isReference=0` → 返回 0（正常 guest 语义，不 throw；Stage 0 也如此，因为这是 guest 代码正常分支，不经过 `__CxxThrowException`）；
  - `__non_rtti_object`/bad_typeid/bad_cast 的 CTA/catch 匹配在 Stage 0 不发生（06 不生成 catch）。
  - AV 在 RTTI 函数内：由 06 的 Stage 0 处理（SEH4 filter/handler 不生成；filter 执行/异常路径 → terminate；07 的 Stage 0 fault 也 terminate）。
- **exception_ptr**：`StartupExceptionPtrRoute=Keep`（默认）正常启动/退出；失败（malloc/`_CallCopyCtor`/坏 record）经 `__CxxThrowException` → terminate；不读 PTD/current_exception。`Stub` 路径按 §3.5.3 的差异登记，成功路径同样不依赖当前异常；由同一 route 派生 06/01/12 标记。
- **current_exception/rethrow**：默认 N gate → terminate（若 PPL 路径被触发）；正常 MPG 不触发；不给出“返回空 exception_ptr”的静默结果；默认 N 下 06 不提供 `raise_cxx_from_record`（A32），07/08/11 都显式 gate。
- **what()/name()**：`what()` 是 guest 代码/vtable，正常运行；`name()` 不存在，不应出现。

### 5.3 完整集的运行期边界

- RTTI 失败抛出的 guest 异常进入 06 的 host throw/CTA 匹配；若被 guest catch 接住，按 06 的 catch 对象构造/析构；未捕获 → 06 terminate（与 target 的未处理行为对应）。
- AV 在 RTTI 函数内（T 路线）：07 的 `FaultRecord`/`GuestExceptionView` 经 `guest_dispatch_search(view)` 送入内层 06 SEH4 filter，选中后 06 `throw_selected` 进入 host 展开并构造 `__non_rtti_object`；外层 C++ 可 catch(bad_typeid)/catch(exception)/catch(...)（按 CTA；A1/A2）。
- R 路线：AV 变为 helper 的 checked-read 异常（`__non_rtti_object`），不再经过 07 的 `FaultRecord`/`guest_dispatch_search(view)` 或 SEH4 filter/translator；已在 manifest 登记差异（§3.3.2/§8.1）。
- `exception_ptr`：`StartupExceptionPtrRoute=Keep` 路径不变；`current_exception` 若仍 N → gate；若 G/H → 06/07/05 的线程状态 + 11 PTD accessor；G/H 重抛走 06 `raise_cxx_from_record`（A32）；未捕获/跨线程按 guest C++ 语义（不跨线程 catch）。
- 未知/损坏的 guest RTTI 数据：guest 代码自行 fault→`__non_rtti_object`（T 路线）；R 路线 checked read；不得让宿主越界/崩溃（04 helper 有界）。
- 宿主异常（非 `GuestThrow`）不得被 guest catch；host RTTI 泄漏按构建期失败（§3.10）。
- `__ExceptionPtr` 校验失败/分配失败：guest 代码 `terminate`/抛 `bad_alloc`；完整集按 06 的 host throw；启动期失败在 `_WinMain` 前终止（target 行为）。`__ExceptionPtr` 是独立 guest 对象（A23），06 不替它释放；启动 Keep 对象模型不变。
- AGERC/跨模块：本轮延后；运行时按名字比较与 guest 数据读取天然支持已加载模块的 RTTI；但 AGE 的构建期表不覆盖 AGERC，需后续模块分析。跨模块动态 `___RTDynamicCast` 若 AGERC 自己的 RTTI 运行时被翻译，按同一格式。

### 5.4 Stage 0 vs 完整集（RTTI / exception_ptr 差异）

| 面 | Stage 0 | 完整集 |
|---|---|---|
| RTTI 数据 | 识别/保留原文（不重建） | 同左 |
| RTTI 运行时函数 | `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 翻译；`___TypeMatch` 不 T（R(08) helper）；失败 throw/AV → terminate | 同上 + 06 host EH/SEH4（`GuestExceptionView`/`guest_dispatch_search(view)`）；失败按 guest catch/未捕获终止；`___RTtypeid`/`___RTDynamicCast`/`operator==` 若 11 replace → R 路线（登记 AV 差异）；`___TypeMatch` 恒 helper |
| `typeid` 成功 | 正常返回 TD | 同左 |
| `typeid` null / TD 缺失 / AV | terminate | 抛 `bad_typeid`/`__non_rtti_object`（可被 catch/未捕获 terminate） |
| `dynamic_cast` 失败（isReference=1） | terminate | 抛 `bad_cast` |
| `dynamic_cast` 失败（isReference=0） | 返回 0（guest 正常分支） | 同左 |
| catch 类型匹配 | 不生成（无 catch）；不调用 `type_match`（仅 manifest/验证用） | 06 的 host catch 循环 + 08 `type_match`（完整谓词 canonical，A6）；CTA/PMD/copy 由 06；`td_equal` 仅 `operator==`/规格 |
| `___TypeMatch`/`type_info::operator==` | `___TypeMatch` 不生成 guest T（R(08) helper canonical）；`type_info::operator==` T 翻译；失败/AV terminate | `___TypeMatch` 恒 08 helper（R(08)）；`type_info::operator==` T（08 可选 R → `td_equal`）；`td_equal` 仅异常规格/其它 `operator==` |
| `what()` / 异常对象 | guest 对象/vtable；`what()` 正常 | 同左；不替换为宿主 |
| `type_info::name()` | 不存在，不实现 | 同左（若未来模块有，需新接口） |
| exception_ptr 启动/退出 | **`StartupExceptionPtrRoute=Keep`（默认）** 或 Stub（需等价）；成功不抛、失败 terminate；不读 PTD | Keep；失败进入 host throw；不读 PTD；06/01/12 标记从 route 派生 |
| `current_exception` | gate → terminate（若触发） | 默认 N gate；若 G/H，G 由 06 经 11 accessor 同步 PTD，H 由 08 消费 06 `ExceptionState`/`GuestExceptionView`；默认 N 下 06 不提供 `raise_cxx_from_record`（A32） |
| rethrow | gate → terminate（若触发） | 同左（N）；若 G/H 则统一走 06 `raise_cxx_from_record`（A32） |
| PTD 异常字段 | 08 不读写（PTD 归 11/guest CRT，A9） | 08 不读写；PTD 归 11/guest CRT、经 11 accessor；G 时 06 写、H 时 08 只读 host 状态 |
| 跨线程 exception_ptr | 对象模型在 guest 堆，但正常路径不跨线程；不支持 PPL | 同左（默认 N）；若支持则按 guest C++ 语义 |
| host RTTI 隔离 | 必须 | 必须 |
| 共享 06/07 | Stage 0 的 terminate 合同/最小 fault | 完整 EH/SEH4/translator |
| 验证 | 正常 Live2D 成功路径 + 启动 exception_ptr；失败/AV terminate | 模式矩阵 + catch 匹配 + exception_ptr 启动/退出 + 两端 |

### 5.5 分阶段/验收门槛（08 侧）

- **Stage 0 门槛**：Live2D 正常路径的 RTTI 成功（`0x4C87EF`/`0x4C87FD`/`0x4C8815` 命中 >0）；启动/退出 `exception_ptr` 站点命中（Keep）；RTTI 失败/AV 注入 → terminate；current/rethrow（若可触发）→ gate terminate；宿主 RTTI 无泄漏；两端各验一次。
- **完整集门槛**：06 的 catch 匹配只使用 08 `type_match`（canonical），其语义与已核 guest `___TypeMatch` 真值表一致（有单元/夹具；若保留 guest T 版本则须逐位等价，默认不需要）；`bad_typeid`/`bad_cast`/`__non_rtti_object` 的 throw/catch/未捕获行为；`exception_ptr` 启动/退出成功；N 模式下 current/rethrow gate 仍响亮；若 G/H 支持，则经 11 accessor 的 PTD 同步/06 `raise_cxx_from_record` 重抛验证通过；两端；无静默降级。
- **不要求**：本模块不承担 06/07 的 EH/SEH4/fault 完整集验收；不把 Stage 0 当完整集。

---

## 6. 验证 / 观测

### 6.1 验收口径

- **不设独立 oracle**；不做完全一致状态比较；用**存档跑已知测试路径**（D6）；不修改 `saves/`，复制到私有 appdata；运行用真安装资源的只读视图（仓库纪律）。
- 不跑全量测试作为默认；08 只做具名探针/单元（AGENTS §18）。
- 探针按 **guest EA** 标注（与宿主平台无关）；生成代码需提供 guest EA→host 标签/诊断映射（03/12）。

### 6.2 构建期静态检查（可做单元/探针）

1. `RttiModuleManifest` 完整：TD/COL/CHD/BCA/BCD 数据图条目、`vtable[-1]` 反查、运行时操作站点（`___RTtypeid` 1/`___RTDynamicCast` 2/`type_info::operator==` 3/`___TypeMatch` 2 为当前读数，不是硬断言）、exception_ptr 站点（XCU/atexit 无条件）、**`StartupExceptionPtrRoute`（A13）与 `___TypeMatch` R(08) route（A6）**。
2. 不变量：`??_R0` 对象 `+0`=type_info vtable；TD 名字有 NUL；COL/CHD/BCD 指针在图内；不把 RTTI 数据（TD/`??_R0`/`??_R4`/ThrowInfo/CTA/CT）注册为函数入口；`??_7` vtable 的 `[-1]` 若是 COL 则反查成立；vtable 扫描不依赖 RTTI 类型。
3. 运行时函数/辅助的翻译覆盖（T 路线，`___TypeMatch` 除外）：02 根清单包含 `0x4C87B0` 调用的 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`，以及折叠体内的辅助/ctors；**`___TypeMatch` 不生成 guest T（R(08)/08 helper canonical）**；03 生成物可编译。
4. 失败路径/异常类型解析（R 路线）：坏类型 TD/TI/构造器/消息地址解析完整；缺失则 abort。
5. 宿主 RTTI 隔离：**12 B7 默认关闭**；生成物/符号表无宿主 RTTI 符号（`__RTtypeid`/`__RTDynamicCast`/`_ZTI`/`typeinfo for` 等）；`-fno-rtti`/`/GR-` 配置可用；检查失败即 `HostRttiLeaked`。
6. 语义对照（host 单元/夹具，非 oracle）：`td_equal`/`type_match` 对已核样本（`type_info::operator==` +9、`___TypeMatch` +8、CT properties/HT adjectives/TI attributes 边界）与 guest 反汇编真值表一致；`type_match` 是 canonical（A6）；`bad_typeid`/`bad_cast`/`non_rtti` 的 TD/TI/消息解析一致；若保留 guest `___TypeMatch` T 版本，必须逐位等价并由本夹具锁定（默认不需要）。
7. 与 06 的接口：`type_match` 调用形态（HT/CT/TI 指针）；CTA 循环不重复实现名字比较；`td_equal` 仅 `type_info::operator==`/异常规格；`___TypeMatch` 与 `operator==` 不混用；`___TypeMatch` 为 R(08)/不双实现。

### 6.3 运行期探针/断点建议（guest EA；两端同用）

> 说明：`--until <EA>` 只认派发块边界，不能当函数入口 trace；用断点/一次性诊断/opcode 钩子或生成的 EA 标签探针（见 `[rtti-exception §5.6]`）。EA 为 guest EA，宿主无关；在两端各跑一次。

| 目标 | EA | 场景/输入 | 正常成功路径期望 | 备注 |
|---|---|---|---|---|
| Live2D draw RTTI | `0x4C87B0`（入口）、`0x4C87EF`（`___RTtypeid`）、`0x4C87FD`（`operator==`）、`0x4C8815`（`___RTDynamicCast`） | 正常启动→TITLE；或进入有 Live2D 的 ADV（存档已知路径）；SETL2DMOC 的 `0x522D` 也命中 | 各命中 >0（至少 `0x4C87B0`/`0x4C87EF`/`0x4C87FD`/`0x4C8815`）；`i341`/`i345` 钩子 >0；`i34e` >0 | 运行期直接命中仍 `[待核]`；若全 0 先查 Live2D/模型加载 |
| 启动 exception_ptr | `0x51C2A9`（XCU 初始化）、`0x50CBB1`、`0x50CA1F`、`0x50C332`、`0x50C2BA` | 任意正常启动（不需 Live2D/电影） | 各 ≥1（若 Keep）；若 0 → 启动链被替换/跳过，需等价登记 | 退出 `0x51C423`/`0x50C46C` ≥1 于正常退出 |
| 启动/退出 exception_ptr（stub 检查） | `0x51C2A9`/`0x51C423` | 任意启动/退出 | 若 Stub 则 0；必须同时看到等价替代/差异登记 | 不能“0 次且无登记” |
| 条件路径（应 0） | `0x4FE85D`（current_exception）、`0x4FE813`/`0x4FE976`（TaskCollection）；`0x485620`（MFSession 构造）、`0x485681`（TaskCollection）；`0x50DF1E`（CreateOversubscriber）；`0x50DEFE` | 正常 LOGO.MPG/TITLE/ADV；无 WMV/MP4 | 期望 0（正常 MPG 不建 MFSession/PPL）；`sub_487A80` 的 `this[271]=0` | 若 >0 → 命中 WMV/MP4 条件路径，按不支持处理/登记 |
| gate 命中 | 被 gate 的 `_CurrentException`/`_RethrowException` 入口（如 `0x50C912`/`0x50C4D0`）或 `std::current_exception`/`0x4FE7D1` | 条件路径触发或故障注入（非产品语义改动） | N 模式下应响亮 terminate（不是返回空 exception_ptr） | 需能区分“gate 命中”与“未到达” |
| `FindHandler` bad_exception 比较 | `0x4F05F8`；`0x4EFF5E`（CallUnexpected） | 正常启动；再故意触发业务 C++ 异常（如 L2D 模型缺失 → `Command_ShowMessage_Exception`） | 期望 0（544 个 FuncInfo `pESTypeList=0`） | 若命中 → 回核异常规格 |
| `_Get_deleter` | `0x50C5FD` | 正常启动/运行 | 期望 0（无 `get_deleter` 调用） | 若命中 → 查 guest 调用 |
| `what()` | 无直接 call；可对 guest `std::exception`/派生对象的 vtable `+4` 做虚拟调用探针 | 异常路径若 catch 后调用 `what()` | 不应出现宿主 `what()` 字符串；guest 消息保持不变 | 虚拟调用未完全排除；本项只做是否被调用/字符串来源核对 |
| `type_info::name()` | 无符号/无调用；宿主侧符号扫描 | 构建/运行 | 期望不存在 | 若出现 → 需新接口 |
| 宿主 RTTI 泄漏 | 生成物/运行时符号/对象扫描 | 构建期（两端） | 无 `__RTtypeid`/`__RTDynamicCast`/`_ZTI`/`typeinfo for` 等 | 12 提供工具；禁用宿主 RTTI |
| RTTI 失败注入（完整集） | `0x4EE4A3`（bad_typeid 构造）/`0x4EE4DB`（non_rtti）/`0x4EE8A3`（bad_cast）/AV handler `0x4EE503`/`0x4EE8CA` | 夹具/故障注入：null `typeid`、非 RTTI 对象、错误 dynamic_cast、AV | 完整集：guest 异常类型/消息正确、可被对应 catch 接住；Stage 0：terminate | 不在正常存档路径改语义；探针/夹具归 12 |

**已知路径**：启动→LOGO.MPG→TITLE（Live2D）→ADV（已知存档）；退出（`Command_Exit_Exception` 的 Stage 0 S0-6A/B 由 06 定，08 只保证 exception_ptr 退出析构不被破坏）。**不**用“画面看起来对”替代探针；Live2D 渲染成功是辅助证据，探针命中是主证据。

### 6.4 两端验证

- 同一 guest EA 探针在 **win x64** 与 **macOS arm64** 各跑一次；宿主实现不同（MSVC/Itanium、shim、线程）但 guest 期望相同。
- 宿主 RTTI 隔离的构建期符号检查两端都做；`12 B7` 已定默认关闭（`-fno-rtti`/`/GR-`），08 要求 + 符号检查。
- `EncodePointer`/`DecodePointer` 的 shim 两端都要验证：启动 exception_ptr 成功即间接验证（`EncodePointer`/`DecodePointer` 回环）；失败则为启动问题。
- 若某端缺电影/D3D shim 资源，该项标为该端未验，不用另一端结果替代（`[rtti-exception §5.6]`）。
- 本轮未做实际两端运行；已核实验只在 06/07 的范围（`[05 §6.2]`）；08 的宿主演化实验见 §8.3。

### 6.5 仍需运行期/实验确认

1. Live2D `0x4C87EF`/`0x4C87FD`/`0x4C8815` 的**直接命中**（启动/ADV）——本轮只有静态可达+既有渲染记录（`[rtti-exception §5.6]`）。
2. 启动/退出 exception_ptr 站点的运行期命中与 atexit 顺序。
3. 条件路径 gate 在故障注入下的行为（不改变产品语义）。
4. `what()` 的虚拟调用是否实际发生；`type_info::name()` 是否在 AGERC 出现。
5. 两端生成物无宿主 RTTI 符号；`-fno-rtti` 下宿主 C++ EH 正常展开。
6. R 路线（若选）的异常对象存储/寿命与消息/ThrowInfo 对齐；MI/虚基样本（当前无）。

---

## 7. 复用评估

### 7.1 现有代码/文档盘点

- `apps/emulator-lift/src/core/seh.h` / `seh.cpp`：只实现 guest 侧 `RaiseException`/`RtlUnwind` 两个 OS 原语；**头注明言“宿主不解析 FuncInfo / RTTI / TryBlockMap / HandlerType / catch 对象拷贝 / `__finally`”**，且把 RTTI 列为明确不做（`seh.h` 头注、`seh.cpp` 头注）。**没有** RTTI/`exception_ptr`/catch 类型匹配实现；`rg` 全仓 `apps/` 未发现 `___RTtypeid`/`TypeDescriptor`/`__ExceptionPtr` 实现。
- `apps/emulator-lift/src/win32-shim/kernel32_error_tls.cpp`：`EncodePointer`/`DecodePointer` 以 `shimIdentity` 注册（恒等，带偏差注释）；`FlsAlloc` 回调被丢弃（已知偏差）。**可复用素材**：`EncodePointer`/`DecodePointer` 的恒等实现（但 FLS 丢弃不作为新方案前提）。
- `apps/emulator-lift/src/win32-shim/*`：shim 框架/参数读取/`EncodePointer` 的注册方式可复用；`SetUnhandledExceptionFilter` 等属 07/10，不属本模块。
- `docs/03-emulator/aot-function-abi-design.md`：旧 AOT 的 SEH/RTTI 立场是“宿主不解析 RTTI/FuncInfo”；**不是新需求前提**。其 `@seh_probe`/`0x513B90`/`retn` 等教训归 02/06，不属 08。
- `docs/03-emulator/platform-effort.md` §3.8：旧“Live2D 两套实现谁在跑”待核；`[rtti-exception §5.2]` 已更正为 `Live2DModelD3D` + `DDTexture`/`DDTextureContext` 配对，RTTI 就在实际 D3D 路径。不作为本模块前提。
- 原型 `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh`：`type_matches` 直接读 guest TypeDescriptor 名字（不用宿主 RTTI）——**思想可参考**；但其 `make_type_descriptor` 硬编码名字、`materialize_catch` 仅 memcpy、无 CTA/copyFunction/`exception_ptr`/SEH4；**不能作为实现或需求来源**。原型里“`std::exception_ptr`/`current_exception` 未做”是未覆盖，不能据此认为可忽略（本轮已核启动/退出无条件需要）。
- `.tmp/redesign-verify/rtti-exception/` 的分析脚本（`scan_refs.py`/`dis_ea.py`/`eh-scan.py` 等）：**只作复核参考**，不是生产解析器；生产 manifest 解析器需重写（带 PE 解码、折叠体、诊断、版本）。
- `docs/03-emulator/v13` 旧日志里出现 RTTI 名字只说明生成日志，不作语义证据。

### 7.2 可复用/复制/改造候选（按新方案重新论证）

| 候选 | 复用？ | 论证/改造点 |
|---|---|---|
| `kernel32_error_tls.cpp` 的 `EncodePointer`/`DecodePointer` 恒等 shim | **可复制为素材** | 新方案要求 guest 可见 Win32 接口由 shim 实现、不透传；恒等是进程内稳定双射，满足 `__ExceptionPtr` 的编码/解码回环；`__ExceptionPtr` 只解自己编码的值。**A27**：值是不透明 32 位，可为数据（`ThrowInfo`）或函数（`GetProcAddress`）；只有函数值进 02 表，`__ExceptionPtr` 解码结果是数据地址；若 10 选择随机双射，必须保证编解码一致与启动可用。**不继承**其“FLS 回调丢弃” |
| shim 框架/参数读取/注册模式 | 可复用（10 主导） | 08 只依赖 `EncodePointer`/`DecodePointer`（和条件支持时的 `RaiseException`）；接口按 10 的 shim 架构 |
| 06 的异常对象/ThrowInfo/CTA 模型 | 复用（06 主导） | 08 只消费 `type_match` 所需字段/异常类型 TI；不重建 CTA 模型；`__ExceptionPtr` 是独立 guest 对象（A23），不复用 06 的 thrown-object |
| 07 的 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)` | 引用（07 主导） | 08 只引用 `GuestExceptionView` 类型（A1/A2）；不定义 `ForeignRecord`/`FaultInfo` |
| 03 的翻译/04 访存/05 栈/TLS | 复用（各自模块） | 08 不重复实现；只加 manifest/helper/gate |
| `tools/disasm*` 与 `.tmp` 脚本 | 仅复核 | 不成为运行期依赖 |
| 原型 `type_matches`（读 guest 名字） | 仅思路 | 不复制代码；按 §3.2 完整谓词重写 |

### 7.3 必须重写（不是“改造旧实现”）

- RTTI 数据/操作识别与 manifest 解析器（旧仓无 RTTI 实现；`.tmp` 脚本是一次性）。
- 类型名/`type_match` helper（旧仓无；原型只有不完整名字比较）；**`type_match` 是 `___TypeMatch` 的 canonical（11 R(08)），不是旧 AOT 的翻译函数**。
- R 路线 helper（若用；旧仓无；原型/旧 AOT 无）。
- exception_ptr 的 gate/条件路径接口（旧仓无；旧 AOT 把 `exception_ptr` 视为 CRT 内 guest 代码但无新 host EH 接口）。
- 与 06/07/11 的接口胶水（`type_match`、gate、异常 TI/构造器解析）。

### 7.4 不继承的旧假设（硬清单）

| 旧假设 | 新设计 |
|---|---|
| 宿主不解析 FuncInfo/RTTI/TryBlockMap/HandlerType（`seh.h` 头注） | 构建期解析 RTTI/异常元数据做清单/路由；运行期正常 RTTI 运行时按 T 路线翻译；`___TypeMatch` 固定 08 helper R(08)；类型匹配读 guest 数据；不用宿主 RTTI |
| RTTI 只在 Concurrency 条件路径、可不支持（审计/旧评估） | Live2D 正常路径需要；T 路线支持；条件路径（Concurrency）另外 gate |
| `std::exception_ptr`/`current_exception` 只见定义、可忽略 | 启动/退出无条件执行 `_InitBadAllocException`；保留 guest 对象模型；条件 current/rethrow gate |
| `exception_ptr` 启动会读 PTD/需要 current_exception | 启动/退出不读 PTD、不调 current_exception（事实）；PTD 字段只在条件路径/支持时相关 |
| `type_info::name()` 是标准可观察行为 | AGE 镜像无该符号/调用；不实现、不引入宿主 `name()` |
| `what()` 只有定义/直接调用少 → 可替换为宿主 | 保留 guest 对象/vtable/消息；不替换为宿主 `what()` |
| 宿主 `type_info`/宿主 catch 类型匹配可代表 guest 类型 | 绝不；用 guest TypeDescriptor 名字 + `___TypeMatch` 语义 |
| `type_info::operator==` 可当通用 catch 匹配 | 不；它比较 +9，通用匹配用 `___TypeMatch` 语义/`type_match`（+8 + 约束） |
| `___TypeMatch` 可翻译为 guest T 并与 helper 双实现 | 不；11 R(08)/08 helper canonical（A6）；默认不生成 guest T，若保留必须逐位等价并由夹具锁定 |
| `___RTtypeid`/`___RTDynamicCast` 失败只影响 Concurrency/可丢弃 | 正常 Live2D 成功路径必须支持；失败路径在 Stage 0 terminate、完整集按 guest 异常 |
| RTTI 数据/`??_R0` 是运行期操作/可当函数入口 | 是数据；只有 typeid/dynamic_cast/匹配调用是操作；TypeDescriptor/ThrowInfo/CTA/CT/COL 不是函数入口，vtable 扫描不依赖 RTTI 类型（review-b M19） |
| PTD 由 07/05 提供存储/由 08 读写异常字段 | PTD 是 guest 对象，归 11/guest CRT（A9）；05 给 `eh_state*`/`fault_state*` 槽；06/07 经 11 accessor；08 不读写 PTD |
| 启动 exception_ptr 保留/stub 各模块各自裁决 | 唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep，08/11 来源，A13）；06/01/12 派生 |
| `__ExceptionPtr` 可与 06 的 thrown-object/`ExceptionState` 共用 owner | 独立 guest 对象（A23）；06 不替它释放；hooks 仅 G/H 或显式 host exception_ptr |
| 旧 AOT 的 SEH 状态机/`RtlUnwind`/入口派发表/VEH 只诊断 | 不继承；06/07 的新模型；08 不依赖 |
| 旧 prototype 的 `materialize_catch` memcpy / `make_type_descriptor` 硬编码名 | 不作为实现；CTA copy/完整名字谓词按 06/08 接口 |
| `EncodePointer`/`DecodePointer` 可透传宿主/恒等无碍 | 必须 shim、不透传；A27：32 位不透明值，可为数据/函数，只有函数值进 02 表；`__ExceptionPtr` 解码是数据地址；恒等可作为候选但需按新方案论证（10 定），且与 `_atexit` sentinel 的语义由 10/11 对齐 |
| 启用宿主 RTTI 无碍 | 必须隔离；12 B7 默认关闭；08 要求 + 构建期符号检查（`HostRttiLeaked`） |
| RTTI/exception_ptr 的 guest 数据可重建或宿主持有 | **保留原文**、guest 堆对象、guest 指针；不把宿主对象写进 guest 内存 |

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 风险表

| 风险 | 影响 | 缓解/需实验 |
|---|---|---|
| Live2D RTTI 运行期直接命中未观测（只有静态可达/渲染记录） | 若实际不走该路径或类型不符，验证口径错 | 两端探针（§6.3）；不按 EA 特判；先确认模型加载与 draw 可见标志 |
| Concurrency/PPL/WMV/MP4 条件路径不覆盖 | 若未来出现 WMV/MP4，`current_exception`/`CreateOversubscriber` 行为未支持 | 05/10 gate + 08 gate；文档登记；后续 G/H 方案 |
| `what()` 虚拟调用未完全排除 | 若替换异常对象/宿主 `what()`，guest 可见字符串会错 | 保留 guest 对象/vtable；不做宿主替换；探针核对 |
| `type_info` 名字/布局仅 AGE 已核；AGERC/后续模块未知 | 跨模块名字/布局/命名差异 | 运行时按 guest 名字比较（无表依赖）；AGERC 后续复核；不把 AGE 计数外推 |
| 跨模块 RTTI/绝对指针/固定基址 | 若基址冲突/归一化错，COL/TD/vtable 指针失效 | A4：AGE `0x400000`/AGERC `0x10000000` 固定基址、不重定位、冲突 abort；运行时读 guest 地址；不写宿主指针；重定位是未来独立设计 |
| `exception_ptr` 跨线程 | 若将来支持 PPL，guest shared_ptr 线程安全/生命周期 | 默认 N；对象在 guest 堆；guest 语义；需要时实验 |
| PTD 字段 | host throw 不自动写 guest PTD；若 guest 读者仍存在会看到旧/空值 | A9：PTD 归 11/guest CRT；05 提供 `eh_state*`/`fault_state*` 槽；06/07 经 11 accessor；默认 N 下 08 不碰；若 G/H 需全面同步；`__uncaught_exception` 等读者由 11/06 清点 |
| 是否支持 `std::current_exception` | 影响范围/成本；若默认不 gate 会静默返回空 | 默认 N + gate；G/H 选项；05/10 PPL 边界；不伪装支持；A32 默认 06 不提供 `raise_cxx_from_record` |
| RTTI 函数 T/R 路由（11） | T 依赖 SEH4 处理；R 引入 AV 差异/对象寿命成本 | `___TypeMatch` 已定 R(08)/08 helper canonical（A6）；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认、08 可 R（11 定）；R 规范已给 |
| host 编译器 RTTI 泄漏 | guest 可见语义被宿主类型污染；两端不一致 | 12 B7 默认关闭宿主 RTTI；08 要求 + 构建期符号检查（`HostRttiLeaked`）；生成代码审计 |
| A1/A2 记录/搜索模型漂移 | 若 08 继续用 `ForeignRecord`/另定义 fault 记录，实现会多套互不兼容 | 只引用 07 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`；06 生成 descriptor/`throw_selected`；08 不实现搜索/记录 |
| `EncodePointer` 值被当函数指针（A27） | 把 `ThrowInfo` 编码值当入口 → 表 miss/abort | 仅函数值进 02 表；`__ExceptionPtr` Decode 是数据地址；08/02/10 边界明确 |
| `raise_cxx_from_record` 悬空（A32） | 07/08/11 依赖未定义入口 | 06 定义/默认 N 不提供；07/08/11 显式 gate；G/H 才引用同一入口 |
| 抛对象寿命（T 路线 RTTI 失败时的栈对象；host unwind） | 若 host 展开先破坏抛对象，catch 复制读错 | 06 的异常对象模型统一解决（copy/pin）；08 不特判；实验 |
| `___TypeMatch`/`operator==` 语义混用 | catch 匹配错/漏（+9 vs +8、约束位） | 08 提供完整谓词 canonical（A6）；`td_equal` 仅 `operator==`/规格；单元/真值表；06 接口明确 |
| 启动 exception_ptr Stub 选错 | `_BadAllocException`/`new` 失败语义变化 | 唯一 `StartupExceptionPtrRoute`（默认 Keep，A13）；Stub 需等价证明；01/06/12 从 route 派生 |
| R 路线异常构造器/TI/消息解析缺失 | 失败行为错/宿主字符串 | 构建期解析/abort；不用宿主字面量 |
| 旧实现的错误复用 | 以旧假设为准导致遗漏 | §7.4 清单；不把旧 `seh.*`/旧评估当前提 |
| 两端差异/资源缺失 | 一端未验被另一端结果掩盖 | 两端各自探针；缺资源标未验；12 统筹 |

### 8.2 未决事项（给选项/建议，不替父级裁决）

1. **RTTI 运行时 T vs R（A6 后）**：`___TypeMatch` 已定 **R(08)/08 helper canonical**（不双实现）；`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 建议 T（翻译，11-D7）；若 11 因 CRT 替换必须 R，则必须登记 AV/filter 差异与对象寿命；成本另计（§8.4）。
2. **`current_exception` / PPL 是否支持**：建议首版 N（gate），已核正常 MPG 不进入；G/H 的重抛引用 06 `raise_cxx_from_record`（默认 N 06 不提供，A32）；若产品要求 WMV/MP4，再按 G/H 与 05/06/07/11 一起做（4–8 人日 `[估]`+依赖）。
3. **`StartupExceptionPtrRoute`（A13）**：唯一 route，建议默认 Keep；Stub 仅在 08/11 证明等价并登记 `_BadAllocException`/new 失败差异时；06 的 Stage0Disposition/01 的 `has_init_bad_alloc_exception`/12 的标记从它派生，不再各自裁决。
4. **PTD 异常字段同步范围（A9）**：PTD 归 11/guest CRT；默认 N 下 08 不需要；若 11 保留 `__uncaught_exception`/`_CurrentException` 等 guest 读者，06 经 11 accessor 同步/或 11 替换；08 只承担 G/H 的 current_exception 语义，不直接读写 PTD。
5. **宿主 RTTI 编译开关**：**12 B7 已定默认关闭**（`/GR-`/`-fno-rtti`）；08 要求关闭 + 符号检查；工具链开启仅显式例外且仍须无泄漏检查（不再是待决）。
6. **`type_match` 夹具/等价**：`type_match` canonical 已定，06 只调它（A6）；剩余是夹具/真值表与（如保留 guest T 版本的）逐位等价验证，默认不生成 guest T。
7. **`guest_record` owner / `raise_cxx_from_record`（G/H 时）**：06 拥有 `ExceptionState`/定义 `raise_cxx_from_record`，04 分配 record；08 只消费；默认 N 06 不提供、07/08/11 显式 gate；需要 06/04/07 确认最终签名/所有权。
8. **`EncodePointer`/`DecodePointer` 语义（A27）**：32 位不透明值（数据/函数）；只有函数值进 02 表；`__ExceptionPtr` 的 Decode 是数据地址；建议进程内稳定双射（恒等满足本镜像回环）；10 定，与 `_atexit` sentinel（02/11）对齐。
9. **AGERC/跨模块 RTTI**：本轮延后；A4 固定基址（`0x10000000`）不重定位；运行时按名字比较/guest 数据读取已支持已加载模块；若 AGERC 有独立 RTTI 运行时/异常元数据，后续按同一模块表/翻译/替换接口处理。
10. **`type_info::name()` 未来出现**：需新增接口（guest 名字原文），不能在 host 用 `std::type_info::name()`；当前不实现。

### 8.3 需要实验/验证项（不使用 oracle）

1. **Live2D 探针**：两端各跑启动→TITLE/ADV，确认 `0x4C87B0`/`0x4C87EF`/`0x4C87FD`/`0x4C8815` 命中；确认 `DDTexture` 在 draw 列表；若依赖 Live2D 设置项，记录配置前提。
2. **启动/退出 exception_ptr 探针**：确认 Keep 路径的 XCU/atexit 站点命中；若 Stub/替换则确认替代物。
3. **gate 行为**：故障注入（或受限 WMV/MP4 场景）触发 current/rethrow，确认响亮 terminate，不返回空 exception_ptr；不改变产品默认语义。
4. **两端构建**：12 B7 的 `/GR-`/`-fno-rtti` 下生成物无宿主 RTTI；宿主 C++ EH/SEH4（06）仍正常展开；`EncodePointer` shim 可用。
5. **R 路线（若选）**：null/TD 缺失/AV/dynamic_cast 失败/`isReference=0` 的异常类型/消息/ThrowInfo 与 guest 一致；异常对象寿命；MI/虚基样本（当前无，若实现按代码/实验）。
6. **`what()`**：异常路径中是否有虚拟调用；若有，字符串来源是 guest 数据。
7. **AGERC**：模块加载后的 RTTI/类型匹配（A4 固定基址、不重定位；后续）。
8. **`type_match` 夹具**：`type_match` canonical 与已核 guest `___TypeMatch` 真值表（+8、CT/HT/TI 约束位）逐位一致；若保留 guest T 版本则再锁等价（默认不需要，A6）。

### 8.4 工作量切片（`[估]`，本模块增量；单人；含两端自测；不含 01/03/04/05/06/07/10/11/12 的依赖工作）

| 切片 | 内容 | 人日 [估] |
|---|---|---:|
| 08-1 识别/清单 | RTTI 数据识别/校验、运行时操作/入口识别、exception_ptr 站点/gate 清单、manifest/诊断（构建期） | 2–4 |
| 08-2 类型匹配 helper | `td_name`/`td_equal`/`type_match`（canonical）+ 与 06 接口 + 语义真值表/夹具 | 1–3 |
| 08-3 Stage 0 集成/验证 | Live2D 成功路径探针、失败/AV terminate、启动 exception_ptr Keep（`StartupExceptionPtrRoute`）、gate、两端 | 1–3 |
| 08-4 完整集集成验证（与 06/07） | RTTI 失败异常/catch 集成、`GuestExceptionView`/`guest_dispatch_search(view)`/AV filter 接口验证、`type_match` 端到端、exception_ptr 启动/退出接口；**只做集成验证，不实现 06/07 的 EH/SEH4/fault/对象模型** | 2–4 |
| 08-5 启动/退出/依赖验证 | 启动/退出对象模型（`_InitBadAllocException`/atexit）**行为验证**、`EncodePointer`/`DecodePointer` shim 依赖核对、`_CallCopyCtor`/CTA 依赖核对；**不实现 06/07 的对象 copy/dtor** | 0.5–1.5 |
| 08-6 宿主 RTTI 隔离/构建检查 | 两端编译开关/符号扫描/manifest 检查 | 0.5–1.5 |
| 08-7 两端已知路径验证/文档 | 存档已知路径、探针记录、偏差/未决登记 | 1–2 |
| **默认合计（T 路线、N、Keep）** | | **约 8–19** |
| 08-R（可选） | R 路线 helper（typeid/dynamic_cast/失败对象/存储接口）+ 实验 | 5–9 |
| 08-C（可选） | `current_exception`/rethrow 支持（G 或 H）+ PTD/record/重抛 + 依赖（05/06/07） | 4–8（+ 依赖） |

- 这些是 `[估]`，不是承诺；**不含** 06 的 EH/SEH4（50–90）、07 的 fault/translator（40–71）、11 的 CRT 替换、03/02/05/04/12 的工作。
- **M18 边界（显式扣除）**：06 的 `exception_ptr`/SEH4/异常对象实现与 07 的 `FaultRecord`/`GuestExceptionView`/fault/translator 实现**不计入本表**；08-4/08-5 只做**集成/验证**（不重复实现这些语义），不能把本表与 06/07 的预算相加当成两份工作；08 不承担 10 W12 的 shim 侧接口与 12 T8 runner/记录模板（10/12 边界）；12 出探针 harness/注册，08 只出判据/向量/EA 清单（08-2/08-7 与 12 T6 的边界）。
- 默认合计较小，是因为主方案复用了 03/06 的翻译/EH/SEH4；若 11 选择 R 路线或支持 current_exception，则增量按 08-R/08-C 另计；08-C 的 06/07/05 依赖不计入本表。
- 与 `summary §7`/`cost-eh` 的关系：那两份估算不含 RTTI 实现本身（`cost-eh` §0），本表是 08 自身的增量口径；不要把本表加进 06/07 的“完整 EH”预算当作替代。

### 8.5 本模块完成判据（建议）

- `RttiModuleManifest` 能在构建期生成并通过 §6.2 的静态检查；不把 RTTI 数据当函数入口。
- Stage 0：Live2D 正常路径的 RTTI 成功（探针）；失败/AV terminate；启动/退出 exception_ptr（Keep）；gate 响亮；两端。
- 完整集：06 的 catch 匹配只用 `type_match`（canonical）且与已核 guest `___TypeMatch` 真值表一致（若保留 guest T 版本则逐位等价，默认不需要）；RTTI 失败异常/catch、`exception_ptr` 启动/退出成功；无宿主 RTTI 泄漏；两端；无静默降级。
- R 路线/current_exception 只有在被选中时按其专项判据；未被选中时 N/Keep/T 的差异有显式登记；`StartupExceptionPtrRoute`/`___TypeMatch` R(08)/PTD 归属（A9/A13/A6）不得在本文件内另立第二套。

## 9. 2026-12-17 复核修订

> 依据：`RESOLUTIONS.md`（A1–A32、B、C）、`review-a.md`、`review-b.md`。只修订本文件；未改代码/其它文档。本节列出处理项、裁决与仍待确认项。

### 9.1 已处理（A 裁决）

| 条目 | 本文件处理（位置） |
|---|---|
| **A1/A2**（搜索先于展开；唯一记录） | §1.2/§3.7/§3.8/§3.9/§4.5/§4.6/§5.2/§8.1 全部改用 07 的 **`FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`**；删除 08 对 `ForeignRecord`/`FaultInfo` 的引用；明确 06 生成 `GuestFrameDesc`/`GuestFrameNode`、提供 `call_filter`/`throw_selected`；08 不实现搜索/记录；Stage 0 用 07 `terminate_guest_fault`（A2） |
| **A17 / final-check（`__XcptFilter`）** | §1.2/§4.5：`__XcptFilter` 的唯一 owner 为 **11 T(full) + 09 码表 + 06 调用/消费**；07 只提供 `FaultRecord`/`GuestExceptionView`；08 只消费、不实现；删除“07/09 实现/归属”旧表述 |
| **final-check（01·11 stale）** | §4.5/§4.6/§9：01 §4.1 已补 08 行（已对齐）；11 已修订，§4.5 的 11 待确认只保留 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 的最终 T/R 选择；08 不再列“01 需补/11 待补” |
| **B3 命名清理（本次）** | §1.2/§3.1/§3.3.2/§3.8/§4.5/§4.6/§5.3/§5.4/§7.2/§8.4：07 的公共搜索名统一为 **`guest_dispatch_search(view)`**；08 仅引用公共名，不实现搜索、不定义别名 |
| **A4 / review-a H3** | §1.3/§2.2/§3.10/§4.5/§4.6/§8.1：AGE `0x400000`/AGERC `0x10000000` **固定基址，本版不重定位，冲突 abort**；删除“`.reloc` 由 01 处理/可重定位”措辞；重定位列为未来独立设计 |
| **A6 / review-a H6、M10 / review-b H3** | §0/§1.1/§1.3/§2.3/§2.4/§3.1/§3.2.2/§3.3.1/§3.3.2/§3.3.3/§3.4/§4.2/§4.3/§4.5/§4.6/§5.4/§6.2/§6.4/§8.2/§8.5：**`___TypeMatch` = 11 R(08)/08 `type_match` helper canonical**，默认不生成 guest T；06 的 catch 匹配只调 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`；`td_equal` 只用于 `type_info::operator==`/异常规格；若保留 guest T 版本必须逐位等价并由夹具锁定（默认不需要）；§3.3.1 的 T 列表移除 `___TypeMatch` |
| **review-a-post P2（type_match 实参）** | §2.4/§3.2.1/§3.2.2/§3.7/§4.2/§4.3/§4.5/§4.6：固定原型 **`type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea)`**；第一参是 **HandlerType* 的 guest EA**（`adjectives@+0`/`pType@+4`/`dispCatchObj@+8`/`addressOfHandler@+0xC`），**不是 TypeDescriptor*/`handler.pType`**；§4.2 增加 `RttiTypeMatchArgs`；06 传 `handler.handler_type_ea`，不再传 `handler.pType`；不默认提供 `(pType, adjectives)` 重载（若 06 无法保留 HT EA 须另立显式重载并同步夹具） |
| **A9 / review-a H10（影响 08）** | §3.7/§3.9/§4.4/§4.5/§4.6/§5.4/§8.1/§8.2：PTD 是 guest 对象、**归 11/guest CRT**（owner/分配/释放/FLS/accessor）；05 只给 `eh_state*`/`fault_state*` 槽（06 `EhThreadState`/07 `ThreadExceptionState`）；06/07 的 PTD 字段经 11 accessor；**08 不自行读写 PTD**（G/H 也不直接访问字段） |
| **A13 / review-a M9** | §0/§1.3/§2.1/§3.1/§3.5.2/§3.5.3/§4.2/§4.5/§4.6/§5.4/§8.2/§8.5：唯一 **`StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep）** 由 08/11 给出；06 `Stage0Disposition`、01 `has_init_bad_alloc_exception`、12 标记全部派生；删除 manifest 的重复 `startup_exception_ptr_keep`/`startup_stub` bool |
| **A23 / review-b M3** | §0/§3.5.1/§3.5.2/§3.5.3/§3.7/§3.6/§4.5/§4.6/§5.3/§8.1：`__ExceptionPtr` 是独立 guest 对象（`CT.copyFunction` 复制/guest dtor/`_free`），与 06 thrown-object/`ExceptionState` 不同；**06 不得替它释放**；`on_exception_copy`/`on_exception_release` 仅 G/H 或显式 host exception_ptr，默认 N 不导出/不调用；启动 Keep 不变 |
| **A27 / review-b M9、N16** | §3.5.1/§3.7/§3.10/§4.1/§4.3/§4.5/§4.6/§7.2/§7.4/§8.1：`EncodePointer`/`DecodePointer` 是 **32 位不透明值**，可为数据（`ThrowInfo`）或函数（`GetProcAddress`）；只有函数值进 02 表；`__ExceptionPtr` 的 Decode 是 guest 数据地址，不得被 02 解析为函数/入口 |
| **A32 / review-b M22** | §0/§3.6/§3.7/§3.8/§4.3/§4.5/§4.6/§5.2/§5.4/§8.1/§8.2：G/H 重抛统一引用 06 的 **`eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view)`**（06 定义/所有权）；**默认 N 下 06 不提供**；07/08/11 显式 gate/响亮失败，不留“若提供”悬空 |
| **review-b M18** | §8.4 更新切片：08-4/08-5 标明是**集成/验证**，不重复实现 06/07 的 `exception_ptr`/SEH4/异常对象/fault；显式扣除 06/07 预算；12 出 harness/注册、08 出判据/向量/EA；10 W12/12 T8 边界不在 08 |
| **review-b M19 / review-a M19** | §2.2/§3.10/§4.5/§4.6/§6.2：RTTI 数据（TD/`??_R0`/`??_R4`/ThrowInfo/CTA/CT/COL）不是函数入口；vtable 扫描不依赖 RTTI 类型；02 给函数根/ABI；03 不发射宿主 `typeid`/`dynamic_cast`；`push imm` 类型实参只是 `g32`；host RTTI 关闭+符号检查；`___TypeMatch` R(08) 不双实现 |
| **review-a H7 / review-b N5** | §1.2/§3.8/§4.5/§4.6：统一为 07 的 `FaultRecord`/`GuestExceptionView`；08 不定义 `ForeignRecord`/`FaultInfo` |
| **review-b H6 / S17 / S19** | §3.8 引用改为 07 §2.3.3/§4.6（删除 06 §3.7、07 §2.6 的错误/旧引用）并按 A1/A2 改写搜索模型；§3.10/§4.5/§4.6 标记 **12 B7 已定关闭 host RTTI**；**01 §4.1 已补 08 行（已对齐）**；保留 manifest/固定基址需求 |
| **review-a M15-②（08 侧）** | **01 §4.1 已补 08 行（`StartupExceptionPtrRoute`/`StartupTableManifest`/`init_bad_alloc_site`/`ModuleScope`；已对齐），不再待补**；08 保留 manifest/固定基址接口需求 |

### 9.2 仍 `待确认`（本文件内）

1. `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 的 **T vs R**：T 默认（11-D7/08 建议），R 为可选；`___TypeMatch` 已固定 R(08)（A6）。
2. G/H 的最终接口：06 `raise_cxx_from_record` 的签名/返回值/所有权与默认 N gate 形态（A32）；`on_exception_copy`/`on_exception_release` 的形状（A23）；`guest_record` 的 owner/分配（06/04，A9/A32）。
3. `current_exception`/PPL 是否纳入：默认 N（gate）；G/H 的成本与排期仍待父级；默认 MPG 不进入。
4. 抛对象寿命（T 路线 RTTI 失败时栈对象 vs host unwind）：由 06 的异常对象模型统一，08 不特判。
5. `12` 对 `RttiModuleManifest`/`ExceptionPtrSiteTable` 的消费（H6/S17 的 12 侧）、以及 12 的 host RTTI 符号检查集成；08 已提供接口/要求（**01 §4.1 的 08 行已对齐，不再列待补**）。
6. AGERC/动态模块 RTTI：本轮延后（A4 固定基址；运行时按名字比较/guest 读取）；后续模块表/翻译/替换接口。
7. `type_info::name()` 未来出现/`what()` 虚拟调用：当前不实现/保留 guest；需新接口时另立。

### 9.3 未处理项

- 未改 `RESOLUTIONS.md`、`review-a/b.md`、其它模块文档、代码、构建/测试/提交。
- 未把 `12` 的 stale 占位（H6）作为 08 的文件改动；08 只给出接口与要求，12 由 owner 修订。
- 未实现任何 RTTI/exception_ptr 代码；本文仍是设计。

---

### 附：本文直接复核/引用的关键 EA（便于横向复核）

| EA | 对象 | 说明 |
|---|---|---|
| `0x4EE490` / `0x4EE7A5` | `___RTtypeid` / `___RTDynamicCast` | 折叠；本文按 PE 字节复核失败路径/filter/handler/语义 |
| `0x4E6FE7` | `type_info::operator==` | +9 字符串比较 |
| `0x4EFC8A` | `___TypeMatch` | (HT,CT,TI)；+8 比较 + CT/HT/TI 约束 |
| `0x4EE4EF`/`0x4EE503`、`0x4EE8B6`/`0x4EE8CA` | RTTI 函数的 AV filter/handler | handler 构造 `__non_rtti_object`（消息 `0x530298`） |
| `0x4C87EF`/`0x4C87FD`/`0x4C8815` | Live2D draw 的三处 RTTI 调用 | 正常路径 |
| `0x4C87B0` | `DDTexture` vtable+0x14 | draw 方法 |
| `0x51C2A9`/`0x51D560` | exception_ptr 无条件启动初始化 | XCU 表项 |
| `0x50CBB1`/`0x50CA1F`/`0x50C332`/`0x50C2BA`/`0x51C423`/`0x50C46C`/`0x50C66C` | 启动/退出对象模型 | 见 §3.5 |
| `0x4FE7B9`/`0x4FE85D`/`0x4FE7D1`/`0x50C912`/`0x50C4D0` | current_exception/rethrow | 条件路径 |
| `0x50C979` | `operator new(0x54)` | `__ExceptionPtr` 大小/分配 |
| `0x4F05F8`/`0x50C5FD` | `type_info::operator==` 另两处 | 异常规格/get_deleter，非通用匹配 |
| `0x487A80`/`0x488DC0`/`0x485620`/`0x485681`/`0x50DEFE`/`0x50DF1E` | PPL/WMV/MP4 条件链 | 正常 MPG 不进入 |
| `0x530298`/`0x5302BC`/`0x5302E0`/`0x530304` | RTTI 失败消息字面量 | AV / 无 RTTI 数据 / null typeid / bad dynamic_cast |
| `0x54C90C`/`0x54C990`/`0x54C8FC`/`0x544044` | bad_typeid / bad_cast / non_rtti / bad_alloc ThrowInfo | 供 R 路线/06 匹配 |

> 复核命令（只读，2026-12-17）：PE 字节全 `.text` 扫描 `E8 rel32`；`.tmp/redesign-verify/rtti-exception/dis_ea.py` 解码；`.lst` 的 `dd` 定义计数；`rg`/符号提示仅作线索。生产解析器必须重写并以 PE 字节为准。
