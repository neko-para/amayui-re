# AOT · PeekMessageA 直呼（绝对 IAT 槽；通用 shim 第二例）

- id: REQ-01M8P6B4JEQW308Q0YM0H9KX0T
- type: req
- status: done
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/lift_shim_import.cpp#lift-shim-import/peek-direct-fault
- tags: [aot, performance, shim]

## 一句话

把 `PeekMessageA` 的**绝对 IAT 槽**热站（`0x41237D`，④ 帧 318,068 次）从 `@lift_shim_import` 改为
`@lift_peek_direct`：helper 执行 `liftPeekShimFast`，`next == resume` 时 block 继续，不回 trampoline。
本轮只做 Peek；通用化/`Present` 先排除。

## 依据 / 设计（`.tmp/lift-eff/generic-shim-design.md`）

- 热站是 **绝对槽**（B2′），不是 `call reg`；A 的 4 个 reg Peek 站不是热点，本单不做。
- helper `lift_peek_direct(idx, slot, st, cpu)`（无 `regv`）：复用 `importGate` +
  `liftPeekShimFast`；gate 失败返回槽值（与 `lift_shim_import` 逐位相同）；trace /
  `--no-shim-direct` / `--no-shim-peek-fast` / `windows==null` / fast 降级 / `LIFT_WATCH`
  返回 `stub_ea`（`peek_direct_slow`）；命中快叶子返回 resume；`take_control` 返回 `cpu.eip`
  （≠ resume ⇒ 回 trampoline）。
- **新发现（硬点）**：`liftPeekShimFast` 返回 `ret` 时不看 `cpu.running`；trampoline 紧接查，
  direct 里会静默继续。契约必须 `return cpu.running ? ret : ::kLiftHalt`，配 `peek-direct-fault`。
- 计数：④ `shim_calls` 320,332（A+clock direct）→ **≈2,264**；`dispatch total −≈636k`；
  `peek_direct ≈318,068`、`slow=0`、`peek_fast` 是超集（不可相加）。
- 墙钟 ≈ **1.5%**（<5% 只报方向）；⛔ 不用 `shim_ms` 30 ms 当收益（shim 体照跑，只是移出
  trampoline 计时桶）。
- 后置段：`logPresentedFrames` 对 Peek 可证 no-op；`--max-frames` / `frame_watch` / `frame_prof_`
  不适用；`deliverQueue`/插件读点/`GuestToken` 全在 shim 内不变。
- 回退：运行期 `--no-shim-direct`、`lift-gen --no-shim-direct`（8 份 `.ll` + `split.txt` 逐字节）、
  `--no-shim-import` / `--no-s7`、`-DLIFT_SHIM_DIRECT=OFF`。
- 守卫：扩 `lift-shim-import-reg`（IR/三档回退）与 `lift-shim-import`（逐位差分/gate/slow/
  take_control/fault）；变异 = 去掉发射器 `peek_direct_imports` 检查。

## 判据

- 新测试 `peek-direct-*`（IR 形状 + 与 `lift_shim_id`/老路逐位差分 + gate fail + slow +
  take_control + `peek-direct-fault`）；先红后绿。
- 计数：④ `shim_calls` 再降 318,068；`peek_direct` 命中；`slow=0`；`dispatch` 同向。
- 回退面逐字节；不碰 S7；`Present` 不进 direct。
- 墙钟只报方向（<5%）。

## 未做 / 风险

- 通用化（`lift_shim_id`/`liftShimCommon`）；`Present`/会置停的 shim 的停因等价性。
- win32 未测；318,068 里走 `0x41237D` 的份额由 `peek_direct: hits` 判，不猜。
- fault 夹具若退化（桩 fn 置停）如实标注。

## 2026-12-10 后续裁决

- 运行期（产品 CLI）开关 `--no-shim-direct` / `--no-shim-peek-fast` 已删（未知参数 ⇒ exit 2）；A/B 改编译期
  `-DLIFT_SHIM_DIRECT=OFF` + 重生成。`windows==null` 不再是运行期 slow 判据：改为 ABI 前置条件
  `assert(cpu.windows != nullptr || !cpu.guest_thread_is_main)`（winmm 第二上下文是唯一例外）。
