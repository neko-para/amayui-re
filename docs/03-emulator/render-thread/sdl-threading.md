> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**SDL 3.4.18 源码/头取证**：线程硬约束；换 SDL 版本要重核。
# SDL3 里"哪些调用有线程/主线程限制"——本仓 vendored 源码取证

> 为 `REQ-01M9G4P5HTZKBNAWW5BD21F9HC` 的 **render-thread b** 设计取证。
> **只读**：本文件之外没有改动任何文件、没有 build、没有运行任何二进制。

## 0. 版本与取证面（先报版本）

| 项 | 值 | 依据 |
|---|---|---|
| SDL 版本 | **3.4.18** | `include/SDL3/SDL_version.h:47,56,65` → `SDL_MAJOR_VERSION 3` / `SDL_MINOR_VERSION 4` / `SDL_MICRO_VERSION 18` |
| 发行名 | `SDL_REVISION "vcpkg"` | `include/SDL3/SDL_revision.h`（`/* #undef SDL_VENDOR_INFO */`） |
| vcpkg 包 | `sdl3_3.4.18_x64-windows` | `apps/emulator-lift/out/vcpkg_installed/vcpkg/info/sdl3_3.4.18_x64-windows.list` |
| 头文件（vendored） | `apps/emulator-lift/out/vcpkg_installed/x64-windows/include/SDL3/` | 本仓实际 include 的那一份 |
| 源码（同版本 tarball） | `apps/vcpkg/downloads/libsdl-org-SDL-release-3.4.18.tar.gz` | vcpkg 构建该包用的同一份 source；`out/…/buildtrees` 已清理，本仓**没有**源码树 |

**头文件同一性已校验**：把 tarball 解到 `.tmp/aot-efficiency/sdl-src/` 后，
`SDL_gpu.h` / `SDL_video.h` / `SDL_events.h` / `SDL_mouse.h` / `SDL_messagebox.h` / `SDL_init.h` /
`SDL_hints.h` / `SDL_render.h` / `SDL_thread.h` / `SDL_version.h` 十个头与 vcpkg `include/` 下的
SHA256 **逐一相同**。⇒ 下文引头文件行号，等价于引本仓真正 include 的那份。

**下文所有 `path:line`**：`include/…` / `src/…` 都是 tarball 内路径（= 解压副本
`E:\Projects\amayui-re\.tmp\aot-efficiency\sdl-src\…`），行号按 **3.4.18** 该版本计。
标注：**【头文件契约】**= 头文件 Doxygen 的 `\threadsafety` / 正文；**【源码实现】**= SDL 自己的 `.c/.m`；
**【文档】**= SDL 仓自带的 `docs/*.md` / 头文件顶部长注释。

**复现**：

```powershell
tar -xzf E:\Projects\amayui-re-dev\apps\vcpkg\downloads\libsdl-org-SDL-release-3.4.18.tar.gz `
    -C E:\Projects\amayui-re\.tmp\aot-efficiency\sdl-src --strip-components=1 `
    SDL-release-3.4.18/src SDL-release-3.4.18/include
rg -n "main thread|SDL_IsMainThread|SDL_RunOnMainThread|threadsafety" <解压目录>/include/SDL3/SDL_gpu.h
rg -n "SDL_IsMainThread|SDL_OnVideoThread" <解压目录>/src
```

---

## 1. 先决事实：3.4.18 里的"main thread"**就是 video 线程**

这一条决定了后面所有"main thread"字样的含义，必须先立住。

**【源码实现】`src/SDL.c:194-196`**

```c
static SDL_ThreadID SDL_MainThreadID = 0;
static SDL_ThreadID SDL_EventsThreadID = 0;
static SDL_ThreadID SDL_VideoThreadID = 0;
```

**【源码实现】`src/SDL.c:272-284`（`SDL_IsMainThread` 的判定顺序）**

```c
bool SDL_IsMainThread(void)
{
    if (SDL_VideoThreadID) {
        return (SDL_GetCurrentThreadID() == SDL_VideoThreadID);
    }
    if (SDL_EventsThreadID) {
        return (SDL_GetCurrentThreadID() == SDL_EventsThreadID);
    }
    if (SDL_MainThreadID) {
        return (SDL_GetCurrentThreadID() == SDL_MainThreadID);
    }
    return true;
}
```

**【源码实现】`src/SDL.c:401-407`（video 线程是在 `SDL_InitSubSystem(SDL_INIT_VIDEO)` 里"定"下来的）**

```c
            // We initialize video on the main thread
            // On Apple platforms this is a requirement.
            // On other platforms, this is the definition.
            SDL_VideoThreadID = SDL_GetCurrentThreadID();
#ifdef SDL_PLATFORM_APPLE
            SDL_assert(SDL_VideoThreadID == SDL_MainThreadID);
#endif
```

**【源码实现】`src/SDL.c:376-378`（events 同理）**

```c
            // Note which thread initialized events
            // This is the thread which should be pumping events
            SDL_EventsThreadID = SDL_GetCurrentThreadID();
```

**【源码实现】`src/video/SDL_video.c:704`**：`_this->thread = SDL_GetCurrentThreadID();`（`SDL_VideoInit` 里）
**【源码实现】`src/video/SDL_video.c:774-777`**：

```c
bool SDL_OnVideoThread(void)
{
    return (_this && SDL_GetCurrentThreadID() == _this->thread);
}
```

**【头文件契约】`include/SDL3/SDL_init.h:315-320`**

```
 * On Apple platforms, the main thread is the thread that runs your program's
 * main() entry point. On other platforms, the main thread is the one that
 * calls SDL_Init(SDL_INIT_VIDEO), which should usually be the one that runs
 * your program's main() entry point.
```

**⇒ 对 render-thread b 的直接含义**

- 本仓 `SDL_Init(SDL_INIT_VIDEO)` 在进程主线程（`present_sdl.cpp:1073`），而**没有被 SDL 拉起的
  render 线程** ⇒ 在 SDL 眼里 "main thread" = `SDL_VideoThreadID` = **进程主线程**。
- ⛔ 反过来也成立：**谁调 `SDL_InitSubSystem(SDL_INIT_VIDEO)`，谁就变成"main thread"**。若将来把
  SDL 初始化搬进 render 线程，SDL 的"main thread"就跟着变成 render 线程 —— 那时所有主线程上的
  window/mouse/cursor 调用会**变成越界**。这是一条设计红线，不是"随便摆"。
- `SDL_IsMainThread()` 在**什么都没初始化**时对任何线程都返回 `true`（`src/SDL.c:283`）⇒ 早期用它
  当门不可靠（见 `## 待核`）。

---

## 2. 决策表

> 表里「允许的线程」一栏的 **M** = SDL 语义的 main thread（= video 线程，见 §1）；**W** = 创建该窗口的
> 线程（本仓 W == M）；**A** = any thread（契约明文写 `\threadsafety It is safe to call this function
> from any thread.`）；**未写** = 头文件与源码都**没有**线程约束文字 ⇒ 按「不保证」处理，别当 A 用。

