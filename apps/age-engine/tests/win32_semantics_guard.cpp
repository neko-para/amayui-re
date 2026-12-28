// Pure Win32 semantics guard for the emulator-lift shim sync:
//   * DirectDraw dynamic export + IDirectDraw2 / IDirectDrawSurface3 COM
//     surface state, Lock/GetDC/ReleaseDC/Blt/Flip (synthetic fixtures);
//   * user32 WM_CREATE / WM_SIZE / WM_DESTROY / WM_PAINT dispatch and the
//     SetTimer -> WM_TIMER pump;
//   * winmm TimeProc callback service on its dedicated guest thread
//     (one-shot, periodic, kill semantics, ThreadActivation/TEB binding).
// No generated guest body or corpus asset is needed: callbacks are synthetic
// C++ functions registered through a synthetic guest_fn_lookup.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "runtime/address_layout.h"
#include "runtime/com.h"
#include "runtime/dynamic_dispatch.h"
#include "runtime/guest_call.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "win32_com_thunks.hpp"
#include "win32_dynamic_exports.hpp"
#include "win32_shims.hpp"

// The image-target branch of resolve_fn references the generated guest-table
// lookup.  This pure guard never links the generated body and never takes the
// image branch, so provide the symbol as a fail-closed stub.
namespace age::generated::dispatch {
const ::age::runtime::dynamic_dispatch::GuestFnEntry* lookup_guest_fn(
    std::uint32_t) noexcept {
    return nullptr;
}
}  // namespace age::generated::dispatch

