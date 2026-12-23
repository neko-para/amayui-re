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
#include <vector>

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
constexpr std::uint32_t kFmtA8R8G8B8 = 21u;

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

}  // namespace age::runtime::win32::d3dx9_43
