# 复核报告 A：01–06 跨模块接口 / decisions / stale references

> 复核者：独立设计复核 subagent `review-a`（非任何模块设计作者；只读）。
> 日期：2026-12-17。工作树：`/Users/nekosu/Documents/Projects/amayui-re`，`main`，macOS arm64。
> 对象：`docs/05-redesign/2026-12-17-lift-module-design/01`–`06` 的跨模块接口、与 `decisions.md` 的对齐、stale references；并以 `07`–`12` 的接口章/待确认表作消费方核对。
> 方法：先读 `README.md`、`../2026-12-17-lift-verification/decisions.md`、`summary.md`；对 `01`–`06` 核对范围/识别/生成/数据模型/错误分阶段/接口/复用/估算章，对 `07`–`12` 核对接口表与关键实现章；用 `rg`/`read` 做交叉检索。未构建、未测试、未起子代理、未改任何设计/归档/代码。
> 结论图例：**真冲突** = 两处文本互斥；**接口缺失** = 一方明确依赖、另一方无定义；**归属未定** = 两/多方都只写“待确认”；**命名差异** = 语义相同/相近但名字/字段形状不同（单列 §2）。

---

## 0. 结论摘要

### 0.1 计数

| 严重度 | 真冲突/接口缺失/归属未定（§1） | 说明 |
|---|---:|---|
| 高 | **12** | H1–H12；集中在 EH/异常搜索、启动环境、重定位、ABI facts、异常记录类型、shim host 签名、句柄、线程异常状态、FLS、合成函数值域 |
| 中 | **12** | M1–M12；helper API、栈接口、线程 API、FP/SEH 归属、DllMain 边界、EH 窗口、根 API、S0-6/启动对象表示、RTTI 路由、CPU 特征、模块句柄窗口 |
| 低 | **6** | L1–L6；M2 存储、translator/EH ABI 显式化、DShow 范围、prologue 归属、Stage0 host EH 措辞、helper runtime FP 编译合同 |

另有 **8 组命名/接口小差异**（§2），**4 组 stale references**（§3，含约 15 处行号/节号），以及 decisions 的 **3 处有条件的对齐问题**（§4）。

### 0.2 最需要先修的前 5 项

1. **H1：06 与 07 的异常搜索架构互斥。** `06 §3.7` 让 07 在故障帧调用 `raise_foreign` 后由 **host unwinder** 做搜索；`07 §3.5.1/§3.5.2/§3.5.3` 明确要求 **先做描述符链搜索（filter/translator）再 host 展开**，并定义 `GuestFrameDesc`/`call_filter`/`throw_selected`；06 没有这些接口。必须先选定一种模型，并统一记录类型（H7）。
2. **H2：01 与 05 的启动环境（FS/GS/TEB/PEB）契约冲突。** 01 要求 05 建主 `TEB/PEB/FS/GS` 视图；05 主方案明确**不提供 guest FS/GS 基址**，且 05 说 PEB 由 01 给，01 说 05 建 PEB。已知的 FS/GS 分歧之外，PEB 归属也未闭环；07 还依赖 01 提供 guest 段选择子常量，而 01/05 都未给。
3. **H3：AGERC 是否重定位在 01/04/02/08/12 之间互斥。** 01 固定 `0x10000000`、本版不重定位；04/02/08 写“冲突且有 `.reloc` 才/可重定位（由 01 处理）”；12 又按固定基址建 pin。必须确定本版固定基址，或所有文档一起支持构建期重定位。
4. **H4/H5：03 缺少 02 与 07 依赖的机器事实接口。** 02 `AbiFacts`（`§2.4.2`）与 07 `FaultSiteDesc`/`state_thunk`（`§4.1/§4.5`）都要求 03 提供；03 的 `GInsn/GBlock/GFunction` 数据模型没有这些字段，全文没有 `AbiFacts`/`FaultSiteDesc`/`state_thunk`。不补会直接卡住 02 的 ABI 推断、07 的精确 CONTEXT。
5. **H6：06 的 catch 匹配用了错误谓词。** 06 `§3.2.4` 用 `td_equal`（`type_info::operator==` 语义、跳过首字符）遍历 CTA；08 `§3.2.1/§3.2.2` 明确通用 catch 匹配必须用 `type_match`（`___TypeMatch` 语义，含 CT/HT/TI 约束位）。这是局部可修但会造成真实错配的高优先级项。

> 与上述 5 项直接重叠的记录/命名项：H7（`FaultInfo`/`FaultRecord`/`ForeignRecord` 三套）、H8（`VarArgSpan` vs `arg_area`）、H9（04 的 handle 表缺 acquire/release）。建议把它们作为 H1/H4/H8 的同一轮冻结项处理。

---

## 1. 真冲突 / 需归属裁决

### 1.1 高严重度（12）

#### H1 — 06 与 07：搜索先于展开 / 描述符链 / handler 转移接口
- **模块**：06（EH/SEH）、07（fault bridge）；间接影响 08（它引用 07 的搜索顺序与 `ForeignRecord`）、10（shim 边界）。
- **原文位置**：
  - 06 `§3.7`（`06-eh-seh.md` L509–517）：07 在故障帧安全点调 `eh::raise_foreign(ForeignRecord)`，由 host throw 启动宿主展开；搜索顺序写为“host unwinder 自然从内层帧向外层展开”；`§3.7` 第 2 条才描述 SEH4 filter 与 translator 在内层帧的评估。
  - 07 `§3.5.1`（L423–428）明确反证：“若只靠 landing pad/catch，会出现内层 `__finally` 先看到硬件码、filter `-1` 无法表达、filter 副作用太晚”；结论是“07 在故障点先走描述符搜索；只有选中 handler 才让 06 抛其对应 host 异常，由 host unwinder 做 phase 2”。`§3.5.2`（L430–453）给出 `search(view)` 使用 `tls.frame_chain`，`§3.5.3`（L465–469）要求 06 的 `throw_selected(handler_id, view)`。
  - 07 `§4.3` 第 4 条（L697）：若 06 不采用 descriptor 链，必须满足“搜索先于展开”并暴露等价接口，否则不能算完整集。
  - 06 的 `§4.2`（L655–665）只有 `RtFunc/RtHandler/RtTry` 等 host 描述符，`§4.3`（L671–691）只有 `raise_foreign`；全文没有 `GuestFrameDesc`/`GuestFrameNode`/`call_filter`/`throw_selected`/`search` 的定义。
- **冲突点**：一方以 host C++ unwinder 的 catch/landing pad 为搜索机制，另一方要求独立的搜索阶段和描述符链。两者的异常投递点（故障帧内 vs. 安全点）、filter 执行时机、translator 抛异常后的内层 cleanup 顺序、`-1`（CONTINUE_EXECUTION）处置都不同。不是命名差异，是架构级真冲突。
- **建议归属/最小修改**：由 06/07 共同冻结一套“**搜索先于展开**”接口。最小方案：采用 07 的 `GuestFrameDesc`/`GuestScopeDesc`/`call_filter`/`throw_selected` 与 `search(view)` 作为 07→06 的契约；06 负责生成/登记描述符、实现 `foreign_eligible`、SEH4 filter 调用与 handler 选择；07 负责驱动搜索、产生 `GuestExceptionView`、在选中后让 06 `throw_selected` 进入 host 展开。06 `§3.7` 必须改写成“先搜索、后展开”，并在 `§4.4/§4.6` 增加这些类型；06 的 `raise_foreign` 与 07 的 `GuestExceptionView` 二者只能保留一个入口。08 的 `§3.8` 应改引 07 的 `GuestExceptionView`（不是 06 的 `ForeignRecord`）。若 06 坚持 host unwinder 搜索，则 07 必须把 `§3.5` 标为不支持/偏差，且完整集不能声称与目标顺序等价——这不应是默认选项。

#### H2 — 01 与 05：主 TEB/PEB/FS/GS 视图与段选择子常量
- **模块**：01（启动）、05（栈/线程/TEB）；消费方 07（`CONTEXT` 段选择子）。
- **原文位置**：
  - 01 `§3.6`（L565–567）：步骤 5 “05 建主 guest 线程上下文（TEB/PEB/FS/GS 视图……）”；`§4.3` 第 5 项（L724）要求 05 提供“主 guest 线程/TEB/FS/GS 初始化”；`§3.6`（L578）要求“第一条 guest 指令（`___tmainCRTStartup` 的 SEH4 prologue 读 `fs:0`）之前可用的 guest TEB/FS 视图存在”。
  - 05 `§3.1`（L158）：“不使用 guest `fs`/`gs` 基址作为运行时机制”；`§3.9.2`（L442）：“新方案不维护 guest 分段基址……本模块不提供 guest FS”；`§4.5` 第 12 项（L763）明确承认与 01 的措辞差异。
  - 05 `§3.9.2`（L438）把 `PEB` 写成“01 的 PEB handle”，而 01 `§3.6`（L565）说 PEB 由 05 建。
  - 07 `§3.4.3`（L365–380）的 `CONTEXT` 段选择子来源为“01 的 guest 段模型常量”；01 全文没有定义这些常量。
- **冲突点**：01 的启动前置条件要求 guest FS/GS 视图；05 的主方案不提供；05 说 PEB 是 01 的，01 说 05 建；07 需要段选择子常量，但 01/05 都没给。这是“已知分歧”，本报告确认它同时包含 **FS/GS（真冲突）**、**PEB 归属（真冲突）**、**段选择子常量（接口缺失）** 三部分。
- **建议归属/最小修改**：01 删除“05 建 FS/GS 视图”的措辞，改为“05 提供 `GuestThreadCtx`/guest TEB 数据对象和 arena 栈；03/06 把 `fs:0` 作为已识别/改写形态，不生成真实 guest FS 访问；若仍出现 guest 段访问，03 生成期 abort”。PEB 建议由 01 创建/初始化（启动环境），05 在 `GuestThreadCtx` 中只保存 handle；若选 05 建，则 01/05 必须定义 PEB 内容/初始化接口。guest 段选择子常量由 01 在 `GuestEnvProfile`/启动常量表中给出（如 flat 段：CS=0x1B、DS/ES/SS=0x23、FS=0x3B、GS=0x3B 或固定的模型值），07 `CONTEXT` 消费；不要让 05 把 host GS 当 guest FS。

