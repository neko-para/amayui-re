# 上下文敏感堆分配与参数化返回摘要详细设计（Context-Sensitive Heap & Parameterized Return Summary）

> **日期**：2026-12-30
> **版本**：v1.1（增量扩展自 `design.md` v2.2 + v2.3 `ret_var`/`HeapOrParam` 基线）
> **前置提案**：`2026-12-30-context-sensitive-heap-proposal.md`（方案 B 已通过方向评审）
> **目标实现目录**：`apps/age-engine/src/dataflow/`（与 `apps/age-engine/tests/unified_dataflow_guard.cpp`）
>
> **修订记录（`v1 → v1.1`, 2026-12-30，回应独立设计复审）**：
> - **[P0-1]** §3.4 收紧 `FreshAlloc` 的 V2 `FuncStack` 豁免：只要函数含任意未静态证明 `stack_arg_bytes == Known(0)` 的其他 `Call`，即禁止 `alloc_derived(F, ci)` 的任何栈槽暂存豁免（杜绝 `push p; call memset; pop eax` 与 `mov [esp], p; call memset; mov eax, [esp]` 绕过）。
> - **[P0-2]** §3.2 & §6 修复无契约外部桩初值：`ret_var == kInvalidVar` 的函数仅在 `locks.reg_arg_mask == true` 时取 `initial_abi.reg_arg_mask`，否则保守取 `0x3F`；§6 纳入 `unified_extract.cpp` `ImportContract::to_abi_summary()` 对 `__stdcall`/`__cdecl` 置 `abi.locks.reg_arg_mask = true` 的 2 行小改。
> - **[P0-3]** §3.4 / §3.5 / §5.3 将 `FreshAlloc` 纯度从函数级改为跨过程不动点前按调用点静态预计算的 `impure_alloc_site(F, ci)`，确保跨过程工作表严格单调与合流。
> - **[P0-4]** §1.3 / §3.3 / §6 消除跨 `Call` `esp` 漂移防护与零 IR 变更的矛盾：凡函数含未静态证明 `ret_bytes == 0` 的 `Call`，一期直接静态禁用该函数的全部 `FuncStack` 槽位透传（`push/pop` 寄存器保存仍走纯 `Flow` 不受影响）。
> - **[P1-1]** §7.2 补全 4 条定向反例守卫：`G4(d)`、`G4(e)`、`G6(e)`、`G9(d)`。
> - **[P2-1/2/3]** 明确 `ConstOnly(C)` 非空不变量（§2.1/§2.4）、补齐锁定 IAT 槽 `consts.empty()` 校验（§3.1）、显式处理一元 `Arith`（`c.rhs == kInvalidVar`，§3.5）。

---

## 1. 概述与定位

### 1.1 与 `design.md` v2.2 的增量关系

`design.md` v2.2 定义了一套上下文不敏感的 4 原语、6 约束、双向单调不动点求解器（Pass 1 只读节 + Pass 2 未写 `.data` 注入与回退）。在补齐 `FunctionMeta::ret_var` 与外部调用点 `HeapOrParam(site_id)` 后，真实二进制 `AGE.EXE` 暴露出两类共享返回点汇聚溢出问题：

1. **共享分配包装链**（如 `operator new → malloc → _nh_malloc → _heap_alloc → [__imp_HeapAlloc]`）：全程序所有调用点共享同一个内层 `HeapOrParam(inner_site)`，并经由共享 `fmeta.ret_var` 传播，导致所有堆对象混入同一区域或触发 `ptrset_overflow`。
2. **共享形参透传返回函数**（如返回 `this` 的构造函数、`this`-adjust thunk）：超过 `K = 8` 个不同区域的调用点汇入共享 `fmeta.ret_var`，触发 `ptrset_overflow` 跃升为 `Top`，进而污染调用方（例如 `global 0x55E1BC` 从精确堆指针退化为 `top`）。

本设计作为 `design.md` v2.2 的**正交增量层**，采用**方案 B：参数化返回摘要（Parameterized Return Summary）**：
- 在 Phase 1（单函数约束提取）与 Phase 2（Pass 1 / Pass 2 全局双向求解）之间插入 **Phase 1.5（求解前静态摘要推导）**；
- Phase 1.5 为每个内部函数推导出只读的 `ReturnSummary`；
- Phase 2 求解期间，`ReturnSummary` 表**严格只读**，仅在 `ConstraintKind::Call` 的返回值转移中按摘要分派，**不修改** 4 个核心原语、6 种约束的既有语义，也**不改变** Pass 1 / Pass 2 的分层回退机制。

### 1.2 已裁决原则

1. **方案 B（参数化返回摘要）**：不做全量 1-CFA 克隆，也不通过放大 `PtrSet` 上限 `K` 掩盖误合并。
2. **Phase 1.5 与 Phase 2 彻底解耦**：摘要在求解前静态不动点一次性算出；Phase 2（Pass 1 及所有 Pass 2 回退轮次）中摘要严格不可变、不动态降级，无条件保证 `RegionId` 集合有限固定、内层单调性与合流性、以及 Pass 2 撤回重跑语义。
3. **零特判原则（Zero Special-Case）**：不按 EA、函数名、模块名、CRT 符号名或调用模式写任何硬编码规则；只看约束图数据流、`program.initial_regions` 中的锁定 IAT 槽位、以及函数 `AbiSummary`。

### 1.3 显式能力边界（Explicit Scope & Limitations）

1. **隔离调用方返回值，不隔离被调函数内部形参汇聚**：
   - 方案 B 通过绕开共享 `F.ret_var`，将每个调用方的 `ret_val` 完全隔离（例如 12 个不同区域调用同一个 `return this` 构造函数 `F`，每个调用方都精确保留各自的 `PtrSet`，零 `ptrset_overflow`）。
   - **但**方案 B **不**克隆 `F` 的函数体，也不隔离 `F` 内部入口变量 `F.entry_regs[r]` 的多调用点汇聚。当同一个共享函数 `F` 被超过 `K = 8` 个不同 `RegionId` 调用时，`F.entry_regs[r]` 本身仍会触发 `ptrset_overflow` 跃升为 `Top`（进而导致 `F` 内部通过 `entry_r` 执行的 `Store` 退化为 `Store(Top, ...)`，无法写回各调用方区域）。
   - 针对热点被调函数入口形参溢出的按需克隆 / 字段写入重放，留作后续独立阶段，不在本设计范围内。
2. **栈参透传的一期边界**：
   - 摘要格与 Phase 1.5 / Phase 2 算法在数据结构上完整支持 `Reg(Gpr32)` 与 `StackArg(int64_t)` 两类参数来源；
   - 但 `unified_extract.cpp` 一期尚未自动填充 `FunctionMeta::entry_stack_args` 与 `Call.arg_map[stack_off]`，因此一期从真实二进制自动生效的是全部 6 个 GPR（覆盖 MSVC `__thiscall` 的 `ecx` 与 `__fastcall` 的 `ecx`/`edx`），栈参透传在手工构造的 `UnifiedProgram` 单测与二期提取器补齐后无缝生效。
3. **`FuncStack` 槽位透传的一期边界**：
   - 因 `UnifiedProgram` 不携带 CFG 基本块且 `unified_extract.cpp` 当前在 `Call` 后不为 `esp` 分配新 SSA `VarId`，一期凡函数 `F` 内含任一未静态证明 `ret_bytes == 0` 的 `Call`，即静态禁用 `F` 的全部 `FuncStack` 槽位透传（退化为纯 `Flow`/`Offset` 路径；典型 `push esi; mov esi, ecx; ...; mov eax, esi; pop esi; ret` 走纯 `Flow` 不受影响）。若实测发现 `ebp`-frame 跨 `stdcall` 暂存 `this` 影响精度，可在二期通过给 `Call` 后 `esp` 分配新 SSA `VarId` 解锁。

---

## 2. 形式化摘要格（`ReturnSummary`）

### 2.1 数据结构与格定义

为每个函数（以及 Phase 1.5 函数内每个 SSA 变量）定义有限高摘要格 `ReturnSummary`：

