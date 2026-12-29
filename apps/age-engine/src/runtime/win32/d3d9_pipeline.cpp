// age-engine · D3D9 fixed-function consumer layer
//
// Adapted from emulator-lift's d3d9_pipeline.cpp fixed-function / FVF subset:
// state block snapshots, vertex declarations, CPU vertex processing (T&L,
// lighting, homogeneous clipping, viewport mapping), the four Draw entry
// points and their SDL_GPU hand-off.  No CPU pixel rasterizer exists here.

#include "runtime/win32/d3d9_pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "host/gpu_raster.h"
#include "win32_com_thunks.hpp"

namespace age::runtime::win32::d3d9 {
namespace {

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

[[noreturn]] void pipeline_abort(const char* method, const char* what,
                                 std::uint32_t address) {
    std::fprintf(stderr, "age-engine win32 shim: d3d9!%s: %s (0x%08X)\n",
                 method, what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

void log_warn(const char* method, const std::string& why) {
    std::fprintf(stderr, "[d3d9] %s: %s\n", method, why.c_str());
}

std::uint32_t read_u32(ThreadCtx& thread, std::uint32_t ea) {
    std::uint32_t v = 0;
    std::memcpy(&v, thread.process->memory().base() + ea, 4u);
    return v;
}
std::uint32_t read_u32_mem(const std::uint8_t* ptr) {
    std::uint32_t v = 0;
    std::memcpy(&v, ptr, 4u);
    return v;
}
float read_f32_mem(const std::uint8_t* ptr) {
    float f = 0.0f;
    std::memcpy(&f, ptr, 4u);
    return f;
}
bool write_u32(ThreadCtx& thread, std::uint32_t ea, std::uint32_t v) {
    if (!internal_readable(thread, ea, 4u)) return false;
    std::memcpy(thread.process->memory().base() + ea, &v, 4u);
    return true;
}

bool readable(ThreadCtx& thread, std::uint32_t ea, std::uint32_t bytes) {
    return internal_readable(thread, ea, bytes);
}

std::uint32_t require_device(ThreadCtx& thread, std::uint32_t self,
                             const char* method, DeviceState* out,
                             std::uint32_t* out_ea = nullptr) {
    if (thread.process == nullptr ||
        !thread.process->com().is_interface(self, "IDirect3DDevice9")) {
        return 0u;
    }
    const std::uint32_t ea = thread.process->com().user_of(self);
    if (ea == 0u || !internal_load(thread, ea, kDevMagic, out)) return 0u;
    if (out_ea != nullptr) *out_ea = ea;
    return ea;
}

// ---------------------------------------------------------------------------
// Matrix / vector math (D3DX row-major storage, row-vector v' = v * M)
// ---------------------------------------------------------------------------

struct Mat4 {
    double m[16]{};
};

Mat4 load_matrix(const std::uint32_t raw[16]) {
    Mat4 out;
    for (int i = 0; i < 16; ++i) out.m[i] = static_cast<double>(bits_float(raw[i]));
    return out;
}

void mul_vec4(const Mat4& M, const double v[4], double out[4]) {
    for (int j = 0; j < 4; ++j) {
        out[j] = v[0] * M.m[0 * 4 + j] + v[1] * M.m[1 * 4 + j] +
                 v[2] * M.m[2 * 4 + j] + v[3] * M.m[3 * 4 + j];
    }
}

// ---------------------------------------------------------------------------
// FVF layout and vertex loading
// ---------------------------------------------------------------------------

enum class PosKind { Invalid, Xyz, XyzRhw, Xyzw };

struct FvfLayout {
    PosKind pos = PosKind::Invalid;
    bool has_normal = false;
    bool has_psize = false;
    bool has_diffuse = false;
    bool has_specular = false;
    std::uint32_t tex_count = 0;
    std::uint32_t tex_size[8]{};
    std::uint32_t pos_offset = 0;
    std::uint32_t normal_offset = 0;
    std::uint32_t psize_offset = 0;
    std::uint32_t diffuse_offset = 0;
    std::uint32_t specular_offset = 0;
    std::uint32_t tex_offset[8]{};
    std::uint32_t min_stride = 0;
};

bool parse_fvf(std::uint32_t fvf, FvfLayout* out, std::string* why) {
    const std::uint32_t pos_bits = fvf & 0x400Eu;
    FvfLayout l;
    if (pos_bits == 0x0002u) l.pos = PosKind::Xyz;
    else if (pos_bits == 0x0004u) l.pos = PosKind::XyzRhw;
    else if (pos_bits == 0x4002u) l.pos = PosKind::Xyzw;
    else {
        if (why) *why = "FVF 的位置类型不受支持（只支持 XYZ/XYZRHW/XYZW）";
        return false;
    }
    const std::uint32_t tex_count = (fvf >> 8) & 0x0Fu;
    if (tex_count > 8u) {
        if (why) *why = "FVF 纹理坐标数量超过 8";
        return false;
    }
    l.tex_count = tex_count;
    l.has_normal = (fvf & 0x0010u) != 0u;
    l.has_psize = (fvf & 0x0020u) != 0u;
    l.has_diffuse = (fvf & 0x0040u) != 0u;
    l.has_specular = (fvf & 0x0080u) != 0u;
    std::uint32_t offset = 0;
    auto take = [&](std::uint32_t bytes) {
        const std::uint32_t at = offset;
        offset += bytes;
        return at;
    };
    l.pos_offset = take(l.pos == PosKind::XyzRhw || l.pos == PosKind::Xyzw
                            ? 16u : 12u);
    if (l.has_normal) l.normal_offset = take(12u);
    if (l.has_psize) l.psize_offset = take(4u);
    if (l.has_diffuse) l.diffuse_offset = take(4u);
    if (l.has_specular) l.specular_offset = take(4u);
    for (std::uint32_t i = 0; i < tex_count; ++i) {
        // FVF bits 16+2i: 0 = 2 floats (the standard float2 UV), 1 = 3,
        // 2 = 4, 3 = 1 (D3DFVF_TEXCOORDSIZE1..4 encoding).
        const std::uint32_t code = (fvf >> (16u + i * 2u)) & 3u;
        std::uint32_t size = 2u;
        if (code == 1u) size = 3u;
        else if (code == 2u) size = 4u;
        else if (code == 3u) size = 1u;
        l.tex_size[i] = size;
        l.tex_offset[i] = take(size * 4u);
    }
    l.min_stride = offset;
    if (offset == 0u) {
        if (why) *why = "FVF 最小步长为 0";
        return false;
    }
    *out = l;
    return true;
}

// ---------------------------------------------------------------------------
// Vertex declaration (D3DVERTEXELEMENT9) multi-stream resolution
// ---------------------------------------------------------------------------

struct DeclElem {
    std::uint32_t stream = 0;
    std::uint32_t offset = 0;
    std::uint32_t type = 0;   // D3DDECLTYPE
    std::uint32_t usage = 0;  // D3DDECLUSAGE
};

struct DeclLayout {
    bool present = false;
    DeclElem pos;
    DeclElem tex;
    DeclElem color;
    bool has_tex = false;
    bool has_color = false;
    std::uint32_t synth_stride = 0;  // 12 / 16 / 20 / 24
    FvfLayout synth;
};

constexpr std::uint32_t kDeclFloat2 = 1u;
constexpr std::uint32_t kDeclFloat3 = 2u;
constexpr std::uint32_t kDeclD3DColor = 4u;
constexpr std::uint32_t kDeclUsagePosition = 0u;
constexpr std::uint32_t kDeclUsageTexCoord = 5u;
constexpr std::uint32_t kDeclUsageColor = 10u;

bool parse_vertex_decl(ThreadCtx& thread, std::uint32_t decl, DeclLayout* out,
                       std::string* why) {
    *out = DeclLayout{};
    out->present = true;
    if (thread.process == nullptr || decl == 0u ||
        !thread.process->com().is_interface(decl, "IDirect3DVertexDeclaration9")) {
        if (why) *why = "D3D9 流水线：顶点声明的元素表不可读（不是本模块建的 / 已被回收）";
        return false;
    }
    const std::uint32_t decl_state = thread.process->com().user_of(decl);
    if (decl_state == 0u ||
        !readable(thread, decl_state, kVertexDeclHeaderBytes) ||
        read_u32(thread, decl_state) != kVertexDeclMagic) {
        if (why) *why = "D3D9 流水线：顶点声明的元素表不可读（不是本模块建的 / 已被回收）";
        return false;
    }
    const std::uint32_t bytes = read_u32(thread, decl_state + kVertexDeclBytes);
    if (bytes == 0u || (bytes % 8u) != 0u ||
        !readable(thread, decl_state + kVertexDeclData, bytes)) {
        if (why) *why = "D3D9 流水线：顶点声明的元素表不可读（不是本模块建的 / 已被回收）";
        return false;
    }
    const std::uint8_t* elems =
        thread.process->memory().base() + decl_state + kVertexDeclData;
    bool have_pos = false;
    for (std::uint32_t at = 0; at + 8u <= bytes; at += 8u) {
        const std::uint32_t stream =
            static_cast<std::uint32_t>(elems[at]) |
            (static_cast<std::uint32_t>(elems[at + 1u]) << 8u);
        if (stream == 0xFFu) break;  // D3DDECL_END
        const std::uint32_t offset =
            static_cast<std::uint32_t>(elems[at + 2u]) |
            (static_cast<std::uint32_t>(elems[at + 3u]) << 8u);
        const std::uint32_t type = elems[at + 4u];
        const std::uint32_t usage = elems[at + 6u];
        const std::uint32_t usage_index = elems[at + 7u];
        DeclElem e;
        e.stream = stream;
        e.offset = offset;
        e.type = type;
        e.usage = usage;
        if (usage == kDeclUsagePosition && usage_index == 0u &&
            type == kDeclFloat3) {
            out->pos = e;
            have_pos = true;
        } else if (usage == kDeclUsageTexCoord && usage_index == 0u &&
                   type == kDeclFloat2) {
            out->tex = e;
            out->has_tex = true;
        } else if (usage == kDeclUsageColor && usage_index == 0u &&
                   type == kDeclD3DColor) {
            out->color = e;
            out->has_color = true;
        } else {
            if (why) {
                char buf[176];
                std::snprintf(
                    buf, sizeof(buf),
                    "D3D9 流水线：顶点声明的元素 stream=%u offset=%u type=%u usage=%u idx=%u 不在本线支持集"
                    "（只支持 POSITION/FLOAT3、TEXCOORD0/FLOAT2、COLOR0/D3DCOLOR）",
                    stream, offset, type, usage, usage_index);
                *why = buf;
            }
            return false;
        }
        if (stream >= 2u) {
            if (why) *why = "D3D9 流水线：顶点声明用到 stream≥2（本线只接 2 条流）";
            return false;
        }
    }
    if (!have_pos) {
        if (why) *why = "D3D9 流水线：顶点声明里没有 POSITION(FLOAT3)";
        return false;
    }
    FvfLayout l;
    l.pos = PosKind::Xyz;
    l.pos_offset = 0u;
    l.min_stride = 12u;
    if (out->has_tex) {
        l.tex_count = 1u;
        l.tex_size[0] = 2u;
        l.tex_offset[0] = l.min_stride;
        l.min_stride += 8u;
    }
    if (out->has_color) {
        l.has_diffuse = true;
        l.diffuse_offset = l.min_stride;
        l.min_stride += 4u;
    }
    out->synth = l;
    out->synth_stride = l.min_stride;
    return true;
}

bool resolve_vertex_layout(ThreadCtx& thread, const DeviceState& state,
                           bool allow_decl, FvfLayout* fvf_out,
                           DeclLayout* decl_out, std::string* why) {
    *fvf_out = FvfLayout{};
    if (decl_out != nullptr) *decl_out = DeclLayout{};
    if (state.vertex_decl != 0u) {
        if (!allow_decl) {
            if (why) *why = "D3D9 流水线：这一条 Draw 不支持顶点声明";
            return false;
        }
        if (state.vertex_decl_gen != 0u &&
            (thread.process == nullptr ||
             !thread.process->com().find(state.vertex_decl) ||
             thread.process->com().generation_of(state.vertex_decl) !=
                 state.vertex_decl_gen)) {
            if (why) *why = "D3D9 流水线：绑定的顶点声明已失效或被复用";
            return false;
        }
        DeclLayout decl;
        if (!parse_vertex_decl(thread, state.vertex_decl, &decl, why)) {
            return false;
        }
        *fvf_out = decl.synth;
        if (decl_out != nullptr) *decl_out = decl;
        return true;
    }
    return parse_fvf(state.fvf, fvf_out, why);
}

bool build_decl_vertices(ThreadCtx& thread, const DeviceState& state,
                         const char* method, const DeclLayout& d,
                         std::uint32_t first, std::uint32_t count,
                         std::vector<std::uint8_t>* out, std::string* why) {
    (void)method;
    struct StreamBinding {
        const std::uint8_t* base = nullptr;
        std::uint32_t offset = 0;
        std::uint32_t stride = 0;
        std::uint32_t length = 0;
    } sb[2];
    const DeclElem* used[3] = {
        &d.pos,
        d.has_tex ? &d.tex : nullptr,
        d.has_color ? &d.color : nullptr,
    };
    auto& com = thread.process->com();
    for (const DeclElem* e : used) {
        if (e == nullptr) continue;
        StreamBinding& s = sb[e->stream];
        if (s.base != nullptr) continue;  // deduplicate per stream
        const std::uint32_t vb_obj = state.streams[e->stream][0];
        const std::uint32_t vb_gen = state.stream_gens[e->stream];
        if (vb_obj == 0u) {
            if (why) *why = "D3D9 流水线：顶点声明用到的流没有 SetStreamSource";
            return false;
        }
        if (!com.find(vb_obj) || vb_gen == 0u ||
            com.generation_of(vb_obj) != vb_gen ||
            !com.is_interface(vb_obj, "IDirect3DVertexBuffer9")) {
            if (why) *why = "D3D9 流水线：顶点声明绑定的顶点缓冲已失效或被复用";
            return false;
        }
        BufferState vb{};
        const std::uint32_t vb_ea = com.user_of(vb_obj);
        if (vb_ea == 0u || !internal_load(thread, vb_ea, kBufferMagic, &vb) ||
            vb.data == 0u || vb.length == 0u ||
            !readable(thread, vb.data, vb.length)) {
            if (why) *why = "D3D9 流水线：顶点声明绑定的顶点缓冲状态块无效";
            return false;
        }
        s.base = thread.process->memory().base() + vb.data;
        s.length = vb.length;
        s.offset = state.streams[e->stream][1];
        s.stride = state.streams[e->stream][2];
        if (s.stride == 0u) {
            if (why) *why = "D3D9 流水线：顶点声明的流步长是 0（SetStreamSource 没给 stride）";
            return false;
        }
    }
    const std::uint32_t elem_bytes[3] = {
        12u,
        d.has_tex ? 8u : 0u,
        d.has_color ? 4u : 0u,
    };
    const std::uint64_t end_vert = static_cast<std::uint64_t>(first) + count;
    for (int k = 0; k < 3; ++k) {
        if (used[k] == nullptr) continue;
        const StreamBinding& s = sb[used[k]->stream];
        const std::uint64_t need =
            static_cast<std::uint64_t>(s.offset) + end_vert * s.stride;
        const std::uint64_t last_end =
            count > 0u
                ? (static_cast<std::uint64_t>(s.offset) +
                   (end_vert - 1u) * s.stride + used[k]->offset + elem_bytes[k])
                : static_cast<std::uint64_t>(s.offset);
        if (need > s.length || last_end > s.length) {
            char buf[192];
            std::snprintf(
                buf, sizeof(buf),
                "D3D9 流水线：声明取顶点越过流 %u 的缓冲（需要 %llu B，缓冲 %u B，stride=%u）",
                used[k]->stream,
                static_cast<unsigned long long>(need > last_end ? need : last_end),
                s.length, s.stride);
            if (why) *why = buf;
            return false;
        }
    }
    out->assign(static_cast<std::size_t>(count) * d.synth_stride, 0u);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t idx = first + i;
        std::uint8_t* dst =
            out->data() + static_cast<std::size_t>(i) * d.synth_stride;
        for (int k = 0; k < 3; ++k) {
            if (used[k] == nullptr) continue;
            const StreamBinding& s = sb[used[k]->stream];
            const std::uint32_t dst_off =
                k == 0 ? 0u
                       : (k == 1 ? d.synth.tex_offset[0]
                                 : d.synth.diffuse_offset);
            std::memcpy(dst + dst_off,
                        s.base + s.offset +
                            static_cast<std::size_t>(idx) * s.stride +
                            used[k]->offset,
                        elem_bytes[k]);
        }
    }
    return true;
}

struct ProcVertex {
    double clip[4] = {0, 0, 0, 1};
    bool pretransformed = false;
    double sx = 0, sy = 0, sz = 0;
    double r = 1, g = 1, b = 1, a = 1;
    double u = 0, v = 0;
};

void load_matrix_state(const DeviceState& state, std::uint32_t index, Mat4* out) {
    *out = load_matrix(state.transform[index % kMaxTransformStates]);
}

void color_from_d3d(std::uint32_t color, double rgba[4]) {
    rgba[0] = static_cast<double>((color >> 16) & 0xFFu) / 255.0;
    rgba[1] = static_cast<double>((color >> 8) & 0xFFu) / 255.0;
    rgba[2] = static_cast<double>(color & 0xFFu) / 255.0;
    rgba[3] = static_cast<double>((color >> 24) & 0xFFu) / 255.0;
}

void material_color(const std::uint32_t material[17], std::uint32_t float_offset,
                    double out[4]) {
    for (int i = 0; i < 4; ++i) {
        out[i] = static_cast<double>(bits_float(material[float_offset + static_cast<std::uint32_t>(i)]));
    }
}

void clamp_color(double c[4]) {
    for (int i = 0; i < 4; ++i) {
        if (!(c[i] >= 0.0)) c[i] = 0.0;
        if (c[i] > 1.0) c[i] = 1.0;
    }
}

void apply_lighting(const DeviceState& state, const FvfLayout& layout,
                    const double world_pos[3], const double normal_in[3],
                    const double vertex_diffuse[4], double out[4]) {
    double md[4], ma[4], me[4];
    material_color(state.material, 0u, md);
    material_color(state.material, 4u, ma);
    material_color(state.material, 12u, me);
    // D3DRS_COLORVERTEX / material source: keep the common D3DMCS_MATERIAL
    // and D3DMCS_COLOR1 semantics.
    if (layout.has_diffuse && (state.render_state[141] & 1u) != 0u) {
        for (int i = 0; i < 4; ++i) md[i] *= vertex_diffuse[i];
    }
    double amb[4] = {0, 0, 0, 0};
    color_from_d3d(state.render_state[139], amb);
    out[0] = me[0] + ma[0] * amb[0];
    out[1] = me[1] + ma[1] * amb[1];
    out[2] = me[2] + ma[2] * amb[2];
    out[3] = me[3] + ma[3] * amb[3];

    double n[3] = {normal_in[0], normal_in[1], normal_in[2]};
    double wm[3];
    // normal transformed by world matrix (3x3 part, row-vector)
    for (int j = 0; j < 3; ++j) {
        wm[j] = n[0] * 0.0 + n[1] * 0.0 + n[2] * 0.0;
    }
    // world rotation from state.transform[256]
    const Mat4 world = load_matrix(state.transform[256]);
    double wn[3];
    for (int j = 0; j < 3; ++j) {
        wn[j] = n[0] * world.m[0 * 4 + j] + n[1] * world.m[1 * 4 + j] +
                n[2] * world.m[2 * 4 + j];
    }
    const double nlen = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
    if (nlen > 1e-12) {
        wn[0] /= nlen; wn[1] /= nlen; wn[2] /= nlen;
    } else {
        wn[0] = 0; wn[1] = 0; wn[2] = 1;
    }
    for (std::uint32_t li = 0; li < kMaxLights; ++li) {
        if (state.light_enable[li] == 0u) continue;
        const std::uint32_t* raw = state.lights[li];
        const std::uint32_t type = raw[0];
        if (type < 1u || type > 3u) continue;
        double ld[4], la[4];
        for (int i = 0; i < 4; ++i) ld[i] = static_cast<double>(bits_float(raw[1 + static_cast<std::uint32_t>(i)]));
        for (int i = 0; i < 4; ++i) la[i] = static_cast<double>(bits_float(raw[9 + static_cast<std::uint32_t>(i)]));
        double lx = 0, ly = 0, lz = 1;
        double atten = 1.0;
        if (type == 3u) {  // directional
            const double dx = static_cast<double>(bits_float(raw[16]));
            const double dy = static_cast<double>(bits_float(raw[17]));
            const double dz = static_cast<double>(bits_float(raw[18]));
            const double dl = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dl > 1e-12) { lx = -dx / dl; ly = -dy / dl; lz = -dz / dl; }
        } else {
            const double px = static_cast<double>(bits_float(raw[13]));
            const double py = static_cast<double>(bits_float(raw[14]));
            const double pz = static_cast<double>(bits_float(raw[15]));
            double dx = px - world_pos[0];
            double dy = py - world_pos[1];
            double dz = pz - world_pos[2];
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dist > 1e-12) { lx = dx / dist; ly = dy / dist; lz = dz / dist; }
            const double a0 = static_cast<double>(bits_float(raw[21]));
            const double a1 = static_cast<double>(bits_float(raw[22]));
            const double a2 = static_cast<double>(bits_float(raw[23]));
            const double denom = a0 + a1 * dist + a2 * dist * dist;
            atten = denom > 1e-12 ? 1.0 / denom : 1.0;
        }
        double ndl = wn[0] * lx + wn[1] * ly + wn[2] * lz;
        if (ndl < 0.0) ndl = 0.0;
        out[0] += md[0] * (la[0] + ld[0] * ndl * atten);
        out[1] += md[1] * (la[1] + ld[1] * ndl * atten);
        out[2] += md[2] * (la[2] + ld[2] * ndl * atten);
        out[3] += md[3] * (la[3] + ld[3] * ndl * atten);
    }
    clamp_color(out);
}

void read_vec_mem(const std::uint8_t* ptr, int count, double* out) {
    for (int i = 0; i < count; ++i) {
        out[i] = static_cast<double>(
            read_f32_mem(ptr + static_cast<std::size_t>(i) * 4u));
    }
}

bool process_vertex_mem(const DeviceState& state, const FvfLayout& layout,
                        const std::uint8_t* ptr, std::uint32_t stride,
                        ProcVertex* out, std::string* why) {
    if (ptr == nullptr || stride < layout.min_stride) {
        if (why) *why = "顶点数据越界或 stride 小于 FVF 最小步长";
        return false;
    }
    ProcVertex v;
    double pos_in[4] = {0, 0, 0, 1};
    if (layout.pos == PosKind::XyzRhw) {
        read_vec_mem(ptr + layout.pos_offset, 4, pos_in);
        v.pretransformed = true;
    } else {
        if (layout.pos == PosKind::Xyzw) {
            read_vec_mem(ptr + layout.pos_offset, 4, pos_in);
        } else {
            read_vec_mem(ptr + layout.pos_offset, 3, pos_in);
            pos_in[3] = 1.0;
        }
    }
    double diffuse[4] = {1, 1, 1, 1};
    if (layout.has_diffuse) {
        color_from_d3d(read_u32_mem(ptr + layout.diffuse_offset), diffuse);
    }
    double uv[2] = {0, 0};
    std::uint32_t texcoord_index = state.stage_state[0][11] & 0xFFFFu;
    if (layout.tex_count > 0u) {
        if (texcoord_index >= layout.tex_count) texcoord_index = 0u;
        const std::uint32_t off = layout.tex_offset[texcoord_index];
        const std::uint32_t size = layout.tex_size[texcoord_index];
        uv[0] = static_cast<double>(read_f32_mem(ptr + off));
        if (size >= 2u) uv[1] = static_cast<double>(read_f32_mem(ptr + off + 4u));
    }
    double normal[3] = {0, 0, 1};
    if (layout.has_normal) read_vec_mem(ptr + layout.normal_offset, 3, normal);

    if (layout.pos == PosKind::XyzRhw) {
        v.sx = pos_in[0];
        v.sy = pos_in[1];
        v.sz = pos_in[2];
        v.r = diffuse[0]; v.g = diffuse[1]; v.b = diffuse[2]; v.a = diffuse[3];
        v.u = uv[0]; v.v = uv[1];
        *out = v;
        return true;
    }

    const Mat4 world = load_matrix(state.transform[256]);
    const Mat4 view = load_matrix(state.transform[2]);
    const Mat4 proj = load_matrix(state.transform[3]);
    double p1[4], p2[4], clip[4];
    mul_vec4(world, pos_in, p1);
    mul_vec4(view, p1, p2);
    mul_vec4(proj, p2, clip);

    if (state.render_state[137] != 0u) {
        double lit[4];
        const double wp[3] = {p1[0], p1[1], p1[2]};
        apply_lighting(state, layout, wp, normal, diffuse, lit);
        v.r = lit[0]; v.g = lit[1]; v.b = lit[2]; v.a = lit[3];
    } else {
        v.r = diffuse[0]; v.g = diffuse[1]; v.b = diffuse[2]; v.a = diffuse[3];
    }
    if (state.render_state[141] != 0u && state.render_state[137] == 0u) {
        // unlit: vertex color already used
    }
    for (int i = 0; i < 4; ++i) v.clip[i] = clip[i];
    v.u = uv[0];
    v.v = uv[1];
    *out = v;
    return true;
}

bool process_vertex(ThreadCtx& thread, const DeviceState& state,
                    const FvfLayout& layout, std::uint32_t ea, std::uint32_t stride,
                    ProcVertex* out, std::string* why) {
    if (!readable(thread, ea, layout.min_stride) || stride < layout.min_stride) {
        if (why) *why = "顶点数据越界或 stride 小于 FVF 最小步长";
        return false;
    }
    return process_vertex_mem(
        state, layout, thread.process->memory().base() + ea, stride, out, why);
}

// ---------------------------------------------------------------------------
// Clipping / viewport projection
// ---------------------------------------------------------------------------

struct ScreenVertex {
    double x = 0, y = 0, z = 0;
    double r = 1, g = 1, b = 1, a = 1;  // already multiplied by invw
    double u = 0, v = 0;                 // already multiplied by invw
    double invw = 1;
};

bool finite_d(double v) { return std::isfinite(v); }

void viewport_from_state(const DeviceState& state, int* vx, int* vy,
                         int* vw, int* vh) {
    *vx = static_cast<int>(state.viewport[0]);
    *vy = static_cast<int>(state.viewport[1]);
    *vw = static_cast<int>(state.viewport[2]);
    *vh = static_cast<int>(state.viewport[3]);
    if (*vw <= 0) *vw = static_cast<int>(state.width);
    if (*vh <= 0) *vh = static_cast<int>(state.height);
}

bool to_screen(const ProcVertex& p, const DeviceState& state, ScreenVertex* out) {
    const double vx = static_cast<double>(state.viewport[0]);
    const double vy = static_cast<double>(state.viewport[1]);
    const double vw = state.viewport[2] != 0u ? static_cast<double>(state.viewport[2])
                                              : static_cast<double>(state.width);
    const double vh = state.viewport[3] != 0u ? static_cast<double>(state.viewport[3])
                                              : static_cast<double>(state.height);
    ScreenVertex s;
    if (p.pretransformed) {
        s.x = p.sx; s.y = p.sy; s.z = p.sz;
        s.r = p.r; s.g = p.g; s.b = p.b; s.a = p.a;
        s.u = p.u; s.v = p.v;
        s.invw = 1.0;
    } else {
        const double w = p.clip[3];
        if (!(w > 1e-12) || !finite_d(w)) return false;
        const double iw = 1.0 / w;
        const double ndc_x = p.clip[0] * iw;
        const double ndc_y = p.clip[1] * iw;
        const double ndc_z = p.clip[2] * iw;
        if (!finite_d(ndc_x) || !finite_d(ndc_y) || !finite_d(ndc_z)) return false;
        s.x = vx + (ndc_x * 0.5 + 0.5) * vw;
        s.y = vy + (0.5 - ndc_y * 0.5) * vh;
        s.z = ndc_z;
        s.r = p.r * iw; s.g = p.g * iw; s.b = p.b * iw; s.a = p.a * iw;
        s.u = p.u * iw; s.v = p.v * iw;
        s.invw = iw;
    }
    *out = s;
    return true;
}

struct ClipVert {
    double c[4];
    bool pre = false;
    double sx = 0, sy = 0, sz = 0;
    double r = 1, g = 1, b = 1, a = 1;
    double u = 0, v = 0;
};

ClipVert make_clip(const ProcVertex& p) {
    ClipVert v;
    v.pre = p.pretransformed;
    if (p.pretransformed) {
        v.sx = p.sx; v.sy = p.sy; v.sz = p.sz;
    } else {
        for (int i = 0; i < 4; ++i) v.c[i] = p.clip[i];
    }
    v.r = p.r; v.g = p.g; v.b = p.b; v.a = p.a;
    v.u = p.u; v.v = p.v;
    return v;
}

double plane_value(const ClipVert& v, int plane, const DeviceState& state) {
    if (v.pre) {
        const double vx = static_cast<double>(state.viewport[0]);
        const double vy = static_cast<double>(state.viewport[1]);
        const double vw = state.viewport[2] != 0u ? static_cast<double>(state.viewport[2])
                                                  : static_cast<double>(state.width);
        const double vh = state.viewport[3] != 0u ? static_cast<double>(state.viewport[3])
                                                  : static_cast<double>(state.height);
        switch (plane) {
            case 0: return v.sx - vx;
            case 1: return vx + vw - v.sx;
            case 2: return v.sy - vy;
            case 3: return vy + vh - v.sy;
            case 4: return v.sz;
            default: return 1.0 - v.sz;
        }
    }
    switch (plane) {
        case 0: return v.c[0] + v.c[3];
        case 1: return v.c[3] - v.c[0];
        case 2: return v.c[1] + v.c[3];
        case 3: return v.c[3] - v.c[1];
        case 4: return v.c[2];
        default: return v.c[3] - v.c[2];
    }
}

ClipVert lerp_clip(const ClipVert& a, const ClipVert& b, double t) {
    ClipVert o;
    o.pre = a.pre;
    o.sx = a.sx + (b.sx - a.sx) * t;
    o.sy = a.sy + (b.sy - a.sy) * t;
    o.sz = a.sz + (b.sz - a.sz) * t;
    for (int i = 0; i < 4; ++i) o.c[i] = a.c[i] + (b.c[i] - a.c[i]) * t;
    o.r = a.r + (b.r - a.r) * t;
    o.g = a.g + (b.g - a.g) * t;
    o.b = a.b + (b.b - a.b) * t;
    o.a = a.a + (b.a - a.a) * t;
    o.u = a.u + (b.u - a.u) * t;
    o.v = a.v + (b.v - a.v) * t;
    return o;
}

std::vector<ClipVert> clip_polygon(const std::vector<ClipVert>& in,
                                   const DeviceState& state) {
    std::vector<ClipVert> poly = in;
    for (int plane = 0; plane < 6 && !poly.empty(); ++plane) {
        std::vector<ClipVert> out;
        const std::size_t n = poly.size();
        for (std::size_t i = 0; i < n; ++i) {
            const ClipVert& a = poly[i];
            const ClipVert& b = poly[(i + 1) % n];
            const double fa = plane_value(a, plane, state);
            const double fb = plane_value(b, plane, state);
            const bool ina = fa >= 0.0;
            const bool inb = fb >= 0.0;
            if (ina && inb) {
                out.push_back(b);
            } else if (ina && !inb) {
                const double denom = fa - fb;
                if (std::fabs(denom) > 1e-15) out.push_back(lerp_clip(a, b, fa / denom));
            } else if (!ina && inb) {
                const double denom = fa - fb;
                if (std::fabs(denom) > 1e-15) out.push_back(lerp_clip(a, b, fa / denom));
                out.push_back(b);
            }
        }
        poly = std::move(out);
    }
    return poly;
}

bool clipvert_to_screen(const ClipVert& c, const DeviceState& state,
                        ScreenVertex* out) {
    if (c.pre) {
        ScreenVertex s;
        s.x = c.sx; s.y = c.sy; s.z = c.sz;
        s.r = c.r; s.g = c.g; s.b = c.b; s.a = c.a;
        s.u = c.u; s.v = c.v;
        s.invw = 1.0;
        *out = s;
        return true;
    }
    const double w = c.c[3];
    if (!(w > 1e-12) || !finite_d(w)) return false;
    const double iw = 1.0 / w;
    const double vx = static_cast<double>(state.viewport[0]);
    const double vy = static_cast<double>(state.viewport[1]);
    const double vw = state.viewport[2] != 0u ? static_cast<double>(state.viewport[2])
                                              : static_cast<double>(state.width);
    const double vh = state.viewport[3] != 0u ? static_cast<double>(state.viewport[3])
                                              : static_cast<double>(state.height);
    ScreenVertex s;
    const double nx = c.c[0] * iw;
    const double ny = c.c[1] * iw;
    const double nz = c.c[2] * iw;
    if (!finite_d(nx) || !finite_d(ny) || !finite_d(nz)) return false;
    s.x = vx + (nx * 0.5 + 0.5) * vw;
    s.y = vy + (0.5 - ny * 0.5) * vh;
    s.z = nz;
    s.r = c.r * iw; s.g = c.g * iw; s.b = c.b * iw; s.a = c.a * iw;
    s.u = c.u * iw; s.v = c.v * iw;
    s.invw = iw;
    *out = s;
    return true;
}

GpuRasterVertex to_gpu_vertex(const ScreenVertex& s) {
    GpuRasterVertex g;
    g.x = static_cast<float>(s.x);
    g.y = static_cast<float>(s.y);
    g.z = static_cast<float>(s.z);
    g.r = static_cast<float>(s.r);
    g.g = static_cast<float>(s.g);
    g.b = static_cast<float>(s.b);
    g.a = static_cast<float>(s.a);
    g.u = static_cast<float>(s.u);
    g.v = static_cast<float>(s.v);
    g.invw = static_cast<float>(s.invw);
    return g;
}

// ---------------------------------------------------------------------------
// GPU target / texture / state
// ---------------------------------------------------------------------------

GpuRaster* get_gpu(ThreadCtx& thread) {
    if (thread.process == nullptr) return nullptr;
    return thread.process->host().gpuRaster();
}

bool load_surface_state(ThreadCtx& thread, std::uint32_t obj, SurfaceState* out,
                        std::string* why) {
    if (thread.process == nullptr || obj == 0u ||
        !thread.process->com().find(obj)) {
        if (why) *why = "surface/texture object is not alive";
        return false;
    }
    const std::uint32_t ea = thread.process->com().user_of(obj);
    if (ea == 0u || !internal_load(thread, ea, kSurfaceMagic, out)) {
        if (why) *why = "surface/texture state block missing";
        return false;
    }
    return true;
}

bool current_color_target(ThreadCtx& thread, const DeviceState& state,
                          std::uint32_t* out_obj, SurfaceState* out, std::string* why) {
    std::uint32_t obj = state.render_targets[0] != 0u ? state.render_targets[0]
                                                      : state.backbuffer_obj;
    if (obj == 0u) {
        if (why) *why = "no color target bound";
        return false;
    }
    if (!load_surface_state(thread, obj, out, why)) return false;
    if (out_obj != nullptr) *out_obj = obj;
    return true;
}

bool map_address(std::uint32_t v, GpuAddress* out) {
    switch (v) {
        case 1u: *out = GpuAddress::Wrap; return true;  // WRAP
        case 2u: *out = GpuAddress::Mirror; return true;  // MIRROR
        case 3u: *out = GpuAddress::Clamp; return true;  // CLAMP
        default: return false;
    }
}

bool map_filter(std::uint32_t v, GpuFilter* out) {
    switch (v) {
        case 1u: *out = GpuFilter::Point; return true;
        case 2u: case 3u: *out = GpuFilter::Linear; return true;
        default: return false;
    }
}

bool build_sampler(const DeviceState& state, GpuSampler* out, std::string* why) {
    GpuSampler s;
    if (!map_address(state.sampler_state[0][1], &s.address_u) ||
        !map_address(state.sampler_state[0][2], &s.address_v) ||
        !map_filter(state.sampler_state[0][5], &s.mag_filter) ||
        !map_filter(state.sampler_state[0][6], &s.min_filter)) {
        if (why) *why = "stage-0 sampler state cannot be expressed by SDL_GPU";
        return false;
    }
    const std::uint32_t mip = state.sampler_state[0][7];
    if (mip > 3u) {
        if (why) *why = "stage-0 MIPFILTER value invalid";
        return false;
    }
    s.mipmap = mip != 0u;
    *out = s;
    return true;
}

// stage 0 的 CURRENT 就是 DIFFUSE（纹理级链的输入 = 顶点色）；TFACTOR 是整批 Draw 的常量色。
enum class ConstSrc : std::uint8_t { None = 0, Diffuse, TFactor };
bool const_arg_at_stage0(std::uint32_t arg, ConstSrc* out) {
    if (arg == 0u || arg == 1u) {
        *out = ConstSrc::Diffuse;
        return true;
    }
    if (arg == 3u) {
        *out = ConstSrc::TFactor;
        return true;
    }
    return false;
}
bool arg_is_texture(std::uint32_t arg) { return arg == 2u; }

enum class ExprKind : std::uint8_t { Const = 0, Texture, ModulateTextureConst, Unsupported };
struct StageExpr {
    ExprKind kind = ExprKind::Unsupported;
    ConstSrc ck = ConstSrc::None;  // kind==Const / ModulateTextureConst 时有效
};

StageExpr stage_expr_for(std::uint32_t op, std::uint32_t arg1,
                         std::uint32_t arg2) {
    StageExpr e;
    ConstSrc ck = ConstSrc::None;
    switch (op) {
        case 1u:  // D3DTOP_DISABLE == SELECTARG1
            return stage_expr_for(2u, arg1, 0u);
        case 2u:  // D3DTOP_SELECTARG1
            if (arg_is_texture(arg1)) { e.kind = ExprKind::Texture; return e; }
            if (const_arg_at_stage0(arg1, &ck)) { e.kind = ExprKind::Const; e.ck = ck; return e; }
            return e;
        case 3u:  // D3DTOP_SELECTARG2
            if (arg_is_texture(arg2)) { e.kind = ExprKind::Texture; return e; }
            if (const_arg_at_stage0(arg2, &ck)) { e.kind = ExprKind::Const; e.ck = ck; return e; }
            return e;
        case 4u: {  // D3DTOP_MODULATE
            ConstSrc c1 = ConstSrc::None;
            ConstSrc c2 = ConstSrc::None;
            if (arg_is_texture(arg1) && const_arg_at_stage0(arg2, &c2)) {
                e.kind = ExprKind::ModulateTextureConst;
                e.ck = c2;
                return e;
            }
            if (const_arg_at_stage0(arg1, &c1) && arg_is_texture(arg2)) {
                e.kind = ExprKind::ModulateTextureConst;
                e.ck = c1;
                return e;
            }
            return e;
        }
        default:
            return e;
    }
}

void note_const(ConstSrc ck, bool* has_diffuse, bool* has_tfactor) {
    if (ck == ConstSrc::Diffuse) *has_diffuse = true;
    else if (ck == ConstSrc::TFactor) *has_tfactor = true;
}

bool texture_mode_for(const DeviceState& state, bool texture_present,
                      GpuTexMode* mode, bool* color_from_tfactor,
                      std::string* why) {
    if (mode == nullptr) {
        if (why) *why = "texture_mode_for: mode 为空";
        return false;
    }
    if (color_from_tfactor != nullptr) *color_from_tfactor = false;
    const std::uint32_t op_c = state.stage_state[0][1];
    const std::uint32_t a1_c = state.stage_state[0][2];
    const std::uint32_t a2_c = state.stage_state[0][3];
    const std::uint32_t op_a = state.stage_state[0][4];
    const std::uint32_t a1_a = state.stage_state[0][5];
    const std::uint32_t a2_a = state.stage_state[0][6];
    const StageExpr cs = stage_expr_for(op_c, a1_c, a2_c);
    const StageExpr as = stage_expr_for(op_a, a1_a, a2_a);
    if (cs.kind == ExprKind::Unsupported || as.kind == ExprKind::Unsupported) {
        if (why) {
            char buf[224];
            std::snprintf(buf, sizeof(buf),
                          "纹理级 0 的 op/arg 不能等价表达（color op=%u arg=%u/%u，alpha op=%u arg=%u/%u）",
                          op_c, a1_c, a2_c, op_a, a1_a, a2_a);
            *why = buf;
        }
        return false;
    }
    // GPU 片元着色器只有一个"顶点色"输入槽：DIFFUSE 与 TFACTOR 不能同时出现（否则无法区分）。
    bool has_diffuse = false;
    bool has_tfactor = false;
    note_const(cs.ck, &has_diffuse, &has_tfactor);
    note_const(as.ck, &has_diffuse, &has_tfactor);
    if (has_diffuse && has_tfactor) {
        if (why) *why = "纹理级 0 同时用了 DIFFUSE 与 TFACTOR（GPU 只有一个顶点色输入槽）";
        return false;
    }
    if (!texture_present) {
        if (has_tfactor) {
            if (why) *why = "无纹理时纹理级 0 不支持 TFACTOR";
            return false;
        }
        // No texture bound: D3D9 samples white (1,1,1,1).  Only the common
        // modulate/select identity forms are expressible as vertex color.
        *mode = GpuTexMode::ModulateBoth;
        return true;
    }
    const bool use_tfactor = has_tfactor;
    // 组合 → 片元置换（Const 槽在 GPU 上由顶点色承载：DIFFUSE 原样，TFACTOR 整批替换）
    auto pair = [](ExprKind c, ExprKind a) {
        return static_cast<int>(c) * 8 + static_cast<int>(a);
    };
    const int key = pair(cs.kind, as.kind);
    switch (key) {
        case pair(ExprKind::ModulateTextureConst, ExprKind::ModulateTextureConst):
            *mode = GpuTexMode::ModulateBoth;
            break;
        case pair(ExprKind::Texture, ExprKind::Texture):
            *mode = GpuTexMode::SelectTextureBoth;
            break;
        case pair(ExprKind::ModulateTextureConst, ExprKind::Texture):
            *mode = GpuTexMode::ModulateColorSelectAlpha;
            break;
        case pair(ExprKind::Texture, ExprKind::ModulateTextureConst):
            *mode = GpuTexMode::SelectColorModulateAlpha;
            break;
        case pair(ExprKind::ModulateTextureConst, ExprKind::Const):
            *mode = GpuTexMode::ModulateColorDiffuseAlpha;
            break;
        case pair(ExprKind::Texture, ExprKind::Const):
            *mode = GpuTexMode::SelectColorDiffuseAlpha;
            break;
        default:
            if (why) *why = "纹理级 0 的组合（Const/Const 或 Const 在颜色侧）没有 GPU 片元置换";
            return false;
    }
    if (color_from_tfactor != nullptr) *color_from_tfactor = use_tfactor;
    return true;
}

// Resolve bound stage-0 texture.
bool bound_stage0_texture(ThreadCtx& thread, const DeviceState& state,
                          GpuRasterTexture* out, bool* present,
                          std::string* why) {
    if (present != nullptr) *present = false;
    const std::uint32_t obj = state.bound_textures[0];
    if (obj == 0u) return true;
    if (!thread.process->com().is_interface(obj, "IDirect3DTexture9")) {
        if (why) *why = "stage-0 bound texture is not an IDirect3DTexture9";
        return false;
    }
    SurfaceState s;
    if (!load_surface_state(thread, obj, &s, why)) return false;
    if (s.is_texture == 0u || s.pixels == 0u || s.width == 0u || s.height == 0u) {
        if (why) *why = "stage-0 texture state invalid";
        return false;
    }
    const SurfaceFormat fmt = surfaceFormatForD3d(s.format);
    if (fmt.bpp != 32u) {
        if (why) *why = "SDL_GPU 只支持 32bpp 纹理";
        return false;
    }
    GpuRasterTexture t;
    t.pixels = thread.process->memory().base() + s.pixels;
    t.pitch = s.pitch;
    t.width = static_cast<int>(s.width);
    t.height = static_cast<int>(s.height);
    t.format = fmt;
    t.key = static_cast<const void*>(t.pixels);
    t.generation = s.content_version;
    t.serial = s.serial;
    if (!build_sampler(state, &t.sampler, why)) return false;
    *out = t;
    if (present != nullptr) *present = true;
    return true;
}

bool map_blend_factor(std::uint32_t v, GpuBlendFactor* out) {
    switch (v) {
        case 1u: *out = GpuBlendFactor::Zero; return true;
        case 2u: *out = GpuBlendFactor::One; return true;
        case 3u: *out = GpuBlendFactor::SrcColor; return true;
        case 4u: *out = GpuBlendFactor::InvSrcColor; return true;
        case 5u: *out = GpuBlendFactor::SrcAlpha; return true;
        case 6u: *out = GpuBlendFactor::InvSrcAlpha; return true;
        case 7u: *out = GpuBlendFactor::DstAlpha; return true;
        case 8u: *out = GpuBlendFactor::InvDstAlpha; return true;
        case 9u: *out = GpuBlendFactor::DstColor; return true;
        case 10u: *out = GpuBlendFactor::InvDstColor; return true;
        case 11u: *out = GpuBlendFactor::SrcAlphaSaturate; return true;
        default: return false;
    }
}

bool map_blend_op(std::uint32_t v, GpuBlendOp* out) {
    switch (v) {
        case 1u: *out = GpuBlendOp::Add; return true;
        case 2u: *out = GpuBlendOp::Subtract; return true;
        case 3u: *out = GpuBlendOp::ReverseSubtract; return true;
        case 4u: *out = GpuBlendOp::Min; return true;
        case 5u: *out = GpuBlendOp::Max; return true;
        default: return false;
    }
}

bool build_raster_state(const DeviceState& state, int target_w, int target_h,
                        GpuRasterState* out, std::string* why) {
    GpuRasterState s;
    int vx = 0, vy = 0, vw = target_w, vh = target_h;
    viewport_from_state(state, &vx, &vy, &vw, &vh);
    s.viewport_x = vx; s.viewport_y = vy;
    s.viewport_w = vw; s.viewport_h = vh;
    s.scissor_x0 = static_cast<int>(state.scissor[0]);
    s.scissor_y0 = static_cast<int>(state.scissor[1]);
    s.scissor_x1 = static_cast<int>(state.scissor[2]);
    s.scissor_y1 = static_cast<int>(state.scissor[3]);
    if (s.scissor_x1 <= s.scissor_x0 || s.scissor_y1 <= s.scissor_y0) {
        s.scissor_x0 = 0; s.scissor_y0 = 0;
        s.scissor_x1 = target_w; s.scissor_y1 = target_h;
    }
    s.scissor_enabled = state.render_state[174] != 0u;
    s.depth_test = state.render_state[7] != 0u;
    s.depth_write = state.render_state[14] != 0u;
    s.depth_func = state.render_state[23];
    s.blend = state.render_state[27] != 0u;
    s.separate_alpha_blend = state.render_state[206] != 0u;
    if (!map_blend_factor(state.render_state[19], &s.src_blend) ||
        !map_blend_factor(state.render_state[20], &s.dst_blend) ||
        !map_blend_op(state.render_state[171], &s.blend_op)) {
        if (why) *why = "混合状态组合无法表达";
        return false;
    }
    if (s.separate_alpha_blend) {
        if (!map_blend_factor(state.render_state[207], &s.src_blend_alpha) ||
            !map_blend_factor(state.render_state[208], &s.dst_blend_alpha) ||
            !map_blend_op(state.render_state[209], &s.blend_op_alpha)) {
            if (why) *why = "separate-alpha 混合组合无法表达";
            return false;
        }
    } else {
        s.src_blend_alpha = s.src_blend;
        s.dst_blend_alpha = s.dst_blend;
        s.blend_op_alpha = s.blend_op;
    }
    s.color_write = static_cast<std::uint8_t>(state.render_state[168] & 0xFu);
    *out = s;
    return true;
}

bool prepare_target(ThreadCtx& thread, const DeviceState& state, GpuRaster* gpu,
                    SurfaceState* target, SurfaceState* out_target,
                    std::uint8_t** out_base, std::string* why) {
    if (gpu == nullptr || !gpu->rasterActive()) {
        if (why) *why = "没有可用的 SDL_GPU 光栅后端";
        return false;
    }
    if (!current_color_target(thread, state, nullptr, target, why)) return false;
    if (target->pixels == 0u || target->width == 0u || target->height == 0u) {
        if (why) *why = "颜色目标没有像素";
        return false;
    }
    const SurfaceFormat fmt = surfaceFormatForD3d(target->format);
    if (fmt.bpp != 32u) {
        if (why) *why = "SDL_GPU 只支持 32bpp 颜色目标";
        return false;
    }
    auto* base = thread.process->memory().base() + target->pixels;
    if (!gpu->rasterPrepare(fmt, static_cast<int>(target->width),
                            static_cast<int>(target->height), why, base)) {
        return false;
    }
    if (!gpu->rasterDirty()) {
        if (!gpu->rasterSyncFromGuest(base, target->pitch,
                                      static_cast<int>(target->width),
                                      static_cast<int>(target->height), why)) {
            return false;
        }
    }
    *out_target = *target;
    *out_base = base;
    return true;
}

bool finish_gpu_batch(ThreadCtx& thread, GpuRaster* gpu,
                      const SurfaceState& target, const DeviceState& state,
                      const GpuRasterState& gs, bool color_from_tfactor,
                      std::vector<GpuRasterVertex>* triangles,
                      const GpuRasterTexture* texture, std::string* why) {
    (void)thread;
    (void)target;
    if (triangles->empty()) return true;
    // TFACTOR（D3DRS_TEXTUREFACTOR）是每批 Draw 的常量色：GPU 顶点色整批替换成它。
    if (texture != nullptr && color_from_tfactor) {
        double tf[4] = {1.0, 1.0, 1.0, 1.0};
        color_from_d3d(state.render_state[60], tf);
        const float tf_r = static_cast<float>(tf[0]);
        const float tf_g = static_cast<float>(tf[1]);
        const float tf_b = static_cast<float>(tf[2]);
        const float tf_a = static_cast<float>(tf[3]);
        for (GpuRasterVertex& gv : *triangles) {
            gv.r = tf_r * gv.invw;
            gv.g = tf_g * gv.invw;
            gv.b = tf_b * gv.invw;
            gv.a = tf_a * gv.invw;
        }
    }
    return gpu->rasterQueue(triangles->data(), triangles->size(), texture, gs, why);
}

// ---------------------------------------------------------------------------
// Vertex reader helpers for the four Draw entry points
// ---------------------------------------------------------------------------

bool validate_stride(const FvfLayout& layout, std::uint32_t stride,
                     std::string* why) {
    if (layout.min_stride == 0u || stride < layout.min_stride) {
        if (why) *why = "stride 小于 FVF 最小步长";
        return false;
    }
    return true;
}

std::uint32_t index_count_for_prim(std::uint32_t prim, std::uint32_t prim_count,
                                   std::string* why) {
    switch (prim) {
        case 1u: return prim_count;            // POINTLIST
        case 2u: return prim_count * 2u;       // LINELIST
        case 3u: return prim_count + 1u;       // LINESTRIP
        case 4u: return prim_count * 3u;       // TRIANGLELIST
        case 5u: return prim_count + 2u;       // TRIANGLESTRIP
        case 6u: return prim_count + 2u;       // TRIANGLEFAN
        default:
            if (why) *why = "primitive type 非法";
            return 0u;
    }
}

void emit_triangle(const DeviceState& state, const ProcVertex& a,
                   const ProcVertex& b, const ProcVertex& c,
                   std::vector<GpuRasterVertex>* out) {
    std::vector<ClipVert> in = {make_clip(a), make_clip(b), make_clip(c)};
    const std::vector<ClipVert> clipped = clip_polygon(in, state);
    if (clipped.size() < 3u) return;
    std::vector<ScreenVertex> sv;
    sv.reserve(clipped.size());
    for (const ClipVert& cv : clipped) {
        ScreenVertex s;
        if (!clipvert_to_screen(cv, state, &s)) return;
        sv.push_back(s);
    }
    const std::uint32_t cull = state.render_state[22];
    auto push = [&](const ScreenVertex& s0, const ScreenVertex& s1,
                    const ScreenVertex& s2) {
        const double area = (s1.x - s0.x) * (s2.y - s0.y) -
                            (s1.y - s0.y) * (s2.x - s0.x);
        if (!std::isfinite(area) || std::fabs(area) < 1e-12) return;
        if (area > 0.0) {
            if (cull == 2u) return;  // D3DCULL_CW
        } else if (cull == 3u) {
            return;                  // D3DCULL_CCW
        }
        out->push_back(to_gpu_vertex(s0));
        out->push_back(to_gpu_vertex(s1));
        out->push_back(to_gpu_vertex(s2));
    };
    for (std::size_t i = 1; i + 1 < sv.size(); ++i) push(sv[0], sv[i], sv[i + 1]);
}

void emit_line(const DeviceState& state, const ProcVertex& a,
               const ProcVertex& b, std::vector<GpuRasterVertex>* out) {
    ScreenVertex s0, s1;
    if (!to_screen(a, state, &s0) || !to_screen(b, state, &s1)) return;
    const int vx = static_cast<int>(state.viewport[0]);
    const int vy = static_cast<int>(state.viewport[1]);
    const int vw = state.viewport[2] != 0u ? static_cast<int>(state.viewport[2]) : static_cast<int>(state.width);
    const int vh = state.viewport[3] != 0u ? static_cast<int>(state.viewport[3]) : static_cast<int>(state.height);
    const double xmin = vx, xmax = vx + vw, ymin = vy, ymax = vy + vh;
    double x0 = s0.x, y0 = s0.y, x1 = s1.x, y1 = s1.y;
    double t0 = 0.0, t1 = 1.0;
    const double dx = x1 - x0, dy = y1 - y0;
    auto clip = [&](double p, double q) {
        if (std::fabs(p) < 1e-15) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    if (!clip(-dx, x0 - xmin) || !clip(dx, xmax - x0) ||
        !clip(-dy, y0 - ymin) || !clip(dy, ymax - y0)) return;
    if (t1 < t0) return;
    const double ax = x0 + dx * t0, ay = y0 + dy * t0;
    const double bx = x0 + dx * t1, by = y0 + dy * t1;
    if (std::fabs(bx - ax) < 1e-9 && std::fabs(by - ay) < 1e-9) {
        // Point-like segment: draw a 1px quad centered on the pixel.
        const double qx = std::floor(ax);
        const double qy = std::floor(ay);
        const GpuRasterVertex v0 = [&] {
            GpuRasterVertex g = to_gpu_vertex(s0);
            g.x = static_cast<float>(qx); g.y = static_cast<float>(qy);
            g.u = static_cast<float>(a.u); g.v = static_cast<float>(a.v);
            g.r = static_cast<float>(a.r); g.g = static_cast<float>(a.g);
            g.b = static_cast<float>(a.b); g.a = static_cast<float>(a.a);
            g.invw = 1.0f;
            return g;
        }();
        GpuRasterVertex v1 = v0; v1.x += 1.0f;
        GpuRasterVertex v2 = v0; v2.y += 1.0f;
        GpuRasterVertex v3 = v1; v3.y += 1.0f;
        out->push_back(v0); out->push_back(v1); out->push_back(v2);
        out->push_back(v1); out->push_back(v3); out->push_back(v2);
        return;
    }
    const double ldx = bx - ax, ldy = by - ay;
    const double len = std::sqrt(ldx * ldx + ldy * ldy);
    if (len < 1e-12) return;
    const double nx = -ldy / len * 0.5;
    const double ny = ldx / len * 0.5;
    ScreenVertex p0 = s0, p1 = s1, p2 = s0, p3 = s1;
    p0.x = ax + nx; p0.y = ay + ny;
    p1.x = ax - nx; p1.y = ay - ny;
    p2.x = bx + nx; p2.y = by + ny;
    p3.x = bx - nx; p3.y = by - ny;
    // interpolate color/uv along t
    for (ScreenVertex* p : {&p0, &p1, &p2, &p3}) {
        const double tt = (p == &p0 || p == &p1) ? t0 : t1;
        p->r = s0.r + (s1.r - s0.r) * tt;
        p->g = s0.g + (s1.g - s0.g) * tt;
        p->b = s0.b + (s1.b - s0.b) * tt;
        p->a = s0.a + (s1.a - s0.a) * tt;
        p->u = s0.u + (s1.u - s0.u) * tt;
        p->v = s0.v + (s1.v - s0.v) * tt;
        p->invw = 1.0;
        p->z = s0.z + (s1.z - s0.z) * tt;
    }
    out->push_back(to_gpu_vertex(p0));
    out->push_back(to_gpu_vertex(p2));
    out->push_back(to_gpu_vertex(p1));
    out->push_back(to_gpu_vertex(p1));
    out->push_back(to_gpu_vertex(p2));
    out->push_back(to_gpu_vertex(p3));
}

void emit_point(const DeviceState& state, const ProcVertex& a,
                std::vector<GpuRasterVertex>* out) {
    ScreenVertex s;
    if (!to_screen(a, state, &s)) return;
    const double qx = std::floor(s.x);
    const double qy = std::floor(s.y);
    GpuRasterVertex v0;
    v0.x = static_cast<float>(qx); v0.y = static_cast<float>(qy);
    v0.z = static_cast<float>(s.z);
    v0.r = static_cast<float>(a.r); v0.g = static_cast<float>(a.g);
    v0.b = static_cast<float>(a.b); v0.a = static_cast<float>(a.a);
    v0.u = static_cast<float>(a.u); v0.v = static_cast<float>(a.v);
    v0.invw = 1.0f;
    GpuRasterVertex v1 = v0; v1.x += 1.0f;
    GpuRasterVertex v2 = v0; v2.y += 1.0f;
    GpuRasterVertex v3 = v1; v3.y += 1.0f;
    out->push_back(v0); out->push_back(v1); out->push_back(v2);
    out->push_back(v1); out->push_back(v3); out->push_back(v2);
}

// ---------------------------------------------------------------------------
// State block snapshots and vertex declarations
// ---------------------------------------------------------------------------

struct StateSnapshot {
    std::uint32_t device_obj = 0;
    std::uint32_t type = 0;
    DeviceState state{};
    std::uint32_t tex_gens[kMaxTextures]{};
    bool refs_held = false;
};

std::map<std::uint32_t, StateSnapshot>& snapshots() {
    static std::map<std::uint32_t, StateSnapshot>* map =
        new std::map<std::uint32_t, StateSnapshot>();
    return *map;
}

std::uint32_t next_state_block_serial() {
    static std::uint32_t next = 1u;
    return next++;
}

void release_if_same(ThreadCtx& thread, std::uint32_t obj,
                     std::uint32_t generation) {
    if (obj == 0u || thread.process == nullptr) return;
    auto& com = thread.process->com();
    if (!com.find(obj)) return;
    if (generation != 0u && com.generation_of(obj) != generation) return;
    (void)com.release(thread, obj);
}

void release_snapshot_refs(ThreadCtx& thread, StateSnapshot& snap) {
    if (!snap.refs_held || thread.process == nullptr) return;
    auto& com = thread.process->com();
    for (std::uint32_t i = 0; i < kMaxTextures; ++i) {
        const std::uint32_t obj = snap.state.bound_textures[i];
        if (obj != 0u && com.find(obj)) {
            (void)com.release(thread, obj);
        }
    }
    for (std::uint32_t i = 0; i < kMaxStreams; ++i) {
        const std::uint32_t obj = snap.state.streams[i][0];
        if (obj != 0u && com.find(obj)) {
            (void)com.release(thread, obj);
        }
    }
    if (snap.state.indices != 0u && com.find(snap.state.indices)) {
        (void)com.release(thread, snap.state.indices);
    }
    if (snap.state.vertex_decl != 0u && com.find(snap.state.vertex_decl)) {
        (void)com.release(thread, snap.state.vertex_decl);
    }
    snap.refs_held = false;
}

void hold_snapshot_refs(ThreadCtx& thread, StateSnapshot& snap) {
    if (thread.process == nullptr) return;
    auto& com = thread.process->com();
    for (std::uint32_t i = 0; i < kMaxTextures; ++i) {
        const std::uint32_t obj = snap.state.bound_textures[i];
        if (obj != 0u) (void)com.add_ref(thread, obj);
    }
    for (std::uint32_t i = 0; i < kMaxStreams; ++i) {
        const std::uint32_t obj = snap.state.streams[i][0];
        if (obj != 0u) (void)com.add_ref(thread, obj);
    }
    if (snap.state.indices != 0u) (void)com.add_ref(thread, snap.state.indices);
    if (snap.state.vertex_decl != 0u) (void)com.add_ref(thread, snap.state.vertex_decl);
    snap.refs_held = true;
}

bool load_handle(ThreadCtx& thread, std::uint32_t self,
                 std::uint32_t* out_handle) {
    if (thread.process == nullptr || !thread.process->com().find(self)) return false;
    const std::uint32_t handle = thread.process->com().user_of(self);
    if (handle == 0u || !readable(thread, handle, kStateBlockHandleBytes)) return false;
    if (read_u32(thread, handle) != kStateBlockHandleMagic) return false;
    if (out_handle != nullptr) *out_handle = handle;
    return true;
}

std::uint32_t capture_snapshot(ThreadCtx& thread, std::uint32_t handle,
                               std::string* why) {
    if (!readable(thread, handle, kStateBlockHandleBytes) ||
        read_u32(thread, handle) != kStateBlockHandleMagic) {
        if (why) *why = "state block handle invalid";
        return kInvalidCall;
    }
    const std::uint32_t device_obj = read_u32(thread, handle + kStateBlockHandleDevice);
    const std::uint32_t serial = read_u32(thread, handle + kStateBlockHandleSerial);
    const std::uint32_t type = read_u32(thread, handle + kStateBlockHandleType);
    if (serial == 0u) {
        if (why) *why = "state block serial is zero";
        return kInvalidCall;
    }
    if (!thread.process->com().is_interface(device_obj, "IDirect3DDevice9")) {
        if (why) *why = "state block device is no longer alive";
        return kInvalidCall;
    }
    const std::uint32_t dev_ea = thread.process->com().user_of(device_obj);
    DeviceState dev{};
    if (dev_ea == 0u || !internal_load(thread, dev_ea, kDevMagic, &dev)) {
        if (why) *why = "device state block invalid";
        return kInvalidCall;
    }
    auto& map = snapshots();
    auto existing = map.find(serial);
    if (existing != map.end()) {
        release_snapshot_refs(thread, existing->second);
        map.erase(existing);
    }
    StateSnapshot snap;
    snap.device_obj = device_obj;
    snap.type = type;
    snap.state = dev;
    // Store texture generations in the parallel array.
    for (std::uint32_t i = 0; i < kMaxTextures; ++i) {
        const std::uint32_t obj = dev.bound_textures[i];
        snap.tex_gens[i] =
            (obj != 0u && thread.process->com().find(obj))
                ? thread.process->com().generation_of(obj)
                : 0u;
    }
    hold_snapshot_refs(thread, snap);
    map[serial] = snap;
    return kSOk;
}

std::uint32_t apply_snapshot(ThreadCtx& thread, std::uint32_t handle,
                             std::string* why) {
    if (!readable(thread, handle, kStateBlockHandleBytes) ||
        read_u32(thread, handle) != kStateBlockHandleMagic) {
        if (why) *why = "state block handle invalid";
        return kInvalidCall;
    }
    const std::uint32_t serial = read_u32(thread, handle + kStateBlockHandleSerial);
    auto& map = snapshots();
    auto it = map.find(serial);
    if (it == map.end()) {
        if (why) *why = "state block has no captured snapshot";
        return kInvalidCall;
    }
    const StateSnapshot& snap = it->second;
    if (!thread.process->com().is_interface(snap.device_obj, "IDirect3DDevice9")) {
        if (why) *why = "state block device is gone";
        return kInvalidCall;
    }
    const std::uint32_t dev_ea = thread.process->com().user_of(snap.device_obj);
    DeviceState cur{};
    if (dev_ea == 0u || !internal_load(thread, dev_ea, kDevMagic, &cur)) {
        if (why) *why = "device state block invalid";
        return kInvalidCall;
    }
    auto& com = thread.process->com();
    // Rebind textures / streams / indices / declaration with fresh device refs.
    for (std::uint32_t i = 0; i < kMaxTextures; ++i) {
        const std::uint32_t new_obj = snap.state.bound_textures[i];
        const std::uint32_t old_obj = cur.bound_textures[i];
        if (new_obj == old_obj &&
            snap.tex_gens[i] == (old_obj != 0u && com.find(old_obj)
                                     ? com.generation_of(old_obj)
                                     : 0u)) {
            continue;
        }
        if (old_obj != 0u) (void)com.release(thread, old_obj);
        if (new_obj != 0u) {
            if (com.find(new_obj) && com.add_ref(thread, new_obj) != 0u) {
                cur.bound_textures[i] = new_obj;
            } else {
                cur.bound_textures[i] = 0u;
            }
        } else {
            cur.bound_textures[i] = 0u;
        }
    }
    for (std::uint32_t i = 0; i < kMaxStreams; ++i) {
        const std::uint32_t new_obj = snap.state.streams[i][0];
        const std::uint32_t old_obj = cur.streams[i][0];
        if (new_obj != old_obj) {
            if (old_obj != 0u) (void)com.release(thread, old_obj);
            if (new_obj != 0u) {
                if (com.find(new_obj) && com.add_ref(thread, new_obj) != 0u) {
                    cur.streams[i][0] = new_obj;
                } else {
                    cur.streams[i][0] = 0u;
                }
            } else {
                cur.streams[i][0] = 0u;
            }
        }
        cur.streams[i][1] = snap.state.streams[i][1];
        cur.streams[i][2] = snap.state.streams[i][2];
        cur.stream_gens[i] = snap.state.stream_gens[i];
    }
    {
        const std::uint32_t new_obj = snap.state.indices;
        const std::uint32_t old_obj = cur.indices;
        if (new_obj != old_obj) {
            if (old_obj != 0u) (void)com.release(thread, old_obj);
            if (new_obj != 0u) {
                if (com.find(new_obj) && com.add_ref(thread, new_obj) != 0u) {
                    cur.indices = new_obj;
                } else {
                    cur.indices = 0u;
                }
            } else {
                cur.indices = 0u;
            }
        }
        cur.indices_gen = snap.state.indices_gen;
    }
    {
        const std::uint32_t new_obj = snap.state.vertex_decl;
        const std::uint32_t old_obj = cur.vertex_decl;
        if (new_obj != old_obj) {
            if (old_obj != 0u) (void)com.release(thread, old_obj);
            if (new_obj != 0u) {
                if (com.find(new_obj) && com.add_ref(thread, new_obj) != 0u) {
                    cur.vertex_decl = new_obj;
                } else {
                    cur.vertex_decl = 0u;
                }
            } else {
                cur.vertex_decl = 0u;
            }
        }
        cur.vertex_decl_gen = snap.state.vertex_decl_gen;
    }
    // Scalar state block fields.
    cur.fvf = snap.state.fvf;
    cur.scene_active = cur.scene_active;  // not part of state blocks
    std::memcpy(cur.viewport, snap.state.viewport, sizeof(cur.viewport));
    std::memcpy(cur.scissor, snap.state.scissor, sizeof(cur.scissor));
    std::memcpy(cur.material, snap.state.material, sizeof(cur.material));
    std::memcpy(cur.lights, snap.state.lights, sizeof(cur.lights));
    std::memcpy(cur.light_enable, snap.state.light_enable, sizeof(cur.light_enable));
    std::memcpy(cur.render_state, snap.state.render_state, sizeof(cur.render_state));
    std::memcpy(cur.transform, snap.state.transform, sizeof(cur.transform));
    std::memcpy(cur.stage_state, snap.state.stage_state, sizeof(cur.stage_state));
    std::memcpy(cur.sampler_state, snap.state.sampler_state, sizeof(cur.sampler_state));
    internal_store(thread, dev_ea, cur);
    return kSOk;
}

void destroy_vertex_decl_state_impl(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    if (!readable(thread, state_ea, kVertexDeclHeaderBytes)) return;
    if (read_u32(thread, state_ea) != kVertexDeclMagic) return;
    write_u32(thread, state_ea, 0u);
    internal_free(thread, state_ea);
}

}  // namespace

// ---------------------------------------------------------------------------
// Public GPU barrier helpers
// ---------------------------------------------------------------------------

bool buildGpuRasterState(const DeviceState& state, int target_w, int target_h,
                         bool blend_override, GpuRasterState* out,
                         std::string* why) {
    GpuRasterState s;
    if (!build_raster_state(state, target_w, target_h, &s, why)) return false;
    s.blend = blend_override;
    *out = s;
    return true;
}

bool buildGpuSampler(const DeviceState& state, GpuSampler* out,
                     std::string* why) {
    return build_sampler(state, out, why);
}

void gpuFlushAndSyncCurrentTarget(ThreadCtx& thread, const DeviceState& state) {
    GpuRaster* gpu = get_gpu(thread);
    if (gpu == nullptr || !gpu->rasterActive() || !gpu->rasterDirty()) return;
    SurfaceState target{};
    if (!current_color_target(thread, state, nullptr, &target, nullptr)) return;
    if (target.pixels == 0u) return;
    auto* base = thread.process->memory().base() + target.pixels;
    if (gpu->rasterTargetBase() == base) {
        std::string err;
        if (!gpu->rasterSyncToGuest(base, target.pitch, static_cast<int>(target.width),
                                    static_cast<int>(target.height), &err)) {
            log_warn("gpuSyncToGuest", err);
        }
    } else {
        std::string err;
        if (!gpu->rasterFlush(&err)) log_warn("gpuFlush", err);
    }
}

void gpuSyncGuestToPreparedTarget(ThreadCtx& thread, const DeviceState& state) {
    GpuRaster* gpu = get_gpu(thread);
    if (gpu == nullptr || !gpu->rasterActive()) return;
    SurfaceState target{};
    if (!current_color_target(thread, state, nullptr, &target, nullptr)) return;
    if (target.pixels == 0u) return;
    auto* base = thread.process->memory().base() + target.pixels;
    if (gpu->rasterTargetBase() == base) {
        std::string err;
        if (!gpu->rasterSyncFromGuest(base, target.pitch, static_cast<int>(target.width),
                                      static_cast<int>(target.height), &err)) {
            log_warn("gpuSyncFromGuest", err);
        }
    }
}

void gpuDiscardForDevice(ThreadCtx& thread, const DeviceState& state) {
    (void)state;
    GpuRaster* gpu = get_gpu(thread);
    if (gpu != nullptr) gpu->rasterDiscardTarget();
}

void destroyVertexDeclarationState(ThreadCtx& thread, std::uint32_t state_ea) {
    destroy_vertex_decl_state_impl(thread, state_ea);
}

void destroyStateBlockHandle(ThreadCtx& thread, std::uint32_t handle_ea) {
    if (thread.process == nullptr || handle_ea == 0u) return;
    if (!readable(thread, handle_ea, kStateBlockHandleBytes)) return;
    if (read_u32(thread, handle_ea) != kStateBlockHandleMagic) return;
    const std::uint32_t serial = read_u32(thread, handle_ea + kStateBlockHandleSerial);
    auto& map = snapshots();
    auto it = map.find(serial);
    if (it != map.end()) {
        release_snapshot_refs(thread, it->second);
        map.erase(it);
    }
    write_u32(thread, handle_ea, 0u);
    internal_free(thread, handle_ea);
}

// ---------------------------------------------------------------------------
// Public Draw implementations
// ---------------------------------------------------------------------------

std::uint32_t drawPrimitiveUP(ThreadCtx& thread, std::uint32_t dev,
                              std::uint32_t prim, std::uint32_t prim_count,
                              std::uint32_t data_ea, std::uint32_t stride,
                              std::string* why) {
    DeviceState state{};
    if (require_device(thread, dev, "DrawPrimitiveUP", &state) == 0u) {
        if (why) *why = "invalid device";
        return kInvalidCall;
    }
    if (state.scene_active == 0u) {
        if (why) *why = "DrawPrimitiveUP outside BeginScene";
        return kInvalidCall;
    }
    FvfLayout layout;
    DeclLayout decl;
    if (!resolve_vertex_layout(thread, state, false, &layout, &decl, why)) {
        return kInvalidCall;
    }
    if (!validate_stride(layout, stride, why)) return kInvalidCall;
    if (prim_count == 0u) return kSOk;
    const std::uint32_t count = index_count_for_prim(prim, prim_count, why);
    if (count == 0u) return kInvalidCall;
    if (data_ea == 0u) {
        if (why) *why = "DrawPrimitiveUP data is null";
        return kInvalidCall;
    }
    // Validate readable range of the user pointer block.
    const std::uint64_t bytes =
        static_cast<std::uint64_t>(count) * stride;
    if (bytes > 0xFFFFFFFFull ||
        !readable(thread, data_ea,
                  static_cast<std::uint32_t>(bytes))) {
        if (why) *why = "DrawPrimitiveUP vertex data out of bounds";
        return kInvalidCall;
    }
    state.draw_calls += 1u;
    GpuRaster* gpu = get_gpu(thread);
    SurfaceState target{};
    std::uint8_t* base = nullptr;
    if (gpu == nullptr || !prepare_target(thread, state, gpu, &target, &target, &base, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterTexture tex{};
    bool have_texture = false;
    if (!bound_stage0_texture(thread, state, &tex, &have_texture, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuTexMode tex_mode = GpuTexMode::ModulateBoth;
    bool tfactor = false;
    if (!texture_mode_for(state, have_texture, &tex_mode, &tfactor, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterState gs;
    if (!build_raster_state(state, static_cast<int>(target.width),
                            static_cast<int>(target.height), &gs, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    gs.tex_mode = tex_mode;

    std::vector<ProcVertex> proc(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!process_vertex(thread, state, layout, data_ea + i * stride,
                            stride, &proc[i], why)) {
            state.skipped_draws += 1u;
            internal_store(thread, thread.process->com().user_of(dev), state);
            return kInvalidCall;
        }
    }
    std::vector<GpuRasterVertex> triangles;
    auto emit_tri = [&](const ProcVertex& a, const ProcVertex& b, const ProcVertex& c) {
        state.triangles += 1u;
        emit_triangle(state, a, b, c, &triangles);
    };
    if (prim == 4u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[i * 3], proc[i * 3 + 1], proc[i * 3 + 2]);
    } else if (prim == 5u) {
        for (std::uint32_t i = 0; i < prim_count; ++i) {
            if (i & 1u) emit_tri(proc[i + 1], proc[i], proc[i + 2]);
            else emit_tri(proc[i], proc[i + 1], proc[i + 2]);
        }
    } else if (prim == 6u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[0], proc[i + 1], proc[i + 2]);
    } else if (prim == 2u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i * 2], proc[i * 2 + 1], &triangles);
    } else if (prim == 3u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i], proc[i + 1], &triangles);
    } else if (prim == 1u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_point(state, proc[i], &triangles);
    }
    state.rasterized += static_cast<std::uint32_t>(triangles.size() / 3u);
    state.draws += 1u;
    if (!finish_gpu_batch(thread, gpu, target, state, gs, tfactor, &triangles,
                          have_texture ? &tex : nullptr, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    internal_store(thread, thread.process->com().user_of(dev), state);
    return kSOk;
}

// Forward declarations of shared indexed/stream helpers (defined below).
namespace {
bool read_index(ThreadCtx& thread, std::uint32_t data_addr, std::uint32_t i,
                std::uint32_t format, std::uint32_t* out);
}

std::uint32_t drawPrimitive(ThreadCtx& thread, std::uint32_t dev,
                            std::uint32_t prim, std::uint32_t start_vertex,
                            std::uint32_t prim_count, std::string* why) {
    DeviceState state{};
    if (require_device(thread, dev, "DrawPrimitive", &state) == 0u) {
        if (why) *why = "invalid device";
        return kInvalidCall;
    }
    if (state.scene_active == 0u) {
        if (why) *why = "DrawPrimitive outside BeginScene";
        return kInvalidCall;
    }
    FvfLayout layout;
    DeclLayout decl;
    if (!resolve_vertex_layout(thread, state, true, &layout, &decl, why)) {
        return kInvalidCall;
    }
    if (prim_count == 0u) return kSOk;
    const std::uint32_t count = index_count_for_prim(prim, prim_count, why);
    if (count == 0u) return kInvalidCall;
    std::uint32_t data_ea = 0u;
    std::uint32_t stride = 0u;
    std::vector<std::uint8_t> decl_buf;
    if (!decl.present) {
        const std::uint32_t vb_obj = state.streams[0][0];
        if (vb_obj == 0u) {
            if (why) *why = "DrawPrimitive has no stream 0 vertex buffer";
            return kInvalidCall;
        }
        BufferState vb{};
        const std::uint32_t vb_ea = thread.process->com().user_of(vb_obj);
        if (!thread.process->com().is_interface(vb_obj, "IDirect3DVertexBuffer9") ||
            vb_ea == 0u || !internal_load(thread, vb_ea, kBufferMagic, &vb)) {
            if (why) *why = "stream 0 vertex buffer is invalid";
            return kInvalidCall;
        }
        const std::uint32_t offset = state.streams[0][1];
        stride = state.streams[0][2];
        if (!validate_stride(layout, stride, why)) return kInvalidCall;
        if (offset > vb.length || start_vertex > (vb.length - offset) / stride) {
            if (why) *why = "start vertex / offset out of bounds";
            return kInvalidCall;
        }
        const std::uint64_t first = static_cast<std::uint64_t>(start_vertex) * stride + offset;
        const std::uint64_t bytes = static_cast<std::uint64_t>(count) * stride;
        if (first + bytes > vb.length) {
            if (why) *why = "DrawPrimitive vertex range out of bounds";
            return kInvalidCall;
        }
        data_ea = vb.data + static_cast<std::uint32_t>(first);
    } else {
        if (!build_decl_vertices(thread, state, "DrawPrimitive", decl,
                                 start_vertex, count, &decl_buf, why)) {
            return kInvalidCall;
        }
    }
    state.draw_calls += 1u;
    GpuRaster* gpu = get_gpu(thread);
    SurfaceState target{};
    std::uint8_t* base = nullptr;
    if (gpu == nullptr || !prepare_target(thread, state, gpu, &target, &target, &base, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterTexture tex{};
    bool have_texture = false;
    if (!bound_stage0_texture(thread, state, &tex, &have_texture, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuTexMode tex_mode = GpuTexMode::ModulateBoth;
    bool tfactor = false;
    if (!texture_mode_for(state, have_texture, &tex_mode, &tfactor, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterState gs;
    if (!build_raster_state(state, static_cast<int>(target.width),
                            static_cast<int>(target.height), &gs, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    gs.tex_mode = tex_mode;
    std::vector<ProcVertex> proc(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const bool ok = decl.present
            ? process_vertex_mem(
                  state, layout,
                  decl_buf.data() +
                      static_cast<std::size_t>(i) * decl.synth_stride,
                  decl.synth_stride, &proc[i], why)
            : process_vertex(thread, state, layout, data_ea + i * stride,
                             stride, &proc[i], why);
        if (!ok) {
            state.skipped_draws += 1u;
            internal_store(thread, thread.process->com().user_of(dev), state);
            return kInvalidCall;
        }
    }
    std::vector<GpuRasterVertex> triangles;
    auto emit_tri = [&](const ProcVertex& a, const ProcVertex& b, const ProcVertex& c) {
        state.triangles += 1u;
        emit_triangle(state, a, b, c, &triangles);
    };
    if (prim == 4u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[i * 3], proc[i * 3 + 1], proc[i * 3 + 2]);
    } else if (prim == 5u) {
        for (std::uint32_t i = 0; i < prim_count; ++i) {
            if (i & 1u) emit_tri(proc[i + 1], proc[i], proc[i + 2]);
            else emit_tri(proc[i], proc[i + 1], proc[i + 2]);
        }
    } else if (prim == 6u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[0], proc[i + 1], proc[i + 2]);
    } else if (prim == 2u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i * 2], proc[i * 2 + 1], &triangles);
    } else if (prim == 3u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i], proc[i + 1], &triangles);
    } else if (prim == 1u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_point(state, proc[i], &triangles);
    }
    state.rasterized += static_cast<std::uint32_t>(triangles.size() / 3u);
    state.draws += 1u;
    if (!finish_gpu_batch(thread, gpu, target, state, gs, tfactor, &triangles,
                          have_texture ? &tex : nullptr, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    internal_store(thread, thread.process->com().user_of(dev), state);
    return kSOk;
}

namespace {
bool read_index(ThreadCtx& thread, std::uint32_t data_addr, std::uint32_t i,
                std::uint32_t format, std::uint32_t* out) {
    if (format == kFmtIndex16) {
        const std::uint32_t ea = data_addr + i * 2u;
        if (!readable(thread, ea, 2u)) return false;
        std::uint16_t v = 0;
        std::memcpy(&v, thread.process->memory().base() + ea, 2u);
        *out = v;
        return true;
    }
    if (format == kFmtIndex32) {
        const std::uint32_t ea = data_addr + i * 4u;
        if (!readable(thread, ea, 4u)) return false;
        *out = read_u32(thread, ea);
        return true;
    }
    return false;
}
}  // namespace

std::uint32_t drawIndexedPrimitive(ThreadCtx& thread, std::uint32_t dev,
                                   std::uint32_t prim, std::int32_t base_vertex,
                                   std::uint32_t min_index,
                                   std::uint32_t num_vertices,
                                   std::uint32_t start_index,
                                   std::uint32_t prim_count,
                                   std::string* why) {
    DeviceState state{};
    if (require_device(thread, dev, "DrawIndexedPrimitive", &state) == 0u) {
        if (why) *why = "invalid device";
        return kInvalidCall;
    }
    if (state.scene_active == 0u) {
        if (why) *why = "DrawIndexedPrimitive outside BeginScene";
        return kInvalidCall;
    }
    FvfLayout layout;
    DeclLayout decl;
    if (!resolve_vertex_layout(thread, state, true, &layout, &decl, why)) {
        return kInvalidCall;
    }
    if (prim_count == 0u) return kSOk;
    const std::uint32_t count = index_count_for_prim(prim, prim_count, why);
    if (count == 0u) return kInvalidCall;
    const std::uint32_t ib_obj = state.indices;
    if (ib_obj == 0u) {
        if (why) *why = "DrawIndexedPrimitive missing IB";
        return kInvalidCall;
    }
    BufferState ib{};
    const std::uint32_t ib_ea = thread.process->com().user_of(ib_obj);
    if (!thread.process->com().is_interface(ib_obj, "IDirect3DIndexBuffer9") ||
        ib_ea == 0u || !internal_load(thread, ib_ea, kBufferMagic, &ib)) {
        if (why) *why = "index buffer invalid";
        return kInvalidCall;
    }
    if (ib.fvf_or_format != kFmtIndex16 && ib.fvf_or_format != kFmtIndex32) {
        if (why) *why = "index buffer format unsupported";
        return kInvalidCall;
    }
    BufferState vb{};
    std::uint32_t offset = 0u;
    std::uint32_t stride = 0u;
    if (!decl.present) {
        const std::uint32_t vb_obj = state.streams[0][0];
        if (vb_obj == 0u) {
            if (why) *why = "DrawIndexedPrimitive missing VB";
            return kInvalidCall;
        }
        const std::uint32_t vb_ea = thread.process->com().user_of(vb_obj);
        if (!thread.process->com().is_interface(vb_obj, "IDirect3DVertexBuffer9") ||
            vb_ea == 0u || !internal_load(thread, vb_ea, kBufferMagic, &vb)) {
            if (why) *why = "vertex buffer invalid";
            return kInvalidCall;
        }
        offset = state.streams[0][1];
        stride = state.streams[0][2];
        if (!validate_stride(layout, stride, why)) return kInvalidCall;
    }
    const std::uint32_t idx_size = ib.fvf_or_format == kFmtIndex16 ? 2u : 4u;
    const std::uint64_t idx_bytes =
        (static_cast<std::uint64_t>(start_index) + count) * idx_size;
    if (idx_bytes > ib.length) {
        if (why) *why = "index range out of bounds";
        return kInvalidCall;
    }
    const std::int64_t min64 = static_cast<std::int64_t>(min_index);
    const std::int64_t num64 = static_cast<std::int64_t>(num_vertices);
    const std::int64_t first = static_cast<std::int64_t>(base_vertex) + min64;
    if (decl.present && (first < 0 || min64 + num64 > 0x7FFFFFFFll)) {
        if (why) *why = "BaseVertexIndex + MinVertexIndex / NumVertices out of range";
        return kInvalidCall;
    }
    std::vector<std::uint32_t> vertex_indices(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t idx = 0;
        if (!read_index(thread, ib.data, start_index + i, ib.fvf_or_format, &idx)) {
            if (why) *why = "index read out of bounds";
            return kInvalidCall;
        }
        const std::int64_t actual = static_cast<std::int64_t>(idx) +
                                   static_cast<std::int64_t>(base_vertex);
        if (actual < 0 || actual > 0x7FFFFFFF) {
            if (why) *why = "index + BaseVertexIndex out of range";
            return kInvalidCall;
        }
        if (static_cast<std::int64_t>(idx) < min64 ||
            static_cast<std::int64_t>(idx) >= min64 + num64) {
            if (why) *why = "index outside MinVertexIndex/NumVertices range";
            return kInvalidCall;
        }
        vertex_indices[i] = decl.present
            ? static_cast<std::uint32_t>(static_cast<std::int64_t>(idx) - min64)
            : static_cast<std::uint32_t>(actual);
    }
    std::vector<std::uint8_t> decl_buf;
    if (!decl.present) {
        const std::uint64_t need = static_cast<std::uint64_t>(offset) +
            (static_cast<std::uint64_t>(*std::max_element(vertex_indices.begin(), vertex_indices.end()) + 1u) * stride);
        if (need > vb.length) {
            if (why) *why = "indexed vertex range out of bounds";
            return kInvalidCall;
        }
    } else {
        if (!build_decl_vertices(thread, state, "DrawIndexedPrimitive", decl,
                                 static_cast<std::uint32_t>(first),
                                 num_vertices, &decl_buf, why)) {
            return kInvalidCall;
        }
    }
    state.draw_calls += 1u;
    GpuRaster* gpu = get_gpu(thread);
    SurfaceState target{};
    std::uint8_t* base = nullptr;
    if (gpu == nullptr || !prepare_target(thread, state, gpu, &target, &target, &base, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterTexture tex{};
    bool have_texture = false;
    if (!bound_stage0_texture(thread, state, &tex, &have_texture, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuTexMode tex_mode = GpuTexMode::ModulateBoth;
    bool tfactor = false;
    if (!texture_mode_for(state, have_texture, &tex_mode, &tfactor, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterState gs;
    if (!build_raster_state(state, static_cast<int>(target.width),
                            static_cast<int>(target.height), &gs, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    gs.tex_mode = tex_mode;
    std::vector<ProcVertex> proc(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const bool ok = decl.present
            ? process_vertex_mem(
                  state, layout,
                  decl_buf.data() +
                      static_cast<std::size_t>(vertex_indices[i]) *
                          decl.synth_stride,
                  decl.synth_stride, &proc[i], why)
            : process_vertex(thread, state, layout,
                             vb.data + offset + vertex_indices[i] * stride,
                             stride, &proc[i], why);
        if (!ok) {
            state.skipped_draws += 1u;
            internal_store(thread, thread.process->com().user_of(dev), state);
            return kInvalidCall;
        }
    }
    std::vector<GpuRasterVertex> triangles;
    auto emit_tri = [&](const ProcVertex& a, const ProcVertex& b, const ProcVertex& c) {
        state.triangles += 1u;
        emit_triangle(state, a, b, c, &triangles);
    };
    if (prim == 4u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[i * 3], proc[i * 3 + 1], proc[i * 3 + 2]);
    } else if (prim == 5u) {
        for (std::uint32_t i = 0; i < prim_count; ++i) {
            if (i & 1u) emit_tri(proc[i + 1], proc[i], proc[i + 2]);
            else emit_tri(proc[i], proc[i + 1], proc[i + 2]);
        }
    } else if (prim == 6u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[0], proc[i + 1], proc[i + 2]);
    } else if (prim == 2u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i * 2], proc[i * 2 + 1], &triangles);
    } else if (prim == 3u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i], proc[i + 1], &triangles);
    } else if (prim == 1u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_point(state, proc[i], &triangles);
    }
    state.rasterized += static_cast<std::uint32_t>(triangles.size() / 3u);
    state.draws += 1u;
    if (!finish_gpu_batch(thread, gpu, target, state, gs, tfactor, &triangles,
                          have_texture ? &tex : nullptr, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    internal_store(thread, thread.process->com().user_of(dev), state);
    return kSOk;
}

std::uint32_t drawIndexedPrimitiveUP(ThreadCtx& thread, std::uint32_t dev,
                                     std::uint32_t prim,
                                     std::uint32_t min_index,
                                     std::uint32_t num_vertices,
                                     std::uint32_t prim_count,
                                     std::uint32_t index_ea,
                                     std::uint32_t index_format,
                                     std::uint32_t data_ea,
                                     std::uint32_t stride,
                                     std::string* why) {
    (void)min_index;
    (void)num_vertices;
    DeviceState state{};
    if (require_device(thread, dev, "DrawIndexedPrimitiveUP", &state) == 0u) {
        if (why) *why = "invalid device";
        return kInvalidCall;
    }
    if (state.scene_active == 0u) {
        if (why) *why = "DrawIndexedPrimitiveUP outside BeginScene";
        return kInvalidCall;
    }
    FvfLayout layout;
    DeclLayout decl;
    if (!resolve_vertex_layout(thread, state, false, &layout, &decl, why)) {
        return kInvalidCall;
    }
    if (!validate_stride(layout, stride, why)) return kInvalidCall;
    if (index_format != kFmtIndex16 && index_format != kFmtIndex32) {
        if (why) *why = "index format must be INDEX16(101) or INDEX32(102)";
        return kInvalidCall;
    }
    if (prim_count == 0u) return kSOk;
    const std::uint32_t count = index_count_for_prim(prim, prim_count, why);
    if (count == 0u) return kInvalidCall;
    if (index_ea == 0u || data_ea == 0u) {
        if (why) *why = "DrawIndexedPrimitiveUP null data";
        return kInvalidCall;
    }
    const std::uint32_t idx_size = index_format == kFmtIndex16 ? 2u : 4u;
    if (!readable(thread, index_ea, count * idx_size)) {
        if (why) *why = "index data out of bounds";
        return kInvalidCall;
    }
    (void)min_index;
    state.draw_calls += 1u;
    GpuRaster* gpu = get_gpu(thread);
    SurfaceState target{};
    std::uint8_t* base = nullptr;
    if (gpu == nullptr || !prepare_target(thread, state, gpu, &target, &target, &base, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterTexture tex{};
    bool have_texture = false;
    if (!bound_stage0_texture(thread, state, &tex, &have_texture, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuTexMode tex_mode = GpuTexMode::ModulateBoth;
    bool tfactor = false;
    if (!texture_mode_for(state, have_texture, &tex_mode, &tfactor, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    GpuRasterState gs;
    if (!build_raster_state(state, static_cast<int>(target.width),
                            static_cast<int>(target.height), &gs, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    gs.tex_mode = tex_mode;
    std::vector<ProcVertex> proc(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t idx = 0;
        if (!read_index(thread, index_ea, i, index_format, &idx)) {
            state.skipped_draws += 1u;
            internal_store(thread, thread.process->com().user_of(dev), state);
            return kInvalidCall;
        }
        if (idx < min_index || idx >= min_index + num_vertices) {
            if (why) *why = "index out of min_index/num_vertices range";
            state.skipped_draws += 1u;
            internal_store(thread, thread.process->com().user_of(dev), state);
            return kInvalidCall;
        }
        const std::uint32_t addr = data_ea + idx * stride;
        if (!process_vertex(thread, state, layout, addr, stride, &proc[i], why)) {
            state.skipped_draws += 1u;
            internal_store(thread, thread.process->com().user_of(dev), state);
            return kInvalidCall;
        }
    }
    std::vector<GpuRasterVertex> triangles;
    auto emit_tri = [&](const ProcVertex& a, const ProcVertex& b, const ProcVertex& c) {
        state.triangles += 1u;
        emit_triangle(state, a, b, c, &triangles);
    };
    if (prim == 4u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[i * 3], proc[i * 3 + 1], proc[i * 3 + 2]);
    } else if (prim == 5u) {
        for (std::uint32_t i = 0; i < prim_count; ++i) {
            if (i & 1u) emit_tri(proc[i + 1], proc[i], proc[i + 2]);
            else emit_tri(proc[i], proc[i + 1], proc[i + 2]);
        }
    } else if (prim == 6u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_tri(proc[0], proc[i + 1], proc[i + 2]);
    } else if (prim == 2u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i * 2], proc[i * 2 + 1], &triangles);
    } else if (prim == 3u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_line(state, proc[i], proc[i + 1], &triangles);
    } else if (prim == 1u) {
        for (std::uint32_t i = 0; i < prim_count; ++i)
            emit_point(state, proc[i], &triangles);
    }
    state.rasterized += static_cast<std::uint32_t>(triangles.size() / 3u);
    state.draws += 1u;
    if (!finish_gpu_batch(thread, gpu, target, state, gs, tfactor, &triangles,
                          have_texture ? &tex : nullptr, why)) {
        state.skipped_draws += 1u;
        internal_store(thread, thread.process->com().user_of(dev), state);
        return kInvalidCall;
    }
    internal_store(thread, thread.process->com().user_of(dev), state);
    return kSOk;
}

// ---------------------------------------------------------------------------
// COM method entry points for the 8 added IDirect3DDevice9 slots
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DDevice9_DrawPrimitive(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t start_vertex, std::uint32_t prim_count) {
    std::string why;
    const std::uint32_t hr = drawPrimitive(thread, self, prim, start_vertex,
                                           prim_count, &why);
    if (hr != kSOk && !why.empty()) log_warn("DrawPrimitive", why);
    return hr;
}

std::uint32_t com_IDirect3DDevice9_DrawIndexedPrimitive(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t base_vertex, std::uint32_t min_index,
    std::uint32_t num_vertices, std::uint32_t start_index,
    std::uint32_t prim_count) {
    std::string why;
    const std::uint32_t hr = drawIndexedPrimitive(
        thread, self, prim, static_cast<std::int32_t>(base_vertex), min_index,
        num_vertices, start_index, prim_count, &why);
    if (hr != kSOk && !why.empty()) log_warn("DrawIndexedPrimitive", why);
    return hr;
}

std::uint32_t com_IDirect3DDevice9_DrawPrimitiveUP(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t prim_count, std::uint32_t data_ea, std::uint32_t stride) {
    std::string why;
    const std::uint32_t hr = drawPrimitiveUP(thread, self, prim, prim_count,
                                             data_ea, stride, &why);
    if (hr != kSOk && !why.empty()) log_warn("DrawPrimitiveUP", why);
    return hr;
}

std::uint32_t com_IDirect3DDevice9_DrawIndexedPrimitiveUP(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t min_index, std::uint32_t num_vertices,
    std::uint32_t prim_count, std::uint32_t index_ea,
    std::uint32_t index_format, std::uint32_t data_ea, std::uint32_t stride) {
    std::string why;
    const std::uint32_t hr = drawIndexedPrimitiveUP(
        thread, self, prim, min_index, num_vertices, prim_count, index_ea,
        index_format, data_ea, stride, &why);
    if (hr != kSOk && !why.empty()) log_warn("DrawIndexedPrimitiveUP", why);
    return hr;
}

std::uint32_t com_IDirect3DDevice9_CreateStateBlock(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t type,
    std::uint32_t out_ea) {
    DeviceState dev{};
    if (require_device(thread, self, "CreateStateBlock", &dev) == 0u) {
        return kInvalidCall;
    }
    if (!readable(thread, out_ea, 4u)) return kInvalidCall;
    write_u32(thread, out_ea, 0u);
    if (type < 1u || type > 3u) return kInvalidCall;
    const std::uint32_t handle = internal_alloc(thread, kStateBlockHandleBytes);
    if (handle == 0u) return kOutOfMemory;
    write_u32(thread, handle + kStateBlockHandleDevice, self);
    write_u32(thread, handle + kStateBlockHandleSerial, next_state_block_serial());
    write_u32(thread, handle + kStateBlockHandleType, type);
    write_u32(thread, handle, kStateBlockHandleMagic);
    const ComVtableSpec* spec =
        ::age::generated::com::find_com_vtable("IDirect3DStateBlock9");
    if (spec == nullptr) {
        write_u32(thread, handle, 0u);
        internal_free(thread, handle);
        return kFail;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, handle, &destroyStateBlockHandle);
    if (obj == 0u) {
        write_u32(thread, handle, 0u);
        internal_free(thread, handle);
        return kOutOfMemory;
    }
    const std::uint32_t hr = capture_snapshot(thread, handle, nullptr);
    if (hr != kSOk) {
        (void)thread.process->com().release(thread, obj);
        return hr;
    }
    if (!write_u32(thread, out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateVertexDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t elements_ea,
    std::uint32_t out_ea) {
    DeviceState dev{};
    if (require_device(thread, self, "CreateVertexDeclaration", &dev) == 0u) {
        return kInvalidCall;
    }
    if (!readable(thread, out_ea, 4u)) return kInvalidCall;
    write_u32(thread, out_ea, 0u);
    if (elements_ea == 0u) return kInvalidCall;
    std::uint32_t bytes = 0u;
    bool found_end = false;
    for (std::uint32_t i = 0; i < 64u; ++i) {
        const std::uint32_t at = elements_ea + i * 8u;
        if (!readable(thread, at, 8u)) return kInvalidCall;
        std::uint16_t stream = 0;
        std::memcpy(&stream, thread.process->memory().base() + at, 2u);
        if (stream == 0xFFu) {
            bytes = (i + 1u) * 8u;
            found_end = true;
            break;
        }
        if (stream > 15u) return kInvalidCall;
    }
    if (!found_end || bytes > 512u) return kInvalidCall;
    const std::uint32_t state_ea =
        internal_alloc(thread, kVertexDeclHeaderBytes + bytes);
    if (state_ea == 0u) return kOutOfMemory;
    write_u32(thread, state_ea, kVertexDeclMagic);
    write_u32(thread, state_ea + kVertexDeclDevice, self);
    write_u32(thread, state_ea + kVertexDeclBytes, bytes);
    std::memcpy(thread.process->memory().base() + state_ea + kVertexDeclData,
                thread.process->memory().base() + elements_ea, bytes);
    const ComVtableSpec* spec =
        ::age::generated::com::find_com_vtable(
            "IDirect3DVertexDeclaration9");
    if (spec == nullptr) {
        destroy_vertex_decl_state_impl(thread, state_ea);
        return kFail;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroyVertexDeclarationState);
    if (obj == 0u) {
        destroy_vertex_decl_state_impl(thread, state_ea);
        return kOutOfMemory;
    }
    if (!write_u32(thread, out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetVertexDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t decl) {
    DeviceState state{};
    const std::uint32_t state_ea =
        require_device(thread, self, "SetVertexDeclaration", &state);
    if (state_ea == 0u) return kInvalidCall;
    auto& com = thread.process->com();
    if (decl != 0u) {
        if (!com.is_interface(decl, "IDirect3DVertexDeclaration9")) {
            return kInvalidCall;
        }
        const std::uint32_t decl_state = com.user_of(decl);
        if (decl_state == 0u ||
            !readable(thread, decl_state, kVertexDeclHeaderBytes) ||
            read_u32(thread, decl_state) != kVertexDeclMagic) {
            return kInvalidCall;
        }
        if (read_u32(thread, decl_state + kVertexDeclDevice) != self) {
            return kInvalidCall;
        }
        if (com.add_ref(thread, decl) == 0u) return kInvalidCall;
    }
    const std::uint32_t old = state.vertex_decl;
    state.vertex_decl = decl;
    state.vertex_decl_gen =
        decl != 0u ? com.generation_of(decl) : 0u;
    if (decl != 0u) {
        state.fvf = 0u;
    }
    internal_store(thread, state_ea, state);
    if (old != 0u && old != decl) (void)com.release(thread, old);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetVertexDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    DeviceState state{};
    if (require_device(thread, self, "GetVertexDeclaration", &state) == 0u) {
        return kInvalidCall;
    }
    if (!readable(thread, out_ea, 4u)) return kInvalidCall;
    if (state.vertex_decl == 0u) {
        write_u32(thread, out_ea, 0u);
        return kSOk;
    }
    auto& com = thread.process->com();
    if (!com.find(state.vertex_decl) ||
        com.add_ref(thread, state.vertex_decl) == 0u) {
        return kInvalidCall;
    }
    if (!write_u32(thread, out_ea, state.vertex_decl)) {
        (void)com.release(thread, state.vertex_decl);
        return kInvalidCall;
    }
    return kSOk;
}

// ---------------------------------------------------------------------------
// IDirect3DStateBlock9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DStateBlock9_QueryInterface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t riid,
    std::uint32_t ppv) {
    if (thread.process == nullptr || !thread.process->com().find(self)) {
        return kInvalidCall;
    }
    if (!readable(thread, ppv, 4u) || riid == 0u) return kInvalidCall;
    write_u32(thread, ppv, 0u);
    if (!readable(thread, riid, 16u)) return kInvalidCall;
    std::uint8_t iid[16];
    std::memcpy(iid, thread.process->memory().base() + riid, 16u);
    if (std::memcmp(iid, kIidUnknown, 16u) != 0) return kNoInterface;
    if (thread.process->com().add_ref(thread, self) == 0u) return kInvalidCall;
    if (!write_u32(thread, ppv, self)) {
        (void)thread.process->com().release(thread, self);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DStateBlock9_GetDevice(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    std::uint32_t handle = 0u;
    if (!load_handle(thread, self, &handle) || !readable(thread, out_ea, 4u)) {
        return kInvalidCall;
    }
    write_u32(thread, out_ea, read_u32(thread, handle + kStateBlockHandleDevice));
    return kSOk;
}

std::uint32_t com_IDirect3DStateBlock9_Capture(ThreadCtx& thread,
                                               std::uint32_t self) {
    std::uint32_t handle = 0u;
    if (!load_handle(thread, self, &handle)) return kInvalidCall;
    std::string why;
    const std::uint32_t hr = capture_snapshot(thread, handle, &why);
    if (hr != kSOk) log_warn("StateBlock::Capture", why);
    return hr;
}

std::uint32_t com_IDirect3DStateBlock9_Apply(ThreadCtx& thread,
                                             std::uint32_t self) {
    std::uint32_t handle = 0u;
    if (!load_handle(thread, self, &handle)) return kInvalidCall;
    std::string why;
    const std::uint32_t hr = apply_snapshot(thread, handle, &why);
    if (hr != kSOk) log_warn("StateBlock::Apply", why);
    return hr;
}

// ---------------------------------------------------------------------------
// IDirect3DVertexDeclaration9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DVertexDeclaration9_QueryInterface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t riid,
    std::uint32_t ppv) {
    if (thread.process == nullptr || !thread.process->com().find(self)) {
        return kInvalidCall;
    }
    if (!readable(thread, ppv, 4u) || riid == 0u) return kInvalidCall;
    write_u32(thread, ppv, 0u);
    if (!readable(thread, riid, 16u)) return kInvalidCall;
    std::uint8_t iid[16];
    std::memcpy(iid, thread.process->memory().base() + riid, 16u);
    if (std::memcmp(iid, kIidUnknown, 16u) != 0) return kNoInterface;
    if (thread.process->com().add_ref(thread, self) == 0u) return kInvalidCall;
    if (!write_u32(thread, ppv, self)) {
        (void)thread.process->com().release(thread, self);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DVertexDeclaration9_GetDevice(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    if (thread.process == nullptr || !thread.process->com().find(self) ||
        !readable(thread, out_ea, 4u)) {
        return kInvalidCall;
    }
    const std::uint32_t state = thread.process->com().user_of(self);
    if (state == 0u || !readable(thread, state, kVertexDeclHeaderBytes) ||
        read_u32(thread, state) != kVertexDeclMagic) {
        return kInvalidCall;
    }
    const std::uint32_t device = read_u32(thread, state + kVertexDeclDevice);
    if (device == 0u || thread.process->com().add_ref(thread, device) == 0u) {
        return kInvalidCall;
    }
    if (!write_u32(thread, out_ea, device)) {
        (void)thread.process->com().release(thread, device);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DVertexDeclaration9_GetDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    if (thread.process == nullptr || !thread.process->com().find(self) ||
        !readable(thread, out_ea, 4u)) {
        return kInvalidCall;
    }
    const std::uint32_t state = thread.process->com().user_of(self);
    if (state == 0u || !readable(thread, state, kVertexDeclHeaderBytes) ||
        read_u32(thread, state) != kVertexDeclMagic) {
        return kInvalidCall;
    }
    const std::uint32_t bytes = read_u32(thread, state + kVertexDeclBytes);
    if (bytes == 0u || !readable(thread, state + kVertexDeclData, bytes) ||
        !readable(thread, out_ea, bytes)) {
        return kInvalidCall;
    }
    std::memcpy(thread.process->memory().base() + out_ea,
                thread.process->memory().base() + state + kVertexDeclData, bytes);
    return kSOk;
}

}  // namespace age::runtime::win32::d3d9
