# 设计：拆掉 AOT block boundary 上的 winmm 定时器 / 宿主事件语义（只设计，不实现）

- 范围：`apps/emulator-lift` 的 **AOT 臂**（`AotHost::run` + `src/aot/aot_run.cpp` 的块边界泵）。
- 输入事实：`docs/03-emulator/winmm/report.md`（493 行真机取证）+ 本设计自己复核的代码/`.lst`。
- 本文件**不改任何产品 / 文档 / 需求文件**；不 commit。仓 `HEAD = 667d33f`（干净树）。
- 证据标签：**【已核】** = 本次读了代码或 `.lst`；**【父级抽检】** = 父级已核、本次只做二次抽检（下文标出抽检点）；
  **【平台文档】** = 微软文档（不是本 PE 的证据）；**【待核】** = 明确没核，⛔ 不许当结论用。
- 锚：EA 或 `文件:符号`。`.c` 不出现（派生视图）。

---

## 0. 摘要与推荐

**推荐方案 = (a) 完整第二 guest 上下文（专用 winmm 线程）**，分件如下：

1. **定时器表搬出 guest 状态**：新的宿主对象 `WinmmTimerService`（`runtime/winmm_timers.*`）拥有
   定时器表 / 线程 / 条件变量 / `TIME_KILL_SYNCHRONOUS` 等待；它**不再**放在 `X86::shim.timers`。
2. **第二 `X86`**：`AotHost` 为 winmm 线程建一份私有 `X86`（自己的 guest 栈 + TEB + `thread_id` +
   `Seh` + `GuestCallStack`），`TimeProc` **在这份上下文里、在这条宿主线程上**执行。
   —— 形状照 `AudioEngine::setupFeederContext`（`audio.cpp:1482`）/ `feederEvent`（`audio.cpp:1665`），
   但**不借**音频的线程（音频线程是引擎的）。
3. **block boundary 只留 dispatch**：删 `fireDueTimer`、删 `pumpSyntheticEas` ②（定时器返回点）、
   删主循环的定时器检查与 `presenter_.pumpHostEvents()`；**保留** ①（GuestCallStack 续延）与
   ③（SEH 派发）—— 这两条是**guest 引起的控制转移**（dispatch），不是宿主事件（判据见 §3.2）。
4. **宿主事件泵搬进消息泵**：`PeekMessageA` / `GetMessageA` 里泵（`DispatchMessageA` 只派发），
   外加 Present 路径（`SdlWindow::submitFrame` 本来每帧 `pumpHostEvents(0)`，`present_sdl.cpp:1467`）。
   `stopRequested` 的观察点随之搬到 **Present shim 之后**与 **消息泵**。
5. **`TIME_KILL_SYNCHRONOUS` 按真锁语义建模**：kill 等待在飞回调结束；**等待前必须让出 guest 令牌**
   （`GuestToken::YieldGuard`，理由同 `CriticalSectionTable::enter` 的 `kernel32_sync.cpp:1348`），
   否则「主线程持令牌等回调、回调等令牌」= 死锁。
6. **CS 跨线程真阻塞**：`CriticalSectionTable`（`runtime/critical_sections.h`）已经是「guest 字段账本 +
   宿主 `recursive_mutex`」；本轮只要求**两条 guest 执行流的 thread_id 不同**（winmm 用新 id），
   于是 `EnterCriticalSection` 真的会挡（今天同线程重入，见 report §6.4 #2）。

**硬前置（不在本设计内做，但必须先落文本）**：`SCOPE.md:25`（「guest 单线程 + 伪线程…音频是唯一例外」）
与 `SCOPE.md:67-69`（「不做：线程体执行 / 定时器队列的线程语义」）与本裁决冲突 ⇒ 需要一条 SCOPE 修订
（用户口径已给：承认 guest 层第二线程与并发）。`docs/03-emulator/contracts-win32.md:157` 把
`timeSetEvent` 的回调语义排除在 L1 合同外，也要一起改口径。

---

## 1. winmm 线程模型

### 1.1 组件与所有权【已核：现状锚点】

| 组件 | 落点 | 拥有 | 说明 |
|---|---|---|---|
| `WinmmTimerService` | 新 `runtime/winmm_timers.{h,cpp}` | `AotHost`（成员） | 表 + 条件变量 + 宿主线程 + kill 同步；**不含 guest 语义** |
| winmm `X86` / 栈 / TEB / `Seh` / `GuestCallStack` | `AotHost`（新成员） | `AotHost` | `TimeProc` 的执行上下文 |
| `X86::winmm`（新指针） | `runtime/x86.h` 的 `X86` | 非拥有 | shim 找服务；`nullptr` ⇒ 走 Machine 的旧协作式（仅夹具） |
| `X86::seh`（新指针） | 同上 | 非拥有 | **每 guest 线程一份 `Seh`**；见 §2.5 |
| `X86::guest_thread_is_main`（新 bool） | 同上 | — | 主线程专属对象（`WindowManager` / presenter / GPU / 字体）的硬闸 |

**事实依据（现状，已核）**：
- 定时器今天住在 guest 状态里：`runtime/x86.h:116` `GuestTimer`、`:181` `ShimState::timers`、
  `:183` `timer_firing`、`:114` `kTimerCallbackReturnEa`。
- 触发点是块边界：`aot/aot_run.cpp:279` `AotHost::fireDueTimer`；主循环条件在 `:960`；
  节流变量在 `:593-595`（`next_timer_check` / `timer_due_hint` / `timer_now_hint`）、`:600` `earliestTimerDue`。
- 回调返回点的现场保存 / 恢复在 `aot/aot_run.cpp:180-201`（`pumpSyntheticEas` ②）；
  `TimerSavedRegs` 在 `runtime/x86.h:133`。
- shim 是「协作式」：`shims/kernel32_time.cpp:259` `shimTimeSetEvent` 往 `cpu.shim.timers` push、
  `:303` `shimTimeKillEvent` 从 vector erase；文件头 `:29-33` 自己写明差别。
- 音频已经给出了「第二 guest 上下文」的**可执行范例**：`runtime/audio.cpp:1521` `audio_cpu_ = *cpu_`、
  `:1553` `calls=&audio_calls_`、`:1556` `thread_id`、`:1585-1612` 独立 TEB（`fs_base = feeder_teb`）、
  `:1490-1508` 独立 1 MiB 栈；线程体 `:1646` `feederThreadMain`；停机 `:1444` `joinFeeder`（含
  `cs_table->releaseAll` 与 `GuestToken::YieldGuard`）。
- 派发表**已经**是线程安全的：`aot/aot_dispatch.cpp:132` `std::once_flag` + `:155` `thread_local DispatchStats`
  + `:177` `thread_local` memo；`lift_dyn` 的全局只有 `lift_abi.cpp:967` `liftDynLookup`（运行期只写一次）
  与 `:974` `liftDynCountOn`（atomic）。

### 1.2 第二 guest 上下文怎么造【设计】

照 `AudioEngine::setupFeederContext` 的**逐项清单**（`audio.cpp:1482-1617`），差异只在「谁触发」与「不碰音频」：

1. **复制共享面**：`winmm_cpu_ = *cpu_`（同一 `mem / heap / handles / clock / shims / vfs / com / cs_table / host`）。
   ★ 这些指针**必须共享**：guest 指针跨线程（`report §4.1` 也证明回调只用 `dwUser` 的对象指针）。
2. **清掉线程私有的、但会被 copy 带过来的状态**（音频在同一函数里逐条做了，缺一条就是静默串线）：
   `shim.callback = {}`、`shim.timers.clear()`、`shim.timer_firing=false`、`shim.last_error=0`、
   `shim.frame_dump.clear()`、`shim.max_frames=0`、`insns=0`、`running=true`、`stop_why=nullptr`、
   `stop_kind=None`、`fpu.reset()`、`memset(xmm)`、`mxcsr=0x1F80`。
   ★★ **`host_call_depth = {}`**：I6 探针（`runtime/lift_abi.cpp:200` `lift_tick`）用
   `cpu.host_call_depth.base/limit_addr` 做「宿主栈深度」判定；这份字段是**主线程的宿主栈水位**，
   复制给 winmm 线程后，`base - winmm 的宿主帧` 会变成巨大值 ⇒ **误报越限 ⇒ `_Exit(70)`**。
   音频是靠在 `aot_run.cpp:396-401` 的「先清、begin 之后再装」时序避开这件事的；winmm 是**运行中懒启动**，
   必须自己显式清零（否则这是一个**只在真正 arm 定时器时**才出现的假故障）。
