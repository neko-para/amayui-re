// emulator-lift · D3DX9 mesh 簇的状态层（`ID3DXMesh` 的 guest 状态块 / 数据上传 / 查询）
//
// ★ 分工与判据见 `runtime/d3dx9_mesh.h` 的文件头。本文件**不认 COM**（对象在 `shims/d3dx9_mesh.cpp`），
//   也**不解析 `.x`**（那是 `runtime/d3dx9_x.{h,cpp}`）：它只把"一份已解析的 mesh 模型"落成
//   guest 堆上的状态块 + 数据 + 属性范围表。
// ★ 顶点 / 索引数据写在 **VB/IB 对象自己的状态块数据区**上（`d3d9::vertexBufferInfoOfState` /
//   `indexBufferInfoOfState` 给出的 data EA）—— ⛔ 不另存一份影子副本：`LockVertexBuffer` 转发到
//   既有 `d3d9::vertexBufferLock`，guest 拿到的就是同一块 guest 内存，与游戏自己的顶点缓冲同一条路。
// ★ `D3DXATTRIBUTERANGE` 的口径：本实现按**面序里连续同 attrib_id 的段**切范围（不重排面）。
//   这与 D3DX 的"按材质分组（可能重排）"在**结果**上等价（DrawSubset 画出的面集合相同），
//   但属性表数值可能与真机不同；本资产（1 材料）观察不到差异，记为待核。
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "runtime/com.h"
#include "runtime/d3d9_pipeline.h"
#include "runtime/d3dx9_mesh.h"
#include "runtime/d3dx9_sprite.h"  // kOk / kInvalidArg / kInvalidCall / kFail（同一套 HRESULT，⛔ 不重定义）
#include "runtime/d3dx9_x.h"
#include "runtime/heap.h"
#include "runtime/log.h"
#include "runtime/memory.h"
#include "runtime/x86.h"

