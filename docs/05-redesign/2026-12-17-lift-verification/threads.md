# threads — 线程清单与可达性 核实报告（2026-12-17）

> 核实范围：**线程清单与可达性**（审计 §5.2 第 1 项 / §5.3 第 3 项）。
> 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，HEAD `75ba08b7`；2026-12-17 12:09 CST）。
> 只读核验；不改 tracked 文件；不构建 / 不跑全量测试 / 不 commit / 不起子代理。
> 证据标签：**`[已核]`** = 本次独立读到/机械验证；**`[推断]`** = 从已核事实推出但未直接观测；**`[待核]`** = 未核到或需运行期。
> 锚点一律用 **EA**（不是 `.lst`/`.c` 行号）。`.lst` 的 COLLAPSED 区间本次从 PE 字节按 capstone 重解码。
> 文档只作为旁证；本次不把文档结论当已核事实。

---

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| 审计列的 5 条线程路径是否完整 | **不完整**。除审计列的 DirectSound / DShow 异步 pin / MF / winmm / CRT-ConcRT 外，还有：(a) ConcRT 计时器队列的 `CreateTimerQueue`（0x4EF4D7）与 `CreateTimerQueueTimer`（0x4EF9ED，回调 0x4EF6E3）；(b) ConcRT UMS 的 `CreateRemoteThreadEx`（经动态解析的指针 `call eax` @0x50D63E，起始 0x51194F）。这些都在 **COLLAPSED** 函数里，`.lst` 看不到指令，必须 PE 重解码 | 本次 PE 重解码：CreateThread 4 处（0x40261A、0x4B5FE4、0x4EA437、0x4EC7C8）；CreateTimerQueue 1 处；CreateTimerQueueTimer 1 处；`timeSetEvent` 1 处；动态 CreateRemoteThreadEx 1 处。见 §1.1 |
| 正常游玩实际跑哪些线程（目标程序真机） | **DirectSound 喂料/服务线程是启动路径必然创建**（成功路径）；**winmm 回调线程是条件路径**（渲染器延迟 EOS，`Delay >= 50ms` 才 arm；当前 AOT 正常路观测为 0）；**DShow 异步 pin 线程取决于 DShow 图是否调用 `IAsyncReader` 的 vtable 槽 +0x10**（当前 AOT 不调用；原程序参考环境是否调用待核；新 lift 两端都必须由 DShow shim 实现）；**MF session / CRT `__beginthreadex` / ConcRT 调度器 / 计时器队列 / UMS 线程只在 WMV/MP4 文件名进入 MF 分支时才有路径**（发行影片是 MVS*.MPG/MVB001.MPG，不触发）；user32 SetTimer 是主线程 WM_TIMER，不是线程 | §1.2、§1.3；`docs/03-emulator/winmm-thread.md`（2026-12-03 mac arm64）、`apps/emulator-lift/docs/movie-dshow-protocol.md`、`data/requirements/01M6T07SC0XN81G1MZJYJXXGV9.md` §不做 |
| 用户口径“AOT 只实现了 dsound 线程，winmm 等未实现”是否过时 | **过时**。当前 AOT（HEAD 2026-12-17）已有：(a) 音频 feeder 真宿主线程（2026-11-07 起；mac arm64 与 win32 都有读数）；(b) winmm `WinmmTimerService` 真宿主线程 + `WinmmContext` 第二 guest 上下文（2026-12-03 落地，SCOPE 2026-12-03 行、CMake 无条件源列表）。**但 guest `CreateThread` 本身仍是伪线程**（音频 start 0x4B5AA0 是唯一被接管的例外）；DShow 异步 pin、MF、CRT/ConcRT、CreateTimerQueue*、`_beginthreadex` 仍未实现/仍是伪线程 | §1.4；`apps/emulator-lift/SCOPE.md` 第25行；`docs/03-emulator/winmm-thread.md`；`git log --grep=winmm`（2026-12-03 多个提交） |
| 当前 AOT 实况：哪些真宿主线程、哪些伪线程 | 真宿主线程执行 guest 上下文：**音频 feeder**、**winmm 回调**。仅宿主线程（不执行 guest）：音频 mixer、control WS。伪线程/未实现：guest `CreateThread` 通用路径（只发句柄，不跑 start routine）、DShow 异步 pin、MF session、CRT `__beginthreadex` 线程体、ConcRT、CreateTimerQueue*、`ExitThread`/`CreateRemoteThread`/`_beginthreadex`（后一组是 loud trap） | §1.4；`src/win32-shim/kernel32_sync.cpp:1204-1260`、`1600-1612`；`src/host/audio.cpp:1386-1425`；`src/win32-obj/winmm_timers.cpp:96-132`、`254-289` |
| 平台（win x64 vs macOS arm64） | 这些线程源文件**都在无条件源列表、两端都编译**（这是编译事实；`无 #if WIN32` 不表示透传或平台语义相同）。按 `context.md`「shim 口径」（2026-12-17 用户更正）：**所有 guest 可见 Win32 接口在两端都必须由 shim 实现，不透传宿主系统；Windows 系统组件不是 guest 语义来源**；平台差异只在 shim 内部如何用宿主设施实现。公开运行读数：音频两端皆有（mac 2026-11-17/18；win32 2026-12-10）；winmm 最终指纹在 mac arm64 2026-12-03，win32 的 movie/EOS 场景文档明说尚待实测。**新方案真线程要求对两端同样成立，不能按“win 优先”处理** | §1.4.1、§5.5；`src/CMakeLists.txt:93,156-157,217,295`；`aot_host.cpp` 的 `_WIN32` 只用于 TSC/profile 与 Windows 头；`.tmp/redesign-verify/context.md` 第13-18行 |
| 对新方案支持范围的含义 | **最低必须**：真线程支持 + guest `CreateThread` / 同步原语 / 线程句柄 join，因为 DirectSound 线程在正常启动路径。**需要按宿主契约/裁决**：winmm 定时器回调（若保留参考 DirectShow 时序，由 shim 实现）、DShow 异步 pin（若 DShow shim 调用 `IAsyncReader::Request` 或采用图解码语义）。**可延后并显式设边界**：MF session、CRT `__beginthreadex`、ConcRT 调度器/计时器队列/UMS（仅 WMV/MP4 路径）；触发即 abort 或另开工单 | §1.5 |

---

## 1. 逐项核实

### 1.1 机械枚举：线程 / 线程回调的创建点

#### 1.1.1 本次机械方法（PE 重解码 + 调用图）

1. **原有 `.lst` 直接符号扫描**（2026-12-17）：
   ```bash
   grep -n -E 'CreateThread|__beginthreadex|_beginthreadex|timeSetEvent|CreateTimerQueue|CreateTimerQueueTimer|CreateRemoteThread|SetTimer' \
     corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
   ```
   得到可见的 `CreateThread` ×2（0x40261A、0x4B5FE4）、`__beginthreadex` ×1（0x47B407）、`timeSetEvent` ×1（0x4CFB61）、`SetTimer` ×2（0x4B9BBB、0x4BB50B）；`CreateTimerQueue*`、`CreateRemoteThread*` 在 `.lst` 的**指令文本**里 0 条。
2. **折叠区间重解码**（2026-12-17；脚本在 `.tmp/redesign-verify/threads/`）：
   - 从 `.lst` 抽取 `.text` 的 1519 个 COLLAPSED 区间（1397 FUNCTION + 122 CHUNK），用 capstone x86-32 从 PE 字节逐区间解码，落到 `collapsed.tsv`；共解码 60,573 条指令。2 个区间短解码（0x4E74B0/0x4E78E0，均为 `_memcpy` 族，与线程无关）。
   - 另从 `.lst` 的 3810 个 `.text` proc（`proc near`/`endp`）区间重解码展开函数（过滤在函数范围内），落到 `expanded.tsv`；用于交叉验证 IAT 引用（不是指令总数口径）。
   - 命令与工具：`scan.c` / `ranges.c`（clang + `/opt/homebrew/lib/libcapstone.dylib`），`ranges` 输出：`total insns 60573, failed/short ranges 2`。PE sha256 与 `.lst` 头一致（`1937F086…B134`）。
3. **IAT 引用扫描**：对重解码后的展开/折叠指令逐条取 `FF 15 <IAT>` 的 `MEM` 目标；对照 `.lst` 的 `.data` IAT 槽名。结果：
   - **CreateThread（IAT 0x51D164）** 4 处：`0x40261A`、`0x4B5FE4`（展开）；`0x4EA437`（`__beginthreadex` 内）、`0x4EC7C8`（`Concurrency::details::LoadLibraryAndCreateThread` 内）（折叠）。
   - **CreateTimerQueue（0x51D21C）** 1 处：`0x4EF4D7`（`Concurrency::details::GetSharedTimerQueue`，折叠）。
   - **CreateTimerQueueTimer（0x51D214）** 1 处：`0x4EF9ED`（`Concurrency::event::wait_for_multiple`，折叠）。
   - **timeSetEvent（0x51D438）** 1 处：`0x4CFB61`（`sub_4CFB20`，展开）。
   - **SetTimer（0x51D360）** 2 处：`0x4B9BBB`、`0x4BB50B`（`i`/WinMain；同线程窗口计时器）。
   - **CreateRemoteThreadEx**：**不在 IAT**；由 `Concurrency::details::UMS::Initialize` 在 `0x50D45C` 写入经 cookie 混淆的动态指针 `[0x55F19C]`（字符串 `"CreateRemoteThreadEx"` @0x53A568），`Concurrency::details::UMS::CreateRemoteThreadEx` 在 `0x50D63E` `call eax`。
   - 未发现 `_beginthreadex` / `CreateRemoteThread`（非 Ex）/ `QueueUserWorkItem` / `CreateThreadpool*` / `CreateFiber` / `SetWaitableTimer` 的导入或调用点；CRT 线程是**静态 CRT 的 `__beginthreadex`**（内部函数，不是 IAT 导入）。
4. **调用图**：本次从展开 `.lst` 的直接 call/jmp 与折叠重解码的 `CALL:target` 建图（脚本 `graph.py`，按函数起点归属）。用于下面的父/子链；`indirectCallSites` 未计入，故仅为下界（与 `disasm-fn` 的诚实项一致）。

#### 1.1.2 总表（线程/回调 → 创建点 → 用途 → 静态路径/门控 → 运行期证据 → 当前 AOT → 结论）

> “运行期证据”列：`候选` 指目标程序真机的证据（目前只有静态/需求证据的标 `待核`）；`AOT` 是当前模拟器读数。结论只给事实/选项，不替用户裁决。

