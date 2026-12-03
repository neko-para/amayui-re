# 复审：`docs/03-emulator/winmm/design-v1.md`（627 行）

- 复审对象：设计 + `docs/03-emulator/winmm/report.md`（493 行真机取证）；代码只读，HEAD `667d33f`。
- 方法：`design.md` 的每条现状锚点都回到代码 / `.lst` 抽检；EA 用 `pnpm tools disasm-at at --ea …` 逐条核。
- 结论先说：**方案 (a) 的大方向成立，但 §2.8 的清单不够，且有 4 处会直接跑坏或静默错的细节**。
  最严重的是 winmm 回调帧只留 8 字节、`Clock` 的原子化只做了一半、`lock`/`Interlocked*` 的原子性在两条
  guest 流下没有建模、以及 Peek 的宿主泵其实是 **5 ms 阻塞**（不是设计写的 `wait=0`）。
- 另外：§2.8 实际只有 **10 行**（`design.md:319-330`），不是题面说的 11 条；我按 10 条复核，
  并把漏掉的几类单列在 P0/P1。

---

## P0 — 会直接跑坏 / 静默语义错（必须先改设计）

### P0-1 `design.md:165`：winmm 回调帧的 esp 少算了 16 字节

- **问题**：设计写 `esp = winmm_stack_top - 8`，紧接着 `[esp] = return_ea`、`[esp+4..+20] = 5 个参数`。
  5 参 stdcall 的帧是 **4（返回地址）+ 20（参数）= 24 字节**；`top - 8 + 24 = top + 16`，
  **最后 5 个 dword 落在 winmm 栈顶之外**（再往上就是 0x7F0000 与 heap 之间的未提交区）。
- **证据**：旧实现 `aot_run.cpp:311-340` 明确 `kFrame = 4 + 5*4 = 24`，`esp = base - kFrame`，
  `[base-24..base-4]`；`.lst` 0x4D5E40 的 `fptc` 是 `retn 14h`（20 字节参数）。
- **处置**：**改设计**。写成 `esp = winmm_stack_top - 24`（并明确 16 字节对齐策略；
  若要求 16 对齐，`top` 必须是 16 对齐再减 24 后验证，或先 `and esp,-16` 再留 24 字节）。
  `ret 20` 的校验应是“弹回 `winmm_stack_top`”，不是“弹回 top-8”。

### P0-2 `design.md:310-313`：`Clock` 的原子化只改了两个字段，读侧仍会读到不一致的冻结区间

- **问题**：设计说把 `frozen_` / `paused_100ns_` 改成 `std::atomic`（relaxed）就够了。实际
  `Clock::now100ns()` 在 `frozen_ == true` 时读的是 **`freeze_start_100ns_`**（`clock.h:55-60`），
  而 `freeze()` 现在的写序是 **先 `frozen_ = true`，再写 `freeze_start_`**（`clock.h:27-30`）。
  即使 `frozen_` 是 seq_cst，读者看到 `frozen_ == true` 时也**不保证**看到 `freeze_start_` 的新值；
  relaxed 更不保证。读到 0 时 `now100ns()` 返回 `0 - paused_100ns_`（下溢成巨大值）⇒
  **定时器会在暂停瞬间集体“到期”**。`unfreeze()` 也同理：若读者看到 `frozen_ == false` 但 `paused_100ns_`
  还是旧值，时间会向前跳一个暂停区间。
- **证据**：`clock.h:27-30`（写序）、`:55-60`（读 `freeze_start_`）、`:33-38`（`unfreeze` 写序）；
  设计只列了两个 atomic 字段。
- **处置**：**改设计**。要么给 `Clock` 加一把小锁 / seqlock（读侧一次取 `(frozen, start, paused)` 快照），
  要么把 `freeze_start_100ns_` 也改成 atomic 并把 `freeze()` 的写序改成“先 start 后 frozen（release）”、
  `unfreeze()` 改成“先 paused 后 frozen=false（release）”，并在读侧用 acquire。
  `hostPaused()` 的 1 ms 轮询不能修复这条读竞态。

### P0-3 `design.md:253-254` / §2.8：两条 guest 流真并行后，`lock` 前缀与 `Interlocked*` 不再原子

- **问题**：设计把“guest 数据竞争”归为真机语义（这是对的），但没区分 **同步原语**：
  本仓的 `InterlockedIncrement/Exchange/CompareExchange…` 是普通的 `rd32` + `wr32`
  （`kernel32_error_tls.cpp:185-220`），并且在 `lock` 前缀上 `Insn::lock` 虽然被解码
  （`insn.h:170`、`decode.cpp:366`），执行器 **完全没有使用**它（`exec_integer.cpp:414-427` 的
  `Xadd`/`Cmpxchg` 是普通读改写）。因此：
  ① 主线程执行 `lock xadd`、winmm 回调同时 `InterlockedIncrement` ⇒ 两边都可能丢更新；
  ② 回调与主线程各执行一条 `lock cmpxchg` ⇒ 不再互斥。
  这是“看起来能跑、偶尔少一次事件 / 少一帧”的典型静默错，不是数据竞争可以豁免的。
