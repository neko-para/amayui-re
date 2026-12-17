# 12 · 构建 / 生成管线与验证（设计）

> 模块：`12-build-validation` · 日期：2026-12-17 · 性质：**设计文档**（只读设计；不是实现，不改代码、不构建、不跑测试）。
> 前提：`../2026-12-17-lift-technical-plan.md`（下称“方案”）、`../2026-12-17-lift-verification/`（下称“核实”，先读 `decisions.md` 与 `summary.md`）以及本目录 `01`–`11`。
> 引用约定：`[01 §x]` 等指本目录模块文档；`[cost-eh §9]` 等指核实报告。
> **模块现状（2026-12-17 复核）**：`01`–`12` 均已产出。`08`/`10`/`11` 的当前接口（`RttiModuleManifest`/`ExceptionPtrSiteTable`、`ShimCatalog`/`ShimDecl`、`CrtManifest`/`CrtResolvedTable`）按本目录现行版本接入；本文不再使用过时占位。复核处理/裁决/仍待确认见下方“2026-12-17 复核修订”小节。
> **命名占位**：实现目录名未定（`decisions.md` §D），本文用 `apps/<new-lift>/`；构建期生成器、产品/验证二进制和 CMake 目标名用 `<gen>`、`<app>`、`<validate>` 等占位，具体名字由后续实现/lead 定。
> 估算均为 `[估]`，不是承诺；所有读数只能来自实际命令，本文不伪造读数。

## 2026-12-17 复核修订（处理 / 裁决 / 待确认）

> 依据 `RESOLUTIONS.md`（A1–A32）、`review-a.md`（重点 H6/stale、M8/M9/M11/L6）、`review-b.md`（重点 H6、M11/M12/M14/M18）及现已产出的 `08`/`10`/`11` 与 `02`/`03`/`04`/`05`/`06`/`07`/`09` 当前接口。**本节只列 12 侧处理，不改写其它模块设计**。

| 条目/组 | 12 侧处理 | 裁决/依据 | 仍待确认 |
|---|---|---|---|
| **A18 / review-b H6 / S1–S8** stale 与 08/10/11 集成 | 删除头部/§1.5/§2.1/§2.7/§3.1/§4.3/§4.4/§8.1 的过时占位；§1.5 改为当前接口表；§4.3/§4.4 改为实际资产/接口；生成物清单加入 08/10/11 产物（§3.3） | 08/10/11 现已产出；接口以各模块 §4/§6 为准 | 具体 schema/命名：`RttiModuleManifest`/`ExceptionPtrSiteTable`、`ShimCatalog`/wrapper、`CrtResolvedTable` 落盘/字段 |
| **A18 / H6 / 08 集成** | 12 消费 `RttiModuleManifest`/`ExceptionPtrSiteTable`/`RttiRuntimeSite`；host RTTI 关闭 + 符号检查（`T-RTTI`/构建门）；`___TypeMatch` R(08) 不双实现；RTTI 数据不是函数根；`StartupExceptionPtrRoute` 入库/验证；RTTI 探针入矩阵 | 08 §2/§4/§6；A6/A13/A23；review-b H6/M19 | manifest 字段/符号扫描工具/allowlist 具体格式 |
| **A18 / H6 / 10 集成** | 12 消费 `ShimCatalog`/`ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec`/`GuestEnvProfile`；生成 shim catalog/headers/wrappers；`guest_fn32` 唯一性/pin（02 发号、04 窗口、01 IAT、10 catalog）；覆盖门/`strict` 报告 | 10 §2.3/§3.2/§4.1；A7/A10/A11/A16/A25/A27 | A7 canonical 已统一（guest varargs: 02 `GuestAbi`/`g32 arg_area`+可选 `slot_count`；host-varargs 例外: `wsprintfA` host C++ `...`；若物化则表项 `host-varargs`（当前全折叠无 FnTableEntry）；10 `HostFn`/`InvokerFn`）；wrapper 文件命名/生成边界；profile 全字段；`HostTypeSpec`/invoker 最终字段 |
| **A18 / H6 / 11 集成** | 12 消费/校验 `CrtManifest`/`CrtEntry`/`CrtResolvedTable`/`CrtRoute`/`CrtAbi`/`CrtCallRequirement`/`CrtCallOverride`；`MathEntry` 作为数学/转换/fenv canonical 输入；`CrtRoute` 五值/owner 一致性；AGERC manifest 按 `ModuleScope` 拒绝/接受 | 11 §2.3/§4.1/§4.9；09 §4.2；A21/A31；review-b H6/M16/M20 | `CrtResolvedTable` 是否落盘/schema；`CrtEntry` evidence 是否入 manifest；host 符号/库命名 |
| **A19 / review-b H1** 显式检查 | §3.4.1 `BuildConfig` 去掉独立验证专用 `checks`；新增按 `Mode` 派生的 `CheckPolicy`（Full 默认 checked、Stage0 可 unchecked）；构建门检查 `Mode`↔07 `FaultPolicy`↔04/03 helper 选择同投影；探针/日志字段同步 | 07 FB-D1/FB-D5；04 §4.6；03 §3.6；A19 | 已冻结：07 `FaultPolicy {Stage0_Terminate, Full}`；`Stage0→Stage0_Terminate/Unchecked`（可显式 Checked）、`Full→Full/Checked`；不再列 `FaultPolicy` 待确认 |
| **A28 / review-b M11** 退出码 2 | §5.3 明确 0/2/3/4 与 01/07/10 分工：2 归 01（pin/启动/配置失败），07 合同含 2 归属，10 按 01/10 分层；12 只对齐/验证，不改 0/1/2 构建码；日志用 `exit_kind`/`category` 不混 07 `origin` | A28；01 L14/§5；07 FB-D7 | guest `TerminateProcess` 跨端映射（10/07） |
| **A29 / review-b M12** AGERC/根范围 | §2.3/§4.1/§4.3 引入 `ModuleScope`：AGE 恒在；AGERC 仅在 scope 内是 03 根/body；shim-only 由 01/10 回答 21 导出，不生成 03 body、不默认 stub；D13 用显式 scope 表达 | A29；01 L13/§4.3；10 §2.3；11 §2.6 | 本轮 `ModuleScope` 默认（AGERC 是否生成）、scope 输入格式 |
| **A30 / review-b M14** Stage0 no-EH / S0-6B | §3.5 明确普通 Stage0 TU 关闭 host C++ EH；仅 S0-6B 显式单函数/TU 子配置保留最小 host try；Full/可传播 guest 异常的生成函数不得 `-fno-exceptions`；`T-EH` 区分普通 Stage0 与 S0-6B，判据为无 host C++ EH landing pad/异常处理器，不是无 unwind 表 | A30；06 §3.6；05 §3.12；L5/M14 | S0-6A/B 待 06/用户；`FunctionTable`/符号/编译形态的 S0-6B 细节（06/03） |
| **A10 / review-a H11 / review-b M6** FLS/profile | `BuildConfig`/pin/启动读数/验证矩阵加入 `GuestEnvProfile.fls_exports`（默认 `Present`，4 个 `Fls*`）；`AbsentXp` 是显式变体并登记 TLS fallback/`_freefls`/PTD 差异；构建门查 catalog/05/11 是否一致 | A10；01 L8；05 §3.9.1；10 §3.12；11 §3.9.2 | profile 其余字段（OS/caps/设备）默认；XP 变体开关/验证 |
| **A11 / review-a H12** 合成 `guest_fn32` | §4.3/§6.2 加入 02 发号、04 值域、10 catalog、01 IAT 同一值；12 生成/校验唯一性/值域不重叠/pin；不使用 04 `reserveRegion` 页区发号 | A11；02 §4.2.2；04 §4.10；10 §3.2；01 §L5 | 值域窗口精确值/`alloc_synthetic_fn_value` 命名/表视图 |
| **A12/M8、A13/M9、A14/M11** 单一数据源 | 12 只消费/校验：06 `NormalExitSpecialOverride`（不复制 `ThrowPlan.exit_normal`）、08/11 `StartupExceptionPtrRoute`（默认 Keep）、09 `CpuFeature`/`IsProcessorFeaturePresent(10)`；生成清单/验证/启动读数从同一来源派生 | A12/A13/A14；06 §2.10；08 §4.2；09 §4.3；01 §2.8 | 无（源已定）；`StartupExceptionPtrRoute::Stub` 等价证明由 08/11 |
| **A31 / review-a L6** CrtAbi/MathEntry/FP 合同 | §4.3/§6.2 消费 `CrtManifest`/`CrtResolvedTable`，02 `GuestAbi`/`AbiId` 为 canonical，03 消费 route，11 提供 route/owner，09 `MathEntry` 为数学输入；FP 合同覆盖生成 TU **和** 09 helper/runtime 编译单元；`T-FP` 覆盖两者 | A31；02 §4.2.2；11 §4.1；09 §3.12；review-a L6 | `CrtResolvedTable` 存储；`MathEntry`/`CrtRoute` 映射最终字段 |
| **A1/A2/A5/A7/A20/A21/A22/A23/A24/A25/A26/A27/A32** 跨模块接口/验证 | 12 的输入/清单/探针/错误路径按当前 canonical 引用：`GuestFrameDesc`/`guest_dispatch_search(view)`/`throw_selected`（06/07）、`FaultRecord`/`GuestExceptionView`、03 `AbiFacts`/`FaultSiteDesc`/`state_thunk`、02 ABI/guest varargs `g32 arg_area`+可选 `slot_count`、host-varargs 例外（`wsprintfA`）、07 trap API、06 EH runtime owner、`__XcptFilter`/`__except1/2`/`___set_fpsr_sse2` 的 11/09/06 owner、`__ExceptionPtr` 独立对象、`FormatService`/`wsprintfA` 1024 上限、A25 shim 边界、A26 `mem::*`、A27 EncodePointer 数据/函数、A32 `raise_cxx_from_record` 默认 N gate。12 不重复实现这些语义，只消费清单/校验/探针 | 各 A 对应模块；review-a/b 对应条 | 具体签名/接口由 owner 落地后同步（见 §4.4） |
| **A3/A4/A6** 环境/固定基址/类型匹配 | 12 固定 pin AGE `0x400000` / AGERC `0x10000000`，本版不做 `.reloc` 重定位（A4）；`GuestEnvProfile`/段常量/PEB 归属由 01/05/10 定义，12 只 pin/验证、不生成 guest FS/GS 视图（A3）；`type_match` canonical、`___TypeMatch` R(08)、host RTTI off/符号检查（A6） | A3/A4/A6；01 L2/§0；08 §3.2；01/05/07 | profile/段常量字段待 01/10 收敛；重定位是未来独立设计 |
| **A8/A9/A15/A16/A17** 句柄/PTD/EH 窗口/线程/FP 路由 | §4.3/§6.3 明确：`HandleRef`/`HandleKind`/模块句柄不是 handle 条目（A8）；PTD 是 guest 对象、05 只给 ctx/槽位（A9）；02 负责 EH 窗口发现、06 只消费（A15）；05/10 `CreateThread`/MsgWait/线程端口分工（A16）；M1 默认 `__except1/2` 不生成/到达 trap、`__XcptFilter` 11 T(full)+09 码表+06 调用、`___set_fpsr_sse2` 按 11/09 route（A17） | 04/05/06/07/10/11 当前设计 | 具体字段/接口由 owner 收敛；A17 M1/M2 依用户裁决 |
| **review-a M8/M9/M11** | 已按 A12/A13/A14 单源化；12 增加对应验证字段（`NormalExitSpecial`/`StartupExceptionPtrRoute`/`CpuFeature`），不再自己定义枚举/表 | 见上 | 单源已定；`StartupExceptionPtrRoute` Stub/route 等价仍由 08/11 证明 |
| **review-b M5/M6/M20/M21/M22** 等 | 12 的构建/验证接口补入：10/11 `FormatService`/`wsprintfA` 验证接口、FLS/profile 字段、`MathEntry` 输入、05/10 `CreateThread`/MsgWait 的构建/验证接入、`raise_cxx_from_record`（默认 N 的 gate 负例）；不替各 owner 裁决语义 | 10/11/05/07/08 当前设计 | 各 owner 的最终签名/表字段 |
| **review-b M18** 成本边界 | §8.4 明确：08 的 exception_ptr/SEH4 集成与 06/07 不重复计；10 只给 shim 侧接口，12 T8 做 runner/记录；12 T6 只做 harness/注册，模块出判据/向量的边界；12 的 `[估]` 不与各模块简单相加 | M18；08 §8.4；10 §8.4；11 §8.4 | 各模块最终估算分工 |

**复核后仍待确认（汇总，不属于 12 单方面可裁）**：`ModuleScope` 本轮默认（AGERC 是否生成）；`GuestEnvProfile` 其余字段/XP 变体开关；`RttiModuleManifest`/`ExceptionPtrSiteTable` schema 与 host RTTI 符号扫描工具；`ShimCatalog`/wrapper 生成命名与 ABI 映射；`CrtResolvedTable` 是否落盘；`CrtEntry` evidence 格式；`CrtRoute`/`MathEntry` 最终字段；05/07 W/P0 gate 定位；S0-6A/B 与 S0-6B 单函数子配置；Win64 参考编译器；LTO 默认；验证文档域与已知路径最终集；运行退出码 `TerminateProcess` 跨端映射。


### review-b-post 二次修订（12 侧，2026-12-17）

- **R5/R6（旧名/旧待确认）**：§1.5/§4.3 的 `ShimDecl` 改用 10 当前字段 `host_fn: HostFn`（`ShimEntry.fn_entry` 为 02 `FnTableEntry` 视图）；删除旧 ABI 待确认；A7 canonical 统一为 guest varargs 的 02 `GuestAbi`/`g32 arg_area`(+可选 `slot_count`) 与 host-varargs 例外（`wsprintfA` 走 host C++ `...`；若物化则表项 `host-varargs`，当前全折叠无 FnTableEntry）、10 `HostFn`/`InvokerFn`，无独立旧 ABI 真源。
- **B3（搜索名）**：全篇 A1 引用统一为 07 公共名 `guest_dispatch_search(view)`；`search(view)` 仅为 07 内部别名，不再作为唯一名。
- **B4 / 退出码**：§4.3/§5.3/§6.2 与 07 `guest_trap(TrapKind::Other, ea, site_id)`/`guest_terminate(record, why)` 及 10 未实现 API→exit 3 对齐；exit 2 归 01/07/10，3=guest trap/terminate，4=host 内部；日志字段补 `trap_kind`/`site_id`。
- **02/06/07 当前接口（P6）**：02 唯一根路径 = `register_module_functions(span<const ModuleFnDesc>)`；**`declare_root` 已删除**；`register_module_function` 仅非根；`ModuleFnDesc` 字段 `ea/module_id/root_kind/export_name/ordinal/owner/rva`、不含 ABI/`guest_fn32`（01 `FunctionRoot`→`ModuleFnDesc` 1:1）；保留 `alloc_synthetic_fn_value` 等 02 输出/合成值 API。06 `call_filter` 4 参/`guest_dispatch_search(view)`/`throw_selected`；07 `FaultRecord`/`FaultClass`（04 `FaultAccessClass` 嵌入）/`FaultPolicy`/`guest_trap`/`guest_terminate`。
- **已冻结（P6，不再列待确认；02 §4.1/§4.2/§9.1；01 §4.1/§4.2）**：`ModuleFnDesc` 字段与 `register_module_functions(span<const ModuleFnDesc>)` 唯一根路径；01 `FunctionRoot`→`ModuleFnDesc` 1:1、不含 ABI/`guest_fn32`；`declare_root` 已删除；`register_module_function` 仅非根；02 派生 `FunctionEntry`/ABI/`guest_fn32`；`alloc_synthetic_fn_value` 保留。
- **仍待确认**：`call_filter` 4 参 ABI/`ContinueExecution`/P0-4、`guest TerminateProcess` 跨端映射、host PC 最终表 schema、10 wrapper/catalog 生成命名、profile 字段、`ModuleScope` 默认、S0-6、W/P0 gate、LTO、验证文档域/路径集；**B3 名称与 B4 接口在 12 侧已统一，不再列为待确认**。


### A33 / host-varargs 同步（12 侧，2026-12-17）

- **A33（T4 例外审批）**：12 构建期收集/校验 `T4Approval` 清单，字段 `site_ea/function_ea/owner/reason/evidence/abi_id`；**默认空**；未批准的 T4 站点 → 构建错误/报告（`t4_unapproved`/字段缺失/重复/ABI 不符均失败）。**T2/T3 不再自动降级 T4**：有期望 ABI → T3 typed trampoline（运行时 tag/ABI 校验；不匹配 trap/abort）；ABI 未知 → T5/trap；03 只对已批准站点生成 T4。
- **A7/A24（`wsprintfA` host varargs 例外）**：`wsprintfA` 是 10 实现的 host C++ 变参入口（`...`），生成调用把 guest 4 字节槽作为 host `u32` vararg 传入（64-bit/double 占两槽）；验证 **68 个可见点（61 direct + 7 IAT）**、arity 分布 **0:16 / 1:31 / 2:17 / 3:2 / 4:1 / 7:1**、固定槽/顺序；若物化则函数表项标 `host-varargs`、**不能套固定 `InvokerFn`**（当前 68 点全折叠 → 当前无 `wsprintfA` FnTableEntry）；**按需** IAT 合成 `wsprintfA_fn32`/IAT 绑定（有数据读/取址/unknown indirect 时；全折叠且无数据读可省略）；`FormatService` 接受 host 槽/`va_list` 输入。**guest 自定义 varargs 6 个/252 点仍走 guest `g32 arg_area`/`va_list`**；`_sprintf_s`/`_printf` 保持 T（A35；见下）。
- **仍待确认**：`T4Approval` 审批文件/02-03 候选报告的落点与 schema（字段已冻结）；host-varargs 入口最终 `HostTypeSpec`/表标记细节（仅物化时；当前无 FnTableEntry；02/10/12）。
- **生成器边界**：设计/分析阶段可人工分析决定支持形态；生成阶段不得按函数名/EA 条件硬编码 ABI/arity/FP 宽度/行为。identity-aware 只允许外部契约目录（10/11）、模块根/函数表数据、带证据的 `T4Approval`/overrides、诊断/日志 site EA（详见 B19/§2.8）；`wsprintfA` 68 点/arity 是验证读数，不是生成器常量。



### A35 / `_sprintf_s`、`_printf` 保持 T（12 侧，2026-12-17）

- **裁决（A35；decisions D14）**：`_sprintf_s`（365 调用点）与 `_printf`（5）**保持 T**（翻译 guest CRT），**不走 R/F，F 不用**；`_vsprintf_s` 等显式 `g32 va_list` 入口仍 guest `va_list`。
- **T 路线**：调用点物化 guest varargs（guest `g32 arg_area`/guest `va_list`）；**不调用 `FormatService`**；保留 guest MSVC secure CRT 语义；`_printf` 的 SEH4 正常帧由 06 处理。
- **数量**：guest varargs 调用点 = 6 个 guest 自定义函数 **252** + `_sprintf_s` **365** + `_printf` **5** = **622**；`wsprintfA` 68 点另计 host-varargs S（10）。
- **构建/验证**：`CrtManifest`/`CrtResolvedTable` 中这两个入口必须 **route=T**；**不要求** R/F 的 `host-varargs`/`CrtEntry` host 标记；`FormatService` host reader/`va_list` 只验 `wsprintfA` 等 host-owned 入口（当前 wsprintfA 全折叠按 B21/IatSlotPlan）。

### IAT T1 直调 / 按需绑定（12 侧，2026-12-17）

- **T1 静态 IAT 直接展开**：静态 `call [IAT]`、IAT-load→call（含 import thunk）在 03 判定为 T1 并已知目标时，生成**直接 host 函数（10 shim/11 CRT 实现）调用**；生成物中不得出现 `lookup_fn32`、IAT load、`invoker` 链。`lookup_fn32`/invoker 只留给未知/动态间接目标，不用于静态 T1 IAT 调用点。
- **按需绑定**：只有在 guest-visible 数据读、取址（IAT 槽值被当数据/回调）或未被折叠的未知间接调用需要时，才物化合成 `guest_fn32`/写 IAT；若全部调用已折叠且没有数据读/取址，**不生成合成值/不建表项/不写 IAT**（省略是正确状态，不是错误）。01 按 `IatSlotPlan.materialize_value` 写槽、02 按 `materialize_entry` 建表、03 提供 `IatSlotPlan`（`CallOnlyFolded` 等）；12 逐槽校验。
- **当前样例（用户 2026-12-17 最终状态）**：`wsprintfA` 的 **68 个可见点（61 direct + 7 IAT）当前全部折叠为 T1 直接 host 调用、无调用外 IAT 读/取址**；因此**当前不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**。`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` **保留**；`FnKind::HostVarargs`/表项仅在将来 address-taken/未知间接需要时物化。
- **验证读数（不是生成器常量）**：`wsprintfA` 的 **7 个 IAT 点**检查是否全部折叠、是否仍有非调用 IAT 读；**当前应全折叠且无数据读/取址，验证应允许并期望无合成值/无表项/无写槽，不得把“未写”判错**；若 plan 出现 `DataRead`/`AddressTaken`/`UnknownIndirect`，则按需物化并报告。生成器不得按 `wsprintfA` 的名字/EA 硬编码 arity/折叠决定，7 只是验证读数（A7/A24）。
- **构建检查**：`T-SOURCE`/生成物扫描/构建门检查“无意义 IAT 调用中转”（T1 调用点仍有 lookup/IAT load/invoker）、缺少必需物化、未报告残留 IAT 读。

---

## 0. 关键设计决策（速查）

