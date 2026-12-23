// Pure COM guard for d3d9.dll Batch 1a/1b.
//
// Covers the guest-visible COM object layout (vtable/refcount), rt::resolve_fn
// dispatch through generated vtable tokens, IDirect3D9 queries, the
// Direct3DCreate9Ex failure path, refcount-zero destruction, the
// signature-mismatch fail-closed path, and the Batch 1b core device/resource
// state machines (device state, texture pixels, surface views, vertex/index
// buffers, sprite state, and heap-accounting cleanup).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <sstream>
#include <string>

#include "runtime/address_layout.h"
#include "runtime/com.h"
#include "runtime/dynamic_dispatch.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/win32/d3d9_com.h"
#include "win32_com_thunks.hpp"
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

constexpr std::uint32_t kSdkVersion = 32u;
constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kNotAvailable = 0x8876086Au;
constexpr std::uint32_t kDeviceInvalid = 0x88760868u;
constexpr std::uint32_t kScratch = 0x00600000u;
constexpr std::uint32_t kScratchBytes = 0x4000u;

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
constexpr std::uint8_t kIidDirect3D9[16] = {
    0xCA, 0xCB, 0xBD, 0x81, 0xD4, 0x64, 0x6D, 0x42,
    0xAE, 0x8D, 0xAD, 0x01, 0x47, 0xF4, 0x27, 0x5C};

int g_failures = 0;
int g_zero_calls = 0;
std::uint32_t g_zero_user = 0;

void check(bool condition, const std::string& label) {
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s\n", label.c_str());
}

void on_zero_callback(ThreadCtx&, std::uint32_t user) {
    ++g_zero_calls;
    g_zero_user = user;
}

std::uint32_t guest_u32(ProcessState& process, std::uint32_t ea) {
    const auto value = process.memory().rd32(ea);
    return value.has_value() ? *value : 0u;
}

std::uint32_t vtable_token(ProcessState& process, std::uint32_t obj,
                           std::uint32_t offset) {
    const auto vtable = process.memory().rd32(obj);
    if (!vtable.has_value()) return 0u;
    const auto token = process.memory().rd32(*vtable + offset);
    return token.has_value() ? *token : 0u;
}

template <typename... Args>
std::uint32_t call_v(ProcessState& process, std::uint32_t obj,
                     std::uint32_t offset, Args... args) {
    auto* fn = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, Args...)>(vtable_token(process, obj, offset));
    return fn(obj, args...);
}

void write_iid(ProcessState& process, std::uint32_t ea,
               const std::uint8_t (&iid)[16]) {
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)process.memory().wr8(ea + i, iid[i]);
    }
}

void write_present_params(ProcessState& process, std::uint32_t ea,
                          std::uint32_t width, std::uint32_t height,
                          std::uint32_t format = 21u,
                          std::uint32_t count = 1u,
                          std::uint32_t multisample = 0u,
                          std::uint32_t swap_effect = 1u,
                          std::uint32_t windowed = 1u,
                          std::uint32_t auto_depth = 1u,
                          std::uint32_t depth_format = 75u,
                          std::uint32_t flags = 1u,
                          std::uint32_t interval = 0x80000000u) {
    for (std::uint32_t i = 0; i < 56u; ++i) {
        (void)process.memory().wr8(ea + i, 0u);
    }
    (void)process.memory().wr32(ea + 0u, width);
    (void)process.memory().wr32(ea + 4u, height);
    (void)process.memory().wr32(ea + 8u, format);
    (void)process.memory().wr32(ea + 12u, count);
    (void)process.memory().wr32(ea + 16u, multisample);
    (void)process.memory().wr32(ea + 20u, 0u);
    (void)process.memory().wr32(ea + 24u, swap_effect);
    (void)process.memory().wr32(ea + 28u, 0u);
    (void)process.memory().wr32(ea + 32u, windowed);
    (void)process.memory().wr32(ea + 36u, auto_depth);
    (void)process.memory().wr32(ea + 40u, depth_format);
    (void)process.memory().wr32(ea + 44u, flags);
    (void)process.memory().wr32(ea + 48u, 0u);
    (void)process.memory().wr32(ea + 52u, interval);
}

bool same_heap_usage(const GuestHeap::Stats& a, const GuestHeap::Stats& b) {
    return a.allocated_bytes == b.allocated_bytes &&
           a.allocated_blocks == b.allocated_blocks;
}

int run_death_case(const char* case_name, const char* token_text) {
    const std::uint32_t token = static_cast<std::uint32_t>(
        std::strtoul(token_text, nullptr, 0));
    if (std::string(case_name) == "sig_mismatch") {
        // AddRef's token is a U32(U32) thunk; a U32(U32,U32) expected
        // signature must fail closed inside resolve_fn.
        (void)dynamic_dispatch::resolve_fn<
            std::uint32_t(std::uint32_t, std::uint32_t)>(token);
        return 0;
    }
    if (std::string(case_name) == "unaligned_token") {
        (void)dynamic_dispatch::resolve_fn<std::uint32_t(std::uint32_t)>(
            layout::kComThunkBase + 8u);
        return 0;
    }
    if (std::string(case_name) == "trap_slot") {
        // Auto-generated COM trap wrappers accept only `this`; invoking one
        // must print the vtable trap diagnostic and abort.
        auto* trap = dynamic_dispatch::resolve_fn<std::uint32_t(std::uint32_t)>(
            token);
        (void)trap(0u);
        return 0;
    }
    return 2;
}

