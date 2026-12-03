# winmm 定时器服务：one-shot / periodic / kill 同步 / id 生命周期

- id: REQ-01M8VAC2QSYEQ3A6YX877Q7ECB
- type: req
- status: dropped
- parent: REQ-01M7JHSDH16HCVEV4BA6NKSHN2
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

把 winmm 定时器从 `X86::shim.timers` + block-boundary 泵，改成宿主 `WinmmTimerService`（`runtime/winmm_timers.*`）：one-shot/periodic/kill/id 生命周期与 `TIME_KILL_SYNCHRONOUS` 由服务拥有；`TimeProc` 在专用 winmm guest 线程上执行。

## 判据

- 服务状态机：`arm` / `fire` / `kill` / `erase` / id 分配与回收；one-shot 触发即移除，periodic 续约；`kill` 等待在飞回调（5 s 上界 → 12 + warn，显式偏差）。
- 真机形态（`docs/03-emulator/winmm/report.md`）：唯一 `timeSetEvent` @ `0x4CFB61`；`TimeProc` = `0x4D5E40` → `0x4D4200` → `0x4D5E50` → `0x4D4270`；one-shot，movie EOS/`EC_COMPLETE`。
- 守卫：`apps/emulator-lift/tests/winmm_timer.cpp#winmm-timer-service/oneshot`、`#/periodic-kill`、`#/kill-synchronous`。
- 收口读数：movie 档 `synthetic: 定时器回调 ≥1`。

## 未做

- `uResolution` / `timeBeginPeriod` 不建模；多 timer 并发不建模（本作串行）；每线程消息队列不建模。
- `TIME_KILL_SYNCHRONOUS` 5 s 上界是“确定性换忠实”的裁决；Pause 锁环未取证。
- 设计：`docs/03-emulator/winmm/design.md` §1/§6/§9。
