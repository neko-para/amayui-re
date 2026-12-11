> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**v1 收窄设计（历史）**：拓扑（只搬纯 CPU 预加工）已被 `../aot-render-thread-evaluation.md` §0.1 订正为全渲染线程；本文件保留 SDL 约束、18 条同步点、命令协议、失败/收尾与实验设计——后续设计以这些为输入，⛔ 不要重做普查。
# render-thread b · 设计 + 分阶段实施（REQ-01M9G4P5HTZKBNAWW5BD21F9HC 第 1 条）

> 口径：**只读设计**。代码树 `E:\Projects\amayui-re-dev`（dev == main `00997fff`），未 build / 未跑游戏或测试 / 未改 `src/`。
> 依据：`context.md`（本轮边界）、`render-path.md`（18 条同步点 / GPU 句柄归属 / 候选 A/B/C）、`sdl-threading.md`
> （SDL 3.4.18 逐条源码引用）、`counters.md`（第 2 条 = 已满足）、需求单、`.tmp/click-spike/report.md`。本文只写**决策与依据**，不复述普查全文。
> 数字标注：**【读数】**= 某份材料里能逐字查到的数（带口径与日期）；**【估计/待测】**= 没有读数支撑。

---

## 0. 结论（可落地 / 不落地 + 一句话理由）

**条件可落地，且默认不落地：唯一无条件值得做的第一刀是 Phase 0（只加一次性读数，不加线程）；Phase 1 只在
「可搬的离屏编码 ≥ 墙钟 5%，且这部分编码大部分发生在帧尾之前」时继续，否则按需求单回滚。**

一句话理由：SDL 3.4.18 把 **swapchain（claim/acquire/blit/submit）与 `SDL_RenderPresent` 钉在建窗线程**
（`sdl-threading.md` §3.4/§4.3），把 **guest 读点等 fence** 钉在「guest 下一步要读」的语义上；能搬的只剩
`rasterFlush` 里**纯 CPU 的预加工**（顶点屏幕→NDC + staging→transfer buffer 拷贝）与命令录制。而现有读数
（需求单 `Present 11.05 ms/帧`【读数，口径未注明】、click-spike `Present` 19.6–23.9 ms【读数，window-hidden，
2026-12-09 单次，机器比 `final` 慢 1.6–2×】）**没有把"预加工 / 录制 / 等 swapchain / 等 fence"分开**
⇒ 按现有读数**推不出** ≥5% 的稳定收益。第 2 条 `counters.md` 已判**已满足**，本文不再动它（只在本轮真 run 时引用）。

---

## 1. 收益机制与判据

### 1.1 今天主线程在 Present 里的四段（带符号）

| 段 | 落点 | 是否可以搬 | 依据 |
|---|---|---|---|
| ① 预加工 + 录制 + **提交** | `SdlGpuRaster::rasterFlush`（`d3d9_gpu.cpp`）：顶点 NDC 变换、`staging_`→`vtx_tb`/`tex_tb` memcpy、`SDL_AcquireGPUCommandBuffer`、copy/render pass、`SDL_SubmitGPUCommandBuffer` | **① 的 CPU 部分可搬**；提交必须由取 CB 的线程做（`SDL_gpu.h:4372`） | `sdl-threading.md` §3.6/§4.4 |
| ② 等 swapchain + blit + 提交（=`sink_ns` 的大头） | `SdlGpuRaster::directPresent`：`SDL_WaitAndAcquireGPUSwapchainTexture` + `SDL_BlitGPUTexture` + 带 swapchain 的 submit；renderer 回退路径的等价物是 `SdlWindow::submitFrame` 的 `SDL_RenderPresent`（同样 pinned） | **不可搬** | `SDL_gpu.h:4333-4335`「MUST NOT … other than the one that created the window」；`SDL_render.h:2604`；`sdl-threading.md` §3.4 |
| ③ 读回（needs 谓词为真时） | `SdlGpuRaster::downloadInto`：提交 copy CB + `SDL_WaitForGPUFences` + memcpy 回 guest | **不可搬**（guest 下一步就要读，且 memcpy 必须在持令牌的主线程） | `render-path.md` §2.1 的 7 个读点 |
| ④ 呈现汇点其余部分 | `HeadlessPresenter::present`：`++frame_count_` / freeze 拷贝 / `sink->submitFrame` / `--dump-frame` / Present 闸门 | **不可搬**（帧号、冻结副本、控制层闸门都在主线程） | `present.cpp::present` |

**⇒ 可搬的只有 ① 里的纯 CPU 部分。** ② 与 ③ 是 SDL 合同 / guest 同步语义，搬它们等于把"窗口线程"或
"guest 可见同步"换个地方写，不是优化。

### 1.2 搬走 ① 能重叠到哪一段

**只有"把预加工按 draw 增量交给 worker"才有重叠；在 Present 时才一次性交出去等于零收益**（主线程马上要等它）。
成立条件（三条同时成立才重叠）：

1. 每条 `rasterQueue` / `rasterQueueEffect` 的**顶点/纹理字节在主线程拷走之后**就交给 worker 预加工（NDC
   变换 + memcpy 进已映射的 transfer buffer）；worker 与主线程之后的 guest 执行并行。
2. 现有**所有** flush 点（`render-path.md` §2.1 的 18 条）变成 `drain()`：主线程只等 **worker 的 submit 返回**
   （CPU 交接），**不等 GPU 完成**；GPU 顺序由"提交顺序"保证（`SDL_gpu.h:4374-4375`），不需要 worker 去等 fence。
3. 帧尾那部分预加工无法重叠（draw 在 Present 前才产出）⇒ 收益 = `prep_ns − tail_prep_ns`，不是 `prep_ns`。

### 1.3 如果需要 1 帧呈现延迟：改了什么、为什么仍不满足判据

候选 B（`render-path.md` §5.2）的 1 帧延迟**不改 guest 内存**，但会改：

