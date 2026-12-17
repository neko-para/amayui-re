# 复核后验证报告 A（`review-a-post`）

> 复核者：独立设计复核 subagent `review-a`（非模块设计作者；只读）。
> 日期：2026-12-17。工作树：`/Users/nekosu/Documents/Projects/amayui-re`，`main`，macOS arm64。
> 对象：`RESOLUTIONS.md`（A1–A32）、`review-a.md`、`review-b.md`（少量参考）、更新后的 `01`–`12` 模块设计。
> 方法：对照 `RESOLUTIONS.md` 与 `review-a.md` 的 H/M/L，逐节核对 `01`–`06` 的新接口/数据模型/Stage0/修订节，抽核 `07`–`12` 的接口/待确认/修订节；用 `rg` 检索旧接口名、旧枚举、stale 措辞和类型定义。未构建、未测试、未起子代理、未改任何模块文档/归档/代码。
> 说明：本报告只判定**设计接口是否闭合**，不重做实现设计；review-b 的 07–12 条目未被逐条重审，只核了与 01–06 接口及 A/B 裁决直接相关的闭合情况。

---

## 0. 结论摘要

### 0.1 计数

| 范围 | fixed | partial | open |
|---|---:|---:|---:|
| A1–A32（执行状态） | **24** | **8**（A1/A2/A5/A6/A8/A14/A18/A19） | 0 |
| 原 review-a H1–H12 | **8** | **4**（H1/H5/H6/H7） | 0 |
| 原 review-a M1–M12 | **9** | **3**（M2/M7/M11） | 0 |
| 原 review-a L1–L6 | **6** | 0 | 0 |

**总体判断**：15 项裁决的架构方向已经落地，绝大多数原冲突已从“两套方案”收敛为“一套模型 + 若干接口字段未对齐”。但**仍有 6 个接口/类型级问题会让实现无法编译或产生错语义**，不能按“已全部闭合”直接开工：`06/07` 的 `GuestFrameDesc::call_filter` 与 `GuestScopeDesc` 参数、`06/08` 的 `type_match` 实参、`04/07` 的 `FaultClass`/`FaultClassification`、`05` 的 `StackDesc` 到 `StackRegion` 的字段映射、`03/07` 的 `state_thunk` 调用约定、`01/02` 的 `ModuleFnDesc` 定义。另有 `07 FaultPolicy` 未定义枚举、`09` A14 值仍列为待决，以及一批 stale 交叉引用。

### 0.2 最需解决的 5 项

1. **`06/07` 描述符链：`call_filter`/`GuestScopeDesc` 仍不匹配（H1/A1，高）**  
   `06 §3.3.2`（L464）、`§4.2`（L763）、`§6.4`（L944）仍写
   `int call_filter(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)`；
   `07 §3.5.1`（L417）写 `int call_filter(void* frame_ctx, uint16_t rec, const GuestExceptionView& view)`，且 `07 §3.5.2`（L449）把整段 `rec`（`GuestScopeDesc` 对象）传给 `uint16_t rec`。两边都声称 A1 冻结，但类型并未统一；07 还重复定义了 06 拥有的 `GuestFrameDesc`/`GuestFrameNode`。

2. **`06/08` `type_match`：06 仍在传 `handler.pType`，08 要的是 `HandlerType*`（H6/A6，高）**  
   `06 §3.2.4`（L404/L419）、`§3.8`（L580）调用 `type_match(handler.pType, ct_ea, ti)`，并在 `§2.3`（L169）明确写“`handler_type_ea` 是 `HandlerType.pType`”；而 `08 §3.2.1`（L202–233）的 `type_match(g32 ht, g32 ct, g32 ti)` 把 `ht` 当 **HandlerType 指针**（`pType@+4`、`adjectives@+0`）。06 的 `EhHandler` 只有 `type_desc`，没有 `HandlerType` 地址字段。按当前文本会从 TypeDescriptor+4 读出错误 pType，并丢失 HT.adjectives 约束。

3. **`04/07` fault 分类类型：两个同名 `FaultClass` 枚举语义不同（H7/A2，高）**  
   `04 §4.3`（L883）`FaultClass {Ok, NullPage, SystemWindow, NotCommitted, Guard, NoAccess, Protection, MisalignedAtomic, HostOutsideArena}` 与 `FaultClassification {cls, origin, Site, region}`（L895–902）；`07 §4.1`（L637）`FaultClass {Guest, Host, StackGuard, Unknown}`，`FaultRecord {fault_class, site: FaultSiteInfo, ...}`（L646–660）。A2 说“04 的 `FaultInfo` 收敛为 `FaultRecord` 内的 `FaultClass`/`FaultOrigin`/`Site` 子结构”，但 07 的 `FaultRecord` **没有嵌入** 04 的 `FaultClassification`，`FaultSiteInfo` 与 04 的 `Site` 字段也不同。两边不可能同时以 `FaultClass` 为同一类型。

4. **`05 ↔ 04` StackRegion 字段映射错误（A8/M2，高/中）**  
   `05 §3.2`（L206）写“`usable_low = StackRegion.base`、`region_low = StackRegion.guard_base`”；`04 §4.2`（L811–817）定义 `StackRegion.base = region_low（guard 起）`、`guard_base = base`、`usable_low = base + guard_bytes`。因此 05 会把 `StackDesc.usable_low`（→ TEB `StackLimit`）设成 **guard 起点**，少算整个 guard。正确映射应为 `region_low = StackRegion.base`、`usable_low = StackRegion.usable_low`。

5. **`03/07` `state_thunk` 调用约定 + `07 FaultPolicy` 定义缺失（A5/H5、A19，中高）**  
   `07 §4.1`（L628）约定 `state_thunk(site_id, GuestStateSnapshot*)`；`03 §4.1`（L603–604）只定义 `void lift_state_thunk_<id>(GuestStateSnapshot*)` + `StateThunkDesc{id, fn_ea, ...}`，没有 `site_id` 形参，也没有 id→fn 的调度函数。  
   另外 `07` 只在 `§3.8`（L586）引用 `FaultPolicy::Stage0_Terminate`，全文没有 `enum class FaultPolicy` 定义；`12` 定义的是 `CheckPolicy`（L450–456），`04` 用的是 `Mode`（§3.4/§4.6）。A19 的“Mode↔CheckPolicy↔FaultPolicy 同投影”还缺一个可编译的公共类型。

> 第 6 项（建议与上 5 项同轮冻结）：`01/02` 的 **`ModuleFnDesc` 没有字段定义**（01 L560/L716、02 L1056 都只引用），`02` 还保留 `declare_root` 而 01 已声明不调用它；01/02 的根注册 API 有两条路径。`FunctionRoot` 已在 01 L295 定义，`ModuleFnDesc` 却不是别名也不是独立结构。

---

## 1. A1–A32 执行状态

> 状态口径：**fixed** = 裁决的接口/归属已在新文本落地且无残留互斥；**partial** = 方向已落地但仍有签名/字段/跨引用残留；**open** = 未落地。  
> “fixed”不表示该模块的全部细节都验证过，只表示本 A 项要求的接口闭合。

