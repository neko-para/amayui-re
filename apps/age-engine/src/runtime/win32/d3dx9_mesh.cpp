// age-engine Win32 semantic layer: D3DX9 Batch 2d/2e mesh support.
//
//   D3DXComputeNormals                    (CPU per-vertex normals from VB/IB)
//   D3DXLoadMeshHierarchyFromXInMemory    (text/binary/MSZip .x + guest
//                                          ID3DXAllocateHierarchy callbacks)
//   ID3DXMesh (29-slot SDK vtable, 0x00..0x70)
//
// Everything is headless: mesh state, vertex/index buffers and attribute data
// live in guest memory and the ID3DXMesh object is an ordinary ComRegistry
// object.  Vertex data is opaque bytes here; D3DXComputeNormals interprets the
// FVF layout.  DrawSubset binds the mesh FVF/stream/indices and issues one
// IDirect3DDevice9::DrawIndexedPrimitive per matching D3DXATTRIBUTERANGE
// through the age-engine d3d9 pipeline; unimplemented slots stay auto-traps.
//
// Ownership: an ID3DXMesh state block owns one reference to its VB and IB
// objects.  On refcount zero the ComRegistry calls destroy_mesh_state outside
// its lock; the state releases its attribute/declaration/table blocks and then
// releases VB/IB using the generation recorded when the mesh was built.

#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "runtime/com.h"
#include "runtime/d3dx9_x.h"
#include "runtime/guest_call.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/win32/d3d9_com.h"
#include "win32_com_thunks.hpp"
#include "win32_shims.hpp"

