// age-engine Win32 semantic layer: D3DX9 Batch 2a exports.
//
// Implements the first four low-risk d3dx9_43.dll slots:
//   D3DXCreateTexture          (device-validated texture state + pixels)
//   D3DXCreateSprite           (headless ID3DXSprite object)
//   D3DXLoadSurfaceFromSurface (guest-memory rectangle copy / nearest scaling)
//   D3DXFrameFind              (guest-memory D3DXFRAME tree preorder lookup)
//
// Everything is headless: no GPU/raster backend exists on this line.  The
// texture/sprite/surface factories and COM vtables are the Batch 1b ones in
// d3d9_com.cpp; this TU only adds the D3DX-facing contracts.  Invalid pointers
// / malformed frame trees abort loudly (fail-closed); contract errors that a
// real D3DX build reports through an HRESULT return D3DERR_INVALIDCALL /
// E_INVALIDARG without aborting.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <png.h>

#include "runtime/com.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/win32/d3d9_com.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::d3dx9_43 {
namespace {

constexpr std::uint32_t kSOk = 0u;
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kFail = 0x80004005u;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kD3dxDefault = 0xFFFFFFFFu;
constexpr std::uint32_t kD3dxErrInvalidData = 0x88760B59u;
constexpr std::uint32_t kFmtA8R8G8B8 = 21u;

// Image decoder limits: level 0 only, 32-bit A8R8G8B8 output, and the same
// 4096-pixel dimension bound as create_texture_object in d3d9_com.cpp.
constexpr std::uint32_t kMaxImageDimension = 4096u;
constexpr std::uint32_t kMaxImageBytes = 64u * 1024u * 1024u;

// D3DXFRAME guest layout (SDK d3dx9anim.h / lift runtime/d3dx9_mesh.h):
//   +0x00 Name (LPCSTR), +0x04 TransformationMatrix (64 B),
//   +0x44 pMeshContainer, +0x48 pFrameSibling, +0x4C pFrameFirstChild.
constexpr std::uint32_t kFrameBytes = 0x50u;
constexpr std::uint32_t kFrameNameOff = 0x00u;
constexpr std::uint32_t kFrameSiblingOff = 0x48u;
constexpr std::uint32_t kFrameFirstChildOff = 0x4Cu;
constexpr std::uint32_t kFrameFindMaxNameBytes = 256u;
constexpr std::uint32_t kFrameFindMaxDepth = 64u;
constexpr std::uint32_t kFrameFindMaxNodes = 100000u;

[[noreturn]] void d3dx_abort(const char* method, const char* what,
                             std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: d3dx9_43!%s: %s (0x%08X)\n",
                 method, what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

bool clear_out_u32(ThreadCtx& thread, std::uint32_t out_ea) {
    if (thread.process == nullptr || out_ea == 0u) return false;
    return thread.process->memory().wr32(out_ea, 0u);
}

bool is_device_object(ThreadCtx& thread, std::uint32_t obj) {
    return thread.process != nullptr &&
           thread.process->com().is_interface(obj, "IDirect3DDevice9");
}

bool guest_readable(ThreadCtx& thread, std::uint32_t ea,
                    std::uint32_t bytes) {
    if (thread.process == nullptr || ea == 0u) return false;
    if (static_cast<std::uint64_t>(ea) + bytes > (std::uint64_t{1} << 32)) {
        return false;
    }
    const auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < bytes; ++i) {
        if (!memory.rd8(ea + i).has_value()) return false;
    }
    return true;
}

bool read_guest_u32(ThreadCtx& thread, std::uint32_t ea,
                    std::uint32_t* out) {
    if (thread.process == nullptr) return false;
    const auto value = thread.process->memory().rd32(ea);
    if (!value.has_value()) return false;
    *out = *value;
    return true;
}

// Reads a NUL-terminated ANSI string of at most max_bytes bytes (including
// the terminator into the buffer).  Returns false on NULL/unreadable/overlong.
bool read_guest_cstr(ThreadCtx& thread, std::uint32_t ea,
                     std::uint32_t max_bytes, std::vector<char>* out) {
    if (thread.process == nullptr || ea == 0u || out == nullptr) return false;
    const auto& memory = thread.process->memory();
    out->clear();
    for (std::uint32_t i = 0; i < max_bytes; ++i) {
        const std::uint64_t at = static_cast<std::uint64_t>(ea) + i;
        if (at > 0xFFFFFFFFull) return false;
        const auto byte = memory.rd8(static_cast<std::uint32_t>(at));
        if (!byte.has_value()) return false;
        out->push_back(static_cast<char>(*byte));
        if (*byte == 0u) return true;
    }
    return false;
}

// Preorder walk: current node, then its FirstChild subtree, then the next
// Sibling.  Siblings are iterated (not recursed) so a sibling ring is bounded
// by the node counter rather than the host stack; child depth is bounded.
void frame_find_walk(ThreadCtx& thread, std::uint32_t frame,
                     std::uint32_t depth, std::uint32_t* visited,
                     const std::vector<char>& target, std::uint32_t* out) {
    for (std::uint32_t node = frame; node != 0u;) {
        if (depth > kFrameFindMaxDepth) {
            d3dx_abort("D3DXFrameFind",
                       "frame tree exceeds depth limit 64", node);
        }
        if (*visited >= kFrameFindMaxNodes) {
            d3dx_abort("D3DXFrameFind",
                       "frame tree exceeded visited-node limit 100000", node);
        }
        ++*visited;
        if (!guest_readable(thread, node, kFrameBytes)) {
            d3dx_abort("D3DXFrameFind",
                       "frame node is not readable for 0x50 bytes", node);
        }
        std::uint32_t name_ea = 0u, child = 0u, sibling = 0u;
        if (!read_guest_u32(thread, node + kFrameNameOff, &name_ea)) {
            d3dx_abort("D3DXFrameFind", "frame Name field is unreadable", node);
        }
        std::vector<char> node_name;
        if (!read_guest_cstr(thread, name_ea, kFrameFindMaxNameBytes,
                             &node_name)) {
            d3dx_abort("D3DXFrameFind",
                       "frame Name is NULL/unreadable or longer than 256 bytes",
                       name_ea);
        }
        if (std::strcmp(node_name.data(), target.data()) == 0) {
            *out = node;
            return;
        }
        if (!read_guest_u32(thread, node + kFrameFirstChildOff, &child) ||
            !read_guest_u32(thread, node + kFrameSiblingOff, &sibling)) {
            d3dx_abort("D3DXFrameFind",
                       "frame child/sibling links are unreadable", node);
        }
        if (child != 0u) {
            frame_find_walk(thread, child, depth + 1u, visited, target, out);
            if (*out != 0u) return;
        }
        node = sibling;
    }
}

}  // namespace

