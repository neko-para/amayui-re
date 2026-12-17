# 02 函数发现 / ABI 签名 / 函数表（设计）

> **状态**：设计文档（2026-12-17）；只读设计，未改代码、未构建、未跑测试。
> **依据**：`2026-12-17-lift-technical-plan.md` §1.2/§1.5/§1.8/§1.10；`2026-12-17-lift-verification/`
> 的 `decisions.md`（D1/D2/D4/D5/D7/D8/D10/D11）、`summary.md`、`abi-signature.md`、
> `startup-loading.md`、`eh-patterns.md`、`threads.md`、`rtti-exception.md`、`special-stack-forms.md`、
> `instruction-census.md`；审计 `2026-12-17-lift-plan-audit.md` §2.6/§3；本目录 `RESOLUTIONS.md`
> （A4/A5/A7/A11/A15/A27/A29/A31/L2 等）、`review-a.md`、`review-b.md`；旧 AOT 材料
> `docs/03-emulator/aot-function-abi-design.md`（只作事实/候选，不作前提）。
> **口径**：所有锚点用 EA（不锚语料行号）。`.c`/`.lst` 只作线索；标准 x86 ABI 是判定基线；
> 语料不一致走显式的 `abi_overrides` / `AbiVariant` 机制。平台按 D1 同等对待；Win32 接口全部由
> shim 实现、不透传宿主（D2）。**本模块不设计 EH 语义、硬件 fault、指令 lowering、shim 本体；只定义
> 入口/ABI/函数表/调用解析与它们之间的数据与接口。**

**本模块的关键裁决（速览）**

1. **入口集合 = 真实函数入口；不是"所有被 call 的返回后 EA"**。函数发现覆盖 proc/collapsed/address-taken/
   非 proc 入口/EH chunk/funclet；EH 窗口的**发现/归属由 02 拥有**，06 只消费并补 `EhFunctionPlan`/
   `FuncletPlan`/`Seh4FramePlan` 等语义计划；EH chunk/funclet 不是正常函数入口。
2. **标准 x86 ABI 基线 + 机器证据优先**：`.c` 签名、`.lst` 注释、IDA 约定标签都是低权线索；
   参数位置由函数体 entry-live-in + 调用点实参区/寄存器 + 保存恢复（callee-saved）证据推出；
   返回类由被调方 exit 定义集 ∩ 调用方返回点使用推出；清栈（`ret imm` / 调用方 `add esp`）单独记录，
   **不进 host 调用路径**（host C++ 没有 guest ESP）。
3. **guest ABI 描述两端共享；host 签名按"可移植源级类型"构造**。生成的 host 函数只用
   标量/指针（`u32`/`u64`/`float`/`double`）+ **显式 guest 指针**（`g32`）承载聚合、向量、sret、guest/T
   varargs；**guest/T 函数不使用 host `...`、不使用 host sret/按值聚合返回、不依赖宿主调用约定选择**。
   **host-owned varargs 例外（A7/A24）**：`wsprintfA` 等由 10/11 自己实现的 host 入口可以直接是 host
   C++ 变参（`...`）；生成调用点把 guest 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 两槽），
   shim 用 host `va_list` 读 `u32` 槽再按格式重建；**不走 guest `arg_area`/guest `va_list`**，也不生成
   per-arity wrapper。两端都由宿主 C++ 编译器按自己的 ABI 编译同一份源；ABI tag 因此是
   target-independent 的结构键（见 §3.7）。**02 是 ABI 术语的 canonical owner**：`GuestAbi`/`AbiId`/
   `GuestParam`/`ReturnDesc`/`CallSiteAbi`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock`；
   `AbiDesc`/`FunctionAbi`/`AbiSig` 是别名（§4.2.2）。
4. **直接调用静态绑定为 typed host call**；**运行期解析的间接目标**使用函数地址表 + `AbiId` 标签：
   **ABI 兼容关系不只 `abi_id` 相等**（`this_unused` + `accepted_abi_ids`/`AbiCompat`，§2.6.4）；
   兼容关系可证明 → typed trampoline（必要时经每 `HostTypeId` 适配入口）；**T1/T2/T3 的运行时 ABI/tag 不兼容 → trap/abort，不自动降级 T4**；
   **T4（type-erased `GuestCallFrame` invoker）不是默认/兜底，只有显式列入 `T4ApprovalManifest`
   （`site_ea`/`function_ea`/owner/reason/evidence/`abi_id`；默认清单为空）的站点才可生成/使用**；
   ABI 未知且未批准 → T5/trap。表 miss、中段入口、不可调用 EH 入口、未知 ABI、非法参数区 → **响亮
   trap/abort**（trap/fault API 用 07 的 `fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`，
   02 只给分类；不另定义）；没有静默 fallback，也没有旧 AOT 的入口派发表/`%st`/canonical/`Conv` 三值。
5. **调用方本地 SSA 值跨调用保留**：跨调用只传声明的参数/返回值；调用方的 guest 寄存器/局部值不被
   callee 的"clobber"破坏（它们是 host SSA 值，不是共享机器寄存器）。`writes/clobbers` 只用于校验与发现
   隐藏输出。EFLAGS 不属 ABI；`__CIsqrt` 链的 ZF 是 CRT helper 内部约定，按 D8 手动标识、不是业务签名门槛。
6. **默认严格**：可达闭包中任何正常函数若 ABI 无法确定/自相矛盾，构建期打点并 abort；仅"不可达/未生成"
   入口允许生成运行期 trap 项（bring-up 选项，见 §5）。函数表里所有正常入口都有条目，便于
   `EA→入口` 的精确解析与 `miss / mid-entry / non-callable` 区分。**函数表与合成 `guest_fn32` 的命名空间、
   确定性分配算法归 02**；01/04 只提供保留值域（不是页区）与不重叠校验（A11）。
7. **Stage 0 与完整集共用同一套正常函数 ABI/函数表**；Stage 0 只不需要 EH funclet/cleanup 语义，
   EH 窗口仍要被识别且不当作正常入口。正常退出 `Command_Exit_Exception` 的 throw/catch 归 06；其
   call-site 数据项由 06 的 `NormalExitSpecial` 唯一拥有（02 不定义该 override）。
8. **生成器身份边界**：EA/函数名**不是** ABI 来源；ABI 由 `AbiFacts`/通用分析产生，`FunctionEntry`/
   `FnTableEntry`/`accepted_abi_ids` 是数据，不是 codegen 的 per-EA 分支。只有外部 import/export/
   shim/CRT 契约、模块根/函数表数据、显式批准/覆盖清单（带证据）、诊断/日志 site EA 允许 identity-aware；
   `sub_4D3DA0` 只是 unused-this/共享 return-0 的样例，规则是 §2.6.4 的通用兼容关系（§2.4.10）。
9. **IAT 直接展开**：T1 的 `call [IAT]` 与 `mov reg,[IAT]; call reg`（reg 唯一来源 IAT、只作 call target）
   由 03 直接生成真实 host 调用；**不生成 `lookup_fn32`/IAT load/invoker**。`guest_fn32`/表项只在
   guest 数据读、取址、真正未知间接调用需要时按需物化；全部折叠且无数据读的 IAT 不写合成值/不建表项。
   T3/T5 只用于无法静态证明的间接目标；T4 仍按 A33 审批。

---

## 2026-12-17 复核修订（处理 / 裁决 / 待确认）

> 按 `RESOLUTIONS.md` §C：只改本文件；A#/B# 指 `RESOLUTIONS.md`，H/M/L 指 `review-a.md`/`review-b.md`。
> 本小节的改动已落到正文；未列的原有 `待确认` 仍以 §4.2.1/§8.2 为准。

**已处理/已落实**

| 条目 | 处理/裁决 | 主要落点 |
|---|---|---|
| A4、review-a H3 | **固定基址、本版不重定位**：AGE `0x400000`、AGERC `0x10000000`；冲突启动 abort；函数表/导出/代码常量 `EA = 固定 base + RVA`；删除“可重定位/由 01 处理 `.reloc`”措辞；重定位是未来独立设计 | §1.2/§1.3、§2.6.1、§3.4.1、§3.4.3、§4.2、§4.2.1、§6.4、§8.1 |
| A5、review-a H4 | **02 消费 03 的 `AbiFacts`**（02 §2.4.2 字段由 03 落地并正在补）；`stack_base_model` = 03 帧分析 + 05 `FramePlan`；`frame_unknown` 显式传出；02 不直接向 05 要帧模型；离线工具只用于核实/夹具，不进入生产接口 | §2.4.2、§4.2、§4.2.1、§8.1 |
| A7、review-a H8、review-b H4 | **02 是 canonical ABI 术语来源**（`GuestAbi`/`AbiId`/`GuestParam`/`ReturnDesc`/`CallSiteAbi`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock`）；**guest/T varargs 用 `g32 arg_area`（可选显式 `u32 slot_count`）**；**host-owned varargs 例外（A7/A24）**：`wsprintfA` 等 10/11 host 入口可用 host C++ `...`（guest 4 字节槽→host `u32` vararg、host `va_list`；不走 guest `arg_area`），函数表标 `host-varargs`、不套固定 `InvokerFn`；禁止 `VarArgSpan`/按值 host 聚合；10 的 `AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef` 改为引用/映射；03 的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 归 03 生成期 plan；07 的 trap/fault API 用 07 名字，02 不另定义 | 关键裁决 3/4、§1.3、§2.4.6、§3.1、§3.3、§3.5、§4.2.2、§5 |
| **A24** | `wsprintfA` 可见点 **68（61 direct + 7 IAT）**、**每调用点固定 vararg 槽数 0–7（固定前缀 2，见 `HostVarargsEntry`）**、均静态 T1；host C++ 变参入口（10）用 `FormatService`（11）读 host `va_list`/`u32` 槽；**`_sprintf_s`/`_printf` 已裁决 T（A35）**，走 guest varargs/guest `arg_area`/guest `va_list`，**不调用 `FormatService`**；上限 1024 字符归 10/11/12 | §2.4.6、§2.6.3、§3.3、§4.2、§4.2.2、§6.1、§9 |
| **A35（D14）** | **`_sprintf_s`（365）/`_printf`（5）保持 T，最终裁决**：guest varargs、`g32 arg_area`、guest `va_list`；**不走 R/F、F 不用、不调用 `FormatService`**；`wsprintfA` 68 点仍 **host-varargs S（10）**；`_vsprintf_s` 等显式 guest `va_list` 仍 T；**guest varargs 调用点 = 6 guest 自定义 252 + 365 + 5 = 622**（wsprintfA 68 点另计 host，不加总） | §2.4.6、§2.6.3、§3.3、§4.2、§4.2.1、§4.2.2、§5、§6.1、§8.1、§8.2、§9.4 |
| **review-2（ABI 兼容/共享 return-0）** | **ABI 兼容关系不只 `abi_id` 相等**：`GuestAbi` 增加 `this_unused`，`FunctionEntry`/`FnTableEntry` 增加 `accepted_abi_ids`/`AbiCompat`（exact/ThisUnused/UnusedInputs + 每 HostTypeId 适配）；`sub_4D3DA0`（`xor eax,eax; retn`）一个 EA 一个表项/一个 guest_fn32，对 25 个 vtable 槽逐槽检查 expected AbiId（兼容者入 accepted；不兼容槽 report/abort）；不造 25 个入口/AbiId；T3 只按兼容关系生成，不兼容槽 report/abort（不默认 T4）；03/10/12 引用同一 accepted set | §2.4.2/§2.4.3、§2.6.1/§2.6.2/§2.6.4、§3.2/§3.5、§4.1、§4.2/§4.2.1/§4.2.2、§5、§6.1、§8.1、§9.5 |
| **生成器身份边界（review-2 补充）** | **EA/函数名不是 ABI 来源**：`AbiFacts`/`this_unused`/参数/返回/vararg 由通用分析产生；`FunctionEntry`/`FnTableEntry`/`accepted_abi_ids` 是数据，不是 codegen per-EA 分支。identity-aware 仅限外部 PE import/export/shim/CRT 契约、模块根/函数表数据、带证据的显式批准/覆盖、诊断/日志；`sub_4D3DA0` 只作样例，规则为通用兼容关系；12 检查无 per-EA 分支 | §2.4.10、§2.6.4、§3.4.1、§4.1、§4.2、§6.1、§8.1、§9.6 |
| **IAT 直接展开（补充）** | T1 的 `call [IAT]` 与唯一 `mov reg,[IAT]; call reg` 由 03 直接生成 host 调用，**不生成 `lookup_fn32`/IAT load/invoker**；`guest_fn32`/表项只按 guest 数据读、取址、真正未知间接调用按需物化；全部折叠且无数据读不写 IAT 合成值/不建表。`IatSlotPlan` 与 01/03/10/12 对齐；T3/T5 只用于不可静态证明的间接目标，A33 不变 | §2.6.1、§3.4.1/§3.4.3、§4.1、§4.2、§5、§6.1、§8.1、§9.7 |
| **A33（T4 例外审批）** | **T4 不是默认/兜底**：只有 `T4ApprovalManifest`（默认空）中按 `site_ea`/`function_ea`/owner/reason/evidence/`abi_id` 批准的站点才可生成/使用；T1/T2/T3 运行时 tag/ABI 不兼容 → trap/abort（不自动 T4）；ABI 未知 → T5/trap；03 只对批准站点生成 T4，12 构建期拒绝未批准 T4；`sub_4B5A30 @0x4B5A51` 按候选 vtable/T3，不默认 T4 | §2.6.1/§2.6.2、§3.2/§3.5、§4.1（`T4Approval`/manifest）、§4.2、§5、§6.1、§8.1、§9 |
| A11、review-a H12/M7 | **02 拥有函数表 + 合成 `guest_fn32` 命名空间/确定性分配算法**（`alloc_synthetic_fn_value`/注册）；01/04 只提供保留值域（不是页区）与不重叠校验；10 catalog 引用 02 值；01 的 IAT binding 取同一值；**IAT 仅按需物化（§3.4.1）；全部折叠且无数据读不分配/不建表**；12 校验唯一性/pin | §3.4.1、§3.4.3、§4.2、§4.2.2、§6.1、§8.1 |
| **P6（review-a-post）** | **定义 `ModuleFnDesc`（P6）**、**唯一根注册路径**：01 构造 `ModuleFnDesc`（ea/module_id/root_kind/export_name?/ordinal?/owner）并调 `register_module_functions(span<const ModuleFnDesc>)`；02 由此派生 `FunctionEntry`/ABI。**`declare_root` 删除**（01 不再调用、不提供兼容双路径）；`guest_fn32_of`/`abi_for_export`/`EntryInvoker` 不再是 02 的根 API（01 现行接口不要求）；`register_module_function` 仅用于非根单入口，不替代根路径；`ModuleScope` 由 01/12 定、02 只消费 | §2.2、§3.4.3、§4.1、§4.2、§4.2.1、§4.2.2、§5.2、§8.1、§9 |
| A15、review-a M6 | **02 负责 EH 窗口发现/归属**（哪些 EA 是 handler/chunk/funclet、owner/parent/alias、不可调用窗口）；**06 只消费**并补 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 语义；两表按 EA 关联；02 不再维护 06 的语义字段 | §2.3、§4.1（`EhRef`/Eh 窗口）、§4.2、§4.2.1、§8.1 |
| A27、review-b M9 | `EncodePointer`/`DecodePointer` 是 32 位不透明值（数据或函数）；**只有函数值进 02 函数表**，`__ExceptionPtr`/`ThrowInfo` 等数据值不得被 02 解析为入口 | §2.6.1、§4.2、§4.2.1 |
| A29、review-b M12 | 函数发现/根集合按 01/12 的 `ModuleScope` 参数化；AGERC 仅在本轮生成范围内作根；shim-only 时不生成 03 body、导出由 01/10/11 回答；不用默认 stub | §2.2、§4.2、§4.2.1 |
| A31、review-b M16 | 11 的 `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` 正式映射到 02 `GuestAbi`/`CallSiteAbi`/`FunctionEntry`/函数表视图（§4.2.2；`CrtAbi` 的每个取值由同一 `AbiId` 表示）；03 消费 `CrtManifest`；11 的 `host_symbol`/`host_signature`/`address_taken_ok` 与 02 函数表对齐 | §4.1、§4.2、§4.2.2、§4.2.1 |
| review-a L2 | 增加 runtime/回调 canonical ABI 条目：`__CxxThrowException@8`（cdecl 2）、`_set_se_translator`（cdecl 1）、translator（cdecl 2）、`SetUnhandledExceptionFilter`（stdcall 1）、`RaiseException`（stdcall 4）及 `_set_new_handler`/`_atexit`/`_onexit`/`_initterm`/WndProc/线程 start 等；**每个条目唯一 `AbiId`**，06/07/10/11 引用同一 ID | §2.6.3、§4.2、§4.2.2 |
| review-a M10、review-b M19 | RTTI 数据（TypeDescriptor/ThrowInfo/CTA/CT/COL/`??_R0`/`??_R4` 等）不是函数入口；vtable 扫描不依赖 RTTI 类型；RTTI 运行时/折叠 helper 作为函数根并给函数表条目；`___TypeMatch` 等 T/R 路由由 08/11 定、02 不重复；host RTTI 关闭由 12 校验 | §2.2.3–§2.2.5、§2.6.3、§4.2、§4.2.1、§6.3 |
| review-b H6（12 对账） | 02 的输出/输入与 12 对齐：`AbiId`/`HostTypeSpec`/函数表/`CrtManifest` 视图/合成值；12 生成头/表、校验唯一性/pin/host RTTI 关闭；不再有 02 的 stale “待模块产出” | §4.2、§4.2.1、§6.1、§6.3 |
| review-b M18 | §8.4 明确 02 工作量不与其他模块（03/06/10/11/12）相加 | §8.4 |

**仍待确认（不静默裁决）**