| # | 线程/回调 | 创建/调度点 EA（所在函数） | start routine / 回调 | 用途 | 静态路径 / 门控 | 运行期证据 | 当前 AOT 状态 | 结论 |
|---:|---|---|---|---|---|---|---|---|
| 1 | DirectSound 喂料/服务线程 | **0x4B5FE4** `CreateThread`（`sub_4B5CF0`）；61 events 0x4B5FC0..0x4B5FD4；`ResumeThread` 0x4B5FF1；`SetThreadPriority` 0x4B6000 | **sub_4B5AA0**（0x4B5AA0），param = Sound 对象；flags=4（CREATE_SUSPENDED） | 等待 61 个 DirectSound 通知事件，喂 guest 解码器/音频环；线程体 `retn 4` | **直接链**：`_WinMain` 0x4BA890 → 0x4BB40D `call sub_417800` → 0x417C3F `call sub_406CE0` → 0x406D86 `call sub_4B5CF0` → 0x4B5FE4。门控：输入/窗口/声音初始化成功（0x417C20 / 0x417C36 两个失败分支；`sub_4B5CF0` 在 0x4B5F54 的 dsbCreateBuffer 早退在 CreateThread 之前）；正常路径 | 当前 AOT：`--audio sdl` / `--audio-dump` 的 feeder=host-thread 有读数；**AOT 不执行 0x4B5AA0 线程体**，只执行 0x4B6C30。目标真机运行期计数 `待核`（但属 boot 正常路径） | **真宿主线程**（仅当 audio enabled 且 start=0x4B5AA0；否则伪线程）；见 §1.4 | **正常路径必须支持**（最大的一条）；线程句柄在关机路径被 `WaitForSingleObject`（0x4B6522）——需要 thread handle signaled |
| 2 | DirectShow `CAsyncOutputPin` 异步 I/O 工作线程 | **0x40261A** `CreateThread`（`sub_4025F0`） | **StartAddress 0x402380** → `sub_402330`（循环 `WaitForMultipleObjects(2, [this+0x7C],[this+0x68])` + `sub_402240`） | CAsyncIo 请求工作线程 | **仅经 vtable**：`??_7CAsyncOutputPin@@6B@` @0x51D95C，槽 +0x10 @0x51D96C = `sub_402DA0` → `sub_4027F0` → `sub_402650` → `sub_4025F0` → 0x40261A。`sub_402DA0` 无直接 call 者；必须由 DShow 图/host 调 `IAsyncReader` 槽 +0x10（文档/SDK 对照名 `Request`）才进入。当前 AOT 的 DShow host 只调 `Length`(+0x20)/`SyncRead`(+0x1C)（`graph.cpp:513,518`），不调 +0x10 | **无命中读数**。当前 AOT 未调用 +0x10；原程序参考环境（Windows 真机）是否调用 +0x10 `待核`（新 lift 两端都必须由 DShow shim 实现，不透传系统 DirectShow）。`movie-dshow-protocol.md` 把 CAsyncIo/CBaseRenderer 服务线程列为伪线程不执行；`SyncRead` 实测不等线程（文档 §8-2） | **伪线程**；当前 host 路径不触发（不创建，甚至连 `sub_4025F0` 都不进入）；AOT 没有 CAsyncIo 工作线程 | **取决于 DShow shim 契约**：若 DShow shim 走图语义/调 +0x10（两端一致）⇒ 必须真线程；若沿用 `Length/SyncRead` shim 实现 ⇒ 可延后，但要把“+0x10 被调就 abort/未支持”写成边界 |
| 3 | MF session 线程 | **0x47B407** `call __beginthreadex`（`sub_47B3A0`，事件 0x47B3EA） | guest start **sub_47B200**（0x47B200）；CRT 内部 start **`_threadstartex` 0x4EA35D** | MF session 的回调/等待线程（循环调用 `sub_47A900`/`sub_47AAF0`） | **间接（MF vtable）**：`??_7MFSession@@6B@` @0x527a84 的第 4 槽（+0x10 @0x527a94）=`sub_484760` → `sub_47B3A0` → 0x47B407。MF 路径由 `sub_488DC0`（`CMovieToTexture::Init`）在 0x488E29 判 `[this+0x43C]`，=1 时走 `0x488EFD`，0x488F24 `call sub_485620`（MFSession ctor）。`[+0x43C]` 只由 `sub_487A80` 写：0x487A90 先置 0，0x487A8A/0x487AA6 `strstr(...,"WMV")`/`"MP4"` 命中才在 0x487AB8 置 1（`sub_487A80` 唯一调用者就是 `sub_488DC0` @0x488E24） | 发行影片 `MVS*.MPG` / `MVB001.MPG`（MPEG-1 PS）不含 WMV/MP4 ⇒ **不进入 MF**；`data/requirements/01M6T07…` §不做与 `docs/03-emulator/residual-api/3d-gap.md` #7 均这么定。运行期 WMV/MP4 场景 `待核`（无该资产） | **伪线程**：guest `__beginthreadex` 是静态 CRT，内部 `CreateThread` 走 AOT 伪线程；`_beginthreadex` 的 IAT shim 是另一个未实现项，不影响此路径。MF 侧 `MFCreate*` 在 AOT 多为 E_FAIL | **正常发行资产不触发**；可延后/明确边界（若支持 WMV/MP4 则必须真线程 + CRT 线程包装） |
| 4 | 静态 CRT `__beginthreadex`（通用线程包装） | **0x4EA437** `call CreateThread`（`__beginthreadex` 0x4EA3C2，折叠 0xA0 字节） | **`_threadstartex` 0x4EA35D**（折叠 0x64）→ 用户 start（MF 是 0x47B200） | CRT 线程入口包装：构造 CRT thread block、调 start、退出清理 | 折叠块；**直接调用者只有 `sub_47B3A0`（MF）**（本次折叠重解码调用图；`disasm-fn callers` 对折叠函数无调用边）。`CreateThread` 调用在 0x4EA437；参数 push 在 0x4EA42C `push 0x4EA35D` | 无正常路径命中（仅 MF） | 0x4EA437 是 lifted guest 代码 ⇒ 调到 `CreateThread` 伪线程；start 不执行 | **仅 MF**；可延后 |
| 5 | ConcRT 调度器/线程池线程 | **0x4EC7C8** `call CreateThread`（`Concurrency::details::LoadLibraryAndCreateThread` 0x4EC78B，折叠 0x74） | 9 个调用点各自传 start（见 §1.1.3） | ConcRT 调度器 worker / oversubscribe / exit tracking / UMS 背景线程等 | 折叠块。**直接调用者 9 个**（均 ConcRT 内部）；其中 `SchedulerBase::RegisterForExitTracking` 的调用链可由 MFSession ctor 触发：`sub_485620` → `0x4EAFFE` `_TaskCollection::_TaskCollection` → 0x4EA7FB `SchedulerBase::CurrentContext` → 0x4FC282 慢路径 chunk → 0x4FBCBB `AttachExternalContext` → 0x4FB82F `GetExternalContext` → 0x509D4B → 0x4FC6E8 `RegisterForExitTracking` → 0x4EC78B → 0x4EC7C8 `CreateThread`（start 0x4FC63D）。因此 **MF 分支一构造 MFSession 就可能已经起 ConcRT 线程**（不必等播放成功） | 无正常路径命中；发行资产不选 MF | AOT 没有 ConcRT 线程实现；即使 guest 调到，`CreateThread` 也只伪线程；`CreateTimerQueue*` 仍 unimplemented | **仅 MF/ConcRT**；可延后，但需明确“MF 分支 = 不支持（abort）” |
| 6 | ConcRT UMS 线程 | **0x50D63E** `call eax`（`Concurrency::details::UMS::CreateRemoteThreadEx` 0x50D615，折叠 0x2D）；指针 [0x55F19C] 在 `UMS::Initialize` 0x50D45C 由 `"CreateRemoteThreadEx"` 0x53A568 动态解析（cookie 解码 helper 0x4EC87A） | **UMSThreadProxy::UMSThreadProxyMain 0x51194F**（在 0x511BC0 `push 0x51194F` 传入；参数 `GetCurrentProcess()`） | UMS virtual processor 线程 | 折叠块；直接调用者 `UMSThreadProxy` ctor（0x5119D1 区域）→ 0x50D615；UMS 调度器由 ConcRT UMS 路径启动（只有 ConcRT 才有） | 无可达证据 | 无实现；UMS 不会在正常路径启动 | **仅 ConcRT UMS**；可延后 |
| 7 | ConcRT 计时器队列工作线程 | **0x4EF4D7** `call CreateTimerQueue`（`GetSharedTimerQueue` 0x4EF4AF，折叠 0xA3）；**0x4EF9ED** `call CreateTimerQueueTimer`（`Concurrency::event::wait_for_multiple` 0x4EF7BD，折叠 0x299） | 系统计时器队列回调 **0x4EF6E3** `MultiWaitBlock::DispatchEventTimer`（0x4EF9DE `push 0x4EF6E3`）；param=esi | ConcRT `event::wait_for_multiple` 的有限超时投递 | 折叠块；`wait_for_multiple` 的调用者 `_TaskCollection::_FullAliasWait` / `event::wait`（ConcRT 内部）。只有 ConcRT 事件等待才会到 | 无正常路径命中 | `CreateTimerQueue`/`CreateTimerQueueTimer` 在 AOT 是 `addUnimplemented`（kernel32_sync.cpp:1608-1611），没有服务线程；正常路径不触发 | **仅 ConcRT**；可延后 |
| 8 | winmm 多媒体定时器回调线程 | **0x4CFB61** `call timeSetEvent`（`sub_4CFB20` 包装器）；回调 `fptc` **0x4D5E40** | `fptc` 0x4D5E40 → `sub_4D4200`（加锁、清 timer id、调渲染器 vtable+0x60）；`TIME_ONESHOT` + `TIME_KILL_SYNCHRONOUS` | 渲染器延迟 EOS（`EC_COMPLETE`）投递；one-shot；不是逐帧调度 | **仅经渲染器 vtable**：`??_7CMovieTextureRenderer@@6B@` 槽 +0x60 @0x5285DC = `sub_4D5E50`；由 `Receive`（0x4D415B）/`EndOfStream`（0x4D3D2D）/`StartStreaming`（0x4D43A6）/回调自身（0x4D4251）调用。`sub_4D5E50` 0x4D5EAB `cmp eax,32h; jge 0x4D5EBC`：**Delay >= 50ms 才 arm**，否则 0x4D5EB2 `call sub_4D4270` 直接 `Notify(EC_COMPLETE)`；0x4D5EC7 `call sub_4CFB20` → 0x4CFB61 | AOT 正常路读数：**0 次 arm**（`docs/03-emulator/winmm-thread.md` §2/§3，2026-12-03 mac arm64）；`timeSetEvent` 只在 EOS 提前 ≥50ms 时走的分支为 `[根据静态+文档的推断]`；真机正常路计数 `待核`。AOT 服务实现本身有 CTest（`winmm-timer-service` 等），但正常路未被臂 | **真宿主线程**：`WinmmTimerService` 专用线程 + `WinmmContext` 第二 guest 上下文；`timeSetEvent` shim 路由到服务（`kernel32_time.cpp:300-318`）。当前正常路径不 arm，但实现存在 | **条件路径，必须裁决**：若新方案保留目标程序的 DShow 时序/真实 EOS 到达时刻，则需支持；若 host 像当前 AOT 那样同步投递 EOS，可延后，但应把“不 arm 是宿主偏差”写清 |
| 9 | user32 窗口计时器（**不是线程**） | **0x4B9BBB**（WndProc `sub_4B92F0` 的 WM_MOUSEMOVE 分支；`SetTimer(hWnd,1,100,NULL)`）、**0x4BB50B**（`_WinMain` 进主循环前 `SetTimer(hWnd,2,10000,NULL)`）；`WM_TIMER` 消费 0x4B99B7 | `lpTimerFunc=NULL`；WM_TIMER 由主线程 `DispatchMessageA` 送入 WndProc | UI 鼠标等待/10s 心跳（`SetThreadExecutionState` 等） | 直接 IAT 调用；同主线程消息循环 `sub_412290`（WinMain 0x4BB517 `call sub_412290`） | 正常路径使用；AOT `WindowManager` 在主线程 pump WM_TIMER（`host_window.cpp`），无独立线程 | AOT 同线程实现；`lpTimerFunc` 忽略（本作两处都 NULL） | **不属于线程**；不应计入“guest 线程清单”，但回调路径要保留 |

**不是线程的其他 host→guest 回调**（避免和上面混淆）：`WndProc` 0x4B92F0（窗口线程）、`EnumFontFamiliesExA` 回调 `Proc` 0x45EAC0（调用线程）、`_set_se_translator` 0x4539B0、`_set_new_handler` 0x453A00、`_atexit` 回调、COM/vtable 回调、`sub_4D5710` 对 `[this+0x58]/[this+0x54]` 事件的等待（无 guest `CreateThread` 站点；见 §2）。

#### 1.1.3 `LoadLibraryAndCreateThread` 的 9 个直接调用点与 start routine

> 全部为折叠块内调用（`.lst` 无指令），来自本次 `collapsed.tsv`。该函数只把 6 个参数原样转给 `CreateThread`（0x4EC7C8），所以 `start` 是调用点传入的立即数。

| 调用点（函数起点） | start routine EA | 用途（函数名） |
|---|---:|---|
| `SchedulerBase::RegisterForExitTracking`（0x4FC6E8） | 0x4FC63D `SchedulerBase::BackgroundThreadProc` | 进程退出跟踪 |
| `ResourceManager::CreateDynamicRMWorker`（0x501B38） | 0x5019A4（包装 `sub_5018A5`） | 动态资源管理 worker |
| `UMSThreadScheduler::InitializeSchedulerEventHandlers`（0x50979F） | 0x509784 | UMS 调度器事件线程 |
| `ThreadScheduler::InitializeSchedulerEventHandlers`（0x50B313） | 0x50B2F8 `ThreadScheduler::BackgroundOversubscribeManagerProc` | 线程调度器 oversubscribe 管理 |
| `Transmogrificator::Transmogrificator`（0x50ECE7） | 0x50ECCC `Transmogrificator::TransmogrificatorMain` | 线程代理转换 |
| `UMSBackgroundPoller::UMSBackgroundPoller`（0x50EEC6） | 0x50EEAB（包装 `sub_50EDE4`） | UMS 背景轮询 |
| `UMSFreeVirtualProcessorRoot::CreatePrimary`（0x512722） | 0x512686 `UMSFreeVirtualProcessorRoot::PrimaryMain` | UMS 主虚拟处理器 |
| `TransmogrifiedPrimary::Initialize`（0x512D85） | 0x512D0C `TransmogrifiedPrimary::PrimaryMain` | 转换后主线程 |
| `ThreadProxy::ThreadProxy`（0x512F83） | 0x512F49（线程代理入口包装） | 线程代理 |

> 另有 `CreateThread` 的调用者 `0x4EA437`（CRT）与 `0x4EC7C8`（ConcRT）已列；`CreateRemoteThreadEx` 动态解析见 §1.1.1。

### 1.2 静态可达性：PE entry → CRT startup → `_WinMain` → 主流程

**入口链（从 PE 字节重解码）**：
- PE `AddressOfEntryPoint` = RVA 0xEDBDE → VA **0x4EDBDE**。折叠函数 `start`（0x4EDBDE，0x0A 字节）：
  `0x4EDBDE call 0x5044C4`（`___security_init_cookie`）`0x4EDBE3 jmp 0x4EDA71`（`___tmainCRTStartup`）。
- `___tmainCRTStartup`（0x4EDA71，折叠 0x16D 字节）在 **0x4EDB86 `call 0x4BA890`**（`_WinMain@16`）；前面是 CRT 初始化/条件错误分支（例如 0x4EDAEC/0x4EDAFD 等失败时调用 0x4EDA48；正常继续），`_WinMain` 后 0x4EDB94/0x4EDBC4 是退出/终止辅助。
- `_WinMain@16` 0x4BA890：
  - **0x4BAA2E `call sub_415640`**：注册命令处理函数（含 `offset sub_4237B0` @0x416AF6 等；见下）；之后 **0x4BB517 `call sub_412290`**（主循环）。
  - **0x4BB40D `call sub_417800`**：声音/输入初始化（DirectSound 线程链，见 §1.2.1）；`eax==0` 时 0x4BB41A `jz 0x4BB09C`（错误路径）。
- 主循环 `sub_412290`（0x412290）执行脚本/命令/消息泵；`CMovieToTexture` 的 Open/Init 等函数没有来自 WinMain 的直接 call 边，而是通过函数指针/脚本命令间接进入（见 §1.2.3）。

#### 1.2.1 DirectSound 线程（路径 1）：直接链 + 门控

```
0x4BA890 _WinMain@16
  -> 0x4BB40D call sub_417800
       -> 0x417C3F call sub_406CE0
            -> 0x406D86 call sub_4B5CF0
                 -> 0x4B5FE4 call CreateThread  (start = sub_4B5AA0)
                 -> 0x4B5FF1 call ResumeThread
                 -> 0x4B6000 call SetThreadPriority
```
- **条件/错误路径**：0x417C20/0x417C36 是输入初始化失败分支；`sub_406CE0` 在 0x406D86 调 `sub_4B5CF0`，返回后 0x406D8B `cmp eax,1`，非 1 时在 0x406D90 弹“DirectSound 不可用”提示。`sub_4B5CF0` 内 CreateThread 在 0x4B5FE4；早退 0x4B5F54（dsbCreateBuffer 失败）在 CreateThread 之前 ⇒ **正常成功路径才会到 CreateThread**。
- **门控**：`sub_4B5CF0` 先建 61 个自动复位 event（0x4B5FC0 循环）；`dsbCreateBuffer` 失败在 0x4B5F54 早退（0x4B5F2B 错误串，位于 CreateThread 之前）；正常成功到 0x4B5FE4。`CreateThread` flags=4（0x4B5FDA push 4）⇒ 线程起始为挂起，0x4B5FF1 `ResumeThread` 启动。
- **线程体**：`sub_4B5AA0` 0x4B5AB6 `WaitForMultipleObjects(61)`，0x4B5B03 `call sub_4B6C30`；`retn 4`（0x4B5B3E）正常返回，不需要 `ExitThread`。
- **关机路径**：`sub_4B6522`（在 0x4B64F0 区域）`WaitForSingleObject` 等 `[Sound+0x518]` 的线程句柄（`SetEvent([+0x514])` 后），所以新线程实现必须让线程句柄在 start routine 返回时 signaled（`[推断]` 对真实线程；`[已核]` 静态调用）。

