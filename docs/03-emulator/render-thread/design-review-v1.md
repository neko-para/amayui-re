> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**对 v1 的独立复审**：Phase 0 的结论仍有效；Phase 1 的放行结论随 scope 订正失效。
# render-thread b 设计复审（独立 · 只读）

> 复审对象：`.tmp/aot-efficiency/design.md`（408 行）。代码树 `E:\Projects\amayui-re-dev`（只读）。
> 口径：未 build / 未跑游戏或测试；每个"成立 / 不成立"都给源码锚（SDL 源码根 = `.tmp/aot-efficiency/sdl-src/`）。

## 裁决

**需修改**（Phase 0 的落点可实施，但先补齐下面 6 条；Phase 1 暂不放行）。

- Phase 0 本身：`gpu_raster.h` 加结构（仿 `gpuRasterStats()`，`gpu_raster.h:511-529`）+ `d3d9_gpu.cpp` 包计时 + `printRunSummary` 一行，env 关闭时 static bool 短路 ⇒ **可以做到不改缺省 stdout / 像素 / 语义**。
- 但设计漏了 4 个计时点（Present 的真实提交 / renderer 回退 Present / TB create+map / `downloadInto` 的 memcpy）和 `printRunSummary` 的打印门；照原文实现会得到**解释不了的读数**（不是错像素）。
- Phase 1 的三根支柱各缺一块：§9① 的顺序性只在 **D3D12 后端源码**里成立（不是 SDL 合同）；§3.4 的 `deviceMu` 只是缓解；Phase 1b 的 TB 生命周期与"drain 前 memcpy 进已映射 TB"自相矛盾。

## 逐条回答

### 1. 设计是否可实施（Phase 0）

**可实施，但有 4 个漏点 + 1 个门细节；不改缺省行为的部分成立。**

- 漏点 A（Present 的真实提交）：`directPresent` 的 `SDL_SubmitGPUCommandBuffer`（`d3d9_gpu.cpp:1943-1947`）里才会调 `IDXGISwapChain_Present`（`SDL_gpu_d3d12.c:8124-8127`）。设计只包 `SDL_WaitAndAcquireGPUSwapchainTexture`（`d3d9_gpu.cpp:1840`）⇒ `swap_wait_ns` 只是 acquire，回答不了"Present 11.05 ms 是等还是交"。
- 漏点 B（renderer 回退）：claim 失败时 Present 走 `SdlWindow::submitFrame` 的 `SDL_UpdateTexture` + `SDL_RenderPresent`（`present_sdl.cpp:1415` / `:1452`），设计完全没计时；此时 `swap_wait_ns==0` 与 headless 无法区分（只有 `present : sink=…` 那行说得清，`aot_host.cpp:693-701`）。
- 漏点 C（TB create/map）：`rasterFlush` 的 `SDL_CreateGPUTransferBuffer`（`:1216` / `:1243`）、`SDL_MapGPUTransferBuffer`（`:1221` / `:1249`）、`SDL_UnmapGPUTransferBuffer`（`:1234` / `:1309`）都在"两次 memcpy"旁边。设计说 Phase 1b 把 create 留主线程、map+memcpy 给 worker ⇒ Phase 0 的 `prep` 必须写明含不含 create/map；含了就把搬不走的部分算进收益，不含则 `prep` 不是全部可搬工作（直接影响 go 条件的解释）。
- 漏点 D（读回 memcpy）：`downloadInto` 除 `SDL_WaitForGPUFences`（`:848`）还有 TB 创建/映射/逐行 memcpy/alpha 归一化（`:798-866`）。"读回不可搬"的结论不变，但 `readback_wait_ns` 不能当成全部读回成本。
- 门细节：`printRunSummary` **默认只打 `stop` 一行**，其余读数全在 `detail`（`aot_host.cpp:591-620`）；而 `readout_detail = log.level >= Info`（`run_app.cpp:1307`），`--profile` 不抬 log level（`run_app.cpp:853-856`）。⇒ 新行必须像 `printProfile(out)` 一样放在 `detail` 之外、由 env 门控（`aot_host.cpp:826-832`），且 Phase 0 命令要加 `--log-level info`（`counters.md:307` 的验证命令正是这么写的）；`GpuRasterTimings` 是值类型，用 `frames>0` 或 `enabled` 判，而不是"非空"。
- 输出路径：`printRunSummary` 在 `out == nullptr` 直接返回（`aot_host.cpp:586`），GUI 不经过它 ⇒ Phase 0 只能声称"CLI 收口一行"，设计要写明。缺省档不变：成立。
- 附带：`#include "host/gpu_raster.h"` 现在不在 `aot_host.cpp` 的 include 表里（`aot_host.cpp:34-49`），要加；这层依赖与 `gpuRasterStats()` 同形，不引入新链接问题。