| A# | 状态 | 证据 / 剩余 |
|---|---|---|
| **A1** 搜索先于展开 | **partial** | 07 `FB-D2`、`§3.5.1/§3.5.2`、`§4.3/§4.7` 采用；06 `§3.2.1/§3.7` 改为两阶段、06 提供 `GuestFrameDesc`/`throw_selected`。但 `06 §3.3.2`（L464）/`§4.2`（L763）`call_filter(frame_ctx, rec, ep_ea, establisher_ea)` 与 07 `§3.5.1`（L417）`call_filter(frame_ctx, rec, view)` 仍不一致；07 的 search 把 `GuestScopeDesc` 当 `uint16_t rec` 传入；07 仍重复定义 06 拥有的 `GuestFrameDesc`/`GuestFrameNode`（07 L409–420）。 |
| **A2** Fault 记录统一 | **partial** | 04 删除运行期 `FaultInfo`，改用 `FaultClassification`；`FaultSink=void(*)(const FaultRecord&)`；06 删除自有 `FaultInfo`/`ForeignRecord`；08/10 改引 07。**剩余**：04 `FaultClass` 9 值与 07 `FaultClass` 4 值同名异义；07 `FaultRecord` 无 `FaultClassification` 字段；07 `FaultSiteInfo` 与 04 `Site` 字段集不同；04 §4.3/07 §4.1 需冻结一个类型。 |
| **A3** 启动环境 FS/GS/PEB/段 | **fixed** | 01 `L12/§3.10/§4.1` 明确 PEB 归 01、段选择子常量（CS=0x1B、DS/ES/SS=0x23、FS=0x3B、GS=0x0）、不要求 FS/GS；05 顶部 A3、`§3.9.2/§3.10/§4.1` 删除 PEB/FS/GS 声明；07 `§3.4.3/§4.4` 引用 01 常量。 |
| **A4** AGERC 固定基址 | **fixed** | 01 `L2/§2.2/§3.2` 固定 `0x400000`/`0x10000000`、不重定位；04 `§3.2/§3.9/§4.10` 删除“有 .reloc 可重定位”；02 `§3.4.1`、08 `§1.3`、12 同步；04 保留 `.reloc` 事实但明确本版不解析。 |
| **A5** 03 提供机器事实 | **partial** | 03 `§4.1`（L556–606）增加 `AbiFacts`（02 清单字段）、`FaultSiteDesc`、`GuestStateSnapshot`、`StateThunkDesc`、`HostPcMapSource`；02/05/07 引用。**剩余**：`state_thunk` 调用约定未统一（见 A5/H5）；03 的 `HostPcMapSource` 与 07 最终 host PC 表接口只写“12 补齐”，schema 仍待确认（不阻塞接口方向，但需冻结）。 |
| **A6** type_match | **partial** | 06 `§2.7/§3.2.4/§3.8` 改为调 08 `rtti::type_match`，`td_equal` 只用于 operator==/异常规格；11 标 `___TypeMatch` R(08)；08 的 helper 为 canonical。**剩余**：06 的实参仍是 `handler.pType`（TD 地址，不是 HandlerType 地址）；06 `§2.3`（L169）把 `handler_type_ea` 明确定义成 `HandlerType.pType`；06 `EhHandler` 无 `HandlerType` 地址字段。 |
| **A7** ABI 术语/varargs | **fixed** | 02 `§3.1/§4.2.2` 为 canonical；10 `G3/§3.4` 用 `GuestAbi`/`abi_id`/`g32 arg_area`，删除 `VarArgSpan` 使用；11 用 `g32 arg_area`/`slot_count`；12 `§4.3` 对齐。12 仍有 `AbiDesc`/`VarArgSpan` 的 stale 提醒（§4），但不是接口未闭合。 |
| **A8** 句柄/模块句柄/StackRegion | **partial** | 04 `§4.5` 有 `HandleRef acquire/release`、`HandleKind::Other`+`ObjectKind`、删除 Module；10 `§3.5` 消费；01/04 用 `reserveValueRange`/`validateValueRange` 而非页区；04 增加 `reserveStack`/`StackRegion`。**剩余**：05 `StackDesc` 映射把 `usable_low` 错配为 `StackRegion.base`（§0 第 4 项）；04 `StackRegion` 与 05 `StackDesc` 的字段映射需冻结。 |
| **A9** PTD/per-thread 状态 | **fixed** | 01/05/06/07/11 均改为 PTD 归 11/guest CRT；05 `GuestThreadCtx` 有 `eh_state*`/`fault_state*`/`fp_env`；06 `§4.4` 放 `EhThreadState`；07 `§3.7.1` 放 `ThreadExceptionState`；07 `ptd_ea` 经 11 accessor；11 `§4.4` owner/accessor。05 仍把“两个对象还是一个共享投影”列为待确认（`§4.5` 第 6 项），但 06/07 已明确分开；属 05 可关闭的残留条，非接口冲突。 |
| **A10** FLS 导出面 | **fixed** | 01 `L8/§3.10` 默认 `GuestEnvProfile.fls_exports=Present`、4 个 `Fls*` 真实实现；05 提供 FLS 值/回调；10 `§3.9` 按 profile；11 `§3.9.2` 走 FLS/`_freefls`；12 pin/profile。`AbsentXp` 仅显式变体。 |
| **A11** 合成 guest_fn32 | **fixed** | 02 `§3.4.1/§3.4.3` 拥有分配算法/函数表；01 `L5/§3.4` 不自行发号，IAT 绑定取 02 值；04 `§4.2/§4.8` 只保留 `ValueDomain::SyntheticFn` 值域；10 catalog 引用 02；12 校验唯一性/pin。 |
| **A12** NormalExitSpecial | **fixed** | 06 `§2.10.2/§4.1` 定义唯一 `NormalExitSpecialOverride`（`call_ea=0x4123C4`、owner、handler、Stage0 disposition），删除 `ThrowPlan.exit_normal`；11 `CrtCallOverride` 只引用；03 `§3.11/§5.4` 消费；12 验证；01 只接退出接缝。 |
| **A13** StartupExceptionPtrRoute | **fixed** | 08 `§0/§3.5.3/§4.2` 与 11 `§2.3` 定义唯一 `{Keep,Stub}`（默认 Keep）；06 `Stage0Disposition`、01 `has_init_bad_alloc_exception`、12 构建标记均显式派生；06/12 不定义第二枚举。 |
| **A14** CPU 特征单一来源 | **partial** | 01 `L9/§3.8` 改为消费 09、不复制；10 转发；09 `§3.8` 明确 `CpuFeature`/`IsProcessorFeaturePresent(10)=1` 唯一定义；12 `B16` 引用。**剩余**：09 `§4.4` 第 11 项（L757）与 `§8.4` 第 4 项（L987）仍写“最终取值由用户/方案裁决，值仍可裁决”，与 A14 冻结值 1 冲突（见 §4）。 |
| **A15** EH 窗口归属 | **fixed** | 02 `§4.1` 拥有 `EhRef`/`EhWindow`/`EhFuncletDesc` 的发现/owner/parent/alias/非可调用窗口；06 `§1.1/§4.1/§4.6` 只消费并按 EA 关联，06 的 `EhFunctionPlan` 加 `eh_ref_id`/`eh_window_id`，不再重复发现。 |
| **A16** CreateThread/MsgWait | **fixed** | 05 顶部 A16/`§3.7.2/§3.7.4` 重写：10 做 API/参数/错误/handle（经 04），05 做 02 start 解析/ctx/栈/`ThreadControl`；10 先 `prepare`、05 返回 `ThreadControl`、10 返回 handle；10 的 `MessagePort` + 05 的 `ThreadWait` 分工写入。 |
| **A17** FP/SEH4/CRT route | **fixed** | 06 `§2.8/§2.9/§3.3.3`、09 `§3.7/§3.8`、11 `§3.2.2/§3.2.3/§3.10`、07 `§2.3.3/§3.6` 一致：M1 下 `__except1/2`/`__raise_exc*`/`___set_fpsr_sse2` R(09)/不生成；`__XcptFilter` = 11 T(full)+09 码表+06 调用；07 只 record/视图；06 per-owner 表登记 `NotGenerated`。 |
| **A18** stale / 12 集成 | **partial** | 12 `§1.5/§4.3/§4.4/§8.1` 改为“08/10/11 已产出”，接入 `RttiModuleManifest`/`ExceptionPtrSiteTable`/`ShimCatalog`/`CrtManifest`/`CrtResolvedTable`；10/09/11 旧“尚未产出/待出”删除。**剩余**：08 对 01 §4.1/12 的 stale 提醒、09 对 11 表的 stale 提醒、10 对 11/12 的 stale 提醒、12 的 `VarArgSpan`/`AbiDesc` 提醒、03 的“04 还需补”提醒（见 §4）。 |
| **A19** 显式检查/Mode | **partial** | 04 改为 Mode：Full 默认 checked helper，Stage0 可 unchecked，不再有独立 `MemCheck`；03 生成带/无 `Site` 的调用；12 `CheckPolicy` 由 Mode 派生；07 `FaultPolicy` 是 Mode 投影。**剩余**：`07` 没有 `FaultPolicy` 的枚举定义（只在 `§3.8` 用 `FaultPolicy::Stage0_Terminate`）；`04` 用 `Mode`，`12` 用 `CheckPolicy`，`07` 用 `FaultPolicy`，三者缺一个明确的数据映射表/公共类型。 |
| **A20** Loader entry/DllMain 异常边界 | **fixed** | 01 `L11/§5.5`：loader 是普通 host 调用，完整集不 catch、Stage0 terminate；06 `§3.11` 定义完整集/Stage0；12 验证；DllMain 不被 `catch(...)` 吞。 |
| **A21** CrtRoute/EH runtime | **fixed** | 06 `§2.8/§3.2.1/§3.9`：`EhOwnerRoute{T,R,A}`→11 五值（T→T、R→R/F/S、A→Abort）；06 拥有 EH runtime 实现；11 `§3.1/§3.2.2/§3.10/§4.9` 登记 `CrtRoute`/owner，`__CxxThrowException` R(06)。 |
| **A22** SEH4 cleanup/异常对象析构 | **fixed** | 06 `§3.2/§3.3.2` 与 07 `§3.5.6` 一致：`__finally`/正常 cleanup 由 06 T 路线；异常对象析构 host 生命周期 06 唯一 owner；`___DestructExceptionObject` R(06)；07 不另采一套。 |
| **A23** `__ExceptionPtr` 独立对象 | **fixed** | 06 `§2.9`、08 `§3.5.1/§3.5.2`、11 `§3.5`：`__ExceptionPtr` 用 `CT.copyFunction` 独立复制，06 不替它释放；`on_exception_copy/release` 仅 G/H。 |
| **A24** FormatService/1024 | **fixed** | 11 `§3.12/§4.8` 拥有 `FormatService`、`CrtFormatRequest`；10 `§3.4/§3.11/§4.3` 强制调用、1024 上限、`%n` 政策；12 验证。10 仍有“11 当前正文仍写可选共享/4096”的 stale 提醒（见 §4）。 |
| **A25** shim 帧异常边界 | **fixed** | 05 `§3.6/§3.12` 限定“不位于 guest 异常传播路径才可 noexcept”；10 `§3.7/§5.2/§5.3` 与 06/07 统一；06 `§3.10`、07 `§3.9` 使用同一规则；异线程/入口/FLS 终止、Stage0 全 terminate。 |
| **A26** memory helper | **fixed** | 04 `§3.4/§4.6` 为 canonical `mem::rd*/wr*`/`volRd*/volWr*`/`atomic*`/`copy/move/fill`；03 `§3.6/§4.2` 改用 `mem::*`（`_memmove`→move，`_memcpy` 重叠默认 copy/UB）；11 `§3.2.1/§3.3` 使用 04 canonical；03 仍有“04 还需补”stale（见 §4）。 |
| **A27** EncodePointer 值域 | **fixed** | 08 `§0/§3.5.1/§3.10/§4.4`、10 `G16/§3.11(a)`、02 `§2.6/§3.4`：32 位不透明值；只有函数值进 02 表；`__ExceptionPtr` 的 Decode 是数据地址；10 实现 shim。 |
| **A28** exit 2 | **fixed** | 01 `L14/§5.1/§5.2`：启动/pin/配置失败 2，内部不变量 4；07 `FB-D7` 含 2 归属；10 启动错误归 01；12 `§5.3` 0/2/3/4 对齐；构建 0/1/2 另列。 |
| **A29** ModuleScope | **fixed** | 01 `L13/§3.3/§4.3`：AGE 恒在；AGERC 仅 in-scope 生成 03 body；shim-only 由 01/10 回答 21 导出、不默认 stub；10 `§2.4/§3.2/§3.11`、11 `§2.6/§5.1`、12 `§2.3/§4.3` 使用同一 scope；`ModuleScope` 进 pin/验证。 |
| **A30** `-fno-exceptions`/S0-6B | **fixed** | 12 `B8/§3.5/§3.4.2`：普通 Stage0 生成 TU 关闭 host C++ EH；S0-6B 仅显式单函数/TU；Full/可传播异常函数不得 `-fno-exceptions`；`T-EH` 判据是“无 landing pad/异常处理器，不是无 unwind 表”；06 `§3.1.2/§3.6` 对齐。 |
| **A31** CrtAbi/MathEntry | **fixed** | 02 `§4.2.2` 提供 `CrtAbi`→`GuestAbi`/`AbiId`/`CallSiteAbi`/`FunctionEntry` 映射；11 `§4.1`/`§4.9` `CrtEntry.abi_id`/`HostTypeSpec`；03 消费 `CrtManifest`；09 `MathEntry` 为 canonical；11 按 `recommended_route`/`impl`/`errno_policy` 生成五值 route；12 校验。 |
| **A32** `raise_cxx_from_record` | **fixed** | 06 `§3.4.1/§4.3` 定义 `eh::raise_cxx_from_record(g32 record_ea, const GuestExceptionView*)`，并明确默认 N 不提供；07 `§3.5.5/§4.3/§4.6`、08 `§3.6/§4.3`、11 `§3.10` 引用同一入口；07/08/11 在 N 下显式 gate，不再写“若提供”。 |

