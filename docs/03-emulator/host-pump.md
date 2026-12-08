# 宿主事件泵的落点与 A/B 读数（消息泵 + UI 硬闸，不涉线程）

> 需求：`REQ-01M8VEKNFFZZVD3T683E6Z495D`（只兑现设计 v2 的 §4 消息泵 + §2.6 UI 硬闸）。
> 口径（泵点 / 响应上界 / `--assert-guest-token` 不在 AOT）在 `design-notes.md` 的 `L3-host-pump-01`；
> 合同边界见 `contracts-win32.md` 的 L1-MSG-07。
> ⚠ 下面是**当时的**读数（命令 + 日期 + 平台 + 二进制），不是"现在有多快"的断言。

## 0. 快照

| 项 | A（基线） | B（改动后） |
|---|---|---|
| 平台 / 构建 | macOS arm64 · RelWithDebInfo · `LIFT_INSTRUMENT=ON` · `LIFT_AOT_LTO=ON` · `LIFT_AOT_SPLIT=8` | 同左 |
| 二进制 | `.tmp/winmm-pump-gate/bin-a/emulator-lift-aot` | `apps/emulator-lift/out/emulator-lift-aot`（副本 `.tmp/winmm-pump-gate/bin-b/…`） |
| sha256 | `54870cc29a62dbd4250b18ed19b966dbd9dbc9be76a697b3a66a49d529a5e0f7` | `1e10427166e3d9682ee2d8bc363678d805025667073ed892f99cf4328ae9238c` |
| HEAD | `4e6f130` + 改动前工作树 | `4e6f130` + 本改动（17 改 / 5 新） |
| 日期 | 2026-12-02 22:40–22:52（Asia/Shanghai） | 同左 |

★ **A 与 B 的 sha 不能当"重建过"的判据**：本仓同源码重建后 sha 也会变（LTO 链接 / 归档顺序）。
这里只记录"这两个文件是那两次 A/B 实际执行的二进制"。

## 1. 跑法（3 对交错，独占机器）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
node .tmp/winmm-pump-gate/ab.mjs \
  --a .tmp/winmm-pump-gate/bin-a/emulator-lift-aot \
  --b .tmp/winmm-pump-gate/bin-b/emulator-lift-aot --pairs 3
