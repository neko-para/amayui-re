# 上下文敏感堆分配与返回值透传提案（Context-Sensitive Heap & Return Summary）

> **日期**：2026-12-30
> **状态**：待评审（新设计，不在 `design.md` v2.2 既有范围内）
> **前置基线**：已补齐 `design.md` §2.2 `HeapOrParam(site_id)` 与 §2.4 `FunctionMeta::ret_var` 返回值链路（33 条守卫通过）。

---

## 1. 背景与实测现象

补齐 `FunctionMeta::ret_var`（`Op::Ret` → `Flow(fmeta.ret_var, eax)` 及尾调用 `eff_ret_var`）与外部/无定义体调用点的 `HeapOrParam(site_id)` 分配后，真实 `AGE.EXE` 实跑（`/tmp/unified_dataflow_out_v23/`）已观察到以下事实：

- `regions.tsv` 从 `global: 1, stack: 5557`（0 个堆区域）自然涌现出 **`heap_or_param: 40`**。
- 主引擎对象已自动涌现为独立堆区域 `heap:5154142`（对应调用点 `0x004EA55E`）：
  - `size_hint = 699252`（`0xAAB74 ≈ 0xAABC8`），`field_count = 1555`
  - `0xA50A0 -> const{0x00418E60}`、`0xA50A4 -> const{0x0041A820}`、`0xA50A8 -> const{0x0041C6A0}`（VM 派发表）
  - `0xAA514 -> const{0x005297DC}`（嵌子对象 `Reg`）
- **但 `global 0x55E1BC` 本身从 `scalar` 变成了 `top`**，`ptrset_overflow` 从 `649`（`field=17, var=632`）升至 **`2070`**（`field=19, var=2051`）。

### 根因

`design.md` v2.2 是**上下文不敏感（context-insensitive）**的全程序分析。当多个调用点共享同一个内部函数（典型例子：`??2@YAPAXI@Z` / `operator new` 或返回 `this` 的构造函数如 `sub_415640`）：

1. 所有调用点分配或传入的 `HeapOrParam(site_id)` 都会汇入该共享函数**唯一**的 `fmeta.ret_var`。
2. 调用点数量超过 `PtrSet` 上限 `K = 8` 时，`fmeta.ret_var` 触发 `ptrset_overflow` 跃升为 `Top`。
3. `Top` 再沿 `Call` 的 `ret_val` 流回 `0x004BAA3A mov ds:dword_55E1BC, eax`，覆盖掉原本精确的单个堆区域，导致 `global 0x55E1BC` 退化为 `top`。

---

## 2. 为什么需要新设计（超出 v2.2 范围）

`design.md` v2.2 只在 §1.1 定义了 `HeapOrParam(site_id)`、在 §2.2 要求未知基址分配它、在 §2.4 要求 `Flow(ret_val, callee_ret)`，并未涉及：

- 调用点上下文敏感（1-CFA / 调用栈克隆）
- 分配器 / 返回形参（`return this`）的参数化函数摘要
- 针对共享返回点的 `PtrSet` 分离策略

---

## 3. 候选方案对比

| 方案 | 核心机制 | 优点 | 风险 / 代价 |
|---|---|---|---|
| **A. 全量或按需 1-CFA 克隆** | 对 `(func_ea, call_site_ea)` 克隆函数约束或变量 | 通用、精度高，天然分离 `operator new` 与各构造函数调用点 | 状态空间放大，需要严格预算上限防爆 |
| **B. 参数化返回摘要（推荐）** | 求解前/求解期为每个函数推导轻量**纯机械摘要**：① **形参透传返回**：`ret_var` 仅来源于 `entry_r`（如 `return this` / `return arg0`）时，调用点直接连 `Flow(ret_val, caller_arg)` 而**不**经由共享 `fmeta.ret_var` 汇合；② **新鲜分配返回**：`ret_var` 直接来自外部/无定义体调用的 `HeapOrParam` 且未逃逸给全局/形参时，在调用点实例化 `HeapOrParam(call_site_ea)` | **零 EA 特判**、无需克隆整个函数约束图、保持现有求解器体量与秒级收敛速度 | 对“多级包装 + 条件分支混合多种返回值”的复杂分配器需迭代组合摘要 |
| **C. 仅放大 `PtrSet` 上限 `K`** | 把 `K = 8` 提到更大值（如 `32`/`64`） | 改动最小 | 不能根本解决问题；仍会把不同对象的字段错误并到同一个 `PtrSet` 里，且可能拖慢求解与放大误合并 |