- **证据**：`insn.h:170`；`exec_integer.cpp:414-427`；`kernel32_error_tls.cpp:13`（文件头还写着
  “guest 单线程 ⇒ 普通读改写即等价”）；`thread-model-feasibility.md:29` 明确“真并行 ⇒ 必须软模拟
  x86 TSO”，`:260-273` 给出代价；`audio-implementation.md:278-281` 说只有音频例外。
- **处置**：**改设计 + 进未做**。至少二选一并写进设计：
  (a) 对 `lock` 前缀与 `Interlocked*` 用 `std::atomic_ref`（对齐时）/按地址的小锁实现；
  (b) 声明“本线不建模 guest 原子性 / TSO”，把这条列为**显式偏差**，并限制 winmm 回调只能跑
  “不含锁/原子”的短链。当前设计两者都没写，`§9` 的“做不到”里也没有它。
  （另：`guest_token` 只串行 **shim 调用**，不串行块内 guest 指令；`Interlocked*` 是 shim，
  它与另一条流的 **`lock` 指令**仍不受令牌保护。）

### P0-4 `design.md:398` / `:407-408`：Peek 的宿主泵被写成 `wait=0`，但实际安装的是 `pumpHostEvents(5)`

- **问题**：设计说 Peek 限频调用“已装的 `host_event_pump_`（wait=0，即 `aot_main.cpp:1548` 装的那条
  SDL 泵）”。但 `aot_main.cpp:1548-1549` 装的 lambda 是 `sdl_display->pumpHostEvents(5)`，
  `WindowManager::get` 正是围绕这个 5 ms 的 `SDL_WaitEventTimeout` 做 `YieldGuard`（`host_window.cpp:201-207`）。
  ⇒ 在 Peek 里复用同一个回调，**每次命中的 Peek 都会阻塞最多 5 ms**，同时
  `shimPeekMessageA` 当前**没有** `YieldGuard`（`user32_window.cpp:565-588`）⇒ 主线程持 guest 令牌
  睡 5 ms，音频 feeder / winmm shim 拿不到令牌。这与“PeekMessage 是非阻塞的”语义直接冲突，
  也会把 REIGN/FELLOW 的 Peek 热循环按 31.8 万次放大（`REQ-01M8P6B4JEQW308Q0YM0H9KX0T` 的读数只证明
  调用次数，不证明 SDL 泵是热点）。
- **证据**：`aot_main.cpp:1548-1549`、`host_window.cpp:201-207`、`user32_window.cpp:565-588`；
  设计 §4.1 的“队列仍空时”与 `Peek` 不阻塞的 Win32 文档口径也冲突。
- **处置**：**改设计**。给 `HostEventPump` 增加 `wait_ms` 参数（`get` 传 5，Peek/Wait 传 0），或为
  Peek 装第二条 `pumpHostEvents(0)` 回调；Peek/Wait 的泵必须用 `YieldGuard` 包住；限频状态放在主线程
  的 `WindowManager`/`ShimState`（不能放 `thread_local` 以外的地方），并给出“4 ms 阈值”的实测依据或
  明确标 `【待核】`。

### P0-5 `design.md:75-85`：`X86::shim` 里**进程级**的字段被按份拷贝，`va_cursor`/`next_timer_id` 会撞

- **问题**：设计只列了 `timers/callback/last_error/...` 的清理与 `next_pseudo_thread_id` 的进程级收归，
  但 `ShimState` 里还有：
  - `va_cursor` / `va_limit`（`x86.h:168-169`）：AOT 主 CPU 初值 0x20000000（`aot_host.cpp:280-282`），
    winmm 副本整份拷贝 ⇒ 两条流各自从**同一个地址**开始 bump。`VirtualAlloc` 只在 shim 里持令牌，
    所以调用会串行，但**两个副本的 cursor 不共享** ⇒ 第二、三次分配会返回**重叠地址**。
  - `next_timer_id`（`x86.h:182`）：新服务自己的表若仍从 `cpu.shim.next_timer_id` 发号，
    main 与 winmm 各有一份 ⇒ 同 id 两个 timer。
  - `thread_handle`（`x86.h:153`）：winmm 副本仍是主线程句柄，回调里 `GetCurrentThread` 返回主线程
    （`kernel32_error_tls.cpp:170`）。
- **证据**：`x86.h:145-188`；`kernel32_mem.cpp:513-540`；`kernel32_time.cpp:289`；`kernel32_error_tls.cpp:166-170`；
  `aot_host.cpp:280-282`。