#### 1.2.2 DShow 异步 pin 线程（路径 2）：vtable 间接链

```
_WinMain 0x4BAA2E -> sub_415640 注册函数指针表（命令处理）
  (实际脚本派发为间接调用；不是直接 call 边)
  -> 0x4237B0 等 5 个处理函数 -> 0x489230 CMovieToTexture::Open
       -> 0x48956A call sub_485F00 (CStreamReader ctor; 其中 0x485F4D 安装 CStreamReader vtable)
       -> source pin 的 CAsyncOutputPin vtable @0x51D95C
            +0x10 slot @0x51D96C = sub_402DA0
              -> sub_4027F0 -> sub_402650 -> sub_4025F0 -> 0x40261A CreateThread
```
- **直接 call 边缺失**：`sub_402DA0`（vtable 槽 +0x10）无直接调用者；`sub_4025F0` 的唯一直接调用者 `sub_402650`，`sub_402650` 只由 `sub_4027F0` 调，`sub_4027F0` 只由 `sub_402DA0` 调。⇒ 只能由 **DShow 图/host 调 source pin 的 vtable +0x10** 触发。
- **当前 AOT 不调用 +0x10**：`apps/emulator-lift/src/win32-obj/dshow/graph.cpp:513,518` 只调 `kAsyncVtblLength (0x20)` / `kAsyncVtblSyncRead (0x1C)`；`dshow.h:109-110` 定义这两个槽。因此当前 AOT 的正常 DShow 路径不进入 `sub_402DA0`，也不调用 `sub_4025F0`/CreateThread。
- **原程序参考环境（Windows 真机）**：如果参考系统的解码 filter 通过 `IAsyncReader` 槽 +0x10 拉数据，则该线程会被创建；**本次未在参考环境验证** ⇒ `[待核]`。但静态上只发现这一条进入 `sub_4025F0` 的链。**新 lift 两端都必须由 shim 提供等价图语义，不能调用系统 DirectShow。**
- `CMovieToTexture::Open` 的 5 个直接调用者：0x4237B0/0x4246B0/0x424DA0/0x424FA0/0x4255E0（`disasm-fn callers 0x489230`），它们由 WinMain 在 0x4BAA2E 调 `sub_415640` 写入的函数指针表（例如 0x416AF6 `mov [esi+0A58D8h], offset sub_4237B0`；其余见 `grep` 0x416C7C/0x416CE0 等）调度；**这是间接调用，静态 call 图不给出边**，但运行期 LOGO/OP 影片播放在正常路（`docs/03-emulator/winmm-thread.md` §3 的 LOGO probe）证明了影片路径可达。

#### 1.2.3 MF session / CRT / ConcRT（路径 3–7）：仅 WMV/MP4 分支

- `CMovieToTexture::Init` = `sub_488DC0`（0x488DC0）由上述 5 个电影处理函数在 0x42386A/0x42476A/0x424E5A/0x42505A/0x42569A 调用（各有 `call sub_488DC0` 与 `call sub_489230`）。
- 0x488E24 `call sub_487A80(this, Str)`：`sub_487A80`（0x487A80）先把 `[this+0x43C]=0`（0x487A90），再 `strstr(Str,"WMV")`（0x487A8A）/`strstr(Str,"MP4")`（0x487AA6）；命中则 0x487AB8 置 1。
- 0x488E29 `mov eax,[this+0x43C]`; 0x488E31 `jnz loc_488EFD`。`loc_488EFD` 0x488F00 `cmp eax,1`; 0x488F0B `operator new(0x668)`; **0x488F24 `call sub_485620`**（MFSession ctor）；随后 0x488F3C `call sub_4803B0`（MFStartup）——注意 **MFSession ctor 在 MFStartup 之前**，ctor 已构造 `_TaskCollection`/`unbounded_buffer`。
- MFSession ctor 0x485620 在 0x485681 `call 0x4EAFFE`（`_TaskCollection::_TaskCollection`）；0x4856A4 安装 `??_7?$unbounded_buffer@_N@Concurrency@@6B@`；`_TaskCollection` ctor 0x4EAFFE 在 0x4EB040 `call 0x4EA7FB`（`SchedulerBase::CurrentContext`），首次使用走 0x4FC282 慢路径 → 0x4FBCBB → 0x4FB82F → 0x509D4B → 0x4FC6E8 → 0x4EC78B → 0x4EC7C8 `CreateThread`（start 0x4FC63D）。⇒ **MF 分支一构造 MFSession 就可能有 ConcRT 线程**；不仅是“播放时”。
- MFSession 的线程创建：`??_7MFSession@@6B@` @0x527a84 的槽 +0x10 = `sub_484760`（0x484760）→ `sub_47B3A0`（0x47B3A0）→ 0x47B407 `call __beginthreadex` → 0x4EA3C2 → 0x4EA437 `call CreateThread`（start `_threadstartex` 0x4EA35D → 0x47B200）。
- **发行资产门控**：`data/requirements/01M6T07SC0XN81G1MZJYJXXGV9.md` §不做：MF/EVR/DXVA2 仅名字含 `WMV`/`MP4` 才可达；发行影片是 MPEG-1 PS；`docs/03-emulator/residual-api/3d-gap.md` #7 同；`docs/03-emulator/winmm/report.md` §7 #6 承认未在真机确认影片触发点。安装树 `APPEND01.AAI` 中可见 `.MPG` 字符串（2026-12-17 `strings` 查），没有 WMV/MP4；`docs` 记录影片资产 `MVS*.MPG`/`MVB001.MPG`。⇒ **正常发行资产不进入 MF 分支**（`[已核]` 静态；`[待核]` 若存在未列出的 WMV/MP4 文件）。
- ConcRT 的其余 8 个 `LoadLibraryAndCreateThread` 调用者及 UMS/计时器队列都只在 ConcRT 内部；本次扫描未发现其他游戏/业务对象直接构造 ConcRT 公共对象（`_TaskCollection` 构造仅 0x485620；`event` 仅由 `_TaskCollection` 构造；`unbounded_buffer` 构造点在 MFSession 区段 0x48500B/0x4856A4）。⚠ 注意 `sub_4C87B0`（Live2D `DDTexture` vtable 方法）对 `0x4C5AC0` 的调用经字节核对只有 `mov [ecx+0x78], eax; ret 4`（一个字段 setter；符号名是 `Concurrency::details::SchedulerProxy::SetQueueLength`）。它**很可能是 ICF 同代码折叠**（`[推断]`），不能据此认定 ConcRT 初始化/线程；`0x4CF500` 的 `InitialThreadParam::~InitialThreadParam` 也是 `if(*p) CloseHandle(*p)` 的小函数，不能据此推出 ConcRT 线程。

#### 1.2.4 winmm 回调（路径 8）：渲染器 vtable + Delay 门控

```
电影路径（脚本/命令 -> CMovieToTexture）
  -> renderer CMovieTextureRenderer 对象 (vtable 0x52853C 等)
  -> Receive 0x4D4000 / EndOfStream 0x4D3D00 / StartStreaming
       -> call vtable+0x60 (0x4D415B / 0x4D3D2D / 0x4D43A6)
          -> sub_4D5E50
               0x4D5EAB cmp eax,32h  ; eax = Delay(ms)
               if eax < 50: 0x4D5EB2 call sub_4D4270 (Notify EC_COMPLETE)
               if eax >= 50: 0x4D5EBC push 0 -> 0x4D5EC7 call sub_4CFB20
                    -> 0x4CFB61 call timeSetEvent (fptc=0x4D5E40)
```
- 事实：`sub_4D5E50` 无直接调用者，只有 3 个渲染器 vtable 的取址（`??_7CMovieTextureRenderer@@6B@+0x60` @0x5285DC；`CBaseRenderer`/`CBaseVideoRenderer` 同类槽）；0x4CFB20 是唯一 `timeSetEvent` 包装器（+ 0x4CFB46 在 XP+ 加 `TIME_KILL_SYNCHRONOUS`）；`sub_4D4200` 回调主体、`sub_4D4320` timeKillEvent 包装。详见 `docs/03-emulator/winmm/report.md` §1-§3（2026-12-03 真机取证文档；其平台先验需分开看：PE 静态，线程语义是平台文档）。
- **正常路读数**：`docs/03-emulator/winmm-thread.md` §2/§3（2026-12-03，mac arm64）：FELLOW/REIGN 不 arm（`synthetic: 定时器回调=0`）；LOGO 自然片长 probe 也 `timeSetEvent` 0 次、`synthetic=0`；原因是 EOS 的 `Delay=(m_tStart+m_SignalTime−clock)/10000 < 50ms` ⇒ 直接分支。该文档也明确“不能据此声称 EOS 回调已在线程上跑过；待 win32 / 慢路径 / 强制延迟场景实测”。⇒ 目标真机的 winmm arm 次数 `[待核]`，但静态门控 `[已核]`。
- **当前 AOT**：`WinmmTimerService` 专用 `std::thread`（`winmm_timers.cpp:121`），`WinmmContext` 第二 guest 上下文（`winmm_context.cpp`），`timeSetEvent` 在 `cpu.winmm != nullptr` 时走服务（`kernel32_time.cpp:300-318`）；当前正常路 0 命中；CTests（`winmm-timer-service` 等）验证服务但非正常游戏触发。

#### 1.2.5 user32 计时器（路径 9）：不是线程

- `SetTimer` 两处均为直接 IAT 调用（`call [0x51D360]`），`lpTimerFunc=NULL`；`WM_TIMER` 0x113 由 `sub_4B92F0` 在 0x4B99B7 消费，`DispatchMessageA` 在主循环 `sub_412290` 0x4123DD，属于主线程。`KillTimer` 6 处（0x4B92D4/0x4B9674/0x4B981E/0x4B9BD0/0x4B9D80/0x4B9DBF）。
- 另外 `SetThreadExecutionState` 是 `_WinMain` 动态 `LoadLibraryA("KERNEL32")`+GetProcAddress 后调用的 win32 API（0x4BB450-0x4BB467），不是线程。`CreateSemaphoreA` 单实例守卫不是线程。

### 1.3 正常游玩路径：哪些真的会跑

> 分开写“目标程序真机（本 PE + 平台语义）”与“当前 AOT”（后者是模拟器实现，不是真机前提）。不把静态可达当运行期可达。

#### 1.3.1 目标程序正常路径（证据分级）

| 线程/回调 | 正常路径是否触发 | 证据 / 门控 | 标签 |
|---|---|---|---|
| 主线程 | 是 | `_WinMain`/主循环 `sub_412290`；所有正常初始化/脚本/窗口循环 | `[已核]` 静态 + 运行期（AOT 行为） |
| DirectSound 线程 | **是**（声音初始化成功） | 直接链 0x4BB40D→0x417C3F→0x406D86→0x4B5FE4；`sub_406CE0` 失败时才 0x406D90 弹窗；输入/声音正常时创建 | `[已核]` 静态；真机运行期计数 `[待核]` |
| winmm `timeSetEvent` 回调线程 | **条件**（Delay≥50ms 的延迟 EOS）；当前 AOT 正常路 0；真机可能因 DShow 缓冲/异步而命中 | 0x4D5EAB 分支；AOT 读数 0（2026-12-03 mac）；`winmm-thread.md` 要求真机/慢路验证 | `[已核]` 静态；运行期 `[待核]` |
| DShow CAsyncOutputPin 工作线程 | **条件**：取决于 DShow 图是否调 `IAsyncReader` slot +0x10（0x402DA0）。当前 AOT host 否；原程序参考环境（Windows 真机）未测；新 lift 两端都必须由 shim 实现 DShow（不透传系统 DirectShow） | vtable @0x51D95C +0x10 = 0x402DA0；`sub_4025F0` 仅由此链；当前 AOT `graph.cpp:513,518` 只调 +0x1C/+0x20 | `[已核]` 静态；真机 `[待核]` |
| MF session 线程 | **否**（仅 WMV/MP4） | `[+0x43C]` 置 1 的条件 `strstr(WMV/MP4)`（0x487A8A/0x487AA6/0x487AB8）；发行影片 MVS*.MPG；需求 §不做 | `[已核]` 静态；异常资产 `[待核]` |
| CRT `__beginthreadex` 线程体 | **否**（仅 MF） | 唯一调用者 `sub_47B3A0` | `[已核]` 静态 |
| ConcRT 调度器/计时器队列/UMS 线程 | **否**（仅 MF/ConcRT 使用） | `_TaskCollection` 构造仅 MFSession ctor（0x485620）；MFSession 仅 MF 分支；ConcRT 内部调用链见 §1.2.3 | `[已核]` 静态（下界）；间接/其它库使用 `[待核]` |
| user32 SetTimer/WM_TIMER | 是（主线程） | 0x4BB50B/0x4B9BBB；WM_TIMER 0x4B99B7；非独立线程 | `[已核]` 静态 |

**正常游玩（已发行资产）结论**：至少 **主线程 + DirectSound 线程** 是正常启动/游玩必须；**winmm 回调**在目标时序中可能作为条件分支出现；**DShow 异步 pin** 取决于 DShow shim 的实现契约（两端都必须 shim）；**MF/CRT/ConcRT** 不在正常发行资产路径（进入条件是 WMV/MP4 文件名，且新 lift 两端都必须由 shim 实现 MF/winmm 等 guest 可见接口）。 
注意：即使当前 AOT 可在不执行 DShow 异步 pin / 不 arm winmm 的情况下把影片/音频跑起来，这也是 **host shim 的契约选择**，不能当成“目标程序正常路径没有这些线程”的证明。

