# 统一约束数据流当前状态与遗留问题（2026-12-31）

> **基线提交链**：`cf1b1ffa`（v2.1 核心落地与旧 dataflow 清理）→ `4d2f106f`（v2.2）→ `3c854315`（`ret_var`/`HeapOrParam`）→ `32bd1bab`（上下文敏感返回摘要 v1.1 + G1–G10）→ `497b980f`（`Call` 后 `esp` SSA 解锁）→ `bb7f9f77`（修复 `locked` 槽位被 `strided_writes` 覆写 + 新增 `diff_abi.mjs`）→ `6e3d77ae`（消除瞬态 `Store(Top)` 污染）→ 本次提交（方案 A 开关 `ignore_unbounded_for_pe_data` / `--allow-congruent-pe-data`）。

---

## 1. 已落地能力与关键指标演进

全部通过 `age-engine-unified-dataflow` 守卫套件（最新 **46** 条合成与端到端守卫全部通过，零 EA/函数名特判）。真实 `AGE.EXE` 实跑始终 **`converged=true`、`round_limit_reached=0`**：

| 阶段 | `solve_ms` | `ptrset_overflow` | `strided_ptr_loop` | `diagnostics_total` | 轴 B 双方解出 (`abs` / `reg`) | `pe_data` 注入 |
|---|---:|---:|---:|---:|---:|---:|
| v2.1 初版 | ~11,000 ms | 56,206 | 1,764 | 68,788 | — | 0 |
| v2.2b（`host-overrides` + 6-GPR 透传 + 3 P2 修复） | 23,990 ms | 649 | 1,766 | 7,431 | — | 0 |
| v2.3（`ret_var` + `HeapOrParam`） | 12,142 ms | 2,070 | — | 8,827 | — | 0 |
| cs1（参数化返回摘要 v1.1） | 14,256 ms | 734 | 1,797 | 7,542 | — | 0 |
| cs2（`Call` 后 `esp` SSA 解锁） | 8,182 ms | 401 | 274 | 5,729 | 2（`abs=0` / `reg=0`） | 0 |
| cs3（`locked` 槽忽略 `strided_writes` + 修 `diff_abi.mjs`） | 8,276 ms | 401 | 315 | 5,790 | **2,583**（`abs=2,094` / `reg=489`） | 0 |
| cs4（收敛态重建 `written_global_slots`） | 8,327 ms | 401 | 315 | 5,790 | 2,583 | 0 |
| **optA（`--allow-congruent-pe-data`）** | **8,648 ms** | **401** | **315** | **5,790** | **2,583** | **262**（`scalar=224`, `top=38`） |

当前摘要分布（cs2，`5,557` 函数）：`param=603`、`fresh_alloc=458`、`const=620`、`general=3,821`、`unset=55`。

---

## 2. 当前三轴对比基线（`diff_abi.mjs` @ `optA`）

- **轴 A（`abi/indirect-overrides.tsv` vs `fn_ptrs.tsv`，161 条有效覆写）**：
  - `missing_site = 0`（全部调用点均已被 CFG/提取器覆盖）
  - **`unresolved_target = 161` (100.0%)**（`reg|has_diag=no = 159`，`mem|has_diag=no = 2`）
- **轴 B（`generated/indirect_calls.tsv` vs `fn_ptrs.tsv`，5,661 条）**：
  - `abs`：`both=2,094` / `oldOnly=0` / `newOnly=3` / `neither=13`（`0x004EA55E` `HeapAlloc` 已解出 `0x0051D254  0x00  3  12  callee  derived`）
  - `ebp`：`both=0` / `oldOnly=0` / `newOnly=2` / `neither=22`
  - `mem`：`both=0` / `oldOnly=0` / `newOnly=0` / `neither=276`
  - `reg`：`both=489` / `oldOnly=2` / `newOnly=0` / `neither=2,760`
  - **合计**：`both=2,583`（`exact_match=2,494`, `stack_args_mismatch=89`）、`oldOnly=2`、`newOnly=5`、`neither=3,071`
- **轴 C（`generated/manifest.tsv` `abi_source=auto`，4,679 函数 vs `abi_summary.tsv`）**：
  - `agree_ecx_edx_cleanup_ret = 1,733` (37.0%)
  - `new_unset_where_auto_known = 1,152` (24.6%)
  - `new_extra_non_thiscall_regs = 1,080` (23.1%)
  - `new_found_conflict = 273` (5.8%)
  - `new_adds_ecx_or_edx = 267` (5.7%)
  - `new_drops_ecx_or_edx = 173` (3.7%)
  - `cleanup_or_ret_mismatch = 1` (`0x005069DC`)

---

## 3. 已定位的遗留问题

