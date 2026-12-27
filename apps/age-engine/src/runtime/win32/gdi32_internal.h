#pragma once

// Internal helpers shared between the GDI32 semantic layer and other win32
// shims (DirectDraw GetDC / user32 UpdateWindow).  Not part of the guest ABI.

#include <cstdint>

namespace age::runtime {
class ProcessState;
struct ThreadCtx;
}

namespace age::runtime::win32::gdi32 {

// Optional liveness predicate for the bound surface (DirectDraw passes one
// that looks up the surface's pixel block in its live surface chain; lift's
// gdiDrawText resolves the surface in SurfaceArena and reports surface_missing
// when it is gone).
using DcSurfaceAliveFn = bool (*)(::age::runtime::ThreadCtx& thread,
                                  std::uint32_t token);

// A DC can be bound to one guest pixel buffer (for example a DirectDraw
// surface).  The binding is copied into the DC at GetDC time and is used by
// TextOutA to rasterize glyph coverage into those pixels.  Guest memory is
// only written with the DC's owner ProcessState (a DC from another process is
// rejected).  bpp must be 16 or 32; pitch covers width * bytes per pixel.
struct GdiDcSurfaceDesc {
    std::uint32_t pixels_ea = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::uint32_t pitch = 0;
    std::uint32_t bpp = 0;
    std::uint32_t rmask = 0;
    std::uint32_t gmask = 0;
    std::uint32_t bmask = 0;
    std::uint32_t amask = 0;
    // Surface identity + liveness check (token = guest surface pixel EA;
    // alive == nullptr means the binder has no liveness model).
    std::uint32_t token = 0;
    DcSurfaceAliveFn alive = nullptr;
};

struct GdiDcSurface {
    const ::age::runtime::ProcessState* owner = nullptr;
    GdiDcSurfaceDesc desc;
    bool bound() const noexcept { return owner != nullptr; }
};

// Creates an off-display memory DC object in the GDI table (the handle is a
// real GDI DC for validation in SelectObject / TextOutA / DeleteDC).  Returns 0
// when the process / handle allocator is unavailable.
std::uint32_t create_memory_dc(ThreadCtx& thread, const char* device);

// True when the handle is not a valid region object or the region is empty.
bool region_is_empty(ThreadCtx& thread, std::uint32_t hregion);

// Binds / unbinds a DC (hdc) to a guest pixel buffer.  bind validates the DC
// exists, the buffer is writable in the DC owner's process and the format is a
// supported 16/32bpp masked layout; it returns false (with a diagnostic) on
// any unsupported format or invalid handle -- it never silently succeeds.
bool bind_dc_surface(ThreadCtx& thread, std::uint32_t hdc,
                     const GdiDcSurfaceDesc& desc);
bool unbind_dc_surface(ThreadCtx& thread, std::uint32_t hdc);

}  // namespace age::runtime::win32::gdi32