std::uint32_t D3DXCreateTexture(ThreadCtx& thread, std::uint32_t pDevice,
                                std::uint32_t Width, std::uint32_t Height,
                                std::uint32_t MipLevels, std::uint32_t Usage,
                                std::uint32_t Format, std::uint32_t Pool,
                                std::uint32_t ppTexture) {
    if (thread.process == nullptr) return kFail;
    if (!clear_out_u32(thread, ppTexture)) return kInvalidCall;
    if (pDevice == 0u) return kInvalidArg;
    if (!is_device_object(thread, pDevice)) return kInvalidCall;
    // D3DXCreateTexture dimension normalization (Microsoft docs):
    //   both D3DX_DEFAULT -> 256x256; one D3DX_DEFAULT -> the other side;
    //   Width/Height == 0 -> 1.
    if (Width == kD3dxDefault && Height == kD3dxDefault) {
        Width = 256u;
        Height = 256u;
    } else if (Width == kD3dxDefault) {
        Width = Height;
    } else if (Height == kD3dxDefault) {
        Height = Width;
    }
    if (Width == 0u) Width = 1u;
    if (Height == 0u) Height = 1u;
    // This line only supports a single level (level 0); MipLevels==0 means a
    // full mip chain and D3DX_DEFAULT means the same, so both are rejected
    // explicitly instead of silently being mapped to 1.
    if (MipLevels == 0u || MipLevels == kD3dxDefault) return kInvalidCall;
    if (Format == kD3dxDefault) Format = kFmtA8R8G8B8;
    std::uint32_t obj = 0u;
    const std::uint32_t hr = ::age::runtime::win32::d3d9::create_texture_object(
        thread, pDevice, Width, Height, MipLevels, Usage, Format, Pool, &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(ppTexture, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t D3DXCreateSprite(ThreadCtx& thread, std::uint32_t pDevice,
                               std::uint32_t ppSprite) {
    if (thread.process == nullptr) return kFail;
    if (!clear_out_u32(thread, ppSprite)) return kInvalidCall;
    if (pDevice == 0u) return kInvalidArg;
    if (!is_device_object(thread, pDevice)) return kInvalidCall;
    const std::uint32_t obj =
        ::age::runtime::win32::d3d9::create_sprite_object(thread, pDevice);
    if (obj == 0u) return kFail;
    if (!thread.process->memory().wr32(ppSprite, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t D3DXLoadSurfaceFromSurface(
    ThreadCtx& thread, std::uint32_t pDestSurface,
    std::uint32_t pDestPalette, std::uint32_t pDestRect,
    std::uint32_t pSrcSurface, std::uint32_t pSrcPalette,
    std::uint32_t pSrcRect, std::uint32_t Filter, std::uint32_t ColorKey) {
    // There are no 8-bit palette formats on this line: palette arguments do
    // not affect the copy, but are noted rather than silently dropped.
    if (pDestPalette != 0u || pSrcPalette != 0u) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3dx9_43!D3DXLoadSurfaceFromSurface: "
                     "palette arguments ignored (dest=0x%08X src=0x%08X; "
                     "no 8-bit palette formats)\n",
                     static_cast<unsigned>(pDestPalette),
                     static_cast<unsigned>(pSrcPalette));
        std::fflush(stderr);
    }
    return ::age::runtime::win32::d3d9::load_surface_from_surface(
        thread, pDestSurface, pDestRect, pSrcSurface, pSrcRect, Filter,
        ColorKey);
}

std::uint32_t D3DXFrameFind(ThreadCtx& thread, std::uint32_t pFrameRoot,
                            std::uint32_t pName) {
    if (thread.process == nullptr) return 0u;
    if (pFrameRoot == 0u) {
        d3dx_abort("D3DXFrameFind", "pFrameRoot is NULL", 0u);
    }
    if (!guest_readable(thread, pFrameRoot, kFrameBytes)) {
        d3dx_abort("D3DXFrameFind",
                   "pFrameRoot is not readable for 0x50 bytes", pFrameRoot);
    }
    std::vector<char> name;
    if (!read_guest_cstr(thread, pName, kFrameFindMaxNameBytes, &name)) {
        d3dx_abort("D3DXFrameFind",
                   "pName is NULL/unreadable or longer than 256 bytes", pName);
    }
    if (name.size() <= 1u) {
        d3dx_abort("D3DXFrameFind", "pName is the empty string", pName);
    }
    std::uint32_t visited = 0u;
    std::uint32_t found = 0u;
    frame_find_walk(thread, pFrameRoot, 0u, &visited, name, &found);
    return found;
}

namespace {

bool image_fail(std::string* why, const char* text) {
    if (why != nullptr) *why = text;
    return false;
}

bool read_u16_le(const std::vector<std::uint8_t>& data, std::size_t offset,
                 std::uint16_t* out) {
    if (offset > data.size() || data.size() - offset < 2u) return false;
    *out = static_cast<std::uint16_t>(
        static_cast<unsigned>(data[offset]) |
        (static_cast<unsigned>(data[offset + 1u]) << 8));
    return true;
}

bool read_u32_le(const std::vector<std::uint8_t>& data, std::size_t offset,
                 std::uint32_t* out) {
    if (offset > data.size() || data.size() - offset < 4u) return false;
    *out = static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1u]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2u]) << 16) |
           (static_cast<std::uint32_t>(data[offset + 3u]) << 24);
    return true;
}

bool read_i32_le(const std::vector<std::uint8_t>& data, std::size_t offset,
                 std::int32_t* out) {
    std::uint32_t raw = 0;
    if (!read_u32_le(data, offset, &raw)) return false;
    *out = static_cast<std::int32_t>(raw);
    return true;
}

struct DecodedImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> bgra;  // A8R8G8B8 little-endian bytes: B,G,R,A
};