- `--present-screenshot` / `setCaptureForTest`+`readbackPixel`：第 N 帧窗口像素变成第 N−1 帧的内容（`present_sdl.cpp` 的 `submitDirect` 在 `directPresent` 之后才 `directReadback`）；
- `--max-frames N`：停在第 N 帧时窗口显示 N−1；
- 跨线程后 `frameCount()` 与"屏幕上那一帧"的对应关系（`aot_run.cpp::logPresentedFrames` / 窗口 profile 的 `frames` 桶）；
- `--dump-frame` / freeze 不受影响（它们读 guest 像素），但"shot == 被呈现的那一帧"这条现有判据（`present.cpp` 冻结点的 (b)）作废。

而且**它换不到任何东西**：② 的 swapchain 等待仍然只能在主线程做（不能提前 acquire 后交给 worker 提交，因为
带 swapchain 的 CB 必须在取它的线程提交）。⇒ **本设计明确不做 1 帧延迟**；要做得另开需求单，并单独定义
上面四条的新判据。

### 1.4 判据：用哪条命令测、看哪个数字

| 用途 | 命令（cwd = `apps/emulator-lift`） | 看哪个数字 |
|---|---|---|
| Phase 0 对照臂（headless） | `out\amayui-cli.exe --game-dir E:\Projects\amayui-re\dist\install --appdata <本树 .tmp>\... --present headless --skip-logo --audio off --no-clipboard --time-limit N --profile --plugin scripts/plugins/routes/scenario-fellow-switch.ts`，加 `LIFT_RENDER_PROF=1` | 新的一次性 `[gpu-timing]`：`prep_ns` / `record_ns` / `swap_wait_ns` / `readback_wait_ns` / `frames`（这条只证明读数存在、encode 在没有 sink 时占 Present 的比例） |
| Phase 0 主臂（window-hidden；A/B 用哪条就测哪条） | `.tmp/click-spike` 配方（`--present window --present-hidden`，见 `report.md` §9） | `[gpu-timing]` 的 `prep_ns` / `record_ns` / `swap_wait_ns` + `slow-frame` 的 `Present` 行 |
| A/B（Phase 1） | 同一配方分别 `LIFT_RENDER_THREAD=0` / `=1`，**交错 ≥3 对** | `frame-ms` 的 Δt（两根尖峰帧 A=96.5 M / B=97.1 M insns【读数：click-spike 8/8 run，2026-12-09，window-hidden】）+ run 收口 wall |
| 语义指纹 | 同上 | `exit` + `frames` + `stop @ <EA>` + arena 三元组 + `table misses` **逐位相同** |

- **8 s 窗口配方不在树内**（`counters.md` §5.2 已点名）⇒ Phase 0 与 A/B 都用**将来 A/B 要用的那一条**配方：
  8 s 配方恢复前用 click-spike 的 `--present window --present-hidden` 两根尖峰帧（96.5 M / 97.1 M）；
  `--present headless` 只作**对照臂**（证明没有 sink 时 `Present` 只剩 encode）。报告必须写"不是 8 s 窗口"。
- **go / no-go（写死，不许事后放宽）**：
  - `median(prep_ns) / median(frame wall) < 5%` ⇒ **不落地**（只保留 Phase 0 的读数）；
  - `tail_prep_ns / prep_ns > 50%`（帧尾 1 ms 内入队的 draw 占比）⇒ **不落地**（重叠不了）；
  - 任一语义指纹字段不同 ⇒ **不落地**并回报缺陷；
  - A/B 中位收益 < 5%，或 3 对里方向不一致 ⇒ **不落地**。
- 所有估计标【估计/待测】：本节**没有**给出"第二尖峰 27→17–19 ms"这类数字，因为它是需求单的估计而非读数。

---

## 2. 线程拓扑与所有权

| 线程 | 谁建 / 谁销毁 | 拥有什么 | 明确**不**碰 |
|---|---|---|---|
| **主线程**（现状） | 进程 | SDL video/window/renderer/swapchain/事件泵/输入/光标/消息框；**全部 GPU 对象创建**；`GuestToken`；**全部 guest 内存访问**；`rasterQueue` 的入队快照；`rasterSyncToGuest`/`downloadInto` 的 memcpy；freeze/dump/frameStats；叠层 QJS+字体；控制层闸门 | — |
| **渲染线程**（新增 1 条，opt-in） | `SdlGpuRaster::init` 末尾起；`SdlGpuRaster::shutdown` / 新 `rasterStopAsync()` join | 一个 **job 队列**（SPSC，命令 = Upload/Draw/Cut）；本帧 transfer buffer 的**使用**（memcpy/unmap）；`SDL_AcquireGPUCommandBuffer` → 录 copy/render pass → `SDL_SubmitGPUCommandBuffer`；`renderThreadStats` | ⛔ `SDL_Window` / swapchain / `SDL_RenderPresent` / `SDL_UpdateTexture` / `SDL_PumpEvents` / `SdlWindow::Impl` / 叠层 / `GuestToken` / guest 指针 / **fence 等待** |
| audio feeder（现状，`AudioEngine::begin`） | `AudioEngine` | 自己的 `audio_cpu_` 副本 + DS 回调 | 与渲染线程**零交互**（它不经过 d3d9/present，`present.h` 单线程契约） |
| winmm service（现状，`WinmmTimerService::start`） | 同上 | 第二 guest 上下文 | 同上 |
| 控制层 WS（`control_ws.cpp`） | `Control` | WS 收发 | 只在主线程 `Control::serve` 里改状态 |

**令牌不变式（`guest_token.h` 文件头）不动**：渲染线程**从不** `acquire()`；令牌仍只保护 guest 可见容器。
主线程在 `drain()` 等 worker 时按现有 M0 口径用 `GuestToken::YieldGuard` 让出（与今天 submit/fence 同一类）；
worker 不碰容器 ⇒ 让出期间没有第二条流会改它要用的东西（`present.h` 的单线程契约仍是论据）。
⇒ `--assert-guest-token` 的违规计数与今天**同值**（渲染线程不参与检查，也不该参与）。

---

## 3. 命令协议与同步点

### 3.1 协议（类型 / 生命周期 / 背压 / 错误）