1. 01/04：为 02 的合成 `guest_fn32` 分配器提供**保留值域窗口**的确切范围/校验 API（`ValueRange`，不是页区）；02 拥有发号算法与表；若范围/校验接口与 01/04 现有 `FixedGuestRange` 命名不同，以接口对账会签为准。
2. 03/05：`AbiFacts` 的最终字段名/形状（02 的清单已冻结为消费合同）；`stack_base_model` 的 03+05 `FramePlan` 连接；`frame_unknown` 的传输方式。
3. 06：`EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 的 EA 关联与 `NormalExitSpecial` 唯一数据项；02 只给窗口，06 通过 EA 引用。
4. 10/11：`AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef` 与 `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` 的最终别名/字段视图；`VarArgSpan` 删除、改用 `g32 arg_area`(+可选 `u32 slot_count`)；11 的 `CrtAbi` 各值与 02 `AbiId` 的逐项映射以 §4.2.2 为准，若 11 发现缺项由其提出、02 补 ABI 类型。
5. 07：trap/fault API 的最终签名（`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`）；02 只给 `LookupStatus`/`AbiError` 分类，不定义 trap API；退出码 2/3/4 归 01/07/12（A28）。
6. 08/11：RTTI 函数（`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==`/`___TypeMatch` 等）的 T/R 路由与折叠 helper 补根清单；02 给函数表条目/ABI，路由按 08/11；`___TypeMatch` 不出现双实现（A6/M10）。
7. 01/12：`ModuleScope` 下 AGERC 是否本轮生成（A29/D13）；01 按 scope 构造 `ModuleFnDesc` 并调
   `register_module_functions`；shim-only 时的导出回答/函数表条目不生成；不得默认 stub。
8. 仍然保留的旧待确认：sret 全量清点、82 个 `__usercall` 注解全量 liveness、`__CIsqrt`/`__ftol2*` helper 内部 ST0/flags 合同（11/09）、`strict` 默认、函数表全入口登记（02 建议）等（§8.2）。

---

## 1. 范围 / 非目标 / 前提

### 1.1 范围

**做：**

- 函数发现与入口集合：PE 字节重解码、proc/collapsed FUNCTION/collapsed CHUNK 线索、address-taken、
  非 proc 入口、import/export thunk、vtable/数据表/回调标准入口、EH chunk/handler/funclet 的**归属窗口**。
- `FunctionEntry` 与 `guest_fn32` 函数地址表；入口 ownership/共享 chunk/overlap 规则；函数体范围与
  "中段入口"判定。
- **ABI/签名识别与分类判定**：参数位置/类别/字节数、`this` 位置、返回类（`void`、`EAX`、`EDX:EAX`、
  `ST0`、`XMM0`、sret、其他寄存器组合）、清栈责任、`ret imm`、varargs、`va_list`、sret、byval 聚合、
  `__usercall`/`__userpurge` 寄存器实参、多签名/函数指针 cast、`.c` 假签名特判。
- 调用目标解析：直接调用、间接调用（`call reg`/`call [obj+disp]`/vtable/COM/函数指针表/回调）、
  IAT 静态绑定、`GetProcAddress`、`EncodePointer`/`DecodePointer`、跨模块导出、运行时注册。
- host 函数声明/类型、typed call、ABI tag、`guest_fn32` 合成值、type-erased invoker、callback 适配接口；
  无法静态确定时的分类/标签/运行时注册/abort 规则。
- 两端 host 签名分层与 Stage 0 / 完整集边界；诊断、验收观测、复用评估、工作量切片。

**非目标（由别的模块负责）：**

- EH 元数据语义、try/catch/cleanup/unwind 翻译、funclet 语义（06）。
- 硬件异常/SEH 桥/translator（07）；RTTI/`exception_ptr` 语义（08）。
- 指令解码/SSA/低层 C++ 生成/函数体 lowering（03）；FP/SSE/x87 指令语义（09）。
- PE 装载、模块句柄、IAT 槽写入、LoadLibrary/GetProcAddress 本体（01/10）；Win32/COM shim 本体（10）；
  CRT/STL 替换清单（11）；构建管线与诊断落盘（12）。
- 旧 AOT 的入口派发表、逐函数 `%st`/canonical、D-ABI/U-ABI、BAIL/HANDOFF、trampoline（§7 明确不继承）。

### 1.2 前提（已核事实/决策，不在本模块重做核实）

| 前提 | 依据 |
|---|---|
| guest 是 MSVC x86-32；宿主 Win x64 / macOS arm64 同等；guest 函数 = host ABI 函数；跨函数只走 host ABI 参数/返回值 | plan §0/§1.2；D1；D5 |
| **模块基址固定、本版不重定位**：AGE `0x400000`、AGERC `0x10000000`；冲突启动 abort；函数/导出/代码常量的 guest 地址 = `固定 base + RVA`；`.reloc` 事实保留但不应用 | `RESOLUTIONS.md` A4；01 §0/§3.2；12 fixed pin |
| 静态 IAT 目标编译期已知；T1 直接绑定精确 host 函数（`call [IAT]`/唯一 `mov reg,[IAT]; call reg` 不查表），`guest_fn32` 仅在数据读/取址/未知间接调用时按需物化 | D7；§2.6.1/§3.4 |
| 02 是 ABI/函数表 canonical owner（`GuestAbi`/`AbiId`/…/`VarargBlock`）；**guest/T varargs** 用 `g32 arg_area`（可选 `u32 slot_count`），禁止 `VarArgSpan`/按值 host 聚合/把 host `va_list` 当 guest `va_list`；**host-owned varargs 例外（A7/A24）**：`wsprintfA` 等 10/11 host 入口可用 host C++ `...`（guest 4 字节槽→host `u32` vararg，host `va_list`；不走 guest `arg_area`）；`wsprintfA` 可见点 68（61 direct + 7 IAT），**每点固定 vararg 槽数 0–7（固定前缀 2）**，均静态 T1 | `RESOLUTIONS.md` A7/A24/A11/A31；plan §1.2 |
| **A35（D14）**：`_sprintf_s`/`_printf` 已裁决 **T**（guest varargs/guest `arg_area`/guest `va_list`；不走 R/F、F 不用、不调用 `FormatService`）；`wsprintfA` 68 点仍 host-varargs S；guest varargs 调用点 622（252+365+5） | `RESOLUTIONS.md` A35/D14；§2.4.6/§4.2.2 |
| **T4 例外审批（A33）**：T4 不是默认/兜底；只有批准清单 `T4ApprovalManifest`（默认空）里的站点可生成/使用；T1/T2/T3 tag/ABI 不兼容 → trap/abort（不自动 T4）；ABI 未知 → T5/trap | `RESOLUTIONS.md` A33；§2.6/§4.1 |
| **ABI 兼容关系（review-2）**：`this_unused` + `accepted_abi_ids`/`AbiCompat`；T3 按兼容关系（不是 tag 相等）；`sub_4D3DA0` 25 vtable 共享 return-0 目标仍一个表项；不兼容槽 report/abort，不默认 T4 | §2.6.4；§4.1 |
| EH 窗口的发现/归属归 02（handler/chunk/funclet/owner/parent/alias）；06 只消费并补语义计划；两表按 EA 关联 | `RESOLUTIONS.md` A15；`eh-patterns.md` |
| `.c`/`.lst` 不完全可靠；以标准 x86 ABI 为准设计分类/判定，不一致再特判 | D5；`abi-signature.md` §0/§2 |
| 线程当前只支持 DirectSound + WinMM（真线程）；回调需要跨宿主线程入口 | D4；`threads.md` §0 |
| EFLAGS 跨函数按 CRT/标准库 helper 内部约定处理；`__CIsqrt` 链 ZF 可手动标识，不影响业务代码生成 | D8；`abi-signature.md` §1.1.9 |
| 输入事实：proc 3813 + collapsed 1683 = 5496；`START OF FUNCTION CHUNK` 502（97 个多 parent，最多 17；`0x401C90` 13 parents）；collapsed CHUNK 122；非 proc 入口与 21 个 proc 外真代码块；中段直接 `call` 0、跨 proc 中段 `jmp` 仅 3（均在 `sub_412290` 同一逻辑函数的 EH 路径） | 审计 §2.6；`startup-loading.md`；`eh-patterns.md` |
| 间接目标规模（审计读数；本次只复核总数）：20,491 个 call；`call sub` 11752、`call j_` 398、import 1457、其它直接符号 3828、`call reg` 3028、内存间接 15、`call ds:全局` 13；vtable 323 个/约 2411–2427 项；`call reg` 来源细分 2631 对象/vtable、167 IAT、36 call 返回值、182 回看无写者、12 其它（审计读数，不当作本次独立读数） | `abi-signature.md` §1.2；审计 §2.6 |
| 签名事实：`retn` 展开 5588（含 imm 2971）+ collapsed 1547（imm 447）；`ret imm` 不能直接当正常返回（EH catch/continuation 混入；14 个 mixed 函数）；**guest varargs 调用点 622 = 6 guest 自定义 252 + `_sprintf_s` 365 + `_printf` 5；`wsprintfA` 68 点另计 host**；`.c` 定义 3802（thiscall 2842/stdcall 421/cdecl 321/usercall 60/userpurge 20/fastcall 9/none 129）；sret 无确认实例 | `abi-signature.md` §0/§1.1/§1.3 |
| FP/helper：`__CIsqrt`=0x4E7F70 → `__checkTOS_withFB`=0x4F2808 → `start_0`=0x4E7F8D 跨调用传 ZF；`__ftol2_sse`=0x4E82C0 等 `__CI*`/`__ftol2*` 485 个调用点是 helper 内部 ST0 约定 | `abi-signature.md` §1.1.9；`instruction-census.md` §1.5；审计 §2.5 |
| 已知 `.c` 错标例：`sub_4CF190`（void 实为 ST0 double）、`sub_407540`（EDX:EAX + 假 `@<ebx>/@<edi>`）、`sub_4B87B0`（264 B byval/`retn 108h`）、`sub_407CD0`（.c 1 参、4 个调用点都推 8 B）、`sub_4D6D90`（1 参 cdecl vs stdcall 2 参函数指针）、`sub_4DCD50`（fastcall 标签但调用方清 8 B）、`sub_4BF8D0`/`sub_4D7100`（EDX:EAX） | `abi-signature.md` §1.1.3–§1.1.7 |
| 入口/地址事实：入口 `0x4EDBDE`（start）→ `__tmainCRTStartup` `0x4EDA71` → `_WinMain@16` `0x4BA890`；AGE 唯一导出 `_GetClassObject@4` `0x4B52F0`；AGERC 导出 `_GetInstance@0` `0x10033121→0x10034D50`、`_ShowDialog@12` `0x10033446→0x10034D90`、`_OperateMenu@16` `0x10032A69→0x10034DF0`；AGERC `_DllMain@12` `0x10034CA0` 反向 `GetProcAddress("_GetClassObject@4")` | `startup-loading.md` §0/§1.1/§1.4 |
| EH 事实：817 个 EH 函数（707 std + 110 `__EH_prolog3*`）；544 FuncInfo（94 个被 367 个函数共享，最多 21）；544 个 handler stub（466 可见 + 78 chunk）；502 chunks；39 个 SEH4 帧（38 `__SEH_prolog4` + 1 inline）；handler 续延 42/146；共享 cleanup action 等 | `eh-patterns.md` §0；`summary.md` §1；`eh-patterns.md` K2/K3 |
| 栈特例：`fuzzy-sp` 2 业务 + 3 CRT；`__alloca_probe*` 49 点/31 函数；EH 序言/`__SEH_prolog4` 会改变帧基址；`_memcpy` collapsed 解码有未解码字节 | `special-stack-forms.md` §0；`instruction-census.md` §1.1.4 |
| 旧 AOT 材料可复用 guest ABI 事实（§3.4）与 host ABI 探针背景，但 `%st`/canonical/入口派发表/`LiftEntry`/`%GuestState`/BAIL/HANDOFF/旧 `Conv` 不是新前提 | plan §2；D10；`abi-signature.md` §1.4 |

### 1.3 术语

- **guest_ea**：guest 线性地址（32 位）。**guest_fn32**：guest 可见的函数地址值（32 位），来源分：
  已装载模块中的函数 EA（**本版固定基址**，代号值 = `固定 base + RVA`；AGE `0x400000` / AGERC
  `0x10000000`）、**合成 host 函数句柄**（shim/COM/动态目标，由 02 的确定性分配器从 01/04 保留值域取号）。
- **FunctionEntry**：`guest_fn32` 的解析单位；一个正常函数入口一条（共享 chunk 的每个 parent 各算各自
  实例，但**不是**独立函数表入口，见 §2.3）。
- **Chunk/Funclet**：EH handler/unwind action/cleanup/catch funclet 或 `START OF FUNCTION CHUNK` /
  `COLLAPSED CHUNK` 声明的代码块。**不是正常函数入口**；02 只拥有发现/归属/非可调用窗口，角色/退出/状态/
  try 等语义由 06 的 plan 通过 EA 关联。
- **ABI descriptor (`GuestAbi`)**：target-independent 的 guest 调用界面描述（位置/类别/返回/清栈/
  sret/varargs/arg-area 模式）。**AbiId**：该描述的结构键（用于表项 tag、typed/type-erased 判定）。
  `AbiDesc`/`FunctionAbi`/`AbiSig`/`CrtAbi` 是 10/03/09/11 的别名/投影，canonical 名是 `GuestAbi`/
  `AbiId`（§4.2.2）。
- **Host 签名**：由 `GuestAbi` 生成的 C++ 源级签名（§3.1）；**Host type id** 是它的结构键（与 AbiId
  同源但可区分：AbiId 含 guest 参数位置用于校验，HostType 是调用形状）。
- **Invoker**：按目标 `AbiId` 生成的固定签名函数，接收 type-erased 的 `GuestCallFrame*`/`GuestRetBuf*`，
  拆参数、调用 typed host 函数、写回结果。10 的 `GuestCall`/`CallResult`/`HostFnRef` 分别映射到
  `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`（+函数表项；§4.2.2）。
- **GuestCallFrame**：只在间接/未知调用边界物化的**参数/返回区**（不是持久机器状态，不是旧 `%GuestState`）。
  **仅用于 T4 批准站点/受控边界**（A33）。
- **arg_area**：guest 栈参数区在 arena 中的物化块（byval、guest/T varargs、取地址参数、`va_start` 需要）。
- **VarargBlock**：**guest/T varargs** 的描述标记（不是 host 按值结构体）；host 形态为 `g32 arg_area`
  （必要时再加**显式标量** `u32 slot_count`）；`VarArgSpan` 旧名删除（§3.3）。
- **HostVarargs**：**host-owned varargs 例外**（10/11 的 shim/CRT 入口，如 `wsprintfA`）的描述/表项
  标记；host 函数可直接是 C++ `...`，生成调用点把 guest 4 字节槽作为 host `u32` vararg 传入，shim 用
  host `va_list` 读；不是 `VarargBlock`/guest `arg_area`，也不套固定 `InvokerFn`。
- **T4Approval / T4ApprovalManifest**：T4 例外审批的记录/清单（A33）：`site_ea`/`function_ea`/owner/
  reason/evidence/`abi_id`；**默认清单为空**；只有批准站点可生成/使用 T4。
- **ABI 兼容关系 / `this_unused` / accepted set**（review-2）：`FunctionEntry`/`FnTableEntry` 暴露
  `abi_id` + `this_unused` + `accepted_abi_ids` + `compat`；`this_unused` 是 target 属性（不进 `AbiId`）；
  一个 EA 一个表项/一个 guest 值，但可接受多个 expected AbiId；T3 按 §2.6.4 的兼容关系生成/校验。
- **typed trampoline**：为某个 `AbiId` 生成的、只做 `void*` 函数指针按 ABI 类型调用的小函数；
  仅在静态/运行期标签可证明匹配时使用。

---

## 2. 识别策略

### 2.1 输入与信任顺序

**输入**：

- PE 字节（执行段、导入/导出、节表、EH 元数据的数据地址）、PE 入口/导出 RVA。
- 由 03 提供的指令解码/CFG/SSA/调用点/栈访问事实（**`AbiFacts`，接口见 §4.2；03 负责补全，02 消费**；
  `stack_base_model` 由 03 帧分析 + 05 `FramePlan` 产生，`frame_unknown` 显式传出）。
- 01 的模块装载/**固定基址**（AGE `0x400000`/AGERC `0x10000000`；不重定位，冲突 abort）、导入导出、
  `ModuleScope`；10 的导入/COM/回调/动态 API 原型；11 的 CRT/helper 原型。
- 03 的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 是 **03 的生成期 plan**（消费 02 的 ABI 事实），
  不是 02 提供的接口；02 的 `CallSiteAbi` 是他们消费的调用点 ABI 事实。
- `.lst`：proc/collapsed 函数/chunk 的范围、名字、xref/`offset` 注释、IDA 的 `retn`/调用约定注释——
  **只作候选与线索**，任何范围都要按 EA 从 PE 字节重解码后使用（`abi-signature.md` §3.2；
  `instruction-census.md` §1.1.4 的 `_memcpy` 未解码字节说明它自己不完整）。
- `.c`：定义/原型/`__usercall` 注解/函数指针 cast——**只作低权线索**；`.c` 第 29 行把 `__thiscall`
  宏成 `__cdecl`，且 `@<ebx>` 等注解已被 liveness 反证为假（`sub_407540`）。
- 人工 `abi_overrides`（构建设计数据，带 EA/理由/验证夹具）。

**信任顺序（冲突时高者胜）**：

> **机器事实（PE 指令 + 调用点 + liveness）** ＞ **PE/模块结构事实（导出名修饰、导入原型、
> 表/回调注册点）** ＞ **EH/元数据归属** ＞ **Windows/CRT 公开原型** ＞ **`.c` 签名** ＞ **`.lst` 注释**
> ＞ **命名/启发式**。

`AbiVariant`/`Conflict` 必须保留冲突来源；**不得静默用 `.c` 覆盖机器事实**。

### 2.2 函数入口发现（候选 → 归属 → 入口）

**范围/根**：函数发现/根集合按 01/12 的 `ModuleScope` 参数化。AGE 固定是主模块根；**AGERC 只有在本轮
生成范围内才作为根**（A29/D13）；shim-only scope 下不生成 03 body，导出由 01/10/11 回答（**不用默认
stub**）；02 只登记该 scope 中生成模块的条目/根，不为未生成模块造 ABI。**唯一根注册路径（P6）**：
01 从 PE entry/DLL entry/export/初始化表/atexit 目标等根清单**构造 `ModuleFnDesc`**（字段见 §4.1；
`ea`/`module_id`/`root_kind`/可选 `export_name`/可选 `ordinal`/`owner`），调
**`register_module_functions(span<const ModuleFnDesc>)`** 一次交给 02；02 由 `ModuleFnDesc` 派生
`FunctionEntry`/ABI 并登记。**不存在 `declare_root` 双路径**；01 不再调 `declare_root`，也不直接交
root 表。`ModuleScope`/根清单由 01/12 决定，02 只消费 `ModuleFnDesc`。

#### 2.2.1 候选种子（并集）

| # | 种子 | 处理 |
|---|---|---|
| S1 | PE `AddressOfEntryPoint`、导出 RVA（含 forwarder 解析） | 必为入口（入口/导出） |
| S2 | 03 解码出的所有直接 `call rel32` / `jmp rel32` 目标，且落在可执行段 | 候选入口；`jmp` 可能是尾调/尾壳，按 §2.4.7 合并/传播 |
| S3 | 代码中的绝对地址立即数/`offset`（`mov`/`push`/`lea`/数据写入）指向可执行段 | 候选 address-taken；见 2.2.3 分类 |
| S4 | 数据表/vtable/函数指针表/CRT 初始化/atexit 表/EH 元数据（`HandlerType.addressOfHandler`、`UnwindMap.action`、`ThrowInfo.pmfnUnwind`、CTA `copyFunction`）中的 32 位代码地址 | 分类为函数指针表项/EH 窗口（非正常入口）；函数指针目标为候选 |
| S5 | API 注册点：`CreateThread` 的 `StartAddress`、WndProc、`EnumFontFamiliesExA` 等回调、`timeSetEvent` 的 `fptc`、`_set_se_translator`/`_set_new_handler`、`_atexit`/`_onexit`、`_initterm`/`C`/`C++` 初始化表 | 由 10/11 原型标识；入口候选 + ABI 合同 |
| S6 | `.lst` 的 `proc near`/`COLLAPSED FUNCTION`/`START OF FUNCTION CHUNK`/`COLLAPSED CHUNK`、`loc_*` 调用目标 | 候选/提示；不当作最终范围；地址必须与 PE 反解码一致 |
| S7 | 非 proc 独立块（`_atexit` 回调 `loc_51C310/51C340/51C370`、运行时 helper `__ftol2_sse_excpt` 等无 proc label、21 个 proc 外真代码块） | 由 S2/S3/S4/S5 找回；若只被 fallthrough 到达则是所属函数内部 |
| S8 | 尾跳/尾壳链的最终目标 | 传播入口/ABI；纯 `jmp` 壳是别名，带参数改写的壳是 wrapper（2.4.7） |

**不得**把以下当函数入口：

- switch 跳表目标（审计：56 站点/62 表/473 目标，全在本函数内）——由 03 作为函数内 `switch` 降低，
  不进函数表；判定：跳表的索引/边界可证明、目标全落在同一拥有函数范围内。
- `call` 后返回点、块缓存/续接 EA、旧 AOT 的 `ret_ea`、EH landing pad 续延（`mov eax, offset loc_X; retn`）。
- CHUNK/funclet（除非同时有独立的 address-taken/call 证据；即使如此也按 §2.3 处理）。
- **RTTI 数据**：`??_R0*` TypeDescriptor、`??_R4*` COL、`ThrowInfo`/`CatchableTypeArray`/`CatchableType`、
  TypeInfo 关联数据等——它们是数据，不是函数入口；数据内的代码地址引用按 T-DATA/T-FNPTR 规则，
  不得把 TypeDescriptor/ThrowInfo 的数据地址当函数入口。RTTI 运行时/helper 函数（如
  `___RTtypeid` 0x4EE490、`___RTDynamicCast` 0x4EE7A5、`type_info::operator==` 0x4E6FE7、
  `___TypeMatch` 0x4EFC8A）是函数（T 或 R(08)/11 route），按 S1–S8 发现并要求根（§2.2.5）。
- 数据常量中的假代码地址（见 2.2.3）。

#### 2.2.2 函数体范围/所有权

1. 对每个候选起点，用 03 的指令解码 + CFG 从该起点恢复函数体，直到：
   - 正常 `ret`/`ret imm`；
   - 尾跳（`jmp` 到另一个函数入口/尾壳）；
   - 落入已声明 chunk 的边界；或到达另一个更强证据的入口（重叠则冲突）。
2. **正常范围**由该函数的控制流可达指令组成；不依赖 `.lst` 的 `endp` 行。`.lst` 范围作为
   "声明提示"比对；不一致必须报 `range_conflict`（EA + 两个范围），不得悄悄扩/缩。
3. 函数可以有**不连续的拥有范围**（body + 被分配的 EH chunk 实例）；`FunctionEntry.ranges` 是集合。
4. 不可解码字节（如 `_memcpy`/`_memcpy_0` 的 `0x4f` 段）不允许当指令继续线性解码；由 03 按 CFG/
   数据边界处理；02 只在解码失败处报 `decode_incomplete`，不据此推 ABI。

#### 2.2.3 address-taken 的机械分类（避免把数据常量当函数）

对每个"数据字 W 的值落入可执行段"：

- **T-FNPTR**：W 位于已识别的 vtable / CRT 初始化或 atexit 表 / API 回调注册参数 / 函数指针表 /
  模块导入导出表 / EH 元数据的 handler/action/copyfn 位置；或被 03 证明被当作间接调用目标读入。
  → 目标为 address-taken 函数候选（若落在别的函数中间则按 §2.3 拆分）。
- **T-EH**：W 是 EH 元数据的 handler/action/catch 地址 → 进 EH 窗口，**不是正常函数**。
- **T-IMPORTTHUNK / T-EXPORTTHUNK**：目标是 `jmp [IAT]`/`jmp impl` 这类小壳 → 按 §2.4.7 别名/thunk。
- **T-DATA**：其它数据字。→ 记录为 `code_pointer_suspect`；不自动拆分函数；留给审计/人工（除非
  T-FNPTR 证据出现）。这条规则防止把"值恰好落入代码段"的数据常量/哨兵误当入口。
- 对 S3 的代码立即数：若立即数在指令中被用作函数地址（调用、比较前的函数指针、传给 API）→ 标
  `address_taken`；若只是普通整数运算/数据初始化且没有函数指针语义 → `suspect`，不强行建入口。

> 上界读数：`.lst` 的函数名 `offset` 目标 1638 个，其中展开 `.lst` 无直接 `call/jmp` 的 1546 个
> （`abi-signature.md` §0）。这是**上界**，包含 vtable/数据/EH/RTTI 引用；不得把它当"1546 个都要靠 .c"。

#### 2.2.4 non-proc 入口与非正常入口的规则

- **adjustor thunk**：vtable 指向 proc 内 `loc_4D6E80`/`loc_4D6E70`（`sub_4D6E60` 内；vtable
  `0x52F7D4/0x52F7D8`）这类 address-taken 目标 → **拆分**为独立 `FunctionEntry`（kind=`AdjustorThunk`），
  它有自己的 ABI（`this` 调整后的调用形态）；原函数从入口到该地址之前/之后按 CFG 分离；若无法拆分
  （控制流不可分）→ `mid_entry_conflict`，要求 override。
- **数据表指向 `loc_487BF0`**：按 address-taken 处理；若它是另一个函数的尾部/共享代码且无独立返回路径，
  必须由 03 的拥有范围判定其归属；不能仅凭数据表就凭空造入口。
- **`_atexit` 回调 `loc_51C310/51C340/51C370`**：独立函数（只是 IDA 未标 proc）；入口由 S3/S5 得到；
  ABI 由回调原型（cdecl 0 参）+ 机器验证。
- **运行时 helper 无 proc label**（`__ftol2_sse_excpt`、`fFMOD`、`__rttospopde` 等）：由 call 目标得到；
  helper 的 ABI/替换由 11 提供；02 只登记入口与 ABI 描述（helper 内部 ST0 入/返回值仍要能表达，
  见 §2.4.6/§4）。
- **proc 外真代码块（21 个）**：若能到达且不在任何函数范围内，作为独立入口候选；若在别函数
  fallthrough 可达，归该函数；不得重复生成。
- **`COLLAPSED CHUNK`**：默认是 chunk；若它同时是正常调用/取址目标，仍先按 §2.3 判定 CHUNK 是否
  应升级为入口；升级需证据，不能只凭 `.lst` 声明。

#### 2.2.5 RTTI 数据 / 函数表确认（review-a M10、review-b M19）

- **数据 vs 函数**：
  - `??_R0*` TypeDescriptor、`??_R4*` COL、`ThrowInfo`/CTA/CT、RTTI 名字/基类数组等是**数据对象**，
    不是函数入口；02 的函数表/入口集合不为它们建 `FunctionEntry`（除非证明某个地址是代码）。
  - 数据中的 32 位代码地址（vtable 槽、RTTI 运行时的函数指针、ThrowInfo 的 `pmfnUnwind`/CTA
    `copyFunction`）按 T-FNPTR/T-EH 分类；指向 RTTI **数据**的地址按 T-DATA，不产生代码入口。
  - 数据中指向 RTTI 数据的地址（如 TypeDescriptor 指针）不因"看起来像模块内 EA"而被当函数入口。
- **vtable 扫描不依赖 RTTI 类型**：vtable 表由代码/对象构造引用、`??_7` 命名线索、表结构
  （连续 32 位代码指针 + RTTI COL 前缀/相邻关系）识别；**不读/不比较 TypeDescriptor/TypeInfo 内容、
  不依赖 RTTI 类型匹配**。RTTI COL 只作结构提示；没有 RTTI 的 vtable 也可通过对象构造/字段写入识别。
- **RTTI 函数根**：RTTI 运行时与折叠 helper（`___RTtypeid` 0x4EE490、`___RTDynamicCast` 0x4EE7A5、
  `type_info::operator==` 0x4E6FE7、`___TypeMatch` 0x4EFC8A、`FindHandler`/`__BuildCatchObject*` 等）
  是函数，必须按 call 目标/address-taken/回调/08 的 RTTI 根清单进入入口集合；折叠/内部 helper 用
  **显式补根**（08/11 给清单），不能因 collapsed 或仅在 RTTI 运行时内部调用而漏掉。
  - 这些函数的 T/R 路由由 08/11 定（`___TypeMatch` 等不出现双实现；A6/M10）；若 route=R，02 仍保留
    函数表项/ABI（`host_symbol`/`HostTypeSpec`/`address_taken_ok` 由 11 `CrtEntry` 映射），由 03 的
    `CrtManifest` 消费；若 route=T，按正常 guest 函数生成。
  - 02 不把 RTTI 函数的数据引用当函数入口，也不因 RTTI 类型未知而跳过其根；函数表与 08 的 RTTI
    manifest 按 EA 对齐。
- **与 06/07/08 的命名对齐（post-review B2/B3）**：02 不定义 catch 匹配/异常搜索接口，只登记函数
  入口/ABI/表。canonical 名：`rtti::type_match(handler_type_ea, ct_ea, ti)` 的第一参是
  **HandlerType\***（06 存 `handler_type_ea`，不得传 `handler.pType`）；`td_equal` 只用于
  `type_info::operator==`/异常规格；**07 的 canonical 公共名是 `guest_dispatch_search(view)`**
  （`search(view)` 只是 07 内部别名/简写，不是公共名）。02 对 `___TypeMatch` 只引用其函数入口/ABI
  与 R(08) 路由，不复制 `type_match`/`guest_dispatch_search` 的实现或别名；本文件不调用/不定义搜索
  接口，不使用 `handler.pType`，也不把 `search(view)` 当公共名引用。
- **host RTTI 关闭**：02 不生成 host `typeid`/`dynamic_cast`/`type_info` 访问，Host 签名不依赖 host RTTI；
  12 校验生成源/链接不带 host RTTI（review-b H6/S2 的 12 口径）。guest 的 TypeDescriptor/ThrowInfo
  由 08 的 guest 数据/RO 模型处理；02 只负责入口/ABI/表。

### 2.3 入口集合、owner 与 shared chunk 的机械规则

**R-1（正常入口集合）**：正常入口 =
{P E entry, exports, S2 直接 call/jmp 目标中的真实入口, address-taken 函数, non-proc 独立函数,
 adjustor thunks, import/export thunks, wrapper/thunk 入口}
**减去** {EH chunk/funclet、EH handler stub、shared chunk 模板、数据/switch 目标、非函数代码块}。
`proc near` 3813 + collapsed FUNCTION 1683 是候选量级，最终入口以本规则为准。

**R-2（chunk 归属）**：

- 优先用 EH 元数据：`FuncInfo` 被哪些函数共享（94 个 FI/367 函数，最多 21 个 parent）、`HandlerType`、
  `TryBlockMap`、`UnwindMap`、handler stub 的 `mov eax,<FI>; jmp ___CxxFrameHandler3` 邻接关系、
  prologue 的 `push -1; push handler; fs:0` / `__EH_prolog3*` 形态（`eh-patterns.md` K2/K3）。
- `.lst` 的 `START OF FUNCTION CHUNK FOR owner` 只作候选/交叉核对；若元数据与 `.lst` 的 parent 列表
  不一致 → `chunk_owner_conflict`（EA + 两方）；以元数据为准（除非证明元数据不可靠，需 override）。
- 一个 chunk 的 owner 可以是多个（共享）；**每个 parent 各自生成一份**（`eh-patterns.md` §1.4.3 的
  要求）；chunk 自身的字节范围是模板，不是独立函数。
- 共享 chunk 在函数表里**没有**独立 `guest_fn32` 条目；可能有 `NonCallableRange`（owner set）供
  `mid-entry / non-callable` 诊断。只有某个 EA 被正常代码取址/调用时才升级为入口（见 R-5）。

**R-3（handler stub）**：544 个 `mov eax,<FuncInfo>; jmp ___CxxFrameHandler3` stub（466 `.lst` 可见 +
78 collapsed CHUNK）不是正常入口、也不是可调用函数；**02 归属**为 `EhHandlerStub`/EH 窗口条目
（EA/owner/parent/alias），**06 消费**并补 FuncInfo/handler 语义（`EhFunctionPlan` 等）；02 不生成
host 函数，不进可调用地址表。共享 FI 的 stub 也按 parent 复制/共享关系交给 06。

**R-4（owner 的作用域）**：`FunctionEntry.ranges` 只含该函数**正常 body** + 归属于它的 chunk 实例；
共享 chunk 的每个 parent 各自拥有实例；EH 窗口独立保存模板与 owner 集。

**R-5（升级条件）**：如果一个 chunk/funclet EA 同时是：
- 正常直接 call 目标或 address-taken 函数指针目标，或
- 导出/导入 thunk 目标，
则建立独立 `FunctionEntry`（kind=`GuestFunction`/`AdjustorThunk`），并从其起点拆分 owner 的范围；
否则它是 chunk/funclet，不是正常入口。**不能因为"它是 code"就默认建入口**。

**R-6（重叠）**：两个入口/owner 的范围重叠：
- 一方是另一方的 chunk/funclet → 按 R-2/R-5 解决（否则 `code_overlap`）；
- 纯尾跳壳/别名 → 合并为同一 host 函数，两个 EA 都可映射到同一条目（表项 `alias_of`）；
- 否则 `code_overlap` 构建错误（列 EA/范围/owner）；禁止静默取其一。

**R-7（中段进入）**：

- 直接 `call` 到某函数中段：审计读数为 **0**（`procStart`/collapsed）——若出现，必须是 EH/异常路径或
  数据伪装；`jmp` 到别的 proc 中段仅 3 处（`sub_412290` 同一逻辑函数的 EH 路径）；按上述 owner 规则
  归入逻辑函数/EH 窗口，不造独立入口。
- 运行期 `guest_fn32` 查询命中"在正常函数范围内但不是入口" → `MidEntry`（附 owner EA、偏移、最近
  入口 EA）；命中 chunk/funclet → `NonCallableEh`；**都 abort**（§5）。
- 这是"未知目标的 abort/canonical 策略"的一部分；不允许把中段地址当新入口运行。

### 2.4 ABI / 签名识别（标准 x86 基线 + 机器证据）

#### 2.4.1 标准 x86-32 基线（判定用；不是从 `.c` 抄标签）

| 约定 | 参数位置 | `this` | 清栈 | 返回类（MSVC x86） | callee-saved |
|---|---|---|---|---|---|
| cdecl | 全部右到左压 guest 栈；参数区 4 字节槽，64 位/聚合占对应字节 | — | caller | EAX / EDX:EAX / ST0（float/double） / XMM0（`__m128`） | EBX, ESI, EDI, EBP |
| stdcall | 同栈布局 | — | callee（`ret imm16`） | 同上 | 同上 |
| thiscall（MSVC 成员） | 栈参数在 ECX 之后；MSVC 成员约定 | **ECX** | callee（有栈参时 `ret imm16`） | 同上 | 同上 |
| fastcall | 前两个参数 ECX/EDX（浮点按 MSVC 规则落栈）；其余栈参数 | — | callee（`ret imm16`） | 同上 | 同上 |
| varargs | cdecl 式栈参数区；浮点在 variadic 部分按 C 默认提升；x86-32 **不用 AL 计数** | — | caller | 同上 | 同上 |
| 64 位返回 | — | — | — | **EDX:EAX** | — |
| 浮点返回 | — | — | — | **ST0**（x87）或 XMM0（SSE 代码路径）；x87→double 按 D11/09 | — |
| sret（大聚合返回） | 隐藏返回指针作为首栈参数（常见 MSVC x86 形态；含 in 栈参字节） | — | 依约定 | callee 把指针放 EAX | — |
| `ret imm16` | — | — | callee：`esp += 4 + imm16` | — | — |
| EFLAGS | — | — | — | **不是 ABI 返回；DF 进/出为 0**；跨函数 flags 只有 helper 内部约定（D8） | — |

**要点**：

- **约定标签不是真值**。真正的接口 = `{参数位置向量, 参数类别/大小, 返回类, sret, varargs, arg-area 模式,
  cleanup}`。`thiscall`/`fastcall`/`cdecl` 只是这些字段的速记；`usercall/userpurge` 是 IDA 的扩展标签，
  本模块把它当"任意寄存器/栈位置"的候选，不直接用注解当合同。
- **清栈责任与 host 调用无关**：host C++ 不维护 guest ESP；`ret imm` 与调用方 `add esp,N` 只用于
  **推断栈参数字节数/验证调用方是否提供了足够的实参**。同一函数可有 `fastcall` 标签却调用方清栈
  （`sub_4DCD50`）——记录为 `cleanup=caller`，host 调用仍按参数位置/返回类生成。
- **`ret imm` 是证据，不是合同**：EH catch continuation 的 `retn` 混在计数里（14 个 mixed 函数；
  `sub_40A4C0` 的 `0x40A858 retn` vs `0x40A899 retn 0Ch`）；只有"owner 正常返回范围"内的 `ret imm`
  进入本函数的 cleanup 判定。
- **sret/varargs/聚合参数**必须显式建模（见 2.4.6），不能因为 `.c` 没写就当不存在。

#### 2.4.2 需要的机器事实（03 → 02 的 `AbiFacts` 接口）

02 不自己重新做指令语义；**03 提供以下 per-function / per-callsite 事实**（02 是消费方；字段与消费见
§4.2；03 正在补 `AbiFacts`）。`stack_base_model` 由 03 的帧分析结合 05 的 `FramePlan` 产生；02 不直接
向 05 要 `FramePlan`。**03 的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 是 03 的生成期 plan**
（消费 02 的 `GuestAbi`/`CallSiteAbi`/`HostTypeSpec`），不是 02 提供的接口。

**函数级**：

- `entry_live_in`: 入口处读前未写的 GPR 集合（含 width/子寄存器）、ST0 栈读写、XMM 寄存器；
  **`ecx_this_use`/`this_unused` 证据**：入口 live-in 是否读 ECX（this 槽）；target 不读 ECX 时
  标 `this_unused=true`，但**不**据此伪造 expected ABI 或无 this 标签（兼容关系见 §2.6.4）；
- `saved_restored`: 被保存/恢复的 callee-saved 寄存器及保存点（用于区分暂存与入参）；
- `stack_base_model`: EBP 帧/ESP 帧/FPO/fuzzy-sp/EH prologue 等帧模型；**第一栈参数的地址/偏移基准**；
  （`fuzzy-sp` 的 EBX 基址、`__SEH_prolog4`/`__EH_prolog3*` 的附加槽位不能当参数；来源 = 03 帧分析 +
  05 `FramePlan`）
- `frame_unknown`: 帧基址/参数基准无法确定时的显式标志（03 输出）；02 遇到它不猜参数位置（按
  §5 的 unknown/trap 处理），不得退化成默认 `[ebp+8]`。
- `stack_arg_reads`: 进入后读的栈槽/范围（地址、宽度、读前是否写、是否 byval 复制），含对象字段内
  存取的区分；
- `arg_address_taken`: 哪些栈参数/参数区被取地址（`lea`、传入子调用、`va_start` 类用法）；
- `normal_returns`: 正常返回点集（排除 handler/chunk/funclet 内的返回）以及每点：
  - `ret_imm`；是否 `jmp` 尾跳（目标）； 
  - 返回输出位置（EAX/EDX/ST0/XMM/其他）的**定义来源**（本函数计算 / 某次 call 的返回值透传 /
    入参透传 / 未定义）；
  - 真正的 `ret` 与尾跳的区分；
- `exit_writes`: 正常返回路径上被写的寄存器/ST0/XMM 集合（用于 "callee 是否写 EDX" 校验，
  不用于破坏 caller local）；
- `tail_targets`: 尾跳目标 EA（含纯 `jmp` 与带 setup 的壳）；
- `call_sites`: 调用点 EA、目标（直接/间接候选）、调用方提供的参数位置与值来源、调用前后栈操作、
  调用后返回点对返回寄存器的使用（读前是否再定义）、调用点是否在 EH chunk/funclet 内；
- `byval_copy_shape`: `rep movs`/memcpy 等从哪个栈参数范围复制多少字节；
- `frame_local_aliases`: 局部/参数槽是否被取地址、是否作为 out 参数传递（用于区分 sret 候选）；
- `eh_region`: 该函数是否有 EH 序言/cleanup/catch；正常 body、chunk/funclet、以及**落在 proc 段内
  的 handler/catch 续延/cleanup 代码范围**（03 提供原始范围/元数据关联；**02 据此建立 EH 窗口的
  发现/归属**（R-2/R-3/R-5），06 只消费该窗口并补 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan`
  语义；正常返回过滤必须排除 handler/funclet 代码范围）；
- `flags_cross_call`: 调用点后对 flags 的依赖（只用于 helper 内部诊断，不进入业务 ABI）；
- `address_taken` / `function_pointer_uses`（若 03 已做）。

**调用点级**：`provided_locations`（栈槽值、寄存器值、ST0/XMM）、`provided_stack_bytes`、
`return_consumed_locations`、`is_varargs_call`、`extra_stack_words`。

**接口要求**：03 必须能回答"某地址属于哪个正常函数/哪个 chunk/funclet"，与 02 的 owner 表一致；
对无 proc/解码失败/帧基址未知的函数，03 必须给出 `frame_unknown` 而不是猜一个参数基址。**生产构建
只消费 03 的 `AbiFacts`**；离线分析工具（本设计核实/夹具）可以产生同形数据，但不进入生产接口。
02 的 EH 窗口/归属来自 03 的 `eh_region` 原始事实 + EH 元数据；06 的语义 plan 与 02 的窗口按 EA 关联。

#### 2.4.3 参数位置判定算法（可执行）

对每个正常函数 F，按以下顺序：

1. **栈参数**：
   - 由 `stack_base_model` 框定"第一栈参数槽"（标准 `[ebp+8]` / `[esp+4]`；FPO/帧基址由 03 给）。
   - 取 `stack_arg_reads` 中 **读前未写** 的槽/范围，按地址升序合并为 `stack_slots`；
     复制/读出范围按 `byval_copy_shape` 合并；范围最大偏移向上取整到 4 字节；
   - `stack_arg_bytes = max_read_end - arg0_offset`（至少为 `ret imm` 支持的量，若不一致见 5）；
   - 参数按 **地址升序** = 源码右到左压栈后的从左到右顺序：`arg0` 在最低地址。
   - **`ret imm` 交叉校验**：若 `cleanup=callee`，期望 `ret_imm` 覆盖可变参之外的固定栈参数；
     若不等于 `stack_arg_bytes`（且该差不是 EH 函数附加槽位、不是调用方额外实参、不是 varargs），
     记录 `stack_bytes_conflict`；`ret imm` 可作为补充证据（尤其 `.c` 漏参时）。
   - **byval 聚合**：若某段 = `byval_copy_shape` 的连续 N 字节（如 `sub_4B87B0` 的 264 B，`retn 108h`；
     `0x4B8865 rep movsd` / `0x4B886E`），则合并为一个 `ByvalAggregate` 参数（size=N）；若 N 与
     `stack_arg_bytes` 对齐且 `ret imm` 相符则置信度提高。不要在 `.c` 的 63 个标量形参上生成 63 个
     独立参数（`.c` 少 16 B）。
   - 若 no stack reads 但调用方所有调用点都推栈字节：见 2.4.7（surplus/forwarder）——优先信 body；
     多余实参记录 `callsite_surplus`。
2. **寄存器参数（`entry_live_in`）**：
   - 对每个 GPR `r`：若 `r` 在入口所有路径**读前未写**，且不是"入口保存后自己恢复"的 callee-saved
     暂存，则 `r` 是 incoming 值候选。
     - `ECX` 候选用作 `this`（MSVC 成员）或 fastcall 第一参 / usercall 参；具体语义由调用点/方法槽/
       表证据决定。
     - `EDX` 候选为 fastcall 第二参 / usercall；**不要**因为调用者在 call 后读 EDX 就把 EDX 定为返回
       （见 2.4.4）。
     - `EAX/EBX/ESI/EDI/EBP` 只有在"读前未写、且没有在入口保存"时才是 usercall 候选；
       保存后使用是 callee-saved 暂存（`sub_407540` 的 EDI 先 `xor edi,edi`、EBX 后 `push ebx`/
       `mov ebx,eax` → 不是参数）。
     - `EBP` 作为帧指针时永远不是参数；`ESP` 不是参数。
     - 16/8 位子寄存器访问（`ax`/`dx` 等）记录 `access_width`，host 参数仍用**整个 32 位寄存器值**
       （`u32`）以免丢高位；解析为 `Reg(r,width)`。
     - 64 位参数若在寄存器对（usercall/fastcall 变体；例如 `EDX:EAX`/`ECX:EDX`）→ `RegPair(reg,
       reg_hi)`；host 参数仍为 `u64`；必须有"两半都在入口读前未写"的机器证据；不要凭 `.c` 的
       `__int64` 猜。
   - 记录**位置类型**：`Reg(r)` / `RegPair(r,hi)` / `Stack(off,size)` / `SretPtr` / `VarargBlock`。
   - `this` 位置若为 ECX（或调用点/方法 slot 明确是 thiscall）→ `is_this=true`，否则若 COM stdcall，
     this 只是 `Stack(arg0)`；`is_this` 是描述字段，不改变 host 调用（仍按位置传参）。
3. **参数顺序（host 参数顺序，规范且稳定）**：
   - 先 `sret` 参数（若有，显式 `g32`）；
   - 再 **ECX 位置的 this/参数**、**EDX 位置的参数**（按 fastcall 语义）； 
   - 再其余寄存器参数按固定顺序 `EAX, EBX, ESI, EDI, EBP`（若存在 usercall）； 
   - 再栈参数（地址升序）； 
   - 最后 `arg_area`（若 `ArgAreaMode::InMemory`）。
   - 该顺序写入 `GuestAbi.params` 并决定 Host 签名；位置信息同时保留用于调用方校验。
4. **arg-area 模式判定**：若以下任一成立 → `ArgAreaMode::InMemory`（栈参数全部通过 guest 内存区传递，
   host 签名用 `g32 arg_area`，不再把栈参数做成 typed 值）：
   - `arg_address_taken` 对任一栈参数为真；
   - 有 `ByvalAggregate` 参数；
   - varargs；
   - 栈参数中存在大小 >4 的聚合/向量（以 `g32` 内存方式传递）；
   - 03 明确该函数需要在 `va_start`/聚合拷贝中对栈参数区取地址。
   否则 `ArgAreaMode::Direct`（标量栈参数做成 typed host 参数）。
5. **寄存器参数地址**：guest 编译器若对寄存器参数取地址，会先落局部槽；这是函数内部行为，不改变
   ABI（寄存器参数仍是 typed 值），由 03 的 SSA 处理；不要把"局部槽被取地址"误判成栈参数。
6. **置信度**：body 读出 + 至少一个调用点/接口原型一致 → `confirmed`；只有 body 或只有调用点 → 
   `inferred`；只有 `.c`/`.lst`/推断 → `hint_only`；矛盾 → `conflict`。具体值见 §4 `Confidence`。

**反例核对（必须复现）**：

- `sub_401080`/`sub_401100`：`this` in ECX，stack 参按 4 字节；thiscall 真实样例。
- `sub_40ED40`：fastcall，ECX/EDX + 2 栈参，`retn 8`。
- `sub_4DCD50`：ECX/EDX + 2 栈参，正常返回 `retn`（0）且调用方 `add esp,8`（`0x4DD9BB`）→
  `cleanup=caller`；**不**照 `.c` 的 `__fastcall` 写 callee cleanup。
- `sub_407540`：`ecx=this`；EBX/EDI 是保存/暂存，**不是参数**；`0x4078C2`/`0x4078C8` 写 EAX/EDX → 返回 EDX:EAX。
- `sub_407CD0`：body 只读 `arg_0`；4 个调用点（`0x40B4E4/0x40E888/0x40FD25/0x432665`）推 8 B
  并在调用后 `add esp,8` → 参数 1 个 + `callsite_surplus=4 B`；不是 sret。
- `sub_4B87B0`：机器确认 `arg0` 起 264 B 的 byval 复制与 `retn 108h`；`.c` 标 `this@ecx`，ECX 是否
  真的是 this 要走 body liveness 确认（夹具中验证）；`.c` 的 63 个形参（248 B）是错误展开，
  记录 conflict。
- `sub_4DDEB0`/`sub_4E0600` 等 `.c` 标注的 fastcall 风格参数、以及 82 个带注解定义：**必须逐个走
  liveness**；不能因为 `.c` 标注 `@<edx>@<ecx>` 就直接采用。
- **`this_unused` / 空输入目标**：若 target entry liveness 不读 ECX（且没有真实 `this` 参数），记
  `GuestAbi.this_unused=true`；若同时不读任何栈/寄存器输入（如 `sub_4D3DA0` 的 `xor eax,eax; retn`），
  target required inputs 为空。`this_unused` 不是 expected ABI 的 thiscall 标签，也不改 target 的
  `AbiId`；它只参与 §2.6.4 的兼容关系（expected thiscall 可用 `ThisUnused`/`UnusedInputs` 接受）。

#### 2.4.4 返回类判定算法

返回类 = **被调方正常返回点的定义值** ∩ **调用方返回点使用**，并区分"定义来源"：

1. **候选位置**：`EAX`（32 位值）、`EDX`（仅当被调方正常返回路径定义它且与 EAX 构成 64 位链时）、
   `ST0`（x87 返回值）、`XMM0`（SSE 返回值）、其它寄存器（usercall 特殊返回）。`EFLAGS` 不在内。
2. **EAX**：若正常返回路径定义 EAX（含由某个 callee 返回/入参透传）且至少一个调用点读取它作为返回
   （读前未重新定义）→ `return I32`；若调用点都忽略但 body 在 `ret` 前的值明显为计算结果 → 可标
   `I32`（`inferred`），否则 `void`。读取 EAX 作为 caller-local 但 EAX 已被调用方后续指令定义 → 不算返回使用。
3. **EDX:EAX**：
   - 必须**被调方**正常返回路径确实定义 EDX（如 `cdq`/64 位运算/`mov edx,高半`，或尾调/尾壳目标返回 64 位）；
   - 并且**调用方**在返回点使用 EDX（例如 `0x4D7679`/`0x4D767D`、`0x4BC509` 分存 EAX/EDX）；
   - 两者同时成立 → `return I64`；
   - **只有调用方看 EDX 而 callee 不写 EDX（`sub_4E2100`/`sub_4CF2D0`/`sub_47CC10`）→ 不是 64 位返回**；
     EDX 是 caller-local，记录 `caller_local`。`.c` 写 `__int64` 只作 hint。
   - 若 callee 在所有正常返回都写 EDX 作为 EAX 的配对（如 `cdq`），但**当前所有调用点都不消费 EDX**
     → 记 `edx_defined_possible_i64`（不直接选 I64；直接调用可忽略高半，若运行时调用需要高半而
     未声明 → `return_missing`）。有地址取用/回调合同的，按合同或 override 决定。
   - `sub_407540`/`sub_4BF8D0`/`sub_4D7100` 是正例；`.c` 可能只写 `int`。
4. **ST0**：
   - 被调方正常返回路径在 `ret` 时 ST0 有值（来自本函数 x87 计算或某个 call 的返回值透传/尾调目标），
     且调用方在返回点消费 ST0（`fstp/fst/fadd/...`）→ `return F64`（或 F32，由 09 的 double 模型统一）；
   - `sub_4CF190`：`.c`/`.lst` 写 void，但 `0x4CF1B1 call sub_4CF130` 后 ST0 未被消费、唯一调用点
     `0x4CDC56` 后 `0x4CDC5B fstp [ebp+var_8]` → ST0 double；390/391 的 ST0 调用点中它是唯一 .c 错标。
   - `.c` 的 void 不影响；`.lst` 头也不影响。
5. **XMM0**：SSE 代码路径返回浮点/`__m128` 时；value 类是 float/double 或向量。向量按 2.4.6 走显式
   输出槽；float/double 与 ST0 的 value 类相同，但 **guest 返回位置**（ST0 vs XMM0）必须记录并校验。
6. **sret**：仅当同时有：隐藏指针参数、被调方写入该指针指向对象、被调方返回该指针/void、调用方
   分配返回对象并传指针、调用约定与 `ret imm` 支持隐藏指针字节 → `return Sret`（见 2.4.6）。
   **AGE 本轮没有确认实例**（`.c` 0 个 `__return_ptr`；`sub_453FA0` 的 `0x4956FC` 后 `add esp,24h`
   对应 9 个普通参数，是 out 参数，不是 sret）；字段必须保留，默认不启用。
7. **其他寄存器返回类**：若正常返回路径定义非 EAX/EDX/ST0/XMM0 的寄存器（usercall/低层 helper）→
   `ReturnKind::OtherRegs`，记录 `return_registers`；按 3.1 走显式返回槽（host 不依赖非标准寄存器）。
8. **返回类 vs 调用方消费**：
   - 调用方只消费 EAX、而 callee 返回 EDX:EAX → 兼容（低 32 位）；调用方只消费 EAX、callee 返回
     32 位 → 兼容；
   - 调用方消费 EDX:EAX、callee 只返回 EAX → **不兼容**（机器上高半是垃圾/ caller-local）；
     记录 `return_conflict`（除非 callee 是 thunk 且实际目标返回 64 位，按 2.4.7 传播后解决）；
   - 调用方不消费返回值 → 任何返回类都兼容（host 调用丢弃结果）；
   - 返回位置类（ST0 vs XMM0）不一致：C++ 值类型相同但 guest 机器位置不一致 → 记录
     `return_location_conflict`；除非源码/ABI 证明是同一约定的不同编译路径，否则不静默修正。
9. **`.c` 返回值噪声**（如 `sub_44AD70` 返回 `__m64 *` 但调用点不读 EAX）不能作为合同。

#### 2.4.5 清栈责任 / `ret n` / calling-convention 标签

- `cleanup` 字段 = `{owner: Caller|Callee|Unknown, ret_imm_bytes, normal_ret_count, caller_add_esp}`。
- 只统计 **owner 正常返回范围** 内的返回；handler/chunk/funclet 内的 `retn` 不进。混合函数（14 个
  EH 混合）先按范围过滤；若正常返回有多个不同 `ret imm` → `ret_imm_conflict`，用 `stack_arg_reads`
  推断栈参数量，不因为多个 ret imm 就 abort（除非无法建立参数区）。
- **handler/catch/funclet 代码可以落在 owner 的 proc 同一段地址范围内**：`sub_40A4C0` 的
  `0x40A858 retn`（catch 续延）与 `0x40A899 retn 0Ch`（正常返回）同属该 proc。因此正常返回的过滤
  不能只看 `.lst` 的 chunk 声明；必须使用 EH 元数据/handler/funclet 范围（03 提供原始事实；02 建立
  EH 窗口/归属；06 消费语义计划）。
- 纯尾跳：若所有出口都是尾跳且目标 ABI 已知 → 传播目标的 `cleanup`（只作参考；host 调用不使用）；
  带参数 setup 的尾壳不传播 caller cleanup，按自己的调用点证据。
- **calling-convention 标签**：由位置向量 + cleanup 组合后**派生**：
  - 无寄存器参 + caller 清栈 = `cdecl`（有 varargs → `varargs`）；
  - 无寄存器参 + callee 清栈且 `ret imm == stack bytes` = `stdcall`；
  - ECX this + callee 清栈 = `thiscall`；
  - ECX+EDX 参数 + callee 清栈 = `fastcall`；
  - 其它位置组合/清理不一致 = `nonstandard`（可附加 `usercall`/`userpurge` 提示）。
  - `sub_4DCD50` 的位置像 fastcall 但 cleanup=caller → 标签 `nonstandard`（不是 fastcall）；
    `sub_407540` ECX this + EDX:EAX → thiscall（位置/cleanup 匹配的派生标签）。
- 标签只用于诊断/`.c` 冲突报告；**不使用标签选 host 调用约定**。

#### 2.4.6 varargs / `va_list` / byval / sret / 特殊返回