### 2. §9 的 6 个问题

**① 提交顺序在 D3D12 上成立，但不是 SDL 合同。**

- 证据链：D3D12 后端只建**一个** `D3D12_COMMAND_LIST_TYPE_DIRECT` 队列（`SDL_gpu_d3d12.c:9405-9414`）；`D3D12_INTERNAL_Submit` 在 `submitLock` 内调 `ExecuteCommandLists`（`:7985` / `:8045-8048`），到 `:8158` 才解锁。⇒ "worker submit 返回" = 它已释放 `submitLock` ⇒ 主线程之后的 submit 必然在它之后拿锁、`ExecuteCommandLists` 排在后面；同队列执行顺序 = 提交顺序（`SDL_gpu.h:534-536`）。读回 CB 的 `Signal` 在 `ExecuteCommandLists` 之后入队（`:8066-8069`）⇒ 读回 fence 覆盖 worker 的更早 render CB：**成立**。
- **但**：`SDL_gpu.h:4374-4375` 只说"提交顺序"，没有定义"两个线程的提交谁先"；`sdl-threading.md:432-435` 已点名"跨线程提交时帧序没有 API 保证"。设计把这条链归给头文件是过度解读；必须改写成"D3D12 后端源码事实（单队列 + `submitLock`），不是合同；换后端 / 换 SDL 版本必须重核"。
- 附带：`SDL_WaitForGPUFences` 是**握着 `submitLock` 等**（`:8268-8292`），`IDXGISwapChain_Present` 也在 submit 锁内（`:8124-8127`）⇒ "worker 从不阻塞"不成立：worker 的 submit 会被主线程的 fence 等待 / 呈现挡住。R4 要改。

**② `deviceMu()` 只串行单次调用，不够；两线程实验要重设计。**

- SDL 对 device 级调用**没有** threadsafety 文字（`SDL_gpu.h:2256` 无 `\threadsafety`；`sdl-threading.md:222-230`）；D3D12 后端内部锁（`submitLock` / `disposeLock` / `fenceLock` / `acquireCommandBufferLock`，`SDL_gpu_d3d12.c:9600` / `:9603` / `:7351` / `:7534`）只服务它自己的一致性，不构成跨调用不变式。
- `deviceMu` 只能把"同时调用"变成"串行调用"；它不保护跨调用后端状态、资源生命周期、锁顺序。**结论：是缓解，不是可交付的安全边界**。设计要明说"Phase 1b 的落地依据 = 所有权协议 + 实验，不是这把锁"；且别让它包阻塞调用（submit 里可能跑 `IDXGISwapChain_Present`，`8124`），否则 worker 的 map 会被整段 Present 挡住。
- 实验可判化：必须是具名、可复现的 harness（`--gpu` CTest / `LIFT_STRESS` 档；无 GPU SKIP 77），且**镜像真实 Phase 1b 并发**：主线程建/扩/释纹理 + pipeline + VB（就是 `rasterQueue` 里 `pipelineFor` / `ensureTexture` / `ensureVertexBuffer` 的调用集），worker 只 map/unmap + memcpy 自己的 TB；"drain 时 record+submit（主线程阻塞）"那一档单独测（它没有并发）。
- 判据写死：exit 0；每次 readback 的像素 hash == 单线程参考（逐字节）；D3D12 debug layer 无 ERROR / CORRUPTION（本仓已传 `debug_mode=true`：`d3d9_gpu.cpp:605`；`SDL_gpu_d3d12.c:8813` EnableDebugLayer，`:8031` 在 debug 下 drain message）；无 `DEVICE_REMOVED`；`D3D12_DestroyDevice` 的 `D3D12_Wait`（`:1769-1777`）能正常收尾。
- 10 min 能证明什么 / 不能证明什么：能在"本机 / 本驱动 / 本日期"上证明没有 validation 报错、没有像素差、没有 device removed；**不能**证明 SDL 允许（合同沉默）、不能覆盖别的驱动 / GPU、不能排除 validator 看不见的竞态；还要先打印"debug layer 是否真的启用"（`TryInitializeD3D12Debug` 可能失败，`:8780-8814`），否则这一跑几乎什么都证明不了。按**最大速率**跑并记录迭代数；结论只能写"本机实验通过（机器 / 驱动 / 日期 / 迭代数）"。

