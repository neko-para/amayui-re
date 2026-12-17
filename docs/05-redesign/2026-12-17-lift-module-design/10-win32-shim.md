# 10 · Win32 shim 架构（识别 / ABI / 注册 / 句柄 / 回调 / 平台实现）

> 模块：`10-win32-shim` · 日期：2026-12-17 · 状态：**设计**（只读产出，不是实现）
> 前提：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（下称“方案”）·
> `docs/05-redesign/2026-12-17-lift-verification/`、`decisions.md`、`summary.md`（下称“核实”）；
> 依据：`01-loader-modules-startup.md`、`02-function-abi.md`、`03-instruction-codegen.md`、`04-memory-arena.md`、
> `05-stack-threads-tls.md`、`06-eh-seh.md`、`07-fault-bridge.md`、`08-rtti-exceptionptr.md`、`09-fp.md`、
> `11-crt-stl-runtime.md`、`12-build-validation.md`（均已产出，按当前修订版引用）；
> `RESOLUTIONS.md`（A1–A32）、`review-a.md`、`review-b.md`。
> 执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（AGE）、`corpus/assets/agerc/AGERC.DLL`。
> 标签：**`[已核]`** = 核实报告/本设计补读的直接事实；**`[推断]`** = 由已核事实推出；**`[待核]`** = 需运行期/别的模块/实验确认。
> 本文件只写设计；不改归档、方案、代码、语料、构建产物。本文只覆盖 **Win32 shim 架构**；PE 装载/启动（01）、
> 函数发现/ABI 签名（02）、指令生成（03）、内存/句柄表（04）、线程栈/TLS/PTD（05）、EH/SEH（06）、
> hardware fault/translator（07）、RTTI（08）、FP（09）、CRT/STL（11）、构建管线（12）只写接口与待确认。
> 接口术语以各模块当前设计为准；跨模块裁决见 §复核修订与 §4.4 `待其他模块确认`。

---

## 复核修订（2026-12-17，按 `RESOLUTIONS.md` A1–A32 与 `review-a.md`/`review-b.md`）

本小节记录本次对 `10` 的修订；正文相应处已同步（标 `[已落]` = 已在正文落实；`[待确认]` = 仍待父级/跨模块确认）。

| 条目 | 裁决/要求 | 本次处理（位置） | 仍待确认 |
|---|---|---|---|
| **A7**（review-a H8、review-b H4、N1；最新澄清） | 02 拥有 canonical ABI 术语：`GuestAbi`/`AbiId`/`HostTypeSpec`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock`；10 的 `AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef` 改为别名/映射。**guest 自定义 varargs/T** 仍用 `g32 arg_area`（+可选 `u32 slot_count`），禁止 `VarArgSpan`/host `va_list` 当 guest `va_list`；**host-owned varargs 例外**：`wsprintfA` 直接是 host C++ 变参入口 `int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`；生成调用点把每个 guest 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 两槽），shim 用 host `va_list` 读 `u32` 槽后按格式串重建；**不走 guest `arg_area`/guest `va_list`**；函数表标 `host-varargs`（不能套固定 `InvokerFn`；只在按需物化时存在）；**当前 68 个可见点（61 direct + 7 IAT）全部折叠且无调用外 IAT 读/取址 → 不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；`ShimCatalog` 保留 host-varargs 契约（未来数据读/取址/未知间接时由 02 按需物化/建表）；12 生成头区分 guest-varargs 与 host-varargs | [已落] §0 G3；§2.5；§3.2；§3.4；§4.1/§4.2；§4.4；§6；§7；§9 | 02/03/11/12 对 host-varargs 入口的最终头/字段名（机制已定，§4.4） |
| **A8**（review-a H9、review-b M10、N15） | 10 消费 04 的 `HandleRef acquire/release`；`HandleKind` 采用 04 内核枚举 + `Other` + `ShimObject::ObjectKind` 二层（不半途两套）；**模块句柄不是 handle-table 条目**（01 模块表/值域；`HandleKind::Module` 已删）；模块假句柄是 `reserveValueRange` 非页区 | [已落] §2.4/§3.2/§3.5；§4 数据模型；§7 | `ObjectKind` 与 04 `Other` 的冻结枚举/二层类型（§4.4） |
| **A10**（review-a H11、review-b M6） | **默认 `GuestEnvProfile.fls_exports=Present`：4 个 `Fls*` 导出并真实实现**（05 值/回调、11 `_freefls`、01 启动答案、12 pin）；XP/缺 FLS 只作**显式 `AbsentXp` 变体**（11 TLS fallback/PTD 释放差异）；10 不得同时把“必须导出”和“XP absent”当默认 | [已落] §3.9；§3.12；§6；§8.1（U2 关闭） | 仍需 01/05/11/12 同步 profile 字段（**已由各模块设计改写**） |
| **A11**（review-a H12、M7） | **02 拥有函数表与合成 `guest_fn32` 命名空间/确定性分配算法**（`alloc_synthetic_fn_value`/`register_host_function`）；01/04 只给保留值域与校验；**10 的 `ShimCatalog` 引用 02 值，不自行发号**；**按需物化时** 01 IAT、02 表、10 catalog 同值；**全部折叠且无数据读/取址/未知间接时不分配/不写槽/不建表**；12 校验唯一性/pin 与 `IatSlotPlan` | [已落] §3.2；§4.1/§4.2/§4.3 | 02 分配器/值域接口最终签名（§4.4） |
| **A16**（review-a M3、review-b M21、N5） | **10：Win32 API/参数校验/错误码/经 04 创建线程句柄/返回 handle**；**05：02 start 解析、`ThreadControl`、ctx/栈/生命周期**；顺序 05 `prepare` → 10 handle → 05 `start`+回滚；`MsgWaitForMultipleObjects`/线程端口：10 的 `MessagePort`/消息服务负责队列+唤醒，05 只负责 `ThreadWait` 阻塞/唤醒接入 | [已落] §3.7；§3.11(b)；§4.2；§4.4 | 接口名/字段与回滚错误码映射由 05/10/12 对齐 |
| **A18**（review-b H6） | 删除“02/08/09/11/12 尚未产出”；10 读现有 02/08/09/11/12 并对齐；10 的 `ShimCatalog`/headers 是 12 的输入/生成物（`ShimDecl`→catalog/headers/wrappers） | [已落] 头部；§3.2；§4.3；§4.4；§8.4 | 12 的 `ShimCatalog` 生成步骤字段/落点由 12 补齐 |
| **A24**（review-b M5、M6；最新澄清） | **11 拥有 `FormatService`，10 的 `wsprintfA` 强制调用**；`wsprintfA` 是 host C++ 变参入口（A7 例外），**1024 字符上限**（旧 4096 护栏不是合同）；`%n` 政策由 10 合同写明（默认不支持/拒绝）；`_sprintf_s`/`_printf` 按标准且固定 T（见 A35）；**`FormatService` 输入改为 host 槽/`va_list`（10 从 host varargs 读），不再强制 guest `g32 arg_area`**；11 实现、12 验 | [已落] §3.4；§3.11(a)；§4.2；§4.3；§4.4；§6；§9 | 11/12 最终 host 槽读取器/`va_list` 字段名（机制已定，§4.4） |
| **A25**（review-b M7） | 完整集**同线程可传播 guest 异常的 shim 帧**不得 `noexcept`/`catch(...)`、必须可展开；异线程/线程入口/FLS 边界终止；Stage 0 全 terminate；`ShimBoundary` 与 06/07/05 一致；API/句柄/线程合同 Stage 0 不缩水 | [已落] §3.7；§5.2/§5.3；§5.4 | 具体 shim 帧分类清单由实现/12 审阅（§4.4） |
| **A27**（review-b M9、N16） | `EncodePointer`/`DecodePointer` 是 32 位不透明值，可为数据（`ThrowInfo`）或函数（`GetProcAddress`）；**只有函数值进 02 函数表**；`__ExceptionPtr` 的 Decode 是 guest 数据地址，不得被 02 解析/调用；10 说明与 02/08 一致 | [已落] §2.2；§3.11(a)；§5.6；§6；§7 | 编码实现恒等 vs cookie 由 10 定（08 可接受恒等） |
| **A28**（review-b M11） | 构建 0/1/2；运行 0 正常 / **2 启动/pin/配置失败（01）** / 3 guest trap/terminate / 4 host 内部失败；10 的 fatal/guest-visible 失败按 01/10 分层；12 的 0/2/3/4 与 07/10 对齐；B4 的 exit 3 用 07 `guest_trap`/`guest_terminate` | [已落] §3.9；§5.6；§6 | 无（B4 已定；guest `TerminateProcess` 映射仍按 07/12） |
| **A29**（review-b M12） | 12 根集合按 `ModuleScope` 参数化；**shim-only 时 AGERC 导出由 01/10 回答，不生成 03 body**；D13 延后不能默认 stub；10 catalog 按 scope 暴露 AGERC 导出 | [已落] §2.4；§3.2；§3.11(i)；§4.4 | 本轮 AGERC 是否 in-scope 由父级/01/12 定（§8.1） |
| **A33**（T4 例外审批） | T4 不是默认/兜底，只对 02/03/12 批准清单中的站点（site_ea/function_ea/owner/reason/evidence/abi_id）生成；默认清单为空；T2/T3 不匹配走 T3/trap，禁止自动降级 T4；10 的 `wsprintfA` 68 个可见点均静态 direct/IAT = **T1**，不请求/不生成 T4；10 不定义 T4 审批类型 | [已落] §3.2；§3.4；§4.2；§4.4；§5.1；§9 | 无（T4 清单归 02/03/12；10 无 T4 站点） |
| **A35（D14）** | **`_sprintf_s`/`_printf` 保持 T**（guest CRT）：调用点 guest `g32 arg_area`/guest `va_list`，不调用 `FormatService`；10 不实现/不转它们的 host varargs；`FormatService`/host 槽/`va_list` 只服务 `wsprintfA` 等 host-owned 入口；guest varargs 6 个/252 点 + `_sprintf_s` 365 + `_printf` 5 = **622** guest varargs 调用点；`wsprintfA` 68 host | [已落] §1.3/§1.4；§2.5；§3.4；§4.2/§4.3/§4.4；§6；§9 | 无 |
| **A1/A2/B3/B4**（review-a H7、review-b H1/N4） | 唯一 fault 记录/视图/搜索为 07 的 `FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`；04 的 `FaultInfo` 收敛为分类子结构、`FaultSink=void(*)(const FaultRecord&)`；06 不再有自有 `FaultInfo`/`ForeignRecord`；**10 不构造/定义任何 fault 类型**，只引用 07 记录/视图与 07 终/raise API；10 的 exit 3 非搜索路径使用 `guest_trap(TrapKind::Other, ea, site_id)` / `guest_terminate(record, why)`（07 已提供，不再待确认） | [已落] §3.7；§3.9；§4.2/§4.3；§5.2/§5.3/§5.6 | 无（07 的 B4 已冻结） |
| **A12/A13**（review-a M8/M9、review-b M22） | `NormalExitSpecial` call-site override（0x4123C4）唯一数据项归 06，11/03/12 引用；`StartupExceptionPtrRoute {Keep,Stub}`（默认 Keep）唯一来源 08/11，01/06/12 派生；**10 不定义/不重复 enum**，只在 `GetMessage` 返回 0/`ExitProcess`/`EncodePointer` 等 shim 接口处提供边界 | [已落] §3.9；§5.4；§4.4 | 10 只做 shim 边界；Stage 0 S0-6A/B 仍待用户/06 |
| **A14**（review-a M11、M15③） | **09 拥有 `CpuFeature` 与 `IsProcessorFeaturePresent(10)=1` 唯一定义**；01 启动消费并记录；**10 的 shim 仅转发**，不复制固定答案/不查宿主 CPU | [已落] §3.11(a)；§4.2/§4.3；§4.4 | 无 |
| **A18/H6、review-b M5/M6/M7/M9/M10/M11/M12/M21** | stale refs 清除、12 集成、FormatService/FLS/exception boundary/Encode/handles/exit 2/AGERC scope/CreateThread/MsgWait 均按 A 系列落实 | [已落] 本表各行与 §3/§4/§5/§7 | 见 §4.4/§8.1 |
| **review-b H1/H6** | fault 记录统一引用 07（10 不造类型）；12 读取 08/10/11 设计、新增 shim catalog/headers 生成输入（10 提供 `ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec`） | [已落] §4.3；§3.2；§4.4 | 12 的 `ShimCatalog` 生成无 10 侧更多字段时由 12 定义 |
| **review-a M5/M9/M11/M12/M13**（M13 同 review-b M13 关于 06/09 的 FP route，不属 10 语义；10 只转发 09/11） | 10 不定义 `__except1/2`/`__XcptFilter`/FP route；`IsProcessorFeaturePresent` 转发 09；`NormalExitSpecial`/`StartupExceptionPtrRoute` 不重复；FLS/句柄/CreateThread 见上 | [已落] §4.4；§5；§8.1 | FP route 由 06/09/11（不在 10） |

**仍待确认**（详见 §4.4/§8.1）：02 的 `HostTypeSpec`/invoker/typed-trampoline 最终字段和 `register_host_function`/合成值 API 签名；04 的 `ObjectKind` 枚举/`HandleRef` 细节；05 的 `ThreadPrepareRequest`/`MessagePort`/`ThreadWait` 具体字段；02/03/12 的 `host-varargs` 入口标记/头字段及 10/11/12 的 host 槽读取器/`va_list` 字段名；12 的 `ShimCatalog` 生成物落点/退出码/ModuleScope 开关；01 的 `GuestEnvProfile` 启动字段（FLS/段选择器）；用户/01 的 OS profile（XP/Win7/…）与 AGERC scope。**已关闭**：07 `guest_trap`/`guest_terminate`（B4）；11 `FormatService` 接口（`format_a(CrtFormatRequest&)`）。

**未处理/不属本次 10 的修订**：① 实现代码、构建、测试、commit（本轮只改设计）；② 06/07/08/09/11/12 文档中与本表对应的同步修改由各模块作者做（10 只按其当前接口对齐，未改他模块）；③ 12 `ShimCatalog` 生成落点、01 OS profile/`ModuleScope` 选择尚未冻结，已列待确认；④ `A1/A2` 的 fault/搜索实现归 06/07（10 只引用，不实现）；⑤ `A14` 的 `CpuFeature` 值/FP 细节归 09（10 只转发）；⑥ `A12/A13` 的 `NormalExitSpecial`/`StartupExceptionPtrRoute` 数据项归 06/08/11（10 不定义）；⑦ `A24` 的格式化内核/`_sprintf_s` 实现归 11（10 只强制调用）；⑧ `A29` 的 AGERC 是否 in-scope 由父级/01/12 决定（10 只按 scope 回答）；⑨ DShow 只支持同步 `Length/SyncRead`、不调 `Request`/不建 async pin（已按 D4/05/07/12 对齐；movie 音频/首版 D3D9 能力子集仍待切片）；⑩ 旧 AOT 的复用只是设计级评估，实际逐文件改造/复制在实现阶段按 §7 重新论证。

---

## 0. 关键设计决策（速查）

| # | 决策 | 依据 / 指向 | 主要消费方 |
|---|---|---|---|
| G1 | **所有 guest 可见 Win32 接口由 shim 实现，不透传宿主系统**（两端皆然）。宿主组件（Win32/DShow/WinMM/User32/GDI/COM/注册表/字体/时间）只是 shim 内部设施，不是 guest 语义来源。 | D2；核实 `context.md`；方案 §1.10 | 全模块、12 |
| G2 | **静态 IAT：编译期目标解析、按需物化**；`10` 提供完整 `ShimCatalog`（模块/导出/序号/ABI/实现/trap/absent），`01` 只按 `IatSlotPlan.materialize_value` 写槽、`03` 对静态调用直接生成 host 调用。**合成 `guest_fn32` 由 02 按需分配**（`alloc_synthetic_fn_value`），10 catalog 只**引用**；按需物化时 01 IAT、02 表、10 catalog 取同一值；12 校验唯一性/pin 与 `IatSlotPlan`。**当前 `wsprintfA` 68 点全部折叠、无调用外 IAT 读/取址 → 不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 仍保留为契约（未来数据读取/取址/未知间接时 02 可按需建表，不套固定 `InvokerFn`）。**正常路径不需要运行期目标注册**（见 §3.2）；运行期 `register_host_function`/`register_runtime_target` 只留给将来真正未知的动态目标。 | A11/A7/A33/D7；`01` L5/L6；`02` §3.4.3；`abi-signature.md` §1.4；用户最终 IAT 口径 | 01、02、03、12 |
| G3 | **shim 是真正的 host ABI 函数**，参数由 `02/03` 按 guest ABI 降到 host 值；**不读 guest 寄存器/栈**，不再有旧 `ShimCall::u32(i)` 那套。术语统一到 02：`GuestAbi`/`AbiId`/`HostTypeSpec`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock`；10 的 `AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef` 只作别名/映射（A7）。**guest 自定义 varargs/T canonical 是 `g32 arg_area`（+可选显式 `u32 slot_count`）**，guest 自定义/T 不使用按值 host 结构/`VarArgSpan`/host `...`；**host-owned varargs 例外**：`wsprintfA` 直接是 host C++ 变参 `int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`，生成点把 guest 4 字节槽作 host `u32` vararg（64-bit/double 两槽），shim 用 host `va_list` 读槽后重建，不走 guest `arg_area`/guest `va_list`（A7/A24；§3.4）。 | A7/A24；方案 §1.2/§1.5/§1.10；`abi-signature.md` §1.3/§1.4 | 02、03、12 |
| G4 | **句柄走 `04` 的 handle table，且只经 `HandleRef acquire/release` 持有**（04 新增；close/use 竞态安全）；`HandleKind` = 04 内核枚举 + `Other`，10 的对象种类用 `ShimObject::ObjectKind` 二层；`10` 不另开第二份句柄真源。**模块句柄不是 handle-table 条目**（01 模块表/值域）。COM 对象**不是句柄**：对象与 vtable 在 guest arena（`04` 堆）里，槽是 32 位 `guest_fn32`，宿主状态在 host 表里，guest 看不到 host 指针。 | A8；`04` §3.8/§4.5/§4.8；`review-r4-calls.md` D2；方案 §1.10 | 04、02、01 |
| G5 | **回调按线程规则分三档**：① 同线程回调（WndProc / Enum / COM / DShow guest vtable / 线程内消息）**不切栈**，走真正的 host 调用；② 只有 WinMM TimeProc 是异线程回调，由 `05` 的 WinMM ctx/栈承载；③ `CreateThread` 入口/FLS 回调由 `05` 处理。**host-only 线程永不调用 guest**。 | D4；`05` §3.6/§3.8；核实 `threads.md` §0；`cost-fault-bridge.md` §2.5 | 05、02、06、07 |
| G6 | **消息/窗口的 host 事件不直接进 guest**：host 窗口/输入设施只把事件放进 guest 线程的消息队列；WndProc 只在拥有该窗口的 guest 线程上、由 `GetMessage/PeekMessage/DispatchMessage` 等路径调用。跨线程 `SendMessage` 用同步队列，不切栈。 | D2；核实 `threads.md` §1.1.2；`05` §3.6 | 05、windows 子系统 |
| G7 | **异常边界（A25）**：完整集**同线程可传播 guest 异常的 shim 帧**必须可展开、不得 `noexcept`、不得 `catch(...)` 吞；异线程/线程入口/FLS 边界捕获后终止；Stage 0 全 terminate。**host 异常（`std::bad_alloc`、库错误、shim bug）绝不能被 guest `catch(...)` 接住**；shim 边界捕获 host 异常并按 4 号宿主内部失败/服务失败处理；永不把 host 异常变成 guest 异常。guest 异常族/fault/terminate 的记录/搜索/终止入口**唯一引用 07 的 `FaultRecord`/`GuestExceptionView`/`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`**；10 不定义 `FaultInfo`/`FaultRecord`/`ForeignRecord`。 | A2/A25；方案 §1.6；`06` §3.10；`07` §3.9/§4.1；`05` §3.6 第 6 条 | 06、07、12 |
| G8 | **真线程、无全局令牌/GIL**。`10` 的 shim/对象必须按每对象锁/服务锁/线程局部状态实现；不得持锁调用 guest 回调或阻塞等待；`last_error`/TLS/FLS 等 guest 可见每线程状态以 `05` 的 `GuestThreadCtx` 为真源。 | D4/D12；`05` §3.7/§3.9；`04` §3.10 | 04、05 |
| G9 | **错误语义按 Win32 文档**：API 失败返回文档规定的失败值并设 `LastError`（按每 API 的 `LastErrorPolicy`）；**不是**“无效句柄一律 abort”。但**目标 OS 存在、我们未实现**的 API ⇒ 已登记的 trap，调用即响亮失败；**目标 OS 不存在** ⇒ 文档失败（NULL/0 + 126/127 等）。未知动态名/模块 = 文档失败 + 一次性响亮诊断，不是静默 no-op。见 §2.4、§5。 | D2/D6；`decisions.md`；旧 “invalid handle loud trap” 不继承 | 全部 |
| G10 | **guest 可见环境是固定 profile，不是宿主查询**：OS 版本、代码页/locale、CPU 数、系统目录、显示模式、时区、按键/光标状态、字体集、模块导出面都来自 `GuestEnvProfile` 数据表；两端同一份。**启动/装载字段（`fls_exports`、guest 段选择子、PEB/启动常量）归 01 拥有/固化（01 §3.10）**，10 拥有 OS/代码页/CPU/显示/时间/字体/导出面等字段；profile 具体取值（XP/Win7/…）待用户/01 确认（见 §3.12、§8.1）。**默认 `fls_exports=Present`（4 个 `Fls*` 导出并真实实现）；`AbsentXp` 只作显式变体（A10）**。 | D1/D2；A10；`01` §3.10；`startup-loading.md` §1.8.3；`fp-persistent.md` | 09、12、01 |
| G11 | **Win32 API 与 CRT/STL 分层**：Win32 导出（含 `wsprintfA`、`EncodePointer`、`Fls*`、`GetProcAddress`、`RaiseException`）归 shim；C/C++ 运行时符号（`_sprintf_s`、`__CxxThrowException`、`_set_se_translator`、`_set_new_handler`、`_atexit`、malloc/new）归 `11`/`06`/`07`。共享的内部服务（文本/编码、VFS、堆、TLS/FLS、locale、格式化）只有一份真源；`wsprintfA` 的 **API/ABI/LastError/1024 字符/`%n`/返回值** 归 `10`，**必须调用 11 拥有的 `FormatService`**（A24；不再“可选共享”）；`wsprintfA` 是 host C++ 变参入口，`FormatService` 接收 10 从 host varargs 读出的 **host 槽/`va_list`**（不再强制 guest `arg_area`）。`_sprintf_s`/`_printf` **固定 T**（guest CRT；调用点 guest `g32 arg_area`/guest `va_list`；不调用 `FormatService`；10 不实现/不转其 host varargs）；`FormatService`/host 槽/`va_list` 只服务 `wsprintfA` 等 host-owned 入口。guest varargs 6 个/252 点 + `_sprintf_s` 365 + `_printf` 5 = **622**；`wsprintfA` 68 host。11 实现格式服务、12 验证（§3.4、§4.4；A35/D14）。 | A24；用户口径；README 模块表；`abi-signature.md` §1.3；`tls-lifecycle.md` §1.6 | 11、12 |
| G12 | **不支持的线程/媒体集合是显式边界**：MF/ConcRT/计时器队列/UMS、WMV/MP4 路径按 D4 不支持；DShow 异步 pin（`IAsyncReader::Request` +0x10）不调用；正常 movie 仍保留 `Length`/`SyncRead`。触发时响亮 trap 或命中能力门；**不返回伪造成功**，也不透传宿主 DShow/MF/WinMM。 | D4；`threads.md` §5.2/§5.4；`05` §3.13 | 05、01、12 |
| G13 | **Stage 0 与完整集共用全部 API/句柄/COM/线程合同**（不缩水）；差异只在 guest 异常/fault 的处理：Stage 0 下 guest throw/fault/显式 `RaiseException` 一律终止（不建 translator/SEH/描述符搜索），完整集才由 07 搜索/06 展开/同线程 guest 异常穿过 shim。`NormalExitSpecial`/`StartupExceptionPtrRoute` 归 06/08/11，10 **不定义/不重复**这些 enum，只在 `GetMessage`/`ExitProcess`/`EncodePointer`/`RaiseException` 等 shim 边界提供实现（A12/A13）。 | A12/A13；方案 §1.6；`cost-eh.md` §9；`07` §3.8 | 06、07、08、11、12 |
| G14 | **旧 AOT 的 shim 代码主要是素材，不是需求**；旧 `Conv` 三值、guest 栈读参、`take_control`/`GuestCallStack` 续延、共享 TLS/PTD、旧句柄（无 `HandleRef`）、fake module handle、4+17 AGERC stub、silent audio/no-op 菜单/注册表/MCI、host 音频线程调 guest fill、旧 4096 输出护栏等**都不继承**（§7）。 | D10；README §3.7；A7/A8/A24 | 全部 |
| G15 | **退出码分层（A28）**：10 的启动/装配/profile/catalog/module-scope 错误由 01 的启动/pin/配置合同报 **2**；guest 调用到“目标 OS 存在但未实现/不支持”的 API/功能 ⇒ guest 侧 trap/terminate **3**（不跑 guest SEH/translator；用 07 的 `guest_trap(TrapKind::Other, guest_ea, site_id)`/`guest_terminate(record, why)` 非搜索终止，见 §3.9）；host 内部不变量/host 服务不可恢复/host 异常 ⇒ **4**；guest-visible API 失败只返回文档值/LastError，不退出。guest `ExitProcess`/`TerminateProcess` 保留 guest code，由 07/12 映射 + 日志，不与 2/3/4 混淆。 | A28；`12` §5.3；`07` §4.1 | 01、07、12 |
| G16 | **`EncodePointer`/`DecodePointer`（A27）**：32 位不透明、可逆、不 deref；可为数据（`__ExceptionPtr` 的 `ThrowInfo*`）或函数（`GetProcAddress` 结果）；**只有函数值进 02 函数表**，`__ExceptionPtr` 的 Decode 结果绝不能被 02 当函数入口/调用。10 实现 shim；02/08 按此边界使用。 | A27；`08` §3.5.1；`02` §3.4 | 02、08 |
| G17 | **`IsProcessorFeaturePresent` 只转发 09 的 `CpuFeature`**（A14）；10 不复制答案、不查宿主 CPU；01 启动消费/记录；两端同一值（09 默认位 10=1）。 | A14；`09` §3.8；`01` L9 | 01、09 |
| G18 | **`ModuleScope`（A29）**：`ShimCatalog` 按 01/12 的 `ModuleScope` 暴露 AGERC 导出；in-scope 时由 03 生成 body；**shim-only 时由 01/10 回答 21 个导出（实现或 trap，不得默认 stub），不生成 03 body**；D13 不替代显式 scope。 | A29；`01` L13；`12` §2.3 | 01、12 |
| G19 | **T4 审批（A33）**：T4 只对 02/03/12 显式批准清单生成；T2/T3 运行期不匹配走 T3/trap，禁止自动降级 T4；**10 的 68 个 `wsprintfA` 可见点全部静态 direct/IAT = T1，不请求/不生成 T4**；10 不定义 T4 审批类型/列表。 | A33；`02` T4 规则；`03` 批准站点；`12` 未批准 T4 构建失败 | 02、03、12 |

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块负责

- **Win32 shim 的表/注册/解析**：`ShimCatalog`（已知模块、导出、序号、ABI、实现、absent/未实现 trap/按 `ModuleScope` 的 AGERC 回答）、
  **按需物化**的静态 IAT 绑定 `guest_fn32`/表项（**值由 02 分配，10 引用；全部折叠且无数据读时不分配/不写槽/不建表**）、动态 `LoadLibrary`/`GetProcAddress`/`GetModuleHandle`/`FreeLibrary`
  的 shim 外壳（机制归 01）、COM/CLSID/IID/vtable 描述、回调原型表（`CallbackSpec`）。
- **shim 的 ABI 合同（A7）**：与 02 的接口（`GuestAbi`/`AbiId`/`HostTypeSpec` → host 调用/返回）、参数读取（含 thiscall/fastcall/stdcall/cdecl/varargs、
  EDX:EAX/ST0/sret、64 位值、按值结构体、`ret n` 的归属）、host ABI wrapper、`GuestCallFrame`/`GuestRetBuf`/`InvokerFn` 适配、异常边界与 unwind 信息要求。
- **对象/句柄/生命周期（A8）**：04 `HandleRef acquire/release` 的消费、`ShimObject::ObjectKind`/`HandleKind::Other` 二层、对象创建/销毁/等待/命名对象、
  COM 对象布局与 vtable、`AddRef/Release`、guest 对象 vs host 对象；**模块句柄不属于 handle table**（01 模块表/值域）。
- **回调/重入/线程安全（A16/A25）**：同线程回调、异线程回调（WinMM）、回调原型与 02 ABI、回调用例（WndProc、Enum、COM vtable、
  guest COM 对象、线程入口、FLS）、`CreateThread`/`MsgWaitForMultipleObjects`/`MessagePort`/`ThreadWait` 分工、锁纪律、重入、消息队列/窗口与线程归属。
- **错误语义/LastError/TLS/生命周期**：各 API 的失败语义、`LastErrorPolicy`、错误域、host fatal/guest-visible 分层与 0/2/3/4 退出码（A28）、
  07 的 `FaultRecord`/`GuestExceptionView`/终止/raise API 引用（不造类型）、DllMain 边界（机制 01）、`ExitProcess`、
  UEF/`RaiseException`/`RtlUnwind` 的 shim 外壳、正常退出与 `Command_Exit_Exception` 的边。
- **动态/COM/AGERC/搜索范围（A27/A29）**：`EncodePointer`/`DecodePointer` 的 32 位不透明数据/函数边界；`ModuleScope` 下 AGERC 是生成 03 body 还是由 01/10 回答导出。
- **平台实现策略**：win x64 / macOS arm64 共用 guest 合同、平台 facility 分层、宿主线程/信号/时钟/音频/窗口/GDI/D3D/文件/COM/调试
  的接口；哪些能复用/复制旧实现、哪些必须重写。
- **诊断/验证/工作量**：catalog 覆盖门、shim 合同探针、重点 API 的观测、两端验证矩阵、风险/未决/切片。

### 1.2 非目标（明确不在这里设计）

- PE 装载、基址/重定位、模块表与句柄、导出表、IAT slot 枚举、启动/入口、AGERC 装载与 DllMain 执行（**01**）；
  `01` 已定义的 `Loader`/`ModuleRecord`/`ShimCatalog` 消费方式按 01 走。
- 函数发现、ABI 签名分类/变体、**`guest_fn32` 的命名空间/确定性分配算法/函数表本体**、间接调用 lowering（**02**）；
  本文只给 `10` 需要的 `GuestAbi`/`HostTypeSpec`/`GuestCallFrame`/`InvokerFn`/回调/varargs/trap 接口与引用。
- 指令解码/低层 C++ 生成/帧形状（**03**）；本文只要求 03 怎样把 guest varargs 的 `g32 arg_area` 与 `wsprintfA` host C++ varargs（68 点 T1）呈现出来，以及 call-site 诊断/直接 shim 调用。
- arena/页/堆分配器/**句柄表本体（含 `HandleRef`/`acquire`/`release`/`HandleKind`）**/guest 对象内存/模块镜像/栈区（**04**）。
- 线程创建/栈/guard/切换/TEB/TLS/FLS/PTD/同步对象等待的实现（**05**）；本文只做 Win32 API 外壳与 `CreateThread`/`MsgWait` 的 A16 分工接口。
- C++ EH/SEH4 元数据翻译、异常对象/catch/cleanup（**06**）；硬件 fault/translator/ER/CONTEXT/`SE_Exception`、**唯一 `FaultRecord`/`GuestExceptionView`/搜索/终止/raise API**（**07**）；
  RTTI/exception_ptr 内部与 `EncodePointer` 数据/函数边界（**08**）；x87/SSE/fenv/`CpuFeature`/`IsProcessorFeaturePresent` 值（**09**）。
- CRT/STL 符号的翻译/替换/转发、**`FormatService`（11 拥有；10 的 `wsprintfA` 强制调用）**、`__CxxThrowException`/`_sprintf_s`/`_set_se_translator`/`_set_new_handler`/`_atexit`/malloc/new
  的实现（**11**）。
- 构建管线/编译器参数/生成物（`ShimCatalog`/headers/wrappers 的生成落点由 12 定）/验收编排（**12**）。
- 全量 Windows API 语义（特别是系统 DLL 的所有导出）——只实现本作 guest 可能触及的、并且按 D2/G9 显式分类的集合。

### 1.3 前提与用户口径

- 平台 **win x64 与 macOS arm64 同等重要**（D1）；**shim 不透传**（D2）；RTTI 直接支持（D3）；
  线程只支持 DirectSound + WinMM，WinMM 回调堆栈交 05（D4）；签名以标准 x86 ABI 为准（D5）；
  验收不设 oracle，用存档/已知路径、不做完全一致状态比较（D6）；静态 IAT 目标编译期已知、调用直接展开、槽/值/表项按需物化（D7 不变）；
  旧实现只作素材（D10）；真线程（D12）；AGERC 后续独立研究，不能默认纯 stub（D13）。
- 方案 §1.2/§1.5/§1.10：guest 函数 = host ABI 函数；shim 是真正 host call；guest 内存经 4G 基址；guest 可见字段/函数指针 32 位；
  不把 host 容器/64 位指针当 guest 对象；回调也走函数地址表/真正 host call。
