> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**只读普查（2026-12-11）**：渲染入口 / 18 条同步点 / GPU 句柄归属 / 候选切法。设计输入，未失效。
# render-thread b · 渲染路径与同步点普查

> 需求：`REQ-01M9G4P5HTZKBNAWW5BD21F9HC` 第 1 条（把渲染搬渲染线程；先设计再实现）。
> 口径：**只读普查**。取证日 2026-12-11，代码在 dev 工作树 `E:\Projects\amayui-re-dev`（== main `00997fff`），
> 未构建、未跑游戏/测试、未改任何源码。下文所有路径都相对 `apps/emulator-lift/`。
>
> 标记：**【读出】**= 我在源码/头文件里直接看到的（给符号名，可 `rg` 复现）；
> **【推断】**= 由读出的结构推出来的、需要跑一次或做实验才能落定的东西（同时也会出现在 `## 待核`）。

---

## 怎么查

```powershell
# 0) 先确认工作树就是普查对象（本轮读数：00997fff，clean）
git -C E:\Projects\amayui-re-dev log --oneline -1
git -C E:\Projects\amayui-re-dev status --porcelain

# 1) 谁真的"呈现"：只有两处调 HeadlessPresenter::present
rg -n 'presenter\(\)\.present' apps\emulator-lift\src

# 2) 渲染入口 / 屏障 / 转发壳（符号名就是锚，行号会漂）
rg -n 'rasterFlush|rasterQueue|rasterSyncToGuest|rasterSyncFromGuest|rasterDirty|rasterTargetBase' apps\emulator-lift\src
rg -n 'submitFrame|submitDirect|presentOverlay|pumpHostEvents|needsGuestPixels' apps\emulator-lift\src\win32-obj\present_sdl.cpp
rg -n 'needsGuestPixels|wantsGuestPixels|materialized' apps\emulator-lift\src\win32-obj\d3d9.cpp

# 3) GPU 资源创建/释放（SDL_GPU 句柄都在 d3d9_gpu.cpp；窗口/renderer 在 present_sdl.cpp）
rg -n 'SDL_CreateGPU|SDL_ReleaseGPU|SDL_DestroyGPU|SDL_ClaimWindow|SDL_ReleaseWindowFromGPUDevice|SDL_SubmitGPUCommandBuffer|SDL_WaitForGPUFences' `
   apps\emulator-lift\src\win32-obj\d3d9_gpu.cpp

# 4) 主线程回路 / Present 观察点 / 控制层 pause
rg -n 'presentGateThunk|observePresentStop|setPresentGate|setFreezeFrame' apps\emulator-lift\src\aot
rg -n 'devBoundaryBeforePump|devBoundaryAfterPump|control_->serve|presentGateThunk' apps\emulator-lift\src\aot\aot_run.cpp

# 5) SDL 的线程合同（判"能不能搬"的硬依据，本机 vcpkg 头 = SDL 3.4.18，gitignored）
rg -n 'MUST NOT call this function from any thread other|should only be called on the main thread' `
   apps\emulator-lift\out\vcpkg_installed\x64-windows\include\SDL3\SDL_gpu.h `
   apps\emulator-lift\out\vcpkg_installed\x64-windows\include\SDL3\SDL_render.h

# 6) 既有口径文档（**读它们比读注释快**）
#    docs/03-emulator/present-readback.md  「消费者」+「7 个显式读点」
#    src/host/gpu_raster.h 的文件头（合批 / 屏障 / 队列契约）
#    src/win32-obj/d3d9_gpu.cpp 的文件头（屏障清单 + 令牌让出政策）
#    src/core/guest_token.h（唯一容器锁的不变式）
#    src/win32-obj/host_thread_gate.h（宿主 UI 的"非主线程 = 响亮停"闸门）
```

---

## 0. 结论速览（先看这 6 条）

1. **guest 可见的"呈现"只有 2 个汇点**：`d3d9::Present` 与 `ddraw::Flip`，都落到
   `HeadlessPresenter::present`（`present.cpp`）。（【读出】`rg 'presenter\(\)\.present'` 只有两处。）
2. 真正的**像素生产**在 `GpuRaster`（`SdlGpuRaster`，`d3d9_gpu.cpp`）与两个 sink
   （`SdlWindow::submitFrame` 的 SDL_Renderer 路径 / `submitDirect` 的 GPU 直出路径），
   而 **SDL_GPU 句柄只在 `d3d9_gpu.cpp` 里创建/释放**、`SDL_Window`/`SDL_Renderer`/streaming 纹理
   只在 `present_sdl.cpp`（`SdlWindow::Impl`）里。⇒ "渲染线程"的边界天然就是这两个文件之间那条线。
3. 今天的**同步面**（§2.1 逐条列了 18 行）= 7 个"guest 显式读点"
   （`docs/03-emulator/present-readback.md` 的清单：`GetRenderTargetData` / 后缓冲 `LockRect` /
   `UpdateSurface` / `LoadSurfaceFromSurface`(=`copySurfaceRect`) / 纹理 `LockRect` /
   `SetRenderTarget` 旧目标 / `Clear`）
   + Present 自身（needs 谓词两支）
   + 4 类诊断/测量点（`--dump-frame` / freeze / `frameStats` / `--present-screenshot`+captureForTest / 控制层暂停与快照）
   + 换 target / 设备销毁与 `Reset` / 窗口 profile 读数。
   **漏一个就是静默旧帧**——这正是 `[present-readback]` Phase B 那一单的形状。
4. 主线程今天**已经**在等 GPU/呈现（`SDL_WaitForGPUFences` / `SDL_WaitAndAcquireGPUSwapchainTexture` /
   `SDL_RenderPresent`），但都在 `GuestToken::YieldGuard` 里（让出令牌让音频 feeder 跑 guest）——
   所以"渲染搬线程"的收益不是"少等"，而是"**等的时候主线程能去跑 guest**"。
5. SDL 3.4.18 的合同**禁掉了几种切法**：`SDL_Init` / `SDL_CreateWindow` /
   `SDL_RenderPresent` / `SDL_UpdateTexture` / `SDL_RenderReadPixels` 一律"main thread only"；
   `SDL_ClaimWindowForGPUDevice` 必须是**建窗口那个线程**；`SDL_AcquireGPUSwapchainTexture`
   "MUST NOT call from any thread other than the one that created the window"；
   每个 command buffer "may only be used / submitted on the thread it was acquired on"。
   ⇒ 「SdlWindow + device + present 整条搬走」与「present-only 拆分」都**不是选项**。
   【读出】SDK 头原文见 `## 6.3`。
6. 唯一有利润空间、且不撞 SDL 合同的切法是**候选 A**：主线程只做"入队 + 快照 + guest 像素搬运"，
   把 **GPU 命令编码 / 提交 / fence 等待 / pipeline·sampler·target 的懒建** 搬到渲染线程；
   窗口、swapchain、`SDL_RenderPresent`、事件泵、叠层脚本、所有 guest 内存访问都留在主线程。

---

## 1. 入口清单

### 1.1 总图（谁 → 谁）