void check_death_case(const char* exe_path, const char* case_name,
                      std::uint32_t token,
                      std::initializer_list<const char*> needles) {
    const std::filesystem::path log =
        std::filesystem::temp_directory_path() /
        (std::string("age_engine_d3d9_com_death_") + case_name + ".log");
    std::error_code ec;
    std::filesystem::remove(log, ec);
    const std::string inner = "\"" + std::string(exe_path) + "\" --death " +
                              case_name + " " + std::to_string(token) +
                              " 2> \"" + log.string() + "\"";
#ifdef _WIN32
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    const int rc = std::system(command.c_str());
    check(rc != 0, std::string("resolve_fn ") + case_name +
                       ": child aborts with non-zero exit");
    std::ifstream in(log, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    for (const char* needle : needles) {
        check(text.find(needle) != std::string::npos,
              std::string("resolve_fn ") + case_name +
                  ": diagnostic contains " + needle);
    }
    std::filesystem::remove(log, ec);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--death") {
        return run_death_case(argv[2], argv[3]);
    }

    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    const std::uint32_t heap = process.memory().virtual_alloc(
        layout::kGuestHeapBase, layout::kGuestHeapSize,
        MemoryArena::AllocMode::Reserve, MemoryProtection::ReadWrite);
    check(heap == layout::kGuestHeapBase,
          "layout: guest heap reserved at kGuestHeapBase");
    const std::uint32_t scratch = process.memory().virtual_alloc(
        kScratch, kScratchBytes, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(scratch == kScratch, "layout: scratch region committed");

    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    auto& com = process.com();
    auto& memory = process.memory();
    auto& heap_allocator = process.heap();

    // ------------------------------------------------------------------
    // Direct3DCreate9 and object/vtable layout
    // ------------------------------------------------------------------
    check(win32::d3d9::Direct3DCreate9(*thread, 31u) == 0u,
          "Direct3DCreate9: SDKVersion 31 returns NULL");
    check(win32::d3d9::Direct3DCreate9(*thread, 0u) == 0u,
          "Direct3DCreate9: SDKVersion 0 returns NULL");
    const std::uint32_t obj =
        win32::d3d9::Direct3DCreate9(*thread, kSdkVersion);
    check(obj != 0u, "Direct3DCreate9: SDKVersion 32 returns an object");
    check(com.find(obj), "object: registry knows the returned EA");
    check(com.iface_of(obj) == "IDirect3D9",
          "object: interface name is IDirect3D9");
    check(com.ref_count(obj) == 1u, "object: initial refcount is 1");
    const auto vtable = memory.rd32(obj);
    check(vtable.has_value() && *vtable != 0u,
          "object: [obj+0] is the guest vtable EA");
    check(memory.rd32(obj + 4u).has_value() &&
              *memory.rd32(obj + 4u) == 1u,
          "object: guest [obj+4] refcount is 1");
    if (vtable.has_value()) {
        check(heap_allocator.block_size(*vtable) >= 17u * 4u,
              "object: vtable block covers 17 slots");
        std::set<std::uint32_t> tokens;
        for (std::uint32_t slot = 0; slot < 17u; ++slot) {
            const std::uint32_t token = vtable_token(process, obj, slot * 4u);
            check(token >= layout::kComThunkBase &&
                      token < layout::kComThunkEnd &&
                      (token & (layout::kComThunkStride - 1u)) == 0u,
                  "vtable: slot token is aligned and in the COM range");
            tokens.insert(token);
        }
        check(tokens.size() == 17u, "vtable: all 17 tokens are distinct");
    }

    // ------------------------------------------------------------------
    // resolve_fn through the guest vtable: AddRef / Release
    // ------------------------------------------------------------------
    const std::uint32_t addref_token =
        vtable_token(process, obj, 0x04u);
    const std::uint32_t release_token =
        vtable_token(process, obj, 0x08u);
    auto* add_ref = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t)>(addref_token);
    auto* release = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t)>(release_token);
    check(add_ref(obj) == 2u, "AddRef: returns the new count 2");
    check(com.ref_count(obj) == 2u &&
              guest_u32(process, obj + 4u) == 2u,
          "AddRef: host mirror and guest [obj+4] both become 2");
    check(release(obj) == 1u, "Release: returns the remaining count 1");
    check(com.ref_count(obj) == 1u &&
              guest_u32(process, obj + 4u) == 1u,
          "Release: host mirror and guest [obj+4] both become 1");

    // ------------------------------------------------------------------
    // QueryInterface
    // ------------------------------------------------------------------
    auto* query_interface = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x00u));
    write_iid(process, scratch + 0x180u, kIidDirect3D9);
    (void)memory.wr32(scratch + 0x1A0u, 0xDEADBEEFu);
    check(query_interface(obj, scratch + 0x180u, scratch + 0x1A0u) == kSOk,
          "QueryInterface(IID_IDirect3D9): S_OK");
    check(guest_u32(process, scratch + 0x1A0u) == obj &&
              com.ref_count(obj) == 2u,
          "QueryInterface(IID_IDirect3D9): ppv=self, refcount+1");
    check(release(obj) == 1u, "QueryInterface: release restored refcount");
    write_iid(process, scratch + 0x1B0u, kIidUnknown);
    (void)memory.wr32(scratch + 0x1C0u, 0xDEADBEEFu);
    check(query_interface(obj, scratch + 0x1B0u, scratch + 0x1C0u) == kSOk,
          "QueryInterface(IID_IUnknown): S_OK");
    check(guest_u32(process, scratch + 0x1C0u) == obj &&
              com.ref_count(obj) == 2u,
          "QueryInterface(IID_IUnknown): ppv=self, refcount+1");
    check(release(obj) == 1u, "QueryInterface(IID_IUnknown): release");
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr8(scratch + 0x1D0u + i, 0xFFu);
    }
    (void)memory.wr32(scratch + 0x1E0u, 0xAAAAAAAAu);
    check(query_interface(obj, scratch + 0x1D0u, scratch + 0x1E0u) ==
              kNoInterface,
          "QueryInterface(bogus IID): E_NOINTERFACE");
    check(guest_u32(process, scratch + 0x1E0u) == 0u &&
              com.ref_count(obj) == 1u,
          "QueryInterface(bogus IID): ppv cleared, refcount unchanged");

    // ------------------------------------------------------------------
    // IDirect3D9 queries through resolve_fn
    // ------------------------------------------------------------------
    auto* get_adapter_count = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t)>(
        vtable_token(process, obj, 0x10u));
    check(get_adapter_count(obj) == 1u, "GetAdapterCount: one adapter");

    auto* get_adapter_mode_count = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x18u));
    check(get_adapter_mode_count(obj, 0u, 22u) == 15u,
          "GetAdapterModeCount: X8R8G8B8 has 15 modes");
    check(get_adapter_mode_count(obj, 1u, 22u) == kInvalidCall,
          "GetAdapterModeCount: bad adapter is INVALIDCALL");
    check(get_adapter_mode_count(obj, 0u, 999u) == 0u,
          "GetAdapterModeCount: unknown format has 0 modes");

    auto* enum_adapter_modes = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
        std::uint32_t)>(vtable_token(process, obj, 0x1Cu));
    check(enum_adapter_modes(obj, 0u, 22u, 0u, scratch + 0x40u) == kSOk,
          "EnumAdapterModes: mode 0 S_OK");
    check(guest_u32(process, scratch + 0x40u) == 640u &&
              guest_u32(process, scratch + 0x44u) == 480u &&
              guest_u32(process, scratch + 0x48u) == 60u &&
              guest_u32(process, scratch + 0x4Cu) == 22u,
          "EnumAdapterModes: writes 640x480/60/X8R8G8B8");
    check(enum_adapter_modes(obj, 0u, 22u, 15u, scratch + 0x40u) ==
              kInvalidCall,
          "EnumAdapterModes: out-of-range mode is INVALIDCALL");

    auto* get_adapter_display_mode = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x20u));
    check(get_adapter_display_mode(obj, 0u, scratch + 0x20u) == kSOk,
          "GetAdapterDisplayMode: S_OK");
    check(guest_u32(process, scratch + 0x20u) == 1280u &&
              guest_u32(process, scratch + 0x24u) == 720u &&
              guest_u32(process, scratch + 0x28u) == 60u &&
              guest_u32(process, scratch + 0x2Cu) == 22u,
          "GetAdapterDisplayMode: writes 1280x720/60/X8R8G8B8");
    check(get_adapter_display_mode(obj, 1u, scratch + 0x20u) == kInvalidCall,
          "GetAdapterDisplayMode: bad adapter is INVALIDCALL");

    auto* check_device_type = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
        std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x24u));
    check(check_device_type(obj, 0u, 1u, 22u, 22u, 1u) == kSOk,
          "CheckDeviceType: HAL 22/22 S_OK");
    check(check_device_type(obj, 0u, 99u, 22u, 22u, 1u) == kDeviceInvalid,
          "CheckDeviceType: bad device type is INVALIDDEVICE");
    check(check_device_type(obj, 0u, 1u, 999u, 22u, 1u) == kNotAvailable,
          "CheckDeviceType: unsupported format is NOTAVAILABLE");

    auto* check_device_format = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
        std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x28u));
    check(check_device_format(obj, 0u, 1u, 22u, 0u, 3u, 21u) == kSOk,
          "CheckDeviceFormat: A8R8G8B8 texture S_OK");
    check(check_device_format(obj, 0u, 1u, 22u, 0u, 3u, 999u) ==
              kNotAvailable,
          "CheckDeviceFormat: unknown texture format NOTAVAILABLE");
    check(check_device_format(obj, 0u, 1u, 22u, 2u, 1u, 75u) == kSOk,
          "CheckDeviceFormat: D24S8 depth-stencil surface S_OK");
    check(check_device_format(obj, 0u, 1u, 22u, 0u, 3u, 23u) == kSOk,
          "CheckDeviceFormat: R5G6B5 texture S_OK");

    auto* check_multisample = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
        std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x2Cu));
    (void)memory.wr32(scratch + 0x300u, 0xDEADBEEFu);
    check(check_multisample(obj, 0u, 1u, 22u, 1u, 0u, scratch + 0x300u) ==
              kSOk,
          "CheckDeviceMultiSampleType: NONE S_OK");
    check(guest_u32(process, scratch + 0x300u) == 1u,
          "CheckDeviceMultiSampleType: NONE writes quality 1");
    (void)memory.wr32(scratch + 0x300u, 0xDEADBEEFu);
    check(check_multisample(obj, 0u, 1u, 22u, 1u, 2u, scratch + 0x300u) ==
              kNotAvailable,
          "CheckDeviceMultiSampleType: MSAA2 NOTAVAILABLE");
    check(guest_u32(process, scratch + 0x300u) == 0u,
          "CheckDeviceMultiSampleType: unsupported type writes quality 0");

    auto* check_depth_stencil = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
        std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x30u));
    check(check_depth_stencil(obj, 0u, 1u, 22u, 22u, 75u) == kSOk,
          "CheckDepthStencilMatch: D24S8 S_OK");
    check(check_depth_stencil(obj, 0u, 1u, 22u, 22u, 80u) == kNotAvailable,
          "CheckDepthStencilMatch: D16 NOTAVAILABLE");

    auto* check_format_conversion = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
        std::uint32_t)>(vtable_token(process, obj, 0x34u));
    check(check_format_conversion(obj, 0u, 1u, 22u, 21u) == kSOk,
          "CheckDeviceFormatConversion: 22->21 S_OK");
    check(check_format_conversion(obj, 0u, 1u, 22u, 999u) == kNotAvailable,
          "CheckDeviceFormatConversion: unknown format NOTAVAILABLE");

    auto* get_device_caps = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x38u));
    for (std::uint32_t i = 0; i < 0x130u; ++i) {
        (void)memory.wr8(scratch + 0x80u + i, 0xAAu);
    }
    check(get_device_caps(obj, 0u, 1u, scratch + 0x80u) == kSOk,
          "GetDeviceCaps: S_OK");
    check(guest_u32(process, scratch + 0x80u + 0x58u) == 4096u &&
              guest_u32(process, scratch + 0x80u + 0x5Cu) == 4096u,
          "GetDeviceCaps: MaxTextureWidth/Height are 4096");
    check(guest_u32(process, scratch + 0x80u + 0x00u) == 1u,
          "GetDeviceCaps: DeviceType is HAL");
    bool caps_tail_cleared = true;
    for (std::uint32_t i = 0xD4u; i < 0x130u; ++i) {
        const auto byte = memory.rd8(scratch + 0x80u + i);
        if (!byte.has_value() || *byte != 0u) {
            caps_tail_cleared = false;
            break;
        }
    }
    check(caps_tail_cleared,
          "GetDeviceCaps: sizeof(D3DCAPS9) tail 0xD4..0x12F cleared");

    auto* get_adapter_monitor = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x3Cu));
    check(get_adapter_monitor(obj, 0u) == 0x00010001u,
          "GetAdapterMonitor: adapter 0 has the virtual monitor handle");
    check(get_adapter_monitor(obj, 1u) == 0u,
          "GetAdapterMonitor: bad adapter returns NULL");

    auto* get_adapter_identifier = dynamic_dispatch::resolve_fn<std::uint32_t(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t)>(
        vtable_token(process, obj, 0x14u));
    check(get_adapter_identifier(obj, 0u, 0u, scratch + 0x400u) == kSOk,
          "GetAdapterIdentifier: S_OK");
    check(memory.rd8(scratch + 0x400u + 512u).has_value() &&
              *memory.rd8(scratch + 0x400u + 512u) != 0u,
          "GetAdapterIdentifier: Description is populated");

    // ------------------------------------------------------------------
    // Batch 1b: IDirect3D9::CreateDevice and IDirect3DDevice9 lifecycle
    // ------------------------------------------------------------------
    const std::uint32_t pp_ea = scratch + 0x240u;
    const std::uint32_t out_ea = scratch + 0x220u;
    write_present_params(process, pp_ea, 16u, 8u);
    const GuestHeap::Stats before_device = heap_allocator.stats();

    (void)memory.wr32(out_ea, 0xDEADBEEFu);
    check(call_v(process, obj, 0x40u, 1u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kInvalidCall,
          "CreateDevice: bad adapter is INVALIDCALL");
    check(guest_u32(process, out_ea) == 0u,
          "CreateDevice: bad adapter clears *ppDevice");
    (void)memory.wr32(out_ea, 0xDEADBEEFu);
    check(call_v(process, obj, 0x40u, 0u, 99u, 0u, 0x40u, pp_ea, out_ea) ==
              kDeviceInvalid,
          "CreateDevice: bad device type is INVALIDDEVICE");
    check(guest_u32(process, out_ea) == 0u,
          "CreateDevice: bad device type clears *ppDevice");
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, 0u, out_ea) ==
              kInvalidCall,
          "CreateDevice: NULL present parameters is INVALIDCALL");
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, 0u) ==
              kInvalidCall,
          "CreateDevice: NULL ppDevice is INVALIDCALL");

    write_present_params(process, pp_ea, 16u, 8u, 21u, 1u, 2u);
    (void)memory.wr32(out_ea, 0xDEADBEEFu);
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kInvalidCall &&
              guest_u32(process, out_ea) == 0u,
          "CreateDevice: MultiSampleType!=0 is INVALIDCALL, out cleared");
    write_present_params(process, pp_ea, 16u, 8u, 21u, 1u, 0u, 2u);
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kInvalidCall,
          "CreateDevice: bad SwapEffect is INVALIDCALL");
    write_present_params(process, pp_ea, 16u, 8u, 21u, 2u);
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kInvalidCall,
          "CreateDevice: BackBufferCount>1 is INVALIDCALL");
    write_present_params(process, pp_ea, 16u, 8u, 21u, 1u, 0u, 1u, 1u, 1u,
                         75u, 1u, 1u);
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kInvalidCall,
          "CreateDevice: non-IMMEDIATE interval is INVALIDCALL");
    write_present_params(process, pp_ea, 16u, 8u, 21u, 1u, 0u, 1u, 1u, 1u,
                         80u);
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kInvalidCall,
          "CreateDevice: unsupported depth format is INVALIDCALL");
    check(same_heap_usage(heap_allocator.stats(), before_device),
          "CreateDevice: rejected parameter sets leak no heap blocks");

    write_present_params(process, pp_ea, 16u, 8u);
    (void)memory.wr32(out_ea, 0xDEADBEEFu);
    check(call_v(process, obj, 0x40u, 0u, 1u, 0u, 0x40u, pp_ea, out_ea) ==
              kSOk,
          "CreateDevice: valid HAL parameters return D3D_OK");
    const std::uint32_t device = guest_u32(process, out_ea);
    check(device != 0u, "CreateDevice: *ppDevice receives a guest COM object");
    check(com.find(device) && com.iface_of(device) == "IDirect3DDevice9",
          "CreateDevice: device is a live IDirect3DDevice9 object");
    check(com.ref_count(device) == 1u &&
              guest_u32(process, device + 4u) == 1u,
          "CreateDevice: device refcount starts at 1 in host and guest");
    check(com.ref_count(obj) == 2u,
          "CreateDevice: device holds a reference to IDirect3D9");
    const auto device_vtable = memory.rd32(device);
    check(device_vtable.has_value() &&
              heap_allocator.block_size(*device_vtable) >= 119u * 4u,
          "CreateDevice: device vtable block covers 119 slots");
    if (device_vtable.has_value()) {
        std::set<std::uint32_t> device_tokens;
        for (std::uint32_t slot = 0; slot < 119u; ++slot) {
            const std::uint32_t token =
                vtable_token(process, device, slot * 4u);
            check(token >= layout::kComThunkBase &&
                      token < layout::kComThunkEnd &&
                      (token & (layout::kComThunkStride - 1u)) == 0u,
                  "CreateDevice: device slot token aligned and in COM range");
            device_tokens.insert(token);
        }
        check(device_tokens.size() == 119u,
              "CreateDevice: all 119 device vtable tokens are distinct");
    }

    auto release_any = [&](std::uint32_t handle) -> std::uint32_t {
        return call_v(process, handle, 0x08u);
    };

    check(call_v(process, device, 0x0Cu) == kSOk,
          "Device TestCooperativeLevel: S_OK");
    check(call_v(process, device, 0x10u) == 0x04000000u,
          "Device GetAvailableTextureMem: deterministic 64 MiB");

    (void)memory.wr32(scratch + 0x230u, 0u);
    check(call_v(process, device, 0x18u, scratch + 0x230u) == kSOk,
          "Device GetDirect3D: S_OK");
    check(guest_u32(process, scratch + 0x230u) == obj &&
              com.ref_count(obj) == 3u,
          "Device GetDirect3D: returns IDirect3D9 with AddRef");
    check(release(obj) == 2u,
          "Device GetDirect3D: extra IDirect3D9 reference released");

    const std::uint32_t caps_ea = scratch + 0x800u;
    for (std::uint32_t i = 0; i < 0x130u; ++i) {
        (void)memory.wr8(caps_ea + i, 0xAAu);
    }
    check(call_v(process, device, 0x1Cu, caps_ea) == kSOk,
          "Device GetDeviceCaps: S_OK");
    check(guest_u32(process, caps_ea + 0x00u) == 1u &&
              guest_u32(process, caps_ea + 0x58u) == 4096u &&
              guest_u32(process, caps_ea + 0x5Cu) == 4096u,
          "Device GetDeviceCaps: device type and max texture size");
    bool device_caps_tail_cleared = true;
    for (std::uint32_t i = 0xD4u; i < 0x130u; ++i) {
        const auto byte = memory.rd8(caps_ea + i);
        if (!byte.has_value() || *byte != 0u) {
            device_caps_tail_cleared = false;
            break;
        }
    }
    check(device_caps_tail_cleared,
          "Device GetDeviceCaps: 0x130-byte D3DCAPS9 tail cleared");

    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr8(scratch + 0x100u + i, 0xAAu);
    }
    check(call_v(process, device, 0x20u, 0u, scratch + 0x100u) == kSOk,
          "Device GetDisplayMode: S_OK");
    check(guest_u32(process, scratch + 0x100u) == 1280u &&
              guest_u32(process, scratch + 0x104u) == 720u &&
              guest_u32(process, scratch + 0x108u) == 60u &&
              guest_u32(process, scratch + 0x10Cu) == 22u,
          "Device GetDisplayMode: 1280x720/60/X8R8G8B8");

    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr8(scratch + 0x120u + i, 0u);
    }
    check(call_v(process, device, 0x24u, scratch + 0x120u) == kSOk,
          "Device GetCreationParameters: S_OK");
    check(guest_u32(process, scratch + 0x120u) == 0u &&
              guest_u32(process, scratch + 0x124u) == 1u &&
              guest_u32(process, scratch + 0x128u) == 0u &&
              guest_u32(process, scratch + 0x12Cu) == 0x40u,
          "Device GetCreationParameters: adapter/type/hwnd/behavior");

    (void)memory.wr32(scratch + 0x140u, 0u);
    check(call_v(process, device, 0xE4u, 19u, 5u) == kSOk,
          "Device SetRenderState(SRCBLEND=5): S_OK");
    check(call_v(process, device, 0xE8u, 19u, scratch + 0x140u) == kSOk &&
              guest_u32(process, scratch + 0x140u) == 5u,
          "Device GetRenderState returns the stored value");

    const std::uint32_t matrix_in = scratch + 0x1000u;
    const std::uint32_t matrix_out = scratch + 0x1040u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr32(matrix_in + i * 4u, 0x3F800000u + i);
        (void)memory.wr32(matrix_out + i * 4u, 0xAAAAAAAAu);
    }
    check(call_v(process, device, 0xB0u, 256u, matrix_in) == kSOk,
          "Device SetTransform(WORLD): S_OK");
    check(call_v(process, device, 0xB4u, 256u, matrix_out) == kSOk,
          "Device GetTransform(WORLD): S_OK");
    bool matrix_roundtrip = true;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        if (guest_u32(process, matrix_out + i * 4u) != 0x3F800000u + i) {
            matrix_roundtrip = false;
            break;
        }
    }
    check(matrix_roundtrip, "Device SetTransform/GetTransform roundtrip");

    const std::uint32_t viewport_ea = scratch + 0x1080u;
    const std::uint32_t viewport_out = scratch + 0x10A0u;
    (void)memory.wr32(viewport_ea + 0u, 1u);
    (void)memory.wr32(viewport_ea + 4u, 2u);
    (void)memory.wr32(viewport_ea + 8u, 8u);
    (void)memory.wr32(viewport_ea + 12u, 4u);
    (void)memory.wr32(viewport_ea + 16u, 0u);
    (void)memory.wr32(viewport_ea + 20u, 0x3F800000u);
    check(call_v(process, device, 0xBCu, viewport_ea) == kSOk,
          "Device SetViewport: S_OK");
    for (std::uint32_t i = 0; i < 6u; ++i) {
        (void)memory.wr32(viewport_out + i * 4u, 0u);
    }
    check(call_v(process, device, 0xC0u, viewport_out) == kSOk,
          "Device GetViewport: S_OK");
    bool viewport_roundtrip = true;
    for (std::uint32_t i = 0; i < 6u; ++i) {
        if (guest_u32(process, viewport_out + i * 4u) !=
            guest_u32(process, viewport_ea + i * 4u)) {
            viewport_roundtrip = false;
            break;
        }
    }
    check(viewport_roundtrip, "Device SetViewport/GetViewport roundtrip");

    const std::uint32_t material_ea = scratch + 0x1100u;
    const std::uint32_t material_out = scratch + 0x1150u;
    for (std::uint32_t i = 0; i < 17u; ++i) {
        (void)memory.wr32(material_ea + i * 4u, 0x100u + i);
        (void)memory.wr32(material_out + i * 4u, 0u);
    }
    check(call_v(process, device, 0xC4u, material_ea) == kSOk,
          "Device SetMaterial: S_OK");
    check(call_v(process, device, 0xC8u, material_out) == kSOk,
          "Device GetMaterial: S_OK");
    bool material_roundtrip = true;
    for (std::uint32_t i = 0; i < 17u; ++i) {
        if (guest_u32(process, material_out + i * 4u) != 0x100u + i) {
            material_roundtrip = false;
            break;
        }
    }
    check(material_roundtrip, "Device SetMaterial/GetMaterial roundtrip");

    const std::uint32_t light_ea = scratch + 0x11A0u;
    const std::uint32_t light_out = scratch + 0x1220u;
    for (std::uint32_t i = 0; i < 26u; ++i) {
        (void)memory.wr32(light_ea + i * 4u, 0x200u + i);
        (void)memory.wr32(light_out + i * 4u, 0u);
    }
    check(call_v(process, device, 0xCCu, 2u, light_ea) == kSOk,
          "Device SetLight(2): S_OK");
    check(call_v(process, device, 0xD0u, 2u, light_out) == kSOk,
          "Device GetLight(2): S_OK");
    bool light_roundtrip = true;
    for (std::uint32_t i = 0; i < 26u; ++i) {
        if (guest_u32(process, light_out + i * 4u) != 0x200u + i) {
            light_roundtrip = false;
            break;
        }
    }
    check(light_roundtrip, "Device SetLight/GetLight roundtrip");
    check(call_v(process, device, 0xD4u, 2u, 1u) == kSOk,
          "Device LightEnable(2, TRUE): S_OK");
    (void)memory.wr32(scratch + 0x1290u, 0u);
    check(call_v(process, device, 0xD8u, 2u, scratch + 0x1290u) == kSOk &&
              guest_u32(process, scratch + 0x1290u) == 1u,
          "Device GetLightEnable(2): reads back TRUE");

    check(call_v(process, device, 0x10Cu, 0u, 1u, 5u) == kSOk,
          "Device SetTextureStageState: S_OK");
    (void)memory.wr32(scratch + 0x12A0u, 0u);
    check(call_v(process, device, 0x108u, 0u, 1u, scratch + 0x12A0u) ==
              kSOk &&
              guest_u32(process, scratch + 0x12A0u) == 5u,
          "Device GetTextureStageState roundtrip");
    check(call_v(process, device, 0x114u, 1u, 5u, 3u) == kSOk,
          "Device SetSamplerState: S_OK");
    (void)memory.wr32(scratch + 0x12B0u, 0u);
    check(call_v(process, device, 0x110u, 1u, 5u, scratch + 0x12B0u) ==
              kSOk &&
              guest_u32(process, scratch + 0x12B0u) == 3u,
          "Device GetSamplerState roundtrip");

    const std::uint32_t scissor_ea = scratch + 0x12C0u;
    const std::uint32_t scissor_out = scratch + 0x12E0u;
    (void)memory.wr32(scissor_ea + 0u, 2u);
    (void)memory.wr32(scissor_ea + 4u, 3u);
    (void)memory.wr32(scissor_ea + 8u, 10u);
    (void)memory.wr32(scissor_ea + 12u, 7u);
    check(call_v(process, device, 0x12Cu, scissor_ea) == kSOk,
          "Device SetScissorRect: S_OK");
    for (std::uint32_t i = 0; i < 4u; ++i) {
        (void)memory.wr32(scissor_out + i * 4u, 0u);
    }
    check(call_v(process, device, 0x130u, scissor_out) == kSOk &&
              guest_u32(process, scissor_out + 0u) == 2u &&
              guest_u32(process, scissor_out + 4u) == 3u &&
              guest_u32(process, scissor_out + 8u) == 10u &&
              guest_u32(process, scissor_out + 12u) == 7u,
          "Device SetScissorRect/GetScissorRect roundtrip");

    check(call_v(process, device, 0x134u, 1u) == kSOk &&
              call_v(process, device, 0x138u) == 1u,
          "Device SetSoftwareVertexProcessing/Get roundtrip TRUE");
    check(call_v(process, device, 0x134u, 0u) == kSOk &&
              call_v(process, device, 0x138u) == 0u,
          "Device SetSoftwareVertexProcessing/Get roundtrip FALSE");

    check(call_v(process, device, 0x164u, 0x244u) == kSOk,
          "Device SetFVF: S_OK");
    (void)memory.wr32(scratch + 0x12F0u, 0u);
    check(call_v(process, device, 0x168u, scratch + 0x12F0u) == kSOk &&
              guest_u32(process, scratch + 0x12F0u) == 0x244u,
          "Device SetFVF/GetFVF roundtrip");

    check(call_v(process, device, 0xA4u) == kSOk,
          "Device BeginScene: S_OK");
    check(call_v(process, device, 0xA4u) == kInvalidCall,
          "Device BeginScene nested: INVALIDCALL");
    check(call_v(process, device, 0xA8u) == kSOk,
          "Device EndScene: S_OK");
    check(call_v(process, device, 0xA8u) == kInvalidCall,
          "Device EndScene without BeginScene: INVALIDCALL");
    check(call_v(process, device, 0x44u, 0u, 0u, 0u, 0u) == kSOk,
          "Device Present: headless D3D_OK");
    std::uint32_t presents = 0u, clears = 0u, begins = 0u, ends = 0u,
                  resets = 0u;
    check(win32::d3d9::device_counters(*thread, device, &presents, &clears,
                                       &begins, &ends, &resets) &&
              presents == 1u && begins == 1u && ends == 1u,
          "Device counters: Present/BeginScene/EndScene recorded");

    const std::uint32_t backbuffer_out = scratch + 0x180u;
    (void)memory.wr32(backbuffer_out, 0xDEADBEEFu);
    check(call_v(process, device, 0x48u, 0u, 0u, 0u, backbuffer_out) ==
              kSOk,
          "Device GetBackBuffer(0,0,MONO): S_OK");
    const std::uint32_t backbuffer = guest_u32(process, backbuffer_out);
    check(backbuffer != 0u &&
              com.iface_of(backbuffer) == "IDirect3DSurface9",
          "Device GetBackBuffer returns IDirect3DSurface9");
    const std::uint32_t desc_ea = scratch + 0x1300u;
    for (std::uint32_t i = 0; i < 32u; ++i) {
        (void)memory.wr8(desc_ea + i, 0xAAu);
    }
    check(call_v(process, backbuffer, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 21u &&
              guest_u32(process, desc_ea + 4u) == 1u &&
              guest_u32(process, desc_ea + 24u) == 16u &&
              guest_u32(process, desc_ea + 28u) == 8u,
          "GetBackBuffer GetDesc: 16x8 A8R8G8B8 surface");
    check(release_any(backbuffer) == 2u,
          "GetBackBuffer: returned reference released (device holds two)");

    const std::uint32_t swap_out = scratch + 0x1340u;
    (void)memory.wr32(swap_out, 0u);
    check(call_v(process, device, 0x38u, 0u, swap_out) == kSOk,
          "Device GetSwapChain(0): S_OK");
    const std::uint32_t swapchain = guest_u32(process, swap_out);
    check(swapchain != 0u &&
              com.iface_of(swapchain) == "IDirect3DSwapChain9",
          "Device GetSwapChain returns IDirect3DSwapChain9");
    (void)memory.wr32(scratch + 0x1350u, 0u);
    check(call_v(process, swapchain, 0x20u, scratch + 0x1350u) == kSOk &&
              guest_u32(process, scratch + 0x1350u) == device,
          "SwapChain GetDevice: returns device with AddRef");
    check(release_any(device) == 1u,
          "SwapChain GetDevice: extra device reference released");
    (void)memory.wr32(scratch + 0x1360u, 0u);
    check(call_v(process, swapchain, 0x1Cu, scratch + 0x1360u) == kSOk &&
              guest_u32(process, scratch + 0x1360u) == 1280u &&
              guest_u32(process, scratch + 0x1364u) == 720u,
          "SwapChain GetDisplayMode: 1280x720");
    (void)memory.wr32(scratch + 0x1380u, 0u);
    check(call_v(process, swapchain, 0x24u, scratch + 0x1380u) == kSOk &&
              guest_u32(process, scratch + 0x1380u) == 16u &&
              guest_u32(process, scratch + 0x1384u) == 8u &&
              guest_u32(process, scratch + 0x1388u) == 21u &&
              guest_u32(process, scratch + 0x138Cu) == 1u,
          "SwapChain GetPresentParameters: normalized parameters");
    (void)memory.wr32(scratch + 0x13B0u, 0u);
    check(call_v(process, swapchain, 0x14u, 0u, 0u, scratch + 0x13B0u) ==
                  kSOk &&
              guest_u32(process, scratch + 0x13B0u) == backbuffer,
          "SwapChain GetBackBuffer returns the device back buffer");
    (void)release_any(guest_u32(process, scratch + 0x13B0u));
    check(release_any(swapchain) == 1u,
          "GetSwapChain returned reference released");

    // Render targets, Clear, copy paths, and offscreen surfaces.
    const std::uint32_t rt_out = scratch + 0x13C0u;
    (void)memory.wr32(rt_out, 0u);
    check(call_v(process, device, 0x70u, 4u, 4u, 21u, 0u, 0u, 0u, rt_out,
                 0u) == kSOk,
          "Device CreateRenderTarget(4x4 A8R8G8B8): S_OK");
    const std::uint32_t rt = guest_u32(process, rt_out);
    check(rt != 0u && com.iface_of(rt) == "IDirect3DSurface9",
          "CreateRenderTarget returns IDirect3DSurface9");
    for (std::uint32_t i = 0; i < 32u; ++i) {
        (void)memory.wr8(desc_ea + i, 0xAAu);
    }
    check(call_v(process, rt, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 21u &&
              guest_u32(process, desc_ea + 8u) == 1u &&
              guest_u32(process, desc_ea + 12u) == 0u &&
              guest_u32(process, desc_ea + 24u) == 4u &&
              guest_u32(process, desc_ea + 28u) == 4u,
          "CreateRenderTarget GetDesc: usage RENDERTARGET, 4x4");
    const std::uint32_t lock_ea = scratch + 0x1400u;
    (void)memory.wr32(lock_ea, 0u);
    (void)memory.wr32(lock_ea + 4u, 0u);
    check(call_v(process, rt, 0x34u, lock_ea, 0u, 0u) == kSOk,
          "RenderTarget LockRect: S_OK");
    check(guest_u32(process, lock_ea + 0u) == 16u &&
              guest_u32(process, lock_ea + 4u) != 0u,
          "RenderTarget LockRect: pitch 16 and non-null guest pBits");
    check(call_v(process, rt, 0x38u) == kSOk,
          "RenderTarget UnlockRect: S_OK");
    check(call_v(process, device, 0x94u, 0u, rt) == kSOk,
          "Device SetRenderTarget(0, rt): S_OK");
    (void)memory.wr32(scratch + 0x1420u, 0u);
    check(call_v(process, device, 0x98u, 0u, scratch + 0x1420u) == kSOk &&
              guest_u32(process, scratch + 0x1420u) == rt,
          "Device GetRenderTarget(0) returns rt with AddRef");
    check(release_any(guest_u32(process, scratch + 0x1420u)) == 2u,
          "GetRenderTarget: returned reference released");
    check(call_v(process, device, 0xACu, 0u, 0u, 1u, 0xFF112233u,
                 0x3F800000u, 0u) == kSOk,
          "Device Clear(TARGET, 0xFF112233): S_OK");
    check(call_v(process, rt, 0x34u, lock_ea, 0u, 0u) == kSOk,
          "RenderTarget LockRect after Clear: S_OK");
    check(guest_u32(process, lock_ea + 4u) != 0u &&
              memory.rd32(guest_u32(process, lock_ea + 4u)).has_value() &&
              *memory.rd32(guest_u32(process, lock_ea + 4u)) == 0xFF112233u,
          "Device Clear wrote A8R8G8B8 pixel bytes into guest memory");
    check(call_v(process, rt, 0x38u) == kSOk,
          "RenderTarget UnlockRect after Clear: S_OK");

    const std::uint32_t off_out = scratch + 0x1440u;
    (void)memory.wr32(off_out, 0u);
    check(call_v(process, device, 0x90u, 4u, 4u, 21u, 2u, off_out, 0u) ==
              kSOk,
          "Device CreateOffscreenPlainSurface(4x4, SYSTEMMEM): S_OK");
    const std::uint32_t offscreen = guest_u32(process, off_out);
    check(offscreen != 0u &&
              com.iface_of(offscreen) == "IDirect3DSurface9",
          "CreateOffscreenPlainSurface returns IDirect3DSurface9");
    check(call_v(process, device, 0x80u, rt, offscreen) == kSOk,
          "Device GetRenderTargetData(rt, offscreen): S_OK");
    check(call_v(process, offscreen, 0x34u, lock_ea, 0u, 0u) == kSOk,
          "Offscreen LockRect: S_OK");
    check(*memory.rd32(guest_u32(process, lock_ea + 4u)) == 0xFF112233u,
          "GetRenderTargetData copied the cleared pixel");
    check(call_v(process, offscreen, 0x38u) == kSOk,
          "Offscreen UnlockRect: S_OK");

    const std::uint32_t rect_ea = scratch + 0x1480u;
    (void)memory.wr32(rect_ea + 0u, 1u);
    (void)memory.wr32(rect_ea + 4u, 1u);
    (void)memory.wr32(rect_ea + 8u, 3u);
    (void)memory.wr32(rect_ea + 12u, 3u);
    check(call_v(process, device, 0x8Cu, offscreen, rect_ea, 0x80405060u) ==
              kSOk,
          "Device ColorFill(offscreen rect): S_OK");
    check(call_v(process, offscreen, 0x34u, lock_ea, 0u, 0u) == kSOk,
          "Offscreen LockRect after ColorFill: S_OK");
    const std::uint32_t off_pixels = guest_u32(process, lock_ea + 4u);
    check(memory.rd32(off_pixels).has_value() &&
              *memory.rd32(off_pixels) == 0xFF112233u &&
              memory.rd32(off_pixels + 16u + 4u).has_value() &&
              *memory.rd32(off_pixels + 16u + 4u) == 0x80405060u,
          "ColorFill painted only the requested rect");
    check(call_v(process, offscreen, 0x38u) == kSOk,
          "Offscreen UnlockRect after ColorFill: S_OK");

    const std::uint32_t off2_out = scratch + 0x14A0u;
    check(call_v(process, device, 0x90u, 4u, 4u, 21u, 2u, off2_out, 0u) ==
              kSOk,
          "Device second CreateOffscreenPlainSurface: S_OK");
    const std::uint32_t offscreen2 = guest_u32(process, off2_out);
    check(call_v(process, device, 0x78u, rt, 0u, offscreen2, 0u) == kSOk,
          "Device UpdateSurface(rt -> offscreen2): S_OK");
    check(call_v(process, offscreen2, 0x34u, lock_ea, 0u, 0u) == kSOk,
          "offscreen2 LockRect after UpdateSurface: S_OK");
    check(*memory.rd32(guest_u32(process, lock_ea + 4u)) == 0xFF112233u,
          "UpdateSurface copied the render target pixel");
    check(call_v(process, offscreen2, 0x38u) == kSOk,
          "offscreen2 UnlockRect: S_OK");
    check(call_v(process, device, 0x88u, rt, 0u, offscreen2, 0u, 0u) == kSOk,
          "Device StretchRect(1:1 rt -> offscreen2): S_OK");
    check(release_any(offscreen2) == 0u,
          "Second offscreen surface released at zero");

    // Restore the render target to the back buffer and release rt/offscreen.
    (void)memory.wr32(scratch + 0x14C0u, 0u);
    check(call_v(process, device, 0x48u, 0u, 0u, 0u, scratch + 0x14C0u) ==
              kSOk,
          "Device GetBackBuffer for render target restore: S_OK");
    const std::uint32_t restore_bb = guest_u32(process, scratch + 0x14C0u);
    check(call_v(process, device, 0x94u, 0u, restore_bb) == kSOk,
          "Device SetRenderTarget(0, backbuffer): S_OK");
    (void)release_any(restore_bb);
    check(release_any(rt) == 0u && !com.find(rt),
          "RenderTarget released at zero after unbinding");
    check(release_any(offscreen) == 0u && !com.find(offscreen),
          "Offscreen surface released at zero");

    // Depth-stencil surface lifecycle.
    const std::uint32_t ds_out = scratch + 0x1500u;
    check(call_v(process, device, 0x74u, 4u, 4u, 75u, 0u, 0u, 1u, ds_out,
                 0u) == kSOk,
          "Device CreateDepthStencilSurface(4x4 D24S8): S_OK");
    const std::uint32_t depth_surface = guest_u32(process, ds_out);
    check(depth_surface != 0u &&
              com.iface_of(depth_surface) == "IDirect3DSurface9",
          "CreateDepthStencilSurface returns IDirect3DSurface9");
    check(call_v(process, depth_surface, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 75u &&
              guest_u32(process, desc_ea + 8u) == 2u,
          "Depth-stencil GetDesc: D24S8, usage DEPTHSTENCIL");
    check(call_v(process, device, 0x9Cu, depth_surface) == kSOk,
          "Device SetDepthStencilSurface: S_OK");
    (void)memory.wr32(scratch + 0x1520u, 0u);
    check(call_v(process, device, 0xA0u, scratch + 0x1520u) == kSOk &&
              guest_u32(process, scratch + 0x1520u) == depth_surface,
          "Device GetDepthStencilSurface returns the bound surface");
    check(release_any(guest_u32(process, scratch + 0x1520u)) > 0u,
          "GetDepthStencilSurface: returned reference released");
    check(call_v(process, device, 0xACu, 0u, 0u, 2u, 0u, 0x3F800000u, 0u) ==
              kSOk,
          "Device Clear(ZBUFFER) on the depth-stencil surface: S_OK");
    check(call_v(process, device, 0x9Cu, 0u) == kSOk,
          "Device SetDepthStencilSurface(NULL): S_OK");
    check(release_any(depth_surface) == 0u && !com.find(depth_surface),
          "Depth-stencil surface released at zero");

    // ------------------------------------------------------------------
    // Batch 1b: IDirect3DTexture9 + shared surface level pixel access
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_texture = heap_allocator.stats();
    const std::uint32_t tex_out = scratch + 0x1600u;
    (void)memory.wr32(tex_out, 0u);
    check(call_v(process, device, 0x5Cu, 4u, 4u, 1u, 0u, 21u, 0u, tex_out,
                 0u) == kSOk,
          "Device CreateTexture(4x4 A8R8G8B8, 1 level): S_OK");
    const std::uint32_t texture = guest_u32(process, tex_out);
    check(texture != 0u && com.iface_of(texture) == "IDirect3DTexture9",
          "CreateTexture returns IDirect3DTexture9");
    check(call_v(process, texture, 0x28u) == 3u,
          "Texture GetType: D3DRTYPE_TEXTURE");
    check(call_v(process, texture, 0x34u) == 1u,
          "Texture GetLevelCount: 1");
    for (std::uint32_t i = 0; i < 32u; ++i) {
        (void)memory.wr8(desc_ea + i, 0xAAu);
    }
    check(call_v(process, texture, 0x44u, 0u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 21u &&
              guest_u32(process, desc_ea + 4u) == 3u &&
              guest_u32(process, desc_ea + 8u) == 0u &&
              guest_u32(process, desc_ea + 12u) == 0u &&
              guest_u32(process, desc_ea + 24u) == 4u &&
              guest_u32(process, desc_ea + 28u) == 4u,
          "Texture GetLevelDesc: 4x4 A8R8G8B8 D3DSURFACE_DESC");
    (void)memory.wr32(lock_ea, 0u);
    (void)memory.wr32(lock_ea + 4u, 0u);
    check(call_v(process, texture, 0x4Cu, 0u, lock_ea, 0u, 0u) == kSOk,
          "Texture LockRect(0): S_OK");
    const std::uint32_t tex_pitch = guest_u32(process, lock_ea + 0u);
    const std::uint32_t tex_pixels = guest_u32(process, lock_ea + 4u);
    check(tex_pitch == 16u && tex_pixels != 0u,
          "Texture LockRect: Pitch=16 and guest pBits");
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr32(tex_pixels + i * 4u, 0xFF000000u | i);
    }
    check(call_v(process, texture, 0x50u, 0u) == kSOk,
          "Texture UnlockRect: S_OK");
    check(call_v(process, texture, 0x50u, 0u) == kInvalidCall,
          "Texture UnlockRect without LockRect: INVALIDCALL");
    check(call_v(process, texture, 0x4Cu, 0u, lock_ea, 0u, 0u) == kSOk,
          "Texture LockRect second time: S_OK");
    check(memory.rd32(guest_u32(process, lock_ea + 4u) + 5u * 4u).has_value() &&
              *memory.rd32(guest_u32(process, lock_ea + 4u) + 5u * 4u) ==
                  0xFF000005u,
          "Texture LockRect reads back written pixel bytes");
    check(call_v(process, texture, 0x50u, 0u) == kSOk,
          "Texture UnlockRect second time: S_OK");

    check(call_v(process, device, 0x104u, 0u, texture) == kSOk,
          "Device SetTexture(0, texture): S_OK");
    (void)memory.wr32(scratch + 0x1540u, 0xDEADBEEFu);
    check(call_v(process, device, 0x100u, 0u, scratch + 0x1540u) == kSOk &&
              guest_u32(process, scratch + 0x1540u) == texture,
          "Device GetTexture(0) returns the bound texture with AddRef");
    check(release_any(guest_u32(process, scratch + 0x1540u)) == 2u,
          "Device GetTexture: extra texture reference released");
    check(call_v(process, device, 0x104u, 0u, 0u) == kSOk,
          "Device SetTexture(0, NULL): S_OK");

    const std::uint32_t surf_out = scratch + 0x1620u;
    check(call_v(process, texture, 0x48u, 0u, surf_out) == kSOk,
          "Texture GetSurfaceLevel(0): S_OK");
    const std::uint32_t texture_surface = guest_u32(process, surf_out);
    check(texture_surface != 0u &&
              com.iface_of(texture_surface) == "IDirect3DSurface9",
          "GetSurfaceLevel returns IDirect3DSurface9");
    check(call_v(process, texture_surface, 0x28u) == 1u,
          "Texture surface GetType: D3DRTYPE_SURFACE");
    for (std::uint32_t i = 0; i < 32u; ++i) {
        (void)memory.wr8(desc_ea + i, 0xAAu);
    }
    check(call_v(process, texture_surface, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 21u &&
              guest_u32(process, desc_ea + 4u) == 1u &&
              guest_u32(process, desc_ea + 24u) == 4u &&
              guest_u32(process, desc_ea + 28u) == 4u,
          "Texture surface GetDesc: shared 4x4 A8R8G8B8");
    check(call_v(process, texture_surface, 0x34u, lock_ea, 0u, 0u) == kSOk,
          "Texture surface LockRect: S_OK");
    check(guest_u32(process, lock_ea + 0u) == 16u &&
              guest_u32(process, lock_ea + 4u) == tex_pixels,
          "Texture surface shares parent pixel storage");
    check(*memory.rd32(guest_u32(process, lock_ea + 4u) + 5u * 4u) ==
              0xFF000005u,
          "Texture surface reads parent-written pixel");
    (void)memory.wr32(guest_u32(process, lock_ea + 4u), 0xFFABCDEFu);
    check(call_v(process, texture_surface, 0x38u) == kSOk,
          "Texture surface UnlockRect: S_OK");
    check(release_any(texture) == 1u && com.find(texture),
          "Texture holds one reference from its surface level");
    check(call_v(process, texture_surface, 0x34u, lock_ea, 0u, 0u) == kSOk &&
              *memory.rd32(guest_u32(process, lock_ea + 4u)) == 0xFFABCDEFu,
          "Surface level still usable after texture reference released");
    check(call_v(process, texture_surface, 0x38u) == kSOk,
          "Texture surface UnlockRect after parent check: S_OK");
    check(release_any(texture_surface) == 0u &&
              !com.find(texture_surface) && !com.find(texture),
          "Surface release drops the parent texture to zero");
    check(same_heap_usage(heap_allocator.stats(), before_texture),
          "Texture + shared surface release returns heap accounting");

    // ------------------------------------------------------------------
    // Batch 1b: vertex / index buffers
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_vb = heap_allocator.stats();
    const std::uint32_t vb_out = scratch + 0x1640u;
    check(call_v(process, device, 0x68u, 64u, 0u, 0x112u, 0u, vb_out, 0u) ==
              kSOk,
          "Device CreateVertexBuffer(64 B, FVF 0x112): S_OK");
    const std::uint32_t vertex_buffer = guest_u32(process, vb_out);
    check(vertex_buffer != 0u &&
              com.iface_of(vertex_buffer) == "IDirect3DVertexBuffer9",
          "CreateVertexBuffer returns IDirect3DVertexBuffer9");
    check(call_v(process, vertex_buffer, 0x28u) == 6u,
          "VertexBuffer GetType: D3DRTYPE_VERTEXBUFFER");
    for (std::uint32_t i = 0; i < 32u; ++i) {
        (void)memory.wr8(desc_ea + i, 0xAAu);
    }
    check(call_v(process, vertex_buffer, 0x34u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 100u &&
              guest_u32(process, desc_ea + 4u) == 6u &&
              guest_u32(process, desc_ea + 8u) == 0u &&
              guest_u32(process, desc_ea + 12u) == 0u &&
              guest_u32(process, desc_ea + 16u) == 64u &&
              guest_u32(process, desc_ea + 20u) == 0x112u,
          "VertexBuffer GetDesc: format/type/usage/pool/size/FVF");
    (void)memory.wr32(lock_ea, 0u);
    (void)memory.wr32(lock_ea + 4u, 0u);
    check(call_v(process, vertex_buffer, 0x2Cu, 0u, 0u, lock_ea, 0u) ==
              kSOk,
          "VertexBuffer Lock: S_OK");
    const std::uint32_t vb_data = guest_u32(process, lock_ea);
    check(vb_data != 0u, "VertexBuffer Lock writes guest data pointer");
    check(call_v(process, vertex_buffer, 0x2Cu, 0u, 0u, lock_ea, 0u) ==
              kInvalidCall,
          "VertexBuffer double Lock: INVALIDCALL");
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr32(vb_data + i * 4u, 0x12340000u + i);
    }
    check(call_v(process, vertex_buffer, 0x30u) == kSOk,
          "VertexBuffer Unlock: S_OK");
    check(call_v(process, vertex_buffer, 0x30u) == kInvalidCall,
          "VertexBuffer double Unlock: INVALIDCALL");
    check(call_v(process, vertex_buffer, 0x2Cu, 8u, 16u, lock_ea, 0u) ==
              kSOk,
          "VertexBuffer Lock(offset 8, size 16): S_OK");
    check(guest_u32(process, lock_ea) == vb_data + 8u &&
              *memory.rd32(guest_u32(process, lock_ea)) ==
                  0x12340002u,
          "VertexBuffer Lock offset/subrange reads written data");
    check(call_v(process, vertex_buffer, 0x30u) == kSOk,
          "VertexBuffer Unlock subrange: S_OK");
    check(call_v(process, vertex_buffer, 0x2Cu, 8u, 60u, lock_ea, 0u) ==
              kInvalidCall,
          "VertexBuffer Lock past end: INVALIDCALL");
    check(call_v(process, vertex_buffer, 0x2Cu, 65u, 0u, lock_ea, 0u) ==
              kInvalidCall,
          "VertexBuffer Lock offset past end: INVALIDCALL");
    check(call_v(process, device, 0x190u, 0u, vertex_buffer, 8u, 16u) ==
              kSOk,
          "Device SetStreamSource(0, vb, offset 8, stride 16): S_OK");
    (void)memory.wr32(scratch + 0x1700u, 0u);
    (void)memory.wr32(scratch + 0x1704u, 0u);
    (void)memory.wr32(scratch + 0x1708u, 0u);
    check(call_v(process, device, 0x194u, 0u, scratch + 0x1700u,
                 scratch + 0x1704u, scratch + 0x1708u) == kSOk &&
              guest_u32(process, scratch + 0x1700u) == vertex_buffer &&
              guest_u32(process, scratch + 0x1704u) == 8u &&
              guest_u32(process, scratch + 0x1708u) == 16u,
          "Device GetStreamSource returns VB/offset/stride with AddRef");
    check(release_any(guest_u32(process, scratch + 0x1700u)) == 2u,
          "Device GetStreamSource: returned VB reference released");
    check(call_v(process, device, 0x190u, 0u, 0u, 0u, 0u) == kSOk,
          "Device SetStreamSource(0, NULL): S_OK");
    check(release_any(vertex_buffer) == 0u && !com.find(vertex_buffer),
          "VertexBuffer released at zero");
    check(same_heap_usage(heap_allocator.stats(), before_vb),
          "VertexBuffer release frees state + data blocks");

    const GuestHeap::Stats before_ib = heap_allocator.stats();
    const std::uint32_t ib_out = scratch + 0x1660u;
    check(call_v(process, device, 0x6Cu, 32u, 0u, 101u, 0u, ib_out, 0u) ==
              kSOk,
          "Device CreateIndexBuffer(32 B, INDEX16): S_OK");
    const std::uint32_t index_buffer = guest_u32(process, ib_out);
    check(index_buffer != 0u &&
              com.iface_of(index_buffer) == "IDirect3DIndexBuffer9",
          "CreateIndexBuffer returns IDirect3DIndexBuffer9");
    check(call_v(process, index_buffer, 0x28u) == 7u,
          "IndexBuffer GetType: D3DRTYPE_INDEXBUFFER");
    for (std::uint32_t i = 0; i < 32u; ++i) {
        (void)memory.wr8(desc_ea + i, 0xAAu);
    }
    check(call_v(process, index_buffer, 0x34u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 0u) == 101u &&
              guest_u32(process, desc_ea + 4u) == 7u &&
              guest_u32(process, desc_ea + 8u) == 0u &&
              guest_u32(process, desc_ea + 12u) == 0u &&
              guest_u32(process, desc_ea + 16u) == 32u,
          "IndexBuffer GetDesc: format/type/usage/pool/size");
    check(call_v(process, index_buffer, 0x2Cu, 0u, 0u, lock_ea, 0u) == kSOk,
          "IndexBuffer Lock: S_OK");
    const std::uint32_t ib_data = guest_u32(process, lock_ea);
    check(ib_data != 0u, "IndexBuffer Lock writes guest data pointer");
    for (std::uint32_t i = 0; i < 8u; ++i) {
        (void)memory.wr32(ib_data + i * 4u, 0x00010000u + i);
    }
    check(call_v(process, index_buffer, 0x30u) == kSOk,
          "IndexBuffer Unlock: S_OK");
    check(call_v(process, index_buffer, 0x30u) == kInvalidCall,
          "IndexBuffer double Unlock: INVALIDCALL");
    check(call_v(process, index_buffer, 0x2Cu, 0u, 0u, lock_ea, 0u) == kSOk &&
              *memory.rd32(guest_u32(process, lock_ea) + 4u) ==
                  0x00010001u,
          "IndexBuffer Lock reads back written index data");
    check(call_v(process, index_buffer, 0x30u) == kSOk,
          "IndexBuffer Unlock after read: S_OK");
    check(call_v(process, device, 0x1A0u, index_buffer) == kSOk,
          "Device SetIndices(index_buffer): S_OK");
    (void)memory.wr32(scratch + 0x1720u, 0u);
    check(call_v(process, device, 0x1A4u, scratch + 0x1720u) == kSOk &&
              guest_u32(process, scratch + 0x1720u) == index_buffer,
          "Device GetIndices returns the bound buffer with AddRef");
    check(release_any(guest_u32(process, scratch + 0x1720u)) == 2u,
          "Device GetIndices: returned buffer reference released");
    check(call_v(process, device, 0x1A0u, 0u) == kSOk,
          "Device SetIndices(NULL): S_OK");
    check(release_any(index_buffer) == 0u && !com.find(index_buffer),
          "IndexBuffer released at zero");
    check(same_heap_usage(heap_allocator.stats(), before_ib),
          "IndexBuffer release frees state + data blocks");

    // ------------------------------------------------------------------
    // Batch 1b: ID3DXSprite transform + headless batch state machine
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_sprite = heap_allocator.stats();
    const std::uint32_t sprite =
        win32::d3d9::create_sprite_object(*thread, device);
    check(sprite != 0u && com.iface_of(sprite) == "ID3DXSprite",
          "create_sprite_object returns a live ID3DXSprite");
    (void)memory.wr32(matrix_out, 0u);
    check(call_v(process, sprite, 0x10u, matrix_out) == kSOk &&
              guest_u32(process, matrix_out + 0u) == 0x3F800000u &&
              guest_u32(process, matrix_out + 20u) == 0x3F800000u &&
              guest_u32(process, matrix_out + 40u) == 0x3F800000u &&
              guest_u32(process, matrix_out + 60u) == 0x3F800000u &&
              guest_u32(process, matrix_out + 4u) == 0u,
          "Sprite GetTransform: default identity matrix");
    check(call_v(process, sprite, 0x14u, matrix_in) == kSOk &&
              call_v(process, sprite, 0x10u, matrix_out) == kSOk,
          "Sprite SetTransform/GetTransform: S_OK");
    bool sprite_matrix_match = true;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        if (guest_u32(process, matrix_out + i * 4u) !=
            0x3F800000u + i) {
            sprite_matrix_match = false;
            break;
        }
    }
    check(sprite_matrix_match, "Sprite transform roundtrip exact bits");
    check(call_v(process, sprite, 0x20u, 0u) == kSOk,
          "Sprite Begin: S_OK");
    check(call_v(process, sprite, 0x20u, 0u) == kInvalidCall,
          "Sprite nested Begin: INVALIDCALL");
    check(call_v(process, sprite, 0x24u, 0u, 0u, 0u, 0u, 0u) == kSOk,
          "Sprite Draw inside Begin: headless S_OK");
    check(call_v(process, sprite, 0x28u) == kSOk,
          "Sprite Flush: S_OK");
    check(call_v(process, sprite, 0x2Cu) == kSOk,
          "Sprite End: S_OK");
    check(call_v(process, sprite, 0x2Cu) == kSOk,
          "Sprite End on empty closed batch: idempotent S_OK");
    check(call_v(process, sprite, 0x24u, 0u, 0u, 0u, 0u, 0u) == kInvalidCall,
          "Sprite Draw outside Begin: INVALIDCALL");
    check(call_v(process, sprite, 0x28u) == kInvalidCall,
          "Sprite Flush outside Begin: INVALIDCALL");
    check(call_v(process, sprite, 0x30u) == kSOk &&
              call_v(process, sprite, 0x34u) == kSOk,
          "Sprite OnLostDevice/OnResetDevice: S_OK");
    (void)memory.wr32(scratch + 0x1680u, 0u);
    check(call_v(process, sprite, 0x0Cu, scratch + 0x1680u) == kSOk &&
              guest_u32(process, scratch + 0x1680u) == device,
          "Sprite GetDevice returns device with AddRef");
    check(release_any(device) == 1u,
          "Sprite GetDevice: extra device reference released");
    check(release_any(sprite) == 0u && !com.find(sprite),
          "Sprite released at zero");
    check(same_heap_usage(heap_allocator.stats(), before_sprite),
          "Sprite release frees its state block");

    // ------------------------------------------------------------------
    // Batch 1b: Reset rebuilds default back buffer/depth surfaces
    // ------------------------------------------------------------------
    check(call_v(process, device, 0x164u, 0x244u) == kSOk,
          "Device SetFVF restored before Reset: S_OK");
    check(call_v(process, device, 0xACu, 0u, 0u, 1u, 0xFF778899u,
                 0x3F800000u, 0u) == kSOk,
          "Device Clear before Reset: S_OK");
    write_present_params(process, pp_ea, 32u, 16u);
    check(call_v(process, device, 0x40u, pp_ea) == kSOk,
          "Device Reset(32x16): S_OK");
    check(win32::d3d9::device_counters(*thread, device, &presents, &clears,
                                       &begins, &ends, &resets) &&
              resets == 1u && clears >= 2u,
          "Device counters: Reset recorded");
    (void)memory.wr32(scratch + 0x16A0u, 0u);
    check(call_v(process, device, 0x48u, 0u, 0u, 0u, scratch + 0x16A0u) ==
              kSOk,
          "Device GetBackBuffer after Reset: S_OK");
    const std::uint32_t reset_bb = guest_u32(process, scratch + 0x16A0u);
    check(call_v(process, reset_bb, 0x30u, desc_ea) == kSOk &&
              guest_u32(process, desc_ea + 24u) == 32u &&
              guest_u32(process, desc_ea + 28u) == 16u,
          "Reset: new default back buffer is 32x16");
    check(release_any(reset_bb) > 0u,
          "Reset back buffer reference released");

    const std::uint32_t draw_primitive_token =
        vtable_token(process, device, 0x144u);
    check(call_v(process, device, 0xE4u, 19u, 2u) == kSOk,
          "Device SetRenderState before release: S_OK");
    check(release_any(device) == 0u && !com.find(device),
          "Device released at zero after all child references released");
    check(com.ref_count(obj) == 1u,
          "Device destruction releases its IDirect3D9 reference");
    check(same_heap_usage(heap_allocator.stats(), before_device),
          "Device destruction frees back buffer, depth, swap chain and state");

    // ------------------------------------------------------------------
    // Direct3DCreate9Ex failure path
    // ------------------------------------------------------------------
    (void)memory.wr32(scratch + 0x200u, 0xDEADBEEFu);
    check(win32::d3d9::Direct3DCreate9Ex(*thread, kSdkVersion,
                                         scratch + 0x200u) == kNotAvailable,
          "Direct3DCreate9Ex: D3DERR_NOTAVAILABLE");
    check(guest_u32(process, scratch + 0x200u) == 0u,
          "Direct3DCreate9Ex: *ppD3D cleared");
    check(win32::d3d9::Direct3DCreate9Ex(*thread, kSdkVersion, 0u) ==
              kInvalidCall,
          "Direct3DCreate9Ex: NULL ppD3D is D3DERR_INVALIDCALL");

    // ------------------------------------------------------------------
    // Refcount zero destroys the object (and its vtable)
    // ------------------------------------------------------------------
    check(release(obj) == 0u, "Release: last reference returns 0");
    check(!com.find(obj), "Release: registry entry removed at zero");
    check(guest_u32(process, obj + 4u) == 0u,
          "Release: guest [obj+4] written 0 before the heap block is freed");
    check(heap_allocator.block_size(obj) == 0u &&
              vtable.has_value() &&
              heap_allocator.block_size(*vtable) == 0u,
          "Release: object and vtable heap blocks are freed");

    // ------------------------------------------------------------------
    // on_zero callback runs outside the lock with the recorded user value
    // ------------------------------------------------------------------
    const ::age::runtime::ComVtableSpec* spec =
        ::age::generated::com::find_com_vtable("IDirect3D9");
    check(spec != nullptr, "find_com_vtable: IDirect3D9 spec exists");
    if (spec != nullptr) {
        const std::uint32_t zobj = com.create_object(
            *thread, spec, 0x1234u, &on_zero_callback);
        check(zobj != 0u &&
                  guest_u32(process, zobj + 8u) == 0x1234u,
              "on_zero: create_object wrote [obj+8]=user");
        check(com.release(*thread, zobj) == 0u,
              "on_zero: release to zero returns 0");
        check(g_zero_calls == 1 && g_zero_user == 0x1234u,
              "on_zero: callback ran once with the recorded user");
        check(!com.find(zobj) &&
                  heap_allocator.block_size(zobj) == 0u,
              "on_zero: object removed and freed after the callback");
    }

    // ------------------------------------------------------------------
    // Signature mismatch: resolve_fn aborts loudly
    // ------------------------------------------------------------------
    check_death_case(argv[0], "sig_mismatch", addref_token,
                     {"expected_sig=", "got_sig=", "module=IDirect3D9",
                      "name=AddRef", "reason=signature mismatch"});
    check_death_case(argv[0], "unaligned_token", 0u,
                     {"unaligned/out-of-range COM thunk handle"});
    check_death_case(argv[0], "trap_slot", draw_primitive_token,
                     {"age-engine COM vtable trap",
                      "iface=IDirect3DDevice9",
                      "method=unsupported+0x144",
                      "offset=0x144"});

    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine d3d9 COM guard: all checks passed\n");
    return 0;
}