---

## 2. review-a 的 H1–H12 / M1–M12 / L1–L6

### 2.1 H1–H12

| 条目 | 状态 | 证据 / 剩余（如仍有） |
|---|---|---|
| **H1** 06/07 搜索先于展开 | **partial** | 架构已按 07 模型落地（06 `§3.7`、07 `§3.5`、07 `FB-D2`、A1 否决“仅 host unwinder”）。**剩余**：`call_filter` 参数/arity 两处不一致（06 4 参 vs 07 3 参）；07 search 把 `GuestScopeDesc` 对象传 `uint16_t rec`；07 仍定义自己的 `GuestFrameDesc`/`GuestFrameNode`，与 06 的 L763 类型重复。需 06 拥有类型、07 只引用，或反之。 |
| **H2** 01/05 FS/GS/PEB | **fixed** | A3：01 `L12/§3.10` 提供 PEB/段常量；05 `§3.9.2/§3.10` 不提供 FS/GS、只存 PEB handle；07 `§3.4.3` 消费 01 段常量；01 删除“05 建 FS/GS 视图”。 |
| **H3** AGERC 固定/重定位 | **fixed** | A4：01 `L2`；04 `§3.2/§3.9`；02 `§3.4.1`；08 `§1.3`；12 固定基址；04 只记录 `.reloc` 事实。 |
| **H4** 02/03 `AbiFacts` | **fixed** | 03 `§4.1` 新增 `AbiFacts`，字段覆盖 02 `§2.4.2` 清单（entry_live_in/saved_restored/stack_base_model/frame_unknown/stack_arg_reads/arg_address_taken/normal_returns/exit_writes/tail_targets/call_sites/byval_copy_shape/frame_local_aliases/eh_region/flags_cross_call/address_taken/function_pointer_uses）；02 使用；05 `FramePlan` 是 `stack_base_model` 输入。 |
| **H5** 03/07 FaultSite/state_thunk | **partial** | 03 `§4.1` 已补 `FaultSiteDesc`/`GuestStateSnapshot`/`StateThunkDesc`/`HostPcMapSource`；07 `§4.1/§4.5` 消费。**剩余**：`state_thunk` 形参不一致（07 `state_thunk(site_id, snapshot)` vs 03 `lift_state_thunk_<id>(snapshot)`）；07 未引用 `StateThunkDesc`，需定义 id→fn 调度或让 03 提供 `state_thunk(site_id,…)`。 |
| **H6** 06/08 `type_match` | **partial** | 06 已把泛型匹配从 `td_equal` 改为 `type_match`，08/11 route 已统一（A6）。**剩余**：06 实际实参仍为 `handler.pType`（TypeDescriptor 地址），不是 `HandlerType*`；06 `§2.3` 把 `handler_type_ea` 定义为 pType；`EhHandler` 缺 HandlerType 地址。需 06 存 `handler_type_ea` 并传 HT 指针，或 08 提供显式 `(pType, adjectives)` 重载，二选一并更新 06 `§3.2.4/§3.8/§4.2`。 |
| **H7** fault 记录类型 | **partial** | 04/06/07/08/10 已统一“07 `FaultRecord`/`GuestExceptionView` 是唯一记录”；06 删除自有 `FaultInfo`/`ForeignRecord`，08/10 改引 07。**剩余**：04 `FaultClass`（9 值）与 07 `FaultClass`（4 值）同名异义；04 `FaultClassification` 未嵌入 07 `FaultRecord`；04 `Site` 与 07 `FaultSiteInfo` 字段集不同；需冻结一个权威分类子结构。 |
| **H8** 02/10 VarArgSpan | **fixed** | 02 `§3.1/§4.2.2` 用 `g32 arg_area`（+可选 `u32 slot_count`）；10 `G3/§3.4` 删除 `VarArgSpan` 使用；11 使用 canonical；12 只余文本 stale。 |
| **H9** 04/10 HandleRef | **fixed** | 04 `§4.5` 有 `HandleRef acquire/release`、代际、`HandleKind::Other`+`ObjectKind`、无 Module；10 `§3.5` 消费；04/01 用值域而非页区；`HeapHandle` 即 `HandleKind::Heap`。 |
| **H10** 05/06/07/11 PTD/状态 | **fixed** | A9：PTD 归 11/guest CRT；05 提供 `eh_state`/`fault_state`/`fp_env`；06 放 `EhThreadState`、07 放 `ThreadExceptionState`；07 的 `ptd_ea` 经 11 accessor；11 `§4.4` 是唯一 PTD owner/accessor。 |
| **H11** FLS 导出决定 | **fixed** | A10：01 `L8` 默认 Present；10 `§3.9` profile；05 `§3.9.1/§4.3`；11 `§3.9.2`；12 profile pin；`AbsentXp` 显式。 |
| **H12** 合成 guest_fn32 归属 | **fixed** | A11：02 分配/表；01 IAT 取同一值；04 只值域；10 catalog 引用；12 唯一性/pin。 |

