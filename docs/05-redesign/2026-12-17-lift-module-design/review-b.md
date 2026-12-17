# review-b — 07–12 跨模块接口一致性复核（独立复核报告）

> 对象：`docs/05-redesign/2026-12-17-lift-module-design/` 的 `07`–`12`（并核对 `01`–`06` 相关接口章、`decisions.md`、`summary.md`、`2026-12-17-lift-technical-plan.md`）。
> 日期：2026-12-17。**只读复核**：没有修改任何模块设计、归档、方案、代码、语料；没有构建、测试、commit、起子代理。报告末节给出 `git status` 收口。
> 引用格式：`NN §x` 指本目录模块文档；`[cost-eh §x]` 等指 `2026-12-17-lift-verification/` 报告。行号均为本次读到的文档行号。

---

## §0 摘要

- 复核结论：整体方向与 `decisions.md` 的 D1–D13 基本一致，Stage 0/完整集的基本切分也存在；**但 07–12 与 01–06 之间仍有若干“两套接口/两套模型”**，其中 5 项会直接改变实现方案或生成/运行时契约，必须在实现前裁决，不能留作“待确认”后默认按各自文档开工。
- 严重度（本报告 §1 的冲突/需归属项）：**高 6、中 22**；§2 的命名/接口小差异、§3 的 stale references 另列，不计入这两个数。
- **最需先修前 5 项**（按对本实现的阻塞程度）：
  1. **H1：显式检查模型不闭合**——07 的 FB-D1/§3.2 要求“显式检查为主”，04 的默认访存 helper **不检查**、`MemCheck` 是可选诊断，12 的 `BuildConfig.checks` 默认 **false**；同时 04/06/07 有三套 `FaultInfo`/`FaultRecord` 结构，没有转换与 owner。
  2. **H2：搜索先于展开的 frame 描述符链没有在 06 落地**——07 §3.5 要求 06 生成 `GuestFrameNode`/`GuestFrameDesc`（含 `foreign_eligible`/`call_filter`/`throw_selected`），06 §3.7 仍是“host unwinder 自然从内到外展开”，并把“定位内层 frame”写成等待 07 设计/实验；这是 SEH4 filter/translator 顺序的语义本体。
  3. **H3：catch 类型匹配谓词与 `___TypeMatch` 路由冲突**——06 §2.7/§3.2.4/§3.8 仍用 `td_name`/`td_equal`（名字比较）并写“06 做 HT 匹配”，08 §3.2 要求 06 调完整的 `type_match(ht,ct,ti)`（CT properties/HT adjectives/TI attributes）；08 主方案把 `___TypeMatch` 当 **T** 翻译，11 §3.2.2 把它列为 **R(08)**。
  4. **H4：ABI/调用/varargs/陷阱的跨模块词汇不闭合**——03/11 用的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 在 02 中不存在（02 用 `GuestAbi`/`CallSiteAbi`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`）；10 用 `AbiDesc`/`GuestCall`/`CallResult`/`HostFnRef`；`VarArgSpan`/`arg_area`/`CrtVarargsContract` 三种 varargs 形状；03/09/11 生成/调用的 `guest_trap`/`kTrap*`/`guest_terminate` 在 07 中未定义。
  5. **H5：03 没有 07 所需的 FaultSite/state thunk/PC 表合同**——07 §2.3.4/§4.1/§4.5 明确要求 03 产出 `FaultSiteDesc`、`state_thunk(site, GuestStateSnapshot*)`、host PC→guest EA 表；03 §4.1/§4.2 只有 `GInsn`/`GFunction`/`guest_trap`，没有这些类型/字段/责任。
- 第 6 项（同样优先于任何实现开工）：**H6：12 文档写作时 08/10/11 尚未产出**，现在三者已存在；12 的 header/§1.5/§2.7/§4.3/§6.3/§8.1 仍写“未产出”，且 12 的输入合同没有 08（`RttiModuleManifest`/`ExceptionPtrSiteTable`），生成物清单没有 10 的 shim catalog/headers（10 §3.2 明确要求 12 生成），也没有 11 的 `CrtManifest`/`CrtResolvedTable` 消费落点。
- 通过项（不要求修改的）集中在：D1–D12 的平台/不透传/线程/签名/验收/IAT/EFLAGS/FP/旧假设口径；06 的 Stage 0 正常帧/cleanup 保留；08 的 RTTI 数据/T/R 隔离、exception_ptr 启动不读 PTD；09 的 M1、47/3/PC/UB/`IsProcessorFeaturePresent(10)=1`；10 的 G1/G2/G4/G5/G7/G9/G13；11 的 C1–C10 与 Stage 0 清单；12 的 B1/B3/B4/B5/B7/B9/B10、W1–W17/P0 纳入、无 oracle/确定性/pin/默认 CTest 口径。详见 §6。

---

## §1 真冲突 / 需归属裁决

### 高严重度

#### H1 — 07 vs 04/12：故障检测模型与 FaultInfo/FaultRecord 不闭合（严重度：高）

- **位置**：`07 §0/§1.4 FB-D1/§3.2/§5.3`（07:17、07:77、07:218–244）；`04 §3.4/§3.5/§4.6/§4.7/§4.10`（04:435–439、04:470、04:847、04:952–958）；`12 §3.4.1`（12:293）。另见 `06 §4.5`（06:715）的 `FaultInfo`、`07 §4.1`（07:635–647）的 `FaultRecord`。
- **冲突点**：
  - 07 的 FB-D1 与 §3.2 明确“**显式检查为主**、宿主 trap 为兜底”，伪代码是 `if (!valid_guest_range(...)) { FaultRecord fr = make_access_fault(...); fault_bridge_raise(fr); }`；§2.3.4 要求“所有 guest 有效访存都经过 helper（03/04 的契约）”。
  - 04 的默认访存 helper **不检查**（`04 §3.4` 明确“默认路径不检查”；`§3.5` 说“默认路径不检查的含意”；`§4.6` 说 `MemCheck` 变体、默认路径不检查）；`04 §3.5` 把 `MemCheck` 称为“**可选**（P0 / 全量 07 选项 A / 诊断）”，`04 §4.10-6` 还在问 07“是否需要 FaultInfo 之外的字段（寄存器/指令上下文）”。
  - 12 的 `BuildConfig.checks` 默认 **false、仅验证档开启**（12:293）；若 07 的完整集依赖显式检查，则“完整集构建默认不开启检查”与 07 的语义前提不一致。
  - 结构上：04 的 `FaultInfo` 是 `{ea, site, size, access, cls, region}`（04:765–774）；07 的 `FaultRecord` 是 `{code, flags, guest_instr_ea, fault_guest_ea, number_parameters, exception_information[15], origin, site_id, host_pc, access, context_quality}`（07:635–647），另有调用方传入的 `GuestStateSnapshot`；06 §4.5 又定义了同名但字段完全不同的 `FaultInfo`（`{thread, kind, host_pc, guest_ea, access_addr, detail}`，06:715–719）。三者没有转换、没有 owner、没有“04 的 sink 类型 = 07 的哪一种”。
  - 04 §4.7 的 `FaultSink = void (*)(const FaultInfo&)`（04:854）与 07 §6.3 的 `test_inject_guest_fault(FaultRecord)`/`fault_bridge_raise(FaultRecord)` 之间没有适配层；07 §4.2 只写了“host fault 捕获 API（平台内部）”，没有把 `FaultSink`/`FaultInfo` 纳入自己的接口表。
- **建议**：裁决并写死唯一模型，二选一：①“完整集默认所有访存 helper 做显式检查”（则 04 的 `MemCheck` 应从诊断模式提升为完整集语义模式，12 的 `checks` 默认按 mode 设置，03/04 生成检查 helper；`FaultInfo` 需含 07 所需 site/access/state 或先转 `FaultRecord`）；或②“07 以宿主 trap 为主、显式检查仅作 P0/优化”（则 07 的 FB-D1、§3.2、§5.3、§8.2 P0-1/2/3 及精确 CONTEXT 承诺要整体改写）。另需指定一个 fault 数据 owner（建议 04 产出 capture/classify 的 `FaultInfo`，07 定义 `FaultRecord` 并给出 `FaultInfo→FaultRecord` 转换；06 的 Stage 0 若只要摘要，改名 `Stage0FaultSummary` 或直接用 07 的 `FaultRecord`），并在 07 §4.2/§6.3 写明 `FaultSink` 的安装/清零时机与线程安全。

#### H2 — 07 vs 06：搜索先于展开的 frame 描述符链未落地（严重度：高）

- **位置**：`07 §0`（07:16）、`FB-D2`（07:78）、`§3.5.1/§3.5.2`（07:399–461）、`§4.3-4/§4.7`（07:697、07:734）；`06 §3.7`（06:505–520）、`§4.5/§4.6`（06:712–756）。
- **冲突点**：
  - 07 的核心设计（FB-D2/§3.5）要求：故障/foreign 异常先做**搜索阶段**，由 06 生成的宿主侧 `GuestFrameNode/GuestFrameDesc`（`foreign_eligible`、`call_filter`、`throw_selected`）按内→外求 SEH4 filter/translator/`/EHa` catch-all 的 disposition，**只有选中 handler 才 throw**，再由 host unwinder 做第二阶段展开。07 §3.5.2 还给出了 `search(view)` 的伪代码和“translator 在 C++ frame 的 foreign 点被调”的顺序。
  - 06 §3.7 的接口约束是：Stage 0 → `eh::stage0::terminate_fault`；完整集 → 07 在故障点安全点调 `eh::raise_foreign(ForeignRecord)`；然后“host unwinder 自然从内层帧向外层展开；SEH4 帧按 scope 评估 filter；C++ EH 帧在 foreign 分支调 translator”。06 没有生成 `GuestFrameDesc`/`call_filter`/`throw_selected` 的接口，也没有“搜索阶段先于展开”的可调用 API。06 §3.7-4 甚至写成“若 07 的捕获层无法定位内层 guest 帧而只能在外层边界抛异常……必须明确为不支持并登记（等待 07 设计/实验）”。
  - 07 §4.3-4 / §4.7-1 已把“06 接受 descriptor 链/搜索先于展开”列为待确认，但 06 文本仍保持旧模型；这不是“可选细节”，而是 SEH4 filter `-1`、filter 副作用、`__finally` 看到的 code、translator 抛 `SE_Exception` 后内层 cleanup 顺序的语义本体（07 §5.2/§8.1 R2 也如此判断）。
  - 06 §3.3.2 中 filter 的 `>0/0/<0` 语义与 07 搜索算法一致，但实现是在 host catch/guard 内还是独立 search 里没有对齐；`call_filter` 的寄存器/参数合同（06 §3.3.2 还写 `_EH4_CallFilterFunc` 的寄存器/顺序 `[待核]`）与 07 的 `call_filter(frame_ctx, rec, ep_ea, establisher_ea)` 不是同一签名。
- **建议**：由 06 明确接受“宿主侧 frame 描述符链 + 搜索先于展开”，并新增/命名 `GuestFrameDesc`（或 07 的等价接口）的 `foreign_eligible`/`call_filter`/`throw_selected` 生成规则与 push/pop RAII 位置；06 §3.7 应删掉“等待 07 设计”并改写为对 07 §3.5 的消费合同；若 06 坚持自定义 personality/其他机制，必须在 06 与 07 同时给出等价的 `search` 接口并重写 06 §3.7/§5/§6 的验收项。P0-4 应先验这个接口。

#### H3 — 06 vs 08：类型匹配谓词与 `___TypeMatch` 路由冲突（严重度：高）

- **位置**：`06 §2.7`（06:159–165）、`§3.2.4`（06:366–396，尤其 06:376/06:390）、`§3.8`（06:524）、`§4.6`（06:739）；`08 §3.2.1/§3.2.2`（08:196–248）、`§3.3.1`（08:252–265）、`§3.4`（08:345–354）；`11 §3.2.2`（11:477–487）。
- **冲突点**：
  - 06 §2.7 写“06 只用 `td_name`/`td_equal` 做 CTA 匹配与 catch 类型匹配”，§3.2.4 的匹配伪代码是 `if td_equal(ct.pType, handler.pType) return ct`，§3.8 写“06 做 CTA 遍历/PMD 调整/**HT 匹配**/catch 对象构造”。
  - 08 §3.2.1 按 PE 字节复核出通用 `___TypeMatch` 是 `(HandlerType*, CatchableType*, ThrowInfo*)` 的三参数谓词，除名字（+8）外还检查 `CT.properties & 2 → HT.adjectives & 8`、`TI.attributes & 1/2 → HT.adjectives & 1/2`，且名字比较从 +8 起（`type_info::operator==` 才是 +9）；08 §3.2.2 明确“**06 不应把匹配简化成名字比较**”，06 的 CTA 遍历必须调 `rtti::type_match(ht_ea, ct_ea, thrown_ti_ea)`。06 现有的 `td_equal` 只等价于 `type_info::operator==` 的 +9 名字比较，不能作为通用 catch 匹配。
  - 08 §3.3.1/§4.2 把 `___TypeMatch` 放在 **T 路线**（guest 函数照常翻译），并另外提供 `rtti::type_match` 给 06；11 §3.2.2 的 route 表却把 `___TypeMatch` 列为 **R(08)**（`type_info::operator==` 才是 T）。11 与 08 对同一 guest 函数给出了 T/R 两个路线。
  - 06 §4.6 向 08 要的仍是 `td_name`/`td_equal`，没有 `type_match`；06 的“HT 匹配”与 08 定义的完整谓词 owner 重叠。
- **建议**：06 改为消费 `rtti::type_match(ht,ct,ti)`（并保留 06 的 CTA 遍历/PMD/catch 对象构造职责）；06 §2.7/§3.2.4/§3.8/§4.6 同步更新，删除把通用匹配写成 `td_equal` 的伪代码；06 与 08 明确 `type_info::operator==`（+9 名字）与 `type_match`（+8+约束位）的分工；08/11 必须对 `___TypeMatch` 只保留一个 T/R 结论（若保留 T，11 的 route 表改 T；若改 R，08 的 T 路线、guest `___TypeMatch` 的独立翻译与 `type_match` 的等价性测试都要改）。这项在现有语料中大多数 CT/HT/TI 位为 0，但**结构位只会在未来/AGERC/基类/const 场景出现**，不能留成“名字相等就行”。

#### H4 — 02 / 03 / 10 / 11：ABI、调用计划、varargs、陷阱 API 词汇不闭合（严重度：高）

- **位置**：`03 §3.8`（03:396–430）、`03 §4.1/§4.2/§4.4`（03:515–603）；`02 §3.1/§3.2/§3.3/§4.1/§4.2`（02:686–838、02:1039–1330）；`10 §3.4/§4.2/§4.4`（10:401–452、10:1054–1113）；`11 §3.1/§3.11/§4.1/§4.9`（11:375–416、11:851–895、11:900–1022、11:1171–1200）；`07 §4.1/§4.2`（07:609–690）；`03 §4.2/§5.2`（03:557–573、03:630–644）；`09 §3.3`（09:317）；`11 §3.1`（11:383）。
- **冲突点（按层次）**：
  1. **调用计划**：03 §3.8 把 `CallPlan { kind, callee_ea, AbiVariantId, args(ArgSource), ReturnPlan ret, may_throw, callee_pops }` 写成“02 提供；03 只消费”；03 §4.4-1 又向 02 要 `CallPlan/ArgSource/AbiVariantId` 的具体结构。11 §2.1/§4.9 也把 `CallPlan` 当 02 输入。但 02 全文没有 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId`（02 的对应物是 `GuestAbi`/`CallSiteAbi`/`HostTypeSpec`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`）。这是生成器（03）与 ABI/函数表（02）之间的主接口缺口。
  2. **ABI 描述符命名**：02 用 `GuestAbi`/`HostTypeSpec`/`AbiId`；03/11 用 `FunctionAbi`；10 用 `AbiDesc`；09 用 `AbiSig`。10 §3.4 又写“shim 的 host 签名 = 02 对 guest ABI 的 canonical host 签名”，但 02 的 canonical 结构叫 `HostFn`/`HostTypeSpec`；11 说“`CrtEntry.host_signature` 是校验/声明用，必须与 02/12 一致”。没有一张“别名/字段映射”表。
  3. **回调/调用对象**：10 §4.2 声明 `FunctionTable::invoke_guest(GuestCall&)`、`resolve_and_call(g32, CallbackSpecId, ...)`，并定义 `struct GuestCall`/`CallResult`/`HostFnRef`；02 只有 `InvokerFn = void(*)(..., const GuestCallFrame*, GuestRetBuf*)` 与 typed trampoline，没有 `GuestCall`/`CallResult`/`HostFnRef`。10 §4.2 自己也标“待 02 确认最终名”，但现在 02 已产出，应改掉。
  4. **varargs 三种形状**：02 是 `g32 arg_area` + `first_vararg_stack_off`（`va_list=g32`，HostFn 固定参数 + arg_area）；10 是 `struct VarArgSpan { g32 first_slot; uint32_t slot_count; }`（10:409/883）；11 是 `CrtVarargsContract { g32 arg_block_ea; uint32_t first_vararg; uint32_t count; }` 与 `CrtArgReader`（11:1140–1164）。三者在“是否含固定参数、first 槽相对谁、count 是否总已知、由 03 还是 02 物化”上不同。
  5. **陷阱/终止 API**：03 §4.2/§5.2 发 `lift_rt::guest_trap(kTrapAbiMiss/kTrapJumpTableMiss/kTrapBreakpoint, ea, fn)`、`guest_terminate(ThrowInfoHandle?,...)`；09 §3.3 发 `guest_trap(kTrapFpConversion,...)`、`kTrapFpMathError`；11 §3.1 用“06/07 的统一 `guest_trap`/`guest_terminate`”。07 §4.1 只定义 `fault_bridge_raise(FaultRecord)`、`terminate_guest_fault(FaultRecord,why)`、`guest_unhandled`，**没有** `guest_trap`/`kTrap*`/`guest_terminate` 的声明或枚举；10 又用 `FaultBridge::raise_guest_fault`、`GuestEh::terminate_guest_exception`、`FaultBridge::set_unhandled_filter`（10:1080–1083）；06 用 `eh::terminate`/`eh::stage0::terminate`/`terminate_fault`。至少 5 套名字/签名。
- **建议**：先冻结一张跨模块接口表（一张表放在 02 或 README，其他文档只引用）：ABI 描述符的规范名（建议 `GuestAbi`/`HostTypeSpec`/`AbiId`，`FunctionAbi`/`AbiDesc`/`AbiSig` 全部写成别名或删除）；`CallPlan` 要么由 02 正式定义（并给出与 `GuestAbi`/`CallSiteAbi` 的关系），要么 03/11 改用 02 的 `GuestAbi`/`CallSiteAbi` + `CallSite`；`GuestCall`/`CallResult`/`HostFnRef` 要么进 02，要么 10 改用 `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；varargs 只留一个 `ArgArea`/`VarArgSpan` 结构，并明确固定/变参偏移与物化 owner；07 补充 `guest_trap`/`kTrap*`/`guest_terminate` 或统一改名为 `fault_bridge_raise`/`terminate_guest_fault` 并为 03/09/11 提供别名。该项不解决，生成器无法唯一按 02 的 ABI 产出调用点，也无法唯一调用 07 的陷阱/终止。