- **命令只有三种**（`RasterCommand`，定义在 `d3d9_gpu.cpp` 内部）：
  - `Upload{key, texture, rect, mip_level, cycle, bytes}`：`bytes` 是**主线程在 `EnsureTexture` 里从 guest 拷出来的像素**
    （今天进 `staging_`，改后进命令自己的 `std::vector`；**不存 guest 指针**）；
  - `Draw{QueuedDraw}`：顶点已在 `rasterQueue` 里 `assign` 拷走（契约见 `gpu_raster.h` 的 `rasterQueue`），
    带 `pipeline` / `texture` / `sampler` / `state` / `vertex_offset` / `batch_tag` / `probe`；
  - `Cut`：段边界（主线程的 `segments_` / `gpuDirtyRectNeedsCut` 判据**原样保留**，只把"切"这个事实发过去）。
- **帧级状态不进命令，进 `Drain` 消息**：`{target, depth, width, height, alpha, need_color_clear, color_bgra8,
  color_clear_target, need_depth_clear, z}` —— 都是**drain 那一刻**主线程的快照（主线程在 drain 里阻塞 ⇒ 无竞争）。
  这样 `rasterTargetBase()` / 清屏 arm / depth 复用全部**不需要跨线程**。
- **字节生命周期**：guest → 主线程拷贝点（`rasterQueue` 的 `vertices.assign` / `ensureTexture` 的像素拷贝）
  → 命令 owned 的堆缓冲 → worker memcpy 进已映射的 transfer buffer → unmap + 录 copy pass → submit。
  Worker **从不**读 guest，也**从不**读 `queue_` / `staging_` 这些主线程成员。
- **队列长度 / 背压**：一帧最多一个"未 drain 的批次"（= 今天的 `queue_`）。主线程 push **不阻塞**
  （`std::deque` + mutex + cv）；唯一的阻塞点是 `drain()`（= 今天所有 flush 点）。没有无界积压。
- **提交语义**：`drain()` 只等 **worker 的 submit 返回**（不是 GPU 完成）。主线程随后：
  - needs=false：`directSetTargetCurrent(true)` → `sink` 的 swapchain CB 在 worker CB **之后**提交（顺序由
    "worker submit 已返回"保证，`SDL_gpu.h:4374-4375`）；
  - needs=true：主线程再提交读回 CB（`downloadInto`）并等它的 fence —— 读回 CB 的 fence 覆盖它自己，
    而 worker 的 target 写入靠**提交顺序**先于它（今天 `rasterSyncToGuest` 也是"flush CB + 读回 CB"两次提交，
    同一条顺序假设，没有新增假设）。
- **错误**：worker 把 `SDL_AcquireGPUCommandBuffer` / `SDL_SubmitGPUCommandBuffer` 的失败连同 `SDL_GetError()`
  写进 job 结果；`drain()` 返回 false + err 时，调用方行为与今天 `rasterFlush` 返回 false **逐字相同**
  （`d3d9Log("Present"/"Clear", …)`、`materialized=false`、队列保持脏、下次再试）。失败时 worker 用新 CB
  从保留的命令**重录**（命令在提交成功前不丢）；重录再失败 ⇒ 保持错误，等下一次 drain。
- **停止**：`stop_requested_` + cv；`shutdown` 用 `abort()`（cancel CB、丢弃命令、**不呈现**）—— 与今天
  `SdlGpuRaster::shutdown` 直接 `queue_.clear()` 同语义（⛔ 不许在收尾时偷偷多呈现一帧）。

### 3.2 18 条同步点逐条落地

> 判据一句话：**guest 能不能在"下一步"读到/写坏这块像素**。能 ⇒ 主线程必须在"下一步"之前完成 drain。
> 所有行共用**唯一**入口 `rasterSyncToGuest`（= `drain()` + `downloadInto`），⛔ 不许任何调用点自己 submit。

| # | 同步点（符号） | 改后主线程做什么 | 等什么 | 语义 |
|---|---|---|---|---|
| 1 | `d3d9::lockRect`（纹理） | drain → `downloadInto` → 交 `pBits` | submit 返回 + 读回 fence | 不变（今天也是两次提交） |
| 2 | `d3d9::lockBackBuffer` | 同上 | 同上 | 不变 |
| 3 | `d3d9::clear`（TARGET、`Count==0`、`rasterTargetBase()==base`） | `rasterFlush`=drain → `rasterRequestColorClear` | submit 返回 | arm 仍在主线程；下一次 drain 消费（= 今天的"下一次 flush"） |
| 4 | `d3d9::clear`（非镜像 / `Count!=0`） | drain（+ 必要时 `rasterSyncToGuest`）→ CPU 填色 | submit 返回（+ fence） | 不变 |
| 5 | `d3d9::present`（needs 谓词为真） | drain → `downloadInto` → `materialized=true` | submit + fence | 不变 |
| 6 | `d3d9::present`（needs 为假） | drain（只 submit，**不等 fence**）→ `materialized=false` | submit 返回 | 窗口仍是**本帧**（不是上一帧）；`--dump-frame`/freeze 仍被 `materialized` 挡住 |
| 7 | `d3d9::getRenderTargetData` | drain + `downloadInto` | submit + fence | 不变 |
| 8 | `d3d9::updateSurface` | drain +（源是镜像时下载） | submit（+ fence） | 不变 |
| 9 | `d3d9::copySurfaceRect` | 同上 | 同上 | 不变 |
| 10 | `d3d9_pipeline::setRenderTarget`（旧目标） | `rasterPrepare` 里 drain + 回读旧 target + destroy；新 target 句柄随下一次 `Drain` 交 | submit + fence | 不变 |
| 11 | `d3d9::destroyDeviceState` / `resetDeviceState` | `rasterDiscardTarget` = `abortWorker()` + 今天的清理 | worker 取消完 CB | 今天也不回读 ⇒ 不变 |
| 12 | `rasterSyncToGuest` 内部 | `drain()` + `downloadInto` | submit + fence | 所有读点共用这一条 |
| 13 | `--dump-frame`（`d3d9::present` 组路径 → `present.cpp` 写盘） | needs 谓词已强制回读；写在 `present()` 里 | 已在 #5 等完 | 不变（`dumpFailures` 兜底保留） |
| 14 | freeze（`HeadlessPresenter::freezePresentedFrame`） | 同上 | 同上 | 不变 |
| 15 | `--present-screenshot` / `setCaptureForTest`+`readbackPixel` | `submitDirect` 的 `shotWanted()` 前 `directReadback` 自己先 drain；capture 读上一次 present 的缓冲 | submit（+ 读回 fence） | 不变（renderer 路径仍是 main thread `SDL_RenderReadPixels`） |
| 16 | `frameStats`（`d3d9::frameStats`） | 已在 needs 谓词里 ⇒ 走 #5 | 同上 | 不变 |
| 17 | 控制层 `pause` / `sample` / `screenshot` | Present 闸门在 drain+sink **之后** ⇒ 停住时 worker 空闲；pause 期间主线程不跑 guest | 无可等 | 不变；`screenshot` 走冻结副本 |
| 18 | 窗口 profile / `--frame-log`（`win_.notePresent(presentBreakdown(), …)`） | 块边界读 `presentBreakdown()` / `frameCount()`；drain 已在 present 内完成 | — | 数值语义有一处要处理：drain 等待落在 `readback_ns`（Phase 1 可加 `render_submit_wait_ns` 分开；不加也不改像素） |