| 编号 | 决策 | 依据 / 影响 |
|---|---|---|
| **B1** | **主产物是低层 C++ 源**：生成器在构建期离线完成解码/分类/ABI/EH/FP/CRT 决策与低层 C++ 生成；运行期只编译后的 host 函数 + 表 + runtime，不 decode、不 lift、不解释。**不以 LLVM IR 为主产物**。 | 方案 §1.8；README §1；旧 `.ll` 路径不继承（§7）。 |
| **B2** | **一次生成、两端编译**：同一份生成源在 win x64 与 macOS arm64 上编译/链接；平台差异只在 runtime/helper 实现、编译/链接参数与平台库，生成源不含 `#if`/平台 intrinsics。 | D1；`[03 §3.12]`；`[05 §3.11]`；`[09 §3.12]`。 |
| **B3** | **`Mode` 是构建配置**：`Stage0` 与 `Full` 各自生成/构建一套产物；`BuildConfig.mode`、生成清单 `eh_mode`、runtime 目标三者一致。运行期没有 `--mode` 或静默降级。 | `[06 §3.1/§5.2]`；`[07 §1.4 FB-D7]`；`[cost-eh §9]`；D6。 |
| **B4** | **pin 在生成期和启动期各一次**：生成期读入被 pin 的 PE 字节（sha256+entry+镜像基址）；启动期在映射 guest 镜像前核对。任一不符 ⇒ 响亮失败（启动期 exit 2）；不换文件、不回退、不继续。 | `[01 §0 L10/§5]`；老实现的 pin 原则可复用、schema 要新写。 |
| **B5** | **构建树里只有生成物，仓库里只有输入/策略/测试**：生成源、表、pin 头、清单、目标文件、可执行文件、map、日志、运行记录原文一律不入库（`out/` 或 `.tmp/`）；输入 pin、override、已知路径定义、探针/路径脚本入库。 | AGENTS §2、§12.1/§12.3；D10。 |
| **B6** | **生成物按固定槽位的 `GenUnit` 组织**：每模块固定数量的源文件槽（初值 8，`BuildConfig` 可改）；生成器按 EA/预算确定性填槽，空槽是合法空 TU。槽位只影响编译并行与增量粒度，**不是语义形状，也不是旧 split/LTO 形状**。 | `[03 §3.1]` 的文件组织归 12；CMake 需要编译前知道输出路径。 |
| **B7** | **宿主编译合同**：C++20；禁止 fast-math；`-ffp-contract=off`/MSVC `/fp:precise` + 汇编探针；生成源不使用 host `long double`、host RTTI、平台 intrinsics；**FP 合同覆盖生成 TU 与 09 helper/runtime 编译单元（L6，`T-FP` 检查两者）**；默认不做 LTO（可选项，非前提）；默认 `RelWithDebInfo`（优化 + 调试信息）。 | `[09 §3.12/§5.5]`；`[fp-persistent §1.6.1]`；D9/D11；review-a L6。 |
| **B8** | **Stage0 生成 guest TU 关闭 host C++ EH**（能用 `-fno-exceptions` 的工具链就用之；MSVC 默认不启用同步 C++ EH，不传 `/EH*`，以 `T-EH` 探针确认），不生成 guest landing pad/catch/cleanup；host 库内部异常在宿主/guest 边界被围栏转 host fatal。若 06 的 S0-6B 需要一对一最小 host try，它是显式的 Stage0 子配置，须在清单/T-EH/验证中记录。**不**要求平台 unwind 元数据完全消失（ABI/栈回溯可能仍生成）；语义上不依赖它。 | `[06 §3.1/§5.2]` 把“是否关闭 host 异常编译”交给 12；`[07 §3.8]`；D6。 |
| **B9** | **失败一律响亮**：生成期未知指令/结构/ABI/EH/FP/CRT/helper ⇒ 构建失败（带阶段、模块、函数 EA、指令 EA、原因）；运行期函数表 miss/int 3/除零/硬件 fault/guest throw（Stage0）⇒ 一次性日志 + 退出码，不静默、不回退解释器、不宿主重实现。 | `[03 §5]`；`[02 §5]`；`[06 §5]`；`[07 §5]`；`[09 §5]`；AGENTS §12.8。 |
| **B10** | **无独立 oracle**：不比较完整状态、不做 bit-identical、不继承旧语义指纹。验证 = 构建门 + 局部探针 + 两端实验（W1–W17/P0）+ 存档已知路径 + 显式偏差/结果记录；已知路径不是默认 CTest 门禁。 | D6；AGENTS §18；`[03 §6]`/`[06 §6]`/`[07 §6]`/`[09 §6]`。 |
| **B11** | **检查策略由 `Mode` 派生**：Full 默认显式 fault 检查（checked helper）；Stage0 可关检查、trap/terminate；`BuildConfig` 不再有“只验证用”的独立 `checks` 真源；`Mode`、07 `FaultPolicy`、04/03 的 helper 选择同投影。 | A19；`[07 §FB-D1/FB-D5]`；`[04 §4.6]`；`[03 §3.6]`。 |
| **B12** | **根/生成范围由 `ModuleScope` 参数化**：AGE 恒在；AGERC 仅在本轮 scope 内才作为 03 根/body；shim-only 时 01/10 回答 21 个导出，不生成 03 body，不默认 stub；D13 的延后由 scope 表达。 | A29；`[01 §0 L13/§4.3]`；`[10 §2.3]`；`[11 §2.6]`。 |
| **B13** | **Profile/FLS 进 pin/验证字段**：默认 `GuestEnvProfile.fls_exports=Present`（4 个 `Fls*` 真实实现）；`AbsentXp`/缺 FLS 是显式 profile 变体（TLS fallback/PTD 差异登记）；12 pin/构建门/验证矩阵按 profile 记录。 | A10；`[01 §0 L8]`；`[05 §3.9.1]`；`[10 §3.12]`；`[11 §3.9.2]`。 |
| **B14** | **08/10/11 的构建接口已接入**：08 `RttiModuleManifest`/`ExceptionPtrSiteTable` + host RTTI off/符号检查；10 `ShimCatalog`/`ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec` → 生成 catalog/headers/wrappers；11 `CrtManifest`/`CrtResolvedTable`/`CrtEntry`/`CrtRoute`/`CrtAbi`/`CrtCallRequirement` 消费/校验，`MathEntry` 为数学 canonical 输入。 | A18/H6；`[08 §4.2/§4.5]`；`[10 §3.2/§4.1]`；`[11 §4.1/§4.9]`；`[09 §4.3]`。 |
| **B15** | **退出码分工冻结**：构建 0/1/2（12）；运行 0 正常 / **2 启动/pin/配置失败（01 负责；07 合同含 2 的归属；10 按 01/10 分层）** / 3 guest trap/terminate / 4 host 内部失败（07/12）。 | A28；`[01 §0 L14/§5]`；`[07 §FB-D7]`。 |
| **B16** | **S0-6/异常路由/CPU 特征的单一数据源**：`NormalExitSpecialOverride`（06）、`StartupExceptionPtrRoute`（08/11，默认 Keep）、`CpuFeature`/`IsProcessorFeaturePresent(10)`（09）由 owner 定义；12 只派生/校验/读取，不复制枚举/表。`CrtAbi`/`CrtCallRequirement`/`MathEntry` 同样以 02/11/09 的 canonical 为准。 | A12/A13/A14/A31；`[06 §2.10]`；`[08 §4.2]`；`[09 §2.6/§4.2]`；`[02 §4.2.2]`。 |
| **B17** | **T4 例外只走批准清单**：`T4Approval`（site/function/owner/reason/evidence/abi）默认空；未批准的 T4 站点 ⇒ 构建失败/报告。T2/T3 tag/ABI 不匹配不自动 T4：有期望 ABI ⇒ T3 typed trampoline（tag/ABI 校验；不匹配 trap/abort）；ABI 未知 ⇒ T5/trap。 | A33；`[02 §2.6/§3.5]`；`[03 §4.1]`；12 构建期收集/校验。 |
| **B18** | **host-varargs 例外**：`wsprintfA` 走 host C++ `...`；**若物化则函数表项为 `host-varargs`、不套固定 `InvokerFn`**；**按需** IAT 合成 `wsprintfA_fn32`（仅数据读/取址/未折叠 unknown indirect）；只用于 host 实现入口（10 shim / 11 其它 host 实现；`_sprintf_s`/`_printf` 已 T，不用 host-varargs），不改变 guest 自定义 varargs 的 `g32 arg_area`/`va_list` 规则；68 点/arity 进构建门与探针。 | A7/A24；`[10 §3.2/§3.4]`；`[11 §4.8]`；A33 相邻。 |
| **B19** | **生成器边界：identity-aware 只走白名单**：设计/分析阶段可人工分析决定支持形态，但结论必须落成通用规则/分析输出/显式 override 数据；**生成阶段不得按函数名/EA 条件硬编码 ABI/arity/FP 宽度/行为**。identity-aware 仅允许：10 `ShimCatalog`/11 `CrtManifest` 等外部 PE import/export/shim/CRT 契约；模块根/函数表数据（通用分析输出）；带证据的显式批准/覆盖清单（`T4Approval`/ABI override）；诊断/日志 site EA。`sub_4D3DA0`/`wsprintfA` 只是例子；`wsprintfA` 68 点 arity 分布是验证读数，不是生成器常量。 | 用户口径；§2.8/§3.3.2/§6.2/§7.3；A33 相邻。 |
| **B20** | **T1 静态 IAT 直接展开**：静态 `call [IAT]`/IAT-load→call/import thunk 在 T1 且目标已知时生成直接 host 函数调用（10 shim/11 CRT 实现）；不得出现 `lookup_fn32`/IAT load/invoker 链。IAT 绑定按需：仅 guest-visible 数据读/取址/未折叠未知间接调用时物化合成值/写 IAT；全折叠且无数据读可不写。`wsprintfA` 7 个 IAT 点是验证读数，不是生成器常量。 | 用户口径；01 L5/§3.4；02 §2.6/§3.5；03 §4；12 §2.9/§6.2。 |
| **B21** | **当前 wsprintfA 样例：全折叠 → 无合成值/无 FnTableEntry/无写槽**：68 点（61 direct+7 IAT）全部 T1 折叠、无调用外 IAT 读/取址；当前不生成 `wsprintfA_fn32`、不写 IAT、不建 `wsprintfA` FnTableEntry。`ShimCatalog` 保留 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7`；`FnKind::HostVarargs`/表项只在未来 address-taken/未知间接需要时。验证以 `IatSlotPlan` 的 `CallOnlyFolded`/`materialize_value=false`/`materialize_entry=false` 为准，不把未写判错。 | 用户口径；01 §3.4；02 §4.1 `IatSlotPlan`；03 T1 折叠；12 §2.9/§6.2。 |
| **B22** | **`_sprintf_s`/`_printf` 保持 T**：365+5 调用点走 guest varargs/guest `g32 arg_area`/guest `va_list`，不调用 `FormatService`、不走 R/F；`_printf` 的 SEH4 正常帧由 06；guest varargs 调用点 = 252+365+5 = 622，`wsprintfA` 68 点另计 host-varargs S（10）；`CrtManifest`/`CrtResolvedTable` route=T；不要求 R/F host-varargs/`CrtEntry` host 标记。 | A35/D14；`[11 §3.12]`；`[11 §4.8]`；`[06 §3.1]`。 |

> 不作静默裁决的项（详见 §8.1）：Win64 参考编译器（MSVC vs clang-cl）、先 Stage0 还是直接完整集、`Command_Exit_Exception` 的 S0-6、实现目录/工具名、是否同时保留两种构建配置的构建树、LTO 是否启用、生成范围/函数表范围、已知路径最终清单。

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块负责

- **构建/生成管线**：从被 pin 的 guest 模块和模块/ABI/EH/FP/CRT 清单，到生成低层 C++、宿主编译、链接、启动的编排（`BuildGraph`）；生成器/构建目标/工具链/路径/参数的合同。
- **构建期与运行期边界**：哪些识别/决策只在构建期做，哪些动作在运行期做；运行期不重新分析 guest 指令。
- **生成物形态**：函数级 C++ 源、固定槽位 `GenUnit`、生成头、表、pin 头、清单、报告、runtime 库的构建/链接形态。
- **跨平台构建**：win x64 与 macOS arm64 的编译器/链接器/参数/产物/差异；两端同一生成源。
- **诊断/失败**：生成期响亮失败（EA/函数/原因），构建期错误 vs 运行期 trap，日志字段/退出码/启动读数；pin 与输入校验；不静默降级、不按单个 EA 特判。
- **Stage0 与完整集的构建切换**：host EH/unwind/SEH 的构建形态、宿主库异常隔离、模式测试矩阵。
- **验证策略**：不设 oracle；局部语义/ABI/memory/栈线程/EH/FP 探针；两端；存档已知路径；W1–W17、P0 纳入；失败复现/最小化；结果记录。
- **旧构建基础设施的复用评估**：可复用/复制/必须重写/不继承的旧假设。

### 1.2 非目标（明确不在这里设计）

- 解码器/IR/指令语义/低层 C++ 函数体/helper 语义（`03`/`04`/`05`/`06`/`07`/`08`/`09`/`10`/`11`）；12 只消费它们的计划/接口，不重定。
- 函数发现/ABI 分类/函数表构造（`02`）；装载/模块/IAT（`01`）；内存分配语义（`04`）；栈/线程/TLS 语义（`05`）；异常/SEH/fault 语义（`06`/`07`/`08`）；CRT/shim 实现（`10`/`11`）。
- 用 oracle 比较游戏状态、逐帧/整帧 hash、旧 AOT 作为验收参考（D6）。
- 运行时 JIT/动态 lift/解释器回退/native override（AGENTS §12.8）；不引入 LLVM IR 主产物。
- 把旧 AOT 的 split/LTO/闭包/入口派发表/`%st`/canonical 变成前提（§7）。
- 决定实现目录名、最终产品名、用户可见发行形态（§8.1 未决）。

### 1.3 前提与已定口径（不重复核实）

- **平台同等**：win x64 与 macOS arm64 同等重要（D1）；所有 guest 可见 Win32 接口由 shim 实现（D2）；本轮线程范围 DirectSound + WinMM（D4）；签名以标准 x86 ABI 为准（D5）；IAT 静态目标构建期已知（D7）；EFLAGS 跨函数仅 helper 内部约定（D8）；FP 口径 D9/D11；复用按 D10 重新论证；真线程 D12；AGERC 延后 D13。
- **入口/模块事实**：AGE 入口 `0x4EDBDE` → `___tmainCRTStartup` → `_WinMain@16 0x4BA890`；无 `.reloc`、无 TLS 目录；主模块基址 `0x400000`；AGERC 基址 `0x10000000`、有 `.reloc`、21 个导出（`[startup-loading §0/§1.8.2]`；`[01 §1.4]`）。12 不重新判定这些，只把它们作为输入 pin/manifest 的字段。
- **异常边界**：Stage0 的语义是“保留正常帧/正常清理/启动对象模型，其他异常语义统一 terminate”；正常退出 `Command_Exit_Exception`（`0x4123C4` throw、`0x413551` catch）有 S0-6A/B 两种口径，待 06/用户裁决（`[cost-eh §9.2]`；`[06 §5.2]`）。12 不裁决，但构建/验证必须把两种结果都表达出来。
- **指令/FP 事实**：可达指令闭世界覆盖；`_memcpy`/`_memcpy_0` 的 collapsed 未解码字节、`int 3` 1 条、x87→double、47 cast pair、3 nearest、`__ftol2*`、数学/CRT 替换归属（`[instruction-census §0/§1.7]`；`[fp-persistent §0]`；`[09 §2/§3]`）。12 只把这些变成清单/检查项。
- **栈/线程事实**：macOS arm64 同栈子集实测 30 checks/0 fail；跨手动切换异常 exit 134；win64 W1–W12 未运行；W13–W17 是 05 追加（`[stack-arena §0/§1.4]`；`[05 §6.4]`）。12 负责实验 harness/记录，不替实验下结论。
- **旧构建设施**：`apps/emulator-lift` 的 CMake 预设骨架、测试 harness、`out/` 约定、pin/生成物自检、已知路径素材可参考；其 LLVM IR/split/LTO/closure/入口派发表形状不继承（§7）。
- **IAT 直调事实**：T1 静态 IAT 调用（`call [IAT]`/IAT-load→call/import thunk）直接生成 host 调用，不得走 `lookup_fn32`/IAT load/invoker 链；IAT 物化/写槽按需（仅 guest-visible 数据读/取址/未折叠 unknown indirect）；`wsprintfA` 7 个 IAT 点是验证读数，检查全折叠/残留非调用读（B20/§2.9）。
- **A33/host-varargs 事实**：T4 仅批准清单（`T4Approval {site_ea,function_ea,owner,reason,evidence,abi_id}`，默认空；未批准/无效 → 构建失败/报告）；T2/T3 ABI/tag 不匹配不自动 T4（有期望 ABI → T3 typed trampoline；ABI 未知 → T5/trap）；`wsprintfA` 为 host C++ varargs 例外（68 可见点=61 direct+7 IAT；arity `0:16/1:31/2:17/3:2/4:1/7:1`；固定槽/顺序；**按需** `wsprintfA_fn32`/IAT；若物化则表 `host-varargs`/非固定 `InvokerFn`（当前无 FnTableEntry）；`FormatService` host 槽/`va_list`）；guest 自定义 varargs 6 个/252 点仍 guest `arg_area`/`va_list`（A33/A7/A24）。
- **复核后的接口事实（2026-12-17）**：`ModuleScope`/`GuestEnvProfile`/`fls_exports` 在 01/10；`AbiFacts`（03→02）、`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`（03→07）、`FaultRecord`/`GuestExceptionView`（07）；`NormalExitSpecialOverride`（06）；`StartupExceptionPtrRoute`（08/11，默认 Keep）；`CpuFeature`（09）；08 的 `RttiModuleManifest`/`ExceptionPtrSiteTable`；10 的 `ShimCatalog`/`ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec`；11 的 `CrtManifest`/`CrtResolvedTable`/`CrtEntry`/`CrtRoute`/`CrtAbi`/`CrtCallRequirement`（`[01 §4]`；`[02 §4.2.2]`；`[03 §4.1]`；`[07 §4.1]`；`[08 §4.2]`；`[09 §4.2]`；`[10 §4.1]`；`[11 §4.1]`）。12 只消费/校验/派生这些接口，不重复定义。

### 1.4 术语

- **生成物（generated artifacts）**：生成的低层 C++ 源/头、表、pin 头、清单、报告；**一律不入库**。
- **输入（inputs）**：被 pin 的 PE 字节（AGE/AGERC 等）；模块/ABI/EH/FP/CRT 策略与 override；构建配置/工具链；已知路径定义与存档副本（验证输入）。
- **语义闭包（semantic closure）**：从根（entry/导出/初始化表/atexit/DllMain、address-taken、间接解析目标等，由 01/02 给出）可达/被目标式引用的函数+指令集合；由分析计算，**不是手写 closure.txt**。
- **pin**：至少 `module sha256 + entry + image_base + mode + generator protocol/schema`；运行期 pin 在映射前核对。
- **BuildGate**：产生可运行产物必须通过的构建期检查；**Probe**：改动面的具名局部语义回归；**PlatformExperiment**：W/P0 这类两端实验；**KnownPath**：存档已知路径。四类在 `ValidationPlan` 中区分，不把 KnownPath 当默认 `ctest`。

### 1.5 08/10/11 的接口输入（均已产出，按当前设计接入）

| 模块 | 本设计消费的构建/接口输入 | 12 侧生成/校验输出 | 状态/待确认 |
|---|---|---|---|
| `08-rtti-exceptionptr` | `RttiModuleManifest`（RTTI 数据、运行时操作站点、`RttiRuntimeSite`/`RttiRuntimeFunction`/`RttiRoute`）、`ExceptionPtrSiteTable`（XCU/atexit/启动对象模型/条件 gate）、`StartupExceptionPtrRoute`（默认 Keep）、`type_match`/`td_name`/`td_equal`/`___TypeMatch` R(08)、host RTTI off 要求（`[08 §2.1/§4.2/§4.5]`） | 构建期消费/校验 manifest 与站点；`T-RTTI`/符号检查（无宿主 RTTI）；`___TypeMatch` R(08) 不双实现；RTTI 数据/函数根确认；RTTI/exception_ptr 探针；Stage0/Full 构建配置与启动读数 | **已产出**；待确认：manifest/site 表 schema、符号扫描工具/失败条件、`current_exception` G/H 的 gate 形态 |
| `10-win32-shim` | `ShimCatalog`/`ShimDecl`（`ShimSymbolKey`/`AbiId`/`host_fn: HostFn`/`FnTableEntry` 视图（`host_fn`/`invoker`/`abi`）/`ExportState`/`LastErrorPolicy`/`CallClass`/`flags`）、`ComInterfaceDesc`/`ComClassDesc`/`ComMethodDesc`、`CallbackSpec`、`GuestEnvProfile`（含 `fls_exports` 默认 `Present`）、`ShimEntry`/`ShimTable`、动态导入答案、`FormatService`/`CrtFormatRequest`（10 强制调用 11；`[10 §2.3/§3.2/§4.1/§4.2]`）、**`wsprintfA` host-varargs**：68 个可见点（61 direct + 7 IAT）、arity `0:16/1:31/2:17/3:2/4:1/7:1`、固定槽/顺序、**按需** IAT 合成 `wsprintfA_fn32`/IAT 绑定、`FormatService` host 槽/`va_list` 输入 | 生成 C++ shim catalog/headers/wrappers（与 02 `GuestAbi`/`AbiId`/`HostTypeSpec`/`HostFn`/`InvokerFn` canonical 对齐）；**若物化则 `wsprintfA` 函数表项标 `host-varargs`、不套固定 `InvokerFn`**（当前 68 点全折叠 → 当前无 `wsprintfA` FnTableEntry）；调用点按 host `u32` vararg 传 guest 4 字节槽；`guest_fn32` 值来自 02、去重/pin；静态导入/COM/`GetProcAddress` 覆盖门；profile/FLS pin；host/guest 异常围栏构建合同；10 的未实现 API→`guest_trap`/exit 3 对齐 | **已产出**；待确认：catalog/wrapper 文件命名与生成边界、profile 全字段默认、COM 方法/回调表生成细节、`HostTypeSpec`/host-varargs 最终表标记（仅物化时；当前无 FnTableEntry；A7：guest varargs 用 02 `GuestAbi`/`g32 arg_area`+可选 `slot_count`；host-varargs 为 A7 例外；10 `HostFn`/`InvokerFn`，无独立旧 ABI 真源） |
| `11-crt-stl-runtime` | `CrtManifest`/`CrtEntry`/`CrtRoute` 五值/`CrtAbi`/`CrtCallRequirement`/`CrtCallOverride`、`CrtResolvedTable`（每 02 入口有且只有一条 resolved route）、`MathEntry`（09 canonical 输入）、`StartupExceptionPtrRoute`、`NormalExitSpecialOverride` 引用（`[11 §4.1/§4.9]`；`[09 §4.2]`）、A35 `_sprintf_s`/`_printf` route=T（365+5，guest varargs 622；不调用 `FormatService`） | 构建期消费/校验 route 表；生成/校验公共头（`GuestAbi`/`AbiId`；guest varargs `g32 arg_area`+可选 `slot_count`；host-varargs 按 A7 例外）；`CrtManifest` 与 PE sha pin；`CrtAbi`/`CrtCallRequirement` 与 02 ABI 对齐；`CrtResolvedTable` 校验/存储（含 `_sprintf_s`/`_printf` route=T 校验）；AGERC manifest 按 `ModuleScope` 接受/拒绝 | **已产出**；待确认：`CrtResolvedTable` 是否落盘/字段、`CrtEntry` evidence 格式、host 符号/库命名、`MathEntry`→`CrtRoute` 最终映射、AGERC scope 默认 |

> **01/02 P6 根路径基线**：01 `FunctionRoot`→`ModuleFnDesc` 1:1（`ea/module_id/root_kind/export_name/ordinal/owner/rva`；不含 ABI/`guest_fn32`），一次调 `register_module_functions(span<const ModuleFnDesc>)`；`declare_root` 已删除，`register_module_function` 仅非根；02 派生 `FunctionEntry`/ABI/`guest_fn32`，保留 `alloc_synthetic_fn_value` 等输出/合成值 API（`[02 §4.1/§4.2/§9.1]`；`[01 §4.1/§4.2]`）。

---

## 2. 识别策略

> 12 的“识别”不是指令解码，而是对**构建输入、工具链能力、生成范围/closure、模式与验证输入**的确定；所有“不知道”都必须显式失败。

### 2.1 输入权威与信任顺序

1. **PE 字节是唯一执行源真源**（主模块/AGERC 等）：sha256、entry、镜像基址、SizeOfImage 由 PE 解析得到，与 pin 核对。`.lst`/`.c` 只作离线线索/诊断（D5），**不是生产生成器的输入、也不进 pin**（若某模块确实要读，它必须显式加入 inputs 并记录 sha/理由；默认不读）。
2. **模块清单/策略**由各 owner 提供：`01` 的模块/根/`ModuleScope`/`GuestEnvProfile`/启动表；`02` 的函数/ABI/`AbiFacts` 消费/合成值；`03` 的指令/CFG/结构/`AbiFacts`/`FaultSiteDesc`/`state_thunk`；`04/05` 的 helper/栈/线程/检查策略；`06` 的 `EhPlan`/`Stage0Manifest`/`NormalExitSpecialOverride`；`07` 的 `FaultRecord`/`FaultPolicy`；`08` 的 `RttiModuleManifest`/`ExceptionPtrSiteTable`/`StartupExceptionPtrRoute`；`09` 的 `FpPlan`/`MathEntry`/`CpuFeature`；`10` 的 `ShimCatalog`/`ShimDecl`/COM/回调/`GuestEnvProfile`/host-varargs（`wsprintfA`）；`11` 的 `CrtManifest`/`CrtResolvedTable`/`CrtEntry`/`CrtRoute`/`CrtAbi`/`CrtCallRequirement`（`_sprintf_s`/`_printf` route=T，A35）；以及 02/03 的 T2/T3/T4/T5 分类与 `T4Approval` 候选/批准清单。12 只合并/校验/排序，不改写其语义。
3. **明确的 override**（ABI 特判、CRT route、EH route、根/入口补充等）是输入数据：必须带 `ea`、`reason`、`evidence`/报告锚、owner；缺任一字段 = 构建失败。override 不藏在生成器条件分支里。
4. **工具链能力**由配置期探针识别并记录（§2.3）；不假设某编译器默认行为。
5. **验证输入**（存档、已知路径、路径步骤）是独立的验证配置，不参与代码生成。

### 2.2 构建期 vs 运行期（硬边界）

| 面 | 构建/生成期 | 运行期 |
|---|---|---|
| 模块/PE | 解析 PE、sha/entry/基址、导入导出、启动表；生成 module manifest/pin；静态 IAT binding | 读被 pin 的模块文件，核对 sha/entry，映射进 arena；应用 binding table |
| 函数/ABI | 发现/归属/ABI 分类/函数表数据、间接目标解析、vendor/vtable/回调 ABI | 用生成的函数表解析 `guest_fn32`；miss/mid-entry/非法目标 → trap |
| 指令 | 解码、分类、结构/簇识别、IR/SSA/flags/帧、低层 C++ 生成 | 不重新解码/翻译；不存在 guest 解释路径 |
| EH/SEH | 解析 FuncInfo/Unwind/TryBlock/Handler/SEH4/状态、生成 `EhPlan`/code shape、Stage0 保/弃清单 | 执行生成的 host 代码/终止桩；Stage0 不做 guest EH 分发；Full 由 host unwind/06/07 |
| FP | 识别 47 cast/3 nearest/`__ftol2*`/数学入口/PC=64 窗口；生成 `FpPlan`/helper 调用 | helper 执行；不读 per-thread guest CW/MXCSR（M1）；trap/terminate 走 07 |
| CRT/shim | 选择 translate/replace/abort、构建替换库、绑定 shim 目录 | 调用替换实现或 shim；动态目标经 01/02/10 注册；不重新 lift |
| 栈/线程 | 生成帧/调用 lowering、线程入口签名、编译参数（unwind/stack protector） | 创建 host 栈/线程、TLS/FLS/PTD、回调；不编译 |
| pin | 输入 sha/entry/生成物 hash/清单；`--verify-*` | 启动核对模块 pin（+mode 编译期常量）；不核对生成物（已编译） |

> 结论：**运行期只有“执行生成物 + 装载/动态绑定 + trap/terminate”**。运行期出现“需要翻译/解码 guest 指令”的路径 = 设计错误（构建期漏覆盖或错误回退）；不得用解释器/旧 AOT 兜底。

### 2.3 根集合、语义闭包与生成范围

- **根由 01/02 产生，按 `ModuleScope` 参数化**（不是手写 closure）：`ModuleScope` 由 `BuildConfig`/01 manifest 显式给出（`[01 §0 L13/§4.3]`）。**AGE 恒在 scope**；**AGERC 只有本轮 scope 包含它时才作为 03 根/生成 03 body**（in-scope 时其 21 个导出/`DllEntryPoint`/DllMain 进根）；scope 外/ shim-only 时 01/10 回答 21 个导出的 `Implemented`/`PresentUnimplemented`（trap），不生成 03 body，不默认 stub。其余根：PE entry、in-scope 模块的导出、DllEntryPoint、C 7/C++ 16 初始化表、atexit/前终止、`_InitBadAllocException` 标记（01）；以及 02 给出的 address-taken、vtable/COM 槽、回调、跳转表、间接调用可解析目标、动态目标登记点（`[01 §2.4–§2.6/§4.3]`；`[02 §2.6/§3.4]`）。
- **语义闭包**：由根和上述目标递归得到。构建器在生成时计算并输出 `closure_report`（根数、闭包函数数、未解析目标、按类别分账、与 02/03 报告的差异）；**不把旧 `aot/closure.txt` 当输入或真源**。
- **函数表/生成范围**（建议，02/lead 确认）：
  - 函数表登记**所有发现的正常入口**（含 address-taken/回调）及其状态（Generated/TrapOnly/Replaced/NonCallable），便于 miss/mid-entry 诊断（02 §8.2 建议全函数）。
  - 只对**语义闭包 + 根**生成函数体；闭包外入口可以 `TrapOnly`（带 reason），但：
    - 根、address-taken、静态间接解析目标、导出、回调/跳转表目标若为 `TrapOnly` ⇒ 构建失败（strict）；
    - 递归/不可达函数不作为未定义行为静默跳过，报告列出。
  - `preview-trap` 仅是 bring-up 的显式配置（02 §5.1），默认关闭；即使开启，可达函数的 ABI/解码/EH 冲突仍为构建错误，不能静默。
- **动态目标**：`LoadLibrary`/`GetProcAddress`/COM 等运行期目标由 01/02/10 在运行期注册/查表（D7）；构建期不猜任意 PE；不在构建期对引擎数据指名的未知名字生成代码；触发时按 01/10 的 API/错误语义（126/127 等）或 trap。构建清单只覆盖静态已知封闭集。
- **11 的“无 manifest 拒绝”按 scope 适用**：`crt_manifest_missing`/`CrtManifest` 检查只对进入 `ModuleScope` 的模块强制；AGERC shim-only 时不要求 03 body/CrtManifest，其 21 导出由 10 按 profile 回答（Implemented/trap），不得用“无 manifest”把 AGERC 当不存在或默认 stub（A29/D13）。
- **根/闭包缺失的处理**：根集合为空、启动表形状不识别、导出缺 ABI、跳转表目标不在入口/不可达、代码重叠、EH chunk 被当正常入口等，都在生成期报错（`[01 §5.1]`、`[02 §5.1]`），不靠 `--verify` 后补。

### 2.4 工具链/编译能力的识别（配置期探针）

每个 `BuildConfig` 在 configure 阶段跑**小型编译探针**（不启动游戏）：

| 探针 | 要识别什么 | 失败时 |
|---|---|---|
| `T-COMPILER` | 编译器 ID/版本/目标三元组、C++20、链接器/PDB/dSYM 能力、必要的运行库、host C++ varargs 支持（`wsprintfA` host-varargs 例外） | 不支持 ⇒ 配置失败（exit 2 类），不自动换编译器 |
| `T-FP` | `a*b+c` 不生成 FMA；`-ffast-math`/`/fp:fast` 未启用；`sizeof(long double)` 记录（生成源禁止依赖）；`double` 运算未被重排；**覆盖生成 TU 与 09 helper/runtime 编译单元**（L6） | 标志不安全 ⇒ 配置失败；探针结果记录 |
| `T-EH` | Full：try/catch/RAII/unwind 元数据可生成、可展开；普通 Stage0：生成样例无 C++ EH landing pad/异常处理器（平台 unwind 元数据可存在）；S0-6B 单函数/TU 子配置单独检查 | Stage0 无法关闭 host EH 语义 ⇒ Stage0 配置失败，不退回 Full；Full 不支持 host EH ⇒ 配置失败 |
| `T-RTTI` | 关闭 host RTTI 时生成样例可编译/不生成 typeinfo；**08 已定 host RTTI off + 符号检查**（`__RTtypeid`/`__RTdynamiccast`/`_ZTI`/`typeinfo for` 等无泄漏）；开启仅显式例外且仍须无泄漏检查 | 与生成源约束冲突/符号泄漏 ⇒ 失败 |
| `T-PROBE` | 大帧会生成 `__chkstk`（win）/`___chkstk_darwin`（mac）——与 W3 联动 | 05/12 归因；不据此外推 |
| `T-SOURCE` | 生成样例无平台 `#if`/intrinsics/`long double`/宿主指针；源约束检查可用；生成头区分 guest-varargs（`g32 arg_area`/`va_list`）与 host-varargs（`wsprintfA` 例外）；**T1 静态 IAT 调用生成直接 host 调用，不得出现 `lookup_fn32`/IAT load/invoker 链；IAT 绑定按需（data read/取址/未折叠 unknown indirect）**；**生成 ABI/行为选择代码不得以 guest 函数 EA/名称为条件**（白名单：外部目录数据/函数表与 `AbiFacts` 数据/显式批准或 override/诊断） | 生成源违规/身份条件违规 ⇒ 构建失败 |
| `T-LINK` | 函数表引用的函数不被裁剪；生成函数符号可见；map/debug 信息（可选）可产 | 链接失败/被裁剪 ⇒ 构建失败 |

- **记录**：`build_config.json` 记录编译器版本、目标、有效 flags、探针结果、生成器版本、`build_type`；`gen_manifest.json` 记录生成相关输入/输出 hash。版本不是“固定到某一补丁”，而是“记录 + 变更后重跑探针/验证”。
- **禁止**：用环境变量/命令行 `--exe` 换生成源；用未记录的自由 `extra_flags` 改变语义；静默回退到另一编译器。自由 flags 若允许（例如调试），必须显式记录在 `build_config.json` 并受生成源约束检查。

### 2.5 验证输入的识别

- **已知路径**：以 `saves/README.md` 的存档为素材，以老路径文档/路由作为**路径步骤线索**（不是运行期合同）；新路径定义入库为 `<path-spec>`（见 §6.5）。路径只选“已知/可复现”者；不新造 `saves/` 内容（AGENTS §9）。
- **探针**：按类别（指令/ABI/memory/栈线程/EH/FP/loader/shim）登记；每个探针是改动面的具名回归，不是整机 oracle。
- **两端实验**：W1–W17（`[stack-arena §1.4]`、`[05 §6.4]`）、P0-1..P0-4（`[07 §8.2]`）；它们的输入/断言/结果 owner 是 05/07，12 只接入 harness/记录。
- **缺失/不在场**：缺存档/缺资产/缺 win64 机 ⇒ 验证项状态是 `blocked/not_run`，**不是 pass**；缺文件不能伪装成 skip 绿。`saves/README` 的 load-save 缺档会显式失败，验证沿用这个口径。