#### H5 — 03 vs 07：FaultSiteDesc / state thunk / PC 表合同缺失（严重度：高）

- **位置**：`07 §2.3.4`（07:154–168）、`§4.1`（07:613–628）、`§4.5`（07:711–718）、`§8.2 P0-1`（07:901）；`03 §3.7`（03:372–394）、`§4.1/§4.2/§4.4`（03:515–603）、`§5.2`（03:630–644）；`04 §3.4`（04:439 的 `Site {instruction_ea, access_size}`）、`04 §4.10-3`（04:934）；`12 §3.6`（12:362–363）。
- **冲突点**：
  - 07 明确要求 03 生成每个可能 fault 的 `FaultSiteDesc`（逐指令 `guest_instr_ea`、操作类别、访问方向/大小、`state_fields` bitmask、`state_thunk_id`）、`GuestStateSnapshot`（15 个 CONTEXT 字段的 SSA 物化）、`state_thunk(site, GuestStateSnapshot*)`，以及 `host PC → guest EA/代码范围表`；P0-1 以此为去风险实验。
  - 03 没有定义 `FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC 表；03 §4.1 只有 `GInsn`（`ea`/`role`/`helper`）与 `GFunction`（`FramePlan`/`EhPlan`），§3.7 只有 `int 3 → guest_trap(kTrapBreakpoint, ea, fn)`；03 §4.4-6 只是问 07“完整集故障点 EA/寄存器恢复与 SSA 的接口（03 可提供什么映射）”，没有承诺字段/owner。
  - 04 的 `Site` 只有 `{instruction_ea, access_size}`（04:439），且 04 §4.10-3 还在问 03“`FaultInfo.site` 是否由 03 提供”；07 的 `FaultSiteDesc` 比它多 `id/op_kind/access/direction/state_fields/state_thunk_id`。
  - host PC 表 owner 也不一致：07 §4.5 把它列为“对 03 的需求”，12 §3.6 又说“由 12 的构建产物（link map 或生成范围表）+ P0 决定”；03 没有对应的生成表。
- **建议**：03 正式新增 `FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk` 的生成合同（与 04 的 `Site` 合并或明确两者关系），并在 `GFunction`/`GFunctionPlan` 中给出 site id→EA/字段位图/生成的 thunk 入口；host PC→guest EA 的范围表明确由 03 的生成物提供（07 消费、12 只做 link/验证接入），或由 12 明确接管并在 03/07 同步改掉“向 03 要表”的措辞。P0-1 的输入/输出/失败处理应与这个合同一一对应；否则 07 的“精确 15 字段”在 03 侧无实现入口，07 §5.1 的生成期 abort 条件也无从检查。

#### H6 — 12 vs 08/10/11：stale 占位与缺失的构建输入/输出合同（严重度：高）

- **位置**：`12` header（12:6）、`§1.5`（12:70–76）、`§2.7`（12:157–169）、`§3.1`（12:186）、`§4.3`（12:556–559）、`§4.4-8`（12:571）、`§6.3`（12:689）、`§8.1 U13`（12:858）。对照 `10 §3.2`（10:368–369）、`08 §4.2/§4.3`（08:636–676）、`11 §4.1/§4.9`（11:900–1022、11:1171–1200）。
- **冲突点**：
  - 12 写作时 `08`/`10`/`11` 尚未产出；现在三者已存在，但 12 仍写“未产出/待其他模块确认”，并据此只给“占位需求”。这会让实现者不知道 12 是否要消费 `RttiModuleManifest`/`ExceptionPtrSiteTable`、`ShimCatalog`/`ShimDecl`/`ComInterfaceDesc`、`CrtManifest`/`CrtResolvedTable`。
  - 12 的输入合同 `§2.1` 只列 01/02/03/06/09/10/11，`§2.7` 表没有 08 行；没有 08 的 `RttiModuleManifest`/`ExceptionPtrSiteTable`/host RTTI 检查输入。
  - 10 §3.2-1 明确“`12` 生成 C++ 头/表（`ShimDecl`、`ComInterfaceDesc`、`ComClassDesc`、`CallbackSpec` 的 catalog）”，但 12 §3.3.1 的生成物清单只有 `guest_decls.h`/`guest_funcs_*.cpp`/`guest_tables.cpp`/`lift_pin.h`/清单，没有 shim catalog/headers/wrapper 生成步骤；12 也没有把 10 的 `ShimDecl`/`ComInterfaceDesc` 列为输入。
  - 11 的 `CrtManifest`/`CrtEntry`/`CrtResolvedTable`/`CrtCallRequirement` 在 12 中没有消费落点（12:186 仍是“11 CRT route（待模块产出）”，§2.7 的 11 行是“未产出”）；08 的 `RttiModuleManifest` 也没有消费落点。
  - 12 §1.5 的 08 占位仍写“是否使用 host RTTI/typeinfo”，但 08 §3.10 已明确 guest RTTI 不用 host RTTI（建议关闭 + 符号检查）；这是占位与现行 08 的冲突。
- **建议**：12 立即去掉“08/10/11 未产出”的措辞，改成“已有 08/10/11 的接口按 §x 接入”，并在 `§2.1/§2.7` 增加 08 行；增加生成物/构建输入：
  - 10：`ShimDecl`/`ComInterfaceDesc`/`ComClassDesc`/`CallbackSpec` → 生成的 shim catalog/headers/wrapper；明确 12 负责生成、10 负责声明与实现；
  - 11：`CrtManifest`/`CrtResolvedTable`/`CrtRoute`/替换库符号 → 生成/链接/编译选项的消费；
  - 08：`RttiModuleManifest`/`ExceptionPtrSiteTable` → host RTTI 关闭/符号检查、启动对象模型 harness、探针/路由；
  - 12 §1.5 的 host RTTI“若 08 需要则开”改为“按 08 要求关闭并做符号检查；开启仅作为显式例外并登记”。
  这是 12 从“占位设计”转为可执行构建设计的关键，未做之前 12 的 T0/T2/T5 无法覆盖 08/10/11。

### 中严重度（需归属/统一，但不必推翻整体方向）

| 编号 | 模块/位置 | 冲突或缺口 | 建议 | 严重度 |
|---|---|---|---|---|
| M1 | 06 `§3.9/§4.1/§4.6`（06:530–539、06:596、06:740） vs 11 `§3.1/§3.10.2`（11:375–385、11:812–833） | 06 的 `CrtRoute {Translate,Replace,Abort}` 三值与 11 的 T/R/F/S/Abort 五值不一致；06 §3.9 仍写 `eh_runtime` 实现“待 11”，11 已定 `__CxxThrowException` R(06)、EH 运行时 owner 06/07/08 | 06 采用五值或明确投影（Replace→R/F/S）；11 的五值映射表由 06 确认；06 关闭 `eh_runtime` owner | 中高 |
| M2 | 06 `§3.3.2`（06:433）、`§3.4.2-7`（06:480） vs 07 `§3.5.6`（07:495–501） | 06 说 T 路线 SEH4 帧不再调 `0x4F1290` 的 `___DestructExceptionObject` 钩子、由 host 生命周期唯一承担；07 说 C++ 异常穿过 SEH4 时 `___DestructExceptionObject`/`__finally` 的 guest 清理由 06 的译后 SEH4 代码执行 | 拆分“`__finally` 的正常 guest 清理（06 翻译）”与“异常对象析构钩子（host 生命周期唯一 owner）”；07 §3.5.6 改写为与 06 §3.3.2/§3.4.2 一致 | 中高 |
| M3 | 06 `§3.4.2-5`（06:478）、`§4.4`（06:696–710） vs 08 `§3.7-4`（08:438）、`§3.5.2`（08:391–396） | 06 要 `__ExceptionPtr` 与 host 状态共用唯一 owner/refcount（`on_exception_copy/release`）；08 说 `__ExceptionPtr` 是用 `CT.copyFunction` 独立复制的 guest 对象，与 06 的 thrown-object/`ExceptionState` 不是同一对象，06 不得替它释放 | 明确 `__ExceptionPtr` 独立复制/guest dtor；06 的 hooks 仅服务 `current_exception` G/H 或新增的 host exception_ptr 引用，不改变启动 Keep 对象模型；06/08/11 同步 | 中 |
| M4 | 06 `§3.3.3`（06:441）、07 `§2.3.3/§4.6`（07:151、07:724）、09 `§4.2`（09:696）、11 `§3.2.2/§3.7`（11:481、11:696） | `__XcptFilter` 的最终实现/逐码 disposition 归属在 06（“只调用提供者”）、07（“实现与 disposition 归 07/11”）、09（“实现/disposition 07/11”）、11（“T(full)，owner 11/06/07”）之间循环 | 指定唯一 owner（建议 11 作为 CRT T 函数体，07 提供 ER/CONTEXT/谓词，09 提供 `FpExceptionMap` 码表/类别），其余模块只消费；逐码 disposition 的 P0 结论由该 owner 落地 | 中高 |
| M5 | 10 `G11/§3.4/§4.4-10`（10:32、10:444–450、10:1148） vs 11 `§3.5/§4.8/§6.3`（11:673、11:1165–1169、11:1383） | 10 说格式化引擎与 `_sprintf_s` 共用、接口归 11，只有一份解析（`FormatService`）；11 说 `crt_format` 是可选实现复用，10 即使不共享也仍是 S（可用旧 `kernel32_string` 的 formatter）。`wsprintfA` 输出上限：10 说 Win32 文档 **1024 字符**，11 说“无 size 上限/旧 4096 护栏”（11 §3.5 又说旧 4096 是 shim 实现约束）；11 把 `%n` 不支持归为“10 的合同”，但 10 没写 `%n` 政策 | 统一为一份 `FormatService`（建议归 11，10 强制调用），或明确 10 可自带 formatter 但把 `wsprintfA`/`_sprintf_s` 的格式差异测试固定；明确 `wsprintfA` 的 **1024 字符文档上限** vs “无 size 参数”、旧 4096 护栏仅是旧实现；10 补 `%n` 合同；`VarArgSpan`/`CrtArgReader` 统一 | 中高 |
| M6 | 11 `§4.5/§5.3.5/§6.2`（11:1065、11:1346、11:1370） vs 10 `§8.1 U2`（10:1434）、01 `L8`（01:29）、05 `U4`（05:957–963） | 11 要求 4 个 `Fls*` 导出必须存在、真实实现 FLS/`_freefls`；10/01 把 FLS 导出面留作 profile 选项（XP absent→TLS fallback，PTD 释放差异），05 选 A（导出）但仍列 U4 | 由 01/10/用户先裁决 FLS 导出面；若选“导出+真实 FLS”（目标正常路径），11 的要求成立，10 U2 的 XP 回退选项要删或标为偏差；若选不导出，11 的“必须”与 PTD 差异要改写 | 中高 |
| M7 | 05 `§3.6-6`（05:289） vs 10 `§3.4/§5.3`（10:436–438、10:1212）、06 `§3.10`（06:544）、07 `§3.9`（07:597–603） | 05 写“shim 帧应 `noexcept` 或转换/终止”；10/06/07 写完整集同线程 guest 异常可穿过 shim 帧，能传播 guest 异常的 shim 帧不得 `noexcept`、不得 `catch(...)` | 05 限定为“**不位于 guest 异常传播路径**的 shim 帧可 noexcept”；同线程回调/可传播路径的 shim 帧必须可展开；统一 10 的 `ShimBoundary` 规则 | 中 |
| M8 | 04 `§3.4/§4.6`（04:396–405、04:844） vs 03 `§3.6/§4.2`（03:360、03:561）、11 `§3.3.2/§4.9`（11:583、11:1178） | 04 的 bulk 接口是 `mem::copy`（不允许重叠）/`mem::move`（允许重叠）/`fill`；03/11 用 `mem_copy`/`mem_set`，且 11 让 `_memcpy`/`_memmove`/`_memset` 都用 `mem_copy` 并声明重叠按 memmove 处理——若按 04 的 `copy` 语义，`_memmove` 重叠行为错 | 统一 helper 名；`_memmove` 必须调 04 的 `move`（或 04 提供 memmove 语义）；`_memcpy` 的重叠按目标语义单独定；03/04/11 同一表 | 中高 |
| M9 | 08 `§3.5.1`（08:389） vs 10 `§3.11(a)`/`§5.3`（10:159、10:661、10:1249） | 08 的 `__ExceptionPtr` 用 `EncodePointer(ThrowInfo)` 编码的是 **数据地址**；10 的说明里有“02 表把解码后的 `guest_fn32` 解析回 host 可调用”、`DecodePointer` 后接 02 表，容易被实现成把解码值一律当函数指针 | 写明 EncodePointer/DecodePointer 是 32 位不透明值：可为数据（ThrowInfo）或函数（GetProcAddress），只有函数值才进 02 表；`__ExceptionPtr` 的 Decode 结果是 guest 数据地址，不得被 02 解析为函数 | 中 |
| M10 | 04 `§4.5`（04:812–831） vs 10 `§3.5`（10:456–461、10:1062） | 04 的 `HandleKind` 包含 `Module`（04:813）；10 写“模块句柄不登记为 handle（01 模块表）”；10 还需要 `Find/Window/Menu/RegistryKey`（04 没有，只能 `Other` 二层），且 04 的 `HandleTable` 只有 `get`、没有 10 需要的 `acquire/release` | 删除/说明 04 的 `Module` kind 或明确它只给 01 用；04 扩展 `HandleKind` 或正式接受 10 的二层 `ObjectKind`；04 增加 `acquire/release`（或 10 用引用/延迟销毁侧表并登记）；对齐 `add/close/get` 语义 | 中 |
| M11 | 12 `§5.3`（12:607–620） vs 01 `§5.2`（01:752–770）、07 `§1.4 FB-D7/§6.2`（07:83、07:812） | 12 为启动/pin/配置失败定了 **exit 2**；01 只说“fatal abort”（没有码）；07 的统一终止合同只有 0/3/4 和 guest `TerminateProcess` 映射；12 自己也写“具体分类由 01/04/07 定” | 由 01/07（+10）确认并写进各自的合同：pin/启动/配置失败=2；主模块/guest DLL 的 fatal/guest 可见失败按 01/10 分层；07 的 FB-D7 补 2 的归属；01 的“fatal abort”映射到 2/4 | 中 |
| M12 | 12 `§2.3`（12:109）、`§4.3/§8.1`（12:549、12:564） vs `decisions D13`、01 `§4.3`（01:710–719）、11 `§2.6/§5.1`（11:367、11:1209） | 12 把“全部导出（AGE 1、AGERC 21）”无条件列为根，并要求 strict 下不得 `TrapOnly`；但 D13 说 AGERC 延后独立研究，12 又把 AGERC 生成范围列为待确认，01 说 AGERC 可由 03 翻译或 10/11 按 EA 替换，11 要求 AGERC 有独立 manifest 否则拒绝 | 12 的根集合按 `ModuleScope` 参数化：AGERC 若在本次生成范围才作为根，若 shim-only 则导出由 10/01 回答、不生成 03 body；01/11/12 共用一个显式的 AGERC 范围开关与“无 manifest 拒绝”规则；D13 的延后不能通过默认 stub 实现 | 中 |
| M13 | 06 `§2.9`（06:208）、`§5.3.4`（06:1334） vs 11 `§3.2.3`（11:515–516）、09 `§2.2/§3.8`（09:137–144、09:350） | 06 的 Stage 0 表说 `__except1/2` 保留为普通 FP 代码、失败 terminate；11 的 route 是 M1 **R(09)**（数学入口替换后不可达）、M2 才 T；09 M1 也认为数学错误 helper 不可达。`___set_fpsr_sse2` 同样存在“06 保留帧/11 R(09) M1”的分歧 | 明确 M1 的 `__except1/2`/`__raise_exc_ex`/`___set_fpsr_sse2` 是 R(09) 不可达（不是 T），06 只保留“非 filter”的识别与 Stage 0 到达即终止；M2 才切 T；06 的“保留为普通 FP 代码”改成“保留识别/不得误删为 filter，但 route 由 11/09 定” | 中 |
| M14 | 06 `§3.6`（06:499） vs 12 `B8/§3.4.2/§3.5`（12:23、12:305、12:355） | 06 写 `-fno-exceptions` 会截断/禁止展开、禁用/标注为边界；12 的 Stage 0 明确用 `-fno-exceptions`/MSVC 不传 `/EH*`，而 S0-6B 又可能需要“最小 host try”；12 B8 说“Stage 0 生成 TU 关闭 host C++ EH”是绝对的，§3.5 又允许 S0-6B 窄 EH 子配置 | 06 §3.6 限定为“**Full/可传播 guest 异常的生成函数**不得 `-fno-exceptions`；Stage 0 生成 TU 按 12 B8 关闭”；12 B8 加“除显式 S0-6B 的单函数/TU 子配置”；12 的 T-EH 探针区分普通 Stage 0 与 S0-6B | 中 |
| M15 | 01 `§3.6/§4.1`（01:565、01:642） vs 05 `§4.5-12`（05:763）；01 `§4.1`（01:648） vs 08 `§4.5`（08:690）；01 `§2.8`（01:230、01:646） vs 09 `§3.8`（09:423）、10 `§4.3`（10:1103） | ① 01 仍要求 05 提供“主 guest 线程/TEB/**FS/GS**/栈”，05 §4.5-12 明确“本模块主方案**不提供 guest FS/GS 基址**”，并要求 03/06 丢弃 `fs:0`；② 01 §4.1 写 08“无直接接口”，08 §4.5 却要 01 的 `StartupTableManifest`/`has_init_bad_alloc_exception`/模块基址与 `.reloc`；③ 01 说 01 给出 `processor_features` 固定答案表，09 说“09 的 `CpuFeature` 是唯一来源，01/10 只转发”，10 说值由 09 定、10 实现 | ① 01/05 统一：若 05 不提供 guest FS/GS，则 01 的启动包装/API 不得要求它，`fs:0` 全部由 03/06 丢弃；若要保留 guest FS/GS，05 需补设计；② 01 在 §4.1 增加 08 接口行（manifest 标记、模块/重定位/基址）；③ 指定 `CpuFeature` 表和 `IsProcessorFeaturePresent` 值的唯一数据 owner（建议 09 定值，01 只固化只读表，10 只返回），删除“唯一来源”与“01 给出固定表”的重复措辞 | 中（①/② 中高，③ 中低） |
| M16 | 11 `§3.11/§4.1/§4.9`（11:851–895、11:900–1022、11:1171–1200） vs 02 `§3.1/§3.2/§4.2`（02:686–838、02:1292–1330） vs 03 `§4.3/§4.4`（03:575–603） | 11 的 `CrtAbi`（St0ToSt0/St0ToI32/St0ToI64/VaListPtr/VarargsGuest/I64Ret）、`CrtCallRequirement`、`CrtEntry`、`CrtManifest`、`CrtCallOverride` 在 02/03 没有对应类型或消费接口；11 §4.9-2 直接问“`CrtCallRequirement` 如何与 `CallPlan` 合并”，而 02 没有 `CallPlan`；03 也没有 `CrtManifest`/`CrtEntry` 的消费合同 | 02 给 `CrtAbi`/`CrtCallRequirement` 一个正式映射（扩展 `GuestAbi`/`CallSiteAbi` 或定义 `CrtCallRequirement` 与 `CallPlan` 的字段关系）；03 明确消费 `CrtManifest` 的生成形状；11 的 `host_symbol`/`host_signature`/`address_taken_ok` 与 02 函数表对齐 | 中 |
| M17 | 11 `§3.2.3`（11:512、11:456）、`§4.7`（11:1134） vs 09 `§1.3/§2.5/§3.2/§5.5`（09:64–65、09:204–224、09:292–300、09:798–800） | `__ftol2_sse_excpt`：09 记录 `0x4E82DC` 有 `fnstcw`/掩码/分派体；11 的 route 表写“0x4E82DC（仅标签），无直接 call，R/不可达”。`_strgtold12_l`：11 说返回 guest `long double`、T 路径需 09 处理 80-bit、R 用 `strtod`；09 的 M1 说 guest `long double`=8 字节 double、不实现 80-bit，且未把该入口列入 `MathEntry` | 09/11 核对 `0x4E82DC` 是函数体还是仅标签，给出同一识别/route；`_strgtold12_l` 是否属于 80-bit、由 09 的哪个入口处理、正常路径可达性写清；若 09 的 M1 模型可直接覆盖，11 删“需 80-bit”的待核 | 中低 |
| M18 | 08 `§8.4`（08:944–961）、06 `§8.1`（06:900–915）、07 `§8.3`（07:909–921）、10 `§8.4 W12`（10:1516）、12 `§8.4 T6/T8`（12:905–907） | 8 的默认 8–19 包含 08-4“SEH4 AV filter 协调（06/07）、异常对象/exception_ptr 启动/退出”与 08-5“启动/退出对象模型”等，08 §8.4 却声明“不含 06 的 EH/SEH4（50–90）、07 的 fault/translator（40–71）”，而 06 A1 明确含 `exception_ptr`/PTD 同步、07 的 40–71 也含 exception_ptr/catch 匹配/SEH4 接口；10 W12 含“已知路径编排接口”，12 T8 含“已知路径 runner/记录模板”，二者可能重复；12 T6 的探针 harness 与各模块自测（08-2/08-7、09 F4、11 W11-7）边界未声明 | 在 08 §8.4 显式扣除：与 06/07 的 `exception_ptr`/SEH4/异常对象接口只做集成验证，不重复实现（或从 06/07 预算中扣除对应）；10 W12 与 12 T8 指定“接口 vs runner”归属（10 只给 shim 侧接口，12 做 runner/记录）；12 T6 与各模块探针内容指定“12 出 harness/注册、模块出判据/向量”的边界；01/02 §8.4 补一句“不与其它模块相加”的显式声明 | 中低 |
| M19 | 08 `§4.5/§4.6`（08:690–713）、02 `§4.2/§4.2.1`（02:1292–1330）、03 `§4.3`（03:575–590） | 08 要求 02 把 RTTI 运行时/辅助函数作为入口、折叠 RTTI 函数内辅助函数补根、确认 RTTI 数据/TypeDescriptor/ThrowInfo 指针不是函数入口、vtable 扫描不依赖 RTTI 类型；02 §4.2 的 08 行只写“TypeDescriptor/type matching（非 ABI）| 无（ABI 不依赖 RTTI）”和“RTTI 类型是否影响 vtable 扫描”；03 的 08 行也仅写“替换或翻译接口、正常调用/数据引用”，没有明确“不发射宿主 `typeid`/`dynamic_cast`、RTTI/exception_ptr 全函数翻译、`push imm` 类型实参解析” | 02 在 §4.2/§4.2.1 补 RTTI 根/数据/函数表确认；03 在 §4.3/§4.4 补“RTTI 数据不当函数入口、函数全翻译（除非 11 R）、不发射宿主 RTTI、类型实参解析由 02/03 负责”；12 的 host RTTI 检查按 H6/S2 | 中低 |
| M20 | 09 `§1.4/§2.6`（09:109–115、09:226–240） vs 11 `§3.2.3/§3.7/§4.9`（11:501–521、11:715–763、11:1183） | 09 的处理顺序写“11 消费 `MathEntry` 产出每函数 `CrtRoute`，09 据此补全 `FpRoute`”；11 的 §3.2.3 是一张平行的数学 route 表（“09 决策的接口清单，不是 09 的语义设计；09 未定 M1/M2 时 11 按 M1 默认”），§3.7/§4.9 只向 09 要 route/语义/helper 签名，没有明确消费 `MathEntry` 的字段；两份表（09 `MathEntry` vs 11 的 D 表）存在成为两个真源的风险 | 11 明确以 09 `MathEntry` 为数学/转换/fenv 的输入（或声明 11 的 route 表为最终、09 的 `MathEntry` 只作推荐并给出映射），并在 11 §3.7/§4.7 写 `MathEntry.recommended_route`/`impl`/`errno_policy` 如何变成 `CrtEntry`；09 的 `FpRoute` 与 11 的五值映射同步 | 中低 |
| M21 | 10 `§3.7/§4.2/§4.4-5`（10:525–536、10:1071、10:1128–1132） vs 05 `§3.7.2/§3.7.4/§4.3`（05:307–317、05:344–353、05:706–718） | 10 说 `CreateThread` 由 10 校验参数/解析 StartAddress、调 05、返回线程句柄；05 §3.7.2 说 05 分配 `ThreadControl`（04/10 handle table）并返回；10 §4.4-5 仍在问“谁建句柄/失败回滚”。消息等待方面，10 §3.11(b) 说 `WaitMessage/MsgWaitForMultipleObjects` 与同步等待集成，05 §3.7.4 只定义线程/同步对象句柄等待，没有消息队列唤醒接口 | 明确 `CreateThread` 的 handle 创建/失败回滚 owner（建议 10 负责 API/句柄，05 负责 ThreadControl/ctx，二者在创建前约定回滚顺序）；在 05 加 `wait_for_message/线程端口` 与 10 `MessagePort` 的接口（谁实现唤醒、谁持有队列） | 中 |
| M22 | 06 `§3.4.1`（06:470）、`§4.3/§4.6`（06:668–692、06:731–756） vs 07 `§3.5.5`（07:487–490）、08 `§3.6`、11 `§3.2.2`（11:489） | 06 §3.4.1 提到 `raise_cxx_from_record` 的接口语义（§4.6），但 §4.3 的 `eh::` API 与 §4.6 的表都没有该函数；07 的 `RaiseException(0xE06D7363)` 分支、08 的 G/H 重抛、11 的 `_RethrowException` 都依赖“按 guest record 重抛” | 06 在 §4.3 定义 `raise_cxx_from_record(g32 record_ea, ...)`（或明确默认 N 下不存在、07 遇到即 gate），并给 07/08/11 的调用/返回值/所有权；若不做 `current_exception` G/H，则明确该入口不提供，避免 07 的“若提供”悬空 | 中低 |

---

## §2 命名 / 接口小差异（不单独要求改设计，但应在实现前统一）

| # | 差异 | 位置 | 建议 |
|---|---|---|---|
| N1 | ABI 描述符：02 `GuestAbi`/`HostTypeSpec`/`AbiId`；03/11 `FunctionAbi`；10 `AbiDesc`；09 `AbiSig` | 02:1050–1110、1275；03:541；11:405；10:145/242；09:571 | 以 02 的 `GuestAbi`+`HostTypeSpec` 为准，其余写别名或全部替换 |
| N2 | 调用类型：02 `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；10 `GuestCall`/`CallResult`/`HostFnRef`；`FunctionTable::invoke_guest` vs `InvokerFn` | 02:763–837；10:940–946、1055 | 统一为 `GuestCallFrame` 或新增 10 的 `GuestCall` 并给出构造映射；删除重复的 `FunctionTable::invoke_guest` 名字 |
| N3 | varargs：02 `g32 arg_area`/`first_vararg_stack_off`；10 `VarArgSpan`；11 `CrtVarargsContract`/`CrtArgReader` | 02:811–837；10:409/883；11:1140–1164 | 一个结构，标明“固定参数是否在内、first 相对谁、count 是否总已知、物化 owner” |
| N4 | fault 结构：04 `FaultInfo{ea,site,size,access,cls,region}`；06 `FaultInfo{thread,kind,host_pc,guest_ea,access_addr,detail}`；07 `FaultRecord`、`GuestExceptionView`、`FaultSiteDesc`、`HostTrapRecord`；04 `Site` | 04:765–774；06:715–729；07:613–677；04:439 | 04/06/07 各自改名或统一转换；`FaultRecord`/`GuestExceptionView`/`HostTrapRecord` 与 06 的 `ForeignRecord` 需映射（见 H1/H5） |
| N5 | `ForeignRecord`（06 §3.7/§4.5、08 §3.8） vs `GuestExceptionView`（07 §4.1） | 06:518/720；08:448；07:651–658 | 选一个名字；07 的 view 与 06 的 record 字段/所有权写清 |
| N6 | 每线程异常状态：06/05 `EhThreadState`、07/05 `ThreadExceptionState`、05 `exception_slot` | 05:448/456、06:698、07:535–554 | 明确 `EhThreadState` 是 `ThreadExceptionState` 的 06 投影还是两个独立对象，初始/清理由谁做 |
| N7 | WinMM runner：05 `WinmmCallbackRunner::invoke(fire)`；10 `ThreadManager::invoke_winmm_callback(GuestCall&, const WinmmFire&)`；05 `run_on_guest_stack` vs 10 `invoke_on_current_stack` | 05:359/367；10:533、1072–1073；05:720 | 统一接口名与参数（05 拥有 runner，10 调它） |
| N8 | 陷阱/终止 API：03 `guest_trap`/`guest_terminate`；07 `fault_bridge_raise`/`terminate_guest_fault`；10 `FaultBridge::raise_guest_fault`/`GuestEh::terminate_guest_exception`；06 `eh::terminate`/`stage0::terminate_fault` | 03:568；07:670/677；10:1080–1081；06:675/683–687 | 见 H4；至少给 07 加 `guest_trap`/`kTrap*` 或全部改名为 07 的名称 |
| N9 | `FpRoute {Translate,Replace,Abort}`（09:529） vs 11 的 `CrtRoute` 五值；09 的 `MathImpl` vs 11 的 T/R/F/S | 09:529–539、09:558–564；11:375–385 | 明确 `FpRoute` 是 09 内部建议，11 的最终 route 是五值；F/R 映射写死 |
| N10 | `eh_mode = none|full`（03:511） vs `eh_mode = stage0|full`（12:345/12:604 附近） | 03:511；12:345 | 选一个值域，12 的 manifest schema 为准 |
| N11 | `FaultPolicy`（07 FB-D5/§3.8） vs `Mode`（12 B3）；07 的 `origin` 值 `ExplicitCheck/ExplicitLowering/HostTrap/GuestRaise/GuestBreakpoint/FpRaise` vs 12 的 `origin` 示例 `guest-trap/guest-throw/guest-fault/host-trap/host-internal/loader-pin/guest-exit` | 07:81/586；12:18/614–623 | 明确 `Mode` 与 `FaultPolicy` 的投影；`origin` 只是 07 的 `FaultOrigin`，12 另用 `exit_kind`/`category` 或统一枚举 |
| N12 | 日志字段名：07 `guest_instr_ea/fault_guest_ea/code/access`；12 `guest_ea/insn_ea/fault_code/access_addr/reason` | 07:809；12:621–625 | 12 的 §5.3 标“07 owner”，按 07 的 §6.2 字段名落表；`origin` 见 N11 |
| N13 | 09 helper 名：`lift_rt::fp_to_i32_trunc`/`fp_to_i64_trunc`/`fp_to_i32_near`/`x87_cmp`/`fp_x87_sin`；03 `x87_to_i32/i64`/`x87_sin`/`X87Cmp`；11 `crt_math::sqrt`/`crt_ftol_i32`/`crt_ftol_i64` | 09:630–690；03:565；11:1103–1123 | 以 09 §4.2 的 `lift_rt` 名单为准；11 的 `crt_math` 只是声明参考，改为调用 09 的正式名 |
| N14 | 04 bulk `mem::copy`/`move`/`fill` vs 03/11 `mem_copy`/`mem_set`/`mem_move` | 04:396–405；03:360/561；11:583/1178 | 见 M8；统一名字并区分 overlap 语义 |
| N15 | 04 `HandleKind` 含 `Module` vs 10 “模块句柄不是 handle”；10 需要 `Find/Window/Menu/RegistryKey` | 04:812–817；10:456–461 | 见 M10 |
| N16 | 08 `EncodePointer` 数据 vs 10 把它接入 02 函数表 | 08:389；10:159/661 | 见 M9 |
| N17 | 11 `_sprintf_s` T/R 的 `CrtArgs`/`VaListPtr` 与 02 的 `g32 arg_area`/`va_list=g32` | 11:457–462、1138–1164；02:489–492/811–837 | 明确 11 的 R 入口如何从 02 的 arg_area/va_list 取参；T 路径由 03 的 lowering 直接用 02 合同 |
| N18 | 01/02 的 `W0–W12`? 不适用；10 的 **W0–W12** 切片与 05/12 的 **W1–W17** 平台实验同名 | 10:1502–1516；05:851–880；12:696–704 | 10 的切片改名（如 `S10-0…S10-12`）或所有引用带前缀，避免“W1”在不同文档指不同工作 |