namespace age::runtime::win32::d3dx9_43 {
namespace {

constexpr std::uint32_t kSOk = 0u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kFail = 0x80004005u;
constexpr std::uint32_t kOutOfMemory = 0x8007000Eu;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kD3dxErrInvalidData = 0x88760B59u;

// ---- FVF bits (SDK d3d9types.h) -------------------------------------------
constexpr std::uint32_t kFvfPositionMask = 0x00Eu;
constexpr std::uint32_t kFvfXyz = 0x002u;
constexpr std::uint32_t kFvfNormal = 0x010u;
constexpr std::uint32_t kFvfPSize = 0x020u;
constexpr std::uint32_t kFvfDiffuse = 0x040u;
constexpr std::uint32_t kFvfSpecular = 0x080u;
constexpr std::uint32_t kFvfTexCountMask = 0xF00u;

// ---- D3DDECLTYPE / D3DDECLUSAGE enum values --------------------------------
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

// ---- D3DXMESH_* options ----------------------------------------------------
constexpr std::uint32_t kD3dxMesh32Bit = 0x0001u;
constexpr std::uint32_t kD3dxMeshVbSystemMem = 0x0010u;
constexpr std::uint32_t kD3dxMeshVbManaged = 0x0020u;
constexpr std::uint32_t kD3dxMeshVbWriteOnly = 0x0040u;
constexpr std::uint32_t kD3dxMeshVbDynamic = 0x0080u;
constexpr std::uint32_t kD3dxMeshIbSystemMem = 0x0100u;
constexpr std::uint32_t kD3dxMeshIbManaged = 0x0200u;
constexpr std::uint32_t kD3dxMeshIbWriteOnly = 0x0400u;
constexpr std::uint32_t kD3dxMeshIbDynamic = 0x0800u;

constexpr std::uint32_t kD3dPoolDefault = 0u;
constexpr std::uint32_t kD3dPoolManaged = 1u;
constexpr std::uint32_t kD3dPoolSystemMem = 2u;
constexpr std::uint32_t kD3dUsageWriteOnly = 0x0008u;
constexpr std::uint32_t kD3dUsageDynamic = 0x0200u;
constexpr std::uint32_t kD3dFmtIndex16 = 101u;
constexpr std::uint32_t kD3dFmtIndex32 = 102u;

constexpr std::uint32_t kNoParent = 0xFFFFFFFFu;
constexpr std::uint32_t kMaxXFileBytes = 64u * 1024u * 1024u;
constexpr std::uint32_t kMaxNameBytes = 4096u;

constexpr std::uint32_t kMeshMagic = 0x3148534Du;  // 'MSH1'
constexpr std::uint32_t kMeshStateBytes = 72u;
enum MeshStateOff : std::uint32_t {
    kMsMagic = 0,
    kMsDevice = 4,
    kMsNumVertices = 8,
    kMsNumFaces = 12,
    kMsStride = 16,
    kMsFvf = 20,
    kMsOptions = 24,
    kMsVertexBuffer = 28,
    kMsVertexGeneration = 32,
    kMsIndexBuffer = 36,
    kMsIndexGeneration = 40,
    kMsIndexFormat = 44,
    kMsAttribTable = 48,
    kMsAttribCount = 52,
    kMsAttrBuffer = 56,
    kMsDecl = 60,
    kMsDeclCount = 64,
    kMsAttrLocked = 68,
};

constexpr std::uint32_t kFrameBytes = 0x50u;

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
// IID_ID3DXBaseMesh = {7ED943DD-52E8-40B5-A8D8-76685C406330}
constexpr std::uint8_t kIidID3DXBaseMesh[16] = {
    0xDD, 0x43, 0xD9, 0x7E, 0xE8, 0x52, 0xB5, 0x40,
    0xA8, 0xD8, 0x76, 0x68, 0x5C, 0x40, 0x63, 0x30};
// IID_ID3DXMesh = {4020E5C2-1403-4929-883F-E2E849FAC195}
constexpr std::uint8_t kIidID3DXMesh[16] = {
    0xC2, 0xE5, 0x20, 0x40, 0x03, 0x14, 0x29, 0x49,
    0x88, 0x3F, 0xE2, 0xE8, 0x49, 0xFA, 0xC1, 0x95};

[[noreturn]] void mesh_abort(const char* method, const char* what,
                             std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: d3dx9_43!%s: %s (0x%08X)\n", method,
                 what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

void mesh_warn(const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "age-engine win32 shim: d3dx9_43!%s: ", method);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}

bool iids_equal(const std::uint8_t got[16], const std::uint8_t want[16]) {
    return std::memcmp(got, want, 16u) == 0;
}

bool read_guest_bytes(ThreadCtx& thread, std::uint32_t ea, void* out,
                      std::uint32_t size) {
    if (thread.process == nullptr || out == nullptr) return false;
    if (!thread.process->memory().range_readable(ea, size)) return false;
    if (size != 0u) {
        std::memcpy(out, thread.process->memory().base() + ea, size);
    }
    return true;
}

bool write_guest_bytes(ThreadCtx& thread, std::uint32_t ea, const void* in,
                       std::uint32_t size) {
    if (thread.process == nullptr || in == nullptr) return false;
    if (!thread.process->memory().range_writable(ea, size)) return false;
    if (size != 0u) {
        std::memcpy(thread.process->memory().base() + ea, in, size);
    }
    return true;
}

bool commit_guest(ThreadCtx& thread, std::uint32_t ea, std::uint32_t bytes) {
    if (thread.process == nullptr || ea == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    const std::uint32_t page_base = ea & ~4095u;
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + 4095u) & ~static_cast<std::uint64_t>(4095u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base,
               MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

std::uint32_t alloc_guest_block(ThreadCtx& thread, std::uint32_t bytes) {
    if (thread.process == nullptr || bytes == 0u) return 0u;
    auto& heap = thread.process->heap();
    const std::uint32_t ea = heap.allocate(bytes, 16u);
    if (ea == 0u) return 0u;
    if (!commit_guest(thread, ea, bytes)) {
        (void)heap.release(ea);
        return 0u;
    }
    std::memset(thread.process->memory().base() + ea, 0, bytes);
    return ea;
}

void release_guest_block(ThreadCtx& thread, std::uint32_t ea) {
    if (thread.process == nullptr || ea == 0u) return;
    (void)thread.process->heap().release(ea);
}

std::uint32_t state_rd(ThreadCtx& thread, std::uint32_t state,
                       std::uint32_t off) {
    const auto value = thread.process->memory().rd32(state + off);
    return value.value_or(0u);
}

bool state_wr(ThreadCtx& thread, std::uint32_t state, std::uint32_t off,
              std::uint32_t value) {
    return thread.process->memory().wr32(state + off, value);
}

bool mesh_state_ok(ThreadCtx& thread, std::uint32_t state, std::string* why) {
    if (thread.process == nullptr || state == 0u ||
        !thread.process->memory().range_readable(state, kMeshStateBytes)) {
        if (why != nullptr) *why = "ID3DXMesh state block is NULL/uncommitted";
        return false;
    }
    if (state_rd(thread, state, kMsMagic) != kMeshMagic) {
        if (why != nullptr) *why = "ID3DXMesh state magic is not 'MSH1'";
        return false;
    }
    return true;
}

struct AttributeRange {
    std::uint32_t attrib_id = 0;
    std::uint32_t face_start = 0;
    std::uint32_t face_count = 0;
    std::uint32_t vertex_start = 0;
    std::uint32_t vertex_count = 0;
};

struct MeshInfo {
    std::uint32_t state = 0;
    std::uint32_t device = 0;
    std::uint32_t num_vertices = 0;
    std::uint32_t num_faces = 0;
    std::uint32_t stride = 0;
    std::uint32_t fvf = 0;
    std::uint32_t options = 0;
    std::uint32_t vertex_buffer = 0;
    std::uint32_t index_buffer = 0;
    std::uint32_t index_format = 0;
    std::uint32_t attrib_count = 0;
    std::uint32_t decl_count = 0;
    bool attr_locked = false;
};

struct FvfAttr {
    std::uint32_t offset = 0;
    std::uint32_t bytes = 0;
    std::uint32_t type = 0;
    std::uint32_t usage = 0;
    std::uint32_t usage_index = 0;
};

std::string hex_fvf(std::uint32_t value) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", value);
    return std::string(buf);
}

const FvfAttr* find_fvf_attr(const std::vector<FvfAttr>& layout,
                             std::uint32_t usage, std::uint32_t usage_index) {
    for (const FvfAttr& attr : layout) {
        if (attr.usage == usage && attr.usage_index == usage_index) return &attr;
    }
    return nullptr;
}

bool fvf_layout(std::uint32_t fvf, std::uint32_t stride,
                std::vector<FvfAttr>* out, std::string* why) {
    out->clear();
    std::uint32_t offset = 0;
    auto add = [&](std::uint32_t bytes, std::uint32_t type,
                   std::uint32_t usage, std::uint32_t usage_index) {
        FvfAttr attr;
        attr.offset = offset;
        attr.bytes = bytes;
        attr.type = type;
        attr.usage = usage;
        attr.usage_index = usage_index;
        out->push_back(attr);
        offset += bytes;
    };
    const std::uint32_t position = fvf & kFvfPositionMask;
    switch (position) {
        case kFvfXyz:
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            break;
        case 0x004u:
            add(16u, kDeclTypeFloat4, kDeclUsagePositionT, 0u);
            break;
        case 0x006u:
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(4u, kDeclTypeFloat1, kDeclUsageBlendWeight, 0u);
            break;
        case 0x008u:
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(8u, kDeclTypeFloat2, kDeclUsageBlendWeight, 0u);
            break;
        case 0x00Au:
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(12u, kDeclTypeFloat3, kDeclUsageBlendWeight, 0u);
            break;
        case 0x00Cu:
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(16u, kDeclTypeFloat4, kDeclUsageBlendWeight, 0u);
            break;
        case 0x00Eu:
            add(12u, kDeclTypeFloat3, kDeclUsagePosition, 0u);
            add(16u, kDeclTypeFloat4, kDeclUsageBlendWeight, 0u);
            add(4u, kDeclTypeFloat1, kDeclUsageBlendWeight, 1u);
            break;
        default:
            if (why != nullptr) {
                *why = "invalid FVF position mask in " + hex_fvf(fvf);
            }
            return false;
    }
    if ((fvf & kFvfNormal) != 0u) add(12u, kDeclTypeFloat3, kDeclUsageNormal, 0u);
    if ((fvf & kFvfPSize) != 0u) add(4u, kDeclTypeFloat1, kDeclUsagePSize, 0u);
    if ((fvf & kFvfDiffuse) != 0u) add(4u, kDeclTypeD3dColor, kDeclUsageColor, 0u);
    if ((fvf & kFvfSpecular) != 0u) add(4u, kDeclTypeD3dColor, kDeclUsageColor, 1u);
    const std::uint32_t tex_count = (fvf & kFvfTexCountMask) >> 8u;
    for (std::uint32_t i = 0; i < tex_count; ++i) {
        const std::uint32_t size_code = (fvf >> (16u + 2u * i)) & 0x3u;
        const std::uint32_t floats =
            size_code == 0u ? 2u : size_code == 1u ? 3u : size_code == 2u ? 4u : 1u;
        add(floats * 4u, kDeclTypeFloat1 + floats - 1u, kDeclUsageTexCoord, i);
    }
    if (offset != stride) {
        if (why != nullptr) {
            *why = "FVF " + hex_fvf(fvf) + " stride " + std::to_string(offset) +
                   " != vertex stride " + std::to_string(stride);
        }
        return false;
    }
    return true;
}

std::vector<AttributeRange> build_ranges(const d3dx9x::Mesh& mesh) {
    std::vector<AttributeRange> out;
    for (std::uint32_t face = 0; face < mesh.num_faces; ++face) {
        const std::uint32_t id =
            face < mesh.face_attrib.size() ? mesh.face_attrib[face] : 0u;
        if (!out.empty() && out.back().attrib_id == id) {
            ++out.back().face_count;
        } else {
            AttributeRange range;
            range.attrib_id = id;
            range.face_start = face;
            range.face_count = 1;
            range.vertex_start = 0;
            range.vertex_count = mesh.num_vertices;
            out.push_back(range);
        }
    }
    return out;
}

bool write_ranges(ThreadCtx& thread, std::uint32_t table,
                  const std::vector<AttributeRange>& ranges) {
    if (table == 0u) return ranges.empty();
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        const std::uint32_t at = table + static_cast<std::uint32_t>(i) * 0x14u;
        if (!thread.process->memory().wr32(at + 0x00u, ranges[i].attrib_id) ||
            !thread.process->memory().wr32(at + 0x04u, ranges[i].face_start) ||
            !thread.process->memory().wr32(at + 0x08u, ranges[i].face_count) ||
            !thread.process->memory().wr32(at + 0x0Cu, ranges[i].vertex_start) ||
            !thread.process->memory().wr32(at + 0x10u, ranges[i].vertex_count)) {
            return false;
        }
    }
    return true;
}

bool read_ranges(ThreadCtx& thread, std::uint32_t state,
                 std::vector<AttributeRange>* out, std::string* why) {
    if (!mesh_state_ok(thread, state, why)) return false;
    const std::uint32_t count = state_rd(thread, state, kMsAttribCount);
    const std::uint32_t table = state_rd(thread, state, kMsAttribTable);
    out->clear();
    if (count == 0u) return true;
    out->resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t at = table + i * 0x14u;
        const auto a0 = thread.process->memory().rd32(at + 0x00u);
        const auto a1 = thread.process->memory().rd32(at + 0x04u);
        const auto a2 = thread.process->memory().rd32(at + 0x08u);
        const auto a3 = thread.process->memory().rd32(at + 0x0Cu);
        const auto a4 = thread.process->memory().rd32(at + 0x10u);
        if (!a0 || !a1 || !a2 || !a3 || !a4) {
            if (why != nullptr) *why = "ID3DXMesh attribute range table is unreadable";
            return false;
        }
        (*out)[i].attrib_id = *a0;
        (*out)[i].face_start = *a1;
        (*out)[i].face_count = *a2;
        (*out)[i].vertex_start = *a3;
        (*out)[i].vertex_count = *a4;
    }
    return true;
}

bool mesh_info_of_state(ThreadCtx& thread, std::uint32_t state, MeshInfo* out,
                        std::string* why) {
    if (out == nullptr) {
        if (why != nullptr) *why = "mesh info out pointer is null";
        return false;
    }
    if (!mesh_state_ok(thread, state, why)) return false;
    out->state = state;
    out->device = state_rd(thread, state, kMsDevice);
    out->num_vertices = state_rd(thread, state, kMsNumVertices);
    out->num_faces = state_rd(thread, state, kMsNumFaces);
    out->stride = state_rd(thread, state, kMsStride);
    out->fvf = state_rd(thread, state, kMsFvf);
    out->options = state_rd(thread, state, kMsOptions);
    out->vertex_buffer = state_rd(thread, state, kMsVertexBuffer);
    out->index_buffer = state_rd(thread, state, kMsIndexBuffer);
    out->index_format = state_rd(thread, state, kMsIndexFormat);
    out->attrib_count = state_rd(thread, state, kMsAttribCount);
    out->decl_count = state_rd(thread, state, kMsDeclCount);
    out->attr_locked = state_rd(thread, state, kMsAttrLocked) != 0u;
    return true;
}

bool mesh_info(ThreadCtx& thread, std::uint32_t object, MeshInfo* out,
               std::string* why) {
    if (thread.process == nullptr || object == 0u) {
        if (why != nullptr) *why = "mesh object is null";
        return false;
    }
    auto& com = thread.process->com();
    if (!com.is_interface(object, "ID3DXMesh")) {
        if (why != nullptr) *why = "object is not an ID3DXMesh";
        return false;
    }
    return mesh_info_of_state(thread, com.user_of(object), out, why);
}

void destroy_mesh_state(ThreadCtx& thread, std::uint32_t state) {
    if (thread.process == nullptr || state == 0u) return;
    if (!mesh_state_ok(thread, state, nullptr)) return;
    const std::uint32_t table = state_rd(thread, state, kMsAttribTable);
    const std::uint32_t attr = state_rd(thread, state, kMsAttrBuffer);
    const std::uint32_t decl = state_rd(thread, state, kMsDecl);
    const std::uint32_t vb = state_rd(thread, state, kMsVertexBuffer);
    const std::uint32_t vb_generation = state_rd(thread, state, kMsVertexGeneration);
    const std::uint32_t ib = state_rd(thread, state, kMsIndexBuffer);
    const std::uint32_t ib_generation = state_rd(thread, state, kMsIndexGeneration);
    (void)state_wr(thread, state, kMsMagic, 0u);
    if (table != 0u) release_guest_block(thread, table);
    if (attr != 0u) release_guest_block(thread, attr);
    if (decl != 0u) release_guest_block(thread, decl);
    release_guest_block(thread, state);
    auto& com = thread.process->com();
    if (vb != 0u && com.find(vb) &&
        com.generation_of(vb) == vb_generation) {
        (void)com.release(thread, vb);
    }
    if (ib != 0u && com.find(ib) &&
        com.generation_of(ib) == ib_generation) {
        (void)com.release(thread, ib);
    }
}

bool mesh_vb_info(ThreadCtx& thread, const MeshInfo& info,
                  d3d9::BufferInfo* out, std::string* why) {
    if (!d3d9::buffer_info(thread, info.vertex_buffer, out) || out->is_index ||
        out->length != info.num_vertices * info.stride) {
        if (why != nullptr) *why = "ID3DXMesh vertex buffer is missing or has the wrong length";
        return false;
    }
    return true;
}

bool mesh_ib_info(ThreadCtx& thread, const MeshInfo& info,
                  d3d9::BufferInfo* out, std::string* why) {
    const std::uint32_t index_bytes = info.index_format == kD3dFmtIndex16 ? 2u : 4u;
    if (!d3d9::buffer_info(thread, info.index_buffer, out) || !out->is_index ||
        out->length != info.num_faces * 3u * index_bytes) {
        if (why != nullptr) *why = "ID3DXMesh index buffer is missing or has the wrong length";
        return false;
    }
    return true;
}

std::uint32_t create_mesh_state(ThreadCtx& thread, std::uint32_t device,
                                std::uint32_t vb, std::uint32_t ib,
                                std::uint32_t index_format,
                                const d3dx9x::Mesh& mesh, std::uint32_t options,
                                std::string* why, bool* oom) {
    if (oom != nullptr) *oom = false;
    if (mesh.num_vertices == 0u || mesh.num_faces == 0u || mesh.stride == 0u ||
        mesh.fvf == 0u) {
        if (why != nullptr) *why = "ID3DXMesh counts/stride/FVF are invalid";
        return 0u;
    }
    if (mesh.vertex_bytes.size() !=
            static_cast<std::size_t>(mesh.num_vertices) * mesh.stride ||
        mesh.indices.size() != static_cast<std::size_t>(mesh.num_faces) * 3u ||
        mesh.face_attrib.size() != mesh.num_faces) {
        if (why != nullptr) *why = "ID3DXMesh vertex/index/attribute byte counts disagree";
        return 0u;
    }
    if (index_format != kD3dFmtIndex16 && index_format != kD3dFmtIndex32) {
        if (why != nullptr) *why = "ID3DXMesh index format must be INDEX16 or INDEX32";
        return 0u;
    }
    if (vb == 0u || ib == 0u) {
        if (why != nullptr) *why = "ID3DXMesh VB/IB object is null";
        return 0u;
    }
    const std::vector<AttributeRange> ranges = build_ranges(mesh);
    const std::uint32_t range_bytes =
        static_cast<std::uint32_t>(ranges.size()) * 0x14u;
    const std::uint32_t attr_bytes = mesh.num_faces * 4u;
    const std::uint32_t decl_count =
        static_cast<std::uint32_t>(mesh.elements.size()) + 1u;
    const std::uint32_t decl_bytes = decl_count * 8u;

    const std::uint32_t state = alloc_guest_block(thread, kMeshStateBytes);
    if (state == 0u) {
        if (why != nullptr) *why = "ID3DXMesh state allocation failed";
        if (oom != nullptr) *oom = true;
        return 0u;
    }
    std::uint32_t table = 0u;
    std::uint32_t attr = 0u;
    std::uint32_t decl = 0u;
    if (range_bytes != 0u) table = alloc_guest_block(thread, range_bytes);
    attr = alloc_guest_block(thread, attr_bytes);
    decl = alloc_guest_block(thread, decl_bytes);
    if ((range_bytes != 0u && table == 0u) || attr == 0u || decl == 0u) {
        if (why != nullptr) *why = "ID3DXMesh attribute/declaration allocation failed";
        if (table != 0u) release_guest_block(thread, table);
        if (attr != 0u) release_guest_block(thread, attr);
        if (decl != 0u) release_guest_block(thread, decl);
        release_guest_block(thread, state);
        if (oom != nullptr) *oom = true;
        return 0u;
    }
    if (!ranges.empty()) write_ranges(thread, table, ranges);
    for (std::uint32_t i = 0; i < mesh.num_faces; ++i) {
        (void)thread.process->memory().wr32(attr + i * 4u, mesh.face_attrib[i]);
    }
    for (std::size_t i = 0; i < mesh.elements.size(); ++i) {
        const d3dx9x::Element& e = mesh.elements[i];
        const std::uint32_t at = decl + static_cast<std::uint32_t>(i) * 8u;
        (void)thread.process->memory().wr16(at + 0u, 0u);
        (void)thread.process->memory().wr16(at + 2u, static_cast<std::uint16_t>(e.offset));
        (void)thread.process->memory().wr8(at + 4u, static_cast<std::uint8_t>(e.type));
        (void)thread.process->memory().wr8(at + 5u, 0u);
        (void)thread.process->memory().wr8(at + 6u, static_cast<std::uint8_t>(e.usage));
        (void)thread.process->memory().wr8(at + 7u, static_cast<std::uint8_t>(e.usage_index));
    }
    {
        const std::uint32_t at = decl + (decl_count - 1u) * 8u;
        (void)thread.process->memory().wr16(at + 0u, 0x00FFu);
        (void)thread.process->memory().wr16(at + 2u, 0u);
        (void)thread.process->memory().wr8(at + 4u, 0u);
        (void)thread.process->memory().wr8(at + 5u, 0u);
        (void)thread.process->memory().wr8(at + 6u, 0u);
        (void)thread.process->memory().wr8(at + 7u, 0u);
    }
    auto& com = thread.process->com();
    const std::uint32_t vb_generation = com.generation_of(vb);
    const std::uint32_t ib_generation = com.generation_of(ib);
    (void)state_wr(thread, state, kMsMagic, kMeshMagic);
    (void)state_wr(thread, state, kMsDevice, device);
    (void)state_wr(thread, state, kMsNumVertices, mesh.num_vertices);
    (void)state_wr(thread, state, kMsNumFaces, mesh.num_faces);
    (void)state_wr(thread, state, kMsStride, mesh.stride);
    (void)state_wr(thread, state, kMsFvf, mesh.fvf);
    (void)state_wr(thread, state, kMsOptions, options);
    (void)state_wr(thread, state, kMsVertexBuffer, vb);
    (void)state_wr(thread, state, kMsVertexGeneration, vb_generation);
    (void)state_wr(thread, state, kMsIndexBuffer, ib);
    (void)state_wr(thread, state, kMsIndexGeneration, ib_generation);
    (void)state_wr(thread, state, kMsIndexFormat, index_format);
    (void)state_wr(thread, state, kMsAttribTable, table);
    (void)state_wr(thread, state, kMsAttribCount, static_cast<std::uint32_t>(ranges.size()));
    (void)state_wr(thread, state, kMsAttrBuffer, attr);
    (void)state_wr(thread, state, kMsDecl, decl);
    (void)state_wr(thread, state, kMsDeclCount, decl_count);
    (void)state_wr(thread, state, kMsAttrLocked, 0u);
    return state;
}

bool upload_mesh_data(ThreadCtx& thread, std::uint32_t state,
                      const d3dx9x::Mesh& mesh, std::string* why) {
    if (!mesh_state_ok(thread, state, why)) return false;
    MeshInfo info;
    if (!mesh_info_of_state(thread, state, &info, why)) return false;
    d3d9::BufferInfo vb;
    d3d9::BufferInfo ib;
    if (!mesh_vb_info(thread, info, &vb, why)) return false;
    if (!mesh_ib_info(thread, info, &ib, why)) return false;
    if (!write_guest_bytes(thread, vb.data, mesh.vertex_bytes.data(),
                           static_cast<std::uint32_t>(mesh.vertex_bytes.size()))) {
        if (why != nullptr) *why = "writing vertex bytes failed";
        return false;
    }
    const std::uint32_t index_bytes = info.index_format == kD3dFmtIndex16 ? 2u : 4u;
    for (std::size_t i = 0; i < mesh.indices.size(); ++i) {
        const std::uint32_t at = ib.data + static_cast<std::uint32_t>(i) * index_bytes;
        if (index_bytes == 2u) {
            if (!thread.process->memory().wr16(at,
                                               static_cast<std::uint16_t>(mesh.indices[i] & 0xFFFFu))) {
                if (why != nullptr) *why = "writing index bytes failed";
                return false;
            }
        } else if (!thread.process->memory().wr32(at, mesh.indices[i])) {
            if (why != nullptr) *why = "writing index bytes failed";
            return false;
        }
    }
    return true;
}

std::uint32_t create_mesh_object(ThreadCtx& thread, std::uint32_t state) {
    if (thread.process == nullptr) return 0u;
    const ComVtableSpec* spec = ::age::generated::com::find_com_vtable("ID3DXMesh");
    if (spec == nullptr) {
        destroy_mesh_state(thread, state);
        return 0u;
    }
    const std::uint32_t object =
        thread.process->com().create_object(thread, spec, state, &destroy_mesh_state);
    if (object == 0u) destroy_mesh_state(thread, state);
    return object;
}

bool load_source_declaration(ThreadCtx& thread, std::uint32_t state,
                             d3dx9x::Mesh* mesh, std::string* why) {
    const std::uint32_t decl = state_rd(thread, state, kMsDecl);
    const std::uint32_t count = state_rd(thread, state, kMsDeclCount);
    if (decl == 0u || count < 2u) {
        if (why != nullptr) *why = "source mesh declaration is missing";
        return false;
    }
    mesh->elements.clear();
    for (std::uint32_t i = 0; i + 1u < count; ++i) {
        const std::uint32_t at = decl + i * 8u;
        const auto stream = thread.process->memory().rd16(at + 0u);
        const auto offset = thread.process->memory().rd16(at + 2u);
        const auto type = thread.process->memory().rd8(at + 4u);
        const auto usage = thread.process->memory().rd8(at + 6u);
        const auto usage_index = thread.process->memory().rd8(at + 7u);
        if (!stream || !offset || !type || !usage || !usage_index) {
            if (why != nullptr) *why = "source mesh declaration is unreadable";
            return false;
        }
        d3dx9x::Element e;
        e.offset = *offset;
        e.type = *type;
        e.usage = *usage;
        e.usage_index = *usage_index;
        mesh->elements.push_back(e);
    }
    return true;
}

bool read_source_mesh(ThreadCtx& thread, const MeshInfo& src,
                      d3dx9x::Mesh* mesh, std::string* why,
                      bool with_attribute) {
    mesh->num_vertices = src.num_vertices;
    mesh->num_faces = src.num_faces;
    mesh->stride = src.stride;
    mesh->fvf = src.fvf;
    d3d9::BufferInfo vb;
    d3d9::BufferInfo ib;
    if (!mesh_vb_info(thread, src, &vb, why)) return false;
    if (!mesh_ib_info(thread, src, &ib, why)) return false;
    mesh->vertex_bytes.resize(vb.length);
    if (!read_guest_bytes(thread, vb.data, mesh->vertex_bytes.data(), vb.length)) {
        if (why != nullptr) *why = "source vertex buffer is unreadable";
        return false;
    }
    const std::uint32_t index_bytes = src.index_format == kD3dFmtIndex16 ? 2u : 4u;
    mesh->indices.resize(src.num_faces * 3u);
    for (std::size_t i = 0; i < mesh->indices.size(); ++i) {
        const std::uint32_t at = ib.data + static_cast<std::uint32_t>(i) * index_bytes;
        if (index_bytes == 2u) {
            const auto v = thread.process->memory().rd16(at);
            if (!v) {
                if (why != nullptr) *why = "source index buffer is unreadable";
                return false;
            }
            mesh->indices[i] = *v;
        } else {
            const auto v = thread.process->memory().rd32(at);
            if (!v) {
                if (why != nullptr) *why = "source index buffer is unreadable";
                return false;
            }
            mesh->indices[i] = *v;
        }
    }
    if (with_attribute) {
        const std::uint32_t attr = state_rd(thread, src.state, kMsAttrBuffer);
        mesh->face_attrib.resize(src.num_faces);
        for (std::uint32_t i = 0; i < src.num_faces; ++i) {
            const auto v = thread.process->memory().rd32(attr + i * 4u);
            if (!v) {
                if (why != nullptr) *why = "source attribute buffer is unreadable";
                return false;
            }
            mesh->face_attrib[i] = *v;
        }
    } else {
        mesh->face_attrib.assign(src.num_faces, 0u);
    }
    if (!load_source_declaration(thread, src.state, mesh, why)) return false;
    return true;
}

std::uint32_t duplicate_mesh_state(ThreadCtx& thread, std::uint32_t src_state,
                                   std::uint32_t vb, std::uint32_t ib,
                                   std::uint32_t options, std::string* why,
                                   bool* oom) {
    if (oom != nullptr) *oom = false;
    MeshInfo src;
    if (!mesh_info_of_state(thread, src_state, &src, why)) return 0u;
    d3dx9x::Mesh mesh;
    if (!read_source_mesh(thread, src, &mesh, why, /*with_attribute=*/true)) {
        return 0u;
    }
    const std::uint32_t state = create_mesh_state(
        thread, src.device, vb, ib, src.index_format, mesh, options, why, oom);
    if (state == 0u) return 0u;
    if (!upload_mesh_data(thread, state, mesh, why)) {
        // The caller still owns VB/IB references on failure.
        (void)state_wr(thread, state, kMsVertexBuffer, 0u);
        (void)state_wr(thread, state, kMsIndexBuffer, 0u);
        destroy_mesh_state(thread, state);
        return 0u;
    }
    return state;
}

std::uint32_t clone_mesh_add_normal(ThreadCtx& thread, std::uint32_t src_state,
                                    std::uint32_t vb, std::uint32_t ib,
                                    std::uint32_t options, std::string* why,
                                    bool* oom) {
    if (oom != nullptr) *oom = false;
    MeshInfo src;
    if (!mesh_info_of_state(thread, src_state, &src, why)) return 0u;
    if ((src.fvf & kFvfNormal) != 0u) {
        if (why != nullptr) {
            *why = "add-normal clone requires a source FVF without D3DFVF_NORMAL";
        }
        return 0u;
    }
    const std::uint32_t dst_fvf = src.fvf | kFvfNormal;
    const std::uint32_t dst_stride = src.stride + 12u;
    std::vector<FvfAttr> src_layout;
    std::vector<FvfAttr> dst_layout;
    if (!fvf_layout(src.fvf, src.stride, &src_layout, why)) return 0u;
    if (!fvf_layout(dst_fvf, dst_stride, &dst_layout, why)) return 0u;

    d3dx9x::Mesh source;
    if (!read_source_mesh(thread, src, &source, why, /*with_attribute=*/true)) return 0u;
    if (source.vertex_bytes.size() !=
        static_cast<std::size_t>(src.num_vertices) * src.stride) {
        if (why != nullptr) *why = "source vertex buffer length disagrees with stride";
        return 0u;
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
    mesh.vertex_bytes.assign(
        static_cast<std::size_t>(src.num_vertices) * dst_stride, 0u);
    for (std::uint32_t v = 0; v < src.num_vertices; ++v) {
        for (const FvfAttr& attr : src_layout) {
            const FvfAttr* dst = find_fvf_attr(dst_layout, attr.usage, attr.usage_index);
            if (dst == nullptr || dst->bytes != attr.bytes) {
                if (why != nullptr) {
                    *why = "source attribute has no same-sized destination in the widened FVF";
                }
                return 0u;
            }
            const std::uint32_t from =
                static_cast<std::uint32_t>(v) * src.stride + attr.offset;
            const std::uint32_t at =
                static_cast<std::uint32_t>(v) * dst_stride + dst->offset;
            std::memcpy(mesh.vertex_bytes.data() + at,
                        source.vertex_bytes.data() + from, attr.bytes);
        }
    }
    mesh.indices = source.indices;
    mesh.face_attrib = source.face_attrib;
    const std::uint32_t state = create_mesh_state(
        thread, src.device, vb, ib, src.index_format, mesh, options, why, oom);
    if (state == 0u) return 0u;
    auto abandon = [&]() {
        (void)state_wr(thread, state, kMsVertexBuffer, 0u);
        (void)state_wr(thread, state, kMsIndexBuffer, 0u);
        destroy_mesh_state(thread, state);
        return 0u;
    };
    if (!upload_mesh_data(thread, state, mesh, why)) return abandon();
    // Preserve a possibly customised source attribute range table.
    std::vector<AttributeRange> ranges;
    if (!read_ranges(thread, src_state, &ranges, why)) return abandon();
    const std::uint32_t old_table = state_rd(thread, state, kMsAttribTable);
    std::uint32_t table = 0u;
    if (!ranges.empty()) {
        table = alloc_guest_block(
            thread, static_cast<std::uint32_t>(ranges.size()) * 0x14u);
        if (table == 0u) {
            if (why != nullptr) *why = "add-normal clone attribute table allocation failed";
            if (oom != nullptr) *oom = true;
            return abandon();
        }
        if (!write_ranges(thread, table, ranges)) {
            release_guest_block(thread, table);
            return abandon();
        }
    }
    if (old_table != 0u) release_guest_block(thread, old_table);
    (void)state_wr(thread, state, kMsAttribTable, table);
    (void)state_wr(thread, state, kMsAttribCount, static_cast<std::uint32_t>(ranges.size()));
    return state;
}

float guest_float(ThreadCtx& thread, std::uint32_t ea) {
    const auto bits = thread.process->memory().rd32(ea);
    float value = 0.0f;
    const std::uint32_t word = bits.value_or(0u);
    std::memcpy(&value, &word, sizeof(value));
    return value;
}

void write_guest_float(ThreadCtx& thread, std::uint32_t ea, float value) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    (void)thread.process->memory().wr32(ea, bits);
}

std::uint32_t compute_normals(ThreadCtx& thread, std::uint32_t state,
                              std::uint32_t adjacency_ea, std::string* why) {
    MeshInfo info;
    if (!mesh_info_of_state(thread, state, &info, why)) return kInvalidCall;
    if ((info.fvf & kFvfXyz) == 0u) {
        if (why != nullptr) *why = "mesh FVF lacks D3DFVF_XYZ";
        return kD3dxErrInvalidData;
    }
    if ((info.fvf & kFvfNormal) == 0u) {
        if (why != nullptr) *why = "mesh FVF lacks D3DFVF_NORMAL (widen it with CloneMeshFVF first)";
        return kD3dxErrInvalidData;
    }
    std::vector<FvfAttr> layout;
    if (!fvf_layout(info.fvf, info.stride, &layout, why)) return kD3dxErrInvalidData;
    const FvfAttr* normal = find_fvf_attr(layout, kDeclUsageNormal, 0u);
    if (normal == nullptr || normal->bytes != 12u ||
        normal->offset + 12u > info.stride) {
        if (why != nullptr) *why = "mesh NORMAL component is not writable";
        return kD3dxErrInvalidData;
    }
    const FvfAttr* position = find_fvf_attr(layout, kDeclUsagePosition, 0u);
    if (position == nullptr || position->bytes < 12u || position->offset + 12u > info.stride) {
        if (why != nullptr) *why = "mesh FVF has no readable position (first three floats)";
        return kD3dxErrInvalidData;
    }

    d3d9::BufferInfo vb;
    d3d9::BufferInfo ib;
    if (!mesh_vb_info(thread, info, &vb, why)) return kD3dxErrInvalidData;
    if (!mesh_ib_info(thread, info, &ib, why)) return kD3dxErrInvalidData;
    const std::uint32_t index_bytes = info.index_format == kD3dFmtIndex16 ? 2u : 4u;
    std::vector<std::uint32_t> indices(static_cast<std::size_t>(info.num_faces) * 3u);
    for (std::size_t i = 0; i < indices.size(); ++i) {
        const std::uint32_t at = ib.data + static_cast<std::uint32_t>(i) * index_bytes;
        std::uint32_t value = 0u;
        bool ok = false;
        if (index_bytes == 2u) {
            const auto v = thread.process->memory().rd16(at);
            if (v) { value = *v; ok = true; }
        } else {
            const auto v = thread.process->memory().rd32(at);
            if (v) { value = *v; ok = true; }
        }
        if (!ok) {
            if (why != nullptr) *why = "index buffer is unreadable";
            return kD3dxErrInvalidData;
        }
        indices[i] = value;
        if (indices[i] >= info.num_vertices) {
            if (why != nullptr) *why = "mesh index is out of range";
            return kD3dxErrInvalidData;
        }
    }

    struct Vec3 {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };
    std::vector<Vec3> acc(info.num_vertices);
    std::uint32_t degenerate_faces = 0u;
    for (std::uint32_t face = 0; face < info.num_faces; ++face) {
        const std::uint32_t i0 = indices[face * 3u + 0u];
        const std::uint32_t i1 = indices[face * 3u + 1u];
        const std::uint32_t i2 = indices[face * 3u + 2u];
        const std::uint32_t at0 =
            vb.data + i0 * info.stride + position->offset;
        const std::uint32_t at1 =
            vb.data + i1 * info.stride + position->offset;
        const std::uint32_t at2 =
            vb.data + i2 * info.stride + position->offset;
        const float ax = guest_float(thread, at1 + 0u) - guest_float(thread, at0 + 0u);
        const float ay = guest_float(thread, at1 + 4u) - guest_float(thread, at0 + 4u);
        const float az = guest_float(thread, at1 + 8u) - guest_float(thread, at0 + 8u);
        const float bx = guest_float(thread, at2 + 0u) - guest_float(thread, at0 + 0u);
        const float by = guest_float(thread, at2 + 4u) - guest_float(thread, at0 + 4u);
        const float bz = guest_float(thread, at2 + 8u) - guest_float(thread, at0 + 8u);
        const float cx = ay * bz - az * by;
        const float cy = az * bx - ax * bz;
        const float cz = ax * by - ay * bx;
        const float len2 = cx * cx + cy * cy + cz * cz;
        if (!(len2 > 0.0f)) {
            // Degenerate face: contribute nothing; a vertex with no valid
            // face keeps the documented fallback (0,0,0).
            ++degenerate_faces;
            continue;
        }
        const float inv = 1.0f / std::sqrt(len2);
        const float nx = cx * inv;
        const float ny = cy * inv;
        const float nz = cz * inv;
        acc[i0].x += nx; acc[i0].y += ny; acc[i0].z += nz;
        acc[i1].x += nx; acc[i1].y += ny; acc[i1].z += nz;
        acc[i2].x += nx; acc[i2].y += ny; acc[i2].z += nz;
    }

    std::uint32_t empty_vertices = 0u;
    for (std::uint32_t v = 0; v < info.num_vertices; ++v) {
        const float len2 =
            acc[v].x * acc[v].x + acc[v].y * acc[v].y + acc[v].z * acc[v].z;
        float nx = 0.0f;
        float ny = 0.0f;
        float nz = 0.0f;
        if (len2 > 0.0f) {
            const float inv = 1.0f / std::sqrt(len2);
            nx = acc[v].x * inv;
            ny = acc[v].y * inv;
            nz = acc[v].z * inv;
        } else {
            ++empty_vertices;  // fallback (0,0,0), as documented
        }
        const std::uint32_t at = vb.data + v * info.stride + normal->offset;
        write_guest_float(thread, at + 0u, nx);
        write_guest_float(thread, at + 4u, ny);
        write_guest_float(thread, at + 8u, nz);
    }
    if (degenerate_faces != 0u || empty_vertices != 0u) {
        mesh_warn("D3DXComputeNormals",
                  "%u degenerate face(s); %u vertex normal(s) left as (0,0,0)",
                  degenerate_faces, empty_vertices);
    }
    if (adjacency_ea != 0u) {
        mesh_warn("D3DXComputeNormals",
                  "pAdjacency=0x%08X ignored (no adjacency / point-reps smoothing)",
                  adjacency_ea);
    }
    return kSOk;
}

std::uint32_t mesh_get_attribute_table(ThreadCtx& thread, std::uint32_t state,
                                       std::uint32_t table_ea,
                                       std::uint32_t size_ea, std::string* why) {
    if (!mesh_state_ok(thread, state, why)) return kInvalidCall;
    if (size_ea == 0u ||
        !thread.process->memory().range_writable(size_ea, 4u)) {
        if (why != nullptr) *why = "GetAttributeTable pAttribTableSize is null/uncommitted";
        return kInvalidCall;
    }
    const std::uint32_t count = state_rd(thread, state, kMsAttribCount);
    if (table_ea == 0u) {
        (void)thread.process->memory().wr32(size_ea, count);
        return kSOk;
    }
    const auto capacity = thread.process->memory().rd32(size_ea);
    if (!capacity || *capacity < count) {
        (void)thread.process->memory().wr32(size_ea, count);
        if (why != nullptr) *why = "GetAttributeTable capacity is smaller than the range count";
        return kD3dxErrInvalidData;
    }
    std::vector<AttributeRange> ranges;
    if (!read_ranges(thread, state, &ranges, why)) return kFail;
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        const std::uint32_t at = table_ea + static_cast<std::uint32_t>(i) * 0x14u;
        if (!thread.process->memory().wr32(at + 0x00u, ranges[i].attrib_id) ||
            !thread.process->memory().wr32(at + 0x04u, ranges[i].face_start) ||
            !thread.process->memory().wr32(at + 0x08u, ranges[i].face_count) ||
            !thread.process->memory().wr32(at + 0x0Cu, ranges[i].vertex_start) ||
            !thread.process->memory().wr32(at + 0x10u, ranges[i].vertex_count)) {
            if (why != nullptr) *why = "GetAttributeTable destination is not writable";
            return kInvalidCall;
        }
    }
    (void)thread.process->memory().wr32(size_ea, count);
    return kSOk;
}