bool decode_bmp(const std::vector<std::uint8_t>& data, DecodedImage* out,
                std::string* why) {
    if (data.size() < 54u) {
        return image_fail(why, "BMP: shorter than the 14+40 byte header");
    }
    if (data[0] != 'B' || data[1] != 'M') {
        return image_fail(why, "BMP: bad signature");
    }
    std::uint32_t pixel_offset = 0, dib_size = 0;
    std::int32_t width = 0, height = 0;
    std::uint16_t planes = 0, bpp = 0;
    std::uint32_t compression = 0;
    if (!read_u32_le(data, 10u, &pixel_offset) ||
        !read_u32_le(data, 14u, &dib_size) || dib_size < 40u ||
        !read_i32_le(data, 18u, &width) ||
        !read_i32_le(data, 22u, &height) ||
        !read_u16_le(data, 26u, &planes) ||
        !read_u16_le(data, 28u, &bpp) ||
        !read_u32_le(data, 30u, &compression)) {
        return image_fail(why, "BMP: truncated DIB header");
    }
    if (width <= 0 || height == 0) {
        return image_fail(why, "BMP: non-positive width or zero height");
    }
    if (planes != 1u) return image_fail(why, "BMP: planes != 1");
    if (bpp != 24u && bpp != 32u) {
        return image_fail(why, "BMP: only 24-bit and 32-bit are supported");
    }
    if (compression != 0u) {
        return image_fail(why, "BMP: only BI_RGB (uncompressed) is supported");
    }
    const bool top_down = height < 0;
    const std::uint32_t abs_height = static_cast<std::uint32_t>(
        top_down ? -static_cast<std::int64_t>(height) : height);
    if (static_cast<std::uint32_t>(width) > kMaxImageDimension ||
        abs_height > kMaxImageDimension) {
        return image_fail(why, "BMP: dimensions exceed the 4096-pixel limit");
    }
    const std::uint64_t row_bytes =
        ((static_cast<std::uint64_t>(width) * bpp + 31u) / 32u) * 4u;
    if (row_bytes == 0u ||
        row_bytes > static_cast<std::uint64_t>(kMaxImageBytes) ||
        static_cast<std::uint64_t>(pixel_offset) +
                row_bytes * abs_height >
            data.size()) {
        return image_fail(why, "BMP: pixel data range is out of bounds");
    }
    out->width = static_cast<std::uint32_t>(width);
    out->height = abs_height;
    out->bgra.assign(static_cast<std::size_t>(out->width) * abs_height * 4u, 0u);
    for (std::uint32_t y = 0; y < abs_height; ++y) {
        const std::uint32_t src_row =
            top_down ? y : (abs_height - 1u - y);
        const std::uint8_t* src =
            data.data() + pixel_offset +
            static_cast<std::size_t>(src_row) * static_cast<std::size_t>(row_bytes);
        for (std::uint32_t x = 0; x < out->width; ++x) {
            std::uint8_t* dst =
                out->bgra.data() +
                (static_cast<std::size_t>(y) * out->width + x) * 4u;
            if (bpp == 24u) {
                dst[0] = src[x * 3u + 0u];  // B
                dst[1] = src[x * 3u + 1u];  // G
                dst[2] = src[x * 3u + 2u];  // R
                dst[3] = 0xFFu;             // implicit opaque alpha
            } else {
                dst[0] = src[x * 4u + 0u];
                dst[1] = src[x * 4u + 1u];
                dst[2] = src[x * 4u + 2u];
                dst[3] = src[x * 4u + 3u];
            }
        }
    }
    return true;
}

