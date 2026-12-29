// Minimal SDL3 host implementation for the age-engine runtime.
//
// All SDL calls live in this translation unit.  The host creates a real SDL
// window even when show_window_enabled() is false: the window is created with
// SDL_WINDOW_HIDDEN and show_window() deliberately skips SDL_ShowWindow() so
// the GPU/rendering environment still exists while the window stays hidden.

#include "sdl_host.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "host/gpu_raster.h"

namespace age::runtime {
namespace {

// Win32 constants (no windows.h in this portable build).
constexpr std::uint32_t kWmMove = 0x0003u;
constexpr std::uint32_t kWmSize = 0x0005u;
constexpr std::uint32_t kWmActivate = 0x0006u;
constexpr std::uint32_t kWmSetFocus = 0x0007u;
constexpr std::uint32_t kWmKillFocus = 0x0008u;
constexpr std::uint32_t kWmClose = 0x0010u;
constexpr std::uint32_t kWmQuit = 0x0012u;
constexpr std::uint32_t kWmKeyDown = 0x0100u;
constexpr std::uint32_t kWmKeyUp = 0x0101u;
constexpr std::uint32_t kWmChar = 0x0102u;
constexpr std::uint32_t kWmSysKeyDown = 0x0104u;
constexpr std::uint32_t kWmSysKeyUp = 0x0105u;
constexpr std::uint32_t kWmMouseMove = 0x0200u;
constexpr std::uint32_t kWmLButtonDown = 0x0201u;
constexpr std::uint32_t kWmLButtonUp = 0x0202u;
constexpr std::uint32_t kWmRButtonDown = 0x0204u;
constexpr std::uint32_t kWmRButtonUp = 0x0205u;
constexpr std::uint32_t kWmMButtonDown = 0x0207u;
constexpr std::uint32_t kWmMButtonUp = 0x0208u;
constexpr std::uint32_t kWmMouseWheel = 0x020Au;
constexpr std::uint32_t kWmMouseHWheel = 0x020Eu;

constexpr std::uint32_t kWsCaption = 0x00C00000u;
constexpr std::uint32_t kWsPopup = 0x80000000u;
constexpr std::uint32_t kWsVisible = 0x10000000u;
constexpr std::uint32_t kWsThickFrame = 0x00040000u;

constexpr std::uint32_t kSwHide = 0u;
constexpr std::uint32_t kSwShowMinimized = 2u;
constexpr std::uint32_t kSwShowMaximized = 3u;
constexpr std::uint32_t kSwMinimize = 6u;
constexpr std::uint32_t kSwShowMinNoActive = 7u;
constexpr std::uint32_t kSwRestore = 9u;
constexpr std::uint32_t kSwMaximize = 11u;

std::uint32_t vk_from_sdl_key(SDL_Keycode key) noexcept {
    if (key >= SDLK_A && key <= SDLK_Z) {
        return 0x41u + static_cast<std::uint32_t>(key - SDLK_A);
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        return 0x30u + static_cast<std::uint32_t>(key - SDLK_0);
    }
    if (key >= SDLK_F1 && key <= SDLK_F12) {
        return 0x70u + static_cast<std::uint32_t>(key - SDLK_F1);
    }
    if (key >= SDLK_F13 && key <= SDLK_F24) {
        return 0x7Cu + static_cast<std::uint32_t>(key - SDLK_F13);
    }
    switch (key) {
        case SDLK_ESCAPE: return 0x1Bu;
        case SDLK_RETURN:
        case SDLK_RETURN2:
        case SDLK_KP_ENTER: return 0x0Du;
        case SDLK_TAB: return 0x09u;
        case SDLK_BACKSPACE: return 0x08u;
        case SDLK_SPACE: return 0x20u;
        case SDLK_LEFT: return 0x25u;
        case SDLK_UP: return 0x26u;
        case SDLK_RIGHT: return 0x27u;
        case SDLK_DOWN: return 0x28u;
        case SDLK_INSERT: return 0x2Du;
        case SDLK_DELETE: return 0x2Eu;
        case SDLK_HOME: return 0x24u;
        case SDLK_END: return 0x23u;
        case SDLK_PAGEUP: return 0x21u;
        case SDLK_PAGEDOWN: return 0x22u;
        case SDLK_LSHIFT:
        case SDLK_RSHIFT: return 0x10u;
        case SDLK_LCTRL:
        case SDLK_RCTRL: return 0x11u;
        case SDLK_LALT:
        case SDLK_RALT: return 0x12u;
        case SDLK_CAPSLOCK: return 0x14u;
        case SDLK_NUMLOCKCLEAR: return 0x90u;
        case SDLK_SCROLLLOCK: return 0x91u;
        case SDLK_PRINTSCREEN: return 0x2Cu;
        case SDLK_PAUSE: return 0x13u;
        case SDLK_MENU: return 0x5Du;
        case SDLK_SEMICOLON: return 0xBAu;
        case SDLK_EQUALS: return 0xBBu;
        case SDLK_COMMA: return 0xBCu;
        case SDLK_MINUS: return 0xBDu;
        case SDLK_PERIOD: return 0xBEu;
        case SDLK_SLASH: return 0xBFu;
        case SDLK_GRAVE: return 0xC0u;
        case SDLK_LEFTBRACKET: return 0xDBu;
        case SDLK_BACKSLASH: return 0xDCu;
        case SDLK_RIGHTBRACKET: return 0xDDu;
        case SDLK_APOSTROPHE: return 0xDEu;
        case SDLK_KP_0: return 0x60u;
        case SDLK_KP_1: return 0x61u;
        case SDLK_KP_2: return 0x62u;
        case SDLK_KP_3: return 0x63u;
        case SDLK_KP_4: return 0x64u;
        case SDLK_KP_5: return 0x65u;
        case SDLK_KP_6: return 0x66u;
        case SDLK_KP_7: return 0x67u;
        case SDLK_KP_8: return 0x68u;
        case SDLK_KP_9: return 0x69u;
        case SDLK_KP_MULTIPLY: return 0x6Au;
        case SDLK_KP_PLUS: return 0x6Bu;
        case SDLK_KP_MINUS: return 0x6Du;
        case SDLK_KP_PERIOD: return 0x6Eu;
        case SDLK_KP_DIVIDE: return 0x6Fu;
        default: return 0u;
    }
}

bool is_extended_key(SDL_Keycode key) noexcept {
    switch (key) {
        case SDLK_LEFT:
        case SDLK_UP:
        case SDLK_RIGHT:
        case SDLK_DOWN:
        case SDLK_INSERT:
        case SDLK_DELETE:
        case SDLK_HOME:
        case SDLK_END:
        case SDLK_PAGEUP:
        case SDLK_PAGEDOWN:
        case SDLK_RCTRL:
        case SDLK_RALT:
        case SDLK_KP_ENTER:
        case SDLK_KP_DIVIDE:
        case SDLK_MENU:
            return true;
        default:
            return false;
    }
}

std::uint32_t pack_xy(int x, int y) noexcept {
    const int cx = std::clamp(x, -32768, 32767);
    const int cy = std::clamp(y, -32768, 32767);
    return (static_cast<std::uint32_t>(static_cast<std::uint16_t>(
                static_cast<std::int16_t>(cx))) &
            0xFFFFu) |
           ((static_cast<std::uint32_t>(static_cast<std::uint16_t>(
                 static_cast<std::int16_t>(cy)))) << 16);
}

std::vector<std::uint32_t> decode_utf8(const char* text) {
    std::vector<std::uint32_t> out;
    if (text == nullptr) {
        return out;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(text);
    std::size_t i = 0;
    while (bytes[i] != 0u) {
        const unsigned char lead = bytes[i];
        std::uint32_t cp = 0;
        std::size_t extra = 0;
        if ((lead & 0x80u) == 0u) {
            cp = lead;
            extra = 0;
        } else if ((lead & 0xE0u) == 0xC0u) {
            cp = lead & 0x1Fu;
            extra = 1;
        } else if ((lead & 0xF0u) == 0xE0u) {
            cp = lead & 0x0Fu;
            extra = 2;
        } else if ((lead & 0xF8u) == 0xF0u) {
            cp = lead & 0x07u;
            extra = 3;
        } else {
            ++i;
            continue;
        }
        bool valid = true;
        for (std::size_t k = 1; k <= extra; ++k) {
            const unsigned char cont = bytes[i + k];
            if ((cont & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
            cp = (cp << 6) | (cont & 0x3Fu);
        }
        if (!valid) {
            ++i;
            continue;
        }
        out.push_back(cp);
        i += extra + 1u;
    }
    return out;
}

}  // namespace

SdlHost::SdlHost() = default;

SdlHost::~SdlHost() {
    gpu_raster_.reset();
    std::lock_guard<std::mutex> lock(mutex_);
    destroy_renderer_locked();
    if (system_cursor_ != nullptr) {
        SDL_DestroyCursor(system_cursor_);
        system_cursor_ = nullptr;
    }
    for (auto& entry : windows_) {
        if (entry.second.window != nullptr) {
            SDL_DestroyWindow(entry.second.window);
        }
    }
    windows_.clear();
    window_ids_.clear();
    messages_.clear();
    if (video_inited_) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        video_inited_ = false;
    }
}

GpuRaster* SdlHost::gpuRaster() {
    if (gpu_raster_ == nullptr && !gpu_raster_attempted_) {
        gpu_raster_attempted_ = true;
        std::string err;
        gpu_raster_ = createSdlGpuRaster(&err);
        if (gpu_raster_ == nullptr && !err.empty()) {
            std::fprintf(stderr, "[age-engine] gpu raster unavailable: %s\n",
                         err.c_str());
        }
    }
    return gpu_raster_.get();
}

void SdlHost::destroy_renderer_locked() {
    if (texture_ != nullptr) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
    if (renderer_ != nullptr) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    renderer_window_ = nullptr;
    texture_width_ = 0;
    texture_height_ = 0;
}

void SdlHost::set_show_window_enabled(bool enabled) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    show_window_enabled_ = enabled;
}

bool SdlHost::show_window_enabled() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return show_window_enabled_;
}

bool SdlHost::video_active() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return video_inited_;
}

