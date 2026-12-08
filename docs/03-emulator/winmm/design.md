# 设计（v2 修订）：拆掉 AOT block boundary 上的 winmm 定时器 / 宿主事件语义（只设计，不实现）

- 范围：`apps/emulator-lift` 的 **AOT 臂**（`AotHost::run` + `src/aot/aot_run.cpp` 的块边界泵）。
- 输入事实：`docs/03-emulator/winmm/report.md`（493 行真机取证）+ `docs/03-emulator/winmm/review-v1.md`（386 行复审）
  + 本设计自己复核的代码/`.lst`。
- **v2 = 按 `review.md` 的 P0×7 / P1×13 / P2×7 修订后的设计**；v1 原文留在
  `docs/03-emulator/winmm/design-v1.md`（627 行）供 diff。
- 本文件**不改任何产品 / 文档 / 需求文件**；不 commit。仓 `HEAD = 667d33f`（干净树）。
- 证据标签：**【已核】** = 本次读了代码或 `.lst`；**【父级抽检】** = 父级已核、本次只做二次抽检；
  **【平台文档】** = 微软文档（不是本 PE 的证据）；**【待核】** = 明确没核，⛔ 不许当结论用。
- 锚：EA 或 `文件:符号`。`.c` 不出现（派生视图）。
- v2 新增一条**设计判据**（不是修辞）：**任何"等另一条 guest 执行流"的宿主等待都必须有上界，
  且超时必须是点名的结局**（`§2.4`）；任何"两条流共享的 guest 字"都必须落在被建模的同步原语里
  （`§1.7`）。v1 在这两处都只写了"按真锁建模"。

---

## 修订记录（review → 改了什么 → 新行号）

> 行号指**本文件 v2**。P0 行里的"旧 → 新"就是 v1 的错误写法与 v2 的替换；证据列给**可再校验**的锚。

| 复审条目 | 改了什么（旧 → 新） | 新行号 |
|---|---|---|
| **P0-1** 回调帧少 16 B | 旧：`esp = winmm_stack_top - 8` ⇒ 24 字节帧的末址 `top+16`，参数落在栈顶之外 → 新：`esp = top - 24`， 帧 = 4（返回地址）+ 5×4（参数）= **24**；参数偏移 `+0..+20`；`top` 16 字节对齐 ⇒ `esp % 16 == 8`（"调用方 16 对齐 + 5 参 stdcall"的自然形态）；返回校验 `esp == top`。证据：`aot_run.cpp:311-340` 的 `kFrame = 4+5*4`、`.lst` `0x4D5E40 fptc` 的 `retn 14h`（`0x4D5E4C`）与 5 个 `dword ptr 8/0Ch/10h/14h/18h` 参数槽。 | L254 |
| **P0-2** Clock 原子化只做一半 | 旧：`frozen_`/`paused_100ns_` 两个 `atomic` + relaxed，读侧 `freeze_start_100ns_` 仍裸读 → 新：**seqlock**（`seq_` 奇偶 + acquire/release；负载字段也是 `atomic`（relaxed），避免 C++ 数据竞争 UB），读侧一次取 `(frozen, start, paused)` 快照；⛔ 不做"裸读快路径"（那会把竞争引回来）。并补"暂停期 winmm 不得起新回调"的判据与 `inflight` 读数。证据：`clock.h:27-30`（先写 `frozen_` 再写 `freeze_start_`）、`:33-38`、`:55-60`（冻结分支读 start）。 | L561 |
| **P0-3** 原子性 / TSO 未建模 | 旧：把 guest 数据竞争整体归"真机语义"，未提 `lock`/`Interlocked*` → 新：新增 `§1.7`，**明确二选一取 (b)**：不建模 TSO/原子 RMW，改为**四重限制**（C1 静态闭包扫描 / C2 运行期硬闸 / C3 `--winmm-atomic-audit` 地址交集审计 / C4 共享字必须落在 CS 里）+ 判据；`§9` 列显式偏差。证据：`insn.h:170`（`lock` 只解码）、`decode.cpp:366`、`exec_integer.cpp:414-427`（普通 RMW）、`kernel32_error_tls.cpp:185-220`（rd32+wr32）、`thread-model-feasibility.md:29,260-273`。 | L352 |
| **P0-4** Peek 的泵其实是 5 ms 阻塞 | 旧：`PeekMessage` 复用 `host_event_pump_`（`aot_main.cpp:1548` 装的是 `pumpHostEvents(5)`）→ 新：`HostEventPump` 签名加 `wait_ms`（`Get=5` / `Peek`/`Wait=0`），Peek/Wait 的泵用 `GuestToken::YieldGuard` 包住；限频状态放 `WindowManager`（`steady_clock`，4 ms **【待核】**）。证据：`aot_main.cpp:1548-1549`、`host_window.cpp:197-208`（`get` 已有 `YieldGuard`）、`user32_window.cpp:565-588`（Peek 无 Guard）、`present_sdl.h:102`（`pumpHostEvents(int wait_ms)` 已存在）。 | L701 |
| **P0-5** per-X86 进程级状态按份拷贝 | 旧：只清 `timers/callback/last_error/...` + 只把 `next_pseudo_thread_id` 收归 → 新：新增 `X86::proc`（`ProcessState`，非拥有）收 `va_cursor/va_limit/next_guest_thread_id`；timer id 由**服务**发号；`thread_handle` 确认为**伪句柄常量** `0xFFFFFFFE`（Win32 文档行为，按调用线程解释）而不是逐线程发不同值，真正要修的是 `thread_id`/`TEB.UniqueThread`。证据：`x86.h:168-169`、`:182`、`:151`、`:153`、`aot_host.cpp:280-282`、`kernel32_time.cpp:289`、`kernel32_error_tls.cpp:166-170`、`kernel32_sync.cpp:1183-1184`。 | L141 |
| **P0-6** 硬闸漏宿主 UI 入口 | 旧：只给 user32 队列/窗口加 `requireMainGuestThread`；`MessageBox`/AGERC/`SetCursorPos` 仍只判 `cpu.audio->onFeederThread()`；`cpu.windows == nullptr` 时 Peek 裸解引用 → 新：统一前置 `guestThreadGate(cpu, api)`（含入参 `windows != nullptr`），**按调用类**定动作（A 类队列/窗口/GPU/字体 ⇒ 响亮停；B 类模态/光标 ⇒ winmm 停、audio feeder 保留既有降级）。证据：`user32_window.cpp:565-604`（无 null 检查）、`user32_menu.cpp:228-232`、`kernel32_agerc.cpp:310`、`user32_input.cpp:144`、`host_window.h:106-140`。 | L528 |
| **P0-7** `releaseAll` 前没取令牌 | 旧：只写"join 用 `YieldGuard` 包住"→ 新：照 `joinFeeder` 的**三段式**：`!heldByCurrentThread()` 先 `acquire()` → `releaseAll(cpu_, 主 id)` → `release()`；再 `YieldGuard` 包 join；并加"令牌违规必须 0"的守卫。证据：`audio.cpp:1451-1466`、`kernel32_sync.cpp:1369-1384`、`guest_token.h` 的 `YieldGuard` 语义（未持有时无操作）。 | L327 |
| **P1-1** TEB+0x2C 仍指主 TLS 数组 | 旧：只改 `ExceptionList/StackBase/StackLimit/Self/UniqueThread` → 新：`GuestLayout::winmm_tls_array`（一页，零初始化），`TEB+0x2C` 指它；槽位位图从"跟着数组页"（`array_ea+0x100`）收归 `ProcessState::tls_bitmap_ea`（否则两条流的槽号空间分裂）；`GetCurrentThread` 返回伪句柄（语义按调用线程）。证据：`kernel32_error_tls.cpp:53-67,119-150,170`、`image.h:140`。 | L499 |
| **P1-2** DispatchStats 合并自相矛盾 | 旧：§2.1 说合并、§7.3 说"不含 winmm"，且只写 `lookups/hits/misses` → 新：**定案合并**，并在 winmm 线程上取 `g_stats`（`thread_local`），累计 `lookups/hits/misses/lift_dyn_lookups/lift_dyn_misses` 与 `max_probes` 取 max；§7.3 同口径。证据：`aot_dispatch.cpp:155,341-365,368-372`、`aot_feeder.cpp:66-68`。 | L411 |
| **P1-3** `liftDynCalls` 改 thread_local 更难聚合 | 旧：选"改 `thread_local` 再按窗口聚合"但没聚合实现 → 新：**保留全局 atomic**（`lift_abi.cpp:974-975` 已是 `atomic`），窗口 profile 读数含 winmm 记为**已知偏差**（读数不进判据）。证据：`lift_abi.cpp:974-988`、`aot_host.cpp:1400,1458-1459`、`lift_abi.h:230-234`。 | L432 |
| **P1-4** 多轮 run / 析构没有收口 | 旧：`Runner::prepare` 只允许一次、收口只 `stop()` → 新：`prepare` 幂等 + **per-run `reset()`**（`seh_`/`calls_`/`insns`/`fires`/stats 累计）；`stop()` 幂等、`~AotHost` 也调；线程每轮重建、跨轮不 joinable。证据：`aot_run.cpp:468-470`（多轮）、`std::thread` 析构 `terminate`。 | L300 |
| **P1-5** Pause 锁环只有 5 s warn | 旧：等待 >5 s 打 warn、不改语义 → 新：**裁决 = 不选"忠实死锁"**；kill 等待上界 `5 s` ⇒ 返回 12 + 计数 + 点名诊断（写进未做）；`stop()` join 上界 `10 s` ⇒ 完整诊断 + `_Exit(6)`（新退出码）。证据：`kernel32_sync.cpp` 的 kill 等待是新加的；report §4.3/§7 #9。 | L474 |
| **P1-6** winmm guest thread id 没发号规则 | 旧：`winmm_cpu_.shim.thread_id = 新的 guest 线程 id`（没说哪来）→ 新：`ProcessState::allocGuestThreadId()` 唯一发号；`TEB.UniqueThread` / `shim.thread_id` / `GetCurrentThreadId` 三处同值；与 `CreateThread`、音频 feeder 共用同一发号器。证据：`x86.h:148-151`、`kernel32_sync.cpp:1183-1184`。 | L159 |
| **P1-7** GPR / eflags 初值没规则 | 旧：只设 `esp/eip` 与 5 个栈参数（其余从主 `cpu_` 拷来）→ 新：每次回调入口显式设 8 GPR = 0、`eflags = 0x202`、`fpu.reset()`、`xmm=0`、`mxcsr=0x1F80`，并写进 `winmm-second-context` 断言。证据：report §6.4 #4、`x86.h:204-211`（`eflags` 缺省 `0x202`）、`audio.cpp:1556`。 | L254 |
| **P1-8** "回调写 boot 内存主线程看不到"是假判据 | 旧：`winmm-guest-context` 用"主线程看不到回调写"当红判据（永远为假）→ 新：改成**正向**断言"回调写 boot 内存 ⇒ 主线程**看得到**"（共享内存），第二上下文的证据改用 `fs_base/esp/thread_id/参数帧`。证据：`GuestMemory` 由 `cpu.mem` 共享（§1.2 #1）。 | L828 |
| **P1-9** "pure 夹具"没有落点 | 旧：把上下文/CS/SEH 三条都写"pure 夹具"但现有夹具全走 `Machine` → 新：定义 `WinmmRunner` 接口 + 三种实现（`AotWinmmRunner` / `FakeRunner` / `ShimOnlyRunner`），逐条指定档与 fixture；不能纯就**降 assets 子进程**（`LIFT_SKIP(77)`），⛔ 不许"只测服务"冒充上下文。证据：`tests/fixture.h`（`lift::Machine`）、`tests/timer_ext.cpp`、`tests/aot_*` 的子进程形状。 | L828 |
| **P1-10** REIGN/FELLOW"必须不变"与"允许变化"矛盾 | 旧：一行里既写"逐位相同"又写"变了先归因" → 新：指纹拆两栏：**必须不变**（`exit` / `stop` 名 / `table misses` / `region` 三元组 / `token violations=0`）与**允许记录**（`frames` / `stop eip` / `synthetic` 计数 / `lookups/hits` / `tokenwait`），变了必须打印对照并归因。 | L812 |
| **P1-11** 节点拆分违反"一单类失效" + 父错 | 旧：1 个跨组容器 + 4 子单（#1/#4 各塞 3–4 类），父挂"lift 层·语义与覆盖"（该单明写不收 shim 内部语义）→ 新：**不设跨组容器**；7 个子单各收一类失效，父按"改哪一层/判据红在哪"分别挂音频侧 / 共用 runtime 并发 / 输入与窗口 / lift 语义 / 工具文档。证据：父单 `01M7JHSEKXW8KAKB6K2RS645M7.md:20-23`、顶层容器 `01M7JHSCSEX4Q58YPY462RNJQW.md:24-28`。 | L885 |
| **P1-12** 文档同步清单漏三份 | 旧：7 份 → 新：补 `README.md` §2.5、`docs/03-emulator/external-docs.md` 偏离 #8、`audio-implementation.md:278-281`，并把"TSO 未建模 / TLS 边界"一并写进去。证据：`external-docs.md:59`、`README.md:107-148`、`audio-implementation.md:278-281`。 | L993 |
| **P1-13** `ownsCpu=false` 拒批 vs "GuestCallStack 已备" | 旧：§2.6 说 D3D/GPU/字体一律拒批，§9 #11 又说重入"已备" → 新：**裁决 = 回调链不允许 host→guest 重入到 D3D/GPU/字体/窗口**，碰到即响亮停；删掉"已备"表述。证据：`aot_host.h:497`、`d3d9.cpp:110-119`、`ddraw_surface.cpp:110-112`、`d3dx9_sprite.cpp:199-200`。 | L528 |
| **P2-1** 删了 ② 但主循环仍按名识别 timer EA | 旧：只删 `pumpSyntheticEas` ② 与主循环 ⑤ → 新：同时删 `aot_run.cpp:872` 的 `kTimerCallbackReturnEa` 内联首判 + `:236-239` 的 `timer_firing` 分支（死代码 + 误导）；形状守卫加这两条的禁用词。证据：`aot_run.cpp:872,236-239`。 | L631 |
| **P2-2** §2.8 实际 10 条 | 旧：10 行 → 新：**15 条**（新增进程级标量、TLS、原子硬闸、per-run reset、thread id 三处一致等）。 | L607 |
| **P2-3** periodic 在 Running 中被 kill 没写 | 旧：只写"删 pending + 条件等待" → 新：状态机补 `Running+Cancelled`：回调返回后**不续约**、kill 等待后返回 0；`winmm-timer-service` 测 periodic ≥2 且 kill 后 0 次。 | L225 |
| **P2-4** `stop()` 在读数之后 | 旧：收口末尾 `winmm_.stop()`（在 `r.ea` 之后）→ 新：插在 `clearGuestFaultSite()` 之后、`r.ea` 之前（`aot_run.cpp:1235/1248`），先停再读数。 | L325 |
| **P2-5** `--trace-shims` 跨线程 | 旧：未提 → 新：winmm 线程实际启动时与 `--trace-shims` 互斥 ⇒ **响亮停**（点名），并写进未做。证据：`shims.cpp:694-698`（多次 `fprintf` 同一 `FILE*`）、`thread-model-feasibility.md:339`。 | L625 |
| **P2-6** 摘要没有 winmm 的 SEH 计数 | 旧：只合并 `DispatchStats` → 新：收口把 `winmm_seh_` 的 `raise/handler/unhandled` 并入 `synthetic:` 行（单列 `winmm-seh=` 三格，⛔ 不与主线程相加成假总数）。证据：`aot_host.cpp:686-691`。 | L441 |
| **P2-7** 形状守卫扫描会撞注释 | 旧：只列禁用标识符 → 新：扫描规则写清：先剥注释/字符串、只查代码 token；给允许名白名单（①/③ 的 `kContinuationEa` / `kSehDispatchEa` / `kSehHandlerReturnEa`）。证据：`aot_run.cpp:168,1122` 的注释里就有 `pumpHostEvents`。 | L653 |

---

## 0. 摘要与推荐

**推荐方案 = (a) 完整第二 guest 上下文（专用 winmm 线程）**，分件如下（v2 在每件后标出与 v1 的差别）：

1. **定时器表搬出 guest 状态**：新的宿主对象 `WinmmTimerService`（`runtime/winmm_timers.*`）拥有
   定时器表 / 线程 / 条件变量 / `TIME_KILL_SYNCHRONOUS` 等待；它**不再**放在 `X86::shim.timers`。
   v2：id 由服务自己发号（`next_timer_id` 不再从 `shim` 拿），服务有 per-run `reset()` 与 `inflight()` 读数。
