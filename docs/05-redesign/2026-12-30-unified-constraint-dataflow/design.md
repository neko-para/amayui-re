# 统一约束数据流分析设计规范（Unified Constraint Dataflow）

> **同日修订记录**：
> - `v1 → v2 (2026-12-30)`：
>   1. **消除 Union-Find 偏移破坏**：移除跨 `Ptr` 的盲目 `merge(r1, r2)`，改为有界指向集 `PtrSet(Map<RegionId, OffsetExpr>, |map| <= K)`；多继承子对象偏移与全局/堆对象零误合并。
>   2. **分离值格偏移与查询偏移**：值格 `OffsetExpr` 改用同余类 `BottomOffset < Const(c) < Congruent(rem, s) < Any`（高度 ≤ 66，真结合/交换/单调/合流，天然终止于递减循环与负索引）；Phase 1 内存操作数保留静态 `AccessOffset`（含局部有界 `StridedRange(base_c, s, max_c)`）。
>   3. **显式常量集、反向需求格与完整 `AbiSummary`**：新增 `ConstVal` 与单调 `Demand` 格（解决立即数延迟提升且绝不污染 `Scalar`/`PtrSet`）；`FnPtr.targets` 上界按真实派发表设为 `M_fn = 2048`；`AbiSummary` 对齐 `apps/age-engine` Layer 3/4（补全 `stack_arg_bytes`、`cleanup`、`return_kind`、`noreturn`）。
>   4. **有向 `Flow` 与指令语义补全**：`Eq` 改为有向 `Flow(dst, src)`；`Load`/`Store` 携带 `width ∈ {1,2,4,8}`；非定偏移 `Store` 写入独立 `strided_writes` 覆盖层；覆盖 `rep stosd`/`rep movsd`、`fs:`/`gs:` 段豁免、`Offset` 全值域定义、`push`/`pop`/`call` 栈平衡、`SwitchTableFact` 归入 CFG、间接调用 `ecx` 门控与尾调用全量 ABI 反向传播。
>   5. **分层两趟全局不可变公理与 IAT 预置**：适配 `AGE.EXE` 无 `.rdata` 节（vtable/IAT 位于可读写 `.data`），预置 IAT 锁定事实，Pass 1 仅注入只读节并收集完备 `written_global_slots`，Pass 2 注入未写 `.data` 并按写回退收敛；无界全局索引读不扫描 PE 字节。
>   6. **产物、诊断与 §6 案例对齐真实反汇编**：全量改为确定性 TSV（`abi_summary.tsv` 替代 `.ini`），对齐 `codegen_ir_data.h`；诊断延后至不动点后置遍历发出；修正 `sub_402910`、`sub_405730`、`sub_415640`/`sub_411900`/`sub_418FC0`、`0x0051D524` 约束描述。
> - `v2 → v2.1 (2026-12-30)`：
>   1. **局部/重叠写合流修复（§1.1 / §2.2 / §3.3）**：为每个精确槽位引入单调 `has_partial_write: bool` 位（`false → true`），消除子字/重叠写与 4 字节指针写的到达顺序依赖；任一顺序下只要 `has_partial_write == true` 且槽位含 `PtrSet`/`FnPtr` 即确定性拓宽为 `Top`，纯标量字段保持 `Scalar`。
>   2. **§1.4 记法补全与修正**：为 `Offset(dst, base, off)` 显式标注 `off: OffsetExpr`；将 `push`/`pop` 记法修正为 `Store(esp', Const(0), x, 4)` 与 `Load(x, esp, Const(0), 4)`。
>   3. **§2.3 `Offset` 细化**：明确 `lea [r1 + r2 + disp]`（`scale == 1`）单常量 `ConstVal({c})` 偏移 `Const(disp + c)`、双 `PtrSet` 降级 `Top`；反向 `UsedAsPtr` 同步支持 `Congruent` 偏移。
>   4. **§3.2 / §3.3 精确化**：明确 `Store(Top, ...)` 不向 `written_global_slots` 注入 `Any`（由 `ptrset_overflow` / `fn_ptr_arithmetic` 显式兜底）；修正 `stack_arg_bytes` 字节粒度格高上界为 `MAX_STACK_ARG_BYTES + 2`（4 字节对齐时为 `MAX_STACK_ARG_BYTES / 4 + 2`）。
> - `v2.1 → v2.2 (2026-12-30)`：
>   1. **callee-saved 排除补全（§1.3(c)）**：除 `push/pop` 成对保存外，同步排除栈槽保存/恢复（`mov [ebp-x], r` / `mov r, [ebp-x]`）及 EH 序言/尾声帧保护，防止非标准序言中的 `ebx`/`esi`/`edi` 被误判为寄存器参数。
>   2. **全 6 GPR 实参绑定与普通调用透传提升（§1.4 / §2.4 / §3.3）**：明确 `Call.arg_map` 绑定全部 6 个 GPR（`eax/ecx/edx/ebx/esi/edi`）；说明寄存器门控严格由 callee 驱动的理由；将 callee → caller 寄存器实参提升泛化至普通调用（`is_tail == false`）的入口寄存器透传路径，并确认其仅做单调 `|=`、保持终止性与合流性。
>   3. **预置 `abi/host-overrides.tsv`（§3.1 / §4）**：与 IAT 契约同步预置为 `locked` ABI 事实（如 `__security_check_cookie`），阻断冷异常/中止路径（如 `__report_gsfailure` 将 6 寄存器转存进 `CONTEXT`）向调用方污染 `reg_arg_mask = 0x3F`。
>   4. **收紧 `missing_promoted_reg_arg` 触发条件（§5.2）**：合法入口透传直接提升 `caller.abi.reg_arg_mask` 而不告警；仅当调用点处所需寄存器已被前置无关调用破坏/未定义，或与 `caller`/`callee` 上的 `locked` 签名冲突时发出。

> **设计原则**：零特判（Zero Special-Case）、零模式匹配（Zero Pattern Matching）、机制与标注彻底分离。
> 不识别「vtable」「COM」「构造函数」「VM 派发表」，也不为任何特定 EA 编写规则。
> 真实二进制中的单/多继承、嵌子对象、this-adjust thunk、C 回调表、索引派发、增/减循环步长指针、尾调用 ABI 提升与函数指针算术，全部作为同一套 4 原语、6 约束、双向单调不动点求解器的**机械涌现结果**。

---

## 1. 统一抽象（4 个原语）

整个静态分析系统只定义 4 个数据结构。所有 x86-32 指令在进入求解器前都被无差别地翻译为这 4 个原语。

### 1.1 `Region`（内存区域与独立存储）

`RegionId` 标识一块独立的抽象地址空间（不再对指针执行盲目 Union-Find `merge`）：