**③ 预加工能否在 Present 前跑完：50% 阈值不合理，测法要改。**

- 阈值不合理：`tail_prep/prep > 50% ⇒ 不落地` 把 tail 当成零重叠；但 `d3d9::present` 的 needs=false 支在 `rasterFlush` 之后还要进 `directPresent`，它的 `SDL_WaitAndAcquireGPUSwapchainTexture`（`d3d9_gpu.cpp:1840`）是主线程**本来就要等**的一段（click-spike 的 R2 邻帧 Present 10.7–16.0 ms、Δt 57–81 ms，`report.md:156-163`）。把 acquire 提到 drain 之前（swapchain CB 仍在 worker CB 之后 submit，见①），tail 的 prep（甚至 record）就能与 acquire 的等待重叠；§1.2 的"Present 时才一次性交出去等于零收益"只在 `swap_wait≈0` 时成立。⇒ go 条件应改成"`tail_prep` 与 `swap_wait` 的比较"，而不是拍出来的 50%；`prep/wall < 5%` 作为必要条件可留。
- 测法污染：污染与入队次数线性（每次入队一次 `now()`）；需求单的 `DRAWMINIMAP:519` 单帧 602 次（`01M9...md:40`）⇒ 微秒级，相对 70 ms 帧 <0.1%（数量级估计，不是读数），前提是时间戳在 `prep` 计时块之外、且只在 Phase 0 臂打（A/B 臂不带）。真正的缺陷是**指标**：按 draw 计数而不是按顶点 / 纹理字节加权；固定 1 ms 窗口与"离下次 drain 还有多久"无关；也不含 worker 实际能否在窗口内完成。至少改成字节 / 顶点加权、窗口改成"到本次 drain 的时间"、报 p50/p90。
- 另一处过度保守：§1.2 的"收益 = prep_ns − tail_prep_ns"忽略了 `swap_wait` 这个可重叠窗口；§4 Phase 1c 的"record 前移只能改 pass 数"也不是必然（同一 `segments_` 结构可以增量录，pass 数不变）——这是取舍，不是事实。

**④ 一帧多次 Present / `--max-frames` 最后一帧：逐字一致，前提是 drain 留在 present 内。**

- `logPresentedFrames` 已有 K>1 分支（`aot_run.cpp:478-504`），`notePresent(presentBreakdown(), n − logged)` 传 K（`:459`）；`presentBreakdown` 每次 `d3d9::present` 重置（`d3d9.cpp:1109-1110`）⇒ 窗口 profile 仍只看最后一次，drain-per-Present 不改这些。
- `--max-frames` 在 `presenter().present()` **之后**判（`d3d9.cpp:1249-1255`），最后一帧的 sink 提交已经发生；只要 `drain()` 在每次 `d3d9::present` 里、`presenter().present()` 之前（设计确实这样），最后一帧不丢。
- 新边界：`ddraw::flip` / 直接 `submitFrame` 走 `directUploadGuest`，它自己先 `rasterFlush`（`d3d9_gpu.cpp:1771`）⇒ 变成 drain，不会让未 drain 的批次被 guest 覆盖；语义与今天一致。