3. **换 thread 身份**：`winmm_cpu_.shim.thread_id = 新的 guest 线程 id`。
   ⚠ **现状的坑【已核】**：`ShimState::next_pseudo_thread_id`（`x86.h:151`）是**每份 `X86` 一份**的计数器；
   `CreateThread` 的 id 从它发号（`kernel32_sync.cpp:1183`）。音频副本与 winmm 副本各有一份 ⇒ 两个伪线程
   可能拿到**同一个 guest 可见 id**。修法：把发号器搬到进程级（`HostServices` 或 `HandleTable` 的进程状态），
   或者只允许在主线程发号（`CreateThread` 是 shim，天然在令牌里；从 `cpu_` 现读再写回主 `cpu_` 也行，
   但三份上下文就必须约定「唯一发号处 = `AotHost::cpu_`」）。**这是一条必须显式修的静默缝。**
4. **换栈 / 换 TEB**：`fs_base = winmm_teb`；TEB 先整页从主 TEB 拷、然后改
   `ExceptionList=0xFFFFFFFF`、`StackBase/StackLimit`、`Self`、`UniqueThread`（逐字照
   `audio.cpp:1601-1611`）。`esp` 每次回调从 `winmm_stack_top` 重新起（见 §1.5）。
5. **换回调栈 / SEH 状态机**：`winmm_cpu_.calls = &winmm_calls_`（新 `GuestCallStack`）、
   `winmm_cpu_.seh = &winmm_seh_`（新 `Seh`）。⚠ 今天 `RaiseException` / `RtlUnwind` 走
   `host->seh()`（`shims/kernel32_bootstrap.cpp:1034` / `:1052`），也就是**主线程那台状态机**；
   第二上下文不改这条缝就是 §2.5 的串线。
6. **主线程专属对象**：`winmm_cpu_.windows = nullptr`（`WindowManager` 按 `host_window.h:106-140` 是
   主线程独占）+ `guest_thread_is_main=false`，并在 user32 / 窗口 shim 入口加硬闸（§2.6）。
   `presenter` / `gpuRaster` / `fonts` 同理：`HostServices::ownsCpu`（`runtime/host_services.h` 末）已经
   是现成的「这份 `X86` 是不是本宿主的主 cpu」判据，第二上下文一律 `false` ⇒ 走拒批。

**GuestLayout 需要两个新字段【设计，地址待 region-layout 绿为准】**：`winmm_teb`（一页）与
`winmm_stack_top/size`（1 MiB）。可用区间：`0x7FFD7000` 一页（`0x7FFD6000` = feeder TEB）与
`[0x006F0000, 0x007F0000)`（主镜像保守末 `0x0066F000` 与 heap base `0x00800000` 之间；具体值以
`tests/region_layout.cpp` 的 ①/②/④ 不变量绿为准）。**必须同改**：`tests/region_layout.cpp`
（`regionsOf()` 加两条、feeder 间隔判据之外再加 winmm 栈与主栈/feeder 栈的间隔）+
`AotHost::loadAgercModule` 的冲突表 `addRange(...)`（`aot_host.cpp` 那一段要把新栈/TEB 算进"已用区间"，
否则 AGERC 可能换基址到 winmm 栈上）。

### 1.3 定时器表归谁、长什么样【设计】

`WinmmTimerService`（不依赖 `X86`/guest）：

```
struct TimerFire { uint32_t id, proc, user, resolution, period_ms; bool oneshot; };
class WinmmTimerService {
  bool configure(Runner* r, Clock* c, std::string* err);  // 装配期：不给布局就拒绝启动
  // Runner 由 AotHost 实现：
  //   prepare(err) —— 在**调用方线程**（持令牌）做上下文装配 / 栈+TEB 提交（只允许一次）
  //   run(fire, err) —— 在**服务线程**上跑一次 guest TimeProc
  uint32_t setEvent(delay_ms, resolution, proc, user, event); // 失败 ⇒ 0（文档）
  uint32_t killEvent(id);                                  // 0 / 11 / 12
  bool startIfNeeded(std::string* err);                    // 首次 arm 时起线程（见 §1.6）
  void stop();                                             // 取消所有 + 等在飞 + join
  uint64_t fires() const; bool failed(std::string* why) const;
};
```

- 表项：`id / due_100ns（Clock 域）/ period / proc / user / resolution / oneshot / kill_synchronous /
  state ∈ {Pending,Running}`。
- **写者只有两类**：服务线程（到期 / 续约 / 删除）与 `setEvent/killEvent`（调用方线程）；所有写都在服务 `mutex_` 里，
  且**调用 runner 时绝不持这把锁**（否则回调里再 setEvent/kill 就自锁）。
- `due` 用 `Clock::now100ns()`（墙钟，与 `timeGetTime` 同一份；`runtime/clock.h`）。**不**新建时间源。
- 计时粒度：`uResolution` 只记录、不建模（report §6.4 #7 已把这条列为已知偏差）；
  `timeBeginPeriod/timeEndPeriod` 维持「恒返回 0、什么也不改」（`kernel32_time.cpp:235/241`）。
- **一个服务线程一次只跑一个回调**（回调是同步调用）。本作同一时刻只有一个 winmm 定时器
  （report §1.4：one-shot、懒续约），所以这不影响本作；但要写进「未做」（真 winmm 多个 timer 可能并发，
  【平台文档】/【待核】）。

### 1.4 shim 如何跨线程登记 / 删除【设计】

`shims/kernel32_time.cpp` 的三处改法：

- `shimTimeSetEvent`：参数校验**逐字保留**（`proc==0 || delay==0 ⇒ 0`；未知位 ⇒ 0；
  `TIME_CALLBACK_EVENT_SET/PULSE` 不支持 ⇒ 0，`:279-287`）。之后：
  - `cpu.winmm == nullptr` ⇒ 旧 vector 路径（**只给 Machine 夹具**，见 §3.4）；
  - 否则 `cpu.winmm->setEvent(...)`。首次调用会 `startIfNeeded()`（在**调用方线程**上做上下文装配与栈/TEB 提交，
    这样内存账本的写发生在持令牌的 shim 里；线程本身随后启动）。
- `shimTimeKillEvent`：
  - 删 pending；若该 id 正在 `Running` 且它 arm 时带 `TIME_KILL_SYNCHRONOUS(0x100)` ⇒ **等待回调结束**
    （条件变量）。**等待前必须 `GuestToken::YieldGuard`**：`ShimRegistry::invokePrepared` 在整个 `fn`
    期间持令牌（`runtime/shims.cpp:659` `GuestToken::Guard shim_token`），持令牌等回调 = 回调若在 shim 里等令牌
    ⇒ 死锁。这与 `CriticalSectionTable::enter` 的既有做法一致（`kernel32_sync.cpp:1344-1349`）。
  - 若调用方**就是** winmm 线程（回调内 kill 自己 / 别的 timer）⇒ 不等待（trivially not running）。
  - 未知 id ⇒ 11（保留）；服务已停机 / 失败 ⇒ 12 + 一行 warn（**文档化偏差**：真机会一直等）。
- **one-shot 的 id 生命周期**：到期时先把它标 `Running`（**保留记录**，供同步 kill 找到），回调返回后
  **删除**记录。这样「回调已清 `[+0xC0]`、主线程再 kill」不会误命中；「kill 在飞」能真正等到。
  与旧实现（先 erase 再触发，`aot_run.cpp:296`）的差别正是 `TIME_KILL_SYNCHRONOUS` 需要的那一格。

### 1.5 TimeProc 在哪跑、怎么铺帧【设计】

- 服务线程拿到一个到期项 ⇒ 调 `Runner::run(fire, err)`，后者在 **winmm `X86`** 上执行：
  - `esp = winmm_stack_top - 8`（16 字节对齐留余量）；
  - `[esp] = kTimerCallbackReturnEa`（0x7FFEF004，沿用常量名；它现在**只有 winmm 线程认**），
    `[esp+4..+20] = {id, 0(uMsg), user, 0(dw1), 0(dw2)}`（`TimeProc` 5 参 stdcall，文档口径）；
  - `eip = proc`；进入「跑 guest 直到 `eip == return_ea`」的循环（形状照 `aot/aot_feeder.cpp:19`
    `runAotFeederGuest`，但它要**多认两个合成 EA**：`kContinuationEa` → `winmm_calls_.resume`、
    `kSehDispatchEa`/`kSehHandlerReturnEa` → `winmm_seh_.step`）；
  - 返回后校验 `esp`：`ret 20` 应弹回 `winmm_stack_top`；不齐 ⇒ **响亮失败**（`stop_why` 点名）而不是继续。
- 回调里 `EnterCriticalSection`（真机 0x4D4231）⇒ 走 `shimEnterCriticalSection` ⇒
  `CriticalSectionTable::enter(cpu, ea, winmm_thread_id, blocking=true)` ⇒ 主线程持锁时**真阻塞**；
  阻塞前 `YieldGuard` 让出令牌（已有，`kernel32_sync.cpp:1348`）。
