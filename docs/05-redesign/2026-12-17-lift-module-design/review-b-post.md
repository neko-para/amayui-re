# review-b-post — 复核后验证（07–12 领域，对照 RESOLUTIONS / review-b）

> 复核者：独立设计复核 subagent `review-b`（非模块作者；只读）。日期：2026-12-17。
> 对象：`RESOLUTIONS.md`（A1–A32）、`review-b.md`、`review-a.md`（01–06 参考）、更新后的 `01`–`12`（重点 `07`–`12` 全文与 `01`–`06` 的接口/待确认/复核修订章）、`decisions.md`、`summary.md`。
> 约束：只写本文件；未改任何模块设计、归档、方案、代码、语料；未构建、未测试、未 commit、未起子代理。
> 说明：本文件是**复核后验证**，不重写设计；引用章节/字段，不复述全文。状态记法：`fixed`（原条目已按裁决闭合）、`partial`（架构/主裁决已落地，但仍有接口/命名/文档残留）、`open`（仍未闭合）。

---

## §0 摘要

### 0.1 总体结论

- **原 review-b 的高严重度项**：H1（fault 记录/显式检查）**fixed**；H2（搜索先于展开）**partial**；H3（type 匹配）**partial**；H4（ABI/varargs/trap 词汇）**partial**；H5（03 的 FaultSite/state_thunk）**fixed**；H6（12 的 08/10/11 stale/集成）**fixed（主项）**。
- **原 review-b 的 M1–M22**：全部有对应修订；**M1–M22 的核心冲突已闭合**。M12 的 `ModuleScope` **默认值**、M16 的最终字段/别名仍属实现期/父级待定（不是现文档互斥）。
- **A1–A32**：A2/A3/A4/A5/A8/A9/A10/A11/A12/A13/A14/A15/A16/A17/A19/A20/A21/A22/A23/A24/A25/A26/A27/A28/A29/A30/A31/A32 **fixed**（A12 的 S0-6A/B、A29 的默认 scope 仍由用户/父级裁决；A29 的机制本身已冻结）。**A1/A6/A7/A18 为 partial**：A1 的搜索架构已落地，但**06 的 `call_filter` 签名仍与 07 不同**、搜索函数名未统一；A6 的谓词/路由已落地，但**06 传给 `type_match` 的第一参语义与 08 不同**；A7 的 canonical ABI 已落地，但 10/12 仍有旧名/旧待确认；A18 的 stale 主项已清，但 10 还有两处旧“跨模块同步提醒”。
- **仍需修的真实阻塞项（原报告口径的高/中）**：
  1. **B1（高）**：06 `GuestFrameDesc::call_filter` / §3.7.2 / §4.2 仍是 `(frame_ctx, rec, ep_ea, establisher_ea)` 四参，而 07 的权威签名是 `(frame_ctx, rec, const GuestExceptionView&)` 三参；两处 struct 定义不一致，直接实现会编译/调用错。
  2. **B2（高）**：06 的 match 伪代码传 `handler.pType`，并写“`handler_type_ea` 是 HandlerType.pType”；但 08 `type_match(g32 ht, g32 ct, g32 ti)` 把 `ht` 当 **HandlerType***（`rd32(ht+4)` 取 pType）。若照 06 传 pType，会把 TD `+4` 的 spare 当 pType=0，typed catch 可能被当成 catch-all。
  3. **B3（中高）**：07 的公开接口叫 `search(view)`，而 06/08/11/12 的正文普遍引用 `guest_dispatch_search(view)`；07 未提供该别名（A1 也只冻结 `search(view)`）。需 07 增加别名或 06/08/11 统一改名。
  4. **B4（中）**：10 的“未实现 API/non-search 终止（exit 3）”仍写“07 的非搜索终止入口待确认”；07 现已提供 `guest_trap(TrapKind, ea, site_id)` 与 `guest_terminate(record, why)`（A7），10 应选定一个并对齐，不应继续悬空。
  5. **文档残留（低，不阻塞语义）**：10 §4.4 仍引 `CrtArgReader`（11 已删除/降级）与两条“11/12 仍旧”的跨模块同步提醒；12 的 `ShimDecl` 输入仍写 `HostFnRef`（10 已改为 `host_fn: HostFn`）、待确认列表仍写 `AbiDesc`/`VarArgSpan`（10/11 已 alias/删除）；05 仍把 `EhThreadState`/`ThreadExceptionState` 是否同一对象列为待确认（06/07 已明确为不同对象/槽）；03:757 与 10:631/1391 仍有旧节名（`12 §12.8`、`05 §3.6.7`）。
- **决策/范围**：D1–D13 无新的硬违反；D13 已用 A29 的 `ModuleScope` 表达，默认 scope 待用户/父级确认。S0-6A/B、`current_exception` G/H、M2、预算/工具链/LTO 仍为用户/父级未决，但不构成接口互斥。原 review-b 的“no oracle/线程/shim/fixed base/signature/FP M1/FLS/AGERC/cost”均按新文本核对通过。

### 0.2 最需解决的与已闭合的（给父级）

**最需先解决（按顺序）**：
1. **B1**：06 的 `call_filter` 改为 07 的 `(frame_ctx, rec, const GuestExceptionView&)`，并同步 §3.3.2/§3.7.1/§3.7.2/§4.2；07 的 struct 保持唯一权威。
2. **B2**：06 的 `rtti::type_match` 第一参改为 **HandlerType***（不是 `handler.pType`）；或由 08 增加明确的 `type_match_td(pType,..)` 并让 06 只调它；06 §2.7/§3.2.4/§3.8 的文字同步。
3. **B3**：07 增加 `guest_dispatch_search(view)` → `search(view)` 的别名（最小改动），或 06/08/11/12 全部统一用 `search(view)`；A1/RESOLUTIONS 的法定名是 `search(view)`。
4. **B4**：10 的 exit 3 非搜索路径选定 07 的 `guest_trap(TrapKind::Other,..)`/`guest_terminate(..)` 并写入 10 §4.4/§5.4；删除“07 非搜索终止入口待确认”的悬空项。
5. **文档清理**：10 的 `CrtArgReader`/旧跨模块提醒；12 的 `HostFnRef`/旧 `AbiDesc`/`VarArgSpan` 待确认；05 的 `EhThreadState`/`ThreadExceptionState` 同对象待确认；03/10 旧节引用。

**已闭合（不再要求修改）**：
- A2/A3/A4/A5/A8/A9/A10/A11/A12/A13/A14/A15/A16/A17/A19/A20/A21/A22/A23/A24/A25/A26/A27/A28/A29/A30/A31/A32 的**机制/数据/接口**已落地（A12 的 S0-6A/B 与 A29 的默认 scope 是用户/父级未决，不是接口冲突）。
- 原 H1/H5/H6；原 M1–M22 的核心冲突；原 review-b N1–N18（N2/N6 仅剩字段/待确认旧文）与 S1–S21/S23–S26 的 stale 主项；review-a L1–L6。
- **可以按模块并行开工**：01/02/03/04/05/09/10/11/12 的非依赖切片；**06/07/08 的搜索/类型匹配联调需先落 B1–B3**（06 的 Stage0 正常帧、07 的 Stage0 fault 捕获、08 的启动 exception_ptr/RTTI 非匹配切片可先做）。
- **不是设计阻塞但应尽早做**：P0-4（搜索/SEH4 顺序）、P0-1（SSA CONTEXT 可恢复性）、A19 的 Full 检查策略实测、05 的 W1–W17（win64）。这些是工程可行性 gate，文档不再缺接口。

---

## §1 A1–A32 执行状态

> 逐条对 `RESOLUTIONS.md` A1–A32。状态：`fixed` / `partial` / `open`；“证据”引更新后模块/节/字段。未列的旧模块内设计细节仍以各模块“复核修订”章为准。