---

## §3 stale references（逐条修改建议，不直接改）

### 3.1 已产出模块仍写“未产出/待产出”

| # | 位置 | 现文/问题 | 建议 |
|---|---|---|---|
| S1 | `12` header（12:6） | “截至本文件写作时 `08`、`10`、`11` 尚未产出……只列占位需求” | 删除该段；改为“08/10/11 已产出，按 §1.5/§2.7/§4.3 接入其 manifest/catalog/CrtRoute” |
| S2 | `12 §1.5`（12:70–76） | 标题“未产出模块的接口占位”；08/10/11 三行“未产出/待其他模块确认”；08 行还问“是否使用 host RTTI”（08 已明确不用 host RTTI） | 改为“08/10/11 接口输入”；08 行改为 `RttiModuleManifest`/`ExceptionPtrSiteTable`/host RTTI 关闭；10 行改为 `ShimDecl`/catalog/headers/wrapper；11 行改为 `CrtManifest`/`CrtResolvedTable` |
| S3 | `12 §2.7`（12:166–167） | 11/10 标“（未产出）” | 删除；并把 `§2.7` 补上 08 行（目前无 08） |
| S4 | `12 §3.1`（12:186） | 管线图“11 CRT route（待模块产出）” | 改为“11 CrtManifest/CrtRoute”；并增加 08 manifest、10 shim catalog 节点 |
| S5 | `12 §4.3`（12:556/558/559） | 08/10/11 三行“尚未产出/未产出，待其他模块确认” | 与 08 §4.2、10 §3.2、11 §4.1 的实际接口对齐，改“待确认”为具体字段/目标名 |
| S6 | `12 §4.4-8`（12:571） | “08/10/11：见 §1.5；各自产出后同步……” | 删除“产出后”；改为“按 08/10/11 接口逐项验收（manifest/catalog/CrtRoute/异常边界）”；补 08 的 `RttiModuleManifest` 项 |
| S7 | `12 §6.3`（12:689） | “host shim 合同（10 产出后）”“10 的合同（待）” | 改为 `10 §6.2` 的合同探针/`§3` 合同；已将 10 产出 |
| S8 | `12 §8.1 U13`（12:858） | “08/10/11 的接口/构建需求：未产出……产出后同步；本文占位” | 删除/改为“已产出；按 §1.5 的接口输入表同步；剩余待确认项为 …” |
| S9 | `10` header（10:13–14） | “`02`、`08`、`09`、`11`、`12` 的设计尚未产出……引用接口视为建议形状” | 删除；改为“02/08/09/11/12 已产出；仍以各模块 §4 的接口为准；本文件 §4.4 保留待确认项” |
| S10 | `10 §4.3`（10:88） | “11：CRT 可翻译/替换/转发……（`11` 待产出）” | 删除“待产出”，改为引用 11 §3.1/§4.2/§4.9 |
| S11 | `09 §3.11`（09:472） | “与 11（`11-crt-stl-runtime.md` 待出）” | 删除“待出”，改为 11 §3.1/§3.2.3/§4.7 的 owner/接口 |
| S12 | `11` header（11:8–9） | “已产出的 `01/03/04/05/06/07`”未列 02/08/09/10/12（虽非“未产出”措辞，但暗示它们不在基线） | 改为“已产出的 01–10（按需引用）；12 为构建域”；或列出 02/08/09/10/12 |
| S13 | `11 §0.3/§3.2.3/§3.7.2/§8.2`（11:45、11:501、11:640、11:1510） | 多处“09 未定 M1/M2”“09 未定前 11 按 M1” | 09 已定 M1 为主、M2 为选项（09 §0）；改为“按 09 M1 主方案；M2 仅在用户裁决后改 T”，保留 R/F 的待决 |
| S14 | `07 §4.6`（07:724–726） | 仍列 11 的“CRT 翻译 vs 替换/`_set_se_translator`/PTD 策略”为待确认；11 已选 A（C5/11-D3），08/11 已选 Keep/A | 07 的汇总清单标记 A/Keep 已由 11/08 选定；只保留真正未决（如 current_exception、`__XcptFilter`、`SE_Exception` 等） |
| S15 | `06 §3.9`（06:533–539）、`§4.6`（06:740） | 仍写 `eh_runtime` 实现“待 11”；11 已明确 R(06/07/08)、`__CxxThrowException` R(06) | 06 关闭 `eh_runtime` owner；保留的“是否保留 guest 版本”单独列 |
| S16 | `04 §4.10-8`（04:935） | 仍在问 11“`malloc/new` 翻译或替换”；11 已选 T（§3.2.1） | 04 标记已由 11 选 T；只需保留分配的失败/errno 细节待确认 |
| S17 | `08 §4.6`（08:702–713） | 仍向 01 要 `StartupTableManifest`/标记/重定位、向 12 要 host RTTI/探针；01 写“08 无直接接口”、12 已默认 host RTTI off | 08 的待确认清单标记 12 host RTTI 已定（关闭+符号检查）；保留 01 的 manifest/重定位；01 补接口行 |

