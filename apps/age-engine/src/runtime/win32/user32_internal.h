#pragma once

// Internal helpers shared between the user32 window and message/input
// translation units.  Not part of the guest ABI surface.

#include <cstdint>

namespace age::runtime::win32::user32 {

// Current GWL_WNDPROC guest address for hwnd (0 when the window is unknown).
std::uint32_t window_proc_for(std::uint32_t hwnd);

// Outer window origin (x, y) for hwnd; false when the window is unknown.
bool window_origin_for(std::uint32_t hwnd, std::int32_t* out_x,
                       std::int32_t* out_y);

// Reflect an SDL window resize into the guest-visible window record.
void host_window_client_size_changed(std::uint32_t hwnd, int client_w,
                                     int client_h);

}  // namespace age::runtime::win32::user32