**varargs**（**guest/T 与 host-owned 两类**，A7/A24/A35）：

- 识别：
  - 函数体把某栈参数槽的**地址**（`lea reg,[frame+off]`，如 `sub_4BFD50` 的
    `0x4BFD66 lea eax,[ebp+ArgList]`，`ArgList=byte ptr 0Ch`）作为 `va_list` 传给
    `_vsprintf_s`/`__vsprintf_s_l` 一类，或沿该指针对栈参数做变长读取；
  - 或接口原型（`wsprintfA`、`_sprintf_s`、`_printf`、`_vsprintf_s` 等）明确为 `...`/`va_list`；
  - `.c` 的 `...` 数只是线索（`.c` 68 行含注释/cast，不是 68 个站点）；**guest varargs 调用点 =
    6 个 guest 自定义函数 252 + `_sprintf_s` 365 + `_printf` 5 = 622**；`wsprintfA` **68 个 host-owned
    可见点（61 direct + 7 IAT）另计**，不与 622 相加；另有 7 个 `va_list` 型。
- **guest/T varargs 记录**：`varargs=true`、`host_varargs=false`、`fixed_stack_bytes`（首个变参槽之前的
  固定栈参数字节）、`first_vararg_stack_off`、`va_list_repr = g32`（指向首个变参槽的 32 位 guest 指针）、
  `va_block_materialized=true`；可选 `vararg_slot_count=true`（仅当该入口需要显式槽数）。
- **host-owned varargs 记录（10/11 host-owned shim，如 `wsprintfA`；不含 T 的 `_sprintf_s`/`_printf`）**：`varargs=true`、`host_varargs=true`；
  固定前缀参数/返回按 `GuestAbi`；**函数表标 `HostVarargs`（§4.1），不套固定 `InvokerFn`**；调用点的
  **每点固定 vararg 槽数 0–7（静态已知）** 是 guest 4 字节槽数，生成调用把它作为 host `u32` vararg 传入；
  不走 guest `arg_area`/guest `va_list`；不生成 per-arity wrapper。
- **host 侧规则（按两类）**：
  - **guest/T varargs**：host 签名**不使用 C++ `...`**；用固定参数 + **`g32 arg_area`**（必要时再加
    显式标量 **`u32 slot_count`**；见 §3.1/§3.3）。guest `va_list` 永远只是 guest 内存里的 32 位指针；
    03 的 guest 变参函数调用和 T 的 CRT 变参按此物化。
  - **host-owned varargs**：`wsprintfA` 等由 10/11 自己实现的入口**可以直接是 host C++ 变参函数**
    （`...`）。生成调用点把每个 guest 4 字节栈槽作为 host `u32` vararg 传入（**64-bit/double 占两槽**）；
    shim 用 **host `va_list`** 读 `u32` 槽后按格式串重建（`FormatService`）；**不走 guest `arg_area`/
    guest `va_list`**；不生成按 arity 的包装函数。`wsprintfA` 的 68 个可见点均为静态 direct/IAT（T1），
    每点 vararg 槽数 0–7；IAT 槽/合成 `guest_fn32` 只在 `IatSlotPlan` 需要时物化，物化值不变。函数表/调用点必须带 host-varargs 标记，不能套固定
    `InvokerFn`（也不能用 T4 帧 invoker）。
- **C 默认提升**：variadic 部分的 `float` 提升为 double（占 8 字节槽）；`int` 4 字节；`__int64` 8 字节；
  聚合按 guest 布局。**guest/T** 的 arg-area 按此布局物化；**host-owned** 由调用点把 guest 槽作为
  `u32`（64-bit/double 两槽）传入，shim 在 `va_list` 里按 u32 槽重建。
- **三类实现口径**：
  1. **guest 变参函数体**（6 个 guest 定义，`sub_408050`/`sub_4A1C50`/`sub_4BFD50`/`sub_4BFDA0`/
     `sub_4BFE00`/`sub_4C8EE0`）：由 03 从 guest 机器码生成，按 `ArgAreaMode::InMemory` 签名
     （固定+可变栈参数都在 `arg_area`）；`va_list` 是 `g32`；可选 `u32 slot_count` 不传给普通
     guest 函数体（除非函数体本身需要）。
  2. **T 的 CRT 变参**（`_sprintf_s` 365、`_printf` 5；**A35 已裁决 T**）：按 guest varargs
     （`g32 arg_area`/guest `va_list`，同 1）；**不走 R/F、F 不用、不调用 `FormatService`**；
     `_vsprintf_s` 等是显式 `va_list` 参数（不是 `...`），仍按 guest `g32 va_list`（T）。
  3. **host-owned 入口**（`wsprintfA` 68 点；10 的 shim；**不含 A35 的 `_sprintf_s`/`_printf`**）：
     host 函数直接 C++ `...`；生成调用按静态 arity 把 guest 4 字节槽作为 host `u32` vararg 传入；
     shim 用 host `va_list`；**不生成 per-arity wrapper**；函数表标 `HostVarargs`、无固定 `InvokerFn`；
     `FormatService` 接受 host 槽读取器/`va_list`（A24，仅 host-owned 入口如 wsprintfA）。
  - 10 的 `VarArgSpan` 删除；**guest/T 的 `CrtVarargsContract`/`CrtArgReader` 以 `arg_area`/`g32 va_list`
    为输入**；**host-owned 入口（`wsprintfA` 等；不含 A35 的 `_sprintf_s`/`_printf`）的 `FormatService`
    以 host `va_list`/槽读取器为输入**；不另立 host 聚合结构（N3）。
- `sub_4BFD50`/`sub_4BFDA0`/`sub_4BFE00`/`sub_4C8EE0`/`sub_408050`/`sub_4A1C50` 六个 guest varargs 定义，
  252 个直接调用点；`_sprintf_s`（365）、`_printf`（5）是 **T 的 guest CRT 变参**；**6 guest 自定义 252
  + 365 + 5 = 622 个 guest varargs 调用点**。`wsprintfA`（**68 可见 = 61 direct + 7 IAT**）是 **host-owned
  host-varargs**（10），另计、不与 622 相加；`_vsprintf_s` 等是显式 `va_list`（T/guest `g32`）。
- `.c` 的 `wsprintfA` 多种 cast（`int (*)(_DWORD,const char*,...)`、`void (*)(CHAR*,const char*,...)`、
  `void (*)(int,const char*,...)`）不产生多个目标 ABI：以 10 的 Win32 原型为 canonical，cast 之间
  的返回忽略/首参类型差异按 2.4.8 记录为 variants。

**guest `va_list`（guest/T 路径）**：

- 类型 = `g32`（首个变参槽地址）；**不是 host `va_list`**；`va_start`/`va_arg`/`va_end` 在 03/05 中按
  guest 4 字节槽模型 lowering；02 只记录表示与 first offset。
- **host-owned varargs 例外**（`wsprintfA` 等，A7/A24）：shim 内部用 **host `va_list`** 读取调用点传入的
  host `u32` 槽；这是 host 实现细节，不把 host `va_list` 当 guest `va_list`，也不改变 IAT 合成值/表项的
  按需物化规则（§2.6.1/§3.4）。

**byval 聚合**：

- 参数 = `ByvalAggregate(size)`；在 host 签名中通过 `arg_area` 的 guest 内存传（**不**用 host 按值
  聚合参数）。调用方把实参**复制**到 arg-area 的对应偏移（保持 guest 布局/对齐），callee 读写该块；
  生命周期到调用返回（与 guest 栈参数一致）。
- 证据：`byval_copy_shape` 的 `rep movsd`/memcpy 范围 + `ret imm` + 调用方 `sub esp,N`/`rep movsd`
  （`sub_4B87B0`）；若只是读 4 字节字段，不要把所有聚合误判为 byval。

**sret**：

- `GuestAbi.sret = {present, pointer_param_index, pointer_loc, returns_pointer, size?}`；
  host 签名显式 `g32 sret` 参数（不依赖 host sret）。
- 识别候选：callee 写 `*arg` 且在返回路径把该 `arg` 放进 EAX/返回；caller 先分配返回对象再传指针；
  caller 忽略/接收 EAX；callee 的 `ret imm` 比普通参数多 4；`.c` 把隐藏返回指针写成普通指针参数。
  仅 `.c` 指针返回不算。
- **AGE 目前无确认实例**；保持字段、默认 `present=false`；若发现候选必须走 `abi_overrides`/人工核实
  （报告 §2 已把 sret 全量清点列待核）。

**其他特殊返回**：

- `__m128`/向量：value class=`V128`，按 §3.1 用显式 guest 输出槽（16 B），host 不用按值向量返回；
  记录 guest 返回位置（XMM0 等）。
- 多寄存器返回（非 `EDX:EAX` 的 usercall 返回）：`OtherRegs`，显式输出槽按寄存器/值映射；host 不
  假定宿主寄存器返回。
- **helper 内部 ST0 输入**（`__ftol2_sse` 等）：不是普通函数的参数；`HelperAnnotation.st0_in=true`，
  由 11/03 处理；不进入业务 `GuestAbi.params`。
- **flags 返回**（`__CIsqrt` 链 ZF）：`HelperAnnotation.flags_contract` 手动标识；不进入业务返回类，
  也不作为签名门禁（D8）。

#### 2.4.7 尾跳 / thunk / wrapper 传播（不动点）

- 对每个正常出口为 `jmp target` 的函数：
  - **纯 tail alias**：body 只是 `jmp target`（或仅 `nop`/相同参数无改写）→ 两个 EA 是同一函数的别名；
    函数表项 `alias_of`；只生成一个 host 函数；ABI = target ABI。
  - **wrapper**：body 在 `jmp` 前改写参数寄存器/压栈（如 `sub_476710`：`mov ecx, dword_55E1BC;
    jmp sub_407540`）→ 独立函数；其参数 = 自己 entry 读前未写的值（`sub_476710` 不进入参：它自己
    生成 ECX）；返回类 = target 返回类（`sub_407540` 的 EDX:EAX 沿链传播）；不继承 target 的假参数
    （`sub_407540` 的 `@<ebx>/@<edi>` 不在 wrapper 上出现）。
  - **返回类透传**：若某个 normal return 前最后一步是 `call T` 且 T 的返回值未被消费（或由 T 赋值
    后直接返回），F 的返回类可沿 T 传播（`sub_4CF190` 通过 `call sub_4CF130` 的 ST0 结果透传）。
  - 传播用 worklist 不动点：初始化已知证据（调用点/原型/body），沿 tail 边传播；环上无外部证据 →
    `unknown`（trap/abort，按 §5）。对 `sub_407540` 的 `.data` 表项 `0x526BD4 -> sub_476710`：表项
    是地址值；wrapper 的 ABI 由上述规则得出，表项的 ABI tag 随之确定。
- **import/export thunk**：`jmp [IAT]` / `jmp impl`（AGERC 导出是 5 字节 thunk；`_GetInstance@0`
  `0x10033121→0x10034D50` 等）→ 解析目标；导出名修饰（`@N`）给出 stdcall 字节数提示；若 thunk 目标
  的 ABI 与导出约定冲突 → `export_abi_conflict`（EA + 名称 + 目标 ABI）。函数表项可把 thunk EA 映射
  到实现（alias）或生成一个 typed wrapper（导入 thunk 走 shim）；两者对 guest 值等价。
- **adjustor thunk**（`loc_4D6E80`/`loc_4D6E70` 等 vtable 指向 proc 内 entry）：独立 host wrapper；
  入参含 `g32 this`（按其真实位置），在 guest 内存/SSA 上做 this 调整（加/减常量）后调用目标 typed
  host 函数；参数/返回沿目标 ABI；其 `FunctionEntry` 有独立 EA/表项（`AdjustorThunk`），不把目标
  函数体再复制一份；ABI 的 this 调整量记录在 thunk 元数据中（03 生成）。

#### 2.4.8 多签名 / 函数指针 cast

- `FunctionEntry.variants` 记录声明/使用处的**合同变体**：`.c` 定义类型、`.c` 函数指针 cast、API
  回调原型、导出名修饰、vtable 槽/COM 接口原型、`.lst` 注释；每个带 `source`、`confidence`、call sites。
- **canonical ABI 以 body+机器证据为准**；`variants` 不改变生成的 host 函数（不产生多个 host 函数），
  除非是 10/11 的 shim/API 侧需要不同原型（由 10/11 注册各自的 typed 入口）。
- 兼容规则（call site 的 `CallShape` vs canonical）：
  - **提供位置 ⊇ 目标所需位置**：同一位置/宽度/类别必须一致；多余提供的参数值忽略并记
    `callsite_surplus`。`sub_407CD0`（1 读、调用点 8 B）属于此类；`ret`/`caller add esp` 的差异只记录。
  - **目标需要的某个位置调用方没有提供** → `arg_conflict`（构建错误；这会让原机器读垃圾/UB）。
  - **返回消费**：见 2.4.4 第 8 条；不兼容 → `return_conflict`。 
  - **cleanup 差异**（`sub_4DCD50`、`sub_4D6D90` 的 stdcall vs cdecl 清理）在 host 模型下**不作为
    失败条件**；仅记录 `cleanup_variant`，因为参数位置相同、host 调用不依赖 guest ESP。
  - **不同寄存器位置的“同一参数”**（例如 cast 把 ECX 参数挪到栈）→ `location_conflict`；不静默适配。
- 已知必须能表达的例子：`sub_4D6D90`（1 参 cdecl vs 2 参 stdcall 指针）、`sub_4E3720`（4 参 vs 5 参）、
  `sub_407CD0`（1 读/2 推）、`wsprintfA`（3 类 cast）、`sub_407540`（假 EBX/EDI）、`sub_4CF190`
  （void vs ST0 double）。它们同时是 §6 的回归夹具。
- 不继承旧 AOT 的 `Conv` 三值/入口派发表；也不要求每个 variant 生成一个入口。

#### 2.4.9 特判机制与数据结构

- **`abi_overrides`**（构建期人工数据，按 EA）：
  ```
  { ea, module, expected_abi, reason, evidence_ea[], verify_fixture, owner }
  ```
  用于：机器证据不足（如解码失败/无 proc/无调用点但关键）、已知 `.c` 错误但机器证据需人工确认、
  多签名/函数指针 cast 的最终裁决、sret 候选确认。override **不能**无理由写；必须带 EA/证据/夹具；
  构建报告列出所有 override 及其命中的 EA。
- **`AbiConflict`**：`{kind, fn_ea, site_ea, fields[], evidence[], severity}`；kind 至少：
  `cfile_mismatch`（`.c` 与机器）、`callsite_surplus`（信息级）、`arg_conflict`、`return_conflict`、
  `return_location_conflict`、`cleanup_variant`、`location_conflict`、`stack_bytes_conflict`、
  `ret_imm_conflict`、`sret_candidate`、`chunk_owner_conflict`、`code_overlap`、`decode_incomplete`、
  `mid_entry_conflict`、`unknown_abi`、`hidden_output_candidate`。
- **特判判定顺序**：机器证据 → 若冲突/不足 → 查 `abi_overrides` → 若无 → 记冲突并按 §5 处理。
  `.c`/`.lst` 永不直接写 override。
- `helper` 的内部约定（ST0 in/out、EFLAGS ZF、`__CI*`/`__ftol2*`）走独立 `HelperAnnotation`（11 提供），
  不属于 `abi_overrides`（它们是 helper 合同，不是业务签名）；02 只把它挂在 `FunctionEntry.helper` 上。

#### 2.4.10 生成器的身份边界（EA/函数名不是 ABI 来源）

- **原则**：EA、函数名、`.c`/`.lst` 名字、导出名只是**证据/诊断/外部契约**的锚；**不是** ABI、arity、
  参数位置、返回类、vararg 形状、this 规则、cleanup 或 trap 行为的来源。分析/设计阶段可以人工看代码
  决定“要支持哪些形态/规则”，但必须把结论落成**通用分析事实/关系**或**显式数据记录**，不能写成
  “`sub_abc` 是 ABI2，所以为它生成 ABI2”的生成器分支。
- **ABI 事实的来源**：`AbiFacts`（body entry-live-in/寄存器与栈读写、保存恢复、返回定义集、栈差、
  调用点提供值、返回消费、尾跳、vararg/this liveness）由通用分析产生；`GuestAbi`、`this_unused`、
  `params`/`return`/`varargs`、`FunctionEntry`、`FnTableEntry`、`accepted_abi_ids`、`AbiCompat` 都是
  **分析输出数据**。生成器只读这些数据/通用关系，不按 EA/名字 `switch`/`if`。
- **identity-aware（允许）**：
  1. **外部 PE import/export/shim/CRT 契约**：10 的 `ShimCatalog`、11 的 `CrtManifest`、PE import/export
     名/序号；身份来自外部契约，ABI/行为仍由数据给出。
  2. **模块根/函数表数据**：`ModuleFnDesc`、根清单、函数表 entry（含 `accepted_abi_ids`/`compat`）。
  3. **显式批准/覆盖清单**：`T4Approval`/`T4ApprovalManifest`、`abi_overrides`/`AbiOverride`、
     `NormalExitSpecial`、`HelperAnnotation` 等；必须有 reason/evidence/fixture/owner，且作为数据进入
     报告；不是默认规则。
  4. **诊断/日志**：site EA/函数名用于消息/报告，不改变生成行为。
  - 除此之外，**生成器不得按函数名/EA 选择 ABI、arity、参数/返回、vararg、cleanup、T4 或其它行为**；
    不得硬编码 `sub_*`/`__*` 名称分支。本文中的 `wsprintfA`/`_sprintf_s`/`__CxxThrowException` 等
    名称属于外部契约/route 数据（10 `ShimCatalog`/11 `CrtManifest`/06）或样例；生成器从数据读取，
    不按名称硬编码。`sub_4D3DA0`/`sub_4B5A30` 等在本文件是**测试/样例/回归锚**，不是 per-EA 规则。
- **`sub_4D3DA0` 的写法规约**：unused-this/共享 return-0 支持必须是 §2.6.4 的通用 `this_unused`/
  `accepted_abi_ids`/`AbiCompat` 关系；`sub_4D3DA0` 只作为样例/夹具。一个 EA 一个表项，25 个 vtable
  槽由同一 `FunctionEntry` 的兼容集合表达；不得写“`ea==0x4D3DA0` 时特殊处理”或按 25 个槽伪造入口。
- **人工 override 的边界**：`abi_overrides` 可以按 EA 记录人工裁决（允许的 identity-aware 数据），但
  02 的生成器只查表/泛化规则，不把该 EA 编译成代码分支；无理由的 override 不允许（§5/§6 报告）。
- **12 检查**：生成产物/源码不得出现按函数名/EA 选择 ABI/arity/行为的 per-EA 分支（允许的来源仅上述
  4 类）；报告列出所有 identity-aware 记录及证据；`sub_4D3DA0` 的 25 槽兼容通过通用 accepted set
  验证，不通过 EA 特判。

### 2.5 `.c` / `.lst` 的使用方式（降权/校验）

- **`.lst`**：
  - 用途：函数/chunk 范围候选、名字/可读性、xref/`offset` 提示、`retn`/调用约定注释、collapsed 声明。
  - 校验：所有 `proc`/collapsed 区间必须按 EA 从 PE 字节重解码后再用于范围/指令；不可解码区间
    （`_memcpy` 等）由 03 处理，02 不因 `.lst` 声明就假定完整；`.lst` 的 `retn` 计数不直接当函数返回
    （含 EH catch 的 `retn`；14 mixed）。
  - 权重：只用于候选/交叉核对；与机器事实冲突时机器胜。
- **`.c`**：
  - 用途：候选签名（返回类型/约定/`@<reg>` 注解）、调用者/被调者关系、cast 列表、结构体猜测。
  - 校验：定义计数 3802；`#define __thiscall __cdecl`（第 29 行）说明它自身改写过；`__usercall`/
    `__userpurge` 原型在 Function declarations 区是注释；定义里 59/82 个含 `ebx/esi/edi/ebp` 注解。
  - 明确反例（必须进报告/夹具）：`sub_4CF190`、`sub_407540`、`sub_4B87B0`、`sub_407CD0`、
    `sub_4D6D90`、`sub_4DCD50`、`sub_4BF8D0`、`sub_4D7100`、`sub_4E2100`、`wsprintfA` cast、
    `sub_44AD70`（返回噪声）。这些函数的 `.c` 差异记录为 `cfile_mismatch`，**不影响**由机器证据
    得到的 ABI；需要人工确认的进 `abi_overrides`。
- 不把 `.c` 行号当锚；锚一律 EA（AGENTS §6）。

### 2.6 调用目标解析

#### 2.6.1 解析类别（构建期决定 + 运行期动作）

| 类别 | 条件 | 运行期/生成动作 |
|---|---|---|
| **T0 直接 guest 目标** | `call rel32` / 尾跳解析到唯一 `FunctionEntry` | 直接调用该条目生成的 typed host 函数；不查表；校验调用方提供的位置覆盖目标参数 |
| **T1 静态 import/IAT/thunk** | IAT 槽已知（D7）；import 原型由 10 给；thunk 解析；**`call [IAT]` 与 `mov reg,[IAT]; call reg`（reg 唯一来源 IAT、只作 call target）均按 T1 直接绑定**；**假设槽未被 guest 改写**（发现写 IAT 槽/import thunk 槽 → 该站点不再静态绑定：有期望 ABI → T3，ABI 未知 → T5；**不自动 T4**） | **03 直接生成真实 host 调用**（`call [IAT]` 不 load IAT；`mov reg,[IAT]; call reg` 折叠寄存器后直接调用）；**不生成 `lookup_fn32`/IAT load/invoker**；`guest_fn32`/表项仅在 guest 数据读/取址/真正未知间接调用时按需物化；全部折叠且无数据读 → 不写合成值/不建表（§3.4.1/§4.1）。若 import 无实现：trap 入口；host-owned varargs 入口按 `HostVarargs` 直接可变参数调用（§2.4.6/§3.4） |
| **T2 唯一/同类间接目标** | vtable 槽候选集、函数指针表、回调注册点解析到候选集；所有候选 `AbiId` 相同（exact；共享 stub 的 expected 差异走 T3 兼容关系，§2.6.4） | 生成 typed trampoline（tag check）；运行期 tag/ABI 不兼容 → **T5/trap/abort（不自动 T4）**；静态候选唯一且确定 → 可按 T0 |
| **T3 运行期目标、已知/预期 ABI** | GetProcAddress（常量名/已知导出）、COM 接口槽、跨模块导出、API 回调、**共享 stub 的期望 thiscall/多签名槽** | 运行期查表得 entry；验证 **`Compat(expected, entry)`**（`accepted_abi_ids`/`this_unused`，§2.6.4；不是只比 `abi_id`）；匹配 → 按 expected 的 typed trampoline 调用适配入口；不匹配/不在 accepted → **T5/trap/abort**；ABI 未知 → T5 |
| **T4 例外（仅批准站点）** | **只有 `T4ApprovalManifest`（默认空）中按 `site_ea`/`function_ea`/owner/reason/evidence/`abi_id` 批准的站点**；不是默认/兜底；未批准 → 不得生成/使用 T4 | 构 `GuestCallFrame`（调用方提供的位置值 + arg-area）；按 entry 的 `AbiId` 调 invoker；entry 无 ABI/缺位置 → abort；03 只对批准站点生成 T4，12 构建期拒绝未批准 T4 |
| **T5 非法/不可解析/默认** | 表 miss、中段入口、EH chunk/funclet、handler stub、unloaded、**ABI 未知**、**T1/T2/T3 tag/ABI 不兼容且无批准 T4**、**不在 accepted_abi_ids** | trap/abort（§5）；不猜、不静默 no-op |

- **T0 的直接目标**仍须做调用方兼容校验（提供的参数位置/返回消费 vs 目标 canonical）；不兼容 →
  `arg_conflict`/`return_conflict`（构建错误，或 override）。
- **T2 候选集**由 03/02 的静态解析提供：
  - **vtable**：从数据表/vtable 扫描（`??_7` 线索 + RTTI COL + 对象构造/字段写入）得到槽候选；
    `call [reg+disp]` 的 reg 若可追溯到已知 vtable（或其集合）→ 该槽候选；否则候选为未知。
    审计 vtable 323 个、条目约 2411–2427（尾部判定口径不同）；每个条目目标必须是一个入口（adjustor
    拆分见 §2.2.4）。guest C++ 虚方法通常是 thiscall（this in ECX），以目标 body 确认；同一槽跨所有
    候选类的 ABI 若一致 → 用该 `AbiId`（候选/已知期望 ABI → T2/T3）；**若不同，先按 §2.6.4 对 target
    的 `accepted_abi_ids` 逐 expected 检查：全部兼容 → 各 expected 按 T3/适配入口；不能覆盖 → 静态报告
    `vtable_slot_abi_mixed` + 该站点按 T5/trap（不自动 T4；只有站点列入 `T4ApprovalManifest` 才可 T4）**。
    示例：`sub_4B5A30` 的 `0x4B5A51` 调用点按候选 vtable/ABI → **T3**（typed trampoline/兼容校验），
    不是默认 T4。
    共享 return-0 stub `sub_4D3DA0`（`xor eax,eax; retn`）是 25 个 vtable 的共同目标：仍**一个
    `FunctionEntry`/一个表项/一个 `guest_fn32`**，通过 `this_unused`/`accepted_abi_ids`/`AbiCompat` 接受
    兼容的 thiscall/多签名 expected（§2.6.4）；25 个槽不产生 25 个入口/AbiId。
  - **COM**：接口/槽原型由 10 提供（COM 在 x86 上是 stdcall；`this` 是首个栈参，不是 ECX）；宿主 COM
    vtable 物化在 arena，槽值为**合成 `guest_fn32`**，每个 (interface, method) 一个稳定唯一值（不可多槽
    共用同一值，以免 tag/诊断丢失）；guest 实现 COM 对象的槽值为 guest method EA，按目标分析 ABI。
    调用点仍是通用 `call [reg+disp]`，运行时通过槽值查表 → 目标 ABI；如静态知道接口类型 → T3（用
    entry 的兼容集合验证 expected，§2.6.4）；未知/不在 accepted → T5/trap（不自动 T4）。
  - **函数指针表**：表中 32 位值 = 目标 `guest_fn32`；表本身不带类型。若表项/使用点有接口原型 → T3；
    无原型/ABI 未知 → **T5/trap**（只有批准站点才 T4）。vtable 的静态条目可能指向 adjustor thunk
    （`sub_403240` 在次级表 `0x51D8BC` slot1 等），按入口拆分处理。
  - **回调注册点**：WndProc `0x4B92F0`、`EnumFontFamiliesExA` 的 `Proc` `0x45EAC0`、winmm `fptc`
    `0x4D5E40`、`_set_se_translator` `0x4539B0`、`_set_new_handler` `0x453A00`、`_atexit`/`_onexit`、
    `CreateThread` start、`timeSetEvent` 等 → API 原型（10/11）+ 注册点 → T2/T3；原型/ABI 未知 →
    T5/trap（不自动 T4）；回调 expected ABI 若 target 有 accepted set，按 §2.6.4 兼容关系校验；回调可由
    宿主线程进入（D4 的 WinMM/DirectSound），函数表查找/注册必须线程安全（§3.4）。
  - **跨模块**：01 在每个模块装载时注册 `(module_id, rva, ABI)`；`GetProcAddress` 返回模块加载后的
    EA（guest export）或 shim 合成句柄；导出名修饰（`_GetClassObject@4` 等 `@N`）与目标 body ABI
    交叉校验；`@N` 提示 stdcall 的栈字节数（`_GetClassObject@4` 提示 4 字节，实现 `0x4B52F0`；
    AGERC 的三个导出名同样给 `@N` 提示），但最终以机器 body/override 校验为准。
  - **GetProcAddress**：
    - guest 模块 export → 返回其加载后 EA（值=EA），表项已有；ABI 取模块分析结果 + 导出名修饰。
    - 系统 DLL export → 返回合成 `guest_fn32`；10 注册原型/ABI；未实现 API 也返回一个**trap 句柄**
      （调用即响亮停，带 module!name）而不是 0，除非 API 语义要求失败码（由 10 定）。
    - 未知名称/未知原型 → 若 API 约定允许（名字 runtime）返回 trap 句柄或 0（按 Win32 失败码，10 定）；
      任何被调用的句柄必须有 ABI 或 trap；不能“无标签”。
    - 常量名字的 GetProcAddress 可在构建期标记预期 ABI（T3），但运行期仍按 D7 走注册表。
  - **`EncodePointer`/`DecodePointer`（A27）**：
    - 10 的 shim 实现为对 32 位 guest 值的**可逆双射**（进程内稳定）；值可以是**数据**（如
      `ThrowInfo`/TypeDescriptor、`__ExceptionPtr` 的编码对象）或**函数**（如 `GetProcAddress`
      结果）。**02 只解析被识别为函数值、且已 Decode 的 `guest_fn32`**；数据值（包括 Decode 后的
      guest 数据地址）**不得进入/被解析为函数表入口**。
    - 对函数 `guest_fn32` 做 Encode 后若不 Decode 直接调用 → 表 miss（编码值不是有效入口）→ abort；
      这是 Windows 语义下也非法的用法。Decode 后用于数据访问的指针（如 `ThrowInfo`）不因它恰好在
      模块 EA 值域就查函数表；08/10 负责数据/函数身份区分；02 的 `lookup_fn32` 只被调用点/回调
      注册明确当作函数目标时调用。
    - 与 CRT `_atexit`/`doexit` 的 sentinel 比较（`0x4F0941`）必须由 10/11 对齐：若表项存储的是
      编码值、doexit 先 Decode 再比较，则编码必须使该 sentinel 的比较语义保持；**此项列 `待 11
      确认`**，不在 02 里静默选编码函数。
  - **`call ds:全局`（13）**：若全局在构建期/初始化时有已知写入（如 `dword_55E1B4` 来自 AGERC
    `_ShowDialog@12` 的 GetProcAddress 结果），记录目标候选与 ABI（T3）；否则 **T5/trap**（不自动 T4）。
    `dword_55E1B8` 等同样；不假定其 ABI。
  - **`call [ebp+var]` 局部函数指针**：03 的指针流分析；有唯一/候选目标 → T2/T3；否则 **T5/trap**
    （不自动 T4）。
  - **`call reg`（3028）**：来源细分只确认了总数（审计的 2631/167/36/182/12 是审计读数，未独立复核）；
    02 要求 03 给每个站点的**来源证据**（对象字段/vtable/IAT 槽/调用返回值/回看无写者/全局）；**唯一来源
    为 IAT 且只作 call target 的 `mov reg,[IAT]; call reg` 折叠为 T1 直接 host 调用；其他无法静态证明的
    进入 T3/T5（不自动 T4；只有批准站点可 T4）**。`call` 返回值作为函数指针（GetProcAddress/EncodePointer
    等，审计 36）由 10 的导出/编码机制处理。
  - **IAT 静态绑定/直接展开**：`call [IAT]` 与 `mov reg,[IAT]; call reg`（reg 唯一来源 IAT、只作
    call target）由 03 **直接生成 host 调用**，不经过 `lookup_fn32`/IAT load/invoker；`guest_fn32` 不是
    调用中转。若 03/01 发现写 IAT 槽、写 import thunk 槽或运行期替换函数指针，相关调用点不能继续用
    T1 静态绑定：有期望 ABI → T3 typed trampoline（兼容校验），ABI 未知 → T5/trap；**不自动降级 T4**。
  - **IAT 物化边界**：只有 guest 数据读、取址、或真实未知间接调用需要 `guest_fn32`/表项；若该 IAT 的
    所有使用都已折叠且无数据读，01 不写合成值、02 不分配值/表项；`mov reg,[IAT]; call reg` 不因“寄存器
    间接”自动降级 T3——唯一来源且只作 call target 就是 T1 直接调用。
  - **import thunk**：`call j_*`（398）与 `jmp [IAT]`（poly）→ T1 直接 host 调用；IAT 槽初始值是 hint/name
    RVA 不是宿主地址（`startup-loading.md` §0）；**只有需要物化时才由 01 写合成句柄**；数据目录[12]
    不可信，槽集合按 descriptor 求（01）；`jmp [IAT]` 不作为运行期 lookup。
  - **跨模块反向依赖**：AGERC `_DllMain@12`（`0x10034CA0`）在 attach 里 `GetModuleHandleA(NULL)` +
    `GetProcAddress("_GetClassObject@4")`（`0x10034CDE`/`0x10034CF9`）；返回的是 AGE 模块导出 EA；
    之后 AGERC 用它取 `"AGE:reg"`/`"AGE:IAGEService"` 对象。函数表必须支持：主模块 export 查询、
    跨模块 `GetProcAddress`、返回 32 位 guest 函数指针并能被 `call reg` 解析（T1/T3）。**本版固定
    基址**（AGE `0x400000`、AGERC `0x10000000`）；导出 thunk/函数 EA = `固定 base + RVA`，不做
    `.reloc` 重定位；基址冲突启动 abort（A4；重定位是未来独立设计）。

#### 2.6.2 间接目标标签规则

- 每个函数表项都有 `AbiId` 标签；**T1 不查标签**（静态编译期已确定），但生成器做编译期兼容校验。
  T1 的 host-varargs 入口按 `HostVarargs` 直接可变参数调用（§2.4.6/§3.4），不套 `InvokerFn`。
- T2 按同目标/同 `AbiId` 的 typed trampoline 校验；**T3 使用 `Compat(expected, entry)`**（§2.6.4）：
  expected E 通过 `entry.accepted_abi_ids`/`this_unused`/`AbiCompat` 兼容（不只是 `abi_id` 相等）→ typed
  trampoline/适配入口；不匹配/不在 accepted → **`abi_mismatch` trap/abort（T5）**；**不自动转 T4**。
  ABI 未知 → T5/trap。T3 的 expected `AbiId` 仍在调用点/接口原型一侧；target 的 `abi_id` 不因
  `this_unused`/accepted set 改写。
- **T4 仅按批准**：只有 `T4ApprovalManifest`（默认空）中的站点（`site_ea`/`function_ea`/owner/reason/
  evidence/`abi_id`）可生成/使用 T4；未批准站点不得进入 T4。**有 expected ABI 时 T3 优先**；T4 仅用于
  ABI 未知（或 T3 不适用）且已批准的站点。T4 的 invoker 按 target 自身 `AbiId`
  拆参/写回，但**要求**调用方 frame 覆盖 target 所需位置，否则 `arg_missing` abort；T4 仍记录
  `expected_abi` 与实际 tag 的差异为诊断，不静默改语义。
- 03 只对已批准站点生成 T4；12 构建期发现未批准 T4 站点即失败/报告；**默认审批清单为空**；`T4Approval`
  类型/字段见 §4.1。所有 tag 比较是**结构键**（§3.1/§4.1），不是字符串散列；碰撞必须构建期检测
  （同 key 不同形状 → 构建错误；key 用稳定序列化/枚举比较，不只 64 位 hash）。
- **共享 stub**：一个 target 的 `accepted_abi_ids` 可包含多个 expected `AbiId`，但仍是 target 自身一个
  `abi_id`/一个表项/一个 `guest_fn32`；为每个 expected 只生成/复用适配入口，不复制 25 个入口。

#### 2.6.3 runtime / 回调 canonical ABI 条目（review-a L2）

> 这些入口的 **ABI 条目/`AbiId` 归 02**；route/owner/语义归 06/07/10/11。每个条目有确定的 canonical
> `AbiId`（同结构签名可共享同一 ID；**不得由 06/07/11 各自复制成第二套**）；06/07/10/11 引用 02 的
> 同一 ID。02 不把这些当普通业务 guest 函数体**翻译**：runtime/CRT 函数按 11 的 `CrtManifest` route
> （R/T/…）处理；Win32 API 按 10 的 shim 处理；但入口/ABI/表项（address-taken/间接调用需要时）由 02
> 登记。`CrtEntry`/`CrtManifest` 映射见 §4.2.2。