**⑤ `rasterDirty()` 主线程计数漏清：确有漏点，必须补全表。**

- `queue_/segments_/staging_` 有三个清空点：`rasterFlush` 成功（`d3d9_gpu.cpp:1567-1575`）、`rasterDiscardTarget`（`:1634-1663`）、`shutdown`（`:3512-3520`）。设计只写"drain 成功后清零"⇒ **`rasterDiscardTarget` 漏清**。
- 后果：设备 Reset / `destroyDeviceState` 之后 `hasUndrainedOps()` 仍真 ⇒ `rasterDirty()` 永真（`:1584`）；`rasterPrepare` 把 `dirty_` 置 false（`:736`）但计数压着它；`d3d9::present` 的 `gpu_dirty` 读到真（`d3d9.cpp:1115`）⇒ `directSetTargetCurrent(true)`（`:1168`）⇒ `submitDirect` 跳过 `directUploadGuest`（`present_sdl.cpp:1631-1632`），`d3d9_pipeline::submitPrimitives` 也会跳过 `rasterSyncFromGuest`（`d3d9_pipeline.cpp:4985`）⇒ 新 target 内容未定义却被当作"已同步"继续画 / 呈现（静默旧帧 / 花屏），现有测试不红。
- 规则写成"只在 submit 成功后清；三个清空点逐一列；失败 / 重试 / abort / 一次 shim 多次 drain 各自的期望值"，并加一条 Reset 后 `rasterDirty()` 的断言（`gpu-batch-order`）。

**⑥ 强制同步集合：基本完备，但要补两条 + 说清语义。**

- 补 `directReadback` / `downloadTarget`（直出截图路径，`d3d9_gpu.cpp:1961-1982` 自己先 `rasterFlush`，`downloadTarget` 在 `:2598`）——不是 guest 读点，但会读 target，必须列进"同步 / 追平"集合。
- 补 renderer 路径的 `SDL_RenderReadPixels`（`present_sdl.cpp:1432-1440`）与控制层截图（走 freeze，`present.cpp:143-155`）：都不读 GPU 光栅 target，但要在表里写明"为什么不需要"。
- `LIFT_GPU_FF_TEX` / `LIFT_GPU_DEPTH_TRACE` 的"自动强制同步"理由是**诊断输出确定性**（前者在 flush 里读 `queue_` / `g_ff_tag_seq` 并自己下载 + fence，`d3d9_gpu.cpp:1531`），不是"它们读像素"；写清这句，否则后人会把 force-sync 当冗余删掉。
- `LIFT_GPU_SUBMITS` 读 `gpuRasterStats()`（`d3d9.cpp:1176-1217`）；设计说 worker 回传 delta、主线程 drain 后记账——这会把 `[gpu-submits]` 的归因点从"提交时"变成"drain 时"，要写明这是有意的口径变化（或强制同步）。

### 3. 范围与判据

**裁决：属于对需求的合理收窄，不是偷换；但必须以"需求单第 1 条范围修订"登记，否则会退化成偷换。**