namespace lift {
namespace d3dx9 {
namespace {

void meshLog(const char* method, const char* fmt, ...) {
    if (!logVisible(LogLevel::Info, LogD3dx9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3dx9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Info, LogD3dx9, prefix, fmt, ap);
    va_end(ap);
}

void meshWarn(const char* method, const char* fmt, ...) {
    if (!logVisible(LogLevel::Warn, LogD3dx9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3dx9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Warn, LogD3dx9, prefix, fmt, ap);
    va_end(ap);
}

bool stateOk(X86& cpu, std::uint32_t state, std::string* why) {
    if (state == 0 || !cpu.mem || !cpu.mem->committed(state, kMeshStateBytes)) {
        if (why) *why = "ID3DXMesh：状态块为 NULL / 未提交";
        return false;
    }
    if (cpu.mem->rd32(state + kMsMagic) != kMeshMagicValue) {
        if (why) *why = "ID3DXMesh：状态块 magic 不是 'MSH1'（重复释放 / 野指针？）";
        return false;
    }
    return true;
}

std::uint32_t rd(X86& cpu, std::uint32_t state, std::uint32_t off) { return cpu.mem->rd32(state + off); }
void wr(X86& cpu, std::uint32_t state, std::uint32_t off, std::uint32_t value) {
    cpu.mem->wr32(state + off, value);
}

// 按**面序里连续同 id 的段**切属性范围（不重排面；见文件头）。
std::vector<AttributeRange> buildRanges(const d3dx9x::Mesh& mesh) {
    std::vector<AttributeRange> out;
    for (std::uint32_t face = 0; face < mesh.num_faces; ++face) {
        const std::uint32_t id = face < mesh.face_attrib.size() ? mesh.face_attrib[face] : 0u;
        if (!out.empty() && out.back().attrib_id == id) {
            ++out.back().face_count;
        } else {
            AttributeRange r;
            r.attrib_id = id;
            r.face_start = face;
            r.face_count = 1;
            r.vertex_start = 0;
            r.vertex_count = mesh.num_vertices;
            out.push_back(r);
        }
    }
    return out;
}

// 状态块的属性范围表 EA → 宿主副本。
bool readRanges(X86& cpu, std::uint32_t state, std::vector<AttributeRange>* out, std::string* why) {
    if (!stateOk(cpu, state, why)) return false;
    const std::uint32_t count = rd(cpu, state, kMsAttribCount);
    const std::uint32_t table = rd(cpu, state, kMsAttribTable);
    out->clear();
    if (count == 0) return true;
    if (table == 0 || !cpu.mem->committed(table, count * 0x14u)) {
        if (why) *why = "ID3DXMesh：属性范围表 EA 未提交";
        return false;
    }
    out->resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t at = table + i * 0x14u;
        (*out)[i].attrib_id = cpu.mem->rd32(at + 0x00u);
        (*out)[i].face_start = cpu.mem->rd32(at + 0x04u);
        (*out)[i].face_count = cpu.mem->rd32(at + 0x08u);
        (*out)[i].vertex_start = cpu.mem->rd32(at + 0x0Cu);
        (*out)[i].vertex_count = cpu.mem->rd32(at + 0x10u);
    }
    return true;
}

bool writeRanges(X86& cpu, std::uint32_t table, const std::vector<AttributeRange>& ranges) {
    if (table == 0) return ranges.empty();
    if (!cpu.mem->committed(table, ranges.size() * 0x14u)) return false;
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        const std::uint32_t at = table + static_cast<std::uint32_t>(i) * 0x14u;
        cpu.mem->wr32(at + 0x00u, ranges[i].attrib_id);
        cpu.mem->wr32(at + 0x04u, ranges[i].face_start);
        cpu.mem->wr32(at + 0x08u, ranges[i].face_count);
        cpu.mem->wr32(at + 0x0Cu, ranges[i].vertex_start);
        cpu.mem->wr32(at + 0x10u, ranges[i].vertex_count);
    }
    return true;
}

// VB / IB 对象 → 它的状态块 EA（0 = 不是本模块的对象）。
std::uint32_t bufferState(X86& cpu, std::uint32_t object) {
    return (cpu.com && object && cpu.com->find(object)) ? cpu.com->userOf(object) : 0u;
}

}  // namespace

// =====================================================================================
// 建 / 销毁 / 查询
// =====================================================================================
std::uint32_t createMeshState(X86& cpu, std::uint32_t device_object, std::uint32_t vertex_buffer_object,
                              std::uint32_t index_buffer_object, std::uint32_t index_format,
                              const d3dx9x::Mesh& mesh, std::uint32_t options, std::string* why, bool* oom) {
    if (oom) *oom = false;
    if (!cpu.mem || !cpu.heap || !cpu.heap->ready()) {
        if (why) *why = "ID3DXMesh：guest 堆 / 内存未就绪";
        return 0;
    }
    if (mesh.num_vertices == 0 || mesh.num_faces == 0 || mesh.stride == 0 || mesh.fvf == 0) {
        if (why) *why = "ID3DXMesh：mesh 的顶点数 / 面数 / stride / FVF 不成立（调用方应先拒绝）";
        return 0;
    }
    if (mesh.vertex_bytes.size() != static_cast<std::size_t>(mesh.num_vertices) * mesh.stride ||
        mesh.indices.size() != static_cast<std::size_t>(mesh.num_faces) * 3u ||
        mesh.face_attrib.size() != mesh.num_faces) {
        if (why) *why = "ID3DXMesh：mesh 的顶点字节 / 索引 / 属性数量与计数不符";
        return 0;
    }
    if (index_format != 101u && index_format != 102u) {
        if (why) *why = "ID3DXMesh：索引格式只支持 D3DFMT_INDEX16(101) / INDEX32(102)";
        return 0;
    }
    if (vertex_buffer_object == 0 || index_buffer_object == 0) {
        if (why) *why = "ID3DXMesh：VB / IB 对象 EA 为 0（调用方应先建对象）";
        return 0;
    }

    const std::vector<AttributeRange> ranges = buildRanges(mesh);
    const std::uint32_t range_bytes = static_cast<std::uint32_t>(ranges.size()) * 0x14u;
    const std::uint32_t attr_bytes = mesh.num_faces * 4u;
    const std::uint32_t decl_count = static_cast<std::uint32_t>(mesh.elements.size()) + 1u;
    const std::uint32_t decl_bytes = decl_count * 8u;

    const std::uint32_t state = cpu.heap->alloc(kMeshStateBytes, /*zero=*/true);
    if (state == 0) {
        if (why) *why = std::string("ID3DXMesh：分配状态块失败：") + cpu.heap->lastError();
        if (oom) *oom = true;
        return 0;
    }
    std::uint32_t table = 0;
    std::uint32_t attr = 0;
    std::uint32_t decl = 0;
    if (range_bytes != 0) {
        table = cpu.heap->alloc(range_bytes, /*zero=*/true);
        attr = cpu.heap->alloc(attr_bytes, /*zero=*/true);
    } else {
        attr = cpu.heap->alloc(attr_bytes, /*zero=*/true);
    }
    decl = cpu.heap->alloc(decl_bytes, /*zero=*/true);
    if (attr == 0 || decl == 0 || (range_bytes != 0 && table == 0)) {
        if (why) *why = std::string("ID3DXMesh：分配属性 / 声明块失败：") + cpu.heap->lastError();
        if (attr) cpu.heap->free(attr);
        if (table) cpu.heap->free(table);
        if (decl) cpu.heap->free(decl);
        cpu.heap->free(state);
        if (oom) *oom = true;
        return 0;
    }

    // 属性范围表
    if (!ranges.empty()) writeRanges(cpu, table, ranges);
    // 逐面 material id
    for (std::uint32_t i = 0; i < mesh.num_faces; ++i)
        cpu.mem->wr32(attr + i * 4u, mesh.face_attrib[i]);
    // D3DVERTEXELEMENT9[] + D3DDECL_END（stream 0；method 恒 0；type/usage 是 D3DDECLTYPE/D3DDECLUSAGE）
    for (std::size_t i = 0; i < mesh.elements.size(); ++i) {
        const d3dx9x::Element& e = mesh.elements[i];
        const std::uint32_t at = decl + static_cast<std::uint32_t>(i) * 8u;
        cpu.mem->wr16(at + 0u, 0u);                                   // Stream
        cpu.mem->wr16(at + 2u, static_cast<std::uint16_t>(e.offset));  // Offset
        cpu.mem->wr8(at + 4u, static_cast<std::uint8_t>(e.type));      // Type
        cpu.mem->wr8(at + 5u, 0u);                                     // Method
        cpu.mem->wr8(at + 6u, static_cast<std::uint8_t>(e.usage));     // Usage
        cpu.mem->wr8(at + 7u, static_cast<std::uint8_t>(e.usage_index));  // UsageIndex
    }
    {
        const std::uint32_t at = decl + (decl_count - 1u) * 8u;
        cpu.mem->wr16(at + 0u, 0x00FFu);  // D3DDECL_END: Stream = 0xFF
        cpu.mem->wr16(at + 2u, 0u);
        cpu.mem->wr8(at + 4u, 0u);        // D3DDECLTYPE_UNUSED
        cpu.mem->wr8(at + 5u, 0u);
        cpu.mem->wr8(at + 6u, 0u);
        cpu.mem->wr8(at + 7u, 0u);
    }

    const std::uint32_t vb_generation = cpu.com ? cpu.com->generationOf(vertex_buffer_object) : 0u;
    const std::uint32_t ib_generation = cpu.com ? cpu.com->generationOf(index_buffer_object) : 0u;
    wr(cpu, state, kMsMagic, kMeshMagicValue);
    wr(cpu, state, kMsDevice, device_object);
    wr(cpu, state, kMsNumVertices, mesh.num_vertices);
    wr(cpu, state, kMsNumFaces, mesh.num_faces);
    wr(cpu, state, kMsStride, mesh.stride);
    wr(cpu, state, kMsFvf, mesh.fvf);
    wr(cpu, state, kMsOptions, options);
    wr(cpu, state, kMsVertexBuffer, vertex_buffer_object);
    wr(cpu, state, kMsVertexGeneration, vb_generation);
    wr(cpu, state, kMsIndexBuffer, index_buffer_object);
    wr(cpu, state, kMsIndexGeneration, ib_generation);
    wr(cpu, state, kMsIndexFormat, index_format);
    wr(cpu, state, kMsAttribTable, table);
    wr(cpu, state, kMsAttribCount, static_cast<std::uint32_t>(ranges.size()));
    wr(cpu, state, kMsAttrBuffer, attr);
    wr(cpu, state, kMsDecl, decl);
    wr(cpu, state, kMsDeclCount, decl_count);
    wr(cpu, state, kMsAttrLocked, 0u);
    meshLog("createMeshState",
            "V=%u F=%u stride=%u FVF=0x%X options=0x%X ⇒ 状态块 0x%08X（VB 0x%08X / IB 0x%08X，范围 %u 段）",
            mesh.num_vertices, mesh.num_faces, mesh.stride, mesh.fvf, options, state, vertex_buffer_object,
            index_buffer_object, static_cast<unsigned>(ranges.size()));
    return state;
}

bool meshInfoOfState(X86& cpu, std::uint32_t state, MeshInfo* out, std::string* why) {
    if (!out) {
        if (why) *why = "ID3DXMesh：MeshInfo 出参为空";
        return false;
    }
    if (!stateOk(cpu, state, why)) return false;
    out->state = state;
    out->device = rd(cpu, state, kMsDevice);
    out->num_vertices = rd(cpu, state, kMsNumVertices);
    out->num_faces = rd(cpu, state, kMsNumFaces);
    out->stride = rd(cpu, state, kMsStride);
    out->fvf = rd(cpu, state, kMsFvf);
    out->options = rd(cpu, state, kMsOptions);
    out->vertex_buffer = rd(cpu, state, kMsVertexBuffer);
    out->index_buffer = rd(cpu, state, kMsIndexBuffer);
    out->index_format = rd(cpu, state, kMsIndexFormat);
    out->attrib_count = rd(cpu, state, kMsAttribCount);
    out->decl_count = rd(cpu, state, kMsDeclCount);
    out->attr_locked = rd(cpu, state, kMsAttrLocked) != 0;
    return true;
}

bool meshInfo(X86& cpu, std::uint32_t object, MeshInfo* out, std::string* why) {
    if (!cpu.com || object == 0 || !cpu.com->find(object)) {
        if (why) *why = "ID3DXMesh：不是本模块建的 COM 对象";
        return false;
    }
    return meshInfoOfState(cpu, cpu.com->userOf(object), out, why);
}

void destroyMeshState(X86& cpu, std::uint32_t state) {
    if (!cpu.mem || state == 0 || !cpu.mem->committed(state, kMeshStateBytes)) return;
    if (cpu.mem->rd32(state + kMsMagic) != kMeshMagicValue) return;
    const std::uint32_t table = rd(cpu, state, kMsAttribTable);
    const std::uint32_t attr = rd(cpu, state, kMsAttrBuffer);
    const std::uint32_t decl = rd(cpu, state, kMsDecl);
    const std::uint32_t vb = rd(cpu, state, kMsVertexBuffer);
    const std::uint32_t vb_generation = rd(cpu, state, kMsVertexGeneration);
    const std::uint32_t ib = rd(cpu, state, kMsIndexBuffer);
    const std::uint32_t ib_generation = rd(cpu, state, kMsIndexGeneration);
    // ★ 先清 magic + 释放本块，再还 VB/IB 的引用：`releaseIf` 可能一路走到
    //   `destroyVertexBufferState` ⇒ 若此刻状态块还是"活的"，重入路径会看到一块正在被拆的状态。
    wr(cpu, state, kMsMagic, 0u);
    if (table) cpu.heap->free(table);
    if (attr) cpu.heap->free(attr);
    if (decl) cpu.heap->free(decl);
    cpu.heap->free(state);
    // ★ 代际校验（`com.h` 的宿主侧缓存口径）：guest 若越界 Release 过 VB/IB，EA 可能已被复用 ⇒
    //   只出声、不减到新占有者。
    if (vb) cpu.com->releaseIf(cpu, vb, vb_generation);
    if (ib) cpu.com->releaseIf(cpu, ib, ib_generation);
}

bool uploadMeshData(X86& cpu, std::uint32_t state, const d3dx9x::Mesh& mesh, std::string* why) {
    if (!stateOk(cpu, state, why)) return false;
    const std::uint32_t vb_object = rd(cpu, state, kMsVertexBuffer);
    const std::uint32_t ib_object = rd(cpu, state, kMsIndexBuffer);
    const std::uint32_t vb_state = bufferState(cpu, vb_object);
    const std::uint32_t ib_state = bufferState(cpu, ib_object);
    std::uint32_t vb_length = 0;
    std::uint32_t vb_data = 0;
    std::uint32_t ib_length = 0;
    std::uint32_t ib_data = 0;
    if (!d3d9::vertexBufferInfoOfState(cpu, vb_state, &vb_length, &vb_data, nullptr, why)) return false;
    if (!d3d9::indexBufferInfoOfState(cpu, ib_state, &ib_length, &ib_data, nullptr, why)) return false;
    const std::uint32_t want_vb = mesh.num_vertices * mesh.stride;
    const std::uint32_t index_bytes = (rd(cpu, state, kMsIndexFormat) == 101u) ? 2u : 4u;
    const std::uint32_t want_ib = static_cast<std::uint32_t>(mesh.indices.size()) * index_bytes;
    if (vb_length != want_vb || ib_length != want_ib) {
        if (why)
            *why = "ID3DXMesh：VB/IB 长度（" + std::to_string(vb_length) + "/" + std::to_string(ib_length) +
                   "）与 mesh 期望（" + std::to_string(want_vb) + "/" + std::to_string(want_ib) + "）不符";
        return false;
    }
    if (!mesh.vertex_bytes.empty())
        cpu.mem->writeBytes(vb_data, mesh.vertex_bytes.data(), mesh.vertex_bytes.size());
    for (std::size_t i = 0; i < mesh.indices.size(); ++i) {
        if (index_bytes == 2u) {
            cpu.mem->wr16(ib_data + static_cast<std::uint32_t>(i) * 2u,
                          static_cast<std::uint16_t>(mesh.indices[i] & 0xFFFFu));
        } else {
            cpu.mem->wr32(ib_data + static_cast<std::uint32_t>(i) * 4u, mesh.indices[i]);
        }
    }
    return true;
}

std::uint32_t duplicateMeshState(X86& cpu, std::uint32_t src_state, std::uint32_t vertex_buffer_object,
                                 std::uint32_t index_buffer_object, std::uint32_t options, std::string* why,
                                 bool* oom) {
    if (oom) *oom = false;
    MeshInfo src;
    if (!meshInfoOfState(cpu, src_state, &src, why)) return 0;

    // 从源状态读回一份模型（顶点字节 / 索引 / 属性 / 声明），再按同一套规则建新状态。
    d3dx9x::Mesh mesh;
    mesh.num_vertices = src.num_vertices;
    mesh.num_faces = src.num_faces;
    mesh.stride = src.stride;
    mesh.fvf = src.fvf;
    std::uint32_t vb_length = 0;
    std::uint32_t vb_data = 0;
    std::uint32_t ib_length = 0;
    std::uint32_t ib_data = 0;
    if (!meshVertexBufferData(cpu, src_state, &vb_length, &vb_data, why)) return 0;
    if (!meshIndexBufferData(cpu, src_state, &ib_length, &ib_data, why)) return 0;
    mesh.vertex_bytes.resize(vb_length);
    if (vb_length) cpu.mem->readBytes(vb_data, mesh.vertex_bytes.data(), vb_length);
    const std::uint32_t index_bytes = (src.index_format == 101u) ? 2u : 4u;
    mesh.indices.resize(ib_length / index_bytes);
    for (std::size_t i = 0; i < mesh.indices.size(); ++i) {
        mesh.indices[i] = (index_bytes == 2u) ? cpu.mem->rd16(ib_data + static_cast<std::uint32_t>(i) * 2u)
                                              : cpu.mem->rd32(ib_data + static_cast<std::uint32_t>(i) * 4u);
    }
    mesh.face_attrib.resize(src.num_faces);
    const std::uint32_t attr = rd(cpu, src_state, kMsAttrBuffer);
    if (attr != 0 && cpu.mem->committed(attr, src.num_faces * 4u)) {
        for (std::uint32_t i = 0; i < src.num_faces; ++i) mesh.face_attrib[i] = cpu.mem->rd32(attr + i * 4u);
    }
    const std::uint32_t decl = rd(cpu, src_state, kMsDecl);
    const std::uint32_t decl_count = rd(cpu, src_state, kMsDeclCount);
    if (decl == 0 || decl_count == 0 || !cpu.mem->committed(decl, decl_count * 8u)) {
        if (why) *why = "ID3DXMesh：源状态块的顶点声明缺失（克隆失败）";
        return 0;
    }
    mesh.elements.resize(decl_count - 1u);
    for (std::uint32_t i = 0; i + 1u < decl_count; ++i) {
        const std::uint32_t at = decl + i * 8u;
        mesh.elements[i].offset = cpu.mem->rd16(at + 2u);
        mesh.elements[i].type = cpu.mem->rd8(at + 4u);
        mesh.elements[i].usage = cpu.mem->rd8(at + 6u);
        mesh.elements[i].usage_index = cpu.mem->rd8(at + 7u);
    }

    const std::uint32_t state = createMeshState(cpu, src.device, vertex_buffer_object, index_buffer_object,
                                                src.index_format, mesh, options, why, oom);
    if (state == 0) return 0;
    if (!uploadMeshData(cpu, state, mesh, why)) {
        // ★ 所有权：本函数**不**接管 `vertex_buffer_object` / `index_buffer_object` 的引用
        //   （失败时由调用方 release，见 `shims/d3dx9_mesh.cpp` 的 `new_state == 0` 分支）。
        //   `destroyMeshState` 会把状态块里记的 VB/IB 引用一起还回去 ⇒ 先把这两个字段清零、
        //   只回收状态块本身，否则调用方再 release 一次就是**双重释放**。
        wr(cpu, state, kMsVertexBuffer, 0u);
        wr(cpu, state, kMsIndexBuffer, 0u);
        destroyMeshState(cpu, state);
        return 0;
    }
    return state;
}

// ---- 单字段查询 ----
std::uint32_t meshNumVertices(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsNumVertices); }
std::uint32_t meshNumFaces(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsNumFaces); }
std::uint32_t meshFvf(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsFvf); }
std::uint32_t meshStride(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsStride); }
std::uint32_t meshOptions(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsOptions); }
std::uint32_t meshDevice(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsDevice); }
std::uint32_t meshVertexBuffer(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsVertexBuffer); }
std::uint32_t meshIndexBuffer(X86& cpu, std::uint32_t state) { return rd(cpu, state, kMsIndexBuffer); }