| 入口/回调 | EA（证据） | canonical ABI（`GuestAbi` 视图） | 02 表/条目 | route/owner（11/06/07/10） |
|---|---|---|---|---|
| `__CxxThrowException@8` | 0x4E8A6E；374 个直接 call（含 hidden/dual-use） | cdecl，2 参 `(g32 pExceptionObject, g32 pThrowInfo)`，返回 void；`AbiId` = 该结构键（`[I32,I32] -> void`） | FunctionEntry/CrtEntryView（EA 0x4E8A6E）；若被取址/间接调用，函数表映射到 06 入口的 ABI | **R(06)**（11）；Stage 0 06 terminate stub；完整集 06 host throw；正常退出 S0-6 是 06 的 `NormalExitSpecial` override（不改变函数级 route） |
| `_set_se_translator` | 0x4E8C80；调用 0x4122CE/0x41389C | cdecl，1 参 `(g32 translator_fn)`，返回 `g32` 旧值；`AbiId` = `[I32] -> I32` | FunctionEntry/CrtEntryView；回调目标（如 `sub_4539B0`）按 callback ABI 登记 | 11 **T(A)**（写 guest PTD `+0x80`）；07 读；若 07 选 B 则 R(07) |
| translator 回调（`_se_translator_function`） | 安装目标 `sub_4539B0`（EA 由 02 发现） | cdecl，2 参 `(u32 exceptionCode, g32 exceptionPointers)`，返回 void；`AbiId` = `[I32,I32] -> void` | callback 入口/表项；`CallbackSpec` 由 07/11 提供 | 07/06 语义；11/07 调用；Stage 0 不消费；02 不构造 `SE_Exception` |
| `SetUnhandledExceptionFilter`（UEF） | C 初始化器 #7 `0x503DFE` 安装；`__CxxUnhandledExceptionFilter` 回调 0x503DBC（11 证据） | stdcall，1 参 `(g32 filter_fn)`，返回 `g32` 旧值；`AbiId` = `[I32] -> I32` | 10 shim 的合成 `guest_fn32`/表项；回调目标（`sub_503DBC`）按 callback ABI | 10 API/S；07 语义；11/01 调用；Stage 0 不调 guest UEF（登记差异） |
| `RaiseException` | IAT 0x51D1DC；4 点（0x47F8A5/0x4E8AB0/0x50567A/0x50C5A9；11 证据） | stdcall，4 参 `(u32 code, u32 flags, u32 nargs, g32 args)`，返回 void；`AbiId` = `[I32,I32,I32,I32] -> void` | 10 shim 的合成 `guest_fn32`/表项 | 10 S / 07 语义；Stage 0 → 07 终止；完整集 07/06；正常路径不调 |
| `_set_new_handler` | 0x4122D8 安装 `sub_453A00` | cdecl，1 参 `(g32 handler)`，返回 `g32` 旧值；`AbiId` = `[I32] -> I32` | FunctionEntry/CrtEntryView + callback 入口 | 11 T；06/11 语义；回调 `sub_453A00` 按 callback ABI |
| `_atexit`/`_onexit` 回调 | `loc_51C310/51C340/51C370` 等 | cdecl，0 参，返回 void；`AbiId` = `[] -> void` | callback 入口/表项 | 11 CRT/启动；01 启动表；02 ABI/表 |
| `_initterm`/C/C++ 初始化表回调 | 0x51D520/0x51D568 等表项（01/11 证据） | cdecl，0 参，返回 void（`__initterm_e` 回调返回 int 的条目按原型） | callback 入口/表项 | 11/01 启动；02 ABI/表 |
| WndProc | `sub_4B92F0`（WNDCLASSEXA.lpfnWndProc） | stdcall，4 参 `(g32 hwnd, u32 msg, g32 wparam, g32 lparam)`，返回 `u32`（LRESULT）；`AbiId` = `[I32,I32,I32,I32] -> I32` | callback 入口/表项 | 10/05；Window 消息；同线程 |
| `CreateThread` start / WinMM `fptc` / `EnumFontFamiliesExA` Proc / COM 方法 / FLS callback 等 | 见 §2.6.1 回调注册点 | 由 **10 的 `CallbackSpec`/接口原型**给 `GuestAbi`（stdcall/cdecl/线程规则）；02 只以该 ABI 分配 `AbiId` 并建 callback 入口 | callback 入口/表项；10 的 catalog 引用 | 10/05（线程/上下文）、07/06（异常边界）；02 不猜原型 |

- **varargs 按 guest/T vs host-owned 区分**：guest/T 的变参按 §2.4.6/§3.3 用 `g32 arg_area`
  （+可选 `u32 slot_count`），`CrtAbi::VaListPtr`/`VarargsGuest` 的映射在 §4.2.2；**host-owned**
  的 `wsprintfA`（68 可见点：61 direct + 7 IAT，静态 T1、每点 vararg 槽数 0–7）是 host C++ `...` 入口，
  shim 用 host `va_list`/`FormatService` 读 host `u32` 槽（不是 guest `arg_area`/guest `va_list`）；
  `_sprintf_s`/`_printf` **A35 已裁决 T**：guest `arg_area`/guest `va_list`，不调用 `FormatService`；
  host-varargs 仅 `wsprintfA` 等 host-owned 入口（A7/A24）。
- **`__CxxThrowException` 的 `@8` 名称不改变 cdecl 2 参结论**（L2/11 §3.11.1）；该函数体不生成（R(06)），
  但 02 的表项/ABI 可供取址/间接调用/检查使用；06 的 stage0/full 入口由 `CrtEntry`/`CrtManifest` 关联。
- **回调入口的 ABI 校验**：10/07/11 在注册回调时必须带 `AbiId`；02 的表项按该 `AbiId` 校验；不匹配
  → 07 的 trap/`callback_abi_mismatch`（02 只给分类），不静默 cast（§3.6）。

#### 2.6.4 ABI 兼容关系 / shared return-0 / `this_unused`（review-2，冻结）

**问题**：`sub_4D3DA0`（`xor eax,eax; retn`）是 25 个 vtable 的共享 return-0 目标；机器体不读 ECX、
不读栈参数，返回 I32。接口槽可能期望 thiscall/不同签名；只用 `entry.abi_id == expected_abi` 会误拒。
不能为 25 个槽伪造 25 个不同入口，也不能自动 T4。

**冻结表示（一个 EA 一个入口）**：

- **一个 EA 一个 `FunctionEntry`/一个 `FnTableEntry`/一个 `guest_fn32`**。`sub_4D3DA0` 的目标 `abi_id`
  仍是其机器实际形状（required inputs 为空、返回 I32、`this_unused=true`）；**25 个 vtable 槽都指向
  同一个值/表项**，不是 25 个 `guest_fn32`/函数/入口。
- **`this_unused` 是 target 属性，不是 `AbiId` 后缀/独立 ABI**；`AbiId` 仍精确表示目标/调用形状。
  `accepted_abi_ids` 是同一表项内的兼容集合（含 target `abi_id` + 所有合法 expected `AbiId`，去重）；
  `compat` 保存每条 accepted 的类别、expected `HostTypeId` 和适配入口。
- 这样 25 个槽只产生**一个 entry**，最多 25 个（通常按 `HostTypeId` 合并、少于 25 个）**host 适配函数**；
  适配函数不是新的 `FunctionEntry`/`guest_fn32`，不改变 guest 可见地址/值。
- `AbiId` 不加 `this_unused` 位/不复制 25 个目标 `AbiId`；`this_unused` 只进入兼容关系与 table
  查询结果（`lookup_fn32` 的 `FunctionEntry`/`FnTableEntry` 暴露 `abi_id`/`this_unused`/`accepted_abi_ids`/
  `compat`）。

**ABI 兼容关系 `Compat(expected E, target T)`**（构建期计算并冻结到 `accepted_abi_ids`；运行期只查集合）：

1. **返回兼容**：`T` 的实际正常返回形状必须与 `E` 的返回形状一致（`ReturnKind`/class/size/定义位置；
   不隐式收窄/拓宽/忽略）。`T` 返回 I32 时，期望 void/f64/不同寄存器组合的槽**不兼容**。
2. **必需输入覆盖**：`T` 实际读取的每个 guest 输入位置（ECX/栈/EDX 等）必须由 `E` 以相同位置/
   类别/大小/宽度提供；缺一个或位置/类别不同 → 不兼容。`T` 不读的 expected 额外输入允许存在并被忽略。
3. **this 规则**：`T.this_unused=true` 时不读 ECX；`E` 的 thiscall/期望 ECX this 可作为被忽略输入，
   归入 `ThisUnused`/`UnusedInputs`；若 `T` 实际读 ECX，则 `E` 必须在 ECX 提供 `this`，不得用
   `this_unused` 豁免。`this_unused` 不是“忽略所有参数”的许可，仍必须过第 2 条。
4. **sret/varargs**：`HostVarargs` 目标不能走 T3（只能静态 T1）；其他目标的 sret/varargs 形状与
   expected 必须一致（不做隐式 varargs/sret 适配）。
5. **cleanup/`ret imm`**：只作 guest 调用元数据/诊断，**不参与 host-call ABI 兼容判定**（host 调用不靠
   guest ESP 清栈）；所以 `retn` 与 expected thiscall 的清理差异本身不拒绝。
- 兼容类别（`AbiCompatClass`）：`Exact`（expected==target）、`ThisUnused`（T 不读 ECX，expected 的
  this 被忽略，其他必需输入覆盖）、`UnusedInputs`（T 忽略 expected 的输入，含全部忽略；`sub_4D3DA0`
  属于此类且 `this_unused=true`）。类别是诊断/生成提示；行为由 `accepted_abi_ids`/`Compat` 判定；
  优先级：Exact > UnusedInputs（T 无必需输入）> ThisUnused > 不兼容。
- **兼容关系不是 `abi_id` 相等**：`accepted_abi_ids`/`AbiCompat` 是唯一允许的扩展；T2 的“同类”仍以
  exact/相同目标 ABI 为条件，**T3 使用本兼容关系**；T4 规则不变（仅批准站点，A33）。
- **25 槽兼容清单/冲突**：02/10 收集 25 个 vtable 槽的期望 `AbiId`，逐槽计算 `Compat`；通过者进入
  `accepted_abi_ids`，不通过者写入 `abi_compat_conflict`（`target_ea`/`slot_ea`/`expected_abi`/原因）
  并 **strict 构建 abort/报告**；ABI 未知的槽同样报告/abort。**绝不默认 T4**。本文件不虚构 25 个
  槽的具体签名；实际清单由 vtable/10 证据与 12 报告给出。若目标体实际读 ECX/栈参或返回不同，
  重新分析后按本关系重算；不兼容槽仍 report/abort。
- **生成/调用**：03 只对 `expected_abi ∈ accepted_abi_ids` 的 T3 站点生成 typed trampoline；若
  `expected_host_type` 与 target host type 相同，使用 target `host_fn`；否则使用该 `HostTypeId` 的
  `compat_host_fn`（按 expected host 签名接收、忽略多余输入、转发 target 必需输入、调用 target body）。
  适配入口不是新 guest 入口，不改变 target `abi_id`/地址/值；03 不得按 `abi_id` 相等单独生成。
  运行期 `lookup_fn32` 后若 `expected_abi ∉ accepted_abi_ids` → T5/trap（`abi_mismatch`）；不得 cast/
  降级 T4。静态 T0/T1 也使用同一兼容关系做编译期校验并选适配入口。
- **03/10/12 接口**：02 提供 `FunctionEntry`/`FnTableEntry` 的 `abi_id`、`this_unused`、`accepted_abi_ids`、
  `compat`；03 T3 生成/调用按兼容集合与适配入口；10 的 vtable/COM/回调 slot 提供 expected `AbiId`；
  12 校验 accepted 集合唯一/无冲突、25 槽共享 stub 只有一个 entry/值、冲突槽 report/abort 且无 T4。

---

## 3. 生成 / 运行期设计

### 3.1 Host 函数声明/类型与 ABI lowering

**生成物**（由 12 决定最终文件命名/分片；02 定义形状）：

1. `HostFn`：每个正常 guest 函数一个 C 链接/可 C 调用（C-compatible 类型）的 host 函数；
   符号 `lift_fn_<module>_<rva或ea>`（稳定排序；名字/EA 诊断字段保留）。
2. `InvokerFn`：每个 `AbiId` 一个（或按需生成）type-erased 入口：
   `void (*)(void* host_fn, const GuestCallFrame*, GuestRetBuf*)`；按 `AbiId` 把 frame 的值拆为
   host typed 参数、调用 `host_fn`、把返回值写入 `GuestRetBuf`。
3. `TypedTrampoline`：每个 `AbiId` 一个（按需）：
   `Ret invoke_<abi_id>(void* host_fn, <typed params>)`（`Ret`/参数来自 HostTypeSpec）；
   仅在 tag 匹配时使用。trampoline 的 C++ 函数指针 cast 是**每 ABI 一次**，不由调用点各自 cast。
4. `FnTableEntry` 的静态/dynamic 表（§3.4）；ABI descriptor 表（`abi_id -> GuestAbi`，供运行期
   invoker/diagnostics 使用）。
5. 若 `ArgAreaMode::InMemory`：`HostFn` 接收 `g32 arg_area`，不接收栈参数值；寄存器参数仍 typed。
6. sret：显式首参 `g32 sret`；返回 `g32`（若 `returns_pointer`）或 `void`。
7. **guest/T varargs**：`g32 arg_area`（固定/可变栈参数都在其中）；必要时再加**显式标量
   `u32 slot_count`**（`GuestAbi.vararg_slot_count`）；`va_first = arg_area + first_vararg_stack_off`；
   host 函数不接收 C++ `...`。`VarargBlock` 只是描述标记，host 类型是 `g32`/`u32`，不是按值 host 结构。
   **host-owned varargs**（10/11；`wsprintfA` 等）是 host C++ `...`：固定前缀按 `HostTypeSpec`，可变
   部分由 `HostVarargsEntry`/`CallShape.vararg_slots` 表示；不是 `g32 arg_area`。
8. 向量/聚合返回/多寄存器返回：显式输出指针 `g32 ret_slot`（或 sret 指针）；host 返回 `void`；
   只有标量（`u32`/`u64`/`float`/`double`）走 C++ 返回值。

**Host 签名构造（不依赖宿主调用约定）**：

```
HostParam list =
   for p in GuestAbi.params (sret 若存在已在首位；保持 params 顺序):
      sret/寄存器/this/标量栈参数 -> 对应 g32/u32/u64/float/double
      (仅 ArgAreaMode::Direct 的栈标量按类型；InMemory 的栈参数不单独出参数)
      VarargBlock 标记 -> 不是按值结构，展开为 g32 arg_area (+ 可选 u32 slot_count)
   + [arg_area? g32 arg_area]                            // ArgAreaMode::InMemory 或 varargs
   + [slot_count? u32 slot_count]                        // 仅 vararg_slot_count=true
   + [out_slot? g32 ret_slot]                            // 向量/多寄存器/非标量返回
HostRet = void | u32 | u64 | float | double               // 非标量走 out_slot
```

- **HostVarargs 例外**：host-owned varargs 入口不走上面的 `HostParam list` 固定签名；用
  `HostVarargsEntry`（固定前缀 `HostTypeSpec` + host C++ `...`）和调用点静态 arity（`CallShape.vararg_slots`）。
- **不生成（guest/T 路径）**：host `...`、host 按值聚合参数、host 聚合返回（sret 由我们显式传指针）、
  host `__stdcall/__fastcall/__thiscall` 属性、host `long double`；**host-owned varargs 例外**（10/11
  的 `HostVarargs` 入口）按各自声明的 host C++ `...` 走，不由 02 生成固定签名 wrapper。这样 guest/T
  的 sret/varargs/聚合与宿主 ABI 的解耦保持，host-owned 例外仅在 10/11 侧。
- **sret 特殊**：始终是显式 `g32 sret` 参数（不被 InMemory 省略规则吞掉）；若 `arg_area` 模式且 sret 的 guest
  位置是栈槽，调用方在 arg_area 对应槽写入同一指针值，供 guest 的取址/va 等特殊访问；正常代码通过
  typed sret 参数使用。
- 对 `caller`/`callee` 都是生成的 host 函数：同一份源/类型，编译器自动处理目标 ABI（MSVC x64 vs
  AAPCS64/Apple）；host 函数的机器 ABI 是实现细节，不是 guest ABI tag 的一部分（§3.7）。
- **C-compatible 边界**：生成函数与 shim 的跨 TU/跨语言边界只用 C-compatible 标量/指针/显式结构
  （`u32/u64/float/double`、`g32`、显式 `V128` 槽用 guest 内存），便于同进程内不同编译单元/工具链
  对齐；若同一编译器，C++ 链接也可，但**ABI contract 本身按 C-compatible 定义**。

**示例**（只给声明形状）：

| Guest | 推断后的 Host 声明（示意） |
|---|---|
| `sub_4CF190` (ST0 double, cdecl 2 栈参) | `double lift_fn(..., u32 a0, u32 a1)`（若 arg 不取址，Direct） |
| `sub_407540` (thiscall this in ECX; EDX:EAX; no stack) | `u64 lift_fn(u32 this_)` |
| `sub_4DCD50` (ECX/EDX + 2 栈参, cleanup=caller) | `void lift_fn(u32 ecx_a, u32 edx_a, u32 s0, u32 s1)`（若未取址 Direct） |
| `sub_4B87B0` (byval 264 B, ret imm 264；ECX 是否 this 由 liveness) | `void lift_fn(u32 ecx_arg, g32 arg_area)` |
| `sub_4BFD50` (guest varargs; fixed stack) | `u32 lift_fn(..., g32 arg_area)`（`va_first` 由 arg_area + off 计算） |
| `wsprintfA` (host-owned varargs，10 shim) | `int wsprintfA(g32 buffer, g32 format, ...)`；生成调用按静态 arity 把 guest 4 字节槽传为 host `u32` vararg（64-bit/double 两槽），无 per-arity wrapper |
| `__m128` 返回 | `void lift_fn(..., g32 ret_slot)`（16 B guest 槽） |
| `__int64` 返回 | `u64 lift_fn(...)` |
| sret（若启用） | `u32 lift_fn(g32 sret, ...)`（`returns_pointer`）/`void` |

**说明**：参数的 C++ 类型不区分 int/指针（全部 `u32`），因为方案 §1.9 不要求恢复 C++ 类型；
只需区分 32/64/float/double/向量/聚合，外加 sret/varargs 标记。这样 ABI 判定不被类型推断噪声污染。

**各 ABI 属性的 lowering（是否生成 wrapper）**：

| guest 属性 | Host lowering | 运行期 wrapper |
|---|---|---|
| 返回 EAX 32 位 | C++ `u32` 返回 | 无（编译器负责） |
| 返回 EDX:EAX (`__int64`) | C++ `u64` 返回 | 无（编译器负责；高半不经过 guest EDX） |
| 返回 float/double（ST0 或 XMM0） | C++ `float`/`double` 返回 | 无；guest 返回位置（ST0 vs XMM0）只在 `ReturnDesc` 校验 |
| 返回 V128 / 多寄存器 / 其他寄存器 | 显式 `g32 ret_slot`，host 返回 `void` | 无运行期翻转；caller 读 guest 槽 / invoker 解码写 `GuestRetBuf` |
| `__usercall`/寄存器实参（ECX/EDX/EBX/ESI/EDI/EAX/子寄存器） | 按 canonical 顺序的普通 C++ 参数（`u32` 等） | 无；参数位置在 `GuestAbi` 校验，host 不依赖 guest 寄存器 |
| `thiscall`/`fastcall` 位置 | 同上（`this`/前两参成普通 C++ 参数） | 无 |
| 清栈 `ret n` / 调用方 `add esp` | **不生成指令**；只存 `Cleanup` 元数据并校验参数区 | 无（host 调用/返回由编译器负责） |
| sret 隐藏返回 | 显式 `g32 sret` 参数（首参）+ 可选 `u32` 返回指针 | 无 host sret；caller 生成传 guest 对象指针 |
| byval 聚合参数 | `arg_area` 中的 guest 内存（host 不按值传聚合） | caller 复制进 arg_area；无额外运行期 wrapper |
| guest/T varargs / `va_list` | 固定参数 + `g32 arg_area`；`va_list=g32` | 无 host `...`；caller 物化 arg_area |
| host-owned varargs（10/11；`wsprintfA` 等） | host C++ `...` + 固定前缀；`HostVarargs` 表项（非固定 `InvokerFn`）；每点静态 arity 0–7，guest 4 字节槽→host `u32` vararg（64-bit/double 两槽） | 无 per-arity wrapper；shim 用 host `va_list`；不走 guest `arg_area`/guest `va_list` |
| 间接/运行期目标 | typed trampoline（tag 匹配）或（仅批准 T4 的）`GuestCallFrame` invoker | T2/T3 不匹配 → trap/abort；**T4 仅经 `T4ApprovalManifest` 批准**；见 §3.2/§3.5 |

### 3.2 `GuestRetBuf` / `GuestCallFrame`（type-erased 调用）

```
struct GuestCallFrame {
  guest_ea site_ea;              // 诊断
  u32 arg_area;                  // guest memory 中的栈参数区（若 materialized；0 = 未物化）
  u32 arg_area_bytes;
  u32 regs[8];                   // 调用方提供的位置值（EAX,ECX,EDX,EBX,ESP,EBP,ESI,EDI）
  u32 reg_mask;                  // 哪些寄存器位置有定义值
  u32 sret_slot;                 // 若目标/调用方有 sret 输出槽（也可在 arg_area/regs）
  u32 out_slot;                  // 向量/多寄存器/非标量返回的 guest 输出槽（§3.1）
  u32 extra_stack_words;         // 若调用方只给了一部分栈槽
  bool varargs_call;             // 调用方是 variadic 调用（arg_area 含变参）
  u32 first_vararg_off;          // 调用方实际布局（unknown target 时由调用方按自己的调用形态给）
  u32 vararg_slot_count;         // 仅目标/调用方声明时使用（显式 u32 slot_count）
  bool has_vararg_slot_count;
};

struct GuestRetBuf {
  u32 eax, edx;
  double st0;
  float f0;                      // 若目标返回 float（value class 区分）
  V128 xmm0;                     // 向量返回值（frame 路径由 invoker 从 out_slot 读出后填入）
  u32 other_regs[8];             // OtherRegs / 特殊返回（frame 路径由 invoker 从 out_slot 解码）
  u32 sret_ptr;                  // 若 sret 返回 EAX
  u32 defined_mask;              // 目标实际定义的返回位置
};
```

- **非标量返回**（`V128`/`OtherRegs`）在 host 签名里用显式 `g32 ret_slot`（`GuestAbi` 的 out 参数），
  host 函数把值写入 guest 内存；typed 调用方直接读该 guest 槽，frame/invoker 路径由 invoker 在调用
  后读该槽填 `GuestRetBuf`。这样 host 不需要按值返回聚合/向量，两个目标一致。
- Frame **只在调用边界存在**；不跨函数保存、不是 per-thread 机器状态、不是旧 `%GuestState`。
  它的字段是**本次调用的实参/返回值**，由调用点按自己的 `CallShape` 构造（栈参数区来自调用点的栈
  写/`push` 的 SSA 值，寄存器参数来自调用点的 SSA 值）。
- Invoker 对 target 的 `GuestAbi`:
  - `Direct`：从 frame.regs/栈 arg_area 取所需值，转为 host typed 参数；调用 `host_fn`；写 `RetBuf`。
  - `InMemory`：把 `frame.arg_area` 作为 `g32 arg_area` 传入；寄存器参数从 frame.regs 取。
  - 需要的寄存器位置不在 `reg_mask`、需要栈槽超出 `arg_area_bytes` → `arg_missing` abort
    （不读垃圾/不猜）。
  - 返回值按 target `ReturnDesc` 写入 `RetBuf`（EAX/EDX/ST0/XMM0/向量/其他/Sret）；调用方按自己的
    消费读取，忽略多余；若调用方需要的位置未被定义 → `return_missing` abort（或在编译期已报
    `return_conflict`）。
- **typed trampoline**：调用点若静态/运行期能证明目标与 expected **ABI 兼容**（`Compat`；§2.6.4，
  不只是 `abi_id == expected`）可直接传 typed 参数；其内部按 expected host 签名调用 target 的
  `compat_host_fn`（或 host type 相同时的 `host_fn`），不经过 `GuestCallFrame`。**不兼容/不在
  `accepted_abi_ids` → trap/abort（T5），不自动转 T4；ABI 未知 → T5/trap**。
- 直接 T0/T1 typed 调用不构 frame；T2/T3 只做 typed trampoline 校验，失败即 trap/abort；**只有
  `T4ApprovalManifest` 中批准的站点**才构 frame/调 invoker（T4；默认清单为空，见 §2.6/§4.1/§5）。
- **HostVarargs 入口**：host-owned varargs 的函数表项不套固定 `InvokerFn`，不能被 T4 frame invoker
  或普通 typed trampoline 当作固定签名调用；只有静态解析的 T1（如 `wsprintfA` 68 点）按已知 arity
  生成 host `...` 调用（§2.4.6/§3.4）；其它运行期目标 → T5/trap。

### 3.3 arg_area 布局、varargs、byval、sret

**arg_area 布局**（相对 `arg_area` 的字节偏移）：

- 第一栈参数（最左源码参数）在 offset 0；按 guest 栈升序排列。
- 每个 4 字节槽对应 guest `[esp+4+4i]`（callee 入口）/ `[ebp+8+4i]`；64 位/float/double/byval 占
  其 guest 字节；对齐按 guest 栈（4/8/16 由 03/05 给）。
- `fixed_stack_bytes` 之后的变参槽；`first_vararg_stack_off` 指向第一个变参槽（`sub_4BFD50` 的
  `ArgList=0Ch` → 固定栈参数占 4 B 时 offset=4；具体由机器证据给）。
- **byval 聚合**：调用方把实参对象按 guest 布局复制到 arg_area 对应偏移；callee 通过该内存读写；
  返回后丢弃。
- **取地址的栈参数**：直接使用该 arg_area 槽地址（guest handle = arena 基址 + 低 32 位；由 05/04
  保证）；不复制出第二份。
- **varargs 调用**：调用方把所有 variadic 实参按 C 默认提升/guest 布局填入 arg_area；调用方把
  `arg_area` 传给被调方；`va_start`/`va_arg` 在该 guest 内存上操作；`va_list` 是 `g32`。
- **sret**：调用方在 arg_area/返回槽分配对象（guest 内存），传 `g32 sret`（显式 host 参数），
  callee 写该对象；`returns_pointer` 时返回该指针；不把对象放进 host 栈/返回值。
- **lifecycle**：arg_area 属于调用方 arena 帧/临时调用区；被调方在其上读写；调用返回后不可再用
  （C++ 按值参数/返回的对象语义由 guest 对象自身布局/拷贝保持；若 guest 把 byval 参数地址逃逸，
  其原机器也会指向调用方栈，属于同一生命周期）。05/04 提供分配/对齐/内存访问 helper；02 只定义
  布局/生命周期合同（§4 待确认项）。

**guest/T varargs 的函数内部**：03/05 把 `lea [ebp+ArgList]`/`va_start` 映射到"`arg_area + first_vararg_off`
的 `g32` 值"；`va_list` 变量是 `g32`；`va_arg` 按 4 字节槽/类型大小推进。`_sprintf_s`/`_printf`
**A35 已裁决 T**，按此 guest 路径；`_vsprintf_s` 等显式 `va_list` 参数也按 guest `g32 va_list`（T）。

**host-owned varargs（10/11 例外，A7/A24）**：`wsprintfA` 等 host 入口直接是 host C++ `...`。生成
调用点按**静态 arity 0–7** 把每个 guest 4 字节栈槽作为 host `u32` vararg 传入（64-bit/double 两槽），
shim 用 host `va_list` 读取 `u32` 槽后按格式重建（`FormatService`）；**不走 guest `arg_area`/guest
`va_list`**，不生成 per-arity wrapper；函数表标 `HostVarargs`（§4.1）、无固定 `InvokerFn`；IAT 槽/
合成 `guest_fn32` 按 `IatSlotPlan` 需要时物化（物化值不变）。`wsprintfA` 68 可见点（61 direct + 7 IAT）均静态 T1；`_sprintf_s`/`_printf` 为 **A35 T**（guest `arg_area`/guest `va_list`，不调用 `FormatService`），host-owned varargs 仅 `wsprintfA` 等。

### 3.4 `guest_fn32` 函数地址表与运行时注册

#### 3.4.1 命名空间与值域

- `guest_fn32` 是 32 位值，**不是 host 指针**。两类：
  1. **guest 代码值**：`固定 base + rva`（**本版固定基址**：AGE `0x400000`、AGERC `0x10000000`；
     不重定位、不应用 `.reloc`；冲突启动 abort）。函数表以 `(module_id, rva)` 生成，值 = 固定
     base+rva；安装/装载只做激活，不改变 EA。**同一函数的值是常量**，不随装载变化（A4）。
  2. **合成 host 函数值**：由 **02 的确定性分配器**从 01/04 **保留值域窗口**（不是页区）取号；
     值稳定、唯一、**不复用**（模块卸载后保留 tombstone，指向已卸载/未映射目标 → `Unloaded`
     abort，避免旧函数指针打到新函数）。`0` 保留为 null（调用 → miss）。窗口本身只提供值域/
     不重叠校验（A11）；10 的 `ShimCatalog` 引用 02 分配的值，不自发号；**IAT 值由 `IatSlotPlan`
     按需物化**：只有 data/address/unknown-indirect 需要时才分配，01 写槽、02 表/10 catalog 取同一值；
     全部 T1 折叠且无数据读时不分配/不写/不建表（§2.6.1/§4.1）；12 校验唯一性/pin。
- **正常 guest `FunctionEntry` 都登记一条表项**（即使没有 address-taken），以便 EA 值精确解析、
  `mid-entry` 区分、以及未来忽略的取址不漏；C 侧大小约 5.5k+shims+dynamic，可接受。**IAT/host shim 的
  `FunctionEntry`/表项/合成值按 `IatSlotPlan` 按需物化**：`CallOnlyFolded` 且无数据读 → 无合成值、无
  IAT 写、无表项；`DataRead`/`AddressTaken`/`UnknownIndirect`/`IatWrite`/`Mixed` → 02 分配、01 写槽、表项可查
  （§4.1）。**EH chunk/funclet/handler stub 不登记可调用表项**；它们进入 `NonCallableRange` 索引（用于
  区分 mid-entry / non-callable 诊断）。
- **生成代码中的函数地址**：guest 函数值 = `固定 base + RVA`（AGE `0x400000` / AGERC `0x10000000`），
  生成代码/数据表里是固定值/常量（**不做 `.reloc` 重定位**；冲突由 01 启动 abort）。导出 thunk/
  vtable/数据表里的函数地址同理；01 的模块窗口/固定基址是所有地址值解析的前置条件，12 按固定
  基址 pin。重定位若将来要做，必须与 `.reloc` 应用、生成代码地址物化、函数表/导出 EA 和 12 pin
  一起作为独立设计（A4），本版不做。
- 直接调用不需要查表；函数表**只是"值 → 入口"的解析**，不是调用派发循环、不是块缓存、不是旧
  `lift_table.inc` 的 EA→LiftFn 入口表。直接目标在编译期静态绑定。**T1 的 `call [IAT]`/唯一
  `mov reg,[IAT]; call reg` 直接生成 host 调用（不 load IAT、不 lookup、不 invoker）；合成值不是
  调用中转**（§2.6.1/§4.1）。
- **`HostVarargs` 入口**：host-owned varargs 仍使用上述两类值（guest EA 或合成 `guest_fn32`）；
  值域不变；IAT 槽/合成值按 `IatSlotPlan` 按需物化，不另开地址空间；表项标 `FnKind::HostVarargs`/`HostVarargsEntry`，
  `wsprintfA` 68 点均静态 T1；不是 guest `arg_area` 路径（§2.4.6/A7/A24）。
- **函数表是分析输出数据，不是 codegen 的 per-EA 分支**：`FunctionEntry`/`FnTableEntry`/`accepted_abi_ids`/
  `AbiCompat` 由通用 `AbiFacts` 分析产生；生成器按 table/entry 数据解析/生成，不按函数名/EA 选择 ABI/
  arity/行为（§2.4.10）。identity-aware 只限外部契约、模块根/函数表数据、带证据的显式批准/覆盖、
  诊断/日志；`sub_4D3DA0` 只是样例/夹具，不是 `ea==...` 分支。

#### 3.4.2 表项与查找

```
struct FnTableEntry {
  guest_fn32 value;               // 32 位 guest 值（EA 或合成）
  FnKind kind;                    // GuestFunction/.../HostVarargs（host-owned varargs 入口）
  ModuleId module; u32 rva;       // code 值来源；EA = 固定 base+rva（本版不重定位）
  AbiId abi_id;                   // 目标机器 ABI 标签；unknown 时为 kUnknownAbi
  bool this_unused;               // target 不读 ECX this；兼容性属性
  std::vector<AbiId> accepted_abi_ids; // 含 abi_id + 所有兼容 expected AbiId（唯一；不是多入口）
  std::vector<AbiCompat> compat;  // 每条 accepted 的类别/HostTypeId/适配入口；按 HostTypeId 复用
  const GuestAbi* abi;            // 运行期 invoker/diagnostics
  const void* host_fn;            // 生成的 host 函数地址（C-compatible）；host-varargs 时为 C++ `...` 函数
  InvokerFn invoker;              // 固定签名入口；**host-varargs 时必须为空**（不能套固定 InvokerFn）
  bool is_host_varargs;           // host-owned varargs 例外（A7/A24）
  HostVarargsEntry host_varargs;  // is_host_varargs 时有效（fn/fixed_abi/fixed_arity/max_vararg_slots）
  u32 flags;                      // address_taken, live, unloaded_trap, not_generated, is_import, host_varargs
  const char* name;               // 诊断（module!name / 符号）
  guest_ea site_origin?;          // 动态注册来源（GetProcAddress/COM 等）
};
```

- 查找结果枚举：`Found` / `Miss` / `MidEntry{owner, offset}` / `NonCallableEh{owner}` /
  `Unloaded` / `UnknownAbi` / `NotGenerated`。
- 查找必须**精确匹配值**；不得"落在某函数范围内就近取入口"（除非结果用于诊断的 nearest 提示）。
  `MidEntry`/`NonCallableEh` 必须从 owner 范围/非可调用索引给出具体 owner 与偏移，并 abort。
- **静态表**：生成期生成（不可变；按 `value` 排序/哈希；开放寻址/二分皆可；02 要求确定性排序与
  重复检测）。
- **动态表**：`GetProcAddress`/COM/`LoadLibrary` 等运行期注册；append-only；值唯一。
- **线程安全**：静态表只读（可无锁）；动态注册在启动/装载期为主，但可能并发。要求：
  - 注册者持注册锁；向值槽**原子发布**（先写 entry，再 release 发布指针/size）；读者 acquire；
  - 查找热路径不做全局锁；旧 AOT 的哈希表/memo 思路可参考，但不能依赖固定生成物；
  - 注册只由 01/10 在受控点调用；不在任意 guest 代码中调用；函数表本身不是 guest 对象。

#### 3.4.3 运行时注册 API（02 拥有表/合成值；01/10 调用；04/05 提供内存/布局）

**合成 `guest_fn32` 的确定性分配（A11）**：

- 02 拥有命名空间 + 发号算法；01/04 只提供**保留值域窗口** `[value_base, value_base+size)`（不是
  页区/不提交页）与不重叠校验（`reserve/validate_synthetic_fn_range`）。10 的 `ShimCatalog` 引用
  02 的值；**IAT 仅按 `IatSlotPlan` 需要时物化，01 写槽/02 表/10 catalog 取同一值**；12 生成/校验唯一性与 pin。
- 值 = 值域内确定性索引（如 `value_base + 4*slot`）；**键** = 稳定有序的
  `(module_key/import或export key, COM interface/method 或回调原型 key, 版本/重载序号)`，按字典序
  排序后发号；同一键在本进程内返回同一值；**IAT 只在 `IatSlotPlan.materialize_value` 时按需分号**
  （`CallOnlyFolded` 且无数据读的不分配）；已知导出/COM 接口在构建期/装载前分完；动态
  （GetProcAddress/COM 对象/动态回调）从下一槽继续；**不复用**，模块卸载墓碑保留。
  值域/键的冲突由 02 报错，01/04 只保证值域不与其他地址空间重叠。此算法写入 12 的 pin/校验。
- API（02 定义；01/10 调用）：

```
// 唯一根注册路径（P6）：01 构造 ModuleFnDesc（§4.1），一次交给 02；02 派生 FunctionEntry/ABI
FnHandle register_module_functions(span<const ModuleFnDesc> descs);
// 低层单入口（非根）：02/03 发现/生成的 helper/thunk/额外入口；
// 必须已有 02 派生的 AbiId/HostFnPtr，不得替代 ModuleFnDesc 根注册
FnHandle register_module_function(ModuleId, u32 rva, AbiId, HostFnPtr,
                                  InvokerFn, const char* name, FnFlags);
// 合成 host 函数（10）：按需发号；10 catalog 引用；01 只在 IatSlotPlan.materialize_value 时写同一值
guest_fn32 alloc_synthetic_fn_value(const SyntheticFnKey& key);
FnHandle register_host_function(guest_fn32 value, AbiId, HostFnPtr,
                                InvokerFn, const char* module_name, FnFlags);
// 别名/thunk（目标必须已注册；不是根注册）
FnHandle register_alias(guest_fn32 alias_value, FnHandle target);
// 卸载/失效
void mark_module_unloaded(ModuleId);     // 保留值；后续查找返回 Unloaded/trap
// 查找
LookupResult lookup_fn32(guest_fn32);    // 精确；带诊断分类
```

**`ModuleFnDesc` 与根注册（P6；字段定义见 §4.1）**：