| 组 | 调用 | 允许的线程 | 依据（path:line + 原文） | 对"渲染线程"的含义 |
|---|---|---|---|---|
| 初始化 | `SDL_Init` / `SDL_InitSubSystem` | **M** | 【头文件】`include/SDL3/SDL_init.h:202`「`SDL_INIT_VIDEO`: … should be initialized on the main thread」；`:227`「`\threadsafety This function should only be called on the main thread.`」；`:249` 同 `SDL_InitSubSystem` | 初始化留在主线程；render 线程只能**在 SDL 已初始化之后**建，绝不代调 `SDL_Init*` |
| 初始化 | 谁算 M | 由 video init 决定 | 【源码】`src/SDL.c:404` `SDL_VideoThreadID = SDL_GetCurrentThreadID();`；Apple 上 `:406` `SDL_assert(SDL_VideoThreadID == SDL_MainThreadID)` | render 线程若先 `SDL_Init(VIDEO)` 就成了 M ⇒ 主线程此后所有窗口调用无资格。**禁止** |
| 窗口 | `SDL_CreateWindow` | **M** | 【头文件】`include/SDL3/SDL_video.h:1175`「`\threadsafety This function should only be called on the main thread.`」 | 建窗继续在主线程；render 线程只能拿到已建好的 `SDL_Window*`（仅用于 GPU claim，且 claim 也在主线程） |
| 窗口 | `SDL_CreateWindow`（macOS 额外硬闸） | **进程 main() 线程** | 【源码】`src/video/cocoa/SDL_cocoavideo.m:63-65`「`if (![NSThread isMainThread]) { return NULL; }`」（`Cocoa_CreateDevice`，即 `SDL_VideoInit` 层面就拒绝） | mac 上不是"建议"：video 子系统本身在非 main 线程起不来；`present.h` 的设计不能靠 `SDL_RunOnMainThread` 绕过（见 §3.9） |
| 窗口 | `SDL_CreateWindow`（win32 实际检查） | 契约 M；源码**无**断言 | 【源码】`rg SDL_OnVideoThread src` 仅命中 `src/events/SDL_mouse.c:1496` 与 `src/hidapi/SDL_hidapi.c:391` ⇒ win32 窗口/视频后端**不校验**调用线程（`src/video/windows/SDL_windowswindow.c:722` 直接 `CreateWindowEx`） | win32 上"越界建窗"不会立刻炸 —— 这是**静默**风险，别拿"跑得通"当许可 |
| 窗口 | `SDL_DestroyWindow` | **M** | 【头文件】`include/SDL3/SDL_video.h:3010`「`\threadsafety This function should only be called on the main thread.`」（声明在 `:3018`） | 关窗留在主线程；render 线程必须在此之前退出并 join |
| 窗口 | `SDL_GetWindowSize` | **M** | 【头文件】`SDL_video.h:1865`；【源码】`src/video/SDL_video.c:3232-3241` 直接读 `window->w/h`（**无锁、非原子**） | 渲染线程**不能**自己查窗口尺寸；主线程采样后以快照（atomic/消息）下发 |
| 窗口 | `SDL_GetWindowSizeInPixels` | **M** | 【头文件】`SDL_video.h:2006`「main thread」；【源码】`src/video/SDL_video.c:3303-3335` → 驱动回调 | 同上；`d3d9_gpu.cpp` 的 letterbox/尺寸必须在主线程算或由主线程下发 |
| 窗口 | `SDL_GetWindowFlags` | **M** | 【头文件】`SDL_video.h:1674` | 本仓 `present_sdl.cpp:1763` / `gui/config_window.cpp:361` 都在主线程；render 线程别读 |
| 窗口 | `SDL_SetWindowTitle` / `SDL_SetWindowPosition` / `SDL_SetWindowSize` / `SDL_SetWindowFullscreen` / `SDL_SyncWindow` | **M** | 【头文件】`1699` / `1781` / `1842` / `2351` / `2379`（各自 `\threadsafety … main thread`） | 全留主线程。`SDL_SyncWindow` 在 macOS 会**在内部循环调 `SDL_PumpEvents()`**（`src/video/cocoa/SDL_cocoawindow.m:3455`）⇒ 更不能跨线程 |
| 窗口 | `SDL_GetWindowProperties` / `SDL_SetPointerProperty`（GPU 后端自己用） | 未写（按 W 用） | 【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:6612`、`7178` 无锁读写窗口属性 | claim 必须在 W；别在 render 线程碰窗口属性 |
| 事件 | `SDL_PumpEvents` | **M** | 【头文件】`include/SDL3/SDL_events.h:1099`「main thread」；【源码】`src/events/SDL_events.c:1499-1500`「`// This should only be called on the main thread, check in debug builds` / `SDL_assert(SDL_IsMainThread());`」 | 只能主线程泵；render 线程不得代泵（否则 win32 拿到的是**自己线程**的消息队列，见下一行） |
| 事件 | `SDL_PumpEvents`（win32 后端） | M（= 建窗线程） | 【源码】`src/video/windows/SDL_windowsevents.c:2622` `while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))`（`WIN_PumpEvents`）；`:2583-2600` `WIN_PumpEventsForHWND` 注释「Simplified event pump for using when creating and destroying windows」 | Win32 消息队列**按线程**归属：`PeekMessage(NULL)` 只取调用线程的窗口消息 ⇒ 换线程泵 = 收不到本窗口消息（OS 语义；SDL 源码结构与之相容） |
| 事件 | `SDL_PollEvent` / `SDL_WaitEvent` / `SDL_WaitEventTimeout` | **M** | 【头文件】`SDL_events.h:1270-1271`「As this function may implicitly call SDL_PumpEvents(), you can only call this function in the thread that initialized the video subsystem.」+ `:1302`/`:1326`/`:1356` threadsafety main thread | `present_sdl.cpp:1021-1028` 的泵留主线程 |
| 事件 | `SDL_PushEvent` / `SDL_AddEventWatch` 等 | **A** | 【头文件】`SDL_events.h:1453`,`1476`,`1507`「It is safe to call this function from any thread.」 | **render 线程 → 主线程**的合法单向通道；但 event watch/filter 回调「**may run in a different thread**」（`:1491`, `:1410`）⇒ 回调里别碰渲染状态 |
| GPU 设备 | `SDL_CreateGPUDevice` / `SDL_DestroyGPUDevice` | **未写** | 【头文件】`include/SDL3/SDL_gpu.h:2256`、`:2435`：两个函数**都没有** `\threadsafety` 行（对比 `:2586` 的 `SDL_GetGPUDeviceProperties` 有）；【源码】`src/gpu/SDL_gpu.c:602-608` 只要求**video 已初始化**（否则 `"Video subsystem not initialized"`） | 设备创建/销毁只能放在"video 已初始化之后、且没有别人在用 device"时（本仓 = 主线程）。**不要**当成 A 类 |
| GPU 设备 | device 跨线程使用 | 头文件未禁止，但**无任何线程保证** | 【头文件】`SDL_gpu.h:538-539`「In multi-threading scenarios, you should only access a command buffer on the thread you acquired it from.」；`:53-55`「Complex scenes can use multiple command buffers, maybe configured across multiple threads in parallel, as long as they are submitted in the correct order」 | device 句柄可以给另一个线程用（SDL 未禁止，且后端内部有锁），**但**"能传"≠"能并发"：并发点只有 command buffer 的**线程亲和**与提交顺序两条硬线 |
| GPU 命令 | `SDL_AcquireGPUCommandBuffer` | 任意线程，但**整条 CB 绑该线程** | 【头文件】`SDL_gpu.h:3154-3157`「The command buffer may only be used on the thread it was acquired on. The command buffer should be submitted on the thread it was acquired on.」 | render 线程**可以**自己 acquire 一条 CB 并全程自己录、自己交（这是 SDL 明确支持的多线程形状）。但若那条 CB 要呈现，就得在主线程 acquire（见 swapchain 组） |
| GPU 命令 | `SDL_SubmitGPUCommandBuffer` | **acquire 它的那个线程** | 【头文件】`SDL_gpu.h:4372`「This must be called from the thread the command buffer was acquired on.」；`:4374-4375`「All commands in the submission are guaranteed to begin executing before any command in a subsequent submission begins executing.」；【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:7985`→`8158` 全程持 `renderer->submitLock` | 两个线程各自 submit 时，**帧序 = 谁先拿到 submitLock**，不是"谁先算完" ⇒ 跨线程提交必须有显式同步，否则帧序漂移（见 §3.8） |
| GPU 命令 | `SDL_SubmitGPUCommandBufferAndAcquireFence` | 同上 | 【头文件】`SDL_gpu.h:4398`「This must be called from the thread the command buffer was acquired on.」 | 交完立刻拿 fence，是"跨帧/跨线程交接"的唯一凭据 |
| GPU 命令 | `SDL_CancelGPUCommandBuffer` | 同上 | 【头文件】`SDL_gpu.h:4426`「This must be called from the thread the command buffer was acquired on.」 | 失败路径同样受线程约束 |
| swapchain | `SDL_ClaimWindowForGPUDevice` | **W**（= 建窗线程，本仓 = M） | 【头文件】`SDL_gpu.h:4127-4129`「You should only call this function from the thread that created the window.」+ `:4141-4142`「`\threadsafety This function should only be called from the thread that created the window.`」 | claim 必须主线程 ⇒ Present-only 拆分（拆单 a）在这条上就不成立 |
| swapchain | `SDL_AcquireGPUSwapchainTexture` | **W** | 【头文件】`SDL_gpu.h:4261-4263`「You MUST NOT call this function from any thread other than the one that created the window.」+ `:4276-4277` threadsafety 同句 | 采集换帧纹理 = 主线程独占 |
| swapchain | `SDL_WaitAndAcquireGPUSwapchainTexture` | **W** | 【头文件】`SDL_gpu.h:4333-4335`「You MUST NOT call this function from any thread other than the one that created the window.」+ `:4351-4352` | 本仓唯一现役采集口（`d3d9_gpu.cpp:1840`）⇒ 它连着"等 vsync"一起钉在主线程 |
| swapchain | `SDL_WaitForGPUSwapchain` | **W** | 【头文件】`SDL_gpu.h:4305-4306` | 同上 |
| swapchain | `SDL_ReleaseGPUSwapchainTexture` | （头文件里**没有**独立函数） | 见 `SDL_gpu.h:4245-4248`：swapchain 纹理「should only be referenced by the command buffer used to acquire it」，且「automatically be submitted for presentation when the command buffer is submitted」⇒ 释放 = 提交那条 CB | 换帧纹理不单独 release：**提交即呈现**，而提交受 `:4372` 约束 ⇒ 等价于"W 线程提交" |
| swapchain | 为什么"acquire/present 必须在窗口线程" | 契约 + 源码无锁状态 | 契约见上两行；【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:7626-7669`：`D3D12_INTERNAL_FetchWindowData(window)` 后直接读写 `windowData->inFlightFences[] / frameCounter / needsSwapchainRecreate`，**没有任何锁**；`:8135-8140` 在 `submitLock` 里改同一个 `frameCounter`；`:7191` claim 时注册 `SDL_AddWindowEventWatch(... D3D12_INTERNAL_OnWindowResize ...)`，`:6616-6626` 该 watch 在**泵事件的线程**上把 `needsSwapchainRecreate = true` | 这是"acquire 必须在窗口线程"的**源码级**依据：swapchain 状态与"泵事件线程"共享且不加锁 ⇒ 放别的线程 = 数据竞争（不是性能问题） |
| swapchain | `SDL_GetGPUSwapchainTextureFormat` / `SDL_SetGPUSwapchainParameters` / `SDL_WindowSupportsGPUPresentMode` | 未写（按 W 用） | 【头文件】`SDL_gpu.h:4238` / `4192` / `4119` 均**无** `\threadsafety`；`4192` 的实现会 `D3D12_Wait` + 重建 swapchain（`SDL_gpu_d3d12.c:7274-7278`） | 契约缺省不等于安全：present mode/格式查询与重建都动窗口 swapchain ⇒ 一律按 W 处理 |
| fence | `SDL_SubmitGPUCommandBufferAndAcquireFence` | acquire 线程 | 见上 | 提交方拿 fence |
| fence | `SDL_WaitForGPUFences` | **未写**（头文件只有"Blocks the thread"） | 【头文件】`SDL_gpu.h:4457-4477`（无 `\threadsafety`）；【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:8268-8291`：先 `SDL_LockMutex(renderer->submitLock)` 再 `WaitForMultipleObjects(..., INFINITE)`，**等完才解锁** | 跨线程等 fence **能工作**（后端自己被 submitLock 串起来），代价是：**等的人把提交方一起挡住**（含主线程 Present 的那次 submit）⇒ 设计里"谁等"要挑 |
| fence | `SDL_QueryGPUFence` | **未写**，实现是原子读 | 【头文件】`SDL_gpu.h:4479-4492`；【源码】`SDL_gpu_d3d12.c:1558-1564` `ID3D12Fence_GetCompletedValue(...) == D3D12_FENCE_SIGNAL_VALUE`（无锁） | 非阻塞轮询可以放心跨线程（读的是 GPU 已完成值） |
| fence | `SDL_ReleaseGPUFence` | **未写**，实现是原子引用计数 | 【头文件】`SDL_gpu.h:4494-4508`；【源码】`SDL_gpu_d3d12.c:1545-1556` `SDL_AtomicDecRef` → `fenceLock` 归还池 | 谁最后引用谁放；release 与 query 不能和"还在等它的线程"抢同一个 fence（需上层约定） |
| fence | 用 fence 做"上一帧完成" | 可行（有源码支撑，非明文契约） | 【头文件】`SDL_gpu.h:96-103`「submitting the command buffer with SDL_SubmitGPUCommandBufferAndAcquireFence() will return a fence handle that **the app can poll or wait on in a thread**」 | ⇒ **跨线程"上一帧完成"同步可行**；但这条只说 poll/wait 可发生在"a thread"，没说"与 acquire 不同的线程" ⇒ 记为【源码支持 / 契约未明写】，实测见 `## 待核` |
| 上传 | `SDL_MapGPUTransferBuffer` / `SDL_UnmapGPUTransferBuffer` | **未写** | 【头文件】`SDL_gpu.h:3865-3895`（无 threadsafety）；正文只约束「You must unmap the transfer buffer before encoding upload commands.」；【源码】`src/gpu/SDL_gpu.c:2760-2776` 直接转发；`src/gpu/d3d12/SDL_gpu_d3d12.c:5927-5956`（upload buffer 持久映射；`cycle` 时按原子引用计数 `CycleActiveBuffer`） | 映射本身可在任意线程做，**但**：① 同一 transfer buffer 不能两个线程同时写；② 映射期间写的内容要在"编码进 copy pass"之前 unmap ⇒ 设计上按 **每帧/每线程独占一块 staging** 最省事 |
| 上传 | `SDL_UploadToGPUTexture` / `SDL_UploadToGPUBuffer` / `SDL_DownloadFromGPUTexture` / `SDL_DownloadFromGPUBuffer` | **copy pass 所在 CB 的线程** | 【头文件】`SDL_gpu.h:3919-3920`（"The upload occurs on the GPU timeline"）、`:4014-4015`（download「not guaranteed to be copied until the command buffer fence is signaled」）；【源码】`src/gpu/SDL_gpu.c:2796-2820`：`SDL_BeginGPUCopyPass` 返回的是**command buffer header 里内嵌的** `copy_pass`（`return (SDL_GPUCopyPass *)&(commandBufferHeader->copy_pass);`）；`:2854-2858` upload 用 `COPYPASS_COMMAND_BUFFER` | **没有独立的"上传线程"概念**：copy pass 就是 CB 的一部分 ⇒ 上传的线程 = CB acquire 的线程。render 线程要上传 → 它自己 acquire 一条**纯 copy** CB（`SDL_gpu.h:3159-3164` 明说这是推荐形状：每帧两条 CB，一条 render、一条 copy） |
| 上传 | `SDL_UpdateTexture`（SDL_Renderer 路径，本仓 CPU 回退） | **M** | 【头文件】`include/SDL3/SDL_render.h:1318`「main thread」 | CPU 回退路径也在主线程；render 线程方案不能顺手把 `SDL_UpdateTexture` 搬走 |
| Renderer | `SDL_CreateRenderer` / `SDL_RenderPresent` / `SDL_RenderReadPixels` / `SDL_RenderTexture` … | **M** | 【头文件】`SDL_render.h:262`（CreateRenderer）/ `2604`（RenderPresent）/ 同族**全部** main thread（该文件 `\threadsafety` 共 102 处，其中只有 10 处是「any thread」） | 本仓 `--present window` 的回退路径（`present_sdl.cpp:1452`）与截图（`:1433`）都在主线程 ⇒ **不能**作为"渲染线程"的对象 |
| 光标 | `SDL_SetWindowRelativeMouseMode` / `SDL_ShowCursor` / `SDL_HideCursor` / `SDL_SetCursor` / `SDL_CreateSystemCursor` | **M** | 【头文件】`include/SDL3/SDL_mouse.h:470`（relative mode）/ `768`（ShowCursor）/ `790`（HideCursor）/ `704`（SetCursor）/ `684`（CreateSystemCursor） | 本仓**目前没有**这些调用（`rg` 在 `src/`、`tests/` 均无命中）；若 render 线程化后要加光标控制，仍只能主线程 |
| 鼠标 | `SDL_GetGlobalMouseState` | **M** | 【头文件】`SDL_mouse.h:339`「main thread」 | 本仓未调用（`rg` 无命中）；将来也别在 render 线程查 |
| 鼠标 | `SDL_GetMouseFocus` / `SDL_GetMouseState` | **M** | 【头文件】`SDL_mouse.h:273`（GetMouseFocus）/ `:303`（GetMouseState）「main thread」；本仓 `present_sdl.cpp:713` 在主线程用 | 保留在主线程的输入泵里 |
| 鼠标 | `SDL_CaptureMouse`（win32 **有运行时检查**） | **M** | 【源码】`src/events/SDL_mouse.c:1490-1498`：「Windows mouse capture is tied to the current thread, and must be called from the thread that created the window being captured. Since we update the mouse capture state from the event processing, any application state changes must be processed on that thread as well.」+ `if (!SDL_OnVideoThread()) return SDL_SetError("SDL_CaptureMouse() must be called on the main thread");` | 这是**整个 SDL3 里唯一一处运行时硬检查**（除 tray）：它点名了"事件处理线程 = 窗口线程"这条链 |
| 对话框 | `SDL_ShowMessageBox` | **建父窗的线程**（无父窗则 M） | 【头文件】`include/SDL3/SDL_messagebox.h:147-150`「This function should be called on the thread that created the parent window, or on the main thread if the messagebox has no parent.」+ `:171` threadsafety main thread；【源码】`src/video/SDL_video.c:6016-6021` 内部会调 `SDL_GetKeyboardFocus()` / `SDL_UpdateMouseCapture(false)` / `SDL_SetRelativeMouseMode(false)` / `SDL_ShowCursor()` —— 全是 M 类 | 本仓 `present_sdl.cpp:1725` 在主线程弹框；render 线程**不能**自己弹（要么经主线程，要么 `SDL_RunOnMainThread`） |
| 对话框 | `SDL_ShowMessageBox`（macOS 实现自己兜底） | 源码会自 marshal 到 main | 【源码】`src/video/cocoa/SDL_cocoamessagebox.m:134-140`：`if ([NSThread isMainThread]) … else dispatch_sync(dispatch_get_main_queue(), ^{…})` | mac 上跨线程调用**不会**立刻错，但会**同步阻塞**到主线程能跑 ⇒ 不是"可以用"，是"会卡" |
| 对话框 | `SDL_ShowOpenFolderDialog`（本仓 `gui/config_ui.cpp:163`） | **M**，且回调可能在**别的线程** | 【头文件】`include/SDL3/SDL_dialog.h:154-155`「This function should be called only from the main thread. The callback may be invoked from the same thread or from a different thread」；`:125` 同句 | 已有"回调跨线程"的先例 ⇒ 本仓有现成的"从别的线程回主线程"模式可参照 |
| 杂项 | `SDL_GetTicks` / `SDL_GetTicksNS` / `SDL_Delay` | **A** | 【头文件】`include/SDL3/SDL_timer.h:195`,`209`,`226`,`239`,`256`,`274`,`292`「It is safe to call this function from any thread.」 | render 线程可以用（本仓 `present_sdl.cpp:373,420` 已在用） |
| 杂项 | `SDL_Log*` | **A** | 【头文件】`include/SDL3/SDL_log.h:149-525` 全部「any thread」；`:67`「when logging from multiple threads」 | render 线程可以打日志（但⛔ 不许变成每帧输出，见 AGENTS §12.8） |
| 杂项 | `SDL_GetError` / `SDL_SetError` | **未取证** | 本文件**没有**取证 `include/SDL3/SDL_error.h` 的线程语义（不猜 TLS） | 若 render 线程要独立报错字符串，先补取证：见 `## 待核` 第 6 条 |

