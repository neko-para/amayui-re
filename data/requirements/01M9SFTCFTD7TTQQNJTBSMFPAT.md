# 全闭包 3,376 根 rollout（M1 生成已绿；M2 编译 / M3 跑未做）

- id: REQ-01M9SFTCFTD7TTQQNJTBSMFPAT
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- tags: [emulator-lift, aot, closure]

## 收什么

把「全闭包 3,376 根」在 v13 之后**重新测一遍**，产出可复核的三态读数（绿 / 停在别的 EA / 崩）。
v13（S0–S5）改了调用点的形状 ⇒ 105 根之上的边界必须**重测**，不能引第 8 轮（v13 之前）的旧结论。

## 里程碑（每步一条判据；⛔ 不按 EA 前缀二分 —— 第 11 轮已判"非单调"）

| 步 | 做什么 | 判据 |
|---|---|---|
| **M1 生成** | `lift-gen --split 1 --proto-dabi-file aot/closure.txt --proto-dabi-skip-unsupported` | `exit 0` + `specialized+skipped==3376` + `.ll` 落盘 |
| **M2 编译** | 同一份 `.ll` 走 `clang -c -O2 -flto` | `build_exit=0`；红则贴**第一条** clang 错误 + 所属 `@g_<EA>_s` |
| **M3 跑** | boot-240（三态 oracle） | `stop_ea=00498AE4` / `frames=240` / arena 三元组 / `misses=0` |
| **M4 归因** | 只在 M3 红时做：按**形状类**分层 | 每个失败形态点名到 `@g_<EA>_s` 的形状（live-in/commit/handoff） |
| **M5 具名 route** | SAVE10（⛔ 只作指纹，不作 A/B） | `sync-call=42 ok=42 stop=0`（回调 EA 需与根集取并集） |
| **M6 形状** | 产物形状读数 | `rg 'lift_shim_post\|pd_cont_\|sp_over'` = 0 · seam define = 1 |

## 读数（2026-12-14 · macOS arm64 · HEAD `d223d8a8` · OFF 形状构建的生成器）

- **M1 绿**：`exit 0`、**18 s**（重跑 24 s）、`proto-dabi: specialized=2635 skipped=741 of 3376`、
  闭包五闸 PASS（`roots=3376 blocks=74664 entry=present`）、
  `lift_aot.ll` = **185,475,417 B / 5,123,233 行**、`sha256 536d7154…`（两次生成逐字节相同 ⇒ 确定性）；
  `@g_<EA>_s` define = **2635**（= specialized）、`@lift_call_guest_sync(` = 1、三个旧符号 0/0/0。
- ⚠ **2635/3376 ≠ 第 8 轮的 1942/3376**：那是 v13 之前的读数（S0 之后 call resume 不再整根 skip）；
  ⛔ 不要把旧数当基线。skip 明细在 `.tmp/v13-full/logs/`。
- **`split=8` 在全闭包上不可用**（独立缺陷 `REQ-01M9SCS8AKZ550C33N1R0FNG90`）：`exit 4`（`hostFault`）、
  part00 = **109,473,143 B**（≫ `lift-aot-split-manifest` 的 20 MB 上界）⇒ 语义里程碑**必须** `split=1`。

## 未做

- **M2 / M3**：编译 185 MB `.ll`（`-O2 -flto`，win32 历史 278 s / 188 MB）+ boot-240 三态 —— 本轮没跑。
- M4–M6。
- `split=8` 的形状工作（散开选中分量 / support chunk 只发一份 / 重新裁决 20 MB 上界）。