- 需求单第 1 条写"全部渲染（D3D9/DDraw 命令编码、rasterFlush、Present）搬到渲染线程 + 跨帧流水线"（`01M9G4P5HTZKBNAWW5BD21F9HC.md:13-14`），同时自己的边界说 Present-only 不可行、只能做 b（`:22-26`），判据写"没有 ≥5% 稳定收益则不落地"（`:30-31`）。
- 设计交付的是 b 的**可行子集**：只搬离屏 CB 的 prep / record / submit；Present / swapchain / 叠层 / 事件泵 / GPU 对象创建留主线程，**没有跨帧流水线**（每帧 drain，等 worker submit 的 CPU 交接，不等 GPU）。它没有把目标换成"另一个指标"，但确实**没有交付**第 1 条字面上的"全部"和"跨帧流水线"。
- 登记三件事：① 第 1 条交付范围 = "SDL 3.4.18 合同下 b 的可行子集（离屏编码 / 提交；Present 留主线程；无 1 帧延迟）"；② 判据替换：8 s 窗口配方不在树内（`counters.md:318-321`），A/B 用 click-spike 的双尖峰帧 + run 收口墙钟（设计 §1.4 已写）；③ 若 Phase 0 双条件不满足，按需求单自己的"无 ≥5% 不落地"收口，而不是把子集当"第 1 条完成"。
- 一句给父级：**"第 1 条在 SDL 3.4.18 下不可按字面交付；设计交付的是 b 的可行子集，登记为范围修订（含 8 s 窗口判据替换与不落地条款），不是偷换。"**

### 4. 缺什么

见 `## 必须补的设计条目`（6 条）。

### 5. Phase 0 是否值得先做

**值得做，但只做到 Phase 0；前提是先补计时字段与门。**

- 现有读数**没有**把 prep 与 wait 分开：Present 10.7–16.0 ms/帧（R2 邻帧，`report.md:156-163`）里主要是 `WaitAndAcquireGPUSwapchainTexture` 与 Present 提交；`rasterFlush` 的时间藏在 `d3d9::present` 的 `pb.readback_ns` 里（`d3d9.cpp:1137-1160`），needs=false 时它和等待混在一起 ⇒ 没有读数能判 `prep / 墙钟`。
- 代码形状给出的上界：prep = 逐顶点 NDC（`d3d9_gpu.cpp:1255-1309`）+ 纹理 staging memcpy（`:1228-1233`），都是 O(顶点数 + 纹理字节)；按稳态帧 70–95 ms（R2 steady 72.8 / 70.0 ms，`report.md:378-379`）、Present 10–30 ms 的量级，**大概率 <5%**——但这是估计，不是读数；需求单的"不落地"条款要求读数。
- Phase 0 是 3 个落点 + 1 行、env 关时零成本，是最便宜的证伪；跳过它等于用估计关闭一个"先设计再实现"的需求项。**做，但做完就停；不要因为 Phase 0 绿就自动进 Phase 1。**

## 必须补的设计条目

1. **Phase 0 计时字段与口径**：拆 `prep_transform` / `prep_copy` / `tb_create_map` / `record` / `swap_wait` / `swap_submit` / `readback_wait` / `readback_copy`，打印 frames + 每帧 p50（或总量 + 帧数），把 go 条件的 "frame wall" 定义成 `frame-ms` 的帧间 Δt（`aot_run.cpp:467-470`）。为什么：现设计只有一个合并 `prep` 和一个没定义的 "frame wall"，既算不出中位数，也会把搬不走的 TB create/map 算进收益。
2. **Phase 1b 的 transfer buffer 生命周期**：写明谁在什么时候 create / 扩容 / map / memcpy / unmap / release（可持久 TB 按上一帧峰值扩容，主线程 create、worker map；或 ring）。为什么：§1.2 要求 worker 在 drain 前 memcpy 进**已映射** TB，而 §3.4 说主线程在 drain 时 create、drain 后 release——两条不能同时成立；不解决，Phase 1b 的"重叠"不存在。
3. **§9① 改成后端源码事实 + 适用域**：把 `SDL_gpu.h:4374-4375` 换成"`SDL_gpu_d3d12.c:7985/8045/8158` 的 submitLock + 单 direct queue（`:9405-9414`）"，并写"这是 D3D12 实现事实，不是合同；换后端 / 版本要重核"；同时更新 `present.h` / `d3d9_gpu.cpp:81-84` 的"单线程契约"注释。为什么：Phase 1 的"不等 GPU"整条链建立在此，不能只引一句头文件。
4. **两线程实验的可判设计**：写明 harness 落点 / 命令、迭代数与速率、通过判据（像素 hash 对照、debug layer 无 ERROR / CORRUPTION、无 DEVICE_REMOVED、退出干净）、以及"能证明 / 不能证明"；先打印 debug layer 是否真的启用。为什么：现在"≥10 min / 失败 ⇒ 不落地"没有失败判据，等于不可判。
5. **`rasterDirty()` 计数清零全表**：`rasterFlush` 成功、`rasterDiscardTarget`、`shutdown`、`rasterPrepare` 失败 / 提前返回逐条列；规定"只在 submit 成功后清"；加 Reset 后 `rasterDirty()` 的断言。为什么：漏 `rasterDiscardTarget` = Reset 后永远脏 ⇒ 跳过 guest 上传，静默旧帧 / 花屏。
6. **测量臂 Present 路径完整性**：直出 swapchain 提交（`d3d9_gpu.cpp:1943-1947`）、renderer 回退 `SDL_UpdateTexture` + `SDL_RenderPresent`（`present_sdl.cpp:1415` / `:1452`）都要计时或至少打印当前 sink 路径；`printRunSummary` 的新行放在 `printProfile` 同级并由 env 门控（`aot_host.cpp:826-832`），Phase 0 命令加 `--log-level info`（`counters.md:307`）。为什么：否则 `swap_wait_ns==0` 可能是 headless、也可能是 renderer 回退，读数无法解释。