---

## 3. 逐条回答（1–9）

### 3.1 `SDL_Init` / `SDL_InitSubSystem(SDL_INIT_VIDEO)` 与 `SDL_CreateWindow`

| 平台 | 结论 | 原文 |
|---|---|---|
| 全平台（契约） | `SDL_INIT_VIDEO` **应在 main thread 初始化**；`SDL_Init`/`SDL_InitSubSystem` 的 threadsafety = main thread | 【头文件】`include/SDL3/SDL_init.h:81`「`SDL_INIT_VIDEO` implies `SDL_INIT_EVENTS`, **should be initialized on the main thread**」；`:202` 同句；`:227`、`:249` threadsafety |
| 全平台（源码） | 调用者**就是** video 线程；Apple 上还有 `SDL_assert(VideoThreadID == MainThreadID)` | 【源码】`src/SDL.c:401-407` |
| win32 | 与上面同（"definition"，不是"requirement"）；后端**不**校验 | 【源码】`src/SDL.c:401-403` 注释；`rg SDL_OnVideoThread src/video/windows` **零命中** |
| macOS | **硬要求**：非 main 线程连 video device 都拿不到 | 【源码】`src/video/cocoa/SDL_cocoavideo.m:63-65` |
| `SDL_CreateWindow` | **M**（契约）；macOS 上必然在 main（因为 video init 已在 main） | 【头文件】`SDL_video.h:1175` |

