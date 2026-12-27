# SEH/EH 识别方案（design）

- 工作树 / 基线：`E:\Projects\amayui-re`（main），HEAD `a1fef4a9`。
- 日期：2026-12-28。
- 性质：只读设计；设计/取证期间不修改 tracked 代码或数据、不 build、不 commit（本次落档 `docs` 与本文件除外）。现状读数与证据见同目录 `survey.md`。
- 已裁决前提（不重新裁决）：**不支持异常**；SEH/EH 触发点直接 abort（响亮失败）；对相关函数只有两类处置：**host override** 或**直接不生成**；识别器必须理解 thunk 边界，且不能让“含 SEH/EH 序言但正常路径可解析”的函数整体降级为 manual 级联。
- 落档：本文件由 `.tmp/seh-recognition/design.md` 迁入 `docs/05-redesign/2026-12-28-seh-recognition/`（2026-12-28）。证据快照基线 `a1fef4a9`；落档时 main HEAD 为 `72ea8fd8`（`fix(age-engine): define static 8/16-bit shift flags in body emitter`），本文件**未**针对该提交重新生成/复核读数。
- 父级裁决：见 §0；本文件其余章节若与 §0 冲突，以 §0 为准。

## 0. 父级裁决（2026-12-28，定稿；不再改口径）

1. **机制**：新增显式 EA 冻结表 `abi/eh-runtime.tsv`（`class` + `disposition = host_override | not_generated`）+ 新 `EmitStatus::NotGenerated`；**不**按符号名/`.lst` 文本猜；普通函数（含 EH prolog/epilog/funclet）不得被整体归类为 EH 运行时。
2. **范围**：初版表 = `survey.md` §1.1 的 **52 个 EA**（P0 10 已 host + P1 12 + P2 19 + `sub_4137D1` 1 + Other 10）。后续可把 0 行 EH 运行时触发原语（`_CxxThrowException`、`___InternalCxxFrameHandler` 等）纳入同一张表，统一走 trigger 规则；纳入时 `disposition` 只能两类，且不增加 manual 行。
3. **调用/尾跳到表内 `host_override` 目标**：在 ABI 门/参数匹配前直接发射 noreturn `rt::seh_unimplemented` abort；不进 callee ABI 检查，不产 `call_args_unconsumed`/`push_surplus`/`callee_abi_unsupported`。**不**为 `__local_unwind2/4` 等补 confirmed ABI 来绕过；若未来补，必须有独立字节级证据。
4. **5 个碎片**：按 `not_generated` 处理（不生成 body/原型/派发项/manual 行）；若被已生成代码直接引用，build 期 **exit 2**（源侧是已知 EH 运行时也可改发 abort，但二选一必须显式）。
5. **可达 handler/funclet 块**：升级为结构化 `rt::seh_unimplemented` abort（不得继续按普通代码 lowering，也不得静默忽略）。
6. **`_CxxThrowException`**：本轮可保持现状（经 `shim_RaiseException` abort），但纳入表后的目标是直接 abort stub；**`__call_reportfault` 的 host stub 直接 abort**。
7. **其余真正未决/待核项**：P2 19 vs 18 的计数差、`sub_4E7039` 等具体成员确认、是否做通用 thunk→owner 机制、生成物 diff 实测。这些保留为本文档的 `[待核]`/后续项；不自行拍板新语义。

## 1. 目标与不变量

1. 只有**显式 EA 集合 + 精确结构信号**能决定“这是 EH 运行时/不能生成的东西”。禁止按符号名或 `.lst` 文本猜；禁止“含 `fs:[0]`/EH 指令就整函数归 EH”。
2. 含 EH/SEH prolog/epilog、正常路径可解析的函数（如 `sub_401100`，以及 147 个 prolog-helper 入口中的 132 个 auto 函数）继续走正常 emit；只剥离已识别的前后缀/死 handler 块，不改变正常路径 ABI。
3. 任何**直接 call / tail-jmp 到 EH 运行时目标**都在 lowering 变成 noreturn 的响亮失败，不进入普通 guest 调用门；不依赖 callee ABI 是否可靠。
4. 不在生成的代码里留下“指向缺失符号”的引用；缺 host 实现 / 缺 ABI / 冲突 / 未知形态一律 fail-closed（build 期 exit 2 或运行期 abort）。
5. 本轮不改变“异常分发/展开不支持”的语义：不解析 funcinfo/scope 表去恢复 handler；不调用 `RtlUnwind`/`RaiseException` 的 guest 语义；已有 import shim 的 abort 行为保持不变。

## 2. 分类器设计

### 2.1 数据：冻结 EA 表（`abi/eh-runtime.tsv`，父级裁决 §0.1）

