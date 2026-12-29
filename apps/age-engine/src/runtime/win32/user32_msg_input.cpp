// age-engine Win32 semantic layer: USER32.dll message queue, input, cursor,
// system metrics, rectangle helpers, dialogs and wsprintfA (30 slots).
//
// Portable C++20; no windows.h.  Guest memory is touched only through
// MemoryArena's checked rd*/wr* helpers.  Semantics follow the established
// emulator-lift user32 shims (apps/emulator-lift/src/win32-shim/
// user32_{window,input,menu,resource}.cpp) where the age-engine runtime has an
// equivalent facility:
//
//   * Message queues are per-ThreadCtx and guarded by one independent
//     std::mutex.  PeekMessageA's empty-queue fast path is O(1), allocates no
//     heap memory and uses a three-word POD filter (never std::function).
//     Filtering only selects which message is observed: non-matching messages
//     stay in FIFO order in the queue.  PM_REMOVE takes only the matched
//     message; PM_NOREMOVE leaves the queue intact.
//   * PostQuitMessage queues WM_QUIT(0x0012) with wParam = exit code; GetMessageA
//     writes the MSG and returns 0 for WM_QUIT, 1 for any other message.  Once
//     the SDL host has a real window (video_active), PeekMessageA/GetMessageA
//     pump SDL events into the queue and GetMessageA blocks with
//     SDL_WaitEventTimeout instead of returning -1.  Without an SDL window
//     (pure in-memory callers) an empty queue keeps returning -1.
//   * DispatchMessageA / SendMessageA invoke the target window's guest
//     WndProc(hwnd, msg, wparam, lparam) when it resolves through the
//     signature-checked host->guest bridge; otherwise they return the
//     deterministic DefWindowProcA default result.  CreateWindowExA /
//     DestroyWindow / ShowWindow / UpdateWindow send WM_CREATE / WM_DESTROY /
//     WM_SIZE / WM_PAINT through the same bridge (see user32_window.cpp).
//     TranslateMessage posts WM_CHAR / WM_SYSCHAR for the documented
//     virtual-key table using the shadow Shift / CapsLock state (plus live
//     SDL key state).
//   * Input is virtual state guarded by a second independent std::mutex:
//     cursor position (initial 0,0), cursor handle, ShowCursor display count,
//     and a 256-entry key table.  WM_KEYDOWN / WM_KEYUP and the SYS variants
//     posted through PostMessageA / PostThreadMessageA update the same key
//     table that GetAsyncKeyState and TranslateMessage observe in pure memory
//     mode.  With an SDL window active, GetAsyncKeyState / GetCursorPos /
//     SetCursorPos read and drive the live SDL host state instead.
//     ShowCursor / SetCursor mirror their state to the SDL cursor
//     (SDL_ShowCursor / SDL_HideCursor / SDL_SetCursor) once a visible SDL
//     window exists; without video or in hidden mode they are safe no-ops.
//   * GetSystemMetrics reports the fixed 1280x720 virtual screen and the
//     deterministic caption / frame / icon / cursor / menu / min metrics used
//     by the existing emulator-lift shim.  SystemParametersInfoA implements
//     SPI_GETSELECTIONFADE, SPI_SETSELECTIONFADE and
//     SPI_GETWINDOWSEXTENSION; other actions fail with FALSE (no silent
//     true-ish success).
//   * MessageBoxA in hidden mode (--present hidden) never blocks: it returns
//     IDOK without creating a dialog.  In window mode it reads the guest
//     caption/text (CP932), converts them to UTF-8 and calls
//     SDL_ShowSimpleMessageBox (returns IDOK; if SDL cannot show the box it
//     falls back to the deterministic default button for uType, with the
//     historical MB_YESNO -> IDNO contract).
//   * SetRect / SetRectEmpty write 16-byte guest RECTs.  ScreenToClient /
//     ClientToScreen validate a non-zero HWND and an 8-byte POINT; until a
//     window-state backend exists, the virtual primary window is full-screen at
//     client origin (0,0), so the conversion is the identity.
//   * LoadCursorA / LoadCursorFromFileA return the deterministic pseudo handle
//     0x00020002 without reading cursor resources.  GetParent / IsIconic /
//     IsDialogMessageA / GetForegroundWindow return 0 / FALSE; in particular
//     GetForegroundWindow stays 0 so no synthetic activation messages appear.
//   * wsprintfA is a cdecl variadic ANSI formatter.  Every variadic argument is
//     read as a 32-bit guest stack word through va_list; 64-bit length
//     modifiers consume two consecutive words.  It supports the documented
//     flags, width / precision (including '*'), h/hh/l/ll/I64/I32/w lengths and
//     %d %i %u %o %x %X %s %c %p %% conversions.  Output is written to the
//     guest lpOut buffer with a 1024-byte capacity (including the terminating
//     NUL), and the number of characters written (excluding NUL) is returned.

#include <array>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "user32_internal.h"
#include "kernel32_cp932.h"
#include "win32_shims.hpp"

namespace age::runtime {

// Definition of the forward-declared per-thread message queue in os_state.h.
struct MessageQueue {
    struct Message {
        std::uint32_t hwnd = 0;
        std::uint32_t message = 0;
        std::uint32_t wparam = 0;
        std::uint32_t lparam = 0;
        std::uint32_t time = 0;
        std::int32_t pt_x = 0;
        std::int32_t pt_y = 0;
    };
    std::deque<Message> messages;
};

}  // namespace age::runtime

