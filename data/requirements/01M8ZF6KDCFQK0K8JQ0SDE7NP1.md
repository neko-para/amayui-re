# 🐞S2 落叶不可见：D3DXCreateTextureFromFileInMemory 的 BMP/DDS 是静默 stub（返回 S_OK、像素全零）

- id: REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1
- type: bug
- status: done
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M
- verify: apps/emulator-lift/tests/d3dx9.cpp#d3dx9/texture-from-memory-bmp
- repro: apps/emulator-lift/scripts/plugins/routes/scenario-save18-sc2060.ts#SAVE18
- severity: S2
- tags: [emulator-lift, d3dx9, texture, present]

## 一句话

`D3DXCreateTextureFromFileInMemory` 对 **BMP / DDS** 原先只读文件头、像素不写（arena 清零），却返回 `S_OK`
⇒ 调用方拿到合法的 `IDirect3DTexture9`，内容全 0。用户可见后果：存档 018 → SC2060 那段该有的**落叶**
（weather 3 → `i328` → `0x4183F0 Set3DEffectLeaf`）即使 mesh 已真画（同父下的 `ID3DXMesh::DrawSubset` 单已修，
540 个 primitive），纹理 `MODULATE(TEXTURE, DIFFUSE)` × 0 ⇒ **画面上一片都不出现**。
（2026-12-04 用户确认真机同一点是**落叶**表现；雪（202）与这条无关。）

## 修复（2026-12-04 · macOS arm64）

- BMP（BI_RGB 16/24/32bpp）与 DDS（未压缩 DDPF_RGB 16/24/32bpp）现在**真解码**成 8-bit RGBA / top-down，
  并经**既有** `d3d9::lockRect` / `unlockRect` 上传（版本号 / 脏区 / GPU 上传缓存语义不变）。
- **32bpp BMP 的 alpha 判据**（D3DX 公开行为，也是叶子可见的关键）：任一像素 A != 0 ⇒ `A8R8G8B8`
  （A 来自文件）；否则 `X8R8G8B8`、A 写成 255。依据 = ReactOS/Wine 同步补丁 7a64c4dcc939 `surface.c`：
  `if (buffer[i*4+3]) info->Format = D3DFMT_A8R8G8B8;`。
- 16bpp 源（BMP RGB555 / DDS 565）**归一成 32bpp 纹理格式**（显式偏差；D3DX 真机会保留
  `X1R5G5B5`/`R5G6B5`）——本单判据是像素内容，不是格式逐值一致。
- 失败面与 PNG ③ 同口径：坏 BMP / 截断 / `bfOffBits` 越界 / 压缩 DDS / 尺寸超限 / 上传失败 ⇒ `E_FAIL`、
  `out=0`、**不留半张纹理**、不 trap（可继续），`d3dxWarn` 点名原因。
- 实现：`apps/emulator-lift/src/win32-shim/d3dx9.cpp:890-1514`（`parseImageHeader` / `decodeBmp` / `decodeDds` /
  通用 `uploadRgbaToTexture` / shim 本体）。

## 判据 / 读数（2026-12-04 · macOS arm64 · `LIFT_AOT_CORE_DLL=ON` + `LIFT_AOT_LTO=ON`）

- 新增 pure 用例（`ctest --test-dir out -R '^d3dx9$'` ⇒ Passed；直接跑 `out/tests/lift-d3dx9` =
  **1187 checks / 0 failures**）：
  - `apps/emulator-lift/tests/d3dx9.cpp#d3dx9/texture-from-memory-bmp`：24bpp 7×5（行尾 3 B padding、
    自下而上）逐像素；32bpp 带 alpha ⇒ A8R8G8B8；**32bpp alpha 全 0 ⇒ X8R8G8B8、A=255**；
    16bpp RGB555 按 `v*255/31`；lock 不变量 + Release 回收。
  - `#d3dx9/texture-from-memory-dds`：32bpp 有 A mask（header pitch > tight）逐像素；32bpp 无 A mask ⇒
    X8R8G8B8；16bpp 565 纯色 + 中间值。
  - `#d3dx9/texture-from-memory-bad`：截断 BMP / `bfOffBits` 越界 / DXT1 / 宽 5000 超限 ⇒ `E_FAIL`、
    `out=0`、`reason==UntilEa`、`stop_why` 空、`surfaces` / `heap.bytesInUse()` 回到调用前、
    `unimplemented_calls` 不涨。
- 反证：把 BMP 解码后清零 ⇒ 新用例 **81 条像素断言红**（exit 1）；还原后源文件 sha256 逐字节相同
  （`de6f1b3a14c5e140…`）并重建，复跑 0 failures。
- 端到端（`scenario-save18-sc2060`，headless，同一 appdata 副本）：
  - 改前：`EXIT=0` · 161 帧 · BMP 行仍是 `BMP/DDS 仍是 stub：只建不写`。
  - 改后：`EXIT=0` · 170 帧 · `BMP 64x64（SrcDataSize=12344）⇒ S_OK ...（像素已解码并经
    LockRect/UnlockRect 上传，D3DFORMAT=22）`（22 = X8R8G8B8）。
  - 逐帧 hash：落叶窗口 **64–84** 由"恒定 `0x9C27DCE2EE64A558`"变为**逐帧不同**；稳定段
    （51–59 / 62–63 / 85–89 / 90+）前后相同；启动段 2–49 因标题动画/时序不可比（60–61 亦因载入动画不同）。
    BMP 创建日志在 Present 62 之后、frame 63 之前，与本窗口对齐。
  - 截图：`--plugin` 与 `--control-root` 互斥（exit 2），改用同一入口 `--dump-frame` 导出 guest 后缓冲 ⇒
    frame 65 / 75 的截图可见**移动的白色落叶**（`.tmp/leaf/shot-0065.png` / `shot-0075.png`，本地取证，不入库）。
  - ⚠ 帧号与 win32 旧读数（55/56 同、57/58/59 不同）不对齐：mac 的 route 启动节奏使整体漂移；
    未改 route 源文件去凑帧号。

## 未做

- DDS 压缩格式（DXT1/3/5）与 1/4/8bpp 调色板 BMP 不在本单（仍 `E_FAIL` + warn）。
- 16bpp 源保留原 D3D 格式（`X1R5G5B5`/`R5G6B5`）不在本单；本单归一成 32bpp（见上）。
- ⛔ 不顺手改 `CreateStateBlock` / Live2D 纹理入口：审计复核 `CreateStateBlock` 在当前树上**已真快照/写回**
  （`shims/d3d9.cpp:1522` → `runtime/d3d9_pipeline.cpp:3526/3576`），本单原"同类 stub"描述已失效；
  Live2D 的 PNG 纹理也已真解码（`REQ-01M738VYG0DP3TNJKYDSA49J7H`）。
- ⛔ 不放宽 `residual-api` 的口径来"让这类显示出来"；若要让普查看得见"implemented 但部分空转"，
  那是另一条（分类口径）单。