```
guest(code) ──shim 桩 EA──> win32-shim/d3d9.cpp::shimPresent ──> d3d9::present ─┐
guest(code) ──shim 桩 EA──> win32-shim/ddraw.cpp::shimFlip   ──> ddraw::flip  ──┤
                                                                                v
                                                   HeadlessPresenter::present（present.cpp）
                                                    ├─ ++frame_count_ / present-tail 盖章
                                                    ├─ freeze?(=控制层) 拷 guest 像素
                                                    ├─ sink_->submitFrame ──> SdlWindow::submitFrame
                                                    │                          ├─ renderer 路径：SDL_UpdateTexture+draw+overlay+shot
                                                    │                          │             +SDL_RenderPresent（YieldGuard）
                                                    │                          └─ 直出路径：Impl::submitDirect
                                                    │                                        ├─ directUploadGuest?(若 target 不 current)
                                                    │                                        ├─ drawOverlay（QJS+字体）
                                                    │                                        ├─ directPresent（acquire swapchain+blit+submit）
                                                    │                                        └─ directReadback(若 shot)
                                                    ├─ --dump-frame ⇒ arena.dumpBmp（guest 像素）
                                                    └─ gate_fn_（控制层 serve / 外部停 / --time-limit / 服务失败）

GPU 光栅（与上面**分离**）：d3d9_pipeline / d3dx9_sprite → GpuRaster::rasterQueue（入队）
                              → rasterFlush（Present / Clear / 换 target / 读点）→ SDL_SubmitGPUCommandBuffer
```

### 1.2 逐条

| # | 入口符号 | 文件 | 谁调用 | GPU / CPU 工作 | guest 可见结果 |
|---|---|---|---|---|---|
| 1 | `HeadlessPresenter::present` | `src/host/present.cpp` | **只有** `d3d9::present` 与 `ddraw::flip` | 无 GPU；`++frame_count_`、present-tail 盖章、freeze（可选，拷整幅 guest 像素）、BMP dump（可选）、调用 gate | 帧号 / `--max-frames` / 停因 / `sink` 成败（**失败只记账**，不改 guest 的返回码） |
| 2 | `d3d9::present`（= `D3D9::Present` 的实现） | `src/win32-obj/d3d9.cpp` | `win32-shim/d3d9.cpp`（`IDirect3DDevice9::Present`） | **needs 谓词**分三支：① `rasterSyncToGuest`（flush+下载+等 fence）② `rasterFlush` only ③ 镜像不是后缓冲 ⇒ 只 flush。可选 `frameStats`（仅 `--log-level debug`）与 `LIFT_GPU_SUBMITS` 读数 | `D3DERR` / `S_OK`；guest 后缓冲像素；`kDvPresents`；`--max-frames` 置停 |
| 3 | `ddraw::flip`（DDraw Flip） | `src/win32-obj/ddraw_surface.cpp` | `win32-shim/ddraw.cpp`（`IDirectDrawSurface::Flip`） | 自己**不用** GPU 光栅（DDraw 像素由 guest 直接写）；无 sink 时只有记账。**有 sink** 时后面的 `submitDirect` 会：若 target 不 current ⇒ `directUploadGuest` 整幅上传 guest→target，再 blit（= 这条路上唯一会发生的 GPU 工作） | `kDevFlips`；帧号；`--max-frames`；窗口像素 |
| 4 | `SdlWindow::submitFrame`（renderer 路径） | `src/win32-obj/present_sdl.cpp` | `HeadlessPresenter::present` → `PresentSink::submitFrame` | `SDL_SetRenderTarget(nullptr)` / 建/更新 streaming texture（`SDL_UpdateTexture` 整幅） / `SDL_RenderClear`+`SDL_RenderTexture` / overlay / 截图 / `SDL_RenderPresent`（`YieldGuard`） / 末尾 `pumpHostEvents()` | **窗口像素**（不是 guest）；`--present-screenshot`；测试 capture |
| 5 | `SdlWindow::Impl::submitDirect`（GPU 直出） | 同上 | 同上（`direct_present && direct`） | 若 target 不 current 先 `directUploadGuest`（guest→target 整幅上传）；`drawOverlay`；`directPresent`（acquire swapchain / letterbox blit / overlay 混合 blit / submit）；可选 `directReadback`（target→CPU 重建窗口像素）；`pumpEvents(0)` | **窗口像素**；`--present-screenshot` |
| 6 | `SdlWindow::presentOverlay` | 同上 | 只有 `ui::presentUi`（`src/ui/present_ui.cpp`），它在 `drawOverlay` 里，`drawOverlay` 只在 `submitFrame`/`submitDirect` 里 | renderer：按需建 capacity 纹理 + `SDL_UpdateTexture` + 一次 1:1 `SDL_RenderTexture`（临时关 LETTERBOX）；直出：转 `GpuDirectPresenter::directOverlay`（自己一个 CB 上传） | **只改窗口像素**；⛔ 不进 guest、⛔ 不进 `--dump-frame` |
| 7 | `SdlWindow::pumpHostEvents` / `pumpHostEvents(int)` | 同上 | (a) `submitFrame`/`submitDirect` 的尾部；(b) `WindowManager::setHostEventPump` 装进去的回调 ← guest 的 `GetMessageA`（blocking，`wait_ms=5`）/ `PeekMessageA`·`WaitMessage`（`wait_ms=0`）。**presenter 级 `HeadlessPresenter::pumpHostEvents()` 生产上无调用点**（`rg` 零命中；只有测试给假 sink 留了空实现） | `SDL_PumpEvents`/`SDL_WaitEventTimeout` + 事件→`WM_*` 翻译 + 关窗/ESC 的停判据 | 输入事件进 guest 消息队列；关窗 ⇒ `WM_CLOSE`；ESC/QUIT ⇒ 宿主停 |
| 8 | `GpuRaster::rasterPrepare` | `src/win32-obj/d3d9_gpu.cpp`（真实现）/ `src/host/gpu_raster.h`（接口） | `d3d9_pipeline::submitPrimitives`、`d3dx9_sprite::compositeBatch`、`directUploadGuest` | 建/换 color target（`SDL_CreateGPUTexture`）、按尺寸复用 depth、换 target 前 flush+回读旧 guest | 无直接 guest 结果；决定"镜像对哪块 guest 像素" |
| 9 | `GpuRaster::rasterSyncFromGuest` | 同上 | 三条 `!rasterDirty()` 路径（pipeline / sprite / `directUploadGuest`） | 整幅 guest→target 上传（`SDL_CreateGPUTransferBuffer` + copy pass） | 无（把 guest 当权威写进镜像） |
| 10 | `GpuRaster::rasterSyncToGuest` | 同上 | **7 个显式读点 + Present + 测量点**（见 §2.1） | 先 `rasterFlush`，再 `downloadInto`（copy pass + `SDL_SubmitGPUCommandBufferAndAcquireFence` + `SDL_WaitForGPUFences` + map + memcpy 到 guest） | **guest 后缓冲/纹理像素变成最新** ⇒ 这是最主要的"guest 可见"副作用 |
| 11 | `GpuRaster::rasterQueue` / `rasterQueueEffect` | 同上 | `d3d9_pipeline::submitPrimitives`、`d3dx9_sprite::compositeBatch` | **只入队**：顶点 `std::vector::assign` 拷贝、纹理像素当场拷进 `staging_`、`pipelineFor` 当场解析（可能建 GPU pipeline、`ensureVertexBuffer` 可能建 VB） | 无（真正的画在 flush） |
| 12 | `GpuRaster::rasterFlush` | 同上（唯一真实现）；`present_sdl.cpp` 是转发壳 | 直接调用 **9 处**都在 `d3d9.cpp`（`clear` 3：有序屏障 + 两个分支；`present` 2；`lockBackBuffer` 1；`updateSurface` 1；`copySurfaceRect` 1；`getRenderTargetData` 1）+ `d3d9_pipeline.cpp::setRenderTarget` + `d3dx9_sprite.cpp::onLostDevice`；间接 5 处：`rasterSyncToGuest` / `rasterPrepare` / `directUploadGuest` / `directPresent` / `directReadback` | 取 CB → 逐段 `[copy 上传][render pass]` → 只 `SDL_SubmitGPUCommandBuffer` 一次；清 depth/color 的 arm 在这里消费 | 无直接 guest 结果（但把 target 写成新内容，后续读回才可见） |
| 13 | `GpuRaster::rasterRequestColorClear` / `rasterRequestDepthClear` | 同上 | `d3d9::clear` | 只置 arm（颜色还绑 target 身份 + `dirty_=true`） | 无（下一次真的录 pass 的 flush 才落地） |
| 14 | `GpuRaster::rasterDiscardTarget` | 同上 | `d3d9::destroyDeviceState` / `d3d9::resetDeviceState` | 丢队列 / staging / 镜像（⛔ 不回读即将释放的 guest 像素） | 无（防 use-after-free / 写坏复用 arena） |
| 15 | `GpuDirectPresenter::directAttachWindow` / `directPresent` / `directReadback` / `directOverlay` / `directUploadGuest` / `directSetTargetCurrent` | 同上 | `SdlWindow::init`（attach）、`submitDirect`/`presentOverlay`（其余） | claim/释放 swapchain；acquire swapchain（阻塞）+ blit + submit；target→CPU 重建窗口像素；叠层上传 + 混合 draw | **窗口像素**（guest 完全不可见） |

