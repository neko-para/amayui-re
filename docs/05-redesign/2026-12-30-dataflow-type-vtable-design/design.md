# 纯 x86 双向类型数据流分析设计

> 状态：设计稿（2026-12-30 重写）  
> 取代：此前基于 vtable / COM / ctor-dtor 模式匹配的旧设计  
> 目标范围：`apps/age-engine` 离线分析管线（`src/dataflow/` → `generated/analysis/`）

---

## 1. 核心理念与非目标

### 1.1 核心理念

本分析采用**纯 x86 指令级双向类型数据流（bidirectional type dataflow）**，与现有的 `esp` 栈指针偏移分析属于同一范式：只是把单一的整型偏移格扩展为带有函数指针、指针、记录布局与有界并集的**抽象类型格**，并同时做前向（forward）与反向（backward）传播。

**绝对原则：零模式匹配、零特判。**

- **不写** C++ vtable、COM 接口表、构造函数 / 析构函数惯用法、RTTI COL 或 `mov [ecx], offset` 等模式规则。
- **不区分**“这是 vtable 还是函数指针结构体还是普通数组”——在 x86 语义里，“函数表”仅仅是一个 `Record`，其中若干偏移槽位存放了 `FnPtr`。
- **指针/布局推导与调用/ABI 标注完全解耦**：
  - 任何非栈帧寄存器（排除 `esp` / `ebp`）的 `[base + disp]` 解引用（读或写）即独立建立 `base : Ptr(T, 0)` 及其 `disp` 偏移字段，**完全不依赖**是否存在 `call` 或 `FnPtr`；
  - `call` / `mov ..., fn_ea` 仅负责为已有的 `(T, disp)` 槽位**附加标注** `FnPtr(ABI / targets)`；
  - 即使零个调用点被分析，别名/类型图 `T` 及其字段偏移布局依然能被干净地推导出来。
- **唯一公理 / 输入**：
  1. 已知函数 EA 及其 ABI（`func_ea -> ABI`，来自既有函数发现与 ABI 事实表）；
  2. 可选的人工标注覆盖层（`abi/dataflow-overrides.tsv`，优先级最高）。

### 1.2 每条指令的状态与自然产出

分析为每条可达指令维护抽象状态：

```
State(insn_ea) : GPR(eax..edi, ebp, esp) ∪ FiniteStackSlots ∪ FiniteFieldSlots → Type
```

收敛后直接读出三类自然产出，不需要额外的启发式后处理：

1. **指令级寄存器类型**：在任意间接调用点 `call r` / `call [base+disp]` 直接读出目标的 `FnPtr(abi / targets)`，ABI 解析退化为一次查表。
2. **结构类型布局分布**：通过读写偏移与嵌套指针推导出的 `Record` / `Ptr` / `FnPtr` 图谱（例如某 `type_id` 的 `offA..offB` 是嵌入子类型 `T2`，`offC` 是 `Ptr(T3)`）。
3. **显式类型诊断 / 警告**：遇到非法或可疑的类型运算（尤其是 **`FnPtr` 参与算术运算**，如 `add reg, 4`）时发出结构化警告，而不是静默丢弃或污染类型。

### 1.3 非目标

- **不生成** C++ `struct` / `class` 源码或头文件（仅产出结构化 TSV 供管线与人工复核）。
- **不做** 无界堆抽象（heap allocation site 敏感建模）、路径敏感分析或别名全集求解。
- **不替代** 人工最终裁决：冲突与超限场景显式落盘到警告表，并支持通过覆盖文件人工纠偏。

---

## 2. 抽象类型格（Abstract Type Lattice）

### 2.1 类型节点定义

```text
Type ::= Bottom
       | Unknown
       | Scalar
       | FnPtr(abi_id, targets: BoundedSet<ea, kMaxFnPtrTargets>)
       | Ptr(target: TypeId, offset: int32 | kOffsetStride(stride) | kOffsetAny)
       | Record(type_id: TypeId, fields: map<offset: int32, { end_offset: int32, type: Type }>)
       | BoundedUnion(members: set<Type>, |members| <= K)
```

说明：