**对设计的含义**：SDL 的"主线程"是**被 `SDL_InitSubSystem(SDL_INIT_VIDEO)` 绑定的那个线程**。
本仓今天把它绑在主线程上，这是**现有事实**，不是 SDL 强制（Apple 除外）。⛔ 不要为了"让 render
线程碰窗口"而改成在 render 线程 init —— 那只是把约束换个方向绑，还会让 mac 直接起不来。

### 3.2 `SDL_PumpEvents` / `SDL_PollEvent` 能不能在非主线程？

**不能。** 四条互相独立的依据：

1. 【头文件】`include/SDL3/SDL_events.h:1099`：`SDL_PumpEvents` 的 `\threadsafety This function should only be called on the main thread.`
2. 【头文件】`SDL_events.h:1270-1271`：`SDL_PollEvent` 「As this function may implicitly call SDL_PumpEvents(), you can only call this function in the thread that initialized the video subsystem.」（`:1318-1319` `SDL_WaitEvent`、`:1343-1344` `SDL_WaitEventTimeout` 同句）
3. 【源码】`src/events/SDL_events.c:1499-1500`：`SDL_PumpEventsInternal` 开头 `// This should only be called on the main thread, check in debug builds` + `SDL_assert(SDL_IsMainThread());`
4. 【源码】`src/SDL.c:376-378`：初始化 events 的线程「This is the thread which should be pumping events」。