2. **第二 `X86`**：`AotHost` 为 winmm 线程建一份私有 `X86`（自己的 guest 栈 + TEB + TLS 数组 +
   `thread_id` + `Seh` + `GuestCallStack`），`TimeProc` **在这份上下文里、在这条宿主线程上**执行。
   v2：新增进程级 `ProcessState`（`va_cursor/va_limit/next_guest_thread_id`），第二上下文**共享**它。
3. **block boundary 只留 dispatch**：删 `fireDueTimer`、删 `pumpSyntheticEas` ②、删主循环 ⑤ 与
   `presenter_.pumpHostEvents()`；**保留** ①（GuestCallStack 续延）与 ③（SEH 派发）。
   v2：同时删 ② 在主循环里的**残留首判**（`aot_run.cpp:872`）与 `timer_firing` 分支（`:236-239`）。
4. **宿主事件泵搬进消息泵**：`PeekMessageA` / `GetMessageA` 里泵（`DispatchMessageA` 只派发），
   外加 Present 路径。v2：泵带 `wait_ms`（Get=5 / Peek=0），Peek 的泵包 `YieldGuard` 且**限频**。
5. **`TIME_KILL_SYNCHRONOUS` 按真锁语义建模**：kill 等待在飞回调结束；等待前 `YieldGuard`。
   v2：等待有 **5 s 上界**，超时是点名的 12（见 §2.4 的裁决）。
6. **CS 跨线程真阻塞**：`CriticalSectionTable` 已是"guest 字段账本 + 宿主 `recursive_mutex`"；
   本轮只要求两条 guest 执行流的 `thread_id` 不同。
7. **（v2 新增）原子性 / TSO 的边界必须显式**：本线**不建模** guest 原子 RMW / TSO，因此可执行
   回调链**必须**满足 §1.7 的四重限制（静态闭包、运行期硬闸、地址交集审计、共享字必须落在 CS 里）。

**v2 相对 v1 的结论变化（只列会改变实现动作的）**

- 回调帧从 `top-8` 改为 `top-24`（v1 会把 5 个参数写到栈外）。
- `Clock` 从"两个 atomic"改为 **seqlock**（v1 的读侧仍可能读到 `freeze_start_ == 0` ⇒ 定时器集体到期）。
- `ProcessState` 是**新对象**（v1 没有，`va_cursor` 会双份 bump）。
- `HostEventPump` 的签名**变了**（v1 无法区分 Get 的 5 ms 与 Peek 的 0）。
- 每个"等另一条流"的等待都有上界（v1 只有 warn）。
- 守卫的档与 fixture 逐条写死（v1 的 "pure 夹具" 没有落点）。

**硬前置（2026-12-03 部分已落）**：`SCOPE.md:25` 已从「guest 单线程 + 伪线程…音频是唯一例外」
改成 **「主线程 + 音频真 feeder/mixer；guest `CreateThread` 仍是伪线程」**（音频真线程 2026-11-07 已落地）；
但**这一行还没有承认 winmm 的第二条 guest 执行流** ⇒ winmm 线程落地时仍需再改 SCOPE（承认 guest 层第二线程与并发）。
`SCOPE.md:67-69`（「不做：线程体执行 / 定时器队列的线程语义」）同理。`docs/03-emulator/contracts-win32.md:157`
把 `timeSetEvent` 的回调语义排除在 L1 合同外，也要一起改口径（完整清单见 §10）。

---

## 1. winmm 线程模型

### 1.1 组件与所有权【已核：现状锚点】

| 组件 | 落点 | 拥有 | 说明 |
|---|---|---|---|
| `WinmmTimerService` | 新 `runtime/winmm_timers.{h,cpp}` | `AotHost`（成员） | 表 + 条件变量 + 宿主线程 + kill 同步 + id 发号；**不含 guest 语义** |
| winmm `X86` / 栈 / TEB / TLS 数组 / `Seh` / `GuestCallStack` | `AotHost`（新成员） | `AotHost` | `TimeProc` 的执行上下文 |
| `ProcessState`（v2 新） | `runtime/process_state.h`，`AotHost` 与 `Machine` 各拥有一个 | 拥有者 | 进程级标量：`va_cursor` / `va_limit` / `next_guest_thread_id` |
| `X86::winmm`（新指针） | `runtime/x86.h` 的 `X86` | 非拥有 | shim 找服务；`nullptr` ⇒ 走 Machine 的旧协作式（仅夹具） |
| `X86::seh`（新指针） | 同上 | 非拥有 | **每 guest 线程一份 `Seh`**；见 §2.5 |
| `X86::proc`（v2 新指针） | 同上 | 非拥有 | 进程级标量视图；`nullptr` ⇒ 退回本 `X86` 自己的字段（仅夹具） |
| `X86::guest_thread_is_main`（新 bool） | 同上 | — | 主线程专属对象（`WindowManager` / presenter / GPU / 字体）的硬闸 |

**事实依据（v1 设计时的现状；P6 已于 2026-12-03 删除旧路径）**：
- 旧定时器住在 guest 状态里：`runtime/x86.h:116` `GuestTimer`、`:181` `ShimState::timers`、
  `:183` `timer_firing`、`:114` `kTimerCallbackReturnEa`（`GuestTimer`/`timers`/`timer_firing` 已删；
  `kTimerCallbackReturnEa` 只留 AOT runner）。
- 触发点是块边界：`aot/aot_run.cpp:279` `AotHost::fireDueTimer`；主循环条件在 `:960`；
  节流变量在 `:952-980`（`next_timer_check` / `timer_due_hint` / `timer_now_hint`）、`earliestTimerDue`。
- 回调返回点的现场保存 / 恢复在 `aot/aot_run.cpp:177-207`（`pumpSyntheticEas` ②）；
  `TimerSavedRegs` 在 `runtime/x86.h:133`。
- shim 是「协作式」：`shims/kernel32_time.cpp:259` `shimTimeSetEvent` 往 `cpu.shim.timers` push、
  `:303` `shimTimeKillEvent` 从 vector erase；文件头 `:29-33` 自己写明差别。
- 音频已经给出了「第二 guest 上下文」的**可执行范例**：`runtime/audio.cpp:1521` `audio_cpu_ = *cpu_`、
  `:1553` `calls=&audio_calls_`、`:1556` `thread_id`、`:1585-1612` 独立 TEB（`fs_base = feeder_teb`）、
  `:1490-1508` 独立 1 MiB 栈；线程体 `:1646` `feederThreadMain`；停机 `:1444` `joinFeeder`（含
  `cs_table->releaseAll` 与 `GuestToken::YieldGuard`）。
- 派发表**已经**是线程安全的：`aot/aot_dispatch.cpp:132` `std::once_flag` + `:155` `thread_local DispatchStats`
  + `:177` `thread_local` memo；`lift_dyn` 的全局只有 `lift_abi.cpp:967` `liftDynLookup`（运行期只写一次）
  与 `:974-975` `liftDynCountOn` / `liftDynCalls`（**已是 `std::atomic`**）。

### 1.2 第二 guest 上下文怎么造【设计】

照 `AudioEngine::setupFeederContext` 的**逐项清单**（`audio.cpp:1482-1617`），差异只在「谁触发」与「不碰音频」：

1. **复制共享面**：`winmm_cpu_ = *cpu_`（同一 `mem / heap / handles / clock / shims / vfs / com /
   cs_table / host / proc`）。★ 这些指针**必须共享**：guest 指针跨线程（`report §4.1` 也证明回调只用
   `dwUser` 的对象指针）。
2. **清掉线程私有的、但会被 copy 带过来的状态**（音频在同一函数里逐条做了，缺一条就是静默串线）：
   `shim.callback = {}`、`shim.timers.clear()`、`shim.timer_firing=false`、`shim.last_error=0`、
   `shim.frame_dump.clear()`、`shim.max_frames=0`、`insns=0`、`running=true`、`stop_why=nullptr`、
   `stop_kind=None`、`fpu.reset()`、`memset(xmm)`、`mxcsr=0x1F80`、`seh_guest_boundary_=0`、
   **v2 新增**：8 个 GPR = 0 与 `eflags = 0x202`（见 §1.5）、`last_eip/last_mnemonic/last_flags/last_count`
   若存在也清（诊断环指向本线程）。
   ★★ **`host_call_depth = {}`**：I6 探针（`runtime/lift_abi.cpp:200` `lift_tick`）用
   `cpu.host_call_depth.base/limit_addr` 做「宿主栈深度」判定；这份字段是**主线程的宿主栈水位**，
   复制给 winmm 线程后，`base - winmm 的宿主帧` 会变成巨大值 ⇒ **误报越限 ⇒ `_Exit(70)`**。
   音频是靠在 `aot_run.cpp:396-401` 的「先清、begin 之后再装」时序避开这件事的；winmm 是**运行中懒启动**，
   必须自己显式清零（否则这是一个**只在真正 arm 定时器时**才出现的假故障）。
3. **进程级状态（v2 新增，P0-5）**：下面三行必须收归进程级（外加 #5 的 `tls_bitmap_ea`），`thread_handle` 必须保持伪句柄常量（每行都给"缺了会怎样"）：

   | 字段 | 旧落点 | 新落点 | 缺了会怎样 |
   |---|---|---|---|
   | `va_cursor` / `va_limit` | `ShimState`（`x86.h:168-169`，初值 `aot_host.cpp:280-282`） | `ProcessState`（`X86::proc` 非拥有指针） | 两份副本各自从同一地址 bump ⇒ 第二、三次 `VirtualAlloc` 返回**重叠地址** |
   | `next_pseudo_thread_id` | `ShimState`（`x86.h:151`，`CreateThread` 发号 `kernel32_sync.cpp:1183`） | `ProcessState::next_guest_thread_id`（唯一发号器） | 伪线程 / 音频 feeder / winmm 三处可能拿到**同一个 guest 可见 id** |
   | `next_timer_id` | `ShimState`（`x86.h:182`，`kernel32_time.cpp:289`） | `WinmmTimerService`（服务单例） | 主线程与 winmm 副本各发一份 ⇒ **同 id 两个 timer** |
   | `thread_handle` | `ShimState`（`x86.h:153`，常量 `0xFFFFFFFE`） | **保持伪句柄常量**（⛔ 不逐线程发不同值） | 见下 ★ |

   ★ **`thread_handle` 的处置与 v1 的复审意见不同，必须先说清**：Win32 的 `GetCurrentThread()`
   返回的**就是**伪句柄 `(HANDLE)-2`，它的含义按**调用线程**解释；因此"每线程一个不同的
   `thread_handle`"反而是错的。今天真正会错的是把它当**线程身份**用：`shim.thread_id` 才是身份，
   `kernel32_sync.cpp:1040/1146/1216/1245/1270` 用 `cpu.shim.thread_handle` 做 `is_current` 判据
   —— 这一条在 winmm 副本里**同值即正确**（伪句柄按调用线程解释）。⇒ v2 的动作是：
   `thread_handle` 留在 `ShimState`（不改落点）、加一行头注说明它是伪句柄常量；
   **`thread_id` / `TEB.UniqueThread` / `GetCurrentThreadId` 三处必须同值且来自 §1.2 #4 的发号器**。
   判据：`winmm-second-context` 断言 `GetCurrentThread() == 0xFFFFFFFE` **且**
   `GetCurrentThreadId() == winmm 的 id != 主 id`（P1-6）。
4. **换 thread 身份**：`winmm_cpu_.shim.thread_id = proc->allocGuestThreadId()`。
   发号口径：`ProcessState::allocGuestThreadId()` 从 `0x1008` 起 `+4`（与今天 `CreateThread` 同一起点），
   `CreateThread` / 音频 feeder / winmm 三条创建路径**都走它**；`TEB+0x24 UniqueThread`（`image.cpp:438` 的口径）写同一个值。
   `winmm_cpu_.guest_thread_is_main = false`。
5. **换栈 / 换 TEB**：`fs_base = winmm_teb`；TEB 先整页从主 TEB 拷、然后改
   `ExceptionList=0xFFFFFFFF`、`StackBase/StackLimit`、`Self`、`UniqueThread`、**`+0x2C`（TLS 数组）**（v2 新增，
   P1-1）。TLS 数组 = 新页 `winmm_tls_array`（零初始化）。⚠ **位图必须同时搬家**：今天的
   `tlsBitmapEa()` 用 `array_ea + kTlsBookOff(0x100)`（`kernel32_error_tls.cpp:65-75`）⇒ 位图
   长在**数组页里**。若只给 winmm 换数组页，`TlsAlloc` 会从 winmm 自己的页里发槽号 ⇒ 两条流的
   槽号空间分裂。v2：`ProcessState::tls_bitmap_ea`（装配期 = 主 `layout.tls_array_ea + 0x100`），
   `TlsAlloc/TlsFree` 读它；`TlsGetValue/SetValue` 仍按 `TEB+0x2C` 的**本线程**数组。
   逐字照 `audio.cpp:1601-1611` 的形状。`esp` 每次回调从
   `winmm_stack_top` 重新起（见 §1.5）。
6. **换回调栈 / SEH 状态机**：`winmm_cpu_.calls = &winmm_calls_`（新 `GuestCallStack`）、
   `winmm_cpu_.seh = &winmm_seh_`（新 `Seh`）。⚠ 今天 `RaiseException` / `RtlUnwind` 走
   `host->seh()`（`shims/kernel32_bootstrap.cpp:1034` / `:1052`），也就是**主线程那台状态机**；
   v2 必须改成 `sehOf(cpu)`（`cpu.seh ? *cpu.seh : host->seh()`），否则 §2.5 的串线。
7. **主线程专属对象**：`winmm_cpu_.windows = nullptr`（`WindowManager` 按 `host_window.h:106-140` 是
   主线程独占）+ `guest_thread_is_main=false`，并在**所有宿主 UI 入口**加统一前置（§2.6）。
   `presenter` / `gpuRaster` / `fonts` 同理：`HostServices::ownsCpu`（`runtime/host_services.h` 末）已经
   是现成的「这份 `X86` 是不是本宿主的主 cpu」判据（`AotHost::ownsCpu` = `&cpu == &cpu_`，`aot_host.h:497`），
   第二上下文一律 `false` ⇒ 走拒批（拒批 = 响亮停，见 §2.6 的 A 类）。

**GuestLayout 需要三个新字段【设计，地址待 region-layout 绿为准】**：`winmm_teb`（一页）、
`winmm_tls_array`（一页，v2 新增）、`winmm_stack_top/size`（1 MiB）。可用区间：
`0x7FFD7000` 一页（`0x7FFD6000` = feeder TEB）——TEB 与 TLS 两页可放 `0x7FFD7000` / `0x7FFD8000`；
栈用 `[0x006F0000, 0x007F0000)`（主镜像保守末 `0x0066F000` 与 heap base `0x00800000` 之间；
具体值以 `tests/region_layout.cpp` 的 ①/②/④ 不变量绿为准）。**必须同改**：
`tests/region_layout.cpp`（`regionsOf()` 加三条、feeder 间隔判据之外再加 winmm 栈与主栈 / feeder 栈 /
TEB / TLS 的间隔）+ `AotHost::loadAgercModule` 的冲突表 `addRange(...)`（`aot_host.cpp:343-350` 那一段
要把新栈 / TEB / TLS 算进"已用区间"，否则 AGERC 可能换基址到 winmm 栈上）。

### 1.3 定时器表归谁、长什么样【设计】

`WinmmTimerService`（不依赖 `X86`/guest）：

```
struct TimerFire { uint32_t id, proc, user, resolution, period_ms; bool oneshot; };
class WinmmTimerService {
  bool configure(Runner* r, Clock* c, std::string* err);   // 装配期：不给布局 / 不给 runner 就拒绝启动
  void reset();                                           // ★ 每轮 run：清表 / 计数 / 统计（P1-4）；
                                                          //   前一轮的线程必须已 join（否则先 stop()）
  // Runner 由 AotHost 实现：
  //   prepare(err) —— 在**调用方线程**（持令牌）做上下文装配 / 栈+TEB+TLS 提交（幂等，可每轮重入）
  //   run(fire, err) —— 在**服务线程**上跑一次 guest TimeProc
  uint32_t setEvent(delay_ms, resolution, proc, user, event); // 失败 ⇒ 0（文档）
  uint32_t killEvent(id);                                     // 0 / 11 / 12（12 = 服务停 / 等待超时）
  bool startIfNeeded(std::string* err);                       // 首次 arm 时起线程（见 §1.6）
  void stop();                                                // 取消所有 + 等在飞 + join（有界，见 §2.4）
  uint64_t fires() const; uint32_t inflight() const;          // ★ v2：暂停 / sample 的读数
  bool failed(std::string* why) const;
};
```