### 3.2 错误/失效的章节引用

| # | 位置 | 现文 | 问题/建议 |
|---|---|---|---|
| S18 | `07:50` | “06 §9.3 的 S0-3” | 06 没有 §9；`cost-eh.md §9.3` 才有 S0-3。改为 `cost-eh §9.3` 或 06 §3.1.2/§5.2 |
| S19 | `08:453` | “07 的安全转移/搜索顺序按 06 §3.7；……`[07 §2.6/§4.6]`” | 07 没有 §2.6；应为 07 §2.3.3（filter 分类）/§4.6（接口）；且“按 06 §3.7”与 07 §3.5 的搜索模型冲突，见 H2 |
| S20 | `11:1209` | `01 §1.5`（`crt_manifest_missing` 的理由） | 01 没有 §1.5（01 是 §1.4 事实基线/§4.3 AGERC）；改 `01 §1.4` 或 `01 §4.3` |
| S21 | `11:1515` | “06 §9/§3” | 06 没有 §9；应改 `cost-eh §9`/06 §3（R7 风险） |
| S22 | `10:550`/`10:1237` | “05 §3.6.7” | 05 §3.6 是 9 条规则，没有 `.7` 子标题；改为“05 §3.6 第 7 条”更准确（低） |
| S23 | `12 §2.1`（12:87） | 输入清单没有 08；`§2.7` 也没有 08 行 | 补 `08` 的 `RttiModuleManifest`/`ExceptionPtrSiteTable`/host RTTI 检查输入（见 H6） |
| S24 | `12 §2.1`（12:87）/`§3.3.1`（12:229–277） | 只提 10 的 shim catalog、11 的 CrtRoute 为输入；生成物清单没有 shim catalog/headers 与 08/11 的 manifest 表 | 见 H6；这是“缺失接口”而非单纯 stale |
| S25 | `10 §4.2`（10:1054–1057） | “02（待 02 确认最终名）” | 02 已产出；改引 02 的 `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`（或给出映射），见 H4 |
| S26 | `12 §3.5`/`B8`（12:23/12:355） | 与 06 §3.6 的 `-fno-exceptions` 及 S0-6B 窄 EH 需要互证 | 见 M14；不是引用错误，是待同步 |
| S27 | `10 §2.7?`/`05 §3.13` 等 | 10 引 `05 §3.13` 存在；`06 §9` 不存在（已列）；`07 §2.6` 不存在（已列） | 其余抽查通过；`03:674` 的“12 §12.8”是 `AGENTS.md §12.8`，不是模块 12 的 §12.8（建议写成 `AGENTS §12.8` 以免误读） |