std::uint32_t mesh_set_attribute_table(ThreadCtx& thread, std::uint32_t state,
                                       std::uint32_t table_ea, std::uint32_t count,
                                       std::string* why) {
    if (!mesh_state_ok(thread, state, why)) return kInvalidCall;
    const std::uint32_t num_faces = state_rd(thread, state, kMsNumFaces);
    if (count > num_faces) {
        if (why != nullptr) *why = "SetAttributeTable count exceeds face count";
        return kInvalidCall;
    }
    if (count != 0u &&
        (table_ea == 0u ||
         !thread.process->memory().range_readable(table_ea, count * 0x14u))) {
        if (why != nullptr) *why = "SetAttributeTable pAttribTable is null/uncommitted";
        return kInvalidCall;
    }
    std::vector<AttributeRange> ranges(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t at = table_ea + i * 0x14u;
        const auto a0 = thread.process->memory().rd32(at + 0x00u);
        const auto a1 = thread.process->memory().rd32(at + 0x04u);
        const auto a2 = thread.process->memory().rd32(at + 0x08u);
        const auto a3 = thread.process->memory().rd32(at + 0x0Cu);
        const auto a4 = thread.process->memory().rd32(at + 0x10u);
        if (!a0 || !a1 || !a2 || !a3 || !a4 ||
            *a1 + *a2 > num_faces) {
            if (why != nullptr) *why = "SetAttributeTable range is invalid";
            return kInvalidCall;
        }
        ranges[i] = {*a0, *a1, *a2, *a3, *a4};
    }
    const std::uint32_t old = state_rd(thread, state, kMsAttribTable);
    std::uint32_t table = 0u;
    if (count != 0u) {
        table = alloc_guest_block(thread, count * 0x14u);
        if (table == 0u) {
            if (why != nullptr) *why = "SetAttributeTable allocation failed";
            return kOutOfMemory;
        }
        if (!write_ranges(thread, table, ranges)) {
            release_guest_block(thread, table);
            if (why != nullptr) *why = "SetAttributeTable write failed";
            return kInvalidCall;
        }
    }
    if (old != 0u) release_guest_block(thread, old);
    (void)state_wr(thread, state, kMsAttribTable, table);
    (void)state_wr(thread, state, kMsAttribCount, count);
    return kSOk;
}