- **唯一根路径**：01 从 PE entry/DLL entry/export/初始化表/atexit 目标等根清单构造
  `ModuleFnDesc`，一次调用 `register_module_functions(span<const ModuleFnDesc>)`。`ModuleFnDesc`
  内含 `ea`/`module_id`/`root_kind`/可选 `export_name`/可选 `ordinal`/`owner`；**不再传
  `ModuleId`/`load_base` 参数**（固定基址由 01/12 的模块表确定；02 校验 `ea == 固定 base + rva`）。
  02 由 `ModuleFnDesc` 派生 `FunctionEntry`（`root_kind`/`root_owner`/`export_name`/`ordinal`）
  与 ABI（`GuestAbi`/`AbiId`/`HostTypeSpec`），并登记函数表；缺 ABI/重复根/EA 越界/冲突 → 构建错误。
  若 01 现有实现/文档仍写 `(ModuleId m, u32 load_base, span<...>)`，那是旧 wrapper；P6 canonical 为
  `(span<const ModuleFnDesc>)`，`module_id`/`ea` 在 descriptors 内、固定 base 由 01/12 模块表提供并由
  02 校验，不再单独传 base。
- **`declare_root` 已删除**（01 不再调用、没有兼容双路径）；`guest_fn32_of`/`abi_for_export`/
  `EntryInvoker` 也不再由 02 提供为根 API（01 的现行接口不要求；01 的 `EntryInvoker` 只是其对
  05/02/03 的 facade，不另定义 ABI/根）。若旧调用点仍引用 `register_runtime_target`，它仅是
  `register_host_function` 的非根兼容别名（01 不调用）；新代码用 `register_host_function`。
- **`register_module_function` 的关系**：只登记**非根**单入口（02/03 发现/生成的 helper、thunk、
  额外入口），必须带已由 02 派生的 `AbiId`/host 函数；**不用于 01 的 in-scope 根**（根的 ABI 必须由
  `ModuleFnDesc` 派生；根 EA 若仅经本接口注册而没有 `ModuleFnDesc` → `root_not_declared` 构建错误）。
- **`register_host_function`**：合成 host 函数（shim/COM/动态目标）注册，使用 02
  `alloc_synthetic_fn_value` 发号；**不是根**、不需要 `ModuleFnDesc`；host-owned varargs 入口用
  `HostVarargs` 标记 + `HostVarargsEntry`（`invoker` 为空，不套固定 `InvokerFn`）。**`register_alias`**：把已注册
  目标起别名（thunk/export alias），**不是根注册**。**`alloc_synthetic_fn_value`**：只发合成
  `guest_fn32`（值域由 01/04 保留；IAT 只在 `IatSlotPlan.materialize_value` 时调用，10 catalog/01 取同一值），
  **不创建根**。**`lookup_fn32`**：
  只查询/诊断，不注册。
- **IAT 按需物化（IatSlotPlan）**：03 给每 IAT 槽/使用分类（`CallOnlyFolded`/`DataRead`/`AddressTaken`/
  `UnknownIndirect`/`IatWrite`/`Mixed`）；`CallOnlyFolded` 且无数据读时 **不调用 `alloc_synthetic_fn_value`、不写槽、
  不建表**；需要时 01/10/02 取同一合成值，表项可查。`03` 的 T1 直接调用不调用 `lookup_fn32`；
  `IatSlotPlan`/值/表项/01 槽写入的不一致由 12 报告。
- **`lookup_fn32`/table 查询暴露兼容字段**：返回的 `FunctionEntry`/`FnTableEntry` 带 `abi_id`、
  `this_unused`、`accepted_abi_ids`、`compat`；03 的 T3 只用该兼容集合选 `compat_host_fn`，10 的
  callback/COM 槽按 expected ABI 查同一集合，12 校验。**共享 return-0 stub 仍一个 EA/entry/`guest_fn32`**，
  accepted 集合不是多个入口（§2.6.4）。
- **兼容查询辅助**：`const AbiCompat* find_compat(const FunctionEntry&/FnTableEntry&, AbiId expected_abi)`
  → 命中 `accepted_abi_ids` 的 `AbiCompat`（否则 null）；03 用它选 `compat_host_fn`，10 用它判
  callback/COM expected；只查询，不创建入口/不触发 T4。
- **`ModuleScope` 归 01/12**：01 只为本轮 in-scope 模块构造 `ModuleFnDesc`（AGE 恒在；AGERC 仅当
  scope 含它）；02 只消费这些 descriptors，不决定 scope、不为 scope 外模块造 ABI/body；scope 外导出
  由 01/10/11 回答（实现/trap，非默认 stub）。01 不再直接交 root 表，也不再调用 `declare_root`。
- **`HostVarargs` 表项（A7/A24）**：10 的 `wsprintfA` 等 host-owned varargs 入口用 `FnKind::HostVarargs`
  /`HostVarargsEntry`（无固定 `InvokerFn`；`is_host_varargs=true`），不是 guest `VarargBlock`. 只有静态
  解析的 T1 调用点（`wsprintfA` 68 点：61 direct + 7 IAT，每点 vararg 槽数 0–7；固定前缀 2）按已知 arity 生成 host `...`
  调用；IAT 槽/合成 `guest_fn32` 按 `IatSlotPlan` 按需物化。它不能作为 T4/frame/tag 校验目标；运行期目标为 HostVarargs 但
  站点非静态解析 → T5/trap。`_sprintf_s`/`_printf` **A35 已裁决 T**：guest `arg_area`/guest `va_list`，
  不调用 `FormatService`；host-varargs 仅 `wsprintfA` 等 host-owned 入口。

- **静态 IAT（按需）**：`call [IAT]` 与唯一 `mov reg,[IAT]; call reg` 在 T1 下直接生成 host 调用（不查表）；
  只有 `IatSlotPlan` 的 `DataRead`/`AddressTaken`/`UnknownIndirect`/`IatWrite`/`Mixed` 才由 01 写 `alloc_synthetic_fn_value(key)`
  得到的合成值（10 catalog 引用同一值），供 guest 数据读/取址/真正未知间接调用通过表解析；
  `CallOnlyFolded` 且无数据读 → 不分配、不写槽、不建表。
- **GetProcAddress**：返回 32 位 guest export EA（若 guest 模块）或合成句柄（shim）；返回前必须保证
  表项存在（否则 10 返回 trap/失败值，按 API 语义）。
- **COM**：每个 (interface, slot) 的合成句柄注册 ABI（x86 COM stdcall，`this` 在首栈参）；接口
  vtable 物化在 arena（10/04）；槽值必须是该句柄；10 的 `AddRef`/`Release`/方法实现为 host 函数。
- **回调 API**（10）：注册 guest `guest_fn32` 与 API 期望 `AbiId`；API 调用回调时用 `lookup_fn32` +
  tag/typed trampoline；**期望 ABI 不匹配 → `callback_abi_mismatch` 经 07 trap（不自动 invoker/T4）**；
  只有 `T4ApprovalManifest` 批准的回调站点才可用 invoker；10 若定义兼容适配则走适配并记录（默认严格）。
  线程入口（CreateThread/WinMM timer）把回调交给 05 的宿主线程/线程 ctx。
- **模块基址**：函数表项存 module/rva；EA = **固定 base + RVA**（AGE `0x400000`、AGERC
  `0x10000000`）；本版不重定位/不应用 `.reloc`；基址冲突由 01/04 启动 abort。不能把 AGE 常量套到
  AGERC；AGERC 导出 thunk 地址同样是固定 `0x10000000+RVA`。
- **函数表不是目录/COM 表**：COM 对象的 vtable 在 arena，函数表只解析槽值；防止把 host 指针放进
  guest 可读内存（方案 §1.10）。

### 3.5 间接调用生成流程（T2/T3/T4 伪代码）

```
resolve_site(site):
  if site.target is statically unique and entry found:
      compile-time check_call_compat(site.provided, entry.abi) -> error if not
      // host-owned varargs（HostVarargs，如 wsprintfA）：按静态 arity 0–7 直接发 host `...` 调用
      if site.host_varargs: emit host_varargs_call(entry.host_varargs, u32 slots...) // T1
      else: emit direct typed call(entry.host_fn, values...)                        // T0/T1
  else if site.has_expected_abi E:                        // T2/T3（已知/预期 ABI）
      entry = lookup(site.value)                          // runtime
      if miss/mid/etc -> trap
      if entry.is_host_varargs -> trap                    // 不可套固定 InvokerFn/T4
      if contains(entry.accepted_abi_ids, E):             // Compat(expected, entry)；§2.6.4
          emit invoke_<E>(entry.compat_host_fn_for(E), typed values...) // T2/T3 typed trampoline
      else:
          trap/abort(abi_mismatch)                        // T5；**不自动 T4**
  else if site.t4_approved:                               // 仅 T4ApprovalManifest 中的站点（A33）
      entry = lookup(site.value)
      if not Found -> trap
      frame = build_frame(site.provided_locations, site.stack_area)
      if entry.is_host_varargs -> trap
      invoke_frame(entry, frame)                          // T4（仅批准站点）
  else:
      trap/abort(unknown_abi)                             // T5；**没有默认 T4**
  // invoke_frame:
  //   if entry.abi is unknown/not generated/trap -> abort
  //   if entry needs locations not in frame -> abort(arg_missing)
  //   call entry.abi.invoker(entry.host_fn, frame, retbuf)
```

- **静态 T0/T1 的 `check_call_compat`** 也使用同一 `Compat` 关系；host type 不同则选 `compat_host_fn`，
  不是复制新入口（§2.6.4）。
- **T2/T3 不构 frame、不降级 T4**；T2 exact/同目标或 T3 的兼容关系不满足直接 trap/abort；T4 只有
  `site.t4_approved`（来自 `T4ApprovalManifest`，默认空）才可生成/使用；03 只对批准站点发 T4，12
  构建期拒绝未批准 T4。
- **共享 stub / expected 不同**：`entry.accepted_abi_ids` 可含多个 expected `AbiId`（`this_unused`/
  `UnusedInputs`，§2.6.4）；T3 用 expected 的 typed trampoline 调 `compat_host_fn_for(E)`；目标 `abi_id`
  不是 25 个，仍一个 entry/一个 `guest_fn32`。
- **T4 的 frame** 需要 03 的 `provided_locations`；`provided_locations` 由 03 给出（栈/寄存器/ST0/XMM
  的值与调用点 SSA 来源）；02 不重新推寄存器活跃性。未批准站点不要求/不使用 frame builder。
- **host-owned varargs** `HostVarargs` 仅允许静态 T1（如 `wsprintfA` 68 点）按已知 arity 生成 host `...`
  调用；不能套固定 `InvokerFn`、不能走 T4；非静态目标 → T5/trap。
- **不把 frame 传到被调方**：invoker 拆出 typed 参数后只调用 `host_fn`；guest 函数体看到的是普通
  host 参数/arg_area，不是 `GuestCallFrame`。

### 3.6 回调 / 宿主 → guest / COM 方向

- 10 的 shim 是真正的 host 函数；它需要调 guest 回调时，不能像旧 `GuestCallStack` 那样把参数压
  guest 栈 + 设 `take_control`（旧机制不继承）。它通过 02 的 API：
  - 若 API 原型的 expected `AbiId` 与 target **兼容**（`Compat`，§2.6.4；含 `this_unused`/`accepted_abi_ids`）
    且 target 已生成 typed host 函数 → 直接用 expected 的 typed 函数指针/适配入口调用；不兼容 →
    `callback_abi_mismatch`（经 07 trap）；不自动降级 frame/invoker。
  - 若只拿到 `guest_fn32` 且需要 type-erased → **只有该回调调用点在 `T4ApprovalManifest` 中批准**时
    才可用 `GuestCallFrame` + invoker（A33；frame 的栈参数区由 05/04 在宿主线程的 arena 调用区物化）；
    未批准/未知 ABI → T5/trap。目标按自身 ABI 拆参。
- **回调线程**：DirectSound feeder、WinMM 定时器回调等（`threads.md` §0）运行在真宿主线程；回调入口
  必须：查/注册表线程安全、每线程 guest ctx/TEB/TLS 由 05 提供、异常的跨界行为由 07/06 定义；02 只
  保证 ABI/入口解析函数是无共享可变态的（只读表/原子发布）。
- **COM host 对象**：10/04 在 arena 物化 vtable（32 位句柄槽）；每个槽对应一个 `ComMethod` 表项
  （ABI=COM stdcall）与 host typed 方法；guest 对槽值的调用按 §2.6/§3.5 解析；guest 实现的 COM
  方法若是某个 vtable 槽，槽值 = 方法 EA（表项按 guest 函数 ABI）。
- **`_atexit`/`_onexit`/`_initterm` 回调**：由 11 的 CRT 运行时代码调用；入口是 guest 函数（cdecl
  0 参等）；11 按 01/02 的解析调用（T0/T1 或回调路径）；`doexit` 的 `DecodePointer` 依赖 10 的
  `Encode/Decode` 语义。
- **异常/停止跨 shim 边界**：不在本模块设计；02 只要求 host 函数/回调的 C-compatible 签名不暴露
  宿主类型；停止/abort 由 10/07/12 的信号传递（本模块的 trap 是其中一种）。

### 3.7 两端 host lowering 分层（win x64 MSVC ABI / macOS arm64 AAPCS64/Apple）

**分层**：

| 层 | 内容 | 是否 target-dependent |
|---|---|---|
| L0 | `GuestAbi`（guest 位置/返回/清栈/sret/varargs/arg-area） | 否（共享） |
| L1 | **可移植 Host 签名规范**：标量 `u32/u64/float/double` + 显式 `g32` 指针/arg_area/ret 槽 | 否（共享） |
| L2 | Host C++ 类型/源（同一份生成源；编译器按目标 ABI 生成调用序列） | 源共享；**机器 lowering 由编译器** |
| L3 | 平台 helper（09 的 FP/向量/内建、10 的 shim 内部、05 的栈/线程、07 的 fault） | 是；但**不得**改变 guest 可见 ABI 描述/签名 |

- **为什么不需要 per-target ABI tag**：guest/T 函数**不使用**会引起 host ABI 差异的界面形态：
  - 不使用 host sret/按值聚合返回（guest sret/聚合一律显式 `g32` guest 指针/输出槽）；
  - 不使用 host `...`（**guest/T** varargs 用 arg_area；**host-owned varargs 例外**用 host `...`，
    仅限 10/11 的 `HostVarargs` 入口，见 §2.4.6/§4.1；其 guest 可见槽仍是 u32，不改变 guest ABI tag）；
  - 不使用 host `long double`/宿主向量返回/宿主寄存器约定；
  - 生成器不写 `__stdcall` 等宿主属性；全部使用编译器默认约定（host-owned `...` 由 10/11 声明）。
  因此两端**同一 C++ 函数类型**即可；编译器负责 MSVC x64 / AAPCS64 的具体寄存器/栈布局，且调用方与
  被调方在同一程序内使用同一签名/同一编译器。**旧 AOT 的 `%LiftEntry` 16 B sret/threshold
  （Win64 RCX sret、ARM64 x0/x1）不是本设计的约束**（只作为背景探针事实，见 `abi-signature.md` §1.6）。
- **标量返回**：`u32`/`u64`/`float`/`double` 在两端由编译器按各自 ABI 返回（Win x64 RAX/XMM0/…；
  arm64 x0/d0/…）；guest 只关心值，不关心 host 寄存器。`EDX:EAX` 映射到 `u64`，`ST0`/`XMM0` double
  映射到 `double`；guest 位置以 `GuestAbi` 记录，用于校验与 invoker，不是 host 参数位置。
- **arg_area/guest 指针**：`g32` 是 32 位 guest handle；两端的 host 内存访问经 arena base + handle
  （04/05）；host 指针不进入 guest 签名。`g32` 在 host 参数中是 32 位整数（可能 sign/zero 扩展由
  生成代码控制，02 记录宽度）。
- **逐形态两端 lowering（示意；host lowering 由编译器完成，不是 guest 合同）**：

  | Guest 形态 | Host 源类型/签名 | Win x64（MSVC ABI） | macOS arm64（AAPCS64/Apple） |
  |---|---|---|---|
  | `u32` 标量参数/返回 | `u32` | RCX/RDX/R8/R9/栈，返回 EAX/RAX | x0–x7/栈，返回 x0/w0 |
  | `u64`（`EDX:EAX` 返回） | `u64` | RAX（参数走整数寄存器/栈） | x0 |
  | `float`/`double`（ST0 或 XMM0） | `float`/`double` | XMM0 等浮点寄存器 | d0–d7/v0–v7 |
  | sret / byval 聚合 | 显式 `g32` 指针（首参 sret / `arg_area`） | 指针经宿主寄存器/栈；不触发 host sret | 指针经 x0–x7/栈；不触发 x8 host sret |
  | guest/T varargs | 固定参数 + `g32 arg_area` | 显式指针；不用 host `...`/va_list | 显式指针；不用 host `...`/va_list |
  | host-owned varargs（10/11；`wsprintfA` 等） | host C++ `...`（固定前缀）；调用点按静态 arity 传 host `u32` 槽（64-bit/double 两槽） | 编译器按 MSVC 变参 ABI；shim host `va_list` | 编译器按 Apple AAPCS64 变参 ABI；shim host `va_list` |
  | V128 / 多寄存器返回 | `g32 out_slot`，host 返回 void | 显式指针；不按值返回 | 显式指针；不按值返回 |
  | 寄存器参数（thiscall/fastcall/usercall） | 按 canonical 顺序的 `u32/u64/float/double` 参数 | 宿主普通参数（编译器分配 RCX/…） | 宿主普通参数（编译器分配 x0/…） |
  | 回调 | 同一 C-compatible 函数指针类型 | 编译器调用约定；宿主线程调用 | 编译器调用约定；宿主线程调用 |

  注：表中 host 寄存器只是编译器实现；两端的 guest ABI 字段（`GuestAbi`）**相同**。如果未来要把
  host 源类型改成按值聚合/向量返回，必须重新做两端 ABI 探针，不能复用本表。
- **C-compatible 边界**：生成函数与 shim 用相同头文件/类型；跨 TU 时以 C-compatible 类型 + 显式
  指针传递，避免 C++ ABI（名字修饰/异常类型/聚合）差异；不把 host 容器/异常类型穿过边界（10/12）。
- **两端验证**：对同一份 ABI 夹具在两端编译（不依赖 `%LiftEntry`）——标量返回/64 位/float/double、
  显式 sret 指针、arg_area、typed call、invoker、回调；检查生成的 Host 签名/类型和值不因目标不同
  而改变。真正的平台差异留在 05/07/09/10 层。

### 3.8 Stage 0 vs 完整集（生成形状）

- **正常函数/ABI/表/typed 调用/invoker**：Stage 0 与完整集**相同**；Stage 0 不能把 EH 帧函数
  "当无 EH 函数"而丢掉正常帧/正常清理；EH 序言/序言 helper 由 06 的 Stage 0 处理，02 给正确的
  参数基址（03 的帧模型）与入口所有权。
- **EH chunk/funclet/handler stub**：两阶段都识别并列入窗口，**不作为正常入口**、不生成可调用
  host 函数/表项；Stage 0 不翻译其 EH 语义，遇到 guest throw/fault 按 06 的 Stage 0 规则 terminate。
- **完整集**：02 的 `EhWindow`（02 拥有发现/归属：owner/chunk/funclet/handler stub EA）交给 06；
  06 生成 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan`（role/exit/state/try）按 EA 关联并做
  try/catch/cleanup 翻译；正常 ABI/表不因完整集改变。EH handler stub 仍不是正常入口；
  `_CxxFrameHandler3`/`__CxxThrowException` 等由 11/06 替换/路由，不作为业务 guest 函数调用；02
  仍为运行时/CRT 的 canonical ABI 条目提供表项（§2.6.3），不拥有 EH 语义。
- **正常退出**：`sub_412290` 的 `Command_Exit_Exception` throw/catch（`0x4123C4`/`0x413551`）在
  Stage 0 是否特判由 06/用户裁决（S0-6）；唯一数据项是 06 的 `NormalExitSpecial` call-site override
  （`call_ea=0x4123C4` + owner + Stage0 disposition；11 的 `CrtCallOverride` 引用它，03 消费，12 验证）；
  02 只把它当正常函数 ABI（无特殊签名）/函数表条目，不定义该 override，不替 06 决定。

---

## 4. 数据模型与跨模块接口

### 4.1 核心数据结构（字段级）

> 下列是**构建数据库/运行期查询**用的概念结构；实际 C++ 可用命名类型/枚举/数组/Span 实现。
> 所有 `guest_ea`/`guest_fn32` 为 32 位；`AbiId`/`HostTypeId` 用稳定结构键（枚举/序列化），
> 不用裸哈希当身份。**`FunctionEntry`/`FnTableEntry`/`accepted_abi_ids`/`this_unused`/`AbiCompat` 是分析
> 输出数据，不是 per-EA codegen 分支**；生成器读取数据/通用关系，不按函数名/EA 选择 ABI/arity/行为
> （identity-aware 允许项见 §2.4.10）。

```
using guest_ea   = u32;
using guest_fn32 = u32;
using ModuleId   = u32;
using FnId       = u32;
using AbiId      = u32;   // index into canonical AbiKey table；碰撞/重复在构建期检测
using RootOwnerId = u32;  // 01 的根 owner（模块/根清单/初始化表/atexit 表）；02 不解释

// P6：01 由 PE entry/DLL entry/export/初始化表/atexit 目标等根构造并交给 02 的唯一种子
enum class RootKind : u8 {
  Entry,               // PE entry（start / DllEntryPoint）
  DllEntry,            // DLL entry / DllMain 相关（含 attach/detach 入口）
  Export,              // PE export RVA（name/ordinal 可选）
  InitTable,           // C/C++ 初始化表/initterm 目标
  AtexitTarget,        // atexit/onexit/前终止目标
  OtherAddressTaken    // 01 根清单中的其他 address-taken 根
};

struct ModuleFnDesc {
  guest_ea ea;              // 01 计算：固定 base + rva；本版不重定位（A4）
  ModuleId module_id;       // 01 的模块 id（ModuleScope 内模块）
  RootKind root_kind;       // 入口类别；映射 01 FunctionRoot::Why
  const char* export_name;  // optional：PE export 名（非拥有；注册调用期间有效；非 Export 可 nullptr）
  u16 ordinal;              // optional：PE export ordinal（仅 has_ordinal 时有效）
  bool has_ordinal;         // optional ordinal 是否存在
  RootOwnerId owner;        // 01 的根 owner（模块/根清单/初始化表/atexit owner）；02 用于归属/诊断
  u32 rva;                  // optional：01 的 RVA；02 校验 ea == 固定 base + rva（0/未填=跳过）
  // 不含 ABI/guest_fn32：ABI 由 02 从机器事实派生，guest_fn32/FunctionEntry 由 02 生成（P6）
};

// IAT 直接展开/按需物化计划（03 使用分析 → 01 写槽/02 分配/10 catalog/12 校验）
enum class IatUseClass : u8 {
  CallOnlyFolded,     // 所有使用均为 T1 直接调用（call [IAT] 或唯一 mov reg,[IAT]; call reg）
  DataRead,           // guest 读 IAT 槽值（比较/传数据/存值）
  AddressTaken,       // IAT 槽/值的地址被取
  UnknownIndirect,    // IAT 值进入不能静态证明的间接调用
  IatWrite,           // guest 写 IAT/import thunk 槽（hook/替换目标）
  Mixed               // 折叠调用 + 数据/取址/未知间接/写槽混合
};
struct IatSlotPlan {
  guest_ea slot_ea;                     // IAT 槽 EA
  ModuleId module;                      // 所属模块
  const char* import_key;               // 10 catalog 的导入键/名字（非拥有；诊断/对齐）
  IatUseClass use;                      // 使用分类
  bool materialize_value = false;       // 需要 guest 可见的合成 guest_fn32 值
  bool materialize_entry = false;       // 需要 FunctionEntry/FnTableEntry（数据/取址/未知间接/写槽）
  std::vector<guest_ea> folded_call_sites; // T1 直接折叠的调用点（不 load/不 lookup）
};

enum class FnKind : u8 {
  GuestFunction, AdjustorThunk, ImportThunk, ExportThunk, WrapperThunk,
  ShimFunction, ComMethod, DynamicExport,     // 可调用（固定签名）
  HostVarargs,                                 // host-owned varargs 入口（C++ `...`；无固定 InvokerFn；A7/A24）
  EhHandlerStub, EhFunclet, SharedChunk,       // 非正常可调用
  Unknown
};

// host-owned varargs 入口（10/11 的 shim/CRT，如 wsprintfA）；不是 guest arg_area 路径
struct HostVarargsEntry {
  const void* fn;              // host C++ 变参函数（C++ `...`），不是固定签名函数
  AbiId fixed_abi;             // 固定前缀参数/返回的 ABI（HostTypeSpec）；不含可变部分
  u8 fixed_arity;              // 固定非变参前缀的参数个数（wsprintfA：2）
  u8 max_vararg_slots;         // 每调用点可变 4 字节槽上限（wsprintfA：7；实际 0–7 静态）
};

enum class AbiClass : u8 { I32, I64, F32, F64, V128, ByvalAggregate, VarargBlock, VaListPtr, SretPtr, Unknown };
// VarargBlock = 02 的 guest/T variadic 区描述标记；host 类型固定为 g32 arg_area (+可选 u32 slot_count)，
// 不是按值 host 结构（VarArgSpan 已删除；A7）；host-owned varargs 例外用 HostVarargsEntry/host `...`，
// 不映射到本 class。
// VaListPtr = g32 guest va_list（指向首个变参槽），host 类型 g32；不是 host va_list。
enum class CleanupOwner : u8 { Unknown, Caller, Callee };
enum class ArgAreaMode : u8 { Direct, InMemory };
enum class RetKind : u8 { Void, I32, I64, F32, F64, V128, OtherRegs, Sret };
enum class Reg : u8 { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI, ST0, XMM0, NONE };

struct Location {
  enum Kind : u8 { None, Reg, RegPair, Stack, VarargSlot, SretPtr, OutSlot };
  Kind kind = None;
  Reg reg = NONE;
  Reg reg_hi = NONE;      // RegPair 的高半
  u8 reg_width = 32;      // 16/8 位子寄存器：位置仍是整寄存器，访问宽度记这里
  u16 stack_off = 0;      // 相对第一栈参数（Direct）/相对 arg_area（InMemory）
  u16 size = 4;
};

struct GuestParam {
  u16 index;              // host 参数规范顺序
  AbiClass cls;
  u32 size;               // 字节
  Location loc;           // guest 参数位置
  u8 byval_size4 = 0;     // ByvalAggregate 的 4 字节倍数（>0 时有效）
  bool is_this = false;
  bool address_taken = false;   // guest 对该参数取址
  bool is_vararg_tail = false;  // 属于变参部分（不在固定 params 里也可）
  bool sret_hidden = false;
  const char* name_hint = nullptr;  // 仅诊断
  ParamSource source;     // Body/CallSite/Prototype/ExportMangle/Contract/Hint/Override
  Confidence conf;
};

struct Cleanup {
  CleanupOwner owner = Unknown;
  u16 ret_imm_bytes = 0;       // 正常返回唯一 ret imm（0 也可是合法）；多值/冲突记 flag
  bool unique_ret = false;
  u8 normal_ret_count = 0;
  u16 caller_add_esp = 0;      // 调用点观测（信息）
};

struct ReturnDesc {
  RetKind kind = Void;
  AbiClass value_cls = I32;    // 值类（与 guest 位置分开）
  RegSet regs;                 // 观察到的返回寄存器/ST0/XMM 位置
  bool st0_consumed = false;
  u8 width_bits = 32;
  bool sret = false;
  u16 sret_param_index = 0;
  bool sret_returns_pointer = false;
  u8 other_regs_count = 0;     // OtherRegs
};

struct GuestAbi {
  AbiId id;                    // AbiKey 表索引
  u8 conv_hint;                // Cdecl/Stdcall/Thiscall/Fastcall/Varargs/Usercall/Userpurge/Nonstandard/Unknown（诊断）
  ArgAreaMode arg_area_mode = Direct;
  Location this_loc;           // ECX / Stack / none（信息；host 参数顺序已含）
  bool this_unused = false;    // target 不读 ECX this（入口 liveness 证据）；兼容性元数据，不进 AbiId
  bool varargs = false;
  bool host_varargs = false;       // true = host-owned varargs 例外（10/11；host C++ `...`；A7/A24）
  bool vararg_slot_count = false;  // 可选显式 u32 slot_count 参数（A7；guest/T 路径）
  u16 fixed_stack_bytes = 0;
  u16 first_vararg_stack_off = 0;  // 相对 arg_area/第一栈参数
  bool sret = false;
  u16 sret_param_index = 0;
  bool sret_returns_pointer = false;
  u16 params_count = 0;        // 固定参数（含 sret/this）数量
  std::vector<GuestParam> params;
  ReturnDesc ret;
  Cleanup cleanup;
  RegSet writes;               // 正常返回路径写的 guest 位置（校验/发现隐藏输出，不用于 clobber caller）
  u8 flags_contract = 0;       // 仅 helper；位图/注解；0 = 无
  Confidence conf = HintOnly;
  std::vector<AbiVariant> variants;
  std::vector<Evidence> evidence;
};
```

**`AbiKey`（AbiId 的结构键）**建议组成：

- `args`: 有序 `(cls,size,location kind/reg/stack_off/width,byval_size,is_this,sret,varargs)`；
- `arg_area_mode`、`varargs`、`host_varargs`、`vararg_slot_count`、`fixed_stack_bytes`、
  `first_vararg_stack_off`；**`this_unused` 是 target 的兼容性属性，不进 `AbiId`**；host-varargs 的
  `HostVarargsEntry`（fixed arity/slot 上限）为表项属性，不进 guest `AbiKey`；
- `ret`: `kind/value_cls/regs/sret/returns_pointer`；
- `params_count`；
- **不包含**：`cleanup owner/ret_imm`（host 调用不依赖；但可用于诊断的单独 `CleanupKey`）、
  `name/conf/evidence`、`.c` 标签。
- 可选 `HostTypeId`：由 `HostParam`/`HostRet` 类型序列（`u32`/`u64`/`float`/`double`/`g32`/`out_slot`）
  构成；用于 typed trampoline 生成与在 host 源层的类型一致性校验。`AbiId` 与 `HostTypeId` 都可
  独立比较；tag 用 `AbiId`，trampoline 选型用 `HostTypeId`。

```
struct Evidence {
  EvidenceKind kind;   // BodyEntryReads/BodyExitWrites/StackTrace/RetImm/TailTarget/CallSiteArgs/
                       // CallSiteReturnUse/Prototype/ExportMangle/CallBackContract/TableSlot/
                       // LivenessSaveRestore/CFileHint/LstHint/Override...
  guest_ea ea;         // 观察点/调用点/EA
  u32 count;
  u8 weight;           // 低权/推/确认
  const char* note;
};

struct AbiVariant {
  AbiId id;
  VariantSource source; // CFileDef/CFileCast/ApiPrototype/CallbackContract/ExportMangle/VtableSlot/LstHint
  Confidence conf;
  std::vector<guest_ea> call_sites;
  std::string text_hint; // 仅诊断（不做锚）
};

enum class Confidence : u8 { Confirmed, Inferred, HintOnly, Conflict, Unknown };

// A33：T4 例外审批记录（02 拥有类型/策略；03/12 引用）
struct T4Approval {
  guest_ea site_ea;           // 调用点 EA
  guest_ea function_ea;       // 包含该调用点的函数 EA（owner function）
  const char* owner;          // 审批 owner/责任人
  const char* reason;         // 批准理由
  std::vector<Evidence> evidence; // EA/报告/夹具证据
  AbiId abi_id;               // 批准的 ABI/tag（生成/校验 T4 用；缺/未知不得批准）
};
struct T4ApprovalManifest {
  std::vector<T4Approval> approvals; // **默认空**；未在清单中的站点不得生成/使用 T4
};

// review-2：ABI 兼容关系（不是 abi_id 相等）；目标兼容多个 expected ABI 时用 accepted set/适配
enum class AbiCompatClass : u8 {
  Exact,         // expected AbiId == target abi_id
  ThisUnused,    // target 不读 ECX；expected 的 this 被忽略；其余 target 必需输入覆盖
  UnusedInputs   // target 忽略 expected 的输入（含全部忽略；如 sub_4D3DA0 的 return-0 共享 stub）
};
struct AbiCompat {
  AbiId expected_abi;             // 兼容的 expected call-site AbiId
  AbiCompatClass cls;             // 兼容类别
  HostTypeId expected_host_type;  // T3 typed trampoline 的 expected host 形状
  const void* compat_host_fn;     // 每 HostTypeId 的适配入口；null = 用 target host_fn（HostTypeId 相同）
};
```

**FunctionEntry**：

```
struct CodeRange { guest_ea begin; guest_ea end; ModuleId module; RangeRole role; };
// role: NormalBody, ChunkInstance, SharedChunkTemplate, ExportThunk, ImportThunk, AdjThunk...

struct ChunkRef {
  guest_ea ca; u32 size;
  FnId owner;                 // 实例 owner；shared 时每个 parent 一个实例
  bool shared_template;       // 是否是 shared chunk 模板
  bool is_eh_chunk;           // 仅发现/归属（02）；cleanup/handler/catch 等语义由 06 的 plan 按 EA 给
  // 语义字段（handler type/disp/role/exit/state/try 等）不在此结构里定义，只存 EA 供 06 消费
};

struct FunctionEntry {
  FnId id; guest_ea ea; ModuleId module; u32 rva;
  FnKind kind = Unknown;
  const char* name_hint = nullptr;
  bool address_taken = false;
  bool exported = false;
  // P6：来自 01 的 ModuleFnDesc；is_root 为真时 root_kind/root_owner 有效
  bool is_root = false;
  RootKind root_kind{};
  RootOwnerId root_owner = 0;
  const char* export_name = nullptr;   // 可选；来自 ModuleFnDesc（Export）
  u16 export_ordinal = 0;              // 可选；来自 ModuleFnDesc
  bool has_export_ordinal = false;
  bool reachable_required = false;
  bool callable = true;
  std::vector<CodeRange> ranges;      // 正常 body + 归属于此的 chunk 实例
  std::vector<ChunkRef> chunks;       // 指向本函数内的 chunk 归属
  std::vector<FnId> alias_of;         // pure tail alias / export thunk target
  guest_ea tail_target;               // wrapper/thunk 信息（可选）
  GuestAbi abi;                       // 可能 Unknown；含 param/ret/cleanup/sret/varargs/writes(clobbers 观测)
  AbiId abi_id;
  bool this_unused = false;           // target 不读 ECX this；兼容性元数据（不进 AbiId）
  std::vector<AbiId> accepted_abi_ids; // abi_id + 兼容 expected AbiId；共享 stub 仍一个入口
  std::vector<AbiCompat> compat;      // expected AbiId/HostTypeId/适配入口（按 HostTypeId 复用）
  HostTypeId host_type_id;
  HostTypeSpec host_type;             // lowering 规范（由 abi 派生，§3.1）
  std::string host_symbol;
  const void* host_fn = nullptr;      // 生成后
  InvokerFn invoker = nullptr;
  const GuestAbi* abi_runtime = nullptr;
  std::vector<EntrySource> entry_sources; // S1..S8/address-taken/export/callback/table 等
  std::vector<RuntimeRegOrigin> runtime_origins; // static IAT/GetProcAddress/COM/LoadLibrary/动态导出
  std::vector<AbiVariant> variants;   // 多签名/函数指针 cast/接口合同
  bool host_varargs = false;          // host-owned varargs（A7/A24）；invoker 必须为空
  HostVarargsEntry host_varargs_entry; // host_varargs 时有效（fn/fixed_abi/fixed_arity/max_vararg_slots）
  EhRef eh_window;                    // 02 的 EH 窗口（EA/owner/parent/alias）；role/exit/state/try 在 06 plan
  u8 flags = 0;                       // no_return/unknown_abi/trap_only/unloaded/not_generated/shim
  Confidence conf = Unknown;
  std::vector<Evidence> evidence;
  std::vector<AbiConflictRef> conflicts;
  HelperAttachment helper;            // 11 提供的 helper 合同（ST0 in/flags/替换）
  std::vector<guest_ea> call_sites;   // 可选读数
};
```

**EH 窗口**（**02 拥有发现/归属**；只给 06 消费语义计划；02 不解释语义、不维护 role/exit/state/try）。

```
struct EhFuncletRef {                // 02：仅 EA/owner/是否 handler stub
  guest_ea ea;
  FnId owner;                        // parent/alias（shared 时每个 parent 一实例）
  bool handler_stub = false;
};

struct EhRef {                        // 02 的 per-owner 窗口；06 plan 按 EA 关联
  std::vector<guest_ea> handler_stubs; // 544 stubs 等（EA）
  std::vector<guest_ea> funclet_eas;   // handler/unwind/catch/cleanup 入口 EA（仅窗口）
  std::vector<guest_ea> chunk_eas;     // 本 owner 的 chunk（含共享模板引用）
  std::vector<FnId> parent_fns;        // owner/parent/alias（02 归属；shared 时多 parent）
  bool shared_template = false;
};

