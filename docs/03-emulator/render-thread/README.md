# AOT 渲染线程化（render-thread b）· 设计/普查/实现记录

> 服务需求单 `REQ-01M9G4P5HTZKBNAWW5BD21F9HC` 第 1 条。**本目录是 2026-12-11 产出的入库版**：
> 后续设计/实现直接从这里读，⛔ 不要重新做渲染路径普查、SDL 线程取证或 Phase 0 插桩。
> 原始运行日志、`runN` 输出、SDL 源码解包在本地 `.tmp`（gitignored）；正文的读数与命令都能重建。
> 裁决与最终读数在 **`../aot-render-thread-evaluation.md`**；本目录是它的证据与设计底稿。

## 读的顺序（先看这个）

1. **`../aot-render-thread-evaluation.md`** —— 结论、实测、订正（§0.1）、口径。
2. `sdl-threading.md` —— SDL 3.4.18 的线程硬约束（换 SDL 版本要重核）。
3. `render-path.md` —— 渲染入口 / **18 条同步点** / GPU 句柄归属 / 候选切法。
4. `design-v1.md` —— v1 收窄设计：命令协议、逐条同步点落地、GPU 对象创建归属、失败/收尾、测试、分阶段。
   **拓扑（只搬纯 CPU 预加工）已作废**；但其中的 SDL 事实、同步点表、协议与实验设计可复用。
5. `design-review-v1.md` —— 独立复审：D3D12 提交顺序取证、`deviceMu` 边界、Phase 0 缺的计时点。
6. `counters.md` —— 第 2 条（窗口计数）的审计：**已满足，0 行代码**；含 `lift-profile-split` / 836 ms 的出处考。
7. `measure-baseline.md` / `measure-phase0.md` —— 2026-12-11 两次真 run 的命令与读数。
8. `impl-phase0.md` / `review-phase0.md` —— 已落地的 Phase 0（`LIFT_RENDER_PROF`）及其复审。
9. `flush-dist.md` —— **最终裁决的证据**：每帧 1 个非空 `rasterFlush`、提交末尾 pos≈.97；
   Present 前没有可重叠窗口。详见 `../aot-render-thread-evaluation.md` §8。

## 当前状态（2026-12-11，勿重做）

- **第 1 条：最终裁决 = 不落地**。flush 分布测量（`flush-dist.md`）显示每帧只有 1 个非空 flush、含 100% draws，
  提交末尾 pos 中位 **.97**（`≥0.9` 占 98.9–99.5%）⇒ Present 前没有可重叠的帧内/跨帧窗口；旧方向 A/B 也 <5%
  （thread **+5.55%**、pipeline **−1.19%**）。产品代码已回退 HEAD，probe / 槽环 / `LIFT_RENDER_PIPELINE` 已拆除。
  需求单 `REQ-01M9G4P5HTZKBNAWW5BD21F9HC` = **dropped**。⛔ 不要再按本目录继续实现。
- **历史驱动读数（已否定）**：普通帧（2.6–2.95 M insns）窗口臂 **70.088 ms** vs headless **50.816 ms**
  （+19.3 ms/帧）；`Present` shim **16.100 vs 8.181 ms**；Phase 0 的 `record` ≈3.32 ms/帧、`tb` ≈1.12 ms/帧、
  `swap_wait+present_submit` ≈0.63 ms/帧。**不要**再用 run 级总墙钟（被 4 个尖峰帧稀释）判 5%。
- **第 2 条**：`dispatch_window_calls` / `iter` / `lift_dyn` 已存在；6/6 窗口可读，闭式成立；
  `boundary` 50.7–65.2 ms / 0.7–0.9% wall、19.9–25.7 ns/iter。
- **第 3 条**：`sample` 在 win32 不存在；有 `wpr`/`logman`/`typeperf`/`tracerpt`（`wpr` 需管理员）。
  `836 ms / 10.4% wall` 是起点读数 `222.264 + 613.684` 的算术和，配方未入库、不可逐字复现。

## 复用清单（后续设计的输入，别重做）

- **SDL 硬约束**：`SDL_Init(VIDEO)` / 窗口 / 事件泵在主线程；`SDL_ClaimWindowForGPUDevice` 与 swapchain
  acquire 在建窗线程；一条 command buffer 只在获取它的线程 record/submit/cancel。引用见 `sdl-threading.md`。
- **18 条同步点**与 7 个 guest 读点：`render-path.md` §2；v1 的逐条落地表在 `design-v1.md` §3.2。
- **D3D12 提交顺序**：单 `DIRECT` 队列 + `submitLock`；worker submit 返回后主线程再 submit ⇒ 执行在后；
  读回 fence 覆盖更早的 render CB —— 这是**后端源码事实**，不是 SDL 合同（换后端/版本重核）。
- **设备级并发**：SDL 没有 threadsafety 文字；v1 的 `deviceMu()` 只串行单次调用，不是安全边界。
  全渲染线程实现在动 Phase 1 之前必须先做**两线程最小实验**（主线程建纹理/pipeline + worker 录/交，
  D3D12 上 ≥10 min；判据 = 像素 hash 相同 / 无 validation ERROR / 无 `DEVICE_REMOVED`）。
- **Phase 0 读数工具**：`LIFT_RENDER_PROF=1` ⇒ 一行 `[gpu-timing]`；`GpuRasterTimings` 的口径见
  `impl-phase0.md` 与 `apps/emulator-lift/src/host/gpu_raster.h`。**已实现**，不要再重复插桩。

## 怎么查

```bash
# 本目录的文件面（有哪些、多大）
ls docs/03-emulator/render-thread/
# 结论与订正
sed -n '1,80p' docs/03-emulator/aot-render-thread-evaluation.md
# 需求单
pnpm tools requirements show REQ-01M9G4P5HTZKBNAWW5BD21F9HC
```