- 回调里再 `timeSetEvent`（0x4D5EBC 的防御分支）⇒ 同一个服务、同一个线程、可重入（服务锁不得在调用
  runner 时持有）。
- 回调里 `timeKillEvent` 自己 ⇒ §1.4 的「调用方是 winmm 线程 ⇒ 不等」。
- guest fault（访问未提交页等）⇒ `guestFault` 是进程级 `_Exit(3)`（`runtime/memory.h:65`），
  现场靠 `thread_local` 的 `GuestFaultSite`（`runtime/fault_state.cpp:17`）⇒ 装配时在这条线程
  `setGuestFaultSite(...)`（照 `aot_feeder.cpp:32-38`），⛔ 不共享主线程的现场。
- **寄存器**：`TimeProc` 跑在自己的 `X86` 里，`%st = liftRegsView(winmm_cpu_)`；
  主线程寄存器**结构上**不可能被改（不再有「保存/恢复被打断寄存器」那一层）。

### 1.6 生命周期与停机【设计】

- **顺序**（`AotHost::run`）：`guestToken().arm()` → `ensureDispatchTable()`（`aot_run.cpp:376`）
  → `audio_.begin()` → 主循环；winmm 的上下文/线程在**第一次 arm** 时才建（见下）⇒ 与音频的
  `begin()` 无先后冲突，但**收口顺序固定**为 `winmm_.stop()` → `audio_.end()` → `disarm()`。
- **懒启动**：第一次 `timeSetEvent` 才装配上下文 + 起线程。理由：REIGN / FELLOW / 大多数夹具**一次也不 arm**
  （report §6.1 的读数「`synthetic: 定时器回调=0`」），不值得为它们付 1 MiB guest 栈 + 一条线程；
  代价是「首次 arm 时在 shim 里提交内存」（音频 `setupFeederContext` 已经是同一形状的先例）。
  失败（布局缺 / 提交失败 / `std::thread` 构造失败）⇒ `setEvent` 返回 0（文档行为，**不是** hang：
  0x4D5ED5 `test eax,eax; jz 0x4D5EB0` ⇒ 立即 `NotifyEndOfStream`）+ 一行 warn + 记录 `start_refused`。
- **停机**（`AotHost::run` 收口处，**先于** `audio_.end()` 与 `guestToken().disarm()`）：
  1. `winmm_.stop()`：置停、删 pending、notify、**等在飞回调返回**（回调是 O(1) 短活，report §2.3），join；
  2. join 之前主线程先 `cs_.releaseAll(cpu_, cpu_.shim.thread_id)`（照 `joinFeeder` 的
     `audio.cpp:1444-1456`）：回调可能正被主线程持的 guest CS 挡在 `Enter` 上 ⇒ 不放锁就 join = 死锁；
  3. join 用 `GuestToken::YieldGuard` 包住（主线程若持令牌等 join ⇒ 回调拿不到令牌跑不完）。
- **多线程停止 / 故障传播**：
  - `winmm_.failed()`（线程异常死亡 / 回调报错）在块边界像 `audio_.feederFailed()`（`aot_run.cpp:986`）
    一样**只读一次**，命中 ⇒ 停，并归到 **`Unimplemented` + detail 点名 winmm**（与音频同档），
    让「继续跑但定时器永远不响」不可能静默发生（⛔ 不归 `Stopped`：它不是正常结局）。
  - `start_refused` **不**停 run（只是 EOS 略早，函数仍能完成）；在收口 detail 里如实打
    `winmm: unavailable（…）`（一次性读数，⛔ 默认档不加行——除非真失败，那时它同时有一条 warn）。
  - 不新增「宿主簿记线程」冒充 winmm 线程（用户裁决 5）：线程存在与否由 `winmm_.started()` 直说。

---

## 2. 并发与安全

### 2.1 AOT 派发表 / `lookup` / `lift_dyn` / `lift_cc` / 计数器

- **派发表**：`g_slots` 只由 `std::call_once` 写一次（`aot_dispatch.cpp:132-150`），之后只读；
  第二线程的查找是安全的。`AotHost::run` 已经在起任何线程之前 `ensureDispatchTable()`（`aot_run.cpp:376`）。
- **`lookup` / `lookupUncounted` 的统计与 memo 是 `thread_local`**（`aot_dispatch.cpp:155/177/178`）⇒
  winmm 线程的 `lookups/hits/misses` **不会**进主线程的 `table :` 行。⚠ 这会让
  `table misses` 这个语义指纹**看少**（只因回调里的 EA 查找搬到另一条线程）：
  本作回调链上的 EA 都在派发表里 ⇒ `misses` 恒 0，**不变**；但 `lookups/hits` 会下降。
  ⇒ 设计上要求：**收口把 winmm 线程的 `DispatchStats` 合并进摘要**（服务侧累计
  `lookups/hits/misses`，detail 档打 `winmm : dispatch lookups=…`），⛔ 不许静默丢账。
- **`liftDynLookup`**（`lift_abi.cpp:967`）是普通全局函数指针，`run()` 开头装（`aot_run.cpp:354`），
  运行中**不再改** ⇒ 只要「装完再起线程」就安全。加一条顺序断言（懒启动点检查 `liftDynLookup != nullptr`，
  否则响亮失败）。
- **`liftDynCountOn` / `liftDynCalls`** 是全局 atomic（`lift_abi.cpp:974-975`）⇒ 无竞争；
  但窗口 profile 开时会把 winmm 的 `lift_dyn` 次数也记进去（`liftDynCalls` 是全局）。
  这是**读数污染**，不是语义：写进「已知偏差」，或把它改成 `thread_local` 再按窗口聚合。
  本设计选**后者**（改动小、口径更干净），并把它列进 §2.8 的必修清单。
- **`lift_tick` / `lift_note_write`** 只碰传入的 `cpu`（`lift_abi.cpp:200/125`）⇒ 第二上下文天然隔离。
  `lift_note_write` 的 SMC 失效在 AOT 本来就是 `cache == nullptr` ⇒ no-op（`aot_run.cpp` 的已知偏差），
  不因多线程变好或变坏。
- **`lift_cc_*` / `lift_one`**：`lift_one` 的解码缓存是 `thread_local`（`lift_abi.cpp:30`）⇒ 安全。

### 2.2 `%st`（`cpu_.r`）与第二 `X86`

- A′ 之后 `%st = liftRegsView(cpu)` = `&cpu.r[0]`（`lift_abi.h` 的 `liftRegsView`）⇒ **每份 `X86` 有自己的 `%st`**；
  生成代码只通过参数拿到它，没有任何全局寄存器。所以「第二 `X86`」不需要任何 ABI 改动。
- 唯一要守的是：winmm 线程**永远**把 `winmm_cpu_` 的指针当 `cpu` / `%st` 传（`lift_shim_id(id, ea, &st, &cpu)`），
  ⛔ 不许混用主 `cpu_`（混用 = 回调写主线程寄存器/栈，且 `regsAliasCpu` 的自拷贝判据会失效）。
  守卫：`winmm-guest-context` 断言 `GetCurrentThreadId` / `fs_base` / `esp` 落在 winmm 栈区间。

### 2.3 guest 堆 / 全局 / `Memory`

- **容器**（`GuestHeap` / `HandleTable` / `ComRegistry` / `Vfs` / `SurfaceArena` / 句柄表）的访问
  **全部在 shim 里**，而 shim 边界持 guest 令牌（`runtime/guest_token.h` 的不变式 + `shims.cpp:659`）⇒
  与主线程 / 音频 feeder 串行。第二 guest 线程不新增容器入口。
- **guest 内存**：`GuestMemory` 的 `commit_bits_` 用 `std::atomic_ref`（`memory.cpp:1198`），
  但 `regions_` 是普通 `std::vector`、`push_back` 无锁（`memory.cpp:1315`）。所有 `commit/decommit`
  都发生在 shim 里（持令牌）⇒ 与主线程的 commit 串行；**但 fault 路径**（`regionOf`）不持令牌
  ⇒ 「懒启动时提交 winmm 栈/TEB」与另一条线程的 fault 报告存在理论竞争。处置：与音频同一先例
  （`setupFeederContext` 也是运行中提交）+ 在「未做」里点名；若要根治，给 `regions_` 加一把小锁。
- **令牌角色**：`GuestToken::Phase0` 的 role 只有 0/1（`guest_token.h` 的 `kPhase0RoleMain/Other`）
  ⇒ winmm 与音频 feeder 都记 role 1（合并成一格）。这不是新偏差，但**读数解释**要写明。