不要新增按符号名的过滤表。新增一个 EA 锚定的冻结 TSV（格式与 `abi/` 其他文件一致，严格解析、注释/空行、无静默跳过）：

```
EH<TAB>ea<TAB>class<TAB>disposition<TAB>note
```

- `class` ∈ `seh_prolog_helper`, `seh_epilog_helper`, `eh_prolog_helper`, `eh_epilog_helper`, `seh_unwind_helper`, `eh_unwind_helper`, `cxx_handler`, `exception_ptr`, `alloca_probe`, `seh_misc`, `epilog_fragment`, `continuation_thunk`, `label_chunk`, `continuation_stub`, `throw_trigger`。
- `disposition` ∈ **`host_override` | `not_generated`**（与既定两类一致）。
- 初版内容按父级裁决 = `survey.md` §1.1 的 **52 个 EA**（P0/P1/P2/Other），按 class 标注。后续可把 0 行的 EH 运行时触发原语（`_CxxThrowException`、`___InternalCxxFrameHandler` 等）纳入同一张表，统一走 trigger 规则；纳入时 `disposition` 只能两类，且不增加 manual 行（§0.2）。
- 这是一张**冻结输入**，不是生成物；改它要显式改数据文件。`groups.tsv` 不因此改动。

### 2.2 阶段与落点

在 `apps/age-engine/tests/body_emit_gen.cpp` 的 pass 1（ranges/extent）之前加入一个**EH plan 预处理**：

1. 读入 `eh-runtime.tsv`，校验：
   - 每个 EA 唯一、非零、32 位；每个 EA 在 `groups.tsv` 中存在；
   - `host_override` 的每个 EA 在 `host-overrides.tsv` 中存在 `HOST` 记录；反过来，凡 `reason=crt_eh_runtime` 的 `HOST` 记录都必须在本表有对应 EA（其他 reason 的 host override——如 `crt_memory`/`crt_math`——不属于这张 EH 表，不做双向检查）；`not_generated` 的 EA 不得有 HOST 记录；表内两种 disposition 都不得与 `manual-overrides.tsv` 的 `DENY` 同用（沿用 driver 现有的冲突检查，见 `body_emit_gen.cpp` 943–951 行）。
2. 产出一张 `EhPlan`（`codegen/emit/eh_plan.{h,cpp}` 或 `analysis/eh_classification.{h,cpp}`）：EA → {class, disposition, note}。同时提供 `is_trigger(ea)`（`host_override` 的运行时本体）和 `is_forbidden(ea)`（`not_generated` 的碎片）。
3. 把 plan 以排序 span 传入 `EmitInput` / `EmitIndex`（见 §2.4）；把 `not_generated` 组在 pass 1 生成 `Prepared` 时打标，pass 2 不调用 `emit_function`，不生成定义/原型/派发表项/part 条目。
4. **不要**把 `FunctionExtent` 输入成“全表切段”而影响普通函数；thunk 边界用 driver 的前置识别 + 归属表处理（§4.1），只在需要时把 `not_generated` 的组删掉。

### 2.3 输入信号与判定顺序

分类器按以下固定顺序判定（先命中先返回；每一步都可机械证伪）：

- **R1（显式表命中）**：`ea ∈ eh-runtime.tsv` → 采用表中的 `disposition`。不再读函数体决定是否 manual。
  - `host_override`：body 由 host stub 提供；本组不 emit。
  - `not_generated`：本组不是可生成函数；不 emit，不生成原型/派发表项。
- **R2（结构上属于 helper 入口/尾部的正常函数）**：不因为 prologue/epilogue 使用 EH helper 就把函数归入 R1；继续走 `detect_frame`（`body_abi.cpp` 430–500 行）+ `lower.cpp` 的 `is_seh_prolog4_entry` / `is_eh_prolog3_entry` / `is_seh_epilog4_tail` / `is_eh_epilog3_tail`。这三类入口/尾部形状是现有的可证伪信号：
  - `push imm(8/32); push imm32; call 0x004F1230`；
  - `push imm(8/32); mov eax, imm32; call {0x4EFA56,0x4EFA89,0x4EFABF,0x4EFAF5}`；
  - `call {0x4F1275,0x4EFB2E,0x4EFB42,0x4EFB51}; ret/ret imm`，且 call 与 ret 紧邻。
  - 不匹配时保持现有 fail-closed 行为（局部 manual / 调用门），不“猜成 prologue”。
