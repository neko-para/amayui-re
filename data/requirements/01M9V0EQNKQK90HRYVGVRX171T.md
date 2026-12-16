# v13 覆盖扩容的 split 预算：20 MiB 上界 vs 提高 LIFT_AOT_SPLIT（待裁决）

- id: REQ-01M9V0EQNKQK90HRYVGVRX171T
- type: req
- status: done
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- done_reason: 用户 2026-12-15 裁决：接受边界扩大（保持 split=8、提高 kMaxPartBytes）；后续 IR 缩减后回收上界。
- tags: [emulator-lift, aot, split, decision]

## 收什么

为 v13 覆盖扩容后的 split=8 IR 体积做裁决。当前 1,332 根 ON split=8 的 `max-part=20,461,026 B`（C1+S4b 后），上界 `kMaxPartBytes=20,971,520`（20 MiB）只剩 **510,494 B** 余量。U1 fs/gs 预计新增约 210 个静态无 x87/div 的根（全树 +14.2–20.1 MB；见 `docs/03-emulator/v13/s4b/fsgs-design.md` §5）⇒ 大概率越过 20 MiB。⛔ 上界 / SPLIT 是设计裁决，不由 agent 擅自改。

## 选项与代价

1. **保持 split=8，提高 `kMaxPartBytes`**（`lift_gen.cpp` 的 20 MiB 上界 + `tests/cmake/lift_aot_split.cmake` 两处同步）：产物形状不变；单份 clang 编译更慢/内存更大（当前 max-part≈20.46 MB）。
2. **保持 20 MiB，提高 `LIFT_AOT_SPLIT`**（如 10/12）：clang 并行度更高；产品 shape 从 `split8` 变 `splitN`（`LIFT_AOT_SHAPE`、测试、历史读数都要跟着改）。
3. **减 IR**：删/重构每根 U 旧体（`@lift_old_`）、support 重复等（目标态第 2 步，较大且牵动语义）。

## 判据

选定后：1,332 根 ON split=（8 或新 N）`--verify-split` 通过；U1 fs/gs 落地后 `max-part` 在上界内；需求/文档/提交收口。

## 未做

- 待用户裁决选 1/2/3；U1 的 `--verify-split` 实测值（设计估算不是读数）在实现后补。

## 裁决（2026-12-15，用户）

**选 1：接受边界扩大** —— 保持 `LIFT_AOT_SPLIT=8`，提高 `kMaxPartBytes`（`lift_gen.cpp` + `tests/cmake/lift_aot_split.cmake` 两处同步），因为**后续 IR 会缩减回来**（目标态继续删旧体/去重复）。新上界的数值由 U1 实现后按实测 `max-part` 定；⛔ 不改成无界、⛔ 不改 split。

## 落地（2026-12-16）

- U1 fs/gs 落地（`3e2f3ef7`）后实测 ON/split=8 `max-part=21,376,838 B`；按 `max(20 MiB, (ceil(M/1 MiB)+1)*1 MiB)` 固定新上界为 **22 MiB = 23,068,672 B**；两处同步，`--verify-split` 与手工脚本 OK。split 仍为 8，未改。

## 追加裁决（2026-12-16，用户）

x87 落地后 ON/split=8 实测 `max-part=23,777,452 B`，超过 22 MiB（23,068,672 B）708,780 B；用户裁决：**保持 split=8，固定上界直接放大到 30 MiB = 31,457,280 B**，不做动态 / 无界 cap；后续最终 IR 回落再处理，无需额外处理。cap 已在 `39c1b7cf` 同步（`lift_gen.cpp` / `tests/cmake/lift_aot_split.cmake` / `CMakeLists.txt` 注释）；x87 verifier 修复后的 ON `max-part=23,779,047 B`，`--verify-split` OK。split 仍 8，未改。