```text
ParamSource ::=
  | Reg(gpr: Gpr32)                // 6 个可作实参的 GPR：EAX / ECX / EDX / EBX / ESI / EDI
  | StackArg(stack_off: int64_t)   // 入口栈参偏移（0, 4, 8, ...；一期接口预留）

ReturnSummary ::=
  | Unset                                                       // ⊥：尚未到达任何返回定义（如 noreturn 或迭代初值）
  | ConstOnly(consts: BoundedSet<u32>, 1 <= |consts| <= M_sconst)
                                                                // 仅由非空有限 32 位常量集组成（如失败分支 return 0）；
                                                                // 不变量：!consts.empty()，空集必须归一化为 Unset
  | Param(src: ParamSource, off: int64_t,                       // 形参 src 经定偏移 off（字节）透传，
          consts: BoundedSet<u32>, |consts| <= M_sconst)        // 可选并入有限常量集（如 if (!p) return 0; return this;）
  | FreshAlloc(consts: BoundedSet<u32>, |consts| <= M_sconst)   // 纯新鲜分配结果（零写/零传参/零逃逸），
                                                                // 可选并入有限常量集（如 if (!p) return NULL;）
  | General                                                     // ⊤：不可参数化，Phase 2 退回原有 fmeta.ret_var 路径
```

- **规范化不变量**：`ConstOnly(C)` 严格要求 `!C.empty()`；任何构造路径若得到空常量集则归一化为 `Unset`（防止 `ConstOnly({})` 与 `Unset` 形成双底元破坏偏序唯一性）。

- **常量集上界 `M_sconst`**：默认复用 `SolverConfig::max_const_vals`（64），也可在 `SolverConfig` 中独立配置（默认 `max_summary_consts = 16`，超界即退化为 `General`）。
- **设计理由（为何仅允许定偏移 `int64_t` 而非 `Congruent`）**：
  - 真实二进制中的构造函数（`off = 0`）、`this`-adjust thunk（`off = -d`）与嵌子对象 getter（`off = +d`）均为精确常偏移；
  - 限制为精确 `int64_t` 偏移可保证不同偏移汇聚（如递归递增 `p + 4`）一步跃升至 `General`，避免循环偏移在摘要格中振荡，同时保持格高极小且代数律平凡成立。
- **为何引入 `ConstOnly(C)`**：
  - CRT 分配器（`if (size > MAX) return 0; return heap_alloc(size);`）与安全包装函数（`if (!p) return 0; return p;`）均包含纯常量返回分支。`ConstOnly(C)` 作为 `Unset` 与 `Param` / `FreshAlloc` 之间的中间格元，使多分支汇聚满足严格结合律与交换律。
  - 在 Phase 2 中，`ConstOnly` **不**绕开 `fmeta.ret_var`（仅 `Param` 与 `FreshAlloc` 触发特化路径），以完整保留常量返回值上的反向 `Demand` 提升语义（例如恒定返回某全局地址或函数地址的 getter）。

### 2.2 偏序与 `join`（`⊔`）算子

定义偏序 `⊑`：
- `Unset ⊑ x ⊑ General`（对任意 `x`）；
- `ConstOnly(C1) ⊑ ConstOnly(C2)` 当且仅当 `C1 ⊆ C2`；
- `ConstOnly(C1) ⊑ FreshAlloc(C2)` 当且仅当 `C1 ⊆ C2`；
- `ConstOnly(C1) ⊑ Param(s, d, C2)` 当且仅当 `C1 ⊆ C2`；
- `FreshAlloc(C1) ⊑ FreshAlloc(C2)` 当且仅当 `C1 ⊆ C2`；
- `Param(s1, d1, C1) ⊑ Param(s2, d2, C2)` 当且仅当 `s1 == s2 ∧ d1 == d2 ∧ C1 ⊆ C2`。

对应的最小上界 `join_summary(a, b)`（严格对称、结合、交换、幂等、单调）：

| `a` \ `b` | `Unset` | `ConstOnly(C2)` | `Param(s2, d2, C2)` | `FreshAlloc(C2)` | `General` |
|---|---|---|---|---|---|
| **`Unset`** | `Unset` | `ConstOnly(C2)` | `Param(s2, d2, C2)` | `FreshAlloc(C2)` | `General` |
| **`ConstOnly(C1)`** | `ConstOnly(C1)` | `bounded_const(C1 ∪ C2)` | `bounded_param(s2, d2, C1 ∪ C2)` | `bounded_fresh(C1 ∪ C2)` | `General` |
| **`Param(s1, d1, C1)`** | `Param(s1, d1, C1)` | `bounded_param(s1, d1, C1 ∪ C2)` | 若 `s1 == s2 ∧ d1 == d2`：`bounded_param(s1, d1, C1 ∪ C2)`；否则 `General` | `General` | `General` |
| **`FreshAlloc(C1)`** | `FreshAlloc(C1)` | `bounded_fresh(C1 ∪ C2)` | `General` | `bounded_fresh(C1 ∪ C2)` | `General` |
| **`General`** | `General` | `General` | `General` | `General` | `General` |

其中：
- `bounded_const(U)` = `|U| <= M_sconst ? ConstOnly(U) : General`；
- `bounded_param(s, d, U)` = `|U| <= M_sconst ? Param(s, d, U) : General`；
- `bounded_fresh(U)` = `|U| <= M_sconst ? FreshAlloc(U) : General`。

**有限格高证明**：
任意严格递增链最多经历：
`Unset` → `ConstOnly(C_0)` → … → `ConstOnly(C_k)` → (`Param(s, d, C_k)` 或 `FreshAlloc(C_k)`) → … → (`Param/FreshAlloc(C_m)`) → `General`，
其中 `0 <= |C_0| < ... <= |C_m| <= M_sconst`。
总格高严格受限于 **`H(ReturnSummary) <= M_sconst + 3`**（当 `M_sconst = 16` 时格高 `<= 19`；复用 `M_const = 64` 时格高 `<= 67`）。

### 2.3 定偏移平移算子 `shift_summary(s, delta)`

用于局部 `Offset(dst, base, Const(delta))` 与跨过程 `Param` 组合（对 `Unset` 严格，对 `General` 吸收）：

```text
shift_summary(Unset, delta)                = Unset
shift_summary(General, delta)              = General
shift_summary(ConstOnly(C), delta)         = ConstOnly({ static_cast<u32>(add_i64_wrap(v, delta)) | v ∈ C })
shift_summary(Param(src, d, C), delta)     = Param(src, add_i64_wrap(d, delta),
                                                   { static_cast<u32>(add_i64_wrap(v, delta)) | v ∈ C })
shift_summary(FreshAlloc(C), delta)        = (delta == 0) ? FreshAlloc(C) : General
```

> **说明**：对 `FreshAlloc` 施加非零偏移（`delta != 0`，如在分配器内部返回 `p + 8` 跳过自定义头部）降级为 `General`。原因在于 Phase 2 的 `FreshAlloc` 仅实例化 `HeapOrParam(outer_site) + Const(0)`；跳过自定义头部的分配器几乎必然同时写入头部元数据，本就应降级为 `General` 以避免丢失头部写与偏移错位。

### 2.4 跨过程组合算子 `compose_call_summary(callee_sum, call, local_env)`

给定当前函数 `F` 内的一条 `Call` 约束、局部摘要环境 `local_env: VarId → ReturnSummary`、以及单个已解析候选函数 `g` 的当前摘要 `callee_sum`（对外部/无体函数 `g`，其等效摘要视为 `FreshAlloc({})`）：

```text
compose_call_summary(Unset, call, local_env)          = Unset
compose_call_summary(General, call, local_env)        = General
compose_call_summary(ConstOnly(C), call, local_env)   = ConstOnly(C)
compose_call_summary(FreshAlloc(C), call, local_env)  = FreshAlloc(C)
compose_call_summary(Param(src, d, C), call, local_env):
  1. 在 call.arg_map 中查找匹配 src 的实参变量 arg_v（Reg(r) 匹配 ab.reg == r；StackArg(o) 匹配 ab.stack_off == o）。
  2. 若未找到 arg_v 或 arg_v == kInvalidVar → 返回 General。
  3. 取 arg_sum = local_env[arg_v]。
  4. 若 arg_sum 含 FreshAlloc：返回 General（见 §3.4：分配结果作为实参传入任何消费它的 Call 必触发纯度违规，此处双保险兜底）。
  5. 否则返回 C.empty() ? shift_summary(arg_sum, d)
                        : join_summary(shift_summary(arg_sum, d), ConstOnly(C))。
```