```

- 顺序 = **A1 B1 · B2 A2 · A3 B3**（每对按 A/B/B/A 展开；FELLOW 与 REIGN 各自 3 对）。
- 每次跑前 `apps/emulator-lift/tools/clean-appdata.sh <本次私有 appdata>`；不就地写 `saves/`。
- 计时档 = `--log-level warn`（默认）+ `--profile --profile-slow-frames 1000`；**指纹档**另跑
  `--log-level info`（见 §3）。
- FELLOW：`--present window --present-hidden --skip-logo --audio off --time-limit 300
  --plugin scripts/plugins/routes/scenario-fellow-switch.ts`。
- REIGN：`--present window --present-hidden --skip-logo --audio off --time-limit 180 --control-root <dir>
  --profile --profile-slow-frames 1000` + `apps/emulator-lift/tools/reign-move-profile.mjs`（两步，见 `perf-reign-move.md` §2）。
- 机器独占：A/B 期间没有第二个 emulator / 构建 / 变异自检；分析 agent 已停止。
- 原始结果：`.tmp/winmm-pump-gate/ab-results.jsonl`（逐跑）· `.tmp/winmm-pump-gate/ab-summary.json`（中位与 Δ）·
  `.tmp/winmm-pump-gate/fellow-*.log` / `reign-*.log`（`.tmp/` 不入库；命令与二进制 sha 已写在上面）。

## 2. 读数

### 2.1 FELLOW（6 个 profile 窗口的 `wall` 之和，ms）

| 对 | A | B |
|---|---|---|
| 1 | 2214.476 | 1731.905 / 1742.375 |
| 2 | 2210.357 / 2220.550 | 1742.846 / 1725.142 |
| 3 | 2231.167 / 2264.491 | 1734.179 / 1759.122 |
| **中位** | **2217.513** | **1738.277** |
| 变化 | — | **−21.61%** |

单窗口（B 的 6 个窗口逐项）：约 285–306 ms；A 约 362–405 ms。A 的窗口在 3 对里稳定在 2.21–2.26 s 总和，
B 稳定在 1.73–1.76 s ⇒ 不是单次抖动。

### 2.2 REIGN（④「移動」/⑤「放下」两个动作帧，取两帧中位，ms）

| 对 | A | B |
|---|---|---|
| 1 | 469.567 / 452.990 | 300.285 / 295.659 |
| 2 | 466.125 / 448.406 | 301.748 / 296.169 |
| 3 | 478.148 / 460.625 | 299.982 / 300.513 |
| **中位** | **463.375** | **300.134** |
| 变化 | — | **−35.23%** |

- 动作帧的 guest 指令数（insns 差）A ≈ 280.86 M / 314–315 M，B ≈ 280.86 M / 316 M；
  `insns` 的 0.4% 级差异来自驱动的固定 `wait()` 落点（**不作判据**）。
- REIGN 另有载入段的 1.30 G insns 帧：A 1448–1499 ms、B 1019 ms（同一改动也把它带快了；
  不在 ④/⑤ 判据里，只记录）。

## 3. 指纹（必须不变项）

| 项 | FELLOW A | FELLOW B | REIGN A | REIGN B |
|---|---|---|---|---|
| exit | 0 | 0 | 0 | 0 |
| stop 名 | `plugin-exit` | `plugin-exit` | `stopped`（`control: quit`） | `stopped`（`control: quit`） |
| stop eip | `004209D4` | `004209D4` | `004205CD`（单次） | `004771D0`（单次） |
| `table` | entries=35222 · misses=0 | entries=35222 · misses=0 | entries=35222 · misses=0 | entries=35222 · misses=0 |
| `region` | in_use=76091504 · peak=120144696 · surfaces=33 | 同左 | in_use=61992536 · peak=119683880 · surfaces=38 | 同左 |
| `token` | violations=0 · max-concurrent=1（计时档） | 同左 | violations=0 · max-concurrent=1 | 同左 |
| `frames` | 102（info 档） | 103（info 档） | 535（info 档） | 588（info 档） |

★ REIGN 的 `stop eip` 在**同一档 A 的多次跑里也会变**（Timer/quit 是控制层异步到达的）⇒ 它不是稳定指纹；
稳定的是 `stop` 名 + `exit` + `table entries/misses` + `region` 三元组 + `token`。
FELLOW 的 `stop eip` 稳定（`plugin-exit` 由 guest 在固定位置发起）。
★ `frames` 属于设计 §7.1 的"允许记录"栏（受日志 I/O / 墙钟影响）；上表只用于对照，不作 bug 判据。

## 4. 怎么解释（为什么是这两块带来的）

- A 的 AOT 块边界泵每 4096 guest 指令调一次 `presenter_.pumpHostEvents()`（并读一次 `stopRequested()`）。
  FELLOW 一个切换窗口 4.3e8 条指令 ⇒ 约 10 万次泵；REIGN 的 ④/⑤ 帧 2.8–3.1e8 条 ⇒ 约 7 万次/帧。
- B 把这笔钱换成：每次 Present（既有）+ 空队列 Peek/Wait 的**限频**泵（`wait_ms=0`，4 ms 占位）
  + Get 的阻塞泵（`wait_ms=5`）。REIGN 的 ④/⑤ 帧里 Peek 约 3.2e5 次，但实际 SDL 泵只有毫秒级限频后的少数几次。
- UI 硬闸在 Peek 热路径上只多一次 owner 线程比较（与既有 `pumpTimers` / `peekMatching` 的
  `checkMainThread` 同形）；上表的净收益已经把它包含在内。
- ⛔ `profile` 的 `boundary` 份额只是归因（A 的 FELLOW 窗口 25.3–26.9%），**不进任何判据**。

## 5. 没有证明 / 待核

- **4 ms 限频阈值**仍是占位：本轮无"Peek 调用数 vs SDL 泵次数"的独立计数读数；守卫只断言 `wait_ms==0`。
- **窗口可见时的关窗 / ESC 响应上界**没有做端到端 A/B（本 A/B 用 `--present-hidden`）；上界口径见
  `L3-host-pump-01`，设计 §4.2 已接受。⚠ 关窗**不再是"宿主在某个上界内停机"**这件事（§6：只投递、永不停机）
  ⇒ 这个上界的含义变成"最迟哪一次 Present / 消息读点把 `WM_CLOSE` 交到 guest"。
- **winmm 那一臂**没有消费者（第二 guest 线程未落地）⇒ UI 闸的"winmm 列"生产可达性 = 0；
  本轮的守卫证明的是"非 owner、非 feeder 上下文会被停"。
- `AotRunResult::host_stop_reason` 的端到端与 B 类 feeder Degrade 仍无专门测试（合同已登记）。

## 6. 关窗（`WM_CLOSE`）投递口径（2026-12-04 起）

> 这一节写的是**口径**（谁投递、谁决定停机、判据在哪），不是读数表。
> 需求侧起因：点窗口 X 后 run 在 guest 还没派发那条消息时就结束 ⇒ 引擎自己的二次确认框（AGERC
> `_ShowDialog@12` 的 `id == 3`）永远没机会出现。落点 `apps/emulator-lift/src/runtime/present_sdl.cpp`。

**宿主只投递，永不停机。** 一条关窗请求（OS 窗口的 X → SDL 的 `SDL_EVENT_WINDOW_CLOSE_REQUESTED`）在宿主侧
只做两件事：置去重位 `close_pending`、往 guest 队列投**一条**合成 `WM_CLOSE(0, 0)`（`Impl::requestClose`，
`present_sdl.cpp:390-406`）。`wParam == 0` 是关键：引擎只在 `wParam == 0` 时走二次确认（`wParam == 1` 是它自己
发的"跳过确认"，EA `0x004BA0BE`）。

- ⛔ **不再有 3 个 present 帧 / 500 ms 的宿主看门狗**（`advanceCloseFrame`、`kCloseGraceFrames`、
  `kCloseGraceNs`、`pumpEvents` 末尾的 `close-deadline` 全部删除）。旧看门狗到点无条件 `requestStop` +
  代 guest 造 `WM_QUIT`，而 guest 的消息泵按**自己的主循环节奏**跑（不是每帧）⇒ 它能在 guest 派发之前把 run 收掉。
- `close_pending` **只剩去重语义**：同一次关窗不投第二条；AGERC 答 **2/0**（タイトルに戻る / キャンセル）时
  `cancelCloseRequest()` 只清这一位（窗口留着，下一次 X 能再投），答 **1** 则保留（guest 自己走关窗链）。
  `--close-confirm` 的桥接语义不变。

**停机的唯一来源（关窗这一面）**：guest 自己走完它的链 —— `DestroyWindow`（shim 同步发 `WM_DESTROY`）→
guest 的 `WM_DESTROY` 分支 `PostQuitMessage(0)` → 主泵 `GetMessageA` 取到 `WM_QUIT` 返回 0 →
引擎走自己的收口 ⇒ `stop : stopped`（正常结局，`exit 0`）；**宿主没有参与** ⇒ `stop_why` / `host_stop_reason`
都不写（`message-pump/guest-destroy-stops` 断言的正是这一条）。
宿主**不**代发 `WM_DESTROY`、**不**代造 `WM_QUIT`、**不** `DestroyWindow`。
★ 反过来，`stop_why = "present: 窗口关闭"`（`kPresenterWindowClosedWhy`）只属于**宿主停**那三条
（`no-guest-window` / `sdl-quit` / `control-paused-close`）⇒ 看到它就别再指望"是 guest 自己退的"。

- `SDL_EVENT_QUIT`（会话结束 / 宿主级退出，`sdl-quit`）**仍是**宿主停机理（`present.h` 的 `hostQuitAction`：
  已有一条关窗请求在途时那条 `AppQuit` 被忽略 —— 它是"最后一个窗口在请求关闭"的同义反复）。
- **没有 guest 窗口可问**（`windows == nullptr` / `primaryWindow() == 0`，启动早期）⇒ 仍保留宿主停
  `no-guest-window`：判据是"**没有可确认的 guest**"，⛔ 不是"用户点了 X 所以停"。
- **ESC 不再映射成关闭**：宿主只把按键交给 guest（`input::key`，`WM_KEYDOWN` / `WM_KEYUP`）；guest 自己的 WndProc
  在 `WM_KEYDOWN` 分支里 `PostMessageA(hwnd, WM_CLOSE, 0, 0)`（EA `0x004B9367`）。宿主再发一条就是**双发**（两个确认框）。

⚠ **已知偏离：`control-paused-close`**（本轮未改，也不在"关窗只投递"的裁决范围内）。暂停期间"退出意图"的
**陈旧事件闸门**仍是宿主收口：`present_sdl.cpp:1001-1015` → `requestStop("control-paused-close")`
（`bye.reason:"window-closed"`），⛔ **不投 `WM_CLOSE`**；纯映射 `classifyStaleEvent`（`present.h:212-226`）把
`CloseRequest` / `EscapeKey` / `AppQuit` 都算 `HostStop`。它是控制层 `resume` 语义的一部分（暂停期的事件不许在
恢复首轮被当成"刚发生"），见 `control-plane.md` 的陈旧事件行。
"pause 期间点 X"的实际落点**未取证**：`present.h:190-193`（关窗事件拿不到陈旧戳 ⇒ 生产上 `CloseRequest` 到不了
`HostStop`，仍投 `WM_CLOSE`）与 `present_sdl.cpp:1003`（陈旧关窗 / ESC 当宿主 stop、不投 `WM_CLOSE`）的注释**互相矛盾**。
日志可分辨：有 `[present] post WM_CLOSE` ⇒ 走投递（guest 决定）；只有 `[present] stop: <why>` 且**没有**
`[msg] dispatch msg=0x0010` ⇒ 走宿主停（`control-paused-close`）。**要定案需一次真 run 的日志。**

**判据（CTest，两条注册名、三条 case）**：

```bash
ctest --test-dir apps/emulator-lift/out -R '^(present-window|message-pump)$' --output-on-failure
```

| case（`g_current_case`） | 所在 CTest | 锁的是什么 |
|---|---|---|
| `present-window/close-posts-wm-close-no-stop` | `present-window` | 新鲜关窗 ⇒ 队列里**恰好 1 条** `WM_CLOSE`（`message==0x0010` / `wparam==0` / `lparam==0` / `hwnd==primaryWindow()`）；`stopRequested()` / `quitPosted()` 都还是假；在途时第二条被去重；`cancelCloseRequest()` 之后能再投 |
| `present-window/close-no-stop-after-30-frames` | `present-window` | 取走那条消息后连跑 **30 个 present 帧**（guest 一条都没派发）⇒ 每帧都不停、窗口还在 —— 旧看门狗下第 3 帧就红 |
| `message-pump/guest-destroy-stops` | `message-pump` | 走完 guest 的关窗链（`DestroyWindowA` → `WM_DESTROY` → `PostQuitMessageA` → `GetMessageA` 返回 0 → guest 自己 `ExitProcess(0)`）⇒ `Stopped`；宿主 stop / `stop_why` 都不许被写 |

**日志判读**（`--log-level info`；停机那行是 `[present] stop: <why>`，`why` 只剩
`control-paused-close` / `no-guest-window` / `sdl-quit`）：

- 该出现：`[present] post WM_CLOSE hwnd=…`（**没有**"宽限 N 帧 / M ms"后缀）→
  `[msg] dispatch msg=0x0010 hwnd=…`（guest 真的派发了）→ `agerc!_ShowDialog@12` 的 `id=3` 一行。
- ⛔ **不该出现**：`[present] stop: grace-expired` / `[present] stop: close-deadline`（出现即说明跑到了旧二进制）。
- 只有 `post WM_CLOSE` 没有 `[msg] dispatch`、却出现别的 `stop:` ⇒ 宿主又抢跑了（回退）；有 `[msg] dispatch`
  但没有 `_ShowDialog@12` 那行 ⇒ 是系统框起不来那一面（`kernel32_agerc.cpp` 返回 1），**不是**投递口径。