- 表项：`id / due_100ns（Clock 域）/ period / proc / user / resolution / oneshot / kill_synchronous /
  state ∈ {Pending,Running} / cancel_requested`。**v2 新增 `cancel_requested`**（P2-3）。
- **id 发号（P0-5）**：服务内 `next_id_`（`1` 起），`setEvent` 成功才自增；旧 `shim.next_timer_id`
  只服务 `Machine` 的协作式路径（AOT 恒不读，见 §3.4）。
- **写者只有两类**：服务线程（到期 / 续约 / 删除）与 `setEvent/killEvent`（调用方线程）；所有写都在服务 `mutex_` 里，
  且**调用 runner 时绝不持这把锁**（否则回调里再 setEvent/kill 就自锁）。
- `due` 用 `Clock::now100ns()`（墙钟，与 `timeGetTime` 同一份；`runtime/clock.h`）。**不**新建时间源。
- 计时粒度：`uResolution` 只记录、不建模（report §6.4 #7 已把这条列为已知偏差）；
  `timeBeginPeriod/timeEndPeriod` 维持「恒返回 0、什么也不改」（`kernel32_time.cpp:235/241`）。
- **一个服务线程一次只跑一个回调**（回调是同步调用）。本作同一时刻只有一个 winmm 定时器
  （report §1.4：one-shot、懒续约），所以这不影响本作；但要写进「未做」（真 winmm 多个 timer 可能并发，
  【平台文档】/【待核】）。
- **周期 timer 的状态机（v2，P2-3）**：到期 ⇒ `state=Running`；回调返回后若 `cancel_requested`
  为真 ⇒ **删记录、不续约**；否则 `due += period`、`state=Pending`。`killEvent` 对
  `state=Running` 的周期项：置 `cancel_requested=true`，若带 `TIME_KILL_SYNCHRONOUS` 则等回调返回
  （等完记录已被回调收尾删掉 ⇒ 返回 0），否则立即返回 0（记录留到回调收尾删）。
  ⛔ 不允许"回调返回后因 `due` 已过期而立刻再触发一次"——那会让 kill 看起来无效。

### 1.4 shim 如何跨线程登记 / 删除【设计】

`shims/kernel32_time.cpp` 的三处改法：

- `shimTimeSetEvent`：参数校验**逐字保留**（`proc==0 || delay==0 ⇒ 0`；未知位 ⇒ 0；
  `TIME_CALLBACK_EVENT_SET/PULSE` 不支持 ⇒ 0，`:279-287`）。之后：
  - `cpu.winmm == nullptr` ⇒ **响亮停**（`shimAbort`；旧 vector 已随非 AOT 路径删除，见 §3.4）；
  - 否则 `cpu.winmm->setEvent(...)`。首次调用会 `startIfNeeded()`（在**调用方线程**上做上下文装配与
    栈/TEB/TLS 提交，这样内存账本的写发生在持令牌的 shim 里；线程本身随后启动）。
  - v2：`shim.timeSetEvent` 之前先跑 `--trace-shims` 互斥检查（`§2.8 #15`）：真线程将启动且 trace
    打开 ⇒ 响亮停（`stop_why` 点名），⛔ 不许产生不可复现的 trace。
- `shimTimeKillEvent`：
  - 删 pending；若该 id 正在 `Running` 且它 arm 时带 `TIME_KILL_SYNCHRONOUS(0x100)` ⇒ **等待回调结束**
    （条件变量 + **上界**，见 §2.4）。**等待前必须 `GuestToken::YieldGuard`**：`ShimRegistry::invokePrepared`
    在整个 `fn` 期间持令牌（`runtime/shims.cpp:659` `GuestToken::Guard shim_token`），持令牌等回调 =
    回调若在 shim 里等令牌 ⇒ 死锁。这与 `CriticalSectionTable::enter` 的既有做法一致
    （`kernel32_sync.cpp:1344-1349`）。
  - 若调用方**就是** winmm 线程（回调内 kill 自己 / 别的 timer）⇒ 不等待（trivially not running）。
  - 未知 id ⇒ 11（保留）；服务已停机 / 失败 / 等待超时 ⇒ 12 + 一行 warn（**文档化偏差**：真机会一直等）。
- **one-shot 的 id 生命周期**：到期时先把它标 `Running`（**保留记录**，供同步 kill 找到），回调返回后
  **删除**记录。这样「回调已清 `[+0xC0]`、主线程再 kill」不会误命中；「kill 在飞」能真正等到。
  与旧实现（先 erase 再触发，`aot_run.cpp:296`）的差别正是 `TIME_KILL_SYNCHRONOUS` 需要的那一格。

### 1.5 TimeProc 在哪跑、怎么铺帧【设计】（P0-1 / P1-7）

- 服务线程拿到一个到期项 ⇒ 调 `Runner::run(fire, err)`，后者在 **winmm `X86`** 上执行：

```
// 帧形状（v1 的 top-8 是错的：5 参 stdcall = 返回地址 4 + 参数 20 = 24 字节）
// 证据：aot_run.cpp:311-340 的 kFrame = 4 + 5*4；.lst 0x4D5E40 fptc 的 retn 14h（0x4D5E4C）
//       + fptc 头部的参数槽声明 dword ptr 8/0Ch/10h/14h/18h（同一个 EA 0x4D5E40 的字段表）
esp = winmm_stack_top - 24;                 // top 页对齐（4 KiB ⇒ 16 字节对齐）
[esp +  0] = kTimerCallbackReturnEa         // = top-24，返回地址
[esp +  4] = id                             // uTimerID
[esp +  8] = 0                              // uMsg（文档：保留，不用）
[esp + 12] = user                           // dwUser
[esp + 16] = 0                              // dw1（保留）
[esp + 20] = 0                              // dw2（保留）
eip = proc;
```

  - **帧可写性检查**（与 `fireDueTimer` 的 `base < kFrame || !mem_.committed(...)` 同档）：
    `mem.committed(top - 24, 24)` 必须为真；否则**响亮失败**（`stop_why` 点名 `top`），
    ⛔ 不许"写进未提交区"（那会变成 guest fault 的 `_Exit(3)`，指向一个假现场）。
  - **16 字节对齐策略（v2 写死）**：`winmm_stack_top` 由页对齐的 `base+size` 给出 ⇒ `top % 16 == 0`；
    `esp = top-24` ⇒ `esp % 16 == 8`。这正是"调用方保持 16 字节对齐、压 20 字节参数 + `call` 压 4 字节返回地址"
    之后**被调函数入口**看到的形态（`esp ≡ 8 (mod 16)`）；MSVC 的 SSE 对齐假设就是这个形状。
    ⛔ 不要"先 `and esp,-16` 再减 24"——那会让 `retn 14h` 弹回一个不等于 `top` 的地址。
  - **返回校验**：`retn 14h` 弹 20 字节 + 返回地址 4 字节 ⇒ `esp` 必须**恰好等于 `winmm_stack_top`**；
    不齐 ⇒ **响亮失败**（`stop_why` 点名 `esp` 与差值），⛔ 不继续。
  - **寄存器初值（P1-7）**：每次 `run` 进入回调前显式设 `eax=ebx=ecx=edx=esi=edi=ebp=0`、
    `eflags=0x202`（IF=1，与 `X86` 缺省 `x86.h:210` 同值）、`fpu.reset()`、`xmm=0`、`mxcsr=0x1F80`。
    理由：v1 让它们保持"最后一次 arm 时的主线程现场"——本作 `fptc` 只读 `[ebp+dwUser]` 所以看不见，
    但 report §6.4 #4 明确真机是**winmm 线程自己的寄存器**。入口值写进 `winmm-second-context` 的断言。
  - 进入「跑 guest 直到 `eip == return_ea`」的循环（形状照 `aot/aot_feeder.cpp:19` `runAotFeederGuest`，
    但它要**多认两个合成 EA**：`kContinuationEa` → `winmm_calls_.resume`、
    `kSehDispatchEa`/`kSehHandlerReturnEa` → `winmm_seh_.step`）。
  - 回调里 `EnterCriticalSection`（真机 0x4D4231）⇒ 走 `shimEnterCriticalSection` ⇒
    `CriticalSectionTable::enter(cpu, ea, winmm_thread_id, blocking=true)` ⇒ 主线程持锁时**真阻塞**；
    阻塞前 `YieldGuard` 让出令牌（已有，`kernel32_sync.cpp:1348`）。
  - 回调里再 `timeSetEvent`（0x4D5EBC 的防御分支）⇒ 同一个服务、同一个线程、可重入（服务锁不得在调用
    runner 时持有）。
  - 回调里 `timeKillEvent` 自己 ⇒ §1.4 的「调用方是 winmm 线程 ⇒ 不等」。
  - guest fault（访问未提交页等）⇒ `guestFault` 是进程级 `_Exit(3)`（`runtime/memory.h:65`），
    现场靠 `thread_local` 的 `GuestFaultSite`（`runtime/fault_state.cpp:17`）⇒ 装配时在这条线程
    `setGuestFaultSite(...)`（照 `aot_feeder.cpp:32-38`），⛔ 不共享主线程的现场。
  - **`%st`**：`TimeProc` 跑在自己的 `X86` 里，`%st = liftRegsView(winmm_cpu_)`；
    主线程寄存器**结构上**不可能被改（不再有「保存/恢复被打断寄存器」那一层）。

### 1.6 生命周期、多轮 run 与停机【设计】（P0-7 / P1-4 / P2-4）

- **`run()` 的顺序**：`guestToken().arm()` → `ensureDispatchTable()`（`aot_run.cpp:376`）
  → `audio_.begin()` → `winmm_.reset()`（v2：每轮清表 / 计数 / `stats` 累计）→ 主循环；
  winmm 的上下文 / 线程在**第一次 arm** 时才建 ⇒ 与音频的 `begin()` 无先后冲突。
- **懒启动**：第一次 `timeSetEvent` 才装配上下文 + 起线程。理由：REIGN / FELLOW / 大多数夹具**一次也不 arm**
  （report §6.1 的读数「`synthetic: 定时器回调=0`」），不值得为它们付 1 MiB guest 栈 + 一条线程；
  代价是「首次 arm 时在 shim 里提交内存」（音频 `setupFeederContext` 已经是同一形状的先例）。
  失败（布局缺 / 提交失败 / `std::thread` 构造失败）⇒ `setEvent` 返回 0（文档行为，**不是** hang：
  0x4D5ED5 `test eax,eax; jz 0x4D5EB0` ⇒ 立即 `NotifyEndOfStream`）+ 一行 warn + 记录 `start_refused`。
- **`Runner::prepare` 幂等（P1-4）**：上下文装配在**首次**调用时做（提交栈 / TEB / TLS 页、装
  `setGuestFaultSite`）；之后每轮只做 `reset()`。理由：`AotHost::run` 可被调多轮
  （`aot_run.cpp:468-470` 自己按轮重置 latch）。
- **per-run `reset()` 必须覆盖的清单**（少一条就是"第二轮带着第一轮的现场"）：

  | 对象 | 动作 | 不做的症状 |
  |---|---|---|
  | `winmm_seh_` | `reset()` | 第一轮的 SEH 帧 / 计数漏进第二轮摘要 |
  | `winmm_calls_` | `reset()` | 续延帧残留 ⇒ 第二轮 `resume` 拿错栈 |
  | `winmm_cpu_.insns` | `0` | `--max-insns` / 读数含上一轮 |
  | `fires()` / `inflight()` / 服务统计 | `0`（在服务锁里） | `synthetic:` 行跨轮累加 |
  | 定时器表 | `clear()` + `notify` | 第二轮启动就触发上一轮的 timer |
  | `winmm_cpu_` 的 GPR / `eflags` / `fpu` / `xmm` / `mxcsr` | §1.5 的初值 | 回调入口寄存器是上一轮的 |
  | 线程 | 若上一轮 join 过 ⇒ 本轮重新 `std::thread` | `std::thread` 析构 `joinable` ⇒ `terminate` |

- **停机**（`AotHost::run` 收口处；**v2 位置**：`aot_run.cpp:1235` 的 `clearGuestFaultSite()` 之后、
  `:1248` 的 `r.ea = cpu_.eip` **之前**，P2-4）：
  1. **三段式释放 CS（P0-7，照 `audio.cpp:1451-1466`）**：
     ```
     const bool held = guestToken().heldByCurrentThread();
     if (!held) guestToken().acquire();                 // releaseAll 会写 guest 可见 CS 字段 ⇒ 必须在令牌里
     cpu_.cs_table->releaseAll(cpu_, cpu_.shim.thread_id);
     if (!held) guestToken().release();
     ```
     不这么做：`releaseAll`（`kernel32_sync.cpp:1369-1384` 写 `OwningThread/RecursionCount`）会与
     winmm / audio 的 guest 字段写并发，`--assert-guest-token` 记违规；而且是"看起来能跑"的静默缝。
  2. `winmm_.stop()`：置停、删 pending、`notify_all`、**等在飞回调返回**、join；
     整个 join 用 `GuestToken::YieldGuard` 包住（主线程若持令牌等 join ⇒ 回调拿不到令牌跑不完）。
  3. **上界**：join 最多 `kStopJoinBoundMs = 10000`；超时 ⇒ 打印完整诊断（winmm 线程 id / 回调 EA /
     `esp` / 它可能等的 guest CS / 主线程持有的 CS 列表）+ `std::_Exit(6)`。
     退出码登记：`3` = guest fault、`4` = 宿主 fault（含 `lift_*` 自检）、`6` = winmm 停机超时（v2 新增）。
  4. 之后才 `audio_.end()`（`aot_run.cpp:1274`）与 `guestToken().disarm()`。
- **`~AotHost` 也必须 `winmm_.stop()`**（幂等）：`run()` 提前返回 / 控制层 quit / `_Exit` 之外的异常路径
  都能让线程处于 joinable ⇒ `std::thread` 析构会 `std::terminate`。
- **多线程停止 / 故障传播**：
  - `winmm_.failed()`（线程异常死亡 / 回调报错）在块边界像 `audio_.feederFailed()`（`aot_run.cpp:986`）
    一样**只读一次**，命中 ⇒ 停，并归到 **`Unimplemented` + detail 点名 winmm**（与音频同档），
    让「继续跑但定时器永远不响」不可能静默发生（⛔ 不归 `Stopped`：它不是正常结局）。
  - `start_refused` **不**停 run（只是 EOS 略早，函数仍能完成）；在收口 detail 里如实打
    `winmm: unavailable（…）`（一次性读数，⛔ 默认档不加行——除非真失败，那时它同时有一条 warn）。
  - 不新增「宿主簿记线程」冒充 winmm 线程（用户裁决 5）：线程存在与否由 `winmm_.started()` 直说。

### 1.7 guest 原子性 / TSO 未建模的边界【v2 新增 · P0-3】

**事实（全部已核）**

- `lock` 前缀**被解码、没被执行**：`decode.cpp:366` 写 `ins.lock`，`insn.h:170` 保存它，
  但 `exec_integer.cpp:414-427` 的 `Xadd`/`Cmpxchg` 是普通 `rd` → 算 → `wr`；AOT 侧同样
  （`lift_gen_emit.cpp:2444` 的 `emitCmpxchg` 等按单线程语义发射）。
- `Interlocked*` 是 shim，实现是普通 `rd32` + `wr32`（`kernel32_error_tls.cpp:185-220`，
  文件头还写着「单线程 guest ⇒ 普通读改写即等价」）。
- `thread-model-feasibility.md:29` 明确：**真并行 ⇒ 必须软模拟 x86 TSO**；`:260-273` 给出代价
  （每条 store release / 每条 load acquire / store buffer）；`audio-implementation.md:278-281` 说
  今天只有音频那条窄路径，且"若把更多 guest 代码放线程，才需要完整 TSO / 每线程 TEB-TLS"。
- `guest_token` 只串行 **shim 调用**，**不串行块内 guest 指令** ⇒ 它挡不住"主线程的 `lock` 指令"
  与"winmm 的 `Interlocked*` shim"这两条真并行路径。

**裁决（二选一，v2 取 (b)）**

