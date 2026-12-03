# D3DXLoadMeshHierarchyFromXInMemory + ID3DXMesh：binary .x（MSZip）→ 帧树（SCOPE §1 的 .x 拒绝翻面）

- id: REQ-01M8W453NH8RWMPANW5Y1J5J5E
- type: req
- status: done
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M
- verify: apps/emulator-lift/tests/d3dx9_mesh.cpp#d3dx9/mesh-hierarchy
- tags: [emulator-lift, graphics, d3dx]

## 一句话

实现 `d3dx9_43!D3DXLoadMeshHierarchyFromXInMemory`：`xof 0303bzip0032`（MSZip）与 `xof 0303bin0032` 的 binary `.x`
→ 经 guest 的 4 槽 `ID3DXAllocateHierarchy` 建帧树/容器 → `ID3DXMesh`（managed VB/IB，FVF 形态）。
用户 2026-12-03 明确要求，**翻** `SCOPE.md` §1 的「`.x` 层级不做」；本单只覆盖 `.x` 的 binary 族。

## 判据

- 载入/ABI：`apps/emulator-lift/tests/d3dx9_mesh.cpp#d3dx9/mesh-hierarchy`（guest 4 槽分配器、字段归属哨兵、
  VB/IB 逐字节、QI、`+0x74` vtable 上界、坏输入零回调）。
- 解析：`apps/emulator-lift/tests/d3dx9_x.cpp#d3dx9/x-parse`（合成 bin / 单块 bzip / **多块 bzip** / 8 类反例；
  `LIFT_D3DX_X_SAMPLE` 给了真资产才跑真资产段）。
- 真资产读数（2026-12-03 / win32 / `SAKURA1.X` = `DATA1.ALF` off=478262140 len=3678）：
  `frame="Line001" 96 verts / 92 faces / stride 32 / fvf 0x112 / 1 material / "sakura1.BMP"`；
  `*ppAnimController=NULL`、`CreateFrame×1`、`CreateMeshContainer×1`。

## 未做

- 文本 `.x`（`txt`/`tzip`）不支持 ⇒ `D3DXERR_INVALIDDATA(0x88760B59)` + 点名（全库唯一 `.x` 是 MSZip binary）。
- `Skin` / `Animation*` / `PatchMesh` / `PMesh` / 非三角面 / 非规范 FVF ⇒ 同上拒绝；
  `ID3DXSkinInfo` / `ID3DXAnimationController` 未实现（`*ppAnimController=NULL`，游戏 4 个读点判空）。
- `ID3DXMesh` 未实现槽 = `comUnsupported` loud trap：`CloneMesh`（声明形态）、`ConvertPointReps*`、
  `GenerateAdjacency`、`UpdateSemantics`、`Optimize*`；`CloneMeshFVF` 只支持同 FVF。
- `DrawSubset` 已实现（FVF 路 + 属性范围）但**无像素级/GPU 断言**；`D3DXFrameFind` / `D3DXComputeNormals`
  仍是缺口（本资产不会走到：无 Skin ⇒ 不调 Find；有 NORMAL ⇒ 不调 ComputeNormals）。
- 待核（真 DLL 行为未取证）：回调返回后是否 `Release` mesh（当前保守不释放，防 UAF；代价 = 每次载入一份
  mesh 对象不回收）；`ID3DXAllocateHierarchy` 回调的通用次序与失败回滚；`GetVertexBuffer/GetIndexBuffer`
  是否 AddRef（我们按"否"）；`D3DXATTRIBUTERANGE` 是否按材质重排面（我们按面序切段）。
- 跨设备 / 异 FVF 克隆 / 空 mesh 未覆盖；非 win32 未验证。
- mesh 所有权（回调成功后是否 Release loader 引用，现状 = 每次载入泄漏一份 mesh）已单独开单：`REQ-01M8WX0B6CB2XCFN3RX3GSHRF3`（等用户构造存档 + 复现命令，先取证再改）。