- **`Bottom`**：尚未到达 / 未约束（格底元，`join(Bottom, T) = T`）。
- **`Unknown`**：不可判定或信息超限退化（格顶元，`join(Unknown, T) = Unknown`）。
- **`Scalar`**：普通整数 / 标量值（不作为指针或函数指针使用）。
- **`FnPtr(abi, targets)`**：函数指针。`targets` 为有界函数 EA 集合（上界常量 `kMaxFnPtrTargets`，与 `K` 同级配置化，防止集合无界膨胀）；`abi` 为已知或反推出的调用约定标识。
- **`Ptr(target_type, offset)`**：指向某个 `Record`、函数表指针数组或标量对象的指针，并携带当前相对于对象起始位置的字节偏移 `offset`；在循环步长场景下，允许宽化为有限的步长/模糊偏移表示 `kOffsetStride(stride)` 或 `kOffsetAny`（见 §3.5）。
- **`Record(fields: map<offset, { end_offset, type }>)`**：结构化布局映射。
  - 每个字段显式携带 `end_offset`，直接对应 `types.auto.tsv` 的区间列：若 `offA..offB` 范围表现为嵌入子结构，则记录为 `{ end_offset: offB, type: T2 }`；
  - 若 `offC` 槽位存放的是 `Ptr(T3, 0)`，则自然表达指针成员；
  - 若若干偏移槽位存放的是 `FnPtr`，则自然表达函数表，无需给它起特殊名字 “vtable”。
- **`BoundedUnion(<=K)`**：用于表达分支汇合后的多态/多目标类型（例如两个不同 `Ptr` 或不同 `FnPtr` 的汇合）。默认上限 `K`（如 `K = 4` 或 `K = 8`，配置化）。

### 2.2 `join` 规则与冲突判定

1. **单位元与吸收元**：
   - `join(Bottom, T) = T`
   - `join(Unknown, T) = Unknown`
2. **同类合并**：
   - `join(Scalar, Scalar) = Scalar`
   - `join(FnPtr(a1, S1), FnPtr(a2, S2))`：
     - `targets = bounded_union(S1, S2)`（超限则置为开放集，保留 ABI 或报截断警告）；
     - 若 `a1` 与 `a2` 兼容（其一为空或相等），取非空者；
     - 若 `a1 != a2`（皆非空），记录 **`abi_conflict`** 警告并退化为 `BoundedUnion` 或 `Unknown`。
   - `join(Ptr(t1, o1), Ptr(t2, o2))`：
     - 同目标且同精确偏移：`Ptr(t1, o1)`；
     - 同目标但偏移不同（`t1 == t2` 且 `o1 != o2`）：若来自循环回边的常量步长迭代（delta 为非零常量 `stride`），宽化为 `Ptr(t1, kOffsetStride(stride))`（若步长不一致则宽化为 `Ptr(t1, kOffsetAny)`），并发出 **`strided_ptr_loop`** 警告（见 §3.5）；
     - 其他情况进入 `BoundedUnion`。
   - `join(Record(id1, F1), Record(id2, F2))`：
     - 递归合并时维护已访问的 `(id1, id2)` 集合（并设最大展开深度），遇到环时直接返回当前占位，防止自引用/互引用结构导致栈溢出；
     - 对每个偏移 `off` 递归执行 `join(F1[off], F2[off])`；
     - 仅在相同 `type_id` 的槽位上原地合并；不同 `type_id` 汇合时走 `BoundedUnion`。
3. **跨类合并**：
   - 两个不相容非底非顶类型（如 `Scalar` 与 `Ptr`，或 `FnPtr` 与 `Scalar`）执行 `join` 时合并为 `BoundedUnion({T1, T2})`。
   - **拍平与去重**：合并时自动拍平嵌套的 `BoundedUnion` 成员并去重，不保留多层嵌套并集。
   - **有界退化**：若合并后 `|members| > K`，退化为 `Unknown` 并发出 **`union_overflow`** 警告。

格高度有限（`Record` 槽位与 `BoundedUnion` 成员均有上界），配合只增不减的 `next = join(prev, computed)` 更新规则，保证单调性与终止性。

---

## 3. 纯 x86 转移函数（Forward + Backward）

### 3.1 前向转移（Forward Transfer）

前向分析沿 CFG 出边传播，把“值的来源”推向使用点：