- **guest 数据竞争**是**真机语义**（两条线程真的并行跑 guest 指令），⛔ 不要用宿主锁"修"它
  （那会改变可观测交错）；`report §4.2` 已证明引擎自己靠 CS 互斥。
- **`guestToken` 违规计数**：winmm 线程的非 shim 容器/内存访问只有 `GuestCallStack::start/resume`
  与 SEH 铺帧；`resume` 已有 `Guard`（`guest_call.cpp:119`），`start` 只写 guest 内存 + 本线程 `frames_`。
  `pumpSeh` 的扫描只读 guest 内存。⇒ 仍建议在 `winmm` 的 runner 里用 `[[maybe_unused]] GuestToken::Guard`
  覆盖「装配上下文」那一段（与音频同口径），并在 `--assert-guest-token` 档跑一次。

### 2.4 CS 必须真阻塞

- 机制**已存在**：`CriticalSectionTable`（`runtime/critical_sections.h:19`）把每个 guest CS 映射成
  宿主 `std::recursive_mutex`，`enter/leave` 同时维护 guest 可见的 `OwningThread/RecursionCount`
  （`kernel32_sync.cpp:1337/1386`）。`audio_cpu_.cs_table` 与主 `cpu_.cs_table` 是**同一个**对象
  （`audio.cpp:1521` 的整份拷贝即共享指针）。
- 今天「同线程重入」的根因不是表，而是**只有一条 guest 执行流**（回调插在主线程块边界 ⇒ 同一
  `thread_id`）。winmm 有了自己的 `thread_id` 后，`m_RendererLock`（`this+0x94`）这一层就真的互斥。
- 剩余风险：`Pause` 持 `+0x7C` 调 `timeKillEvent`（report §4.3），回调持 `+0x94` 且会 `Notify` 进图；
  锁环**未取证**（report §7 #9）。设计：`TIME_KILL_SYNCHRONOUS` 的等待加一条**一次性诊断**
  （等待 > 5 s 打一行 warn，含 id/耗时；⛔ 不改语义、不 abort），把「真机也会死锁」与「我们建模错了」
  分开。

### 2.5 SEH 的 `fs:0` 在第二上下文里怎么隔离

- **每线程一个 TEB**：`fs_base` 指 winmm 自己的 TEB，`ExceptionList` 初值 `0xFFFFFFFF`；这样
  回调里 `mov large fs:0, eax` 的 prologue（0x4D4205/0x4D421F 就是这条）写的是**自己的链头**。
  这正是 BUG `REQ-01M77MC1374HXC2JR7E0ZYSHQJ` 的修法（音频已经踩过）。
- **每线程一台 `Seh`**：`Seh` 类只存 EA/整数（`runtime/seh.h:102`），完全可以实例化多份；主 `cpu_.seh = &seh_`
  （`AotHost` 现有成员）保持不变，第二上下文 `winmm_cpu_.seh = &winmm_seh_`；
  但接力缝今天是 `host->seh()`（`shims/kernel32_bootstrap.cpp:1034`）⇒ 必须改成
  `sehOf(cpu)`（`cpu.seh ? *cpu.seh : host->seh()`）。否则 winmm 回调里 `_CxxThrowException`
  会把「levels_ 里的帧」交给主线程的状态机 ⇒ 主线程下一次 `pumpSeh` 拿着别的线程的栈去展开。
- **每线程一个 `seh_guest_boundary_`**：主循环那份是 `AotHost::seh_guest_boundary_`
  （`aot_host.h`）；winmm runner 自己一份。回调是从 runner 的循环进入的（没有宿主 shim 帧夹在中间）
  ⇒ 展开越过回调栈顶时落点就是 `return_ea`，runner 结束即可；但**嵌套 `GuestCallStack`** 仍要
  按主循环的判据拒绝跨帧展开（照 `aot_run.cpp:209-277` 的同一判据）。
- 二选一：v1 只做「每线程 TEB + 每线程 `Seh`」，把「winmm 回调里真的 raise」写进**未做**并在
  runner 里遇 `kSehDispatchEa` 时**响亮失败**；或一次做全。推荐**一次做全**（`Seh` 复用成本低，
  半做反而多一条静默缝）。

### 2.6 主线程专属对象

- `WindowManager`（窗口 / 消息队列 / user32 定时器 / 输入）按 `host_window.h:106-140` 是主线程独占，
  而且它的 `checkMainThread` 只是**计数**、不改行为（`host_window.h:424` 的注释）。winmm 线程一旦碰到
  `PeekMessageA` / `PostMessageA` / `SetTimer`（回调里完全可能调），今天会**真数据竞争**。
- 处置：在 `X86` 加 `guest_thread_is_main`，user32 的**队列/窗口入口**统一
  `requireMainGuestThread(cpu, api)`：非主线程 ⇒ 设 `running=false` + `stop_kind=Trap` +
  点名 `stop_why`（响亮停，⛔ 不静默）。理由（文档口径）：Win32 消息队列是**每线程**的，
  本仓只建模主线程那一个；这个偏离必须显式。
- presenter / GPU / 字体：`ownsCpu`（`host_services.h` 末）已经是判据，第二上下文为 false ⇒
  相关 shim 走各自的拒批（`d3d9.cpp` / `present.cpp` 的既有路径），不需要新机制，但要**回归**：
  `winmm` 回调链不碰它们（report §2.3：不渲染、不碰纹理）。

### 2.7 控制层暂停（`Clock::freeze`）与 winmm

- 现状：`control_ws.cpp:1227/1304/1361/1390` 在暂停时 `clock->freeze()`，主线程阻塞在 `serve()` 里；
  块边界不跑 ⇒ 定时器今天**不会在暂停期间触发**。
- 新模型下 winmm 线程独立 ⇒ 必须**冻结期间不触发回调**，否则「暂停」会推进 guest 状态
  （控制层快照 / `sample` / 截图的判据全乱）。
- 设计：`Clock` 的 `frozen_` 是普通 `bool`（`clock.h`），winmm 线程读它 = 数据竞争。改成
  `std::atomic<bool> frozen_` + `std::atomic<uint64_t> paused_100ns_`（**relaxed**；x86/arm64 上都是普通 load，
  `timeGetTime` 热路径成本 ≈ 0）+ 一个只读 `hostPaused()`；服务在 `hostPaused()` 为真时
  `wait_for(1 ms)` 轮询（**只在暂停期**，不影响正常精度），恢复后重新读 `now100ns()` 判到期。
- 暂停**已进入**的 in-flight 回调不打断（无法安全打断 guest），但之后不再起新的；写进「未做/偏差」。
- 结论：暂停语义 = 「冻结期间不起新的 winmm 回调；在飞的回调视为暂停前已经发生」。

### 2.8 必修的宿主侧清单（否则静默错）

| # | 改动 | 缺了会怎样 |
|---|---|---|
| 1 | `X86` 加 `winmm` / `seh` / `guest_thread_is_main` | shim 找不到服务 / SEH 串到主线程 / 窗口队列竞争 |
| 2 | `RaiseException`/`RtlUnwind` 的 `host->seh()` → `sehOf(cpu)` | 第二线程的展开帧交给主线程状态机 |
| 3 | `next_pseudo_thread_id` 收归进程级唯一发号 | 伪线程 id 撞号（guest 可见） |
| 4 | `Clock` 的 pause 字段 atomic + `hostPaused()` | 暂停期间 winmm 推进 guest / 数据竞争 |
| 5 | `timeKillEvent` 同步等待前 `YieldGuard` | 与回调互相等令牌 = 死锁 |
| 6 | `WindowManager` 入口的非主线程硬闸 | 回调碰消息队列 = 宿主容器竞争 |
| 7 | `liftDynCalls` 改 `thread_local`（或按窗口聚合） | 窗口 profile 读数被 winmm 污染 |
| 8 | 收口合并 winmm 的 `DispatchStats` | `lookups/hits` 静默少账 |
| 9 | 懒启动时 `host_call_depth = {}` | I6 误报 ⇒ `_Exit(70)` |
| 10 | 装配时 `setGuestFaultSite`（winmm 线程） | fault 报告只有 3 行、指向主线程现场 |

---

## 3. boundary 拆除清单（逐项判据）

### 3.1 删除（宿主语义，⛔ 不许留在边界）

