# CTX — 交接快照（2026-12-29 凌晨 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`fa8d9d01`（`fix(age-engine): allow address_taken inherited slots in tail-jmp entry_fill`）。
> `apps/age-engine/generated/` 已按 `AGE_ENGINE_OPTIMISTIC_PENDING=1` 重生成。

## 1. 当前读数与验证状态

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

## 2. 剩余 `<0x4C0000` 13 函数（49 行）根因分析

| 聚类 | 函数（行数） | 精确根因与修复方向 |
|---|---|---|
| **1. `plan_x87_memory` `fstp(m_esp32/64)`** | `0x00418340` (7)、`0x004734F0` (4) | **`0x00474143`（`0x004734F0`，`functions_06.cpp:10092`）**：仅 `fstp: esp_relative` 与级联 `0x00474146 call: call_args_mismatch`（另两处 `0x00473D67`/`0x00473E0A` 为独立 `indirect_jump`）。指令序列为 `sub esp, 8`（`0x00474100`）→ `fstp [esp+0]`（`0x00474109`）→ `call _ceil`（`0x0047410C`）→ `call __ftol2_sse`（`0x00474129`）→ `fstp [esp+0]`（`0x00474143`）→ `call _ceil`（`0x00474146`）→ `add esp, 8`（`0x00474151`）。`invalidate_reserve_candidates()`（`lower.cpp:14915-14955`）遇首个 `Op::Call` 即停止扫描且 reserve 槽在第一次 `_ceil` 后已退休，导致 `reserve_pending_slot_info()`（`lower.cpp:10948`）失配。<br>**`0x004183D8`（`0x00418340`，`functions_01.cpp:5919`）**：仅 `fstp: esp_relative` 与级联 `0x004183E2 call: call_args_mismatch`（`0x004183CF`/`0x004183D3`/`0x004183D4`/`0x004183DB` 的 `push` 均因该失败级联标为 `call_args_unconsumed`）。该指令原地覆写 `push ecx`（`0x004183D4`）槽位而非 reserve 槽，跳过 `reserve_pending_slot_info()` 后进入 `esp_relative_pending_write_shape()` → `esp_pending_relative_slot()`（`lower.cpp:10262-10287`），在 `emit_active_` 阶段因 `pending_` 为空或栈顶槽不满足 `width_bits == 32 && !value.empty()` 回退 `Reason::EspRelative`。 |
| **2. `m_ebp_idx32` 索引栈帧** | `0x004B06D0` (4) | 4 处 `manual_trap`（`functions_09.cpp:31467,31833,31865,31868`：`0x004B1270` `lea`、`0x004B14ED`/`0x004B1511`/`0x004B1518` `mov`）均满足 `is_indexed_frame_form()`（`lower.cpp:4106-4137`）。`guest_fn_004B06D0` 中的 `frame_buf[0x1680]` 来自 `!frame_buffer_mode_` 分支（`lower.cpp:24703-24705`），因此规划门控（`lower.cpp:10469,10681`）与发射端（`lower.cpp:12562`）均因 `frame_buffer_mode_ == false` 拦截 `FrameIndexed`（`0x004B1832` 为 switch 跳转表，与此无关）。全函数扫描（`.lst:280404-284846`）显示除 prologue/epilogue、对齐 NOP（`lea esp, [esp+0]`）及 `sub esp, 10h; mov eax, esp` 外，唯一可疑的 `ebp` 读取是 GS cookie 交错 epilogue `0x004B3FE0 pop esi; 0x004B3FE1 xor ecx, ebp; 0x004B3FE3 pop ebx; 0x004B3FE4 call sub_4E73EB`；`is_gs_cookie_xor_ebp()`（`lower.cpp:3630-3649`）已在 `k <= 8` 窗口内扫描，需确认 `0x004B3FE1` 前 8 条内是否存在 `mov ecx, [ebp-off]`。**约束**：不可直接移除 `frame_buffer_mode_` 门控（`0x004B06D0` 已有 `p0..p502` 提升标量，绕过门控会引入别名冲突）；应让其自然进入 `frame_buffer_mode_ = true`。 |
| **3. 跨函数跳内部标签** | `0x0041354C` (1) | `jmp 0x004123F0` 指向 `functions_00.cpp:34935` 内部标签 `L_004123F0`（非独立 group 入口）。 |
| **4. `push_cross_block` + `pop_without_push`** | `0x0040ED40` (10)、`0x00414AC0` (6)、`0x00489E50` (4)、`0x00428DB0` (3)、`0x0042D580` (3)、`0x0042E670` (2)、`0x00439200` (2)、`0x0043B260` (2)、`0x00420CC0` (1) | `lower.cpp:15238-15292`：已有 `PendingRef::Kind::Phi` / `pending_merge_eligible()`；`0x0040ED40` 与 `0x00414AC0`（占 14 行）前驱均调用 `guest_fn_004034E0(ecx)`（前面有未消费参数寄存器残留）。 |

## 3. 环境备注与重建设计稿

- 原 `.tmp/manual-4c/` 未入库且不在当前 checkout；本会话基于已跟踪文件重建：
  - `.tmp/manual-4c/analysis/entry-completeness-amendment.md`
  - `.tmp/manual-4c/analysis/stage4-design.md`
- 仓库工具链提示：sandbox 内 `clang-cl` 找不到 MSVC 标准库头文件，`cmake --build` 需提权运行；`ctest` 与 `age_engine_body_emit_gen.exe` 可在 sandbox 内运行。