std::uint32_t color565_to_argb(std::uint16_t c) {
    const std::uint32_t r5 = (c >> 11) & 0x1Fu;
    const std::uint32_t g6 = (c >> 5) & 0x3Fu;
    const std::uint32_t b5 = c & 0x1Fu;
    const std::uint32_t r8 = (r5 << 3) | (r5 >> 2);
    const std::uint32_t g8 = (g6 << 2) | (g6 >> 4);
    const std::uint32_t b8 = (b5 << 3) | (b5 >> 2);
    return 0xFF000000u | (r8 << 16) | (g8 << 8) | b8;
}

std::uint32_t blend_argb(std::uint32_t a, std::uint32_t b, std::uint32_t wa,
                         std::uint32_t wb, std::uint32_t denom) {
    const std::uint32_t ar = (a >> 16) & 0xFFu;
    const std::uint32_t ag = (a >> 8) & 0xFFu;
    const std::uint32_t ab = a & 0xFFu;
    const std::uint32_t br = (b >> 16) & 0xFFu;
    const std::uint32_t bg = (b >> 8) & 0xFFu;
    const std::uint32_t bb = b & 0xFFu;
    const std::uint32_t r = (ar * wa + br * wb) / denom;
    const std::uint32_t g = (ag * wa + bg * wb) / denom;
    const std::uint32_t bl = (ab * wa + bb * wb) / denom;
    return 0xFF000000u | (r << 16) | (g << 8) | bl;
}

