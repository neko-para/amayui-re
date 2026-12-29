// age-engine Win32 semantic layer: USER32.dll window, class, menu, timer,
// monitor and hook slots (32 slots).
//
// Portable C++20; no windows.h.  Guest memory is touched only through
// MemoryArena's checked rd*/wr* helpers.  Semantics follow the established
// emulator-lift user32 shims (apps/emulator-lift/src/win32-shim/
// user32_{window,menu,input,resource}.cpp) where the age-engine runtime has
// an equivalent facility:
//
//   * Window classes, windows, menus, timers and update regions live in one
//     dedicated window table guarded by its own std::mutex.  Lookup is O(1).
//     A window has its own style / exstyle / WndProc / userdata / menu /
//     title, client and outer rectangles, visibility and a GDI update region.
//   * RegisterClassExA validates the 48-byte x86 WNDCLASSEXA, reads the ANSI
//     class name and returns deterministic atoms (first 0x00011000, +4).
//     CreateWindowExA accepts a class-name pointer or an integer atom.  A
//     zero / CW_USEDEFAULT width or height gives a default 1280x720 client
//     area; explicit dimensions are outer window dimensions and the client
//     area is derived from WS_CAPTION / WS_SYSMENU exactly like the lift
//     WindowManager::clientSizeFor helper.
//   * Window creation / show / destroy / SetWindowPos drive the SDL host
//     (real SDL window; hidden until ShowWindow when show-window is enabled).
//     Window records stay the guest-visible source of truth; WndProc dispatch
//     happens in DispatchMessageA / SendMessageA (user32_msg_input.cpp).
//     UpdateWindow validates the update region and returns TRUE.
//     InvalidateRect / ValidateRect / ValidateRgn operate on a real per-window
//     GDI region (OR / DIFF), and GetUpdateRgn copies it into the caller's
//     HRGN and returns the region type.
//   * GetWindowLongA / SetWindowLongA model GWL_WNDPROC, GWL_STYLE,
//     GWL_EXSTYLE and GWL_USERDATA.  Changing the style recomputes the client
//     rectangle from the current outer size.
//   * LoadMenuA / GetSystemMenu return the deterministic fake handles used by
//     the lift shims (0x00010001 / 0x00010003); GetSubMenu is NULL,
//     TrackPopupMenu returns 0 immediately, RemoveMenu / DestroyMenu are
//     deterministic TRUE, and SetMenu records the HMENU on the window so
//     GetMenu is self-consistent.
//   * LoadIconA returns the deterministic pseudo HICON 0x00020001 without
//     reading module resources.  MonitorFromWindow / GetMonitorInfoA expose a
//     single 1280x720 primary monitor (HMONITOR 0x00030001).  There is no
//     SetWindowsHookEx import, so UnhookWindowsHookEx is deterministic TRUE.
//   * Timers are recorded per (HWND, id) (id 0 auto-allocates 0x00010000+n)
//     and can be updated / killed.  PeekMessageA / GetMessageA / WaitMessage /
//     GetQueueStatus pump due timers into the calling thread's queue as
//     synthetic WM_TIMER(hwnd, wParam=id) messages (periodic timers
//     reschedule; uElapse == 0 behaves as one-shot, matching lift's
//     WindowManager::pumpTimers).  lpTimerFunc is recorded but not invoked:
//     Win32 would call it instead of posting WM_TIMER, while lift (and this
//     runtime) always posts WM_TIMER — the documented lift deviation.
//   * CreateWindowExA synchronously sends WM_CREATE to the guest WndProc and
//     destroys the window when the callback returns -1; DestroyWindow sends
//     WM_DESTROY before removing the window; ShowWindow (nCmdShow != 0) sends
//     WM_SIZE with the client size in lParam and still returns the previous
//     visibility; UpdateWindow sends WM_PAINT when the update region is not
//     empty.  Guest callbacks always run without any table lock held.
//   * MsgWaitForMultipleObjects never blocks.  It uses GetQueueStatus (which
//     scans the caller's message queue without consuming it) to decide
//     WAIT_OBJECT_0 + nCount; otherwise a zero timeout is WAIT_TIMEOUT, a
//     finite timeout is WAIT_TIMEOUT without sleeping, and INFINITE without a
//     message is WAIT_FAILED + 87 instead of a host deadlock.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "user32_internal.h"
#include "runtime/win32/gdi32_internal.h"
#include "runtime/win32/kernel32_cp932.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::user32 {
namespace {

// ---------------------------------------------------------------------------
// Win32 constants and x86 structure offsets
// ---------------------------------------------------------------------------

constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorInvalidWindowHandle = 1400u;

constexpr std::int32_t kGwlWndProc = -4;
constexpr std::int32_t kGwlStyle = -16;
constexpr std::int32_t kGwlExStyle = -20;
constexpr std::int32_t kGwlUserData = -21;

constexpr std::uint32_t kWsCaption = 0x00C00000u;
constexpr std::uint32_t kWsSysMenu = 0x00080000u;
constexpr std::uint32_t kWsVisible = 0x10000000u;

constexpr std::uint32_t kSwpNoSize = 0x0001u;
constexpr std::uint32_t kSwpNoMove = 0x0002u;
constexpr std::uint32_t kSwpShowWindow = 0x0040u;
constexpr std::uint32_t kSwpHideWindow = 0x0080u;

constexpr std::uint32_t kUsedDefault = 0x80000000u;

constexpr std::int32_t kScreenW = 1280;
constexpr std::int32_t kScreenH = 720;
constexpr std::int32_t kFrameX = 3;
constexpr std::int32_t kFrameY = 3;
constexpr std::int32_t kCaption = 19;
constexpr std::int32_t kMenu = 19;
constexpr std::int32_t kDefaultClientW = 1280;
constexpr std::int32_t kDefaultClientH = 720;

constexpr std::uint32_t kFirstWindow = 0x00010000u;
constexpr std::uint32_t kFirstClassAtom = 0x00011000u;
constexpr std::uint32_t kTimerIdAutoBase = 0x00010000u;

constexpr std::uint32_t kFakeIcon = 0x00020001u;
constexpr std::uint32_t kFakeMenu = 0x00010001u;
constexpr std::uint32_t kFakeSystemMenu = 0x00010003u;
constexpr std::uint32_t kPrimaryMonitor = 0x00030001u;

constexpr std::uint32_t kMonitorDefaultToNull = 0u;

constexpr std::uint32_t kWaitObject0 = 0x00000000u;
constexpr std::uint32_t kWaitTimeout = 0x00000102u;
constexpr std::uint32_t kWaitFailed = 0xFFFFFFFFu;
constexpr std::uint32_t kInfinite = 0xFFFFFFFFu;

constexpr std::uint32_t kWmCreate = 0x0001u;
constexpr std::uint32_t kWmDestroy = 0x0002u;
constexpr std::uint32_t kWmSize = 0x0005u;
constexpr std::uint32_t kWmPaint = 0x000Fu;

constexpr std::uint32_t kRgnError = 0u;
constexpr std::uint32_t kRgnCopy = 5u;
constexpr std::uint32_t kRgnOr = 2u;
constexpr std::uint32_t kRgnDiff = 4u;

constexpr std::uint32_t kWindowClassSize = 0x30u;
constexpr std::uint32_t kWindowClassStyle = 4u;
constexpr std::uint32_t kWindowClassProc = 8u;
constexpr std::uint32_t kWindowClassName = 40u;

constexpr std::uint32_t kWindowPlacementSize = 44u;
constexpr std::uint32_t kMonitorInfoSize = 40u;

constexpr std::size_t kMaxGuestStringBytes = 4096u;

// ---------------------------------------------------------------------------
// Window table
// ---------------------------------------------------------------------------

struct WindowClassRecord {
    std::string name;
    std::uint32_t proc = 0;
    std::uint32_t style = 0;
    std::uint32_t atom = 0;
};

struct WindowRecord {
    std::string class_name;
    std::string title;
    std::uint32_t hwnd = 0;
    std::uint32_t proc = 0;
    std::uint32_t style = 0;
    std::uint32_t exstyle = 0;
    std::uint32_t userdata = 0;
    std::uint32_t menu = 0;
    std::uint32_t parent = 0;
    std::uint32_t update_region = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t outer_w = 0;
    std::int32_t outer_h = 0;
    std::int32_t client_w = 0;
    std::int32_t client_h = 0;
    bool visible = false;
};

struct TimerRecord {
    std::uint32_t hwnd = 0;
    std::uint32_t id = 0;
    std::uint32_t elapse_ms = 0;
    std::uint32_t timer_proc = 0;
    std::uint64_t due_ms = 0;
    const ThreadCtx* owner = nullptr;
};

struct WindowTables {
    std::mutex mutex;
    std::unordered_map<std::string, WindowClassRecord> classes;
    std::unordered_map<std::uint32_t, std::string> class_atoms;
    std::unordered_map<std::uint32_t, WindowRecord> windows;
    std::unordered_map<std::uint64_t, TimerRecord> timers;
    std::uint32_t next_class_atom = kFirstClassAtom;
    std::uint32_t next_window = kFirstWindow;
    std::uint32_t next_timer_id = 1u;
};

WindowTables& window_tables() {
    static WindowTables tables;
    return tables;
}

std::uint64_t timer_key(std::uint32_t hwnd, std::uint32_t id) noexcept {
    return (static_cast<std::uint64_t>(hwnd) << 32) | id;
}

std::uint64_t steady_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// ---------------------------------------------------------------------------
// Checked guest-memory helpers
// ---------------------------------------------------------------------------

bool read_guest_u32(ThreadCtx& thread, std::uint32_t address,
                    std::uint32_t* out) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    const auto value = thread.process->memory().rd32(address);
    if (!value.has_value()) {
        return false;
    }
    *out = *value;
    return true;
}

