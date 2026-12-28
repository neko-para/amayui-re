# CTX — 交接快照（2026-12-29 凌晨 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`fa8d9d01`（`fix(age-engine): allow address_taken inherited slots in tail-jmp entry_fill`）。
> 工作树干净；`apps/age-engine/generated/` 已按 `AGE_ENGINE_OPTIMISTIC_PENDING=1` 重生成。
> 本会话已完成：**入口/归属 + SEH 联合模型重构（Stage 3.5a / 2.5 / 3.5b / 4 / 5 / 6）**，并完成 `<0x4C0000` 第一批通用修复。

## 1. 本会话已提交（`6a3d4089` → `fa8d9d01`）

### 1.1 入口识别重构收口
- `b7e76b70` — Stage 3.5a：`body_emit_gen.cpp` 支持 `entries-v2.tsv` v2.1 superset（12/14 列双模，锁定表头列数，仅 `origin=new_seed` 允许不在 `input_eas` 中）。
- `e2ad53e8` — Stage 2.5：`entries-v2.tsv` 扩为 v2.1（14 列 / 5557 行，5550 `v1_group` + 7 `new_seed`）、新建 `eh-owner-v2.tsv`（4 行）、重算 4 文件字母序 `SHA256SUMS`、更新 `entry_ownership_v2_guard.cpp` 与 `abi/v2/README.md`。
- Stage 3.5b：重生成验证 `apps/age-engine/generated/` 零 diff；CTest 绿灯。
- `7888df3e` — Stage 4：移除 4 个旧 workaround（`entry_stack_tail_ok`、`inherit_tail_abi`、`complete_tail_stack_abi`、`entry_stack_prefix_neutral`），接线 `entries-v2.tsv` 的 `tail_target_ea`（`7 files changed, 73 insertions(+), 989 deletions(-)`）。
- `820baa38` — Stage 5：`lower.cpp:record_eh_forbidden()` 加入 `eh_forbidden_reached` 错误码标签；修正 `eh-runtime.tsv:49-50` 的过期 `0 generated callers` 备注。
- `ca7c7024` — Stage 6a：`apps/age-engine/scripts/check_cross_fn_inline.mjs` 迁至 `abi/v2/entries-v2.tsv`。
- `10394898` — Stage 6：`apps/age-engine/abi/README.md` 标注 `groups.tsv` / `group-ranges.tsv` 为遗留 v1 输入，同步 v2.1 / Stage 5 状态。

### 1.2 manual 通用修复
- `77127b89`：`tail_target_ea` ABI 继承仅限非 `host_override` thunk（排除 `0x004E7094` `___CxxFrameHandler3` 被误继承到 544 个正常函数，`manual_rows` `5760 → 353`）。
- `98974596`：`abi/indirect-overrides.tsv` 补充 `0x0046F959`、`0x0046F9A3`（`sub_46F2D0` 清零，`353 → 349`）。
- `bec54f3b`：`lower.cpp:18715`（`pending window exceeds local pushes`）接入 `!opt_.optimistic_indirect_pending`（`sub_4B5550` 清零，`319 → 314`）。
- `6f24ee39`：`lower.cpp:18582`（Rule C1 return-flow）接入 `!opt_.optimistic_indirect_pending`（`indirect_manual_ambiguous` **`22 → 0`**，`314 → 292`）。
- `098a87c9`：`body_emit_gen.cpp:669` 允许小型非 host 尾跳转转发器（`v1_static_insns <= 8`）继承 `tail_target_ea` ABI（`292 → 268`）。
- `fa8d9d01`：`lower.cpp:21692`（`entry_fill`，仅 `insn.op == Op::Jmp`）放行继承的 `arg.address_taken`（`sub_4029B0` 清零，`268 → 266`）。

## 2. 当前读数与验证状态

- 生成器参数：`AGE_ENGINE_OPTIMISTIC_PENDING=1` + `apps/age-engine/out/bin/age_engine_body_emit_gen.exe`（16 parts / ~11s）。
- 最新读数：
  - `input_rows=5550`
  - `status_emitted_auto=5293` / `status_emitted_local_manual=87`
  - `status_manual_function=1` / `status_host_override=164` / `status_not_generated=5`
  - `manual_rows=266`（`manual_spots_local=265`）
  - `incompatible_calls=41`
  - `indirect_calls=5661` / `indirect_auto_inferred=5512` / `indirect_auto_override=144` / **`indirect_manual_ambiguous=0`** / `indirect_manual_unsupported=5`
  - **`<0x4C0000`：13 函数 / 49 行**（较初始 31 函数 / 99 行削减 >50%）。
- 具名 CTest（均绿）：`age-engine-body-abi`、`age-engine-entry-ownership-v2`、`age-engine-body-emit`。
- `node apps/age-engine/scripts/check_cross_fn_inline.mjs --summary`：`cross_fn_inline_total=406 P0=0 P1=406 P2=0 P3=0`。

## 3. 剩余 `<0x4C0000` 13 函数（49 行）已定位根因

| 聚类 | 函数（行数） | `.lst` / `lower.cpp` 精确定位 |
|---|---|---|
| **1. `plan_x87_memory` `fstp(m_esp32/64)`** | `0x00418340` (7)、`0x004734F0` (4) | `0x00474143`（`.lst:177628`）：`fstp qword ptr [esp+0]` 复用 `0x00474100` 的 `sub esp, 8`，但 `lower.cpp:14941-14954` 遇 `call` 终止 `reserve_owner` 扫描导致 `reserve_pending_slot_info()` 失配。`0x004183D8`（`.lst:35913-35920`）：`push ecx`（`0x004183D4`）后 `fstp [esp+0]` 原地覆写，未命中 `reserve`/`esp_pending_relative_slot`。 |
| **2. `m_ebp_idx32` 索引栈帧** | `0x004B06D0` (4) | `.lst:281615,281825,281843,281844`：`lea/mov [ebp+edi/eax*4+var_B8/B0]` 满足 `is_indexed_frame_form()`（`lower.cpp:4106`）几何条件，被 `lower.cpp:10469-10480`（`lea`）与 `:10681-10689`（`mov`）的 `frame_buffer_mode_` 前置门控拦截。 |
| **3. 跨函数跳内部标签** | `0x0041354C` (1) | `jmp 0x004123F0` 指向 `functions_00.cpp:34935` 内部标签 `L_004123F0`（非独立 group 入口）。 |
| **4. `push_cross_block` + `pop_without_push`** | `0x0040ED40` (10)、`0x00414AC0` (6)、`0x00489E50` (4)、`0x00428DB0` (3)、`0x0042D580` (3)、`0x0042E670` (2)、`0x00439200` (2)、`0x0043B260` (2)、`0x00420CC0` (1) | `lower.cpp:15238-15292`：已有 `PendingRef::Kind::Phi` / `pending_merge_eligible()`；`0x0040ED40` 与 `0x00414AC0`（占 14 行）前驱均调用 `guest_fn_004034E0(ecx)`（前面有未消费参数寄存器残留）。 |

## 4. 环境备注与重建设计稿
- 原 `.tmp/manual-4c/` 未入库且不在当前 checkout；本会话基于已跟踪文件重建：
  - `.tmp/manual-4c/analysis/entry-completeness-amendment.md`
  - `.tmp/manual-4c/analysis/stage4-design.md`
- 仓库工具链提示：sandbox 内 `clang-cl` 找不到 MSVC 标准库头文件，`cmake --build` 需提权运行；`ctest` 与 `age_engine_body_emit_gen.exe` 可在 sandbox 内运行。