bool SdlHost::has_window() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return !windows_.empty();
}

std::uint32_t SdlHost::window_id_to_hwnd_locked(
    std::uint32_t window_id) const {
    const auto it = window_ids_.find(window_id);
    return it == window_ids_.end() ? 0u : it->second;
}

bool SdlHost::create_window(std::uint32_t hwnd, const std::string& title,
                            int width, int height, std::uint32_t style) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hwnd == 0u) {
        return false;
    }
    if (!video_inited_) {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            last_error_ = SDL_GetError();
            std::fprintf(stderr,
                         "[sdl_host] fatal: SDL_InitSubSystem(VIDEO) failed: "
                         "%s (headless mode is not supported)\n",
                         last_error_.c_str());
            std::abort();
        }
        video_inited_ = true;
    }
    const auto existing = windows_.find(hwnd);
    if (existing != windows_.end()) {
        return true;
    }
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN;
    if ((style & kWsThickFrame) != 0u) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    SDL_Window* window =
        SDL_CreateWindow(title.c_str(), width, height, flags);
    if (window == nullptr) {
        last_error_ = SDL_GetError();
        std::fprintf(stderr,
                     "[sdl_host] fatal: SDL_CreateWindow failed: %s "
                     "(headless mode is not supported)\n",
                     last_error_.c_str());
        std::abort();
    }
    const SDL_WindowID id = SDL_GetWindowID(window);
    windows_[hwnd] = WindowEntry{window, width, height};
    if (id != 0) {
        window_ids_[static_cast<std::uint32_t>(id)] = hwnd;
    }
    // A WS_VISIBLE CreateWindowExA shows the window only in window mode.
    // Hidden mode keeps the freshly created SDL window hidden.
    if (show_window_enabled_ && (style & kWsVisible) != 0u) {
        SDL_ShowWindow(window);
    }
    return true;
}

