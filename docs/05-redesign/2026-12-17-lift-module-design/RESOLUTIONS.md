# 设计复核冲突处理口径（父级裁决，2026-12-17）

> 依据：`review-a.md`（01–06）、`review-b.md`（07–12）与 `../2026-12-17-lift-verification/decisions.md`。
> 用途：各模块作者据此修订自己的设计文档。**本文件只冻结跨模块口径，不改写模块内部设计**。
> 未在本表列出的 review 条目：按 reviewer 的建议处理；若与本文冲突，以本文为准；仍无法决定时写进 `待确认` 并报告父级，⛔ 不静默裁决。
> 目标：让 12 份设计可以并行实现；不是实现、不是代码、不改归档/方案。

## A. 高优先级跨模块裁决

- **A1 异常搜索：搜索先于展开（06/07/08/10）**
  - 以 07 的模型为准：**先由 07 驱动描述符链搜索（从内到外评估 SEH4 filter / C++ frame foreign translator / `/EHa` catch-all），选中 handler 后再由 06 进入 host 展开**。
  - 06 负责生成/登记 `GuestFrameDesc`/`GuestFrameNode`（含 `foreign_eligible`、`call_filter`、`throw_selected`）；07 提供 `search(view)`、`GuestExceptionView`；06 提供 `throw_selected(handler_id, view)`。06 现有 `raise_foreign` 不再作为替代入口（删除或改为内部别名）。
  - 08 引用 07 的 `GuestExceptionView`（不是 06 `ForeignRecord`）；10 的异常边界引用同一模型。
  - 否决“仅靠 host unwinder 自然展开”的默认方案（它无法表达 filter `-1`/副作用、实现内层 SEH4 filter 优先级）。

- **A2 Fault 记录统一（04/06/07/08/10）**
  - **07 的 `FaultRecord` / `GuestExceptionView` 是运行时唯一记录**；04 的 `FaultInfo` 收敛为 `FaultRecord` 内的分类子结构（`FaultClass`/`FaultOrigin`/`Site` 等，由 `classifyHostFault` 填）。
  - 04 的 `FaultSink` 改为 `void(*)(const FaultRecord&)`（由 07 安装/转给 Stage0）；04 不构造 ER/CONTEXT/translator。
  - 删除/别名：06 自有 `FaultInfo`、`ForeignRecord`；06 的 Stage0 terminate 使用 07 的 `FaultRecord` 或 07 `terminate_guest_fault`；08/10 引用 07 类型。
  - 04 的 `FaultSink`/`FaultInfo` 字段仍保留分类信息；不要在 04 复制 ER/CONTEXT 字段。

- **A3 启动环境：FS/GS、TEB/PEB、段选择子（01/05/07）**
  - **05 不提供 guest FS/GS 基址**；只提供 `GuestThreadCtx`/guest TEB 数据对象 + arena 栈。主方案不使用 guest `fs`/`gs` 基址作为运行时机制；03/06 把 `fs:0` 作为已识别/改写形态（Stage0 丢弃，完整集走 06/07 的宿主描述符链）；若生成期发现其它 guest 段访问，响亮 abort。
  - **PEB 归 01**（启动环境创建/初始化）；05 在 `GuestThreadCtx` 中只保存 PEB handle。01 调 05 建主线程 ctx/TEB；05 不再声称创建 PEB。
  - **guest 段选择子常量归 01**（`GuestEnvProfile`/启动常量表，模型值；07 的 CONTEXT 消费）。05 不把 host GS 当 guest FS。
  - 07 引用 01 的段常量；01 删除“05 建 FS/GS 视图”；05 删除“PEB 由 05 建”。

- **A4 AGERC/模块基址：本版固定基址、不重定位（01/02/04/08/12）**
  - AGE 固定 `0x400000`；AGERC 固定 `0x10000000`；冲突即启动 abort；**本版不做运行期/构建期 `.reloc` 重定位**（AGERC 的 `.reloc`/DYNAMIC_BASE 事实保留，但重定位是未来独立设计）。
  - 清理 04 `§3.2/§3.9/§4.10`、02 `§3.4.1/§4.2`、08 `§1.3/§4.5` 的“可重定位/有 .reloc 才…”措辞；12 按固定基址 pin。01 的固定基址裁决保留。