#### H3 — AGERC 模块基址与重定位：01 固定基址 vs 04/02/08 的“可重定位”
- **模块**：01、04、02、08、12（AGERC；同结构影响动态 guest 模块）。
- **原文位置**：
  - 01 `§0 L2`（L23）：“运行期不重定位；范围冲突 = 响亮 abort，不做旧式 fallback”；`§3.2`（L388）“基址冲突策略：运行期不重定位、不选 fallback……若未来要让模块换基址，必须回到构建期……这是独立设计项”；`§2.2`（L116）“本版不做”。
  - 04 `§3.2`（L300–301）：AGERC/动态模块“PE ImageBase（如 `0x10000000`），冲突且有 `.reloc` 才重定位”；`§3.9`（L609–611）“冲突且模块有 `.reloc` 才能请求 01 的重定位后基址”；`§5.1`（L945）把“无 `.reloc` 且被占”作为 abort。
  - 02 `§3.4.1`（L843–845）：“AGERC 可能重定位，由 01 定基址”；`§4.2`（L1296）把“AGERC 重定位与导出 thunk 的 EA 解析”列为待确认。
  - 08 `§1.3`（L71）：“`.reloc` 由 01 处理”；`§4.5`（L690）把“AGERC 基址与 `.reloc` 处理”列为 01 责任。
  - 12 `§1.3`（约 L63，AGERC 基址 `0x10000000` 作为输入 pin）与 01 一致，但 02/04/08 的“可重定位”与之冲突。
- **冲突点**：本版到底固定 `0x10000000` 还是允许构建期 `.reloc` 重定位。01 的明确裁决是固定且不重定位；04/02/08 的文本仍按“可重定位”描述，且 04 还在 `§4.10` 第 1 项要求 01 确认 `.reloc` 是否由 01 全部处理。直接实现会导致 loader、区域预留、函数表 EA、RTTI 数据绝对指针与 pin 不一致。
- **建议归属/最小修改**：以 01 `L2` 为准：**本版固定基址，不重定位**。04 `§3.2/§3.9/§4.10`、02 `§3.4.1/§4.2`、08 `§1.3/§4.5` 改为“若冲突即 abort；重定位是未来独立设计，需同时处理 `.reloc` + 生成代码地址物化”；12 保持固定基址 pin。若要做重定位，则必须由 01/04 共同设计并同时修改 01 `L2`、12 pin、02 函数表基址解析、08 RTTI/vtable 绝对指针——不能只改 04。

#### H4 — 02 与 03：`AbiFacts` 接口在 03 中不存在
- **模块**：02（ABI 推断）、03（解码/CFG/SSA）、05（FramePlan，间接）。
- **原文位置**：
  - 02 `§2.4.2`（L280–315）逐项列出 02 需要 03 提供的 `AbiFacts`：`entry_live_in`、`saved_restored`、`stack_base_model`、`stack_arg_reads`、`arg_address_taken`、`normal_returns`、`exit_writes`、`tail_targets`、`call_sites`、`byval_copy_shape`、`frame_local_aliases`、`eh_region`、`flags_cross_call` 等；02 `§4.2` 行 03（L1297）再次列为 02 消费。
  - 03 `§4.1`（L515–556）的数据模型只有 `GInsn/GBlock/GFunction/FramePlan/EhPlan`，没有 `AbiFacts` 结构或字段；03 全文检索不到 `AbiFacts`；`§4.4`（L593）反而是 03 向 02 要 `CallPlan/ArgSource/AbiVariantId`。
  - 02 `§2.4.2`（L288–289）要 03 提供 `stack_base_model`，而 05 `§3.4.1`（L254–262）说 `FramePlan` 由 05 规划、03 消费。02 要“帧模型来自 03”，03 说“FramePlan 来自 05”，形成三角缺口。
- **冲突点**：不是 ABI 判定规则本身冲突，而是 02 的生产输入接口在 03 设计里**完全没有落地**；按当前文本，02 无法从 03 取得 liveness、栈读、返回点、尾跳、byval 复制、EH region 等事实。FramePlan 的规划/消费边界也没写成一份契约。
- **建议归属/最小修改**：03 在 `§4.1` 增加构建期 `AbiFacts`（或把 `GFunction`/`GFunctionFacts` 明确承载 02 `§2.4.2` 的字段），字段/语义按 02 的清单冻结；`stack_base_model` 由 03 的帧分析结合 05 `FramePlan` 产生，03 负责把 `frame_unknown` 显式传出。02 声明消费 03 `AbiFacts`；05 声明 `FramePlan` 作为 `stack_base_model` 输入。03 `§2.8/§4.1/§4.4` 与 05 `§4.3` 需同步修改。

#### H5 — 03 与 07：`FaultSiteDesc` / `state_thunk` 接口在 03 中不存在
- **模块**：03（指令生成/状态）、07（fault/CONTEXT）、05（栈界/派生 SP）。
- **原文位置**：
  - 07 `§3.4.3`（L358–385）要求 15 个 CONTEXT 字段精确；`§4.1`（L613–629）定义 `FaultSiteDesc`（`guest_instr_ea/op_kind/access/access_size/state_fields/state_thunk_id`）与 `GuestStateSnapshot`，并写明 `state_thunk(site_id, GuestStateSnapshot*)` 由 03 填；`§4.5`（L713–715）要求 03 提供这些；`§4.6` 行 03（L727）再次列为待确认。
  - 03 `§5.2`（L630–644）只有 `guest_trap`/`guest_terminate` 与跳转表/除零等 trap 表；`§4.2`（L557–571）的 helper 清单没有 `state_thunk`；03 全文没有 `FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`。
  - 05 `§3.4.1`（L261）写“精确值由 03 的 state thunk/site 信息提供”，但 03 没有该接口。
- **冲突点**：07 的“完整集精确 CONTEXT”和“显式 fault site”完全依赖 03 的每指令状态快照；03 只定义了 trap 调用，没有定义如何恢复架构 GPR/EFLAGS/guest SP/FP。若不补，07 只能退到 Derived/Unknown（07 自己也说“做不到就标 Unknown”，但那就不是完整集精确口径）。
- **建议归属/最小修改**：03 增加 `FaultSiteDesc`（逐可能 fault 指令）与 `state_thunk`/`GuestStateSnapshot` 的生成期接口，字段按 07 的 bitmask/质量标签设计；03 产出、07 消费、05 提供栈界/派生 SP。03 `§3.2/§4.2/§5.2` 需补；05 `§4.3` 的“03 state thunk”引用才成立。若 03 决定首版不提供精确状态，必须由 07/用户明确接受“完整集只做近似 CONTEXT”，并在 07 `§3.4.3` 改为默认 Unknown，不能同时保留“完整集精确”的承诺。

#### H6 — 06 与 08：`td_equal` 被用于 catch 匹配，而 08 规定必须用 `type_match`
- **模块**：06、08。
- **原文位置**：
  - 06 `§3.2.4`（L368–377）的 `match()`：`for ct in ex.throw_info.catchable_types: if td_equal(ct.pType, handler.pType): return ct`；`§2.7`（L160–161）自己又说 `___TypeMatch` 是 `+8` 名字比较，`type_info::operator==` 是 `+9`。
  - 08 `§3.2.1`（L202–236）：`td_equal` = `type_info::operator==`（比较 `a+9`/`b+9`）；`type_match` = `___TypeMatch`（比较 `+8`，并检查 `CT.properties & 2`、`TI.attributes & 1/2` 对 `HT.adjectives` 的约束）；`§3.2.2`（L244–248）明确：06 需要 `td_name`、`td_equal`、**`type_match`**，并“06 不应把匹配简化成名字比较”。
  - 06 `§3.8`（L522–528）的接口清单也只列 `td_name`/`td_equal`，未列 `type_match`。
- **冲突点**：通用 catch 匹配在 06 当前算法中使用错误谓词；这会在有 CT/HT/TI 约束位或名字首字符差异时产生错配，且与 guest `___TypeMatch` 语义不一致。06 自己也记录了 `+8`/`+9` 差别，但算法没有落地。
- **建议归属/最小修改**：06 `§3.2.4` 的 CTA 循环改为 `rtti::type_match(handler_type_ea, ct_ea, thrown_ti_ea)`（08 提供，读 guest 数据）；`td_equal` 仅保留给 `FindHandler` 的异常规格分支/其他 `type_info::operator==` 用途；06 `§3.8/§4.6` 把 `type_match` 加入 08 接口。08 `§3.2.2` 的接口更新应被 06 显式接受。06 的 catch-all 规则（`HT.adjectives`/`EHFlags`）继续由 06 处理，不与 `type_match` 的 CT/TI 位测试混在一起。

#### H7 — 04/06/07/08/10：`FaultInfo` / `FaultRecord` / `ForeignRecord` / `GuestExceptionView` 四套互不兼容的记录
- **模块**：04（fault 分类）、06（Stage0/full fault）、07（fault 记录/搜索）、08（引用 07 的 record）、10（shim 边界）。
- **原文位置**：
  - 04 `§4.3`（L765–773）：`FaultInfo{ea, site, size, access, cls, region}`；`§4.7`（L853–860）`using FaultSink = void(*)(const FaultInfo&)` 与 `setFaultSink`，由 07 安装。
  - 06 `§4.5`（L715–728）：`FaultInfo{thread, kind, host_pc, guest_ea, access_addr, detail}`；`§3.1.2`（L286–287）`terminate_fault(const FaultInfo&)`；`§4.5`（L720–724）另有 `ForeignRecord{code, flags, nargs, address, info[2], context}`。
  - 07 `§4.1`（L635–658）：`FaultRecord{code, flags, guest_instr_ea, fault_guest_ea, number_parameters, exception_information[15], origin, site_id, host_pc, access, context_quality}`、`GuestExceptionView{code, flags, block, origin, guest_instr_ea, record}`；没有 `FaultInfo`；`§4.2`（L680–690）提供 `make_guest_exception_block`/`guest_dispatch_search`/`terminate_guest_fault`。
  - 08 `§1.2`（L39）/`§3.8`（L448）写“07 的 `ForeignRecord`/上下文”；但 `ForeignRecord` 只在 06 `§4.5` 定义。
  - 10 `§4.3`（L1101）写 07 提供 `FaultInfo`。