### 3.3 文档内部待确认项已被后续文档回答（建议关闭/降级）

- 07 FB-D4/§4.6 的 translator A/B：11 C5/11-D3 已选 **A**（`_set_se_translator` T，guest PTD +0x80），07 应关闭 A/B 选择。
- 08 §4.6 的 10 `EncodePointer`/`DecodePointer` 语义：10 §3.11(a)/§5.5 已给固定 cookie 或 identity、32 位可逆；08 可关闭“10 定”。
- 08 §4.6 的 12 host RTTI 开关：12 B7/§3.4.2 已默认关闭；08 可关闭，12 应去掉“若 08 需要”。
- 09 §4.4 的 11 M1/M2：11 §0.2 C6/§3.2.3 已按 M1 默认；09/11 可关闭 M1 选择，M2 仍作为选项。
- 10 §4.4 的 02 接口名：02 已产出；不再是“待 02 确认最终名”，而是“必须与 02 的 `GuestAbi`/`GuestCallFrame` 对齐”（见 H4/N2）。
- 11 §8.2 的 09 M1/M2：同上。
- 06 §4.6 的 11 实现 `eh_runtime`：11 §3.10.2/11-D6 已定 owner 06/07/08；06 应关闭。
- 06 §3.7-4 的“等待 07 设计/实验”：07 §3.5 已给设计；这是 H2 的冲突点，不应再以“等待”保留。
- 07 §4.6 对 11 的 `_set_se_translator`/PTD 策略：11 已选 A；07 只保留“若 11 改 B”的条款。
- 01 §4.4 对 08 的“无直接接口”/10 的 FLS/09 的位值：08/10/09 已产出，01 应逐项对账（见 M15）。