void SdlHost::show_window(std::uint32_t hwnd, std::uint32_t cmd) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_) {
        return;
    }
    if (!show_window_enabled_) {
        // Hidden mode: never map the window; all other host services remain
        // available and the window stays a real (hidden) SDL window.
        return;
    }
    const auto it = windows_.find(hwnd);
    if (it == windows_.end() || it->second.window == nullptr) {
        return;
    }
    SDL_Window* window = it->second.window;
    switch (cmd) {
        case kSwHide:
            SDL_HideWindow(window);
            break;
        case kSwShowMinimized:
        case kSwMinimize:
        case kSwShowMinNoActive:
            SDL_ShowWindow(window);
            SDL_MinimizeWindow(window);
            break;
        case kSwShowMaximized:
        case kSwMaximize:
            SDL_ShowWindow(window);
            SDL_MaximizeWindow(window);
            break;
        case kSwRestore:
            SDL_ShowWindow(window);
            SDL_RestoreWindow(window);
            break;
        default:
            SDL_ShowWindow(window);
            break;
    }
}

void SdlHost::destroy_window(std::uint32_t hwnd) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(hwnd);
    if (it != windows_.end()) {
        if (it->second.window != nullptr) {
            if (renderer_window_ == it->second.window) {
                destroy_renderer_locked();
            }
            const SDL_WindowID id = SDL_GetWindowID(it->second.window);
            if (id != 0) {
                window_ids_.erase(static_cast<std::uint32_t>(id));
            }
            if (video_inited_) {
                SDL_DestroyWindow(it->second.window);
            }
        }
        windows_.erase(it);
    }
    if (focused_hwnd_ == hwnd) {
        focused_hwnd_ = 0;
    }
}