namespace age::runtime::win32::user32 {
namespace {

// ---------------------------------------------------------------------------
// Win32 constants
// ---------------------------------------------------------------------------

constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorInvalidWindowHandle = 1400u;
constexpr std::uint32_t kErrorInvalidThreadId = 1444u;
constexpr std::uint32_t kMessageError = 0xFFFFFFFFu;

constexpr std::uint32_t kPmRemove = 0x0001u;

constexpr std::uint32_t kWmNull = 0x0000u;
constexpr std::uint32_t kWmCreate = 0x0001u;
constexpr std::uint32_t kWmSize = 0x0005u;
constexpr std::uint32_t kWmPaint = 0x000Fu;
constexpr std::uint32_t kWmClose = 0x0010u;
constexpr std::uint32_t kWmQuit = 0x0012u;
constexpr std::uint32_t kWmEraseBkgnd = 0x0014u;
constexpr std::uint32_t kWmSetCursor = 0x0020u;
constexpr std::uint32_t kWmGetMinMaxInfo = 0x0024u;
constexpr std::uint32_t kWmNcCreate = 0x0081u;
constexpr std::uint32_t kWmKeyDown = 0x0100u;
constexpr std::uint32_t kWmKeyUp = 0x0101u;
constexpr std::uint32_t kWmChar = 0x0102u;
constexpr std::uint32_t kWmSysKeyDown = 0x0104u;
constexpr std::uint32_t kWmSysKeyUp = 0x0105u;
constexpr std::uint32_t kWmSysChar = 0x0106u;
constexpr std::uint32_t kWmTimer = 0x0113u;
constexpr std::uint32_t kWmMouseMove = 0x0200u;
constexpr std::uint32_t kWmMouseButtonDown = 0x0201u;
constexpr std::uint32_t kWmMouseButtonUp = 0x0202u;
constexpr std::uint32_t kWmMouseButtonDblClk = 0x0203u;
constexpr std::uint32_t kWmMouseWheel = 0x020Au;

constexpr std::uint32_t kQsKey = 0x0001u;
constexpr std::uint32_t kQsMouseMove = 0x0002u;
constexpr std::uint32_t kQsMouseButton = 0x0004u;
constexpr std::uint32_t kQsPostMessage = 0x0008u;
constexpr std::uint32_t kQsTimer = 0x0010u;
constexpr std::uint32_t kQsPaint = 0x0020u;

constexpr std::uint32_t kVkShift = 0x10u;
constexpr std::uint32_t kVkCapital = 0x14u;
constexpr std::uint32_t kVkLShift = 0xA0u;
constexpr std::uint32_t kVkRShift = 0xA1u;

constexpr std::uint32_t kFakeCursor = 0x00020002u;

constexpr std::int32_t kScreenW = 1280;
constexpr std::int32_t kScreenH = 720;
constexpr std::int32_t kCaption = 19;
constexpr std::int32_t kFrameX = 3;
constexpr std::int32_t kFrameY = 3;
constexpr std::int32_t kMenu = 19;

constexpr std::size_t kMaxGuestStringBytes = 4096u;
constexpr std::size_t kWsprintfCapacity = 1024u;
constexpr std::int64_t kFormatClampLimit = 1024;

// ---------------------------------------------------------------------------
// Message-queue and input state
// ---------------------------------------------------------------------------

std::mutex g_msg_mutex;
std::unordered_map<const ThreadCtx*, std::unique_ptr<MessageQueue>> g_queues;

// Caller must hold g_msg_mutex.
MessageQueue* ensure_queue_locked(ThreadCtx& thread) {
    if (thread.message_queue != nullptr) {
        return thread.message_queue;
    }
    auto queue = std::make_unique<MessageQueue>();
    MessageQueue* raw = queue.get();
    // A new ThreadCtx may reuse the address of a destroyed one; replace any
    // stale entry so fresh threads always start with an empty queue.
    g_queues[&thread] = std::move(queue);
    thread.message_queue = raw;
    return raw;
}

std::uint32_t now_ms() noexcept {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    const auto millis =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(millis));
}

struct MsgFilter {
    std::uint32_t hwnd = 0;
    std::uint32_t min_msg = 0;
    std::uint32_t max_msg = 0;

    bool matches(const MessageQueue::Message& msg) const noexcept {
        if (hwnd != 0u && msg.hwnd != hwnd) {
            return false;
        }
        if (min_msg != 0u && msg.message < min_msg) {
            return false;
        }
        if (max_msg != 0u && msg.message > max_msg) {
            return false;
        }
        return true;
    }
};

// First matching message in FIFO order; non-matching messages are untouched.
bool take_message(ThreadCtx& thread, const MsgFilter& filter, bool remove,
                  MessageQueue::Message* out) {
    std::lock_guard<std::mutex> lock(g_msg_mutex);
    MessageQueue* queue = thread.message_queue;
    if (queue == nullptr || queue->messages.empty()) {
        return false;
    }
    for (auto it = queue->messages.begin(); it != queue->messages.end(); ++it) {
        if (!filter.matches(*it)) {
            continue;
        }
        *out = *it;
        if (remove) {
            queue->messages.erase(it);
        }
        return true;
    }
    return false;
}

void enqueue_message(ThreadCtx& thread, std::uint32_t hwnd,
                     std::uint32_t message, std::uint32_t wparam,
                     std::uint32_t lparam, std::int32_t pt_x = 0,
                     std::int32_t pt_y = 0) {
    MessageQueue::Message msg;
    msg.hwnd = hwnd;
    msg.message = message;
    msg.wparam = wparam;
    msg.lparam = lparam;
    msg.time = now_ms();
    msg.pt_x = pt_x;
    msg.pt_y = pt_y;
    std::lock_guard<std::mutex> lock(g_msg_mutex);
    ensure_queue_locked(thread)->messages.push_back(msg);
}

std::mutex g_input_mutex;

struct InputState {
    std::int32_t cursor_x = 0;
    std::int32_t cursor_y = 0;
    std::uint32_t cursor_handle = 0;
    std::int32_t show_count = 0;
    std::array<std::uint8_t, 256> key_down{};
    std::array<std::uint8_t, 256> key_pressed{};
};

InputState g_input;

void sync_key_state(std::uint32_t message, std::uint32_t wparam) {
    if (message != kWmKeyDown && message != kWmKeyUp &&
        message != kWmSysKeyDown && message != kWmSysKeyUp) {
        return;
    }
    const std::uint32_t vk = wparam & 0xFFu;
    std::lock_guard<std::mutex> lock(g_input_mutex);
    if (message == kWmKeyDown || message == kWmSysKeyDown) {
        g_input.key_down[vk] = 1;
        g_input.key_pressed[vk] = 1;
    } else {
        g_input.key_down[vk] = 0;
    }
}

// Move Win32-shaped messages produced by SdlHost::pump_events() into this
// thread's FIFO message queue.  Guest code is never invoked here.
void drain_host_messages(ThreadCtx& thread) {
    if (thread.process == nullptr) {
        return;
    }
    SdlHost& host = thread.process->host();
    HostMessage host_message;
    while (host.take_message(&host_message)) {
        if (host_message.message == kWmSize && host_message.hwnd != 0u) {
            const int client_w =
                static_cast<int>(host_message.lparam & 0xFFFFu);
            const int client_h =
                static_cast<int>((host_message.lparam >> 16) & 0xFFFFu);
            host_window_client_size_changed(host_message.hwnd, client_w,
                                            client_h);
        }
        enqueue_message(thread, host_message.hwnd, host_message.message,
                        host_message.wparam, host_message.lparam,
                        host_message.pt_x, host_message.pt_y);
    }
}

// ---------------------------------------------------------------------------
// Checked guest-memory helpers
// ---------------------------------------------------------------------------

bool write_guest_u32(ThreadCtx& thread, std::uint32_t address,
                     std::uint32_t value) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    return thread.process->memory().wr32(address, value);
}