- **处置**：**改设计**。`va_cursor/va_limit/next_timer_id/thread_handle` 必须收归进程级（HostServices 或
  `HandleTable` 的进程状态），或在服务/宿主里各留唯一一份；winmm 的 guest thread id 也要从同一个
  发号器取（见 P1-6）。§2.8 的“必修”表应新增这一条，而不是只写伪线程 id。

### P0-6 `design.md:293-302`：硬闸只写了“user32 队列/窗口”，漏掉 MessageBox / AGERC / SetCursorPos 等宿主 UI

- **问题**：winmm 的 `cpu.windows = nullptr`，而 `shimPeekMessageA` 在入口直接
  `deliverQueue(*cpu.windows, …)` / `pumpTimers`（`user32_window.cpp:572-573`），
  `shimGetMessageA` / `shimSetTimer` / `PostMessageA` / `SendMessageA` 同样先解引用 `cpu.windows`。
  设计说在“user32 的队列/窗口入口”统一 `requireMainGuestThread`，但 `MessageBoxA`
  （`user32_menu.cpp:232`）、`_ShowDialog@12`（`kernel32_agerc.cpp:310`）、`SetCursorPos`
  （`user32_input.cpp:144`）判断的是 **`cpu.audio->onFeederThread()`**，winmm 线程**不是** feeder ⇒
  会继续走到 `sink->showSystemMessageBox(...)` / 宿主光标，在 winmm 线程上直接调 SDL。
  这不是“不碰就不发生”：movie EOS 链上任何一条防御分支（例如失败弹框）都可能命中。
- **证据**：`user32_window.cpp:565-604`（无 null 检查）、`user32_menu.cpp:232-250`、
  `kernel32_agerc.cpp:310-322`、`user32_input.cpp:144`；`AotHost::ownsCpu` 只覆盖 d3d/ddraw/surface，
  不覆盖 presenter/sink（`aot_host.h:497`）。
- **处置**：**改设计**。把 `guest_thread_is_main` 做成**所有宿主 UI 入口**的统一前置判据，而不是只改
  user32 队列/窗口；至少覆盖 MessageBox/AGERC 对话框/菜单/剪贴板/光标/IME/字体/系统对话框。
  非主线程 ⇒ `running=false` + `stop_kind=Trap` + 点名 API（响亮停），⛔ 不能继续走 SDL。

### P0-7 `design.md:196-198`：`winmm_.stop()` 的 `releaseAll` 前没有取 guest 令牌

- **问题**：设计写“join 之前主线程先 `cs_.releaseAll(cpu_, cpu_.shim.thread_id)`”，
  但 `releaseAll` 会写 guest 可见的 `OwningThread/RecursionCount`（`kernel32_sync.cpp:1369-1384`），
  必须在令牌里做。`AudioEngine::joinFeeder` 的做法是 **“没持令牌先 `acquire()`，releaseAll 后 `release()`，
  再 `YieldGuard` 包 join”**（`audio.cpp:1451-1466`）。设计只写了 join 的 `YieldGuard`，漏了
  releaseAll 的 acquire/release；若 stop 发生在 `run()` 收口（主线程**不持**令牌），
  `releaseAll` 会与 winmm/audio 的 guest 字段写并发，`--assert-guest-token` 也会记违规。
- **证据**：`audio.cpp:1451-1466`；`kernel32_sync.cpp:1369-1384`；`guest_token.h:155-162` 的 YieldGuard
  语义只是“让出/取回”，不是“无令牌时自动取”。
- **处置**：**改设计**。照抄 `joinFeeder` 的三段式：若 `!heldByCurrentThread()` 先 `acquire()`；
  `releaseAll`；`release()`；然后 `YieldGuard` 包 join。把这条写进 §1.6 的停机顺序，并进 #4 的守卫
  （`token` 违规必须为 0）。

---

## P1 — 需要设计补文本 / 补判据，否则“看起来能跑”

### P1-1 `design.md:92-94`：TEB 拷了主 TEB，`TEB+0x2C` 仍指向**同一个** TLS 数组

- **问题**：`tlsArrayEa` 是 `cpu.mem->rd32(cpu.fs_base + 0x2C)`（`kernel32_error_tls.cpp:53-67`）。
  设计把主 TEB 整页拷给 winmm，只改 `ExceptionList/StackBase/StackLimit/Self/UniqueThread`，
  **没有改 `+0x2C`** ⇒ winmm 的 `TlsGetValue/TlsSetValue` 读写主线程的 TLS 槽；`Fls*` 同实现。
  真 Windows 每线程一份 TLS 数组。本作回调链不读 TLS（report §2.3），所以当前**看不见**，
  但这是典型“没读数就静默”的缝。
- **证据**：`kernel32_error_tls.cpp:53-67, 119-150, 170`；`image.h:140`（`tls_array_ea` 是进程页）；
  design §2.5 只写 TEB 的四个字段。