- `02`（A7/A11）：`GuestAbi`/`AbiId`/`HostTypeSpec`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock` 是 canonical；guest 自定义 varargs/T 用 `g32 arg_area`（+可选 `u32 slot_count`）；**host-owned varargs 例外（`wsprintfA`）直接 host C++ `...`；`ShimCatalog` 保留 host-varargs 契约（按需物化时才建 `host-varargs` 表项，不套固定 `InvokerFn`）；当前 68 点全部折叠、无调用外 IAT 读/取址 → 无值/无槽写/无表项**；02 拥有函数表和合成 `guest_fn32` 的确定性分配与按需物化；01/04 只给保留值域/校验。
- `04`（A8）：`guest_addr32`/`guest_fn32`/`win_handle32`/`module_handle32` 分离；句柄表在 04，提供 `HandleRef acquire/release`、
  `HandleKind::Other`+`ObjectKind` 二层、`reserveValueRange`（模块假句柄不是 handle-table 条目）；COM/guest 对象在 guest 堆；
  句柄关闭/销毁不得持锁调用 guest 回调（`04` §3.8/§3.9/§4.5/§4.8）。
- `05`（A9/A10/A16/A25）：每 guest 线程 1:1 host 线程；同线程回调不切栈，异线程/WinMM 由 05 绑定 ctx/切栈；**默认 profile 导出 4 个 Fls* 并真实实现**（每线程值/回调）；`GuestThreadCtx`
  有 `last_error`、TLS/FLS 值、`message_port`；WinMM 回调 ctx 是持久的、非 `CreateThread` 线程；host-only 线程不得执行 guest；
  `CreateThread` 为 10 API/句柄 + 05 start 解析/ThreadControl/ctx/栈/生命周期（A16）；`MsgWait` 的 `MessagePort` 归 10、`ThreadWait` 接入归 05（`05` §3.6–§3.9）。
- `06`/`07`（A1/A2/A20/A25）：guest 异常族与 host 异常隔离；`FaultRecord`/`GuestExceptionView` 是唯一运行时记录（07）；
  `RaiseException`/UEF/translator 语义归 07/06，`RtlUnwind` 不实现（走到即 unimplemented）；Stage 0 用 07 的终止合同；
  shim 帧可被 host unwinder 穿过（仅完整集同线程传播路径）；`NormalExitSpecial` 唯一数据项归 06（A12）。
- `08`（A13/A27）：`StartupExceptionPtrRoute {Keep,Stub}` 唯一来源（默认 Keep）；`EncodePointer`/`DecodePointer` 的 32 位不透明值可为数据或函数，只有函数值进 02 表；`__ExceptionPtr` 的 Decode 是数据地址。
- `09`（A14）：`CpuFeature` 与 `IsProcessorFeaturePresent(10)=1` 的唯一来源；01 消费/记录，10 只转发。
- `11`（A13/A24）：CRT 可翻译/替换/转发；同一 guest 可见的 CRT 函数与 Win32 API 必须看到同一份每线程状态/堆/编码/locale；
  **`FormatService` 归 11，10 的 `wsprintfA` 强制调用**；`wsprintfA` 是 host C++ 变参入口，`FormatService` 输入为 **host 槽/`va_list`**（10 从 host varargs 读），不再强制 guest `arg_area`；1024 字符上限、`%n` 由 10 合同默认拒绝；`_sprintf_s`/`_printf` 固定 T（guest CRT；guest `arg_area`/`va_list`；不调用 `FormatService`；10 不转 host varargs；A35/D14）。
- `12`（A18/A28/A29）：读取 08/10/11 设计；**消费 10 的 `ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec` 生成 shim catalog/headers/wrapper**；
  校验合成 `guest_fn32` 唯一性/pin、profile/`ModuleScope`、退出码 0/2/3/4；`ModuleScope` 决定 AGERC 是否 03 生成。

### 1.4 事实基线（直接引用，不重做核实）

| 事实 | 读数/位置 | 来源 |
|---|---|---|
| AGE 导入表：**18 DLL / 310 函数**（307 名 + 3 序号） | KERNEL32 145、USER32 62、GDI32 23、WINMM 20、d3dx9_43 19、ole32 9、MF 7、MFPlat 6、ADVAPI32 5、VERSION 3、OLEAUT32 3（#7/#8/#9）、d3d9 2、IMM32 1、dxva2 1、EVR 1、SHELL32 1、SHLWAPI 1、imagehlp 1 | `startup-loading.md` §0/§1.1；`review-r4-calls.md` D1 |
| AGERC 导入：**7 DLL / 150 槽** | KERNEL32 97、USER32 41、SHELL32 4、VERSION 3、ADVAPI32 3、WINMM 1、d3d9 1 | `review-r4-calls.md` D1 |
| AGE 调用形态 | `call [IAT]` 1457、import thunk `j_*` 328 个 / `call j_*` 398、`mov reg,[IAT]` 并入 `call reg` 167（IAT 装载总 202）、`call reg` 中 2631 来自对象/vtable、36 来自 call 返回值；`call [vtable]` 的 `mov eax,[obj]; mov ecx,[eax+off]; call ecx` 普遍 | `review-r4-calls.md` B2/D1；`abi-signature.md` §0 |
| IAT 文件值是 hint/name RVA；`OriginalFirstThunk=0`；`DataDirectory[12]` 与 descriptor 槽集合不重合 | 328 槽在 `0x51D000..0x51D520`；DataDirectory[12]=`0x11D080/0x520` | `startup-loading.md` §1.1；`01` |
| IAT 只被读（旧字节扫描）：无写槽/取址；仍有 202 处 `mov reg,[槽]` | call 1783 / jmp 331 / mov 202（全字节口径） | `residual-api/imports.md` §1.3（旧文档，事实参考）；`review-r4-calls.md` D1 |
| COM 创建点 `CoCreateInstance` 13 处；`Direct3DCreate9` 静态导入（`0x498D0F`）、`Direct3DCreate9Ex` 动态/导入（`0x47C95F`）；`DirectSoundCreate`/`DirectDrawCreate` 由 `GetProcAddress` 取 | `review-r4-calls.md` D2；`startup-loading.md` §1.5 | 核实 |
| `GetProcAddress` 31 处 + 4 个折叠 `Fls*` 解析；两处 DLL/导出名来自引擎数据（`0x422A30`/`0x42FF36`，`[待核]` 可达性/实际名字） | `startup-loading.md` §1.5.1 | 核实 |
| `wsprintfA` **68 个可见点（61 direct + 7 经 IAT 间接）**；固定 arity 0–7 分布 **0:16 / 1:31 / 2:17 / 3:2 / 4:1 / 7:1**；均静态 direct/IAT（T1/无 T4）。**guest varargs 622**（6 个自定义：3 logging 38 + 3 formatting 214 = 252；`_sprintf_s` 365；`_printf` 5）；`wsprintfA` **68 host varargs**；总 varargs **690**（622+68）；MSVC x86 `va_list` 是指向首个变参槽的 32 位指针 | 用户最新澄清（2026-12-17，A35/D14）；`abi-signature.md` §1.3 | 核实 + 最新澄清 |
| OLEAUT32 序号：**#7 = SysStringLen、#8 = VariantInit、#9 = VariantClear**（PE 只给序号；`.lst`/SDK 对照） | `review-r4-calls.md` D1；`residual-api/imports.md` 表；旧 `quartz_video.cpp` 注释 | 事实 + 标准序号 |
| WndProc `0x4B92F0`（stdcall 4 参）；Enum 回调 `0x45EAC0`（stdcall 4 参，返回 0 停止）；winmm `fptc` `0x4D5E40`（stdcall 5 参）；`CreateThread` start `0x4B5AA0`/`0x402380`；FlsAlloc callback `0x4F0B48`；DDraw `EnumDisplayModes` 回调 `0x43BEA0`（2 参） | `review-r4-calls.md` D3；`threads.md` §1.1.2；`startup-loading.md` | 核实 |
| 正常路径线程：DirectSound feeder `0x4B5FE4`（CreateThread，flags=4，start `0x4B5AA0`）；WinMM `timeSetEvent` `0x4CFB61`（fptc `0x4D5E40`）是条件路径（EOS `Delay>=50ms` 才 arm）；DShow async pin `0x40261A`（start `0x402380`）仅在 `IAsyncReader::Request`（+0x10）被调用时创建；MF/CRT/ConcRT/计时器队列/UMS 仅 WMV/MP4/未证实 | `threads.md` §0/§5.4 | 核实 |
| 正常路径必有 DirectSound feeder；WinMM 在 AOT 正常路 0 次 arm；当前 AOT 不是“只支持 dsound”：audio feeder 真线程、winmm 真线程/第二上下文，但 guest 通用 `CreateThread` 仍伪线程 | `threads.md` §1.4/§5.3 | 核实 |
| FLS：`__mtinit` 先 `GetProcAddress` 4 个 Fls*，全部非空走 FLS（`FlsAlloc(callback=0x4F0B48)`），否则回退 TLS；PTD 0x214 的线程退出清理依赖 FLS callback `_freefls` | `tls-lifecycle.md` §1.1.3/§1.6 | 核实 |
| translator 在 guest PTD `+0x80`，按线程；新线程不继承；`_set_se_translator` 安装/复位仅在主循环 | `seh-bridge.md` §1.3；`tls-lifecycle.md` §1.4 | 核实 |
| `EncodePointer`/`DecodePointer` 被 `__ExceptionPtr`（启动期）与 `sub_5080CC` 使用：对 `GetProcAddress` 返回的指针做不透明往返 | `rtti-exception.md` §1.4；`review-r4-calls.md` B2/§5 | 核实 |
| `RaiseException` 4 个 IAT 调用点（`0xC0000005` 的 cleanup 防御、`_CxxThrowException`、FP `__raise_exc_ex`、`__ExceptionPtr::_RethrowException`）；`SetUnhandledExceptionFilter` 3 个 IFF 调用点；`UnhandledExceptionFilter` 2 个；`RtlUnwind` 3 个 thunk 调用 | `seh-bridge.md` §1.4 | 核实 |
| `IsProcessorFeaturePresent` 位 10 由 09 定；两个 C 初始化器调用 | `fp-persistent.md` §1.2；`01` §3.8 | 核实 + D9 |
| 旧 AOT 的实现分布：`win32-shim/**`（约 40 个文件）、`win32-obj/**`（DDraw/D3D9/D3DX/DShow/winmm/window）、`host/**`（SDL3 音频/窗口/呈现、FreeType 字体、视频解码）、`core/com.*`/`handles.*`/`guest_call.*` | 目录/文件头；本设计 2026-12-17 只读 | 事实 |
| 旧 AOT **没有**用真实 DShow/WinMM/D3D9/GDI 当 guest 语义来源：DShow 是自家 graph/decoder（`win32-obj/dshow/*`、`host/video/*`）、WinMM 是自家 timer service、D3D9/D3DX 是自家 pipeline（`d3d9_pipeline.cpp` 等）、字体是 FreeType、窗口/音频/呈现走 SDL3。它在文件时间/时区/DPI/光标/字体枚举等处**用宿主设施并部分泄漏宿主行为**（§7）。 | 文件头/代码；`threads.md` §5.5 编译事实 | 事实（`[已核-代码]`） |

### 1.5 术语

- **Win32 接口**：guest 通过静态导入、import thunk、函数指针、COM vtable、`GetProcAddress`、跨模块导出等触及的、由目标 Windows 导出的 API/COM 对象。
- **shim**：本模块实现对 guest 可见 Win32 接口的语义层；**不是** host OS API 的转发器。
- **host facility**：shim 内部使用的宿主设施（线程原语、设备/文件系统/窗口/GPU/字体库、信号等）。facility 的语义不进 guest 合同；
  guest 看到的是 shim 定义的合同。
- **guest 对象 vs host 对象**：guest 对象由 guest 代码构造、其 vtable 在 guest 代码/数据里；host 对象由 shim 构造、其 vtable 在 guest arena
  里但槽指向 shim 的 `guest_fn32`（实现仍在 host）。
- **shim 入口（wrapper）**：把 guest ABI 降到 host ABI 后调用实现的那一层；不是旧的 dispatcher/trampoline。
- **shim trap**：显式登记为“未实现/不支持”的目标；被调用时响亮失败（诊断 + 终止），不是返回失败值的 API stub。
- **profile**：`GuestEnvProfile`，guest 可见环境/能力/导出面的固定数据。

---

## 2. 识别策略

### 2.1 两层与总原则

1. **构建期（主渠道）**：
   - 读被 pin 的 PE 模块（主镜像 + manifest 中 guest DLL），从 import descriptor 得**每个导入身份**
     `(module, name-or-ordinal, slot_ea)`；不把 `DataDirectory[12]` 当槽集合真源（`01` L5）。
   - 由 `10` 的 `ShimCatalog` 回答每个身份：`Implemented` / `PresentUnimplemented`（trap）/ `AbsentInProfile`（目标 profile 没有该导出）/
     `Unknown`；来源必须是 **Win32 文档/公开规范 + 目标 profile**，不是 `.c` 注解或旧实现。
   - 读 guest 的静态 `GetProcAddress` 名字字符串、COM `CLSID`/`IID` 常量、回调原型站点，作为 catalog 覆盖和 `CallbackSpec`
     的输入；两条数据驱动的动态名留运行期。
   - 输出：`ShimCatalog`（符号表 + ABI/实现/状态 + 接口/类/回调描述）+ IAT 按需物化决定（`01` 只对 `IatSlotPlan.materialize_value` 写槽）+ `03` 直呼目标。
2. **运行期（仅动态）**：
   - `LoadLibrary`/`GetProcAddress`/`GetModuleHandle`/`FreeLibrary` 的**名字**来自 guest 内存/运行期数据；`10` 查 catalog/`01` 模块表回答。
   - 动态 `GetProcAddress` 的**已知**导出返回构建期已定的 `guest_fn32`；未知名字按 §2.4 返回 NULL + 诊断（或 profile 的 absent）。
   - 回调/COM 对象的**目标**来自 guest 数据（函数指针、vtable 槽），运行期必须经 `02` 函数表解析；查不到/ABI 不匹配即 abort。

**原则**：`10` 从不凭 `.c`/`.lst` 猜签名；ABI、参数位置、返回类、清栈责任、varargs 形态由 `02` 的 `GuestAbi` 给（D5；`AbiDesc` 只是别名）。
`10` 的 catalog 声明的是**guest 可见的 Win32 接口身份与语义**，其 ABI 通过 `AbiId` 引用 02。任何“未知/缺失”都必须落到
构建失败、trap 或文档失败三档之一，不能静默 no-op。

### 2.2 guest 触达 Win32 的调用形态（识别表）

| 形态 | 事实/计数 | 识别方法 | `10` 需要 | 01/02/03 需要 |
|---|---|---|---|---|
| 直接 `call [IAT]`（`FF 15`） | AGE 1457；覆盖 KERNEL32 734、GDI32 367、USER32 232、WINMM 76、ole32 36、OLEAUT32 7、imagehlp 3、ADVAPI32 2 | **机器形态** `call [IAT]`；03 从调用点目标 = IAT 槽并折叠为直接 host 调用；`01` 给 slot→身份 | catalog 回答；不需要运行期查 | 01 只按 `IatSlotPlan.materialize_value` 写槽；03 直接生成 host 调用（无 IAT load/lookup/invoker）；02 给 ABI |
| import thunk `j_*`（`jmp [IAT]`） | 328 个；`call j_*` 398 | thunk 是 guest 代码/函数根；其 `jmp` 目标是 IAT 槽 | 同 IAT 目标 | 01/02 把 thunk 当函数根/可调用目标；03 可内联/直接（T1）；槽/表项仍按 `IatSlotPlan` 按需物化 |
| IAT 槽装入寄存器再 call（`mov reg,[slot]; call reg`） | 167（IAT 装载 202） | **机器形态**；03 按数据流/liveness 解析源为 IAT 槽：若唯一来源 IAT 且只作 call target → T1 直接折叠（生成物无 IAT load）；若有数据用途/未知间接 → `IatSlotPlan` 按需物化，槽值才是 `guest_fn32`，并可能需 02 表项 | 10 不参与；接口/ABI 由 catalog/02 给 | 02 的 IatSlotPlan/函数表；03 折叠/间接 lowering；01 只在 `materialize_value` 时写槽 |
| `call [vtable]`/对象字段/COM | 2631 来自对象/vtable（含 DDraw/D3D9/DShow/DSound 与 guest 对象方法） | 03 读内存得到 guest 函数指针；10 给出**接口/槽 ABI**（host 对象）；若对象是 guest 对象，10 作为调用者读 guest vtable | COM 接口描述/vtable 槽表/类表；`GuestComCall` 的 ABI | 02 解析 guest_fn32 + ABI；03 生成 `this+args` 的 host 调用；01 模块表 |
| 回调函数指针存入 guest 数据/栈 | WndProc `0x4B92F0`、Enum `0x45EAC0`、`fptc` `0x4D5E40`、线程 start、Fls callback `0x4F0B48`、UEF filter、`_atexit`、DDraw enum `0x43BEA0`；函数指针来源见 `abi-signature.md` §0 | 10 在 API 合同里声明原型与调用时点；02 把回调目标（address-taken）列入函数根/表；运行时再查 | `CallbackSpec` + 02 `GuestCallFrame`/`CallbackRequest` + 线程规则；不铺 guest 栈 | 02 提供 typed guest 函数入口/ABI、trap；03 生成 guest 函数 host ABI；05 切栈/边界 |
| `GetProcAddress` 返回值直接 `call eax` | 8 处显式（`0x407B65` 等）+ 36 处 call 返回值来源 | 10/01 查 catalog → 32 位 `guest_fn32`；02 表解析 | 动态导出回答/错误语义 | 01 模块/导出；02 目标；03 间接调用 |
| `EncodePointer` 后再 `DecodePointer` 调用 | `sub_5080CC`（`0x5081E9 call eax`）；`__ExceptionPtr` 启动 | 10 实现可逆 32 位不透明值（可为数据或函数）；结果不 deref、不暴露宿主地址 | 编解码合同；A27：只有**函数值**（如 `GetProcAddress` 结果）进 02 函数表；`__ExceptionPtr` 的 Decode（`ThrowInfo*`）是数据，不得被 02 解析/调用 | 02 只对真正的函数值查表；03 只对函数调用点做间接解析；08 的数据地址不进表 |
| 跨模块导出（AGERC） | `LoadLibraryA("AGERC.DLL")` → `GetProcAddress` 3 导出（`_GetInstance@0` 等）；另有 18 个地图导出；反向 `AGE! _GetClassObject@4` | 01 模块 manifest 导出；10 的 `GetProcAddress` 外壳 | catalog 对 AGERC 的已知导出回答；**不默认 stub** | 01 导出/manifest；02 函数表；03 翻译 AGERC；AGERC 里调用的 Win32 全部走同一 catalog |
| DShow/DSound/DDraw 动态导出 | `DirectSoundCreate`、`DirectDrawCreate`、`Dwm*`、`LoadTypeLib` 等 | 同上；模块/名字是静态字符串或引擎数据 | catalog 的动态导出项（含 absent/unimplemented） | 01 模块；02/03 调 `GetProcAddress` 结果 |
| 未知目标（`call reg` 数据流不可证） | 例如 `[dword_55E1B4]` 等全局函数指针；36 处 call 返回值 | 间接目标只能由 02 运行期查表；不可证 = miss | 10 不猜 | 02 miss → 响亮 abort；03 不得把 shim 32 位值当 guest EA 直接 `jmp` |

**结论**：10 的输入面是所有**已静态/动态可命名**的 Win32 身份 + COM/回调描述；`02/03` 负责把这些身份变成函数表/调用。
**10 不实现“通用 dispatcher”**：直接调用由 03 生成真正的 host 调用；间接/动态调用由 02 的「`guest_fn32` + ABI tag → host callable」解析。
一个需要 guest 可见数据的 shim 的 `guest_fn32` 是一个**不执行的合成值**（§3.2/§3.3），不是桩页中的代码地址。
**机器形态 ≠ 生成形态**：guest 机器字节里的 `call [IAT]`/`mov reg,[IAT]; call reg` 是机器形态；03 在 T1 下生成的是直接 host 调用 `lift_shim_<symbol>`（生成形态），不保留 IAT load/`lookup_fn32`/invoker 链。
只有 `IatSlotPlan.materialize_value/materialize_entry`（guest 数据读、取址、真正未知间接、不能折叠的混合用途）才写 IAT 槽/分配 `guest_fn32`/建 02 表项。
**当前 `wsprintfA` 68 点全部折叠、无调用外 IAT 读/取址 → 无 `wsprintfA_fn32`、无 IAT 写、无 `wsprintfA` FnTableEntry**；`ShimCatalog` 仍保留 host-varargs 契约，未来出现数据读/取址/未知间接时再由 02 按需物化/建表。

### 2.3 导入解析与 `ShimCatalog`

**模块键**：小写、去 `.dll`、不折叠 `api-ms-*`（本作无）；大小写不敏感匹配（Windows 模块名）。
**导出键**：名字（精确，含 AGERC 的 `_Name@N` 装饰名；系统 DLL 名按 PE 导出的名字）+ 序号（仅 `OLEAUT32 #7/#8/#9`；
10 显式登记 #7 `SysStringLen`、#8 `VariantInit`、#9 `VariantClear`）。**不把 `@N` 当 ABI 来源**（01 §3.5）。
**模块身份**：`01` 的 `ModuleManifest` 给出是否为 guest 镜像/系统 shim 模块；`10` 不维护第二份模块表（01 §3.5/§4.2）。

**`ShimDecl` 构建期字段**（建议；最终命名 12 定）：

```text
ShimDecl {
  symbol_id      : stable u32            // 构建期确定；排序/诊断/确定性
  module         : ModuleKey             // "kernel32" / "user32" / "quartz" / ...
  name            : string | ordinal     // 导出名（含装饰名）或 "#N"
  abi_id          : AbiId                // 02：calling convention + args + return class + cleanup + varargs/sret
  host_fn          : HostFn              // 生成的 host wrapper（canonical host 函数类型；02 HostTypeSpec）
  export_state     : Implemented | PresentUnimplemented | AbsentInProfile
  last_error       : LastErrorPolicy     // Leave / ClearOnSuccess / SetOnFailure / API-specific
  call_class       : Pure | CallbackCapable | Blocking | ServiceBound
  gap_reason       : string?             // PresentUnimplemented/absent 时必须给出
  callback_specs   : CallbackSpecId[]    // 此 API 会调用 guest 的哪些原型
  flags            : { varargs, blocks, starts_host_thread, can_call_guest, ... }
}
```

**覆盖门（构建期）**：
- 主镜像 + 每个 guest DLL 的**全部静态导入**必须有且只有一条回答（Implemented/PresentUnimplemented/AbsentInProfile）；
  不得有 Unknown。`AbsentInProfile` 用于“目标 OS 根本没有这个导出/这个 DLL 不存在”的一致 profile；静态导入出现 absence
  通常意味着 profile 与目标程序不匹配 → **构建/装配错误**（除非显式登记“该导入不在该 profile 的导出面上”作为 profile 缺陷）。
- 所有**静态可读**的 `GetProcAddress` 名字字符串（来自 PE 字节/数据引用，非 `.c`）应被 catalog 覆盖或列入 absent；
  两条引擎数据驱动的名字明确报告为“运行期动态、未覆盖”（`[待核]` 的可达性）。
- 所有 COM 接口描述中的方法槽都必须有 `impl` 或显式 `Unsupported` 目标；不得有空洞。
- **`ModuleScope`（A29）**：若 AGERC 为 shim-only，21 个导出 + entry 必须由 01/10 给出显式 `Implemented`(可调用目标) 或 trap；不得默认 0/stub，也不得缺失回答；
  in-scope 时 03 的 body/函数表与导出 EA 一致。
- **`GuestEnvProfile.fls_exports`（A10）**：默认 `Present` 时四个 `Fls*` 必须 `Implemented`；`AbsentXp` 时四个全 absent 并登记 TLS/PTD 差异；不得只给部分。
- 构建报告列出：每个模块的导入总数/已实现/未实现 trap/absent；动态导出覆盖；回调原型；接口/类表；trap 列表；
  与 profile/`ModuleScope` 的导出面差异；`Fls*` 四元组状态。**计数只作报告，不写死进设计/测试**（仓规 §10）。

**10 提供**：`resolve_import(module, name_or_ordinal, profile, scope) -> ExportAnswer`、`resolve_dynamic_export(module, name, profile, scope) -> ExportAnswer`、
`catalog_by_guest_fn32(fn32) -> ShimEntry`、COM 接口/类描述、回调原型表。
**10 消费**：01 的 import descriptor/slot/模块 manifest/guest 模块导出/资源/版本/路径/profile/`ModuleScope`；02 的 `GuestAbi`/`AbiId`/`HostTypeSpec`/`HostFn`/`InvokerFn`/合成 `guest_fn32`；
04 的堆/`HandleRef`/访存；05 的线程/TLS/FLS/ctx；06/07 的异常/终止（07 `FaultRecord` 等）；11 的 `FormatService`/编码服务接口；09 的 `CpuFeature`。

### 2.4 未实现 / 未知 / 动态名称的答案矩阵

> 主原则：**API 的“返回值”只表达 guest 程序在目标 OS 上真实会看到的结果；shim 的缺口不用返回值伪装。**
> 一个 API 属于“目标 OS 有，但我们没有实现”时，返回失败会**静默改变** guest 分支，因此必须响亮；属于“目标 OS 没有”时才是文档失败。

| 情形 | 构建期 | `GetProcAddress` | 调用时 |
|---|---|---|---|
| 静态导入，catalog = Implemented | 写 `guest_fn32` | — | host 调用实现 |
| 静态导入，catalog = PresentUnimplemented | 写 trap `guest_fn32` | — | **trap**：打印 symbol/调用点/线程 → 终止（不读参数） |
| 静态导入，catalog = AbsentInProfile | 构建/装配错误（除非 profile 明确该导入在目标 OS 的导出面之外） | — | 不产生可运行产物 |
| 动态导出，Implemented | catalog 已知 | 返回稳定 `guest_fn32` | 正常 host 调用 |
| 动态导出，PresentUnimplemented | catalog 已知 | **返回 trap `guest_fn32`（非 NULL）** | 被调用即 trap（保留 guest 的“API 存在”分支，但调用会响） |
| 动态导出，AbsentInProfile | catalog 已知 absent | 返回 `NULL`，`LastError=ERROR_PROC_NOT_FOUND(127)` | 不会调用；guest 走真实回退 |
| 动态导出，**未知名字** | 不在 catalog | 返回 `NULL` + `127`，**一次性响诊断**（模块/名字/调用者）；strict 模式可升级为 abort | 不会调用；若这是正常路径实际依赖的 API，属 catalog 缺口，必须补 |
| `LoadLibrary` 已知系统模块（Implemented/absent 的模块） | 模块在 catalog/01 模块表 | — | 返回 01 的 shim handle（无镜像）；absent 模块返回 NULL+126 |
| `LoadLibrary` 已知 guest 模块（AGERC 等） | manifest | — | 走 01 装载；失败码见 01 |
| `LoadLibrary` **未知模块名** | 不在 catalog/manifest | — | 返回 `NULL` + `ERROR_MOD_NOT_FOUND(126)` + 一次性响诊断（strict 可升级） |
| `GetProcAddress` 模块不存在/句柄无效 | — | NULL + 01 规定的错误（典型 126/6） | — |
| COM `CoCreateInstance` 已知类且实现 | 类表 | — | 返回 guest COM 对象 |
| COM 已知类（目标 OS 有）未实现 | 类表标记 | — | **trap**（不返回 `REGDB_E_CLASSNOTREG` 伪装目标不存在） |
| COM 类目标 OS 不存在/profile 没有 | 类表 absent | — | 返回 `REGDB_E_CLASSNOTREG` + 诊断 |
| COM 未知 CLSID | 不在类表 | — | 返回 `REGDB_E_CLASSNOTREG` + 一次性诊断（strict 可升级） |
| `QueryInterface` 声明的接口未实现 | 接口表标记 | — | **trap**（对象宣称支持但槽缺失，是构建/描述缺陷；不应出现） |
| `QueryInterface` 未声明/不支持的 IID | — | — | `E_NOINTERFACE`（真实 COM 语义） |
| 对象 vtable 槽超出接口描述/未填 | 构建期检查 | — | **trap**（方法未实现或 guest 越界调用） |
| 回调目标（guest 函数指针）查不到/ABI 不匹配 | 02 表 miss | — | **立即 abort**（不做 guest 栈猜测/不跳过回调） |
| 未知/非法句柄 | — | — | 依 API：文档失败 + `ERROR_INVALID_HANDLE`；**不是**全局 abort（G9） |
| 参数非法/缓冲区不足 | — | — | 文档规定的错误码；不静默截断（字符串按 API 的容量/返回语义处理） |

**strict 诊断模式**（12 的构建/验证档，可选）：把“未知动态导出/模块”“absent 但被调用”升级为 abort，用于在验收前把 catalog 缺口
暴露成硬失败；默认运行仍遵守上表的文档失败 + 响亮诊断。无论 strict 与否，**已知存在但未实现**永远是 trap，不降级成 127。

### 2.5 guest→shim 的 ABI 识别（以 02 为准）

10 不猜 `.c`/`.lst`。它把每个导出绑定到一个 `AbiId`，由 `02` 的 **`GuestAbi`** 给出参数/返回/清栈/varargs/sret 分类，并消费
`02` 派生的 **`HostTypeSpec`** 与 typed host 函数类型（A7；`AbiDesc` 只是 `GuestAbi` 的别名，不再有第二份字段）。需要覆盖的
ABI 属性（来自 `abi-signature.md`，全部归 02 分类）：

| 属性 | 本作实例 | 10 的消费方式 |
|---|---|---|
| 调用约定 | Win32 API 大多 stdcall；`wsprintfA` cdecl+varargs；COM 方法 **stdcall 且 `this` 为首参**（x86 COM 不是 thiscall）；guest 内部 C++ 方法 thiscall/fastcall/usercall（不是 shim API，但回调可能用） | 由 02 lower；10 仅声明导出/方法的 `AbiId`；不按 `ret n` 手工弹栈 |
| 参数位置/宽度 | 32 位槽；64 位值（`LARGE_INTEGER`/`DWORD_PTR` 等）占两槽；`float/double`（D3DX 函数）按 02/09 的 x87/SSE lowering | host wrapper 用 `HostTypeSpec` 的规范类型：`u32/i32/u64/float/double/g32 arg_area/out_slot`；常规固定签名不出现 host 聚合/`...`；`wsprintfA` 是 host-varargs 例外（`...`，见下） |
| 返回类 | EAX（BOOL/HRESULT/句柄/32 位整数）、EDX:EAX（64 位）、ST0（D3DX float/double 返回）、sret、void；02 用 `ReturnDesc` 表达 | host 返回类型由 02 规范类型定；10 不手工写 EDX/EAX/ST0；sret 见 §3.4 |
| 清栈责任 | stdcall 被调方清；cdecl 调用方清；thiscall/fastcall 视情形；`ret n` 在 guest 机器码里 | `GuestAbi` 的 cleanup 只作 ABI/分析元数据；**shim 不弹 guest 栈**（新模型无 guest ESP），由 02/03 lowering 保证可见语义 |
| varargs（guest 自定义/T） | **guest varargs 622**（6 个自定义 252 + `_sprintf_s` 365 + `_printf` 5）；MSVC x86 `va_list` = 首变参槽的 32 位 guest 指针 | **02 canonical：`g32 arg_area`（+可选显式 `u32 slot_count`）；`VarargBlock` 只是描述标记**；02/03 在调用点物化 guest 32 位参数块；**不使用按值 `VarArgSpan`/host `va_list` 当 guest `va_list`**；`_sprintf_s`/`_printf` 固定 T（A35/D14） |
| varargs（host-owned 例外：`wsprintfA`） | `wsprintfA` **68 可见点（61 direct + 7 IAT）**；固定 arity 0–7 分布 0:16/1:31/2:17/3:2/4:1/7:1；均静态 direct/IAT | **host C++ 变参入口 `int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`**；生成调用点把 guest 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 两槽）；shim 用 host `va_list` 读 `u32` 槽后按格式串重建；**不走 guest `g32 arg_area`/guest `va_list`**；无 per-arity wrapper；`ShimCatalog` 保留 host-varargs 契约（按需建表时标 `host-varargs`，不能套固定 `InvokerFn`）；**当前 68 点全折叠→无 `wsprintfA_fn32`/无 IAT 写/无表项**；**68 点均 T1、无 T4**（§3.4） |
| sret | 未确认实际实例（`abi-signature.md` §1.1.8）但保留字段 | host 不使用按值聚合返回；`GuestAbi.sret` 为真时 02 把隐藏返回指针作为显式 guest 指针参数（`g32 sret`）/写入 `arg_area` 对应槽；shim 写 guest 内存并返回规范值；不依赖 host sret 阈值 |
| 按值结构体 | guest `.c` 把聚合拆成标量（例 `sub_4B87B0` 264 B）；Win32 API 多数用指针 | 02 把按值聚合放入 `arg_area` 的 guest 内存（host 不按值传聚合）；shim 用 04 访存 helper 按 guest 布局读；**不依赖 host 结构体布局** |
| 回调原型 | WndProc/Enum/TimeProc/线程/FLS/UEF/DDraw enum/COM 方法等 | 10 提供 `CallbackSpec`（`AbiId` + guest 原型 + 线程规则）；02 提供 `AbiId`/typed host 函数/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；05 提供栈/边界 |

**参数“从哪来”**：在 03 的低层 C++ 生成里，guest 的栈/寄存器参数已经是 host SSA 值；调用 shim 时由 03/02 按 `GuestAbi`/`HostTypeSpec` 把值
作为 host 参数传入。**shim 不再读 `[esp+4+4i]`**，也没有 `ShimCall::u32`。`02` 必须负责把 guest 的 `call` 点按目标 callee 的
ABI（包括被调方清栈的字节数）lower 成 host 调用；10 不参与地址计算。**`wsprintfA` 例外**：03 把 guest 每个 4 字节栈槽按 host `u32` vararg 传给 host 变参入口，shim 用 host `va_list` 读；仍不读 guest 栈。
**10 的 `ShimDecl` 只写 `AbiId`/`HostTypeSpec` 依赖（`wsprintfA` 标 host-varargs），不补第二份 ABI 字段。**

### 2.6 回调识别与原型表

**识别**：回调是“guest 函数地址被当作数据传入已知 API、以后由 shim 调用”的形态。构建期从 API 合同（`CallbackSpec`）得到原型，
从调用点/数据引用/`offset` 得到候选 guest 函数根（02 的 address-taken 集合）；运行期 10 传 `guest_fn32` 给 02 解析。
回调**不**靠 guest 栈/寄存器状态；调用是一次 typed host 调用。

| 回调 | 注册/触发 API | guest 原型（x86-32） | ABI | 线程/栈规则（05） | 异常（06/07） |
|---|---|---|---|---|---|
| `WndProc` | `RegisterClassExA`/`CreateWindowExA` 的 `lpfnWndProc`；`DispatchMessageA`/`SendMessageA`/`CreateWindowExA`/`DestroyWindow`/`DefWindowProcA` 回调 | `LRESULT CALLBACK(HWND,UINT,WPARAM,LPARAM)` | stdcall 4 参 | 所属窗口的 guest 线程；**同线程不切栈**；消息泵在 guest 线程 | 完整集可穿过 shim 传播到 guest catch；Stage 0 终止；异步边界不适用 |
| `EnumFontFamiliesExA` 回调 | `EnumFontFamiliesExA` | `int CALLBACK(const LOGFONTA*, const TEXTMETRICA*, DWORD, LPARAM)`（返回 0 停止） | stdcall 4 参 | 调用线程；同线程 | 同上 |
| `IDirectDraw2::EnumDisplayModes` 回调 | DDraw COM 方法 | `HRESULT CALLBACK(LPDDSURFACEDESC2, LPVOID)`（DDENUMRET 语义） | stdcall 2 参 | 调用线程；同线程 | 同上 |
| WinMM `TimeProc` | `timeSetEvent` 的 `fptc` | `void CALLBACK(UINT,UINT,DWORD_PTR,DWORD_PTR,DWORD_PTR)` | stdcall 5 参 | **异线程**：05 的 WinMM ctx/专用栈；服务线程只做 host 调度 | 边界内未捕获 → 终止；不跨线程传播 |
| `CreateThread` start | `CreateThread` | `DWORD WINAPI(LPVOID)` | stdcall 1 参 | 05 真线程入口；arena 栈 | 线程入口边界；未捕获终止 |
| FLS 回调 | `FlsAlloc` callback（`_freefls` `0x4F0B48`）；线程退出 | `void WINAPI(PVOID)` | stdcall 1 参 | 该线程退出，arena 栈上，ctx 仍有效；05 | 回调未捕获 → 终止 |
| UEF filter | `SetUnhandledExceptionFilter` 存、`UnhandledExceptionFilter`/06/07 调 | `LONG WINAPI(EXCEPTION_POINTERS*)` | stdcall 1 参 | 故障线程；07/06 的 unhandled 路径 | 由 06/07 定义；Stage 0 未处理直接终止（是否调 UEF 见 07） |
| guest COM 方法（DShow 对象等） | shim 图/服务调用 guest 提供的 filter/pin/source/renderer | 标准 COM 接口方法（`this` 首参、stdcall） | 每接口方法 `AbiId` | 调用线程；同线程 | 完整集传播；Stage 0 终止；不得在 host 服务线程调用 |
| `IAsyncReader::Length`/`SyncRead` | DShow 源 pin（guest）由 shim 调用 | 标准 COM 方法（+0x20/+0x1C） | stdcall（this + 参数） | 调用线程；同线程 | 同上 |
| `IDirectDraw`/D3D9/DSound 对象方法（host 对象） | guest 调 shim | 标准 COM 方法 | stdcall（this 首参） | guest 调用线程；**不是回调**（方向 guest→host） | host 异常隔离；guest 异常不适用 |
| `DialogProc`（AGERC 对话框） | `CreateDialog*/DialogBox*` | `INT_PTR CALLBACK(HWND,UINT,WPARAM,LPARAM)` | stdcall 4 参 | 调用/消息线程 | 同 WndProc；AGERC slice 另核 |
| `TIMERPROC`（`SetTimer` 非 NULL） | `SetTimer` | `VOID CALLBACK(HWND,UINT,UINT_PTR,DWORD)` | stdcall 4 参 | 定时器拥有线程；消息泵触发 | 同 WndProc；本作正常路径为 NULL（`threads.md`） |

**不归 10 的回调**（列清边界，避免重复实现）：`_atexit` 回调（**11**）、`_set_new_handler` 的 new handler（**11**）、
`_set_se_translator` 的 translator（**07** 调用、**11** 实现/替换）、C++ EH 的 funclet/cleanup（**06**）、
`_CxxUnhandledExceptionFilter` 的内部调用（**06/07**）、SEH4 filter（**06/07**）。`10` 可以在系统 API 的合同里支持这些函数的
“地址形态”，但语义归对应模块。

**原型表是 10 的资产**：每个回调有稳定 `CallbackSpecId`、guest 原型、ABI、触发时点、返回语义、线程规则、是否可抛出。
`02` 在构建期把所有回调目标作为函数根/ABI 变体；`05` 在运行期提供栈/ctx；`06/07` 提供异常边界。**回调目标缺失/ABI 不匹配**
是致命错误（§5），不能静默跳过（旧 `EnumFontFamiliesExA` 的“回调不可用就返回 0”不继承）。

### 2.7 COM / vtable / 对象识别

- **host 对象**（shim 创建）：guest 拿到 32 位接口指针（`this_ea`），`[this_ea]` 是一个 guest arena 里的 vtable；槽值是构建期确定的
  `guest_fn32`（hinterface/method）；`QueryInterface` 返回同一对象其它接口视图（可能是调整后的 `this_ea`）。对象块在 `04` 的 guest 堆，
  宿主状态在 host 表，**`this_ea` 之外没有 host 指针进入 guest**。接口/类描述来自 `ComInterfaceDesc`/`ComClassDesc`（§4）。
- **guest 对象**（guest 代码创建，传给 shim，例如 DShow 的 filter/pin/renderer、可能的图形对象）：`10` 读 `[iface_ea]` 得 guest vtable，
  读 `[vtable+slot]` 得 `guest_fn32`，用 `02` 表解析；`this`/参数按接口方法 `AbiId` 传。**不读 guest vtable 的宿主布局、不把 guest 对象复制到 host**。
- **vtable 物化要求**：guest 确实会 `mov eax,[obj]; mov eax,[eax+off]; call eax`（`review-r4-calls.md` D2），所以 host 对象的 vtable 必须在
  **4G arena 的可寻址内存**里；槽 32 位；不能用 host `void*`/64 位函数指针。vtable 可按接口共享、创建期一次写好；guest 写 vtable 是 UB。
- **接口识别**：`CoCreateInstance`/`Direct3DCreate9`/`DirectSoundCreate`/`DirectDrawCreate`/D3DX 工厂函数的返回值/对象；IID 用 16 字节
  GUID 比较；CLSID 同样。类表/接口表是静态 catalog 数据；不依赖宿主 COM 注册表/类型库。
- **对象生命周期与线程**：接口方法可在多个 guest 线程被调用（尤其 DSound/D3D/文件/事件），因此每个对象有宿主状态锁/原子；
  `AddRef`/`Release` 线程安全；`Release` 到 0 的析构**不持锁调 guest**；如需释放 guest 引用（例如图对象持有的 guest filter），
  必须在当前 guest 线程、无锁状态下做（回调规则），或延后到显式 guest 调用。`QueryInterface`/`AddRef`/`Release` 不需要 guest 栈。
- **host 对象的 guest RTTI**：默认不把 host COM 对象伪装成有 guest C++ RTTI 的类（`typeid/dynamic_cast` 对接口指针不是跨模块契约）；
  若某路径确实需要在 host 对象上做 guest RTTI，必须由 `08`/接口描述显式提供，不能默认写 vtable[-1]。`QueryInterface` 是接口发现的正路。

### 2.8 构建期 vs 运行期（契约）

| 决策 | 构建期 | 运行期 |
|---|---|---|
| 静态导入身份/ABI/实现/trap | 全部确定（catalog + 01 binding/IatSlotPlan）；10 声明、12 生成 catalog/headers/wrappers | **按需**：仅 `materialize_value` 时写槽/读槽；fold-only 不写槽、直接 host 调用；不重新查名字 |
| `guest_fn32` 值 | **02 按需发号**（`alloc_synthetic_fn_value`，从 01/04 保留值域）；只有 `IatSlotPlan.materialize_value`/数据读/取址/未知间接才分配；10 catalog 引用 | 不分配；当前 `wsprintfA` 68 点全折叠、无数据读 → 无值/无槽写/无表项 |
| COM 接口/类/方法槽 | 全部确定；未实现槽为 trap；槽值来自 02 的合成值 | 对象实例化只填/引用已定 vtable |
| 回调原型/目标 | 原型表；目标函数根/ABI 由 02 建表 | 11/10 传 `guest_fn32` 给 02 解析；缺失/ABI 不匹配即 abort |
| 动态导出/模块名 | 静态字符串名尽量覆盖；两条数据驱动名报告 | 查 catalog 回答；未知给出文档失败+诊断 |
| `ModuleScope`/AGERC | 12 的 scope 决定 AGERC 是否 03 生成；shim-only 时 01/10 必须回答 21 个导出 | 01/10 按 catalog 回答；不默认 stub；不生成 03 body |
| `wsprintfA` host-varargs（A7/A24） | 10 声明 host C++ `int lift_shim_wsprintfA(g32,g32,...)`；12 生成头区分 guest-varargs/host-varargs；**`ShimCatalog` 保留 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 契约**；**当前 68 点全部折叠、无调用外 IAT 读/取址 → 不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；若未来数据读/取址/未知间接，02 按需建 host-varargs 表项（不套固定 `InvokerFn`） | 03 生成 T1 直接调用，把 guest 4B 槽按 host `u32` vararg 传入；shim 用 host `va_list`；无 T4 |
| T4 审批（A33） | **默认批准清单为空**；02/03/12 只对显式批准站点生成/使用 T4；10 不定义 T4 类型/列表 | 10 的 68 个 `wsprintfA` 点均 T1，不请求 T4；未批准 T4 由 12 构建期失败 |
| LastError/错误码 | 每 API 策略/错误域常量 | 每线程写/读 ctx；不读宿主 `GetLastError` |
| profile（`fls_exports` 归 01；版本/代码页/显示/时区/字体/导出面） | 数据表生成；12 pin/验证 | 只读；不查宿主；默认 `fls_exports=Present` |
| 不支持项（MF/ConcRT/…） | 标 trap/能力门；构建报告 | 触发即 trap/门；不静默 |

### 2.9 误判 / 缺失 / 歧义

- **`.c`/`.lst` 与标准 ABI 不一致**：以 02 的标准 x86 分类为准，10 的导出/回调原型只依据 Win32 文档/公开规范；不读 `.c` 注解。
- **同一 API 多个函数指针 cast / 固定 arity**（`wsprintfA` 68 点，arity 0–7）：10 只声明一个 host C++ 变参规范入口；02/03 按调用点静态 direct/IAT 的 T1 适配（不按 arity 生成多份 wrapper）；不兼容 → 构建/运行 abort。
- **签名缺失**（02 无法给某导出 ABI）：构建失败，不生成 Trap 来掩盖 ABI 缺失（Trap 用于“语义未实现”，不是“签名未知”）。
- **`LoadLibrary` 名字来自运行期数据**：无法构建期覆盖；见 §2.4（文档失败+诊断 / strict）。
- **进程可能没有命中某些 API**：仍必须给 catalog 回答；是否实现由切片决定（Implemented/Unimplemented/Absent），不能“没看到调用就不登记”。
- **`GetProcAddress` 的 ordinal 与名字**：`MAKEINTRESOURCE` 规则归 10（由 `01` 模块表/导出解析配合）；系统 DLL 的序号 catalog 显式列出，不从旧实现猜。
- **AGERC 导出装饰名/5 字节 `jmp` thunk（A29）**：`01` 的 `ExportDesc` 提供 RVA/name；in-scope 时 `GetProcAddress` 返回 01 的导出 EA（03 生成 body）；
  **shim-only 时由 01/10 回答 21 个导出：可在导出 EA 上注册 host override，或由 10 返回 02 分配的合成值；不生成 03 body**，实现或 trap 必须显式（不得默认 stub）。
  若某导出被 10 覆盖（shim override），必须显式登记并由 01/02 应用，**不**重演旧 `4 实现 + 17 stub` 的白名单。
- **重复/冲突登记**：构建期拒绝同名不同实现/ABI/状态的重复；`ShimCatalog` 以 `(module,name/ordinal)` 唯一。

---

## 3. 生成 / 运行期设计

### 3.1 总体架构

```text
   guest x86-32 代码（被 03 翻译为 host ABI C++）
        │  调用点：call [IAT] / thunk / call reg / call [vtable]
        ▼
   02 函数表/ABI lowering（03 生成）── 直接目标：host 函数调用（可绕过表）
        │                               └ 间接/动态目标：guest_fn32 → host callable + GuestAbi
        ▼
   shim host wrapper（10/12 生成；canonical host 签名，无 guest 栈读取）
        │  验证 guest 值（句柄/字符串/指针通过 04 检查）/ LastError
        ▼
   shim 实现（10 拥有）── 每子系统服务（win32 / user32 / gdi / media / audio / graphics / com / fs / ...）
        │                         │
        │                         ├─ 04 arena/handle/heap/guest mem
        │                         ├─ 05 thread/TLS/FLS/ctx/winmm runner
        │                         ├─ 06/07 guest exception/fault/terminate
        │                         ├─ 01 module/loader
        │                         ├─ 11 CRT/format/text shared
        │                         └─ 09 FP/CPU
        ▼
   host facility（OS 线程/时钟/文件/窗口/GPU/音频/字体/信号）—— 语义不直接外泄
        ▲
        │ 同线程回调 / 异线程（05）/ 线程入口（05）
   02 function table → guest host 函数（03 翻译）