- **R3（continuation/标签碎片）**：当组不在表内但满足以下结构时，作为“候选非函数入口”上报（是否纳入 `not_generated` 需要表显式确认，避免扩大范围）：
  - `kind=label` 且其 EA 紧接在某个 EH 运行时组的 sidecar RANGE 端点，或位于其内部；或
  - `kind=proc`，入口首条指令是直接 `jmp rel32`，且目标位于**另一个组的 sidecar INSN/RANGE** 内、不是任何组入口（即 §3.2 的 `sub_4137D1` 形态）；
  - 入口首条指令/整体是 `call __security_check_cookie; jmp <EH epilog helper>` 的 4 条 epilog 碎片。
  - 这些候选先写诊断（EA/目标/owner），不自动删除；已确认的 `sub_4137D1`、`sub_4EFB42`、`sub_4EFB51`、`label_004E7034`、`label_004EFF86` 先在表里登记为 `not_generated`。这样表是唯一授权点，同时规则可复用于未来新 EA。
- **R4（handler/funclet 块）**：handler/funclet 不作为独立组处理；它们只在所属函数内通过 CFG reachability 被剔除（现有 `lower.cpp` 22817–22827 行：不可达块不发射）。如果某天这样的块从入口可达，进入 fail-closed（§2.5）。
- **R5（未知）**：不在表、结构不匹配 → 保持当前路径。当前路径本身就是 fail-closed 的（manual spot + `rt::manual_trap`，或 whole-manual / exit 2）。**不允许**“看起来像 EH 就跳过”。同时输出一条诊断清单，列出“含 EH-looking 信号但未分类”的 EA 供下一轮收口。

### 2.4 向 emitter 传递“触发目标/禁生成目标”

`EmitAbiEntry`（`emit.h` 264–272 行）增加一个字段（或 `EmitIndex` 增加排序 span）：

```cpp
enum class EhTarget : u8 { None = 0, AbortTrigger, Forbidden };
```

- driver 为每个 `prepared` 组填 `EhTarget`：
  - `host_override` 的 EH 运行时本体 → `AbortTrigger`；
  - `not_generated` 的碎片 → `Forbidden`（如果它仍在 prepared 中用于 manifest 记录）；若已在 pass 1 过滤出 prepared，则用独立排序 EA span 传给 `EmitInput`。
- emitter 在 direct call / tail-jmp 的判定**之前**查 `EhTarget`：
  - `AbortTrigger`：不进入 `resolve_target`/`call_gate_reliable`/pending 参数匹配；直接发射 `rt::seh_unimplemented(ea, name)`（`[[noreturn]]`）并终止当前块；把 pending 参数清空（不再产 push/call 的 manual spot）。tail-jmp 同样发射 abort 并返回。绝不再生成 `guest_fn_<EA>(...)` 调用。
  - `Forbidden`：同上但语义是“这个 EA 根本不是函数”；可直接 fail 生成（推荐：若源不是 EH 运行时）或发射 abort（若源是已知 EH 运行时）。至少不能落到 `UnknownTarget` 或缺失符号。
  - `None`：走原有调用门，行为不变。
- 这条规则也覆盖“调用 P0 host override 的 `__local_unwind2/4`”问题：不必先修 ABI；调用点直接响亮失败。这是本轮最重要的“解除连锁 manual”规则。

## 3. host override 与 not generated：何时用哪个

### 3.1 选择规则

- **host override**：EA 是**真实可调用入口**，或会被 guest 代码/派发表/间接调用到达，或需要保留“有人误进入就 abort”的符号。包括：
  - P0 的 10 个 helper（已有）；
  - P1/P2 的 31 个函数（`__unwind_handler`、`__call_reportfault`、`__alloca_probe*`、`__NLG_*`、`SEH_505240`、`_seh_longjmp_unwind4`、`_EH4_LocalUnwind`、`__except2`、C++ EH 运行时 19 个）；
  - Other 中 6 个真实可调用入口：`__XcptFilter`、`__global_unwind2`、`__87except`、`_EH4_CallFilterFunc`、`_EH4_TransferToHandler`、`sub_4E7039`。
  - 合计 **47 个 host_override**（含 P0 10）。
- **not_generated**：EA 不是独立函数，而是编译器产物/碎片，且当前生成代码没有对它的直接调用；删掉它不会让任何已发射代码失去符号。初版 5 个：
  - `sub_4137D1`（continuation thunk）；
  - `sub_4EFB42`、`sub_4EFB51`（EH epilog GS 碎片）；
  - `label_004E7034`、`label_004EFF86`（独立 label chunk）。
- 父级已裁决：这 5 个按 `not_generated` 处理（§0.4），不采用“全部走 host override abort stub”的替代方案；`EmitStatus::NotGenerated` 随之新增。

### 3.2 表达方式（与现有机制对齐）

