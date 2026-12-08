# 消息泵接管宿主事件 + stop/quit 落点迁移 + 泵的 wait_ms

- id: REQ-01M8VAC3DNG3HC35HJQ6PP56JV
- type: req
- status: dropped
- parent: REQ-01M7JHSDWT13XEZJHEET2BDH1C
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

宿主事件泵回 Win32 消息泵：`GetMessageA` 阻塞泵；`PeekMessageA` 队列空时**限频**泵（`wait_ms`：Peek=0 / Get=5）；`DispatchMessageA` 不泵；`stopRequested` 搬到 Present 之后 + 消息泵之后。

## 判据

- 四个 API 责任表；`HostEventPump` 加 `wait_ms`；Peek/Wait 包 `YieldGuard`。
- `stop` 文本逐字 `present: 窗口关闭`；`host_stop_reason`。
- 守卫：`apps/emulator-lift/tests/message_pump.cpp#message-pump-stop/stop-after-pump`、`#/peek-nonblocking`。
- 代价：长帧内不再观察关窗（上界 = 下一次 Present / 消息读点），写进 `docs/03-emulator`。

## 未做

- Peek 限频 4 ms 阈值待核；headless 无 sink ⇒ 零影响。
- 设计：`docs/03-emulator/winmm/design.md` §4。