| 项 | 现状锚点 | 处置 | 判据（为什么它不是 dispatch） |
|---|---|---|---|
| `AotHost::fireDueTimer` | `aot_run.cpp:279` | **删**（服务接管） | 到期判定来自**宿主时钟**，不是 guest 引起的控制转移 |
| `pumpSyntheticEas` ②（定时器返回点） | `aot_run.cpp:180-201` | **删**（返回点识别搬进 winmm runner） | 它唯一的工作是「恢复**被打断的主线程**现场」；第二线程后没有"被打断的主线程" |
| 主循环 ⑤（定时器块） | `aot_run.cpp:960-980` | **删** | 同上；`timers.empty()` / `next_timer_check` / `timer_due_hint` / `timer_now_hint` / `earliestTimerDue` 一并删 |
| `presenter_.pumpHostEvents()` + `next_present_check` | `aot_run.cpp:828-857` | **删**（搬 §4） | 宿主窗口/SDL 事件是**宿主事件**，不归 guest dispatch 驱动（用户裁决 1/2） |
| `ShimState::timers/timer_*`（AOT 侧使用） | `x86.h:181-187` | **保留字段**给 Machine 夹具；AOT 不许再读写 | AOT 的 `cpu_.shim.timers` 必须恒空（加一条 debug 断言/守卫） |
| `AotHost::timerFires_` / `timer_null_warned_` | `aot_host.h:614/618` | **删**（读数改服务 `fires()`） | 读数不参与语义，但⛔ 不许丢 |

**保留在块边界的其它项**（⛔ 不要顺手删）：
- ⓪ 控制层闸门（`control_->serve` / `control_stop_`，`aot_run.cpp:760-784`）：那是**宿主控制面**，
  与控制层暂停/quit 的既有口径绑定，不是「定时器 / 宿主窗口事件」；
- ⓪ 外部停止（`stop_requested` / `kStopSourcePluginExit`，`:792-810`）：`--input-plan` / `--plugin ctx.exit`；
- ⓪ `--time-limit`（`:814-826`）、③ `--until` / `--max-insns`（`:886-893`）、④/④' 的两个一次性钩子
  （`:900-949`）、⑤' 音频 feeder 失败面（`:986-990`）。
判据：这些没有一条**代表宿主侧独立事件**（时钟上限 / 控制面命令 / 一次性钩子 / 另一条执行流的失败），
且都不需要「在 guest 指令中间插入一次 guest 调用」。

### 3.2 `pumpSyntheticEas` ① 与 ③ 分别判

**判据（一条，可机械问）**：这条合成 EA 是不是**某个 guest 指令自己造成的控制转移**（它的返回点/派发点由
guest 的 `ret` / guest 调 `RaiseException` 决定），还是**宿主侧独立发生的事件**（时间到了 / 用户关了窗）？

- **① `GuestCallStack::kContinuationEa`（`guest_call.h:37`）：保留在 block boundary。**
  - guest 侧的 `ret n` 落到这个 EA ⇒ 这是 **guest 引起的**控制转移；宿主续延是 shim 的一部分，
    但**触发者是 guest**。它属于 dispatch，不属于「塞进边界的 shim 语义」。
  - 状态是**每线程**的（`frames_` + `GuestCallStack*` 指针，`x86.h` 的 `X86::calls`）⇒ 第二上下文
    用**自己的** `GuestCallStack`，主循环那一份不共享。
  - 判据落点：`aot_run.cpp:160-177` 原样保留；winmm runner 里另有一份 `kContinuationEa` 分支。
- **③ SEH 派发（`seh.h:73/75`）：保留在 block boundary。**
  - 触发者是 guest 的 `RaiseException`/`RtlUnwind`（shim 只搬参数、`take_control` 到
    `kSehDispatchEa`，`kernel32_bootstrap.cpp:1034/1052`）⇒ 同样是 guest 引起的。
  - 但 `Seh` **实例**必须每线程一份（§2.5）：边界只保留「谁是本线程的状态机」这一个 `sehOf(cpu)` 选择。
  - 判据落点：`aot_run.cpp:209-277` 的判据保持不变；winmm runner 里同一套（每线程 `seh_guest_boundary_`）。

### 3.3 定时器回调的「返回哨兵」去哪

- `kTimerCallbackReturnEa`（`x86.h:114`）**保留**，但语义从「主线程被插入点的续延」变成
  「winmm 线程这次 guest 调用的返回地址」（= `runAotFeederGuest` 的 `return_ea` 那一格）。
- 主循环**不再识别**它：如果它出现在主线程 `eip` 上，就落到「EA 不在派发表」的响亮停
  （`aot_run.cpp:1135-1158`），这正是我们要的（⛔ 不静默）。

### 3.4 旧协作式路径的处置

- `kernel32_time.cpp` 的两条分叉：`cpu.winmm != nullptr` ⇒ 服务；否则 ⇒ 旧 vector。
  **旧路径只服务 Machine 夹具**（`tests/timer_ext.cpp` 走 `lift::Machine`，`machine.cpp:2065` 的
  `fireDueTimer` 仍在）。这是**有意的**双轨：解释器已退役，它只剩"验证臂"身份；但必须把
  「AOT 产品臂不允许走旧路径」变成机械判据：
  - `AotHost::prepare()` 后断言 `cpu_.winmm == &winmm_`；
  - `AotHost::run()` 收口断言 `cpu_.shim.timers.empty()`（旧表在 AOT 恒空）；
  - 新守卫 `winmm-timer-service` 只测服务；`timer-ext` 的注释改成「Machine 夹具 / 旧协作式」。

---

## 4. `pumpHostEvents` 的新落点

### 4.1 三个消息 API 各自负责什么【设计】

| API | 现状（已核） | 新职责 | 理由（Win32） |
|---|---|---|---|
| `PeekMessageA` | `user32_window.cpp:565`：`deliverQueue` → `pumpTimers` → `peekMatching` | 保留 `deliverQueue` + `pumpTimers`；**新增**：队列仍空时，**限频**调一次已装的 `host_event_pump_`（`wait=0`，即 `aot_main.cpp:1548` 装的那条 SDL 泵），然后 peek；之后做宿主 stop 检查 | Win32 里 `PeekMessage` 不阻塞、不"等输入"；但本仓的 OS 输入必须有人泵 SDL，而 **Peek 在热循环里可被调 31.8 万次**（`REQ-01M8P6B4JEQW308Q0YM0H9KX0T` 的读数）⇒ 必须限频（建议 ≥4 ms/次，或每 N 次），否则 SDL_PumpEvents 成为新热点 |
| `GetMessageA` | `:590` → `WindowManager::get`（`host_window.cpp:192`，队列空时 `host_event_pump_` + 5 ms） | 保留：`pumpTimers` + `get()`（阻塞泵）+ stop 检查 | 这就是「阻塞等待消息」的那条路；SDL 事件在这里泵最自然 |
| `DispatchMessageA` | `:713`：`deliverQueue` → `startWndProc` | **不加泵**：只派发（保留 `deliverQueue` 的注入语义） | Win32 的 Dispatch 不泵消息；在 WndProc 之前插一次泵会改变可观测顺序，且可能触发嵌套 |
| `WaitMessage` | `:788`：`pumpTimers` 后立即返回 1 | 保留 `pumpTimers` + 限频宿主泵（同上），返回 1 | 它是队列等待原语；今天不阻塞，⛔ 不改这个既有偏差 |

- **`WM_TIMER`（user32 那条）**：继续只在 `pumpTimers`（`host_window.cpp:268`）里产生，由
  `Peek/Get/Wait` 调；与 winmm **零交集**（report §5.2：winmm 定时器不经过消息队列）。
- **`--present headless`**：没有 sink ⇒ `host_event_pump_` 未装（`aot_main.cpp:1548` 只在非 headless
  装）⇒ 新加的宿主泵就是一次 `if` 失败；winmm 服务**照常运行**（movie EOS 在 headless 也必须工作）。
- **`--present window/auto`**：`setHostEventPump` 装的就是 `sdl_display->pumpHostEvents(5)`；
  `Peek` 的限频泵复用同一个 `host_event_pump_`（⛔ 不新开第二个 SDL 入口）。
- **`--plugin`**：插件 render 在 Present 闸门跑（主线程），与消息泵无交互；`HostEventPump` 的
  lambda 里没有插件 ⇒ 不变。
- **`presenter_` 的 stop/quit 语义**（现在在 `aot_run.cpp:841-853`）：
  1. **Present 之后**：`runtime/d3d9.cpp:1081` 与 `runtime/ddraw_surface.cpp:828` 的
     `--max-frames` 检查旁边，加同一个 `noteHostStopIfRequested(cpu)`；
  2. **消息泵之后**：`shimPeekMessageA` / `shimGetMessageA` / `shimWaitMessage` 在泵完、返回前调它；
  3. 该 helper：`presenter().stopRequested()` 为真 ⇒ `cpu.running=false`；
     `cpu.stop_why = "present: 窗口关闭"`（**逐字保留**旧文本，避免指纹无谓漂移）；
     `cpu.host_stop_reason = presenter().controlStopReason()`（新 `X86` 字段，run 收口拷进
     `AotRunResult::host_stop_reason`）。
  4. `SdlWindow::submitFrame` 每帧 `pumpHostEvents()`（`present_sdl.cpp:1467`）本来就会观察关窗 / ESC
     ⇒ 帧率级的响应性**不依赖**边界。（★ 2026-12-04 起宿主只投递 `WM_CLOSE(0)`、**永不停机**，3 帧 / 500 ms
     看门狗已删；当前口径见 `docs/03-emulator/host-pump.md` §6。）