### 2.6 误判 / 歧义 / 缺失的统一动作

| 情形 | 动作 |
|---|---|
| 输入 PE 解析失败、sha/entry/基址与 pin 不符、模块集不一致 | 构建失败；打印两侧字段；不生成可运行产物 |
| 模块/函数/指令/ABI/EH/FP/CRT 任一元数据缺失或冲突 | 构建失败；`Diagnostic` 带 stage/owner/code/EA/原因（§5） |
| 根/闭包有可达函数无法生成 | 构建失败；列函数/EA/形态/原因；不跳过 |
| 闭包外函数无 ABI/未生成 | 允许 `TrapOnly` 表项（带 reason）；运行期调用即 trap；不可达/未生成不算“已经支持” |
| 生成源违反约束（host 指针/long double/intrinsics/`#if`）；ABI/行为选择代码以函数 EA/名称作条件（白名单外） | 构建失败；指出文件/行/EA/名字；生成表/`AbiFacts`/T4Approval/外部目录数据是允许的来源，不得写成身份条件 |
| T1 静态 IAT 调用仍走 `lookup_fn32`/IAT load/invoker；必需 IAT 物化缺失；`IatSlotPlan` 与 01/02/03 不一致；`wsprintfA` 7 个 IAT 点未全折叠或未报告残留非调用读 | 构建失败/报告；报告调用点/槽/目标/分类；**`CallOnlyFolded` 且无数据读 → 无值/无表/无写槽是正确状态，不把未写判错**；7 点作为验证读数 |
| 生成器输出缺失/被改/与清单 hash 不符 | 构建失败（不发布、不链接旧文件） |
| 工具链能力不足 | 配置失败（exit 2）；不自动换工具链 |
| `ModuleScope` 与 manifest/10 答案不一致；AGERC in-scope 缺 03 根或 shim-only 缺 10 answer | 构建失败；点名字段/模块；不默认 stub（A29） |
| `GuestEnvProfile.fls_exports` 与 catalog/05/11 登记不一致；默认 profile 缺 4 个 `Fls*` | 构建失败；`AbsentXp` 必须是显式变体并登记差异（A10） |
| 08/10/11 manifest/catalog/route 缺失或不完整（`RttiModuleManifest`/`ExceptionPtrSiteTable`、`ShimCatalog`/`ShimDecl`、`CrtManifest`/`CrtResolvedTable`/`CrtRoute`） | 构建失败；不静默省略；不默认 T/stub（A18/A31） |
| 合成 `guest_fn32` 重复/越界/与镜像/栈/句柄值域冲突；01 IAT 与 10 catalog 不一致 | 构建失败；唯一性/值域/同值校验（A11） |
| `Mode`/`CheckPolicy`/07 `FaultPolicy`/04 helper 选择不同投影 | 构建失败（配置/模式合同） |
| T4 站点未批准/字段缺失/重复/ABI 不符；T2/T3 运行时 ABI/tag 不匹配被自动降级为 T4 | 构建失败；报告 T4 候选/批准状态；有期望 ABI 走 T3 typed trampoline（不匹配 trap/abort），ABI 未知走 T5/trap；默认 T4Approval 清单为空（A33） |
| `wsprintfA` host-varargs 可见点/arity/固定槽/顺序/**按需** IAT 绑定/`wsprintfA_fn32`/表标记（`host-varargs`，非固定 `InvokerFn`）不符；guest varargs 被误标 host | 构建失败；以 68 点（61 direct+7 IAT）、arity `0:16/1:31/2:17/3:2/4:1/7:1`、A7/A24 合同为门；guest varargs 622（6/252+365+5），`_sprintf_s`/`_printf` T（A35，不调用 FormatService）；guest 6 个/252 点仍 guest `arg_area`/`va_list` |
| 验证输入缺失或实验未运行 | 记录 `blocked/not_run`；不作为通过证据 |

### 2.7 需要各模块提供的元数据（12 的输入合同）

| 元数据 | owner | 12 用途 |
|---|---|---|
| 模块清单：名称、guest 路径、sha256、entry、image_base、SizeOfImage、导入/导出、初始化/atexit 表、`in_codegen_scope`、`ModuleScope`、`GuestEnvProfile`/`fls_exports`、`code_pin_required` | 01 | 输入 pin、起点/根、profile/FLS pin、运行时启动读数、模块表 |
| 函数入口集合/owner/别名/shared chunk/函数表状态；ABI 签名/变体/调用点解析/间接目标；`AbiFacts` 消费结果；`ModuleFnDesc`/`register_module_functions` 唯一根路径（01 `FunctionRoot`→`ModuleFnDesc` 1:1；不含 ABI/`guest_fn32`）；T2/T3/T4/T5 分类结果、`T4Approval` 候选/批准清单；host-varargs 入口标记（`wsprintfA` 等 A7 例外；仅物化时建表项；当前无 `wsprintfA` FnTableEntry）；合成 `guest_fn32` 分配/唯一性 | 02 | 生成声明/表、闭包、strict 检查、ABI/T4 报告、合成值唯一性/pin、host-varargs 表项校验 |
| 指令/CFG/基本块/区域、`FramePlan`、`AbiFacts`、`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC 映射源、helper 调用点、trap 站点、生成估计、T4 已批准站点/调用分类 | 03 | 生成源/结构、GenUnit 预算、诊断映射、故障站点/状态表、T4 站点只对批准项生成 |
| `EhFunctionPlan`/`Stage0Manifest`/`FuncletPlan`/`CleanupCall`/`Seh4FramePlan`；`NormalExitSpecialOverride`；`StartupExceptionPtrRoute` 派生 | 06 | Stage0/Full 生成、模式合同、正常退出/启动对象模型验证 |
| `FpPlan`/`FpIdiom`/`MathEntry`/`FpDeviation`/`CpuFeature`（含 `IsProcessorFeaturePresent(10)` 唯一值） | 09 | 生成 helper 调用、编译合同、偏差清单、CPU 特征 pin/读数 |
| `CrtManifest`/`CrtEntry`/`CrtRoute`/`CrtAbi`/`CrtCallRequirement`/`CrtResolvedTable`/`CrtCallOverride`；`_sprintf_s`/`_printf` route=T（A35）、guest varargs 622（6/252+365+5）；`FormatService` host 槽/`va_list`（只服务 wsprintfA 等 host-owned）；替换库/`__CxxThrowException` 等治理 | 11 | 生成/链接/编译选项、route/ABI 校验、`MathEntry`→`CrtRoute`、A35 路线与 622 计数校验 |
| `ShimCatalog`/`ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec`/`GuestEnvProfile`/`ShimEntry`；`wsprintfA` host-varargs 声明/68 点/arity/固定槽/**按需** `wsprintfA_fn32`（当前无值/无表项）；回调/动态目标/异常围栏 | 10 | 生成 catalog/headers/wrappers、链接、`guest_fn32` 表、host-varargs 入口表项（仅物化时）/调用 lowering、边界隔离 |
| 内存/栈/线程/TLS/PTD helper 接口；`Mode`/`CheckPolicy` 的 checked/unchecked helper；`FaultRecord`/`FaultSink` | 04/05 | runtime 目标、检查策略、验证 harness |
| `RttiModuleManifest`/`ExceptionPtrSiteTable`/`RttiRuntimeSite`/`StartupExceptionPtrRoute`；host RTTI off/符号检查；`type_match` | 08 | RTTI/exception_ptr 清单/pin、构建检查、探针 |
| `FaultRecord`/`GuestExceptionView`/`FaultPolicy`、退出码/日志字段、平台捕获库、PC 范围需求 | 07 | runtime 库、退出码/日志、P0/P0 相关实验；`Mode` 同投影 |


### 2.8 生成器边界：设计/分析 vs 生成

- **设计/分析阶段可以人工分析**：可以人工读代码、决定采用哪些支持形态、哪些 ABI/arity/FP 宽度/行为需要特判；但结论**必须落成**（a）按形态/目标类别/元数据判定的通用规则，或（b）本模块/owner 的**分析输出数据**（`AbiFacts`/函数表/`FpPlan`/`EhPlan` 等），或（c）带 EA+理由+证据的显式 override/批准清单，或（d）外部契约目录（10 `ShimCatalog`/11 `CrtManifest`）。**禁止**把人工结论写成生成器里的 `if (fn_ea == X)`/`if (fn_name == "sub_...")` 来选择 ABI/arity/FP 宽度/行为。
- **生成阶段规则**：生成阶段的身份感知只允许四类：
  1. **外部 PE import/export/shim/CRT 契约**（10 `ShimCatalog`/`ShimDecl`、11 `CrtManifest`/`CrtEntry`/`CrtAbi` 等）：名称/序号/ABI/arity 是外部契约数据，由目录提供；生成器读表，不硬编码；
  2. **模块根/函数表数据**（01 `FunctionRoot`/`ModuleFnDesc`、02 `FunctionEntry`/`AbiFacts`、函数表项）：身份是通用分析输出数据，不是生成器条件分支；
  3. **显式批准/覆盖清单**（`T4Approval`、ABI override 等）：必须是带证据的显式数据；未批准的 T4 站点 → 构建失败（A33）；override 缺证据 → 失败；
  4. **诊断/日志 site EA**：可记录/显示身份，但**不得**用来选择 ABI/arity/FP 宽度/行为。
- **例子**：`sub_4D3DA0` 人工分析得出某种 ABI/arity 结论，只能固化为通用 ABI 分类规则/`AbiFacts`/显式 override 数据，不能固化为生成器里的函数名/EA 分支；`wsprintfA` 是外部 shim/CRT 契约 + host-varargs 例外，其 68 个可见点/arity 分布是**验证读数**，不是生成器常量；生成器不得写“名字是 wsprintfA 就 7 参/固定 arity”。
- **生成物扫描**：对生成的**ABI/行为选择代码**（分支/switch/条件表达式）检查是否存在以 guest 函数 EA/名称为条件的静态选择；允许函数名/EA 出现在注释、符号名、函数表数据、外部 API 目录数据和诊断字段中，但不得作为选择 ABI/arity/FP 宽度/行为的条件。白名单外的命中 → 构建失败并指出生成文件/位置/EA/名字/规则；报告供 review。


### 2.9 IAT T1 直调与按需绑定

- **输入/分类**：01 提供 import descriptor/槽集合/`binding table`（`slot_ea → target/ABI/合成值`）；02 提供静态 target 的 `FunctionEntry`/`AbiId`/`HostVarargs`（若物化则 host-varargs 入口不套固定 `InvokerFn`；当前无 `wsprintfA` FnTableEntry）；03 提供每个调用点的 T1/T2/T3/T4/T5 分类与折叠结果（direct/IAT-load→call/unknown indirect）。12 只消费/验证，不重新解码 guest。
- **T1 生成**：T1 静态 IAT 调用（`call [IAT]`、`mov reg,[slot]; ...; call reg` 的静态折叠、import thunk）生成**直接 host 函数（10 shim/11 CRT 实现）调用**；调用点不得出现 `lookup_fn32`、IAT load、`invoker` 链。未知/动态间接目标仍走 02/03 的查表/typed trampoline/T5 路径，不冒充 T1。
- **IAT binding 按需**：
  - **需要物化/写 IAT**：guest-visible 数据读（如 `mov reg,[slot]` 作为值）；IAT 槽地址被取用/作回调；调用点未被折叠且运行期可能读取槽值（未知间接）。此时 03 的 `IatSlotPlan` 为 `DataRead`/`AddressTaken`/`UnknownIndirect`/`IatWrite`/`Mixed`，`materialize_value=true`；02 可按 `materialize_entry` 建表。
  - **可省略**：所有调用点已折叠为直接 host 调用，且没有数据读/取址/未折叠未知间接；此时 `IatSlotPlan` 为 `CallOnlyFolded`、`materialize_value=false`、`materialize_entry=false`，**不生成合成值/不建表项/不写 IAT**。省略必须进确认清单/报告，不能声称已绑定；**但不得把这种未写判错**。
  - 01 按 `IatSlotPlan.materialize_value` 写槽；02 只按 `materialize_entry` 建表；10/11 的外部契约不因省略而改变。`IatSlotPlan` 由 02 定义、03 填、12 校验、01 消费。
- **当前样例/验证读数**：`wsprintfA` 68 个可见点（61 direct + 7 IAT）当前全部 T1 折叠、无调用外 IAT 读/取址 → **当前不生成 `wsprintfA_fn32`、不写 IAT 槽、不建 `wsprintfA` FnTableEntry**；`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 保留，`FnKind::HostVarargs`/表项只在未来 address-taken/未知间接需要时物化。检查 7 个 IAT 点是否全折叠/是否残留非调用读；当前应全折叠且无数据读/取址，验证应允许/期望无值/无表/无写槽，不将“未写”判错；7 是验证读数，不是生成器常量，生成器按 03 分类和数据，不按函数名/EA 决定。
- **门/扫描**：`T-SOURCE`、生成物扫描、构建门检查 T1 IAT 调用点“无意义中转”（仍有 `lookup_fn32`/IAT load/invoker）、必需物化缺失、全折叠/无数据读时省略状态/无表项、残留非调用 IAT 读报告，以及 12 与 01/02/03 的 `IatSlotPlan` 一致；`CallOnlyFolded` 且无数据读时**无值/无表/无写槽是正确状态，不判错**；命中真正违规才失败/报告（§6.2/§6.3）。

---

## 3. 生成 / 运行期设计

### 3.1 管线总览（分析 → 生成 → 宿主编译 → 链接 → 运行）

```text
configure
  └─ 读 BuildConfig；T-* 工具链探针；输入 pin 校验；生成器协议版本检查
generate (一次分析，不重复 closure pass)
  ├─ 01 模块/manifest/根
  ├─ 02 函数发现/ABI/表/间接目标
  ├─ 03 解码/CFG/结构/IR/helper 站点
  ├─ 02/03 T4 候选 + T4Approval 清单（默认空；未批准/无效 → 构建失败；T2/T3 不自动 T4）
  ├─ 01 IAT/import + 02 静态 target/ABI + 03 T1 调用折叠 → IAT binding 计划（required/omitted；T1 直接 host）
  ├─ 06 EH/SEH 计划（Stage0 保/弃 / Full 元数据；NormalExitSpecial）
  ├─ 08 RTTI/exception_ptr manifest（RttiModuleManifest / ExceptionPtrSiteTable）
  ├─ 09 FP/数学/fenv 计划（MathEntry / CpuFeature）
  ├─ 10 shim catalog/headers（ShimCatalog / ShimDecl / COM / 回调；host-varargs 契约：wsprintfA 68 点；当前全折叠无 FnTableEntry）
  ├─ 11 CrtManifest/CrtResolvedTable（CrtRoute / CrtAbi / CrtCallRequirement）
  └─ 12 闭包/GenUnit/ModuleScope 规划 → 生成头/源/表/pin/清单/报告
compile/link
  ├─ 生成 TU（host C++ 编译器；Stage0/Full 编译模式）
  ├─ runtime 库（guest-facing helper / host/platform / shim；模块实现）
  └─ 产品 <app> / 验证 <validate>
run
  └─ 启动 pin 校验 → 装载模块 → 执行生成函数/表 → trap/terminate 或正常退出
```

- **一次分析**：闭包/覆盖门与生成在同一趟完成（参考旧 `--closure-gate` 的“不另跑一次相同分析”原则），不再设单独的 closure 检查流程；分析结果各模块只读。
- **生成源不参与分析**：生成器只读模块计划/共享 IR；可用独立的 build-time 库（解码/模型）但**不链接产品 shim/runtime 的运行时状态**（避免生成器依赖产品界面/线程）。旧 `lift-build` 的分离思路可复用，内容重写。
- **CMake 的角色**：CMake/Ninja 负责编译/链接依赖与目标；12 的 `BuildGraph` 是逻辑可审计图（写 `build_graph.json`/报告），不替代构建系统。

### 3.2 `BuildGraph`

`BuildGraph` 是生成/验证编排的**数据化 DAG**（仅构建期使用），节点输入/输出用内容 hash 标识，用于：

- 校验依赖完整（模块/函数/指令/EH/FP/ABI/helper/工具链）；
- 增量/复现判断（生成内容相同的节点不重写；编译由 CMake 按 mtime/hash 判断）；
- 失败定位（失败在哪个 stage/哪个输入；不把下游缺失说成上游错误）；
- 报告（生成清单里附节点/输出 hash；不是运行期依赖）。

节点类别（建议）：

| 节点 | 输入 | 输出 | 失败行为 |
|---|---|---|---|
| `PinModule` | PE 文件、pin | 校验结果 | 不符 ⇒ 构建失败 |
| `ExtractModule` | PE | module manifest | 失败 ⇒ 构建失败 |
| `Discover/Abi` | PE+manifest+`ModuleScope` | 函数/ABI/`AbiFacts`/根/表/合成值 | 失败 ⇒ 构建失败 |
| `AnalyzeIr` | PE+函数 | CFG/IR/结构/helper 站点/`FaultSiteDesc`/`state_thunk` | 失败 ⇒ 构建失败 |
| `PlanEh`/`PlanFp`/`PlanRtti`/`PlanShim`/`PlanCrt` | 分析结果/模块 manifest | `EhPlan`/`FpPlan`/`RttiModuleManifest`/`ShimCatalog`/`CrtManifest`/`CrtResolvedTable` | 失败 ⇒ 构建失败 |
| `PlanT4` | 02/03 T4 候选 + `T4Approval` 清单 | 已批准 T4 清单/未批准报告 | 未批准/字段缺失/重复/ABI 不符 ⇒ 构建失败；T2/T3 不自动 T4；有期望 ABI→T3 typed trampoline，未知→T5/trap |
| `PlanIat` | 01 import/IAT 槽 + 02 target/ABI/HostVarargs + 03 T1 分类/折叠 | T1 直接 host 调用清单、IAT required/omitted 计划、残留非调用读、`wsprintfA` 7 IAT 验证读数 | T1 调用点仍有 lookup/IAT load/invoker ⇒ 构建失败；必需物化缺失 ⇒ 失败；省略未报告 ⇒ 失败；7 点未全折叠/残留读未报告 ⇒ 失败/报告 |
| `PlanUnits` | 函数/生成估计/`ModuleScope` | 固定槽位 GenUnit 分配 | 失败 ⇒ 构建失败 |
| `Emit` | 计划 | 头/源/表/pin/清单/生成 shim catalog+headers+wrappers | 失败 ⇒ 构建失败（不发布） |
| `Compile` | 生成源、配置/工具链 | 对象文件 | CMake 失败 |
| `Link` | 对象、runtime 库 | `<app>` | CMake 失败 |
| `Verify` | 生成物/清单/产物 | 校验报告 | 失败 ⇒ 构建失败/阻断运行 |

- `BuildGraph` 必须是**无环**的；模块间的顺序由依赖而非全局阶段强制。`BuildNode` 的 output hash 是生成物 hash；**schema/版本**在 pin 清单里记录。
- 生成器用 `std::vector<std::string>`/稳定排序，不依赖 `unordered_*` 迭代顺序（`[03 §3.1]` 的确定性要求）。

### 3.3 生成物形态与组织

#### 3.3.1 目录（示意，名字占位）

```text
<new-lift>/out/
  gen/<mode>/<module>/
    guest_decls.h        # 生成的函数声明/ABI 类型/表声明（手写 runtime 头只 include 接口头）
    guest_abi.h          # 02 canonical GuestAbi/AbiId/CallSiteAbi/HostTypeSpec/Invoker 类型；区分 guest-varargs（g32 arg_area/va_list）与 host-varargs（wsprintfA；不套固定 InvokerFn）；10/11/03 共用
    guest_funcs_00.cpp   # 固定槽位的 GenUnit；空槽是合法空 TU
    ...
    guest_funcs_07.cpp
    guest_tables.cpp     # 函数表/ABI 表/（如由 06/08 generated 的表）
    shim_catalog.h       # 由 10 ShimDecl/ComInterfaceDesc/ComClassDesc/CallbackSpec 生成
    shim_tables.cpp      # ShimCatalog 索引/ABI/guest_fn32/导出状态
    shim_wrappers.cpp    # 10 声明的 canonical host wrapper（12 生成；10 实现）
    rtti_manifest.json   # 08 RttiModuleManifest/ExceptionPtrSiteTable 的构建期副本/校验
    t4_approvals.json    # 12 收集/校验的 T4Approval（site/function/owner/reason/evidence/abi；默认空）
    iat_binding.json     # IAT 槽/目标/required-omitted/T1 折叠/残留读/wsprintfA 7 IAT 验证读数
    lift_pin.h           # 编译进产品的 pin（模块 sha/entry/mode/ModuleScope/Profile/schema）
    gen_manifest.json    # 生成输入/输出 hash、计数、单位映射、08/10/11 输入摘要
    gen_report.json      # 诊断/覆盖/closure/route/catalog 账
  build_config.json      # 工具链/有效 flags/探针结果/CheckPolicy（可由 CMake/工具写）
  obj/...                # host 编译器产物
  bin/<app> ...          # 产品/验证可执行
  reports/...            # 可选：link map、host range map、RTTI 符号扫描/验证报告
```

- **模块划分**：每个 guest 模块（AGE、AGERC 等）独立生成目录/头/表/清单；模块集合在 configure 时由输入（01/BuildConfig）确定，增删模块需重配。跨模块调用由 02/01 的函数表/ABI 解析；生成源只依赖已声明的 typed 函数/表，不假设另一模块的 host 符号可见（同模块或 02 已提供跨模块声明的情形除外）。
- **函数级**：一个 guest 函数（含 06 定义的同一函数内 handler/cleanup 区域）是一段 C++ 函数定义（`[03 §3.1]`）；文件名/符号带 EA/函数身份，便于错误定位与调试；生成函数符号/链接属性由 02/03 的 type 合同决定，12 只要求**稳定、可映射回 guest EA**。
- **GenUnit（固定槽位）**：
  - `BuildConfig.units_per_module` 在 configure 给定（初值 8；可由实验/构建时间调整）；每模块生成固定数量的 `.cpp` 槽，**CMake 在分析前即可知道全部输出路径**，不使用 glob/运行期重新 configure。
  - 生成器按函数 EA 排序，用确定性预算（由 03 提供的源码估算或函数字节/指令数估计；可配置上限）贪心填槽；单函数超预算单独成槽；空槽输出合法空 TU（含生成器标识、仅 include 必要头）。
  - 槽位分配只影响并行/增量；**不要求旧 split16，不把分片数当性能/语义判据**。改变槽数会改变源文件边界但不改变程序语义；需重新生成/编译。
- **生成头**：
  - `guest_decls.h` 只含函数声明、ABI 类型、表/描述符声明与必要的 helper 接口头（`lift_rt` 等手写头）；不含实现、平台宏。
  - 函数声明/表变更（函数集/ABI 改变）会使更多 TU 重编译；函数体改动只影响其 GenUnit。头保持稳定以减少无关重编译。
  - 生成头/源文件头注："Generated by `<gen>`；do not edit；input pin；mode；schema"；不写时间戳、主机路径、随机数、环境变量。
- **表**：函数表、ABI/trap 状态表、EH/异常描述符（由 06 提供形状）、FP/CRT 清单表等生成成 C++ 数据（不是 `switch` 入口派发，不是 LLVM IR `lift_table.inc`）；表项指向生成的 host 函数或 runtime 桩。**`wsprintfA` 等 host-varargs 入口**若物化**则在表中标 `host-varargs`（当前全折叠 → 无 FnTableEntry），不能套固定 `InvokerFn`；IAT 槽绑定合成 `wsprintfA_fn32` 为按需（仅数据读/取址/未折叠未知间接时物化，全折叠且无数据读可省略）。** 表由代码维护，runtime 不做 guest 指令解析。
- **pin 头**：编译进产品的常量/数组（模块 sha256、entry、image_base、mode、schema/protocol、生成清单 hash/计数摘要）；运行期启动核对；**不**用运行期读 JSON 来 pin（避免解析器差异/缺文件）。
- **清单/报告**：JSON 为构建/验证/调试用，不进入 guest；生成器不依赖 JSON 运行期解析。`gen_report.json` 同时记录 08/10/11 输入摘要（RTTI/exception_ptr 站点、shim catalog 覆盖、CRT route/ABI 校验）、`T4Approval` 清单/未批准站点、host-varargs 入口（`wsprintfA` 68 点/arity；按需 `wsprintfA_fn32`/IAT；当前无值/无表项/无写槽）和 `ModuleScope`/`GuestEnvProfile`/`CheckPolicy`；计数只作报告/诊断。
- **08 RTTI**：`RttiModuleManifest`/`ExceptionPtrSiteTable` 是构建期输入/验证清单；12 校验 host RTTI 关闭、`___TypeMatch` 走 R(08) 不双实现、RTTI 数据不是函数入口、`StartupExceptionPtrRoute` 派生；不建运行时类型注册表。
- **10 shim**：`ShimCatalog`/`ShimDecl`/COM/回调声明是唯一源；12 生成 C++ headers/tables/wrappers，不手写第二份名单；`AbiId`/`guest_fn32` 由 02 发号，12 校验去重/值域/pin；`GuestEnvProfile`/`fls_exports` 进 pin。
- **11 CRT**：`CrtManifest`/`CrtEntry`/`CrtRoute`/`CrtAbi`/`CrtCallRequirement` 由 11 提供，03 消费生成 T/R/F/S/Abort；12 消费/校验 `CrtResolvedTable`（每个 02 入口有且只有一条）、host symbol/ABI 与 `MathEntry` 输入；不重新定义 route 表。
- **ABI/route 生成头**：`guest_abi.h` 从 02 的 `GuestAbi`/`AbiId`/`CallSiteAbi`/`HostTypeSpec`/`GuestCallFrame`/`InvokerFn` canonical 生成；**guest varargs** 用 `g32 arg_area`（+可选 `slot_count`）；**host-varargs 例外**（`wsprintfA`，10 shim；`_sprintf_s`/`_printf` 已 T，不走 host-varargs）用 host C++ `...`；若物化则函数表 `host-varargs` 入口、不套固定 `InvokerFn`（当前全折叠无表项）；10 `ShimDecl`、11 `CrtAbi`/`CrtCallRequirement`/`CrtEntry` 视图、09 `MathEntry` 全部引用同一 `AbiId`；03 消费 `CrtManifest`；12 校验两端/各模块一致，不生成第二份 ABI 或 route 真源。
- **runtime 库**（手写、按配置编译/链接）：
  - guest-facing helper 库（内存/栈/FP/EH/shared）：由 03/04/05/06/07/09 实现，接口头由模块所有；12 只规定目标/链接/编译合同；
  - host/platform 库（01/10/07 等）：可含平台 API/host 线程/异常捕获，必须与 guest-facing 边界隔离（B8/§3.5）；
  - 具体是一个还是多个静态库由模块实现定 **[待其他模块确认]**；12 要求生成代码只依赖声明的 guest-facing ABI 头，不直接依赖宿主平台头/宿主标准库容器。默认静态链接进产品，避免跨 DLL 传 host ABI；如后续需要共享运行时库，另立设计。
- **不入库**：上述 `out/gen/**`、`out/obj/**`、`out/bin/**`、`out/reports/**`、日志/运行记录原文全部 gitignored；只入库生成器/头/runtime 源/测试/输入 pin/override/路径定义。

| 类别 | 入库？ | 建议落点 |
|---|---|---|
| 输入 pin（模块 sha/entry/基址；或既有 `corpus/assets.json` 资产锁） | **是**（由工具/既有资产锁维护，不手改 hash） | corpus 资产清单或 `apps/<new-lift>/inputs/modules.lock`；生成器只读 |
| 生成策略/override（ABI/EH/FP/CRT 等，带 EA+理由+证据） | **是** | 由 owner 模块提供，如 `apps/<new-lift>/inputs/overrides/`；缺证据 = 构建失败 |
| 已知路径/探针定义、`ValidationPlan`（不含生成物） | **是** | `apps/<new-lift>/validation/`（或等效目录）；不是默认 CTest |
| **closure/根/覆盖报告** | **否** | 生成物：`out/gen/<mode>/<module>/gen_report.json`；旧 `closure.txt` 不作为输入/替代 |
| 生成源/头/表/pin 头/清单 | **否** | `out/gen/<mode>/...` |
| 对象/库/可执行/PDB/dSYM/link map | **否** | `out/obj`、`out/bin`、`out/reports` |
| 运行日志/repro 原文 | **否** | `.tmp/...` 或构建树；文档只留命令+读数摘要 |

#### 3.3.2 生成源的代码约束与可编译性

生成源必须满足 `[03 §3.12]` 与 `[09 §3.12]` 的约束，并在构建期做**生成源 lint**（去注释/字符串后检查）：

- 无平台条件编译（`#if`/`#ifdef` 平台分支）、无平台 intrinsics/汇编、无 `<windows.h>`/宿主平台头；
- 无 host `long double`、无 host `std::` 容器/字符串/线程/分配器作为 guest 对象、无 host 指针进 guest 值；
- 无 `alloca`/VLA/`setjmp`/`longjmp`（guest 动态栈由 05 的 helper 处理，见 `[05 §3.4]`；03/05 的 U12 归属待确认）；
- 无未定义 C++ UB（有符号溢出/未初始化读/越界 host 指针/严格别名违规）；helper 的 UB 边界由 04/09 合同负责；
- 不依赖生成 TU 的静态初始化顺序（guest 初始化由 01/11 执行）；生成表若是静态数据，需有明确初始化时序/无动态构造器（或用 const 数据）；
- 函数/表符号保持可被链接器/表引用，不被宿主编译器优化掉；不靠 LTO 完成语义。
- 生成器输出内含 guest EA/函数/块注释，便于 host 调试/反汇编回溯；不依赖 `.c` 文本。
- **T1 IAT 直调/按需绑定**：T1 静态 IAT 调用点生成直接 host 调用，不出现 `lookup_fn32`/IAT load/invoker 链；仅 guest-visible 数据读/取址/未折叠未知间接需要时物化合成值/写 IAT；全折叠且无数据读可省略。`wsprintfA` 7 个 IAT 点是验证读数，不是生成器常量。
- **生成器 identity-aware 边界**：生成的 ABI/行为选择代码不得用 guest 函数名/EA 作为分支条件选择 ABI/arity/FP 宽度/行为；函数名/EA 可出现在注释、符号名、函数表数据、外部 API 目录数据和诊断字段。允许来源只限：10 `ShimCatalog`/11 `CrtManifest` 等外部契约数据、01/02 的根/函数表/`AbiFacts` 分析输出、带证据的显式 `T4Approval`/ABI override、诊断/日志 site EA。`wsprintfA` 68 点/arity 是验证读数，不是生成器常量；`sub_4D3DA0` 等只是例子。

### 3.4 `BuildConfig`、平台目标与编译合同

#### 3.4.1 配置项（建议）

- `BuildConfig.mode`：`Stage0 | Full`（B3）；`target`：`WinX64Msvc | WinX64ClangCl | MacOsArm64`；`build_type`：默认 `RelWithDebInfo`（优化 + 调试信息），`Debug` 仅调试/探针；`strict`（默认 true）、`lto`（默认 false）、`host_rtti`（默认 false；08 已定 off + 符号检查）、`check_policy`（Auto；由 `Mode` 派生：Full 默认 Checked、Stage0 可 Unchecked；与 07 `FaultPolicy` 同投影，**不再有独立验证专用 `checks` 门**）、`frame_pointers`（默认 false，调试/实验可开）、`units_per_module`（初值 8）、`debug_info`（默认 true）、`module_scope`（01 的显式生成范围）、`env_profile`（`GuestEnvProfile`；默认 `fls_exports=Present`）、`t4_approvals`（`T4Approval` 清单；默认空；A33）、`out_dir`；**没有 IAT 直呼/不直呼开关**，T1 分类来自 03/01/02；IAT binding 按需（required/omitted）。
- 不允许未命名的 `extra_flags` 作为语义配置；确需临时 flags 时必须写入 `build_config.json` 并过 `T-FP/T-EH/T-SOURCE` 探针，责任在配置者。CMake 选项/预设只是这些字段的入口，不是另一套合同。
- **默认编译器**：win x64 建议以 **MSVC（cl，VS 2022 x64）为参考档**、macOS arm64 为 **Apple Clang**；`WinX64ClangCl` 作为可选第二档，必须通过同样探针并记录。最终默认由 lead/用户确认（§8.1）；设计不把旧 `clang-cl` 预设当前提。

#### 3.4.2 有效编译/链接参数（合同，不是自由发挥）

| 项 | win x64（MSVC 参考） | macOS arm64（Apple Clang） | 说明 |
|---|---|---|---|
| C++ 标准 | `/std:c++20`、`/permissive-` | `-std=c++20` | 生成源不含 GNU 扩展；`[03 §3.12]` |
| 优化 | `/O2`（RelWithDebInfo）；Debug `/Od` 仅调试 | `-O2`；Debug `-O0` | 不把优化档当语义；禁止 fast-math |
| 调试信息 | `/Zi` + 链接 `/DEBUG`（PDB） | `-g`（dSYM 可选） | 不把 host 路径/时间写入生成源；生成物 hash 不依赖调试信息 |
| FP 合同 | `/fp:precise`；可执行文件/probe 无 FMA 收缩（`T-FP` 检查）；禁 `/fp:fast` | `-ffp-contract=off -fno-fast-math`；检查无 FMA | `[09 §3.12]`；`[fp-persistent §1.6.1]`；不依赖 host `long double`；**覆盖生成 TU 与 09 helper/runtime 编译单元**（L6） |
| 异常 | **Stage0 生成 TU**：不启用 `/EH*`（MSVC 默认形态，无同步 C++ EH；`T-EH` 确认）；**Full**：`/EHsc`（是否需要 `/EHa` 由 06/07 证明并显式配置；默认不用于生成 TU）；生成 TU 不用 SEH | **Stage0**：`-fno-exceptions`；**Full**：`-fexceptions -fcxx-exceptions` | 见 §3.5；不把 host SEH 作为 guest SEH |
| RTTI | `/GR-`（默认；08 已定 host RTTI off + 符号检查） | `-fno-rtti` | 08 处理 guest RTTI，不用 host RTTI；开启仅显式例外且仍须无泄漏 |
| 变参入口 | 10/11 host wrapper 可用 C++ `...`（`wsprintfA` host-varargs 例外；若物化则函数表 `host-varargs`；当前 68 点全折叠无表项、无 `wsprintfA_fn32`/无写槽）；生成 guest 函数不自行写 host `...` | 同左 | A7/A24；guest 自定义 varargs 仍 `g32 arg_area`/`va_list`；`T-COMPILER`/`T-SOURCE` 记录 |
| 检查策略 | Full 默认显式检查（checked helper）；Stage0 可关；同 07 `FaultPolicy` | 同左 | A19；`Mode` 投影；`check_policy` 不是独立 `MemCheck` 开关 |
| 栈保护 | 平台默认或显式选项；不把 host stack protector 当 guest GS | 同上 | 05/12 记录；host cookie 只防 host 栈破坏 |
| LTO | 默认关；可选 `/GL`+`/LTCG` 仅作为实验配置 | 默认关；可选 `-flto` 仅实验 | **不是前提**；开启需两端实验/包大小/构建时间/确定性验证 |
| 链接 | 不裁剪生成函数/表；保留 `/DEBUG`（若有）；禁止把生成函数当孤儿 | 不裁剪生成函数/表；保留 unwind（Full）；PDB/dSYM 不入库 | 表项引用 + 链接后自检 |
| 警告 | `/W4 /WX` + 项目既有 unused 放行（可复制 `lift_enable_warnings`） | `-Wall -Wextra -Werror` + 同类放行 | 生成源/ runtime 均过；不靠忽略警告 |
| 栈探测 | 默认 `__chkstk`（W3） | 默认 `___chkstk_darwin`（W3） | 不把旧 `__chkstk` 0 符号当新宿主编译器事实 |

- **Stage0 的 `T-EH`**：区分**普通 Stage0** 与 **S0-6B 单函数/TU 子配置**（A30）：
  - 普通 Stage0 生成 TU：不能仅凭“加 `-fno-exceptions`”判断，要检查生成样例的 `.obj`/map/符号——clang/clang-cl 无 `__gxx_personality*`/`.gcc_except_table`/landing pad；MSVC 无 C++ EH 处理器/landing pad（例如 `__CxxFrameHandler*` 相关语言 EH 记录）；**平台 `.pdata/.xdata` 可能仍存在**（ABI/栈回溯/大帧），这不等于 host C++ EH 语义。
  - S0-6B 单函数/TU 子配置：仅该子配置保留最小 host try，单独检查存在且只覆盖该函数/TU；其余 TU 仍按普通 Stage0。
  - 若某工具链无法满足：Stage0 构建**配置失败**（不偷偷改用 Full，也不能生成带 guest catch 的“Stage0”）。
- **Full 的 `T-EH`**：生成样例必须有宿主 unwind/异常表（win64 `.pdata/.xdata`、mac DWARF/LSDA），可 throw/catch 跨函数；生成 TU **不得 `-fno-exceptions`**，不关闭 unwind（不得 `-fno-unwind-tables`；MSVC 不用会去掉异常处理的选项）。`noexcept` 不能放在可能传播 guest 异常的边界/生成函数上（`[06 §3.6]`）。
- **`T-FP` 的覆盖**：生成 TU 与 09 helper/runtime 编译单元都过同一 FP 合同；编译/汇编检查同时针对两者（review-a L6）。
- **`T-RTTI` 的符号检查**：生成对象/可执行/符号表无 host RTTI 符号（`__RTtypeid`/`__RTdynamiccast`/`_ZTI`/`typeinfo for` 等）；08 要求 host RTTI off，开启仅显式例外并仍须无泄漏（`HostRttiLeaked`）。
- **不引入 LLVM IR**：构建期可以复用/选择解码库（例如 Zydis，仅 build-time），但不以 `.ll` 为主产物、不链接 LLVM/Clang 作为代码生成器；host 编译器就是 `BuildConfig` 选定的 C++ 编译器。旧的 `LIFT_AOT_CLANG_FLAGS=-c -O2 -flto`、`split16`、`LIFT_AOT_SHAPE` 不是合同（§7）。

#### 3.4.3 确定性 / 增量 / 可重复

- **生成确定性**：相同输入（PE 字节/pin、override、生成器版本/协议、`BuildConfig.mode`/生成参数、`T4Approval` 清单、host-varargs 声明/68 点/arity）⇒ 生成源/头/表/pin 头/`gen_manifest` **逐字节相同**；与目标平台、编译器、构建路径、时间、环境变量无关（`target` 只影响编译/链接，不影响生成；`build_config.json` 可记录 target/编译器）。排序稳定（EA/名字）；格式化固定（十六进制宽度/换行）；不依赖 hash 容器迭代顺序。
- **生成物自检**：生成器在同一次运行内对输出内容计算 hash，写进 `gen_manifest.json`；独立模式 `<gen> --verify-generated <dir>` 只读校验（文件存在/大小/hash/清单一致性/单位映射）。缺件/多件/被改 ⇒ 非零失败（类似旧 `--verify-split` 的自检思路，schema 全新）。
- **增量**：
  - 生成器用“内容比较后替换”（write-if-changed）：字节不变不更新 mtime；变了的文件才触发相应 TU 重编译。
  - CMake 依赖：生成目标依赖 PE、override、生成器可执行文件、生成器 schema/协议；生成 `.cpp` 作为产品 target 的源，模式专用目录（`gen/<mode>/...`）防止 Stage0/Full 串用；不使用 `file(GLOB)` 决定源列表；生成 header 是必要依赖。
  - 构建目标必须把生成步骤挂在编译之前；不要重复旧 `EXTERNAL_OBJECT TRUE` 的 stale-object 陷阱（旧 `src/gen/CMakeLists.txt` 的教训：显式依赖/order-only 目标；新设计用生成 `.cpp` 作为正常源文件并保证其生成规则在编译图中）。
- **可重复**：生成源/manifest 可重复；**不承诺目标文件/可执行文件跨机器/跨工具链逐字节相同**。编译器版本/路径/调试信息可能进入二进制；记录 `build_config` 即可；pin 只核对 guest 模块字节和编译期常量，不核对 host 二进制 hash。
- **构建树/不新建**：默认 `apps/<new-lift>/out` 一棵树（`out-user` 若保留体验产物，按旧口径只给人用）；同一轮/同一 agent 不新建 `out-<名字>`；Stage0/Full 切换在同一棵树重配/重建（生成目录按 mode 分开，但对象/产品档位会重建）；若确需同时两套配置，固定树名由 lead 决定，不在每个切片新开树。
- **产物规模/构建时间是观测项**：写进验证记录（命令/平台/日期/读数），不作为固定常数或 README 状态（AGENTS §10）。
- **工作树**：若存在多棵可写工作树（AGENTS §14），每个树各自一份 `out`/`node_modules`（CMake 缓存含绝对路径），不跨树共用构建树；验证记录注明工作树/commit。

### 3.5 Stage0 vs Full 的构建形态

| 面 | Stage0 | Full（完整集） |
|---|---|---|
| 生成 guest TU 的 host C++ EH | **关闭**（能用则 `-fno-exceptions`；MSVC 不启用 `/EH*`）；无 guest landing pad/catch/cleanup | **开启**（`-fexceptions`/`/EHsc` 等，按 06 形状）；host try/catch/RAII/unwind |
| host unwind 元数据 | 不**依赖**；平台 ABI/栈回溯可能仍生成；不得有 host C++ EH 语义 | 必需；生成帧必须可被 host unwinder 穿过（win64 表驱动，mac DWARF/Itanium） |
| 正常帧/清理 | 保留：标准 EH/`__EH_prolog3*`/`__SEH_prolog4`/共享 cleanup/正常析构/启动对象模型（`[06 §3.1]`） | 同 + 异常路径 landing pad/cleanup/catch |
| guest throw | `__CxxThrowException` 本体桩 + terminate（`[cost-eh §9.3]`）；不进入 guest catch | 06 的 host throw/搜索/catch/类型匹配/cleanup；未捕获走 terminate |
| 硬件 fault | 07 最小捕获 → 日志 + exit 3（接受裸崩溃的成本选项见 `[cost-eh §9.6]`，但构建不假装有恢复） | 07 完整桥/06 SEH4/translator（按最终范围） |
| 宿主库异常 | 生成 TU 无 EH；guest-facing helper `noexcept` 化/不抛；平台/shim 内部 catch 围栏 → host fatal exit 4（绝不进 guest catch） | guest 异常可穿过 guest 帧/host shim 帧（06/10 合同）；宿主内部异常仍围栏 → exit 4；guest `catch(...)` 不接 host 内部异常 |
| host RTTI | 关闭（08 要求 + 符号检查） | 关闭（08 要求 + 符号检查；guest RTTI 走 08/手写匹配；开启仅显式例外并仍须无泄漏） |
| SEH 接口 | 不需要宿主 SEH 语义；07 可用平台 fault 捕获（内部） | 07 的平台 fault/SEH/VEH 实现 + 06 SEH4 翻译（搜索先于展开，A1）；**不把 host SEH 当 guest SEH** |
| 显式 fault 检查 | 可关（默认 unchecked/terminate；`Mode` 投影） | 默认 checked（Full）；`Mode`↔07 `FaultPolicy`↔04/03 helper 同投影（A19） |
| 启动 exception_ptr / 正常退出 | 由 08/11 `StartupExceptionPtrRoute`（默认 Keep）与 06 `NormalExitSpecialOverride` 决定；S0-6A/B 待决；S0-6B 仅窄 EH 子配置 | 同一 route/override；正常退出 catch/清理（A12/A13） |
| 构建产物/清单 | `eh_mode=stage0`；含 terminate 桩/保弃清单 | `eh_mode=full`；含 EH/SEH 元数据与 host 依赖 |
| 运行期切换 | 无 | 无 |

- **Stage0 的 host EH “表”问题**：生成 TU 不需要 C++ EH 表/landing pad；不能因为平台（win64）仍为 ABI/调试生成了 `.pdata/.xdata` 就误以为“Stage0 依赖 host EH”。检查判据是“无 host C++ EH 语言级 landing pad/异常处理器”与“guest throw/fault 直接 terminate”，不是“目标文件里没有任何 unwind 表”。
- **空/缺失的 Full 依赖**：Full 需要 host EH/unwind/SEH 接口；若编译器/平台探针不满足 ⇒ 构建失败；不得用 Stage0 的 terminate 桩冒充 Full，也不得把 `eh_mode=stage0` 产物标成 Full。
- **模式切换（构建期）**：
  - 配置 `-DLIFT_MODE=stage0|full`（或等价 `BuildConfig.mode`）；生成器收到同一 mode；生成清单 `eh_mode`/pin 头 mode 与它一致；不一致在 configure/生成/链接自检任一环失败。
  - runtime 库按 mode 编/链：Stage0 **不应链入负责 guest EH 搜索/展开/类型匹配的运行时**（如 `__CxxFrameHandler3`/`RtlUnwind` 等；生成阶段若引用它们 = 配置/生成错误）；保留的正常清理/`__ExceptionPtr` 启动对象模型等 guest 翻译代码仍按 06 §3.1 存在。Full 的 EH runtime 必在。
  - **测试切换**：同一保存路径/探针分别在两套构建上运行；记录预期差异（见 §6.6）；不要求一个二进制内双模式；不在运行期按环境变量改 mode。
  - 若同时需要两套：建议顺序重配/重建（同一 `out` 的一棵树）并在每次运行记录里写清 mode、编译器、清单 hash；两套并存的构建树名/是否允许由 lead 定（§8.1）。生成目录按 mode 分开避免串用。
- **正常退出 S0-6**：Stage0 若不做特判，正常退出在 `0x4123C4` 的 throw 走终止（记录为 S0-6A 偏差）；若做 S0-6B（特判/最小 host try），其生成的 host EH 形状必须按 06 设计显式配置（默认无 host EH 的 Stage0 中只允许显式的窄 EH 子配置/单函数单元），不能悄悄给 Stage0 生成整套 EH/SEH。此点待 06/用户裁决，12 只保证两种构建都能表达/验证（§8.1）。

### 3.6 启动、pin 与运行期执行

- **启动顺序**（12 的构建合同，具体装载归 01/04/05）：程序启动 → 读编译期 pin 常量（模块 sha/entry/image_base、mode、`ModuleScope`、`GuestEnvProfile`/`fls_exports`、schema/protocol）→ 定位/读取 guest 模块文件 → 校验 pin → 映射/装载 → 初始化 arena/TEB/线程 → 执行 entry。pin 失败必须在写 guest 内存前（`[01 §0 L10]`、旧 pin 原则）；启动/pin/配置失败 exit 2（01 负责；07 合同含 2 归属；A28），不降级。
- **输入源身份**：产品不提供 `--exe`/环境变量替换执行源的路径（旧 AOT 的 `--exe`/环境变量只是诊断口径，不能换成另一份 PE；`[AGENTS §12.5]`）。guest 模块路径由配置/安装根决定；选择另一份文件会因 pin 不符被拒绝。运行期 pin 字段至少：模块名、sha256、entry、image_base、mode（编译期）、`ModuleScope`、`GuestEnvProfile.fls_exports`、`StartupExceptionPtrRoute`/`NormalExitSpecialOverride`（若影响启动/退出）、`FaultPolicy`/`CheckPolicy` 对应值、`T4Approval` 摘要、host-varargs/**按需** `wsprintfA_fn32`/IAT 绑定摘要；AGERC 等 guest DLL 的 pin 同理（缺文件/哈希不符的 guest 可见错误语义由 01/10 决定，见 `[01 §5.2]`）。合成 `guest_fn32` 的唯一性/值域/表由 12 校验并进清单摘要（A11），运行期不重新发号。
- **生成物存在性**：产品构建**不生成“没有生成物也能跑”的 stub 产品**（不接受旧 AOT 的“缺生成物 → 运行时 exit 1”形态）。若环境缺生成源/工具链，构建直接失败；仅工具/测试构建可以显式排除产品 target（配置里写清，不产出假产品）。
- **函数表/注册**：生成函数由生成的函数表/入口表引用；运行期只做查表/动态注册；函数表 miss、中段入口、错误 tag、未生成/未注册 → 02/07 的 trap（exit 3）。**T1 静态 IAT 调用直接 host 调用，不出现 `lookup_fn32`/IAT load/invoker；IAT 绑定按需（required/omitted）**；**T2/T3 运行时 tag/ABI 不匹配不得落到 T4**：有期望 ABI → T3 typed trampoline（不匹配 trap/abort）；ABI 未知 → T5/trap；T4 只对 `T4Approval` 批准的站点生成。若物化则 `wsprintfA` 为 `host-varargs` 表项、不经固定 `InvokerFn`；当前 68 点全折叠，无 `wsprintfA` 表项。run 时不重新解析 PE 函数/指令来补表（装载模块清单除外）。
- **函数符号/Debug**：manifest 中保留 `host symbol ↔ guest EA` 映射（调试/PC 归因）；运行期日志的 `guest_ea` 来自构建期映射/生成的站点表，不依赖运行时反汇编。`07` 所需的 host 代码范围/PC→guest 映射由 12 的构建产物（link map 或生成范围表）+ P0 决定；精度要求是 P0/07 的事项，12 不先承诺“精确到指令”。

### 3.7 与两端/宿主库相关的构建落点

- **生成源同一份**：`guest_decls.h`/`guest_*.cpp`/表/pin 头的生成结果在 win/mac 完全相同（hash 可比）；平台差异只在 runtime/helper 实现和 flags；若某模块要求 target-specific 生成（例如某个平台特有 helper），必须作为显式接口/清单字段出现并由评审，不允许生成源里手写平台分支。
- **宿主编译器/库**：Windows 参考 MSVC，macOS Apple Clang；vcpkg/包管理仅用于第三方依赖；构建期工具不得把 LLVM/Clang 作为必需依赖；如果使用 Zydis 等解码库，它只在 build-time 目标/工具链，不进 runtime（其许可证/版本 pin 记录）。
- **运行时/平台库**：host shim/COMs 等实现（10/11/01/05/07）链接进产品；guest 代码只见 32 位 handle/值；生成 TU 不直接依赖平台库头。host 库异常围栏与自定义线程的实现可参考旧代码（D10），但接口由对应模块按新方案给。

---

## 4. 数据模型与跨模块接口

### 4.1 核心数据结构（建议；最终字段名由实现定）

```cpp
enum class Mode : uint8_t { Stage0, Full };

enum class PlatformTarget : uint8_t {
  WinX64Msvc,      // 参考档（待 lead 最终确认）
  WinX64ClangCl,   // 可选档，须同探针
  MacOsArm64       // Apple Clang
};

enum class ArtifactKind : uint8_t {
  Pin, Manifest, GeneratedHeader, GeneratedSource, GeneratedTable,
  ShimCatalog, ShimHeader, ShimWrapper,
  RttiManifest, CrtRouteTable,
  Object, StaticLib, Executable, LinkMap, Report
};

enum class CheckPolicy : uint8_t {
  Auto,       // 由 Mode 派生：Full -> Checked，Stage0 -> Unchecked（可显式覆盖为 Checked/Unchecked）
  Checked,    // Full 默认；显式 fault 检查（04 checked helper + 03 站点）
  Unchecked   // Stage0 默认/可关；trap/terminate
};

struct T4Approval {              // A33：12 构建期收集/校验；默认清单为空
  uint32_t site_ea;              // T4 调用点 EA
  uint32_t function_ea;          // 所属 guest 函数 EA
  std::string owner;             // 审批负责人
  std::string reason;            // 为什么允许 T4
  std::string evidence;          // 证据/报告锚
  AbiId abi_id;                  // 02 的期望 ABI（T3 相同语义；T4 不要求 target 等于该 tag）
};

struct BuildConfig {
  Mode mode;
  PlatformTarget target;
  std::string build_type;        // RelWithDebInfo（默认）/ Debug
  std::string compiler_id;       // msvc / clang-cl / apple-clang
  std::string compiler_version;  // 探针记录
  bool strict = true;            // 可达闭包 ABI/覆盖冲突 => 构建失败
  bool lto = false;              // 默认关；可选实验
  bool debug_info = true;
  bool host_rtti = false;        // 生成 TU 默认关（08 已定 + 符号检查）
  bool frame_pointers = false;   // 调试/实验；非语义
  CheckPolicy check_policy = CheckPolicy::Auto; // 由 Mode 派生；与 07 FaultPolicy 同投影（A19）
  ModuleScope module_scope;      // 01 的显式生成范围（AGE 恒在；AGERC 可入/可出；A29）
  std::string env_profile;       // 01/10 的 GuestEnvProfile id/hash；默认 fls_exports=Present
  std::vector<T4Approval> t4_approvals; // A33；默认空；未批准 T4 站点 ⇒ 构建失败
  uint32_t units_per_module = 8; // 固定槽位（BuildConfig 可改）
  std::string out_dir;           // 构建树
  // 额外 flags 不在此处开放；确需时须写 build_config.json 并过 T-* 探针
};

struct ModulePin {
  std::string guest_name;        // 例如 "AGE.EXE" / "AGERC.DLL"
  std::string guest_path;        // guest/VFS 路径（输入定位）
  std::string sha256;            // 64 hex
  uint32_t entry_rva;            // 或 entry EA；由 01 统一口径
  uint32_t image_base;
  uint32_t size_of_image;
  bool code_pin_required = true;
};

struct Artifact {
  ArtifactKind kind;
  std::string path;              // 相对构建树；生成物不写主机绝对路径
  std::string sha256;
  uint64_t bytes = 0;
  Mode mode;
  PlatformTarget target;
};

struct BuildNode {
  uint32_t id;
  std::string kind;              // PinModule/ExtractModule/AnalyzeIr/.../Verify
  std::string label;
  std::vector<uint32_t> inputs;
  std::vector<Artifact> outputs;
  std::string content_hash;      // 输入/输出内容 hash（可选）
};

struct BuildGraph {
  uint32_t schema_version;
  std::vector<BuildNode> nodes;  // 拓扑序；无环
};

struct GenUnit {
  std::string module;            // 模块名
  uint32_t index;                // 0..units_per_module-1（固定槽位）
  std::string source_path;       // 生成的 .cpp
  std::vector<uint32_t> function_eas; // 按 EA 稳定排序；空槽为空
  uint64_t estimated_bytes = 0;
  std::string content_hash;      // 生成后填
};

std::string GenerateManifestHash(const BuildConfig&, const std::vector<ModulePin>&); // 供 pin

struct BuildManifest {
  uint32_t schema_version;
  std::string generator_version;
  uint32_t generator_protocol;
  Mode mode;
  PlatformTarget target;         // 生成目标无关；target 只作记录（见下）
  CheckPolicy check_policy;      // Auto 的解析结果；与 Mode/07 FaultPolicy 同投影
  ModuleScope module_scope;      // 01 的显式生成范围（AGE/AGERC root/body）
  std::string env_profile;       // GuestEnvProfile id/hash（含 fls_exports）
  std::string startup_exception_ptr_route; // 08/11：Keep/Stub（A13）
  std::string normal_exit_override;        // 06：NormalExitSpecialOverride（A12）
  std::string cpu_feature;                 // 09：CpuFeature/IsProcessorFeaturePresent(10)
  std::string compiler_id;
  std::string compiler_version;
  std::vector<std::string> effective_flags;
  std::vector<ModulePin> modules;
  std::vector<Artifact> generated_files;
  std::vector<GenUnit> units;
  std::vector<std::string> input_sha256; // overrides/08/10/11 输入清单；不含 .lst/.c
  std::string synthetic_guest_fn32_digest; // 02 发号、12 去重/值域/pin 的摘要（A11）
  std::string t4_approvals_digest;         // T4Approval 清单摘要（默认空清单）
  std::string host_varargs_digest;         // wsprintfA 68 点/arity/按需 wsprintfA_fn32/IAT；当前无值/无表项（摘要）
  std::string iat_binding_digest;          // T1 IAT 直调/required-omitted/残留读/wsprintfA 7 IAT 验证读数摘要
  uint64_t counts;               // roots/closure/functions/trap_only/RTTI/shim/CRT/T4/host-varargs/IAT（诊断口径）
  std::string manifest_hash;     // 生成物/清单的稳定 hash
};

struct Diagnostic {
  uint32_t schema_version;
  std::string phase;             // configure/input/analyze/plan/emit/compile/link/run
  std::string code;              // 稳定码，如 gen.op_unclassified、input.pin_mismatch
  std::string severity;          // error/fatal/warning/info
  std::string module;            // guest_name / sha256（可空）
  std::optional<uint32_t> fn_ea;
  std::optional<uint32_t> insn_ea;
  std::optional<std::string> mnemonic;
  std::optional<std::string> form; // prologue kind / FP idiom / ABI variant / ...
  std::string reason;            // 人类可读，含 owner/问题
  std::vector<std::string> candidates;
  std::string report_anchor;     // 报告位置/证据（如适用）
};

struct ValidationCase {
  std::string id;                // 稳定 id，如 "W2" / "P0-2" / "probe.abi.varargs" / "KP-SAVE10"
  std::string kind;              // BuildGate / Probe / PlatformExperiment / KnownPath
  Mode mode;                     // 或 "both" 由外层集合表达
  PlatformTarget target;
  bool default_ctest = false;    // KnownPath/Experiment 默认 false
  std::vector<std::string> inputs; // 模块 pin、存档、探针 fixture 等
  std::string steps;             // 命令/路径/runner 引用
  std::string expected;          // 定性判据（含预期差异/偏差）
  std::string expected_exit;     // normal/2 startup/3 guest trap/4 host internal/expected-terminate
  std::string owner;             // 01..11 或 12
};

struct PathSpec {
  std::string id;
  std::string save_file;         // 如 SAVE10.DAT（拷贝到私有 appdata）
  std::vector<std::string> steps; // load-save/click/wait/quit 等；由 path runner 解释
  std::vector<std::string> milestones; // 定性里程碑；不是内存/像素断言
  std::vector<Mode> modes;
  std::string expected_termination; // normal / expected-abort / ...
  std::string notes;
};

struct ValidationPlan {
  uint32_t schema_version;
  std::vector<ValidationCase> cases; // 构建门/探针/实验/路径
  std::vector<PathSpec> paths;
  std::vector<std::string> not_asserted; // 明确不比较完整状态/bit-identical 等
};

struct ReproRecord {
  std::string id;
  std::string date_utc;
  std::string commit;
  Mode mode;
  PlatformTarget target;
  BuildConfig config;            // 或 build_config.json 引用/hash
  std::string build_manifest_hash;
  std::vector<ModulePin> modules;
  std::vector<std::string> save_files; // 名称 + sha256（副本来源）
  std::string command;
  std::vector<std::string> steps;
  std::optional<int> exit_code;
  std::string first_failure_phase; // build/run
  std::optional<uint32_t> guest_ea;
  std::optional<uint32_t> guest_instr_ea; // 07 字段名；同日志
  std::string exit_kind;         // startup/pin/config/guest-trap/guest-throw/guest-fault/host-internal
  std::string env_profile;       // GuestEnvProfile id/hash
  std::string module_scope;      // 01 ModuleScope 摘要
  std::string check_policy;      // Checked/Unchecked（Mode 派生）
  std::string diagnostic_code;
  std::string log_path;          // .tmp/构建树里的原文，不入库
  std::string minimization;      // 已做的最小化/为何不能再小
  std::vector<std::string> related; // 需求/缺陷/OBS
};
```

> 说明：上表把 `target` 放进 `BuildManifest` 只是**记录本次构建**；生成内容本身不依赖 target（§3.4.3）。若实现把 manifest 按 target 分开写，`manifest_hash` 的生成部分仍需可比/可复现；不要用 target 路径污染生成源 hash。

### 4.2 生成/构建清单与 pin 的关系

- **`gen_manifest.json`**（生成器输出；确定性）：`mode`、`generator_protocol`、`ModuleScope`/`GuestEnvProfile`（含 `fls_exports`）、`CheckPolicy`、模块 pin、生成文件及 hash、GenUnit 映射、08/10/11 输入清单摘要（`RttiModuleManifest`/`ExceptionPtrSiteTable`、`ShimCatalog`/`ShimDecl`、`CrtManifest`/`CrtResolvedTable`）、`StartupExceptionPtrRoute`/`NormalExitSpecialOverride`/`CpuFeature`、合成 `guest_fn32` 唯一性摘要、**`T4Approval` 清单/摘要（默认空）**、**host-varargs 契约/`wsprintfA` 68 点/arity/按需 `wsprintfA_fn32`/IAT 摘要（当前无值/无表项/无写槽）**、**IAT binding 摘要（T1 直调/required-omitted/残留读/wsprintfA 7 IAT）**、计数/覆盖摘要、输入 override hash；**不含**编译器/主机绝对路径/时间。
- **`build_config.json`**（CMake/工具输出；构建记录）：工具链/版本、`build_type`、有效 flags、探针结果、`CheckPolicy`/`FaultPolicy` 对应、`T4Approval` 摘要、host-varargs 摘要、IAT binding 摘要、构建树路径、产品目标；验证记录用它定位“这次是什么构建”。它不参与运行期 pin；跨机器不必逐字节相同。
- **`lift_pin.h`**（编译进产品）：从生成清单摘取执行源身份 + mode + `ModuleScope` + `GuestEnvProfile`/`fls_exports` + schema/protocol + 生成清单摘要 + 合成 `guest_fn32` 摘要（A11）+ `T4Approval` 摘要 + host-varargs/**按需** `wsprintfA_fn32`/IAT 绑定摘要 + IAT binding 摘要（当前 68 点全折叠：无值/无表项/无写槽）；启动核对实际模块文件。pin 常量**不带 host 指针/地址**；不带时间。启动/Pin/配置失败的 **2** 归 01（A28），12 只生成/核对字段。
- **为什么运行期不读 JSON pin**：避免运行时解析器/文件缺失成为第二真源；编译期常量保证“二进制绑定的输入”与生成物同时产生。清单 JSON 留给诊断/验证/构建自检。

### 4.3 跨模块接口（谁提供 / 谁消费；`待其他模块确认` 单列）

| 对方 | 12 消费（对方提供） | 12 提供（对方消费） | 状态 / 待确认 |
|---|---|---|---|
| **01 装载/模块/启动** | `ModuleManifest`（含 `in_codegen_scope`/`ModuleScope`）、模块/根/entry/导入导出/初始化·atexit、`FunctionRoot`→`ModuleFnDesc` 1:1（不含 ABI/`guest_fn32`）、PE pin/entry/image_base、IAT 绑定（T1 直调/required-omitted；**按需** `wsprintfA_fn32`；非调用读/取址；按 `IatSlotPlan` 逐槽）、`GuestEnvProfile`（含 `fls_exports`，默认 Present）、`StartupTableManifest`/`has_init_bad_alloc_exception`（从 `StartupExceptionPtrRoute` 派生）、退出接缝、启动/Pin/配置失败 exit 2（A28） | 生成清单 schema、模块 pin/list、`ModuleScope` 根/范围报告、Profile/FLS pin、启动读数、pin/范围/IAT 根校验、exit 0/2/3/4 对齐 | **已接入**；待确认：输入 pin 唯一来源（corpus 锁/模块 lock）、`ModuleScope` 本轮默认（AGERC 是否生成）、`GuestEnvProfile` 除 FLS 外的字段、根/启动表在 out-of-scope 的边界 |
| **02 函数/ABI/函数表** | 函数表/`GuestAbi`/`AbiId`/`CallSiteAbi`/`HostTypeSpec`/ABI 变体/调用点/间接目标/函数表状态、`AbiFacts` 消费（来自 03）、**唯一根路径 `register_module_functions(span<const ModuleFnDesc>)`**（01 构造 `ModuleFnDesc`，字段 `ea/module_id/root_kind/export_name/ordinal/owner/rva`；不含 ABI/`guest_fn32`；`declare_root` 已删除；`register_module_function` 仅非根）/`alloc_synthetic_fn_value` 合成 `guest_fn32`（A11）、**T2/T3/T4/T5 分类、T4 候选与 `T4Approval` 校验（A33；T2/T3 不自动 T4）**、host-varargs 入口标记（**仅物化时建表项**；当前无 `wsprintfA` FnTableEntry）/**按需** `wsprintfA_fn32` 合成、`IatSlotPlan` 定义（`CallOnlyFolded`/`materialize_value`/`materialize_entry`）、T1 IAT 目标/ABI（`lookup_fn32` 仅动态/未知间接，不用于 T1 直调）、RTTI 根/数据非入口、EH 窗口（handler/chunk/funclet/owner/parent/alias，A15，06 语义计划按 EA 关联）、`CrtAbi` 视图 | 生成声明/表、严格构建模式、函数表/生成范围（闭包 vs 表）、`guest_fn32` 去重/值域/pin、host RTTI off、链接后符号检查、ABI/冲突报告、`CrtManifest` 校验 | **已接入**；待确认：strict 默认、函数表全登记 vs 可达范围、`AbiFacts` 最终字段、符号/`host_symbol` 命名、`guest_fn32` 窗口精确值、`CrtAbi`/`CrtEntry` 视图字段 |
| **03 指令/IR/低层 C++** | CFG/函数计划/结构/helper 站点/生成估计/`GenFailure`、`AbiFacts`、`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk(FaultSiteId, GuestStateSnapshot*)`/host PC 映射源、T1 静态 IAT 调用分类/折叠（direct/IAT-load→call）、`IatSlotPlan`（`CallOnlyFolded` 等）与非调用 IAT 读、`CrtManifest` 消费结果 | 生成文件/单位/头/表布局、编译合同、低层 C++ 可编译性检查、确定性/清单接口、host PC 最终表（link map/line 表补齐）、诊断 | **已接入**；待确认：生成器→03 的输入/输出边界、GenUnit 槽位/估计口径、`FramePlan`/动态 alloca 归属（U12）、`state_thunk`/site 字段、生成源 lint、函数符号/链接属性 |
| **04 内存/arena** | helper 头/库、`Mode`/`CheckPolicy` 对应的 checked/unchecked helper、arena 初始化顺序、`FaultSink`/`FaultRecord` 分类接口（`FaultAccessClass`/`FaultClassification`/`Site` 为 04 分类并嵌入 07 `FaultRecord`）、`HandleRef`/`HandleKind`（`acquire`/`release`，A8；模块句柄不是 handle 条目；`MemCheck` 不再独立） | runtime 目标、编译 flags、`check_policy` 配置、验证 harness、启动读数编排、构建期 Checked/Unchecked 一致性检查 | **已接入**；待确认：runtime 库切分/目标名、checked/unchecked helper 名称/返回、arena 初始化先于线程/shim 的构建期检查方式、错误日志格式；`FaultPolicy`/`CheckPolicy` 投影已按 A19/P5 冻结（07 `FaultPolicy {Stage0_Terminate, Full}`，12 `Mode`/`CheckPolicy` 映射见 §4.4-7） |
| **05 栈/线程/TLS** | W1–W17 harness 协议、栈/线程接口、unwind/stack protector 需求、`GuestEnvProfile`/FLS 服务（默认 Present）、`CreateThread`/MsgWait/线程端口（A16；05 侧 start/ThreadControl/GuestThreadCtx）、PTD/FLS 生命周期（A9：PTD 是 guest 对象，05 只提供 ctx/槽位/线程退出） | 编译 flags（Full unwind/Stage0 no-EH）、W/P0 harness、模式/两端验证矩阵、FLS/profile 验证字段、`T-EH` 判据 | **已接入**；待确认：W1–W12/W13–W17 运行机/owner、host frame pointer/stack protector 默认/选项、W gate 口径、`pthread_attr_setstack` 等优化、消息等待/线程端口验证边界 |
| **06 EH/SEH** | `EhFunctionPlan`/`Stage0Manifest`/SEH4 plan、`NormalExitSpecialOverride`（A12）、`StartupExceptionPtrRoute` 派生的 disposition、SEH4/正常清理/启动对象模型标记、`GuestFrameDesc`/`GuestFrameNode`/`call_filter`（4 参 canonical）/`guest_dispatch_search(view)`/`throw_selected`（A1） | Stage0/Full 构建模式、host C++ EH 编译开关、模式清单/pin、失败码/日志、S0-6A/B 两种结果验证、S0-6B 窄 EH 子配置 | **已接入**；待确认：`NormalExitSpecial` 的最终字段与 S0-6A/B、Full host EH/flags 与 06 形状、`eh_mode`/Stage0 清单字段、Stage0/Full 双构建是否接受、`call_filter` 4 参 ABI/`ContinueExecution`/P0-4（名称统一 `guest_dispatch_search(view)`） |
| **07 fault/translator** | `FaultRecord`/`FaultClass`/`FaultAccessClass`/`GuestExceptionView`/`FaultPolicy`（`Mode` 投影，A19）、`guest_dispatch_search(view)`、`guest_trap`/`guest_terminate`（B4）、日志字段/退出码、P0 协议、PC 范围需求、host fault/终止库、`FaultSink` | 退出码合同（0/2/3/4，2 归 01；10 未实现 API→exit 3）、编译/链接（平台 fault 库）、P0 harness、日志字段统一 schema、host 异常围栏、Mode/CheckPolicy 同步 | **已接入**；待确认：日志字段/退出码最终表（3 guest/4 host 已定，2 归 01）、`guest TerminateProcess` 映射（10/07）、P0 是否前置 gate、host 内部异常围栏接口、PC→guest EA 精度、`ContinueExecution`/P0-4 |
| **08 RTTI/exception_ptr** | `RttiModuleManifest`（数据/操作站点/`RttiRuntimeFunction`/`RttiRoute`）、`ExceptionPtrSiteTable`、`StartupExceptionPtrRoute`（默认 Keep）、`type_match`/`td_name`/`td_equal`、`___TypeMatch` R(08)、host RTTI off/符号检查（A6/A13/A23） | 构建期消费/校验 manifest 与站点、host RTTI off/符号检查、`___TypeMatch` R(08) 不双实现、RTTI 数据非函数根、`StartupExceptionPtrRoute` 派生/pin、RTTI/exception_ptr 探针、Stage0/Full 构建配置 | **已接入（已产出）**；待确认：manifest/site 表 schema、符号扫描工具/失败条件、`current_exception` G/H gate 形态、R 路线 AV 差异登记 |
| **09 FP/x87/SSE** | `FpPlan`/`FpIdiom`/`MathEntry`（canonical 数学输入，A31）/`FpDeviation`/`CpuFeature`（`IsProcessorFeaturePresent(10)=1` 唯一定义，A14）、helper 头/语义、编译合同确认 | FP flags（生成 TU + 09 helper/runtime，L6）、`T-FP` 覆盖、helper runtime 构建/链接、`FpDeviation`/`MathEntry` manifest/校验、两端探针 harness、CPU 特征 pin/读数 | **已接入**；待确认：helper runtime 目标/命名、`FpPlan`/`FpDeviation`/`MathEntry` manifest schema、M1/M2 对构建产物/依赖的影响、`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` route 的最终落点 |
| **10 Win32 shim** | `ShimCatalog`/`ShimDecl`（`host_fn: HostFn`；`ShimEntry.fn_entry` 为 02 `FnTableEntry` 视图）/`ComInterfaceDesc`/`ComClassDesc`/`ComMethodDesc`/`CallbackSpec`/`GuestEnvProfile`、`guest_fn32`（02 发号）/`AbiId`/`HostTypeSpec`、`HandleRef`、动态目标答案、`ShimCall`/`ShimEnv`、`FormatService`/`CrtFormatRequest`（1024，A24）、**`wsprintfA` host-varargs：68 点（61 direct+7 IAT）、arity `0:16/1:31/2:17/3:2/4:1/7:1`、固定槽/顺序、**按需** `wsprintfA_fn32`/IAT（7 IAT 验证读数；当前全折叠无值/无写槽/无表项）、`HostVarargsEntry` 保留；**若物化**则 `host-varargs` 表项（非固定 `InvokerFn`）、`FormatService` host 槽/`va_list`**、`EncodePointer` 数据/函数边界（A27）、异常边界（A7/A10/A11/A16/A25）、`guest_trap`/exit 3 | 生成 shim catalog/headers/wrappers、`guest_fn32` 唯一性/值域/pin、profile/FLS pin、静态导入/COM/`GetProcAddress` 覆盖门、host/guest 异常围栏、编译 flags、catalog/探针报告 | **已接入（已产出）**；待确认：catalog/wrapper 文件命名/生成边界、profile 全字段默认、COM 方法/回调表生成细节、`HostTypeSpec`/invoker 最终字段、strict 默认（A7 已统一：guest varargs 用 02 `GuestAbi`/`g32 arg_area`+可选 `slot_count`；host-varargs 例外 `wsprintfA`；10 `HostFn`/`InvokerFn`） |
| **11 CRT/STL** | `CrtManifest`/`CrtEntry`/`CrtRoute` 五值/`CrtAbi`/`CrtCallRequirement`/`CrtCallOverride`/`CrtResolvedTable`、`NormalExitSpecialOverride` 引用、`StartupExceptionPtrRoute`、`MathEntry` 输入（09）、`CrtRoute`/host symbol/ABI 对齐（A12/A21/A31）、PTD owner/accessor + PTD 布局（A9）、`FormatService`/`CrtFormatRequest`/`wsprintfA` 语义（A24；`wsprintfA` 是 host-varargs 例外）、**`_sprintf_s`/`_printf` 保持 T（A35；365+5；guest varargs/`g32 arg_area`/`va_list`，不调用 `FormatService`，不走 R/F；`_printf` 的 SEH4 正常帧由 06）、guest varargs 调用点 = 252+365+5 = 622；`CrtManifest`/`CrtResolvedTable` 中这两个 route=T；不要求 R/F host-varargs/`CrtEntry` host 标记；`FormatService` host reader 只服务 wsprintfA**、`CrtManifest` 对 `ModuleScope`（AGERC in-scope 必需，shim-only 不要求） | 消费/校验 route/manifest、生成/校验公共头（02 ABI canonical；guest varargs `g32 arg_area`+可选 `slot_count`；host-varargs 按 A7 例外）、`CrtManifest`/PE sha pin、`CrtAbi`/`CrtCallRequirement` 对齐、`CrtResolvedTable` 校验/存储、AGERC manifest 按 `ModuleScope`、CRT/探针 harness | **已接入（已产出）**；待确认：`CrtResolvedTable` 是否落盘/schema、`CrtEntry` evidence、host 符号/库命名、`MathEntry`→`CrtRoute` 最终字段、AGERC manifest/scope 默认 |
| **lead/用户** | 目录名/产品名、工具链默认、先 Stage0/Full、S0-6、验证文档域/已知路径集、LTO 默认、构建树命名、`ModuleScope`/profile 默认 | 方案/证据/估算/待确认清单 | **待决**（§8.1） |

### 4.4 `待其他模块确认`（显式汇总）

1. **01**：输入 pin 的唯一来源/校验路径（corpus 锁/模块 lock）；P6 已冻结：01 按 `FunctionRoot`→`ModuleFnDesc` 1:1 构造并一次调 `register_module_functions`（`declare_root` 已删除；`register_module_function` 仅非根；不含 ABI/`guest_fn32`）；`ModuleScope` 本轮默认（AGERC 是否生成，A29/D13）；`GuestEnvProfile` 除 `fls_exports` 外的默认字段；Profile/FLS 与 05/10/11 的一致性校验；exit 2 归属已定，需把 manifest/启动读数格式对齐；模块/导出/guest DLL 失败的业务错误码仍由 01/10。
2. **02**：`strict` 默认与 `preview-trap` 是否保留；函数表全登记/生成闭包范围；`AbiFacts` 最终字段；P6 已冻结：`ModuleFnDesc`/`register_module_functions(span<const ModuleFnDesc>)` 唯一根路径、`declare_root` 已删除、`register_module_function` 仅非根、01 `FunctionRoot`→`ModuleFnDesc` 1:1（不含 ABI/`guest_fn32`）；A33 已冻结 T4 字段/不自动降级；`T4Approval` 审批文件/候选报告 schema（12 收集）；host-varargs 入口的 `HostTypeSpec`/表标记（仅物化时；当前无 FnTableEntry）与按需 `wsprintfA_fn32` 合成；`alloc_synthetic_fn_value`/`guest_fn32` 值域/表视图；`CrtAbi`/`CrtEntry` 映射；host symbol 命名/PC 范围。
3. **03**：`AbiFacts`/`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC 映射源最终字段；`CrtManifest` 消费接口；`GenUnit`/头/表接口；生成源 lint；`FramePlan`/动态 alloca（U12）。
4. **04**：已冻结：07 `FaultPolicy {Stage0_Terminate, Full}`；12 `Mode::Stage0→Stage0_Terminate/CheckPolicy::Unchecked`（可显式 `Checked` 作调试/诊断，失败仍 terminate）、`Mode::Full→Full/Checked`（A19/P5；04 helper 选择按此投影，不读独立 `checks`）。仍待确认：checked/unchecked helper 名称/返回；`MemCheck` 已按 A19 取消独立验证开关；arena 初始化顺序；runtime 库切分/目标名。
5. **05**：W1–W17 harness/运行机/验收与失败分支；`GuestEnvProfile`/FLS 服务与 01/10/11 集成；unwind/frame pointer/stack protector 默认/试验；`CreateThread`/MsgWait/线程端口验证边界。
6. **06**：Stage0 普通 TU 关闭 host C++ EH 与 S0-6B 单函数/TU 子配置的最终字段/边界；Full host EH/unwind 生成接口与 flags；`NormalExitSpecialOverride` 与 S0-6A/B；`GuestFrameDesc`/`guest_dispatch_search(view)`/`throw_selected` 的 4 参 `call_filter`、`ContinueExecution` 与 P0-4；Stage0/Full 双构建配置是否接受。
7. **07**：已冻结：`enum class FaultPolicy { Stage0_Terminate, Full }`；12 `Mode`/`CheckPolicy` 映射按 A19/P5（`Stage0→Stage0_Terminate/Unchecked`（可显式 Checked）、`Full→Full/Checked`），不再列 `FaultPolicy` 待确认；仍待确认：`guest_dispatch_search(view)`/`guest_trap`/`guest_terminate` 与 10 exit 3 的最终调用形态、日志字段/退出码（2 归 01、3/4 已定；`guest TerminateProcess` 映射待 10/07）、`FaultRecord`/`FaultSiteDesc`/host PC 表的最终 schema、P0 是否前置 gate、`ContinueExecution`。
8. **08**：`RttiModuleManifest`/`ExceptionPtrSiteTable` 的 schema/落盘；host RTTI 符号扫描工具/失败条件；`StartupExceptionPtrRoute`（Keep 默认/Stub 等价）字段；`RttiRuntimeSite`/`RttiRuntimeFunction` 与 02 根/表视图；`___TypeMatch` R(08) 不双实现；`current_exception` G/H gate；R 路线 AV/filter 差异。
9. **09**：`MathEntry`/`FpPlan`/`FpDeviation` manifest schema；helper runtime 目标/链接；FP 合同覆盖生成 TU + helper/runtime 的验证接口；`CpuFeature` pin/readout；M1/M2 对构建/验证的影响。
10. **10**：`ShimCatalog`/`ShimDecl`/COM/回调命名与生成头/wrapper 边界；02 canonical ABI（`GuestAbi`/`AbiId`）映射；`guest_fn32` 唯一性/值域接口；host-varargs（`wsprintfA` 68 点/arity/固定槽/**按需** `wsprintfA_fn32`/IAT/表 `host-varargs` 标记（仅物化时；当前 68 点全折叠无值/无表项/无写槽；`HostVarargsEntry` 保留））与 `FormatService` host 槽/`va_list` 最终接口；默认 `GuestEnvProfile`/FLS 与 XP 变体；`strict` 默认；`ShimBoundary` 与 06/07 异常规则。
11. **11**：`CrtResolvedTable` 是否落盘/schema；`CrtManifest`/`CrtEntry`/`CrtAbi`/`CrtCallRequirement`/`CrtCallOverride` 最终字段；`CrtRoute` 五值/owner 与 `MathEntry` 输入映射；host symbol/库命名；AGERC manifest/`ModuleScope` 默认；`CrtEntry` evidence 是否入 manifest。
12. **lead/用户**：目录名/产品名；Win64 参考编译器；先 Stage0/Full；S0-6；`ModuleScope` 本轮默认；`GuestEnvProfile` 默认/XP 变体；LTO 默认/是否允许；生成槽位默认；验证文档域与已知路径最终集；双模式构建树命名。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期错误（构建失败，不产生可运行产物）

| 类别 | 例（owner） | 处理 |
|---|---|---|
| 输入/pin | PE 解析/截断/字段非法；sha/entry/基址与 pin 不符；模块集/导入 DLL 不在 manifest（01） | 构建失败；输出两侧字段；不写 guest/不发布 |
| 配置/工具链 | 编译器不支持 C++20；`T-FP`/`T-EH`/`T-RTTI`/`T-SOURCE` 失败；mode/生成清单不一致；必要 runtime 目标缺失（12） | 配置/构建失败（exit 2 类）；不自动换工具链 |
| 范围/Profile/检查 | `ModuleScope` 与 manifest/10 答案不一致；AGERC in-scope 缺 03 根或 shim-only 缺 10 answer；`GuestEnvProfile.fls_exports` 与 catalog/05/11 不一致；`Mode`/`CheckPolicy`/07 `FaultPolicy` 不同投影（01/10/12/07） | 构建失败；不默认 stub/trap 降级；A29/A10/A19 |
| 合成值/值域 | `guest_fn32` 重复/越界/与镜像/栈/句柄冲突；IAT 与 catalog 不同值；04 值域窗口冲突（02/04/10/12） | 构建失败；唯一性/同值/值域校验；A11 |
| 覆盖/解码 | `decode_error`、`op_unclassified`、`form_unsupported`、collapsed `_memcpy` 未解码（03） | 构建失败；带 EA/函数/形态；不 no-op |
| 结构/帧/ABI | `struct_unrecognized`、`frame_plan_missing`、`esp_unsupported`、`abi_missing`、`arg_conflict`、`return_conflict`、`location_conflict`（03/02/05） | 构建失败；列 EA/调用点/候选；不猜 |
| EH/SEH | 未识别序言/helper、`UnsupportedEhMetadata`、`UnstructuredTry`、`UnknownHandlerExit`、`eh_plan_mismatch`；Stage0 误删共享 cleanup（06/03） | 构建失败（完整集某些可配置登记偏差，但必须显式）；不在运行期发现 |
| FP/CRT | `fp_helper_unknown`、`fp_state_unmodeled`、`fp_pc64_unregistered`、`fp_fistp_unclassified`、`fp_route_missing`、`fp_deviation_missing`、`CrtRoute` 缺（09/11） | 构建失败；带谓词/EA；不静默丢 |
| RTTI/CRT/shim 接口 | `RttiModuleManifest`/`ExceptionPtrSiteTable` 缺；host RTTI 符号泄漏；`___TypeMatch` T/R 双实现；`CrtManifest`/`CrtResolvedTable` 未覆盖/ABI 不合；`ShimCatalog` 导入/COM 槽空洞；`MathEntry`/`CrtRoute` 缺；`StartupExceptionPtrRoute` Stub 等价未证明（08/10/11/12） | 构建失败；不默认 T/stub；不 host RTTI 泄漏；A6/A13/A18/A31 |
| T4/host-varargs | 未批准的 T4 站点；T4Approval 字段缺失/重复/ABI 不符；T2/T3 自动降级 T4；`wsprintfA` 68 可见点/arity/固定槽/顺序/**按需** `wsprintfA_fn32`/IAT/表 `host-varargs` 标记不符（当前无表项）；guest varargs 误标 host（02/03/10/11/12） | 构建失败并报告 T4 候选/批准状态（A33）；T2/T3 有期望 ABI→T3 typed trampoline，未知→T5/trap；host-varargs 按 A7/A24；guest varargs 622（6/252+365+5），`_sprintf_s`/`_printf` T（A35，不调用 FormatService）；guest 6 个/252 点仍 guest `arg_area` |
| helper/生成 | `helper_missing`、生成源违反约束、生成头/表缺符号、函数表项无实现（03/12） | 构建失败；不生成 stub/不借用旧 runtime |
| 生成器 identity-aware | 生成 ABI/行为选择代码以函数 EA/名称作条件（白名单外）；函数表/表项/`AbiFacts`/T4Approval/外部目录未作为数据；未批准 T4 站点 | 构建失败；报告生成文件/位置/EA/名称/规则；允许来源仅 §2.8 白名单 |
| T1 IAT 直调/按需绑定 | T1 调用点仍 `lookup_fn32`/IAT load/invoker；必需 IAT 物化缺失；`IatSlotPlan` 与 01/02/03 不一致；`wsprintfA` 7 IAT 未全折叠/残留非调用读未报告 | 构建失败/报告；IAT binding 计划 required/omitted；T1 直接 host；7 点验证读数；**当前 wsprintfA 全折叠 → 无值/无表/无写槽是期望，不判错** |
| 生成物/清单 | 生成物缺失、被改、hash 不一致、stale 对象、生成源文件被手工编辑、清单/mode 不一致（12） | 构建失败；`--verify` 非零；不链接旧产物 |
| 输出/IO | 写文件失败、路径不存在/越界、权限/磁盘（12） | 构建失败（exit 2 类）；不留下“半成功”产品 |

- **统一诊断字段**：至少 `phase`、`code`、`module`、`fn_ea`（若适用）、`insn_ea`/`mnemonic`（若适用）、`form`、`reason`、`candidates`、`report_anchor`。人类可读行写 stderr；机器可读进 `gen_report.json`。**每个失败都要能定位到 EA/函数/规则**；不能只有“生成失败”。
- **不静默**：未覆盖指令/未知结构/缺 ABI/EH/FP/CRT/helper/生成物 → 失败；不跳过函数、不 no-op、不回退解释器/旧 AOT、不降到宿主 C++ 重实现。生成器使用单一闭世界规则表；未知即错误。
- **不按单个 EA 特判**：识别按形态/目标类别/元数据（序言种类、FP 窗口、ABI 变体、模块根等）；不得因“某个 EA 慢/不兼容”加 `if (ea == X)` 分支。已裁决的语义例外（如 `int3 0x4EF312`、S0-6）由 owner 的**数据/清单**提供（EA+原因+证据），不在生成器里散落；override 文件缺 evidence 即失败。生成报告列出所有 EA 特定的决策，供 review。
- **“未知但不可达”**：若闭包外且未进入函数表/未被引用，可不生成；若进入闭包/根/地址取用/间接目标 ⇒ 构建失败或 `TrapOnly`（按 §2.3）；不得把“未生成”当“不存在”。

### 5.2 构建期错误 vs 运行期 trap（不要混账）

| 面 | 构建期 | 运行期 |
|---|---|---|
| 典型 | 未覆盖指令/结构/ABI/EH/FP/CRT；T4 未批准/T2/T3 自动降级；`wsprintfA` host-varargs 形状不符；pin 不符；工具链探针失败；生成物不一致 | 函数表 miss/中段入口/未知 ABI；T2/T3 typed trampoline tag/ABI 不匹配；动态目标未注册；`int3`；除零/商溢出；硬件 fault；Stage0 guest throw；函数表未生成入口被调用 |
| 处置 | 不产生/不发布可运行产物；退出码 1（语义/输入）/2（配置/工具链/IO） | 一次性日志 + 终止/退出码 3（guest 侧）或 4（host 内部）；T2/T3 有期望 ABI→T3 typed trampoline，tag/ABI 不匹配 trap/abort；ABI 未知→T5/trap；**不自动 T4**；Stage0 统一 terminate；不回退解释器 |
| 诊断 | `gen_report.json` + stderr；带 stage/EA/函数/原因 | 固定字段一次性日志；07 字段名（`guest_instr_ea`/`fault_guest_ea`/`code`/`access`/`origin`）+ 12 的 `exit_kind`/`category`/`build_id`；见 §5.3 |
| 发现时 | 开发者修复规则/输入/工具链 | 由探针/路径暴露；视为缺陷；不能靠“全量测试绿”替代 |

### 5.3 运行期终止日志与退出码（建议合同；07/10 确认）

**退出码**（产品）：

| 码 | 含义 | 现场 |
|---|---|---|
| 0 | 正常完成 | `_WinMain`/CRT 正常路径、`ExitProcess(0)` |
| 2 | 启动/pin/配置失败 | 生成清单/pin 不匹配、主模块缺失/不可读、模式/产物不匹配、arena/必要环境装配失败；**01 负责启动/pin/配置失败的 2**，07 合同包含 2 的归属，10 按 01/10 分层；12 只对齐/验证（A28） |
| 3 | guest 侧 trap/terminate | 函数表 miss、中段入口、未知 ABI、`int3`、除零、硬件 fault（Stage0/未处理）、未处理 guest 异常、Stage0 guest throw |
| 4 | host 内部失败 | host 内部异常穿越围栏、host 故障 PC 不在 guest 范围、内部不变量破坏、宿主 bug |
| guest 控制退出 | 由 10/07 映射 | `ExitProcess(code)`/`TerminateProcess` 的完整 guest code 必须写日志；macOS 只有 8 位状态时采用约定映射并记全文（FB-D7，待 10/12 确认） |

- 构建工具自身：0 成功；1 生成/输入/语义失败；2 调用/配置/工具链/IO 失败；不使用 3/4（避免与运行期语义混淆）。
- **2 的归属**：01 的 pin/启动/配置失败 = 2；07 的终止合同包含 2 的归属（不产生 2 的 guest fault 路径）；10 的 fatal/guest-visible 失败按 01/10 分层（guest API 失败不是进程退出码）；12 的构建码 0/1/2 不变。
- **guest trap/terminate 入口（B4）**：07 的 `guest_trap(TrapKind::Other, ea, site_id)`（非搜索 trap/终止）与 `guest_terminate(const FaultRecord&, why)` 是 10/03/09/11 的统一入口；10 的未实现 API/非法路径→exit 3 按 07 合同；搜索路径走 `guest_dispatch_search(view)`；12 的构建门校验引用/包装，不另造 trap/terminate API。
- **退出类别 vs FaultOrigin**：07 的 `origin`（FaultOrigin）只用于 fault/throw 日志；12 另给 `exit_kind`/`category`（startup/pin/config/guest-trap/guest-throw/guest-fault/host-internal/guest-exit），不混用/不改写 07 枚举（review-b N11）。
- **重码说明**：guest 主动退出码可能与 2/3/4 撞；日志的 `exit_kind`/`origin` 必须区分，验证记录不能只看退出码。最终映射以 07/10 的文档为准。
- **固定字段**（一次性，两端口径一致；07 是 owner；12 只加 `exit_kind`/`category` 不覆盖 07 字段）：
  - `mode`（stage0/full）、`exit_kind`、`category`、`exit`；07 的 `origin`（FaultOrigin）仅用于 fault/throw 路径，启动/配置失败用 `exit_kind`/`category`，不强填 `origin`；
  - `thread`、`module` + sha/entry 摘要、`guest_fn`、`guest_instr_ea`、`fault_guest_ea`、`code`、`access`（07 §6.2；能安全取得时）、`instruction_ea` 别名仅诊断用、`trap_kind`/`site_id`（`guest_trap` 路径）；
  - `host_pc`（仅调试/诊断；不进入 guest-visible 比较）、`build_manifest_hash`/`build_id`、`env_profile`、`module_scope`、`check_policy`；
  - 逐步补齐的可选字段：`translator_ea`、`action`、`context_quality`、`pool/block` 状态等（按 07 §6.2）。
- **日志纪律**：默认不周期输出；一次性启动读数/终止报告保留；写入 stderr（必要时同时写诊断文件）；信号上下文用预先格式化的定长缓冲/`write(2)`，不分配、不调用非 async-signal-safe 函数；不写 guest 内存；不改变 guest 语义。生成期 summary 一次性；失败清单可完整打印到 stderr/JSON。
- **启动读数**：一次：`mode`、`target`、`build_id`/manifest hash、模块 pin（sha/entry）、`ModuleScope`（AGERC 是否生成）、`GuestEnvProfile`/`fls_exports` 与 FLS 路径、`StartupExceptionPtrRoute`、`NormalExitSpecial`/S0-6 状态、`CpuFeature`/`IsProcessorFeaturePresent(10)`（09 值）、`CheckPolicy`/`FaultPolicy` 投影、RTTI 路由（`___TypeMatch` R(08)、host RTTI off）、shim catalog 覆盖摘要、`CrtRoute` 计数/`MathEntry` 摘要、根/表/闭包/合成 `guest_fn32` 摘要；不打印 host 指针/时间；两端 guest 值一致。

### 5.4 pin / 输入校验 / 生成物确定性 / 不静默降级

- **生成期 pin**：生成器读 PE 时计算 sha256/entry/基址；先与输入 pin（corpus 资产锁或模块 lock，见 §8.1）核对，再生成；不读 `.lst`/`.c` 作判定。若 pin 不匹配，生成失败，不“以实际文件为准”悄悄改语义。`ModuleScope`、`GuestEnvProfile`/`fls_exports`、`CheckPolicy`、输入 manifest/route（08/10/11）进生成配置/pin；`RttiModuleManifest`/`CrtManifest` 的 PE sha 与模块 pin 一致。
- **运行期 pin**：`lift_pin.h` 编译进产品；启动先核对实际 guest 模块，再映射。主模块不匹配 fatal（exit 2）；guest DLL 文件缺失由 `LoadLibrary` 返回 126、有 lifted 代码的 DLL 哈希不匹配 fatal（`[01 §0 L10/§5.2]`；具体归属 01/10）。不提供换 PE 的诊断开关。
- **生成物 consistency**：生成器/清单/`--verify` 检查每个输出的存在/大小/hash；被手改/缺件/多件/stale 对象 = 构建失败（不链接旧文件）。CMake 生成目录按 mode 分；改模式 must regenerate/recheck。08/10/11 的 manifest/catalog/route 缺失或不完整 = 失败（不默认 T/stub）；`guest_fn32` 合成值去重/值域/01/02/04/10 同值；host RTTI 符号扫描失败 = `HostRttiLeaked`；`ModuleScope`/profile/FLS/CheckPolicy 不一致 = 失败。
- **确定性**：见 §3.4.3；验证至少“同输入两次生成 hash 相同”；`ModuleScope`/profile/08/10/11 输入/`guest_fn32` 摘要进清单；不要求 host 二进制 bit-identical。
- **不静默降级清单**：
  - 未知指令/结构/ABI/EH/FP/CRT/helper ⇒ 构建失败；不跳过、不 no-op、不默认值。
  - 无生成物/缺工具链/缺资产 ⇒ 构建失败；不构建“空壳产品”；不在运行期“没有生成物就 exit 1”继续发产品。
  - 运行期函数表 miss/未知目标 ⇒ trap；不回退解释器、不原生重实现、不宿主 API 透传。
  - Stage0 与 Full 不混：不把 Stage0 生成物标 Full；不在运行时从 Full 降级到 Stage0；不把 host SEH/宿主异常当 guest 语义。
  - 校验失败不能静默 skip：缺失/未运行记录为 `blocked/not_run`；运行期错误写入日志，不能吞掉。
  - 08/10/11 缺失（RTTI manifest、shim catalog/声明、CRT route/manifest）或被 scope 排除但未给 10 answer ⇒ 构建失败；不默认 stub/不默认 T、不取消 host RTTI 检查、不把 `___TypeMatch` 双实现。

### 5.5 UB / 分阶段

- **UB 口径**：不模拟任意 C++ UB；但生成代码不得引入 host UB（有符号溢出/未初始化读/越界宿主指针/严格别名/对象生命周期）；生成器/helper 在生成期/helper 层把 guest UB 变成确定的 terminate/trap 或显式选择（D9 的 FP UB 按 09）。`_memcpy` 未解码字节若不可达/被替换则显式处理；可达且未处理 = 构建错误。
- **Stage0 分阶段**：生成正常帧/清理/启动对象模型；C++ throw/hardware fault/未支持异常路径统一 terminate；正常退出按 S0-6A/B（`NormalExitSpecialOverride`）；不生成 guest EH/SEH catch/cleanup 语义；仅 S0-6B 单函数/TU 子配置保留最小 host try；启动 `exception_ptr` 按 08/11 `StartupExceptionPtrRoute`（默认 Keep）。Stage0 不是完整集的“预付款”：生成器保留 hook/清单，完整集需重新生成/编译 Full 形状（`[cost-eh §9.4]`；`[06 §5.4]`）。
- **Full 分阶段**：按 06/07 的最终范围生成 host try/catch/landing pad/异常对象/SEH4/translator 桥；**可传播 guest 异常的生成函数不得 `-fno-exceptions`**；`GuestFrameDesc`/`guest_dispatch_search(view)`/`throw_selected`（A1）与 `FaultRecord`/`GuestExceptionView`（A2）按 canonical 生成/消费；构建要能表达/链接这些实现。未纳入的路径必须显式 abort/偏差，不能以 Stage0 桩混淆。
- **分阶段验收**：Stage0 的“正常路径 + 注入终止”通过后才评估 Full；Full 增量必须保持 Stage0 已通过的正常路径（同保存路径、两端），并以模式矩阵验证差异（§6.6）。

---

## 6. 验证 / 观测

### 6.1 原则（D6）

- **不设独立 oracle**：不与真机/旧解释器/旧 AOT 做权威状态比较；不要求 bit-identical/完整状态一致；不把“全量测试绿”或“看起来到某屏”当证明。
- **用存档跑已知测试路径**：`saves/` 是复现素材；拷到本次私有 `--appdata`，不就地写（saves/README）。
- **分层证据**：构建门（静态/编译/链接）+ 局部探针（语义/ABI/helper/栈/EH/FP）+ 两端实验（W/P0）+ 已知路径（端到端可观察里程碑）+ 失败复现记录。没有单层能单独证明“正确”。
- **改动面回归**：只跑该改动面的具名探针/路径（AGENTS §18）；不把全量测试当每轮仪式。KnownPath 不是默认 `ctest` 门禁；它是验证计划里的具名验证。
- **两端各自验证**：win64 的结果不推 mac，反之亦然；macOS arm64 与 win x64 是一等；macOS x64/Rosetta 不在本轮必需目标。缺机/缺 asset = `blocked/not_run`。
- **表述纪律**：只写“与可获得的独立证据不矛盾、可被独立实现”；不说“与真机等价”（AGENTS §11）；不把旧实现当需求/判据。

### 6.2 构建期门（产生可运行产物前必须过）

1. **输入/pin/范围**：PE 校验通过；sha/entry/基址与 pin 一致；模块集合/导入 DLL 有归属（`[01 §6.1]`）；`ModuleScope` 与 manifest/root/scope 外答案一致（AGE 恒在；AGERC in-scope 有 03 根/body，shim-only 有 01/10 的 21 导出回答；A29）；`GuestEnvProfile`/`fls_exports` 与 catalog/05/11 登记一致（默认 Present/4 个 `Fls*`；XP 变体显式；A10）；P6 根路径：01 构造 `ModuleFnDesc`（1:1，无 ABI/`guest_fn32`）→ `register_module_functions`；`declare_root` 不存在；根 EA 仅经 `register_module_function` → 构建错误 `root_not_declared`。
2. **工具链**：`T-COMPILER/T-FP/T-EH/T-RTTI/T-PROBE/T-SOURCE/T-LINK` 全过（按 mode）；`T-FP` 检查生成 TU **和** 09 helper/runtime；`T-EH` 分别检查普通 Stage0 与 S0-6B 子配置；`T-RTTI` 做 host RTTI 关闭 + 符号检查；有效 flags 被记录。
3. **覆盖/closure/机器事实**：所有可达指令/结构/ABI/EH/FP/CRT/helper 有结果；无未解释 target；`AbiFacts` 可回填（`stack_base_model`/`frame_unknown`）；`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC 映射源按 Mode 完整（Full 精确；Stage0 可按 Mode 省略 thunk 但接口保留）；根/地址取用/间接目标在闭包或显式 `TrapOnly`（strict 下不得是可达目标）；与各模块报告的分账差异被解释（`[03 §6.1]`；`[02 §6.1]`；`[06 §6.2]`；`[09 §6.1]`）。**A33**：T4 站点必须命中 `T4Approval`（默认空；字段 site/function/owner/reason/evidence/abi 齐全且 site/function 不重复）；未批准/无效 ⇒ 构建失败并报告；**T2/T3 不得自动 T4**：有期望 ABI → T3 typed trampoline（tag/ABI 校验；不匹配 trap/abort），ABI 未知 → T5/trap。
4. **08/10/11 输入与路由**：`RttiModuleManifest`/`ExceptionPtrSiteTable` 完整（host RTTI off、`___TypeMatch` R(08) 不双实现、**RTTI 运行时/折叠 helper 根由 02 根清单确认；RTTI 数据（TD/COL/CHD/BCA/BCD/ThrowInfo/CTA/CT）不作函数根，vtable 槽目标函数按 02 address-taken 处理**、`StartupExceptionPtrRoute`）；`ShimCatalog`/`ShimDecl`/COM/回调覆盖全部静态导入/COM 槽/静态 `GetProcAddress` 名（缺项/Unknown 不通过）；`CrtManifest`/`CrtResolvedTable` 每个 02 入口有且只有一条 resolved route（T/R/F/S/Abort；`CrtAbi`/`CrtCallRequirement` 与 02 ABI 对齐；`MathEntry` 为数学输入）；`NormalExitSpecialOverride` 唯一（06），`StartupExceptionPtrRoute`（08/11，默认 Keep），`CpuFeature`（09）由 12 校验/派生；`raise_cxx_from_record` 按 06 接口、默认 N 时 07/08/11 显式 gate（A32）；07 的 `guest_dispatch_search(view)`/`guest_trap`/`guest_terminate` 与 10 未实现 API→exit 3 同合同（B3/B4）；全部不重复定义枚举/表（A12/A13/A14/A18/A31）。**host-varargs（A7/A24）**：`wsprintfA` 68 个可见点（61 direct+7 IAT）、arity `0:16/1:31/2:17/3:2/4:1/7:1`、固定槽/顺序、**按需** `wsprintfA_fn32`/IAT 绑定、**若物化**则函数表 `host-varargs` 入口（不套固定 `InvokerFn`；当前无表项）、`FormatService` host 槽/`va_list`（68 点/arity 分布是验证读数，不进入生成器常量）；**guest varargs 调用点 = 252+365+5 = 622；`_sprintf_s`/`_printf` 保持 T（A35；guest `g32 arg_area`/`va_list`，不调用 `FormatService`，不走 R/F；`_printf` SEH4 正常帧由 06），`CrtManifest`/`CrtResolvedTable` 中 route=T，不要求 R/F host-varargs/`CrtEntry` host 标记；`FormatService` host reader 只验 wsprintfA。**
5. **生成源/符号约束**：无平台分支/intrinsics/host long double/host RTTI 依赖/宿主对象/host 指针进 guest；free of forbidden tokens；可编译；生成/链接产物无 host RTTI 符号（08 `HostRttiLeaked`）。**identity-aware 检查**：ABI/行为选择代码不得以 guest 函数 EA/名称为条件；白名单仅外部目录数据、函数表/`AbiFacts` 分析输出、带证据的 `T4Approval`/override、诊断/日志 site EA；函数表项/`AbiFacts` 是数据，不是硬编码分支；未批准 T4 站点失败；生成物扫描+`T-SOURCE` 报告命中文件/位置/EA/名字/规则。**T1 IAT**：静态 IAT 调用生成直接 host 调用，无 `lookup_fn32`/IAT load/invoker；按需物化/写 IAT（data read/取址/未折叠 unknown indirect）；`CallOnlyFolded` 且无数据读时 **无合成值/无表项/无写槽是期望，不判错**；12 逐槽对照 01/02/03 的 `IatSlotPlan`（`materialize_value`/`materialize_entry`/残留读）；当前 `wsprintfA` 68 点全折叠 → 无 `wsprintfA_fn32`/无 FnTableEntry/无写槽；7 个 IAT 点为验证读数。
6. **合成 `guest_fn32`**：02 发号、04 值域、10 catalog、01 IAT 取同一值；无重复/越界/与镜像/栈/句柄冲突；12 生成/校验唯一性/值域/表摘要/pin（A11），不使用 04 `reserveRegion` 页区发号。
7. **清单自洽**：生成文件/头/表/pin/清单/GenUnit 映射齐全；08/10/11 输入（RTTI/shim/CRT manifest）及其生成产物摘要齐全；`T4Approval`/host-varargs/IAT binding 摘要齐全；hash 与文件一致；`--verify-generated` 通过。
8. **模式/检查合同**：生成清单 `eh_mode` == BuildConfig/产品 target 的 mode；`CheckPolicy` 与 `Mode`/07 `FaultPolicy`/04/03 helper 同投影（Full 默认 checked；Stage0 可 unchecked）；Stage0 不链 Full EH runtime，Full 不丢 EH runtime；Stage0 普通 TU 无 host C++ EH landing pad；S0-6B 仅显式窄子配置；不出现“一套清单/另一套编译”的混搭。
9. **两端编译/链接**：同一生成源在 win x64/macOS arm64 编译通过（Full 还要 host unwind/异常表存在；Stage0 按 `T-EH` 结论）；Full 可传播函数不得 `-fno-exceptions`；链接后函数表引用的生成函数存在/未被裁掉；`T-FP` 覆盖 helper/runtime 编译单元。
10. **确定性**：两次生成同输入输出 hash 相同（生成器/清单；含 `ModuleScope`/profile/08/10/11 输入/合成值摘要）；不是要求 host 目标文件逐字节相同。
11. **旧假设检查**：构建/产物不引用 LLVM IR/`.ll`/旧 closure/入口派发表/旧 AOT 表；代码审查 + 符号/文件清单（不是自动门禁，但发布前要查）。

> 这些门是 `BuildGate`，不是“测试套件”。任何一条失败都不产出可运行产品；对应诊断可复现。旧 AOT 的 `--verify-split`/`--verify-ir-target` 只作自检机制参考，不继承其字段/形状。

### 6.3 局部探针矩阵（不是整机 oracle）

探针应**小而可手算/可独立推导**；期望值来自 SDM、微软文档/公开规范、独立公式/高精度参考，**不来自旧 `X86`/旧测试**。每个探针是具名回归，记录平台/mode/结果；只在改动面对应系统时跑。

| 类别 | 探针内容（示例） | 期望来源 | owner | 两端/mode |
|---|---|---|---|---|
| 指令/局部语义 | flags（add/sub/adc/sbb/inc/dec/移位/rotate/bit）、8/16/32 位写合并、符号扩展、div/idiv 边界、REP/DF、原子 old/flags、fnstsw AH 映射、`fcmov`/比较 | SDM/等价推导；旧 `exec_*` 只作素材；不依赖旧状态 | 03/04/09 | 两端；Stage0/Full 都适用 |
| ABI/host lowering | 参数位置/清栈、返回类（EAX/EDX:EAX/ST0/XMM）、**guest varargs `g32 arg_area`/`va_list` 与 host-varargs 例外、T2/T3/T4/T5 分类、T3 typed trampoline（tag/ABI 不匹配→trap/abort）、未知 ABI→T5/trap、已批准 T4（不自动降级）**、byval/sret、回调/com/`guest_fn32`、`ret n` 不进 host 栈 | 02 §6.1 夹具 + 独立 ABI 规则；A33 | 02/03 | 两端 |
| IAT T1 直调/按需绑定 | 静态 `call [IAT]`/IAT-load→call/import thunk → 直接 host 调用，无 `lookup_fn32`/IAT load/invoker；IAT 仅在 guest-visible 数据读/取址/未折叠 unknown indirect 时物化/写槽；`CallOnlyFolded` 且无数据读 → 无值/无表/无写槽，**不得把未写判错**；当前 `wsprintfA` 68 点全折叠（7 IAT 点验证读数）→ 当前无 `wsprintfA_fn32`/无 FnTableEntry/无写槽；对照 01/02/03 `IatSlotPlan` | 01/02/03/12；B20/B21/§2.9 | 01/02/03/12 | 两端 |
| varargs（guest vs host） | `wsprintfA`：68 可见点（61 direct+7 IAT）、arity `0:16/1:31/2:17/3:2/4:1/7:1`、固定槽/顺序、**按需** `wsprintfA_fn32`/IAT；**若物化**则函数表 `host-varargs`（不套固定 `InvokerFn`；当前无表项）、`FormatService` host 槽/`va_list`；guest varargs 调用点 = 252+365+5 = 622（`_sprintf_s`/`_printf` T，A35；guest `arg_area`/`va_list`；不调用 `FormatService`；`_printf` SEH4 正常帧由 06）；`CrtManifest`/`CrtResolvedTable` 这两个 route=T；不要求 R/F host-varargs/`CrtEntry` host 标记；`FormatService` host reader 只验 wsprintfA | A7/A24/A35；10/11/12；`[10 §6.2]`；`[11 §6.3]` | 10/11/12 | 两端 |
| memory/arena/handle | 4G base+低 32 位、页提交/保护/未提交/guard、堆/VA/句柄语义（`HandleRef` acquire/release、`HandleKind`；模块句柄不是 handle 条目）、未对齐/volatile/原子/REP 重叠、`mem::copy/move/fill` canonical（A26）、fault 分类、Mode checked/unchecked helper 一致性（A19） | 04 §6.1；微软文档；W1/W9；`[04 §4.6]` | 04/07 | 两端；Full checked/Stage0 可 unchecked |
| 栈/帧/alloca | host 栈在 arena（W2–W3）、大帧/probe、动态 alloca/循环、`frame_base` 稳定、`&arg`/对齐、fuzzy-sp、cookie 口径、跨切换负面对照 | 05 §6.3；W1–W12 | 05/03 | 两端；win64 待 W |
| 线程/TLS/FLS/PTD | `CreateThread`/MsgWait/线程端口（A16）、句柄等待、每线程栈/TLS/FLS 值隔离、PTD 懒分配/FLS `_freefls`（A9）、WinMM 回调栈、translator 不继承、W13–W17 | 05 §6.3；`tls-lifecycle` | 05/11/10 | 两端；W13–W17 待 |
| EH/SEH | Stage0：正常帧/cleanup/RTTI/stdio/locale 帧、throw/fault → terminate、不构造 guest ER/CONTEXT；Full：cleanup/typed/catch-all/rethrow/同帧/SEH4/filter 顺序、异常对象 copy/dtor（A22：SEH4 cleanup vs 异常对象析构钩子唯一 owner）；A1 搜索先于展开（`GuestFrameDesc`/`guest_dispatch_search(view)`/`throw_selected`）与 A2 `FaultRecord`/`GuestExceptionView`；`NormalExitSpecialOverride` | 06 §6.2–6.3；07 §6.3；P0-4；独立注入 | 06/07 | 两端；Stage0/Full 分开 |
| FP/fenv | 47 cast、3 nearest、`__ftol2*`、`__CI*`/数学、PC=64 route、启动常量、`IsProcessorFeaturePresent(10)`（09 `CpuFeature` 唯一）、x87 compare/AH、SSE/MMX 可移植实现、FMA 检查；`MathEntry`/`CrtRoute` 覆盖；FP 合同覆盖生成 TU + helper/runtime | 09 §6.1 探针；SDM/高精度参考；`[fp-persistent]` 偏差；review-a L6 | 09/11 | 两端 |
| loader/module/shim | manifest/IAT、`ModuleScope`（AGERC in-scope/shim-only）、AGERC 装载/反向回调、21 导出（03 根或 10 answer）、资源/版本、FLS 选路/profile、pin 负例；shim 合同（`ShimCatalog`/导入覆盖/COM/未知动态/回调/LastError） | 01 §6.3；10 §6.2/§6.5；A29/A10 | 01/10 | 两端 |
| CRT/RTTI/exception_ptr | `CrtManifest`/`CrtResolvedTable`/`CrtAbi`/`CrtCallRequirement`、内存/数学/格式化（`FormatService`/`wsprintfA` 1024 + host-varargs 68 点，A24）/PTD/TLS/FLS、`_set_se_translator` 安装/worker NULL、`__ExceptionPtr` 独立对象模型（A23）/启动退出、RTTI Live2D 正常路径/`___TypeMatch` R(08)/`type_match`、`current_exception` gate、`MathEntry` 覆盖、`EncodePointer` 数据/函数（A27） | 08 §6.2–6.3；11 §6.2–6.3；A6/A13/A23/A24/A27/A31；独立注入 | 08/11 | 两端 |
| RTTI/符号 | host RTTI 符号扫描（生成/链接产物无 `__RTtypeid`/`__RTdynamiccast`/`_ZTI`/`typeinfo for`）；`RttiModuleManifest`/`ExceptionPtrSiteTable` 无数据当根；`___TypeMatch` R(08) 不双实现；`StartupExceptionPtrRoute` 启动/退出 | 08 §6.2/§6.3；A6/A13；`HostRttiLeaked` | 08/12 | 两端 |
| 构建/生成 | 生成源 lint、确定性、清单/hash、模式/CheckPolicy 混搭负例、pin/ModuleScope/profile 负例、工具链探针、链接裁剪负例、合成 `guest_fn32` 唯一性、T4Approval（默认空/未批准失败/T2/T3 不自动 T4）、host-varargs 68 点/arity/**按需** `wsprintfA_fn32`/表 tag、identity-aware 生成物扫描（函数名/EA 条件）、T1 IAT 直调/按需绑定/无意义中转扫描 | 12 §6.2/§2.8/§2.9 | 12 | 两端 |
| 负例/错误注入 | 未覆盖指令/结构、ABI 冲突、T4 未批准/T2/T3 自动 T4（必须失败）、host-varargs 形状不符、生成源按函数名/EA 选择 ABI/arity/FP（必须失败）、T1 IAT 调用点仍 lookup/invoker 或必需物化缺失（必须失败）、EH/FP route 缺失、缺 helper、缺生成物、pin 改变、Stage0 throw/fault、host 异常穿越、运行期表 miss、T2/T3 tag 不匹配（typed trampoline/trap） | 规则/合同；必须响亮失败/终止（A33/A7/A24/§2.8） | 全 | 两端 |

- 探针注册：建议放 CTest/具名命令（纯部分可进默认档；需要存档/安装/真机/真路径的在资产/验证档）；执行时只跑改动面对应的那几条；结果记入验证记录，**不写死阈值/快照**。旧 `fake_x86.h`/旧解释器夹具不作新语义真源（可用合成 PE/生成函数/helper 夹具重写）。
- **边界**：12 只提供 harness/注册/记录；各模块（08/09/11 等）给出判据/向量/合同（M18）；12 不把这些模块自测的语义内容重算一遍。

### 6.4 平台实验：W1–W17 与 P0 如何纳入

| 实验 | 来源 | 12 做什么 | 依赖/输出 |
|---|---|---|---|
| **W1–W12** | `[stack-arena §1.4]`；`[05 §6.4]` | 构建独立 harness（win64/mac 可运行）；Run/per-case 独立子进程；记录日志；不在产品中加 special case；W 矩阵失败时按 `[stack-arena §1.4.4]` 的局部映射处理 | 05/04/01 提供 arena/栈/TEB 接口；输出：win64 主方案是否成立、TEB 字段/栈大小/guard 选项；macOS 已做子集 |
| **W13–W17** | `[05 §6.4]` | 同一 harness 追加：raw 线程/PTD/FLS、WinMM 回调栈、CreateThread 生命周期、主线程 Fls/PTD/正常退出；两端 | 05/10/11 接口；输出：线程/TLS/FLS 的工程可行性、是否需要单独 fallback |
| **P0-1..P0-4** | `[07 §8.2]` | harness/构建骨架（state thunk、VEH/signal、frame 描述符等）；记录结果；结果决定 Full 的 trap 恢复/SEH4/translator 范围 | 03/05/06/07；输出：CONTEXT 可恢复性、arena 栈 VEH/SEH、mac 安全转移、translator/SEH4 顺序 |
| **T-* 探针** | 本文 §2.4 | configure/build 自动（小编译/检查）；失败阻断对应配置；`T-FP` 覆盖生成 TU+09 helper/runtime（L6）、`T-EH` 区分普通 Stage0/S0-6B、`T-RTTI` 做 host RTTI 符号扫描 | 12/09/08/07；输出：有效 flags/能力；不必等游戏 |
| **平台实验的 gate 口径** | 05/07/lead | 是否作为 Stage0/Full 的前置 gate 由 owner/lead 定；当前建议：Stage0 的最小集（如 W1–W4/W7/W8 的相关部分、P0 的无关项可延后）与 Full 的 P0 门分别定义；**未运行 = blocked，不是 pass** | `ValidationPlan` 中标记；记录到结果文档 |

- W/P0 的**实验断言**归 05/07；12 不重复定义其判据。12 的职责是把实验编进构建/验证计划、提供平台 flags/工具链/harness、记录结果与阻塞。
- 一端的结论不推断另一端。macOS x64/Rosetta 不在 D1 要求；如需另做，作为额外实验。

### 6.5 已知路径（存档）验证

**素材**：`saves/README.md`（SAVE00/10/17/20 等语义、已登记的用途）与老路径/路由作为步骤线索；不修改 `saves/`；复制到本次私有 `--appdata`（`tools/clean-appdata.sh` 可复用；新实现可复制其规则）。

**候选路径（最终最小集待用户/lead 确认）**：

| 路径 id（建议） | 存档/入口 | 目的（候选；来自 01/10/11 的已知路径） | Stage0 建议 | Full 建议 |
|---|---|---|---|---|
| `KP-BOOT` | 无存档，启动 | 启动→标题/主循环；entry/CRT/模块/IAT/FLS（默认 Present）/窗口；`ModuleScope`/profile 读数 | 必需候选 | 保留 |
| `KP-LOGO` | 无存档，启动后 LOGO/OP 影片 | DShow 同步 `Length/SyncRead`、时钟/事件、渲染器/媒体 shim（10 §6.3；DShow async pin 不在范围） | 视 shim/媒体支持面 | 候选（媒体路径） |
| `KP-TITLE-LIVE2D` | 启动→TITLE/Live2D | Live2D draw 的 RTTI 成功路径（`0x4C87B0`/`0x4C87EF`/`0x4C87FD`/`0x4C8815`）、D3D9/D3DX/GDI 文本；RTTI 符号/route 正常 | 视支持面 | 建议候选 |
| `KP-SAVE00` | SAVE00（SN0000 第一幕） | 读档→ADV/输入/渲染（基础路径） | 可选（与 `KP-SAVE10` 二选一/都做） | 保留 |
| `KP-SAVE10` | SAVE10（FIELD） | 读档→FIELD（地图/资源/输入） | **建议最小路径之一** | 保留 |
| `KP-SAVE17` | SAVE17（REIGN 建筑移动） | 移动/放置、输入与 UI/渲染路径 | 视 Stage0 支持面 | 候选 |
| `KP-SAVE20` | SAVE20（FIELD/战斗） | 地图/战斗/动画/更多 shim | 通常延后 | 候选 |
| `KP-AGERC` | 触发 AGERC `LoadLibrary`/菜单/对话框/导出（视路径） | AGERC 装载/反向回调/21 导出的 **in-scope 03 根/body** 或 **shim-only 10 answer**；不默认 stub；D13 用 `ModuleScope` 表达 | 若路径含 AGERC/视 scope | 候选（按 scope） |
| `KP-QUIT` | 任一已启动路径 + 关闭/退出 | 正常退出；Stage0 的 `Command_Exit_Exception` S0-6A/B（06 `NormalExitSpecialOverride`）、Full 的 catch/catch(...) 清理；StartupExceptionPtrRoute 退出析构 | **必须等 S0-6 裁决**；若 S0-6A，预期在 `0x4123C4` 终止（记录） | 正常退出 |
| `KP-ERROR-*` | 不是游戏错误路径；用注入探针 | Stage0/Full 的错误路径差异（§6.6）：throw/fault/int3/Raise/FP/ext/SEH4 | 注入探针 | 注入探针 |

- **最小集建议（最终由用户/lead 确认）**：Stage0 先 `KP-BOOT` + `KP-SAVE10` + `KP-QUIT`（S0-6 裁决后才可判）；Full 再加 `KP-LOGO`/`KP-TITLE-LIVE2D`（按媒体/图形/RTTI 支持面）及 `KP-SAVE17`/`KP-SAVE20`/`KP-AGERC`（按 scope/功能支持面）。`KP-AGERC` 的验收判据按 `ModuleScope` 分流：in-scope 查 03 body/根，shim-only 查 10 的 21 导出 answer，二者都不是默认 stub。`KP-QUIT` 在 S0-6A 下是**预期 terminate**，不是 pass 为“正常退出”。
- **路径步骤/里程碑**：
  - 路径定义入库（`<path-spec>`；步骤可为 load-save、点击坐标、等待/条件、quit）；`<validate>`/path runner 或产品 dev 模式执行；**不继承旧插件运行时/控制层作为前提**；老 `scripts/plugins/routes/scenario-*.ts` 的点击序列仅作线索，若要复用其坐标/脚本事实需重述成新路径格式。
  - 里程碑是**可观察事件**（如：启动完成/模块 pin 通过；`ModuleScope`/profile/FLS 路径；`StartupExceptionPtrRoute` 站点；存档文件被打开/读取；RTTI/Live2D 成功路径；进入输入循环；目标窗口关闭/退出；无 trap），不是内存快照/像素逐位。具体里程碑表达/获取方式由 12+01/05/10 在实现前定；若只能人工观察“到达已知界面”，记录人工结论也接受，但不宣称等价/自动 oracle。
  - 路径暂停/结束由路径规格或 runner 控制；不在 `saves/` 写、不造新存档（AGENTS §9）。
- **两端**：同一存档副本、同一路径在 win x64 与 macOS arm64 各跑；记录两端里程碑/退出码/终止日志；不比较 host 地址/墙钟/像素。
- **记录**：每次运行写一条验证记录（建议新文档域的 observations/validation 记录；见 §8.1）包含：日期、commit、构建配置（mode/target/compiler/flags/清单 hash/`ModuleScope`/`GuestEnvProfile`/`CheckPolicy`）、模块 pin/存档 sha、路径 id、命令、里程碑、终止/退出码/`exit_kind`、日志摘要、已知偏差/结论、S0-6/StartupExceptionPtrRoute 分支。原始日志放 `.tmp`/构建树，不入库；文档只留可复跑命令+读数摘要。

### 6.6 Stage0 vs Full 的分阶段验证 / 主路径 vs 错误路径

1. **Stage0 阶段**：
   - 构建门通过；局部探针（含正常帧/cleanup/启动对象模型/RTTI/stdio/locale、throw/fault 注入、FP、ABI、栈/线程按 05 可用部分）；host RTTI 符号扫描无泄漏；`GuestEnvProfile`/FLS（默认 Present/4 个）、`ModuleScope`、`CheckPolicy`/07 `FaultPolicy` 记录一致。
   - 已知路径（至少启动 + 一条存档路径；退出按 S0-6）：无意外 trap/terminate；若有 guest throw/fault 打出 terminate，是 finding 不是 pass；`StartupExceptionPtrRoute=Keep` 的启动/退出站点按 08 记录；`KP-QUIT` 按 S0-6A/B 分别记录。
   - 错误路径：注入 `__CxxThrowException`/硬件 fault/`int3`/`RaiseException` → 统一 terminate（exit 3；07 `FaultRecord`/日志字段）；不构造 guest ER/CONTEXT/`SE_Exception`（除 06/07 最小必要）/不调 translator；不能出现 guest catch；`___TypeMatch` 走 R(08) helper 不生成 guest T。
   - 正常退出：按 S0-6A（记录预期 abort/终止）或 S0-6B（正常退出；仅显式窄 host try/单函数子配置）；两种都必须可复跑/记录。
2. **Full 阶段**（Stage0 已过或按 lead 批准直接做）：
   - 正常路径保持通过；同存档路径两端；`ModuleScope`/profile/FLS/RTTI/CRT/shim 输入与 Stage0 同源；`CheckPolicy`/Full checked 与 07 `FaultPolicy` 同投影。
   - EH/SEH 探针（06/07 的 15 模式/SEH4/translator/异常对象等）与错误注入：预期的 catch/cleanup/filter/terminate 行为；**A1 搜索先于展开**（`GuestFrameDesc`/`guest_dispatch_search(view)`/`throw_selected`）；**A2 `FaultRecord`/`GuestExceptionView`**；未捕获/不支持显式终止；Full 生成函数/可传播边界不得 `-fno-exceptions`。
   - RTTI：`HostRttiLeaked` 无、`type_match` canonical、`___TypeMatch` R(08)、`StartupExceptionPtrRoute`（Stub 等价登记）；CRT/shim：`CrtManifest`/`CrtResolvedTable`、`ShimCatalog` 覆盖与 `guest_fn32`/`AbiId` 一致；`MathEntry`/`CrtRoute` 覆盖。
   - 全量验证不代替 Stage0 阶段证据；Stage0 通过的路径在 Full 上重跑。
3. **错误路径 terminate 差异（必须显式确认，不是“看起来一样”）**：

| 场景 | Stage0 预期 | Full 预期 | 验证方式 |
|---|---|---|---|
| guest `__CxxThrowException`（typed/catchable） | terminate（exit 3；记 type/对象/EA；不匹配/不 catch） | 06 的 host catch/cleanup/类型匹配；未处理才 terminate | 注入 `0x4E8A6E`/由 06 的桩/测试触点；探针，不依赖游戏错误路径 |
| 硬件 fault（AV/非法等） | 07 最小捕获 → 日志 + exit 3；不构造 ER/CONTEXT/SE_Exception | 07 完整桥（若范围包含）或显式终止；与 translator/SEH4 顺序按 06/07 | P0/故障注入；两端 |
| `int 3` `0x4EF312` | terminate/trap（exit 3） | 07/06 的既有语义（若支持）；未支持显式终止 | 注入/探针 |
| `RaiseException` 4 点 | 07/10 的 shim/桩终止；不进入 guest SEH 链 | 07/06 按最终范围；未支持登记偏差 | 注入/探针 |
| SEH4 filter/共享 `0x4F1290` | 不生成/不调用；filter 丢弃；`0x4E7094` 等 runtime 入口被调用 → terminate | 06 的 SEH4 语义（T/R/A 按 owner）；**A1 搜索先于展开**（`GuestFrameDesc`/`call_filter`（4 参 canonical）/`guest_dispatch_search(view)`/`throw_selected`）；`__XcptFilter` 11 T(full)+09 码表+06 调用、`__except1/2` M1 不生成/到达 trap、`___set_fpsr_sse2` 按 11/09 route | 06 的探针/错误注入；P0-4 |
| 显式 fault 检查（A19） | 默认 unchecked；trap/terminate（可显式 Checked） | 默认 checked：04 checked helper/03 站点 → 精确 `FaultRecord`（`guest_instr_ea`/access/size）；宿主 trap 兜底 | 04/03/07 探针；Mode↔FaultPolicy 同投影 |
| 正常退出 `Command_Exit_Exception` | S0-6A：在 `0x4123C4` 终止；S0-6B：最小 host try/特判后正常返回；06 `NormalExitSpecialOverride` 唯一 | catch 后正常退出/清理 | `KP-QUIT` + 注入/日志；06 override 消费 |
| 启动 `exception_ptr` / current | 08/11 `StartupExceptionPtrRoute`（默认 Keep）；`current_exception` 默认 N/gate → 达到即 terminate/不支持 | 同一 route；Keep 正常启动/退出；N gate 保留；G/H 仅显式支持 | 08 §6.3 探针；`ExceptionPtrSiteTable` |
| 宿主内部异常（shim/库）/普通线程边界 | 围栏 → host fatal exit 4；不被 guest catch（A25） | 同左；可传播 guest 异常的 shim 帧可展开、不被 catch；guest `catch(...)` 不接 host 内部异常 | shim/边界探针；06/10 合同 |
| `RTTI` 失败/AV | Stage0 terminate；`StartupExceptionPtrRoute` Keep；host RTTI off | 06/07 的 `guest_dispatch_search`/catch；`type_match` canonical；`___TypeMatch` R(08)；R 路线 AV 差异登记 | 08 §6.3 探针 |
| DllMain/entry guest throw（A20） | terminate（06/07） | 同线程 guest 异常沿 guest 调用链传播，loader 不 catch；是否终止由 06 边界规则 | 01/06 边界探针 |
| 函数表/动态目标 miss | trap -> exit 3 | 同左 | 负例探针（构造坏目标） |
| T2/T3 运行时 ABI/tag 不匹配 | 有期望 ABI→T3 typed trampoline 失败→trap/abort；ABI 未知→T5/trap；不自动 T4 | 同左；T4 只对 `T4Approval` 批准站点 | 注入/探针；A33 |
| T1 静态 IAT 调用（direct/IAT-load→call） | 生成直接 host 调用；无 lookup/IAT load/invoker（编译期已决定） | 同左；IAT 物化仅按需，残留数据读按 01 binding；`CallOnlyFolded` 无值/无表/无写槽为正确状态 | 生成物扫描/探针；B20 |

- **主路径正确的可接受证据**（无 oracle）：构建门全过；局部探针覆盖改动面；已知路径到达约定里程碑且无意外终止；两端一致（行为类别/退出码/origin/日志字段）；所有未覆盖/偏差显式登记；不是“到达某屏”单一证据，也不是“全套测试绿”。
- **错误路径正确的证据**：注入/探针显示预期 terminate/catch/handler 顺序与字段；Stage0/Full 差异与设计表一致；未支持项显式终止并登记；不靠正常路径 0 命中证明错误路径存在/不存在。

### 6.7 失败复现、最小化与记录

- **失败复现**：用 `ReproRecord`（§4.1）记录 commit、构建配置/清单 hash（含 mode/`ModuleScope`/`GuestEnvProfile`/`CheckPolicy`/`FaultPolicy`）、模块 pin、存档副本 sha、路径步骤、命令、退出码/`exit_kind`、首个 `diagnostic_code`、guest/instr EA、07 `FaultRecord` 摘要、host RTTI/symbol/route 状态、日志路径。先在同平台重跑；再另一平台（如果失败仅一端，记录平台差异，不推断）。
- **最小化**：
  - 构建期失败：固定输入即可复现（确定性）；最小化到“最小规则/EA/函数/指令形态”报告；必要时生成最小 fixture（合成指令/小函数）或构造反例 PE（如可用），避免只留一条完整生成日志。
  - 运行期失败：从路径最后一个成功里程碑后面缩小步骤；若是某函数/EA 触发，记录 trap 日志的 guest/insn EA 与生成的函数；尽量转成局部探针（小函数/小指令序列/helper 调用），不能缩小时保留完整 path+save 副本，并说明为何不能缩。
  - host 内部失败：归类为 4；保留 host 栈/日志（若可用），不归因给 guest。
- **存档纪律**：不修改 `saves/`；复制到私有 appdata；测试原件在 LFS/只读；ReproRecord 记录存档文件名+sha；不把运行写回的文件入库。
- **记录落点（按 11 §6.1/仓库现行口径）**：已知路径/探针定义放实现目录（如 `apps/<new-lift>/validation/`）；构建/验证设置放代码/CMake；**结果/读数**写 `docs/03-emulator/` 的 observations/defects/measurement（或需求/缺陷）；若 lead 以后为 redesign 另开 docs 域，则随域迁移并保持“命令+读数+日期+口径”，不写状态表（AGENTS §10）；raw 日志不进文档（只链接/引用 `.tmp`/构建树）。
- **不设快照/状态比较**：不做整套内存/寄存器/帧 hash、不做 bit-identical、不把旧 AOT 的 `exit+frames+stop@EA+arena 三元组+table misses` 语义指纹当新验收判据（AGENTS §12.6 是旧 AOT 口径；D6 取消 oracle）。若诊断工具额外打印计数/摘要，只作归因，不作阈值/通过判据。

### 6.8 结果记录与可接受判据（无 oracle）

**可接受判据（建议）**：

1. **BuildGate** 全过（按 mode/target）；失败/缺项无“通过”；
2. **局部探针**覆盖改动面，期望从规范/独立推导来，两端通过（或明确 blocked，并说明原因）；
3. **已知路径**到达约定的定性里程碑、无意外 trap/terminate；两端；记录 mode/构建/存档/`ModuleScope`/profile/FLS；`KP-AGERC` 按 in-scope/shim-only 分别验收（A29）；
4. **错误路径**注入显示预期 terminate/catch/cleanup/filter/exit/`exit_kind`/`origin` 字段；Stage0/Full 差异与设计一致；`FaultRecord`/`GuestExceptionView` 唯一、`NormalExitSpecialOverride`/`StartupExceptionPtrRoute` 单源（A1/A2/A12/A13）；
5. **平台实验** W1–W17/P0 所需部分有读数或明确 blocked；结果与 fallback/设计决策一致；
6. **显式偏差**：每一项（FP、x87→double、PC=64、host libm、UB、SEH4 abort、Stage0 terminate、RTTI 失败/gate、CRT/shim 偏差等）在清单/文档/需求单有裁决；未覆盖项有边界；
7. **日志/退出码**：一次性、字段齐全、两端口径一致（07 字段名 + 12 `exit_kind`/`category`）；0/2/3/4 与 01/07/10 对齐（2 归 01）；无静默终止/无周期输出；
8. **构建/生成**：08/10/11 manifest/catalog/route 已消费并校验；host RTTI off/符号检查通过；`guest_fn32` 唯一性/pin；`CheckPolicy`/`FaultPolicy` 同投影；`MathEntry`/`CrtRoute` 覆盖；`___TypeMatch` R(08)；T4Approval（默认空/未批准失败/T2/T3 不自动 T4）；host-varargs 68 点/arity/**按需** `wsprintfA_fn32`/IAT/表 tag（当前无表项）；guest varargs 622（252+365+5），`_sprintf_s`/`_printf` route=T（A35；guest arg_area/va_list、不调用 FormatService、不走 R/F；`_printf` SEH4 正常帧由 06），`CrtManifest`/`CrtResolvedTable` route=T，不要求 R/F host-varargs/`CrtEntry` host 标记；**生成 ABI/行为选择代码无函数名/EA 身份条件（§2.8 白名单外）**；T1 静态 IAT 调用直接 host 无 lookup/IAT load/invoker；IAT 按需物化/省略有记录；`CallOnlyFolded` 无值/无表/无写槽不判错；当前 `wsprintfA` 全折叠 → 无 `wsprintfA_fn32`/无 FnTableEntry/无写槽，7 个 IAT 点与 01/02/03 `IatSlotPlan` 一致；
9. **无旧假设/无静默降级/无 per-EA 特判**：代码/生成物/清单可核对；override 都有证据。

**不可作为证据**：完整状态一致；截图像素逐位/与旧 AOT 完全一致；仅“到达某屏”；仅全量测试绿；仅某次运行不崩；旧实现行为（D10）。结论表述不夸大（不称“与真机等价”）。

---

## 7. 复用评估（`apps/emulator-lift` 等现有设施）

> 口径（D10）：旧实现只是素材；每条复用按新方案重新论证，不能把旧实现当需求来源。旧 AOT 的形状/读数/验收不自动继承。

### 7.1 可复用 / 可复制候选

| 旧设施（文件/符号） | 用途 | 复用方式与改造 |
|---|---|---|
| `apps/emulator-lift/CMakePresets.json` | Ninja、`out/`、`out-user/`、vcpkg manifest、双平台 preset 结构 | 复制骨架/理解；新 app 用新 preset 名/包清单。`out` 一棵树、`out-user` 只给人体验；不继承旧开关/旧目标名。 |
| `apps/emulator-lift/cmake/functions.cmake`（`lift_enable_warnings`、资源 helper） | `/W4 /WX`/`-Wall -Wextra -Werror` 与 Windows resource 注册 | 复制/改名复用；生成源/runtime/测试均适用；不把旧名当公共 API。 |
| `apps/emulator-lift/CMakeLists.txt` 的测试/配置硬闸结构 | 测试开关与 configure 期 fatal（缺依赖/不兼容即失败）；CTest 注册位置分档；`LIFT_STRESS` 等 | 保留“配置期硬失败/注册决定档位”的思想；新 app 的 tier/已知路径不是默认门禁；旧 `LIFT_*` 选项不继承。 |
| `apps/emulator-lift/src/gen/CMakeLists.txt` 的构建期工具/生成物编排 | 构建期工具与产品目标分离；生成物在 `out/`；生成步骤的显式依赖/order-only 目标；`--verify-*` 独立自检；configure 探针 | **复用机制**：独立生成器二进制、生成物不入库、自检命令、显式依赖（避免 `EXTERNAL_OBJECT` stale objects 教训）；**不复用** LLVM/IR/split/LTO/旧 pin/table 具体形状。 |
| `apps/emulator-lift/tests/check.h`、`tests/support/subprocess.{h,cpp}`、`tests/support/probe_child.cpp` | 断言宏/子进程隔离/无模态框/exit code | 复制或重写；改 suite/判据名称；not use old `X86`/解释器夹具。`check.h` 的“0 checks 不算通过”“缺少资产用 skip”等纪律可沿用。 |
| `apps/emulator-lift/tools/clean-appdata.sh` | 私有 appdata 初始化/存档拷贝 | 复用/改写；验证必须复制存档、禁止跑时写 `saves/`；`$AGE.TMP`/`SAVE.BAK` 清理规则可参考。 |
| `saves/README.md`、`apps/emulator-lift/scripts/plugins/routes/scenario-*.ts`、老路径文档 | 存档语义/点击/位置线索/已知路径素材 | 只作**路径素材/事实线索**；新 path runner/格式不继承旧 plugin runtime/控制层；不把旧 route 的屏幕断言当 oracle。 |
| `tools/disasm.mjs`/`disasm-fn.mjs`/`lift.mjs` 等仓库工具 | 离线取证/诊断/PE/`.lst` 检查 | 可作人工分析/诊断素材；不是生产生成器输入（`.lst`/`.c` 不作真源；`tools/lift.mjs` 的旧 shim 覆盖不继承）。 |
| `docs/03-emulator/{observations,defects,measurement}.md` 与 `apps/emulator-lift/docs/*` | 记录格式/口径/历史观测 | 复用**文档纪律**（命令+读数+日期+口径；观察/缺陷/测量分家；不写状态）；旧读数只作事实背景，不作判据/需求。 |
| 旧 CTest/`tests/fake_x86.h`/旧原型/旧测量脚本 | 场景/边界用例/语义核对素材 | 不得作为 oracle；新探针按新生成/helper/runtime 重写；旧测试中的断言不继承。 |
| 旧 `tools/mutate-check.mjs`/`trusted.json` 等仓库门禁设施 | mutation/冻结/可信子系统机制 | 机制参考；旧条目/清单不继承；如新构建需要守卫，按 AGENTS §5.3/§16 重新论证，不为读数/诊断加 mutation。 |

### 7.2 必须重写 / 不继承

- **LLVM IR 主产物**：`out/aot/*.ll`、`clang -c -O2 -flto`、`lift_table.inc` 的入口派发形状、`LIFT_AOT_SPLIT=16`/`LIFT_AOT_SHAPE`、LTO 唯一形状、IR target 属性探针——全部不是新方案前提（方案 §1.8/README；旧 `src/gen/CMakeLists.txt`）。新方案：生成低层 C++ → host 编译器，生成物不是 IR；LTO 默认关（可选、需验证）。
- **闭包/入口派发表**：旧 `aot/closure.txt`（手写根列表）、root/promote/component、入口派发表、`@lookup_entry`、trampoline、BAIL/HANDOFF、`%st`/canonical、块级寄存器缓存、`lift_one`/解释器回退、native override/宿主重实现。新方案：01/02 的根/闭包/函数表 + host ABI 直接调用；绑定表是数据表不是 switch 派发。
- **旧 pin/表/生成物 schema**：`lift_pin.h` 的 `LIFT_AOT_PIN_*`/`lift_table.inc`/旧 `--split`/`--verify-split` 字段/旧 closure-gate 五条——概念（pin/自检）可复用，**schema/形状必须重写**（新 pin 含模块/mode/schema；新自检核对生成文件/manifest/单位映射/模式）。
- **旧构建形状作为判据**：split 份数、LTO/abi 形状、`LIFT_AOT_*` 选项、`EXTERNAL_OBJECT`-style 外部对象；新构建只以“生成源约束/可编译/可链接/确定性/两端”为合同（旧“构建形状即判据”是其历史；新设计不继承）。
- **旧验收语义**：旧 AOT 的 `exit+frames+stop @ EA+arena 三元组+table misses` 语义指纹、逐帧 hash、旧 oracle/旧 benchmark 配方、旧 `--native-overrides`/旧测试集合、旧 `emulator-lift` 解释器/控制层/插件契约——不作为新验收/需求前提（D6/D10）。
- **旧“无生成物也构建”的 stub 产品**：旧构建缺 clang/PE/closure 时走 stub TU、运行期 exit 1；新设计在需要生成物的产品构建上直接失败，不发布假产品（§5.4）。
- **旧“全量 ctest 当验证”**：不作为每轮/完成判据；新验证按改动面探针/路径/记录（AGENTS §18）。
- **旧 FP/fenv/线程/异常实现**：`%st`/per-thread x87 状态、旧 TLS 共享/FLS 回调丢弃、旧 VEH 只诊断/`_Exit`、旧 guest EH 状态机、旧 `X86`/`GuestMemory`——不是新构建/运行契约；新模块各自重写/证明，12 只构建它们。

### 7.3 不继承的旧假设（硬清单）

1. 执行源必须是 LLVM IR / 生成物形状必须 split/LTO；新方案是低层 C++ + host 编译器。
2. 必须手写 closure/入口派发表；新方案根/闭包来自 01/02 分析和函数表数据。
3. 固定 split=16 / 单一 LTO 形状 / `/Ob2` 等旧 AOT 编译 hack 是新前提；新方案不继承，按实测决定优化。
4. 生成物必须在 `out/aot` 且 `lift_pin.h`/`lift_table.inc` 是唯一生成形状；新 schema/目录。
5. 缺生成物时产品可运行并 exit 1；新方案不发布这种产品。
6. 旧 AOT 语义指纹/帧 hash/arena 三元组/table miss 计数是验收判据；D6 取消，只作历史观测。
7. 旧 `LIFT_*`/`--native-overrides`/`.lst` 输入/旧 shim 覆盖/旧派发机制是新前提；新方案不继承。
8. 旧测试/旧原型/旧实现读数可证明新实现正确；不能（D10/D6）。
9. 两端验证可互推 / mac 结果可当 win 结果；不能（D1）。
10. 用宿主 Win32/SEH/系统线程/系统模块当 guest 语义；D2 禁止，两端都自建 shim/平台实现。
11. 用生成源里的平台分支/宿主 intrinsics 解决差异；新方案生成源 target-independent（B2）。
12. 以单个 EA 特判/性能捷径换覆盖；更不允许按函数名/EA 条件硬编码 ABI/arity/FP 宽度/行为。新方案按形态/目标类/分析输出规则，override/T4 必须数据化+证据；identity-aware 只限 §2.8 白名单。
13. 静态 IAT 调用点仍走 `lookup_fn32`/IAT load/invoker 的“无意义中转”；新方案 T1 直接 host 调用，IAT 绑定按需（有 data read/取址/未折叠 unknown indirect 才物化；全折叠且无数据读可省略）。

### 7.4 旧文档的使用方式

- 旧方案/审计/核实报告提供事实、EA、边界、失败案例和估算；**新设计逐条按新决策重新论证**。旧 AOT 的构建文件/README 只作机制素材，不把旧读数写成新契约。
- `docs/05-redesign/README.md` §2：05 目录不写实现状态/构建读数；新实现开始后的读数/结果按 §6.7 落新域，不写进方案/设计文档冒充状态。
- `08`/`10`/`11` 已产出：它们的 manifest/catalog/route 是 12 的**当前接口输入**（不是旧 AOT 素材）；其 `待确认` 按各自 §4/§8 收敛；12 不重复其语义/成本，也不使用过时占位。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 未决 / 需 lead 或用户确认

| # | 未决项 | 选项/影响 | 建议/归属 |
|---|---|---|---|
| U1 | **实现目录/工具/目标名** | 新 `apps/<new-lift>`；产品/生成器/验证二进制名；库切分 | 待 lead/用户；本文用占位名 |
| U2 | **Win64 参考编译器** | MSVC vs clang-cl；影响 flags/探针/旧 vcpkg 复用/性能 | 设计建议 MSVC 为参考档；clang-cl 可选需同探针；最终 lead 定 |
| U3 | **先 Stage0 还是直接完整集** | Stage0 16–30 人日（`[cost-eh §9]`），Full 另计；影响构建模式/normal exit/验证路径 | 06/用户/lead |
| U4 | **S0-6 正常退出** | S0-6A 接受退出即 terminate/abort；S0-6B 特判/最小 host try（0–3 人日） | 06/用户；构建/验证两分支都留 |
| U5 | **构建树/双模式** | 默认一棵 `out` 顺序重配；同时两套需固定树名/资源 | lead；不自行新开 `out-<name>` |
| U6 | **LTO 默认/是否允许** | 默认关；可选实验需两端/构建时间/确定性/包大小 | 建议默认关；实验后定 |
| U7 | **生成槽位默认值/是否分片** | 固定 8 初值/可改；槽数只影响并行/增量 | 先按构建时间读数定；不继承旧 split16 |
| U8 | **函数表/生成范围** | 表全登记+闭包生成（建议）vs 只登记可达；strict 默认 | 02/lead 确认 |
| U9 | **验证文档域/已知路径最终集** | 默认按 11 §6.1 写 `docs/03-emulator/` 或需求/缺陷；若 lead 另开文档域再迁移；最小集建议 `KP-BOOT`/`KP-SAVE10`/`KP-QUIT`（S0-6 后），Full 加 `KP-LOGO`/`KP-TITLE-LIVE2D`/`KP-SAVE17`/`KP-SAVE20`/`KP-AGERC`（按 scope） | lead/用户；不从 `saves/` 新造；`KP-AGERC` 按 `ModuleScope` 分流 |
| U10 | **W1–W17/P0 的 gate 定位** | 前置 gate vs 逐步推进；哪些失败阻断 Full | 05/07/lead；W/P0 未运行=blocked |
| U11 | **guest 退出码跨端映射** | Windows 32 位/ mac 8 位；与 2/3/4 重码 | 07/10/12 确认；日志 origin/完整 code 必在 |
| U12 | **runtime 库切分/默认静态** | `guest_rt`/`host`/`shim`/CRT 目标数量与命名；静态 vs 共享 | 04–11 接口/lead；默认静态进产品 |
| U13 | **08/10/11 残余接口/构建需求** | 已产出；待定：`RttiModuleManifest`/`ExceptionPtrSiteTable` schema、host RTTI 符号扫描工具、`ShimCatalog`/wrapper 命名与 ABI 映射、`CrtResolvedTable` 落盘/schema、`CrtEntry` evidence、`CrtAbi`/`MathEntry` 映射 | 按各模块 §4/§8 待确认清单收敛；本文已消费/校验当前接口 |
| U16 | **`ModuleScope` 本轮默认** | AGERC 是否在本轮 03 生成范围（in-scope 03 根/body vs shim-only 01/10 answer）；D13 延后不能默认 stub | 01/10/11/lead；需显式选择并进 pin/验证（A29） |
| U17 | **`GuestEnvProfile` 默认/XP 变体** | FLS 默认 Present 已定；其余 profile 字段（OS/设备/显示/CPU 特征）与 `AbsentXp` 的开关/登记 | 01/10/lead；A10 |
| U18 | **RTTI/CRT/shim 生成物 schema** | 12 生成哪些头/表（shim catalog/wrappers、RTTI manifest/site、Crt route 表）与落盘/校验格式 | 08/10/11/12；H6 集成 |
| U19 | **T4Approval 文件/候选报告** | 字段已冻结（A33）；审批清单文件/02-03 T4 候选报告格式与落点 | 02/03/12；T4 未批准必须构建失败 |
| U14 | **W/P0 机器可用性** | 本机仅 macOS arm64（核实报告）；win64 需设备 | 05/07 排期；未跑不冒充通过 |
| U15 | **是否保留旧仓库工具的 CI/自动门禁** | 不以 hosted CI 为前提（以仓库实际设施为准）；新 app 按 CTest/命令本地验证 | 不假设 CI；本地方案 |


> **P6（已冻结，不再列未决）**：02 唯一根路径 = `register_module_functions(span<const ModuleFnDesc>)`；`ModuleFnDesc` 字段 `ea/module_id/root_kind/export_name/ordinal/owner/rva`（不含 ABI/`guest_fn32`）；`declare_root` 已删除；`register_module_function` 仅非根；01 `FunctionRoot`→`ModuleFnDesc` 1:1；02 派生 `FunctionEntry`/ABI/`guest_fn32`；`alloc_synthetic_fn_value` 保留。

> **A33/host-varargs（已冻结）**：`T4Approval` 字段 `site_ea/function_ea/owner/reason/evidence/abi_id`、默认清单为空、未批准 T4 ⇒ 构建失败/报告；T2/T3 不自动 T4（有期望 ABI→T3 typed trampoline；ABI 未知→T5/trap）。`wsprintfA` 是 host C++ varargs 入口（68 点=61 direct+7 IAT；arity 0:16/1:31/2:17/3:2/4:1/7:1；固定槽/顺序；**按需** `wsprintfA_fn32`/IAT；仅物化时表 `host-varargs`/非固定 `InvokerFn`（当前 68 点全折叠：无值/无表项/无写槽）；`FormatService` host 槽/`va_list`）；guest 自定义 varargs 6 个/252 点仍 guest `arg_area`/`va_list`。

> **IatSlotPlan / 当前 wsprintfA（已冻结）**：02 定义、03 填、12 校验、01 消费；`IatUseClass` 含 `CallOnlyFolded`，`materialize_value`/`materialize_entry` 按用途。当前 68 个可见点（61 direct+7 IAT）全部 `CallOnlyFolded`、无调用外 IAT 读/取址 → 无 `wsprintfA_fn32`、无 IAT 写槽、无 `wsprintfA` FnTableEntry；`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 保留；`FnKind::HostVarargs`/表项只在未来 address-taken/unknown indirect 需要时。验证必须允许/期望该省略，不能把未写判错。

> **A35 / `_sprintf_s`、`_printf` 已冻结**：两者保持 T（A35/D14），365+5 调用点走 guest varargs/`g32 arg_area`/guest `va_list`，不调用 `FormatService`、不走 R/F；`_printf` 的 SEH4 正常帧由 06。guest varargs 调用点 = 6 个自定义函数 252 + 365 + 5 = 622；`wsprintfA` 68 点另计 host-varargs S（10）。`CrtManifest`/`CrtResolvedTable` 中这两个入口 route=T；不要求 R/F host-varargs/`CrtEntry` host 标记；`FormatService` host reader 只服务 wsprintfA。U20 已关闭。

### 8.2 风险

| # | 风险 | 影响 | 缓解/验证 |
|---|---|---|---|
| R1 | 生成 C++ 体积/编译时间不可预期（数百 k 指令级语料 + host C++ 编译） | 构建慢/内存大/迭代迟滞 | 固定槽位/增量/默认无 LTO/生成头最小化/measured 构建时间（§3.4.3）；分区实验；只编译闭包；shard 调参；不把旧墙钟当新数字 |
| R2 | 生成源有 host UB/平台假设/编译器差异（FMA、long double、RTTI、异常） | 静默数值/行为差异 | `T-FP/T-EH/T-RTTI/T-SOURCE`、lint、两端汇编/探针；无 fast-math；禁止 host long double；无 LTO 默认 |
| R3 | Stage0 的 host EH 未真正关闭（MSVC/clang 行为不同；平台 unwind 仍存在） | Stage0 异常语义/构建目标失真 | 编译标志+对象检查+guest throw/fault 探针；T-EH；失败配置失败 |
| R4 | host 库异常泄漏进 guest，或 guest 异常被 host catch | 错误路径语义错/静默恢复 | noexcept guest-facing facade、shim/host 边界围栏、异常类型隔离（06/10）；注入探针；host fatal exit 4 |
| R5 | 生成物 stale/模式串用/清单不一致（旧 EXTERNAL_OBJECT 教训） | 跑错版本/旧语义 | mode 专用目录；生成 `--verify`；显式 CMake 依赖；构建后表/符号检查；pin/mode 一致失败 |
| R6 | pin/资产版本漂移或运行文件不同 | 生成物对错字节/启动 abort | 生成/启动双 pin；输入校验；不提供换文件开关；AGERC/安装树验证 |
| R7 | 旧 build 形状/closure/IR 假设回流 | 返工/语义错 | 硬清单 §7.3 + review；生成物不出现 `.ll`/旧 pin/closure 输入；新接口检查 |
| R8 | 无 oracle 导致验证不足/过度承诺 | 错判“正确” | 构建门+探针+W/P0+路径+偏差清单；记录 blocked/未运行；表述纪律；不把路径当 oracle |
| R9 | W1–W17/P0 未做或失败 | 主方案（host 栈/异常/SEH）可能局部/全量受限 | 按 owner 排期；失败局部映射（`[stack-arena §1.4.4]`）；不提前预设全量 fallback；构建/验证 plan 留 blocked |
| R10 | 已知路径不稳定/依靠旧 route | 验证成本/误报 | 私有 appdata/固定 save 副本/里程碑而非全状态；记录环境/版本；不写回 saves；路径失败分级 |
| R11 | 每个模块的接口/清单不断变更 | 返工/重复分析 | §4 接口先行；shared Pass A 只读；变更走评审；生成器 schema 版本 |
| R12 | 单 EA 特判/性能捷径；按函数名/EA 条件硬编码 ABI/arity/FP 宽度/行为 | 语义分叉/静默错/不可审计 | 规则闭世界；override/T4 数据+证据；`T-SOURCE`/生成物 identity-aware 扫描；报告 EA 决策；review/负例 |
| R13 | 构建树膨胀/磁盘/输出污染（多个 out/ 或日志入库） | 资源/冲突 | 一棵 out；gitignore；日志原文 `.tmp`；不新建 out-<name>；清理由人做 |
| R14 | 运行期日志字段/退出码与 07/10 不一致 | 验证不可判/自动化误判 | §5.3 表 + 07/10 确认；两端同 schema；validation 用 origin+exit |
| R15 | 宏/编译开关/CMake 选项被当成运行时切换 | 模式串用/静默降级 | mode 只编译期；生成清单/pin 校验；不提供运行期 `--mode` |
| R16 | 08/10/11 输入（RTTI manifest、ShimCatalog、CrtManifest）与生成物不同步/漏项 | 构建入口未定义/RTTI/CRT 语义缺口/运行时 miss | §6.2 门 4/7；manifest hash/输入 pin；`strict` 不通过即失败；H6 集成自测 |
| R17 | `CheckPolicy`/`Mode`/07 `FaultPolicy` 不同投影或 Stage0 误用 Full checked/相反 | fault 语义/性能/日志不一致 | B11/§3.5/§6.2 门 8；配置/模式合同失败；04/03/07 探针 |
| R18 | `ModuleScope` 默认/AGERC 选择漂移；shim-only 被当默认 stub 或 in-scope 未生成根 | 21 导出/菜单/反向回调失败；D13 被误实现 | B12/§2.3/§6.5；显式 scope 输入+pin；`KP-AGERC` 验收；不默认 stub |
| R19 | Profile/FLS 变体未进 pin/验证；`AbsentXp` 与默认混 | 启动路径/PTD 差异/unknown FLS 行为 | B13/§6.2；profile pin；`KP-BOOT`+FLS 探针；05/10/11 登记 |
| R20 | RTTI host 符号泄漏/`___TypeMatch` 双实现/CRT route 缺 owner 在构建期漏检 | 静默 host RTTI/语义分叉 | `T-RTTI`/符号扫描；A6/A31 构建门；`HostRttiLeaked`/`RttiTypeMatchRouteConflict`；11/08 探针 |
| R21 | T4 审批清单漂移/被当成默认兜底；T2/T3 自动 T4 或不批准 T4 漏检 | 运行期未知 ABI 路径静默变宽/语义分叉 | A33 构建门/报告（默认空、未批准失败）；T2/T3 typed trampoline/T5；03 仅批准站点；探针 |
| R23 | T1 静态 IAT 调用退化为 `lookup_fn32`/IAT load/invoker；必需 IAT 物化缺失/省略未报告；误把 `CallOnlyFolded` 未写判错；7 个 wsprintfA IAT 未全折叠 | guest-visible 值缺失/性能与语义退化/不可审计 | B20/§2.9；T-SOURCE/生成物扫描；PlanIat；7 IAT 验证读数；按需 required/omitted |
| R22 | guest/host varargs 误标；`wsprintfA` host-varargs 68 点/arity/固定槽/`wsprintfA_fn32`/**按需** IAT/表 tag 不符（当前 68 点全折叠：无值/无表项/无写槽） | guest 变参 ABI/格式错误；`wsprintfA` 静默错或宿主 `...` 污染 guest 语义 | A7/A24 构建门（68 点/arity、固定槽、`FormatService` host 槽、非固定 `InvokerFn`）；guest varargs 622（6/252+365+5；`_sprintf_s`/`_printf` T，A35）；探针 |

### 8.3 需要实验（先做小切片）

1. **工具链合同**：MSVC/Apple Clang 上 `T-FP/T-EH/T-RTTI/T-SOURCE` 实际读数（FMA、long double、`-fno-exceptions`、无 EH 对象检查、Full unwind/LSDA）；`T-FP` 覆盖生成 TU + 09 helper/runtime；`T-EH` 区分普通 Stage0 与 S0-6B；`T-RTTI` 做 host RTTI 符号扫描。需 win64 真机。
2. **生成源规模/构建时间**：选取若干真实模块/闭包，生成 C++、测 TU 数/源大小/编译时间/内存；决定默认槽位和是否 LTO 实验（只作读数，不当承诺）。
3. **确定性**：同输入两次生成 hash；换构建路径/不同 host 不污染生成源。
4. **CMake/增量**：生成源 write-if-changed、单函数改动只重编其 TU（保持头稳定）、模式切换无旧对象混入、生成器/PE 改变触发。
5. **Stage0 no-EH 与边界**：Stage0 生成样例无 host EH landing pad（不是“无 unwind 表”）；S0-6B 单函数/TU 子配置单独检查；host 库异常穿越 → host fatal；guest throw/fault → terminate；MSVC 默认行为核对。
6. **两端编译/链接**：同一生成源两端编；函数表/链接不裁剪；C++ EH/SEH/stack probe（W3/W4/W10）与 build flags 配合。
7. **W1–W17、P0**（owner 05/07）：按 §6.4 作为 `ValidationPlan` 实验；结果决定 fallback/Full 范围。
8. **已知路径 runner**：路径格式/里程碑获取（含 private appdata、save 复制、退出）；在两端各跑最小路径；不先求全量。
9. **错误注入**：生成期未覆盖/ABI/EH/FP/CRT/RTTI/shim/catalog/manifest/`guest_fn32`/scope/profile 负例；运行期 throw/fault/int3/table miss；确认 exit/`exit_kind`/07 `origin`/日志字段；不静默。
10. **记录/报告**：验证记录模板、`ReproRecord`（含 mode/ModuleScope/profile/check policy/`exit_kind`）、失败最小化演练；确认不会写 `saves/`/不把日志入库。
11. **A33 T4/typed trampoline**：注入未批准 T4 站点/T4Approval 缺字段/重复/ABI 不符、T2/T3 tag 不匹配，确认构建失败或 T3 typed trampoline/T5 trap（不自动 T4）；记录报告字段。
12. **host-varargs**：验证 `wsprintfA` 68 个可见点（61 direct+7 IAT）、arity 分布、固定槽/顺序；当前全部折叠且无数据读/取址 → 期望无 `wsprintfA_fn32`/无 FnTableEntry/无写槽（不判错），`ShimCatalog` 的 `HostVarargsEntry`/`is_host_varargs`/`int`/`fixed_arity=2`/`max_vararg_slots=7` 保留；仅未来 address-taken/未知间接时物化函数表 `host-varargs`（非固定 `InvokerFn`）与 IAT 值；`FormatService` host 槽/`va_list`；guest 自定义 varargs 6 个/252 点仍 guest `arg_area`/`va_list`；**另验 A35：`_sprintf_s`/`_printf` route=T（`CrtManifest`/`CrtResolvedTable`）、365+5 走 guest varargs、不调用 `FormatService`、无 R/F host 标记、`_printf` SEH4 正常帧由 06、guest varargs 合计 622**。
13. **identity-aware 扫描**：注入 `if (fn_ea == ...)`/`if (fn_name == ...)` 选择 ABI/arity/FP 宽度/行为的生成源，必须由 `T-SOURCE`/生成物扫描拒绝；外部目录/函数表/`AbiFacts`/T4Approval/诊断白名单不误报。
14. **IAT T1 直调/按需绑定**：注入 T1 IAT 调用点仍 lookup/IAT load/invoker（必须失败）、必需物化缺失（必须失败）；当前 `wsprintfA` 68 点全折叠且无数据读/取址 → 期望无 `wsprintfA_fn32`/无 FnTableEntry/无写槽，验证不判错；若注入数据读则按 `IatSlotPlan` 物化；核对 7 个 IAT 点与 01/02/03 plan 一致。

### 8.4 工作量切片（`[估]`，单工程师；含设计/实现/自测；不含 03 生成器/02 ABI/04–11 主体）

| 切片 | 内容 | 依赖 | `[估]` 人日 |
|---|---|---|---:|
| T0 | 12 合同/数据模型/schema/输入 pin 方案/生成器协议/验证计划骨架；与 01/02/03/04/05/06/07/08/09/10/11 接口对齐（含 `ModuleScope`/profile/CheckPolicy/AbiFacts/FaultRecord、`T4Approval`、host-varargs/`wsprintfA`） | 方案/设计；各模块接口 | 2–4 |
| T1 | 构建骨架：CMake presets/目标/`out`；runtime/库链接；生成源注册（固定槽位）；生成 08 RTTI/shim catalog/CRT route 输入头/表/报告；无生成物不产产品；mode/`ModuleScope`/profile/CheckPolicy 配置 | T0、03 生成器接口、08/10/11 接口 | 4–6 |
| T2 | 生成编排：BuildGraph、输入消费（RTTI/shim/CRT manifest、route/ABI/ `MathEntry`、`T4Approval`/T4 候选、host-varargs 声明/68 点/arity、IAT 折叠/按需绑定、identity-aware 生成物扫描）、确定性 emit、write-if-changed、GenUnit 分配、清单/report、生成物自检 | T1、01/02/03/06/08/09/10/11 | 5–8 |
| T3 | pin/输入校验/自检/错误码/诊断 schema/构建报告（含 `ModuleScope`/profile/FLS/`guest_fn32` 唯一性/RTTI/catalog/CRT 输入、T4 审批/未批准报告、host-varargs 68 点/arity/**按需** `wsprintfA_fn32`/IAT（当前全折叠无值/无表/无写槽，按 `IatSlotPlan` 校验不判错）、identity-aware 扫描报告） | T0、01 pin、02/10、T2 | 3–5 |
| T4 | 编译合同与探针：`T-FP/T-EH/T-RTTI/T-SOURCE`（`T-FP` 覆盖 09 helper/runtime；`T-EH` 普通 Stage0/S0-6B；`T-RTTI` 符号扫描），两端 flags，生成源 lint，汇编/对象检查 | T1、09/06/08、两端机 | 4–6 |
| T5 | Stage0/Full 模式切换、模式合同检查、Stage0 no-EH/宿主异常围栏、`CheckPolicy`/`FaultPolicy`/`ModuleScope`/profile/FLS 模式矩阵 | T1/T2/T4、04/05/06/07 | 3–5 |
| T6 | 探针 harness/注册（check/subprocess；类别接入；两端；只提供 harness/判据框架，模块出向量/判据；不重算 08/09/11 语义；含 T4/T2/T3 typed trampoline、host-varargs/`wsprintfA` 68 点/arity、IAT 直调/按需绑定、identity-aware 负例探针） | T1、各模块探针；T4 | 3–6 |
| T7 | W1–W17/P0 harness 接入与记录（实验本身由 05/07 计；注意 10 的 W0–W12 是工作切片，不是 12 的 W 实验） | T1/T6、05/07 | 2–4 |
| T8 | 已知路径 runner/记录模板/私有 appdata/repro/最小化（10 只给 shim 侧接口/期望，runner/记录归 12；不与 10 W12 重复） | T1/T6、saves/路径素材、10 接口 | 3–6 |
| T9 | 文档/结果记录/审查/收口（含旧假设清理/08/10/11 集成对账） | 全部 | 1–3 |
| **合计** |  |  | **30–53（点估约 41）** |

- 依赖/顺序：**T0/T1** 先行（接口冻结才不至于返工）；**T2/T3** 随 03 的最小生成竖切；**T4/T5** 与 06/07/09 模式/终止合同先行；**T6** 随各模块探针逐步接入；**T7** 等 win64 机/W/P0 排期；**T8** 在最小可运行路径出现后启动；**T9** 持续。
- **命名注意**：§8.4 的 `T0`–`T9` 是 12 的工作切片编号；A33 的 **T4** 是 02/03 的间接调用分类（`T4Approval`），二者不是同一概念。
- **成本边界（M18）**：12 的 `[估]` 不与其他模块简单相加：08 的 `exception_ptr`/SEH4 集成与 06/07 的异常成本不重复计（08 §8.4 默认合计不含 06/07 的 EH/SEH4；12 只消费 manifest/探针/构建）；10 的 W0–W12 是工作切片，12 的 T7 是平台实验 harness、T8 是路径 runner/记录，不重复计 10 的 shim 实现；12 的 T6 只做 harness/注册，模块（08/09/11 等）提供判据/向量；11 的 CrtManifest/route 语义与 12 的校验/构建不重复计；A33 T4 审批/未批准报告、host-varargs 68 点/arity/**按需** `wsprintfA_fn32` 校验与 §2.8 identity-aware 扫描与 §2.9 IAT 直调/按需绑定校验已含在 T0/T2/T3/T6，不另加总预算（02/03/10/11 的语义/实现不计入本表）。
- **不计入**：01 装载/模块/启动（9–19，`[01 §8.4]`）、03 解码/IR/C++ 生成（30–55 人日，`[03 §8.4]`）、02 ABI（28–46）、04（20–33）、05（20–36）、06/07（完整异常/故障成本）、08/10/11、09（10–20）的实现；W1–W17/P0 实验本身另计（W 3–6 人日平台工作，P0 3–6 人日，`[summary §7]`/`[05 §8.3]`）。上述估算与其它模块有重叠，**不能简单相加当总预算**；01/02 等也不把本表的 12 增量重复加回。
- 建议顺序：先做 T0/T1 + 03 的最小生成竖切（整数/简单帧/调用）→ T2/T3/T4（确定性/清单/探针）→ T5（模式合同）→ T6/T8（探针/路径）→ T7；完整异常集依赖 06/07 的范围裁决。

### 8.5 本模块完成判据（建议）

1. **管线可重复**：同一输入/配置下，生成源/清单逐字节确定；`--verify-generated` 可重复通过；两端可编译/链接；产品不在缺生成物时伪装可运行。
2. **边界清晰**：运行期没有 decode/lift/解释路径；函数表/trap/pin 行为明确；所有生成期识别/决策可由清单/报告追溯。
3. **模式/检查合同**：Stage0 与 Full 产物/编译/清单不混；普通 Stage0 生成 TU 关闭 host C++ EH 且由探针确认（判据为无 landing pad/异常处理器，不是无 unwind 表）；S0-6B 仅显式窄子配置；Full host EH/unwind 可用且可传播函数不得 `-fno-exceptions`；`CheckPolicy`/`FaultPolicy`/`Mode` 同投影；宿主库异常不外泄；模式切换可重配复现。
4. **错误响亮**：所有未覆盖/冲突/缺接口（含 08/10/11 manifest/catalog/route、`guest_fn32` 唯一性、scope/profile）在构建期报错（EA/函数/原因）；运行期 trap/terminate 有日志/退出码；无静默降级/per-EA 特判。
5. **验证有据**：构建门、探针、W/P0（或 blocked）、已知路径（含 `KP-AGERC` 按 scope）、错误注入、复现记录均可按 §6 执行；记录带命令/日期/构建/mode/`ModuleScope`/profile/check policy/存档/pin；无 oracle/bit-identical 要求。
6. **复用/集成分界**：旧基础设施只按 §7 复用；旧 LLVM IR/split/LTO/closure/派发表/旧 oracle 不成为前提；08/10/11 的设计接口是当前输入（不是旧实现），12 不重复其语义/成本；08 的 exception_ptr/SEH4 与 06/07 不重复计。
7. **未决透明**：§8.1 的未决项不被静默裁决；在接口/清单/报告中留下待确认标记。

---

### 附：与关键报告/模块的对应索引（便于复核）

- 构建输入/模块/pin：`[startup-loading §0/§1.8.2]`；`[01 §1.4/§4/§5]`。
- 指令/生成/生成物组织：`[instruction-census §0/§1.7]`；`[03 §3.12/§3.13/§5/§6]`。
- ABI/函数表/严格模式：`[02 §4/§5/§6]`。
- 内存/arena/构建检查：`[04 §4.10/§5/§6]`。
- 栈/线程/TLS/W1–W17：`[stack-arena §1.4]`；`[05 §6.4/§8.3]`。
- EH/SEH/Stage0/正常退出：`[cost-eh §9]`；`[06 §3.1/§5/§6/§8]`。
- fault/退出码/P0：`[07 §4.6/§5/§6/§8]`；`[summary §7]`。
- FP/编译合同/偏差：`[fp-persistent §1.6]`；`[09 §3.12/§5.5/§6/§8]`。
- 线程范围/已知线程触发：`[threads §5.4/§5.5]`；TLS/PTD：`[tls-lifecycle §1.6]`。
- 决策口径：`decisions.md` D1–D13；`summary.md` §0/§7。
- 旧构建设施：`apps/emulator-lift/CMakePresets.json`、`apps/emulator-lift/CMakeLists.txt`、`apps/emulator-lift/cmake/functions.cmake`、`apps/emulator-lift/src/gen/CMakeLists.txt`、`apps/emulator-lift/tests/{check.h,support/subprocess.*}`、`apps/emulator-lift/tools/clean-appdata.sh`、`saves/README.md`、`docs/03-emulator/{observations,defects,measurement}.md`（只作机制/素材，旧形状不继承）。
- 复核集成：`08 §2/§4/§6`（RTTI/exception_ptr/host RTTI off）；`10 §2.3/§3.2/§3.12/§4.1/§6`（ShimCatalog/ShimDecl/Profile/FLS）；`11 §2.8/§4.1/§4.9/§6`（CrtManifest/CrtResolvedTable/CrtAbi/MathEntry）；`02 §4.2.2`（ABI canonical）；`03 §4.1`（AbiFacts/FaultSiteDesc/state_thunk）；`04 §4.6`（Mode/CheckPolicy）；`05 §3.9.1`（FLS）；`06 §2.10`（NormalExitSpecial）；`07 §1.4 FB-D5/§4.1/§6.2`（FaultPolicy/FaultRecord/日志）；`09 §3.12/§4.2`（MathEntry/FP 合同）；`RESOLUTIONS.md`（A1–A32）；`review-a.md`/`review-b.md`/`review-b-post.md`（H6/M 条目与 12 的 R5/R6、B3/B4 复核）。