void SdlHost::set_window_position_and_size(std::uint32_t hwnd, int x, int y,
                                           int width, int height, bool move,
                                           bool resize) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_) {
        return;
    }
    const auto it = windows_.find(hwnd);
    if (it == windows_.end() || it->second.window == nullptr) {
        return;
    }
    SDL_Window* window = it->second.window;
    if (move) {
        SDL_SetWindowPosition(window, x, y);
    }
    if (resize) {
        const int clamped_w = std::max(1, width);
        const int clamped_h = std::max(1, height);
        it->second.client_w = clamped_w;
        it->second.client_h = clamped_h;
        SDL_SetWindowSize(window, clamped_w, clamped_h);
    }
}

void SdlHost::pump_events(int wait_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_) {
        return;
    }
    bool close_requested = false;
    SDL_Event event;
    if (wait_ms > 0) {
        if (SDL_WaitEventTimeout(&event, wait_ms)) {
            convert_event_locked(&event, close_requested);
            while (SDL_PollEvent(&event)) {
                convert_event_locked(&event, close_requested);
            }
        }
    } else {
        while (SDL_PollEvent(&event)) {
            convert_event_locked(&event, close_requested);
        }
    }
}

bool SdlHost::take_message(HostMessage* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (messages_.empty()) {
        return false;
    }
    if (out != nullptr) {
        *out = messages_.front();
    }
    messages_.pop_front();
    return true;
}

std::uint32_t SdlHost::async_key_state(std::uint32_t vk) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint32_t index = vk & 0xFFu;
    std::uint32_t result = key_down_[index] != 0u ? 0x8000u : 0u;
    if (key_pressed_[index] != 0u) {
        result |= 0x0001u;
        key_pressed_[index] = 0u;
    }
    return result;
}

bool SdlHost::is_key_down(std::uint32_t vk) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return key_down_[vk & 0xFFu] != 0u;
}

bool SdlHost::get_cursor_pos(int* x, int* y) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_) {
        return false;
    }
    float fx = 0.0f;
    float fy = 0.0f;
    SDL_GetGlobalMouseState(&fx, &fy);
    const WindowEntry* entry = nullptr;
    const auto focused = windows_.find(focused_hwnd_);
    if (focused != windows_.end() && focused->second.window != nullptr) {
        entry = &focused->second;
    } else {
        for (const auto& kv : windows_) {
            if (kv.second.window != nullptr) {
                entry = &kv.second;
                break;
            }
        }
    }
    if (entry != nullptr) {
        int wx = 0;
        int wy = 0;
        if (SDL_GetWindowPosition(entry->window, &wx, &wy)) {
            fx -= static_cast<float>(wx);
            fy -= static_cast<float>(wy);
        }
        int win_w = 0;
        int win_h = 0;
        if (entry->client_w > 0 && entry->client_h > 0 &&
            SDL_GetWindowSize(entry->window, &win_w, &win_h) &&
            win_w > 0 && win_h > 0) {
            fx = fx * static_cast<float>(entry->client_w) /
                 static_cast<float>(win_w);
            fy = fy * static_cast<float>(entry->client_h) /
                 static_cast<float>(win_h);
        }
    }
    if (x != nullptr) {
        *x = static_cast<int>(std::lround(fx));
    }
    if (y != nullptr) {
        *y = static_cast<int>(std::lround(fy));
    }
    return true;
}