### 2.2 M1–M12

| 条目 | 状态 | 证据 / 剩余（如仍有） |
|---|---|---|
| **M1** 03/04 helper | **fixed** | 04 `§3.4/§4.6` 已补 `atomicOr/And`（32/64）、`atomicAdd64/Xchg64/CmpXchg64`、`CmpXchg{old,equal}`、`volRd/Wr8/16/32/64`、`mem::copy/move/fill`；03 使用 `mem::*`。仅 03 文本仍写“04 还需补/当前只有 vol32”（§4），需清理，不是接口缺失。 |
| **M2** StackRegion | **partial** | 04 `§4.2/§4.8` 已加 `StackRegion{base,guard_base,usable_low,top,host_base,host_top}` 与 `reserveStack`；05 `§3.2` 消费。但 05 的映射把 `usable_low=StackRegion.base`（应为 `StackRegion.usable_low`），会把 StackLimit 降为 guard 起点；修正 `usable_low` 映射即可。 |
| **M3** 05/10 CreateThread/MsgWait | **fixed** | A16：05 `§3.7.2/§3.7.4/§4.2.1` 与 10 `§3.7/§4.4` 分工：10 校验/句柄/返回；05 解析 start/ctx/栈/`ThreadControl`；10 `MessagePort` + 05 `ThreadWait`；prepare→handle→start 回滚顺序；WinMM 用 `GuestCallFrame`+`WinmmFire`。 |
| **M4** `__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` | **fixed** | A17：06 `§2.8/§2.9/§3.3.3` 不再无条件保留；09 `§3.7/§4.2` M1 R(09)/不生成；11 `§3.2.2/§3.2.3` 同步；07 只给 record；`__XcptFilter` owner = 11 T(full)+09 码表+06 调用。 |
| **M5** DllMain 异常边界 | **fixed** | A20：01 `L11/§5.5`；06 `§3.11` 明确完整集不 catch、Stage 0 terminate；12 验证；DllMain 不被 `catch(...)` 吞。 |
| **M6** 02/06 EH 窗口 | **fixed** | A15：02 拥有 `EhRef`/`EhWindow` 发现/归属；06 只消费并按 EA 关联；06 `§4.1` 加 `eh_ref_id`/`eh_window_id`；不再重复发现入口。 |
| **M7** 01/02 根 API | **partial** | 01 `§4.2` 改用 `register_module_functions`/`ModuleFnDesc`/`register_host_function`/`register_alias`/`lookup_fn32`，删除 `declare_root`；02 `§3.4.3` 仍提供 `declare_root`，并把 `register_runtime_target` 作为别名；01 已声明“不调用 `declare_root`”。**剩余**：`ModuleFnDesc` 没有字段定义（01 L560/L716、02 L1056 都只引用；01 另有 `FunctionRoot` L295）；两套根入口（`declare_root` vs `register_module_functions`）由谁消费需冻结。 |
| **M8** S0-6 表示 | **fixed** | A12：06 `NormalExitSpecialOverride` 唯一（`call_ea=0x4123C4`、owner、handler、Stage0 disposition、S0-6A/B 使能）；11 `CrtCallOverride` 引用；03 消费；12 验证；01 接缝；`ThrowPlan.exit_normal` 删除。 |
| **M9** 启动 exception_ptr 表示 | **fixed** | A13：08/11 唯一 `StartupExceptionPtrRoute{Keep,Stub}`（默认 Keep）；01 的 `has_init_bad_alloc_exception` 派生；06 `Stage0Disposition`/12 标记派生；11 不另设 A/B 独立枚举。 |
| **M10** 08/11 `___TypeMatch` | **fixed** | A6：`___TypeMatch` 11 R(08)/08 helper canonical；08 `§3.3.1` 移除 T 列表；11 `§3.10.2/§4.9` R(08)；06 不生成 guest 版本。**注意**：06 调用实参问题归 H6，不是 route 问题。 |
| **M11** 01/09 CPU 特征 | **partial** | A14：01 消费 09、不复制；10 转发；09 `§3.8/§4.3` 唯一来源；12 引用。**剩余**：09 `§4.4` 第 11 项与 `§8.4` 第 4 项仍把 `IsProcessorFeaturePresent(10)` 的“最终取值”列入待用户/方案裁决，与 A14 的固定值 1 不一致；需删除这两条或改为“A14 已定 1”。 |
| **M12** 模块句柄窗口 | **fixed** | A8：模块句柄是值，不是 04 handle 条目；guest 镜像 handle=base；shim 模块 handle 取 04 `ValueDomain::ModuleFake` 值域；01 `ShimHandleWindow` 不再作为页区；04 提供 `reserveValueRange`/`validateValueRange`；10/01 维护值域。 |