bool meshVertexBufferData(X86& cpu, std::uint32_t state, std::uint32_t* length, std::uint32_t* data_ea,
                          std::string* why) {
    if (!stateOk(cpu, state, why)) return false;
    const std::uint32_t vb_state = bufferState(cpu, rd(cpu, state, kMsVertexBuffer));
    return d3d9::vertexBufferInfoOfState(cpu, vb_state, length, data_ea, nullptr, why);
}

bool meshIndexBufferData(X86& cpu, std::uint32_t state, std::uint32_t* length, std::uint32_t* data_ea,
                         std::string* why) {
    if (!stateOk(cpu, state, why)) return false;
    const std::uint32_t ib_state = bufferState(cpu, rd(cpu, state, kMsIndexBuffer));
    return d3d9::indexBufferInfoOfState(cpu, ib_state, length, data_ea, nullptr, why);
}

// ---- 属性表 ----
bool meshAttributeTable(X86& cpu, std::uint32_t state, std::vector<AttributeRange>* out, std::string* why) {
    return readRanges(cpu, state, out, why);
}

std::uint32_t meshGetAttributeTable(X86& cpu, std::uint32_t state, std::uint32_t table_ea,
                                    std::uint32_t size_ea, std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    if (size_ea == 0 || !cpu.mem->committed(size_ea, 4)) {
        if (why) *why = "ID3DXMesh::GetAttributeTable：pAttribTableSize 为 NULL / 未提交";
        return kInvalidCall;
    }
    const std::uint32_t count = rd(cpu, state, kMsAttribCount);
    const std::uint32_t table = rd(cpu, state, kMsAttribTable);
    if (table_ea == 0) {
        // 查询模式：只回填数量（D3DX 文档口径）。
        cpu.mem->wr32(size_ea, count);
        return kOk;
    }
    const std::uint32_t capacity = cpu.mem->rd32(size_ea);
    if (capacity < count) {
        cpu.mem->wr32(size_ea, count);
        if (why) *why = "ID3DXMesh::GetAttributeTable：*pAttribTableSize 小于范围数 ⇒ D3DXERR_INVALIDDATA";
        return kMeshInvalidData;
    }
    if (count != 0 && (table == 0 || !cpu.mem->committed(table, count * 0x14u))) {
        if (why) *why = "ID3DXMesh::GetAttributeTable：内部范围表未提交";
        return kFail;
    }
    if (count != 0) cpu.mem->writeBytes(table_ea, cpu.mem->host(table), count * 0x14u);
    cpu.mem->wr32(size_ea, count);
    return kOk;
}