namespace {

using namespace age::runtime;

constexpr std::uint32_t kScratch = 0x60000000u;
constexpr std::uint32_t kScratchBytes = 0x4000u;

constexpr std::uint32_t kSOk = 0u;
constexpr std::uint32_t kInvalidParams = 0x80070057u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kUnsupported = 0x80004001u;
constexpr std::uint32_t kPrimaryAlreadyExists = 0x88760234u;
constexpr std::uint32_t kNotLocked = 0x88760248u;
constexpr std::uint32_t kSurfaceBusy = 0x887601AEu;
constexpr std::uint32_t kNotFlippable = 0x88760246u;
constexpr std::uint32_t kInvalidObject = 0x88760082u;

constexpr std::uint32_t kWndProcEa = 0x00400100u;
constexpr std::uint32_t kTimeProcEa = 0x00400200u;
constexpr std::uint32_t kEnumModesCbEa = 0x00400300u;
constexpr std::uint32_t kTimerProcEa = 0x00400400u;

int g_failures = 0;
std::string g_exe_path;

void check(bool condition, const std::string& label) {
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s\n", label.c_str());
}

// ---------------------------------------------------------------------------
// Synthetic guest callback bridge
// ---------------------------------------------------------------------------

struct SyntheticCallback {
    std::uint32_t ea = 0;
    std::uintptr_t addr = 0;
    dynamic_dispatch::SignatureTag signature{};
};

std::vector<SyntheticCallback> g_callbacks;

template <class R, class... Args>
void register_callback(std::uint32_t ea, R (*fn)(Args...)) {
    using Fn = R(Args...);
    for (SyntheticCallback& cb : g_callbacks) {
        if (cb.ea == ea) {
            cb.addr = reinterpret_cast<std::uintptr_t>(fn);
            cb.signature = dynamic_dispatch::fn_traits<Fn>::signature;
            return;
        }
    }
    SyntheticCallback cb;
    cb.ea = ea;
    cb.addr = reinterpret_cast<std::uintptr_t>(fn);
    cb.signature = dynamic_dispatch::fn_traits<Fn>::signature;
    g_callbacks.push_back(cb);
}

bool synthetic_lookup(std::uint32_t ea, dynamic_dispatch::SignatureTag expected,
                      std::uintptr_t* out_addr, const char** out_module,
                      const char** out_name) {
    for (const SyntheticCallback& cb : g_callbacks) {
        if (cb.ea != ea) continue;
        if (cb.signature != expected) return false;
        *out_addr = cb.addr;
        *out_module = "synthetic";
        *out_name = "callback";
        return true;
    }
    return false;
}

std::uint32_t guest_u32(ProcessState& process, std::uint32_t ea) {
    const auto value = process.memory().rd32(ea);
    return value.value_or(0u);
}

void put_u32(ProcessState& process, std::uint32_t ea, std::uint32_t value) {
    (void)process.memory().wr32(ea, value);
}

void put_ansi(ProcessState& process, std::uint32_t ea, const char* text) {
    for (std::size_t i = 0; text[i] != '\0'; ++i) {
        (void)process.memory().wr8(ea + static_cast<std::uint32_t>(i),
                                   static_cast<std::uint8_t>(text[i]));
    }
    (void)process.memory().wr8(ea + static_cast<std::uint32_t>(text ? std::strlen(text) : 0),
                               0u);
}

bool map_scratch(ProcessState& process) {
    return process.memory().virtual_alloc(
               kScratch, kScratchBytes, MemoryArena::AllocMode::ReserveCommit,
               MemoryProtection::ReadWrite) == kScratch;
}

bool setup_process(ProcessState& process, const char* label) {
    const std::uint32_t heap = process.memory().virtual_alloc(
        layout::kGuestHeapBase, layout::kGuestHeapSize,
        MemoryArena::AllocMode::Reserve, MemoryProtection::ReadWrite);
    check(heap == layout::kGuestHeapBase, std::string(label) + ": guest heap reserved");
    check(map_scratch(process), std::string(label) + ": scratch mapped");
    return heap == layout::kGuestHeapBase;
}

template <typename... Args>
std::uint32_t call_v(ProcessState& process, std::uint32_t obj,
                     std::uint32_t offset, Args... args) {
    const auto vtable = process.memory().rd32(obj);
    if (!vtable.has_value()) return 0u;
    const auto token = process.memory().rd32(*vtable + offset);
    if (!token.has_value()) return 0u;
    auto* fn = dynamic_dispatch::resolve_fn<std::uint32_t(std::uint32_t, Args...)>(
        *token);
    return fn(obj, args...);
}

// ---------------------------------------------------------------------------
// user32 fixtures
// ---------------------------------------------------------------------------

struct WndEvent {
    std::uint32_t msg = 0;
    std::uint32_t wparam = 0;
    std::uint32_t lparam = 0;
};

std::vector<WndEvent> g_wnd_events;
std::uint32_t g_wm_create_result = 0u;

std::uint32_t synthetic_wnd_proc(std::uint32_t hwnd, std::uint32_t msg,
                                 std::uint32_t wparam, std::uint32_t lparam) {
    (void)hwnd;
    g_wnd_events.push_back(WndEvent{msg, wparam, lparam});
    if (msg == 0x0001u) return g_wm_create_result;
    return 0u;
}

// ---------------------------------------------------------------------------
// DirectDraw EnumDisplayModes fixture
// ---------------------------------------------------------------------------

int g_enum_count = 0;

std::uint32_t synthetic_enum_modes(std::uint32_t desc, std::uint32_t context) {
    (void)desc;
    (void)context;
    ++g_enum_count;
    return g_enum_count >= 3 ? 0u : 1u;  // DDENUMRET_CANCEL after 3 modes
}

// ---------------------------------------------------------------------------
// winmm TimeProc fixture
// ---------------------------------------------------------------------------

std::atomic<std::uint32_t> g_time_calls{0};
std::atomic<std::uint32_t> g_time_uid{0};
std::atomic<std::uint32_t> g_time_msg{0xFFFFFFFFu};
std::atomic<std::uint32_t> g_time_user{0};
std::atomic<std::uint32_t> g_time_dw1{1u};
std::atomic<std::uint32_t> g_time_dw2{1u};
std::atomic<bool> g_time_bound{false};
std::atomic<bool> g_time_fs{false};
std::atomic<std::uint32_t> g_sync_kill_uid{0};
std::atomic<std::uint32_t> g_sync_kill_result{0xFFFFFFFFu};

std::uint32_t synthetic_time_proc(std::uint32_t uid, std::uint32_t msg,
                                  std::uint32_t user, std::uint32_t dw1,
                                  std::uint32_t dw2) {
    ThreadCtx* current = try_current_thread();
    g_time_bound.store(current != nullptr, std::memory_order_relaxed);
    g_time_fs.store(current != nullptr && current->fs_base != 0u,
                    std::memory_order_relaxed);
    g_time_uid.store(uid, std::memory_order_relaxed);
    g_time_msg.store(msg, std::memory_order_relaxed);
    g_time_user.store(user, std::memory_order_relaxed);
    g_time_dw1.store(dw1, std::memory_order_relaxed);
    g_time_dw2.store(dw2, std::memory_order_relaxed);
    g_time_calls.fetch_add(1u, std::memory_order_relaxed);
    if (uid != 0u && uid == g_sync_kill_uid.load(std::memory_order_relaxed)) {
        const std::uint32_t result =
            win32::winmm::timeKillEvent(*current, uid);
        g_sync_kill_result.store(result, std::memory_order_relaxed);
        g_sync_kill_uid.store(0u, std::memory_order_relaxed);
    }
    return 0u;
}

bool wait_until(const std::function<bool()>& predicate, int timeout_ms) {
    for (int waited = 0; waited < timeout_ms; waited += 2) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

// ---------------------------------------------------------------------------
// DirectDraw fixture
// ---------------------------------------------------------------------------

constexpr std::uint8_t kIidDirectDraw2[16] = {
    0xE0, 0xF3, 0xA6, 0xB3, 0x43, 0x2B, 0xCF, 0x11,
    0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56};
constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

bool same_heap_usage(const GuestHeap::Stats& a, const GuestHeap::Stats& b) {
    return a.allocated_bytes == b.allocated_bytes &&
           a.allocated_blocks == b.allocated_blocks;
}

// Child-process fixture for the lift-aligned surface_missing abort: a DC bound
// to a surface that has been released must make TextOutA abort loudly (lift's
// shimAbort) instead of returning 0 or writing freed pixels.
int run_death_surface_missing() {
    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    process.set_guest_fn_lookup(&synthetic_lookup);
    (void)setup_process(process, "death");
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    const std::uint32_t index =
        dynamic_dispatch::find_dynamic_export("ddraw", "DirectDrawCreate");
    if (index == dynamic_dispatch::kNoDynamicExport) return 2;
    const std::uint32_t target =
        layout::kDynamicShimBase + index * layout::kDynamicShimStride;
    auto* create = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t)>(target);
    const std::uint32_t device_out = kScratch + 0x00u;
    if (create(0u, device_out, 0u) != kSOk) return 3;
    const std::uint32_t device = guest_u32(process, device_out);
    if (device == 0u) return 4;
    const std::uint32_t desc = kScratch + 0x100u;
    const std::uint32_t surf_out = kScratch + 0x180u;
    for (std::uint32_t i = 0; i < 108u; ++i) {
        (void)process.memory().wr8(desc + i, 0u);
    }
    (void)process.memory().wr32(desc + 0u, 108u);
    (void)process.memory().wr32(desc + 4u, 7u);
    (void)process.memory().wr32(desc + 8u, 16u);
    (void)process.memory().wr32(desc + 12u, 16u);
    (void)process.memory().wr32(desc + 104u, 0x40u);
    if (call_v(process, device, 0x18u, desc, surf_out, 0u) != kSOk) return 5;
    const std::uint32_t surface = guest_u32(process, surf_out);
    if (surface == 0u) return 6;
    const std::uint32_t hdc_out = kScratch + 0x200u;
    if (call_v(process, surface, 0x44u, hdc_out) != kSOk) return 7;
    const std::uint32_t hdc = guest_u32(process, hdc_out);
    // Release the surface while its DC is outstanding (lift keeps the DC
    // bound to the now-missing surface).
    if (call_v(process, surface, 0x08u) != 0u) return 8;
    const std::uint32_t text_ea = kScratch + 0x300u;
    (void)process.memory().wr8(text_ea, static_cast<std::uint8_t>('A'));
    (void)win32::gdi32::TextOutA(*thread, hdc, 0u, 0u, text_ea, 1u);
    return 0;  // reaching here means the expected abort did not happen
}

void check_death_surface_missing(const char* exe_path) {
    const std::filesystem::path log =
        std::filesystem::temp_directory_path() /
        "age_engine_win32_semantics_surface_missing.log";
    std::error_code ec;
    std::filesystem::remove(log, ec);
    const std::string inner = "\"" + std::string(exe_path) +
                              "\" --death-surface-missing 2> \"" +
                              log.string() + "\"";
#ifdef _WIN32
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    const int rc = std::system(command.c_str());
    check(rc != 0,
          "ddraw: TextOutA on a stale surface DC aborts the child process");
    std::ifstream in(log, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    check(buffer.str().find("surface_missing") != std::string::npos,
          "ddraw: surface_missing diagnostic is printed before the abort");
    std::filesystem::remove(log, ec);
}

void guard_ddraw() {
    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    process.set_guest_fn_lookup(&synthetic_lookup);
    (void)setup_process(process, "ddraw");
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    register_callback(kEnumModesCbEa, &synthetic_enum_modes);

    const std::uint32_t index =
        dynamic_dispatch::find_dynamic_export("ddraw", "DirectDrawCreate");
    check(index != dynamic_dispatch::kNoDynamicExport,
          "ddraw: DirectDrawCreate is a registered dynamic export");
    if (index == dynamic_dispatch::kNoDynamicExport) return;
    const std::uint32_t target =
        layout::kDynamicShimBase + index * layout::kDynamicShimStride;
    const std::uint32_t ddraw_name_ea = kScratch + 0x600u;
    const std::uint32_t proc_name_ea = kScratch + 0x620u;
    put_ansi(process, ddraw_name_ea, "DDRAW.DLL");
    put_ansi(process, proc_name_ea, "DirectDrawCreate");
    const std::uint32_t module =
        win32::kernel32::LoadLibraryA(*thread, ddraw_name_ea);
    check(module != 0u,
          "ddraw: LoadLibraryA(DDRAW.DLL) returns a module handle");
    check(win32::kernel32::GetProcAddress(*thread, module, proc_name_ea) ==
              target,
          "ddraw: GetProcAddress(DirectDrawCreate) resolves the dynamic shim");
    auto* create = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t)>(target);

    const std::uint32_t out_ea = kScratch + 0x00u;
    check(create(0u, out_ea, 0u) == kSOk,
          "ddraw: DirectDrawCreate(NULL GUID) returns S_OK");
    const std::uint32_t device = guest_u32(process, out_ea);
    check(device != 0u && process.com().iface_of(device) == "IDirectDraw2",
          "ddraw: *lplpDD is an IDirectDraw2 object");
    check(create(0u, out_ea, 0x1234u) == kInvalidParams,
          "ddraw: aggregation is rejected with DDERR_INVALIDPARAMS");

    // QI accepts IID_IDirectDraw2 and IID_IUnknown.
    const std::uint32_t iid_ea = kScratch + 0x20u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)process.memory().wr8(iid_ea + i, kIidDirectDraw2[i]);
        (void)process.memory().wr8(kScratch + 0x30u + i, kIidUnknown[i]);
    }
    const std::uint32_t ppv_ea = kScratch + 0x40u;
    check(call_v(process, device, 0x00u, iid_ea, ppv_ea) == kSOk &&
              guest_u32(process, ppv_ea) == device,
          "ddraw: QI(IID_IDirectDraw2) returns the same object");
    check(process.com().ref_count(device) == 2u,
          "ddraw: QI took a reference");
    check(call_v(process, device, 0x08u) == 1u,
          "ddraw: Release drops the QI reference");
    check(call_v(process, device, 0x00u, kScratch + 0x30u, ppv_ea) == kSOk &&
              call_v(process, device, 0x08u) == 1u,
          "ddraw: QI(IID_IUnknown) succeeds");
    check(call_v(process, device, 0x00u, kScratch + 0x50u, ppv_ea) ==
              kNoInterface,
          "ddraw: unknown IID -> E_NOINTERFACE");

    // Display mode round trip.
    const std::uint32_t desc_ea = kScratch + 0x100u;
    for (std::uint32_t i = 0; i < 108u; ++i) {
        (void)process.memory().wr8(desc_ea + i, 0u);
    }
    check(call_v(process, device, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 12u) == 1280u &&
              guest_u32(process, desc_ea + 8u) == 720u &&
              guest_u32(process, desc_ea + 72u + 12u) == 32u,
          "ddraw: GetDisplayMode returns 1280x720x32");
    check(call_v(process, device, 0x54u, 800u, 600u, 16u, 0u, 0u) == kSOk,
          "ddraw: SetDisplayMode(800x600x16) succeeds");
    check(call_v(process, device, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 12u) == 800u &&
              guest_u32(process, desc_ea + 8u) == 600u &&
              guest_u32(process, desc_ea + 72u + 12u) == 16u,
          "ddraw: GetDisplayMode reflects the change");
    check(call_v(process, device, 0x54u, 800u, 600u, 24u, 0u, 0u) ==
              kUnsupported,
          "ddraw: 24bpp mode -> DDERR_UNSUPPORTED");
    check(call_v(process, device, 0x54u, 1280u, 720u, 32u, 0u, 0u) == kSOk,
          "ddraw: restore 1280x720x32");
    check(call_v(process, device, 0x50u, 0x00010000u, 0x8u) == kSOk,
          "ddraw: SetCooperativeLevel records hwnd/flags");
    const std::uint32_t total_ea = kScratch + 0x180u;
    const std::uint32_t free_ea = kScratch + 0x184u;
    check(call_v(process, device, 0x5Cu, 0u, total_ea, free_ea) == kSOk &&
              guest_u32(process, total_ea) == 0x10000000u &&
              guest_u32(process, free_ea) <= 0x10000000u,
          "ddraw: GetAvailableVidMem reports the 256 MiB budget");

    // EnumDisplayModes: guest callback receives DDSURFACEDESC blocks and a 0
    // result stops enumeration.
    g_enum_count = 0;
    check(call_v(process, device, 0x20u, 1u, 0u, 0x1234u, kEnumModesCbEa) ==
              kSOk &&
              g_enum_count == 3,
          "ddraw: EnumDisplayModes stops when the callback returns 0");

    // Surface creation + descriptors.
    const auto make_desc = [&](std::uint32_t ea, std::uint32_t w,
                               std::uint32_t h, std::uint32_t caps) {
        for (std::uint32_t i = 0; i < 108u; ++i) {
            (void)process.memory().wr8(ea + i, 0u);
        }
        (void)process.memory().wr32(ea + 0u, 108u);
        (void)process.memory().wr32(ea + 4u, 7u);
        (void)process.memory().wr32(ea + 8u, h);
        (void)process.memory().wr32(ea + 12u, w);
        (void)process.memory().wr32(ea + 104u, caps);
    };
    const GuestHeap::Stats before_surfaces = process.heap().stats();
    const std::uint32_t surf_desc = kScratch + 0x200u;
    const std::uint32_t surf_out = kScratch + 0x280u;
    make_desc(surf_desc, 64u, 64u, 0x00000200u);
    check(call_v(process, device, 0x18u, surf_desc, surf_out, 0u) == kSOk,
          "ddraw: CreateSurface(primary) succeeds");
    const std::uint32_t primary = guest_u32(process, surf_out);
    check(primary != 0u &&
              process.com().iface_of(primary) == "IDirectDrawSurface3",
          "ddraw: CreateSurface returns an IDirectDrawSurface3");
    check(call_v(process, device, 0x18u, surf_desc, surf_out, 0u) ==
              kPrimaryAlreadyExists,
          "ddraw: duplicate primary -> DDERR_PRIMARYSURFACEALREADYEXISTS");
    make_desc(surf_desc, 64u, 64u, 0x00000040u);
    check(call_v(process, device, 0x18u, surf_desc, surf_out, 0u) == kSOk,
          "ddraw: CreateSurface(offscreen) succeeds");
    const std::uint32_t offscreen = guest_u32(process, surf_out);

    const std::uint32_t sdesc = kScratch + 0x300u;
    for (std::uint32_t i = 0; i < 108u; ++i) {
        (void)process.memory().wr8(sdesc + i, 0u);
    }
    check(call_v(process, primary, 0x58u, sdesc) == kSOk &&
              guest_u32(process, sdesc + 12u) == 64u &&
              guest_u32(process, sdesc + 8u) == 64u &&
              (guest_u32(process, sdesc + 4u) & 0x100Fu) == 0x100Fu &&
              (guest_u32(process, sdesc + 104u) & 0x200u) != 0u,
          "ddraw: GetSurfaceDesc reports 64x64 and the primary caps");
    const std::uint32_t caps_ea = kScratch + 0x390u;
    check(call_v(process, primary, 0x38u, caps_ea) == kSOk &&
              (guest_u32(process, caps_ea) & 0x8200u) == 0x8200u,
          "ddraw: GetCaps sets PRIMARYSURFACE|VISIBLE");

    // Color key round trip through GetSurfaceDesc.
    const std::uint32_t key_ea = kScratch + 0x3A0u;
    (void)process.memory().wr32(key_ea, 0x00112233u);
    (void)process.memory().wr32(key_ea + 4u, 0x00112233u);
    check(call_v(process, offscreen, 0x74u, 8u, key_ea) == kSOk,
          "ddraw: SetColorKey(DDCKEY_SRCBLT) succeeds");
    for (std::uint32_t i = 0; i < 108u; ++i) {
        (void)process.memory().wr8(sdesc + i, 0u);
    }
    check(call_v(process, offscreen, 0x58u, sdesc) == kSOk &&
              (guest_u32(process, sdesc + 4u) & 0x80u) != 0u &&
              guest_u32(process, sdesc + 64u) == 0x00112233u &&
              guest_u32(process, sdesc + 68u) == 0x00112233u,
          "ddraw: GetSurfaceDesc returns the source color key");

    // Lock / GetDC are mutually exclusive; Lock returns a real guest pointer.
    const std::uint32_t lock_desc = kScratch + 0x400u;
    (void)process.memory().wr32(lock_desc, 108u);
    check(call_v(process, offscreen, 0x64u, 0u, lock_desc, 0u, 0u) == kSOk,
          "ddraw: Lock succeeds");
    const std::uint32_t locked_ptr = guest_u32(process, lock_desc + 36u);
    check(locked_ptr != 0u &&
              process.memory().range_writable(locked_ptr, 4u),
          "ddraw: Lock returns a writable guest pixel pointer");
    const std::uint32_t hdc_out = kScratch + 0x4A0u;
    check(call_v(process, offscreen, 0x44u, hdc_out) == kSurfaceBusy,
          "ddraw: GetDC while locked -> DDERR_SURFACEBUSY");
    (void)process.memory().wr32(locked_ptr, 0x11223344u);
    check(call_v(process, offscreen, 0x80u, locked_ptr) == kSOk,
          "ddraw: Unlock accepts the active lock pointer");
    check(call_v(process, offscreen, 0x80u, 0u) == kNotLocked,
          "ddraw: Unlock without a lock -> DDERR_NOTLOCKED");

    // Blt copies the pixel between two guest surfaces.
    const std::uint32_t dst_desc = kScratch + 0x500u;
    (void)process.memory().wr32(dst_desc, 108u);
    check(call_v(process, primary, 0x64u, 0u, dst_desc, 0u, 0u) == kSOk,
          "ddraw: Lock primary succeeds");
    const std::uint32_t dst_ptr = guest_u32(process, dst_desc + 36u);
    (void)process.memory().wr32(dst_ptr, 0u);
    check(call_v(process, primary, 0x80u, dst_ptr) == kSOk,
          "ddraw: Unlock primary");
    check(call_v(process, offscreen, 0x64u, 0u, lock_desc, 0u, 0u) == kSOk,
          "ddraw: Lock source for Blt");
    const std::uint32_t src_ptr = guest_u32(process, lock_desc + 36u);
    (void)process.memory().wr32(src_ptr, 0xA1B2C3D4u);
    check(call_v(process, offscreen, 0x80u, src_ptr) == kSOk,
          "ddraw: Unlock source");
    check(call_v(process, primary, 0x14u, 0u, offscreen, 0u, 0u, 0u) == kSOk,
          "ddraw: Blt(primary <- offscreen) succeeds");
    (void)process.memory().wr32(dst_desc, 108u);
    check(call_v(process, primary, 0x64u, 0u, dst_desc, 0u, 0u) == kSOk,
          "ddraw: Lock primary after Blt");
    const std::uint32_t after_ptr = guest_u32(process, dst_desc + 36u);
    check(guest_u32(process, after_ptr) == 0xA1B2C3D4u,
          "ddraw: Blt copied the guest pixel");
    check(call_v(process, primary, 0x80u, after_ptr) == kSOk,
          "ddraw: Unlock primary after Blt");

    // GetDC / ReleaseDC round trip on the offscreen surface.
    for (std::uint32_t i = 0; i < 4u; ++i) {
        (void)process.memory().wr8(hdc_out + i, 0u);
    }
    check(call_v(process, offscreen, 0x44u, hdc_out) == kSOk &&
              guest_u32(process, hdc_out) != 0u,
          "ddraw: GetDC returns a GDI DC handle");
    const std::uint32_t hdc = guest_u32(process, hdc_out);
    check(call_v(process, offscreen, 0x68u, hdc) == kSOk,
          "ddraw: ReleaseDC balances GetDC");

    // GetDC -> GDI TextOutA -> ReleaseDC: the bound DC rasterizes glyph
    // coverage into the same pixels that Lock/Blt/Flip see.  OPAQUE fills the
    // glyph cell background; TRANSPARENT blends with the current pixels.
    const std::uint32_t text_ea = kScratch + 0x700u;
    const std::uint32_t text_lock_desc = kScratch + 0x740u;
    (void)process.memory().wr8(text_ea, static_cast<std::uint8_t>('A'));
    const auto fill_surface = [&](std::uint32_t surface, std::uint32_t w,
                                  std::uint32_t h, std::uint32_t bpp,
                                  std::uint32_t value) -> bool {
        for (std::uint32_t i = 0; i < 108u; ++i) {
            (void)process.memory().wr8(text_lock_desc + i, 0u);
        }
        (void)process.memory().wr32(text_lock_desc, 108u);
        if (call_v(process, surface, 0x64u, 0u, text_lock_desc, 0u, 0u) !=
            kSOk) {
            return false;
        }
        const std::uint32_t ptr = guest_u32(process, text_lock_desc + 36u);
        for (std::uint32_t y = 0; y < h; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) {
                if (bpp == 32u) {
                    (void)process.memory().wr32(ptr + (y * w + x) * 4u, value);
                } else {
                    (void)process.memory().wr16(
                        ptr + (y * w + x) * 2u,
                        static_cast<std::uint16_t>(value));
                }
            }
        }
        return call_v(process, surface, 0x80u, ptr) == kSOk;
    };
    const auto get_surface_dc = [&](std::uint32_t surface) -> std::uint32_t {
        for (std::uint32_t i = 0; i < 4u; ++i) {
            (void)process.memory().wr8(hdc_out + i, 0u);
        }
        if (call_v(process, surface, 0x44u, hdc_out) != kSOk) return 0u;
        return guest_u32(process, hdc_out);
    };

    // TRANSPARENT: glyph coverage blends red into the sentinel pixels and
    // leaves the rest untouched.
    check(fill_surface(offscreen, 64u, 64u, 32u, 0x11223344u),
          "ddraw: fill 32bpp surface sentinel");
    const std::uint32_t text_hdc = get_surface_dc(offscreen);
    check(text_hdc != 0u, "ddraw: GetDC for TextOutA returns a DC");
    (void)process.memory().wr32(text_lock_desc, 108u);
    check(call_v(process, offscreen, 0x64u, 0u, text_lock_desc, 0u, 0u) ==
              kSurfaceBusy,
          "ddraw: Lock with an outstanding DC -> DDERR_SURFACEBUSY");
    check(win32::gdi32::SetBkMode(*thread, text_hdc, 1u) == 2u,
          "ddraw: SetBkMode(TRANSPARENT) returns the old OPAQUE mode");
    check(win32::gdi32::SetTextColor(*thread, text_hdc, 0x000000FFu) ==
              0x00FFFFFFu,
          "ddraw: SetTextColor returns the old white color");
    check(win32::gdi32::TextOutA(*thread, text_hdc, 0u, 0u, text_ea, 1u) == 1u,
          "ddraw: TextOutA on the surface-bound DC succeeds");
    check(call_v(process, offscreen, 0x68u, text_hdc) == kSOk,
          "ddraw: ReleaseDC after TextOutA");
    (void)process.memory().wr32(text_lock_desc, 108u);
    check(call_v(process, offscreen, 0x64u, 0u, text_lock_desc, 0u, 0u) ==
              kSOk,
          "ddraw: Lock surface to inspect TextOutA pixels");
    {
        const std::uint32_t ptr = guest_u32(process, text_lock_desc + 36u);
        std::uint32_t changed = 0u;
        std::uint32_t red_strong = 0u;
        std::uint32_t bad = 0u;
        for (std::uint32_t y = 0; y < 64u; ++y) {
            for (std::uint32_t x = 0; x < 64u; ++x) {
                const std::uint32_t p =
                    guest_u32(process, ptr + (y * 64u + x) * 4u);
                if (p == 0x11223344u) continue;
                ++changed;
                const std::uint32_t r = (p >> 16) & 0xFFu;
                const std::uint32_t g = (p >> 8) & 0xFFu;
                const std::uint32_t b = p & 0xFFu;
                if (r < 0x22u || g > 0x33u || b > 0x44u) ++bad;
                if (r >= 0x80u) ++red_strong;
            }
        }
        check(changed > 0u && red_strong > 0u && bad == 0u,
              "ddraw: TextOutA(TRANSPARENT) blends red glyph coverage into pixels");
        check(guest_u32(process, ptr + (63u * 64u + 63u) * 4u) == 0x11223344u,
              "ddraw: transparent TextOutA leaves untouched pixels unchanged");
        check(call_v(process, offscreen, 0x80u, ptr) == kSOk,
              "ddraw: Unlock after transparent TextOutA");
    }

    // OPAQUE: the glyph cell background is painted with bk_color (black), and
    // the glyph is blended on top.
    check(fill_surface(offscreen, 64u, 64u, 32u, 0x11223344u),
          "ddraw: refill 32bpp surface sentinel");
    const std::uint32_t opaque_hdc = get_surface_dc(offscreen);
    check(opaque_hdc != 0u, "ddraw: GetDC for OPAQUE TextOutA");
    check(win32::gdi32::SetBkMode(*thread, opaque_hdc, 2u) == 2u,
          "ddraw: fresh surface DC defaults to OPAQUE background mode");
    check(win32::gdi32::SetTextColor(*thread, opaque_hdc, 0x000000FFu) != 0u,
          "ddraw: SetTextColor(red) for opaque text");
    check(win32::gdi32::TextOutA(*thread, opaque_hdc, 2u, 3u, text_ea, 1u) ==
              1u,
          "ddraw: TextOutA(OPAQUE) succeeds");
    check(call_v(process, offscreen, 0x68u, opaque_hdc) == kSOk,
          "ddraw: ReleaseDC after opaque TextOutA");
    (void)process.memory().wr32(text_lock_desc, 108u);
    check(call_v(process, offscreen, 0x64u, 0u, text_lock_desc, 0u, 0u) ==
              kSOk,
          "ddraw: Lock surface after opaque TextOutA");
    {
        const std::uint32_t ptr = guest_u32(process, text_lock_desc + 36u);
        std::uint32_t changed = 0u;
        std::uint32_t black_bg = 0u;
        std::uint32_t red_strong = 0u;
        for (std::uint32_t y = 0; y < 64u; ++y) {
            for (std::uint32_t x = 0; x < 64u; ++x) {
                const std::uint32_t p =
                    guest_u32(process, ptr + (y * 64u + x) * 4u);
                if (p == 0x11223344u) continue;
                ++changed;
                if ((p & 0x00FFFFFFu) == 0u) ++black_bg;
                if (((p >> 16) & 0xFFu) >= 0x80u) ++red_strong;
            }
        }
        check(changed > 0u && black_bg > 0u && red_strong > 0u,
              "ddraw: TextOutA(OPAQUE) fills the cell background and blends the glyph");
        check(guest_u32(process, ptr) == 0x11223344u,
              "ddraw: opaque TextOutA at (2,3) leaves pixel (0,0) untouched");
        check(call_v(process, offscreen, 0x80u, ptr) == kSOk,
              "ddraw: Unlock after opaque TextOutA");
    }

    // 16bpp RGB565 surface: the same DC binding packs channels through the
    // surface masks.
    const std::uint32_t surf16_desc = kScratch + 0x7C0u;
    const std::uint32_t surf16_out = kScratch + 0x830u;
    make_desc(surf16_desc, 32u, 32u, 0x00000040u);
    (void)process.memory().wr32(surf16_desc + 4u, 7u | 0x1000u);
    (void)process.memory().wr32(surf16_desc + 72u + 12u, 16u);
    check(call_v(process, device, 0x18u, surf16_desc, surf16_out, 0u) == kSOk,
          "ddraw: CreateSurface(16bpp offscreen) succeeds");
    const std::uint32_t surf16 = guest_u32(process, surf16_out);
    check(surf16 != 0u && fill_surface(surf16, 32u, 32u, 16u, 0x1234u),
          "ddraw: fill 16bpp surface sentinel");
    const std::uint32_t hdc16 = get_surface_dc(surf16);
    check(hdc16 != 0u, "ddraw: GetDC for 16bpp surface");
    check(win32::gdi32::SetBkMode(*thread, hdc16, 2u) == 2u &&
              win32::gdi32::TextOutA(*thread, hdc16, 0u, 0u, text_ea, 1u) ==
                  1u,
          "ddraw: TextOutA on 16bpp surface DC");
    check(call_v(process, surf16, 0x68u, hdc16) == kSOk,
          "ddraw: ReleaseDC after 16bpp TextOutA");
    (void)process.memory().wr32(text_lock_desc, 108u);
    check(call_v(process, surf16, 0x64u, 0u, text_lock_desc, 0u, 0u) == kSOk,
          "ddraw: Lock 16bpp surface after TextOutA");
    {
        const std::uint32_t ptr = guest_u32(process, text_lock_desc + 36u);
        std::uint32_t changed = 0u;
        std::uint32_t red_strong = 0u;
        std::uint32_t black_bg = 0u;
        for (std::uint32_t i = 0; i < 32u * 32u; ++i) {
            const auto word = process.memory().rd16(ptr + i * 2u);
            const std::uint32_t p = word.value_or(0x1234u);
            if (p == 0x1234u) continue;
            ++changed;
            if ((p & 0xF800u) >= 0x8000u) ++red_strong;
            if ((p & 0x7FFFu) == 0u) ++black_bg;
        }
        check(changed > 0u && red_strong > 0u && black_bg > 0u,
              "ddraw: 16bpp TextOutA writes RGB565 glyph/background pixels");
        check(call_v(process, surf16, 0x80u, ptr) == kSOk,
              "ddraw: Unlock 16bpp surface");
    }
    check(call_v(process, surf16, 0x08u) == 0u &&
              !process.com().find(surf16),
          "ddraw: 16bpp surface release");

    // Destroying a surface with an outstanding GetDC unbinds/deletes the DC;
    // later TextOutA on that stale HDC fails instead of writing freed pixels.
    const std::uint32_t dead_desc = kScratch + 0x860u;
    const std::uint32_t dead_out = kScratch + 0x8E0u;
    make_desc(dead_desc, 16u, 16u, 0x00000040u);
    check(call_v(process, device, 0x18u, dead_desc, dead_out, 0u) == kSOk,
          "ddraw: CreateSurface(extra) succeeds");
    const std::uint32_t dead_surface = guest_u32(process, dead_out);
    check(dead_surface != 0u, "ddraw: extra surface object");
    const std::uint32_t dead_hdc = get_surface_dc(dead_surface);
    check(dead_hdc != 0u, "ddraw: GetDC on extra surface");
    check(call_v(process, dead_surface, 0x08u) == 0u &&
              !process.com().find(dead_surface),
          "ddraw: release surface with an outstanding DC");
    check(call_v(process, offscreen, 0x68u, dead_hdc) == kInvalidObject,
          "ddraw: ReleaseDC on a destroyed surface -> DDERR_INVALIDOBJECT");
    if (!g_exe_path.empty()) {
        check_death_surface_missing(g_exe_path.c_str());
    }

    // Flip: primary present succeeds, offscreen is not flippable.
    check(call_v(process, primary, 0x2Cu, 0u, 0u) == kSOk,
          "ddraw: Flip(primary) succeeds");
    check(call_v(process, offscreen, 0x2Cu, 0u, 0u) == kNotFlippable,
          "ddraw: Flip(offscreen) -> DDERR_NOTFLIPPABLE");

    // Releasing the surface objects frees their pixels and state; the device
    // state remains (shared by any later IDirectDraw2 object).
    check(call_v(process, primary, 0x08u) == 0u &&
              !process.com().find(primary),
          "ddraw: primary release destroys the surface");
    check(call_v(process, offscreen, 0x08u) == 0u &&
              !process.com().find(offscreen),
          "ddraw: offscreen release destroys the surface");
    check(same_heap_usage(process.heap().stats(), before_surfaces),
          "ddraw: surface pixels/state/objects are released");
    check(call_v(process, device, 0x08u) == 0u && !process.com().find(device),
          "ddraw: device object release at zero");

}