- **冲突点**：不是简单改名：四个结构字段集合、生命周期、线程/上下文信息、ER/CONTEXT 句柄都不同；04 的 `FaultSink` 期望 07 安装并消费，07 的设计完全没有引用 `FaultSink`/`FaultInfo`，而是自己有 `HostFaultCapture`/`FaultRecord`；06 的 `terminate_fault` 需要自己的 `FaultInfo`；10 和 08 又引用错类型。直接实现会出现多份“fault 摘要”互不兼容。
- **建议归属/最小修改**：以 07 的 `FaultRecord` 为运行时唯一记录（含 04 的 `FaultClass`/`FaultOrigin`/site 信息）；04 的 `FaultInfo` 收敛为 07 `FaultRecord` 内的分类子结构，`classifyHostFault` 填该子结构；`FaultSink` 要么删除、要么改成 `void(*)(const FaultRecord&)` 并由 07 安装/转给 Stage0；06 的 Stage0 `terminate_fault` 接受 07 的 `FaultRecord` 或其摘要（或 06 改用 `eh::stage0::terminate_guest_fault`），删除 06 自有的 `FaultInfo`；`ForeignRecord` 统一为 07 `GuestExceptionView`（或 07 提供别名/转换）；08/10 改引 07 类型。04 `§3.5/§4.7`、06 `§3.1.2/§4.5`、07 `§4.1/§4.2`、08 `§3.8`、10 `§4.3` 需同步。

#### H8 — 02 与 10：`VarArgSpan`/`AbiDesc` 与 02 的 canonical host 签名不兼容
- **模块**：02（ABI/host 签名）、10（shim 签名）、11（格式化/varargs，间接）。
- **原文位置**：
  - 02 `§3.1`（L719–721）：“不生成 host `...`、host 按值聚合参数、host 聚合返回……host 参数只用标量/指针（`u32/u64/float/double` + `g32`）”；`§2.4.6`（L468–481）guest varargs 用 `g32 arg_area`/`VarargBlock`，不是 host 结构体；`§3.2`（L766–777）`GuestCallFrame` 中 `arg_area` 是 `g32`。
  - 10 `§2.5`（L251）要求 02/03 传 `VarArgSpan`；`§3.4`（L409–413）定义 `struct VarArgSpan { g32 first_slot; u32 slot_count; }` 并按值传 `wsprintfA(g32, g32, VarArgSpan)`；`§4.1`（L883）再次定义；`§4.4`（L1113）把 `VarArgSpan` 表示/物化责任列为待确认。
  - 10 全文使用 `AbiDesc`，而 02 定义的是 `GuestAbi`/`AbiId`/`HostTypeSpec`；02 没有 `AbiDesc` 类型。
- **冲突点**：`VarArgSpan` 是一个按值传递的 host 聚合，违反 02 `§3.1` “不用 host 聚合参数”的核心 host 签名规则；如果按 10 的写法生成 wrapper，就会重新引入宿主 ABI 的聚合传递规则（虽然两端可能一致，但与 02 的可移植签名规范相悖）。`AbiDesc` 与 `GuestAbi` 的名字差异会直接导致 02/10/11/12 的生成头不一致。
- **建议归属/最小修改**：由 02 定义唯一 canonical varargs 表示：优先沿用 `g32 arg_area`（含 `first_vararg_stack_off`），或把 `VarArgSpan` 改成两个显式标量参数 `(g32 first_slot, u32 slot_count)` 并写进 `HostTypeSpec`；10 的 `wsprintfA` 按 02 的类型生成，不再自造按值结构体；11 的 `CrtAbi::VarargsGuest` 同步。`AbiDesc` 统一改名/映射为 02 的 `GuestAbi`/`AbiId`（或由 02 增加 `AbiDesc` 别名并明确字段）。10 `§2.5/§3.4/§4.1/§4.4`、11 `§3.11/§4.8`、12 生成头需统一。

#### H9 — 04 与 10：句柄表缺 `acquire/release`，`HandleKind` 也不涵盖 10 的对象种类
- **模块**：04（句柄表）、10（shim 对象）。
- **原文位置**：
  - 10 `§3.5`（L458–459）：10 需要 `Find/Window/Menu/RegistryKey` 等 `HandleKind`；若 04 不扩展，10 可在 payload 中携带 `ObjectKind`（第二层类型）。
  - 10 `§3.5`（L479–481）明确：“`acquire(handle)` 必须在 04 的表锁内取得对象引用/租约……**待 04 确认**提供 `acquire/release`；04 当前 `get()` 返回裸指针不足以在多线程下安全”；`§4.4`（L1124）再次列为 04 待确认。
  - 04 `§4.5`（L827–834）只有 `add/get/valid/close`；`§4.5` 的 `HandleKind`（L812–815）没有 `Find/Window/Menu/RegistryKey`（有 `Module`，而 10 说模块句柄不登记为 handle）；`§3.8`（L585–589）只描述 `close` 最后引用销毁，没有返回引用/租约接口。
- **冲突点**：10 的并发安全（close 与 use 并发、对象 finalize 回调）依赖 04 提供引用租约；04 当前设计明确不提供，且 10 自己在文档里承认这不够。`HandleKind` 的扩展虽可由 `ShimObject::ObjectKind` 兜底，但 04 的 `HandleEntry` 不保证 payload 的 `ObjectKind` 字段；两层的种类/销毁语义需要明确。
- **建议归属/最小修改**：04 `§4.5` 增加 `HandleRef acquire(handle)`/`release(HandleRef)`（或带代际校验的 `get_ref`），保证 `close` 与 `use` 的竞态安全；`HandleEntry` 增加 `ObjectKind` 或明确要求 payload 指向 10 的 `ShimObject`；`HandleKind` 至少补齐 `Find/Window/Menu/RegistryKey`，或正式规定 10 用 `Other` + `ShimObject::ObjectKind` 作为第二层。10 `§3.5` 改为消费 `HandleRef`；04 `§4.5/§3.8`、10 `§3.5/§4.4`、12 生成/测试同步。

#### H10 — 05/06/07/11：per-thread `EhThreadState`/`ThreadExceptionState`/PTD 存储归属不一致
- **模块**：05（线程 ctx）、06（EH 状态）、07（fault/translator 状态）、11（PTD/CRT）。
- **原文位置**：
  - 05 `§3.10`（L448–456）：06 的 `EhThreadState` 与 07 的 `ThreadExceptionState` 都放在 `GuestThreadCtx::exception_slot`（及 `module_state[06/07]`）；05 不另存 translator 真值；05 `§4.1.2`（L562–564）只有 `exception_slot`、`translator_slot`、`module_state[kThreadAuxSlots]`，没有细化 06/07 两个状态槽位。
  - 06 `§4.6` 行 05（L737）要求 05 提供 “per-thread `EhThreadState`/PTD 存储与初始化/退出”；`§4.4`（L696–710）说每线程需一份 host EH 状态，但全文没有 `EhThreadState` 结构或构造/销毁接口。
  - 07 `§3.7.1`（L535–555）把 `ThreadExceptionState` 定义为 host `thread_local`，`ptd_ea` “由 01/05/11 提供”；`§4.4`（L708）把“线程状态/PTD 的存放”列为 05 需求。
  - 11 `§3.9.1`（L791–794）明确 PTD 是 guest 对象、由 guest CRT/11 的 T 代码创建；05 `§3.9.1`（L414）说 05 不分配/不写 PTD；05 `§4.1.5`（L628）说 PTD 不是 05 的。
- **冲突点**：06 把 PTD/`EhThreadState` 存储推给 05；05 说 PTD 是 11/guest CRT 的 guest 对象、自己只给 FLS/TLS 和 `exception_slot`；07 的 `ThreadExceptionState` 是独立的 host `thread_local`，并说 `ptd_ea` 由 01/05/11 给；11 说 PTD 由 11/guest CRT 建。三份文档对“谁分配 PTD、谁存 host 异常状态、05 的 `exception_slot`/`module_state` 如何映射到 06/07 的结构”没有闭环。
- **建议归属/最小修改**：建议固定为：**PTD 对象归 11/guest CRT（guest 内存）**；05 提供每线程 `GuestThreadCtx`、`exception_slot`（明确分成 `eh_state*`、`fault_state*` 两个槽或 `module_state` 索引）和线程 init/exit hooks；06 在 05 的 `eh_state` 槽中放 `EhThreadState`/异常状态；07 在 `fault_state` 槽中放 `ThreadExceptionState`；07 的 `ptd_ea` 通过 11 的 accessor 取得，不再写“由 05 提供”；06/07 的 PTD 字段读写通过 11/07 的访问器落在 guest PTD。05 `§3.10/§4.1.2`、06 `§4.4/§4.6`、07 `§3.7.1/§4.4/§4.6`、11 `§3.9.1/§4.5` 需补齐映射表。

#### H11 — FLS 是否导出：01/05/10/11 的默认决策不一致
- **模块**：01（启动接缝）、05（TLS/FLS 服务）、10（Win32 API/profile）、11（CRT `__mtinit`/`_freefls`）。
- **原文位置**：
  - 11 `§3.9.2`（L799）：“**必须导出并真实实现 4 个 `Fls*`**”；若 10 不导出，guest `__mtinit` 走 TLS fallback，PTD 线程退出清理不再由 FLS 回调触发。
  - 05 `§8.1 U4`（L961）：主方案四个 `Fls*` 都导出并真实实现；“不导出……不建议”。
  - 10 `§3.9`（L598–600）：“FLS 必须导出（由 05/01 决定……）”；但同段又说“If profile lacks FLS (e.g., XP), catalog/`GetProcAddress` 的 `Fls*` 应为 absent → CRT 走 TLS 回退”；`§3.12`/`§8.1` 把 profile/FLS 导出面列为用户/0 待决。
  - 01 `§0 L8`（L29）：“10 若导出 `Fls*`，05/11 必须给……；若选择不导出则走 TLS 回退并登记 PTD 释放差异。启动包装只保证 `GetProcAddress(KERNEL32,"Fls*")` 的答案确定。”
  - 12 `§4.4`/`§8.1` 没有固定 FLS 导出面。