- **处置**：**改设计/进未做**。至少把“每线程 TLS 值数组”列进 §9；若要真做，给 winmm 分配
  64×4 B 的 TLS 数组页并把 `+0x2C` 指过去（`TlsAlloc` 的位图仍是进程级）。
  `GetCurrentThread` 还应返回 winmm 自己的 pseudo handle（现在返回 `thread_handle`）。

### P1-2 `design.md:219-220, 329, 528`：`DispatchStats` 合并自相矛盾，且记错了账

- **问题**：§2.1 说“收口把 winmm 的 `DispatchStats` 合并进摘要”，§7.3 又说“`dispatch:` 不含 winmm 线程”；
  两者必居其一。而且 winmm runner 走的是 `lookupUncounted`（`aot_feeder.cpp:66-68` 的形状），
  它写的是 **`g_stats.lift_dyn_lookups/lift_dyn_misses`**（`aot_dispatch.cpp:341-359`），
  **不是** `lookups/hits/misses`。设计只写合并 `lookups/hits/misses`，按它的形状实现会漏账。
  另外 `g_stats` 是 `thread_local`，`resetDispatchStats()` 只清当前线程（`aot_dispatch.cpp:368-372`），
  没有“取走 winmm 线程 stats”的 API。
- **证据**：`aot_dispatch.cpp:155, 341-365, 368-372`；`aot_feeder.cpp:66-68`；design §2.1/§2.8 #8/§7.3。
- **处置**：**改设计**。明确：winmm 的 `g_stats` 在**winmm 线程上**在每次回调收口取一份，
  由服务累计 `lookups/hits/misses/lift_dyn_lookups/lift_dyn_misses`（并处理 `max_probes` 取 max），
  或明确“不合并、读数只覆盖主线程”并从 §2.8 #8 删掉。无论选哪条，§7.3 与 §2.1 要一致。

### P1-3 `design.md:224-227`：把 `liftDynCalls` 改成 `thread_local` 并不能修窗口 profile，反而更难聚合

- **问题**：设计选“改成 `thread_local` 再按窗口聚合”，但没有聚合实现。`aot_host.cpp:1400/1458`
  在窗口开/关时直接读 **主线程** 的 `::liftDynCalls`；改成 `thread_local` 后 winmm 的计数进它自己的副本，
  窗口读数**仍然不含 winmm**，只是从“原子污染”变成“静默少账”。要按窗口聚合，必须有 per-thread
  计数 + 线程退出/窗口关闭时合并的机制。
- **证据**：`lift_abi.cpp:974-988`；`aot_host.cpp:1400, 1444, 1458-1459`；`lift_abi.h:230-234`。
- **处置**：**改设计**。要么保留全局 atomic 并把它记为“窗口 profile 含 winmm 的已知偏差”
  （更诚实、零机制），要么实现“每线程累加 + 窗口关闭时合并”；不要写“选后者”却没有落点。

### P1-4 `design.md:186-205`：懒启动线程没有“多轮 run”与析构的收口

- **问题**：`AotHost::run` 可以被调用多轮（`aot_run.cpp:468-470` 自己按轮重置 latch），但设计把
  `Runner::prepare` 定为“只允许一次”、`winmm_` 只在第一次 arm 起线程、收口只 `stop()`。第二轮 run 的
  第一次 `timeSetEvent` 会面对一个已 stop 的服务/已 prepare 的上下文；`winmm_seh_`/`winmm_calls_`/
  `winmm_cpu_.insns`/`fires()` 也没有按轮重置的说明。另外 `WinmmTimerService` 若在 `AotHost` 析构时
  仍 joinable（例如 run 提前返回 / 异常路径），`std::thread` 析构会 `std::terminate`。
- **证据**：`aot_run.cpp:468-470`（多轮）；design §1.6 “只允许一次”；没有析构说明。
- **处置**：**改设计**。明确 `WinmmTimerService` 的 per-run `reset()`/`restart()`（或每轮重建），
  在 `run()` 收口和 `~AotHost` 都幂等 `stop()`/join；把 `winmm_seh_.reset()`、`winmm_calls_.reset()`、
  `winmm_cpu_.insns=0`、`fires()=0` 写进清单。

### P1-5 `design.md:268-271, 591-592`：`Pause` 锁环只有“5 s 后 warn”，没有停机上界

- **问题**：设计已经承认 `Pause`（持 `+0x7C`）→ `timeKillEvent` 等待 vs 回调（持 `+0x94`）→ `Notify`
  的锁环未取证。新模型下这个环**可被真锁触发**；一旦触发，`killEvent` 等回调、回调等锁、
  `winmm_.stop()` 的 join 也永远等，`run()` 收口挂死；5 s warn 只留下日志，不给出路。
  这不是“待核”能替代的：需要在设计里定一个可判的行为（例如：等待上界 + `_Exit`/诊断退出，
  或明确“忠实死锁、由外部超时杀掉”，并写进未做/验收）。