- (a) 实现 atomic RMW + TSO：把 `lock` / `Interlocked*` 做成 `std::atomic_ref`（或按地址的小锁）并补
  store buffer 模拟。工作量 = `thread-model-feasibility.md` 说的"研究级"那一块，且**半做**（只做 RMW
  不做 TSO）会制造"原子了所以对了"的假信心。
- **(b) 不建模，但把"不许落进来"变成可执行判据**：本设计声明**本线不建模 guest 原子性 / TSO**，
  并把可执行回调链限制在 §1.7 的四重判据内。选 (b) 的理由：本作回调链是 O(1) 短活、只碰 CS 里的
  少量字段（report §2.3），代价与收益不对称；而"声明未做"本身不构成安全——必须配 C1–C4。

**四重限制（C1–C3 是"原子性"的判据；C4 是"共享字落点"的约束。这就是判据，⛔ 不是口号）**

- **C1（静态闭包，实现期必做的一次机械扫描）**：从 `fptc`（`0x4D5E40`）出发的**可达 EA 集合**
  （`.lst` 的直接 `call` / `jmp sub_*` 闭包 + 引擎 vtable 槽 + AOT 闭包）里，**不得有**
  ① `lock` 前缀指令；② `Interlocked*` / `InterlockedExchange` 等 shim 的调用点；
  ③ 带内存操作数的 `Xchg`（隐式 lock）。产物 = 一张 `EA → 是否原子` 的清单，落 `docs/`（不是 README）；
  **没扫完就不许把这条回调链标成"可执行"**（`report` 只看了 fptc 本体与 `sub_4D4200`，**闭包未全量算**，这是【待核】）。
- **C2（运行期硬闸，保证"没建模"不会静默）**：在**两条执行路径**上加同一道闸
  `lift_guest_atomic_gate(cpu, ea, kind)`：
  - 解释器：`exec_integer.cpp` 里 `in.lock` 为真的 RMW（以及 `Xchg` + 内存目的地）执行前调用；
  - AOT：**实现采用 deopt**（`unsupportedReasonOf` 对原子指令返回 reason ⇒ 走 `lift_one` 的解释器入口闸），
    而不是在 `emitInsn` 里发射 gate 调用；见 `.tmp/winmm-impl/p3c-report.md`。这保留主线程语义，代价是
    原子指令不再内联（`.lst` 折叠后 276 个 EA）；P4/P6 用有交互窗口测成本。
  - `Interlocked*`：`interlockedEa()`（`kernel32_error_tls.cpp:171`）里调用。
  判据：`cpu.guest_thread_is_main == false` ⇒ `lift_stop(..., Trap)` +
  `stop_why = "winmm: guest 原子指令/Interlocked 未建模（ea=… / api=…）"`。主线程 ⇒ **行为不变**
  （只记地址，见 C3）。守卫 `winmm-no-atomic` 断言"winmm 上下文执行 `lock xadd` / 调
  `InterlockedIncrement` ⇒ 响亮停；主线程执行同样动作 ⇒ 不改变任何读数"。
- **C3（共享字审计，`--winmm-atomic-audit` 诊断档）**：主线程记录**原子 RMW 的目标地址**集合
  （C2 的主线程分支），winmm 回调记录**写过的地址**集合（`lift_note_write` 已有；shim 内的写走同一处）。
  两者**交集非空** ⇒ 响亮停并点名地址。理由：单看 C1 只证明"回调自己不用原子"，证明不了
  "主线程的原子 RMW 与回调的普通写撞同一字"（那正是丢更新的形状）；而回调的**只读**访问不需要禁
  （对齐 32 位单次读在真机上也是原子的）。该档**只用于验收与排障**，⛔ 不进默认档（性能）。
- **C4（共享字必须落在 CS 里）**：回调链与主线程共享的 guest 字 —— `+0x70 / +0x74 / +0x94 /
  +0xB8 / +0xBC / +0xC0` —— **全部在 `EnterCriticalSection(+0x94)` 里访问**（`0x4D4231` / `0x4D5EEF`
  进、`0x4D4244` / `0x4D5F0B` 出）。宿主侧 CS → `recursive_mutex` ⇒ 有 acquire/release ⇒ **这是本线
  唯一被建模的跨线程同步原语**。⛔ 若发现任何共享字在 CS 外被写：要么升级到 (a)，要么该场景不许进
  可执行回调链（另立单）。

**残余偏差（写进 §9）**：两条 guest 流真的并行，而普通 load/store 没有 TSO 模拟。在 x86 宿主上
编译器仍可能按 C++ 内存模型重排（宿主是 x86 不保证 C++ 层面无 UB）；在 arm64 宿主上更强。
**被 CS 保护的数据不受影响**（宿主锁给顺序）；CS 外的跨线程共享 = 未建模，且 C3 能把它抓成响亮停。

---

## 2. 并发与安全

### 2.1 AOT 派发表 / `lookup` / `lift_dyn` / `lift_cc` / 计数器（P1-2 / P1-3 / P2-6）

- **派发表**：`g_slots` 只由 `std::call_once` 写一次（`aot_dispatch.cpp:132-150`），之后只读；
  第二线程的查找是安全的。`AotHost::run` 已经在起任何线程之前 `ensureDispatchTable()`（`aot_run.cpp:376`）。
- **`lookup` / `lookupUncounted` 的统计与 memo 是 `thread_local`**（`aot_dispatch.cpp:155/177/178`）⇒
  winmm 线程的计数**不会**自动进主线程的 `table :` 行。**v2 定案（P1-2）**：**合并**，且按真实字段名：
  - winmm runner 走的是 `lookup`（**不是** `lookupUncounted`；p4-design 的裁决），它记的是
    **`g_stats.lift_dyn_lookups` / `g_stats.lift_dyn_misses`**（`aot_dispatch.cpp:341-359`），
    **不是** `lookups / hits / misses`。v1 只写合并 `lookups/hits/misses` ⇒ 按它实现会漏账。
  - 实现：winmm runner 在**每次回调收口**（同一条线程上）调 `dispatchStats()` 取一份快照，
    累加到服务侧 `WinmmDispatchTotals{lookups,hits,misses,lift_dyn_lookups,lift_dyn_misses,max_probes}`；
    收口时 `AotHost` 从服务取 totals 并入摘要。
  - `resetDispatchStats()` 只清**当前线程**（`aot_dispatch.cpp:368-372`）⇒ 服务**不**调它清主线程；
    主线程自己在 `run()` 起点清（现状），winmm 线程的计数在每次回调后**取走**（`g_stats = {}`），
    所以 totals 不会跨轮累加（`reset()` 再清一遍）。
  - 摘要口径：`table :` 的 `lookups/hits/misses` 含 winmm（真合并，不再说"不含"）；
    `dispatch :` 的 `dispatch-top:`（按 EA 的份额）仍是**主线程**样本（winmm 的 per-EA 采样不进）——
    这一条写进 §7.1 的"允许记录"与 §9 未做。
- **`liftDynLookup`**（`lift_abi.cpp:967`）是普通全局函数指针，`run()` 开头装（`aot_run.cpp:354`），
  运行中**不再改** ⇒ 只要「装完再起线程」就安全。加一条顺序断言（懒启动点检查 `liftDynLookup != nullptr`，
  否则响亮失败）。
- **`liftDynCountOn` / `liftDynCalls`** 已经是全局 `std::atomic`（`lift_abi.cpp:974-975`）⇒ 无竞争。
  **v2 定案（P1-3）**：**保留全局 atomic，不改 `thread_local`**。代价 = 窗口 profile 的
  `win.liftdyn_open/close`（`aot_host.cpp:1400,1458-1459`）**含** winmm 的 `lift_dyn` 次数。
  这是**读数污染，不是语义**（窗口 profile 只是归因，⛔ 不进判据）⇒ 记为已知偏差；
  改成 `thread_local` 反而会变成"静默少账"（窗口开/关只读主线程那份，没有任何聚合点）。
- **`lift_tick` / `lift_note_write`** 只碰传入的 `cpu`（`lift_abi.cpp:200/125`）⇒ 第二上下文天然隔离。
  `lift_note_write` 的 SMC 失效在 AOT 本来就是 `cache == nullptr` ⇒ no-op（`aot_run.cpp` 的已知偏差），
  不因多线程变好或变坏。
- **`lift_cc_*` / `lift_one`**：`lift_one` 的解码缓存是 `thread_local`（`lift_abi.cpp:33`）⇒ 安全。
- **SEH 计数（P2-6）**：`synthetic :` 行今天只读主 `seh_`（`aot_host.cpp:686-691`）。v2：
  收口追加 `winmm-seh=raise/handler/unhandled` 三格（**单列**，⛔ 不与主线程相加成假总数），
  读 `winmm_seh_` 的计数（在 `winmm_.stop()` 之后读，此时线程已 join ⇒ 无竞争）。
  为 0 时默认档不打（`⛔ 默认档不加行` 的既有口径；`--log-level info` 才打）。

### 2.2 `%st`（`cpu_.r`）与第二 `X86`

- A′ 之后 `%st = liftRegsView(cpu)` = `&cpu.r[0]`（`lift_abi.h` 的 `liftRegsView`）⇒ **每份 `X86` 有自己的 `%st`**；
  生成代码只通过参数拿到它，没有任何全局寄存器。所以「第二 `X86`」不需要任何 ABI 改动。
- 唯一要守的是：winmm 线程**永远**把 `winmm_cpu_` 的指针当 `cpu` / `%st` 传（`lift_shim_id(id, ea, &st, &cpu)`），
  ⛔ 不许混用主 `cpu_`（混用 = 回调写主线程寄存器/栈，且 `regsAliasCpu` 的自拷贝判据会失效）。
  守卫：`winmm-second-context` 断言 `GetCurrentThreadId` / `fs_base` / `esp` 落在 winmm 区间。

### 2.3 guest 堆 / 全局 / `Memory`

- **容器**（`GuestHeap` / `HandleTable` / `ComRegistry` / `Vfs` / `SurfaceArena` / 句柄表）的访问
  **全部在 shim 里**，而 shim 边界持 guest 令牌（`runtime/guest_token.h` 的不变式 + `shims.cpp:659`）⇒
  与主线程 / 音频 feeder 串行。第二 guest 线程不新增容器入口。
- **guest 内存**：`GuestMemory` 的 `commit_bits_` 用 `std::atomic_ref`（`memory.cpp:1198`），
  但 `regions_` 是普通 `std::vector`、`push_back` 无锁（`memory.cpp:1315`）。所有 `commit/decommit`
  都发生在 shim 里（持令牌）⇒ 与主线程的 commit 串行；**但 fault 路径**（`regionOf`）不持令牌
  ⇒ 「懒启动时提交 winmm 栈/TEB/TLS」与另一条线程的 fault 报告存在理论竞争。处置：与音频同一先例
  （`setupFeederContext` 也是运行中提交）+ 在「未做」里点名；若要根治，给 `regions_` 加一把小锁。
- **令牌角色**：`GuestToken::Phase0` 的 role 只有 0/1（`guest_token.h` 的 `kPhase0RoleMain/Other`）
  ⇒ winmm 与音频 feeder 都记 role 1（合并成一格）。这不是新偏差，但**读数解释**要写明。
- **`guestToken` 违规计数**：winmm 线程的非 shim 容器/内存访问只有 `GuestCallStack::start/resume`
  与 SEH 铺帧；`resume` 已有 `Guard`（`guest_call.cpp:119`），`start` 只写 guest 内存 + 本线程 `frames_`。
  `pumpSeh` 的扫描只读 guest 内存。⇒ 在 `winmm` 的 runner 里用 `[[maybe_unused]] GuestToken::Guard`
  覆盖「装配上下文」那一段（与音频同口径），并在 `--assert-guest-token` 档跑一次；
  守卫 `winmm-timer-service` / `winmm-second-context` 都要断言 `violations == 0`。
- ⚠ **令牌挡不住的东西**：`Interlocked*` 是 shim（与别的 shim 串行），但**与另一条流的 `lock` 指令
  不互斥**；`guestToken` 也不串行块内 guest 指令 ⇒ 见 §1.7，⛔ 不要以为"有令牌 = 原子性有着落"。

### 2.4 CS 真阻塞 + 锁环上界【P1-5 裁决】

- 机制**已存在**：`CriticalSectionTable`（`runtime/critical_sections.h:19`）把每个 guest CS 映射成
  宿主 `std::recursive_mutex`，`enter/leave` 同时维护 guest 可见的 `OwningThread/RecursionCount`
  （`kernel32_sync.cpp:1337/1386`）。`audio_cpu_.cs_table` 与主 `cpu_.cs_table` 是**同一个**对象
  （`audio.cpp:1521` 的整份拷贝即共享指针）。
- 今天「同线程重入」的根因不是表，而是**只有一条 guest 执行流**（回调插在主线程块边界 ⇒ 同一
  `thread_id`）。winmm 有了自己的 `thread_id` 后，`m_RendererLock`（`this+0x94`）这一层就真的互斥。
- **锁环**：`Pause` 持 `+0x7C` 调 `timeKillEvent`（report §4.3），回调持 `+0x94` 且会 `Notify` 进图；
  锁环**未取证**（report §7 #9）。新模型下这个环**可被真锁触发**：kill 等回调、回调等锁、
  `winmm_.stop()` 的 join 也永远等 ⇒ `run()` 收口挂死。
- **裁决（v2，不允许只留 warn）**：不选"忠实地死锁"（无人值守 / CI 会挂死且无出口），选**有界 + 点名**：

  | 等待点 | 上界 | 超时结局 | 为什么是这个结局 |
  |---|---|---|---|
  | `timeKillEvent` 的同步等待 | `kKillWaitBoundMs = 5000` | 计数 `kill_timeouts++` + 一行诊断（id / 等待 ms / 回调 EA / `esp` / 主线程持有的 guest CS 列表）+ **返回 12**（与"服务已停"同码，文档化偏差） | 主线程必须能继续；返回 12 后引擎会走失败分支（0x4D5ED5 的 `jz`），⛔ 不假装杀成功 |
  | `winmm_.stop()` 的 join | `kStopJoinBoundMs = 10000` | 完整诊断 + `std::_Exit(6)` | 线程仍在跑 guest ⇒ 不能安全返回；`_Exit` 保证不留 joinable `std::thread` |
  | 控制层 `sample` / `screenshot` 等在飞 | `kSampleInflightWaitMs = 1000` | 快照带 `winmm_inflight=N`，⛔ 不挂住控制面 | 见 §2.7 |

  ★ 返回 12 的已知代价：主线程随后可能把 `[+0xC0]` 置 0（`0x4D4334`）而回调仍在飞 ⇒
  那一刻的"已 kill"是**假的**。写进 §9 未做（这是"上界"换来的确定性）。
  ★ `>5 s` 的那条 warn 保留，但它现在只是诊断的一半，**不是**结局。
- 守卫：`winmm-timer-kill-bound`（pure，FakeRunner 故意不返回）断言 kill 在 ≤ bound 后返回 12 且计数 +1；
  `winmm-stop-bound`（子进程形状）断言上界后 `_Exit(6)`。

### 2.5 每线程 TEB / SEH / TLS【P1-1】

- **每线程一个 TEB**：`fs_base` 指 winmm 自己的 TEB，`ExceptionList` 初值 `0xFFFFFFFF`；这样
  回调里 `mov large fs:0, eax` 的 prologue（0x4D4205/0x4D421F 就是这条）写的是**自己的链头**。
  这正是 BUG `REQ-01M77MC1374HXC2JR7E0ZYSHQJ` 的修法（音频已经踩过）。
- **每线程一个 TLS 数组（v2 新增）**：`TLS` 的读法是 `cpu.mem->rd32(cpu.fs_base + 0x2C)` 拿数组
  （`kernel32_error_tls.cpp:53-67`）。v1 只改 TEB 的四个字段 ⇒ winmm 的 `TlsGetValue/TlsSetValue`
  读写主线程的槽（`Fls*` 同实现）。v2：`winmm_tls_array` 一页、零初始化，`TEB+0x2C` 指它。
- **槽位位图必须收归进程级（v2 修正）**：今天的 `tlsBitmapEa()` 把位图放在 `array_ea + 0x100`
  （`kernel32_error_tls.cpp:65-75`，注释写明"数组页余量…本文件独占"）⇒ 位图是**跟着数组页走**的。
  只换数组页就会让 winmm 的 `TlsAlloc` 从自己的页里发号（Win32 的槽位表是**进程级**）。
  v2：`ProcessState::tls_bitmap_ea`（装配期 = `layout.tls_array_ea + kTlsBookOff`），
  `TlsAlloc/TlsFree` 只读写它；`winmm_tls_array` 只放**值**。
  ⚠ 仍有一格偏差：`TlsAlloc` 只把**调用线程**的新槽清 0（真机对**所有**线程清）⇒ 复用已释放槽时
  别的线程可能读到旧值；本作不用 TLS ⇒ 进 §9 未做。
