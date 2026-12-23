// age-engine Win32 semantic layer: d3d9.dll Batch 1a/1b (IDirect3D9 side).
//
//   * Direct3DCreate9(SDKVersion): SDKVersion == 32 creates a real guest COM
//     IDirect3D9 object (17-slot vtable, refcount 1); other versions return 0.
//   * Direct3DCreate9Ex: does not provide IDirect3D9Ex.  It validates
//     and clears *ppD3D, then returns D3DERR_NOTAVAILABLE.
//   * IDirect3D9: adapter/mode/format/caps queries over deterministic virtual
//     display constants.  CreateDevice creates a real IDirect3DDevice9 through
//     the Batch 1b state/resource implementation in d3d9_com.cpp.
//
// Everything is portable C++20 without windows.h.  Guest memory is touched
// only through MemoryArena's checked rd*/wr* helpers.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "win32_shims.hpp"
#include "win32_com_thunks.hpp"
#include "d3d9_com.h"

namespace age::runtime::win32::d3d9 {
namespace {

constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kNotAvailable = 0x8876086Au;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kInvalidDevice = 0x88760868u;
constexpr std::uint32_t kSdkVersion = 32u;

constexpr std::uint32_t kDevTypeHal = 1u;
constexpr std::uint32_t kDevTypeRef = 2u;

constexpr std::uint32_t kFmtA8R8G8B8 = 21u;
constexpr std::uint32_t kFmtX8R8G8B8 = 22u;
constexpr std::uint32_t kFmtR5G6B5 = 23u;
constexpr std::uint32_t kFmtX1R5G5B5 = 24u;
constexpr std::uint32_t kFmtA1R5G5B5 = 25u;
constexpr std::uint32_t kFmtA4R4G4B4 = 26u;
constexpr std::uint32_t kFmtD24S8 = 75u;

constexpr std::uint32_t kUsageRenderTarget = 0x00000001u;
constexpr std::uint32_t kUsageDepthStencil = 0x00000002u;
constexpr std::uint32_t kRTypeSurface = 1u;
constexpr std::uint32_t kRTypeTexture = 3u;

constexpr std::uint32_t kDisplayWidth = 1280u;
constexpr std::uint32_t kDisplayHeight = 720u;
constexpr std::uint32_t kDisplayRefreshRate = 60u;
constexpr std::uint32_t kDisplayModeBytes = 16u;
constexpr std::uint32_t kAdapterIdentifierBytes = 1100u;
// sizeof(D3DCAPS9) is 0x130 (304) bytes; the engine treats the destination
// as a 352-byte stack buffer, so the whole documented struct must be cleared.
constexpr std::uint32_t kCapsBytes = 0x130u;

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
// IID_IDirect3D9 = {81BDCBCA-64D4-426D-AE8D-AD0147F4275C}
constexpr std::uint8_t kIidDirect3D9[16] = {
    0xCA, 0xCB, 0xBD, 0x81, 0xD4, 0x64, 0x6D, 0x42,
    0xAE, 0x8D, 0xAD, 0x01, 0x47, 0xF4, 0x27, 0x5C};

struct DisplayMode {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t refresh;
    std::uint32_t format;
};

constexpr DisplayMode kAdapterModes[] = {
    {640, 480, kDisplayRefreshRate, kFmtX8R8G8B8},
    {800, 600, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1024, 768, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1152, 864, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1280, 720, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1280, 800, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1280, 960, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1280, 1024, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1366, 768, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1440, 900, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1600, 900, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1600, 1200, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1680, 1050, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1920, 1080, kDisplayRefreshRate, kFmtX8R8G8B8},
    {1920, 1200, kDisplayRefreshRate, kFmtX8R8G8B8},
};
constexpr std::uint32_t kAdapterModeCount =
    sizeof(kAdapterModes) / sizeof(kAdapterModes[0]);

[[noreturn]] void shim_abort(const char* method, const char* what,
                             std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: d3d9!%s: %s (0x%08X)\n", method,
                 what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

bool readable_guest(ThreadCtx& thread, std::uint32_t ea, std::uint32_t size) {
    if (thread.process == nullptr || ea == 0u) return false;
    if (static_cast<std::uint64_t>(ea) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    const auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < size; ++i) {
        if (!memory.rd8(ea + i).has_value()) return false;
    }
    return true;
}

bool zero_guest(ThreadCtx& thread, std::uint32_t ea, std::uint32_t size) {
    if (!readable_guest(thread, ea, size)) return false;
    auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < size; ++i) {
        if (!memory.wr8(ea + i, 0u)) return false;
    }
    return true;
}

bool write_ascii(ThreadCtx& thread, std::uint32_t ea, std::uint32_t limit,
                 const char* text) {
    auto& memory = thread.process->memory();
    std::uint32_t i = 0;
    for (; text[i] != '\0'; ++i) {
        if (i + 1u >= limit) return false;
        if (!memory.wr8(ea + i, static_cast<std::uint8_t>(text[i]))) {
            return false;
        }
    }
    return memory.wr8(ea + i, 0u);
}

bool write_display_mode(ThreadCtx& thread, std::uint32_t ea,
                        const DisplayMode& mode) {
    if (!readable_guest(thread, ea, kDisplayModeBytes)) return false;
    auto& memory = thread.process->memory();
    return memory.wr32(ea + 0u, mode.width) &&
           memory.wr32(ea + 4u, mode.height) &&
           memory.wr32(ea + 8u, mode.refresh) &&
           memory.wr32(ea + 12u, mode.format);
}

bool supported_texture_format(std::uint32_t format) {
    switch (format) {
        case kFmtA8R8G8B8:
        case kFmtX8R8G8B8:
        case kFmtR5G6B5:
        case kFmtX1R5G5B5:
        case kFmtA1R5G5B5:
        case kFmtA4R4G4B4:
            return true;
        default:
            return false;
    }
}

bool is_32bpp_format(std::uint32_t format) {
    return format == kFmtA8R8G8B8 || format == kFmtX8R8G8B8;
}

bool supported_mode_format(std::uint32_t format) {
    return format == kFmtX8R8G8B8 || format == kFmtR5G6B5;
}

bool valid_device_type(std::uint32_t device_type) {
    return device_type == kDevTypeHal || device_type == kDevTypeRef;
}

const char* require_object(ThreadCtx& thread, std::uint32_t self,
                           const char* method) {
    if (thread.process == nullptr ||
        !thread.process->com().is_interface(self, "IDirect3D9")) {
        shim_abort(method, "this is not a live IDirect3D9 object", self);
    }
    return "IDirect3D9";
}

bool read_guid(ThreadCtx& thread, std::uint32_t ea, std::uint8_t out[16]) {
    if (!readable_guest(thread, ea, 16u)) return false;
    const auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < 16u; ++i) {
        out[i] = *memory.rd8(ea + i);
    }
    return true;
}

bool guid_equals(const std::uint8_t got[16], const std::uint8_t want[16]) {
    for (std::uint32_t i = 0; i < 16u; ++i) {
        if (got[i] != want[i]) return false;
    }
    return true;
}

bool fill_device_caps(ThreadCtx& thread, std::uint32_t caps_ea,
                      std::uint32_t device_type) {
    if (!readable_guest(thread, caps_ea, kCapsBytes)) return false;
    if (!zero_guest(thread, caps_ea, kCapsBytes)) return false;
    auto& memory = thread.process->memory();
    const auto wr = [&](std::uint32_t offset, std::uint32_t value) {
        return memory.wr32(caps_ea + offset, value);
    };
    const auto wrf = [&](std::uint32_t offset, float value) {
        return memory.wr32(caps_ea + offset, std::bit_cast<std::uint32_t>(value));
    };
    return wr(0x00u, device_type) &&
           wr(0x04u, 0u) &&
           wr(0x14u, 0x80000000u) &&  // PresentationIntervals: IMMEDIATE
           wr(0x18u, 0u) &&
           wr(0x1Cu, 0x00080250u) &&
           wr(0x24u, 0x00000010u) &&  // ZTEST only
           wr(0x28u, 0x000000FFu) &&
           wr(0x2Cu, 0x00001FFFu) &&
           wr(0x30u, 0x00001FFFu) &&
           wr(0x34u, 0x000000FFu) &&
           wr(0x38u, 0x00004208u) &&
           wr(0x3Cu, 0u) &&
           wr(0x40u, 0x03030303u) &&
           wr(0x4Cu, 0x0000001Fu) &&
           wr(0x54u, 0x00000006u) &&
           wr(0x58u, 4096u) &&
           wr(0x5Cu, 4096u) &&
           wr(0x60u, 0u) &&
           wr(0x64u, 8192u) &&
           wr(0x68u, 4096u) &&
           wr(0x6Cu, 1u) &&
           wrf(0x70u, 1.0e10f) &&
           wr(0x88u, 0u) &&
           wr(0x8Cu, 8u) &&
           wr(0x90u, 0x02000000u) &&
           wr(0x94u, 8u) &&
           wr(0x98u, 8u) &&
           wr(0x9Cu, 0x00000018u) &&
           wr(0xA0u, 8u) &&
           wr(0xA4u, 0u) &&
           wr(0xA8u, 0u) &&
           wr(0xACu, 0u) &&
           wrf(0xB0u, 1.0f) &&
           wr(0xB4u, 0xFFFFFu) &&
           wr(0xB8u, 0xFFFFFu) &&
           wr(0xBCu, 16u) &&
           wr(0xC0u, 255u) &&
           wr(0xC4u, 0xFFFE0100u) &&
           wr(0xC8u, 96u) &&
           wr(0xCCu, 0xFFFF0200u) &&
           wrf(0xD0u, 8.0f);
}

bool check_device_format(std::uint32_t adapter, std::uint32_t device_type,
                         std::uint32_t usage, std::uint32_t resource_type,
                         std::uint32_t format) {
    if (adapter != 0u) return false;
    if (!valid_device_type(device_type)) return false;
    switch (resource_type) {
        case kRTypeTexture:
            if (usage != 0u && usage != kUsageRenderTarget) return false;
            if (!supported_texture_format(format)) return false;
            if (usage == kUsageRenderTarget && !is_32bpp_format(format)) {
                return false;
            }
            return true;
        case kRTypeSurface:
            if (usage != kUsageDepthStencil) return false;
            return format == kFmtD24S8;
        default:
            return false;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Exports (implemented.tsv slots)
// ---------------------------------------------------------------------------

std::uint32_t Direct3DCreate9(ThreadCtx& thread, std::uint32_t sdk_version) {
    if (thread.process == nullptr) return 0u;
    if (sdk_version != kSdkVersion) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3d9!Direct3DCreate9: "
                     "unsupported SDKVersion=%u (expected %u)\n",
                     static_cast<unsigned>(sdk_version),
                     static_cast<unsigned>(kSdkVersion));
        std::fflush(stderr);
        return 0u;
    }
    const auto* spec =
        ::age::generated::com::find_com_vtable("IDirect3D9");
    if (spec == nullptr) {
        shim_abort("Direct3DCreate9", "IDirect3D9 vtable spec is missing", 0u);
    }
    const std::uint32_t object =
        thread.process->com().create_object(thread, spec);
    if (object == 0u) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3d9!Direct3DCreate9: "
                     "IDirect3D9 object creation failed\n");
        std::fflush(stderr);
    }
    return object;
}

