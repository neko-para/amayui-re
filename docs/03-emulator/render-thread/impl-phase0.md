> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**已实现（commit `bbbe4d18`）**：Phase 0 `LIFT_RENDER_PROF` 读数工具；缺省零输出、不改语义。
# Phase 0 实现报告 · render-thread b 只读诊断切片

- 工作树：`E:\Projects\amayui-re-dev`（HEAD `00997fff`，clean → 本次只留 4 个文件的改动，未 commit）
- 构建树：`apps\emulator-lift\out`（windows-x64 / RelWithDebInfo / `LIFT_INSTRUMENT=ON`）
- 基线二进制（未改）：`.tmp\aot-efficiency\bin\baseline-00997fff\`
- 判据口径：Phase 0 只加**一次性读数**，不加线程、不改语义、不加 CLI flag。`LIFT_RENDER_PROF` 缺省不设时
  stdout / 像素 / stop 点逐位不变（下面有实测对照）。

## 1. 改了什么（文件 / 符号）

| 文件 | 符号 | 改动 |
|---|---|---|
| `src/host/gpu_raster.h` | `struct GpuRasterTimings` + `GpuRasterTimings& gpuRasterTimings()` | 紧跟在 `GpuRasterStats` / `gpuRasterStats()` 后面；11 个 `uint64_t` 字段，注释逐格写口径。⛔ 未加入任何 CTest 期望值。 |
| `src/win32-obj/d3d9_gpu.cpp` | `GpuRasterTimings g_timings;` / `gpuRasterTimings()` / `profNowNs()` / `struct GpuProfSpan` / `SdlGpuRaster::renderProfEnabled()` / `QueuedDraw::enqueue_ns` / `rasterQueue` / `rasterQueueEffect` / `rasterFlush` / `directPresent` / `downloadInto` | 见 §2 的逐点落位；`#include <chrono>` 是唯一新 include。 |
| `src/win32-obj/present_sdl.cpp` | `(anonymous)::renderProfEnabled()` / `struct RenderProfSpan` / `SdlWindow::submitFrame` | renderer 回退路径的 `SDL_UpdateTexture` 与 `SDL_RenderPresent` 两段 → `renderer_present_ns`；直出路径在此之前 return，不重复计。 |
| `src/aot/aot_host.cpp` | `AotHost::printRunSummary` | `--profile` 块之后、`printSlowFrames` 之前，env 门控打**一行** `[gpu-timing]`；新增 `#include <cstdlib>` / `#include "host/gpu_raster.h"`。 |

diff 面：`4 files changed, 280 insertions(+), 23 deletions(-)`（`git diff --stat`）。没有改 tests / docs / data / CMake / CLI / `--help`。

## 2. 每个计时点的实际位置（函数 + 包住哪几句）

### 2.1 `SdlGpuRaster::rasterFlush`

- `flushes`：函数**入口**（`if (prof) ++g_timings.flushes;`），在空队列早退之前 ⇒ 口径 = "rasterFlush 调用
  次数（含空队列早退）"。本 run = 40（20 帧 × 每帧 2 次 flush）。
- `prep_ns`（两段，累加）：
  1. 纹理段：`if (texture_bytes > 0)` 里，`GpuProfSpan prep_span` 包住
     `std::size_t cursor = 0; for_each_upload([&](PendingUpload& u){ ... std::memcpy(mapped + cursor,
     staging_.data() + u.staging_offset, u.size); ... });` —— 只包 staging→transfer buffer 的 memcpy，
     **不含** create / map / unmap。
  2. 顶点段：`const std::uint64_t prof_vertex_prep_start_ns = prof ? profNowNs() : 0;` 在
     `for (const QueuedDraw& d : queue_)` **之前**取时，循环跑完（`SDL_UnmapGPUTransferBuffer(vtx_tb)`
     之前）`if (prof) g_timings.prep_ns += profNowNs() - prof_vertex_prep_start_ns;`。循环体本身 =
     视口换算 + `d3d9ScreenToNdcX/Y` + 逐顶点写 `Vertex` / `FxVertex` 到 mapped transfer buffer
     （等价于"第二次 memcpy"）。
