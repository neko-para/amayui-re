# 3D P1 · D3DXFrameFind

- id: REQ-01M8X2N291Y4ZMNQ8KRZ9C95MX
- type: req
- status: done
- parent: REQ-01M8X2MMN5X9ABFBRR606X9P6M
- verify: apps/emulator-lift/tests/d3dx9_mesh.cpp#d3dx9/mesh-hierarchy · frame-find

## 一句话

实现 `d3dx9_43!D3DXFrameFind`：在 `.x` 载入后的 guest 帧树里按名字查找，先序深度优先（本节点 → `+0x4C` 子树 →
`+0x48` 兄弟），命中返回帧指针，未命中返回 0；环/深度/节点上限 ⇒ 响亮停，⛔ 不静默返回 0。

## 判据

- `tests/d3dx9_mesh.cpp` 新 case `d3dx9/mesh-hierarchy · frame-find`：合成 root + child + sibling；
  命中 root/子/兄弟；未命中 ⇒ 0；空 name；重复名取先序第一个（口径待核）。
- **改前红**：`D3DXFrameFind` 现在是 `addUnimplemented`，调用即 trap（`stop_why` 点名）。

## 实现

- `src/runtime/d3dx9_mesh.{h,cpp}`：`frameFind(X86&, root_ea, name_ea, &result, why)`；读 `frame+0x00 Name`
  （guest 字符串，限长 + committed 校验）、`strcmp`；深度/节点上限。
- `src/shims/d3dx9_mesh.cpp`：`shims.add("d3dx9_43","D3DXFrameFind",Conv::Stdcall,2,&shimD3DXFrameFind)`；
  `register_import_gaps.cpp` **由 `pnpm tools lift sync --write` 生成**，实现后跑 `sync --write` + `lift check`。
- 调用点：`0x4799C7`（`sub_4799A0` ← `sub_47A050` ← `.x` loader `0x47A16C`），入口挂脚本 opcode 0x329。

## 未做

- 真 D3DX 的重复名次序 / 畸形树行为无公开实现对拍 ⇒ 先序 + 精确 `strcmp`，标待核。
- 节点/深度上限为防 guest 环；超限 loud trap。
