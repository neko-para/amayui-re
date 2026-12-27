#pragma once

// Internal helpers shared between the GDI32 semantic layer and other win32
// shims (DirectDraw GetDC / user32 UpdateWindow).  Not part of the guest ABI.

#include <cstdint>

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::gdi32 {

// Creates an off-display memory DC object in the GDI table (the handle is a
// real GDI DC for validation in SelectObject / TextOutA / DeleteDC).  Returns 0
// when the process / handle allocator is unavailable.
std::uint32_t create_memory_dc(ThreadCtx& thread, const char* device);

// True when the handle is not a valid region object or the region is empty.
bool region_is_empty(ThreadCtx& thread, std::uint32_t hregion);

}  // namespace age::runtime::win32::gdi32