---

## §4 decisions 对齐

| 决策 | 对齐结论 | 证据/备注 |
|---|---|---|
| D1 平台同等 | **通过** | 07/08/09/10/11/12 均写两端；12 §6.4 明确 macOS x64/Rosetta 不是必需，符合 D1（win x64/macOS arm64） |
| D2 shim 不透传 | **通过** | 10 G1/§3.11；09 §3.8（IsProcessorFeaturePresent 不查宿主）；08 §3.10；12 D2；07 §2.1 禁止宿主 SEH/TEB 当 guest 语义。11 的 F 转发 host libm 是 D9 允许的标准接口实现，不是 Win32 透传 |
| D3 RTTI 直接支持 | **通过** | 08 主方案 T 路线；06/11 配合；但 H3 的匹配谓词/`___TypeMatch` route 需修 |
| D4 线程只 DSound+WinMM | **通过（有未决）** | 05 §2/§3.13、10 G5/§3.13、07 §3.7/§3.8、08 §3.6、11 §3.9、12；WinMM 回调栈在 05 §3.8；MF/ConcRT/WMV/MP4 门控明确。未决：FLS 导出面（M6）、MW/MP4 门控点（05/10/12 待确认） |
| D5 标准 x86 ABI + 特判 | **基本通过** | 02 §2.4/§2.4.9；10 G3；11 §3.11；特判/override 有证据要求；但 ABI/调用词汇未统一（H4/M16） |
| D6 无 oracle、已知路径、不全状态比较 | **通过** | 07 §6.1、08 §6.1、09 §6.2、10 §6.1、11 §6.1、12 §6.1/§6.7；12 明确禁止旧语义指纹；无文档把旧实现/旧测试当 oracle |
| D7 IAT 编译期已知 | **通过** | 01 L5、10 G2/§3.2-5、02 §2.6.1/§3.4、12 §2.3；运行期注册只留动态目标；12 的 `guest_fn32`/IAT 绑定无冲突 |
| D8 EFLAGS helper 内部 | **通过** | 02 §2.4.6 `HelperAnnotation.flags_contract`；03 §3.5/§5.1 的 `flags_cross_function`；09；11；不进入业务 ABI |
| D9 FP 口径 | **基本通过** | 09 M1 主方案、47/3、PC=53/64、UB、`IsProcessorFeaturePresent(10)=1`；11 §3.2.3/§3.7 默认 M1；12 B7 编译合同。**含糊**：`CpuFeature` 固定表的 owner 三方说法（M15-③），`IsProcessorFeaturePresent(10)=1` 本身一致 |
| D10 旧代码复用但不继承旧假设 | **通过** | 07 §7.2、08 §7.4、09 §7.3、10 §7.2、11 §7.3、12 §7.3 都有硬清单；10 §8.4/11 §8.4 明示复用需重新论证 |
| D11 x87→double | **通过** | 09 §3/§5、11 §3.2.3/§4.7、12 B7；11 的 `_strgtold12_l`/80-bit 仍待 09 结论（M17） |
| D12 真线程 | **通过** | 05 §3.7/§3.8、10 G8/§3.11、12；05/10 分工（CreateThread/句柄/WinMM runner）仍有接口名/owner 待确认，但不是“伪线程” |
| D13 AGERC 延后且不默认为纯 stub | **存在含糊/潜在违反** | 12 §2.3 把 AGERC 21 个导出无条件列入根并 strict 要求非 TrapOnly；12 §4.3/§8.1 又把 AGERC 生成范围写成待确认；01 §4.3 允许 AGERC 翻译或 10/11 shim；11 §2.6/§5.1 要求 AGERC 独立 manifest 否则拒绝。需按 M12 加范围开关；不能一边 D13 延后、一边 12 默认生成 AGERC 根，也不能用纯 stub 满足 D13 |
| 其他用户口径（Stage 0 首阶段、FP M1、IAT 编译期、签名） | 见上；Stage 0 是否首阶段仍待用户（06/12/01/05/10/11 都未替用户定） | 不构成违反，但 12 的“两种都留”与 06 的 S0-6A/B 需要统一验收（§5） |

**结论**：没有发现对 D1–D12 的硬违反；D13 的 AGERC 根范围是唯一明确的“口径—文档不一致”。其余为归属/接口不闭合，不应升级为“违反 decisions”。

---

## §5 Stage 0 与完整集跨模块问题

1. **正常退出 S0-6 仍没有单一归属/默认值**：06 §2.10.2 给 S0-6A（接受退出即 abort）与 S0-6B（0x4123C4 特判/最小 host try，0–3 人日），并写“不裁决”；01 §5.7、05 U11、10 U7、11 §5.3.3、12 §8.1 U4 全部转交 06/用户。**需要统一**：06（owner）最好给一个默认/推荐，并明确 Stage 0 验证路径含退出时先做 S0-6B 的 P0；12 的 KP-QUIT/§6.6 已能表达两分支，但不能在实现时“默认 A 跑一次就算过”。
2. **Stage 0 的 host EH 关闭与 S0-6B 窄 EH 冲突需统一**：06 §3.6 说 `-fno-exceptions` 禁止/会截断展开；12 B8/§3.4.2 说 Stage 0 生成 TU 用 `-fno-exceptions`/不传 `/EH*`；12 §3.5 又说 S0-6B 可用“显式窄 EH 子配置/单函数单元”。**建议**：12 B8 加例外；06 §3.6 区分 Full 与 Stage 0；06/12 给 S0-6B 的最小 host try 明确 TU 边界、清单字段、T-EH 判据；否则 S0-6B 无法在“Stage 0 无 EH”的构建中被验证。
3. **Stage 0 的启动 `_InitBadAllocException`/`__ExceptionPtr`**：06 A（默认保留）、08 Keep（主方案）、11 T（A）一致；01 标记；07/12 仅在接口引用。仍把 B（stub）列为选项（06 §2.10.1、08 §3.5.3、11 §5.3.1），但没有任何模块选 B。**建议**：把 A/Keep 作为已关闭默认，B 仅在“翻译阻塞”时作为偏差；12 的清单/验证只保留 A 主路径 + B 的显式负例。
4. **Stage 0 的 fault 结构/退出码**：04 的 `FaultInfo`、06 的 `FaultInfo`、07 的 `FaultRecord` 三套（H1）；04 §4.7 的 Stage 0 默认 sink 打印并终止，07 §3.8 的 Stage 0 用 `terminate_guest_fault(FaultRecord)`；12 §5.3 退出码 3/4，但启动/pin 失败 12 用 2 而 07 未定义（M11）。**建议**：Stage 0 只定义一个摘要结构（可直接用 07 `FaultRecord` 的 POD 子集），并统一 01/07/12 的退出码表。
5. **Stage 0 的 per-thread 状态**：05 §3.10/§3.12 明确不建 translator/异常状态；07 §3.8 不建块池/translator；11 §5.3.1 仍 T `_set_se_translator`（只写 guest PTD）；06 §4.4 不维护 `+0x80`。三者一致（写但无消费者）；**建议**在 Stage 0 清单中显式写“`+0x80` 可写不消费”，避免实现者把它当桥接。
6. **Stage 0 的 SEH4 正常帧/共享 cleanup**：06 §3.1/§2.9、03 §3.11、11 §5.3.1、05 §3.12、12 §3.5 一致：保留正常 prologue/epilogue 与 33 个 filter=0 cleanup；只丢 filter/scope/`0x4F1290`/异常派发；`__except1/2` 不是 filter。**没有冲突**；仅 M13 的 `__except1/2` T/R route 需 06/11/09 对齐。
7. **Stage 0 vs Full 的 shim 异常边界**：10 G13/§5.3、07 §3.8/§5.3、06 §5.2、05 §3.12 一致；唯一冲突是 05 §3.6-6 的“shim 帧应 noexcept”（M7），应限定为不在 guest 传播路径的帧。
8. **Stage 0 无 host RTTI**：08 主方案/§5.4、12 B7/§3.4.2 一致关闭；12 的“若 08 需要则开”与 08 的“guest RTTI 不用 host RTTI”不一致（H6/S2），建议 12 改为“默认关闭；开启仅作为显式例外并强制符号检查”。
9. **Stage 0 的 `Command_Exit_Exception` 与 `_WinMain` 清理**：01 §5.7 说明 S0-6A 时 loader 的模块 detach/atexit 不执行；11 §5.3.3 的 `CrtCallOverride` 是 call-site override，不是函数 route；06 §2.10.2 要求验证 catch 对象/局部清理/`_set_se_translator(0)`/`_set_new_handler(0)`。这些接口都指向同一个 06 S0-6B 设计，但仍待 06/用户裁决；12 的 KP-QUIT/§6.6 已能表达两种结果，建议把“S0-6B 的清理验证”列为 Stage 0 的准入门槛（若选 B）。
10. **Stage 0 的 `__XcptFilter`/FP**：06 §3.3.3 的 filter 表与 11/09 的 `__XcptFilter` owner 未定（M4）；Stage 0 统一 filter 丢弃/终止，但 `__XcptFilter` 在 Full 的 owner 必须先解决，Stage 0 的 `__except1/2` route 也依赖 M13。

---

## §6 通过项 / 无需修改项