struct EhWindow {                     // 02 顶层窗口索引；06 生成 EhFunctionPlan/FuncletPlan/
  std::vector<FnId> owners;           // Seh4FramePlan，按 EA 关联（不重复发现入口）
  std::vector<CodeRange> noncallable_ranges; // chunk/funclet/handler stub 的非可调用范围（诊断）
};
```

- **归属**：02 负责“哪些 EA 是 handler/chunk/funclet、owner/parent/alias、非可调用范围”；
  **06 只消费** `EhWindow`/`EhRef` 并生成 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 的
  role/exit/state/try 等语义；两表按 EA 关联。02 的 `FunctionEntry`/`ChunkRef`/`EhFuncletRef`
  不保存 role/exit/state/try，06 不重复发现入口（A15/M6）。
- `EhFuncletRef.handler_stub` 是发现字段（`mov eax,<FI>; jmp ___CxxFrameHandler3` 的 stub），不是语义
  role；具体 handler type/pType/dispCatchObj 等由 06 的 plan 按 EA 填。

**调用点**：

```
struct CallShape {
  std::vector<ProvidedValue> provided; // 位置 + 值来源（03 的 SSA 引用）+ 宽度
  u32 provided_stack_bytes = 0;
  u8 return_consumed_mask = 0;         // EAX/EDX/ST0/XMM0/vector/other
  bool varargs = false;                // guest/T 或 host-owned varargs 调用
  bool host_varargs = false;           // host-owned varargs（A7/A24）；调用点静态 arity
  u8 vararg_slots = 0;                 // host-owned：guest 4 字节槽数（0–7；64-bit/double 两槽）
  bool has_frame_builder = false;      // 03 能否在该点物化 frame（仅批准 T4 可用）
};

struct CallSiteAbi {
  guest_ea site_ea;
  guest_ea callee_ea = 0;              // 直接目标；0 = 间接
  ResolutionClass rclass;              // T0..T5（§2.6.1）
  std::vector<guest_ea> candidates;    // 静态候选（vtable/表/回调）
  AbiId expected_abi = kUnknownAbi;
  bool has_expected_abi = false;
  bool host_varargs = false;           // host-owned varargs 入口（HostVarargs）
  u8 vararg_slots = 0;                 // host-owned：静态 guest 4 字节槽数（0–7）
  bool t4_approved = false;            // 仅 T4ApprovalManifest 批准的站点（A33）
  CallShape shape;
  bool in_eh_funclet = false;
  std::vector<AbiConflictRef> conflicts;
};
```

**运行期**：

```
struct FnTableEntry { ... };           // §3.4.2
struct LookupResult {
  enum Status { Found, Miss, MidEntry, NonCallableEh, Unloaded, UnknownAbi, NotGenerated };
  Status status;
  const FnTableEntry* entry;
  guest_ea owner_ea; u32 offset; guest_ea nearest_below, nearest_above;
};
struct GuestCallFrame { ... };         // §3.2
struct GuestRetBuf { ... };            // §3.2
using InvokerFn = void (*)(const void* host_fn, const GuestCallFrame*, GuestRetBuf*);
```

**Host 类型声明**（由 02 输出给 03/12 的生成器）：

```
struct HostTypeSpec {                   // 由 GuestAbi 派生；不依赖目标
  std::vector<HostScalar> params;       // u32/u64/f32/f64/g32
  HostScalar ret;                       // void/u32/u64/f32/f64
  bool has_sret_param; bool has_arg_area; bool has_vararg_slot_count; bool has_out_slot;
  bool host_varargs;                    // host-owned varargs 例外（固定前缀；可变部分不在本类型）
  HostTypeId id;
};
```

**诊断/覆盖**：

```
struct AbiOverride { guest_ea ea; ModuleId mod; GuestAbi abi; std::string reason;
                     std::vector<guest_ea> evidence; std::string fixture; };
struct AbiConflict { ConflictKind kind; guest_ea fn_ea, site_ea; std::string detail;
                     Severity severity; };
```

### 4.2 跨模块接口（谁提供、谁消费）

| 模块 | 提供（本模块消费/依赖） | 本模块提供（对方消费） | 待确认 |
|---|---|---|---|
| 01 装载/模块/启动 | 固定模块基址（AGE `0x400000` / AGERC `0x10000000`；不重定位）、`ModuleScope`/根清单、PE 映射窗口、导入/导出/导出名修饰、IAT 槽集合（按 descriptor；DataDirectory[12] 不可信）、LoadLibrary/GetProcAddress 语义；**由 PE entry/DLL entry/export/init/atexit 根构造 `ModuleFnDesc`** | `register_module_functions(span<const ModuleFnDesc>)`（**唯一根注册路径**）、`register_module_function`（仅非根）、`register_host_function`/`register_alias`/`lookup_fn32`、`guest_fn32` 合成值（**02 发号/表**）、模块 rva 表、IAT 绑定 ABI；**IAT 槽只在 `IatSlotPlan.materialize_value` 时写合成值（CallOnlyFolded/无数据读不写）** | 01/04 给 02 的**保留值域窗口**（非页区）与不重叠校验；AGERC 固定基址/导出 thunk；`ModuleScope` 是否含 AGERC（01/12 定，02 消费）；动态模块策略；Encode sentinel（10/11）；无 `declare_root` |
| 03 指令/IR/低层 C++ | `AbiFacts`（**03 正在补**，§2.4.2；`stack_base_model` = 03 帧分析 + 05 `FramePlan`；`frame_unknown` 显式）、解码/CFG/SSA、函数体/调用点/栈访问、函数内 switch、EH 原始范围/元数据、`CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId`（**03 的生成期 plan**，消费 02 ABI）、**`T4ApprovalManifest` 输入** | 入口集合/owner/别名/共享 chunk、`GuestAbi`/`CallSiteAbi`/`HostTypeSpec`、调用点兼容校验/T0..T5、frame 构造需求、`CrtManifest` 消费所需的 02 入口/ABI（`CrtEntryView` 映射；02 不定义 03 plan）；**T4 只对批准站点生成**；host-varargs 调用点按静态 arity 生成 host `...`（无 InvokerFn）；**T3 typed trampoline 只按 `accepted_abi_ids`/`AbiCompat`/`this_unused` 兼容关系生成/选适配入口**（§2.6.4，不按 `abi_id` 相等）；**T1 `call [IAT]`/唯一 `mov reg,[IAT]; call reg` 直接生成 host 调用，不 load/不 lookup/不 invoker；输出 `IatSlotPlan`（01/02/10/12 对齐）** | `AbiFacts` 字段/`frame_unknown`/byval/尾跳/`CallPlan` 映射；哪些函数生成/闭包；tail wrapper；03 消费 `CrtManifest`（11 供）；`T4Approval` 站点/`HostVarargs` 调用点；共享 stub 25 槽 accepted set/适配入口 |
| 04 内存/arena | arena 分配/访存 helper、arg_area/返回槽物化、**保留合成值域窗口 + 不重叠校验（不提交页）**、模块镜像窗口 | arg_area 布局/生命周期、g32 指针传递、输出槽/向量槽要求、02 的合成值域请求 | arg_area 在 arena 的分配器/对齐/生命周期；合成值域预算/模块地址窗口；值域窗口的 `ValueRange` 接口 |
| 05 栈/线程/TLS | **`FramePlan`（作为 03 `AbiFacts.stack_base_model` 的输入）**、host 栈在 arena、每线程 ctx、回调线程帧、参数区物化/线程安全 | 回调入口 ABI/线程入口、函数表读并发要求、arg_area 调用约定 | 05 `FramePlan` 字段与 03 `AbiFacts` 连接（02 不直接消费）；回调/线程入口的 guest ctx；arg_area 放调用方栈/临时区的边界；异常跨线程 |
| 06 EH/SEH | 06 拥有并生成 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 的 role/exit/state/try 语义；`NormalExitSpecial` call-site override；直接 call cleanup/funclet 的语义 | **02 的 EH 窗口**（handler_stub/chunk/funclet EA、owner/parent/alias、非可调用范围）；正常/异常返回范围由 02 窗口 + 06 plan 按 EA 对齐 | 02 窗口 ↔ 06 语义计划按 EA 关联；handler stub↔parent；Stage 0 对 EH 序言/正常清理；`NormalExitSpecial`；直接 call cleanup chunk |
| 07 fault/translator | **07 的 trap/fault API**：`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`、`FaultRecord`/`GuestExceptionView`；异常跨 shim 边界 | 02 的 `LookupStatus`/`AbiError` 分类（输入给 07 的诊断）；**02 不定义 trap/fault API**、不构造 ER/CONTEXT | trap API 最终签名/exit code 2/3/4（01/07/12）；异常跨 host 回调；02 分类到 07 记录的映射 |
| 08 RTTI | RTTI 语义/TypeDescriptor/ThrowInfo 类型匹配、RTTI 根清单/`RttiModuleManifest`、RTTI 函数的 T/R 路由 | 02 函数表/ABI 条目（RTTI 运行时/折叠 helper 的根与入口）；**TypeDescriptor/ThrowInfo 等数据不是入口**；vtable 扫描不依赖 RTTI 类型 | RTTI 根清单/折叠 helper 补根；`___TypeMatch` 等 T/R 归属（08/11，不双实现）；host RTTI off 由 12 校验 |
| 09 FP/SSE | ST0/XMM 的 lowering、x87→double、`__m128`/向量处理、helper ST0 入/出、FP 值类型 | `GuestAbi` 的 F32/F64/V128 返回类/位置、显式输出槽请求、helper 标注接口 | 向量/`__m128` 是显式输出槽还是 host 类型；`long double`/F32 映射；helper 的 `st0_in`/flags 合同（11/09） |
| 10 Win32 shim/COM | 310 导入的原型/ABI 需求、COM 接口槽/ABI、回调 API/CallbackSpec、`LoadLibrary`/`GetProcAddress`/`EncodePointer` 语义、vtable 物化、未知/未实现 API 策略；**host-owned varargs 入口（`wsprintfA` 等）的 host `...` 原型** | 02 canonical ABI/`AbiId`/函数表、合成值（02 发号）、typed/invoker、回调 ABI 校验（expected=`accepted_abi_ids` 兼容）、**IAT 值/句柄按需物化（IatSlotPlan）**、API→guest 接口；`HostVarargs` 表项/标记；`this_unused`/`accepted_abi_ids`/`AbiCompat`；10 的 `AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef` 按 §4.2.2 映射 | 310 导入原型与失败码；COM 描述来源；未实现 API 返回/trap；回调 ABI 不匹配；`VarArgSpan` 删除；**guest/T `g32 arg_area` vs host-owned `...`（wsprintfA 68 点）**；Encode data/function 边界；动态句柄 |
| 11 CRT/STL/helper | 11 的 `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest`/`CrtRoute`、CRT 原型/替换清单、varargs CRT、`_atexit`/`_onexit`、`__CxxThrowException`、`__CI*`/`__ftol2*` helper、`_set_new_handler`/`_set_se_translator`、`host_symbol`/`host_signature`/`address_taken_ok`；**`_sprintf_s`/`_printf` A35 T（guest varargs/guest `arg_area`/guest `va_list`，不调用 `FormatService`）**；`FormatService` host `va_list`/槽读取器仅服务 `wsprintfA` 等 host-owned 入口 | 02 的 `GuestAbi`/`AbiId`/`CallSiteAbi`/`FunctionEntry`/函数表（`CrtAbi` 等映射/别名见 §4.2.2）；02 的 runtime/callback canonical ABI 条目（§2.6.3）；`HostVarargs` 表项 | `CrtAbi`↔`AbiId` 逐项映射；`CrtEntry`/`CrtManifest` 的 02 视图字段；03 消费 `CrtManifest`；helper ST0/flags；`EncodePointer` sentinel；guest/T `VarargBlock`/arg_area vs host-owned host `...`（`wsprintfA` 68 点）；`_sprintf_s`/`_printf` 按 A35 T 走 guest `arg_area`/guest `va_list` |
| 12 构建/验证 | 生成管线、`ModuleScope`/根清单、strict/trap 选项、host RTTI 关闭/符号检查、报告/符号/退出码、pin | 入口/ABI/表/冲突/overrides 报告、`AbiId`/`HostTypeSpec`、`ModuleFnDesc`/`register_module_functions` 输入、合成值唯一性/pin 校验、生成形状需求、`T4ApprovalManifest`/`HostVarargs` 校验输入 | strict 默认/可配置；生成哪些表（全函数 vs 可达）；报告 schema；12 校验 `CrtManifest`/表/禁 host RTTI；**拒绝未批准 T4 站点（默认清单空）**；校验 `HostVarargs` 标记/无固定 InvokerFn；**校验 `accepted_abi_ids`/`this_unused`/`AbiCompat` 冲突（25 槽共享 return-0 只有一个 entry/值；不兼容槽 report/abort，不默认 T4）**；**检查生成器无 per-EA/函数名 ABI/arity/行为分支（§2.4.10；identity_branch_forbidden）**；**校验 `IatSlotPlan`：T1 直接调用无 load/lookup/invoker；CallOnlyFolded 无合成值/表/槽写入；01/10/02 同值；不无计划地读 IAT**；两端验证矩阵 |
| 02 自身 | — | `FunctionEntry`/`GuestAbi`/`AbiId`/`CallSiteAbi`/`FnTable`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`EhWindow`/`VarargBlock`/`HostVarargsEntry`/`T4ApprovalManifest`/`AbiCompat`/`this_unused`/`accepted_abi_ids`/`IatSlotPlan`（canonical ABI terms） | — |

#### 4.2.1 待其他模块确认（显式清单）

1. **01/04**：为 02 的合成值分配器提供**保留值域窗口**（`ValueRange`，非页区）与不重叠校验；
   固定基址（AGE/AGERC）与导出 thunk EA；`ModuleScope`/根清单（含 AGERC 是否生成）；**01 按该
   scope 构造 `ModuleFnDesc` 并调 `register_module_functions(span<const ModuleFnDesc>)`**；动态模块
   是否预分析/如何注册；`GetProcAddress` 未实现/未知导出的返回值与 trap 策略。01 不再调用
   `declare_root`/`guest_fn32_of`/`register_runtime_target`/`AbiServices::abi_for_export`；02 不提供
   这些根 API（`EntryInvoker` 只是 01 的 facade）。**IAT 写合成值按 `IatSlotPlan.materialize_value`；
   CallOnlyFolded/无数据读不写槽**（与 03/02/12 对齐）。
2. **03/05**：`AbiFacts` 最终字段（02 消费合同）；`stack_base_model` = 03 帧分析 + 05 `FramePlan`；
   `frame_unknown` 显式；byval/尾跳/返回透传/`provided_locations`/`has_frame_builder`；`CallPlan`/
   `ArgSource`/`ReturnPlan`/`AbiVariantId` 属 03 生成期 plan（不要求 02 定义）；函数闭包/生成范围；
   **T4 只对 `T4ApprovalManifest` 批准站点生成**；host-varargs 调用点的 `CallShape.vararg_slots`（0–7）；
   **T3 只按 `accepted_abi_ids`/`this_unused`/`AbiCompat` 兼容关系生成/选 `compat_host_fn`**；
   共享 stub 25 槽的 accepted/冲突报告；**`IatSlotPlan` 分类（CallOnlyFolded/DataRead/AddressTaken/
   UnknownIndirect/IatWrite/Mixed）与 T1 直接 host 调用（不 load/lookup/invoker）**。
3. **04**：arg_area/ret_slot 的 arena 分配/对齐/生命周期；合成值域窗口（02 发号）；模块地址窗口。
4. **05**：`FramePlan` 与 03 `AbiFacts` 的连接（02 不直接消费）；回调/线程入口的 guest ctx；
   arg_area 在调用方栈/临时区的放置；函数表并发注册/读取。
5. **06**：02 的 EH 窗口（发现/归属）↔ 06 的 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 按 EA
   关联；handler stub↔parent；正常/异常返回与直接 call cleanup/funclet 的划分；Stage 0 的 EH
   序言/正常清理；`NormalExitSpecial` 唯一数据项（02 不定义）。
6. **07**：trap/fault API 的最终签名（`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`）
   与退出码 2/3/4；02 只给 `LookupStatus`/`AbiError`，不定义 trap API；`FaultRecord`/
   `GuestExceptionView` 为 07 唯一运行时记录；异常跨 host 回调边界。
7. **08/11**：RTTI 根/`RttiModuleManifest`/折叠 helper 补根；`___TypeMatch` 等 T/R 路由（不双实现）；
   RTTI 数据（TypeDescriptor/ThrowInfo）不得被 02 当入口；host RTTI 关闭由 12 校验；
   `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` 的 02 视图按 §4.2.2（03 消费 CrtManifest）。
8. **09**：ST0/XMM0 返回/参数、V128/向量、helper ST0 in/flags；`long double`→double 的边界。
9. **10**：导入原型/COM 接口/回调原型；shim typed 调用；未实现 API 句柄/返回值；回调 tag 不匹配；
   vtable 物化与句柄唯一性；Encode/Decode 数据 vs 函数边界；`VarArgSpan` 删除；**guest/T `g32 arg_area`
   (+可选 `u32 slot_count`) vs host-owned `HostVarargs`/host `...`（`wsprintfA` 68 点，A7/A24）**；
   `AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef` 按 §4.2.2 映射；**25 个 vtable 槽的 expected `AbiId`
   清单与 `sub_4D3DA0` 兼容报告**（`abi_compat_conflict` 不得默认 T4）。
10. **11**：CRT 替换/翻译清单、helper 原型/内部 flags/ST0、varargs CRT 的 guest/T `arg_area` 合同、
    **`_sprintf_s`/`_printf` A35 已裁决 T（guest `arg_area`/guest `va_list`；不调用 `FormatService`；
    不走 R/F，无需 host-varargs marker）**、`_atexit` 回调、`__CxxThrowException`/EH runtime 入口、
    `host_symbol`/`host_signature`/`address_taken_ok` 与 02 表对齐、Encode sentinel；`CrtManifest` 由 03
    消费、02 提供 ABI 视图；`_vsprintf_s` 等显式 `va_list` 仍 T/guest `g32`。
11. **12**：strict/quarantine 默认；`ModuleScope`/生成范围（全函数 vs 可达)；报告/符号/退出码；host
    RTTI 关闭/符号检查；合成值唯一性/pin；**验证 `_sprintf_s`/`_printf` A35 T（guest varargs，无 R/F/
    FormatService；622 guest 计数 + wsprintfA 68 host 单列）**；**拒绝未批准 T4（默认 `T4ApprovalManifest` 空）/校验
    `HostVarargs` 标记；校验 `accepted_abi_ids`/`this_unused`/`AbiCompat` 冲突（25 槽共享 stub 一个
    entry/值，不兼容槽 report/abort，不默认 T4）**；**校验 `IatSlotPlan`/T1 无多余 load·lookup·invoker、
    CallOnlyFolded 无合成值/表/槽写入、01/02/10 同值、12 无未计划 IAT 读**；**检查无 per-EA/函数名 ABI/arity/行为分支（§2.4.10；
    identity-aware 记录/证据报告）**；两端验证矩阵/夹具。
12. **用户/lead 待决（不擅自裁决）**：Stage 0 是否首阶段/正常退出是否特判；默认 strict vs trap
    （bring-up）；函数表是否全函数登记（本设计建议是）；`abi_overrides` 的人工流程/归属；
    `__usercall` 注解的人工复核范围；动态模块策略；AGERC `ModuleScope`（A29/D13）。

#### 4.2.2 canonical ABI 术语/别名映射（A7/A31/M16）

**02 的 canonical 名**（其他模块只引用/写别名，不另造真源）：

| 其他模块术语 | 映射到 02 | 说明 |
|---|---|---|
| `AbiDesc`（10）、`FunctionAbi`（03/11）、`AbiSig`（09） | `GuestAbi` | 同一 canonical 结构；别名/重命名，不得有第二份字段 |
| `AbiId`（10/11/03） | `AbiId` + `accepted_abi_ids`/`this_unused`/`AbiCompat` | 同一结构键；所有模块的 tag/trampoline/`CrtEntry` 引用同一 ID；**T3 以兼容集合而非只比 `abi_id`**（§2.6.4） |
| `host_signature`（11）/`FunctionAbi.host`（03） | `HostTypeSpec` | 完整 host 签名规范（标量/`g32`/arg_area/out_slot）；由 `GuestAbi` 派生；host-varargs 只描述固定前缀，可变部分由 `HostVarargsEntry` 标记 |
| `GuestCall`（10） | `GuestCallFrame` | 含 arg_area/寄存器/返回值/vararg 槽数；10 不另造 |
| `CallResult`（10） | `GuestRetBuf` | 返回值/ST0/XMM/其他寄存器/定义掩码 |
| IAT binding / `IatRow`（01/03/10） | 02 `IatSlotPlan` + `IatUseClass` | `CallOnlyFolded` 的 T1 直接 host 调用（无 lookup/IAT load/invoker）；只有 DataRead/AddressTaken/UnknownIndirect/IatWrite/Mixed 才按需合成值/表/写槽；01/02/10/12 以同一 plan 对齐 |
| `HostFnRef`（10） | `InvokerFn` + `AbiId`/`FnTableEntry` 视图（host-owned varargs 用 `HostVarargsEntry`，无 `InvokerFn`） | 10 的 host 函数引用映射到 02 表项/Invoker，不自行 cast 或另发号；`wsprintfA` 等按 `HostVarargs` |
| `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId`（03/11） | **03 的生成期 plan** | 消费 02 的 `GuestAbi`/`CallSiteAbi`/`HostTypeSpec`/`AbiVariant`；**不是 02 接口**（A7）；02 的 `AbiVariant` 是变体描述，03 的 `AbiVariantId` 是对它的生成期引用 |
| `VarArgSpan`（10）/`CrtVarargsContract`/`CrtArgReader`（11） | **guest/T**：`g32 arg_area`（+可选 `u32 slot_count`）；`VarargBlock` 是描述标记。**host-owned**：`HostVarargs`/host `va_list`/槽读取器 | **删除 `VarArgSpan`**；guest/T 禁止按值 host 结构/host `...`；host-owned（A7/A24）例外用 host `...`，不是 guest arg_area |
| **host-owned varargs**（10 `wsprintfA` / 11 R-F） | 02 `HostVarargsEntry` + `GuestAbi.host_varargs`（不是 `VarargBlock`/guest `arg_area`） | host 函数 C++ `...`；调用点静态 arity 0–7 传 host `u32` 槽（64-bit/double 两槽）；无固定 `InvokerFn`/无 per-arity wrapper；`wsprintfA` 68 点 T1 |
| 01 的 `FunctionRoot`/root 清单 | 01 构造 `ModuleFnDesc` → 02 `register_module_functions(span<const ModuleFnDesc>)`；**`declare_root` 已删除**；`register_module_function` 仅非根；`register_runtime_target` 若保留仅是 `register_host_function` 的非根兼容别名（01 不调用） | 唯一根路径；02 由 `ModuleFnDesc` 派生 `FunctionEntry`/ABI（M7/P6/A11）；01 的 `FunctionRoot.abi_id`/`guest_fn32` 是 02 输出/校验值，不是根输入 |
| `FunctionTable::invoke_guest`/`resolve_and_call`（10） | 02 `InvokerFn`/lookup + typed trampoline | 10 调用 02 的统一接口；不另造 `invoke` 表 |
| 03 的 `guest_trap`/`kTrap*`/`guest_terminate`（生成期包装） | **07 的 `fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`** | 02 不定义 trap/fault API，只给 `AbiError`/`LookupStatus` 分类；03/09/11 包装映射到 07（A7） |
| 11 的 `CrtAbi`/`CrtCallRequirement`/`CrtEntry`/`CrtManifest` | 见下方 Crt 映射 | 02 提供 `GuestAbi`/`AbiId`/`CallSiteAbi`/`FunctionEntry` 视图；11 的 route/owner/stage0 仍由 11 拥有 |

**11 的 Crt 映射（A31/M16）**：`CrtAbi` **不是第二份 ABI**，是 02 `GuestAbi` 的值通道投影；`CrtCallRequirement` 是 02 `CallSiteAbi`/`CallShape` 的约束视图；`CrtEntry` 是 02 `FunctionEntry` 的视图 + 11 的 route/owner；`CrtManifest` 是 11 的表、由 03 消费。字段对应如下（缺项由 11 提出、02 补 `GuestAbi`/`CallSiteAbi` 字段）：

| 11 术语 | 映射到 02 | 说明 |
|---|---|---|
| `CrtAbi::Normal` | 普通 `GuestAbi` | 参数/返回按 02 分类（含 cdecl/EDX:EAX/ST0 等由 `GuestAbi` 表达） |
| `CrtAbi::St0ToSt0` | `GuestAbi` 返回 F64/ST0 + `HelperAnnotation.st0_in` | host 值 `double -> double`；ST0 入/出是 helper 合同（A 类 ABI）；调用点由 03/09 降值 |
| `CrtAbi::St0ToI32` / `St0ToI64` | `GuestAbi` 返回 I32 / I64（EDX:EAX） + `HelperAnnotation.st0_in` | host `double -> int32` / `double -> int64`；helper 内部 |
| `CrtAbi::VaListPtr` | `GuestAbi` 的 `AbiClass::VaListPtr` 参数（host `g32`；`va_list_repr=g32`） | 指向首个变参槽的 32 位 guest 指针；不是 host va_list |
| `CrtAbi::VarargsGuest` | `GuestAbi.varargs=true` + `g32 arg_area`（+可选 `u32 slot_count`） | guest/T 变参函数/参数块；03 物化，02 描述；`_sprintf_s`/`_printf` 按 A35 T 属本项；host-owned（仅 `wsprintfA` 等）用 `HostVarargs`，不是本项 |
| host-owned varargs（仅 `wsprintfA` 等；**A35 的 `_sprintf_s`/`_printf` 不在此**） | `GuestAbi.varargs=true` + `host_varargs=true` + `HostVarargsEntry` | 不是 `CrtAbi::VarargsGuest`（那是 guest arg_area）；`wsprintfA` 由 10 的 shim/`HostVarargs` 处理；通用 host-varargs 机制保留，但不用于 A35 T 函数 |
| `CrtAbi::FlagsOut` | **不是业务 ABI**；`HelperAnnotation.flags_contract`（A 类 helper 内部约定） | D8：flags 不进入业务签名；11 默认不使用；`__CIsqrt` ZF 手动标注 |
| `CrtAbi::Win32Shim` | 10 的 shim `GuestAbi` + 02 合成 `guest_fn32`/表项 | IAT 导入的是 shim；不是 guest CRT body；`wsprintfA` 等 host-owned varargs 用 `HostVarargs`（A7/A24） |
| `CrtCallRequirement` | 02 `CallSiteAbi`/`CallShape` + `HelperAnnotation` | `require_st0_input` = caller 的 ST0 输入/`st0_in`；`require_eax_result`/`require_edx_eax_result` = `return_consumed`；`require_va_list` = `g32 va_list` 参数；`require_guest_arg_block` = `varargs/arg_area`；`forbid_flags_use` = `flags_contract`；`expected_arg_bytes` = `provided_stack_bytes` |
| `CrtEntry` | `FunctionEntry` 的 **视图**（`CrtEntryView`）+ 11 的 route/owner/stage0 字段 | `ea` = `FunctionEntry.ea`；`abi` = `CrtAbi` 投影；`host_symbol` = `FunctionEntry.host_symbol`；`host_signature` = `HostTypeSpec`；`address_taken_ok` = 02 表/入口的 `callable`/`address_taken`/flags 视图；`is_variadic` = `GuestAbi.varargs`；route/owner/stage0/evidence 归 11 |
| `CrtManifest` | 11 的 CrtEntry + route 表；**03 消费** | 02 提供 ABI/入口/表视图；11 提供 route/owner；03 按 manifest 发 T 体/调用/终止；12 校验；02 不生成第二份 manifest |
| `CrtCallOverride`（如 `0x4123C4`） | **06 的 `NormalExitSpecial` call-site override** | 02 不定义 override；02 仅把目标/参数 ABI 留在函数表；03 消费，12 验证（A12） |

**规则**：同一函数/回调只能有一个 canonical `AbiId`（可被 02/03/10/11 引用）；**兼容目标可额外带 `accepted_abi_ids`/`this_unused`/`AbiCompat`，这不是第二个 `AbiId`，也不是多个入口**（共享 return-0 stub 仍一个 EA/表项/`guest_fn32`）；不同模块的“同名/同结构”结构不得各自生成 ABI/T 表；若 11/10 的字段映射缺项，由 11/10 提出、02 补 `GuestAbi`/`CallSiteAbi` 字段，不私造平行类型。

**`CrtEntryView` / `CrtManifest` 视图**：`CrtEntryView` 是只读投影：
`{const FunctionEntry* entry; const GuestAbi* abi; CrtRoute route; CrtOwner owner; CrtStage0 stage0; host_symbol; host_signature→HostTypeSpec}`；
02 提供 `entry`/`abi`/`HostTypeSpec`/表项，11 提供 `route/owner/stage0/host_symbol` 的语义；
`CrtManifest` 是 11 的表（按 EA 排序），**03 消费**生成 T 体/调用/终止；12 校验；
02 不另建 manifest，也不把 `CrtEntry` 的 route/owner 复制进 `FunctionEntry`（A31）。

**12 生成的公共头**只暴露 02 的 `GuestAbi`/`HostTypeSpec`/`AbiId`/函数表视图与 `g32 arg_area`(+可选
`u32 slot_count`)；guest/T 不生成 `VarArgSpan`/host `...`/按值 host 聚合参数/返回；**host-owned
varargs（`HostVarargs`）的头单独声明 host C++ `...` + 固定前缀**（A7/A24）；`CrtManifest` 的
route/owner/host_symbol 由 11 提供、03 消费、12 校验。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 构建期 vs 运行期

**trap/fault API 归属（A7/A28）**：02 不定义 `guest_trap`/`kTrap*`/`guest_terminate`/fault 结构；
运行期非法目标、ABI 不匹配、frame 缺失等由 02 产生 `LookupStatus`/`AbiError` 分类，经 **07 的
`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`** 落地；07 的 `FaultRecord`/
`GuestExceptionView` 是唯一运行时记录（02 不构造 ER/CONTEXT）。退出码 0/1/2/3/4 归 01/07/12（A28）；
host RTTI 关闭由 12 校验。03/09/11 的生成期 trap 包装映射到 07 的名字（A7）。

**构建期（默认严格）**：

| 情况 | 处理 |
|---|---|
| 可达闭包中的正常函数 ABI 无法确定（无 body/tail/contract 证据） | **构建错误**（列 EA/原因）；需 override 或实现 03 事实 |
| 参数位置/返回类/返回位置被证明冲突（`arg_conflict`/`return_conflict`/`return_location_conflict`/`location_conflict`） | **构建错误**，列 call sites/证据；可 override 或修 `.c` 误解 |
| 直接目标/可解间接目标的调用方提供位置覆盖不足（目标要的某个位置没有提供） | **构建错误**（`arg_missing` 构建版） |
| 目标返回类未被调用方兼容消费（如调用方读 EDX:EAX 但目标只 EAX） | **构建错误**（`return_conflict`），除非 thunk 传播/override 解决 |
| `code_overlap`/`mid_entry_conflict`/`range_conflict`/`chunk_owner_conflict` | **构建错误**（附 EA/范围/owner） |
| sret 候选、`ret_imm_conflict`、`stack_bytes_conflict` | 构建诊断/冲突；sret 仅候选；`ret_imm` 冲突可用 body 推断，不单独 abort（除非参数区无法建立） |
| `.c` 与机器不一致（`cfile_mismatch`）、调用点 surplus、cleanup variant、`.lst` 不一致 | **诊断/信息**；不阻塞（除非导致上面的冲突） |
| guest/T varargs/`arg_area` 原型未给出（11/10 未提供替换签名） | 构建错误（待接口补齐） |
| **A35 T** 的 `_sprintf_s`/`_printf` 被标 `HostVarargs`/走 R/F/调用 `FormatService` | **构建错误**（`a35_route_violation`）；必须是 T guest varargs/`g32 arg_area`/guest `va_list`；622 guest varargs 口径见 A35；`wsprintfA` 68 点才走 host |
| host-owned varargs（`wsprintfA` 等）缺 `HostVarargs`/`HostVarargsEntry`、套固定 `InvokerFn`、或调用点非静态/arity>7 | **构建错误**（`host_varargs_invalid`/`host_varargs_arity`）；`wsprintfA` 68 可见点必须静态 T1；不是 T4 |
| EH handler stub/funclet 被当作正常目标 | 构建错误/不生成正常入口；若正常代码直接 call 它，按 06 接口处理 |
| 解码不完整（`_memcpy` 等） | 03 负责；02 报告 `decode_incomplete`；不能用不完整指令推 ABI |
| 根描述符/根注册错误（`ModuleFnDesc` 字段无效、`ea != 固定 base+rva`、重复根、in-scope root 缺 ABI、root 仅经 `register_module_function` 注册） | **构建错误**（`root_invalid`/`root_duplicate`/`root_not_declared` 等）；01 必须经 `register_module_functions(span<const ModuleFnDesc>)`；**`declare_root` 不存在**，02 不另造根 |
| T4 站点未列入 `T4ApprovalManifest`（默认空）/批准记录缺 `site_ea`/`function_ea`/owner/reason/evidence/`abi_id`/ABI 未知 | **构建错误**（`t4_unapproved`/`t4_approval_invalid`）；03 只对批准站点生成 T4；12 构建期拒绝/报告未批准 T4 |
| T3/共享 stub 的 expected `AbiId` 与 target 不兼容（返回不同/必需输入缺失/位置类别不符/非 this_unused 的 this/不支持的 sret/varargs） | **构建报告/错误** `abi_compat_conflict`（`target_ea`/`slot_ea`/`expected_abi`/原因）；不加入 `accepted_abi_ids`；strict 构建失败；**不默认 T4**；25 个 vtable 槽逐槽报告/列出 |
| T1 直接调用（`call [IAT]`/唯一 `mov reg,[IAT]; call reg`）仍生成 `lookup_fn32`/IAT load/invoker | **构建错误/报告**（`iat_direct_violation`）；03 必须直接 host 调用；IAT 值不是调用中转 |
| `IatSlotPlan` 与使用不符：`CallOnlyFolded` 却分配合成值/写槽/建表；`DataRead`/`AddressTaken`/`UnknownIndirect`/`IatWrite` 需要值却未物化；混合/未分类；01/10/02 不同值 | **构建错误/报告**（`iat_plan_conflict`/`iat_materialization_conflict`）；12 校验 plan/使用/01 写槽/02 表/10 catalog |
| 生成器按函数名/EA 选择 ABI/arity/行为（未在 §2.4.10 允许项）、硬编码 `sub_*`/`__*` 分支 | **构建错误/报告**（`identity_branch_forbidden`）；12 生成期/源码检查；人工 override/T4 必须作为数据记录（带 reason/evidence/fixture/owner） |
| 共享 stub `sub_4D3DA0` 的 25 槽被错误拆成 25 个 entry/25 个 `guest_fn32`/目标 `AbiId` 被复制 25 次 | **构建错误/报告**（`abi_compat_duplicate`/`shared_stub_entry_conflict`）；必须一个 EA 一个 entry/值 + `accepted_abi_ids` 集合 |

**运行期（所有情况）**：

| 情况 | 动作 |
|---|---|
| 间接目标查表 `Miss`（含 0） | 响亮 abort：`fn32`, `site`, nearest below/above, call shape |
| `MidEntry`（落在正常函数范围但不是入口） | abort：`fn32`, owner, offset, nearest entry；**不就近取入口** |
| `NonCallableEh`（chunk/funclet/handler stub） | abort：owner + 窗口类别（handler stub/chunk/funclet；语义 role 由 06 plan 给，不在 02）；除非是 06 内部的 EH 跳转（不经正常函数表） |
| `UnknownAbi` / `NotGenerated` / `Unloaded` | abort（带 module/rva/tombstone 原因） |
| T1 直接调用实际执行到 lookup/IAT load/invoker，或 `CallOnlyFolded` IAT 被 guest 读取 | 计划违反：构建期应已拒；运行期 abort/`iat_plan_violation`（不猜、不补物化）；重新分类需构建 |
| T1/T2/T3 不兼容/`expected_abi ∉ accepted_abi_ids`（含共享 stub 25 槽的 expected 不可接受） | **trap/abort（T5；`abi_mismatch`）**；不自动转 T4；ABI 未知 → T5；不盲 cast/不复制入口 |
| T4 目标 · 未列入 `T4ApprovalManifest`（默认空） | 不生成/不使用 T4；运行期若落到未批准 T4 调用点 → trap（构建期应已拒）；**不得做兜底** |
| T4 目标所需位置调用方未提供 / arg_area 越界 | abort `arg_missing`/`frame_invalid` |
| 运行期目标为 `HostVarargs` 但站点非静态 T1（或不是已知 arity 的静态调用） | T5/trap（不能套固定 `InvokerFn`/T4 帧；见 §2.4.6/§3.4） |
| 返回位置未定义而调用方消费 | abort `return_missing`（或构建期已报） |
| 回调 API 的 `AbiId` 与 guest target 不匹配 | 默认 abort `callback_abi_mismatch`；10 若定义适配则走适配并记录 |
| host 类型/签名/表项的生成期不变量破坏 | 构建期 static_assert/生成失败，不进入运行期 |
| 参数值来自未定义 SSA（03 报告） | 构建期错误/UB 诊断；不生成读垃圾 |

> 表中 “abort” 是 02 的错误分类（`LookupStatus`/`AbiError`）经 **07 的 trap/fault API** 终止；
> 02 不另定义 `guest_trap`/`kTrap*`/`guest_terminate` 或 fault 记录类型（§5.1 归属）。

**默认/预览模式**：

- 本设计建议默认 `strict`（待 lead/用户确认，§8.2）：可达函数/构建期冲突 → 构建失败；运行期任何
  非法目标 → abort。
- 可选 `preview-trap`（bring-up，12 配置）：对**不可达/未生成/待核**入口生成 `trap_only` 表项，
  允许构建通过；一旦运行到即 abort（带 EA/原因）。**不能用它把可达函数的 ABI 冲突静默降级**；
  可达函数仍须解决或显式 override。此模式是选项，默认不启用。

### 5.2 UB / 不建模 / 边界

- 不模拟 x86 不定值/garbage；不模拟未定义寄存器读/越界栈读。调用方未提供目标所需位置 → abort，
  不读陈旧值（与旧机器可能“恰好能跑”不同；按方案 §0 的 C++ 可见语义/UB 口径）。
- **根注册不是运行时/UB**：`ModuleFnDesc` 缺字段、`ea != 固定 base+rva`、重复根、in-scope root 无 ABI、
  root 仅经 `register_module_function` 注册 → 构建错误（§5.1）；01 只经 `register_module_functions`
  交 `ModuleFnDesc`，`declare_root` 不存在；`ModuleScope` 由 01/12 定，02 只消费 descriptors；不把
  根注册/缺 ABI 留到运行期猜。
- **IAT 不是调用中转**：T1 `call [IAT]`/唯一 `mov reg,[IAT]; call reg` 直接生成 host 调用；`CallOnlyFolded` 且无数据读时不分配/不写/不建表；`guest_fn32`/表项只在数据读、取址、真正未知间接调用时按需物化；03/01/02/10/12 以 `IatSlotPlan` 对齐（§2.6.1/§3.4/§4.1）。
- **T4 不是默认/UB**：T4 只按 `T4ApprovalManifest`（默认空）批准；T1/T2/T3 不匹配、ABI 未知都不是
  “自动 T4”，而是 trap/abort/T5；03/12 在构建期拒绝未批准 T4；运行期没有 frame 兜底。
- **ABI 兼容不是 tag 相等/不是多入口**：`this_unused`/`accepted_abi_ids`/`AbiCompat` 只扩展同一 entry
  的兼容集合；25 个 vtable 槽共享 return-0 目标仍一个 EA/entry/`guest_fn32`；不兼容槽 report/abort，
  不自动 T4；不得用 25 个复制入口/25 个目标 AbiId 代替兼容关系（§2.6.4）。
- **A35 T 不是 host-varargs**：`_sprintf_s`/`_printf` 为 T guest varargs（`g32 arg_area`/guest `va_list`），
  不走 R/F/F、不调用 `FormatService`；host-owned varargs 只服务 `wsprintfA` 等入口。
- **host-owned varargs 不是 guest varargs**：`wsprintfA` 等 `HostVarargs` 入口的 host `...`/host
  `va_list` 只在 10/11 内部；guest 4 字节槽作为 host `u32` vararg 传入；不把 host `va_list` 当 guest
  `va_list`、不走 guest `arg_area`、不生成 per-arity wrapper；`HostVarargs` 不套固定 `InvokerFn`，
  不能被 T4 帧调用。
- **不模拟 caller-saved 寄存器的真实 clobber**：调用方本地 SSA 值跨调用保留；`writes` 只作校验与
  隐藏输出发现。若某函数写未声明寄存器且调用方消费（B 类隐藏输出），记 `hidden_output_candidate`，
  需要 11/06 的 helper 标注或显式处理；目前确认的只有 `__CIsqrt` 链 ZF（helper 内部）。
- EFLAGS 不是 ABI；不为业务函数建立 flags 返回/参数类；DF 进/出/调用边界的约定由 03/05。
- 不支持：任意/自修改代码、任意中段跳转（除 EH landing pad/窗口）、setjmp/longjmp（预期不存在）、
  以非函数地址调用的数据；函数指针 cast 造成的位置不兼容（变成 conflict/abort，不猜）。
- 函数指针值的比较/算术：只保证值稳定/相等；不承诺与 Windows 真实地址相同（guest 只可做指针
  相等/解引用/传值；host 内部不得把 32 位值当真实地址解引用）。
- `int3`/硬件 fault/异常：不属本模块；见 03/06/07（02 只给 ABI/入口错误分类，trap/fault API 用 07 名）。
- **host RTTI**：02 不生成 host `typeid`/`dynamic_cast`/`type_info`；Host 签名不依赖 host RTTI；12
  校验生成源/链接关闭 host RTTI（review-b H6/S2）。
- `__usercall` 16 位子寄存器参数的完整机器语义（高位保留/部分寄存器）由 03 处理；02 只传整寄存器值
  并记录访问宽度。

### 5.3 运行期诊断（默认输出纪律）

- **一次性**：启动时（12 定义）可输出表规模/静态/动态/未知/overrides 数；
  首次运行期错误输出完整诊断后 abort。
- **默认不周期输出**（AGENTS §12.8）：不每帧/每 N 调用打印；逐次调用 trace/计数 opt-in。
- 错误信息最小字段：`guest_fn32`、`site_ea`、`status`、`owner_ea`+offset（如适用）、
  `expected_abi`/`got_abi`、`module/rva/name`、`frame` 缺失位置、`nearest below/above`；
  用户可据此定位 EA。
- 退出码/abort 机制由 12/07 定；本模块只给错误分类（`LookupStatus`/`AbiError`）。

### 5.4 Stage 0 / 完整集的行为差异

| 行为 | Stage 0 | 完整集 |
|---|---|---|
| 正常函数入口/ABI/表/typed/invoker | 同 | 同 |
| EH chunk/funclet/handler stub 识别与窗口 | 必须识别/排除正常入口；不翻译 EH 语义 | 06 使用窗口做 EH 翻译/展开 |
| EH 正常序言/正常清理/正常帧 | 06 的 Stage 0 保留/处理（不是 02 的 ABI 事） | 06 完整处理 |
| guest throw / 硬件 fault | 按 06 Stage 0：terminate/严重 abort（正常退出例外看裁决） | 06/07 完整 |
| EH handler 直接 call / cleanup chunk 调用 | 归 06 Stage 0；不能按普通 ABI 调用 | 06/03 处理；02 只标记 site |
| `__CxxThrowException`/`__CxxFrameHandler3` 入口 | 02 登记 canonical ABI/表项（§2.6.3，若需取址/间接调用）；11/06 替换/stub；**不生成普通 guest body** | 同 + 完整 EH 运行时；route R(06) |
| `Command_Exit_Exception`（`0x4123C4`/`0x413551`） | 06 决定特判或接受 abort（S0-6；唯一数据项为 06 `NormalExitSpecial`） | 06 完整处理 |
| 函数地址表 | 同 + 不生成 EH 正常入口 | 同 |

- **host C++ EH 编译开关**（`-fno-exceptions`/`/EH*`、S0-6B 窄子配置）归 12（A30）/06；02 的
  `GuestAbi`/`HostTypeSpec`/函数表/ABI 条目在 Stage 0 与完整集相同，不依赖 host EH 是否开启。
  Stage 0/完整集的 trap 都走 07 的 API（§5.1）；02 不另造 `guest_trap`/`guest_terminate`。

---

## 6. 验证 / 观测

### 6.1 构建期静态验证（输入/输出/不变量）

**输入**：PE 字节、`.lst`/`.c` 提示、03 的 `AbiFacts`（含 05 `FramePlan` 的帧结果）、01 的
`ModuleScope`/固定基址/根、08 的 RTTI 根清单、10/11 的 ABI/原型/`CrtManifest` 视图。**输出**：
`abi-report`（JSON/文本）、`GuestAbi`/`AbiId`/`HostTypeSpec`/函数表/`CrtEntryView` 与生成物。

**必须成立的不变量/读数**（可在构建期工具中检查；不设独立 oracle，不做全量状态比较）：

1. 入口集合覆盖：所有直接 call/jmp 目标都在正常入口或 EH/别名/窗口中有归属；无未解释的
   `mid_entry`/`code_overlap`。
2. 所有调用点的目标解析为 T0..T4，或明确 T5（报告）；**T3 的 expected `AbiId` 必须在 target 的
   `accepted_abi_ids`/`AbiCompat` 兼容集合内（§2.6.4）**；**T4 只出现在 `T4ApprovalManifest` 批准站点**
   （默认清单为空）；每个 T0/T1 目标有 ABI/宿主函数（**T1 IAT 直接调用可用 10/11 契约，不要求
   表项/`guest_fn32`**）；每个 T2 候选都是入口；vtable 槽/函数指针表中的每个可调用目标都有入口；
   adjustor thunk 被拆分。
3. 所有正常 guest 入口（及按需物化的 IAT/host shim 入口）有 `GuestAbi` 或显式 `trap_only`（并计数）；
   可达闭包中无 unknown（strict）；T1 IAT direct-only 不要求表项/`guest_fn32`。
4. 表值唯一：每个 `guest_fn32` 表项值唯一；无模块窗口/合成窗口冲突；合成值只来自 02 分配器
   （01/04 值域内、键唯一、不复用）；**IAT 只在 `IatSlotPlan.materialize_value` 时分配/写槽/建表；
   `CallOnlyFolded` 且无数据读无值/表/槽写入**；10 catalog/01 IAT binding 取同一值；12 校验/pin；EH
   chunk/funclet/handler stub 不在可调用表（或在非可调用索引中）。
5. 每函数检查：`abi.params` 的位置/大小与 body 栈/寄存器事实一致；返回类与 callee writes ∩
   caller consumes 一致；`ret imm`/byval/varargs/sret 字段与证据一致；guest/T varargs 的 host 形态是
   `g32 arg_area`（可选 `u32 slot_count`），不含 `VarArgSpan`/按值 host 聚合；**host-owned varargs**
   标 `HostVarargs`、无固定 `InvokerFn`、静态 arity 0–7、host `...`。
6. `.c` 冲突清单：已知 6 个反例 + `sub_4BF8D0`/`sub_4D7100`/`sub_4E2100`/`wsprintfA` 等出现预期
   `cfile_mismatch`；它们的机器 ABI 与夹具相符（不是由 `.c` 决定）。
7. EH 归属（02 拥有）：`EhWindow`/`EhRef` 的 chunk owner/shared/parent/handler stub 与 EH 元数据/
   06 语义计划按 EA 对齐；544 handler stub 全被标非正常；502 chunks/122 collapsed chunks 无一个被
   误当正常入口（除非有 address-taken 证据）；06 的 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan`
   按 EA 与 02 窗口对齐（02 不保存 role/exit/state/try）。