- **冲突点**：11/05 要求导出（并承担 FLS 回调/PTD 释放），10 的 XP profile 允许 absent → TLS fallback，01 只要求答案确定。若最终 profile 选 XP，11 的 `__mtinit` 行为与 11 `§3.9.2` 的“必须导出”直接相反；若选导出，10 的 profile 表/测试要覆盖 Fls*。这不是纯命名差异，是影响正常启动/线程退出清理路径的决策冲突。
- **建议归属/最小修改**：由 01/10 的 `GuestEnvProfile` 决定一个明确值（建议默认 profile 导出全部 4 个 `Fls*` 并真实实现，符合目标 Windows/11 要求）；若保留 XP/缺 FLS 选项，必须把它作为一个显式 profile 变体，并由 11/05 登记 `__mtinit` TLS fallback、`_freefls` 不执行、PTD 释放差异、12 验证矩阵。01 `L8` 改为引用 profile 字段而非“若 10 导出”；10 `§3.9` 的“必须导出”与“XP absent”不能同时作为默认；12 把 profile/FLS 作为 pin/验证字段。

#### H12 — 合成 `guest_fn32`（IAT/shim/COM 函数值）的值域与分配者：01/02/04/10 互相推
- **模块**：01（IAT 绑定）、02（函数表/合成值）、04（值域/窗口）、10（shim catalog）、12（生成物）。
- **原文位置**：
  - 01 `§0 L5`（L26）与 `§3.4`（L466–470）：构建期由 10 的 shim catalog 与 02 的 ABI/guest_fn32 合成 IAT binding；`ShimCatalog.exports` 直接带 `guest_fn32`（`§3.1` L336）。
  - 02 `§3.4.1`（L842–848）：合成 host 函数值由 01/04 分配的保留窗口；`§3.4.3`（L900）`alloc_synthetic_fn_value()` 由 01/04 提供值域/发号；`§4.2`（L1296）又把“合成函数值域由谁分配/保留”列为待确认。
  - 10 `§2.8`（L312）：`guest_fn32` 值“由 02 给出确定性值；10 catalog 收录”；`§3.2`（L370）：`02` 为每个 `ShimDecl`/COM 方法/回调原型分配确定性 `AbiId` 与 `guest_fn32`。
  - 04 `§4.10` 第 2 项（L917）向 02 要“合成 `guest_fn32` 的窗口位置与分配器”；12 `§4.3`（L550）把 `guest_fn32`/符号命名列为待确认。
- **冲突点**：值域窗口、发号器、catalog 中固化值、函数表注册的 owner 四处不同；IAT binding table（01）与 `ShimCatalog`（10）与函数表（02）若按不同规则生成，会出现槽值/表项/导出查询不一致，且 `Pin`/两端确定性无法保证。
- **建议归属/最小修改**：建议 **02 拥有函数表与合成值命名空间/分配算法**，04/01 只提供保留窗口（不与模块/堆/栈/TEB/其它区域重叠）；10 的 catalog 引用 02 分配的 `guest_fn32`/`AbiId` 而不自行发号；01 的 IAT binding 从 10 catalog + 02 表取同一值；12 生成并校验唯一性。冻结一个 API（如 `02::alloc_synthetic_fn_value` 或 `04::reserve_stub_window` + `02::register_host_function`），其余文档改为引用。01 `L5/§3.4`、02 `§3.4.1/§3.4.3`、10 `§2.8/§3.2`、04 `§4.10`、12 `§4.3` 同步。

### 1.2 中严重度（12）

| ID | 模块 | 位置/原文 | 类型/冲突点 | 建议归属/最小修改 |
|---|---|---|---|---|
| M1 | 03↔04 | 03 `§3.6`（L344–363）要求 `mem_ld8/16/32/64`、`mem_st*`、`mem_ld8v/st8v`、`mem_atomic_xadd32/xchg32/cmpxchg32/or32/and32`、`mem_copy/mem_set`；04 `§3.4`（L386–412）只给 `mem::rd*/wr*`、`volRd32/Wr32`、`atomicAdd/Xchg/Cmpxchg32/64/fence`、`copy/move/fill/compare`。 | 接口缺失：03 要的 atomic OR/AND、8/16 volatile、64 位原子加/交换、`xadd` 名称/返回形状在 04 中没有；`atomicCmpxchg32` 的 `expected&`/bool 形状与 03 的 `CmpXchg32{old,equal}` 不同。 | 04/03 冻结一份 helper 表：补齐 `atomicOr/And`、`atomicAdd64/Xchg64`、`volRd/Wr8/16`，统一 cmpxchg 返回 `old/equal` 或明确 03 按 04 形状生成；12 生成公共声明头。 |
| M2 | 04↔05 | 05 `§3.2`（L178）/`§4.3`（L713）说 04 接口返回 `{base, guard_base, top, host_base}`；04 `§4.8`（L884–886）也写“返回 base/top/host 指针”，但 `§4.2`（L716–739）`reserveRegion(const ReserveRequest&, uint32_t* base_out)` 只返回 base，`commit/protect` 也不返回 StackDesc。 | 接口缺失/契约不一致：05 需要 guard_base/top/host；04 只有 base，需推断或后算。 | 04 增加 `reserveStack`/`StackRegion` 返回结构（或明确 05 用 `base`+`size`+`host` 计算并把 guard 作为独立 `reserveRegion(kind=StackGuard)`）；`§4.2/§4.8` 与 05 `§3.2/§4.3` 对齐。 |
| M3 | 05↔10 | 05 `§3.7.2`（L311）与 `§4.2.1`（L642）说 05 解析 `lpStartAddress`（02）；10 `§3.7`（L535）说 10 只校验/解析 StartAddress（经 02）/调 05。05 `§3.7.4` 未提消息等待；10 `§4.4`（L1131）问“MsgWait…谁实现消息唤醒/线程端口”。 | 归属未定/接口缺失：`CreateThread` start 的解析与句柄创建分工相反；消息等待/线程端口没有 owner。 | 固定：10 做参数校验/错误码，05 做 02 解析+ctx/栈/句柄创建（10 返回 05 的 handle）；`MsgWaitForMultipleObjects`/线程端口由 10 的消息服务+05 线程等待协作，写入双方接口；05 `§3.7.2/§4.2.1/§4.3`、10 `§3.7/§3.8/§4.4`。 |
| M4 | 06/09/11 | 06 `§2.9`（L208）要求 `__except1/2` 保留为普通 FP 代码；09 `§3.8`（L407）M1 下“不执行；若调用 → `kTrapFpMathError`”，`§3.11`（L474）；11 `§3.10.2`（L829）“M1 不生成”；06 `§3.3.3`（L442）说 `__XcptFilter` 实现归 07/09/11；09 `§4.2`（L690）说实现/disposition 归 07/11；11 `§3.10.2`（L828）说 `__XcptFilter` T(full)；07 `§3.6`（L524）说 FP 源/disposition 待核；`___set_fpsr_sse2` 09 M1 替换、11 M1 不生成、06 per-owner 可 T。 | 真冲突/归属未定：`__except1/2` 到底保留代码还是替换/不生成；`__XcptFilter` 到底 11 T、07/09 R/实现，还是 06 调 provider；`___set_fpsr_sse2` 帧是否消失。 | 以 09 M1 为准，对不可达的 `__except1/2`/`__raise_exc*` 统一标“不生成/若直接到达则 trap”；06 `§2.9` 改为“若 11/09 不替换则保留，若替换则帧消失”并引用 09 route。`__XcptFilter` 指定唯一 owner（建议 11 T(full)+09 码表+06 调用，或 11 R+09 码表+06 调用），07 只给 record；`___set_fpsr_sse2` 由 11/09 route 决定并在 06 per-owner 表登记。 |
| M5 | 01↔06 | 01 `§4.4`（L725）问 06 “DllMain 边界异常”；01 `§5.5`（L796）说 loader 调 entry 是普通 host 调用，完整集由 06 定义是否/如何作为异常屏障；06 `§3.7/§3.9` 只写 shim/callback 边界，`§4.6` 行 01（L745）只写 AGERC EH 元数据，没有 DllMain/entry 边界策略。 | 接口缺失：`LoadLibrary`/`DllMain` 中 guest throw 的屏障/是否终止/是否吞异常没有 owner。 | 06 在 `§3.7`/`§3.9` 增加 loader entry/DllMain 边界：同线程 guest 异常可穿回 guest CRT（若 `sub_412290` 等）还是必须在 loader 边界终止；01 的 `§5.5` 引用该条；Stage0 维持 terminate。 |
| M6 | 02↔06 | 02 `§4.1`（L1215–1230）定义 `EhRef{funcinfo, handler_stubs, funclet_eas, chunk_eas}` 与 `EhFuncletDesc`；06 `§4.1`（L575–629）定义 `EhFunctionPlan`/`FuncletPlan`/`Seh4FramePlan`；02 `§4.2` 行 06（L1300）要 06 提供窗口，06 `§4.6` 行 02（L735）要 02 提供窗口。 | 归属未定/重复定义：两份 EH 窗口清单都含 chunk/funclet/handler；没有明确“发现/归属归 02、语义/出口归 06”的字段映射。 | 固定：02 负责“哪些 EA 是 handler/chunk/funclet、owner/parent/alias、非可调用范围”；06 消费并补 `role/exit/state/try` 等语义计划，不再让 02 维护 06 的语义字段；两表用 EA 关联并在 02 `§4.2`/06 `§4.6` 互相引用。 |
| M7 | 01↔02 | 01 `§4.2`（L670–677）要 `FunctionTable::declare_root`、`guest_fn32_of`、`register_runtime_target`、`AbiServices::abi_for_export`、`EntryInvoker`；02 `§3.4.3`（L892–906）提供 `register_module_functions`/`register_module_function`/`register_host_function`/`alloc_synthetic_fn_value`/`register_alias`/`mark_module_unloaded`/`lookup_fn32`，没有 `declare_root`/`register_runtime_target`。 | 接口命名/缺失：01 的根声明 API 不存在；02 的函数表注册 API 未说明如何消费 01 的 ModuleManifest/roots。01 `§4.2` 的 `register_runtime_target` 与 02 的 `register_host_function` 不同。 | 01/02 二选一：02 增加 `declare_root(FunctionRoot)` 并让 01 调用，或 01 提供 roots 表由 02 的 `register_module_functions` 消费；统一运行时注册 API 名（建议 02 的 `register_host_function`，01/10 引用）；12 生成/校验。 |
| M8 | 06/11/03/12/01 | 06 `§2.10.2`（L231–237）S0-6A/B；06 `§2` `Stage0Disposition::NormalExitSpecial`（L607–609）与 `ThrowPlan.exit_normal`（L615）；11 `§3.10.1`（L817）/`§3.8.2`（L783）用 `CrtCallOverride{call_ea=0x4123C4, stage0=NormalExitSpecial}`；03 `§3.11`（L482）只提供 stub/最小 try 钩子；12 `§3.5`（L355）表达 S0-6A/B；01 `§5.7` 只接退出接缝。 | 归属未定/命名：正常退出特判的数据表示分散在 06（Stage0Disposition/ThrowPlan）、11（CrtCallOverride）、03（hook）、12（构建分支）、01（退出接缝）。 | 固定一个数据项：06 定义 `NormalExitSpecial` call-site override（EA + owner + Stage0 disposition），11 的 `CrtCallOverride` 直接引用它，03 消费该 override 生成分支，12 验证，01 只接退出接缝；删掉重复的 `ThrowPlan.exit_normal` 或明确它只是 build 诊断。 |
| M9 | 01/06/08/11/12 | 01 `§3.1`（L301）`has_init_bad_alloc_exception` 布尔；06 `§2.10.1`（L223–225）A/B + `§4.1` `RetainStartupModel/StubStartupModel`；08 `§3.5.3`（L400–403）`startup_exception_ptr_keep`/`startup_stub`；11 `§3.8.1`（L772）T(A)/B；12 `§4.3`/`§8.1` 的构建标记。 | 命名/归属未定：同一“启动 exception_ptr 保留 vs stub”在五处各有自己的字段/枚举，默认都是 Keep，但没有单一真源；改动会不一致。 | 由 08/11 给出唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep），06 的 Stage0 disposition 和 01 的 manifest 布尔从它派生；12 生成/验证；删除重复枚举或标明映射。 |
| M10 | 08↔11 | 08 `§3.2.2`（L244–248）主方案 `type_match` helper；`§3.3.1`（L254）把 `___TypeMatch` 列为普通 guest 函数 T；11 `§3.10.2`（L823）/`§4.9` 行 08（L1182）把 `___TypeMatch` 记为 R(06/08)、不生成 guest 版本。 | 真冲突/路由：同一 `___TypeMatch` 是“翻译 guest 函数”还是“08 替换 helper”；若同时 T 和 R 会产生双实现/双语义。 | 建议：`___TypeMatch` 由 08 helper 作为 canonical，11 标 R(08)；若仍需保留 guest T 供直接调用，则 08 helper 与 guest 函数必须逐位等价并由验证夹具锁定；11/08/06 三处路由表统一。 |
| M11 | 01↔09 | 01 `§0 L9`（L30）值由 09 定；01 `§2.8`（L230）“01 给出进程级固定答案表（值来自 09）……10 的 shim 返回”；09 `§3.8`（L415）“01/10 负责 shim 入口与 CpuFeature，09 给出所需位值”；09 `§4.3`（L704）“09 的 CpuFeature 是唯一来源，01/10 只做转发”。 | 命名/归属未定：01 的“01 固定表”与 09 的“09 唯一来源”重复；值本身一致（1）。 | 09 持有 `CpuFeature` 常量与 `IsProcessorFeaturePresent(10)=1` 的唯一定义；01 只消费启动值并记录，10 的 shim 转发；01 `§2.8/§3.8` 改成“从 09 取表，不复制”。 |
| M12 | 01↔04 | 01 `§0 L4`（L25）/`§3.1`（L370）/`§3.2`（L386）说 04 预留 `module_handle_window`；01 `§4.2`（L656）`FixedGuestRange::Kind::ShimHandleWindow`；04 `§3.2`（L306–308）把系统/假模块句柄放在 `[0x80000000,0x100000000)` 系统窗口，`§3.8`（L584）说系统窗口永不映射；04 `§4.2`（L742）不变量要求所有 reserve/commit/map 区域在用户域、`[0x80000000,...)` 永不映射；04 `RegionKind`（L684–687）没有 `ShimHandleWindow`。 | 真冲突/接口缺失：01 要 04 像 region 一样预留 handle window；04 的 handle 值域在系统窗口（不可映射），`reserveRegion` 只服务用户域；没有对应的值域分配 API。 | 固定语义：guest 模块 handle = 镜像 base；shim 模块 handle 是**非映射 32 位值**，占系统窗口的独立值域，不经过 `reserveRegion`；01 `FixedGuestRange` 删除 `ShimHandleWindow` 或改为 `ValueRange`；04 提供值域保留/校验（不提交页），01/10 维护分配；04 `§3.2/§3.8/§4.2`、01 `L4/§3.1/§3.2`、10 `§3.5` 同步。 |