std::uint32_t Direct3DCreate9Ex(ThreadCtx& thread, std::uint32_t sdk_version,
                                std::uint32_t pp_d3d) {
    (void)sdk_version;
    if (thread.process == nullptr) return kInvalidCall;
    if (pp_d3d == 0u || !thread.process->memory().wr32(pp_d3d, 0u)) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3d9!Direct3DCreate9Ex: "
                     "ppD3D is NULL/uncommitted (0x%08X)\n",
                     static_cast<unsigned>(pp_d3d));
        std::fflush(stderr);
        return kInvalidCall;
    }
    return kNotAvailable;
}

// ---------------------------------------------------------------------------
// IDirect3D9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3D9_QueryInterface(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t riid,
                                            std::uint32_t ppv) {
    (void)require_object(thread, self, "IDirect3D9::QueryInterface");
    if (thread.process == nullptr) return kInvalidArg;
    auto& memory = thread.process->memory();
    if (ppv == 0u || !memory.wr32(ppv, 0u)) return kInvalidArg;
    if (riid == 0u) return kInvalidArg;
    std::uint8_t got[16] = {};
    if (!read_guid(thread, riid, got)) return kInvalidArg;
    if (!guid_equals(got, kIidUnknown) &&
        !guid_equals(got, kIidDirect3D9)) {
        return kNoInterface;
    }
    if (thread.process->com().add_ref(thread, self) == 0u) {
        shim_abort("IDirect3D9::QueryInterface", "invalid this", self);
    }
    if (!memory.wr32(ppv, self)) {
        (void)thread.process->com().release(thread, self);
        return kInvalidArg;
    }
    return kSOk;
}

