# 独立设计评审报告：Dataflow 类型、函数表（VTable）与 Typed 函数指针

> 评审对象：[design.md](file:///Users/nekosu/Documents/Projects/amayui-re/docs/05-redesign/2026-12-30-dataflow-type-vtable-design/design.md)  
> 评审角色：独立评审（未参与原稿编写）  
> 结论：**有条件通过**（可启动阶段 1 MVP 编码，但建议先补齐下方 P0 项的规则口径）

---

## 1. 三层模型健全性（`TypeRef` / `FnTableRef` / `FnPtrAbi`）

**总体评价**：三层正交划分（不透明类型 `TypeRef`、函数表 `FnTableRef`、ABI 契约 `FnPtrAbi`）以及稀疏绑定 `(Type X, offset k) -> FnTable F`、`FnTableSlot (F, offset j) -> (target_ea, abi_id)` 的设计清晰且可组合，足以表达单继承（`k=0`）、多继承（`k=8, 0x14, 0x18`）与 `Override > Auto/Derived` 覆盖。

**发现的缺口 / 边界情况**：
1. **缺少“直接嵌入的非虚函数指针字段”表示**（P0）：  
   §1.3 将“嵌入式回调表 / 函数指针字段 `[obj+off]` 存单一或有限个 `FnPtr`”纳入目标，并注释“视为 `k` 处直接函数指针或小函数表”。但 §2.1 只有 `TypeTableBinding (type_id, offset) -> table_ea`，§2.2 的 `eval_load` 也只支持 `TypePtr -> FnTablePtr -> FnPtr` 两跳解引用，没有 `TypePtr(X, off) + disp -> FnPtr(targets, abi)` 的直接绑定边。
2. **多继承 `this-adjust` thunk 语义未明确**（P0）：  
   §3.2 的 `lea dst, [base + disp]` 可以正确把 `TypePtr(T, 0)` 调整为 `TypePtr(T, 0x14)`。但 MSVC 多继承副虚表槽位（如 `0x0051D8D4` / `0x0051D8B8`）常指向 `this-adjust` thunk（如 `sub ecx, 0x14; jmp real_fn`）。需明确 `FnTableSlot.target_ea` 存的是 **thunk EA**（调用点 `ecx` 为副对象）还是**解包后的目标 EA**（`ecx` 需回调回主对象 `TypePtr(T, 0)`），否则跨函数传播会给 `real_fn` 传入错误偏移的 `TypePtr`。
3. **绑定级人工覆盖未单列键空间**（P1）：  
   §5.2 列出了 `type-overrides.tsv` / `fn-table-overrides.tsv` / `dataflow-overrides.tsv`，但未说明如何人工覆盖一条 `(type_id, offset) -> table_ea`（或直接 `FnPtr`）绑定，建议在 `fn-table-overrides.tsv` 或 `type-overrides.tsv` 中明确键格式。

---

## 2. 范围清晰度（做什么 vs 不做什么）

**总体评价**：边界非常清晰。明确排除了“重建 C++ 类布局/struct 字段”、“无界路径敏感/堆建模”、“恢复独立 `.rdata` 全量虚表预扫描”以及“静默猜测冲突 ABI”，能有效防止范围蔓延。

**建议**：
- §1.3 中的 `AbsSlot` 全局槽位与跨函数 Getter/Factory 返回值摘要应明确标记为**阶段 3 增量项**，阶段 1/2 只聚焦于 `ctor/dtor` 写入点验证与单函数 `mov r, [ecx+k]; call [r+j]` 组合求值。

---

## 3. 误报与漏报风险

- **`0x0051D524`（CRT 初始化表）排除**：按需触发（代码写入点 `mov [base+disp], imm32`）+ `.rdata` 对齐 + 连续 `.text` 入口前缀 + RTTI COL 加权，能从机制上可靠排除 `0x0051D524`，同时保留 `CAsyncOutputPin`（`0x0051D8B8` / `0x0051D8D4`）和 `std::bad_alloc`（`0x0051DD7C`）。
- **`group-ranges.tsv` 的 `INSN` vs `RANGE` 陷阱**：设计已准确识别 `0x00402910` 仅有 `INSN` 行、无 `RANGE` 行的事实，并要求 CFG 播种同时兼容 `entries-v2.tsv` + `RANGE` + `INSN`，阶段 1 验证用例也覆盖了 `sub_402910`。
- **误报风险（P1）**：§3.2 规定所有 `mov [base+disp], imm32` 都触发按需校验，但未区分 `base` 是否已证明为 `TypePtr`。建议规定：仅当 `rtti_col_ea != 0` **或** `base` 为 `TypePtr` 时才记为高置信度；否则（无 RTTI 且 `base == Unknown`）降级为低置信度候选，不自动写入强绑定。
- **漏报风险（P1）**：§4.2 规定“遇首个非 `entries-v2.tsv` 函数入口或越界即停止统计 `slot_count`”。若虚表中间存在 `_purecall` 桩或尚未登记到 `entries-v2.tsv` 的函数，会导致其后的有效槽位被截断。建议允许对 `.text` 内合法代码地址做保守标记（`target_ea` 记录、`abi_id` 留空）或显式记录截断位置。

---

## 4. TSV Schema 与 Layer 2 ↔ Layer 3 迭代

- **EA 锚定**：所有表均以十六进制 EA 为锚，UTF-8/LF/Tab 分隔，符合仓库纪律。
- **潜在冗余表（P1）**：`dataflow_facts.auto.tsv` 与 `derived_facts.auto.tsv` 的 6 个列名完全一致（`site_ea location kind value source confidence`）。建议明确二者的行集合差异（例如 `derived_facts` 仅包含跨轮传播的入口/返回摘要），或在 MVP 阶段先合并为单文件以减少冗余和漂移。
- **单调性与收敛保证（P0）**：
  - `MAX_ROUNDS = 3` 保证外层必然终止。
  - **字节级相等判收敛**（§3.3 / §6）要求输出 TSV 前必须按 `(site_ea, location, kind, value)` **确定性排序**，否则哈希表迭代顺序抖动会导致误判未收敛。
  - 防震荡规则建议直接改为跨轮单调并格 `next_val = join(prev_val, computed_val)`，天然杜绝两个具体值之间的来回翻转。

---

## 5. 实施就绪度与优先级建议

**评审结论：有条件通过**

### P0（启动阶段 1/2 前必须明确）
1. 补充**直接嵌入 `FnPtr` 字段**的绑定规则（`TypePtr(X, off) + disp -> FnPtr(targets, abi)`），或明确将其延后并从阶段 1/2 承诺中移除。
2. 明确多继承 **`this-adjust` thunk** 在 `FnTableSlot.target_ea` 中的语义（保留 thunk EA 还是解包到目标函数 EA）。
3. 规定 TSV 输出的**确定性排序键**，以及跨轮迭代采用 `next = join(prev, computed)` 单调更新，确保字节级收敛与防震荡成立。

### P1（建议在阶段 1/2 实现中一并处理）
1. 按需虚表校验区分 `confidence=high`（命中 RTTI 或 `base` 为 `TypePtr`）与 `confidence=low`（无 RTTI 且 `base == Unknown`）。
2. `slot_count` 扫描遇首个未进 `entries-v2.tsv` 的槽位时，记录截断原因或对 `.text` 有效目标做保守保留，避免误截断合法虚表后半段。
3. 明确 `dataflow_facts.auto.tsv` 与 `derived_facts.auto.tsv` 的职责边界（或先合并），并补齐绑定级人工覆盖的 TSV 键说明。

### P2（可延后到阶段 3）
1. 将 `AbsSlot` 全局槽位传播与跨函数 Getter/Factory 返回值摘要独立作为阶段 3 增量验收项。

---

## 复审结论（第 2 轮）

> 复审范围：修订版 [design.md](file:///Users/nekosu/Documents/Projects/amayui-re/docs/05-redesign/2026-12-30-dataflow-type-vtable-design/design.md) 逐项核对第 1 轮评审发现（P0-1/2/3、P1-1/2/3、P2）  
> 最终结论：**通过**（可直接进入阶段 1 MVP 编码）

| 编号 | 第 1 轮问题 | 状态 | 核验依据（`design.md`） |
|---|---|---|---|
| **P0-1** | 直接嵌入的非虚 `FnPtr` 字段表示 | **已解决** | §2.1 新增 `TypeFieldFnPtr`；§2.2 `eval_load` 支持单跳 `TypePtr -> FnPtr`；§5.1 `kind` 含 `type_field_fn_ptr`；§5.2 绑定级覆盖同步支持。 |
| **P0-2** | 多继承 `this-adjust` thunk 语义 | **已解决** | §2.1 `FnTableSlot` 新增 `unwrap_ea` / `this_adjust`；§2.2 `eval_call` 明确控制流保留 thunk EA、ABI 以 `unwrap_ea` 为准、跨函数传播按 `this_adjust` 回调 `TypePtr` 偏移；§5.1 `fn_table_slots.auto.tsv` 表头已同步。 |
| **P0-3** | TSV 确定性排序与跨轮单调收敛 | **已解决** | §5.1 规定全部 6 张 TSV 的确定性排序键（`dataflow_facts` / `derived_facts` 为 `(site_ea, location, kind, value)`）；§6 规定 `next = join(prev, computed)` 单调并格更新。 |
| **P1-1** | 按需虚表校验置信度分级 | **已解决** | §4.2 规则 3 明确 `confidence=high`（`rtti_col_ea != 0` 或 `base` 为 `TypePtr`）与 `confidence=low`（无 RTTI 且 `base == Unknown`，不自动写入强绑定）。 |
| **P1-2** | `slot_count` 遇到未索引 `.text` 槽位防误截断 | **已解决** | §4.2 规则 2 对 `.text` 内未入 `entries-v2.tsv` 的槽位保守保留（`abi_id` 留空、`note=unindexed_entry`），仅非 `.text` 或越界停止并记录原因；§2.1 / §5.1 均含 `note` 字段。 |
| **P1-3** | `dataflow_facts` / `derived_facts` 边界与绑定级 override 键 | **已解决** | §5.1 明确前者为全量逐站点格事实、后者为跨轮最小高置信度种子子集；§5.2 明确 `abi/fn-table-overrides.tsv` 绑定级覆盖键格式。 |
| **P2** | `AbsSlot` 与 Getter/Factory 摘要划入阶段 3 | **已解决** | §1.3、§2.2 与 §8.2 均已明确标注为阶段 3 增量项。 |

### 残留轻微备注（不阻塞编码）
1. `abi/fn-table-overrides.tsv` 在实现阶段 1 时建议固定好表级覆盖与绑定级覆盖的列区分方式（如独立 `kind` 列或注释行约定），避免解析歧义。
2. `design.md` §5.1 的 `fn_table_slots.auto.tsv` 表头已补齐 `unwrap_ea` / `this_adjust` / `note`，实现时保持与 `type_model.h` 字段顺序一致即可。

---

## 复审结论（第 3 轮）

> 复审范围：§3.2 与 §4 的机制无关统一规则（`mov dst, imm32` / `mov [base+disp], imm32` / `mov reg, [imm_mem]` → Case A `FnPtr(v)` vs Case B `FnTablePtr(v)`）、MSVC/RTTI 门槛移除及跨章节一致性。  
> 最终结论：**通过**

### 1. 统一规则与跨章节一致性
- **规则清晰且无歧义**：§3.2 与 §4.1 完全对齐，三种指令形态统一按取值 `v`（或 `*imm_mem`）分类为 Case A（`v ∈ entries-v2.tsv` → `FnPtr(v)`）或 Case B（数据段 4 字节对齐且含 ≥1 个 `.text` 入口前缀 → `FnTablePtr(v)`）。因 Case A 要求 `.text` 入口而 Case B 要求数据段地址，二者在正常 PE 映像中天然互斥。
- **门槛移除干净、无残留引用**：全文已无 `rtti_col_ea` 字段或 `confidence=high/low` 准入门槛残留；RTTI COL、`ctor var_4`、`operator delete` 仅作为可选 `note` 审计元数据出现（§2.1、§4.2、§8.1）。
- **跨章节一致**：
  - §1.3 覆盖矩阵中 `0x0051D524` 排除理由已与 §4.3 同步（无 CFG 可达代码加载或写入）。
  - §2.1 `FnTableRef` 字段（`table_ea`, `slot_count`, `source`, `note`）与 §5.1 `fn_tables.auto.tsv` 及 §8.1 `vtable_verify.{h,cpp}` 描述一致。
  - §7 冲突降级规则与 §4.2 连续前缀校验一致。

### 2. 轻微备注（不阻塞编码）
1. **`confidence` 列默认值**：§4.2 移除置信度准入分级后，§5.1 的 `fn_tables.auto.tsv`（及其他自动产物）仍保留 `confidence` 列；阶段 1 实现时约定好固定取值即可（如通过 §4.2 校验统一填 `high` 或 `auto`）。
2. **`mov reg, [imm_mem]` 的可变槽位**：若 `imm_mem` 位于可写 `.data` 段，静态初值可能在运行期被覆盖；当前按阶段 3 `AbsSlot` 增量范围处理即可，不阻塞阶段 1/2。

---

## 复审结论（纯 x86 双向模型重写版）

> 复审范围：完全重写后的 [design.md](file:///Users/nekosu/Documents/Projects/amayui-re/docs/05-redesign/2026-12-30-dataflow-type-vtable-design/design.md)（纯 x86 双向类型数据流模型）  
> 结论：**有条件通过**（模型方向正确、纯净度达标，可启动阶段 1 编码；实现时建议同步落实下方 4 条 P1 口径）

### 1. 纯净度与通用性
- **通过**：MSVC vtable、COM 接口表、ctor/dtor 惯用法与 RTTI COL 等特判已彻底移除；全文严格收敛到纯 x86 转移函数（`mov`、`lea`、`add/sub`、`call`、`ret`）与反向使用点约束。函数表仅作为包含 `FnPtr` 槽位的普通 `Record` 自然涌现。

### 2. 类型格健全性
- `Bottom / Unknown / Scalar / FnPtr / Ptr / Record / BoundedUnion(<=K)` 划分清晰，`Bottom` 为单位元、`Unknown` 为吸收顶元。
- **P1 建议**：
  1. **防环保护**：§2.2 的递归 `join(Record, Record)` 建议明确维护已访问 `(id1, id2)` 集合（或设置最大展开深度），避免自引用/互引用结构导致栈溢出。
  2. **并集拍平与 `targets` 上界**：实现时明确 `BoundedUnion` 合并需自动拍平嵌套并集并去重；为 `FnPtr.targets: BoundedSet<ea>` 命名具体配置上界常量（与 `K` 同级），避免无界膨胀。
  3. **`Record` 区间槽位表示**：`types.auto.tsv` 含 `end_offset`，但 `Record.fields` 仅以单 `offset` 为键；需在数据结构中明确嵌入子类型（`offA..offB`）的字节长度或 `end_offset` 存储方式。

### 3. 双向传播与终止性
- **通过（核心单调）**：单函数双向 worklist 采用 `next = join(prev, computed)` 且仅在 `next != prev` 时重入队；跨函数迭代设 `MAX_ROUNDS`（如 16）与 `round_limit_reached` 警告，保证终止且无来回震荡。
- **P1 建议**：
  4. **覆盖层锁定语义**：§5 说明 `abi/dataflow-overrides.tsv` 不被后续 `join` 覆盖；实现时需将其显式标记为 `locked` 状态（区别于普通格元素），并在 `call` 易失寄存器清除（置 `Unknown`）与反向约束汇合时尊重锁定边界。

### 4. 诊断与降级
- **通过**：§3.3 对 `fn_ptr_arithmetic` 的触发条件（含 `BoundedUnion` 内含 `FnPtr` 参与算术/位运算）、记录字段（`insn_ea`、`func_ea`、助记符、操作数及当前 `FnPtr`）与保守降级到 `Unknown` 的规则清晰且符合单调性。`abi_conflict`、`union_overflow`、`round_limit_reached` 诊断码完整且确定性排序要求明确。

### 5. 实施就绪度
- **有条件通过**：可直接进入阶段 1（`src/dataflow/` 类型格、转移函数与诊断收集），在编码中一并落地上述 4 条 P1 口径即可，无需再次重写设计稿。


