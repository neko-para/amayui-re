# AOT 效率：shim 对象缓存候选（GetSurfaceLevel/Surface9::Release · GDI 字体）

- id: REQ-01M9HGNCCRHNT3VVVETPKAQ25D
- type: req
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, perf, shim, aot]

## 收什么

把 2026-12-11 手动测试里**调用次数高、单次成本正常但累计可观**的两类 shim 对象做成可缓存 / 可复用，
削掉 AOT 墙钟里的对象创建、查表与引用计数税（不改 guest 可见语义）：

1. **D3D9 surface 包装**：`IDirect3DTexture9::GetSurfaceLevel` ↔ `IDirect3DSurface9::Release`
   同 `(texture, level)` 的高频取 / 放。
2. **GDI 字体对象**：`CreateFontIndirectA` / `DeleteObject` / `SelectObject` / `GetCurrentObject`
   的高频建 / 删 / 选。

## 观测（2026-12-11 手动 run，HEAD `507C…09F2`，SAVE23 + 4 插件，window-hidden，247 帧 / 23.1 s）

- `GetSurfaceLevel`：单帧 502–1204 次，14.5–15.4 µs/次；`Surface9::Release` 次数 1:1，10.7–11.5 µs/次。
- GDI：`CreateFontIndirectA` 137–2584 次/帧（10–48 µs/次）；`DeleteObject` 同次数；
  `SelectObject` 259–5040 次/帧（8.8–12.7 µs/次）；`GetCurrentObject` 82–162 次/帧。
- 折算：1204 次 Get + Release ≈ **32 ms/帧**；2584 次 Create/Delete + 5040 次 Select ≈ **109 ms/帧**
  （出现在 wall 0.7–2.2 s 的帧上，约占该帧 5–15%；这是本机单次读数，不是收益承诺）。
- ⚠ 同一场景在机器劣化时曾读到 410/404 µs/次；那次是**驱动停顿**，不是 shim 逻辑。
  本单只处理“次数 × 正常单次成本”的对象生命周期，不把停顿当缺陷（停顿归
  `REQ-01M9GG8D2881D6VDXWCXJBY077`）。

## 判据

- 判据是**宿主侧工作减少**，不是 guest 调用次数：本单不改 guest 逻辑 ⇒ guest 仍照常调用这些 shim，
  `--profile` 的 `calls` 应**基本不变**（若变了说明接线错了）。要看的是：
  - **新建 / 销毁对象数**（surface wrapper / HFONT 的新建数、缓存命中数）；
  - **每次调用的宿主成本**（`--profile` 的 `平均ns` / `总ns`，或 `--profile-slow-frames` 的 `ms/calls`）。
  墙钟只作指示，⛔ 不作唯一判据（本机噪声大；A/B ≥3 对、同签名帧、取中位）。
- 语义不变量（逐条具名用例）：
  - surface：同一 `(texture, level)` 的 guest 可见身份 / 引用计数 / 父纹理生命周期 / Lock-Unlock /
    `SetRenderTarget` 行为不变；`d3d9` / `d3dx9` / `d3d9-gpu` / `d3d9-pipeline`。
  - 字体：`SelectObject` 返回旧对象、`DeleteObject` 对仍被选中对象返回 FALSE 且不释放、
    `GetCurrentObject` 与选入一致、`lfCharSet` / 度量 / GGO 档位 / 字体回退不变；
    `gdi` / `gdi-font` / `gdi-font-charset-face` / `gdi-font-fallback` / `gdi-width`。
- 缓存键必须**穷尽 guest 可见属性**（surface：texture 对象 + level；字体：LOGFONT 全字段 + 需要的
  DC / 线程归属）；⛔ 不用指针 / EA 猜。失效点：device reset / `DeleteObject` / 父对象销毁 / DC 释放。
- 缓存必须有界（字体对象与 surface wrapper 都要淘汰策略；⛔ 换内存换时间）。
- ⛔ 不断言“当前 ms / 当前次数”为期望值；⛔ 不为单个 EA 开特判。

## 2026-12-11 缓存可行性设计（裁决）

★ 详细证据 / 成本模型 / P0 命令见 `repo:docs/03-emulator/shim-object-cache-evaluation.md`。
- **身份缓存不做**（本单不改语义）：
  - surface：同 `(texture, level)` 复用同一 EA 会改 guest 可见身份；pin 会打破
    `tests/d3dx9.cpp:2070/2161/2813` 的 `Release⇒0/!find` 与 `tests/d3d9_pipeline.cpp:1735` 的 `e1!=e2`；
    weak 只破后者，且本单读数 Get:Release 1:1 ⇒ 命中率很可能≈0。
  - HFONT：微软文档保证每个 `CreateFont*` 返回新对象、`DeleteObject` 后句柄失效；共享句柄会毁掉另一 owner。
- **只做固定宿主机税（P1，零语义）**：`comLog` 早退、同锁内取代际、`requireTexture` 合并查表、
  `Surface9::Release` 一次加锁、`gdiCreateFont` 二次 `get` 合并、`SelectObject` 同值快路径；
  上限估计 **win32 0.5–1.5 ms/帧**（次数 × 单价，不是读数保证）。字体 payload 池列 **P3**（win32 估 1–2 ms/帧），
  P0 回落到 1–2 µs/次则整体 drop。
- **P0 先做**：干净机器按 `--log-level warn`/`info`、`--max-frames 247`、SAVE23+4 插件、同一构建，win32 与 mac 分列复核；先解释读数 10–30× 差（首选假设 = info 日志放大 / 取时 / 样本数），再谈字体。

## 边界

- 实现落点仍属 **shim 层 · 图形侧**（本单挂在 `lift 层 · 效率` 只为按 AOT 墙钟收敛；实现时按
  shim 组的纪律与测试面走）。
- 与 `REQ-01M9GG8D2881D6VDXWCXJBY077`（尖峰停顿归因 / 机器状态）区分：那条判“是不是环境”；
  本条判“正常单次成本下，对象 churn 值不值得缓存”。
- 与 render-thread / Present 链正交，不改呈现路径。

## 未做

- 干净机器上按 baseline 同一命令（不额外开 `LIFT_RENDER_PROF`）复核每帧调用数；本单读数来自手动 run，
  带 +4 ms/帧的计时开销，且尖峰签名与 baseline 不完全同形。
- 先核已有的 surface 所有权 / 引用计数单（`REQ-01M6ZZZ6PEVSFB93C6VJPKC04C`、
  `REQ-01M6X4NFHCW1Y6YDJ4DYFA92PS`）与 ComRegistry 槽缓存先例（`REQ-01M7VQNQ5E3ANQQR0RNSQRVX9K`），
  ⛔ 不要重复或冲突。
- 未测字体缓存的内存上界与淘汰策略；未测缓存命中率；P1/P3 的实现未做。
- 真机 surface 身份若值得追，另开语义单（本单只评估，不实施）。