**host override**
- `abi/host-overrides.tsv`：每个 EA 增加 `HOST<TAB>ea<TAB>crt_eh_runtime<TAB>note`；reason 用现有 `crt_eh_runtime`（P0 已用），note 写符号/class。全部 47 个 EA 都必须有 record。
- `apps/age-engine/src/runtime/host_fns/crt_image.cpp`：为每个新增 EA 写 C++ stub（签名必须与 `functions.hpp` 的原型一致），函数体调用现有的 `seh_unimplemented(ea, name)`（`[[noreturn]]`，打印 `func=0x... name=... reason=seh_unimplemented` 后 `std::abort()`）。结构 helper 的 stub 仍可能永远不被调用（prologue/epilog 被结构化跳过），但必须有定义以满足链接。
- 按父级裁决，`__call_reportfault` 的 host stub 直接 abort（§0.6）；不实现 UEF/终止路径的 guest 语义。
- manifest：`status=host_override`，`primary_reason=crt_eh_runtime`，`manual_spots=0`，`decoded_insns=0`（沿用 `make_host_override_result`）；`detail` 是 note。当前 127 个 host_override + 37 个新增 = **164**。
- 原型/派发表：仍生成；`host_link_anchor.cpp` 仍对每个 host override 取地址，缺 C++ 定义即链接失败（现有机制，`body_emit_gen.cpp` 2207–2250 行）。`validate_host_override_abi`（`host_overrides.cpp` 183–190 行）仍要求 `resolution.generated`；若某个 EA 没有生成 ABI，生成器 exit 2，需在 `manual-overrides.tsv` 补 confirmed GROUP/RET。
- ABI 推断：host override 组不扫描 body；ABI 仍来自 group table/manual overrides，原型/签名标签不变。调用点是否可用由 `EhTarget::AbortTrigger` 规则决定，而不是由 callee 的 `unknown_reasons` 决定。

**not_generated**
- 在 `eh-runtime.tsv` 中 `disposition=not_generated`；**不**写 `host-overrides.tsv`；不生成 `functions.hpp` 原型、`guest_dispatch_table.cpp` 项、part 条目、`guest_fn_*` 定义。
- manifest：建议追加 `EmitStatus::NotGenerated`（枚举末尾追加，不改旧值），`status=not_generated`，`primary_reason=class`（如 `eh_artifact`/`label_chunk`），`manual_spots=0`，`decoded_insns=0`，`manual.tsv` **不**产生行（不是 whole-manual）。这样 `manual_rows` 才能真正下降。
- 按父级裁决不采用 `manual-overrides.tsv` 的 `DENY`（或 whole-manual）替代：每个碎片会多 1 条 whole manual 行、`status_manual_function` 增加（§0.1、§0.4）。
- 直接引用：任何 emitted 的 direct call/tail-jmp 到 `not_generated` EA（在调用点规则之后仍有残留，或源不在 EH 运行时）→ build 期 exit 2 并打印 source EA / target EA / class；间接派发到该 EA → 运行时 `dynamic_dispatch.h` 的 `abort_bad_target`（“PE image target is not a generated guest_fn entry”），天然响亮。

### 3.3 缺失/冲突时的 abort（fail-closed 清单）

| 缺失/冲突 | 行为 |
|---|---|
| `eh-runtime.tsv` 格式错误/重复 EA/EA 不在 groups | 生成器 exit 2，报 EA/行号 |
| `host_override` EA 缺 `host-overrides.tsv` 记录 | exit 2 |
| `reason=crt_eh_runtime` 的 `HOST` 记录但方案表没有对应 EA | exit 2（避免 host 表与分类表漂移） |
| `host_override` 缺 generated ABI | `validate_host_override_abi` → exit 2 |
| `host_override` 与 `DENY` 冲突 | 现有冲突检查 → exit 2 |
| `not_generated` 还有 emitted direct call/jmp 引用 | exit 2（或由源侧按 R1 发射 abort；二选一，必须显式） |
| C++ host stub 缺定义 | `host_link_anchor` 链接失败（fail-closed） |
| 调用点到 EH 目标但 ABI 不可靠 | **不**进 ABI 门；发 `rt::seh_unimplemented` abort（不产生 manual spot） |
| guest 间接派发到被删的 `not_generated` EA | `resolve_fn` → `abort_bad_target`（运行时响亮 abort） |
| 未知 EH-looking 形态 | 不猜；保留现有 manual trap / whole-manual fail-closed，并在生成日志列出 |

## 4. 正常路径解析（thunk 边界、ABI/tail-jmp/直接调用边界）

### 4.1 先处理 thunk 边界（避免跨组 extent/CFG 合并）