| 指令形式 | 前向语义 |
|---|---|
| `mov dst, imm32` | 若 `imm32` 命中已知函数 EA ⇒ `dst := FnPtr(abi(imm32), {imm32})`；若命中已知只读/全局数据段 ⇒ `dst := Ptr(data_type(imm32), 0)`；否则 `dst := Scalar`。 |
| `mov dst, src` | `dst := State[src]`（精确复制抽象类型与指针偏移）。 |
| `mov dst, [base+disp]` | 若 `base : Ptr(T, off)`，读取 `T.fields[off + disp]` 赋给 `dst`（若槽位尚未存在，则先置 `Bottom`/`Unknown`）；若 `base` 未知，则 `dst := Unknown`。 |
| `mov [base+disp], src` | 若 `base : Ptr(T, off)`，执行 `T.fields[off + disp] := join(T.fields[off + disp], State[src])`。 |
| `lea dst, [base+disp]` | 若 `base : Ptr(T, off)` ⇒ `dst := Ptr(T, off + disp)`；若 `base` 为 `Scalar`/`Unknown` ⇒ 按普通算术处理。 |
| `add / sub dst, imm` | 若 `dst : Ptr(T, off)` ⇒ `dst := Ptr(T, off ± imm)`（允许指针偏移调整）；若 `dst : Scalar` ⇒ `Scalar`；若 `dst : FnPtr` ⇒ **触发警告并降级**（见 §3.3）。 |
| `call target` | 记录当前实参/寄存器状态；依据已知或推导的 `ABI` 清除易失寄存器（caller-saved，尊重 `locked` 覆盖标记），返回值寄存器 `eax` 置为目标函数的返回类型（未知则 `Unknown`）。 |
| `ret` | 将 `eax` 类型作为函数返回摘要回传给调用者集合。 |

### 3.2 反向转移（Backward Transfer）

反向分析沿 CFG 入边传播，把“使用点对类型的要求”反推回定义点与函数入口：

| 使用点约束 | 反向推导 |
|---|---|
| 任意 `[base+disp]` 解引用（读或写） | 只要 `base` 不是栈帧寄存器（排除 `esp` / `ebp`），即独立建立 `base : Ptr(T, 0)` 并登记 `T.fields[disp]` 槽位——**完全不依赖**后续是否存在 `call` 或 `FnPtr`。 |
| `call r`（`r` 为寄存器） | 强制约束 `r : FnPtr(ABI_at_call)`（若 `ABI` 已知则携带具体 ABI，否则携带空/待定 ABI）；若 `r` 来自 `[base+disp]`，则仅**附加标注**已有的 `(T, disp)` 槽位为 `FnPtr(ABI_at_call)`。 |
| `mov r, [base+disp]; ...; call r` | 从 `r : FnPtr(ABI)` 反向穿过 `mov`，约束 `base : Ptr(T, off)` 且 `T.fields[off + disp] : join(prev, FnPtr(ABI))`。 |
| `call [base+disp]` | 直接约束 `base : Ptr(T, off)` 且 `T.fields[off + disp] : FnPtr(ABI)`。 |
| `mov dst, [base+disp]`（`dst` 已被后继约束为 `T_use`） | 反向约束 `T.fields[off + disp] := join(prev, T_use)`。 |
| 函数返回值与参数约束 | `call` 点的实参/隐式 `this`（如 `ecx`）与被调函数的入口寄存器需求双向汇合，将字段布局与 `Ptr(T, 0)` 反向传播到函数入口（例如 `ecx` 在函数内被用作 `[ecx+0x10]` 访问时，入口 `ecx` 自动被约束为携带 `+0x10` 槽位的 `Ptr`）。 |

### 3.3 非法运算警告（`fn_ptr_arithmetic`）

当 `FnPtr`（或包含 `FnPtr` 的 `BoundedUnion`）作为操作数参与算术/位运算（`add`、`sub`、`mul`、`imul`、`shl`、`shr`、`sar`、`and`、`or`、`xor` 等）时：

1. **禁止静默丢弃或强转**：不把结果悄悄当作 `Ptr` 偏移或 `Scalar`。
2. **发出显式警告**：向诊断表写入 `fn_ptr_arithmetic`，记录 `insn_ea`、`func_ea`、指令助记符、操作数寄存器及当前 `FnPtr` 信息。
3. **保守降级**：目标寄存器类型置为 `Unknown`，避免后续指令基于损坏的类型继续错误传播。

### 3.4 动态数组索引策略（`[base + idx*scale + disp]`）

