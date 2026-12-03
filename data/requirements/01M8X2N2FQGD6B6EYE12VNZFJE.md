# 3D P2 · D3DXComputeNormals + CloneMeshFVF 加宽

- id: REQ-01M8X2N2FQGD6B6EYE12VNZFJE
- type: req
- status: done
- parent: REQ-01M8X2MMN5X9ABFBRR606X9P6M
- verify: apps/emulator-lift/tests/d3dx9_mesh.cpp#d3dx9/mesh-hierarchy · clone-add-normal

## 一句话

实现 `D3DXComputeNormals` 与 `CloneMeshFVF` 的“加 NORMAL”加宽：无 NORMAL 的 `.x` 先
`CloneMeshFVF(fvf|0x10)` 把顶点布局加宽，再按面法线平均写入 NORMAL 分量；其它异 FVF 仍 trap。

## 判据

- `tests/d3dx9_mesh.cpp`：合成无 MeshNormals 的 `.x`（FVF 0x102）；guest 走
  `GetFVF → CloneMeshFVF(0x112) → D3DXComputeNormals` ⇒ `LockVertexBuffer` 断言 stride 32、NORMAL 分量符合期望
  （平面四边形，±Z 由绕序决定）。
- 负控：不改 FVF 的克隆、ComputeNormals 直接作用在无 NORMAL 的 mesh ⇒ 明确失败码 + 点名。
- **改前红**：加宽克隆在 `fvf != info.fvf` 分支 trap；`D3DXComputeNormals` 是 `addUnimplemented` trap。

## 实现

- `src/runtime/d3dx9_mesh.{h,cpp}`：FVF 布局解析（POSITION/NORMAL/TEXCOORD，stride 已知）；
  `computeNormals`（读 VB/IB，逐面 `normalize(cross(p1-p0,p2-p0))`，按顶点号累加归一化写回 NORMAL）；
  `cloneMeshAddNormal`（dst FVF = src|NORMAL，逐顶点按属性顺序拷贝，新 NORMAL 置 0，重建 VB/IB，属性表原样）。
- `src/shims/d3dx9_mesh.cpp`：`shimMeshCloneMeshFVF` 增加“src 无 NORMAL 且 dst == src|0x10”分支；
  其它异 FVF 仍 trap。新增 `shimD3DXComputeNormals` 并登记。
- `register_import_gaps.cpp` 由 `pnpm tools lift sync --write` 删行；⛔ 不手改。

## 偏差 / 未做

- `pAdjacency != 0` 当前忽略（日志 + 偏差）；不做 adjacency / point reps / 面积加权；
  绕序/翻面规则无真 DLL 对拍 ⇒ 最小实现并标待核。
- 旧 mesh 对象可能泄漏一份（`ppCloneMesh=&container->pMesh`，guest 不 Release 旧对象）——与 mesh 所有权遗留单同族。
