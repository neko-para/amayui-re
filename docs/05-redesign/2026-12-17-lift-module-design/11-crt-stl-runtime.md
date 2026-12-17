# 11-crt-stl-runtime — guest CRT/STL 运行时策略与 helper 替换/转发

> **性质**：模块 11 的技术设计（设计文档，不是实现）。
> **范围**：guest CRT/STL 代码的 **T（翻译）/ R（替换为等价实现）/ F（转发 host helper）/ S（Win32 shim，交 10）**
> 路线、helper 识别、ABI/handle/thread-state 合同、PTD/TLS/FLS 的 11 侧接口、标准/可观察行为、两端差异、验证与切片。
> **日期**：2026-12-17（Asia/Shanghai）。**基线**：`docs/05-redesign/2026-12-17-lift-technical-plan.md`、
> `docs/05-redesign/2026-12-17-lift-verification/`（先读 `decisions.md`、`summary.md`）、
> **本目录 01–12 均已产出**（`12-build-validation.md` 是构建域）；本文按需引用
> `01`、`02`、`03`、`04`、`05`、`06`、`07`、`08`、`09`、`10`、`12`，接口以各自 §4/§9 的复核修订版为准。
> **不设计**：PE 装载/启动（01）、ABI/函数表（02）、指令解码/生成框架（03）、内存/allocator 本体（04，只接口）、
> 线程栈/线程本体（05，只接口）、C++ EH/SEH4 语义（06，只接口）、硬件 fault/translator（07，只接口）、
> RTTI/exception_ptr 具体实现（08，只接口）、FP 数学/转换/fenv 语义策略（09，只接口）、Win32 shim 本体（10，只接口）、
> 构建管线（12）。本文只定义 **CRT/STL 层的 route/helper 合同与接口**。
> **口径来源**：`decisions.md` D1–D13、`summary.md` §0.1（平台同等、shim 不透传、RTTI 直接支持、线程只 DSound+WinMM、
> 验收用存档/已知路径、不设 oracle、x87→double、EFLAGS 跨函数 helper 内部、`_set_se_translator`/PTD/TLS 按 05/07、旧实现只作素材）。
> **标签**：`[已核]` = 核实报告已给；`[推断]` = 设计推断；`[待核]` = 需要运行期/两端实验；`[估]` = 人日估计（不是承诺）。

---

## 2026-12-17 复核修订（处理 / 裁决 / 待确认）

> 依据：`RESOLUTIONS.md`（A1–A32）、`review-a.md`、`review-b.md`、`decisions.md` 与各模块 2026-12-17 复核修订版。
> 只改本文件；不改 `RESOLUTIONS.md`、review、归档/方案/代码。A#/B# 指 `RESOLUTIONS.md`；H/M/L 指 review-a/b。
> 本节的“已落实”均同时落到正文；未列的原有 `待确认` 仍以正文 §4.10/§8.2 为准。

### 已处理 / 已落实

| 复核项 / 裁决 | 处理（11 的落点） |
|---|---|
| **A21**（review-b M1）：五值 route / EH runtime owner | **11 五值 `CrtRoute{T,R,F,S,Abort}` 是生成/运行期真源**；06 的 `EhOwnerRoute{T,R,A}` 只存三值并引用 11 route（`T→T`、`R→R/F/S`、`A→Abort`）；**06 拥有 EH runtime 实现**（`eh_runtime`/`__CxxThrowException`/异常对象/匹配/SEH4/`terminate` 等），11 只登记 route/owner/声明，07/08 引用 06。`__CxxThrowException` = 11 **R(06)**。见 §3.1/§3.2.2/§3.10/§4.9。 |
| **A6**（review-a H6/M10；review-b H3/M10）：`___TypeMatch` | **`___TypeMatch` 固定 R(08)**（08 `rtti::type_match` helper 为 canonical；默认不生成 guest T 版本，不做 06/08 双实现）；`type_info::operator==`（`td_equal`，TD+9）保持 T/正常 RTTI，只用于 `FindHandler` 异常规格/其它 `operator==`；06 的通用 catch 匹配调用 08 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`。见 §3.2.2/§3.10/§4.9。 |
| **A31**（review-b M16/M20；review-a L2）：ABI/清单/MathEntry 映射 | `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` **正式映射到 02 `GuestAbi`/`AbiId`/`CallSiteAbi`/`FunctionEntry`**（11 `CrtEntry` 加 `abi_id`；`host_signature`=`HostTypeSpec`；`host_symbol`/`address_taken_ok` 与 02 表对齐）；03 消费 `CrtManifest`，12 读 `CrtManifest`/`CrtResolvedTable`。**数学/转换/fenv 的 canonical 输入是 09 `MathEntry`**；11 由 `recommended_route`/`impl`/`errno_policy` 生成五值 `CrtEntry`（`FpRoute::Translate→T`；`Replace`+`HostLibm→F`；`Replace`+`PortableShared/SelfConversion/ConstantFenv→R`；`Abort/Unsupported→Abort`）；09 `FpRoute` 与 11 五值同步，不再两份真源。见 §3.11/§3.7/§4.1/§4.7。 |
| **A17**（review-a M4；review-b M4/M13）：FP 异常/SEH4/CRT route | `__XcptFilter` 唯一 owner = **11 T(full)** + **09 `FpExceptionMap` 码表** + **06 调用/消费**；07 只给 `FaultRecord`/`GuestExceptionView`/record。`__except1/2`/`__raise_exc*`/`__handle_exc`/`__87except`/`__start*ErrorHandling`/`__check_range_exit`/`cintrinexit` 默认 **M1 为 R(09)/不生成**，直接到达 trap/terminate；M2 才 T。`___set_fpsr_sse2` 由 11/09 route（M1 替换/不生成/帧消失；M2 T 带 SEH4 AV/ILL filter）。11 的 D 表是 09 `MathEntry` 的投影，不再独立维护第二份数学真源。见 §3.2.2/§3.2.3/§3.7/§3.10。 |
| **A10**（review-a H11；review-b M6）：FLS 导出面 | **默认 `GuestEnvProfile.fls_exports=Present`**：10 catalog 导出并真实实现 4 个 `Fls*`；11 `__mtinit` 走 FLS、`_freefls` 释放 PTD；**`AbsentXp` 仅作显式 profile 变体**（`__mtinit` TLS fallback、`_freefls` 不执行、PTD 释放差异、验证矩阵由 11/05/12 登记）；10 不得把两者当同一默认。见 §3.9/§4.5。 |
| **A9**（review-a H10；review-b M10/N6）：PTD 归属/accessor | **PTD 归 11/guest CRT**（0x214）；11 是 PTD 字段 owner/**accessor**（`crt::ptd::current_ea/read/write` 等，`+0x80/+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`）；05 只提供 `GuestThreadCtx::eh_state*`/`fault_state*` 槽（06 放 `EhThreadState`、07 放 `ThreadExceptionState`）；06/07 经 11 accessor 读写；07 的 `ptd_ea` 经 11 accessor（不再写 01/05 提供）；08 不直接读写 PTD。见 §3.9/§4.3/§4.4/§4.5。 |
| **A13/A23**（review-a M9；review-b M3）：启动 `exception_ptr` / `__ExceptionPtr` | 唯一 `StartupExceptionPtrRoute{Keep,Stub}`（08/11 共同来源，默认 **Keep**）；11 的旧 A/B 只是 `Keep/Stub` 别名，06 的 `Stage0Disposition`、01 的 `has_init_bad_alloc_exception`、12 的构建标记均从它派生；`Stub` 需等价物（`ExceptionPtrStubUnproven`），默认不选。`__ExceptionPtr` 是用 `CT.copyFunction` 独立复制的 guest 对象（0x54 B，CTA copy/dtor）；**06 不替它释放**；启动 Keep 不读 PTD/不调 current_exception；06 的 `on_exception_copy/release` 仅 G/H 或显式 host exception_ptr 引用。见 §3.6.2/§3.8/§4.6/§5.3。 |
| **A7**（review-a H8；review-b H4/N3；**host-varargs 例外**）：ABI/varargs | 02 canonical 术语为准。**guest 自定义 varargs / guest T**：`g32 arg_area`（+可选显式 `u32 slot_count`），禁止按值 host 结构体/`VarArgSpan`/把 host `va_list` 当 guest `va_list`。**host-owned varargs 例外（10 shim / 11 R/F host 实现）**：`wsprintfA` 等 host 入口可直接是 host C++ 变参（`...`）；每个 guest 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 占两槽）；shim 用 host `va_list` 读 `u32` 槽后按格式重建；**不走 guest `arg_area`/guest `va_list`**；函数表标 **`host-varargs`**，不能套固定 `InvokerFn`；本版 `wsprintfA` 68 个可见点（61 direct + 7 IAT）均为静态 direct/IAT，可按 **T1** 直接调用。`_sprintf_s`/`_printf` 当前 **T 主/R 备、非 F**：T 仍走 guest varargs/`arg_area`；若改 **R/F** 则按同一 host-varargs 形态；**该 T vs R/F 是未决 route 决策，11 不擅自改**。`_vsprintf_s` 等显式 `g32 va_list` 保持 guest `va_list`。见 §3.5/§3.11/§3.12/§4.8/§8.2。 |
| **A24**（review-b M5）：FormatService / `wsprintfA` 上限 | **11 拥有 `FormatService`**；**10 的 `wsprintfA` 强制调用**（10 只做 API 校验/写入/NUL/返回值）；`wsprintfA` 的 **1024 字符上限**按 Win32 文档，旧 4096 护栏不是新方案合同；`%n` 政策由 10 的 API 合同明确（默认不支持/拒绝），11 实现；`_sprintf_s` 等按标准/文档。**host-values 输入**：`wsprintfA` 是 host C++ 变参入口（A7 例外），`FormatService` **必须接受 host 槽读取器/`va_list`**（每个 guest 4 字节槽作为 host `u32`；64-bit/double 两槽），不再强制 guest `g32 arg_area`/guest `va_list`；若 `_sprintf_s`/`_printf` 改 R/F 也走 host-varargs；T 路线仍 guest `arg_area`/`va_list`。10/11/12 对齐；见 §3.5/§3.12/§4.8。 |
| **A26**（review-a M1；review-b M8）：内存 helper | 用 04 canonical `mem::copy`（不重叠）/`mem::move`（可重叠）/`mem::fill`；`_memmove` 必须 `move`；`_memcpy` 重叠按目标语义单列（**默认 copy/UB**），11/03 不擅自改用 move；`_memset` 用 `fill`；删除 `mem_copy`/`mem_set` 平行命名；R kernel 按 04 Mode 的 Full checked/Stage0 trap 策略。见 §3.2.1/§3.3/§4.2。 |
| **A30**（review-b M14；review-a L5）：`-fno-exceptions`/S0-6B | 普通 Stage0 生成 TU 关闭 host C++ EH（12 B8）；11 的 Stage0 CRT/STL T 代码/异常对象不依赖 host EH；`__CxxThrowException` R(06) 终止；S0-6B 只按 06 `NormalExitSpecialOverride` 作为显式单函数/TU 子配置；完整集/可传播 guest 异常的 T 函数不得 `-fno-exceptions`；12 的 `T-EH` 区分普通 Stage0 与 S0-6B。见 §5.2/§5.3/§6.2。 |
| **A28/A29**（review-b M11/M12） | 退出码：构建 0/1/2（12）；运行 0 正常 / **2 启动/pin/配置失败（01/12；11 的 manifest/pin/config 类失败按该归属）** / 3 guest trap/terminate（07/06）/ 4 host 内部（07/10）；11 不定义独立码，按类交给 owner。`ModuleScope`：AGE 恒在；AGERC 仅在本轮生成范围才作为根/需 manifest；shim-only 时不生成 03 body，导出由 01/10 回答，11 的“无 manifest 拒绝”只在该 scope 适用；D13 延后不得用默认 stub。见 §2.6/§5.1/§5.2。 |
| **A27/A32/A19/A14/A22**（review-b M9/M22、A19/A14、M2） | `EncodePointer`/`DecodePointer` 是 32 位不透明值：`__ExceptionPtr` 的 `DecodePointer` 结果是 guest 数据地址（`ThrowInfo`），只有函数值进 02 表；`_RethrowException`/G/H 重抛显式 gate 到 06 `raise_cxx_from_record`（默认 N 不提供）；R 内存 kernel 使用 04 Mode 检查（Full 默认显式）；`IsProcessorFeaturePresent(10)=1` 由 09 唯一定义、01 消费、10 转发；SEH4 正常 `__finally`/cleanup 由 06 T 翻译，`___DestructExceptionObject` 的 host 生命周期由 06 唯一 owner（11 标 R(06)，T 路线不生成该钩子）。见 §3.4.1/§3.8/§3.10/§4.6/§4.9。 |
| review-a M4/M8/M9/M10/M12；L4/L6 | 分别并入 A17/A12-A13/A6/A29；**L4 归 03/06 的 prologue/Stage0 归属，不在 11 的 route/接口内**；**L6 纳入 11 的 FP 合同**（09/11 helper/runtime 编译单元同受 12 `T-FP` 约束；见 §6.2/§8.2）。A12：11 `CrtCallOverride` 只**引用** 06 的 `NormalExitSpecialOverride`（不另造字段）；03 消费、12 验证、01 接缝。见 §3.10/§4.1/§5.3。 |
| **A33**（T4 审批）：02/03/12 与 11 调用点 | **T4 不是默认/兜底**，只有显式批准清单（按站点/EA：`site_ea`、`function_ea`、owner、reason、evidence、`abi_id`）才可生成/使用；默认清单空。T1/T2/T3 的 ABI/tag 不匹配：有期望 ABI → T3 typed trampoline；ABI 未知 → T5/trap；**禁止 T2/T3 自动降级 T4**。02 增加 T4 批准类型、03 只对批准站点生成、12 构建期发现未批准 T4 即失败。11 的 `CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` **不是 T4 批准**，不自行生成/批准 T4；`wsprintfA` 68 点为静态 direct/IAT、按 T1（无 T4）；`_sprintf_s`/`_printf` 若选 R/F host-varargs，出现间接/未知 ABI 站点时由 02/03/12 按 A33 审批，11 只维护 route/表项；见 §3.11/§4.1/§6.2/§8.2。 |
| review-b M2/M3/M5/M6/M8/M13/M14/M16/M17/M20/M21 | M2 并入 A22；M3 并入 A23；M5 并入 A24；M6 并入 A10；M8 并入 A26；M13 并入 A17；M14 并入 A30；M16/M20 并入 A31；**M17**：`__ftol2_sse_excpt`（0x4E82DC）有函数体、**R(09)**（不是“仅标签/不可达”）；`_strgtold12_l` 整链 **R(09)**（M1 不 T；删“需 80-bit/T 主”待核）；M21（CreateThread/MsgWait/A16）不属 11，由 05/10 处理。见 §3.2.3/§3.7/§8.1。 |
| stale refs（review-b S12/S13/S20/S21） | 头部输出列表改为 `01–12`（12 为构建域）；删除“09 尚未定 M1/M2”，按 09 已定 M1 主方案/M2 选项；`crt_manifest_missing` 的引用改 `01 §1.4/§4.3`（A29）；`06 §9/§3` 改 `cost-eh §9`/06 §3；12 读取 `CrtManifest`/`CrtResolvedTable`；见 §0.3/§3.7/§5.1/§8.1。 |

### 仍待确认（不静默裁决）

1. **09 的 F/R**：M1 主方案已定；具体入口的 `MathImpl::HostLibm`（→11 F）vs `PortableShared`/`SelfConversion`（→11 R）由 09 `MathEntry.impl` 决定，11 只按 A31 映射；host libm 跨端差异登记。
2. **02**：`CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` 的 02 别名/字段视图（§4.2.2）最终落地；`CrtEntry` 的 `AbiId`/`CrtEntryView`；`host_symbol`/`address_taken_ok` 与 02 表/取址的具体字段；`__ftol2_sse_excpt`/`_strgtold12_l` 的 02 入口（PROC/label-only）与取址/间接闭包。
3. **03**：消费 `CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 的最终形状；`CrtCallOverride` 引用 06 `NormalExitSpecialOverride`；helper ST0/flags/varargs/`va_start` lowering。
4. **06**：EH runtime 实现/接口签名（06 §4.3/§4.6）；`terminate`/`_inconsistency` 是否保留 guest T（当前默认 R(06)）；`__CxxUnhandledExceptionFilter`/UEF；`_InitBadAllocException` Keep/Stub（当前默认 Keep）；SEH4 per-owner route 的逐项填写；`NormalExitSpecialOverride` 的 S0-6A/B 使能。
5. **07**：translator A（已选）/B 回退；`get/set_translator` 经 11 accessor；`_CallSETranslator`/FindHandlerForForeignException 由 06 runtime 引用；07 只给 record/搜索；`raise_cxx_from_record` A32 默认 N 不提供，`_RethrowException`/G/H gate。
6. **08**：`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T 默认（08 可 R）；`___TypeMatch` 恒 R(08)；`__ExceptionPtr` Keep/Stub 由 `StartupExceptionPtrRoute`；`current_exception` 默认 N gate；`__uncaught_exception` 的 PTD `+0x90` 同步/替换。
7. **05/10**：`GuestEnvProfile.fls_exports` 默认 Present 的 catalog/回调/`_freefls`/PTD 释放；`AbsentXp` 显式变体；`GetLastError`/TLS/PTD 释放；05 的 `eh_state*`/`fault_state*` 槽生命周期。
8. **10**：`FormatService` 的 11 接口/10 调用契约（1024 字符、`%n` 默认拒绝、CP932/`%C/%S`、返回值；**host 槽读取器/`va_list`**）；`wsprintfA` 的 **host C++ 变参/68 点**；`Fls*` 导出/回调；`EncodePointer` 数据/函数边界；`SetUnhandledExceptionFilter`/UEF；`IsProcessorFeaturePresent` 转发 09。
9. **12**：`CrtManifest`/`CrtResolvedTable` 消费/落盘；`module_scope`；退出码 2 归属；Stage0/Full TU 的 `-fno-exceptions`/S0-6B 单函数/TU 子配置；`T-EH`/`T-FP`（含 helper/runtime，L6）；pin/profile/依赖。
10. **用户/父级**：S0-6A/B（正常退出）；Stage 0 是否首阶段；`current_exception` G/H 是否支持；M2 是否投入；`_strgtold12_l` 正常可达性 `[待核]`（不影响 R(09) route）；AGERC 本轮 `ModuleScope`。

---

## 0. 速览

### 0.1 一句话

**guest 的 CRT 与 STL（静态链接进镜像的 MSVC x86-32 代码）默认按目标代码翻译（T）；只有一张闭集 allowlist 走
R / F / S。** 不替换整套 CRT，不把 guest 容器/异常/字符串对象交给宿主标准库；PTD 仍是 guest 对象，TLS/FLS 值由 05/10
提供；C++ EH/SEH4 的运行时符号由 **06** 承接（EH runtime owner，A21；07/08 提供 helper；route 记 R(06)）；数学/转换按 09 的策略；Win32 导入一律 S（10）。

### 0.2 本模块自行确定、且是本文其他章节前提的设计裁决

| # | 裁决 | 依据 / 后果 |
|---|---|---|
| C1 | **默认 T**：guest 镜像里的每个函数（含静态 CRT/STL、折叠函数、业务代码）默认为翻译；`sub_*`/`_name`/是否 collapsed/是否被业务调用 **都不是** route 依据。 | 管线与 01 L1（执行 guest 入口）、方案 §1.2/§1.8 一致；不需要先做易错的“CRT vs 业务”分类。 |
| C2 | **R/F/S 只来自构建期 allowlist**：按 `(module, PE sha256, EA)` 建条目（`symbol` 仅证据/诊断）；allowlist 之外的 helper 形状不得 T，必须 abort。 | 避免“漏一条就静默错”；新 helper 由构建期发现 + 人工裁定，不靠运行期名字。 |
| C3 | **R = 替换等价实现（owner：11 内存 kernel；06 EH runtime；07/08/09 的专用 helper；09 数学）；F = 转发 host libc/libm/libc++；S = IAT 导入由 10 的 shim 实现。** 三者都**不把 host 对象/64 位指针/宿主容器放进 guest**。 | 方案 §1.1/§1.2/§1.10；D2；A21（EH runtime 归 06）。 |
| C4 | **PTD 保持 guest 对象**（0x214 字节，guest 堆分配；05 §4.4、`tls-lifecycle.md` §1.2）；**PTD owner/accessor 是 11/guest CRT**（A9）；11 的 `__getptd*`/`__initptd`/`__freeptd`/`_freefls` 走 T；05 只提供 `eh_state*`/`fault_state*` 槽；06/07 经 11 accessor 读写。 | 05 §3.10/§4.5（A9）、07/06 引用；避免 host `thread_local` 与 guest PTD 双轨。 |
| C5 | **translator 存储 A（已定）**：`_set_se_translator` 走 T，写 guest PTD `+0x80`；07 的 `get_translator/set_translator` 经 11 PTD accessor 读/写同一位置。仅当 11 自己改选 B（host 存储）才把 `_set_se_translator` 改 R(07)；07 已按 A 冻结（FB-D4）。 | 07 §3.7.1（FB-D4/已选 A）；`tls-lifecycle.md` §1.2.2；`seh-bridge.md` §1.1。 |
| C6 | **数学/转换/fenv 以 09 `MathEntry` 为 canonical 输入（A31）**；09 已定 **M1 主方案/M2 选项**。11 按 `recommended_route`/`impl`/`errno_policy` 生成五值 route：`Replace`+`HostLibm`→F；`Replace`+`PortableShared/SelfConversion/ConstantFenv`→R；`Translate`→T；`Abort/Unsupported`→Abort。`__ftol2*` 为 R(09)；fenv/错误 helper M1 为 R(09)/不生成或常量模型。 | D9/D11；`09 §0/§4.1/§4.2`（A17/A31）；`fp-persistent.md` §1.6；`fp-rounding.md` §1.7。 |
| C7 | **不替换整套 CRT/STL**。需要替换的仅：ABI/编译器 helper、内存 kernel、数学/转换/fenv（09）、EH runtime（**owner 06**；07/08 只提供 helper）、RTTI/exception_ptr（08）、以及上面 allowlist 的少量函数。 | 整套替换要重写启动/stdio/locale/STL/异常语义；旧原型只证明局部可做（`prototype/system-lib/REPORT.md`），不是需求。 |
| C8 | **`__CxxThrowException` 是函数级 R(06)**：覆盖 374 个直接调点（288 visible + 86 hidden；含 4 个 dual-use），Stage 0 为 06 的 terminate 桩，完整集为 06 的 host throw；不逐 call 点改。 | 06 §2.6/§3.1；`cost-eh.md` §9.3；`eh-patterns.md` §0。 |
| C9 | **Stage 0 保留正常 CRT/STL 路径**（正常帧/清理、启动 `exception_ptr`（`StartupExceptionPtrRoute=Keep`，默认）、正常 RTTI/stdio/locale、内存/字符串/格式化、PTD/TLS/FLS、数学 helper）；只把 guest throw/异常运行时/SEH4 异常语义改为 06 的终止/不生成。 | `cost-eh.md` §9；`summary.md` §7.1；A13；Stage 0 不是完整集。 |
| C10 | **所有 IAT 导入都 S（10）**；`wsprintfA` 的 route 是 S（Win32 API 表面），**格式化引擎/format 内核归 11 的 `FormatService`**，10 的 `wsprintfA` 强制调用（A24）；route 与 format 引擎归属分开。 | D2；A24；`abi-signature.md` §1.1.7（wsprintfA varargs）；`kernel32_string.cpp` 旧实现只作素材。 |

### 0.3 本文不裁决 / 依赖其他模块的事项（先说）

- 09 的数学/`__ftol2*`/fenv 语义与 `MathEntry` 已按 M1 主方案冻结（M2 为选项）；11 的 R/F 五值由 `MathEntry.impl` 映射（A31），跨 host 差异仍按 09 登记；见 §3.7、§4.7、§8.2。
- 06 的 EH runtime 实现（A21；07 提供 guest_dispatch_search/record、08 提供 type_match/RTTI/exception_ptr）——本文只给 route/owner/接口；见 §3.10、§4.6、§4.10。
- 02 的 **guest** varargs/`arg_area` 已冻结为 canonical：`g32 arg_area`（可选显式 `u32 slot_count`）；03 的 `va_start`/调用点 lowering 仍需按 02 合同实现；`_sprintf_s`/`_printf` 的 T 路线与 guest 自定义 varargs 依赖它；`_vsprintf_s` 等显式 `g32 va_list` 保持 guest `va_list`。**`wsprintfA` 为 A7/A24 host-varargs 例外**：10 的 host C++ 变参入口，每个 guest 4 字节槽作为 host `u32` vararg（64-bit/double 两槽），不走 guest `arg_area`/guest `va_list`；`FormatService` 接受 host 槽读取器/`va_list`；见 §2.8、§3.5、§3.12、§4.8、§8.2。
- 05/10 的 FLS：默认 `GuestEnvProfile.fls_exports=Present`（A10；10 catalog 导出并真实实现 4 个 `Fls*`，11 `__mtinit` 走 FLS、`_freefls` 释放 PTD）；`AbsentXp` 只是显式 profile 变体；见 §3.9、§4.5、§4.10。
- 12 的构建/链接/诊断出口码/两模式（Stage 0 vs 完整集）——见 §5、§8。

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块负责

1. **识别**：如何在构建期把 guest 函数/调用目标归入 `CrtRoute`，哪些输入（PE 字节、02 函数表、IAT、符号、调用点、`COLLAPSED`）作证据、哪些不作依据；未知/新 helper 的诊断与 abort。
2. **路线策略**：每个 helper/函数族的 T/R/F/S 候选、依据、owner；`CrtRoute`/`CrtEntry`/`CrtManifest`/`CrtCallRequirement`/`CrtRouteError` 的数据模型。
3. **ABI/handle/对象/线程合同**：R 替换与 F 转发的参数/返回/handle/guest 对象/线程状态规则；ST0/EDX:EAX/varargs/EFLAGS 的 call-site 合同；为什么不能透传 host 对象。
4. **PTD/TLS/FLS 的 11 侧接口**：PTD 字段布局与 owner；guest CRT 的两个 OS 索引与 FLS 回调；`_set_se_translator`/`_set_new_handler` 的存储；与 05/07/10 的接缝。
5. **stage**：Stage 0 必须保留/可延后/不可达的集合；`__CxxThrowException` 与 06 的替换关系；SEH4 owner 的 T/R/A 路线；启动 `exception_ptr` 与正常退出。
6. **两端**：win x64 MSVC CRT / macOS arm64 libc+libm+libc++/libc++abi 的 host 差异；guest 32 位语义与 host 的差异；尽量统一 guest 行为。
7. **验证/观测/复用/切片**：存档与已知路径、helper 单元探针、两端、旧代码复用与不继承的旧假设、风险/未决/实验/工作量。

### 1.2 非目标（由别的模块负责）

| 模块 | 不属于 11 的内容 |
|---|---|
| 01 | PE 映射/模块表/IAT 绑定/`__tmainCRTStartup` 入口装配/`_WinMain` 参数/AGERC 动态模块/初始 TEB/TLS/FLS |
| 02 | 函数发现、ABI 签名分类、`guest_fn32`、函数表、varargs/ST0/EDX:EAX 的 host lowering、地址取用/间接调用机制 |
| 03 | 解码、IR、SSA/flags/控制流、x87/SSE/MMX lowering、帧/prologue、call 发射 |
| 04 | guest 堆/allocator 本体、arena、内存 helper、句柄表、fault/UB 的访存边界 |
| 05 | arena 栈、线程创建/退出、TEB、TLS/FLS **值/索引服务**；`GuestThreadCtx::eh_state*`/`fault_state*` 槽（PTD 本身归 11/guest CRT，05 不分配/不写 PTD） |
| 06 | C++ EH/SEH4 的语义与 **EH runtime 实现**（`__CxxThrowException`/`eh_runtime`/异常对象 copy/dtor/匹配/SEH4/`terminate`）；`__ExceptionPtr` 是 08/11 的独立 guest 对象，06 不替它释放（A23） |
| 07 | 硬件 fault 捕获、guest ER/CONTEXT/`SE_Exception`、translator 调用/搜索顺序、per-thread translator 语义 |
| 08 | RTTI 数据/类型匹配、`exception_ptr`/`current_exception` 对象模型与实现 |
| 09 | x87→double 值模型、PC/RC/MXCSR、47 cast 簇、3 nearest、数学接口语义、fenv 模型、`IsProcessorFeaturePresent(10)` |
| 10 | Win32 API 的 shim 本体（含 `wsprintfA`、`Fls*`/`Tls*`、`RaiseException`/`RtlUnwind`、`GetLastError`、`HeapAlloc`、`EncodePointer`、`SetUnhandledExceptionFilter`） |
| 12 | 构建管线、编译参数、链接、manifest 落盘、诊断出口码、CTest/探针注册、两模式构建；**读取/校验 11 的 `CrtManifest`/`CrtResolvedTable`**（A18/A31） |

### 1.3 前提与已核事实（不重做核实；只引用）

| 事实 | 读数/EA | 来源 |
|---|---|---|
| AGE 静态链接 CRT（无 `MSVCR*`/`MSVCP*` 导入）；无 PE TLS 目录/回调；无 `fs:2C`（`fs:` 2,332 条全是 `fs:0`） | `dir[9]=0`；`_tls_index`/`_tls_array` 0 命中；`fs:0` 2,293 展开 + 39 collapsed | `startup-loading.md` §1.1；`tls-lifecycle.md` §1.1 |
| 入口 `start` 0x4EDBDE → `__tmainCRTStartup` 0x4EDA71 → `_WinMain@16` 0x4BA890；C 初始化器 **7** 个（0x51D568..0x51D588）、C++ **16** 个（0x51D520..0x51D564）、9 个初始化器登记 atexit | 7/16/9；`__cinit` 0x4EE154；`__initterm_e` 0x4EE130；两空循环 0x543CB8/0x543CC0 | `startup-loading.md` §1.2–§1.3 |
| 启动 C++ 初始化器 #16 = `sub_51C2A9` → `__ExceptionPtr::_InitBadAllocException`（0x50CBB1）→ `_CopyException` 0x50CA1F → `__ExceptionPtr` 构造 0x50C332 → `_CallCopyCtor` 0x50C2BA；退出 atexit 0x51C423；**不读 PTD**、成功不抛 | XCU 表 0x51D560 = 0x51C2A9 | `startup-loading.md` §1.3.3；`rtti-exception.md` §1.4/§5.4；`cost-eh.md` §9.2 |
| `__mtinit` 0x4F0CE5：动态解析 4 个 Fls*（成功则走 FLS），两个 OS 索引 0x55A234（getter 槽）/0x55A230（PTD 槽，正常 FLS）；主 PTD = `__calloc_crt(1,0x214)`；回调 0x4F0B48 `_freefls` | `TlsAlloc` 0x4F0D86；`FlsAlloc` 0x4F0E06；PTD 0x214 | `tls-lifecycle.md` §1.1.3/§1.2.1；`startup-loading.md` §1.2.2 |
| PTD 字段：`+0x08` errno、`+0x0c` doserrno、`+0x14` rand、`+0x54/+0x58` CRT 线程 start/arg、`+0x5c` 异常动作表、`+0x68/+0x6c/+0x70` locale、`+0x78/+0x7c` terminate/unexpected、`+0x80` translator、`+0x88` 当前异常记录、`+0x8c` context、`+0x90` uncaught 计数、`+0x94` 异常规格、`+0x98` 待析构链、`+0x20c` rethrow/catch 标志 | 逐项 EA | `tls-lifecycle.md` §1.2.2；05 §4.4 |
| 仅 MF 走 `__beginthreadex`/`_threadstartex`（0x47B407 → 0x4EA3C2；`_threadstartex` 0x4EA35D）；DSound/WinMM/DShow 是 raw `CreateThread`/timer，创建时无 PTD，satisfy 懒分配 `__getptd_noexit` 0x4F0AB5 | `_threadstartex` 不复制 `+0x80` | `tls-lifecycle.md` §1.3；`threads.md` §5.4 |
| `_set_se_translator` 全镜像 **2** 个调用点（0x4122CE 安装 `sub_4539B0`、0x41389C 复位）；`_set_new_handler` 紧随其后；PTD `+0x80`；`_CallSETranslator` 0x4E70FD、`FindHandlerForForeignException` 0x4F03C2 读 `+0x80` | 2 个 xref | `seh-bridge.md` §1.1/§1.3；`startup-loading.md` §1.3.3 |
| `SE_Exception` 对象 0x33C（ER 0x50 + x86 CONTEXT 0x2CC + desc 0x20）；translator `sub_4539B0` 只读 code 以外的 `_EXCEPTION_POINTERS`；`catch(SE_Exception)` 14 handler/20 catch 子句/3 函数 | 0x4539B0/0x453830/0x54605C | `seh-bridge.md` §1.1–§1.2 |
| C++ EH：817 EH 函数（707 标准 + 110 `__EH_prolog3*`）、544 FuncInfo、75 try、108 TBM、146 HandlerType、374 `__CxxThrowException`（288 visible + 86 hidden；330 typed + 44 rethrow；4 dual-use）、20 `__catch$`、39 SEH4 帧/47 record（14 filtered + 33 cleanup）、27/38 帧函数内 33 个直接 call 到 filter=0 cleanup | 0x4E7094 `___CxxFrameHandler3`；0x4F1290 SEH4 handler；0x4F1230 `__SEH_prolog4` | `eh-patterns.md` §0；`seh-bridge.md` §1.7/§1.9；`cost-eh.md` §9 |
| 正常退出本身就是 C++ 异常：`sub_412290` 在 `GetMessageA==0` 时 0x4123C4 抛 `Command_Exit_Exception`，同函数 catch 0x413551；`_WinMain` 的 try 从 0x4BB51C 才开始 | 0x4123C4/0x413551；`_set_se_translator(0)` 在 0x41389C | `cost-eh.md` §9.2；`seh-bridge.md` §1.7 |
| 47 对 cast 样板在 **16 个业务函数**（**8×int32 + 39×int64**；按 PE 字节的独立审计 `../2026-12-17-lift-verification/fp-width-audit.md` §0/§4：47 对 = **39 qword + 8 dword**；原 41×int32 + 6×int64 已更正）；3 个非成对 nearest `fistp` 在 `sub_4E6B20/4E6B70/4E6BD0`（表插值）；`__ftol2_sse` 0x4E82C0 / `__ftol2` 0x4E82F6；`__ftol2_sse_excpt` 0x4E82DC 有函数体（`fnstcw`/掩码/分派） | 47/47；386/391；`__ftol2` 5 | `../2026-12-17-lift-verification/fp-width-audit.md` §0/§4（PE 字节，审计 2026-12-17，当前正确口径）；`fp-persistent.md` §1.1/§1.4（旧 41/6 摘要不采用）；`fp-rounding.md` §1.5–§1.6；`instruction-census.md` §1.5 |
| 标准数学入口：`__CI*` 97 + `_ceil/_floor/_modf/_ldexp/_frexp` 29 = **126** 个业务直接调用；`__CIsqrt` 35（跨函数 ZF 链 0x4E7F70→0x4F2808→0x4E7F8D）；`_fabs/_sqrt/_exp` 的 8 个 collapsed 调用在 ConcRT | `__CIsqrt` 0x4E7F70；`_ceil` 0x4EA1E0；`_floor` 0x4ED080；`_modf` 0x4E7D90；`_ldexp` 0x4EEB4C；`_frexp` 0x4EED8B | `fp-persistent.md` §1.4.1；`instruction-census.md` §1.5 |
| 无公共 `fenv.h`/`_control87`/`_controlfp` 符号；启动仅 `__cinit`→`__fpmath`→`__setdefaultprecision`→`__control87` 设 x87 PC=53（CW=0x027F）；MXCSR 启动不写；PC=64 窗口在 collapsed CRT 数学 helper；80 位内存操作数 32 条/20 函数全在 CRT 数学/NaN helper | 0x4E7F38/0x4F2525/0x510D62；0x027F | `fp-persistent.md` §1.2/§1.3；`instruction-census.md` §1.6 |
| `___RTtypeid` 0x4EE490、`___RTDynamicCast` 0x4EE7A5（调用点 0x4C87EF/0x4C8815，及 ConcRT 0x50DF1E）；`type_info::operator==` 3 处；`type_info::name()` 不存在；`what()` 仅 vtable（0x4E8782） | 365 个 `??_R0`、336 个 `??_R4` 数据 | `rtti-exception.md` §1.1–§1.6 |
| `exception_ptr` 是 guest 堆 0x54 对象；`std::current_exception` 只在 PPL chore 错误路径（0x4FE85D），本安装影片全 `.MPG`，正常不进入；`_InitBadAllocException` 启动无条件 | 0x4FE7B9/0x50C912/0x50CB73 | `rtti-exception.md` §1.4/§5.3–§5.4 |
| 字符串/格式化：`wsprintfA` **68 个可见点（61 direct + 7 IAT）**（IAT/user32）；`_sprintf_s` 365；`_vsprintf_s` 4；`__vsnprintf_s` 2；`__vsnprintf` 1；`_printf` 5；guest varargs 函数 252；varargs 总 **690**（252+365+5+68） | `_sprintf_s`/`wsprintfA` | `abi-signature.md` §1.1.7；本文只读 `.lst` 复核 |
| 内存/分配：`_memcpy` 202、`_memcpy_0` 43、`_memset` 185、`_malloc` 33、`_free` 99、`_calloc` 35、`_strcpy_s` 91、`__stricmp` 67、`_strncpy_s` 19、`__itoa_s` 18、`_atoi` 65、`_rand` 71、`_qsort` 5、`_setlocale` 2（展开 `.lst` 直接 call；下界） | 只读复核 | `startup-loading.md` §1.3；`abi-signature.md` §1.1；`fp-persistent.md` §1.4 |
| host：win x64 与 macOS arm64 的 `long double` 都是 8；无 80-bit；Apple clang arm64 默认 FMA 收缩；macOS 无 `<emmintrin.h>`/`<mmintrin.h>`；host `(int)` 对越界/NaN 行为不同（macOS 实测饱和/NaN→0）；`fesetround` 在 O2 下不可靠 | 两端探针 | `fp-persistent.md` §1.4.2；`fp-rounding.md` §3.4；`abi-signature.md` §1.6 |
| 旧 AOT 的 CRT 路径（执行 guest CRT 的 `_CxxThrowException`/`___CxxFrameHandler3`、TLS 共享、FLS callback 丢弃、VEH 只诊断、`Conv` 三值） | 旧实现事实 | `eh-patterns.md` §1.6；`tls-lifecycle.md` §1.5；`07` §7 |

### 1.4 本模块自行确定的设计裁决（摘要；每条的接口/风险见 §3–§8）

| 裁决 | 内容 |
|---|---|
| 11-D1 | 默认 T；R/F/S 由 allowlist 决定；按 `(module sha, EA)` 固定；allowlist 之外 helper 形状 abort。 |
| 11-D2 | PTD 仍是 guest 对象；**PTD 归 11/guest CRT**，11 是字段 owner/accessor；`__getptd*`/`__initptd`/`__freeptd`/`_freefls` T；05 只提供 `eh_state*`/`fault_state*` 槽；FLS/TLS 值由 05 服务、10 API 外壳。 |
| 11-D3 | `_set_se_translator`/`_set_new_handler` T；translator 存 guest PTD `+0x80`；07 经 11 accessor 读/写；07 已按 A 冻结（仅 11 改 B 时才 R(07)）。 |
| 11-D4 | 启动/退出（`__cinit`/`_initterm_e`/`doexit`/`_atexit`/`_Exit`）T，不重实现顺序。 |
| 11-D5 | 内存 kernel R（04 `mem::copy/move/fill`；A26）；数学/转换由 09 `MathEntry` 映射（A31；M1，R/F 按 `impl`）；`wsprintfA` S + `FormatService`（11 内核、10 强制调用、1024 字符；A24；**host-varargs 例外，68 点 static T1**）；`_sprintf_s`/`_printf` 当前 T 主/R 备、非 F（**T vs R/F 未决**；T guest `arg_area`，R/F host-varargs）；`_vsprintf_s` guest `va_list`。 |
| 11-D6 | EH runtime（throw/dispatch/catch/build/dtor/SEH4 handler/`terminate`）**owner 06**，11 登记 R(06)，不生成 guest 版本；`__CxxThrowException` 函数级 R(06)；07/08 只提供搜索/record/RTTI helper；`___TypeMatch` = R(08)（A6/A21）。 |
| 11-D7 | `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 默认 T（RTTI 直接支持）；08 可改 R，但按 guest 数据；**`___TypeMatch` 恒 R(08)**（08 `type_match` canonical，A6）。 |
| 11-D8 | SEH4 owner 函数默认 T（正常帧/cleanup 由 06 处理）；不因“去 SEH4”而整函数替换。 |
| 11-D9 | Stage 0 只终止 guest throw/异常运行时/SEH4 filter；正常 CRT/STL/FP/stdio/locale/RTTI 保留；启动 exception_ptr 由唯一 `StartupExceptionPtrRoute`（默认 Keep=T）；正常退出由 06 的 S0-6 决定。 |
| 11-D10 | 数学 R/F 的成功路径不读 guest PTD、不设 guest errno、不制造 host 异常；`MathEntry.errno_policy` 决定 errno（默认 NotModeled）；错误路径/`_matherr` 是登记偏差或终止。 |
| 11-D11 | 所有 R/F 入口只收发 guest handle/固定宽度标量；绝不返回 host 指针、host 容器、host 异常对象；R 不依赖 PTD（依赖的走 T）。 |

---

## 2. 识别策略

### 2.1 输入与权威

| 输入 | 用途 | 不当作什么 |
|---|---|---|
| PE 原始字节 + 节表（`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`，sha256 `1937F086…B134`） | 唯一指令/对象的真源；折叠区间也必须按字节重解码 | `.lst` 的可见指令不是全量 |
| 02 的函数入口集合/函数表、ABI 签名（`GuestAbi`/`CallSiteAbi`）、address-taken 集合；`CallPlan` 是 03 的生成期计划 | route 的“目标身份”来自这里；调用点/签名/间接目标 | 不把 `sub_*` 命名当函数边界 |
| PE 导入表 | 判定 S（IAT 导入） | 不把宿主 DLL/宿主地址当 guest 语义 |
| `.lst`/FLIRT 符号名、折叠标注 | **候选发现**、诊断、与报告对照（如 `_memcpy`/`_sprintf_s`/`__ftol2_sse`） | 符号名不是 route 依据；collapsed 不是语义类别 |
| 调用图（直接调用/取址/函数指针/vtable/导入） | 发现被引用目标、Stage 0 可达性、cleanup 正常可达 | 不是 route 决定式；间接调用未穷尽 |
| 已知报告/EA 清单 | allowlist 的证据与复审锚（`fp-persistent`/`tls-lifecycle`/`seh-bridge`/`eh-patterns`/`rtti-exception`/`abi-signature`） | 报告计数不是需要硬编码的门禁数字 |

**原则**：构建期从 PE + 02 的函数表构造初始集合；11 的 route 表是**独立的、pin 到 PE 的 allowlist**；对每个 target 用 `(module sha, ea)` 查表；查表结果就是 route/owner/abi；没有运行期“这是 CRT 吗”的判定。

### 2.2 如何区分 guest CRT/STL 代码 vs 业务代码

**先给结论：默认路径不需要区分。** 每个 guest 函数先按 C1 默认 T；是否是 CRT/STL 只是一个**诊断标签**，用于：
（a）生成候选 allowlist、复审证据、归属/owner 判断；
（b）识别哪些函数是编译器/运行时 helper 形状、需要特殊 ABI/状态合同（§2.5）。
它**不**直接改变 route。原因：guest 的 CRT/STL 是静态链接进镜像的普通 guest 代码（与业务共享地址空间/堆/类型/异常对象）；`_name`/FLIRT 名字、collapsed、是否被业务调用都不能证明“这段代码不是 guest 可观察代码”。把“是 CRT/STL”当替换依据，会引入第二套语义来源，与 D10/方案 §1.2 冲突。

#### 2.2.1 分层证据（由强到弱）

| 层 | 证据 | 能说明 | 不能说明（误用） |
|---|---|---|---|
| L1 | **被启动代码/`.CRT$X*` 初始化表引用**（C 7 / C++ 16 / atexit 目标；`__cinit`/`_initterm_e` 的 EA） | 这些是启动项/根；必须在正常路径存在；不可静默替换 | 不能说明其余 CRT 函数都可替换 |
| L2 | **PE 导入表** | 目标是 Win32 API → S（10）；调用点是 IAT 导入 | 不能说明目标 DLL 的语义由宿主提供（D2） |
| L3 | **符号/FLIRT 名**（`_memcpy`、`__CIsqrt`、`__ftol2_sse`、`_sprintf_s`、`_set_se_translator`…） | 候选发现、与报告/EA 对账、诊断名 | 名字不证明 ABI/行为；stub/别名/多个地址的可能 |
| L4 | **调用图/被调关系**：从启动/业务根可达；被哪些目标调用 | 可达性/Stage 0 清单/证据 | 不能说明它不是 CRT；间接/取址下界 |
| L5 | **被取址/函数指针表/vtable/回调**（`offset`、数据引用、`atexit`、`SetUnhandledExceptionFilter`、`FlsAlloc` callback） | 地址被数据/回调使用；R 函数若有取址，必须处理 function-table/ABI | 不能把“被取址”当作 T 的证明 |
| L6 | **`COLLAPSED` 标注/`.lst` 展开** | 仅表示 `.lst` 没印指令行 | **不是**“该函数不存在/可不处理”；必须从 PE 字节解码；见 §2.2.2 |
| L7 | **机器形态特征**：ST0 传值/返回、x87 CW 窗口、`fnstsw`、跨调用 EFLAGS、SSE2/MMX chunk、`va_start`/guest 变参、DF、`fs:0` 注册、`_memcpy_0` 识别 | 判断是否 helper 形状/需要特殊 ABI/状态（§2.5） | 不能仅凭“有 SSE2/有 x87”就 R；它是 09/03 的指令 lowering 输入 |
| L8 | **业务调用者/名字 `sub_*`** | 诊断/可达性 | `sub_*` 也可能是 CRT/内部 helper（如 `sub_4E6B20` 的 3 个 nearest 站点）；反之 `_name` 也可能不被业务调用 |

#### 2.2.2 `COLLAPSED` 的正确用法

- `.lst` 展开漏 60,859 条（AGE）；按 PE 字节重解码得 60,859（stop 口径）/61,271（resync）；`_memcpy`/`_memcpy_0` 的未解码字节 1,134（stop）/4（resync）。`[已核]`（`instruction-census.md` §1.1/§1.5；`summary.md` §0）
- 折叠区间包括 **FUNCTION 和 CHUNK**；chunk 不是函数入口，必须归属 owner（`_memset` 的 `0x4F1055`/`0x4F10B5` 是 `_memset` 的 chunk，不是新函数）。`[已核]`（`prototype/system-lib/REPORT.md` §6；`instruction-census.md` §1.1）
- 因此：11 的 target 表必须由 02 的“函数入口集合”提供，**入口集合必须来自 PE 字节 + 结构（proc/区域/调用图）而不是 `.lst` 行**；折叠函数是否 T/R 由 `(sha, ea)` 表决定；**不能**把“collapsed”记成 route=Skip，也不能因为 `.lst` 没看到指令就把它当死代码。
- `_memcpy`/`_memcpy_0` 的未解码字节本身是采用 R 的一个动机（替换后不再需要精确 CFG decode），不是“不用解码”的理由：函数入口/调用点/取址仍要靠 02/03 的字节解码确认。

### 2.3 Route allowlist 与键

```cpp
// 建议名；最终由 12 的 schema 定
enum class CrtRoute : uint8_t { Translate, Replace, Forward, Shim, Abort };
enum class CrtClass : uint8_t {
  Startup, Runtime, Stdlib, Stl, EhRuntime, Rtti, FpMath, FpFenv,
  MemKernel, Format, Alloc, ThreadCrt, Win32Import, Unknown
};
enum class CrtOwner : uint8_t {
  Crt11, Loader01, Abi02, Codegen03, Memory04, Threads05,
  Eh06, Fault07, Rtti08, Fp09, Win3210, Build12
};
// 11 的投影标签；canonical ABI 是 02 GuestAbi/AbiId（A31）
enum class CrtAbi : uint8_t {
  Normal,          // 02 的普通 host ABI 函数（参数/返回按 02 的分类）
  St0ToSt0,        // double -> double；调用点把 x87 值降成 double
  St0ToI32,        // double -> int32（__ftol2_sse）
  St0ToI64,        // double -> int64（__ftol2 / EDX:EAX）
  VaListPtr,       // 显式 guest va_list 指针（g32）
  VarargsGuest,    // guest 变参函数；02 GuestAbi.varargs=true + g32 arg_area（+可选 u32 slot_count）
  HostVarargs,     // host-owned C++ varargs例外（10 shim / 11 R/F）：guest 4 字节槽作为 host u32；函数表 host-varargs，不能固定 InvokerFn
  FlagsOut,        // helper 返回/跨调用 flags（只允许在 helper 内部；11 默认不使用）
  Win32Shim        // IAT 导入；10 的 shim
};
enum class CrtStage0 : uint8_t {
  Translate,       // Stage 0 仍 T
  Replace,         // Stage 0 用的是 R 实现（如 06 的 terminate stub）
  TerminateIfReached, // 不生成；若进入 → 06/07 终止
  Unreachable,     // 正常/错误路径都不应到达；到达即终止/诊断
  NormalExitSpecial // 06 Stage0Disposition 的投影别名（A12）；仅用于 CrtCallOverride 引用 06 NormalExitSpecialOverride，不是函数级 route
};

// A13/08/11 唯一：启动 exception_ptr 路由；默认 Keep。06/01/12 的 disposition/标记从它派生。
enum class StartupExceptionPtrRoute : uint8_t { Keep, Stub };

struct CrtEntry {
  std::string module;          // 主模块/AGERC/...
  std::array<uint8_t, 32> pe_sha256;
  uint32_t ea;                 // 函数入口 EA（模块内，32 位）
  std::string symbol;           // 诊断/证据（mangled 或 demangled）；不参与运行期路由
  CrtRoute route;
  CrtClass cls;
  CrtOwner owner;
  CrtAbi abi;                  // 11 的投影；canonical 是 02 GuestAbi
  uint32_t abi_id;             // 02 AbiId（A31；与 abi 投影一致）
  const FunctionEntry* entry_view; // 02 FunctionEntry 视图/构建期表项（A31）
  std::string host_symbol;      // R/F/S 时的宿主入口符号/10 shim id；T 为空
  std::string host_signature;   // R/F/S 的完整宿主签名；= 02 HostTypeSpec；T 为空；必须与 02/12 一致
  bool address_taken_ok;        // 该 EA 可否作为数据/回调被取址（非 Normal ABI 必须 false）
  bool is_variadic;             // guest 或 host 变参；host 形态由 abi=HostVarargs 标记，函数表 host-varargs
  bool needs_guest_ptd;         // T 可；R/F 必须 false => 改 T
  bool needs_guest_heap;        // T 可；R/F 必须 false（除 04 的显式 alloc 接口）
  CrtStage0 stage0;
  std::string evidence;         // 报告锚/EA/命令/日期；复审用
  std::string note;             // 例外/条件（如“09: MathEntry.impl=HostLibm 时 F；PortableShared 时 R；M2 选项”）
};

struct CrtManifest {
  uint32_t schema_version;
  std::string module;                    // "AGE" / "AGERC" / ...（每模块独立；ModuleScope 内才需）
  std::array<uint8_t, 32> pe_sha256;
  StartupExceptionPtrRoute startup_exception_ptr = StartupExceptionPtrRoute::Keep; // A13
  std::vector<CrtEntry> entries;          // 按 ea 排序；CrtEntry 见 §2.3；默认=全部 T
};
```

**键与默认**：
- 查表键 = `(module, pe sha256, ea)`；`symbol` 仅诊断。
- **不在表里的函数 = T**；不在表里的 target 不需要 allowlist 条目（它走 02 的普通 host ABI 翻译）。
- **只有非 T（R/F/S/Abort）与“特殊 T”需要条目**：特殊 T 包括 `__CxxThrowException` 之外需标注 stage0、vars、PTD 读写的 EH/CRT 函数，以及需要 `owner` 的 08/09 函数。
- **每个非 T 条目必须有 `owner`/`host_symbol`/`abi`/`evidence`/`stage0`**；缺一 → 构建期失败（`crt_entry_invalid`）。
- **同一 `(sha, ea)` 重复/冲突** → 构建期失败（`crt_route_conflict`）；**名字与 entry 不符**只是告警/诊断（符号名可能缺失）。
- **PE 换了**：旧表失效；必须重新生成/复审；不允许“按名字沿用”（`crt_manifest_sha_mismatch`）。
- **运行时不做名查找、不做 EA 特判**：route 在构建期生成，运行期只读生成的函数表/调用点；`CrtRoute::Abort` 的条目生成终止桩。

### 2.4 由“被调用目标/EA”机械决定的部分

**原则**：每个 **target 的 route** 由它的 `(sha, ea)` 条目或“默认 T”机械决定；**call site 的 lowering** 由 target 的 `CrtAbi` + 02 的 `GuestAbi`/`CallSiteAbi` + 03 的 `CallPlan`/调用点形态决定。业务调用者、调用次数、是否是 `sub_*`、是否 collapsed 都不改变 route。

| 输入 | 机械决定 | 备注 |
|---|---|---|
| 直接 `call` 的目标 EA 在 manifest 的 R/F 条目 | 发射 host call/helper 调用到 `host_symbol`（或对应 helper 站点） | 需要调用点 ABI 与 `CrtAbi` 一致；否则构建期失败 |
| 直接 `call` 的目标 EA 在 manifest 的 S 条目 | 发射 10 的 shim 调用 | 目标是导入/IAT；见 §3.5 |
| 直接 `call` 的目标 EA 不在 manifest | T（02/03 普通 host call） | 不因“没名字”而 abort；只有 helper 形状且不在表里才 abort（§2.5–§2.6） |
| 直接 `call` 的目标是 IAT 导入 | S | 由导入表决定，不需要 11 的 manifest |
| 间接 `call`（`call reg`/vtable/function pointer） | 目标在 02 函数表；表项携带 route；R 且 Normal ABI 的条目映射到 host 入口；非 Normal ABI 的条目不得进入可调用表（取址检查） | 02 的 `guest_fn32`/函数表是唯一运行期解析面；miss → 02/03 trap |
| 目标在 R 函数体内（chunk/中段） | **构建期失败**（`crt_target_in_replaced_body`） | R 函数体不生成；内部地址不存在；不得把 R 函数做“可中段进入” |
| 目标非 Normal ABI 的 R 函数被取址/存到数据 | **构建期失败**（`crt_address_taken_unsupported`），除非 manifest 给 `address_taken_ok=true` 且 02 有对应 entry | `__ftol2_sse`/`__ftol2`/`__CIsqrt` 报告无 `offset` 取址；仍需构建期机械校验 |
| 调用点对 ST0/EDX:EAX/flags 的消费 | 由 `CrtAbi` + 02 的签名/调用点分析决定：ST0→double、I32/I64、`va_list`、`g32 arg_area`、HostVarargs host `u32` 槽；与表不符 → 失败 | 不是“按 EA 特判”；同一条目覆盖所有调用点 |
| `__CxxThrowException` 的 374 个直接调点（含 hidden/dual-use） | 全部因目标 EA 命中 R(06) 而走 06 入口；不逐个改 | 见 §3.10 |
| `RaiseException`/`RtlUnwind` 的 IAT | S（10/07）；若 EH runtime 被替换，正常路径不再调用 | 不是 11 的 route |

**构建期校验**（伪代码）：

```text
for f in functions_02:                       # 02 函数表（含折叠/字节解码入口）
    e = manifest.lookup(f.module, f.sha, f.ea)
    route = e ? e.route : Translate
    if route in {Replace, Forward}:
        validate e.owner != none, e.host_symbol, e.abi
        if e.abi != Normal: require !address_taken(f)
        if e.needs_guest_ptd: fail("crt_r_ptd_forbidden")   # R 不依赖 PTD
        if e.needs_guest_heap: fail("crt_r_heap_forbidden") # R 用 04 的显式接口，不直接 malloc
        if e.stage0 == Translate and f.stage0_disabled: fail(...)
    if route == Shim:
        require is_import(f) or 10_catalog.contains(e.host_symbol)
    for c in call_sites_to(f):
        check_abi(c, e.abi)                  # ST0/flags/varargs/return class
    for a in address_taken_refs(f):
        if a and not e.address_taken_ok and route != Translate:
            fail("crt_address_taken_unsupported")

for c in call_sites:
    if target in replaced_body: fail("crt_target_in_replaced_body")
    if target is import: route = Shim (10)
    if target not in functions_02: fail("crt_target_unresolved")  # 02 负责
    if target has unknown helper shape and target not in manifest:
        fail("crt_helper_unclassified")
```

### 2.5 helper / 入口 / 标准接口 / Win32 API 的识别

分类是**证据 + 形状**，不是名字。下表是构建期 shape scanner 的规则（与 03/02 共享解码/ABI 信息）。

| 类别 | 机械特征（可扫描/可验证） | 例子（EA/符号） | 建议分类/route |
|---|---|---|---|
| **编译器 ABI helper（转换）** | 调用点/被调内部使用 ST0 传值/返回 + `fistp`/`cvtt*`；无普通参数；`__ftol2*` 内部 `[0x55F2E8]` 分支 | `__ftol2_sse` 0x4E82C0、`__ftol2` 0x4E82F6、`__ftol2_sse_excpt` 0x4E82DC（excpt 入口，有函数体） | `CrtClass=FpMath`，R(09)，abi `St0ToI32/I64`；不是普通 host 函数；见 §3.7 |
| **CRT intrinsic 数学** | 名字 `__CI*`；ST0 入/出；内部链（`__checkTOS_withFB`/`start_*`/`__trandisp*`）；含 `fsqrt`/`fsin`/`fcos` 等 | `__CIsqrt` 0x4E7F70、`__CIsin` 0x4E9DA0、`__CIcos` 0x4E9C70、`__CIlog` 0x4ECE20、`__CIatan` 0x4ED450、`__CIexp` 0x4EED3C、`__CIpow` 0x4E8070、`__CIfmod` 0x4E8CBA | R/F(09) 的数学入口；调用点按 ST0 降低；见 §3.7 |
| **标准 C 数学入口** | 标准名（`_ceil`/`_floor`/`_modf`/`_ldexp`/`_frexp`/`_fabs`/`_sqrt`/`_exp`/`_sin`/`_cos`/`_acos`/`_atan`/`_log`/`_pow`/`_fmod`）；内部有的走 SSE2 fast path/CW 窗口 | `_ceil` 0x4EA1E0、`_floor` 0x4ED080、`_modf` 0x4E7D90、`_ldexp` 0x4EEB4C、`_frexp` 0x4EED8B、`_fabs` 0x511116 | R/F(09)；见 §3.7 |
| **fenv / CRT 内部数学状态** | 读写 CW/status（`fnstcw`/`fldcw`/`fnstsw`）、PC=64 窗口、`__ctrlfp`/`__load_CW`/`__statfp`/`__clrfp`、错误 `RaiseException`；公共 fenv API **0** | `__setdefaultprecision` 0x4F2525、`__fpmath` 0x4E7F38、`__control87` 0x510D62、`__controlfp_s` 0x506F28、`__ctrlfp` 0x505CB5、`__load_CW` 0x4F2795、`start_0..5`、`start_11`、`__trandisp1/2`、`__modf_default`/`__ceil_default`/`__floor_default`、`__except1/2`、`__raise_exc_ex` | M1：R(09) 模型/no-op 或不可达→终止；M2：T（09/06/07）；见 §3.7 |
| **内存/字符串 kernel** | 重复字节拷贝/填充、SSE2 chunk、DF 方向（`std; rep movsl; cld`）、`_memcpy_0`；大批量调用点 | `_memcpy` 0x4E74B0、`_memcpy_0`、`_memset` 0x4E7400、`_memmove` | R（11 的 kernel，内部调用 04 `mem::copy/move/fill`）；见 §3.3 |
| **guest 变参/格式化** | 函数带 `...` / `va_list`、`va_start` 读 guest 参数区、`%` 解析；调用点 varargs（**host-varargs 例外另列**） | `_sprintf_s`、`_vsprintf_s`、`__vsnprintf_s`/`__vsnprintf`、`_printf`、`__cfltcvt`/`__cfltcvt_init` | 当前 T 主/R 备、**非 F**（T vs R/F 未决；T guest `arg_area`/`va_list`；`_vsprintf_s` 显式 guest `va_list`）；见 §3.12 |
| **IAT Win32 API** | 目标是 PE 导入表项；名字/序号 | `wsprintfA`、`RaiseException`、`RtlUnwind`、`Tls*`/`Fls*`、`HeapAlloc`、`GetLastError`、`IsProcessorFeaturePresent`、`EncodePointer`/`DecodePointer`、`SetUnhandledExceptionFilter` | S（10）；`wsprintfA` 明确 S；见 §3.5 |
| **EH 运行时** | 名字/布局/引用 `FuncInfo`/ThrowInfo/CatchableType/UnwindMap；`__CxxThrowException`/`___CxxFrameHandler3`/`FindHandler*`/`CallCatchBlock`/`___BuildCatchObject*`/`___DestructExceptionObject`/`_CallSETranslator`/`_EH4_*`/`0x4F1290`；SEH4 scope tables；`___TypeMatch`=R(08) | 见 §3.10 | **06（EH runtime owner）**；`___TypeMatch` 08；`__XcptFilter` 11；不生成 guest 版本；`__CxxThrowException` 函数级 R(06) |
| **RTTI 运行时/数据** | `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`/`??_R0`/`??_R4`；TypeDescriptor 名字比较；`type_info::name` 0 | 见 §3.6 | T（08 可直接支持/可改 R）；不 host RTTI |
| **exception_ptr/对象模型** | guest 堆 0x54 对象、`__ExceptionPtr*`、`shared_ptr`；`_InitBadAllocException` 启动无条件；`current_exception` 只 PPL | 见 §3.6 | 启动对象模型 T；current/rethrow 条件路径 R(08)/终止；08 决定 |
| **STL/容器/字符串类** | guest C++ 类布局；构造/析构/拷贝/分配调用 guest `operator new`；`std::string`/`vector` 等 | 符号如 `std::basic_string`、`std::vector` | T；不用 host 标准库对象；见 §3.6 |
| **allocator/new** | `operator new`/`_malloc`/`_free`/`__calloc_crt`/`__callnewh`/`_set_new_handler`/`HeapAlloc` IAT | 0x4E7D0D/0x4EA519/0x4EA462/0x4E8C58/0x4E8C21 | T（guest 堆/errno/new_handler 保持）；见 §3.8 |
| **Win32 启动/环境** | `GetCommandLineA`/`GetEnvironmentStringsA`/`GetStartupInfoW`/`HeapSetInformation`/`GetSystemTimeAsFileTime`/`GetProcAddress` 4 个 Fls* 等 IAT | `__mtinit` 0x4F0CE5 的 GetModuleHandleW/GetProcAddress | S（10）+ T（CRT 调用者）；见 §3.8/§3.9 |
| **`__security_*`/GS** | cookie 比较/初始化/报告；`__security_init_cookie` 0x5044C4、`__security_check_cookie` 0x4E73EB | 1,144 个 epilogue 检查；GS 失败 0x4F0F4F | T（cookie 作为 guest 状态/检查）；失败路径 07；见 §3.10 |
| **栈/帧 helper** | `__alloca_probe*`、`__chkstk`（0）、`__SEH_prolog4`/`__EH_prolog3*` 等 | `__alloca_probe*` 49 调用点/31 函数（38 `_16` + 11 固定；`instruction-census` §0/`summary`） | 不是 11 route：03/05/06 负责；11 不把它们列 R/T 决策 |

**“内部 helper vs 标准接口 vs Win32 API”的判定顺序**：
1. **先看导入表** → 导入即 Win32 API（S），不是 CRT 内部 helper；`wsprintfA` 走这条（尽管其行为是字符串格式化）。
2. **再看是否为 guest 定义函数**（02 函数表）→ 是；按 target EA 查 manifest；若不在 manifest，看形状：
   - 若形状明显是编译器 ABI/状态 helper（ST0/EDX:EAX/flags、CW/status、`va_start` 特殊、x87 80-bit、SSE2 chunk、DF、guest 变参）→ **不能默认 T**，必须进 manifest（R/F/T 带理由）或 abort；
   - 否则默认 T。
3. **标准接口**（`_sprintf_s`/`_memcpy`/`_sqrt` 等）是“guest 定义 + 已知外部合同”；route 仍由 manifest/09/11 策略定，不因为名字是标准就 F（host 标准库不同）。
4. **内部 helper**（`__checkTOS_withFB`、`start_0`、`__BuildCatchObject`、`__cfltcvt`、`_freefls` 等）必须属于某个函数族/运行时；不允许“无 owner 的孤立 helper”。它们随各自函数族 route（R/F 的调用链不生成；T 的保留）。
5. **无法判定** → `Unknown`；若是 helper 形状 → abort；否则 T + 诊断记录（不静默）。

### 2.6 未知 / 新 helper 的处理

**构建期（主）**：

| 情形 | 动作 | 诊断码（建议） |
|---|---|---|
| 函数形状命中 ST0/EDX:EAX/flags/CW/80-bit/guest 变参/DF/SSE2 kernel 等 helper 形状，但不在 manifest，且不是 02 可证明的普通 guest 函数 | **构建期失败**（不生成、不默认 T） | `crt_helper_unclassified` |
| 一个 manifest 的 R 函数被取址/存到数据，manifest `address_taken_ok=false` | 构建期失败 | `crt_address_taken_unsupported` |
| 调用点 ABI 与条目的 `CrtAbi` 不符（如 ST0 helper 的调用点没有对应 double、返回值不是 I32/I64、guest varargs 目标没有 `g32 arg_area`、host-varargs 目标未标 `host-varargs`/缺 host 槽） | 构建期失败 | `crt_call_abi_mismatch` |
| 调用/取址目标落在 R 函数体内部（非入口） | 构建期失败 | `crt_target_in_replaced_body` |
| manifest 的 target EA 在 02 函数表里不存在/不唯一；或目标不是出口 | 构建期失败 | `crt_entry_target_invalid` |
| manifest 的 `CrtRoute::Abort` 条目被静态证明在正常/已知路径可达 | 构建期失败（要求重新裁定 route） | `crt_abort_reachable` |
| 本轮 `ModuleScope` 内、需要 03 生成 body 的模块没有 manifest | 构建期失败（不是“运行时默认 T”）；shim-only/范围外模块不要求 11 的 manifest；AGERC 本轮不生成时由 01/10 回答导出 | `crt_manifest_missing` |
| 模块 PE sha 与 manifest 不符 | 构建期失败 | `crt_manifest_sha_mismatch` |
| R/F 条目的 host 入口原型包含 host 指针/host 容器/host 异常类型；**host `...` 仅允许 A7/A24 的 HostVarargs 例外（函数表 host-varargs）** | 构建期失败（接口检查；host-varargs 例外除外） | `crt_helper_abi_invalid` |
| R 条目标记 `needs_guest_ptd`/`needs_guest_heap` | 构建期失败（R 不应依赖；改 T） | `crt_r_forbidden_state` |
| `Stage0` 配置引用了完整集专属 entry（如 current_exception 的 host 实现）而没有等价物 | 构建期失败 | `crt_stage0_route_invalid` |

**运行期（次）**：
- 只有 `CrtRoute::Abort` 的终止桩、02 的 function-table miss、以及 06/07 的终止路径会在运行期拦截；**没有运行期“新 helper 自动判 route”**。
- 运行期到达终止桩 → 06/07 的 `guest_trap`/`guest_terminate`（带 `crt_abort:<symbol>`、EA、线程、当前函数、模式）；不静默返回/不 no-op。
- 若 08/06 的 R 入口缺实现 → 12 的链接期失败；不允许“运行时找不到就 T”。

### 2.7 构建期 vs 运行期

| 面 | 构建期 | 运行期 |
|---|---|---|
| route | 查 manifest、校验 ABI/取址/owner、生成调用点/终止桩 | 不查 route；函数表/调用点已生成 |
| helper 入口 | `host_symbol` 声明、R/F 实现链接、S shim catalog | 调用 host 函数/10 shim |
| ST0/EDX:EAX/varargs | 03/02 的调用点 lowering；11 给 `CrtAbi` 与签名 | 值已经 `double`/`i32`/`i64`/`g32`；不持 x87 栈/virtual EFLAGS |
| PTD | 字段布局表/owner 校验；`__getptd*` T | guest T 代码按 guest 布局读写；host helper 通过 `crt_state` 访问（若需要）；05 提供每线程/FLS |
| TLS/FLS | 不硬编码索引；只声明 CRT 会运行时申请 | guest T 调 10 的 Tls/Fls API；05 服务/回调 |
| EH/SEH4 | 06 解析 FuncInfo/SEH4；11 不生成 R 的 guest EH runtime | 06/07 host EH；R 入口/终止桩 |
| math/fenv | 09 决定 M1/M2；11 条目/调用点 | 09 helpers；M1 无 per-thread CW/MXCSR |
| 诊断 | manifest/校验/abort 码 | 终止桩、02 miss、fault（07） |

### 2.8 需要其他模块提供的元数据（11 的识别依赖）

| 提供方 | 11 需要的元数据 | 用途 / 待确认 |
|---|---|---|
| 02 | 函数入口集合（含折叠/字节解码）；`GuestAbi`/`CallSiteAbi`（参数位置/返回类/清栈/varargs/ST0）；address-taken 集合；函数表 target→entry；chunk→owner；`guest_fn32`/合成 EA；`CallPlan` 归 03 生成期 | route lookup、call-site ABI、取址合法性；**R helper/`arg_area` 的 02 函数表/合成 EA**（布局已冻结，见 §4.10-2） |
| 03 | 调用点/指令形态（ST0 消费、flags 消费、varargs、DF）；`InsnRole`/helper 站点；是否已识别 `__CIsqrt`/`__ftol2*` 的 call-site 模式 | `CrtCallRequirement` 校验；`FlagsOut` 是否需要 |
| 01 | 启动表/根（C 7/C++ 16/atexit/前终止）；入口链；`GuestEnvProfile.fls_exports`（默认 Present）/4 个 `Fls*` 可用；命令行/env；`_WinMain` 参数；`StartupTableManifest`；`IsProcessorFeaturePresent(10)` 由 09 唯一定义、01 消费并保证启动时可用 | 启动/退出 T 的根、Stage 0 清单、`_InitBadAllocException` 标记；见 §4.10-1 |
| 04 | guest 堆接口；canonical `mem::copy/move/fill`；guest mem 读写；fault 边界；`__calloc_crt`/HeapAlloc 语义 | R kernel 的实现 substrate、R 不直接接触 arena；见 §4.10-4 |
| 05 | 每线程 TEB/TLS/FLS 值/索引服务；FLS 回调执行；`eh_state*`/`fault_state*` 槽；thread hooks；RAW/CRT 线程；**不分配/不写 PTD** | `_freefls`/`__getptd*` 的 T 运行；translator 槽；见 §4.10-5 |
| 06 | FuncInfo/SEH4 解析；host EH 语义/入口；`__CxxThrowException`/EH runtime 合同；`terminate`；Stage 0 终止；`Seh4FramePlan`；normal cleanup | R(06) 的 owner/接口；SEH4 owner T 的 06 处理；见 §4.10-6 |
| 07 | translator 存储 A（07 已选）/accessor；per-thread translator 状态；`GuestExceptionView`/`guest_dispatch_search(view)`；fault 终止；SEH4/filter 顺序；UEF；`FaultRecord` | `_set_se_translator` 的存储/`_set_se_translator` T、`_CallSETranslator`/FindHandlerForForeignException 的 R(06)（07 搜索/record）；见 §4.10-7 |
| 08 | RTTI/type_info/exception_ptr 对象模型；`current_exception` 条件路径；`__ExceptionPtr*` R/T；`type_match`/`td_equal`；TypeDescriptor 名字匹配；**不直接读写 PTD（A9；经 06/07 的 host state/11 accessor 间接）** | RTTI/exception_ptr route；无法用 host RTTI；见 §4.10-8 |
| 09 | M1 主/M2 选项；`MathEntry`（`__ftol2*`/`__CI*`/数学/fenv 的 route/语义/impl/errno）；fenv/CW/MXCSR；`CpuFeature`/`IsProcessorFeaturePresent(10)` 唯一定义；UB；host libm/FMA/long double；数学 helper 签名/out 指针 | 11 的数学条目/调用点；见 §4.10-9 |
| 10 | IAT shim catalog；`wsprintfA`/`Fls*`/`Tls*`/`RaiseException`/`RtlUnwind`/`GetLastError`/`EncodePointer`/`HeapAlloc`/`SetUnhandledExceptionFilter` 等；shim 的 varargs 读取/回执；host 异常边界 | S 条目/调用；`wsprintfA` 归属；见 §4.10-10 |
| 12 | manifest schema/落盘；生成器校验；诊断出口码；两模式构建；host helper 库链接；编译 flags；测试/探针注册 | 所有接口的落地；见 §4.10-12 |

### 2.9 误判 / 歧义 / 缺失

- **同名多入口/别名**（如 `_memcpy` 与 `_memcpy_0`、`__ftol2_sse` 与 `__ftol2_sse_excpt` excpt 入口）：以 02 的入口集合为准；manifest 条目的 `ea` 必须精确到入口；别名/标签不是新函数；若名称对应多个入口 → 构建期报告，人工裁定。
- **R 函数体被其他函数引用**（异常 handler、cleanup、共享 chunk、数据表）：R 函数体不生成；若引用存在 → 构建期失败（`crt_target_in_replaced_body`），除非引用目标可被 06/08 的 host 入口替换（如 `__CxxThrowException` 的调用点本来就直接 call 入口）。
- **间接调用目标**：由 02 的函数表解析；R 且 Normal ABI 的条目可以入表；非 Normal ABI 的 ST0 helper 不入表（取址检查）；若间接目标无法静态解析，02/03 运行期 miss trap（不是 11 的“猜 route”）。
- **`COLLAPSED` 缺失**：不能把“看不到”当“没有”；必须以 PE 字节/02 为准；`_memcpy_0` 的未解码字节在 R 下不再要求精确解码，但仍需确认其入口/调用/取址（02/12）。
- **IAT 缺失/未解析**：S 由导入表决定；GetProcAddress 动态解析（`__mtinit` 的 4 个 Fls*）由 01/10 负责；这几个不是静态导入，所以 11 不把它们列 S 条目；它们在运行时由 10 的导出回答。
- **AGERC/动态模块（A29）**：route manifest 只覆盖 **`ModuleScope` 内、需要 03 生成 body 的模块**；AGE 恒在。AGERC 按 01 的 AGERC 延后/`ModuleScope`：若本轮不在生成范围（shim-only/不生成 03 body），11 **不要求其 manifest**、也不默认为 T，导出由 01/10 回答；若纳入范围，则需独立 manifest/复审，不能沿用 AGE 的表。D13 的延后不得用默认 stub 实现。
- **未被引用的 helper**（`__ftol2_sse_excpt` excpt 入口、`start_*` 等）：若被 R 入口覆盖则不可达；若仍有别的引用，按 manifest/`Abort`/诊断处理；不能因为“无人调用”就静默丢掉可能被取址的入口。
- **Stage 0 可达性判断错误**：静态不可达不是证明；Stage 0 终止桩覆盖“漏网”的 throw/fault；完整集需 07 的运行期证据。不要把静态下界写成“绝不会发生”。

---

## 3. 规则 / Route 策略

### 3.1 五种 route 的含义与边界

| route | 定义 | 生成物 | 调用点 | 运行期状态 | 备注 |
|---|---|---|---|---|---|
| **T** | 翻译 guest 函数体为低层 C++ host 函数 | 生成 host 函数/函数表 entry；由 02 的 `GuestAbi`/`CallSiteAbi` + 03 的 `CallPlan` 决定 ABI | 普通 host call（或 02 的 variant） | guest 对象/PTD/堆按 guest 布局 | 默认；适用于业务、静态 CRT/STL、启动/退出、stdio/locale、STL 容器、RTTI 正常路径 |
| **R** | 不生成 guest 函数体；由 `owner` 的 host 等价实现承接 | 生成 `host_symbol` 的入口/表项；`body_generated=false` | 通过 `host_symbol`；**非 Normal ABI 时**由 03 的 helper 站点重写 | 不得拿 host 对象替代 guest 对象；只收发 guest handle | owner 可为 11（内存 kernel）、06/07（EH/异常运行时）、08（RTTI/exception_ptr）、09（数学/转换/fenv） |
| **F** | 不生成 guest 函数体；**直接转发 host 标准库**（libm/libc/libc++/libc++abi） | host 标准库调用；不做语义适配 | 同 R | 只允许固定宽度标量/数值；不得带 host 对象/errno/locale | 仅 ISO C 数值语义且接受/登记宿主差异；是否用 F 由 09 定 |
| **S** | 目标为 PE 导入的 Win32 API；由 10 的 shim 实现 | 10 的 shim 调用；无 guest 函数体 | 由 IAT 解析（D7：静态 IAT 编译期绑定） | shim 内部实现平台差异；guest 只见 handle | `wsprintfA` 属于 S；见 §3.5 |
| **Abort** | 不生成函数体；入口为 06/07 的统一终止桩 | `guest_trap/guest_terminate` 包装 | 任何调用进入即终止 | 不构造 guest 异常对象 | 用于“已知不支持且必须可链接”的入口；正常可达的 Abort 应在构建期被拒（§2.6） |

**与 06 的 `CrtRoute` 对齐（A21，已冻结）**：**11 五值 `CrtRoute{T,R,F,S,Abort}` 是生成/运行期真源**；06 的 `EhOwnerRoute{T,R,A}` 只存三值并引用 11 route：`T→T`、`R→R/F/S`、`A→Abort`，具体 kind 由 `CrtEntry.route`/`owner` 决定。**06 拥有 EH runtime 实现**（`eh_runtime`/`__CxxThrowException`/异常对象/匹配/SEH4/`terminate` 等），11 只登记 route/owner/声明；07/08 引用 06 的实现（08 的 `type_match` 例外，为 R(08) helper）。06 的 `Replace` 不意味着“11 自己实现”；R/F/S 的 body 不生成。

**为什么不是“整套 CRT 替换”**（C7）：
- guest CRT/STL 是静态链接的 guest 代码；`std::string`/`vector`/`std::exception`/`type_info`/`exception_ptr` 的对象布局、分配、异常对象、RTTI 数据都是 guest x86-32 对象；换成 host libc++/MSVC x64 会引入 64 位指针/不同布局/不同类型匹配，违反方案 §1.1/§1.10 与 D2。
- 启动/退出顺序（7 C / 16 C++ / 9 atexit、`_initterm_e` 早停、`__cinit` 的登记顺序）与失败语义（`__amsg_exit`）是 guest 可见；重实现会与 01 L1 冲突。
- stdio/locale/errno/time 依赖 guest PTD/locale 结构/代码页，host 库不提供相同对象/行为。
- 旧原型只证明“个别函数可以 hand-lower”（`prototype/system-lib/REPORT.md` §0/§6），不是整套替换的可行性证据。

**为什么不能透传 host 对象**（C3/C8）：
1. **地址空间**：guest 对象是 4G arena 内的 32 位 `g32`；host 对象是 64 位指针（win x64/macOS arm64）。把 host 指针放进 guest 内存/寄存器会立刻破坏“guest 函数只收发 guest handle”的合同，且 guest 可能把它当 EA 解引用。
2. **布局/ABI**：guest 是 MSVC x86-32 的类布局/虚表/偏移；host 是 MSVC x64 或 Itanium/libc++ 的布局；同一 `std::string` 的对象大小/指针宽度/SBO 不同；同一 `type_info` 的 RTTI 数据/名字格式不同。
3. **类型/异常**：host 异常对象/host `type_info`/host `catch` 与 guest 的 ThrowInfo/CatchableType/TypeDescriptor 不是同一套；host `std::exception_ptr` 是 host 对象。
4. **分配/生命周期**：guest 堆是 04 的 arena 分配器；host 堆不受 guest 回收/句柄管理；host 容器/字符串在 guest 对象里会造成双重释放/悬垂。
5. **线程状态**：host `errno`、host locale、host `thread_local` 与 guest PTD/TLS/FLS 不同；host 线程可能与 guest 线程 1:1 但状态不能互相替代。
6. **平台差异**：host 64 位 WIN32 API 不能代表 guest 32 位语义（D2）；macOS 无 Win32/SEH。

#### 3.1.1 11 的产物 / 生成形态（11 不生成 guest 函数体；03 是生成器）

| route | 03 的生成形态（消费 11 的表） | 11 提供的数据/产物 | 运行期 |
|---|---|---|---|
| T | 正常 host C++ 函数（03 §3.2 的函数形状）；由 02 的 `GuestAbi`/`CallSiteAbi` + 03 的 `CallPlan` 决定参数/返回/varargs/ST0/flags；帧/栈/异常由 03/05/06 | 不需要条目（默认 T）；特殊 T 条目的 `stage0`/owner/evidence；`CrtCallRequirement`（若有） | host 函数；函数表 entry（若被取址/间接） |
| R（Normal ABI） | 不生成 body；调用点发 host call 到 `host_symbol`；被取址时函数表映射到同一 host 入口（若 `address_taken_ok`） | `CrtEntry{route=R, owner, host_symbol, abi=Normal, host_signature, address_taken_ok}`；`CrtCallRequirement` | 调用 host 入口；无 guest body |
| R（ST0/EDX:EAX/varargs 等） | 不生成 body；03/09 把调用点按 `CrtAbi` 变成 helper 调用（如 `double -> double`/`int32`/`int64`/`g32 va_list`/`g32 arg_area`；`HostVarargs` 的 guest 4 字节槽→host `u32`）；不建普通函数表项（除 manifest 允许的 Normal ABI 入口）；`HostVarargs` 条目的函数表标 host-varargs、不固定 `InvokerFn` | `CrtEntry{abi=St0ToSt0/St0ToI32/St0ToI64/VaListPtr/VarargsGuest/HostVarargs}`；`CrtCallRequirement`；`host_signature`；`address_taken_ok=false` | helper 站点已生成；无 x87/guest 寄存器状态；T4 只按 A33 批准 |
| F | 不生成 body；调用 host 库入口（或 09 的 F 入口）；只用标量/`g32` out | `CrtEntry{route=Forward, owner=09/11, host_symbol}`；09 的平台差异登记 | host libm/libc 调用；不 guest catch |
| S | 不生成 body；调用 10 的 shim（IAT 目标的 `ShimCall`/新 ABI） | 不建 11 条目；导入表/10 catalog 是权威；`wsprintfA` 归属 10；11 只标 `CrtClass/Win32Import` 的候选（诊断） | 10 的 shim |
| Abort | 不生成 body；入口为 06/07 的终止桩 | `CrtEntry{route=Abort, stage0, host_symbol}`；诊断/`evidence` | 06/07 terminate；不返回 |

- **11 的“生成产物”只有数据**（`CrtManifest`/`CrtResolvedTable`/`CrtCallRequirement`/`CrtCallOverride`/诊断）+ **host helper 库的 R/F/S 入口声明/实现**（R(11)、R/F(09)、R(06)、R(08) type_match、S(10)）；**不发射 LLVM IR/C++ 函数体**（03/12）。
- **标签/表**：构建期把 `CrtEntry` 写入 12 的 manifest；03 在生成时按 route 发 T 体/调用/host helper/终止桩；02 的 `GuestAbi` 仍是参数/返回/ABI 真源；11 不另建第二份 ABI 表（`CrtEntry.host_signature` 是校验/声明用，必须与 02/12 一致）。
- **不内联/不 LTO 强制**：R/S 的 host 入口可被 12 的编译/LTO 内联（正常 host C++ 优化）；但**语义仍是 R/S 的 host 入口**，不因此变成 T/guest 代码；F 的 host 库调用同样；若 12 要 LTO 屏障，由 12 定，11 只要求不改变 guest 可见语义。
- **不生成 guest 函数体** 的含义：R 的目标 EA 没有“guest 代码段”；data reference/取址必须由 02 的入口表/合成 EA/映射处理；内部 chunk/中段不可达（`crt_target_in_replaced_body`）。
- **T 的 11 相关“标签”**：Stage 0/Full、owner（`owner=06/08/09` 的 T 条目；07/08 只给 helper）、`needs_guest_ptd`、`is_variadic`、`abi` 等都由 11 的 manifest 提供；03/06 决定实际生成形态；11 不插入逐指令标签。

### 3.2 总 route 表（A：启动 / 退出 / 运行期）

> 证据列：EA/报告；`展开` 直接 call 计数仅作可达性/规模参考（下界），不是 route 阈值。
> **A = 启动/退出/运行期（非 EH 的 guest CRT 正常路径）**；**所有未列出的 guest 函数默认 T**。

| 函数/族 | 代表 EA / 符号 | 计数/证据 | route | owner | Stage 0 / 完整集 | 依据/备注 |
|---|---|---|---:|---|---|---|
| PE entry → CRT startup | `start` 0x4EDBDE；`___tmainCRTStartup` 0x4EDA71 | 01 §1.2 | **T** | 11（body）/01 根 | T / T | 01 L1：loader 只调 entry；`__SEH_prolog4` 帧由 06 处理 |
| security cookie | `__security_init_cookie` 0x5044C4；`__security_check_cookie` 0x4E73EB；`___report_gsfailure`/`__call_reportfault` 0x4F0F4F/0x4F142E | 1,144 个 epilogue 检查（`special-stack-forms`/`instruction-census`） | **T** | 11/03/05 | T / T | cookie 是 guest 全局（0x559A68/0x559A6C）；检查/失败路径 guest 代码；失败→07 终止；不把 host canary 当 guest cookie |
| 堆/线程/IO/argv/env 初始化 | `__heap_init` 0x4FA2D4；`__mtinit` 0x4F0CE5；`__ioinit` 0x504233；`__setargv` 0x5040E1；`__setenvp` 0x503E6B；`__wincmdln` 0x503E0C；`___crtGetEnvironmentStringsA` 0x50419C | `startup-loading` §1.2–§1.3 | **T** | 11（body）/01/10 | T / T | 顺序/失败（`__amsg_exit(8/9/0x1B/0x10/0x1C)`）是 guest 可见；FLS/PTD 见 §3.9 |
| C 初始化器表 / `__initterm_e` / 空循环 | C 7 个 0x51D568..0x51D588；`__initterm_e` 0x4EE130；`sub_504478`/`sub_50449E` 空循环 | `startup-loading` §1.3.2/§1.3.3 | **T** | 11（body）/01 根 | T / T | 保持 `__initterm_e` 非 0 早停语义；空循环不造语义 |
| C++ 初始化器表（16）/ `__cinit` | `__cinit` 0x4EE154；表 0x51D520..0x51D564 | `startup-loading` §1.3.1/§1.3.3 | **T** | 11（body）/01 根 | T / T | 表顺序不是地址顺序；`__cinit` 的 `_atexit` 登记与 `[0x55F2FC]` 条件项保留 guest 行为 |
| C 初始化器 #4/#5 | `sub_4F110F` 0x4F110F；`sub_4F1644` 0x4F1644 | 各 15 B；调用 `IsProcessorFeaturePresent(0x0A)` | **T** | 11/09/10 | T / T | 写 `[0x55F2E8]`/`[0x55F2E4]`；值由 09 唯一定义、10 转发、01 消费；见 §3.7 |
| C 初始化器 #7 | `sub_503DFE` 0x503DFE → `SetUnhandledExceptionFilter(__CxxUnhandledExceptionFilter)` | `seh-bridge` §1.9.3；UEF 3 个调用点 | **T** | 11/10/07 | T / T | `SetUnhandledExceptionFilter` 是 S（10）；回调 `__CxxUnhandledExceptionFilter` 是 guest T；Stage 0 不调 guest UEF（登记） |
| 启动 `__ExceptionPtr` | `sub_51C2A9`（初始化器 #16）；`_InitBadAllocException` 0x50CBB1；`_CopyException` 0x50CA1F；`__ExceptionPtr` 构造 0x50C332；`_CallCopyCtor` 0x50C2BA；atexit 0x51C423 | `rtti-exception` §1.4；`cost-eh` §9.2；A13 | **T**（`StartupExceptionPtrRoute::Keep`，默认） | 11（body）/08 | T / T（Keep）或显式 Stub | 不读 PTD、成功不抛；保留 guest ThrowInfo/CTA/0x54 对象；`Stub` 需 08/11 等价物与差异登记（`ExceptionPtrStubUnproven`），默认不选 |
| atexit / 退出 | `_atexit` 0x4E873D；`_onexit`/`__onexit` 0x4E86xx；`__onexitinit` 0x4E86D0；`doexit` 0x4EE1EB；`_exit` 0x4EE32B；`__exit` 0x4EE341；`__cexit` 0x4EE357；`__c_exit` 0x4EE366 | `startup-loading` §1.2.3/§1.3 | **T** | 11（body）/06 | T / T | atexit 链/前终止表（0x51D58C.. 3 个函数）/空表；`doexit` 的 SEH4 帧由 06；`ExitProcess` 是 S；Stage 0 正常退出由 06 S0-6 |
| 启动失败/终止 | `__amsg_exit`/`_amsg_exit`/`_fast_error_exit`；`_abort`/`abort` 等 | `startup-loading` §1.2.2 | **T** | 11/06/07 | T / T | 失败路径不抛 guest 异常；终止日志/退出码由 06/07/12 |
| 命令行/环境/初始化作用项 | `___crtGetEnvironmentStringsA`、`GetStartupInfoW`、`GetCommandLineA` IAT、`__initp_misc_cfltcvt_tab` 0x4F2502、`__cfltcvt_init`、`__cfltcvt` | `startup-loading` §1.2.2；`fp-persistent` §1.2.4 | **T** | 11/10 | T / T | 输入字符串的来源/编码由 01/10 定；`__cfltcvt` 属格式化链（T，见 §3.12） |
| `__mtterm` | 0x4F09C4 | 只 `__mtinit` 失败路径调用（`tls-lifecycle` §1.1.4） | **T** | 11/05/10 | T / T | 用 `[0x55E470]` 清 FLS/TLS 索引；正常退出不调用 |
| `__setdefaultprecision`/`__fpmath`/fenv 设置 | 0x4F2525/0x4E7F38/0x510D62/0x506F28/0x505CB5/0x505CE0/0x505D38 | `fp-persistent` §1.2 | **R(09)**（M1） | 09/11 | R / R | M1：no-op/模型常量；M1 不保留 per-thread CW；M2：改 T（09 决定）；`___set_fpsr_sse2` 在 M1 不可达 |
| `_set_se_translator` | 0x4E8C80；调用 0x4122CE/0x41389C | `seh-bridge` §1.1；`startup-loading` §1.3.3 | **T**（A，07 已选） | 11/07 | T / T | 写 guest PTD `+0x80`；返回旧值；main 安装/复位；worker 默认 0（不复制）；仅 11 改 B 才 R(07)（07 已按 A 冻结） |
| `_set_new_handler` | 0x4E8C21；调用 0x4122D8 | `startup-loading` §1.3.3；`prototype/system-lib` §3.5 | **T** | 11/10/06 | T / T | 使用 `EncodePointer`/`DecodePointer`（S，10）；返回旧值；new handler 是 guest 函数（T） |
| `__initterm_e`/`_initterm` | 0x4EE130 等 | 同上 | **T** | 11/01 | T / T | 不把宿主调用的初始化顺序复制进 loader |
| `_wsprintfA`-类入口 | 见 §3.5 | 导入 | **S** | 10 | S / S | 不是 11 route |

### 3.2.1 总 route 表（B：内存 / 字符串 / 格式化 / 分配 / 转换）

| 函数/族 | 代表符号 / EA | 调用点（展开直接 call，下界） | route | owner | Stage 0 / 完整集 | 依据/备注 |
|---|---|---|---:|---|---|---|
| `_memcpy` | 0x4E74B0（旧 AOT intrinsic 同一入口） | 202 | **R** | 11（内部 04 `mem::copy`） | R / R | 202 次 + 大流量；guest SSE2 chunk 不生成；R 返回 dst；**重叠默认 copy/UB（A26），不擅自用 move**；见 §3.3 |
| `_memcpy_0` | 折叠函数（0x4E78E0 附近，报告：未解码字节） | 43 | **R** | 11 | R / R | 同 `_memcpy`；**替换后不再需要精确 CFG decode**；入口/调用/取址仍由 02 确认（§2.2.2） |
| `_memset` | 0x4E7400 | 185 | **R** | 11 | R / R | SSE2 chunk 0x4F1055/0x4F10B5 是 `_memset` 的 chunk，不是入口；R 返回 dst；见 §3.3 |
| `_memmove`/`_memmove_s` | 0x4EE?（`_memmove_s` 1 个展开 call） | 1 | **R**（`_memmove`）/ **T**（`_memmove_s`） | 11 | R/T / R/T | `_memmove_s` 是 secure CRT 包装（参数校验/errno），T 保留其语义并调 R 的 `_memmove`；`_memmove` 语义见 §3.3 |
| `_memchr` | `_memchr` 4 | 4 | **T**（主）/ R（备） | 11 | T / T | 简单标准函数；没有大规模/SSE2 证据；默认 T |
| `_str*` / `_str*_s`（含 `strlen`/`strcmp`/`strcpy`/`strcat` 的等价入口） | `_strcpy_s` 91、`_strncpy_s` 19、`_strcat_s` 11、`_strncmp` 16、`_strstr` 7、`_strchr` 1、`__stricmp` 67、`__strnicmp` 1、`__strupr_s` 1、`_atoi` 65、`__itoa_s` 18；`strlen`/`strcmp`/`strcpy`/`strcat` 若有入口/内联形态也同属此族 | 见左 | **T** | 11 | T / T | guest CRT 语义（locale/errno/invalid parameter/`_s` 变体）；`_strrchr`/DF 形态若 03 不能 T → 改 R（候选，见 §3.3）；不 F（host `str*` 的 locale/errno/`_s`/`wchar_t` 不同） |
| `_qsort` | `_qsort` 5 | 5 | **T** | 11 | T / T | comparator 是 guest 函数指针（02 表）；T 保留调用约定；不 F（host `qsort` 会调 host 栈/ABI） |
| `_rand`/`_srand` | `_rand` 71、`_srand` 3 | 74 | **T** | 11 | T / T | 读/写 PTD `+0x14`；不能 F（host `rand` 序列/状态不同） |
| `_atoi` | 65 | 65 | **T** | 11 | T / T | locale/溢出/errno；不 F |
| `_strgtold12_l` | 0x4F5EF8；调用 0x506B15/0x506BBD | 2 | **R(09) 整链**（M1；不 T） | 09/11 | R / R | 写 12 字节 80 位 out + EAX；M1 整链 R(09)（`_strgtold12_l` + 两个 80→double 消费者 + 两个转换入口），语义 host `strtod`/`strtof`（locale/errno 按 09 登记）；正常可达性 `[待核]`；见 §3.7/M17 |
| `_sprintf_s` | 0x4E?（折叠）；调用 365 | 365 | **T**（主）/ R（备）；**T vs R/F 未决** | 11 | T / T（未决） | guest 变参。T：guest `g32 arg_area`/`va_list`，不调用 FormatService；**若改 R/F：按 A7/A24 host-varargs 例外**（host 槽读取器；不走 guest arg_area）；非 F（host printf 语义/ABI/CP932 不同）；**11 不擅自改 route**；见 §3.12/§8.2 |
| `_vsprintf_s` | 4 | 4 | **T**（主）/ R（备） | 11 | T / T | 显式 `g32 va_list`（**保持 guest va_list**，不是 host-varargs）；T 直接读 guest 内存；若 R 也走 guest `va_list` 的 `FormatService` 读法；见 §3.12 |
| `__vsnprintf_s`/`__vsnprintf` | 2/1 | 3 | **T**（主）/ R（备） | 11 | T / T | 同上；size 变体语义（返回 -1/终止符）由 guest 代码保持 |
| `_printf` | 5 | 5 | **T**（主）/ R（备）；**T vs R/F 未决** | 11 | T / T（未决） | T guest varargs；若改 R/F 按 A7/A24 host-varargs；不擅自改；`_printf` 的 SEH4 帧由 06（39 帧中）；见 §3.12/§8.2 |
| `wsprintfA` | IAT user32；**68 点（61 direct + 7 IAT）** | 68 | **S**（10） | 10 | S / S | **Win32 API + host C++ 变参入口（A7 例外）**；每个 guest 4 字节槽作为 host `u32` vararg（64-bit/double 两槽）；host va_list 读 u32 后重建；无 size 参数、`%C/%S`/`%n`/CP932、返回 int；`FormatService` 接受 host 读取器；**不是 `_sprintf_s`**；函数表 `host-varargs`，非固定 InvokerFn；68 点 static direct/IAT T1；见 §3.5 |
| 格式化内部链 `__cfltcvt*` / `__cfltcvt_init` / `_cfltcvt_l` 等 | `__cfltcvt` 族 | 见 §3.12 | **T** | 11 | T / T | 是 `_sprintf_s` T 的依赖；若 `_sprintf_s` 改 R/F（未决），按 11 `FormatService`/host-varargs 合同复用或废弃；不 F |
| 分配/new | `operator new` 0x4E7D0D；`_malloc` 0x4EA519；`_free` 0x4EA462；`_calloc`/`_realloc`；`__calloc_crt`/`__malloc_crt`；`__callnewh` 0x4E8C58；`operator delete` | `_malloc` 33/`_free` 99/`_calloc` 35；`operator new` 失败路径 | **T** | 11（body）/04/10 | T / T | guest 堆（04）-> `HeapAlloc`（S）；errno（PTD `+0x08`）/new_handler/`bad_alloc` 对象是 guest；**不 R**（R 会重实现 errno/new_handler/异常路径；收益不值得）；`__calloc_crt` 用于 PTD/onexit |
| `malloc`/`free` 公共包装 | `_malloc`/`_free` 同上 |  | **T** | 11 | T / T | 不 F：host `malloc` 返回 host 指针、不写 guest errno |
| `_newmode`/`_set_new_handler` | `__callnewh`/`_set_new_handler` | 见 A | **T** | 11/10 | T / T | `Encode/DecodePointer` 是 S；new handler 是 guest 函数 |
| 堆初始化 | `__heap_init` |  | **T** | 11/10 | T / T | `HeapCreate` IAT（S）；`[0x55E920]` guest 全局；见 A |
| 字符串/转换标准入口 | `_strcpy_s` 等 |  | **T** | 11 | T / T | 见上 |
| `_aligned_*`/`_msize`/`_expand` | 未发现（`prototype/system-lib` §6；`abi-signature`） | 0 | 默认 **T**（若出现） | 11/04 | T / T | 若未来出现，按 04/10 接口处理；不凭空 R |
| `__alloca_probe*`/`__chkstk` | `__alloca_probe*` 49 调用点/31 函数（38 `_16` + 11 固定） | 49/31 | **不是 11 route** | 03/05 | 03/05 | 05 已定：帧/探测映射，不把 helper 本体当普通过程；11 不列 R/T |

### 3.2.2 总 route 表（C：EH / SEH4 / 异常对象 / RTTI）

| 对象/族 | 代表 EA / 符号 | 证据 | route | owner | Stage 0 / 完整集 | 依据/备注 |
|---|---|---|---:|---|---|---|
| `__CxxThrowException` | 0x4E8A6E | 374 call（288 visible + 86 hidden；330 typed + 44 rethrow；4 dual-use）；`eh-patterns` §0 | **R** | 06 | Replace（terminate stub） / Replace（host throw） | **函数级**替换；覆盖 hidden/dual-use；不逐 call 点改；正常退出 S0-6 见 §3.8/§3.10 |
| `___CxxFrameHandler3` | 0x4E7094 | 544 个 `mov eax,FuncInfo; jmp` stub | **R** | 06 | 不生成（到达→终止） / R(06) | 06 的 host EH 解析 FuncInfo；handler stubs 不是函数入口；不生成 guest handler |
| `FindHandler`/`FindHandlerForForeignException`/`CallCatchBlock`/`___FrameUnwindToState`/`___BuildCatchObject*`/`___DestructExceptionObject`/`_CallSETranslator` | 0x4F04C9/0x4F03C2/0x4EFFA1/0x4EFD3F/0x4F02C9/0x4F014A/0x4EFE59/0x4E70FD | `eh-patterns`/`seh-bridge`；`rtti-exception` §1.5 | **R** | **06**（EH runtime owner；07 提供 record/搜索、08 提供 type_match helper） | 不生成 / R(06) | 06 拥有 EH runtime 实现（A21）；`_CallSETranslator`/foreign 搜索引用 07 的搜索/record；`CallCatchBlock` 的通用文本匹配调用 08 `rtti::type_match`（A6）；`___DestructExceptionObject` 的 host 生命周期由 06 唯一 owner（A22） |
| `___TypeMatch` | 0x4EFC8A | `rtti-exception` §1.5；`___TypeMatch` 调用点 0x4EFF2F/0x4F06F2 | **R(08)** | **08** | R / R | 08 `rtti::type_match` 为 canonical（TD+8 + CT properties/HT adjectives/TI attributes）；默认不生成 guest T 版本；不与 06 双实现（A6） |
| SEH4 handler `0x4F1290` / `_EH4_*` | 0x4F1290；`_EH4_CallFilterFunc` 0x506032/`_TransferToHandler` 0x506049/`_GlobalUnwind2` 0x506062/`_LocalUnwind` 0x50607B | 39 帧；47 record；`seh-bridge` §1.9.2 | **R** | 06 | 不生成（正常帧/cleanup 由 06 保） / R(06) | 不是 `_except_handler4` 符号；`0x4F1290` 的 `0xE06D7363` 清理钩子由 06；不生成 guest handler |
| `__except1`/`__except2` | 0x505AF0/0x505BBA | 5/1 call（`_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`） | **R(09)**（M1；不生成） / T（M2） | 09 | 不生成/直接到达 trap·terminate / 09 | 不是 SEH4 filter；`_raise_exc_ex` 出口；M1 R(09) 不生成；M2 T（A17） |
| `__raise_exc_ex`/`__handle_exc`/`__87except`/`__startOneArgErrorHandling`/`__check_range_exit`/`cintrinexit` 等 | 0x505456/0x505755/0x506F87/0x4F276E/0x4F2869/0x4F5C3B | `fp-persistent` §1.2.2/§1.5 | **R(09)**（M1，不可达） / T（M2） | 09 | 终止若到达 / 09 定 | 数学错误/状态 helper；不生成；`RaiseException`（IAT 0x50567A）若到达→07/06 终止（Stage 0） |
| `__XcptFilter` | 0x4FA18A | 2 个 SEH4 filter（`__callthreadstartex` 0x4EA349、`___tmainCRTStartup` 0x4EDBAC）；`fp-persistent` §1.5.2 | **T**（完整集） | **11（T body）/09（FpExceptionMap）/06（调用）** | 不生成（Stage 0 filter 丢弃） / T（完整集） | 唯一 owner 按 A17：11 T(full)+09 码表+06 调用；07 只给 record；不是 11 的 R |
| `__CxxUnhandledExceptionFilter` | 0x503DBC；`SetUnhandledExceptionFilter` 0x503DFE | `seh-bridge` §1.9；07 §4.6 | **T** | 11/07 | T / T | 由 10 的 UEF shim 存回调；完整集 07/10 可取回；Stage 0 不调用 guest UEF（登记差异） |
| `terminate`/`_inconsistency` | 0x4F0E60/0x4F0EAC（SEH4 prolog call 0x4F0E67/0x4F0EB3） | `eh-patterns` §1.6；06 §3.9 | **R** | 06 | 不生成/06 终止 / R(06) | 06 的 host 终止合同；guest `terminate_handler`（PTD `+0x78`）可由 11 的 PTD 接口提供；是否保留 guest 版本待 06 |
| `__ArrayUnwind` / eh vector destructor/constructor iterator | `__ArrayUnwind`（SEH4 prolog 0x4E7818；scope 0x54C358）；0x4E7840/0x4E8B?? | `seh-bridge` §1.9.3；`cost-eh` §9.1.1 | **T** | 11（body）/06（SEH4/异常语义） | T（正常 cleanup 保留）/ T | 正常路径直接清理不能删；异常语义由 06；不是 R(06)；A22 的正常 cleanup 保留 |
| `__IsNonwritableInCurrentImage` | 0x505240（inline SEH4 帧；scope 0x54D420） | `seh-bridge` §1.9.1 | **R** | 06 | 不生成 / R(06) | 唯一调用者 `0x4F1290`（R）；06 的 host SEH4 不需要 guest 版本；若 06 需要，host check |
| `___RTtypeid`/`___RTDynamicCast`/`FindCompleteObject`/`PMDtoOffset`/`FindMITargetTypeInstance`/`FindVITargetTypeInstance` | 0x4EE490/0x4EE7A5/0x4EE50D/0x4EE523/0x4EE547/0x4EE64F | `rtti-exception` §1.1；调用点 0x4C87EF/0x4C8815（Live2D） | **T**（08 可改 R） | 08/11 | T / T | RTTI 直接支持；guest RTTI 数据/类型名；不用 host RTTI；SEH4 AV filter 由 06；见 §3.6 |
| `type_info::operator==`（`td_equal`） | `??8type_info` 3 call | `rtti-exception` §1.5 | **T**（08 可改 R） | 11（body）/08（helper） | T / T | TD+9 名字比较；只用于 `type_info::operator==`/`FindHandler` 异常规格；**不等于通用 catch 匹配**（A6） |
| `__ExceptionPtr*` 启动对象模型 | `_InitBadAllocException`/`_CopyException`/`__ExceptionPtr` ctor/dtor/`_CallCopyCtor`/`__ExceptionPtrCreate/Destroy` | `rtti-exception` §1.4；A13/A23 | **T**（`StartupExceptionPtrRoute::Keep`，默认） | 08/11 | T / T | 0x54 B **独立 guest 对象**（CTA copy/dtor）；不读 PTD；启动/退出保留；06 不替它释放；`Stub` 需等价物（`ExceptionPtrStubUnproven`） |
| `std::current_exception`/`_CurrentException`/`__ExceptionPtrCurrentException`/`_RethrowException`/rethrow 包装 | `std::current_exception` 0x4FE7B9；`_CurrentException` 0x50C912；`__ExceptionPtrCurrentException` 0x50CB73；0x4FE7D1 | 只 PPL 错误路径（0x4FE85D）；本安装全 MPG；`rtti-exception` §5.3–§5.4 | **R(08)**（当前范围，默认 N gate） | 08 | TerminateIfReached / R(08)（仅 G/H 条件） | 正常 MPG 不进入；不 T（T 会读 stale PTD `+0x88/+0x90`）；08 的 `current_exception=Unsupported` 默认；G/H 时才经 06 `raise_cxx_from_record`（A32，默认 N 不提供） |
| `__uncaught_exception` | 0x4EFED7（PTD `+0x90`） | `tls-lifecycle` §1.2.2 | **T**（若 06 经 11 accessor 同步 PTD） / R(06) | 06 | T / T 或 R | 无可见业务直接调用（下界）；若 host EH 不同步 PTD 则改 R/终止；08 不直接读 PTD |
| `__CreateFrameInfo`/`__IsExceptionObjectToBeDestroyed`/`__FindAndUnlinkFrame`（PTD `+0x98`） | 0x4E72E6/0x4E7312/0x4E7339 | `tls-lifecycle` §1.2.2 | **R(06)** | 06 | 不生成 / R | 属于 guest EH runtime 的异常对象链；06 host EH 接管；若保留 T 需 PTD 同步 |
| `__DestructExceptionObject` | 0x4EFE59 | `eh-patterns` §0 | **R(06)** | 06 | 不生成 / R(06) | `pmfnUnwind`/对象销毁由 06 唯一 owner（A22）；`0x4F1290`/`_EH4_*` 不生成；T 路线不生成/不调用该钩子；`__ExceptionPtr` 是独立对象（A23，不归它） |
| `___RTtypeid`/`___RTDynamicCast` 的失败 throw（`bad_typeid`/`bad_cast`） | `__TI2?AVbad_cast`/`bad_typeid` | `rtti-exception` §1.1；`cost-eh` §9.2 | 由 guest T 代码发起 → `__CxxThrowException` **R(06)** | 06 | 06 terminate / 06 throw | 正常成功路径不抛；错误路径按 06 策略 |
| `RaiseException`/`RtlUnwind` | IAT 0x51D1DC 4 点（0x47F8A5/0x4E8AB0/0x50567A/0x50C5A9）；`RtlUnwind` 3 处 | `seh-bridge` §0/§1.8 | **S** | 10/07 | S（Stage 0 终止） / S+07 | 不是 11 的 CRT route；`RaiseException` 的 4 点是 CRT FP/exception_ptr 重抛；正常路径不调 |
| `__CxxThrowException` 正常退出特例（S0-6B） | 0x4123C4；`sub_412290` | `cost-eh` §9.2；A12 | **R(06) 的函数级 route 不变**；0x4123C4 是 **call-site override** | 06/03 | 06 `NormalExitSpecialOverride`（A12）/ 同 | 11 的 `CrtCallOverride` 只引用 06 的 `NormalExitSpecialOverride`（不另造字段），不改变目标 route；见 §3.8/§3.10 |
| `__CxxThrowException` 之外的 `RaiseException` 4 点 | 0x4E8A6E 的 `_CxxThrowException` body 调 `RaiseException`（0x4E8AB0） | `seh-bridge` §1.4 | 不生成（R 后不执行） | 06/10 | 不生成 | 见 §3.10 |
| `___run_...`/异常规格/`CallUnexpected` | `pESTypeList=0` 全 544 FI；`CallUnexpected` | `eh-patterns` §0；`tls-lifecycle` §1.2.2 | **R(06)** | 06 | 不生成 / R | 异常规格未启用；保留接口 |

### 3.2.3 总 route 表（D：数学 / 转换 / fenv / FP helper）

> **本表是 09 `MathEntry` 的 11 路由投影（A31）**，不是第二份语义真源；09 已定 **M1 主方案/M2 选项**。逐函数 route 由构建期 `MathEntry.recommended_route/impl/errno_policy` 生成（`HostLibm→F`、`PortableShared/SelfConversion/ConstantFenv→R`、`Translate→T`、`Abort/Unsupported→Abort`）；M2 的条目由 T 承接（09/03/06/07 负责）。  
> **F 只允许数值标量（double/float/整数/`g32` out 指针）**；不允许 host 对象/异常/errno/locale。

| 入口/族 | 代表 EA / 符号 | 调用点/证据 | M1 路由 | owner | Stage 0 / 完整集 | 备注 |
|---|---|---|---:|---|---|---|
| intrinsic `sqrt` | `__CIsqrt` 0x4E7F70 | 35；链 0x4F2808/0x4E7F8D；ZF 跨调用 | **R/F**（按 `MathEntry.impl`） | 09/11 | R/F / R/F | 替换后 ZF 链消失；不回到 guest flags；`HostLibm`→F、`PortableShared`→R；见 §3.7/§4.7 |
| intrinsic `sin`/`cos`/`log`/`atan`/`exp`/`pow`/`fmod` | `__CIsin` 0x4E9DA0、`__CIcos` 0x4E9C70、`__CIlog` 0x4ECE20、`__CIatan` 0x4ED450、`__CIexp` 0x4EED3C、`__CIpow` 0x4E8070、`__CIfmod` 0x4E8CBA | 15/11/13/11/7/4/1 | **R/F**（按 `MathEntry.impl`） | 09 | R/F / R/F | `HostLibm`→F、`PortableShared`→R；见 §3.7 |
| 标准 `ceil`/`floor`/`modf`/`ldexp`/`frexp`/`fabs` | `_ceil` 0x4EA1E0、`_floor` 0x4ED080、`_modf` 0x4E7D90、`_ldexp` 0x4EEB4C、`_frexp` 0x4EED8B、`_fabs` 0x511116 | 4/21/2/1/1/0+4 collapsed | **R/F**（按 `MathEntry.impl`） | 09 | R/F / R/F | `_modf`/`_frexp` 需 guest out 指针（§3.7）；PC=64 窗口随 R/F 替换消失 |
| 标准 `sqrt`/`exp`/`sin`/`cos`/`acos`/`atan`/`log`/`pow`/`fmod` 公开入口 | `_sqrt` 0x4E7F84、`_exp` 0x4EED00、`_sin` 0x4E9D60、`_cos` 0x4E9C30、`_acos` 0x4EEE60、`_atan` 0x4ED410、`_log` 0x4ECDE0、`_pow` 0x4E8030、`_fmod` 0x4E8CB0 | 公开入口 0 业务直接调用；ConcRT `_fabs`/`_sqrt`/`_exp` 8 collapsed | **R/F**（按 `MathEntry.impl`） | 09 | R/F / R/F | 有的只被 `__CI*`/其他数学入口调用；同一 `MathEntry` 实现 |
| `__ftol2_sse` | 0x4E82C0 | 386（业务）/391（含 `__ftol2`） | **R** | 09/11 | R / R | `double→int32` 向零；`[0x55F2E8]` 分支无效；ST0→i32 |
| `__ftol2` | 0x4E82F6 | 5（2 expanded + 3 collapsed） | **R** | 09/11 | R / R | `double→int64`（EDX:EAX）；内部 nearest+fild 修正不翻译 |
| `__ftol2_sse_excpt` | 0x4E82DC（excpt 入口，有函数体） | 无直接 call；非标签 | **R(09)** | 09 | R / R | 与 `__ftol2_sse` 同语义的 int32 向零 helper；函数体 `fnstcw`/掩码/分派在 M1 不执行；入口以 02 为准；见 M17 |
| `__setdefaultprecision`/`__fpmath`/`__control87`/`__controlfp_s`/`__ctrlfp`/`__load_CW`/`__statfp`/`__clrfp`/`__set_statfp` | 0x4F2525/0x4E7F38/0x510D62/0x506F28/0x505CB5/0x4F2795/0x505C94/0x505CA4/0x505CE0 | `fp-persistent` §1.2.2 | **R(09)**（M1：no-op/模型常量） | 09 | R / R | 启动 `__cinit` T 调用 `__fpmath` R；M2 改 T（需 per-thread CW/status） |
| `___set_fpsr_sse2` | entry 0x505D38（ldmxcsr 0x505D5F/0x505D8F/0x505DA0；SEH4 prolog call 0x505D3F） | `fp-persistent` §1.2.3；SEH4 帧 | **R(09)**（M1）/ T（M2） | 09 | 不生成（帧消失） / 09 | M1 替换/不生成；06 per-owner 表登记帧消失；M2 T 带 AV/ILL filter（A17） |
| PC=64 窗口/数学 fallback | `start_0..5`、`start_11`（entry 0x5060BE；fldcw 窗口 0x5061D9）、`__trandisp1/2`（0x4F2550/0x4F25B7；fldcw 窗口 0x4F2572/0x4F25D9）、`__modf_default` 0x4F1654、`__ceil_default` 0x4FA0B2（窗口 0x4FA0C7）、`__floor_default` 0x502D60（窗口 0x502D75）、`__ffexpm1`、`__fload*`、`__tosnan*`/`__nan2`、`_acos` 0x4EEE60 | `fp-persistent` §1.2.2/§1.3；32 个 80-bit 内存操作数/20 函数 | **R(09)/不生成**（M1） | 09 | 不可达→终止 / 09 | 随数学入口 R 消失；M2 才 T；80-bit 无 host 表示（§3.7） |
| `__except1`/`__except2`/`__handle_exc`/`__raise_exc_ex`/`__87except`/`__startOneArgErrorHandling`/`__check_range_exit`/`cintrinexit` | 0x505AF0/0x505BBA/0x505755/0x505456/0x506F87/0x4F276E/0x4F2869/0x4F5C3B | `fp-persistent` §1.2.2/§1.5 | **R(09)**（M1）/ T（M2） | 09 | 不生成（直接到达→trap/terminate） / 09 | 不是 SEH4 filter；FP 错误→`RaiseException` 出口；M1 R(09) 不生成；M2 T（A17） |
| 47 cast 对 / 3 nearest | 16 个业务 `sub_*`（47 对）；`sub_4E6B20/70/BD0`（3 处） | `fp-persistent` §1.1/§1.4 | **不是 11 route** | 03/09 | 03/09 | 业务函数 T；47 对按 09 的显式截断 helper；3 nearest 保留 nearest（若进入 `sub_4E6B*` 的 T 路径）；11 不列 R |
| 直接 x87 特殊指令 `fsin/fcos/fpatan` | `fsin` 1（0x4CCC80）、`fcos` 2、`fpatan` 2 | `fp-persistent` §1.4.2 | **不是 11 route** | 09/03 | 09/03 | 属指令 lowering；不在 47 窗口；默认 PC=53/nearest |
| `IsProcessorFeaturePresent(10)` | IAT；由 `sub_4F110F`/`sub_4F1644` T 读 | `fp-persistent` §1.6.2 | **S**（10；值 09 唯一定义） | 09（值）/10（shim）/01（消费） | S / S | 两端同值（A14；推荐 1）；不是 11 的 route；`[0x55F2E8]/[0x55F2E4]` 由 T 初始化器写 |
| `__XcptFilter` | 0x4FA18A | 2 个 SEH4 filter | **T**（完整集） | **11（T body）/09（FpExceptionMap）/06（调用）** | 不生成（Stage 0 filter 丢弃）/ T（完整集） | 唯一 owner = 11 T(full)+09 码表+06 调用（A17）；07 只给 record；不是数学入口 |
| `__strgtold12_l` | 0x4F5EF8 | 2 | **R(09) 整链**（M1；不 T） | 09 | R / R | 与 §3.7 的 R(09) 整链一致；M1 不 T；正常可达性 `[待核]`；见 M17/§3.7 |

### 3.2.4 总 route 表（E：线程 / PTD / TLS / FLS / translator）

| 函数/族 | 代表 EA / 符号 | 证据 | route | owner | Stage 0 / 完整集 | 备注 |
|---|---|---|---:|---|---|---|
| `__mtinit` | 0x4F0CE5 | `tls-lifecycle` §1.1.3 | **T** | 11（body）/05/10 | T / T | 动态解析 4 个 Fls*（GetProcAddress）；分配 0x55A234/0x55A230；回调 0x4F0B48；`__calloc_crt(1,0x214)`；不硬编码索引 |
| `__getptd`/`__getptd_noexit` | 0x4F0B2E/0x4F0AB5 | `tls-lifecycle` §1.2.1 | **T** | 11/05 | T / T | FLS/TLS getter 槽；懒分配 PTD（新线程）；返回 guest PTD 句柄；无 PTD 时`__getptd` fatal |
| `__initptd`/`__freeptd`/`_freefls` | 0x4F0A01/0x4F0C77/0x4F0B48 | `tls-lifecycle` §1.2.1 | **T** | 11/05/04 | T / T | FLS callback 是 guest 函数（stdcall 1 参）；05 在线程退出、ctx/栈仍有效时调用；PTD 字段见 §4.5 |
| `__beginthreadex`/`_threadstartex`/`__callthreadstartex`/`_endthreadex` | 0x4EA3C2/0x4EA35D/0x4EA31C/0x4EA2FD | `tls-lifecycle` §1.3.1；仅 MF 路径 | **T** | 11/05/02 | T / T | MF 不支持（05 C 档门控）；`_threadstartex` 只复制 `+0x54/+0x58/+0x04`，**不**复制 `+0x80`；T 保留；`_endthreadex` 先 `__freeptd` 再 `ExitThread` |
| `TlsAlloc/TlsGetValue/TlsSetValue/TlsFree` | IAT 0x51D0D0/0x51D250/0x51D0CC/0x51D0C8 | `tls-lifecycle` §1.1.2 | **S** | 10/05 | S / S | 每线程值在 05；分配位图进程级；不共享；`TlsFree` 不清其他线程值 |
| `FlsAlloc/FlsFree/FlsGetValue/FlsSetValue` | `__mtinit` 动态 GetProcAddress 的 4 个导出 | `tls-lifecycle` §1.1.3；A10 | **S** | 10/05 | S / S | **默认 `GuestEnvProfile.fls_exports=Present`**：10 catalog 导出并真实实现 4 个 Fls*；回调 0x4F0B48；线程退出执行；**`AbsentXp` 仅显式 profile 变体** → TLS fallback、`_freefls` 不执行、PTD 释放差异；见 §3.9/§4.5/§4.10-10 |
| `_set_se_translator` | 0x4E8C80；0x4122CE/0x41389C | `seh-bridge` §1.1 | **T**（A，07 已选） | 11/07 | T / T | PTD `+0x80` 经 11 accessor；返回旧值；worker 默认 0；Stage 0 不消费；仅 11 改 B 才 R(07)；见 §3.9 |
| `_set_new_handler` | 0x4E8C21；0x4122D8 | `startup-loading` §1.3.3 | **T** | 11/10/06 | T / T | Encode/DecodePointer 是 S；new handler 是 guest 函数 |
| `GetLastError`/`SetLastError` | IAT | 05/10 | **S** | 10/05 | S / S | per-thread last_error 在 05 ctx；不是 11；`TlsGetValue`/`FlsGetValue` 的 last-error 语义由 10 |
| `EncodePointer`/`DecodePointer` | IAT 0x51D260 等 | `startup-loading` §1.3.3；`prototype/system-lib` §3.5；A27 | **S** | 10 | S / S | 32 位不透明值；函数值进 02 函数表，`DecodePointer(ThrowInfo)` 是 guest 数据地址（不是函数入口）；不暴露 host 指针 |
| PTD 字段 | `+0x08/+0x0c/+0x14/+0x54/+0x58/+0x5c/+0x68/+0x6c/+0x70/+0x78/+0x7c`（11）；`+0x80`（11/07）；`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`（06/07；08 不直接访问） | `tls-lifecycle` §1.2.2；05 §4.4；A9 | **T 读写（guest 代码）/ 11 accessor** | **11（owner/accessor）/06/07** | T / T | guest PTD 对象 0x214；布局表见 §4.4；host helper 经 11 accessor，不得写 host 指针；06/07 字段由各自 owner 维护/镜像 |
| `__mtterm` | 0x4F09C4 | `tls-lifecycle` §1.1.4 | **T** | 11/05/10 | T / T | 仅失败路径；`TlsFree`/`FlsFree` 由 S；正常退出不调 |
| `_threadstartex` 的 SEH4 帧/`__callthreadstartex` | `__callthreadstartex` entry 0x4EA31C；SEH4 prolog call 0x4EA323；filter 0x4EA33D | `seh-bridge` §1.9 | **T**（owner 06） | 06/11 | 正常帧保留 / T | 线程 start 路径帧；`MF` 不支持门控；06 处理 SEH4 |
| `__freefls` 的 FLS 回调语义 | 0x4F0B48 | `tls-lifecycle` §1.3.2 | **T** | 11/05 | T / T | 由 05 调；`ret 4`；不把 guest callback 变成 host 线程析构；异常→线程退出边界终止 |
| `_beginthreadex` IAT | IAT（若存在；报告未给入口 EA） | `tls-lifecycle` §1.3.1 注 | **S**（若出现） | 10/11 | S / S | 目标 MF 用静态 `__beginthreadex`，不走 IAT `_beginthreadex`；IAT 若出现由 10 实现或 unimplemented；不属 11 |

### 3.2.5 总 route 表（F：Win32 导入 / `wsprintfA` 归属）

**规则**：PE 导入表中的每一个目标 → **S（10）**；11 不列 import 的 route 表（10 的 shim catalog 是权威）。T 的 guest CRT 代码（含 `__mtinit`/`__security_init_cookie`/`_sprintf_s` 等）通过 IAT 调这些 shim；
**不把 host Win32/宿主系统当 guest 语义来源**（D2）。

| 导入/族 | 调用者（CRT/业务） | 归属 | 11 的接口要求 |
|---|---|---|---|
| `wsprintfA` | **68 点（61 direct + 7 IAT）**；旧 shim `kernel32_string.cpp` | **S（10）**；**不是 11 的 `_sprintf_s`** | 10 的 shim 合同 + **11 `FormatService` 强制调用**（A24）：**host C++ 变参（A7 例外）**、每个 guest 4 字节槽作为 host `u32` vararg（64-bit/double 两槽）、shim host `va_list` 读 u32 后重建、**不走 guest `arg_area`/guest `va_list`**；`FormatService` 接受 host 读取器；无 size 参数、`%` 方言、`%C/%S`/CP932、返回 int、**1024 字符**（旧 4096 不是合同）；`%n` 政策由 10；函数表 `host-varargs`，非固定 InvokerFn；68 点 static direct/IAT T1；不另造 formatter |
| `RaiseException`/`RtlUnwind` | CRT EH/FP/exception_ptr/GS 等（`seh-bridge` §1.4） | S（10）；语义 07/06 | Stage 0 → 07 终止；完整集 → 07；正常路径不调；R(06) 的 `__CxxThrowException` 不再调 guest `RaiseException` |
| `Tls*`/`Fls*` | `__mtinit`/`__getptd*`/`__freeptd`/`__mtterm` | S（10）+ 05 服务 | 默认 profile 4 个 Fls* 可解析/真实实现（AbsentXp 显式变体）；回调；每线程值；不共享 |
| `GetLastError`/`SetLastError` | CRT 错误/`__mtinit`/`__getptd_noexit` | S（10/05） | last_error 在每线程 ctx；不读宿主 `GetLastError` |
| `HeapAlloc`/`HeapFree`/`HeapCreate`/`HeapSetInformation`/`VirtualAlloc` 等 | `_malloc`/`_free`/`__heap_init` | S（10/04） | guest 堆/allocator 本体 04；11 的 T 代码按 guest 堆使用；不 host malloc |
| `GetCommandLineA`/`GetStartupInfoW`/`GetEnvironmentStringsA`/`GetModuleHandleW`/`GetProcAddress` | `__tmainCRTStartup`/`__mtinit` | S（10）；01 提供环境 | 命令/环境/编码由 01/10；`GetProcAddress` 4 个 Fls* 由 10 回答；返回 32 位 guest handle |
| `IsProcessorFeaturePresent` | C 初始化器 #4/#5 | S（10）；值 09 唯一定义 | 两端同值（推荐 1，A14）；10 转发、01 消费；`[0x55F2E8]/[0x55F2E4]` 由 T 写；见 §3.7 |
| `EncodePointer`/`DecodePointer`/`EncodeSystemPointer`/`DecodeSystemPointer` | `__callnewh`/`_set_new_handler`/启动 exception_ptr | S（10） | guest handle 往返；不 host 指针；旧恒等语义可作素材；不影响 11 route |
| `SetUnhandledExceptionFilter`/`UnhandledExceptionFilter` | C 初始化器 #7；UEF | S（10）；07 语义 | 存储 guest 回调；Stage 0 不调 guest UEF（登记）；完整集 07/10 调 guest 回调 |
| `ExitProcess`/`ExitThread`/`TerminateProcess` | `doexit`/`_exit`/`_endthreadex` 等 | S（10/05） | 退出/线程终止合同；不跑 guest 析构（`ExitThread`）；05 §3.7 |
| 其余 307 个导入 | 业务/CRT | S（10） | 不在 11 表；10 逐 API 合同 |

---

### 3.3 R 替换的实现边界（guest 句柄、arena、per-thread、ABI）

**R 的定义**：不生成 guest 函数体；`owner` 提供一个**host 入口**，其 guest-visible 语义等于 guest 函数。R **不是**“把 host 对象塞进 guest”；R 的语义/边界由 `owner` 的实现定义，内部可以使用 host 原语（例如 `std::memmove`/host `sqrt`），但这些原语不成为 guest 合同的一部分——**F 才是把 host 库的行为直接当合同**（§3.4）。

#### 3.3.1 入口/ABI

- 宿主入口使用固定宽度标量/guest handle：`g32`、`uint32_t`、`int32_t`、`int64_t`、`double`、`float`、`bool`、以及少量 POD 值结构（由 02 的签名决定）。
- **不使用 host 指针/引用/reference 作 guest 参数**；**guest 入口不使用 host `...`**（guest varargs 走 `CrtAbi::VaListPtr`/`VarargsGuest`）；**A7/A24 host-varargs 例外**的 10/11 host 入口可用 host C++ `...`，但每个 guest 4 字节槽只能作为 host `u32`（64-bit/double 两槽），host `va_list` 不写进 guest；见 §3.11/§3.12/§4.8。不使用 host 异常类型作返回/参数。
- 入口的 host 调用约定由 12 固定（`lift_rt`/`crt_rt` 命名空间、C++ 普通函数；无需 C ABI 除非 12 要求）。R 入口由 03 直接调用（Normal ABI）或由 03/09 的 helper 站点按 `CrtAbi` 调用（ST0/转换），两条路径都**不经过 guest 栈/guest 返回地址**。
- R 入口必须**无 host 静态可变状态**（guest 多线程/重入）；如必须缓存，使用只读常量或调用栈上的 host 状态。`CrtEntry` 的 `needs_guest_ptd`/`needs_guest_heap` 必须为 false；需要 guest PTD/heap/errno/locale 的语义走 **T**（在这些数据被 guest 代码读写的路径上）。
- R 入口的宿主异常（`std::bad_alloc`、host 库异常）**不得**变成 guest 异常；应在入口内捕获并转 host fatal/返回错误（由 10/12/07 的统一 host fatal 合同处理）。R 入口不得抛 guest 异常族（除 06 的 `__CxxThrowException` R 入口本身）。
- R 入口不得调用 guest 代码（除 06/08 的 EH/RTTI owner 按接口显式调用 guest copy ctor/dtor/comparator 之外；例如 `_CallCopyCtor` 的 R(06) 会按 guest 元数据调用 guest 函数；这是 owner 设计的一部分）。11 的 R（内存 kernel）不调用 guest。

#### 3.3.2 guest 内存/对象

- guest 内存只通过 04 的 canonical 访存/批量 helper 访问（`mem::rd*/wr*`/`mem::copy`/`mem::move`/`mem::fill` 等）；R 不直接对 `arena_base + ea` 做裸宿主解引用（04 的句柄/4G/提交/fault 边界是唯一入口）。
- R 的 guest out 参数（如 `_modf`/`_frexp`）是 `g32`；R 写 guest 内存时用 04 的 helper；不能先转换成 host 指针再写。
- R 不缓存 guest 指针跨调用；不把 guest 对象放进 host 容器；不把 host 指针写进 guest 对象/PTD/异常记录。
- 返回 guest handle 的 R（例如未来的 allocator-like 替换）必须返回 04 的 guest handle；当前 11 的 R 只返回数值/`g32`（如 `_memcpy` 返回 dst）。**不替换 allocator**（见 §3.2.1）。
- 批量/SSE2/DF：R 的 `_memcpy` 用 `mem::copy`（**不重叠**；重叠是 UB/默认 copy；**不**用 move 冒充，A26）、`_memmove` 用 `mem::move`（可重叠）、`_memset` 用 `mem::fill`；都返回 dst；不保留 guest SSE2/DF/`std` 指令路径。`_memcpy_0` 同 `_memcpy`。旧 AOT 的 `_memcpy` memmove 语义是旧实现，不是新合同（`aot-intrinsics` 只作素材）。
- 访存 fault：R kernel 的非法/未提交页由 04 的 helper 产生 guest fault/边界（07 终止/桥）；R 不把 host `SIGSEGV` 当 guest 结果。与旧 AOT `_memcpy` 的“直接交给 host memmove，异常页让宿主 fault（2026-12-09 裁决）”不同——**新方案下 04/07 的 fault 合同才是合同**（旧裁决只是旧实现的偏差，不作为前提）。
- 对齐/边界：`_memcpy`/`_memset` 不要求 guest 对齐到 SSE；R 必须支持任意 arena 偏移；页边界/4G 边界由 04 处理；Full 默认用 04 checked（A19），Stage 0 按 04 Mode/trap。

#### 3.3.3 guest 堆 / errno / per-thread

- R **不得**分配/释放 guest 堆（`needs_guest_heap=false`）；如未来需要（例如 printf R 的临时缓冲），只能通过 04 的显式接口并写进错误/结果路径，且要重新论证；默认不需要（format 直接写 guest 输出缓冲）。
- R **不得**读/写 guest PTD（`needs_guest_ptd=false`）。因此：
  - `_malloc`/`_free`/`operator new`/`_calloc_crt` 不 R（要写 errno/new_handler/PTD/guest 异常）；
  - `_sprintf_s` 的 R 备选若需要 errno/`_invalid_parameter` 的 guest 语义，必须把那些路径变成**显式错误返回/终止**或另开 T；不能在 R 里偷偷读 PTD；
  - `_set_se_translator`/`_set_new_handler` 不 R（除非 owner 07/10 的 host-state 方案；见 §3.9）。
- R 不读 host `errno`/host locale/`GetLastError` 作为 guest 结果；F 的 host `errno` 也不能自动映射（§3.4）。
- R 的 per-thread 状态：没有。多线程安全性由“无共享可变状态/只用调用栈”保证；guest 线程并行调用 R 时必须安全。

#### 3.3.4 具体 R 家族

| R 家族 | owner | 入口合同 | 关键边界 |
|---|---|---|---|
| **内存 kernel** | 11（04 提供 `mem::copy/move/fill`） | `g32 crt_memcpy(g32 dst, g32 src, u32 n)`（→`mem::copy`）；`g32 crt_memmove(...)`（→`mem::move`）；`g32 crt_memset(g32 dst, u8 v, u32 n)`（→`mem::fill`）；返回 dst | 见 §3.3.2；`_memcpy` 重叠默认 copy/UB（A26）；`_memmove` 用 move；0 长度返回 dst；不读 PTD；不 host 指针 |
| **数学入口** | 09（11 登记） | `double crt_sqrt(double)` 等；`double crt_modf(double, g32 out)`；`double crt_frexp(double, g32 out_exp)`；`double crt_ldexp(double, int32)` | 见 §3.7；无 per-thread CW；不设 guest errno/不触发 `_matherr`/signal（M1 偏差）；host 双精度 |
| **转换** | 09（11 登记） | `int32_t crt_ftol_i32(double)`；`int64_t crt_ftol_i64(double)` | 向零；NaN/越界按 09 策略（不得 host `(int)` UB）；`int64_t` 由 02 降到 EDX:EAX |
| **EH 运行时** | **06（owner）** | `[[noreturn]] void crt_cxx_throw(g32 obj, g32 ti)`；`FindHandler`/`CallCatchBlock` 等由 06 的 host 入口承接（接口见 06 §4.3）；`_CallSETranslator`/FindHandlerForForeignException 为 R(06)（07 提供 guest_dispatch_search/record） | 抓 guest 对象句柄/ThrowInfo/类型数据；不会把 host 异常对象写进 guest；`terminate` 等 host 终止由 06；见 §3.10 |
| **RTTI/exception_ptr** | 08（11 登记） | 08 的 `td_name`/`td_equal`/`__RTtypeid` 等（若选 R）；exception_ptr 对象模型由 08 | 只用 guest TypeDescriptor/CTA/对象；不用 host RTTI；见 §3.6 |
| **fenv/错误** | 09（11 登记） | `crt_setdefaultprecision()`/`crt_clear_fp_status()` 等；M1 no-op/模型；`__except1/2` 不生成 | 不保留 per-thread CW/status；错误路径不生成/终止 |

#### 3.3.5 R 与 06/08 的“guest 位数据”接口

- 06/08 的 R 入口需要读 guest ThrowInfo/CatchableType/TypeDescriptor/异常对象；这些是 guest 内存数据（`g32`），通过 04 访存读取；**不得**在 host 侧缓存为 host 结构而失去 guest 语义；读到的名字/偏移字段按 guest 布局（`rtti-exception` §1.5/§1.7）。
- 06/08 的 R 入口可以调用 guest 代码（copy ctor/dtor、type match 的 guest 函数），必须用 02 的函数表/正常 guest 调用 ABI；异常对象 copy/dtor 的 guest 函数仍是 T。
- 08 的 exception_ptr 对象（0x54 字节）在 guest 堆；08 的 R 只能通过 guest handle/对象读写；不把 host `std::exception_ptr` 存进 guest 内存。

### 3.4 F 转发的合同（host libm/libc/libc++）

**允许的 F 范围（建议，待 09）**：仅有 **ISO C 标准数值语义**的数学入口（`sqrt/sin/cos/log/atan/exp/pow/fmod/ceil/floor/modf/ldexp/frexp/fabs` 等），且只接收/返回标量（`double`/`float`/整数）或 `g32` out 指针（通过 04 写）；**不允许** F 到 host：
- `printf`/`sprintf`/`sscanf`/locale/ctype/字符串 `_s`/`qsort`/`malloc`/`free`/locale/time/文件/stdio；
- 任何 guest 对象/容器/异常/`type_info`/RTTI；
- 任何需要 guest errno/PTD/FLS/TLS/`GetLastError` 的接口。

**F 的 host 差异清单（必须写进 09/12/偏差登记）**：

| 面 | win x64 MSVC CRT | macOS arm64 libc/libm | 影响/处理 |
|---|---|---|---|
| 数值最后一位/NaN payload/sign、`-0` | MSVC CRT 的实现/表 | Apple libm | F 下 guest-visible 值可因平台不同；若要求跨 host 一致 → **用 R 的单一实现**（不是 F）；若 F，两端都要登记/测试 |
| `errno` | MSVC `_matherr`/errno 机制 | host errno/`math_errhandling` | F 的 host errno **不是** guest errno；必须屏蔽/恢复；guest errno 的数学错误语义在 M1 默认丢弃/登记（§3.7） |
| FP 异常标志/signal | 默认 CW mask 全 1；x87/SSE 状态 | host fenv/`FE_*` | F 不产生 guest CW/status；host fenv 不是 guest 语义；不依赖 host `fesetround` |
| `long double` | 8 字节（同 double） | 8 字节（同 double） | 不能用 host `long double` 表示 guest 80-bit；F 的 `long double` 变体不要暴露给 guest；M1 只按 double |
| `fma`/收缩 | MSVC `/fp:precise` 需检查生成汇编；不得 fast-math | Apple clang 17 arm64 默认 `fmadd`/`fmsub`（`fp-rounding` §3.4 实测） | 全工程编译合同：`-ffp-contract=off`（clang/Apple）或 MSVC 等价 + 检查；禁 `-ffast-math`/`/fp:fast`；F/R/T 都受约束 |
| 舍入模式 | host `fesetround` 不可靠/可重排（`fp-rounding`） | 同 | M1 不按站点改 host RC；47 cast 由 09 的显式截断 helper；不把 host fenv 当 guest fenv |
| `NaN`/越界转换 | host cast UB/饱和/NaN→0 不同（macOS 实测；MSVC 不同） | 同 | 转换用 09 的 helper（R），不 naked host cast；NaN/越界按 09 策略 |
| FP 标志/异常位 | — | — | M1 不保留 per-thread CW/MXCSR/状态位；`fnstsw` 条件码由 09 的 double 比较/helper 提供（业务只用 AH 条件码） |

**F 的 ABI/环境**：F 入口只接受 host 标量；返回 host 标量；调用 host libm 时保持 host 默认 FP 环境；host libm 的 `errno` 在入口保存/恢复或忽略；不得让 host 异常传播到 guest；不得在 host 库回调中进入 guest（libm 无回调）。F 的符号/库由 12 链接；两端可分别选不同 libm，但 `route=F` 的条目必须显式列出平台差异。

**F vs R 的选择规则（建议）**：
- 若要求 **两端 guest-visible 数值一致**（D1 同等重要；D6 不要求逐位状态，但正常路径应尽量一致）：选 **R-single**（一个共同实现；可以是 vendored libm 或 11/09 的 double 实现），或把 F 的每个函数做跨端 bit 对比后只在该函数上无差异时 F。
- 若只是“能跑、误差可接受”：F 可用，但必须登记“跨 host/跨平台可能逐位不同”的显式偏差；不能隐式把它当同一。
- **数学入口的默认**：按 M1 采用 **R(09)**（内部可调 host 原语，但由 wrapper 定义边界）；若 09 选择 F，`CrtRoute` 的改动是表项/实现，不需要改 11 的识别/校验（除 `host_symbol`/ABI）。
- 09 已定 M1 主方案/M2 选项；11 的 `CrtEntry.route` 由 `MathEntry` 映射（F/R 按 `impl`），不写死；M2 的 T 选项保留。

#### 3.4.1 两端 host 环境 / CRT 差异（尽量统一 guest 行为）

| 维度 | win x64 宿主 | macOS arm64 宿主 | 11 的统一/隔离方式 |
|---|---|---|---|
| 宿主运行时 | MSVC CRT/vcruntime/UCRT（64 位） | libc/libm/libc++/libc++abi（64 位） | guest CRT/STL 是 **T 的 guest 代码**；宿主运行时只承担编译器 ABI/生成物运行时；不作为 guest 语义来源 |
| `long double` | 8 字节（同 double） | 8 字节（同 double） | 无 80-bit；M1 按 double；`_strgtold12_l`/80-bit helper 另定（09）；不假设 host `long double` = guest 80-bit |
| libm | MSVC CRT 数学实现 | Apple libm | F 的逐位/NaN/`errno`/`signal` 可不同；R-single 统一，或 F 逐函数登记；E2 |
| FMA 收缩 | MSVC `/fp:precise`（需检查生成汇编；不假设默认） | Apple clang 17 arm64 默认 `fmadd`/`fmsub`（`fp-rounding` §3.4） | 12 统一编译合同：`-ffp-contract=off`/MSVC 等价 + 汇编检查；禁 fast-math；F/R/T 均受影响 |
| `errno` | host `errno`（thread-local） | host `errno`（thread-local） | guest errno 在 guest PTD `+0x08`（T）；R/F 不读/不写 host errno 作为 guest；数学错误路径登记（M1） |
| locale / time | host locale / host `time_t`/`tm` | host locale / host time | guest locale/time 结构/表/PTD 是 T；**不 F** host locale/time；`_setlocale`/`_time` 等 T；CP932 由 10/11 的 codepage 服务；不用 host struct |
| fenv | x87 CW/MXCSR（guest 语义） vs host fenv | host fenv；`fesetround` 重排/不可靠 | M1 不保留 per-thread CW/MXCSR；不依赖 host `fesetround`；47/3 由 09/03 的 helper；0x027F/0 状态不 host |
| C++ EH / RTTI / exception_ptr | MSVC x64 `__CxxFrameHandler*`/`__RT*`/host `type_info`/host `exception_ptr` | Itanium/libc++abi `__cxa_*`/`__dynamic_cast`/host `type_info`/host `exception_ptr` | 06/08 的 host EH/RTTI 只作 host 实现；guest 类型匹配按 guest TypeDescriptor 名字；11 的 route 不依赖 host ABI；不 host `type_info`/异常对象 |
| 可变参数 ABI | win x64：寄存器保存区/va_list 指向保存区；浮点 varargs 在两处 | Apple arm64：变参在栈上；`va_list` 是 `char*`；`wchar_t` 4 字节 | guest `va_list` 是 32 位 guest 指针（T/`VarargsGuest`）；**host `va_list` 只用于 A7/A24 host-varargs 例外（10/11 host 侧）**，不交给 guest；guest T 用 02 `g32 arg_area`/`slot_count`；`wchar_t` guest 2 字节，不用 host `wchar_t` |
| Win32 API | 宿主有 Win32，但 guest 是 x86-32；64 位模块/句柄不兼容 | 无 Win32 | D2：所有 guest 可见 Win32 由 10 的 shim；11 的 T/route 不把宿主 Win32 当语义；平台差异只在 10/shim 内部 |
| 32 位 guest CRT 语义 | guest `size_t`/指针/`long` 4 字节；FILE/locale/`tm` 是 guest 布局 | 同左（宿主是 64 位） | T 保 guest 布局；R/F 只标量/guest handle；host 结构/容器/指针绝不进 guest；`std::wstring` 等 guest 2 字节 `wchar_t` |
| `IsProcessorFeaturePresent(10)` | 宿主会返回 1 | 宿主会返回 0 | 两端**同一值**（09 唯一定义/10 转发；推荐 1，与 M1 的 R/F 数学/`_memcpy`/`_memset` 配套，A14）；不读宿主 API 结果作为 guest 值 |
| `type_info::name()` | host 名称（MSVC 装饰名） | host 名称（mangled/demangled） | guest 镜像无 `name()`；不引入 host 名称；按 08 的 guest 名字/TypeDescriptor |

**两端 route 的统一**：
- `CrtRoute` 的 **T/R/F/S 选择是平台无关的**（同一 guest 镜像/同一合同）；平台差异只在 **R/F/S 的实现 substrate**（10 的 shim、09/11 的 host 库）和 **F 的已知库差异**。
- 不能一端 T、一端 R（除非在方案/偏差中显式登记，且 guest 可见行为差异被接受）；若某函数在 arm64 上不能 T（如 guest SSE2 代码依赖），则两端都应对它选 R（或两端都 abort），不能靠“mac 上换个实现”。
- T 的 guest 代码在两端都编译为同一 guest 语义；若某 T 代码需要 09 的平台无关 helper（SSE2/MMX），由 09/03 提供，不在 11 的 route 里分平台。
- F 的 host libm 差异是显式的“已登记偏差”；若要求严格一致，选 R-single（同一实现/库），而不是在两个 host 上各 F 一个。
- `wsprintfA`/`Fls*`/`Tls*`/`Heap*`/`EncodePointer`/`IsProcessorFeaturePresent` 等 S 的 guest 合同两端一致；实现由 10 在两端各自做（D2）。

### 3.5 S 与 Win32 边界（`wsprintfA` 等）

**判定**：`S` 只由 **PE 导入表**决定（目标为导入；`02` 的 `CallSiteAbi`/导入目标是 IAT 目标）；不是“名字像 Win32”或“实现像字符串 helper”。

**`wsprintfA` 的归属（明确；A7/A24 host-varargs 例外）**：
- **route = S，owner = 10**。它是 user32 导入（IAT）；**host C++ 变参入口**（`int wsprintfA(char*, const char*, ...)` 形态），不是 guest-varargs 入口。**68 个可见点（61 direct + 7 IAT）**，均为静态 direct/IAT，可按 **T1** 直接调用。
- **host-values 规则**：生成调用点把每个 guest **4 字节栈槽**作为 host **`u32`** vararg 传入（64-bit/double 占**两槽**）；10 的 shim 用 **host `va_list`** 读 `u32` 槽，再按格式串重建 64-bit/double/字符；**不走 guest `g32 arg_area`/guest `va_list`**。函数表标 **`host-varargs`**，不能套固定 `InvokerFn`；`wsprintfA` 的 68 点无 T4。
- 它的 guest 可见合同是 **Win32 API 合同 + 11 FormatService**：格式串/`%` 方言/`%C`/`%S`/`%n`/`%I64` 等；返回写出的字符数；**Win32 文档上限 1024 字符**（旧 shim 的 4096 护栏不是合同）；CP932 编码；`wsprintfA` 不是 `_sprintf_s`，没有 `_sprintf_s` 的 size/invalid-parameter 语义。
- **route 是 S，不因为它是“字符串 helper”改成 T/R**。格式化的**内核是 11 的 `FormatService`（强制，A24）**；**API 表面/参数读取（host `va_list`）/返回值/last-error/边界由 10 定义**；10 的 wrapper 只做 API 校验/写入/NUL/返回；`FormatService` 必须接收 10 的 **host 槽读取器/`va_list`**（每槽 `u32`；64-bit/double 两槽），不要求 guest `arg_area`。
- **不要**把 `wsprintfA` 的实现放到 11 的 T 路由里；也不要把 10 的 `wsprintfA` 转成 host `swprintf/snprintf` 当格式化实现（host `%`/locale/编码不同）；这里允许的是 A7 的 **host-varargs ABI 例外**，不是拿 host formatter 当语义。

**`_sprintf_s` / `_printf` vs `wsprintfA`**：
- `_sprintf_s`/`_printf` 是 **in-image guest CRT**（不是导入）；当前 11 为 **T 主/R 备、非 F**；签名 `(char*, size_t, const char*, ...)` / `(const char*, ...)`；有 size 参数/无效参数处理/返回 -1 等 MSVC secure CRT 语义。**路线 T vs R/F 是未决决策**（§8.2）；11 不擅自改。
  - **T（当前主）**：guest C++ varargs，走 02/03 的 guest `g32 arg_area`/`va_list`；不调用 `FormatService`。
  - **若改 R/F（未决）**：按 A7/A24 的 host-varargs 例外，host C++ 变参入口；每个 guest 4 字节槽作为 host `u32`；64-bit/double 两槽；`FormatService` 接收 host 槽读取器/`va_list`；不再强制 guest `arg_area`。
- `_vsprintf_s` 等显式 `g32 va_list` 入口**保持 guest `va_list`**（不是 host-varargs）；`_vsprintf_s` 若选 R 仍按 guest `va_list` 读法。
- `wsprintfA` 必须调用 11 的 **`FormatService`**（A24）；`_sprintf_s`/`_printf` 的 T 路线不调用，R/F 才可能复用同一 `FormatService` 内核（host-varargs）；路由/API 语义不同：`wsprintfA` = S（10）；`_sprintf_s`/`_printf` = T（或 R/F，未决）。
- 旧 `kernel32_string.cpp` 的 `wsprintfA` 实现是**复用素材**：CP932/`%` 方言/旧 4096 护栏/旧 `Conv::Varargs` 的 guest 参数读取；新方案 10 必须调用 11 `FormatService`（A24），只保留 API wrapper/写入/NUL/返回；**old 4096 不是合同；host `va_list` 读 `u32` 槽是新例外，不继承旧 guest 栈读取**。

**其他 S 的归属**：`RaiseException`/`RtlUnwind` 的 API 表面是 S/10，语义是 07/06；`Fls*`/`Tls*` 是 S/10 + 05 服务；`Heap*` 是 S/10 + 04 guest 堆；`EncodePointer`/`DecodePointer` 是 S/10；`SetUnhandledExceptionFilter` 是 S/10 + 07 语义；`IsProcessorFeaturePresent` 是 S/10（**值 09 唯一定义/10 转发/01 消费**，A14）；`GetLastError` 是 S/10 + 05/10 per-thread state。11 的 T 代码只是这些 API 的调用者；11 不实现 shim 本体。

### 3.6 STL / RTTI / exception_ptr / 标准库可观察行为

#### 3.6.1 归属与默认

- **guest STL（`std::string`、`std::vector`、`std::exception`、`type_info`、`exception_ptr` 等）是 guest 的静态链接代码/数据**（无 `MSVCP*` 导入）；默认 **T**。
- 任何 guest 容器/字符串/异常对象**只能作为 guest 对象（`g32` handle + guest 内存布局）存在**；host 不得用 `std::string`/`std::vector`/`std::exception`/`std::exception_ptr` 承载它们；不得在 R 的返回/参数中传递 host 容器。
- R 的 `owner=08` 的 RTTI/exception_ptr 实现也只能操作 guest 类型数据/对象（§3.3.5）。
- **STL 的分配**走 guest `operator new`/`_malloc`（T，§3.2.1）→ 04 guest 堆；不使用 host allocator。
- **STL 的异常**：`std::bad_alloc`/`length_error`/`out_of_range` 由 guest 代码构造并调用 `__CxxThrowException`（R(06)）；Stage 0 → 06 终止；完整集 → 06 host throw/匹配；不替换成 host 异常。`type_info`/`bad_cast`/`bad_typeid` 同上（`___RTDynamicCast` 失败 throw）。
- **STL 的析构/清理**是正常指令流里的显式调用（`cost-eh` §9.1.1：对 1609 个 action/handler 地址直接 `E8/E9` 命中 0）；T 保留；不因为 06 丢弃异常元数据而删正常析构。
- **STL 的 `type_info::name()`**：镜像内无符号/无调用（`rtti-exception` §1.6）；不为它引入 host `name()`；若未来出现，按 08 的 guest 名字规则处理，不用 host 名称。
- **`exception::what()`**：guest 代码/guest 字面量（0x4E8782；返回 `this[+4]` 或 `"Unknown exception"` 0x52FDB0）；vtable 引用存在、直接调用 0，虚拟调用未完全排除；T 保留 guest 行为；不接 host `what()`。
- **errno/locale/time/stdio**：都是 guest CRT 的 per-thread/global 状态（PTD `+0x08/+0x0c`；locale `+0x68/+0x6c`）；T 保留；**不 F**（host errno/locale/time 不同）；`std::locale` 等 STL 代码 T。
- **`std::exception_ptr`/`current_exception`**：见 §3.2.2/§3.6.2；正常 MPG 不走 `current_exception`；启动对象模型无条件。
- **ATL/COM**：`CAtlException`、ATL 容器/字符串/message map 是 guest 静态代码/guest 对象 → 默认 T；COM 接口调用/vtable 由 02/10（shim/guest 对象），不是 11 的 route；`catch(CAtlException)` 是 guest 异常类型，匹配由 06/08；不引入 host COM/ATL/STL 对象；AGERC 的 CRT/EH（含其 `__except_handler4`）是另一个模块，按 01 的 AGERC 延后/独立 manifest，不能套用 AGE 的表（§2.6/§8.1 R21）。

#### 3.6.2 exception_ptr 的 11 路线

| 子路径 | 11 路线 | owner | 说明 |
|---|---|---|---|
| 启动 `_InitBadAllocException` → `_CopyException` → `__ExceptionPtr` 构造 → `_CallCopyCtor`；退出 atexit | **T（`StartupExceptionPtrRoute::Keep`，默认）**（或显式 Stub 的等价 stub） | 11/08 | 不读 PTD；成功不抛；0x54 **独立 guest 对象**/ThrowInfo/CTA；失败 throw → Stage 0 06 终止 / 完整 06 throw；见 `rtti-exception` §1.4；`cost-eh` §9.2；A23：06 不替它释放 |
| `__ExceptionPtrCreate/Destroy/Copy`/`shared_ptr` 管理 | **T** | 11/08 | 启动/普通对象模型；`_CopyException`/`_CallCopyCtor` 用 guest 数据 |
| `__ExceptionPtrCurrentException`/`_CurrentException`/`std::current_exception`/`_RethrowException`/rethrow 包装 | **R(08)**（当前范围可 `TerminateIfReached`） | 08 | 依赖 guest PTD `+0x88/+0x90` 当前异常；06 host EH 不自动写；正常 MPG 不进入（PPL 条件）；见 `rtti-exception` §1.5/§5.3–§5.4 |
| `__uncaught_exception` | **T**（需 06 经 11 accessor 同步 PTD `+0x90`）或 R(06) | 06 | 无直接业务调用；若 host EH 不维护 PTD，T 的结果会错；08 不直接读 PTD |
| `__CreateFrameInfo`/`__IsExceptionObjectToBeDestroyed`/`__FindAndUnlinkFrame` | **R(06)** | 06 | 异常对象链；host EH 接管；T 需要 PTD `+0x98` 同步 |
| `type_info::operator==`/`___TypeMatch` | `type_info::operator==` T（11；08 可 R）；`___TypeMatch` R(08)（08 helper） | 11（`operator==` body）/08（type_match） | `type_info::operator==`=`td_equal`（TD+9；仅异常规格/operator==）；`___TypeMatch`=08 `rtti::type_match`（TD+8+CT/HT/TI 位；A6）；不用 host `type_info` |

**与 06/08 的硬接口（A9/A32）**：若 06 的 host EH 保留 guest `std::current_exception` 的 T 路线，06 必须在 throw/catch/rethrow 边界**经 11 accessor**同步 PTD `+0x88/+0x8c/+0x90`（08 不直接写 PTD）；若改为 R(08)，则 06/08 提供 host 当前异常/重抛入口，11 只登记 route。**不能同时留 T 的 `_CurrentException` 和不维护 PTD 的 host EH**。当前范围（全 MPG、PPL 不支持）：`current_exception=Unsupported`（默认 gate）、R(08)+终止/不进入；G/H 时才经 06 `raise_cxx_from_record`（A32，默认 N 不提供）。

### 3.7 数学 / 转换 / fenv / FP helper 的 route 细节

> 本节只写 11 的**路由/接口**；09 已定 M1 主方案/M2 选项并给出 `MathEntry`（A31）。11 的 route 是 `MathEntry` 的投影：`recommended_route`/`impl`/`errno_policy` → 五值；若 09 的实现字段/签名与本表不同，以 09 为准，11 只改投影/表项，不另造语义。

#### 3.7.1 入口清单与计数（展开直接 call；`[已核]` 于 `fp-persistent` §1.4.1）

| 入口 | 调用 | 入口 | 调用 |
|---|---:|---|---:|
| `__CIsqrt` | 35 | `__CIsin` | 15 |
| `__CIcos` | 11 | `__CIlog` | 13 |
| `__CIatan` | 11 | `__CIexp` | 7 |
| `__CIpow` | 4 | `__CIfmod` | 1 |
| `_ceil` | 4 | `_floor` | 21 |
| `_modf` | 2 | `_ldexp` | 1 |
| `_frexp` | 1 | `_fabs` | 0（+4 collapsed，ConcRT） |
| `_sqrt` | 0（+3 collapsed） | `_exp` | 0（+1 collapsed） |
| `__ftol2_sse` | 386 | `__ftol2` | 5 |

合计标准数学入口约 **126**（`__CI*` 97 + `_ceil/_floor/_modf/_ldexp/_frexp` 29）；转换 helper 约 **391**（386+5）。`_fabs`/`_sqrt`/`_exp` 的 collapsed 调用在 ConcRT（条件路径，不在当前线程范围）。`[已核]`（`fp-persistent` §1.4.1；`summary.md` §1）。

#### 3.7.2 M1 默认（09 主方案；MathEntry 投影）

- 上述数学/转换入口在 M1 由 **09 `MathEntry`** 生成：`impl=HostLibm` → **F**（转发 host libm）；`impl=PortableShared`/`SelfConversion`/`ConstantFenv` → **R(09)**；`recommended_route=Translate` → **T**；`Abort/Unsupported` → **Abort**。**不翻译** `__CI*`/`_ceil`/`_floor`/`_modf`/`_ldexp`/`_frexp`/`__ftol2*` 的 guest 函数体（除 09 明确 `T` 的 M2/选项）；统一 double helper/共享实现，边界由 09/11 定义。
- 数学入口的调用点按 `CrtAbi` 降低：
  - `__CIsqrt(double)->double`（`St0ToSt0`）：调用点的 ST0 入/出 → host `double` 参数/返回；不保留 ST0/EFLAGS.ZF；`__checkTOS_withFB`/`start_0` 不生成（它们的 ZF 链在 helper 内部，不被业务依赖；`instruction-census` §1.5、`abi-signature` §1.7-B）。
  - `__CIsin/__CIcos/__CIlog/__CIatan/__CIexp/__CIpow/__CIfmod`：同；`__CIfmod` 两个 double。
  - `_ceil/floor/floor/fabs/ldexp`：`St0ToSt0`（`_ldexp(int)` 的 int 参数按 02）。
  - `_modf(double, g32 out)`/`_frexp(double, g32 out_exp)`：ST0 入 + guest out 指针（`g32`），返回值 ST0 → host `double`；R 用 04 写 out。
  - `__ftol2_sse(double)->i32`（`St0ToI32`）；`__ftol2(double)->i64`（`St0ToI64`，EDX:EAX）；不保留 `fistp`/nearest 初始取整/修正序列；in-range 向零；NaN/越界按 09（不得 host cast UB）。`__ftol2_sse_excpt` 0x4E82DC 是有函数体的 excpt 入口（`fnstcw`/掩码/分派），M1 整函数 **R(09)** 为同语义 int32 向零 helper（M17；不是“仅标签/不可达”）；`__ftol2_pentium4` 若 02/09 发现同族入口，按 09 `MathEntry` 处理。
- 47 cast 对/3 nearest 不改 route：它们在业务 `sub_*`/`sub_4E6B*` 里，默认 T；47 对由 09/03 的显式截断 helper lowering；3 nearest 由 09/03 保留 nearest（若其 T 路径被保留）；不把业务函数整函数 R。
- PC=64 窗口（`start_11`/`__trandisp1/2`/`__modf_default`/`__ceil_default`/`__floor_default`/`_ldexp`/`_frexp`/`_fabs`）随数学入口 R 消失；`__setdefaultprecision`/`__fpmath`/`__control87`/`__controlfp_s`/`__ctrlfp`/`__load_CW`/`__statfp`/`__clrfp`/`__set_statfp` 在 M1 为 R(09) 的 no-op/模型常量（`__cinit` T 调用 R 的 `__fpmath`）；`___set_fpsr_sse2` 在 M1 不调/不可达；`__fpmath` 的 `fnclex` 在 M1 无状态可清（no-op）。
- **fenv 没有公共 API**：`fenv.h`/`_control87`/`_controlfp`/`_fcontrolfp_s`/`_fpreset`/`_statusfp`/`_clearfp` 均无公共符号（`fp-persistent` §1.4.1）；不需要为 guest 实现公共 fenv API。仅保留内部 helper 的 R(09) 模型/no-op；M1 不保留 per-thread CW/MXCSR。
- **`IsProcessorFeaturePresent(10)`**：**09 唯一定义 `CpuFeature`/值（A14；推荐 1）**；10 的 shim 转发同一值、01 消费/记录；两端同值；`sub_4F110F`/`sub_4F1644` T 会把值写到 `[0x55F2E8]/[0x55F2E4]`；`__ftol2_sse` 的分支在 R 后不再影响 guest 路径，但全局仍保持正确。
- **`__except1/2`/`__XcptFilter`/数学错误**：M1 下数学入口 R/F 不执行 guest 数学错误路径；`__except1/2`/`__raise_exc_ex`/`__handle_exc`/`__87except`/`__startOneArgErrorHandling`/`__check_range_exit`/`cintrinexit` 为 **R(09)/不生成**，直接到达 → 07 的 `FaultRecord`/`guest_trap`/terminate；M2 才 T。**`__XcptFilter` 唯一 owner = 11 T(full) + 09 `FpExceptionMap` 码表 + 06 调用/消费**（不是 11 的数学入口、不是 07 的 record 替代）；Stage 0 filter 丢弃/终止；完整集按 06/07 的 SEH4 路线调用它。
- **guest errno/`_matherr`/signal/FP 异常位**：M1 数学成功路径不写 guest errno、不触发 `_matherr`/signal/FP 异常；这是登记偏差（`fp-persistent` §1.6.1 第 7 条；D9）。若需要 C 标准 `errno` 行为，09 可在 R wrapper 里用 guest `crt_errno`（但那要求 R 读 PTD；与 11-D9 冲突时改为显式写 guest errno 接口并重新论证）。默认不做。
- **`_strgtold12_l`（M17）**（0x4F5EF8；2 个调用）：写 12 字节 80 位 out + EAX；**M1 唯一 route = R(09) 整链**（`_strgtold12_l` + 两个 80→double 消费者 + 两个转换入口），语义 host `strtod`/`strtof`（locale/errno 按 09 登记）；**M1 不 T**（T 需软件 80 位/M3）；正常路径可达性 `[待核]`，不影响 R(09) route。
- **80-bit 内存操作数**（32 条/20 函数）全在 CRT 数学/NaN helper（`instruction-census` §1.6）；M1 的 R/F 数学入口不再生成其代码；`_strgtold12_l` 整链按 R(09)；若某个 T 的 CRT/业务函数仍引用 80-bit（或 `__cfltcvt` 的 80-bit/CW 形态），由 09/03 处理/登记，不能静默当 double。

#### 3.7.3 M2（09 选择保留 guest 数学/fenv 代码时）

- 数学入口/`__CI*`/fenv helper 改为 **T**；需要 per-thread x87 CW/status（至少）与 MXCSR（若保留 SSE2）；`__setdefaultprecision` 真正设 CW=0x027F；PC=64 窗口、`__trandisp`/`start_*`、`__ceil_default`/`__floor_default`/`__modf_default` 真实执行；`__except1/2`/`__XcptFilter` 等按 09/06/07 的 FP 异常桥；`___set_fpsr_sse2` 按 11/09 route（M2 T 带 AV/ILL filter）。
- 11 的表只需把对应条目的 `route` 从 R(09) 改 T（或删条目=默认 T），`CrtAbi`/调用点仍是 02/03/09 的 ABI；`__CIsqrt` 链的 ZF 需要 `FlagsOut`/03 的 flags 引用（`abi-signature` §1.7-B；D8 允许 helper 内部 EFLAGS 手动标识）；ST0 helper 的 A 类 ABI 由 02 的返回类处理（`abi-signature` §1.7-A）。
- M2 的增量成本（09 报告 15–35 人日）另计；11 不把 M2 当 Stage 0 前提；Stage 0 默认 M1。

#### 3.7.4 两端与 host

- 两端都用 **host double**；`long double` 8 字节，无 80-bit；不能用 host `long double` 表示 guest x87 扩展精度；M1 的“PC=53”由 host double 自然近似（PC=53 = binary64 significand，D9；PC=64 才是 x87 80-bit；`fp-persistent` §1.3/§1.6.2）。
- 数学 R/F 不依赖 host 的 `fesetround`/`fenv`；不依赖 host `errno`；不使用 host 异常；不依赖 host locale。
- 编译合同（12）：`-ffp-contract=off`（或 MSVC 等价并检查汇编）、禁 `-ffast-math`/`/fp:fast`、不用 host `long double`、不生成/不依赖 host FMA；`long double` 8、FMA、`fesetround` 重排的风险见 `fp-persistent` §1.4.2/`fp-rounding` §3.4。
- F 的跨 host 数值差异是显式偏差（§3.4）；若要求一致，用 R-single（`PortableShared`）。`IsProcessorFeaturePresent(10)` 由 09 唯一定义、两端同值。

### 3.8 启动 / 退出 / 启动异常对象

#### 3.8.1 启动（T 为主）

- `__tmainCRTStartup`、`__heap_init`、`__mtinit`、`__ioinit`、空 `_initterm` 循环、`__setargv`、`__setenvp`、`__cinit`、`__wincmdln`、`__initterm_e`、`_atexit`、`doexit`、`_exit`/`__exit`/`__cexit`/`__c_exit`：**T**；启动顺序/失败语义（`__amsg_exit`）/早停由 guest 代码保持（01 L1）。
- `__cinit` 的 `__fpmath` 调用：`__fpmath` = **R(09)**（M1 no-op/模型）；`__initp_misc_cfltcvt_tab`、`__cfltcvt_init` 走 T（格式化链）；`[0x55F2FC]` 条件间接调用（`startup-loading` §1.3.1 身份 `[待核]`）保持 guest T；若它不是已知 guest 函数，02 的函数表/11 的 helper 形状检查必须能处理（默认 T；未知 helper 形状 → abort，不静默）。
- C 初始化器 7 个、C++ 初始化器 16 个：**T**（它们构造 guest 全局对象/登记 atexit；对象布局是 guest）；不把宿主调用顺序复制进 loader。
- `__security_init_cookie` T（调 host shim 取时间/ID 等；写 guest cookie 全局）；`__security_check_cookie` T（1,144 个 epilogue）；`___report_gsfailure`/`__call_reportfault` T，失败→07 终止；不把 host canary 当 guest cookie（05/03 可另做 frame handle）。
- 启动 `__ExceptionPtr`：**T（`StartupExceptionPtrRoute::Keep`，默认；唯一来源为 08/11）**；`_InitBadAllocException`/`_CopyException`/`__ExceptionPtr`/`_CallCopyCtor`/atexit 0x51C423 保留；不读 PTD；成功不抛；失败 `bad_alloc` throw → Stage 0 06 终止/完整 06 throw；`ThrowInfo`/CTA/guest 对象保留（`rtti-exception` §1.4；`cost-eh` §9.2）。若选 `Stub`（XCU 0x51D560 + atexit 0x51C423 跳过），11 需把 `sub_51C2A9`/`_InitBadAllocException` 等标 `stage0=Stub` 并登记 guest 堆/错误路径差异/`_BadAllocException` 回退；无等价物则 `ExceptionPtrStubUnproven` 构建失败；不能无操作忽略。 **唯一来源**：`StartupExceptionPtrRoute{Keep,Stub}`（08/11，默认 Keep）写入 11 `CrtManifest.startup_exception_ptr`；06 的 `Stage0Disposition`、01 的 `has_init_bad_alloc_exception`、12 的构建标记都从它派生（A13）；11 不另设 A/B 独立枚举。
- `_set_se_translator`/`_set_new_handler`：T（§3.9）；主循环 0x4122CE/0x41389C 的安装/复位是 guest T；Stage 0 不消费 translator、也不调 translator。
- `__initp_misc_cfltcvt_tab`/`__cfltcvt`：T；`_sprintf_s` T 的依赖。
- `__cinit` 的 `__cinit(1)`（initFloatingPrecision）参数/`__fpmath` R(09)：M1 下无 x87 状态，`__setdefaultprecision` 的 PC=53 由 double 模型体现（D9）；见 §3.7。
- `__mtinit` 的 FLS 选路：见 §3.9；4 个 Fls* 的 GetProcAddress 是 10/01 的 S/环境责任；`__mtinit` T 继续执行。
- 命令/环境/编码：`GetCommandLineA`/`GetEnvironmentStringsA`/`GetStartupInfoW` 是 S（10）；字符串/argv/env 由 01 提供；`__setargv`/`__setenvp` T 调用；`__wincmdln` T；CP932/UTF-16 由 10/01；11 不另编码。

#### 3.8.2 正常退出与 atexit

- `doexit` T：atexit 链（`0x55F2F0/0x55F2F4`；每项 `DecodePointer`（S，10）→ 调 guest 回调 T）→ `0x51D58C..0x51D59C` 3 个前终止函数（`0x4EC889` ConcRT 条件包装、`0x51309D` console 收尾、`0x4EDF42` `___endstdio`）→ `0x51D5A0..` 空 → `ExitProcess`（S，10）；不重排/不删。
- `__cinit` 的 `_atexit(0x50449E)`（空循环）T；`sub_429390` 条件 `_atexit(0x51C2E0)` T（条件路径）；`[0x55F2FC]` 条件项 T/待核。
- 正常退出 `Command_Exit_Exception`：**不由 11 决定**。06 的 Stage 0 S0-6A（所有 throw 终止，正常退出在 0x4123C4 abort）或 S0-6B（特判/最小 host try）；11 的 `__CxxThrowException` 函数级 R(06) 覆盖所有 call 点；S0-6B 是 **06 的 `NormalExitSpecialOverride`**（11 的 `CrtCallOverride` 只引用它），不改变 `__CxxThrowException` 的函数级 route；06/03 实现并验证（`cost-eh` §9.2/§9.4；A12）。完整集由 06 的 host throw/catch 自然处理（不是 Stage 0 已实现）。
- 退出析构：atexit 回调、全局对象（C++ 初始化器 #8–#14 构造）T；`__ExceptionPtr` atexit 0x51C423 T（Keep）；`doexit` 的 SEH4 帧由 06；`ExitProcess` S（10）。
- 进程退出不跑 guest FLS/PTD 清理（05 §3.7.3；`__mtterm` 正常退出不调）；`_exit`/`ExitProcess` 的 S 语义由 10/05；11 的 T 代码只调用。

### 3.9 线程 / PTD / TLS / FLS / translator

#### 3.9.1 PTD 仍是 guest 对象（C4）

- PTD 0x214 字节，guest `__calloc_crt` 分配；主线程 `__mtinit`（T）+ `__initptd`（T）建；CRT 线程 `__beginthreadex`（T）建临时块；任意线程 `__getptd_noexit`（T）懒建；`_freefls`（T）释放；`__freeptd`（T）清 FLS/TLS 槽 + `_freefls`；`__mtterm`（T）只在 `__mtinit` 失败路径。
- 11 不把 PTD 搬到 host `thread_local`；不把 host 指针写进 PTD；**05 不分配/不写 PTD**（PTD 归 11/guest CRT，A9）；06/07 的 PTD 字段经 11 accessor 读写（§4.3/§4.4）；08 不直接读写 PTD。
- PTD 字段 owner/accessor：**PTD/字段 owner = 11/guest CRT**；11（`+0x00/+0x04/+0x08/+0x0c/+0x14/+0x54/+0x58/+0x5c` 等/`+0x68/+0x6c/+0x70/+0x78/+0x7c`）；11（accessor）/07（`+0x80`）；**06/07（`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`；08 不直接访问）**。host 侧通过 `crt::ptd` accessor（§4.3）读写；11 不在 host 中缓存。
- 字段布局的**权威表**在 §4.4；任何宿主 helper（07 的 translator、06 的异常状态、08 的 exception_ptr 间接）必须引用同一表/偏移常量或 11 accessor，不能各写一份魔数。

#### 3.9.2 two OS indices / FLS / TLS

- guest CRT 在运行时申请两个 OS 索引：0x55A234（getter 槽，`TlsAlloc` 0x4F0D86）与 0x55A230（PTD 槽，正常 `FlsAlloc(callback=0x4F0B48)`；若 4 个 Fls* 任一缺失则回退 `TlsAlloc`）（`tls-lifecycle` §1.1.3）。**11 不硬编码这两个索引/全局值**；它们是 guest 运行时全局，由 T 的 `__mtinit` 写入。
- **默认 `GuestEnvProfile.fls_exports=Present`**（A10）：10 catalog 导出并真实实现 4 个 `Fls*`；11 `__mtinit` 走 FLS、`_freefls` 释放 PTD；05 保存 callback（guest `0x4F0B48`）并在线程退出时执行；`Tls*`/`Fls*` 每线程值独立，不共享。**`AbsentXp` 是显式 profile 变体**（不是默认）：guest `__mtinit` 走 TLS fallback、`_freefls` 不执行、PTD 释放差异；11/05/12 必须登记/验证矩阵；10 不得把两者当同一默认（A10/H11）。
- **FLS callback**：`_freefls`（0x4F0B48）是 guest T，stdcall 1 参（value=PTD EA），`ret 4`；05 在线程退出、ctx/arena 栈仍有效时调用；回调内可调 guest 代码/guest 堆；异常→线程退出边界终止；`FlsFree` 不自动跑回调；进程退出不跑 guest FLS（05 定）。11 的 `_freefls` T 保留释放 `[+0x24..+0x48]` 堆成员、locale 资源、`_free(ptd)` 的语义（`tls-lifecycle` §1.2.1/§1.2.2）；不把 host `thread_local` 析构当 FLS 回调。
- **线程创建**：DSound feeder（0x4B5FE4/start 0x4B5AA0）与 WinMM `timeSetEvent`（0x4CFB61/fptc 0x4D5E40）是 raw；创建时无 PTD；若运行期调 CRT 需要 PTD → `__getptd_noexit` T 懒分配（guest 堆/当前线程 FLS 槽）；`__getptd` 分配失败按 guest fatal；05 线程 ctx/TLS 服务。MF/`__beginthreadex` 不在当前范围（05 C 档门控）；但 `__beginthreadex`/`_threadstartex`/`__callthreadstartex`/`_endthreadex` 仍 T（若触发）。
- **`_threadstartex` 不复制 `+0x80`**（`tls-lifecycle` §1.2.3/§1.3.1；`seh-bridge` §1.3）：新线程 translator 默认 NULL；主线程安装不影响 worker；这是目标语义，不是 11 的特例。`_threadstartex` 只复制 `+0x54/+0x58/+0x04`；T 保留。
- **`_set_se_translator`**：T（A；**07 已选 A**）写 guest PTD 0x80；返回旧值；0x4122CE/0x41389C 是 guest T；07 的 `get_translator/set_translator` 经 11 PTD accessor 读/写同一位置；Stage 0 只写不消费；worker 无 translator。仅当 11 主动改 B（host TLS 槽）时 `_set_se_translator` 改 R(07)，接口仍是 `get/set_translator`（07 §3.7.1/FB-D4）；11 的 PTD 字段表把 `+0x80` owner 标为 11（accessor）/07。
- **`GetLastError`/`SetLastError`**：per-thread（05/10）；不是旧 AOT 的 per-Machine `cpu.shim.last_error`；11 的 T 代码只调用 S；`__getptd_noexit` 的恢复 last-error 行为由 guest T 保留；无 host `GetLastError`。
- **`_mtinit`/FLS 失败**：`__mtinit` 失败 → `__amsg_exit(0x10)`（T/guest 路径）；`__mtterm` T；`Fls*` 失败返回/`TlsAlloc` 失败按 10 的 Win32 契约；索引耗尽 → 10 的 last_error；不是 11 的 route。
- **跨线程异常**：C++ 异常/translator 只在本线程；11 的 `__CxxThrowException` R(06) 不把异常传播到别的线程；`exception_ptr` 跨线程是 08 的 guest 对象（0x54）语义；11 不序列化/不迁移。

### 3.10 EH / SEH4 的替换路线（与 06 的 T/R/A）

> **边界**：**06 拥有 EH runtime 实现/C++ EH/SEH4 语义（A21）**；07 拥有 fault/translator/`guest_dispatch_search`；08 拥有 RTTI/exception_ptr 对象模型与 `type_match` helper。11 只决定“这些 guest CRT 函数是否 T/R/不生成”，并把 owner 写进表；`__CxxThrowException` = R(06)。

#### 3.10.1 `__CxxThrowException`（函数级 R(06)）

- **函数本体替换，不是逐 call 点**：目标 EA 0x4E8A6E 在 manifest 中 `route=R`、`owner=06`、`abi=Normal`、`address_taken_ok=true`（若 02 的函数表/取址需要；无取址也要保留正确 cdecl 签名）；374 个直接 call（288 visible + 86 hidden：85 collapsed FUNCTION + 1 CHUNK；330 typed + 44 rethrow；4 dual-use）自动覆盖；间接调用经 02 的函数表到 06 入口。
- **Stage 0**：R(06) 的入口是 06 的 `stage0::terminate`（记录 obj/TI/EA/线程/模式；不类型匹配/不 copy/不展开）；`__CxxThrowException` 的 guest body（含 0x4E8AB0 对 `RaiseException` 的调用）**不生成**。
- **完整集**：R(06) 的入口是 06 的 host throw（`eh::throw_cxx(obj, ti)`）；由 06 的 host unwinder/handler 处理；不生成 guest `___CxxFrameHandler3`/`FindHandler`/`CallCatchBlock` 等。
- **正常退出**：06 的 S0-6A 让 0x4123C4 进 terminate；S0-6B 用 **06 的 `NormalExitSpecialOverride`**（`call_ea=0x4123C4`/owner/handler/Stage0 disposition）使这一个 call 点走正常退出（跳 catch/最小 host try）；11 的 `CrtCallOverride` 只**引用**它（不另造 stage0/reason 字段），**其余** 373 个 call 点仍走 R(06) 的 Stage 0 终止桩；完整集不需要这个 override（host throw/catch 自然处理）。06/03 必须验证中间清理（`[ebp+var_75C]` 等）与 `0x41389A` 的 `_set_se_translator(0)`/`_set_new_handler(0)`、`_WinMain` 清理段。
- **地址取用/数据引用**：若 02 发现 `__CxxThrowException` 的取址/数据引用，manifest 的 `address_taken_ok` 需为 true，函数表映射到 06 入口（Normal cdecl）；若不能映射 → 构建期失败（`crt_address_taken_unsupported`）。374 个直接 call 不依赖取址。

#### 3.10.2 其余 EH 运行时（R(06)（EH runtime owner）；07/08 提供 helper；不生成 guest 版本）

- `___CxxFrameHandler3`（0x4E7094）/544 个 handler stub：R(06)；stub 是 `mov eax, FuncInfo; jmp`，不是独立函数入口；06 的 FuncInfo 解析取代；11 不在 manifest 为每个 stub 建 T；若 02 把 stub 列入函数表 → 需 06/02 排除或标 `not_entry`（06 §4.6 已列）。
- `FindHandler`/`FindHandlerForForeignException`/`CallCatchBlock`/`___FrameUnwindToState`/`___BuildCatchObject*`/`___DestructExceptionObject`/`_CallSETranslator`/`ExFilterRethrow`/`CallUnexpected`：**R(06)**（06 EH runtime owner）；`_CallSETranslator`/foreign 搜索引用 07 的 `GuestExceptionView`/`guest_dispatch_search`；`___TypeMatch` 是**独立 R(08)**（08 `type_match`），不在 06 的 runtime 里再实现；`___DestructExceptionObject` 的 host 生命周期由 06（A22）。
- SEH4 handler `0x4F1290` / `_EH4_CallFilterFunc`/`_EH4_TransferToHandler`/`_EH4_GlobalUnwind2`/`_EH4_LocalUnwind`：R(06)/不生成；不是死代码，但 06 的 host SEH4 取代；不翻译 `0x4F1290` 的 guest 实现。
- `__IsNonwritableInCurrentImage` 0x505240（inline SEH4）：R(06)（唯一调用者 `0x4F1290`）；06 若需要，做 host 检查。Stage 0 忽略 inline frame（`cost-eh` §9.1.2）。
- `terminate`/`_inconsistency`：默认 **R(06)**（终止语义由 06/07 统一；`terminate_handler` PTD `+0x78` 经 11 PTD accessor 只读提供；是否保留 guest T terminate 由 06 定，owner 始终 06）。
- `__CxxUnhandledExceptionFilter`：T（07/10 的 UEF 回调；不生成 guest EH runtime）；Stage 0 不调用 guest UEF（终止由 07），完整集 07/10 可调；T 的 `__CxxUnhandledExceptionFilter` 内可能调 `terminate` R(06)。
- `__XcptFilter`：**T（完整集；owner 11）**；M1 下 FP 异常仍只在修改 CW/显式 RaiseException 时；Stage 0 filter 语义终止、不生成；09 给 `FpExceptionMap`，06 在 filter 路径调用/消费（A17）；07 只给 record。
- `__except1/2`/`__raise_exc_ex` 等：§3.7；M1 不生成；M2 T + 07 FP 异常。
- `__ArrayUnwind`/eh vector iterator：**T**（正常 cleanup/异常 cleanup 都可能用；不能删；06 的 host EH 若取代异常 side，正常调用仍 T）。
- `__security_*`：T（§3.8）；`__security`/GS 不是 EH。
- `__uncaught_exception`/`__CreateFrameInfo`/`__FindAndUnlinkFrame`：见 §3.6.2（PTD 依赖；当前范围按 R/终止或 T 需 06 同步）。

#### 3.10.3 SEH4 owner 的 T/R/A

- 39 个 SEH4 帧的 owner 全是 CRT/STL/ConcRT（38 `__SEH_prolog4` + 1 inline；`seh-bridge` §1.9.1）；**没有业务 `sub_*` 自有帧**。
- **默认 route = T**（11-D8）：owner 的正常帧/prologue/epilogue/正常 cleanup 由 03/06（Stage 0）或 06（完整集）处理；filter/scope/handler 的语义由 06；不因为“有多余 SEH4”把 `_setlocale`/`_printf`/`_fflush` 整函数替换。
- **Stage 0**：保留 owner 的正常帧/清理；丢弃 `fs:0` 注册/scope/filter/`0x4F1290` 关联；`0x4F1290` 的 `0xE06D7363` 清理钩子属于异常路径（不执行）；27/38 帧函数内的 33 个直接 cleanup call 不能删（`cost-eh` §9.1.2；`seh-bridge` §1.9.7）；`___tmainCRTStartup` 的 SEH4 帧继续包住 `_WinMain` 的正常帧（filter 丢弃）。
- **完整集**：06 走 T 路线时处理 SEH4 帧（host SEH4 等价、filter 调用、cleanup）；`0x4F1290`/`_EH4_*` 不生成；06 的 `Seh4FramePlan` per-owner 标 T；若 06/用户将来对某个 owner 选 R（替换整个函数），11 必须重写 `CrtEntry` 并要求替换实现承接正常/异常/cleanup 行为；**当前设计不主动选 R**（整套替换成本 30–70 人日，`cost-eh` §0/§2(c)）。
- **`__XcptFilter`/AV filter/FP filter**：`__XcptFilter` 是 **11 T(full)**（guest 映射正文），09 给 FP 码表，06 负责调用/消费（A17）；07 只给 `FaultRecord`/`GuestExceptionView`；AV/ILL filter（`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage`）由 06/07；Stage 0 到达 → 终止；完整集按 06/07 的 filter 优先级。11 不把 `__XcptFilter` 改 R。
- **M2 的 `___set_fpsr_sse2`**：T 时带 SEH4 AV/ILL filter；M1 不调用/不生成。

#### 3.10.4 不得静默的地方

- 不能只替换 `__CxxThrowException` 而留下会 T 的 `std::current_exception`/`__uncaught_exception`/`_CurrentException` 读 stale PTD（§3.6.2）。
- 不能替换 `___CxxFrameHandler3` 而不处理 `FindHandler`/`CallCatchBlock` 等 guest 调用/引用（若 02/03 仍生成它们）；manifest 必须逐项 R/不生成，或 06 的 region 识别排除。
- 不能把 `0x4F1290`/`_EH4_*` 当死代码删掉后还让 `__XcptFilter`/filter 代码 T 调用它们；06 必须给出 route/替代。
- 不能把 `__CxxThrowException` 的 normal-exit 特判做成“该函数整体 T/不 terminate”（S0-6B 是 call-site override，不是 route 改动）。
- 不能把 `terminate`/`_inconsistency` 的 guest 版本与 06 的 host 终止混用造成双终止/日志不一致；owner=06。

### 3.11 ABI / call-site / lowering 合同（与 02/03/09/12）

#### 3.11.1 `CrtAbi` 与宿主签名

| `CrtAbi` | 典型入口 | 宿主签名（建议） | 调用点 lowering | 校验 |
|---|---|---|---|---|
| `Normal` | `_memcpy`、`_set_se_translator`、`__CxxThrowException` | 02 的普通 ABI；例：`g32 crt_memcpy(g32,g32,u32)`；`[[noreturn]] void crt_cxx_throw(g32,g32)` | 普通 host call；参数/返回按 02 | 02 `GuestAbi`/`CallSiteAbi` 的参数/返回类一致 |
| `St0ToSt0` | `__CIsqrt`、`__CI*`、`_ceil`/`_floor`/`_modf`/`_ldexp`/`_frexp`/`_fabs` | `double (double)`；`_modf(double,g32)`；`_frexp(double,g32)`；`_ldexp(double,int32)` | 03/09 把 x87 栈值降成 `double` 实参/返回；不保留 ST0 | 调用点的 ST0 入/出与 02 的 ST0 返回类一致 |
| `St0ToI32` | `__ftol2_sse` | `int32_t (double)` | 同上；返回 `i32`，由 03 写回调用方期望的 EAX SSA | 调用点返回值使用（EAX）与 02 一致 |
| `St0ToI64` | `__ftol2` | `int64_t (double)` | 返回 `i64`；02 的 `I64Ret`/EDX:EAX 降到调用方 | 调用点需要 EDX:EAX；不能只取 EAX |
| `VaListPtr` | `_vsprintf_s`（若 R）、`_vsprintf_s` 的 T 输入 | `int32_t (g32 buf, u32 size, g32 fmt, g32 va_list)` | 02 从 guest 参数区取 4 个 `g32`；`va_list` 是 guest 内存指针；**保持 guest `va_list`** | 调用点第四参数确实是 guest `va_list`（`abi-signature` §1.1.7）；不改成 host-varargs |
| `VarargsGuest` | `_sprintf_s`/`_printf` 的 **T** 入口（当前主）；guest 自定义 varargs（6 个/252） | 02 canonical：`g32 arg_area`（+可选 `u32 slot_count`）；T 的 `va_start` 降 g32 arg_area | 02/03 把 `...` 实参物化成 `g32 arg_area`（32 位槽）、传块地址；不把 host `...` 暴露给 guest | 02 已冻结 `arg_area`/`va_list` 布局（§4.2.2）；03 必须 lower `va_start`/`va_arg` |
| `HostVarargs` | `wsprintfA`（S，10；68 点）；`_sprintf_s`/`_printf` 的 **R/F 候选（未决）** | host C++ `...`；10 shim / 11 R/F host 入口；每个 guest 4 字节槽作为 host `u32` vararg（64-bit/double 两槽）；host `va_list` 读 u32 后重建 | 生成调用点按 10/02/03 host-varargs 例外传 u32 槽；函数表标 **`host-varargs`**，不能套固定 `InvokerFn`；**不走 guest `arg_area`/guest `va_list`** | 02/03/12 标 host-varargs；`wsprintfA` 68 点 static T1、无 T4；`_sprintf_s`/`_printf` R/F 未决；A7/A24/A33 |
| `FlagsOut` | 默认不使用；M2 的 `__CIsqrt` 链若 T | 03 的 flags 值/注释（03 §3.5/§5.1） | 03 的 flags 引用/内联；`abi-signature` §1.7-B | 不得对业务函数使用；只在 helper 内部 |
| `Win32Shim` | IAT 导入 | 10 的 shim ABI（`ShimCall`/参数读取） | 10 | 导入表/10 catalog |

- **`CrtAbi` 只描述特殊值通道**；完整参数/返回签名由 02 的 `GuestAbi`/`HostTypeSpec`/`CrtEntry.host_signature` 决定（例如 `_modf` 的 ST0 + 额外 `g32` 不在 `St0ToSt0` 一项里表示）。12/02 必须以完整签名做链接/调用校验。**A7 host-varargs 例外**：`CrtAbi::HostVarargs` 是 host C++ `...` 形态，函数表标 host-varargs，不能套固定 `InvokerFn`；68 个 `wsprintfA` 点为静态 T1。
- **`Normal` R 入口** 是普通 host 函数；`__CxxThrowException` 的 `[[noreturn]]` 由 06 保证；`__CxxThrowException` 的 guest 调用约定是 cdecl 2 参（`obj`,`ti`），02 负责从 guest 调用点取参数。
- **R 入口不得使用 guest 的 `ret n`/栈清理**；host ABI 由调用方/编译器处理；02 的 `cleanup` 只对 T 的 guest 函数/函数表有意义。
- **`__ftol2` EDX:EAX**：R 返回 `int64_t`；02 的 `I64Ret` 把值拆到调用者期望的位置（EDX:EAX 或 SSA 值）；不得把 `int64_t` 当两个独立参数。
- **`__ftol2_sse`/`__ftol2` 的 UB**：in-range 向零；NaN/越界按 09；R 入口不得使用 host `(int)`/`(int64_t)` 的 UB 行为（macOS/win 行为不同；`fp-persistent` §1.4.2）。
- **EFLAGS 跨函数**：只允许 helper 内部（`abi-signature` §1.7-B；D8）；11 的 R 入口不返回 flags；`__CIsqrt` 链 R 后无 flags；若 M2 T，由 03 手动标注 flags/内联 helper，不进入业务函数 ABI；`FlagsOut` 只在 helper 内部。
- **ST0 helper 的取址**：`address_taken_ok=false`；报告确认 `__ftol2_sse`/`__ftol2`/`__CIsqrt`/`_memset`/`_free`/`_malloc` 等无 `offset` 取址（`prototype/system-lib/REPORT.md` §6）；但构建期仍需机械校验（`§2.4`）。

#### 3.11.2 调用点/降级的接口

- 03/02 需要拿到：`CrtEntry.route`、`owner`、`abi`、`host_symbol`、`host_signature`、`address_taken_ok`、`is_variadic`；以及 `CrtCallRequirement`（每个调用点的 ST0/EDX:EAX/varargs/返回值使用形状）。11 输出这些表；02/03 校验并生成。
- 对 ST0 helper 的调用点，03/09 必须已经把 x87 栈降为 SSA 值（M1）；不能从 11 的 R 入口“取 x87 栈”。`__CIsqrt` 的调用点若只有 `fstp` 消费返回，就按 `double` 返回；若调用点还依赖 flags（只有 M2/T 的情况），03 需要 flags 引用；11 的 R 路径不产生这种依赖。
- 对 `Normal` R（`_memcpy`/`_memset`），调用点就是普通 host call：参数数量/类型由 02 的 guest 调用约定（cdecl 3 参）与 `host_signature` 映射；返回值 dst 写回 EAX/SSA；不保留 EBX/ESI/EDI/EBP（host ABI 的 callee-saved 由编译器处理；guest 寄存器值由 02/03 的调用语义决定）。**注意**：旧 AOT `_memcpy` 内建保持 EBX/ESI/EDI/EBP 不变（guest cdecl）；新模型没有 guest 寄存器文件，R 的 host 函数不会破坏 02/03 的 SSA 值；调用点只需按 02 的 caller-saved/clobber 规则处理。
- 对 `S`：`wsprintfA` 的 68 点为 **host C++ 变参**（A7 例外）——生成调用点把 guest 4 字节槽作为 host `u32` vararg；10 用 host `va_list` 读 u32 后调用 `FormatService`；函数表 `host-varargs`，不能固定 `InvokerFn`。其余 S 的 API 参数由 02/10 按 `GuestAbi` 读取；11 不提供 shim 入口。
- **A33/T4**：11 的 `CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 不是 T4 批准；`wsprintfA` 68 点静态 T1；`_sprintf_s`/`_printf` 若选 R/F 且存在非静态/未知 ABI 站点，按 02/03/12 批准清单走 T3/T5 或经批准的 T4，禁止 T2/T3 自动降级 T4。

#### 3.11.3 与 02 canonical 的正式映射（A31；02 §4.2.2）

> 02 是 ABI 术语 canonical owner；11 的 `CrtAbi`/`CrtCallRequirement`/`CrtEntry` 是**投影/别名**，不是第二份 ABI 真源。11 的 route/owner/stage0 仍归 11；03 消费 `CrtManifest`，12 校验。

| 11 术语 | 映射到 02 | 说明 |
|---|---|---|
| `CrtAbi`（`Normal`/`St0ToSt0`/`St0ToI32`/`St0ToI64`/`VaListPtr`/`VarargsGuest`/**`HostVarargs`**/`FlagsOut`/`Win32Shim`） | `GuestAbi`/`AbiId`（+ `HelperAnnotation`；HostVarargs 用 02/03/12 的 **host-varargs 例外**）；S 用 10 的 shim `GuestAbi` + 02 合成值 | `Normal`=普通 `GuestAbi`；`St0To*`=`GuestAbi` 返回 F64/ST0 或 I32/I64 + `HelperAnnotation.st0_in`；`VaListPtr`=`AbiClass::VaListPtr`（`g32`）；`VarargsGuest`=`GuestAbi.varargs=true` + `g32 arg_area`（+可选 `u32 slot_count`）；**`HostVarargs`**=host C++ `...` / 每个 guest 4 字节槽作为 host `u32`（64-bit/double 两槽）/ 函数表 host-varargs、不能固定 `InvokerFn`；`FlagsOut`=**不是业务 ABI**，只 `HelperAnnotation.flags_contract`；`Win32Shim`=10 shim/02 合成 `guest_fn32` |
| `CrtEntry.abi` | `CrtEntryView.abi` 投影 | 11 保存 `CrtAbi` + `abi_id`；02 提供 `FunctionEntry`/`GuestAbi`/`HostTypeSpec` |
| `CrtEntry.host_symbol` | `FunctionEntry.host_symbol` | R/F/S 宿主入口；T 为空 |
| `CrtEntry.host_signature` | `HostTypeSpec` | 完整 host 签名（标量/`g32`/`arg_area`/out_slot/`va_list`）；由 `GuestAbi` 派生；12/02 校验 |
| `CrtEntry.address_taken_ok` | 02 表/入口的 `callable`/`address_taken`/flags 视图 | 非 Normal ABI 的 ST0 helper 不得取址 |
| `CrtEntry.is_variadic` | `GuestAbi.varargs` / host-varargs 表标记 | guest varargs 与 `g32 arg_area` 联动；`CrtAbi::HostVarargs` 时与 host-varargs 表标记联动（不是 guest `arg_area`） |
| `CrtCallRequirement` | `CallSiteAbi`/`CallShape` + `HelperAnnotation` | `require_st0_input`=`st0_in`；`require_eax_result`/`require_edx_eax_result`=`return_consumed`；`require_va_list`=`g32 guest va_list`；`require_guest_arg_block`=`varargs/arg_area`（**HostVarargs 时为 false**，由 02/03 host-varargs 例外处理）；`forbid_flags_use`=`flags_contract`；`expected_arg_bytes`=`provided_stack_bytes` |
| `CrtManifest` | 11 的 route 表（**03 消费**；02 只提供入口/ABI 视图） | 02 不生成第二份 manifest；12 校验；T/R/F/S/Abort 与 `CrtEntry` 对齐 |
| `CrtCallOverride` | 06 的 `NormalExitSpecialOverride` | 11 只引用；03 消费生成该 call 点分支；12 验证；01 接缝（A12） |
| `CrtHelperPlan` | 11 内部（`CrtEntry`+`CrtCallRequirement`+override 记录） | 无 02 对应；不注册进 02 函数表 |

- **`CrtEntry` 字段（A31 增补）**：`abi_id`（02 `AbiId`；与 `abi` 投影一致）、`entry_view`（02 `FunctionEntry*`/表视图）；`host_signature` 只作 `HostTypeSpec` 的校验/声明。`CrtEntryView` = `{FunctionEntry*, GuestAbi*, CrtRoute, CrtOwner, CrtStage0, host_symbol, HostTypeSpec}`；02 提供前两者，11 提供 route/owner/stage0。
- **03 消费**：`CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride`；不复制 route/owner；不把 06 的 `EhOwnerRoute{T,R,A}` 当 11 五值（只按 §3.1 映射）。
- **12 消费**：`CrtManifest`/`CrtResolvedTable`（含默认 T）、`CrtAbi` 校验、`host_signature` 与 02 一致性、`MathEntry` 映射结果；`CrtResolvedTable` 落盘/是否落盘由 12 定。
- **`CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 归 03 生成期**（A7）；11 不把它们当 02 接口，也不复制 `CallPlan`。
- **02 `CallSiteAbi` 是调用点事实**，不是 02 的生成器接口；11 的 `CrtCallRequirement` 通过它校验。

### 3.12 变参 / 格式化（`_sprintf_s`/`_printf`/`wsprintfA`）

- **规模**：`_sprintf_s` 365、`_vsprintf_s` 4、`__vsnprintf_s` 2、`__vsnprintf` 1、`_printf` 5、guest 自定义 varargs 函数 252、**`wsprintfA` 68 点（61 direct + 7 IAT）**；`...` 调用点合计 **690**（252 + 365 + 5 + 68）；`_vsprintf_s`/`__vsnprintf*` 用显式 `g32 va_list`（不是 `...`）。`[已核]`（`abi-signature.md` §1.1.7；68 点按 A7/RESOLUTIONS 更新）
- **A7 分类**：**guest 自定义 varargs 6 个（3 logging 38 + 3 formatting 214 = 252）** → guest `arg_area`/`va_list`；**`wsprintfA` 68 点** → host-varargs S（10）；**`_sprintf_s` 365 / `_printf` 5** → 当前 T 主/R 备（**T vs R/F 未决**；T 走 guest，R/F 可 host-varargs）；`_vsprintf_s` 等显式 `g32 va_list` → guest `va_list`。
- **guest varargs（A7）**：MSVC x86 `va_list` 是指向首个变参槽的 32 位 guest 指针（`sub_4BFD50` 的 `lea eax,[ebp+ArgList]`；collapsed `_sprintf_s@0x4E8A19` 的 `lea eax,[ebp+0x14]` 然后 `call`）。**guest 自定义 varargs 与当前 11 的 T `_sprintf_s`/`_printf`** 仍走 02/03 的 guest **`g32 arg_area`（+可选显式 `u32 slot_count`）**：03 在调用点物化 32 位参数块并把块地址交给被调 T 函数；被调函数把 `va_start`/`va_arg` 降到该块；调用者清栈按 02。不用按值 host 结构体/`VarArgSpan`/host `...` 冒充 guest 参数块；**host `va_list` 不交给 guest**。`_vsprintf_s` 等显式 `g32 va_list` 入口保持 guest `va_list`。
- **host-varargs 例外（A7/A24；10 shim / 11 R/F host 实现）**：`wsprintfA` 等由 10/11 自己实现的 host 入口**可直接是 host C++ 变参（`...`）**。生成调用点把每个 guest **4 字节栈槽**作为 host **`u32`** vararg 传入（64-bit/double 占**两槽**）；shim 用 host `va_list` 读 `u32` 槽后按格式重建；**不走 guest `arg_area`/guest `va_list`**。函数表标 **`host-varargs`**，不能套固定 `InvokerFn`；本版 `wsprintfA` 68 点均为静态 direct/IAT，可按 **T1** 直接调用，**无 T4**。
- **`_sprintf_s`/`_printf` 的未决 route 决策**：当前 11 是 **T 主/R 备、非 F**（**11 不擅自改成 R/F**；待用户/父级与 10/12 决定，§8.2）。T：guest varargs/`g32 arg_area`/guest `va_list`，不调用 `FormatService`，保留 guest secure CRT 语义（size==0/无效参数/返回 -1/终止符）；**若改 R/F**：按 A7/A24 host-varargs 例外，host 槽读取器/`va_list`，64-bit/double 两槽，**不再强制 guest `arg_area`**，仍按 11 的 secure CRT 合同实现 size/错误/返回/写 guest 输出，不读 PTD（否则改 T），**不 F**。
- **`_vsprintf_s`/`__vsnprintf*`**：显式 `g32 va_list` 保持 guest `va_list`；T 直接读 guest 内存；若将来 R，`FormatService` 的 `GuestVaList` 输入仍读 guest `va_list`，不改成 host-varargs。
- **`wsprintfA`（S，10；68 点 host-varargs）**：route 仍 S（10），不是 T/R；10 的 wrapper 是 host C++ 变参入口，只做 API 校验/写 guest/NUL/返回；每个 guest 4 字节槽作为 host `u32` vararg；**10 用 host `va_list` 读 `u32` 槽后交给 11 `FormatService`（host 槽读取器）做格式解析/重建**；`FormatService` 不再要求 guest `arg_area`/guest `va_list`；`wsprintfA` 的 1024 字符上限/`%n` 政策/返回值/CP932/`%C/%S` 按 10 的 contract/profile，11 实现格式语义；不 host `printf`/`snprintf`。
- **`FormatService`（11 所有；A24；host-values）**：`FormatService::format_a(...)` 接受 **host 槽读取器/`va_list`**（10 的 wrapper 把 host `va_list` 包成槽读取器；每槽 `u32`；64-bit/double 两槽由格式重建）或显式 **guest `va_list`**（仅 `_vsprintf_s` 类）；`CrtFormatRequest` 不再强制 `g32 arg_area`/guest `va_list`。它读 guest 格式串（04 访存），可选读 guest `va_list`（仅显式 va_list 路径）；host 输出缓冲由 10 写 guest/NUL/返回；不调用 host `printf`/host locale；`%C/%S`/CP932 由 10 的 TextService/TextCodec 协作。`_sprintf_s`/`_printf` 的 T 路线不调用；若改 R/F 则用 host reader（未决）；`_vsprintf_s` R 用 GuestVaList。**10/11/12 对齐**（A24）。
- **不 F**：host `snprintf`/`swprintf`/`locale`/`%f` 舍入/CP932 与 guest MSVC CRT 不同；host locale 不是 guest locale。`_sprintf_s` 的浮点 `%f` 走 guest `__cfltcvt`（T 路径）；若改 R/F 则按 11 的 host-varargs/secure CRT 合同；`__cfltcvt` 的 80-bit/PC=64/CW 仍由 09/03 核（`[待核]`）。
- **参数读取**：10 的旧 `ShimCall::u32(i)` 从 guest 栈读参不是新合同；**`wsprintfA` 的新 host C++ 变参入口**是 A7 例外，生成调用点按 10/02/03 的 `host-varargs` 规则把 guest 4 字节槽作为 host `u32`；`_sprintf_s`/`_printf` 的 T 路线由 guest 代码按 02 `arg_area`/`va_list` 读；`_vsprintf_s` 显式 `g32 va_list` 由 03/07 lowering，不能混成 host `va_list`。
- **A33/T4**：`wsprintfA` 68 点为静态 direct/IAT → T1；`_sprintf_s`/`_printf` 若选 R/F 且存在非静态/未知 ABI 站点，按 02/03/12 的批准清单走 T3/T5 或经批准的 T4，**禁止自动 T4、禁止 11 自行批准**；见 §3.11/§6.2/§8.2。

---

## 4. 数据模型与跨模块接口

> 命名/字段以 12 的 schema 为准；本节给**语义与不变量**。`CrtRoute`/`CrtClass`/`CrtOwner`/`CrtAbi`/`CrtStage0` 见 §2.3。

### 4.1 构建期数据模型

```cpp
// CrtManifest（含 StartupExceptionPtrRoute）的唯一形状见 §2.3；这里不重复定义。

// 每个 R/F 条目的 call-site 约束；由 02 CallSiteAbi/CallShape + 03 CallPlan 验证（不替代 02/03）
struct CrtCallRequirement {
  uint32_t target_ea;
  CrtAbi abi;
  bool require_st0_input;      // 调用点必须有 x87 值被消费
  bool require_eax_result;     // 调用点消费 EAX
  bool require_edx_eax_result; // 调用点消费 EDX:EAX
  bool require_va_list;        // 调用点提供 guest va_list
  bool require_guest_arg_block;// 调用点提供 `g32 arg_area`（+可选 slot_count；02 GuestAbi.varargs）
  bool forbid_flags_use;       // 调用点不得依赖被调返回的 EFLAGS
  uint32_t expected_arg_bytes; // 0 = 不校验
};

// 一个函数级 R/F 条目的完整计划（build-time）
struct CrtHelperPlan {
  CrtEntry entry;
  CrtCallRequirement req;
  std::vector<CrtCallOverride> overrides; // 例如 0x4123C4 的 Stage0 正常退出
  std::vector<CrtRouteError> diagnostics;
};

// 只用于显式的、逐调用点的 Stage 0 特例（不改变 target route）；A12：
// 06 拥有 NormalExitSpecialOverride（call_ea/owner/handler/stage0/enabled），11 只引用它。
struct CrtCallOverride {
  uint32_t call_ea;                              // 0x4123C4
  const eh::NormalExitSpecialOverride* normal_exit; // 06 唯一数据项；11 不复制字段
  std::string note;                              // 诊断（不是策略字段）
};

struct CrtRouteError {
  std::string code;      // crt_*（§5.1）
  std::string module;
  uint32_t ea, call_ea, caller_ea;
  std::string symbol;
  std::string detail;
};

// build 的完整解析结果（供 12/02/03 消费；T 也在内）
struct CrtEntryResolved {
  CrtEntry entry;             // T 也填（默认/显式）
  bool is_default_t;          // true = 未在 manifest 中用默认 T
  CrtRoute resolved_route;
};

struct CrtResolvedTable {
  std::vector<CrtEntryResolved> entries; // 每个 02 函数入口一条（含默认 T）
  std::vector<CrtCallOverride> overrides;
  std::vector<CrtRouteError> errors;
};
```

**不变量**：
- `CrtManifest.entries` 的 EA 唯一；R/F/S/Abort 条目的 `owner`/`host_symbol`/`abi`/`abi_id`/`stage0` 必填；T 条目可只填 `stage0`/语义标签。`CrtManifest.startup_exception_ptr` 是 08/11 唯一 `StartupExceptionPtrRoute`（默认 Keep）；`Stub` 需 08/11 等价物（06 的 `on_exception_copy/release` hook 仅 G/H 或显式 host exception_ptr 引用）；否则 `ExceptionPtrStubUnproven` 构建失败（A13）。
- `CrtResolvedTable` 里每个 02 函数入口有且只有一条 resolved entry（默认 T 或显式）；**没有“未解析”**；未知 helper 形状走 `errors` 并终止 build。
- `CrtCallOverride.call_ea` 必须在 02 的 call 点集合里；0x4123C4 的 override 由 03/06 验证清理与 `_WinMain` 后续。
- `CrtResolvedTable` **不是运行期查表数据**：运行期只读生成的函数表/调用点；11 不导出 EA→route 的运行期 API（除非 12 需要诊断读数，那也应是构建产物）。
- `CrtEntry.stage0` 与 12 的 `CrtMode`（Stage0/Full）一致；同一构建不允许“Stage 0 里混入完整集专属 R(08) 实现”。
- **A7 host-varargs**：`CrtEntry.abi=HostVarargs` 的 R/F/S 条目必须由 02/03/12 的函数表/调用点标为 **`host-varargs`**（不能固定 `InvokerFn`）；`CrtEntry.is_variadic=true`、`CrtCallRequirement.require_guest_arg_block=false`；host `va_list` 只由 10/11 的 host 入口持有；`wsprintfA` 68 点 static T1，`_sprintf_s`/`_printf` 的 R/F 路线未决。
- **A33 T4**：`CrtCallRequirement`/`CrtCallOverride` **不是** T4 批准；11 不生成/批准 T4，不做 T2/T3→T4 默认降级；`wsprintfA` 68 点 T1；T4 批准清单只在 02/03/12。

### 4.2 HostRuntimeApi（11 消费/提供）

11 的 R 入口与宿主 runtime 的接口按“**谁提供**”列出；最终函数名/头文件由 12 统一（`lift_rt`/`crt_rt` 命名空间）。

| API 家族 | 建议符号（示例） | 提供方 | 11 的消费者 | 语义/约束 |
|---|---|---|---|---|
| 内存 kernel（11 R） | `crt_rt::memcpy/memmove/memset(g32,g32,u32)` | **11**（内部调 04 `mem::copy/move/fill`） | 03（调用点）；02 函数表 | 返回 dst；`_memcpy`→copy（重叠默认 UB）、`_memmove`→move、`_memset`→fill；Full 默认 checked（A19）；不读 PTD；不 host 指针；fault 由 04/07 |
| 内存 bulk（04） | `mem::rd*/wr*`/`mem::copy`/`mem::move`/`mem::fill`（canonical） | **04** | 11 的 R kernel；T 的访存 | 04 定义 4G/提交/对齐/fault 边界；见 04 §4.6/03 §4.2；`_memcpy` 重叠按目标语义（默认 copy/UB）；`_memmove`→move；`_memset`→fill |
| 数学/转换（09） | `crt_math::sqrt/sin/cos/log/atan/exp/pow/fmod/ceil/floor/modf/ldexp/frexp/fabs`；`crt_math::ftol_i32/i64` | **09**（11 登记） | 03/09 的 call-site lowering；R 入口 | 标量/`g32` out 指针；不读 PTD；不设 guest errno；M1 无 per-thread fenv；见 §4.6 |
| fenv 模型（09） | `crt_math::set_default_precision()`、`clear_fp_status()` | **09** | 11 的 T `__cinit`→R `__fpmath` | M1 no-op/模型常量；M2 真实 CW/status；见 §3.7 |
| EH throw（06） | `eh::throw_cxx(g32 obj, g32 throw_info)` / `eh::rethrow_current()` | **06** | 11 的 T 代码（call 点）；11 的 R(06) 入口 | `__CxxThrowException` 的函数级 R；Stage 0 terminate；不把 host 异常对象写 guest |
| EH 运行时（06） | `eh::dispatch_handlers`/`build_catch_object`/`run_unwind_to_state`/`terminate` 等 | **06**（EH runtime owner） | 11 的 R(06) 入口/函数表 | 见 06 §4.3；07 给 guest_dispatch_search/record、08 给 type_match；11 不实现语义 |
| fault/translator（07） | `fault_bridge_raise`/`guest_dispatch_search`/`get/set_translator`/`terminate_guest_fault` | **07** | 11 的 R(06) EH runtime/终止；T 的 `_set_se_translator` 只写 guest PTD | 07 §4.1/§4.2；11 不构造 guest ER/CONTEXT |
| RTTI/exception_ptr（08） | `td_name`/`td_equal`/RTTI runtime/`__ExceptionPtr` 接口 | **08** | 11 的 T/R(08) 条目 | 只用 guest 数据/对象；不用 host RTTI；见 08 |
| 线程/TLS/FLS（05/10） | `ThreadCtx`/`TlsService`/`FlsService`/`FlsAlloc` 等 | **05/10** | 11 的 T `__mtinit`/`__getptd*`/`_freefls` | 每线程值；FLS callback；不硬编码索引；见 §4.4 |
| 线程/线程状态（05） | 当前 `GuestThreadCtx`、`eh_state*`/`fault_state*` 槽、TLS/FLS 服务 | **05** | 07/06 经 11 accessor；11 的 T 代码经 FLS 取 PTD | 05 §4.1/§3.9；**05 不分配/不写 PTD**；`ptd_ea` 由 11 accessor（A9） |
| Win32 shim（10） | `ShimCall`/10 catalog/`wsprintfA`/`Fls*`/`Tls*`/`Heap*`/`EncodePointer`/`SetUnhandledExceptionFilter`/`RaiseException`/`RtlUnwind`/`GetLastError` | **10** | 11 的 T 代码/启动链 | D2；11 不实现 shim；`wsprintfA` 归属 10；见 §3.5 |
| format 服务（11 所有；10 强制） | `crt11::FormatService::format_a(CrtFormatRequest&)`（**host 槽读取器/`va_list`**；或显式 guest `va_list`） | **11** | 10 的 `wsprintfA`（强制；host-varargs）；11 的 R/F `_sprintf_s`/`_printf`（未决） | A24：10 只做 API 校验/写入/NUL/返回；10 的 host `va_list` 包成 `CrtHostVarArgReader`；格式语义/CP932/`%n`/1024 由 11 `FormatService`；不再强制 guest `arg_area`；见 §3.12/§4.8 |
| 12 构建 | 生成 manifest/校验/诊断/链接 | **12** | 11 的全部数据模型 | 见 §5/§8 |
| 04 guest 堆 | `HeapAlloc`/`__calloc_crt`/04 注入 | **04** | 11 的 T allocator/PTD/startup | 11 不直接调用 host `malloc` 做 guest 分配；见 §3.2.1 |

**`HostRuntimeApi` 的建议 C++ 形状**（仅作接口草图；最终由 12 定）：

```cpp
class FormatService; // 定义见 §4.8

struct HostRuntimeApi {
  // 04
  struct GuestMem* mem;
  // 09 (may be null only if all math routes are T; in M1 default non-null)
  struct CrtMathApi* math;
  // 06
  struct CrtEhApi* eh;
  // 07
  struct CrtFaultApi* fault;
  // 08
  struct CrtRttiApi* rtti;
  // 05/10
  struct CrtThreadApi* thread;
  // 11 (optional)
  FormatService* format;          // 11 FormatService；10 的 wsprintfA 强制使用
};
```

> 这只是帮助 11 的 R 入口按 owner 选实现；**不是运行期 route 表**。当前 11 的 R（内存 kernel）只用 04；数学只调 09；`__CxxThrowException` 只由 06 实现；不在 11 的 R 入口里做多 owner 动态分派。设计上要求 **link-time 固定**（避免“运行时找实现”）。
> `CrtMathApi`/`CrtEhApi`/`CrtFaultApi`/`CrtRttiApi`/`CrtThreadApi` 是 owner 接口的聚合占位；`FormatService` 由 11 定义；具体类型/签名由 09/06/07/08/05/10/11 与 12 对齐，11 不定义其它 owner 的内部语义。

### 4.3 `CrtPtdAccessor`（PTD owner / accessor；A9）

- **归属**：**PTD（guest 对象，0x214 B）归 11/guest CRT**（分配/释放/FLS 回调/字段 owner）；05 **不分配/不写 PTD**，只提供 `GuestThreadCtx::eh_state*`/`fault_state*` 槽（06 放 `EhThreadState`、07 放 `ThreadExceptionState`；槽的生命周期归 05）；08 **不直接读写 PTD**。
- **11 的 T 代码**（`__mtinit`/`__getptd*`/`__initptd`/`__freeptd`/`_freefls`/`_set_se_translator` 等）按 guest 布局直接读写 PTD；它不使用 host accessor（它就是 guest 代码的翻译）。
- **host side**（06/07，及 08 的间接 helper）经 11 的 PTD accessor 访问；`PtdField` 的 guest 布局如下（偏移表 §4.4）：
  ```cpp
  enum class PtdField : uint16_t {
    Tid=0x00, Temp=0x04, Errno=0x08, DosErrno=0x0c, RandSeed=0x14,
    FreeMembers=0x24, ThreadStart=0x54, ThreadArg=0x58,
    ExceptionActionTable=0x5c, ExceptionFilterState=0x60, ExceptionRaiseState=0x64,
    LocaleMbcinfo=0x68, LocaleLocinfo=0x6c, LocaleFlag=0x70,
    TerminateHandler=0x78, UnexpectedHandler=0x7c, Translator=0x80,
    CurrentExceptionRecord=0x88, CurrentContext=0x8c, UncaughtCount=0x90,
    ExceptionSpec=0x94, PendingDestroyChain=0x98, RethrowFlag=0x20c,
  };
  ```
  ```cpp
  namespace crt::ptd {
    g32 current_ea();                 // 当前 guest 线程的 PTD EA；无 PTD = 0；不懒分配
    g32 field_ea(g32 ptd, PtdField f);
    bool read_u32(g32 ptd, PtdField f, uint32_t* out);
    bool write_u32(g32 ptd, PtdField f, uint32_t v);
    // 常用字段（owner 见 §4.4）
    g32  get_translator(g32 ptd);        void set_translator(g32 ptd, g32 fn);
    g32  get_current_exception_record(g32 ptd); void set_current_exception_record(g32 ptd, g32 rec);
    g32  get_current_context(g32 ptd);   void set_current_context(g32 ptd, g32 ctx);
    uint32_t get_uncaught_count(g32 ptd); void set_uncaught_count(g32 ptd, uint32_t n);
    g32  get_exception_spec(g32 ptd);    g32 get_pending_destroy_chain(g32 ptd);
    uint32_t get_rethrow_flag(g32 ptd);  void set_rethrow_flag(g32 ptd, uint32_t f);
  }
  ```
  - `current_ea()` 通过当前线程的 guest CRT FLS/TLS 槽（两个 OS 索引是 guest 全局 0x55A230/0x55A234，由 T 的 `__mtinit` 写入）取得 guest PTD handle；**不硬编码索引**；无 PTD 返回 0、**不懒分配**（07 已明确不因 foreign 搜索创建 PTD；见 07 §3.7.1）。
  - `read_u32`/`write_u32` 只用 04 的 guest 访存 helper，按 `PtdField` 偏移；不缓存 host 指针；不把 host 地址写入 PTD；字段读写仅 owner 模块按 §4.4 使用。
  - 07 的 `get_translator`/`set_translator`（A 方案）经 accessor 读/写 `+0x80`；06 的异常状态字段经 accessor 读写 `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`；11 的 `_set_se_translator` T 也写同一 `+0x80`；B 方案（host `ThreadExceptionState.translator`）只在 11 主动改 B 时启用（07 已按 A 冻结 FB-D4）。
  - 06/07 的 host 侧状态放在 05 的 `eh_state*`/`fault_state*` 槽，不放进 PTD 之外的第二 guest 对象；11 不写这两个槽。
- **无 PTD 线程**：`current_ea()=0`；需要 PTD 的 host helper 必须按 06/07 的“无 PTD”语义处理；**不得在 host 里私自 `__calloc_crt`**（那会改变 guest 堆/FLS 观察）；11 的 T `__getptd_noexit` 才会懒分配。host helper 如需 guest 代码（`__getptd`）只能走 02 函数表，且仅 owner 明确允许。
- **不变量**：PTD 字段布局/owner 以 §4.4 为唯一表；`+0x80` A 方案由 11/07 共用；`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 归 06/07 经 accessor；08 不直接访问；11 不在 host 侧另建 PTD/tls 双轨。

### 4.4 PTD 布局表（guest 对象；11 侧的接口）

> 来源：`tls-lifecycle.md` §1.2.2/05 §4.4；**偏移是 guest 布局，不因 host 而变化**。0x214 字节；`__calloc_crt` 分配。该表是共享常量表，各模块不得另写魔数。**PTD 归 11/guest CRT；11 是 owner/accessor（A9）**。

| 偏移 | 用途 | 观察点（示例） | owner（新方案） | 11 的 T 代码是否读写 |
|---:|---|---|---|---|
| `+0x00` | thread id | `__mtinit` 0x4F0E4F；`_threadstartex` 0x4EA39D；`__getptd_noexit` 0x4F0B15 | 11 | 写（T） |
| `+0x04` | 启动/临时块字段（`-1` 初值；`_threadstartex` 复制） | `__getptd_noexit` 0x4F0B11/`__mtinit` 0x4F0E4B/`__beginthreadex` 0x4EA411/`_threadstartex` 0x4EA3B0 | 11 | 写（T）；语义 `[待核]` |
| `+0x08` | errno | `__errno` 0x4F15FB→`+8`；`__initptd` 0x4F0A22 清 0 | 11 | 写（T） |
| `+0x0c` | `_doserrno` | `___doserrno` 0x4F160E→`+0xc` | 11 | 写（T） |
| `+0x14` | `rand()` seed | `_srand` 0x4E8BEC；`_rand` 0x4E8BF8/0x4E8C06；`__initptd` 0x4F0A29 | 11 | 读写（T） |
| `+0x24/+0x2c/+0x34/+0x3c/+0x40/+0x44/+0x48` | `_freefls` 释放的堆成员 | `_freefls` 0x4F0B5F..0x4F0BC0 | 11 | 写/释放（T） |
| `+0x54/+0x58` | CRT 线程 start / arg | `__beginthreadex` 0x4EA41D/0x4EA415；`_threadstartex` 0x4EA3A4/0x4EA3AA；`__callthreadstartex` 0x4EA334/0x4EA331 | 11 | 读写（T）；MF 路径 |
| `+0x5c` | 异常动作表指针（默认 0x536440；`__XcptFilter` 扫描；`_raise`） | `__initptd` 0x4F0A1B；`__XcptFilter` 0x4FA19F/0x4FA20E；`_raise` 0x505052/0x505130；`_freefls` 0x4F0BC1 | 11/07 | 读写（T）；M1 下 `__XcptFilter`/`_raise` 路径可能不生成 |
| `+0x60/+0x64` | 异常过滤/raise 状态（字段名 `[待核]`） | `__XcptFilter` 0x4FA1F9..0x4FA2C9；`_raise` 0x5050F0 | 11/07 | 读写（T，若保留） |
| `+0x68` | locale `mbcinfo` | `_LocaleUpdate` 0x4E838B；`___updatetmbcinfo` 0x4F3A42；`__setmbcp` 0x4F3D47；`__initptd` 0x4F0A3D | 11 | 读写（T） |
| `+0x6c` | locale `locinfo` | `_LocaleUpdate` 0x4E8386；`_setlocale` 0x4E9A75；`___updatetlocinfo` 0x4F41C8；`__beginthreadex` 0x4EA405 复制 | 11 | 读写（T） |
| `+0x70` | locale 更新标志 | `_LocaleUpdate` 0x4E83A1；`___updatetmbcinfo` 0x4F3A37；`_setlocale` 0x4E9A45 | 11 | 读写（T） |
| `+0x78` | `terminate` handler 指针 | `terminate` 0x4F0E71 | 11（写点未定位）/06（消费） | 读（若 T）/06 R；写点 `[待核]` |
| `+0x7c` | `unexpected` handler 指针 | `unexpected` 0x4F0E9E | 11/06 | 同上 |
| **`+0x80`** | **SEH translator 函数指针** | `_set_se_translator` 0x4E8C8B/0x4E8C99；`FindHandlerForForeignException` 0x4F03E0；`_CallSETranslator` 0x4E718D | **11（owner/accessor）/07（语义/读）** | T 写（`_set_se_translator`）；07 经 11 accessor 读；默认 A |
| **`+0x88`** | 当前异常记录（`EHExceptionRecord*`） | `CallCatchBlock` 0x4EFFD9..；`FindHandler` 0x4F0549..；`_CurrentException` 0x50C92E.. | **06/07（经 11 accessor；08 不直接访问）** | guest T 代码（若保留 current/异常运行时）；current_exception 链 R(08) 时不由 11 写 |
| **`+0x8c`** | 当前 exception context | `CallCatchBlock` 0x4EFFE7..；`FindHandler` 0x4F0564.. | **06/07（经 11 accessor；08 不直接访问）** | 同上 |
| **`+0x90`** | uncaught/nesting 计数 | `___FrameUnwindFilter`/`___FrameUnwindToState`/`__uncaught_exception` 0x4EFEDE/`_CurrentException` 0x50C93F.. | **06** | 若 `__uncaught_exception` T 需 06 同步；否则 R |
| `+0x94` | 异常规格（`_s_ESTypeList*`） | `CallUnexpected` 0x4EFF6F；`FindHandler` 0x4F05B4..；`pESTypeList=0` 全 544 | 06（经 11 accessor；08 不直接访问） | 未启用；保留接口 |
| `+0x98` | 待析构异常对象链 | `__CreateFrameInfo` 0x4E72F9；`__IsExceptionObjectToBeDestroyed` 0x4E731C；`__FindAndUnlinkFrame` 0x4E7347 | 06 | 若 guest EH runtime T；R(06) 时由 06 的 host 等价替代 |
| `+0x20c` | rethrow/catch 状态 | `ExFilterRethrow` 0x4EFE4D；`CallCatchBlock` 0x4F0048；`___InternalCxxFrameHandler` 0x4F0868 | 06 | 同上 |
| `+0xc8`/`+0x14b`（字节） | `__initptd` 写 `'C'`（0x43） | `__initptd` 0x4F0A2F/0x4F0A36 | 11 | 写（T） |
| `+0x9c..+0xb8`/`+0xbc..+0xc8` | locale 枚举/展开状态/缓冲 | `CountryEnumProc`/`LangCountryEnumProc`/`LanguageEnumProc`/`__expandlocale`/`___get_qualified_locale` | 11 | 读写（T） |
| `+0x00..0x214` 其他 | 未列出的偏移（下界） | `ptdscan.py` 是静态下界 | 11/06/07（08 不直接访问） | 不假设；需另证 |

**约束**：
- 11 不把 host 指针写任何 PTD 字段；`+0x5c` 等指针是 guest EA（如 0x536440）；`+0x78/+0x7c/+0x80` 是 guest 函数 EA（如 0x4539B0）或 0。
- `+0x78/+0x7c` 的写点未在 `getptd` 调用者中定位（`tls-lifecycle` §2.6），默认值/初始值 `[待核]`；06 的 terminate 若读取它，需要确认初值（可能是 0 或 CRT 默认）。
- `+0x80` 在 **A（07 已选）**下由 11 的 T 写入 guest PTD；07 经 11 accessor（04 访存）读；仅 11 改 B 时 `_set_se_translator` 改 R(07)/host 槽；表项 owner 为 11（accessor）/07，不假设 A 以外为默认。
- 06 的 host EH 若不同步 `+0x88/+0x8c/+0x90/+0x98/+0x20c`（经 11 accessor；08 不直接写），任何仍 T 的 guest 读者（`__uncaught_exception`/`__CreateFrameInfo`/`current_exception` 等）必须改 R/不生成；不能留双轨（§3.6.2/§3.10.4）。

### 4.5 TLS / FLS 表与合同

| 对象 | 值/语义 | 来源/提供 | 11 的角色 |
|---|---|---|---|
| `TlsAlloc/TlsFree/TlsGetValue/TlsSetValue` | 进程级索引（05 设计 64 槽）；每线程值；初值 0；`TlsFree` 不清其它线程值；last-error 语义由 10 | 10 shim + 05 服务 | T 的 `__mtinit`/`__getptd*`/`__freeptd` 调用；11 不实现 |
| `FlsAlloc/FlsFree/FlsGetValue/FlsSetValue` | 与 TLS 类似的独立索引；保存 callback（guest 函数 EA）；线程退出执行 callback；`FlsFree` 不自动跑回调 | 10 shim + 05 服务 | T 的 `__mtinit` 调 `FlsAlloc(callback=0x4F0B48)`；11 的 `_freefls` 是回调 body（T）；**4 个导出必须存在** |
| `0x4F0B48 _freefls` | guest FLS callback（stdcall 1 参，`ret 4`）；释放 PTD 堆成员/locale/`_free(ptd)` | 11（T） | 05 在 guest 线程退出时调用；**不**由 host thread_local 析构替代；进程退出不跑 |
| `0x4F0B2E __getptd`/`0x4F0AB5 __getptd_noexit` | 取当前线程 PTD；`noexit` 懒分配；`__getptd` 失败 fatal | 11（T） | 使用 10 的 FLS/TLS + 04 guest 堆；不硬编码索引 |
| `0x4EA3C2 __beginthreadex` | 静态 guest CRT 线程创建；分配临时 PTD、`__initptd`、`CreateThread`（S） | 11（T）；MF 路径 | 05 C 档不支持 MF；T 代码可保留；不替代 `CreateThread` |
| `0x4EA35D _threadstartex` | CRT 线程入口；复制 `+0x54/+0x58/+0x04`；不复制 `+0x80`；调用 `__callthreadstartex` | 11（T）；05 线程 start | translator 默认 0 是 guest 语义；05 提供线程 ctx |
| `0x4EA2FD _endthreadex` | `__getptd_noexit`→`__freeptd`→`ExitThread`（S） | 11（T）；MF | 当前不支持 MF；保留 route |
| 每线程 PTD 归属 | guest 对象；主线程由 `__mtinit` 建；raw 线程 `__getptd_noexit` 懒建；CRT 线程由 `__beginthreadex` 建 | **11（owner）/04（guest 堆）** | 11 分配/释放/写字段（T）；05 不分配/不写/不解析；06/07 经 11 accessor |
| `get/set_translator` | 07 API；A（已选）经 11 accessor 读/写 guest PTD `+0x80`；B（仅 11 改 B）host `ThreadExceptionState.translator` | 07（11 提供 PTD 布局/accessor/`_set_se_translator`） | `_set_se_translator` T（A，07 已选）；返回旧值；worker 默认 0 |
| `GetLastError/SetLastError` | per-thread `last_error`；05/10 | 10/05 | 11 的 T 代码调用；不读 host `GetLastError` |
| `EncodePointer/DecodePointer` | guest handle 往返；不 host 指针；10 shim | 10 | 启动 `exception_ptr`/`_set_new_handler` 调用（T） |
| 进程退出 | 不对其他线程跑 guest FLS；`__mtterm` 正常退出不调 | 05/10 | 11 不新增进程退出清理；`ExitProcess` S |

**FLS 选路的后果**（`tls-lifecycle` §1.6.2；01 L8；A10）：
- **默认 `fls_exports=Present`**：4 个 Fls* 都可用 → `__mtinit` 走 FLS，PTD 的线程退出由 FLS callback `_freefls` 释放；
- **`AbsentXp` 显式变体**：4 个 Fls* 任一缺失 → TLS fallback（`0x4F094A __crtTlsAlloc`），**没有 FLS callback**；PTD 只在 `_endthreadex`（MF）等路径释放；正常 raw 线程的 PTD 可能不释放（guest 可见行为/泄漏差异）。
- 11/05/12 在 `AbsentXp` 下登记差异并验证；10 的 catalog/profile 必须一致；不能由 11 静默改 route（A10；待 01/05/10/12 对齐 profile/catalog 的具体字段）。

### 4.6 异常对象接口（06/08 拥有；11 的路由与数据使用）

| 对象/数据 | 形态/owner | 11 的 T 代码使用 | 11 的 R 入口/接口 |
|---|---|---|---|
| `EHExceptionRecord` | guest 内存结构（code `0xE06D7363`、flags、nargs、info[0..2]；`_CopyException` 在 guest 栈上拼；`0x19930520`/`0x1994000` magic） | 启动 `_CopyException` T、`__ExceptionPtr` T；SE_Exception translator T | 06 的 `throw_cxx(g32 obj,g32 ti)` 接收 guest 对象/ThrowInfo；06 的 `EHExceptionRecord` 物化/释放接口（06 §4.3）；11 不生成 host 记录 |
| `ThrowInfo`/`CatchableType`/`CatchableTypeArray`/`TypeDescriptor` | guest `.data`/`.rdata`；含 `pmfnUnwind`/`copyFunction`/`pType`/`mdisp/pdisp/vdisp`/`attributes`/`size` | 08 的 RTTI/类型匹配；06 的 catch/copy；11 不直接读 | 06 的通用 catch/CTA 匹配调用 08 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`；`td_name`/`td_equal`（TD+9）只用于 `FindHandler` 异常规格/`operator==`；不用 host `type_info`/`std::type_info` |
| `SE_Exception` | guest 对象 0x33C（ER 0x50 + x86 CONTEXT 0x2CC + desc 0x20）；translator `sub_4539B0`（business T）构造；`__TI1?AVSE_Exception@@` | translator T 调 `__CxxThrowException` R(06) | 07 的 `SE_Exception`/`catch(SE_Exception)` 语义（07/06）；11 的 `__CxxThrowException` R(06) 只收 `obj`,`ti` |
| `std::bad_alloc`/`std::exception` | guest 类/guest vtable；`std::bad_alloc` 构造 (e.g. 0x4E7D0D path; `??_7bad_alloc@std@@6B@` 0x51DD7C；ThrowInfo 0x544044) | allocator T 构造；catch-by-value 析构 T；`what()` T | 06/08 的 catch/copy/dtor/匹配；不用 host `std::exception` |
| `__ExceptionPtr` | guest 堆 0x54 对象；`shared_ptr` 形态；`m_badAllocExceptionPtr` 0x55F170；启动/退出；**独立 guest 对象（用 `CT.copyFunction` 独立复制，A23）** | T（`StartupExceptionPtrRoute::Keep`，默认）；不读 PTD | **06 不替它释放**；08/11 的对象模型；`_CurrentException` 不 T（§3.6.2） |
| `std::current_exception`/重抛 | 0x4FE7B9/0x4FE7D1；读 PTD `+0x88/+0x90` | 不 T（当前范围）；R(08)/默认 N gate | 08 的 host 当前异常/重抛入口；`current_exception=Unsupported`（默认）；G/H 时才经 06 `raise_cxx_from_record`（A32，默认 N 不提供）；见 §3.6.2 |
| `__CxxThrowException` 入口 | R(06)；`[[noreturn]] void (g32 obj, g32 ti)` | 所有 guest throw 调用点（374；含 hidden/dual-use） | 06 的 Stage0 terminate / host throw；C8；正常退出 override |
| `___CxxFrameHandler3`/FuncInfo/TryBlockMap/HandlerType/UnwindMap | guest `.data`（544 FI；`nIPMapEntries=0`；`EHFlags` 0/1；`pESTypeList=0`） | 不生成 guest handler；06 构建期解析 | 06 的 `EhFunctionPlan`/host EH；11 不读元数据（只通过 06 的 route） |
| `type_info`/`type_info::operator==` | guest vtable/TypeDescriptor 名字比较；`name()` 不存在 | T（正常 RTTI）；`operator==` 3 个调用 | 08 的 `td_equal`（TD+9，只用于 `type_info::operator==`/异常规格）；**`___TypeMatch` 恒 R(08) = 08 `rtti::type_match`（TD+8/CT/HT/TI 位；A6）**；不用 host `type_info` |
| `__uncaught_exception`/`__CreateFrameInfo`/`__FindAndUnlinkFrame` | PTD `+0x90/+0x98` | 默认 T（若 06 经 11 accessor 同步）或 R(06) | 见 §3.2.2；由 06 定（08 不直接读 PTD） |

**不变量**：guest 异常对象、ThrowInfo/CTA/TypeDescriptor、`__ExceptionPtr`、`SE_Exception` 都在 guest 内存；host 只通过 `g32` + 04 访存；host 异常类型/`std::exception_ptr`/`type_info` 不得与之混用。11 不实现这些结构；只负责 route/owner/`__CxxThrowException` 的函数级 R 与 T 代码对它们的调用。**A23**：`__ExceptionPtr` 是独立 guest 对象（`CT.copyFunction` 复制，非 06 的 thrown-object/`ExceptionState`）；06 不替它释放；`Keep` 模型不变。**A9**：PTD 字段由 06/07 经 11 accessor 读写；08 不直接读写 PTD。**A27**：`EncodePointer`/`DecodePointer` 是 32 位不透明值；`__ExceptionPtr` 中 `DecodePointer(ThrowInfo)` 的结果是 guest 数据地址，不进 02 函数表；只有函数引用/函数指针进 02 表/函数表。

### 4.7 数学 helper API（09 提供；11 登记/消费）

```cpp
// 示例签名；最终由 09/12 定名。所有 out 指针是 guest EA，经 04 写。
namespace crt_math {
  double sqrt(double);
  double sin(double);
  double cos(double);
  double log(double);
  double atan(double);
  double exp(double);
  double pow(double, double);
  double fmod(double, double);
  double ceil(double);
  double floor(double);
  double modf(double, g32 int_part_ea);
  double frexp(double, g32 exp_ea);
  double ldexp(double, int32_t);
  double fabs(double);
  int32_t ftol_i32(double);   // __ftol2_sse
  int64_t ftol_i64(double);   // __ftol2
  // M1 model / fenv
  void set_default_precision(); // no-op/model
  void clear_fp_status();       // no-op/model
}
```

- **canonical 输入（A31）：09 `MathEntry`**。11 **不维护第二份数学/fenv route 真源**；构建期由 `MathEntry` 生成 `CrtEntry`：
  | 09 `MathEntry` | 11 `CrtEntry`/五值 |
  |---|---|
  | `ea`/`name_hint`/`kind` | `ea`/`symbol`/`cls`（FpMath/FpFenv） |
  | `recommended_route`（`FpRoute::Translate/Replace/Abort`） | `Translate→Translate`；`Replace` 按 `impl` 细分；`Abort→Abort` |
  | `impl`：`HostLibm` | `CrtRoute::Forward`（F；host libm；跨端差异按 09 `FpDeviation`） |
  | `impl`：`PortableShared`/`SelfConversion`/`ConstantFenv` | `CrtRoute::Replace`（R(09)；共享/自实现/常量模型 helper） |
  | `impl`：`Unsupported` | `CrtRoute::Abort`；直接到达 trap/terminate |
  | `errno_policy`（NotModeled/SetStandard 等） | `CrtEntry.errno_policy`/备注；默认 M1 `NotModeled`；写作 guest errno 需显式/改 T |
  | `has_pc64_window`/`math_error`/`flags`/`abi` | 11 的 `stage0`/`abi`/证据；PC=64 随替换消失；错误 helper M1 R(09)/不生成 |
  | `abi`（ST0/EDX:EAX/cdecl） | 02 `GuestAbi`/`AbiId`；11 `CrtAbi` 投影（§3.11）；`host_signature`=`HostTypeSpec` |
  - 09 `FpRoute` 与 11 五值**同步**：`FpRoute::T↔CrtRoute::T`；`FpRoute::R↔CrtRoute::R/F`（按 `impl`）；`FpRoute::A↔CrtRoute::Abort`。若 11 的最终 route 与 `recommended_route` 不同，必须带证据写回 09/12，不能静默偏离（A31）。
  - `MathImpl::HostLibm` 的 F 只是 11 的转发标签，**不**改变 09 的语义/errno/偏差声明；`PortableShared`/`SelfConversion` 的 R 是 09 helper 的 host 包装（owner 09）。
- **入口映射**：`__CIsqrt`→`sqrt`；`__CIsin`→`sin`；`__CIcos`→`cos`；`__CIlog`→`log`；`__CIatan`→`atan`；`__CIexp`→`exp`；`__CIpow`→`pow`；`__CIfmod`→`fmod`；`_ceil/_floor/_modf/_ldexp/_frexp/_fabs/_sqrt/_exp` 对应同名；`__ftol2_sse`→`ftol_i32`；`__ftol2`→`ftol_i64`。
- **`_modf`/`_frexp` 的 out 语义**：guest 输出指针是 `g32`；R 用 04 写 8 字节/4 字节；EOP（end-of-pointer）可以是任意 guest EA（包括栈上局部）；04/07 的 fault 边界适用；不得把 host 指针当 out。
- **`ftol` 的 UB**：in-range 向零；NaN/越界按 09；不得用 host `(int)`/`(int64_t)` 的 UB（macOS 与 MSVC 行为不同）；`int64_t` 由 02 的 I64Ret 降 EDX:EAX。
- **返回/参数值**：只有 `double`/`float`/`int32_t`/`int64_t`/`g32`；无 host 对象；无 host 异常；不读 PTD。
- **fenv**：M1 无 per-thread CW/MXCSR；不提供公共 `fenv.h`；`__setdefaultprecision` 的 PC=53 在 double 模型体现；M2 由 09 重新定义；`IsProcessorFeaturePresent(10)` 由 09 唯一定义、10 转发、01 消费（A14）。
- **错误策略（09 定；11 的默认）**：M1 成功路径不写 guest errno、不触发 `_matherr`/signal/FP status；错误输入（NaN/域/越界）按 09 的自定义/终止；不生成 `__except1/2` 错误 raise；若 09 要 errno，则需 11 提供 guest-errno 写入接口并重新论证 R 不读 PTD（或改 T）。
- **F**：09 可选择把某入口标 F（直接 host libm）；11 的 `CrtEntry` 只需 `Forward`+`host_symbol`；`HostRuntimeApi` 与调用点不变；F 的跨 host 差异见 §3.4。
- **`IsProcessorFeaturePresent`**：不是数学 helper；S（10）；`sub_4F110F`/`sub_4F1644` T；**09 唯一定义 `CpuFeature`/值（A14；10 转发 1，01 消费）**；`[0x55F2E8]`/`[0x55F2E4]` guest 全局。
- **`_strgtold12_l`（M17/A31）**：0x4F5EF8 写 12 字节 80 位 out + EAX 状态，2 个 caller 再转 double/float；**M1 唯一 route = R(09) 整链**（`_strgtold12_l` + 两个 80→double 消费者 + 两个转换入口），语义 host `strtod`/`strtof`（locale/errno 差异按 09 登记）；**M1 不 T**（T 需软件 80 位/M3）；正常路径可达性 `[待核]`，不影响 R(09) route。11 的旧“T 主/需 80-bit”删除。

### 4.8 格式/变参接口（与 10/02）

- **A7 分类**：
  - **guest varargs**（6 个 guest 自定义函数：3 logging 38 + 3 formatting 214 = 252；以及当前 T 的 `_sprintf_s` 365 / `_printf` 5）：02 canonical **`g32 arg_area`（+可选显式 `u32 slot_count`）**；`GuestAbi.varargs`/`CallSiteAbi` 说明固定/变参槽布局；guest `va_list` 是 32 位 guest 指针（`va_list_repr=g32`）；03 在调用点物化 arg_area，被调 T 函数由 03 降低 `va_start`/`va_arg`。**不使用 host `...`/按值 host 聚合/`VarArgSpan` 冒充 guest 参数块**。
  - **host-varargs 例外（A7/A24；10 shim / 11 R/F host 实现）**：`wsprintfA` 68 点（61 direct + 7 IAT）是 **host C++ 变参入口**（10 的声明/实现直接 `...`）；生成调用点把每个 guest **4 字节槽**作为 host **`u32`** vararg 传入（64-bit/double **两槽**）；10 的 shim 用 host `va_list` 读 `u32` 槽，再按格式串重建；**不走 guest `arg_area`/guest `va_list`**。函数表标 **`host-varargs`**，不能套固定 `InvokerFn`；68 点均 static direct/IAT，可按 **T1**；**无 T4**。
  - **显式 guest `va_list`**：`_vsprintf_s`/`__vsnprintf*` 保持 `g32 va_list`；不是 host-varargs。
- **`FormatService`（11 所有；A24）**：10 的 `wsprintfA` **强制调用**；10 只做 API 校验/写入/NUL/返回值。**必须接受 host 槽读取器/`va_list`，不再强制 guest `g32 arg_area`/guest `va_list`**。接口草图（host-only；最终由 10/11/12 对齐）：
  ```cpp
  enum class CrtFormatDialect : uint8_t { SprintfS, VsnprintfS, Printf, WsprintfA };
  enum class CrtArgSource : uint8_t { HostVarargs, GuestVaList };

  // host-only；10 的 host va_list 包装成此接口（或等价 host va_list 适配）
  struct CrtHostVarArgReader {
    void* ctx;                                  // host-only（如 host va_list 状态）；不进 guest
    bool (*next_u32)(void* ctx, uint32_t* out); // 下一个 guest 4 字节槽作为 host u32；64-bit/double 占两槽
  };

  struct CrtFormatRequest {
    g32 fmt_ea;                         // guest 格式串
    CrtArgSource source;                // HostVarargs / GuestVaList
    CrtHostVarArgReader host_args;      // source=HostVarargs：10 用 host va_list 读 u32 槽
    g32 guest_va_list;                  // source=GuestVaList：仅 _vsprintf_s 类显式 guest va_list
    CrtFormatDialect dialect;           // WsprintfA / SprintfS / VsnprintfS / Printf
    CrtFormatProfile profile;           // CP932、%n 政策、size/错误、1024 cap 等
    char* out_host; u32 out_cap;        // host-only 输出缓冲；不写成 guest 指针
  };
  class FormatService {
  public:
    int32_t format_a(const CrtFormatRequest& req); // 返回字符数/错误；host 失败不抛 guest 异常
  };
  ```
  - `FormatService` 读 guest 格式串（04 访存）；**host-varargs** 路径从 `host_args` 读每个 `u32` 槽（64-bit/double 两槽由格式重建）；**guest va_list** 路径仅用于显式 `g32 va_list`。它不要求 guest `arg_area`；不调用 host `printf`/host locale；`%C/%S`/CP932 由 10 的 TextService/TextCodec 协作（同一份 guest-visible 码页语义）。
  - **`wsprintfA`（10，S；68 点）**：`dialect=WsprintfA`，`source=HostVarargs`；10 的 host C++ 变参 wrapper 把 host `va_list` 包成 `CrtHostVarArgReader`；Win32 文档的 **1024 字符上限**由 `profile`/10 的 wrapper 执行（旧 shim 4096 不是合同）；无 size 参数；`%n` 政策由 10 的 API 合同明确（默认不支持/拒绝），11 在 profile 中实现；返回 int；`%I64`/`%C/%S`/截断/返回值按 10/11 同一 profile。**不读 guest `arg_area`/guest `va_list`**；68 点 static T1，函数表 host-varargs。
  - **`_sprintf_s`/`_printf`（11；T vs R/F 未决）**：T 路线由 guest 自己按 02 `g32 arg_area`/`va_list` 读参数，**不调用** FormatService；**若改 R/F**，用 `source=HostVarargs`（host 读取器；64-bit/double 两槽），`dialect=SprintfS`/`Printf`，size/无效参数/返回 -1/终止符按 MSVC secure CRT 语义（11 的合同），写 guest 输出/错误返回；不读 PTD（否则改 T）；**11 不擅自改 route**。
  - **`_vsprintf_s`/`__vsnprintf*`（11）**：显式 `g32 va_list`，**保持 guest `va_list`**；T 直接读 guest 内存；若选 R，用 `source=GuestVaList`（不是 host-varargs）。
  - **`_sprintf_s` T / guest varargs**：不调用 FormatService；`__cfltcvt*` 等 guest 内部链 T。
  - **不 F**：host `snprintf`/`swprintf` 不用于任何 dialect；host locale 不用于 guest 语义；host `va_list` 只用于 A7 host-varargs 例外并保持在 host 侧。
  - **A33/T4**：`wsprintfA` 68 点静态 T1，无 T4；`_sprintf_s`/`_printf` 若选 R/F 且出现非静态/未知 ABI 站点，由 02/03/12 按批准清单走 T3/T5 或经批准 T4；11 不自行批准/生成 T4。
  - **10/11/12 对齐**：`FormatService` 接口（host reader/`va_list`）、`profile`/`%n`/1024/返回值、10 的 host-varargs wrapper、`wsprintfA` 68 点、`_sprintf_s`/`_printf` 路线未决项；11 拥有格式化语义真源；12 检查共享实现与 10 wrapper（A24）。
- **不是 guest route**：`wsprintfA` 仍 S(10)；`_sprintf_s`/`_printf` 仍 T（或未决的 R/F）；`_vsprintf_s` 仍 guest `va_list`；`FormatService` 是 host-to-host 服务，不把 host `va_list`/指针写进 guest。

### 4.9 跨模块接口清单（谁提供/谁消费/待确认）

| 模块 | 11 需要对方提供 | 11 提供给对方 | 待确认（汇总） |
|---|---|---|---|
| **01** | 启动表/根（C 7/C++ 16/atexit/前终止）；entry 链；`SetUnhandledExceptionFilter` 安装点；命令/环境/编码来源；`GuestEnvProfile.fls_exports`（默认 Present/AbsentXp 显式）与 `GetProcAddress` 4 个 `Fls*` 一致；`StartupTableManifest`；`StartupExceptionPtrRoute`；`__cinit` 的 `[0x55F2FC]` 身份（`[待核]`）；`IsProcessorFeaturePresent(10)` 由 09 定义/01 消费 | route 表（启动/退出函数 T、`__fpmath` R09）；`StartupExceptionPtrRoute` 的 Keep/Stub；`__CxxThrowException` R(06) 与正常退出 override；PTD/TLS/FLS 需求 | 启动 `exception_ptr` `StartupExceptionPtrRoute`（Keep/Stub）；C++ 初始化器 #16 的标记；`[0x55F2FC]`；`GuestEnvProfile.fls_exports`（默认 Present/AbsentXp 显式）与 PTD 释放；`__mtinit` 失败/重试；01 是否需要 11 的 `CrtManifest` 来标根 |
| **02** | 函数入口（含折叠/字节解码）；`GuestAbi`/`CallSiteAbi`（参数/返回/ST0/varargs/清栈）；address-taken；函数表/`guest_fn32`；chunk→owner；`__CxxThrowException`/`__ftol2` 的 cdecl/EDX:EAX；`__CxxThrowException` 的取址；**host-varargs 例外/T4 批准类型** | `CrtManifest`/`CrtEntry`/`CrtAbi`/`CrtCallRequirement`/`CrtCallOverride`；R/F/S 的 `host_symbol`/签名；`VarargsGuest`/`VaListPtr`/`HostVarargs` 需求；`address_taken_ok`；`__CxxThrowException` 函数级 R；`__ftol2` I64Ret | **R helper/`__ftol2_sse_excpt`/`_strgtold12_l` 的 02 函数表/合成 EA**；`g32 arg_area` 布局已冻结（§4.2.2），03 `va_start` lowering 待接；**`wsprintfA` 68 点 host-varargs 函数表标记/调用点（A7）；A33 T4 批准清单**；`_sprintf_s`/`_printf` T 的 02/03 可行性；R 函数是否入函数表/合成 EA；ST0 helper 的 address-taken；`__CxxThrowException` 的 374（含 hidden/chunk）在函数表/直接 call 的覆盖；`__memset` chunk 不算入口；`__ftol2` 的 EDX:EAX |
| **03** | 调用点/指令形态（ST0/EDX:EAX/flags/varargs/DF）；helper 站点/`InsnRole`；`__CIsqrt`/`__ftol2*` call-site 模式；`__memcpy` 的 `Rep`/DF；`__security_check_cookie`/GS；`__CxxThrowException` 的 terminate stub/override；**host-varargs/T4 批准调用点** | `CrtManifest`/`CrtCallRequirement`；R kernel 的 host call；`CrtAbi` 的 lowering；`__CxxThrowException` 的 R(06) 入口；`CrtCallOverride`（0x4123C4）；`__fpmath` R09 | ST0 降低时机/值；`VaListPtr`/`VarargsGuest` 的 `va_start` lowering；**`wsprintfA` 68 点 host-varargs（guest 4 字节槽→host u32）；`_sprintf_s`/`_printf` R/F 未决的 host-varargs；A33 T4 只对批准站点生成**；`FlagsOut`（M2）与 D8；`__memcpy` R 调用的寄存器/clobber；`__cfltcvt` 是否用 80-bit/CW；`__security_check_cookie` 保留 vs 内联；S0-6B 的清理 |
| **04** | guest 堆/allocator；`__calloc_crt`/HeapAlloc；canonical `mem::copy/move/fill`；guest mem 读写/fault；arena 句柄；PTD/异常对象分配 | R `_memcpy`/`_memmove`/`_memset` 的 route（调 04 `mem::copy/move/fill`）；allocator T（不 R）；`needs_guest_heap=false`；guest out 指针约束 | canonical `mem::copy/move/fill` 的签名/语义（重叠/长度/返回/未提交页）；`_memcpy` 重叠默认 copy/UB、`_memmove` 用 move（A26）；guest 堆分配失败/errno；`__calloc_crt` 的 T；R 不直接访存；04 是否提供 PTD 分配/异常块池 |
| **05** | `GuestThreadCtx::eh_state*`/`fault_state*` 槽/生命周期；TLS/FLS 值/索引服务；FLS callback 执行；raw/CRT 线程；thread hooks；`_threadstartex`/`_endthreadex` 的线程边界；`GetLastError`；**不分配/不写 PTD**（A9） | PTD 布局/owner/accessor（§4.3/§4.4）；`__mtinit`/`__getptd*`/`_freefls`/`_threadstartex`/`_endthreadex` T；默认 profile 4 个 Fls* 导出/回调（AbsentXp 显式）；translator A（07 已选）经 11 accessor；PTD 字段读写 owner；`__CxxThrowException` R(06) 的 per-thread 终止 | PTD 字段写点/`+0x78/+0x7c`；PTD 由 11 T 建（是）；FLS callback 时机/顺序；raw 线程懒分配；`_endthreadex`（MF 不支持）；process exit 不跑 FLS；`__uncaught_exception`/current_exception 的 PTD 同步 |
| **06** | **EH runtime 实现（A21）**；FuncInfo/SEH4 解析；`__CxxThrowException` R 入口/Stage0 terminate；`terminate`/`_inconsistency`；SEH4 owner 处理；`Seh4FramePlan`；`__ArrayUnwind`/cleanup；异常对象/copy/dtor；`Stage0` 清单；`NormalExitSpecialOverride`（A12） | route 表：`__CxxThrowException` R(06)（函数级）、`___CxxFrameHandler3`/FindHandler/CallCatchBlock/BuildCatchObject/DestructExceptionObject/FrameUnwindToState/`_EH4_*`/`0x4F1290`/`__IsNonwritable...`/`terminate` R(06)（owner 06）；SEH4 owner T（默认）；`__ArrayUnwind`/vector T；`_InitBadAllocException` T(Keep)；`__CxxUnhandledExceptionFilter` T；`__XcptFilter` T(full)/不生成(Stage0)（11 T/09 码表/06 调用）；`CrtRoute` 5 vs 3（06 的 3 值映射到 11 五值，A21）；`CrtCallOverride` 引用 06 `NormalExitSpecialOverride`；`__CxxThrowException` hidden/chunk/dual-use 覆盖 | R(06) 的实现签名；`terminate` T vs R；`_inconsistency`；`__CxxUnhandledExceptionFilter` UEF 调用；`__except1/2` M1/M2；SEH4 owner R 的选项（不默认）；Stage 0 正常退出 S0-6A/B；`__uncaught_exception`/current_exception 经 11 accessor 的 PTD 同步；`__CxxFrameHandler3` 不生成与 02 函数表 |
| **07** | translator 存储 A（已选/FB-D4）；`get/set_translator` 经 11 accessor；`guest_dispatch_search(view)`/搜索顺序；`RaiseException`/`RtlUnwind` 的 S/语义；host fault 捕获/终止；SEH4 filter 顺序；`FaultRecord`/`GuestExceptionView`；UEF | `_set_se_translator` T（A，写 guest PTD `+0x80`）；PTD 布局/accessor；`__CxxThrowException` R(06)；`_CallSETranslator`/FindHandlerForForeignException R(06)（06 runtime；07 搜索/record）；`RaiseException`/`RtlUnwind` S；`__XcptFilter` T(full)/不生成（owner 11；07 只给 record）；`__except1/2` M1 R(09)/不生成；`__CxxUnhandledExceptionFilter` T；`SE_Exception` translator T | translator 调用/返回旧值；PTD `+0x80` 经 accessor；`call`/fault 到达 translator 的路径；Stage 0 不调用 translator；`__XcptFilter` 的 disposition 由 11/09/06（07 只 record）；`RaiseException` 的 4 点（0x47F8A5/0x4E8AB0/0x50567A/0x50C5A9）；`RtlUnwind` 不实现；`__except1/2`/FP 错误；`SetUnhandledExceptionFilter`/UEF；`_set_se_translator` 返回值 |
| **08** | RTTI/type_info/exception_ptr 实现；TypeDescriptor/ThrowInfo/CTA 读；`td_name`/`td_equal`/`type_match`；`__RTtypeid`/`__RTDynamicCast` T or R；`__ExceptionPtr*`/current/rethrow；**不直接读写 PTD**（A9）；不 host RTTI | route：`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` T（08 可 R）；**`___TypeMatch` R(08)**；`__BuildCatchObject` R(06)；`__ExceptionPtr*` 启动 T（Keep）/条件 R；`std::current_exception`/`_CurrentException`/rethrow R(08)；`__ExceptionPtr::_CurrentException` 不 T；`__uncaught_exception` T/R；`type_info::name` 不存在/what T | `___RTtypeid`/`__RTDynamicCast` T vs R；current/rethrow R(08) 的实现/终止；`__uncaught_exception`；`__ExceptionPtr` `StartupExceptionPtrRoute`（Keep/Stub，当前 Keep）；PTD 经 06/07 的 host state/11 accessor；type_info/TypeDescriptor 名字匹配；`type_info::operator==`（td_equal）与 `___TypeMatch`（R(08) helper）分工；Live2D 正常路径；`_CurrentException` gate；`__ExceptionPtr` 0x54/refcount |
| **09** | M1 主/M2 选项；`MathEntry`（`__ftol2*`/`__CI*`/数学/fenv 的 route/语义/impl/errno）；host libm/FMA/long double；`IsProcessorFeaturePresent(10)` 唯一定义；UB；数学 helper 签名/out；`__except1/2`/`__XcptFilter`（码表）/`___set_fpsr_sse2`；`_strgtold12_l`；`__cfltcvt` 80-bit；errno | route 表（§3.2.3/§3.7）由 `MathEntry` 投影：数学入口 R/F（按 `impl`）；`__ftol2*` R；fenv helpers R/no-op/T；`__setdefaultprecision`/`__fpmath` R（M1）；`_modf`/`_frexp` out；`__ftol2` I64；`__cinit` T 调 R `__fpmath`；`IsProcessorFeaturePresent` 值（10 转发、01 消费）；`__except1/2` 不生成（M1）/T（M2）；`__XcptFilter` 给 `FpExceptionMap` 码表 | **R vs F（按 `MathEntry.impl`）**；数学入口签名（`_modf`/`_frexp` out）；`__ftol2` UB；`__CIsqrt` ZF（M2）；47/3 归属；`IsProcessorFeaturePresent(10)` 值；`__except1/2`/`__raise_exc_ex`/`___set_fpsr_sse2`；`_strgtold12_l`（R(09)）；`__cfltcvt` 80-bit；主机差异/errno/`_matherr`/signal |
| **10** | shim catalog/导入绑定；`wsprintfA`（S；**host C++ 变参 68 点**）；默认 profile 4 个 `Fls*` 导出+真实 FLS（AbsentXp 显式）；`Tls*`；`GetLastError`；`EncodePointer`/`DecodePointer`；`Heap*`；`IsProcessorFeaturePresent`（转发 09 值）；`RaiseException`/`RtlUnwind`；`SetUnhandledExceptionFilter`；`ExitProcess`/`ExitThread`；codepage/命令行/环境；shim varargs（**wsprintfA host C++ 变参；guest ABI 参数仍按 02**）；host 异常边界 | route：**`wsprintfA` S（10；host-varargs，68 点）**；`_sprintf_s` T（不是 shim；T vs R/F 未决）；所有 IAT S；T 的 CRT 调用者；**`FormatService` 11 所有/10 强制调用**（A24）；默认 profile FLS 4 导出/回调；`GetLastError` per-thread；`EncodePointer` 往返；`SetUnhandledExceptionFilter` UEF；`IsProcessorFeaturePresent` 两端同值 | `wsprintfA` 的 host C++ 变参/`FormatService` host 读取器/旧 shim 移植；**host-varargs 表标记/68 点 T1**；`_sprintf_s` T 的 guest varargs 读取（10 vs 02；路线未决）；默认 profile `Fls*` 4 导出/回调/顺序；`FlsAlloc` 失败；`Tls*` 失败/last_error；`GetLastError` per-thread；`EncodePointer` 数据/函数边界；`SetUnhandledExceptionFilter`/UEF 调用；`RaiseException`/`RtlUnwind` 的 Stage 0/完整；`wsprintfA` **1024 字符/`%n` 政策**；host 异常边界；`GetCommandLineA`/`GetStartupInfoW`/`GetEnvironmentStringsA` 的编码；`ExitProcess`/`ExitThread` |
| **12** | manifest schema/落盘；生成器校验；诊断/退出码（构建 0/1/2、运行 0/2/3/4，A28）；两模式（Stage 0/Full）；host helper 库链接；编译 flags（`-ffp-contract=off`/禁 fast-math/Stage0 `-fno-exceptions`/S0-6B 窄配置/T-EH/T-FP 含 helper/runtime，A30/L6）；测试/探针注册；host `long double`/FMA；**host-varargs 函数表/调用点标记、A33 T4 批准清单/未批准站点构建失败** | 数据模型（§4.1）；诊断码（§5.1）；route 表/接口；PTD 布局/owner/accessor；FLS/PTD 合同；验证清单（§6）；切片（§8） | manifest 字段/路径/版本；R/F/S/Abort 的 host 入口库名；`CrtAbi`/`CrtCallRequirement` 校验集成；Stage0/Full 切换；退出码/日志格式；测试注册档位；`-ffp-contract=off`/MSVC 等价；`-fno-exceptions`/S0-6B/T-EH；host 库/符号；`CrtResolvedTable` 是否落盘；`ModuleScope`/AGERC；不做周期性日志 |

### 4.10 `待其他模块确认` 汇总（按模块单列）

1. **01**：`StartupTableManifest` 的 11 消费格式；`StartupExceptionPtrRoute`（Keep/Stub）标记；`__cinit` 的 `[0x55F2FC]` 身份；`GuestEnvProfile.fls_exports`（默认 Present/AbsentXp 显式）与 catalog 一致；`__mtinit` 的失败/重试；`__fpmath` R(09) 的启动调用；正常退出（`Command_Exit_Exception`）的 S0-6 选择与 `__CxxThrowException` override；`ModuleScope`/AGERC（范围内无 manifest 才拒绝）；`IsProcessorFeaturePresent(10)` 由 09 定义、01 消费；`__wincmdln`/argv/env 编码。
2. **02**：guest 变参函数/`va_list` lowering（`g32 arg_area`+可选 `slot_count`）；**`wsprintfA` 68 点 host-varargs 函数表标记/调用点**（生成调用点把 guest 4 字节槽作为 host `u32`；函数表 `host-varargs`，不能固定 `InvokerFn`）；`_sprintf_s`/`_printf` 的 **T vs R/F 未决**及 T 可行性；**A33 T4 批准类型/未批准站点检查**；R(F/S) 函数进函数表/合成 EA 的规则；ST0 helper 的 `address_taken` 校验；`CrtCallRequirement` 如何映射到 02 `CallSiteAbi`/`CallShape`（03 的 `CallPlan` 消费）；`__CxxThrowException` 374（hidden/chunk/dual-use）与函数表；`__ftol2` 的 EDX:EAX/I64Ret；`__memset`/`_memcpy` chunk 不作为入口；`__CxxThrowException` 的 cdecl 取参；`R` 入口的调用约定/签名检查。
3. **03**：ST0→double/EDX:EAX→int64 的 lowering；`va_start`/`va_arg` 到 `g32 arg_area`；**`wsprintfA` host-varargs 调用点（guest 4 字节槽作为 host `u32`；64-bit/double 两槽）与 `host-varargs` 表标记**；`_sprintf_s`/`_printf` 若 R/F 的 host-varargs 站点；**A33 T4 只对批准站点生成**；`FlagsOut`/flags 跨函数（M2/D8）；`_memcpy`/`_memset` R 调用点/caller-saved/clobber；`__security_check_cookie` 保留或内联；`__fpmath` R 调用；`__cfltcvt` 是否用 80-bit/CW；`__CxxThrowException` 的 terminate stub 与 0x4123C4 override；`__except1/2` 不生成（M1）；`__alloca_probe*`/frame 不属 11。
4. **04**：canonical `mem::copy/move/fill` 的语义（重叠/长度/返回/未提交）；`_memcpy` 重叠默认 copy/UB、`_memmove` 用 move（A26）；R 不直接访存；guest out 指针；`__calloc_crt`/guest 堆失败；`_malloc` T 的 04 接口；fault 边界；PTD/异常对象分配；R 的 `needs_guest_heap=false`。
5. **05**：`eh_state*`/`fault_state*` 槽/生命周期；PTD 由 11 accessor（无 PTD 语义）；FLS callback 时机/顺序；raw 线程懒分配；`_threadstartex`/`_endthreadex`；`_endthreadex` MF 不支持；process exit 不跑 FLS；translator A（07 已选）/accessor；`_set_se_translator` 安装/复位；`GetLastError`；`__uncaught_exception` 的 PTD `+0x90`；`__CxxThrowException` R(06) 的 per-thread 终止。
6. **06**：R(06) 的实现签名；`CrtRoute` 5 vs 3（A21 已映射；06 只存三值）；`terminate`/`_inconsistency` T vs R；`__CxxUnhandledExceptionFilter` UEF；`__XcptFilter` 调用/码表协同（owner 11/09/06）；`__except1/2` M1/M2；`StartupExceptionPtrRoute`（Keep/Stub）；SEH4 owner R 选项；Stage 0 正常退出；`__uncaught_exception`/current_exception PTD 同步；`__CxxFrameHandler3` 不生成与 02 函数表；`0x4F1290`/`__IsNonwritableInCurrentImage`；`__ArrayUnwind`/normal cleanup；`__security`/GS 失败。
7. **07**：translator A（已选）/accessor；`get/set_translator`；`_CallSETranslator`/FindHandlerForForeignException R(06)（07 搜索/record）；`RaiseException`/`RtlUnwind` 的 S/语义；translator 的调用/返回旧值；PTD `+0x80`；`__XcptFilter`/FP；`__except1/2`；`__CxxUnhandledExceptionFilter`/UEF；`SetUnhandledExceptionFilter`；Stage 0 不调 translator；`RaiseException` 4 点；`RtlUnwind` 不实现。
8. **08**：`___RTtypeid`/`__RTDynamicCast` T vs R；`type_info::operator==` T（08 可 R）与 `___TypeMatch` R(08) 的 `type_match` 分工（A6）；`__ExceptionPtr*` 启动 Keep/Stub（当前 Keep）；`current_exception`/`_CurrentException`/rethrow R(08)/默认 N gate（A32）；`__uncaught_exception`；`type_info::name` 不存在/`what()`；PTD 经 06/07 的 host state/11 accessor（**08 不直接访问**，A9）；`__ExceptionPtr::_CurrentException` 不 T；`exception_ptr` 0x54/refcount；Live2D 正常 RTTI。
9. **09**：M1 主/M2 选项；R/F 按 `MathEntry.impl`；数学签名/out；`__ftol2`；`__CIsqrt` ZF（M2）；47/3；`IsProcessorFeaturePresent(10)` 值；`__except1/2`/`__XcptFilter` 码表/`___set_fpsr_sse2`；`_strgtold12_l` R(09)/`__cfltcvt`；errno/`_matherr`/signal；host libm/FMA。
10. **10**：**强制调用 11 `FormatService`**（A24；`wsprintfA` 为 host C++ 变参，`FormatService` 接受 host 槽读取器/`va_list`）；`_sprintf_s`/`_printf` 当前 T 主/R 备、**T vs R/F 未决**（T guest `arg_area`；R/F host-varargs）；`wsprintfA` **68 点（61+7）/static T1/host-varargs**；默认 profile `Fls*` 4 导出/回调/顺序/失败；`Tls*` 失败/last_error；`GetLastError` per-thread；`EncodePointer` 数据/函数边界；`SetUnhandledExceptionFilter`/UEF；`RaiseException`/`RtlUnwind`；`wsprintfA` **1024 字符**/`%n` 政策/返回值（旧 4096 不是合同）；host 异常边界；`GetCommandLineA`/`GetStartupInfoW`/`GetEnvironmentStringsA` 编码；`ExitProcess`/`ExitThread`；`IsProcessorFeaturePresent` 转发 09。
11. **12**：manifest schema/落盘/版本；`CrtResolvedTable` 是否落盘；R/F/S 的 host 入口库/符号；**`host-varargs` 函数表/调用点标记（`wsprintfA` 68；`_sprintf_s`/`_printf` 未决）**；`CrtAbi`/`CrtCallRequirement` 校验集成；**A33 T4 批准清单/未批准站点构建失败**；Stage0/Full；退出码/日志（0/1/2 构建；0/2/3/4 运行，A28）；CTest/探针注册；`-ffp-contract=off`/MSVC；`-fno-exceptions`/S0-6B/T-EH；`CrtManifest` 与 PE sha pin；`ModuleScope`/AGERC；不做周期日志；`CrtEntry` 的 `evidence` 是否入 manifest。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 构建期错误（响亮 abort；不生成、不静默降级）

| 码（建议） | 触发 | 例子/证据 | 处理 |
|---|---|---|---|
| `crt_manifest_missing` | `ModuleScope` 内、需要 03 body 的模块没有 manifest（新 PE/新模块；AGERC 若纳入范围） | 01 §1.4/§4.3；A29；`eqh` 不是 manifest 来源 | 构建期失败；shim-only/范围外不等于缺 manifest；不默认为 T（§2.6） |
| `crt_manifest_sha_mismatch` | manifest 的 PE sha 与当前镜像不符 | 00 基线 `1937F086…B134` | 构建期失败；重新生成/复审；运行时 pin 失败属启动/pin 类（exit 2，A28） |
| `crt_entry_invalid` | 条目缺 owner/host_symbol/abi/stage0/evidence；T 条目缺必要标签 | §4.1 不变量 | 构建失败 |
| `crt_route_conflict` | 同一 `(sha,ea)` 重复/互相矛盾；别名对应多个入口 | `_memcpy`/`_memcpy_0`、`__ftol2_sse`/`_sse_excpt` | 构建失败；人工裁定 |
| `crt_entry_target_invalid` | 条目 EA 不在 02 函数表/不是唯一入口/不是 proc 入口 | 折叠/CHUNK/数据标签 | 构建失败 |
| `crt_helper_unclassified` | 函数形状命中 helper 形状但不在 manifest（且不是 02 可证明的普通 guest 函数） | 新 ST0/flags/CW/guest-varargs/80-bit/DF kernel | 构建失败（不得默认 T） |
| `crt_call_abi_mismatch` | 调用点形态与条目的 `CrtAbi`/`CrtCallRequirement` 不符 | ST0 helper 调用点没有 double；`__ftol2` 只取 EAX；`_vsprintf_s` 第四参不是 guest `va_list` | 构建失败（02/03/11 联合） |
| `crt_address_taken_unsupported` | 非 Normal ABI 的 R 函数被取址/存数据；或取址时 `address_taken_ok=false` | `__ftol2_sse`/`__ftol2`/`__CIsqrt`（报告无取址，仍校验） | 构建失败；或改用可映射入口（需 02） |
| `crt_target_in_replaced_body` | 调用/取址目标落在 R 函数体内部（chunk/中段） | `_memset` 的 chunk 0x4F1055；`_memcpy_0` 区间 | 构建失败；R 的 body 不生成 |
| `crt_abort_reachable` | `Abort` 条目被静态证明在正常/已知路径可达 | 不支持的 CRT/EH helper | 构建失败；要求重新裁定 route |
| `crt_helper_abi_invalid` | R/F 的 host 入口原型含 host 指针/引用/host 容器/host 异常类型/`long double` 对外；**host `...` 仅允许 A7/A24 HostVarargs 例外** | 11 的接口检查 | 构建失败（host-varargs 例外除外） |
| `crt_r_forbidden_state` | R/F 标记 `needs_guest_ptd`/`needs_guest_heap` | `_malloc`/`_sprintf_s` 若 R 但需 errno/PTD | 构建失败；改 T 或重新论证 |
| `crt_r_owner_missing` | R/F/S 的 owner 未提供 host 入口/shim id | 06/07/08/09/10 未实现 | 构建/链接失败（12） |
| `crt_varargs_unsupported` | 02/03 不能为 guest 变参/`va_list` 提供实参块 | `_sprintf_s`/`_printf` T 依赖；R/F 可改 host-varargs（未决） | 构建失败；→ R/F（11/10，host-varargs）或明确不支持 |
| `crt_flags_cross_function` | T 的 helper 跨函数依赖 EFLAGS 且无标注（M2） | `__CIsqrt` 链若未 R | 构建失败；R 或 03 的 flags 注释（D8） |
| `crt_fenv_requires_m2` | M1 下仍把 fenv/CW/PC=64 helper 标 T | `__setdefaultprecision` 等 | 构建失败；改 R(09) 或选 M2 |
| `crt_stage0_route_invalid` | Stage 0 配置引用完整集专属 R（如 `current_exception` host 实现）而无等价/终止 | §4.1/§5.3 | 构建失败 |
| `crt_ptd_layout_mismatch` | PTD 布局表与 05/06/07 的字段/owner/offset 冲突 | §4.4 | 构建失败/复审；不得各写一份 |
| `crt_cxx_throw_coverage_gap` | 374 个 `__CxxThrowException` call（含 hidden/chunk/dual-use）中有未被 R(06) 覆盖/无法覆盖的点 | 06 §2.6；`eh-patterns` §0 | 构建失败；不能只覆盖 visible |
| `crt_stage0_override_invalid` | `CrtCallOverride`（如 0x4123C4）不在 call 点集合/与函数 route 冲突 | S0-6B | 构建失败 |
| `crt_ownership_cycle` | 11 的 R 需要另一个未实现/循环的 host owner | R(11) 调 09/06 等 | 构建/链接失败 |
| `crt_diag_missing` | 构建期未输出条目/校验读数/诊断（12 的合同） | — | 构建失败（配置） |

**处理原则**：
- 一个错误即整个 build 失败（或按 12 的模块级策略，但必须显式、可定位）；不“跳过这个函数”、不“运行时默认 T”、不 no-op。
- 诊断必须含：码、模块/sha、函数 EA/名、指令/调用点 EA、目标/owner、`CrtAbi`、原因、相关报告锚；由 12 统一格式/退出码。
- 不把 `COLLAPSED`/缺少 `.lst` 行当合法省略；不把 `sub_*`/名字当修复证据。
- `CrtManifest` 的 `evidence` 缺失视为 build 配置错误（复审需要），不是运行时问题。

### 5.2 运行期 trap / UB / 偏差

| 情形 | 处置 | 归属 |
|---|---|---|
| 到达 `CrtRoute::Abort` 入口/终止桩 | 06/07 的统一 `guest_trap`/`guest_terminate`：带 `crt_abort:<symbol>`、EA、线程、模式；不返回、不 no-op、不进入 guest catch | 06/07 |
| 02 函数表 miss/变体不符 | 02/03 的 trap（`target_unresolved`/`abi_miss`）；不是 11 的 route | 02/03 |
| ST0 调用点/返回值与 `CrtAbi` 运行期不符 | 不应发生（构建期已校验）；若发生，03/09 的 trap/诊断；不猜 | 03/09 |
| `__ftol2*` 的 NaN/越界 | 按 09 的策略（自定义值或终止）；不得 host `(int)` UB；in-range 向零 | 09 |
| R 内存 kernel 的非法/未提交页 | 04 的访存 helper → 07 的 guest fault/终止（Stage 0）或桥（完整集）；R 不把 host SIGSEGV 当结果 | 04/07 |
| 04 helper/guest 堆失败 | 按 04 的失败语义/ guest fatal；`_malloc` T 的 errno/new_handler 由 guest 代码；不 host 异常 | 04/11 |
| R/F 入口内 host 异常（如 host `std::bad_alloc`） | 入口内捕获 → host fatal（07/10 边界）；不得进入 guest catch；不得变成 guest 异常 | 07/10/11 |
| R/F 入口内 host fault（host bug/坏指针） | 07 分类为 host fault → host fatal（不归 guest）；Stage 0 终止 | 07 |
| 宿主 `errno`/locale/`GetLastError` | 不暴露为 guest；R/F 不映射；T 的 guest 代码自己写 guest PTD/errno | 11/10 |
| `__CxxThrowException`（Stage 0） | 06 终止桩；不类型匹配/copy/展开；记录 obj/TI/EA/线程；不静默 | 06 |
| `__CxxThrowException`（完整集） | 06 host throw/匹配；不生成 guest EH runtime | 06 |
| `RaiseException`/`RtlUnwind` 被调用（Stage 0） | 07 终止；不构造 ER/CONTEXT/SE_Exception、不调 translator | 07 |
| 硬件 fault（Stage 0） | 07 最小捕获→终止；不构造 guest 结构 | 07 |
| `__except1/2`/`__raise_exc*` 等（M1 R(09)/不生成）若到达 | 07 的 `FaultRecord`/`guest_trap`/terminate；M2 才 T；**`__XcptFilter` 不是这个类别**（T(full)，Stage 0 filter 丢弃/完整集 06 调用） | 07/09/06/11 |
| `std::current_exception`/`_CurrentException` 到达（当前范围） | R(08) 的终止/不支持；不得返回 stale/空而静默；正常 MPG 不应到达 | 08 |
| `__uncaught_exception`/PTD `+0x90` 未同步 | 若仍 T：结果错误；构建期/复审要求 06 经 11 accessor 同步或改 R；08 不直接读 PTD；不能静默 | 06/11 |
| `__CxxUnhandledExceptionFilter`/UEF（Stage 0） | 07 终止、不调用 guest UEF（登记差异）；完整集 07/10 可调用 guest 回调 | 07/10 |
| `wsprintfA` 输出超限/格式非法 | 10 的 API 合同 + 11 `FormatService`：**1024 字符**（Win32 文档；旧 4096 不是合同）；返回/错误/`%n` 由 10 的 profile；不 abort（除非 10 合同） | 10/11 |
| `_sprintf_s` T 的错误（size/无效参数） | guest 代码行为；不 host `snprintf` | 11 |
| `_sprintf_s` R 的错误（若选） | R 的显式错误返回/终止；不读 PTD（否则改 T）；不 host `snprintf` | 11 |
| 伪 `fs:0`/guest SEH 链 | 新方案不维护；06 host EH/07；若 guest T 代码仍执行 `fs:0` 注册，03/06 必须按 Stage 0/full 处理；不是 11 的运行期机制 | 03/06 |
| `ExitThread`（若实现）/线程退出异常 | 05 的线程退出协议；FLS callback 异常→终止；11 的 `_freefls` 内异常→终止 | 05/07 |
| 进程退出时 guest FLS/PTD | 不运行 guest FLS；`ExitProcess` S；`_endthreadex` MF 不支持 | 05/10 |

**UB 口径（11 相关）**：
- `__ftol2*` 的 NaN/越界：D9 允许自定义/crash；R 入口不得用 host UB；09 定具体值/终止；不得“复现 x86 不定值”。
- 非法/悬垂 guest 指针进入 R（如 `_memcpy` 长度错）：04/07 的 fault/终止；不静默截断。
- 宿主/guest 异常混用：禁止（11 的 R/F 入口/06/07/10 边界）；host 异常被 guest catch 是不允许的。
- host 指针/64 位地址写进 guest：禁止；构建期接口检查 + 复审。
- `long double` 80-bit：M1 不保留；不假装 host `long double` 是 80-bit；`_strgtold12_l` 整链 R(09)（M17）；T 需软件 80 位/M3。
- R/F 的 `errno`/locale/FP 状态：不 host；M1 数学错误路径登记偏差/终止。

### 5.2.1 退出码/配置失败归属（A28）

> 退出码的**写出**归 01/07/12；11 不定义独立码，只按分类交给 owner。A28：构建 0/1/2；运行 0 正常 / **2 启动/pin/配置失败** / 3 guest trap/terminate / 4 host 内部。

| 11 的分类 | 对应退出类 | owner / 说明 |
|---|---|---|
| `crt_manifest_missing`/`crt_manifest_sha_mismatch` 作为**启动/pin/config** 失败 | **2** | 01/12 的 pin/启动配置；11 不另造码；构建期同类为 12 的构建失败（0/1/2） |
| `crt_entry_invalid`/`crt_route_conflict`/`crt_helper_unclassified`/`crt_call_abi_mismatch`/`crt_address_taken_unsupported`/`crt_target_in_replaced_body`/`crt_entry_target_invalid`/`crt_helper_abi_invalid`/`crt_r_forbidden_state`/`crt_r_owner_missing`/`crt_varargs_unsupported`/`crt_stage0_route_invalid`/`crt_ptd_layout_mismatch`/`crt_cxx_throw_coverage_gap`/`crt_diag_missing` | 构建失败（12 的 0/1/2 口径） | 构建期；不进入运行期 |
| `CrtRoute::Abort`/guest throw/`RaiseException`/`RtlUnwind`/硬件 fault 的终止 | **3** | 07/06 的 guest trap/terminate；不返回 |
| R/F 入口内 host 异常/host fault、host helper bug | **4** | 07/10 的 host 内部失败；不得被 guest catch |
| 正常完成 | 0 | 01/12 的退出接缝 |

- `crt_abort_reachable`/`crt_stage0_override_invalid`/`crt_ownership_cycle` 为构建配置错误；`crt_abort_reachable` 若在运行期被触发 → 3（经 07 的终止）。
- **A29**：`ModuleScope` 外的模块（AGERC shim-only）不触发 `crt_manifest_missing`；11 不将其当配置失败、也不默认为 T；导出由 01/10 回答。

### 5.3 Stage 0 vs 完整集

> **Stage 0 与完整集是两个构建模式**（06/07/12）；Stage 0 不是完整集的子集（`cost-eh` §9.7）。11 的 route 表按 `CrtStage0` 字段表达差异；不是运行期切换。

#### 5.3.1 Stage 0 必须保留的 CRT/STL/运行期集合

| 项 | Stage 0 处理 | 依据 |
|---|---|---|
| 启动/退出：`__tmainCRTStartup`、`__cinit`、`__initterm_e`、`__ioinit`、`__setargv/__setenvp`、`__wincmdln`、`_atexit`、`doexit`、`_exit`、前终止表 | **T**；顺序/失败/早停由 guest 代码保持 | 01 L1；`cost-eh` §9.1/§9.3 |
| 正常帧/prologue/epilogue：707 标准 EH 序言、110 `__EH_prolog3*`/107 `__EH_epilog3`、38 `__SEH_prolog4`/36 `__SEH_epilog4`、1 inline | 由 03/06 保留正常帧；11 的相关 T 函数（`_setlocale`/`_printf`/`_fflush`/`__onexit`/`_flsall` 等）必须能运行 | 06 §3.1；`cost-eh` §9.1.2/§9.3 |
| SEH4 共享 cleanup（27/38 函数、33 个直接 call） | 保留正常代码/调用；只丢 filter/scope/handler 异常语义 | `cost-eh` §9.1.2；`seh-bridge` §1.9.7 |
| 启动 `_InitBadAllocException`/`__ExceptionPtr` 对象模型 | **T（`StartupExceptionPtrRoute::Keep`，默认）** 或显式 `Stub`（需 08/11 等价物/`ExceptionPtrStubUnproven`）；不能无操作忽略；不读 PTD；失败抛→06 终止 | `cost-eh` §9.2/§9.3；`rtti-exception` §1.4；A13/A23 |
| 正常 RTTI：`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` | **T**；正常 Live2D 路径；`___TypeMatch` 为 R(08)；失败 throw（`bad_typeid`/`bad_cast`）→ 06 终止；不生成 host RTTI | `rtti-exception` §0/§5；`cost-eh` §9.2 |
| stdio/locale：`_setlocale`/`_printf`/`_fflush`/`_fclose`/`__write`/`__commit`/`__close`/`__lseeki64`/`__fcloseall`/`_raise`/`__setmbcp`/locale helpers | **T**；正常帧/清理 | `seh-bridge` §1.9.6；`cost-eh` §9.1.2 |
| 内存/字符串/格式化/分配：`_memcpy`/`_memcpy_0`/`_memset`（R）；`_sprintf_s`/`_vsprintf_s`/`_printf`/`_vsprintf_s`/`__vsnprintf*`（T，依赖 02 varargs）；`_malloc`/`_free`/`operator new`（T）；`_str*`/`_atoi`/`_rand`（T） | 保留正常路径；`_memcpy`/`_memset` 由 R（04 `mem::copy/fill`）；格式化 T 依赖 02 | `fp-persistent`；`abi-signature` §1.1.7；本文 §3.2.1/§3.12 |
| 数学/转换/fenv（M1）：`__CI*`/`_ceil...`/`__ftol2*`（由 09 `MathEntry` 投影为 R/F）；`__fpmath`/`__setdefaultprecision`（R(09) no-op）；`sub_4F110F`/`sub_4F1644`（T） | 保留正常 FP 路径；错误路径丢弃/终止；PC=64 窗口随 R/F 替换消失 | `fp-persistent` §1.6；`cost-eh` §9.1.1（FP helper 是正常路径）；A31 |
| RTTI/stdio/locale/FP 的 SEH4 正常帧 | 保留正常帧/清理；filter 语义 Stage 0 终止 | `cost-eh` §9.1 |
| PTD/TLS/FLS/线程：`__mtinit`/`__getptd*`/`__initptd`/`__freeptd`/`_freefls`/`__mtterm`；默认 profile 4 个 Fls* 导出（AbsentXp 显式）；FLS 回调；raw 线程懒 PTD；DSound feeder/WinMM 回调 | **T + 05/10 服务**；Stage 0 即做（05 主方案 A）；不共享 TLS；不丢 FLS callback | `tls-lifecycle` §1.6；05 §3.9/§3.12 |
| `_set_se_translator`/`_set_new_handler` 安装/复位 | **T**；写 guest PTD/`[0x55E3DC]`；Stage 0 不消费 translator/不调；不生成桥 | `seh-bridge` §1.3；07 §3.8 |
| `__security_init_cookie`/`__security_check_cookie`/`___report_gsfailure` | **T**；失败→07 终止；不把 host canary 当 guest | `cost-eh` §9.5 #10 |
| `__CxxThrowException` | **R(06) 的 Stage 0 终止桩**（函数级，覆盖 374）；正常退出 S0-6A/B | `cost-eh` §9.2/§9.3 |
| `__ArrayUnwind`/eh vector destructor/constructor iterator | **T**（正常清理保留）；异常语义由 06 | `cost-eh` §9.1.1/§9.1.2 |
| `__CxxUnhandledExceptionFilter` | **T**；Stage 0 不调用 guest UEF（07 终止）；完整集 07/10 可调 | 07 §3.8/§4.6 |
| `_setlocale`/`_printf`/`_fflush`/`___RTtypeid`/`___RTDynamicCast` 的 SEH4 帧 | 正常帧保留；filter 到 → 终止；`___set_fpsr_sse2` 在 M1 为 R(09)/不生成/帧消失（M2 T 带 AV/ILL filter） | `cost-eh` §9.5 #6；A17 |

#### 5.3.2 Stage 0 可延后 / 不生成

| 项 | Stage 0 | 完整集 |
|---|---|---|
| `__CxxThrowException` 的 host throw/类型匹配/copy/dtor/unwind | R(06) 终止桩；不匹配/不 copy/不展开 | R(06) host throw；`FindHandler`/`CallCatchBlock`/`___BuildCatchObject*`/`___DestructExceptionObject` 由 **06**（EH runtime）；`___TypeMatch` 由 **08**（`type_match`）；07 给 guest_dispatch_search/record（A6/A21/A22） |
| `___CxxFrameHandler3`/544 handler stubs/FuncInfo/TryBlockMap/HandlerType 执行 | 不生成；到达→终止 | 06 的 host EH 元数据映射；不生成 guest handler |
| SEH4 scope table/`0x4F1290`/`_EH4_*`/filter（`__XcptFilter`=11 T(full)） | 不生成/不调用；正常帧/cleanup 保留；`__XcptFilter` Stage 0 不生成 | 06 的 SEH4 T 路线；07 filter/搜索顺序；`0x4F1290` R(06)；`__XcptFilter` owner 11/09/06（A17） |
| `terminate`/`_inconsistency` | 06 终止合同；不生成 guest 版本 | R(06)；`terminate_handler` 由 06/11 PTD |
| `std::current_exception`/`_CurrentException`/`__ExceptionPtrCurrentException`/`_RethrowException` | R(08) 终止/不支持（正常 MPG 不进入）；启动对象模型 Keep（默认） | 08 条件路径（PPL/WMV/MP4 当前不支持）；若支持需 06 经 11 accessor 同步或 R(08)；G/H 才 `raise_cxx_from_record`（A32） |
| `__uncaught_exception`/`__CreateFrameInfo`/`__FindAndUnlinkFrame`（PTD `+0x90/+0x98`） | 若仍 T 需 06 经 11 accessor 同步；否则 R(06)/不生成；不得 stale | 06 按完整集同步/替换；08 不直接读 PTD |
| translator 桥（`_CallSETranslator`/FindHandlerForForeignException）/硬件 fault/`SE_Exception`/`catch(SE_Exception)` | 11：`_set_se_translator` T（只写 PTD）；`_CallSETranslator`/FindHandlerForForeignException **R(06)**（06 EH runtime；07 guest_dispatch_search/record）/不生成；硬件 fault 07 终止；不构造 `SE_Exception`/ER/CONTEXT | 07 的 translator/搜索/`SE_Exception`；06 的 foreign 路径；`_set_se_translator` T（A；仅 11 改 B 才 R(07)） |
| 数学错误路径：`__except1/2`/`__raise_exc_ex`/`__handle_exc`/`__87except`/`__set_fpsr_sse2` | M1 **R(09)/不生成**；若到达→trap/terminate；`___RTtypeid`/`___RTDynamicCast` 的 AV filter 丢弃（Stage 0）；`__XcptFilter` 不是数学错误 helper（T(full)/Stage 0 filter 丢弃） | 09/06/07 的 FP 异常/filter 语义；M2 才 T |
| 80-bit/`_strgtold12_l`/`__cfltcvt` 的 80-bit/CW | `_strgtold12_l` **R(09) 整链**（M17）；`__cfltcvt` 若仍有 80-bit/CW 由 09/03 处理；M1 不 T | 09 处理；R(09) 已定 |
| MF/`__beginthreadex`/`_threadstartex`/`_endthreadex`、ConcRT/UMS/计时器队列 | 05 C 档不支持（门控）；11 route 仍 T 但不执行 | 05/01/10 决定；MF 不支持 |
| `__CxxUnhandledExceptionFilter`/UEF 的 guest 调用 | 不调（07 终止）；T 函数存在但 UEF 不调用 | 07/10 调 guest UEF；T |
| 编译器/宿主 EH（生成函数 landing pad/展开） | 不需要（12 B8：Stage 0 生成 TU 关闭 host C++ EH；11 的 CRT T 代码/异常对象不依赖 host EH；`__CxxThrowException` R(06) 终止）；S0-6B 是显式单函数/TU 子配置（06 `NormalExitSpecialOverride`） | 完整集：可传播 guest 异常的生成函数不得 `-fno-exceptions`；12 的 `T-EH` 区分普通 Stage 0/S0-6B（A30） |

#### 5.3.3 `__CxxThrowException` 的函数本体 terminate（06）与 11 的替换关系

1. **函数级**：`__CxxThrowException`（0x4E8A6E）的 route 始终是 **R(06)**，不是 T。11 在 manifest 中登记该 EA/owner；Stage 0 的 `CrtEntry` 为 `stage0=Replace`，`host_symbol` = 06 的 Stage 0 terminate 入口；完整集同，但 06 的入口是 host throw。
2. **覆盖**：374 个直接 call（288 visible + 86 hidden：85 FUNCTION + 1 CHUNK；330 typed + 44 rethrow；4 dual-use）因目标 EA 命中而覆盖；02 的函数表/间接调用也映射到 06 入口。**不逐 call 点改**（隐藏/共享 chunk 最容易漏；`eh-patterns` §0）。
3. **不生成 guest 函数体**：`__CxxThrowException` 的 guest body 会调 `RaiseException(0xE06D7363)`（0x4E8AB0）；R 后不生成；`RaiseException` 的 4 个 IAT 点中只有属于 guest EH/FP 的路径在完整集/09 保留时才会被 T 代码调用；Stage 0 这些路径按 07 终止。
4. **正常退出（A12/A30）**：06 的 S0-6A（全终止）或 S0-6B（06 `NormalExitSpecialOverride`，11 `CrtCallOverride` 引用）；11 的 `__CxxThrowException` 函数级 route 不变；S0-6B 是 **call-site override**，不是函数 route 改动，并且只是显式的单函数/TU 子配置（12 B8 普通 Stage0 TU 关闭 host C++ EH；11 的 T 代码/异常对象不依赖 host EH；完整集可传播 guest 异常的 T 函数不得 `-fno-exceptions`；12 的 `T-EH` 区分）；06/03 验证清理/`_WinMain` 清理段/`_set_se_translator(0)`/`_set_new_handler(0)`。
5. **完整集**：06 的 host throw/catch 处理 `Command_Exit_Exception`（不是 11 的特殊路径）；`__CxxThrowException` 的 R 入口接收 guest `obj`/`ti`；不把 host 异常对象写进 guest。
6. **与 06 的待确认**：`CrtRoute` 三值↔五值映射（A21 已定；06 只存三值）；`terminate`/`_inconsistency` T vs R；`__CxxUnhandledExceptionFilter`/UEF；`StartupExceptionPtrRoute`（Keep/Stub）；PTD 经 11 accessor；`__CxxThrowException` 的 `address_taken_ok`/函数表；`CrtCallOverride` 引用 06 `NormalExitSpecialOverride`。

#### 5.3.4 SEH4 owner 路线（与 06 的 T/R/A）

| 路线 | 含义 | 11 当前建议 | 代价/依据 |
|---|---|---|---|
| **T** | 翻译 owner 的函数体；06 处理 SEH4 帧/filter/cleanup（Stage 0 保正常帧/cleanup、丢 filter；完整集按 06 的 SEH4 语义） | **默认**（11-D8） | 39 帧都是 CRT/STL/ConcRT；正常 cleanup/帧不能删；`_setlocale`/`_printf`/`_fflush`/`_flsall`/`__onexit`/RTTI 等都 T；06 的 Stage 0/full 已按此设计；不新增整套替换 |
| **R** | 用 host 等价实现替换 owner（连同其 SEH4 帧），实现要承接 filter/cleanup/正常行为 | **不默认**；仅未来按 owner 逐个裁定（如某个 SEH4 帧阻止 T） | `cost-eh` 估算“在 A1 上再替换 39 个 SEH4 帧所属 CRT 函数 = 额外 30–70 人日”；若做，06 §3.9/11 必须重新审定 filter/cleanup/正常语义；不能只替换函数体而丢 cleanup |
| **A** | owner 不翻译/不替换；入口终止 | **不默认**；仅当某 owner 明确不支持且不可达时 | 正常路径可达的 owner（`_setlocale`/`_printf`/`_fflush`/RTTI 等）不能 A；会改变正常行为 |

- **SEH4 owner 的 T** 与 11 的 T 函数表一致；11 的 manifest 不必为每个 owner 加条目（默认 T），但需要 06 的 `Seh4FramePlan`/`Stage0Manifest` 覆盖；若 06 未来选 R 的 owner，11 需在 manifest 建 R 条目并写 `host_symbol`/`owner`/`abi`，并验证正常/异常/cleanup 全部行为；本设计不预先为 39 帧建 R。
- **SEH4 filter 的 4 个 AV/ILL 直接捕**（`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage`）与 `__XcptFilter` FP 映射：属于 06/07 的 filter/搜索；Stage 0 filter 丢弃→终止；完整集 06/07。11 的 route 不把这些函数改成 R（除 `__IsNonwritableInCurrentImage` 的 R(06) 与 `___set_fpsr_sse2` 的 M1 R(09)）。
- **`__CxxThrowException` 的 SEH4 清理接缝**（`0x4F1290` 的 `0xE06D7363` → `___DestructExceptionObject`）：06 的 host SEH4；R(06) 的 `0x4F1290` 不生成；Stage 0 不执行异常路径。

#### 5.3.5 Stage 0 的“不能静默”清单

- 启动 `exception_ptr` 不能在“无操作”下忽略（A 或 B 显式；B 登记差异）。
- SEH4 共享 cleanup 33 个直接 call 不能删；`__SEH_prolog4`/`__SEH_epilog4` 的正常帧/寄存器/EBP 负偏移范围不能丢（`_setlocale`/`_printf` 的帧大小不是 helper 参数；`cost-eh` §9.1.2）。
- `__CxxThrowException` 的 374 个 call 不能只覆盖 visible。
- `__except1/2` 不是 SEH4 filter；M1 不生成（若数学 R），M2 必须保留为 FP 数学 helper；不要把它当 filter 删。
- 正常退出不能在没有 S0-6 决定的情况下“默认正常”；记录 0x4123C4 的后果。
- `__uncaught_exception`/current_exception 不能留 T 而不维护 PTD；显式 R/不生成/同步。
- 不能把 `_set_se_translator`/`_set_new_handler` 的安装变成异常/终止；它们是正常 T 代码。
- 不能把 FLS callback 丢掉/把 PTD 搬家而不改 05/07/10 的接口。

---

## 6. 验证 / 观测

### 6.1 原则

- **不设独立 oracle**（D6）；**不做完全一致状态比较**；后续主要通过**存档跑已知测试路径**；不把窗口/画面“看起来对”当语义证明（06 §6.1 同样）。
- 不构造/修改 `saves/`；运行用复制/私有 `--appdata`（AGENTS §9；05/06）。
- 不默认全量跑测试（AGENTS §18）；11 的验证是**改动面**的具名回归/probe；12 注册到相应档位。
- 11 的单元探针用于**合同/标准语义**（不是“用旧实现当 oracle”）；旧实现/旧原型只作素材和测试向量来源，不作为需求。
- **两端各自跑**（win x64/macOS arm64）；不能从一端的结果推另一端（D1；`stack-arena`/`fp-persistent` 的教训）。
- 不把“构建成功/链接成功”当语义已验证；也不把“N/N 全绿”当没跑该跑的（AGENTS §18）。
- 实验/读数写入 `docs/03-emulator/` 或需求/缺陷（按仓库口径）；不在本设计伪造读数。

### 6.2 构建期自检（默认门禁/构建失败）

1. **manifest/route 完整性**：每个 02 函数入口有 resolved route（默认 T 或显式）；所有 R/F/S/Abort 条目有 owner/host_symbol/abi/abi_id/stage0/evidence；**`HostVarargs`/host-varargs 表标记与 `wsprintfA` 68 点一致**；无冲突/重复；PE sha pin；`ModuleScope` 内需要 03 body 的模块无 manifest → 拒绝；shim-only/范围外不要求 11 manifest（A29）。
2. **覆盖**：`__CxxThrowException` 的 374 个直接 call（含 hidden/dual-use）目标全部命中 R(06) 或显式 override；`___CxxFrameHandler3`/handler stubs/funclets 不是正常函数入口；`0x4F1290`/`_EH4_*` 不生成；R 函数体无中段入口。
3. **ABI 校验**：每个 call site 与 `CrtCallRequirement` 一致（ST0/EDX:EAX/guest varargs/`va_list`/`g32 arg_area`）；guest T `_sprintf_s`/`_printf` 走 guest `arg_area`；`_vsprintf_s` 第 4 参是 guest `va_list`；`wsprintfA` 68 点必须是 **host-varargs**：生成调用点把 guest 4 字节槽作为 host `u32`（64-bit/double 两槽），函数表 `host-varargs`、不能固定 `InvokerFn`，`FormatService` 接受 host 槽读取器/`va_list`；**`_sprintf_s`/`_printf` 的 T vs R/F 未决，不强制选择**；`_modf`/`_frexp` out 是 guest EA；`__ftol2` 需要 EDX:EAX 的调用点有 I64Ret；不把 `__ftol2_sse` 当普通 3 参 cdecl。
4. **取址/表**：R/F 非 Normal ABI 的函数无取址/数据引用（或 manifest 允许且 02 有映射）；`_memcpy`/`_memcpy_0`/`_memset` chunk 不作为函数入口；`__CxxThrowException` 的取址（若有）映射到 06 入口。
5. **状态约束**：R/F 的 `needs_guest_ptd`/`needs_guest_heap` 为 false；`_malloc`/`_free`/`operator new` 等是 T；`_sprintf_s`/`_printf` **当前 T 主/R 备、T vs R/F 未决**（T 与 02/03 `g32 arg_area`/`va_list` 匹配；R/F 用 host-varargs）；`wsprintfA` 68 点 host-varargs/static T1；`_strgtold12_l` 整链 R(09)（M17）；80-bit 不生成/T 需 M3。
6. **Stage 0**：Stage 0 配置不引用完整集专属 R（`current_exception` host 实现等）；正常路径的 T 集合覆盖 `__cinit`/`doexit`/stdio/locale/allocator/string/format/math/RTTI/PTD/TLS/FLS/`_set_se_translator`/new_handler/`__security`/startup exception_ptr；SEH4 正常帧/cleanup 保留（33 call 不丢）；正常退出 override 只在 0x4123C4。
7. **PTD/TLS/FLS 一致**：PTD 布局/owner/offset 符合 §4.4（PTD 归 11/accessor；A9）；`+0x80` A（07 已选；仅 11 改 B）；`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 06/07 经 accessor（08 不直接）；默认 profile 4 个 Fls* 导出/回调（AbsentXp 显式）；`_threadstartex` 不复制 `+0x80`；`GetLastError` per-thread；`_freefls` T；不 host 指针。
8. **接口检查**：R/F 的 host 入口无 host 指针/容器/host 异常/`long double` 对外；**A7 host-varargs 例外**的 R/F/S host 入口（`wsprintfA` 等）允许 host C++ `...`，但只能是 host 4 字节槽→host `u32`/host `va_list`，不得把 host `va_list` 写进 guest；`wsprintfA` 是 S（不是 T/R）；`_sprintf_s` 不是 S；所有 IAT 是 S；`_sprintf_s`/`wsprintfA` 不混用；`wsprintfA` 的 FormatService 输入是 host 读取器/`va_list`，不是 guest `arg_area`。
9. **诊断**：未支持的 helper 形状/缺失 owner/varargs/`flags_cross_function`/fenv M1 违规 → 构建失败；诊断含 EA/函数/原因/报告锚；不静默。
10. **读数**：构建输出 route 摘要（T/R/F/S/Abort 计数）、math policy（M1 主/M2 选项、R/F）、FLS path（默认 Present/AbsentXp 显式）、Stage0/full、PTD translator A（07 已选）；**一次性**，不作为门禁数字（不硬编码 7/16/9 等；从 PE/代码读数）。
11. **编译合同（A30/L6）**：`-ffp-contract=off`/MSVC 等价（检查汇编/`fmadd`）、禁 fast-math、host `long double` 8 断言、无 `<emmintrin.h>` 在 arm64 依赖；**Stage 0 生成 TU 关闭 host C++ EH（12 B8；11 的 T 代码/异常对象不依赖 host EH）；S0-6B 是显式单函数/TU 子配置；Full/可传播 guest 异常的 T 函数不得 `-fno-exceptions`**；host 异常在 R/F/shim 边界隔离；12 的 `T-EH` 区分普通 Stage 0/S0-6B，`T-FP` 覆盖 helper/runtime（L6）；由 12 检查。
12. **A33/T4 审批**：11 的 `CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 不是 T4 批准，不生成/批准 T4；`wsprintfA` 68 点按 T1（无 T4）；`_sprintf_s`/`_printf` 若选 R/F 的未批准 T4 站点由 12 构建失败；批准清单/类型由 02/03/12。

### 6.3 单元/局部探针（按家族；12 注册）

| 家族 | 探针/判据 | 备注 |
|---|---|---|
| 内存 kernel R | `_memcpy`（非重叠 copy）、`_memmove`（重叠前/后向）、`_memset`：0 长度、dst==src、末端字节、返回值 dst、任意 arena 偏移、未提交页→04/07 fault（不 host 崩溃）、不读 PTD；`_memcpy` 的重叠 UB 不作为必须复现的行为 | 用 04 canonical `mem::copy/move/fill`；与标准 copy/move/fill 语义对照（不是旧实现 oracle）；`_memcpy_0` 同；`_memset` 不再有 SSE2 路径；A26/A19 |
| 数学/转换 R(09) | in-range `__ftol2_sse` 向零（2.5→2、-2.5→-2、2^31-1、2^31 边界）；`__ftol2` i64；NaN/±inf/越界按 09 策略（不 host UB）；`__CIsqrt` 特殊值（±0、±inf、NaN、subnormal、负值→NaN）；`_modf`/`_frexp` 的 guest out 指针；不写 guest errno（M1 默认）；无 host 异常 | 测试向量可引 `prototype/system-lib` 的截断/sqrt 向量（只作素材）；不引 host `(int)`/libm 当 oracle；M2 另测 |
| fenv M1 | `__cinit`/`__fpmath` R 不产生 x87 CW/状态；`__ftol2_sse`/`_memcpy`/`_memset` 不读 `[0x55F2E8]` 分支；`[0x55F2E8]/[0x55F2E4]` 由 T 初始化器写法正确；PC=64 窗口不生成 | 不运行 `_control87`/公共 fenv（不存在） |
| 格式化/变参 | `_sprintf_s`/`_printf` 当前 T（02 `g32 arg_area`）或 R/F（host-varargs，未决）：`%d/%s/%c/%x/%u`、`%I64`、`%C/%S`、CP932、size/无效参数/返回 -1（`_sprintf_s`）；`_vsprintf_s` 显式 guest va_list；`__vsnprintf*`；`_printf`；`wsprintfA`（10）**68 点 host-varargs**/1024 字符/返回/`%n` 政策/`FormatService` host 读取器 | 不拿 host `snprintf` 当 oracle；`wsprintfA` 与 `_sprintf_s` 的语义差异用例；不把旧 shim 4096 当 guest 合同；10 强制调 11 `FormatService`（host 读取器）；`wsprintfA` 68 点 static T1、无 T4 |
| PTD/TLS/FLS | 主 + DSound feeder + WinMM 回调：各自 TLS/FLS 值/PTD；`__mtinit` 走 FLS（4 导出存在）；`_freefls` 在线程退出执行、释放 PTD；raw 线程懒 PTD；不共享；`GetLastError` per-thread；`_threadstartex` 不复制 translator；`GetProcAddress` 4 个 Fls* 的答案 | 05 的服务；11 的 T；旧 AOT 的共享/丢回调是反例，不作判据 |
| translator/PTD `+0x80` | `_set_se_translator` 安装（0x4122CE）/复位（0x41389C）/返回旧值；main=0x4539B0（A，07 已选；仅 11 改 B）；worker 默认 0；Stage 0 不调；完整集 07 经 11 accessor 读；`_CallSETranslator`/FindHandler 不生成/或 R(06) | 07 的搜索/构造 `SE_Exception` 由 07；06 EH runtime；11 只 T `_set_se_translator` |
| 启动/退出 | 7 C/16 C++ 顺序、`__initterm_e` 早停（非 0）、atexit 链/前终止表、`doexit`/`_exit`/`ExitProcess`；启动 `_InitBadAllocException`/退出 atexit 0x51C423；`_set_se_translator(0)`/`_set_new_handler(0)` 在正常退出清理；`__security` cookie 初始化/检查；正常退出 S0-6A/B | 不硬编码 7/16/9；从 guest 代码/01 的 manifest；Stage 0 若含退出需验证 S0-6 决定 |
| SEH4 正常路径 | `_setlocale`/`_printf`/`_fflush`/`__onexit`/`_flsall`/`_fclose`/`__write`/`__commit`/`__close`/`__lseeki64`/`__fcloseall` 的正常清理/帧；27/38 的 33 个 cleanup call 正常执行；`___tmainCRTStartup` 帧正常；`__ArrayUnwind`/vector 正常 | Stage 0 只保正常帧/cleanup；filter/scope 不生成；完整集 06 的 SEH4 |
| EH 替换 | 注入 `__CxxThrowException`（含 hidden/CHUNK/dual-use/共享 call）→ Stage 0 06 终止；完整集 06 host throw/catch；`__CxxThrowException` 函数体不生成；`___CxxFrameHandler3`/`FindHandler` 不生成；`__ArrayUnwind` 正常 T；`__BuildCatchObject`/`__DestructExceptionObject` R(06)；`___TypeMatch` R(08)；`std::current_exception` 终止/不支持 | 06 的探针（EH runtime）；08 `type_match`；11 验证 route/覆盖；不把旧 SEH 状态机当判据 |
| RTTI/STL | Live2D 正常 draw 路径 `___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`；`type_info::name` 不存在；`what()` guest；`std::string`/`vector`/`exception` guest 布局；`__ExceptionPtr` 启动/退出；`current_exception` 只 PPL（正常 0） | 08 的探针；11 的 T/R route；不 host RTTI/容器 |
| 目标 platform | 两端分别跑上述；`va_list`/host ABI 差异（win x64/MSVC vs Apple arm64）在格式化/varargs；`wsprintfA` 编码 | 不互相推断 |

### 6.4 已知路径 / 存档验证

- 用现有**已知测试路径**（存档/启动→标题→读档→固定操作）跑：11 的判据是**正常路径不因 CRT/STL route 而崩/终止/下错栈**、期望的 CRT 行为（stdio/locale/格式化/内存/数学/RTTI）成立、FLS/PTD 生命周期正常、Stage 0 终止桩只在异常路径触发；**不做**逐位状态比较。
- 路径若含正常退出（关闭窗口/`Command_Exit_Exception`）：验证 06 的 S0-6 选择（A 终止 vs B 特判）；若 Stage 0 选 A，必须在测试记录里写“退出即终止”的偏差，不能用“进程消失”当正常退出。
- 错误路径（BMP/AGF/异常/硬件 fault）通常不在正常测试触发；用 06/07 的注入探针（不依赖游戏错误触发）验证终止/route；静态不可达不当作证明。
- 两端各跑已知路径；不把 macOS 结果推给 win x64，反之亦然；不构造/修改 `saves/`；用私有 `--appdata`。
- 旧实现/旧原型/旧 AOT 只作对照素材；不是验收 oracle。

### 6.5 观测 / 日志口径

- **一次性启动读数**（由 12 控制格式；不许周期性）：`crt routes: T/R/F/S/Abort` 计数、math policy（M1 主/M2 选项、R/F、`IsProcessorFeaturePresent(10)` 值）、FLS path（默认 Present/AbsentXp 显式）、PTD translator A（07 已选）、Stage0/full、manifest sha/pin、`StartupExceptionPtrRoute`（Keep/Stub）、`__CxxThrowException` R(06) 覆盖状态。读数不写进 README/文档状态表；在运行日志/需求/缺陷里。
- **诊断/终止日志**：`mode(stage0|full) crt_abort=<symbol> ea=... owner=... abi=... thread=... call_ea=... reason=...`；按 06/07/12 的统一格式/退出码；不能静默/不能环状。
- **不默认日志**：每次 CRT 调用/每次内存 kernel/每次 FLS 调用的 trace 不允许在默认档（AGENTS §12.8）；需要时由 12 的 opt-in 开关（不是 11 的设计）。
- 观测不能改变 guest 语义；不把宿主/TLS/闭包等诊断字段写进 guest 对象。
- 本轮只做设计；不构建/不跑读数；上述为 12 的接入点。

### 6.6 需要的两端实验（从报告继承；不在本设计伪造结果）

- **varargs/T**：02 的 guest 变参/`va_list` 形状在 win x64/macOS arm64 两个 host ABI 上生成并跑 `_sprintf_s`/`_vsprintf_s`/`_printf` 的探针；若 T 不可行或决定 R/F，R/F 的 host-varargs（guest 4 字节槽→host `u32`；64-bit/double 两槽）与 `FormatService` host 读取器也要两端验证；`_vsprintf_s` 仍 guest `va_list`。
- **数学 R/F**：若 09 选 F，做 win/Mac 的 host libm 值 sweep/已知向量对比（记录差异；不是 oracle）；若 R-single，验证两端同一值；`-ffp-contract=off`/FMA 汇编检查；`long double` 8。
- **PTD/TLS/FLS**：主+DSound+WinMM 线程；`__mtinit` 是否走 FLS（4 导出）；`_freefls` 回调执行；raw 线程懒 PTD；translator 默认 0；`GetLastError` per-thread；不共享；两端各跑。
- **启动/退出**：`_InitBadAllocException`/`atexit`/`doexit`/`ExitProcess`；S0-6A/B；`_set_se_translator(0)`/`_set_new_handler(0)`；`__security`；两端。
- **SEH4 owner T**：`_setlocale`/`_printf`/`_fflush`/`__onexit`/`_flsall` 等的正常帧/cleanup；06 的 Stage 0/full；两端。
- **EH R(06)**：`__CxxThrowException` 函数级覆盖 hidden/dual-use；`__CxxFrameHandler3` 不生成；`__ArrayUnwind`/vector；Stage 0 终止；完整集 host throw；两端。
- **RTTI/STL**：Live2D 正常路径；`type_info::name` 不存在；`what()`；`std::string`/`vector` 布局；`exception_ptr` 启动；`current_exception` PPL 条件；两端。
- **`wsprintfA`/`_sprintf_s`**：格式/编码/返回/size/`%n`/1024；两端；10 的 `wsprintfA` host-varargs 强制调用 11 `FormatService`（host 槽读取器/`va_list`）；`_sprintf_s`/`_printf` T 不调用、R/F 可复用 host-varargs（T vs R/F 未决）；`_vsprintf_s` guest `va_list`；A7/A24。
- **host 异常/fault 边界**：R/F 内 host 异常/fault 不进入 guest catch；两端。
- **`_strgtold12_l`/80-bit**：整链 R(09)（M17；M1 不 T）；locale/errno/边界两端；`__cfltcvt` 的 80-bit/CW 另列待核。
- 以上实验的结果写回 11/09/06/05/10/12 的设计复核/需求；不是本设计中的读数。

---

## 7. 复用评估（`apps/emulator-lift` 与旧文档）

> 口径（D10）：旧实现只是**素材**；每一条复用都要按新方案重新论证；旧实现依赖不作为新方案前提或需求来源。
> 旧代码的“现在是什么”以代码/注释为准（2026-12-17 只读查看）；不把旧假设继承为合同。

### 7.1 可复用/可参考候选（按新方案重新论证）

| 旧文件/符号 | 旧行为（已核/只读） | 在新 11 中的用途/复用方式 | 必须改造 / 不继承 |
|---|---|---|---|
| `src/win32-shim/kernel32_error_tls.cpp`：`shimTlsAlloc/TlsFree/TlsGetValue/TlsSetValue`、`Fls*`（同 TLS 实现）、`EncodePointer/DecodePointer`（恒等）、`cpu.shim.last_error` | TLS/FLS 值放在 **guest TEB+0x2C 数组**；分配位图寄居 guest 页 `array_ea+0x100`；**FlsAlloc callback 丢弃**、无 per-thread teardown；Fls* 当 TLS；`last_error` 每 Machine；Encode/Decode 恒等；TLS 槽/位图进程级 | **素材给 05/10**：TLS/FLS 的槽/失败值/last-error 语义、`__mtinit` 的 4 个 Fls* 动态解析对象、Encode/Decode 的句柄往返；**11 的 T 代码**（`__mtinit`/`__getptd*`/`_freefls`）需要 10 的 API 表面/05 的服务 | 不继承：FLS callback 丢弃、无 per-thread teardown、TLS 数组共享、TLS 真值放 guest TEB、Fls=TLS、last_error 每 Machine、Encode=恒等作为“不需要 cookie”的依据（恒等可作为 10 的实现选择，但需按 10/07 重新论证） |
| `src/win32-shim/kernel32_string.cpp`：`wsprintfA`（cdecl varargs）、CP932、`%` 扫描、`%n` abort、旧 4096 输出护栏、`Conv::Varargs`/`ShimCall::u32(i)` 从 guest 栈读参 | **68 个可见点（61 direct + 7 IAT）**（本文/`abi-signature`）；输出无 size 参数；旧 shim 的 `Conv`/`ShimCall` 是旧 ABI；没有 `_sprintf_s` 实现 | **素材给 10**：`wsprintfA` 的 format 方言/CP932/`%` 规则/边界（4096 是旧实现护栏，非 guest 合同；**1024 文档上限**）；**10 必须调用 11 `FormatService`**（A24）；`wsprintfA` 为 **host C++ 变参**（A7 例外）；`_sprintf_s` 当前 T 主/R 备、**T vs R/F 未决**（T 不从此移植） | 不继承：旧 `Conv::Varargs`/`ShimCall::u32(i)` 从 guest 栈读参、旧 guest 栈形态、旧 4096 作为 guest 语义、把 `wsprintfA` 当 11 CRT、10 自写 formatter；new 10 host-varargs/02 ABI；`wsprintfA` route 仍 S |
| `src/win32-shim/kernel32_bootstrap.cpp`：启动/堆/io/env/locale 的 shim、`shimRaiseException`/`shimRtlUnwind`（旧 guest SEH 状态机） | 启动路径 shim 语义（`HeapSetInformation` 等）；`RaiseException`/`RtlUnwind` 只搬参数交旧 `Seh`；旧 guest SEH 链 | **素材给 10**：启动路径 Win32 API 的参数/返回/失败语义；`HeapSetInformation`/`HeapCreate` 等；`_ioinit`/`_setenvp`/`_setlocale` 的 shim 需求；**不用于 11 的 route** | 不继承：旧 guest SEH 状态机、`RtlUnwind` 不实现、旧 `Sha`/`kSeh*`；`RaiseException`/`RtlUnwind` 是 S（10/07），11 不实现；Stage 0 终止 |
| `src/win32-shim/kernel32_sync.cpp` | `CreateThread` 伪线程、`_beginthreadex` IAT 未实现、等待不阻塞/单线程假设、`ExitThread` unimplemented | 不用于 11；05 真线程/10 API 的对比素材（旧假设的反例） | 不继承：伪线程/单线程/共享令牌、`_beginthreadex`=unimplemented；`__beginthreadex` 是 guest 静态 T，不是 IAT shim |
| `src/win32-shim/kernel32_mem.cpp`：HeapAlloc/HeapFree/VirtualAlloc 等 | guest 堆的 Win32 表面；旧实现 | 素材给 04/10；11 的 `_malloc` T 只调 API；11 不实现堆 | 不继承：旧 `GuestHeap` 的“唯一底层”作为 11 的 route 依据；04 的 heap 接口为准 |
| `src/core/heap.h/.cpp`：`GuestHeap`（first-fit、8 字节对齐、块头/越界/double free 响亮） | 旧 guest 堆 | 素材给 04；11 的 allocator T 走 guest 堆；**11 不把 GuestHeap 搬进 R** | 不继承：旧 heap 作为 11 的 R 分配器；04 的 arena/handle/fault 合同 |
| `src/core/memory.cpp`：`vectoredHandler`/`segvHandler`/`guestFault`/`hostFault`（旧只诊断 `_Exit(3/4)`） | VEH/信号只诊断；guest/host 分类；零分配/`_Exit` 诊断纪律 | 素材给 07；11 的 R 内存 kernel 遇 fault 走 04/07；旧诊断字段/退出码可作 07 的参考 | 不继承：VEH 只诊断、`_Exit(3)`、guest fault 不恢复；Stage 0 最小终止由 07 |
| `src/core/seh.h/.cpp`：`Seh` 状态机/`RaiseException`/`RtlUnwind`、ER/CONTEXT 布局 0x50/0x2CC | 旧 AOT 让 guest 执行自己的 EH runtime；宿主只做两个 OS 原语；不解析 FuncInfo/TryBlockMap/HandlerType | 素材给 06/07（布局/诊断/反证）；**11 的路线是构建期 06 解析 + host EH**，不是旧状态机 | 不继承：旧 guest EH runtime、`fs:0` 链/RtlUnwind、beginRaise 嵌套限制、旧 `pRN+8` 当 FuncInfo（反证：state 不是 FuncInfo）；Stage 0 不维护 guest SEH |
| `src/aot/fpu_bridge.h/.cpp`、`src/aot/exec_fpu.cpp` | D49 的 per-thread x87 值/状态模型（`X87Val=double`，CW/status 位可读写/部分；`x87ToI32/I64`、`x87Rem` 等）；`%st` 类状态由执行器维护 | 素材给 09/03：x87 值语义/转换/比较/特殊指令的测试向量；**11 的数学 R 入口**可用其值语义作参考（不是接口） | 不继承：per-thread CW/status/MXCSR（M1 无）、`%st`/canonical/`X86` 状态、`lift_x87_*` 接口；PC/RC 模型；旧 `__ftol2` 处理；M1 的 47/3 由 09/03 的 helper 而非旧状态 |
| `src/aot/guest_copy.h`、`rep_bulk.h`、`exec_string.cpp` | 分块/方向拷贝、`rep` 语义、DF/SSE2 的 guest 实现；`copyForward/Backward` 的等价性前提 | 素材给 03/04：字符串/`rep`/重叠语义的参考；**11 的 R `_memcpy`/`_memmove`/`_memset` 用 04 `mem::copy/move/fill`**，不直接复用旧 `X86` 接口 | 不继承：旧 `X86`/`GuestMemory`/DF 状态模型、旧 `lift_rep_bulk` 入口、旧 `_memcpy` host `memmove` 的“异常页交 host”裁决；新 04/07 fault 合同 |
| `src/aot/lift_abi.cpp`、`src/gen/lift_gen_emit.cpp` 的 intrinsic 入口、`aot/intrinsics.txt`、`docs/03-emulator/aot-intrinsics.md` | 旧构建期 `_memcpy` 单 EA 内建：LLVM `llvm.memmove`、`EAX=dst`、`ESP+=4`、`resume`；表只含 `_memcpy`@0x4E74B0；读数为 2.3M 次/2.5s、avg 4.39 B；**旧“未提交页交 host”裁决** | **先例**（构建期表+pin+生成期决定；`_memcpy` 的语义/重叠/dst 返回/性能量级）；**11 的 route manifest 比它大**（R/F/S/ST0/varargs/EH），不是把 `intrinsics.txt` 改名；旧 `_memcpy` 的 `EAX/ESP/resume` 是旧 guest 栈模型，新方案无 guest 栈 | 不继承：旧 LLVM IR 发射形状/`resume`/`ESP+=4`/`lift_intrinsic`、单一 `_memcpy` 表、旧 native override（已删）、旧“异常页交 host”、旧 `gate/do`；新 route 表按 `CrtEntry`/02 函数表/04 `mem::copy/move/fill`；**不能**把 manifest 当运行期 EA→宿主函数指针的 native override |
| `src/gen/lift_iat.h`/`src/win32-shim/register.*`/`src/core/shims.h` 的 `Conv {Stdcall,Cdecl,Varargs}`、`ShimCall::u32(i)` | 旧 IAT 表/`Conv` 三值/从 guest 栈读参/旧 `ShimDef` | 素材给 02/10：IAT 绑定/参数读取/varargs 的经验；`wsprintfA` 的 varargs 形态（`Conv::Varargs`） | 不继承：旧 `Conv` 三值作为完整 ABI、`ShimCall::u32(i)` 读 guest 栈、`lift_iat` 清栈；新 02 的 ABI/02/10 参数块 |
| `src/core/host_encoding.cpp`/`cp932.cpp`/`cp932_table.h`、`src/win32-shim/kernel32_string.cpp` 的 CP932 表 | CP932↔UTF-16/UTF-8 映射/表；旧 `wsprintfA` 使用 | **素材给 10/11**：`wsprintfA` 与 `_sprintf_s`/`_printf` 的 CP932 格式/宽窄转换；11 的 `FormatService` 内核可调 10 的 codepage 服务（A24；强制）；不依赖 host locale | 不继承：旧 `Conv`/旧 shim 参数读取；11 的 T `_sprintf_s` 用 guest CRT 自己的表/Shim；host locale 不代替 CP932 |
| `src/ui/guest_string.*`、`src/entry/run_app.cpp`（`wsprintfA` 错误对话路径） | guest 字符串/旧引擎的错误路径调用 `wsprintfA`/`MessageBoxA`；`operator new`→`HeapAlloc` 等观察 | 素材给 10/01/11：错误路径/`wsprintfA` 的使用场景；不用于 11 的 route | 不继承：旧 `guest_string` 的容器/分配策略、旧 AOT 宿主路径；新 STL/T 布局 |
| `src/win32-obj/winmm_timers.cpp`、`src/host/audio.cpp`、`src/aot/aot_winmm.cpp`、`src/win32-obj/winmm_*` | 旧 winmm 线程/第二上下文/音频 feeder（真线程/伪线程混合）；TLS 共享/第二数组 | 素材给 05/10；11 只涉及 `__mtinit`/FLS/PTD 的 T 代码在线程中的运行；不把 winmm 线程当 11 的 route | 不继承：旧 TLS 共享/第二上下文语义（05 已改 per-thread）、旧 winmm 回调堆栈（05 §3.8 新设计） |
| `src/core/x86.h` 的 `last_error`（每 Machine） | 旧 per-Machine last-error | 素材给 05/10；新 per-thread | 不继承：旧 per-Machine/共享 last-error |
| `docs/03-emulator/aot-function-abi-design.md` | 旧 ABI 事实（EDX:EAX/ST0/varargs/清栈/sret 未确认等）；旧“运行期解析 FuncInfo/TryBlockMap/HandlerType 是非目标”；旧 D-ABI/U-ABI/%st/canonical | 素材给 02/06/11：ABI 事实/反例（`retn imm` 在 EH handler 中不是调用约定；`pRN+8` state 不是 FuncInfo；ST0 是 A 类）；**不是 11 的需求/前提** | 不继承：旧 ABI/状态机/派发表/`%st`/canonical；旧“不解析 FuncInfo”是旧立场；新方案 06 构建期解析、host EH；旧 `_set_se_translator`/PTD 模型不存在 |
| `docs/thread-model-feasibility.md`、`apps/emulator-lift/docs/thread-model-feasibility.md` | 旧单线程/共享 TLS/伪线程模型；旧“TLS 值数组进程一份” | 素材给 05：旧问题清单/反例；不用于 11 | 不继承：共享 TLS/伪线程/单令牌/进程级 PTD |
| `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/system-lib/REPORT.md`（以及 `src/guest_rt`/`lifted_crt` 的手工 lowering，如报告所记） | 4G arena、function table/coverage、`__ftol2_sse` SSE2 截断、`__CIsqrt` host sqrt、`_memset`/`_malloc`/`_free`/`operator new`/`_set_new_handler` 的手工原型；测试向量（30 个 ftol 值、14 个 sqrt 位型、208 个 memset 用例、135 断言） | **可行性证据 + 测试向量素材**：`*_sse`/`__CIsqrt` 可替为 host double helper；`_memcpy`/`_memset` R 可减少 guest SSE2；`operator new`/`_set_new_handler` 需要 guest 堆/函数表/Encode/Decode；4G arena/句柄；函数表/ABI tag | 不继承：原型的 **OS 宿主机栈**（新 05 是 arena）、`GuestHeap`/bump allocator、`_memset` 的 SSE2 手工路径（新 R 直接 `mem::fill`）、`__ftol2` 仅 32 位/stub、`__CIsqrt` 只按 host sqrt（09 语义/错误路径另定）、`EncodePointer` 恒等、`IsProcessorFeaturePresent` 由原型 shim 复现（新 09/10）；原型代码不入仓库、不是需求 |
| `prototype/eh-seh`（`.tmp`，未入库） | T7 的合成 `_EXCEPTION_POINTERS`/translator/`SE_Exception` 68/68 断言；单线程、无真实 fault/SEH4 | **只作 07/06 的可行性素材**；11 的 `_set_se_translator` T/`__CxxThrowException` R(06) 的接口参考；不能证明硬件 fault/线程/顺序 | 不继承：合成分派路径/单线程；不用于 11 的 route/Stage 0；07 的 P0 才验证真实 fault |
| 旧测试 `tests/seh*.cpp`、`tests/fpu*`、TLS/winmm 测试、`docs/03-emulator/*` 旧读数 | 旧 `X86`/guest SEH/FP/TLS/winmm 行为的测试/读数 | 素材/场景参考；**不是** 11 的验收 oracle；新测试按 11 的合同（helpers/PTD/TLS/format/RTTI/Stage 0）重写 | 不继承：旧测试的 `X86`/状态机/读数作为新判据；旧“全绿”不代表新语义 |

### 7.2 必须重写（不是“改造旧实现”）

1. **route manifest/识别**：`CrtEntry`/`CrtManifest`/`CrtResolvedTable`、helper shape scanner、ABI/取址/varargs 校验、Stage0/Full 清单、诊断码。旧实现没有这张表（只有 `intrinsics.txt` 单 `_memcpy`）；旧 AOT 的“guest CRT 全执行”不是新 11 的 route 模型。
2. **11 的 host R 入口**：内存 kernel（04 `mem::copy/move/fill`）、数学/转换（09）、`FormatService`（11 所有；10 `wsprintfA` 强制调用；host-varargs；R/F format 可复用，T 不调用）、`__CxxThrowException` R(06) 的 11 侧登记——不是旧 LLVM 内建/旧 `X86` 代码。
3. **PTD/TLS/FLS 的 11 侧合同**：PTD 布局表/owner、`_set_se_translator` T/A、`_freefls`/`__getptd*` T 与 05/10 的接口；不是旧共享 TLS/丢弃 FLS callback。
4. **Stage 0/Full 的 route 表**：T/R/F/S/Abort 与 `CrtStage0`/`CrtCallOverride`；不是旧“全执行”或旧 Stage 0 之外的“全 abort”。
5. **验证/探针**：11 的合同探针（varargs、PTD/TLS/FLS、format、RTTI/STL、`__CxxThrowException` 覆盖、SEH4 正常 cleanup）；不是旧 `X86`/解释器/旧测试。
6. **`wsprintfA` 新 shim**（10）与 `_sprintf_s`/`_printf` T/R（11）：`wsprintfA` 是 A7 host-varargs 例外（host C++ 变参；guest 4 字节槽→host `u32`；不做旧 guest 栈读取）；`_sprintf_s`/`_printf` 当前 T 主/R 备、**T vs R/F 未决**（T guest `arg_area`；R/F host-varargs）；`_vsprintf_s` 保持 guest `va_list`；**10 必须调用 11 `FormatService`（host reader）**（A24），旧 formatter 只作素材；1024 字符/`%n` 政策/返回/编码按 10/11 统一。
7. **F/R 的跨 host 政策**：旧原型是 win64/OS 栈/单平台；新两端同等，F 的跨 host 差异必须显式；不是“Windows 上跑通即可”。

### 7.3 不继承的旧假设（硬清单）

| 旧假设 | 新设计（11 相关） |
|---|---|
| guest CRT 全部由 guest 执行；没有 T/R/F/S 分类（可替换的只有旧 `_memcpy` intrinsic） | 默认 T + 显式 R/F/S/Abort allowlist；`_memcpy`/`_memset`/数学/EH runtime/RTTI 等按表；11 的 manifest 是构建产物 |
| 旧 `_memcpy` intrinsic 是 LLVM IR 的单一特殊入口（`EAX/ESP/resume`、`memmove` 直接 host） | `_memcpy` R 是 host 入口（返回 dst，通过 04 `mem::copy`；重叠默认 copy/UB，A26）；`_memcpy_0` 同；无 guest 栈/`resume`；新 route 表覆盖更多 helper；不把 `intrinsics.txt` 当 manifest |
| 旧 `__ftol2_sse` 原型只做 32 位/`__ftol2` stub；`__CIsqrt` 直接 host sqrt（不模拟错误/NaN） | 09 的 M1 策略；`__ftol2*` 的 In-range/UB/EDX:EAX；`__CIsqrt` 的 NaN/错误/errno/偏差；11 只登记 route/接口，不把原型的数值当合同 |
| 旧 x87 per-thread CW/status（D49）/`%st`/canonical、`lift_x87_*` | M1 按 09 的 x87→double、无 per-thread CW/MXCSR；47/3 由 09/03；fenv helper R/no-op 或 M2 T；11 不继承旧状态模型 |
| 旧 `Conv` 三值/`ShimCall::u32(i)` 从 guest 栈取参/旧 `lift_iat` 清栈 | 新 02 的签名/参数/返回/varargs/清栈合同；10 的 shim ABI；`wsprintfA` 的 varargs 由 10/02；`_sprintf_s` T 的 `va_list` 由 02/03 |
| 旧 TLS 真值放 `TEB+0x2C`/分配位图寄居 guest 页/主线程与 feeder 共享/winmm 独立但共享位图 | 05 的 per-thread `tls_values`/`fls_values`；TEB 镜像可选；不共享；04/05 的归属；11 不硬编码索引/位图 |
| 旧 `FlsAlloc` 丢弃 callback/无 per-thread teardown/`Fls*` 当 TLS/`_beginthreadex` IAT unimplemented/伪 `CreateThread` | 05/10 真实 FLS + 回调 `_freefls`（guest T）/线程退出执行；真线程（DSound+WinMM）；`__beginthreadex` 是 guest T（MF 不支持）；`GetLastError` per-thread |
| 旧 guest PTD 无 host/guest 桥、`_set_se_translator`/translator 不建模、PTD `+0x80` 无消费者 | PTD 是 guest 对象（0x214）/C4；`_set_se_translator` T（A，07 已选）经 11 accessor 写 `+0x80`；07 读；仅 11 改 B 才 host 槽；worker 默认 0；Stage 0 不消费 |
| 旧 EH：宿主只做 `RaiseException`/`RtlUnwind`，guest 自己执行 `_CxxThrowException`/`___CxxFrameHandler3`/CallCatchBlock；不解析 FuncInfo/TryBlockMap/HandlerType；SEH 只 Quit/硬错误 | 06 构建期解析 + host EH；`__CxxThrowException` 函数级 R(06)（374，含 hidden/dual）；`___CxxFrameHandler3`/FindHandler/CallCatchBlock/BuildCatchObject/DestructExceptionObject/`_EH4_*` R/不生成；SEH4 39 帧 T（06 处理）；Stage 0 终止；不是旧“全部执行”/“SEH 只 Quit” |
| 旧 `RaiseException`/`RtlUnwind` 的 guest SEH 状态机/`beginRaise` 拒绝嵌套/`fs:0` 链 | 新 07 的 translator/搜索；`RaiseException`/`RtlUnwind` S（10/07）；Stage 0 终止；不维护 guest `fs:0`/不实现 `RtlUnwind`；不拒绝嵌套（host EH 搜索深度） |
| 旧 VEH/signal 只诊断、`_Exit(3/4)`、不构造 guest ER/CONTEXT | Stage 0 仅 07 的最小终止；完整集 07 的故障桥；11 不把旧诊断当 fault 语义 |
| 旧 `EncodePointer`/`DecodePointer` 恒等（作为“几乎没人检查”的偏差） | 仍是 S（10）的候选实现/偏差；11 的 `_set_new_handler`/启动 `exception_ptr` 只用其句柄往返；不把它当 host 指针/不暴露；需 10/07 重新论证（可沿用恒等，但记偏差） |
| 旧 `_set_new_handler`/`__callnewh` 原型的 lock/unlock stub、`operator new`/`_malloc`/`_free` 的手工原型 | 10 的 `_lock`/`_unlock`/Encode/Decode/HeapAlloc 语义；T 的 guest `_malloc`/`_free`/new_handler/errno/PTD；11 不把原型当 allocator 设计（04） |
| 旧 `__security_init_cookie`/`__security_check_cookie`/GS 由旧 AOT 处理/旧 canary | 11 的 T（cookie 是 guest 全局/检查），03/05 的 frame handle；失败 07；不把 host canary 当 guest |
| 旧 C++ EH 元数据/SEH4 的认识（`_except_handler3/4` 名 0=无帧；`__except1/2` 是 filter；`__catch$` 0；`__SEH_prolog4` 参数=完整帧） | 06/07/11 的新清单：39 SEH4 帧/47 record/33 cleanup；`__except1/2` FP helper；`__catch$` 20；helper 参数非完整帧；11 的 T/owner 按新事实 |
| 旧 TLS/PTD/translator/SEH 的“单线程/simple thread”假设 | 05/10/11 的真线程、per-thread 状态、DSound+WinMM；DSound feeder 正常必触发；raw 线程 lazy PTD；translator 默认 0 |
| 旧“host 系统 Win32 / host libc / host 容器就是语义来源” | D2：所有 guest 可见 Win32 走 shim（10）；11 的 T 用 guest CRT/STL；R/F 只标量/guest handle；不把 host 对象/errno/locale/type_info 当 guest |
| 旧 `native override`/第三语义来源（已删） | 不再引入；R/F/S 是**构建期 route 表 + host 入口**，不是运行期“某 EA 用宿主 C++ 重实现”的 native override（`AGENTS §12.8` 的禁令）；`CrtEntry`/manifest 是构建期可审产物，不是运行时 EA→函数指针（`02` 的函数表才是；R 的 Normal ABI 也经函数表/调用点） |
| 旧“解释器/旧 AOT 全绿/旧读数”是需求/验收证据 | 不；旧实现/测试/原型只作素材；11 的验证按 §6；不设 oracle |
| 旧“Windows 上先跑通，mac 以后”/win64 原型结论可推 mac | 两端同等（D1）；11 的 route 两端统一；F 的跨 host 差异显式；mac 无 `<emmintrin.h>`/FMA/fesetround 风险（§3.4） |
| 旧 `%st`/canonical/入口派发表/trampoline/BAIL/HANDOFF/`lift_one` | 新 03/02 的 SSA/host ABI；11 的调用点按 02/03；不继承旧 IR/派发 |
| 旧“TLS/PTD 共享/FLS 不回调”在上层被当作可接受偏差 | 不；05 的设计要求修复；11 的 T/route 依赖真实 FLS/PTD；若 10 不导出需显式登记，不可静默 |

### 7.4 原型/旧文档/分析脚本的用法

- **`prototype/system-lib`**：作为“CRT 可做 host helper/函数表/句柄”的**可行性证据**和测试向量素材（§7.1）；不是需求/设计前提；其 OS 栈/GuestHeap/SSE2 `_memset`/`_ftol2` 32 位不是新方案；引用时按新方案重述。
- **`docs/03-emulator/aot-intrinsics.md`**：作为 `_memcpy` 内建先例/性能读数/语义（dst/重叠）素材；其 LLVM 形状/“异常页交 host”/旧开关是旧实现，不是新合同；新 `_memcpy` R 走 04/07；`_memcpy_0` 是新覆盖。
- **`docs/03-emulator/aot-function-abi-design.md`**：ABI 事实/反例（ST0/EDX:EAX/varargs/`retn`/sret 未确认）可参考；其“不解析 FuncInfo”是旧立场；新 06 构建期解析；旧 `%st`/派发表不作前提。
- **分析脚本**（`.tmp/redesign-verify/...` 的 `ehmeta.py`/`seh4map.py`/`fp` 脚本等）：只作复跑参考；**不是生产解析器**；11 的构建期 scanner 需重写（PE 字节/02 函数表/诊断/版本），不依赖 `.lst` 文本/一次性脚本。
- **旧测试**：场景参考，不作 11 判据；新探针按 §6。
- **旧 `win32-shim`**：10 的素材（API 语义/参数/编码）；不是 11 的 shim 本体；11 只利用其 formatter/CP932/TLS-API 经验（按 10/05 的新合同）。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 风险表

| # | 风险 | 影响 | 缓解/判据 | 归属 |
|---|---|---|---|---|
| R1 | **02 不能为 guest 变参/`va_list` 提供 `g32 arg_area`** | `_sprintf_s`/`_printf` T 不可行；需 R/F（11/10，host-varargs；3–6 人日额外）；或功能受限 | 先做 E1（02 `g32 arg_area` 探针）；`crt_varargs_unsupported` 构建期失败；R/F 备选按 A7/A24 host-varargs；**guest T 不静默用 host `...`**，host-varargs 仅 host 入口；`_vsprintf_s` guest `va_list` | 02/11 |
| R2 | **09 `MathEntry` 的逐入口实现/宿主差异** | 数学/fenv/`__ftol2*` 的 R/F 选择与 host libm 差异；PC=64/80-bit/错误路径 | M1 主/M2 选项已定；11 按 `MathEntry.impl` 映射 R/F；`HostLibm` 的 F 必登记跨端差异；`PortableShared` 若要一致；E2；11 不另造语义 | 09/11 |
| R3 | **PTD/TLS/FLS 生命周期/FLS 导出** | PTD 泄漏/共享/translator 读错；`_freefls` 不跑；raw 线程 lazy PTD | 05 主方案；默认 `GuestEnvProfile.fls_exports=Present`（10 真实实现 4 个 Fls*）；`AbsentXp` 显式变体；E3 主+DSound+WinMM；不继承旧共享/丢回调 | 01/05/10/11 |
| R4 | **`__CxxThrowException` 函数级 R(06) 的 hidden/chunk/dual-use 覆盖** | 漏掉 hidden/共享 call 点 → Stage 0 不终止/完整集不抛 | 函数体替换 + 02 函数表；E9 注入/构建期 374 覆盖；`crt_cxx_throw_coverage_gap`；不逐 call 点 | 06/02/11 |
| R5 | **08 的 current_exception/exception_ptr 与 PTD 同步** | 保留 T 读 PTD 而 06 不写 → stale/空；或正常 MPG 误入 | 当前范围 R(08)/终止；`_CurrentException` 不 T；`__uncaught_exception`/`__CreateFrameInfo` R(06)/经 11 accessor 同步；`StartupExceptionPtrRoute` Keep/Stub 显式；E4 | 08/06/11 |
| R6 | **`_set_se_translator` A（已选）/B 回退** | 07 已选 A；仅 11 改 B 时才有 host 槽；否则 T 写 guest PTD | 07 A 冻结；接口 `get/set_translator` 经 11 accessor；11 的 PTD 布局 `+0x80`；E3/E5 | 07/11 |
| R7 | **SEH4 owner T 与 06 Stage 0/完整集的帧/cleanup** | 误删正常 cleanup/帧；filter 到→终止；`__except1/2` 误当 filter | 06 的 per-owner/`cost-eh §9`；33 cleanup 不删；`_setlocale`/`_printf`/`_fflush` 正常路径探针；SEH4 owner 默认 T，不整函数 R；`__XcptFilter` 不是数学错误（A17） | 06/03/11 |
| R8 | **80-bit/`_strgtold12_l`/`__cfltcvt`** | `long double`/tbyte/xword 在 T 代码中需要 09；format 可能触发；M1 无 80-bit | `_strgtold12_l` 整链 **R(09)**（M17）；`__cfltcvt` 的 CW/80-bit 由 09/03；构建期 80-bit 操作数扫描；E10；不静默当 double | 09/11 |
| R9 | **`wsprintfA`/format 归属与 10 的 varargs/ABI** | 两个 formatter 行为不一致；旧 `Conv` 被继承；`_sprintf_s` 被当 shim；host-varargs 表/输入错位 | route：`wsprintfA` S（10；**68 点 host-varargs、函数表 host-varargs、非固定 InvokerFn**）但**强制调 11 `FormatService`**（A24；host 槽读取器/`va_list`）、`_sprintf_s`/`_printf` 当前 T 主/R 备（**T vs R/F 未决**；不是 S）；T 用 guest `arg_area`，R/F 用 host-varargs；1024 字符/`%n` 政策；E7；不 F host printf | 10/11/12 |
| R10 | **host 异常/fault 进入 R/F 或 guest catch** | host `std::bad_alloc`/fault 被 guest catch；宿主 bug 被吞；状态错 | 11 的 R 入口无 host 异常/无 host 指针；07/10 的 host/guest 分类；E8；构建期接口检查/复审 | 07/10/11 |
| R11 | **R 内存 kernel 与 04/07 fault/重叠/边界** | `_memcpy` 重叠/未提交页/4G 边界；旧“交 host”语义被继承 | 04 `mem::copy/move/fill`（`_memcpy` 重叠默认 copy/UB；`_memmove` 用 move；A26）+ 07；`_memcpy`/`_memcpy_0`/`_memset`/`_memmove` 探针；`crt_target_in_replaced_body`；`_memcpy_0` 的未解码字节不再需要 | 04/07/11 |
| R12 | **Stage 0 正常退出 S0-6** | 所有 throw 终止 → 正常退出 abort；S0-6B 跳过清理 | 06 S0-6A/B；`CrtCallOverride` 0x4123C4；E4；不把 S0-6 当完整集；记录偏差 | 06/03/11 |
| R13 | **host 编译/FMA/`long double`/`fesetround`** | R/F/T 数值被 host 优化改变；跨端不同 | 12：`-ffp-contract=off`/MSVC 等价/禁 fast-math；09 的 M1；E2；不用 host long double | 12/09 |
| R14 | **AGERC/动态模块无 manifest** | 动态模块的 CRT/STL 被默认 T/或误用 AGE 表 | 01 的 `ModuleScope`/AGERC 延后；范围内无 manifest → `crt_manifest_missing`；shim-only/范围外不要求 11 manifest；不默认为 T/不沿用 AGE 表 | 01/11 |
| R15 | **旧实现假设回流**（TLS 共享/FLS callback/guest EH/`Conv`/`%st`/旧 `_memcpy`） | 设计/实现走回旧模型；两份语义 | §7.3 硬清单；review/构建期校验；11 的 route/接口按新方案；不把旧测试/读数当需求 | 11/全 |
| R16 | **`type_info::name`/host RTTI/STL host 容器** | 引入 host 名字/类型匹配/容器；guest 可见差异 | 08 的 T/R（guest 数据）；`type_info::name` 不存在；`what` guest；11 的测试；不使用 host RTTI/容器 | 08/11 |
| R17 | **`new_handler`/`EncodePointer`/`_set_new_handler`** | 启动 `exception_ptr`/new handler 失败/编码不一致；host 指针 | T 的 `_set_new_handler`/`__callnewh`；10 的 Encode/Decode 句柄往返；E4；不 host 指针/不 R allocator | 10/11 |
| R18 | **`__security`/GS/NX** | cookie 不初始化/失败路径误吞/删除检查 | T 的 `__security_init_cookie`/check；07 失败终止；E3/E4；不 host canary；不把 GS 当 EH | 11/07/03 |
| R19 | **`__XcptFilter`/FP 错误/SEH4 filter** | filter 语义/FP 码/`RaiseException` 混用；Stage 0 误吞 | `__XcptFilter`=11 T(full)+09 码表+06 调用；`__except1/2` M1 R(09)/不生成；07 只给 record；Stage 0 filter 丢弃/终止；E5 | 06/07/09/11 |
| R20 | **11 与 12/02/03 的集成** | manifest 不落盘/校验不接/ABI 漂移；运行时查 route | 12 的 schema/校验/诊断；`CrtResolvedTable` 构建产物；02 `CallSiteAbi` + 03 `CallPlan` 合并；E2/E9；不运行期查表 | 12/02/03/11 |
| R21 | **AGERC/COM/ATL 的 CRT/STL 语义** | 跨模块对象/类型/异常/translator；AGERC 有独立 CRT/EH；ATL 容器/`CAtlException`；COM vtable/回调 | 01 的 `ModuleScope`/AGERC 延后；范围内独立 manifest（shim-only 不要求 11 manifest）；COM vtable/回调 02/10；ATL guest code T；`CAtlException`/typed catch 由 06/08；RTTI 按 guest TypeDescriptor 名字；不用 host COM/ATL/STL | 01/02/06/08/10/11 |
| R22 | **A33 T4 未批准站点/自动降级** | 11/10 调用点被自动降级 T4 或未批准 T4；host-varargs 表标记漂移 | `wsprintfA` 68 点 T1；`_sprintf_s`/`_printf` T vs R/F 未决；T4 只按 02/03/12 批准清单；11 的 `CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 不是批准；12 发现未批准 T4 即失败；禁止 T2/T3 自动 T4 | 02/03/12/11 |

### 8.2 未决 / 待裁决（只列未冻结项；已冻结项见顶部“复核修订”）

1. **09 的逐入口 `MathEntry` 数据/宿主差异**：M1/M2 与 `FpRoute`/`impl`/`errno_policy` 已冻结；仍待 09 逐项填满（`HostLibm` vs `PortableShared` 的实际选择）、`FpDeviation` 登记、host libm/跨端差异；11 只按 A31 投影。`_strgtold12_l` 正常路径可达性 `[待核]`（不影响 R(09) route）。
2. **02/03 的实现接口**：R helper 是否进 02 函数表/如何合成 EA；`__ftol2_sse_excpt`/`_strgtold12_l` 的 02 入口；`g32 arg_area`/`slot_count` 的 03 `va_start` lowering；`CrtEntry`/`CrtCallRequirement` 与 02 `FunctionEntry`/`CallSiteAbi` 的字段接入（A31 已定语义；具体 API 由 02/03/12 落地）。
3. **05/10 的 `GuestEnvProfile`/FLS catalog**：默认 `fls_exports=Present`（4 个 `Fls*` 真实实现）；`AbsentXp` 的显式生成/验证矩阵；05 的 `eh_state*`/`fault_state*` 槽生命周期；FLS callback 时机/顺序；`Tls*` 失败/last_error。
4. **07 的 accessor/translator 实现**：A 已选（FB-D4）；仍待 07 的 `get/set_translator` 经 11 accessor 的最终 API、`raise_foreign`/`FaultRecord`/`GuestExceptionView` 字段、UEF 语义。
5. **06/08 的 current_exception G/H/PPL**：默认 `Unsupported`；`raise_cxx_from_record`/`_CurrentException`/rethrow 仅在 G/H 才实现；完整集是否支持 PPL/当前异常链；`__uncaught_exception`/`__CreateFrameInfo` 的 06 同步。
6. **06 的 `terminate`/`_inconsistency` T vs R**：默认 R(06)（owner 06）；若保留 guest `terminate_handler` 语义，T 需 11 accessor/06 同步；`__CxxUnhandledExceptionFilter`/UEF 的调用。
7. **正常退出 S0-6A/B**：06/用户决定；11 的 `__CxxThrowException` 函数级 R(06) 不变；S0-6B 是 06 `NormalExitSpecialOverride`（11 `CrtCallOverride` 引用）。
8. **SEH4 owner 是否将来 R**：当前默认 T；整套替换 30–70 人日（`cost-eh`）；11 不预先建 R；06 的 per-owner route 仍需逐项登记。
9. **`StartupExceptionPtrRoute` 的 Stub 等价物**：默认 Keep；Stub 需 08/11 的等价对象/CTA copy/atexit 行为与差异登记（`ExceptionPtrStubUnproven`）；Keep 路径不读 PTD。
10. **`__cfltcvt` 的 CW/80-bit 形态**：`_strgtold12_l` 已 R(09)；`__cfltcvt` 若仍含 80-bit/PC=64/CW 由 09/03 处理；`[待核]`。
11. **AGERC 本轮 `ModuleScope`**：只有范围内需要 03 body 才要求独立 manifest；shim-only 不要求 11 manifest、不默认为 T；D13 延后不得默认 stub。
12. **`CrtEntry` schema/字段（12）**：`host_signature` 是否独立于 `host_symbol`；`CrtResolvedTable` 是否落盘；`evidence` 形式；诊断码最终命名；`abi_id` 与 02 `AbiId` 的落盘形式。
13. **Stage 0 实现顺序**：06 的 Stage 0 是否首阶段（用户/方案未裁）；11 的表同时支持；`__CxxThrowException` R(06)/SEH4 route 不影响该裁决。
14. **`__CxxUnhandledExceptionFilter`/UEF**：Stage 0 不调、完整集 07/10 调；07/10 的 UEF 语义/返回码。
15. **12 的构建/退出合同**：`CrtManifest`/`CrtResolvedTable` 落盘/校验；`ModuleScope`；退出码 2 归属（A28）；Stage0 `-fno-exceptions`/S0-6B 单函数/TU；`T-EH`/`T-FP`（含 helper/runtime，A30/L6）。
16. **06/03 的 `__CxxThrowException`/override 生成**：374（含 hidden/chunk/dual-use）覆盖；`NormalExitSpecialOverride` 的生成分支/清理验证；S0-6B 的 `CrtCallOverride` 形状。
17. **A16（CreateThread/MsgWait）不属 11**：由 05/10 处理；11 只保留 `__beginthreadex`/`_threadstartex` 的 T 与 `CreateThread` S 调用；不在此列 11 的待确认。
18. **`_sprintf_s`（365）/`_printf`（5）的 T vs R/F route 未决**：当前 11 是 **T 主/R 备、非 F**；**11 不擅自改**。T：guest varargs/`g32 arg_area`/guest `va_list`，不调用 FormatService，保留 guest secure CRT 语义；R/F：按 A7/A24 host-varargs 例外，host 槽读取器/`va_list`（每 guest 4 字节槽→host `u32`；64-bit/double 两槽），不再强制 guest `arg_area`，仍按 11 的 secure CRT 合同；需用户/父级与 10/12 决定。`_vsprintf_s` 等显式 `g32 va_list` 保持 guest `va_list`；`wsprintfA` 68 点已确定为 host-varargs S，不在这个未决项内。见 §3.5/§3.12/§4.8/§8.1 R9。
19. **`wsprintfA` host-varargs / 10/12 对齐**：11 已按 A7/A24 写明 68 点（61+7）host-varargs、函数表 `host-varargs`（不能固定 `InvokerFn`）、`FormatService` 接受 host 槽读取器/`va_list`、1024/`%n`；10 的 host C++ 变参声明/wrapper 与 12 的 host-varargs 表标记/生成头必须同步（本轮读取时 10/12 仍可见旧 `arg_area`/no-host 口径；若已并行更新以最新为准）；11 不改 10/12。
20. **A33 T4 批准清单**：T4 非默认；批准清单由 02/03/12 维护（site/function/owner/reason/evidence/abi_id），默认空；11 的 `CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 不是批准；`wsprintfA` 68 点 T1；`_sprintf_s`/`_printf` 若选 R/F 的未批准 T4 站点由 12 构建失败；禁止 T2/T3 自动降级 T4。

> 已冻结、不再作为未决：A6 `___TypeMatch`、A7 **guest varargs + host-varargs 例外**、A9 PTD/accessor、A10 默认 FLS、A13 Keep/Stub、A17 `__XcptFilter`/`__except*`、A21 CrtRoute/EH runtime、A23 `__ExceptionPtr`、A24 FormatService（host 读取器输入）、A26 内存 helper、A30 `-fno-exceptions`、A31 ABI/MathEntry、A33 T4 审批、A28/A29 退出码/ModuleScope；见顶部复核修订与 §3/§4/§5。**未决的是 `_sprintf_s`/`_printf` 的 T vs R/F route 本身（见下第 18 项），不是 A7/A24 的 host-varargs/接口。**

### 8.3 需要的实验（先做 P0 类去风险；不设 oracle；两端）

| 实验 | 内容 | 判据/产出 | 归属 | [估] |
|---|---|---|---|---:|
| **E1 varargs/`va_list`** | 02 的 guest 变参/`g32 arg_area`（+可选 slot_count）与 **`wsprintfA` host-varargs（guest 4 字节槽→host u32；64-bit/double 两槽）**；`_sprintf_s`/`_vsprintf_s`/`_printf` 的 T 探针（两端）；`_sprintf_s`/`_printf` 的 T vs R/F 未决；`wsprintfA` 的 `FormatService` **host 槽读取器**探针 | 能/不能 T；host-varargs 槽/返回值；`FormatService` host reader/1024/`%n`；性能/正确性；输出设计确认 | 02/03/10/11 | 2–4 |
| **E2 数学/转换跨端** | 09 `MathEntry` 的 M1 R/F 入口（`HostLibm`→F / `PortableShared`/`SelfConversion`→R）；host libm 值 sweep；`-ffp-contract=off`/FMA/`long double` 8 检查；`__ftol2`/`_strgtold12_l` 边界 | `MathEntry` 投影/跨端差异读数；编译合同；不设 oracle | 09/12/11 | 1–3 |
| **E3 PTD/TLS/FLS/线程** | 主+DSound feeder+WinMM 回调；`__mtinit` 走 FLS；`_freefls` 回调；raw 线程懒 PTD；不共享；translator 0；`GetLastError`；`_endthreadex`（MF 不支持） | 每线程值/回调/生命周期/无泄漏；两端 | 05/10/11 | 1–3 |
| **E4 启动/退出/exception_ptr** | `StartupExceptionPtrRoute`（Keep/Stub）；atexit/doexit/ExitProcess；S0-6A/B；`_set_se_translator(0)`/new_handler(0)；`__security`；正常退出清理 | Keep/Stub 的启动/退出行为；S0-6 决定；两端 | 06/08/11/01 | 1–3 |
| **E5 SEH4 owner T + 正常 cleanup** | `_setlocale`/`_printf`/`_fflush`/`__onexit`/`_flsall`/`_fclose` 等正常帧/cleanup；`___tmainCRTStartup`；`__ArrayUnwind`/vector；Stage 0/full | 正常路径不丢清理/不崩；filter 语义按 06；两端 | 06/03/11 | 1–3 |
| **E6 RTTI/STL/exception_ptr** | Live2D 正常 draw 路径 `___RTtypeid`/`__RTDynamicCast`/`operator==`；`type_info::name` 不存在；`what()`；`std::string`/`vector` 布局；`__ExceptionPtr` 启动/退出；`current_exception` 正常 0 | 正常路径；08 的 T/R；不 host RTTI/容器；两端 | 08/11 | 1–3 |
| **E7 `wsprintfA`/`_sprintf_s`** | 10 的 `wsprintfA` host-varargs 调 11 `FormatService`（host 槽读取器/`va_list`）；11 的 T/R（`_sprintf_s`/`_printf`）格式/编码/返回/size/`%n`/CP932（T guest `arg_area`；R/F host-varargs，未决）；`_vsprintf_s` guest `va_list`；两端 | API 语义/差异；10 只 wrapper；1024 字符；68 点 host-varargs/T1；不 F host printf；路线未决不误判 | 10/11/02 | 1–3 |
| **E8 host 异常/fault 边界** | R/F 内 host `std::bad_alloc`/host fault vs guest fault；不被 guest catch；07 分类；两端 | 边界/退出码/日志；无 host 指针 | 07/10/11 | 1–2 |
| **E9 `__CxxThrowException` 覆盖** | 374（含 hidden/CHUNK/dual-use）在构建期/注入；`__CxxFrameHandler3`/FindHandler 不生成；Stage 0 终止；完整集 host throw；两端 | 覆盖/无漏；S0-6 override | 06/02/11 | 1–3 |
| **E10 80-bit/`_strgtold12_l`/`__cfltcvt`** | `_strgtold12_l` R(09) 整链验证；`__cfltcvt` 的 CW/80-bit/格式化；T 的 long double 需 M3；两端 | R(09) 行为/locale/errno；`__cfltcvt` 形态；不静默 | 09/11 | 1–3 |

- 这些实验是去风险；结果写回设计/需求，不在本设计里伪造读数；不设独立 oracle；用存档/已知路径时遵守不构造 `saves/`/私有 appdata；两端各跑；不拿一端结果推另一端。

### 8.4 建议实现顺序与切片（`[估]`；本模块增量，**不含** 09 的数学语义/06 的 EH 语义/04 的 allocator/05 的线程/10 的 shim/02/03）

| 切片 | 内容 | 依赖 | [估] 人日 |
|---|---|---|---:|
| **W11-1 识别/route/manifest** | `CrtEntry`/`CrtManifest`/`CrtResolvedTable`；helper shape scanner；IAT/S；取址/ABI/**guest varargs 与 host-varargs 例外**/`flags_cross`/fenv 校验；Stage0/Full 清单；诊断码；`CrtCallOverride`；**A33 T4 批准清单不是 11 生成**；与 02 `CallSiteAbi` / 03 `CallPlan` 集成 | 02/03/12；09 的 M1 | 3–5 |
| **W11-2 内存 kernel R** | `_memcpy`/`_memcpy_0`/`_memmove`/`_memset` R（04 `mem::copy/move/fill`）；返回/重叠/fault；探针；`_memcpy_0` 未解码字节不再需要 | 04/07；03 的调用点 | 2–3 |
| **W11-3 数学/转换登记** | 14 个标准入口 + `__ftol2*` 的 manifest/`CrtAbi`/call-site requirements；09 的 `crt_math` 接口/签名（`_modf`/`_frexp` out）；`__fpmath` R09；47/3 不归 11；E2 | 09/03；12 | 2–4 |
| **W11-4 EH/SEH4 route** | `__CxxThrowException` 函数级 R(06)；`___CxxFrameHandler3`/FindHandler/CallCatchBlock/.../`_EH4_*`/`0x4F1290` R(06)/不生成；`terminate`/`_inconsistency`；SEH4 owner T；`__ArrayUnwind` T；`__CxxUnhandledExceptionFilter` T；`__XcptFilter` T(full)/11+09+06；`___TypeMatch` R(08)；Stage 0/full；E5/E9 | 06/07/08/03（EH runtime owner 06；08 type_match） | 2–4 |
| **W11-5 格式化/变参** | `_sprintf_s`/`_printf` 当前 T（02 `g32 arg_area`）或 R/F（host-varargs，**T vs R/F 未决**）；`_vsprintf_s` 显式 guest `va_list`；`wsprintfA` 68 点 host-varargs S 与 10 的边界（函数表 host-varargs/非固定 InvokerFn）；**11 `FormatService`（10 强制调用；host 槽读取器/`va_list`；A24）**；CP932；A33 T4；E1/E7 | 02/03/10/12 | 2–6 |
| **W11-6 PTD/TLS/FLS/启动/退出** | PTD 布局/owner/accessor；`__mtinit`/`__getptd*`/`_freefls` T；默认 profile 4 个 Fls*/回调（AbsentXp 显式）；`_set_se_translator` T（A）；`_set_new_handler` T；启动/退出/`StartupExceptionPtrRoute`（Keep/Stub）；`__security`；E3/E4 | 05/10/01/07/08/06 | 2–4 |
| **W11-7 验证/观测** | 构建期不变量/单元探针（内存/数学/format/PTD/TLS/FLS/RTTI/STL/EH/Stage 0）；两端；已知路径；一次性读数/诊断；E1–E10（部分由 owner） | 12/全部 | 2–4 |
| **W11-8 构建集成** | manifest 落盘/校验；R/F/S 库符号/链接；Stage0/Full；编译合同（`-ffp-contract=off` 等）；诊断/退出码；CTest/探针注册；`ModuleScope`/AGERC（范围内拒绝无 manifest，shim-only 不要求）；**host-varargs/T4 批准清单校验接入 12** | 12/02/03 | 1–2 |
| **合计** |  |  | **16–32（点估约 22–24）** |

**口径说明**：
- 上表是 11 的**增量**；不含 09 的数学/转换/fenv 实现（`fp-persistent` 约 10–20 人日，M1；M2 +15–35）、06 的 EH/SEH4（50–90）、05 的栈/线程/TLS（另计）、10 的 shim（另计）、04 allocator、02/03/12、08。
- 与 09/06/05/10 有接口重叠（PTD/异常/数学/format），**不重复计**；各模块按自己的切片计；本表只含 11 侧的 route/manifest/接口/验证。
- 若 T varargs 不可行或决定 R/F → W11-5 走 host-varargs：**+3–6 人日**（或 W11-5 取上界）；若 F 数学需跨端对比：+1–3；若 `_strgtold12_l` 80-bit 另需 09/11：+1–3；若 SEH4 owner 整函数 R：+30–70（cost-eh；不推荐）；若整套 CRT 替换：不可取（§3.1）。
- 置信度：中低；取决于 09 M1/M2、02 varargs、10 FLS、06/08 current_exception、Stage 0 是否首阶段。

### 8.5 本模块完成判据（建议；不是验收 oracle）

1. **识别/表**：`CrtManifest` 覆盖所有非 T 与需 owner 的 T；每个 02 函数入口有 resolved route；helper 形状/取址/ABI/varargs/`flags_cross`/fenv 的构建期校验可复跑；未知 helper/动态模块 → 明确失败（§5.1）；诊断含 EA/符号/owner/原因/报告锚。
2. **route**：T/R/F/S/Abort 的默认/候选/owner 与 §3.2 表一致；`__CxxThrowException` 函数级 R(06) 覆盖 374（含 hidden/dual-use）；`___CxxFrameHandler3`/FindHandler/`_EH4_*`/`0x4F1290` 不生成；SEH4 owner 默认 T；Stage 0/Full 清单无遗漏；无“未解析/静默 T”。
3. **ABI/状态**：R/F 的 entry 只收发 guest handle/标量；无 host 指针/容器/异常/`long double`；R 不读 PTD/heap；guest ST0/EDX:EAX/`va_list`/`g32 arg_area` 的调用点可校验；**host-varargs 例外（`wsprintfA` 68 点，函数表 `host-varargs`/非固定 `InvokerFn`）按 A7/A24**；`__ftol2*` 不用 host UB；`-ffp-contract=off`/无 fast-math/`long double` 8 由 12 检查；**A33 T4 批准清单/未批准站点检查**。
4. **PTD/TLS/FLS**：PTD 布局/owner/偏移表一致（PTD 归 11/accessor）；`+0x80` A（07 已选；仅 11 改 B）；`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 06/07 经 accessor（08 不直接）；默认 profile 4 个 Fls* 导出/真实 FLS/`_freefls` 回调（AbsentXp 显式）/每线程/无共享/`_threadstartex` 不复制 `+0x80`/`GetLastError` per-thread；`__mtinit` 正常走 FLS（或显式差异）。
5. **Stage 0**：正常 CRT/STL/stdio/locale/allocator/string/format/数学/RTTI/PTD/TLS/FLS/`_set_se_translator`/`__security`/startup exception_ptr 保留；33 个 cleanup 不删；`__CxxThrowException` 终止桩；正常退出 S0-6 有决定；不是完整集、不声称完整。
6. **格式**：`wsprintfA` S（10）**68 点 host-varargs**（函数表 `host-varargs`；host 槽读取器/`va_list`；`FormatService` 接受；不走 guest `arg_area`/guest `va_list`）；CP932/返回/size/`%n`/1024 合同；**`_sprintf_s`/`_printf` 的 T vs R/F 明确标注为未决**（当前 T 主/R 备；T guest `arg_area`/`va_list`；R/F host-varargs）；`_vsprintf_s`/`__vsnprintf*` 保持 guest `va_list`；无 host printf；10/11/12 共享内核边界明确；A7/A24/A33。
7. **验证**：§6 的构建期不变量、单元探针（内存/数学/转换/format/PTD/TLS/FLS/RTTI/STL/EH/Stage 0）、两端、已知路径；不设 oracle/不逐位比较；读数/诊断由 12 注册；不默认全量测试；不把旧实现/旧测试当需求/oracle。
8. **复用**：§7 的复用/重写/硬清单落实；不继承旧 TLS/FLS/PTD/EH/`Conv`/`%st`/旧 `intrinsics`/native override 等；旧原型仅素材/测试向量。
9. **文档/读数**：设计里每个判断带 EA/报告锚；未定/待核显式；实验/读数不伪造；跨模块接口列 `待其他模块确认`（§4.10）；不一致处提交 09/06/07/08/05/10/02/12 确认。

---

## 附：关键 EA 速查（11 相关；细节见正文/核实报告）

| 对象 | EA/符号 | 备注 |
|---|---|---|
| 入口 / `__tmainCRTStartup` | 0x4EDBDE / 0x4EDA71 | 01 根；SEH4 帧 0x4EDA78 |
| `_WinMain@16` | 0x4BA890 | 01/06 |
| `__cinit` / `__initterm_e` / `__ioinit` | 0x4EE154 / 0x4EE130 / 0x504233 | 启动 T |
| `__fpmath` / `__setdefaultprecision` / `__control87` | 0x4E7F38 / 0x4F2525 / 0x510D62 | M1 R(09)；PC=53 CW=0x027F |
| `_set_se_translator` / `_set_new_handler` | 0x4E8C80 / 0x4E8C21 | T（A；07 已选）/T；调用 0x4122CE/0x4122D8；复位 0x41389C/0x4138A3 |
| `__mtinit` / `__getptd_noexit` / `_freefls` | 0x4F0CE5 / 0x4F0AB5 / 0x4F0B48 | T；PTD 0x214；FLS 回调 |
| `_InitBadAllocException` / `_CopyException` / `__ExceptionPtr` | 0x50CBB1 / 0x50CA1F / 0x50C332 | 启动 T（Keep，默认）；atexit 0x51C423 |
| `std::current_exception` / `_CurrentException` | 0x4FE7B9 / 0x50C912 | 当前 R(08)/终止；仅 PPL |
| `__CxxThrowException` / `___CxxFrameHandler3` | 0x4E8A6E / 0x4E7094 | R(06)；374 call；544 stub |
| `0x4F1290`（SEH4 handler）/ `__SEH_prolog4` | 0x4F1290 / 0x4F1230 | R(06)/不生成；39 帧 |
| `terminate` / `_inconsistency` | 0x4F0E60 / 0x4F0EAC | R(06) |
| `__ArrayUnwind` | 0x4E77F0 附近（prolog call 0x4E7818） | T（正常 cleanup） |
| `___RTtypeid` / `___RTDynamicCast` | 0x4EE490 / 0x4EE7A5 | T（08 可 R）；Live2D 0x4C87EF/0x4C8815 |
| `__CIsqrt` / `__ftol2_sse` / `__ftol2` | 0x4E7F70 / 0x4E82C0 / 0x4E82F6 | R/F（`__CIsqrt` 按 MathEntry.impl）；`__ftol2*` R(09)；ZF 链 0x4F2808/0x4E7F8D |
| `__ftol2_sse_excpt` | 0x4E82DC（有函数体；excpt 入口） | R(09)；无直接 call；M17 非标签 |
| `_memcpy` / `_memcpy_0` / `_memset` | 0x4E74B0 / 0x4E78E0 附近 / 0x4E7400 | R；`_memset` chunk 0x4F1055/0x4F10B5 |
| `_malloc` / `_free` / `operator new` | 0x4EA519 / 0x4EA462 / 0x4E7D0D | T；04 heap |
| `_sprintf_s` / `_vsprintf_s` / `_printf` | 折叠（入口以 02 为准）；`_printf` entry 0x4EDBE8、SEH4 prolog call 0x4EDBEF | T（02 varargs）或 R |
| `wsprintfA` | IAT user32 | S（10）；**68 点（61 direct + 7 IAT）host-varargs**；静态 T1 |
| `__security_init_cookie` / `__security_check_cookie` | 0x5044C4 / 0x4E73EB | T；1,144 epilogue |
| `__XcptFilter` / `__except1` / `__except2` | 0x4FA18A / 0x505AF0 / 0x505BBA | T(full)/不生成(Stage0)；`__except1/2` M1 不生成 |
| `__IsNonwritableInCurrentImage` | 0x505240 | R(06)/不生成；inline SEH4 |
| `__CxxUnhandledExceptionFilter` | 0x503DBC | T；UEF |
| `RaiseException` / `RtlUnwind` | IAT 0x51D1DC / — | S（10/07）；Stage 0 终止 |

> 说明：本附录只作定位；EA/计数以核实报告与 PE 字节为准。未列出的 guest 函数默认 T；非 T 条目以构建期 manifest 为准。





