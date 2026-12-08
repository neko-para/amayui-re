# 宿主 UI 入口的主线程硬闸（MessageBox / AGERC / 光标 / 队列 / 窗口）

- id: REQ-01M8VAC3MWRS77S5EQDXKFBS6C
- type: req
- status: dropped
- parent: REQ-01M7JHSDWT13XEZJHEET2BDH1C
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

宿主 UI 入口统一 `guestThreadGate(cpu,api)`：winmm 线程碰 `MessageBox` / AGERC 对话框 / `SetCursorPos` / 队列 / 窗口 / GPU / 字体 ⇒ LoudStop；`cpu.windows==nullptr` 安全。

## 判据

- A 类（队列/窗口/GPU/字体）⇒ LoudStop；B 类（模态/光标）⇒ winmm LoudStop、audio feeder 保留既有 Degrade。
- 守卫：`apps/emulator-lift/tests/winmm_gate.cpp#winmm-host-ui-gate/loud-stop`；fake sink 零调用。

## 未做

- 不实现每线程消息队列；winmm 回调里调 user32 消息 API = 响亮停。
- 设计：`docs/03-emulator/winmm/design.md` §2.6。