```text
RegionId ::=
  | GlobalData                      // PE 全局数据虚拟地址空间
  | FuncStack(func_ea)              // 函数栈帧（以函数入口 ESP 为 0）
  | HeapOrParam(site_id)            // 分配点 / 函数入口形参 / 未知返回值的独立区域
```

- **确定性规范序**：所有 `RegionId` 按 `(kind 优先级, id 升序)` 定义全序：`GlobalData < FuncStack(func_ea) < HeapOrParam(site_id)`，同 `kind` 内按 `func_ea` / `site_id` 升序排列，保证跨运行、跨平台输出完全一致。
- **为什么不做 Union-Find `merge(r1, r2)`**：
  - 盲目合并两个 `Region` 会静默破坏多继承子对象偏移（例如 `Derived+0x14` 与 `BaseB+0` 被并入同一区域后，偏移 `0x14` 与 `0` 错位碰撞），也会在间接调用或分支汇聚时把 `GlobalData` 与堆/栈对象错误熔合。
  - 取而代之，指针在 `AbstractValue` 中以有界指向映射 `PtrSet` 表示（见 §1.3），各 `RegionId` 保持各自独立的坐标系与字段表。
- **区域内部存储结构**：每个 `RegionId` 维护两张正交表：
  1. `fields[r, c: int64]`：精确常偏移 `c` 处的 4 字节对齐/追踪槽位，记录 `(val: AbstractValue, dem: Demand, has_partial_write: bool)`（其中 `has_partial_write` 初值为 `false`，单调翻转 `false → true`）。
  2. `strided_writes[r]`：专用步长覆盖表，记录目标偏移为 `StridedRange` / `Congruent` / `Any` 的 `Store` 条目 `(acc_off, val, width)`。非定偏移写入**不直接覆盖** `fields[r, c]`，避免破坏已有精确槽位。

### 1.2 `OffsetExpr`（值格同余偏移）与 `AccessOffset`（查询期访存偏移）

为同时保证**递减循环**（`sub p, 4`）与**有符号负索引**（`a[i - 1]`）的有限终止性、声音性与真合流性（无需非单调 widening），将偏移拆分为**值格偏移 `OffsetExpr`**与**Phase 1 查询期偏移 `AccessOffset`**。

#### (a) 值格 `OffsetExpr`（存在于 `PtrSet` 中，参与循环回边 `join`）

```text
OffsetExpr ::=
  | BottomOffset                          // 空集 ∅
  | Const(c: int64)                       // 单点集 { c }
  | Congruent(rem: uint64, s: uint64)     // 模同余类 { rem + k * s | k ∈ ℤ }, 要求 s >= 2 且 0 <= rem < s
  | Any                                   // 全集 ℤ
```

定义欧几里得非负取模 `emod(x, s) := ((x % s) + s) % s ∈ [0, s)`。

- **格序**：`BottomOffset < Const(c) < Congruent(rem, s) < Any`；其中 `Congruent(r1, s1) <= Congruent(r2, s2)` 当且仅当 `s2 | s1` 且 `emod(r1, s2) == r2`。
- **并（`join`, `⊔`）**（严格结合、交换、幂等、单调）：
  - `BottomOffset ⊔ x = x ⊔ BottomOffset = x`；`Any ⊔ x = x ⊔ Any = Any`。
  - `Const(c1) ⊔ Const(c2)`：若 `c1 == c2` 则 `Const(c1)`；否则令 `s = |c1 - c2|`，若 `s == 1` 则 `Any`，否则 `Congruent(emod(c1, s), s)`。
  - `Congruent(r1, s1) ⊔ Const(c2)`（对称）：令 `s' = gcd(s1, |c2 - r1|)`，若 `s' == 1` 则 `Any`，否则 `Congruent(emod(r1, s'), s')`。
  - `Congruent(r1, s1) ⊔ Congruent(r2, s2)`：令 `s' = gcd(gcd(s1, s2), |r1 - r2|)`，若 `s' == 1` 则 `Any`，否则 `Congruent(emod(r1, s'), s')`。
- **偏移相加（`addOffset(OffsetExpr, OffsetExpr)`）**（对 `BottomOffset` 严格）：
  - 任一操作数为 `BottomOffset` → `BottomOffset`；否则任一操作数为 `Any` → `Any`。
  - `Const(c1) + Const(c2) = Const(c1 + c2)`。
  - `Congruent(r1, s1) + Const(c2) = Congruent(emod(r1 + c2, s1), s1)`（对称）。
  - `Congruent(r1, s1) + Congruent(r2, s2)`：令 `s' = gcd(s1, s2)`，若 `s' == 1` 则 `Any`，否则 `Congruent(emod(r1 + r2, s'), s')`。
- **有限格高**：`OffsetExpr` 严格有界，高度 `<= 2 + Ω(s) <= 66`（64 位无符号步长 `s` 的质因数个数 `Ω(s) <= 64`，每次 `gcd` 严格缩小 `s`）。无论是递增（`add p, 4`）还是递减（`sub p, 4`）循环，第一次回边即落入 `Congruent(emod(c0, 4), 4)` 并在常数步内不动点收敛。

#### (b) 查询期 `AccessOffset`（`Load`/`Store` 静态操作数，不参与循环回边 `join`）

```text
AccessOffset ::=
  | Const(c: int64)                                      // 精确偏移 { c }
  | StridedRange(base_c: int64, s: uint64, max_c: int64 | +∞)
                                                         // 有下界（可选上界）步长集 { base_c + k*s | k >= 0, <= max_c } (s >= 1)
  | Congruent(rem: uint64, s: uint64)                    // 无界模同余类 { rem + k*s | k ∈ ℤ } (s >= 2)
  | Any                                                  // 任意偏移 ℤ
```

- **Phase 1 静态提取规则**（对 `[base + idx*s + disp]`）：
  - 存在局部直接支配的范围守卫（如 `test idx, idx; js` 配合 `cmp idx, N; jae/jge`、无符号 `cmp idx, N; ja/jae`、或位掩码 `and idx, mask`）证明 `idx ∈ [0, N)`：`StridedRange(disp, s, disp + (N - 1) * s)`。
  - 仅能证明 `idx >= 0`（如无符号零扩展 `movzx` 或单侧非负检查）：`StridedRange(disp, s, +∞)`。
  - `idx` 可能为负（无非负守卫）：若 `s >= 2` 为 `Congruent(emod(disp, s), s)`，若 `s == 1` 为 `Any`。
  - 纯定偏移 `[base + disp]`：`Const(disp)`。