### 1.3 低严重度（6）

| ID | 模块 | 位置/原文 | 类型/冲突点 | 建议 |
|---|---|---|---|---|
| L1 | 05↔09 | 09 `§3.10`（L457）/`§4.3`（L708）说 M2 的 `FpEnvState` 存在 05；05 `§4.1.2`/`§4.3`/`§8.1` 没有 `FpEnvState` 字段或接口。 | 接口缺失（仅 M2 选项）：M2 选中时 05 无处存 x87 CW/MXCSR/x87 栈。 | 若 M2 保留为选项，05 在 `GuestThreadCtx` 增加 `fp_env` 槽/访问器，09 定义 init/reset；M1 下可为空；05 `§4.3/§4.5`、09 `§4.3` 补。 |
| L2 | 02/06/07/11 | 02 没有明确 `__CxxThrowException@8`（cdecl 2 参）、`_set_se_translator`（cdecl 1 参）、translator（cdecl 2 参）、UEF（stdcall 1 参）、`RaiseException`（stdcall 4 参）的 canonical ABI；06 `§4.6`（L735）向 02 要 EH runtime/translator ABI，07 `§4.6`（L727）向 02 要 translator/回调 ABI，11 `§3.11.1`（L857）给 `CrtAbi::Normal` 示例。 | 接口缺失/待确认：这些入口在 02 的函数表/ABI 表里应有明确条目；当前只散见于 11/06/07。 | 02 增加这些函数/回调的 ABI 条目（或明确“由 11 的 `CrtEntry.host_signature` 提供、02 只引用”）；06/07/11 的调用点引用同一 `AbiId`。 |
| L3 | 07/05/10 | 07 `§3.7.2`（L572）把 DShow `0x40261A` 列为 raw 线程；05 `§3.13`（L493）说 DShow 异步 pin 当前支持声明外；10 `§2.6`（L276）/`G12`（L33）说 DShow pin 仅在 `IAsyncReader::Request` 时创建且不在当前支持。 | 范围/文档漂移：07 的描述像“支持 DShow 线程”，与 D4/05/10 的声明不一致。 | 07 改为“DShow raw 线程仅在 10 的 DShow shim 调 `Request` 时存在，当前不支持/不在验收范围；若存在走通用 CreateThread，但 DShow 语义不在范围”。 |
| L4 | 03↔06 | 03 `§3.11`（L470–485）写 03 展开 `__EH_prolog3*`/`__SEH_prolog4`；03 `§4.4`（L597）问“展开由 03 还是 06 主责”；06 `§1.2`（L41）说 prologue 通用 lowering 归 03、06 给规格；06 `§2.2/§3.1` 只给识别/保弃/规格。 | 待确认/表述不统一：实际分工基本是 03 生成帧形状、06 给 plan；03 仍把它列为开放问题。 | 03 `§4.4` 改为“按 06 的 `EhEmitPlan`/prologue 规格由 03 生成帧 shape；06 负责语义/保弃”；06 `§4.6` 对应条目同步。 |
| L5 | 06↔12 | 06 `§3.1.2`（L294）说 Stage0 可保留 host 编译器 unwind info，“是否关闭 host 异常编译由 12/03 决定”；12 `§3.5`（L337–349）B8 明确 Stage0 生成 TU 关闭 host C++ EH，平台 `.pdata`/unwind 可存在但不依赖。 | 措辞/判据需对齐：不是冲突，但“关闭 host EH”与“保留 unwind info”容易被读成矛盾。 | 06 引用 12 的 `T-EH` 判据（“无 host C++ EH landing pad/异常处理器”，不是“无 unwind 表”）；12 保持 B8 注记；Stage0 S0-6B 的窄 host try 作为显式子配置。 |
| L6 | 09↔12 | 09 `§3.12`（L484）要求 `-ffp-contract=off`/`/fp:precise`；12 `§3.4.2`（L304）FP 合同表挂在“生成 TU”，`§3.4.3` 生成源；helper runtime 的编译合同在 12 `§3.7` 只笼统。 | 接口遗漏：helper/runtime 的 `double` 表达式必须同样禁止 FMA，否则 09 的 helper 语义可能被 LTO/编译收缩。 | 12 明确 FP 合同适用于生成 TU **和** 09 helper/runtime 库；`T-FP` 检查覆盖 helper 编译单元；09 `§4.3` 引用。 |

---

## 2. 命名/接口小差异（§2）

以下语义基本一致或可在不改设计的情况下统一命名；不按真冲突计。

