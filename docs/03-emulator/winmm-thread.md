# winmm 定时器线程化：落地形态与最终读数（2026-12-03）

> 设计/取证/复审：`docs/03-emulator/winmm/`。需求：`REQ-01M8VEKNFFZZVD3T683E6Z495D`。
> ⚠ 本文是**当时的读数**（命令 + 日期 + 二进制），不是"现在如何"的断言。

## 0. 落地形态（P1–P5）

| 件 | 落点 |
|---|---|
| 服务 | `src/runtime/winmm_timers.{h,cpp}`：表 / id / one-shot / periodic / `TIME_KILL_SYNCHRONOUS`（≤5 s，超时 12）/ `stop()` 有界 `_Exit(6)` |
| 第二 guest 上下文 | `src/runtime/winmm_context.{h,cpp}`：私有 `X86` / 1 MiB 栈 / TEB / TLS / `Seh` / `GuestCallStack`；`prepare` 只读主 cpu + 4 KiB TEB **快照** |
| AOT runner | `src/aot/aot_winmm.{h,cpp}`：return_ea → `kContinuationEa` → SEH；桩 EA `lift_shim_id`；非桩 `lookup`；无 guest 语义 |
| 接线 | `aot_host.*` / `aot_run.cpp`：首次 arm 懒启动；收口三段式 `releaseAll` + `YieldGuard` 包 `stop()`；`cpu_.winmm` 只许指向本宿主的服务 |
| shim 路由 | `src/shims/kernel32_time.cpp`：`cpu.winmm` ⇒ 服务；`nullptr` ⇒ **响亮停**（非 AOT 路径已删除，旧 `ShimState::timers` 不再存在） |
| 原子闸 | `src/runtime/guest_atomic.h`：解释器入口 + AOT deopt + Interlocked/SList；主线程 / `audio_feeder` 放行 |
| boundary | AOT 已删 `fireDueTimer` / ② / ⑤ / 节流变量（P5）；`Machine` 的旧协作式路径（`fireDueTimer` / `GuestTimer` / `ShimState::timers` / `TimerSavedRegs`）已于 2026-12-03 **一并删除** |

线程身份：winmm 回调有 `thread_id`（`ProcessState::allocGuestThreadId`）、`fs_base=winmm TEB`、
`guest_thread_is_main=false`；`hostThreadGate` 对非主 guest 上下文**所有类** LoudStop。
`WinmmContext` 的 `windows=nullptr`，所以 `cpu.windows` 不会被回调访问。

## 1. 守卫（全部 pure / 顶层 `if(LIFT_BUILD_TESTS)`）

| CTest | 读数 |
|---|---|
| `winmm-timer-service` | 133 checks（服务语义 / FakeRunner / route-shim / `_Exit(6)` 子进程） |
| `winmm-second-context` | 153 checks（fs_base/esp/thread_id/TLS/共享内存/`violations=0`） |
| `winmm-cs-block` | 28 checks（两条宿主线程的 CS 真阻塞） |
| `seh-second-context` | 26 checks（winmm `Seh` 与主 `Machine::seh()` 隔离） |
| `winmm-no-atomic` | 68 checks（gate / Interlocked / 解释器 `lock xadd`） |
| `aot-boundary-shape`（node） | 5/5（AOT 边界无 `fireDueTimer`/`pumpHostEvents` 等） |

## 2. 最终指纹（2026-12-03 · macOS arm64 · `bin-winmm` / sha `521c2957…`）

命令：`--present window --present-hidden --skip-logo --audio off --log-level info --no-clipboard`
（FELLOW 加 `--plugin scripts/plugins/routes/scenario-fellow-switch.ts`；REIGN 加 `--control-root` + 驱动脚本）。

| 项 | FELLOW | REIGN |
|---|---|---|
| exit | 0 | 0 |
| stop 名 | `plugin-exit` @ `004209D4` | `stopped` — `control: quit` @ `004205CD` |
| `table` | entries=35222 · misses=0 | entries=35222 · misses=0 |
| `region` | in_use=76091504 · peak=120144696 · surfaces=33 | in_use=61992536 · peak=119683880 · surfaces=38 |
| `token` | violations=0 · max-concurrent=1 | violations=0 · max-concurrent=1 |
| `synthetic` | — | 定时器回调=0 · 续延=68 |
| `[host-gate]` / `[atomic]` / `winmm :` | 0 | 0 |

⇒ 与 phase 1 的基线（`docs/03-emulator/host-pump.md`）相比，**stop 名 / table entries+misses /
region 三元组 / token 不变**；`frames` 变（102 / 567）属设计 §7.1 的允许栏。
两者都**不 arm** winmm 定时器 ⇒ 服务线程不存在；性能 A/B 只对 phase 1 的消息泵有意义
（FELLOW −21.61% / REIGN −35.23%），**不是** winmm 的收益。

## 3. movie：`synthetic=0`（未验证 EOS 回调）

headless、不带 `--skip-logo`、`--max-frames 100000 --time-limit 150`：
`exit=0` · `frames=1930` · `synthetic: 定时器回调=0 续延=314` · 没有 `timeSetEvent` / `[winmm]` / `winmm :` 行。
⇒ 本机快路径**没有 arm** winmm 定时器；不能据此声称 `CMovieTextureRenderer` 的 EOS 回调已在线程上跑过。
C0-6（回调撞 `hostThreadGate` / d3d9）也未被激活。待 win32 / 慢路径 / 强制延迟场景实测；
⛔ 不要为了 `synthetic>=1` 改判据或伪造回调。

2026-12-03 追加自然片长 probe（`--max-frames 600` / `--present headless` / `--audio off`）：
LOGO 影片真的播完（`completed=true`，259 帧，8.642 s，`samples=259`，`[dshow]` 首帧/末帧都有像素），
`timeSetEvent` 仍 **0 次**，`synthetic=0`。原因与设计一致：EOS 的 `Delay = (m_tStart + m_SignalTime −
clock)/10000`，本机 30 fps 影片最后一帧的 stop time 距当前 clock < 50 ms ⇒ `sub_4D5E50` 走
`jge 0x4D5EBC` 的直接 `EC_COMPLETE` 分支，不 arm。**这是当前 host 的 normal play path 形状，
不是实现漏了**；`timeSetEvent` 分支只在 EOS 提前 ≥50 ms 的场景（真机 dshow 的异步/缓冲）才会走。

## 4. 未做 / 待核

- **TSO / guest 原子性仍未建模**：C1 静态可见面 0 但闭包不闭合（7 个间接点；`renderer+8` 是 C3 共享字）。
  C2 是硬闸（不许落进来），不是"已建模"；C3 `--winmm-atomic-audit` 诊断档未做。
- **AOT 原子指令 deopt**：`unsupportedReasonOf` 让原子指令走 `lift_one`（`.lst` 折叠后 276 个 EA 下界）；
  静态检查显示引擎热路径无原子站点；有交互窗口成本未测。
- **控制层暂停**：`Clock` seqlock / `hostPaused` 已落；`sample`/`screenshot` 的 `winmm_inflight==0`
  限定（`kSampleInflightWaitMs=1000`）未接。
- 多 timer 并发 / TLS destructor / uResolution / 每线程消息队列 / `--trace-shims` 完整互斥仍不做。
- `TIME_KILL_SYNCHRONOUS` 5 s 上界 / 超时 12 是本线文档化偏差（真机无上界）。