- **基址与查询偏移合成（`addOffset(base_off: OffsetExpr, acc_off: AccessOffset) -> AccessOffset | BottomOffset`）**：
  - `base_off == BottomOffset` → `BottomOffset`（尚无活跃访存）。
  - `base_off == Any` 或 `acc_off == Any` → `Any`。
  - `Const(b) + Const(c) = Const(b + c)`。
  - `Const(b) + StridedRange(base_c, s, max_c) = StridedRange(b + base_c, s, max_c == +∞ ? +∞ : b + max_c)`。
  - `Const(b) + Congruent(rem, s) = Congruent(emod(b + rem, s), s)`。
  - `Congruent(r1, s1) + Const(c) = Congruent(emod(r1 + c, s1), s1)`。
  - `Congruent(r1, s1) + StridedRange(base_c, s2, _)` 与 `Congruent(r1, s1) + Congruent(r2, s2)`：令 `s' = gcd(s1, s2)`，若 `s' == 1` 则 `Any`，否则 `Congruent(emod(r1 + c2, s'), s')`（`c2` 为 `base_c` 或 `r2`）。
- **匹配谓词（`matches(query: AccessOffset, slot: AccessOffset) -> bool`）**（对称相交判定）：
  - 任一方为 `Any` → `true`。
  - `Const(k1)` vs `Const(k2)`：`k1 == k2`。
  - `StridedRange(c, s, max_c)` vs `Const(k)`：`k >= c && (max_c == +∞ || k <= max_c) && (k - c) % s == 0`。
  - `Congruent(rem, s)` vs `Const(k)`：`emod(k, s) == rem`。
  - `StridedRange(c1, s1, max1)` vs `StridedRange(c2, s2, max2)`：同余条件 `(c1 - c2) % gcd(s1, s2) == 0` 且区间相交 `(max1 == +∞ || c2 <= max1) && (max2 == +∞ || c1 <= max2)`（若两者皆有界，可进一步判定同余解是否落入 `[max(c1, c2), min(max1, max2)]`）。
  - `Congruent(r1, s1)` vs `StridedRange(c2, s2, _)` 或 `Congruent(r2, s2)`：`(r1 - c2_or_r2) % gcd(s1, s2) == 0`。

### 1.3 `AbstractValue`、`Demand` 与 `AbiSummary`

#### (a) 正向值格 `AbstractValue`

```text
AbstractValue ::=
  | Bottom                                                      // 尚未收到任何正向定义
  | ConstVal(vals: BoundedSet<uint32>, |vals| <= M_const)       // 有界 32 位立即数集合（默认 M_const = 64）
  | Scalar                                                      // 未知标量（非指针/非函数指针）
  | PtrSet(map: Map<RegionId, OffsetExpr>, |map| <= K)          // 有界指向映射（默认 K = 8）
  | FnPtr(targets: BoundedSet<ea>, |targets| <= M_fn, abi: AbiSummary)
                                                                // 函数指针集合（默认 M_fn = 2048 或 |Funcs|）
  | Union(const_or_scalar?, ptr_set?, fn_ptr?)                  // 异构 kind 乘积汇聚（至多 3 个分量）
  | Top                                                         // 不可判定 / 超阈值 / 非法算术降级
```

- **保留 `ConstVal` 的必要性**：`mov [esi+0xA50A0], 0x418FC0` 在反向 `Demand` 到达前不能被抹成 `Scalar`（会丢失地址常量），也不应盲目猜成 `FnPtr`（会污染普通整型常量）。它先落为 `ConstVal({0x418FC0})`，待反向需求到达时按 §1.3(b) 机械提升。
- **`FnPtr.targets` 上界 `M_fn`**：真实二进制中的 VM 派发表（如 `sub_415640`）含数百个 handler，因此 `M_fn` 默认设为 `2048`（或 PE 发现函数总数 `|Funcs|`），超过即拓宽为 `Top` 并在后置遍发出 `targets_overflow`。
- **`PtrSet` 并规则（`join`）**：对 `m1` 与 `m2` 的键并集 `dom(m1) ∪ dom(m2)`，若 `r` 同时存在于双方则 `m'[r] = m1[r] ⊔ m2[r]`，否则原样保留单方映射；若 `|dom(m')| > K` 则拓宽为 `Top` 并在后置遍发出 `ptrset_overflow`。
  - 例如多继承基类初始化 `BaseB::init(this)` 同时被 `Derived` 与独立 `BaseB` 调用时，其入口 `ecx` 收敛为 `PtrSet({r_derived -> Const(0x14), r_baseB -> Const(0)})`，零偏移破坏。
- **其余 `join` 规则**：
  - `ConstVal(S1) ⊔ ConstVal(S2)`：若 `|S1 ∪ S2| <= M_const` 为 `ConstVal(S1 ∪ S2)`，否则退化为 `Scalar`；`ConstVal(_) ⊔ Scalar = Scalar`。
  - `FnPtr(T1, abi1) ⊔ FnPtr(T2, abi2)`：若 `|T1 ∪ T2| <= M_fn` 为 `FnPtr(T1 ∪ T2, abi1 ⊔ abi2)`，否则 `Top`（记 `targets_overflow`）。
  - 不同分量（标量/常量、指针集、函数指针）汇聚入 `Union`，各分量独立按同种规则 `join`；任一分量溢出至 `Top` 则整体为 `Top`。

#### (b) 反向需求格 `Demand`

```text
Demand ::=
  | None
  | UsedAsPtr
  | UsedAsFnPtr(abi_req: AbiSummary)
  | Both(abi_req: AbiSummary)
```

- 格序：`None < {UsedAsPtr, UsedAsFnPtr(abi_req)} < Both(abi_req)`，其中 `abi_req` 随 `AbiSummary` 单调递增；高度严格有限。
- **需求驱动的单调提升规则（严格保序、与求解顺序无关）**：
  - 当 `UsedAsFnPtr(abi_req)`（或 `Both`）到达含 `ConstVal(vals)` 的变量/槽位时：对每个满足 `in_code_entries(v)` 的 `v ∈ vals`，将 `FnPtr({v}, abi_of(v) ⊔ abi_req)` **并入（`⊔=`）** 该变量的值；非代码入口常量（如 `0`）保持不动。
  - 当 `UsedAsPtr`（或 `Both`）到达含 `ConstVal(vals)` 的变量/槽位时：对每个落在 PE 数据地址范围内的 `v ∈ vals`，将 `PtrSet({GlobalData -> Const(v)})` **并入（`⊔=`）** 该变量的值。
  - **零污染不变式**：`UsedAsFnPtr` **绝不**将 `Scalar` 或 `PtrSet` 分量改写为 `FnPtr`；`UsedAsPtr` **绝不**将 `Scalar` 或 `FnPtr` 分量改写为 `PtrSet`。因此与函数指针表共存于同一对象上的无关字段（如 `[esi+0xAA514]` 处的嵌子对象）绝不会被污染。