| # | 位置 | 差异 | 建议 |
|---|---|---|---|
| N1 | 02 `§3.1/§4.1` vs 10 `§2.5/§3.4` | 02：`GuestAbi`/`AbiId`/`HostTypeSpec`；10：`AbiDesc`/`AbiId`/`AbiId`/`VarArgSpan` | 统一为 02 的 `GuestAbi`/`AbiId`/`HostTypeSpec`，或 02 提供 `AbiDesc` 别名；`VarArgSpan` 按 H8 处理。 |
| N2 | 03 `§3.6` vs 04 `§3.4` | 03：`lift_rt::mem_ld8`/`mem_st32`/`mem_copy`；04：`mem::rd8`/`wr32`/`copy` | 04 冻结最终命名并生成公共头；03 的示例改为引用 04 名字；见 M1。 |
| N3 | 03 `§3.10` vs 09 `§4.2` | 03：`x87_cmp`/`x87_sin`/`x87_to_i32`；09：`x87_cmp`/`fp_x87_sin`/`fp_to_i32_trunc` | 09/12 冻结 `lift_rt` helper 名单；03 只发调用；避免两套名称。 |
| N4 | 04 `§3.6/§4.4` vs 10 `§3.5` | 04 `HeapSet::create -> HeapHandle`、`HandleKind::Heap`；10 说句柄走 04 handle table，`HandleKind` 扩展 | 明确 `HeapHandle` 是否就是 04 `HandleTable` 的 Heap 槽；若 04 独立句柄域，10 的 `HandleTable` 不应再存一份。 |
| N5 | 05 `§3.8` vs 10 `§3.7` | 05 `WinmmFire`/`WinmmCallbackRunner::invoke(fire)`；10 `WinmmCallbackRunner::invoke(GuestCall)` | 定义共享的 `GuestCall`/`WinmmFire` 结构（字段 id/proc/user/period/msg/dw1/dw2）；05/10 用同一边界。 |
| N6 | 01 `§4.2` vs 04 `§4.2/§4.8` | 01 `reserve_fixed_ranges`/`map_guest_image`/`host_base`；04 `reserveRegion`/`commit`/`base` | 01 的固定范围批接口改成多次 `reserveRegion(fixed=true)` + `Arena::base()`/`host()`；`map_guest_image` 明确可选或由 01 用 `guest_write` 实现。 |
| N7 | 01 `§4.2` vs 02 `§3.4.3` | 01 `register_runtime_target`/`declare_root`；02 `register_host_function`/`alloc_synthetic_fn_value` | 见 M7/H12；统一 API 名。 |
| N8 | 06/07/05 vs 04 | 06 `EhThreadState`、07 `ThreadExceptionState`、05 `exception_slot`/`module_state`/`translator_slot` | 见 H10；建议在 05 `GuestThreadCtx` 明确两个槽位的类型/字段映射。 |

---

## 3. stale references（§3）

以下均为“写作时尚未产出/仍是占位”的陈述，现在被 `02`/`08`/`09`/`10`/`11`/`12` 的实际文档取代。**不直接改**，建议作者更新状态行/占位表。

| # | 位置 | 原文（要点） | 当前事实 | 建议修改 |
|---|---|---|---|---|
| S1 | `10-win32-shim.md` 头部 L13–14 | “`02`、`08`、`09`、`11`、`12` 的设计尚未产出；……一律视为**建议形状**” | `02`/`08`/`09`/`11`/`12` 均已产出 | 删除“尚未产出”，改为“本文件写作时仅见 01/03/04/05/06/07；现已对齐 02/08/09/11/12，引用其接口章；仍待确认项集中在 §4.4”。 |
| S2 | `10-win32-shim.md` `§1.3` L88；头部 L6–7 | L88 “`11` 待产出”；头部“已产出 01/04/05/06/07/03” | 11 已产出；02 也已产出 | 更新基线列表为 01–12；把“11 待产出”改为引用 `11` `§3.9/§4.5`；保留 `§1.3` 的接口约定。 |
| S3 | `12-build-validation.md` 头部 L6；`§1.5` L74–76；`§2.3` L166–167；`§4.3` L556–559；`§4.4` L571；`§8.1 U13` L858 | “`08`/`10`/`11` 尚未产出”；“08/10/11 未产出”；“08/10/11 的接口/构建需求 未产出” | 08/10/11 均已产出 | 把“未产出”改为“已产出，以下为当前接口摘要”；按 08 `§4.5`、10 `§4.3/§4.4`、11 `§4.9/§4.10` 更新占位表；删除“产出后同步”的过期表述；保留仍有实际待确认的项（如 10 的 handle acquire、11 的 `___TypeMatch` 路由）。 |
| S4 | `09-fp.md` `§3.11` L472 | “`11-crt-stl-runtime.md` 待出” | 11 已产出 | 改为引用 `11 §3.11/§3.12/§4.7`；保留“11 拥有 CrtRoute/函数体”的接口约定。 |
| S5 | `11-crt-stl-runtime.md` 头部 L8 | 基线只列“已产出的 01/03/04/05/06/07”；未列 02/08/09/10/12 | 它们均已产出（02/08/09/10/12 在本轮目录中） | 更新“已产出”列表；把 02/08/09/10/12 的接口引用改为实际章号；保留“不设计”范围声明。 |
| S6 | 任务提示“11 说 02/09 尚不存在” | 在 `11` 当前正文中**未找到**该原句；最接近的是头部基线只列 01/03/04/05/06/07（见 S5） | 02/09 均已产出 | 若作者原稿有“02/09 未产出”的独立段，按 S5 删除；当前正文无需为一句不存在的原句做额外修改。 |

**额外核对（不是 stale）**：`02 §6.3`（L1502）的“真 MSVC/clang-cl Windows 上尚未测过”是实验状态，不是文档缺失；`04 §8.1` 的“win64 W1 尚未复跑”也是实验状态；`05 §8.1 U1` 的“W1–W12 全部未运行”是实测状态。它们应保留为未验证状态，不要误删。

---

## 4. decisions 对齐（§4）

### 4.1 直接违反/含糊

| 决定 | 结论 | 证据/说明 |
|---|---|---|
| **D1 平台同等** | **通过** | 01–12 均声明 win x64/macOS arm64 同等；12 的“MSVC 参考档”是工具链选择，不是平台优先级；05/07/12 保留 W1–W17/P0 两端验证。 |
| **D2 shim 不透传** | **通过** | 01 不调用宿主 `LoadLibrary`/版本 API；04 只用宿主 facility 做 I/O/映射；10 `G1/§3.10`；12 `T-SOURCE`；未见设计层面违反。 |
| **D3 RTTI 直接支持** | **通过** | 08 T 路线；06/11 接受；12 默认关 host RTTI；未见违反。 |
| **D4 线程范围（DSound+WinMM）** | **通过，带 L3 范围漂移** | 05 `§3.13` 明确 DShow 异步 pin 在支持声明外；10 `G12/§2.6` 不调 DShow `Request`；07 `§3.7.2` 仍把 DShow raw 线程列入说明，见 L3。WinMM 回调栈 05/10 一致。 |
| **D5 标准 x86 ABI + 特判** | **通过** | 02 `§2.4` 以标准 x86 基线 + 机器证据；10 `§2.5` 不抄 `.c`；09/11 只给 helper 特判；未见以 `.c`/IDA 为真源的违反。 |
| **D6 无 oracle/不作完全一致状态比较** | **通过** | 01–12 都写“不设独立 oracle/存档已知路径/不做完全一致比较”；03 的探针明确不是 oracle；12 的 KnownPath 不默认 CTest。 |
| **D7 IAT 编译期已知** | **通过（H12 是实现归属，不是口径违反）** | 01 `L5/§3.4`、02 `§2.6/§3.4`、10 `G2`、12 都按编译期绑定；运行时只留动态目标。H12 的合成值发号/窗口归属需在实现层冻结。 |
| **D8 EFLAGS 跨函数 helper 内部** | **通过** | 02 `§2.4.6/§2.4.8`、03 `§3.5`（跨函数 flags 不进入业务 ABI）、09/11 的 helper 注释/替换；未见把 `__CIsqrt` ZF 当业务 ABI 的设计。 |
| **D9 FP 口径（M1/UB/PC/IsProcessorFeaturePresent）** | **通过，带 M11 归属含糊** | 09 M1 主设计、`IsProcessorFeaturePresent(10)=1`、`x87→double`、UB 可自定义；03/11/12 采用。01 的“01 固定表”与 09 的“09 唯一来源”是归属重复（M11），值本身一致。 |
| **D10 旧实现复用但不继承旧假设** | **通过（文档状态除外）** | 01–12 均有“不继承旧假设”章；未见以旧 AOT 的 `%st`/canonical/派发表作为新前提；04 对 `GlobalAlloc MOVEABLE` 的 fixed 简化是显式重论证。S1–S5 的“尚未产出”是文档状态，不是设计前提。 |
| **D11 x87→double** | **通过** | 09 `§0/§3.5/§3.10`；03 `§3.10`；11 `§3.7`；12 `B7`；一致。 |
| **D12 真线程** | **通过** | 05 `§1.4/§3.7`；10 `G8/§3.8`；04 `§3.10` 内部锁；未见 GIL/单令牌作为实现前提。 |
| **D13 AGERC 延后、不能默认纯 stub** | **通过，带 H3** | 01 `§1.3/§3.2` 保留 AGERC 装载/导出/反向回调/资源，不默认纯 stub；06/07/08 明确本轮延后；11 拒绝无 manifest 的 AGERC 为 T；但 04/02/08 的“可重定位”与 01 固定基址冲突（H3）。 |

### 4.2 含糊/需要明确措辞

1. **D9 的表归属**：01 说“01 给出进程级固定答案表（值来自 09）”，09 说“09 的 `CpuFeature` 是唯一来源”。建议统一为 09 定义值/表、01 仅消费、10 转发；见 M11。
2. **D4 的 DShow**：07 的 raw 线程列表含 DShow，但 05/10 的当前支持声明不含 DShow 异步 pin；建议 07 加“条件/不在当前范围”；见 L3。
3. **D10 的旧实现引用**：09 `§3.11`（L472）引用“11 待出”和 10/12 的“尚未产出”属于过期文档状态；不影响 D10 的设计结论，但会误导复用评估的“当前接口”判断；见 §3。

---

## 5. Stage 0 与完整集跨模块一致性（§5）

### 5.1 正常退出 S0-6 是否被 06/01/12 一致地当作接口