std::uint32_t meshSetAttributeTable(X86& cpu, std::uint32_t state, std::uint32_t table_ea, std::uint32_t count,
                                    std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t num_faces = rd(cpu, state, kMsNumFaces);
    if (count > num_faces) {
        if (why) *why = "ID3DXMesh::SetAttributeTable：范围数大于面数";
        return kInvalidCall;
    }
    if (count != 0 && (table_ea == 0 || !cpu.mem->committed(table_ea, count * 0x14u))) {
        if (why) *why = "ID3DXMesh::SetAttributeTable：pAttribTable 为 NULL / 未提交";
        return kInvalidCall;
    }
    std::vector<AttributeRange> ranges(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t at = table_ea + i * 0x14u;
        ranges[i].attrib_id = cpu.mem->rd32(at + 0x00u);
        ranges[i].face_start = cpu.mem->rd32(at + 0x04u);
        ranges[i].face_count = cpu.mem->rd32(at + 0x08u);
        ranges[i].vertex_start = cpu.mem->rd32(at + 0x0Cu);
        ranges[i].vertex_count = cpu.mem->rd32(at + 0x10u);
        if (ranges[i].face_start + ranges[i].face_count > num_faces) {
            if (why) *why = "ID3DXMesh::SetAttributeTable：范围越出面数";
            return kInvalidCall;
        }
    }
    const std::uint32_t old = rd(cpu, state, kMsAttribTable);
    if (old) cpu.heap->free(old);
    std::uint32_t table = 0;
    if (count != 0) {
        table = cpu.heap->alloc(count * 0x14u, /*zero=*/true);
        if (table == 0) {
            if (why) *why = std::string("ID3DXMesh::SetAttributeTable：分配失败：") + cpu.heap->lastError();
            wr(cpu, state, kMsAttribTable, 0u);
            wr(cpu, state, kMsAttribCount, 0u);
            return kMeshOutOfMemory;
        }
        writeRanges(cpu, table, ranges);
    }
    wr(cpu, state, kMsAttribTable, table);
    wr(cpu, state, kMsAttribCount, count);
    return kOk;
}

