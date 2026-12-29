// age-engine Win32 semantic layer: DirectShow / AMMultiMediaStream COM shape layer.
//
// Ported from apps/emulator-lift/src/win32-shim/quartz_video.cpp (shape layer):
//   * CLSID_FilterGraph / CLSID_FilterGraphNoThread return a guest COM
//     IGraphBuilder (or any requested DirectShow view on the same 'VGS1' state).
//   * CLSID_AMMultiMediaStream returns a guest COM IAMMultiMediaStream (or
//     IMultiMediaStream / IUnknown view).
//   * CLSID_MemoryAllocator and unknown CLSIDs are rejected with
//     CLASS_E_CLASSNOTAVAILABLE (never fabricate a fake allocator).
//   * Unknown IIDs (e.g. engine media stream IIDs 0x0052FC18 / 0x0052FC08)
//     return E_NOINTERFACE.
//   * Immediate completion model: IMediaEvent::WaitForCompletion and GetEvent
//     immediately report EC_COMPLETE (1), IMediaSeeking returns 0,
//     IMediaPosition returns 0.0 (rate 1.0), IBasicAudio/IBasicVideo return 0.
//
// Lifetime:
//   The 0x40-byte 'VGS1' guest-heap state block tracks live COM interface
//   objects in kOffLiveCount (0x3C).  Each interface caches its EA in the
//   matching state slot while alive so QI returns the same EA without adding
//   a self-referential cycle; on_zero clears the slot, decrements the live
//   count, and frees the state block when the last interface is released.

#include "quartz_dshow.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>

#include "runtime/com.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/win32/dshow/graph.h"
#include "win32_com_thunks.hpp"

