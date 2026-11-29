# AOT · IAT 直呼 + timeGetTime/Peek 快路径：削 REIGN 帧的 shim 边界税

- id: REQ-01M8KXSQR5NXKC4T2QX1H5Y0S7
- type: req
- status: done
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
- `06f6733` M4：`PeekMessageA` 的 trampoline 直呼快路径（`shim_peek_fast.h`；`fast=PeekDirect`；取 token；`--no-shim-peek-fast`）。实测每帧只省 **13–22 ms**（设计单估 66–76 被证伪），`calls` 不变。

## 判据

- CTest `lift-shim-import`：237 checks（IR 形状 + 与老路逐位差分 + alias 形态 + `take_control` / 未实现导入 / 快路径 A/B / token 观察者）。
- 五项指纹逐位相同；`insns` ±0.2%；交错 ≥3 对取中位。
- 门禁（2026-11-30）：`pnpm test` 194/194 · `pnpm verify` 448 pass / 2 skip · `ctest` 149/149 · `pnpm typecheck` exit 0 · `requirements --validate` 6/6。

## 未做 / 待核

- **E2**（guest call/ret 结构化，估 −144~165 ms）：未开始，是唯一还能进 1 s 的大头，风险最高（影子返回栈 / 深宿主帧），需独立设计与复审。
- `--max-insns` / pause 的检查点变稀（直呼不回 trampoline）：未量。
- M2′ 同档 A/B 的 wall 降幅（−112 ms）大于 `shim_ms` 降幅（−54 ms），约 58 ms 未归因。
- `GetMessageA`：本场景 0 次调用，不做。