**单调性**：`shift_summary` 与 `join_summary` 均在 `ReturnSummary` 格上保序，因此 `compose_call_summary` 对 `(callee_sum, local_env)` 双参数单调。

---

## 3. Phase 1.5：求解前静态摘要推导算法

Phase 1.5 在 `solve_unified` 的最开始（Pass 1 之前）运行一次，输入为只读的 `UnifiedProgram`（以及 `SolverConfig`），输出为只读表 `std::map<guest_ea, ReturnSummary>`。

### 3.1 预步骤 A：静态调用目标解析（含 1 步锁定 IAT `Load`）

Phase 1.5 不依赖 Phase 2 的动态指向求解，因此仅静态识别两类确定性调用目标：

1. **直接调用目标**：
   - 沿函数内纯 `Flow` 边（支持 0 或多步寄存器传递，如 `mov eax, fn; call eax`）反向追踪 `call.target` 的唯一来源集合；
   - 若所有来源变量的 `initial_val` 均满足 `has_fn() && !is_top && !has_scalar && !has_ptr && consts.empty()`，则合并其 `fn_targets`。
2. **锁定 IAT 间接调用目标（`call [__imp_HeapAlloc]` / `mov esi, [__imp_HeapAlloc]; call esi`）**：
   - 在 `unified_extract.cpp` 中，`preseed_iat_imports` 已将所有导入槽位写入 `program.initial_regions[RegionId::global_data()].fields[slot_ea]`，且置 `locked = true`、`val = FnPtr({slot_ea}, abi)`；
   - 而 `call dword ptr [slot_ea]` 被提取为：
     - `gbase = Var(initial_val = PtrSet({GlobalData -> Const(slot_ea)}))`
     - `Load(tmp, gbase, AccessOffset::Const(0), width = 4)`
     - （可选 0 或多步 `Flow`）→ `Call(..., target = tmp, ...)`。
   - 因此，当 `call.target` 经由局部 `Flow` 链回溯到 `Load(dst, base, off, width)` 且满足：
     - `width == 4` 且 `off == AccessOffset::Const(disp)`；
     - `base` 经局部定偏移静态跟踪精确指向 `GlobalData + base_ea`（唯一区域、精确常偏移）；
     - `slot_ea = add_i64_wrap(base_ea, disp)` 在 `program.initial_regions[GlobalData].fields` 中存在对应的 `FieldSlot`；
     - 该槽位满足 `slot.locked == true && slot.val.has_fn() && !slot.val.is_top && !slot.val.has_scalar && !slot.val.has_ptr && slot.val.consts.empty()`；
     则静态解析出 `slot.val.fn_targets`！
3. **其余所有情况**（虚表调用 `[ecx+0x10]`、函数指针参数、未锁定全局槽、多源汇合含非 `FnPtr`、或目标集为空）：
   - 标记该调用点为 **`unresolved = true`**。

### 3.2 预步骤 B：静态 `reg_arg_mask` 闭包（服务 `FreshAlloc` 纯度判定）

`unified_extract.cpp` 在每个 `Call.arg_map` 中无条件绑定全部 6 个 GPR（`eax/ecx/edx/ebx/esi/edi`）。为避免真实 CRT 分配器在持锁/解锁路径上误杀（例如 `call HeapAlloc; mov esi, eax; call _unlock; mov eax, esi; ret`，其中 `_unlock` 为 `__cdecl` 且不读 `esi`），同时绝不放过构造函数（`call Foo::Foo` 读 `ecx`），Phase 1.5 先计算静态 `static_reg_mask: Map<guest_ea, u8>`：

1. **初始化**：
   - 对 `program.functions` 中**内部有体函数**（`F.ret_var != kInvalidVar`）：初值取 `static_cast<u8>(F.initial_abi.reg_arg_mask)`；
   - 对 `program.functions` 中**无体/外部桩**（`F.ret_var == kInvalidVar`，含 `preseed_iat_imports` 注册的导入槽与无体 host-override）：**仅当** `F.initial_abi.locks.reg_arg_mask == true` 时取 `static_cast<u8>(F.initial_abi.reg_arg_mask)`，否则一律保守取 `0x3F`（防止无契约 IAT 槽因缺省 `None` 被误判为不消费任何寄存器）；
   - 对未登记在 `program.functions` 中的任意外部函数：保守取 `0x3F`。
2. **静态不动点迭代**（6 bit 位图，全程序单调 `|=`，极快收敛）：
   - 遍历每个内部函数 `F` 内的 `Call` 约束：
     - 若 `call` 为 `unresolved`：
       - 若 `call.is_tail` 或 `call.passthrough_reg_mask != 0`，对 `F` 保守施加 `static_reg_mask[F] |= (call.is_tail ? 0x3F : call.passthrough_reg_mask)`（若 `F.initial_abi.locks.reg_arg_mask` 为真则不覆盖锁定值）。
     - 若 `call` 已静态解析为候选集 `T`：令 `m = |_{g ∈ T} static_reg_mask[g]`：
       - 若 `call.is_tail`：`static_reg_mask[F] |= m`；
       - 若 `!call.is_tail`：`static_reg_mask[F] |= (m & call.passthrough_reg_mask)`。
3. **调用点消费掩码**：对任意 `Call`，定义 `call_consumed_regs(call)`：
   - 若 `call` 为 `unresolved`：`0x3F`（保守认为消费全部 6 GPR）；
   - 否则：`|{ static_reg_mask[g] | g ∈ T }`。

### 3.3 预步骤 C：`FuncStack` 局部定偏移跟踪与安全单槽暂存规则（P0-4）

为覆盖 MSVC 将 `this`（或分配结果）暂存至局部栈槽的模式（如 `mov [ebp-4], ecx; ...; mov eax, [ebp-4]` 或无跨 `Call` 栈平衡漂移的 `mov [esp], ecx; ...; mov eax, [esp]`），在每个函数 `F` 内执行以下静态局部预分析：

1. **局部 `FuncStack(F)` 定偏移分析**（`stack_off[v]: Unset | Exact(int64_t c) | Unknown`）：
   - **初值**：`v.initial_val` 若精确为 `PtrSet({FuncStack(F) -> Const(c)})`（如入口 `esp` 为 `Exact(0)`），则 `stack_off[v] = Exact(c)`；其余为 `Unset`。
   - **传播**：
     - `Flow(dst, src)`：`stack_off[dst] ⊔= stack_off[src]`（不同偏移 `join` 为 `Unknown`）；
     - `Offset(dst, base, Const(d))`：若 `stack_off[base] == Exact(c)`，则 `stack_off[dst] ⊔= Exact(add_i64_wrap(c, d))`；若 `base` 为 `Unknown` 或 `off` 非 `Const`，则 `Unknown`；
     - `Offset`（双寄存器） / `Arith`：若任一操作数非 `Unset`，结果置 `Unknown`（标记可能衍生自栈指针）。
   - **跨 `Call` 的 `esp` 漂移防护（一期零 IR 变更严格退化规则）**：因 `UnifiedProgram` 不携带 CFG 基本块且 `unified_extract.cpp` 当前在 `Call` 后不为 `esp` 分配新 SSA `VarId`，无法仅凭约束图静态追踪跨 `stdcall`/`thiscall` 调用后的 `esp` 清栈漂移。因此一期采用严格静态退化规则：
     - 若函数 `F` 内存在**任一** `Call` 未静态证明 `ret_bytes == 0`（即 `call` 为 `unresolved`，或静态候选集 `T` 中存在任一 `g` 不满足 `g ∈ program.functions && g.initial_abi.ret_bytes == RetBytesLat::known(0)`——对无体外部桩需 `locks.ret_bytes == true`），则**直接禁用函数 `F` 的全部 `FuncStack` 槽位透传**（退化为纯 `Flow`/`Offset` 路径）。
     - 注：典型的寄存器保存恢复模式 `push esi; mov esi, ecx; ...; mov eax, esi; pop esi; ret` 全程走纯 `Flow`，完全不依赖 `FuncStack` 槽位透传，因此不受本退化规则影响；若实测发现 `ebp`-frame 跨 `stdcall` 暂存 `this` 影响精度，可在后续二期于 `unified_extract.cpp` 中为 `Call` 后的 `esp` 分配新 SSA `VarId` 以解锁。