### 4.2 代价（必须写进文档，不许假装没有）

- 块边界不再泵 ⇒ **一帧内很久不 Present、也不读消息**时，窗口不响应、关窗无人观察。
  这就是今天 `aot_run.cpp:828-833` 注释里那条「boot→TITLE 单帧 ~7.3e8 条指令」的场景。
  裁决（用户口径 2）选择接受它：宿主事件属于宿主事件循环；我们保留的宿主事件循环 = **每次 Present**
  + **每次阻塞/空队列的 Peek/Get**。把这条差异写进 `docs/03-emulator`（不是 README 的状态数字）。
- 验证口径随之变化：`--present window` 的「关窗能停」判据不再在「任意长帧中途」成立，
  只在「下一次 Present / 下一次消息读点」成立。测试与文档必须写清这个上界。

---

## 5. 方案对比与推荐

| 维度 | (a) 完整第二 guest 线程（winmm 服务 + 第二 `X86`） | (b) 宿主 timer 线程只发信号，回调仍在主线程消息泵 | (c) 在 `timeSetEvent`/`PeekMessage` 里内联跑回调 |
|---|---|---|---|
| 语义保真 | **高**：回调可抢占、CS 真阻塞、`TIME_KILL_SYNCHRONOUS` 有意义、`fs:0`/栈/寄存器是第二线程的 | **低**：回调只在 guest 读消息时跑；CS 仍同线程重入（report §6.4 #2 的最实质差异不消失）；`TIME_KILL_SYNCHRONOUS` 无意义 | **错**：`timeSetEvent` 返回前就跑完（delay≥50 ms 的 one-shot 语义完全不对）；`m_EndOfStreamTimer` 的 arm/clear 时序被压平 |
| 实现复杂度 | 高：线程 + 上下文 + TEB/栈布局 + 每线程 `Seh`/`GuestCallStack` + 停机/令牌/暂停 | 中低：一个服务线程 + 信号 + 在主循环泵里取回调 | 低（但等于不改语义） |
| 风险 | 停机死锁、暂停期间触发、读数污染、布局压力、`_Exit(70)` 陷阱（§2.8） | 语义错被"看起来能跑"掩盖：REIGN/FELLOW 不带 movie 时**全绿**，movie EOS 只在特定帧延迟出现 | 直接把「定时器」变成「同步调用」，`Pause`/`ResetEndOfStream` 的时序全变 |
| REIGN / FELLOW 读数 | 不动 guest 语义（这两个场景不 arm 定时器 ⇒ 懒启动 ⇒ 线程都不存在，成本为零）⇒ 指纹应逐位相同 | 几乎零影响 | 可能零影响（不 arm），但没有意义 |
| 本作 movie（§6） | **能走通**，且 CS 互斥是真互斥 | EOS 要等下一次消息读点 ⇒ 可能晚一帧；`Pause` 与回调的锁序仍是"同线程" | EOS 立即投递 ⇒ 渲染器状态机被提前推动 |
| 结论 | **推荐** | 只可作为「极端排障档」的临时降级（不建议产品化） | **拒绝** |

**推荐 (a)**，理由按优先级：① 用户已裁决「承认 guest 层第二线程与并发」；② 报告 §6.4 的 8 条差异里，
**只有 (a) 能消掉 #1/#2/#3/#6**（抢占 / CS 真阻塞 / 独立栈 / `TIME_KILL_SYNCHRONOUS`）；
③ 本仓已有音频 feeder 这条**同形状**的成熟先例（第二 `X86` + 独立栈/TEB + 令牌 + join + 错误传播）。
**不引入 (b) 作为默认回退**：两套定时器语义并存 = 下一次「movie 不结束 / 结束晚一帧」无法归因。

---

## 6. 本游戏的具体落点（movie renderer 的 `EC_COMPLETE`）

事实链（report §1-§3，EA 已核；本设计二次抽检了 ★ 标的三处）：

1. ★ `0x4D5EC7 call sub_4CFB20`（5 参包装）→ ★ `0x4CFB46 or [ebp+fuEvent],100h` → `0x4CFB61 call timeSetEvent`
   ⇒ 实参 `TIME_ONESHOT|TIME_CALLBACK_FUNCTION|TIME_KILL_SYNCHRONOUS`，`uResolution=10`，`fptc=0x4D5E40`。
2. `0x4D5E50` `SendEndOfStream`：`[+0x70]` 无 EOS ⇒ 返回；`[+0x74]` 已投递 ⇒ 返回；`[+0xC0]` 已有 timer ⇒ 返回；
   否则 `Delay=(m_tStart+m_SignalTime-clock->GetTime())/10000`，`<50` ⇒ 立即 `0x4D4270`；否则 arm。
3. `0x4D5E40 fptc`：`mov ecx,[ebp+dwUser]` → `sub_4D4200`：装 SEH（`0x4D4203/0x4D421F`）→ ★ `0x4D4231 EnterCriticalSection(+0x94)`
   → ★ `0x4D423C/0x4D4244` 清 `[+0xC0]` → `call [vtable+0x60]`（= `0x4D5E50`）→ Leave。
4. `0x4D4270 NotifyEndOfStream`：`Enter(+0x94)`（同线程 ⇒ 重入）→ `[+0x64]` streaming 判 → `[+0x74]=1`
   → `sub_4D0390(1,0,filter)` → `m_pSink->Notify(EC_COMPLETE)`。
5. kill：`0x4D4320`（`0x4D432E call timeKillEvent`）被 `0x4D5919`（`Pause` 路径）与
   `0x4D5EE4`（`ResetEndOfStream`，★ 二次抽检：`0x4D5EE4 call sub_4D4320`）调用。

新模型下的时序：

| 时刻 | 主线程 | winmm 线程 | 备注 |
|---|---|---|---|
| T0 | `SendEndOfStream`（`0x4D5E50`，可能在 `StartStreaming`/`Receive`/`EndOfStream` 里）算出 Delay≥50 ⇒ `timeSetEvent` | — | shim 登记 + **首次懒启动**该线程 |
| T1 | 继续跑 guest（帧循环、Present…） | 服务线程等到 due；**若控制层暂停（`Clock::hostPaused()`）则延后** | 回调可在主线程任意指令处"插入"（真抢占） |
| T2 | 可能正持 `+0x94`（如 `NotifyEndOfStream` 的另一路） | `fptc` → `Enter(+0x94)` **真阻塞** | 与今天「同线程重入」的可观测差别：回调看到的是主线程临界区**结束后**的状态 |
| T3 | — | 清 `[+0xC0]` → `SendEndOfStream`（`[+0xC0]==0` 通过）→ 重算 Delay≈0 ⇒ `NotifyEndOfStream` → `[+0x74]=1` → `Notify` | 若重算仍 ≥50（提前触发）⇒ 再 arm 一个 one-shot（服务内重入 setEvent） |
| T4 | 引擎读 `IMediaEvent`（`WaitForCompletion` / `GetEvent`）看到 `EC_COMPLETE` | 回调返回，服务删记录 | 引擎随后 `Stop`/`Pause`/`ResetEndOfStream` |
| T5 | `Pause`（`0x4D5919`，持 `+0x7C`）读 `[+0xC0]`：若仍非 0 ⇒ `timeKillEvent` ⇒ **带同步语义等待**（`YieldGuard`）| 若在飞：等它退出；若已清 0：不 kill | `ResetEndOfStream`（`0x4D5EE4`）同理：kill 后在锁内清 `[+0x70]/[+0x74]/[+0xB8]/[+0xBC]` |

`timeKillEvent` / `ResetEndOfStream` / `Pause` 的时序判据：

- **kill 返回 ⇒ 同 id 回调不再跑**（`TIME_KILL_SYNCHRONOUS`），这是 `0x4D4320` "kill 完立刻把
  `[+0xC0]` 置 0"（`0x4D4334`）安全的前提；新模型必须兑现（旧模型"无效果"）。
- **回调先清 `[+0xC0]`**（`0x4D4244`）⇒ 主线程之后读到的 0 不是"定时器还没建"，而是"已经被回调认领"
  ⇒ `SendEndOfStream` 不会重复 arm（`0x4D5E65` 的 `[+0xC0] != 0` 判据）。**新模型不得改变这个先后**。