void mark_time_proc_defaults() {
    g_time_uid.store(0u);
    g_time_msg.store(0xFFFFFFFFu);
    g_time_user.store(0u);
    g_time_dw1.store(1u);
    g_time_dw2.store(1u);
}

void guard_user32() {
    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    process.set_guest_fn_lookup(&synthetic_lookup);
    (void)setup_process(process, "user32");
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    register_callback(kWndProcEa, &synthetic_wnd_proc);

    const std::uint32_t class_ea = kScratch + 0x10u;
    const std::uint32_t name_ea = kScratch + 0x80u;
    put_ansi(process, name_ea, "GuardClass");
    for (std::uint32_t i = 0; i < 48u; ++i) {
        (void)process.memory().wr8(class_ea + i, 0u);
    }
    put_u32(process, class_ea + 4u, 3u);
    put_u32(process, class_ea + 8u, kWndProcEa);
    put_u32(process, class_ea + 40u, name_ea);
    const std::uint32_t atom =
        win32::user32::RegisterClassExA(*thread, class_ea);
    check(atom != 0u, "user32: RegisterClassExA returns an atom");

    g_wnd_events.clear();
    g_wm_create_result = 0u;
    const std::uint32_t hwnd = win32::user32::CreateWindowExA(
        *thread, 0u, atom, 0u, 0u, 0u, 0u, 200u, 100u, 0u, 0u, 0u, 0x1234u);
    check(hwnd != 0u, "user32: CreateWindowExA succeeds");
    check(!g_wnd_events.empty() && g_wnd_events[0].msg == 0x0001u &&
              g_wnd_events[0].wparam == 0u && g_wnd_events[0].lparam == 0u,
          "user32: CreateWindowExA sends WM_CREATE synchronously");

    // WM_CREATE returning -1 destroys the window.
    const std::uint32_t failed_hwnd = hwnd + 4u;
    g_wm_create_result = 0xFFFFFFFFu;
    check(win32::user32::CreateWindowExA(*thread, 0u, atom, 0u, 0u, 0u, 0u,
                                         200u, 100u, 0u, 0u, 0u, 0u) == 0u,
          "user32: CreateWindowExA returns 0 when WM_CREATE returns -1");
    check(win32::user32::GetWindowLongA(
              *thread, failed_hwnd, static_cast<std::uint32_t>(-21)) == 0u &&
              thread->last_error == 1400u,
          "user32: -1 WM_CREATE destroyed the window");
    g_wm_create_result = 0u;

    // ShowWindow sends WM_SIZE only for nCmdShow != 0 and returns the old
    // visibility.
    g_wnd_events.clear();
    check(win32::user32::ShowWindow(*thread, hwnd, 5u) == 0u,
          "user32: ShowWindow returns the previous visibility (hidden)");
    bool saw_size = false;
    for (const WndEvent& ev : g_wnd_events) {
        if (ev.msg == 0x0005u && ev.wparam == 0u &&
            ev.lparam == ((100u << 16) | 200u)) {
            saw_size = true;
        }
    }
    check(saw_size, "user32: ShowWindow(cmd!=0) sends WM_SIZE(client size)");
    g_wnd_events.clear();
    check(win32::user32::ShowWindow(*thread, hwnd, 0u) == 1u &&
              g_wnd_events.empty(),
          "user32: ShowWindow(SW_HIDE) returns 1 and sends no WM_SIZE");

    // UpdateWindow sends WM_PAINT only while the update region is non-empty.
    g_wnd_events.clear();
    check(win32::user32::InvalidateRect(*thread, hwnd, 0u, 1u) == 1u,
          "user32: InvalidateRect succeeds");
    check(win32::user32::UpdateWindow(*thread, hwnd) == 1u &&
              g_wnd_events.size() == 1u && g_wnd_events[0].msg == 0x000Fu,
          "user32: UpdateWindow sends WM_PAINT for a non-empty update region");
    g_wnd_events.clear();
    check(win32::user32::UpdateWindow(*thread, hwnd) == 1u &&
              g_wnd_events.empty(),
          "user32: UpdateWindow sends no WM_PAINT for an empty region");

    // SetTimer -> PeekMessageA synthesizes WM_TIMER after uElapse.
    const std::uint32_t msg_ea = kScratch + 0x200u;
    const std::uint32_t timer_id =
        win32::user32::SetTimer(*thread, hwnd, 0u, 20u, 0u);
    check(timer_id == 0x00010001u,
          "user32: SetTimer(id 0) allocates 0x00010001");
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 0u,
          "user32: timer is not due immediately");
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea) == hwnd &&
              guest_u32(process, msg_ea + 4u) == 0x0113u &&
              guest_u32(process, msg_ea + 8u) == timer_id,
          "user32: PeekMessageA pumps a due timer as WM_TIMER(hwnd,id)");
    check(win32::user32::KillTimer(*thread, hwnd, timer_id) == 1u,
          "user32: KillTimer removes the timer");
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 0u,
          "user32: killed timer produces no further WM_TIMER");

    // Periodic timer reschedules; uElapse == 0 behaves as one-shot.
    check(win32::user32::SetTimer(*thread, hwnd, 77u, 15u, 0u) == 77u,
          "user32: SetTimer with explicit id");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea + 4u) == 0x0113u &&
              guest_u32(process, msg_ea + 8u) == 77u,
          "user32: periodic timer fires");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea + 4u) == 0x0113u &&
              guest_u32(process, msg_ea + 8u) == 77u,
          "user32: periodic timer reschedules");
    check(win32::user32::KillTimer(*thread, hwnd, 77u) == 1u,
          "user32: KillTimer removes the periodic timer");
    check(win32::user32::SetTimer(*thread, hwnd, 88u, 0u, 0u) == 88u,
          "user32: SetTimer(uElapse 0) accepted as one-shot");
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea + 8u) == 88u,
          "user32: one-shot timer fires on the next pump");
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 0u,
          "user32: one-shot timer does not reschedule");

    // lift semantics: a non-NULL lpTimerFunc is ignored (not resolved or
    // called) and the pump still posts WM_TIMER.
    check(win32::user32::SetTimer(*thread, hwnd, 99u, 15u, kTimerProcEa) == 99u,
          "user32: SetTimer with non-NULL lpTimerFunc records the timer");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea + 4u) == 0x0113u &&
              guest_u32(process, msg_ea + 8u) == 99u,
          "user32: non-NULL lpTimerFunc still posts WM_TIMER (lift deviation)");
    check(win32::user32::KillTimer(*thread, hwnd, 99u) == 1u,
          "user32: KillTimer removes the lpTimerFunc timer");

    // WaitMessage pumps non-blocking SDL host events and due timers.  Push an
    // SDL quit event and verify it reaches the thread queue through
    // WaitMessage alone (GetQueueStatus does not pump SDL events).
    check(win32::user32::GetQueueStatus(*thread, 0x0008u) == 0u,
          "user32: queue is empty before SDL_PushEvent");
    SDL_Event quit_event{};
    quit_event.type = SDL_EVENT_QUIT;
    check(SDL_PushEvent(&quit_event),
          "user32: SDL_PushEvent(QUIT) queues a host event");
    check(win32::user32::WaitMessage(*thread) == 1u,
          "user32: WaitMessage returns TRUE");
    check(win32::user32::GetQueueStatus(*thread, 0x0008u) == 0x00080000u,
          "user32: WaitMessage pumped the SDL event into the thread queue");
    check(win32::user32::PeekMessageA(*thread, msg_ea, 0u, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea) == 0u &&
              guest_u32(process, msg_ea + 4u) == 0x0012u,
          "user32: WaitMessage-pumped SDL quit becomes WM_QUIT");
    check(win32::user32::SetTimer(*thread, hwnd, 66u, 15u, 0u) == 66u,
          "user32: SetTimer for WaitMessage timer observation");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    check(win32::user32::WaitMessage(*thread) == 1u,
          "user32: WaitMessage returns TRUE with a due timer");
    check((win32::user32::GetQueueStatus(*thread, 0x0010u) & 0x00100000u) != 0u,
          "user32: WaitMessage pumped the due timer into the queue");
    check(win32::user32::PeekMessageA(*thread, msg_ea, hwnd, 0u, 0u, 1u) == 1u &&
              guest_u32(process, msg_ea + 4u) == 0x0113u &&
              guest_u32(process, msg_ea + 8u) == 66u,
          "user32: WaitMessage-pumped timer is WM_TIMER(hwnd,id)");
    check(win32::user32::KillTimer(*thread, hwnd, 66u) == 1u,
          "user32: KillTimer removes the WaitMessage timer");

    // DestroyWindow sends WM_DESTROY before removing the window.
    g_wnd_events.clear();
    check(win32::user32::DestroyWindow(*thread, hwnd) == 1u &&
              !g_wnd_events.empty() && g_wnd_events.back().msg == 0x0002u,
          "user32: DestroyWindow sends WM_DESTROY");
    check(win32::user32::DestroyWindow(*thread, hwnd) == 0u &&
              thread->last_error == 1400u,
          "user32: DestroyWindow on an unknown hwnd fails");
}