#### (c) 调用约定摘要 `AbiSummary`（对齐 `apps/age-engine` Layer 3/4）

与 `apps/age-engine/src/emit/codegen_ir_data.h` 及 `src/abi/body_abi.h` 保持字段同构：

```text
AbiSummary ::= {
  reg_arg_mask:    uint32,                                // 读前未写寄存器位图（EAX/ECX/EDX/EBX/ESI/EDI）；
                                                          // 显式排除 callee-saved 现场保护——包括 push/pop 配对、
                                                          // 栈槽保存/恢复（mov [ebp-x], r / mov r, [ebp-x]）
                                                          // 及 EH 序言/尾声帧保护（ebx/esi/edi）——
                                                          // 以及零读自清惯用法（xor r, r / sub r, r）
  stack_arg_bytes: Unset | Known(n >= 0) | Unknown,       // 入口栈参最大字节跨度（单调取 max，上限 MAX_STACK_ARG_BYTES，超限退化为 Unknown）
  ret_bytes:       Unset | Known(n >= 0) | Conflict,      // ret imm16 清栈字节数（两步有限格）
  cleanup:         Unset | Caller | Callee | Conflict,    // 区分 cdecl（ret 0 且带栈参）与 stdcall/thiscall（ret imm16 > 0）
  return_kind:     Unset | Void | U32 | U64 | Double | Conflict,
                                                          // 区分 void 路径上 eax 临时破坏与调用方消费的返回值
  noreturn:        Unset | Returns | NoReturn | Conflict  // 是否有可达正常返回路径
}
```

### 1.4 `Constraint`（仅 6 种机械约束）

| 约束 | 形式 | 产生来源（纯机械） |
|---|---|---|
| `Flow` | `Flow(dst, src)` | **有向数据流**：`mov dst, src`、`xchg`（两条有向边）、CFG 汇聚 `phi`（每条入边一条 `Flow`）、实参/返回值绑定 |
| `Load` | `Load(dst, base, off, width)` | 任意内存读 `mov dst, [base + idx*s + disp]`（`width ∈ {1, 2, 4, 8}`，`off: AccessOffset`）；`pop`；`rep movsd` 读侧 |
| `Store` | `Store(base, off, src, width)` | 任意内存写 `mov [base + idx*s + disp], src`（`width ∈ {1, 2, 4, 8}`，`off: AccessOffset`）；`push`；`rep stosd` / `rep movsd` 写侧 |
| `Offset` | `Offset(dst, base, off)` | **无条件**产生于所有 `lea dst, [base + idx*s + disp]` 与 `add/sub reg, imm`（`off: OffsetExpr`，解耦 Phase 1 与类型先验），含 `scale == 1` 时双寄存器对称基址 |
| `Call` | `Call(site, target, arg_map, ret_val, is_tail)` | 仅跨过程 `call rel32` / 间接 `call r/m` / 跨过程尾调用 `jmp`（`arg_map` 绑定调用点处**全部 6 个 GPR**：`eax`/`ecx`/`edx`/`ebx`/`esi`/`edi` 的当前 SSA 变量及栈槽实参；函数内 switch 跳转由 `SwitchTableFact` 留在 CFG 内，不生成 `Call`） |
| `Arith` | `Arith(dst, lhs, rhs, op)` | 除 `Offset` 外的算术、位运算、移位、`imul`/`idiv` |

**闭性声明**：不存在第 7 种约束。所有 x86 指令要么翻译为上述 6 种之一，要么不影响数据流（如 `nop`、纯标志位比较）。

**关键翻译约定（零特判，纯 ISA 语义）**：
- **段前缀豁免**：带 `fs:` / `gs:` 段覆盖的操作数（如 SEH `mov eax, fs:[0]`）**不**落入 `GlobalData`，直接忽略访存约束（读结果产出 `Scalar`），避免污染 `GlobalData+0`。
- **串操作指令**：
  - `rep stosd`（`Op::Stosd`）：翻译为 `Store(edi, StridedRange(0, 4, bound), eax, 4)`，其中若局部已知 `ecx` 为常量 `N > 0` 则 `bound = (N - 1) * 4`，否则 `bound = +∞`。
  - `rep movsd`（`Op::Movsd`）：对称翻译为 `Load(tmp, esi, StridedRange(0, 4, bound), 4)` + `Store(edi, StridedRange(0, 4, bound), tmp, 4)`。
- **栈操作与 `call` 栈平衡**：
  - `push x` 机械翻译为 `Offset(esp', esp, Const(-4))` + `Store(esp', Const(0), x, 4)`；`pop x` 翻译为 `Load(x, esp, Const(0), 4)` + `Offset(esp', esp, Const(+4))`（`esp` 自身已持有 `PtrSet({FuncStack(func_ea) -> ...})`）。
  - `call` 之后：`esp_after = addOffset(esp_before, Const(ret_bytes))` 随 `AbiSummary.ret_bytes` 收敛而单调更新；若遇到 `abi_conflict`、模糊对齐（`fuzzy_sp_aligned`）或 `__SEH_prolog4` 等非标准帧，`esp_after` 偏移退化为 `Any`。

---

## 2. 机械的双向求解语义（Bidirectional Constraint Solver）

求解器维护全局 worklist，**有向地**正向传播 `AbstractValue`、反向传播 `Demand` 与 `AbiSummary`。**“能否传播”完全由约束语义决定，不看函数名、不看 EA、不看是否被 `call`。**

### 2.1 `Flow(dst, src)`（有向单调传播）

- **正向**：`val(dst) ⊔= val(src)`。
- **反向**：`dem(src) ⊔= dem(dst)`。
- **为何必须有向而非对称 `Eq`**：对称 `Eq` 会导致 `phi` 多分支横向串扰、多个调用方实参彼此污染、以及被复用的栈槽/结构体槽位反向回流。有向 `Flow` 使正向值只顺流而下、反向需求只逆流而上，零横向泄漏。

### 2.2 `Load(dst, base, off, width)` 与 `Store(base, off, src, width)`