- **decisions 平台/范围**：D1/D2/D4/D5/D6/D7/D8/D10/D11/D12 在 06–12 的文本中均有对应设计；没有发现“把宿主 Windows 当 guest 语义来源”或“重引验收 oracle”的条文。
- **07 的 Stage 0 合同**：FB-D5/§3.8/§5.3/§6.3 明确 Stage 0 不构造 guest ER/CONTEXT/`SE_Exception`、不建 translator/块池/描述符搜索；FB-D7 的 guest fault=3/host internal=4 与 12 §5.3 的 3/4 一致（除 2 的归属，见 M11）。
- **07 的异常对象/搜索方向**：FB-D2/§3.5 的“搜索先于展开”方向正确（问题在 06 没接，见 H2）；§3.4 的 ER 0x50/CONTEXT 0x2CC/`_EXCEPTION_POINTERS` 目标 15 字段与 `SE_Exception` 0x33C 布局与核实报告一致；`__except1/2` 不是 filter、`RtlUnwind` 不作为异常源、UEF/GS/CLR 排除等判断与 06/09/11 一致。
- **06 的 Stage 0 正常帧**：§2.9/§3.1/§5.3.4 保留 707/110/107/38/36/1 inline 的正常帧、33 cleanup、启动对象模型；§3.3.2 不把 `0x4F1290` 当 translator；§3.4/§3.5 异常对象/exception_ptr 的 owner 规则总体正确（M2/M3 是局部表述冲突）。
- **08 的核心**：T 路线（翻译 guest RTTI/exception_ptr 函数）与 R 备选分离清楚；`type_info::operator==`（+9）与 `___TypeMatch`（+8+约束）区分正确；Live2D 正常路径 `0x4C87EF/0x4C87FD/0x4C8815` 的识别/探针具体；启动 `_InitBadAllocException` 不读 PTD/不调 `current_exception`；`current_exception` 默认 N gate 与 11/06 一致；host RTTI 隔离/符号检查明确。
- **09 的核心**：M1（x87→double、无 per-thread CW/MXCSR、47 cast/3 nearest/`__ftol2*`/PC=64 随替换消失）与 D9/D11 对齐；`+0.5` 在窗口前、`__modf_default` 补入、`__ftol2_sse_excpt`/`__ftol2_pentium4` 的识别、`IsProcessorFeaturePresent(10)=1`、FMA/无 fast-math/无 host long double 的编译合同明确；`FpExceptionMap`/`FpDeviation` 的接口与 06/07/11 的 owner 指向清楚（M4 是 owner 循环，不是数值模型错误）。
- **10 的核心**：G1 shim 不透传、G2 静态 IAT 编译期绑定、G4 句柄走 04 handle table、G5 只 WinMM 异线程回调、G7 host/guest 异常隔离、G9 文档失败 vs trap、G13 Stage 0 共用 API/句柄/COM/线程合同、G14 旧 shim 不继承；§3.4 shim 不读 guest 栈/不伪造 guest 栈帧；§3.6 COM/vtable 在 guest arena；§3.7 回调/线程规则/异常边界；§3.9 LastError/TLS；§5.2 错误矩阵；§8.4 工作量声明不与其它模块重复相加；§8.1 U1–U15 未决透明。
- **11 的核心**：C1 默认 T、C2 R/F/S 来自 allowlist、C3–C4 PTD 仍 guest 对象、C5 `_set_se_translator` A、C6 数学/fenv 按 09 M1、C7 不整套替换、C8 `__CxxThrowException` 函数级 R(06)、C9 Stage 0 保留正常 CRT/STL、C10 所有 IAT 导入 S；§3.1 五 route 与 §3.3 的 R 边界、§4.4 PTD 布局/owner、§4.5 FLS/`_freefls`、§5.3 Stage 0 清单、§6.2 自检、§8.4 成本声明不与 09/06/05/10 重复相加，整体符合 D2/D4/D6/D10/D11/D12。
- **12 的核心**：B1 低层 C++ 主产物、B2 一次生成两端编译、B3 Mode 构建配置、B4 pin 生成/启动两次、B5 生成物不入库、B6 GenUnit 固定槽、B7 编译合同（C++20、禁 fast-math、`-ffp-contract=off`/`/fp:precise`、无 host long double/RTTI、默认 RelWithDebInfo）、B9 失败响亮、B10 无 oracle；§2.4 T-* 探针、§3.4.3 确定性/增量、§4.2 生成清单/pin、§5.3 退出码 0/3/4、§6.4 W1–W17+P0 纳入、§6.5 已知路径、§6.7 失败复现、§8.4 成本不与 03/02/04/05/06/07/08/09/10/11 简单相加，整体正确。
- **W/P0 与成本**：12 §6.4 覆盖 05 的 W1–W12/W13–W17 与 07 的 P0-1..P0-4，12 §8.4 明示 W/P0 另计；05 §8.3 的 20–36、07 §8.3 的 40–71、09 的 10–20、08 的 8–19、11 的 16–32、10 的 177–306、12 的 25–47 都在各自主文档中声明了“增量/不含依赖”；除 M18 的几处边界外，没有发现直接重复相加。
- **12 对 05/07 的引用**：05 §6.4 的 W1–W17 与 12 §6.4 一致；07 §8.2 的 P0 与 12 §6.4 一致；12 §8.4 的 W 3–6/P0 3–6 与 `summary §7`/05 §8.3 的读数一致（但 W 命名冲突见 N18）。

### 按任务项 1–10 的落点（便于父级按项收口）

| 任务项 | 结论/主要落点 | 明确通过的部分 |
|---|---|---|
| 1. `07` vs 03/04/05/06/08/10/11/12 | H1（04/12）、H2（06）、H3（06/08/11）、H5（03）、M2/M3（06/08）、M4（06/07/09/11）、M7（05/10）、M11/M21（10/12）、N8/N11/N12 | 07/05 的 `ThreadExceptionState`/`exception_slot` 放置方向、线程入口/退出/回调边界、跨 switch 不传播（05 §3.10/§3.6、07 §3.7.1/§3.3.5）一致；07/11 的 translator A、`SE_Exception` 由 guest translator 构造、`__CxxThrowException` R(06)、`RtlUnwind` 不实现（07 §1.3/§3.5.5/§4.6、11 §3.2.2/§3.2.4）方向一致，A 需 07 关闭（S14）；07/10 的 `RaiseException`/UEF/终止入口与 host/guest 隔离（07 §3.5.5/§3.9、10 §5.3）一致，API 名待 N8；07/12 的 Stage 0/Full 构建模式、3/4 退出码、日志字段方向一致，2 与 `origin` 待 M11/N11/N12 |
| 2. `08` vs 06/07/10/11/02/03/12 | H3（06）、M3（06）、M9（10）、M19（02/03）、M4（11）、N5/N6 | 08/07 的 AV 进内层 SEH4 filter→`__non_rtti_object`、RTTI 函数不是 translator 目标、`exception_ptr` 跨线程不迁移/默认 N 不碰 PTD（08 §3.8/§3.9、07 §2.3.3/§3.7.1）一致；08/10 的 Encode/Decode 由 shim 实现、COM host 对象不默认提供 guest RTTI（08 §3.10、10 §3.6）一致（数据/函数边界见 M9）；08/11 的启动 `__ExceptionPtr` Keep/T、`current_exception` 默认 N gate、`type_info::name` 不存在/`what()` 保留（08 §3.5–3.6/§5.4、11 §3.2.2/§5.3.2）一致；08/12 的 host RTTI 关闭/符号检查/探针方向一致（H6/S2 的占位文字需改） |
| 3. `09` vs 03/11/01/06/07/10/12 | N13（03/09 helper 名）、M20（09/11 `MathEntry` vs route 表）、M17（09/11 `__ftol2_sse_excpt`/`_strgtold12_l`）、M4（`__XcptFilter`）、M15-③（CPU 表 owner） | 09/03 的 M1 值模型/x87 栈拓扑/`47`/`3 nearest`/`__ftol2*`/SSE/MMX helper 边界方向一致（09 §3.2–3.9、03 §3.10）；09/11 的 M1 默认、47/3 不归 11、数学入口 R(09)、fenv 常量模型、errno/flags 不建模、PC=64 随替换消失（09 §3.5–3.8、11 §3.2.3/§3.7）一致；09/06/07 的 `__except1/2` 非 filter、FP 错误路径 M1 不可达/Stage 0 terminate、`__XcptFilter` 只消费码表（09 §3.8/§4.2、06 §3.3.3、07 §3.6）方向一致（owner 见 M4）；09/10 的 `IsProcessorFeaturePresent(10)=1` 两端 shim 常量、09/01 的 C init #4/#5 路径（09 §3.8、01 §2.8、10 §3.11(a)）一致（表 owner 见 M15-③）；09/12 的 `-ffp-contract=off`/`/fp:precise`/禁 fast-math/无 host long double/FMA 检查（09 §3.12、12 B7/§2.4）一致 |
| 4. `10` vs 01/02/04/05/06/07/08/11/12 | H4（02）、M10（04）、M7（05/06/07）、M5/M6（11）、M9（08）、N7（05）、M21（05）、H6/N18（12） | 10/01 的静态 IAT 编译期绑定、模块表/导出/`GetProcAddress`/`_GetClassObject@4` 归 guest↔guest、FLS 四元组由 10 回答（01 L5/L8/§4.3、10 G2/§3.2/§3.11(i)）一致（FLS 面见 M6）；10/02 的 canonical host 签名/host 不读 guest 栈/sret//`ret n` 不弹 guest 栈/trap 目标（10 G3/§3.4、02 §3.1/§2.4.6）方向一致（类型名见 H4/N2/N3）；10/04 的句柄表 G4/COM 对象不是 handle/模块句柄不登记（10 G4/§3.5、04 §4.5）方向一致（Module/acquire 见 M10）；10/05 的 CreateThread/WinMM runner/消息等待/栈/异常边界（10 §3.7、05 §3.6–3.8/§3.7.4）方向一致（N7/M21/M7）；10/06/07 的同线程 guest 异常可穿 shim、host 异常不得进 guest、Stage 0 终止、RaiseException/UEF/RtlUnwind 归 07/06（10 G7/§5.3、07 §3.5.5/§3.9、06 §3.10）一致（N8/M4）；10/08 的 Encode/Decode 可逆 32 位、COM 不默认 guest RTTI（10 §3.11(a)/§3.6、08 §3.5.1/§3.10）方向一致（M9）；10/12 的 W0–W12 工作量与 W1–W17 平台实验均存在且成本声明不重复（N18 命名需改）；10/12 的 CTest 默认合同/探针/退出码方向一致（H6/S7 占位需改） |
| 5. `11` vs 01/02/03/04/05/06/07/08/09/10/12 | S14/S16（01/04 待确认已答）、M1/M2/M3/M4/M13（06/07/08）、M5/M6（10）、M8（04）、M16（02/03）、M17/M20（09）、H6/S7（12） | 11/01 的启动=guest entry、`__cinit`/`__initterm_e`/`__mtinit`/`doexit`/`atexit` T、`_InitBadAllocException` A/Keep、`__mtinit` FLS 选路/PTD 归属（11 §3.2/§3.8、01 L1/§2.6/§3.7）方向一致（FLS 导出 M6、A/B 见 §5-3）；11/02 的 guest `va_list=g32`/arg_area/`__CxxThrowException`/`__ftol2*` 的 cdecl/EDX:EAX/`ret n` 合同（11 §3.11/§4.8、02 §2.4.6/§3.1/§3.3）方向一致（`CrtAbi`/`CallPlan` 见 M16/H4）；11/03 的 T 函数由 03 生成、R/F/S 不生成 body、`__CxxThrowException` Stage 0 桩（11 §3.1/§3.10.2、03 §3.11/§5.2）方向一致（`CrtManifest` 见 M16）；11/04 的 allocator 用 guest 堆 T、跨 API free 规则（11 §3.2.1/§3.3、04 §3.6/§4.4）方向一致（04 待确认见 S16；内存 kernel 见 M8）；11/05 的 PTD 仍 guest 对象、`_freefls` 回调、raw 线程懒 PTD、`_threadstartex` 不复制 +0x80（11 §4.4/§4.5、05 §3.9/§3.10）方向一致；11/06 的 `__CxxThrowException` R(06)、SEH4 owner 默认 T、Stage 0 正常 CRT 保留、`0x4F1290` owner（11 §3.2.2/§3.10、06 §3.3）方向一致（route 五值/`eh_runtime` 见 M1/M2）；11/07 的 translator A/PTD +0x80、`__CxxThrowException` R(06)、`RaiseException`/`RtlUnwind` S、Stage 0 不调 translator（11 §3.2.4/§3.9、07 §3.7/§3.8）方向一致（A 关闭见 S14）；11/08 的 RTTI/exception_ptr T or R、启动 Keep、current N（11 §3.2.2/§3.6.2、08 §3.3/§3.5）方向一致（`___TypeMatch` 见 H3）；11/09 的 M1 默认/`__CIsqrt` ZF 链替换/`__ftol2*` R(09)/`__except1/2` 非 filter（11 §3.2.3/§3.7、09 §3.5–3.8）方向一致（M17/M20）；11/10 的 `wsprintfA` S/`_sprintf_s` T/共享 format 内核/CP932（11 §3.5/§4.8、10 G11/§3.4）方向一致（M5/M6）；11/12 的 `CrtManifest`/route 表/Stage0/Full/编译合同（11 §4.1/§5.3、12 B7/B8）方向一致（H6/S7） |
| 6. `12` vs 01–11 | H6（08/10/11 占位/输入输出缺失）、M11（退出码 2）、M12（AGERC 根范围）、M14（Stage 0 no-EH/S0-6B）、M18（成本边界）、N10/N11/N12/N18、S1–S17 | 12 的 B1/B2/B3/B4/B5/B7/B9/B10、Mode/Stage0/Full 构建配置、pin 生成/启动、确定性/增量/无 LTO 默认、退出码 0/3/4、日志一次性/无周期、W1–W17/P0 纳入、已知路径非默认 CTest、`BuildGate`/探针/失败复现、成本“不与其它模块相加”声明（12 §3/§4/§5/§6/§8）整体正确；W/P0 与 05 §6.4、07 §8.2 一致 |
| 7. stale references | §3 的 S18–S27（错误/失效章节引用）、S1–S17（“未产出/待产出/已被回答的待确认”） | 跨文档引用抽查（`01 §4.1/§4.3`、`02 §3.1/§4.2`、`05 §6.4`、`07 §8.2`、`12 §6.4`）正确；无发现引用不存在的模块文档（除 S18–S21 的章节号） |
| 8. decisions 对齐 | §4 的 D1–D13；D13 的 AGERC 根范围是唯一明确“口径—文档不一致”；D9 的 `CpuFeature` 表 owner 是含糊 | D1/D2/D4/D5/D6/D7/D8/D10/D11/D12 通过；D3 的 RTTI 方向通过（H3 修谓词）；D9 的 M1/UB/PC/`IsProcessorFeaturePresent(10)=1` 通过；D13 需 M12 |
| 9. Stage 0 与完整集 | §5-1（S0-6 未裁）、§5-2（no-EH/S0-6B）、§5-3（`_InitBadAllocException` A/B）、§5-4（fault 结构/退出码）、§5-5（translator 写 PTD 不消费）、§5-6（SEH4 正常帧一致）、§5-7（shim 边界）、§5-8（host RTTI）、§5-9（S0-6B 清理）、§5-10（`__XcptFilter`/FP） | Stage 0 不构造 guest ER/CONTEXT/`SE_Exception`、不建 translator/块池/描述符搜索（07 §3.8、06 §3.1、03 §3.11、12 §3.5）；SEH4 正常帧/33 cleanup 保留（06 §2.9、03 §3.11、11 §5.3.1、05 §3.12）；启动 exception_ptr 默认 A/Keep（06 §2.10.1、08 §3.5.3、11 §3.2.3）；shim Stage 0 终止/host 异常隔离（10 G13/§5.3、07 §5.3、06 §5.2）；host RTTI 关闭（08 §5.4、12 B7）方向一致 |
| 10. 工作量/成本 | M18（08 与 06/07 的 exception_ptr/SEH4、10 W12 vs 12 T8、12 T6 vs 模块探针、01/02 缺显式不重复声明）、12 §8.4 对 03 30–55 的标签（应写“Stage 0 必需合计”） | 01 §8.4（9–19）、02 §8.4（28–46）、03 §8.4（Stage 0 30–55 + 完整增量钩子 5–15）、04 §8.3（20–33）、05 §8.3（20–36，W 另计 3–6）、06 §8.1（含 07 重叠净 72–151）、07 §8.3（40–71，与 06 重叠 10–18）、08 §8.4（8–19，R 5–9/C 4–8 可选）、09 §8.4（10–20，M2 +15–35）、10 §8.4（177–306，声明不重复相加）、11 §8.4（16–32，声明不重复相加）、12 §8.4（25–47，声明不简单相加）均已给出增量边界；除 M18 的几处外，没有发现把同一块工作直接计入两个模块 |