- `tail_prep_ns`：**估计**，不是逐 draw 计时。在顶点段之前单独预扫 `queue_`（不计入 prep）：累计
  `prof_total_verts`，以及 `d.enqueue_ns != 0 && prof_drain_start_ns - d.enqueue_ns < 1'000'000ull`
  （drain 前 1 ms 内才入队）的 `prof_tail_verts`。本 flush 结束后：
  `tail_prep_ns += (prep_delta_ns * prof_tail_verts) / prof_total_verts`（顶点数加权）。
  `prof_drain_start_ns` = `rasterFlush` 入口时刻；`enqueue_ns` = `rasterQueue` / `rasterQueueEffect`
  里 prof 开时才写的入队时刻。
- `record_ns`：`GpuProfSpan prof_record_span(prof, &g_timings.record_ns);` 声明在
  `SDL_GPUCommandBuffer* cmd = nullptr;` 之前，`stop()` 在 `SDL_SubmitGPUCommandBuffer(cmd)` 的块
  **之后**。⇒ 包住 ① `SDL_AcquireGPUCommandBuffer`（含 `GuestToken::YieldGuard`）② 段循环里的
  `SDL_BeginGPUCopyPass` / `SDL_UploadToGPUTexture` / `SDL_UploadToGPUBuffer` /
  `SDL_BeginGPURenderPass` / 逐 draw bind+draw / `SDL_EndGPURenderPass` ③ `SDL_SubmitGPUCommandBuffer`。
  ⛔ 不含 release_tbs / 账本回报 / FF 探针 / 清队列。
- `tb_wait_ns`：`rasterFlush` 里 6 处单句 `GpuProfSpan`，各包一句：
  `SDL_CreateGPUTransferBuffer`（tex / vtx）、`SDL_MapGPUTransferBuffer`（tex / vtx）、
  `SDL_UnmapGPUTransferBuffer`（tex / vtx）。

### 2.2 `SdlGpuRaster::directPresent`

- `frames`：函数入口 `if (prof) ++g_timings.frames;`（含 `rasterFlush` 失败 / `!directActive()` /
  target 未准备等所有失败出口）。本 run 是 headless ⇒ `frames=0`（正常读数，不是"没量到"）。
- `swap_wait_ns`：`GpuProfSpan swap_span` 包住
  `swap_ok = SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window_, &swap, &sw, &sh);` 单句（在
  `GuestToken::YieldGuard` 块内）。
- `present_submit_ns`：**三个出口都计**，各包一句 `SDL_SubmitGPUCommandBuffer(cmd)`：
  1. `SDL_WaitAndAcquireGPUSwapchainTexture` 失败出口的兜底提交（不带 swapchain）；
  2. `swap == nullptr || sw == 0 || sh == 0` 零尺寸出口的提交（不带 swapchain）；
  3. 成功出口 —— **带 swapchain 的那一次**，就是真实的 Present（D3D12 后端在它里面调
     `IDXGISwapChain_Present`）。
  ⛔ 不含 `SDL_AcquireGPUCommandBuffer` / blit / overlay 绘制。

### 2.3 `SdlGpuRaster::downloadInto`

- `readback_wait_ns`：`GpuProfSpan wait_span` 包住 `SDL_WaitForGPUFences(device_, true, &fence, 1);` 单句
  （在 `GuestToken::YieldGuard` 块内）。
- `readback_copy_ns`：fence 之后、map 之后，`GpuProfSpan copy_span` 包住
  `for (int y = 0; y < height; ++y) { std::memcpy(...); if (!alpha_) ...归一化... }`。
  即"fence 之后的逐行 memcpy + alpha 归一化"；map / unmap 不在这一格（它们进 `tb_wait_ns`），两格不重叠。
- `tb_wait_ns`：下载 TB 的 `SDL_CreateGPUTransferBuffer` / `SDL_MapGPUTransferBuffer` /
  `SDL_UnmapGPUTransferBuffer` 三处单句。

### 2.4 `SdlWindow::submitFrame`（renderer 回退）

- `renderer_present_ns`：直出分支
  `if (impl_->direct_present && impl_->direct != nullptr) return impl_->submitDirect(...)` **之后**才取门；
  两处 `RenderProfSpan`：
  ① `SDL_UpdateTexture(impl_->texture, nullptr, pixels, surface.pitch)` 单句；
  ② `SDL_RenderPresent(impl_->renderer)` 单句（`YieldGuard` 内）。两段累加到同一格。
  ⛔ 直出路径不经过这里 ⇒ 不重复计。