- **`GetCurrentThread` / `GetCurrentThreadId`**：前者返回伪句柄常量 `0xFFFFFFFE`（按调用线程解释），
  后者返回 `cpu.shim.thread_id`（winmm 的新 id）；`TEB.UniqueThread` 与 **`GetCurrentThreadId`** 同值（P1-6），
  与伪句柄 `0xFFFFFFFE` 无关。
- **每线程一台 `Seh`**：`Seh` 类只存 EA/整数（`runtime/seh.h:102`），完全可以实例化多份；主 `cpu_.seh = &seh_`
  （`AotHost` 现有成员）保持不变，第二上下文 `winmm_cpu_.seh = &winmm_seh_`；
  但接力缝今天是 `host->seh()`（`shims/kernel32_bootstrap.cpp:1034`）⇒ 必须改成
  `sehOf(cpu)`（`cpu.seh ? *cpu.seh : host->seh()`）。否则 winmm 回调里 `_CxxThrowException`
  会把「levels_ 里的帧」交给主线程的状态机 ⇒ 主线程下一次 `pumpSeh` 拿着别的线程的栈去展开。
- **每线程一个 `seh_guest_boundary_`**：主循环那份是 `AotHost::seh_guest_boundary_`
  （`aot_host.h`）；winmm runner 自己一份。回调是从 runner 的循环进入的（没有宿主 shim 帧夹在中间）
  ⇒ 展开越过回调栈顶时落点就是 `return_ea`，runner 结束即可；但**嵌套 `GuestCallStack`** 仍要
  按主循环的判据拒绝跨帧展开（照 `aot_run.cpp:209-277` 的同一判据）。
- v2 仍然**一次做全**（每线程 TEB + TLS + `Seh`）：`Seh` 复用成本低，半做反而多一条静默缝。

### 2.6 主线程专属对象【P0-6 / P1-13】

- `WindowManager`（窗口 / 消息队列 / user32 定时器 / 输入）按 `host_window.h:106-140` 是主线程独占，
  而且它的 `checkMainThread` 只是**计数**、不改行为（`host_window.h:424` 的注释）。winmm 线程一旦碰到
  `PeekMessageA` / `PostMessageA` / `SetTimer`（回调里完全可能调），今天会**真数据竞争**。
- **统一前置（v2）**：新增 `guestThreadGate(cpu, api)`（`runtime/host_thread_gate.h`），返回
  `Allowed | Degrade | LoudStop`；**所有宿主 UI 入口的第一条语句**是它（取代今天散落的
  `cpu.audio->onFeederThread()` 判据，并把 `cpu.windows == nullptr` 也算进判据）：

  | 调用类 | 例子（现状锚点） | 主线程 | audio feeder | winmm / 其它 |
  |---|---|---|---|---|
  | **A 类：解引用宿主对象**（`cpu.windows` / `WindowManager` / presenter / sink / GPU / fonts） | `PeekMessageA` / `GetMessageA` / `DispatchMessageA` / `WaitMessage` / `PostMessageA` / `SendMessageA` / `SetTimer` / `KillTimer`（`user32_window.cpp:565-604` 等，**无 null 检查**） | Allowed | LoudStop | **LoudStop** |
  | **B 类：模态 / 光标 / 对话框** | `MessageBoxA`（`user32_menu.cpp:228-232`）、`_ShowDialog@12`（`kernel32_agerc.cpp:310`）、`SetCursorPos`（`user32_input.cpp:144`） | Allowed | **Degrade**（保留既有文档化语义：返回默认值 + 一次 warn，⛔ 不碰 SDL） | **LoudStop** |
  | **C 类：其它宿主 UI**（菜单 / 剪贴板 / IME / 字体 / 系统对话框） | 各自入口 | Allowed | 按各自既有口径 | **LoudStop** |

  - `LoudStop` = `cpu.running=false` + `stop_kind=HostStopKind::Trap` + `stop_why="winmm: <api> 在主线程之外被调用（本线只建模主线程的 UI）"`；
    **判据落点** = 一次设置、⛔ 不静默降级（降级会让"回调里碰 UI"看起来正常）。
  - A 类把 `windows == nullptr` 归到 LoudStop ⇒ `shimPeekMessageA` 不再有裸解引用路径
    （`user32_window.cpp:572-573` 的 `deliverQueue(*cpu.windows, …)` / `pumpTimers`）。
  - B 类保留 audio feeder 的 Degrade 是**有意的**：那条行为已由既有的 warn 文案与文档钉住
    （`user32_menu.cpp` 的 "在音频 feeder 线程上被调用 ⇒ headless 语义"），改它等于顺手改音频语义；
    而 winmm 是**新**执行流，没有历史口径要保。
  - **判据**（守卫 `winmm-host-ui-gate`）：在 winmm 上下文调 `PeekMessageA` / `MessageBoxA` /
    `SetCursorPos` ⇒ 三次都 LoudStop，且 fake sink 的 `showSystemMessageBox` / `setCursorPos`
    **调用次数为 0**（⛔ 不许"停之前先碰了一下宿主"）。
- presenter / GPU / 字体：`ownsCpu`（`host_services.h` 末）已经是判据，第二上下文为 false ⇒
  相关 shim 走各自的拒批（`d3d9.cpp:110-119` 的 `trapUnimplemented` 就是 LoudStop），不需要新机制，
  但要**回归**：`winmm` 回调链不碰它们（report §2.3：不渲染、不碰纹理）。
- **P1-13 裁决**：回调链**不允许** host→guest 重入到 D3D/GPU/字体/窗口（`ownsCpu == false` ⇒ 拒批 /
  响亮停）；v1 §9 #11 的"第二上下文 `GuestCallStack` 已备，可以承接"**删除**。
  若将来真出现这条重入，它是一条新需求（要另立单，且要回答"把 GPU 对象跨线程用"的并发契约），
  不在本设计里假装已备。

### 2.7 控制层暂停（`Clock`）与 winmm【P0-2】

- 现状：`control_ws.cpp:1227/1304/1361/1390` 在暂停时 `clock->freeze()`，主线程阻塞在 `serve()` 里；
  块边界不跑 ⇒ 定时器今天**不会在暂停期间触发**。
- 新模型下 winmm 线程独立 ⇒ 必须**冻结期间不起新回调**，否则「暂停」会推进 guest 状态
  （控制层快照 / `sample` / 截图的判据全乱）。
- **`Clock` 改 seqlock（v2 定案）**：
  ```
  std::atomic<std::uint32_t> seq_{0};      // 偶数 = 稳定；奇数 = 写入中
  std::atomic<bool> frozen_{false};        // 负载字段也是 atomic（relaxed）⇒ 无 C++ 数据竞争 UB
  std::atomic<std::uint64_t> freeze_start_100ns_{0}, paused_100ns_{0};
  // 写者 = `Control::serve` 的调用线程（AOT 是主线程），同一时刻只有一个：
  void freeze()  { if (frozen_.load(relaxed)) return;
                   seq_.fetch_add(1, relaxed);
                   frozen_.store(true, relaxed); freeze_start_100ns_.store(rawNow100ns(), relaxed);
                   seq_.fetch_add(1, release); }
  void unfreeze(){ if (!frozen_.load(relaxed)) return;
                   seq_.fetch_add(1, relaxed); <累加 paused（relaxed）>;
                   frozen_.store(false, relaxed); freeze_start_100ns_.store(0, relaxed);
                   seq_.fetch_add(1, release); }
  // 读者（任意线程）：一次取 (frozen, start, paused) 的**一致快照**
  Snapshot snap() const { for (;;) { const auto s1=seq_.load(acquire);
      if (s1 & 1u) continue;
      const bool f=frozen_.load(relaxed); const auto st=freeze_start_100ns_.load(relaxed);
      const auto p=paused_100ns_.load(relaxed);
      if (seq_.load(acquire)==s1) return {f,st,p}; } }
  ```
  - `now100ns()`：`raw = rawNow100ns()`；若 `!frozen && paused==0`（快路径，两次 relaxed 读）
    ⇒ `return raw`；否则用 `snap()`：`!frozen ⇒ raw - paused`；`frozen ⇒ start - paused`。
  - 为什么不是"两个 atomic + release/acquire"就够了：**写序**可以修（先 start 后 frozen-release），
    但 `unfreeze` 还会把 `paused_` 与 `frozen_` 分两次写，读者可能看到 `frozen_==false` 而
    `paused_` 是旧值 ⇒ 时间**向前跳**一个暂停区间。seqlock 一次取三者，这类"半新半旧"不存在。
  - 热路径成本：每次 `now100ns()` = 1 次 `seq_` acquire load + 3 次负载 relaxed load + 1 次 `seq_` acquire load
    （重试极少）。与一次 shim 边界（`GuestToken::Guard` 的原子 + mutex + `check`）相比可忽略；
    ⛔ 不要为了省这 4 条 load 加"先裸读 `frozen_`"的快路径——那正是 P0-2 的竞态。
  - `hostPaused()` 返回 `snap().frozen`；服务在 `hostPaused()` 为真时
    `wait_for(1 ms)` 轮询（**只在暂停期**，不影响正常精度），恢复后重新读 `now100ns()` 判到期。
- **"暂停期不触发"的判据（v2 补死）**：服务**取到期项之前**与**调 runner 之前**各看一次
  `hostPaused()`；`freeze()` 返回之后 `inflight()` **单调不增**（已进入的 in-flight 不打断——
  无法安全打断 guest）。控制层的 `sample`/`screenshot` 在 freeze 后最多等
  `kSampleInflightWaitMs = 1000` 让 `inflight()` 归零；超时 ⇒ 快照新字段 `winmm_inflight=N`
  （控制层文档写明：**"同一暂停点连采两次逐位相同"只在 `winmm_inflight == 0` 时成立**）。
  ⛔ 不要无限等：回调可能正被主线程暂停时持有的 guest CS 挡住（那就是 §2.4 的锁环）。
- 结论：暂停语义 = 「冻结期间不起新的 winmm 回调；在飞的回调视为暂停前已经发生，并由
  `winmm_inflight` 显式标出」。

### 2.8 必修的宿主侧清单（v2：15 条）

| # | 改动 | 缺了会怎样 | 判据 / 守卫 |
|---|---|---|---|
| 1 | `X86` 加 `winmm` / `seh` / `proc` / `guest_thread_is_main` | shim 找不到服务 / SEH 串到主线程 / 进程级标量双份 / 窗口队列竞争 | 编译期（成员存在）+ §7.2 |
| 2 | `RaiseException`/`RtlUnwind` 的 `host->seh()` → `sehOf(cpu)` | 第二线程的展开帧交给主线程状态机 | `seh-second-context` |
| 3 | `ProcessState` 收 `va_cursor/va_limit/next_guest_thread_id`（P0-5） | `VirtualAlloc` 重叠地址 / 伪线程 id 撞号 | `winmm-second-context` + `region-layout` |
| 4 | timer id 由 `WinmmTimerService` 发号（P0-5） | 同 id 两个 timer | `winmm-timer-service` |
| 5 | `thread_id` / `TEB.UniqueThread` / `GetCurrentThreadId` 三处同值，走唯一发号器（P1-6） | guest 看到三个身份（或与主线程同 id） | `winmm-second-context` |
| 6 | `Clock` 的 seqlock 快照（P0-2） | 暂停瞬间定时器集体到期 / 时间前跳 | `clock` 用例 + 控制层回归 |
| 7 | `timeKillEvent` 同步等待前 `YieldGuard` + 上界（P0-7 / P1-5） | 与回调互相等令牌 = 死锁 | `winmm-timer-service` / `-kill-bound` |
| 8 | 宿主 UI 统一 `guestThreadGate`（P0-6） | 回调碰消息队列 / SDL = 宿主容器竞争 | `winmm-host-ui-gate` |
| 9 | **不做** `liftDynCalls` 的 thread_local 化（P1-3） | 改了反而静默少账 | 形状（`rg thread_local liftDynCalls` = 0） |
| 10 | 收口合并 winmm 的 `DispatchStats`（P1-2） | `lookups/hits` / `lift_dyn_*` 静默少账 | 摘要回归 |
| 11 | 懒启动清 `host_call_depth` + 每线程 `setGuestFaultSite` | I6 误报 ⇒ `_Exit(70)`；fault 只有 3 行 | `winmm-second-context` |
| 12 | 每线程 TLS 数组（`TEB+0x2C`）+ 位图收归 `ProcessState`（P1-1） | 回调读写主线程 TLS 槽 / 两条流的槽号空间分裂 | `winmm-second-context` |
| 13 | 回调入口 GPR / eflags / FPU 初值（P1-7） | 入口寄存器是上一轮/主线程的现场 | `winmm-second-context` |
| 14 | 原子性硬闸 + 审计档（§1.7） | 「偶尔少一次事件」永远抓不到 | `winmm-no-atomic` |
| 15 | per-run `reset()` + `~AotHost` 幂等 `stop()` + `--trace-shims` 互斥（P1-4 / P2-5） | 第二轮带第一轮现场 / `std::terminate` / trace 不可复现 | 多轮回归 + `trace` 用例 |

---

## 3. boundary 拆除清单（逐项判据）

### 3.1 删除（宿主语义，⛔ 不许留在边界）

| 项 | 现状锚点 | 处置 | 判据（为什么它不是 dispatch） |
|---|---|---|---|
| `AotHost::fireDueTimer` | `aot_run.cpp:279` | **删**（服务接管） | 到期判定来自**宿主时钟**，不是 guest 引起的控制转移 |
| `pumpSyntheticEas` ②（定时器返回点） | `aot_run.cpp:177-207` | **删**（返回点识别搬进 winmm runner） | 它唯一的工作是「恢复**被打断的主线程**现场」；第二线程后没有"被打断的主线程" |
| 主循环 ⑤（定时器块） | `aot_run.cpp:952-980` | **删** | 同上；`timers.empty()` / `next_timer_check` / `timer_due_hint` / `timer_now_hint` / `earliestTimerDue` 一并删 |
| ⑤ 的残留首判（P2-1） | `aot_run.cpp:872`（`cpu_.eip == kTimerCallbackReturnEa`） | **删** | 主线程不再识别该 EA；留着是死代码 + 误导（而形状守卫只查标识符时抓不到"名存实亡"） |
| ② 的残留分支（P2-1） | `aot_run.cpp:236-239`（`else if (cpu_.shim.timer_firing) seh_guest_boundary_ = …`） | **删** | AOT 恒不置 `timer_firing`（§3.4 的断言）；留着会把主线程的 SEH 边界接到一个永不发生的帧 |
| `presenter_.pumpHostEvents()` + `next_present_check` | `aot_run.cpp:828-857` | **删**（搬 §4） | 宿主窗口/SDL 事件是**宿主事件**，不归 guest dispatch 驱动 |
| `ShimState::timers/timer_*` | `x86.h:181-187` | **已删除**（2026-12-03；非 AOT 路径不存在） | 字段 / `GuestTimer` / `TimerSavedRegs` / `Machine::fireDueTimer` 全删；`cpu.winmm == nullptr` 是响亮停 |
| `AotHost::timerFires_` / `timer_null_warned_` | `aot_host.h:614/618` | **删**（读数改服务 `fires()`） | 读数不参与语义，但⛔ 不许丢 |

**保留在块边界的其它项**（⛔ 不要顺手删）：
- ⓪ 控制层闸门（`control_->serve` / `control_stop_`，`aot_run.cpp:760-784`）：那是**宿主控制面**，
  与控制层暂停/quit 的既有口径绑定，不是「定时器 / 宿主窗口事件」；
- ⓪ 外部停止（`stop_requested` / `kStopSourcePluginExit`，`:792-810`）：`--input-plan` / `--plugin ctx.exit`；
- ⓪ `--time-limit`（`:814-826`）、③ `--until` / `--max-insns`（`:886-893`）、④/④' 的两个一次性钩子
  （`:900-949`）、⑤' 音频 feeder 失败面（`:986-990`）。
判据：这些没有一条**代表宿主侧独立事件**（时钟上限 / 控制面命令 / 一次性钩子 / 另一条执行流的失败），
且都不需要「在 guest 指令中间插入一次 guest 调用」。