#### 1.3.2 当前 AOT 正常路径（运行期实况）

- **音频 feeder**：`docs/03-emulator/audio.md`（2026-11-17/18 mac arm64）与 `docs/03-emulator/aot-audio-feeder-e2e.md`（2026-12-10 win32，`fills=47/47/46`、`underruns=0`）显示：`--audio sdl` / `--audio-dump` 时 `feeder=host-thread`，音频 ring 由 feeder 真线程跑 guest `sub_4B6C30`；`--audio off` 无 feeder。`apps/emulator-lift/SCOPE.md` 第25行记录当前口径；README §2.5 仍是“guest CreateThread 伪线程”。
- **winmm**：`winmm-thread.md` 的 FELLOW/REIGN/movie probe 全部 `timeSetEvent`/`synthetic=0`；服务线程在这些 normal runs 不存在（未 arm）；实现本身已落地。
- **DShow**：当前 AOT 正常 movie 走 host `Length`/`SyncRead`（`graph.cpp`）；伪线程不执行 CAsyncIo 线程体；`movie-dshow-protocol.md` §5.4 明确“CAsyncIo/CBaseRenderer 的服务线程不执行”。
- **MF/ConcRT**：正常资产不触发；AOT 的 MF shims 大多 `E_FAIL`。
- **guest CreateThread**：boot 的音频 `CreateThread(0x4B5AA0)` 由 `AudioEngine` 接管；其余 `CreateThread` 是伪线程；`docs/03-emulator/scripts/SC0000.md:215` 记录“唯一 CreateThread 在 boot（音频喂料）”。

### 1.4 当前 AOT 实现对照（代码 + 符号；不只信文档）

#### 1.4.1 平台实况（win x64 / macOS arm64）

- 源列表：`apps/emulator-lift/src/CMakeLists.txt:93`（`host/audio.cpp`）、`:156-157`（`win32-obj/winmm_context.cpp`、`winmm_timers.cpp`）、`:217`（`win32-shim/kernel32_sync.cpp`）、`:295`（`aot/aot_winmm.cpp`）**无 `#if(WIN32)` 包围**。`aot_host.cpp` 的 `_WIN32` 条件仅用于 TSC profile/Windows 头（`aot_host.cpp:22,25` 等），不是线程实现。
- 结论：**audio feeder/mixer、winmm service/context、guest CreateThread shim 在 win x64 与 macOS arm64 都编译、都可执行**（编译事实；不等于平台语义可由系统组件提供）。按 `context.md`「shim 口径」（2026-12-17）：所有 guest 可见 Win32 接口在两端都必须由 shim 实现、不透传宿主系统；两端同样需要真线程支持新方案。`WinmmTimerService` 用 `std::thread`（`winmm_timers.cpp:121`），`AudioEngine` 用 `std::thread`（`audio.cpp:1362,1621`），无平台条件。
- 运行期读数平台：音频 feeder mac arm64（`audio.md` 2026-11-17/18）与 win32（`aot-audio-feeder-e2e.md` 2026-12-10）；winmm 最终指纹 mac arm64（`winmm-thread.md` 2026-12-03）；winmm 的 movie/EOS 路径 **win32 尚待实测**（文档明说）。
- `SCOPE.md` 第25行（当前口径，2026-12-03）：“主线程 + 音频真 feeder/mixer + winmm 回调线程；guest `CreateThread` 仍是伪线程”；`ExitThread`/`FreeLibraryAndExitThread`/`CreateRemoteThread`/`_beginthreadex`/`CreateTimerQueue*`/`DeleteTimerQueueTimer` 仍 loud fail。**此口径已包含 winmm，故审计中“只实现 dsound 线程、winmm 未实现”的转述与当前树不符**（winmm 实现提交见 `git log --oneline --date=short --grep=winmm`：2026-12-03 的 `503999cc`、`12bb0b64`、`0a1ad748` 等）。

#### 1.4.2 逐路径 AOT 状态

| 路径 | AOT 代码/符号 | 当前行为 | 是否真宿主线程 | 平台 |
|---|---|---|---|---|
| guest `CreateThread`（通用） | `kernel32_sync.cpp:1204-1260` `shimCreateThread`；`PseudoThread` 只存 start/param/id/suspend；`tests/sync_ext.cpp` ⑧ | 只发句柄和 guest id；**不执行 lpStartAddress**；`ResumeThread` 递减挂起计数，`SetThreadPriority` 只记账；不 abort。日志写明“不执行 start routine（SCOPE §1 伪线程）” | 否（伪线程） | 两端相同（无 #ifdef） |
| 音频 start=0x4B5AA0 | `audio.cpp:1386-1425` `registerFeeder`；`kernel32_sync.cpp` `shimCreateThread` 的 `audio_owned` 分支、`resumeFeeder`（1265-1285） | 仅当 `cpu.audio`、`enabled()`、start=0x4B5AA0、Sound 参数可读时接管；`ResumeThread` 启动 `std::thread` feeder，执行 guest `sub_4B6C30`（`runAotFeederGuest`）；**不执行 0x4B5AA0 的 12 段控制流**；`--audio off` 且无 dump ⇒ `enabled()==false` ⇒ 仍伪线程 | 是（宿主 feeder 线程；guest 上下文；非完整 guest 线程体） | 两端相同；有 mac/win 读数 |
| winmm `timeSetEvent` 回调 | `WinmmTimerService`（`winmm_timers.cpp`）、`WinmmContext`（`winmm_context.cpp`）、`AotWinmmRunner`（`aot_winmm.cpp`）、`shimTimeSetEvent`（`kernel32_time.cpp:300-318`） | 第一次 `timeSetEvent` 懒起服务线程；回调在第二 `X86`/TEB/TLS/Seh 上下文执行 guest `fptc`；正常路未 arm（AOT 读数 0）；CTest `winmm-timer-service` / `winmm-second-context` / `winmm-cs-block` / `seh-second-context` 等覆盖服务/上下文 | 是（winmm 服务线程；guest 回调上下文） | 两端相同；最终指纹读数在 mac arm64 |
| DShow 异步 pin（0x40261A） | `kernel32_sync.cpp` 伪线程；`dshow` 模块只调 guest 的 Length/SyncRead（`graph.cpp:513,518`） | `sub_4025F0` 未被调用（host 不调 vtable +0x10）；即使调用，CreateThread 也伪线程、start 不执行；`movie-dshow-protocol.md` §5.4 将 CAsyncIo/CBaseRenderer 服务线程视为不执行；AOT 的 DShow 主机路径是同步读 | 否（伪线程 / 当前不触发） | 两端相同 |
| MF session 线程（0x47B407） |  guest `__beginthreadex` 是 lifted 静态 CRT；`kernel32_sync.cpp:1602` 的 `_beginthreadex` IAT shim unimplemented（此路径不经过它）；`mf_video.cpp` 的 MF 包装多为 E_FAIL | guest `__beginthreadex`→`CreateThread` 伪线程；start 不执行；MF 路径本身在 AOT 多数失败 | 否（伪线程） | 两端相同 |
| CRT/ConcRT 内部线程（0x4EA437/0x4EC7C8） | 无 ConcRT 线程实现；`CreateThread` 伪线程；`CreateTimerQueue*` 是 `addUnimplemented`（`kernel32_sync.cpp:1608-1611`） | 正常资产不触发；若 MF/ConcRT 被走到，会命中伪线程/CreateTimerQueue loud trap | 否 | 两端相同 |
| UMS `CreateRemoteThreadEx` (0x50D63E) | 无实现；`CreateRemoteThread` 是 `addUnimplemented`，但此路径是动态导入（非 IAT） | 正常路径不触发 | 否 | 两端相同 |
| user32 `SetTimer`/`WM_TIMER` | `user32_window.cpp` → `WindowManager::setTimer` / `pumpTimers`；`lpTimerFunc` 忽略 | 主线程消息泵投递 WM_TIMER；不是线程 | 否（主线程） | 两端相同 |
| 仅宿主线程 | `audio.cpp` mixer `mixLoop`（`startMixThread`）、`control_ws.cpp` control WS thread | 不执行 guest 代码；mixer 读 guest 环但非 guest 执行上下文；不作为 guest 线程 | — | 两端相同 |

#### 1.4.3 与“只实现 dsound 线程”口径的差异

- **音频 feeder**：2026-11-07 起为真宿主线程（`docs/03-emulator/audio.md` §1/§2.1；`SCOPE.md` 第25行）；这已经早于审计日期。
- **winmm**：2026-12-03 落地 `WinmmTimerService` + `WinmmContext`（`winmm-thread.md`；`SCOPE.md` 第25行；git 提交 2026-12-03）。**“winmm 未实现”与当前代码/文档不符**。
- **DShow**：影片 host 图/源 pin Len/SyncRead 已实现（`SCOPE.md` 视频行；`movie-dshow-protocol.md`），但 guest 异步 pin 线程不执行；这是“子系统已实现、线程体未执行”的分层差异。
- **MF**：仍延后（MF shims E_FAIL/no-op；`SCOPE.md` 视频行、`3d-gap.md` #7）。
- 文档另有小处需改：`README.md` §2.5 / `apps/emulator-lift/docs/audio-feasibility.md:162` 说 `Concurrency::details::LoadLibraryAndCreateThread` “只有定义、无调用引用”、`CreateTimerQueue*` 无调用引用；本次 PE 重解码证明 **LoadLibraryAndCreateThread 有 9 个直接 CALL 点**（均在 ConcRT 内部 collapse 区，`.lst` 看不见），`CreateTimerQueue`/`CreateTimerQueueTimer` 各有 1 处；该说法在 `.lst` 可见文本范围内成立，但不适用于 PE 字节重解码的完整清单。

### 1.5 新方案的支持范围（事实 + 选项 + 影响；不替用户裁决）

1. **必须支持（正常发行资产的正常启动/游玩）**
   - **DirectSound 线程**（0x4B5AA0 / CreateThread 0x4B5FE4）：真实并发与共享 guest 状态；需要 `CreateThread` 的真线程语义（含 flags=CREATE_SUSPENDED、`ResumeThread`、`SetThreadPriority`、`lpThreadId` 写回）、thread handle 在 start routine 返回时 signaled（`0x4B6522` 等待）、61 个自动复位事件、`WaitForMultipleObjects`、`Enter/LeaveCriticalSection`、`Interlocked*`、per-thread TEB/fs:0 与 TLS。**§1.4/§1.10 的单线程简化不能保留**。
   - **基础同步/等待 shim 与每线程上下文**：至少要覆盖上述 DSound 交互与 `sub_4D4200`/winmm 回调的 SEH（若支持 winmm）。
   - **入口/启动链**：PE entry → CRT → WinMain 本身不创建线程；CRT startup 不线程化（`start` 0x4EDBDE → `___tmainCRTStartup` 0x4EDA71 → `_WinMain` 0x4BAA2E/0x4BB517），所以主线程单实例前提只对主流程成立，不能推广到全程序。

2. **需按宿主契约/裁决（正常路可能条件触发）**
   - **winmm `timeSetEvent` 回调**（0x4CFB61/fptc 0x4D5E40）：当前 AOT 正常路 0 次，但静态上 EOS 延迟 ≥50ms 才 arm；若新 host 采用与当前 AOT 相同的同步 EOS 合成，可不要求线程；若要求贴近原程序/参考 DirectShow 的时序/异步缓冲（由 shim 实现），则需支持。**选项**：(i) 支持真 winmm 服务线程与第二 guest 上下文；(ii) 明确把 `Delay≥50ms` 分支由 host 合成/立即 EOS，并记录为显式语义差异。影响：前者要跨线程 CS/SEH/时间语义；后者可能改变 EOS 时序。
   - **DShow 异步 pin 线程**（0x40261A，start 0x402380）：只有 host 调 `IAsyncReader` vtable +0x10（0x402DA0）才创建；当前 AOT 用 `Length`/`SyncRead` 不调。**选项**：(i) 维持同步读 host DShow，线程不要求（但必须保证不调用 +0x10 / 不等待 CAsyncIo 线程事件）；(ii) 由 shim 实现异步图/请求语义（两端一致），则需真线程。影响：影响是否要支持 DShow 源侧异步线程与线程事件。
   - **`CBaseRenderer` 事件等待（`sub_4D5710`）**：该函数 wait 两个事件（`this+0x58/+0x54`，10s），但本 PE 没有对应的 guest `CreateThread` 站点；当前 AOT 在 `WaitForMultipleObjects` shim 里按 callsite 特殊合成 #1 signaled。它不是“AGE 创建的线程”，但新方案若不实现任何渲染器服务线程/该合成，需要另找谁 signal 这两个事件（`[待核]`，见 §2）。这是宿主契约问题，不是新增 guest 线程。

3. **可延后 / 明确边界（正常发行资产不触发）**
   - **MF session 线程**（0x47B407 → `__beginthreadex`）、**CRT `_threadstartex`**、**ConcRT 调度器线程**（0x50B313/0x4EC78B 等 9 个）、**ConcRT 计时器队列**（0x4EF4D7/0x4EF9ED）、**UMS**（0x50D63E）：只在电影文件名含 `WMV`/`MP4` 进入 `[+0x43C]==1` 时才有路径（`sub_487A80`）；进入后 **MFSession ctor 在 MFStartup 之前就会构造 ConcRT `_TaskCollection` 并可能起 scheduler 线程**。选项：首版明确“WMV/MP4/MF 不支持（触发即响亮 abort/不加载）”；若要支持，需真线程 + ConcRT 调度器/计时器队列/UMS/CRT 线程包装 + 相应同步与退出语义（工作量大）。影响：不影响已发行 MPG 影片的正常路径，但需把异常路径写成显式边界（参考 `3d-gap.md` #7 的已裁决口径）。
   - **`ExitThread`/`FreeLibraryAndExitThread`/`CreateRemoteThread`**：本 PE 路径中不出现（MF/线程体不执行时不会到）；新方案若实现真线程，至少 DSound 线程 `retn 4` 返回即可，`ExitThread` 仍可作为未实现边界；但 `__beginthreadex` 的 CRT 退出路径（若将来支持 MF）会用到 CRT 线程清理（`_endthreadex`/`ExitThread` 语义）——需在支持 MF 时补齐。
   - **TSO/原子**：当前 AOT 已真并行 feeder/winmm，TSO 未建模；新方案 §1.4/§1.10 必须按“有多线程”处理（审计 §3.1 已要求撤回单线程前提）。本 slice 确认 **DSound 线程就足以推翻单线程**，无需等 winmm/DShow 的裁决。