- **A5 03 必须提供的机器事实（02/03/05/07）**
  - 03 增加 **`AbiFacts`**（按 02 §2.4.2 的清单：entry live-in、saved/restored、stack base model、stack arg reads、arg address-taken、normal returns、exit writes、tail targets、call sites、byval copy shape、frame local aliases、EH region、flags cross call 等）；`stack_base_model` 由 03 的帧分析 + 05 `FramePlan` 产生，`frame_unknown` 显式传出；02 消费 03 的 `AbiFacts`；05 的 `FramePlan` 作为输入。
  - 03 增加 **`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`**（按 07 §4.1/§4.5：`guest_instr_ea`、访问方向/大小、`state_fields` bitmask、`state_thunk_id`/host PC→guest EA 表），07 消费、05 提供栈界/派生 SP。完整集需要精确 CONTEXT；Stage0 可按模式不生成 state thunk，但类型/接口保留。
  - 02/05/07 对 03 的引用同步更新；03 的生成期 plan/接口要出现这些类型。

- **A6 catch 类型匹配：用 08 的 `type_match`（06/08/11）**
  - 06 的 CTA/catch 匹配必须调用 **`rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`**（TD+8 + CT properties/HT adjectives/TI attributes 约束）；`td_equal`（`type_info::operator==`，TD+9）仅用于 `FindHandler` 异常规格/其它 `operator==` 用途。06 §3.2.4/§3.8 必须更新。
  - `___TypeMatch` 的 route：**08 helper 为 canon**，11 标 **R(08)**（不再 T），直接调用也走该 helper；08 `§3.3.1` 的 T 列表需同步改为 R(08)/helper；若保留 guest T 版本，必须与 helper 逐位等价并由夹具锁定（默认不需要）。
  - 06 的 catch-all/HT/EHFlags 规则仍由 06 负责，不与 `type_match` 的 CT/TI 位测试混在一起。

