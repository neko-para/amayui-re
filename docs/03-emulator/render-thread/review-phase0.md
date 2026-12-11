> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**对 `bbbe4d18` 的独立变更复审**：通过；仅注释 / 报告口径需改，已改。
# Phase 0 复审 · render-thread b 只读计时切片

> 对象：dev `E:\Projects\amayui-re-dev` 的 4 文件未提交改动（HEAD `00997fff`，280+/23-）。
> 只读复审；原始输出在 `.tmp/aot-efficiency/review/`。未改实现、未 commit、未碰 `out-user/`、未按名字杀进程、未跑全量。

## 裁决
**需修改（仅注释/报告口径）**：代码、构建、6 条具名用例、缺省档固定行、读数复核都通过；唯一必须补的是
`gpu_raster.h` 的 `record_ns` 注释没写明它包含 `GuestToken::YieldGuard` 的让出/取回等待（墙钟，不是纯 CPU 录制）。
## diff 复审
### `src/host/gpu_raster.h`
- 只新增 `GpuRasterTimings`（11 个 `uint64_t`）+ `gpuRasterTimings()`；无行为改动。
- 11 格都有口径注释；`flushes` 含空队列早退、`frames` 是 `directPresent` 调用次数，与代码一致。
- **问题**：`:544`（`:559` 同）只写 "CB acquire + 录 copy/render pass + submit"，没写 acquire/submit 两处
  `GuestToken::YieldGuard` 的让出/取回等待；`record` 因此是墙钟，不是纯 CPU 录制。
### `src/win32-obj/d3d9_gpu.cpp`
- **缺省语义未变**：改动都是 `prof ? … : 0`、`GpuProfSpan(enabled=false)` 空操作、`SDL_MapGPU…` 返回值先存局部再判；
  控制流/调用顺序/错误文案未变；`git diff --check` 干净。
- **范围与注释一致**（逐点核过源码）：
  - `prep`：纹理段只包 `for_each_upload` 的 staging→TB memcpy；顶点段从 `prof_vertex_prep_start_ns` 到
    `SDL_UnmapGPUTransferBuffer(vtx_tb)` 之前，只含视口换算 + 逐顶点写 TB；create/map/unmap 不在内。
  - `record`：span 在 `cmd` 之前声明、`stop()` 在成功 submit 之后清理之前；**包含** acquire/submit 两块的
    `GuestToken::YieldGuard`（guard 构造在 span 外、析构在 span 内 ⇒ 让出/取回等待都算）；不含 release_tbs/记账/探针/清队列。
  - `swap_wait`/`present_submit`/`readback_wait`：Span 在 `YieldGuard` **之后**构造、guard 析构**之前**结束 ⇒ 只包
    SDL 调用/等待本身，**不含**令牌取回等待（与 `record` 不同口径）。
  - `tb`：`rasterFlush` 的 tex/vtx TB 6 句 + `downloadInto` 下载 TB 3 句（create/map/unmap），不含 release；
    `readback_copy`：fence 后逐行 memcpy + alpha 归一化，不含 map/unmap。
  - `frames`：`directPresent` 入口 `++`，含 `rasterFlush` 失败 / `!directActive()` / target 未准备 / swapchain
    失败 / 零尺寸所有出口；`flushes`：`rasterFlush` 入口 `++`，含空队列早退。
- **失败出口**：`GpuProfSpan` 是 RAII，析构必 stop，`stop()` 置 `on=false` ⇒ 显式 stop 后不会重复累加。唯一细节：
  `cmd == nullptr` 的 acquire 失败臂靠析构 stop，析构在 `release_tbs()` 之后 ⇒ 该错误臂的 `record` 含清理
  （成功/提交失败臂是显式 stop 在清理前）；量级可忽略，见"观察"。
- `enqueue_ns`：只在 `rasterQueue`/`rasterQueueEffect` 的 `if (renderProfEnabled())` 里写；关档保持 0。
  `g_timings` 全部写点都在 `if (prof)` 或 Span 内（逐点 grep 核过）。

### `src/win32-obj/present_sdl.cpp`
- 只改 renderer 回退：`SDL_UpdateTexture`/`SDL_RenderPresent` 各包一个 `RenderProfSpan`，累加进 `renderer_present_ns`；
  直出路径先 return，不重复计。