- **证据**：design §2.4/§9 #9；`report.md:295-299` 只给风险；`kernel32_sync.cpp` 的 kill 等待是新加的。
- **处置**：**改设计/裁决**。把“忠实地死锁”作为显式裁决并给出外部观察/超时方案，或加上界；
  ⛔ 只留“>5 s warn”会被当成“设计已处理”。

### P1-6 `design.md:86-91`：winmm 自己的 guest thread id 没有发号规则

- **问题**：设计只说 `winmm_cpu_.shim.thread_id = 新的 guest 线程 id`，§2.8 #3 只处理
  `next_pseudo_thread_id`（`CreateThread` 的发号）。winmm 线程不是 guest `CreateThread` 创建的，
  它自己也要一个 id；若用固定值/`next_pseudo_thread_id` 的初值，可能与主线程后续 `CreateThread`
  或音频 feeder 的 id 撞（`kernel32_sync.cpp:1183-1184` 从 0x1008 起 +4）。guard `winmm-guest-context`
  还要求 `GetCurrentThreadId` 不是主 id。
- **证据**：`x86.h:148-151`；`kernel32_sync.cpp:1183-1184`；design §1.2 #3。
- **处置**：**改设计**。让进程级发号器同时给“宿主创建的 guest 线程”（winmm）发号，并
  把 `TEB.UniqueThread`、`shim.thread_id`、`GetCurrentThreadId` 三处写成同一个值。

### P1-7 `design.md:77-85`：新 `X86` 的通用寄存器 / eflags 没有初始化规则

- **问题**：设计列了 `insns/running/stop_why/...` 的清理，但回调入口只设 `esp/eip` 和 5 个栈参数；
  `eax/ebx/ecx/edx/esi/edi/ebp/eflags` 仍是从主 `cpu_` 拷来的值（最后一次 arm 时的现场）。
  `fptc` 自己只读 `[ebp+dwUser]`，所以本作“看不见”；但 report §6.4 #4 明确说真机是
  **winmm 线程自己的寄存器**，而设计 §5 只声称消掉 #1/#2/#3/#6。这是“看起来能跑”的差。
- **证据**：`report.md:407`（#4）；design §1.2 清单；`x86.h:209-211`；`audio.cpp:1556` 也只换 thread id。
- **处置**：**改设计**。每次 `Runner::run` 进入回调前显式设置一份确定的寄存器（至少 8 GPR + eflags，
  以及 `fpu.reset/xmm/mxcsr`），并把“入口寄存器 = 什么”写进 `winmm-guest-context` 的断言。

### P1-8 `design.md:506`：`winmm-guest-context` 的“回调写 boot 内存主线程看不到”不是有效判据

- **问题**：guest 内存是共享的（同一 `GuestMemory`），回调写 boot 内存，主线程**一定看得到**；
  这条“看不到就红”永远为假，无法证明第二上下文。真正能证明第二上下文的是
  `fs_base` / `esp` 落在 winmm 区间 / 宿主线程 id / `GetCurrentThreadId` / `shim.thread_id`；
  设计已经列了这些，应该删掉内存可见性那一条，改成“回调写 boot 内存 **主线程看得到**”
  （共享内存的正向断言），否则这条守卫会假绿。
- **证据**：design §7.2 该行；`GuestMemory` 由 `cpu.mem` 共享（design §1.2 #1）。
- **处置**：**改设计**。

### P1-9 `design.md:506-508`：`winmm-guest-context` / `seh-second-context` 的“pure 夹具”没有现成落点

- **问题**：现有 pure 夹具（`tests/fixture.h`）全部走 `lift::Machine`，而 `Machine` 没有
  `WinmmTimerService` 路径；AOT 的现有测试是**真子进程**（`aot_quit_exit` / `aot_audio_wiring`）。
  要在 pure 夹具里造“第二 guest 上下文”，必须新造 fake Runner + 手装 `X86/GuestMemory/ShimRegistry`，
  或把这两条降为 assets/子进程档。设计把它们写成“pure 夹具”但没有说明用什么 fixture；
  按当前测试结构，实现者很可能做出“只测服务、不测上下文”的假绿。
- **证据**：`tests/fixture.h` / `tests/timer_ext.cpp` 的 `Machine` 用法；`tests/aot_*` 的子进程形状。
- **处置**：**改设计**。明确每条守卫的 fixture（fake Runner 的接口、由谁执行 guest、如何拿到
  `fs_base/esp/thread_id`）；如果必须真 AOT，就按 `aot_*` 的 `LIFT_SKIP(77)` 形状写，不要冒充 pure。

### P1-10 `design.md:496` 与 `:424-429`：REIGN/FELLOW 的“指纹逐位相同”与“允许变化”互相矛盾