// ---- 声明 ----
std::uint32_t meshDeclaration(X86& cpu, std::uint32_t state, std::uint32_t out_ea, std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t decl = rd(cpu, state, kMsDecl);
    const std::uint32_t count = rd(cpu, state, kMsDeclCount);
    if (decl == 0 || count == 0 || !cpu.mem->committed(decl, count * 8u)) {
        if (why) *why = "ID3DXMesh::GetDeclaration：内部声明块缺失";
        return kFail;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, count * 8u)) {
        if (why) *why = "ID3DXMesh::GetDeclaration：pDeclaration 为 NULL / 未提交";
        return kInvalidCall;
    }
    cpu.mem->writeBytes(out_ea, cpu.mem->host(decl), count * 8u);
    return kOk;
}

// ---- 锁定 ----
std::uint32_t meshLockVertexBuffer(X86& cpu, std::uint32_t state, std::uint32_t flags, std::uint32_t out_ea,
                                   std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t vb_state = bufferState(cpu, rd(cpu, state, kMsVertexBuffer));
    return d3d9::vertexBufferLock(cpu, vb_state, /*offset=*/0u, /*size=*/0u, out_ea, flags, why);
}

std::uint32_t meshUnlockVertexBuffer(X86& cpu, std::uint32_t state, std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t vb_state = bufferState(cpu, rd(cpu, state, kMsVertexBuffer));
    return d3d9::vertexBufferUnlock(cpu, vb_state, why);
}