- **06**：`§2.10.2`（L231–237）给出 S0-6A（接受 abort）与 S0-6B（特判/最小 host try）；`§2` `Stage0Disposition::NormalExitSpecial`、`ThrowPlan.exit_normal` 记录了数据形态；`§3.1.1`（L265）生成规则也写了 S0-6A/B。
- **01**：`§0 L11`（L32）说 `Command_Exit_Exception` 的 throw/catch 在 `sub_412290`，本模块只定义退出接缝、不替 06 裁决；`§5.7`（L817–820）说若 S0-6B 走正常接缝，01 的 loader 不改。
- **12**：`§3.5`（L355）明确要求两种构建都能表达/验证 S0-6A/B；Stage0 默认不生成 host EH，S0-6B 作为显式窄 EH 子配置。
- **11**：`§3.10.1`（L817）用 `CrtCallOverride{call_ea=0x4123C4, stage0=NormalExitSpecial}`；`§3.8.2`（L783）说 11 不决定 S0-6，`__CxxThrowException` 函数级 R(06) 覆盖所有 call 点。
- **03**：`§3.11`（L482）只提供 stub/最小 host try 的生成形状钩子；`§8.2` 把 S0-6 列为未决。
- **判断**：06/01/12 在“S0-6 是 06 的裁决、01 只接退出、12 建两种模式”上一致；但 11 的 `CrtCallOverride`、06 的 `Stage0Disposition`/`ThrowPlan.exit_normal`、03 的 hook 与 12 的 S0-6A/B 不是同一数据模型（M8）。**需要统一**：以 06 的 call-site override 为唯一数据真源，11/03/12 消费；01 不需重复。

### 5.2 SEH4 cleanup / 正常帧保留

- **一致**：06 `§2.9`（L206）把 27/38 函数内 33 个 filter=0 cleanup 直接 call 归为 `KeepNormal`；03 `§3.11`（L483）说“保留 cleanup 代码与正常路径直接调用”；11 `§3.10.3`（L838）说“Stage 0 保留 owner 正常帧/清理，33 个直接 call 不能删”；01 `§5.6` 说正常帧 lowering 同一；12 `§3.5` 表“正常帧/清理保留”。**通过**。
- **需要留意**：06 `§3.1`/`§3.11` 的 cleanup 保留与 03 `§3.11` 的生成职责可能重复（03 说 03 生成、06 给 plan/保弃）；见 L4；这不是清理是否保留的冲突，而是“谁生成”的接口确认。

### 5.3 启动 `_InitBadAllocException` / `__ExceptionPtr`

- **一致**：01 `§3.1`（L301）`has_init_bad_alloc_exception` 标记；06 `§2.10.1`（L219–226）默认 A 保留、B stub；08 `§3.5.3`（L398–406）默认 Keep；11 `§3.8.1`（L772）T(A)；04 提供 guest 堆；12 生成标记/验证。默认 Keep 是共同主方案。**通过（有 M9 表示差异）**：五处各自用 bool/enum/route 表示，需统一字段；若 01 只标记“存在”而 06/08/11 选 Stub，01 的 `has_init_bad_alloc_exception` 不能单独决定是否构建；建议 08/11 的 route 生成 01 标记与 12 校验。

### 5.4 Stage 0 无 host EH 表 vs 06/07 完整接口

- **12** `B8`/`§3.4.2`/`§3.5`：Stage0 生成 TU 关闭 host C++ EH（`-fno-exceptions`/不启用 `/EH*`），不生成 guest landing pad/catch/cleanup；Full 需要 host unwind/异常表；`T-EH` 判据是“无 host C++ EH landing pad/异常处理器”，不是“无 `.pdata`/unwind 表”（`§3.5` L348）。
- **06** `§3.1.2`（L294）说 Stage0 可保留 host 编译器 unwind info，“是否关闭 host 异常编译由 12/03 决定”；`§3.6`（L493–500）说 Full 需要 host C++ 异常；`§3.1` Stage0 不生成 try/catch。**与 12 实质一致**，只是 06 的“可保留”易被误解；见 L5，建议 06 引用 12 `T-EH` 判据。
- **07** `§3.8` Stage0 只做最小 fault 捕获/终止，不建异常块池/translator/SEH4 搜索；Full 才搜索/展开。**一致**。
- **05** `§3.3.2/§3.6` 要求线程入口/切换边界 catch 后 terminate；在 Stage0 生成 TU 无 host EH 时，生成函数不抛 guest 异常，边界 catch 只在 runtime/shim 层捕获 host 内部异常；需明确“生成 TU 关闭 EH”不等于“runtime/shim 不保有边界 catch”，且 runtime/shim 的边界 catch 不能把 host 异常变成 guest catch。12 `§3.5` 的“生成 guest TU”与 05/07 的边界 catch 需在构建合同里分 TU 说明。**建议补一句到 12 `§3.5`/05 `§3.3.2`**，不是当前硬冲突。
- **07** `§4.6` 的完整集 `raise_foreign`/搜索接口与 06 的 H1 冲突不因 Stage0 解决；Stage0 不启用它，所以 Stage0 本身可用；完整集必须按 H1 冻结。

### 5.5 `-ffp-contract` / host EH 编译设置

- 09 `§3.12`（L484）/12 `§3.4.2`（L304）/03 `§3.12`（L499–505）/11 `§3.11`：`-ffp-contract=off`、禁 fast-math、无 host `long double`、无 intrinsics 进生成源；Stage0/Full host EH flags 在 12 `§3.4.2/B8`。**一致**。
- **需要统一**：12 的 FP 合同表主要写“生成 TU”，但 09 的 `MathEntry`/helper 实现、runtime 库中的 `double` 表达式也必须在相同 FP 合同下编译（L6）；12 应把 `-ffp-contract=off`/`/fp:precise` 的适用范围扩到 helper/runtime，或明确 `T-FP` 检查覆盖这些目标。否则 09 的“helper 语义”可能在 runtime 中被 FMA 收缩。

### 5.6 其他 Stage0 交叉项

- **Stage0 `__CxxThrowException`**：06 `§3.1.1`（L260）函数体 terminate 桩；11 `§3.10.1`（L815）函数级 R(06) 的 Stage0 入口是 06 terminate；02 `§3.8`（L1027–1031）不把 EH chunk 当正常入口；03 `§3.11`（L478）throw 桩。**一致**。
- **Stage0 正常 RTTI/stdio/locale**：08 `§3.3/§5.2` 成功路径 T，失败 throw→terminate；11 `§5.3.1` 明确保留 `_setlocale`/`_printf`/`_fflush` 等；06 `§2.9` 保留正常帧/cleanup；12 `§3.5` 保留正常帧。**一致**；但 09/11 对 `__except1/2`/`___set_fpsr_sse2` 的“不生成”与 06 的“保留”见 M4，需在 Stage0 清单里逐项标 `KeepNormal`/`NotGenerated`/`TrapIfReached`，否则 03 的 `eh_plan_mismatch` 可能误报。
- **Stage0 `_set_se_translator`/`_set_new_handler`**：05 `§3.10` 说只写 guest PTD、无消费者；06 `§2.9` 保留 guest 函数；11 `§3.9.2` T(A)；07 `§3.8` 不初始化 translator。**一致**。
- **Stage0 线程边界**：05 `§3.12` 说线程核心状态做、异常槽留空；06/07 只接终止；12 `§3.5`；**一致**，但 H10 的槽位/PTD 归属仍需在 05/06/07/11 冻结，否则 Stage0 的“异常槽留空”与 05 `exception_slot` 的分配会含糊。

---

## 6. 通过项 / 无需修改项（§6）

以下经核对未发现跨模块冲突，建议保留：

1. **4G arena 基本约束**：04 `§3.1`（4 GiB 对齐/≥4 GiB、基址运行期候选、不硬编码）与 01 `L3/§3.2`、05 `§3.2`、12 `§3.6` 一致；01 先 reserve 模块范围再建堆/栈/TEB，04 `§3.2/§4.8` 接受。
2. **静态 IAT 编译期绑定**：01 `L5/§3.4`、02 `§2.6/§3.4.3`、10 `G2/§2.8`、12 `§2.2` 都按“构建期绑定 + 运行期只写槽/查表”；无运行时重新读 hint/name 的设计。
3. **shim 是 host call、不是 guest 栈读取**：02 `§3.1/§3.6`、10 `G3/§2.5`、03 `§3.8` 一致；旧 `ShimCall`/`take_control` 明确排除。
4. **EH chunk/funclet/handler 非正常入口**：02 `§2.3 R-2/R-3`（L211–225）、`§3.8`（L1027–1031）与 06 `§2.5/§4.6`（L136–145、L735）一致；`0x4F1290`/共享 handler 不当正常函数；`ret n` 在 handler 内不算调用约定。
5. **FramePlan/DynamicStack 主方案一致**：03 `§3.9/§4.2`（L432–453、L561–563）与 05 `§3.4.1/§4.1.1`（L250–262、L528–536）一致采用 05 的 `FramePlan` + `DynamicStack`/`frame_alloca`/`frame_restore`；05 `U12` 明确与 `special-stack-forms` 的 host alloca 建议不一致并选择选项 A；03 禁止 host alloca/VLA，二者一致。
6. **SEH4 正常帧/共享 cleanup 保留**：03 `§3.11`（L483）、06 `§2.9`（L206）、11 `§3.10.3`（L838）、12 `§3.5`（L339）一致；33 个直接 cleanup call 不能删。
7. **保护页/guard/预提交**：04 `§3.3`（L357–368）与 05 `§3.2`（L178–189）一致：guard 必须真实 NOACCESS、usable 预提交、不自动增长、栈溢出 terminate；05 不依赖 OS 自动增长。
8. **allocator 的 T/R 分工**：04 `§3.6`（L544–552）与 11 `§0.2 C1/C6/C7`、`§5.3.1`（L1288）一致：`malloc/new/operator new` 默认 T（guest 代码走 HeapAlloc/HeapFree），R 只走 04 `HeapSet`；04 不抛 host `std::bad_alloc`，11/06 负责 guest 异常对象。
9. **Stage0 terminate 与完整集分离**：06 `§3.1`/`§5.2`、07 `§3.8`、03 `§3.11`、12 `B8/§3.5` 一致：Stage0 不建 translator/异常池/SEH4 搜索；full 才做；12 不把 Stage0 产物标 Full。
10. **RTTI / exception_ptr 默认策略**：08 `§3.3.1/§3.5.3`（主 T、Keep）、11 `§3.8.1/§3.10.2`（T/A）、06 `§2.10.1`（Keep 默认）、12（host RTTI off）一致；`current_exception` 默认 N/gate 在 08 `§3.6`，06 `§3.5`/07 不强制支持，正常 MPG 不进入；无静默返回空的设计。
11. **FP M1 与编译合同**：03 `§3.10/§3.12`、09 `§3.1–§3.12`、11 `§3.7`、12 `B7/§3.4.2` 一致：x87→double、无 per-thread CW/MXCSR、47/3/`__ftol2*` 分类、FMA 禁用、无 host long double；09 的 `IsProcessorFeaturePresent(10)=1` 值本身与 01/10 的“值来自 09”一致（归属见 M11）。
12. **Win32 不 passthrough**：10 `G1/§3.10`、01 `§3.2/§3.9`、04 `§3.6`、12 `T-SOURCE`、11 `§3.3.4` 一致；01/10 的 module/VFS/资源/版本路径不调用宿主 32 位 API。
13. **SEH4 owner 默认 T**：11 `§3.10.3`（L836–840）与 06 `§3.3.1`（默认 T，per-owner 由 11 决定）一致；不把 SEH4 当“全部替换”；`__CxxThrowException` 函数级 R(06) 一致。
14. **旧假设排除**：01–12 均有“不继承”章/表，明确排除 `%st`/canonical、入口派发表、`Conv` 三值、`ShimCall` 读 guest 栈、`GuestCallStack`/`take_control`、旧 `GuestLayout` 固定地址/假句柄/旧 TLS 共享；未发现以旧实现推导新需求的段落。
15. **D6 验证口径**：各模块的探针/已知路径方案均声明不把探针当 oracle、不做 bit-identical/全状态比较；04/05/06/07/08/09/10/11/12 的验证章一致（03 的局部公式探针也明确不是整机 oracle）。