```

**不设**：旧 stub page/dispatcher、入口派发表、`GuestCallStack` 续延、`GuestToken` 全局令牌、`%st`/canonical 状态、`take_control`。
**保留的概念**：catalog/声明表、对象表、guest 函数表解析、回调原型。

### 3.2 构建期绑定与 `guest_fn32`

1. **catalog 生成（A18/H6）**：10 的作者声明（`ShimDecl`、`ComInterfaceDesc`/`ComClassDesc`、`CallbackSpec`、`AbsentExport`、`ModuleScope` 输入）是源真源；
   **`12` 读取它们并生成 shim catalog/headers/wrappers**（10 提供声明与实现；12 生成 C++ 头/表/注册代码）。声明与实现用 `ShimSymbolId` 稳定关联；
   修改声明即修改生成物，不手写第二份名单。12 同时把 catalog 作为构建输入/生成物清单的一部分。
2. **ABI/guest_fn32（A7/A11，按需物化）**：`02` 为每个 `ShimDecl`/COM 方法/回调原型提供确定性 `AbiId`/ABI；**合成 `guest_fn32` 与 `FnTableEntry` 只按需物化**
   （`alloc_synthetic_fn_value`；值域来自 01/04 的 `reserveValueRange`；窗口/发号算法由 02 拥有）。**10 不自行发号**：`ShimCatalog` 保留声明/ABI/实现/trap/`host-varargs` 契约；
   仅当 `IatSlotPlan.materialize_value`/数据读/取址/真正未知间接时才分配值/建表，01 的 IAT binding 从 10 catalog + 02 表取同一值；12 校验唯一性/pin 与 plan。
   **当前 `wsprintfA` 68 点全部折叠、无调用外 IAT 读/取址 → 无 `wsprintfA_fn32`/无 `wsprintfA` FnTableEntry**；`10` 不生成机器码；`guest_fn32` **不是可执行桩**：
   03 绝不把 `guest_fn32` 当本机地址 `jmp/call`。`guest_fn32` 若被 guest 当指针读，按 04 的 `ValueRange`（非页区）布局处理（不是语义接口）。
3. **01 绑定/按需物化**：`01` 对每个静态导入槽取 `ExportAnswer` 并消费 `IatSlotPlan`；**只有 `materialize_value=true` 才写槽 = 02 的 `guest_fn32`（或 trap 值）**；
   `CallOnlyFolded` 且无数据读/取址/未知间接时**不写槽**（保持 PE 映射的文件内容），`03` 直接生成 host wrapper 调用（不经 IAT/函数表）。当前 `wsprintfA` 68 点即此例（61 direct + 7 IAT 均折叠）；
   不得把未物化槽当调用目标/函数指针。`03` 的直接调用不等同于“读写 IAT 槽”；`guest` 机器形态 `call [IAT]`/唯一 `mov reg,[IAT]; call reg` 由 03 折叠，生成形态是直接 `lift_shim_<symbol>`。
   **模块句柄不是 IAT 值/handle 表项**。
4. **直接调用与按需物化的间接目标**：所有静态 T1 直接调用 `lift_shim_<symbol>`（canonical host 签名），**不依赖 IAT 槽/合成值/表项**；若某个槽按 `IatSlotPlan` 物化了
   `guest_fn32` 并建了 `FnTableEntry`，该值/表项也必须指向同一 host callable/ABI。**不能出现**“只有直接调用能工作、按需物化的数据值/间接调用就 miss”的两套实现
   （旧 `defects.md#BUG-25` 的教训，按新模型重述）。**当前 `wsprintfA` 68 点全部折叠，不进入该间接路径**。
5. **运行期注册**：当前集合内所有 shim/COM/回调/回调目标的值都在构建期确定；因此 `02::register_host_function`/`register_runtime_target` 在本作**正常路径为空实现/不使用**。
   若将来有真正运行期产生且无法构建期枚举的 guest 可见目标（插件、运行期生成的导出、未知动态名的 trap 目标），再启用该接口；
   其时序/值确定性由 02 保证。`GetProcAddress` 对未知名字按 §2.4 返回 NULL，不触发运行期发号。
6. **构造期检查**：**按需物化**的 `guest_fn32` 与 guest 镜像 EA/堆/栈/句柄窗口、01 模块假句柄值域、04 `ValueRange` 无冲突（04 提供 `validateValueRange`；02 发号，01/12 校验）；
   重复值/冲突 = 构建错误；已物化的 IAT binding 必须全部解析到同值；已建 `FnTableEntry` 必须与 `ShimCatalog` 的声明/`guest_fn32` 一致；`CallOnlyFolded`/无数据读槽不得有值/槽写/表项，12 校验 plan 与无多余物化。
7. **`ShimTable` 运行期**：`ShimCatalog` 是声明/ABI/实现/trap/`host-varargs` 契约的只读回答；`ShimTable` 只含按需物化的 `FnTableEntry`/`guest_fn32`（当前 `wsprintfA` 无表项）。查询无锁；`catalog_by_guest_fn32` 仅对已物化值/trap/诊断可用；`resolve_dynamic_export` 查不可变 catalog。
8. **`ModuleScope`（A29）**：10 的 catalog 按 01/12 的 scope 生成 AGERC 的 `ExportAnswer`。in-scope 时 01 把导出 EA 交给 03 生成 body；
   shim-only 时 10/01 必须给 21 个导出 + entry 的实现或 trap（可在导出 EA 上 override 或 02 合成值），**不生成 03 body**；不得默认 0/stub；
   `D13` 不替代显式 scope。
9. **profile（A10）**：10 catalog 依据 `GuestEnvProfile.fls_exports`（01 拥有；默认 `Present`）回答四个 `Fls*`：Present 时必须回答 `Implemented`（05 值/回调、11 `_freefls`）；
   只有显式 `AbsentXp` 变体全 absent，并登记 TLS fallback/PTD 差异。profile 字段由 01/12 pin，10 不自行硬编码。
10. **`wsprintfA` host-varargs（A7/A24，最终 IAT 口径）**：10 的声明/实现是 host C++ 变参 `int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`；`ShimDecl`/`ShimCatalog` 保留 `CallForm::HostVarargs` 与
    `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 契约（`ShimEntry` 仅在按需物化时出现，当前无）；12 生成头区分 guest-varargs 与 host-varargs 入口。
    **当前 68 个可见点（61 direct + 7 IAT）全部折叠、无调用外 IAT 读/取址 → 不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；
    03 对 68 点按 **T1** 生成直接 host 变参调用（生成形态 `lift_shim_wsprintfA(...)`，不是 IAT load/`lookup_fn32`/invoker）；guest 机器形态的 `call [IAT]`/`mov reg,[IAT]; call reg` 被折叠。
    仅在**未来**出现数据读取/取址/未知间接而按 `IatSlotPlan` 物化时，02 才按需建 host-varargs 表项（不能套固定 `InvokerFn`）；**68 点不请求/不使用 T4**。
11. **T4 审批（A33）**：10 不定义 T4 审批类型/清单，也不生成 T4；T4 只由 02/03/12 的显式批准站点使用（默认清单为空）；10 的 `wsprintfA` 68 点全部 T1；
    T2/T3 不匹配按 02/03 的 T3/typed trampoline 或 trap 处理，不自动降级 T4；12 发现未批准 T4 即构建失败。

### 3.3 运行时对象与注册表

**`ShimCatalog`**：10 的声明/身份/ABI/实现/trap/`host-varargs` 契约的只读回答；**不要求 `guest_fn32`/`FnTableEntry` 存在**。
**`ShimTable`**：只含**按需物化**的 `ShimEntry`（按 symbol 与按 `guest_fn32` 索引）；`ShimEntry` 至少有：
`symbol_id, module, name/ordinal, abi_id, host_type (HostTypeSpec), fn_entry (02 `FnTableEntry` 视图: host_fn/invoker/abi), export_state, last_error, callback_spec_ids, flags`。
`ShimEntry` 不另造 ABI/函数表；`fn_entry` 指向 02 的表项（`guest_fn32`、`host_fn`、`invoker`、`abi` 同源）；**`CallOnlyFolded`/无数据读的静态 IAT 不建 `ShimEntry` 的 `guest_fn32`/`fn_entry`**。
**当前 `wsprintfA` 68 点全部折叠、无调用外 IAT 读/取址 → 无 `wsprintfA_fn32`/无 `wsprintfA` 的 02 表项/无 IAT 写**；`ShimCatalog` 的 host-varargs 契约仍在，未来按需物化时才建 `ShimEntry`/表项。
**`ShimEnv`**：进程级服务集合（§4.2）；每个 guest 线程通过 05 的 `GuestThreadCtx` 找到当前 `ShimEnv`（或全局单例），
不需要往每个 host 函数加隐藏参数。**`ShimCall`**：每次调用/回调的**诊断与上下文记录**（符号、caller site、嵌套深度、线程、outcome），
由 wrapper/框架压在 05 线程状态的栈上；**不是参数载体**。实现函数只通过 host 参数拿值，通过 `ShimEnv`/05 ctx 拿服务与当前线程。
**`ShimThreadState`**：`last_error`（真值在 05 ctx 或 10 的每线程映射；与 05 对齐）、当前 `ShimCall` 深度、宿主服务线程标记、
当前消息/窗口泵状态（窗口服务内部）。**不以 `thread_local` 存 guest 真值**（guest 值由 05 ctx 拥有；host 线程本地只许放 host 内部状态）。

**注册/查找路径**：
- 静态导入/直接调用：编译期直接到 host wrapper；不需要查 `ShimTable`。
- 间接目标/trap：02 表解析；Trap 是 ABI 无关的特殊目标（02 调用 trap，不读 guest 参数）。
- 动态导出：`ShimCatalog::resolve_dynamic_export`（只读）→ `guest_fn32`/错误；不查宿主。
- `LastError`：当前 guest 线程 ctx；host 服务线程不写 guest LastError。
- 线程安全检查：只读表无锁；动态注册（若将来启用）由 02 锁保护；`10` 的 `ShimEnv` 初始化在 guest 入口前完成。

### 3.4 shim host ABI / wrapper

**canonical host 签名**：由 02 的 `GuestAbi` + `HostTypeSpec` 生成；10 的实现按此签名写。**guest 自定义 varargs/T** 的
栈参数区是 `g32 arg_area`（必要时再一个显式 `u32 slot_count`），`VarargBlock` 只是 02 的描述标记；**host-owned varargs 例外**：`wsprintfA`
（A7/A24）直接是 host C++ 变参函数 `...`，不经 `arg_area`/`guest va_list`。示例（仅示意，实际由 02/12 生成头）：

```cpp
// 取值类型：guest 位宽/02 规范类型；不出现宿主指针、host 聚合
using g32 = std::uint32_t;
using g64 = std::uint64_t;

g32 LoadLibraryA(g32 lpLibFileName);
g32 GetProcAddress(g32 hModule, g32 lpProcName);
// A7 例外：host C++ varargs 入口；固定两参 + 每个 guest 4B 栈槽一个 host u32 vararg（64-bit/double 两槽）
int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...);
int32_t MessageBoxA(g32 hWnd, g32 text, g32 caption, g32 type);  // stdcall; 返回 ID*（int）
float D3DXVec3Length(const g32 p);                               // guest ST0 返回；02/09 lower
std::uint64_t Shm64BitReturn(...);                               // EDX:EAX host 返回；02/03 lower
// 间接/回调用 02 的 GuestCallFrame/GuestRetBuf/InvokerFn（不是 10 的自有调用结构）
```

规则：

- **不使用 guest 寄存器/栈**；不`__asm`读 ESP；不计算 `ret n` 的栈清理。参数按 02 的 `HostTypeSpec`（32 位值/64 位值/float/double/`g32 arg_area`/`out_slot`）传；10 不把 guest 寄存器映射带进实现。
- **指针/句柄都是 g32**：实现用 04 的 guest 访存 helper（带检查/`FaultRecord` 边界）读 guest 内存；用 `HandleRef`/对象表解引用句柄；不把 g32 强转 host 指针。
- **字符串**：A 串按 profile 的 CP932 解码；W 串 UTF-16；用 `TextService`（与 11 共用）；不调用宿主 `MultiByteToWideChar`/`GetACP`（值来自 profile）。
  输出缓冲区按 API 文档处理容量/截断/返回长度；不越界写。
- **varargs（A7；guest 自定义/T）**：`02/03` 在调用点物化 guest 32 位参数块（`arg_area`，含固定/可变栈参数按 `GuestAbi`/`ArgAreaMode`）；被调 guest/T 以 `g32 arg_area`
  （+ 可选 `u32 slot_count`）接收，并按格式串/`first_vararg_stack_off` 在块内读取 32 位槽。**不使用按值 `VarArgSpan`/host 聚合；也不把 host `va_list` 当 guest `va_list`**。
  `slot_count` 若 02 声明则给调用点已知的槽数；读取超出已物化块是 guest UB，按 API 合同诊断/停止而不越界读 guest。
- **varargs（A7/A24 host-owned 例外：`wsprintfA`）**：`wsprintfA` 的 host 入口是 `int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`；03 的调用点把每个
  **guest 4 字节栈槽**作为 host `u32` vararg 传入（64-bit/double 值占两槽）；shim 用 host `va_list` 读 `u32` 槽，再按格式串重建（64-bit 从两槽拼、double 从两槽等）。
  **不走 guest `g32 arg_area`/guest `va_list`；不做 per-arity wrapper**；`ShimCatalog` 保留 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 契约；**当前 68 个可见点（61 direct + 7 经 IAT）全部折叠、无调用外 IAT 读/取址 → 不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；未来数据读/取址/未知间接时才由 02 按需建 host-varargs 表项（不能套固定 `InvokerFn`）。
  **68 点按 T1 直接调用，无 T4**；固定 arity/vararg slot 0–7 分布 0:16/1:31/2:17/3:2/4:1/7:1。**guest 机器形态**是 `call [IAT]`/`mov reg,[IAT]; call reg`；**生成形态**是直接 `lift_shim_wsprintfA(...)`，不保留 IAT load/`lookup_fn32`/invoker。
  **`_sprintf_s`/`_printf` 固定为 T（A35/D14）**：guest CRT；调用点 guest `g32 arg_area`/guest `va_list`；不调用 `FormatService`；**10 不实现/不转它们的 host varargs**。host 槽/`va_list` 只服务 `wsprintfA` 等 host-owned 入口。
- **sret**：若 `GuestAbi.sret` 为真，02 把隐藏返回指针作为显式 guest 指针参数（`g32 sret`）或写 `arg_area` 对应槽；实现把结果写 guest 内存并返回规范值；
  不依赖 host 按值聚合返回（两端 host sret 阈值不同，`abi-signature.md` §1.6）。
- **float/double**：D3DX 等返回 ST0 的导出由 02/03/09 负责 lowering；10 的实现返回 host `float`/`double`，计算按 09 的 FP 模型；
  不在 shim 内偷偷改变宿主舍入模式。参数若是 float/double，由 02/03 传 host 值；不读 guest x87 栈。
- **按值结构体**：02 把聚合放入 `arg_area` 的 guest 内存（host 不以聚合按值传）；实现按 guest 布局读；不把 host struct 布局当 guest 布局；
  不把 host 对象指针交给 guest。
- **返回值**：`BOOL`/`HRESULT`/`MMRESULT` 等用 32 位值；`EDX:EAX` 用 `uint64_t`；ST0 用 float/double；清栈是 `GuestAbi` 元数据，由 02/03 负责。
  10 的 wrapper 不得再写“返回后 ESP 增加”这类旧逻辑；返回值由 02 的 `ReturnDesc`/`GuestRetBuf` 语义一致表达（typed 直接调用可直接读 host 返回值）。
- **异常/隔离（A25）**：
  - **完整集同线程可传播 guest 异常的 shim 帧**：必须可展开、**不得 `noexcept`、不得 `catch(...)` 吞**；guest 异常族让它穿过（由 host unwinder/06/07 处理）。
  - **不位于 guest 异常传播路径上的 shim 帧**（host-only 服务、异线程/线程入口/FLS 边界、Stage 0 全 terminate 路径）可以 `noexcept`/边界 catch，但不得吞掉 guest 异常族；
    异线程/线程入口/FLS 边界捕获后按 07 的 `guest_unhandled`/终止（exit 3，不跨线程传播）；Stage 0 一律 terminate。
  - **host 异常**（`std::bad_alloc`、宿主库/服务错误、shim bug）：边界捕获并转 **exit 4 / host fatal**（可诊断），不得变成 guest 异常、不得被 guest `catch(...)` 接住。
  - 04/05/06/07/11 的接口调用可能抛 guest 异常（同线程回调）；wrapper 保持可展开。`ShimBoundary` 只分类/记录，不是新的 fault 类型（唯一记录是 07 的 `FaultRecord`）。
- **call-site 诊断**：03 可在调用前设置每线程的 `ShimCall::site`（可选、诊断用）；wrapper 读取并在 trap/诊断中使用，不改变 host 签名。
  没有 site 时打印符号/线程/可用栈信息；不伪造 guest EIP。
- **参数校验**：无效句柄/参数用文档失败；`E_POINTER`/`ERROR_INVALID_PARAMETER` 等；**不**把每个无效值都 abort（G9）。
  但内部不变量（对象表损坏、wrapper 与声明 ABI 不一致、guest 目标表中本该存在的实现缺失）= host fatal（exit 4）；未实现 API/不支持功能 = guest 侧 trap（exit 3）。

**`wsprintfA` 归属（A7/A24，与 11 说清）**：
- **API 事实（最新澄清）**：`user32!wsprintfA` 是 Win32 API（route S）；**68 个可见点**（61 direct + 7 经 IAT 间接；`abi-signature.md` §1.3 旧 61 见 §1.4 更新），
  x86 cdecl varargs；每点静态变参槽数（用户口径“固定 arity”）0–7、分布 **0:16 / 1:31 / 2:17 / 3:2 / 4:1 / 7:1**（`CallSiteAbi.vararg_slots`；`HostVarargsEntry.fixed_arity=2` 是 `lpOut/lpFmt` 固定前缀、`max_vararg_slots=7`）；**68 点均静态 direct/IAT = T1（无 T4）**。
  返回值 = 写入字符数；**输出上限 1024 字符（Win32 文档）**；无 size 参数；不设 LastError（按文档不保证）。旧实现的 4096 护栏**不是** guest 合同，不继承。
- **host C++ 变参入口**：`int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`；生成调用点把 guest 每个 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 两槽），
  不做 per-arity wrapper；shim 用 host `va_list` 读 `u32` 槽后按格式串重建；**不走 guest `g32 arg_area`/guest `va_list`**。
  **IAT 最终口径**：`ShimCatalog` 保留 `HostVarargsEntry`/`is_host_varargs` 契约；当前 68 点全部折叠、无调用外 IAT 读/取址 → **不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；生成形态直接调用 host 变参函数（不是 IAT load/`lookup_fn32`/invoker）；未来仅在 `IatSlotPlan` 要求时物化并按需建 host-varargs 表项（`invoker` 空）。
  **10** 登记/导出、读取 host varargs（buffer/format/变参）、调用 11 的 `FormatService`、写入 guest 缓冲（最多 1024 字符 + NUL 规则按 Win32）、返回长度。
- **格式化服务**：**11 拥有 `FormatService`；10 的 `wsprintfA` 强制调用**（`FormatService::format_a(const CrtFormatRequest&)`）；**输入改为 host 槽/`va_list`**：
  10 从 host C++ varargs 读出 host 槽（含 64-bit/double 两槽）并提供给 11，**不再强制 guest `g32 arg_area`**；`CrtFormatRequest` 的 host 槽读取器/`va_list` 字段由 10/11/12 对齐。
  10 不另写 formatter，也不把旧 `kernel32_string.cpp` formatter 当独立实现。格式化/类型/宽度/`%I64`/`%s`/精度/截断/`%C/%S` 的语义真源归 **11**；
  10 负责 API 合同/参数读取/写入/返回值/LastError；11 负责格式内核与 CP932/编码服务调用；12 验证。两端一致，不调用宿主 `printf`/locale。
- **`%n` 政策（10 的 API 合同）**：**默认不支持/拒绝**：遇到 `%n` 时不写穿透指针、不继续输出；10 以明确的 shim 合同拒绝（诊断 + guest 侧 trap，exit 3；不返回伪造成功）。
  若未来要兼容某个具体 `%n` 行为，必须在 10/11 的合同与 12 的验证中显式登记；11 的 formatter 按 `dialect=WsprintfA` 执行该政策。
- `_sprintf_s`/`_vsprintf_s`/`__vsnprintf*`/`_printf`/guest 变参函数：**不是** Win32 shim，归 11/03；**固定 T（A35/D14）**：guest 变参调用点由 02/03 用 **`g32 arg_area`（+可选 `u32 slot_count`）/`GuestAbi`** 物化、guest `va_list` 保持 guest；`_printf`/`_sprintf_s` 不调用 `FormatService`、不走 host varargs；`_vsprintf_s` 的显式 `va_list` 也是 guest；不共享 `wsprintfA` 的 1024/`%n`/无 size 语义。
- 其他 Win32 字符串 helper（`lstrlenA`/`lstrcpyA`/`MultiByteToWideChar`/`WideCharToMultiByte`/`LCMapString`）是 10 的 Win32 API；
  编码/大小写/locale 的共享服务与 11 的 CRT 必须一致（§4.4）。

### 3.5 句柄与对象生命周期（与 04）

**`HandleKind` / `ObjectKind`（A8，与 04 对齐）**：采用 04 的 `HandleKind`（内核对象种类 + `Other`）**不做第二套枚举**；
10 的 `Find/Window/Menu/RegistryKey/Gdi*` 等由 `ShimObject::ObjectKind` 二层表示，`HandleKind::Other` 的 payload 必须指向 10 的 `ShimObject`（04 不解释它）；04 的
`HandleKind::Module` 已删除。若将来需要新增 04 枚举种类，必须与 04 同步冻结，不能半途两套。
**模块句柄不是 handle-table 条目**：guest 模块 handle = 镜像 base（01 模块表）；shim 模块 handle 在 01 的独立值域，04 用 `reserveValueRange`/`validateValueRange`
保留/校验（非页区、不提交页）；**10 不把模块句柄登记为 handle**，也不使用 `HandleKind::Module`。
**COM 对象不是 handle**（不进 handle table；guest 接口指针是 guest EA）。**伪句柄**（`GetCurrentProcess=-1`、`GetCurrentThread=-2`、
`STD_*`、`NULL`、`INVALID_HANDLE_VALUE=-1`）由 API 特判，不占表槽；`INVALID_HANDLE_VALUE` 与 `GetCurrentProcess` 的数值重叠按 API 语境区分。

**`ShimObject`**（host 侧对象；payload 指向它）：

```cpp
enum class ObjectKind : uint16_t { File, Find, Event, Mutex, Semaphore, Thread, Heap, Window,
                                   GdiDc, GdiFont, GdiBitmap, GdiFontMem, GdiRegion, Menu, RegistryKey, Other };
