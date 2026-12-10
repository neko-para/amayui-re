# spike · SAVE23 尖峰帧的停顿归因：GetSurfaceLevel/Surface9::Release + GDI 字体（2026-12-11 单次读数，机器待复核）

- id: REQ-01M9GG8D2881D6VDXWCXJBY077
- type: req
- status: open
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M
- tags: [emulator-lift, perf, shim]

## 观测（2026-12-11 / win32 / dev `00997fff` / SAVE23→FIELD 4 插件）

4 个签名尖峰帧（Δinsns ≈ 96.60 / 97.18 / 202.94 / 84.65 M）的帧墙钟 **940–2189 ms**；
其中 `Present` 只有 **14.75 / 20.61 / <31.22 / 32.60 ms**（1.6–2.6%）。主项是 shim：

| shim | A（96.59 M） | B（97.18 M） | D（84.65 M） |
|---|---|---|---|
| `GetSurfaceLevel` | 205.774 ms / 502 | 286.960 / 602 | 310.288 / 602 |
| `Surface9::Release` | 204.650 / 502 | 279.815 / 602 | 307.854 / 602 |
| `SelectObject` | 104.619 / 259 | 112.978 / 259 | 122.872 / 259 |
| `CreateFontIndirectA` | 56.874 / 137 | 61.679 / 137 | 64.382 / 137 |
| `DeleteObject` | 56.269 / 137 | 61.873 / 137 | 62.086 / 137 |

读数与口径：`docs/03-emulator/aot-render-thread-evaluation.md` §3.1；命令模板见同文 §2。

## 待核（本单第一件事）

本轮机器明显劣化：同一 96.6 M 帧比 `.tmp/click-spike` 慢 **2.2–2.6×**；`GetSurfaceLevel` ≈ **410 µs/次**、
`gdi32!SelectObject` ≈ **404 µs/次**（正常量级 ~10 µs）；采样时后台 Chrome / QQ / Battle.net、
`LoadPercentage=25`。⇒ 先在同一台机器**干净状态下**复跑同一场景，确认这两个 shim 的**次数**与**单次成本**。
若单次成本回到 ~10 µs，本单按“机器状态”关闭、不改代码。

## 判据（若待核成立）

- `GetSurfaceLevel(t, 0)` 的同 (texture, 0) 重复调用 / `Release` 是否有可缓存的身份（surface 对象复用）；
- GDI 字体是否每帧 `CreateFontIndirectA` / `SelectObject` / `DeleteObject` 重建（可缓存 DC↔字体 / 字形）；
- 修法必须保持 guest 可见语义（引用计数、surface 身份、字体度量），并给出具名 CTest 与
  `--profile-slow-frames` 的前后读数（⛔ 不断言当前 ms，⛔ 不为单个 EA 开特判）。

## 不做什么

- 不改 `d3d9_pipeline` / `d3dx9` 的绘制语义；不为某个 EA 开特判；不把“机器慢”当 shim 缺陷登记。