- **A7 ABI 术语与 varargs（02/03/10/11/12）**
  - **02 拥有 canonical ABI 术语**：`GuestAbi`/`AbiId`/`GuestParam`/`ReturnDesc`/`CallSiteAbi`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`（以及 02 的 `VarargBlock`）；10 的 `AbiDesc` 改为 `GuestAbi`/`AbiId`，10 的 `GuestCall`/`CallResult`/`HostFnRef` 映射到 02 的 `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`（或明确 shim 适配别名）；11 的 `CrtAbi` 引用同一 `AbiId`；12 只生成头/校验。
  - **guest 自定义 varargs / guest T**：采用 **`g32 arg_area`**（指向 guest 32 位参数块，和 02 `GuestCallFrame.arg_area` 一致）；若需要长度，用第二个**显式标量** `u32 slot_count`。**禁止按值 host 结构体/`VarArgSpan` 冒充 guest 参数块，也不把 host `va_list` 当 guest `va_list`**；03 的 guest 变参函数调用和 T 的 CRT 变参仍按此物化。
  - **host-owned varargs 例外（10 shim / 11 R/F host 实现）**：`wsprintfA` 等由 10/11 自己实现的 host 入口**可以直接是 host C++ 变参函数**（`...`）。生成调用点把每个 guest 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 占两槽）；shim 用 host `va_list` 读 `u32` 槽，再按格式串重建；**不走 guest `arg_area`/guest `va_list`**。函数表标 `host-varargs`，不能套固定 `InvokerFn`；本版 `wsprintfA` 的 68 个可见点（61 direct + 7 IAT）都是静态 direct/IAT，可按 T1 直接调用。**`_sprintf_s`/`_printf` 已裁决为 T**（A35）：按 guest varargs/`g32 arg_area`/guest `va_list`，不使用 host-varargs；不再保留 R/F 待决。
  - 10 的 `VarArgSpan` 删除；12 生成头区分 guest-varargs 与 host-varargs 入口。
  - 03 的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 归 **03 的生成期 plan**（消费 02 的 ABI 事实），不再标为“02 提供”；02/03 的接口以 02 ABI 类型为输入。
  - **trap/fault API 统一归 07**：`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled` 是 07 的 API；03/09/11 的 `guest_trap`/`kTrap*`/`guest_terminate` 是生成期/helper 包装，映射到 07（或删除重复定义）；12 生成公共声明。

- **A8 句柄表与模块句柄（01/04/10）**
  - 04 增加 **`HandleRef acquire(handle)`/`release(HandleRef)`**（带代际校验，保证 close/use 竞态安全）；`HandleEntry` 至少带 `kind/payload/…`，10 的 `ShimObject::ObjectKind` 可作第二层。
  - `HandleKind`：保留内核对象种类；**增加 `Other`（或等价通用种类）+ 要求 payload 指向带 `ObjectKind` 的 10 对象**；10 的 Find/Window/Menu/RegistryKey 等用 `ObjectKind` 表示（若 04/10 选择显式枚举，需在 04/10 同步冻结，不能半途两套）。10 的 `§3.5` 改为消费 `HandleRef`。
  - **模块句柄不是 04 的 handle-table 条目**（删除/不再使用 `HandleKind::Module`）；guest 镜像 handle=base（EA），shim 模块 handle 用独立值域；01 的 `ShimHandleWindow` 不是 `reserveRegion`/页区，而是**值域保留**（04 提供 value-range reserve/validate，不提交页）；01/04/10 同步。
  - 04 的 `reserveRegion/commit/protect` 与 05 `StackRegion` 对齐（05 需要 base/guard_base/top/host_base；04 增加 `reserveStack` 或明确由 base+size+host 计算 guard，review-a M2）。

- **A9 PTD / per-thread 状态归属（01/05/06/07/11）**
  - **PTD 是 guest 对象，归 11/guest CRT**（0x214；分配/释放/FLS 回调由 11/guest CRT）；05 不分配/不写 PTD，只提供 `GuestThreadCtx`、arena 栈、TEB/TLS/FLS 值/回调。
  - 05 的 `GuestThreadCtx` 提供明确的 per-thread 槽：**`eh_state*`、`fault_state*`**（或 module_state 索引，但必须有稳定映射）；06 在其中放 `EhThreadState`，07 在其中放 `ThreadExceptionState`；05 负责初始化/退出 hooks。
  - 07 的 `ptd_ea` 通过 **11 的 accessor** 取得（不再写“07/05 提供 PTD”）；06/07 对 PTD 字段（`+0x80/+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 等）通过 11 的访问器读写；11 的 PTD owner 表是唯一来源。
  - 06 不再要求 05 建 PTD/EhThreadState 本体；05 不再声明 PTD 不是自己的同时给 06 槽位以外的东西。

- **A10 FLS 导出面（01/05/10/11/12）**
  - **默认 `GuestEnvProfile` 导出并真实实现 4 个 `Fls*`**（与目标平台/11 的 `__mtinit` 走 FLS、`_freefls` 释放 PTD 一致）；10 的 shim catalog 导出；05 提供每线程值/线程退出回调；01 启动答案确定；12 pin/验证 profile。
  - 若保留 XP/缺 FLS 的显式 profile 变体，必须单列：11 登记 `__mtinit` TLS fallback、`_freefls` 不执行、PTD 释放差异、验证矩阵；10 不得同时把“必须导出”和“XP absent”作为默认。01 的 L8 改为引用 profile 字段。

- **A11 合成 `guest_fn32`（01/02/04/10/12）**
  - **02 拥有函数表与合成 `guest_fn32` 的命名空间/确定性分配算法**（`alloc_synthetic_fn_value`/注册）；04/01 只提供**保留值域窗口**（不是页区）与不重叠校验；10 的 `ShimCatalog` 引用 02 分配的值，不自行发号；01 的 IAT binding 从 10 catalog + 02 表取同一值；12 生成并校验唯一性/pin。04/02/10/12 的对应接口按此冻结（review-a H12）。