### 2.5 `AotHost::printRunSummary`

- `printProfile(out)` 之后、`printSlowFrames(out)` 之前：若 `LIFT_RENDER_PROF` 存在且非空，读一次
  `gpuRasterTimings()` 并 `fprintf(out, "[gpu-timing] prep=...us ... flushes=... frames=...\n")`。
  只写 stdout，一次 run 一次（`printRunSummary` 每次 run 只调一次）。

## 3. 没包到的地方（如实）

- `ensureVertexBuffer` 建的是 **`SDL_GPUBuffer`（顶点缓冲）**，不是 transfer buffer；`reserveStaging`
  是纯 CPU 的 `std::vector` 扩容（staging arena）⇒ 这两处**没有** TB create/map/unmap 可包。TB 的
  create/map/unmap 实际只出现在 `rasterFlush`（tex_tb / vtx_tb 共 6 句）与 `downloadInto`（3 句），
  均已包进 `tb_wait_ns`。
- `downloadInto` 的 `SDL_AcquireGPUCommandBuffer`、copy pass 录制、
  `SDL_SubmitGPUCommandBufferAndAcquireFence` 不在本组字段里 ⇒ `readback_wait_ns + readback_copy_ns`
  **小于**读回总成本（按需求只点名这两格）。
- `directPresent` 的 `SDL_AcquireGPUCommandBuffer` / `SDL_BlitGPUTexture` / overlay 绘制不在
  `swap_wait_ns` / `present_submit_ns` 里（字段定义如此）。
- `downloadTextureLevel0`（`LIFT_GPU_FF_TEX` 诊断探针）完全不计时：它是诊断专用路径，不属于
  Phase 0 的四个提交/等待点。
- headless 臂没有 sink ⇒ `swap_wait_ns` / `present_submit_ns` / `renderer_present_ns` 恒 0
  （读数是 0，不是"没接线"）。这些分支的代码路径用 `LIFT_RENDER_PROF=1` 跑
  `gpu-raster-gpu` / `gpu-direct-present` / `gpu-batch-barrier` 验证过不崩（见 §5）。
- `present_submit_ns` 在 acquire 失败 / 零尺寸两个出口测的是**无 swapchain 的兜底提交**，不是真实
  Present；成功出口才是 `IDXGISwapChain_Present`。这是按"三个出口都要"的口径故意这样计的。

## 4. 门控怎么保证零成本

- `SdlGpuRaster::renderProfEnabled()`：函数内 `static const bool on = []{ std::getenv(...) ... }();`
  —— **每 TU 只读一次 env**（与 `gpuTraceEnabled` 同形），口径 = env 存在且非空。
- `present_sdl.cpp` 的 renderer 路径：另一个 TU 里同口径的 `renderProfEnabled()`（同样只读一次；
  不引入跨 TU 接口，`d3d9_gpu.cpp` 的类内 static 本来不可见）。
- `aot_host.cpp`：打印前才 `std::getenv("LIFT_RENDER_PROF")`（同口径存在且非空）；不设 env 时
  `gpuRasterTimings()` 都不被调用。
- 所有计时点：`GpuProfSpan` / `RenderProfSpan` 在 `enabled == false` 时**构造不调 `now()`、析构直接
  return**；`QueuedDraw::enqueue_ns` 只在 `if (renderProfEnabled())` 里写（默认保持 0）；`flushes` /
  `frames` / `tail_prep` 的累加都在 `if (prof)` 里。⇒ 关档时：0 次取时、0 次写 `g_timings`、
  stdout 不多一个字节。

## 5. 构建 / 测试 / run 命令与读数

### 5.1 构建

```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
cmake --build --preset windows-x64
```

- 第一次尝试在链接 `tests\lift-ir-shim.exe` 时遇到一次 **Windows 文件占用**（`The process cannot access
  the file because it is being used by another process.`），不是编译错误；串行重跑后成功。
- 成功读数：`[exit code: 0]`，最后一行：

```
[464/464] Linking CXX executable tests\lift-gpu-batch.exe
```

- `git status --porcelain` 只列这 4 个文件（见 §1），无未跟踪文件进仓。

### 5.2 具名 CTest（只跑与 GPU 光栅 / 合批 / 直出 / 读回接线相关的；⛔ 未跑全量）

