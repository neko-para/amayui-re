# winmm 定时器线程化 + AOT boundary 拆除（设计 v2）

- id: REQ-01M8VEKNFFZZVD3T683E6Z495D
- type: req
- status: open
- parent: REQ-01M7JHSDH16HCVEV4BA6NKSHN2
- tags: [emulator-lift, aot, winmm]

## 一句话

把 winmm 定时器从 block-boundary 泵改成专用 winmm guest 线程（`WinmmTimerService` + 第二 `X86`），并把 boundary 上的 timer/宿主事件语义全部拆走；`pumpHostEvents` 回 Win32 消息泵。设计：`.tmp/winmm-thread/design.md`（v2）。

## 范围（一个整体改造，不拆单）

| 部分 | 判据 |
|---|---|
| winmm 服务 | one-shot/periodic/kill/id；`TIME_KILL_SYNCHRONOUS`；5 s 上界 → 12 |
| 第二执行流 | 私有 X86/栈/TEB/TLS/Seh/GuestCallStack；进程级标量；thread id |
| boundary 形状 | 删 `fireDueTimer`/②/⑤/`pumpHostEvents`；保留 ①/③ |
| 消息泵 | Get=5 / Peek=0 的 `wait_ms`；Peek/Wait `YieldGuard`；stop 迁移 |
| UI 硬闸 | `guestThreadGate`；MessageBox/AGERC/光标/队列/窗口 |
| CS | thread_id 不同 ⇒ 真阻塞；`releaseAll` 三段式 |
| 文档 | `--trace-shims` 互斥；SCOPE/contracts/README §2.5/… 16 行 |

## 判据

- 守卫：`apps/emulator-lift/tests/winmm_timer.cpp#winmm-timer-service/oneshot`（核心）；
  `tools/test/aot-boundary-shape.test.mjs#aot-boundary-shape/no-host-semantics`（边界形状）。
- 收口读数：movie `synthetic: 定时器回调 ≥1`；REIGN/FELLOW 指纹必须不变。
- 实现顺序：C1 闭包扫描 → `WinmmTimerService` + 第二 `X86` → boundary 拆除 → 消息泵 → UI/CS → 文档。

## 未做

- 原子性/TSO 未建模（C1-C4 四重防线）；C1 闭包扫描待做。
- Pause 锁环未取证；TLS destructor；uResolution；多 timer；每线程消息队列；trace 互斥；LTO 第二上下文；plugin 读定时器状态。
