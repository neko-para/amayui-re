# 🐞S2 关窗被宿主看门狗抢停：点 X 直接退出，引擎「終了」二次确认框不出现

- id: REQ-01M8YJGC8A0EWNVBS07KN9SRJJ
- type: bug
- status: done
- parent: REQ-01M6P7DPEGRRBCRPXTE3F1GZ6Q
- verify: apps/emulator-lift/tests/present_window.cpp#present-window/close-no-stop-after-30-frames
- repro: apps/emulator-lift/tests/present_window.cpp#present-window/close-no-stop-after-30-frames
- severity: S2
- tags: [emulator-lift, win32, message-pump, present]

## 一句话

存档 018 → SC2060 稳定停在等待输入时，点窗口 **X** ⇒ 模拟器**直接退出**，引擎本该弹的「終了」二次确认框**不出现**
（真机同一存档有）。根因不是 guest 没收到消息，而是**宿主看门狗抢停**。

## 根因（2026-12-04 取证）

- X 的第一站是**宿主**：`SDL_EVENT_WINDOW_CLOSE_REQUESTED` → `requestClose()`：投一条合成 guest `WM_CLOSE(0,0)`，
  同时起 **3 个 present 帧 / 500 ms** 看门狗；到点 `requestStop()`（stop=true + 代 guest 造 `WM_QUIT`）。
- 引擎 WndProc（EA `0x004B92F0`，case 16 `0x004B95EC`）本来会 `_ShowDialog(3,hwnd,0)`（`dword_55E1B4` ← `0x0048E7B4`
  GetProcAddress `_ShowDialog@12`）**同步**弹框；答 1 ⇒ DestroyWindow → WM_DESTROY → PostQuitMessage；
  答 2/0 ⇒ 弹框返回后 `cancelCloseRequest()` 留窗。
- 看门狗按 present 帧计、guest 消息泵按引擎自己的节奏（EA `0x004123F6`）⇒ 两者不同步，"等待输入"时**稳定抢跑**。

## 修法（2026-12-04）

- **宿主只投递、永不停机**：删 3 帧 / 500 ms 看门狗（`advanceCloseFrame` + `submitFrame` 开头调用 + `close-deadline`），
  `requestClose` 只置 `close_pending` + 投 `WM_CLOSE`；`cancelCloseRequest` 只清去重位。
- 停机的唯一来源 = **guest**：`DestroyWindow` shim → `WM_DESTROY` → `PostQuitMessage`（`GetMessageA` 拿 WM_QUIT 返回 0）。
- `ESC → requestClose` 的宿主映射删掉（guest 自己会发 WM_CLOSE，旧写法会双发/双框）。
- `SDL_EVENT_QUIT`（会话结束）仍是宿主停机理；`no-guest-window` 分支保留（判据 = 没有可确认的 guest，不是"用户要关"）。
- `defWindowProcHost(WM_CLOSE)` 仍只 `return 0`（与 Win32 文档不符）⇒ 本单不修，见 `## 未做`。

## 判据

- `ctest -R '^present-window$'`：`close-posts-wm-close-no-stop`（队列恰好 1 条 `WM_CLOSE(0,0)`、hwnd=primaryWindow、
  `!stop` / `!quitPosted`、在途去重、cancel 后可再投）· `close-no-stop-after-30-frames`（取走 WM_CLOSE 后连跑 30 帧仍不停、窗口还在）。
- `ctest -R '^message-pump$'`：`guest-destroy-stops`（RegisterClassExA → CreateWindowExA → DestroyWindowA → WM_DESTROY →
  PostQuitMessage → GetMessageA 拿 WM_QUIT 返 0 ⇒ Stopped，`stop_why` / `host_stop_reason` 均 null）。
- 反证：把看门狗按帧加回 ⇒ `close-no-stop-after-30-frames` 第 3 帧红（251 checks / 5 fail）；还原后 sha256 逐字节相同。
- 日志判读（`--log-level info`）：应有 `[present] post WM_CLOSE` → `[msg] dispatch msg=0x0010` → `_ShowDialog@12`；
  不应再出现 `stop: grace-expired` / `stop: close-deadline`。

## 未做

- `defWindowProcHost(WM_CLOSE)` 只 `return 0`（Win32 合同应 `DestroyWindow`）—— 本作 WndProc 不依赖它，另单。
- pause（控制层）期间点 X 的实际落点**未取证**：`present.h` 与 `present_sdl.cpp` 的注释互相矛盾；日志可分辨
  （有 `post WM_CLOSE` ⇒ 投递；只有 `stop: <why>` 且无 dispatch ⇒ 宿主停）。要定案需一次真 run。
- 端到端仍靠人手点一次（无点击注入面）；配方见 `docs/03-emulator/host-pump.md` §6。