**win32 后端源码怎么说**：

- `src/video/windows/SDL_windowsevents.c:2602-2622`（`WIN_PumpEvents`）：核心是
  `while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) { … TranslateMessage(&msg); DispatchMessage(&msg); }`。
  `hwnd == NULL` 的 `PeekMessage` 只返回**调用线程**的消息队列（Win32 语义）⇒ 在 render 线程调，
  本窗口的消息**根本取不到**，`DispatchMessage` 也不会跑窗口过程（窗口过程负责把 `WM_*` 变成
  `SDL_Event`）。⇒ "能编译、能返回" 但事件全丢。
- `src/video/windows/SDL_windowsevents.c:2583-2600`（`WIN_PumpEventsForHWND`）注释：
  「Simplified event pump for using when creating and destroying windows」—— SDL 自己在**建窗线程**上
  局部泵，进一步说明"泵 = 建窗线程"。
- `src/video/windows/SDL_windowswindow.c:1117-1135`（`WIN_RaiseWindow` 的 force 路径）用
  `GetCurrentThreadId()` + `AttachThreadInput(...)` —— win32 窗口操作**默认自己就在窗口线程**。

**对设计的含义**：事件泵必须留在主线程；render 线程要"知道"输入，只能读主线程发布的快照
（或走 `SDL_PushEvent` 反方向）。⛔ 不许"让 render 线程顺便泵一下"。

### 3.3 `SDL_GPUDevice` 的线程安全

| 问题 | 答案 | 依据 |
|---|---|---|
| `SDL_CreateGPUDevice` 所在线程 | **契约未写**；只要求 video 已初始化 | 【头文件】`SDL_gpu.h:2256-2259` **无** `\threadsafety`；【源码】`src/gpu/SDL_gpu.c:602-608` |
| device 能否跨线程使用 | 契约**既不禁止也不保证**；只有 command buffer 的线程亲和是硬线 | 【头文件】`SDL_gpu.h:538-539`；`:53-55` |
| command buffer 是否线程亲和 | **是**（acquire / 使用 / 提交 / cancel 同一线程） | 【头文件】`SDL_gpu.h:3154-3157`、`4372`、`4398`、`4426` |
| 后端内部有没有锁 | 有，但**只为后端自己的一致性**，不构成契约 | 【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:7534-7536` `acquireCommandBufferLock`；`:7985`/`:8158` `submitLock`；`:7180`/`:7238` `windowLock`；`:1530` `fenceLock`；`:1326` `pool->lock` |

**对设计的含义**：SDL 明确支持"多线程各自开 command buffer，按正确顺序提交"。但它**不保证**
device 级调用（创建设备/纹理/管线、map transfer buffer）的并发安全，也没有文档化的锁语义。
⇒ 本仓若把"录制"搬到 render 线程，**device 级创建/销毁继续留在主线程**（或 render 线程独占阶段），
只让 render 线程做"acquire CB → 录 → submit（或交给主线程 submit）"。

### 3.4 swapchain：五条调用的线程规则

| 调用 | 允许线程 | 原文 |
|---|---|---|
| `SDL_ClaimWindowForGPUDevice` | **建窗线程** | `SDL_gpu.h:4127-4129`「You should only call this function from the thread that created the window.」；`:4141-4142` threadsafety 同句 |
| `SDL_AcquireGPUSwapchainTexture` | **建窗线程** | `SDL_gpu.h:4261-4263`「You MUST NOT call this function from any thread other than the one that created the window.」；`:4276-4277` |
| `SDL_WaitAndAcquireGPUSwapchainTexture` | **建窗线程** | `SDL_gpu.h:4333-4335`（同句）；`:4351-4352` |
| `SDL_ReleaseGPUSwapchainTexture` | **没有这个函数**（`rg SDL_ReleaseGPUSwapchainTexture include/SDL3/SDL_gpu.h` 零命中） | 换帧纹理「should only be referenced by the command buffer used to acquire it」+「automatically be submitted for presentation when the command buffer is submitted」（`SDL_gpu.h:4245-4248`） |
| `SDL_SubmitGPUCommandBuffer` | **acquire 该 CB 的线程** | `SDL_gpu.h:4372` |

> ★ **`SDL_ReleaseGPUSwapchainTexture` 在 3.4.18 里不存在**：`rg "SDLCALL SDL_[A-Za-z]*GPUSwapchain[A-Za-z]*\("`
> 只命中 `WindowSupportsGPUSwapchainComposition:4100` / `SetGPUSwapchainParameters:4192` /
> `GetGPUSwapchainTextureFormat:4238` / `AcquireGPUSwapchainTexture:4290` / `WaitForGPUSwapchain:4314` /
> `WaitAndAcquireGPUSwapchainTexture:4360`。换帧纹理「提交即呈现」，没有单独的 release 步。
> 拆 swapchain 只能用 `SDL_ReleaseWindowFromGPUDevice`（`SDL_gpu.h:4155-4167`，**无** `\threadsafety`
> 文字，但实现会 `D3D12_Wait` + `DestroySwapchain`，`d3d12:7225-7236` ⇒ 实际按 W 用）。

**"acquire/present 必须在窗口线程"在本仓源码里的依据**（不只是头文件一句话）：

1. 契约三连：上面 `4127-4129` / `4261-4263` / `4333-4335` 都点名 "the thread that created the window"。
2. 【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:7626-7669`：`D3D12_INTERNAL_AcquireSwapchainTexture` 里
   `windowData = D3D12_INTERNAL_FetchWindowData(window);` 之后**无锁**读写
   `windowData->needsSwapchainRecreate` / `inFlightFences[frameCounter]` / `frameCounter`。
3. 【源码】`SDL_gpu_d3d12.c:7191`：claim 时 `SDL_AddWindowEventWatch(SDL_WINDOW_EVENT_WATCH_NORMAL, D3D12_INTERNAL_OnWindowResize, window);`；
   `:6616-6626` 该 watch 收到 `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED` 就把 `needsSwapchainRecreate = true`。
   **谁收到这个事件？** 泵事件的那个线程（= 建窗线程）⇒ swapchain 状态天然是"窗口线程 + 建窗线程"共享的。
4. 【源码】`SDL_gpu_d3d12.c:8135-8140`（在 `submitLock` 里）：
   `windowData->inFlightFences[windowData->frameCounter] = ...; windowData->frameCounter = (windowData->frameCounter + 1) % windowData->swapchainTextureCount;`
   —— acquire 也写同一个 `frameCounter`，但**不在** `submitLock` 里 ⇒ 两个线程同时 acquire/submit 同一窗口 = 竞争。
5. 【源码】`SDL_gpu_d3d12.c:6719` 在 swapchain 创建里调 `SDL_GetWindowSizeInPixels(...)`（本身就是 M 类，
   `SDL_video.h:2006`）；`:7014` 用 `SDL_GetPointerProperty(..., SDL_PROP_WINDOW_WIN32_HWND_POINTER, ...)` 取 HWND。

**⇒ 结论**：这条是**硬约束**，而且理由比"文档这么写"更强：swapchain 的每窗口状态**没有锁**，且与
"泵事件的线程"共享。拆单 a（Present-only 拆分）不可行的判断成立。

### 3.5 `SDL_GPUFence` 的线程规则；跨线程做"上一帧完成"可行吗