void dxt_color_palette(const std::uint8_t* block, bool force_four_color,
                       std::uint32_t palette[4]) {
    const std::uint16_t c0 = static_cast<std::uint16_t>(
        static_cast<unsigned>(block[0]) |
        (static_cast<unsigned>(block[1]) << 8));
    const std::uint16_t c1 = static_cast<std::uint16_t>(
        static_cast<unsigned>(block[2]) |
        (static_cast<unsigned>(block[3]) << 8));
    palette[0] = color565_to_argb(c0);
    palette[1] = color565_to_argb(c1);
    if (force_four_color || c0 > c1) {
        palette[2] = blend_argb(palette[0], palette[1], 2u, 1u, 3u);
        palette[3] = blend_argb(palette[0], palette[1], 1u, 2u, 3u);
    } else {
        palette[2] = blend_argb(palette[0], palette[1], 1u, 1u, 2u);
        palette[3] = 0x00000000u;  // transparent black in 3-colour mode
    }
}

void dxt_write_pixel(DecodedImage* out, std::uint32_t bx, std::uint32_t by,
                     std::uint32_t px, std::uint32_t py, std::uint32_t argb) {
    const std::uint32_t x = bx * 4u + px;
    const std::uint32_t y = by * 4u + py;
    if (x >= out->width || y >= out->height) return;
    std::uint8_t* dst =
        out->bgra.data() + (static_cast<std::size_t>(y) * out->width + x) * 4u;
    dst[0] = static_cast<std::uint8_t>(argb & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((argb >> 8) & 0xFFu);
    dst[2] = static_cast<std::uint8_t>((argb >> 16) & 0xFFu);
    dst[3] = static_cast<std::uint8_t>((argb >> 24) & 0xFFu);
}

bool decode_dxt(const std::vector<std::uint8_t>& data, std::uint32_t width,
                std::uint32_t height, std::uint32_t fourcc, DecodedImage* out,
                std::string* why) {
    const bool is_dxt1 = fourcc == 0x31545844u;  // 'DXT1' little-endian
    const bool is_dxt3 = fourcc == 0x33545844u;
    const bool is_dxt5 = fourcc == 0x35545844u;
    if (!is_dxt1 && !is_dxt3 && !is_dxt5) {
        return image_fail(why, "DDS: unsupported FourCC block compression");
    }
    const std::uint32_t block_bytes = is_dxt1 ? 8u : 16u;
    const std::uint64_t blocks_x = (static_cast<std::uint64_t>(width) + 3u) / 4u;
    const std::uint64_t blocks_y =
        (static_cast<std::uint64_t>(height) + 3u) / 4u;
    const std::uint64_t total =
        blocks_x * blocks_y * static_cast<std::uint64_t>(block_bytes);
    if (total == 0u || total > static_cast<std::uint64_t>(kMaxImageBytes) ||
        data.size() - 128u < total) {
        return image_fail(why, "DDS: compressed data is truncated");
    }
    out->width = width;
    out->height = height;
    out->bgra.assign(static_cast<std::size_t>(width) * height * 4u, 0u);
    const std::uint8_t* base = data.data() + 128u;
    const std::uint32_t bx_count = static_cast<std::uint32_t>(blocks_x);
    const std::uint32_t by_count = static_cast<std::uint32_t>(blocks_y);
    for (std::uint32_t by = 0; by < by_count; ++by) {
        for (std::uint32_t bx = 0; bx < bx_count; ++bx) {
            const std::uint8_t* block =
                base + (static_cast<std::size_t>(by) * bx_count + bx) *
                           block_bytes;
            const std::uint8_t* color_block = block;
            std::uint8_t alpha[16];
            for (std::uint32_t i = 0; i < 16u; ++i) alpha[i] = 0xFFu;
            if (is_dxt3) {
                color_block = block + 8u;
                for (std::uint32_t i = 0; i < 16u; ++i) {
                    const std::uint8_t nibble = static_cast<std::uint8_t>(
                        (block[i / 2u] >> ((i % 2u) * 4u)) & 0x0Fu);
                    alpha[i] = static_cast<std::uint8_t>(nibble * 17u);
                }
            } else if (is_dxt5) {
                color_block = block + 8u;
                const std::uint8_t a0 = block[0], a1 = block[1];
                std::uint8_t ap[8];
                ap[0] = a0;
                ap[1] = a1;
                if (a0 > a1) {
                    for (std::uint32_t i = 1; i <= 6u; ++i) {
                        ap[i + 1u] = static_cast<std::uint8_t>(
                            ((7u - i) * a0 + i * a1) / 7u);
                    }
                } else {
                    for (std::uint32_t i = 1; i <= 4u; ++i) {
                        ap[i + 1u] = static_cast<std::uint8_t>(
                            ((5u - i) * a0 + i * a1) / 5u);
                    }
                    ap[6] = 0u;
                    ap[7] = 255u;
                }
                std::uint64_t index_bits = 0;
                for (std::uint32_t i = 0; i < 6u; ++i) {
                    index_bits |= static_cast<std::uint64_t>(block[2u + i])
                                  << (8u * i);
                }
                for (std::uint32_t i = 0; i < 16u; ++i) {
                    const std::uint32_t idx = static_cast<std::uint32_t>(
                        (index_bits >> (i * 3u)) & 0x7u);
                    alpha[i] = ap[idx];
                }
            }
            std::uint32_t palette[4] = {};
            dxt_color_palette(color_block, !is_dxt1, palette);
            for (std::uint32_t i = 0; i < 16u; ++i) {
                const std::uint32_t idx =
                    (color_block[4u + i / 4u] >> ((i % 4u) * 2u)) & 3u;
                std::uint32_t argb = palette[idx];
                if (!is_dxt1) {
                    // DXT3/DXT5 carry alpha separately; DXT1's 3-colour
                    // palette index 3 is already transparent black (A=0).
                    argb = (argb & 0x00FFFFFFu) |
                           (static_cast<std::uint32_t>(alpha[i]) << 24);
                }
                dxt_write_pixel(out, bx, by, i % 4u, i / 4u, argb);
            }
        }
    }
    return true;
}

bool decode_dds(const std::vector<std::uint8_t>& data, DecodedImage* out,
                std::string* why) {
    if (data.size() < 128u) {
        return image_fail(why, "DDS: shorter than the 128-byte header");
    }
    if (std::memcmp(data.data(), "DDS ", 4u) != 0) {
        return image_fail(why, "DDS: bad magic");
    }
    std::uint32_t header_size = 0, height = 0, width = 0;
    std::uint32_t pitch_or_linear = 0, pf_flags = 0, pf_fourcc = 0;
    std::uint32_t pf_bits = 0, rmask = 0, gmask = 0, bmask = 0, amask = 0;
    if (!read_u32_le(data, 4u, &header_size) || header_size != 124u ||
        !read_u32_le(data, 12u, &height) ||
        !read_u32_le(data, 16u, &width) ||
        !read_u32_le(data, 20u, &pitch_or_linear) ||
        !read_u32_le(data, 80u, &pf_flags) ||
        !read_u32_le(data, 84u, &pf_fourcc) ||
        !read_u32_le(data, 88u, &pf_bits) ||
        !read_u32_le(data, 92u, &rmask) ||
        !read_u32_le(data, 96u, &gmask) ||
        !read_u32_le(data, 100u, &bmask) ||
        !read_u32_le(data, 104u, &amask)) {
        return image_fail(why, "DDS: truncated header");
    }
    if (width == 0u || height == 0u || width > kMaxImageDimension ||
        height > kMaxImageDimension) {
        return image_fail(why, "DDS: dimensions are zero or exceed 4096");
    }
    constexpr std::uint32_t kDdpfFourcc = 0x4u;
    constexpr std::uint32_t kDdpfRgb = 0x40u;
    if ((pf_flags & kDdpfFourcc) != 0u) {
        return decode_dxt(data, width, height, pf_fourcc, out, why);
    }
    if ((pf_flags & kDdpfRgb) == 0u || pf_bits != 32u) {
        return image_fail(why,
                          "DDS: only uncompressed 32-bit RGB and DXT1/3/5 are supported");
    }
    if (rmask != 0x00FF0000u || gmask != 0x0000FF00u ||
        bmask != 0x000000FFu ||
        (amask != 0xFF000000u && amask != 0u)) {
        return image_fail(why,
                          "DDS: unsupported 32-bit channel masks (need A8R8G8B8/X8R8G8B8)");
    }
    const std::uint64_t min_pitch =
        static_cast<std::uint64_t>(width) * 4u;
    std::uint64_t pitch = min_pitch;
    if (pitch_or_linear >= min_pitch && pitch_or_linear <= kMaxImageBytes) {
        pitch = pitch_or_linear;
    }
    if (pitch > static_cast<std::uint64_t>(kMaxImageBytes) ||
        static_cast<std::uint64_t>(128u) + pitch * height > data.size()) {
        return image_fail(why, "DDS: uncompressed pixel data is truncated");
    }
    out->width = width;
    out->height = height;
    out->bgra.assign(static_cast<std::size_t>(width) * height * 4u, 0u);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t* src =
            data.data() + 128u + static_cast<std::size_t>(y) * pitch;
        std::uint8_t* dst = out->bgra.data() +
                            static_cast<std::size_t>(y) * width * 4u;
        for (std::uint32_t x = 0; x < width; ++x) {
            dst[x * 4u + 0u] = src[x * 4u + 0u];
            dst[x * 4u + 1u] = src[x * 4u + 1u];
            dst[x * 4u + 2u] = src[x * 4u + 2u];
            dst[x * 4u + 3u] = (amask == 0u) ? 0xFFu : src[x * 4u + 3u];
        }
    }
    return true;
}