- **A12 正常退出 S0-6 单一数据项（01/03/06/11/12）**
  - 06 定义唯一的 **`NormalExitSpecial` call-site override**（`call_ea=0x4123C4` + owner + Stage0 disposition）；11 的 `CrtCallOverride` 引用它；03 消费该 override 生成分支；12 验证；01 只接退出接缝；删除/收敛 06 `ThrowPlan.exit_normal` 的重复字段（或明确只是构建诊断）。
  - S0-6A（接受 abort）vs S0-6B（特判/最小 host try）仍为待决项，不在设计里替用户裁决；两种路径都保留数据支持。

- **A13 启动 `exception_ptr` 路由单一来源（01/06/08/11/12）**
  - 由 **08/11 给出唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep）**；06 的 Stage0 disposition、01 的 manifest 布尔（`has_init_bad_alloc_exception`）、12 的构建标记/验证都从它派生；删除重复枚举或标明别名映射。

- **A14 CPU 特征单一来源（01/09/10）**
  - **09 持有 `CpuFeature` 与 `IsProcessorFeaturePresent(10)=1` 的唯一定义**；01 在启动时消费并记录，10 的 shim 转发；01 不再复制固定答案表；两端同一值。

- **A15 EH 窗口发现/语义归属（02/06）**
  - **02 负责发现和归属**：哪些 EA 是 EH handler/chunk/funclet、owner/parent/alias、非可调用窗口（`EhRef`/`EhWindow` 等）；**06 只消费并生成语义计划**（`EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 的 role/exit/state/try）；两表按 EA 关联；02 不再拥有 06 的语义字段，06 不再重复发现入口。

- **A16 CreateThread / MsgWait 分工（05/10）**
  - **10 负责 Win32 API 语义/参数校验/错误码/线程句柄创建（经 04 handle table）与返回**；**05 负责 02 的 start address 解析、ThreadControl、GuestThreadCtx、arena 栈与线程生命周期**。10 在创建 handle 前先与 05 约定 prepare/rollback 顺序（05 先 prepare ctx/栈，10 再分配 handle；任一步失败按约定回滚），05 返回 ThreadControl，10 返回 handle。
  - `MsgWaitForMultipleObjects`/线程端口：**10 的消息服务/MessagePort 负责消息队列与唤醒，05 负责线程等待接入**；双方写清接口。05/10 的 §4 对齐。
- **A19 显式访存检查 vs 宿主 trap（04/03/07/12）**
  - **完整集默认启用显式 fault 检查**（生成/helper 的访存点产生 `FaultRecord`，含精确 guest EA/方向/大小/站点；宿主 trap 作为未覆盖情况的兜底）；`MemCheck`/`checks` 不是“只用于验证”的开关，而是 Mode 驱动的实现策略。
  - **Stage 0 默认可用 trap/terminate**（检查可关闭），但 04/12 必须让 Full 默认开启检查；04 的“默认不检查”与 12 的 `checks=false` 需按 Mode 改写。03 生成 helper 调用与 04 的检查策略一致；07 的精确 CONTEXT 依赖此。
- **A20 Loader entry / DllMain 异常边界（01/06/12）**
  - 01 调 guest entry/DllMain 是普通 host 调用；**完整集**同线程 guest 异常可沿 guest 调用链传播（loader 不 catch）；是否需要终止由 06 的边界规则决定；**Stage 0** 一律 terminate。01 的 §5.5/06 §3.7/§3.9/12 验证对齐。
- **A21 `CrtRoute` 三值/五值与 EH runtime owner（06/11）**
  - 06 的 per-owner `T/R/A` 映射到 11 的 `T/R/F/S/Abort`：`T→T`，`R→R/F/S`，`A→Abort`；11 的五值路由表是生成/运行期真源，06 存三值并引用 11 route。
  - `__CxxThrowException` 的 route 为 **11 R(06)**；**06 拥有 EH runtime 实现**（`eh_runtime`/`__CxxThrowException`/异常对象/类型匹配/SEH4 语义）；11/07/08 引用 06 的实现，不再说“EH runtime 待 11”。
- **A22 SEH4 正常清理 vs 异常对象析构钩子（06/07）**
  - 06 的 T 路线翻译 SEH4 的 `__finally`/正常 guest 清理；异常对象销毁的 host 生命周期由 06 唯一 owner（`___DestructExceptionObject` 钩子）负责，07 不再另采一套；06 §3.3.2/§3.4.2 与 07 §3.5.6 改写成同一分工。
- **A23 `__ExceptionPtr` 的独立对象模型（06/08/11）**
  - `__ExceptionPtr` 是用 `CT.copyFunction` 独立复制的 **guest 对象**，与 06 的 thrown-object/`ExceptionState` 不是同一对象；06 不得替它释放；08/11 的 guest 对象模型/析构保持独立。06 的 `on_exception_copy/release` hooks 仅用于 `current_exception` G/H（若支持）或显式 host exception_ptr 引用；启动 Keep 对象模型不变。
- **A24 FormatService / `wsprintfA` 上限（10/11/12）**
  - 11 拥有 `FormatService`；10 的 `wsprintfA` 强制使用；`wsprintfA` 按 Win32 文档的 **1024 字符上限**；`_sprintf_s` 等各自按标准/文档；旧 4096 护栏不是新方案合同；`%n` 政策由 10 的 API 合同明确（默认不支持/拒绝），11 实现；10/11/12 对齐。
  - **`wsprintfA` 是 host C++ 变参入口**（A7 例外）：10 的声明/实现直接 `...`；生成调用把 guest 4 字节槽作为 host `u32` vararg；`FormatService` 必须接受 **host 槽读取器/`va_list`**（不再强制 `g32 guest arg_area`）；`_sprintf_s`/`_printf` 已裁决 T（A35），仍走 guest `arg_area`/`va_list`；只有 `wsprintfA` 等 host-owned 入口走 host。
- **A25 shim 帧异常边界（05/10/06/07）**
  - 05 “shim 帧 noexcept”只适用于**不在 guest 异常传播路径**上的帧；完整集同线程可传播 guest 异常的 shim 帧必须可展开、不得 `noexcept`、不得 `catch(...)`；异线程/线程入口/FLS 边界终止；Stage 0 全 terminate。10 的 `ShimBoundary` 与 06/07 规则统一。
- **A26 内存 helper 名称/重叠语义（03/04/11）**
  - 以 04 的 `mem::copy`（不重叠）/`mem::move`（可重叠）/`mem::fill` 为 canonical；03/11 删除平行命名（`mem_copy`/`mem_set` 等），按 04 表调用；`_memmove` 必须走 move；`_memcpy` 的重叠行为按目标语义单列（默认 copy/UB），11/03 不擅自改语义。
- **A27 EncodePointer/DecodePointer 的值域（08/10/02）**
  - 32 位不透明值：可为数据（如 `ThrowInfo`）或函数（如 `GetProcAddress`）；**只有函数值进 02 的函数表**，数据值不得被 02 解析；`__ExceptionPtr` 的 Decode 结果是 guest 数据地址；08/10/02 写清。
- **A28 退出码 2 的归属（01/07/10/12）**
  - 构建 0/1/2（12）；运行 0 正常 / **2 启动/pin/配置失败** / 3 guest trap/terminate / 4 host 内部失败。**01 负责 pin/启动/配置失败的 2**，**07 的终止合同包含 2 的归属**（guest fault 的 3/4 与 07 对齐），10 的 fatal/guest-visible 失败按 01/10 分层；12 与 01/07/10 对齐。
- **A29 AGERC 生成范围 / 根集合（01/10/11/12）**
  - 12 的根集合按 `ModuleScope` 参数化：**AGERC 只有在本轮生成范围内才作为根**（生成 03 body/manifest）；若 shim-only，则由 01/10 回答导出，不生成 03 body；11 的“无 manifest 拒绝”在该 scope 下适用；D13（AGERC 延后）**不能通过默认 stub 实现**。01/11/12 共用显式 scope 开关。
- **A30 `-fno-exceptions` 与 Stage0/S0-6B（06/12）**
  - 12 的 Stage0 生成 TU 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`），**仅显式 S0-6B 的单函数/TU 子配置**可保留最小 host try；**完整集/可传播 guest 异常的生成函数不得 `-fno-exceptions`**；12 的 `T-EH` 探针区分普通 Stage0 与 S0-6B；06 §3.6 与 12 B8/§3.5 对齐。