- **不 kill 正在跑的同一个 id**：`ResetEndOfStream` 只 kill `[+0xC0]`（已由回调清 0）⇒ 不会等自己。

---

## 7. 验证与回归

### 7.1 语义指纹（先定"不变"，再谈"变了"）

指纹 = `stop : <name> @ eip=…` + `frames` + `exit code` + `region : arena in_use/peak/surfaces` +
`table : lookups/hits/misses`（`AGENTS.md` §12.6；`aot_host.cpp:549/588/591/613`）。

| 场景 | 命令面（示意） | 期望 |
|---|---|---|
| REIGN 移动/放置 | `--present window --present-hidden --skip-logo --audio off --control-root` + `docs/03-emulator/perf-reign-move.md` §2 的路径 | **期望指纹逐位相同**（不 arm winmm ⇒ 懒启动，线程都不存在；隐藏窗无 OS 输入）。⚠ 消息泵搬家本身可能改 SDL 事件的泵送时刻 ⇒ 若 `frames/stop` 变了，先按 §4.2 归因，⛔ 不要先怀疑 winmm |
| FELLOW 切换 | `--present window --present-hidden --skip-logo --audio off --time-limit 240` + `perf-fellow-switch.md` §2 的配方 | 同上（`insns` 有 ~0.2% 抖动，不作判据） |
| movie（LOGO） | 不加 `--skip-logo`，`--present headless --audio off --max-frames` ≥ 影片帧数 + `--log-level info` | `synthetic: 定时器回调` ≥1；`stop` 仍由影片结束链给出；**允许** `frames`/`eip` 与旧读数不同（EOS 交付时机变了）——变化必须**记录**，不当作回归 |
| 音频同开 | `--audio sdl` + movie | `audio :` 行的 `underruns` 不许恶化；`tokenwait` 允许增大（第三条线程） |

### 7.2 必须新增的守卫（都要能红）

| 守卫（建议名） | 档 | 它红意味着什么 | 怎么让它红（变异） |
|---|---|---|---|
| `winmm-timer-service`（pure，独立 exe） | 顶层无条件 | 服务语义错：one-shot 触发次数≠1、periodic <2、kill 后仍触发、未知 id≠11、`TIME_KILL_SYNCHRONOUS` 的 kill **早于**回调结束返回、回调自 kill 死锁、回调内 setEvent 失败 | 把 kill 的等待去掉 / 把 oneshot 先删再跑 / 把 `kill_synchronous` 位忽略 |
| `winmm-guest-context`（pure 夹具） | 顶层无条件 | 回调**不是**在第二 guest 上下文里跑：`fs_base` 不是 winmm TEB、`esp` 不在 winmm 栈、`GetCurrentThreadId` 是主 id、参数 5 个错位、回调写 boot 内存主线程看不到 | 让 runner 用主 `cpu_` / 不换 TEB / 不换栈 |
| `winmm-cs-block`（pure 夹具） | 顶层无条件 | CS 没有跨线程互斥：主线程先 `Enter`，回调 `Enter` 应立即阻塞（用事件/顺序断言），主线程 `Leave` 后回调才继续 | 给 winmm 用主 `thread_id` / 绕过 `cs_table` |
| `seh-second-context`（pure 夹具） | 顶层无条件 | SEH 串线：回调里 `RaiseException` 被主 `Seh` 吃掉 / 主 `seh_.raiseCount()` 变了 | `host->seh()` 改回共享 |
| `message-pump-stop`（pure 夹具，fake sink） | 顶层无条件 | 关窗/ESC 无人观察：`stopRequested()` 为真的 sink 被泵到之后，`cpu.running` 仍真 | 把 Present 后 / 消息泵后的 stop 检查删掉 |
| `aot-boundary-shape`（形状守卫，扩 `tools/test/aot-arm-shape.test.mjs` 或新 `tools/test/aot-boundary-shape.test.mjs`） | `pure`（工具链档） | 边界上又长回宿主语义：`src/aot/aot_run.cpp` 重新出现 `fireDueTimer` / `timer_due_hint` / `next_timer_check` / `earliestTimerDue` / `pumpHostEvents` / `pumpTimers` | 往 `aot_run.cpp` 加回任一标识符 |
| `winmm-layout`（扩 `tests/region_layout.cpp`） | 顶层无条件 | 新栈/TEB 与既有区间相交 / 越界 / 与主栈离太近 | 把 `winmm_stack_top` 改到主栈里 |

★ 每个新守卫同时在 `tools/mutate-check.mjs` 加**一条**（清单用 `--list` 看，⛔ 不写数），
并用 `--match '<该条>'` 实测红（`AGENTS.md` §5.3）。

### 7.3 现有 CTest / 读数的影响

| 现有 | 影响 | 处置 |
|---|---|---|
| `timer-ext`（`tests/timer_ext.cpp`） | 走 `Machine`（旧协作式）⇒ 语义不变、仍绿；但它**不再是产品臂**的凭据 | 注释改口径 + `winmm-timer-service` 接替"产品臂"证据 |
| `kernel32-time`（`tests/kernel32_time.cpp`） | 不含 `timeSetEvent`（已核：只有 wall/uptime/时区用例）⇒ 不变 | — |
| `region-layout` | 新布局字段 ⇒ 必须加断言 | §7.2 |
| `host-window` / `user32-window` / `window-events` | `pumpHostEvents` 不再由边界调；夹具 headless 无 sink ⇒ 行为不变；若有用例断言"边界的泵"需改 | 回归 + 改注释 |
| `present-window` / `present-window-gpu` | Present 后新增 stop 检查；正常路径 `stopRequested=false` ⇒ 不变 | 回归 |
| `aot-window-profile` / `profile-window` | `boundary` 桶会变小（少了定时器/泵的时间），`profile` 是归因读数、不进判据 | 只记读数 |
| `aot-token-summary` / `guest-token-stress` / `window-manager-token` | 第三条线程出现 ⇒ `max-concurrent` 仍须 ≤1（令牌不变量），`tokenwait` 可能上升；winmm 不许碰 `WindowManager`（否则 affinity 计数上涨） | 回归 + 把 affinity 计数当成红线 |
| `aot-audio-wiring` / 音频档 | 音频与 winmm 同时存在 | 回归 |
| 运行摘要 | `synthetic:` 的定时器数改服务计数；`table:` 的 `lookups/hits` 可能略降；`dispatch:` 不含 winmm 线程 | 收口合并读数（§2.8 #8） |

---

## 8. 需求节点提案（≤80 行/节点，父级只做 container）

**父节点**：挂 `REQ-01M7JHSEKXW8KAKB6K2RS645M7`（`lift 层 · 语义与覆盖`；它明写收「EH / SEH 与合成 EA 泵」）。
不挂 `REQ-01M7J6D62QFRZC2454GV7CKJDJ`（那是"解释器退役的覆盖缺口"，不是本失效方式）。

**容器节点（1 个，`req`，不自己收口）**：`AOT · 块边界去宿主语义：winmm 定时器进专用 guest 线程 + 消息泵接管宿主事件`
（正文只回答"为什么是这 4 类失效方式"，并链接 `docs/03-emulator/winmm/design.md`）。

**子单（4 个，每单只收一类失效方式）**：

| # | 标题（建议） | 收什么失效方式 | `verify` 建议 | `done_reason` 口径 |
|---|---|---|---|---|
| 1 | `winmm 定时器服务 + 第二 guest 上下文（回调在专用线程、CS 真阻塞）` | 回调不在第二上下文 / CS 同线程重入 / `TIME_KILL_SYNCHRONOUS` 无效 | `apps/emulator-lift/tests/winmm_timer.cpp#winmm-timer-service/oneshot`（+ `winmm-cs-block` 用例） | 服务 + 上下文两个 CTest 绿；`synthetic: 定时器回调` 在 movie 档 ≥1 |
| 2 | `块边界拆除：定时器 / 宿主事件泵从 aot_run 删除` | 边界上仍挂宿主语义（会"看起来能跑"） | `tools/test/aot-boundary-shape.test.mjs#aot-boundary-shape/no-host-semantics` | 形状守卫 + `aot_run.cpp` 的 `fireDueTimer`/`next_timer_check`/`pumpHostEvents` 全无；`timer-ext` 注释改口径 |
| 3 | `消息泵接管宿主事件 + stop/quit 落点迁移（Present / Peek / Get）` | 关窗/ESC 无人观察；stop 原因文本漂移 | `apps/emulator-lift/tests/present_window.cpp#present-window/stop-requested-after-pump`（或新 `message_pump.cpp`） | `stop` 文本逐字不变；headless 无 sink 时零影响 |
| 4 | `第二上下文的并发契约：每线程 TEB/Seh/GuestCallStack + 主线程专属对象硬闸 + 伪线程 id 唯一发号` | 共用状态静默串线（SEH 串、id 撞号、窗口队列竞争、I6 误报） | `apps/emulator-lift/tests/seh.cpp#seh/second-context` + `tests/region_layout.cpp#region-layout/winmm-stack` | 三个夹具绿；`region-layout` 全绿；SCOPE / contracts 文档改口径 |