struct ShimObject {
  ObjectKind kind;
  std::atomic<std::uint32_t> refs{1};     // 10 自己的对象引用；04 HandleRef 是另一层租约
  virtual ~ShimObject() = default;
  virtual bool waitable() const { return false; }
  virtual void finalize(ShimEnv&) {}   // 不持锁、可调用 guest（同线程）或延后
};
```

- **创建/插入**：先在 04 的堆/服务里构造 guest 可见对象（如文件/事件），在 10 的对象表中创建 `ShimObject`，再 `04::HandleTable::add(HandleKind, payload, destroy, &out_handle)`
  （04 返回 `Result`）；`HandleKind::Other` 必须用带 `ObjectKind` 的 `ShimObject`。任何一步失败回滚，返回文档失败 + LastError（如 `ERROR_NOT_ENOUGH_MEMORY`），不泄漏。
- **句柄解引用（A8）**：只走 04 的 **`HandleRef acquire(handle, expect_kind, &ref)` / `release(HandleRef)`**：在表锁内校验值/槽/代际/kind 并+ref；10 不保留裸 `get()` 指针。
  `close` 让句柄从查找域消失，`destroy` 在最后 `HandleRef` 释放时于锁外调用；对象表/对象状态锁在 `HandleRef` 之外获取。若 04 的 `acquire` 失败，按 API 文档返回（无效/过期句柄），
  不使用其他对象。
- **关闭语义**：`CloseHandle`/`DeleteObject`/`FindClose`/`RegCloseKey` 等只移走句柄/释放引用；最终销毁由最后一个引用触发；**不持锁调 guest**。
  句柄关闭后旧值按 04 的槽/代际规则无效；使用旧句柄返回文档失败（`ERROR_INVALID_HANDLE` 等），不 abort。后台服务（音频/时钟）持有对象引用时，
  句柄关闭不立刻销毁宿主对象，直到服务释放。
- **等待对象**：Event/Mutex/Semaphore/Thread 实现 `waitable`；等待/超时/自动复位/手动复位/`WaitAll`/`WAIT_ABANDONED`/递归 mutex 由 10 的
  `SyncService` + 宿主 mutex/CV 实现（05 提供线程句柄 signaled 状态与唤醒）。**等待时不得持对象锁/表锁/服务锁**；等待的唤醒条件与
  句柄关闭竞争要按 04 的引用/代际规则处理。**不把宿主对象句柄给 guest**（不是透传）；guest 拿到的只是 `win_handle32`。
- **命名对象**：Event/Mutex/Semaphore 名字空间是进程内 guest 命名空间（大小写敏感，按 Windows 内核对象命名约定）；`Create*` 的
  SECURITY_ATTRIBUTES/继承标志**记录但不影响**（无子进程）。Named lookup 需要全局表/锁，查找到后引用计数；不在持锁时唤醒/回调。
- **guest 内存中的同步对象**：`CRITICAL_SECTION` 等是 guest 分配的结构体，不是 handle；10 用 **EA → host sync object** 的侧表，
  同时维护 guest 可见的字段（如 owner/recursion）以符合 Windows 结构字段；`Enter/Leave/Delete` 是 API；线程退出/异常时按 Windows 语义处理
  owner/abandoned；不用 host 指针填充 guest 结构。侧表条目在 `DeleteCriticalSection` 释放；泄漏按 guest UB 处理但要有诊断。
- **对象销毁中的 guest 回调**：若对象持有 guest COM 引用（如 DShow 图、D3D 对象引用 guest 对象），`finalize` 需调 guest `Release`；这只能在
  **调用 Close/Release 的 guest 线程**、无锁状态下做（回调规则）；不得由 host 服务线程触发。若关闭发生在 host 线程（不应发生），延后到
  guest 线程/进程退出，不调 guest。
- **对象类型的具体语义归子系统**：文件（VFS/共享/属性/时间）、GDI（DC/字体/region）、窗口（消息队列）、D3D/DDraw/DSound/DShow（COM/状态）、
  堆（04 HeapSet）、线程（05 ThreadControl）。10 只规定共同的句柄/生命周期/锁规则。
- **进程退出**：`ExitProcess` 不运行 guest FLS/析构；宿主服务停止/释放；不等待其他 guest 线程（Windows 语义）；不把进程退出变成 guest 异常。

### 3.6 COM / vtable / 对象布局

**host 对象**：
- `object_ea`：guest 堆（04）上的对象块，偏移 0 是 vtable 指针（32 位 `vtable_ea`），其余是 host 实现私有、guest **不应**直接读写的内存；
  接口指针 `this_ea` 可能是对象块或调整后的接口视图（多接口/多继承调整）；`[this_ea]` 指向该视图的 vtable。
- **vtable 块**：按接口（或接口+视图）放在 guest 堆，槽值是 catalog 里该接口方法的 `guest_fn32`（IUnknown 的 QI/AddRef/Release 可共享/统一）；
  未实现方法槽是 **trap `guest_fn32`**；槽数/偏移按标准接口（SDK）顺序，不用旧实现的偏移自创。vtable 在对象暴露前写好；多个对象可共享只读 vtable。
- **host 状态**：`ComObjectState` 在 host（refcount、接口/视图映射、`this_ea→object` 表、子系统状态）；`ComObjectView` 记录 `this_ea`/`vtable_ea`/接口。
  对象表键是 guest EA；可带 host 代际用于内部缓存，但 guest 的 `this` 是裸 32 位接口指针；重用 EA 的 UAF 是 guest UB。**不把 host 指针/`std::shared_ptr` 放进 guest 块**。
- **`QueryInterface`**：比较 16 字节 IID；支持列表来自类/接口描述；未声明 → `E_NOINTERFACE`；已声明但未实现 → trap（§2.4）。
  `IUnknown`/`IDispatch` 等按标准；`AddRef/Release` 用宿主 refcount（线程安全）；`Release` 到 0 的 finalization 规则见 §3.5。
- **`CoCreateInstance`/工厂**：CLSID → 类描述；创建对象状态 + 主接口视图；`riid` 若是类支持接口返回对应视图；否则 `E_NOINTERFACE`；
  不调用宿主 COM/注册表；不做运行期 C++ RTTI 生成。`CoInitialize/CoInitializeEx/CoUninitialize/CoFreeUnusedLibraries/CoAddRefServerProcess/CoReleaseServerProcess`
  按文档/最小语义（每线程 apartment 状态；无 marshaling；见 §3.8/§5.6）。
- **多视图/多接口**：`QueryInterface` 可返回调整后的接口指针；`this` 到对象/接口的解析由 `ComObjectView` 表；接口方法 wrapper 的第一参数是 `this`（guest ABI）。
- **guest 对象调用**：`GuestComInvoker::call(iface_ea, vtable_slot, ...)`：
  1. 读 `vptr = guestMem.rd32(iface_ea)`；2. 读 `fn = guestMem.rd32(vptr+slot)`（越界/未提交按 guest fault/文档失败处理——由接口合同定）；
  3. `02::FunctionTable` 用 `fn` + 接口方法的 `GuestAbi`/`AbiId` 解析 `FnTableEntry`（`host_fn`/`invoker`/`abi`）；构造 02 `GuestCallFrame`（`arg_area`/寄存器槽/`this`/返回槽），
     同线程调用 `invoker` 或已知 ABI 的 typed trampoline；4. 返回写 `GuestRetBuf`；5. 异常/线程规则按 §3.7。10 不构造自有 ABI/调用结构。
- **ABI 来源**：DShow/DDraw 等接口方法的 `GuestAbi`/`AbiId` 由 02 的标准 COM 签名（stdcall/`this` 首参）产生；接口描述给出参数个数/类型/返回类/槽偏移。
  若 guest 对象的实际实现有不同 ABI（函数指针 cast 等），02 必须能按目标函数生成变体/adapter；不匹配 → abort（不猜）。
- **guest 对象 vtable 的内存布局**：guest 自己写；10 只读，不改、不复制到 host；若 guest 的 vtable 槽指向 shim（例如某对象用 host 的 QI），02 解析到 shim。
- **对象/接口命名**：catalog 用稳定名字（`IDirectSound8::CreateSoundBuffer` 等）+ IID/偏移；诊断里给接口+槽偏移+方法名，便于发现缺口。
- **线程安全**：`ComRegistry` 的条目增删用锁；方法派发路径对不可变 vtable/描述无锁；对象状态由每对象锁保护；`Release` 到 0 的析构在锁外、当前 guest 线程；
  不在 COM 锁内调 guest 或做阻塞等待。

### 3.7 回调进入 guest（同线程/异线程/线程入口）与异常边界

**规则（与 05 §3.6 对齐）**：

1. **同线程回调**（WndProc/Enum/COM/DShow guest vtable/对话框定时器消息等）：当前 RSP 已在 guest 线程的 arena 栈上，**不切栈**；`10` 解析
   `guest_fn32` → `02` typed host 函数 → 直接 host 调用。调用前**不持任何 10/04/01 锁**；调用后按文档返回。回调内可重入任意 shim；
   10 的嵌套调用记录按线程栈深度计数（诊断/防无限递归可设阈值，但默认不改变语义）。
2. **异线程回调**：只有 WinMM TimeProc（以及未来明确登记的异线程回调）。`10` 的 timer 服务线程是 **host-only**，从不直接调 guest；它把到期事件交给
   `05::WinmmCallbackRunner::invoke(const GuestCallFrame&, const WinmmFire&)`：05 绑定专用 WinMM ctx、切到该 ctx 的 arena 栈、设置 host 栈界、执行边界 catch、
   用 02 的 `InvokerFn`/typed trampoline 调 guest 函数，返回后解绑、切回服务线程 OS 栈。`10` 的服务线程在 `invoke` 期间**不持服务锁**；回调可重入 `timeSetEvent/timeKillEvent`。
   10 的 timer 服务构造 `GuestCallFrame`（`arg_area`/5 个 stdcall 参数），不自己铺 guest 栈。
3. **线程入口（A16）**：`CreateThread` 的 start 由 `05` 的 `prepareGuestThread` 解析（02 的 `guest_fn32`/ABI）；`05` 建 `ThreadControl`/ctx/栈，
   `10` 先请 05 `prepare` 再经 04 建线程 handle（回填 `commitThreadHandle`）再调 05 `startGuestThread`，失败按 05/10 约定回滚；`10` 返回 handle。
   `10` 做 Win32 参数校验/错误码/`lpThreadId`/`CREATE_SUSPENDED`/`ResumeThread`/`GetThreadPriority` 等 API 外壳；不解析 start、不建 ctx/栈。
   线程入口边界把未捕获 guest 异常终止（不传播回 host 线程调用者）。
4. **FLS 回调**：`05` 在线程退出时（ctx 仍有效、arena 栈上）用 `02` 调 guest `void (PVOID)`；`10` 的 `FlsAlloc` 只是把 callback 交给 05 服务（默认 profile 导出 4 个 Fls*）。
5. **host-only 服务线程**（音频设备、媒体解码/时钟、GPU 呈现等）：**不得调用 guest**。它们只能：消费/生产 host 缓冲区、设置 guest 可见的
   event/handle signaled、加入队列、写诊断；需要 guest 处理时，通过消息/事件让某个 guest 线程在它的 APIs/消息泵中处理（外部驱动）。
   违规（host-only 线程试图调用 guest）必须被 05/10 检测为 host fatal（诊断/exit 4），不能偷偷切栈。
6. **消息/窗口（A16）**：host 窗口/输入设施只往 guest 线程的 **`MessagePort`** 投递；`WndProc` 只在拥有窗口的 guest 线程的 `GetMessage/PeekMessage/DispatchMessage`
   等调用中被调。跨线程 `SendMessage` 入同步队列并在目标线程处理（阻塞发送者，语义同 Windows；目标线程不泵则可能死锁）；不切栈、不跨线程传播 guest 异常。
   **`MsgWaitForMultipleObjects`/`WaitMessage`**：10 的 `MessagePort`/消息服务负责消息队列、匹配、`wakeMask` 与唤醒；05 提供 `ThreadControl.wait_state` 与
   `ThreadWait::wait(ThreadControl&, WaitPredicate, timeout)`/`ThreadWait::wake(ThreadControl&)` 只做阻塞/唤醒（不解释消息/对象）；10 构造谓词/等待并在到达/超时时唤醒；
   `GuestThreadCtx.message_port` 只保存 10 的 handle（05 不持有/不解释队列）。
7. **异常边界（A25；与 05/06/07 一致）**：
   - **完整集同线程可传播 guest 异常的 shim 帧**：必须可展开、**不得 `noexcept`、不得 `catch(...)` 吞**；guest 异常（C++/SEH/translator 的 host 表示）可以穿过 shim 帧，
     沿 host unwinder 回到 guest 的 catch/上层；shim 必须在调用前释放锁/资源或 RAII 保证展开后状态一致。**只有不位于 guest 异常传播路径的 shim 帧**才可 `noexcept`/边界 catch。
     **A1**：硬件 fault/SEH4 的“先描述符链搜索、选中后才展开”由 07 驱动；10 不发起 host-unwinder 搜索，也不把 shim 帧当 guest SEH4 帧。
   - 异线程 WinMM/线程入口/FLS：入口边界捕获 guest 异常族后**按 07 的 `guest_unhandled`/终止**（exit 3），不向服务线程传播；Stage 0 相同。
   - Stage 0：任何 guest throw/fault/`RaiseException` 终止（07 的 Stage 0 合同），shim 帧无 guest 异常传播责任。
   - host 异常：shim wrapper/服务入口捕获并按 **host 内部失败（exit 4）/服务失败**处理；永不进入 guest 的 catch/translator；host 服务线程自己捕获后报错/设故障状态。
   - 回调目标缺失/ABI 不匹配/函数表 miss：guest 侧 trap/终止（exit 3；按 02/07 的 miss 分类，不是 guest 异常、不调用 translator）；内部表损坏才是 host 失败（exit 4）。未实现 API/不支持功能同样是 guest 侧 trap（exit 3，见 §5）。
8. **不伪造 guest 栈帧**：回调参数是 host 值；不写 guest `esp`/返回地址；不保留旧 `GuestCallStack` 的续延/哨兵/`take_control` 语义。
   若 guest 代码在回调里取 `&local`/`&arg`（03 物化），它在 arena 里有地址；host 栈帧本身的返回地址不是 guest 可观察对象（05 §3.6 第 7 条）。
9. **回调重入与对象锁**：回调前不得持对象锁；回调返回后重新校验对象代际/有效性（对象可能被回调释放/关闭）；使用引用租约保证对象在回调期间不被销毁。
10. **回调返回的异常/值**：按 API 文档（如 Enum 回调返回 0 停止、WndProc 返回 LRESULT）；`10` 将 host 返回值写回 API 结果；不忽略返回值。

### 3.8 重入、线程安全与锁纪律

- **真线程**：主线程、DirectSound feeder（guest `CreateThread`）、WinMM 回调 ctx（05）、host-only 服务线程。10 的 shim 对象/服务在这些线程上
  并发被访问（DSound feeder 调 Lock/Unlock/事件等待；主线程调 GUI/D3D；host 服务线程只碰内部 host 数据）。
- **锁类**（建议；最终实现命名由 12/实现定）：
  1. 04 内部（arena/handle/heap/页状态）锁——10 不假定可重入，不持任何 10 锁时调用其接口；04 保证不在持锁时回调 guest。
  2. 01 模块表锁——`LoadLibrary/GetProcAddress` 等；10 不持 10 锁调用 01 的加载；
  3. 10 对象表/注册表锁（按需；尽量每对象/每服务）；COM registry 锁；命名对象表锁；
  4. 每对象状态锁（D3D/DDraw/DSound/GDI/文件/COM）；
  5. 同步对象内部锁/CV（等待用）；
  6. 消息队列锁（每 guest 线程 `MessagePort`）。
- **规则**：
  - **不持锁调用 guest**（回调/COM/线程入口）；不持锁做阻塞等待；不持锁调用可能回调 guest 的 04/01/05/06/07/11 接口（除非该接口合同保证不回调）。
  - 锁序：尽量不嵌套；必须嵌套时按“表/容器 → 对象”且不反向；**禁止**同时拿两个对象的锁（先取引用、释放、再取另一个）；等待/唤醒在锁外使用原子/CV。
  - 访问某对象：先通过 04 handle acquire/对象表取得引用；释放表锁；再取对象锁；回调前释放对象锁；回调后重新验证。
  - 只读数据（catalog/vtable/接口描述）初始化后不可变，可无锁读；对象表条目增删加锁，但方法派发热路径尽量无锁查只读描述。
  - per-object 引用计数用原子；`Release` 到 0 在锁外做 finalize；finalize 若需回调 guest，必须当前是拥有者 guest 线程且无锁；否则延后。
  - 同步对象（Event/Mutex/Semaphore/Thread wait）：等待不持对象锁；wake 时检查超时/关闭；使用 CV/原子；**不**把宿主锁对象句柄给 guest。
  - 消息端口：入队/出队加锁；`WndProc` 调用在出队后、无锁；跨线程 `SendMessage` 用请求块和 CV，目标线程处理；**不**在端口锁内调用 guest。
  - 不能沿用旧 `GuestToken`/GIL/单令牌：所有共享状态都要按上述设计；`GuestToken` 的旧实现只作反例（§7）。
- **性能**：避免全局锁；per-object/per-thread；不在一帧热路径打周期性日志（AGENTS §12.8）；慢路径（诊断/trace）opt-in。

### 3.9 错误语义 / LastError / TLS / 生命周期

**错误域**：`ShimError` 支持 `Win32Error`（`GetLastError`/BOOL/NULL）、`HResult`（COM/OLE）、`MMRESULT`、`DSERR`、`D3DERR`、`LONG`（UEF 返回值）等；
实现返回文档值；不在错误里放 host `errno`/host HRESULT 语义？COM HRESULT 常量按 Windows 值（如 `E_FAIL=0x80004005`）——这些是 guest 可见标准值；
不调用宿主 COM 生成错误。

**`LastErrorPolicy`**（每 API 在 catalog 声明；默认按文档）：
- `Leave`：成功/失败都不改 LastError（除非 API 文档另有规定）；大多数 Win32 API 在成功时不清 LastError。
- `ClearOnSuccess`：成功时清 0 或按文档；如 `TlsGetValue`/`FlsGetValue` 成功清 LastError（文档要求，便于区分 0 值）；按 02/10 的表。
- `SetOnFailure`：失败时写文档错误；成功不改。
- `API-specific`：需要查文档的具体语义（例如 `GetLastError` 在 `SetLastError` 后返回、`GetFileAttributes` 的 `ERROR_FILE_NOT_FOUND`、`GetProcAddress` 的 127、
  `LoadLibrary` 的 126/193、`CreateFile` 的 `ERROR_FILE_NOT_FOUND`/`ERROR_PATH_NOT_FOUND` 等）；在实现中逐 API 覆盖并在 catalog 标注。
- `GetLastError`/`SetLastError` 是 shim：真值在 05 ctx 的每线程 `last_error`；不用宿主 `GetLastError`。
- **错误表**：`ERROR_INVALID_HANDLE=6`、`ERROR_NOT_ENOUGH_MEMORY=8`、`ERROR_INVALID_PARAMETER=87`、`ERROR_INSUFFICIENT_BUFFER=122`、
  `ERROR_MOD_NOT_FOUND=126`、`ERROR_PROC_NOT_FOUND=127`、`ERROR_BAD_EXE_FORMAT=193`、`ERROR_DLL_INIT_FAILED=1114` 等。`FileName`/`ERROR_FILE_NOT_FOUND=2`。
- **10 的 fatal/guest-visible 分层与退出码（A28）**：
  - **API 文档失败**（无效句柄/参数、OOM、文件不存在、无设备等）：返回文档值 + LastError；不退出、不算 fatal。
  - **启动/装配/profile/catalog/`ModuleScope` 配置错误**（10 在 guest 执行前发现，或 01 的 pin/装载失败）：归 **01 的启动/pin/配置合同 → 退出 2**；10 以结构化错误报告，不把它伪装成 guest API 失败。
  - **guest 调用到“目标 OS 存在但未实现/本版不支持”的 API/功能**（trap：MF/ConcRT/计时器队列/UMS/WMV-MP4/未实现的 User32/D3D9 槽等）：**guest 侧 trap/terminate → 退出 3**；
    不跑 guest SEH/translator/描述符搜索；10 记自身诊断后调用 07 的 **`guest_trap(TrapKind::Other, guest_ea, site_id)`**（无 `FaultRecord`）/已有 07 记录时 `guest_terminate(record, why)`；由 07 按 FB-D7 出日志/退出码。10 不自己造 fault 类型。
  - **B4 的具体参数/调用方/日志**：
    - **`guest_trap(TrapKind::Other, guest_ea, site_id)`**（默认路径）：`guest_ea` = 03 提供的调用点 `ShimCall.caller_site`（guest 指令 EA；未知则 `0`），`site_id` = 03 的调用点 `site_id`（未知 `0`）；不把合成 `guest_fn32` 冒充 guest 指令 EA（它只进 10 自己的诊断行）。
      调用方：10 的 trap 目标/未实现 API/不支持功能/`RtlUnwind`/回调目标或 ABI miss/`wsprintfA` 的 `%n` 拒绝（均为 guest 侧不可继续的 shim 合同）；**不用于** guest C++ throw/硬件 fault/SEH 搜索、**不用于** host 内部失败（exit 4）、**不用于** 启动/pin/配置失败（exit 2）。
      日志：10 在调用前写一行固定字段（`origin=shim-trap`、module!name、symbol_id、target guest_fn32、caller_ea、site_id、thread、stage、reason），随后 `guest_trap` 由 07 构造 `FaultRecord` 并转 `terminate_guest_fault`（FB-D7 日志 + exit 3）。不构造/填充 `FaultRecord`。
    - **`guest_terminate(record, why)`**：仅在 10 的调用上下文**已经持有 07 产出/04 分类填入的 `FaultRecord`**（如显式 guest 访存检查/07 API 返回的记录）时使用；`why` 为 10 的 symbol/reason 文本；不改写/伪造 record 字段、不走搜索；07 按 FB-D7 日志 + exit 3。
    - 若两者都不可用/record 不合法：10 记 host 内部失败（exit 4）——**不**退回第二套终止类型；实现/联调由 07/12 检查。
  - **host 内部失败**（不变量破坏、对象表/声明 ABI 不一致、host 异常、host-only 服务不可恢复）：**退出 4**；不变成 guest 异常。
  - **guest 主动 `ExitProcess`/`TerminateProcess`**：保留 guest code，由 07/12 映射 + 完整日志；不与 2/3/4 混淆（日志 `origin` 区分）。
  - 10 不定义 `FaultInfo`/`FaultRecord`/`ForeignRecord`；`FaultRecord`/`GuestExceptionView`/`terminate_guest_fault`/`guest_unhandled`/`fault_bridge_raise` 是 07 的唯一接口。
  **不得**把未实现/不支持伪装成 `E_FAIL`/`ERROR_GEN_FAILURE` 让 guest 继续；也不得把 host 内部失败伪装成 guest-visible API 失败。
- **API 参数/指针**：用 04 的 checked 访存；失败按 API 文档返回错误（很多 API 不允许 NULL、会返回 `ERROR_INVALID_PARAMETER`/`E_POINTER`）。
  对“文档明确会产生访问异常”的 API（若存在），完整集交给 `07` 的 guest fault 机制（人工异常/地址为 API 来源）或登记偏差；Stage 0 终止。
  目前正常路径的调用都是有效指针；缺口以 probe/风险列出（§8）。
- **TLS/FLS（A10）**：`TlsAlloc/TlsFree/TlsGetValue/TlsSetValue`、`FlsAlloc/FlsFree/FlsGetValue/FlsSetValue` 是 10 的 Win32 API；值/索引/回调真源在 05。
  **默认 `GuestEnvProfile.fls_exports=Present`：四个 `Fls*` 必须导出并真实实现**（01 启动答案确定、05 保存 callback/线程退出执行、11 `__mtinit` 走 FLS/`_freefls` 释放 PTD、12 pin/验证）；
  10 的 catalog 必须按 profile 回答 `Implemented`；`FlsGetValue` 成功清 LastError（按文档）。失败返回 `TLS_OUT_OF_INDEXES`/`FLS_OUT_OF_INDEXES`（0xFFFFFFFF）并设错误；
  不在 10 复制 05 的 slot 表。**只允许显式 `AbsentXp` profile 变体**把四个 Fls* 全标 absent（CRT 走 TLS 回退/`_freefls` 不执行/PTD 释放差异由 11/05/12 登记）；
  10 不得把“必须导出”与“XP absent”同时作为默认，也不得只导出部分 Fls*。
- **异常源 API（与 07/06 对齐；A1/A2/A32/A25）**：
  - `RaiseException(code, flags, nargs, args)`：10 shim 做参数校验/读取（`nargs ≤ 15`；`args` 是 guest 指针，按 guest 32 位槽读）→ 调 07 的 raise 入口
    （07 §3.5.5：构造 guest ER/CONTEXT 后按统一搜索/终止）；**10 不自己走 SEH 搜索/不建自有 fault 类型**；Stage 0 由 07 terminate。
    code=`0xE06D7363`/`0x80000026` 的 C++ 重抛由 06/07 的 `raise_cxx_from_record`/gate 处理（A32；默认 N 不提供则响亮失败，10 不伪造）；`_CxxThrowException` 由 06 的 host throw 替代。
    `nargs > 15` 是非法参数：10 按合同拒绝/诊断（guest 侧 trap；不截断伪造）。
  - `RtlUnwind`：**07 不实现**（不是异常源；guest C++ EH 运行时的原语）。10 登记为 `PresentUnimplemented`/trap；若 guest 未替换路径调用到 → 响亮
    `unimplemented`（exit 3），不假装成功；若 11 已替换 EH 运行时则不应到达。Stage 0 同。
  - `SetUnhandledExceptionFilter(filter)` / `UnhandledExceptionFilter(ep)`：10 做 API 表面、保存/返回旧进程级 filter（guest EA）、参数读取；**07 拥有 unhandled 流程/是否调用
    guest UEF 回调/终止**（07 §3.5.7）；10 不直接调用 guest UEF 回调、不跳过 07。Stage 0 不调 guest UEF（07/06 决定），10 只保留 shim 入口。
  - `TerminateProcess`/`ExitProcess`：见下；`SetUnhandledExceptionFilter` 的进程级语义按 Windows（非每线程；并发读写在 10 的存储上加锁；guest 回调由 07 按 ABI 调）。
  - 其余 `___report_gsfailure`/`__call_reportfault`/`_abort`/`__invalid_parameter` 是 guest 代码/11 的路线，10 只提供它们用到的 Win32 API（UEF/TerminateProcess）；不重写其语义。
- **线程生命周期（A16）**：`CreateThread` 的 10 侧校验参数/错误码、通过 05 `prepareGuestThread` → 04 handle → 05 `startGuestThread`；**资源/分配/句柄失败**返回 NULL + LastError；
  **`lpStartAddress` 无法由 02 解析**按 02/03/05 的“未知目标=响亮 abort”处理（不是普通 NULL 返回）；成功返回句柄；`ResumeThread` 返回旧挂起计数；
  `ExitThread`（完整集/05 决定）不返回；`FreeLibraryAndExitThread` 等不支持（trap）；`TerminateThread`/`CreateRemoteThread*`/`QueueUserAPC` 不支持（trap）。
  `SuspendThread`/`TerminateThread` 等不要透传宿主；05 不支持时 10 给 trap/文档失败（以 05/合同为准）；`SetThreadPriority`/`GetThreadPriority` 记录/返回按 05。
- **模块 API**：`LoadLibrary`/`GetProcAddress` 等通过 01 的 `Loader` 机制；10 只做参数读取/名字（ASCII/UTF-16）/`MAKEINTRESOURCE` 序号/
  LastError/返回值。DllMain 由 01 调（entry 是 guest 代码/02 typed call）；10 不重复。`LoadLibrary` 失败不装出半模块；`FreeLibrary` 引用计数/Detached 语义按 01。
- **进程/退出（A28）**：`ExitProcess(code)` shim 记录一次性退出读数（含 guest code/origin）、按 07/12 的终止接口结束进程，不返回；不跑 guest FLS/析构（05/11）；
  不等待所有 guest 线程；不把它变成 guest 异常。`TerminateProcess` 对当前进程生效；其它进程/句柄不支持（无子进程）；`TerminateProcess` 的 guest code 映射按 07/12（日志保留完整 code，macOS 8 位映射记全文）。
  `ExitThread` 不返回（05 的线程退出协议）；`GetCommandLine`/环境/`StartupInfo` 来自 01/launch 配置，不读宿主进程的 argv/env；路径/编码按 profile。
  10 的 2/3/4 分层见 §5.6；10 不把启动/pin/配置失败（01，exit 2）伪装成 guest 退出码。
- **正常退出 `Command_Exit_Exception`（A12）**：这是 guest 代码在 `GetMessageA==0` 后抛的 C++ 异常（`0x4123C4`/`0x413551`，`startup-loading.md` §1.4.3）；
  `GetMessageA` 返回 0 后 shim 不做特殊退出（不把 0 当 `ExitProcess`）；**06 拥有唯一的 `NormalExitSpecial` call-site override**（`call_ea=0x4123C4`、owner、Stage0 disposition），
  11 的 `CrtCallOverride`/03 生成/12 验证引用它；10 不定义/不重复该 enum。S0-6A（接受 abort）vs S0-6B（特判/最小 host try）仍待用户/06；两种路径 10 的 shim 边界相同。
  `ExitProcess` 只在 guest 正常路径到达时调用；Stage 0 若 06 终止该 throw，则不会到 `ExitProcess`，这是 06 的后果，10 不补救。

### 3.10 平台实现策略（win x64 / macOS arm64）

**共同**：所有 guest-visible 语义/表/对象/错误/线程规则/窗口消息/媒体合同为同一套平台无关代码；平台差异只在 `platform::*` facility。

| 面 | 共用 guest 合同 | win x64 实现 | macOS arm64 实现 |
|---|---|---|---|
| 线程/同步 | 05 提供的真线程/等待语义；10 的 Win32 对象 | `std::thread`/mutex/CV（或 Win32 原语仅作平台设施）；不把 HANDLE 语义当 guest 同步对象 | `std::thread`/pthread/mutex/CV；不把 Mach 对象当 guest |
| 时钟 | `GetTickCount`/`timeGetTime`/`GetSystemTimeAsFileTime`/`GetLocalTime`/`GetThreadTimes`/QPC 的单位/回绕/profile | 宿主 monotonic/wall + 固定 QPC 频率；时区来自 profile（不读 host TZ） | `mach_absolute_time`/`clock_gettime` + 固定 QPC 频率；同一 profile |
| 文件/路径 | guest VFS 根、CP932 路径、`\` 分隔、大小写不敏感/属性/共享/时间语义、VFS 临时/系统目录 | 文件 I/O facility（std::filesystem/Win32 文件 API）仅做字节存取；语义由 VFS 实现 | POSIX 文件 I/O 仅做字节存取；语义由 VFS 实现 |
| 窗口/输入/呈现 | 逻辑窗口/消息队列/输入服务/固定显示 profile；host 只呈现 | 平台窗口（SDL3/Win32/Cocoa 由实现定）仅作呈现/事件源；输入事件进 guest 队列 | 平台窗口（SDL3/Cocoa）同理；主线程亲和 |
| GPU/图形 | DDraw/D3D9/D3DX 的 guest 状态/对象/光栅/着色语义；固定 caps/格式；不做宿主 D3D9 语义 | 自实现光栅/GPU pipeline；可用 D3D11/SDL_GPU 作呈现/执行设施 | 同理；Metal/SDL_GPU；**不**把 MSL 当 guest 语义 |
| 字体/文本 | 固定 guest 字体集、FreeType 栅格、GDI 度量/glyph/枚举；CP932/NLS profile | FreeType + 固定字体（guest 资源/打包） | 同一 FreeType/字体集 |
| 音频 | DSound/WinMM/音频设备的 guest 合同；事件/游标/回调规则；null sink 合同 | 音频输出设施（WASAPI/SDL3）仅作设备 I/O | CoreAudio/SDL3；同一 null/real sink 抽象 |
| COM | 自有对象模型/接口表；不调用宿主 COM | 不调用 CoCreateInstance/宿主 DShow/D3D | 同 |
| 注册表/壳/版本 | 自有 guest registry/VFS/资源版本解析 | 不调用宿主注册表/版本 DLL/Shell | 同 |
| 故障/信号 | 07 的 guest fault 语义 | VEH/信号由 07 提供；10 只调用 07 接口（如 `RaiseException`） | Mach/signal 由 07；10 同接口 |
| 调试/日志 | 10 的诊断字段/退出码约定 | stderr/平台输出设施 | 同 |
| 线程本地状态 | 05 ctx 为真源 | `thread_local` 仅 host 内部；guest 值经 ctx | 同 |

**约束**：
- `shim` 的语义代码里不要出现 `#if _WIN32`；平台差异在 `platform/` 实现；旧 `kernel32_file.cpp`/`time_zone.h`/`present_sdl` 的 `_WIN32` 分支
  必须在重写时拆成 facility，避免把宿主行为（时区/DPI/路径）当 guest 语义。
- 不在 shim 里调用宿主 Win32 API 来回答 guest（`GetVersionEx`/`GetLastError`/`GetFileVersionInfo`/字体枚举/屏幕尺寸/键盘状态/注册表/COM 等）。
  允许用宿主 API 做 **I/O/设备/窗口呈现/线程调度/信号**，但返回给 guest 的语义由 10 定义（如 `GetLastError` 不读 host）。
- 平台 facility 的线程/栈/异常：facility 线程是 host-only，不执行 guest；设施调用的失败转成 host 服务错误/文档错误，不让 host 异常穿透 guest。
- 主线程：进程主线程必须是 guest 主线程（窗口/事件的平台主线程亲和）；若平台要求主线程跑 event loop，入口装配/12 必须保证。
  若 guest 窗口在非主线程创建，逻辑窗口与 presented host window 分离（§3.11），不要求 host 在主线程同步等待；headless 时无 host window。

### 3.11 各子系统 shim 合同与边界

> 这一节只列**shim 架构层**的合同与不得透传的点；各子系统的完整数学/媒体/图形语义是 10 下的子服务/切片，不改变 01–12 的边界。

**(a) Kernel32 / 系统基础**
- **模块/进程/环境**：`LoadLibrary*`/`GetProcAddress`/`GetModuleHandle*`/`FreeLibrary`/`GetModuleFileName*`/`GetCommandLine*`/环境/`GetStartupInfo*`/`GetCurrentProcess(Id)`/
  `GetCurrentThread(Id)`/`GetProcessAffinityMask`/`SetThreadAffinityMask`/`GetSystemInfo`/`GetVersionEx*`/`IsDebuggerPresent`/`OutputDebugStringA`/
  `TerminateProcess`/`ExitProcess`。01/10 分工如上；环境/路径/版本/profile 不查宿主。**模块句柄由 01 模块表/值域提供，不登记为 04 handle-table 条目**；
  `HMODULE` 不能当可解引用内存（shim 模块 handle 是值域，guest 模块 handle = 镜像 base）。
  - `GetSystemInfo` 固定 profile（页 4096、分配粒度 64KiB、CPU 数如 profile、`dwActiveProcessorMask` 与 CPU 数一致）；**不能**报告宿主 16KiB 页（macOS）。
  - `GetVersionEx*` 返回 profile 的 OS 版本/CSD/平台；`GetNativeSystemInfo`（如动态/导入）同 profile 的 x86 视图（不报告 host arm64）。
  - `GetACP`/`GetOEMCP`/`GetCPInfo`/`IsValidCodePage`/`MultiByteToWideChar`/`WideCharToMultiByte`/`LCMapString*`/`GetLocaleInfo*`/`IsValidLocale`/`GetUserDefaultLCID`/`GetSystemDefaultLCID`
    用 profile 的 CP932/ja-JP；字符转换表/大小写与 11 共用 `TextService`（禁止宿主代码页）。
  - `QueryPerformanceCounter`/`GetTickCount`/`timeGetTime`/`GetSystemTimeAsFileTime`/`GetLocalTime` 用 `TimeService`；`GetLocalTime` 时区取 profile（或与 12 约定），不读 host TZ。
  - `IsProcessorFeaturePresent`：**只转发 09 的 `CpuFeature`**（A14）：位 10 = 1（默认 M1）及 09 定义的其他位；10 不复制答案/不查宿主 CPU；01 启动消费/记录；两端同值。
  - `Sleep`/`SleepEx`/`SwitchToThread` 用宿主 sleep/yield；`SleepEx` 的 alertable 语义（无 APC）按文档/简化，登记。
- **内存 API**：`HeapCreate/HeapAlloc/HeapReAlloc/HeapFree/HeapSize/HeapSetInformation/GetProcessHeap`、`GlobalAlloc/GlobalFree/LocalAlloc/LocalFree`、
  `VirtualAlloc/VirtualFree/VirtualProtect/VirtualLock`、`CoTaskMemAlloc/CoTaskMemFree`（ole32）——**底层归 04**（HeapSet/arena/VA/堆分配器）；
  10 做参数/标志/错误/handle 包装；**`HeapHandle` 就是 04 的 `HandleKind::Heap` 表项（N4）**，10 不另存堆句柄；`HEAP_GENERATE_EXCEPTIONS`/失败语义
  （`ERROR_NOT_ENOUGH_MEMORY`、heap 抛异常 vs 返回 NULL）按文档/11 接口；不把宿主 malloc 当 guest 堆。`GlobalLock/GlobalUnlock`（若动态/导入）返回 guest 指针；不返回 host 地址。`VirtualAlloc` 返回 4G arena 内 EA；
  共享/保护标志按 04 的页模型；`VirtualQuery` 等若被调用按 04 查询接口。
- **字符串/错误**：`lstrlenA`、`wsprintfA`（§3.4）、`SetLastError/GetLastError`、`SetStdHandle/GetStdHandle/GetFileType/GetConsoleMode/WriteConsoleW/GetConsoleCP`（控制台：profile/输出设施；
  `WriteConsoleW` 写宿主控制台是 host facility，guest 可见字符/编码按 profile；无 GUI 控制台时按文档失败/诊断）、`SetHandleCount`、`Interlocked*`、SList API、
  `MulDiv`、`EncodePointer/DecodePointer`（A27：可逆 32 位不透明值，固定 guest 进程 cookie 或 identity；只要求往返/不 deref；不返回宿主地址；
  **可为数据或函数，只有函数值（如 `GetProcAddress` 结果）进 02 函数表；`__ExceptionPtr` 的 `ThrowInfo` 是数据地址，不得被 02 解析/调用**；启动 `__ExceptionPtr` 使用）。
  `WriteConsoleW` 等控制台 API 的 guest 可见结果按 profile；host 控制台只是输出设施。
- **内存序/原子**：`Interlocked*`/SList 在 guest 内存上实现；使用 host 原子操作（与 03/04 的 guest 原子 helper 内存模型一致；x86 语义按 04/03 合同）。SList 的对齐/8 字节原子要求
  要按 guest 布局校验；不支持/未对齐 → 文档失败/trap（由 03/04 协调）。
- **线程/TLS/FLS/同步**：`CreateThread`/`ResumeThread`/`SuspendThread`（不支持/05 定）/`ExitThread`/`GetCurrentThread*`/`GetThreadPriority`/`SetThreadPriority`/
  `GetThreadTimes`/`SetThreadAffinityMask`/`GetProcessAffinityMask`/`Tls*`/`Fls*`/`InitializeCriticalSection*`/`Enter/Leave/DeleteCriticalSection`/
  `CreateEvent*/SetEvent/ResetEvent/CreateSemaphore*/ReleaseSemaphore/CreateMutex*`（如导入）/`WaitForSingleObject/WaitForMultipleObjects/SignalObjectAndWait/GetLastError` 等；
  详见 §3.5/§3.8/§3.9 及 05 的接口。**保留旧无效句柄 loud trap 吗？不**：文档失败（G9）；内部不变量才 fatal。
- **时间/版本/资源**：`GetFileVersionInfo*`/`VerQueryValueA`/`GetFileTime`/`SetFileTime`/`GetVolumeInformationA`/`GetDriveTypeA`/`GetLogicalDrives`/`GetComputerNameA`/`GetTempPathA`/
  `GetTempFileNameA`/`GetCurrentDirectoryA`/`SetCurrentDirectoryA`/`GetFullPathNameA`/`GetSystemDirectoryA`/`GetWindowsDirectoryA`/`GetModuleFileName*` 等——VFS/profile；
  版本/资源从 guest PE/VFS 解析（不调用宿主 version.dll）；`GetFileVersionInfoA("AGERC.DLL")` 读同一 guest 文件（01 pin）。
- **进程创建/非法 API**：`CreateProcessA`（自替换/重启路径）不支持：catalog 标 PresentUnimplemented/trap（或 profile absent）；不调用宿主 `CreateProcess`。
  `CreateTimerQueue*` 不支持（trap）；`CreateRemoteThread*`/UMS 不支持；`ExitThread`/`FreeLibraryAndExitThread` 按 05/完整集；`DeleteTimerQueue*` 等 trap。

**(b) User32 / 窗口 / 消息 / 输入**
- **逻辑模型**：`WindowObject`（HWND、类、样式、WndProc、属性、父/子、状态、客户区/窗口区、可见性、消息队列归属）、`ClassObject`（WNDCLASSEXA 字段，含
  `lpfnWndProc` 的 `guest_fn32`）、`MenuObject`、`CursorObject`、`IconObject`、`MessagePort`（每 guest 线程）。host window 只是呈现/事件源。
- **消息队列**：`PostMessage`/`PostThreadMessage` 可跨线程入队；`GetMessage/PeekMessage` 只从**当前 guest 线程**的端口取；
  `TranslateMessage`/`DispatchMessage` 在同线程调用 `WndProc`（同线程回调）；`PostQuitMessage` 置线程退出标志，`GetMessage` 返回 0（10 不据此调 `ExitProcess`）；
  `WaitMessage`/`MsgWaitForMultipleObjects` **由 10 的 `MessagePort`/消息服务负责队列、`wakeMask`/匹配与唤醒，05 提供 `ThreadWait` 阻塞/唤醒接入**（05 §3.7.4；A16）；
  宿主输入/定时器只入队，不调 guest；`GetQueueStatus` 报告队列状态。`GuestThreadCtx.message_port` 仅保存 10 的 handle（05 不解释队列）。
- **窗口创建/销毁**：`RegisterClassExA`/`CreateWindowExA`/`DestroyWindow`/`ShowWindow`/`SetWindowPos`/`SetWindowLongA`/`GetWindowLongA`/`GetClientRect`/`GetWindowRect`/
  `ClientToScreen`/`ScreenToClient`/`GetParent`/`IsIconic`/`InvalidateRect`/`ValidateRect`/`UpdateWindow`/`GetUpdateRgn`/`ValidateRgn`；`CreateWindowExA`/`DestroyWindow`
  按文档发送 WM_NCCREATE/WM_CREATE/WM_DESTROY 等（同线程同步 WndProc）；`DefWindowProcA` 实现 profile 的默认行为（不调宿主 DefWindowProc）；
  `GetSystemMetrics`/`SystemParametersInfoA`/`GetMonitorInfoA`/`MonitorFromWindow`/`GetForegroundWindow` 用 profile/逻辑窗口状态。
- **菜单**：`LoadMenuA`/`GetMenu`/`SetMenu`/`GetSubMenu`/`GetSystemMenu`/`RemoveMenu`/`DrawMenuBar`/`TrackPopupMenu`/`DestroyMenu` 是 guest 可见 API；
  先按文档实现逻辑菜单/选中回调/绘制（或显式 trap，不能 silent no-op）；菜单 UI 呈现由我们的窗口设施完成，不调宿主菜单。
  菜单命令以 WM_COMMAND 入队；`TrackPopupMenu` 的模态循环/返回按文档。**AGERC 菜单/对话框**需要 01 装载/03 翻译 AGERC 后真实执行，旧“no-op/stub”不继承。
- **对话框/模态**：`MessageBoxA`（自实现对话框 UI 或宿主 facility 仅呈现；返回 ID* 按按钮集合；不调用宿主 MessageBox 语义）、`CreateDialog*/DialogBox*`、`EndDialog`、
  `GetDlgItem*` 等（若 AGERC 使用）——属于 User32 切片；未实现时明确 trap/能力门，不能返回假成功。`IsDialogMessageA` 同理。
- **输入/光标**：`GetAsyncKeyState`、`GetCursorPos`/`SetCursorPos`、`ShowCursor`、`SetCursor`/`LoadCursor*`/`LoadCursorFromFileA`、`GetCursorPos`；输入状态由我们的
  `InputService` 维护（宿主输入事件映射为 guest 消息/键态；guest 可见坐标是 profile 的虚拟屏幕/窗口坐标，不直接返回宿主屏幕坐标）。host 光标显示是呈现设施；
  guest 可见的 `ShowCursor` 计数独立。
- **资源**：`LoadIconA`/`LoadCursorA`/`LoadCursorFromFileA`/`LoadMenuA` 从 01 的模块记录/PE 资源解析（`hInstance` = 模块 handle；AGERC 图标等）；
  不调宿主资源 API。`GetModuleFileName`/路径 profile 不泄漏宿主路径。
- **钩子/定时器**：`SetTimer`/`KillTimer` 属消息队列定时器（`lpTimerFunc` 非 NULL 时同线程回调；正常路径为 NULL）；`SetWindowsHookEx` 不在导入/若不实现，
  `UnhookWindowsHookEx` 必须按“无 hook 可解”的文档语义（不静默 TRUE；详见 §3.9 的 API 逐项决定）；`RegisterWindowMessageA` 分配 guest 消息号（进程内稳定）。
- **不调用宿主**：`DispatchMessageA`/`SendMessageA`/`PostMessageA`/`DefWindowProcA`/`GetMessageA`/`PeekMessageA` 等一律用我们的队列/窗口；
  host 窗口只接收/投递事件，不决定 guest WndProc/消息语义。

**(c) GDI32 / GDI 对象 / 字体**
- **对象模型**：`DcObject`（目标表面/位图/内存 DC、选中对象、文字颜色/背景、映射/裁剪）、`FontObject`（`LOGFONTA`、字体数据/面、glyph 缓存）、
  `BitmapObject`（guest 像素缓冲/尺寸/格式）、`RegionObject`（矩形/椭圆/多边形/布尔/`RGNDATA`）；对象句柄走 04 表（`Gdi*` kinds），
  对象状态 host 侧、像素在 guest 内存。`CreateICA`（DC）、`CreateFontIndirectA`、`SelectObject`、`DeleteObject`、`DeleteDC`、`GetStockObject`、`GetCurrentObject`、
  `GetTextMetricsA`、`GetTextExtentPoint32A`、`GetGlyphOutlineA`、`EnumFontFamiliesExA`、`TextOutA`、`AddFontMemResourceEx`/`RemoveFontMemResourceEx`、
  `SetBkMode`/`SetTextColor`、`CreateRectRgn`/`CreateEllipticRgnIndirect`/`CreatePolygonRgn`/`CombineRgn`/`GetRegionData`/`GetRgnBox`/`PtInRegion`。
- **字体来源**：`AddFontMemResourceEx` 从 guest 内存加载 guest 字体；**字体枚举/度量/glyph 的 guest 可见结果由固定的 guest 字体集 + guest 加载的字体决定**，
  不枚举宿主已安装字体（否则两端/不同机器结果不同）。`EnumFontFamiliesExA` 回调在调用线程、同线程；返回 0 停止（§2.6）。FreeType 只作栅格设施。
  宿主字体是否作为 fallback、打包哪些字体是 profile/资源决策（§8）；**不能**让 `EnumFontFamiliesExA` 的列表成为宿主机器状态。
- **绘制目标**：GDI DC 可画到 guest 表面（DDraw surface 的 `GetDC`/`ReleaseDC`、内存 DC/位图）或呈现层；`TextOutA`/`GetGlyphOutlineA` 写 guest 位图/表面像素
  （经 04 guest 内存/表面服务）；不调宿主 GDI。文本背景/颜色/透明模式按 GDI 文档。
- **GDI 对象/选区/线程**：GDI 对象是进程范围；DC/字体/位图可有线程使用；每个对象锁/表面锁；`SelectObject`/`DeleteObject`/DC 失效按文档；
  不使用宿主 HDC/HFONT。`GetStockObject` 返回固定 stock 对象；`GetObject`（如导入）按 guest 布局写回。