- **问题**：§7.1 期望 REIGN/FELLOW 指纹逐位相同，但同一行的 caveat 又说“消息泵搬家可能改
  SDL 事件泵送时刻 ⇒ 若 frames/stop 变了，先按 §4.2 归因”。一个“期望不变、变了也可解释”的判据
  不是判据；回归时无法区分“设计允许的漂移”与“winmm 线程引入的错”。
- **证据**：design §4.2、§7.1；`--present window --present-hidden` 的命令面；`present_sdl.cpp:1467`。
- **处置**：**改设计**。把指纹分成两栏：**必须不变**（`exit` / `stop` 名称 / `table misses` /
  `region`）与**允许记录**（`frames` / `eip` / 事件时序）；变了必须打印对照并归因，不能只写“期望相同”。

### P1-11 `design.md:534-547`：节点拆分违反“每单只收一类失效方式”，父节点也不收 shim 内部语义

- **问题**：
  - 子单 #4 标题收了 **4 类**：每线程 TEB/Seh/GuestCallStack、主线程专属对象硬闸、伪线程 id、
    I6 误报；#1 也混了“第二上下文 / CS 真阻塞 / `TIME_KILL_SYNCHRONOUS`”三类。
  - 父节点 `REQ-01M7JHSEKXW8KAKB6K2RS645M7` 的“不收”明写 **“shim 内部语义（→ 对应 shim 组）”**
    （`data/requirements/01M7JHSEKXW8KAKB6K2RS645M7.md:20-23`）；#1（winmm 服务）与 #3（user32 消息泵）
    都属于 shim 组，不属“lift 层语义与覆盖”。#2（边界拆除）/#4（SEH/并发）勉强能挂。
- **证据**：父单正文；design §8 表；`data/requirements/README.md` 的每单单一失效方式口径。
- **处置**：**改设计**。按失效方式拆：①定时器服务语义 ②第二 guest 上下文/并发串线 ③边界形状
  ④消息泵/stop；父节点要么改口径（承认收 shim 执行模型），要么挂到并发契约单
  `REQ-01M6X64J338E6YDQXJB9RKAFSG` / 新开“线程模型”容器。不要把 4 类塞进 #4。

### P1-12 `design.md:578-587`：文档同步清单漏了 README §2.5 / external-docs #8 / audio-implementation

- **问题**：新模型把“guest 单线程、只有音频例外”改为“第二个 guest 执行流”，受影响的不止列出的
  7 份：`apps/emulator-lift/README.md` §2.5、`docs/03-emulator/external-docs.md` 偏离 #8
  （“游戏 VM 必须确定性地单线程；只有音频…”）、`apps/emulator-lift/docs/audio-implementation.md:278-281`
  （“不是通用并行；若把更多 guest 代码放线程，才需要完整 TSO”）都必须改，否则文档与实现互相矛盾。
- **证据**：`docs/03-emulator/external-docs.md:59`；`audio-implementation.md:278-281`；
  design §9 文档清单。
- **处置**：**改设计**（补清单；把“TSO 未建模”与“TLS 未建模”一并写进去）。

### P1-13 `design.md:300-302` 与 `:594-595`：`ownsCpu=false` 会拒掉 host→guest 重入，和“GuestCallStack 已备”矛盾

- **问题**：§2.6 说 presenter/GPU/字体一律 `ownsCpu=false` ⇒ 走拒批；§9 #11 又说“若回调里发生
  host→guest 重入（Notify 让图回调 renderer 的 guest 虚函数），第二上下文的 `GuestCallStack` 必须能承接
  （本设计已备）”。但 `ownsCpu` 在 `AotHost` 是 `&cpu == &cpu_`（`aot_host.h:497`），
  `d3d9.cpp:118` / `ddraw_surface.cpp:110` / `d3dx9_sprite.cpp:199` 等会**直接拒批**；
  重入路径若碰这些 shim，得到的是一次停/拒，不是“承接下来”。两条只能留一条。
- **证据**：`aot_host.h:497`；`d3d9.cpp:118-119`；`ddraw_surface.cpp:110-112`；`d3dx9_sprite.cpp:199-200`。
- **处置**：**改设计/裁决**。要么明确“回调链不允许 host→guest 重入到 D3D/GPU/字体；碰到就响亮停”，
  删掉 §9 #11 的“已备”；要么给 winmm 上下文一条受控的 `ownsCpu` 例外（风险很大，需另立单）。

---

## P2 — 应修但影响面小 / 文本一致性

### P2-1 `design.md:341` 与 `aot_run.cpp:872/236`：删了 ②，但主循环快路径仍按名识别 `kTimerCallbackReturnEa`