**预算估计**（每单正文，不含参数区）：#1 ≈ 65 行（落点 + 5 条判据 + 未做）· #2 ≈ 30 行（清单式）·
#3 ≈ 40 行（三个 API 的责任表 + 一条代价）· #4 ≈ 50 行（10 条必修清单里属于并发的那 6 条）。
**父节点正文 ≈ 45 行**（三分表 + 为什么不挂覆盖缺口单 + 边界）。

★ 锚点变更清单（`AGENTS.md` §14.4）：新增 CTest `winmm-timer-service` / `winmm-guest-context` /
`winmm-cs-block` / `seh-second-context`（名字以实现时 CMake 注册为准）；`region-layout` 新增子用例；
**不改** `timer-ext` / `kernel32-time` 的 CTest 名。

---

## 9. 风险与未做（明确列出做不到 / 待核）

**做不到 / 明确偏差**

1. **`uResolution` / `timeBeginPeriod` 不建模**（现口径；`kernel32_time.cpp:235/241` 恒返回 0）⇒ 回调
   实际抖动由宿主调度决定，不承诺与真机的 10 ms 分辨率一致。
2. **一个服务线程串行跑回调**：真 winmm 多 timer 是否并发【平台文档口径模糊，**待核**】；本作同一时刻
   只有一个，但这是模型偏差。
3. **消息队列只建模主线程那一个**：Win32 的消息队列是每线程的；winmm 回调里调 user32 消息 API ⇒
   **响亮停**（不是"静默共享主队列"）。
4. **暂停与在飞回调**：暂停只阻止**新**回调；已经进入的回调会跑完（无法安全打断 guest）。
5. **`TIME_KILL_SYNCHRONOUS` 的服务停机态**：服务已停/已失败时 kill 返回 12 + warn（真机会等）。
6. **停机不强行杀 guest**：`stop()` 等在飞回调自然返回；若回调本身死循环，join 会一直等
   （与音频 feeder 的 `joinFeeder` 同一代价）。加一条一次性 >5 s 的 warn 作诊断。
7. **`next_pseudo_thread_id` 的进程级收归**需要动 `kernel32_sync.cpp` 的 `CreateThread` 发号点；
   本设计只给判据，实现时必须确认音频的 `feeder_.thread_id`（由 `CreateThread` 产生）仍然唯一。
8. **`regions_` 的 `push_back` 无锁**：懒启动的栈/TEB 提交与 fault 路径的 `regionOf` 理论竞争
   （音频已有同一先例）。要根治得给 `regions_` 加锁——不在本设计范围。

**文档口径同步清单（实现单必须一起改；本设计不改）**

- `apps/emulator-lift/SCOPE.md:25`（伪线程行：winmm 不再是"协作式"）与 `:67-69`（"不做定时器队列线程语义"）。
- `apps/emulator-lift/src/runtime/x86.h` 的 `GuestTimer` / `kTimerCallbackReturnEa` 头注（"协作式 / 块边界"）。
- `apps/emulator-lift/src/shims/kernel32_time.cpp` 文件头 `:29-33`（协作式说明）。
- `apps/emulator-lift/docs/movie-dshow-protocol.md:188-199` §5.1/§5.3（"本仓是协作式实现 / 不能从宿主线程直接进"）。
- `apps/emulator-lift/docs/audio-feasibility.md:61`（`timeSetEvent` 行的实现口径）。
- `apps/emulator-lift/docs/thread-model-feasibility.md:52-53`（定时器现场"每线程"的那一格——本轮兑现了它）。
- `docs/03-emulator/contracts-win32.md:157`（把 `timeSetEvent` 回调语义排除在 L1 合同外的口径）。
- `docs/03-emulator/` 的计时/线程口径（`measurement.md` M-04 的令牌读数；`aot-*` 文档不涉及边界泵的不用动）。

**待核**

9. **`Pause`（持 `+0x7C`）→ `timeKillEvent` 等待 vs 回调（持 `+0x94`）→ `Notify` 进图** 是否形成锁环
   （report §4.3 / §7 #9 未取证）。本设计只能保证「按真锁建模」，不能证明不死锁。
10. **`TIME_KILL_SYNCHRONOUS` 在目标机是否真的生效**（report §7 #5；本 PE 只按版本 or 位）。
11. **winmm 回调里是否会发生 host→guest 重入**（例如 `Notify` 让图回调 renderer 的 guest 虚函数）：
    report §7 #9 未取证。若发生，第二上下文的 `GuestCallStack` 必须能承接（本设计已备，但没有现场读数）。
12. **SDL 线程亲和性**：`pumpHostEvents` 只能在主线程（`present_sdl.cpp` 的隐含契约，`present.h:14` 的
    "单线程契约"），本设计据此把消息泵限定在主线程；【待核】**未在 SDL3 文档里逐条核**。
13. **第二 `X86` 的 LTO/ABI**：本设计依赖的事实是「`lift_tick`/`lift_note_write`/`lift_dyn` 只碰传入的
    `cpu`，全局只有 `liftDynLookup`/`liftDynCountOn`」【已核】；**未实测**在 LTO 档（`split8-O2-lto-abi`）
    下第二上下文是否真有额外全局状态被内联共享（风险低，但属"待核"）。
14. **`--plugin` / 叠层与第二条 guest 线程**：插件只在 Present 闸门跑（主线程），**未核**是否存在插件
    路径会读 `cpu.shim` / 定时器状态。
15. **`insns` / `--max-insns` / `--time-limit` 只覆盖主线程**：winmm 回调的 guest 指令不进 `cpu_.insns`
    （进 `winmm_cpu_.insns`）。这与真机"所有线程都在跑"不同；本设计把它定义为**读数口径**
    （不是语义），并在摘要里单列（若要改，得先定义"全线程 insns"这个判据）。
16. **`LIFT_WATCH_SAMPLE` 的 `setWatchEa` 是进程级静态**（`runtime/watch.h:24`）：多线程下是数据竞争，
    但只在诊断档开启时使用；⛔ 不进产品判据。

---

## 附录 A：本设计复核过的锚（二次抽检）

- `.lst`：`0x4D5EC7 call sub_4CFB20`、`0x4D5ED5 test eax,eax / jz 0x4D5EB0`、`0x4D5EE4 call sub_4D4320`、
  `0x4CFB46 or [ebp+fuEvent],100h`、`0x4D4231 call EnterCriticalSection`、`0x4D4244 mov [esi+0C0h],eax`、
  `0x4D5EAB cmp eax,32h / jge 0x4D5EBC`。
- 代码：`aot_run.cpp`（`pumpSyntheticEas` / `pumpSeh` / `fireDueTimer` / 主循环 ⑤ / ①'）、
  `kernel32_time.cpp`（`shimTimeSetEvent` / `shimTimeKillEvent` / `timeBeginPeriod`）、
  `host_window.cpp`（`pumpTimers` / `get` / `setTimer`）、`user32_window.cpp`（Peek/Get/Dispatch/Wait/SetTimer）、
  `present.cpp`（`pumpHostEvents` / `stopRequested` / `controlStopReason`）、`present_sdl.cpp`
  （`submitFrame` 末尾 `pumpHostEvents()`、`requestStop` 投 `WM_QUIT`；`pumpEvents` 的 `close-deadline`
  已于 2026-12-04 删除 —— 关窗只投递，见 `docs/03-emulator/host-pump.md` §6）、
  `aot_main.cpp:1548`（`setHostEventPump`）、`audio.cpp`（`setupFeederContext` / `feederThreadMain` /
  `joinFeeder` / `feederEvent`）、`guest_call.cpp`、`seh.h/cpp`、`critical_sections.h` /
  `kernel32_sync.cpp`、`guest_token.h`、`x86.h`、`lift_abi.cpp`、`aot_dispatch.cpp`、`aot_feeder.cpp`、
  `image.h`、`host_services.h`、`clock.h`。
- 文档：`SCOPE.md:25/67-69`、`docs/03-emulator/contracts-win32.md:157`、
  `apps/emulator-lift/docs/movie-dshow-protocol.md:188-199`、`docs/03-emulator/perf-reign-move.md`、
  `docs/03-emulator/perf-fellow-switch.md`、`apps/emulator-lift/docs/thread-model-feasibility.md:52-53`。