**两类额外约束（不是 GPU 同步，但不许破）**：

- `rasterQueue` 入队时拷走顶点/纹理像素（`gpu_raster.h` 的契约）⇒ 渲染线程**永远不读 guest**，否则与 guest
  写后缓冲构成无同步数据竞争（`render-path.md` §2.1 末）。
- `unlockBackBuffer` 只告警、不发版本号（`d3d9.h` 注释）⇒ 它读的 `rasterDirty()` 仍是主线程同步查询，不变。

### 3.3 `rasterDirty()` / target 身份 / 清屏 arm / 换 target（12 处读点 + 转发壳逐点判决）

**核心不变式（本设计最重要的可验证断言）：`rasterDirty()` 继续是"主线程对主线程元数据"的同步查询，12 处读点（+ 转发壳）一处都不用改。** 做法：`dirty_` 不动；`!queue_.empty()` 这一项改名为 `hasUndrainedOps()`
（主线程计数：第一次入队置真，drain 成功后清零）；`hasPendingUploads()` 同样改为主线程计数。

| # | 读点（符号） | 判决 |
|---|---|---|
| 1 | `d3d9::clear` 的 `flushForDepthClear` 前置屏障 | 值不变：有未 drain 的 draw/upload ⇒ 真 |
| 2 | `d3d9::clear` 的全幅改道判据 | 同上 |
| 3 | `d3d9::present` 的 `gpu_dirty` | 同上；drain 成功后与今天 `had_draws ⇒ dirty_=true` 同值 |
| 4 | `d3d9::lockRect` | 同上 |
| 5 | `d3d9::lockBackBuffer` | 同上 |
| 6 | `d3d9::unlockBackBuffer`（仅告警） | 同上 |
| 7 | `d3d9::updateSurface` | 同上 |
| 8 | `d3d9::copySurfaceRect` | 同上 |
| 9 | `d3d9::getRenderTargetData` | 同上 |
| 10 | `d3d9_pipeline::submitPrimitives` 的 `!rasterDirty() ⇒ rasterSyncFromGuest` | 同上；必须保证 drain 后 `dirty_` 与今天同值，否则会把旧 guest 上传回去盖掉刚画的内容（`render-path.md` §5.1 第二风险） |
| 11 | `d3d9_pipeline::setRenderTarget` | 同上 |
| 12 | `d3dx9_sprite::compositeBatch` | 同上 |
| 13 | `SdlWindow::rasterDirty()`（转发壳） | 显式转发，不变 |

- **target 身份**：`rasterTargetBase()` 仍由主线程在 `rasterPrepare` 里写；worker 只在 `Drain` 里收到句柄值，
  永不查询身份。换 target 的顺序（drain → 回读旧 → destroy → 建新 → 交新句柄）**逐字不动**。
- **颜色 clear arm**：三个字段（`need_color_clear_` / `color_clear_bgra_` / `color_clear_target_`）与
  `dirty_ = true` 这一行**全部留在主线程**；`Drain` 只是把当时的快照交给 worker。绑身份 / 后者覆盖 /
  arm 即脏三条契约不改。
- **深度 clear arm**：`need_depth_clear_` / z 同理；"只有本次 flush 真的录过 render pass 才消费"这一条
  由 worker 在录完后回报 `encoded_render_pass` 给主线程决定（与今天 `if (encoded_render_pass)` 同义）。
- **跨 target 的队列语义**：drain 边界 = target 边界（`rasterPrepare` 必先 drain）⇒ worker 的一个 CB
  **永不跨 target**，与今天"⛔ 不跨 target 共用一个 render pass"一致。

### 3.4 GPU 对象创建：在哪一侧建、句柄怎么共享、诚实边界

| 对象 | 今天创建点 | 改后 | 理由 |
|---|---|---|---|
| color target / depth | `rasterPrepare` | **主线程**（句柄在 `Drain` 里交） | 创建失败要同步回调用方 |
| pipeline / sampler / vertex buffer | `pipelineFor` / `samplerFor` / `ensureVertexBuffer`（在 `rasterQueue` 里） | **主线程**（**不延后**） | `rasterQueue` 返回 false ⇒ 该批回退 CPU + 记账（`d3d9_pipeline.cpp` 的 `gpu_queued`）；延后创建会把"失败可见"变成静默 |
| texture 缓存 `textures_` | `ensureTexture`（含像素拷贝） | **主线程**（拷贝 + 句柄解析都在入队时） | 同上 + 读 guest 像素 |
| transfer buffer（`vtx_tb` / `tex_tb`） | `rasterFlush` 就地建 | **主线程**创建/扩容（失败同步）；**worker** map/unmap + memcpy + 录上传；drain 后主线程释放 | "创建"是 device 级调用、失败要同步；map/unmap 与 memcpy 同属"使用"，放同一侧（worker）避免跨线程交接映射指针 |
| command buffer | `rasterFlush` / `downloadInto` / `directPresent` | 离屏 CB **worker 独占**（acquire/record/submit/cancel 同一线程，`SDL_gpu.h:3154-3157`）；读回 CB / swapchain CB **仍主线程** | CB 线程亲和 |
| fence | `downloadInto` | 仍主线程 acquire/wait/release | ⛔ worker 不做任何 GPU 等待（`SDL_WaitForGPUFences` 握着 `submitLock` 等，`sdl-threading.md` §3.5；worker 等会把主线程的 Present 提交一起挡住） |