补充（读出来的两个反直觉点）：

- **`--present headless` 也建窗口 + GPU device，但没有 sink**：`run_app.cpp` 的
  `wopt.hidden = present_mode == "headless" || present_hidden`、`wopt.raster_gpu = true`；
  `SdlWindow::init` 里 `SDL_Init(VIDEO)` → `SDL_CreateGPUDevice` →（claim 不成立时）`SDL_CreateRenderer`。
  而 `presenter().setSink(...)` **只在 `present_mode != "headless"` 时调**。
  ⇒ 「headless 也要 GPU device」与「headless 不走 `submitFrame`」是两件事，设计时别合并：
  headless 档的像素路径只有 **GPU 光栅 + guest 后缓冲**（没有 window 呈现），
  诊断只能靠 `--dump-frame` / freeze / frameStats（三者都在 `d3d9::present` 的 needs 谓词里）。
- **`SdlWindow` 与 `GpuRaster` 是两层所有权**：`SdlWindow` 既是 `PresentSink` 又是 `GpuRaster`
  的**转发壳**（`gpuRaster()` 返回 `this`），真正的后端是 `Impl::gpu_raster`（`setGpuRasterForTest`
  才换成替身）。⇒ 任何"把光栅搬线程"的改造都必须同时改壳（漏转发 = 后端"实现了但收不到"，静默）。

---

## 2. 同步点

> 判据一句话：**guest 能不能在"下一步"读到/写坏这块像素**。能 ⇒ 必须同步。
> 引用 `src/host/gpu_raster.h` 与 `src/win32-obj/d3d9_gpu.cpp` 文件头的**屏障清单**（代码里唯一一份）。

### 2.1 必须在 guest 继续之前完成（阻塞点）

| 同步点（符号） | 位置 | 为什么必须同步 | 不同步会错成什么 |
|---|---|---|---|
| `d3d9::lockRect`（纹理） | `d3d9.cpp` | guest 拿到 `pBits` 立刻读写；若镜像里还有未读回的 draw，guest 读到的就是**旧像素** | 静默旧纹理 / 下一次采样用旧图（画面错，但账上正常） |
| `d3d9::lockBackBuffer` | `d3d9.cpp` | 同上；且 `Pitch/pBits` 直接交给 guest | 锁到旧帧；guest 写完后 `unlockBackBuffer` 只发版本号，不会补读回 |
| `d3d9::clear`（`D3DCLEAR_TARGET`, `Count==0`, `rasterTargetBase()==base`） | `d3d9.cpp` | 走 GPU 侧 `LOADOP_CLEAR`：**必须先 flush 队列再 arm**（有序屏障，`REQ-01M73XEB…` 修过一次） | CLEAR 落到"含更早 draw 的那个 pass 开头" ⇒ 清掉已画内容（真机上不会） |
| `d3d9::clear`（非镜像 / `Count!=0`） | `d3d9.cpp` | 走 CPU：先 flush（镜像≠base 时只 flush）+ 必要时 `rasterSyncToGuest`，再在 guest 里填色 | 填色被后到的读回覆盖；或读到旧镜像 |
| `d3d9::present`（needs 谓词为真） | `d3d9.cpp` | `--dump-frame` / freeze / frameStats / renderer 路径 sink 都要**本帧** guest 字节 | dump 出旧帧 / 截图错帧 / renderer 上传上一帧（`SdlWindow::needsGuestPixels()==true`） |
| `d3d9::present`（needs 为假） | 同上 | 只需 `rasterFlush`（队列落到 target）+ `materialized=false` | **不**要读回；若误当"已回读"⇒ dump/freeze 会拿旧字节（已被 `materialized` 闸门挡住） |
| `d3d9::getRenderTargetData` | `d3d9.cpp` | DX 语义本身就要求 CPU 读回（真机也读） | 拷到旧像素 |
| `d3d9::updateSurface` | `d3d9.cpp` | 同上（源是当前镜像目标时读回，否则只 flush） | 同上 |
| `d3d9::copySurfaceRect`（`D3DXLoadSurfaceFromSurface`） | `d3d9.cpp` | 源或目标是镜像时读回，否则只 flush | 同上 |
| `d3d9::setRenderTarget`（旧目标） | `d3d9_pipeline.cpp` | 换 target 前必须把旧目标的 draw 画进旧镜像并**回读旧 guest 像素** | 旧 RT 的像素永远留在 VRAM（下一次采样/拷贝拿旧 guest） |
| `d3d9::destroyDeviceState` / `resetDeviceState` | `d3d9.cpp` | `rasterDiscardTarget()`：队列/镜像指向即将释放或复用的 arena | 写坏复用块 / use-after-free |
| `GpuRaster::rasterSyncToGuest` 内部 | `d3d9_gpu.cpp` | 它自己先 `rasterFlush` 再 `downloadInto`（等 fence）⇒ **所有读点天然同步** | （它不同步 = 全域错帧） |
| `--dump-frame`（`cpu.shim.frame_dump`） | `d3d9.cpp` 组路径 + `present.cpp` 写盘 | 必须在 present 之内、回读之后写（`docs/03-emulator/present-readback.md` 的 B1 判据） | 写旧帧；已有 `dumpFailures` 计数兜底（⛔ 不静默） |
| freeze（`HeadlessPresenter::freezePresentedFrame`，由 `AotHost::run` 在 `control_ != nullptr` 时 `setFreezeFrame(true)`） | `present.cpp` / `aot_run.cpp` | 控制层 `screenshot` 需要"屏幕上那一帧"的副本；Present 之后 guest 后缓冲会被下一帧改写 | 截图错帧（已被 `frozen_valid_` / `materialized` 挡） |
| `--present-screenshot` / `setCaptureForTest`+`readbackPixel` | `present_sdl.cpp`（`shotWanted`/`saveShot`/`directReadback`） | 窗口像素只能从 renderer 或 target 回读；capture 缓冲是**那一帧**的 | 截图/capture 慢一帧或空白（`gpu_direct_present` 测试直接断言 `submitFrame`→`readbackPixel` 同步可见） |
| `frameStats`（`d3d9::frameStats` 直方图） | `d3d9.cpp`（`want_stats` 门） | 数**guest 后缓冲**像素 ⇒ 必须在回读之后；且它进 needs 谓词 | 数到旧帧（诊断数字错，不会静默：它同时进 needs 谓词） |
| 控制层 `pause` / `sample` / `screenshot`（`Control::serve`，`paused_at`=`"present"`/`"block"`） | `aot_host.cpp::presentGateThunk` / `aot_run.cpp` | 暂停时主线程停在闸门里，**不能**再有渲染线程偷跑：`ControlSnapshot`（`fillControlSnapshot` 读 `frameCount()`）与 `controlScreenshot`（`dumpLastFrame`）要与"停住那一刻"一致 | 快照/截图与状态不一致（`state_seq` 与帧号对不上） |
| 窗口 profile / `--frame-log` 的帧读数（`win_.notePresent(presentBreakdown(), …)`） | `aot_run.cpp::logPresentedFrames` | 读 `presentBreakdown()`（进程级单例）与 `presenter_.frameCount()`；在**块边界**读 | 帧桶读数错位（读数错，不改像素） |