- 缺省语义不变：`SDL_UpdateTexture` 返回值先存 `bool` 再判，等价；`SDL_RenderPresent` 仍在 `YieldGuard` 内。
  Span 在 `SDL_RenderPresent` 的 guard 内构造/析构 ⇒ 不含取回等待。

### `src/aot/aot_host.cpp`
- `printRunSummary` 在 `printProfile` 后、`printSlowFrames` 前，仅 `LIFT_RENDER_PROF` 存在且非空时读一次并打一行；
  缺省档不调用、不输出。`printRunSummary` 每次 run 只调一次（`run_app.cpp:2376`）⇒ 一次 run 一行、不周期。

## 构建与用例
```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
cmake --build --preset windows-x64     # 最后一行：[464/464] Linking CXX executable tests\lift-cli-aot-flags.exe · exit 0（只跑一次，串行）
ctest --test-dir out -R "^(gpu-raster|gpu-raster-gpu|gpu-direct-present|gpu-batch-order|gpu-batch-barrier|present-readback)$" --output-on-failure
```
| 用例 | 结果 |
|---|---|
| `gpu-raster` | Passed 0.85 s |
| `gpu-raster-gpu` | Passed 0.89 s |
| `gpu-direct-present` | Passed 0.87 s |
| `gpu-batch-order` | Passed 0.19 s |
| `gpu-batch-barrier` | Passed 5.12 s |
| `present-readback` | Passed 0.13 s |

`100% tests passed, 0 tests failed out of 6`；无 SKIP。另 `LIFT_RENDER_PROF=1` 重跑 `gpu-raster-gpu` /
`gpu-direct-present` / `gpu-batch-barrier` ⇒ **3/3 Passed**（0.63 / 0.76 / 5.14 s），prof 分支在真后端/直出不崩。

## 缺省档不变
命令（cwd `apps\emulator-lift`；私有 appdata = `.tmp\aot-efficiency\review\appdata`，每次跑前从 `measure-phase0\appdata` 重置；
任务 flags 之外沿用实现报告 §5.3 的 `--exe`/`--game-dir`，避免探测旧仓）：
`out\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata <上面> --present headless --skip-logo --audio off --log-level info --max-frames 10 --plugin scenario-save23-field`
（`scenario-save23-field` 不调 `mountScriptFiles`，未需要 `plugin-bins/`；dev `out/` 没放东西。）

- 不设 env：exit **0**，stdout **66** 行，`frames    : 10`，stderr `[gpu-timing]` **0** 行。
- 设 `LIFT_RENDER_PROF=1`：exit **0**，stdout **67** 行，`frames    : 10`，stderr 0；唯一新增行：
  `[gpu-timing] prep=7996us tail_prep=159us record=14972us tb=19372us swap_wait=0us present_submit=0us readback_wait=24us readback_copy=388us renderer_present=0us flushes=20 frames=0`
- **逐行 diff（诚实结论）**：`Compare-Object -SyncWindow 100` 原始差 **11 行** = 5 个 run 级计数器各一对
  （`probe`/`insns`/`dispatch`/`table`/`shim-import`，共 10 行）+ **1 行** `[gpu-timing]`。这 5 个在**两次都不设 env**
  的对照里同样变（off1 vs off2：10 行；off1 vs 基线 `00997fff`：66 vs 66 行，同样只有这 5 个变、**无新增固定行**）。
- 剔除这 5 个计数器后：off1 vs off2 = 59/59 **完全相同**；off1 vs 基线 = 59/59 **完全相同**；off1 vs on1 = 59 vs 60，
  **只多 `[gpu-timing]` 这一行**；去掉它后 59/59 相同。
⇒ **判定**：env 没引起任何固定行变化或新增行（除 `[gpu-timing]`）；字面"其余逐行相同"在原始 stdout 上不成立，
  原因是 `insns`/`probe` 等 run 级计数器本来就有 ~0.2–0.9% 抖动，不是本次改动引起的；impl 报告 §5.3 的
  "只多这一行"只是行数结论，见"必须改"第 2 条。

## 读数复核
**能复核。**
- `run1.out:298`/`run2.out:549` 的 `[gpu-timing]` 与 `measure-phase0/README.md` §2.1 两行逐字相同；stderr 0 次。
- `run1.out` 的 `frame-ms: n=` 数据行 **175**（与 `frames=175` 一致）；174 个帧间隔 Δt 中位 **20.657 ms**、
  p90 **61.122**、max **5,591.565**、sum **21,957.2 ms**，与 README §3.1 一致。
