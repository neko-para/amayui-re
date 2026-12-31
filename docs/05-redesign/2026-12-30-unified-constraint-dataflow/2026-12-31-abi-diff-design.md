# 既有 Auto ABI / Indirect Overrides 与统一约束数据流对比方案

> **日期**：2026-12-31
> **状态**：设计定稿（待实施）
> **前置基线**：`497b980f`（统一约束数据流 v2.2 + `ret_var`/`HeapOrParam` + v1.1 参数化返回摘要 + `Call` 后 `esp` SSA 解锁）

---

## 1. 目标与核心假设

用一套**零侵入、纯只读、可重复执行**的对比脚本，把既有产物与新分析（`age_engine_unified_dataflow_run`）逐项对齐，量化两个问题：

1. **覆盖率检验**：`apps/age-engine/abi/indirect-overrides.tsv`（人工兜底的间接调用/尾跳签名，162 条有效行）理论上应被新分析**完全覆盖**。每一条未覆盖或不一致的记录，都是新分析最直接的回归靶点。
2. **存量纠错**：对比既有自动推导的 `generated/manifest.tsv` 与 `generated/indirect_calls.tsv`，定位新分析发现的**既有 `auto` ABI 错误**（漏标寄存器参数、错误 `cleanup`/`ret_imm`、未发现的冲突、漏解的间接调用目标）以及新分析自身仍弱于旧版的地方（例如 `2,144/2,144` `abs` 间接调用目标为空的已知缺口）。

---

## 2. 输入源与对齐主键

| 角色 | 文件路径 | 主键 | 关键列 |
|---|---|---|---|
| **既有函数 ABI** | `apps/age-engine/generated/manifest.tsv` | `ea` | `symbol`, `abi_source`, `ecx`, `edx`, `stack_offsets`, `cleanup`, `ret_imm`, `return_kind`, `status` |
| **既有间接调用 ABI** | `apps/age-engine/generated/indirect_calls.tsv` | `call_ea` | `func_ea`, `form`, `target_kind`, `ecx..edi`, `stack_args`, `status`, `note` |
| **人工间接调用覆写** | `apps/age-engine/abi/indirect-overrides.tsv` | `call_ea` | `ecx`, `edx`, `eax`, `ebx`, `esi`, `edi`, `stack_args`, `note`, `[return_kind]`, `[cleanup]` |
| **人工函数组覆写（可选参考）** | `apps/age-engine/abi/manual-overrides.tsv` | `MEMBER.ea` | `GROUP`, `RETEA` |
| **新分析函数 ABI** | `<new_out>/abi_summary.tsv` | `func_ea` | `reg_arg_mask`, `stack_args`, `ret_bytes`, `cleanup`, `return_kind`, `noreturn`, `source` |
| **新分析调用点 ABI** | `<new_out>/fn_ptrs.tsv` | `site_ea` | `target_kind`, `targets`, `abi_reg_mask`, `stack_args`, `ret_bytes`, `cleanup`, `return_kind`, `noreturn`, `source` |
| **新分析诊断（辅助归因）** | `<new_out>/diagnostics.tsv` | `ea` / `func_ea` | `code`, `region`, `offset`, `detail` |

> **注**：`ea` / `func_ea` / `call_ea` / `site_ea` 统一规范化为无前导零差别的小写/大写 `0x%08X` 整数键后 JOIN；对比时保留 `source` 字段，避免把 `override` 锁定直出的条目误算成“自动推导能力”。

---

## 3. 口径与单位归一化

避免把表示法差异误报成真实语义分歧：