std::uint32_t mesh_declaration(ThreadCtx& thread, std::uint32_t state,
                               std::uint32_t out_ea, std::string* why) {
    if (!mesh_state_ok(thread, state, why)) return kInvalidCall;
    const std::uint32_t decl = state_rd(thread, state, kMsDecl);
    const std::uint32_t count = state_rd(thread, state, kMsDeclCount);
    if (decl == 0u || count == 0u || !thread.process->memory().range_readable(decl, count * 8u)) {
        if (why != nullptr) *why = "ID3DXMesh declaration block is missing";
        return kFail;
    }
    if (out_ea == 0u ||
        !thread.process->memory().range_writable(out_ea, count * 8u)) {
        if (why != nullptr) *why = "GetDeclaration pDeclaration is null/uncommitted";
        return kInvalidCall;
    }
    std::memcpy(thread.process->memory().base() + out_ea,
                thread.process->memory().base() + decl, count * 8u);
    return kSOk;
}

std::uint32_t require_mesh_state(ThreadCtx& thread, std::uint32_t self,
                                 const char* method, std::string* why) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.is_interface(self, "ID3DXMesh")) {
        mesh_abort(method, "this is not an ID3DXMesh object", self);
    }
    const std::uint32_t state = com.user_of(self);
    if (state == 0u || !mesh_state_ok(thread, state, why)) {
        mesh_abort(method, "ID3DXMesh state block is missing/invalid", self);
    }
    return state;
}