**另有一条"必须在主线程、必须在持令牌那一刻做"的（不是 GPU 同步，是数据面约束）**：
`rasterQueue` 入队时把顶点 / 纹理像素**拷走**（`gpu_raster.h` 的 `rasterQueue` 契约；
`d3d9_gpu.cpp` 的 `draw.vertices.assign` 与 `ensureTexture` 里的 `staging_` 拷贝、内容哈希）。
⇒ 任何"渲染线程直接读 guest 像素"的设计都会与 guest 线程写后缓冲构成**无同步数据竞争**。

### 2.2 可以延迟到帧末 / 下一次 flush（纯 enqueue）

| 操作 | 符号 | 为什么可以延 | 什么时候真的落地 |
|---|---|---|---|
| 一条 draw 的入队 | `rasterQueue` / `rasterQueueEffect` | 顶点/纹理字节已拷走；状态逐条保留 | `rasterFlush`（Present / Clear / 换 target / 读点） |
| 深度/颜色 clear 的 arm | `rasterRequestDepthClear` / `rasterRequestColorClear` | 契约就是"下一次**真的录到 render pass**的 flush 的第一个 pass" | 同上（颜色还要求 `first_render_pass`，且 arm 绑 target 身份） |
| 纹理上传（含派生 mip 整链） | `ensureTexture` → `segments_[].uploads` | 与 draw 一起在 flush 的 copy pass 里传；切段只是**分段**不是提交 | `rasterFlush` |
| pipeline / sampler / VB 的懒建 | `pipelineFor` / `pipelineForEffect` / `samplerFor` / `ensureVertexBuffer` | 纯 GPU 对象创建，不影响像素；今天在入队时就建（可延到渲染线程） | 首次使用时 |
| renderer 路径的 texture 上传 | `SdlWindow::submitFrame` 的 `SDL_UpdateTexture` | 必须在 `SDL_RenderPresent` 之前，但**不必**在 guest 继续之前（如果 sink 是异步的话） | 该帧的 present |
| overlay 上传（直出） | `GpuDirectPresenter::directOverlay` | 只改 swapchain 的合成源；它自己一个 CB（今天立刻提交，可延到 `directPresent` 同一个 CB） | `directPresent` |
| 事件泵（`pumpHostEvents`） | 见上表 #7 | 不是"等 GPU"，但**必须在主线程**（SDL 事件队列 + `WindowManager` owner 线程闸门） | 消息读点 / present 尾部 |

### 2.3 屏障形状的"唯一一份"

【读出】所有同步点的代码形状都是同一段模板（`d3d9.cpp` 里 **7 处**同形：
`lockRect` / `lockBackBuffer` / `clear` / `present` / `updateSurface` / `copySurfaceRect` / `getRenderTargetData`）：

```cpp
if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
    if (gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() == base) {
        gpu->rasterSyncToGuest(base, gs->pitch, gs->width, gs->height, &err);  // flush + 读回
    } else if (!gpu->rasterFlush(&err)) { /* 只 flush，绝不把别的 target 读进来 */ }
}
```

⇒ **改造时只要有一个调用点被改成"不等"，就退化成静默旧帧**，而且既有测试大多仍绿
（`tests/present_readback.cpp` 只守 needs 谓词的接线，不守这 7 处）。

---

## 3. GPU 资源生命周期与线程归属

### 3.1 句柄表（全部在 `d3d9_gpu.cpp`，除窗口/栈上的 SDL_Renderer 相关）

| 资源 | 创建（符号 / 文件） | 释放（符号） | 使用方 | 所有者 | 今天在哪条线程 |
|---|---|---|---|---|---|
| `SDL_GPUDevice` | `SdlGpuRaster::init` → `SDL_CreateGPUDevice`（`d3d9_gpu.cpp`） | `SdlGpuRaster::shutdown` → `SDL_DestroyGPUDevice` | 下面全部 | `SdlWindow::Impl::gpu_raster`（`unique_ptr<GpuRaster>`，由 `createSdlGpuRaster` 造、`SdlWindow::shutdown` 里 `reset()`，**在 `SDL_Quit` 之前**） | 主线程（`SdlWindow::init`） |
| `SDL_Window` | `SdlWindow::init` → `SDL_CreateWindow`（`present_sdl.cpp`） | `SdlWindow::shutdown` → `SDL_DestroyWindow` | 事件泵 / 尺寸 / 直出 claim / 消息框 | `SdlWindow::Impl::window` | 主线程 |
| swapchain | `SdlGpuRaster::directAttachWindow` → `SDL_ClaimWindowForGPUDevice`（+`SDL_SetGPUSwapchainParameters`） | `directDetachWindow` → `SDL_ReleaseWindowFromGPUDevice`（`SdlWindow::shutdown` 最先调，**必须在 `SDL_DestroyWindow` 之前**） | `directPresent`/`directReadback`（`SDL_WaitAndAcquireGPUSwapchainTexture`） | **窗口**（claim 的所有权在 device 侧，但生命周期绑窗口） | 主线程（窗口线程）⇒ **SDL 合同要求就是它** |
| color target 纹理 | `rasterPrepare`（`SDL_CreateGPUTexture`，BGRA8） | `destroyColorTarget`（换 target）/ `destroyTargets`（`rasterDiscardTarget`/`shutdown`） | `rasterFlush` 的 render pass、`downloadInto`、`directPresent` 的 blit 源、`directReadback` | `SdlGpuRaster::target_` | 主线程 |
| depth 纹理（D32） | `rasterPrepare`（**按尺寸复用**：`depth_w_/depth_h_`） | `destroyTargets` | `rasterFlush` 的 depth target | `SdlGpuRaster::depth_` | 主线程 |
| 顶点缓冲 | `ensureVertexBuffer`（按字节增长） | `shutdown` | `rasterFlush` | `vertex_buffer_` | 主线程 |
| 纹理缓存 `textures_` | `ensureTexture`（`SDL_CreateGPUTexture`，带 mip 链） | `evictTextures`（LRU 上限）/ `shutdown` | flush 的 copy pass + draw 采样 | `SdlGpuRaster`（键 = `gpuTextureCacheKey`） | 主线程 |
| sampler 缓存 `samplers_` | `samplerFor`（`SDL_CreateGPUSampler`） | `shutdown` | draw | `SdlGpuRaster` | 主线程 |
| pipeline 缓存 `pipelines_` / `fx_pipelines_` | `pipelineFor` / `pipelineForEffect`（`buildPipeline`） | `destroyTargets`（⚠ 换 target **不**清，只有全毁才清）/ `shutdown` | `rasterFlush` | `SdlGpuRaster` | 主线程 |
| transfer buffer | 每次操作就地建：`rasterFlush`（tex/vtx）、`downloadInto`、`downloadTarget`、`downloadTextureLevel0`、`directOverlay`、`drawOverlayBlend` | 同函数内 `SDL_ReleaseGPUTransferBuffer`（叠层那个要到 submit 之后） | 对应 copy pass | 局部变量（**无跨帧所有权**） | 主线程 |
| fence | `downloadInto` / `downloadTarget` / `downloadTextureLevel0` 的 `SDL_SubmitGPUCommandBufferAndAcquireFence` | 同函数 `SDL_ReleaseGPUFence`（等完立刻放） | 阻塞等待 | 局部变量 | 主线程 |
| command buffer | 每操作 `SDL_AcquireGPUCommandBuffer`（`rasterFlush` / `download*` / `directPresent` / `directOverlay` / `drawOverlayBlend`） | `SDL_SubmitGPUCommandBuffer*`（SDL 管理，**不许**跨函数持有） | 录制 + 提交 | 局部变量 | 主线程 |
| overlay 纹理/管线/VB/sampler | `directOverlay` / `ensureOverlayGpu` | `releaseOverlayTexture`（只**退役**进 `retired_overlay_tex_`）/ `destroyTargets`（`releaseOverlayGpu`）/ `shutdown` | `directPresent` 的混合 blit | `SdlGpuRaster` | 主线程 |
| `SDL_Renderer` / streaming 纹理 / overlay 纹理 | `SdlWindow::init` / `submitFrame` / `presentOverlay` | `shutdown` / `releaseRetiredOverlayTextures` | renderer 路径 present | `SdlWindow::Impl` | 主线程（**SDL 合同**） |