当前问题示例（见 survey §3.2）：`sub_4137D1`（proc，`jmp loc_4138C8`）没有 sidecar，driver 在 extent 时只把**组入口**当作边界，于是跟随 `jmp` 进入 `sub_412290` 的 sidecar 字节（`INSN 00412290 004138C8`），把该 chunk 的 9 条指令收进 thunk 组。方案：

- 在 `body_emit_gen` 的 pass 1 之前（与 `classify_import_thunk` 同阶段）增加 **thunk 前置识别**：
  1. 由 `group-ranges.tsv` 的 `INSN`/`RANGE` 建立 `ea_owner(ea)` 映射（区间二分；只读）。
  2. 若输入 `kind=proc`，且入口首条指令为 direct `jmp rel32`，且目标 `target` 落在 `ea_owner` 的**另一个组**区间内、且 `target` 不是任何组入口 → 记 `ThunkTarget = interior(owner)`；如果该 EA 在 `eh-runtime.tsv` 中（如 `sub_4137D1`），按表中的 `not_generated` 处理；不在表中的只记录诊断，不改变本轮行为。
  3. 对 `sub_4137D1`：skip `emit_function`；不生成原型/派发表；不产出 manual 行。目标 owner 的 body 不变（`sub_412290` 仍按它自己的 extent 生成）。
- 可选加固（不作为本轮必须项）：
  - 给 `function_extent` 的 `FunctionExtentInputs` 增一个只读的“其他组拥有区间”span，并在 extent 里把落在其中且非入口的 direct branch 目标当作边界（新增 gap/tail 记录）。这能泛化处理未来 thunk，但会引入新的 gap 语义，且可能影响普通函数共享尾部；建议先用前置识别，等有第二个样例再评估。`[待核]`
- label chunk：对 `kind=label` 且 `eh-runtime.tsv` 标为 `not_generated` 的组，直接过滤；不参与 extent/prototype/dispatch。对 `_uh_return` 这类 0 行 1 字节组不强行删除（保留现有 auto），但把“分支到另一组入口但不在本组块”的诊断纳入日志；若 `__unwind_handler` 被 host override，该分支自然消失。

### 4.2 保留并扩展现有结构剥离

- 现有 `detect_frame`（`body_abi.cpp` 430–500 行）与 `lower.cpp` 的 prologue/epilogue 识别继续作为唯一结构判定：
  - `__SEH_prolog4` / `__EH_prolog3*` 入口 3 条标记为 structural，`compute_frame_depth` 用 `S + 0x20` / `S + 0x1C`；
  - `call __SEH_epilog4/__EH_epilog3*; ret[imm]` 尾部标记 structural；
  - 现有 `guard_seh_prolog4_frame` / `guard_eh_prolog3_frame` 覆盖正反例，保持绿。
- 扩展（在 `eh-runtime.tsv` 中已有 EA 的前提下）：
  - `sub_4EFB42` / `sub_4EFB51` 作为 `eh_epilog_fragment`，建议 `not_generated`；不再生成它们的 body，也就不会把 `[ebp-10]`/`[ebp-14]` 当无帧读写。
  - 若未来有普通函数以 `jmp <epilog helper>`（而非 `call+ret`）收尾，先保持现有 tail-call 规则；不得把 `jmp` 当作 `call+ret` 结构剥离。
  - `sub_4E7039` 作为 `continuation_stub` host_override abort；它被 `___DestructExceptionObject`（auto）等调用时，调用点按 trigger 规则 abort。
- handler/funclet 块：
  - 继续以 CFG reachability 省略死块（`lower.cpp` 22817–22827 行）；`is_cxx_frame_handler3_funclet_tail` 的“必须不可达”前置条件保留。
- 若**可达**的块出现 handler stub 签名（`mov edx,[esp+8]` + funclet tail）或 `mov esp,[ebp-d]` 且不在正常 prologue/epilogue 语义中：按父级裁决升级成结构化的 `rt::seh_unimplemented` abort（并记 incompatible/note）；不得继续按普通代码 lowering，也不得静默忽略（§0.5）。
- `SEH_505240` 等运行时本体不进入正常路径：表命中 → host_override；它们的内部 `push`/`call`/`frame_slot_unknown` manual 行随 body 不生成而消失。
- ABI：
  - 含 EH prolog/epilog 的正常函数继续用 `detect_frame` 的 EhEbp 与现有 ABI 推断（147 个入口函数的读数：132 auto、1 host、14 manual；14 个 manual 的行都不是 prolog 识别失败）。
  - 对 sidecar collapsed 组，ABI scan 目前用整段 sidecar（含 EH handler chunk）；EH 运行时本体将不再生成 body，所以影响面缩小；普通 collapsed 函数的 EH handler chunk 是否要从 ABI scan 中剔除是独立的后续问题，`[待核]`。