**形状守卫的扫描规则（P2-7，写死，避免假红/假绿）**：
- 先剥 `//` / `/* */` 注释与字符串字面量，只查**代码 token**；证据：`aot_run.cpp:168`（"没有主线程泵"）、
  `:1122` 的注释里本来就有 `pumpHostEvents` / `pumpTimers`。
- 禁用词（`src/aot/aot_run.cpp` 里不许再出现）：`fireDueTimer` / `pumpHostEvents` / `pumpTimers` /
  `timer_due_hint` / `next_timer_check` / `earliestTimerDue` / `kTimerCallbackReturnEa`。
- 白名单（保留、⛔ 不许误红）：`kContinuationEa` / `calls_` / `pumpSeh` / `seh_.busy()` /
  `kSehDispatchEa` / `kSehHandlerReturnEa` / `seh_guest_boundary_`。
- 判据：只扫**代码 token**，且白名单与禁用表都要写进测试文件（不是 README）。

### 3.2 `pumpSyntheticEas` ① 与 ③ 分别判

**判据（一条，可机械问）**：这条合成 EA 是不是**某个 guest 指令自己造成的控制转移**（它的返回点/派发点由
guest 的 `ret` / guest 调 `RaiseException` 决定），还是**宿主侧独立发生的事件**（时间到了 / 用户关了窗）？

- **① `GuestCallStack::kContinuationEa`（`guest_call.h:37`）：保留在 block boundary。**
  - guest 侧的 `ret n` 落到这个 EA ⇒ 这是 **guest 引起的**控制转移；宿主续延是 shim 的一部分，
    但**触发者是 guest**。它属于 dispatch。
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
- 主循环**不再识别**它（§3.1 的两处残留一并删）：如果它出现在主线程 `eip` 上，就落到「EA 不在派发表」的
  响亮停（`aot_run.cpp:1135-1158`），这正是我们要的（⛔ 不静默）。

### 3.4 旧协作式路径的处置（2026-12-03：**已删除**）

- 非 AOT 路径**已删除**：`kernel32_time.cpp` 只有 `cpu.winmm != nullptr ⇒ 服务`；`cpu.winmm == nullptr`
  是**响亮停**（`shimAbort`，⛔ 不再登记任何旧表）。`Machine::fireDueTimer` / 主循环定时器块 /
  `timer_firing` 恢复 / `GuestTimer` / `TimerSavedRegs` / `ShimState::timers` 全部删除；
  `tests/timer_ext.cpp`（CTest `timer-ext`）与 `tools/mutate-check.mjs` 的对应条目一并删除。
- 因此"旧表在 AOT 恒空 / `next_timer_id == 1`"这类判据不再存在；只保留接线断言
  `cpu_.winmm == &winmm_`（`AotHost::run()` 收口）。
- 守卫只剩 `winmm-timer-service`（服务语义 + route-shim）；产品臂证据由它承担，
  ⛔ 没有"Machine 夹具兜底"（那是旧双轨口径，已作废）。

---

## 4. `pumpHostEvents` 的新落点【P0-4】

### 4.1 三个消息 API 各自负责什么【设计】

**先改签名（v2 的核心修正）**：`WindowManager::HostEventPump` 从 `std::function<void(X86&)>`
改成 `std::function<void(X86&, std::uint32_t wait_ms)>`（`host_window.h:192`）；
`aot_main.cpp:1548` 装成
`[sdl_display](X86&, std::uint32_t wait_ms) { sdl_display->pumpHostEvents(static_cast<int>(wait_ms)); }`
（`present_sdl.h:102` 本来就有 `pumpHostEvents(int wait_ms)`）。
`WindowManager::get` 里调 `host_event_pump_(cpu, 5)`（它已经有 `YieldGuard`，`:197-208` 不动）。

| API | 现状（已核） | 新职责 | 理由（Win32） |
|---|---|---|---|
| `PeekMessageA` | `user32_window.cpp:565`：`deliverQueue` → `pumpTimers` → `peekMatching`（**无 `YieldGuard`**，无 `windows` null 检查） | 保留 `deliverQueue` + `pumpTimers`；队列仍空时**限频**调一次 `host_event_pump_(cpu, 0)`，然后 peek；之后做宿主 stop 检查。泵本身包 `GuestToken::YieldGuard` | Win32 里 `PeekMessage` 不阻塞；`wait_ms=0` 才符合语义（v1 复用 `pumpHostEvents(5)` = 每次命中最多阻塞 5 ms 且持令牌）。**限频**：Peek 在热循环里可被调 31.8 万次（`REQ-01M8P6B4JEQW308Q0YM0H9KX0T` 的读数）⇒ 不限频 SDL_PumpEvents 成新热点 |
| `GetMessageA` | `:590` → `WindowManager::get`（`host_window.cpp:192`，队列空时 `host_event_pump_(cpu, 5)`） | 保留：`pumpTimers` + `get()`（阻塞泵，`wait_ms=5`）+ stop 检查 | 这就是「阻塞等待消息」的那条路 |
| `DispatchMessageA` | `:713`：`deliverQueue` → `startWndProc` | **不加泵**：只派发（保留 `deliverQueue` 的注入语义） | Win32 的 Dispatch 不泵消息；在 WndProc 之前插一次泵会改变可观测顺序，且可能触发嵌套 |
| `WaitMessage` | `:788`：`pumpTimers` 后立即返回 1 | 保留 `pumpTimers` + **限频**宿主泵（`wait_ms=0`，包 `YieldGuard`），返回 1 | 它是队列等待原语；今天不阻塞，⛔ 不改这个既有偏差 |

- **限频状态放哪**：`WindowManager` 的成员（主线程独占；⛔ 不放 `thread_local`、⛔ 不放
  `static`）：`last_host_pump_ns`（`std::chrono::steady_clock`，**宿主墙钟**，不是 guest `Clock`——
  guest 时钟在暂停时冻结，用它会让限频在暂停后立刻过期）。
  阈值 **4 ms** 是 v1 的建议值，v2 标 **【待核】**：实现时用"Peek 调用数 vs `SDL_PumpEvents` 次数"
  两条计数（`--profile` 档）测一次再定；判据 = SDL 泵次数 ≪ Peek 次数，且 4 ms 不是拍脑袋的结论。
- **`WM_TIMER`（user32 那条）**：继续只在 `pumpTimers`（`host_window.cpp:268`）里产生，由
  `Peek/Get/Wait` 调；与 winmm **零交集**（report §5.2：winmm 定时器不经过消息队列）。
- **`--present headless`**：没有 sink ⇒ `host_event_pump_` 未装（`aot_main.cpp:1548` 只在非 headless
  装）⇒ 新加的宿主泵就是一次 `if` 失败；winmm 服务**照常运行**（movie EOS 在 headless 也必须工作）。
- **`--present window/auto`**：装的就是上面那条 `wait_ms` 透传的 lambda；⛔ 不新开第二个 SDL 入口。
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
     ⇒ 帧率级的响应性**不依赖**边界。（★ 2026-12-04 起本条的含义变了：宿主只投递 `WM_CLOSE(0)`、**永不停机**，
     3 帧 / 500 ms 看门狗已删 ⇒ 所谓"响应性"= 最迟哪一次 Present / 消息读点把消息交给 guest；口径见
     `docs/03-emulator/host-pump.md` §6。）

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
| 语义保真 | **高**：回调可抢占、CS 真阻塞、`TIME_KILL_SYNCHRONOUS` 有意义、`fs:0`/栈/寄存器是第二线程的 | **低**：回调只在 guest 读消息时跑；CS 仍同线程重入；`TIME_KILL_SYNCHRONOUS` 无意义 | **错**：`timeSetEvent` 返回前就跑完（delay≥50 ms 的 one-shot 完全不对） |
| 实现复杂度 | 高：线程 + 上下文 + TEB/TLS/栈布局 + 每线程 `Seh`/`GuestCallStack` + 停机/令牌/暂停 + 原子性边界 | 中低：一个服务线程 + 信号 + 在主循环泵里取回调 | 低（但等于不改语义） |
| 风险 | 停机死锁、暂停期间触发、读数污染、布局压力、`_Exit(70)` 陷阱、**TSO/原子性未建模**（§1.7 的 C1–C4 必须落） | 语义错被"看起来能跑"掩盖 | 直接把「定时器」变成「同步调用」 |
| 原子性 / TSO | 必须显式声明未建模 + 四重判据（§1.7） | 仍是双流（信号线程不跑 guest）⇒ 与 (a) 同样的未建模，但没有"回调可抢占"的收益 | 单流 ⇒ 今天的不变量不变（但没有意义） |
| REIGN / FELLOW 读数 | 不动 guest 语义（这两个场景不 arm 定时器 ⇒ 懒启动 ⇒ 线程都不存在）⇒ 指纹见 §7.1 的两栏判据 | 几乎零影响 | 可能零影响（不 arm），但没有意义 |
| 本作 movie（§6） | **能走通**，且 CS 互斥是真互斥 | EOS 要等下一次消息读点 ⇒ 可能晚一帧 | EOS 立即投递 ⇒ 渲染器状态机被提前推动 |
| 结论 | **推荐** | 只可作为「极端排障档」的临时降级（不建议产品化） | **拒绝** |

**推荐 (a)**，理由按优先级：① 用户已裁决「承认 guest 层第二线程与并发」；② 报告 §6.4 的 8 条差异里，
**只有 (a) 能消掉 #1/#2/#3/#6**（抢占 / CS 真阻塞 / 独立栈 / `TIME_KILL_SYNCHRONOUS`）；
③ 本仓已有音频 feeder 这条**同形状**的成熟先例。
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
   ★ **`0x4D5E4C retn 14h`** 是本设计 `kFrame = 24` 的第二个证据（第一个是 `aot_run.cpp:311-340`）。
4. `0x4D4270 NotifyEndOfStream`：`Enter(+0x94)`（同线程 ⇒ 重入）→ `[+0x64]` streaming 判 → `[+0x74]=1`
   → `sub_4D0390(1,0,filter)` → `m_pSink->Notify(EC_COMPLETE)`。
5. kill：`0x4D4320`（`0x4D432E call timeKillEvent`）被 `0x4D5919`（`Pause` 路径）与
   `0x4D5EE4`（`ResetEndOfStream`，★ 二次抽检：`0x4D5EE4 call sub_4D4320`）调用。

新模型下的时序：

| 时刻 | 主线程 | winmm 线程 | 备注 |
|---|---|---|---|
| T0 | `SendEndOfStream`（`0x4D5E50`）算出 Delay≥50 ⇒ `timeSetEvent` | — | shim 登记 + **首次懒启动**该线程 |
| T1 | 继续跑 guest（帧循环、Present…） | 服务线程等到 due；**若 `Clock::hostPaused()` 则延后** | 回调可在主线程任意指令处"插入"（真抢占） |
| T2 | 可能正持 `+0x94` | `fptc` → `Enter(+0x94)` **真阻塞** | 与今天「同线程重入」的可观测差别：回调看到的是主线程临界区**结束后**的状态 |
| T3 | — | 清 `[+0xC0]` → `SendEndOfStream`（`[+0xC0]==0` 通过）→ 重算 Delay≈0 ⇒ `NotifyEndOfStream` → `[+0x74]=1` → `Notify` | 若重算仍 ≥50（提前触发）⇒ 再 arm 一个 one-shot（服务内重入 setEvent） |
| T4 | 引擎读 `IMediaEvent`（`WaitForCompletion` / `GetEvent`）看到 `EC_COMPLETE` | 回调返回，服务删记录 | 引擎随后 `Stop`/`Pause`/`ResetEndOfStream` |
| T5 | `Pause`（`0x4D5919`，持 `+0x7C`）读 `[+0xC0]`：若仍非 0 ⇒ `timeKillEvent` ⇒ **带同步语义等待**（`YieldGuard` + 5 s 上界） | 若在飞：等它退出；若已清 0：不 kill | `ResetEndOfStream`（`0x4D5EE4`）同理 |

`timeKillEvent` / `ResetEndOfStream` / `Pause` 的时序判据：

- **kill 返回 ⇒ 同 id 回调不再跑**（`TIME_KILL_SYNCHRONOUS`），这是 `0x4D4320` "kill 完立刻把
  `[+0xC0]` 置 0"（`0x4D4334`）安全的前提；新模型必须兑现（旧模型"无效果"）。
  ⚠ **上界超时（返回 12）时这条不成立**——那是文档化偏差（§2.4 / §9）。
- **回调先清 `[+0xC0]`**（`0x4D4244`）⇒ 主线程之后读到的 0 不是"定时器还没建"，而是"已经被回调认领"
  ⇒ `SendEndOfStream` 不会重复 arm（`0x4D5E65` 的 `[+0xC0] != 0` 判据）。**新模型不得改变这个先后**。
- **不 kill 正在跑的同一个 id**：`ResetEndOfStream` 只 kill `[+0xC0]`（已由回调清 0）⇒ 不会等自己。
- **原子性（§1.7）**：`fptc` 本体与已抽检的 `sub_4D4200` 没有 `lock` / `Interlocked*`；
  **闭包未全量扫描** ⇒ C1 是实现期必做项（【待核】）。

---

## 7. 验证与回归

### 7.1 语义指纹（v2：拆成"必须不变"与"允许记录"两栏，P1-10）

指纹的**公共部分** = `stop : <name> @ eip=…` + `frames` + `exit code` + `region : arena in_use/peak/surfaces` +
`table : lookups/hits/misses`（`AGENTS.md` §12.6；`aot_host.cpp:549/588/591/613`）。
`insns` 有 ~0.2% 墙钟抖动，**不作判据**（§12.6）。

| 场景 | 命令面（示意） | **必须不变**（变了就是 bug） | **允许记录**（变了必须打印对照并归因） |
|---|---|---|---|
| REIGN 移动/放置 | `--present window --present-hidden --skip-logo --audio off --control-root` + `docs/03-emulator/perf-reign-move.md` §2 的路径 | `exit` / `stop` 名 / `region` 三元组 / `table misses` / `token violations=0` 且 `max-concurrent<=1` | `frames` / `stop eip` / `synthetic` 计数 / `table lookups·hits` / `tokenwait`（第三条线程可能出现） |
| FELLOW 切换 | `--present window --present-hidden --skip-logo --audio off --time-limit 240` + `perf-fellow-switch.md` §2 的配方 | 同上 | 同上 |
| movie（LOGO） | 不加 `--skip-logo`，`--present headless --audio off --max-frames` ≥ 影片帧数 + `--log-level info` | `exit` / `stop` 名（影片结束链）/ **`synthetic: 定时器回调 ≥ 1`**（新判据：证明回调真的跑了） | `frames` / `stop eip` / `EC_COMPLETE` 的交付时机 / `winmm-seh` 三格 |
| 音频同开 | `--audio sdl` + movie | `exit` / `stop` 名 / `region` 三元组 | `audio :` 行的 `underruns` **不许恶化**（恶化即 bug，按音频单处理）/ `tokenwait` 允许增大 |

★ 归因顺序写死：**先看"必须不变"栏**；若它变了，⛔ **不许**用"消息泵搬家 / EOS 时机"解释掉——
那条只解释"允许记录"栏。任何"允许记录"的变化都要在读数表里打**旧值 vs 新值**两列。

### 7.2 必须新增的守卫（v2：逐条写死档位与 fixture，P1-8 / P1-9）

**先定义 `WinmmRunner` 接口**（`runtime/winmm_timers.h`）：`prepare(err)` / `run(fire, err)`。
产品实现 = `AotWinmmRunner`（第二 `X86` + `runAotFeederGuest` 形状的循环）。
测试实现两种：
- `FakeRunner`：不执行 guest，只按脚本记录 `run` 的进入/退出、可**故意阻塞**（测 kill 上界）。
- `ShimOnlyRunner`：**真 `X86` + 真 `GuestMemory` + 真 `ShimRegistry` + 真 `CriticalSectionTable`**，
  上下文按 §1.2 装配；它的 `run` 不跑真 guest 指令，而是把 `eip` 设成**某个 shim 桩 EA** 并调
  `ShimRegistry::invokePrepared` —— 足够验证 `fs_base/esp/thread_id/参数帧/CS 阻塞/SEH 归属/UI 闸门`。
  `HostServices` 用测试用最小实现（`surfaces()/presenter()/seh()/decoder()` 被调到即 `fail()`，
  测试路径不碰它们）。**若实现时证明这个 stub 不可行 ⇒ 这三条降 `assets` 子进程档**
  （`LIFT_SKIP(77)`；照 `tests/aot_*` 的子进程形状），⛔ 不许把它们标成 pure 却只测服务。