**(d) DirectDraw / D3D9 / D3DX（图形子系统）**
- **共同**：对象是 host 实现的 COM 对象（§3.6）；surface/纹理/顶点/索引缓冲在 guest 内存（04 堆/表面服务）；方法参数中的 guest 指针用 04 读；
  **不加载/不调用宿主 D3D9/D3DX；不使用宿主 D3D9 设备语义**。渲染/着色由我们自己的 pipeline（CPU/GPU 设施）实现，呈现窗口只是展示。
  显示模式/caps/格式/适配器/设备能力来自 profile（不是宿主 GPU 查询）；固定虚拟显示器模式表（DDraw `EnumDisplayModes` 等）。
- **DirectDraw**：`DirectDrawCreate` 动态导出；IDirectDraw/2、IDirectDrawSurface/3 等接口描述从 SDK 顺序；`Lock` 返回 guest 表面内存指针
  （04 表面）、`Unlock`、`Blt/BltFast`、`Flip`、`GetCaps`、`SetCooperativeLevel`、`SetDisplayMode`、`GetSurfaceDesc`、`SetColorKey`、`GetDC/ReleaseDC`。
  `GetDC` 返回 GDI DC（10 的 Gdi 对象），文本绘制走 GDI 到表面；`EnumDisplayModes` 回调同线程。表面/像素/锁/呈现的线程和呈现同步由 `SurfaceService`/`PresentService`；
  guest 直接读写已锁表面内存是 guest 数据，呈现读取需同步（避免 host C++ 数据竞争；同步协议/拷贝在服务实现定）。
- **D3D9**：`Direct3DCreate9`/`Direct3DCreate9Ex`（后者不支持/trap？以切片定）→ IDirect3D9/IDirect3DDevice9 等；设备/资源/状态/着色/呈现。
  实现一个**guest 可见的 D3D9 子集**：接口方法全部按标准 vtable 排布；未实现方法 trap（不能静默返回 S_OK）；设备创建/caps/格式以 profile 为准。
  着色器/effect：`D3DXCreateEffectFromResourceA` 等加载的 guest 数据在内部解析/执行（与 11/09 的 C++/FP 语义一致）；不调用宿主着色器编译器作为 guest 语义来源
  （宿主 GPU 可执行编译后的着色器作为设施，但语义由我们定义）。线程：D3D9 设备的真实线程行为不是自由线程；用 per-device 锁/串行化，呈现与 guest API 调用
  需要清晰的同步；不把 host GPU 队列的异步异常/失败穿透 guest。
- **D3DX**：`D3DXMatrix*`/`D3DXVec*`/`D3DXCreate*`/`D3DXLoad*`/`D3DXFrame*` 等 19 个静态导入；数值/矩阵/网格/纹理加载合同按 D3DX 文档 + 09 的 FP 模型；
  `D3DXCreateEffectFromResourceA` 的 resource 读取用 01/guest 资源；不读宿主资源。D3DX 函数是普通 stdcall/cdecl（非 COM），按 02 ABI；返回 float 的用 ST0 合同。
- **呈现/窗口**：`PresentService` 从 guest surface/纹理读像素（同步点），按 profile/窗口 size 缩放到 host window；不改变 guest 的显示模式语义；headless 时
  可只读回/校验。Fixed virtual display profile 与 host window scale 分离（host 窗口的 DPI/尺寸不是 guest `GetSystemMetrics`/D3D caps 的来源）。

**(e) DSound（DirectSound）**
- **对象**：`IDirectSound/8`、`IDirectSoundBuffer/8`、`IDirectSoundNotify`（可能还有 3D/捕获等未实现 → trap）；设备/缓冲/notify 状态；PCM 格式按 `WAVEFORMATEX` 校验；
  采样率/声道/位深/缓冲区大小记入对象；不调用宿主 DirectSound，也**不**用宿主音频 API 的播放语义作为 guest 合同。
- **PCM 交接**：guest 锁住缓冲写 PCM（`Lock/Unlock` 返回 guest 内存）；宿主音频线程**不得直接读 guest 内存**（避免 C++ 数据竞争/host 线程跨 guest 状态），
  应在 `Unlock`（guest 线程）把 guest 写入的字节拷进 host 侧 shadow/环形，再由 host 音频设备线程消费。`Lock` 的区域/Play cursor/Unlock 归还按 DSound 文档；
  `GetCurrentPosition` 由 host 音频线程（真实/虚拟时钟）维护；`SetPosition`/`Play`/`Stop` 等状态机按文档。
- **通知事件**：`SetNotificationPositions` 存 guest Event 句柄；host 音频线程在播放游标越过位置时**SetEvent**（host→guest 仅事件发送，不调 guest）。guest 的 feeder 线程（`0x4B5AA0`）是
  guest `CreateThread` 真线程，等这些事件；**不能**由 host 音频线程调用 guest fill（旧实现正是这样做的；见 §7）。通知事件若已关闭/对象释放，host 线程按引用/撤销规则安全处理。
- **无音频设备/headless**：提供 `NullAudioSink`（按时钟推进游标/发事件）或真实设备 sink；两者 guest 可见合同相同（设备可用性由 profile/启动配置决定？若 profile 报告有设备，
  就用 null sink 仍模拟“设备可用”；不要因 CI 无设备改变 guest 分支——除非显式 profile 设无设备）。音频设备丢失/失败属 host 服务错误；相关 API 返回文档设备错误/诊断，不静默。
- **线程**：feeder 线程是 guest 线程（05）；host 音频线程只消费 host shadow/发事件；`DirectSoundCreate`/`CreateSoundBuffer` 等在主/feeder 线程可能并发；每对象锁/缓冲区锁；
  不在音频线程拿 guest 对象锁等待 guest 线程（可能死锁）；`Unlock` 拷贝时 brief 锁，音频线程读取不阻塞 guest 关键路径。
- **不支持**：DS3D、Capture、枚举/其它动态导出按 absent/unimplemented 规则；旧 AOT 的 silent 层不能当需求；`DirectSoundCreate8` 等如果目标 OS 有而我们未实现在 catalog 标 trap。

**(f) WinMM / 定时器 / 多媒体 IO**
- **timeSetEvent/timeKillEvent**：timer 表/ID/周期/one-shot/`TIME_KILL_SYNCHRONOUS`/返回 MMRESULT；服务线程是 host-only，调度后经 05 的 WinMM callback runner 调 guest `TimeProc`
  （ctx/栈/边界由 05）；回调期间不持服务锁；`timeKillEvent` 同步等待在飞回调返回（从回调自身调用不死等）；回调可重入 `timeSetEvent/timeKillEvent`。
  回调参数 `uID/uMsg/dwUser/dw1/dw2` 按 Win32 文档（`uMsg` 等值由 10 定，不能抄旧实现；`[待核]` 具体值文档对照）。
- **timeGetTime/timeBeginPeriod/timeEndPeriod/timeGetDevCaps**：`TimeService` + profile 定时器分辨率（不调用 host timeBeginPeriod？host facility 可调以改善精度，
  但 guest 可见值/语义由我们定）；`timeGetDevCaps` 返回 profile 的最小/最大周期。
- **mmio**：`mmioOpenA/mmioRead/mmioClose/mmioDescend/mmioAscend` 是 guest 可见 WinMM 文件/RIFF 接口；经 VFS/文件句柄（guest handle）读 RIFF；错误码/返回值按文档；
  不把 host `mmio` 当语义。旧实现已有 RIFF 解析（`winmm_audio.cpp`）可作素材，但要按新对象/句柄/编码重做。
- **MCI/mixer/joystick**：`mciSendCommandA/mciSendStringA/mciGetErrorStringA`、`mixerOpen/mixerClose/mixerSetControlDetails`、`joyGetPosEx/joyGetDevCapsA/joyGetNumDevs`；
  逐 API 给 **Implemented 合同**或 **文档失败**（如无摇杆设备：`JOYERR_UNPLUGGED`/`MMSYSERR_NODRIVER`；无 MCI 设备：文档错误）或 **trap**；**禁止**旧式“成功+no-op”。
  MCI/mixer 的“设备”由我们的音频服务/profile 定义；若实现，效果（音量/播放）由服务内部处理，不调宿主 MCI/mixer。
- **joystick**：本作无摇杆硬件/profile 默认无设备，返回文档“未插入/无驱动”是真实答案；不伪造设备；如果未来要支持，走同一输入/设备服务。
- **MF/ConcRT/计时器队列/UMS**：不支持（§3.13）。

**(g) DirectShow / 媒体**
- **图/对象**：`CLSID_FilterGraph` 等类由我们的 `MediaService` 实现；`IGraphBuilder`/`IMediaControl`/`IMediaEvent`/`IMediaSeeking`/`IMediaPosition`/`IVideoWindow`/
  `IBasicAudio`/`IBasicVideo` 等接口按 SDK vtable 描述；shim 调用 guest 传入的 filter/pin/renderer 对象（§3.6 guest COM 调用）。
  **不调用宿主 DirectShow/系统 decoder**；MPEG 解码/音频解码用我们的视频/音频服务（旧 `host/video` 的 MPEG 解码可作素材）。
- **读取方式**：本作正常影片走**同步** `IAsyncReader::Length`（+0x20）/`SyncRead`（+0x1C）；**10 的 DShow 服务不以 `Request`（+0x10）为拉取协议**，因此不创建 guest 的
  `CAsyncOutputPin`/`CreateThread 0x40261A` 线程（D4 支持范围外）。若未来要支持异步 pin，必须先在 05/10 增补真实线程/事件合同；当前触发 `Request` 的实现（若 guest 自己调用）
  按普通 guest 代码/线程处理并在不支持边界登记。
  - **源码 pin 的 `SyncRead` 可能等 CAsyncIo 线程**（旧协议测试曾担心；实测 `SyncRead` 不等任何线程，`movie-dshow-protocol.md` §6-1）。新实现仍需按 guest 的 source pin 行为；
    若 guest source `SyncRead` 内部等另一个 guest 线程（它自己的异步线程）而该线程未被创建，则属于 guest 行为/不支持边界，需实测登记。
- **时钟/事件**：`IReferenceClock` 是 host 实现的 COM 对象；`AdviseTime`/`AdvisePeriodic`/`Unadvise` 必须真的在到期时 **SetEvent**（不是旧实现的只打日志/合成）。时钟由
  `TimeService`/`ClockService` 的 host-only 定时设施驱动；它只设置 guest Event 句柄，不调用 guest。`IMediaEvent` 的事件（EC_COMPLETE 等）由 shim 产生/排队；
  `WaitForCompletion`/`GetEvent` 的等待不持锁，按超时/事件返回；不能沿用旧 `WaitForMultipleObjects` 对 `sub_4D5710` 的地址特判。
- **pump/帧交付**：guest 渲染器是 guest 对象（`Receive` ≈ `sub_4D4000`）由 shim 调用；**所有 guest 回调发生在调用媒体 API 的 guest 线程**，不在 host 解码/时钟线程。
  我们的 `MediaService` 可在 host-only 线程解码/准备样本（不调 guest）；样本交付/guest `Receive` 在 guest 线程进入媒体 API（如 `Run`/`GetCurrentPosition`/`WaitForCompletion`/`GetState` 等）
  的 pump 点执行。具体 pump 点必须由媒体协议定义，覆盖正常路径的主循环调用（F2 的 `IMediaPosition` +0x24/+0x28 调用点每拍）；不在消息泵里偷偷调 guest（消息泵只处理窗口消息）。
  若某路径没有足够的 guest 媒体调用点来驱动 pump，设计需补充（§8 风险）。
- **样本/分配器**：`IMemAllocator`/`IMediaSample`/`IMediaSample2` 是 host 对象或 guest 期望的样本接口；样本数据在 guest 内存；`PrepareReceive`/`GetProperties` 等按 SDK；
  不阻塞 `GetBuffer`/`ReleaseBuffer`（旧协议禁 `WaitForSingleObject`）；样本时间戳/长度按 guest 读取。
- **影片音频**：正常 DShow 影片可能带音轨；DShow 服务需要处理音频输出（host 音频 sink）与 guest 渲染器协作。若走 host-only 解码音频并直接送音频设备（不经 guest），
  则没有 host→guest 回调，安全；若 guest 自己有 audio renderer/filter，样本交付走同线程 pump。具体首个切片可先视频；声音语义/缺口必须显式（§8）。
- **DShow 不支持**：`IAMMultiMediaStream` 等旧式类、IVideoWindow 的真实宿主窗口嵌入（我们的呈现窗口由窗口服务/媒体服务协调；不把 HWND 直接交给宿主视频窗口）；
  异步 pin 线程；宿主滤镜/解码器。未实现类/接口按 §2.4（目标 OS 有 → trap / 目标不存在 → 文档失败）。

**(h) 文件/路径/注册表/壳/版本/Install**
- **VFS**：guest 路径（Windows 语法、CP932）→ 配置的 guest 根（游戏目录/存档目录/临时目录）；不在 guest 字符串中出现宿主绝对路径。`CreateFileA/W`、`ReadFile`/`WriteFile`、
  `SetFilePointer(Ex)`、`GetFileSize`、`FindFirst/NextFileA`、`FindClose`、`GetFileAttributesA`/`SetFileAttributesA`、`MoveFileA`/`DeleteFileA`/`CopyFileA`、
  `CreateDirectoryA`、`GetCurrentDirectoryA`/`SetCurrentDirectoryA`、`GetTempPathA`/`GetTempFileNameA`、`GetFullPathNameA`、`GetVolumeInformationA`/`GetDriveTypeA`/`GetLogicalDrives`、
  `GetFileTime`/`SetFileTime`、`FlushFileBuffers`、`GetModuleFileName*`、`GetSystemDirectoryA`/`GetWindowsDirectoryA`；文件句柄/共享/访问/重叠 I/O（若用到）按 Win32 文档；
  路径大小写按目标 Windows（NTFS 通常不区分；在 VFS 用大小写不敏感查找/short name 可选）；分隔符 `\`；长路径/非法字符按文档错误。
- **共享/句柄**：文件对象共享模式、打开/读/写/关闭/删除语义、文件指针、时间戳；句柄用 04 kind File；不把宿主 file descriptor/指针给 guest；VFS 的宿主文件访问用平台 facility。
- **临时/存档**：guest 的 appdata/存档路径由 launch 配置/01/12 定的 guest 根映射；保存成功/失败按文档返回（磁盘满/权限等由 VFS 错误映射）；不改 `saves/` 素材（仓规）。
- **注册表**：`RegOpenKeyExA`/`RegQueryValueExA`/`RegEnumValueA`/`RegCreateKeyExA`/`RegSetValueExA` 是 guest 可见；用**自有 guest registry 存储**（内存/可选持久化到 VFS），
  不读宿主注册表；键名/值类型/LastError 按文档；操作失败/不存在按文档（如 `ERROR_FILE_NOT_FOUND`/`ERROR_NO_MORE_ITEMS`）；未实现的值类型/写入路径显式 trap/失败。
- **Shell/Shlwapi/Imagehlp**：`SHGetFolderPathA` 返回 guest 的目录（profile/VFS，如 AppData/My Documents），不调用宿主 Shell；`PathRemoveFileSpecA` 纯路径；`MakeSureDirectoryPathExists` 在 VFS 建目录；
  不调用宿主 shell/imagehlp。
- **Version**：`GetFileVersionInfo*`/`VerQueryValueA` 从 guest 文件（VFS/PE 资源）解析；数据/偏移按 guest 版本资源结构，不调用宿主 version.dll；错误码按文档（旧 1813 等旧读数仅作素材）。
- **Imm32**：`ImmAssociateContext` 等 IME API：profile 无 IME（或最小 IME 设备），按文档返回 NULL/旧上下文；不调用宿主 IME；如果 guest 传非 NULL IME 上下文（我们从不创建），按无效参数/文档处理，
  不要旧式“hIMC!=0 硬 trap”直接继承（除非 profile 明确禁用 IME 且该调用是 guest bug）。IME 的输入法 UI 不在支持范围，登记。

**(i) COM / OLE / AGERC**
- `CoInitialize`/`CoInitializeEx`/`CoUninitialize`：每线程 apartment 状态（STA/MTA 计数）；不做跨线程 marshal；所有 host COM 对象声明为 agile/自由线程（文档化偏差）；
  `CoCreateInstance` 走自有类表；`CoTaskMemAlloc/Free` 用 04 堆；`CoFreeUnusedLibraries`/`CoAddRefServerProcess`/`CoReleaseServerProcess` 按最小文档语义（与模块引用计数协调 01？见 §4.4）。
  `PropVariantClear`（ole32）与 `VariantInit`/`VariantClear`/`SysStringLen`（OLEAUT32 #8/#7/#9）按 OLE 文档处理 BSTR/VARIANT；复杂类型/未实现按 trap/文档失败，不能 silent clear；
  BSTR 在 guest 内存按 4 字节长度前缀 + UTF-16 布局。
- `LoadTypeLib`/`LoadRegTypeLib` 是动态解析（`sub_4D60F0` 等）的 oleaut32 导出；目标 OS 有：若未实现 → catalog PresentUnimplemented（`GetProcAddress` 返回 trap，调用则 trap）；不返回假成功。
  类型库解析若将来需要，属 COM/OLE 切片；不调用宿主 `LoadTypeLib`。
- **AGERC（A29）**：`AGERC.DLL` 是 guest 模块（01 装载/导出/反向回调）。**`ModuleScope` 决定 03 body**：in-scope 时 `GetProcAddress` 返回 01 的导出 EA、由 03 翻译；
  **shim-only 时由 01/10 回答 21 个导出：可在导出 EA 上注册 host override 或返回 02 分配的合成值，不生成 03 body**，每个导出必须是显式实现或 trap（不能默认 stub/0）。
  AGERC 的 Win32 调用走同一 catalog；其导入（USER32 41 等）中的未实现 API 按 §2.4（目标有→trap；目标无→文档失败）；AGERC 的 DllMain 反向 `_GetClassObject@4` 是 guest↔guest 调用（01/02/03），不是 10 的特例。
  **旧 AOT 的“4 个 AGERC shim + 17 个 unimplemented thunk / 菜单对话框 no-op”不是需求**；覆盖只能来自显式 catalog 声明 + 01 的导出表 + scope 开关。AGERC 的 `_ShowDialog`/`_OperateMenu` 若调用 User32 菜单/对话框，
  必须在 User32 切片里实现或 trap，不能又把它们做成 shim 覆盖来绕开（除非有明确语义理由并由用户/01 决定）。D13 延后不替代显式 scope。

**(j) 网络/进程/其它**
- 本作导入无 socket/network API；`CreateProcess`/Job/RemoteThread/UMS 不支持；`GetComputerName`/`GetVolumeInformation` 等从 profile/VFS；`GetEnvironmentStringsW`/`FreeEnvironmentStringsW`/`GetStartupInfo*`/命令行由 01/启动环境。
- `OutputDebugStringA`：写诊断（host stderr/日志），guest 可见语义为无 return 值/无 LastError 约束；`IsDebuggerPresent` 返回 FALSE（profile）；不以宿主调试器状态为准。
- `GetSystemTimeAsFileTime` 等如果影响安全 cookie/文件时间，按 `TimeService`；不要求跨端逐位相同，但类型/单位/profile 相同。

### 3.12 `GuestEnvProfile`（guest 可见环境）

**数据表**（两端同一份，不随宿主；具体 OS 取值待用户/01 确认、主方案/选项见 §8.1）：**启动/装载字段由 01 拥有/固化（01 §3.10）**：
`fls_exports`（默认 `Present` = 4 个 Fls* 导出并真实实现；仅显式 `AbsentXp` 才 absent/TLS fallback）、guest 段选择子、PEB/启动常量；10 拥有 OS/代码页/CPU/显示/时间/字体/导出面字段，
并由 catalog 消费；profile 整体由 01/12 pin，10 不定义第二份。

```text
GuestEnvProfile {
  // 01 拥有的启动字段：fls_exports（默认 Present；仅显式 AbsentXp 例外）、segment_selectors、startup_constants、PEB
  fls_exports: Present | AbsentXp                     // 01 拥有；10 catalog 消费；默认 Present（A10）
  os: { major, minor, build, platform: x86, csd }         // 例：5.1.2600 XP SP3 / 6.1.7601 Win7 SP1 / 10...
  codepage: { acp: 932, oemcp: 932, locale: ja-JP }       // 日本版目标；字符串转换/大小写/locale
  cpu: { count: 1, arch: x86 }                            // 数字由 profile；feature 值只来自 09 CpuFeature（10 转发）
  memory: { page_size: 4096, alloc_granularity: 65536, ... }
  system_dirs: { windir: "C:\\WINDOWS", system32: "...\\SYSTEM32" }
  temp/appdata/desktop/personal paths (guest paths mapped by VFS)
  display: { adapter, modes[], caps, monitor info, virtual desktop size }   // 不查宿主 GPU/显示器
  time: { timezone_id, bias, dst=false, tick period }    // 不读宿主 TZ/调速
  fonts: { fixed guest font set / loaded fonts }          // 枚举/表格不来自宿主安装字体
  has_touch/false, has_dwm/composition state, audio device presence, joystick presence
  export_surface: { version/revision, present/absent API set }   // GetProcAddress 的 absent/存在面
  environment: { computer name, user name (if any), volume label/serial, drive types/logical drives }
  sound: { default sample rate/channels? }               // DSound/wave caps 的 profile
}
```

**影响**：版本/导出面/FLS、touch/DWM、`_TrackMouseEvent`、`SetThreadExecutionState` 等 API 的 present/absent；`GetVersionEx` 的行为；
CRT 的版本/FLS/TLS 选路（通过 API 回答）；字体枚举/度量；显示模式/D3D caps；文件/注册表/临时路径；时区/locale。

**profile 与 D2/FLS**：即使 profile 与某个真实 Windows 版本一致，也**不**调用宿主同名系统组件来回答；两端都按 profile。**默认 `fls_exports=Present`（4 个 Fls* 导出并真实实现）**由 01 启动字段固定、
10 catalog 回答、05 值/回调、11 `_freefls`、12 pin/验证。若保留 XP/缺 FLS 的**显式 `AbsentXp` profile 变体**：11 登记 `__mtinit` TLS fallback/`_freefls` 不执行/PTD 释放差异、
05/12 提供验证矩阵；10 全 absent 四个 Fls*；**不得把“必须导出”与“XP absent”同时作为默认**（A10）。OS 版本（XP/Win7/…）仍可影响 touch/DWM/版本分支，需用户/01 决定/实验（§8.1 U1）。

### 3.13 不支持 / 门控

| 项 | 依据 | 行为 | 备注 |
|---|---|---|---|
| MF / Media Foundation（`MF*`、`MFPlat*`、`EVR`、`dxva2`） | D4 | catalog 标 PresentUnimplemented/trap（或 WMV/MP4 能力门）；调用即 trap，不返回伪造成功 | 仅 WMV/MP4 路径；正常 MPG 不进入（`threads.md` §5.1/§5.4） |
| ConcRT / PPL / 计时器队列（`CreateTimerQueue*`、`DeleteTimerQueue*`、`__beginthreadex` 仅 MF） | D4 | `CreateTimerQueue*` 等 trap；generic `CreateThread` 可执行但不得静默把不支持线程语义当支持 | 可能 MFSession ctor 先起 ConcRT 线程；见下 |
| UMS（`CreateRemoteThreadEx` 动态解析） | D4 | 动态名字若被解析到 PresentUnimplemented → trap；不实现 UMS | 仅 ConcRT UMS |
| WMV/MP4 媒体路径 | D4 | 门控/不支持（trap）；不应“播放一半” | **需要门的落点**：见下 |
| DShow 异步 pin 线程（IAsyncReader Request +0x10） | D4；`threads.md` §5.2 | 不支持；10 的 DShow 服务只用 `Length/SyncRead`，不调用 `Request`；若 guest 自己调用 Request→其 guest 代码/线程行为，按 guest 执行/边界登记 | 若未来要图/异步拉取语义，先设计 05 线程/事件合同 |
| `CreateProcessA` / 自替换重启 | 旧 SCOPE 显式放弃；新方案无子系统 | PresentUnimplemented/trap；不调宿主 CreateProcess | 若 guest 正常路径走到需用户裁决 |
| `SuspendThread`/`TerminateThread`/`CreateRemoteThread*`/`QueueUserAPC`/`Get/SetThreadContext` | 05 §3.7.2；D4 | trap/文档失败，按 05 合同 | 目标正常路径不使用 |
| `ExitThread`/`FreeLibraryAndExitThread` | 05 §3.7.3（完整集/后续） | Stage 0 trap/不支持；完整集按 05；不静默 no-op | 目标正常路径不用（MF 才用 `_endthreadex`） |
| 未实现的 User32 菜单/对话框（AGERC）/DShow 接口槽/D3D9 槽 | 各子系统切片 | trap（已声明接口的未实现槽）/文档失败（目标不存在的类/接口） | 不能 silent no-op；AGERC 需求另研究 |

**“WMV/MP4 门控在 MFSession ctor 之前”**（05 §3.13 提出）：10 能观察到的第一个相关 shim 调用可能是影片文件/媒体 API；MFSession ctor 本身是 guest 代码，可能在
任何 MF API 之前就起 ConcRT 线程。若游戏先调用 `CMovieToTexture::Init`/文件/媒体 API 再进 ctor，10 可在该 API 对 WMV/MP4 做能力门；若没有，则第一次 `CreateThread`/MF API
才 trap。**谁在 ctor 之前拦** 是跨模块问题（01/03/05/10），本文不能擅自加“按 EA 特判”；列 §8/§4.4 待确认。若无法提前门控，至少保证：一旦触发任何不支持 API/线程行为即响亮终止，
不静默让 ConcRT 在未实现语义下继续跑。

---

## 4. 数据模型与跨模块接口

> 名称是 **[设计] 建议**；最终命名/文件/命名空间由实现与 12 定。不变量/字段语义是合同。

### 4.1 类型与结构

```cpp
namespace lift::shim {

using g32 = std::uint32_t;        // guest 位宽值：地址/句柄/模块/函数/参数
using g64 = std::uint64_t;

// ---- 02 canonical 别名（A7）----
using AbiDesc = GuestAbi;                         // 10 旧名；canonical = 02 GuestAbi
using GuestCall = GuestCallFrame;                 // 10 旧名；canonical = 02 GuestCallFrame
using CallResult = GuestRetBuf;                   // 10 旧名；canonical = 02 GuestRetBuf
// varargs：guest 自定义/T 用 02 的 g32 arg_area (+可选 u32 slot_count)；host-owned 例外（wsprintfA）是 host C++ 变参，不走 arg_area。
// 旧 HostFnRef 概念拆为 02 HostFn（typed impl）与 InvokerFn/FnTableEntry（解析/间接调用）；不另造别名类型。

// ---- 声明/静态表 ----
enum class ExportState : std::uint8_t { Implemented, PresentUnimplemented, AbsentInProfile, Unknown };
enum class LastErrorPolicy : std::uint8_t { Leave, ClearOnSuccess, SetOnFailure, ApiSpecific };
enum class CallClass : std::uint8_t { Pure, CallbackCapable, Blocking, ServiceBound };
enum class CallForm : std::uint8_t { Fixed, HostVarargs }; // A7/A24；映射 02 FnKind::HostVarargs / is_host_varargs；不套固定 InvokerFn

struct HostVarargSlots;         // host-only：10 从 host C++ varargs 读出的 u32 槽/va_list；11 FormatService 消费（非 guest 对象）
struct ShimSymbolKey { std::string_view module; std::string_view name; std::uint16_t ordinal; };

struct ShimDecl {                 // 构建期源（10 作者；12 生成 catalog/headers）
  std::uint32_t symbol_id;
  ShimSymbolKey key;
  AbiId abi;                      // 02
  CallForm form = Fixed;          // Fixed / HostVarargs（wsprintfA）
  HostTypeSpec host_type;         // 02 派生（Fixed 用；HostVarargs 不适用）
  HostFn host_fn;                 // canonical host wrapper（Fixed）；HostVarargs 时是 host C++ 变参函数地址（12/02 标 host-varargs）
  std::uint32_t fixed_arity;      // HostVarargs：固定前缀参数个数（wsprintfA=2：lpOut/lpFmt）
  std::uint32_t max_vararg_slots; // HostVarargs：每调用点静态 4B 变参槽上限（wsprintfA=7；实际 0–7）
  ExportState state;
  LastErrorPolicy last_error;
  CallClass call_class;
  std::string gap_reason;         // state != Implemented 时必填
  std::vector<CallbackSpecId> callbacks;
  std::uint32_t flags;            // guest varargs -> arg_area / HostVarargs / byval / sret / host_thread / ...
};

// 命名：`ShimDef` 是设计/实现里对 `ShimDecl` 的同义称呼；`ShimTable` = 运行期 `ShimEntry` 的只读集合
// （含 `by_guest_fn32` 索引）。两者不另造第二份真源。
using ShimDef = ShimDecl;

struct ShimEntry {                // 运行期只读视图
  std::uint32_t symbol_id;
  ShimSymbolKey key;
  g32 guest_fn32;                 // 02 按需分配/函数表同值；10 不自行发号；当前 wsprintfA 无值/无 IAT 写/无表项
  AbiId abi;
  CallForm form;                  // Fixed / HostVarargs（host-varargs 入口不套固定 InvokerFn）
  HostTypeSpec host_type;         // Fixed 用；HostVarargs 不适用
  HostFn host_fn;                 // 02 FnTableEntry.host_fn；HostVarargs = host C++ 变参函数
  InvokerFn invoker;              // Fixed 用；HostVarargs 必须为空/null
  std::uint32_t fixed_arity;      // HostVarargs：HostVarargsEntry.fixed_arity（wsprintfA=2）
  std::uint32_t max_vararg_slots; // HostVarargs：HostVarargsEntry.max_vararg_slots（wsprintfA=7）
  // ShimCatalog 契约可存在而 02 FnTableEntry 不存在（当前 wsprintfA 即如此）；只按需物化时建表项。
  ExportState state;
  LastErrorPolicy last_error;
  std::uint32_t flags;
};

// ---- 每次调用（诊断/上下文；不是参数载体）----
struct ShimCall {
  std::uint32_t symbol_id;        // 当前 shim；嵌套时压栈
  AbiId abi;
  g32 caller_site;                // 03 可选设置：guest 调用点 EA；0 = 未知（B4 的 guest_ea）
  std::uint32_t site_id;          // 03 可选设置：调用点 site id；0 = 未知（B4 的 site_id）
  std::uint32_t depth;
  GuestThreadCtx* thread;         // 05
};

// ---- 回调 ----
enum class CallbackThreadRule : std::uint8_t {
  SameThread,        // WndProc/Enum/COM/DShow/guest COM
  WinmmBound,        // 05 WinMM ctx + 栈切换/边界
  ThreadEntry,       // 05 CreateThread 入口
  ThreadExit,        // FLS/线程退出
  FaultThread,       // 07/06 的 unhandled/translator 路径
};

struct CallbackSpec {
  std::uint32_t id;
  std::string_view api_name;               // 注册/触发者（诊断）
  AbiId abi;                               // guest 原型（含返回类）；02 ABI
  CallbackThreadRule thread_rule;
  bool may_throw_guest;                    // 完整集同线程可传播；异线程/Stage0 终止
  bool async_boundary;
};

// 10 -> 02 的回调请求：不另造参数载体；参数/返回值用 02 的 GuestCallFrame/GuestRetBuf。
struct CallbackRequest {
  g32 target_fn;
  CallbackSpecId spec;
  g32 this_ea;                               // COM 时非 0；首参语义
  GuestCallFrame frame;                      // 02 canonical（arg_area/寄存器/返回槽）
  g32 site;                                  // 诊断：发起 API 的调用点/EA（可选）
  const char* api;
  // typed 已知 ABI 时 02 可走 typed trampoline；其余用 invoker。返回值写 GuestRetBuf。
};

// ---- 服务/环境 ----
struct GuestEnvProfile;                      // §3.12；启动字段归 01
using HandleKind = lift::mem::HandleKind;    // 04 定义：内核对象种类 + Other；无 Module（A8）
enum class ObjectKind : std::uint16_t { File, Find, Event, Mutex, Semaphore, Thread, Heap, Window,
                                         GdiDc, GdiFont, GdiBitmap, GdiFontMem, GdiRegion, Menu,
                                         RegistryKey, Other };
// HandleKind 由 04 定义：保留内核对象种类 + Other；不使用/不定义第二套扩展枚举（A8）。
// Find/Window/Menu/RegistryKey 等在本枚举的 ObjectKind 中；Other 条目的 payload 指向带 ObjectKind 的 ShimObject。

struct ShimError {                           // 实现/服务的结构化错误（返回给 wrapper）
  enum class Domain : std::uint8_t { Win32, HResult, MMResult, DsResult, D3DResult, Internal, Fatal };
  Domain domain;
  std::int32_t code;                         // 文档值/内部码
  const char* name;                          // 诊断
  bool set_last_error = false;               // wrapper 按 policy 写 ctx
};

struct ComInterfaceDesc; struct ComMethodDesc; struct ComClassDesc;
struct ComObject; struct ComView;
struct ComMethodDesc {
  std::uint16_t vtable_offset;               // bytes（SDK 顺序；IUnknown 0/4/8）
  std::string_view name;
  AbiId abi;                                 // stdcall + this（02 GuestAbi）
  HostFn host_fn;                            // 实现；nullptr/Unsupported 标记为 trap
  InvokerFn invoker;                         // 02 表/typed 入口
  std::uint32_t flags;
};
struct ComInterfaceDesc {
  std::array<std::uint8_t, 16> iid;
  std::string_view name;
  std::span<const ComMethodDesc> methods;
};
struct ComClassDesc {
  std::array<std::uint8_t, 16> clsid;
  std::string_view name;
  std::span<const ComInterfaceDesc* const> interfaces;
  ComCreateFn create;                        // host 工厂
};
struct Vtable { g32 vtable_ea; const ComInterfaceDesc* iface; std::uint32_t slot_count; };
struct ComView { g32 this_ea; g32 vtable_ea; const ComInterfaceDesc* iface; std::uint32_t adjust; };
struct ComObject {
  g32 object_ea;                             // guest 块（+0 = vptr）
  const ComClassDesc* cls;
  ComStatePtr state;                         // host 状态（不在 guest）
  std::vector<ComView> views;
  std::uint32_t refs;                        // 受锁保护/原子
};

// 句柄对象（10 所有；payload 进 04 表；HandleRef 由 04 管）
struct ShimObject {
  ObjectKind kind;
  std::atomic<std::uint32_t> refs{1};
  virtual ~ShimObject() = default;
  virtual bool waitable() const { return false; }
  virtual void finalize(ShimEnv&) {}         // 无锁、当前 guest 线程/或延后
};

// 服务集合（建议；实现按子系统拆分）
struct ShimEnv {
  GuestArena& arena; HandleService& handles; ObjectStore& objects;
  ModuleApi& modules; ThreadApi& threads; TlsFlsApi& tls;
  FileService& fs; TextCodec& text; FormatService& format; LocaleService& locale;
  TimeService& time; SyncService& sync; MessageService& messages; InputService& input;
  WindowService& windows; GdiService& gdi; GraphicsService& gfx; ComService& com;
  MediaService& media; AudioService& audio; RegistryService& registry;
  SurfaceService& surfaces; PresentService& present;
  GuestEnvProfile profile;                   // 10 拥有字段；01 启动字段通过其接口/共享只读
  Diagnostics& diag;
};

// COM 派发入口（由 host wrapper 调用）：
//   ComCall resolve(ComService&, g32 this_ea) -> {ComObject*, ComView*, state}
// guest 对象调用（shim -> guest）：
struct GuestComInvoker {
  Result<CallResult> call(g32 iface_ea, std::uint16_t vtable_offset,
                          const ComInterfaceDesc* iface, const CallbackRequest& req);
  // 内部构造 02 GuestCallFrame，经 FunctionTable 的 host_fn/invoker/typed trampoline 调用；异常/线程规则按 3.7。
};

} // namespace
```

**不变量**：
- guest 可见的任何字段都是 32 位句柄/EA/函数值；host 对象/64 位指针/STL 对象不放进 guest 内存。
- 任何 shim 的 host 函数签名不含 guest 栈/寄存器参数；不含隐藏 `ShimEnv&`（环境从 05 当前 ctx/进程单例获取），以保证直接与间接调用同一 host 类型。
- `ShimCall::caller_site` 仅诊断；未知时 0，不伪造。
- 回调的 `CallbackSpec` 是 ABI/线程规则的唯一来源；不得在实现里硬编码“这个 API 就按 stdcall 4 参读”。

### 4.2 服务接口（建议）

```cpp
// 01 已定义；10 消费
Result<ModuleHandle> Loader::load_library(std::string_view guest_name);
Result<g32> Loader::get_proc_address(ModuleHandle, ExportKey);
Result<ModuleHandle> Loader::get_module_handle(std::optional<std::string_view> name);
bool Loader::free_library(ModuleHandle);
const ModuleRecord* Loader::find_loaded(ModuleHandle);
// 01 的 profile/ModuleScope/启动字段：fls_exports(Present|AbsentXp)、segment_selectors、PEB、in_codegen_scope
// 10 给 01/02/12：
ExportAnswer ShimCatalog::resolve_import(ModuleKey, NameOrOrdinal, const GuestEnvProfile&, const ModuleScope&);
ExportAnswer ShimCatalog::resolve_dynamic_export(ModuleKey, std::string_view, const GuestEnvProfile&, const ModuleScope&);
const ShimEntry* ShimCatalog::by_guest_fn32(g32);              // 02 按需分配值；当前 wsprintfA 无值/无表项；只对已物化入口索引
const ComClassDesc* ComCatalog::find_class(Clsid);
const ComInterfaceDesc* ComCatalog::find_interface(Iid);
const CallbackSpec* CallbackCatalog::find(CallbackSpecId);