bool decode_png(const std::vector<std::uint8_t>& data, DecodedImage* out,
                std::string* why) {
    png_image image;
    std::memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, data.data(), data.size())) {
        if (why != nullptr) {
            *why = std::string("PNG: ") +
                   (image.message[0] != '\0' ? image.message
                                             : "libpng begin_read failed");
        }
        png_image_free(&image);
        return false;
    }
    const std::uint64_t pixel_bytes =
        static_cast<std::uint64_t>(image.width) * image.height * 4u;
    if (image.width == 0u || image.height == 0u ||
        image.width > kMaxImageDimension || image.height > kMaxImageDimension ||
        pixel_bytes > kMaxImageBytes) {
        if (why != nullptr) {
            *why = "PNG: dimensions are zero or exceed the 4096-pixel limit";
        }
        png_image_free(&image);
        return false;
    }
    image.format = PNG_FORMAT_RGBA;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(pixel_bytes));
    if (!png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr)) {
        if (why != nullptr) {
            *why = std::string("PNG: ") +
                   (image.message[0] != '\0' ? image.message
                                             : "libpng finish_read failed");
        }
        png_image_free(&image);
        return false;
    }
    out->width = image.width;
    out->height = image.height;
    out->bgra.assign(static_cast<std::size_t>(pixel_bytes), 0u);
    for (std::size_t i = 0; i < rgba.size(); i += 4u) {
        out->bgra[i + 0u] = rgba[i + 2u];  // B
        out->bgra[i + 1u] = rgba[i + 1u];  // G
        out->bgra[i + 2u] = rgba[i + 0u];  // R
        out->bgra[i + 3u] = rgba[i + 3u];  // A
    }
    png_image_free(&image);
    return true;
}