std::uint32_t com_IDirect3D9_GetAdapterCount(ThreadCtx& thread,
                                             std::uint32_t self) {
    (void)require_object(thread, self, "IDirect3D9::GetAdapterCount");
    return 1u;
}

std::uint32_t com_IDirect3D9_GetAdapterIdentifier(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t adapter,
                                                  std::uint32_t flags,
                                                  std::uint32_t identifier) {
    (void)require_object(thread, self, "IDirect3D9::GetAdapterIdentifier");
    (void)flags;
    if (adapter != 0u) return kInvalidCall;
    if (!readable_guest(thread, identifier, kAdapterIdentifierBytes)) {
        return kInvalidCall;
    }
    if (!zero_guest(thread, identifier, kAdapterIdentifierBytes)) {
        return kInvalidCall;
    }
    if (!write_ascii(thread, identifier + 0u, 512u, "age-engine") ||
        !write_ascii(thread, identifier + 512u, 512u,
                     "age-engine virtual D3D9 adapter") ||
        !write_ascii(thread, identifier + 1024u, 32u, "Virtual Adapter")) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3D9_GetAdapterModeCount(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t adapter,
                                                 std::uint32_t format) {
    (void)require_object(thread, self, "IDirect3D9::GetAdapterModeCount");
    if (adapter != 0u) return kInvalidCall;
    return supported_mode_format(format) ? kAdapterModeCount : 0u;
}

std::uint32_t com_IDirect3D9_EnumAdapterModes(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t adapter,
                                              std::uint32_t format,
                                              std::uint32_t mode,
                                              std::uint32_t out_ea) {
    (void)require_object(thread, self, "IDirect3D9::EnumAdapterModes");
    if (adapter != 0u) return kInvalidCall;
    if (!supported_mode_format(format) || mode >= kAdapterModeCount) {
        return kInvalidCall;
    }
    DisplayMode m = kAdapterModes[mode];
    m.format = format;
    if (!write_display_mode(thread, out_ea, m)) return kInvalidCall;
    return kSOk;
}

std::uint32_t com_IDirect3D9_GetAdapterDisplayMode(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t adapter,
                                                   std::uint32_t out_ea) {
    (void)require_object(thread, self, "IDirect3D9::GetAdapterDisplayMode");
    if (adapter != 0u) return kInvalidCall;
    const DisplayMode mode{kDisplayWidth, kDisplayHeight, kDisplayRefreshRate,
                           kFmtX8R8G8B8};
    if (!write_display_mode(thread, out_ea, mode)) return kInvalidCall;
    return kSOk;
}

std::uint32_t com_IDirect3D9_CheckDeviceType(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t adapter,
                                             std::uint32_t device_type,
                                             std::uint32_t display_format,
                                             std::uint32_t backbuffer_format,
                                             std::uint32_t windowed) {
    (void)require_object(thread, self, "IDirect3D9::CheckDeviceType");
    (void)windowed;
    if (adapter != 0u) return kInvalidCall;
    if (!valid_device_type(device_type)) return kInvalidDevice;
    if (!supported_mode_format(display_format)) return kNotAvailable;
    if (backbuffer_format != 0u &&
        !supported_texture_format(backbuffer_format)) {
        return kNotAvailable;
    }
    return kSOk;
}

std::uint32_t com_IDirect3D9_CheckDeviceFormat(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t adapter,
                                               std::uint32_t device_type,
                                               std::uint32_t adapter_format,
                                               std::uint32_t usage,
                                               std::uint32_t resource_type,
                                               std::uint32_t check_format) {
    (void)require_object(thread, self, "IDirect3D9::CheckDeviceFormat");
    (void)adapter_format;
    if (adapter != 0u) return kInvalidCall;
    if (!valid_device_type(device_type)) return kInvalidDevice;
    return check_device_format(adapter, device_type, usage, resource_type,
                               check_format)
               ? kSOk
               : kNotAvailable;
}

std::uint32_t com_IDirect3D9_CheckDeviceMultiSampleType(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t adapter,
    std::uint32_t device_type, std::uint32_t surface_format,
    std::uint32_t windowed, std::uint32_t multisample_type,
    std::uint32_t quality_levels_ea) {
    (void)require_object(thread, self,
                         "IDirect3D9::CheckDeviceMultiSampleType");
    (void)windowed;
    if (adapter != 0u) return kInvalidCall;
    if (!valid_device_type(device_type)) return kInvalidDevice;
    if (!supported_texture_format(surface_format)) return kNotAvailable;
    std::uint32_t quality = 0u;
    if (multisample_type == 0u) quality = 1u;
    if (quality_levels_ea != 0u) {
        if (!thread.process->memory().wr32(quality_levels_ea, quality)) {
            return kInvalidCall;
        }
    }
    return multisample_type == 0u ? kSOk : kNotAvailable;
}

std::uint32_t com_IDirect3D9_CheckDepthStencilMatch(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t adapter,
    std::uint32_t device_type, std::uint32_t adapter_format,
    std::uint32_t render_target_format, std::uint32_t depth_stencil_format) {
    (void)require_object(thread, self, "IDirect3D9::CheckDepthStencilMatch");
    if (adapter != 0u) return kInvalidCall;
    if (!valid_device_type(device_type)) return kInvalidDevice;
    if (!supported_mode_format(adapter_format)) return kNotAvailable;
    if (!supported_texture_format(render_target_format)) return kNotAvailable;
    return depth_stencil_format == kFmtD24S8 ? kSOk : kNotAvailable;
}

std::uint32_t com_IDirect3D9_CheckDeviceFormatConversion(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t adapter,
    std::uint32_t device_type, std::uint32_t source_format,
    std::uint32_t target_format) {
    (void)require_object(thread, self,
                         "IDirect3D9::CheckDeviceFormatConversion");
    if (adapter != 0u) return kInvalidCall;
    if (!valid_device_type(device_type)) return kInvalidDevice;
    if (!supported_texture_format(source_format) ||
        !supported_texture_format(target_format)) {
        return kNotAvailable;
    }
    return kSOk;
}

std::uint32_t com_IDirect3D9_GetDeviceCaps(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t adapter,
                                           std::uint32_t device_type,
                                           std::uint32_t caps_ea) {
    (void)require_object(thread, self, "IDirect3D9::GetDeviceCaps");
    if (adapter != 0u) return kInvalidCall;
    if (!valid_device_type(device_type)) return kInvalidDevice;
    if (!fill_device_caps(thread, caps_ea, device_type)) return kInvalidCall;
    return kSOk;
}

std::uint32_t com_IDirect3D9_GetAdapterMonitor(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t adapter) {
    (void)require_object(thread, self, "IDirect3D9::GetAdapterMonitor");
    if (adapter != 0u) return 0u;
    return 0x00010001u;
}

std::uint32_t com_IDirect3D9_CreateDevice(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t adapter,
    std::uint32_t device_type, std::uint32_t hwnd,
    std::uint32_t behavior_flags, std::uint32_t present_params_ea,
    std::uint32_t out_device_ea) {
    (void)require_object(thread, self, "IDirect3D9::CreateDevice");
    return create_device_object(thread, self, adapter, device_type, hwnd,
                                behavior_flags, present_params_ea,
                                out_device_ea);
}

}  // namespace age::runtime::win32::d3d9

namespace age::runtime::win32::d3d9 {

bool fill_device_caps_shared(ThreadCtx& thread, std::uint32_t caps_ea,
                             std::uint32_t device_type) {
    return fill_device_caps(thread, caps_ea, device_type);
}

}  // namespace age::runtime::win32::d3d9