// 02（A7/A11；名称以 02 当前设计为准）
g32 FunctionTable::alloc_synthetic_fn_value(ValueRange, const SymbolKey&); // 02 按需发号；10 不调/只引用结果
FnHandle FunctionTable::register_host_function(g32 value, AbiId, HostFnPtr, InvokerFn, const char* module_name, FnFlags); // 仅按需物化时；别名 register_runtime_target
LookupResult FunctionTable::lookup_fn32(g32 fn32);           // Found/Miss/MidEntry/...；Found 给 FnTableEntry
// 回调/typed 调用：10 构造 GuestCallFrame；lookup 得 FnTableEntry；按 AbiId 走 invoker 或 typed trampoline；
// 返回值写 GuestRetBuf。10 不另造 invoke_guest/resolve_and_call 表。
// 直接调用：03 按 GuestAbi/HostTypeSpec 生成 typed host call；与 lookup 同一 host_fn。
// A7/A24 host-varargs 例外：ShimCatalog 保留 HostVarargsEntry/is_host_varargs/int/fixed_arity=2/max_vararg_slots=7 契约；
//   若未来按 IatSlotPlan 物化，02 建 FnTableEntry（is_host_varargs=true / FnKind::HostVarargs；invoker 空；不套固定 InvokerFn）。
//   当前 wsprintfA 68 点全折叠、无调用外 IAT 读/取址 → 无 wsprintfA_fn32/无 IAT 写/无 FnTableEntry；03 直接 T1 host 变参调用（无 lookup/invoker）；68 点无 T4。

// 03/12：直接调用 wrapper 的 canonical host 签名由 02 的 HostTypeSpec 生成；guest varargs/T 由 03 物化 g32 arg_area（+可选 u32 slot_count）；
//   wsprintfA 例外：03 把 guest 4B 栈槽作为 host u32 vararg（64-bit/double 两槽）直接传给 host C++ 变参入口，不物化 guest arg_area；
//   当前 68 点全折叠、生成物为直接 host 调用；不保留 IAT load/lookup_fn32/invoker；无 wsprintfA_fn32/无 IAT 写/无 FnTableEntry；
//   12 生成头区分 guest-varargs 与 host-varargs、校验 IatSlotPlan（无多余物化）与未批准 T4 站点失败（A33）。

// 04（A8；10 消费）
Result<HandleRef> HandleTable::acquire(g32 h, HandleKind expect);  // 表锁内 +ref/代际/kind 校验
void HandleTable::release(HandleRef ref);                          // 最后 ref 释放后锁外 destroy
Result<void> HandleTable::add(HandleKind kind, void* payload, void (*destroy)(void*), std::uint32_t* out);
// 04 的 HandleKind 内核枚举 + Other；payload=ShimObject*（Other 时有 ObjectKind）；无 HandleKind::Module。
// 模块假句柄/合成值域：Arena::reserveValueRange/validateValueRange（非页区）；01/02 用，10 引用模块表不登记 handle。
// GuestMem（checked 访存/故障分类）与 FaultSink=void(*)(const FaultRecord&) 由 07 安装（A2）。

// 05（A16/A10；10 消费）
GuestThreadCtx* ThreadManager::current();
Result<ThreadControl*> ThreadManager::prepareGuestThread(const ThreadPrepareRequest&); // 05 解析 start/建 ctx/栈
void ThreadManager::commitThreadHandle(ThreadControl*, g32 handle);
Result<void> ThreadManager::startGuestThread(ThreadControl*);
void ThreadManager::rollbackPreparedThread(ThreadControl*);
Result<void> WinmmCallbackRunner::invoke(const GuestCallFrame&, const WinmmFire&); // 05 拥有 WinMM ctx/栈/边界
g32 ThreadManager::current_tid(); GuestThreadCtx* ThreadManager::find(tid);
LastError& ThreadManager::last_error(GuestThreadCtx&); TlsFlsService& ThreadManager::tls_fls();
Result<void> ThreadManager::sleep_ms(g32 ms, bool alertable);
// ThreadWait::wait(ThreadControl&, WaitPredicate, timeout)/wake(ThreadControl&) 只做阻塞/唤醒；
// 10 的 MessagePort 放 GuestThreadCtx.message_port；10 负责 MsgWait/消息语义。

// 07（A2/A7；10 只引用，不造类型）
struct FaultRecord; struct GuestExceptionView;   // 07 唯一运行时记录/视图
// 07 搜索入口 canonical = guest_dispatch_search(view)（B3）；10 不发起搜索/不调用它。
[[noreturn]] void fault_bridge_raise(FaultRecord);                 // RaiseException/显式 raise 入口
[[noreturn]] void terminate_guest_fault(const FaultRecord&, const char* why);
[[noreturn]] void guest_unhandled(const FaultRecord&, const char* why); // 线程入口/未处理
void setFaultSink(void (*)(const FaultRecord&));                    // 07 安装；04 存；10 不另设 sink
// B4：10 的 exit 3 非搜索路径（不构造 FaultRecord、不进 guest_dispatch_search）
enum class TrapKind : uint8_t; // 07；10 用 Other
[[noreturn]] void guest_trap(TrapKind kind, g32 guest_ea, u32 site_id); // 10 默认路径：未实现/不支持/RtlUnwind/trap target/%n 拒绝等；10 先写自身诊断
[[noreturn]] void guest_terminate(const FaultRecord& record, const char* why); // 仅当 10 已持有 07 产出、04 分类填入的 FaultRecord；不改写字段
// translator/06 的 NormalExitSpecial/raise_cxx_from_record 等由 06/07/11 拥有；10 不写 guest ER/CONTEXT。

// 09（A14；10 只转发）
const CpuFeature& CpuFeature::current();       // IsProcessorFeaturePresent/CPU 查询的唯一定义来源