bool decode_image(const std::vector<std::uint8_t>& data, DecodedImage* out,
                  std::string* why) {
    if (data.size() >= 8u &&
        data[0] == 0x89u && data[1] == 'P' && data[2] == 'N' &&
        data[3] == 'G' && data[4] == 0x0Du && data[5] == 0x0Au &&
        data[6] == 0x1Au && data[7] == 0x0Au) {
        return decode_png(data, out, why);
    }
    if (data.size() >= 2u && data[0] == 'B' && data[1] == 'M') {
        return decode_bmp(data, out, why);
    }
    if (data.size() >= 4u && std::memcmp(data.data(), "DDS ", 4u) == 0) {
        return decode_dds(data, out, why);
    }
    return image_fail(why,
                      "unsupported image container (expected BMP, DDS or PNG)");
}

}  // namespace

std::uint32_t D3DXCreateTextureFromFileInMemory(
    ThreadCtx& thread, std::uint32_t pDevice, std::uint32_t pSrcData,
    std::uint32_t SrcDataSize, std::uint32_t ppTexture) {
    if (thread.process == nullptr) return kFail;
    if (ppTexture == 0u ||
        !thread.process->memory().wr32(ppTexture, 0u)) {
        return kInvalidCall;
    }
    if (pDevice == 0u) return kInvalidArg;
    if (!is_device_object(thread, pDevice)) return kInvalidCall;
    if (pSrcData == 0u || SrcDataSize == 0u ||
        SrcDataSize > kMaxImageBytes) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3dx9_43!D3DXCreateTextureFromFileInMemory: "
                     "source pointer is NULL or size is 0/too large\n");
        std::fflush(stderr);
        return kD3dxErrInvalidData;
    }
    std::vector<std::uint8_t> data(SrcDataSize);
    auto& memory = thread.process->memory();
    if (memory.range_readable(pSrcData, SrcDataSize)) {
        std::memcpy(data.data(), memory.base() + pSrcData, SrcDataSize);
    } else {
        // Fast path rejects uncommitted/protected pages as one region; fall
        // back to byte-wise checked reads so a readable range that happens to
        // span two adjacent committed regions is still accepted.
        bool readable = true;
        for (std::uint32_t i = 0; i < SrcDataSize; ++i) {
            const std::uint64_t at = static_cast<std::uint64_t>(pSrcData) + i;
            if (at > 0xFFFFFFFFull) {
                readable = false;
                break;
            }
            const auto byte = memory.rd8(static_cast<std::uint32_t>(at));
            if (!byte.has_value()) {
                readable = false;
                break;
            }
            data[i] = *byte;
        }
        if (!readable) {
            std::fprintf(stderr,
                         "age-engine win32 shim: d3dx9_43!D3DXCreateTextureFromFileInMemory: "
                         "source range [0x%08X, +%u) is not readable\n",
                         static_cast<unsigned>(pSrcData),
                         static_cast<unsigned>(SrcDataSize));
            std::fflush(stderr);
            return kD3dxErrInvalidData;
        }
    }

    DecodedImage image;
    std::string why;
    if (!decode_image(data, &image, &why)) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3dx9_43!D3DXCreateTextureFromFileInMemory: %s\n",
                     why.c_str());
        std::fflush(stderr);
        return kD3dxErrInvalidData;
    }
    if (image.width == 0u || image.height == 0u ||
        image.width > kMaxImageDimension ||
        image.height > kMaxImageDimension ||
        image.bgra.size() !=
            static_cast<std::size_t>(image.width) * image.height * 4u) {
        return kD3dxErrInvalidData;
    }
    std::uint32_t obj = 0u;
    const std::uint32_t hr = ::age::runtime::win32::d3d9::create_texture_object(
        thread, pDevice, image.width, image.height, 1u, 0u, kFmtA8R8G8B8, 0u,
        &obj);
    if (hr != kSOk) return hr;
    const std::uint32_t write_hr =
        ::age::runtime::win32::d3d9::write_texture_pixels(
            thread, obj, image.bgra.data(),
            static_cast<std::uint32_t>(image.bgra.size()));
    if (write_hr != kSOk) {
        (void)thread.process->com().release(thread, obj);
        return kFail;
    }
    if (!thread.process->memory().wr32(ppTexture, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

}  // namespace age::runtime::win32::d3dx9_43