2. **安全单槽透传的前置条件（全部必须同时满足）**：
   - **条件 1（无栈地址逃逸）**：函数 `F` 内不存在任何 `stack_off[v] != Unset` 的变量 `v` 出现在：
     - 任意 `Store` 的源操作数 `src`（如 `lea eax, [ebp-4]; push eax` 或 `mov [esi], eax`）；
     - 任意 `Call` 的有效实参（`ab.stack_off` 存在，或 `ab.reg` 命中 `call_consumed_regs(call)`）；
     - `F.ret_var`（或尾调用返回值）。
   - **条件 2（无非定偏移栈写）**：函数 `F` 内不存在任何 `Store(base, acc_off, src, width)`，使得 `stack_off[base] == Unknown`，或 `stack_off[base] == Exact(c)` 但 `acc_off` 不是 `AccessOffset::Const(d)`。
   - **条件 3（目标槽位 `c` 无重叠/非全宽写）**：对某个对齐的 4 字节栈槽 `c`（`emod(c, 4) == 0`），遍历 `F` 内所有指向 `FuncStack(F)` 的 `Store(base, Const(d), src, width)`（令 `w_off = c_base + d`）：
     - 若存在任意写与 `[c, c + 4)` 重叠，但并非精确 `w_off == c && width == 4`（例如子字写、8 字节写、非对齐重叠写），则槽位 `c` 标记为 **不安全（`unsafe_slot`）**。
   - **透传语义（Flow-Insensitive 槽位汇聚）**：
     - 对满足条件 1–3 的安全槽位 `c`，令 `slot_writers[c]` 为 `F` 内所有精确写入 `(w_off == c, width == 4)` 的 `Store.src` 变量集合；
     - 在函数 `F` 的局部摘要不动点中，每条写入槽位 `c` 的 `Store` 将 `local_env[src]` `join` 到 `slot_summary[c]`；
     - 每条精确读取 `(r_off == c, width == 4)` 的 `Load(dst, ...)` 将 `slot_summary[c]` `join` 到 `local_env[dst]`。
     - **天然防二次覆盖**：若槽位 `c` 在函数内被先后写入 `in_ecx` 与某个其他标量/指针，`slot_summary[c]` 会自动 `join` 两者并退化为 `General`（若第二次写入常量 `0`，则精确得到 `Param(Ecx, 0, {0})`），绝不会错把旧值当成唯一值！

> **寄存器保存恢复说明（P0-4）**：对于 `push esi; mov esi, ecx; ...; mov eax, esi; pop esi; ret`，`unified_extract.cpp` 生成的数据流为 `in_ecx → Flow → esi1 → Flow → eax1 → Flow → fmeta.ret_var`，全程不经过 `FuncStack`（`push esi` / `pop esi` 读写的是被保护的旧 `esi`），因此无需任何额外规则即被纯 `Flow` 传播自然覆盖。

### 3.4 `FreshAlloc` 纯度与无写/无逃逸判定（P0-1 & P0-3 阻断项）

为彻底防止将工厂函数（如 `p = operator new(sz); p->vtable = ...; return p;` 或 `p = operator new(sz); Foo::Foo(p); return p;`）误判为 `FreshAlloc` 从而丢失字段写入，**同时**保证跨过程不动点严格单调与合流（消除函数级纯度在双调用场景下的非单调/顺序依赖），Phase 1.5 在跨过程不动点开始**之前**，按调用点静态预计算布尔表 **`impure_alloc_site(F, ci)`**：

1. **按调用点静态计算 `alloc_derived(F, ci)` 闭包**（完全不依赖 `global_summaries`）：
   - 对函数 `F` 内每条 `Call` 约束 `ci`：
     - 若 `ci.is_tail == true && ci.ret_val == kInvalidVar`：该尾调用直接将分配结果返回调用方，函数 `F` 后续无指令可对其写入或逃逸，恒置 `impure_alloc_site(F, ci) = false`。
     - 若 `ci.ret_val != kInvalidVar`：仅以 `ci.ret_val` 为**唯一初始种子**，在函数 `F` 内沿静态约束做前向传播至饱和：
       - `Flow(dst, src)`：`src ∈ alloc_derived(F, ci) ⇒ dst ∈ alloc_derived(F, ci)`；
       - `Offset(dst, base, ...)` / `Offset(dst, base, _, opt_base2)`：任一基址 `∈ alloc_derived(F, ci) ⇒ dst ∈ alloc_derived(F, ci)`；
       - `Arith(dst, lhs, rhs, _)`：任一有效操作数（注意一元运算 `rhs == kInvalidVar`）`∈ alloc_derived(F, ci) ⇒ dst ∈ alloc_derived(F, ci)`；
       - 安全栈槽暂存（**仅当满足下方 V2 的严格豁免前提时**）：若 `src ∈ alloc_derived(F, ci)` 写入安全栈槽 `c`，则所有读取槽位 `c` 的 `Load(dst, ...)` 使 `dst ∈ alloc_derived(F, ci)`。
2. **判断函数 `F` 是否允许 `FuncStack` 暂存豁免（P0-1 收紧规则）**：
   - 定义 `allow_stack_spill_for_alloc(F, ci)` 为真，**当且仅当**：
     - 函数 `F` 满足 §3.3 的 `FuncStack` 槽位透传前提（未被跨 `Call` 规则禁用）；**且**
     - 函数 `F` 内除 `ci` 之外的**全部其他 `Call`** 均已静态解析，且每个候选 `g` 均已静态证明不消费任何栈参（即 `g ∈ program.functions && g.initial_abi.stack_arg_bytes == StackArgBytes::known(0)`，对无体外部桩还要求 `g.initial_abi.locks.stack_arg_bytes == true`）。
   - **理由**：现有 `unified_extract.cpp` 中 `push` 发射普通 `Offset + Store`（无 `is_push` 标记）且 `Call.arg_map` 不含 `stack_off`。一旦函数 `F` 含任意可能消费栈参的其他 `Call`（如 `push p; call memset; pop eax; ret` 或 `sub esp, 4; mov [esp], p; call memset; mov eax, [esp]; ret`），必须彻底禁止 `alloc_derived(F, ci)` 的任何 `FuncStack` 暂存豁免，任何对 `FuncStack` 的 `Store` 直接判定不纯！
3. **违规检查（任一命中即置 `impure_alloc_site(F, ci) = true`）**：
   - **V1（向分配内存写入）**：存在 `Store(base, off, src, width)` 且 `base ∈ alloc_derived(F, ci)`（覆盖定偏移写字段、写 vtable、`rep stosd` 清零、非定偏移写等全部情形）。
   - **V2（经内存逃逸）**：存在 `Store(base, off, src, width)` 且 `src ∈ alloc_derived(F, ci)`，**除非**同时满足：① `allow_stack_spill_for_alloc(F, ci) == true`；② 该 `Store` 写入 §3.3 的安全私有 `FuncStack(F)` 槽 `c`（`width == 4`）；③ 槽位 `c` 在本函数内存在至少一条精确读取 `Load`。凡不满足者（包括一切含其他栈参 `Call` 的函数内的栈写入、全局写入、形参区域写入）一律判定 `impure_alloc_site(F, ci) = true`！
   - **V3（作为实参传入任何 `Call`）**：存在 `Call(site, target, arg_map, ...)`，使得：
     - 存在 `ab.stack_off.has_value()` 且 `ab.src_var ∈ alloc_derived(F, ci)`；**或**
     - 存在 `ab.reg.has_value()` 且 `ab.src_var ∈ alloc_derived(F, ci)` 且 `(call_consumed_regs(call) & static_cast<u8>(reg_arg_bit(*ab.reg))) != 0`。
     - （对 `unresolved` 间接调用及无契约外部桩，`call_consumed_regs == 0x3F`，任何寄存器携带 `alloc_derived(F, ci)` 均判不纯；对锁定 `reg_arg_mask == 0` 的 `__cdecl`/`__stdcall` 函数如 `_unlock`，暂存在 `esi` 中的分配指针不被误杀。）
   - **V4（作为调用目标）**：存在 `Call` 且 `call.target ∈ alloc_derived(F, ci)`。