1. **寄存器掩码（6 位 `emit::RegArgMask`）**：
   - `bit 0 = eax (0x01)`、`bit 1 = ecx (0x02)`、`bit 2 = edx (0x04)`、`bit 3 = ebx (0x08)`、`bit 4 = esi (0x10)`、`bit 5 = edi (0x20)`。
   - `manifest.tsv` 只有 `ecx`/`edx` 两列（`no`/`yes`），因此与 `abi_summary.tsv` 对比时：
     - **共有子集比较**：`mask & 0x06`（仅比 `ecx`/`edx`，判旧版是否漏标/误标）；
     - **扩展寄存器发现**：`new_mask & 0x39`（单列报出新分析额外发现的 `eax`/`ebx`/`esi`/`edi` 参数需求，不与 `manifest` 混为一谈）。
   - `indirect-overrides.tsv` 与 `indirect_calls.tsv` 含全部 6 列（`ecx edx eax ebx esi edi`），直接做全 6 位精确比较。
2. **栈参数（槽位数）**：
   - `manifest.tsv` 的 `stack_offsets`（如 `0,4,8` 或 `-`）：取槽位数 `count`（或最大 `off / 4 + 1`）；
   - `abi_summary.tsv` / `fn_ptrs.tsv` / `indirect-overrides.tsv` / `indirect_calls.tsv` 均为 4 字节槽位数（`unset` 视为未知，`-` / `0` 区分记录）。
3. **清栈与返回**：
   - `cleanup` 统一小写：`caller` / `callee` / `unset` / `conflict` / `unknown`；
   - `ret_bytes` vs `ret_imm`：字节值相等直接判定一致；
   - `return_kind`：统一小写 `void` / `u32` / `u64` / `double` / `unset` / `conflict`；当 `indirect-overrides.tsv` 省略可选第 10/11 列时标记为“不参与比较”。

---

## 4. 三条对比轴与分类标签

### 轴 A：`indirect-overrides.tsv` 覆盖度（核心目标：趋近 100%）

对 `indirect-overrides.tsv` 的每一行，在 `fn_ptrs.tsv` 中按 `site_ea` 查找并归入唯一主分类（优先级从高到低）：

1. `missing_site`：`fn_ptrs.tsv` 里根本没有该 `site_ea`（检查 CFG / 函数发现 / `entries-v2.tsv`）。
2. `unresolved_target`：存在该 `site_ea`，但 `targets == "-"`（新分析未解出目标函数指针）。
3. `exact_match`：`targets != "-"`，且 6 位 `reg_arg_mask` 与 `stack_args`（及提供了可选列的 `return_kind` / `cleanup`）全部一致。
4. `reg_missing`：`new_mask` 漏掉了覆写要求的寄存器位（记录 `ovr & ~new`）。
5. `reg_extra`：`new_mask` 多出了覆写未要求的寄存器位（记录 `new & ~ovr`）。
6. `reg_mixed`：既有漏位又有多位。
7. `stack_args_mismatch`：寄存器一致，但 `stack_args` 不等。
8. `cleanup_or_ret_mismatch`：寄存器与栈参一致，但提供的可选 `cleanup` / `return_kind` 不等。

同时按 `(target_kind, 是否有诊断)` 聚合归因（例如是否命中 `mutable_global_slot` / `indexed_access_unknown` / `ptrset_overflow` / `abi_conflict`）。

### 轴 B：`generated/indirect_calls.tsv`（旧 auto）vs `fn_ptrs.tsv`（新分析）

按 `call_ea` 对齐，重点产出两类视角：

1. **目标解析覆盖矩阵**：按 `target_kind`（`abs` / `reg` / `mem` / `direct`）统计 `(旧有目标 vs 新有目标)` 的 2×2 表格。
   - **预期立即命中的既有 bug**：当前 `abs`（`call dword ptr [0x...]`）为 **`0/2144` 解析**，会在这里直接亮红。
2. **双方均解出时的 ABI 差异**：同轴 A 的分类（`exact_match`、`reg_diff`、`stack_args_mismatch`），按差异模式聚类并附带样例 EA。

### 轴 C：`generated/manifest.tsv`（旧 auto）vs `abi_summary.tsv`（新分析）