**诚实边界（引用 `sdl-threading.md` §3.3 / §4.6，不夸大）**：SDL 3.4.18 **没有**文档化 `SDL_CreateGPUTexture` /
`SDL_AcquireGPUCommandBuffer` 与另一线程提交并发时的安全性，只在源码里有后端内部锁。本设计的做法是：
① 所有 SDL_GPU 调用入口经一把 `deviceMu()` 串行（**只包单次调用，不包预加工**），把"同时调用"消掉；
② worker 从不等待 fence、从不碰窗口/swapchain；③ Phase 1b 之前必须做**两线程最小实验**（主线程建纹理/pipeline，
worker 同时录/交，D3D12 上跑 ≥10 min）——**实验失败 ⇒ 不落地**。⛔ 不把"跑得通"写成"SDL 保证"。

### 3.5 叠层 / 字体 / UI 脚本 / 窗口 / 事件 / 输入（为什么仍在主线程）

- **叠层**：`ui::presentUi` → `SdlWindow::drawOverlay` 在 `submitFrame` / `submitDirect` 里被调（主线程）；
  `presentOverlay` 两条路径都不进 guest、不进 `--dump-frame`。直出路径的 `directOverlay` 只把 RGBA8 上传并记下
  画布原点，真正的混合 blit 在 `directPresent` 的 swapchain CB 里（主线程）。⇒ 调用点**零改动**，worker 不看叠层。
- **字体 / QJS**：`FontEngine` / QuickJS context 都是主线程单线程对象（QJS runtime 不可跨线程；`host_thread_gate.h`
  对非 owner 线程的宿主 UI 入口是 LoudStop）⇒ 不搬。
- **窗口 / 事件泵 / 输入 / 光标 / 消息框**：`SDL_PumpEvents` 有 `SDL_assert(SDL_IsMainThread())`（源码
  `SDL_events.c:1499-1500`）；win32 的 `PeekMessage(NULL)` 只看**调用线程**的消息队列 ⇒ 换线程 = 事件全丢；
  `SDL_ShowMessageBox` / `SDL_GetWindowSize*` / 光标全部 main-thread。⇒ **渲染线程绝不 pump**（`sdl-threading.md` §3.2/§3.7）。

### 3.6 失败与收尾（谁 join / 谁释放 swapchain / 谁 `SDL_DestroyWindow`）

- **设备丢失 / 录制失败**：worker 的 acquire/submit 失败 ⇒ `drain()` 返回 false + `SDL_GetError()`；调用方
  与今天 `rasterFlush` 失败**逐字相同**（`d3d9Log` / `materialized=false` / 队列保持脏 / 下次再试）。
  不新增"device lost"探测：`present.cpp` 的 sink 失败 latch（连续 3 次停止提交）与 `Shutdown` 语义都不动。
- **渲染线程卡死**：与今天的 GPU 卡死同类（`SDL_SubmitGPUCommandBuffer` / `SDL_WaitForGPUFences` 本来就是
  无界等待）。⛔ 不加超时 / watchdog（那会改停机语义）；`LIFT_RENDER_PROF=1` 的 `max_drain` 是唯一的人读面。
- **`--time-limit` / 外部停 / 控制层 quit**：观察点仍是 Present 闸门（`present.cpp` → `aot_run.cpp::observePresentStop`）；
  drain 已在 `present()` 内完成 ⇒ 停点与帧号不变。
- **正常退出（guest 关窗链）**：最后一次 Present 已 drain；`run` 收口后不再有 Present。
- **shutdown 顺序（新加第 ⓪ 步，其余与今天相同）**：
  ⓪ `SdlWindow::shutdown` **第一句** `impl_->gpu_raster->rasterStopAsync()` → `SdlGpuRaster`：置 stop → worker
     `SDL_CancelGPUCommandBuffer`（在自己的线程）→ 清命令 → **join**；幂等。⛔ 收尾**不 drain**（今天
     `SdlGpuRaster::shutdown` 也是直接 `queue_.clear()`，⛔ 不许收尾多呈现一帧）。
  ① `direct->directDetachWindow()`（`SDL_ReleaseWindowFromGPUDevice`，**必须在 `SDL_DestroyWindow` 之前**）；
  ② renderer 纹理 / `SDL_DestroyRenderer`；③ `SDL_DestroyWindow`；
  ④ `gpu_raster.reset()` → `SdlGpuRaster::shutdown`：`destroyTargets` / 纹理 / sampler / VB / shader → `SDL_DestroyGPUDevice`；
  ⑤ `SDL_Quit`。
  **硬顺序**：join 在**任何 GPU 对象释放之前**；`SDL_DestroyGPUDevice` 在 join 之后；`SDL_DestroyWindow` 在 detach 之后。
  `--present headless` 走同一串（它也建 device，只是不 `setSink`）。

---

## 4. 分阶段实施（每阶段一个可独立构建 / 可独立测量的切片）

> 共同回退点：所有新行为都由 **env 缺省关闭**控制；`LIFT_RENDER_THREAD=0` 时逐位回到今天。每阶段先 build，
> 只跑该阶段点名的具名用例（§6），⛔ 不跑全量。

### Phase 0（第一刀，最小）：只加一次性读数，不加线程

| 改什么 | 判据 | 验证 | 回退 |
|---|---|---|---|
| `src/host/gpu_raster.h`：新增 `struct GpuRasterTimings` + `gpuRasterTimings()`（仿 `GpuRasterStats`） | 缺省档 stdout / 像素**逐字不变**；`LIFT_RENDER_PROF=1` 时 run 收口打**一行** `[gpu-timing]` | 一次 headless + 一次 window-hidden；`gpu-raster` / `gpu-raster-gpu` 仍绿 | 删计时 / env 关时零成本（静态 bool 短路） |
| `src/win32-obj/d3d9_gpu.cpp`：在 `rasterFlush` 的"顶点 NDC + 两次 memcpy"块与"录制/提交"块各包一对 `steady_clock`；在 `directPresent` 包 `SDL_WaitAndAcquireGPUSwapchainTexture`；在 `downloadInto` 包 `SDL_WaitForGPUFences` | 4 个字段都非 0（无窗口臂 `swap_wait_ns==0` 是正常） | 同一条命令跑 2 次，量级稳定 | 同上 |
| `src/aot/aot_host.cpp::printRunSummary`：`gpuRasterTimings()` 非空时打一行 | 一次 run 只出现一次（⛔ 不周期） | 看 stdout 唯一一行 | 删这一行 |
| （可选）每帧记录 `tail_prep_ns`：入队时间戳只在本 env 开时打 | 能算 `tail_prep/prep` | 同一次 run | 同上 |

