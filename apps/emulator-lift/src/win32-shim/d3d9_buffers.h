// emulator-lift · D3D9 顶点 / 索引缓冲的**对象工厂**（导出给别的 shim 用）
//
// ★ 为什么要有它：`ID3DXMesh`（`shims/d3dx9_mesh.cpp`）必须建出它自己的
//   `IDirect3DVertexBuffer9` / `IDirect3DIndexBuffer9`，而这两个对象的方法表 / 状态块语义的
//   **唯一真源**在 `shims/d3d9.cpp` 的匿名 namespace 里（`vertexBufferMethods()` /
//   `indexBufferMethods()` / `d3d9::createVertexBufferState` / `d3d9::createIndexBufferState`）。
//   ⇒ 这里只导出"建对象"这一小步（状态块 + `createObject` + on_zero 回收），
//   ⛔ **不复制方法表**、⛔ 不改既有 `CreateVertexBuffer` / `CreateIndexBuffer` shim 的语义。
// ★ 调用方职责：先校验设备 / 长度 / 格式 / Pool（本函数只负责"在已经合法的前提下把对象建出来"）。
//   失败 ⇒ 返回 0 + `*why` 点名（状态块失败或 guest 内存里建 COM 对象失败都会写 why）。
// ★ 生命周期：返回的是**引用数 1** 的 guest COM 对象；谁建谁负责（或把那份引用交给别的对象，
//   例如 mesh 状态块的 `on_zero` 里 `releaseIf`）。⛔ 不要"借出去"而不转移所有权。
#pragma once

#include <cstdint>
#include <string>

namespace lift {

struct X86;

namespace d3d9 {

// 建 IDirect3DVertexBuffer9（等价于 `IDirect3DDevice9::CreateVertexBuffer(+0x68)` 的对象建法）。
// `length` = 字节数；`usage` / `fvf` / `pool` 原样写进状态块（流水线语义见 d3d9_pipeline）。
std::uint32_t createVertexBufferObject(X86& cpu, std::uint32_t device_object, std::uint32_t length,
                                       std::uint32_t usage, std::uint32_t fvf, std::uint32_t pool,
                                       std::string* why);

// 建 IDirect3DIndexBuffer9（等价于 `IDirect3DDevice9::CreateIndexBuffer(+0x6C)` 的对象建法）。
// `format` 只接受 D3DFMT_INDEX16(101) / D3DFMT_INDEX32(102)（`createIndexBufferState` 的判据）。
std::uint32_t createIndexBufferObject(X86& cpu, std::uint32_t device_object, std::uint32_t length,
                                      std::uint32_t usage, std::uint32_t format, std::uint32_t pool,
                                      std::string* why);

}  // namespace d3d9
}  // namespace lift