std::uint32_t meshLockIndexBuffer(X86& cpu, std::uint32_t state, std::uint32_t flags, std::uint32_t out_ea,
                                  std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t ib_state = bufferState(cpu, rd(cpu, state, kMsIndexBuffer));
    return d3d9::indexBufferLock(cpu, ib_state, /*offset=*/0u, /*size=*/0u, out_ea, flags, why);
}

std::uint32_t meshUnlockIndexBuffer(X86& cpu, std::uint32_t state, std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t ib_state = bufferState(cpu, rd(cpu, state, kMsIndexBuffer));
    return d3d9::indexBufferUnlock(cpu, ib_state, why);
}

std::uint32_t meshLockAttributeBuffer(X86& cpu, std::uint32_t state, std::uint32_t flags, std::uint32_t out_ea,
                                      std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    const std::uint32_t attr = rd(cpu, state, kMsAttrBuffer);
    if (attr == 0 || !cpu.mem->committed(attr, rd(cpu, state, kMsNumFaces) * 4u)) {
        if (why) *why = "ID3DXMesh::LockAttributeBuffer：属性缓冲缺失";
        return kFail;
    }
    if (rd(cpu, state, kMsAttrLocked) != 0) {
        if (why) *why = "ID3DXMesh::LockAttributeBuffer：属性缓冲已锁（真机也是 D3DERR_INVALIDCALL）";
        return kInvalidCall;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4u)) {
        if (why) *why = "ID3DXMesh::LockAttributeBuffer：ppData 为 NULL / 未提交";
        return kInvalidCall;
    }
    cpu.mem->wr32(out_ea, attr);
    wr(cpu, state, kMsAttrLocked, 1u);
    if (flags != 0u) meshLog("LockAttributeBuffer", "Flags=0x%X 被记录（guest 内存没有 DISCARD/NOOVERWRITE 语义）", flags);
    return kOk;
}