**Phase 0 结束必须回答的两个数**：`prep / wall`、`tail_prep / prep`。**任一不满足 §1.4 的 go 条件 ⇒ 停在这里，写"不落地"回报，不进 Phase 1。**

### Phase 1a：线程骨架 + 协议，但预加工仍在 drain 时做（形状切片，不承诺收益）

| 改什么 | 判据 | 验证 | 回退 |
|---|---|---|---|
| `d3d9_gpu.cpp`：`RasterJobQueue`（命令 + `Drain` 消息 + `abort`）、`SdlGpuRaster` 的 worker 线程、`drain()` 替代 `rasterFlush` 的实现（语义 = 今天的 flush）、`deviceMu()` | `LIFT_RENDER_THREAD=0/1` 的语义指纹逐位相同；`rasterQueuedDraws()` / `rasterDirty()` 值不变 | `gpu-batch-order`、`present-readback`、`gpu-direct-present`（两个臂）、`gpu-batch-barrier` | env=0 |
| `src/host/gpu_raster.h` + `present_sdl.{h,cpp}`：新虚函数 `rasterStopAsync()`（基类 no-op；`SdlWindow` **显式转发**） | 转发壳漏转发的症状是"实现了但收不到"（`rasterRequestDepthClear` 的历史）⇒ 必须有一条纯转发用例 | `gpu-batch-order` 加 `caseRenderThreadStopForwarded` | 同上 |
| `aot_host.cpp`：readout 加 `[render-thread] async=… frames=… cmds=… drain=…ms max_drain=…ms errors=…` | 一次性；`async=0` 时不打 | 同一次 run | 同上 |

**Phase 1a 的判据是"不变"，不是"更快"**：这一阶段只证明线程/协议/收尾不改变任何 guest 可见语义。

### Phase 1b：预加工前移（唯一可能赚钱的切片）

| 改什么 | 判据 | 验证 | 回退 |
|---|---|---|---|
| `rasterQueue` / `rasterQueueEffect`：`QueuedDraw` 的命令 push 到 job；`ensureTexture` 的像素直接进 `Upload` 命令而不是共享 `staging_`；worker 在 pop 时做 NDC 变换 + memcpy 进已映射 TB | §1.4 的 go 条件全部满足；`prep` 的绝大部分不再出现在 `drain` 的等待里 | A/B ≥3 对（§1.4 命令）+ 语义指纹 + `gpu-direct-present` 两帧像素 | `LIFT_RENDER_THREAD=0` |
| `Drain` 消息带 target/depth/clear 快照；worker 在 drain 时录 pass（命令列表 + `Cut` 与今天的 `segments_` 一一对应） | 录出来的 pass 数 / 段数 / 顺序与今天相同（`LIFT_GPU_SUBMITS` 的 `cuts`/`submits` 读数可对照） | `gpu-batch-barrier`、`d3d9-pipeline-gpu`、`gpu-raster-gpu --render-thread` | 同上 |
| `g_stats` / 覆盖账本：worker 把 delta 与 batch_tag 列表回传，主线程在 drain 后记账 | 计数与今天同值；账本仍只在主线程更新 | `gpu-batch-order` 的提交/切段断言 | 同上 |

### Phase 1c（条件，默认不做）：录制也前移

只有 Phase 0 显示 `record_ns` 主导且 `prep` 不够 5% 时才考虑；代价是"每条 draw 一段 copy pass"或分块 VB 上传，
**会改 pass 数（不改像素）**，风险与收益都不划算 ⇒ 默认**不进入**。

### Phase 1d：测量模式收口 + 文档

| 改什么 | 判据 | 验证 | 回退 |
|---|---|---|---|
| `LIFT_RENDER_FORCE_SYNC=1` 三臂（`0` / `1` / `1+FORCE`）；`LIFT_GPU_FF_TEX` / `LIFT_GPU_DEPTH_TRACE` 自动强制同步 | 三臂的语义指纹逐位相同；诊断行与今天逐字相同 | 各自具名用例 + 一次 run | env |
| 一次真 run 的读数落 `docs/03-emulator/`（命令 + 日期 + 口径） | 文档带命令与读数（`AGENTS.md` §10） | 人读 | — |

---

## 5. 开关、测量模式与 readout

| 名字 | 取值 / 缺省 | 作用 | 解析点 |
|---|---|---|---|
| `LIFT_RENDER_THREAD` | `0`（缺省）/ `1` | 起渲染线程；`0` = 今天逐位不变 | `SdlGpuRaster::init` 末尾一次（`static`） |
| `LIFT_RENDER_PROF` | `0` / `1` | Phase 0 计时 + 一次性 `[gpu-timing]`；Phase 1 后附带 `[render-thread]` | `d3d9_gpu.cpp` 内函数级 `static`（同 `gpuTraceEnabled`） |
| `LIFT_RENDER_FORCE_SYNC` | `0` / `1` | 走"重构后的同步臂"（无线程），用于三臂 A/B | `renderThreadAsyncWanted()` |
| `LIFT_GPU_FF_TEX` / `LIFT_GPU_DEPTH_TRACE` | 现状 | **自动强制同步**（它们要在 submit 之后读 GPU 状态） | `renderThreadAsyncWanted()` |
| `LIFT_PRESENT_EAGER` | 现状 | 与本设计正交（每帧回读的回退门），不动 | — |