4. **单调用点隔离与单调降级语义**：
   - `impure_alloc_site(F, ci)` 仅作用于调用点 `ci` 本身（见 §3.5 静态过滤映射），**不**连坐同一函数内其他独立的调用点（例如 `call #2` 的逃逸不误杀 `call #1` 的纯 `FreshAlloc`，也不破坏 `return this` 构造函数的 `Param(Reg(Ecx), 0, {})` 摘要）。

### 3.5 函数内局部摘要推导与跨过程工作表不动点

#### (a) 单函数评估 `eval_function_summary(F, global_summaries)`

给定当前全局摘要表 `global_summaries`，对函数 `F` 执行局部工作表不动点：
1. **初始化 `local_env[v]`**：
   - `F.entry_regs[g]`（`g ∈ {Eax, Ecx, Edx, Ebx, Esi, Edi}`）→ `Param(Reg(g), 0, {})`；
   - `F.entry_stack_args[off]` → `Param(StackArg(off), 0, {})`；
   - 满足 `v.initial_val.has_const() && !v.initial_val.has_ptr() && !v.initial_val.has_fn() && !v.initial_val.has_scalar && !v.initial_val.is_top` 的常量变量 → `ConstOnly(v.initial_val.consts)`；
   - 其他变量（含 `v.initial_val` 为 `Scalar`/`PtrSet`/`FnPtr`/`Top` 的变量，以及 `esp`/`ebp`）→ 若 `!v.initial_val.is_bottom()` 则 `General`，否则 `Unset`。
   - 若 `v` 被人工 `locked`（`program.vars[v].locked == true`）→ 直接置 `General`（尊重人工锁定值，走 Phase 2 原路径）。
2. **局部传播规则**（对 `F` 的全部约束迭代至局部不动点）：
   - `Flow(dst, src)`：`local_env[dst] ⊔= local_env[src]`。
   - `Offset(dst, base, off)`：
     - 若单基址且 `off == OffsetExpr::Const(d)`：`local_env[dst] ⊔= shift_summary(local_env[base], d)`；
     - 否则（双寄存器或非 `Const` 偏移）：若 `local_env[base] != Unset`（或 `opt_base2 != Unset`），`local_env[dst] ⊔= General`。
   - `Arith(dst, lhs, rhs, op)`：
     - **一元运算（`c.rhs == kInvalidVar`，如 `Not` / `Neg`）**：不得索引 `local_env[c.rhs]`；若 `local_env[c.src]` 为 `ConstOnly` 且可精确折叠且结果非空 `<= M_sconst`，则折叠为 `ConstOnly`，否则若 `local_env[c.src] != Unset` 则 `local_env[dst] ⊔= General`。
     - **二元运算（`c.rhs != kInvalidVar`）**：若 `local_env[c.src]` 与 `local_env[c.rhs]` 均为 `ConstOnly` 且可精确常量折叠（与 `eval_arith_value` 同构，结果非空 `<= M_sconst`），则折叠为 `ConstOnly`；否则，只要任一操作数非 `Unset`，`local_env[dst] ⊔= General`。
   - `Load(dst, base, acc_off, width)`：
     - 若 `width == 4` 且命中 §3.3 的安全 `FuncStack(F)` 单槽 `c`：`local_env[dst] ⊔= slot_summary[c]`；
     - 否则：`local_env[dst] ⊔= General`（从全局/堆/未知内存读出的值不可参数化）。
   - `Store(base, acc_off, src, width)`：
     - 若 `width == 4` 且精确写入 §3.3 的安全 `FuncStack(F)` 单槽 `c`：`slot_summary[c] ⊔= local_env[src]`。
   - `Call(site, target, arg_map, ret_val, is_tail)`（记该约束为 `ci`）：
     - 令 `eff_dst = (ret_val != kInvalidVar) ? ret_val : (is_tail ? F.ret_var : kInvalidVar)`；
     - 若 `eff_dst == kInvalidVar`，跳过；
     - 若 `call` 为 `unresolved`：`local_env[eff_dst] ⊔= General`；
     - 否则，对静态候选集 `T` 中每个 `g` 计算 `s_g = compose_call_summary(g_sum, call, local_env)` 并做 `raw_sum = ⊔_{g ∈ T} s_g`；
     - 应用预计算的静态只读纯度过滤 `call_sum = filter_ci(raw_sum)`（仅查 §3.4 预计算的 `impure_alloc_site(F, ci)`）：
       - `Unset → Unset`；
       - `ConstOnly(C) → ConstOnly(C)`；
       - `Param(src, d, C) → Param(src, d, C)`；
       - `FreshAlloc(C) → (impure_alloc_site(F, ci) ? General : FreshAlloc(C))`；
       - `General → General`。
     - `local_env[eff_dst] ⊔= call_sum`。
3. **ABI 锁定兼容性校验（P1-5）**：
   - 取 `res = local_env[F.ret_var]`；
   - 若 `res` 为 `Param(Reg(r), _, _)`，且 `F.initial_abi.locks.reg_arg_mask == true`，且 `!emit::has_reg_arg(F.initial_abi.reg_arg_mask, reg_arg_bit(r))`，则保守降级 `res = General`（绝不绕过锁定 ABI 门控）。
   - 若 `F.ret_var` 被人工 `locked`（`program.vars[F.ret_var].locked == true`），则 `res = General`。
   - 返回 `res`。

#### (b) 跨过程工作表不动点

1. 建立静态反向调用图 `callers_of[callee_ea]`（仅基于 §3.1 静态解析出的内部调用边）。
2. 初始化所有内部有体函数 `global_summaries[F] = Unset`，全部压入 FIFO 工作表 `Q`（按 `func_ea` 升序初始化以保证确定性）。
3. 弹出 `F`：
   - 计算 `new_sum = eval_function_summary(F, global_summaries)`；
   - 执行单调并 `changed = join_summary_into(global_summaries[F], new_sum)`；
   - 若 `changed`，将 `callers_of[F]` 中尚未入队的调用方压入 `Q`。
4. 工作表为空时终止。

#### (c) 递归、环与复杂度分析

- **递归与相互递归**：
  - `alloc_retry`（`malloc` + 递归重试）：第 1 轮 `Unset ⊔ FreshAlloc({0}) = FreshAlloc({0})`，第 2 轮 `FreshAlloc({0}) ⊔ FreshAlloc({0}) = FreshAlloc({0})`，立即收敛。
  - `ret_this_rec`（`return this` + 递归原样传 `this`）：收敛为 `Param(Reg(Ecx), 0, {})`。
  - `advance_rec`（`return p` + 递归 `return advance_rec(p + 4)`）：第 1 轮 `Param(Reg(Ecx), 0)`，第 2 轮 `Param(Reg(Ecx), 0) ⊔ Param(Reg(Ecx), 4) = General`，第 3 轮不动点收敛，绝不发散。
  - 无基例死递归（`return self()`）：保持 `Unset`，Phase 2 走原有 `fmeta.ret_var` 路径。
- **未解析间接调用**：任何流入 `ret_var` 的未解析间接调用直接产生 `General`，并沿静态调用图向上单调传播至所有依赖它的包装函数，保守安全。
- **时间与空间复杂度**：
  - 每个内部函数在 `global_summaries` 中最多严格上升 `H = M_sconst + 3` 次（典型函数仅 1–2 次：`Unset → FreshAlloc/Param/General`）；
  - 单次 `eval_function_summary(F)` 与 `F` 的约束数 `|C_F|` 线性相关（局部格高同为 `<= M_sconst + 3`）；
  - 全程序 Phase 1.5 总时间复杂度上界为 `O(H · Σ|C_F|)`，对 `AGE.EXE`（~5500 函数）预计耗时在 **几十毫秒级**，远低于 Phase 2 的秒级求解时间。

---

## 4. Phase 2：求解器 `Call` 转移函数修改

Phase 2 的 Pass 1 与所有 Pass 2 回退轮次共享同一份只读表 `summaries: const std::map<guest_ea, ReturnSummary>&`。其余 5 种约束（`Flow`/`Load`/`Store`/`Offset`/`Arith`）及分层 `.data` 回退逻辑**一字不改**。

### 4.1 `ConstraintKind::Call` 的完整转移规则

在 `run_fixpoint_pass` 处理 `ConstraintKind::Call` 时：