namespace age::runtime::win32::quartz {
namespace {

using ::age::generated::com::find_com_vtable;

// ---- Return codes (winerror.h / strmif.h) ----
constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kSFalse = 0x00000001u;
constexpr std::uint32_t kENotImpl = 0x80004001u;
constexpr std::uint32_t kENoInterface = 0x80004002u;
constexpr std::uint32_t kEPointer = 0x80004003u;
constexpr std::uint32_t kEFail = 0x80004005u;
constexpr std::uint32_t kEOutOfMemory = 0x8007000Eu;
constexpr std::uint32_t kEInvalidArg = 0x80070057u;
constexpr std::uint32_t kClassEClassNotAvailable = 0x80040111u;

// IMediaEvent event code (strmif.h)
constexpr std::uint32_t kEcComplete = 0x00000001u;

// ---- IID / CLSID (16 bytes, memory byte order matching quartz_video.cpp) ----
constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
// IID_IGraphBuilder {56A868A9-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidGraphBuilder[16] = {
    0xA9, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IFilterGraph {56A868A3-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidFilterGraph[16] = {
    0xA3, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IMediaControl {56A868B1-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidMediaControl[16] = {
    0xB1, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IMediaSeeking {36B73880-C2C8-11CF-8B46-00805F6CEF60}
constexpr std::uint8_t kIidMediaSeeking[16] = {
    0x80, 0x38, 0xB7, 0x36, 0xC8, 0xC2, 0xCF, 0x11,
    0x8B, 0x46, 0x00, 0x80, 0x5F, 0x6C, 0xEF, 0x60};
// IID_IMediaPosition {56A868B2-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidMediaPosition[16] = {
    0xB2, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IVideoWindow {56A868B4-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidVideoWindow[16] = {
    0xB4, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IMediaEvent {56A868B6-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidMediaEvent[16] = {
    0xB6, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IMediaEventEx {56A868C0-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidMediaEventEx[16] = {
    0xC0, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IBasicAudio {56A868B3-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidBasicAudio[16] = {
    0xB3, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IBasicVideo {56A868B5-0AD4-11CE-B03A-0020AF0BA770}
constexpr std::uint8_t kIidBasicVideo[16] = {
    0xB5, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
    0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// IID_IAMMultiMediaStream {BEBE595C-9A6F-11D0-8FDE-00C04FD9189D}
constexpr std::uint8_t kIidAmMultiMediaStream[16] = {
    0x5C, 0x59, 0xBE, 0xBE, 0x6F, 0x9A, 0xD0, 0x11,
    0x8F, 0xDE, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D};
// IID_IMultiMediaStream {B502D1BD-9A57-11D0-8FDE-00C04FD9189D}
constexpr std::uint8_t kIidMultiMediaStream[16] = {
    0xBD, 0xD1, 0x02, 0xB5, 0x57, 0x9A, 0xD0, 0x11,
    0x8F, 0xDE, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D};

// CLSID_FilterGraph {E436EBB3-524F-11CE-9F53-0020AF0BA770}
constexpr std::uint8_t kClsidFilterGraph[16] = {
    0xB3, 0xEB, 0x36, 0xE4, 0x4F, 0x52, 0xCE, 0x11,
    0x9F, 0x53, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// CLSID_FilterGraphNoThread {E436EBB2-524F-11CE-9F53-0020AF0BA770}
constexpr std::uint8_t kClsidFilterGraphNoThread[16] = {
    0xB2, 0xEB, 0x36, 0xE4, 0x4F, 0x52, 0xCE, 0x11,
    0x9F, 0x53, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
// CLSID_AMMultiMediaStream {49C47CE5-9BA4-11D0-8212-00C04FC32C45}
constexpr std::uint8_t kClsidAmMultiMediaStream[16] = {
    0xE5, 0x7C, 0xC4, 0x49, 0xA4, 0x9B, 0xD0, 0x11,
    0x82, 0x12, 0x00, 0xC0, 0x4F, 0xC3, 0x2C, 0x45};
// CLSID_MemoryAllocator {1E651CC0-B199-11D0-8212-00C04FC32C45}
constexpr std::uint8_t kClsidMemoryAllocator[16] = {
    0xC0, 0x1C, 0x65, 0x1E, 0x99, 0xB1, 0xD0, 0x11,
    0x82, 0x12, 0x00, 0xC0, 0x4F, 0xC3, 0x2C, 0x45};

// ---- Shared 'VGS1' guest-heap state block ----
constexpr std::uint32_t kStateMagic = 0x31534756u;  // 'VGS1'
constexpr std::uint32_t kOffMagic = 0x00u;
constexpr std::uint32_t kOffGraph = 0x04u;
constexpr std::uint32_t kOffControl = 0x08u;
constexpr std::uint32_t kOffEvent = 0x0Cu;
constexpr std::uint32_t kOffSeeking = 0x10u;
constexpr std::uint32_t kOffPosition = 0x14u;
constexpr std::uint32_t kOffVideo = 0x18u;
constexpr std::uint32_t kOffBasicAudio = 0x1Cu;
constexpr std::uint32_t kOffBasicVideo = 0x20u;
constexpr std::uint32_t kOffStream = 0x24u;
constexpr std::uint32_t kOffChild = 0x28u;
constexpr std::uint32_t kOffRunState = 0x2Cu;   // 0=stopped 1=paused 2=running
constexpr std::uint32_t kOffCompleted = 0x30u;
constexpr std::uint32_t kOffSeen = 0x34u;
constexpr std::uint32_t kOffLiveCount = 0x3Cu;
constexpr std::uint32_t kStateBytes = 0x40u;

enum class Role {
    Unknown = 0,
    Graph,
    Control,
    Event,
    Seeking,
    Position,
    Video,
    BasicAudio,
    BasicVideo,
    Stream,
    Child,
    Self,
};

bool guid_eq(const std::uint8_t a[16], const std::uint8_t b[16]) {
    return std::memcmp(a, b, 16) == 0;
}

const char* role_name(Role r) {
    switch (r) {
        case Role::Graph: return "IGraphBuilder";
        case Role::Control: return "IMediaControl";
        case Role::Event: return "IMediaEvent";
        case Role::Seeking: return "IMediaSeeking";
        case Role::Position: return "IMediaPosition";
        case Role::Video: return "IVideoWindow";
        case Role::BasicAudio: return "IBasicAudio";
        case Role::BasicVideo: return "IBasicVideo";
        case Role::Stream: return "IAMMultiMediaStream";
        case Role::Child: return "IMultiMediaStream";
        case Role::Self: return "IUnknown";
        default: return "?";
    }
}

std::uint32_t slot_for(Role r) {
    switch (r) {
        case Role::Graph: return kOffGraph;
        case Role::Control: return kOffControl;
        case Role::Event: return kOffEvent;
        case Role::Seeking: return kOffSeeking;
        case Role::Position: return kOffPosition;
        case Role::Video: return kOffVideo;
        case Role::BasicAudio: return kOffBasicAudio;
        case Role::BasicVideo: return kOffBasicVideo;
        case Role::Stream: return kOffStream;
        case Role::Child: return kOffChild;
        default: return 0u;
    }
}

Role role_for_iid(const std::uint8_t g[16]) {
    if (guid_eq(g, kIidUnknown)) return Role::Self;
    if (guid_eq(g, kIidGraphBuilder) || guid_eq(g, kIidFilterGraph)) return Role::Graph;
    if (guid_eq(g, kIidMediaControl)) return Role::Control;
    if (guid_eq(g, kIidMediaEvent) || guid_eq(g, kIidMediaEventEx)) return Role::Event;
    if (guid_eq(g, kIidMediaSeeking)) return Role::Seeking;
    if (guid_eq(g, kIidMediaPosition)) return Role::Position;
    if (guid_eq(g, kIidVideoWindow)) return Role::Video;
    if (guid_eq(g, kIidBasicAudio)) return Role::BasicAudio;
    if (guid_eq(g, kIidBasicVideo)) return Role::BasicVideo;
    if (guid_eq(g, kIidAmMultiMediaStream)) return Role::Stream;
    if (guid_eq(g, kIidMultiMediaStream)) return Role::Child;
    return Role::Unknown;
}

bool read_guid(ThreadCtx& thread, std::uint32_t ea, std::uint8_t out[16]) {
    if (thread.process == nullptr || ea == 0u) return false;
    auto& mem = thread.process->memory();
    if (!mem.range_readable(ea, 16u)) return false;
    std::memcpy(out, mem.base() + ea, 16u);
    return true;
}

void write_u32(ThreadCtx& thread, std::uint32_t ea, std::uint32_t v) {
    if (thread.process == nullptr || ea == 0u) return;
    auto& mem = thread.process->memory();
    if (mem.range_writable(ea, 4u)) (void)mem.wr32(ea, v);
}

void write_u64(ThreadCtx& thread, std::uint32_t ea, std::uint64_t v) {
    if (thread.process == nullptr || ea == 0u) return;
    auto& mem = thread.process->memory();
    if (mem.range_writable(ea, 8u)) {
        (void)mem.wr32(ea, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
        (void)mem.wr32(ea + 4u, static_cast<std::uint32_t>(v >> 32));
    }
}

void write_guid_zero(ThreadCtx& thread, std::uint32_t ea) {
    if (thread.process == nullptr || ea == 0u) return;
    auto& mem = thread.process->memory();
    if (mem.range_writable(ea, 16u)) {
        std::memset(mem.base() + ea, 0, 16u);
    }
}

std::uint32_t state_u32(ThreadCtx& thread, std::uint32_t st, std::uint32_t off) {
    if (thread.process == nullptr || st == 0u) return 0u;
    auto& mem = thread.process->memory();
    if (!mem.range_readable(st + off, 4u)) return 0u;
    return mem.rd32(st + off).value_or(0u);
}

void state_wr32(ThreadCtx& thread, std::uint32_t st, std::uint32_t off, std::uint32_t v) {
    if (thread.process == nullptr || st == 0u) return;
    auto& mem = thread.process->memory();
    if (mem.range_writable(st + off, 4u)) (void)mem.wr32(st + off, v);
}

std::uint32_t state_of(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr || !thread.process->com().find(self)) return 0u;
    return thread.process->com().user_of(self);
}

bool commit_guest_block(ThreadCtx& thread, std::uint32_t address, std::uint32_t bytes) {
    if (thread.process == nullptr || address == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(address) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    constexpr std::uint32_t kPageSize = 4096u;
    const std::uint32_t page_base = address & ~(kPageSize - 1u);
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + (kPageSize - 1u)) & ~static_cast<std::uint64_t>(kPageSize - 1u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base, MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

std::uint32_t create_state(ThreadCtx& thread) {
    if (thread.process == nullptr) return 0u;
    auto& heap = thread.process->heap();
    const std::uint32_t st = heap.allocate(kStateBytes, 16u);
    if (st == 0u) return 0u;
    if (!commit_guest_block(thread, st, kStateBytes)) {
        (void)heap.release(st);
        return 0u;
    }
    std::memset(thread.process->memory().base() + st, 0, kStateBytes);
    state_wr32(thread, st, kOffMagic, kStateMagic);
    return st;
}

std::unordered_map<std::uint32_t, std::unique_ptr<dshow::Graph>>& graph_map() {
    static std::unordered_map<std::uint32_t, std::unique_ptr<dshow::Graph>> map;
    return map;
}

dshow::Graph* graph_of_state(std::uint32_t st) {
    if (st == 0u) return nullptr;
    auto& m = graph_map();
    auto it = m.find(st);
    return it == m.end() ? nullptr : it->second.get();
}

void write_double(ThreadCtx& thread, std::uint32_t ea, double v) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    write_u64(thread, ea, bits);
}

void release_role_state(ThreadCtx& thread, std::uint32_t st, Role role) {
    if (thread.process == nullptr || st == 0u) return;
    const std::uint32_t slot = slot_for(role);
    if (slot != 0u) state_wr32(thread, st, slot, 0u);
    const std::uint32_t live = state_u32(thread, st, kOffLiveCount);
    if (live <= 1u) {
        graph_map().erase(st);
        state_wr32(thread, st, kOffLiveCount, 0u);
        (void)thread.process->heap().release(st);
    } else {
        state_wr32(thread, st, kOffLiveCount, live - 1u);
    }
}

template <Role R>
void on_zero_role(ThreadCtx& thread, std::uint32_t user) {
    release_role_state(thread, user, R);
}

ComOnZero on_zero_for(Role r) {
    switch (r) {
        case Role::Graph: return &on_zero_role<Role::Graph>;
        case Role::Control: return &on_zero_role<Role::Control>;
        case Role::Event: return &on_zero_role<Role::Event>;
        case Role::Seeking: return &on_zero_role<Role::Seeking>;
        case Role::Position: return &on_zero_role<Role::Position>;
        case Role::Video: return &on_zero_role<Role::Video>;
        case Role::BasicAudio: return &on_zero_role<Role::BasicAudio>;
        case Role::BasicVideo: return &on_zero_role<Role::BasicVideo>;
        case Role::Stream: return &on_zero_role<Role::Stream>;
        case Role::Child: return &on_zero_role<Role::Child>;
        default: return nullptr;
    }
}

// Returns a guest COM object for `role` belonging to state block `st`.
// If a live object is already cached in `st`, returns it with `*created = false`
// (caller must call add_ref if handing out a new reference).
// Otherwise allocates a new object with refcount 1, caches its EA, increments
// `kOffLiveCount`, and sets `*created = true`.
std::uint32_t ensure_interface(ThreadCtx& thread, std::uint32_t st, Role role,
                               bool* created) {
    if (created != nullptr) *created = false;
    if (thread.process == nullptr || st == 0u) return 0u;
    const std::uint32_t slot = slot_for(role);
    if (slot == 0u) return 0u;

    auto& com = thread.process->com();
    const std::uint32_t existing = state_u32(thread, st, slot);
    if (existing != 0u && com.find(existing) &&
        com.is_interface(existing, role_name(role))) {
        return existing;
    }

    const ComVtableSpec* spec = find_com_vtable(role_name(role));
    if (spec == nullptr) {
        std::fprintf(stderr,
                     "age-engine quartz: find_com_vtable(\"%s\") returned null\n",
                     role_name(role));
        std::fflush(stderr);
        return 0u;
    }

    const std::uint32_t obj = com.create_object(thread, spec, st, on_zero_for(role));
    if (obj == 0u) return 0u;
    state_wr32(thread, st, slot, obj);
    state_wr32(thread, st, kOffLiveCount, state_u32(thread, st, kOffLiveCount) + 1u);
    if (created != nullptr) *created = true;
    return obj;
}

Role role_of_object(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr || !thread.process->com().find(self)) {
        return Role::Unknown;
    }
    const auto iface = thread.process->com().iface_of(self);
    if (iface == "IGraphBuilder") return Role::Graph;
    if (iface == "IMediaControl") return Role::Control;
    if (iface == "IMediaEvent") return Role::Event;
    if (iface == "IMediaSeeking") return Role::Seeking;
    if (iface == "IMediaPosition") return Role::Position;
    if (iface == "IVideoWindow") return Role::Video;
    if (iface == "IBasicAudio") return Role::BasicAudio;
    if (iface == "IBasicVideo") return Role::BasicVideo;
    if (iface == "IAMMultiMediaStream") return Role::Stream;
    if (iface == "IMultiMediaStream") return Role::Child;
    return Role::Unknown;
}

std::uint32_t ensure_and_addref(ThreadCtx& thread, std::uint32_t st, Role role) {
    bool created = false;
    const std::uint32_t obj = ensure_interface(thread, st, role, &created);
    if (obj == 0u) return 0u;
    if (!created) (void)thread.process->com().add_ref(thread, obj);
    return obj;
}

}  // namespace

// -------------------------------------------------------------------------
// CoCreateInstance entry point (called from ole32.cpp)
// -------------------------------------------------------------------------
bool co_create_instance(ThreadCtx& thread, const std::uint8_t clsid[16],
                        const std::uint8_t iid[16], std::uint32_t* out_obj,
                        std::uint32_t* out_hr) {
    if (out_obj != nullptr) *out_obj = 0u;
    if (out_hr != nullptr) *out_hr = kClassEClassNotAvailable;

    if (guid_eq(clsid, kClsidFilterGraph) ||
        guid_eq(clsid, kClsidFilterGraphNoThread)) {
        const Role role = role_for_iid(iid);
        if (role == Role::Unknown) {
            if (out_hr != nullptr) *out_hr = kENoInterface;
            return true;
        }
        const std::uint32_t st = create_state(thread);
        if (st == 0u) {
            if (out_hr != nullptr) *out_hr = kEOutOfMemory;
            return true;
        }
        const Role target = (role == Role::Self) ? Role::Graph : role;
        const std::uint32_t obj = ensure_and_addref(thread, st, target);
        if (obj == 0u) {
            (void)thread.process->heap().release(st);
            if (out_hr != nullptr) *out_hr = kEOutOfMemory;
            return true;
        }
        auto g = std::make_unique<dshow::Graph>(thread);
        if (target == Role::Graph) {
            g->setGraphUnknown(obj);
        }
        graph_map()[st] = std::move(g);
        if (out_obj != nullptr) *out_obj = obj;
        if (out_hr != nullptr) *out_hr = kSOk;
        return true;
    }

    if (guid_eq(clsid, kClsidAmMultiMediaStream)) {
        const Role role = role_for_iid(iid);
        if (role != Role::Self && role != Role::Stream && role != Role::Child) {
            if (out_hr != nullptr) *out_hr = kENoInterface;
            return true;
        }
        const std::uint32_t st = create_state(thread);
        if (st == 0u) {
            if (out_hr != nullptr) *out_hr = kEOutOfMemory;
            return true;
        }
        const Role target = (role == Role::Child) ? Role::Child : Role::Stream;
        const std::uint32_t obj = ensure_and_addref(thread, st, target);
        if (obj == 0u) {
            (void)thread.process->heap().release(st);
            if (out_hr != nullptr) *out_hr = kEOutOfMemory;
            return true;
        }
        auto g = std::make_unique<dshow::Graph>(thread);
        if (target == Role::Graph) {
            g->setGraphUnknown(obj);
        }
        graph_map()[st] = std::move(g);
        if (out_obj != nullptr) *out_obj = obj;
        if (out_hr != nullptr) *out_hr = kSOk;
        return true;
    }

    if (guid_eq(clsid, kClsidMemoryAllocator)) {
        std::fprintf(stderr,
                     "age-engine quartz!CoCreateInstance: CLSID_MemoryAllocator "
                     "rejected with CLASS_E_CLASSNOTAVAILABLE\n");
        std::fflush(stderr);
        if (out_hr != nullptr) *out_hr = kClassEClassNotAvailable;
        return true;
    }

    return false;
}

// -------------------------------------------------------------------------
// IUnknown (shared)
// -------------------------------------------------------------------------
std::uint32_t com_QueryInterface(ThreadCtx& thread, std::uint32_t self,
                                 std::uint32_t riid, std::uint32_t ppv) {
    if (thread.process == nullptr) return kEInvalidArg;
    if (ppv == 0u) return kEPointer;
    if (!thread.process->memory().range_writable(ppv, 4u)) return kEInvalidArg;
    write_u32(thread, ppv, 0u);
    std::uint8_t guid[16] = {};
    if (!read_guid(thread, riid, guid)) return kEInvalidArg;

    const Role self_role = role_of_object(thread, self);
    const std::uint32_t st = state_of(thread, self);
    if (self_role == Role::Unknown || st == 0u) return kENoInterface;

    const Role role = role_for_iid(guid);
    if (role == Role::Unknown) return kENoInterface;

    std::uint32_t obj = self;
    if (role == Role::Self || role == self_role) {
        (void)thread.process->com().add_ref(thread, self);
        obj = self;
    } else {
        obj = ensure_and_addref(thread, st, role);
        if (obj == 0u) return kEOutOfMemory;
    }
    write_u32(thread, ppv, obj);
    return kSOk;
}

std::uint32_t com_stream_QueryInterface(ThreadCtx& thread, std::uint32_t self,
                                        std::uint32_t riid, std::uint32_t ppv) {
    if (thread.process == nullptr) return kEInvalidArg;
    if (ppv == 0u) return kEPointer;
    if (!thread.process->memory().range_writable(ppv, 4u)) return kEInvalidArg;
    write_u32(thread, ppv, 0u);
    std::uint8_t guid[16] = {};
    if (!read_guid(thread, riid, guid)) return kEInvalidArg;

    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kENoInterface;

    const Role role = role_for_iid(guid);
    if (role == Role::Self || role == Role::Stream) {
        (void)thread.process->com().add_ref(thread, self);
        write_u32(thread, ppv, self);
        return kSOk;
    }
    if (role == Role::Child) {
        const std::uint32_t child = ensure_and_addref(thread, st, Role::Child);
        if (child == 0u) return kEOutOfMemory;
        write_u32(thread, ppv, child);
        return kSOk;
    }
    // Engine-specific media stream IIDs (e.g. 0x0052FC18 / 0x0052FC08) need
    // real DDraw surfaces; reject cleanly with E_NOINTERFACE.
    return kENoInterface;
}

std::uint32_t com_stream_child_QueryInterface(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t riid,
                                              std::uint32_t ppv) {
    if (thread.process == nullptr) return kEInvalidArg;
    if (ppv == 0u) return kEPointer;
    if (!thread.process->memory().range_writable(ppv, 4u)) return kEInvalidArg;
    write_u32(thread, ppv, 0u);
    std::uint8_t guid[16] = {};
    if (!read_guid(thread, riid, guid)) return kEInvalidArg;

    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kENoInterface;

    const Role role = role_for_iid(guid);
    if (role == Role::Self || role == Role::Child) {
        (void)thread.process->com().add_ref(thread, self);
        write_u32(thread, ppv, self);
        return kSOk;
    }
    if (role == Role::Graph) {
        const std::uint32_t graph = ensure_and_addref(thread, st, Role::Graph);
        if (graph == 0u) return kEFail;
        write_u32(thread, ppv, graph);
        return kSOk;
    }
    return kENoInterface;
}

std::uint32_t com_AddRef(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    return thread.process->com().add_ref(thread, self);
}

std::uint32_t com_Release(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    return thread.process->com().release(thread, self);
}

// -------------------------------------------------------------------------
// Generic shape-layer helpers
// -------------------------------------------------------------------------
std::uint32_t com_shape_ok_0(ThreadCtx&, std::uint32_t) { return kSOk; }
std::uint32_t com_shape_ok_1(ThreadCtx&, std::uint32_t, std::uint32_t) { return kSOk; }
std::uint32_t com_shape_ok_2(ThreadCtx&, std::uint32_t, std::uint32_t, std::uint32_t) {
    return kSOk;
}
std::uint32_t com_shape_ok_3(ThreadCtx&, std::uint32_t, std::uint32_t, std::uint32_t,
                             std::uint32_t) {
    return kSOk;
}
std::uint32_t com_shape_ok_4(ThreadCtx&, std::uint32_t, std::uint32_t, std::uint32_t,
                             std::uint32_t, std::uint32_t) {
    return kSOk;
}

std::uint32_t com_zero_out1_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1) {
    write_u32(thread, out1, 0u);
    return kSOk;
}

std::uint32_t com_zero_out2_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1,
                               std::uint32_t out2) {
    write_u32(thread, out1, 0u);
    write_u32(thread, out2, 0u);
    return kSOk;
}

std::uint32_t com_zero_out4_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1,
                               std::uint32_t out2, std::uint32_t out3,
                               std::uint32_t out4) {
    write_u32(thread, out1, 0u);
    write_u32(thread, out2, 0u);
    write_u32(thread, out3, 0u);
    write_u32(thread, out4, 0u);
    return kSOk;
}

std::uint32_t com_zero_u64_1_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1) {
    write_u64(thread, out1, 0ull);
    return kSOk;
}

std::uint32_t com_zero_u64_2_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1,
                                std::uint32_t out2) {
    write_u64(thread, out1, 0ull);
    write_u64(thread, out2, 0ull);
    return kSOk;
}

std::uint32_t com_double_one_1_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1) {
    write_u64(thread, out1, 0x3FF0000000000000ull);  // 1.0
    return kSOk;
}

std::uint32_t com_zero_guid1_ok(ThreadCtx& thread, std::uint32_t, std::uint32_t out1) {
    write_guid_zero(thread, out1);
    return kSOk;
}

// -------------------------------------------------------------------------
// IDispatch (shape layer: no automation)
// -------------------------------------------------------------------------
std::uint32_t com_IDispatch_GetTypeInfoCount(ThreadCtx& thread, std::uint32_t,
                                             std::uint32_t pctinfo) {
    write_u32(thread, pctinfo, 0u);
    return kSOk;
}

std::uint32_t com_IDispatch_GetTypeInfo(ThreadCtx& thread, std::uint32_t, std::uint32_t,
                                        std::uint32_t, std::uint32_t ppTInfo) {
    write_u32(thread, ppTInfo, 0u);
    return kSOk;
}

std::uint32_t com_IDispatch_GetIDsOfNames(ThreadCtx&, std::uint32_t, std::uint32_t,
                                          std::uint32_t, std::uint32_t, std::uint32_t,
                                          std::uint32_t) {
    return kENotImpl;
}

std::uint32_t com_IDispatch_Invoke(ThreadCtx&, std::uint32_t, std::uint32_t,
                                   std::uint32_t, std::uint32_t, std::uint32_t,
                                   std::uint32_t, std::uint32_t, std::uint32_t,
                                   std::uint32_t) {
    return kENotImpl;
}

// -------------------------------------------------------------------------
// IGraphBuilder
// -------------------------------------------------------------------------
std::uint32_t com_IGraphBuilder_AddFilter(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t pFilter,
                                          std::uint32_t pName) {
    const std::uint32_t st = state_of(thread, self);
    if (auto* g = graph_of_state(st)) {
        g->setGraphUnknown(self);
        std::string err;
        (void)g->addFilter(pFilter, pName, &err);
    }
    return kSOk;
}

std::uint32_t com_IGraphBuilder_EnumFilters(ThreadCtx& thread, std::uint32_t,
                                            std::uint32_t ppEnum) {
    write_u32(thread, ppEnum, 0u);
    return kENotImpl;
}

std::uint32_t com_IGraphBuilder_FindFilterByName(ThreadCtx& thread, std::uint32_t,
                                                 std::uint32_t, std::uint32_t ppFilter) {
    write_u32(thread, ppFilter, 0u);
    return kENotImpl;
}

std::uint32_t com_IGraphBuilder_Render(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t pPinOut) {
    const std::uint32_t st = state_of(thread, self);
    if (auto* g = graph_of_state(st)) {
        if (g->hasFilters()) {
            std::string err;
            (void)g->render(pPinOut, &err);
        }
    }
    return kSOk;
}

std::uint32_t com_IGraphBuilder_RenderFile(ThreadCtx&, std::uint32_t, std::uint32_t,
                                           std::uint32_t) {
    return kSOk;
}

std::uint32_t com_IGraphBuilder_AddSourceFilter(ThreadCtx& thread, std::uint32_t,
                                                std::uint32_t, std::uint32_t,
                                                std::uint32_t ppFilter) {
    write_u32(thread, ppFilter, 0u);
    return kENotImpl;
}

// -------------------------------------------------------------------------
// IMediaControl
// -------------------------------------------------------------------------
std::uint32_t com_IMediaControl_Run(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    if (auto* g = graph_of_state(st); g != nullptr && g->hasFilters()) {
        g->run();
        state_wr32(thread, st, kOffRunState, static_cast<std::uint32_t>(g->state()));
        state_wr32(thread, st, kOffCompleted, g->stats().completed ? 1u : 0u);
        return kSOk;
    }
    state_wr32(thread, st, kOffRunState, 2u);
    state_wr32(thread, st, kOffCompleted, 0u);
    return kSOk;
}

std::uint32_t com_IMediaControl_Pause(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    if (auto* g = graph_of_state(st); g != nullptr && g->hasFilters()) {
        g->pause();
        state_wr32(thread, st, kOffRunState, static_cast<std::uint32_t>(g->state()));
        return kSOk;
    }
    state_wr32(thread, st, kOffRunState, 1u);
    return kSOk;
}

std::uint32_t com_IMediaControl_Stop(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    if (auto* g = graph_of_state(st); g != nullptr && g->hasFilters()) {
        g->stop();
        state_wr32(thread, st, kOffRunState, static_cast<std::uint32_t>(g->state()));
        return kSOk;
    }
    state_wr32(thread, st, kOffRunState, 0u);
    return kSOk;
}

std::uint32_t com_IMediaControl_GetState(ThreadCtx& thread, std::uint32_t self,
                                         std::uint32_t, std::uint32_t pfs) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    if (auto* g = graph_of_state(st); g != nullptr && g->hasFilters()) {
        write_u32(thread, pfs, static_cast<std::uint32_t>(g->state()));
        return kSOk;
    }
    write_u32(thread, pfs, state_u32(thread, st, kOffRunState));
    return kSOk;
}

// -------------------------------------------------------------------------
// IMediaPosition / IBasicAudio
// -------------------------------------------------------------------------
std::uint32_t com_IMediaPosition_get_Duration(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t plength) {
    const std::uint32_t st = state_of(thread, self);
    const auto* g = graph_of_state(st);
    write_double(thread, plength, g != nullptr ? g->duration() : 0.0);
    return kSOk;
}

std::uint32_t com_IMediaPosition_get_PrerollTime(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t pllTime) {
    const std::uint32_t st = state_of(thread, self);
    const auto* g = graph_of_state(st);
    write_double(thread, pllTime, g != nullptr ? g->prerollTime() : 0.0);
    return kSOk;
}

std::uint32_t com_IMediaPosition_get_CurrentPosition(ThreadCtx& thread,
                                                     std::uint32_t self,
                                                     std::uint32_t pllTime) {
    const std::uint32_t st = state_of(thread, self);
    auto* g = graph_of_state(st);
    write_double(thread, pllTime, g != nullptr ? g->currentPosition() : 0.0);
    return kSOk;
}

std::uint32_t com_IMediaPosition_get_StopTime(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t pllTime) {
    const std::uint32_t st = state_of(thread, self);
    const auto* g = graph_of_state(st);
    write_double(thread, pllTime, g != nullptr ? g->stopPosition() : 0.0);
    return kSOk;
}

std::uint32_t com_IBasicAudio_put_Volume(ThreadCtx& thread, std::uint32_t self,
                                         std::uint32_t lVolume) {
    const std::uint32_t st = state_of(thread, self);
    if (auto* g = graph_of_state(st)) {
        const std::int32_t db100 = static_cast<std::int32_t>(lVolume);
        g->setVolumeDb(static_cast<double>(db100) / 100.0);
    }
    return kSOk;
}

std::uint32_t com_IMediaControl_AddSourceFilter(ThreadCtx& thread, std::uint32_t,
                                                std::uint32_t, std::uint32_t ppUnk) {
    write_u32(thread, ppUnk, 0u);
    return kSOk;
}

std::uint32_t com_get_filter_graph(ThreadCtx& thread, std::uint32_t self,
                                   std::uint32_t ppGraph) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    const std::uint32_t graph = ensure_and_addref(thread, st, Role::Graph);
    write_u32(thread, ppGraph, graph);
    return graph != 0u ? kSOk : kEFail;
}

// -------------------------------------------------------------------------
// IMediaEvent
// -------------------------------------------------------------------------
std::uint32_t com_IMediaEvent_GetEvent(ThreadCtx& thread, std::uint32_t,
                                       std::uint32_t lEventCode,
                                       std::uint32_t lParam1,
                                       std::uint32_t lParam2,
                                       std::uint32_t) {
    write_u32(thread, lEventCode, kEcComplete);
    write_u32(thread, lParam1, 0u);
    write_u32(thread, lParam2, 0u);
    return kSOk;
}

std::uint32_t com_IMediaEvent_WaitForCompletion(ThreadCtx& thread, std::uint32_t self,
                                                std::uint32_t,
                                                std::uint32_t pEvCode) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    write_u32(thread, pEvCode, kEcComplete);
    state_wr32(thread, st, kOffCompleted, 1u);
    return kSOk;
}

// -------------------------------------------------------------------------
// IMediaSeeking
// -------------------------------------------------------------------------
std::uint32_t com_IMediaSeeking_ConvertTimeFormat(ThreadCtx& thread, std::uint32_t,
                                                  std::uint32_t pTarget,
                                                  std::uint32_t, std::uint32_t,
                                                  std::uint32_t, std::uint32_t) {
    write_u64(thread, pTarget, 0ull);
    return kSOk;
}

// -------------------------------------------------------------------------
// IAMMultiMediaStream / IMultiMediaStream
// -------------------------------------------------------------------------
std::uint32_t com_IAMMultiMediaStream_GetMediaStream(ThreadCtx& thread,
                                                     std::uint32_t self,
                                                     std::uint32_t,
                                                     std::uint32_t ppMediaStream) {
    const std::uint32_t st = state_of(thread, self);
    if (st == 0u) return kEFail;
    const std::uint32_t child = ensure_and_addref(thread, st, Role::Child);
    write_u32(thread, ppMediaStream, child);
    return child != 0u ? kSOk : kEFail;
}

std::uint32_t com_IAMMultiMediaStream_AddMediaStream(ThreadCtx& thread,
                                                     std::uint32_t,
                                                     std::uint32_t,
                                                     std::uint32_t,
                                                     std::uint32_t,
                                                     std::uint32_t ppNewStream) {
    write_u32(thread, ppNewStream, 0u);
    return kSOk;
}

std::uint32_t com_IMultiMediaStream_GetMediaStream(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t,
                                                   std::uint32_t ppMediaStream) {
    if (thread.process == nullptr) return kEFail;
    (void)thread.process->com().add_ref(thread, self);
    write_u32(thread, ppMediaStream, self);
    return kSOk;
}

std::uint32_t com_stream_EnumMediaStreams(ThreadCtx& thread, std::uint32_t,
                                          std::uint32_t,
                                          std::uint32_t ppMediaStream) {
    write_u32(thread, ppMediaStream, 0u);
    return kSFalse;
}

}  // namespace age::runtime::win32::quartz