- **A31 CRT Abi 术语与 MathEntry 真源（02/03/11）**
  - 11 的 `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` 必须正式映射到 02 的 `GuestAbi`/`CallSiteAbi`（或 02 提供别名）；03 消费 `CrtManifest` 生成接口；11 的 `host_symbol`/`host_signature`/`address_taken_ok` 与 02 函数表对齐。
  - 数学/转换/fenv 的 canonical 输入是 **09 的 `MathEntry`**；11 的 route 表据此给出 `CrtRoute`（含 `recommended_route`/`impl`/`errno_policy` 的映射）；09 `FpRoute` 与 11 五值路由同步；不再出现两份真源。
- **A32 `raise_cxx_from_record`（06/07/08/11）**
  - 06 定义 `raise_cxx_from_record(g32 record_ea, ...)` 的接口/所有权（或在默认 N 下明确不提供）；07 的 `RaiseException(0xE06D7363)`、08 的 G/H 重抛、11 的 `_RethrowException` 引用同一入口；若 `current_exception` 默认 N 不提供，07/08/11 必须显式 gate，不能留“若提供”悬空。

- **A34 IAT 直接展开/按需物化（01/02/03/10/12）**
  - 静态 IAT 调用（`call [IAT]`，以及数据流证明寄存器唯一来源是 IAT、只作 call target 的 `mov reg,[IAT]; call reg`）由 03 **直接生成真实 host 函数调用**；不生成 IAT load → `lookup_fn32` → invoker 链，合成 `guest_fn32` 不是调用中转。
  - `guest_fn32`/IAT 槽/函数表项按需物化：仅当存在 guest-visible 数据读、取址或未被折叠的未知间接调用时才分配/写入/建表；`IatSlotPlan.use=CallOnlyFolded` 时 `materialize_value=false`、`materialize_entry=false`，01 不写槽、02 不建表、10/11 catalog 仍保留外部契约。
  - 当前 `wsprintfA` 68 个可见点（61 direct + 7 IAT）全部折叠、无调用外 IAT 读/取址，因此**不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 保留。T3 vtable 动态调用仍按 `lookup_fn32`；T4 仍按 A33。
  - 01 提供 `IatSlotPlan` 消费/按需写槽；02 提供 `IatUseClass`/`IatSlotPlan`；03 按 T1 折叠；12 校验 plan 与写槽/表一致，且不得把 `CallOnlyFolded` 的省略判错。