## 对 Phase 1 的结论

**先做实验（不可直接做）**：Phase 0 读数（补完字段后）与两线程最小实验都过、且 TB 生命周期改清，才允许 Phase 1a；否则按需求单"无 ≥5% 不落地"收口。依据：① 的顺序性只在本后端源码成立、② 的锁不是安全边界、且 Phase 1b 按现设计无法在 drain 前 memcpy 进已映射 TB。

## 证据

### SDL（`.tmp/aot-efficiency/sdl-src/`）

- `include/SDL3/SDL_gpu.h:534-536`："Command buffers are executed in submission order. If you submit command buffer A and then command buffer B all commands in A will begin executing before any command in B begins executing."
- `include/SDL3/SDL_gpu.h:4372`："This must be called from the thread the command buffer was acquired on."；`:4374-4375`："All commands in the submission are guaranteed to begin executing before any command in a subsequent submission begins executing."（只说提交顺序，未定义跨线程谁先）
- `src/gpu/d3d12/SDL_gpu_d3d12.c:7985` `SDL_LockMutex(renderer->submitLock);`；`:8045-8048` `ID3D12CommandQueue_ExecuteCommandLists(renderer->commandQueue, 1, commandLists);`；`:8158` unlock。
- `src/gpu/d3d12/SDL_gpu_d3d12.c:9405-9414`：`queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;` + 单次 `ID3D12Device_CreateCommandQueue` ⇒ 全部 submit 共用这一条队列。
- `src/gpu/d3d12/SDL_gpu_d3d12.c:8066-8069`：`ExecuteCommandLists` 之后 `ID3D12CommandQueue_Signal(...)`；`:8124-8127`：`IDXGISwapChain_Present(...)` 在 `D3D12_INTERNAL_Submit` 内、submitLock 内。
- `src/gpu/d3d12/SDL_gpu_d3d12.c:8268-8292`：`D3D12_WaitForFences` 拿 `submitLock` 后 `WaitForMultipleObjects(..., INFINITE)`，等完才解锁；`:8135-8140`：`windowData->inFlightFences[frameCounter] = …; frameCounter = (frameCounter+1) % swapchainTextureCount;`。
- `src/gpu/d3d12/SDL_gpu_d3d12.c:8813` `ID3D12Debug_EnableDebugLayer(renderer->d3d12Debug);`；`:1769-1777` `D3D12_DestroyDevice` 先 `D3D12_Wait`。

### 本仓代码（`apps/emulator-lift/src/`）

