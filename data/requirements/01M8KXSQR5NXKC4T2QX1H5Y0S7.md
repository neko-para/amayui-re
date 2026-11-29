# AOT · IAT 直呼 + timeGetTime/Peek 快路径：削 REIGN 帧的 shim 边界税

- id: REQ-01M8KXSQR5NXKC4T2QX1H5Y0S7
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [aot, performance, lift]

## 一句话

REIGN 的「移動 / 放置」各有一帧 ~1.4 s（产品口径），其中约 24% 是 shim 入口的锁/POD/令牌 chrome、约 13% 是块边界税；把 `call [IAT槽]` 在生成期直呼、把 `timeGetTime` 全内联、把 `PeekMessageA` 的直调路径折薄。

## 现状（2026-11-29 读数，详见 `docs/03-emulator/perf-reign-move.md`）

- 帧 1604：1470.3 ms / 280,855,910 insns / shim 358.2 ms（`timeGetTime` 954,209 次 243.2 ms；`PeekMessageA` 318,070 次 105.1 ms）。
- 帧 1726：1466.9 ms / 310,498,850 insns / shim 350.3 ms。
- 循环本体 = `COUNTLINK.BIN` 的 954,209 条 opcode，非墙钟驱动（两次运行 `insns` 逐位相同）。
- 拆账：shim chrome 234–266 ms、shim 体 65–97 ms、trampoline 边界 ~190 ms（13.4 派发/回合）、guest lift ~730 ms。
- IAT 静态证明（`.tmp/iat-static/report.md`）：310 槽 `[0x51D000,0x51D51C)`，guest 写 0、取地址 0。

## 计划（三步，各自可独立回退）

- **M1**：`call [IAT槽]` → 生成期 `lift_shim_import(idx)`（`SLOT_GATE` 缺省关；回退交回 trampoline）。预期 −20~30 ms。
- **M2**：`timeGetTime` 全内联（`fast=ClockMs`；有到期 winmm 定时器时回退）。预期 −210 ms。
- **M4**：`PeekMessageA` 直调快路径（A2：`fast==PeekDirect` 时直调真 `shimPeekMessageA`，跳过 trampoline 与 `invokeById` 锁；无读点观察者时免 token）。预期 −66~76 ms。
  - 注：A0（空队列直接返回 0）在 `--control-root` 下被 `controlInput != nullptr` 恒关，而 1604 的读数正是带控制层跑的 ⇒ A0 拿不到那 86.8 ms，已否。

## 判据

- 新 CTest `lift-shim-import`：IR 形状断言 + 与老路逐位差分（8 GPR/EFLAGS/insns/esp/内存）+ `take_control` / 未实现导入用例。
- 五项指纹逐位相同；`insns` ±0.2%；交错 ≥3 对取中位。
- 产品口径两帧：1.40 s → 目标 ~1.1 s（M1+M2）、~1.0 s（再加 M4）。
- M4 用同一二进制 `--no-shim-peek-fast` 做 A/B，比 `frame-ms` n=1604/1726 与 `shim_ms`。

## 未做

- E2（guest call/ret 结构化，估 −144~165 ms）：单列，等前三件读数再决定。
- `GetMessageA`：本场景 0 次调用，不做。