### 3.2 `GpuRaster` 的 target 身份 / dirty / clear arm / 跨 target 语义

- **target 身份 = `(guest 像素基址, 尺寸, 格式)`**（`rasterPrepare` 的 `same_identity`：
  `color_base == nullptr || target_base_ == nullptr || target_base_ == color_base`）。
  只看尺寸/格式**判不出**"换成另一张同尺寸 surface"，所以必须带基址。
  换 target 的动作 = `rasterFlush` + （`dirty_ && target_base_` 时）`downloadInto(旧 base)` + `destroyColorTarget`。
- **`rasterDirty()` = `dirty_ || !queue_.empty() || hasPendingUploads()`**：即「镜像/纹理缓存 != guest」。
  ⚠ 它**不含**"待执行的 color clear"，而由 `rasterRequestColorClear` 自己 `dirty_ = true` 覆盖
  （`gpu_raster.h` 的注释里点名这是"最承重的一行"）。
  主线程读它 **12 处**（`d3d9.cpp` 9：`clear` 前屏障 / `clear` 改道判据 / `present` / `lockRect` /
  `lockBackBuffer` / `unlockBackBuffer`(仅告警) / `updateSurface` / `copySurfaceRect` / `getRenderTargetData`；
  `d3d9_pipeline.cpp` 2：`submitPrimitives` / `setRenderTarget`；`d3dx9_sprite.cpp` 1：`compositeBatch`；
  另有 `SdlWindow::rasterDirty` 转发壳）——**这是个跨线程读点**，见 §5。
- **深度 clear arm**：一次 arm ⇒ 下一次真的录到 render pass 的 flush 的**第一个** pass 用
  `LOADOP_CLEAR`，清值 = guest 给的 z（逐位）；不绑 target；多次 arm 合并。
- **颜色 clear arm**：绑 target 身份（换 target 丢弃）、后者覆盖前者、arm 即 `dirty_=true`、
  **队列空也必须真的提交一次**（"清-only"路径）。
- **队列跨 target 的语义**：队列里的 draw 永远是**当前** target 的（`rasterPrepare` 换 target 前已 flush+回读）；
  `rasterFlush` 内部按 `segments_` 分段 `[copy][render]…`，但**只提交一次**；
  ⛔ 不跨 target 共用一个 render pass。

---

## 4. 主线程运行回路

### 4.1 装配顺序（`src/entry/run_app.cpp`，全在主线程）

1. 解析 CLI → `lift::SdlWindowOptions`（`hidden` / `screenshot_*` / `scale` / `ui_input` / `raster_gpu=true`）
2. `SdlWindow::init`：`SDL_Init(VIDEO)` → `createSdlGpuRaster`（→ `SDL_CreateGPUDevice`）→
   `SDL_CreateWindow` → `directAttachWindow`（claim）或 `SDL_CreateRenderer`
3. `host.cpu().shim.frame_dump = frame_dump` / `max_frames`
4. `host.presenter().setSink(std::move(display))`（headless 不设）→ `attachWindowManager` →
   插件 render 的 adopt（`adoptOverlayScript`）→ 叠层打开时接 `setUiFrameSource` / `setUiHostOps` →
   `windows->setHostEventPump([sdl_display]{ pumpHostEvents(wait_ms); })`
5. `host.run(...)`（`src/aot/aot_run.cpp`）

### 4.2 `AotHost::run` 的回路（`aot_run.cpp`）

```
audio_.begin()（可能开 feeder 线程 + mix 线程）
presenter_.setPresentGate(&AotHost::presentGateThunk, this)   ← 产品档**无条件**装
if (control_) presenter_.setFreezeFrame(true)                 ← 只有控制层才冻帧
for (;;) {
    [块边界] cpu_.eip = ea
             if (kDevControl) devBoundaryBeforePump(ea)   ← 控制层 serve（paused_at="block"）
             合成 EA 泵（cont / SEH）
             if (kDevControl) devBoundaryAfterPump(ea)    ← --until / --max-insns
             桩 EA ? lift_shim_id(...) : lookup(ea)(&cpu_, mem, ea)
                 ↑ guest 执行的**唯一**入口；Present / Flip / Clear / LockRect 全在 shim 里
             if (!cpu_.running) classifyShimStop(); break;  ← --max-frames / 停因在这里归类
             if (kInstrument && frame_readout_wanted_) logPresentedFrames();  ← 帧边界读数
}
收口：printRunSummary / audio_.end() / presenter_.setPresentGate(nullptr,nullptr)
```

- **guest 与宿主 present 的交替点**：`lift_shim_id` → `ShimRegistry::invoke`（**持令牌**）→
  `win32-shim/d3d9.cpp` → `d3d9::present` → … → `sink->submitFrame`。
  也就是说 present 是**在 guest 的一次 shim 调用里面**发生的，不是主循环自己调用的。
- **帧边界** = `presenter_.frameCount()` 变化（在块边界读）。窗口 profile 的三个主桶
  （boundary / lift / shim）与 **present 子桶（⊂ shim，直接来自 `presentBreakdown()`）**
  都在这个点结算（`AotWindowProf::notePresent`）。
- **`--max-frames` 的权威**在两条 present shim 里（`d3d9::present` 与 `ddraw::flip`），
  ⛔ 不在主循环（`aot_run.cpp` 的注释点名）。
- **停因观察点**只有 Present 闸门（`presentGateThunk` → `observePresentStop`）：
  外部停 / `--time-limit` / 音频 feeder 失败 / winmm 失败；控制层 `quit`/idle/orphan 也在这里
  （优先级最高）。块边界**不再**做这些判定。
- **块边界宿主事件泵已删**：事件只在 (a) guest 的 `GetMessage/Peek/Wait` 读点，(b) present 尾部。

### 4.3 今天已有的第二条 / 第三条线程（重要先例）