4. **平台**：上述结论对 **win x64 与 macOS arm64 同样成立**；没有一条线程路径是“只在某一端存在”的（源码无平台条件）。按 `context.md`「shim 口径」（2026-12-17）：**所有 guest 可见 Win32 接口（含 DirectShow / MF / winmm / User32 / GDI 等）在两端都必须由 shim 实现，不透传宿主系统**；平台差异只在 **shim 内部如何用宿主设施实现**（宿主线程/信号/时钟/音频设备等）。新方案的真线程/每线程上下文/同步 shim 不应写成“win 优先、mac 兼容性后置”，也不能用“Windows 上直接用系统组件”省掉 shim。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. **真机正常路径的线程命中断点**（最高优先级）：本次只有静态和 AOT 读数，没有真机运行期计数。最小取证：
   - 在 Windows x86 调试器（WinDbg/CDB，或 x64 调试器 attach 到 32 位进程）下断：
     - `0x4B5FE4`（DirectSound CreateThread）—— 期望 boot（LOGO 播放前）命中 ≥1；记录 `StartAddress=0x4B5AA0`/flags=4。
     - `0x40261A` 与/或 `0x402DA0`（CAsyncOutputPin 工作线程/vtable +0x10）—— 若正常影片播放时命中 ⇒ 真线程依赖；若 0 ⇒ 说明系统图没有走该槽。
     - `0x47B407` / `0x47B3A0` / `0x4EA3C2`（MF session/CRT beginthreadex）—— 播放 `MVS*.MPG`/`MVB001.MPG` 期望 0；另在 `0x487A80` 打印传入文件名/`[+0x43C]`，确认 WMV/MP4 分支条件。
     - `0x4CFB61`（timeSetEvent）与 `0x4D5EAB`（Delay 判定）—— 观察 EOS 是否 arm；对 `LOGO/OP` 等自然片长至少各跑一次。若 `0x4D5EAB` 的 eax < 50 ⇒ 不 arm，符合 AOT 读数。
     - `0x4EC7C8` / `0x4EF4D7` / `0x4EF9ED` / `0x50D63E`（ConcRT/UMS/计时器队列）—— 期望正常 MPG 资产为 0。
   - 退出前 `~*` 列线程（WinDbg）或用 Process Hacker 看 `AGE.EXE` 的线程起始地址/数量，交叉核对 CreateThread 命中数；记录日期、run 场景（boot/LP/SAVE/LOGO/OP）、是否有 WMV/MP4 资产。
   - 这条取证要区分 **win x64 / macOS arm64** 的当前 AOT 与真机：真机取证需 Windows；macOS 端新 lift 也可用同 EA 断点/日志。
2. **DShow 异步 pin 在原程序参考环境（Windows 真机）是否由系统 DirectShow 图触发**：确认 `IAsyncReader` 槽 +0x10（0x402DA0）是否被系统解码 filter 调用；同时确认 `CBaseRenderer` 的 `sub_4D5710` 事件 `[+0x54]/[+0x58]` 的 signal 者（本 PE 没有对应 guest CreateThread 站点；是参考系统的 clock/线程还是 CAsyncIo 工作线程？）。**这是参考环境取证；新 lift 两端都必须由 shim 实现 DShow，是否调 +0x10 是 shim 契约，不是宿主系统选择。** 最小：在 0x4D5710 入口/事件上断 + 检查 `[this+0x54]/[+0x58]` 是谁写的；或对 `sub_4D5710` 调用栈采样。
3. **正常路径 winmm arm 概率**：真机 DShow 的缓冲/慢路径下 `Delay` 是否 ≥50ms；当前 AOT 只读了快路径 0；需要真机/慢路径/强制延迟场景。当前 AOT 的 winmm 服务线程虽已实现且 CTest 覆盖，但其正常影片路径的 arm 读数仍缺。
4. **ConcRT 是否还有非 MF 的间接使用**：本次静态图只找到 MFSession 是游戏侧的 ConcRT 公共对象构造点（`_TaskCollection` 构造唯一 0x485620；`event`/`unbounded_buffer` 构造均在 MFSession 区段/ConcRT 内部）；未证明无间接/回调/vtable 使用。若要严格，需对 ConcRT 调度器入口做运行时断点（`0x4EC7C8` 等）或跨所有可能函数指针表的引用扫描。特别提示：`sub_4C87B0`→0x4C5AC0 在字节上只是字段 setter，很可能是 ICF 同代码别名（`[推断]`），不能据此认定 ConcRT 使用。
5. **`createRemoteThreadEx` 动态库/字符串**：已确认 0x53A568 字符串和 [0x55F19C] 写入/解码；未追踪 `UMS::Initialize` 的调用条件与 UMS 是否在 Win x64 上被 ConcRT 默认启用；需运行期（MF/WMV/MP4 场景）验证。
6. **平台读数缺口**：winmm movie/EOS 路径文档只给了 mac arm64 2026-12-03 读数；win32 同场景待实测（`winmm-thread.md` 明说）。新方案两端同样，不应把 mac 读数当 win 读数。
7. **当前 AOT 的 `--audio off`/`--audio-dump` 细微差异**：本次只在代码/文档层面核对“feeder=host-thread iff audio enabled 且 start=0x4B5AA0”；未跑当前 AOT（只读约束）。文档读数支持 `--audio sdl` 与 `--audio-dump` 都有 feeder（`audio.md`/`aot-audio-feeder-e2e.md`），但未再次实跑。

---

## 3. 复跑命令与读数清单（本次 2026-12-17）

> 本次均为只读；脚本在 `.tmp/redesign-verify/threads/`。工作树 `HEAD 75ba08b7`。

### 3.1 本次静态工具与读数

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
# 语料 / PE（sha 1937F086…B134）与 .lst sha 7a7ba237…48a50
node tools/disasm.mjs --stats

# 1) .lst 直接符号/指令命中
grep -n -E 'CreateThread|__beginthreadex|_beginthreadex|timeSetEvent|CreateTimerQueue|CreateTimerQueueTimer|CreateRemoteThread|SetTimer' \
  corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst

# 2) PE 折叠区间重解码（capstone；见 .tmp/redesign-verify/threads/{scan.c,ranges.c}）
#    从 .lst 取 1519 个 COLLAPSED 区间 → ranges.txt；解码结果：
#    ./ranges ../../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE ranges.txt collapsed.tsv .text
#    => total insns 60573, failed/short ranges 2（0x4e74b0 / 0x4e78e0 均为 _memcpy）
#    展开 proc 区间 3810 个重解码 → expanded.tsv（用于交叉验证）
#    IAT 扫描结果（对照 .lst .data 名字）：
#    CreateThread(0x51D164): 40261A, 4B5FE4, 4EA437, 4EC7C8
#    CreateTimerQueue(0x51D21C): 4EF4D7
#    CreateTimerQueueTimer(0x51D214): 4EF9ED
#    timeSetEvent(0x51D438): 4CFB61
#    SetTimer(0x51D360): 4B9BBB, 4BB50B
#    KillTimer(0x51D398): 4B92D4, 4B9674, 4B981E, 4B9BD0, 4B9D80, 4B9DBF
#    CreateRemoteThreadEx: 不在 IAT；0x50D63E call eax（[0x55F19C]）

# 3) 本次实际执行的代表性命令（其余 EA 的 --at 读数在正文各节的结果）
node tools/disasm.mjs --stats
node tools/disasm.mjs --at --ea 0x40261A --lines 8 --bytes 24
node tools/disasm.mjs --at --ea 0x4B5FB0 --lines 40
node tools/disasm.mjs --at --ea 0x4B5CF0 --lines 30
node tools/disasm.mjs --at --ea 0x4B5F20 --lines 22
node tools/disasm.mjs --at --ea 0x4CFB20 --lines 40
node tools/disasm.mjs --at --ea 0x4D5E40 --lines 12
node tools/disasm.mjs --at --ea 0x4EDBDE --lines 20
node tools/disasm.mjs --at --ea 0x406C80 --lines 60
node tools/disasm.mjs --at --ea 0x406D40 --lines 40
node tools/disasm.mjs --at --ea 0x417BF0 --lines 50
node tools/disasm.mjs --at --ea 0x4BB3F0 --lines 50
node tools/disasm.mjs --at --ea 0x47B3A0 --lines 70
node tools/disasm.mjs --at --ea 0x488DC0 --lines 80
node tools/disasm.mjs --at --ea 0x488EFD --lines 80
node tools/disasm.mjs --at --ea 0x487A80 --lines 45
node tools/disasm.mjs --at --ea 0x489040 --lines 40
node tools/disasm.mjs --at --ea 0x485F00 --lines 30
node tools/disasm.mjs --at --ea 0x4C87B0 --lines 30
node tools/disasm.mjs --at --ea 0x4CF500 --bytes 16
node tools/disasm.mjs --at --ea 0x4B64F0 --lines 60
node tools/disasm-fn.mjs callers 0x4CFB20
node tools/disasm-fn.mjs callers 0x489230
node tools/disasm-fn.mjs callers 0x485620
node tools/disasm-fn.mjs callers 0x484760
node tools/disasm-fn.mjs callers 0x487A80
node tools/disasm-fn.mjs callers 0x415640
node tools/disasm-fn.mjs callers 0x4D5E50
node tools/disasm-fn.mjs show 0x4025F0
node tools/disasm-fn.mjs show 0x4026F0
node tools/disasm-fn.mjs show 0x402DA0
node tools/disasm-fn.mjs show 0x485620
node tools/disasm-fn.mjs show 0x4D5710
node tools/disasm-fn.mjs show 0x4C87B0
node tools/disasm-fn.mjs show 0x4EC87A
```
> 以上命令的读数在正文各节（EA/指令/调用边）；本节只列命令。实际执行日期均为 **2026-12-17**。

### 3.2 文档读数（带日期/平台；作为旁证，不是本次独立运行）

| 文档/读数 | 日期·平台 | 命令/位置 | 用途 |
|---|---|---|---|
| `docs/03-emulator/winmm-thread.md` §2/§3：`synthetic: 定时器回调=0`、无 `timeSetEvent`/`[winmm]` 行；最终指纹 | 2026-12-03 · macOS arm64 | `sed -n '1,80p' docs/03-emulator/winmm-thread.md` | winmm 正常路未 arm；winmm 实现已落地 |
| `docs/03-emulator/audio.md` §1/§2.1：`feeder=host-thread`；mac 复跑 | 2026-11-17/18 · mac arm64 | `sed -n '1,80p' docs/03-emulator/audio.md` | 音频 feeder 真线程（mac） |
| `docs/03-emulator/aot-audio-feeder-e2e.md`：win32 e2e `fills=47/47/46`、`underruns=0` | 2026-12-10 · win32 · RelWithDebInfo | `sed -n '1,80p' docs/03-emulator/aot-audio-feeder-e2e.md` | 音频 feeder 真线程（win32） |
| `apps/emulator-lift/docs/movie-dshow-protocol.md` §5.4/§6/§8：CAsyncIo/CBaseRenderer 服务线程不执行；SyncRead 不等线程 | 2026-11-07 起；最后提交 2026-11-29 | `sed -n '170,215p'` 等 | DShow 异步 pin 与 host 契约 |
| `data/requirements/01M6T07SC0XN81G1MZJYJXXGV9.md` §不做；`docs/03-emulator/residual-api/3d-gap.md` #7 | 2026-11-16 / 2026-12-03 | `rg -n 'WMV|MP4|不做' …` | MF/WMV/MP4 不在发行资产正常路径 |
| `apps/emulator-lift/SCOPE.md` 第25行（线程/定时器队列行） | 2026-12-03 口径 | `sed -n '25p' apps/emulator-lift/SCOPE.md` | 当前 AOT：audio/winmm 真线程，guest CreateThread 伪线程 |
| `docs/03-emulator/winmm/report.md` §1/§2/§5/§7 | 2026-12-03 入库（静态 + 平台文档；取证 HEAD 667d33f） | `sed -n '1,140p' …` | timeSetEvent 唯一站点、Delay 门控、SetTimer 非线程、待核项 |
| `docs/03-emulator/scripts/SC0000.md:215` | AOT 脚本场景 | 文档 | 当前 AOT 唯一 CreateThread 在 boot（音频喂料） |

---

## 4. 边界与未做

- 本次只读；**未改任何 tracked 文件**（`git status --porcelain` 结束时与开始一致；本次只在 `.tmp/redesign-verify/threads/` 下写脚本/TSV 与 `threads.md`），未构建产品、未跑全量测试、未跑当前 AOT、未 commit、未起子代理。
- 未跑的运行期：真机 / 当前 AOT 的实际断点计数；因此凡“正常路径是否命中”均按证据分级标注，不把静态可达当运行期可达。
- 方法边界：
  - `.lst` 的折叠区间已按 PE 重解码（1519 段）；2 个 `_memcpy` 段短解码，但不在线程路径。
  - 展开函数按 proc 区间重解码并过滤；与 `.lst` 的 IAT 命中一致（CreateThread 2 + timeSetEvent 1）。任何“未发现”只对可见的 IAT/直接 call 成立：间接调用、取址、字符串/动态解析、函数表（如 `CreateRemoteThreadEx`）是下界；例如 vtable 槽 +0x10 的调用者来自系统/宿主，不在本 PE 直接 call 图中。
  - 调用图只含展开 `.lst` 的直接 call/jmp 与折叠重解码的 `CALL:target`；`call reg` / `call [mem]` 未计入，程序中的函数指针表只作为取址/间接证据。
  - ConcRT 内部调用链只列到可核的公共构造点与已知叶子（9 个 `LoadLibraryAndCreateThread` 调用者、UMS、计时器队列）；没有展开所有 ConcRT 内部调度路径；若有遗漏，方向是“更多 ConcRT 线程入口”，不改变“主干在 MF”的结论。
  - `sub_4C87B0` 的 `SetQueueLength` 调用经字节核对只有一个 `mov [ecx+0x78], eax; ret 4`（字段 setter；很可能是 ICF 同代码别名 `[推断]`，不是 ConcRT 初始化的证据）；`0x4CF500` 的 `InitialThreadParam` dtor 是 `if(*p) CloseHandle(*p)`；仅凭函数名不能把它们当线程证据。
  - 平台：本次在 macOS arm64 只做静态/文档核对；win x64 运行期读数未由本会话采集（文档另有）；两端源码无线程实现平台条件。
- 未做的取证/裁决：`winmm` 正常路真机 arm 率、DShow 异步 pin 真机触发、`CBaseRenderer` 事件 signal 者、Windows UMS 启用条件、当前 AOT 的 `--audio`/winmm 实跑；新方案支持范围/abort 边界是产品裁决，本报告只给事实/选项/影响。

---

## 5. 追加核实（2026-12-17）：正常路径收紧

> 本次只读追加；工作树同前（HEAD `75ba08b7`，`git status --porcelain` 0 行）。EA/命令/读数均注明；公开文档为 **Microsoft Learn**（2026-12-17 读取），只作为 DirectShow/BaseClasses 平台语义依据，**不是本 PE 的证据**。
> 读法：`[已核]` = 本次直接读到/机械验证；`[推断]` = 从已核事实 + 平台文档推出；`[待核]` = 未在真机/当前 AOT 实跑。

### 5.1 MFSession / PPL `_TaskCollection` → ConcRT：MPG 正常路径是否触发

#### 5.1.1 事实链（EA）

```text
CMovieToTexture::Init  sub_488DC0
  0x488E24  call sub_487A80(this, Str)          ; 决定 [+0x43C] 模式
      0x487A90  mov [esi+43Ch], 0              ; 先无条件清零
      0x487A8A  strstr(Str, "WMV")             ; 0x487AA6 strstr(Str, "MP4")
      0x487AB8  mov [esi+43Ch], 1              ; 只有命中才置 1
  0x488E29  mov eax,[this+43Ch]
  0x488E31  jnz loc_488EFD                     ; =0 ⇒ DShow 路径（CoCreateInstance / IGraphBuilder）
  0x488EFD  cmp eax,1
  0x488F0B  operator new(0x668)
  0x488F24  call sub_485620                    ; MFSession ctor
  0x488F3C  call sub_4803B0                    ; MFStartup（在 ctor 之后）