---

## 7. 待其他模块确认清单的建议（合并/去重/归属）（§7）

当前 01–12 的 `待其他模块确认` 表大量互相引用同一问题；建议**合并为以下 12 个 canonical 项**，每项只在一处给 owner/字段，其它文档引用而非复述：

| 合并项 | owner / 消费者 | 合并来源（当前重复处） | 建议 |
|---|---|---|---|
| P1 EH/fault 搜索与异常记录 | 06/07；消费 08/10/12 | 06 `§4.6`、07 `§4.3/§4.7`、08 `§3.7/§3.8`、10 `§4.4` | 只保留 07 的 `FaultRecord` + 06/07 的 `GuestFrameDesc`/`search`/`throw_selected` 一套；H1/H7 一并冻结。 |
| P2 ABI facts / fault site state | 03；消费 02/05/07 | 02 `§4.2.1`、03 `§4.4`、05 `§4.5`、07 `§4.5` | 03 增加 `AbiFacts`、`FaultSiteDesc`、`state_thunk`；02/05/07 只引 03 章；H4/H5。 |
| P3 启动环境 TEB/PEB/FS/GS | 01/05；消费 07 | 01 `§4.3/§4.4`、05 `§4.5.12`、07 `§4.4` | 01 定 PEB/段常量，05 定 TEB/ctx；FS/GS 不提供；H2。 |
| P4 模块基址/重定位/handle window | 01/04；消费 02/08/10/12 | 01 `L2/§4.4`、04 `§3.2/§3.9/§4.10`、02 `§4.2`、08 `§4.5`、12 `§4.3` | 固定基址；04/02/08 删“可重定位”；handle window 改为非映射值域；H3/M12。 |
| P5 线程/TLS/FLS/PTD/异常状态 | 05/11；消费 06/07/08 | 05 `§4.5`、06 `§4.6`、07 `§4.4/§4.6`、11 `§4.9/§4.10` | PTD 归 11/guest CRT；05 给 FLS/TLS/ctx/槽；06/07 的 host 状态不推给 05；H10。 |
| P6 FLS 导出面 | 01/10；消费 05/11/12 | 01 `L8/§4.4`、05 `U4`、10 `§3.9/§8.1`、11 `§3.9.2` | 默认导出 4 个 Fls*；XP profile 作为显式例外；H11。 |
| P7 合成函数值/函数表/根 | 02；消费 01/04/10/12 | 01 `§4.2/§4.4`、02 `§4.2.1`、10 `§4.4`、04 `§4.10`、12 `§4.3` | 02 发号/表；04/01 窗口；10 catalog 引用；统一 `declare_root`/`register_*`；H12/M7。 |
| P8 shim host 签名/varargs | 02/10；消费 11/12 | 02 `§4.2.1`、10 `§2.5/§3.4/§4.4`、11 `§4.8/§4.10` | 冻结 `GuestAbi` + `g32 arg_area` 或两标量；统一 `AbiDesc` 名；H8/N1。 |
| P9 句柄表/对象种类 | 04/10 | 04 `§4.5/§4.10`、10 `§3.5/§4.4` | 04 加 `acquire/release`；HandleKind/ObjectKind 明确；H9。 |
| P10 Stage0 正常退出/启动 exception_ptr | 06/11；消费 01/03/08/12 | 06 `§2.10`、11 `§3.8/§3.10`、01 `§4.4`、08 `§3.5.3`、12 `§3.5` | 统一 S0-6 call-site override 和 `StartupExceptionPtrRoute`；M8/M9。 |
| P11 FP/EH owner routes（`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2`/`___TypeMatch`） | 06/09/11；消费 07/08 | 06 `§4.6`、09 `§4.4`、11 `§4.10`、07 `§4.6`、08 `§4.6` | 逐符号定 T/R/A + owner；06/08 的 type_match 路由一并；M4/M10。 |
| P12 CreateThread/消息等待/线程 API | 05/10；消费 01/06/07/12 | 05 `§4.5`、10 `§4.4`、01 `§4.4`、07 `§4.4` | 定 10 校验/05 解析+建 ctx；补 MsgWait 消息等待/线程端口 owner；M3。 |

**去重原则**：同一问题的“谁定义字段/谁消费/谁验证”只写一次；其它文档的 `待确认` 改为“见 Pn（owner 文档 §x）”；避免 05/06/07/11 各自维护一份 PTD 表、04/06/07/10 各自维护一份 fault 记录、01/02/04/10 各自维护一份 `guest_fn32` 值域说明。

---

## 8. 复核方法与引用（§8）

### 8.1 已读范围

- `README.md`（模块索引/接口/固定口径）、`../2026-12-17-lift-verification/decisions.md`、`summary.md`（含 §7/§7.1 Stage0 与成本）。
- `01-loader-modules-startup.md`：`§0 L1–L11`、`§1.3/§1.4`、`§2.2–§2.10`、`§3.1/§3.2/§3.4/§3.5/§3.6/§3.8`、`§4.1–§4.4`、`§5.1–§5.8`、`§7.1/§7.2`、`§8.1–§8.5`。
- `02-function-abi.md`：`§1.2/§1.3`、`§2.2.3/§2.3/§2.4.1–§2.4.9`、`§3.1–§3.8`、`§4.1/§4.2`、`§5.1–§5.4`、`§6/§7.2/§8`。
- `03-instruction-codegen.md`：`§0/§1.3/§1.4`、`§2.8`、`§3.1–§3.13`、`§4.1–§4.4`、`§5.1–§5.6`、`§7.1–§7.3`、`§8.1–§8.5`。
- `04-memory-arena.md`：`§0/§1.3/§1.4`、`§3.1–§3.10`、`§4.1–§4.10`、`§5.1–§5.3`、`§7.1/§7.2`、`§8.1–§8.3`。
- `05-stack-threads-tls.md`：`§1.3/§1.4`、`§3.1–§3.13`、`§4.1–§4.5`、`§5.1–§5.4`、`§7.1/§7.2`、`§8.1/§8.3`、`§8.5`。
- `06-eh-seh.md`：`§1.2/§1.3`、`§2.1–§2.11`、`§3.1–§3.10`、`§4.1–§4.6`、`§5.1–§5.4`、`§8.1–§8.5`。
- `07-fault-bridge.md`：`§1.4`、`§2.3`、`§3.3–§3.9`、`§4.1–§4.7`、`§8.3`；`08-rtti-exceptionptr.md`：`§1.2/§1.3`、`§3.1–§3.10`、`§4.2–§4.6`、`§5.4`、`§8.4`；`09-fp.md`：`§0/§1.2/§3.7–§3.12`、`§4.2/§4.3`、`§5`、`§8.4`；`10-win32-shim.md`：`§0/§1.1/§1.3/§1.4`、`§2.5–§2.9`、`§3.2/§3.5/§3.7–§3.9`、`§4.1/§4.3/§4.4`、`§8.4`；`11-crt-stl-runtime.md`：`§0.2/§0.3`、`§1.3/§1.4`、`§3.7–§3.12`、`§4.9/§4.10`、`§5.3`、`§8.4`；`12-build-validation.md`：`§0/§1.5`、`§2`、`§3.4/§3.5`、`§4.3/§4.4`、`§5.3`、`§8.1/§8.4`。
- 用 `rg` 检索了 `尚未|未产出|待出|待写|未设计`、`FaultInfo|FaultRecord|ForeignRecord|FaultSink`、`AbiFacts|state_thunk|FaultSiteDesc`、`VarArgSpan|AbiDesc`、`Seh4|EH chunk|funclet` 等交叉引用。

### 8.2 复核边界

- **没有**改任何模块设计、归档、方案、代码、语料、构建产物；**没有**跑构建/测试/CTest/mutation；**没有**起子代理。
- 本报告是“设计文本一致性”复核，不是实现/运行验证；所有 `[待核]` 实验项（win64 W1–W17、P0、FMA、macOS 同栈等）仍保持未验证状态。
- 起始工作树已有：`M docs/05-redesign/2026-12-17-lift-verification/fp-persistent.md`、`M docs/05-redesign/README.md`（非本报告改动）；模块目录此前为未跟踪。收口时仅新增本文件 `review-a.md`。

### 8.3 关键引用文件

- `../2026-12-17-lift-verification/decisions.md`（D1–D13）。
- `../2026-12-17-lift-verification/summary.md`（§0.1、§7/§7.1）。
- `01`–`12` 模块设计文档（引用已在上文各条给出节号/行号）。