### 4.3 直接调用 / tail-jmp 与 ABI 边界

- 普通 direct call/tail-jmp 目标 `EhTarget::None`：沿用现有门（ABI reliable、stack/cleanup/args、tail-jmp 规则）。
- 目标 `AbortTrigger`（EH 运行时）：在 `resolve_target` 之前处理：
  - 不检查 callee ABI；不因 pending args 生成 `call_args_unconsumed`/`push_surplus`；
  - 发射 `rt::seh_unimplemented(target_ea, symbol)`（或 `rt::manual_trap` 的 noreturn 变体）；把本块标记终止（与 Ret 一样处理），后续不可达指令不再产生 spot；
  - tail-jmp 形式同样：不返回、不要求 cleanup。
- 目标 `Forbidden`：若源是 EH 运行时/无法确认为普通路径 → abort；否则生成失败（exit 2）。不能退化成 `UnknownTarget` 或普通调用。
- `_CxxThrowException`（当前不在 42 manual 集合内，0 行）：按父级裁决，本轮可保持现状（生成 `rt::shim_RaiseException`，shim 已 abort）；纳入表后的目标是 `host_override` 直接 abort stub（§0.6）。
- `RtlUnwind` 的 5-vs-4 pending 问题：在 `__global_unwind2` 被 host_override 后，本体不再生成；若其他函数调用 `RtlUnwind`，仍按 import contract 4 参判；这是 ABI 契约问题，不由本方案改变。

## 5. 预期手动负担减少（估计，未实施）

**估计**：把 §1.1 的 52 个组全部按表处置（47 host override，含 P0 10；5 not_generated），按当前 `generated` 快照、假设没有额外连锁新增：

| 项 | 现在 | 估计后 |
|---|---:|---:|
| manual 行总数 | 582 | **428**（−154） |
| manual 函数数 | 180 | **138**（−42） |
| host_override | 127 | **164**（+37） |
| not_generated（新状态） | 0 | **5** |
| status_manual_function | 0 | 0 |
| 非 EH 25 个 EH-marked 普通函数行 | 100 | 100（不变，预期） |
| 其余 113 个 manual 函数行 | 328 | 328（不变，预期） |

依据：`survey.md` §2 的逐 EA 行数（42 个 EA 共 154 行）；P0 的 10 个 EA 当前已 0 行；25/100 与 113/328 是当前快照分桶。**这是估计**，不是实测；未 build；若达到同样的 0 行但保留 5 个伪入口（全 host override 替代 not_generated），行数仍是 428。若只做 CTX 计划里的 P1+P2+`sub_4137D1`（123 行 / 32 函数），则约 582−123=459 行 / 148 函数；另外 10 函数 31 行仍留在 manual。

## 6. 验收判据

### 6.1 具名测试（改动面）

保留并继续通过（现有 `age-engine-body-emit` / `age-engine-body-abi` 的具名 guard）：
- `guard_seh_prolog4_frame`（`apps/age-engine/tests/body_emit_guard.cpp` 9510 起；`body_abi_guard.cpp` 2501 起）：SEH prolog4 正常路径、不可达 `mov esp` 死块、可达 `mov esp` 局部 manual、不可达 `mov ebp` 死块；
- `guard_eh_prolog3_frame`（9587 起）：4 个 prolog3 helper × 3 个 epilog3 helper、S=0x101 帧深、`mov ecx` 负例、非邻近 ret 负例；
- `guard_cxx_frame_handler3_tail`（14170 起）：不可达 `___CxxFrameHandler3` funclet tail、handler stub 死块、可达负例、6 个不可达变体；
- `guard_alloca_probe_lowering`（18370 起）、`guard_eh_epilogue_pop_ecx`（9391 起）。

新增合成用例（建议放在 `body_emit_guard.cpp` / `body_emit_guard` 集合；属于“显式评审后改某系统”的改动面）：