| A | 状态 | 证据 / 残留 |
|---|---|---|
| **A1** 搜索先于展开、描述符链 | **partial** | 07 FB-D2/§3.5.1/§3.5.2（`GuestFrameNode`、`GuestFrameDesc`、`search(view)`、`throw_selected`）；06 §3.2.1/§3.7（`GuestFrameDesc`/`GuestFrameNode`、`foreign_eligible`、`call_filter`、`throw_selected`、删除 `raise_foreign` 入口）；08/10 引用 `GuestExceptionView`。**残留 B1、B3**：06 `call_filter` 仍四参（06 §3.3.2 L464、§3.7.1 L541、§3.7.2 L548、§4.2 L763），07 为三参 `(frame_ctx, rec, const GuestExceptionView&)`（07 §3.5.1 L417）；06/08/11/12 用 `guest_dispatch_search(view)`，07 只定义 `search(view)`（07 L697）。 |
| **A2** Fault 记录统一 | **fixed** | 04 §0/§3.5/§4.7：`FaultRecord` 唯一、04 只填 `FaultClassification`、`FaultSink=void(*)(const FaultRecord&)`、`FaultInfo` 运行期类型删除；07 §4.1 `FaultRecord`/`GuestExceptionView`/`FaultSink`；06 §4.5 删除自有 `FaultInfo`/`ForeignRecord`；08 §3.8、10 §4.2/§4.3 引用 07 类型。 |
| **A3** FS/GS/TEB/PEB/段选择子 | **fixed** | 01 L12/§3.10/§4.1：PEB 归 01、段常量归 01、不要求 05 建 FS/GS；05 §1.2/§3.9.2/§4.1.2/§4.5-12：不提供 guest FS/GS、只存 PEB handle；07 §3.4.3/§4.4 引 01 段常量；03 保留 `fs:0` 丢弃/识别；其它段访问 abort。 |
| **A4** AGERC/固定基址、不重定位 | **fixed** | 01 L2/§2.2/§3.2/§5.2：AGE `0x400000`、AGERC `0x10000000`、冲突 exit 2；02 A4 段；04 §1/§3.2/§3.9；08 §1.3/§4.5；12 pin 固定基址；`.reloc`/DYNAMIC_BASE 只记录。 |
| **A5** 03 的 AbiFacts / FaultSite / state thunk | **fixed** | 03 §4.1 `AbiFacts`、`FaultSiteDesc`、`GuestStateSnapshot`、`StateThunkDesc`、`HostPcMapSource`/`HostPcRange`；02 §2.4.2/§4.2 消费 `AbiFacts`；05 `FramePlan` 输入；07 §4.1 消费；03 §2.3.4/§5.4 的 Stage0 省略/Full 精确。P0-1 仍是实验，不是接口缺口。 |
| **A6** catch 匹配 `type_match` / `___TypeMatch` R(08) | **partial** | 06 §2.7/§3.2.4/§3.8 用 `rtti::type_match`，`td_equal` 仅 `operator==`/规格；08 §3.2.1/§3.2.2 `type_match` 完整谓词；11 §3.2.2 `___TypeMatch` R(08)；06 §3.3.1/§4.2 移除 `___TypeMatch` T。**残留 B2**：06 伪代码传 `handler.pType`（06 L169/§3.2.4 L404/§3.8 L580），08 `type_match` 的 `ht` 是 HandlerType* 并 `rd32(ht+4)` 取 pType（08 §3.2.1）；06 L169 还写“`handler_type_ea` 是 HandlerType.pType”。 |
| **A7** ABI 术语 / varargs / trap API | **partial** | 02 §1.3/§4.2.2 为 canonical（`GuestAbi`/`AbiId`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock`）；03 §3.8 `CallPlan` 归 03 内部；10 G3/§4.2 的 `AbiDesc`/`GuestCall`/`CallResult` 为别名；11 §4.2.2 映射 `CrtAbi`；10/11 varargs 统一 `g32 arg_area`（+可选 `u32 slot_count`）；07 §4.1 增加 `guest_trap`/`guest_terminate` 包装；03 §4.2/§5.2 用 local wrapper。**残留**：10 §4.4 L1295 仍写 `CrtArgReader`；12 §1.5 L109 仍把 `HostFnRef` 当成 `ShimDecl` 字段（10 现为 `host_fn: HostFn`，`HostFnRef` 已拆）；12 的待确认仍写 `AbiDesc`/`VarArgSpan`（10/11 已 alias/删除）。 |
| **A8** 句柄 `acquire/release` / `HandleKind` / 模块句柄 | **fixed** | 04 §4.5/§4.8 `HandleRef acquire/release`、`HandleKind` 删 `Module`、`Other` + 10 `ObjectKind` 二层；`reserveValueRange`/`validateValueRange`；10 G4/§3.5 改消费 `HandleRef`；01 L4/§3.2/§4.1 模块句柄为值/值域、不是 handle-table 条目；05 `StackRegion` 对接 04 `reserveStack`。 |
| **A9** PTD / per-thread 状态 | **fixed** | 11 §4.3/§4.4/§4.5：PTD 归 11/guest CRT、accessor（`+0x80/+0x88/...`）；05 §3.10/§4.1.2 `eh_state*`/`fault_state*` 槽、只给槽/hooks；06 §4.4/§4.5 不拥有 PTD、经 11 accessor；07 §3.7.1/§4.4 放 `fault_state*`；08 不读写 PTD。05 仍保留“两者是否同一对象”的待确认（见 N6）。 |
| **A10** FLS 导出面默认 Present | **fixed** | 01 L8/§3.10 `GuestEnvProfile.fls_exports` 默认 `Present`；05 §3.9.1 每线程值/回调；10 G10/§3.12 catalog 默认 4 个 `Fls*`；11 §3.9/§4.5/§5.3 默认 FLS、`_freefls`；12 B13/pin/验证；`AbsentXp` 仅显式变体。 |
| **A11** 合成 `guest_fn32` 由 02 发号 | **fixed** | 02 §3.4.1/§3.4.3/§4.2.2 `alloc_synthetic_fn_value`/`register_host_function`；04 `reserveValueRange`/`validateValueRange`（非页）；10 G2/§3.2 引用②，不自行发号；01 L5 写同一值；12 校验唯一性/pin。 |
| **A12** 正常退出 S0-6 单一数据项 | **fixed**（数据） | 06 §2.10.1/§2.10.2/§4.1 `NormalExitSpecialOverride`（`call_ea=0x4123C4`、owner、handler、Stage0 disposition）；11 `CrtCallOverride` 引用；03 §3.11/§5.4 消费；12 验证；01 只接退出接缝；`ThrowPlan.exit_normal` 删除。**S0-6A/B 本身仍待用户/06**（不是接口缺口）。 |
| **A13** 启动 `exception_ptr` 唯一 route | **fixed** | 08 §3.1/§3.5.3/§4.2 `StartupExceptionPtrRoute {Keep,Stub}`（默认 Keep）；11 §3.6.2/§4.6 共同 owner；06 §2.10.1/§2.9 派生 `Stage0Disposition`；01 §2.6/§3.7 `has_init_bad_alloc_exception` 派生；12 B16/清单；Stub 需等价（`ExceptionPtrStubUnproven`）。 |
| **A14** `CpuFeature` 唯一来源 | **fixed** | 09 §3.8/§4.2/§4.3：09 唯一定义 `CpuFeature`/`IsProcessorFeaturePresent(10)=1`；01 L9/§2.8/§3.8 消费记录、不复制；10 G17/§4.3 转发；两端同一值。 |
| **A15** EH 窗口发现/语义归属 | **fixed** | 02 §2.3/§4.1/§4.2.1 `EhRef`/`EhWindow`/`EhFuncletDesc` 的发现/归属；06 §1.1/§1.2/§2.1/§4.1/§4.6 只消费并按 EA 关联，补 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 语义；06 不再重复发现入口。 |
| **A16** CreateThread / MsgWait 分工 | **fixed** | 05 §3.7.2/§3.7.4/§4.2.1 `prepareGuestThread`→handle→`startGuestThread`→rollback，`ThreadControl`/`GameThreadCtx`；10 §3.7/§3.11/§4.2 `CreateThread` API/句柄/`MessagePort`/`ThreadWait`；05 只做等待接入、不解释消息；10 返回 handle。 |
| **A17** FP 异常/SEH4/CRT route | **fixed** | 09 §0/§4.2/§4.3：M1 下 `__except1/2`/`__raise_exc*` R(09) 不生成、直接到达 trap/terminate；`__XcptFilter` owner=11 T(full)+09 `FpExceptionMap`+06 调用；`___set_fpsr_sse2` M1 R(09)/帧消失；06 §2.9/§3.3.3/§3.3.4 只消费；11 §3.2.2/§3.2.3；07 §2.3.3/§4.6 只给 record/视图。 |
| **A18** stale refs / 12 集成 | **partial** | 12 头部/§1.5/§2.1/§2.7/§3.1/§4.3/§4.4/§8.1 已改为“01–12 均已产出”，并消费 `RttiModuleManifest`/`ExceptionPtrSiteTable`/`ShimCatalog`/`ShimDecl`/`CrtManifest`/`CrtResolvedTable`；09/11 头部 stale 已清。**残留**：10 §4.4 L1299/L1305 仍写“11/12 当前正文仍旧”，与现状不符；12 §4.4 仍有 `HostFnRef`/`AbiDesc`/`VarArgSpan` 旧待确认（见 §4）。 |
| **A19** 显式 fault 检查按 Mode | **fixed** | 07 FB-D1/§3.2：Full 默认显式检查、Stage 0 可关；04 §0/§3.4、`Mode`/检查策略；03 §3.6；12 B11/§3.4.1 `CheckPolicy` 由 Mode 派生；12 构建门/清单校验 `Mode↔FaultPolicy↔04/03`；`checks` 不再作为独立验证开关。 |
| **A20** Loader entry / DllMain 异常边界 | **fixed** | 06 §3.11：entry/DllMain 普通 host 调用；完整集同线程 guest 异常可传播、loader 不 catch/不吞/不转成 LoadLibrary 普通失败；未处理由 07 终止；Stage 0 terminate；loader lock RAII；01 L11/§5.5/§5.7 引用。 |
| **A21** `CrtRoute` 五值 / EH runtime owner | **fixed** | 06 §2.8/§3.3.1/§3.9/§4.1 `EhOwnerRoute {T,R,A}` 映射 11 五值；11 五值 True source；06 拥有 `eh_runtime`/`__CxxThrowException`/异常对象/匹配/SEH4/`terminate`；11 §3.10.2 只登记 R(06)/R(06/07/08)；07/08 引用 06。 |
| **A22** SEH4 正常清理 vs 异常对象析构 | **fixed** | 06 §3.3.2/§3.4.2/§3.5：`__finally`/正常 guest 清理由 06 T 翻译；`___DestructExceptionObject` 异常对象析构由 06 host 生命周期唯一 owner；07 §3.5.6 同分工，不另采一套；`0x4F1290` 不调 translator。 |
| **A23** `__ExceptionPtr` 独立对象 | **fixed** | 08 §3.5.1/§3.7/§4.5：`__ExceptionPtr` 用 `CT.copyFunction` 独立复制，guest 对象；06 不替它释放；11 §3.6.2/§4.6；06 §3.4.2/§3.5/§4.4 `on_exception_copy/release` 仅 G/H 或显式 host exception_ptr；启动 Keep 不变。 |
| **A24** FormatService / `wsprintfA` 上限 | **fixed** | 10 G11/§3.4/§3.11(a)/§4.4：`wsprintfA` 强制调用 11 `FormatService`、1024 字符上限、`%n` 默认拒绝；11 §3.5/§4.8/§6.3 同；12 验证；旧 4096 仅作“不是合同”的旧实现说明；10 L1299 的“11 仍可选共享”提醒已过期（残留）。 |
| **A25** shim 帧 noexcept 边界 | **fixed** | 05 §3.6-6/§5.3：noexcept 仅限不在 guest 异常传播路径的帧；10 G7/§3.4/§5.3：同线程可传播 shim 帧不得 noexcept/catch(...)；06 §3.10；07 §3.9；异线程/线程入口/FLS 终止；Stage 0 全 terminate。 |
| **A26** 内存 helper 名称/重叠语义 | **fixed** | 04 §3.4 `mem::copy`/`move`/`fill` canonical；03 §3.6/§4.2 用 04 名；11 §3.3.2/§4.2 `_memmove` 用 `move`、`_memcpy` 重叠按目标语义单独处理；`mem_copy`/`mem_set` 平行名删除/投影。 |
| **A27** EncodePointer/DecodePointer 值域 | **fixed** | 02 §4.2/§4.2.2 写数据/函数边界；08 §3.5.1/§3.10：`__ExceptionPtr` 编码 `ThrowInfo` 数据；10 G16/§3.11(a)/§5.6：32 位不透明、数据/函数、只有函数进 02 表，Decode 数据不得解析为入口；12 校验。 |
| **A28** 退出码 2 归属 | **fixed** | 01 L14/§5.2：启动/pin/配置失败=2；07 FB-D7/§6.2 包含 2 归属；10 G15/§5.6 分层；12 §5.3 0/2/3/4 与 01/07/10 对齐；guest `TerminateProcess` 映射仍待 10/07（不是码 2 归属冲突）。 |
| **A29** AGERC 生成范围 / ModuleScope | **fixed**（默认 scope 待用户） | 12 §2.3/§4.1 `ModuleScope`（AGE 恒在，AGERC 仅 scope 内作为 03 根/body；shim-only 由 01/10 回答 21 导出、不默认 stub）；01 L13/§4.3；10 G18/§3.2；11 §2.6/§5.1 按 scope 适用“无 manifest 拒绝”；12 §4.3/§8.1 仍把本轮默认列为待确认（用户/父级）。 |
| **A30** `-fno-exceptions` / Stage0 / S0-6B | **fixed** | 06 §3.6：Full/可传播 guest 异常的生成函数不得 `-fno-exceptions`；12 B8/§3.4.2/§3.5：普通 Stage0 TU 关闭 host C++ EH、S0-6B 仅显式窄子配置、`T-EH` 区分；05 §3.3.2/§3.12；11 §5.2/§5.3；03 §3.11/§5.4；12 不再把“无 host EH landing pad”说成“无 unwind 表”。 |
| **A31** CRT Abi / MathEntry 真源 | **fixed** | 02 §4.2.2 `CrtAbi`→`GuestAbi`/`AbiId`、`CrtEntry`→`FunctionEntry` 视图；03 §3.8/§4.4 消费 `CrtManifest`；11 §3.1/§3.2.3/§4.1/§4.7 消费 `MathEntry`（`recommended_route`/`impl`/`errno_policy`→五值）；09 §2.6/§4.2 `MathEntry` canonical；12 消费/校验。 |
| **A32** `raise_cxx_from_record` | **fixed** | 06 §3.4.1/§4.3 定义 `eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView* view=nullptr)`，仅 G/H 提供、默认 N 不提供；07 §3.5.5/§4.2 引用并显式 gate；08 §3.6/§4.5；11 §3.2.2/§4.6 `_RethrowException`；12 验证 N gate。 |

---

## §2 review-b 原条目复核

### 2.1 H1–H6

| 原条目 | 状态 | 证据 / 仍有问题 |
|---|---|---|
| **H1** 07↔04/12 显式检查与 Fault 结构 | **fixed** | 07 FB-D1/§3.2（A19：Full 默认显式检查）；04 §0/§3.4/§3.5/§4.7（默认 Full 检查、`FaultClassification` 子结构、`FaultSink=void(*)(const FaultRecord&)`、不再定义运行期 `FaultInfo`）；06 §4.5 删除自有 `FaultInfo`/`ForeignRecord`；08/10 引用 07 类型；12 B11/§3.4.1 `CheckPolicy` 由 `Mode` 派生，`checks` 不再是独立验证开关。 |
| **H2** 07↔06 搜索先于展开/描述符链 | **partial** | 07 §3.5.1/§3.5.2 定义 `GuestFrameNode`/`GuestFrameDesc`、`search(view)`、`throw_selected`；06 §3.2.1/§3.7 重写为“搜索→展开”，06 生成/登记描述符、删 `raise_foreign` 替代入口；07/06/08 均引用 `GuestExceptionView`。**残留 B1/B3**：06 的 `call_filter` 四参 vs 07 三参；06/08/11 用 `guest_dispatch_search` vs 07 `search`；06 §4.2 的 `GuestFrameDesc` 仍带四参。 |
| **H3** 06↔08 类型匹配/`___TypeMatch` route | **partial** | 06 §2.7/§3.2.4/§3.8 改用 `type_match`；08 §3.2.1/§3.2.2 完整谓词；11 §3.2.2 `___TypeMatch` R(08)；06 §3.3.1 T 列表移除 `___TypeMatch`。**残留 B2**：06 传 `handler.pType`，08 的 `ht` 是 HandlerType*；06 §2.7 L169 的“`handler_type_ea` 是 HandlerType.pType”与 08 不符；06 §4.3/§4.6 也应把参数名写成 HandlerType EA。 |
| **H4** 02/03/10/11 ABI/call/varargs/trap 词汇 | **partial** | 02 canonical `GuestAbi`/`AbiId`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；03 `CallPlan` 改为 03 内部；10 G3/§4.2 使用别名；11 `CrtAbi`→`GuestAbi` 映射；varargs 统一 `g32 arg_area`（+可选 `slot_count`）；07 §4.1 增加 `guest_trap`/`guest_terminate`。**残留**：10 §4.4 L1295 仍引 `CrtArgReader`；12 §1.5 L109 仍用 `HostFnRef`（10 已改 `HostFn`）并保留 `AbiDesc`/`VarArgSpan` 旧待确认；12 §1.5 L18/§4.3 L637 仍写旧名（不阻塞核心，但应清）。 |
| **H5** 03↔07 FaultSite/state thunk/PC 表 | **fixed** | 03 §4.1 已定义 `AbiFacts`、`FaultSiteDesc`、`GuestStateSnapshot`、`StateThunkDesc`、`HostPcMapSource`、`HostPcRange`；03 §2.3.4/§3.8/§4.2/§5.4/§6 把 Full/Stage0 与 `state_thunk` 规则落地；07 §4.1/§4.5 消费；12 从生成/link 补 host PC 最终表；P0-1 仍需实验（不是接口缺口）。 |
| **H6** 12 的 08/10/11 stale/集成 | **fixed**（主项） | 12 头部/§1.5 已改“01–12 均已产出”；§1.5 三行改为当前接口输入；§2.1/§2.7 已含 08；§3.3.1 生成物加入 shim catalog/headers、`rtti_manifest.json`、CRT 输入；§4.3/§4.4 改为实际资产；§8.1 U13 改为“已产出”；10 头部已改“均已产出”；09/11 头部 stale 已清。**残留**：10 §4.4 L1299/L1305 的旧同步提醒；12 §1.5 的 `HostFnRef`（见 §4）。 |

### 2.2 M1–M22

| 原条目 | 状态 | 证据 / 残留 |
|---|---|---|
| M1 `CrtRoute` 三/五值、EH runtime owner | **fixed** | 06 §2.8/§3.3.1 `EhOwnerRoute`→11 五值；11 §3.1/§3.10.2 五值真源、06 拥有 EH runtime；06 §3.9 删除“待 11”。 |
| M2 `0x4F1290` / `__finally` vs 析构钩子 | **fixed** | 06 §3.3.2/§3.4.2；07 §3.5.6 A22 拆分；06 唯一 host 生命周期、07 不再另采。 |
| M3 `__ExceptionPtr` 独立复制 vs host 唯一 owner | **fixed** | 06 §3.4.2/§3.5/§4.4；08 §3.5/§3.7；11 §3.6.2/§4.6（A23）；hooks 仅 G/H/显式 host exception_ptr。 |
| M4 `__XcptFilter` owner 循环 | **fixed** | 06 §3.3.3；09 §4.2；11 §3.2.2/§5.3；07 §2.3.3/§4.6 的统一口径：11 T(full)+09 码表+06 调用，07 只 record/视图（A17）。 |
| M5 `FormatService`/`wsprintfA` 上限 | **fixed** | 10 G11/§3.4/§3.11(a) 强制 11 `FormatService`、1024 字符、`%n` 默认拒绝；11 §3.5/§4.8/§6.3；12 验证；旧 4096 仅作非合同说明。 |
| M6 FLS 导出面 | **fixed** | 01 L8；05 §3.9.1；10 G10/§3.12；11 §3.9/§4.5；12 B13；默认 `Present`、`AbsentXp` 显式变体（A10）。 |
| M7 shim 帧 noexcept | **fixed** | 05 §3.6-6；10 G7/§5.3；06 §3.10；07 §3.9；完整集同线程可传播帧不得 noexcept/catch(...)（A25）。 |
| M8 `mem_copy`/`mem::copy` 语义 | **fixed** | 04 §3.4 `copy/move/fill`；03 §3.6/§4.2；11 §3.3.2/§4.2（A26）；`_memmove` 用 `move`。 |
| M9 EncodePointer 数据/函数 | **fixed** | 02 §4.2/§4.2.2；08 §3.5.1/§3.10；10 G16/§3.11(a)/§5.6（A27）。 |
| M10 HandleKind/acquire/release | **fixed** | 04 §4.5（`HandleRef acquire/release`、`Other`、删 `Module`）；10 G4/§3.5；01 L4（A8）。 |
| M11 exit 2 归属 | **fixed** | 01 L14/§5.2；07 FB-D7/§6.2；10 G15/§5.6；12 §5.3（A28）。 |
| M12 AGERC 根范围 / D13 | **fixed**（默认 scope 待用户） | 12 §2.3/§4.1 `ModuleScope`；01 L13/§4.3；10 G18/§3.2；11 §2.6/§5.1（A29）；12 §4.3/§8.1 默认 scope 待父级/用户，非互斥。 |
| M13 `__except1/2` / `___set_fpsr_sse2` route | **fixed** | 06 §2.9/§3.3.2/§3.3.4；09 §0/§3.8/§4.2；11 §3.2.3；07 §2.3.3/§3.6（A17）。 |
| M14 Stage0 no-EH / S0-6B | **fixed** | 06 §3.6；12 B8/§3.4.2/§3.5；05 §3.3.2/§3.12；11 §5.2/§5.3；03 §3.11/§5.4（A30）；S0-6A/B 仍待用户。 |
| M15 01/05 FS/GS + 01/08 + CPU | **fixed** | 01 L12/§3.10/§4.1/§4.4（08 接口行）；05 §3.9.2/§4.1.2/§4.5-12；09 §3.8；10 G17；12 消费/校验（A3/A14）。 |
| M16 `CrtAbi`/`CrtManifest` 接口 | **fixed** | 02 §4.2.2 映射；03 §3.8/§4.4 消费；11 §3.11/§4.1/§4.9；12 §4.3/§6.2（A31）；最终字段/落盘仍实现期待定。 |
| M17 `__ftol2_sse_excpt` / `_strgtold12_l` | **fixed** | 09 §1.3/§2.5/§2.6；11 §3.2.3/§3.7/§8.1 `__ftol2_sse_excpt` 有函数体 R(09)、`_strgtold12_l` 整链 R(09)（M17）。 |
| M18 成本重复 | **fixed** | 08 §8.4 08-4/08-5 改“集成/验证、不实现 06/07”；12 §8.4 T6/T7/T8 边界与成本说明（M18）；10 W12/12 T8 边界；08 默认 8–19 与 06/07 不重复计。 |
| M19 08 RTTI 根/数据/函数入口 | **fixed** | 02 §2.2.3–§2.2.5/§2.6.3/§4.2（RTTI 数据非函数入口、vtable 不依赖类型、RTTI 运行时/折叠 helper 根）；08 §4.6；12 §6.3（A6/A18）。 |
| M20 `MathEntry` vs 11 route 表 | **fixed** | 09 §1.4/§2.6/§4.2 canonical；11 §0.2 C6/§3.2.3/§4.7 以 `MathEntry` 投影五值；12 消费（A31）。 |
| M21 CreateThread/MsgWait 分工 | **fixed** | 05 §3.7.2/§3.7.4/§4.2.1；10 §3.7/§3.11/§4.2；`MessagePort`/`ThreadWait`；A16。 |
| M22 `raise_cxx_from_record` | **fixed** | 06 §3.4.1/§4.3；07 §3.5.5; 08 §3.6; 11 §3.2.2; 默认 N gate（A32）。 |

### 2.3 review-b 的低严重度项（原 §2 N、§3 S；原报告未单列 L 编号）

| 项 | 状态 | 证据 / 残留 |
|---|---|---|
| N1 ABI 名（`GuestAbi`/`FunctionAbi`/`AbiDesc`/`AbiSig`） | **fixed** | 02 §1.3/§4.2.2 列别名；03/10/11 用 02 canonical；09 用 `AbiSig` 别名。 |
| N2 `GuestCall`/`CallResult`/`HostFnRef` | **partial** | 10 §4.2/§4.3 已 aliases（`GuestCall=GuestCallFrame` 等）；02 §4.2.2 映射；**12 §1.5 L109 仍写 `HostFnRef` 作为 `ShimDecl` 字段**，10 已是 `host_fn: HostFn`、并写 `HostFnRef` 拆为 `HostFn`/`InvokerFn`（10 §4.2 L995）。 |
| N3 varargs 三形状 | **fixed** | 02 §3.3 `g32 arg_area`（+可选 `slot_count`）；10 §3.4/§4.2；11 §3.12/§4.8；`VarArgSpan`/`CrtVarargsContract`/`CrtArgReader` 删除/降级（10 §4.4 L1295 仍有 `CrtArgReader` 字样，见 §4）。 |
| N4 Fault 结构命名 | **fixed** | 07 §4.1 `FaultRecord`/`FaultSiteInfo`/`FaultClass`；04 §4.7 `FaultClassification`；06/08/10 引用 07；`FaultInfo` 运行期删除。 |
| N5 `ForeignRecord` vs `GuestExceptionView` | **fixed** | 06 §4.5 删除 `ForeignRecord`；07 §4.1 `GuestExceptionView`；08 §3.8/§4.5 引用 07；10 §4.2/§4.3 引用。 |
| N6 `EhThreadState` vs `ThreadExceptionState` | **partial** | 05 §3.10/§4.1.2 给 `eh_state*`/`fault_state*` 两个槽；06 §4.4 明确 `EhThreadState` 不是 `ThreadExceptionState` 别名、放 `eh_state*`；07 §3.7.1 放 `fault_state*`；但 05 §4.5/§复核修订仍保留“是否同一对象/投影待 06/07 确认”（已过时）。 |
| N7 WinMM runner / `run_on_guest_stack` 命名 | **fixed** | 05 §3.7.2/§3.7.4/§4.3 统一 `WinmmCallbackRunner`/`GuestCallFrame`+`WinmmFire`；10 §3.7/§4.2 调 05；05 写 `run_on_guest_stack` 与 `invoke_on_current_stack` 同一操作、05 唯一实现。 |
| N8 trap/terminate API | **fixed** | 07 §4.1 `fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled` + `guest_trap(TrapKind,..)`/`guest_terminate`；03/09/11 用 07 包装；03 不再定义平行 API；10 G7 引 07 名称。 |
| N9 `FpRoute` vs `CrtRoute` | **fixed** | 09 §4.1 `FpRoute` 五值与 11 对齐；11 §0.2 C6/§3.2.3；A31。 |
| N10 `eh_mode` 值域 | **fixed** | 03 §3.13/§5.4 `stage0|full`；12 §3.5/§5.1 `stage0`/`full`。 |
| N11 `FaultPolicy`/`Mode`/`origin` | **fixed** | 07 FB-D5 `FaultPolicy` 是 12 `Mode` 投影；07 `FaultOrigin` 仅日志；12 §5.3 `exit_kind`/`category` 另列、不混 `origin`。 |
| N12 日志字段名 | **fixed** | 07 §6.2 字段；12 §5.3 固定字段按 07，`instruction_ea` 仅诊断别名，`exit_kind/category` 独立。 |
| N13 helper 名（09/03/11） | **fixed** | 03 §4.2/§4.3 用 09 §4.2 `fp_to_i32_trunc`/`x87_cmp`/`fp_x87_sin` 等；09 §4.2 声明；11 §4.7 引 09 语义。 |
| N14 `mem::copy`/`mem_set` | **fixed** | 04 §3.4；03 §3.6/§4.2；11 §3.3.2（A26）。 |
| N15 `HandleKind::Module` | **fixed** | 04 §4.5 删除 `Module`；10 G4/§3.5 模块句柄不是 handle；01 L4；`Other+ObjectKind`。 |
| N16 EncodePointer 数据/函数 | **fixed** | 08 §3.5.1/§3.10；10 G16/§3.11(a)；02 §4.2/§4.2.2（A27）。 |
| N17 11 的 `CrtArgs`/`VaListPtr` vs 02 varargs | **fixed** | 11 §3.11/§4.8 改 `g32 arg_area`/`va_list`；02 §4.2.2 canonical；`CrtVarargsContract`/`CrtArgReader` 降级/删除。 |
| N18 W 命名（10 W0–W12 vs 05/12 W1–W17） | **fixed** | 12 §8.4 T7/T8 与成本边界明确“10 W0–W12 是工作切片，不是 12 的 W 实验”（12 L1016–1022）；10 §8.4 保留 W0–W12。 |
| S1–S17（未产出/待确认/stale） | **fixed** | 12 §1.5/§2.1/§2.7/§3.1/§4.3/§4.4/§8.1；10 头部/§4.3；09 §3.11；11 头部；07 A/B；06 `eh_runtime`；04 allocator；08/12 host RTTI；均按 A18/A9/A13/A14/A21 等改写。**残留** 10 §4.4 L1299/L1305 的旧提醒（见 §4）。 |
| S18–S21（错节引用） | **fixed** | 07 L50 改 `cost-eh §9.3`；08 §3.8 改 07 §2.3.3/§4.6；11 §5.1 改 `01 §1.4/§4.3`/`cost-eh §9`；正文/修订记录已改。 |
| S22 `05 §3.6.7` | **residual（低）** | 10 §3.6 L631 / §7 L1391 仍写 `05 §3.6.7`；05 §3.6 是 9 条规则，无 `.7` 子标题；建议“05 §3.6 第 7 条”。 |
| S23–S24 12 输入/生成物缺失 | **fixed** | 12 §1.5、§2.1、§2.7、§3.3.1 加入 08/10/11 输入与 shim catalog/headers、`rtti_manifest.json`、`CrtManifest`/`CrtResolvedTable`。 |
| S25 10 §4.2 “待 02 确认最终名” | **fixed** | 10 §4.2 改引 02 canonical 别名/映射；§4.4 剩余为字段/字段名，不是“未产出”。 |
| S26 `-fno-exceptions`/S0-6B | **fixed** | 06 §3.6；12 B8/§3.4.2/§3.5；05/11/03 同步（A30）。 |
| S27 `03 §12.8` | **residual（低）** | 03 §7.9 L757 仍写“12 §12.8 口径”；12 无 §12.8，应为 `AGENTS §12.8`。 |

### 2.4 review-a L1–L6（07–12 相关）

| 项 | 状态 | 证据 |
|---|---|---|
| L1 M2 `FpEnvState` 槽 | **fixed** | 05 §3.10/§4.1.2 `fp_env` 槽与 M1/M2 说明；09 `FpEnvState` M2；12 L6 编合同。 |
| L2 EH/translator/回调 canonical ABI | **fixed** | 02 §2.6.3 增加 runtime/callback canonical 条目；06/07/10/11 引同一 `AbiId`；07 A32 等。 |
| L3 DShow async pin 范围 | **fixed** | 05 §3.13；07 §1.3/§3.7.2 标“仅在 10 调 IAsyncReader::Request 时存在、当前不支持/不在验收”；10 G12 DShow 只 SyncRead。 |
| L4 prologue 归属 | **fixed** | 03 §3.11/§4.4 已定 03 生成帧 shape、06 给 `EhEmitPlan`/语义/保弃；06 §2.2/§3.1 同。 |
| L5 Stage0 host EH 措辞 | **fixed** | 06 §3.6 引 12 `T-EH` 判据（无 landing pad/异常处理器，不是无 unwind 表）；12 B8 注记。 |
| L6 helper/runtime FP 编译合同 | **fixed** | 12 B7/§3.4.2/§4.3 明确 FP 合同覆盖生成 TU 和 09 helper/runtime；09 §4.3 引用；`T-FP` 覆盖两者。 |

---

## §3 跨模块接口是否闭合（只查接口/命名/归属）

> 结论：**主接口全部闭合**，仅余 3 个代码级签名/符号不一致（B1–B3）与 1 个终止入口归属（B4）；其余为字段/文档残留。除 06/07/08 的 B1–B3 外，均可按模块并行。

| 接口对 | 状态 | 结论/残留 |
|---|---|---|
| **07↔06** 搜索先于展开/描述符/`throw_selected`/`FaultRecord` | **partial（B1/B3）** | 07 §3.5.1/§3.5.2 `GuestFrameDesc`/`GuestFrameNode`/`search(view)`/`throw_selected`；06 §3.7 生成/登记、`foreign_eligible`/`call_filter`/`throw_selected`、删除 `raise_foreign`；07/06 都用 `FaultRecord`/`GuestExceptionView`。**B1**：06 `call_filter` 四参（06 §3.3.2 L464、§3.7.1 L541、§3.7.2 L548、§4.2 L763）vs 07 三参 view（07 §3.5.1 L417）。**B3**：06 用 `guest_dispatch_search`，07 只定义 `search`（07 L697）；06 §4.2 的 `GuestFrameDesc` 也有四参。 |
| **07↔05** thread state/栈/线程边界 | **closed（N6 文档项）** | 05 §3.10/§4.1.2 `eh_state*`/`fault_state*`；07 §3.7.1 放 `fault_state*`；PTD 经 11 accessor；05 §3.6/07 §3.3.5 不跨 switch；05 §4.5-6 仍列“EhThreadState/ThreadExceptionState 同一对象？”为待确认，但 06 §4.4/07 §3.7.1 已定不同对象/槽（05 应关闭）。 |
| **07↔03** FaultSite/state thunk | **closed** | 03 §4.1 `FaultSiteDesc`/`GuestStateSnapshot`/`StateThunkDesc`/`HostPcMapSource`/`HostPcRange`；03 §2.3.4/§4.2/§5.4；07 §4.1 消费；host PC 最终表由 03 出映射源、12 补齐；P0-1 是实验 gate。 |
| **07↔08** GuestExceptionView/PTD | **closed** | 07 §4.1 `GuestExceptionView`；08 §3.8/§4.5/§4.6 引用 07 类型，不定义 `ForeignRecord`/`FaultInfo`；PTD 经 11 accessor，默认 N 下 08 不碰。 |
| **07↔10** 异常边界 / 终止 | **partial（B4）** | 10 G7/§5.3 引 07 `FaultRecord`/`GuestExceptionView`/`terminate_guest_fault`/`guest_unhandled`；同线程传播/异线程终止与 06/07 一致；10 不造 fault 类型。**B4**：10 §4.4 L43/L676/L1216/L1239 仍写“07 非搜索终止入口待确认”；07 §4.1 现在提供 `guest_trap(TrapKind::Other, ea, site_id)`/`guest_terminate(record, why)`（A7），10 应选其一并写死。 |
| **07↔11** translator/PTD/EH runtime | **closed** | 07 FB-D4/§3.7.1 选 A（11 C5/11-D3），PTD `+0x80` 经 11 accessor；11 §3.2.2/§3.9 `_set_se_translator` T、`__CxxThrowException` R(06)、`_CallSETranslator`/FindHandlerForForeignException R(06)；07 §4.6 的 A/B 已按 11 选 A 关闭；EH runtime 06 拥有。 |
| **07↔12** Mode/退出码 | **closed** | 07 FB-D5 `FaultPolicy` 是 12 `Mode` 投影；FB-D7/§6.2 0/2/3/4；12 §5.3 同表、`exit_kind`/`category` 与 07 `origin` 分离；A19 `CheckPolicy`/`FaultPolicy`/Mode 同投影；A28 对齐。 |
| **08↔06** type_match / exception_ptr | **partial（B2）** | 06 §2.7/§3.2.4/§3.8 调 `rtti::type_match`，`td_equal` 仅 `operator==`/规格；08 §3.2.1/§3.2.2 canonical；08 §3.3.1/11 §3.2.2 `___TypeMatch` R(08)；A23 `__ExceptionPtr` 独立对象、`raise_cxx_from_record` A32。**B2**：06 传 `handler.pType`/称其为 HandlerType.pType；08 的 `ht` 是 HandlerType*，`rd32(ht+4)` 取 pType。 |
| **08↔10** EncodePointer | **closed** | 08 §3.5.1 编码 ThrowInfo 数据；10 G16/§3.11(a)/§5.6：32 位不透明、数据/函数、仅函数进 02 表；02 §4.2/§4.2.2；A27。 |
| **08↔11** `___TypeMatch` R(08) / ExceptionPtr | **closed** | 11 §3.2.2 `___TypeMatch` R(08)；08 §3.3/§4.5 helper canonical；11 §3.2.2/§3.6.2 `__ExceptionPtr` 启动 T/条件 R(08)、`current_exception` N gate；A13/A23。 |
| **08↔12** host RTTI 关闭 | **closed** | 12 B7/§3.4.2 `/GR-`/`-fno-rtti` + 符号检查；08 §3.10 要求；12 §1.5/§4.3 消费 `RttiModuleManifest`/`ExceptionPtrSiteTable`；A18。 |
| **09↔11** MathEntry→CrtRoute | **closed** | 09 §1.4/§2.6/§4.2 `MathEntry` canonical；11 §0.2 C6/§3.2.3/§4.7 由 `recommended_route`/`impl`/`errno_policy` 映射五值；`FpRoute` 与五值同步；A31。 |
| **09↔06/07** FP 异常 | **closed** | 09 §0/§4.2；06 §2.9/§3.3.3/§3.3.4；11 §3.2.2/§3.2.3；07 §2.3.3/§3.6；A17：`__XcptFilter` owner=11+09+06，`__except1/2` M1 R(09)/不生成，`___set_fpsr_sse2` per-owner。 |
| **09↔01/10/12** CpuFeature/编译合同 | **closed** | 09 §3.8/§4.3 唯一定义 `CpuFeature`/`IsProcessorFeaturePresent(10)=1`；01 L9/§2.8/§3.8 消费、不复制；10 G17/§4.3 转发；12 B7/§3.4.2 FP 合同（含 helper/runtime）；A14/L6。 |
| **10↔01/02/04/05/06/07/08/11/12** catalog/handles/thread/异常/Format/scope | **closed（主）、B4/旧名残留** | 10 G2/G4/G5/G7/G10/G11/G15/G16/G17/G18 与 01 L5/L8/L14、02 §3.4/§4.2.2、04 §4.5、05 §3.7/§4.2、06 §3.10、07 §3.9、08 §3.5.1、11 §3.4/§4.8、12 §4.3 对齐；A7/A8/A10/A16/A24/A25/A27/A28/A29 均落地。残留 B4 与 10 §4.4 旧 `CrtArgReader`/同步提醒（§4）。 |
| **11↔01/02/03/04/05/06/07/08/09/10/12** CrtAbi/CrtManifest/PTD/FLS/route | **closed** | 11 §3.1/§3.2.2/§3.10/§4.1/§4.4/§4.5/§4.7/§4.9；01 L1/L8；02 §4.2.2；03 §3.8/§4.4；04 §3.4/§4.4；05 §3.10/§4.1.2；06 §3.9/§4.6；07 §3.9/§4.6；08 §3.2/§3.6; 09 §2.6; 10 G11/§3.4; 12 §4.3/§6.2；A6/A10/A12/A13/A17/A21/A24/A26/A31 均落地。 |
| **12↔全部** 08/10/11 输入、Mode/checks/exit/ModuleScope | **partial（文档项）** | 12 §1.5/§2.1/§2.7/§3.3.1/§3.4.1/§5.3/§8.1 已接入 08/10/11 输入、`Mode`/`CheckPolicy`、0/2/3/4、`ModuleScope`、`GuestEnvProfile`、pin/验证；**残留** 12 §1.5 L109 `HostFnRef`、§4.4 旧 `AbiDesc`/`VarArgSpan` 待确认；默认 `ModuleScope`（AGERC in/out）待用户/父级；`T6/T7/T8` 成本边界已明。 |
| **01↔05** FS/GS/PEB | **closed** | 01 L12/§3.10/§4.1：PEB 归 01、05 只存 handle、不要求 05 建 FS/GS；05 §1.2/§3.9.2/§4.1.2/§4.5-12 同；03/06 `fs:0` 识别/丢弃；A3。 |
| **03↔02** ABI | **closed** | 02 §2.4.2/§4.2 消费 03 `AbiFacts`；03 §4.1 `AbiFacts`、`stack_base_model`/`frame_unknown`；03 `CallPlan` 归 03 内部；A5/A7。 |
| **04↔10** handles | **closed** | 04 §4.5 `HandleRef acquire/release`、`HandleKind` 无 `Module`、`Other`+`ObjectKind`；10 G4/§3.5 消费；01 L4；A8。 |
| **10↔09** CpuFeature/IsProcessorFeaturePresent | **closed** | 09 §3.8/§4.3 唯一定义；10 G17/§3.11(a) 转发；01 L9 消费；A14。 |

**未闭合的接口项汇总**：B1（06/07 `call_filter`）、B2（06/08 `type_match` 第一参）、B3（`search`/`guest_dispatch_search`）、B4（10/07 exit3 非搜索终止）、以及 §4 的 docs/字段/旧名残留。**没有发现新的 decisions/协议级互斥。**

---

## §4 stale references / 旧接口名残留

> “旧 4096”“可选 FormatService”“08/10/11 未产出”“12 旧占位”在主体文本中已清；下面列**仍存在的残留**（逐条给位置/建议）。

| # | 位置 | 残留 | 建议 |
|---|---|---|---|
| R1 | `10 §4.4-10` L1295 | 仍写 `arg_area`/`CrtArgReader`；11 A7/§4.8 已明确删除/降级 `CrtArgReader`，11 风格为 `FormatService::format_a(CrtFormatRequest)`、`CrtFormatRequest.arg_area` | 改为 `CrtFormatRequest.arg_area`（+可选 `slot_count`）；删除 `CrtArgReader` 字样 |
| R2 | `10 §4.4-10` L1299 | “11 当前正文仍可见 format 内核可选共享/旧 4096 护栏……需 11 作者同步” | 11 已按 A24 改完；删除该“提醒”（或改成“已同步”），避免误读 |
| R3 | `10 §4.4-11` L1305 | “12 当前正文仍有 08/10/11 未产出/占位及缺 shim catalog 生成步骤……需 12 作者同步” | 12 已按 A18 改完；删除该“提醒”（或改成“已同步”） |
| R4 | `10 §4.4-10`/header L43、§5.4 L676、§5.6 L1216、§4.3 L1239 | “07 的非搜索 shim 终止入口（10 未实现 API→exit 3）待 07 确认” | 07 §4.1 已提供 `guest_trap(TrapKind::Other, ea, site_id)`/`guest_terminate(record, why)`；10 选择其一并写入 §4.4/§5.4；保留“10 不造 fault 类型” |
| R5 | `12 §1.5` L109 / `§4.3` L637 | `ShimDecl` 输入仍列 `HostFnRef`；10 `ShimDecl` 现为 `host_fn: HostFn`（10 L230–234），并明确旧 `HostFnRef` 拆为 `HostFn`/`InvokerFn`（10 L995） | 改为 `HostFn`（或 `HostFn`+`InvokerFn`）；不要继续使用已拆的 `HostFnRef` |
| R6 | `12 §1.5` L109 / `§复核修订` L18 / `§4.3` L637 | 待确认仍写“`AbiDesc`/`VarArgSpan` 按 A7 改 02 canonical” | 10/11 已改（10 aliases、11 删除 `VarArgSpan`/`CrtArgReader`）；改为“已按 A7 统一，保留最终字段名待 02/12” |
| R7 | `05 §4.5` 第 6 项 / 复核修订 L22/L498 | “`EhThreadState`（06）与 `ThreadExceptionState`（07）是否同一对象/共享投影仍待 06/07 确认” | 06 §4.4 已写“`EhThreadState` 不是 `ThreadExceptionState` 的别名”、07 §3.7.1 已有独立 `fault_state*`；05 关闭该待确认（保留两个槽）。 |
| R8 | `03 §7.9` L757 | “12 §12.8 口径” | 应为 `AGENTS.md §12.8`；模块 12 无 §12.8 |
| R9 | `10 §3.6` L631 / `§7` L1391 | “05 §3.6.7” | 05 §3.6 是 9 条，无 `.7` 子标题；改为“05 §3.6 第 7 条” |
| R10 | `10 §4.4-11` L1299 附近 | “FormatService 最终类型名/字段（当前 11 的 `CrtFormatRequest`/`crt_format_v` 或最终 `FormatService`）” | 11 §4.8 L1254 已给出 `CrtFormatRequest`；10 可定名/定字段，不再列为“待确认/未定” |
| R11 | `10 §4.3` L1239 / `§4.4` L1282 | “07 非搜索 shim 终止入口”另见 R4；`raise_exception`/UEF/`RaiseException` 入口以 07 为准 | 07 §4.1 已定义 `guest_trap`/`guest_terminate`/`fault_bridge_raise`/`terminate_guest_fault`；10 按 07 名称统一 |
| R12 | `10 §4.4-10` L1295 | 仍写 `FormatService` 的“最终类型名/字段”待定 | 与 11 对齐 `FormatService`/`CrtFormatRequest`（可保留“字段细节由 11/12 落”） |

> 说明：R1–R3、R5–R6、R10、R12 是**旧名/旧待确认**；R4/R11 是**07/10 终止入口未选**（B4）；R7 是**05 的可关闭待确认**；R8/R9 是节名格式。没有发现“08/10/11 尚未产出”“旧 4096 是 guest 合同”“可选 FormatService”等原 review-b stale 的正文残留（旧 4096/可选共享只在“旧实现/非合同”语境出现）。

---

## §5 decisions 对齐

| 决策/口径 | 结论 | 证据/新问题 |
|---|---|---|
| D1 平台同等 | **通过** | 07/08/09/10/11/12 均两端；12 §6.4 不把 macOS x64/Rosetta 当必需；A30 平台 flags。 |
| D2 shim 不透传 | **通过** | 10 G1/§3.11；09 §3.8 `CpuFeature` 不查宿主；08 §3.10；07 §2.1 禁止宿主 SEH/TEB；11 §3.4 F 转发 host libm 是 D9 允许的数值实现（非 Win32 透传）。 |
| D3 RTTI 直接支持 | **通过** | 08 主方案 T 路线；06/11 配合；A6 已把 `___TypeMatch` 固定为 R(08) helper，`type_info::operator==` T；B2 是调用参数问题不是决策问题。 |
| D4 线程只 DSound+WinMM | **通过** | 05 §3.7/§3.13、10 G5/§3.13、07 §3.7.2/§4.4、08 §3.6、11 §3.9、12；DShow async 不在范围；A16 `CreateThread`/MsgWait 已分工；WinMM 回调栈在 05。 |
| D5 标准 x86 ABI + 特判 | **通过** | 02 §2.4/§2.4.9；10 G3；11 §3.11；A7 canonical ABI；03 `CallPlan` 内部；无“按 .c/IDA 猜签名”。 |
| D6 无 oracle / 已知路径 / 不全状态比较 | **通过** | 07 §6.1、08 §6.1、09 §6.2、10 §6.1、11 §6.1、12 §6.1/§6.7；12 未恢复旧语义指纹；无“旧实现是 oracle”。 |
| D7 IAT 编译期已知 | **通过** | 01 L5、02 §3.4/§4.2、10 G2/§3.2、12 §2.3/§4.3；A11 合成值由 02 发号；运行期注册只留动态目标。 |
| D8 EFLAGS helper 内部 | **通过** | 02 §2.4.6/`HelperAnnotation`；03 §3.5/§5.1；09；11；不在业务 ABI。 |
| D9 FP 口径 | **通过** | 09 M1、47/3、PC=53/64、UB、`IsProcessorFeaturePresent(10)=1`；11 M1；12 B7 编译合同；A14 `CpuFeature` 唯一来源。 |
| D10 旧代码复用但不继承旧假设 | **通过** | 07 §7.2、08 §7.4、09 §7.3、10 §7.2、11 §7.3、12 §7.3 均有硬清单；10 不继承旧 4096/旧 shim；A7/A8/A24 等重述。 |
| D11 x87→double | **通过** | 09 §3/§5；11 §3.2.3/§4.7；12 B7；`_strgtold12_l` R(09)（M17）。 |
| D12 真线程 | **通过** | 05 §3.7/§3.8；10 G8/G12；A16；WinMM runner/回调边界写入 05/10。 |
| D13 AGERC 延后、不默认纯 stub | **通过（默认 scope 待用户）** | A29/12 `ModuleScope`；01 L13；10 G18；11 §2.6/§5.1；shim-only 由 01/10 回答 21 导出（非默认 stub）；本轮 AGERC 是否 in-scope 由父级/用户定（不违反 D13；12 §4.3/§8.1 仍列待确认）。 |
| Stage0/Full | **通过（S0-6 待用户）** | A30/T-EH 与 `-fno-exceptions` 已对齐；A12 `NormalExitSpecialOverride` 数据唯一；A13 Keep/Stub；A17 M1；A23 `__ExceptionPtr` 独立；A25 shim 边界；08/12 host RTTI 关闭；06 §3.11 loader 边界。S0-6A/B 仍待 06/用户（非接口互斥）。 |
| no oracle / threads / shim / fixed base / signature / FP M1 / FLS / AGERC / cost | **通过** | 见上；12 成本更新为 30–53、08 8–19、12 T6/T7/T8 边界（M18）；10 的 W0–W12 与 12 W1–W17 已区分（N18）；未见重复相加。 |
| 新问题 | **无新的 decisions 违反** | B1–B4 是接口/签名/终止入口；R1–R12 是旧名/stale；不影响 D1–D13。 |

---

## §6 结论：是否可进入实现 / 阻塞项 / 最终确认动作

### 6.1 可以按模块并行实现吗？

- **可以，按模块并行；但 06/07/08 的搜索/类型匹配联调需要先修 B1–B3。**
  - **可先开工**（接口主项已闭合，按各模块切片）：**01、02、03、04、05、09、10、11、12**。其中 03 的 `AbiFacts`/`FaultSite`、09 的 `MathEntry`、12 的 08/10/11 输入均已落地；03/10/12 的 R1–R12 是文档清理，不阻挡架构实现。
  - **可先做非依赖切片**：06 的 Stage 0 正常帧/清理/`NormalExitSpecialOverride` 数据；07 的 Stage 0 fault 捕获/终止；08 的 RTTI 数据识别/启动 exception_ptr/非 catch 匹配切片。
  - **暂缓联调**：06/07 的 descriptor 搜索、06/08 的 `type_match` catch 循环、07/08/11 的 `guest_dispatch_search` 调用点——先落 B1–B3；否则 06 的 `call_filter` 类型错误、06 的 `type_match` 参数错误会造成实现级错误。
  - **不可跳过**：P0-4（搜索/SEH4 顺序）、P0-1（SSA CONTEXT 可恢复性）、A19 的 Full checked 策略实测、05 的 W1–W17（win64）是工程可行性 gate；它们不是新接口缺口，但决定 Full/Stage0 的验收结论。

### 6.2 仍需修的阻塞项（按优先级）

| 优先级 | 项 | 归属 | 需做什么 |
|---|---|---|---|
| P0 | **B1** 06 `call_filter` 四参 vs 07 三参 | 06→07 | 06 §3.3.2/§3.7.1/§3.7.2/§4.2 统一为 `int call_filter(void* frame_ctx, uint16_t rec, const GuestExceptionView&)`；07 §3.5.1 保持权威；删除 06 自有的四参 struct 版本。 |
| P0 | **B2** 06 `type_match` 第一参 | 06→08 | 06 改传 **HandlerType***（`handler`/`handler_type_ea`），不再传 `handler.pType`；或 08 提供 `type_match_td(pType,ct,ti)` 并让 06 只调它。06 §2.7 L169/§3.2.4 L404/§3.8 L580 文字同步；新增“06 不把 TD 当 HandlerType*”。 |
| P0 | **B3** `search` vs `guest_dispatch_search` | 07（或 06/08/11/12） | 07 §4.1/§4.2 增加 `guest_dispatch_search(view)` 别名（推荐，最小改动）；或 06 §3.2.1/§3.7.2、08 §3.7/§4.5、11 §4.9、12 的调用改名 `search(view)`；A1 的法定义是 `search(view)`。 |
| P1 | **B4** 10 的 exit 3 非搜索终止入口 | 10/07 | 10 §4.4/§5.4/§6/§8 选 `guest_trap(TrapKind::Other, ea, site_id)`（或 `guest_terminate(record, why)`）并删除“待 07 确认”；07 §4.1 已提供包装。 |
| P1 | **R1–R12 文档残留** | 10/12/05/03 | 10 删 `CrtArgReader`/旧同步提醒（R1–R3/R10/R12）、改用 07 终止入口（R4/R11）；12 `ShimDecl` 改 `HostFn`、清 `AbiDesc`/`VarArgSpan` 旧待确认（R5/R6）；05 关闭同对象待确认（R7）；03/10 节名（R8/R9）。 |
| P2 | **用户/父级未决** | lead/用户 | S0-6A/B；`ModuleScope` 本轮默认（AGERC 是否生成）；`current_exception` G/H；M2 是否投入；Win64 参考编译器/LTO/预算/构建树。不阻塞 Stage 0 之外的设计，但会影响验收范围/Stage 0 正常退出。 |
| P2 | **工程 gate** | 05/07/09/12 | P0-1/P0-2/P0-3/P0-4、W1–W17、`T-FP/T-EH/T-RTTI/T-SOURCE` 探针、A19 的 Full checked 实测；先做最小切片，结果决定 Full/fallback。 |

### 6.3 建议的最终确认动作

1. **06 作者先修 B1/B2**（两处局部签名/参数语义），**07 加 B3 别名**（或 06/08/11 统一改名）；回读 06 §2.7/§3.2.4/§3.3.2/§3.7/§3.8/§4.2 与 07 §4.1/§4.2、08 §3.2.1/§3.2.2。
2. **10 作者修 B4**，并清 R1–R4/R10–R12；**12 作者修 R5/R6**；**05 关闭 R7**；**03 改 R8、10 改 R9**（文档卫生）。
3. **父级/用户**确认 S0-6A/B、`ModuleScope` 默认、`current_exception` G/H、M2、预算/工具链/LTO；把结果写进各自 `待确认` 的关闭条，不新开第二套枚举。
4. 对 B1–B4 做**一次文档级交叉核对**（06↔07/08、10↔07、12↔10/11/08）后冻结接口；随后按模块并行实现；P0-4/P0-1 与 W1–W17 按 07/05 的 harness 先跑，未跑写 `blocked`，不宣称 Full 通过。
5. **不要**把本次“B1–B3 未修”当作可接受的“实现细节”：它们会让 06 的 filter 调用/类型匹配与 07/08 的实际语义不一致；在修完前不得签“搜索/匹配接口已冻结”。

### 6.4 最需解决的与已闭合的（最终清单）

**最需解决**：B1（06 `call_filter`）、B2（06 `type_match` 第一参）、B3（`search`/`guest_dispatch_search`）、B4（10 的 exit3 非搜索入口），再清 R1–R12 文档残留。

**已闭合**：
- **A2/A3/A4/A5/A8/A9/A10/A11/A12/A13/A14/A15/A16/A17/A19/A20/A21/A22/A23/A24/A25/A26/A27/A28/A29/A30/A31/A32**（A12 的 S0-6、A29 的默认 scope 属用户/父级未决；A29 机制已闭合）。
- **原 H1/H5/H6**；**原 M1–M22**（M12 默认 scope、M16 最终字段是实施/父级项，不是互斥）；review-b N/S 主项（N2/N6 仅残留 12 字段/05 待确认旧文，R1–R12）；review-a L1–L6。
- **A1/A6/A7/A18 的架构/主裁决已落地，但其接口文字分别为 partial（B1/B3、B2、旧名、10 提醒）**；修完 B1–B3/R1–R12 后即可升为 fixed。
- **D1–D13、Stage0/Full、no oracle、threads、shim、fixed base、signature、FP M1、FLS、AGERC scope、cost** 均通过；无新的 decisions 违反。

---

## §7 复核方法与收口

- **读取**：`RESOLUTIONS.md`（A1–A32）、本报告前稿 `review-b.md`、`review-a.md`（重点 L1–L6 与 01–06 接口条目）、更新后的 `07`–`12`（§0/§3/§4/§5/§8/复核修订章）与 `01`–`06` 的接口/待确认/复核修订章；`decisions.md`、`summary.md`、技术方案按需核对。
- **方法**：文本对账 + 只读 grep/节号核对（`call_filter`、`type_match`、`search/guest_dispatch_search`、`CrtArgReader`、`HostFnRef`、`Pending`/“未产出”等）；不重做核实、不重写设计、不运行构建/测试/CTest/mutation、不 commit、不起子代理。
- **收口**：只新增 `review-b-post.md`；未改 `01`–`12`、`RESOLUTIONS.md`、`review-a/b.md`、归档/方案/代码/README/语料。复核前工作树已有 `M docs/05-redesign/2026-12-17-lift-verification/fp-persistent.md`、`M docs/05-redesign/README.md`（非本次产生）及未跟踪的设计目录；本次结束后 `git status --porcelain` 仅应多出本文件（设计目录内新增 `review-b-post.md`）。
- **边界**：本报告是文档接口验证，不是需求/实现验收；P0-1/P0-4/W1–W17/FP 跨端矩阵仍需实验。S0-6A/B、默认 `ModuleScope`、`current_exception` G/H、M2、预算/工具链/LTO 仍由父级/用户裁决；本报告不替其裁决。