| 线程 | 起于 | 跑什么 | 与渲染的关系 |
|---|---|---|---|
| audio feeder | `AudioEngine::begin`（`src/host/audio.cpp`） | **guest 指令**（自己的 `audio_cpu_` 副本 + `aot_feeder.cpp` 的路由），fill 里每次 shim 取令牌 | **完全不碰** d3d9 / present / SDL（`present.h` 的单线程契约 + `host_thread_gate.h` 的 LoudStop） |
| winmm timer service | `WinmmTimerService::start`（`win32-obj/winmm_timers.cpp`） | 第二 guest 上下文（定时器回调） | 同上；碰宿主 UI 会被 `hostThreadGate` 响亮停 |
| 控制层 WS 服务 | `control_ws.cpp` | 收发 JSON 命令 | 只通过 `Control::serve` 在**主线程**的闸门里改状态 |

⇒ 渲染线程会是**第四条**线程，而 `guest_token.h` 的不变式是
「**任一时刻最多一个宿主线程持有令牌；guest 可见的共享容器只在令牌里被访问**」。
`SurfaceArena` 明确在"guest 可见共享容器"名单里（`guest_token.h` 文件头）。

---

## 5. 候选切法

> ⚠ **本节除 §5.3 的 SDL 合同外全部是【推断】**：它们是"可选的设计切面"，不是"代码里已经这样"。
> 每条都按同一套字段写：主线程还要保留什么 / 跨线程消息与队列元素 / 哪些同步点变阻塞点 /
> 改动面（文件集）/ 最大风险。

> 先排除两种**已经被 SDL 合同否掉**的：
> - **(a) present-only 拆分**（只把 `submitFrame`/`SDL_RenderPresent` 搬走）：`SDL_RenderPresent` 与
>   `SDL_AcquireGPUSwapchainTexture` 都要求"窗口创建线程 / main thread"，见 §6.3。需求单已裁决不可行。
> - **(c) SdlWindow + device + present 整条搬**：`SDL_Init(VIDEO)`、`SDL_CreateWindow`、
>   `SDL_RenderPresent`、`SDL_UpdateTexture`、`SDL_RenderReadPixels` 全是 main-thread-only；
>   而且 `--present headless` 也建窗口 ⇒ 等于把整个 SDL 生命周期搬走，**不可行**。

### 5.1 候选 A（推荐先做）：只搬 GPU 命令编码 / 提交 / fence 等待

**切面**：`SdlGpuRaster` 拆成"前端（主线程）/ 工作线程（渲染线程）"，
把 **`rasterFlush` 的录制+`SDL_SubmitGPUCommandBuffer`**、**`downloadInto`/`downloadTarget`
的提交与 `SDL_WaitForGPUFences`**、**`pipelineFor`/`samplerFor`/`ensureVertexBuffer`/`ensureTexture`
的 GPU 对象创建**搬过去；窗口 / swapchain / `directPresent` / `directReadback` / 叠层 / 事件泵
全部留主线程。

- **主线程还要保留**：
  1. 所有 **guest 内存访问**：`rasterSyncFromGuest`（memcpy→staging）、`rasterSyncToGuest` 的**最后一段
     memcpy 回 guest**、`directUploadGuest`、`dump`/`freeze`/`frameStats` / `--present-screenshot` 的
     CPU 侧、`copySurfaceRect` / `getRenderTargetData` 的 memcpy；
  2. **入队快照**：`rasterQueue`（顶点拷贝 + 纹理像素拷进 staging + 内容哈希 + 切段判定；
     这些今天就在 `rasterQueue`/`ensureTexture` 里，读到 guest 指针）；
  3. **所有 guest 可见同步点的"等"**（§2.1）——它们变成"发 job + wait"的阻塞点；
  4. 窗口/swapchain/`SDL_RenderPresent`/`SDL_RenderReadPixels`/叠层 QJS+字体/事件泵/`WindowManager`。
- **跨线程消息 / 队列元素**（建议一个 `RasterJob` + 一个 `FrameFence`）：
  - job 内容：本帧的 `QueuedDraw` 列表（已是 CPU 拷贝）、`segments_` 的切段信息、
    `target` 请求（`(格式, w, h, color_base)`）、clear arm（深度 z / 颜色 BGRA8 + arm 时的 target 身份）、
    待上传块的 staging 偏移（字节已在主线程拷好）；
  - 回传：`error text`（字符串必须拷）、`stats`（`GpuRasterStats` 差值）、
    完成信号（`SDL_GPUFence*` 只能在**取 CB 的线程**等 ⇒ 主线程要么把 fence 句柄转交、
    要么让工作线程等完再发信号——见 §6.2）；
  - `rasterDirty()` / `rasterTargetBase()` / `rasterQueuedDraws()` 变成**跨线程读快照**
    （今天主线程读 `rasterDirty()` 12 次；必须原子/加锁，且语义要能解释"队列在工作线程里"）。
- **哪些 guest 可见同步点会变成阻塞点**：§2.1 的**全部 18 行**。
  最疼的是 Present（needs 为真时）与 7 个读点——它们今天就要等 GPU，改造后是"发 job + 等"，
  **墙钟不一定变短**，只有"等的时候别人能跑"才赚。
- **改动面（文件集）**：`src/host/gpu_raster.h`（新接口：提交 job / 等帧 / 快照读）、
  `src/win32-obj/d3d9_gpu.cpp`（拆类 + 线程 + 锁）、`src/win32-obj/present_sdl.{h,cpp}`（转发壳要转发新接口；
  `rasterDirty` 语义变化要在这里显式写）、`src/win32-obj/d3d9.cpp`（7 处屏障模板 + 9 处直接 `rasterFlush`）、
  `src/win32-obj/d3d9_pipeline.cpp`（`setRenderTarget` 屏障 + `submitPrimitives` 的 prepare/sync）、
  `src/win32-obj/d3dx9_sprite.cpp`（同形）、可能 `src/host/present.cpp`（present 内的时间戳/盖章顺序）。
- **最大风险**：**静默旧帧**。屏障模板有 7 处同形复制，漏一处不会红（`present_readback.cpp` 只守接线）。
  第二风险：`rasterDirty()` 的"队列非空"一项跨线程后变成**瞬时值**，任何 `if (!rasterDirty()) 上传 guest`
  的路径都可能读到"刚提交还没完成"的中间态 ⇒ 与 Phase B 的 `dirty_` 那行同一类错误。

### 5.2 候选 B：搬整条 GPU 光栅（含读回与 target 环形缓冲，1 帧延迟只给"不需要 guest 像素"的帧）

**切面**：在候选 A 之上，允许渲染线程**领先主线程**：target 双/三缓冲 + 每帧一个 fence；
主线程入队即返回，只在**读点 / Present** 时等对应帧。

- 主线程保留：同上，但 **`rasterSyncToGuest` 的 memcpy 回 guest** 仍必须在主线程（令牌）；
  读点变成"等 N 帧前的 fence + 拷回"。
- 跨线程元素：**帧号 → target 槽 → fence** 的环；每个 job 带帧号；`directPresent`（主线程）
  必须是"等该帧提交完成 + 用该帧的 target 槽 blit"——**这会引入 1 帧呈现延迟**，
  或者 present 时强制等当前帧（回到候选 A 的阻塞面）。
- 会变成阻塞点的：所有读点（等 N 帧前的 fence 反而更久）、Present（若改成"等当前帧"）。
- **改动面**：候选 A 全部 + `d3d9_gpu.cpp` 的 target 生命周期（`rasterPrepare` 改成"槽位"）、
  `directPresent`/`directReadback` 的槽位选择、`clear`/`setRenderTarget` 的屏障语义。
