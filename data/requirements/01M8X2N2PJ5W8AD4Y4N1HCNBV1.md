# 3D P3 · CreateRenderTarget

- id: REQ-01M8X2N2PJ5W8AD4Y4N1HCNBV1
- type: req
- status: done
- parent: REQ-01M8X2MMN5X9ABFBRR606X9P6M
- verify: apps/emulator-lift/tests/d3d9.cpp#d3d9/create-render-target

## 一句话

实现 `IDirect3DDevice9 +0x70 CreateRenderTarget`：建独立 32bpp RT 表面，允许 `SetRenderTarget` 绑定、
`Clear`、`GetRenderTargetData` 读回；这是 F1 截图路径（`0x4B4C5F` ← `sub_4B4B90` ← `sub_408790` ← WndProc `0x4B93B3`），
不在主线进度但用户可见、代价小。

## 判据

- `tests/d3d9.cpp` 新 case `d3d9/create-render-target`：`CreateRenderTarget(64,64,21,0,0,0,&out)` ⇒ `S_OK`；
  `SetRenderTarget(0,out)` ⇒ `S_OK`；`Clear(TARGET,0xFF112233)`；`GetRenderTargetData(out, offscreen)`；
  `LockRect` 读回像素 == 颜色；`SetRenderTarget(0,0)` 复原。
- 负控：16bpp / `MultiSample != 0` ⇒ 失败码。
- **改前红**：`0x70` 是 `comUnsupported` trap。

## 实现

- `src/shims/d3d9.cpp`：方法表加 `0x70`；`shimCreateRenderTarget` 校验 `pSharedHandle==0` / MSAA==0 /
  格式 32bpp（21/22，与 `checkDeviceFormat` 的 RT 规则同源）/ `Lockable` 允许；`createTextureState(levels=1,
  usage=RENDERTARGET, format, pool)` → `createD3dxSurfaceObject(..., on_zero=destroyTextureState)`；写 `ppSurface`。
- `src/win32-obj/d3d9.cpp`：`createTextureState` 增加“独立表面”标记；`CreateOffscreenPlainSurface` 也标上。
- `src/win32-obj/d3d9_pipeline.cpp`：`setRenderTarget` 的 ownerless 判据改成
  `owner==0 && is_texture_surface && !standalone` 才拒；standalone ⇒ 放行（靠 surface 自己的 AddRef 保住状态/像素）。

## 未做

- MSAA / shared handle / `Lockable` 完整语义 / 默认池资源在 Reset 时失效——不做（明确拒绝/日志）。
- RT 当作独立 managed 表面，Reset 不释放（真机默认池会失效）；F1 截图在 Reset 后仍能工作，比真机宽松。