### 2.3 L1–L6（全部 fixed）

| 条目 | 状态 | 证据 |
|---|---|---|
| **L1** 05/09 M2 `FpEnvState` | **fixed** | 09 `§3.10/§4.1/§4.4` 定义 M2 状态；05 顶部 L1、`§3.10/§4.1.2/§4.3/§4.5` 增加 `GuestThreadCtx::fp_env` 槽/生命周期，M1 默认空。 |
| **L2** translator/EH runtime ABI | **fixed** | 02 `§2.6.3` 增加 `__CxxThrowException@8`、`_set_se_translator`、translator、UEF、`RaiseException` 等 canonical ABI 条目；06/07/11 引用同一 `AbiId`。 |
| **L3** DShow raw 线程范围 | **fixed** | 07 `§1.3`/`§3.7.2` 明确 DShow 仅在 10 的 `IAsyncReader::Request` 时存在、当前不支持/不在验收范围；05 `§3.13`、10 `G12/§2.6` 同口径。 |
| **L4** prologue/epilogue 归属 | **fixed** | 03 `§3.9/§3.11` 生成帧 shape；06 `§1.2/§2.2/§4.6` 给 `EhEmitPlan`/语义/保弃；03 `§4.4` 关闭“展开主责待定”，明确 03 生成/06 语义。 |
| **L5** Stage0 host unwind 措辞 | **fixed** | 06 `§3.1.2/§3.6/§9.4`、12 `B8/§3.5` 统一：Stage0 生成 TU 关闭 host C++ EH；`T-EH` 判据是“无 landing pad/异常处理器，不是无 `.pdata`/unwind 表”；S0-6B 窄子配置。 |
| **L6** FP 编译合同 helper/runtime | **fixed** | 09 `§3.11/§3.12`、12 `§3.4.2/§3.7/§6.2` 明确 `-ffp-contract=off`/`/fp:precise`、禁 fast-math、无 host `long double` 覆盖生成 TU **和** 09 helper/runtime 编译单元；`T-FP` 覆盖两者。 |

---

## 3. 跨模块接口是否闭合（只查接口/命名/归属）

| 接口对/面 | 结论 | 依据 / 剩余 |
|---|---|---|
| **01↔05** FS/GS/PEB/段常量 | **闭合** | A3：01 `L12/§3.10`；05 `§3.9.2/§3.10`；07 `§3.4.3`；无 05 建 PEB/FS/GS 的措辞。 |
| **06↔07** 搜索先于展开/描述符链/`throw_selected` | **部分闭合（高）** | 模型/`throw_selected`/`foreign_eligible` 已对齐；`call_filter` 4 参 vs 3 参、07 传 `GuestScopeDesc` 给 `uint16_t rec`、07 重复定义 `GuestFrameDesc` 未闭合。 |
| **06↔08** `type_match` | **部分闭合（高）** | 谓词/route 已对齐；06 实际传 `handler.pType`（TD）而非 HandlerType*，06 `§2.3` 还把它定义成 pType；06 `EhHandler` 缺 `HandlerType` 地址字段。 |
| **02↔03** `AbiFacts` | **闭合** | 03 `§4.1` 结构覆盖 02 `§2.4.2` 字段；02 消费；05 `FramePlan` 是 `stack_base_model` 输入；03 `§1.4/§4.3` 写明阶段顺序。 |
| **03↔07** `FaultSiteDesc`/`state_thunk` | **部分闭合（中高）** | `FaultSiteDesc`/`GuestStateSnapshot` 字段已对齐；`state_thunk` 形参/调度未统一（07 `(site_id, snapshot)` vs 03 per-id `(snapshot)` + `StateThunkDesc`）；`HostPcMapSource` 最终 schema 仍待 12。 |
| **02↔10/11** ABI/varargs | **闭合** | 02 `§3.1/§4.2.2` canonical；10 `§2.5/§3.4` 用 `GuestAbi`/`g32 arg_area`/`slot_count`，删除 `VarArgSpan` 真值；11 `§4.8/§3.12` 同 canonical；12 只余 `AbiDesc`/`VarArgSpan` 文本 stale。 |
| **04↔10** `HandleRef`/`HandleKind`/模块句柄 | **闭合** | 04 `§4.5` `acquire/release`、`Other`+`ObjectKind`、删除 Module；10 `§3.5` 消费；模块句柄值域（04 `ValueDomain::ModuleFake`）非页区；04/01/10 口径一致。 |
| **04↔05** `StackRegion`/`StackDesc` | **部分闭合（高/中）** | API/字段已定义；05 `StackDesc` 映射 `usable_low=StackRegion.base` 错（应为 `StackRegion.usable_low`）；`region_low` 可保留 `StackRegion.base`/`guard_base`；修正后闭合。 |
| **05/06/07/11** PTD/线程槽 | **闭合** | PTD 归 11/guest CRT；05 `eh_state*`/`fault_state*`；06 `EhThreadState`；07 `ThreadExceptionState`；07 `ptd_ea` 经 11 accessor；06/07 明确分离。05 `§4.5` 第 6 项“是否同一对象”已由 06/07 文本回答，建议删除。 |
| **01/05/10/11/12** FLS | **闭合** | 01 `L8/§3.10` 默认 Present；05 `§3.9.1/§4.3`；10 `§3.9`；11 `§3.9.2`；12 pin/profile；`AbsentXp` 显式登记。 |
| **01/08/09/10/12** StartupExceptionPtrRoute/CpuFeature/guest_fn32 | **部分闭合（中）** | `StartupExceptionPtrRoute`（08/11→01/06/12）闭合；`guest_fn32`（02→01/04/10/12）闭合；`CpuFeature` 的**归属**闭合但 09 仍把 `IsProcessorFeaturePresent(10)` 值列为待决（A14，M11）。 |
| **06/11/12** NormalExitSpecial/CrtRoute | **闭合** | 06 `NormalExitSpecialOverride`；11 `CrtCallOverride` 只引用；03 消费；12 验证；01 接缝；`EhOwnerRoute{T,R,A}`→11 五值映射已写入 06/11。 |
| **03/04/07/12** 显式检查/Mode | **部分闭合（中高）** | 04 用 `Mode`、12 `CheckPolicy`、07 `FaultPolicy`；04/12/03 的 checked/unchecked 规则已对齐；07 只有 `FaultPolicy::Stage0_Terminate` 引用、无 enum 定义；需冻结公共类型/映射（`Mode`→`FaultPolicy`/`CheckPolicy`）。 |
| **10/11** `FormatService`/`wsprintfA` | **闭合** | 11 `§3.12/§4.8` 拥有 `FormatService`/`CrtFormatRequest`；10 `§3.4/§3.11/§4.3` 强制调用、1024、`%n`；12 验证；10 仍有“11 旧文本”stale 提醒。 |
| **04/10/11** memory helper | **闭合** | 04 `§3.4/§4.6` canonical；11 `§3.2.1/§3.3` 使用 `mem::copy/move/fill`；03 使用 `mem::*`；03 仍有“04 还需补”stale 提醒（04 已补）。 |
| **01↔02** 根/函数表/`ModuleFnDesc` | **部分闭合（中）** | root API 名称/归属大体对齐（01 `register_module_functions`、02 提供同名）；但 `ModuleFnDesc` 无字段定义；02 仍保留 `declare_root` 与 01 的“不调用 declare_root”并存，两条根路径需收敛。 |