- `win32-obj/d3d9_gpu.cpp:1173` `bool rasterFlush(...)`；`:1216`/`:1243` create TB；`:1221`/`:1249` map；`:1228-1233` 纹理 memcpy；`:1255-1309` 顶点 NDC；`:1330-1494` 逐段录制；`:1501-1505` submit；`:1567-1575` 清队列 / 段 / staging 并 `if (had_draws) dirty_ = true`；`:1584` `rasterDirty()`。
- `win32-obj/d3d9_gpu.cpp:1634-1663` `rasterDiscardTarget`（**清 queue_/segments_/staging_ 但不碰新计数**）；`:3512-3520` `shutdown` 同形。
- `win32-obj/d3d9_gpu.cpp:1805-1841` `directPresent`（`:1807` `rasterFlush`，`:1840` AcquireSwapchain）；`:1943-1947` swapchain CB 的 `SDL_SubmitGPUCommandBuffer`；`:1961-1982` `directReadback`；`:2598` `downloadTarget`；`:789-869` `downloadInto`（`:848` fence 等待，`:857-865` memcpy/alpha）。
- `win32-obj/d3d9.cpp:1115` `gpu_dirty = gpu_active && gpu->rasterDirty();`；`:1137-1160` `pb.readback_ns` 包住 flush + download；`:1131-1133` needs 谓词；`:1168` `directSetTargetCurrent(gpu_dirty)`；`:1249-1255` `--max-frames` 在 `presenter().present` 之后。
- `win32-obj/present_sdl.cpp:1333-1335` `needsGuestPixels`；`:1415` `SDL_UpdateTexture`；`:1432-1440` `SDL_RenderReadPixels`；`:1452` `SDL_RenderPresent`；`:1616-1632` `submitDirect`（`:1631` 看 `directTargetCurrent()`）；`:1222-1275` `shutdown` 顺序。
- `host/present.cpp:143-155` freeze；`:157-172` sink；`:174-195` dump 门；`:201-207` Present 闸门。
- `aot/aot_host.cpp:585-620` `printRunSummary` 的 `detail` 门；`:826-832` `printProfile(out)` / `printSlowFrames(out)`——env / flag 门控行的正确落点；`:586` `out == nullptr` 返回。
- `entry/run_app.cpp:1307` `readout_detail = logConfig().level >= LogLevel::Info`；`:853-856` `--profile` 只设 `run_opts.profile`；`:2376` `host.printRunSummary(r, stdout, readout_detail)`。
- `aot/aot_run.cpp:443-506` `logPresentedFrames`（K>1 分支 `:478-504`；`:459` `notePresent(..., n - logged)`）。
- `host/gpu_raster.h:419-427` `rasterQueue` 契约；`:435-441` `rasterFlush`；`:493-498` `rasterDirty`；`:511-529` `GpuRasterStats` / `gpuRasterStats()`（新结构的样板）。

### 现有读数 / 需求

- `data/requirements/01M9G4P5HTZKBNAWW5BD21F9HC.md:13-14`（全部渲染 + 跨帧流水线）；`:22-26`（Present-only 不可行、只做 b）；`:30-31`（≥5% 否则回滚）；`:39-45`（Present 11.05 ms/帧、8 s 窗口、27→17–19 ms 估计）。
- `.tmp/click-spike/report.md:156-163`：R2 邻帧 `Present 10.7 / 16.0 / 13.5 / 12.1 / 15.5`（ms，Δt 57–81 ms）；`:421-422` R2 两帧 302.3–350.7 ms；`:331-333` 机器比 `final` 慢 1.6–2×。
- `.tmp/aot-efficiency/counters.md:307`（验证命令带 `--log-level info`）；`:318-321`（8 s 窗口配方不在树内）。
- `.tmp/aot-efficiency/sdl-threading.md:222-230`（device 级无线程契约）；`:432-437`（跨线程提交帧序无 API 保证；`WaitForGPUFences` 握 submitLock 等）。