- `run1`：prep **26.339 ms** / wall **26,037.4 ms** = **0.10116%**；`run2`：**23.096 / 92,007.6 = 0.02510%**；
  `record/prep` = **22.07×**；`tail_prep/prep` = **4.6965%**；与 README §0/§2.2/§3.4 一致。
- 对应性：measured `bin/phase0` 的 `amayui-cli.map`/`amayui-core.map` 与本次重建 `out/` 同名 map **逐行相同**
  （仅 `Timestamp is …` 行不同；cli 538 行、core 54295 行，diff 各 2）；baseline map 无 `GpuRasterTimings`、phase0/out 各 2 处 ⇒ 基线确为未改档，README 读数对应这份 4 文件 diff 的构建。

## 必须改的点
1. **`src/host/gpu_raster.h:544`/`:559`（以及照抄它的 `measure-phase0/README.md` §2.1）**：补明 `record` 包含
   acquire/submit 两处 `GuestToken::YieldGuard` 的让出/取回等待 ⇒ 墙钟，不是纯 CPU 录制。建议：`= rasterFlush 里
   CB acquire + 录 copy/render pass + submit（含 acquire/submit 两处 YieldGuard 的让出/取回等待；墙钟）`；
   `d3d9_gpu.cpp:1445` 的局部注释同样补一句。
2. **`impl-phase0.md` §5.3 的 "stdout 行数 67 vs 66（只多这一行）"**：这只是行数；内容级 diff 还有 5 个 run 级
   计数器在变。建议改成"剔除 run 级计数器（probe/insns/dispatch/table/shim-import）后，唯一差异是 1 行
   `[gpu-timing]`；两次都不设 env 的对照也同样变这 5 行"，否则父级按"逐字 diff"抽检会得到不同结论。
## 观察（不阻塞）
- `record` 含两处令牌让出/取回等待；`swap_wait`/`present_submit`/`readback_wait` **不含**（Span 在 YieldGuard 之后
  构造、之前析构）⇒ 同一份读数里两种口径并存；九格相加不等于"Present 总墙钟"。
- `record` 的 acquire 失败臂由 RAII 析构在 `release_tbs()` 之后 stop ⇒ 该错误臂含清理；成功/提交失败臂不含。
  错误路径，量级可忽略，但"清理不属于 record"在该臂不严格。
- `frames` 是 `directPresent` 调用次数（含失败/零尺寸/未 direct），不是"成功呈现次数"；正常 run 两者相等（175/199），
  但把 `record/frames` 当"每帧录制"时要记住分母定义。
- `prep` 不含 `ensureTexture` 的 guest→staging 拷贝（Phase 1b 会搬那块）⇒ `prep/wall` 是"可搬 CPU 预加工"的下界，
  不是全量。
- `tb` 同时含上传 TB 与 `downloadInto` 下载 TB（create/map/unmap，create 也计），不是纯"上传 prep"；`tail_prep`
  是顶点数加权的估计，`prof_drain_start_ns` 取 `rasterFlush` 入口；又因 `tail_prep` 是 `prep` 的子集，README §2.2
  的九格"互不重叠"不严格（多算 ~1.2 ms，不影响判据）。
- `measure-phase0/README.md` §2.1 的 `record` 定义没写 YieldGuard（impl 报告 §2.1 写了）；若父级用 `record` 论证
  Phase 1c，先补这条 caveat。
- `LIFT_RENDER_PROF=0` 仍会开启（口径 = env 存在且非空，与 `gpuTraceEnabled` 同形）；与 design §5 的 `0/1`
  表述不完全一致，只影响人读。
- `[gpu-timing]` 是 run 级累加，不能归因单帧/尖峰帧（README §3.3/§5.4 已写明）；headless 的 `frames=0` 正常。

## 卫生
- `git -C dev status --porcelain`：仅这 4 个 `M`；`git -C main status --porcelain`：空；两树 HEAD 都是 `00997fff`，无新 commit。
- `git -C dev diff --name-only` 全在 `apps/emulator-lift/src/**`；无 `tests/`/`docs/`/`data/`/`CMakeLists`/`--help` 改动；无未跟踪文件。
- 除任务要求的 dev `out/` 构建外，只写了 `.tmp/aot-efficiency/review-phase0.md` 与 `.tmp/aot-efficiency/review/**` 副本；未 commit、未碰 `out-user/`、未按名字杀进程、未跑全量。