// 11（A24；10 强制调用 FormatService::format_a）
// CrtFormatRequest：11 的输入改为 HostVarargSlots（host 槽/va_list；10 从 host C++ varargs 读出的 u32 槽；64-bit/double 两槽），
//   不再强制 guest g32 arg_area；fmt_ea（guest 格式串）、dialect=WsprintfA、profile（1024/%n）、host 输出缓冲；
//   host 槽读取器/va_list 字段名由 10/11/12 对齐。11 从 guest 访存读格式串；host 槽/输出缓冲是 host-only；不调用 host printf/locale。
int32_t FormatService::format_a(const CrtFormatRequest& req);   // 11 拥有；10 的 wsprintfA 调用
// wsprintfA: host C++ 变参（A7 例外）；68 点 T1；dialect=WsprintfA；1024 字符上限；%n 默认拒绝（10 的 API 合同/profile）；无 size/LastError 语义按 §3.4；
// _sprintf_s/_printf: 固定 T（A35/D14）；guest arg_area/guest va_list；不调用 FormatService；10 不转 host varargs。
// TextCodec/LocaleService 与 11 的 CRT 共用；同一字节/locale/TLS/FLS 值必须一致。
```

### 4.3 谁提供 / 谁消费

| 对方 | 10 需要对方提供 | 10 提供/承诺给对方 |
|---|---|---|
| 01（A10/A29/A28） | PE import descriptor/slot、模块 manifest/export、资源/版本、guest 路径、模块表、DllMain 机制、`ModuleScope`、`GuestEnvProfile` 启动字段（`fls_exports` 默认 Present、段选择子、PEB/启动常量）、pin/启动/配置失败（exit 2） | `ShimCatalog`（按 profile/scope 的模块/导出/状态/ABI/实现回答）、`GetModuleHandle/LoadLibrary/GetProcAddress/FreeLibrary` shim 外壳、**按 `IatSlotPlan` 的 IAT 绑定/物化决定**（仅 materialize 时取 02 同值；fold-only 不写槽）、AGERC 21 导出的 shim-only 回答 |
| 02（A7/A11/A33） | `GuestAbi`/`AbiId`/`HostTypeSpec`/`HostFn`/`InvokerFn`/`GuestCallFrame`/`GuestRetBuf`/`VarargBlock`、函数表 `lookup_fn32`/`register_host_function`/`alloc_synthetic_fn_value`、合成 `guest_fn32`、回调 typed trampoline/invoker、接口/方法 ABI/变体；**`host-varargs` 契约（`HostVarargsEntry`/`is_host_varargs`/`fixed_arity=2`/`max_vararg_slots=7`；按需建表、不套固定 `InvokerFn`）**、T4 批准/默认空清单 | `ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec`、ABI 需求（`AbiId`/`HostTypeSpec` 依赖，`wsprintfA` 标 host-varargs）、trap 列表、host wrapper（`HostFn`）登记；不自行发号/不请求 T4 |
| 03（A7/A33） | 直接把 shim 目标 lower 成 host 调用；guest varargs/T 的 `g32 arg_area`（+可选 `u32 slot_count`）物化；**`wsprintfA` 例外：把 guest 4B 栈槽作为 host `u32` vararg（64-bit/double 两槽）直接传给 host C++ 变参入口**；调用点诊断；不把 `guest_fn32` 当本机地址；trap 点生成；**T4 仅按 02/03/12 批准清单** | catalog 的 ABI/符号信息；`wsprintfA` host-varargs 标记；02 表目标；回调原型；回调目标解析结果；`wsprintfA` 68 点均 T1 |
| 04（A8/A2） | arena/guest 内存/堆/页/句柄表、`HandleRef acquire/release`、`HandleKind`+`Other`、`ObjectKind` payload、`reserveValueRange`/`validateValueRange`、checked 访存、`FaultSink` 存储（由 07 安装）、对象内存 | `ObjectKind` 枚举与 `ShimObject` payload；对象销毁/等待/句柄语义；模块假句柄不登记 handle；COM object/vtable 内存；`ShimEnv` 对象/服务 |
| 05（A9/A10/A16/A25） | 每线程 ctx/栈、`prepareGuestThread`/`commitThreadHandle`/`startGuestThread`/`rollbackPreparedThread`、TLS/FLS 值/回调（默认 Fls*）、WinMM ctx/`WinmmCallbackRunner`、`ThreadWait`、每线程 `last_error`/`message_port`、异常槽 | `CreateThread`/`Tls*/Fls*/Wait*` shim 外壳；WinMM timer 服务（`GuestCallFrame`）；线程句柄/事件/同步对象（10 对象模型）；`MessagePort`/消息队列/`MsgWait` 语义（05 只阻塞/唤醒）；`RtlUnwind` 不实现/`RaiseException` 入口 |
| 06（A12/A20/A25） | guest 异常族/捕获/终止、同线程回调异常传播规则、`GuestThrow`、`NormalExitSpecial` call-site override（不重复定义）、06 的 landing pad；`RaiseException` C++ 码的 gate（A32） | shim 帧可展开/不吞异常；`RaiseException`/UEF/`RtlUnwind`(trap) 的 shim 外壳；回调边界分类；Stage 0 终止调用；不定义 fault 类型 |
| 07（A1/A2/A7/A28/B3/B4） | **唯一记录/视图/搜索**：`FaultRecord`/`GuestExceptionView`/`guest_dispatch_search(view)`/`guest_trap`/`guest_terminate`/`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`/`setFaultSink`/`raise_exception` 入口/translator/`SE_Exception`/UEF/unhandled 流程；exit 3/4 合同 | `RaiseException`/UEF/`TerminateProcess`/`ExitProcess` 的 shim 外壳与 `SetUnhandledExceptionFilter` 存储；回调/异常边界的 fatal；**不构造 FaultRecord/CONTEXT/ER**；10 的 exit 3 非搜索路径用 `guest_trap(TrapKind::Other, ea, site_id)`/`guest_terminate(record, why)` |
| 08（A13/A27） | guest RTTI/异常类型匹配；`StartupExceptionPtrRoute {Keep,Stub}`（默认 Keep）；`EncodePointer` 数据/函数边界；`__ExceptionPtr` 数据模型 | COM 对象/接口描述（不承诺 guest RTTI）；host 对象 `QueryInterface` 语义；`EncodePointer`/`DecodePointer` shim（32 位不透明，只有函数值进 02 表） |
| 09（A14） | `CpuFeature` 与 `IsProcessorFeaturePresent(10)=1` 的唯一定义、FP/helper 边界、`D3DX`/ST0 返回 FP 语义 | `IsProcessorFeaturePresent` shim 仅转发；D3DX/图形 shim 的 FP 输入；`GetSystemInfo`/profile CPU 字段；D3D9/D3DX 数值接口 |
| 11（A24） | **`FormatService`（拥有者；10 强制调用）**、`FormatService::format_a(const CrtFormatRequest&)`；**`FormatService` 输入为 host 槽/`va_list`（10 从 host varargs 读的 u32 槽；64-bit/double 两槽），不再强制 guest `g32 arg_area`**；`fmt_ea`/dialect/profile/host 输出缓冲；文本/编码/locale 共享、CRT 对 Tls/FLS/Heap/Win32 API 使用/替换范围 | Win32 API（含 `wsprintfA`、Tls/Fls、Heap/内存 API）、`wsprintfA` 的 host C++ 变参/API/1024/`%n`/返回值/NUL 语义；host 槽/`va_list` 输入；`_sprintf_s`/`_printf` 固定 T（guest varargs；不走 host varargs/FormatService；A35/D14）；共享每线程状态 |
| 12（A18/A28/A29/A33） | 生成 catalog/headers/wrappers（消费 10 的 `ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec`）、**生成头区分 guest-varargs 与 host-varargs 入口**、合成值唯一性/pin 校验、`ModuleScope`、`GuestEnvProfile` pin/验证、编译 flags（异常/unwind/stack protector）、build gate（含未批准 T4 失败）、平台 facility 构建、测试/诊断 | 声明源/catalog schema/ABI 需求/回调/接口表；`wsprintfA` host-varargs 声明（当前无 `wsprintfA_fn32`/无表项/无 IAT 写）；平台适配接口；退出码 0/2/3/4 的 10 侧分层；profile 数据；**12 不在 10 之外重新手写 shim 表** |

### 4.4 `待其他模块确认`（显式清单）

1. **02（主要；A7/A11）**：
   - `GuestAbi`/`HostTypeSpec`/`InvokerFn`/`HostFn` 的最终字段；shim 的 host wrapper 如何由 02/12 生成；**不另造 `AbiDesc`/`HostFnRef` 真源**。
   - `alloc_synthetic_fn_value` 的窗口/确定性算法；`IatSlotPlan`（02 字段/03 使用分类/01 写槽）与按需物化；`ShimCatalog` 与 02 `FnTableEntry` 的联表仅针对物化入口；直接调用（03 生成）与物化后的间接调用（02 lookup/invoker/typed trampoline）如何保证同一 host 类型/同一目标、同一 `guest_fn32`；**当前 wsprintfA 68 点全折叠→无值/无表项**。
   - varargs：guest 自定义/T 的 `g32 arg_area`（+可选 `u32 slot_count`）布局/物化/`first_vararg_stack_off`；**`wsprintfA` 例外（host C++ 变参）**：`ShimCatalog` 保留 host-varargs 契约（`HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7`）；**当前 68 点全折叠→无 `wsprintfA_fn32`/无 IAT 写/无 `FnTableEntry`**；未来仅按 `IatSlotPlan` 物化时建 host-varargs 表项（不能套固定 `InvokerFn`）；`_sprintf_s`/`_printf` 固定 T 按 guest `arg_area`/guest `va_list`（不调用 FormatService、不转 host varargs；A35/D14）。
   - 接口方法 ABI（stdcall+this）与 guest 对象 ABI 变体；`QueryInterface`/`AddRef`/`Release` 是否共享目标；COM 方法 `guest_fn32` 是否构建期枚举（本设计建议是）。
   - trap 目标如何 ABI 无关地调用/诊断；函数表 miss/ABI 不匹配的 `LookupStatus`/`AbiError` 到 07 的映射；`RtlUnwind` 作为 trap 的表示。
   - `register_host_function`/`register_runtime_target` 的正常路径空实现/是否预留（仅按需物化时用）；`GetProcAddress` 未实现/未知导出用的 trap 值；**host-varargs 契约/按需表项的头生成字段**。
   - **A33**：T4 批准清单/默认空；T2/T3 不匹配走 T3/trap、禁止自动降级 T4；10 的 `wsprintfA` 68 点均 T1、不请求 T4（不属 10 的审批类型/清单）。
2. **01（A10/A29/A28）**：
   - `LoadError` → LastError/返回值映射（NotFound 126/BadImage 193/DllInitFailed 1114/InvalidHandle 6/PinMismatch fatal/exit 2）；`GetProcAddress` 无效句柄/序号错误。
   - 模块 handle/名称归一化/`GetModuleHandle`（NULL→主模块、已卸载=Detached）、`GetModuleFileName`、`FreeLibrary` 行为；AGERC/装饰名；系统模块 handle 在值域内不可解引用；**模块句柄不是 handle-table 条目**。
   - `ShimCatalog` 的导入覆盖门由谁执行（01/12）；静态导入 `AbsentInProfile` 是构建错误还是 profile 异常；`DllMain`/entry 边界（A20，06 定义）与失败映射。
   - `GuestEnvProfile.fls_exports` 默认 Present 的落地（4 个 Fls* 回答、05/11/12 登记）；`AbsentXp` 变体；OS 版本/touch/DWM 的 profile 选择；`GetVersionEx`/启动字段一致性。
   - `ModuleScope` 是否含 AGERC、shim-only 的 21 导出回答/entry 实现来源；AGERC 反向回调/资源查询；D13 延后的边界。
   - **IAT 按需物化（用户最终口径）**：`IatSlotPlan` 的写槽/不写槽由 01 执行；当前 `wsprintfA` 68 点全折叠、无调用外 IAT 读/取址 → 不写槽/无合成值；若数据读/取址/未知间接则物化。
   - 启动/pin/profile/catalog/scope 失败一律走 **exit 2**；10 的结构化错误接口/诊断字段。
3. **03**：
   - 直接 shim 调用的 host wrapper 生成形状；guest varargs/T 的 `arg_area` 物化（与 02/11 分工）；**`wsprintfA` 例外：68 个可见点按 host C++ 变参 T1 直接调用，把 guest 4B 栈槽作为 host `u32` vararg（64-bit/double 两槽），不物化 guest `arg_area`、不做 per-arity wrapper、不走 T4；当前全折叠→生成直接 `lift_shim_wsprintfA`（无 IAT load/lookup/invoker、无 `wsprintfA_fn32`/IAT 写/表项）**；调用点诊断 `site`（`caller_site` EA + `site_id`，供 B4 `guest_trap` 参数）；不把 `guest_fn32` 当本机地址；trap 点生成；**未批准 T4 生成期拒绝**。
   - byval/sret 的 lowering；`D3DX` float/ST0 返回值；调用点 ABI 与 callee 声明不兼容的 abort；`GuestCallFrame` 在间接/回调站点的构造。
4. **04（A8/A2）**：
   - `HandleRef acquire/release` 的最终签名/代际/kind 校验；`Other` payload 到 `ShimObject::ObjectKind` 的冻结枚举；`HandleKind::Heap`/`HeapHandle` 归 04；**不要求 04 增加 Find/Window/Menu 枚举**（默认 `Other`+ObjectKind）。
   - 句柄表/对象表锁与销毁回调的锁外纪律；`acquire` 失败如何反映为文档错误；后台服务持有 `HandleRef` 的时机。
   - guest 堆给 COM 对象/vtable/字体/表面/媒体样本的分配/对齐；checked 访存/`FaultRecord`/`FaultSink` 在 shim 中的调用（07 安装）；`VirtualAlloc`/页保护/共享；模块假句柄/合成值域 `ValueRange` 的窗口。
   - `HeapSet`/进程堆/`Global*`/`Local*`/`CoTaskMem*` 的分配 API 细节；无宿主指针。
5. **05（A9/A10/A16/A25）**：
   - `ThreadPrepareRequest`/`prepareGuestThread`/`commitThreadHandle`/`startGuestThread`/`rollbackPreparedThread` 的最终字段/失败码映射；`CREATE_SUSPENDED`/`ResumeThread`/`SetThreadPriority`/`SuspendThread`/`ExitThread` 的 Stage 0/完整集语义。
   - WinMM `timer service` 与 `WinmmCallbackRunner::invoke(GuestCallFrame, WinmmFire)` 的时序（prepare/ctx、回调 return、`TIME_KILL_SYNCHRONOUS`、回调内 `timeKillEvent`）；`GuestCallFrame` 参数布局。
   - `ThreadWait::wait/wake`、`MessagePort`/`GuestThreadCtx.message_port` 的最终接口名/唤醒协议；`MsgWaitForMultipleObjects`/`WaitMessage` 端到端；消息队列与同步对象等待的组合。
   - 每线程 LastError/TLS/FLS 真源；`TlsGetValue/FlsGetValue` 成功清 LastError；FLS 默认 Present/`AbsentXp` 变体；FLS 回调/PTD 顺序、进程退出不跑 guest FLS；host 线程判定/`currentThreadCtx`。
   - 线程句柄 signaled/关闭/等待；`FLS`/`ExitThread`/`_endthreadex` 清理；`ThreadControl` 与 10 handle 的引用/销毁分工。
6. **06（A1/A2/A25）**：
   - guest 异常族的 host 类型/捕获点；同线程回调异常穿过 shim 的具体许可/禁止与 landing pad 边界；Stage 0 的终止入口；`except` 的 C++ 码/foreign 规则。
   - `NormalExitSpecial` call-site override（`0x4123C4`）由 06 唯一定义，11/03/12 引用；10 只保证 `GetMessageA==0` 不特殊退出；S0-6A/B 待用户/06。
   - object finalize/析构是否可触发 guest 异常；`SetUnhandledExceptionFilter` 的 guest 回调调用是否在 07 的 unhandled 流程（10 只存/交 07）；06/07 的 `guest_unhandled`/terminate 边界。
   - guest COM 对象方法/翻译后的 WndProc 抛出时的 owner stack unwinding 合同（shim 帧可展开/不 catch；host 异常不进入）。
7. **07（A1/A2/A7/A28/A32）**：
   - `RaiseException`（4 点）参数读取/`nargs≤15`/`flags`/`args` 的上限/拒绝语义；`RtlUnwind` 不实现（trap）；`SetUnhandledExceptionFilter`/`UnhandledExceptionFilter` 的 API/存储/返回旧值由 10，unhandled 流程/UEF guest 回调调用由 07；Stage 0 不调 guest UEF。
   - **B4 已定**：10 的 exit 3 非搜索路径用 `guest_trap(TrapKind::Other, guest_ea, site_id)`（默认）或 `guest_terminate(record, why)`（仅持有 07 产出/04 分类填入的记录时）；10 写自身诊断后调用，07 出 FB-D7 日志/退出码；不构造 `FaultRecord`，不走 `guest_dispatch_search`。
   - `RaiseException`/人工 guest fault/guest 内存非法访问：完整集走 07 搜索还是 API 文档失败；`FaultRecord`/`GuestExceptionView` 字段唯一性；`FaultSink` 安装。
   - `TerminateProcess`/`ExitProcess` 的 guest code 映射/日志；macOS 8 位映射记全文；host 内部失败 exit 4 与 guest trap exit 3 的区分；`RtlUnwind`/C++ 重抛 gate（A32）。
   - translator/PTD/UEF 在回调/线程中的状态；`guest_unhandled` 终止整个进程（不跨线程）；`SE_Exception`/CONTEXT 不由 10 构造。
8. **08（A13/A27）**：
   - host COM 对象是否需要 guest RTTI/类型信息（默认不提供；`QueryInterface` 是正路）；guest COM 对象的 RTTI/异常类型匹配边界；`IID`/`CLSID` 比较与类型名的关系；AGERC 跨模块类型匹配。
   - `EncodePointer`/`DecodePointer` 的 32 位不透明值：函数（`GetProcAddress`）进 02 表、`ThrowInfo*` 等数据不得被 02 解析/调用；`__ExceptionPtr`/启动路径使用；恒等 vs cookie（10 定，08 可接受恒等）。
   - `StartupExceptionPtrRoute {Keep,Stub}`（默认 Keep）由 08/11 唯一来源；10 不定义/不重复；`_InitBadAllocException` 对 `EncodePointer` 的使用；`current_exception` G/H 默认 N gate。
9. **09（A14）**：
   - `CpuFeature`/`IsProcessorFeaturePresent(10)=1` 唯一定义；01 启动消费/记录，10 只转发；其他 CPU 查询值；不依赖宿主 CPU。
   - D3DX/图形返回 float/double 的 FP 语义；`D3DXMatrix*`/shader 的舍入/精度（x87→double/float）；`D3DXCreateEffect*` shader 执行 FP 合同；LONG double 等。
   - `__except1/2`/`__raise_exc*`/`__XcptFilter`/`___set_fpsr_sse2` 的 route 归 06/09/11（M13），10 不定义/不重复；`RaiseException` 的 FP 码入口只按 07 的 API。
10. **11（A24/A10/A7）**：
    - **`FormatService`（11 已定义）**：10 的 `wsprintfA` 强制调用 `FormatService::format_a(const CrtFormatRequest&)`；**输入改为 host 槽/`va_list`（10 从 host C++ varargs 读出的 u32 槽；64-bit/double 两槽），不再强制 guest `g32 arg_area`**；`fmt_ea`（guest 格式串）、`dialect=WsprintfA`、profile（1024/%n）、host 输出缓冲；host 槽读取器/`va_list` 的字段名由 10/11/12 对齐；`wsprintfA` 不把 host `va_list` 交给 guest；1024 字符上限；`%n` 默认拒绝（10 的 API 合同/profile，11 实现）；返回值/NUL/LastError；不得使用 host printf/locale。
    - `_sprintf_s`/`_printf` 固定 T（A35/D14）；标准语义/`dialect` 与 10 无关；调用点 guest `arg_area`/guest `va_list`，不调用 FormatService，10 不转 host varargs；`wsprintfA` 与 `_sprintf_s` 的差异用例；11 的 formatter 与 10 的 CP932/codepage 服务（11 可调 10 的 TextService，反之亦然）。
    - 文本/编码/locale/大小写/`LCMapString` 与 CRT 的共享；CRT 是否使用 10 的 `TextService`/`FormatService` 或反向（不得两套）。
    - CRT 对 `Heap*`/`Tls*`/`Fls*`/`GetProcAddress`/`EncodePointer` 的使用；CRT 替换后直接调 04/05 服务还是经 Win32 shim（必须共享真值）；FLS 默认 Present/`_freefls` 释放 PTD；`_set_se_translator`/`_set_new_handler`/`_atexit` 的归属与 Win32 交互。
11. **12（A18/A28/A29）**：
    - 生成顺序/落点：10 的 `ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec` → shim catalog/headers/wrappers；**生成头区分 guest-varargs 与 host-varargs 入口（`wsprintfA`）**；12 读取 08/10/11 现有设计并加入输入/生成物清单；校验唯一性/pin（仅按需物化的值/表项）；**校验 `IatSlotPlan`：当前 wsprintfA 68 点全折叠、无调用外 IAT 读/取址 → 不写 IAT 槽/无 `wsprintfA_fn32`/无 FnTableEntry；若有数据读/取址/未知间接则按 plan 物化**；**12 不重写 10 的声明**；**未批准 T4 站点构建失败（A33）**。
    - 编译 flags（异常开、unwind 信息、无 `noexcept`/`catch(...)` 截断、两端）、平台 facility 编译/链接、host RTTI 关闭/符号检查、shim 表可审计性。
    - 退出码 0/2/3/4 的最终表与 10 的 fatal 分类；`ModuleScope` 开关与 AGERC 根范围；`GuestEnvProfile`（含 `fls_exports`）pin/验证；`NormalExitSpecial`/`StartupExceptionPtrRoute` 的 12 验证；构建期/运行期 strict 模式；测试 harness/探针注册。
    - 测试/验证编排：10 的合同探针 vs 12 的 runner/记录模板；不得把全量测试/计数当正确性证明；外部资产（字体/媒体解码库）构建/许可。
12. **用户/父级（设计取舍，不静默）**：
    - `GuestEnvProfile` 的非启动字段默认（OS 版本/touch/DWM/joystick/audio 设备可用性、`GetVersionEx` 口径）；**FLS 默认 Present 已由 A10 冻结**，只剩 `AbsentXp` 是否作为受支持变体的问题（不是默认）。
    - DShow movie 音频支持范围/首个切片；D3D9/D3DX 的首版能力子集（接口/着色器/格式）；AGERC 菜单/对话框与类型库范围；本轮 AGERC 是否 in-scope（`ModuleScope`）。
    - 是否接受“目标有但未实现 ⇒ trap”在哪些可选路径上（与“尽量跑通已知路径”的顺序）；DShow 只同步 `Length/SyncRead`、不调 `Request`/不建 async pin（已按设计/05 对齐）；WMV/MP4 能力门。
    - Stage 0 S0-6A/B、完整预算等父级/用户项不在 10 裁决。
13. **跨模块共同**：
    - 谁负责在 WMV/MP4 的 MFSession ctor 之前拦住 ConcRT（01/03/05/10）；不允许按 EA 特判；10/01 能做的文件/媒体 API 能力门与 05/03 的配合。
    - 回调用 exception 传播/跨 shim unwinding 的两端实验；host-only 服务线程失败/关闭顺序；`ExitProcess` 收尾；进程主线程/窗口设施主线程亲和；消息等待/`SendMessage` 死锁边界。
    - 两端 profile 一致性验证、无 oracle 的已知路径编排；`saves/` 只读（不写素材）；AGERC/资源/版本 pin；`Pid/Tid`/时间等非确定值的验证口径。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期（构建）错误（不生成/不静默）

- 静态导入没有 catalog 回答 / 同 symbol 重复不同声明 / 实现缺失 / `AbiId` 缺失 / `guest_fn32` 冲突/值域重叠 / catalog 中方法槽缺失/重复；
- `AbsentInProfile` 与目标静态导入/profile 不一致（profile 配置错误）且未显式声明；
- 回调原型表缺失/回调目标无法在 02 建根/ABI 变体缺失；`wsprintfA` 的 **host C++ 变参合同**（host 入口签名、guest 4B 槽→host `u32` varargs、64-bit/double 两槽、`HostVarargsEntry`/`is_host_varargs` 契约、68 点 T1）未与 02/03/11/12 对齐；**`IatSlotPlan` 误判/多余物化**（当前 68 点全部折叠、无调用外 IAT 读/取址，却生成 `wsprintfA_fn32`/写 IAT 槽/建 FnTableEntry）应构建失败；未批准 T4 站点（12 构建期）失败；
- 接口/类描述 IID/CLSID 冲突、vtable 偏移非 4 字节对齐/槽重复、guest 对象所需接口方法 ABI 缺失；
- 动态导出 catalog 与 `01` 的模块 manifest 冲突；profile 生成时版本/导出面不一致；
- 覆盖门通过但实现引用未链接/未定义（由 12 编译链接捕获）。
- **A33**：未批准 T4 站点由 12 构建期失败/报告；10 不定义 T4 审批类型/清单，10 的 68 个 `wsprintfA` 可见点全部 T1、不生成 T4。

报告必须列出：模块/导入/状态/trap 原因、未覆盖动态名（含两条数据驱动）、回调原型、接口/类、profile 差异。**不把“构建报告”当测试断言数字**（仓规 §10）；构建门检查的是结构性不变量（0 unknown、no duplicate、所有槽有实现/trap）。

### 5.2 运行期 API 失败 vs guest trap / host 失败（A28）

| 情形 | 处理 |
|---|---|
| 文档规定的失败（无效句柄/参数/不存在/缓冲区不足/无设备/权限等） | 返回文档值 + 按 `LastErrorPolicy` 写 LastError；可一次性诊断；**不 abort** |
| 正常调用但目标 OS 存在、我们未实现/本版不支持 | trap（PresentUnimplemented）→ 打印 symbol/site/线程/原因 → **guest 侧 trap/terminate（exit 3），10 调 07 `guest_trap(TrapKind::Other, ea, site_id)`**；不读 guest 参数伪装、不跑 SEH/translator；不返回伪造失败 |
| profile 中目标 OS 不存在、动态查询 | `GetProcAddress` NULL + 127 / `LoadLibrary` NULL + 126（+诊断）；静态导入则构建/profile 错误 |
| 未知动态名/模块 | 文档失败 + 一次性响应诊断；strict 可升级为 abort |
| 回调目标缺失/ABI 不匹配/函数表 miss | **guest 侧 trap/终止（exit 3）**（02/07 的 miss 分类；10 可经 `guest_trap(TrapKind::Other, site, site_id)` 终止），不跳过回调、不猜栈；不当作 guest 异常、不跑 translator；内部表不一致才 exit 4 |
| 内部对象表/句柄表不变量破坏、wrapper 与声明 ABI 不一致、实现/服务 bug | **host 内部失败（exit 4）**；不转成 guest 错误 |
| 启动/装配/profile/catalog/`ModuleScope` 配置错误（guest 执行前） | 归 **01 的启动/pin/配置合同（exit 2）**；10 报告结构化错误；不伪装 guest API 失败 |
| host 资源（音频设备/GPU/文件系统）失败 | 若 API 文档有设备错误→返回文档错误/诊断；不可恢复则 host 失败（exit 4）/服务失败；服务线程捕获 host 异常，不让其进入 guest |
| guest 内存非法访问（shim 内读/写 guest 指针） | 按 API 文档决定：可验证的返回文档错误；文档规定会产生访问异常/无法验证的 → 完整集交 07 的 guest fault（不伪造 guest EIP；字段/偏差登记），Stage 0 终止；host helper 不直接崩 |
| guest 异常穿过同线程回调（完整集） | 按 06/07 传播；Stage 0 终止；异步/线程入口边界终止；不被 shim 吞 |
| `RtlUnwind` 被 guest 调用 | 07 不实现、10 登记 PresentUnimplemented/trap → 10 记自身诊断后 `guest_trap(TrapKind::Other, caller_site, site_id)`（exit 3）；不假装成功 |
| 进程退出/线程退出无异常 | 正常返回/句柄 signaled；`ExitThread` 完整集按 05；不吞未捕获异常 |

**不使用返回值表达“未实现”**（除非目标 OS 上该 API 本来就返回该失败）。`E_NOTIMPL` 只能用于 COM 接口文档允许的“未实现可选方法”且该 IID/方法确实在目标对象上可返回它；不能用来掩盖缺失实现。
（每个 COM 方法的返回值语义按 SDK/文档；未实现方法槽直接 trap 更安全。）

### 5.3 异常边界矩阵

| 位置 | Stage 0 | 完整集 |
|---|---|---|
| 同线程 guest 回调（WndProc/Enum/guest COM/DShow/DDraw） | 任意 guest throw/fault → 终止 | guest 异常族可穿过 shim 传播（shim 帧可展开）；host 异常→host fatal |
| 异线程 WinMM TimeProc | 回调边界终止 | 回调边界终止（不跨线程传播）+ 07 语义按线程无 translator |
| 线程入口 / FLS 回调 | 终止 | 终止（未捕获）；FLS 回调内异常同 |
| `RaiseException` shim | 终止（不构造 guest ER/translator） | 交 07/06 的 guest 异常路径（code/flags/nargs/args）；C++ `_CxxThrowException` 由 06 |
| `RtlUnwind` shim | 不支持/trap（exit 3；10 调 `guest_trap(TrapKind::Other, ea, site_id)`） | 不支持/trap（07 不实现；若 11 替换 EH 运行时不达；否则 `unimplemented` + `guest_trap`） |
| UEF/`UnhandledExceptionFilter` | 终止（不被调用/按 07 决定） | 按 06/07 的 unhandled 语义；可在故障线程调 guest filter |
| host-only 服务线程中的 host 异常 | host fatal/服务失败 | 同 |
| 回调目标缺失/ABI 不匹配/表 miss | guest 侧 trap（exit 3） | guest 侧 trap（exit 3） |

**shim 实现要求（A25/B4）**：完整集**同线程可传播 guest 异常的 shim 帧**不得 `noexcept`、不得有 catch-all、不得在回调期间持锁；如果实现必须在 `catch(...)` 中做清理，
必须先 `catch (const GuestExceptionBase&) { cleanup; throw; }` 再处理 host 异常；或完全不用 catch。只有不位于 guest 异常传播路径的帧可 `noexcept`/边界 catch。
异线程/线程入口/FLS 边界捕获后按 07 的 `guest_unhandled`/终止；Stage 0 全 terminate。host 异常→exit 4。12 的构建检查/代码审查要覆盖关键回调 shim。

### 5.4 Stage 0 vs 完整集（本模块视角）

| 项 | Stage 0 | 完整集 |
|---|---|---|
| Win32 API/句柄/COM/线程/消息/文件/媒体/D3D/音频合同 | 同（正常路径所需全部 shim） | 同 |
| 回调原型/线程规则/栈 | 同（05 提供栈；异线程 WinMM；线程入口/FLS） | 同 |
| guest throw/fault/显式 `RaiseException`/translator | 一律终止；不构造 guest ER/CONTEXT/`SE_Exception`；06/07 的最小终止 | 06/07 完整语义；同线程 shim 帧可展开；异步边界终止 |
| UEF/`SetUnhandledExceptionFilter` | 存储 shim 可以存在；是否调用由 06/07；终止时不执行 guest filter | 06/07 调用/顺序 |
| 同线程回调中的异常 | 终止 | 可传播到 guest catch |
| host 异常隔离 | 同（host fatal，不被 guest catch） | 同 |
| COM 对象 finalize 中 guest 回调 | 若需回调 guest，同线程；异常终止 | 同线程/传播规则 |
| `ExitProcess`/正常退出 | 同；但 `Command_Exit_Exception` 若被 Stage 0 终止则不会到 `ExitProcess`（06 的 S0-6 决定） | 06/07 正常退出 |
| 不支持项（MF/ConcRT/DShow async/…） | 同 | 同 |
| 失败诊断/退出码 | 07/12 统一 | 同 |

**不能**把 Stage 0 的“所有 throw 终止”当作“以后只需补 translator”；Stage 0 不需要 translator，但 06 的 EH/SEH 识别、正常帧/清理、
`exception_ptr` 启动等仍是独立工作（`cost-eh.md` §9，不在 10 计）。10 的 shim 合同在 Stage 0 不缩水（API 语义/句柄/线程/回调都要建好），否则完整集会返工。
Stage 0 的 `-fno-exceptions`/S0-6B 等生成配置归 06/12（A30），10 的 shim API/边界不随之删。`NormalExitSpecial`/`StartupExceptionPtrRoute` 的归属见 §4.4，10 不定义/不重复。

### 5.5 UB / 显式偏差（10 相关，登记到文档/需求，不隐藏）

- **host 原生行为差异**：guest 可见的 profile/字符串/字体/显示/时间/错误码/导出面均由我们定义；不保证与某台真实 Windows 完全一致。验收不做 bit-identical（D6）。
- **shim 函数值不可执行**：`guest_fn32` 是合成值；guest 读取其“代码字节”是不支持的（若实现映射可读零页，读到的也不是真实代码）；不保证反汇编/钩子检测 API 字节的 guest 路径。
- **guest 读 guest 栈/返回地址/EBP 链**：host stack frames 不是 guest 对象；`&local`/`&arg` 由 03 物化；shim 不伪造 guest 栈帧（05 §3.6 第 7 条）。
- **COM apartment**：所有 host COM 对象按 agile/free-threaded 处理；不做 STA/MTA 代理/marshaling/消息泵 marshaling；跨线程直接调用按宿主锁安全，语义简化登记。
- **COM host 对象 RTTI**：不自动提供 guest C++ RTTI；guest 用 `QueryInterface` 发现接口；`typeid/dynamic_cast` 对 host 接口/对象不承诺（除非 08 另设计）。
- **宿主 UI/呈现**：窗口/菜单/对话框/MessageBox 的视觉/输入由我们的设施实现或呈现，不保证与宿主控件像素/布局一致；返回码/消息顺序按我们的逻辑。
- **字体/文本**：结果由固定 guest 字体集 + FreeType 栅格决定，不保证与目标 Windows GDI 逐像素/逐度量一致；若某字体不在 guest 资源/包内，行为需显式（fallback）并登记。
- **GPU/D3D9**：不保证与真实 GPU/驱动逐像素/逐浮点一致；shader/效果按我们定义的实现；caps/格式/显示模式按 profile；数值差异须登记（不用验收 oracle 作为“等价”证据）。
- **时间**：wall/clock 值受宿主时钟影响；单位/回绕/时区 profile 固定；不保证跨跑逐值相同。
- **线程/调度**：真线程、无 GIL；宿主调度/优先级的实际表现不同；`SetThreadPriority`/`SetThreadAffinityMask` 只记录/有限实现；`SuspendThread` 不支持；
  guest 可见的线程时序不保证跨平台一致；但 API 返回值/语义按文档。
- **文件系统**：大小写/长路径/short name/权限/共享锁/文件时间精度可能依赖宿主 FS 能力；VFS 按目标语义模拟，无法模拟的用文档错误/显式偏差。
- **音频**：真实设备/NullSink 的时钟精度/丢帧/缓冲时序不同；DSound/WinMM 的 guest 语义（事件/游标/回调/返回码）是合同，不保证逐样本与真机相同。
- **host service 失败**：设备丢失/GPU 错误/解码失败按 API 文档/诊断；不静默成功。
- **`EncodePointer` 值**：不透明、可逆、32 位；实现可用固定 guest cookie/identity；不保证与目标 Windows 的编码值相同。
- **`GetVersionEx`/profile**：与真实宿主 Windows 无关；若 engine 依赖某种版本分支，需 profile 决策/实验（§8.1）。
- **系统组件不可用**：MF/ConcRT/计时器队列/UMS、DShow 异步 pin、WMV/MP4、Aero/DWM 真实合成、IME、摇杆（无设备）、MCI/mixer（若未实现）等；明确 trap/文档失败/能力门。
- **`GetLastError`**：我们按文档的每 API 策略；不对“未规定/历史行为”做逐位保证；目标程序若依赖未文档化 LastError，需登记。
- **AGERC**：不默认为 stub；`ModuleScope` 显式决定 03 body vs shim-only 的 01/10 回答；其菜单/对话框/类型库/地图导出等范围独立研究；旧 4+17 分档不继承。

### 5.6 退出码 / 生命周期相关（A28）

**退出码表（10 的 10 侧分层；与 01/07/12 对齐）**：

| 退出码 | 含义 | 10 的归类/动作 |
|---:|---|---|
| 0 | 正常完成 | guest 正常路径/`ExitProcess(0)`；10 的 `ExitProcess` 转交 07/12 |
| 2 | 启动/pin/配置失败 | 10 的 catalog/profile/`ModuleScope`/启动装配错误由 01 的启动合同报 2；10 不把它当 guest 运行期失败 |
| 3 | guest trap/terminate | guest 调用未实现/不支持 API（已知 PresentUnimplemented）、`RtlUnwind`、guest 异常终止、guest 主动异常/Stage 0 终止等；10 的 trap 用 07 `guest_trap(TrapKind::Other, ea, site_id)`/`guest_terminate(record, why)`（不跑 guest SEH/translator） |
| 4 | host 内部失败 | host 异常、内部不变量、wrapper/ABI 不一致、host-only 服务不可恢复；10 的 host fatal |
| guest code | `ExitProcess(code)`/`TerminateProcess` | 保留 guest code + 完整日志（`origin=guest-exit`）；macOS 8 位映射记全文；不与 2/3/4 混淆 |

- `ExitProcess`（10）不返回；不运行 guest FLS/析构；不等待 guest 线程；先 flush 诊断/关闭 host 服务（12 的收尾顺序）。不把 guest code 截断/改写为 2/3/4。
- `TerminateProcess` 对当前进程：等价退出/终止；其它句柄/进程：不支持（无子进程）；文档失败/诊断；guest code 映射同上。
- `ExitThread`/FLS 回调：按 05；线程句柄 signaled 在所有 guest 清理（FLS/PTD）之后（05 §3.7.3）。10 不把“线程句柄 signaled”提前。
- DllMain：01 调 entry；10 不重复；`LoadLibrary` 失败不半装载；`DllMain` 的线程通知由 05/01 决定（`[待核]` AGERC 线程通知）；entry/DllMain 的 guest 异常边界归 06/01（A20），10 不额外 catch。
- 10 的 `ShimFatal` 分类（`shim_unimplemented`/`unsupported_feature`/`shim_internal_error`/`host_service_failure`）只作诊断/归类，不是 guest fault 类型；`FaultRecord`/`GuestExceptionView` 仍只由 07 定义。
  **B4（已解决）**：10 的 exit 3 非搜索路径使用 07 已提供的 `guest_trap(TrapKind::Other, guest_ea, site_id)`（默认）/`guest_terminate(record, why)`（已有 07 产出/04 分类填入记录）。10 不定义第二套 fault/termination 类型；host 内部失败另走 exit 4，不调用 guest_trap。

---

## 6. 验证 / 观测

### 6.1 原则

- 沿用 D6：**无独立 oracle、不做完全一致状态比较**；用存档/已知测试路径 + shim 合同探针 + 一次性诊断。
- 区分：**contract 测试**（按 Win32/COM/文档的 shim 接口合同、可重复、无游戏资产；默认 CTest 档）和 **known-path 测试**（存档/真游戏路径，跨模块、非 oracle；
  按 12 的编排，不当作“全绿=正确”）。仓规 §18：只跑改动面相关用例；不把全量当保险；测试不记录状态。
- 两端各自运行/记录（win x64 与 macOS arm64），不能以一端结果代替另一端。无头/无音频设备时用 NullSink/headless 设施，guest 可见 profile/合同不变。
- 不把读数（调用计数/墙钟/样本数）写成测试断言/文档状态；读数放诊断/观测报告（仓规 §10）。
- 默认无周期性输出；一次性启动 readout / trap / 失败诊断保留（仓规 §12.8）。

### 6.2 shim 合同探针（默认档，建议）

| 探针 | 断言/观测 | 备注 |
|---|---|---|
| 静态绑定/按需物化 | **T1 直接调用**与机器形态（`call [IAT]`/`mov reg,[IAT]; call reg`）的折叠；生成物无 IAT load/`lookup_fn32`/invoker；仅 `IatSlotPlan.materialize_value` 时写 IAT 槽、分配 `guest_fn32`/建 `FnTableEntry`，物化时 01/02/10 同值；**当前 `wsprintfA` 68 点全折叠、无调用外 IAT 读/取址 → 无 `wsprintfA_fn32`/无 IAT 写/无表项**；未来数据读/取址/未知间接才物化；直接与物化后的间接命中同一 `host_fn`；未实现导入为 trap | 01/02/03/10/12 联合；不看旧 dispatcher；`VarArgSpan` 不存在 |
| ABI 往返（A7/A24） | `GuestAbi`/`HostTypeSpec` 的 stdcall/cdecl/varargs/64 位/EDX:EAX/ST0/sret/byval；**guest varargs/T 用 `g32 arg_area`**（+可选 `u32 slot_count`）；**`wsprintfA` 例外**：host C++ `int lift_shim_wsprintfA(g32,g32,...)`，68 点（61 direct+7 IAT；arity 0:16/1:31/2:17/3:2/4:1/7:1）按 T1 直接调用，guest 4B 槽→host `u32` vararg（64-bit/double 两槽），host `va_list` 读取、无 guest `arg_area`/per-arity wrapper、无 T4；1024/`%n`；`FormatService` 输入 host 槽/`va_list`；`_sprintf_s`/`_printf` 固定 T（guest CRT；guest `arg_area`/guest `va_list`；不走 FormatService/host varargs；A35/D14） | 02/03/09/11/12 配合；测文档合同，不做游戏 oracle |
| 句柄/对象（A8） | 经 04 `HandleRef acquire/release`；创建/关闭/重复关闭/无效句柄得到文档失败；`CloseHandle`/`DeleteObject` 不持锁回调；引用/代际/等待；`Other`+`ObjectKind`（Find/Window/Menu/RegistryKey）；模块句柄不是 handle-table 条目；命名对象同/不同名 | 04/05 提供表/线程；旧“无效句柄 abort”/旧 `HandleKind::Module` 不测 |
| LastError/TLS/FLS（A10） | 每线程独立；`TlsGetValue/FlsGetValue` 成功清 LastError；**默认 profile 4 个 Fls* 导出且真实实现，FLS 回调在线程退出时被调用**；`TlsFree/FlsFree` 语义；无 PTD 不因 foreign 搜索创建（07）；显式 `AbsentXp` 变体才 TLS fallback/`_freefls` 不执行 | 05/11/12 配合；profile/FLS 一致 |
| 回调原型/线程（A16/A25） | WndProc/Enum/TimeProc/线程 start/FLS 的 02 ABI/`GuestCallFrame` 调用与返回；同线程不切栈；WinMM 在 05 ctx/栈；`CreateThread` 05 prepare→10 handle→05 start/回滚；`MsgWait`/`MessagePort`/`ThreadWait` 队列+唤醒；host-only 线程不调 guest；完整集传播帧可展开/不 `noexcept`/不 `catch(...)`，异线程/入口/FLS/Stage0 终止 | 02/04/05/06/07；异常路径分别 Stage0/full |
| 回调异常边界（A25） | 同线程回调抛出在完整集按 06/07 传播/捕获；Stage 0 终止；异线程/入口/FLS 边界终止；host 异常到 exit 4/host fatal、不被 guest catch；10 不定义 fault 类型 | 需要 06/07 夹具；两端 |
| COM/vtable | host 对象 QI/AddRef/Release、E_NOINTERFACE、trap 槽；guest 对象 vtable 解析/this 调整；`GuestCallFrame`/`GuestRetBuf`；对象 finalize；无 host 指针进 guest；host 对象不默认 guest RTTI | 02/04/08；接口描述表 |
| 消息/窗口（A16） | 队列归属/跨线程 Post/Send、WndProc 线程、WM_CREATE/DESTROY、`GetMessage` 0/`PostQuitMessage`、`MsgWaitForMultipleObjects` 唤醒（10 MessagePort + 05 ThreadWait）、菜单命令 | 05/window service；无头脚本输入 |
| 文件/路径/编码 | CP932 路径/大小写/共享/属性/时间；GUEST 根不泄漏宿主路径；VFS 错误码；版本/资源解析；AGERC `ModuleScope`（in-scope 03 body / shim-only 01/10 导出回答） | 01/04/12；用测试临时目录，不写 `saves/` |
| DSound | 设备/缓冲/Lock/Unlock/Play/Stop/当前游标/通知事件；guest feeder 线程真运行；host 音频线程不调 guest；NullSink 与真设备同合同；`DirectSoundNotify` 事件（非 guest 回调） | 05/音频服务；两端 |
| WinMM | timeSetEvent 周期/one-shot/同步 kill/回调重入；回调栈/ctx；timeGetTime/周期/设备能力；MCI/mixer/joystick 的文档失败/实现 | 05；无冻结时序断言 |
| DShow | 同步 `Length/SyncRead` 路径；graph/filter/pin/allocator/sample 接口；时钟 `AdviseTime` 真 signal；`WaitForCompletion/GetEvent`；guest renderer Receive 在 guest 线程；不调用 Request/不创建 async pin 线程；不调宿主 DShow | 媒体/05/07/12；接口合同 |
| D3D9/D3DX | 设备/接口 vtable 槽；矩阵/向量值（按 09）；effect/texture 加载；caps/profile；未实现槽 trap；呈现不读宿主 cap | 09/图形；两端 GPU 结果不逐像素比较 |
| GDI/字体 | DC/字体/位图/region 对象；TextOut/度量/glyph/枚举回调；固定字体集；不枚举宿主字体 | 字体服务；guest 字体资源 |
| 动态/未知 | 静态字符串 `GetProcAddress` 覆盖；未知名/模块 127/126+诊断；KnownUnimplemented 返回 trap 且调用中止（exit 3，不跑 SEH/translator）；strict 模式；AGERC shim-only 21 导出显式回答（非默认 stub） | 01/12；两条数据驱动名列为未覆盖 |
| 不支持项 | MF/ConcRT/计时器队列/UMS/WMV-MP4/DShow async/AGERC 对话框等触发即 trap/能力门（exit 3）；不静默成功；`RtlUnwind` 未实现 trap | 12 编排；不假装支持 |
| 退出码/终止（A28/B4） | 启动/pin/profile/catalog/scope 错 → 01 exit 2；guest 调用未实现/不支持 API、`RtlUnwind`、guest trap → exit 3，经 07 `guest_trap(TrapKind::Other, ea, site_id)`/`guest_terminate(record, why)`（非搜索）；host 内部/服务 → exit 4；guest code 保留 + 日志；不把启动失败伪装为 guest 退出 | 01/07/12；10 不定义 fault 类型；B4 已定 |
| Encode/Decode（A27） | 32 位不透明往返；函数值（`GetProcAddress`）进 02 表；`__ExceptionPtr` 的 `ThrowInfo*` 是数据、不进表/不被调用；不返回宿主地址 | 02/08/11；`__ExceptionPtr` 启动路径 |
| Format/`wsprintfA`（A7/A24） | 10 强制调用 11 `FormatService`；`wsprintfA` host C++ 变参、host 槽/`va_list` 输入；1024 字符上限；`%n` 默认拒绝；`_sprintf_s`/`_printf` 固定 T、不共享 1024/`%n`；无 host printf | 11/12；`_sprintf_s`/`_printf` 固定 T（A35/D14） |
| AGERC/`ModuleScope`（A29） | in-scope 03 body；shim-only 01/10 回答 21 导出（实现或 trap，不默认 stub）、不生成 03 body；21 个导出查询 | 01/12；AGERC 是否 in-scope 待父级 |

### 6.3 已知路径（存档/已知测试路径）验证（D6）

- 用**私有 appdata/安装副本**跑已知路径（不修改 `saves/` 素材；仓规 §9）；检查物：能否启动/到达已知画面、是否命中未实现 trap、错误/退出码、
  是否有 host fatal/异常；不比较完整状态或逐像素/逐值 oracle。12 的验收脚本/路径清单为准。
- 建议覆盖（按核实已有记录，具体由 12 定）：启动→标题（`start`/CRT/`_WinMain`/窗口消息/音频 feeder）；LOGO/OP 影片（DShow SyncRead/Length、
  渲染器/时钟/事件）；标题/选项/Live2D（D3D9/D3DX、GDI 文字）；存档读取/保存（文件/VFS/存档格式由 guest）；AGERC 装载/反向回调/地图（按 `ModuleScope`；若进入）；
  DSound feeder 正常运行（切存档/音频事件）；WinMM 条件路径（若影片 EOS `Delay>=50ms` 满足）。
- **不做的**：不设定独立 oracle；不做完全一致状态比较；不把“到达某界面/存档链走通/播放完成”当默认 CTest 的业务正确性判据（仓规 §12.4）；
  已知路径是集成验收/诊断，不是契约测试替代品。若某端缺媒体/图形/链路，标记“该端未验”，不用另一端结果替代。
- 两端分别跑；平台差异只在 shim 内部（宿主设备/窗口/GPU），guest 合同/输入脚本/已知路径相同。

### 6.4 诊断 / 观测（建议）

- **一次性启动 readout**：catalog 构建/运行版本、profile（OS/CP932/CPU/显示/字体/导出面；**`fls_exports` 默认 Present**）、`ModuleScope`、静态导入覆盖（trap/absent 数）、动态导出覆盖/未覆盖名、
  回调原型/接口/类、host 设施（窗口/音频/GPU/字体/null sink）、线程设施；**不写“与真机等价”**。
- **trap 诊断**（一次/失败）：`unsupported`/`unimplemented` 的 module!name、调用点 site（若有）、线程 tid、当前 guest 函数/模块、原因、是否 Stage0/full；
  不打印宿主指针/未验证 guest 页。
- **opt-in trace**（默认关）：每个 shim 调用/回调/对象创建/等待事件；可按 symbol/模块/线程过滤；默认不周期输出；大流量只在构建/诊断档。
- **计数**（只读/归因）：trap 数、动态未知名、对象数、线程数、消息队列深度、音频 underrun（若有）、媒体帧/样本数、GPU 失败；不作为正确性断言。
- **不变量/错误日志**：host fatal/guest trap 的统一格式/退出码（0/2/3/4）由 07/12；10 只报告自己的分类/符号/原因；不静默吞异常/错误；不把未实现伪装成功；不把启动失败伪装成 guest 退出。

### 6.5 重点 API 观测矩阵（补充 §6.2）

| 面 | 关注点 | 证据/观察 | 两端 |
|---|---|---|---|
| 启动/装载 | 310 导入全部有状态；`LoadLibrary`/`GetProcAddress` 名字/句柄；DllMain 反向；FLS 解析 | 启动 readout、trap 报告、模块表 | 两端 |
| 文件/路径 | guest 根/存档/临时/版本资源；CP932；路径大小写；错误码 | 读写探针、资源/版本值、存档读回（guest 结果） | 两端 |
| 窗口/消息 | WndProc 线程/消息顺序、WM_CREATE/DESTROY、PostQuit、跨线程 Send、菜单命令 | 消息 trace（opt-in）、WndProc 计数、无头输入脚本 | 两端（无头/窗口） |
| GDI/字体 | 字体枚举来源/文本度量/glyph/DC 到表面 | 字体探针、画面/读回（非逐像素 oracle） | 两端 |
| D3D9/D3DX | vtable 槽覆盖/未实现 trap、caps/profile、矩阵值、present | 设备探针、trap 报告、画面 | 两端各自 GPU |
| DSound | 缓冲/游标/通知/feeder 真线程/音频线程隔离 | 事件/游标探针、feeder 线程计数、无音频设备 NullSink | 两端 |
| WinMM | timer 回调 ctx/栈/周期/同步 kill、timeGetTime、MCI/mixer/joy 文档失败 | timer 探针、回调计数/线程 | 两端 |
| DShow | SyncRead/Length、guest renderer Receive 线程、clock signal、event；无 Request/async pin | 帧/样本计数、回调线程、事件探针、trap 报告 | 两端 |
| COM/AGERC | QI/refcount/trap 槽、guest COM 调用、AGERC 导出/反向回调 | COM probe、模块/导出探针、AGERC 路径 | 两端 |
| 线程/TLS/FLS | 真线程、每线程 TLS/FLS/LastError、WinMM/FLS 回调、无共享 PTD（05） | 线程探针、TLS/FLS/回调计数、`currentThreadCtx` | 两端 |
| 不支持项 | MF/ConcRT/计时器队列/UMS/DShow async/WMV-MP4 触发即 trap | trap 报告、已知路径 gate | 两端 |

### 6.6 需要两端/真实验证的事项

- 02/03/12 的 host wrapper 在 win x64（MSVC/clang-cl）与 macOS arm64（Apple Clang）的编译/异常展开/calling convention（尤其是回调帧、`noexcept`/catch 边界、`GuestAbi`/guest `g32 arg_area` 的 typed/invoker 路径）；
- **`wsprintfA` host-varargs**：两端 68 点（61 direct+7 IAT）T1 直接调用；guest 4B 槽→host `u32` vararg（64-bit/double 两槽）；host `va_list` 读取、无 guest `arg_area`/per-arity wrapper；32 位槽/64 位/双精度/指针/字符串格式用例；**当前全折叠、无调用外 IAT 读/取址 → 无 `wsprintfA_fn32`/无 IAT 写/无表项**；`ShimCatalog` 保留 host-varargs 契约，未来按需物化；无 T4（A7/A24/A33/IAT 最终口径）；
- 同线程 guest 异常穿过 shim 帧（完整集）与 Stage 0 终止（A25）；WinMM 异线程边界；线程入口；FLS 回调；A1/A2 搜索/记录归属；
- `CreateThread` 的 05 prepare→10 handle→05 start/回滚、`MsgWaitForMultipleObjects`/`MessagePort`/`ThreadWait` 唤醒/死锁（A16）；跨线程 `SendMessage`；主线程/窗口设施主线程亲和；
- 句柄 `HandleRef acquire/release` 的 close/use 并发、`Other`+`ObjectKind`、模块句柄非 handle 表（A8）；04/05/10 的锁序；
- DSound feeder 真线程/事件/音频线程（真设备+NullSink）；WinMM timer 同步 kill/重入；DShow clock 真 signal/同步 read/renderer pump（A1/A16 相关）；
- D3D9/D3DX 在不同宿主 GPU/驱动（Windows）× Metal（macOS）下的差异；固定字体集/文本；GDI 表面；
- 文件 I/O 共享/大小写/时间/CP932 路径；注册表/壳/版本/IME；
- 64 位句柄/函数值/EBP/栈取址；trap 诊断；profile 各值的实际引擎路径（OS 版本/FLS/touch/DWM）；**默认 `fls_exports=Present`** 与显式 `AbsentXp` 变体（A10）；
- 动态/未知导出、AGERC `ModuleScope`（in-scope 03 body / shim-only 01/10 回答）、`EncodePointer` 数据/函数边界（A27/A29）；
- 退出码 0/2/3/4 与 guest code 的重码区分（A28）；启动/pin/profile/catalog/scope 失败=2；guest 未实现 API/trap=3；host 内部=4；
- 已知路径在两端实际跑到哪些 shim（动态 map）、是否命中不支持项；存档/页面交互（用私有 appdata）。

---

## 7. 复用评估（`apps/emulator-lift` 等现有代码）

> 原则 D10/README §3.7：可参考/复用/复制旧 shim，但**旧实现不是需求**；每条复用按新方案重新论证。旧代码的最大问题不是“调用了系统组件”，
> 而是**旧执行模型**（stub page/dispatcher、guest 栈读参、`GuestToken`/单令牌、`GuestCallStack` 续延、共享 TLS/PTD、伪线程、
> fake handle、host 线程回调 guest）与旧产品 de-scope（大量 stub/no-op）**不能继承**。

### 7.1 逐类候选表

| 旧代码（路径/符号） | 复用/复制/重写 | 说明 / 必须改造点 |
|---|---|---|
| `src/core/shims.{h,cpp}`：`ShimDef/ShimRegistry/ShimCall/Conv/ShimOutcome/take_control`、stub page、bind/addRuntime | **重写框架；仅借“按符号登记 + 唯一 guest 值”的数据思想** | 新框架是 build catalog + 02 函数表 + 真正 host ABI；去掉 dispatcher、guest 栈参数、`Conv` 三值、`take_control`、`ShimOutcome`、GuestToken、stub 执行、`addRuntime` 桩。`ShimDef` 字段/名字不能照搬 |
| `src/win32-shim/kernel32_error_tls.cpp` | **部分复制（TLS/错误状态语义/常量）** | TLS/FLS 值/回调改 05 真源；FlsAlloc 回调不再丢弃；LastError 在 05 ctx；无进程级共享数组（旧 main/feeder 共享） |
| `src/win32-shim/kernel32_file.cpp` + `kernel32_file.h` | **语义/路径逻辑可复制；接口/句柄/线程重写** | VFS/路径/共享/编码/错误码逻辑可作素材；但旧句柄表/`X86`/guest token/宿主 `_WIN32` 分支要拆成 platform facility；宿主绝对路径/行为不泄漏；共享/大小写/时间按新 profile |
| `src/win32-shim/kernel32_mem.cpp` | **重写接口；分配策略交 04** | 旧直接 heap/VirtualAlloc 模拟与 `HeapSet` 不同；新 10 只做 flags/handle/错误，内存由 04；`Global/Local` 的 handle/锁语义重写 |
| `src/win32-shim/kernel32_sync.cpp` | **重写** | 旧基于 `X86`/GuestToken 的伪线程/事件/等待（含 `sub_4D5710` 地址特判、alarm）不继承；真线程、04 句柄、05 线程 handle、消息等待需新实现；临界区 guest 结构侧表重做 |
| `src/win32-shim/kernel32_process.cpp`、`kernel32_bootstrap.cpp`、`dynamic_exports.cpp` | **模块/启动外壳改由 01；动态 absent 表可作数据再生成** | fake module handle/FreeLibrary 恒 TRUE/系统模块仅“存在”回答/旧 AbsentExports 列表不继承；profile 导出面/FLS/版本重定；`GetProcAddress` 真源改 01+catalog；不读旧“4+17” |
| `src/win32-shim/kernel32_time.cpp`、`win32-obj/winmm_timers.*`、`win32-obj/winmm_context.*` | **timer service 调度逻辑可复制；GuestContext/续延/异常模型重写** | `WinmmTimerService` 的表/锁/同步 kill 逻辑可参考；`WinmmContext` 的第二 X86/TEB/栈/`Seh`/GuestCallStack 不继承，改 05 WinMM ctx/runner；`timeSetEvent` shim 只做 API/ID/参数/锁；无宿主 WinMM；`WaitForMultipleObjects` 不合成超时 |
| `src/win32-shim/kernel32_string.cpp`、`core/cp932.*`、`core/host_encoding.*`、`host_encoding.h` | **格式化/编码实现可复制，接口重做** | `wsprintfA` 改 host C++ 变参 + 11 `FormatService`（host 槽/`va_list` 输入）；代码页表可复制；不调宿主代码页；旧 guest 栈读参/旧 4096 护栏不继承；`_sprintf_s` 归 11 |
| `src/win32-shim/kernel32_version.cpp`、`core/pe_resource.*`、`vfs.*` | **PE 资源/版本解析、VFS 纯逻辑可复制** | 从 guest PE/文件读，不调宿主 version/shell；路径/错误码/profile 对齐；句柄/编码接口重写 |
| `src/win32-shim/user32_window.cpp`、`user32_input.cpp`、`user32_menu.cpp`、`user32_resource.cpp`、`win32-obj/host_window.*` | **窗口/消息/输入模型可复制；回调/线程/菜单语义重写** | 旧 GuestCallStack/续延/`startWndProc`/`callGuestSync`/`shimFsm`/SEH 哨兵不继承；新为 host ABI typed callback + 线程规则；菜单/对话框旧是 no-op（不可复用行为）；输入/光标 guest 值改 InputService；窗口 owner 线程/跨线程 Send/消息等待重做；资源解析可复制 |
| `src/win32-shim/gdi32_*.cpp`、`host/font.*`、`core/region.*` | **对象/字体/文本/region 逻辑可复制；句柄/DC/表面/字体集重做** | FreeType 栅格/文本度量算法可复用；字体枚举/字体来源改为固定 guest 字体集（不枚举宿主）；GDI 对象表并入 04 handle；DC 到表面/呈现服务；不调宿主 GDI；线程/锁重做 |
| `src/win32-shim/ddraw.cpp`、`win32-obj/ddraw_surface.*`、`win32-shim/gdi32_*` 的表面部分 | **表面/像素/绘制逻辑可复制；COM/对象/回调/线程重写** | 自实现 DirectDraw、非宿主；surface 内存/锁/Blit/Flip 可复用；COM 派发改新对象模型/typed ABI；`EnumDisplayModes` 回调改同线程 typed；不继承旧 GuestCall栈/状态机 |
| `src/win32-shim/ddsound` 相关：`dsound.cpp` + `host/audio.*` | **DSound 对象/缓冲/事件模型部分可复制；音频/线程/语义重做** | 旧 silent 口径不是需求；`DirectSoundCreate` 动态导出/COM 对象可复用；必须真实现 Lock/Unlock/Play/游标/通知事件、guest feeder 真线程、host 音频线程只读 shadow/发事件（旧 AudioEngine 从音频线程调 guest fill 不可继承）；NullSink/真设备合同 |
| `src/win32-shim/winmm_audio.cpp` | **RIFF/mmio 解析可复制；其余重写** | 旧 MCI/mixer/joystick no-op 不是需求；MCI/mixer/joy 给文档失败/实现/trap；mmio 经 VFS/句柄重做；无宿主 MCI/mixer/joy |
| `src/win32-shim/d3d9.cpp`、`d3dx9*.cpp`、`win32-obj/d3d9.*`、`d3d9_gpu.cpp`、`d3d9_pipeline.*`、`d3dx9_*.cpp`、`render`/`present` 相关 | **图形算法/状态/管线/着色器/呈现代码可复制；shim/COM/对象/ABI/线程/合同重写** | 自实现 D3D9/D3DX/pipeline（旧代码是素材，非需求）；新接口描述/typed COM/未实现槽 trap/04 内存/09 FP/平台 GPU；cap/profile 改数据；呈现窗口与服务解耦；旧 GuestToken/旧对象/旧“2D/3D 两套”假设不继承；不调宿主 D3D9 |
| `src/win32-shim/dshow/quartz_video.cpp`、`win32-obj/dshow/*`、`host/video/*` | **图/解码/对象协议可复制；宿主执行模型/线程/时钟/异常重写** | 自实现 DShow/decoder（不是宿主）；MPEG 解码/样本/接口槽可复用；旧 GuestCallStack 单链/GuestToken/事件合成/`WaitForMultipleObjects` 特判/伪线程不继承；新：sync read、真时钟 signal、guest 线程 pump、不调 Request、不建 async pin 线程、guest 对象 vtable via 02；host-only 解码线程不调 guest |
| `src/win32-shim/advapi32_registry.cpp`、`shell32.cpp`、`shlwapi.cpp`、`imagehlp.cpp`、`imm32` 部分 | **重写（语义简单可复制片段）** | 旧注册表/壳/menu 等 no-op 不可复用行为；新 guest registry/VFS/profile；`SHGetFolderPath` 从 VFS；`PathRemoveFileSpec`/`MakeSureDirectoryPathExists` 纯逻辑可复制；IME 按 profile/文档；不调宿主 |
| `src/win32-shim/kernel32_agerc.cpp` | **不要继承 4+17 stub 模型；导出解析/PE 逻辑可作素材** | AGERC 是真实模块（01）；10 的 GetProcAddress 不维护白名单；覆盖机制显式；AGERC 的跨模块/菜单/对话框归 AGERC 研究；旧 `_GetInstance`=base、`_ShowDialog` 系统框等 de-scope 不作需求 |
| `src/core/com.{h,cpp}` | **概念可参考；重写** | 对象/vtable/guest EA/refcount/代际的思想可借；新 COM 对象/typed methods/com-view/guest 对象调用/线程安全/无宿指针；旧 `comTrampoline`/stub EA/`obj+4` refcount/`ComRegistry` mutex 在 GuestToken 下的假设不继承 |
| `src/core/handles.{h,cpp}` | **概念可参考；表本体重写（04 所有）** | 旧值 0x100/步进/无代际/无安全 acquire/无等待/无跨线程销毁不继承；新 04 handle table + 10 对象；旧按 kind/name 查找逻辑可借；旧“invalid handle abort”改文档失败 |
| `src/core/guest_call.*`、`guest_token.*`、`shim_fast.h`、`aot/*`、`gen/*` | **不继承/不用于新 shim** | GuestCallStack 续延/哨兵/`take_control`、GuestToken 全局令牌、stub page/dispatcher、入口派发表/`%st`/canonical/BAIL/HANDOFF 全部不属于新模型（方案 §2） |
| `src/host/audio.*`、`present*`、`font.*`、`host_cursor.*`、`message_box.*`、`video/*`、`window_scale.*`、`clipboard.*` | **host facility 可复用/复制，但需解耦** | 音频/窗口/呈现/字体/视频解码/光标设施作为 platform facility 可复用；旧音频线程调 guest fill、GuestToken、guest 共享 TLS/PTD、host 时间/DPI/字体枚举/光标值泄漏必须移除；NullSink/headless 设施可新加；host MessageBox 若用只作呈现，返回语义由自实现 |
| `src/win32-obj/input*`、`control_ws.*`、`control_*` | **输入/控件脚本/控制通道部分可复用** | 输入设备/脚本/控件 WS 是宿主/测试/UI 设施；不是 guest 语义；与新 InputService/脚本输入/无头验证整合；旧 GuestToken/共享 ctx 不继承；控制通道是否属产品范围由 12 定 |
| 旧测试/CTest（`shims-core`、`winmm-*`、`audio-*`、`shims*-` 等） | **参考意图，不作为需求/不照搬** | 旧测试断言旧模型（stub EA、GuestToken、silent audio、FlsAlloc 丢弃、fake handle）；新测试按 §6 重写；不把旧测试计数/全绿当目标（仓规 §18） |
| `docs/03-emulator/*`（shim/媒体/图形/音频协议文档） | **作为语义/素材/反例；不是需求** | 旧协议文档的观察（如 `SyncRead` 不等线程、`sub_4D5710` 合成）帮助取证，但新合同按新设计；旧 de-scope（SCOPE）不继承 |

### 7.2 明确不继承的旧假设（硬清单）

1. **真实系统组件透传**：旧代码整体不是“透传 DShow/WinMM/D3D9/GDI”，但存在**宿主设施语义泄漏**（文件时间/时区、DPI、宿主字体枚举、宿主光标值、
   宿主音频线程直接 guest、`_WIN32` 分支的回答）。新方案：所有 guest 可见值由 profile/shim 定义；宿主仅 facility（§3.10）。
   `Windows` 上可调宿主 `LoadLibrary(DShow)/CoCreateInstance` 来“省事”**不允许**（D2）。
2. **`Conv` 三值 + shim 读 guest 栈**：新 ABI 是 02 的标准 x86 ABI → canonical host 签名；shim 不读 `[esp+...]`；varargs 用 03/02 物化 `g32 arg_area`（+可选 `u32 slot_count`）。
3. **stub page/dispatcher/`take_control`/`GuestCallStack` 续延/`ShimOutcome`**：新为真正 host 调用 + 函数表；shim 回调不铺 guest 帧/不返回 `eip` 哨兵/不 HANDOFF。
4. **全局 `GuestToken`/GIL/单令牌**：新为真线程；无全局互斥；每对象/服务/线程局部（05 ctx）；不得用旧 `GuestToken::Guard` 保护共享状态。
5. **旧句柄表/值域/无代际/仅单线程**：新 04 handle table + generation + `acquire/release`；无 `0x100` 步进/旧 kind；句柄关闭/等待/并发按新合同；无效句柄文档失败（不是旧全局 abort）。
6. **旧模块 handle/fake handle/FreeLibrary 恒 TRUE/系统模块“存在”回答**：新 01 模块表/句柄；guest 模块真实镜像；系统 shim 模块 handle 窗口；`FreeLibrary` 引用计数；`GetProcAddress` 真源 catalog/01。
7. **共享 TLS/PTD（main+feeder）/FlsAlloc 丢弃/无每线程 teardown**：新 05 每线程 TLS/FLS/PTD；**默认 profile 导出 4 个 Fls* 并真实执行回调**（`_freefls` 释放 PTD）；显式 `AbsentXp` 才 TLS fallback；每条 raw 线程独立 ctx/LastError；无旧共享数组/共享 `Seh`（A10）。
8. **旧 WinMM 第二 `X86`/`GuestCallStack`/共享 Seh/单一伪上下文**：新 05 `GuestThreadCtx` + arena 栈 + 边界；回调在 WinMM ctx 的 arena 栈；服务线程 host-only。
9. **旧音频模型（host 音频线程调 guest fill / 音频 silent / `WaitForMultipleObjects` 地址特判 / `IReferenceClock` 只打日志不 SetEvent）**：新 DSound guest feeder 真线程、shadow/事件；DShow clock 真 signal；不伪造超时/事件。
10. **旧伪线程/只实现 dsound/通用 CreateThread 不跑**：新真线程；`CreateThread` 对 guest 真运行；DSound feeder 真实；WinMM 条件路径按 05；其他线程范围按 D4 不支持（trap）。
11. **旧 silent/no-op 产品 de-scope（MCI/mixer/joystick/registry/menus/message boxes/AGERC 4+17 stubs/MMF 等）**：新不用“返回成功但没做”替代；文档失败/trap/显式实现；AGERC 不默认 stub。
12. **旧 DShow 单链同步驱动/事件合成/伪线程/不使用真实时钟**：新 media pump 在 guest 线程、host-only 解码线程不调 guest、事件真 signal、sync read 合同、无 async pin。
13. **旧图形假设（宿主 GPU/驱动语义、旧两套 D3D/DDraw 实现、旧 caps/格式、旧呈现/窗口耦合）**：新 profile/自实现 pipeline；host GPU 仅设施；不把宿主 D3D9 当语义；D3D9/D3DX 能力子集未实现槽 trap。
14. **旧字体/输入/路径/时间取宿主**：新固定 guest 字体集、InputService、VFS、profile TZ/OS/CPU/显示；不读宿主安装字体/屏幕/键盘/时区/版本。
15. **旧 AOT 机制/状态（`%st`/canonical、入口派发表、组件/root/promote、BAIL/HANDOFF、trampoline、native override、旧解释器）**：新方案 §2 明确不用；10 不依赖。
16. **旧 `EncodePointer`/`DecodePointer` 的“identity/host pointer”**：新必须是 32 位不透明可逆值、不返回宿主地址；**数据（`__ExceptionPtr` 的 `ThrowInfo*`）与函数（`GetProcAddress`）分开，只有函数值进 02 表/可被调用**（A27）。
17. **旧 COM 全局令牌/单线程假设/对象布局/`obj+4` refcount**：新 COM 对象/refcount/view/客体/typed ABI/锁；无 host 指针；不把旧 `ComRegistry` 假设当新前提。
18. **旧 `GetVersionEx` XP/导入 absent 列表（作为行为来源）**：新 profile 数据决定；旧 XP 口径/旧 absent 表只作素材；不因“旧实现没导出触摸/DWM”就默认不支持（profile 需决策）。
19. **旧 `CreateProcessA`/自替换、旧 SCOPE 显式放弃集合**：新 10 按 §3.13 给 trap/文档失败；不继承旧“不做”的具体 EA 特判或名单；是否支持由跨模块/用户裁决。
20. **旧 `Fls*`/TLS 回答与 CRT 选路**：新 profile/FLS 导出面与 05/11 一致（默认 Present + 真实回调；`AbsentXp` 只作显式变体）；不继承旧“导出 Fls* 但丢弃 callback/共享 PTD”的折衷（A10）。
21. **旧 ABI 三值/guest 栈/按值 host 聚合**：新 `GuestAbi`/`HostTypeSpec`/`g32 arg_area`（+可选 `u32 slot_count`）/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；guest varargs/T 无 host `...`/`VarArgSpan`；**host-owned 例外 `wsprintfA` 反而直接是 host C++ `...`（A7/A24）**。
22. **旧 4096 输出护栏/自写 formatter/把 `wsprintfA` 当 11**：新 `wsprintfA` 是 10 的 Win32 API、**必须调用 11 `FormatService`**、1024 字符上限、`%n` 默认拒绝；旧 4096 只是旧实现约束（A24）。
23. **旧句柄/`HandleKind` 扩展/模块句柄当 handle**：新 04 `HandleRef acquire/release`、`Other`+`ObjectKind` 二层、模块句柄不是 handle-table 条目（A8）；旧 `get()` 裸指针/`HandleKind::Module` 不继承。

### 7.3 旧 AOT 是否“用真实 DShow/WinMM”？（回答）

**不是**。旧 AOT 的 DShow 是自家图/解码器（`src/win32-obj/dshow/*`、`src/host/video/*`，MPEG 解码/对象协议），WinMM timer 是自家 `WinmmTimerService`，
DSound 是自家 COM/缓冲层（曾为 silent），D3D9/D3DX 是自家 pipeline，GDI 字体用 FreeType，窗口/音频/呈现用 SDL3。它**没有**把系统 DShow/WinMM/D3D9/GDI
当 guest 语义来源；旧代码甚至有“不要拿宿主指针/宿主模块”的注释。**因此不能写“旧 AOT 依赖真实系统组件所以必须重写”；真正必须重写的是执行模型/线程/句柄/回调/异常/
产品 de-scope**。仍要清除的是旧代码里**宿主设施语义泄漏**（时间/时区/DPI/字体/光标/host audio 线程调 guest 等）和旧 `_WIN32` 分支对 guest 可见值的影响；
不能因为旧实现已经“自己的”就默认其语义正确/可继承（D10）。

### 7.4 必须重写（不是改造）的部分

- 整个 shim 框架/注册/ABI 参数/调用（core/shims、guest_call、guest_token、aot 派发）。
- 句柄/对象/COM 对象模型（新 04/本模块）。
- 线程/同步/等待/消息与 guest 上下文（新 05 + 消息服务）。
- 音频交接（DSound/WinMM）与媒体线程模型（旧 host 线程/单链不成立）。
- 异常边界与 guest 回调（旧 `GuestCallStack`/SEH 哨兵/take_control 不成立）。
- 用户可见的 no-op/stub 语义（旧产品 de-scope 不能作实现）。
- 两端平台适配层（facility/语义分离）。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 未决 / 需裁决

| # | 未决项 | 选项/影响 | 本文建议/说明 |
|---|---|---|---|
| U1 | `GuestEnvProfile` 非启动字段的 OS/导出面（XP/Win7/10；touch/DWM/joystick/audio 设备） | **FLS 已由 A10 固定默认 Present**（4 个 Fls* 导出/真实回调）；OS 版本仍影响 `GetVersionEx`/touch/gesture/dwmapi/comctl32 `_TrackMouseEvent` 等存在面与引擎分支：XP 可少 API 但走旧回退；Win7+ 需要实现“无硬件/关闭合成”语义并可能触发新分支 | profile 是数据；**OS 版本/能力面默认仍由用户/01 裁决**。推荐先做 A/B 已知路径实验（§8.3 E1）；不要因旧实现少做就选 XP；也不要在未验证时静默选 Win7。两端一致 + catalog 按 profile 生成 |
| U2 | FLS 导出面与 CRT 选路（**已关闭，A10**） | **默认 `fls_exports=Present`：4 个 Fls* 导出并真实实现**（05 值/回调、11 `_freefls`、01 启动答案、12 pin）；**XP/缺 FLS 仅作显式 `AbsentXp` 变体**（TLS fallback/`_freefls` 不执行/PTD 释放差异） | 10 catalog 按 profile 回答；不再作为默认二选一；`AbsentXp` 的支持/验证矩阵由 11/05/12 登记 |
| U3 | DShow 正常 movie 的 guest pump 点/音频范围 | 需覆盖主循环媒体调用；若覆盖不足，影片不推进或 UI 卡；影片音频走 host 解码还是 guest audio renderer | 先做 sync read/视频/guest renderer pump；音频 slice 另定；pump 点全部为 guest 线程（§3.11g） |
| U4 | D3D9/D3DX 首版能力子集 | 只实现 guest 正常路径用到的接口/格式/effect；未实现槽 trap；完整 D3D9 很大 | 以已知路径/接口/槽覆盖门驱动；不把旧实现能力当需求；游戏无法运行的路径要先有 trap 报告 |
| U5 | 图形/字体的“模拟等价”标准 | 不设 oracle；宿主 GPU/字体差异是否可接受/如何记录 | 不做逐像素/与真机等价；记录差异/已知路径；09 的 FP 模型 + profile 固定 caps |
| U6 | COM apartment/线程模型 | agile/无 marshaling；是否要支持 STA 窗口消息泵代理 | 首版 agile + 直接调用；若引擎依赖 STA 代理/消息泵，再设计（风险）；文档化 |
| U7 | `Command_Exit_Exception` Stage 0（06 的 S0-6） | 特判正常退出 vs 接受退出即 abort | 06 决定；10 的 `GetMessage`/`ExitProcess` 语义不替它定；Stage 0 验证路径若含退出需先裁决 |
| U8 | WMV/MP4/ConcRT 的提前门控 | 在 ctor 之前挡 vs 首次 API/线程 trap | 需要 01/03/05/10 共同决策（§3.13/§4.4）；不得按 EA 写特判 |
| U9 | 电影音频/DSound 与 DShow 音频路径关系 | DShow 音频是否经 guest audio renderer（同线程 pump）或 host sink；DSound 与 DShow 的混音/时钟 | 首版先视频/明确；不静默假声音 |
| U10 | 菜单/对话框/MessageBox/AGERC UI 的实现 | 自实现 UI vs 仅逻辑；AGERC 对话框是否第一阶段 | 10 的 User32 合同必须文档化；AGERC D13 独立；未实现 trap 不 no-op |
| U11 | 未知动态名/absent 列表/profile 导出面策略 | 文档失败+诊断 vs strict abort；哪些名字 absent | 默认文档失败+响诊断+strict；profile 的 absent 表要数据化（不继承旧表）；两条数据驱动名需要 run-time 发现 |
| U12 | 旧代码复用方式 | 复制文件/改接口 vs 重写 | 逐类按 §7.1；"复制后改造"必须去掉旧执行模型/GuestToken/共享状态；接口/wrapper/对象/线程重写 |
| U13 | 主线程/窗口设施/音频设施的平台线程模型 | 主线程 guest + host 主线程；非主线程 guest 窗口；SDL3/原生 | 需 12/平台实现验证主线程亲和；逻辑窗口与 host 窗口分离（§3.10/§3.11b） |
| U14 | 实现目录/命名/构建 | 新 `apps/` 目录、命名空间、语言（C++/CMake） | 12/用户决定；本文只用 `Shim*`/`Guest*` 概念名 |
| U15 | 视频/图形/音频第三方依赖（MPEG 解码器等）的复用与许可 | 旧自家 decoder 可复用；是否需要新库 | 10/12 共同决定；素材从旧仓复制需遵守仓规/许可/构建 |

### 8.2 风险表（按影响）

| # | 风险 | 影响 | 缓解/对策 |
|---|---|---|---|
| R1 | **旧 shim 大量假设单线程/GuestToken**：直接复制会留下无锁全局状态/共享 TLS/PTD | 真线程下数据竞争/死锁/随机崩溃；难以定位 | 框架/对象/线程按 §3.8 重写；复制逻辑逐条审计锁/共享状态；在 main+feeder+WinMM 三线程下做压力/TSan（若可用）；不把旧测试当保护 |
| R2 | **shim host ABI 与 02 不匹配**（sret/varargs/64 位/ST0/回调/thiscall/fastcall） | 运行时错参/栈/返回错误，或只能工作于直接调用 | 02 给 canonical host 类型；10 的实现按 ABI 生成/审查；针对每种 ABI 做合同探针；直接/间接双路径测试；x86 vs 两端 host ABI 差异由 02/12 验证 |
| R3 | **guest 异常穿过 shim / host 异常进 guest** | guest catch 吞 host 错误或反向；unwind 崩溃 | wrapper 边界隔离（不 catch guest/不 noexcept）；回调帧可展开；06/07/12 联调；Stage0/full 两档探针；不要 `catch(...)` |
| R4 | **回调线程/消息泵**：host 线程直接调 guest 或 WndProc 跑错线程 | 数据竞争、栈/TEB 错误、UI 异常 | 规则强制：host-only 不进 guest；消息队列/WndProc 拥有线程；跨线程 Send 队列；05 ctx/栈；探针验证线程 ID/TEB |
| R5 | **DSound/WinMM 真线程语义**：feeder/定时器/音频线程/同步 kill/事件 | 音频不动/死锁/与主线程竞争 | guest feeder 真线程 + shadow；host 音频线程只发事件；WinMM 05 runner；per-object 锁；NullSink/真设备两端测试；不沿用旧合成 |
| R6 | **DShow 无 async pin/只 sync read 与参考环境差异** | 某些影片/解码器可能依赖 Request/WaitForNext/异步线程；正常 MPG 可能仍能播，但若 guest source SyncRead 依赖某线程会失败 | 以 `SyncRead/Length` 合同实现；D4 明确不支持异步 pin；记录偏差；若要图语义另立设计；已知路径验证；media pump 点充分性实验 |
| R7 | **DShow pump/回调模型**：guest renderer Receive 需要及时调用而 host 解码线程不得调 guest | 画面不推进/卡/时序错误 | host-only 解码到 host buffer；guest 线程 media API 入口 pump；主循环调用点覆盖（F2）；不通过消息泵偷偷调；实验验证 |
| R8 | **图形/字体/文本/音频的平台差异与宿主依赖** | 两端行为不一致/画面差异；字体枚举/度量泄露宿主 | 固定 profile/字体集/显示 caps；host facility 抽象；两端测试；不把宿主 GPU/字体/屏幕当语义；差异登记 |
| R9 | **profile/OS 版本选择错误**：引擎分支（FLS/touch/DWM/版本）与预期不符 | 走错分支/缺 API trap/隐藏功能 | profile 数据化；对候选 profile 做已知路径 A/B；优先用户裁决；构建 readout/覆盖门；不写死旧 XP |
| R10 | **资源/版本/路径/注册表**：调用宿主 version/shell/registry/路径 | 宿主差异泄漏/归档/版本错误/跨平台失败 | 自有 VFS/PE 资源/注册表；不读宿主；错误码/编码/大小写测试；AGERC 版本与磁盘 pin 一致 |
| R11 | **句柄/对象并发/生命周期**：close/use、对象 finalize、host 服务持有引用 | UAF/泄漏/死锁/误销毁 | 04 handle acquire/release；对象引用/锁外销毁；host 服务引用；不持锁回调；多线程测试；04 接口需确认 |
| R12 | **COM 对象/vtable/guest 对象 ABI**：槽顺序/this 调整/ABI 变体/对象布局 | 调用错方法/错参数/崩溃 | 按 SDK 接口表；接口描述构建期校验；guest/ host 对象分清；typed ABI；不把 host 指针/布局暴露；DShow/D3D9 关键接口探针 |
| R13 | **动态导出/未知名/absent 策略**：返回失败改变分支 vs trap 阻断可选路径 | UI/功能路径偏差或崩溃 | 三态区分（target present/absent/unknown）；strict 诊断；profile 数据；已知路径 trap 报告；新增 API 走 catalog |
| R14 | **不支持的 MF/ConcRT 在 MFSession ctor 前**：提前起线程/不支持 API | 不能在不支持范围内干净终止/产生线程 | 需要提前门（01/03/05/10）；至少首次不支持 API/线程行为响亮；不静默；验证 WMV/MP4 资产（若提供） |
| R15 | **平台主线程/窗口设施**：guest 主线程与平台 UI 线程冲突 | 无窗口/死锁/Cocoa 异常 | 12/启动保证 guest 主线程 = 进程主线程；逻辑窗口与 host 窗口解耦；macOS 实验；headless |
| R16 | **旧代码复用引入旧 bug/旧 de-scope**：从旧实现直接搬 no-op/silent/兼容层 | 新方案静默偏差/测试假绿 | D10 逐条重新论证；§7.2 清单；不继承旧测试/旧 SCOPE；代码审查/契约探针 |
| R17 | **验收不可判**：无 oracle、真游戏细节多 | 不知道“跑通”是否等于正确 | 合同探针 + 已知存档路径 + 两端 + trap/unsupported 报告；不追求 bit-identical；需求/缺陷记录显式偏差；不把“全绿”当正确性证明（仓规 §18） |
| R18 | **性能/锁/拷贝**：host wrapper 边界、DSound shadow、GPU 拷贝、每对象锁 | 帧率/音频 underrun；但无性能判据 | 默认无周期性输出；先正确后性能；热点（D3D9/DDraw/GDI/音频）按 profiling 优化；不因性能改 guest 语义（仓规 §9） |
| R19 | **AGERC/菜单/对话框/类型库范围巨大** | 无法在首期完成；但正常路径强制 LoadLibrary AGERC | 01 装载/导出/反向回调先通；AGERC 内部路径按实际调用逐步实现/trap；D13 独立研究；不默认 stub |
| R20 | **主线程/等待/消息/跨线程 Send 死锁** | 游戏挂起 | 消息等待与同步等待设计/实验；不在等待持锁；超时/关闭安全；跨线程 Send 只在目标 guest 线程泵时处理；文档化 Windows 同语义死锁风险 |
| R21 | **跨模块接口漂移**：02 `GuestAbi`/`HostTypeSpec`/invoker、04 `HandleRef`/`Other`、05 `ThreadPrepareRequest`/`ThreadWait`/`MessagePort`、**02/03/12 的 host-varargs 入口/T4 批准**和 12 生成物尚未完全冻结（07 终止入口、11 `FormatService` 已冻结） | 实现时重命名/缺字段，或 host-varargs/T4 规则不同步 | 以 A7/A8/A16/A24/A27/A28/A33 为准；本文 §4.4 集中待确认；12 生成 headers 并做类型一致性/构建门；禁止在 10 私造平行结构 |
| R23 | **`wsprintfA` host-varargs / `FormatService` host 槽/`%n`/1024 的 10↔11↔12 联调风险**（机制已定，host 槽字段名/实现仍在 11/10/12） | host 槽/`va_list` 字段或 `wsprintfA`/`_sprintf_s` 语义/边界不一致；10 误走 guest `arg_area`/自写 formatter | 按 A7/A24：`wsprintfA` host C++ 变参、68 点 T1；11 `FormatService::format_a` 接受 host 槽/`va_list`；10 只做 API wrapper；12 联调 `wsprintfA`/`_sprintf_s` 差异用例；不自写 fallback formatter |

### 8.3 实验（两端各做；不设 oracle）

1. **profile A/B**：在已知存档路径上分别试 profile 的 OS/touch/DWM/joystick/audio 设备字段，记录 guest 实际分支（`GetVersionEx`/`GetProcAddress`/GetSystemMetrics 等调用/trap 报告）；
   选择能跑通已知路径且不改变目标自然行为的 profile；两端一致。**FLS 已固定默认 Present（A10）**，不在 A/B 里改；`AbsentXp` 仅验证显式变体。**不**用旧 XP 口径当默认结论。
2. **ABI 两端（A7/A16）**：用 02/03 生成的最小 shim 调用/调用回 guest（stdcall/cdecl/varargs（`g32 arg_area`+可选 `u32 slot_count`）/64 位返回/ST0/EDX:EAX/sret/byval/COM this）在 win x64 与 mac arm64 编译运行；
   验证 shim host wrapper 的异常展开、`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/typed trampoline 与直接/间接同一目标；无 host 聚合/`...`。
3. **回调/异常/线程（A25/A16/A10）**：同线程 WndProc/Enum/COM 回调抛 guest C++ 异常（完整集）与 Stage 0 终止；WinMM TimeProc 在 05 ctx/栈（含重入/同步 kill）；线程入口/FLS 回调；
   `CreateThread` 05 prepare→10 handle→05 start/回滚与失败注入；host-only 线程不得调 guest（检测/负控）；两侧 host exception 的隔离；默认 FLS Present 的 `_freefls`/PTD 释放与 `AbsentXp` 变体。
4. **消息/窗口线程（A16）**：主线程/非主线程窗口、跨线程 Post/Send、`MsgWaitForMultipleObjects`（10 `MessagePort`+05 `ThreadWait`）与等待、`PostQuitMessage`/`GetMessage` 0、无头脚本输入；
   验证 WndProc 线程 ID/TEB；平台主线程亲和；跨线程 Send 同步队列/死锁边界。
5. **DSound**：guest feeder 真线程（`CreateThread` 0x4B5AA0）等待/通知/游标/写 PCM；host 音频线程只发事件/读 shadow；真实设备 vs NullSink；多缓冲；关闭/重开；
   `TIME_KILL_SYNCHRONOUS` 类似语义/停止；两端。
6. **WinMM**：timeSetEvent 回调在 05 WinMM ctx；周期/one-shot/同步 kill/回调内 kill/重入；timeGetTime/设备能力；无设备/joystick 文档失败。
7. **DShow**：同步 `Length/SyncRead`、guest renderer `Receive` 同线程 pump、`IReferenceClock::AdviseTime` 真 SetEvent、`WaitForCompletion/GetEvent`；
   确认不调用 `Request`/不创建 0x40261A 线程；guest source SyncRead 是否有内部等待（按 `movie-dshow-protocol` §6-1 重测）。
8. **图形/字体**：固定 guest 字体集/`AddFontMemResourceEx`/枚举回调；D3D9 caps/设备/纹理/effect/矩阵/呈现；宿主 GPU 与 Metal 的差异/失败处理；
   profile 显示模式；GDI DC 到 DDraw 表面/`TextOut`。
9. **句柄/对象并发（A8）**：`HandleRef acquire/release`、close/use、等待/关闭、DuplicateHandle、无效句柄文档失败、`Other`+`ObjectKind`、模块句柄不是 handle 表；COM refcount/QI、guest 对象 vtable/this 调整；多线程 stress。
10. **文件/编码/profile**：CP932/路径/共享/时间/版本资源/AGERC 版本；两端 VFS；注册表/壳/临时/存档（私有 appdata）。
11. **trap/未知/退出码（A28/A29）**：静态未实现调用 trap（exit 3）；动态已知未实现返回 trap 且调用中止；未知名 127/126 + 诊断；strict 模式；profile 的 absent API；启动/pin/profile/catalog/scope 错=exit 2；host 内部=exit 4；AGERC `ModuleScope` 的 in-scope/shim-only 回答（21 导出非默认 stub）。
12. **格式化/Encode（A7/A24/A27）**：`wsprintfA` host C++ 变参 + 11 `FormatService`（host 槽/`va_list`）、68 点 T1、1024 字符上限、`%n` 默认拒绝、无 guest `arg_area`；`_sprintf_s`/`_printf` 固定 T（guest CRT；不走 FormatService/host varargs）；`EncodePointer`/`DecodePointer` 函数值进 02 表、`__ExceptionPtr` 数据不进/不被调用；两端。
13. **旧代码迁移**：抽取旧实现中纯逻辑（文本/字体/解码/矩阵/管线/路径/资源）测试其在新接口下的行为；不把旧测试/旧 silent/旧 4096 行为当验收。

### 8.4 工作量切片（`[估]`，10 自身增量；不含 01–09/11/12 的实现；单工程师；含实现+自测；低置信度，不是承诺）

> 估算按“旧代码可复制/改造的量级”给范围，**不是**把旧文件原样搬来即可；框架/线程/异常/对象/COM/ABI/平台适配是新工作。
> 与别的模块不重复相加：01/02/03/04/05/06/07/08/09/11/12 的成本不在下表；host 子系统（图形/媒体/字体/音频）的**算法/管线**成本包含在对应切片，
> 但平台设备/窗口/呈现的 infrastructure 可能由 12/平台实现共同承担，需在集成时再对账。

| 切片 | 内容 | 依赖 | `[估]` 人日 |
|---|---|---|---:|
| W0 设计/契约 | A7/A8/A10/A16/A24/A27/A28/A29/A33/A35 的接口冻结：`GuestAbi`/`HostTypeSpec`/guest `arg_area` + **`wsprintfA` host-varargs 例外**（host 槽/`va_list`、`HostVarargsEntry` 契约、68 点全折叠/T1、当前无 `wsprintfA_fn32`/无 IAT 写/无表项、无 T4）、`HandleRef`/`Other`、FLS profile、`ThreadPrepareRequest`/`MessagePort`/`ThreadWait`、`FormatService`、Encode 边界、退出码、`ModuleScope`；构建 catalog schema（guest varargs 622 / wsprintfA 68 host） | 01/02/03/04/05/06/07/11/12 的设计确认 | 4–8 |
| W1 shim 核心框架 | `ShimCatalog/ShimTable/ShimDecl`（`GuestAbi`/`HostTypeSpec`/`HostFn`/`InvokerFn` 映射）、静态绑定/02 合成值引用、host wrapper 生成接口、`ShimEnv` 服务装配、trap/诊断、LastError/错误域、profile 表（含 `fls_exports` 消费）、回调规格/`GuestCallFrame` 适配、`ModuleScope` 回答 | 02 的 ABI/函数表、04/05 接口、12 生成 | 12–20 |
| W2 句柄/对象/COM 核心 | 对象表/`ShimObject`/`ObjectKind`/04 `HandleRef acquire/release`（`Other` 二层）、COM registry/对象/vtable/接口表/QI/refcount/finalize、guest COM invoker（`GuestCallFrame`/`GuestRetBuf`）、锁纪律 | 04/05、02、06/07 | 12–20 |
| W3 Kernel32 基础 | 模块/进程/环境/命令行/版本/资源/时间/字符串/CP932/错误、内存 API 外壳、文件 VFS/路径/属性/Find/共享/版本、`EncodePointer`（数据/函数边界 A27）、Interlocked/SList、Char/Locale API、`IsProcessorFeaturePresent`（只转发 09） | 01、04、05、11（文本）、06/07（Raise/UEF 外壳）、09（CPU） | 18–30 |
| W4 线程/同步/等待/消息等待 | `CreateThread` API/句柄（05 prepare/start/rollback，A16）、TLS/FLS 外壳（默认 Present）、事件/信号量/互斥/临界区/线程等待、Sleep/Wait、`MsgWait`/`MessagePort`/`ThreadWait` 集成、句柄等待、GetThreadTimes/priority、线程端口 | 05、04、W1/W2 | 12–20 |
| W5 User32 窗口/消息/输入/菜单/对话框/资源 | 逻辑窗口/类/消息队列/线程端口、WndProc 回调、消息 API、输入/光标、菜单/对话框/MessageBox、资源/图标/光标、跨线程 Send/MsgWait、平台窗口/输入设施 | W1/W2/W4、05、06/07、平台设施 | 18–30 |
| W6 GDI/字体/文本/region | GDI 对象/DC/字体/位图/region、文本/度量/glyph/枚举、FreeType/固定字体集、DC 到表面、句柄/锁 | W2、04 表面、11 文本、平台字体设施 | 10–18 |
| W7 DDraw/表面/呈现 | DirectDraw 对象/接口/表面/锁/Blit/Flip/GetDC/显示模式/回调、呈现服务/窗口解耦、profile 显示 | W2、W5/W6、04、平台 GPU/窗口 | 8–14 |
| W8 D3D9/D3DX | D3D9 设备/对象/接口/状态/纹理/surface/effect/呈现；D3DX 数学/网格/纹理加载/effect；自有 pipeline/着色；未实现槽 trap；固定 caps/profile | W2/W6/W7、09 FP、平台 GPU、媒体/资源（01） | 25–45 |
| W9 DSound/WinMM/音频 | DSound 设备/缓冲/Lock/Unlock/Play/游标/通知事件/shadow/guest feeder 真线程/音频 sink（真/Null）；WinMM timer 服务/05 runner/回调、time*、mmio、MCI/mixer/joystick 文档失败/实现；音频失败语义 | W2/W4、05、平台音频设施 | 16–28 |
| W10 DShow/媒体 | 自有 graph/对象/接口、sync read、时钟真 signal、guest renderer pump、事件/等待、decoder/样本/分配器、影片音频（范围待定）、不支持项/trap | W2/W4、05、07、平台音频/解码/资源 | 20–35 |
| W11 COM/OLE/注册表/壳/版本/AGERC 集成/动态 | CoInitialize/CoCreate/CoTaskMem/PropVariant/VARIANT/BSTR/LoadTypeLib 策略、registry store、shell/shlwapi/imagehlp/imm/version 细节、AGERC 调用面（`ModuleScope`/shim-only 21 导出）、动态导出/未知策略/trap 报告 | W1/W2、01/AGERC、11、12 | 10–18 |
| W12 验证/诊断/平台适配/两端 | shim 合同探针（含 `wsprintfA` host-varargs 68 点/64-bit-double 两槽/T1/无 T4、`_sprintf_s`/`_printf` 固定 T（guest varargs 622）、`FormatService` host 槽/`va_list`/1024/`%n`、`HandleRef`、`GuestCallFrame`、FLS Present、A16/MessagePort、exit 2/3/4）、已知路径编排接口、profile 实验、两端平台设施适配/构建、日志/readout、trap/unsupported 报告、文件/音频/窗口/GPU 设施接线 | W1–W11、12、平台 | 12–20 |

**总量级（粗）**：上表合计约 **177–306 人日**（区间宽、低置信）；该范围高度依赖旧代码复用程度与图形/媒体首版能力子集。
**若只做 W0–W4 + 最小 User32/GDI/DDraw/D3D9/DSound/WinMM（正常路径必需）**，仍是大头；**不能**把这个区间与 06/07 的 EH/fault
（72–151）或 09/11 的成本混为一谈；10 的估算是“Win32 shim + 其子系统”，不是全项目。建议先以 W0/W1/W2 探针与旧代码复用实验**校准**，
再按已知路径需要排出 W3–W11 的顺序；不要在未校准前把范围当承诺。**精确排期由父级/用户**（本表只作切片/依赖/量级）。

**建议顺序（按依赖/风险）**：W0 → W1（与 02/04/05/12 对齐探针）→ W2（对象/COM 核心）→ W3 模块/文件/内存/时间/字符串（启动所需）→ W4 线程/同步/TLS/FLS（DSound feeder 所需）→
W5 窗口/消息（启动 UI）→ W6/W7（GDI/DDraw 启动画面）→ W8 D3D9/D3DX（3D 画面）→ W9 DSound/WinMM（音频）→ W10 DShow（影片）→ W11 COM 细节/AGERC；W12 贯穿。
但 **W1/W2 的 ABI/对象/COM 契约必须先在 02/04 就绪**；若 02 未定，先做 W0 的接口冻结和纯逻辑复用准备，不写死第二套 ABI。

### 8.5 完成判据（建议；非验收 oracle）

- 构建覆盖门：所有静态导入/接口槽/回调原型有唯一回答（Implemented/PresentUnimplemented/AbsentInProfile）；无 unknown/重复/无 ABI；两端 profile 一致；**按需物化的 `guest_fn32`/01 IAT/10 catalog 同值；`CallOnlyFolded`/无数据读的槽无值/无 IAT 写/无表项（12 校验 `IatSlotPlan`）**；`ModuleScope`/AGERC 回答正确；默认 FLS Present 四元组齐全；**`wsprintfA` host-varargs 契约保留/68 点 T1、当前无 `wsprintfA_fn32`/无 IAT 写/无表项、未批准 T4=0、host 槽/`va_list` 头生成一致**。
- 运行合同：直接/间接调用同目标；shim 不读 guest 栈；guest varargs/T 用 `GuestAbi`/`arg_area`（无 VarArgSpan）；**guest varargs 622（252+365+5）中 `_sprintf_s`/`_printf` 固定 T、不调用 FormatService/不转 host varargs**；**`wsprintfA` 是 host C++ 变参例外（host 槽/`va_list`、68 点 T1、无 guest `arg_area`/per-arity wrapper/T4）**；回调按线程规则/异常边界（`ShimBoundary` A25）；`HandleRef`/对象/COM 生命周期；`last_error`/TLS/FLS（默认 Present）；文件/编码/profile；`wsprintfA` 强制 11 `FormatService`/1024/`%n`；`EncodePointer` 数据/函数边界；trap/不支持→exit 3、启动错→2、host 内部→4；不定义 fault 类型。
- 关键面探针（§6.2）在两端各自通过；已知路径（§6.3）无未登记 trap 命中；未实现/偏差有显式报告；host 异常不进入 guest、guest 异常不被 shim 吞。
- 代码/构建审查：无 `GuestToken`/旧 dispatcher/stub 参数读取/共享 TLS/PTD/host 线程调 guest；shim 帧可展开；锁纪律；不依赖宿主 Win32 语义回答 guest。
- 文档/读数：所有未决/偏差/实验/未实现项登记；不写状态数字；不用测试/计数当正确性证明；旧实现复用逐项按 §7 论证。

## 9. 复核修订补充（2026-12-17 最新澄清：A7/A24 host-varargs、A33 T4、A35 T 路线）

> 本节记录用户最新澄清/RESOLUTIONS 更新后的补充；与前述章节冲突时以本节与 `RESOLUTIONS.md` 为准。只改设计，不改代码。

### 9.1 `wsprintfA` 是 host-owned varargs 例外（A7/A24）

- **入口签名**：`int lift_shim_wsprintfA(g32 lpOut, g32 lpFmt, ...)`——10 的声明/实现直接是 host C++ 变参函数；不是 `g32 wsprintfA(g32 arg_area)`，不使用 guest `g32 arg_area`/guest `va_list`。
- **可见调用点**：**68 个**（61 direct + 7 经 IAT 间接）；每点静态变参槽数（用户口径“固定 arity”）0–7、分布 **0:16 / 1:31 / 2:17 / 3:2 / 4:1 / 7:1**（`CallSiteAbi.vararg_slots`；`HostVarargsEntry.fixed_arity=2` 是固定前缀、`max_vararg_slots=7`）；**全部静态 direct/IAT = T1**，不请求/不生成 **T4**（无 per-arity wrapper）。
- **生成侧（03/12，最终 IAT 口径）**：每个 guest 4 字节栈槽作为 host `u32` vararg 传入；64-bit/double 值占两个 `u32` 槽；02/03/12 的调用点/头生成按此；**当前 68 点全部折叠、无调用外 IAT 读/取址 → 不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；guest 机器形态 `call [IAT]`/`mov reg,[IAT]; call reg` 由 03 折叠，生成形态是直接 `lift_shim_wsprintfA(...)`，无 IAT load/`lookup_fn32`/invoker。
- **运行期（10）**：shim 用 host `va_list` 读取 `u32` 槽，按格式串重建（64-bit 从两槽拼、double 两槽等）；**不清空/不伪造 guest 栈**；读出的 host 槽交给 11 `FormatService`（输入为 host 槽/`va_list`，不再强制 guest `arg_area`）；10 负责 API 校验、写入 guest 缓冲、NUL/返回、LastError 合同。1024 字符上限、`%n` 默认拒绝保持。
- **函数表/契约**：`ShimCatalog` 保留 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 契约；**当前 68 点全折叠→无 `wsprintfA` FnTableEntry、无 `wsprintfA_fn32`**；仅在**未来**数据读/取址/未知间接按 `IatSlotPlan` 物化时，02 才建 `FnTableEntry`（`is_host_varargs=true`/`FnKind::HostVarargs`，`invoker` 为空，不套固定 `InvokerFn`）。
- **guest varargs（A35/D14）**：6 个 guest 变参函数（3 logging 38 + 3 formatting 214 = 252）+ `_sprintf_s` 365 + `_printf` 5 = **622** 个 guest varargs 调用点；`_sprintf_s`/`_printf` **固定 T**，继续 guest `va_list`/`g32 arg_area`，不调用 FormatService，10 不实现/不转它们的 host varargs；`wsprintfA` 68 个 host varargs 单独计数。
- **相关章节**：§0 G2/G3/G11；§1.3/§1.4；§2.5/§2.8；§3.2/§3.4；§4.1/§4.2/§4.3/§4.4；§5.1；§6.2；§7.1/§7.2；§8.4/§8.5。

### 9.2 T4 审批（A33）在 10 的边界

- T4 不是默认/兜底；只对 02/03/12 的显式批准清单（`site_ea`/`function_ea`/owner/reason/evidence/`abi_id`）生成，默认清单为空；T2/T3 运行期 ABI/tag 不匹配走 **T3**（校验/不匹配 trap）或 T5/trap，**禁止自动降级 T4**；12 对未批准 T4 站点构建期失败。
- 10 不定义 T4 审批类型/清单，也不生成 T4；**68 个 `wsprintfA` 点全部静态 T1**，不属 T4 候选。10 的 `host-varargs` 标记与 T4 无关（固定 ABI 决定，不靠批准清单）。
- 相关章节：§3.2 步骤 11、§4.1/§4.2、§4.4（02/03/12）、§5.1、§8.4。

### 9.3 仍待确认（仅字段名，机制已定）

- 02/03/12 的 `host-varargs` 标记/头生成字段名、`IatSlotPlan` 字段/按需物化 pin 检查字段（机制如 §9.1/§9.4；当前 `wsprintfA` 无值/无槽写/无表项）。
- 10/11/12 的 `CrtFormatRequest` host 槽读取器/`va_list` 字段名（10 从 host varargs 读、以 host 槽提供；11 接受 host 槽/`va_list`）。
- 以上不改变 1024/`%n`、无 guest `arg_area`、无 per-arity wrapper、68 点 T1、无 T4 的合同。

---


### 9.4 IAT 最终口径（2026-12-17）

- **调用点直接展开、IAT 按需物化**：静态 IAT 的 T1 调用点直接生成 host 调用（`call [IAT]`/唯一 `mov reg,[IAT]; call reg` 均折叠为直接 `lift_shim_<symbol>`）；IAT 槽/合成 `guest_fn32`/02 `FnTableEntry` 只在 guest 可见数据读、取址、真正未知间接（或不能折叠的混合用途）时按 `IatSlotPlan` 物化。
- **当前 `wsprintfA` 68 点（61 direct + 7 IAT）全部折叠，且无调用外 IAT 读/取址** → **不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；guest 读 `wsprintfA` 的 IAT 槽/合成值在当前构建不存在。
- **机器形态 vs 生成形态**：guest 机器字节为 `call [IAT]`/`mov reg,[IAT]; call reg`；03 生成形态为直接 host C++ 变参调用 `lift_shim_wsprintfA(...)`，不保留 IAT load/`lookup_fn32`/invoker 链。
- **保留契约**：`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 保留；若未来出现数据读/取址/未知间接，02 按 `IatSlotPlan` 物化并建 host-varargs 表项（不套固定 `InvokerFn`），01 写槽、10 catalog 引用同一值。
- **约束**：68 点/arity 分布是验证读数，不是生成器常量；不得为“省写”牺牲语义，也不得在 fold-only 时多写 IAT 槽/多建表。


### 9.5 A35（D14）`_sprintf_s`/`_printf` 固定 T

- `_sprintf_s`/`_printf` **固定 T**（guest CRT）；调用点 guest `g32 arg_area`/guest `va_list`；**不调用 `FormatService`，10 不实现/不转它们的 host varargs**；路线已定（T）。
- guest varargs：6 个自定义函数 252 点 + `_sprintf_s` 365 + `_printf` 5 = **622**；`wsprintfA` 68 点为 host varargs；总数 690。
- `FormatService`/host 槽/`va_list` 只服务 `wsprintfA` 等 host-owned 入口；`_sprintf_s`/`_printf` 的 1024/`%n`/无 size 等差异仍按各自标准（11）。
- 相关：§1.3/§1.4、§2.5、§3.4、§4.2/§4.3/§4.4、§6.2、§8.5。

### 附：本文关键约束回顾（防漂移）

1. **shim 是 host 函数**：不读 guest 栈/寄存器；ABI/参数/返回由 02 canonical 类型；03 生成调用；05/02 提供回调。
2. **不透传**：Win32/DShow/WinMM/User32/GDI/COM/注册表/字体/时间/显示不得作为 guest 语义来源；仅宿主 facility。
3. **对象/句柄**：04 handle table（含代际/引用）；COM 对象/vtable 在 guest arena；host 只存 host 状态；无 host 指针进 guest。
4. **线程**：真线程；无 GIL/令牌；host-only 不进 guest；WinMM 05 runner；同线程回调不切栈；消息在 owner guest 线程。
5. **异常**：同线程 guest 异常可穿过 shim（完整集）；异步/入口边界终止；host 异常隔离；Stage 0 全终止；不吞、不伪造 guest 栈。
6. **错误**：文档失败 + LastError；目标有但未实现 → trap；目标无/profile absent → 文档失败；未知动态 → 文档失败+响诊断；不 silent no-op。
7. **旧代码**：源素材，不是需求；§7.2 的旧假设不继承；复用必须重新论证。