bool write_guest_u32(ThreadCtx& thread, std::uint32_t address,
                     std::uint32_t value) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    return thread.process->memory().wr32(address, value);
}

bool read_guest_rect(ThreadCtx& thread, std::uint32_t address,
                     std::int32_t* left, std::int32_t* top,
                     std::int32_t* right, std::int32_t* bottom) {
    if (address == 0u || address > 0xFFFFFFFFu - 15u) {
        return false;
    }
    std::uint32_t values[4] = {0u, 0u, 0u, 0u};
    for (std::uint32_t i = 0; i < 4u; ++i) {
        if (!read_guest_u32(thread, address + i * 4u, &values[i])) {
            return false;
        }
    }
    *left = static_cast<std::int32_t>(values[0]);
    *top = static_cast<std::int32_t>(values[1]);
    *right = static_cast<std::int32_t>(values[2]);
    *bottom = static_cast<std::int32_t>(values[3]);
    return true;
}

bool write_guest_rect(ThreadCtx& thread, std::uint32_t address,
                      std::int32_t left, std::int32_t top,
                      std::int32_t right, std::int32_t bottom) {
    if (address == 0u || address > 0xFFFFFFFFu - 15u) {
        return false;
    }
    const std::uint32_t values[4] = {
        static_cast<std::uint32_t>(left),
        static_cast<std::uint32_t>(top),
        static_cast<std::uint32_t>(right),
        static_cast<std::uint32_t>(bottom),
    };
    for (std::uint32_t i = 0; i < 4u; ++i) {
        if (!write_guest_u32(thread, address + i * 4u, values[i])) {
            return false;
        }
    }
    return true;
}

bool read_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                     std::string* out) {
    out->clear();
    if (thread.process == nullptr || address == 0u) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t limit =
        room < static_cast<std::uint64_t>(kMaxGuestStringBytes)
            ? static_cast<std::size_t>(room)
            : kMaxGuestStringBytes;
    for (std::size_t i = 0; i < limit; ++i) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(i));
        if (!value.has_value()) {
            return false;
        }
        if (*value == 0u) {
            return true;
        }
        out->push_back(static_cast<char>(*value));
    }
    return false;
}

// ---------------------------------------------------------------------------
// Geometry helpers (mirrors lift WindowManager::clientSizeFor)
// ---------------------------------------------------------------------------