8. 复现报告读数（同一 EA/日期/命令口径）：proc 3813、collapsed 1683、chunks 502、collapsed chunks
   122、非 proc/21、vtable/表项、94 shared FI/367 funcs、handler stub 544、`retn`/`ret imm` 口径、
   **guest varargs 622（252+365+5）+ `wsprintfA` 68 host 可见点（61 direct + 7 IAT）**——只作为
   "识别没漏"的读数，不作为实现对等证明；622 与 68 不重复相加。
9. 两端生成的 host 类型/ABI key 相同（同一输入下 `AbiId`/`HostTypeId` 集合一致；无 per-target ABI
   差异）；guest/T 生成源不含 host `...`/host sret/host 聚合返回/long double（host-owned `HostVarargs`
   例外按 10/11 声明）；host RTTI 关闭（12 校验）。
10. **ABI/术语/表不重复**：`AbiDesc`/`FunctionAbi`/`AbiSig` 只有 `GuestAbi` 一份；`GuestCall`/
    `CallResult`/`HostFnRef` 只有 `GuestCallFrame`/`GuestRetBuf`/`InvokerFn` 映射；`VarArgSpan` 不存在；
    `CrtAbi`/`CrtEntry`/`CrtManifest` 是 02 视图/11 表，不另造 ABI；同一函数/回调的一个 `AbiId`，
    06/07/10/11 不复制第二套；02 不定义 07 的 trap/fault API。
11. **RTTI 数据/函数**：TypeDescriptor/ThrowInfo/CTA/CT/COL 不在函数表/入口；RTTI 运行时/折叠 helper
    在根/入口表；vtable 扫描不读取 TypeDescriptor/TypeInfo 类型；`___TypeMatch` 等不双实现；host RTTI
    关闭由 12 校验。
12. **runtime/callback 条目**：`__CxxThrowException@8`、`_set_se_translator`、translator、UEF、
    `RaiseException`、`_set_new_handler`、`_atexit`/`_initterm`、WndProc/线程 start 等每个条目在 02
    有唯一 `AbiId`/表项；`CrtEntry`/`CrtManifest` 路由/owner 与 11 一致；02 不生成这些函数体
    （R 由 11/06/07/10 定）；`NormalExitSpecial` 只由 06 拥有。
13. `abi_overrides` 每条都能解析到 EA 且有 fixture/证据；无未解析 override。
14. **Crt 映射**：`CrtAbi` 每个取值映射到对应 `GuestAbi`/`HelperAnnotation`；`CrtCallRequirement`
    映射到 `CallSiteAbi`/`CallShape`；`CrtEntry.host_symbol`/`host_signature`/`address_taken_ok` 与 02
    表一致；03 消费 `CrtManifest`；12 校验；无第二份 ABI 表。
15. **T4 审批（A33）**：`T4ApprovalManifest` 默认空；每个 T4 调用点都有完整批准记录
    （`site_ea`/`function_ea`/owner/reason/evidence/`abi_id`）；未批准 T4 站点构建期失败/报告；
    T1/T2/T3 不匹配/ABI 未知不是 T4；`sub_4B5A30` 的 `0x4B5A51` 按候选 vtable/T3，不默认 T4。
16. **host-owned varargs（A7/A24）**：`wsprintfA` 可见点 68（61 direct + 7 IAT）、每点 vararg 槽数 0–7、
    均静态 T1、标 `HostVarargs` 且无固定 `InvokerFn`；生成调用点传 host `u32` 槽（64-bit/double
    两槽），shim host `va_list`/`FormatService`；不生成 per-arity wrapper；IAT/合成 `guest_fn32` 按
    `IatSlotPlan` 按需物化（物化值不变）；guest/T varargs 仍 `g32 arg_area`。
17. **ABI 兼容/共享 return-0（review-2）**：`this_unused`/`accepted_abi_ids`/`AbiCompat` 冻结；
    `sub_4D3DA0` 与 25 个 vtable 槽共享仍**一个 FunctionEntry/一个 FnTableEntry/一个 guest_fn32**；
    每个兼容 expected 进 accepted 集合，按 `HostTypeId` 生成/复用 `compat_host_fn`；T3 不按 `abi_id`
    相等误拒；不兼容槽写入 `abi_compat_conflict` 并 report/abort；不默认 T4；无 25 个复制入口/AbiId。
18. **生成器身份边界**：生成器只按分析数据/通用关系（`AbiFacts`/`GuestAbi`/`FunctionEntry`/
    `FnTableEntry`/`accepted_abi_ids`/`AbiCompat`）选择 ABI/arity/行为，不按函数名/EA 分支；
    identity-aware 仅允许外部 import/export/shim/CRT 契约、模块根/函数表数据、带证据的显式批准/覆盖、
    诊断/日志；`sub_4D3DA0` 仅样例，规则是通用兼容关系，不是 EA 特判。
19. **IAT 直接展开**：T1 的 `call [IAT]` 与唯一 `mov reg,[IAT]; call reg` 由 03 直接生成 host 调用，
    不生成 `lookup_fn32`/IAT load/invoker；`IatSlotPlan` 覆盖 01/02/10/12；`CallOnlyFolded` 且无数据读
    不合成值/不写槽/不建表；`DataRead`/`AddressTaken`/`UnknownIndirect`/`IatWrite`/`Mixed` 按需物化同一值；
    无未计划 IAT 读/写；T3/T5 只用于不可静态证明的间接目标，A33 不变。

**回归夹具（EA 锚，不是行号；只用静态分析/夹具，不要求启动游戏）**：

- `sub_4CF190`（ST0 double；`0x4CDC56` 唯一调用点/`0x4CDC5B fstp`）→ `F64_ST0`/`value=F64`；
  非 void、非 EAX；`.c` conflict。
- `sub_407540`（ECX this；EBX/EDI 非参数；`0x4078C2`/`0x4078C8` → EDX:EAX）→ `I64`、params 仅 ECX；
  `sub_476710` 尾壳只提供 ECX、返回值透传；`0x526BD4` 表项 ABI 一致。
- `sub_4B87B0`（`0x4B8865 rep movsd`/`0x4B886E retn 108h`；call `0x4B8C16`）→ byval 264 B；
  cleanup callee 264；ECX 位置由 liveness 确认；`.c` 63 参 conflict。
- `sub_407CD0`（4 个调用点 push 8 B；body 1 参）→ params 1 + callsite surplus；非 sret。
- `sub_4D6D90` / `sub_4E3720`（cast 变体）→ canonical/variants；无未解释 `location_conflict`。
- `sub_4DCD50`（ECX/EDX + 2 栈参；`0x4DCE0D retn`/`0x4DD9BB add esp,8`）→ cleanup=caller；
  fastcall 标签仅 hint。
- `sub_4BF8D0`/`sub_4D7100`（EDX:EAX；`0x4BC509`/`0x4D7679` 等）→ `I64`。
- `sub_4E2100`（EAX 参数、ST0 返回；`0x4E22E0` 后 EDX 是 caller-local）→ params EAX、ret ST0；
  EDX 不返回。
- `sub_4E2100`/`sub_4CF2D0`/`sub_47CC10` 的 caller-local EDX 不产生 `I64` 假阳性。
- `sub_4BFD50`（`ArgList=0Ch`/`0x4BFD66`）→ varargs + `va_list=g32`；`sub_408050`/`sub_4A1C50`/
  `sub_4BFDA0`/`sub_4BFE00`/`sub_4C8EE0`；`_sprintf_s@0x4E8A19`/`_vsprintf_s@0x4ED2E2` 的 arg_area 原型。
- `wsprintfA` casts → 单 canonical host-varargs 原型 + variants；**可见点 68（61 direct + 7 IAT）**、
  每点 vararg 槽数 0–7、静态 T1、`HostVarargs`/无固定 `InvokerFn`；`_sprintf_s` 365/`_printf` 5 为 **A35 T**
  （guest `arg_area`/guest `va_list`，不调用 `FormatService`）；guest varargs 622 + wsprintfA 68 host 单列。
- `sub_4B5A30` 的 `0x4B5A51` 调用点：候选 vtable/期望 ABI → T3 typed trampoline/兼容校验，**不是
  默认 T4**；只有列入 `T4ApprovalManifest` 才可 T4。
- IAT 直接展开夹具：`wsprintfA` 的 7 个 IAT 调用点与 `RaiseException` 的 IAT 调用点均 T1 直接 host
  调用（不 load IAT、不 lookup、不 invoker）；如果某 IAT 只有该类使用且无数据读/取址，`IatSlotPlan`
  必须 `CallOnlyFolded`（无合成值/表/槽写入）；若另有数据读/取址/未知间接使用则按需物化同一合成值。
- `sub_4D3DA0`（`xor eax,eax; retn`）共享 return-0 夹具：25 个 vtable 槽指向同一个 `guest_fn32`/
  `FunctionEntry`；目标 `this_unused=true`、返回 I32、required inputs 空；`accepted_abi_ids` 含 target
  `abi_id` 与所有兼容 expected（25 槽的 expected 列表由 10/12 报告）；T3 typed trampoline 按 expected
  的 `HostTypeId` 使用/复用 `compat_host_fn`；不兼容槽 report/abort，不默认 T4。
- `sub_4539B0`/`sub_453A00`/`_atexit` 回调（`loc_51C310/51C340/51C370`）→ 回调 ABI 合同；`_set_*`
  安装点。
- `sub_4B92F0` WndProc/stdcall；`sub_45EAC0` EnumFont callback；`sub_4D5E40` fptc；`CreateThread`
  start `sub_4B5AA0`；这些回调入口的 ABI 能解析。
- `__CIsqrt`（`0x4E7F70`→`0x4F2808`→`0x4E7F8D`）→ 仅 `HelperAnnotation.flags_contract`；不是业务
  函数 ABI；`__ftol2_sse`（`0x4E82C0`）ST0 输入标注。
- `sub_4B52F0` `_GetClassObject@4`、AGERC `_GetInstance@0`/`_ShowDialog@12`/`_OperateMenu@16` 导出 thunk
  （`0x10033121→0x10034D50` 等）→ 导出名/ABI/thunk 解析；`0x10034CA0` 反向 GetProcAddress 路径。
- `sub_401080`/`sub_401100`（thiscall）、`sub_40ED40`（fastcall）、`sub_408050`（varargs）、
  `loc_4D6E80`/`loc_4D6E70`（adjustor 拆分）、`loc_487BF0`（数据表入口）、`loc_51C310` 等。
- EH 夹具：`sub_412290`（含 EH 的 mixed；IDA 标 `__noreturn`，实际在 `0x4138E3 retn` 返回 `_WinMain`）、
  `_WinMain@16`（catch(...) 清理段）、
  14 个 mixed `retn` 函数（如 `sub_40A4C0` 的 `0x40A858 retn` vs `0x40A899 retn 0Ch`）、544 handler
  stubs/共享 FI；02 验证正常返回被正确排除 EH chunk 返回，且 `EhWindow` 的 owner/parent/alias
  与 06 语义计划按 EA 对齐（06 不再发现入口）。
- RTTI 夹具：TypeDescriptor/ThrowInfo/CTA/CT/COL（`??_R0*`/`??_R4*`、`ThrowInfo` 等）不被当作
  `FunctionEntry`；vtable 扫描不读取 TypeDescriptor/TypeInfo；`___RTtypeid`/`___RTDynamicCast`/
  `type_info::operator==`/`___TypeMatch` 等运行时/折叠 helper 进入根/表（T 或 R(08)/11 路由）。
- runtime/callback 夹具：`__CxxThrowException@8`（cdecl 2）、`_set_se_translator`（cdecl 1）、
  translator（cdecl 2）、UEF（stdcall 1）、`RaiseException`（stdcall 4）、`_set_new_handler`
  （cdecl 1）、`_atexit`（cdecl 0）、WndProc（stdcall 4）等各有唯一 `AbiId`/表项；`CrtEntry`/
  `CrtManifest` 映射与 11 一致；不生成业务函数体。
- Crt/varargs 夹具：`CrtAbi` 每个取值 → `GuestAbi`/`HelperAnnotation` 的投影；`CrtCallRequirement`
  → `CallSiteAbi`/`CallShape`；`VarArgSpan` 不存在；**`wsprintfA` 走 `HostVarargs`/host `...`（68 点）**；
  guest/T varargs（6 个 guest 定义、`_sprintf_s`/`_printf` 为 A35 T）用 `g32 arg_area`（+可选
  `u32 slot_count`）；`_sprintf_s`/`_printf` 不走 R/F、不调用 `FormatService`；`CrtEntry` 与 02 表一致；
  03 消费 `CrtManifest`。

### 6.2 运行期 / 存档已知路径（D6）

- 不设独立 oracle、不做逐位状态比较；按 D6 在存档/已知测试路径上验证：
  - 记录运行期 ABI 事件（一次性汇总/可选 opt-in）：表 miss、mid-entry、unknown ABI、tag mismatch、
    未批准 T4（应为 0；默认清单空）、T4 invoker（仅批准站点）、arg_missing、callback mismatch、
    host-varargs 非静态目标；**已知测试路径上应为 0**（除非显式记录的测试/未支持路径或已批准 T4）。
  - **IAT 直接路径**：已知 T1 `call [IAT]`/唯一 `mov reg,[IAT]; call reg` 应没有 lookup/IAT load/invoker
    事件；`CallOnlyFolded` IAT 不应出现槽读写；任何 `iat_plan_violation`/无计划 IAT 读应报告（构建期应
    已拒）。对经过的路径，从启动读取函数表规模、静态/动态条目、invoker 调用、临时 arg_area 次数等**读数**；
    只作观测/归因，不作阈值断言（AGENTS §12.6/§18）。
  - 重点路径应覆盖已知反例相关的代码（例如 `sub_4CF190` 所在调用链、`sub_407540` 的类/COM 路径、
    `sub_4B87B0` 的大 byval 调用、`_sprintf_s` 的 A35 T guest varargs 与 `wsprintfA` host-owned 68 点、`_GetClassObject@4`/
    AGERC 导出、WndProc 回调、DirectSound feeder 线程回调/入口、Live2D RTTI 的
    `___RTtypeid`/`___RTDynamicCast`、`__CxxThrowException` 的正常/错误路径、`_set_se_translator`
    安装/复位、UEF 回调），确认没有 ABI trap/错误入口。
  - 退出路径：若 Stage 0 决定正常退出特判，确认 `Command_Exit_Exception` 不在 02 表/ABI 层被误当异常；
    02 只保留正常 ABI/表项，`NormalExitSpecial` 归 06。
- 运行期不重新分析 guest 指令/ABI；表只接受构建/装载/注册的条目。若动态目标需要 ABI 而未注册 →
  trap，不在运行期猜。

### 6.3 两端验证

- 两端（Win x64 / macOS arm64）用**同一份**生成源/ABI 夹具：
  - 编译期：`AbiId`/`HostTypeId` 集合相同；guest/T Host 签名不含 host 敏感形态（host-owned `HostVarargs` 例外按 10/11 声明）；
  - 运行期：同一存档已知路径在两端均无 ABI trap；表值/入口解析一致（guest 可见值不依赖目标）；
  - 回调/多线程（DSound/WinMM）入口在两端各自宿主线程下解析正常；函数表并发读安全；
  - 跨模块（AGERC 固定 `0x10000000`）GetProcAddress/导出在两端同形；
  - RTTI 数据不是函数入口、RTTI 函数根在表；host RTTI 关闭（12 校验）两端一致；
  - 合成 `guest_fn32` 由 02 分配且值/表一致（01/04 值域不重叠；12 pin）；
  - 平台差异只出现在 05/07/09/10/11 层（不是 ABI 描述/tag；host-owned varargs 的 host `...` 在两端的编译器 lower 归 10/11 验证）。
- 真 MSVC/clang-cl Windows 上尚未测过（报告只用 Apple clang 交叉探针）；本设计避免依赖 host ABI
  特性，但仍需在两端实编验证 C-compatible 签名/typed trampoline/invoker（尤其 C++ 函数指针 cast
  与 C-compatible 结构体返回在我们不使用聚合返回的前提下消失）。

### 6.4 需要实验的项（不阻塞本节设计）

- Host 签名/typed trampoline/invoker 的最小原型在 win x64（MSVC/clang-cl）与 macOS arm64 的编译/运行；
- `GuestCallFrame` 的 arg_area 物化在 arena 栈/临时区的实现（05/04）；
- `EncodePointer`/`DecodePointer` 双射与 CRT sentinel 的兼容（10/11）；数据值（ThrowInfo）不得进 02 表；
- 固定基址（AGERC `0x10000000`、不重定位）、`ModuleScope` 下的模块窗口/函数表/导出 thunk 激活；
- 合成 `guest_fn32` 值域窗口（01/04）与 02 确定性分配器的接口/唯一性/pin；
- 回调从宿主线程（WinMM/DSound）进入 guest 的 ctx/异常边界（05/07/10）；
- 若未来采用 host 普通 C++ 返回结构（作为优化），需两端 ABI 探针；本设计默认不用。

---

## 7. 复用评估（`apps/emulator-lift` 与旧 AOT 材料）

### 7.1 可复用/可复制候选（按新方案重新论证）

| 来源（文件/符号） | 可利用的事实/机制 | 新方案改造点 | 结论 |
|---|---|---|---|
| `src/core/image.{h,cpp}`（PE 读取） | PE 头/导入/导出/节表/入口解析（旧实现只读 PE32、固定 ImageBase） | 用于 01 装载与 02 发现入口/导出/导入；**本版固定基址（AGE `0x400000`/AGERC `0x10000000`、不重定位、冲突 abort）与 A4 一致**；重定位是未来独立设计，不能从旧实现推导为当前能力 | **复用事实/解析；重写装载约定** |
| `src/core/lst_index.{h,cpp}` + `tools/disasm*.mjs` | `.lst` 解析/按 EA 查询/反汇编查询（只读视图） | 只作线索/离线分析；生产发现必须按 PE 字节重解码；不把 `.lst` 当范围真源 | **条件复用（仅 hint/离线）** |
| `src/core/shims.h` `ShimRegistry`/`ShimDef`/`addRuntime`/`addStub`/`bind`/桩页发号 | 唯一 guest 地址/桩页/注册表/线程安全的注册架构 | 新 shim 是 host typed 调用（10 设计），不再用 `ShimCall` 从 guest 栈读参；表项需要 `AbiId`/`HostFn`/`Invoker`；`Conv {Stdcall,Cdecl,Varargs}` 三值**不继承**；`addRuntime`/桩页思想只作注册机制参考；**合成值发号归 02**（01/04 只给值域），不沿用桩页发号 | **复用注册机制思路；重写 ABI/调用接口** |
| `src/core/shims.cpp` `ShimCall::u32` 等 | 旧 guest 栈读参行为（历史证据） | 新 host 接口不读 guest `[esp+4+4i]`；guest/T varargs 用显式 arg_area；host-owned varargs（A7/A24）例外用 host C++ `...`/host `va_list` | **不复用调用路径；仅参考历史** |
| `src/gen/lift_struct.cpp` `ret_cleanup`（429–584 行） | 从机器码的 `ret imm` 唯一性推清栈；尾跳壳清理传播；多值/无 ret 保守 0 | 复用算法思想；新模型只用于正常返回（排除 EH chunk/funclet）、`ret imm` 作参数/清栈证据；不再维护 `s.esp` 数据流；EH 混合函数需要范围过滤 | **复用算法，重写归属/过滤** |
| `src/gen/lift_iat.h/.cpp` | 每个导入的 `IatRow`/`conv`/`argc`/`cleanup` 形状与 `addRuntime`/`addStub`/wsprintfA 特判 | 新导入 ABI 由 10 的原型 + `GuestAbi`；`cleanup=(conv==Stdcall)?argc*4:0` 的旧三值口径不继承；IAT 槽合成值按 `IatSlotPlan` 由 **02 按需发号**（10 catalog 引用、01 写同一值；CallOnlyFolded 不分配/不写）；静态绑定需 `AbiId`/typed 入口；T1 `call [IAT]`/唯一 `mov reg,[IAT]; call reg` 直接 host 调用、无 lookup/IAT load/invoker | **复用“每导入带 ABI 元数据”的形状；重写** |
| `src/gen/lift_gen*.cpp`/`lift_table.inc` 生成 | 生成期产出表、确定性构造、入口 EA 列表 | 新函数表是**地址解析表**（非入口派发）；不生成 `switch %ea`/每 EA 入口；表项带 ABI/宿主函数/invoker；生成器由 12 管线接入 | **复用确定性和表构造思路；不继承派发语义** |
| `src/aot/aot_dispatch.{h,cpp}`（`AotEntry`/开放寻址表/`tableNeighbors`/miss 诊断） | 精确 EA 查找、哈希表/载荷、miss 报 EA、nearest 诊断 | 作为**函数地址表**的查询基础设施候选；去掉 `LiftFn` 的 `(cpu,mem,ea)` 旧签名和"分派循环"角色；表项新增 ABI/宿主函数/invoker/kind；静态表只读、动态注册；不把 EA→入口当 `switch %ea` | **复用查找/诊断结构；重写表项与语义** |
| `src/aot/aot_host.cpp`/`aot_dispatch` 的 pin/生成物身份 | 生成物 sha/entry/表身份核对思路 | 12 构建管线复用 pin 思路；与 02 的 ABI/表产物身份一起核对（EA/ABI key 版本） | **交给 12；02 提供 ABI 身份** |
| `src/core/host_depth.h`/`guest_token` 等线程/容器令牌 | 线程/重入/令牌经验 | 05/10 复用；函数表不依赖旧令牌模型（D4 真线程） | **相关但不属 02** |
| `src/aot/lift_abi.{h,cpp}`（`LiftFn`、`lift_call_guest`、`ShimOutcome`、`take_control`） | 旧 AOT 的 host/shim/回调衔接机制（历史证据） | 新方案：shim 是 host call，回调走函数表/typed，不用 `take_control`/续延/`LiftFn(cpu,mem,ea)`；旧 `%st`/canonical 状态不继承 | **不复用 ABI/调用路径；仅作背景** |
| `src/core/guest_call.{h,cpp}`（`GuestCallStack`/`kContinuationEa`/SEH 哨兵） | guest 回调栈/续延/SEH 边界的历史实现 | 新方案回调是 host 调用（§1.5），无 guest 续延/入栈模拟；不继承 | **不复用** |
| `src/gen/lift_entry_policy.h`（U 例外/root policy） | 旧 C1b 的 root/异常 policy（历史） | 新方案没有入口派发/U-ABI 组件；不继承；仅保留“某些 EA 有特殊处理”的经验 | **不复用** |
| `docs/03-emulator/aot-function-abi-design.md` §3.4 guest ABI 表 | cdecl/stdcall/thiscall/fastcall/varargs 的参数/清栈/EAX/EDX:EAX/ST0/sret/`ret imm`/callee-saved/x86-32 no AL 等**guest 侧事实** | 作为事实输入；本设计按 D5 用机器证据验证；不继承它的 host/IR 形状；`__usercall`/sret 需新证据 | **复用 guest 事实表（经本次核实）；不继承 IR/ABI 机制** |
| 旧 AOT 文档 §3.1/§3.6/§3.7/§11 的 host ABI 探针/`%LiftEntry` | Win64/ARM64 的 sret/返回探针背景 | 本设计不使用 host sret/聚合返回/`%LiftEntry`；保留作验收背景/反例，不成为函数表字段前提 | **不继承；仅背景** |
| `src/aot/guest_state.h` `%GuestState`/`GuestRet` | 旧 canonical/ABI 结构（历史） | 新方案无 `%st`/canonical；`GuestCallFrame` 是临时参数/返回区，不是 272 B 状态；不复用布局 | **不复用** |
| `docs/03-emulator/aot-function-abi-design.md` §3.2 D-ABI/U-ABI/§4.4 `ret_ea` | 旧两档签名/调用状态机 | 不继承；新表/typed/invoker 完全替代 | **不复用** |
| `src/aot/login` 旧 `FnTable`/ABI tag 原型（报告 §1.4/§1.5 提及） | 尝试过的 FnTable/ABI tag/`lift_4BFD50(g32 Format, g32 ArgList)` 机制 | 作为思路验证（varargs 参数块）参考；不继承 `void*` cast 的旧假设；按本设计重定义表/tag/varargs；无旧代码直接搬运 | **仅参考机制** |

### 7.2 不继承的旧假设（显式）

- `%st`/canonical/`%GuestState`/逐函数 live-in/out 聚合/状态保存恢复；本设计只跨调用传参数/返回值，
  不维护机器状态。
- **本版不把 `.reloc`/运行期重定位当能力**：固定基址（AGE `0x400000`/AGERC `0x10000000`）是本版口径；
  重定位需与 `.reloc`、生成代码地址物化、函数表/导出 EA、12 pin 一起另立设计（A4）。
- 入口派发表/`@lookup_entry`/`LiftEntry`/`switch %ea`/`lift_dyn`/trampoline/块缓存入口/把 call 返回后
  EA 当入口；本设计直接调用 typed host 函数，函数表只做值解析。
- 旧 `Conv {Stdcall,Cdecl,Varargs}` 三值与 `cleanup = stdcall?argc*4:0`；本设计用完整 `GuestAbi`
  （位置/返回/清栈/varargs/sret）。
- 旧/简单的 `tag == expected` 作为唯一 ABI 验证（会误拒共享 return-0/this_unused）；本设计用
  `accepted_abi_ids`/`this_unused`/`AbiCompat` 兼容关系（§2.6.4），但不会用宽松兼容掩盖真实读参/返回差异。
- 旧 shim 的 `X86&`/`ShimCall` 从 guest 栈读参、`take_control`/`ShimOutcome`/`GuestCallStack`/
  `kContinuationEa`/SEH 哨兵；新 shim 是 host C++ typed 调用（10 设计），回调直接 host call。