1. **反向基址需求确立**：`base` 出现在访存基址位，立即施加 `dem(base) ⊔= UsedAsPtr`（若 `base` 含 `ConstVal`，按 §1.3(b) 提升 PE 数据地址为 `PtrSet({GlobalData -> Const(v)})`；若 `base` 为未约束的入口形参/未知来源，分配对应的 `HeapOrParam(site_id)`）。
2. **位宽规则与合流不变式（`width ∈ {1, 2, 4, 8}`）**：
   - 仅 `width == 4` 完整传播 `PtrSet` / `FnPtr` / `ConstVal` 地址语义。
   - 子字（`width ∈ {1, 2}`）读产生 `Scalar`；任何子字、8 字节或非对齐重叠 `Store` 触及某 4 字节槽位 `fields[r, c]` 时，**单调置位 `fields[r, c].has_partial_write = true`**，同时向该槽位并入 `Scalar`（`val ⊔= Scalar`）。
   - **顺序无关的读/并合流不变式**：无论 `Store(w=1)` 先于还是后于 `Store(w=4, PtrSet/FnPtr)` 到达，只要槽位满足 `has_partial_write == true` **且**其值包含 `PtrSet` 或 `FnPtr` 分量，该槽位即确定性地求值/拓宽为 `Top`（防止截断/拼装伪造指针）；若槽位仅含 `Scalar`/`ConstVal`，则保持为 `Scalar`。
3. **按 `base` 的 `PtrSet` 逐区域展开**：对 `val(base)` 中每个 `(r, b_off)`，计算合成偏移 `slot_off = addOffset(b_off, off)`：
   - **`Store(base, off, src, width)`**：
     - 若 `slot_off = Const(c)`：写入精确槽位 `fields[r, c] ⊔= val_for_width(src, width)`；同时将 `fields[r, c]` 的反向需求 `dem(fields[r, c])` 反向传回 `src`。
     - 若 `slot_off` 为 `StridedRange` / `Congruent` / `Any`：记入 `r` 的独立覆盖表 `strided_writes[r]`（**不**直接改写 `fields[r, c]`），确保已知精确槽位不被无界/步长写破坏。
   - **`Load(dst, base, off, width)`**：
     - 若 `slot_off = Const(c)`：同时查询 `fields[r, c]` 与 `strided_writes[r]` 中所有满足 `matches(Const(c), w.acc_off)` 的条目，将其值正向 `join` 到 `dst`；并将 `dem(dst)` 反向传播给 `fields[r, c]` 及匹配的 `strided_writes[r]` 写入源。
     - 若 `slot_off` 为 `StridedRange` / `Congruent`：在 `fields[r, *]` 与 `strided_writes[r]` 中枚举所有满足 `matches(slot_off, entry_off)` 的槽位：
       - **正向**：将匹配槽位的值 `join` 到 `dst`。
       - **反向**：将 `dem(dst)` 反向传播给匹配槽位（依据 §1.3(b) 的零污染不变式，仅提升 `ConstVal`，绝不把匹配到的 `Scalar` 或 `PtrSet` 改写为 `FnPtr`）。
     - 若 `slot_off = Any`：对 `r` 上已知字段保守 `join`；对 `GlobalData` 上的无界 `StridedRange(..., +∞)` / `Congruent` / `Any` 读**不**扫描 PE 字节（见 §3.2）。

> **自然涌现**：`sub_411900` 中的 `call [esi+eax*4+0A509Ch]` 受前置 `test eax, eax; js` 与 `cmp eax, 400h; jge` 支配，提取为 `Load(fn, esi, StridedRange(0xA509C, 4, 0xA6098), 4)`。它精确命中 `0xA509C..0xA6098` 内由 `rep stosd` 与定偏移 `Store` 写入的 `ConstVal`，而位于同一对象上的 `[esi+0xAA514]` 既不在区间内、又受零污染不变式保护，完全不受影响。

### 2.3 `Offset(dst, base, off)`

由于 Phase 1 无条件为 `lea` 与 `add/sub reg, imm` 发射 `Offset`（解决“尚不知操作数是指针还是整数”的鸡生蛋问题），`Offset` 在完整 `AbstractValue` 上定义：

1. **正向**：
   - `PtrSet(m)` → `PtrSet({ r -> addOffset(b_off, off) | (r, b_off) ∈ m })`。
   - `ConstVal(S)` → 若 `off = Const(d)`，返回 `ConstVal({ v + d | v ∈ S })`（超 `M_const` 退化为 `Scalar`）；否则 `Scalar`。
   - `Scalar` → `Scalar`。
   - `FnPtr` → 降级为 `Top`（后置遍发出 `fn_ptr_arithmetic`）。
   - `Union` → 逐分量应用后重新汇聚。
2. **双寄存器 `scale == 1` 对称处理**（`lea dst, [r1 + r2 + disp]`）：
   - 若 `r1` 为 `PtrSet` 且 `r2` 为单常量 `ConstVal({c})`，以 `r1` 为基址、偏移取 `Const(disp + c)`；若 `r2` 为 `Scalar` 或多值 `ConstVal`，偏移取 `Any`。
   - 对称地，若 `r2` 为 `PtrSet` 且 `r1` 为 `ConstVal`/`Scalar`，以 `r2` 为基址按同规则计算偏移。
   - 若 `r1` 与 `r2` 均为 `PtrSet`（两指针相加无合法基址语义），将 `dst` 降级为 `Top`。
3. **反向**：若 `dem(dst)` 包含 `UsedAsPtr` 且 `off` 为 `Const(d)` 或 `Congruent(rem, s)`，向 `base` 反向传播 `UsedAsPtr`（`UsedAsPtr` 仅标记基址指针需求，不平移偏移、不强制合并任何 `Region`）。
4. **子对象与 this-adjust thunk 自动表达**：`lea ecx, [esi+0x14]` 与 thunk 中的 `sub ecx, 0x14` 均为普通 `Offset`，零特判。

### 2.4 `Call(site, target, arg_map, ret_val, is_tail)`

1. **反向目标确立**：`dem(target) ⊔= UsedAsFnPtr(site_abi_req)`。该需求沿 `Flow`、`Load` 反向传播至写入点的 `ConstVal`，将合法代码入口机械提升为 `FnPtr`。
2. **正向实参传播（caller → callee，有向 `Flow`）**：
   - 栈参数按 `arg_map` 中的偏移有向流入各候选 `target` 的入口栈槽。
   - **寄存器参数门控（严格由 callee 驱动）**：`arg_map` 虽记录全部 6 个 GPR（`eax/ecx/edx/ebx/esi/edi`）的调用点 SSA 变量，但**仅当候选函数满足 `(target.abi.reg_arg_mask & REG_BIT) != 0` 时**才建立有向 `Flow(callee_entry_reg, arg_map[reg])`。门控必须严格由 callee 而非 caller 驱动（“caller 写了 `r` ⇏ callee 需要 `r`”，因为 `eax`/`ecx`/`edx` 常作 caller-saved 临时寄存器，例如 `mov eax, [esi+4]; push eax; call cdecl_fn`）。结合 `PtrSet` 与有向 `Flow`，`__cdecl`/`__stdcall` 回调不会误吸 `ecx`，不同调用方的 `Region` 也不会交叉合并。
   - 返回值按 `Flow(ret_val, callee_ret)` 有向回传调用方；若调用方在返回后读取 `eax`/`edx`/`st0`，反向记录调用方消费证据以协助确定 `return_kind`。
