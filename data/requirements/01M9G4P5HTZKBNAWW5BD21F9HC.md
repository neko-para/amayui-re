# AOT 效率收尾：渲染线程化 + 窗口级派发读数

- id: REQ-01M9G4P5HTZKBNAWW5BD21F9HC
- type: req
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, aot, performance]

# AOT 效率收尾：渲染线程化 + 窗口级派发读数

## 收什么

1. **render-thread b**：把全部渲染（D3D9/DDraw 命令编码、rasterFlush、Present）搬到渲染线程，
   用**跨帧流水线**让主线程只提交、不等本帧完成；测量模式允许强制同步/回读。先设计再实现。
2. **window-level dispatch counters**：在窗口 profile 的 begin/end 上直接记派发数 / trampoline
   区间数（约 15 行），让“派发/蹦床成本”不再只靠采样估计。
3. **`sample <pid> 8 1` lift split**：在独占机器上用 `sample` 取一次真实 lift/guest 拆分，
   与现有 upper bound 对账，写进 `docs/03-emulator/` 与单内。

## 边界

- **Present-only 拆分不可行**：SDL_GPU 的 command buffer / swapchain 是线程亲和的，acquire/present
  必须在窗口线程；只能做“全渲染线程 + 跨帧流水线”（b），不是把 Present 单独丢给另一个线程（a）。
- ⛔ 不改 guest 可见语义；渲染线程化不得改帧内容、stop 点、arena 三元组或 table misses。
- 墙钟只在**独占机器、RelWithDebInfo、交错 A/B ≥3 对、取中位**时作判据；`insns` 不作判据。
- 测量模式（`--dump-frame` / freeze / screenshot / hash 已删）可以强制同步/回读，不要求与正常档同速。

## 判据

- render-thread b：语义指纹 `exit + frames + stop @ EA + arena 三元组 + table misses` 与改动前逐位相同；
  A/B 至少 3 对，报告第二尖峰帧与 8 s 窗口墙钟；若没有 ≥5% 的稳定收益则不落地（回滚）。
- window counters：窗口 begin/end 输出可读的 dispatch 计数；一次真 run 能复现；用于替换
  `lift-profile-split` 的“200–400 ms 派发/蹦床”估计。
- `sample`：读数落 `docs/03-emulator/`（命令 + 日期 + 口径），并与 `836 ms / 10.4% wall` 的
  upper bound 对账；若 `sample` 与开关读数矛盾，先查口径再改代码。

## 2026-12-10 起点读数

- SAVE23 第二尖峰帧：202.7 M insns / 217,865 次 AGE 派发；`DRAWCHP:585` 19.52 ms / 3 次；
  `DRAWMINIMAP:519` 14.58 ms / 602 次；Present 11.05 ms/帧；`SetRenderState` 0.0762 µs/次。
- 8 s window：`--profile` 档 boundary 200.208 ms / lift 575.710 ms（share 25.8%）；
  no-profile 档 boundary 222.264 / lift 613.684（share 26.6%）；纯 guest ≈63 ms。
- render-thread b 估计：第二尖峰 27 → 17–19 ms（−30~40%），8 s window 5–15%；
  Present-only（a）按 SDL_GPU 文档不可行。
- `lift-profile-split` upper bound：8 s 的 lift+boundary = 836.0 ms（10.4% wall）；
  dispatch/trampoline 200–400 ms、helpers 95–120 ms（估计，待 counters/`sample` 替换）。
## 2026-12-11 设计与实测（裁决与订正）

**第 1 条 render-thread b：继续设计与实现（第一版收窄设计作废）**。订正依据 = 普通帧实测 + 需求 b 的原文
（见 `docs/03-emulator/aot-render-thread-evaluation.md` §0.1）：
- 需求 b 要的是“主线程只提交、不等本帧完成”；尖峰帧的 guest 侧（`GetSurfaceLevel`/GDI 字体）与本条**不冲突**。
- 普通帧（2.6–2.95 M insns）：窗口臂 **70.088 ms** vs headless **50.816 ms**（+19.3 ms/帧）；
  `Present` shim **16.100 vs 8.181 ms** ⇒ 呈现链 / flush / 上传是普通帧的主要优化面。
- Phase 0 只量了 `prep`（NDC + staging memcpy）：`prep/run_wall` 0.101% / 0.025% —— 那只是**一小段**；
  `record` 3.32 ms/帧、`tb` 1.12 ms/帧、`swap_wait+present_submit` ~0.63 ms/帧（Present 的窗口侧不贵）。
  run 级总墙钟被 4 个尖峰帧（5.57 s / 26.0 s）稀释，不能用来判“普通帧能省多少”。
- 继续的拓扑：**渲染线程拥有 GPU 设备与命令流**（窗口 / swapchain / 事件仍主线程），主线程提交后继续 guest；
  Present 做 acquire / blit / submit，按跨帧流水线呈现已完成的上一帧；测量 / 截图 / dump / freeze / readback / 退出强制同步。
  A/B 判据 = **普通帧与 8 s 窗口**（不是尖峰帧），语义指纹逐位相同 + 呈现延迟的显式口径。
- 保留 env 门控的 `LIFT_RENDER_PROF` 一行 `[gpu-timing]` 作读数工具（缺省零输出、不改语义）；设计与证据底稿见 `docs/03-emulator/render-thread/README.md`。

**第 2 条 window counters：已满足（0 行代码）**。`dispatch_window_calls` / `iter` / `lift_dyn` 早于本单
（`005a02bd` / `232bb4bc`）；一次真 run（FELLOW）6/6 窗口三样都可读、闭式成立、`C ≤ iter`。
窗口 `boundary` = 50.7–65.2 ms / 0.7–0.9% wall，`19.9–25.7 ns/iter` ⇒ 用它替换“200–400 ms 派发/蹦床”估计。

**第 3 条 `sample`：win32 不可用**。`Get-Command sample` 不存在（macOS 工具）；本机有
`wpr` / `logman` / `typeperf` / `tracerpt`。`wpr` 的 CPU 采样需管理员 + WPA 符号解析，未执行。
`836 ms / 10.4% wall` 是起点读数 `222.264 + 613.684` 的算术和，不是独立读数；那条 8 s 窗口配方未入库，
不可逐字复现。替代口径 = 窗口 `boundary` / `boundary/iter` + `--profile` 的 lift/guest 桶。

## 未做

- `sample`（或 win32 的 `wpr` / mac 的同名工具）的一次真实 lift/guest 拆分与 836 ms 对账；
  需用户裁决用哪台机器（win32 需管理员；mac 需另建）。
- render-thread b 的全渲染线程实现（渲染线程拥有 GPU 设备/命令流 + 跨帧流水线 + 强制同步）；第一版
  “只搬预加工”的收窄设计作废；A/B 判据落在普通帧与 8 s 窗口（见文档 §0.1）。
- 尖峰主项（`GetSurfaceLevel` / `Surface9::Release` / GDI 字体 shim）的归属：属 `shim 层 · 图形侧`；
  本轮机器状态劣化（同帧比 click-spike 慢 2.2–2.6×、`GetSurfaceLevel` ≈410 µs/次），先要干净机器复核。