std::uint32_t buffer_lock(ThreadCtx& thread, std::uint32_t object,
                          std::uint32_t out_ea, std::uint32_t flags,
                          const char* method) {
    if (thread.process == nullptr || out_ea == 0u ||
        !thread.process->memory().range_writable(out_ea, 4u)) {
        return kInvalidCall;
    }
    std::uint32_t hr = kSOk;
    if (thread.process->com().is_interface(object, "IDirect3DVertexBuffer9")) {
        hr = ::age::runtime::win32::d3d9::com_IDirect3DVertexBuffer9_Lock(
            thread, object, 0u, 0u, out_ea, flags);
    } else if (thread.process->com().is_interface(object, "IDirect3DIndexBuffer9")) {
        hr = ::age::runtime::win32::d3d9::com_IDirect3DIndexBuffer9_Lock(
            thread, object, 0u, 0u, out_ea, flags);
    } else {
        mesh_abort(method, "mesh-owned buffer object is not live", object);
    }
    return hr;
}

std::uint32_t buffer_unlock(ThreadCtx& thread, std::uint32_t object,
                            const char* method) {
    if (thread.process == nullptr) return kInvalidCall;
    if (thread.process->com().is_interface(object, "IDirect3DVertexBuffer9")) {
        return ::age::runtime::win32::d3d9::com_IDirect3DVertexBuffer9_Unlock(thread, object);
    }
    if (thread.process->com().is_interface(object, "IDirect3DIndexBuffer9")) {
        return ::age::runtime::win32::d3d9::com_IDirect3DIndexBuffer9_Unlock(thread, object);
    }
    mesh_abort(method, "mesh-owned buffer object is not live", object);
}

// ---- .x loader plan --------------------------------------------------------

struct FrameNode {
    std::uint32_t parent = kNoParent;
    const d3dx9x::Frame* source = nullptr;
    std::vector<std::uint32_t> children;
    std::vector<std::uint32_t> containers;
};

struct ContainerPlan {
    std::uint32_t frame = 0;
    const d3dx9x::Mesh* source = nullptr;
    std::uint32_t index_format = 0;
    std::uint32_t object = 0;
};

void append_frame(const d3dx9x::Frame& frame, std::uint32_t parent,
                  std::vector<FrameNode>* frames,
                  std::vector<ContainerPlan>* containers) {
    const std::uint32_t index = static_cast<std::uint32_t>(frames->size());
    FrameNode node;
    node.parent = parent;
    node.source = &frame;
    frames->push_back(node);
    for (const d3dx9x::Frame& child : frame.children) {
        const std::uint32_t before = static_cast<std::uint32_t>(frames->size());
        append_frame(child, index, frames, containers);
        (*frames)[index].children.push_back(before);
    }
    for (const d3dx9x::Mesh& mesh : frame.meshes) {
        ContainerPlan plan;
        plan.frame = index;
        plan.source = &mesh;
        (*frames)[index].containers.push_back(
            static_cast<std::uint32_t>(containers->size()));
        containers->push_back(plan);
    }
}

bool validate_mesh(const d3dx9x::Mesh& mesh, std::uint32_t options,
                   ContainerPlan* plan, std::string* why) {
    if (mesh.num_vertices == 0u || mesh.num_faces == 0u) {
        if (why != nullptr) *why = "Mesh has zero vertices or faces";
        return false;
    }
    if (mesh.stride == 0u || mesh.fvf == 0u) {
        if (why != nullptr) *why = "Mesh vertex declaration cannot be mapped to a canonical FVF";
        return false;
    }
    if (mesh.vertex_bytes.size() !=
            static_cast<std::size_t>(mesh.num_vertices) * mesh.stride ||
        mesh.indices.size() != static_cast<std::size_t>(mesh.num_faces) * 3u ||
        mesh.face_attrib.size() != mesh.num_faces) {
        if (why != nullptr) *why = "Mesh vertex/index/attribute counts disagree";
        return false;
    }
    std::uint32_t max_index = 0u;
    for (std::uint32_t index : mesh.indices) {
        if (index >= mesh.num_vertices) {
            if (why != nullptr) *why = "Mesh index out of range";
            return false;
        }
        if (index > max_index) max_index = index;
    }
    if ((options & kD3dxMesh32Bit) != 0u) {
        plan->index_format = kD3dFmtIndex32;
    } else if (max_index > 0xFFFFu) {
        if (why != nullptr) *why = "Mesh needs 32-bit indices but D3DXMESH_32BIT is not set";
        return false;
    } else {
        plan->index_format = kD3dFmtIndex16;
    }
    return true;
}

bool validate_document(const d3dx9x::Document& doc, std::uint32_t options,
                       const std::vector<FrameNode>& frames,
                       std::vector<ContainerPlan>* containers,
                       std::string* why) {
    (void)frames;
    if (doc.roots.empty()) {
        if (why != nullptr) *why = ".x has no Frame data object";
        return false;
    }
    for (ContainerPlan& plan : *containers) {
        if (!validate_mesh(*plan.source, options, &plan, why)) return false;
    }
    for (const FrameNode& node : frames) {
        if (node.source->name.size() > kMaxNameBytes) {
            if (why != nullptr) *why = "Frame name exceeds the 4096-byte limit";
            return false;
        }
    }
    return true;
}

void buffer_usage_pool_for(std::uint32_t options, bool vertex,
                           std::uint32_t* usage, std::uint32_t* pool) {
    if (vertex) {
        *pool = (options & kD3dxMeshVbSystemMem) ? kD3dPoolSystemMem
                : (options & kD3dxMeshVbManaged) ? kD3dPoolManaged
                                                : kD3dPoolDefault;
        *usage = ((options & kD3dxMeshVbDynamic) ? kD3dUsageDynamic : 0u) |
                 ((options & kD3dxMeshVbWriteOnly) ? kD3dUsageWriteOnly : 0u);
    } else {
        *pool = (options & kD3dxMeshIbSystemMem) ? kD3dPoolSystemMem
                : (options & kD3dxMeshIbManaged) ? kD3dPoolManaged
                                                : kD3dPoolDefault;
        *usage = ((options & kD3dxMeshIbDynamic) ? kD3dUsageDynamic : 0u) |
                 ((options & kD3dxMeshIbWriteOnly) ? kD3dUsageWriteOnly : 0u);
    }
}

std::uint32_t alloc_guest_string(ThreadCtx& thread, const std::string& text) {
    const std::uint32_t bytes = static_cast<std::uint32_t>(text.size()) + 1u;
    const std::uint32_t ea = alloc_guest_block(thread, bytes);
    if (ea == 0u) return 0u;
    if (!text.empty()) {
        std::memcpy(thread.process->memory().base() + ea, text.data(), text.size());
    }
    return ea;
}

bool hresult_failed(std::uint32_t hr) {
    return static_cast<std::int32_t>(hr) < 0;
}

void free_guest(ThreadCtx& thread, std::uint32_t ea) {
    if (ea != 0u) release_guest_block(thread, ea);
}