```
- `[已核]` `sub_487A80` 的唯一调用者是 `sub_488DC0`（`node tools/disasm-fn.mjs callers 0x487A80`，2026-12-17）；对 CMovieToTexture 的 `+0x43C`，本次看到的写点只有 `sub_487A80`（0x487A90/0x487AB8）和 ctor `sub_489040`（0x4891D4）；另有 `sub_489970` 在 `+0x43C` 写值，但该函数是 **`Music` 类**的对象（`.c:105801` 起 `Music::vftable`），不是 CMovieToTexture 路径。
- `[已核]` `sub_485620` 的唯一调用者是 `sub_488DC0`（`node tools/disasm-fn.mjs callers 0x485620`）；唯一调用点在 **0x488F24**，位于 `[+0x43C] == 1` 的分支内；MPG 文件名 `strstr` 不命中 ⇒ `[+0x43C]=0` ⇒ **不进入 0x488EFD，不构造 MFSession**。
- `[已核]` `sub_485620` 在 0x485681 **无条件** `call 0x4EAFFE`（`Concurrency::details::_TaskCollection::_TaskCollection`）；0x4856A4 装 `unbounded_buffer<bool>` vtable。`_TaskCollection` ctor 的唯一调用者就是 `sub_485620`（本次折叠/展开重解码建图；`disasm-fn` 对该 **折叠** 函数不提供调用边，因此以 `collapsed.tsv`/`graph.py` 为准）。
- `[已核]` `_TaskCollection` ctor 0x4EAFFE 在 0x4EB040 `call 0x4EA7FB`（`SchedulerBase::CurrentContext`）。`CurrentContext` 的 **实际条件**：
  - 0x4EA7FB：`test dword ptr [0x55AD18], 0x80000000`；若 **bit31 == 0** ⇒ 直接 `jmp 0x4FC282`（慢路径）。
  - 若 bit31 != 0：0x4EA80C `TlsGetValue([0x55EF58])`；返回 0 ⇒ 仍 `jmp 0x4FC282`；返回非 0 ⇒ 返回该 current context（快路径）。
  - `.data` 初始值：`seg002:0055AD18 dword_55AD18 dd 1`（bit31 初始为 0）。`SchedulerBase::CheckStaticConstruction`（0x4FBBF8，折叠 0x59）在 0x4FBC3E `lock or [0x55AD18], 0x80000000` 置位；但任何**没有 TLS current context** 的线程（首次使用的主线程就是）仍走慢路径。
  - 慢路径 0x4FC282：0x4FC286 `call 0x4FC08F`（`GetDefaultScheduler`）；0x4FC291 `call 0x4FBCBB`（`AttachExternalContext(false)`）；0x4FC286/0x4FC291 之后返回。`AttachExternalContext` 在 0x4FBD0E `call 0x4FB82F`（`GetExternalContext`）；该函数两条分支都会走 `ExternalContextBase`：
    - 复用旧上下文：0x4FB882 `call 0x509D4B`；
    - 新建上下文：0x4FB874 `call 0x509FAD`（`ExternalContextBase::ExternalContextBase`），其**尾部 0x50A063 `call 0x509D4B`**。
  - `sub_509D4B`：0x509D5A 写 `[esi+7Ch]`；0x509D66/0x509D8B `DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), ...)`；0x509DC5 `call 0x4FC6E8`（`SchedulerBase::RegisterForExitTracking`）；**DuplicateHandle 失败才抛 `scheduler_resource_allocation_error`**（0x509DB3/0x509DBC），正常成功即登记。
  - `RegisterForExitTracking` 0x4FC6E8 → 0x4EC78B `LoadLibraryAndCreateThread` → 0x4EC7C8 `CreateThread`（start **0x4FC63D** `SchedulerBase::BackgroundThreadProc`；`0x4EC78B` 折叠体里 `4ec7c8 call [0x51D164]`）。

**结论（Q1）**：
- **MPG 正常游玩不触发这条链**（`[已核]` 静态）：`[+0x43C]` 在 `sub_487A80` 先清零，`WMV`/`MP4` 都不命中；`sub_488DC0` 的 0x488E31 分支直接走 DShow，不调用 `sub_485620`、不构造 `_TaskCollection`。当前 AOT / 文档也没有 MPG 正常路径构造 MFSession 的运行期读数；`data/requirements/01M6T07SC0XN81G1MZJYJXXGV9.md` §不做、`docs/03-emulator/residual-api/3d-gap.md` #7 均将其列为 WMV/MP4 专用（2026-11-16 / 2026-12-03 文档日期）。
- **但如果 `[+0x43C]==1`（文件名含 WMV/MP4）**，MFSession ctor 在 `MFStartup` 之前就构造 `_TaskCollection`；按上述 `CurrentContext` 条件，**MFSession ctor 首次在主线程执行时就会走慢路径，进而 `AttachExternalContext(false)` → `RegisterForExitTracking` → `CreateThread`（start 0x4FC63D）**。因此“MFStartup 失败 / MFCreate* E_FAIL 所以没线程”不成立：**先在 ctor 起 ConcRT 线程，后 MFStartup 失败**（`[推断]`，按静态链；真机 WMV/MP4 场景 `[待核]`）。
- `[待核]` 边界：`Str` 的实际内容/是否含目录路径（`sub_4237B0` 在 0x423855 `call sub_454FA0` 得到 `Str`，0x423867 push；若安装目录名或路径里偶然含 `WMV`/`MP4` 会误置 1）。正常 `MVS*.MPG` 文件名不含两者；本次未取得运行期 `Str` 样本。
- 静态负证据不覆盖“其它业务对象直接使用 ConcRT”的极端情况：本次静态图只找到 `_TaskCollection` ctor 由 `sub_485620` 调用、`event` 仅由 `_TaskCollection` 构造、`unbounded_buffer` 构造点在 MFSession 区段；未发现非 MF 的游戏侧 ConcRT 使用（§1.2.3 的 ICF/别名注意仍适用）。

### 5.2 DShow 异步 pin：`IAsyncReader` vtable +0x10（Request）的参考语义与 shim 条件（新 lift 两端都必须 shim）

#### 5.2.1 槽位与条件

- `[已核]` `CAsyncOutputPin` 主 vtable `??_7CAsyncOutputPin@@6B@` @**0x51D95C**（`.data`）；槽位：
  - +0x0C `sub_402C70`、**+0x10 `sub_402DA0`**、+0x14 `sub_403030`、+0x18 `sub_402EE0`、+0x1C `sub_403090`、+0x20 `sub_4030C0`、+0x24 `sub_4030E0`、+0x28 `sub_403100`。
  - 对照 `IAsyncReader` 接口方法序（Microsoft Learn，2026-12-17）：`QueryInterface/AddRef/Release` 后为 `RequestAllocator(+0xC) / Request(+0x10) / WaitForNext(+0x14) / SyncReadAligned(+0x18) / SyncRead(+0x1C) / Length(+0x20) / BeginFlush(+0x24) / EndFlush(+0x28)` ⇒ **+0x10 = Request**（`[已核]` 方法序 + 本引擎 vtable 表；槽名是 IEC/SDK 对照，不是本 PE 符号）。
  - 本引擎 `movies-dshow-protocol` 文档已确认 +0x18 SyncReadAligned、+0x1C SyncRead、+0x20 Length（`apps/emulator-lift/src/win32-obj/dshow/dshow.h:109-110`），与上述方法序一致。
- `[已核]` `sub_402DA0` 的唯一进入链：`sub_4027F0 → sub_402650 → sub_4025F0 → 0x40261A CreateThread(start=0x402380)`；`sub_402DA0` 无直接调用者，只有 vtable 引用。即 **只有调用 `Request`（+0x10）才会创建 CAsyncIo 工作线程**。
- **公开文档描述的 DirectShow 参考契约（原程序环境；新 lift 两端都必须 shim，不能透传系统）**：
  - Microsoft Learn `IAsyncReader`: “接口由执行异步读取操作的输出引脚公开。接口由下游筛选器上的输入引脚使用。应用程序不使用此接口”；`Request` “对异步数据请求进行排队”（https://learn.microsoft.com/en-us/windows/win32/api/strmif/nn-strmif-iasyncreader）。
  - Microsoft Learn《Async Filter Sample》（2026-12-17 读取）：`CAsyncIo` **runs the thread that dispatches the requests**；当下游 filter（parser）调用 `IAsyncRequest::Request`，pin 调用 `CAsyncIo::Request`，创建 `CAsyncRequest` 并排队，worker 线程取队列并完成 I/O（https://learn.microsoft.com/en-us/archive/blogs/mikewasson/async-filter-sample）。
  - 因此 **参考 DirectShow 的条件**：源输出 pin 被接给一个**使用 `IAsyncReader` 拉数据**的下游 parser/decoder，且图在 Run/streaming 状态；若下游只用 `SyncRead`/`Length`（或源 pin 没被连接），不会调用 `Request`，线程也不会创建。**单纯 `Length`/`SyncRead` 足够时不是必须线程**。
- **原程序参考环境（Windows 真机）的条件**：`CMovieToTexture::Open` 建 `CStreamReader` + `CMovieTextureRenderer`，然后 `IGraphBuilder::Render(source pin)`（`movie-dshow-protocol.md` §1 步 4–9；0x489645；引擎**不检查 Render 结果**）。在原程序运行的 Windows 参考环境中，`Render` 若要播放视频，必须插入/连接一个 MPEG 解码/parser；该 parser 按 IAsyncReader 参考合同会调用 `Request` + `WaitForNext`（或可能采用同步读，取决于参考系统的 decoder）。⇒ **若原程序参考环境正常播放影片，极可能触发 +0x10 并创建 0x402380 线程**（`[推断]`，公开文档 + 图结构；**参考环境命中 `[待核]`**）。新 lift 两端都必须由 DShow shim 提供等价图/源语义，不能调用系统 DirectShow；shim 是否让下游 parser 调 +0x10 是下面的 shim 契约问题。
- **当前 AOT**：
  - `[已核]` `graph.cpp:513` 只 `invokeGuest(..., kAsyncVtblLength=0x20)`；`graph.cpp:518` 只 `kAsyncVtblSyncRead=0x1C`；全文没有调用 `0x10` 的代码。因此当前 AOT 的 DShow 路径不进入 `sub_402DA0`，不会 `CreateThread` 0x402380；当前 AOT 的图用 host 解码、源 pin 只被同步读。
  - 当前 AOT 确实实现了 `qi(IAsyncReader)` + `Length` + `SyncRead`（源 pin 真数据），所以这属于**host 侧协议选择**，不是“引擎不需要 Request”。
- **最小运行期取证（Windows x86，2026-12-17 前未做）**：
  1. 在 `0x402DA0`（`Request`）、`0x4025F0`（线程创建包装）、`0x40261A`（CreateThread）各下断；或断 `kernel32!CreateThread` 并对 StartAddress=ImageBase+0x402380 记数；播放 LOGO/OP/剧情影片，记录命中次数/调用栈。
  2. 同时断 `0x403090`（SyncRead）/`0x4030C0`（Length），确认当前路径是否只用同步读；以及 `0x489645` 的 `Render` 后是否有 parser 被插入（可用 `0x402DA0` 是否被系统调用直接判断）。
  3. 新 lift 两端都必须 shim DShow（Windows 也不透传系统 DirectShow；macOS 无系统 DirectShow 只是宿主设施事实，不是 Windows 可复用系统组件的理由）。因此该结论在两端都取决于 **new host 的 DShow shim 契约**：保持 `Length/SyncRead` 则不创建；若要“图/异步拉取”语义，则要实现 +0x10 + 线程。

**结论（Q2）**：参考 DirectShow 的接口合同支持“下游 parser 调 `Request` ⇒ CAsyncIo 工作线程”；但**没有本引擎的参考环境真机读数**，且本引擎忽略 `Render` 结果，故不能从静态断言原程序必定走 `Request`。当前 AOT 明确不走（只用 SyncRead/Length）。**新 lift 两端都必须 shim DShow；这是一个需要按新 DShow shim 合同裁决的问题，而不是“MPG 正常路径静态必然创建”的线程，也不是“Windows 可直接复用系统 DirectShow”的选项。**

### 5.3 `sub_4D5710` 的 10 秒事件等待：谁 signal、是否正常路径、AOT 合成 #1 的后果

#### 5.3.1 调用位置与事件（EA）

- `[已核]` **正常路径可达**：`sub_4D4000`（`CBaseRenderer::Receive`）在 **0x4D40E6** 取 `[edx+2Ch]` → 0x4D40ED `call eax` 调 **`sub_4D5710`**（在 `0x4D40DE SetEvent(+0x5C)` 之后）。`sub_4D5710` 自身无直接 call 者，只有 `??_7CMovieTextureRenderer@@6B@` / `CBaseRenderer` / `CBaseVideoRenderer` vtable 的 +0x2C 取址（`disasm-fn callers 0x4D5710` 0；3 个 vtable 引用）。
- `[已核]` `sub_4D5710` 等待的两个句柄：
  - `Handles[0] = [this+0x58]`（manual-reset；创建于 `sub_4D3860` CBaseRenderer ctor：0x4D38A4 `push 0 / lea +54h`、0x4D38C7 `push 1 / lea +58h`、0x4D38D5 `push 1 / lea +5Ch`，均 `call sub_4CF4E0`；`sub_4CF4E0` 0x4CF4E0 是 `CreateEventA(..., bInitialState=0)`，故 +0x54 auto-reset、+0x58/+0x5C manual-reset）。
  - `Handles[1] = [this+0x54]`。
  - 0x4D5743 起 `WaitForMultipleObjects(2, {+0x58, +0x54}, FALSE, 10000)`；0x4D5747 `cmp esi,102h`（WAIT_TIMEOUT=258）→ 循环重试；`!v7`（#0=+0x58）= `WAIT_OBJECT_0` ⇒ 返回 `-2147220957`（0x80040223）；#1=+0x54 ⇒ `sub_4D3E40(this)` 并返回 0。
- **公开 BaseClasses 语义**（Microsoft Learn《CBaseRenderer class》/《CBaseRenderer::WaitForRenderTime》/《WaitForRenderTime》，2026-12-17 读取）：
  - `CBaseRenderer::Receive` 在样本有**时间戳且有 reference clock**时调用 `IReferenceClock::AdviseTime` 排程，然后**阻塞**到排程时刻或 filter 状态变化；`m_RenderEvent`（auto-reset）由 clock 在样本到期时 signal；`m_ThreadSignal`（manual-reset）由 filter（`SourceThreadCanWait(FALSE)`）在停止/中止时 signal。`WaitForRenderTime` 的 `WaitObjects = { m_ThreadSignal, m_RenderEvent }`。
  - ⇒ 本 PE 的 #0/+0x58 对应 `m_ThreadSignal`、#1/+0x54 对应 `m_RenderEvent`（`[推断]`，由事件创建参数、`sub_4D3B00` 的 set/reset、`sub_4D5710` 的等待顺序与公开源码语义逐项对齐；函数名映射为 `[推断]`）。
- **谁 signal（本 PE + 当前 AOT）**：
  - `+0x58`（`m_ThreadSignal`）：**guest 方法 `sub_4D3B00`**（行为：arg==1 `ResetEvent(+0x58)`，否则 `SetEvent(+0x58)`；0x4D3B00/0x4D3B1D；对应 `SourceThreadCanWait` 的 set/reset 分支，`[推断]`）。其调用者：`sub_4D5780`（Stop）0x4D5802→arg 0，`sub_4D5860`（Pause）0x4D5901→arg 1，`sub_4D5980`（Run）0x4D5A49→arg 1，`sub_4D3D40`/`sub_4D3D80`（flush 类）0x4D3D55→arg 0 / 0x4D3D91→arg 1。**不是 AGE 另外创建的线程**：这些是调用 Stop/Pause/Run/flush 的线程（当前 AOT 是 host 调 guest 方法；参考 DirectShow 图里是图/控制线程）同步执行的 guest 代码。
  - `+0x54`（`m_RenderEvent`）：参考语义是 **`IReferenceClock::AdviseTime` 的 clock signal**（`IReferenceClock` 是 guest 可见 COM 对象；新 lift 两端都必须由 shim 实现，不能透传系统 clock）；本 PE 还有 guest 侧显式 SetEvent：`sub_4D3E90` @0x4D3EC5（调用 `[this+6]->vtable+0x10` = `IReferenceClock::AdviseTime`，hEvent=`[this+0x54]`；无时间戳/无时钟路径会直接 SetEvent +0x54；由 `sub_4D51A0` 调，0x4D51AA；这组语义映射为 `[推断]`）与 `sub_4D4340` @0x4D43D7（由 `sub_4D5980` Run 经 vtable+0x7C 调，0x4D5A8D–0x4D5A93；对应无样本时“先让渲染事件亮一下”的 StartStreaming/Active 类路径，`[推断]`）。**clock（`IReferenceClock`）是 guest 可见 COM 对象；它 signal 事件的行为由 shim 定义，不是 guest `CreateThread` 创建的执行流**。
  - `+0x5C` 也是 manual-reset event（0x4D393F/0x4D3D4D 等 Set/Reset；不在 `sub_4D5710` 的等待集合里），不与本次等待混淆。
- **当前 AOT 的实测语义细节**：
  - `[已核]` `IReferenceClock::AdviseTime` shim `apps/emulator-lift/src/win32-obj/dshow/objects.cpp:734-742`：读 `h_event`/`cookie`，只打 debug log，**返回 S_OK，未调用 SetEvent(h_event)**（注释说“立即 signal”，实现里没有；当前 normal 影片依赖 shim 合成）。
  - `[已核]` `kernel32_sync.cpp:792-808`：`WaitForMultipleObjects` 先检查真实对象；若 #0/#1 有任一个 signaled，正常返回并 `consumeSignal`。只有 **二者都未 signaled**、`count==2`、`timeout==10000`、`caller`（`cpu.mem->rd32(cpu.esp())`，即 `sub_4D5710` 内 0x4D5745 返回地址）∈ `0x4D5710..0x4D57FF` 且未设 `LIFT_DSHOW_NO_SIGNAL` 时，才直接返回 `WAIT_OBJECT_0+1`（#1）。
  - 运行期证据：`docs/03-emulator/winmm-thread.md` §3 / `movie-dshow-protocol.md` §8-11、§8-12 记录 normal 影片路径命中该等待并依靠合成；`winmm-thread.md` 的 LOGO 自然片长 probe（2026-12-03 mac arm64）自证正常播完（`completed=true`、`tex movie` 有像素）。

**当前 AOT 合成 #1 signaled 的后果（事实 + 影响）**：
1. **绕过等待**：`sub_4D5710` 不再等 `m_RenderEvent` 到期，也不阻塞上游 `Receive`；直接走成功分支（`sub_4D3E40`，返回 0），因此 `CBaseRenderer::Receive` 的“样本到期才渲染/阻塞上游”语义在当前 host 中消失（`[已核]` 代码路径；真实 BaseClasses 语义见上）。
2. **不消费 auto-reset #1**：真实 `WaitForMultipleObjects` 若 #1 已 signaled 会消费 auto-reset 事件；AOT special-case 直接 return，未 `consumeSignal`，#1 保持原状态（若以后某路径 set #1，状态会与真机不同；当前 clock 不 set #1）。
3. **优先级**：若 #0（+0x58/`m_ThreadSignal`）真实 signaled，前面的真实对象循环会先返回 #0（错误 0x80040223），合成不会覆盖 Stop/Abort；只有两者均未 signaled 时才合成成功。⇒ 它**不会掩盖已发生的 Stop/BeginFlush**，但**会掩盖缺失的 clock/m_RenderEvent**。
4. **超时/重试语义**：`sub_4D5710` 的 10s `WAIT_TIMEOUT` 无限重试在 AOT 不执行；`LIFT_DSHOW_NO_SIGNAL=1` 关掉合成时，该等待在 AOT 会走到 `shimAbort`（未 signaled 且 timeout!=0），不是真机的 10s 循环。⇒ 这是显式平台偏差（SCOPE 视频行 / `movie-dshow-protocol` §8-11）。
5. **时序**：若 shim 自己按样本 PTS 送帧（当前 AOT 的 movie pump 如此），合成可能不造成可见画面差异；但它不建模“等待/停止/时钟信号”本身。新方案若要在 shim 侧复刻参考 DirectShow 语义，需要由 shim 实现 clock 的 `AdviseTime` 发放/状态的 signal 机制，或继续显式保留宿主合成偏差。
6. **不是 AGE 创建的线程**：`sub_4D5710` 只是 `Receive` 调用线程上的等待；本 PE **没有**为它创建 guest 线程（无 CreateThread 站点）；`m_ThreadSignal` 的 signaler 是 guest 控制方法，`m_RenderEvent` 在参考语义中由 reference clock 对象 signal，在当前 AOT 是 **没有**（clock shim 不 SetEvent），由 host shim 合成。**新 lift 两端都必须 shim 这个 clock/事件语义，Windows 也不能直接复用系统 clock。**

### 5.4 首版最小线程集合（事实 + 分档；不裁决）

> 基线：**主线程** 0x4BA890 既存、始终运行；下表只列“额外执行流/编译器创建或回调”。所有分档只依据本次静态 + 文档/现有 AOT 读数；真机未实跑。

| 档 | 线程/回调 | 创建点 / start | 触发条件（精确） | 证据（EA / 命令 / 读数） | 平台 |
|---|---|---|---|---|---|
| **A：必触发 / 高可能** | **DirectSound 喂料/服务线程** | **0x4B5FE4** `CreateThread`（`sub_4B5CF0`）；start **0x4B5AA0**；flags=4；`ResumeThread` 0x4B5FF1 | 正常启动且输入/窗口/声音初始化成功：`_WinMain 0x4BB40D → 0x417C3F → 0x406D86 → 0x4B5FE4`；`sub_4B5CF0` 的 CreateThread 前只有 `dsbCreateBuffer` 失败早退（0x4B5F54） | `[已核]` 静态直链（2026-12-17）；当前 AOT 在 audio enabled 时是 real feeder（`audio.md` 2026-11-17/18 mac；`aot-audio-feeder-e2e.md` 2026-12-10 win32；`fills=47/47/46`）；真机命中计数 `[待核]` | 客户端码/两端同一；当前 AOT 两端都编译；原程序是 Windows 32-bit；新 lift 两端都必须 shim |
| **B：条件路径** | **winmm 多媒体定时器回调** | **0x4CFB61** `timeSetEvent`（`sub_4CFB20`）；回调 **0x4D5E40** | 影片渲染器 EOS 分支 `sub_4D5E50` 0x4D5EAB `Delay>=50ms` 才 arm；否则 0x4D5EB2 直接 Notify；当前 AOT normal 读数 **0 次 arm** | `[已核]` 静态门控（2026-12-17）；`winmm-thread.md` 2026-12-03 mac arm64：FELLOW/REIGN/LOGO `synthetic=0`、无 `timeSetEvent`；AOT 真服务线程实现（`winmm_timers.cpp:121`）但正常路未 arm；真机 arm 率 `[待核]` | AOT shim 两端同一；新 lift 两端都必须 shim（winmm guest 行为由 shim 定义） |
| **B：条件路径** | **DShow CAsyncOutputPin 异步 I/O 线程** | **0x40261A** `CreateThread`（`sub_4025F0`）；start **0x402380** | 必须发生 `IAsyncReader::Request`（vtable +0x10 @0x51D96C = `sub_402DA0`）→ `sub_4027F0 → sub_402650 → sub_4025F0`；当前 AOT 只调 Length(+0x20)/SyncRead(+0x1C)（`graph.cpp:513,518`），不调 +0x10 | `[已核]` 静态链；参考 DirectShow 的 `CAsyncIo` 线程由下游 parser 的 `Request` 触发（Microsoft Learn `IAsyncReader`/Async Filter Sample，2026-12-17）；游戏引擎只 `AddFilter(source)+AddFilter(renderer)+Render(source pin)`（`movie-dshow-protocol` §1）且不查 Render 结果 ⇒ 原程序参考环境正常播放极可能触发（`[推断]`）；参考环境命中 `[待核]`；当前 AOT `[已核]` 不触发；新 lift 两端都必须 shim DShow，shim 是否调 +0x10 另议 | 新 lift 两端都必须 shim DShow；当前 AOT 两端均不触发；是否触发取决于 shim 是否调 +0x10 |
| **C：仅非 MPG 或未证实** | **MF session 线程 / CRT `__beginthreadex`** | **0x47B407** `call __beginthreadex`（`sub_47B3A0`）；CRT 内 **0x4EA437** `CreateThread`（`__beginthreadex` 0x4EA3C2）；start **`_threadstartex` 0x4EA35D → `sub_47B200`** | 仅 `[+0x43C]==1`（WMV/MP4）且进入 `MFSession` 线程创建方法（`??_7MFSession@@6B@` +0x10 `sub_484760` → `sub_47B3A0`）；发行资产 MPG 不触发 | `[已核]` 静态（§1.2.3；折叠重解码调用图里 0x4EA3C2 只有 0x47B3A0 一个直接调用者）；`3d-gap.md` #7 / `REQ-01M6T07…` §不做；当前 AOT 伪线程/无 MF 实现；真机 WMV/MP4 `[待核]` | 客户端码/两端同一；原程序环境 Windows；新 lift 两端都必须 shim MF |
| **C：仅非 MPG 或未证实** | **ConcRT 调度器/线程池线程** | **0x4EC7C8** `CreateThread`（`0x4EC78B`）；9 个 start（0x4FC63D/0x5019A4/0x509784/0x50B2F8/0x50ECCC/0x50EEAB/0x512686/0x512D0C/0x512F49） | 需先构造 ConcRT 对象（本 PE 唯一游戏侧入口 = `MFSession ctor 0x485620` → `_TaskCollection 0x4EAFFE`）；MPG 的 `[+0x43C]=0` 不构造；WMV/MP4 时 **MFSession ctor 0x485681 无条件** `_TaskCollection`，可能先于 MFStartup 起线程 | `[已核]` 静态链 §5.1（CurrentContext 慢路径条件/0x4FC282→…→0x4EC7C8）；折叠重解码图里 0x4EC78B 有 9 个 ConcRT 内部直接调用点（§1.1.3）；当前 AOT 无 ConcRT；无 MPG 正常读数 | 客户端码/两端同一；ConcRT 库被静态链接两平台 |
| **C：仅非 MPG 或未证实** | **ConcRT 计时器队列工作线程** | **0x4EF4D7** `CreateTimerQueue`（`GetSharedTimerQueue` 0x4EF4AF）；**0x4EF9ED** `CreateTimerQueueTimer`（`event::wait_for_multiple` 0x4EF7BD）；回调 **0x4EF6E3** | 仅 ConcRT `event::wait_for_multiple` 的有限超时等待（`_TaskCollection::_FullAliasWait` / `event::wait` 链）；MPG 不进入 ConcRT | `[已核]` 折叠重解码（2026-12-17）；AOT `CreateTimerQueue*` 仍是 `addUnimplemented`（`kernel32_sync.cpp:1608-1611`）；无 MPG 读数 | 客户端码/两端同一 |
| **C：仅非 MPG 或未证实** | **ConcRT UMS 线程** | **0x50D63E** `call eax`（`UMS::CreateRemoteThreadEx`）；动态解析指针 `[0x55F19C]`（`UMS::Initialize` 0x50D45C，字符串 `"CreateRemoteThreadEx"` 0x53A568）；start **0x51194F** | 仅 ConcRT UMS 调度器（`UMSThreadProxy` ctor 0x5119D1 区域）；MPG 不进入 ConcRT | `[已核]` 折叠重解码/字符串；无 MPG 读数；AOT 无实现 | 客户端码/两端同一；UMS 只在 Windows 概念中存在 |
| **非线程（不要计入）** | user32 `SetTimer`/`WM_TIMER`；`WndProc`；`EnumFontFamiliesExA` 等 | 0x4B9BBB / 0x4BB50B / 0x4B99B7；主线程 `sub_412290` | 同主线程消息循环；`lpTimerFunc=NULL` | `[已核]` 静态；`winmm/report` §5；`SCOPE` 视频行 | 两端宿主 shim |
| **非线程（宿主事件依赖）** | `CBaseRenderer::WaitForRenderTime`（`sub_4D5710`） | 调用者 `sub_4D4000` 0x4D40ED；事件 +0x58/+0x54 | 正常 `Receive` 路径；#0=guest Stop/flush signal，#1=clock/render event；当前 AOT 只合成 #1 | §5.3；当前 AOT `WaitForMultipleObjects` special-case 0x4D5710..0x4D57FF；`IReferenceClock::AdviseTime` shim 未 SetEvent | 两端同一 host shim；`IReferenceClock` 是 guest 可见 COM 对象、由 shim 实现（不透传系统 clock）；参考语义见 BaseClasses 文档 |

> 各行对应复跑命令（均 2026-12-17 本次执行/读取）：A 档 `node tools/disasm.mjs --at --ea 0x4BB3F0 --lines 50`、`--at --ea 0x4B5FB0 --lines 40`；B 档 winmm `--at --ea 0x4CFB20 --lines 40`、`--at --ea 0x4D5E40 --lines 12` 与 `docs/03-emulator/winmm-thread.md`；B 档 DShow `--at --ea 0x4025F0 --lines 40`、`--at --ea 0x40261A --lines 8 --bytes 24`、`rg -n 'kAsyncVtbl' apps/emulator-lift/src/win32-obj/dshow/graph.cpp`；C 档 `--at --ea 0x487A80 --lines 45`、`--at --ea 0x488DC0 --lines 80`、`--at --ea 0x488EFD --lines 80`、`--at --ea 0x489040 --lines 40`；`0x4EA3C2`/`0x4EC7C8`/`0x4EF4D7`/`0x4EF9ED`/`0x50D63E` 为折叠块，用 `.tmp/redesign-verify/threads/collapsed.tsv`（PE 重解码）。

**分档说明（不裁决）**：
- **A 档仅 DirectSound** 是“正常 MPG 启动路径静态必然/高可能”的 guest 线程。它本身已足以否定单线程/TSO 简化；winmm 与 DShow 异步 pin 是否进首版，取决于首版 host 的 DShow/时钟契约（B 档两条都有明确的宿主可调条件）。
- **B 档** 的 winmm 是“当前正常 AOT 0 次、参考环境条件未知”；DShow 异步 pin 是“参考 DirectShow 合同会触发、当前 AOT shim 不触发”。两者都不应被误写成“MPG 正常路径必然线程”，也不应被误写成“静态没有线程”；两端都必须由 shim 定义其 guest 行为。
- **C 档** 的所有路径都依赖 WMV/MP4（`[+0x43C]=1`）或未证实的 ConcRT 使用；发行资产（MVS*.MPG/MVB001.MPG）不触发。**但若将来打开 WMV/MP4，MF session 与至少 `RegisterForExitTracking` 的 ConcRT 线程会从 MFSession ctor 先于 MFStartup 触发**，不能只按“MF shim E_FAIL”处理。
- **不包含**：音频 mixer（host-only，非 guest 执行上下文）、control WS（host-only）、SDL 内部线程（host-only）、参考 DirectShow/clock 在原程序环境可能创建的系统线程（不是 AGE 的 `CreateThread` 站点；新 lift 两端若模拟该行为，必须由 shim 自己提供宿主线程/事件）。若首版要提供与当前 AOT 相同的运行体验，这些 host-only 线程仍需由 host 侧设计（但不在“guest 线程清单”里）。

### 5.5 平台差异（两端同样重要；shim 口径）

- **编译事实**：`audio.cpp`、`winmm_context.cpp`、`winmm_timers.cpp`、`kernel32_sync.cpp`、`aot_winmm.cpp` 都在 `apps/emulator-lift/src/CMakeLists.txt` 无条件源列表（2026-12-17），没有 `#if WIN32` 包住线程实现；上述 A/B/C 的 **guest 创建点**都在 AGE 镜像里。`aot_host.cpp` 的 `_WIN32` 只用于 TSC/profile 与 Windows 头。这里的「无 `#if WIN32`」**只表示源文件在两个平台都被编译**，不表示透传、不表示平台语义自动相同、也不表示不需要 shim。
- **shim 口径（2026-12-17 用户更正，写入 `.tmp/redesign-verify/context.md:13-18`）**：**所有 guest 可见的 Win32 接口在 win x64 与 macOS arm64 两端都必须由 shim 实现，⛔ 不透传宿主系统**。Windows 上的 DirectShow / Media Foundation / WinMM / User32 / GDI 等系统组件不会因为宿主是 Windows 就成为 guest 可见语义的来源；guest 看到的行为由我们的 shim（以及目标程序自身代码）定义。平台差异只发生在 **shim 内部**：同一套 guest 可见合同，两端各自用宿主设施实现（宿主线程/信号/时钟/音频设备等）。
- **对本任务结论的影响**：
  - B 档的 winmm 回调与 DShow 异步 pin：是否创建线程/何时 signal，是**两端同一套 DShow/winmm shim 合同**的选择；不能写成「macOS 需要 shim、Windows 可以复用系统组件」。Windows 参考环境里的系统 DirectShow/clock/decoder 只用于解释**原程序**的参考行为/取证，**不是新 lift 的实现选项**。
  - C 档的 MF/ConcRT 线程：新 lift 两端都必须 shim MF；不能因为宿主是 Windows 就用系统 MF。若 WMV/MP4 不支持，两端都应明确不支持/abort；若支持，要自实现相应 MF/ConcRT 兼容行为。
  - 参考环境（原程序 Windows 真机）的线程证据仍是判断**目标程序 guest 行为**的依据；但要把它和「新 lift 在哪个平台如何 shim」分开。Windows 上不存在“复用系统组件所以自动有这些线程”的捷径；macOS 上也不存在“没有系统组件所以可以不管 guest 合同”的捷径。
