#pragma once

// Minimal SDL3 host layer for the age-engine runtime.
//
// One SdlHost belongs to each ProcessState.  It owns the optional SDL video
// subsystem, maps guest synthetic HWNDs to real SDL windows, converts SDL
// input / window events into Win32-shaped messages and exposes live keyboard,
// mouse and cursor state for the user32 shims.
//
// State is in-memory by default: show_window_enabled_ is false, so a window
// created by CreateWindowExA is a real SDL window but stays hidden and
// ShowWindow never calls SDL_ShowWindow.  SDL is not initialised until
// create_window() is actually called.  Nothing here includes SDL headers;
// SDL types live in sdl_host.cpp only.

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Cursor;

namespace age::runtime {

class GpuRaster;

// Win32-shaped message produced by the SDL event pump.  The user32 shim
// drains these into the per-thread MessageQueue.
struct HostMessage {
    std::uint32_t hwnd = 0;
    std::uint32_t message = 0;
    std::uint32_t wparam = 0;
    std::uint32_t lparam = 0;
    std::int32_t pt_x = 0;
    std::int32_t pt_y = 0;
};

class SdlHost {
public:
    SdlHost();
    ~SdlHost();

    SdlHost(const SdlHost&) = delete;
    SdlHost& operator=(const SdlHost&) = delete;
    SdlHost(SdlHost&&) = delete;
    SdlHost& operator=(SdlHost&&) = delete;

    // Default false (hidden window: real SDL window, never shown).
    void set_show_window_enabled(bool enabled) noexcept;
    bool show_window_enabled() const noexcept;

    // True once SDL_INIT_VIDEO succeeded (i.e. a window has been created).
    bool video_active() const noexcept;
    bool has_window() const noexcept;

    // Window lifecycle.  hwnd is the guest-side synthetic window handle.
    // create_window() initialises SDL_INIT_VIDEO and creates a real SDL
    // window with SDL_WINDOW_HIDDEN.  It becomes visible only when
    // show-window is enabled and the style asks for WS_VISIBLE.
    bool create_window(std::uint32_t hwnd, const std::string& title,
                       int width, int height, std::uint32_t style);
    void show_window(std::uint32_t hwnd, std::uint32_t cmd);
    void destroy_window(std::uint32_t hwnd);
    void set_window_position_and_size(std::uint32_t hwnd, int x, int y,
                                      int width, int height, bool move,
                                      bool resize);

    // Pump SDL events (wait_ms <= 0: poll only).  Converts SDL keyboard,
    // mouse, close, quit, focus and resize events into Win32 messages and
    // updates the synchronous key / mouse button state.
    void pump_events(int wait_ms);

    // Host -> shim message handoff (FIFO).
    bool take_message(HostMessage* out);

    // Live input state (SDL process-local, no guest memory touched).
    std::uint32_t async_key_state(std::uint32_t vk) noexcept;
    bool is_key_down(std::uint32_t vk) const noexcept;
    bool get_cursor_pos(int* x, int* y) const;
    bool set_cursor_pos(int x, int y);

    // Cursor shape / visibility (`SetCursor` / `ShowCursor` shims).  SDL only
    // gets touched while a real SDL window is active and shown; without video
    // or in hidden mode these are safe no-ops (return true).
    bool set_cursor_visible(bool visible);
    bool set_cursor_shape(std::uint32_t cursor_handle);

    // System dialog (`MessageBoxA` shim): SDL_ShowSimpleMessageBox.  Hidden
    // windows return false without touching SDL (callers never block in
    // automation mode).
    bool show_simple_message_box(std::uint32_t u_type, const std::string& title,
                                 const std::string& text);

    // Present an ARGB8888 frame whose memory layout is B,G,R,A per pixel
    // (little-endian 0xAARRGGBB, i.e. D3D9 A8R8G8B8 memory order).  The
    // renderer is created lazily from an existing SDL_Window and the
    // streaming texture is rebuilt when its size changes.  Returns false
    // without touching SDL when no window exists (pure in-memory callers).
    bool present_argb32(const std::uint8_t* bgra_pixels, int width,
                        int height, int pitch);

    // Lazily creates the SDL_GPU raster backend.  Returns null when the host
    // platform cannot create a GPU device; no window is required for offscreen
    // rendering.  The pointer stays owned by this SdlHost.
    GpuRaster* gpuRaster();

    const std::string& last_error() const noexcept { return last_error_; }

private:
    struct WindowEntry {
        SDL_Window* window = nullptr;
        int client_w = 0;
        int client_h = 0;
    };

    void convert_event_locked(const void* sdl_event, bool& close_requested);
    std::uint32_t window_id_to_hwnd_locked(std::uint32_t window_id) const;
    void destroy_renderer_locked();

    mutable std::mutex mutex_;
    bool show_window_enabled_ = false;
    bool video_inited_ = false;
    std::uint32_t focused_hwnd_ = 0;
    std::unordered_map<std::uint32_t, WindowEntry> windows_;
    std::unordered_map<std::uint32_t, std::uint32_t> window_ids_;
    SDL_Window* renderer_window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* texture_ = nullptr;
    int texture_width_ = 0;
    int texture_height_ = 0;
    std::deque<HostMessage> messages_;
    std::array<std::uint8_t, 256> key_down_{};
    std::array<std::uint8_t, 256> key_pressed_{};
    std::array<std::uint8_t, 8> mouse_down_{};
    std::string last_error_;
    SDL_Cursor* system_cursor_ = nullptr;
    std::unique_ptr<GpuRaster> gpu_raster_;
    bool gpu_raster_attempted_ = false;
};

}  // namespace age::runtime
