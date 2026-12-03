# 3D 缺失接口补齐（device lost / SWVP / effect lost / FrameFind / ComputeNormals / RT）

- id: REQ-01M8X2MMN5X9ABFBRR606X9P6M
- type: req
- status: open
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M

## 一句话

按用户 2026-12-03 裁决（**3D 默认要实现**，除非有 EA/调用点证据证明不在正常游玩路径），补齐当前 3D 缺失接口：
device lost 最小语义 + `SetSoftwareVertexProcessing`、`ID3DXEffect` 的 `OnLostDevice`/`OnResetDevice`、
`D3DXFrameFind`、`D3DXComputeNormals`（含 `CloneMeshFVF` 加宽）、`CreateRenderTarget`。
shader 走**构建期预翻译 + 运行时查表**（固定少量资源），⛔ 不做运行时通用 HLSL/字节码转译器。

## 范围（4 个子单）

| 阶段 | 单 | 内容 |
|---|---|---|
| P0 | `3D P0 · device lost + SWVP + effect lost/reset` | `IDirect3DDevice9 +0x0C/+0x40/+0x134`；`ID3DXEffect +0x114/+0x118` |
| P1 | `3D P1 · D3DXFrameFind` | `.x` 载入后按名字查帧；先序 DFS + 环/深度上限 |
| P2 | `3D P2 · D3DXComputeNormals + CloneMeshFVF 加宽` | 无 NORMAL 的 `.x`：先加宽 FVF 再算法线 |
| P3 | `3D P3 · CreateRenderTarget` | F1 截图路径；独立 RT 表面 + 绑定/读回 |

## 判据

- 每个子单各自挂 CTest（见子单 `## 判据`）；伞单收口 = 4 个子单都 done。
- 3D 默认实现的政策口径：`apps/emulator-lift/SCOPE.md` §1 的 3D 行 + 本文；
  任何“不做”必须像 DDraw 一样给**调用点/路径证据**，⛔ 不能只因为“复杂”就跳过。

## 有证据的排除（不是缺口，不立子单）

- **`Direct3DCreate9Ex`**：唯一站点 `0x47C95F` 在 MF/DXVA2 影片初始化；通道 1 只由文件名含 `WMV`/`MP4` 触发
  （`0x487A80`）；发行影片是 MPEG-1 PS，MF 侧已 `E_FAIL`。真做要 22 槽 `IDirect3D9Ex` + `IDirect3DDevice9Ex`，
  收益仅是让不可播放的影片干净失败 ⇒ 保持 `addUnimplemented`（loud trap），不算 3D 缺失。
- **设备 shader 槽**（`Create/SetVertexShader` `+0x16C/+0x170`、`Create/SetPixelShader` `+0x1A8/+0x1AC`）：
  `.text+poly` 字节级扫描 0 命中；无 `D3DXCompileShader*` 导入；唯一 shader 面是 4 份固定 effect 资源
  （RT_RCDATA 200–203）⇒ 不实现设备槽、保留 loud trap；effect 资源按构建期预翻译表分发。

## 依据

- `docs/03-emulator/residual-api/3d-gap.md`（路径判定 + P0–P3 + 测试策略 + 排除证据）
- `docs/03-emulator/residual-api/report.md` / `com.md`（6 个被调用 trap 槽的 EA）
- GPU 路线单 `REQ-01M7MNPGETP2CQJ3ACMCGEHKF5`（shader/effect 的构建期预转写；其“未读到 OnLost/OnReset”已被 EA 推翻，需同步改口径）
- `.x` 层级单 `REQ-01M8W453NH8RWMPANW5Y1J5J5E`

## 未做 / 待核

- `Reset` 的完整 D3D9 语义（默认池资源释放/重建、swap chain/全屏/gamma、真 `DEVICELOST` 状态机）不做；
  本线设备不会真丢，最小语义 = 参数校验 + 重建后缓冲/深度 + 复位流水线状态（显式偏差）。
- `D3DXComputeNormals` 的 adjacency / point reps / 面积加权 / 绕序翻面规则无真 DLL 对拍 ⇒ 先做最小并标待核。
- `CreateRenderTarget` 的 MSAA / shared handle / `Lockable` 语义 / 默认池失效不做（明确拒绝/日志）。
- effect 的 `OnLostDevice`/`OnResetDevice` 当前是 no-op `S_OK`；若将来 effect 拥有 GPU 资源，必须回来实现释放/重建。