3. **调用点 ABI 汇聚、普通调用透传提升与尾调用提升**：
   - 同一间接 `Call(site)` 的所有候选 `target` 共享调用点 ABI 视图：合并 `AbiSummary`（`reg_arg_mask |=`，其余字段按 §1.3(c) 有限格 `join`）。若 `ret_bytes` / `cleanup` / `return_kind` / `noreturn` 进入 `Conflict`，在后置遍发出 `abi_conflict`。
   - **普通调用透传提升（`is_tail == false`）**：当任意候选满足 `(callee.abi.reg_arg_mask & r) != 0`，且调用点 `arg_map[r]` 存在从 `caller` 入口寄存器 `entry_r` 直达该调用点的未改写路径（真实透传，且未被排除为 `caller` 自身的 callee-saved 现场保护）时，单调提升 `caller.abi.reg_arg_mask |= r`。
   - **尾调用（`is_tail == true`）**：将被调候选的完整 `AbiSummary`（`reg_arg_mask`、`ret_bytes`、`stack_arg_bytes`、`cleanup`、`return_kind` 与 `noreturn`）**全量反向并入**当前调用函数的 `AbiSummary`。沿普通透传与尾调用链 `A -> B -> C` 自动单调传递。

### 2.5 `Arith(dst, lhs, rhs, op)`

1. **`FnPtr` 算术检测**：若 `lhs` 或 `rhs` 含 `FnPtr` 分量，将 `dst` 降级为 `Top`（后置遍发出 `fn_ptr_arithmetic`）。
2. **标量与常量计算**：若 `lhs`/`rhs` 均为 `ConstVal` 且结果集合大小 `<= M_const`，可精确折叠为 `ConstVal`；否则归约为 `Scalar`（或传播 `Top`）。
3. **循环步长指针自然收敛**：循环内 `Offset(p', p, Const(step))` 与回边 `Flow(p, p')` 在 `PtrSet` 中触发 `OffsetExpr::join`，`Const(c0) ⊔ Const(c0 + step) = Congruent(emod(c0, |step|), |step|)`，无论 `step > 0` 还是 `step < 0` 均在 1 轮回边内收敛（后置遍发出 `strided_ptr_loop`）。

---

## 3. 两阶段流水线与分层全局不可变公理

### 3.1 Phase 1（单函数提取，局部可并行）与 IAT 预置

1. **CFG 构建**：消费 `function_extent` 恢复的 `NormalBody` 区间（合并 `group-ranges.tsv` 中的 `RANGE`/`INSN` 块，如 EH 尾块，与 `entries-v2.tsv`）以及 `switch_facts.h` 提供的 `SwitchTableFact`，送入 `build_cfg`。所有已证实的 switch 间接跳转保留为函数内 CFG 边，不生成 `Call`。
2. **最小 SSA 与栈帧跟踪**：在每个函数 CFG 上对 GPR32 与 `FuncStack(func_ea)`（基于 `esp`/`ebp` 差值跟踪）执行最小 SSA / 块入口变量降级，机械发射 6 种约束（其中 CFG `phi` 节点展开为多条有向 `Flow(phi_dst, incoming_i)`），并提取局部直接支配的索引范围守卫为 `AccessOffset`。
3. **IAT 与宿主覆写预置（Pre-seed）**：在任何 PE 字节注入之前，将 `PeImage::imports`、`abi/import-contracts.tsv` 预置到 `GlobalData` 对应的 IAT 槽位作为 **`locked` 外部 `FnPtr` 事实**（携带完整 `AbiSummary`）；同时将 `abi/host-overrides.tsv`（例如 `0x004E73EB` 处的 `__security_check_cookie`）预置为 **`locked` 函数 ABI 事实**，避免冷异常/中止路径（如 `__report_gsfailure` 将全部 6 个 GPR 转存进 `CONTEXT`）向调用方反向污染 `reg_arg_mask = 0x3F`。

### 3.2 分层两趟全局不可变公理（Stratified Immutable Global Data Axiom）

> **真实二进制约束**：目标二进制 `AGE.EXE__dumped.sectfix.EXE` **没有 `.rdata` 节**——虚表（vtable）与 IAT 均位于可读写的 `.data` 节中。若仅信任只读节，会漏掉全部虚表；若无条件信任全部 `.data` 初值，又会误把运行时被改写的全局变量当常量。

为此采用声音且可终止的**分层两趟求解**：

1. **Pass 1（只读节注入 + 完备全局写集收集）**：
   - 仅对满足 `in_readonly_section(addr)` 且未被 IAT 预置的 `GlobalData` 槽位注入 PE 字节初值。
   - 运行全局单调不动点求解，收集全程序对 `GlobalData` 的**完备写集 `written_global_slots`**——覆盖所有直接 `[abs]` 与间接 `PtrSet({GlobalData -> ...})` 的 `Store`，包括 `Const`、`StridedRange`、`Congruent` 与 `Any` 偏移。
   - **`Store(Top, ...)` 不污染全局写集**：当 `Store` 的基址退化为 `Top` 时，**不**向 `written_global_slots` 注入 `Any`（否则单个 `Top` 基址会把整个 `GlobalData` 全部标为可变）；该退化点已通过后置诊断 `ptrset_overflow` / `fn_ptr_arithmetic` 显式暴露，供审计与标注介入。
2. **Pass 2（未写 `.data` 注入与单调回退）**：
   - 对 `GlobalData` 上偏移为 `Const(c)` 或**有限上界** `StridedRange(base_c, s, max_c)` 的 `Load`：若目标槽位未被 IAT 预置、且与 `written_global_slots` 中全部写入偏移均不相交（`!matches`），则从 PE 镜像注入该槽位的初始字节——`width == 4` 注入 `ConstVal({u32})`（等待反向 `Demand` 提升为 `FnPtr`/`PtrSet`），其余位宽注入 `Scalar`。
   - **无界全局索引保护**：对 `GlobalData` 上无界 `StridedRange(..., +∞)`、`Congruent` 或 `Any` 的 `Load`，**绝不**扫描 PE 字节；仅读取已有 `Store`/IAT 事实，若无匹配则在后置遍发出 `indexed_access_unknown`。
   - 运行全局单调不动点求解。若 Pass 2 期间因新发现的指针/调用目标而产生了针对某个已注入 `.data` 槽位的新 `Store`，则将该槽位从已注入集合中**撤回（retract）**、并入 `written_global_slots`（记 `mutable_global_slot`），基于收缩后的注入集合重跑 Pass 2。
   - 由于 PE 镜像大小有限、已注入 `.data` 槽位集合在每次回退时严格单调缩小，外层分层循环必在有限步内终止。

