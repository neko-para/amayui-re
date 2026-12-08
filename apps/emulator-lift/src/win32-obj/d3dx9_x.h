// emulator-lift · DirectX `.x` 解析（host-only：吃宿主字节、吐纯数据结构；⛔ 不认 guest EA / ⛔ 不 trap）
//
// ★ 为什么单开一个模块：`d3dx9_43!D3DXLoadMeshHierarchyFromXInMemory` 的**解析层**与 guest / COM /
//   D3D9 都无关 —— 它只把"一段宿主内存里的 .x 文件字节"解成一份文档模型。下一棒（C2）拿这份模型去
//   调 guest 的 `ID3DXAllocateHierarchy` 并建 `ID3DXMesh`；本模块**不认识** guest 内存、不写 guest、
//   不建 COM 对象、不 trap（照 `runtime/png_decode.h` 的分工样式）。
// ★ 只支持 `xof 0303bin0032` / `xof 0303bzip0032`（binary；后者是 MSZip 压缩的 binary）：
//   文本 `.x`（`txt `/`tzip`）**响亮拒绝**（`why` 点名"文本 .x 不支持"）。
//   格式来源（2026-12-03 核对）：<https://paulbourke.net/dataformats/directx/index.html>
//   （DirectX File Format：header / 模板 / 数据对象 / 标准模板 UUID）+ 压缩容器布局见 .cpp 头注。
// ★ 模板白名单（其它一律 false + `why` 点名模板）：
//   数据对象 —— `Frame` / `FrameTransformMatrix` / `Mesh` / `MeshNormals` / `MeshTextureCoords` /
//   `MeshMaterialList` / `Material` / `TextureFilename`；
//   成员类型辅助模板 —— `Matrix4x4` / `Vector` / `MeshFace` / `Coords2d` / `ColorRGBA` / `ColorRGB`
//   （它们是上面那些模板的成员类型，必须能定义；⛔ 不是"接受 Skin / Animation"）。
//   `Skin` / `Animation*` / `PatchMesh` / `PMesh` / `MeshVertexColors` / 其它未知模板 ⇒ 拒绝。
// ★ 先完整解析成功再返回：失败路径**不产生**半成品（`*out` 只在成功时被写）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lift {
namespace d3dx9x {

// 顶点声明的一项（D3DVERTEXELEMENT9 的子集：单流 stream 0）。
// `type` / `usage` 是 D3DDECLTYPE / D3DDECLUSAGE 的**枚举值**（SDK d3d9types.h）：
//   type:  FLOAT2=1 / FLOAT3=2 / D3DCOLOR=4
//   usage: POSITION=0 / NORMAL=3 / TEXCOORD=5
struct Element {
    std::uint32_t offset = 0;
    std::uint32_t type = 0;
    std::uint32_t usage = 0;
    std::uint32_t usage_index = 0;
};

// 一个 `.x` `Material` 数据对象映射成 `D3DMATERIAL9` + 纹理名。
// ★ `.x` 的 Material 模板**只有** `faceColor`（= 漫反射）/ `power` / `specularColor` / `emissiveColor`
//   四个成员，没有 ambient 分量 ⇒ `ambient` 取 `diffuse`（口径见 .cpp 的 materialFromObject）；
//   `specular` / `emissive` 的 alpha 补 1.0（ColorRGB 没有 alpha）。
struct Material {
    float diffuse[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float ambient[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float specular[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float emissive[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float power = 0.0f;
    std::string texture;  // `TextureFilename.filename`；没有该子对象 ⇒ 空串
};

// 一个 mesh 的**规范 FVF** 形态（单流、交错顶点）。
// ★ `vertex_bytes` 是**交错**字节（按 `elements` 的 offset/type 排），`size == num_vertices*stride`。
//   ⚠ `num_vertices` 不一定是 `.x` 里的 `nVertices`：`.x` 的**位置**与**法线**各有自己的索引
//   （`MeshNormals` 的 `faceNormals` 是逐面法线索引）⇒ 本模块按 `(位置索引, 法线索引)` 去重
//   **拆点**，才能既保住法线又落成 FVF（实测 SAKURA1.X：48 个位置 / 96 条法线 / 276 个角 ⇒ 见测试读数）。
// ★ `indices` 每面 3 个（本线只接受三角形；非三角面 ⇒ 解析失败点名面号）。
// ★ `face_attrib` 长度 == `num_faces`（缺 `MeshMaterialList` ⇒ 全 0）。
// ★ `fvf == 0` ⇒ 映射不出规范 FVF（目前只有"纹理坐标套数 > 8"这一条）：`elements` 仍填满，
//   由 C2 响亮拒绝；本模块不替它挑一个"差不多的" FVF。
struct Mesh {
    std::uint32_t num_vertices = 0;
    std::uint32_t num_faces = 0;
    std::uint32_t stride = 0;
    std::uint32_t fvf = 0;
    std::vector<Element> elements;
    std::vector<std::uint8_t> vertex_bytes;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> face_attrib;
    std::vector<Material> materials;
};

// 帧：`name` = `.x` 实例名（可为空）；`transform` = `FrameTransformMatrix` 的 16 个 float
// （**原样**行主序拷出；缺该子对象时为单位矩阵）；`children` = 子帧；`meshes` = 本帧的 mesh。
struct Frame {
    std::string name;
    float transform[16] = {1.0f, 0.0f, 0.0f, 0.0f,
                           0.0f, 1.0f, 0.0f, 0.0f,
                           0.0f, 0.0f, 1.0f, 0.0f,
                           0.0f, 0.0f, 0.0f, 1.0f};
    std::vector<Frame> children;
    std::vector<Mesh> meshes;
};

struct Document {
    std::vector<Frame> roots;  // 顶层 Frame（一个 `.x` 可以有多个根；兄弟/父子关系都在树里）
};

// 从宿主内存里的 `.x` 文件字节解析。
// 成功 ⇒ true（`*out` = 完整文档）；失败 ⇒ false + `*why`（可读、点名原因）。
// ⛔ 不抛、⛔ 不 trap、⛔ 不写 guest、⛔ 不产生半成品。
// `data` / `out` 为空指针 ⇒ false（`why` 说明）；`size == 0` ⇒ false。
bool loadInMemory(const std::uint8_t* data, std::size_t size, Document* out, std::string* why);

}  // namespace d3dx9x
}  // namespace lift
