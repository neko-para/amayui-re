# AOT · 已知 shim 直呼（timeGetTime 3 站）

- id: REQ-01M8P27RWY6PY684FKKNRYYYSX
- type: req
- status: done
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/lift_shim_import_reg.cpp#lift-shim-import-reg/direct-ir-hit
- tags: [aot, performance, shim]

## 收什么

把 `timeGetTime` 的 3 个 `call reg` 热站（`0x412417 / 0x41243B / 0x412496`，slot `0x51D450`，idx 7）
从 `ret i32 <stub>` → trampoline，改成 host `call @lift_clock_ms_direct`：helper 执行
`liftClockMsShimFast`，返回 resume EA；block 在 `next == resume` 时继续，不回 trampoline。

## 现状（2026-11-30）

- 生成期 `[Clock direct] 站点=3`；A 的 481 个站点 = `@lift_shim_reg` 478 + `@lift_clock_ms_direct` 3。
- ④ 帧 `shim_calls` **1,274,537 → 320,332（−954,205）**；`clock_direct` 逐帧 **954,209**；
  `clock_direct_slow=0`（`def->fast == ClockMs` 3/3）；`max_gap_insns=7`（<1 ms，不触发安全阀）。
- 整跑 info：`dispatch total 84,011,565 → 77,512,112`；`lifted 77,739,888 → 74,642,054`；
  `shim 6,271,677 → 2,870,058`；`clock_direct=3,488,076`（两臂 run 长度差 +0.33% insns，只作方向）。
- 干净 profile-only 3 对：中位 **537.598 → 514.050 ms（−4.38%）**，逐对中位 −4.51%，
  低于 5% 分辨率 ⇒ **只报方向，不报收益**。旧 `--profile-slow-frames` A/B 的 ~8.7% 是每
  `timeGetTime` 2 次取时的仪器税，**作废**。
- 回退：`--no-clock-direct`（生成期 / 运行期）、`--no-s7`、`--no-shim-import` 各 **9/9 逐字节**；
  `LIFT_CLOCK_DIRECT=OFF` 构建 `direct_sites=0 / reg_sites=481`，ON 恢复 `3/478`。

## 判据

- `apps/emulator-lift/tests/lift_shim_import_reg.cpp#lift-shim-import-reg/direct-ir-hit`：
  IR 形状 + `direct-diff` + gate/slow/off/no-s7/no-import 回退（267 checks）。
- 变异 `direct ClockMs 的 regv`：CTest 退出码非 0。
- 计数：④ `shim_calls` 少 954,209（±4）；`clock_direct` 逐帧等于 `timeGetTime` 调用数；`slow=0`。
- 墙钟**不作判据**（<5%）。

## 未做 / 风险

- win32 未测；`--profile` 的 `shim_ms` 漏 direct 段（报告已标注）。
- `logPresentedFrames` / `--max-frames` 在 direct 路径被跳过；`max_gap=7` 意味着下一个块边界在
  7 条 guest 指令内补上，但**未专门测试**；`0x412496` 静态长支本轮未命中。
- 通用 shim 直呼未做（下一步：`lift_shim_id` 作为执行体 + host 后置段）。

## 2026-12-10 后续裁决

- 运行期 `--no-clock-direct` 已删；A/B 改编译期 `-DLIFT_CLOCK_DIRECT=OFF` + 重生成（生成器仍认 `--no-clock-direct`）。
  M2′/M4 的 trampoline 快分支已删 ⇒ 只剩 IR 直呼 `@lift_clock_ms_direct`（非 direct 站点回慢路）。
