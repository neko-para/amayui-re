#pragma once

// Internal helpers shared between the user32 window and message/input
// translation units.  Not part of the guest ABI surface.

#include <cstdint>

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::user32 {

// Current GWL_WNDPROC guest address for hwnd (0 when the window is unknown).
std::uint32_t window_proc_for(std::uint32_t hwnd);

// Outer window origin (x, y) for hwnd; false when the window is unknown.
bool window_origin_for(std::uint32_t hwnd, std::int32_t* out_x,
                       std::int32_t* out_y);

// Reflect an SDL window resize into the guest-visible window record.
void host_window_client_size_changed(std::uint32_t hwnd, int client_w,
                                     int client_h);

// Synchronously call the window's guest WndProc (resolved through the
// signature-checked host->guest bridge).  Returns `fallback` when the window
// has no WndProc or the bridge does not resolve it.  Never call while holding
// the window-table or queue mutex.
std::uint32_t dispatch_window_message(::age::runtime::ThreadCtx& thread,
                                      std::uint32_t hwnd, std::uint32_t message,
                                      std::uint32_t wparam,
                                      std::uint32_t lparam,
                                      std::uint32_t fallback);

// Append a message to the calling thread's queue (used by the timer pump).
void enqueue_user32_message(::age::runtime::ThreadCtx& thread,
                            std::uint32_t hwnd, std::uint32_t message,
                            std::uint32_t wparam, std::uint32_t lparam);

// Non-blocking host event pump + drain into the calling thread's queue
// (host.pump_events(0) + drain_host_messages; never sleeps or advances any
// clock).  Used by WaitMessage.
void pump_user32_host_events(::age::runtime::ThreadCtx& thread);

// Synthesize WM_TIMER messages for the calling thread's due timers (periodic
// timers reschedule, elapse == 0 timers are one-shot).  Must be called
// without holding the window-table lock.
void pump_user32_timers(::age::runtime::ThreadCtx& thread);

}  // namespace age::runtime::win32::user32