struct PendingTemps {
    std::uint32_t name = 0;
    std::uint32_t meshdata = 0;
    std::uint32_t materials = 0;
    std::vector<std::uint32_t> textures;
};

void free_temps(ThreadCtx& thread, PendingTemps* temps) {
    free_guest(thread, temps->name);
    free_guest(thread, temps->meshdata);
    free_guest(thread, temps->materials);
    for (std::uint32_t ea : temps->textures) free_guest(thread, ea);
    *temps = PendingTemps{};
}

bool prepare_container_temps(ThreadCtx& thread, const d3dx9x::Mesh& mesh,
                            std::uint32_t mesh_object, PendingTemps* temps,
                            std::string* why) {
    temps->name = alloc_guest_string(thread, std::string());
    if (temps->name == 0u) {
        if (why != nullptr) *why = "allocating container Name failed";
        return false;
    }
    temps->meshdata = alloc_guest_block(thread, 8u);
    if (temps->meshdata == 0u) {
        if (why != nullptr) *why = "allocating D3DXMESHDATA failed";
        return false;
    }
    (void)thread.process->memory().wr32(temps->meshdata + 0x00u, 1u);
    (void)thread.process->memory().wr32(temps->meshdata + 0x04u, mesh_object);
    const std::uint32_t count = static_cast<std::uint32_t>(mesh.materials.size());
    if (count != 0u) {
        temps->materials = alloc_guest_block(thread, count * 0x48u);
        if (temps->materials == 0u) {
            if (why != nullptr) *why = "allocating D3DXMATERIAL[] failed";
            return false;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const d3dx9x::Material& material = mesh.materials[i];
            const std::uint32_t at = temps->materials + i * 0x48u;
            std::memcpy(thread.process->memory().base() + at + 0x00u,
                        material.diffuse, sizeof(material.diffuse));
            std::memcpy(thread.process->memory().base() + at + 0x10u,
                        material.ambient, sizeof(material.ambient));
            std::memcpy(thread.process->memory().base() + at + 0x20u,
                        material.specular, sizeof(material.specular));
            std::memcpy(thread.process->memory().base() + at + 0x30u,
                        material.emissive, sizeof(material.emissive));
            std::memcpy(thread.process->memory().base() + at + 0x40u,
                        &material.power, sizeof(material.power));
            std::uint32_t texture = 0u;
            if (!material.texture.empty()) {
                texture = alloc_guest_string(thread, material.texture);
                if (texture == 0u) {
                    if (why != nullptr) *why = "allocating TextureFilename string failed";
                    return false;
                }
                temps->textures.push_back(texture);
            }
            (void)thread.process->memory().wr32(at + 0x44u, texture);
        }
    }
    return true;
}

bool apply_frame_fields(ThreadCtx& thread, const d3dx9x::Frame& source,
                        std::uint32_t frame_ea, std::uint32_t parent_ea,
                        std::uint32_t* first_child, std::uint32_t* last_child,
                        std::uint32_t* last_root_ea) {
    if (!thread.process->memory().range_writable(frame_ea + 0x04u, 0x4Cu)) {
        return false;
    }
    std::memcpy(thread.process->memory().base() + frame_ea + 0x04u,
                source.transform, sizeof(source.transform));
    if (!thread.process->memory().wr32(frame_ea + 0x44u, 0u) ||
        !thread.process->memory().wr32(frame_ea + 0x48u, 0u) ||
        !thread.process->memory().wr32(frame_ea + 0x4Cu, 0u)) {
        return false;
    }
    if (parent_ea == 0u) {
        if (*last_root_ea != 0u) {
            if (!thread.process->memory().wr32(*last_root_ea + 0x48u, frame_ea)) {
                return false;
            }
        }
        *last_root_ea = frame_ea;
    } else {
        if (*first_child == 0u) {
            *first_child = frame_ea;
            if (!thread.process->memory().wr32(parent_ea + 0x4Cu, frame_ea)) {
                return false;
            }
        } else if (!thread.process->memory().wr32(*last_child + 0x48u, frame_ea)) {
            return false;
        }
        *last_child = frame_ea;
    }
    return true;
}

void rollback_created(ThreadCtx& thread,
                      std::vector<std::pair<bool, std::uint32_t>>* created,
                      std::uint32_t destroy_frame_ea,
                      std::uint32_t destroy_container_ea) {
    while (!created->empty()) {
        const auto item = created->back();
        created->pop_back();
        const std::uint32_t fn =
            item.first ? destroy_frame_ea : destroy_container_ea;
        const std::uint32_t hr = call_guest_callback<std::uint32_t(std::uint32_t)>(
            thread, fn, item.second);
        if (hresult_failed(hr)) {
            mesh_warn("D3DXLoadMeshHierarchyFromXInMemory",
                      "guest %s returned 0x%08X during rollback (continuing)",
                      item.first ? "DestroyFrame" : "DestroyMeshContainer", hr);
        }
    }
}

std::uint32_t create_loader_meshes(ThreadCtx& thread, std::uint32_t device,
                                   std::uint32_t options,
                                   std::vector<ContainerPlan>* containers,
                                   std::string* why) {
    for (ContainerPlan& plan : *containers) {
        const d3dx9x::Mesh& mesh = *plan.source;
        const std::uint32_t index_bytes =
            plan.index_format == kD3dFmtIndex16 ? 2u : 4u;
        const std::uint32_t vb_length = mesh.num_vertices * mesh.stride;
        const std::uint32_t ib_length =
            static_cast<std::uint32_t>(mesh.indices.size()) * index_bytes;
        std::uint32_t usage = 0u;
        std::uint32_t pool = 0u;
        buffer_usage_pool_for(options, /*vertex=*/true, &usage, &pool);
        std::uint32_t vb = 0u;
        std::uint32_t hr = d3d9::create_vertex_buffer_object(
            thread, device, vb_length, usage, mesh.fvf, pool, &vb);
        if (hr != kSOk || vb == 0u) {
            if (why != nullptr) *why = "creating the mesh vertex buffer failed";
            return kD3dxErrInvalidData;
        }
        buffer_usage_pool_for(options, /*vertex=*/false, &usage, &pool);
        std::uint32_t ib = 0u;
        hr = d3d9::create_index_buffer_object(
            thread, device, ib_length, usage, plan.index_format, pool, &ib);
        if (hr != kSOk || ib == 0u) {
            (void)thread.process->com().release(thread, vb);
            if (why != nullptr) *why = "creating the mesh index buffer failed";
            return kD3dxErrInvalidData;
        }
        bool oom = false;
        const std::uint32_t state = create_mesh_state(
            thread, device, vb, ib, plan.index_format, mesh, options, why, &oom);
        if (state == 0u) {
            (void)thread.process->com().release(thread, ib);
            (void)thread.process->com().release(thread, vb);
            return oom ? kOutOfMemory : kD3dxErrInvalidData;
        }
        if (!upload_mesh_data(thread, state, mesh, why)) {
            destroy_mesh_state(thread, state);
            return kD3dxErrInvalidData;
        }
        const std::uint32_t object = create_mesh_object(thread, state);
        if (object == 0u) {
            if (why != nullptr) *why = "creating the ID3DXMesh object failed";
            return kFail;
        }
        plan.object = object;
    }
    return kSOk;
}