1. **目标需求与 `eff_ret_var`**（保持不变）：
   - 对 `c.target` 施加 `Demand::used_as_fn_ptr(site_req)`；
   - 计算 `eff_ret_var`（普通调用取 `c.ret_val`，尾调用且 `c.ret_val == kInvalidVar` 时取 `caller.ret_var`）；
   - 若 `st.vals[c.target].is_top`：对 `eff_ret_var` 并入 `Top` 并返回。
2. **逐候选 `callee_ea ∈ st.vals[c.target].fn_targets` 处理**：
   - 注册 `calls_by_callee[callee_ea].add(ci)`，合并 `callee_abi` 到 `call_abi` 与 `callee_req_mask`（保持不变）。
   - **实参传播（caller → callee）**（**保持不变，始终执行**）：
     - 若 `callee_ea` 在 `program.functions` 中：
       - 寄存器实参按 `emit::has_reg_arg(callee_abi.reg_arg_mask, bit)` 门控传播正向值与反向需求；
       - 栈实参按 `fmeta.entry_stack_args` 传播正向值与反向需求。
   - **返回值传播（callee → caller，按只读摘要分派）**：
     - 查 `fit = program.functions.find(callee_ea)`：
     - **分支 A（外部 / 无定义体函数：`fit == end || fmeta.ret_var == kInvalidVar`）**：
       - 置 `any_fresh_or_external = true`（同既有逻辑）。
     - **分支 B（内部函数，查 `sum = lookup_summary(summaries, callee_ea)`）**：
       - **Case `ReturnSummaryKind::FreshAlloc`**：
         - **绕开 `fmeta.ret_var`**（不读取 `st.vals[fmeta.ret_var]`，也不向 `st.dems[fmeta.ret_var]` 传播需求）。
         - 置 `any_fresh_or_external = true`。
         - 若 `eff_ret_var != kInvalidVar && !sum.consts.empty()`：
           - `update_var_val(eff_ret_var, AbstractValue::make_consts(sum.consts, cfg.max_const_vals))`（若调用方对 `eff_ret_var` 有 `Demand`，`update_var_val` 会自动执行零污染提升）。
       - **Case `ReturnSummaryKind::Param`**：
         - 在 `c.arg_map` 中查找匹配 `sum.param_src` 的实参变量 `arg_v`。
         - **额外门控一致性检查（P1-5）**：若 `sum.param_src` 为 `Reg(r)`，且 `callee_abi.locks.reg_arg_mask && !emit::has_reg_arg(callee_abi.reg_arg_mask, reg_arg_bit(r))`，则视为不匹配，回退至 Case `General`。
         - 若找到有效 `arg_v != kInvalidVar`：
           - **绕开 `fmeta.ret_var`**。
           - 若 `eff_ret_var != kInvalidVar`：
             - **正向值**：
               - 若 `sum.param_offset == 0`：`update_var_val(eff_ret_var, st.vals[arg_v])`；
               - 若 `sum.param_offset != 0`：`update_var_val(eff_ret_var, apply_offset(st.vals[arg_v], OffsetExpr::make_const(sum.param_offset), cfg))`；
               - 若 `!sum.consts.empty()`：`update_var_val(eff_ret_var, AbstractValue::make_consts(sum.consts, cfg.max_const_vals))`。
             - **反向 `Demand`（P1-5 精确规则）**：
               - 若 `sum.param_offset == 0`：`update_var_dem(arg_v, st.dems[eff_ret_var])`（完整传播 `UsedAsPtr` / `UsedAsFnPtr(abi_req)` / `Both`，与 `Flow` 完全同构）；
               - 若 `sum.param_offset != 0`：仅当 `st.dems[eff_ret_var].as_ptr == true` 时执行 `update_var_dem(arg_v, Demand::used_as_ptr())`（**不**传播 `UsedAsFnPtr`，与 `design.md §2.3` `Offset` 反向规则完全同构）。
         - 若未找到匹配 `arg_v`（例如栈参未绑定）：回退至 Case `General`。
       - **Case `General` / `ConstOnly` / `Unset`**：
         - 严格走既有 `fmeta.ret_var` 路径：
           - 若 `eff_ret_var != kInvalidVar`：
             - `update_var_val(eff_ret_var, st.vals[fmeta.ret_var])`；
             - `update_var_dem(fmeta.ret_var, st.dems[eff_ret_var])`。
3. **外层 `HeapOrParam(site_id)` 按需实例化**：
   - 当 `any_fresh_or_external && eff_ret_var != kInvalidVar && st.dems[eff_ret_var].as_ptr` 时：
     - 使用**当前调用点 `c`** 的 `site_id`（`c.ea != 0 ? static_cast<u64>(c.ea) : ((1ULL << 48) | eff_ret_var)`）实例化 `PtrSet({HeapOrParam(site_id) -> Const(0)})` 并 `update_var_val(eff_ret_var, ...)`。
   - **内层 `alloc_site` 行为**：对于被标记为 `FreshAlloc` 的包装函数 `F`，由于所有已知调用点均绕开了 `F.ret_var` 且 `F` 内部对分配指针无 `Store`/解引用，因此 `F.ret_var` 与内层 `alloc_site` 的 `ret_val` 在 Phase 2 中不会收到 `UsedAsPtr` 需求，自然不产生冗余的内层 `HeapOrParam(inner_site)` 区域。
4. **普通调用透传提升与尾调用 ABI 反向提升**：
   - 完全保持 `design.md §2.4` 既有逻辑不变。

### 4.2 混合间接调用候选的处理

当某个间接调用点 `Call(site, target, ...)` 在 Phase 2 中动态解析出多个具有不同摘要的候选函数时（例如 `tval.fn_targets = {f_param, f_fresh, f_general}`）：
- 上述 `for (guest_ea callee_ea : tval.fn_targets)` 循环对每个候选独立分派并 `⊔=` 到 `eff_ret_var`（正向）及各自的 `arg_v` / `fmeta.ret_var`（反向）；
- 最终 `eff_ret_var` 精确汇聚 `f_param` 的偏移后实参值、`f_fresh` 在该 `site` 实例化出的 `HeapOrParam(site_id)`（及常量集）、以及 `f_general` 的 `fmeta.ret_var`；
- `var_users` 索引已包含 `c.target`、`c.ret_val`、尾调用时的 `caller.ret_var` 与全部 `c.arg_map[i].src_var`，因此任一候选新增、任一实参变化或 `eff_ret_var` 需求变化均精确唤醒该 `Call` 约束。

---

## 5. 声音性、终止性、合流性与 Pass 1 / Pass 2 兼容证明

直接对接 `design.md §3.3`：

### 5.1 声音性（Soundness）

1. **`Param(src, d, C)` 声音性**：
   - Phase 1.5 仅在函数 `F` 的所有可达返回路径均被证明来源于 `entry[src] + d` 或常量集 `C` 时才赋予 `Param(src, d, C)`；任何未知内存读、未解析间接调用、非定偏移、不同源汇聚或安全条件不满足的栈槽均保守降级为 `General`。
   - 调用点仍完整执行 `caller → callee` 的实参传播，因此 `F` 内部对 `this`/形参指向区域执行的所有 `Store`、子调用与字段初始化均正常发生，零丢失。
   - 反向 `Demand` 在 `d == 0` 时全量回传，在 `d != 0` 时按 `design.md §2.3` 仅回传 `UsedAsPtr`，保持零污染不变式。
2. **`FreshAlloc(C)` 声音性**：
   - Phase 1.5 在跨过程不动点开始前按调用点预计算前向衍生闭包 `alloc_derived(F, ci)`，强制检查 V1（零写入）、V2（零内存逃逸；含任意可能消费栈参的其他 `Call` 时彻底禁止 `FuncStack` 豁免）、V3（零传入任何消费该参数的 `Call`；未锁定外部桩保守 `0x3F`）、V4（零作调用目标），从而保证 `F` 内部对分配块的状态修改为空集、且无任何外部别名指向该分配块。
   - 因此将该分配块的抽象标识 `HeapOrParam` 从内层 `alloc_site` 提升至外层调用点 `outer_site` 在抽象语义上完全等价（同一份干净的、未别名的新鲜内存块），绝不丢失任何工厂写入或别名关系。
   - 任何写入字段（如写 vtable / `memset`）或将指针传给构造函数/子函数的工厂函数均被 V1/V2/V3 拦截并置 `impure_alloc_site(F, ci) = true`，经 `filter_ci` 降级为 `General`，退回原有 `fmeta.ret_var` 路径。