bool write_guest_rect_raw(ThreadCtx& thread, std::uint32_t address,
                          std::uint32_t left, std::uint32_t top,
                          std::uint32_t right, std::uint32_t bottom) {
    if (address == 0u || address > 0xFFFFFFFFu - 15u) {
        return false;
    }
    return write_guest_u32(thread, address, left) &&
           write_guest_u32(thread, address + 4u, top) &&
           write_guest_u32(thread, address + 8u, right) &&
           write_guest_u32(thread, address + 12u, bottom);
}

bool write_guest_msg(ThreadCtx& thread, std::uint32_t address,
                     const MessageQueue::Message& msg) {
    if (address == 0u || address > 0xFFFFFFFFu - 27u) {
        return false;
    }
    return write_guest_u32(thread, address, msg.hwnd) &&
           write_guest_u32(thread, address + 4u, msg.message) &&
           write_guest_u32(thread, address + 8u, msg.wparam) &&
           write_guest_u32(thread, address + 12u, msg.lparam) &&
           write_guest_u32(thread, address + 16u, msg.time) &&
           write_guest_u32(thread, address + 20u,
                           static_cast<std::uint32_t>(msg.pt_x)) &&
           write_guest_u32(thread, address + 24u,
                           static_cast<std::uint32_t>(msg.pt_y));
}

bool read_guest_msg(ThreadCtx& thread, std::uint32_t address,
                    MessageQueue::Message* out) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 27u) {
        return false;
    }
    auto& memory = thread.process->memory();
    const auto hwnd = memory.rd32(address);
    const auto message = memory.rd32(address + 4u);
    const auto wparam = memory.rd32(address + 8u);
    const auto lparam = memory.rd32(address + 12u);
    const auto time = memory.rd32(address + 16u);
    const auto pt_x = memory.rd32(address + 20u);
    const auto pt_y = memory.rd32(address + 24u);
    if (!hwnd.has_value() || !message.has_value() || !wparam.has_value() ||
        !lparam.has_value() || !time.has_value() || !pt_x.has_value() ||
        !pt_y.has_value()) {
        return false;
    }
    out->hwnd = *hwnd;
    out->message = *message;
    out->wparam = *wparam;
    out->lparam = *lparam;
    out->time = *time;
    out->pt_x = static_cast<std::int32_t>(*pt_x);
    out->pt_y = static_cast<std::int32_t>(*pt_y);
    return true;
}

bool read_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                     std::string* out) {
    out->clear();
    if (address == 0u || thread.process == nullptr) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t limit =
        room < kMaxGuestStringBytes ? static_cast<std::size_t>(room)
                                    : kMaxGuestStringBytes;
    for (std::size_t offset = 0; offset < limit; ++offset) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(offset));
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
// Message helpers
// ---------------------------------------------------------------------------

std::uint32_t default_message_result(std::uint32_t message) noexcept {
    switch (message) {
        case kWmNcCreate:
        case kWmEraseBkgnd:
        case kWmSetCursor:
            return 1u;
        case kWmNull:
        case kWmCreate:
        case kWmPaint:
        case kWmClose:
        case kWmGetMinMaxInfo:
        default:
            return 0u;
    }
}

using WndProcFn = std::uint32_t (*)(std::uint32_t, std::uint32_t,
                                    std::uint32_t, std::uint32_t);

// Resolve a guest window procedure through the installed signature-checked
// host->guest callback bridge.  This is the same PE-image lookup contract as
// rt::resolve_fn<Fn>(ea) (same expected signature tag); shims do not reference
// the generated lookup_guest_fn symbol directly so pure COM guards can still
// link without the generated dispatch table.
WndProcFn resolve_window_proc(ThreadCtx& thread, std::uint32_t hwnd) {
    if (hwnd == 0u || thread.process == nullptr) {
        return nullptr;
    }
    const std::uint32_t proc = window_proc_for(hwnd);
    if (proc == 0u) {
        return nullptr;
    }
    const auto lookup = thread.process->guest_fn_lookup();
    if (lookup == nullptr) {
        return nullptr;
    }
    constexpr auto kSignature =
        dynamic_dispatch::fn_traits<
            std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t)>::signature;
    std::uintptr_t address = 0;
    const char* module = nullptr;
    const char* name = nullptr;
    if (!lookup(proc, kSignature, &address, &module, &name) ||
        address == 0u) {
        return nullptr;
    }
    return reinterpret_cast<WndProcFn>(address);
}

std::uint32_t call_guest_window_proc(ThreadCtx& thread, std::uint32_t hwnd,
                                     std::uint32_t message,
                                     std::uint32_t wparam,
                                     std::uint32_t lparam,
                                     std::uint32_t fallback) {
    if (message == kWmQuit) {
        return fallback;
    }
    WndProcFn proc = resolve_window_proc(thread, hwnd);
    if (proc == nullptr) {
        return fallback;
    }
    return proc(hwnd, message, wparam, lparam);
}

bool char_for_virtual_key(std::uint32_t vk, bool shift, bool caps,
                          char* out) noexcept {
    if (vk >= 'A' && vk <= 'Z') {
        *out = (shift != caps) ? static_cast<char>(vk)
                               : static_cast<char>(vk - 'A' + 'a');
        return true;
    }
    if (vk >= '0' && vk <= '9') {
        if (shift) {
            return false;
        }
        *out = static_cast<char>(vk);
        return true;
    }
    switch (vk) {
        case 0x08u: *out = '\b'; return true;  // VK_BACK
        case 0x09u: *out = '\t'; return true;  // VK_TAB
        case 0x0Du: *out = '\r'; return true;  // VK_RETURN
        case 0x20u: *out = ' '; return true;   // VK_SPACE
        case 0xBAu: *out = shift ? ':' : ';'; return true;   // VK_OEM_1
        case 0xBBu: *out = shift ? '+' : '='; return true;   // VK_OEM_PLUS
        case 0xBCu: *out = shift ? '<' : ','; return true;   // VK_OEM_COMMA
        case 0xBDu: *out = shift ? '_' : '-'; return true;   // VK_OEM_MINUS
        case 0xBEu: *out = shift ? '>' : '.'; return true;   // VK_OEM_PERIOD
        case 0xBFu: *out = shift ? '?' : '/'; return true;   // VK_OEM_2
        case 0xC0u: *out = shift ? '~' : '`'; return true;   // VK_OEM_3
        case 0xDBu: *out = shift ? '{' : '['; return true;   // VK_OEM_4
        case 0xDCu: *out = shift ? '|' : '\\'; return true;  // VK_OEM_5
        case 0xDDu: *out = shift ? '}' : ']'; return true;   // VK_OEM_6
        case 0xDEu: *out = shift ? '"' : '\''; return true;  // VK_OEM_7
        default:
            return false;
    }
}