- **问题**：设计只删 `pumpSyntheticEas` 的 ② 分支与主循环 ⑤，但 ② 的内联首判
  `(cpu_.eip == GuestCallStack::kContinuationEa || cpu_.eip == kTimerCallbackReturnEa || seh_.busy())`
  仍在 `aot_run.cpp:872`；`pumpSeh` 的 `else if (cpu_.shim.timer_firing)` 仍在 `:236-239`。
  语义上最终仍会落到“EA 不在派发表”的响亮停（设计 §3.3 的结论成立），但这两处是死代码 + 误导，
  且 `aot-boundary-shape` 若只查标识符不会发现“名存实亡”。
- **证据**：`aot_run.cpp:872, 236-239`；design §3.1/§3.3。
- **处置**：**改设计**（删除这两处；或明确保留为“兼容旧 Machine 夹具”的理由）。

### P2-2 `design.md:317-331`：`§2.8` 实际 10 条，被题面当成 11 条

- **问题**：表里只有 #1–#10（行 319-330），没有第 11 条；若父级按“11 条修正”审，会漏掉一条
  没被点名。结合上面的 P0-5/P1-1/P1-2，真正缺的至少 3 类（进程级标量、TLS、原子/TSO）。
- **证据**：`design.md:319-330`。
- **处置**：**只报告/改设计**：把表改成 11+ 条，或把题面的“11”改成实际数并在正文说明。

### P2-3 `design.md:159-160`：周期 timer 在 Running 中被 kill 的语义没写

- **问题**：服务支持 periodic（`TimerFire.period_ms`），但 `killEvent` 只写了“删 pending；若 Running
  且 kill_synchronous 等待”；没有写“Running 的周期 timer 被 kill 后不得再续约”。本作只有 one-shot，
  但 `winmm-timer-service` 的守卫要测 periodic（设计 §7.2 明确写 `<2` 与 kill 后不触发）。
- **证据**：design §1.3/§1.4；`report.md:91-94`（本作 one-shot）；守卫行。
- **处置**：**改设计**（补状态机：Running+Cancelled ⇒ 回调返回后不续约；kill 等待后返回 0）。

### P2-4 `design.md:194-198`：`winmm_.stop()` 插在 `r.ea/r.insns/r.frames` 之后，最终现场可能晚于读数

- **问题**：设计说收口先 `winmm_.stop()`，但 `r.ea/r.insns/r.frames` 在 `aot_run.cpp:1248-1250` 已经读；
  若 winmm 回调仍在飞，`stop()` 之后 guest 状态可能再变，而 `r`/摘要已经定型。当前回调链不渲染、
  不改 `cpu_`，影响小；但“先停再读数”是更稳的口径。
- **证据**：`aot_run.cpp:1248-1250` 与 1274 的位置；design §1.6。
- **处置**：**改设计**（把 `winmm_.stop()` 放在 `clearGuestFaultSite()` 之后、`r.ea` 之前；
  或明确“读数只取主线程，不被 winmm 影响”）。

### P2-5 `design.md` 未提 `--trace-shims` / `shimLog` 的跨线程交错

- **问题**：`shimLog` 的 trace 是多次 `fprintf` 到同一个 `FILE*`；winmm 回调里的 shim 会与主线程
  交错，`--trace-shims` 的逐字节输出不再可复现。`thread-model-feasibility.md:339` 已经给出
  “真线程下拒绝 `--trace-shims`”的结论；设计 §9 没有这条。
- **证据**：`thread-model-feasibility.md:339`；`shims.cpp` 的 trace 输出。
- **处置**：**进未做/改设计**（真线程档拒绝 `--trace-shims`，或加每行锁 + 记录线程 id）。

### P2-6 `design.md:686-691`（`aot_host.cpp` 摘要）没有合并 winmm 的 SEH 计数

- **问题**：`synthetic :` 的 `raise/handler/unhandled` 只读主 `seh_`（`aot_host.cpp:686-691`）。
  winmm 的 `winmm_seh_` 若发生 raise/handler，摘要看不到。设计只合并 `DispatchStats`。
- **证据**：`aot_host.cpp:686-691`；design §2.8 #8。
- **处置**：**改设计**（收口把 `winmm_seh_` 的计数并入，或明确“SEH 计数只覆盖主线程”）。

### P2-7 `design.md:510`：`aot-boundary-shape` 的标识符扫描需要排除注释 / 字符串

- **问题**：守卫按标识符禁止 `fireDueTimer` / `pumpHostEvents` 等；`aot_run.cpp` 的历史注释里
  仍有这些名字（例如 `:168` 的“没有主线程泵”、`:1122` 的注释）。若扫描不排除注释，会假红；
  若排除注释，又要保证 `pumpSeh` 的 ①/③ 合法名不在禁用表里。
- **证据**：`aot_run.cpp:168, 1122` 等注释；design §7.2。
- **处置**：**改设计**（扫描规则写清：去注释/字符串、只查代码 token；并列出允许的 ①/③ 名）。

---