- **平台实况（读数）**：当前 AOT 的音频 feeder 有 mac arm64 与 win32 读数；winmm 最终读数在 mac arm64，win32 的 movie/EOS 场景文档说尚待实测；当前 AOT 的 DShow host 两端都只调 Length/SyncRead。这些是 AOT 当前实现的运行读数，不是平台语义差异的许可。
- 新方案的真线程/每线程上下文/同步 shim 应对两端同样成立；平台差异只应在 **shim 内部**用哪些宿主设施实现（以及当前 AOT 的运行读数缺口）里体现。`context.md` 的更正明确作废此前「Windows 上新 host 复用系统 DirectShow/MF，从而系统线程真实存在」的写法。

### 5.6 本次追加核实的命令/读数（全部 2026-12-17）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
# 5.1 分支/调用链
node tools/disasm.mjs --at --ea 0x488DC0 --lines 80
node tools/disasm.mjs --at --ea 0x488EFD --lines 80
node tools/disasm.mjs --at --ea 0x487A80 --lines 45
node tools/disasm.mjs --at --ea 0x489040 --lines 40
node tools/disasm.mjs --at --ea 0x488F18 --lines 12
node tools/disasm.mjs --at --ea 0x485620 --lines 90
node tools/disasm.mjs --at --ea 0x4EB030 --lines 25       # _TaskCollection ctor → CurrentContext
node tools/disasm.mjs --at --ea 0x4EA7FB --lines 20       # CurrentContext 快/慢条件
node tools/disasm.mjs --at --ea 0x4FBBF8 --bytes 89       # static construction / bit 0x80000000
node tools/disasm.mjs --at --ea 0x4FBC10 --lines 40
node tools/disasm.mjs --at --ea 0x4FC260 --lines 30       # 定位 0x4FC282 slow path；指令细节用 collapsed.tsv 重解码核对
node tools/disasm.mjs --at --ea 0x4FB82F --lines 60
node tools/disasm.mjs --at --ea 0x50A030 --lines 30
node tools/disasm.mjs --at --ea 0x509DC1 --lines 12
node tools/disasm-fn.mjs callers 0x485620
node tools/disasm-fn.mjs callers 0x487A80
# 5.2/5.3（vtable / events）
node tools/disasm.mjs --at --ea 0x402960 --lines 20
node tools/disasm.mjs --at --ea 0x4D3860 --lines 60
node tools/disasm.mjs --at --ea 0x4D38A4 --lines 20
node tools/disasm.mjs --at --ea 0x4D3B00 --lines 25
node tools/disasm.mjs --at --ea 0x4D4000 --lines 180
node tools/disasm.mjs --at --ea 0x4D40DA --lines 30
node tools/disasm.mjs --at --ea 0x4D5710 --lines 60
node tools/disasm.mjs --at --ea 0x4D5780 --lines 60
node tools/disasm.mjs --at --ea 0x4D5860 --lines 40
node tools/disasm.mjs --at --ea 0x4D5980 --lines 150
node tools/disasm.mjs --at --ea 0x4D3E90 --lines 50
node tools/disasm.mjs --at --ea 0x4D4340 --lines 60
node tools/disasm-fn.mjs callers 0x4D3B00
node tools/disasm-fn.mjs callers 0x4D3E90
node tools/disasm-fn.mjs callers 0x4D4340
node tools/disasm-fn.mjs callers 0x4D5710
```
- 说明：折叠块 EA 的 `--at` 只显示 `; [N BYTES: COLLAPSED FUNCTION ...]` marker；其指令由本次 `collapsed.tsv`（PE 重解码）核对。0x4FC260 命令已在仓库根复跑成功；`0x4FC282..0x4FC2A3` 的指令来自 `collapsed.tsv`。其余命令的实际输出已写在 §5.1–§5.3。
- 公开文档（Microsoft Learn，2026-12-17 读取；作为原程序参考环境的平台语义，不是 PE 证据，也不是新 lift 可透传的宿主实现）：
  - [IAsyncReader (strmif.h)](https://learn.microsoft.com/en-us/windows/win32/api/strmif/nn-strmif-iasyncreader)（接口由下游 filter 的输入 pin 使用；`Request` 排队）
  - [Async Filter Sample](https://learn.microsoft.com/en-us/archive/blogs/mikewasson/async-filter-sample)（`CAsyncIo` 运行 worker thread；下游 parser 调 `Request`）
  - [CBaseRenderer class](https://learn.microsoft.com/en-us/windows/win32/directshow/cbaserenderer)（Receive 排程/阻塞；`m_RenderEvent`/`m_ThreadSignal`）
  - [CBaseRenderer::WaitForRenderTime](https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ee492533(v=winembedded.80))（两个事件语义：clock vs filter stop）
- 当前 AOT 代码引用：`objects.cpp:698-766`（`GetTime`/`AdviseTime`；`AdviseTime` 返回 S_OK 未 SetEvent）、`kernel32_sync.cpp:792-808`（`WaitForMultipleObjects` 的 #1 合成）、`graph.cpp:513,518`（只 Length/SyncRead）、`graph.cpp:1000-1170`（Pause/Run 顺序及 `invokeGuest` 点位）。

### 5.7 仍未核（追加）

- 5.1：`Str` 的实际内容与是否含路径（WMV/MP4 子串误命中）；`MFStartup` 前 ConcRT 线程是否在真机 WMV/MP4 确实创建（静态链 `[推断]`，真机 `[待核]`）。
- 5.2：真机（Windows）`0x402DA0` / `0x40261A` 是否在 LOGO/OP/剧情影片正常播完时命中；若使用的系统 decoder 只走 `SyncRead`，则不命中。
- 5.3：原程序参考环境中 `m_RenderEvent` 由哪个 clock 对象实现（参考系统的 clock vs 其它）以及是否在正常影片路径按 PTS 到期 signal；当前 AOT `AdviseTime` 不 SetEvent，合成 #1 是显式偏差；参考环境是否真的看到 #1 自然 signal 需断点/日志。**新 lift 两端都必须由 shim 实现 IReferenceClock/clock signal 语义，不能透传系统 clock。**
- 5.4：C 档的“未证实”部分（非 MF 的 ConcRT 使用）仍是下界；A/B 档的真机命中次数待 Windows 断点取值。
- 平台：win32 的当前 AOT winmm movie/EOS 场景未实测；按 `context.md`「shim 口径」新 lift **两端都必须 shim**（Windows 也不透传系统 DirectShow/MF/winmm/clock），B/C 档在两端都取决于 shim 契约；mac 没有系统 DShow/MF 只是宿主设施差异。