---

## §7 待其他模块确认清单建议（合并、去重、归属）

> 各文档 §4.4/§4.6/§4.10/§8.1 的待确认项大量重复（如 `EncodePointer` 在 06/07/08/10/11 都列、PTD 在 05/06/07/08/11 都列、`_set_se_translator` 在 07/08/11 都列）。建议合并为以下 8 个裁决包，由一个 owner 收口；本报告不替 owner 裁决。

1. **A · Fault bridge 数据与检查模型（owner：07；参与：03/04/06/12）**：显式检查 vs host trap 的最终模型；`FaultInfo`/`FaultRecord`/`GuestStateSnapshot`/`FaultSiteDesc`/`Site` 的合并与转换；`FaultSink` 安装/生命周期；host PC→guest EA 表的 owner；`guest_trap`/`kTrap*`/`guest_terminate` 的规范 API；Stage 0 的摘要结构与退出码。**合并** 04 §4.10-6、06 §4.5/§3.7、07 §4.5/§4.6、12 §4.3/§4.4、01 §5.2。
2. **B · EH/SEH 搜索与异常生命周期（owner：06；参与：07/08/11）**：frame descriptor/search-before-unwind（H2）；`0x4F1290`/`___DestructExceptionObject` 的唯一 owner（M2）；`__ExceptionPtr` 复制对象 vs host `ExceptionState`（M3）；`raise_cxx_from_record` 的定义（06 §3.4.1 提到但 §4.3/§4.6 未定义）；`terminate`/`_inconsistency` owner；`current_exception` 的 N/gate 与 G/H；`CrtRoute` 五值映射。**合并** 06 §4.6、07 §4.3、08 §4.6、11 §4.10。
3. **C · 类型匹配/RTTI 路由（owner：08；参与：06/11）**：`type_match` 完整谓词 vs 06 的 `td_equal`（H3）；`___TypeMatch` T/R；`type_info::operator==`/`___TypeMatch`/`__non_rtti_object`/`bad_typeid`/`bad_cast` 的识别与 owner；`what()`/`name()`；host RTTI 关闭/符号检查。**合并** 06 §4.6、08 §4.6、11 §4.10、12 §4.3。
4. **D · ABI/call/CRT route/manifest（owner：02；参与：03/10/11/12）**：`CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 是否在 02 定义；`GuestAbi`/`FunctionAbi`/`AbiDesc`/`AbiSig` 统一；`GuestCall`/`CallResult`/`HostFnRef` vs `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；varargs 单形状；`CrtAbi`/`CrtCallRequirement`/`CrtManifest`/`CrtResolvedTable` 的 02/03/11/12 接口；`ret n` 只作元数据、不弹 guest 栈（已一致，保留）。**合并** 02 §4.2.1、03 §4.4、10 §4.4-1、11 §4.10、12 §4.3。
5. **E · Win32/CRT 共享服务（owner：10/11；参与：02/04/05/12）**：`FormatService`/`wsprintfA` 共享是否强制（M5）；1024 字符上限/4096 护栏/`%n`；`TextService`/CP932/locale 的共享；`_sprintf_s` 的 T vs R 与 `VarArgSpan`；`EncodePointer`/`DecodePointer` 的 opaque 值与 02 表边界（M9）。**合并** 10 §4.4-10、11 §4.10-10、12 §4.3-11/12。
6. **F · 线程/FLS/异常边界（owner：05；参与：10/11/01/06/07）**：FLS 导出面（M6）；`CreateThread` 句柄/ThreadControl 的 owner；WinMM runner API；消息等待/MsgWait；`ExitThread` Stage 0/Full；shim noexcept 边界（M7）；`ThreadExceptionState` 初始化与清理的 owner（N6）；FLS/PTD 释放顺序。**合并** 05 §4.5、10 §4.4-5、11 §4.10-5/10、01 §4.4、06 §4.6、07 §4.6。
7. **G · 构建/验证与 Stage 0/AGERC（owner：12；参与：01/06/08/10/11）**：12 的 08/10/11 输入/输出（H6）；shim catalog/headers 生成；CrtManifest/RttiManifest 消费；Stage 0 的 `-fno-exceptions` 与 S0-6B（M14）；退出码 2（M11）；S0-6 裁决（§5-1）；AGERC 根范围（M12）；W0–W12 与 W1–W17 命名（N18）；12 T6/T8 与 10 W12/模块探针的成本边界（M18）。**合并** 12 §4.4、§8.1，01 §4.4，06 §4.6，08 §4.6，10 §4.4，11 §4.10。
8. **H · 01 的启动接口与 08/09 对账（owner：01；参与：05/08/09/10）**：guest FS/GS 是否提供（M15-①）；08 的 `StartupTableManifest`/`has_init_bad_alloc_exception`/重定位接口（M15-②）；`CpuFeature`/`processor_features` 固定表的唯一 owner（M15-③）；`--mtinit`/FLS 启动时序；主模块/AGERC 的 pin/范围。**合并** 01 §4.4、05 §4.5-12、08 §4.6、09 §4.4、10 §4.4。

> 去重原则：each 待确认项只归入一个包；同一问题在多个模块 §4.4 出现的（尤其 `EncodePointer`、PTD、translator、FLS、`__XcptFilter`、`CrtRoute`），只保留“受影响模块确认”子项，不再各自开“待确认”。建议在 README 或一份单独 `interface-decisions.md` 中建“裁决包 → owner → 状态”，避免各模块文档继续漂移。

---

## §8 复核方法与引用

- **先读**：`README.md`（固定口径/模块表/接口）、`2026-12-17-lift-verification/decisions.md`、`summary.md`，按需查 `2026-12-17-lift-technical-plan.md`。
- **全文读**：`07-fault-bridge.md`、`08-rtti-exceptionptr.md`、`09-fp.md`、`10-win32-shim.md`、`11-crt-stl-runtime.md`、`12-build-validation.md`；重点核对其 §0/§3/§4/§5/§7/§8 与跨模块表。
- **对照读**：`01` 的 §0/§2.6–2.8/§3.6/§4.1–4.4/§5.6–5.7；`02` 的 §2.4.6/§3.1–3.3/§4.1–4.2；`03` 的 §3.5–3.12/§4.1–4.4/§5.2；`04` 的 §3.4–3.5/§4.5–4.7/§4.9–4.10；`05` 的 §1.4/§3.6–3.12/§4.1/§4.3–4.5/§6.4/§8.1–8.3；`06` 的 §2.7–2.10/§3.1–3.10/§4.1–4.6/§5.2–5.4/§8.1–8.4。
- **机械检查**：用只读脚本从 §3 抽取各文档的章节号，核对跨文档引用（发现 S18–S21 等）；对 `CallPlan`/`VarArgSpan`/`GuestCall`/`FaultInfo`/`FaultRecord`/`ForeignRecord` 等符号做文本对账（`rg`/`grep` 式只读搜索，不修改文件）。没有运行构建、CTest、mutation、测试或 commit。
- **收口**：本次只新增 `docs/05-redesign/2026-12-17-lift-module-design/review-b.md`；未改 `01`–`12`、未改 `decisions.md`/`summary.md`/方案/归档/代码/语料。复核前工作树已有 `M docs/05-redesign/2026-12-17-lift-verification/fp-persistent.md`、`M docs/05-redesign/README.md`（非本次产生），`?? docs/05-redesign/2026-12-17-lift-module-design/` 为未跟踪设计目录；本次结束后 `git status --porcelain` 只应多出本报告（设计目录内新增 `review-b.md`）。
- **仍待实测/无法在本轮证明**：07 的 P0-1（SSA 状态恢复）、P0-2/3（win64 VEH/macOS signal 在 arena 栈的安全转移）、P0-4（translator/SEH4 顺序）；05 的 win64 W1–W17；09 的 host libm/FMA/UB 矩阵；12 的 T-* 探针。本报告只做文档接口一致性，不把这些工程可行性结论当已验证。
- **未决但不属本次复核**：Stage 0 是否首阶段、S0-6A/B、FP M1/M2、SEH4 完整范围/预算、win64 arena 栈实验、实现目录名、动态目标运行时注册范围（`decisions.md` §D）；本报告没有替用户裁决。

---

**一句话**：07–12 的方向与 decisions 一致，但当前不能直接按这六份并行实现——先修 H1（显式检查/FaultRecord）、H2（06 搜索链）、H3（type_match/`___TypeMatch` route）、H4（02 的 ABI/call/varargs/trap 词汇）、H5（03 的 fault site/state thunk），同时清掉 H6 的 12 stale 占位与 08/10/11 输入/输出缺口；其余中/低项见 §1–§7。