1. **`guard_eh_trigger_call_abort`**：合成一个对 `EhTarget::AbortTrigger`（例如一个 ABI 为 manual/UNKNOWN 的 EH 目标）的 direct call / tail-jmp，带 2 个 pending push；断言：`ManualSpot` 为 0、没有 `callee_abi_unsupported`/`call_args_unconsumed`、生成体含 noreturn abort、块后续指令不产生 spot、`incompatible` 为空。
2. **`guard_eh_continuation_thunk_boundary`**：构造与 `sub_4137D1` 同形的一组：入口单条 `jmp rel32`，目标 EA 在另一个组的 sidecar 区间但非入口；断言：被表标为 `not_generated` 时无 body/无 manual/无原型/无派发项，目标 owner 的生成不受影响；反向（未登记表）仍按现有 fail-closed，不自动删除。
3. **`guard_eh_label_chunk_notgenerated`**：构造 `label` 组紧接某个 EH 运行时组的 sidecar 端点，并给 `__unwind_handler` 式 `jz` 到另一个组入口；断言：表内 `not_generated` 组被过滤、frozen 队列中没有 `unknown_target` 连锁；未被表登记的 label 行为不变。
4. **`guard_eh_prolog_normal_function_not_classified`**：对现有 prolog4/prolog3 正例再断言 `status==emitted_auto`、无 manual，证明“prolog helper 入口 ≠ EH 运行时”的分类边界；并覆盖 `sub_401100` 式的 `fs:[0]` + 正常路径。
5. **`guard_eh_handler_reachable_fail_closed`**：把 handler stub / funclet tail 放在可达路径，断言仍 fail-closed（现有负例延伸；若升级为 abort，断言 abort 而不是普通 lowering）。
6. **`guard_eh_epilog_fragment`**：`mov ecx,[ebp-10]; xor ecx,ebp; call __security_check_cookie; jmp __EH_epilog3` 的碎片；表内 `not_generated` 时不生成、无 manual。

新增/扩展的非 emit 守卫：
- `age-engine-host-fns`：对每个 `crt_eh_runtime` 的 EA，校验 `host-overrides.tsv` 有 `HOST`、`host_fns/crt_image.cpp` 有对应 `guest_fn_<ea>` 定义、`seh_unimplemented` abort 路径存在；若能在子进程里捕获 `std::abort`，对 1 个代表 stub 做运行期 abort 断言（否则只做文本/符号级检查，不把 abort 引进测试进程）。
- `age-engine-group-corpus` 或新的 pure guard：`eh-runtime.tsv` 的 EA ⊆ `groups.tsv`；EH 表内每个 `host_override` ↔ `reason=crt_eh_runtime` 的 `host-overrides.tsv` 记录双向一致（其他 reason 的 host override 不参与）；`not_generated` 不在 `functions.hpp`/`guest_dispatch_table.cpp`/manual.tsv；`host_link_anchor` 引用数 = host_override 数（现有检查）。
- 负例：`eh-runtime.tsv` 缺一行 / 多一个不在 groups 的 EA / host 记录与表冲突 / `not_generated` 被 emitted 代码直接引用 → 生成器 exit 2（用合成小输入或调度 driver 的测试，不改真实数据）。

### 6.2 “不误伤普通函数”的证明方式

- **集合边界**：分类只读 `eh-runtime.tsv` 的 EA、精确入口/尾部字节形态、sidecar owner、CFG reachability。**不读符号名**、不读 `.lst` 文本；因此普通函数的 `fs:[0]`/EH prologue 不会进入 `not_generated`（R2 明确禁止）。
- **合成负例**：上述 4/5 的正反例 + 既有 `guard_seh_prolog4_frame`/`guard_eh_prolog3_frame` 覆盖“含 EH 序言的正常函数仍 auto”。
- **生成物 diff 验收**（实现后跑一次，不写成永久数字断言）：
  1. 重生成到独立 outdir（`apps/age-engine/scripts/regenerate.sh apps/age-engine/abi/indirect-overrides.tsv apps/age-engine/abi/import-contracts.tsv <独立 outdir>`），只读真实输入；
  2. `manual.tsv` 行集合 diff：被删除的每一行其 `func_ea` ∈ 52 个表内 EA；其他函数行**逐字段不变**；无新增行；
  3. `manifest.tsv`：只有表内 EA 的 `status` 变化；25 个 EH-marked 普通函数与其余 113 个函数行不变（除非它们的 callee 恰好是表内 EA，需逐项列出）；
  4. strict 模式（`--optimistic-indirect-pending` 关）EH 42 函数行数同样从 154 降到 0（当前严格/宽松都为 154，见 survey §2.1）。
- **回归集合**：只跑改动面 named CTest（`age-engine-body-emit`、`age-engine-body-abi`、`age-engine-host-fns`、`age-engine-group-corpus`），不跑全量；如果新增守卫满足 §5.3 三问才考虑 mutation，且用 `--match` 单条跑。

## 7. `[待核]` / 后续项（不在本轮拍板）