对带比例索引的内存操作数 `[base + idx*scale + disp]`：

1. **常量索引折叠**：若 `idx` 在当前状态下可求值为常量，直接折算为固定偏移 `off = idx * scale + disp`，按普通 `[base + off]` 规则读写 `Record.fields`。
2. **动态索引保守退化**：若 `idx` 为动态值（如循环变量），读取结果保守降级为 `Unknown`，发出 **`indexed_access_unknown`** 警告；**不得污染** `base` 已推导出的固定偏移字段。
3. **人工覆盖**：支持在 `abi/dataflow-overrides.tsv` 中为对应指令或字段槽位提供人工标注覆盖。

### 3.5 循环步长子对象指针（Loop-Optimized / Strided Subobject Pointers）

典型模式如 `p = &arr[0].field; for (...) { use(*p); p += sizeof(SubObj); }`。分析必须严格区分以下两种情形：

1. **无环常量偏移（Acyclic Constant Offset）**：
   - `lea r, [base+8]` 或不在循环回边上的 `add r, 8`，得到精确的 `Ptr(T, off + 8)`。
2. **循环回边步长偏移（Loop-Carried Strided Offset）**：
   - 当 `Ptr(T, off)` 沿 CFG 循环回边流动且携带非零常量增量 `stride`（即同一 `Record` `T` 上发生 `join(Ptr(T, off1), Ptr(T, off2))` 且 `off1 != off2`）时：
     - **严禁**无限展开 `off, off+stride, off+2*stride, ...`，也**不得**伪装成 `T` 的单个固定偏移字段；
     - 干净地宽化为有限的步长/模糊偏移表示：`Ptr(T, kOffsetStride(stride))`（若多个步长不一致则宽化为 `Ptr(T, kOffsetAny)`），同时**保持** `T` 已知的固定偏移字段不受影响；
     - 发出显式诊断警告 **`strided_ptr_loop`**，记录 `func_ea`、`insn_ea`、`record_id`、`base_off` 与 `stride`，供人工复核或在 `abi/dataflow-overrides.tsv` 中标注；
     - 解引用步长指针 `[p + d]` 时，**不得污染**固定字段 `T+d`，读取结果保守置为 `Unknown`（除非存在人工覆盖）。

---

## 4. 不动点收敛与有界性

### 4.1 单函数双向 Worklist

- 复用 `apps/age-engine/src/analysis/cfg.h` 构建单函数 CFG（基本块与前驱/后继边）。
- 每个函数内维护：
  - Forward worklist：从入口块出发，前向更新块入口/出口 `State`；
  - Backward worklist：从出口块与所有 `call` 使用点出发，反向更新约束 `State`。
- 状态更新统一采用单调合并：`next = join(prev, computed)`；仅当 `next != prev` 时将后继（前向）或前驱（反向）重新入队。

### 4.2 跨函数有界迭代

- 外层以函数为单位执行跨函数摘要传播（callee 入口参数/返回约束 ↔ caller 实参/接收寄存器）。
- 设置硬上界 `MAX_ROUNDS`（如 `MAX_ROUNDS = 16`）：
  - 若在 `MAX_ROUNDS` 内全局无状态变化，正常收敛；
  - 若达到上限仍有未稳定项，停止迭代并发出 `round_limit_reached` 警告，确保管线时间有界且可复现。
- **确定性**：所有 worklist、函数遍历、字段偏移输出与警告输出均使用确定性排序键（`func_ea` → `insn_ea` → `offset` → `kind`），杜绝因容器哈希顺序导致产物抖动。

### 4.3 单调 ABI 提升（`A -> B -> C` / `tailjmp` 转发）

- 每个函数及调用点的 `reg_arg_mask` 默认从空集（`0`）开始。
- 沿 `call` / `tailjmp` 边执行**单调向上**提升：
  - `reg_arg_mask(call_site) |= reg_arg_mask(callee)`；
  - 对转发函数 `B -> C`（如 `tailjmp` 桩），`reg_arg_mask(B) |= reg_arg_mask(C)`。
- 因位掩码仅置位、不清位，在有限寄存器集合与 `MAX_ROUNDS` 内必然单调收敛。
- **缺失寄存器告警**：提升完成后，若某调用者 `A` 在对应调用点缺少被提升为参数的活跃/已定义寄存器，发出 **`missing_promoted_reg_arg`** 警告。