- **A35 `_sprintf_s`/`_printf` route = T（02/03/10/11/12）**
  - 用户 2026-12-17 确认：`_sprintf_s`（365 个调用点）与 `_printf`（5 个）**保持 T**，翻译 guest CRT；不使用 R/F；F 本来就不用于格式化族。
  - T 路线：调用点物化 guest `g32 arg_area`/guest `va_list`，不调用 `FormatService`；保留 guest MSVC secure CRT 语义（size/无效参数/返回 -1/终止符/`%n`/locale/CP932）。`_printf` 的 SEH4 正常帧继续由 06 处理。
  - 影响：guest varargs 调用点 = 6 个 guest 自定义函数 252 + `_sprintf_s` 365 + `_printf` 5 = **622**；`wsprintfA` 68 点仍是 host-varargs S（10），`FormatService` host 槽/`va_list` 只服务 `wsprintfA` 等 host-owned 入口；`_vsprintf_s` 等显式 `g32 va_list` 保持 T/guest `va_list`。
  - 02/03/10/11/12 删除“T vs R/F 未决”/“R 备”/“若改 R/F”措辞，按 T 的 guest varargs 合同与验证门更新；12 的 U20 关闭；11 的 route 表/成本/风险/探针按 T 更新。

- **A33 T4 例外审批（02/03/12）**
  - **T4 不是默认/兜底**：只有显式评估并列入批准清单（按站点/EA：`site_ea`、`function_ea`、owner、reason、evidence、`abi_id`）的调用点才可生成/使用 T4；默认清单为空。
  - T1/T2/T3 的运行时 ABI/tag 不匹配时：若有期望 ABI 则走 **T3 typed trampoline**（校验 tag/ABI；不匹配 trap/abort）；若 ABI 未知则 **T5/trap**。**禁止 T2/T3 自动降级 T4**；需要 T4 的站点先走批准，再生成。
  - 02 修改 T2/T3 的“不匹配→T4”规则并增加 T4 批准类型；03 只对已批准站点生成 T4；12 构建期发现未批准 T4 站点即失败/报告。示例中 `sub_4B5A30` 的 `0x4B5A51` 应按候选 vtable/T3 处理，不作为 T4 默认。