| 调用 | 线程 | 原文/实现 |
|---|---|---|
| `SDL_SubmitGPUCommandBufferAndAcquireFence` | acquire 线程 | `SDL_gpu.h:4398` |
| `SDL_WaitForGPUFences` | **未写** | `SDL_gpu.h:4457-4477`（只有 "Blocks the thread until…"）；【源码】`d3d12:8268-8291` 先拿 `submitLock`，`WaitForMultipleObjects(..., INFINITE)`，**解锁在等完之后** |
| `SDL_QueryGPUFence` | **未写**，实现无锁 | `SDL_gpu.h:4479-4492`；【源码】`d3d12:1558-1564` 读 `ID3D12Fence_GetCompletedValue` |
| `SDL_ReleaseGPUFence` | **未写**，实现原子计数 | `SDL_gpu.h:4494-4508`；【源码】`d3d12:1545-1556` |
| `SDL_WaitForGPUIdle` | **未写** | `SDL_gpu.h:4443-4455` |

**跨线程"上一帧完成"可行吗？→ 可行，且这是 SDL 自己描述的形状**：

- 【头文件】`SDL_gpu.h:96-103`：「When the app uses SDL_DownloadFromGPUTexture() … submitting the
  command buffer with SDL_SubmitGPUCommandBufferAndAcquireFence() will return a fence handle that the app
  can **poll or wait on in a thread**. Once the fence indicates that the command buffer is done processing,
  it is safe to read the downloaded data.」
- 【源码】等待路径自己被 `submitLock` 串起来 ⇒ 两个线程同时等/交不会把后端弄坏。

**但两条代价必须写进设计**（都是本仓源码能读出来的）：

1. `SDL_WaitForGPUFences` **握着 `submitLock` 等**（`d3d12:8268-8292`）⇒ 它等的时候，**主线程那次带
   swapchain 的提交会被挡住**。⇒ 让 render 线程"等上一帧"会直接伤 Present。
2. fence 只在**提交之后**存在；"上一帧完成"的语义是"那次 submit 的 fence 已 signal"，
   与"这一帧的 swapchain 纹理可再 acquire"是**两件事**（后者由 SDL 内部的
   `windowData->inFlightFences[frameCounter]` 管，`d3d12:7644-7669`）。⛔ 不要用自家 fence 去替代
   SDL 的 swapchain 节奏。

### 3.6 纹理/缓冲上传的线程规则

- **copy pass 在哪个 command buffer 里录**：`SDL_BeginGPUCopyPass` 返回的就是**那条 CB 内嵌的结构**：
  【源码】`src/gpu/SDL_gpu.c:2796-2820`
  ```c
  COMMAND_BUFFER_DEVICE->BeginCopyPass(command_buffer);
  commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
  ...
  return (SDL_GPUCopyPass *)&(commandBufferHeader->copy_pass);
  ```
  ⇒ **copy pass 没有独立身份**，它的线程 = CB 的线程。`SDL_UploadToGPUTexture` 内部就是
  `COPYPASS_COMMAND_BUFFER->UploadToTexture(...)`（`SDL_gpu.c:2854-2858`）。
- **`SDL_UploadToGPUTexture` / `SDL_UploadToGPUBuffer`**：契约只讲 GPU 时间线
  （`SDL_gpu.h:3919-3920`「The upload occurs on the GPU timeline. You may assume that the upload has
  finished in subsequent commands.」），**没有** `\threadsafety` ⇒ 线程约束**继承 copy pass**。
- **`SDL_DownloadFromGPUTexture`**：`SDL_gpu.h:4012-4015`「This data is not guaranteed to be copied
  until the command buffer fence is signaled.」 ⇒ 读回必须"提交 + 等 fence 之后"才有效（本仓
  `d3d9_gpu.cpp:821-865` 正是这个形状）。
- **`SDL_MapGPUTransferBuffer`**：`SDL_gpu.h:3865-3883` 无 threadsafety；正文「You must unmap the
  transfer buffer before encoding upload commands.」；【源码】`d3d12:5927-5956`（upload buffer 持久映射，
  `cycle` 时按原子引用计数换内部 buffer）。
- **cycle 语义**（决定"要不要分帧 staging"）：`SDL_gpu.h:309-353` —— 资源在 pending/active CB 里算
  "bound"，`cycle=true` 时轮转到未绑定的内部副本，「This means you don't have to worry about complex
  state tracking and synchronization **as long as cycling is correctly employed**」。

**对设计的含义**：render 线程若只做"上传 + 画"，它可以自己 acquire 一条 CB、自己 `BeginGPUCopyPass`
录上传、自己画、自己 submit —— 这是 SDL 允许的。**但**它的 staging（transfer buffer）与
`MapGPUTransferBuffer` 必须**独占**（一个 buffer 同一时间只有一个线程在写），否则 `cycle` 的原子
引用计数救不了"两个线程同时 map 同一 buffer"。

### 3.7 窗口相关调用的主线程/窗口线程约束（本仓实际用到的那批）

全部是 **M**（`\threadsafety This function should only be called on the main thread.`）：

| 调用 | 行 | 本仓调用点 |
|---|---|---|
| `SDL_GetWindowSizeInPixels` | `SDL_video.h:2006` | `present_sdl.cpp:720,770,797,1470` |
| `SDL_SetWindowTitle` | `SDL_video.h:1699` | 本仓**未调用**（`rg` 无命中） |
| `SDL_SetWindowRelativeMouseMode` | `SDL_mouse.h:470` | 本仓**未调用** |
| `SDL_GetGlobalMouseState` | `SDL_mouse.h:339` | 本仓**未调用** |
| `SDL_ShowCursor` / `SDL_HideCursor` | `SDL_mouse.h:768` / `790` | 本仓**未调用** |
| `SDL_SetCursor` / `SDL_CreateSystemCursor` | `SDL_mouse.h:704` / `684` | 本仓**未调用** |
| `SDL_ShowMessageBox` | `SDL_messagebox.h:171` + 正文 `:147-150` | `present_sdl.cpp:1725` |
| `SDL_GetWindowFlags` | `SDL_video.h:1674` | `present_sdl.cpp:1763`、`gui/config_window.cpp:361` |
| `SDL_SetWindowFullscreen` | `SDL_video.h:2351` | 本仓**未调用** |
| `SDL_SetWindowSize` | `SDL_video.h:1842` | `present_sdl.cpp:1407,1638` |
| `SDL_GetWindowPosition` | `SDL_video.h:1807` | `present_sdl.cpp:1787` |
| `SDL_GetWindowSize` | `SDL_video.h:1865` | `present_sdl.cpp:719,771,796,824,1151,1776` |

> ★ 诚实边界：任务清单里 `SDL_SetWindowTitle` / `SDL_SetWindowRelativeMouseMode` /
> `SDL_GetGlobalMouseState` / `SDL_ShowCursor` / `SDL_SetCursor` / `SDL_SetWindowFullscreen`
> **在本仓源码里一处都没有**（`rg` 在 `apps/emulator-lift/src`、`tests` 全无命中）。它们仍是 **M**，
> 但那是"将来要加时的约束"，不是"今天已经在踩的坑"。

**源码补充**（为什么 M 不只是文档要求）：

- `SDL_GetWindowSize` 的实现直接读 `window->w` / `window->h`（`src/video/SDL_video.c:3236-3240`），
  **无锁、非原子**；写侧是泵事件时更新的。⇒ 跨线程读 = 数据竞争。
- `SDL_ShowMessageBox` 的实现会调 `SDL_GetKeyboardFocus()` / `SDL_UpdateMouseCapture(false)` /
  `SDL_SetRelativeMouseMode(false)` / `SDL_ShowCursor()` / `SDL_ResetKeyboard()`
  （`src/video/SDL_video.c:6016-6021`）—— 一串 M 类状态。⇒ 它"顺带"要求的也是 video 线程。