std::uint32_t meshUnlockAttributeBuffer(X86& cpu, std::uint32_t state, std::string* why) {
    if (!stateOk(cpu, state, why)) return kInvalidCall;
    if (rd(cpu, state, kMsAttrLocked) == 0) {
        if (why) *why = "ID3DXMesh::UnlockAttributeBuffer：属性缓冲未锁（真机也是 D3DERR_INVALIDCALL）";
        return kInvalidCall;
    }
    wr(cpu, state, kMsAttrLocked, 0u);
    return kOk;
}

// ---- DrawSubset ----
std::uint32_t meshDrawSubset(X86& cpu, std::uint32_t state, std::uint32_t attrib_id, std::string* why) {
    MeshInfo info;
    if (!meshInfoOfState(cpu, state, &info, why)) return kInvalidCall;
    std::vector<AttributeRange> ranges;
    if (!meshAttributeTable(cpu, state, &ranges, why)) return kFail;
    bool any = false;
    for (const AttributeRange& r : ranges) {
        if (r.attrib_id == attrib_id && r.face_count != 0) {
            any = true;
            break;
        }
    }
    if (!any) {
        // D3DX 文档口径：attribId 没有对应范围 ⇒ 不画任何东西、返回 S_OK。
        meshLog("DrawSubset", "attribId=%u 没有属性范围 ⇒ 什么也不画（S_OK）", attrib_id);
        return kOk;
    }
    constexpr std::uint32_t kPrimTriangleList = 4u;  // D3DPT_TRIANGLELIST
    std::uint32_t hr = d3d9::setFVF(cpu, info.device, info.fvf, why);
    if (hr != kOk) return hr;
    hr = d3d9::setStreamSource(cpu, info.device, 0u, info.vertex_buffer, 0u, info.stride, why);
    if (hr != kOk) return hr;
    hr = d3d9::setIndices(cpu, info.device, info.index_buffer, why);
    if (hr != kOk) return hr;
    for (const AttributeRange& r : ranges) {
        if (r.attrib_id != attrib_id || r.face_count == 0) continue;
        hr = d3d9::drawIndexedPrimitive(cpu, info.device, kPrimTriangleList, /*base_vertex=*/0,
                                        /*min_index=*/0u, info.num_vertices, r.face_start * 3u,
                                        r.face_count, why);
        if (hr != kOk) return hr;
    }
    return kOk;
}