1. **P1/P2 精确成员**：P1 的 4 个未具名成员是按行数反推的候选；P2 自然集合 19 函数 / 48 行 vs CTX 记 18 函数 / 48 行。精确成员表 `[待核]`。
2. **P0 `-166` 行**：仅 CTX 记录；当前树无 6267d0b4 之前的同代生成物，无法独立复算该差值；当前 10 个 EA 的 0 行可核。
3. **`sub_4E7039` 等具体成员**：只核实到结构（7 字节、pop/pop/xchg/jmp、被 `__ExceptionPtr`/`___DestructExceptionObject` 调用、紧邻 `_JumpToContinuation`）；语义归类 `[待核]`。`sub_4EFB42`/`sub_4EFB51` 仍被 `lower.cpp` 的 epilog helper 常量集当作结构 helper，若未来出现未被识别为 `call+ret` 的调用点，按 §0.4 的显式 exit 2/abort 规则处理，届时需确认选择。
4. **通用 thunk→owner 机制**：`sub_4137D1` 的目标 owner 是普通函数 `sub_412290` 而非 EH 运行时表内 EA；本方案先用表显式登记 + 结构诊断。是否把“跳进他组内部非入口”的 continuation thunk 泛化成通用 owner/alias 机制，留给后续。
5. **生成物 diff 实测**：§5 的 582→428 是估计；实现后需按 §6.2 在独立 outdir 跑一次生成物 diff，确认非表内函数行逐字段不变、无新增 manual、严格/宽松模式一致。另：后续把 0 行触发原语纳入表的具体清单与时机未定（§0.2 只给原则）。
6. **“普通 EH-marked 函数”是下界**：只统计生成物仍有痕迹的（`fs`/`_CxxThrowException`/prolog 形状）；只含死 funclet/handler 的函数在生成物里无痕迹，未纳入 25/100。
7. **`.lst` collapsed**：本文所有 collapsed 函数的指令级结论均来自 `generated/`（PE 字节产物），不是 `.lst`；如果要求逐字节核对每条指令，需要另写只读解码脚本。
8. **硬反证记录**：本轮未发现否定“不支持异常/触发点 abort”的硬反证。已核的反证候选只有：`_CxxThrowException`/`RtlUnwind` import shim 已经 abort（说明策略可落地），以及 P0 `__local_unwind2/4` 仍被 ABI 门挡（说明 host override 不等价于清调用点，这正是 §0.3 trigger 规则的依据）。

## 8. 与现状代码的接点清单（供实现）

- `apps/age-engine/abi/host-overrides.tsv`：P0 10 条（121–130 行）；新增 37 条 `HOST ... crt_eh_runtime ...`。
- `apps/age-engine/abi/manual-overrides.tsv`：P1/P2 多数组是 `manual_048`/`manual_049`/`manual_080`/`manual_081`/`manual_085`/`manual_079`/`manual_046` 等 `UNKNOWN` 组（如 00506016 46、00506935 48、005069E5 79、004E7480 80、004EEB20/36 81、0050607B 85）；按 §0.3 不为了绕过 ABI 门改这些组；若未来补 confirmed ABI，必须有独立字节级证据。
- `apps/age-engine/src/runtime/host_fns/crt_image.cpp`：`seh_unimplemented`（308 行）与 P0 stubs（318–360 行）；新增 stubs。
- `apps/age-engine/tests/body_emit_gen.cpp`：host override 加载/验证（751–759、1500–1511、1560–1568）；manifest 写出（1897–1975）；link anchor（2207–2250）；冲突检查（943–951）。在此加 eh plan 预处理、not_generated 过滤和 EmitIndex 字段。
- `apps/age-engine/src/codegen/emit/emit.h`：`EmitAbiEntry`（264–272）加 `EhTarget`；`EmitIndex`/`EmitInput` 传 plan。
- `apps/age-engine/src/codegen/emit/lower.cpp`：prolog/epilog 常量与识别（118–268）、`detect_frame` 调用（3441–3502）、`is_cxx_frame_handler3_funclet_tail`/`is_seh_handler_stub_establisher_frame_load`（3930–4010）、prologue structural mark（4647–4672）、`call_gate_reliable`（13059–13068）、direct call gate（19187–19226）、dead-block omission（22817–22827）。在 direct call/tail-jmp 判定前插入 `EhTarget` 分支。
- `apps/age-engine/src/abi/body_abi.cpp`：`detect_frame`（430–500）保持；不要把它改成按符号/名称识别 EH 运行时。
- `apps/age-engine/src/analysis/thunk_classification.h/.cpp`：可扩展 `ThunkKind`（或新增 eh thunk 分类）；当前只认 `ImportJmpIat`（`FF 25 disp32`），新增 continuation/jmp 到 owner 内部的前置识别是自然落点。
- `apps/age-engine/src/codegen/function_extent.h/.cpp`：本轮可不动；若做 §4.1 的可选加固，再加 owned-interval 输入与新 gap。
- 守卫：`body_emit_guard.cpp`（现有 9391/9510/9587/14170/18370）、`body_abi_guard.cpp`（2501）、`host_fns_guard.cpp`、`group_corpus_guard.cpp`。