- macOS 的 `SDL_ShowMessageBox` 会自己 `dispatch_sync` 到主队列
  （`src/video/cocoa/SDL_cocoamessagebox.m:134-140`）⇒ 跨线程不炸，但会把调用线程**同步锁死**。

### 3.8 多帧在飞（cross-frame pipelining）SDL_GPU 的推荐形状

| 问题 | 答案 | 依据 |
|---|---|---|
| 每帧几个 command buffer | 常见 1 条；SDL 推荐"每帧两条"（render+compute 一条，copy 一条）以减 pass 数 | 【头文件】`SDL_gpu.h:3159-3164`「a common design pattern is to acquire two command buffers per frame where one is dedicated to render and compute passes and the other is dedicated to copy passes…」；`:50-55`「many apps will just need one command buffer per frame」 |
| 每帧都要 fence 吗 | **不必**。只有你需要"知道 GPU 何时完成"（读回 / 复用资源 / 跨线程交接）时才要 | 【头文件】`SDL_gpu.h:96-103`；`:309-329`（"If data resources are bound, it is unspecified when that data will be unbound **unless you acquire a fence**…However, this doesn't mean you need to track resource usage manually"） |
| 帧数（frames in flight） | 默认 **2**，范围 **1..3**；调它会 **stall + flush** 命令队列 | 【头文件】`SDL_gpu.h:4198-4225`「The default value when the device is created is 2… The minimum value … is 1, and the maximum is 3.」+「calling this function will stall and flush the command queue」；【源码】`d3d12:9606` `renderer->allowedFramesInFlight = 2;` |
| swapchain 帧数 | `clamp(allowedFramesInFlight, 2, 3)`（最小 2 张） | 【源码】`src/gpu/d3d12/SDL_gpu_d3d12.c:6722` `windowData->swapchainTextureCount = SDL_clamp(renderer->allowedFramesInFlight, 2, 3);`；`:6721` 注释「Min swapchain image count is 2」 |
| transfer buffer 要分帧吗 | 不是"要分帧"，是"**别覆盖还被引用的数据**"：要么 `cycle=true`，要么自己多块 | 【头文件】`SDL_gpu.h:309-353`（cycling 的完整语义）；`:3868-3874` unmap 后才能编码 |
| 提交顺序 | 严格按提交顺序 | 【头文件】`SDL_gpu.h:4374-4375`；`:534-536`（CB 结构注释）「Command buffers are executed in submission order. If you submit command buffer A and then command buffer B all commands in A will begin executing before any command in B begins executing.」 |

**⇒ 推荐形状（本仓可用）**：
`每帧 1 条 CB（acquire → 录 → submit）` + `staging 用 cycle 或 2~3 块轮转` +
`swapchain 2~3 张（默认 2）` + `只在"需要读回 / 需要跨线程交接"时 acquire fence`。
跨帧流水线的真正闸口**不是** CB 数量，而是 `allowedFramesInFlight`（默认 2）+ swapchain 的
`inFlightFences`（`d3d12:7644-7669`：非 block 时拿不到就返回 NULL，block 时等最老的那张）。

### 3.9 win32 vs macOS 的差异（只要源码/文档能支撑的）

| 差异 | win32 | macOS | 依据 |
|---|---|---|---|
| video 初始化线程 | 定义式（谁调谁是 M），无检查 | **硬要求**：非 main 线程 `Cocoa_CreateDevice` 直接 `return NULL` | `src/SDL.c:401-407`；`src/video/cocoa/SDL_cocoavideo.m:63-65` |
| 窗口/鼠标调用越界 | **不检查**（除 `SDL_CaptureMouse` 有 win32 专属运行时检查） | 不检查（多数直接调 AppKit，越界 = 未定义/崩） | `rg SDL_OnVideoThread src` → 仅 `SDL_mouse.c:1496`；`src/events/SDL_mouse.c:1490-1498` |
| 全屏切换 | 直接 `SetWindowPos`/样式切换 | 走 `performSelectorOnMainThread:@selector(toggleFullScreen:)` + 异步 transition（需 `SDL_SyncWindow`） | `src/video/cocoa/SDL_cocoawindow.m:944`；`SDL_video.h:2338-2340` |
| `SDL_SyncWindow` | **没有实现**（win32 无 `SyncWindow` 槽）⇒ no-op | 实现里**循环调 `SDL_PumpEvents()`**，最多 2.5 s | `rg SyncWindow src/video/windows` 零命中；`src/video/cocoa/SDL_cocoawindow.m:3446-3468` |
| 消息框 | `TaskDialog` 一类，**不等泵**（该文件无 `PumpEvents`/`PeekMessage`） | 自己 `dispatch_sync` 到主队列 | `rg PumpEvents src/video/windows/SDL_windowsmessagebox.c` 零命中；`SDL_cocoamessagebox.m:134-140` |
| 事件泵 | `PeekMessage(NULL)`（**线程局部**队列） | `[NSApp nextEventMatchingMask:]`（AppKit 只能 main） | `src/video/windows/SDL_windowsevents.c:2622`；`src/video/cocoa/SDL_cocoaevents.m:633-636` |
| SDL 自己起的辅助线程 | 有：raw input 专用 `CreateThread` + 隐藏窗口 | **未取证**（本文件没查 cocoa 的辅助线程；只查到 cocoa 没有 `CreateThread` 级别的证据） | `src/video/windows/SDL_windowsrawinput.c:185` |

**哪些在 mac 上必须 `SDL_RunOnMainThread`**（严格按本仓源码能支撑的）：

- **任何 window / mouse / cursor / renderer 调用**：头文件契约是 main thread；mac 上
  `SDL_RunOnMainThread` 是唯一被文档化的"从别的线程做 main thread 事"的通道
  （`include/SDL3/SDL_init.h:344-361`：`\threadsafety It is safe to call this function from any thread.`）。
- **`SDL_ShowMessageBox`**：mac 实现自己会 marshal（不必你包），**但会同步阻塞** ⇒ 仍然建议在主线程弹。
- **不需要**：`SDL_CreateGPUDevice` / `SDL_MapGPUTransferBuffer` / `SDL_QueryGPUFence` /
  `SDL_WaitForGPUFences` / `SDL_GetTicks` / `SDL_Log` —— 这些没有 main-thread 契约。
- ⚠ `SDL_RunOnMainThread` 的**执行时机**是"下一次泵事件"（`src/events/SDL_events.c:1405-1431`：
  入队 + `SDL_SendWakeupEvent()`，真正执行在 `SDL_RunMainThreadCallbacks()`，由
  `SDL_PumpEventsInternal` 调用，`src/events/SDL_events.c:1509`）⇒ **它不是"随时能插队"的机制**；
  如果主线程正在等 fence（`submitLock` 被占）或没在泵，它会延迟。`wait_complete=true` 时会
  `SDL_WaitSemaphore` 阻塞调用线程（`:1438`）。⇒ ⛔ 不要在 render 线程的每帧热路径上用
  `SDL_RunOnMainThread(wait=true)` 去要窗口尺寸 —— 那等于把整帧卡在主线程的泵节奏上。

---

## 4. 结论：可行的线程拓扑

> 判据：**硬约束** = 本仓 vendored 源码/头文件明文写了，违反会静默错或直接崩；
> **习惯** = 本仓自己立的规矩（`present.h:14` / `host_thread_gate.h`），SDK 没这么要求。

