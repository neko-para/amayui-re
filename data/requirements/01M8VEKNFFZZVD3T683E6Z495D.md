# winmm 定时器线程化 + AOT boundary 拆除（设计 v2）

- id: REQ-01M8VEKNFFZZVD3T683E6Z495D
- type: req
- status: done
- parent: REQ-01M7JHSDH16HCVEV4BA6NKSHN2
- verify: apps/emulator-lift/tests/winmm_timer.cpp#winmm-timer-service/oneshot
- tags: [emulator-lift, aot, winmm]

## 一句话

把 winmm 定时器从 block-boundary 泵改成专用 winmm guest 线程（`WinmmTimerService` + 第二 `X86`），并把 boundary 上的 timer/宿主事件语义全部拆走；`pumpHostEvents` 回 Win32 消息泵。设计：`docs/03-emulator/winmm/design.md`（v2）。

## 判据

- 守卫：`apps/emulator-lift/tests/winmm_timer.cpp#winmm-timer-service/oneshot`（核心，133 checks）；
  `tools/test/aot-boundary-shape.test.mjs#aot-boundary-shape/no-host-semantics`（边界形状，5/5）；
  `tests/winmm_context.cpp#winmm-second-context`（checks 见实测（2026-12-10 = 150；`node --test`/CTest 输出为准））；
  `tests/winmm_cs.cpp#winmm-cs-block`（28 checks）；
  `tests/seh_second_context.cpp#seh-second-context`（26 checks）；
  `tests/winmm_no_atomic.cpp#winmm-no-atomic`（68 checks）。
- 收口读数：AOT 服务路由（`winmm-timer-service/route-shim`）+ AOT `token violations=0` +
  REIGN/FELLOW 指纹。movie `synthetic>=1` 在本机 normal path **不可达**：30 fps 最后一帧的
  `m_SignalTime` 距 clock < 50 ms ⇒ `sub_4D5E50` 直接 `EC_COMPLETE`，不 arm；win32 / 异步 EOS
  是否 arm 仍待核（显式偏差，不伪造回调）。

## 已落地（2026-12-03）

- **P1 服务**：`WinmmTimerService` + `WinmmRunner` + FakeRunner；one-shot/periodic/kill/`TIME_KILL_SYNCHRONOUS`/
  5 s 上界 / 12 / 未知 11 / `stop()` 有界 `_Exit(6)`。
- **P2 基础设施**：`ProcessState`（`va_*` / 唯一 thread id / TLS 位图）、`Clock` seqlock（`hostPaused`）、
  `GuestLayout` 三页（winmm TEB/TLS/1 MiB 栈）、`X86` 的 `proc/seh/winmm/guest_thread_is_main` + `sehOf`。
- **P3 第二上下文 + 原子闸**：`WinmmContext`（私有 X86/栈/TEB/TLS/Seh/GuestCallStack）；
  `guestAtomicGate`（解释器入口 + AOT deopt + Interlocked/SList），主线程/audio feeder 放行；
  UI 闸在 `!guest_thread_is_main` 时所有类 LoudStop。
- **P4 接服务**：`timeSetEvent/timeKillEvent` 路由；AOT `AotWinmmRunner` / 快照 TEB / 生命周期 /
  三段式 `releaseAll` / `_Exit(6)` / 摘要 `winmm-seh` / `failedFast` 失败面。
- **P5 boundary 拆除**：删 `fireDueTimer`/②/⑤/节流变量/旧计数；形状守卫翻面；
  **P6 已删除 Machine 的旧定时器路径**（用户 2026-12-03：无 AOT 之外的产品路径；`timer-ext` 一并删）。
- 消息泵 / UI 闸（phase 1）：`HostEventPump` wait_ms、Peek/Wait 限频、AOT 边界宿主泵删除；
  A/B FELLOW −21.61% / REIGN −35.23%（phase 1，`docs/03-emulator/host-pump.md`）。
- 设计/取证/复审：`docs/03-emulator/winmm/`；残留接口/3D 缺口：`docs/03-emulator/residual-api/`。

## 未做 / 待核

- **movie `synthetic: 定时器回调 ≥1` 未观测到**：macOS headless（无 `--skip-logo`、max-frames 100000、
  time-limit 150）exit 0 / frames=1930 / `synthetic=0` / 无 `timeSetEvent`；自然片长 probe 也真的播完
  （completed=true，259 帧，8.642 s），`timeSetEvent` 仍 0 次。原因：30 fps 最后一帧的 `m_SignalTime`
  距 clock < 50 ms ⇒ `sub_4D5E50` 走直接 `EC_COMPLETE`，不 arm。**本机 normal play path 不经过
  定时器分支**；⛔ 不能据此声称 movie EOS 回调已验证；待 win32 / 异步 EOS 场景实测。
  C0-6（回调撞 `hostThreadGate` / d3d9）也因未 arm 而**未被激活**。
- **guest 原子性 / TSO 仍未建模**：C2 只是硬闸（不许落进来），C1 静态可见面 0 但闭包不闭合
  （7 个间接点；`renderer+8` 是 C3 共享字面）。C3 `--winmm-atomic-audit` 属诊断档，未做。
- **AOT 原子指令 deopt**：`unsupportedReasonOf` 让原子指令走 `lift_one`（276 个 EA，折叠后下界）；
  静态检查显示引擎热路径无原子站点，但 P4/P6 的有交互窗口成本未测。
- **暂停 / 控制层**：`Clock` 已有 `hostPaused`；`winmm_inflight` 的 `sample`/`screenshot` 限定
  （`kSampleInflightWaitMs=1000`）未接控制层。
- **旧协作式路径已删除**：`Machine::fireDueTimer` / `GuestTimer` / `ShimState::timers` / `timer-ext` /
  `kernel32_time` 旧 vector 全删；`cpu.winmm == nullptr` 是响亮停；`kTimerCallbackReturnEa` 只保留给 AOT runner。
- **多 timer 并发 / TLS destructor / uResolution / 每线程消息队列 / `--trace-shims` 完整互斥**仍不做；
  `TIME_KILL_SYNCHRONOUS` 5 s 上界 / 超时 12 是本线文档化偏差。
- 3D / 动态导入的缺失接口不在本单：见 `REQ-01M8X2MM…`（3D P0–P3）与 `REQ-01M8X2NMZ…`（7 个动态名）。


## 收口（2026-12-03）

- P1 `503999c`（服务）· P2 `b2f14e9f`（ProcessState/Clock/布局/X86 接缝）· P3a `12bb0b64` /
  P3b `f9d5b320` / P3c `3f349f6c`（第二上下文 / SEH / CS / 原子闸）· P4a `0a1ad748` /
  P4b `68f63ef3`（接服务 / 生命周期 / 摘要）· P5 `94119db8`（boundary 拆除）·
  非 AOT 旧路径删除 `f26f907e`。
- 守卫：`winmm-timer-service`（133 checks）· `winmm-second-context`（153）· `winmm-cs-block`（28）·
  `seh-second-context`（26）· `winmm-no-atomic`（68）· `aot-boundary-shape`（5/5）。
- 最终指纹：FELLOW/REIGN 的 stop/table/region/token 同 phase 1 基线（详见
  `docs/03-emulator/winmm-thread.md` §2）；REIGN `synthetic=0`（本机不 arm）。
- 显式未验证：win32 / 异步 EOS 的 `timeSetEvent` 分支、C0-6（回调撞 UI 闸）、TSO/原子性建模、
  控制层 `winmm_inflight` 限定。