### P1 — `Load` 读取未锁定 `GlobalData` `Const` 槽位仍被 `strided_writes` 污染
- **位置**：`apps/age-engine/src/dataflow/unified_solver.cpp`（`ConstraintKind::Load` 的 `Const` 分支）。
- **现象**：提交 `bb7f9f77` 仅保护了 `slot.locked == true` 的 IAT 预置槽。所有 Pass 2 `pe_data` 注入槽均为未锁定（`locked == false`），在 `Load` 时仍会无条件合并 `GlobalData.strided_writes` 中的 `mod(0,4) / Any -> top`。
- **结果**：即使 `--allow-congruent-pe-data` 解锁了 262 个 `pe_data` 槽位注入，`fn_ptrs.tsv` 仍为 **0 行变化**。

### P1 — `written_global_slots` 残余 3 条 `Congruent`（5 条指令）
消除瞬态 `Store(Top)` 后，`Any` 已清零（0 条），但仍有 3 条 `Congruent` 阻断默认模式下的 `.data` 注入：
1. `mod(0,4)`：`0x0042A420 @ 0x0042A55B`、`0x00504233 @ 0x00504304`、`0x00504FFD @ 0x00505141`（`b_off=mod(0,4), acc=0x0`）
2. `mod(0,32)`：`0x004EDE91 @ 0x004EDF2F`（`b_off=mod(0,32), acc=0x0`）
3. `mod(0,2)`：`0x004F3D28 @ 0x004F3E0F`（`b_off=0x55E7A8, acc=mod(0,2)`，因 `add_access_offset` 丢弃了 `0x55E7A8` 基址）

### P1 — `pe_data` 注入槽全落为 `scalar`/`top`，且 `.data` 虚表 `0x5297DC`/`0x5297E0` 未被查询
- 开启 `--allow-congruent-pe-data` 后，262 个 `pe_data` 槽位最终分布为 `scalar=224, top=38, const=0, fn=0, ptr=0`。
- `fields.tsv` 中未出现 `global 0x5297DC` / `0x5297E0`（`Reg` 虚表），说明上游对象指针（`heap:5154142 + 0xAA514` 或 `global 0x55E1BC`）已在到达虚表 `Load` 前退化为 `top`。

### P1 — `global 0x55E1BC` 仍为 `top`；`_malloc` / `operator new` / `sub_415640` 仍为 `general`
- 虽然 `0x004EA55E`（`HeapAlloc`）已精确解出 `0x0051D254`，但：
  - `0x004EA519`（`_malloc`）仍为 `general`（其内还调用了 `0x004FA51B`/`0x004FA36C`/`0x004F15FB` 等 `general` 函数及 `0x004EE0D3` `unset` noreturn）；
  - `0x004E7D0D`（`operator new`）仍为 `general`（调用 `_malloc` 与 `0x004E873D`）；
  - `0x00415640`（主对象构造）仍为 `general`；
  - `fields.tsv` 中 `global 0x55E1BC` 仍为 `4  top  store`（`diagnostics.tsv` 报 326 次 `mutable_global_slot`）。

### P2 — 轴 B / 轴 C 剩余差异待审计
- 轴 B：`reg` 仍有 `2,760` 条双方未解出（主要是非 IAT 的虚表/回调调用），以及 `89` 条 `stack_args_mismatch`。
- 轴 C：`new_found_conflict=273`、`new_adds_ecx_or_edx=267`、`new_drops_ecx_or_edx=173`、`cleanup_or_ret_mismatch=1`（`0x005069DC`），尚需抽检 `.lst` 区分既有 `auto` ABI 误标与新分析假阳性。

---

## 4. 建议下一步（按优先级）

1. **在 `ignore_unbounded_for_pe_data` 开启时同步隔离 `GlobalData.strided_writes` 中的 `Any`/`Congruent`**：避免 `pe_data` 注入槽在 `Load` 时仍被 `mod(0,4) -> top` 污染，同时查明那 38 个 `pe_data` `top` 槽位的具体成因。
2. **定位 `global 0x55E1BC` 与 `heap:5154142 + 0xAA514` 退化为 `top` 的具体写入/汇聚点**：这是解锁 `0x005297DC`（`Reg` 虚表）与轴 A 161 条 `indirect-overrides.tsv` 的关键路径。
3. **补强 `Const + Congruent` 基址保留（`0x004F3E0F`）**并视需要收敛 `0x0042A420`/`0x00504233`/`0x00504FFD`/`0x004EDE91` 的循环步进范围。
4. **抽检轴 B `stack_args_mismatch=89` 与轴 C `cleanup_or_ret_mismatch=1`（`0x005069DC`）**：快速确认既有 `auto` ABI 真实错误。