bool SdlHost::set_cursor_pos(int x, int y) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_) {
        return false;
    }
    float gx = static_cast<float>(x);
    float gy = static_cast<float>(y);
    const WindowEntry* entry = nullptr;
    const auto focused = windows_.find(focused_hwnd_);
    if (focused != windows_.end() && focused->second.window != nullptr) {
        entry = &focused->second;
    } else {
        for (const auto& kv : windows_) {
            if (kv.second.window != nullptr) {
                entry = &kv.second;
                break;
            }
        }
    }
    if (entry != nullptr) {
        int win_w = 0;
        int win_h = 0;
        if (entry->client_w > 0 && entry->client_h > 0 &&
            SDL_GetWindowSize(entry->window, &win_w, &win_h) &&
            win_w > 0 && win_h > 0) {
            gx = gx * static_cast<float>(win_w) /
                 static_cast<float>(entry->client_w);
            gy = gy * static_cast<float>(win_h) /
                 static_cast<float>(entry->client_h);
        }
        int wx = 0;
        int wy = 0;
        if (SDL_GetWindowPosition(entry->window, &wx, &wy)) {
            gx += static_cast<float>(wx);
            gy += static_cast<float>(wy);
        }
    }
    return SDL_WarpMouseGlobal(gx, gy);
}

bool SdlHost::set_cursor_visible(bool visible) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_ || !show_window_enabled_ || windows_.empty()) {
        return true;  // no real window / hidden mode: safe no-op
    }
    return visible ? SDL_ShowCursor() : SDL_HideCursor();
}

bool SdlHost::set_cursor_shape(std::uint32_t cursor_handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_ || !show_window_enabled_ || windows_.empty()) {
        return true;  // no real window / hidden mode: safe no-op
    }
    if (cursor_handle == 0u) {
        // Win32 SetCursor(NULL) removes the cursor glyph; SDL has no remove
        // operation, so reset to the default cursor (closest portable
        // behavior; hidden/headless callers never come here).
        SDL_SetCursor(nullptr);
        return true;
    }
    if (system_cursor_ == nullptr) {
        system_cursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
        if (system_cursor_ == nullptr) {
            last_error_ = SDL_GetError();
            return false;
        }
    }
    if (!SDL_SetCursor(system_cursor_)) {
        last_error_ = SDL_GetError();
        return false;
    }
    return true;
}

bool SdlHost::show_simple_message_box(std::uint32_t u_type,
                                      const std::string& title,
                                      const std::string& text) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!show_window_enabled_) {
            return false;  // hidden automation mode: never block on a dialog
        }
    }
    SDL_MessageBoxFlags flags = SDL_MESSAGEBOX_INFORMATION;
    switch (u_type & 0xF0u) {
        case 0x10u:  // MB_ICONERROR
            flags = SDL_MESSAGEBOX_ERROR;
            break;
        case 0x30u:  // MB_ICONWARNING
            flags = SDL_MESSAGEBOX_WARNING;
            break;
        case 0x20u:  // MB_ICONQUESTION (no SDL question flag)
        case 0x40u:  // MB_ICONINFORMATION
        default:
            flags = SDL_MESSAGEBOX_INFORMATION;
            break;
    }
    if (!SDL_ShowSimpleMessageBox(flags, title.c_str(), text.c_str(), nullptr)) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = SDL_GetError();
        return false;
    }
    return true;
}

