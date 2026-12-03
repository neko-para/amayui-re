# winmm 定时器线程化 + AOT boundary 拆除（设计 v2）

- id: REQ-01M8VEKNFFZZVD3T683E6Z495D
- type: req
- status: doing
- parent: REQ-01M7JHSDH16HCVEV4BA6NKSHN2
- tags: [emulator-lift, aot, winmm]

## 一句话

把 winmm 定时器从 block-boundary 泵改成专用 winmm guest 线程（`WinmmTimerService` + 第二 `X86`），并把 boundary 上的 timer/宿主事件语义全部拆走；`pumpHostEvents` 回 Win32 消息泵。设计：`docs/03-emulator/winmm/design.md`（v2）。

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
- 实现顺序：静态闭包扫描（见 `## 未做` 第 1 条）→ `WinmmTimerService` + 第二 `X86` → boundary 拆除 → 消息泵 → UI/CS → 文档。

## 本轮已落地（2026-12-02 · 不涉线程）

- **消息泵（§4）**：`HostEventPump` 带 `wait_ms`；Peek/Wait 限频非阻塞泵（`wait_ms=0`）、Get 阻塞泵（`5`）、
  Dispatch 不泵；`stopRequested()` 搬到 Present 后 + 消息泵后；**AOT 块边界泵已删**（`Machine::run` 的夹具泵保留）。
- **UI 硬闸（§2.6）**：`hostThreadGate`（A/B/C 类 + `windows==nullptr` 分策）；46 个 shim 入口 / 43 处门；
  B 类 feeder Degrade 逐字保留；置停文本中性 `host-ui-gate:`（不是 `winmm:`）。
- 守卫：`apps/emulator-lift/tests/message_pump.cpp#message-pump-stop/stop-after-pump`、
  `apps/emulator-lift/tests/winmm_gate.cpp#winmm-host-ui-gate/loud-stop`、
  `tools/test/aot-boundary-shape.test.mjs#aot-boundary-shape/no-host-semantics`。
- A/B（macOS arm64 · 3 对 · 2026-12-02）：FELLOW **−21.61%**、REIGN **−35.23%**；`exit` / `stop` 名 /
  `table entries+misses` / `region` 三元组 / `token` 不变。命令与逐对读数：`docs/03-emulator/host-pump.md`。
- 口径 / 响应上界 / `--assert-guest-token` 不在 AOT：`docs/03-emulator/design-notes.md` `L3-host-pump-01`；
  `docs/03-emulator/contracts-win32.md` L1-MSG-07。

## 未做

- **guest 原子性 / TSO 未建模**（`lock` 前缀只解码不执行，`Interlocked*` 是普通 rd32+wr32）。四道防线：
  1. **静态闭包扫描（待做，实现期第一件事）**：从 `TimeProc` `0x4D5E40` 出发的可达 EA 集合里，不得有 `lock` 前缀、`Interlocked*` 调用点、带内存操作数的 `xchg`；产物是 `EA → 是否原子` 的清单；没扫完不许把 movie 回调链标成“可执行”。
  2. **运行期硬闸**：winmm 线程执行到上述原子指令/API ⇒ 响亮停并点名 EA/API；主线程行为不变。
  3. **共享字审计（`--winmm-atomic-audit`，诊断档）**：主线程原子 RMW 目标地址 ∩ winmm 回调写过的地址 ⇒ 响亮停。
  4. **共享字落点**：回调链与主线程共享的 `+0x70/+0x74/+0x94/+0xB8/+0xBC/+0xC0` 必须在 `EnterCriticalSection(+0x94)` 里访问。
   细节与判据：`docs/03-emulator/winmm/design.md` §1.7。
- Pause 锁环未取证；TLS destructor；uResolution；多 timer；每线程消息队列；trace 互斥；LTO 第二上下文；plugin 读定时器状态。
- 本轮未兑现：`winmm-timer-service/oneshot`（线程轮）；4 ms Peek 限频阈值仍是待核占位；
  `AotRunResult::host_stop_reason` 的端到端与 B 类 feeder Degrade 无专门测试。
- **设计真源已入库**：`docs/03-emulator/winmm/design.md`（v2）· `report.md`（EA 取证）· `review-v1.md` /
  `design-v1.md`（历史）；2026-12-03 从 `.tmp/winmm-thread/` 原样迁入，⛔ 不再依赖 `.tmp`；`parts/1..7.md`
  是已并拆单提案（历史）。
- **判据悬空**：`tests/winmm_timer.cpp`（本单核心守卫）与同族 `winmm_context.cpp` / `winmm_cs.cpp` /
  `region-layout/winmm-stack` 当前都**不存在**；`requirements validate` 只校验 `verify:`/`repro:` 字段，
  正文里的悬空路径它抓不到 ⇒ 收口时照抄会红，先落地文件或改判据。
- **boundary 守卫次序**：`tools/test/aot-boundary-shape.test.mjs` 的 `REQUIRED` 白名单**要求**
  `fireDueTimer` / `kTimerCallbackReturnEa` / `pumpSyntheticEas` 在场（注释写明“属于定时器线程轮”）
  ⇒ 删它们之前必须先改这张词表，否则 `no-host-semantics` 先红。