std::uint32_t message_box_default_result(std::uint32_t type) noexcept {
    constexpr std::uint32_t kIdOk = 1;
    constexpr std::uint32_t kIdCancel = 2;
    constexpr std::uint32_t kIdAbort = 3;
    constexpr std::uint32_t kIdRetry = 4;
    constexpr std::uint32_t kIdIgnore = 5;
    constexpr std::uint32_t kIdYes = 6;
    constexpr std::uint32_t kIdNo = 7;
    constexpr std::uint32_t kIdTryAgain = 10;
    constexpr std::uint32_t kIdContinue = 11;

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

bool translate_point_virtual_window(ThreadCtx& thread, std::uint32_t hwnd,
                                    std::uint32_t lpPoint, bool to_screen) {
    if (hwnd == 0u) {
        thread.last_error = kErrorInvalidWindowHandle;
        return false;
    }
    if (thread.process == nullptr || lpPoint == 0u ||
        lpPoint > 0xFFFFFFFFu - 7u) {
        thread.last_error = kErrorInvalidParameter;
        return false;
    }
    auto& memory = thread.process->memory();
    const auto x = memory.rd32(lpPoint);
    const auto y = memory.rd32(lpPoint + 4u);
    if (!x.has_value() || !y.has_value()) {
        thread.last_error = kErrorInvalidParameter;
        return false;
    }
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;
    (void)window_origin_for(hwnd, &origin_x, &origin_y);
    const std::int32_t sx = static_cast<std::int32_t>(*x);
    const std::int32_t sy = static_cast<std::int32_t>(*y);
    const std::int32_t out_x = to_screen ? (sx + origin_x) : (sx - origin_x);
    const std::int32_t out_y = to_screen ? (sy + origin_y) : (sy - origin_y);
    if (!memory.wr32(lpPoint, static_cast<std::uint32_t>(out_x)) ||
        !memory.wr32(lpPoint + 4u, static_cast<std::uint32_t>(out_y))) {
        thread.last_error = kErrorInvalidParameter;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// wsprintfA formatting helpers
// ---------------------------------------------------------------------------

struct WsSpec {
    bool left = false;
    bool zero = false;
    bool plus = false;
    bool space = false;
    bool alt = false;
    int width = 0;
    int precision = -1;
    enum class Length { Default, HH, H, L, LL, I64, W };
    Length length = Length::Default;
    char conv = 0;
};

class WsOut {
public:
    void put(char ch) noexcept {
        if (len_ + 1u < kWsprintfCapacity) {
            buf_[len_] = ch;
            ++len_;
        }
    }
    void write(const char* data, std::size_t size) noexcept {
        for (std::size_t i = 0; i < size; ++i) {
            put(data[i]);
        }
    }
    std::size_t size() const noexcept { return len_; }
    const char* data() const noexcept { return buf_; }
    bool full() const noexcept { return len_ + 1u >= kWsprintfCapacity; }

private:
    char buf_[kWsprintfCapacity] = {};
    std::size_t len_ = 0;
};

int clamp_format_value(std::int64_t value) noexcept {
    if (value <= 0) {
        return 0;
    }
    if (value >= kFormatClampLimit) {
        return static_cast<int>(kFormatClampLimit);
    }
    return static_cast<int>(value);
}

void append_padded(WsOut& out, const char* body, std::size_t body_len,
                   const WsSpec& sp, bool numeric) noexcept {
    if (sp.width <= 0 || static_cast<std::size_t>(sp.width) <= body_len) {
        out.write(body, body_len);
        return;
    }
    const std::size_t pad =
        static_cast<std::size_t>(sp.width) - body_len;
    if (sp.left) {
        out.write(body, body_len);
        for (std::size_t i = 0; i < pad; ++i) {
            out.put(' ');
        }
    } else if (sp.zero && numeric && sp.precision < 0) {
        std::size_t prefix = 0;
        if (body_len > 0u &&
            (body[0] == '-' || body[0] == '+' || body[0] == ' ')) {
            prefix = 1u;
        } else if (body_len >= 2u && body[0] == '0' &&
                   (body[1] == 'x' || body[1] == 'X')) {
            prefix = 2u;
        }
        out.write(body, prefix);
        for (std::size_t i = 0; i < pad; ++i) {
            out.put('0');
        }
        out.write(body + prefix, body_len - prefix);
    } else {
        for (std::size_t i = 0; i < pad; ++i) {
            out.put(' ');
        }
        out.write(body, body_len);
    }
}

void format_number(WsOut& out, std::uint64_t magnitude, bool negative,
                   WsSpec& sp, bool is_signed) noexcept {
    const unsigned base =
        (sp.conv == 'o') ? 8u
                         : ((sp.conv == 'x' || sp.conv == 'X') ? 16u : 10u);
    const bool upper = (sp.conv == 'X');
    char digits[64] = {};
    std::size_t digit_count = 0;
    if (magnitude == 0u) {
        if (sp.precision != 0) {
            digits[digit_count++] = '0';
        }
    } else {
        const char* table = upper ? "0123456789ABCDEF" : "0123456789abcdef";
        std::uint64_t value = magnitude;
        while (value != 0u && digit_count < sizeof(digits)) {
            digits[digit_count++] =
                table[static_cast<std::size_t>(value % base)];
            value /= base;
        }
        for (std::size_t i = 0; i < digit_count / 2u; ++i) {
            const char tmp = digits[i];
            digits[i] = digits[digit_count - 1u - i];
            digits[digit_count - 1u - i] = tmp;
        }
    }
    std::size_t zero_count = 0;
    if (sp.precision > 0 &&
        static_cast<std::size_t>(sp.precision) > digit_count) {
        zero_count = static_cast<std::size_t>(sp.precision) - digit_count;
    }
    if (sp.alt && sp.conv == 'o') {
        if (digit_count == 0u) {
            if (zero_count == 0u) {
                zero_count = 1u;
            }
        } else if (digits[0] != '0' && zero_count == 0u) {
            zero_count = 1u;
        }
    }
    char prefix[3] = {};
    std::size_t prefix_len = 0;
    if (is_signed) {
        if (negative) {
            prefix[prefix_len++] = '-';
        } else if (sp.plus) {
            prefix[prefix_len++] = '+';
        } else if (sp.space) {
            prefix[prefix_len++] = ' ';
        }
    } else if (sp.alt && base == 16u && magnitude != 0u) {
        prefix[prefix_len++] = '0';
        prefix[prefix_len++] = upper ? 'X' : 'x';
    }
    char body[kWsprintfCapacity + 128u] = {};
    std::size_t body_len = 0;
    for (std::size_t i = 0; i < prefix_len; ++i) {
        body[body_len++] = prefix[i];
    }
    for (std::size_t i = 0; i < zero_count; ++i) {
        body[body_len++] = '0';
    }
    for (std::size_t i = 0; i < digit_count; ++i) {
        body[body_len++] = digits[i];
    }
    append_padded(out, body, body_len, sp, true);
}

}  // namespace

// ===========================================================================
// USER32 semantic implementations
// ===========================================================================

std::uint32_t dispatch_window_message(ThreadCtx& thread, std::uint32_t hwnd,
                                      std::uint32_t message,
                                      std::uint32_t wparam,
                                      std::uint32_t lparam,
                                      std::uint32_t fallback) {
    return call_guest_window_proc(thread, hwnd, message, wparam, lparam,
                                  fallback);
}

void enqueue_user32_message(ThreadCtx& thread, std::uint32_t hwnd,
                            std::uint32_t message, std::uint32_t wparam,
                            std::uint32_t lparam) {
    enqueue_message(thread, hwnd, message, wparam, lparam);
}

void pump_user32_host_events(ThreadCtx& thread) {
    if (thread.process == nullptr) {
        return;
    }
    SdlHost& host = thread.process->host();
    host.pump_events(0);
    drain_host_messages(thread);
}

std::uint32_t wsprintfA(ThreadCtx& thread, std::uint32_t lpOut,
                        std::uint32_t lpFmt, ...) {
    if (thread.process == nullptr || lpOut == 0u || lpFmt == 0u) {
        return 0u;
    }
    auto& memory = thread.process->memory();
    auto fmt_at = [&memory, lpFmt](std::uint64_t pos, char* out) -> bool {
        const std::uint64_t address =
            static_cast<std::uint64_t>(lpFmt) + pos;
        if (address > 0xFFFFFFFFull) {
            return false;
        }
        const auto value = memory.rd8(static_cast<std::uint32_t>(address));
        if (!value.has_value()) {
            return false;
        }
        *out = static_cast<char>(*value);
        return true;
    };

    va_list ap;
    va_start(ap, lpFmt);
    WsOut out;
    std::uint64_t pos = 0;
    while (!out.full()) {
        char c = '\0';
        if (!fmt_at(pos, &c) || c == '\0') {
            break;
        }
        ++pos;
        if (c != '%') {
            out.put(c);
            continue;
        }
        if (!fmt_at(pos, &c) || c == '\0') {
            break;
        }
        if (c == '%') {
            ++pos;
            out.put('%');
            continue;
        }
        WsSpec sp;
        while (fmt_at(pos, &c)) {
            if (c == '-') {
                sp.left = true;
            } else if (c == '0') {
                sp.zero = true;
            } else if (c == '+') {
                sp.plus = true;
            } else if (c == ' ') {
                sp.space = true;
            } else if (c == '#') {
                sp.alt = true;
            } else {
                break;
            }
            ++pos;
        }
        if (fmt_at(pos, &c) && c == '*') {
            ++pos;
            const std::int32_t width =
                static_cast<std::int32_t>(va_arg(ap, std::uint32_t));
            if (width < 0) {
                sp.left = true;
                sp.width = clamp_format_value(-static_cast<std::int64_t>(width));
            } else {
                sp.width = clamp_format_value(width);
            }
        } else {
            while (fmt_at(pos, &c) && c >= '0' && c <= '9') {
                sp.width = clamp_format_value(
                    static_cast<std::int64_t>(sp.width) * 10 +
                    static_cast<int>(c - '0'));
                ++pos;
            }
        }
        if (fmt_at(pos, &c) && c == '.') {
            ++pos;
            if (fmt_at(pos, &c) && c == '*') {
                ++pos;
                const std::int32_t precision =
                    static_cast<std::int32_t>(va_arg(ap, std::uint32_t));
                sp.precision = precision < 0
                                   ? -1
                                   : clamp_format_value(precision);
            } else {
                sp.precision = 0;
                while (fmt_at(pos, &c) && c >= '0' && c <= '9') {
                    sp.precision = clamp_format_value(
                        static_cast<std::int64_t>(sp.precision) * 10 +
                        static_cast<int>(c - '0'));
                    ++pos;
                }
            }
        }
        if (fmt_at(pos, &c)) {
            if (c == 'h') {
                ++pos;
                if (fmt_at(pos, &c) && c == 'h') {
                    sp.length = WsSpec::Length::HH;
                    ++pos;
                } else {
                    sp.length = WsSpec::Length::H;
                }
            } else if (c == 'l') {
                ++pos;
                if (fmt_at(pos, &c) && c == 'l') {
                    sp.length = WsSpec::Length::LL;
                    ++pos;
                } else {
                    sp.length = WsSpec::Length::L;
                }
            } else if (c == 'w') {
                sp.length = WsSpec::Length::W;
                ++pos;
            } else if (c == 'I') {
                char c2 = '\0';
                char c3 = '\0';
                if (fmt_at(pos + 1u, &c2) && c2 == '6' &&
                    fmt_at(pos + 2u, &c3) && c3 == '4') {
                    sp.length = WsSpec::Length::I64;
                    pos += 3u;
                } else if (fmt_at(pos + 1u, &c2) && c2 == '3' &&
                           fmt_at(pos + 2u, &c3) && c3 == '2') {
                    sp.length = WsSpec::Length::L;
                    pos += 3u;
                } else {
                    ++pos;
                }
            }
        }
        if (!fmt_at(pos, &c) || c == '\0') {
            break;
        }
        ++pos;
        sp.conv = c;
        const bool is64 = sp.length == WsSpec::Length::LL ||
                          sp.length == WsSpec::Length::I64;
        switch (sp.conv) {
            case 'd':
            case 'i': {
                std::int64_t value = 0;
                if (is64) {
                    const std::uint64_t lo = va_arg(ap, std::uint32_t);
                    const std::uint64_t hi = va_arg(ap, std::uint32_t);
                    value = static_cast<std::int64_t>(lo | (hi << 32));
                } else {
                    const std::uint32_t raw = va_arg(ap, std::uint32_t);
                    if (sp.length == WsSpec::Length::H) {
                        value = static_cast<std::int16_t>(raw & 0xFFFFu);
                    } else if (sp.length == WsSpec::Length::HH) {
                        value = static_cast<std::int8_t>(raw & 0xFFu);
                    } else {
                        value = static_cast<std::int32_t>(raw);
                    }
                }
                const bool negative = value < 0;
                const std::uint64_t magnitude =
                    negative ? (0ull - static_cast<std::uint64_t>(value))
                             : static_cast<std::uint64_t>(value);
                format_number(out, magnitude, negative, sp, true);
                break;
            }
            case 'u':
            case 'o':
            case 'x':
            case 'X': {
                std::uint64_t value = 0;
                if (is64) {
                    const std::uint64_t lo = va_arg(ap, std::uint32_t);
                    const std::uint64_t hi = va_arg(ap, std::uint32_t);
                    value = lo | (hi << 32);
                } else {
                    const std::uint32_t raw = va_arg(ap, std::uint32_t);
                    if (sp.length == WsSpec::Length::H) {
                        value = raw & 0xFFFFu;
                    } else if (sp.length == WsSpec::Length::HH) {
                        value = raw & 0xFFu;
                    } else {
                        value = raw;
                    }
                }
                format_number(out, value, false, sp, false);
                break;
            }
            case 'p': {
                const std::uint32_t raw = va_arg(ap, std::uint32_t);
                WsSpec ptr_spec = sp;
                ptr_spec.conv = 'X';
                ptr_spec.zero = true;
                ptr_spec.left = false;
                if (ptr_spec.width < 8) {
                    ptr_spec.width = 8;
                }
                ptr_spec.precision = -1;
                format_number(out, raw, false, ptr_spec, false);
                break;
            }
            case 'c':
            case 'C': {
                const std::uint32_t raw = va_arg(ap, std::uint32_t);
                const char ch = static_cast<char>(raw & 0xFFu);
                append_padded(out, &ch, 1u, sp, false);
                break;
            }
            case 's':
            case 'S': {
                const std::uint32_t ea = va_arg(ap, std::uint32_t);
                char tmp[kWsprintfCapacity] = {};
                std::size_t len = 0;
                if (ea == 0u) {
                    static constexpr char kNull[] = "(null)";
                    for (std::size_t i = 0; i < sizeof(kNull) - 1u; ++i) {
                        tmp[len++] = kNull[i];
                    }
                } else {
                    std::size_t max_len = kWsprintfCapacity - 1u;
                    if (sp.precision >= 0 &&
                        static_cast<std::size_t>(sp.precision) < max_len) {
                        max_len = static_cast<std::size_t>(sp.precision);
                    }
                    for (std::size_t i = 0; i < max_len; ++i) {
                        const std::uint64_t address =
                            static_cast<std::uint64_t>(ea) + i;
                        if (address > 0xFFFFFFFFull) {
                            break;
                        }
                        const auto byte =
                            memory.rd8(static_cast<std::uint32_t>(address));
                        if (!byte.has_value() || *byte == 0u) {
                            break;
                        }
                        tmp[len++] = static_cast<char>(*byte);
                    }
                }
                append_padded(out, tmp, len, sp, false);
                break;
            }
            case '%': {
                out.put('%');
                break;
            }
            default: {
                out.put('%');
                out.put(sp.conv);
                break;
            }
        }
    }
    va_end(ap);

    const std::uint64_t out_end =
        static_cast<std::uint64_t>(lpOut) +
        static_cast<std::uint64_t>(out.size()) + 1u;
    if (out_end > (std::uint64_t{1} << 32)) {
        return 0u;
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (!memory.wr8(lpOut + static_cast<std::uint32_t>(i),
                        static_cast<std::uint8_t>(out.data()[i]))) {
            return 0u;
        }
    }
    if (!memory.wr8(lpOut + static_cast<std::uint32_t>(out.size()), 0u)) {
        return 0u;
    }
    return static_cast<std::uint32_t>(out.size());
}

// ===========================================================================
// Message queue
// ===========================================================================

std::uint32_t PeekMessageA(ThreadCtx& thread, std::uint32_t lpMsg,
                           std::uint32_t hWnd,
                           std::uint32_t wMsgFilterMin,
                           std::uint32_t wMsgFilterMax,
                           std::uint32_t wRemoveMsg) {
    if (lpMsg == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (thread.process != nullptr) {
        SdlHost& host = thread.process->host();
        host.pump_events(0);
        drain_host_messages(thread);
        pump_user32_timers(thread);
    }
    const MsgFilter filter{hWnd, wMsgFilterMin, wMsgFilterMax};
    const bool remove = (wRemoveMsg & kPmRemove) != 0u;
    MessageQueue::Message msg;
    if (!take_message(thread, filter, remove, &msg)) {
        return 0u;
    }
    if (!write_guest_msg(thread, lpMsg, msg)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GetMessageA(ThreadCtx& thread, std::uint32_t lpMsg,
                          std::uint32_t hWnd, std::uint32_t wMsgFilterMin,
                          std::uint32_t wMsgFilterMax) {
    if (lpMsg == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return kMessageError;
    }
    const MsgFilter filter{hWnd, wMsgFilterMin, wMsgFilterMax};
    MessageQueue::Message msg;
    if (thread.process != nullptr) {
        SdlHost& host = thread.process->host();
        bool have_message = false;
        for (;;) {
            host.pump_events(0);
            drain_host_messages(thread);
            pump_user32_timers(thread);
            if (take_message(thread, filter, true, &msg)) {
                have_message = true;
                break;
            }
            if (!host.video_active()) {
                // Pure in-memory mode: no SDL event source exists, so keep
                // the historical empty-queue return (-1, never fabricate
                // WM_QUIT).
                return kMessageError;
            }
            host.pump_events(50);
            drain_host_messages(thread);
            pump_user32_timers(thread);
            if (take_message(thread, filter, true, &msg)) {
                have_message = true;
                break;
            }
        }
        if (!have_message) {
            return kMessageError;
        }
    } else if (!take_message(thread, filter, true, &msg)) {
        return kMessageError;
    }
    if (!write_guest_msg(thread, lpMsg, msg)) {
        thread.last_error = kErrorInvalidParameter;
        return kMessageError;
    }
    return msg.message == kWmQuit ? 0u : 1u;
}

std::uint32_t TranslateMessage(ThreadCtx& thread, std::uint32_t lpMsg) {
    MessageQueue::Message msg;
    if (!read_guest_msg(thread, lpMsg, &msg)) {
        return 0u;
    }
    const bool is_down =
        msg.message == kWmKeyDown || msg.message == kWmSysKeyDown;
    if (!is_down && msg.message != kWmKeyUp &&
        msg.message != kWmSysKeyUp) {
        return 0u;
    }
    if (is_down) {
        bool shift = false;
        bool caps = false;
        {
            std::lock_guard<std::mutex> lock(g_input_mutex);
            shift = g_input.key_down[kVkShift] != 0u ||
                    g_input.key_down[kVkLShift] != 0u ||
                    g_input.key_down[kVkRShift] != 0u;
            caps = g_input.key_down[kVkCapital] != 0u;
        }
        if (thread.process != nullptr) {
            const SdlHost& host = thread.process->host();
            shift = shift || host.is_key_down(kVkShift) ||
                    host.is_key_down(kVkLShift) ||
                    host.is_key_down(kVkRShift);
            caps = caps || host.is_key_down(kVkCapital);
        }
        char ch = 0;
        if (char_for_virtual_key(msg.wparam & 0xFFu, shift, caps, &ch)) {
            const std::uint32_t out_message =
                msg.message == kWmSysKeyDown ? kWmSysChar : kWmChar;
            enqueue_message(
                thread, msg.hwnd, out_message,
                static_cast<std::uint32_t>(static_cast<unsigned char>(ch)),
                msg.lparam, msg.pt_x, msg.pt_y);
        }
    }
    return 1u;
}

std::uint32_t DispatchMessageA(ThreadCtx& thread, std::uint32_t lpMsg) {
    MessageQueue::Message msg;
    if (!read_guest_msg(thread, lpMsg, &msg)) {
        return 0u;
    }
    return call_guest_window_proc(thread, msg.hwnd, msg.message, msg.wparam,
                                  msg.lparam,
                                  default_message_result(msg.message));
}

std::uint32_t PostMessageA(ThreadCtx& thread, std::uint32_t hWnd,
                           std::uint32_t Msg, std::uint32_t wParam,
                           std::uint32_t lParam) {
    if (thread.process == nullptr) {
        return 0u;
    }
    sync_key_state(Msg, wParam);
    enqueue_message(thread, hWnd, Msg, wParam, lParam);
    return 1u;
}

std::uint32_t PostThreadMessageA(ThreadCtx& thread, std::uint32_t idThread,
                                 std::uint32_t Msg, std::uint32_t wParam,
                                 std::uint32_t lParam) {
    if (thread.process == nullptr) {
        return 0u;
    }
    const std::uint32_t current =
        thread.thread_id != 0u ? thread.thread_id : 1u;
    if (idThread != current) {
        thread.last_error = kErrorInvalidThreadId;
        return 0u;
    }
    sync_key_state(Msg, wParam);
    enqueue_message(thread, 0u, Msg, wParam, lParam);
    return 1u;
}

std::uint32_t PostQuitMessage(ThreadCtx& thread, std::uint32_t nExitCode) {
    if (thread.process != nullptr) {
        enqueue_message(thread, 0u, kWmQuit, nExitCode, 0u);
    }
    return 0u;
}

std::uint32_t SendMessageA(ThreadCtx& thread, std::uint32_t hWnd,
                           std::uint32_t Msg, std::uint32_t wParam,
                           std::uint32_t lParam) {
    return call_guest_window_proc(thread, hWnd, Msg, wParam, lParam,
                                  default_message_result(Msg));
}

std::uint32_t DefWindowProcA(ThreadCtx& thread, std::uint32_t hWnd,
                             std::uint32_t Msg, std::uint32_t wParam,
                             std::uint32_t lParam) {
    (void)thread;
    (void)hWnd;
    (void)wParam;
    (void)lParam;
    return default_message_result(Msg);
}

std::uint32_t GetQueueStatus(ThreadCtx& thread, std::uint32_t flags) {
    if (thread.process != nullptr) {
        pump_user32_timers(thread);
    }
    std::uint32_t status = 0u;
    {
        std::lock_guard<std::mutex> lock(g_msg_mutex);
        MessageQueue* queue = thread.message_queue;
        if (queue != nullptr && !queue->messages.empty()) {
            for (const auto& msg : queue->messages) {
                status |= kQsPostMessage;
                if (msg.message == kWmTimer) {
                    status |= kQsTimer;
                } else if (msg.message == kWmPaint) {
                    status |= kQsPaint;
                } else if (msg.message == kWmMouseMove) {
                    status |= kQsMouseMove;
                } else if (msg.message == kWmMouseButtonDown ||
                           msg.message == kWmMouseButtonUp ||
                           msg.message == kWmMouseButtonDblClk ||
                           msg.message == kWmMouseWheel) {
                    status |= kQsMouseButton;
                } else if (msg.message == kWmKeyDown ||
                           msg.message == kWmKeyUp ||
                           msg.message == kWmChar ||
                           msg.message == kWmSysKeyDown ||
                           msg.message == kWmSysKeyUp ||
                           msg.message == kWmSysChar) {
                    status |= kQsKey;
                }
            }
        }
    }
    return (status & flags) << 16;
}

std::uint32_t RegisterWindowMessageA(ThreadCtx& thread,
                                     std::uint32_t lpString) {
    std::string name;
    (void)read_guest_ansi(thread, lpString, &name);
    std::uint32_t hash = 2166136261u;
    for (const char c : name) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    return 0xC000u + (hash & 0x0FFFu);
}

std::uint32_t IsDialogMessageA(ThreadCtx& thread, std::uint32_t hDlg,
                               std::uint32_t lpMsg) {
    (void)thread;
    (void)hDlg;
    (void)lpMsg;
    return 0u;
}

// ===========================================================================
// Input, cursor and keyboard state
// ===========================================================================

std::uint32_t GetCursorPos(ThreadCtx& thread, std::uint32_t lpPoint) {
    if (thread.process == nullptr || lpPoint == 0u ||
        lpPoint > 0xFFFFFFFFu - 7u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::int32_t x = 0;
    std::int32_t y = 0;
    bool have_host_pos = false;
    if (thread.process != nullptr &&
        thread.process->host().show_window_enabled()) {
        have_host_pos = thread.process->host().get_cursor_pos(&x, &y);
    }
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        if (have_host_pos) {
            g_input.cursor_x = x;
            g_input.cursor_y = y;
        } else {
            x = g_input.cursor_x;
            y = g_input.cursor_y;
        }
    }
    if (!write_guest_u32(thread, lpPoint, static_cast<std::uint32_t>(x)) ||
        !write_guest_u32(thread, lpPoint + 4u,
                         static_cast<std::uint32_t>(y))) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t SetCursorPos(ThreadCtx& thread, std::uint32_t x,
                           std::uint32_t y) {
    const std::int32_t sx = static_cast<std::int32_t>(x);
    const std::int32_t sy = static_cast<std::int32_t>(y);
    if (thread.process != nullptr &&
        thread.process->host().show_window_enabled() &&
        thread.process->host().video_active()) {
        if (!thread.process->host().set_cursor_pos(sx, sy)) {
            return 0u;
        }
    }
    std::lock_guard<std::mutex> lock(g_input_mutex);
    g_input.cursor_x = sx;
    g_input.cursor_y = sy;
    return 1u;
}

std::uint32_t ShowCursor(ThreadCtx& thread, std::uint32_t bShow) {
    std::int32_t count = 0;
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        g_input.show_count += (bShow != 0u) ? 1 : -1;
        count = g_input.show_count;
    }
    if (thread.process != nullptr) {
        thread.process->host().set_cursor_visible(count >= 0);
    }
    return static_cast<std::uint32_t>(count);
}

std::uint32_t SetCursor(ThreadCtx& thread, std::uint32_t hCursor) {
    std::uint32_t old = 0;
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        old = g_input.cursor_handle;
        g_input.cursor_handle = hCursor;
    }
    if (thread.process != nullptr) {
        thread.process->host().set_cursor_shape(hCursor);
    }
    return old;
}

std::uint32_t LoadCursorA(ThreadCtx& thread, std::uint32_t hInstance,
                          std::uint32_t lpCursorName) {
    (void)thread;
    (void)hInstance;
    (void)lpCursorName;
    return kFakeCursor;
}

std::uint32_t LoadCursorFromFileA(ThreadCtx& thread, std::uint32_t lpFileName) {
    (void)thread;
    if (lpFileName == 0u) {
        return 0u;
    }
    return kFakeCursor;
}

std::uint32_t GetAsyncKeyState(ThreadCtx& thread, std::uint32_t vKey) {
    const std::uint32_t vk = vKey & 0xFFu;
    std::uint32_t host_result = 0u;
    if (thread.process != nullptr &&
        thread.process->host().video_active()) {
        SdlHost& host = thread.process->host();
        host.pump_events(0);
        drain_host_messages(thread);
        host_result = host.async_key_state(vk);
    }
    std::uint32_t result = host_result;
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        if (g_input.key_down[vk] != 0u) {
            result |= 0x8000u;
        }
        if (g_input.key_pressed[vk] != 0u) {
            result |= 0x0001u;
            g_input.key_pressed[vk] = 0u;
        }
    }
    return result;
}

// ===========================================================================
// System metrics, system parameters, dialog boxes
// ===========================================================================

std::uint32_t GetSystemMetrics(ThreadCtx& thread, std::uint32_t nIndex) {
    (void)thread;
    switch (nIndex) {
        case 0u: return static_cast<std::uint32_t>(kScreenW);
        case 1u: return static_cast<std::uint32_t>(kScreenH);
        case 2u: return 17u;  // SM_CXVSCROLL
        case 3u: return 17u;  // SM_CYHSCROLL
        case 4u: return static_cast<std::uint32_t>(kCaption);
        case 5u: return 1u;   // SM_CXBORDER
        case 6u: return 1u;   // SM_CYBORDER
        case 7u: return static_cast<std::uint32_t>(kFrameX);
        case 8u: return static_cast<std::uint32_t>(kFrameY);
        case 9u: return 17u;  // SM_CYVTHUMB
        case 10u: return 17u; // SM_CXHTHUMB
        case 11u: return 32u; // SM_CXICON
        case 12u: return 32u; // SM_CYICON
        case 13u: return 32u; // SM_CXCURSOR
        case 14u: return 32u; // SM_CYCURSOR
        case 15u: return static_cast<std::uint32_t>(kMenu);
        case 23u: return 0u;  // SM_SWAPBUTTON
        case 28u: return 112u; // SM_CXMIN
        case 29u: return 27u;  // SM_CYMIN
        default: return 0u;
    }
}

std::uint32_t SystemParametersInfoA(ThreadCtx& thread,
                                    std::uint32_t uiAction,
                                    std::uint32_t uiParam,
                                    std::uint32_t pvParam,
                                    std::uint32_t fWinIni) {
    (void)uiParam;
    (void)fWinIni;
    switch (uiAction) {
        case 0x1014u:  // SPI_GETSELECTIONFADE
            if (!write_guest_u32(thread, pvParam, 0u)) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            return 1u;
        case 0x1015u:  // SPI_SETSELECTIONFADE
            return 1u;
        case 0x005Cu:  // SPI_GETWINDOWSEXTENSION (NT family: not supported)
        default:
            return 0u;
    }
}

std::uint32_t MessageBoxA(ThreadCtx& thread, std::uint32_t hWnd,
                          std::uint32_t lpText, std::uint32_t lpCaption,
                          std::uint32_t uType) {
    (void)hWnd;
    constexpr std::uint32_t kIdOk = 1;
    if (thread.process == nullptr) {
        return kIdOk;
    }
    SdlHost& host = thread.process->host();
    std::string text;
    std::string caption;
    (void)read_guest_ansi(thread, lpText, &text);
    (void)read_guest_ansi(thread, lpCaption, &caption);
    const std::string caption_utf8 = kernel32::cp932_text_to_utf8(caption);
    const std::string text_utf8 = kernel32::cp932_text_to_utf8(text);
    if (!host.show_window_enabled()) {
        // Hidden / automation mode: log the message and return the win32
        // default button for uType (e.g. MB_YESNO -> IDNO) without blocking.
        std::fprintf(stderr,
                     "[user32] MessageBoxA (hidden) uType=0x%08X caption=\"%s\" "
                     "text=\"%s\"\n",
                     uType, caption_utf8.c_str(), text_utf8.c_str());
        return message_box_default_result(uType);
    }
    const bool shown =
        host.show_simple_message_box(uType, caption_utf8, text_utf8);
    return shown ? kIdOk : message_box_default_result(uType);
}

// ===========================================================================
// Rectangle and coordinate helpers
// ===========================================================================

std::uint32_t SetRect(ThreadCtx& thread, std::uint32_t lprc,
                      std::uint32_t xLeft, std::uint32_t yTop,
                      std::uint32_t xRight, std::uint32_t yBottom) {
    if (!write_guest_rect_raw(thread, lprc, xLeft, yTop, xRight, yBottom)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t SetRectEmpty(ThreadCtx& thread, std::uint32_t lprc) {
    if (!write_guest_rect_raw(thread, lprc, 0u, 0u, 0u, 0u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t ScreenToClient(ThreadCtx& thread, std::uint32_t hWnd,
                             std::uint32_t lpPoint) {
    return translate_point_virtual_window(thread, hWnd, lpPoint, false) ? 1u
                                                                        : 0u;
}

std::uint32_t ClientToScreen(ThreadCtx& thread, std::uint32_t hWnd,
                             std::uint32_t lpPoint) {
    return translate_point_virtual_window(thread, hWnd, lpPoint, true) ? 1u
                                                                       : 0u;
}

// ===========================================================================
// Trivial window-state queries
// ===========================================================================

std::uint32_t GetForegroundWindow(ThreadCtx& thread) {
    (void)thread;
    return 0u;
}

std::uint32_t IsIconic(ThreadCtx& thread, std::uint32_t hWnd) {
    (void)thread;
    (void)hWnd;
    return 0u;
}

std::uint32_t GetParent(ThreadCtx& thread, std::uint32_t hWnd) {
    (void)thread;
    (void)hWnd;
    return 0u;
}

}  // namespace age::runtime::win32::user32