---

## 4. 推荐方向（方案 B：参数化返回摘要 + 零特判）

### 4.1 两种纯机械返回关系

1. **形参直通返回（Param-Return Passthrough）**
   - 对函数 `F`，若其可达 `ret` 路径上的 `eax` 仅由入口寄存器 `entry_r`（或入口栈槽）经 `Flow` / 定偏移 `Offset(off)` 到达（例如典型构造函数 `return this`，或 `this`-adjust thunk），记录摘要：`ret = arg[r] + off`。
   - 在 `Call(site, F, arg_map, ret_val, ...)` 处，直接建立有向 `Flow` / `Offset`：`ret_val ← arg_map[r] + off`，**绕开共享的 `F.ret_var`**。
   - 效果：不同构造函数调用点（`DerivedA`、`DerivedB`、`CAsyncOutputPin`）互相完全隔离，不会在 `F.ret_var` 撞上 `K = 8`。

2. **分配点提升返回（Fresh-Alloc Return Summary）**
   - 若函数 `F` 的 `ret_var` 仅来源于某外部/无定义体调用 `alloc_site` 产生的 `HeapOrParam`（例如 `operator new` 封装 `malloc`/`HeapAlloc`），且不依赖调用方传入的指针，记录摘要：`ret = FreshAlloc(F)`。
   - 在外层 `Call(outer_site, F, ...)` 处，当 `dem(ret_val)` 含 `UsedAsPtr` 时，以 **`outer_site`**（而非内层 `alloc_site`）作为 `site_id` 生成独立 `HeapOrParam(outer_site)`。
   - 效果：`0x004BAA16 call operator new(0xAABC8)` 会拿到专属的 `HeapOrParam(0x004BAA16)`，不再和全程序其他数百个 `new` 调用点混入同一个 `PtrSet`。

### 4.2 终止性、合流性与零特判原则

- **零特判**：不识别 `operator new` / `malloc` / 构造函数名，也不对 `0x55E1BC` / `0x004EA55E` / `0x00415640` 写任何硬编码规则；只看纯 SSA / 约束图上的数据流形状。
- **有限终止与合流**：摘要格为有限高度（`Unset → Param(r, off) | FreshAlloc → General`），仅做单调上升；若函数进入 `General`，平滑退回现有上下文不敏感 `fmeta.ret_var` 路径。

---

## 5. 预期验收判据

1. **合成守卫**：
   - 一个共享包装函数 `wrap_alloc()` 被 12 个不同调用点调用并解引用，每个调用点获得各自独立的 `HeapOrParam(outer_site)`，**零** `ptrset_overflow`。
   - 一个共享 `ret_this(ecx)` 函数被 12 个不同区域指针调用，各自返回值严格保留调用方自己的 `PtrSet`，互不污染、**零** `ptrset_overflow`。
   - 混合返回（部分路径返回 `arg`，部分路径返回 `global` 或常量）退化为 `General`，保持原有声音性。
2. **真实 `AGE.EXE` 指标**：
   - `converged = true`、`round_limit_reached = 0`。
   - `ptrset_overflow` 显著低于 v2.3 的 `2070`（目标回到接近或低于 v2.2b 的 `649`）。
   - `global 0x55E1BC` 精确落到 `ptr{heap:...}`（或其与 `const{0}` 的 `union`），而不是 `top`。