- **readout（一次性，run 收口）**：
  - `[gpu-timing] prep=…ms record=…ms swap_wait=…ms readback_wait=…ms frames=…`（Phase 0）
  - `[render-thread] async=<0|1> frames=… cmds=… drain=…ms max_drain=…ms errors=…`（Phase 1）
  - ⛔ 缺省档（两个 env 都不设）**一行都不打**；⛔ 不做周期输出（`AGENTS.md` §12.8 第 3 条）。
- **强制同步 / 回读接口（符号）**：`bool renderThreadAsyncWanted()`（`d3d9_gpu.cpp` 内部；一次解析）、
  `GpuRaster::rasterStopAsync()`（默认 no-op；`SdlWindow::rasterStopAsync()` 显式转发）、
  `RasterJobQueue::abort()`（cancel CB + 丢弃命令 + join 前清空）。
- **不做 CLI flag**：`--help` / stdout 金样 / `entry/present_flags.h` 都不动；与环境变量风格一致
  （`LIFT_GPU_SUBMITS` / `LIFT_FRAME_TRACE` / `LIFT_PRESENT_EAGER` 的先例）。

---

## 6. 测试与门禁（只跑与改动面相关的**具名**用例）

| 用例 | 档 | 覆盖什么 | 断言什么（⛔ 不断言数字） |
|---|---|---|---|
| `gpu-batch-order`（`tests/gpu_batch.cpp`） | pure（顶层无条件） | Mock 后端：命令顺序 / 段边界 / clear 快照 / drain 幂等 / 失败保留 / `rasterStopAsync` 转发 | 顺序、次数、状态（`rasterQueuedDraws()` 归零） |
| `present-readback`（`tests/present_readback.cpp`） | pure | needs 谓词的接线（`--dump-frame` / freeze / frameStats / renderer 路径） | 哪些消费者让 `want_guest` 为真 |
| `gpu-raster-gpu`（`--gpu`，加 `--render-thread` 臂） | pure 注册 / 无 GPU SKIP 77 | 真后端 + worker 的像素等价（离屏 target 读回） | 像素逐字节相同（同输入两臂） |
| `gpu-direct-present`（`tests/gpu_direct_present.cpp`） | pure 注册 / 无窗口 SKIP 77 | 窗口 claim + 连续两帧 + `setCaptureForTest`→`readbackPixel` **同帧可见** | 两帧像素不同、capture == 本帧（抓"窗口慢一帧"） |
| `gpu-batch-barrier`（`--gpu`） | pure 注册 / SKIP 77 | 真后端 Clear / LockRect / 换 target 的屏障 | 像素块与队列空 |
| `d3d9-pipeline-gpu` | pure 注册 / SKIP 77 | RT 切换 + 读回路径（同步点 #10） | 旧 target 像素 |
| `aot-window-profile` / `aot-window-report-text` | pure | 只有当 Phase 1 改 `PresentBreakdown` 时才跑（改字段不动文本则文本金样不受影响） | 闭式与行数 |
| `tools/test/aot-boundary-shape.test.mjs` | `.mjs` | 主循环边界纯净（本设计**不碰** `aot_run.cpp` 的循环体） | 禁用词 0 命中 |

- `--present headless` 覆盖：**覆盖**。`SdlWindow::init` 即使 headless 也建 device + target（`run_app.cpp` 的
  `raster_gpu=true`），只是不 `setSink` ⇒ 用它做"无窗口的 worker 臂"（`gpu-raster-gpu` 不需要窗口）。
- `.mjs`：**不需要新增**；本设计不加新守卫（§10 三问都不满足：改坏是"慢"不是"用户可见的错"，且不会静默）。
- ⛔ 不许用测试断言"当前 ms / 当前 insns"；A/B 的数字只进文档，不进 test。

---

## 7. 风险登记（含"静默旧帧"类失效）

| # | 风险 | 症状 | 检出 / 缓解 |
|---|---|---|---|
| R1 | **跨线程提交顺序不成立** | 窗口/读回拿到上一帧（静默旧帧） | `gpu-direct-present` 连续两帧 + `captureForTest` 同帧断言；`LIFT_GPU_SUBMITS` 的 `submits` 顺序；最小实验 |
| R2 | **device 级并发未被 SDL 保证** | 驱动层不稳 / 偶发崩（无测试症状） | Phase 1b 前的两线程实验（≥10 min）；失败 ⇒ **不落地** |
| R3 | **drain 漏点**（7 处同形屏障任一改成"不等"） | 静默旧帧 / 旧纹理（`present_readback.cpp` 只守接线） | 单一 `rasterSyncToGuest` 入口；每个读点后 debug 断言 `!hasUndrainedOps()` |
| R4 | **fence / submitLock 互堵** | worker 等待时主线程 Present 变慢 | 协议禁止 worker 等 fence；worker 只在主线程 drain 时活动 |
| R5 | **元数据竞争**（`g_stats` / 覆盖账本 / `evictTextures`） | 计数错 / 悬垂纹理句柄 | 全部主线程 + drain 时回放；evict 只在 drain 后 |
| R6 | **一次 shim 多次 Present / 一帧多帧** | `frame-ms` 区间 / 窗口 profile 错位 | drain 按每次 Present 做；`logPresentedFrames` 的多帧分支不动 |
| R7 | **收尾顺序** | 销毁 device/窗口时 worker 还在录（use-after-free） | `SdlWindow::shutdown` 第一句 `rasterStopAsync()`（abort + join），再 detach → destroy → device → window → `SDL_Quit` |
| R8 | **2 核 / 带宽竞争** | 预加工抢带宽，guest 反而变慢 | 只在目标机器 A/B；<5% 或反向 ⇒ 回滚 |
| R9 | **读数被结构污染** | `readback_ns` 把 drain 等待算进去，看起来"读回变慢" | Phase 1 可加 `PresentBreakdown::render_submit_wait_ns`（纯字段，不改文本） |
| R10 | **缺省档被改变** | 不开 env 也起线程 / 多打一行 | `LIFT_RENDER_THREAD=0` 时**不建线程**、不解析、不打行；`gpu-direct-present` + 一次 headless run 对照 stdout |

**静默类失效的兜底（本设计的保险丝）**：`HeadlessPresenter::present` 的 `guest_pixels_materialized` 闸门
（`--dump-frame` / freeze 拒写未回读的帧）**保留不动**；它是跨线程后唯一把"静默旧帧"变成 `dumpFailures=` /
一次 warn 的机制（`present.cpp` 的 `noteDumpFailure` / `noteFreezeFailure`）。