void release_loader_meshes(ThreadCtx& thread,
                           std::vector<ContainerPlan>* containers) {
    auto& com = thread.process->com();
    for (ContainerPlan& plan : *containers) {
        if (plan.object != 0u) {
            (void)com.release(thread, plan.object);
            plan.object = 0u;
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// ID3DXMesh COM methods (slots per SDK d3dx9mesh.h, 29 total)
// ---------------------------------------------------------------------------

std::uint32_t com_ID3DXMesh_QueryInterface(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t riid,
                                           std::uint32_t ppv) {
    (void)require_mesh_state(thread, self, "ID3DXMesh::QueryInterface", nullptr);
    auto& memory = thread.process->memory();
    if (ppv == 0u || !memory.wr32(ppv, 0u)) return kInvalidArg;
    if (riid == 0u) return kInvalidArg;
    std::uint8_t got[16] = {};
    if (!read_guest_bytes(thread, riid, got, 16u)) return kInvalidArg;
    if (!iids_equal(got, kIidUnknown) && !iids_equal(got, kIidID3DXMesh) &&
        !iids_equal(got, kIidID3DXBaseMesh)) {
        return kNoInterface;
    }
    auto& com = thread.process->com();
    if (com.add_ref(thread, self) == 0u) {
        mesh_abort("ID3DXMesh::QueryInterface", "invalid this during QueryInterface", self);
    }
    if (!memory.wr32(ppv, self)) {
        (void)com.release(thread, self);
        return kInvalidArg;
    }
    return kSOk;
}

std::uint32_t com_ID3DXMesh_GetNumFaces(ThreadCtx& thread,
                                        std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetNumFaces", nullptr);
    return state_rd(thread, state, kMsNumFaces);
}

std::uint32_t com_ID3DXMesh_GetNumVertices(ThreadCtx& thread,
                                           std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetNumVertices", nullptr);
    return state_rd(thread, state, kMsNumVertices);
}

std::uint32_t com_ID3DXMesh_GetFVF(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetFVF", nullptr);
    return state_rd(thread, state, kMsFvf);
}

std::uint32_t com_ID3DXMesh_GetDeclaration(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t out_ea) {
    std::string why;
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetDeclaration", nullptr);
    const std::uint32_t hr = mesh_declaration(thread, state, out_ea, &why);
    if (hr != kSOk) mesh_warn("ID3DXMesh::GetDeclaration", "%s", why.c_str());
    return hr;
}

std::uint32_t com_ID3DXMesh_DrawSubset(ThreadCtx& thread,
                                       std::uint32_t self,
                                       std::uint32_t attrib_id) {
    std::string why;
    const std::uint32_t state =
        require_mesh_state(thread, self, "ID3DXMesh::DrawSubset", nullptr);
    if (!mesh_state_ok(thread, state, &why)) {
        mesh_abort("ID3DXMesh::DrawSubset", "mesh state is invalid", self);
    }
    MeshInfo info;
    if (!mesh_info_of_state(thread, state, &info, &why)) {
        mesh_warn("ID3DXMesh::DrawSubset", "%s", why.c_str());
        return kInvalidCall;
    }
    std::vector<AttributeRange> ranges;
    if (!read_ranges(thread, state, &ranges, &why)) {
        mesh_warn("ID3DXMesh::DrawSubset", "%s", why.c_str());
        return kFail;
    }
    bool any = false;
    for (const AttributeRange& range : ranges) {
        if (range.attrib_id == attrib_id && range.face_count != 0u) {
            any = true;
            break;
        }
    }
    if (!any) {
        // D3DX contract: an attribId without a range draws nothing, S_OK.
        return kSOk;
    }
    if (!thread.process->com().is_interface(info.device, "IDirect3DDevice9")) {
        mesh_warn("ID3DXMesh::DrawSubset",
                  "mesh device 0x%08X is not a live IDirect3DDevice9",
                  info.device);
        return kInvalidCall;
    }
    constexpr std::uint32_t kPrimTriangleList = 4u;  // D3DPT_TRIANGLELIST
    std::uint32_t hr =
        d3d9::com_IDirect3DDevice9_SetFVF(thread, info.device, info.fvf);
    if (hr != kSOk) return hr;
    hr = d3d9::com_IDirect3DDevice9_SetStreamSource(
        thread, info.device, 0u, info.vertex_buffer, 0u, info.stride);
    if (hr != kSOk) return hr;
    hr = d3d9::com_IDirect3DDevice9_SetIndices(thread, info.device,
                                               info.index_buffer);
    if (hr != kSOk) return hr;
    for (const AttributeRange& range : ranges) {
        if (range.attrib_id != attrib_id || range.face_count == 0u) continue;
        hr = d3d9::com_IDirect3DDevice9_DrawIndexedPrimitive(
            thread, info.device, kPrimTriangleList, 0u, 0u, info.num_vertices,
            range.face_start * 3u, range.face_count);
        if (hr != kSOk) {
            mesh_warn("ID3DXMesh::DrawSubset",
                      "DrawIndexedPrimitive for attribId=%u failed (0x%08X)",
                      attrib_id, hr);
            return hr;
        }
    }
    return kSOk;
}

std::uint32_t com_ID3DXMesh_GetNumBytesPerVertex(ThreadCtx& thread,
                                                 std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetNumBytesPerVertex", nullptr);
    return state_rd(thread, state, kMsStride);
}

std::uint32_t com_ID3DXMesh_GetOptions(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetOptions", nullptr);
    return state_rd(thread, state, kMsOptions);
}

std::uint32_t com_ID3DXMesh_GetDevice(ThreadCtx& thread, std::uint32_t self,
                                      std::uint32_t out_ea) {
    std::string why;
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetDevice", nullptr);
    if (!thread.process->memory().range_writable(out_ea, 4u)) {
        mesh_abort("ID3DXMesh::GetDevice", "ppDevice is NULL/uncommitted", out_ea);
    }
    (void)thread.process->memory().wr32(out_ea, state_rd(thread, state, kMsDevice));
    return kSOk;
}

std::uint32_t com_ID3DXMesh_CloneMeshFVF(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t options, std::uint32_t fvf,
                                          std::uint32_t device,
                                          std::uint32_t out_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::CloneMeshFVF", nullptr);
    if (!thread.process->memory().range_writable(out_ea, 4u)) {
        mesh_abort("ID3DXMesh::CloneMeshFVF", "ppCloneMesh is NULL/uncommitted", out_ea);
    }
    (void)thread.process->memory().wr32(out_ea, 0u);
    MeshInfo info;
    std::string why;
    if (!mesh_info_of_state(thread, state, &info, &why)) {
        mesh_abort("ID3DXMesh::CloneMeshFVF", "source mesh state is invalid", self);
    }
    const bool add_normal =
        fvf == (info.fvf | kFvfNormal) && (info.fvf & kFvfNormal) == 0u;
    if (fvf != info.fvf && !add_normal) {
        mesh_abort("ID3DXMesh::CloneMeshFVF",
                   "only same-FVF clone and add-D3DFVF_NORMAL widening are implemented",
                   fvf);
    }
    const std::uint32_t use_device = device != 0u ? device : info.device;
    if (use_device != info.device) {
        mesh_abort("ID3DXMesh::CloneMeshFVF", "cross-device clone is not implemented", use_device);
    }
    d3d9::BufferInfo vb_info;
    d3d9::BufferInfo ib_info;
    if (!mesh_vb_info(thread, info, &vb_info, &why) ||
        !mesh_ib_info(thread, info, &ib_info, &why)) {
        mesh_abort("ID3DXMesh::CloneMeshFVF", "source vertex/index buffer is missing", self);
    }
    const std::uint32_t dst_fvf = add_normal ? fvf : info.fvf;
    const std::uint32_t dst_stride = add_normal ? info.stride + 12u : info.stride;
    const std::uint32_t new_vb_length =
        add_normal ? info.num_vertices * dst_stride : vb_info.length;
    std::uint32_t usage = 0u;
    std::uint32_t pool = 0u;
    buffer_usage_pool_for(options, /*vertex=*/true, &usage, &pool);
    std::uint32_t vb = 0u;
    std::uint32_t hr = d3d9::create_vertex_buffer_object(
        thread, info.device, new_vb_length, usage, dst_fvf, pool, &vb);
    if (hr != kSOk || vb == 0u) {
        mesh_abort("ID3DXMesh::CloneMeshFVF", "creating clone vertex buffer failed", self);
    }
    buffer_usage_pool_for(options, /*vertex=*/false, &usage, &pool);
    std::uint32_t ib = 0u;
    hr = d3d9::create_index_buffer_object(
        thread, info.device, ib_info.length, usage, info.index_format, pool, &ib);
    if (hr != kSOk || ib == 0u) {
        (void)thread.process->com().release(thread, vb);
        mesh_abort("ID3DXMesh::CloneMeshFVF", "creating clone index buffer failed", self);
    }
    bool oom = false;
    const std::uint32_t new_state =
        add_normal
            ? clone_mesh_add_normal(thread, state, vb, ib, options, &why, &oom)
            : duplicate_mesh_state(thread, state, vb, ib, options, &why, &oom);
    if (new_state == 0u) {
        (void)thread.process->com().release(thread, ib);
        (void)thread.process->com().release(thread, vb);
        mesh_abort("ID3DXMesh::CloneMeshFVF", "clone state creation failed", self);
    }
    const std::uint32_t clone = create_mesh_object(thread, new_state);
    if (clone == 0u) {
        mesh_abort("ID3DXMesh::CloneMeshFVF", "creating clone ID3DXMesh object failed", self);
    }
    (void)thread.process->memory().wr32(out_ea, clone);
    return kSOk;
}

std::uint32_t com_ID3DXMesh_GetVertexBuffer(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t out_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetVertexBuffer", nullptr);
    if (!thread.process->memory().range_writable(out_ea, 4u)) {
        mesh_abort("ID3DXMesh::GetVertexBuffer", "ppVertexBuffer is NULL/uncommitted", out_ea);
    }
    (void)thread.process->memory().wr32(out_ea, state_rd(thread, state, kMsVertexBuffer));
    return kSOk;
}

std::uint32_t com_ID3DXMesh_GetIndexBuffer(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t out_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetIndexBuffer", nullptr);
    if (!thread.process->memory().range_writable(out_ea, 4u)) {
        mesh_abort("ID3DXMesh::GetIndexBuffer", "ppIndexBuffer is NULL/uncommitted", out_ea);
    }
    (void)thread.process->memory().wr32(out_ea, state_rd(thread, state, kMsIndexBuffer));
    return kSOk;
}

std::uint32_t com_ID3DXMesh_LockVertexBuffer(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t flags,
                                             std::uint32_t out_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::LockVertexBuffer", nullptr);
    const std::uint32_t vb = state_rd(thread, state, kMsVertexBuffer);
    return buffer_lock(thread, vb, out_ea, flags, "ID3DXMesh::LockVertexBuffer");
}

std::uint32_t com_ID3DXMesh_UnlockVertexBuffer(ThreadCtx& thread,
                                               std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::UnlockVertexBuffer", nullptr);
    return buffer_unlock(thread, state_rd(thread, state, kMsVertexBuffer),
                         "ID3DXMesh::UnlockVertexBuffer");
}

std::uint32_t com_ID3DXMesh_LockIndexBuffer(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t flags,
                                            std::uint32_t out_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::LockIndexBuffer", nullptr);
    return buffer_lock(thread, state_rd(thread, state, kMsIndexBuffer), out_ea,
                       flags, "ID3DXMesh::LockIndexBuffer");
}

std::uint32_t com_ID3DXMesh_UnlockIndexBuffer(ThreadCtx& thread,
                                              std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::UnlockIndexBuffer", nullptr);
    return buffer_unlock(thread, state_rd(thread, state, kMsIndexBuffer),
                         "ID3DXMesh::UnlockIndexBuffer");
}

std::uint32_t com_ID3DXMesh_GetAttributeTable(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t table_ea,
                                              std::uint32_t size_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::GetAttributeTable", nullptr);
    std::string why;
    const std::uint32_t hr = mesh_get_attribute_table(thread, state, table_ea, size_ea, &why);
    if (hr != kSOk) mesh_warn("ID3DXMesh::GetAttributeTable", "%s", why.c_str());
    return hr;
}

std::uint32_t com_ID3DXMesh_LockAttributeBuffer(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t flags,
                                                std::uint32_t out_ea) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::LockAttributeBuffer", nullptr);
    const std::uint32_t attr = state_rd(thread, state, kMsAttrBuffer);
    if (attr == 0u ||
        !thread.process->memory().range_readable(attr, state_rd(thread, state, kMsNumFaces) * 4u)) {
        return kFail;
    }
    if (state_rd(thread, state, kMsAttrLocked) != 0u) return kInvalidCall;
    if (!thread.process->memory().range_writable(out_ea, 4u)) return kInvalidCall;
    (void)thread.process->memory().wr32(out_ea, attr);
    (void)state_wr(thread, state, kMsAttrLocked, 1u);
    if (flags != 0u) {
        mesh_warn("ID3DXMesh::LockAttributeBuffer", "Flags=0x%X recorded", flags);
    }
    return kSOk;
}

std::uint32_t com_ID3DXMesh_UnlockAttributeBuffer(ThreadCtx& thread,
                                                  std::uint32_t self) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::UnlockAttributeBuffer", nullptr);
    if (state_rd(thread, state, kMsAttrLocked) == 0u) return kInvalidCall;
    (void)state_wr(thread, state, kMsAttrLocked, 0u);
    return kSOk;
}

std::uint32_t com_ID3DXMesh_SetAttributeTable(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t table_ea,
                                              std::uint32_t count) {
    const std::uint32_t state = require_mesh_state(thread, self, "ID3DXMesh::SetAttributeTable", nullptr);
    std::string why;
    const std::uint32_t hr = mesh_set_attribute_table(thread, state, table_ea, count, &why);
    if (hr != kSOk) mesh_warn("ID3DXMesh::SetAttributeTable", "%s", why.c_str());
    return hr;
}

// ---------------------------------------------------------------------------
// D3DXComputeNormals
// ---------------------------------------------------------------------------

std::uint32_t D3DXComputeNormals(ThreadCtx& thread, std::uint32_t pMesh,
                                 std::uint32_t pAdjacency) {
    if (thread.process == nullptr) return kFail;
    if (pMesh == 0u) {
        mesh_warn("D3DXComputeNormals", "pMesh is NULL -> E_INVALIDARG");
        return kInvalidArg;
    }
    if (!thread.process->com().is_interface(pMesh, "ID3DXMesh")) {
        mesh_abort("D3DXComputeNormals", "pMesh is not a live ID3DXMesh object", pMesh);
    }
    const std::uint32_t state = thread.process->com().user_of(pMesh);
    std::string why;
    const std::uint32_t hr = compute_normals(thread, state, pAdjacency, &why);
    if (hr != kSOk) {
        mesh_warn("D3DXComputeNormals", "pMesh=0x%08X failed (0x%08X): %s", pMesh, hr,
                  why.c_str());
    }
    return hr;
}

// ---------------------------------------------------------------------------
// D3DXLoadMeshHierarchyFromXInMemory
// ---------------------------------------------------------------------------

std::uint32_t D3DXLoadMeshHierarchyFromXInMemory(
    ThreadCtx& thread, std::uint32_t pData, std::uint32_t SizeOfData,
    std::uint32_t MeshOptions, std::uint32_t pD3DDevice,
    std::uint32_t pAllocateHierarchy, std::uint32_t pLoadUserData,
    std::uint32_t ppFrameHierarchy, std::uint32_t ppAnimController) {
    if (thread.process == nullptr) return kFail;
    auto& memory = thread.process->memory();
    const char* method = "D3DXLoadMeshHierarchyFromXInMemory";
    if (ppFrameHierarchy == 0u ||
        !memory.range_writable(ppFrameHierarchy, 4u)) {
        mesh_warn(method, "ppFrameHierarchy=0x%08X is NULL/uncommitted -> D3DERR_INVALIDCALL",
                  ppFrameHierarchy);
        return kInvalidCall;
    }
    (void)memory.wr32(ppFrameHierarchy, 0u);
    if (ppAnimController != 0u) {
        if (!memory.range_writable(ppAnimController, 4u)) {
            mesh_warn(method, "ppAnimController=0x%08X is uncommitted -> D3DERR_INVALIDCALL",
                      ppAnimController);
            return kInvalidCall;
        }
        (void)memory.wr32(ppAnimController, 0u);
    }
    if (pData == 0u || SizeOfData == 0u || SizeOfData > kMaxXFileBytes ||
        !memory.range_readable(pData, SizeOfData)) {
        mesh_warn(method, "pData=0x%08X SizeOfData=%u invalid -> D3DXERR_INVALIDDATA",
                  pData, SizeOfData);
        return kD3dxErrInvalidData;
    }
    if (!thread.process->com().is_interface(pD3DDevice, "IDirect3DDevice9")) {
        mesh_warn(method, "pD3DDevice=0x%08X is not a live IDirect3DDevice9 -> D3DERR_INVALIDCALL",
                  pD3DDevice);
        return kInvalidCall;
    }
    std::uint32_t alloc_vtable = 0u;
    {
        const auto vt = memory.rd32(pAllocateHierarchy);
        if (!vt) {
            mesh_warn(method, "pAllocateHierarchy=0x%08X is NULL/uncommitted -> D3DERR_INVALIDCALL",
                      pAllocateHierarchy);
            return kInvalidCall;
        }
        alloc_vtable = *vt;
    }
    if (!memory.range_readable(alloc_vtable, 16u)) {
        mesh_warn(method, "ID3DXAllocateHierarchy vtable 0x%08X is uncommitted -> D3DERR_INVALIDCALL",
                  alloc_vtable);
        return kInvalidCall;
    }
    std::uint32_t methods[4] = {};
    for (std::uint32_t i = 0; i < 4u; ++i) {
        const auto value = memory.rd32(alloc_vtable + i * 4u);
        if (!value || *value == 0u) {
            mesh_warn(method, "ID3DXAllocateHierarchy vtable slot %u is empty -> D3DERR_INVALIDCALL",
                      i);
            return kInvalidCall;
        }
        methods[i] = *value;
    }
    if (pLoadUserData != 0u) {
        mesh_warn(method, "pLoadUserData=0x%08X ignored (no user-data templates are accepted)",
                  pLoadUserData);
    }

    std::vector<std::uint8_t> bytes(SizeOfData);
    if (!read_guest_bytes(thread, pData, bytes.data(), SizeOfData)) {
        return kD3dxErrInvalidData;
    }
    d3dx9x::Document document;
    std::string why;
    if (!d3dx9x::loadInMemory(bytes.data(), bytes.size(), &document, &why)) {
        mesh_warn(method, "%s -> D3DXERR_INVALIDDATA(0x%08X)", why.c_str(), kD3dxErrInvalidData);
        return kD3dxErrInvalidData;
    }
    std::vector<FrameNode> frames;
    std::vector<ContainerPlan> containers;
    for (const d3dx9x::Frame& root : document.roots) {
        append_frame(root, kNoParent, &frames, &containers);
    }
    if (!validate_document(document, MeshOptions, frames, &containers, &why)) {
        mesh_warn(method, "%s -> D3DXERR_INVALIDDATA(0x%08X)", why.c_str(), kD3dxErrInvalidData);
        return kD3dxErrInvalidData;
    }

    constexpr std::uint32_t kModeledOptions =
        kD3dxMesh32Bit | kD3dxMeshVbSystemMem | kD3dxMeshVbManaged |
        kD3dxMeshVbWriteOnly | kD3dxMeshVbDynamic | kD3dxMeshIbSystemMem |
        kD3dxMeshIbManaged | kD3dxMeshIbWriteOnly | kD3dxMeshIbDynamic;
    if ((MeshOptions & ~kModeledOptions) != 0u) {
        mesh_warn(method, "MeshOptions=0x%08X has unmodeled bits 0x%08X", MeshOptions,
                  MeshOptions & ~kModeledOptions);
    }

    // Create all VB/IB/ID3DXMesh objects before any guest callback.
    const std::uint32_t create_hr =
        create_loader_meshes(thread, pD3DDevice, MeshOptions, &containers, &why);
    if (create_hr != kSOk) {
        mesh_warn(method, "%s -> 0x%08X", why.c_str(), create_hr);
        release_loader_meshes(thread, &containers);
        return create_hr;
    }
    const std::uint32_t out_slot = alloc_guest_block(thread, 4u);
    if (out_slot == 0u) {
        release_loader_meshes(thread, &containers);
        return kOutOfMemory;
    }

    std::vector<std::uint32_t> frame_ea(frames.size(), 0u);
    std::vector<std::uint32_t> first_child(frames.size(), 0u);
    std::vector<std::uint32_t> last_child(frames.size(), 0u);
    std::vector<std::uint32_t> last_container(frames.size(), 0u);
    std::vector<std::uint32_t> container_ea(containers.size(), 0u);
    std::vector<std::pair<bool, std::uint32_t>> created;
    PendingTemps temps;
    std::uint32_t fail_hr = 0u;
    std::uint32_t last_root_ea = 0u;

    // ---- forward callback chain: frames (preorder) then containers ----
    for (std::uint32_t index = 0; index < frames.size() && fail_hr == 0u; ++index) {
        const FrameNode& node = frames[index];
        const std::uint32_t name_ea =
            alloc_guest_string(thread, node.source->name);
        if (name_ea == 0u) {
            fail_hr = kOutOfMemory;
            break;
        }
        (void)memory.wr32(out_slot, 0u);
        const std::uint32_t hr = call_guest_callback<std::uint32_t(
            std::uint32_t, std::uint32_t, std::uint32_t)>(
            thread, methods[0], pAllocateHierarchy, name_ea, out_slot);
        free_guest(thread, name_ea);
        if (hresult_failed(hr)) {
            mesh_warn(method, "guest CreateFrame(%u) returned 0x%08X", index, hr);
            fail_hr = hr;
            break;
        }
        const auto frame_value = memory.rd32(out_slot);
        const std::uint32_t frame = frame_value.value_or(0u);
        if (frame == 0u || !memory.range_readable(frame, kFrameBytes)) {
            mesh_warn(method, "guest CreateFrame(%u) returned unusable *ppNewFrame=0x%08X",
                      index, frame);
            fail_hr = kFail;
            break;
        }
        frame_ea[index] = frame;
        created.emplace_back(true, frame);
        const std::uint32_t parent = node.parent;
        const std::uint32_t parent_ea =
            parent == kNoParent ? 0u : frame_ea[parent];
        if (!apply_frame_fields(thread, *node.source, frame, parent_ea,
                                &first_child[parent == kNoParent ? 0u : parent],
                                &last_child[parent == kNoParent ? 0u : parent],
                                &last_root_ea)) {
            mesh_warn(method, "writing fields of frame %u (0x%08X) failed", index, frame);
            fail_hr = kFail;
            break;
        }
    }

    for (std::uint32_t index = 0;
         index < containers.size() && fail_hr == 0u; ++index) {
        ContainerPlan& plan = containers[index];
        if (!prepare_container_temps(thread, *plan.source, plan.object, &temps,
                                     &why)) {
            mesh_warn(method, "%s -> E_OUTOFMEMORY", why.c_str());
            fail_hr = kOutOfMemory;
            break;
        }
        (void)memory.wr32(out_slot, 0u);
        const std::uint32_t num_materials =
            static_cast<std::uint32_t>(plan.source->materials.size());
        const std::uint32_t hr = call_guest_callback<std::uint32_t(
            std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
            std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
            std::uint32_t)>(
            thread, methods[1], pAllocateHierarchy, temps.name, temps.meshdata,
            temps.materials, 0u /* pEffectInstances */, num_materials, 0u, 0u,
            out_slot);
        free_temps(thread, &temps);
        if (hresult_failed(hr)) {
            mesh_warn(method, "guest CreateMeshContainer(%u) returned 0x%08X", index, hr);
            if (plan.object != 0u) {
                (void)thread.process->com().release(thread, plan.object);
                plan.object = 0u;
            }
            fail_hr = hr;
            break;
        }
        const auto container_value = memory.rd32(out_slot);
        const std::uint32_t container = container_value.value_or(0u);
        if (container == 0u ||
            !memory.range_writable(container, 0x24u)) {
            mesh_warn(method,
                      "guest CreateMeshContainer(%u) returned unusable *ppNewMeshContainer=0x%08X",
                      index, container);
            if (plan.object != 0u) {
                (void)thread.process->com().release(thread, plan.object);
                plan.object = 0u;
            }
            fail_hr = kFail;
            break;
        }
        (void)memory.wr32(container + 0x20u, 0u);
        const std::uint32_t frame = frame_ea[plan.frame];
        const std::uint32_t previous = last_container[plan.frame];
        if (previous == 0u) {
            (void)memory.wr32(frame + 0x44u, container);
        } else {
            (void)memory.wr32(previous + 0x20u, container);
        }
        last_container[plan.frame] = container;
        container_ea[index] = container;
        created.emplace_back(false, container);
        plan.object = 0u;  // ownership transferred to the guest mesh container
    }

    if (fail_hr != 0u) {
        // Roll back in reverse creation order, then release remaining mesh
        // objects whose container callback never succeeded.
        rollback_created(thread, &created, methods[2], methods[3]);
        release_loader_meshes(thread, &containers);
        free_temps(thread, &temps);
        free_guest(thread, out_slot);
        return fail_hr;
    }

    (void)memory.wr32(ppFrameHierarchy, frames.empty() ? 0u : frame_ea[0]);
    if (ppAnimController != 0u) (void)memory.wr32(ppAnimController, 0u);
    free_temps(thread, &temps);
    free_guest(thread, out_slot);
    return kSOk;
}

}  // namespace age::runtime::win32::d3dx9_43