```powershell
ctest --test-dir out -R "^(gpu-raster|gpu-raster-gpu|gpu-direct-present|gpu-batch-order|gpu-batch-barrier|present-readback)$"
```

| 用例 | 结果 |
|---|---|
| `gpu-raster`（#40） | Passed 0.84 s |
| `gpu-raster-gpu`（#41） | Passed 0.75 s |
| `gpu-direct-present`（#42） | Passed 0.88 s |
| `gpu-batch-order`（#43） | Passed 0.23 s |
| `gpu-batch-barrier`（#44） | Passed 5.70 s |
| `present-readback`（#105） | Passed 0.27 s |

⇒ `100% tests passed, 0 tests failed out of 6`。本机有 GPU / 窗口，**没有 SKIP 77**。

另：用 `LIFT_RENDER_PROF=1` 重跑 `gpu-raster-gpu` / `gpu-direct-present` / `gpu-batch-barrier`
（目的是让 prof 分支在真后端 + 直出路径上真的执行一遍，不看读数）⇒ 3/3 Passed（0.76 / 0.80 / 5.50 s）。

### 5.3 短 run（cwd = `apps\emulator-lift`，dev 的 `out` 二进制，私有 appdata = 副本）

appdata 副本（从 `.tmp\aot-efficiency\measure\appdata` 复制，**不写本体**）：
`E:\Projects\amayui-re\.tmp\aot-efficiency\impl-phase0\appdata`（75,025,433 B，SAVE23.DAT 在场）。

```powershell
$env:LIFT_RENDER_PROF='1'
.\out\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\impl-phase0\appdata `
  --present headless --skip-logo --audio off --log-level info --max-frames 20 `
  --plugin scenario-save23-field
```

- 不设 env（同一命令，`Remove-Item Env:LIFT_RENDER_PROF`）：**exit 0**，`frames : 20`，
  `[gpu-timing]` 行数 = **0**（stdout 0 / stderr 0）。
- 设 `LIFT_RENDER_PROF=1`：**exit 0**，`frames : 20`，stderr 里 0 行。剔除 5 个 run 级计数器
  （`probe` / `insns` / `dispatch` / `table` / `shim-import`，`Compare-Object` 共 10 行）后**唯一**新增的
  是 `[gpu-timing]`；两次都不设 env 的对照 / 改前基线也只变这 5 个计数器（66 vs 66 行）。那一行：

```
[gpu-timing] prep=8270us tail_prep=161us record=29620us tb=27381us swap_wait=0us present_submit=0us readback_wait=30us readback_copy=602us renderer_present=0us flushes=40 frames=0
```

- 非零字段（≥4）：`prep` / `tail_prep` / `record` / `tb`（另 `readback_wait` / `readback_copy` /
  `flushes` 也非零）。`swap_wait=0` / `present_submit=0` / `frames=0` 是 headless 的正常读数。
- 量级稳定性（同命令另两次 prof run）：
  `prep=9036 / record=31959 / tb=26719` 与 `prep=8163 / record=40549 / tb=30645`（flushes 恒 40）。
- 顺带可算的比例（headless、20 帧、**不是** go/no-go 判据）：`tail_prep/prep = 161/8270 ≈ 1.95%`。
  `prep / frame wall` 没有测（本切片按任务只跑 headless 对照臂，窗口臂的 `frame-ms` 不在本轮命令里）。

## 6. `## 未做`

- **Phase 1 全部不做**：没有渲染线程、没有 job 队列 / `Drain` 消息、没有 `rasterStopAsync()` 转发壳、
  没有 `LIFT_RENDER_THREAD` / `LIFT_RENDER_FORCE_SYNC`、没有 `[render-thread]` 行。
- 不改 `d3d9.cpp` 的 7 处屏障、不改 `rasterFlush` 的提交语义、不改任何缺省行为 / 像素 / stop 点 /
  arena / table misses。
- 不加 CLI flag、不改 `--help`、不加周期输出、不动 tests / docs / data / CMake。
- 没有跑全量 CTest；没有跑 window-hidden 主臂（`--present window --present-hidden`）与 8 s 窗口配方
  ⇒ `prep / frame wall` 与正式 go/no-go 判定留给后续（本报告只证明读数存在、可解释、缺省档零输出）。
- 没有 commit。
