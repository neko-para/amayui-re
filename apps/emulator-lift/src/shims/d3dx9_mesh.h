// emulator-lift · D3DX9 mesh 簇的**导出面**（`d3dx9_43!D3DXLoadMeshHierarchyFromXInMemory` +
//   `ID3DXMesh` 的 29 槽方法表）
//
// ★ 分工：状态 / 数据 / 查询在 `runtime/d3dx9_mesh.{h,cpp}`（不认 COM）；本模块只做
//   "导出 shim 的 8 个参数 → 解析 → 经 guest 的 `ID3DXAllocateHierarchy` 建树 → 建 `ID3DXMesh` 对象"。
// ★ 只导出一个注册函数（照 `shims/d3dx9_effect.h:375` 的先例），由 `registerD3DX9Shims` 末尾调用。
#pragma once

#include "runtime/shims.h"

namespace lift {
namespace d3dx9 {

// 注册 `d3dx9_43!D3DXLoadMeshHierarchyFromXInMemory`（8 参 stdcall）。
// ★ 由 `registerD3DX9Shims`（`shims/d3dx9.cpp`）调用 —— 一处名字只能注册一次。
void registerD3DX9MeshShims(ShimRegistry& shims);

}  // namespace d3dx9
}  // namespace lift