bool SdlHost::present_argb32(const std::uint8_t* bgra_pixels, int width,
                             int height, int pitch) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!video_inited_ || bgra_pixels == nullptr || width <= 0 ||
        height <= 0 || pitch <= 0) {
        return false;
    }
    SDL_Window* target = nullptr;
    const auto focused = windows_.find(focused_hwnd_);
    if (focused != windows_.end() && focused->second.window != nullptr) {
        target = focused->second.window;
    } else {
        for (const auto& entry : windows_) {
            if (entry.second.window != nullptr) {
                target = entry.second.window;
                break;
            }
        }
    }
    if (target == nullptr) {
        // No SDL window (pure in-memory caller): silently skip presenting.
        return false;
    }
    if (renderer_ == nullptr || renderer_window_ != target) {
        destroy_renderer_locked();
        renderer_ = SDL_CreateRenderer(target, nullptr);
        if (renderer_ == nullptr) {
            last_error_ = SDL_GetError();
            return false;
        }
        renderer_window_ = target;
    }
    if (texture_ == nullptr || texture_width_ != width ||
        texture_height_ != height) {
        if (texture_ != nullptr) {
            SDL_DestroyTexture(texture_);
            texture_ = nullptr;
        }
        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888,
                                     SDL_TEXTUREACCESS_STREAMING, width,
                                     height);
        if (texture_ == nullptr) {
            last_error_ = SDL_GetError();
            texture_width_ = 0;
            texture_height_ = 0;
            return false;
        }
        texture_width_ = width;
        texture_height_ = height;
    }
    if (!SDL_UpdateTexture(texture_, nullptr, bgra_pixels, pitch)) {
        last_error_ = SDL_GetError();
        return false;
    }
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    if (!SDL_RenderClear(renderer_)) {
        last_error_ = SDL_GetError();
        return false;
    }
    if (!SDL_RenderTexture(renderer_, texture_, nullptr, nullptr)) {
        last_error_ = SDL_GetError();
        return false;
    }
    if (!SDL_RenderPresent(renderer_)) {
        last_error_ = SDL_GetError();
        return false;
    }
    return true;
}

