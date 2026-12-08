# 第二 guest 执行流：每线程 TEB/TLS/Seh/GuestCallStack + 线程 id 唯一发号 + 进程级标量

- id: REQ-01M8VAC2ZMB59QZ31FM8ZQ9MCV
- type: req
- status: dropped
- parent: REQ-01M7JHSE82SRRH0QJ7G6GXRD0Y
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

为 winmm 回调建第二条 guest 执行流：私有 `X86` + guest 栈 + TEB/TLS/Seh/GuestCallStack；进程级标量（`va_cursor/va_limit/next_guest_thread_id/timer id`）收归 `ProcessState`；线程 id 唯一发号。

## 判据

- 每线程：TEB/TLS 值数组、`Seh`、`GuestCallStack`、`thread_id`；进程级：`va_cursor/va_limit`、`next_guest_thread_id`、`timer id`。
- `thread_handle` 是伪句柄常量 `0xFFFFFFFE`；`thread_id` / `TEB.UniqueThread` / `GetCurrentThreadId` 三处同值。
- 守卫：`apps/emulator-lift/tests/winmm_context.cpp#winmm-second-context/context`、`apps/emulator-lift/tests/region_layout.cpp#region-layout/winmm-stack`；`violations=0 / max-concurrent<=1`。

## 未做

- 原子性/TSO 未建模（C1-C4 四重防线，C1 闭包扫描待做）。
- TLS destructor / `FlsAlloc` 不建模；`TlsAlloc` 只清调用线程。
- 设计：`docs/03-emulator/winmm/design.md` §1.1/§2.5/§2.8。