void guard_winmm() {
    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    process.set_guest_fn_lookup(&synthetic_lookup);
    (void)setup_process(process, "winmm");
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    register_callback(kTimeProcEa, &synthetic_time_proc);

    g_time_calls.store(0u);
    mark_time_proc_defaults();

    // Invalid parameters fail with 0, never register a silent timer.
    check(win32::winmm::timeSetEvent(*thread, 0u, 0u, kTimeProcEa, 0u, 0u) ==
              0u,
          "winmm: timeSetEvent(delay 0) returns 0");
    check(win32::winmm::timeSetEvent(*thread, 20u, 0u, 0u, 0u, 0u) == 0u,
          "winmm: timeSetEvent(NULL proc) returns 0");
    check(win32::winmm::timeSetEvent(*thread, 20u, 0u, kTimeProcEa, 0u, 0x10u) ==
              0u,
          "winmm: TIME_CALLBACK_EVENT_SET returns 0");
    check(win32::winmm::timeSetEvent(*thread, 20u, 0u, kTimeProcEa, 0u, 0x400u) ==
              0u,
          "winmm: unknown event bits return 0");
    check(win32::winmm::timeKillEvent(*thread, 123456u) == 11u,
          "winmm: timeKillEvent(unknown id) returns MMSYSERR_INVALIDPARAM");

    // One-shot callback: args uID/uMsg/dwUser/dw1/dw2 and thread binding.
    const std::uint32_t oneshot = win32::winmm::timeSetEvent(
        *thread, 15u, 0u, kTimeProcEa, 0xABC001u, 0u);
    check(oneshot != 0u, "winmm: timeSetEvent(one-shot) returns an id");
    check(wait_until([] { return g_time_calls.load() >= 1u; }, 2000),
          "winmm: one-shot TimeProc callback fires");
    check(g_time_uid.load() == oneshot &&
              g_time_msg.load() == 0u &&
              g_time_user.load() == 0xABC001u &&
              g_time_dw1.load() == 0u &&
              g_time_dw2.load() == 0u,
          "winmm: TimeProc receives uID/uMsg=0/dwUser/dw1=0/dw2=0");
    check(g_time_bound.load() && g_time_fs.load(),
          "winmm: TimeProc runs with a bound ThreadCtx and guest TEB");
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    check(g_time_calls.load() == 1u,
          "winmm: one-shot callback fires exactly once");

    // Periodic callback reschedules until timeKillEvent.
    const std::uint32_t periodic = win32::winmm::timeSetEvent(
        *thread, 12u, 0u, kTimeProcEa, 0xABC002u, 0x0001u);
    check(periodic != 0u, "winmm: timeSetEvent(periodic) returns an id");
    check(wait_until([] { return g_time_calls.load() >= 4u; }, 3000),
          "winmm: periodic TimeProc fires repeatedly");
    check(win32::winmm::timeKillEvent(*thread, periodic) == 0u,
          "winmm: timeKillEvent(periodic) returns TIMERR_NOERROR");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const std::uint32_t stable = g_time_calls.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    check(g_time_calls.load() == stable,
          "winmm: no callback after timeKillEvent returns");

    // TIME_KILL_SYNCHRONOUS self-kill from inside the callback must not
    // deadlock (the service thread never waits on itself).
    g_sync_kill_uid.store(0u);
    g_sync_kill_result.store(0xFFFFFFFFu);
    const std::uint32_t sync_timer = win32::winmm::timeSetEvent(
        *thread, 12u, 0u, kTimeProcEa, 0xABC003u, 0x0001u | 0x0100u);
    check(sync_timer != 0u, "winmm: TIME_KILL_SYNCHRONOUS timer armed");
    g_sync_kill_uid.store(sync_timer);
    check(wait_until(
              [] {
                  return g_sync_kill_result.load() != 0xFFFFFFFFu;
              },
              3000),
          "winmm: synchronous self-kill completes from inside the callback");
    check(g_sync_kill_result.load() == 0u,
          "winmm: callback's timeKillEvent returns 0");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const std::uint32_t after_sync = g_time_calls.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    check(g_time_calls.load() == after_sync,
          "winmm: timer killed inside its callback does not fire again");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 0 && argv[0] != nullptr) g_exe_path = argv[0];
    if (argc == 2 && std::string(argv[1]) == "--death-surface-missing") {
        return run_death_surface_missing();
    }
    // Pure guard: keep the user32 window tests independent of a host display.
#if defined(_WIN32)
    _putenv_s("SDL_VIDEODRIVER", "dummy");
#else
    setenv("SDL_VIDEODRIVER", "dummy", 1);
#endif
    guard_ddraw();
    guard_user32();
    guard_winmm();
    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine win32 semantics guard: all checks passed\n");
    return 0;
}