| 守卫（建议名） | 档 / fixture | 它红意味着什么 | 怎么让它红（变异） |
|---|---|---|---|
| `winmm-timer-service` | 顶层无条件 / `FakeRunner` | 服务语义错：one-shot 触发次数≠1、periodic <2、kill 后仍触发、未知 id≠11、`TIME_KILL_SYNCHRONOUS` 的 kill **早于**回调结束返回、回调自 kill 死锁、回调内 setEvent 失败、periodic 被 kill 后仍续约 | 把 kill 的等待去掉 / 把 oneshot 先删再跑 / 忽略 `kill_synchronous` 位 / 在 `cancel_requested` 里仍续约 |
| `winmm-timer-kill-bound` | 顶层无条件 / `FakeRunner`（`run` 永久阻塞） | kill 没有上界（挂死）或超时不返回 12 / 不计数 | 去掉 `wait_for(bound)` 的 timeout 分支 |
| `winmm-stop-bound` | 子进程 / `FakeRunner`（挂住） | `stop()` 没有上界（挂死）或超时不是 `_Exit(6)` | 把 join 改成无上界的 `join()` |
| `winmm-second-context` | 顶层无条件 / `ShimOnlyRunner` | 回调**不是**在第二 guest 上下文里跑：`fs_base` 不是 winmm TEB、`esp` 不在 winmm 栈、`GetCurrentThreadId` 是主 id、`GetCurrentThread()!=0xFFFFFFFE`、入口 GPR/eflags 不是 §1.5 的值、`TlsSetValue` 落进主线程 TLS 数组、**回调写 boot 内存主线程看得到**（正向断言，P1-8） | 让 runner 用主 `cpu_` / 不换 TEB / 不换栈 / 不换 TLS 数组 / 不清 GPR |
| `winmm-cs-block` | 顶层无条件 / `ShimOnlyRunner`（**两条宿主线程**） | CS 没有跨线程互斥：主线程先 `Enter`，回调 `Enter` 应立即阻塞（用事件/顺序断言），主线程 `Leave` 后回调才继续；`violations==0` | 把 `CriticalSectionTable::enter` 的 `blocking` 分支改成 `try_lock`（“给 winmm 用主 `thread_id`” 不红：宿主 `recursive_mutex` 按宿主线程归属） |
| `seh-second-context` | 顶层无条件 / `ShimOnlyRunner` + 最小 `HostServices` | SEH 串线：回调里 `RaiseException` 被主 `Seh` 吃掉 / 主 `seh_.raiseCount()` 变了 | `sehOf(cpu)` 改回共享 `host->seh()` |
| `winmm-host-ui-gate` | 顶层无条件 / `ShimOnlyRunner` + fake sink | 宿主 UI 闸门漏了：winmm 上下文调 `PeekMessageA` / `MessageBoxA` / `SetCursorPos` 没 LoudStop，或 fake sink 的宿主方法被调用过 | 把 `guestThreadGate` 的 A/B 类动作改成 `Allowed` / 删掉某一处前置 |
| `winmm-no-atomic` | 顶层无条件 / `ShimOnlyRunner` + `assets` 子进程（`lock` 前缀的**集成**路径） | 原子性硬闸失效：① pure 档测 `lift_guest_atomic_gate(cpu, ea, kind)` 本身（winmm 上下文 ⇒ 置停；主线程 ⇒ 放行）+ `InterlockedIncrement` 的**真实 shim 路径**（winmm 上下文 ⇒ 响亮停）；② `lock` 前缀的**真 guest 指令**集成路径由 `assets` 子进程覆盖（pure 夹具没有真 guest 执行器）。⛔ 不许把"测了闸门函数"说成"测了 guest lock" | 把 C2 的 `guest_thread_is_main` 判据删掉 / 把 `interlockedEa` 的门删掉 |
| `message-pump-stop` | 顶层无条件 / 纯夹具 + fake sink | 关窗/ESC 无人观察：`stopRequested()` 为真的 sink 被泵到之后 `cpu.running` 仍真；或 Peek 的泵阻塞 > 1 ms（`wait_ms=0` 的判据） | 把 Present 后 / 消息泵后的 stop 检查删掉；把 Peek 的 `wait_ms` 改回 5 |
| `aot-boundary-shape` | `pure`（工具链档，`tools/test/`） | 边界上又长回宿主语义（**只扫代码 token**，§3.1 的禁用词 / 白名单） | 往 `aot_run.cpp` 的代码里加回任一禁用标识符 |
| `winmm-layout`（扩 `tests/region_layout.cpp`） | 顶层无条件 | 新栈 / TEB / TLS 与既有区间相交、越界、与主栈 / feeder 栈离太近 | 把 `winmm_stack_top` 改到主栈里 |

★ 每个新守卫同时在 `tools/mutate-check.mjs` 加**一条**（清单用 `--list` 看，⛔ 不写数），
并用 `--match '<该条>'` 实测红（`AGENTS.md` §5.3）。
★ **派生 Runner 的 `HOST` 断言**：`winmm-second-context` / `winmm-cs-block` 必须在 `run()` 的
**宿主线程**上断言 `std::this_thread::get_id() != 主线程 id`（否则"第二上下文"可能只是主线程上的
一份拷贝，`thread_id` 却不同 ⇒ 假绿）。
★ **P1-8 的反面**：v1 写"回调写 boot 内存主线程**看不到**"——共享 `GuestMemory` 下这句永远为假，
不能当判据；v2 改成"看得到"，并把它当**共享内存**的正向证据（与 `fs_base/esp` 的隔离证据并列）。

### 7.3 现有 CTest / 读数的影响

| 现有 | 影响 | 处置 |
|---|---|---|
| `timer-ext`（`tests/timer_ext.cpp`） | **已删除**（非 AOT 路径不存在 ⇒ 它构造的插入点也不存在） | 删除该 CTest 与源文件；`winmm-timer-service` 接替"产品臂"证据 |
| `kernel32-time`（`tests/kernel32_time.cpp`） | 不含 `timeSetEvent`（已核：只有 wall/uptime/时区用例）⇒ 不变 | — |
| `region-layout` | 新布局字段 ⇒ 必须加断言 | §7.2 |
| `host-window` / `user32-window` / `window-events` | `HostEventPump` 签名变了（测试里的 lambda 要加 `wait_ms` 形参）；`pumpHostEvents` 不再由边界调；夹具 headless 无 sink ⇒ 行为不变 | 回归 + 改注释；若有用例断言"边界的泵"需改 |
| `present-window` / `present-window-gpu` | Present 后新增 stop 检查；正常路径 `stopRequested=false` ⇒ 不变 | 回归 |
| `aot-window-profile` / `profile-window` | `boundary` 桶会变小；`liftdyn` 窗口读数**含** winmm（§2.1 的已知偏差） | 只记读数 |
| `aot-token-summary` / `guest-token-stress` / `window-manager-token` | 第三条线程出现 ⇒ `max-concurrent` 仍须 ≤1，`tokenwait` 可能上升；winmm 不许碰 `WindowManager` | 回归 + 把 affinity 计数当红线 |
| `aot-audio-wiring` / 音频档 | 音频与 winmm 同时存在 | 回归 |
| 运行摘要 | `synthetic:` 的定时器数改服务计数 + **单列 `winmm-seh`**；`table:` 的 `lookups/hits/misses` **含 winmm**（v2 定案）；`dispatch-top:` 仍只主线程 | §2.1 的合并口径 |

### 7.4 变异自检

每条新守卫一条（清单 `--list` 看）。**能红的变异必须点名机制**（`AGENTS.md` §12.7 的教训）：
"把 kill 等待删掉"会红在 `winmm-timer-service` 的"kill 早于回调结束返回"这一条**具体断言**上，
而不是只让退出码非 0。⛔ 不要加"把 `==` 改 `!=`"那种被兜底吸收的变异。

---

## 8. 需求节点提案（v2 重拆：一单类失效 + 正确的父）

**先纠正 v1 的两个错**：

1. **父挂错了**。v1 把 4 个子单全挂 `REQ-01M7JHSEKXW8KAKB6K2RS645M7`（`lift 层 · 语义与覆盖`），
   但该单的 `## 不收` 明写 **「shim 内部语义（→ 对应 shim 组）」**
   （`data/requirements/01M7JHSEKXW8KAKB6K2RS645M7.md:20-23`）。`timeSetEvent/killEvent` 的行为与
   消息泵都是 shim 语义 ⇒ **不能**挂它。
2. **拆法错了**。v1 的 #1 混了"第二上下文 / CS 真阻塞 / `TIME_KILL_SYNCHRONOUS`"三类，
   #4 混了"TEB/Seh/GuestCallStack / 主线程专属对象硬闸 / 伪线程 id / I6 误报"四类；
   而且设了一个**跨组容器**（一单类失效原则不允许它当"子单的父"）。

**归组判据（照 `REQ-01M7JHSCSEX4Q58YPY462RNJQW.md:24-28` 的唯一一条）**：
**这张单要改的代码在哪一层、它的判据红在哪**，⛔ 不按血缘。

**v2 提案：不设跨组容器，7 个子单各自挂正确的父**（每个子单正文都链接
`docs/03-emulator/winmm/design.md`）：

| # | 标题（建议） | 收什么失效方式（**只一类**） | 父（正确） | `verify` 建议 | `done_reason` 口径 |
|---|---|---|---|---|---|
| 1 | `winmm 定时器服务：one-shot / periodic / kill 同步 / id 生命周期` | **定时器服务的语义**（触发次数 / kill 同步 / id 发号与回收 / periodic 取消） | `REQ-01M7JHSDH16HCVEV4BA6NKSHN2`（`shim 层 · 音频侧`；正文第 11 行点名 `winmm`） | `apps/emulator-lift/tests/winmm_timer.cpp#winmm-timer-service/oneshot` + `#/periodic-kill` + `#/kill-synchronous` | 服务 CTest 全绿；movie 档 `synthetic: 定时器回调 ≥1` |
| 2 | `第二 guest 执行流：每线程 TEB/TLS/Seh/GuestCallStack + 线程 id 唯一发号 + 进程级标量` | **共用状态的线程归属**（哪些必须 per-thread、哪些必须进程级唯一） | `REQ-01M7JHSE82SRRH0QJ7G6GXRD0Y`（`共用 runtime · 并发 / 内存 / 编码`；正文 `:22-23` 明写"共用机制的线程/锁/内存问题即使由音频触发也归这里"） | `tests/winmm_context.cpp#winmm-second-context/context` + `tests/region_layout.cpp#region-layout/winmm-stack` | 上下文 + 布局夹具绿；`violations=0 / max-concurrent<=1` |
| 3 | `AOT 块边界只做 dispatch：删 fireDueTimer / 定时器块 / 宿主事件泵` | **块边界的形状**（边界上又长回宿主语义 ⇒ "看起来能跑"） | `REQ-01M7JHSEKXW8KAKB6K2RS645M7`（`lift 层 · 语义与覆盖`；**只收执行循环的形状**，⛔ 不收 `timeSetEvent` 语义——见该单 `## 不收`） | `tools/test/aot-boundary-shape.test.mjs#aot-boundary-shape/no-host-semantics` | 形状守卫绿（代码 token 扫描，§3.1 的禁用/白名单）；`timer-ext` 已删除 |
| 4 | `消息泵接管宿主事件 + stop/quit 落点迁移（Present / Peek / Get）+ 泵的 wait_ms` | **消息泵的归属与阻塞语义**（Peek 不阻塞 / Get 阻塞 / Dispatch 不泵 / 关窗有人观察） | `REQ-01M7JHSDWT13XEZJHEET2BDH1C`（`shim 层 · 输入与窗口 / 配方`；正文点名"窗口 / 消息（user32 消息泵…）"） | `tests/message_pump.cpp#message-pump-stop/stop-after-pump` + `#/peek-nonblocking`（或扩 `present-window`） | `stop` 文本逐字不变；headless 无 sink 时零影响；Peek 泵 ≤1 ms |
| 5 | `宿主 UI 入口的主线程硬闸（MessageBox / AGERC 对话框 / 光标 / 队列 / 窗口）` | **回调碰宿主 UI**（winmm 线程解引用 `cpu.windows` / 调 SDL / 弹系统框） | `REQ-01M7JHSDWT13XEZJHEET2BDH1C`（`shim 层 · 输入与窗口 / 配方`；正文 `## 收什么` 点名"窗口 / 消息 / 焦点 / 光标 / 关窗与确认框"） | `tests/winmm_gate.cpp#winmm-host-ui-gate/loud-stop` | fake sink 零调用；三类入口都 LoudStop |
| 6 | `交叉线程 CS 真阻塞（guest CRITICAL_SECTION 跨两条执行流）` | **锁在同线程重入**（回调与主线程共用 `thread_id` ⇒ `m_RendererLock` 形同虚设） | `REQ-01M7JHSE82SRRH0QJ7G6GXRD0Y`（`共用 runtime · 并发`；`## 收什么` 点名"guest 令牌 / 容器"，`## 归组` 明写共用机制的锁归它） | `tests/winmm_cs.cpp#winmm-cs-block/blocks` + `tests/guest_token.cpp#guest-token-stress` | 阻塞顺序断言绿；`violations=0 / max-concurrent<=1` |
| 7 | `诊断 / 文档口径随第二 guest 执行流同步（--trace-shims 互斥、SCOPE、contracts、README §2.5、external-docs #8）` | **文档与实现互相矛盾 / 诊断不可复现**（SCOPE 已改「音频真线程」，但 winmm 还不是它承认的第二条 guest 执行流；trace 逐字节不可复现） | `REQ-01M7JHSFB2SSBBNSJ82YDED8M1`（`工具 / 测试 / 文档口径`） | 文档守卫（`layering`/`docs` 里能钉的那条）+ `--trace-shims` 的用例（响亮停） | §10 清单逐条落地；README 不写状态；SCOPE 口径与实现一致 |

**为什么不再要容器节点**：顶层容器 `REQ-01M7JHSCSEX4Q58YPY462RNJQW` 已经按"层 / 侧"分组，
再套一层"跨组容器"会让同一件事在两个父下各有一份判据（正是 P1-11 的病根）。
⇒ 链接关系用**正文互链 + 设计文档**表达，⛔ 不用父节点。

**预算估计**（每单正文，不含参数区）：#1 ≈ 55 行（服务状态机 + 3 条语义判据 + 未做）·
#2 ≈ 65 行（per-thread/进程级两栏表 + 发号规则 + 布局）· #3 ≈ 30 行（清单式 + 扫描规则）·
#4 ≈ 45 行（四个 API 责任表 + `wait_ms` + 一条代价）· #5 ≈ 40 行（A/B/C 三类的动作表 + 1 条守卫）·
#6 ≈ 30 行（CS 跨线程的判据 + 令牌违规为 0）·#7 ≈ 35 行（§10 的清单 + "README 不写状态"口径）。

★ 锚点变更清单（`AGENTS.md` §14.4）：新增 CTest `winmm-timer-service` / `winmm-timer-kill-bound` /
`winmm-stop-bound` / `winmm-second-context` / `winmm-cs-block` / `seh-second-context` /
`winmm-host-ui-gate` / `winmm-no-atomic` / `message-pump-stop`（名字以 CMake 注册为准）；
`region-layout` 新增子用例；`timer-ext` 已删除（非 AOT 路径），`kernel32-time` 的 CTest 名不变。
新需求单 id 落地前，`verify:` 一律先用"文件#用例名"占位（不写 CTest 名，避免与注册名漂移）。

---

## 9. 风险与未做（明确列出做不到 / 待核）

**做不到 / 明确偏差**

1. **guest 原子性 / TSO 未建模（v2 新增，P0-3）**：`lock` 前缀只解码不执行、`Interlocked*` 是普通
   `rd32+wr32`（`insn.h:170` / `exec_integer.cpp:414-427` / `kernel32_error_tls.cpp:185-220`）。
   本线**不做** atomic RMW，也不做 TSO store buffer。防线 = §1.7 的 C1（闭包扫描，**未做**，待实现期）/
   C2（运行期硬闸）/ C3（`--winmm-atomic-audit` 地址交集）/ C4（共享字必须在 CS 里）。
   ⚠ **残余**：C1 没扫完之前，"这条回调链可执行"只是一个**待证**的结论；arm64 宿主上 CS 外的普通
   访存顺序不可依赖。