---

## 4. stale references（更新后残留）

> 以下不是设计冲突，而是修订后仍指向旧文本/旧接口/旧状态的引用。建议由 owner 清理，不阻塞主接口冻结，但会误导实现。

| # | 位置 | 问题 | 建议 |
|---|---|---|---|
| **S1** | 08 `§4.5`（L711）、`§4.1`（L725）、`§9.2` 第 5 项 | 仍写“01 §4.1 目前写‘08 无直接接口’，需补接口行”；01 已增加 08 行（`01 §4.1`） | 删除/改为“01 已提供 08 行；保留 `StartupExceptionPtrRoute`/固定基址/`ModuleScope` 等要求”；§9.2 第 5 项同步关闭。 |
| **S2** | 08 `§1.2`（L47）、`§4.5` 行 09（L718） | 仍写 `__XcptFilter` 归 `07/09`；A17/07/09/11 已定 owner = 11 T(full)+09 码表+06 调用，07 只 record/视图 | 改为 A17 归属；08 不拥有/不定义 disposition。 |
| **S3** | 09 `§1.3`（L209）、`§4.4`（L755）、`§8.1`（L996）、`§9.1`（L1068/L1078）、`§9.3`（L1089） | 仍写“11 现表写‘仅标签/不可达’需改”“需 11 更新”；11 已把 `0x4E82DC` 标 R(09)、`_strgtold12_l` 整链 R(09) | 改为“11 已对齐（11 `§3.2.3/§3.7`）”；删除“需 11 更新”的剩余项；09 的 `MathEntry` 映射仍可保留待实现。 |
| **S4** | 09 `§4.4` 第 11 项（L757）、`§8.4` 第 4 项（L987） | 仍把 `IsProcessorFeaturePresent(10)` 的**最终取值**列为待用户/方案裁决；A14 已定 `CpuFeature`/值 1 由 09 唯一定义 | 删除“值仍可裁决”，改为“A14 已定 =1；如未来修改需显式裁决”；与 01 `L9`/10/12 一致。 |
| **S5** | 10 `§4.4`（L1299）、（L1305） | 仍写“11 当前正文仍可见 format 可选/旧 4096；需 11 同步”“12 当前正文仍有 08/10/11 未产出；需 12 同步”；11/12 已修订 | 删除这两条跨模块同步提醒；改为引用 11 `§3.12/§4.8` 和 12 `§1.5/§4.3` 当前实现；10 仍可保留自身接口待确认。 |
| **S6** | 12 `§1.5`（L110）、`§4.4`（L637） | 仍写“`AbiDesc`/`VarArgSpan` 按 A7 改 02 canonical”；02/10 已用 `GuestAbi`/`g32 arg_area`，`VarArgSpan` 已删除 | 删除 `AbiDesc`/`VarArgSpan`，改为“10 的 `GuestAbi`/`AbiId`/`arg_area` 已对齐 02 §4.2.2”。 |
| **S7** | 03 `§3.6`（L352/L355）、`§4.2`（L638）、`§4.4`（L658/L699/L824/L919/L988） | 仍写“04 当前只有 volRd32/volWr32，03 需要 8/16 版”“04 还需补 atomicOr/And/vol8/16”“04 待补”；04 `§3.4` 已提供 8/16/32/64 volatile、`atomicOr/And` 32/64、`atomicAdd64/Xchg64` | 删除“待补/还需补”，改引 04 `§3.4/§4.6`；顺便统一 `atomicCmpxchg32`（03）与 `atomicCmpXchg32`（04）大小写，或让 03 用 04 名字。 |
| **S8** | 05 `§1.4`（L31）、`§4.5`（L510）、`§8` 末尾/§4.5 item 6（L870 附近） | 仍把 `EhThreadState` 与 `ThreadExceptionState` 列为“两个对象还是共享投影待 06/07 确认”；06 `§4.4`/07 `§3.7.1` 已明确两个独立对象 | 删除待确认项；05 只保留“两个槽、两种生命周期”的事实。 |
| **S9** | 11 头部（L9） | “接口以各自 `§4/§9` 的复核修订版为准”；02/05 的修订在头部而不是 §9（05 顶部、02 顶部；12/01/03/04/06/07/08/09/10 有 §9 或修订节） | 改为“以各模块头部‘复核修订’/§9 为准”，避免读者找不存在的 §9。 |
| **S10** | 01 `§4.2`（约 L703–708）、`§4.4`（L1056 附近） | 仍写“04 的 `reserveValueRange`/`validateValueRange` 具体 API 名待 04 对齐”“02 typed entry/DllMain wrapper 名称/`ModuleFnDesc` 最终形状待冻结”；04 已用 `reserveValueRange`/`validateValueRange`，名称可关闭；`ModuleFnDesc` 字段仍未定义 | 值域 API 名称改引 04 `§4.2`；`ModuleFnDesc` 需在 01/02 真正定义字段（不是仅关闭名称）。 |
| **S11** | 10 `§4.4`（L43/L45/L1295 附近） | 仍把 11 `FormatService` 的“最终类型名/字段”与 `CrtFormatRequest` 列为待确认；11 已提供 `FormatService`/`CrtFormatRequest` 接口草图 | 10 改成消费 11 当前 `FormatService`（字段可在实现时补齐）；避免 10 自造第二套 format 接口。 |
| **S12** | 12 `§4.4`（L649） | 仍把“07 `FaultPolicy` 与 Mode/CheckPolicy 同投影的最终接口”列待确认；实际缺少 07 `FaultPolicy` 枚举定义 | 由 07 定义 enum/或由 12 提供 `CheckPolicy`→`FaultPolicy` 映射，写进公共头；否则保留为接口冻结项（不只是文字）。 |

