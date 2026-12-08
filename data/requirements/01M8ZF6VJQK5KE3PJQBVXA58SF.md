# 🐞S2 ID3DXMesh::DrawSubset 把设备对象 EA 当设备状态块 ⇒ 每次 DrawSubset 都失败（落叶 0 primitive）

- id: REQ-01M8ZF6VJQK5KE3PJQBVXA58SF
- type: bug
- status: done
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M
- repro: apps/emulator-lift/scripts/plugins/routes/scenario-save18-sc2060.ts#SAVE18
- severity: S2
- tags: [emulator-lift, d3dx9, mesh, pipeline]

## 一句话

`ID3DXMesh::DrawSubset` 把 `MeshInfo::device`（**IDirect3DDevice9 对象 EA**）直接当**设备状态块**传给
`d3d9::setFVF` / `setStreamSource` / `setIndices` / `drawIndexedPrimitive` ⇒ 每次 DrawSubset 都失败
（`0x8876086C`，pipeline magic 读成 0）。用户可见后果：存档 018 → SC2060 的**落叶 mesh 一个 primitive 都没画**（540/540 失败）。

## 根因（2026-12-04）

- 两个句柄不是同一样东西：对象 EA 由 `GetDevice` 原样回答、`CloneMeshFVF` / `CreateVertexBuffer` 也拿它建 VB/IB；
  而管线接口要的是**设备状态块 EA**（`+56` 才是流水线块，magic `'DL01'`）。
- 实测：`info.device = 0x008AC868`，`对象+56 = 0x7FFE1860`（shim 桩页）、`magic = 0x00000000`；
  `deviceStateOf(对象)` 给出状态块 `0x008AC818`，`状态块+56 = 0x00A66368`、`magic = 0x31304C44`。

## 修法

`meshDrawSubset` 每次先用 `d3d9::deviceStateOf` 解析出状态块；失败才走 `deviceInfo` 取具名诊断串。
⛔ 没有放宽 magic 检查（那条是防 use-after-free 的，要修的是**用错句柄**那一侧）。

## 判据 / 读数（2026-12-04 · win32 · `LIFT_AOT_CORE_DLL=ON`）

- 同一 route、同一份字节源码：`DrawSubset` 失败 **540 → 0**；leaf 真画 **0 → 540** 个 primitive（PrimitiveCount=92）；
  weather-3 窗口的帧 hash 变化（55/56 同、57/58/59 不同）。
- 反证：撤 patch ⇒ 540 复现；还原后源文件 sha256 逐字节相同并重建（DLL 晚于源码）。
- 具名 ctest 5/5：`lift-aot-split-manifest` · `present-window` · `gpu-batch-order` · `gpu-batch-barrier` · `message-pump`。
- ★ 没有为它新加机械守卫：运行期判据是 route + 帧 hash；机械化的端到端断言跟「落叶纹理」单一起做。

## 未做

- 落叶**仍不可见**：唯一 leaf 纹理是 BMP 64×64 静默 stub（只建不写、像素全零）⇒ 见 `REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1`（落叶纹理单）。
- `ID3DXMesh` 的其余路径（`UpdateSemantics` / `GenerateAdjacency` / attribute buffer 写回）不在本单。
- 本单未发现/未覆盖其它 ID3DXMesh 使用方是否也混用这两个句柄（`rg meshDrawSubset` 只此一处调用面已修）。
