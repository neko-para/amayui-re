# AOT · IAT 直呼 + timeGetTime/Peek 快路径：削 REIGN 帧的 shim 边界税

- id: REQ-01M8KXSQR5NXKC4T2QX1H5Y0S7
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/lift_shim_import.cpp#lift-shim-import/ir-hit
- tags: [aot, performance, lift]

## 一句话

REIGN 的「移動 / 放置」各有一帧 ~1.4 s（产品口径），其中约 24% 是 shim 入口的锁/POD/令牌 chrome、约 13% 是块边界税；把 `call [IAT槽]` 在生成期直呼、把 `timeGetTime` 做成 trampoline 内快路径、把 `PeekMessageA` 的直调路径折薄。

## 现状（2026-11-29 读数，详见 `docs/03-emulator/perf-reign-move.md`）

- 帧 1604：1470.3 ms / 280,855,910 insns / shim 358.2 ms（`timeGetTime` 954,209 次 243.2 ms；`PeekMessageA` 318,070 次 105.1 ms）。
- 循环本体 = `COUNTLINK.BIN` 的 954,209 条 opcode，非墙钟驱动（两次运行 `insns` 逐位相同）。
- 热站点是 `.text:00412408 mov ebx, timeGetTime` + `00412496 call ebx`（**寄存器间接**）。
- IAT 静态证明（`.tmp/iat-static/report.md`）：310 槽 `[0x51D000,0x51D51C)`，guest 写 0、取地址 0。

## 已落地

- `5e92fb3` M1：`call [IAT槽]` → 生成期 `lift_shim_import(idx)`（`--no-shim-import`）；静态直呼站点 1,783 个、`timeGetTime` 直呼 38 个（整跑 9.2%）。REIGN 热站点是 `call reg` ⇒ 本帧覆盖 0。
- `aca7cf4` M2′：`timeGetTime` 的 **trampoline 内**快路径（`shim_clock_fast.h`；取 token；postlude 不动；`--no-shim-clock-fast`）。同二进制 A/B：wall 1314.4 → 1202.7 ms（−8.5%，非独占机器）；`clock_fast` 整跑 14,822,508 == `timeGetTime` 总调用数；`insns` 差 +185。

## 计划（剩余）

- **M4**：`PeekMessageA` 的 trampoline 内快路径（`fast=PeekDirect`；直调真 `shimPeekMessageA`，跳过 `invokeById` 锁/POD；无读点观察者时免 token；`--no-shim-peek-fast`）。预期 −50~65 ms。
- **E2**（单列，估 −144~165 ms）：guest call/ret 结构化，等 M4 读数再决定。

## 判据

- CTest `lift-shim-import`（IR 形状 + 与老路逐位差分 + alias 形态 + `take_control` / 未实现导入 / 快路径 A/B）。
- 五项指纹逐位相同；`insns` ±0.2%；交错 ≥3 对取中位。
- 目标：产品口径两帧 1.40 s → ~1.2 s（已达成 M2′）→ ~1.1 s（M4）。

## 未做 / 待核

- `--max-insns` / pause 的检查点变稀（直呼不回 trampoline）：未量。
- M2′ 同档 A/B 的 wall 降幅（−112 ms）大于 `shim_ms` 降幅（−54 ms），约 58 ms 未归因（需窗口 profile 同期 A/B）。
- `GetMessageA`：本场景 0 次调用，不做。