**关于“11 说 02/09 尚不存在”**：更新后的 11 已把头部基线改成 `01–12`，未找到该原句；残留的是上述 S9 的 `§4/§9` 引用约定。`10`/`12` 的“尚未产出”已在正文中删除，但 `10` 的“跨模块同步提醒”仍在（S5），属于同一类残留。

---

## 5. decisions 对齐（D1–D13、Stage0/Full、no oracle、threads、shim、fixed base、signature、FP M1、FLS、AGERC scope）

| 决定/口径 | 结论 | 说明 |
|---|---|---|
| **D1 平台同等** | 通过 | 01–12 均保留 win x64/macOS arm64 同等；12 的 MSVC 参考档是工具链，不是平台优先级；05/07/12 保留两端 W/P0 矩阵。 |
| **D2 shim 不透传** | 通过 | 01/04/10/12 的接口与 `T-SOURCE`；10 `G1/G13`；04/05 只把宿主作为内部 facility；未见把宿主 Win32 结果当 guest 语义。 |
| **D3 RTTI 直接支持** | 通过 | 08 T 路线；11/06/12 host RTTI 关闭；A6 后 `___TypeMatch` R(08)/helper canonical；无宿主 RTTI 泄漏。 |
| **D4 线程只 DSound+WinMM** | 通过 | 05 `§3.13`/10 `G12`；07 已把 DShow 标为条件/不支持；WinMM 回调栈 05/10/07 一致；MF/ConcRT 门控。 |
| **D5 标准 x86 ABI+特判** | 通过 | 02 `§2.4`；10 `§2.5`；09/11 helper 特判；A7 后 10/11 用 02 canonical；无 `.c`/IDA 真源。 |
| **D6 无 oracle/不作完全一致比较** | 通过 | 01–12 均保留“不设 oracle/存档已知路径/不做完整状态比较”；12 `KnownPath` 不是默认 CTest；06/07 用注入/夹具。 |
| **D7 IAT 编译期已知** | 通过 | 01 `L5/§3.4`；02 `§3.4.3`；10 `G2`；12 pin；A11 后合成值唯一来源 02；运行时只留动态目标。 |
| **D8 EFLAGS helper 内部** | 通过 | 02/03/09/11 均保留；业务 ABI 不纳入跨函数 flags；`__CIsqrt` 链只 `HelperAnnotation`。 |
| **D9 FP 口径** | 通过（A14 值待清理） | 09 M1/m2 选项、x87→double、47/3/`__ftol2*`、`IsProcessorFeaturePresent(10)=1`；01/10/12 与 09 `§3.8` 一致。**仅 09 的“最终值待决”残留（A14 partial）**；M1/M2 仍是用户选项，但 A17 默认 M1。 |
| **D10 旧实现复用不继承旧假设** | 通过 | 01–12 保留“不继承”章/旧假设清单；未见 `%st`/canonical/派发表/旧 TLS 共享作为新前提；04 的 fixed 简化显式登记。 |
| **D11 x87→double** | 通过 | 09 `§0/§3.5/§3.10`；03/11/12 一致。 |
| **D12 真线程** | 通过 | 05/10 真线程；04 内部锁；未恢复 GIL/单令牌；DShow 仅条件。 |
| **D13 AGERC 延后/不默认 stub** | 通过 | 01 `L13/§3.3/§4.3`；10 `G18/§2.4`；11 `§2.6`；12 `ModuleScope`；A29。AGERC 固定基址、无重定位（A4）。 |
| **Stage0 vs 完整集** | 基本通过 | A12（正常退出）、A13（启动 exception_ptr）、A17（M1 异常路径）、A30（host EH 编译）已落地；Stage0/Full 互斥、不静默降级。**仍待用户裁决 S0-6A/B**；A19 的 `FaultPolicy` 枚举/映射需补。 |
| **no oracle** | 通过 | 01–12 无 oracle；12 的判据不是“到达某屏”；06/07/08/09/11 的探针都声明不是整机 oracle。 |
| **threads（DSound+WinMM）** | 通过 | 05 `§3.7/§3.8`；10 `G5/G8`；07 `§3.7`；DShow 条件；`CreateThread`/`MsgWait` 按 A16。 |
| **shim（不透传）** | 通过 | 10 `G1/G2/G9`；01/04/12；D2。 |
| **fixed base** | 通过 | A4；01 `L2`；04/02/08/12 同步。 |
| **signature** | 通过 | A7/A31；02 `§2.4/§4.2.2`；10/11 引用同一 `AbiId`；06/08 的 `type_match` 实参是残余（H6），不是签名分类口径。 |
| **FP M1** | 通过 | 09 M1 主；A17 默认 M1；`IsProcessorFeaturePresent(10)=1`；PC=53/64、UB、47 pair、3 nearest、`__ftol2*` 与 12 编译合同。 |
| **FLS** | 通过 | A10；默认 Present、AbsentXp 显式；01/05/10/11/12 profile/pin。 |
| **AGERC scope** | 通过 | A29；01/10/11/12 `ModuleScope`；固定基址；D13 不默认 stub；`ModuleScope` 默认仍需用户选。 |

**新发现的口径问题（不是 D 违反）**：
- **A14 值 open（09）**：09 `§4.4/§8.4` 仍说 `IsProcessorFeaturePresent(10)` 最终值可裁决；建议删除，以 A14 的 1 为准。  
- **A19 缺枚举**：07 使用 `FaultPolicy::Stage0_Terminate` 但未定义；04 用 `Mode`、12 用 `CheckPolicy`。这不是 D 违反，是接口定义缺口。  
- **A2 的 `FaultClass`**：04/07 同名异义，属于 A2 的未完成部分；实现前必须统一。  
- **H6 的 `type_match` 实参**：属于 A6 的未完成部分；不改变 D5 的“标准 x86 优先”口径，但会影响 catch 语义。

---

## 6. 结论：是否可进入实现 / 阻塞项与建议

### 6.1 现在可以直接并行的模块

接口已基本闭合、可按现有文档开工的模块：

- **01 装载/启动**：A3/A4/A10/A11/A28/A29 已落地；仅 `ModuleFnDesc` 需与 02 冻结（M7）。
- **04 内存/arena**：A2 的 04 侧、A8 的 handle/value range、A19 的 Mode 已落地；需等 07 统一 `FaultClass` 后改一行类型。
- **08 RTTI/exception_ptr**：A6/A9/A13/A23/A27 已落地；只需清理对 01/12 的 stale 提醒（S1）。
- **09 FP**：A14/A17/A31 已落地；清理 A14 值 open（S4）与 11 表 stale（S3）。
- **10 shim**：A7/A8/A10/A16/A24/A25/A27/A28/A29 已落地；清理 11/12 同步提醒（S5）。
- **11 CRT/STL**：A6/A9/A10/A13/A17/A21/A23/A24/A26/A31 已落地；清理头部 §9 引用（S9）与 03/09 同步项（S3/S7）。
- **12 build/validation**：A18/A19/A28/A29/A30/A31 已落地；清理 `VarArgSpan`（S6），补 `FaultPolicy` 映射（S12）。

### 6.2 需要先修再开工的阻塞项（按优先级）

**必须冻结后才能让 06/07/08 开工（高）**