void client_size_for(std::uint32_t style, std::int32_t outer_w,
                     std::int32_t outer_h, std::int32_t* client_w,
                     std::int32_t* client_h) {
    std::int32_t width = outer_w;
    std::int32_t height = outer_h;
    if ((style & kWsCaption) != 0u) {
        width -= 2 * kFrameX;
        height -= 2 * kFrameY + kCaption;
        if ((style & kWsSysMenu) != 0u) {
            height -= kMenu;
        }
    }
    if (width < 1) {
        width = outer_w;
    }
    if (height < 1) {
        height = outer_h;
    }
    *client_w = width;
    *client_h = height;
}

void nonclient_size_for(std::uint32_t style, std::int32_t* extra_w,
                        std::int32_t* extra_h) {
    std::int32_t width = 0;
    std::int32_t height = 0;
    if ((style & kWsCaption) != 0u) {
        width = 2 * kFrameX;
        height = 2 * kFrameY + kCaption;
        if ((style & kWsSysMenu) != 0u) {
            height += kMenu;
        }
    }
    *extra_w = width;
    *extra_h = height;
}

// ---------------------------------------------------------------------------
// Update-region helpers: a real GDI region owned by the window
// ---------------------------------------------------------------------------

std::uint32_t create_rect_region(ThreadCtx& thread, std::int32_t left,
                                 std::int32_t top, std::int32_t right,
                                 std::int32_t bottom) {
    return ::age::runtime::win32::gdi32::CreateRectRgn(
        thread, static_cast<std::uint32_t>(left),
        static_cast<std::uint32_t>(top),
        static_cast<std::uint32_t>(right),
        static_cast<std::uint32_t>(bottom));
}

bool set_region_to_rect(ThreadCtx& thread, std::uint32_t region,
                        std::int32_t left, std::int32_t top,
                        std::int32_t right, std::int32_t bottom) {
    const std::uint32_t temporary =
        create_rect_region(thread, left, top, right, bottom);
    if (temporary == 0u) {
        return false;
    }
    const std::uint32_t type = ::age::runtime::win32::gdi32::CombineRgn(
        thread, region, temporary, 0u, kRgnCopy);
    (void)::age::runtime::win32::gdi32::DeleteObject(thread, temporary);
    return type != kRgnError;
}

bool add_rect_to_region(ThreadCtx& thread, std::uint32_t region,
                        std::int32_t left, std::int32_t top,
                        std::int32_t right, std::int32_t bottom) {
    const std::uint32_t temporary =
        create_rect_region(thread, left, top, right, bottom);
    if (temporary == 0u) {
        return false;
    }
    const std::uint32_t type = ::age::runtime::win32::gdi32::CombineRgn(
        thread, region, region, temporary, kRgnOr);
    (void)::age::runtime::win32::gdi32::DeleteObject(thread, temporary);
    return type != kRgnError;
}

bool subtract_rect_from_region(ThreadCtx& thread, std::uint32_t region,
                               std::int32_t left, std::int32_t top,
                               std::int32_t right, std::int32_t bottom) {
    const std::uint32_t temporary =
        create_rect_region(thread, left, top, right, bottom);
    if (temporary == 0u) {
        return false;
    }
    const std::uint32_t type = ::age::runtime::win32::gdi32::CombineRgn(
        thread, region, region, temporary, kRgnDiff);
    (void)::age::runtime::win32::gdi32::DeleteObject(thread, temporary);
    return type != kRgnError;
}

bool clear_region(ThreadCtx& thread, std::uint32_t region) {
    return set_region_to_rect(thread, region, 0, 0, 0, 0);
}

// ---------------------------------------------------------------------------
// Small locking lookups
// ---------------------------------------------------------------------------

bool lookup_window(std::uint32_t hwnd, WindowRecord* out) {
    if (hwnd == 0u) {
        return false;
    }
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto it = tables.windows.find(hwnd);
    if (it == tables.windows.end()) {
        return false;
    }
    if (out != nullptr) {
        *out = it->second;
    }
    return true;
}

bool window_exists(std::uint32_t hwnd) {
    if (hwnd == 0u) {
        return false;
    }
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    return tables.windows.find(hwnd) != tables.windows.end();
}

// Removes the window record, its timers and its update region and destroys
// the SDL host window.  Idempotent; never called with a table lock held.
void remove_window_record(ThreadCtx& thread, std::uint32_t hwnd) {
    std::uint32_t region = 0u;
    {
        WindowTables& tables = window_tables();
        std::lock_guard<std::mutex> lock(tables.mutex);
        const auto it = tables.windows.find(hwnd);
        if (it != tables.windows.end()) {
            region = it->second.update_region;
            tables.windows.erase(it);
        }
        for (auto timer_it = tables.timers.begin();
             timer_it != tables.timers.end();) {
            if (timer_it->second.hwnd == hwnd) {
                timer_it = tables.timers.erase(timer_it);
            } else {
                ++timer_it;
            }
        }
    }
    if (region != 0u) {
        (void)::age::runtime::win32::gdi32::DeleteObject(thread, region);
    }
    if (thread.process != nullptr) {
        thread.process->host().destroy_window(hwnd);
    }
}

}  // namespace

std::uint32_t window_proc_for(std::uint32_t hwnd) {
    WindowRecord window;
    if (!lookup_window(hwnd, &window)) {
        return 0u;
    }
    return window.proc;
}

bool window_origin_for(std::uint32_t hwnd, std::int32_t* out_x,
                       std::int32_t* out_y) {
    WindowRecord window;
    if (!lookup_window(hwnd, &window)) {
        return false;
    }
    if (out_x != nullptr) {
        *out_x = window.x;
    }
    if (out_y != nullptr) {
        *out_y = window.y;
    }
    return true;
}

void host_window_client_size_changed(std::uint32_t hwnd, int client_w,
                                     int client_h) {
    if (hwnd == 0u || client_w <= 0 || client_h <= 0) {
        return;
    }
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto it = tables.windows.find(hwnd);
    if (it == tables.windows.end()) {
        return;
    }
    WindowRecord& window = it->second;
    window.client_w = client_w;
    window.client_h = client_h;
    std::int32_t extra_w = 0;
    std::int32_t extra_h = 0;
    nonclient_size_for(window.style, &extra_w, &extra_h);
    window.outer_w = client_w + extra_w;
    window.outer_h = client_h + extra_h;
}