---

## 8. 不做什么（明确边界）

1. ⛔ 不搬窗口 / swapchain / `SDL_RenderPresent` / `SDL_UpdateTexture` / `SDL_RenderReadPixels` / `SDL_PumpEvents`
   （SDL 3.4.18 硬约束，`sdl-threading.md` §2/§3）。⇒ 拆单 a（Present-only）仍然不可行。
2. ⛔ 不做 1 帧呈现延迟（§1.3）：改 frame↔screen 的对应，换不到 swapchain 等待。
3. ⛔ 不把 GPU 对象**创建**搬到渲染线程（失败必须同步可见，`rasterQueue` false ⇒ 回退 CPU）。
4. ⛔ 不搬 guest 内存访问（`rasterSyncFromGuest` / `rasterSyncToGuest` 的最后 memcpy / `directUploadGuest` /
   dump / freeze / frameStats 的 CPU 侧）。
5. ⛔ 不搬叠层 / 字体 / QJS / 窗口 / 事件 / 输入 / 光标 / 消息框。
6. ⛔ 不让渲染线程 `pump` 事件、不碰 `WindowManager`、不取 `GuestToken`。
7. ⛔ 不新增 CLI flag、不改 `--help`、不改缺省 stdout / 帧内容 / stop 点 / arena 三元组 / table misses。
8. ⛔ 不加 watchdog / 超时去改停机语义（设备丢失与卡死的处置与今天相同：submit 失败照旧记账；卡死与今天的 GPU 卡死同类）。
9. ⛔ 不动第 2 条（`counters.md` 已判已满足，0 行代码）；第 3 条（`sample`）不在本轮，只写"怎么验 + 替代"
   （见 `context.md`：等用户单独放行，`sample` 在 win32 上可能不可用时用 `--profile` 的 `frame-ms` + `boundary/iter`
   + `shim` 桶对账 `836 ms / 10.4% wall` upper bound【需求单读数：8 s 窗口的 lift+boundary；`counters.md` §4.2
   已核为 `222.264+613.684` 的算术和，不是独立测量】，⛔ 不拿 6 个转场窗口冒充 8 s 窗口）。

---

## 9. 设计复审问题（另一个 agent 应该挑战的点）

1. **"worker submit 返回 ⇒ 主线程 swapchain 提交在它之后 ⇒ 执行顺序正确"这条链在 D3D12 后端成立吗？**
   若 SDL 的 copy/graphics 队列分流（`d3d12` 的 `submitLock` / `frameCounter`），读回 CB 的 fence 是否覆盖 worker 的
   render CB？需要读 `SDL_gpu_d3d12.c` 的 `D3D12_INTERNAL_Submit` 与队列选择（`sdl-threading.md` 待核 #5）。
2. **`deviceMu()` 串行"单次调用"是否足以构成可交付的安全边界？** 还是只是把竞态窗口缩小？若不能，Phase 1b 的实验
   判据要怎么才算可判（失败模式是驱动不稳而非测试红）。
3. **预加工真的能在 Present 前跑完吗？** 需要 Phase 0 的 `tail_prep/prep` 实测；如果 draw 集中在帧尾（`D3DXSprite::End`
   之后），worker 只能"跟跑"，收益接近 0。
4. **一帧多次 Present（`logPresentedFrames` 的 `n == logged_frames + K` 分支）在 drain-per-Present 下是否仍逐字一致？**
   以及 `--max-frames` 在"Present 内部置停"时的最后一帧是否会因为 drain 顺序改变。
5. **`rasterQueuedDraws()` / `rasterDirty()` 的"主线程计数"是否可能在一处漏清**（尤其失败重试、`abort`、一次 shim 多次
   drain）⇒ 会退化成"永远脏"（每帧整幅上传，静默变慢而不是错）。
6. **强制同步的集合是否完备**：`LIFT_GPU_FF_TEX` / `LIFT_GPU_DEPTH_TRACE` / `frameStats` / `--dump-frame` /
   `--present-screenshot` / `captureForTest` / 控制层截图 —— 漏一个 = 读数错（不是像素错），测不出来。

---

## 10. 交接给实现者（自包含）

**先读（按序）**：`context.md` → `render-path.md` §0/§1/§2/§3/§5.1 → `sdl-threading.md` §1/§2/§3.3/§3.4/§3.5/§4 →
本文 §1/§3/§4 → `src/host/gpu_raster.h` 文件头 → `src/win32-obj/d3d9_gpu.cpp` 文件头（M0/M0.1 的让出政策）→
`src/host/present.cpp::present` → `src/win32-obj/d3d9.cpp::present` / `clear` / `lockRect` / `lockBackBuffer` /
`getRenderTargetData` / `updateSurface` / `copySurfaceRect` → `src/aot/aot_run.cpp` 的 `for(;;)` 与 `logPresentedFrames`。

**先改哪个符号**：Phase 0 只有一个落点 —— `SdlGpuRaster::rasterFlush`（在"顶点 NDC + 两次 memcpy"与"录制/提交"
两块各包一对 `steady_clock`）＋ `SdlGpuRaster::directPresent`（包 `SDL_WaitAndAcquireGPUSwapchainTexture`）＋
`SdlGpuRaster::downloadInto`（包 `SDL_WaitForGPUFences`），读数经 `gpuRasterTimings()` 从 `AotHost::printRunSummary`
打一行。**不要**先改 `d3d9.cpp` 的 7 处屏障、不要先起线程。

**第一刀做到哪停**：`LIFT_RENDER_PROF=1` 能在一处 headless run 与一处 window-hidden run 各打出一行
`[gpu-timing]`，且 `LIFT_RENDER_PROF` 不设时 stdout / 像素逐字不变；然后**停**，把 `prep/wall` 与
`tail_prep/prep` 写回需求单讨论。**任一 go 条件不满足 ⇒ 报"不落地"，不要进 Phase 1。**
若进 Phase 1：先做 §3.4 的两线程最小实验，再做 Phase 1a（形状，判据 = 不变），最后才做 Phase 1b（唯一可能赚钱的切片）。