2. **`uResolution` / `timeBeginPeriod` 不建模**（现口径；`kernel32_time.cpp:235/241` 恒返回 0）⇒ 回调
   实际抖动由宿主调度决定，不承诺与真机的 10 ms 分辨率一致。
3. **一个服务线程串行跑回调**：真 winmm 多 timer 可能并发（【平台文档】/【待核】）；本作同一时刻
   只有一个，但这是模型偏差。
4. **消息队列只建模主线程那一个**：Win32 的消息队列是每线程的；winmm 回调里调 user32 消息 API ⇒
   **响亮停**（§2.6 的 A 类），⛔ 不是"静默共享主队列"，也**不是**"实现每线程队列"。
5. **暂停与在飞回调**：暂停只阻止**新**回调；已经进入的回调会跑完（无法安全打断 guest）。
   控制层快照用 `winmm_inflight` 显式标注（§2.7），"连采两次逐位相同"只在 `inflight==0` 时成立。
6. **`TIME_KILL_SYNCHRONOUS` 的等待上界（v2 裁决）**：5 s 超时 ⇒ 返回 12 + warn，此时
   "kill 返回 ⇒ 同 id 不再跑"**不成立**（真机会一直等）。这是用"确定性"换"忠实"的显式裁决。
7. **停机 join 的上界**：10 s 超时 ⇒ 诊断 + `_Exit(6)`（新退出码）。不选"忠实死锁"（无人值守会挂死）。
   `Pause` 的锁环（§2.4）**仍未取证**（report §7 #9）：本设计只保证"有界 + 点名"，⛔ 不证明不死锁。
8. **TLS 只做"每线程值数组 + 进程级位图"，不做 destructor**：`TEB+0x2C` 指向每线程数组、
   位图在 `ProcessState::tls_bitmap_ea`（§2.5）；但 `TlsAlloc` 的 destructor 回调 / `FlsAlloc`
   的 callback **不建模**（本作不用）；`TlsAlloc` 只清**调用线程**的新槽（真机清所有线程）；
   `TlsFree` 不清值（Win32 也不清）。
9. **host→guest 重入到 D3D/GPU/字体/窗口 = 不支持（P1-13 裁决）**：`ownsCpu=false` ⇒ 拒批 / 响亮停。
   v1 §9 #11 的"`GuestCallStack` 已备、可以承接"**作废**。若将来真出现，另立单。
10. **`--trace-shims` 与第二 guest 线程互斥（P2-5）**：winmm 线程实际启动时 trace 若开 ⇒ 响亮停
    （`shims.cpp:694-698` 是多次 `fprintf` 同一 `FILE*`，跨线程逐字节不可复现；
    `thread-model-feasibility.md:339` 已给同一结论）。
11. **`liftDynCalls` 的窗口读数含 winmm（P1-3 裁决）**：保留全局 atomic，窗口 profile 的
    `liftdyn=…` 含 winmm；`dispatch-top:` 仍只主线程。都是**归因读数**，⛔ 不进判据。
12. **摘要的 SEH 计数单列**：`synthetic:` 行只保证主线程 + `winmm-seh` 两栏**分别**正确，
    ⛔ 不提供"全线程 raise 总数"（那要先定义跨线程计数的语义）。
13. **`insns` / `--max-insns` / `--time-limit` 只覆盖主线程**：winmm 回调的 guest 指令进
    `winmm_cpu_.insns`。这是**读数口径**（不是语义），摘要里单列；要改得先定义"全线程 insns"。
14. **`regions_` 的 `push_back` 无锁**：懒启动的栈/TEB/TLS 提交与 fault 路径的 `regionOf` 理论竞争
    （音频已有同一先例）。要根治得给 `regions_` 加锁——不在本设计范围。
15. **`LIFT_WATCH_SAMPLE` 的 `setWatchEa` 是进程级静态**（`runtime/watch.h:24`）：多线程下是数据竞争，
    但只在诊断档开启时使用；⛔ 不进产品判据。

**待核**

16. **`Pause`（持 `+0x7C`）→ `timeKillEvent` 等待 vs 回调（持 `+0x94`）→ `Notify` 进图**是否形成锁环
    （report §4.3 / §7 #9 未取证）。§2.4 只给上界与诊断，不给"不死锁"的证明。
17. **`TIME_KILL_SYNCHRONOUS` 在目标机是否真的生效**（report §7 #5；本 PE 只按版本 or 位）。
18. **winmm 回调里是否会发生 host→guest 重入**（例如 `Notify` 让图回调 renderer 的 guest 虚函数）：
    report §7 #9 未取证。**v2 裁决**：若发生 ⇒ 响亮停（§2.6 / 未做 #9），⛔ 不假装已备。
19. **SDL 线程亲和性**：`pumpHostEvents` 只能在主线程（`present_sdl.cpp` 的隐含契约，`present.h:14` 的
    "单线程契约"），本设计据此把消息泵限定在主线程；【待核】**未在 SDL3 文档里逐条核**。
20. **第二 `X86` 的 LTO/ABI**：本设计依赖的事实是「`lift_tick`/`lift_note_write`/`lift_dyn` 只碰传入的
    `cpu`，全局只有 `liftDynLookup`/`liftDynCountOn`/`liftDynCalls`」【已核】；**未实测**在 LTO 档
    （`split8-O2-lto-abi`）下第二上下文是否真有额外全局状态被内联共享（风险低，但属"待核"）。
21. **`--plugin` / 叠层与第二条 guest 线程**：插件只在 Present 闸门跑（主线程），**未核**是否存在插件
    路径会读 `cpu.shim` / 定时器状态。
22. **Peek 限频的 4 ms 阈值**：v1 的建议值，v2 标【待核】。判据 = SDL 泵次数 ≪ Peek 次数
    （两条计数在 `--profile` 档读），⛔ 不凭感觉定。
23. **§1.7 的 C1 闭包扫描**：`fptc` 的可达集合还没有全量算过（本设计只抽检了 `fptc` 本体与
    `sub_4D4200`）。实现期的第一件事就是补这张表，**扫完才允许把 movie 回调链标成"可执行"**。

---

## 10. 文档同步清单（只列，不实际改）

> 纪律：README 只写**不变的口径**（⛔ 不写"已实现 / 读数 / 计数"）；读数的落点是 `docs/03-emulator/`。
> 下面每行只写"现在写什么 → 要改成什么"，⛔ 本设计不动这些文件。

| 文件:行 | 现在写什么 | 要改成什么 | 触发它的条目 |
|---|---|---|---|
| `apps/emulator-lift/SCOPE.md:25` | 现行口径：「主线程 + 音频真 feeder/mixer；guest `CreateThread` 仍是伪线程」 | winmm 落地后要把这一行扩成**第二条 guest 执行流**（与音频一样是"宿主线程 + 私有 `X86`"） | §1.1 / §2.5 |
| `apps/emulator-lift/SCOPE.md:67-69` | 「线程 / 定时器队列：**不做**线程体执行 / 定时器队列的线程语义」 | 改成"`timeSetEvent` 的回调在专用宿主线程上执行；`CreateThread` 的线程体仍不执行"；区分"回调线程"与"guest 线程体" | §1.2 / §3.4 |
| `apps/emulator-lift/README.md` §2.5（`:107-148`） | 「业务单线程，只有服务线程」；「⛔ **不是通用多线程 VM**：只有音频 feeder/mixer 两条宿主线程」；「x86 TSO 没有做全局软模拟」 | 改成"三条宿主线程（音频 feeder / mixer / winmm 回调）"；补一句"winmm 回调的**可执行链受 §1.7 的四重限制**，TSO 仍未建模"；⛔ 不写任何读数 | §1.7 / §2.5 |
| `docs/03-emulator/external-docs.md:59`（偏离 #8） | 「游戏 VM 必须确定性地单线程；只有音频是被明确拆出去的两条宿主线程」 | 改成"业务仍主线程；音频与 winmm 回调是两条**受约束**的宿主执行流"；补"TSO/原子性未建模" | §1.7 / §2.5 |
| `apps/emulator-lift/docs/audio-implementation.md:278-281` | 「**不是通用并行**…若把更多 guest 代码放线程，才需要完整 TSO / 每线程 TEB-TLS」 | 把 winmm 回调写进"已经放了更多 guest 代码"的一侧，并指向 §1.7 的四重限制（⛔ 不要说"已做 TSO"） | §1.7 |
| `docs/03-emulator/contracts-win32.md:157` | 「winmm 多媒体定时器的回调语义…只有形态层，没到'对外承诺'的密度 ⇒ 未取证」 | 要么补一条 L1 合同（回调在专用线程、kill 同步、失败码），要么明确"仍不承诺，但不再是**协作式**" | §1.3 / §1.4 |
| `apps/emulator-lift/docs/movie-dshow-protocol.md:188-199` §5.1/§5.3 | 「本仓是**协作式**实现…回调是 guest 函数：⛔ 不能从宿主线程直接进」 | 改成"回调在 winmm 专用宿主线程的 guest 上下文里执行；宿主 `Receive` 仍不同步等" | §1.5 / §6 |
| `apps/emulator-lift/docs/audio-feasibility.md:61` | 「`timeSetEvent` … `add`（**协作式真定时器**）… 块边界铺帧」 | 改成"winmm 服务 + 第二 `X86`；Machine 夹具仍走旧协作式" | §3.4 |
| `apps/emulator-lift/docs/thread-model-feasibility.md:52-53` | 定时器现场「每线程（若允许多线程各自 `timeSetEvent`）」那一格 | 兑现：winmm 线程的定时器现场归**服务**，不再在 `X86::shim`；`Seh`/`GuestCallStack`/TLS 每线程 | §2.5 |
| `apps/emulator-lift/docs/thread-model-feasibility.md:29, 260-273` | 「真并行 ⇒ 必须软模拟 x86 TSO」的规则集 B | 补一行"本线**选择不建模**，改为限制可执行回调链（§1.7）"——⛔ 不改规则集本身（它是正确的方法论） | §1.7 |
| `apps/emulator-lift/docs/thread-model-feasibility.md:339` | 「真线程下**拒绝** `--trace-shims`」 | 从"建议"变成"已落地"（§1.4 的启动互斥），并写清结局是响亮停 | §2.8 #15 |
| `apps/emulator-lift/src/runtime/x86.h:114/133/181-187` 的头注 | 「协作式 / 块边界」 | 改成"Machine 夹具的旧协作式路径；AOT 不读写" | §3.1 / §3.4 |
| `apps/emulator-lift/src/shims/kernel32_time.cpp:29-33` 文件头 | 「协作式实现…dispatcher 在块边界触发」 | 改成两条路径（服务 / 夹具），并点名 `cpu.winmm` | §1.4 / §3.4 |
| `docs/03-emulator/measurement.md` M-04 | 令牌 / 等锁墙钟与 shim 计时分开看 | 补"第三条线程（winmm）的 `tokenwait` 也进同一读数；`winmm_inflight` 与 `sample` 的关系见控制层文档" | §2.7 |
| `docs/03-emulator/control-*.md`（控制层 `sample`/`screenshot` 的判据文档） | 「同一暂停点连采两次逐位相同」 | 加限定："当且仅当 `winmm_inflight == 0`" | §2.7 |
| `apps/emulator-lift/docs/aot-*.md`（如 `aot-boundary` / token 读数文档） | 边界泵 / 令牌读数 | 若文档里写了"边界泵宿主事件"⇒ 改成"Present + 消息泵"，⛔ 不动与边界泵无关的文档 | §4 |

★ 上面 16 行里，**5 行是"必须同步，否则文档与实现互相矛盾"**（SCOPE ×2 / README §2.5 /
external-docs #8 / audio-implementation），其余是"口径 / 读数落点"。
⛔ 不要把本表抄进 README（状态会过期）；它属于需求单正文或 `docs/03-emulator/`。

---

## 附录 A：本设计复核过的锚（v2）

- **`.lst`（`pnpm tools disasm-at at --ea …` 逐条读到指令原文）**：
  - `0x4D5E40 fptc proc near`（`uTimerID=8 / uMsg=0Ch / dwUser=10h / dw1=14h / dw2=18h`）、
    `0x4D5E43 mov ecx,[ebp+dwUser]`、`0x4D5E46 call sub_4D4200`、**`0x4D5E4C retn 14h`**（v2 新增的帧证据）。
  - `0x4D5EC7 call sub_4CFB20`、`0x4D5ECC add esp,14h`、`0x4D5ECF mov [esi+0C0h],eax`、
    `0x4D5ED5 test eax,eax / jz 0x4D5EB0`、`0x4D5EAB cmp eax,32h / jge 0x4D5EBC`。
  - `0x4CFB46 or [ebp+fuEvent],100h`、`0x4CFB61 call timeSetEvent`。
  - `0x4D4231 call EnterCriticalSection`、`0x4D4244 mov [esi+0C0h],eax`、
    `0x4D5EE4 call sub_4D4320`（ResetEndOfStream）、`0x4D5EEF push edi; call EnterCriticalSection`、
    `0x4D5F0B call LeaveCriticalSection`。
- **代码**：`aot_run.cpp`（`pumpSyntheticEas` ①②③ / `pumpSeh` / `fireDueTimer` / 主循环 ⑤ /
  残留在 `:872`、`:236-239` / 收口 `:1235-1274`）、`aot_host.cpp`（`prepare` 的 `va_cursor` / `addRange` /
  `ownsCpu` / 摘要 `:686-691`）、`kernel32_time.cpp`（`shimTimeSetEvent` / `shimTimeKillEvent`）、
  `kernel32_error_tls.cpp`（`tlsArrayEa` / `Interlocked*` / `GetCurrentThread`）、
  `kernel32_sync.cpp`（`CreateThread` 发号 / `CriticalSectionTable::enter/releaseAll`）、
  `insn.h` / `decode.cpp` / `exec_integer.cpp`（`lock` 解码与 RMW）、`lift_abi.cpp`（`liftDynCalls` /
  `lift_tick` / `lift_note_write`）、`aot_dispatch.cpp`（`lookupUncounted` / `g_stats` / `reset`）、
  `host_window.h/cpp`（`HostEventPump` / `get` / `setHostEventPump`）、`user32_window.cpp`
  （Peek/Get/Dispatch/Wait）、`user32_menu.cpp` / `kernel32_agerc.cpp` / `user32_input.cpp`（宿主 UI 闸门）、
  `aot_main.cpp:1548`、`present_sdl.*`、`audio.cpp`（`setupFeederContext` / `joinFeeder` / `feederEvent`）、
  `guest_call.cpp`、`seh.h/cpp`、`guest_token.h`、`x86.h`、`image.h`、`host_services.h`、`clock.h`、
  `shims.cpp`（token Guard / trace）。
- **文档**：`SCOPE.md:25/67-69`、`README.md:107-148`、`docs/03-emulator/external-docs.md:59`、
  `docs/03-emulator/contracts-win32.md:157`、`audio-implementation.md:278-281`、
  `thread-model-feasibility.md:29,52-53,260-273,339`、`movie-dshow-protocol.md:188-199`、
  `audio-feasibility.md:61`、`measurement.md` M-04。
- **需求单**：`01M7JHSEKXW8KAKB6K2RS645M7.md:20-23`（不收 shim 内部语义）、
  `01M7JHSCSEX4Q58YPY462RNJQW.md:24-28`（归组判据）、`01M7JHSDH16HCVEV4BA6NKSHN2.md:11`（点名 winmm）、
  `01M7JHSE82SRRH0QJ7G6GXRD0Y.md:22-23`（共用机制归它）、`01M7JHSDWT13XEZJHEET2BDH1C.md`（窗口/消息）、
  `01M7JHSFB2SSBBNSJ82YDED8M1`（工具/文档口径）。

## 附录 B：v2 明确**未核**的东西（⛔ 不许当结论用）

1. §1.7 的 C1 闭包：`fptc` 可达集合没有全量扫描（只抽检了 `fptc` 本体与 `sub_4D4200`）。
2. `Pause` 锁环是否真的会形成（report §7 #9）。
3. `TIME_KILL_SYNCHRONOUS` 在目标机是否生效（report §7 #5）。
4. Peek 限频的 4 ms 阈值（未测）。
5. SDL3 的线程亲和性是否只有主线程能 `pumpHostEvents`。
6. LTO 档下第二 `X86` 是否有额外共享全局。
7. `--plugin` / 叠层是否会读定时器状态。
8. 真 winmm 多 timer 是否并发（平台文档口径模糊）。
9. `winmm_stack_top` / `winmm_teb` / `winmm_tls_array` 的具体地址（待 `region-layout` 绿）。