### 5.2 终止性（Termination）

1. **Phase 1.5 终止性**：
   - 静态 `reg_arg_mask` 闭包为每函数 6 bit 单调 `|=`，至多 `6 · |Funcs|` 次翻转；
   - 局部 `stack_off` 分析格高为 2（`Unset → Exact(c) → Unknown`），必终止；
   - 按调用点预计算 `impure_alloc_site(F, ci)` 仅对每个调用点在函数内变量集合上跑一次单调布尔闭包，必终止；
   - `ReturnSummary` 格高严格为 `<= M_sconst + 3`，且 `join_summary`、`shift_summary`、`compose_call_summary` 与静态过滤算子 `filter_ci` 均为单调算子；故局部与跨过程工作表不动点均必在有限步内终止。
2. **Phase 2 终止性**：
   - `RegionId` 集合在 Phase 1 结束后即固定（外层 `FreshAlloc` 使用的 `HeapOrParam(outer_site)` 仍受限于有限的调用点数 `<= |CallSites|`，总数满足 `<= |Funcs| + |CallSites| + |Vars| + 1`）；
   - `summaries` 在 Phase 2 中严格只读；
   - 扩展后的 `Call` 转移函数对 `(vals, dems, func_abis)` 严格单调，因此 `design.md §3.3` 的全部有限格高论证原样成立，Pass 1 及每轮 Pass 2 必在有限步内终止。

### 5.3 合流性与确定性（Confluence & Determinism）

1. **Phase 1.5 合流性**：`ReturnSummary` 构成有限高半格，`join_summary` 满足结合律、交换律、幂等律；由于 `impure_alloc_site(F, ci)` 在跨过程不动点开始之前已静态固定，每个调用点的纯度过滤算子 `filter_ci` 严格单调（将偏序链 `Unset ⊑ ConstOnly(C) ⊑ FreshAlloc(C) ⊑ General` 保序映射至 `Unset ⊑ ConstOnly(C) ⊑ General ⊑ General`），且 `compose_call_summary` 对 `(callee_sum, local_env)` 双参数单调。由此整套跨过程转移函数是有限格上的单调算子，彻底消除多调用点间的顺序依赖与非单调性，由 Knaster-Tarski 定理必到达唯一最小不动点，与工作表弹出顺序和函数遍历顺序完全无关。
2. **Phase 2 内层合流性**：由于 `summaries` 只读且不随求解过程动态变化，新 `Call` 转移函数对所有候选 `g ∈ tval.fn_targets` 的输出做 `join`（满足结合/交换/幂等/单调），无论间接调用目标以何种顺序被发现，每一趟不动点（Pass 1 及每次 Pass 2）内部均严格合流。
3. **Pass 1 / Pass 2 撤回重跑兼容性**：`pass1_baseline` 快照与 Pass 2 撤回 `.data` 槽位后的干净重跑共享同一份只读 `summaries`，不引入任何跨轮次可变状态，保证跨平台、跨运行、跨约束顺序逐字节确定。

---

## 6. 代码落地接口与数据结构变更映射

本节精确映射到 `apps/age-engine/src/dataflow/` 现有文件与结构体（不涉及 `unified_extract.{h,cpp}` 的破坏性改动）：

| 文件 | 变更内容与接口设计 |
|---|---|
| `unified_domain.h` | 1. `SolverConfig` 新增可选字段：`std::size_t max_summary_consts = 16;`（默认 16，也可与 `max_const_vals` 对齐）与 `bool enable_return_summaries = true;`（便于 A/B 回归对照）。<br>2. 新增 `ParamSourceKind`（`Reg` / `StackArg`）、`ParamSource`、`ReturnSummaryKind`（`Unset` / `ConstOnly` / `Param` / `FreshAlloc` / `General`）、`ReturnSummary` 结构体。<br>3. 声明纯格算子：`join_summary`、`join_summary_into`、`shift_summary`、`format_return_summary`。 |
| `unified_domain.cpp` | 实现 `join_summary`、`join_summary_into`、`shift_summary`、`format_return_summary`（复用 `add_i64_wrap` 防止偏移溢出 UB）。 |
| `unified_solver.h` | 1. `SolverResult` 新增只读观测字段：`std::map<guest_ea, ReturnSummary> return_summaries;`（供单元测试与调试/导出核验）。<br>2. 声明 Phase 1.5 独立入口（方便单元测试直接验证摘要格与推导）：`std::map<guest_ea, ReturnSummary> compute_return_summaries(const UnifiedProgram& program, const SolverConfig& cfg = {});`。 |
| `unified_solver.cpp` | 1. 实现 `compute_return_summaries(program, cfg)`（按 §3.1–§3.5：静态目标解析含 1 步锁定 IAT `Load` → 静态 `reg_arg_mask` 闭包 → 安全 `FuncStack` 单槽预分析含跨 `Call` 退化 → 按调用点静态预计算 `impure_alloc_site(F, ci)` 含 V1–V4 与 P0-1 收紧 → 局部/跨过程工作表不动点 → 锁定 ABI 兼容性校验）。<br>2. `solve_unified` 在 Pass 1 前调用一次 `compute_return_summaries`（当 `cfg.enable_return_summaries` 为真时），存入 `result.return_summaries`，以 `const` 引用传入 `run_fixpoint_pass`。<br>3. 修改 `run_fixpoint_pass` 中 `ConstraintKind::Call` 分支（按 §4.1 分派 `FreshAlloc` / `Param` / `General`、`eff_ret_var`、反向 `Demand` 与 `any_fresh_or_external` 实例化）。 |
| `unified_constraint.{h,cpp}` | **无需改动**（现有 `Constraint`、`FunctionMeta`、`UnifiedProgram`、`initial_regions` 与 `initial_abi.locks` 已包含全部所需信息）。 |
| `unified_extract.{h,cpp}` | **一期仅 2 行小改（P0-2）**：在 `unified_extract.cpp` 的 `ImportContract::to_abi_summary()` 中，对 `ok == true` 的 `__stdcall` 与 `__cdecl` 分支同步置 `abi.locks.reg_arg_mask = true`（明确锁定寄存器参掩码为 `0`，与无契约 IAT 槽的未锁定保守 `0x3F` 区分）。其余提取结构一期不变（二期补齐 `entry_stack_args` / `Call.arg_map.stack_off` 及 `Call` 后 `esp` 新 SSA `VarId` 时无需修改摘要格）。 |
| `unified_export.{h,cpp}` | 可选补充：不破坏既有 5 张 TSV 的列结构；如需观测摘要分布，可提供独立辅助函数 `export_return_summaries_tsv(const SolverResult&)`（列：`func_ea`, `summary`）。 |

---

## 7. 诊断、产物与验收守卫矩阵

### 7.1 诊断与既有产物兼容性

- 既有 5 张 TSV（`regions.tsv`、`fields.tsv`、`fn_ptrs.tsv`、`abi_summary.tsv`、`diagnostics.tsv`）与 9 个后置诊断码定义保持 100% 兼容，不新增破坏性列变更。
- 预期在真实 `AGE.EXE` 上，`diagnostics.tsv` 中的 `ptrset_overflow` 数量将大幅下降，且不再出现因共享 `operator new` / `return this` 汇合导致的假阳性溢出。

### 7.2 合成守卫矩阵（落点：`apps/age-engine/tests/unified_dataflow_guard.cpp`）

以下 10 条合成守卫全部零外部资产依赖（使用 `FakeOracle` 与手工/合成机器码 `UnifiedProgram`），覆盖全部 P0/P1/P2 边界：