- **A17 FP 异常/SEH4/CRT 路线（06/09/11/07）**
  - 以 **09 的 M1 为默认**：数学/转换入口替换/转发 host；`__except1/2`/`__raise_exc*` 不再生成，**若直接到达则 trap/terminate**；如果 11/09 选择保留 guest 数学代码（M2/其它），则按 06 的 per-owner 表保留；06 不再无条件写“保留 `__except1/2`”。
  - `__XcptFilter` 唯一 owner = **11 T(full)** + **09 提供 FP 码表** + **06 调用/消费**；07 只提供 `FaultRecord`/异常视图；09 提供码表；11 登记 route。
  - `___set_fpsr_sse2` 由 11/09 的 route 决定（M1 下替换/不生成），06 的 per-owner 表登记其消失；07 只提供 record。
  - Stage0 默认 M1：数学错误路径不生成/terminate；若保留 guest 数学（M2 等）则保留并走 06/07；不要把 M1 与“保留”混写。

- **A18 stale references / 12 与 08/10/11 集成**
  - 删除过时“尚未产出/待出”：10 头部（02/08/09/11/12 已存在）、12 头部/§1.5/§4.3/§8.1（08/10/11 已存在）、09 §3.11（11 已存在）、11 头部产出列表（应列全 01–12 中已产出的）。
  - 12 读取现有 08/10/11 设计：增加 shim catalog/headers（10 §3.2 要求）、`CrtManifest`/`CrtResolvedTable`（11）、host RTTI 关闭/符号检查（08）、以及对应的构建/验证接口；12 的输入合同/生成物清单/验证矩阵按此更新。
  - 各模块的“已产出/尚未产出”引用统一以本目录现状为准。

## B. 其余 review 条目

- review-a §1.2/§1.3 与 review-b §1.2/§1.3 的中/低严重度条目：按 reviewer 建议修；若与本文 A 冲突，以 A 为准；涉及跨模块接口的，双方按本文统一术语。
- 特别提醒（见 review）：
  - 04/05 的 `StackRegion`（M2）、04/03 的 memory helper 表（M1 review-a；review-b M8）、04/05/10 的 `acquire/release`/`HandleKind`；
  - 05/10 的 `CreateThread`/MsgWait（A16）；
  - 09/12 的 FP 编译合同覆盖 helper/runtime（L6）；
  - 05/09 的 M2 `FpEnvState` 槽位（L1）；
  - 06/12 的 `-fno-exceptions` 与“无 host C++ EH landing pad”不是“无 unwind 表”（L5）；
  - 02/06/07/11 的 EH/translator/回调 canonical ABI 条目（review-a L2）；
  - 05 的 `shim 帧 noexcept` 与完整集同线程异常传播的边界（review-b M7）；
  - 10/11 的 `FormatService`/`wsprintfA` 上限/错误语义（review-b M5）；
  - 11/04 的 `mem_copy`/`mem::copy` 语义（review-b M8）；
  - 08/10 的 EncodePointer 数据/函数指针边界（M9）；
  - 12 的 exit 2 归属（M11）、AGERC 21 导出根与 D13 延后（M12）。

## C. 修订约束

- 只改自己的模块文档（`01`–`12` 各一份）；不改 `RESOLUTIONS.md`、`review-a/b.md`、归档/方案/代码/README。
- 不构建、不跑全量测试、不 commit、不起子代理。
- 修订后在自己文档的顶部或末尾加一小节“2026-12-17 复核修订”列出：处理的 review 条目、裁决（A#/B）、仍 `待确认` 项；并报告父级。
- 若发现本文与证据/decisions 冲突，停下报告，不要静默改口径。