### 3.3 单调性、有限终止与合流性证明

逐项核验状态空间的有限格高：

1. **`RegionId` 集合固定**：Phase 1 结束后即固定，大小 `<= |Funcs| + |AllocSites| + 1`。
2. **`PtrSet` 有界**：每个 `PtrSet` 映射至多 `K` 个键（默认 8），超限即跃升至 `Top`；每个键对应的 `OffsetExpr` 格高 `<= 2 + Ω(s) <= 66`（每次 `join` 若不相等则 `s` 严格取真因子 `gcd`，递增/递减/负偏移均无无限链）。
3. **`AbstractValue` 与槽位标记有界**：`ConstVal` 大小 `<= M_const`（超限退化为 `Scalar`）；`FnPtr.targets` 大小 `<= M_fn`（默认 2048，超限跃升为 `Top`）；`Union` 至多含 3 个独立分量（标量/常量、指针集、函数指针）；每个精确槽位的 `has_partial_write` 为单调布尔位（`false → true`，格高 1）。
4. **`Demand` 有界**：`None < {UsedAsPtr, UsedAsFnPtr} < Both`（基础高度 2）与有限高的 `AbiSummary` 乘积。
5. **`AbiSummary` 逐字段有界**：
   - `reg_arg_mask`：32 位位图仅做 `|=`（包括普通调用入口透传提升与尾调用反向提升，均仅对 `caller.abi.reg_arg_mask` 施加单调 `|=`，每函数至多 32 步翻转，保持内层不动点合流性）；
   - `stack_arg_bytes`：`Unset → Known(n)` 单调递增且封顶于 `MAX_STACK_ARG_BYTES → Unknown`（字节粒度格高上界为 `MAX_STACK_ARG_BYTES + 2`；若限定 4 字节对齐则为 `MAX_STACK_ARG_BYTES / 4 + 2`）；
   - `ret_bytes`、`cleanup`、`return_kind`、`noreturn`：均为「`Unset → 具体值 → Conflict`」高度 2 的有限格。
6. **外层分层回退有界**：Pass 2 每次回退均严格缩小有限的「已注入 `.data` 槽位集」（并设安全轮次上限，触及则发出 `round_limit_reached`）。

**结论（终止性与合流性）**：
- **终止性**：每一趟内层 worklist 均为有限高格上的单调递增算子，由 Knaster-Tarski 不动点定理必在有限步内到达唯一最小不动点；外层分层回退严格单调收缩，整体必终止。
- **合流性**：**在每一趟单调不动点（Pass 1 及每次 Pass 2）内部严格合流**，结果与约束弹出顺序完全无关；外层分层在每轮 Pass 2 到达其唯一最小不动点后统一收集新发现的写入槽位并执行确定性撤回，因此跨平台、跨运行结果完全确定。

---

## 4. 人工标注与 `locked` 优先级（可选增强，而非分析前提）

机械求解器不依赖人工标注即可运行并收敛。人工标注（来源：`abi/dataflow-overrides.tsv`）与预置契约（`abi/import-contracts.tsv`、`abi/host-overrides.tsv`）**仅**用于真正不可判定的边界（外部 DLL 回调、运行时/异常冷路径拦截如 `__security_check_cookie`、逃逸堆容器、或人工裁决的冲突消解）。

- **同构性铁律**：人工标注的内部表示与求解器原语完全同构（同为 `Flow` / `PtrSet` / `FnPtr` / `AbiSummary`），求解器核心代码中不许出现针对特定标注模式的特判分支。
- **`locked` 优先级语义**：
  - 凡标记为 `locked` 的变量值、槽位值或函数 `AbiSummary` 字段，**不可被求解器的 `join` 或跨调用 clobber 覆盖**。
  - 若求解器对一个 `locked` 节点推导出与之冲突的值或 ABI，求解器**保持 `locked` 事实不变**，并在后置遍记录对应诊断（如 `abi_conflict` 或 `missing_promoted_reg_arg`），将冲突显式化而不静默篡改锁定真源。

---

## 5. 落盘产物、Layer 3/4 映射与后置诊断

### 5.1 落盘产物（全量确定性 TSV，按主键升序排列）

| 文件 | 列定义 | 语义与 Layer 3/4 映射 |
|---|---|---|
| `regions.tsv` | `region_id`, `canonical_id`, `kind`, `size_hint`, `field_count` | `size_hint` 定义为该区域上所有已观察到的 `Const(c)` 访存中 `max(c + width)`（无定偏移访存则为 `0`）；供 Layer 3 调试与对象视图 |
| `fields.tsv` | `canonical_region`, `offset_expr`, `width`, `abstract_value`, `sources` | 区域精确槽位与步长覆盖摘要；`GlobalData` 虚表槽位与对象字段可投影为 `VTableSlotRecord` / `DataflowFactRecord` |
| `fn_ptrs.tsv` | `site_ea`, `target_kind`, `target_var`, `targets`, `abi_reg_mask`, `stack_args`, `ret_bytes`, `cleanup`, `return_kind`, `noreturn`, `source` | 直接映射至 `codegen_ir_data.h` 的 `CodegenSnapshot::indirect_abis`（`IndirectCallAbiRecord`） |
| `abi_summary.tsv` | `func_ea`, `reg_arg_mask`, `stack_args`, `ret_bytes`, `cleanup`, `return_kind`, `noreturn`, `source` | 直接映射至 `codegen_ir_data.h` 的 `CodegenSnapshot::function_abis`（`FunctionAbiRecord`） |
| `diagnostics.tsv` | `code`, `func_ea`, `ea`, `region`, `offset`, `detail` | 人工审计与 CI 门禁（`func_ea` 标注归属函数，全局诊断记 `0`） |

> **与 `codegen_ir_data.h` 的对齐说明**：`source` 取值直接对应 `RecordSource`（`auto` / `derived` / `override` / `conflict`）；`abi_reg_mask` 与 `RegArgMask` 位定义一致；`cleanup` / `return_kind` 与 `abi::CleanupOwner` / `abi::ReturnKind` 一一对应。

### 5.2 诊断告警码（后置遍发出）

**发射时机铁律**：所有诊断**一律在全局不动点收敛后的只读后置遍历（post-fixpoint pass）中发出**，绝不在 worklist 迭代中途发射，从而消除瞬态误报并保证输出确定性。