- **最大风险**：**guest 可见语义变了**。
  - 后缓冲在两次读点之间可能被 GPU 覆盖多次（多帧画进同一 guest 表面）；
  - 窗口呈现的帧与 `frameCount()` / `--max-frames` 的对应关系会错位；
  - `--dump-frame` / freeze 的"帧归属"判据（`materialized` + `present()` 里 freeze 在 sink 之前）
    全部要重新定义。⛔ 这与需求单"帧内容 / stop 点 / arena 三元组 / table misses 不得变"直接冲突，
    除非把"延迟"限制在**没有消费者的帧**上（那就是今天 `materialized=false` 那条路，收益已被 Phase A 吃掉）。

### 5.3 候选 C：失败的前置（登记为什么不做）

| 想搬的 | 撞的合同（SDL 3.4.18 头原文） |
|---|---|
| `SDL_RenderPresent` | "This function should only be called on the main thread."（`SDL_render.h:2604`） |
| `SDL_UpdateTexture` / `SDL_RenderReadPixels` | 同上（`SDL_render.h:1318` / `2568`） |
| `SDL_CreateRenderer` | 同上（`SDL_render.h:262`） |
| `SDL_CreateWindow` | "should only be called on the main thread."（`SDL_video.h:1175`） |
| `SDL_Init(VIDEO)` | "should only be called on the main thread."（`SDL_init.h:227` 区） |
| `SDL_ClaimWindowForGPUDevice` | "You should only call this function from the thread that created the window."（`SDL_gpu.h:4127-4129`） |
| `SDL_AcquireGPUSwapchainTexture` | "You MUST NOT call this function from any thread other than the one that created the window."（`SDL_gpu.h:4262-4263`；`SDL_WaitAndAcquireGPUSwapchainTexture` 同文在 `4334`） |
| command buffer | "may only be used on the thread it was acquired on. … should be submitted on the thread it was acquired on."（`SDL_gpu.h:3155-3157`）+ "This must be called from the thread the command buffer was acquired on."（`4372`/`4398`） |
| GPU 纹理/缓冲对象 | "not thread safe, you must make sure the buffer is not simultaneously used by any other thread."（`SDL_gpu.h:2949-2951` / `2972-2974`） |

⇒ 剩下的"可搬"只有：**device 上的对象创建/使用（按对象互斥）**、**取 CB→录制→提交（同线程）**、
**fence 等待**。这正是候选 A 的范围。
（C 的"主线程还要保留什么 / 跨线程消息 / 阻塞点 / 改动面 / 最大风险"五项 = **不适用**：
它在第一步就撞合同，没有可实施的切面。）

### 5.4 取舍矩阵

| | A（编码/提交/等待） | B（+ 环形 target，1 帧流水） | C（整条 present） |
|---|---|---|---|
| 撞 SDL 合同 | 不撞 | 不撞（但 present 仍主线程） | **撞死** |
| 主线程收益 | 编码 CPU 时间 + `SDL_WaitForGPUFences` 让出 | 额外：GPU 与 guest 并行 1 帧 | — |
| guest 可见语义 | 不变（所有读点仍等） | **可能变**（帧归属/延迟） | 不变 |
| 阻塞点 | §2.1 全部 | 同 + Present 变"等帧" | — |
| 改动面 | 7–8 个文件（§5.1 末） | 8+ 个文件 + target 生命周期 | 全仓 |
| 最大风险 | 漏同步 = 静默旧帧 | 语义漂移（违反"帧内容不得变"） | 不可行 |

---

## 6. 测量模式：像素从哪来、若渲染在另一线程该在哪加"强制同步/回读"

### 6.1 今天的取像素路径（**逐条给符号**）

| 模式 | 取像素处 | 取的是哪份像素 | 是否已进 needs 谓词 |
|---|---|---|---|
| `--dump-frame <path>` | `d3d9::present` 组路径 → `HeadlessPresenter::present` 的 `arena.dumpBmp(surface, dump_path)` | **guest 后缓冲**（`SurfaceArena`） | ✅ `!dump_path.empty()` |
| freeze（控制层 `screenshot`） | `HeadlessPresenter::present` → `freezePresentedFrame`（拷进 `frozen_pixels_`）；之后 `dumpLastFrame` 写副本 | **guest 后缓冲**的当场副本 | ✅ `presenter().wantsGuestPixels()` |
| 控制层 `screenshot` 命令 | `AotHost::controlScreenshot` → `presenter_.dumpLastFrame(...)` | 冻结副本（没有则**退回写现场**） | 同上 |
| `--present-screenshot`（renderer 路径） | `SdlWindow::submitFrame` → `shotWanted()` → `SDL_RenderReadPixels` → `saveShot` | **窗口像素**（含 letterbox / overlay） | ❌（不读 guest，注释点名） |
| `--present-screenshot`（直出路径） | `SdlWindow::Impl::submitDirect` → `shotWanted()` → `direct->directReadback` → `saveShot` | 由 **target** 按同一 letterbox + 叠层 CPU 合成重建的窗口像素 | ❌ |
| `setCaptureForTest(true)` + `readbackPixel(x,y)` | `saveShot` 的 `capture_argb`（上一次 present 的窗口像素） | 窗口像素 | ❌ |
| `--log-level debug` 的 `frameStats` | `d3d9::present` 的 `want_stats` 分支 → `d3d9::frameStats(...)`（直方图） | guest 后缓冲 | ✅ |
| `LIFT_GPU_SUBMITS` / `gpuRasterStats()` | `d3d9::present` 尾部读 `gpuRasterStats()` 差值 | 计数（不含像素） | — |
| 窗口 profile / `--frame-log` | `AotWindowProf::notePresent(presentBreakdown(), …)`（`aot_run.cpp` 块边界） | 时间戳 | — |
| 控制层快照（`sample`） | `AotHost::fillControlSnapshot`（`insns` / `frame` / `present_state_` / `guest_ms`）+ `present` 闸门里 `Control::serve`（`paused_at` 原样填 `"present"`） | 无像素 | — |
| `LIFT_GPU_FF_TEX` / `LIFT_GPU_DEPTH_TRACE` | `downloadTextureLevel0`（整级下载 + fence）、`[gpu-pass]`/`[gpu-depth]`/`[gpu-color]` 行 | GPU 纹理 level 0 | 诊断专用（不计入 `g_stats`） |

### 6.2 若渲染在另一线程，"强制同步/回读"要加在哪里（符号级）

> ⚠ 本节是【推断】的建议落点（给符号），不是"现状已经这么做了"。
> 判据：**每条测量路径都要有一个"把渲染线程追平到这一帧"的入口**，而不是"再去读共享内存"。

1. **队列屏障 / 追平入口**：在 `GpuRaster` 上新增（或把现有语义显式化）
   `rasterFlushAndWait()`（= 提交本帧命令 + 等 fence），并让 `rasterSyncToGuest` 内部调它。
   今天的 `rasterSyncToGuest`（→ `downloadInto` 的 `SDL_WaitForGPUFences`）本来就是"同步"，
   **只要它仍是主线程的入口**，测量模式几乎不用改；要加的是"**没有下载、只想追平**"的那一档
   （今天的 `rasterFlush` 是**只提交不等待**）。
2. **present 的帧归属**：`HeadlessPresenter::present` 的 `guest_pixels_materialized` 参数
   （以及 `d3d9::present` 里的 needs 谓词）保持不变——**它是"帧归属"的判据**。
   跨线程后要保证 `materialized=true` 只可能由"本帧的 fence 已经等完"那一条路产生。