void SdlHost::convert_event_locked(const void* raw_event,
                                   bool& close_requested) {
    const SDL_Event& event = *static_cast<const SDL_Event*>(raw_event);
    auto push_message = [this](std::uint32_t hwnd, std::uint32_t message,
                               std::uint32_t wparam, std::uint32_t lparam,
                               std::int32_t pt_x = 0,
                               std::int32_t pt_y = 0) {
        HostMessage msg;
        msg.hwnd = hwnd;
        msg.message = message;
        msg.wparam = wparam;
        msg.lparam = lparam;
        msg.pt_x = pt_x;
        msg.pt_y = pt_y;
        messages_.push_back(msg);
    };
    auto hwnd_for = [this](std::uint32_t window_id) -> std::uint32_t {
        const std::uint32_t hwnd = window_id_to_hwnd_locked(window_id);
        return hwnd != 0u ? hwnd : focused_hwnd_;
    };
    auto mk_state = [this]() -> std::uint32_t {
        std::uint32_t state = 0u;
        if (mouse_down_[static_cast<std::size_t>(SDL_BUTTON_LEFT)] != 0u) {
            state |= 0x0001u;  // MK_LBUTTON
        }
        if (mouse_down_[static_cast<std::size_t>(SDL_BUTTON_RIGHT)] != 0u) {
            state |= 0x0002u;  // MK_RBUTTON
        }
        if (key_down_[0x10] != 0u) {
            state |= 0x0004u;  // MK_SHIFT
        }
        if (key_down_[0x11] != 0u) {
            state |= 0x0008u;  // MK_CONTROL
        }
        if (mouse_down_[static_cast<std::size_t>(SDL_BUTTON_MIDDLE)] != 0u) {
            state |= 0x0010u;  // MK_MBUTTON
        }
        return state;
    };

    auto map_mouse_xy = [this](std::uint32_t hwnd, float raw_x, float raw_y,
                               int* out_x, int* out_y) {
        double gx = static_cast<double>(raw_x);
        double gy = static_cast<double>(raw_y);
        const auto it = windows_.find(hwnd);
        if (it != windows_.end() && it->second.window != nullptr &&
            it->second.client_w > 0 && it->second.client_h > 0) {
            int win_w = 0;
            int win_h = 0;
            if (SDL_GetWindowSize(it->second.window, &win_w, &win_h) &&
                win_w > 0 && win_h > 0) {
                gx = gx * static_cast<double>(it->second.client_w) /
                     static_cast<double>(win_w);
                gy = gy * static_cast<double>(it->second.client_h) /
                     static_cast<double>(win_h);
            }
        }
        *out_x = static_cast<int>(std::lround(gx));
        *out_y = static_cast<int>(std::lround(gy));
    };

    switch (event.type) {
        case SDL_EVENT_QUIT: {
            // SDL 3.4 may emit QUIT right after the last window's close
            // request; that duplicate must not preempt the guest's WM_CLOSE
            // handling within the same pump batch.
            if (!close_requested) {
                push_message(0u, kWmQuit, 0u, 0u);
            }
            break;
        }
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
            const std::uint32_t hwnd = hwnd_for(event.window.windowID);
            if (hwnd != 0u) {
                push_message(hwnd, kWmClose, 0u, 0u);
                close_requested = true;
            }
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_GAINED: {
            const std::uint32_t hwnd = hwnd_for(event.window.windowID);
            if (hwnd != 0u) {
                focused_hwnd_ = hwnd;
                push_message(hwnd, kWmActivate, 1u, 0u);  // WA_ACTIVE
                push_message(hwnd, kWmSetFocus, 0u, 0u);
            }
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_LOST: {
            const std::uint32_t hwnd = hwnd_for(event.window.windowID);
            if (focused_hwnd_ == hwnd) {
                focused_hwnd_ = 0u;
            }
            if (hwnd != 0u) {
                // SDL stops delivering key-up events once focus is lost;
                // release still-held keys so the guest never sees stuck state.
                for (std::uint32_t vk = 0x01u; vk < 0x100u; ++vk) {
                    if (key_down_[vk] != 0u) {
                        key_down_[vk] = 0u;
                        key_pressed_[vk] = 0u;
                        push_message(hwnd, kWmKeyUp, vk,
                                     1u | (1u << 30) | (1u << 31));
                    }
                }
                mouse_down_.fill(0u);
                push_message(hwnd, kWmKillFocus, 0u, 0u);
                push_message(hwnd, kWmActivate, 0u, 0u);  // WA_INACTIVE
            }
            break;
        }
        case SDL_EVENT_WINDOW_RESIZED: {
            const std::uint32_t hwnd = hwnd_for(event.window.windowID);
            if (hwnd != 0u) {
                const std::uint32_t w = static_cast<std::uint32_t>(
                    std::max(0, event.window.data1));
                const std::uint32_t h = static_cast<std::uint32_t>(
                    std::max(0, event.window.data2));
                push_message(hwnd, kWmSize, 0u,
                             (w & 0xFFFFu) | ((h & 0xFFFFu) << 16));
            }
            break;
        }
        case SDL_EVENT_WINDOW_MOVED: {
            const std::uint32_t hwnd = hwnd_for(event.window.windowID);
            if (hwnd != 0u) {
                push_message(hwnd, kWmMove, 0u,
                             pack_xy(event.window.data1, event.window.data2));
            }
            break;
        }
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const std::uint32_t vk = vk_from_sdl_key(event.key.key);
            if (vk == 0u) {
                break;
            }
            const bool down = event.type == SDL_EVENT_KEY_DOWN;
            const bool was_down = key_down_[vk] != 0u;
            bool alt = (event.key.mod & SDL_KMOD_ALT) != 0;
            if (vk == 0x12u) {
                alt = down || was_down;
            }
            if (down) {
                key_down_[vk] = 1u;
                if (!event.key.repeat) {
                    key_pressed_[vk] = 1u;
                }
            } else {
                key_down_[vk] = 0u;
            }
            std::uint32_t lparam = 1u;
            std::uint32_t scan = static_cast<std::uint32_t>(event.key.raw) & 0xFFu;
            if (scan == 0u) {
                scan = static_cast<std::uint32_t>(event.key.scancode) & 0xFFu;
            }
            lparam |= (scan & 0xFFu) << 16;
            if (is_extended_key(event.key.key)) {
                lparam |= 1u << 24;
            }
            if (alt) {
                lparam |= 1u << 29;
            }
            if (!down || event.key.repeat) {
                lparam |= 1u << 30;
            }
            if (!down) {
                lparam |= 1u << 31;
            }
            const std::uint32_t message =
                down ? (alt ? kWmSysKeyDown : kWmKeyDown)
                     : (alt ? kWmSysKeyUp : kWmKeyUp);
            const std::uint32_t hwnd =
                hwnd_for(static_cast<std::uint32_t>(event.key.windowID));
            push_message(hwnd, message, vk, lparam);
            break;
        }
        case SDL_EVENT_TEXT_INPUT: {
            const std::uint32_t hwnd = hwnd_for(event.text.windowID);
            if (hwnd == 0u) {
                break;
            }
            const std::vector<std::uint32_t> codepoints =
                decode_utf8(event.text.text);
            for (const std::uint32_t cp : codepoints) {
                if (cp <= 0xFFFFu) {
                    if (cp != 0u) {
                        push_message(hwnd, kWmChar, cp, 1u);
                    }
                } else if (cp <= 0x10FFFFu) {
                    const std::uint32_t v = cp - 0x10000u;
                    const std::uint32_t high = 0xD800u + (v >> 10);
                    const std::uint32_t low = 0xDC00u + (v & 0x3FFu);
                    push_message(hwnd, kWmChar, high, 1u);
                    push_message(hwnd, kWmChar, low, 1u);
                }
            }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            const std::uint32_t hwnd = hwnd_for(event.motion.windowID);
            if (hwnd == 0u) {
                break;
            }
            mouse_down_[SDL_BUTTON_LEFT] =
                (event.motion.state & SDL_BUTTON_LMASK) != 0u ? 1u : 0u;
            mouse_down_[SDL_BUTTON_RIGHT] =
                (event.motion.state & SDL_BUTTON_RMASK) != 0u ? 1u : 0u;
            mouse_down_[SDL_BUTTON_MIDDLE] =
                (event.motion.state & SDL_BUTTON_MMASK) != 0u ? 1u : 0u;
            int x = 0;
            int y = 0;
            map_mouse_xy(hwnd, event.motion.x, event.motion.y, &x, &y);
            push_message(hwnd, kWmMouseMove, mk_state(), pack_xy(x, y), x, y);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const std::uint32_t hwnd = hwnd_for(event.button.windowID);
            const std::uint8_t button = event.button.button;
            if (hwnd == 0u || button >= mouse_down_.size()) {
                break;
            }
            const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            mouse_down_[button] = down ? 1u : 0u;
            std::uint32_t message = 0u;
            std::uint32_t vk = 0u;
            switch (button) {
                case SDL_BUTTON_LEFT:
                    message = down ? kWmLButtonDown : kWmLButtonUp;
                    vk = 0x01u;  // VK_LBUTTON
                    break;
                case SDL_BUTTON_RIGHT:
                    message = down ? kWmRButtonDown : kWmRButtonUp;
                    vk = 0x02u;  // VK_RBUTTON
                    break;
                case SDL_BUTTON_MIDDLE:
                    message = down ? kWmMButtonDown : kWmMButtonUp;
                    vk = 0x04u;  // VK_MBUTTON
                    break;
                default:
                    break;
            }
            if (vk != 0u) {
                if (down && key_down_[vk] == 0u) {
                    key_pressed_[vk] = 1u;
                }
                key_down_[vk] = down ? 1u : 0u;
            }
            if (message == 0u) {
                break;
            }
            int x = 0;
            int y = 0;
            map_mouse_xy(hwnd, event.button.x, event.button.y, &x, &y);
            push_message(hwnd, message, mk_state(), pack_xy(x, y), x, y);
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            const std::uint32_t hwnd = hwnd_for(event.wheel.windowID);
            if (hwnd == 0u) {
                break;
            }
            float gx = 0.0f;
            float gy = 0.0f;
            SDL_GetGlobalMouseState(&gx, &gy);
            const std::uint32_t lparam = pack_xy(
                static_cast<int>(std::lround(gx)),
                static_cast<int>(std::lround(gy)));
            const long vertical = std::lround(event.wheel.y * 120.0f);
            if (vertical != 0) {
                const std::uint32_t delta =
                    static_cast<std::uint32_t>(
                        static_cast<std::uint16_t>(
                            static_cast<std::int16_t>(vertical)));
                push_message(hwnd, kWmMouseWheel,
                             (delta << 16) | mk_state(), lparam);
            }
            const long horizontal = std::lround(event.wheel.x * 120.0f);
            if (horizontal != 0) {
                const std::uint32_t delta =
                    static_cast<std::uint32_t>(
                        static_cast<std::uint16_t>(
                            static_cast<std::int16_t>(horizontal)));
                push_message(hwnd, kWmMouseHWheel,
                             (delta << 16) | mk_state(), lparam);
            }
            break;
        }
        default:
            break;
    }
}

}  // namespace age::runtime