| # | 守卫用例名称 | 覆盖目标（正例 / 反例 / 边界） | 核心断言 |
|---|---|---|---|
| **G1** | `test_summary_multi_level_alloc_with_null_and_iat` | **P0-2 正例**：3 层包装 `op_new → malloc → _heap_alloc → call [__imp_HeapAlloc]`（含锁定 IAT `Load` 与 `if (!p) return 0;` 分支），由 12 个外层调用点调用并解引用 | 3 层函数摘要均为 `FreshAlloc({0})`；12 个外层调用点各自获得独立 `HeapOrParam(outer_site_i)`（带 `ConstVal({0})` union）；**零** `ptrset_overflow`；内层 `alloc_site` 不生成多余 `HeapOrParam` |
| **G2** | `test_summary_alloc_with_cdecl_unlock_call` | **P0-1/P0-2 正例**：分配包装函数 `call [__imp_HeapAlloc]; mov esi, eax; call _unlock; mov eax, esi; ret`（`_unlock` 为 `__cdecl` 且 `reg_arg_mask == 0`） | 虽 `Call.arg_map` 含全部 6 GPR，但 `call_consumed_regs(_unlock) == 0`，不被误杀；摘要仍为 `FreshAlloc({})` |
| **G3** | `test_summary_factory_store_downgrades_general` | **P0-1 反例（V1 写违规）**：工厂函数 `p = op_new(); mov [p+0], vtbl; return p;` | `op_new` 为 `FreshAlloc`，但工厂函数触发 V1 强制降级为 `General`；调用方读取 `ret->0` **必须**观测到 `vtbl`（绝不丢字段写） |
| **G4** | `test_summary_factory_ctor_and_escape_downgrade` | **P0-1/P0-2 反例（V2 逃逸 + V3 传参）**：(a) `p = op_new(); mov ecx, p; call Foo::Foo; return p;`；(b) `p = op_new(); mov [g_last], p; return p;`；(c) `p = op_new(); push p; call memset; return p;`；(d) `sub esp, 4; mov [esp], p; call memset; mov eax, [esp]; ret` 与 `push p; call memset; pop eax; ret`；(e) `p = op_new(); mov ecx, p; call [__imp_unknown]; return p;`（无契约 IAT / `ret_var == kInvalidVar && !locks.reg_arg_mask`） | (a)–(e) 全部降级为 `General`；(a) 中 `Foo::Foo` 写入的字段对调用方完整可见；(b) 中 `g_last` 与返回值指向同一 `HeapOrParam`；(d) 必触发 V2（禁止含栈参 `Call` 时的 `FuncStack` 豁免）；(e) 必触发 V3（未锁定外部桩保守 `0x3F`） |
| **G5** | `test_summary_ctor_alloc_member_returns_this` | **P0-1 组合正例**：构造函数 `Foo::Foo(ecx)` 内部调用 `op_new()` 并存入 `[ecx+0x10]`，最终 `return ecx`；被 12 个调用点调用 | 内部 `op_new` 结果因逃逸在 `Foo::Foo` 内降级，但不影响 `Foo::Foo` 推导出 `Param(Reg(Ecx), 0, {})`；12 个调用方返回值各自隔离、**零** `ptrset_overflow` |
| **G6** | `test_summary_callee_saved_reg_and_funcstack_spill` | **P0-4 正例 + 反例**：(a) 真实 x86 机器码 `push esi; mov esi, ecx; mov [esi], 0x501000; mov eax, esi; pop esi; ret`；(b) `push ebp; mov ebp, esp; sub esp, 4; mov [ebp-4], ecx; mov eax, [ebp-4]; leave; ret`；(c) 栈槽二次覆盖 `mov [ebp-4], ecx; mov [ebp-4], edx; mov eax, [ebp-4]`；(d) 栈地址逃逸 `lea eax, [ebp-4]; push eax; call helper`；(e) 跨 `stdcall` 栈槽暂存 `sub esp, 4; mov [esp], ecx; push 1; call stdcall_4; mov eax, [esp]; ret` | (a)(b) 均推导出 `Param(Reg(Ecx), 0, {})`；(c)(d)(e) 均保守降级为 `General`（(e) 禁用栈槽透传，不得误判为 `Param(Ecx, 0)`） |
| **G7** | `test_summary_this_adjust_tail_thunk` | **P0-4 正例**：`this`-adjust 尾调用 thunk `sub ecx, 0x14; jmp Base::ctor`（其中 `Base::ctor` 为 `Param(Reg(Ecx), 0)`） | thunk 推导出 `Param(Reg(Ecx), -0x14, {})`；调用方传入 `Derived + 0x14` 后，返回值精确收敛为 `Derived + 0`，且 `Base::ctor` 收到 `Derived + 0` |
| **G8** | `test_summary_param_null_and_backward_demand` | **P1-5 正例**：(a) `Param(Reg(Ecx), 0, {0})` 返回值被 `Call`（`UsedAsFnPtr`）消费；(b) `Param(Reg(Ecx), 0x14, {})` 返回值被 `Call`（`UsedAsFnPtr`）或 `Load`（`UsedAsPtr`）消费；(c) `callee` 有 `locked` ABI 排除 `Ecx` | (a) 完整回传 `UsedAsFnPtr` 将调用方实参常量提升为 `FnPtr`；(b) `d != 0` 时仅回传 `UsedAsPtr`、**绝不**将 `UsedAsFnPtr` 误传给 `arg_v`；(c) 锁定 ABI 不含 `Ecx` 时降级为 `General` |
| **G9** | `test_summary_recursion_and_unresolved_indirect` | **P0-3 边界**：(a) 递归 `alloc_retry`；(b) 偏移递增递归 `advance(p + 4)`；(c) 函数内含未解析间接调用且返回值流入 `ret_var`；(d) Phase 1.5 双调用纯度合流反例（同一函数内 `call #1` 产出纯 `FreshAlloc` 流入 `ret_var`，`call #2` 产出 `FreshAlloc` 并逃逸；正/逆函数序与工作表弹出序对比） | (a) 收敛为 `FreshAlloc({0})`；(b) 收敛为 `General`（有限步终止）；(c) 降级为 `General`；(d) 正/逆序产出完全一致摘要，且 `call #2` 的不纯不误杀 `call #1` 的纯 `FreshAlloc` |
| **G10** | `test_summary_mixed_indirect_call_and_confluence` | **P0-3 边界**：单个间接调用点在 Pass 2 中动态解析出 3 个候选 `{f_param, f_fresh, f_general}`；分别以正序与逆序排列约束运行 `solve_unified` | 返回值精确包含 `f_param` 实参、`HeapOrParam(site)` 与 `f_general.ret_var` 的 `join`；正序/逆序运行的 `var_vals`、`regions`、`diagnostics` 逐项完全一致（合流性验证） |

### 7.3 真实 `AGE.EXE` 验收与字段完整性回归判据（P2-7）

在真实 `AGE.EXE`（`AGE.EXE__dumped.sectfix.EXE` + `abi/` 全量提取）上运行 `solve_unified` 后，必须同时满足以下全部判据（防止仅消除 `top` 却静默丢失字段写的假阳性）：

1. **收敛与确定性**：
   - `converged == true`，`round_limit_reached == 0`；
   - 两次运行产物 TSV 逐字节一致。
2. **溢出收敛指标**：
   - `ptrset_overflow` 总数较 v2.3 基线（`2070`）显著下降，目标回到接近或低于 v2.2b 基线（`649`）。
3. **主引擎全局指针 `global 0x55E1BC` 精确性**：
   - `fields.tsv` 中 `global` 区域偏移 `0x55E1BC` 的值**不再**是 `top`，必须精确落到 `ptr{heap:<site>}` 或 `union(const{0}, ptr{heap:<site>})`（其中 `<site>` 为外层主对象分配调用点，预期为 `0x004BAA16` 对应的堆区域）。
4. **主引擎堆对象核心字段完整性（反假阳性硬门禁）**：
   - 对 `global 0x55E1BC` 所指向的堆区域 `H`（查 `regions.tsv` 与 `fields.tsv`），必须完整保留与 v2.3 基线一致的核心写入字段：
     - `size_hint >= 0xAAB70`（覆盖主对象约 `0xAAB74..0xAABC8` 尺寸），`field_count >= 1000`；
     - **VM 派发表槽位**：`H + 0xA50A0` 含 `0x00418E60`、`H + 0xA50A4` 含 `0x0041A820`、`H + 0xA50A8` 含 `0x0041C6A0`（`const` 或提升后的 `fn`）；
     - **嵌子对象 `Reg` 虚表槽位**：`H + 0xAA514` 含 `0x005297DC`（`const` 或提升后的 `ptr{global:0x005297DC}`）。
5. **既有 v2.2 回归不退化**：
   - `unified_dataflow_guard` 全部既有 33 条守卫 + 新增 10 条守卫（共 43 条）全部通过；
   - `sub_402910`、`sub_405730`、`sub_415640`/`sub_411900`、`0x0051D524` 既有性质零退化。