仅针对 `manifest.abi_source == "auto"` 的函数（并另列 `manual` 对照表）：

1. **严格一致（`agree_ecx_edx_cleanup_ret`）**：`ecx/edx`、`cleanup`、`ret_imm/ret_bytes` 全部一致。
2. **新分析发现 `auto` 疑似错误**（高价值审计池）：
   - `new_adds_ecx_or_edx`：新分析额外检出 `ecx` 或 `edx`（且无 `abi_conflict`）；
   - `new_drops_ecx_or_edx`：旧 `auto` 标了 `ecx`/`edx` 但新分析未标（可能是旧版误标，也可能是新分析漏读）；
   - `cleanup_or_ret_mismatch`：双方都有具体值但 `cleanup` 或 `ret_bytes` 不同；
   - `new_found_conflict`：旧 `auto` 给出了单一结论，但新分析检测到 `conflict`（附 `diagnostics.tsv` 中的 `abi_conflict`）。
3. **新分析扩展信息（信息增益，非冲突）**：
   - `new_extra_non_thiscall_regs`：新分析额外识别出 `eax`/`ebx`/`esi`/`edi`（需结合 callee-saved 抽检真假）。
4. **新分析信息不足**：
   - `new_unset_where_auto_known`：旧 `auto` 有明确值而新分析仍为 `unset`；
   - `missing_in_new`：`manifest` 有但 `abi_summary.tsv` 无该函数。

---

## 5. 工具落点与输出产物

新增纯只读、零外部依赖的 Node 脚本：
- **脚本路径**：`apps/age-engine/scripts/diff_abi.mjs`
- **命令行接口**：
  ```bash
  node apps/age-engine/scripts/diff_abi.mjs \
    --new-dir /tmp/unified_dataflow_out_cs2 \
    --out-dir /tmp/abi_diff
  ```
  （默认自动读取 `apps/age-engine/generated/{manifest,indirect_calls}.tsv`、`apps/age-engine/abi/{indirect-overrides,manual-overrides}.tsv`。）
- **输出产物**（全部确定性排序，默认写 `/tmp/abi_diff/` 不污染仓库）：
  1. `summary.md`：三轴总表 + Top 20 差异簇 + `target_kind` 2×2 覆盖矩阵。
  2. `diff_indirect_overrides.tsv`：轴 A 逐行结果（含 `call_ea`, `status`, `ovr_mask`, `new_mask`, `ovr_stack`, `new_stack`, `new_target_kind`, `new_targets`, `diag_codes`, `note`）。
  3. `diff_indirect_calls.tsv`：轴 B 差异明细。
  4. `diff_manifest_auto.tsv`：轴 C 差异明细（仅输出非一致项，按影响权重排序，方便逐条核对 `.lst`）。

---

## 6. 分步执行计划

1. **先建尺子**：实现 `apps/age-engine/scripts/diff_abi.mjs` 并对现有 `/tmp/unified_dataflow_out_cs2/` 跑出第一份基线报告。
2. **修最大的确定性阻塞**：优先排查并修复 `2,144/2,144` `abs` 间接调用目标全为空的既有 bug，重跑 `age_engine_unified_dataflow_run` 与 `diff_abi.mjs`，观察轴 A/B/C 的跳变幅度（预计大量 IAT 调用与 `_malloc`/`operator new` 链路会立刻打通）。
3. **收敛轴 A（`indirect-overrides.tsv`）**：对剩余 `unresolved_target` / `reg_missing` / `stack_args_mismatch` 逐类归因并修复通用机制缺陷（零 EA 特判）。
4. **抽检轴 C（`manifest.tsv` `auto` 差异）**：从 `new_found_conflict`、`cleanup_or_ret_mismatch`、`new_adds_ecx_or_edx` Top 条目中抽检真实 `.lst`，确认哪些是既有 `auto` ABI 的真实 bug、哪些是新分析需要收紧的假阳性。