// =====================================================================================
// `D3DXFrameFind`：沿 **guest 侧** D3DXFRAME 树做先序查找（本节点 → 子树 → 兄弟）
// =====================================================================================
namespace {

// guest 的 NUL 结尾串：逐字节 `committed` 校验（safe 模式下 rd8 会 fault，所以先查页再读）。
// ★ 超过 `max_bytes` 仍未终止 ⇒ false（⛔ 不截断后比较：截断前缀会造出**假命中**）。
bool readGuestCString(X86& cpu, std::uint32_t ea, std::uint32_t max_bytes, const char* what,
                      std::string* out, std::string* why) {
    out->clear();
    if (ea == 0) {
        if (why) *why = std::string(what) + " 为 NULL";
        return false;
    }
    for (std::uint32_t i = 0; i < max_bytes; ++i) {
        const std::uint32_t at = ea + i;
        if (at < ea) {
            if (why) *why = std::string(what) + " 越过 4 GiB 地址空间";
            return false;
        }
        if (!cpu.mem->committed(at, 1u)) {
            if (why) *why = std::string(what) + " 在 guest 地址 " + std::to_string(at) + " 处未提交";
            return false;
        }
        const char c = static_cast<char>(cpu.mem->rd8(at));
        if (c == '\0') return true;
        out->push_back(c);
    }
    if (why) *why = std::string(what) + " 超过 " + std::to_string(max_bytes) + " 字节仍未终止";
    return false;
}

// 逐层查找：0 EA = 该链为空（正常终止）；其余任何不可读/超限都是错误（false + why）。
// ★ 兄弟链用**循环**而不是递归：兄弟环不能靠深度上限兜住（同层），只能靠节点上限；
//   若兄弟也递归，一个 10 万节点的环会先把**宿主栈**打爆（响亮失败变成 SIGSEGV）。
//   深度上限只量**子帧嵌套**（真树的深度）；子帧递归深度 ≤ 64，宿主栈有界。
bool frameFindWalk(X86& cpu, std::uint32_t frame, std::uint32_t depth, std::uint32_t* visited,
                   const std::string& name, std::uint32_t* out, std::string* why) {
    for (std::uint32_t node = frame; node != 0;) {
        if (depth > kFrameFindMaxDepth) {
            if (why)
                *why = "帧树超过深度上限 " + std::to_string(kFrameFindMaxDepth) + "（guest 环 / 畸形树？）";
            return false;
        }
        if (*visited >= kFrameFindMaxNodes) {
            if (why)
                *why = "帧树访问节点数超过上限 " + std::to_string(kFrameFindMaxNodes) +
                       "（guest 环 / 畸形树？）";
            return false;
        }
        ++*visited;
        if (!cpu.mem->committed(node, kFrameBytes)) {
            if (why)
                *why = "帧节点 " + std::to_string(node) + " 未提交（不足 D3DXFRAME 的 0x50 字节）";
            return false;
        }
        std::string node_name;
        if (!readGuestCString(cpu, cpu.mem->rd32(node + kFrameNameOff), kFrameFindMaxNameBytes,
                              "D3DXFRAME.Name", &node_name, why))
            return false;
        if (node_name == name) {
            *out = node;
            return true;
        }
        // ★ 次序写死：本节点（上面）→ FirstChild 子树 → 下一个 Sibling。重复名 ⇒ 先序第一个命中。
        if (!frameFindWalk(cpu, cpu.mem->rd32(node + kFrameFirstChildOff), depth + 1u, visited, name, out,
                           why))
            return false;
        if (*out != 0) return true;
        node = cpu.mem->rd32(node + kFrameSiblingOff);
    }
    return true;
}

}  // namespace

bool frameFind(X86& cpu, std::uint32_t root_ea, std::uint32_t name_ea, std::uint32_t* out,
               std::string* why) {
    if (out == nullptr) {
        if (why) *why = "D3DXFrameFind：结果出参为空";
        return false;
    }
    *out = 0;
    if (!cpu.mem) {
        if (why) *why = "D3DXFrameFind：guest 内存未就绪";
        return false;
    }
    if (root_ea == 0) {
        if (why) *why = "D3DXFrameFind：pFrameRoot 为 NULL";
        return false;
    }
    if (!cpu.mem->committed(root_ea, kFrameBytes)) {
        if (why)
            *why = "D3DXFrameFind：pFrameRoot=" + std::to_string(root_ea) + " 不是可读的 D3DXFRAME";
        return false;
    }
    std::string name;
    if (!readGuestCString(cpu, name_ea, kFrameFindMaxNameBytes, "D3DXFrameFind 的 pName", &name, why))
        return false;
    if (name.empty()) {
        if (why) *why = "D3DXFrameFind：pName 为空串";
        return false;
    }
    std::uint32_t visited = 0;
    if (!frameFindWalk(cpu, root_ea, /*depth=*/0u, &visited, name, out, why)) {
        *out = 0;
        return false;
    }
    return true;  // 命中（*out = frame）/ 未命中（*out = 0）由遍历写定
}

}  // namespace d3dx9
}  // namespace lift