3. **窗口像素**：两条路径的**顺序不同**，截图/回读必须跟着各自那一条：
   · renderer 路径 = 画 → 叠层 → `SDL_RenderReadPixels` → `SDL_RenderPresent`
     （读的是 renderer 的后缓冲 ⇒ 必须在主线程、必须在 present 之前）；
   · 直出路径 = 叠层 → `directPresent`（blit+submit）→ `directSetTargetCurrent(false)` →
     `directReadback`（swapchain 只写 ⇒ 像素由 target 按同一 letterbox/叠层 CPU 合成重建）。
   ⇒ `GpuDirectPresenter::directReadback` 必须在本帧提交**之后**读；把读回搬到别的线程时，
   要保证"提交已发生且顺序在它之前"。
4. **captureForTest**：`SdlWindow::setCaptureForTest` + `readbackPixel` 之间**没有**"再 present 一次"的接口
   ⇒ 若 present 变异步，必须给它加一个显式同步点（例如 `SdlWindow::presentAndWait()` 或在
   `readbackPixel` 前调 `sink->submitFrame` 的同步变体）。`tests/gpu_direct_present.cpp` 的
   `submit(...)` 后立刻 `readbackPixel` 就是这条契约的现状证据。
5. **控制层**：`Control::serve` 的 pause 必须让渲染线程**也停**（quiesce），并且
   `fillControlSnapshot` 读的 `frameCount()` / `present_state_` 必须是"主线程看到的那一帧"。
   今天的 `controlScreenshot` 走冻结副本（不新增 GPU 读回）⇒ 只要 freeze 仍发生在 present 之内，
   截图路径不需要额外同步。
6. **读数（不改像素）**：`presentBreakdown()` 是进程级单例（`present.cpp`），
   被 `window_profile` / `aot_host` 读；若计时在渲染线程写，必须是**原子发布**（否则读到半个结构）。
7. **`--dump-frame` 的既有闸门**：`HeadlessPresenter::present` 已经用
   `guest_pixels_materialized` 拒绝写旧帧（`noteDumpFailure`）——**保留它**，它是跨线程后唯一的"静默旧帧"保险丝。

### 6.3 SDL 合同原文（本机 SDL 3.4.18 头，`out/vcpkg_installed`，gitignored）

```
SDL_gpu.h:3155-3157  The command buffer may only be used on the thread it was acquired on.
                     The command buffer should be submitted on the thread it was acquired on.
SDL_gpu.h:4127-4129  This must be called before SDL_AcquireGPUSwapchainTexture ... You should only
                     call this function from the thread that created the window.
SDL_gpu.h:4262-4263  You MUST NOT call this function from any thread other than the one that
                     created the window.   (SDL_AcquireGPUSwapchainTexture; WaitAndAcquire 同文 @4334)
SDL_gpu.h:4372       This must be called from the thread the command buffer was acquired on.
SDL_gpu.h:2949-2951  \threadsafety This function is not thread safe, you must make sure the
                     buffer is not simultaneously used by any other thread.  (纹理版 @2972-2974)
SDL_render.h:2604    \threadsafety This function should only be called on the main thread. (SDL_RenderPresent)
SDL_render.h:1318    \threadsafety This function should only be called on the main thread. (SDL_UpdateTexture)
SDL_render.h:2568    \threadsafety This function should only be called on the main thread. (SDL_RenderReadPixels)
SDL_video.h:1175     \threadsafety This function should only be called on the main thread. (SDL_CreateWindow)
SDL_init.h:227       \threadsafety This function should only be called on the main thread. (SDL_Init)
```

⚠ 这些是**本机 vcpkg 头**的版本口径（`out/` 是 gitignored 生成物）。换 SDL 版本要重核（进 `## 待核`）。

---

## 待核

> 没有证据、只能跑一次或做实验才能确认的东西（⛔ 本轮为确认它们**没有**跑任何东西）。

⛔ 本轮**没有**跑游戏 / 二进制 / 测试，以下全部未实测：

1. **收益是否 ≥5%**：需求单给的估计（第二尖峰 27 → 17–19 ms、8 s 窗口 5–15%）没有本轮实测支撑。
   候选 A 只搬编码/等待，能否吃到这个量级，取决于 `Present` 11.05 ms/帧里
   "等 fence / 等 swapchain" 与 "录制 + 提交" 的占比——两者今天**没有分开计时**
   （`PresentBreakdown` 只有 readback/freeze/sink/stats 四格）。
2. **`--present headless` 档到底走哪条 sink 路径**：代码读出"`present_mode != "headless"` 那个分支
   才 `setSink` / `attachWindowManager` / `setHostEventPump` / 插件 adopt"⇒ headless 档
   **既不 attach `WindowManager` 也不装事件泵**（`host_event_pump_` 为空，`pumpHostEventsPeek` 直接 false）。
   这一条只是**代码读出**，我没有跑一次确认它是否真的成立（它决定"渲染线程与事件泵 / 叠层"的设计前提：
   headless 档没有窗口事件、也没有叠层）。
3. **`HeadlessPresenter::pumpHostEvents()` 是否真是死代码**：`src/` 内零调用（`rg` 已查），
   但可能有我没扫到的入口（插件 / 测试夹具之外）。要跑一次 `--present window` 看事件泵是否只走两条活路。
4. **SDL_GPU 的 device 级线程安全边界**：头文件只说"对象不能同时被两个线程用"，
   **没有**说 `SDL_CreateGPUTexture` / `SDL_AcquireGPUCommandBuffer` 能否与另一个线程的提交并发。
   ⇒ 候选 A 需要一次**最小实验**（两个线程各自 acquire/record/submit 各自的 CB，对象互斥）才能落定；
   失败的症状可能只是驱动层不稳定（D3D12 后端）。
5. **提交顺序**：SDL 文档只说"后一次提交的命令一定在前一次之后开始执行"，
   但**两个线程各自提交**时的相对顺序是否等于提交调用顺序、以及 swapchain 的 acquire 与
   渲染提交的相对顺序要求——没有源码级把握。需实验 + 读 SDL 源码（`SDL_gpu_d3d12.c` 的
   `D3D12_INTERNAL_Submit` / fence 队列）。
6. **`rasterDirty()` 的跨线程语义**：今天它是"镜像/缓存 != guest"的同步查询。若队列在工作线程，
   "队列非空"这一项会变成瞬时值；**哪些调用点会因此退化**（12 处读点里哪几处要求严格）需要逐点判决，
   本轮只做了形状普查、没有做"哪一处可以弱化"的证据。
7. **`--dump-frame` / freeze / frameStats 在跨线程后的帧归属**：今天是
   "`d3d9::present` 里回读 → `materialized` 标记 → `present()` 里写/冻"。
   若读回改由工作线程完成后回传，`materialized` 的**产生时刻**会从"主线程回读完成"变成
   "工作线程 fence 完成"，中间隔一层消息——需要一次对照实验（同一条命令两臂的 BMP 逐字节比）
   才能证明帧归属没漂。
8. **窗口/事件泵能否留在主线程而 present 在别处**：`--present window` 下 `submitFrame` 末尾的
   `pumpHostEvents()` 与 `SDL_RenderPresent` 同在一条函数里 ⇒ 只要 present 留主线程就没事；
   但候选 B 若让 present 异步，事件泵的**频率**会变（现在每帧一次），
   对 `PeekMessageA` 的限频（`kHostPumpIntervalNs`）与"关窗响应上界"的影响**未测**。
9. **`out-user/` 里的用户二进制**：本轮按要求**没有**碰用户正在体验的树，也没有读它的构建配置
   ⇒ "候选 A 的改动在用户档位上是否同样成立"没有证据。