## 我认为设计做对的 3 件事

1. **用真正的第二 `X86` + 独立 TEB/Seh/GuestCallStack，而不是在主栈上继续“插帧”。**
   这是唯一能同时消掉 report §6.4 #2（CS 同线程重入）和 #3（共用主栈）的形状；`fs:0` 的
   每线程 TEB 也与 BUG `REQ-01M77MC1374HXC2JR7E0ZYSHQJ` 的既有修法一致。
2. **`TIME_KILL_SYNCHRONOUS` 按“保留 Running 记录 + 等回调结束 + 等待前 `YieldGuard`”建模。**
   这正好补上旧实现“先 erase 再触发、kill 无效果”的两个语义洞，且 kill 自己时不再等待，
   与 `timeKillEvent` 的真实契约一致（0x4D4320 的“kill 完立刻清 [+0xC0]”才有意义）。
3. **边界判据（guest 引起的控制转移 vs 宿主独立事件）干净，且保留了 ①/③、删除了 ②/⑤。**
   `kTimerCallbackReturnEa` 在迁移后主线程不再识别、落到“EA 不在派发表”的响亮停，是正确的
   fail-loud 选择；`§9` 把分辨率、单服务线程、暂停在飞、锁环、LTO、plugin 等逐条列为未做，
   方向诚实（虽然还漏了 TSO/TLS/原子三块）。

---

## 我复核过的代码点 / EA

**EA（`pnpm tools disasm-at at --ea …`，逐条看到指令原文）**

- `0x4CFB61 call timeSetEvent`、`0x4CFB20` 包装器、`0x4CFB46 or [ebp+fuEvent],100h`
- `0x4D5EC7 call sub_4CFB20`、`0x4D5ECC add esp,14h`、`0x4D5ECF mov [esi+0C0h],eax`、
  `0x4D5ED5 test eax,eax / jz 0x4D5EB0`
- `0x4D5EAB cmp eax,32h / jge 0x4D5EBC`（Delay<50 直接投递）
- `0x4D5E40 fptc`（`retn 14h` 的 5 参 stdcall）、`0x4D4200`（`__thiscall`）、`0x4D5E50`、`0x4D4270`
- `0x4D4231 call EnterCriticalSection`、`0x4D423C cmp [esi+0C0h],eax`、`0x4D4244 mov [esi+0C0h],eax`
- `0x4D5EE4 call sub_4D4320`（ResetEndOfStream：先 kill，再进 +0x94 清字段）
- `disasm-fn callers sub_4CFB20` = 1（`sub_4D5E50`）；`callers sub_4D4320` = 2（`sub_4D5860` / `sub_4D5EE0`）

**代码点**

- 边界：`aot_run.cpp:158-207`（pumpSyntheticEas ①/②/③）、`:209-277`（pumpSeh）、`:279-344`
  （fireDueTimer）、`:828-857`（presenter pump）、`:960-980`（主循环 ⑤）、`:872`（快路径首判）、
  `:1135-1158`（EA 不在表里）、`:1248-1274`（收口读数与 audio end）
- 派发/ABI：`aot_dispatch.cpp:122-178, 276-366, 368-372`；`lift_abi.cpp:125-134, 200-227, 967-988`；
  `host_depth.h:66-90`
- 消息：`user32_window.cpp:565-604, 713-743, 788-794`；`host_window.cpp:192-213, 268-293`；
  `aot_main.cpp:1482-1551`；`present_sdl.cpp:375-387, 1452-1469, 1687-1692`；
  `d3d9.cpp:1081`、`ddraw_surface.cpp:828`
- 同步/线程：`kernel32_sync.cpp:1163-1211, 1318-1414`；`guest_token.cpp:134-295`；
  `audio.cpp:1444-1475, 1482-1618`；`clock.h:27-60`；`guest_call.h:34-82`；`seh.h:102-194`；
  `kernel32_bootstrap.cpp:1034/1052`
- 内存/状态：`x86.h:104-188, 204-325, 399-405`；`memory.cpp:1198, 1315`；`fault_state.cpp:17`；
  `host_services.h:56-72`；`image.h:94-169`；`region_layout.cpp:58-76, 146-170`
- 其他：`kernel32_error_tls.cpp:53-67, 119-180`；`exec_integer.cpp:414-427`；`kernel32_mem.cpp:513-540`；
  `kernel32_time.cpp:258-316`；`tests/timer_ext.cpp`（Machine 旧路径）；`tests/kernel32_time.cpp`
  （无 `timeSetEvent`）
- 文档：`SCOPE.md:25, 67-69`；`docs/03-emulator/contracts-win32.md:157`；
  `thread-model-feasibility.md:29, 184-281, 339`；`audio-implementation.md:278-281`；
  `external-docs.md:59`；父单 `data/requirements/01M7JHSEKXW8KAKB6K2RS645M7.md:20-23`
