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
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "core/com.h"
#include "win32-obj/d3d9.h"  // 设备对象 EA → 设备状态块 EA（`deviceStateOf`）；pipeline 接口要的是后者
#include "win32-obj/d3d9_pipeline.h"
#include "win32-obj/d3dx9_mesh.h"
#include "win32-obj/d3dx9_sprite.h"  // kOk / kInvalidArg / kInvalidCall / kFail（同一套 HRESULT，⛔ 不重定义）
#include "win32-obj/d3dx9_x.h"
#include "core/heap.h"
#include "core/d3d_log.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/x86.h"

namespace lift {
namespace d3dx9 {
namespace {

// ★ 逐调用日志 = **编译期开关** `LIFT_D3D9_LOG`（`core/d3d_log.h`），**默认 OFF**：
//   OFF 档调用点整体消失（实参不求值）；ON 档 + `--log-level debug` 才可见。
#if LIFT_D3D9_LOG_ON
[[maybe_unused]] void meshLogImpl(const char* method, const char* fmt, ...) {
    // ★ 逐调用日志在 Debug ⇒ 默认 warn 下不可见；先判可见性再拼前缀。
    if (!logVisible(LogLevel::Debug, LogD3dx9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3dx9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Debug, LogD3dx9, prefix, fmt, ap);
    va_end(ap);
}
#define meshLog(...) meshLogImpl(__VA_ARGS__)
#else
#define meshLog(...) ((void)sizeof(::lift::d3d_log_detail::discard(__VA_ARGS__)))
#endif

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

// =====================================================================================
// FVF → 交错属性布局（`D3DFVF_*`；SDK d3d9types.h / d3dx9mesh.h）
//
// ★ 为什么需要它：`CloneMeshFVF` 的"加 NORMAL"必须知道 NORMAL **插在哪**——D3D 的 FVF
//   布局顺序固定为 POSITION(+blend) → NORMAL → PSIZE → DIFFUSE → SPECULAR → TEXCOORD0..n，
//   所以"加 NORMAL"不是简单地在尾部追 12 字节，而是**中间插入**、其后属性整体后移 12。
// ★ 类型/用途是 D3DDECLTYPE / D3DDECLUSAGE 的枚举值（写进 GetDeclaration）。
// ★ 本模块只做**字节布局**：不解释混合权重 / 顶点色 / 纹理坐标的语义（流水线那侧的事）。
// =====================================================================================
constexpr std::uint32_t kDeclTypeFloat1 = 0;
constexpr std::uint32_t kDeclTypeFloat2 = 1;
constexpr std::uint32_t kDeclTypeFloat3 = 2;
constexpr std::uint32_t kDeclTypeFloat4 = 3;
constexpr std::uint32_t kDeclTypeD3dColor = 4;
constexpr std::uint32_t kDeclUsagePosition = 0;
constexpr std::uint32_t kDeclUsageBlendWeight = 1;
constexpr std::uint32_t kDeclUsageNormal = 3;
constexpr std::uint32_t kDeclUsagePSize = 4;
constexpr std::uint32_t kDeclUsageTexCoord = 5;
constexpr std::uint32_t kDeclUsagePositionT = 9;
constexpr std::uint32_t kDeclUsageColor = 10;

struct FvfAttr {
    std::uint32_t offset = 0;
    std::uint32_t bytes = 0;
    std::uint32_t type = 0;         // D3DDECLTYPE
    std::uint32_t usage = 0;        // D3DDECLUSAGE
    std::uint32_t usage_index = 0;  // D3DDECLUSAGE 的 index
};

std::string hexFvf(std::uint32_t value) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", value);
    return std::string(buf);
}

const FvfAttr* findFvfAttr(const std::vector<FvfAttr>& layout, std::uint32_t usage,
                           std::uint32_t usage_index) {
    for (const FvfAttr& a : layout)
        if (a.usage == usage && a.usage_index == usage_index) return &a;
    return nullptr;
}

// `fvf` 的规范交错布局；算出的 stride 必须等于 `stride`（否则说明 FVF 与 mesh 的顶点步长
// 互相矛盾 ⇒ 拒绝，⛔ 不按"差不多"的布局硬拷）。失败 ⇒ false + why（点名字段）。
bool fvfLayout(std::uint32_t fvf, std::uint32_t stride, std::vector<FvfAttr>* out, std::string* why) {
    out->clear();
    std::uint32_t offset = 0;
    auto add = [&](std::uint32_t bytes, std::uint32_t type, std::uint32_t usage,
                   std::uint32_t usage_index) {
        FvfAttr a;
        a.offset = offset;
        a.bytes = bytes;
        a.type = type;
        a.usage = usage;
        a.usage_index = usage_index;
        out->push_back(a);
        offset += bytes;
    };
    const std::uint32_t position = fvf & kD3dFvfPositionMask;
    switch (position) {
        case kD3dFvfXyz:  // XYZ
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            break;
        case 0x004u:  // XYZRHW（预变换：4 个 float）
            add(16u, kDeclTypeFloat4, kDeclUsagePositionT, 0u);
            break;
        case 0x006u:  // XYZB1（3 float + 1 个混合权重）
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(4u, kDeclTypeFloat1, kDeclUsageBlendWeight, 0u);
            break;
        case 0x008u:  // XYZB2
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(8u, kDeclTypeFloat2, kDeclUsageBlendWeight, 0u);
            break;
        case 0x00Au:  // XYZB3
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(12u, kDeclTypeFloat3, kDeclUsageBlendWeight, 0u);
            break;
        case 0x00Cu:  // XYZB4
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(16u, kDeclTypeFloat4, kDeclUsageBlendWeight, 0u);
            break;
        case 0x00Eu:  // XYZB5（5 个权重 ⇒ FLOAT4 + FLOAT1；declaration 里拆两项）
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(16u, kDeclTypeFloat4, kDeclUsageBlendWeight, 0u);
            add(4u, kDeclTypeFloat1, kDeclUsageBlendWeight, 1u);
            break;
        default:
            if (why)
                *why = "FVF " + hexFvf(fvf) + " 的位置分量无效（D3DFVF_POSITION_MASK=0x" +
                       hexFvf(position).substr(2) + "）";
            return false;
    }
    if ((fvf & kD3dFvfNormal) != 0) add(12u, kDeclTypeFloat3, kDeclUsageNormal, 0u);
    if ((fvf & kD3dFvfPSize) != 0) add(4u, kDeclTypeFloat1, kDeclUsagePSize, 0u);
    if ((fvf & kD3dFvfDiffuse) != 0) add(4u, kDeclTypeD3dColor, kDeclUsageColor, 0u);
    if ((fvf & kD3dFvfSpecular) != 0) add(4u, kDeclTypeD3dColor, kDeclUsageColor, 1u);
    const std::uint32_t tex_count = (fvf & kD3dFvfTexCountMask) >> 8u;
    for (std::uint32_t i = 0; i < tex_count; ++i) {
        // 每套纹理坐标的"大小码"占 16+2i 的两位。SDK 的编码不是直觉顺序：
        //   D3DFVF_TEXCOORDSIZE1 = D3DFVF_TEXTUREFORMAT1(3) << …  ⇒ 码 3 = 1 float
        //   D3DFVF_TEXCOORDSIZE2 = D3DFVF_TEXTUREFORMAT2(0)       ⇒ 码 0 = 2 floats（缺省）
        //   D3DFVF_TEXCOORDSIZE3 = D3DFVF_TEXTUREFORMAT3(1) << …  ⇒ 码 1 = 3 floats
        //   D3DFVF_TEXCOORDSIZE4 = D3DFVF_TEXTUREFORMAT4(2) << …  ⇒ 码 2 = 4 floats
        // 依据：MS Learn《D3DFVF_TEXCOORDSIZEN》的 D3DFVF_TEXTUREFORMAT1..4 常量。
        const std::uint32_t size_code = (fvf >> (16u + 2u * i)) & 0x3u;
        const std::uint32_t floats = size_code == 0u ? 2u : size_code == 1u ? 3u : size_code == 2u ? 4u : 1u;
        add(floats * 4u, kDeclTypeFloat1 + floats - 1u, kDeclUsageTexCoord, i);
    }
    if (offset != stride) {
        if (why)
            *why = "FVF " + hexFvf(fvf) + " 的布局算出 stride " + std::to_string(offset) + "，与 mesh 的 " +
                   std::to_string(stride) + " 不符";
        return false;
    }
    return true;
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

// =====================================================================================
// `CloneMeshFVF` 的"加 NORMAL"加宽（源无 NORMAL、目标 = 源|D3DFVF_NORMAL）
// =====================================================================================
std::uint32_t cloneMeshAddNormal(X86& cpu, std::uint32_t src_state, std::uint32_t vertex_buffer_object,
                                 std::uint32_t index_buffer_object, std::uint32_t options, std::string* why,
                                 bool* oom) {
    if (oom) *oom = false;
    MeshInfo src;
    if (!meshInfoOfState(cpu, src_state, &src, why)) return 0;
    if ((src.fvf & kD3dFvfNormal) != 0) {
        if (why)
            *why = "加宽克隆要求源 FVF 没有 NORMAL（源 " + hexFvf(src.fvf) + "）；同布局克隆走 duplicateMeshState";
        return 0;
    }
    const std::uint32_t dst_fvf = src.fvf | kD3dFvfNormal;
    const std::uint32_t dst_stride = src.stride + 12u;
    std::vector<FvfAttr> src_layout;
    std::vector<FvfAttr> dst_layout;
    if (!fvfLayout(src.fvf, src.stride, &src_layout, why)) return 0;
    if (!fvfLayout(dst_fvf, dst_stride, &dst_layout, why)) return 0;

    std::uint32_t vb_length = 0;
    std::uint32_t vb_data = 0;
    std::uint32_t ib_length = 0;
    std::uint32_t ib_data = 0;
    if (!meshVertexBufferData(cpu, src_state, &vb_length, &vb_data, why)) return 0;
    if (!meshIndexBufferData(cpu, src_state, &ib_length, &ib_data, why)) return 0;
    if (vb_length != src.num_vertices * src.stride) {
        if (why)
            *why = "源 VB 长度 " + std::to_string(vb_length) + " 与 num_vertices*stride（" +
                   std::to_string(src.num_vertices * src.stride) + "）不符";
        return 0;
    }
    const std::uint32_t index_bytes = (src.index_format == 101u) ? 2u : 4u;
    const std::uint32_t want_ib = src.num_faces * 3u * index_bytes;
    if (ib_length != want_ib) {
        if (why)
            *why = "源 IB 长度 " + std::to_string(ib_length) + " 与 num_faces*3*" + std::to_string(index_bytes) +
                   "（" + std::to_string(want_ib) + "）不符";
        return 0;
    }

    d3dx9x::Mesh mesh;
    mesh.num_vertices = src.num_vertices;
    mesh.num_faces = src.num_faces;
    mesh.stride = dst_stride;
    mesh.fvf = dst_fvf;
    mesh.elements.resize(dst_layout.size());
    for (std::size_t i = 0; i < dst_layout.size(); ++i) {
        mesh.elements[i].offset = dst_layout[i].offset;
        mesh.elements[i].type = dst_layout[i].type;
        mesh.elements[i].usage = dst_layout[i].usage;
        mesh.elements[i].usage_index = dst_layout[i].usage_index;
    }
    // 新缓冲全 0 ⇒ 新 NORMAL 初值 (0,0,0)（ComputeNormals 之前读到 0 是本线的显式判据）。
    mesh.vertex_bytes.assign(static_cast<std::size_t>(src.num_vertices) * dst_stride, 0u);
    for (std::uint32_t v = 0; v < src.num_vertices; ++v) {
        for (const FvfAttr& attr : src_layout) {
            const FvfAttr* dst_attr = findFvfAttr(dst_layout, attr.usage, attr.usage_index);
            if (dst_attr == nullptr || dst_attr->bytes != attr.bytes) {
                if (why)
                    *why = "加宽克隆：源属性（usage " + std::to_string(attr.usage) + " index " +
                           std::to_string(attr.usage_index) + "，" + std::to_string(attr.bytes) +
                           " 字节）在目标 FVF " + hexFvf(dst_fvf) + " 里没有同尺寸的落点";
                return 0;
            }
            const std::uint32_t from = vb_data + v * src.stride + attr.offset;
            const std::uint32_t at = v * dst_stride + dst_attr->offset;
            cpu.mem->readBytes(from, mesh.vertex_bytes.data() + at, attr.bytes);
        }
    }
    mesh.indices.resize(static_cast<std::size_t>(src.num_faces) * 3u);
    for (std::size_t i = 0; i < mesh.indices.size(); ++i) {
        mesh.indices[i] = (index_bytes == 2u) ? cpu.mem->rd16(ib_data + static_cast<std::uint32_t>(i) * 2u)
                                              : cpu.mem->rd32(ib_data + static_cast<std::uint32_t>(i) * 4u);
    }
    mesh.face_attrib.resize(src.num_faces);
    const std::uint32_t attr = rd(cpu, src_state, kMsAttrBuffer);
    if (attr == 0 || !cpu.mem->committed(attr, src.num_faces * 4u)) {
        if (why) *why = "加宽克隆：源属性缓冲缺失";
        return 0;
    }
    for (std::uint32_t i = 0; i < src.num_faces; ++i) mesh.face_attrib[i] = cpu.mem->rd32(attr + i * 4u);

    const std::uint32_t state = createMeshState(cpu, src.device, vertex_buffer_object, index_buffer_object,
                                                src.index_format, mesh, options, why, oom);
    if (state == 0) return 0;
    auto abandon = [&]() {
        // 所有权口径与 `duplicateMeshState` 相同：失败时调用方自己 release VB/IB。
        wr(cpu, state, kMsVertexBuffer, 0u);
        wr(cpu, state, kMsIndexBuffer, 0u);
        destroyMeshState(cpu, state);
        return 0u;
    };
    if (!uploadMeshData(cpu, state, mesh, why)) return abandon();
    // 属性范围表**原样**复制源的（`createMeshState` 按 face_attrib 重建；guest 若用
    // `SetAttributeTable` 改过表，两张表可能不同 ⇒ 加宽的语义是"换顶点布局、其余不动"）。
    std::vector<AttributeRange> src_ranges;
    if (!readRanges(cpu, src_state, &src_ranges, why)) return abandon();
    const std::uint32_t old_table = rd(cpu, state, kMsAttribTable);
    std::uint32_t table = 0;
    if (!src_ranges.empty()) {
        table = cpu.heap->alloc(static_cast<std::uint32_t>(src_ranges.size()) * 0x14u, /*zero=*/true);
        if (table == 0) {
            if (why) *why = std::string("加宽克隆：复制属性范围表失败：") + cpu.heap->lastError();
            if (oom) *oom = true;
            return abandon();
        }
        if (!writeRanges(cpu, table, src_ranges)) {
            if (why) *why = "加宽克隆：写属性范围表失败";
            cpu.heap->free(table);
            return abandon();
        }
    }
    if (old_table) cpu.heap->free(old_table);
    wr(cpu, state, kMsAttribTable, table);
    wr(cpu, state, kMsAttribCount, static_cast<std::uint32_t>(src_ranges.size()));
    return state;
}

// =====================================================================================
// `D3DXComputeNormals`：逐面法线 → 按顶点号累加 → 归一化写回 NORMAL
//
// ★ 算法是本线的**最小实现**（真 DLL 未对拍，`residual-api/3d-gap.md` §6 #2 待核）：
//   面法线 = `cross(p1-p0, p2-p0)`（LH + 默认 CW 前向），**先归一化面法线**再按顶点号累加
//   ⇒ 每个相邻面等权（⛔ 不做面积加权 / adjacency / point reps）；**同一个顶点号**的角共用一条法线；
//   累加向量最后再归一化（零向量 = 没有被任何面引用，保留 (0,0,0) + warn）。
// ★ `pAdjacency != 0` 被忽略但**必须留痕**（warn），⛔ 不静默当成"用过了"。
// =====================================================================================
namespace {

float readGuestFloat(X86& cpu, std::uint32_t ea) {
    const std::uint32_t bits = cpu.mem->rd32(ea);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

void writeGuestFloat(X86& cpu, std::uint32_t ea, float f) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    cpu.mem->wr32(ea, bits);
}

}  // namespace

std::uint32_t computeNormals(X86& cpu, std::uint32_t state, std::uint32_t adjacency_ea, std::string* why) {
    MeshInfo info;
    if (!meshInfoOfState(cpu, state, &info, why)) return kInvalidCall;
    if ((info.fvf & kD3dFvfNormal) == 0) {
        if (why)
            *why = "mesh 的 FVF " + hexFvf(info.fvf) + " 没有 D3DFVF_NORMAL（游戏先 CloneMeshFVF 加宽到 " +
                   hexFvf(info.fvf | kD3dFvfNormal) + "；本 shim 不替你换布局）";
        return kMeshInvalidData;
    }
    std::vector<FvfAttr> layout;
    if (!fvfLayout(info.fvf, info.stride, &layout, why)) return kMeshInvalidData;
    const FvfAttr* normal = findFvfAttr(layout, kDeclUsageNormal, 0u);
    if (normal == nullptr || normal->bytes != 12u || normal->offset + 12u > info.stride) {
        if (why) *why = "mesh 的 NORMAL 分量不可写（FVF " + hexFvf(info.fvf) + "，stride " +
                        std::to_string(info.stride) + "）";
        return kMeshInvalidData;
    }
    if (layout.empty() || layout.front().bytes < 12u) {
        if (why) *why = "mesh 的 FVF " + hexFvf(info.fvf) + " 没有可读的 POSITION（前 3 个 float）";
        return kMeshInvalidData;
    }

    std::uint32_t vb_length = 0;
    std::uint32_t vb_data = 0;
    std::uint32_t ib_length = 0;
    std::uint32_t ib_data = 0;
    if (!meshVertexBufferData(cpu, state, &vb_length, &vb_data, why)) return kMeshInvalidData;
    if (!meshIndexBufferData(cpu, state, &ib_length, &ib_data, why)) return kMeshInvalidData;
    if (vb_length != info.num_vertices * info.stride) {
        if (why)
            *why = "VB 长度 " + std::to_string(vb_length) + " 与 num_vertices*stride（" +
                   std::to_string(info.num_vertices * info.stride) + "）不符（不可写）";
        return kMeshInvalidData;
    }
    const std::uint32_t index_bytes = (info.index_format == 101u) ? 2u : 4u;
    const std::uint32_t want_ib = info.num_faces * 3u * index_bytes;
    if (ib_length != want_ib) {
        if (why)
            *why = "IB 长度 " + std::to_string(ib_length) + " 与 num_faces*3*" + std::to_string(index_bytes) +
                   "（" + std::to_string(want_ib) + "）不符";
        return kMeshInvalidData;
    }
    std::vector<std::uint32_t> indices(static_cast<std::size_t>(info.num_faces) * 3u);
    for (std::size_t i = 0; i < indices.size(); ++i) {
        indices[i] = (index_bytes == 2u) ? cpu.mem->rd16(ib_data + static_cast<std::uint32_t>(i) * 2u)
                                         : cpu.mem->rd32(ib_data + static_cast<std::uint32_t>(i) * 4u);
        if (indices[i] >= info.num_vertices) {
            if (why)
                *why = "索引 " + std::to_string(indices[i]) + "（面 " + std::to_string(i / 3u) + " 的第 " +
                       std::to_string(i % 3u) + " 个角）越界（num_vertices=" +
                       std::to_string(info.num_vertices) + "）";
            return kMeshInvalidData;
        }
    }

    struct Vec3 {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };
    std::vector<Vec3> acc(info.num_vertices);
    const std::uint32_t position_offset = layout.front().offset;  // FVF 的首项 = 位置（XYZ 在前 3 个 float）
    for (std::uint32_t face = 0; face < info.num_faces; ++face) {
        const std::uint32_t i0 = indices[face * 3u + 0u];
        const std::uint32_t i1 = indices[face * 3u + 1u];
        const std::uint32_t i2 = indices[face * 3u + 2u];
        const std::uint32_t at0 = vb_data + i0 * info.stride + position_offset;
        const std::uint32_t at1 = vb_data + i1 * info.stride + position_offset;
        const std::uint32_t at2 = vb_data + i2 * info.stride + position_offset;
        const float ax = readGuestFloat(cpu, at1 + 0u) - readGuestFloat(cpu, at0 + 0u);
        const float ay = readGuestFloat(cpu, at1 + 4u) - readGuestFloat(cpu, at0 + 4u);
        const float az = readGuestFloat(cpu, at1 + 8u) - readGuestFloat(cpu, at0 + 8u);
        const float bx = readGuestFloat(cpu, at2 + 0u) - readGuestFloat(cpu, at0 + 0u);
        const float by = readGuestFloat(cpu, at2 + 4u) - readGuestFloat(cpu, at0 + 4u);
        const float bz = readGuestFloat(cpu, at2 + 8u) - readGuestFloat(cpu, at0 + 8u);
        // ★ 本线的选择：cross(p1-p0, p2-p0)（LH + 默认 CW 前向；符号待核，见文件头的偏差说明）。
        const float cx = ay * bz - az * by;
        const float cy = az * bx - ax * bz;
        const float cz = ax * by - ay * bx;
        const float len2 = cx * cx + cy * cy + cz * cz;
        if (!(len2 > 0.0f)) {  // 0 / NaN（共线 / 重合顶点）
            if (why)
                *why = "第 " + std::to_string(face) + " 面退化（法线叉乘为零 / 非有限：三个顶点共线或重合）";
            return kMeshInvalidData;
        }
        // ★ **先把面法线归一化再加权** ⇒ 每个相邻面对顶点的贡献等权（⛔ 不是面积加权：
        //   面积加权只差在"叉乘长度"，与真 DLL 是否一致未取证 —— `residual-api/3d-gap.md` §6 #2）。
        const float face_inv = 1.0f / std::sqrt(len2);
        const float nx = cx * face_inv;
        const float ny = cy * face_inv;
        const float nz = cz * face_inv;
        acc[i0].x += nx;
        acc[i0].y += ny;
        acc[i0].z += nz;
        acc[i1].x += nx;
        acc[i1].y += ny;
        acc[i1].z += nz;
        acc[i2].x += nx;
        acc[i2].y += ny;
        acc[i2].z += nz;
    }

    std::uint32_t unreferenced = 0;
    for (std::uint32_t v = 0; v < info.num_vertices; ++v) {
        const Vec3& a = acc[v];
        const float len2 = a.x * a.x + a.y * a.y + a.z * a.z;
        float nx = 0.0f;
        float ny = 0.0f;
        float nz = 0.0f;
        if (len2 > 0.0f) {
            const float inv = 1.0f / std::sqrt(len2);
            nx = a.x * inv;
            ny = a.y * inv;
            nz = a.z * inv;
        } else {
            // 没有被任何面引用的顶点：真 D3DX 的取值未取证 ⇒ 保留 (0,0,0) 并留痕（⛔ 不编一个方向）。
            ++unreferenced;
        }
        const std::uint32_t at = vb_data + v * info.stride + normal->offset;
        writeGuestFloat(cpu, at + 0u, nx);
        writeGuestFloat(cpu, at + 4u, ny);
        writeGuestFloat(cpu, at + 8u, nz);
    }
    if (unreferenced != 0) {
        meshWarn("D3DXComputeNormals", "%u 个顶点没有被任何面引用 ⇒ NORMAL 保留 (0,0,0)（真 DLL 行为未取证）",
                 unreferenced);
    }
    if (adjacency_ea != 0) {
        // 真 D3DX 用 adjacency 做 point reps / 平滑分组；本线**不做**，只按顶点号等权平均。
        meshWarn("D3DXComputeNormals",
                 "pAdjacency=0x%08X 被忽略（本线不做 adjacency / point reps；NORMAL = 逐顶点等权平均的面法线）",
                 adjacency_ea);
    }
    meshLog("D3DXComputeNormals", "mesh 0x%08X：%u 面 / %u 顶点 ⇒ NORMAL（FVF %s，偏移 %u）", state,
            info.num_faces, info.num_vertices, hexFvf(info.fvf).c_str(), normal->offset);
    return kOk;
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
    // ★ 两个**句柄不是同一个东西**，别混用（这就是修前 540 次 DrawSubset 失败的全部原因）：
    //   · `MeshInfo::device`（状态块 `kMsDevice`）= **IDirect3DDevice9 对象 EA** —— `GetDevice`
    //     （`meshDevice` → shims 的 `GetDevice`）必须原样回答它，`CloneMeshFVF` / `CreateVertexBuffer`
    //     那几条也拿它建 VB/IB；所以这一格**不能**改存状态块。
    //   · `d3d9::setFVF` / `setStreamSource` / `setIndices` / `drawIndexedPrimitive` 的 `dev` =
    //     **设备状态块 EA**（`'D9D1'`；`+56` 才是流水线状态块 EA，见 `d3d9_pipeline.h` 的方法段）。
    //   两者差一次 `userOf` 解析。修前直接把对象 EA 当状态块传 ⇒ `pipelineOf` 读的是
    //   `对象 + 56`（不是 `状态块 + 56`）⇒ magic 检查必然失败；实测该格读成
    //   `0x7FFE1860`（shim 桩页里的地址）、`magic = 0x00000000 ≠ 'DL01'`，而
    //   `deviceStateOf(对象)` 给出的状态块 `+56` 才是那条 magic 正确的流水线块。
    //   ⇒ 每次 DrawSubset 解析一次：热路径用 `deviceStateOf`（不填整份 DeviceInfo），
    //     失败才走 `deviceInfo` 取诊断串（它必然也失败 ⇒ 逐字一致）。
    std::uint32_t dev_state = 0;
    if (!d3d9::deviceStateOf(cpu, info.device, &dev_state)) {
        d3d9::DeviceInfo diag;
        std::string dev_why;
        (void)d3d9::deviceInfo(cpu, info.device, &diag, &dev_why);
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "ID3DXMesh::DrawSubset：mesh 记录的设备对象 0x%08X 不是可用的 IDirect3DDevice9（%s）",
                      info.device, dev_why.c_str());
        if (why) *why = buf;
        return kInvalidCall;
    }
    constexpr std::uint32_t kPrimTriangleList = 4u;  // D3DPT_TRIANGLELIST
    std::uint32_t hr = d3d9::setFVF(cpu, dev_state, info.fvf, why);
    if (hr != kOk) return hr;
    hr = d3d9::setStreamSource(cpu, dev_state, 0u, info.vertex_buffer, 0u, info.stride, why);
    if (hr != kOk) return hr;
    hr = d3d9::setIndices(cpu, dev_state, info.index_buffer, why);
    if (hr != kOk) return hr;
    for (const AttributeRange& r : ranges) {
        if (r.attrib_id != attrib_id || r.face_count == 0) continue;
        hr = d3d9::drawIndexedPrimitive(cpu, dev_state, kPrimTriangleList, /*base_vertex=*/0,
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