| 告警码 | 精确触发条件 | 含义 |
|---|---|---|
| `fn_ptr_arithmetic` | `Offset` 或 `Arith` 的操作数在不动点含 `FnPtr` 分量 | 函数指针参与算术/偏移运算，输出已降级为 `Top` |
| `strided_ptr_loop` | 回边 `Flow` 使 `PtrSet` 中某偏移收敛为 `Congruent` | 检测到循环步长指针（增/减均覆盖） |
| `indexed_access_unknown` | `Load` 的合成偏移为 `StridedRange`/`Congruent`/`Any` 且在目标区域无任何匹配槽位（或 `GlobalData` 无界索引读拒绝扫 PE） | 索引访问超出已观察到的字段/表范围 |
| `abi_conflict` | 同一调用点候选或某函数自身（含与 `locked` 标注）在 `ret_bytes` / `cleanup` / `return_kind` / `noreturn` 上进入 `Conflict` | 调用约定冲突，需审计或标注裁决 |
| `mutable_global_slot` | `GlobalData` 读命中 `written_global_slots` 且不在只读节（含 Pass 2 回退撤回的槽位） | 全局槽位可变，拒绝注入 PE 初值 |
| `missing_promoted_reg_arg` | `callee.abi.reg_arg_mask` 要求寄存器 `r`，但在调用点处 `r` 已被前置无关调用 clobber 或为未定义临时值，或提升结果与 `caller`/`callee` 上的 `locked` 签名冲突（注：合法的入口透传会直接提升 `caller.abi.reg_arg_mask`，**不**触发本告警） | 寄存器实参链断裂或与锁定签名冲突 |
| `ptrset_overflow` | 某变量/槽位的 `PtrSet` 键数超过上限 `K` 并拓宽为 `Top` | 指向集合过宽，需检查多态汇聚点 |
| `targets_overflow` | 某 `FnPtr.targets` 基数超过上限 `M_fn` 并拓宽为 `Top` | 间接调用候选过多，已保守退化 |
| `round_limit_reached` | 外层 Pass 2 回退轮次或 worklist 安全上限触顶 | 求解未自然收敛，结果需人工复核 |

---

## 6. 完备性对照表（对齐 `AGE.EXE` 真实反汇编，零特判验证）

| 真实二进制现象 / 案例 | 翻译后的机械约束 | 求解器涌现结果（零特判） |
|---|---|---|
| **`sub_402910`（多继承 `CAsyncOutputPin` 写入 + EH 块 + this-adjust thunk）** | `ecx`/`eax` 为对象指针（非 `esi`）；主基址与各子对象偏移写入：`Store(ecx, Const(0 / 8 / 0x14 / 0x18), ConstVal({vtbl_ea}), 4)`；SEH `fs:[0]` 被段前缀豁免忽略；EH 尾块 `0x005136D0` 经 `group-ranges.tsv` 纳入 CFG；this-adjust thunk（`sub ecx, off; jmp real_fn`）译为 `Offset(ecx', ecx, Const(-off))` + 尾调用 `Call(..., is_tail=true)` | 同一 `Region` 在 `+0, +8, +0x14, +0x18` 分别记录 `PtrSet({GlobalData -> Const(vtbl_ea)})`（经反向 `UsedAsPtr` 提升）；`PtrSet` 保留各自偏移不合并，thunk 的 `Offset` + tail `Call` 自动传递调整后的子对象指针与 ABI，无 `GlobalData+0` 污染 |
| **`sub_405730`（嵌子对象 `Reg` 虚表调用）** | `Load(vtbl, edi, Const(0xAA514), 4)` → `Load(fn, vtbl, Const(0x2C / 0x04), 4)` → `Offset(ecx, edi, Const(0xAA514))` → `Call(site, fn, {ecx}, ret, false)` | 反向 `UsedAsFnPtr` 与 `UsedAsPtr` 机械打通 `Reg`（`sub_4904D0`）虚表槽位；因无 Union-Find 盲目合并且 `ecx` 受 `reg_arg_mask` 门控与有向 `Flow` 保护，**绝不**与 `sub_402910`（`CAsyncOutputPin`）发生误合并 |
| **`sub_415640` + `sub_411900`（`0x00411A6F`）+ `sub_418FC0`（VM 索引派发表）** | `sub_415640` 处 `0x00415E06` 的 `rep stosd` 译为 `Store(edi, StridedRange(0, 4, 0xFFC), ConstVal({sub_418E30}), 4)`（经 `Offset` 平移落于 `esi+0xA509C..0xA6098` 的 `strided_writes`），后续定偏移 `Store` 写入 `0xA50A0..0xA5DE4`；`sub_411900` 前置 `test eax, eax; js; cmp eax, 400h; jge` 给出 `Load(fn, esi, StridedRange(0xA509C, 4, 0xA6098), 4)` + `Call`；跨函数 `esi` 经共同调用方（`_WinMain@16`）有向 `Flow` 连通 | `StridedRange(0xA509C, 4, 0xA6098)` 精确匹配表内全部定偏移槽位与 `rep stosd` 覆盖层，反向 `UsedAsFnPtr` 将全部 handler `ConstVal` 提升为 `FnPtr`（`M_fn = 2048` 足以容纳）并共享调用点 ABI；同一 `esi` 上 `+0xAA514` 处的 `Reg` 子对象既在范围之外又受零污染不变式保护，完全不受污染，**无需 `dispatch_table` 标注** |
| **`0x0051D524`（`.data` 中未被加载的 CRT 表）** | 没有任何 `Load`/`Call` 指向该 `GlobalData` 区间 | 无 `Load` 触发 Pass 2 注入、无 `Call` 施加 `UsedAsFnPtr`，且 `GlobalData` 上的无界 `StridedRange(..., +∞)`/`Congruent`/`Any` 读不扫描 PE 字节，该表**自然且安全地排除** |
| **增/减循环步长指针** | 循环内 `Offset(p', p, Const(±step))` 与回边 `Flow(p, p')` | 回边 `join` 将 `Const(c0)` 收敛为 `Congruent(emod(c0, step), step)` 并于后置遍发出 `strided_ptr_loop`，无论递增或递减均在有限步内合流收敛 |
| **`A -> B -> C` tailjmp ABI 提升** | `A` 尾调 `Call(site1, B, reg_map, _, true)`，`B` 尾调 `Call(site2, C, reg_map, _, true)`，`C` 读寄存器 `r` | `C` 的完整 `AbiSummary`（`reg_arg_mask` / `ret_bytes` / `stack_arg_bytes` / `cleanup` / `return_kind` / `noreturn`）沿 `is_tail` 边反向单调并入 `B`，再并入 `A` |
| **`FnPtr` 算术** | `Offset` 或 `Arith` 的操作数含 `FnPtr` | 输出降级为 `Top`，后置遍发出 `fn_ptr_arithmetic` |
