# AOT 效率收尾：渲染线程化 + 窗口级派发读数

- id: REQ-01M9G4P5HTZKBNAWW5BD21F9HC
- type: req
- status: dropped
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- dropped_reason: flush 分布测量显示每帧仅 1 个非空 flush、提交末尾 pos=0.97（≥0.9 占 99%），Present 前无可重叠窗口；旧 A/B 也 <5%（thread +5.55% / pipeline −1.19%）；产品代码已回退 HEAD、probe/槽环拆除。
- tags: [emulator-lift, aot, performance]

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

## 2026-12-11 最终裁决：不落地（flush 分布测量）

- **render-thread b 不落地**。测量（HEAD `ea0107a2`，macOS arm64 RelWithDebInfo，2 次 run，无 `--profile`）：
  field 每帧只有 **1 个非空 `rasterFlush`**，含该帧 **100% draws**；flush 入口 pos 中位 **.73**、
  自身耗时中位 **11.6 ms**，所以提交末尾 pos 中位 **.97**、`≥0.9` 占 **98.9–99.5%**。
  `rasterPrepare` 99.997% 同 target early-return，steady field **0 次**换 target。
  ⇒ Present 前没有可重叠的帧内窗口；“Present 才 commit”与“帧内增量 commit”都没有可预见空间。
- 旧方向 A/B 也负：thread（PIPELINE=0）25.060→26.450 ms（**+5.55%**，3/3 同向更慢）；
  pipeline 24.761 ms（**−1.19%**，方向 2/3）。⇒ 按判据回滚。
- 处置：旧实现（Present-commit / 槽环 / N−1 / `LIFT_RENDER_PIPELINE`）与 probe 已拆除，产品代码回到 HEAD；
  证据留在 `.tmp/render-thread/{flush-dist,verify-final,probe-evidence}.md`（不入库）。
- 第 2 条 window counters **仍为已满足（0 行代码）**；第 3 条 `sample` 仍 **win32 不可用**（替代口径见前文）。

## 未做

- render-thread b：不落地（见上）。重开条件 = 出现“draws 不再集中在 Present 前”的帧形状
  （当前 SAVE23 每帧只有 1 个非空 flush，提交末尾 pos ~.97）；否则任何 commit 位置都没有可重叠窗口。
- `sample` / win32 D3D12 validation / `wpr` 真实拆分：未做（win32 后补）。
- 尖峰主项（`GetSurfaceLevel` / `Surface9::Release` / GDI 字体 shim）的归属：属 `shim 层 · 图形侧`；
  本轮机器状态劣化（同帧比 click-spike 慢 2.2–2.6×、`GetSurfaceLevel` ≈410 µs/次），先要干净机器复核。