- 旧 `LiftFn = u32(*)(void* cpu, u8* mem, u32 ea)`、`lift_call_guest`/`lift_call_guest_sync`、
  `ret_ea` 令牌、BAIL/HANDOFF/status/detail/SEH-PENDING；新 ABI 不包含这些状态。
- 旧 D-ABI/U-ABI 两档、`%cpu`/`%st`、组件分区/root/promote/闭包切分作为 ABI/入口前提。
- `.c`/IDA 的 `__thiscall`/`__usercall`/`__userpurge`/`@<ebx>` 注解当真实合同；`Conv`/`.c` 定义
  直接当 ABI。`.c` 是线索，不是真源。
- `sret` 当 host sret/`%LiftEntry` 隐藏指针；**guest/T varargs 当 host `...`**；`long double` 当 host long double；
  `__m128`/聚合当 host 按值返回（全部改为显式 guest 指针/输出槽）；**host-owned varargs 例外（A7/A24）
  允许 host `...`/host `va_list`，不是 guest varargs**。
- `ret imm` 直接当清栈/调用约定（忽略 EH catch 的 `retn`/14 mixed）；`ret imm` 驱动 guest ESP 数据流。
- 把 `caller-local` 寄存器（EDX 等）当被调方隐藏输出；把 callee 的 `writes` 当破坏调用方 SSA。
- EFLAGS/ST0 helper 内部通道当业务签名门槛（`__CIsqrt` ZF 手动、D8；ST0 in 由 11/helper 合同）。
- 旧 AOT 的 `x86` 解释器/dispatcher/入口表/块缓存/状态机作为运行期执行路径；新方案执行源只有 IR/
  低层 C++ 与 host shim；不设 native override（AGENTS §12.8）。
- 旧 `%LiftEntry`/host sret 阈值（Win64 RCX sret / ARM64 x8）作为本设计签名前提；本设计显式 sret 指针，
  不依赖宿主聚合返回。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 风险与未决（按影响）

| # | 风险/未决 | 影响 | 缓解/验证 |
|---|---|---|---|
| R1 | 参数/返回推断的 liveness 不完整（帧基址/FPO/fuzzy-sp/EH prologue/`rep movsd`/尾部透传） | 错误 ABI → 整个调用链错 | **03 的 `AbiFacts`**（03 正在补；含 `frame_unknown`/AbiFacts；`stack_base_model` = 03 帧分析 + 05 `FramePlan`）；用已知反例夹具；human override；不猜 |
| R2 | `.c` 注解 82 个/59 个 ebx/esi/edi/ebp 参数只抽核了 `sub_407540`、`sub_4E2100`；其余真假未全量 | 位置错/假参 | 全量 entry-live-in + save/restore；`@<ebx>` 等只作 hint |
| R3 | `call reg` 来源细分（2631/167/36/182/12）是审计读数未独立复核；vtable 表项/尾部口径 2411 vs 2427 | 间接目标/ABI 覆盖漏 | 用 03 的来源证据完整分类；未解析默认 T5/trap（T4 仅批准）；报告未分类数 |
| R4 | 1546 个"无直接调用点"是上界；address-taken 分类可能漏/多 | 漏函数/多假入口 | T-FNPTR 上下文规则、suspect 列表、人工复核；所有正常入口表项；不要靠 `.c` |
| R5 | sret 无确认实例（只保留字段/算法）；若后续出现自动推断困难 | 隐藏返回指针/参数错 | 默认不启用；候选走 override/人工；不因 `.c` 无 `__return_ptr` 就删字段 |
| R6 | guest varargs 622（252+365+5）是当前计数；collapsed/间接/寄存器调用未计；guest/T `arg_area` vs host-owned `...`；`wsprintfA` 68 点/arity 0–7 | `_sprintf_s`/`_printf`/`wsprintfA` 路径 | `_sprintf_s`/`_printf` A35 T→guest `g32 arg_area`/guest `va_list`（不调用 FormatService）；host-owned `HostVarargs`/host `...`（wsprintfA 68=61 direct+7 IAT，静态 T1）；10/11 确认原型；已知路径观测（A7/A24/N3/A35） |
| R7 | EH chunk/funclet/shared 归属**已归 02**，但 06 语义计划可能按不同 EA/粒度绑定；直接 call cleanup chunk | 窗口/语义对不上/误当正常入口 | 02 拥有 `EhWindow` 发现/归属；R-2/R-5；06 的 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` 按 EA 关联；02 不保存语义字段；`NonCallableEh` |
| R8 | 宿主不建模 caller-saved clobber/隐藏输出；与旧机器不同 | 依赖隐藏输出/UB 的代码行为差 | 记录 `hidden_output_candidate`；只确认 ZF helper；按 C++ UB/不模拟 |
| R9 | Stage 0 首阶段/正常退出特判未定；若所有 throw terminate 正常退出 abort | 验证路径含退出 | 06/user 裁决；02 不设 ABI 特判；表/ABI 不变；`NormalExitSpecial` 归 06 |
| R10 | 动态模块（任意 DLL 名/导出）与未实现 API；AGERC 固定基址/`ModuleScope`（D13/A29） | 运行期 miss/错误模块 | 01/10/12 策略；**固定基址、本版不重定位**；已知模块预分析；未实现为 trap；AGERC 是否生成由 `ModuleScope`；不默认 stub |
| R11 | `EncodePointer`/`DecodePointer` 双射与 `_atexit` sentinel `0x4F0941` 的语义；数据/函数边界 | 退出/清理错误/误解析 | 10/11 定编码/哨兵；02 只解析已 Decode 的函数值；`ThrowInfo`/`__ExceptionPtr` 等数据不进表（A27） |
| R12 | 两端实际工具链（Win MSVC/clang-cl）未实编；host 类型/函数指针 cast/`V128` 等边界；host-owned varargs 的两端 host ABI | 平台失败 | 可移植 C-compatible 签名；guest/T 不使用 host sret/varargs/聚合返回；host-owned varargs 例外按 10/11 声明并两端夹具编译/运行 |
| R13 | 函数表全 guest 函数（~5.5k+；IAT/host shim 仅按 `IatSlotPlan` 物化）大小/性能/线程注册；合成值域/唯一性 | 启动/内存/并发 | 不可变静态表 + 原子动态发布；02 拥有表/合成值分配、01/04 值域；12 校验/pin；02 建议全函数；性能读数只作归因 |
| R14 | `__CIsqrt`/`__ftol2*` helper ST0/flags 合同、CRT 替换范围（11） | helper 链错误/业务 ABI 污染 | HelperAnnotation 独立；不把业务 flags 纳入；`CrtAbi`/`CrtManifest` 映射（11）；11 替换清单 |
| R15 | 多签名/cast 的“同一函数不同位置”无通用自动解 | 构建错误/人工 | 位置冲突显式报告；override；不以 `.c` 猜 |
| R16 | EH SEH4/39 帧与 C++ EH 的交互不在本模块；异常跨 host 边界 | Stage 0/完整集失败 | 06/07 设计；02 只做入口/窗口/ABI（窗口归 02，语义归 06） |
| R17 | 目标程序 `_memcpy` 等 collapsed 解码不完整 | 发现/ABI 证据缺口 | 03 CFG/数据边界解码；不解码处不推 ABI；报告 |
| R18 | 生成器/03 接口（AbiFacts）未定/变更；03 的 `CallPlan` 等 plan 边界 | 返工/接口漂移 | §4 明确 02 消费合同；03 的 plan 归 03；先做 03 `AbiFacts` 最小集原型 |
| R19 | RTTI 数据/函数边界、折叠 helper 根、T/R 路由（08/11） | 误把数据当入口/漏根/双实现 | 02 确认 TypeDescriptor/ThrowInfo 非入口；RTTI 函数根/表项；vtable 扫描不依赖 RTTI 类型；`___TypeMatch` 等按 08/11；host RTTI 关闭由 12 |
| R20 | 10/11 的 ABI/varargs/CRT 术语未同步到 02（H4/M16） | 生成头/调用不一致 | §4.2.2 映射表；`VarArgSpan` 删除；guest/T `g32 arg_area` vs host-owned `HostVarargs`/host `...`；`CrtAbi`↔`AbiId`；10/11 引用同一 `AbiId`；12 校验 |
| R21 | 02 的错误分类与 07 trap/fault API 未对齐 | 多套 trap/诊断 | 02 只给 `LookupStatus`/`AbiError`；07 拥有 `fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`/`FaultRecord`；12 生成公共声明 |
| R22 | 01/02 `ModuleFnDesc` 字段/根路径不闭合（P6/M7）：缺字段、`ea`/基址不符、重复根、`declare_root` 双路径、`register_module_function` 被当根 | 根 ABI/表缺失或两条根路径 | **P6 已冻结**：`ModuleFnDesc` 字段（§4.1）+ 唯一 `register_module_functions(span<const ModuleFnDesc>)`；`declare_root` 删除；`register_module_function` 仅非根；`ModuleScope` 01/12 定、02 消费；构建期 `root_invalid/root_duplicate/root_not_declared` |
| R23 | T4 被当默认/兜底；未批准站点进入 frame/invoker；T1/T2/T3 不匹配自动降级 | 错误 ABI/静默 fallback | **A33**：`T4ApprovalManifest`（默认空）+ `T4Approval` 字段；T1/T2/T3 不匹配→trap（T5）；ABI 未知→T5；03 只对批准站点生成 T4；12 构建期拒绝未批准；`sub_4B5A30@0x4B5A51` 走候选 vtable/T3 |
| R24 | host-owned varargs（`wsprintfA` 等）被错误套 guest `arg_area`/固定 `InvokerFn`/T4，或 arity 不一致 | 调用 ABI 错/无法调用 | **A7/A24**：`HostVarargs`/`HostVarargsEntry`（无固定 `InvokerFn`）；68 点（61 direct+7 IAT）静态 T1、每点 vararg 槽数 0–7；host `...`/host `va_list`/FormatService；不生成 per-arity wrapper；guest/T 仍 `arg_area` |
| R25 | 共享 return-0/this_unused 目标被单一 `abi_id` 误拒，或被复制成 25 个入口/AbiId；不兼容槽被静默当 T4/丢槽 | 共享 vtable 调用误 trap/表膨胀/ABI 错 | **review-2**：`this_unused` + `accepted_abi_ids`/`AbiCompat`（§2.6.4）；一个 EA 一个 entry/值；`sub_4D3DA0` 25 槽逐槽报告/abort 不兼容；T3 按兼容关系；不默认 T4；12 校验 |
| R26 | 生成器泄漏 per-EA/函数名分支（人工分析后直接写 `sub_*` ABI2/trap 特判），或未登记的 identity-aware 分支 | 生成器不可审计/难移植/隐藏行为 | **§2.4.10**：EA/名字不是 ABI 来源；允许项仅外部契约/根与表数据/带证据批准覆盖/诊断；`sub_4D3DA0` 仅样例；12 lint/report `identity_branch_forbidden`；人工 override 作为数据记录 |
| R27 | T1 IAT 调用仍走 `lookup_fn32`/IAT load/invoker；或全部折叠的 IAT 仍被物化/建表/写槽；或有数据读却未物化 | 运行期多余查表/错误错误值/表膨胀；guest 读到无效值 | **§2.6.1/§3.4/§4.1**：`call [IAT]`/唯一 `mov reg,[IAT]; call reg` 直接 host 调用；`IatSlotPlan` 判定按需物化；CallOnlyFolded 无值/表/槽写；T3/T5 仅不可证明间接；12 校验无多余 load/lookup/invoker/无未计划读 |

### 8.2 需要 lead/用户裁决的点（不擅自定）

1. **`strict` 默认**：可达闭包 ABI unknown/冲突 → 构建失败（本设计建议） vs 全部 trap 让构建通过
   （bring-up 选项）。本设计默认 strict，`preview-trap` 只给不可达/未生成入口。
2. **函数表范围**：所有正常入口登记（本设计建议）vs 只登记 address-taken/回调/导出。全函数便于
   精确 miss/mid-entry 诊断，代价小。
3. **sret 全量清点**：需要额外专门扫描/人工；当前无实例，保持字段不启用。
4. **`__usercall` 注解人工复核**：82 个注解定义/59 个 ebx/esi/edi/ebp 需要全量 liveness；是否本次
   实现就全量核，或只对可达函数核（按 03 闭包）。
5. **Stage 0 / 正常退出**：见 R9；由 06/user 定，02 不代裁。
6. **动态模块/未知导出**：01/10 的策略（已知模块/任意 PE/返回 0/trap）；02 只要求句柄有 ABI 或 trap。
7. **host 类型优化**：是否未来采用按值宿主结构/向量返回（本设计明确不采用；若采用需两端 ABI 探针）。
8. **AGERC `ModuleScope`**：01/12 决定本轮是否把 AGERC 列为生成根（A29/D13）；shim-only 时不生成
   03 body、由 01/10/11 回答导出；**不得用默认 stub**。
9. **RTTI T/R 路由与折叠 helper 根**：08/11 定 `___TypeMatch` 等 T/R 与根清单（A6/M10）；02 只给
   函数表/ABI；不能出现双实现。
10. **10/11 的 canonical 术语映射最终采用**：§4.2.2 为 02 侧冻结内容；10/11 若发现字段缺项，
    向 02 提补充，不私造平行 ABI。trap/fault API 最终签名由 07 定（A7）。
11. **T4 审批/`HostVarargs`**：`T4ApprovalManifest` 的批准/维护 owner 与最终 manifest 形态（03 生成/
    12 校验）；`HostVarargs` 各入口的 arity/固定前缀原型（10/11）；**`_sprintf_s`/`_printf` 已按 A35 T
    裁定，无 R/F/host-varargs 路线**；`CrtAbi`/`CrtEntry` 只需覆盖仍存在的 host-owned 入口（`wsprintfA`
    等），不用于 A35 T 函数。
12. **共享 return-0 / 25 槽 ABI 兼容清单**：25 个 vtable 槽的 expected `AbiId`/签名与不兼容槽清单
    （vtable/10 证据 + 12 报告）；`sub_4D3DA0` 的 `this_unused`/`accepted_abi_ids` 最终集合；03 的
    `compat_host_fn` 生成/命名；除 `sub_4D3DA0` 外共享空输入/return-constant stub 的清点。
13. **生成器 identity-aware 审计**：12 的 lint/report schema 与“允许的 identity-aware 记录/证据”清单；
    禁止 per-EA/name ABI/arity/行为分支；人工 override/T4 作为数据；无 per-EA 规则残留。
14. **IAT 直接展开/按需物化**：01/03/10/12 的 `IatSlotPlan` 字段/owner；`call [IAT]`/唯一
    `mov reg,[IAT]; call reg` 的折叠证明；`CallOnlyFolded` 不写槽/不建表/不分配合成值；DataRead/
    AddressTaken/UnknownIndirect/IatWrite/Mixed 的物化触发；T1 直接调用不产生 lookup/IAT load/invoker；12 校验。

### 8.3 需要的实验（先做小切片）

- [E1] 03 `AbiFacts` 最小原型：对 6 个反例 EA 产出帧基址/栈读/entry-live-in/返回点/尾跳/调用点。
- [E2] 02 发现/归属原型：PE 字节重解码 + 入口集合 + chunk/shared owner + handler stub 排除，复现
  已知计数（3813/1683/502/122/94/544 等）并列出未解释 target。
- [E3] host 边界原型（两端）：同一 `HostTypeSpec` 生成 `extern "C"` 标量/arg_area/sret 指针/out 槽函数，
  typed trampoline 与 invoker；guest/T 不依赖 host sret/varargs；host-owned varargs 例外按 10/11 原型
  单独验证；两端编译。
- [E4] 函数表/合成句柄原型：静态表 + 动态注册 + 线程安全 + lookup 状态（miss/mid/non-callable）。
- [E5] 回调/COM/vtable 原型：WndProc/COM stdcall 回调、arena vtable 槽、GetProcAddress 合成句柄、
  Encode/Decode 往返（与 10/11）。
- [E6] 固定基址/`ModuleScope` 原型（AGERC `0x10000000`、不重定位）与 `_GetClassObject@4` 双向路径
  （与 01/10/11/12）。
- [E7] ABI 术语/CRT 映射原型：`CrtAbi`↔`AbiId`、`CrtEntry`↔`FunctionEntry`/`CrtManifest`、
  `VarArgSpan`→`g32 arg_area`(+`u32 slot_count`)、合成值 02 分配器/值域、RTTI 数据/函数根与
  host RTTI 关闭检查（与 03/08/10/11/12）。
- [E8] T4 审批/`HostVarargs` 原型：默认空清单拒绝未批准 T4；`sub_4B5A30@0x4B5A51` 走候选 vtable/T3；
  `wsprintfA` 68 点 host `...`（61 direct+7 IAT，arity 0–7，无 per-arity wrapper）；IAT/合成值按需物化
  （若物化值不变）（与 03/10/11/12）。
- [E9] 共享 return-0/兼容关系原型：`sub_4D3DA0` 一个 entry/值，25 个 vtable 槽逐槽 expected ABI 与
  `accepted_abi_ids`/`this_unused`；兼容槽 T3 typed trampoline 通过 `compat_host_fn`，不兼容槽
  `abi_compat_conflict` report/abort（不默认 T4）；25 槽不产生 25 个入口/AbiId（与 03/10/12）。
- [E10] IAT 直接展开原型：`call [IAT]` 与唯一 `mov reg,[IAT]; call reg` 生成 host 调用，产物无
  `lookup_fn32`/IAT load/invoker；`IatSlotPlan` 的 CallOnlyFolded 不写槽/不建表/不分配；数据读/
  取址/未知间接按需物化同一值；01/10/02 对齐（与 01/03/10/12）。

### 8.4 实现顺序/切片（[估] 人日；不含 03/06/10/11 主体）

| 切片 | 内容 | 依赖 | 估 |
|---|---|---|---:|
| 02-0 | 数据模型（§4，含 `ModuleFnDesc`/`RootKind`）+ canonical ABI 术语/别名 + EH 窗口发现/归属扫描 + PE 重解码 + 报告骨架 + 唯一根注册路径（`register_module_functions`） | 03 解码/AbiFacts、01 PE/`ModuleScope`/根清单 | 3–5 |
| 02-1 | ABI 推断核心：栈/寄存器参数、entry-live-in/保存恢复、返回类（EAX/EDX:EAX/ST0/XMM）、尾跳/透传、fixtures | 02-0、03 AbiFacts | 6–10 |
| 02-2 | 清栈/`ret imm`/正常返回过滤、byval/aggregate、sret 字段、varargs/arg_area、usercall/子寄存器、多签名/cast | 02-1 | 4–7 |
| 02-3 | Host 签名/类型/AbiId/HostTypeId、typed trampoline、invoker、GuestCallFrame/RetBuf、table 数据结构 | 02-1/2、12 生成 | 4–6 |
| 02-4 | 调用目标解析 T0..T5（T4 仅批准站点/`T4ApprovalManifest`）：vtable/COM/回调/**IAT 直接展开（T1 无 lookup/load/invoker，`IatSlotPlan` 按需物化）**/GetProcAddress/EncodePointer/跨模块、合成句柄 API；`HostVarargs`/wsprintfA 入口；**`this_unused`/`accepted_abi_ids`/`AbiCompat` 与共享 return-0 25 槽报告**；RTTI 数据/函数根；runtime/callback 条目；`CrtAbi`/`CrtEntry`/`CrtManifest` 映射 | 01/10/03/08/11/12 | 5–8 |
| 02-5 | 运行期查找/注册/线程安全/miss/mid/unknown/trap 诊断 + 冲突报告/override 流程；07 trap 分类对接 | 02-3/4、07/12 | 3–5 |
| 02-6 | 两端验证夹具/已知路径读数/回调/固定基址模块/RTTI/CRT 映射最小原型；T4 审批拒绝与 host-varargs 68 点夹具；**`sub_4D3DA0` 25 vtable 槽/this_unused/兼容集合夹具**；**IAT direct/no lookup/按需物化夹具** | 02-0..5、05/07/08/09/10/11/12 | 3–5 |
| **合计** |  |  | **约 28–46 [估]** |

- 以上是设计/分析/边界实现的主切片，**不含** 03 的大型代码生成/AbiFacts 实现、06 的 EH 语义、
  10 的 310 导入/COM shim、11 的 CRT 替换、01 的装载；实际排期需与这些模块合计。
- **成本口径**：本表是 02 的增量设计/实现估算，**不与 03/06/10/11/12 的工作量相加**（review-b M18）；
  A4/A7/A11/A15/A24/A31/A33/L2 的映射/窗口/条目归入上表对应切片，不另开第二份 02 成本；跨模块的 03/06/10/11/12
  实现工作只在各自模块计一次。估算为 `[估]`，非承诺。
- 建议先做 02-0/02-1 + E1/E2，用已知反例把 ABI 判定固定住，再并行 02-4 的导入/回调表（依赖 10/11 的
  原型清单）；函数表/typed/invoker（02-3）在 03 的生成/ABI 形状定型后接入。

### 8.5 明确不做/不做保证

- 不保证 `.c` 签名；不保证按 `.c` 的 3 千多个 thiscall 直接生成；不保证 `__return_ptr` 0 就无 sret。
- 不保证未确认的 `sret`/varargs 间接调用/未知 `.c` 注解在无人工证据时自动正确；默认响亮的 build/trap。
- 不以 1546/3028/622（guest varargs）+68（wsprintfA host）等读数为精度，它们只是已知下界/上界；实现按真实 EA 扫描/分类为准。
- 不把旧 AOT 的运行期状态机/入口派发表/`Conv` 三值/`%st`/canonical 当新设计前提；不把旧实现
  “看起来能跑”当新设计验证。

---

## 9. 2026-12-17 复核修订（post-review：P6 / B2 / B3 / A33 / A7 / A24 / A35 / review-2 / 身份边界 / IAT 直接展开）

> 只改本文件；不改 06/07/08 的搜索/匹配实现，也不改 01 的实现。`review-a-post P6`、
> `review-b-post B2/B3`、**A33/A7/A24/A35**、**review-2（共享 return-0 ABI 兼容）**、**生成器身份边界**与
> **IAT 直接展开**在 02 的落实如下；
> A4/A5/A11/A15/A27/A29/A31/L2 的既有修订不变（A7/A24 的 varargs 例外见 §9.4）。

### 9.1 P6：`ModuleFnDesc` 与唯一根注册路径（已冻结）

- **`ModuleFnDesc` 字段**（§4.1）：`ea`、`module_id`、`root_kind`（`Entry`/`DllEntry`/`Export`/
  `InitTable`/`AtexitTarget`/`OtherAddressTaken`）、可选 `export_name`、可选 `ordinal`（+`has_ordinal`）、
  `owner`（`RootOwnerId`，01 的根 owner）、可选 `rva`。01 由 PE entry/DLL entry/export/初始化表/
  atexit 根清单构造；**不含 ABI/`guest_fn32`**（由 02 派生/生成）。
- **唯一根路径**：01 调 `register_module_functions(span<const ModuleFnDesc>)`；02 由 `ModuleFnDesc`
  派生 `FunctionEntry`（`root_kind`/`root_owner`/`export_name`/`export_ordinal`）与 ABI，并登记函数表。
  **`declare_root` 删除**；不再有“02 `declare_root` + 01 另传 root 表”双路径。01 不再调用
  `declare_root`/`guest_fn32_of`/`register_runtime_target`/`AbiServices::abi_for_export`；01 的
  `EntryInvoker` 只是 01 的 facade，不是 02 的根注册 API。
- **`register_module_function`**：保留，但只登记**非根**单入口（02/03 发现/生成的 helper/thunk/额外
  entry），不替代 `ModuleFnDesc` 根；根 EA 若只经它注册 → 构建错误 `root_not_declared`。
  **`register_host_function`** 用于合成 host 函数（10/01；使用 `alloc_synthetic_fn_value`）；
  **`register_alias`** 只做已注册目标的别名；**`lookup_fn32`** 只查询；**`alloc_synthetic_fn_value`**
  只发合成 `guest_fn32`，均**不是根路径**。
- **`ModuleScope`**：由 01/12 定义；01 只为本轮 in-scope 模块构造 `ModuleFnDesc`（AGE 恒在；AGERC
  仅在 scope 内）；02 只消费 descriptors，不决定 scope、不为 scope 外模块造 ABI/body；scope 外导出
  由 01/10/11 回答（实现/trap，非默认 stub）。
- **更新落点**：§2.2（根路径）、§3.4.3（API/关系）、§4.1（`ModuleFnDesc`/`FunctionEntry` 根字段）、
  §4.2（01/12 接口行）、§4.2.1（待确认）、§4.2.2（`FunctionRoot`/旧名映射）、§5.1/§5.2（根注册
  构建错误/非 UB）、§8.1（R22）。
- **章节说明**：本文件没有独立的 `§4.6`；请求中的接口/映射内容对应本文件的 §4.2（跨模块接口）、
  §4.2.1（待确认）、§4.2.2（canonical 术语/Crt 映射），均已更新。

### 9.2 B2/B3：canonical 名称（02 侧只引用，不复制实现）

- **B2**：`rtti::type_match(handler_type_ea, ct_ea, ti)` 的第一参是 **HandlerType\***（06 负责保存
  `handler_type_ea`；不得传 `handler.pType`）；`td_equal` 只用于 `type_info::operator==`/异常规格。
  02 不定义/实现 catch 匹配；仅在 §2.2.5 登记 `___TypeMatch`（0x4EFC8A）等 RTTI 函数入口/ABI/routing，
  引用 canonical 名 `rtti::type_match`，不使用 `handler.pType`。
- **B3**：异常搜索的 **canonical 公共名是 07 的 `guest_dispatch_search(view)`**；`search(view)` 只是
  07 内部别名/简写，不是公共名。02 不定义/转发搜索 API（02 本身不调用搜索）；§2.2.5 只用 canonical
  名 `guest_dispatch_search(view)` 说明 07 的公共接口。
- **不双实现**：`___TypeMatch` 由 08 helper 为 canonical、11 R(08)；02 只保留函数入口/ABI/表项与
  `CrtEntryView` 映射，不生成 guest 版函数体、不另造匹配/搜索实现。

### 9.3 保留与仍待确认

- 保留：A4（固定基址/不重定位）、A5（03 `AbiFacts` + 05 `FramePlan`/`frame_unknown`）、A7（ABI 术语/
  guest/T varargs `g32 arg_area`+可选 `u32 slot_count`；host-owned varargs 例外见 §9.4）、A11（02 函数表 +
  合成值分配）、
  A15（02 EH 窗口发现/归属、06 消费语义计划）、A27（EncodePointer 数据/函数边界）、A29（`ModuleScope`）、
  A31（CrtAbi/CrtCallRequirement/CrtEntry/CrtManifest 映射）、L2（runtime/callback canonical ABI 条目）、
  A24（host-owned `wsprintfA` varargs 68 点/T1）、**A35**（`_sprintf_s`/`_printf` T；guest varargs 622；
  wsprintfA 68 host 单列）、A33（T4 例外审批/默认空 manifest）、**review-2**
  （`this_unused`/`accepted_abi_ids`/`AbiCompat`；共享 return-0 一个 entry/值，§9.5）、**identity boundary**
  （EA/函数名不是 ABI 来源；§2.4.10/§9.6）、**IAT 直接展开/按需物化**（§9.7）。
- 仍待确认：01 实现层按本 `ModuleFnDesc` 字段构造并调用（01 文档同步）；04/01 的保留值域窗口接口
  最终名称；03 `AbiFacts` 最终字段；06 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan` EA 关联；
  10/11 的 ABI/varargs/Crt 映射最终字段；07 trap/fault 最终签名；08/11 RTTI T/R 与折叠 helper 根清单；
  **25 个 vtable 槽的 expected AbiId/签名与不兼容槽清单（vtable/10 证据 + 12 报告；§9.5）**；
  12 对 `ModuleFnDesc`/表/`CrtManifest`/host RTTI 的校验与 pin。以上不改变 P6 的唯一根路径/字段冻结。

### 9.4 A33 T4 例外审批与 A7/A24/A35 varargs（2026-12-17 更新）

- **A33 T4 政策**：T4 不再是默认/兜底；**只有 `T4ApprovalManifest`（默认空）中按 `site_ea`/`function_ea`/
  owner/reason/evidence/`abi_id` 批准的站点**才可生成/使用 T4。T1/T2/T3 运行时 tag/ABI 不兼容 → **T3
  typed trampoline 校验；不匹配 trap/abort（T5）**；ABI 未知 → T5/trap；**禁止 T2/T3 自动降级 T4**。
  03 只对批准站点生成 T4；12 构建期拒绝未批准 T4；`T4Approval`/`T4ApprovalManifest` 类型见 §4.1。
  vtable/COM/函数表/局部/全局回调等候选：期望 ABI 已知 → T2/T3，不一致/未知 → T5/trap；示例
  `sub_4B5A30` 的 `0x4B5A51` 按候选 vtable/T3（不默认 T4）。
- **A7/A24 host-owned varargs 例外**：`wsprintfA` 等 10/11 自己实现的 host 入口可直接是 host C++ `...`；
  调用点把 guest 4 字节栈槽作为 host `u32` vararg（64-bit/double 两槽），shim 用 host `va_list` 读
  `u32` 槽后按格式重建（`FormatService`）；**不走 guest `arg_area`/guest `va_list`**，不生成 per-arity
  wrapper。`wsprintfA` 可见点 **68（61 direct + 7 IAT）**、**每点固定 vararg 槽数 0–7（固定前缀 2）**、均静态 T1；IAT/合成
  `guest_fn32` 按 `IatSlotPlan` 按需物化。函数表用 `FnKind::HostVarargs`/`HostVarargsEntry`，**不套固定 `InvokerFn`**，不能
  作为 T4/frame 目标（非静态目标 → T5/trap）。
- **A35（D14）**：`_sprintf_s`（365）/`_printf`（5）**保持 T**：guest varargs、`g32 arg_area`、guest
  `va_list`；不走 R/F、F 不用、不调用 `FormatService`；`wsprintfA` 68 点仍 host-varargs S（10）；
  `_vsprintf_s` 等显式 guest `va_list` 仍 T；guest varargs 调用点 **622**（252+365+5），wsprintfA 68
  host 单列、不合并。
- **guest/T varargs 不变**：6 个 guest 自定义 varargs、T 的 CRT 变参仍 `g32 arg_area`/guest `va_list`；
  `_sprintf_s`/`_printf` **A35 已裁决 T**：guest `arg_area`/guest `va_list`，不调用 `FormatService`；
  `_vsprintf_s` 等 `va_list` 参数仍 guest `g32`（T）；host-varargs 仅 `wsprintfA` 等 host-owned 入口。`VarArgSpan` 删除；`12` 生成头区分 guest-varargs 与 host-varargs。
- **更新落点**：§2.4.6/§2.6.1/§2.6.2/§2.6.3、§3.1/§3.2/§3.3/§3.4/§3.5/§3.7、§4.1（`T4Approval`/
  `HostVarargsEntry`/`HostVarargs`）、§4.2/§4.2.1/§4.2.2、§5.1/§5.2、§6.1、§8.1（R23/R24）、§9。
- **仍待确认**：`T4ApprovalManifest` 的批准/维护流程与 owner；`HostVarargs` 各入口的 arity 上限/原型
  由 10/11 最终确认；`_sprintf_s`/`_printf` **A35 T 已定**（无 R/F）；`wsprintfA` 68 点/IAT 7 点为当前报告
  口径；`T4Approval` 站点由 03 生成、12 校验的最终 manifest 形状。

### 9.5 review-2：共享 return-0 / ABI 兼容关系（2026-12-17）

- **冻结字段**：`GuestAbi.this_unused`；`FunctionEntry`/`FnTableEntry` 的 `abi_id` + `this_unused` +
  `accepted_abi_ids` + `compat`（`AbiCompatClass`：`Exact`/`ThisUnused`/`UnusedInputs`；每条含 expected
  AbiId/HostTypeId/compat_host_fn）。`this_unused` **不是** `AbiId` 后缀/第二 AbiId，也不复制 25 个入口。
- **兼容关系**：`Compat(expected, target)` 按返回形状、target 实际必需输入覆盖、this 规则、sret/varargs
  约束；cleanup/`ret imm` 不参与 host-call 兼容。expected 额外输入可被忽略；不匹配 → report/abort，
  T3/trap，不默认 T4（§2.6.4）。
- **`sub_4D3DA0`**：25 个 vtable 槽共享 `xor eax,eax; retn`；目标一个 `FunctionEntry`/一个
  `guest_fn32`，`this_unused=true`、返回 I32、required inputs 空；25 个槽的 expected ABI 逐槽计算，
  兼容者进入 `accepted_abi_ids`，不兼容者列 `abi_compat_conflict` 并构建报告/abort；适配入口按
  `HostTypeId` 生成/复用，不是 25 个表项。
- **接口**：`lookup_fn32` 的 `FunctionEntry`/`FnTableEntry` 暴露上述字段；03 T3 typed trampoline
  只按 `accepted_abi_ids`/`AbiCompat` 生成/选 `compat_host_fn`（不按 `abi_id` 相等）；10 提供 vtable/COM/
  callback 的 expected AbiId；12 校验集合/冲突/唯一 entry 与 25 槽报告；03/10/12 文件由其同步。
- **仍待确认**：25 个 vtable 槽的具体 expected `AbiId`/签名清单及不兼容槽的最终清单（需 vtable/10
  证据与 12 报告）；`compat_host_fn` 的生成 API/命名归 03；`sub_4D3DA0` 之外共享 stub（如其他
  return-constant/空输入目标）是否按同规则扩展需实测清点。

### 9.6 生成器身份边界（review-2 补充，2026-12-17）

- **EA/函数名不是 ABI 来源**：`AbiFacts`/通用分析（body 读寄存器/栈、调用点 liveness、返回消费、栈差、
  vararg/this liveness）产生 `GuestAbi`/`this_unused`/参数/返回/vararg；`FunctionEntry`/`FnTableEntry`/
  `accepted_abi_ids`/`AbiCompat` 是分析输出数据，不是 codegen 的 per-EA 分支（§2.4.10）。
- **identity-aware 允许项**：外部 PE import/export/shim/CRT 契约（10 `ShimCatalog`/11 `CrtManifest`）、
  模块根/函数表数据、显式批准/覆盖清单（`T4Approval`/`abi_overrides`/`NormalExitSpecial`/
  `HelperAnnotation` 等，必须带 reason/evidence/fixture/owner）、诊断/日志 site EA；其余生成器不得按
  函数名/EA 选择 ABI/arity/行为，也不得硬编码 `sub_*`/`__*` 分支。
- **`sub_4D3DA0`**：只作 unused-this/共享 return-0 的样例/夹具；支持规则必须是通用 `this_unused`/
  `accepted_abi_ids`/`AbiCompat`（§2.6.4），不是 `ea==0x4D3DA0` 例外；25 个 vtable 槽仍同一
  FunctionEntry 的兼容集合，不伪造入口。
- **12 检查**：`identity_branch_forbidden`/报告；列出 identity-aware 记录及证据（§2.4.10/§6.1）。
- **per-EA 残留判断**：本文件没有 per-EA codegen/ABI 分支；出现的 `sub_*`/API 名均为**回归夹具/样例、
  外部契约、显式 override/T4 数据或诊断锚**。人工分析可决定支持形态，但落点是通用规则/数据记录。

### 9.7 IAT 直接展开（2026-12-17）

- **T1 直接 host 调用**：`call [IAT]` 与 `mov reg,[IAT]; call reg`（reg 唯一来源 IAT、只作 call target）
  由 03 直接生成真实 host 调用；**不生成 `lookup_fn32`/IAT load/invoker**（§2.6.1 T1）。
- **按需物化**：新增 `IatSlotPlan`（`IatUseClass`: `CallOnlyFolded`/`DataRead`/`AddressTaken`/
  `UnknownIndirect`/`IatWrite`/`Mixed`；`materialize_value`/`materialize_entry`/`folded_call_sites`）。只有
  guest 数据读、取址、真正未知间接调用需要 `guest_fn32`/表项；`CallOnlyFolded` 且无数据读 → 01 不写
  合成值、02 不分配/不建表。若物化，01/02/10 取同一确定性值。
- **接口/校验**：03 输出 `IatSlotPlan`；01 按 plan 写槽；02 按 plan 分配/表；10 catalog 对齐；12
  校验 T1 无多余 `lookup`/IAT load/invoker、CallOnlyFolded 无值/表/槽、无未计划 IAT 读、01/02/10 同值；
  反例报告 `iat_direct_violation`/`iat_plan_conflict`。
- **T3/T5** 只用于无法静态证明的间接目标；**A33 T4 审批不变**；identity-aware 边界不变（IAT 名/
  导入契约属于外部契约/数据，不是 codegen per-EA 分支）。
- **更新落点**：§2.6.1、§3.4.1/§3.4.3、§4.1（`IatSlotPlan`）、§4.2/§4.2.1、§5.1/§5.2、§6.1、§8.1
  （R27）/§8.2/§8.3（E10）/§8.4、§9.7。01/03/10/12 文件由其同步；本文件只冻结 02 侧规则/数据。