---

## 5. 落盘产物与人工叠加层（`generated/analysis/`）

所有自动产物落盘于 `generated/analysis/`，均为带表头的 TSV（复用 `src/core/text_util.h` 统一转义与格式化）：

| 文件 | 用途 | 列定义 |
|---|---|---|
| `types.auto.tsv` | 推断出的结构类型及偏移分布 | `type_id, offset, end_offset, kind, target` |
| `insn_reg_types.auto.tsv` | 可选 / 诊断用：每条指令关键寄存器的推导类型 | `func_ea, insn_ea, reg, type_kind, target, offset` |
| `indirect_calls_abi.auto.tsv` | 在间接 `call` 点直接读出的目标与 ABI | `func_ea, call_ea, target_expr, abi, targets, confidence` |
| `dataflow_warnings.auto.tsv` | 类型冲突、非法运算、超限截断等诊断警告 | `code, func_ea, insn_ea, detail` |

其中 `dataflow_warnings.auto.tsv` 至少覆盖以下诊断码：

- `fn_ptr_arithmetic`：`FnPtr` 参与算术/位运算；
- `abi_conflict`：同一 `FnPtr` 或调用点汇合出不兼容的 ABI；
- `union_overflow`：`BoundedUnion` 超出上限 `K` 退化为 `Unknown`；
- `indexed_access_unknown`：`[base + idx*scale + disp]` 的 `idx` 为动态值，保守降级为 `Unknown`；
- `strided_ptr_loop`：循环回边上的指针步长迭代（记录 `func_ea`、`insn_ea`、`record_id`、`base_off`、`stride`），宽化为 `kOffsetStride`/`kOffsetAny` 且不污染固定字段；
- `missing_promoted_reg_arg`：单调 ABI 提升后，调用者缺少对应的活跃/已定义寄存器；
- `round_limit_reached`：跨函数迭代达到 `MAX_ROUNDS` 未完全收敛。

### 人工叠加层

- `abi/dataflow-overrides.tsv`（人工维护，优先级**最高**）：
  - 允许人工指定某 `func_ea` / `insn_ea` / 寄存器或 `type_id.offset` 的强制类型与 ABI；
  - 在初始化公理阶段注入并显式标记为 **`locked`**（区别于普通格元素）：`join`、反向约束汇合以及 `call` 易失寄存器清除（caller-saved）均必须尊重 `locked` 状态、不得覆盖，用于解决动态派发或不可判定的残余警告。

---

## 6. 分阶段落地计划

1. **阶段 1：类型格与转移核心（`apps/age-engine/src/dataflow/`）**
   - 在 `src/dataflow/` 下新增类型格（`Bottom` / `Unknown` / `Scalar` / `FnPtr` / `Ptr` / `Record` / `BoundedUnion`）与 `join` 实现；
   - 实现前向与反向转移函数及 `fn_ptr_arithmetic` 警告收集。
   - 对齐复用 `src/analysis/cfg.h` 获取函数 CFG，使用 `src/core/text_util.h` 输出确定性 TSV。
2. **阶段 2：单函数双向 worklist 与跨函数迭代**
   - 接入已有 `indirect_dataflow.{h,cpp}` 入口，完成单函数双向收敛与 `MAX_ROUNDS` 跨函数摘要传播；
   - 读取 `abi/dataflow-overrides.tsv` 作为最高优先级公理输入。
3. **阶段 3：管线集成与产出落盘**
   - 在 `apps/age-engine/scripts/run_pipeline.mjs` 中串联分析步骤，落盘：
     - `generated/analysis/types.auto.tsv`
     - `generated/analysis/indirect_calls_abi.auto.tsv`
     - `generated/analysis/dataflow_warnings.auto.tsv`
     - 按需开启 `generated/analysis/insn_reg_types.auto.tsv`。
4. **阶段 4：验证与收敛**
   - 编写最小单元测例覆盖：`FnPtr` 经 `[base+disp]` 传播至 `call`、反向约束回推至 `ecx`、嵌入子类型偏移分布、`BoundedUnion` 超限退化、`fn_ptr_arithmetic` 警告触发与降级；
   - 在真实语料上运行一次全量管线，人工抽检 `dataflow_warnings.auto.tsv` 与 `indirect_calls_abi.auto.tsv`，确认无崩溃且输出确定性可复现。