// ===========================================================================
// Window classes and windows
// ===========================================================================

std::uint32_t RegisterClassExA(ThreadCtx& thread, std::uint32_t lpWndClass) {
    if (thread.process == nullptr || lpWndClass == 0u ||
        lpWndClass > 0xFFFFFFFFu - (kWindowClassSize - 1u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    for (std::uint32_t offset = 0; offset < kWindowClassSize; offset += 4u) {
        std::uint32_t ignored = 0u;
        if (!read_guest_u32(thread, lpWndClass + offset, &ignored)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    std::uint32_t style = 0u;
    std::uint32_t proc = 0u;
    std::uint32_t name_address = 0u;
    if (!read_guest_u32(thread, lpWndClass + kWindowClassStyle, &style) ||
        !read_guest_u32(thread, lpWndClass + kWindowClassProc, &proc) ||
        !read_guest_u32(thread, lpWndClass + kWindowClassName,
                        &name_address)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string name;
    if (name_address == 0u ||
        !read_guest_ansi(thread, name_address, &name)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }

    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto existing = tables.classes.find(name);
    if (existing != tables.classes.end()) {
        return existing->second.atom;
    }
    if (tables.next_class_atom == 0u ||
        tables.next_class_atom > 0xFFFFFFFFu - 4u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    WindowClassRecord record;
    record.name = name;
    record.proc = proc;
    record.style = style;
    record.atom = tables.next_class_atom;
    tables.next_class_atom += 4u;
    const std::uint32_t atom = record.atom;
    tables.classes.emplace(name, std::move(record));
    tables.class_atoms.emplace(atom, name);
    return atom;
}

std::uint32_t CreateWindowExA(ThreadCtx& thread, std::uint32_t dwExStyle,
                              std::uint32_t lpClassName,
                              std::uint32_t lpWindowName,
                              std::uint32_t dwStyle, std::uint32_t X,
                              std::uint32_t Y, std::uint32_t nWidth,
                              std::uint32_t nHeight,
                              std::uint32_t hWndParent, std::uint32_t hMenu,
                              std::uint32_t /*hInstance*/,
                              std::uint32_t lpParam) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }

    std::string class_name;
    if (lpClassName != 0u) {
        bool atom_found = false;
        WindowTables& tables = window_tables();
        {
            std::lock_guard<std::mutex> lock(tables.mutex);
            const auto it = tables.class_atoms.find(lpClassName);
            if (it != tables.class_atoms.end()) {
                class_name = it->second;
                atom_found = true;
            }
        }
        if (!atom_found) {
            // Some deterministic class atoms (0x00011000+n) have bit 16 set,
            // so the Win32 "high word zero" atom test alone would mistake a
            // registered atom for a string pointer.  Resolve registered atoms
            // first; a small integer that is not a known atom is an invalid
            // class, anything larger is a guest ANSI class name.
            if ((lpClassName >> 16) == 0u) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            if (!read_guest_ansi(thread, lpClassName, &class_name)) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
        }
    }
    std::string title;
    if (lpWindowName != 0u &&
        !read_guest_ansi(thread, lpWindowName, &title)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }

    const std::int32_t x = (X == kUsedDefault)
                               ? 0
                               : static_cast<std::int32_t>(X);
    const std::int32_t y = (Y == kUsedDefault)
                               ? 0
                               : static_cast<std::int32_t>(Y);
    const bool default_width =
        nWidth == kUsedDefault || static_cast<std::int32_t>(nWidth) <= 0;
    const bool default_height =
        nHeight == kUsedDefault || static_cast<std::int32_t>(nHeight) <= 0;
    std::int32_t extra_w = 0;
    std::int32_t extra_h = 0;
    nonclient_size_for(dwStyle, &extra_w, &extra_h);
    const std::int32_t outer_w =
        default_width ? kDefaultClientW + extra_w
                      : static_cast<std::int32_t>(nWidth);
    const std::int32_t outer_h =
        default_height ? kDefaultClientH + extra_h
                       : static_cast<std::int32_t>(nHeight);
    std::int32_t client_w = 0;
    std::int32_t client_h = 0;
    client_size_for(dwStyle, outer_w, outer_h, &client_w, &client_h);

    const std::uint32_t region = create_rect_region(thread, 0, 0, 0, 0);
    if (region == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }

    std::uint32_t hwnd = 0u;
    {
        WindowTables& tables = window_tables();
        std::lock_guard<std::mutex> lock(tables.mutex);
        if (tables.next_window == 0u ||
            tables.next_window > 0xFFFFFFFFu - 4u) {
            hwnd = 0u;
        } else {
            hwnd = tables.next_window;
            tables.next_window += 4u;
            WindowRecord record;
            record.class_name = class_name;
            record.title = title;
            record.hwnd = hwnd;
            const auto class_it = tables.classes.find(class_name);
            if (class_it != tables.classes.end()) {
                record.proc = class_it->second.proc;
            }
            record.style = dwStyle;
            record.exstyle = dwExStyle;
            record.userdata = lpParam;
            record.menu = hMenu;
            record.parent = hWndParent;
            record.update_region = region;
            record.x = x;
            record.y = y;
            record.outer_w = outer_w;
            record.outer_h = outer_h;
            record.client_w = client_w;
            record.client_h = client_h;
            record.visible = (dwStyle & kWsVisible) != 0u;
            tables.windows.emplace(hwnd, std::move(record));
        }
    }
    if (hwnd == 0u) {
        (void)::age::runtime::win32::gdi32::DeleteObject(thread, region);
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (thread.process != nullptr &&
        !thread.process->host().create_window(
            hwnd, kernel32::cp932_text_to_utf8(title), client_w, client_h,
            dwStyle)) {
        std::fprintf(stderr,
                     "[user32] CreateWindowExA: host().create_window failed "
                     "hwnd=0x%08X size=%dx%d style=0x%08X err=%s\n",
                     hwnd, client_w, client_h, dwStyle,
                     thread.process->host().last_error().c_str());
        {
            WindowTables& tables = window_tables();
            std::lock_guard<std::mutex> lock(tables.mutex);
            tables.windows.erase(hwnd);
        }
        (void)::age::runtime::win32::gdi32::DeleteObject(thread, region);
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    // Real Win32: CreateWindowEx synchronously sends WM_CREATE to the window
    // procedure; a -1 result destroys the window and fails the call.
    if (window_proc_for(hwnd) != 0u) {
        const std::uint32_t result = dispatch_window_message(
            thread, hwnd, kWmCreate, 0u, 0u, 0u);
        if (result == 0xFFFFFFFFu) {
            remove_window_record(thread, hwnd);
            return 0u;
        }
    }
    return hwnd;
}

std::uint32_t DestroyWindow(ThreadCtx& thread, std::uint32_t hWnd) {
    if (!window_exists(hWnd)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    if (window_proc_for(hWnd) != 0u) {
        (void)dispatch_window_message(thread, hWnd, kWmDestroy, 0u, 0u, 0u);
    }
    remove_window_record(thread, hWnd);
    return 1u;
}

std::uint32_t ShowWindow(ThreadCtx& thread, std::uint32_t hWnd,
                         std::uint32_t nCmdShow) {
    bool was_visible = false;
    std::int32_t client_w = 0;
    std::int32_t client_h = 0;
    std::uint32_t proc = 0u;
    {
        WindowTables& tables = window_tables();
        std::lock_guard<std::mutex> lock(tables.mutex);
        const auto it = tables.windows.find(hWnd);
        if (it == tables.windows.end()) {
            thread.last_error = kErrorInvalidWindowHandle;
            return 0u;
        }
        was_visible = it->second.visible;
        it->second.visible = nCmdShow != 0u;
        client_w = it->second.client_w;
        client_h = it->second.client_h;
        proc = it->second.proc;
    }
    if (proc != 0u && nCmdShow != 0u) {
        const std::uint32_t lparam =
            (static_cast<std::uint32_t>(static_cast<std::uint16_t>(client_h))
             << 16) |
            static_cast<std::uint32_t>(static_cast<std::uint16_t>(client_w));
        (void)dispatch_window_message(thread, hWnd, kWmSize, 0u, lparam, 0u);
    }
    if (thread.process != nullptr) {
        thread.process->host().show_window(hWnd, nCmdShow);
    }
    return was_visible ? 1u : 0u;
}

std::uint32_t UpdateWindow(ThreadCtx& thread, std::uint32_t hWnd) {
    std::uint32_t region = 0u;
    std::uint32_t proc = 0u;
    {
        WindowTables& tables = window_tables();
        std::lock_guard<std::mutex> lock(tables.mutex);
        const auto it = tables.windows.find(hWnd);
        if (it == tables.windows.end()) {
            thread.last_error = kErrorInvalidWindowHandle;
            return 0u;
        }
        region = it->second.update_region;
        proc = it->second.proc;
    }
    const bool dirty =
        region != 0u &&
        !::age::runtime::win32::gdi32::region_is_empty(thread, region);
    if (dirty && proc != 0u) {
        (void)dispatch_window_message(thread, hWnd, kWmPaint, 0u, 0u, 0u);
    }
    if (dirty && region != 0u) {
        (void)clear_region(thread, region);
    }
    return 1u;
}

std::uint32_t SetWindowPos(ThreadCtx& thread, std::uint32_t hWnd,
                           std::uint32_t /*hWndInsertAfter*/,
                           std::uint32_t X, std::uint32_t Y,
                           std::uint32_t cx, std::uint32_t cy,
                           std::uint32_t uFlags) {
    std::uint32_t region = 0u;
    std::int32_t client_w = 0;
    std::int32_t client_h = 0;
    {
        WindowTables& tables = window_tables();
        std::lock_guard<std::mutex> lock(tables.mutex);
        const auto it = tables.windows.find(hWnd);
        if (it == tables.windows.end()) {
            thread.last_error = kErrorInvalidWindowHandle;
            return 0u;
        }
        WindowRecord& window = it->second;
        if ((uFlags & kSwpNoMove) == 0u) {
            window.x = static_cast<std::int32_t>(X);
            window.y = static_cast<std::int32_t>(Y);
        }
        if ((uFlags & kSwpNoSize) == 0u) {
            window.outer_w = static_cast<std::int32_t>(cx);
            window.outer_h = static_cast<std::int32_t>(cy);
            client_size_for(window.style, window.outer_w, window.outer_h,
                            &window.client_w, &window.client_h);
        }
        if ((uFlags & kSwpShowWindow) != 0u) {
            window.visible = true;
        }
        if ((uFlags & kSwpHideWindow) != 0u) {
            window.visible = false;
        }
        region = window.update_region;
        client_w = window.client_w;
        client_h = window.client_h;
    }
    if (region != 0u) {
        (void)add_rect_to_region(thread, region, 0, 0, client_w, client_h);
    }
    if (thread.process != nullptr) {
        SdlHost& host = thread.process->host();
        const bool move = (uFlags & kSwpNoMove) == 0u;
        const bool resize = (uFlags & kSwpNoSize) == 0u;
        if (move || resize) {
            host.set_window_position_and_size(
                hWnd, static_cast<int>(X), static_cast<int>(Y), client_w,
                client_h, move, resize);
        }
        if ((uFlags & kSwpShowWindow) != 0u) {
            host.show_window(hWnd, 5u);  // SW_SHOW
        }
        if ((uFlags & kSwpHideWindow) != 0u) {
            host.show_window(hWnd, 0u);  // SW_HIDE
        }
    }
    return 1u;
}

std::uint32_t GetWindowLongA(ThreadCtx& thread, std::uint32_t hWnd,
                             std::uint32_t nIndex) {
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto it = tables.windows.find(hWnd);
    if (it == tables.windows.end()) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    const WindowRecord& window = it->second;
    switch (static_cast<std::int32_t>(nIndex)) {
        case kGwlWndProc:
            return window.proc;
        case kGwlStyle:
            return window.style;
        case kGwlExStyle:
            return window.exstyle;
        case kGwlUserData:
            return window.userdata;
        default:
            return 0u;
    }
}

std::uint32_t SetWindowLongA(ThreadCtx& thread, std::uint32_t hWnd,
                             std::uint32_t nIndex, std::uint32_t dwNewLong) {
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto it = tables.windows.find(hWnd);
    if (it == tables.windows.end()) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    WindowRecord& window = it->second;
    std::uint32_t previous = 0u;
    switch (static_cast<std::int32_t>(nIndex)) {
        case kGwlWndProc:
            previous = window.proc;
            window.proc = dwNewLong;
            break;
        case kGwlStyle:
            previous = window.style;
            window.style = dwNewLong;
            client_size_for(window.style, window.outer_w, window.outer_h,
                            &window.client_w, &window.client_h);
            break;
        case kGwlExStyle:
            previous = window.exstyle;
            window.exstyle = dwNewLong;
            break;
        case kGwlUserData:
            previous = window.userdata;
            window.userdata = dwNewLong;
            break;
        default:
            break;
    }
    return previous;
}

std::uint32_t GetClientRect(ThreadCtx& thread, std::uint32_t hWnd,
                            std::uint32_t lpRect) {
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    if (!write_guest_rect(thread, lpRect, 0, 0, window.client_w,
                          window.client_h)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GetWindowRect(ThreadCtx& thread, std::uint32_t hWnd,
                            std::uint32_t lpRect) {
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    if (!write_guest_rect(thread, lpRect, window.x, window.y,
                          window.x + window.outer_w,
                          window.y + window.outer_h)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GetWindowPlacement(ThreadCtx& thread, std::uint32_t hWnd,
                                 std::uint32_t lpwndpl) {
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    if (lpwndpl == 0u || lpwndpl > 0xFFFFFFFFu - (kWindowPlacementSize - 1u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::int32_t minus_one = -1;
    const std::uint32_t header[7] = {
        kWindowPlacementSize,
        0u,
        1u,
        static_cast<std::uint32_t>(minus_one),
        static_cast<std::uint32_t>(minus_one),
        static_cast<std::uint32_t>(minus_one),
        static_cast<std::uint32_t>(minus_one),
    };
    for (std::uint32_t i = 0; i < 7u; ++i) {
        if (!write_guest_u32(thread, lpwndpl + i * 4u, header[i])) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    if (!write_guest_rect(thread, lpwndpl + 28u, window.x, window.y,
                          window.x + window.outer_w,
                          window.y + window.outer_h)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

// ===========================================================================
// Update regions
// ===========================================================================

std::uint32_t InvalidateRect(ThreadCtx& thread, std::uint32_t hWnd,
                             std::uint32_t lpRect, std::uint32_t bErase) {
    (void)bErase;
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = window.client_w;
    std::int32_t bottom = window.client_h;
    if (lpRect != 0u &&
        !read_guest_rect(thread, lpRect, &left, &top, &right, &bottom)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (window.update_region == 0u) {
        return 1u;
    }
    if (!add_rect_to_region(thread, window.update_region, left, top, right,
                            bottom)) {
        return 0u;
    }
    return 1u;
}

std::uint32_t ValidateRect(ThreadCtx& thread, std::uint32_t hWnd,
                           std::uint32_t lpRect) {
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    if (window.update_region == 0u) {
        return 1u;
    }
    if (lpRect == 0u) {
        (void)clear_region(thread, window.update_region);
        return 1u;
    }
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
    if (!read_guest_rect(thread, lpRect, &left, &top, &right, &bottom)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!subtract_rect_from_region(thread, window.update_region, left, top,
                                   right, bottom)) {
        return 0u;
    }
    return 1u;
}

std::uint32_t GetUpdateRgn(ThreadCtx& thread, std::uint32_t hWnd,
                           std::uint32_t hRgn, std::uint32_t bErase) {
    (void)bErase;
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return kRgnError;
    }
    if (window.update_region == 0u) {
        return kRgnError;
    }
    return ::age::runtime::win32::gdi32::CombineRgn(
        thread, hRgn, window.update_region, 0u, kRgnCopy);
}

std::uint32_t ValidateRgn(ThreadCtx& thread, std::uint32_t hWnd,
                          std::uint32_t hRgn) {
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    if (window.update_region == 0u) {
        return 1u;
    }
    if (hRgn == 0u) {
        (void)clear_region(thread, window.update_region);
        return 1u;
    }
    const std::uint32_t type = ::age::runtime::win32::gdi32::CombineRgn(
        thread, window.update_region, window.update_region, hRgn, kRgnDiff);
    return type == kRgnError ? 0u : 1u;
}

// ===========================================================================
// Menus and icons
// ===========================================================================

std::uint32_t GetSystemMenu(ThreadCtx& thread, std::uint32_t hWnd,
                            std::uint32_t /*bRevert*/) {
    if (!window_exists(hWnd)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    return kFakeSystemMenu;
}

std::uint32_t RemoveMenu(ThreadCtx&, std::uint32_t, std::uint32_t,
                         std::uint32_t) {
    return 1u;
}

std::uint32_t GetMenu(ThreadCtx&, std::uint32_t hWnd) {
    WindowRecord window;
    if (!lookup_window(hWnd, &window)) {
        return 0u;
    }
    return window.menu;
}

std::uint32_t GetSubMenu(ThreadCtx&, std::uint32_t, std::uint32_t) {
    return 0u;
}

std::uint32_t TrackPopupMenu(ThreadCtx&, std::uint32_t, std::uint32_t,
                             std::uint32_t, std::uint32_t, std::uint32_t,
                             std::uint32_t, std::uint32_t) {
    return 0u;
}

std::uint32_t DestroyMenu(ThreadCtx&, std::uint32_t) {
    return 1u;
}

std::uint32_t SetMenu(ThreadCtx&, std::uint32_t hWnd, std::uint32_t hMenu) {
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto it = tables.windows.find(hWnd);
    if (it != tables.windows.end()) {
        it->second.menu = hMenu;
    }
    return 1u;
}

std::uint32_t LoadMenuA(ThreadCtx&, std::uint32_t, std::uint32_t) {
    return kFakeMenu;
}

std::uint32_t DrawMenuBar(ThreadCtx& thread, std::uint32_t hWnd) {
    if (!window_exists(hWnd)) {
        thread.last_error = kErrorInvalidWindowHandle;
        return 0u;
    }
    return 1u;
}

std::uint32_t LoadIconA(ThreadCtx&, std::uint32_t, std::uint32_t) {
    return kFakeIcon;
}

// ===========================================================================
// Timers
// ===========================================================================

std::uint32_t SetTimer(ThreadCtx& thread, std::uint32_t hWnd,
                       std::uint32_t nIDEvent, std::uint32_t uElapse,
                       std::uint32_t lpTimerFunc) {
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    std::uint32_t id = nIDEvent;
    if (id == 0u) {
        id = kTimerIdAutoBase + tables.next_timer_id;
        ++tables.next_timer_id;
        if (tables.next_timer_id == 0u) {
            tables.next_timer_id = 1u;
        }
    }
    TimerRecord record;
    record.hwnd = hWnd;
    record.id = id;
    record.elapse_ms = uElapse;
    record.timer_proc = lpTimerFunc;
    record.due_ms = steady_ms() + static_cast<std::uint64_t>(uElapse);
    record.owner = &thread;
    tables.timers[timer_key(hWnd, id)] = record;
    return id;
}

std::uint32_t KillTimer(ThreadCtx&, std::uint32_t hWnd,
                        std::uint32_t uIDEvent) {
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    const auto it = tables.timers.find(timer_key(hWnd, uIDEvent));
    if (it == tables.timers.end()) {
        return 0u;
    }
    tables.timers.erase(it);
    return 1u;
}

// ===========================================================================
// Timer pump
// ===========================================================================

void pump_user32_timers(ThreadCtx& thread) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> fired;
    {
        WindowTables& tables = window_tables();
        std::lock_guard<std::mutex> lock(tables.mutex);
        if (tables.timers.empty()) return;
        const std::uint64_t now = steady_ms();
        for (auto it = tables.timers.begin(); it != tables.timers.end();) {
            TimerRecord& timer = it->second;
            if (timer.owner != &thread || timer.due_ms > now) {
                ++it;
                continue;
            }
            fired.emplace_back(timer.hwnd, timer.id);
            if (timer.elapse_ms == 0u) {
                it = tables.timers.erase(it);
            } else {
                timer.due_ms =
                    now + static_cast<std::uint64_t>(timer.elapse_ms);
                ++it;
            }
        }
    }
    for (const auto& entry : fired) {
        enqueue_user32_message(thread, entry.first, 0x0113u, entry.second, 0u);
    }
}

// ===========================================================================
// Monitors, hooks and wait helpers
// ===========================================================================

std::uint32_t MonitorFromWindow(ThreadCtx&, std::uint32_t hwnd,
                                std::uint32_t dwFlags) {
    if (window_exists(hwnd)) {
        return kPrimaryMonitor;
    }
    if (dwFlags == kMonitorDefaultToNull) {
        return 0u;
    }
    return kPrimaryMonitor;
}

std::uint32_t GetMonitorInfoA(ThreadCtx& thread, std::uint32_t hMonitor,
                              std::uint32_t lpmi) {
    if (lpmi == 0u || lpmi > 0xFFFFFFFFu - (kMonitorInfoSize - 1u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::uint32_t cb_size = 0u;
    if (!read_guest_u32(thread, lpmi, &cb_size) ||
        cb_size != kMonitorInfoSize) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (hMonitor != kPrimaryMonitor) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::uint32_t fields[10] = {0u};
    fields[0] = cb_size;
    fields[1] = 0u;  // rcMonitor.left
    fields[2] = 0u;  // rcMonitor.top
    fields[3] = static_cast<std::uint32_t>(kScreenW);
    fields[4] = static_cast<std::uint32_t>(kScreenH);
    fields[5] = 0u;  // rcWork.left
    fields[6] = 0u;  // rcWork.top
    fields[7] = static_cast<std::uint32_t>(kScreenW);
    fields[8] = static_cast<std::uint32_t>(kScreenH);
    fields[9] = 1u;  // MONITORINFOF_PRIMARY
    for (std::uint32_t i = 0; i < 10u; ++i) {
        if (!write_guest_u32(thread, lpmi + i * 4u, fields[i])) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    return 1u;
}

std::uint32_t UnhookWindowsHookEx(ThreadCtx&, std::uint32_t) {
    return 1u;
}

std::uint32_t WaitMessage(ThreadCtx& thread) {
    // Non-blocking wait (same non-blocking platform deviation as lift): pump
    // SDL host events and due timers into the calling thread's queue.
    pump_user32_host_events(thread);
    pump_user32_timers(thread);
    return 1u;
}

std::uint32_t MsgWaitForMultipleObjects(ThreadCtx& thread,
                                        std::uint32_t nCount,
                                        std::uint32_t pHandles,
                                        std::uint32_t /*fWaitAll*/,
                                        std::uint32_t dwMilliseconds,
                                        std::uint32_t dwWakeMask) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kWaitFailed;
    }
    if (nCount > 0u) {
        if (pHandles == 0u) {
            thread.last_error = kErrorInvalidParameter;
            return kWaitFailed;
        }
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(nCount) * 4u;
        if (static_cast<std::uint64_t>(pHandles) + bytes >
            (std::uint64_t{1} << 32)) {
            thread.last_error = kErrorInvalidParameter;
            return kWaitFailed;
        }
        auto& memory = thread.process->memory();
        for (std::uint32_t i = 0; i < nCount; ++i) {
            if (!memory.rd32(pHandles + i * 4u).has_value()) {
                thread.last_error = kErrorInvalidParameter;
                return kWaitFailed;
            }
        }
    }
    // GetQueueStatus scans the whole queue without removing any message.
    const std::uint32_t status = GetQueueStatus(thread, dwWakeMask);
    if (status != 0u) {
        return kWaitObject0 + nCount;
    }
    if (dwMilliseconds == 0u) {
        return kWaitTimeout;
    }
    if (dwMilliseconds == kInfinite) {
        // There is no blocking event source in this runtime; an INFINITE
        // wait with no message would deadlock the host thread.
        thread.last_error = kErrorInvalidParameter;
        return kWaitFailed;
    }
    // Finite timeout: the host is not allowed to block or sleep here.
    return kWaitTimeout;
}

// ===========================================================================
// Dynamic exports: MessageBoxW, active/popup window, window station
// ===========================================================================

namespace {

constexpr std::uint32_t kErrorInvalidHandle = 6u;

std::uint32_t primary_window_hwnd() {
    WindowTables& tables = window_tables();
    std::lock_guard<std::mutex> lock(tables.mutex);
    std::uint32_t best = 0u;
    for (const auto& entry : tables.windows) {
        if (best == 0u || entry.first < best) {
            best = entry.first;
        }
    }
    return best;
}

void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back('?');
    }
}

std::string read_guest_utf16_as_utf8(ThreadCtx& thread,
                                     std::uint32_t address) {
    std::string out;
    if (thread.process == nullptr || address == 0u) {
        return out;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t max_units =
        static_cast<std::size_t>(
            room / 2u < static_cast<std::uint64_t>(kMaxGuestStringBytes)
                ? room / 2u
                : static_cast<std::uint64_t>(kMaxGuestStringBytes));
    std::vector<std::uint16_t> units;
    units.reserve(64u);
    for (std::size_t i = 0; i < max_units; ++i) {
        const auto ch =
            memory.rd16(address + static_cast<std::uint32_t>(i * 2u));
        if (!ch.has_value() || *ch == 0u) {
            break;
        }
        units.push_back(*ch);
    }
    for (std::size_t i = 0; i < units.size(); ++i) {
        const std::uint16_t u = units[i];
        if (u >= 0xD800u && u <= 0xDBFFu) {
            if (i + 1u < units.size() && units[i + 1u] >= 0xDC00u &&
                units[i + 1u] <= 0xDFFFu) {
                const std::uint32_t cp =
                    0x10000u +
                    ((static_cast<std::uint32_t>(u - 0xD800u) << 10) |
                     static_cast<std::uint32_t>(units[i + 1u] - 0xDC00u));
                append_utf8_codepoint(out, cp);
                ++i;
            } else {
                out.push_back('?');
            }
        } else if (u >= 0xDC00u && u <= 0xDFFFu) {
            out.push_back('?');
        } else {
            append_utf8_codepoint(out, u);
        }
    }
    return out;
}

std::uint32_t message_box_default_result_w(std::uint32_t type) noexcept {
    constexpr std::uint32_t kIdOk = 1u;
    constexpr std::uint32_t kIdCancel = 2u;
    constexpr std::uint32_t kIdAbort = 3u;
    constexpr std::uint32_t kIdRetry = 4u;
    constexpr std::uint32_t kIdIgnore = 5u;
    constexpr std::uint32_t kIdYes = 6u;
    constexpr std::uint32_t kIdNo = 7u;
    constexpr std::uint32_t kIdTryAgain = 10u;
    constexpr std::uint32_t kIdContinue = 11u;

    const std::uint32_t low = type & 0x0Fu;
    const std::uint32_t defbutton = (type >> 8) & 0x0Fu;
    std::uint32_t ids[3] = {kIdOk, 0u, 0u};
    std::size_t count = 1u;
    switch (low) {
        case 0x1u:
            ids[0] = kIdOk;
            ids[1] = kIdCancel;
            count = 2u;
            break;
        case 0x2u:
            ids[0] = kIdAbort;
            ids[1] = kIdRetry;
            ids[2] = kIdIgnore;
            count = 3u;
            break;
        case 0x3u:
            ids[0] = kIdYes;
            ids[1] = kIdNo;
            ids[2] = kIdCancel;
            count = 3u;
            break;
        case 0x4u:
            ids[0] = kIdYes;
            ids[1] = kIdNo;
            count = 2u;
            break;
        case 0x5u:
            ids[0] = kIdRetry;
            ids[1] = kIdCancel;
            count = 2u;
            break;
        case 0x6u:
            ids[0] = kIdCancel;
            ids[1] = kIdTryAgain;
            ids[2] = kIdContinue;
            count = 3u;
            break;
        default:
            break;
    }
    std::size_t index = 0u;
    if (defbutton != 0u) {
        index = defbutton < count ? static_cast<std::size_t>(defbutton)
                                  : count - 1u;
    }
    if (low == 0x4u) {
        // MB_YESNO defaults to IDNO (project contract: Enter / Esc / X all 7).
        index = 1u;
    }
    return ids[index];
}

}  // namespace

std::uint32_t MessageBoxW(ThreadCtx& thread, std::uint32_t hWnd,
                          std::uint32_t lpText, std::uint32_t lpCaption,
                          std::uint32_t uType) {
    (void)hWnd;
    constexpr std::uint32_t kIdOk = 1u;
    if (thread.process == nullptr) {
        return kIdOk;
    }
    SdlHost& host = thread.process->host();
    const std::string text_utf8 = read_guest_utf16_as_utf8(thread, lpText);
    const std::string caption_utf8 =
        read_guest_utf16_as_utf8(thread, lpCaption);
    if (!host.show_window_enabled()) {
        std::fprintf(stderr,
                     "[user32] MessageBoxW (hidden) uType=0x%08X "
                     "caption=\"%s\" text=\"%s\"\n",
                     uType, caption_utf8.c_str(), text_utf8.c_str());
        return message_box_default_result_w(uType);
    }
    const bool shown =
        host.show_simple_message_box(uType, caption_utf8, text_utf8);
    return shown ? kIdOk : message_box_default_result_w(uType);
}

std::uint32_t GetActiveWindow(ThreadCtx& thread) {
    (void)thread;
    return primary_window_hwnd();
}

std::uint32_t GetLastActivePopup(ThreadCtx& thread, std::uint32_t hWnd) {
    (void)thread;
    (void)hWnd;
    return primary_window_hwnd();
}

std::uint32_t GetProcessWindowStation(ThreadCtx& thread) {
    thread.last_error = kErrorInvalidHandle;
    return 0u;
}

std::uint32_t GetUserObjectInformationW(ThreadCtx& thread, std::uint32_t hObj,
                                        std::uint32_t nIndex,
                                        std::uint32_t pvInfo,
                                        std::uint32_t nLength,
                                        std::uint32_t lpnLengthNeeded) {
    (void)hObj;
    (void)nIndex;
    (void)pvInfo;
    (void)nLength;
    (void)lpnLengthNeeded;
    thread.last_error = kErrorInvalidHandle;
    return 0u;
}

}  // namespace age::runtime::win32::user32
