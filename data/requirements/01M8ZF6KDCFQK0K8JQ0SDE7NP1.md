# 🐞S2 落叶不可见：D3DXCreateTextureFromFileInMemory 的 BMP/DDS 是静默 stub（返回 S_OK、像素全零）

- id: REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1
- type: bug
- status: open
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M
- repro: apps/emulator-lift/scripts/plugins/routes/scenario-save18-sc2060.ts#SAVE18
- severity: S2
- tags: [emulator-lift, d3dx9, texture, present]

## 一句话

`D3DXCreateTextureFromFileInMemory` 对 **BMP / DDS** 只读文件头、**像素不写**（arena 清零），却返回 **`S_OK`**
⇒ 调用方拿到合法的 `IDirect3DTexture9`，内容全 0。用户可见后果：存档 018 → SC2060 那段该有的**落叶**
（weather 3 → `i328` → `0x4183F0 Set3DEffectLeaf`）即使 mesh 已真画（同父下的 `ID3DXMesh::DrawSubset` 单已修，
540 个 primitive），纹理 `MODULATE(TEXTURE, DIFFUSE)` × 0 ⇒ **画面上一片都不出现**。
（2026-12-04 用户确认真机同一点是**落叶**表现；雪（202）与这条无关。）

## 现状（2026-12-04 取证）

- 实现：`apps/emulator-lift/src/shims/d3dx9.cpp` 自注「BMP / DDS 仍只读头、像素清零（**故意的 stub**）」；
  只有 `kPng` 会走 `uploadRgbaToTexture`，BMP/DDS 分支打完一行 info 就 `return S_OK`。像素 arena 全零。
- 已知记录：`REQ-01M6QXMA…` 的表里写着「`D3DXCreateTextureFromFileInMemory` = stub：PNG/BMP/DDS 头 → 同尺寸纹理，像素清零」；
  `REQ-01M738VYG…` 的 `## 未做` 第 3 条「BMP / DDS 的解码（它们现在同样只读头）」。PNG 已补（同一单 done），BMP/DDS 一直留着。
- ★ **导出轴普查看不见这一类**：`docs/03-emulator/residual-api/` 按注册来源分类
  （`add → implemented` / `addStub → stub` / `addUnimplemented → trap`），本导出用 `add` 注册 ⇒ 报告里算 **implemented**
  （310 = 实现 258 + stub 43 + trap 9 里没有它）。同类"有函数体、对某类输入空转且返回成功"的还有
  `IDirect3DDevice9::CreateStateBlock`（stub 形状：对象齐全、不快照状态）、Live2D 纹理 header stub。
- 这是"落叶不可见"的**最后一环**：mesh 侧缺陷已修，剩纹理。

## 判据（要落成能红的守卫）

- BMP 至少覆盖 **16 / 24 / 32bpp 未压缩**；DDS 只收未压缩同档。走**既有** `d3d9::lockRect` / `unlockRect` 上传路径
  （PNG 已走通这条路），⛔ 不另造像素写路径；行序（自下而上）/ BGR→RGBA 用 `core/save_bmp` 那套既有口径。
- 新增 pure 用例（对齐 `d3dx9/texture-from-memory-png` 的 ③ 与 `d3dx9/texture-upload-rollback`）：
  ① 解码后**像素非全 0**（判据锚"内容"，不锚具体数值）；② 坏 BMP / 截断 / 尺寸超限 ⇒ `E_FAIL` 且**不留半张纹理**。
- 端到端：同一条 route（`scenario-save18-sc2060`）在 weather-3 窗口**帧 hash 变化** + 截图里落叶可见。
- 反证：把 BMP 分支改回旧行为 ⇒ ① 红（且端到端帧 hash 回到旧值）。

## 未做

- DDS 压缩格式（DXT1/3/5）与 1/4/8bpp 调色板 BMP 不在本单。
- ⛔ 不顺手改 `CreateStateBlock` / Live2D header stub（各自另单）。
- ⛔ 不放宽 `residual-api` 的口径来"让这类显示出来"；若要让普查看得见"implemented 但部分空转"，那是另一条
  （分类口径）单。