1. **【硬约束】SDL 的"main thread"只能是进程主线程 —— 因为 `SDL_Init(SDL_INIT_VIDEO)` 在主线程，
   而 SDL 用"谁 init 谁是 main"来定义它**（`src/SDL.c:401-407`；mac 上还是 `SDL_assert`）。
   ⇒ render 线程**不得**调用任何 `SDL_Init*`；也不得有任何"把 video 初始化搬到 render 线程"的方案。

2. **【硬约束】窗口 / 事件泵 / 光标 / 对话框 / SDL_Renderer 全部钉在主线程。**
   最硬的证据是 `SDL_PumpEvents` 的 `SDL_assert(SDL_IsMainThread())`（`src/events/SDL_events.c:1500`）
   与 `SDL_CaptureMouse` 的 win32 运行时检查（`src/events/SDL_mouse.c:1496-1498`，附加注释点名
   "事件处理线程 = 窗口线程"）。render 线程**不能**代泵、不能读窗口尺寸、不能弹框。

3. **【硬约束】swapchain 整条链（claim / acquire / wait-and-acquire / present-blit / 提交那条 CB）
   必须在建窗线程。** 依据是契约三连（`SDL_gpu.h:4127-4129` / `4261-4263` / `4333-4335`）**加上**
   D3D12 后端里 swapchain 的每窗口状态**完全无锁**、且与"泵事件线程"共享
   （`d3d12:7191` 的 `SDL_AddWindowEventWatch` → `:6616-6626` 写 `needsSwapchainRecreate`；
   `:7626-7669` 无锁读写；`:8135-8140` 在 `submitLock` 里改 `frameCounter`）。
   ⇒ **Present 不可能是 render 线程的活**；拆单 a 的前提正确。

4. **【硬约束】一条 command buffer 从 acquire 到 submit/cancel 必须同一个线程；copy pass 是 CB 的
   内嵌结构（`src/gpu/SDL_gpu.c:2820`），所以"上传"也没有独立线程。**
   ⇒ 可行形状：**render 线程自己 acquire 一条"离屏" CB（画到 target 纹理）+ 自己 submit**，
   主线程只负责"acquire 带 swapchain 的 CB + 把 target blit 到 swapchain + submit"。
   两条线程都会 submit ⇒ 必须显式排帧序（提交顺序 = 谁先拿到 `submitLock`，
   `d3d12:7985`/`8158`），否则帧序漂移。

5. **【硬约束（顺序性）】跨线程提交时，"帧序"没有 API 保证。**
   `SDL_gpu.h:4374-4375` 只保证"提交顺序即执行顺序"，而两个线程的提交顺序由锁竞争决定。
   ⇒ 要么**只有一个提交者**（render 线程录完把 CB 交给主线程提交 —— 但 CB 是线程亲和的，
   `SDL_gpu.h:3154-3157`，⛔ 这条走不通），要么**用 fence/信号量让两次 submit 串行**。
   ⚠ 注意 `SDL_WaitForGPUFences` 会**握着 `submitLock` 等**（`d3d12:8268-8292`）⇒ 谁的等放在主线程，
   谁的 Present 就会被拖慢。这是本设计里最需要实测的一处代价。

6. **【习惯，不是 SDL 要求】"SDL_GPU 设备只能一个线程用"是本仓自己的单线程契约**
   （`src/host/present.h:14`「单线程契约：sink 只在主线程（Machine::run / shim）被调用」；
   `d3d9_gpu.cpp:81-84` 用它论证"让出令牌期间没有第二条流"）。
   SDK 侧：device 级调用**没有** threadsafety 文字（`SDL_gpu.h:2256` / `2435`），后端内部有锁
   （`d3d12:7534`/`7985`/`7180`/`1530`）⇒ **"设备跨线程"不被禁止，只是不被保证**。
   同理 `host_thread_gate.h` 的"宿主 UI 只主线程"闸也是本仓规矩（它的判据是 `onOwnerThread()`，
   不是 SDL 的 `SDL_IsMainThread()`）。

7. **【可行但需实测】fence 可以当"上一帧完成"的跨线程信号**：`SDL_gpu.h:96-103` 明说 fence
   "the app can **poll or wait on in a thread**"，`SDL_QueryGPUFence` 的实现是无锁原子读
   （`d3d12:1558-1564`）。但**契约没有**写"等它的线程可以不是 acquire 它的线程" ⇒ 记为
   "源码支持 / 契约未明写"，落到 `## 待核`。

---

## 5. 待核（源码里找不到依据、只能实测 / 只能读实现细节）

1. **win32 上"非主线程建窗 / 非主线程泵事件"的真实失败模式**：契约是 M，但 win32 后端**没有任何
   运行时检查**（`rg SDL_OnVideoThread src/video/windows` 零命中）。到底会"完全收不到事件"、
   "偶发丢事件"还是"看起来正常"，本仓源码给不出答案 ⇒ **只能实测**（且这属于"设计要避开"的事，
   不建议在产线做实验）。
2. **macOS 上"非 main 线程建窗"**：源码只在 `Cocoa_CreateDevice`（video init 层）拒绝；
   `Cocoa_CreateWindow`（`src/video/cocoa/SDL_cocoawindow.m:2429`）**没有** assert ⇒ AppKit 层的行为
   本仓源码看不出来 ⇒ 待实测（mac 侧本来也只做兼容性验证）。
3. **`SDL_CreateGPUDevice` 在非 video 线程调用**：头文件无 threadsafety、实现只查
   `SDL_GetVideoDevice()`（`src/gpu/SDL_gpu.c:602-608`）⇒ 文档不支持也不禁止。
   本仓若想"render 线程建 device"，需要实测（且 D3D12 的 device 创建会碰 DXGI 全局状态）。
4. **跨线程 `SDL_WaitForGPUFences`（等别的线程提交的 fence）**：只有
   `SDL_gpu.h:96-103` 的"poll or wait on in a thread"一句 + D3D12 的 `submitLock` 实现；
   契约**没有**写明跨线程合法 ⇒ 需一次最小程序实测（本仓纪律：不许凭记忆）。
5. **两个线程各自 acquire/submit 时的帧序**：`SDL_gpu.h:4374-4375` 只谈"提交顺序"，不谈"两个提交者
   的先后如何确定"；`d3d12` 的 `submitLock` 只保证不撕裂、不保证公平/有序 ⇒ **只能实测**（看是否
   出现"第 N 帧在 N+1 帧之后呈现"）。
6. **`SDL_GetError` / `SDL_SetError` 的线程局部性**：本文件没有深入取证
   （未在 `SDL_error.h` 里找到明确措辞）⇒ 若 render 线程要独立报错字符串，需另查
   `SDL_error.c` 的 TLS 实现。
7. **`SDL_IsMainThread()` 在"什么都还没 init"时恒真**（`src/SDL.c:283` `return true;`）⇒ 任何
   "启动早期用它当门"的代码都不可靠。本仓若要加断言，必须等 `SDL_INIT_VIDEO` 之后。
8. **`SDL_SetGPUSwapchainParameters` / `SDL_GetGPUSwapchainTextureFormat` /
   `SDL_WindowSupportsGPUPresentMode` 没有 threadsafety 文字**（`SDL_gpu.h:4192`/`4238`/`4119`），
   但实现会重建 swapchain / 查 `D3D12_Wait`（`d3d12:7274-7278`）⇒ 实际必须按 W 用；
   "契约缺省"是否等于"可以在任意线程"，本仓源码给不出答案 ⇒ 归入"按 W 处理"的保守口径。
9. **本仓现有单线程契约的边界**：`src/host/present.h:14` 的"只在主线程"是**本仓约定**，SDL 侧并不禁止
   device 跨线程 ⇒ 若 render-thread b 要引用它当"硬约束"，必须写成"本仓约定"而不是"SDL 要求"
   （否则将来别人按 SDK 文档改会撞墙）。