1. **P1 — 06/07 `GuestFrameDesc`/`call_filter`/`GuestScopeDesc`**  
   - 06 是类型 owner：冻结 `call_filter(void* frame_ctx, uint16_t rec, const GuestExceptionView& view)`（或明确 4 参版本）；07 search 必须传与签名一致的 rec 索引，而不是 `GuestScopeDesc` 对象；06 的 `GuestScopeDesc` 要有稳定 `rec`/handler id 字段；07 删除重复的 `GuestFrameDesc`/`GuestFrameNode` 定义，只引用 06。
   - 验证：`06 §3.3.2/§4.2/§6.4`、`07 §3.5.1/§3.5.2/§4.3` 四处同时修改。

2. **P2 — 06/08 `type_match` 实参**  
   - 06 在 `EhHandler`/`HandlerType` 表保存 `handler_type_ea`（HandlerType 地址），调用 `type_match(handler_type_ea, ct_ea, ti)`；或由 08 提供接受 `(pType, adjectives)` 的显式重载并让 06 调用。删除“`handler_type_ea` 是 `HandlerType.pType`”的表述；更新 `06 §2.3/§3.2.4/§3.8/§4.2` 与测试夹具（`bad_alloc`/`SE_Exception`/`Command_ShowMessage_Exception` 等）。

3. **P3 — 04/07 `FaultClass`/`FaultClassification`**  
   - 选一个权威分类：建议 04 的 9 值保持为 `FaultClassification.cls`（命名可为 `FaultDetail`），07 的高层 `FaultClass {Guest,Host,StackGuard,Unknown}` 改名 `FaultKind` 或由 `FaultOrigin` 取代；07 `FaultRecord` 显式嵌入/持有 04 `FaultClassification`（或 04 `Site` 并入 07 `FaultSiteInfo`）。两边共享头文件生成；不要保留两个 `enum class FaultClass`。

4. **P4 — 05 `StackDesc` 映射**  
   - 05 `§3.2` 改为 `usable_low = StackRegion.usable_low`，`region_low = StackRegion.base`，`top = StackRegion.top`，`host_base = StackRegion.host_base`；`host_top` 用 `StackRegion.host_top`（或已有公式）。验证 `StackLimit`/`GetCurrentThreadStackLimits`/win64 TEB 三字段。

5. **P5 — 03/07 `state_thunk` + 07 `FaultPolicy`**  
   - 二选一：07 用 `StateThunkDesc{id, fn_ea}` 按 `state_thunk_id` 调 `fn_ea(snapshot)`；或 03 提供 `state_thunk(uint32_t site_id, GuestStateSnapshot*)` 调度器。07 在 `FaultSiteDesc` 中已有 `state_thunk_id`，建议前者。  
   - 07 定义 `FaultPolicy`（Stage0_Terminate/Full_Bridge 等）或改为直接消费 12 `CheckPolicy`；04/03 的 `Mode` 与 12 `CheckPolicy` 写映射表，避免三套名称无定义。

**建议同轮冻结（中）**

6. **P6 — 01/02 `ModuleFnDesc`/根 API**：定义 `ModuleFnDesc` 字段（或宣布 `ModuleFnDesc = FunctionRoot` + 名称/why 扩展）；01/02 只保留一条 root 注册路径：`register_module_functions(ModuleFnDesc)` 为主，`declare_root` 标为 02 内部构建期 API 或删除；01 的“不调用 declare_root”与 02 的兼容别名一致。
7. **P7 — 05 `EhThreadState`/`ThreadExceptionState`**：05 删除“同一对象/投影”待确认；06/07 已经分开。保留两个槽/两个独立生命周期即可。
8. **P8 — A14**：09 删除“最终值可裁决”，冻结 `IsProcessorFeaturePresent(10)=1`；A14 的所有权/值在所有引用处一致。

### 6.3 建议的最终确认动作

1. **Lead/owners 开一张 1 页“接口冻结补充单”**（或直接在 `RESOLUTIONS.md` 追加 A33+），只列 P1–P6 的最终签名/枚举/字段；六个 owner（06/07/08/04/05/03/01/02）逐条签字。不要在聊天里“默认按各自文档开工”。
2. **先修 P1–P3**（06/07 描述符、06/08 `type_match`、04/07 fault 类型），再允许 06/07/08 开始实现；**P4/P5/P6** 可在模块开工前并行冻结（05/03/01/02）。
3. **清理 stale（§4）**：由各 owner 单独提交（不改 A 裁决）：08（S1/S2）、09（S3/S4）、10（S5）、12（S6）、03（S7）、05（S8）、11（S9）、01（S10）、10/12（S11/S12）。这些不改变设计，但应在实现前完成，否则容易按旧接口编码。
4. **P0 去风险**：06/07 的 P0-1/P0-4（描述符链/`call_filter`/`type_match`/`FaultClass` 夹具）先做小切片；03/07 的 state_thunk 最小原型（6 个反例 EA）与 05 的 StackDesc 字段测试先做，再开完整集。
5. **最终验收口径**：仍按 D6（无 oracle、存档已知路径、不做完整状态比较）；A1/A2/A6 的接口闭合应以**共享头文件能编译 + 接口字段一致**为准，不以“文档都写了同一句话”为准。

---

## 7. 复核方法与引用

- 已读 `RESOLUTIONS.md` 全文（A1–A32、B、C）；`review-a.md` 的 H/M/L 与 §0 摘要；`review-b.md` 的 §0/§3（stale 清单）/相关 §1 标题，用于对照其旧条目是否被 A/B 覆盖。
- 逐节核对 `01`–`06` 更新后的：范围/数据模型/接口/Stage0/复核修订节（01 §9、03 §9、04 §9、05 顶部修订、06 §9；02 顶部修订与 §4.2.2）。对 `07`–`12` 核对 §4 接口表/§9 或顶部修订/`待其他模块确认`；对 A1/A2/A5/A6/A8/A14/A18/A19 等跨模块争议做重点交叉检索。
- 用 `rg` 检索了：`FaultClass|FaultClassification|FaultInfo|FaultRecord|FaultSiteInfo`、`call_filter|GuestFrameDesc|GuestScopeDesc|throw_selected`、`type_match|handler_type_ea`、`state_thunk|StateThunkDesc`、`StackRegion|StackDesc|usable_low`、`ModuleFnDesc|declare_root|register_module_functions`、`VarArgSpan|AbiDesc`、`StartupExceptionPtrRoute`、`NormalExitSpecial`、`FaultPolicy|CheckPolicy`、`尚未产出|未产出|待出|待 11|需 11` 等。
- 本报告只做设计文本核对；**没有**构建/测试/CTest/mutation，**没有**改任何模块文档、归档、方案、代码。起始未提交改动（`fp-persistent.md`、`docs/05-redesign/README.md`）保持原状；本次只新增 `review-a-post.md`。

**一句话给父级**：15 项 A 裁决方向已基本落地，但 `06/07` 描述符 `call_filter`、`06/08` `type_match` 实参、`04/07` `FaultClass`/分类子结构、`05` StackDesc 字段映射、`03/07` `state_thunk` 与 `07 FaultPolicy` 枚举是当前 5 个“实现前必冻结”的接口；01/02/04/08/09/10/11/12 可先并行，06/07/08 需先修 P1–P3，05 需先修 P4，03/07 需先修 P5；stale 引用由各 owner 在实现前清理。
