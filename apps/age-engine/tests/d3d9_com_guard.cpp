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
#include "runtime/d3dx9_x.h"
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
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kFail = 0x80004005u;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kNotAvailable = 0x8876086Au;
constexpr std::uint32_t kD3dxErrInvalidData = 0x88760B59u;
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
    if (std::string(case_name).rfind("frame_", 0) == 0) {
        ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
        (void)process.memory().virtual_alloc(
            layout::kGuestHeapBase, layout::kGuestHeapSize,
            MemoryArena::AllocMode::Reserve, MemoryProtection::ReadWrite);
        const std::uint32_t scratch_ea = process.memory().virtual_alloc(
            kScratch, kScratchBytes, MemoryArena::AllocMode::ReserveCommit,
            MemoryProtection::ReadWrite);
        if (scratch_ea != kScratch) return 2;
        auto death_thread = process.create_thread();
        ThreadActivation active(*death_thread);
        auto& death_mem = process.memory();
        const std::uint32_t name_ea = scratch_ea + 0x2800u;
        (void)death_mem.wr8(name_ea, static_cast<std::uint8_t>('x'));
        (void)death_mem.wr8(name_ea + 1u, 0u);
        const std::uint32_t other_name_ea = scratch_ea + 0x2810u;
        (void)death_mem.wr8(other_name_ea, static_cast<std::uint8_t>('y'));
        (void)death_mem.wr8(other_name_ea + 1u, 0u);
        const auto write_frame = [&](std::uint32_t ea, std::uint32_t name,
                                     std::uint32_t sibling,
                                     std::uint32_t child) {
            for (std::uint32_t i = 0; i < 0x50u; ++i) {
                (void)death_mem.wr8(ea + i, 0u);
            }
            (void)death_mem.wr32(ea + 0x00u, name);
            (void)death_mem.wr32(ea + 0x48u, sibling);
            (void)death_mem.wr32(ea + 0x4Cu, child);
        };
        if (case_name == std::string("frame_null_root")) {
            (void)win32::d3dx9_43::D3DXFrameFind(*death_thread, 0u, name_ea);
            return 0;
        }
        if (case_name == std::string("frame_bad_root")) {
            (void)win32::d3dx9_43::D3DXFrameFind(*death_thread, 0x30000000u,
                                                 name_ea);
            return 0;
        }
        const std::uint32_t frame_ea = scratch_ea + 0x2000u;
        const std::uint32_t empty_name_ea = scratch_ea + 0x2820u;
        (void)death_mem.wr8(empty_name_ea, 0u);
        if (case_name == std::string("frame_null_name")) {
            write_frame(frame_ea, name_ea, 0u, 0u);
            (void)win32::d3dx9_43::D3DXFrameFind(*death_thread, frame_ea, 0u);
            return 0;
        }
        if (case_name == std::string("frame_empty_name")) {
            write_frame(frame_ea, name_ea, 0u, 0u);
            (void)win32::d3dx9_43::D3DXFrameFind(*death_thread, frame_ea,
                                                 empty_name_ea);
            return 0;
        }
        if (case_name == std::string("frame_child_cycle")) {
            write_frame(frame_ea, name_ea, 0u, frame_ea);
            (void)win32::d3dx9_43::D3DXFrameFind(*death_thread, frame_ea,
                                                 other_name_ea);
            return 0;
        }
        if (case_name == std::string("frame_sibling_cycle")) {
            write_frame(frame_ea, name_ea, frame_ea, 0u);
            (void)win32::d3dx9_43::D3DXFrameFind(*death_thread, frame_ea,
                                                 other_name_ea);
            return 0;
        }
        return 2;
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


// ---------------------------------------------------------------------------
// Synthetic guest ID3DXAllocateHierarchy callbacks (Batch 2e loader tests).
// The vtable slots hold fake guest EAs; fake_guest_lookup maps those EAs to
// host functions with the generated guest prototypes and checks the ABI tag.
// ---------------------------------------------------------------------------
constexpr std::uint32_t kFakeCbCreateFrame = 0x11110000u;
constexpr std::uint32_t kFakeCbCreateContainer = 0x11110004u;
constexpr std::uint32_t kFakeCbDestroyFrame = 0x11110008u;
constexpr std::uint32_t kFakeCbDestroyContainer = 0x1111000Cu;

struct FakeLoadState {
    ThreadCtx* thread = nullptr;
    std::uint32_t frames[4] = {};
    std::uint32_t name_scratch = 0;
    std::uint32_t container = 0;
    std::uint32_t created_containers[4] = {};
    std::uint32_t created_container_meshes[4] = {};
    std::uint32_t mesh_objects[4] = {};
    std::uint32_t event_count = 0;
    std::uint32_t events[32] = {};
    std::uint32_t frame_calls = 0;
    std::uint32_t container_calls = 0;
    std::uint32_t destroy_frame_calls = 0;
    std::uint32_t destroy_container_calls = 0;
    std::uint32_t frame_cursor = 0;
    std::uint32_t mesh_object = 0;
    std::uint32_t material_count = 0;
    std::uint32_t container_fail_index = 0xFFFFFFFFu;
};

FakeLoadState g_fake_load;

void fake_event(std::uint32_t event) {
    if (g_fake_load.event_count < 32u) {
        g_fake_load.events[g_fake_load.event_count++] = event;
    }
}

void fake_copy_cstr(std::uint32_t src, std::uint32_t dst, std::uint32_t cap) {
    auto& memory = g_fake_load.thread->process->memory();
    for (std::uint32_t i = 0; i + 1u < cap; ++i) {
        const auto value = memory.rd8(src + i);
        if (!value.has_value()) break;
        (void)memory.wr8(dst + i, *value);
        if (*value == 0u) return;
    }
    (void)memory.wr8(dst + cap - 1u, 0u);
}

std::uint32_t fake_create_frame(std::uint32_t /*ecx*/, std::uint32_t name,
                                std::uint32_t out) {
    auto& state = g_fake_load;
    auto& memory = state.thread->process->memory();
    ++state.frame_calls;
    fake_event(1u);
    const std::uint32_t index = state.frame_cursor++;
    if (index >= 4u) return kFail;
    const std::uint32_t own = state.name_scratch + index * 32u;
    fake_copy_cstr(name, own, 32u);
    const std::uint32_t frame = state.frames[index];
    (void)memory.wr32(frame + 0x00u, own);
    (void)memory.wr32(out, frame);
    return kSOk;
}

std::uint32_t fake_create_container(std::uint32_t /*ecx*/,
                                    std::uint32_t /*name*/,
                                    std::uint32_t meshdata,
                                    std::uint32_t /*materials*/,
                                    std::uint32_t num_materials,
                                    std::uint32_t /*adjacency*/,
                                    std::uint32_t /*skin_info*/,
                                    std::uint32_t out) {
    auto& state = g_fake_load;
    auto& memory = state.thread->process->memory();
    const std::uint32_t call_index = state.container_calls++;
    fake_event(2u);
    state.material_count = num_materials;
    const auto mesh = memory.rd32(meshdata + 4u);
    const std::uint32_t mesh_object = mesh.value_or(0u);
    state.mesh_object = mesh_object;
    if (call_index < 4u) state.mesh_objects[call_index] = mesh_object;
    if (call_index == state.container_fail_index) return kFail;
    const std::uint32_t container = state.container;
    if (call_index < 4u) {
        state.created_containers[call_index] = container;
        state.created_container_meshes[call_index] = mesh_object;
    }
    (void)memory.wr32(out, container);
    return kSOk;
}

std::uint32_t fake_destroy_frame(std::uint32_t /*frame*/) {
    ++g_fake_load.destroy_frame_calls;
    fake_event(4u);
    return kSOk;
}

std::uint32_t fake_destroy_container(std::uint32_t container) {
    auto& state = g_fake_load;
    ++state.destroy_container_calls;
    fake_event(3u);
    for (std::uint32_t i = 0; i < 4u; ++i) {
        if (state.created_containers[i] == container &&
            state.created_container_meshes[i] != 0u) {
            const std::uint32_t mesh = state.created_container_meshes[i];
            state.created_container_meshes[i] = 0u;
            auto& com = state.thread->process->com();
            if (com.find(mesh)) (void)com.release(*state.thread, mesh);
        }
    }
    return kSOk;
}

bool fake_guest_lookup(std::uint32_t ea,
                       ::age::runtime::dynamic_dispatch::SignatureTag expected,
                       std::uintptr_t* out_addr, const char** out_module,
                       const char** out_name) {
    if (out_addr == nullptr) return false;
    using ::age::runtime::dynamic_dispatch::ArgTag;
    using ::age::runtime::dynamic_dispatch::RetTag;
    using ::age::runtime::dynamic_dispatch::SignatureTag;
    struct Entry {
        std::uint32_t ea;
        std::uintptr_t fn;
        SignatureTag signature;
        const char* name;
    };
    const SignatureTag sig_frame = ::age::runtime::dynamic_dispatch::make_signature_tag(
        RetTag::U32, {ArgTag::U32, ArgTag::U32, ArgTag::U32});
    const SignatureTag sig_container = ::age::runtime::dynamic_dispatch::make_signature_tag(
        RetTag::U32, {ArgTag::U32, ArgTag::U32, ArgTag::U32, ArgTag::U32,
                      ArgTag::U32, ArgTag::U32, ArgTag::U32, ArgTag::U32});
    const SignatureTag sig_destroy = ::age::runtime::dynamic_dispatch::make_signature_tag(
        RetTag::U32, {ArgTag::U32});
    const Entry entries[] = {
        {kFakeCbCreateFrame,
         reinterpret_cast<std::uintptr_t>(&fake_create_frame), sig_frame,
         "fake_CreateFrame"},
        {kFakeCbCreateContainer,
         reinterpret_cast<std::uintptr_t>(&fake_create_container), sig_container,
         "fake_CreateMeshContainer"},
        {kFakeCbDestroyFrame,
         reinterpret_cast<std::uintptr_t>(&fake_destroy_frame), sig_destroy,
         "fake_DestroyFrame"},
        {kFakeCbDestroyContainer,
         reinterpret_cast<std::uintptr_t>(&fake_destroy_container), sig_destroy,
         "fake_DestroyMeshContainer"},
    };
    for (const Entry& entry : entries) {
        if (entry.ea != ea) continue;
        if (out_module != nullptr) *out_module = "fake";
        if (out_name != nullptr) *out_name = entry.name;
        if (entry.signature != expected) return false;
        *out_addr = entry.fn;
        return true;
    }
    return false;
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
    const std::uint32_t scratch2 = process.memory().virtual_alloc(
        0x00620000u, 0x8000u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(scratch2 == 0x00620000u, "layout: second scratch region committed");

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
    // Batch 2a: D3DX9 exports (CreateTexture / CreateSprite /
    // LoadSurfaceFromSurface / FrameFind)
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_d3dx = heap_allocator.stats();
    const std::uint32_t d3dx_out = scratch + 0x1800u;
    const std::uint32_t d3dx_desc = scratch + 0x1810u;
    const std::uint32_t d3dx_lock = scratch + 0x1840u;

    // D3DXCreateTexture: contract errors are fail-closed HRESULTs.
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 1u, 0u, 21u, 0u, 0u) == kInvalidCall,
          "D3DXCreateTexture: NULL ppTexture -> D3DERR_INVALIDCALL");
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 1u, 0u, 21u, 0u, 0x30000000u) ==
              kInvalidCall,
          "D3DXCreateTexture: uncommitted ppTexture -> INVALIDCALL");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, 0u, 4u, 4u, 1u, 0u, 21u, 0u, d3dx_out) == kInvalidArg &&
              guest_u32(process, d3dx_out) == 0u,
          "D3DXCreateTexture: pDevice=NULL -> E_INVALIDARG, out cleared");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, obj, 4u, 4u, 1u, 0u, 21u, 0u, d3dx_out) ==
                  kInvalidCall &&
              guest_u32(process, d3dx_out) == 0u,
          "D3DXCreateTexture: IDirect3D9 is not a device -> INVALIDCALL");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 0u, 0u, 21u, 0u, d3dx_out) ==
                  kInvalidCall &&
              guest_u32(process, d3dx_out) == 0u,
          "D3DXCreateTexture: MipLevels=0 -> INVALIDCALL, out cleared");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 0xFFFFFFFFu, 0u, 21u, 0u, d3dx_out) ==
                  kInvalidCall &&
              guest_u32(process, d3dx_out) == 0u,
          "D3DXCreateTexture: MipLevels=D3DX_DEFAULT -> INVALIDCALL");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 2u, 0u, 21u, 0u, d3dx_out) ==
              kInvalidCall,
          "D3DXCreateTexture: MipLevels=2 unsupported -> INVALIDCALL");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 1u, 0u, 999u, 0u, d3dx_out) ==
              kInvalidCall,
          "D3DXCreateTexture: unsupported format -> INVALIDCALL");

    auto check_created_texture = [&](std::uint32_t tex, std::uint32_t expect_w,
                                     std::uint32_t expect_h) {
        for (std::uint32_t i = 0; i < 32u; ++i) {
            (void)memory.wr8(d3dx_desc + i, 0xAAu);
        }
        return tex != 0u && com.iface_of(tex) == "IDirect3DTexture9" &&
               call_v(process, tex, 0x44u, 0u, d3dx_desc) == kSOk &&
               guest_u32(process, d3dx_desc + 0u) == 21u &&
               guest_u32(process, d3dx_desc + 24u) == expect_w &&
               guest_u32(process, d3dx_desc + 28u) == expect_h &&
               call_v(process, tex, 0x34u) == 1u;
    };

    // Width/Height == 0 -> 1.
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 0u, 0u, 1u, 0u, 21u, 0u, d3dx_out) == kSOk,
          "D3DXCreateTexture(Width=0,Height=0): S_OK");
    const std::uint32_t d3dx_tex_zero = guest_u32(process, d3dx_out);
    check(check_created_texture(d3dx_tex_zero, 1u, 1u),
          "D3DXCreateTexture(Width=0,Height=0): normalized 1x1");
    check(release_any(d3dx_tex_zero) == 0u && !com.find(d3dx_tex_zero),
          "D3DXCreateTexture(Width=0,Height=0) released at zero");

    // One side D3DX_DEFAULT -> the other side's dimension.
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 0xFFFFFFFFu, 6u, 1u, 0u, 21u, 0u, d3dx_out) ==
              kSOk,
          "D3DXCreateTexture(Width=D3DX_DEFAULT,Height=6): S_OK");
    const std::uint32_t d3dx_tex_wdef = guest_u32(process, d3dx_out);
    check(check_created_texture(d3dx_tex_wdef, 6u, 6u),
          "D3DXCreateTexture(Width=D3DX_DEFAULT,Height=6): 6x6");
    check(release_any(d3dx_tex_wdef) == 0u && !com.find(d3dx_tex_wdef),
          "D3DXCreateTexture(Width=D3DX_DEFAULT) released at zero");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 5u, 0xFFFFFFFFu, 1u, 0u, 21u, 0u, d3dx_out) ==
              kSOk,
          "D3DXCreateTexture(Width=5,Height=D3DX_DEFAULT): S_OK");
    const std::uint32_t d3dx_tex_hdef = guest_u32(process, d3dx_out);
    check(check_created_texture(d3dx_tex_hdef, 5u, 5u),
          "D3DXCreateTexture(Width=5,Height=D3DX_DEFAULT): 5x5");
    check(release_any(d3dx_tex_hdef) == 0u && !com.find(d3dx_tex_hdef),
          "D3DXCreateTexture(Height=D3DX_DEFAULT) released at zero");

    // Both D3DX_DEFAULT -> 256x256; Format D3DX_DEFAULT -> 21.
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 0xFFFFFFFFu, 0xFFFFFFFFu, 1u, 0u,
              0xFFFFFFFFu, 0u, d3dx_out) == kSOk,
          "D3DXCreateTexture(D3DX_DEFAULT width/height/format): S_OK");
    const std::uint32_t d3dx_tex = guest_u32(process, d3dx_out);
    check(check_created_texture(d3dx_tex, 256u, 256u),
          "D3DXCreateTexture(both D3DX_DEFAULT): 256x256 D3DFMT_A8R8G8B8");

    // Explicit creation and basic pixel write through LockRect.
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 2u, 2u, 1u, 0u, 21u, 0u, d3dx_out) == kSOk,
          "D3DXCreateTexture(2x2 A8R8G8B8): S_OK");
    const std::uint32_t d3dx_tex2 = guest_u32(process, d3dx_out);
    check(d3dx_tex2 != 0u, "D3DXCreateTexture(2x2) returned an object");
    check(call_v(process, d3dx_tex2, 0x4Cu, 0u, d3dx_lock, 0u, 0u) == kSOk &&
              guest_u32(process, d3dx_lock) == 8u,
          "D3DXCreateTexture(2x2) LockRect: pitch 8");
    const std::uint32_t d3dx_tex2_bits = guest_u32(process, d3dx_lock + 4u);
    check(memory.wr32(d3dx_tex2_bits, 0xFF112233u) &&
              memory.wr32(d3dx_tex2_bits + 8u, 0xFF445566u) &&
              call_v(process, d3dx_tex2, 0x50u, 0u) == kSOk,
          "D3DXCreateTexture(2x2) LockRect/write/Unlock: S_OK");

    // D3DXCreateSprite + Begin/Draw/End/SetTransform.
    check(win32::d3dx9_43::D3DXCreateSprite(*thread, device, 0u) ==
              kInvalidCall,
          "D3DXCreateSprite: NULL ppSprite -> INVALIDCALL");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateSprite(*thread, 0u, d3dx_out) ==
                  kInvalidArg &&
              guest_u32(process, d3dx_out) == 0u,
          "D3DXCreateSprite: pDevice=NULL -> E_INVALIDARG, out cleared");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateSprite(*thread, obj, d3dx_out) ==
                  kInvalidCall &&
              guest_u32(process, d3dx_out) == 0u,
          "D3DXCreateSprite: non-device object -> INVALIDCALL");
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateSprite(*thread, device, d3dx_out) ==
              kSOk,
          "D3DXCreateSprite: S_OK");
    const std::uint32_t d3dx_sprite = guest_u32(process, d3dx_out);
    check(d3dx_sprite != 0u &&
              com.iface_of(d3dx_sprite) == "ID3DXSprite",
          "D3DXCreateSprite returns ID3DXSprite");
    const std::uint32_t d3dx_matrix_in = scratch + 0x1900u;
    const std::uint32_t d3dx_matrix_out = scratch + 0x1940u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr32(d3dx_matrix_in + i * 4u, 0x3F800000u + i);
    }
    check(call_v(process, d3dx_sprite, 0x14u, d3dx_matrix_in) == kSOk &&
              call_v(process, d3dx_sprite, 0x10u, d3dx_matrix_out) == kSOk,
          "D3DXCreateSprite SetTransform/GetTransform: S_OK");
    bool d3dx_sprite_matrix_match = true;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        if (guest_u32(process, d3dx_matrix_out + i * 4u) !=
            0x3F800000u + i) {
            d3dx_sprite_matrix_match = false;
            break;
        }
    }
    check(d3dx_sprite_matrix_match,
          "D3DXCreateSprite transform roundtrip exact bits");
    check(call_v(process, d3dx_sprite, 0x20u, 0u) == kSOk &&
              call_v(process, d3dx_sprite, 0x24u, d3dx_tex, 0u, 0u, 0u,
                     0xFFFFFFFFu) == kSOk &&
              call_v(process, d3dx_sprite, 0x2Cu) == kSOk,
          "D3DXCreateSprite Begin/Draw(created texture)/End: S_OK");
    check(call_v(process, d3dx_sprite, 0x24u, 0u, 0u, 0u, 0u, 0u) ==
              kInvalidCall,
          "D3DXCreateSprite Draw outside Begin: INVALIDCALL");

    // D3DXLoadSurfaceFromSurface: two offscreen surfaces, pixel copy.
    const std::uint32_t d3dx_surf_out = scratch + 0x1980u;
    const std::uint32_t d3dx_rect_src = scratch + 0x1A00u;
    const std::uint32_t d3dx_rect_dst = scratch + 0x1A10u;
    const std::uint32_t d3dx_surf_lock = scratch + 0x1A20u;
    check(call_v(process, device, 0x90u, 4u, 4u, 21u, 2u, d3dx_surf_out,
                 0u) == kSOk,
          "D3DX surface src CreateOffscreenPlainSurface(4x4): S_OK");
    const std::uint32_t d3dx_src = guest_u32(process, d3dx_surf_out);
    check(call_v(process, device, 0x90u, 4u, 4u, 21u, 2u, d3dx_surf_out,
                 0u) == kSOk,
          "D3DX surface dst CreateOffscreenPlainSurface(4x4): S_OK");
    const std::uint32_t d3dx_dst = guest_u32(process, d3dx_surf_out);
    check(d3dx_src != 0u && d3dx_dst != 0u && d3dx_src != d3dx_dst &&
              com.iface_of(d3dx_src) == "IDirect3DSurface9" &&
              com.iface_of(d3dx_dst) == "IDirect3DSurface9",
          "D3DXLoadSurfaceFromSurface: both operands are IDirect3DSurface9");
    check(call_v(process, d3dx_src, 0x34u, d3dx_surf_lock, 0u, 0u) == kSOk,
          "D3DX src surface LockRect: S_OK");
    const std::uint32_t d3dx_src_pitch = guest_u32(process, d3dx_surf_lock);
    const std::uint32_t d3dx_src_bits =
        guest_u32(process, d3dx_surf_lock + 4u);
    check(d3dx_src_pitch == 16u, "D3DX src surface pitch is 16");
    for (std::uint32_t y = 0; y < 4u; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            (void)memory.wr32(d3dx_src_bits + y * d3dx_src_pitch + x * 4u,
                              0xFF000000u | (y * 0x10u + x + 1u));
        }
    }
    check(call_v(process, d3dx_src, 0x38u) == kSOk,
          "D3DX src surface UnlockRect: S_OK");

    // Full-surface copy with NULL rects.
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_dst, 0u, 0u, d3dx_src, 0u, 0u, 0u, 0u) == kSOk,
          "D3DXLoadSurfaceFromSurface full NULL rects: S_OK");
    check(call_v(process, d3dx_dst, 0x34u, d3dx_surf_lock, 0u, 0u) == kSOk,
          "D3DX dst surface LockRect after full copy: S_OK");
    const std::uint32_t d3dx_dst_pitch = guest_u32(process, d3dx_surf_lock);
    const std::uint32_t d3dx_dst_bits =
        guest_u32(process, d3dx_surf_lock + 4u);
    bool d3dx_full_copy_ok = true;
    for (std::uint32_t y = 0; y < 4u; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            if (guest_u32(process,
                          d3dx_dst_bits + y * d3dx_dst_pitch + x * 4u) !=
                (0xFF000000u | (y * 0x10u + x + 1u))) {
                d3dx_full_copy_ok = false;
            }
        }
    }
    check(d3dx_full_copy_ok, "D3DXLoadSurfaceFromSurface full copy pixels match");
    check(call_v(process, d3dx_dst, 0x38u) == kSOk,
          "D3DX dst surface UnlockRect after full copy: S_OK");

    // Sub-rect copy: src (1,1)-(3,3) -> dst (2,0)-(4,2).
    (void)memory.wr32(d3dx_rect_src + 0u, 1u);
    (void)memory.wr32(d3dx_rect_src + 4u, 1u);
    (void)memory.wr32(d3dx_rect_src + 8u, 3u);
    (void)memory.wr32(d3dx_rect_src + 12u, 3u);
    (void)memory.wr32(d3dx_rect_dst + 0u, 2u);
    (void)memory.wr32(d3dx_rect_dst + 4u, 0u);
    (void)memory.wr32(d3dx_rect_dst + 8u, 4u);
    (void)memory.wr32(d3dx_rect_dst + 12u, 2u);
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_dst, 0u, d3dx_rect_dst, d3dx_src, 0u,
              d3dx_rect_src, 0u, 0u) == kSOk,
          "D3DXLoadSurfaceFromSurface sub-rect copy: S_OK");
    check(call_v(process, d3dx_dst, 0x34u, d3dx_surf_lock, 0u, 0u) == kSOk,
          "D3DX dst surface LockRect after sub-rect copy: S_OK");
    bool d3dx_subrect_copy_ok =
        guest_u32(process, d3dx_dst_bits + 0 * d3dx_dst_pitch + 0 * 4u) ==
            0xFF000001u &&
        guest_u32(process, d3dx_dst_bits + 0 * d3dx_dst_pitch + 2 * 4u) ==
            0xFF000012u &&
        guest_u32(process, d3dx_dst_bits + 0 * d3dx_dst_pitch + 3 * 4u) ==
            0xFF000013u &&
        guest_u32(process, d3dx_dst_bits + 1 * d3dx_dst_pitch + 2 * 4u) ==
            0xFF000022u &&
        guest_u32(process, d3dx_dst_bits + 1 * d3dx_dst_pitch + 3 * 4u) ==
            0xFF000023u &&
        guest_u32(process, d3dx_dst_bits + 1 * d3dx_dst_pitch + 1 * 4u) ==
            0xFF000012u;
    check(d3dx_subrect_copy_ok,
          "D3DXLoadSurfaceFromSurface sub-rect copy pixels/untouched neighbour");
    check(call_v(process, d3dx_dst, 0x38u) == kSOk,
          "D3DX dst surface UnlockRect after sub-rect copy: S_OK");

    // Scaling: src (0,0)-(2,2) -> dst (0,0)-(4,4), nearest neighbour.
    (void)memory.wr32(d3dx_rect_src + 0u, 0u);
    (void)memory.wr32(d3dx_rect_src + 4u, 0u);
    (void)memory.wr32(d3dx_rect_src + 8u, 2u);
    (void)memory.wr32(d3dx_rect_src + 12u, 2u);
    (void)memory.wr32(d3dx_rect_dst + 0u, 0u);
    (void)memory.wr32(d3dx_rect_dst + 4u, 0u);
    (void)memory.wr32(d3dx_rect_dst + 8u, 4u);
    (void)memory.wr32(d3dx_rect_dst + 12u, 4u);
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_dst, 0u, d3dx_rect_dst, d3dx_src, 0u,
              d3dx_rect_src, 0u, 0u) == kSOk,
          "D3DXLoadSurfaceFromSurface nearest-neighbour scale: S_OK");
    check(call_v(process, d3dx_dst, 0x34u, d3dx_surf_lock, 0u, 0u) == kSOk,
          "D3DX dst surface LockRect after scale: S_OK");
    bool d3dx_scale_ok = true;
    for (std::uint32_t y = 0; y < 4u; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            const std::uint32_t expected =
                0xFF000000u | ((y / 2u) * 0x10u + (x / 2u) + 1u);
            if (guest_u32(process,
                          d3dx_dst_bits + y * d3dx_dst_pitch + x * 4u) !=
                expected) {
                d3dx_scale_ok = false;
            }
        }
    }
    check(d3dx_scale_ok, "D3DXLoadSurfaceFromSurface nearest-neighbour pixels");
    check(call_v(process, d3dx_dst, 0x38u) == kSOk,
          "D3DX dst surface UnlockRect after scale: S_OK");

    // Contract failures: bad objects/rects/formats return INVALIDCALL.
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, 0u, 0u, 0u, d3dx_src, 0u, 0u, 0u, 0u) == kInvalidCall,
          "D3DXLoadSurfaceFromSurface: NULL dest surface -> INVALIDCALL");
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, device, 0u, 0u, d3dx_src, 0u, 0u, 0u, 0u) ==
              kInvalidCall,
          "D3DXLoadSurfaceFromSurface: non-surface dest -> INVALIDCALL");
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_src, 0u, 0u, d3dx_src, 0u, 0u, 0u, 0u) ==
              kInvalidCall,
          "D3DXLoadSurfaceFromSurface: same surface self copy -> INVALIDCALL");
    (void)memory.wr32(d3dx_rect_src + 0u, 0u);
    (void)memory.wr32(d3dx_rect_src + 4u, 0u);
    (void)memory.wr32(d3dx_rect_src + 8u, 5u);
    (void)memory.wr32(d3dx_rect_src + 12u, 1u);
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_dst, 0u, 0u, d3dx_src, 0u, d3dx_rect_src, 0u,
              0u) == kInvalidCall,
          "D3DXLoadSurfaceFromSurface: out-of-bounds src rect -> INVALIDCALL");
    (void)memory.wr32(d3dx_rect_src + 0u, 2u);
    (void)memory.wr32(d3dx_rect_src + 4u, 2u);
    (void)memory.wr32(d3dx_rect_src + 8u, 2u);
    (void)memory.wr32(d3dx_rect_src + 12u, 2u);
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_dst, 0u, 0u, d3dx_src, 0u, d3dx_rect_src, 0u,
              0u) == kInvalidCall,
          "D3DXLoadSurfaceFromSurface: empty src rect -> INVALIDCALL");
    check(win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
              *thread, d3dx_dst, 0u, 0u, d3dx_src, 0u, 0x30000000u, 0u, 0u) ==
              kInvalidCall,
          "D3DXLoadSurfaceFromSurface: uncommitted rect -> INVALIDCALL");

    // Incompatible 16bpp destination format.
    check(call_v(process, device, 0x90u, 4u, 4u, 23u, 2u, d3dx_surf_out,
                 0u) == kSOk,
          "D3DX surface CreateOffscreenPlainSurface(R5G6B5): S_OK");
    const std::uint32_t d3dx_rgb16 = guest_u32(process, d3dx_surf_out);
    check(d3dx_rgb16 != 0u &&
              win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
                  *thread, d3dx_rgb16, 0u, 0u, d3dx_src, 0u, 0u, 0u, 0u) ==
                  kInvalidCall,
          "D3DXLoadSurfaceFromSurface: 32bpp -> 16bpp format mismatch rejected");
    check(release_any(d3dx_rgb16) == 0u,
          "D3DX 16bpp offscreen surface released at zero");

    // Directional 32bpp format compatibility: X8R8G8B8 (22) -> A8R8G8B8
    // (21) is rejected (no undefined top byte into alpha), while the
    // alpha-dropping A8R8G8B8 -> X8R8G8B8 direction is accepted.
    (void)memory.wr32(d3dx_surf_out, 0xDEADBEEFu);
    check(call_v(process, device, 0x90u, 4u, 4u, 22u, 2u, d3dx_surf_out,
                 0u) == kSOk,
          "D3DX surface CreateOffscreenPlainSurface(X8R8G8B8): S_OK");
    const std::uint32_t d3dx_x8_src = guest_u32(process, d3dx_surf_out);
    check(d3dx_x8_src != 0u &&
              win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
                  *thread, d3dx_dst, 0u, 0u, d3dx_x8_src, 0u, 0u, 0u, 0u) ==
                  kInvalidCall,
          "D3DXLoadSurfaceFromSurface: X8R8G8B8(22) -> A8R8G8B8(21) rejected");
    (void)memory.wr32(d3dx_surf_out, 0xDEADBEEFu);
    check(call_v(process, device, 0x90u, 4u, 4u, 22u, 2u, d3dx_surf_out,
                 0u) == kSOk,
          "D3DX surface CreateOffscreenPlainSurface(X8R8G8B8 dst): S_OK");
    const std::uint32_t d3dx_x8_dst = guest_u32(process, d3dx_surf_out);
    check(d3dx_x8_dst != 0u &&
              win32::d3dx9_43::D3DXLoadSurfaceFromSurface(
                  *thread, d3dx_x8_dst, 0u, 0u, d3dx_src, 0u, 0u, 0u, 0u) ==
                  kSOk,
          "D3DXLoadSurfaceFromSurface: A8R8G8B8(21) -> X8R8G8B8(22) accepted");
    check(call_v(process, d3dx_x8_dst, 0x34u, d3dx_surf_lock, 0u, 0u) ==
              kSOk,
          "D3DX X8R8G8B8 dst LockRect after 21->22 copy: S_OK");
    const std::uint32_t d3dx_x8_pitch =
        guest_u32(process, d3dx_surf_lock);
    const std::uint32_t d3dx_x8_bits =
        guest_u32(process, d3dx_surf_lock + 4u);
    bool d3dx_21_to_22_ok = true;
    for (std::uint32_t y = 0; y < 4u; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            if (guest_u32(process,
                          d3dx_x8_bits + y * d3dx_x8_pitch + x * 4u) !=
                (0xFF000000u | (y * 0x10u + x + 1u))) {
                d3dx_21_to_22_ok = false;
            }
        }
    }
    check(d3dx_21_to_22_ok,
          "D3DXLoadSurfaceFromSurface: 21->22 copy preserves pixel bytes");
    check(call_v(process, d3dx_x8_dst, 0x38u) == kSOk,
          "D3DX X8R8G8B8 dst UnlockRect after 21->22 copy: S_OK");
    check(release_any(d3dx_x8_src) == 0u && !com.find(d3dx_x8_src),
          "D3DX X8R8G8B8 src surface released at zero");
    check(release_any(d3dx_x8_dst) == 0u && !com.find(d3dx_x8_dst),
          "D3DX X8R8G8B8 dst surface released at zero");

    // Batch 1b review fix: GetDevice with a non-matching `this` object must
    // fail closed instead of treating a zeroed state as a NULL device.
    auto* texture_get_device = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t, std::uint32_t)>(
        vtable_token(process, d3dx_tex, 0x0Cu));
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(texture_get_device(d3dx_dst, d3dx_out) == kInvalidCall,
          "IDirect3DTexture9::GetDevice(non-texture this): INVALIDCALL");
    auto* surface_get_device = dynamic_dispatch::resolve_fn<
        std::uint32_t(std::uint32_t, std::uint32_t)>(
        vtable_token(process, d3dx_src, 0x0Cu));
    (void)memory.wr32(d3dx_out, 0xDEADBEEFu);
    check(surface_get_device(d3dx_tex, d3dx_out) == kInvalidCall,
          "IDirect3DSurface9::GetDevice(non-surface this): INVALIDCALL");

    // Batch 1b review fix: D3DLOCKED_RECT precheck validates all 8 bytes and
    // rejects a range that runs past the committed page without partial write.
    (void)memory.wr32(scratch + 0x3FFCu, 0xCAFEBABEu);
    check(call_v(process, d3dx_src, 0x34u, scratch + 0x3FFCu, 0u, 0u) ==
                  kInvalidCall &&
              guest_u32(process, scratch + 0x3FFCu) == 0xCAFEBABEu,
          "D3DLOCKED_RECT 8-byte precheck: rejects page-straddling pointer");
    check(call_v(process, d3dx_src, 0x34u, d3dx_surf_lock, 0u, 0u) == kSOk,
          "D3DX src surface LockRect still works after failed lock: S_OK");
    check(call_v(process, d3dx_src, 0x38u) == kSOk,
          "D3DX src surface UnlockRect after re-lock: S_OK");

    // D3DXFrameFind: synthesized guest D3DXFRAME tree.
    const std::uint32_t d3dx_frame_base = scratch + 0x2000u;
    const std::uint32_t d3dx_name_base = scratch + 0x2800u;
    auto write_name = [&](std::uint32_t ea, const char* text) {
        const std::size_t len = std::strlen(text);
        for (std::size_t i = 0; i <= len; ++i) {
            (void)memory.wr8(ea + static_cast<std::uint32_t>(i),
                             static_cast<std::uint8_t>(text[i]));
        }
    };
    auto write_frame = [&](std::uint32_t ea, std::uint32_t name_ea,
                           std::uint32_t sibling, std::uint32_t child) {
        for (std::uint32_t i = 0; i < 0x50u; ++i) {
            (void)memory.wr8(ea + i, 0u);
        }
        (void)memory.wr32(ea + 0x00u, name_ea);
        (void)memory.wr32(ea + 0x48u, sibling);
        (void)memory.wr32(ea + 0x4Cu, child);
    };
    const std::uint32_t n_root = d3dx_name_base + 0x00u;
    const std::uint32_t n_a = d3dx_name_base + 0x10u;
    const std::uint32_t n_b = d3dx_name_base + 0x20u;
    const std::uint32_t n_grand = d3dx_name_base + 0x30u;
    const std::uint32_t n_root_sib = d3dx_name_base + 0x40u;
    const std::uint32_t n_dup = d3dx_name_base + 0x50u;
    const std::uint32_t n_dup2 = d3dx_name_base + 0x60u;
    const std::uint32_t n_absent = d3dx_name_base + 0x70u;
    const std::uint32_t n_prefix = d3dx_name_base + 0x80u;
    const std::uint32_t n_case = d3dx_name_base + 0x90u;
    write_name(n_root, "root");
    write_name(n_a, "alpha");
    write_name(n_b, "beta");
    write_name(n_grand, "grand");
    write_name(n_root_sib, "root_sibling");
    write_name(n_dup, "dup");
    write_name(n_dup2, "dup2");
    write_name(n_absent, "nope");
    write_name(n_prefix, "gran");
    write_name(n_case, "Grand");
    const std::uint32_t f_root = d3dx_frame_base + 0x000u;
    const std::uint32_t f_a = d3dx_frame_base + 0x080u;
    const std::uint32_t f_b = d3dx_frame_base + 0x100u;
    const std::uint32_t f_grand = d3dx_frame_base + 0x180u;
    const std::uint32_t f_root_sib = d3dx_frame_base + 0x200u;
    const std::uint32_t f_dup1 = d3dx_frame_base + 0x280u;
    const std::uint32_t f_dup2 = d3dx_frame_base + 0x300u;
    const std::uint32_t f_dup3 = d3dx_frame_base + 0x380u;
    write_frame(f_root, n_root, f_root_sib, f_a);
    write_frame(f_a, n_a, f_b, 0u);
    write_frame(f_b, n_b, 0u, f_grand);
    write_frame(f_grand, n_grand, 0u, 0u);
    write_frame(f_root_sib, n_root_sib, 0u, f_dup1);
    write_frame(f_dup1, n_dup, f_dup2, 0u);
    write_frame(f_dup2, n_dup, f_dup3, 0u);
    write_frame(f_dup3, n_dup2, 0u, 0u);
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_root) == f_root,
          "D3DXFrameFind: root hit");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_a) == f_a,
          "D3DXFrameFind: first child hit");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_b) == f_b,
          "D3DXFrameFind: child sibling hit");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_grand) == f_grand,
          "D3DXFrameFind: grandchild (child -> sibling -> child) hit");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_root_sib) ==
              f_root_sib,
          "D3DXFrameFind: root sibling hit");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_dup) == f_dup1,
          "D3DXFrameFind: duplicate names return the first preorder node");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_dup2) == f_dup3,
          "D3DXFrameFind: later sibling subtree node hit");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_b, n_grand) == f_grand,
          "D3DXFrameFind: lookup from a non-root subtree works");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_absent) == 0u,
          "D3DXFrameFind: absent name returns 0");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_prefix) == 0u,
          "D3DXFrameFind: exact strcmp rejects a prefix name");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, f_root, n_case) == 0u,
          "D3DXFrameFind: exact strcmp is case-sensitive");

    check(release_any(d3dx_sprite) == 0u && !com.find(d3dx_sprite),
          "D3DXCreateSprite object released at zero");
    check(release_any(d3dx_tex) == 0u && !com.find(d3dx_tex),
          "D3DXCreateTexture default object released at zero");
    check(release_any(d3dx_tex2) == 0u && !com.find(d3dx_tex2),
          "D3DXCreateTexture 2x2 object released at zero");
    check(release_any(d3dx_src) == 0u && !com.find(d3dx_src),
          "D3DX surface src released at zero");
    check(release_any(d3dx_dst) == 0u && !com.find(d3dx_dst),
          "D3DX surface dst released at zero");
    check(same_heap_usage(heap_allocator.stats(), before_d3dx),
          "Batch 2a release frees texture/sprite/surface state and pixel blocks");

    // ------------------------------------------------------------------
    // Batch 2b: D3DXCreateTextureFromFileInMemory (BMP / DDS / PNG)
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_d3dx_file = heap_allocator.stats();
    const std::uint32_t file_scratch = scratch2;
    const std::uint32_t file_out = file_scratch + 0x000u;
    const std::uint32_t file_desc = file_scratch + 0x010u;
    const std::uint32_t file_errors = file_scratch + 0x040u;
    const std::uint32_t file_lock = file_scratch + 0x050u;
    const std::uint32_t file_matrix = file_scratch + 0x100u;
    const std::uint32_t file_vector = file_scratch + 0x150u;
    const std::uint32_t file_value_out = file_scratch + 0x180u;
    const std::uint32_t file_passes = file_scratch + 0x1A0u;
    const std::uint32_t file_effect_out = file_scratch + 0x1C0u;
    const std::uint32_t file_tex_out = file_scratch + 0x1D0u;
    const std::uint32_t file_image = file_scratch + 0x0400u;
    const std::uint32_t file_str = file_scratch + 0x2000u;

    auto put_cstr = [&](std::uint32_t ea, const char* text) {
        const std::size_t len = std::strlen(text);
        for (std::size_t i = 0; i <= len; ++i) {
            (void)memory.wr8(ea + static_cast<std::uint32_t>(i),
                             static_cast<std::uint8_t>(text[i]));
        }
    };
    auto put_guest_bytes = [&](std::uint32_t ea,
                               const std::vector<std::uint8_t>& bytes) {
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            (void)memory.wr8(ea + static_cast<std::uint32_t>(i), bytes[i]);
        }
    };
    auto put16v = [](std::vector<std::uint8_t>& v, std::size_t off,
                     std::uint32_t value) {
        v[off] = static_cast<std::uint8_t>(value & 0xFFu);
        v[off + 1u] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    };
    auto put32v = [](std::vector<std::uint8_t>& v, std::size_t off,
                     std::uint32_t value) {
        v[off] = static_cast<std::uint8_t>(value & 0xFFu);
        v[off + 1u] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
        v[off + 2u] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
        v[off + 3u] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    };

    auto make_bmp = [&](std::int32_t width, std::int32_t height,
                        std::uint16_t bpp,
                        const std::vector<std::uint8_t>& pixel_bytes) {
        const std::size_t stride =
            ((static_cast<std::size_t>(width) * bpp + 31u) / 32u) * 4u;
        const std::size_t abs_height = static_cast<std::size_t>(
            height < 0 ? -static_cast<std::int64_t>(height) : height);
        std::vector<std::uint8_t> out(54u + stride * abs_height, 0u);
        out[0] = 'B';
        out[1] = 'M';
        put32v(out, 2u, static_cast<std::uint32_t>(out.size()));
        put32v(out, 10u, 54u);
        put32v(out, 14u, 40u);
        put32v(out, 18u, static_cast<std::uint32_t>(width));
        put32v(out, 22u, static_cast<std::uint32_t>(height));
        put16v(out, 26u, 1u);
        put16v(out, 28u, bpp);
        put32v(out, 30u, 0u);
        put32v(out, 34u, static_cast<std::uint32_t>(stride * abs_height));
        std::memcpy(out.data() + 54u, pixel_bytes.data(), pixel_bytes.size());
        return out;
    };

    const std::vector<std::uint8_t> bmp_pixels = {
        0x03u, 0x02u, 0x01u, 0xFFu, 0x06u, 0x05u, 0x04u, 0xFFu,  // bottom row
        0x13u, 0x12u, 0x11u, 0xFFu, 0x16u, 0x15u, 0x14u, 0xFFu};  // top row
    const std::vector<std::uint8_t> bmp_bottom_up =
        make_bmp(2, 2, 32u, bmp_pixels);
    const std::vector<std::uint8_t> bmp_top_down = make_bmp(
        2, -2, 32u, bmp_pixels);  // negative height: rows are top-down
    // For top-down the first file row is the image top; swap the two rows.
    std::vector<std::uint8_t> bmp_top_down_rows = bmp_top_down;
    std::memcpy(bmp_top_down_rows.data() + 54u, bmp_pixels.data() + 8u, 8u);
    std::memcpy(bmp_top_down_rows.data() + 62u, bmp_pixels.data(), 8u);

    // Contract failures: NULL/unreadable output and bad device/data.
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image, 54u, 0u) == kInvalidCall,
          "FromFileInMemory: NULL ppTexture -> INVALIDCALL");
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, 0u, file_image, 54u, file_out) == kInvalidArg &&
              guest_u32(process, file_out) == 0u,
          "FromFileInMemory: pDevice=NULL -> E_INVALIDARG, out cleared");
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, 0u, 0u, file_out) == kD3dxErrInvalidData &&
              guest_u32(process, file_out) == 0u,
          "FromFileInMemory: NULL/zero source -> INVALIDDATA, out cleared");
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, obj, file_image, 54u, file_out) == kInvalidCall &&
              guest_u32(process, file_out) == 0u,
          "FromFileInMemory: non-device object -> INVALIDCALL, out cleared");
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, 0x30000000u, 54u, file_out) ==
                  kD3dxErrInvalidData &&
              guest_u32(process, file_out) == 0u,
          "FromFileInMemory: uncommitted source -> INVALIDDATA, out cleared");
    const std::vector<std::uint8_t> junk = {'N', 'O', 'P', 'E'};
    put_guest_bytes(file_image, junk);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image, 4u, file_out) ==
                  kD3dxErrInvalidData &&
              guest_u32(process, file_out) == 0u,
          "FromFileInMemory: unknown container -> INVALIDDATA, out cleared");
    put_guest_bytes(file_image, std::vector<std::uint8_t>(
                                    bmp_bottom_up.begin(),
                                    bmp_bottom_up.begin() + 20));
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image, 20u, file_out) ==
                  kD3dxErrInvalidData &&
              guest_u32(process, file_out) == 0u,
          "FromFileInMemory: truncated BMP header -> INVALIDDATA");

    // 2x2 32-bit BI_RGB BMP, bottom-up positive height.
    put_guest_bytes(file_image, bmp_bottom_up);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(bmp_bottom_up.size()), file_out) ==
              kSOk,
          "FromFileInMemory(2x2 32-bit BMP bottom-up): S_OK");
    const std::uint32_t file_bmp_tex = guest_u32(process, file_out);
    check(file_bmp_tex != 0u &&
              com.iface_of(file_bmp_tex) == "IDirect3DTexture9" &&
              call_v(process, file_bmp_tex, 0x44u, 0u, file_desc) == kSOk &&
              guest_u32(process, file_desc + 0u) == 21u &&
              guest_u32(process, file_desc + 24u) == 2u &&
              guest_u32(process, file_desc + 28u) == 2u &&
              call_v(process, file_bmp_tex, 0x34u) == 1u,
          "FromFileInMemory(BMP): 2x2 A8R8G8B8 level count 1");
    check(call_v(process, file_bmp_tex, 0x4Cu, 0u, file_lock, 0u, 0u) == kSOk &&
              guest_u32(process, file_lock) == 8u,
          "FromFileInMemory(BMP): LockRect pitch 8");
    const std::uint32_t file_bmp_bits = guest_u32(process, file_lock + 4u);
    check(guest_u32(process, file_bmp_bits + 0u) == 0xFF111213u &&
              guest_u32(process, file_bmp_bits + 4u) == 0xFF141516u &&
              guest_u32(process, file_bmp_bits + 8u) == 0xFF010203u &&
              guest_u32(process, file_bmp_bits + 12u) == 0xFF040506u &&
              call_v(process, file_bmp_tex, 0x50u, 0u) == kSOk,
          "FromFileInMemory(BMP bottom-up): BGRA rows top-down bytes match");
    check(release_any(file_bmp_tex) == 0u && !com.find(file_bmp_tex),
          "FromFileInMemory(BMP bottom-up) texture released at zero");

    // Same 2x2 BMP with negative height (top-down rows).
    put_guest_bytes(file_image, bmp_top_down_rows);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(bmp_top_down_rows.size()),
              file_out) == kSOk,
          "FromFileInMemory(2x2 BMP top-down negative height): S_OK");
    const std::uint32_t file_bmp_top_tex = guest_u32(process, file_out);
    check(file_bmp_top_tex != 0u &&
              call_v(process, file_bmp_top_tex, 0x4Cu, 0u, file_lock, 0u,
                     0u) == kSOk &&
              guest_u32(process, file_lock) == 8u,
          "FromFileInMemory(BMP top-down): LockRect pitch 8");
    const std::uint32_t file_bmp_top_bits =
        guest_u32(process, file_lock + 4u);
    check(guest_u32(process, file_bmp_top_bits + 0u) == 0xFF111213u &&
              guest_u32(process, file_bmp_top_bits + 4u) == 0xFF141516u &&
              guest_u32(process, file_bmp_top_bits + 8u) == 0xFF010203u &&
              guest_u32(process, file_bmp_top_bits + 12u) == 0xFF040506u &&
              call_v(process, file_bmp_top_tex, 0x50u, 0u) == kSOk,
          "FromFileInMemory(BMP negative height): top-down bytes preserved");
    check(release_any(file_bmp_top_tex) == 0u &&
              !com.find(file_bmp_top_tex),
          "FromFileInMemory(BMP top-down) texture released at zero");

    // DDS helpers: 128-byte header + supplied payload.
    auto make_dds = [&](std::uint32_t width, std::uint32_t height,
                        std::uint32_t pf_flags, std::uint32_t fourcc,
                        std::uint32_t bit_count, std::uint32_t rmask,
                        std::uint32_t gmask, std::uint32_t bmask,
                        std::uint32_t amask, std::uint32_t pitch,
                        const std::vector<std::uint8_t>& payload) {
        std::vector<std::uint8_t> out(128u + payload.size(), 0u);
        out[0] = 'D';
        out[1] = 'D';
        out[2] = 'S';
        out[3] = ' ';
        put32v(out, 4u, 124u);
        put32v(out, 8u, 0x100Fu);  // CAPS|HEIGHT|WIDTH|PITCH|PIXELFORMAT
        put32v(out, 12u, height);
        put32v(out, 16u, width);
        put32v(out, 20u, pitch);
        put32v(out, 76u, 32u);  // pixel format struct size
        put32v(out, 80u, pf_flags);
        put32v(out, 84u, fourcc);
        put32v(out, 88u, bit_count);
        put32v(out, 92u, rmask);
        put32v(out, 96u, gmask);
        put32v(out, 100u, bmask);
        put32v(out, 104u, amask);
        put32v(out, 108u, 0x1000u);  // DDSCAPS_TEXTURE
        std::memcpy(out.data() + 128u, payload.data(), payload.size());
        return out;
    };

    // 4x4 uncompressed A8R8G8B8 DDS.
    std::vector<std::uint8_t> dds_pixels(64u, 0u);
    for (std::uint32_t y = 0; y < 4u; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            std::uint8_t* p = dds_pixels.data() + (y * 4u + x) * 4u;
            p[0] = static_cast<std::uint8_t>(0x10u + x);
            p[1] = static_cast<std::uint8_t>(0x20u + y);
            p[2] = static_cast<std::uint8_t>(0x30u + x * 4u + y);
            p[3] = 0xFFu;
        }
    }
    const std::vector<std::uint8_t> dds_a8r8g8b8 =
        make_dds(4, 4, 0x41u, 0u, 32u, 0x00FF0000u, 0x0000FF00u,
                 0x000000FFu, 0xFF000000u, 16u, dds_pixels);
    put_guest_bytes(file_image, dds_a8r8g8b8);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(dds_a8r8g8b8.size()), file_out) ==
              kSOk,
          "FromFileInMemory(4x4 DDS A8R8G8B8): S_OK");
    const std::uint32_t file_dds_tex = guest_u32(process, file_out);
    check(file_dds_tex != 0u &&
              call_v(process, file_dds_tex, 0x44u, 0u, file_desc) == kSOk &&
              guest_u32(process, file_desc + 0u) == 21u &&
              guest_u32(process, file_desc + 24u) == 4u &&
              guest_u32(process, file_desc + 28u) == 4u &&
              call_v(process, file_dds_tex, 0x4Cu, 0u, file_lock, 0u, 0u) ==
                  kSOk,
          "FromFileInMemory(4x4 DDS): 4x4 A8R8G8B8 LockRect S_OK");
    const std::uint32_t file_dds_pitch = guest_u32(process, file_lock);
    const std::uint32_t file_dds_bits =
        guest_u32(process, file_lock + 4u);
    bool file_dds_ok = file_dds_pitch == 16u;
    for (std::uint32_t y = 0; y < 4u && file_dds_ok; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            const std::uint32_t want =
                0xFF000000u |
                (static_cast<std::uint32_t>(0x30u + x * 4u + y) << 16) |
                (static_cast<std::uint32_t>(0x20u + y) << 8) |
                (static_cast<std::uint32_t>(0x10u + x));
            if (guest_u32(process,
                          file_dds_bits + y * file_dds_pitch + x * 4u) !=
                want) {
                file_dds_ok = false;
                break;
            }
        }
    }
    check(file_dds_ok, "FromFileInMemory(4x4 DDS): all 16 BGRA pixels match");
    check(call_v(process, file_dds_tex, 0x50u, 0u) == kSOk &&
              release_any(file_dds_tex) == 0u && !com.find(file_dds_tex),
          "FromFileInMemory(4x4 DDS) unlocked/released at zero");

    // 4x4 DXT1 block: red/blue endpoints with all four indices.
    const std::vector<std::uint8_t> dxt_indices = {0xE4u, 0xE4u, 0xE4u,
                                                   0xE4u};
    std::vector<std::uint8_t> dxt1_payload = {0x00u, 0xF8u, 0x1Fu, 0x00u};
    dxt1_payload.insert(dxt1_payload.end(), dxt_indices.begin(),
                        dxt_indices.end());
    const std::vector<std::uint8_t> dds_dxt1 =
        make_dds(4, 4, 0x4u, 0x31545844u, 0u, 0u, 0u, 0u, 0u, 8u,
                 dxt1_payload);
    put_guest_bytes(file_image, dds_dxt1);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(dds_dxt1.size()), file_out) ==
              kSOk,
          "FromFileInMemory(4x4 DDS DXT1): S_OK");
    const std::uint32_t file_dxt1_tex = guest_u32(process, file_out);
    check(file_dxt1_tex != 0u &&
              call_v(process, file_dxt1_tex, 0x4Cu, 0u, file_lock, 0u, 0u) ==
                  kSOk,
          "FromFileInMemory(DXT1): LockRect S_OK");
    const std::uint32_t file_dxt1_bits =
        guest_u32(process, file_lock + 4u);
    bool file_dxt1_ok = guest_u32(process, file_lock) == 16u;
    const std::uint32_t dxt1_row[4] = {0xFFFF0000u, 0xFF0000FFu, 0xFFAA0055u,
                                       0xFF5500AAu};
    for (std::uint32_t y = 0; y < 4u && file_dxt1_ok; ++y) {
        for (std::uint32_t x = 0; x < 4u; ++x) {
            if (guest_u32(process,
                          file_dxt1_bits + y * 16u + x * 4u) !=
                dxt1_row[x]) {
                file_dxt1_ok = false;
                break;
            }
        }
    }
    check(file_dxt1_ok, "FromFileInMemory(DXT1): expanded 565 palette pixels match");
    check(call_v(process, file_dxt1_tex, 0x50u, 0u) == kSOk &&
              release_any(file_dxt1_tex) == 0u && !com.find(file_dxt1_tex),
          "FromFileInMemory(DXT1) texture unlocked/released at zero");

    // DXT1 three-colour mode (c0 <= c1): index 3 is transparent black.
    std::vector<std::uint8_t> dxt1_3_payload = {0x1Fu, 0x00u, 0x00u, 0xF8u};
    dxt1_3_payload.insert(dxt1_3_payload.end(), dxt_indices.begin(),
                          dxt_indices.end());
    const std::vector<std::uint8_t> dds_dxt1_3 =
        make_dds(4, 4, 0x4u, 0x31545844u, 0u, 0u, 0u, 0u, 0u, 8u,
                 dxt1_3_payload);
    put_guest_bytes(file_image, dds_dxt1_3);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(dds_dxt1_3.size()), file_out) ==
              kSOk,
          "FromFileInMemory(4x4 DDS DXT1 3-colour): S_OK");
    const std::uint32_t file_dxt1_3_tex = guest_u32(process, file_out);
    check(file_dxt1_3_tex != 0u &&
              call_v(process, file_dxt1_3_tex, 0x4Cu, 0u, file_lock, 0u, 0u) ==
                  kSOk,
          "FromFileInMemory(DXT1 3-colour): LockRect S_OK");
    const std::uint32_t file_dxt1_3_bits =
        guest_u32(process, file_lock + 4u);
    const std::uint32_t dxt1_3_row[4] = {0xFF0000FFu, 0xFFFF0000u,
                                         0xFF7F007Fu, 0x00000000u};
    bool file_dxt1_3_ok = guest_u32(process, file_lock) == 16u;
    for (std::uint32_t x = 0; x < 4u && file_dxt1_3_ok; ++x) {
        if (guest_u32(process, file_dxt1_3_bits + x * 4u) !=
            dxt1_3_row[x]) {
            file_dxt1_3_ok = false;
        }
    }
    check(file_dxt1_3_ok &&
              call_v(process, file_dxt1_3_tex, 0x50u, 0u) == kSOk &&
              release_any(file_dxt1_3_tex) == 0u &&
              !com.find(file_dxt1_3_tex),
          "FromFileInMemory(DXT1 3-colour): transparent index and release");

    // 4x4 DXT3 and DXT5: opaque alpha (0xFF / 0xFF) + same colour block.
    std::vector<std::uint8_t> dxt3_payload(16u, 0xFFu);
    std::memcpy(dxt3_payload.data() + 8u, dxt1_payload.data(), 8u);
    const std::vector<std::uint8_t> dds_dxt3 =
        make_dds(4, 4, 0x4u, 0x33545844u, 0u, 0u, 0u, 0u, 0u, 16u,
                 dxt3_payload);
    put_guest_bytes(file_image, dds_dxt3);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(dds_dxt3.size()), file_out) ==
              kSOk,
          "FromFileInMemory(4x4 DDS DXT3): S_OK");
    const std::uint32_t file_dxt3_tex = guest_u32(process, file_out);
    check(file_dxt3_tex != 0u &&
              call_v(process, file_dxt3_tex, 0x4Cu, 0u, file_lock, 0u, 0u) ==
                  kSOk &&
              guest_u32(process, guest_u32(process, file_lock + 4u)) ==
                  dxt1_row[0] &&
              call_v(process, file_dxt3_tex, 0x50u, 0u) == kSOk &&
              release_any(file_dxt3_tex) == 0u && !com.find(file_dxt3_tex),
          "FromFileInMemory(DXT3): opaque alpha colour pixel matches");
    std::vector<std::uint8_t> dxt5_payload(16u, 0u);
    dxt5_payload[0] = 0xFFu;
    dxt5_payload[1] = 0x00u;
    std::memcpy(dxt5_payload.data() + 8u, dxt1_payload.data(), 8u);
    const std::vector<std::uint8_t> dds_dxt5 =
        make_dds(4, 4, 0x4u, 0x35545844u, 0u, 0u, 0u, 0u, 0u, 16u,
                 dxt5_payload);
    put_guest_bytes(file_image, dds_dxt5);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(dds_dxt5.size()), file_out) ==
              kSOk,
          "FromFileInMemory(4x4 DDS DXT5): S_OK");
    const std::uint32_t file_dxt5_tex = guest_u32(process, file_out);
    check(file_dxt5_tex != 0u &&
              call_v(process, file_dxt5_tex, 0x4Cu, 0u, file_lock, 0u, 0u) ==
                  kSOk &&
              guest_u32(process, guest_u32(process, file_lock + 4u)) ==
                  dxt1_row[0] &&
              call_v(process, file_dxt5_tex, 0x50u, 0u) == kSOk &&
              release_any(file_dxt5_tex) == 0u && !com.find(file_dxt5_tex),
          "FromFileInMemory(DXT5): a0=FF alpha/colour pixel matches");

    const std::uint8_t png_test_bytes[] = {
        0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x00u, 0x00u,
        0x00u, 0x0Du, 0x49u, 0x48u, 0x44u, 0x52u, 0x00u, 0x00u, 0x00u, 0x02u,
        0x00u, 0x00u, 0x00u, 0x02u, 0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0x72u,
        0xB6u, 0x0Du, 0x24u, 0x00u, 0x00u, 0x00u, 0x1Au, 0x49u, 0x44u, 0x41u,
        0x54u, 0x78u, 0x9Cu, 0x63u, 0xE0u, 0x12u, 0x91u, 0xFBu, 0xAFu, 0x61u,
        0x64u, 0xD3u, 0xC0u, 0xE0u, 0x16u, 0x10u, 0x75u, 0x22u, 0x25u, 0xAFu,
        0x82u, 0x01u, 0x00u, 0x2Bu, 0xD2u, 0x05u, 0x54u, 0xBBu, 0x1Du, 0x14u,
        0x76u, 0x00u, 0x00u, 0x00u, 0x00u, 0x49u, 0x45u, 0x4Eu, 0x44u, 0xAEu,
        0x42u, 0x60u, 0x82u};
    const std::vector<std::uint8_t> png_bytes(
        png_test_bytes, png_test_bytes + sizeof(png_test_bytes));
    put_guest_bytes(file_image, png_bytes);
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTextureFromFileInMemory(
              *thread, device, file_image,
              static_cast<std::uint32_t>(png_bytes.size()), file_out) ==
              kSOk,
          "FromFileInMemory(2x2 RGBA PNG): S_OK");
    const std::uint32_t file_png_tex = guest_u32(process, file_out);
    check(file_png_tex != 0u &&
              call_v(process, file_png_tex, 0x4Cu, 0u, file_lock, 0u, 0u) ==
                  kSOk &&
              guest_u32(process, file_lock) == 8u,
          "FromFileInMemory(PNG): LockRect pitch 8");
    const std::uint32_t file_png_bits =
        guest_u32(process, file_lock + 4u);
    check(guest_u32(process, file_png_bits + 0u) == 0xFF0A141Eu &&
              guest_u32(process, file_png_bits + 4u) == 0x8028323Cu &&
              guest_u32(process, file_png_bits + 8u) == 0xC846505Au &&
              guest_u32(process, file_png_bits + 12u) == 0x00646E78u &&
              call_v(process, file_png_tex, 0x50u, 0u) == kSOk &&
              release_any(file_png_tex) == 0u && !com.find(file_png_tex),
          "FromFileInMemory(PNG): RGBA -> BGRA pixels match and released");

    check(same_heap_usage(heap_allocator.stats(), before_d3dx_file),
          "Batch 2b: all decoded textures released with no heap leak");

    // ------------------------------------------------------------------
    // Batch 2c: D3DXCreateEffectFromResourceA + ID3DXEffect
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_effect = heap_allocator.stats();

    // Build a minimal PE32 image at layout::kImageBase: MZ/PE headers plus a
    // resource tree with RT_RCDATA id=200 and named "EFFECTNAME".
    const std::uint32_t pe_size = 0x2000u;
    const std::uint32_t resource_rva = 0x1000u;
    std::vector<std::uint8_t> pe(pe_size, 0u);
    put16v(pe, 0x00u, 0x5A4Du);           // MZ
    put32v(pe, 0x3Cu, 0x80u);             // e_lfanew
    put32v(pe, 0x80u, 0x00004550u);       // PE\0\0
    put16v(pe, 0x84u, 0x014Cu);           // machine i386
    put16v(pe, 0x86u, 1u);                // one section (not consulted)
    put16v(pe, 0x94u, 0x00E0u);           // SizeOfOptionalHeader (PE32)
    put16v(pe, 0x98u, 0x010Bu);           // optional magic PE32
    put32v(pe, 0x98u + 92u, 16u);         // NumberOfRvaAndValues
    put32v(pe, 0x98u + 96u + 2u * 8u, resource_rva);
    put32v(pe, 0x98u + 96u + 2u * 8u + 4u, 0x1000u);
    auto pe_rel = [&](std::uint32_t rel) { return resource_rva + rel; };
    auto put_rel16 = [&](std::uint32_t rel, std::uint32_t value) {
        put16v(pe, pe_rel(rel), value);
    };
    auto put_rel32 = [&](std::uint32_t rel, std::uint32_t value) {
        put32v(pe, pe_rel(rel), value);
    };
    // Root directory: one id entry for type 10 (RT_RCDATA).
    put_rel16(0x0Cu, 0u);
    put_rel16(0x0Eu, 1u);
    put_rel32(0x10u, 10u);
    put_rel32(0x14u, 0x80000000u | 0x40u);
    // Type directory: one named entry and one id entry.
    put_rel16(0x40u + 12u, 1u);
    put_rel16(0x40u + 14u, 1u);
    put_rel32(0x50u, 0x80000000u | 0x100u);
    put_rel32(0x54u, 0x80000000u | 0x180u);
    put_rel32(0x58u, 200u);
    put_rel32(0x5Cu, 0x80000000u | 0x200u);
    // Named resource: UTF-16 "EFFECTNAME" at rel 0x100.
    const char* effect_name = "EFFECTNAME";
    put_rel16(0x100u, 10u);
    for (std::uint32_t i = 0; i < 10u; ++i) {
        put16v(pe, pe_rel(0x102u + i * 2u),
               static_cast<unsigned char>(effect_name[i]));
    }
    // Name directory -> language 0x409 -> data entry rel 0x2A0.
    put_rel16(0x180u + 12u, 0u);
    put_rel16(0x180u + 14u, 1u);
    put_rel32(0x190u, 0x409u);
    put_rel32(0x194u, 0x2A0u);
    // Numeric id 200 directory -> language 0x409 -> data entry rel 0x2C0.
    put_rel16(0x200u + 12u, 0u);
    put_rel16(0x200u + 14u, 1u);
    put_rel32(0x210u, 0x409u);
    put_rel32(0x214u, 0x2C0u);
    const char* named_fx = "// named synthetic effect\n";
    const char* numeric_fx = "// numeric synthetic effect\n";
    const std::uint32_t named_fx_len =
        static_cast<std::uint32_t>(std::strlen(named_fx));
    const std::uint32_t numeric_fx_len =
        static_cast<std::uint32_t>(std::strlen(numeric_fx));
    put_rel32(0x2A0u, 0x1400u);
    put_rel32(0x2A4u, named_fx_len);
    put_rel32(0x2C0u, 0x1500u);
    put_rel32(0x2C4u, numeric_fx_len);
    std::memcpy(pe.data() + 0x1400u, named_fx, named_fx_len);
    std::memcpy(pe.data() + 0x1500u, numeric_fx, numeric_fx_len);
    check(process.memory().map_image_section(
              layout::kImageBase, pe.data(), pe.size(),
              MemoryProtection::ReadWrite) == layout::kImageBase,
          "Batch 2c: synthetic PE mapped at layout::kImageBase");

    const std::uint32_t eff_out = file_effect_out;
    const std::uint32_t eff_errors = file_errors;
    const std::uint32_t effect_name_ea = file_str + 0x00u;
    const std::uint32_t missing_name_ea = file_str + 0x20u;
    const std::uint32_t tech_name_ea = file_str + 0x40u;
    const std::uint32_t param_name_ea = file_str + 0x60u;
    const std::uint32_t texture_name_ea = file_str + 0x80u;
    const std::uint32_t scalar_name_ea = file_str + 0xA0u;
    const std::uint32_t bool_name_ea = file_str + 0xC0u;
    const std::uint32_t int_name_ea = file_str + 0xE0u;
    const std::uint32_t vector_name_ea = file_str + 0x100u;
    const std::uint32_t matrix_name_ea = file_str + 0x120u;
    const std::uint32_t value_name_ea = file_str + 0x140u;
    const std::uint32_t value_in_ea = file_str + 0x160u;
    put_cstr(effect_name_ea, "EFFECTNAME");
    put_cstr(missing_name_ea, "NO_SUCH_EFFECT");
    put_cstr(tech_name_ea, "Technique0");
    put_cstr(param_name_ea, "Param0");
    put_cstr(texture_name_ea, "Tex0");
    put_cstr(scalar_name_ea, "Scalar0");
    put_cstr(bool_name_ea, "Flag0");
    put_cstr(int_name_ea, "Count0");
    put_cstr(vector_name_ea, "Color0");
    put_cstr(matrix_name_ea, "Proj0");
    put_cstr(value_name_ea, "Blob0");
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr32(file_matrix + i * 4u, 0x3F800000u + i);
        (void)memory.wr32(file_vector + i * 4u, 0x40000000u + i);
    }
    (void)memory.wr32(value_in_ea, 0xDEADBEEFu);
    (void)memory.wr32(value_in_ea + 4u, 0x11223344u);

    // Contract failures.
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, 0u, 200u, 0u, 0u, 0u, 0u, 0u, 0u) ==
              kInvalidCall,
          "CreateEffectFromResourceA: NULL ppEffect -> INVALIDCALL");
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, 0u, 0u, 200u, 0u, 0u, 0u, 0u, eff_out, 0u) ==
                  kInvalidCall &&
              guest_u32(process, eff_out) == 0u,
          "CreateEffectFromResourceA: pDevice=NULL -> INVALIDCALL, out cleared");
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, 0x7F000000u, 200u, 0u, 0u, 0u, 0u, eff_out,
              0u) == kInvalidCall &&
              guest_u32(process, eff_out) == 0u,
          "CreateEffectFromResourceA: fake module handle -> INVALIDCALL");
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, 0u, 999u, 0u, 0u, 0u, 0u, eff_out, 0u) ==
                  kFail &&
              guest_u32(process, eff_out) == 0u,
          "CreateEffectFromResourceA: missing RT_RCDATA id -> E_FAIL");
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, 0u, missing_name_ea, 0u, 0u, 0u, 0u, eff_out,
              0u) == kFail &&
              guest_u32(process, eff_out) == 0u,
          "CreateEffectFromResourceA: missing named resource -> E_FAIL");
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, 0u, 0u, 0u, 0u, 0u, 0u, eff_out, 0u) ==
                  kInvalidCall &&
              guest_u32(process, eff_out) == 0u,
          "CreateEffectFromResourceA: MAKEINTRESOURCE(0) -> INVALIDCALL");

    // Numeric-id lookup succeeds and writes the compilation-errors pointer 0.
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    (void)memory.wr32(eff_errors, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, 0u, 200u, 0u, 0u, 0u, 0u, eff_out, eff_errors) ==
              kSOk,
          "CreateEffectFromResourceA(id 200): S_OK");
    const std::uint32_t effect_obj = guest_u32(process, eff_out);
    check(effect_obj != 0u && com.iface_of(effect_obj) == "ID3DXEffect" &&
              com.ref_count(effect_obj) == 1u &&
              guest_u32(process, effect_obj + 4u) == 1u &&
              guest_u32(process, eff_errors) == 0u,
          "CreateEffectFromResourceA: ID3DXEffect object, refcount 1, errors 0");
    const auto effect_vtable = memory.rd32(effect_obj);
    check(effect_vtable.has_value() &&
              heap_allocator.block_size(*effect_vtable) >= 79u * 4u,
          "ID3DXEffect: 79-slot vtable present");
    if (effect_vtable.has_value()) {
        std::set<std::uint32_t> effect_tokens;
        for (std::uint32_t slot = 0; slot < 79u; ++slot) {
            effect_tokens.insert(
                vtable_token(process, effect_obj, slot * 4u));
        }
        check(effect_tokens.size() == 79u,
              "ID3DXEffect: all 79 vtable tokens distinct");
    }

    // Core ID3DXEffect methods through resolve_fn (SDK slot offsets).
    const std::uint32_t tech_handle =
        call_v(process, effect_obj, 0x34u, tech_name_ea);
    check(tech_handle != 0u, "ID3DXEffect GetTechniqueByName: non-zero handle");
    check(call_v(process, effect_obj, 0x24u, 0u, param_name_ea) != 0u,
          "ID3DXEffect GetParameterByName: non-zero handle");
    check(call_v(process, effect_obj, 0xF0u, tech_handle) == kSOk,
          "ID3DXEffect ValidateTechnique: S_OK");
    check(call_v(process, effect_obj, 0xE8u, tech_handle) == kSOk &&
              call_v(process, effect_obj, 0xECu) == tech_handle,
          "ID3DXEffect SetTechnique/GetCurrentTechnique round-trip");
    check(call_v(process, effect_obj, 0x98u, matrix_name_ea, file_matrix) ==
              kSOk,
          "ID3DXEffect SetMatrix: S_OK");
    check(call_v(process, effect_obj, 0x78u, scalar_name_ea, 0x3FC00000u) ==
              kSOk,
          "ID3DXEffect SetFloat: S_OK");
    check(call_v(process, effect_obj, 0x88u, vector_name_ea, file_vector) ==
              kSOk,
          "ID3DXEffect SetVector: S_OK");
    check(call_v(process, effect_obj, 0x58u, bool_name_ea, 1u) == kSOk &&
              call_v(process, effect_obj, 0x68u, int_name_ea,
                     static_cast<std::uint32_t>(-7)) == kSOk,
          "ID3DXEffect SetBool/SetInt: S_OK");
    check(call_v(process, effect_obj, 0x50u, value_name_ea, value_in_ea, 8u) ==
              kSOk,
          "ID3DXEffect SetValue: S_OK");
    for (std::uint32_t i = 0; i < 8u; ++i) {
        (void)memory.wr8(file_value_out + i, 0xAAu);
    }
    check(call_v(process, effect_obj, 0x54u, value_name_ea, file_value_out,
                 8u) == kSOk &&
              guest_u32(process, file_value_out) == 0xDEADBEEFu &&
              guest_u32(process, file_value_out + 4u) == 0x11223344u,
          "ID3DXEffect GetValue: reads back stored bytes");
    check(call_v(process, effect_obj, 0x54u, bool_name_ea, file_value_out,
                 4u) == kSOk &&
              guest_u32(process, file_value_out) == 1u,
          "ID3DXEffect GetValue: SetBool stored normalized 1");

    // SetTexture needs a live IDirect3DTexture9.
    (void)memory.wr32(file_tex_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateTexture(
              *thread, device, 4u, 4u, 1u, 0u, 21u, 0u, file_tex_out) == kSOk,
          "Batch 2c: D3DXCreateTexture for SetTexture: S_OK");
    const std::uint32_t effect_texture = guest_u32(process, file_tex_out);
    check(effect_texture != 0u &&
              call_v(process, effect_obj, 0xD0u, texture_name_ea,
                     effect_texture) == kSOk,
          "ID3DXEffect SetTexture: S_OK");
    check(call_v(process, effect_obj, 0xD0u, texture_name_ea, 0u) == kSOk,
          "ID3DXEffect SetTexture(NULL): S_OK");
    check(call_v(process, effect_obj, 0xD0u, texture_name_ea, device) ==
              kInvalidCall,
          "ID3DXEffect SetTexture(non-texture): INVALIDCALL");

    // GetDesc reports the parameter/technique counters.
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr8(file_desc + i, 0xAAu);
    }
    check(call_v(process, effect_obj, 0x0Cu, file_desc) == kSOk &&
              guest_u32(process, file_desc + 0u) != 0u &&
              guest_u32(process, file_desc + 4u) >= 7u &&
              guest_u32(process, file_desc + 8u) == 1u &&
              guest_u32(process, file_desc + 12u) == 0u,
          "ID3DXEffect GetDesc: creator/params/techniques fields");

    // Begin (*pPasses = 1) / BeginPass / CommitChanges / EndPass / End.
    (void)memory.wr32(file_passes, 0xDEADBEEFu);
    check(call_v(process, effect_obj, 0xFCu, file_passes, 0u) == kSOk &&
              guest_u32(process, file_passes) == 1u,
          "ID3DXEffect Begin: S_OK and *pPasses=1");
    check(call_v(process, effect_obj, 0x100u, 0u) == kSOk &&
              call_v(process, effect_obj, 0x104u) == kSOk &&
              call_v(process, effect_obj, 0x108u) == kSOk &&
              call_v(process, effect_obj, 0x10Cu) == kSOk,
          "ID3DXEffect BeginPass/CommitChanges/EndPass/End: S_OK");
    check(call_v(process, effect_obj, 0x100u, 0u) == kInvalidCall,
          "ID3DXEffect BeginPass outside Begin: INVALIDCALL");
    check(call_v(process, effect_obj, 0x114u) == kSOk &&
              call_v(process, effect_obj, 0x118u) == kSOk,
          "ID3DXEffect OnLostDevice/OnResetDevice: S_OK");

    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(call_v(process, effect_obj, 0x110u, file_out) == kSOk &&
              guest_u32(process, file_out) == device,
          "ID3DXEffect GetDevice: returns device");
    check(release_any(device) == 1u,
          "ID3DXEffect GetDevice: extra device reference released");

    // QI accepts IID_IUnknown / IID_ID3DXEffect and rejects bogus IIDs.
    std::uint8_t effect_iid[16] = {0xB3u, 0xB4u, 0xCEu, 0xF6u, 0x4Cu, 0x4Eu,
                                   0xDDu, 0x40u, 0xB8u, 0x83u, 0x8Du, 0x8Du,
                                   0xE5u, 0xEAu, 0x0Cu, 0xD5u};
    write_iid(process, file_str + 0x180u, kIidUnknown);
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr8(file_str + 0x190u + i, effect_iid[i]);
    }
    check(call_v(process, effect_obj, 0x00u, file_str + 0x180u, file_out) ==
                  kSOk &&
              guest_u32(process, file_out) == effect_obj &&
              com.ref_count(effect_obj) == 2u &&
              release_any(effect_obj) == 1u,
          "ID3DXEffect QueryInterface(IID_IUnknown): S_OK + AddRef");
    check(call_v(process, effect_obj, 0x00u, file_str + 0x190u, file_out) ==
                  kSOk &&
              release_any(effect_obj) == 1u,
          "ID3DXEffect QueryInterface(IID_ID3DXEffect): S_OK + AddRef");
    for (std::uint32_t i = 0; i < 16u; ++i) {
        (void)memory.wr8(file_str + 0x1A0u + i, 0xFFu);
    }
    (void)memory.wr32(file_out, 0xDEADBEEFu);
    check(call_v(process, effect_obj, 0x00u, file_str + 0x1A0u, file_out) ==
                  kNoInterface &&
              guest_u32(process, file_out) == 0u &&
              com.ref_count(effect_obj) == 1u,
          "ID3DXEffect QueryInterface(bogus IID): E_NOINTERFACE, ppv cleared");

    check(com.ref_count(effect_texture) == 1u && com.find(effect_texture),
          "Batch 2c: SetTexture does not add a texture reference");
    check(release_any(effect_obj) == 0u && !com.find(effect_obj),
          "ID3DXEffect Release reaches zero and destroys the object");
    check(release_any(effect_texture) == 0u && !com.find(effect_texture),
          "Batch 2c: texture released at zero after effect release");

    // Named resource lookup ("EFFECTNAME") also creates an effect.
    (void)memory.wr32(eff_out, 0xDEADBEEFu);
    check(win32::d3dx9_43::D3DXCreateEffectFromResourceA(
              *thread, device, layout::kImageBase, effect_name_ea, 0u, 0u,
              0u, 0u, eff_out, 0u) == kSOk,
          "CreateEffectFromResourceA(named + main hSrcModule): S_OK");
    const std::uint32_t named_effect = guest_u32(process, eff_out);
    check(named_effect != 0u &&
              com.iface_of(named_effect) == "ID3DXEffect" &&
              release_any(named_effect) == 0u &&
              !com.find(named_effect),
          "CreateEffectFromResourceA(named): object released at zero");

    check(same_heap_usage(heap_allocator.stats(), before_effect),
          "Batch 2c: all effect state/texture allocations released");
    check(process.memory().unmap_image_section(layout::kImageBase),
          "Batch 2c: synthetic PE unmapped after resource tests");

    // ------------------------------------------------------------------
    // Batch 2d/2e: ID3DXMesh + CloneMeshFVF + D3DXComputeNormals and
    // D3DXLoadMeshHierarchyFromXInMemory (text .x + guest callbacks)
    // ------------------------------------------------------------------
    const GuestHeap::Stats before_mesh = heap_allocator.stats();
    const std::uint32_t b2 = scratch2 + 0x6000u;
    const std::uint32_t b2_out_frame = b2 + 0x000u;
    const std::uint32_t b2_out_anim = b2 + 0x004u;
    const std::uint32_t b2_lock = b2 + 0x008u;
    const std::uint32_t b2_desc = b2 + 0x010u;
    const std::uint32_t b2_mesh_out = b2 + 0x060u;
    const std::uint32_t b2_size = b2 + 0x070u;
    const std::uint32_t b2_xdata = b2 + 0x0100u;
    const std::uint32_t b2_attr = b2 + 0x1100u;
    const std::uint32_t b2_decl = b2 + 0x1140u;
    const std::uint32_t b2_name_root = b2 + 0x1180u;
    const std::uint32_t b2_name_child = b2 + 0x11C0u;
    const std::uint32_t b2_alloc_vtable = b2 + 0x1200u;
    const std::uint32_t b2_alloc_obj = b2 + 0x1210u;
    const std::uint32_t b2_frames = b2 + 0x1400u;
    const std::uint32_t b2_name_scratch = b2 + 0x1800u;
    const std::uint32_t b2_container = b2 + 0x1900u;

    auto put_text = [&](std::uint32_t ea, const std::string& text) {
        for (std::size_t i = 0; i < text.size(); ++i) {
            (void)memory.wr8(ea + static_cast<std::uint32_t>(i),
                             static_cast<std::uint8_t>(text[i]));
        }
    };
    auto zero_guest = [&](std::uint32_t ea, std::uint32_t bytes) {
        for (std::uint32_t i = 0; i < bytes; ++i) (void)memory.wr8(ea + i, 0u);
    };
    auto guest_f32 = [&](std::uint32_t ea) {
        const auto bits = memory.rd32(ea);
        const std::uint32_t word = bits.value_or(0u);
        float value = 0.0f;
        std::memcpy(&value, &word, sizeof(value));
        return value;
    };

    put_cstr(b2_name_root, "Root");
    put_cstr(b2_name_child, "Child");
    const std::uint32_t fake_slots[4] = {
        kFakeCbCreateFrame, kFakeCbCreateContainer,
        kFakeCbDestroyFrame, kFakeCbDestroyContainer};
    for (std::uint32_t i = 0; i < 4u; ++i) {
        (void)memory.wr32(b2_alloc_vtable + i * 4u, fake_slots[i]);
    }
    (void)memory.wr32(b2_alloc_obj, b2_alloc_vtable);

    auto reset_fake_load = [&]() {
        g_fake_load = FakeLoadState{};
        g_fake_load.thread = thread.get();
        g_fake_load.name_scratch = b2_name_scratch;
        g_fake_load.container = b2_container;
        for (std::uint32_t i = 0; i < 4u; ++i) {
            g_fake_load.frames[i] = b2_frames + i * 0x100u;
        }
        zero_guest(b2_frames, 4u * 0x100u);
        zero_guest(b2_container, 0x100u);
        zero_guest(b2_name_scratch, 0x100u);
    };
    auto make_b2_x = [](std::uint32_t mesh_count, bool child_frame) {
        std::string x;
        x += "xof 0303txt 0032\n";
        x += "template Frame { <3E5D7A30-11F4-11CE-B7E8-00AA0060F3D1> [...] }\n";
        x += "template FrameTransformMatrix { <F6F23F41-7686-11CF-8F52-0040333594A3> Matrix4x4 frameMatrix; }\n";
        x += "template Matrix4x4 { <F6F23F40-7686-11CF-8F52-0040333594A3> array FLOAT matrix[16]; }\n";
        x += "template Mesh { <3CFB0CB8-A5C0-4C3B-9A8A-8F5C2A9D7B1E> DWORD nVertices; array Vector vertices[nVertices]; DWORD nFaces; array MeshFace faces[nFaces]; [...] }\n";
        x += "template Vector { <A1B2C3D4-1111-2222-3333-444455556666> FLOAT x; FLOAT y; FLOAT z; }\n";
        x += "template MeshFace { <B1B2C3D4-1111-2222-3333-444455556666> DWORD nFaceVertexIndices; array DWORD faceVertexIndices[nFaceVertexIndices]; }\n";
        x += "Frame Root {\n";
        x += " FrameTransformMatrix { 1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 4.0,5.0,6.0,1.0 }\n";
        for (std::uint32_t i = 0; i < mesh_count; ++i) {
            x += " Mesh { 3; 0.0,0.0,0.0; 1.0,0.0,0.0; 0.0,1.0,0.0; 1; 3;0,1,2; }\n";
        }
        if (child_frame) {
            x += " Frame Child { FrameTransformMatrix { 1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 7.0,8.0,9.0,1.0 } }\n";
        }
        x += "}\n";
        return x;
    };

    // Parser-only check: a minimal text .x with STANDARD template names but no
    // template declarations exercises the built-in fallback templates.
    {
        const std::string x_min =
            "xof 0303txt 0032\n"
            "Frame Root { FrameTransformMatrix { 1,0,0,0, 0,1,0,0, 0,0,1,0, 9,8,7,1 } "
            "Mesh { 3; 0,0,0; 1,0,0; 0,1,0; 1; 3;0,1,2; } }\n";
        age::runtime::d3dx9x::Document parsed;
        std::string parse_why;
        check(age::runtime::d3dx9x::loadInMemory(
                  reinterpret_cast<const std::uint8_t*>(x_min.data()),
                  x_min.size(), &parsed, &parse_why),
              "text .x without template declarations parses via standard fallback templates");
        check(parsed.roots.size() == 1u && parsed.roots[0].name == "Root" &&
                  parsed.roots[0].meshes.size() == 1u &&
                  parsed.roots[0].meshes[0].num_vertices == 3u &&
                  parsed.roots[0].meshes[0].num_faces == 1u &&
                  parsed.roots[0].meshes[0].fvf == 0x002u &&
                  parsed.roots[0].meshes[0].indices.size() == 3u,
              "fallback-template text parse yields the expected frame/mesh counts");
    }

    process.set_guest_fn_lookup(&fake_guest_lookup);
    const std::string x_ok = make_b2_x(1u, true);
    check(x_ok.size() < 0x0F00u, "Batch 2e: minimal text .x fits the scratch region");
    put_text(b2_xdata, x_ok);
    reset_fake_load();
    (void)memory.wr32(b2_out_frame, 0xDEADBEEFu);
    (void)memory.wr32(b2_out_anim, 0xDEADBEEFu);
    const std::uint32_t load_hr =
        win32::d3dx9_43::D3DXLoadMeshHierarchyFromXInMemory(
            *thread, b2_xdata, static_cast<std::uint32_t>(x_ok.size()),
            0u, device, b2_alloc_obj, 0u, b2_out_frame, b2_out_anim);
    check(load_hr == kSOk,
          "D3DXLoadMeshHierarchyFromXInMemory(text .x): S_OK");
    const std::uint32_t b2_root = guest_u32(process, b2_out_frame);
    const std::uint32_t b2_child = g_fake_load.frames[1];
    check(b2_root == g_fake_load.frames[0],
          "Batch 2e: ppFrameHierarchy points at the guest-created root frame");
    check(guest_u32(process, b2_out_anim) == 0u,
          "Batch 2e: ppAnimController written 0");
    check(g_fake_load.frame_calls == 2u &&
              g_fake_load.container_calls == 1u &&
              g_fake_load.destroy_frame_calls == 0u &&
              g_fake_load.destroy_container_calls == 0u,
          "Batch 2e: CreateFrame x2 + CreateMeshContainer x1 callbacks");
    check(g_fake_load.event_count == 3u &&
              g_fake_load.events[0] == 1u &&
              g_fake_load.events[1] == 1u &&
              g_fake_load.events[2] == 2u,
          "Batch 2e: frame callbacks precede the mesh container callback");
    check(guest_u32(process, b2_root + 0x4Cu) == b2_child &&
              guest_u32(process, b2_child + 0x48u) == 0u,
          "Batch 2e: loader linked the child frame into the guest tree");
    check(guest_u32(process, b2_root + 0x44u) == g_fake_load.container,
          "Batch 2e: loader attached the mesh container at frame+0x44");
    check(guest_u32(process, b2_root + 0x34u) == 0x40800000u,
          "Batch 2e: FrameTransformMatrix copied into frame+0x04");
    check(win32::d3dx9_43::D3DXFrameFind(*thread, b2_root, b2_name_root) ==
                  b2_root &&
              win32::d3dx9_43::D3DXFrameFind(*thread, b2_root, b2_name_child) ==
                  b2_child,
          "Batch 2e: D3DXFrameFind finds the returned root and child frames");

    const std::uint32_t b2_mesh = g_fake_load.mesh_object;
    check(b2_mesh != 0u && com.iface_of(b2_mesh) == "ID3DXMesh" &&
              com.ref_count(b2_mesh) == 1u,
          "Batch 2e: CreateMeshContainer received a live ID3DXMesh object");
    check(g_fake_load.material_count == 0u,
          "Batch 2e: NumMaterials passed to CreateMeshContainer is 0");
    check(call_v(process, b2_mesh, 0x14u) == 3u &&
              call_v(process, b2_mesh, 0x10u) == 1u,
          "ID3DXMesh GetNumVertices/GetNumFaces from loaded .x: 3/1");
    check(call_v(process, b2_mesh, 0x18u) == 0x002u &&
              call_v(process, b2_mesh, 0x20u) == 12u &&
              call_v(process, b2_mesh, 0x24u) == 0u,
          "ID3DXMesh GetFVF/GetNumBytesPerVertex/GetOptions: XYZ, 12 bytes");
    check(call_v(process, b2_mesh, 0x28u, b2_desc) == kSOk &&
              guest_u32(process, b2_desc) == device,
          "ID3DXMesh GetDevice returns the creating device");
    check(call_v(process, b2_mesh, 0x34u, b2_lock) == kSOk,
          "ID3DXMesh GetVertexBuffer: S_OK");
    const std::uint32_t b2_vb = guest_u32(process, b2_lock);
    check(call_v(process, b2_mesh, 0x38u, b2_lock) == kSOk,
          "ID3DXMesh GetIndexBuffer: S_OK");
    const std::uint32_t b2_ib = guest_u32(process, b2_lock);
    check(b2_vb != 0u && b2_ib != 0u &&
              com.iface_of(b2_vb) == "IDirect3DVertexBuffer9" &&
              com.iface_of(b2_ib) == "IDirect3DIndexBuffer9" &&
              com.ref_count(b2_vb) == 1u && com.ref_count(b2_ib) == 1u,
          "ID3DXMesh Get*Buffer returns the owned buffers without AddRef");
    check(call_v(process, b2_mesh, 0x3Cu, 0u, b2_lock) == kSOk,
          "ID3DXMesh LockVertexBuffer(Flags, ppData): S_OK");
    const std::uint32_t b2_vb_data = guest_u32(process, b2_lock);
    check(b2_vb_data != 0u &&
              call_v(process, b2_mesh, 0x40u) == kSOk,
          "ID3DXMesh UnlockVertexBuffer: S_OK");
    check(call_v(process, b2_mesh, 0x44u, 0u, b2_lock) == kSOk &&
              guest_u32(process, b2_lock) != 0u &&
              call_v(process, b2_mesh, 0x48u) == kSOk,
          "ID3DXMesh LockIndexBuffer/UnlockIndexBuffer: S_OK");
    check(call_v(process, b2_mesh, 0x1Cu, b2_decl) == kSOk &&
              guest_u32(process, b2_decl) == 0u &&
              guest_u32(process, b2_decl + 4u) == 2u &&
              guest_u32(process, b2_decl + 8u) == 0xFFu,
          "ID3DXMesh GetDeclaration: POSITION FLOAT3 + D3DDECL_END");

    (void)memory.wr32(b2_size, 1u);
    check(call_v(process, b2_mesh, 0x4Cu, b2_attr, b2_size) == kSOk &&
              guest_u32(process, b2_attr) == 0u &&
              guest_u32(process, b2_attr + 4u) == 0u &&
              guest_u32(process, b2_attr + 8u) == 1u &&
              guest_u32(process, b2_attr + 16u) == 3u &&
              guest_u32(process, b2_size) == 1u,
          "ID3DXMesh GetAttributeTable: one range covering face 0 / 3 vertices");
    (void)memory.wr32(b2_size, 0u);
    check(call_v(process, b2_mesh, 0x4Cu, 0u, b2_size) == kSOk &&
              guest_u32(process, b2_size) == 1u,
          "ID3DXMesh GetAttributeTable(NULL table) queries the count");
    check(call_v(process, b2_mesh, 0x60u, 0u, b2_lock) == kSOk,
          "ID3DXMesh LockAttributeBuffer: S_OK");
    const std::uint32_t b2_attr_data = guest_u32(process, b2_lock);
    check(b2_attr_data != 0u && guest_u32(process, b2_attr_data) == 0u &&
              call_v(process, b2_mesh, 0x64u) == kSOk &&
              call_v(process, b2_mesh, 0x64u) == kInvalidCall,
          "ID3DXMesh attribute buffer holds material id 0; unlock + double-unlock");

    // ID3DXMesh::DrawSubset(+0x0C): binds FVF/stream/indices and draws each
    // matching attribute range through the d3d9 pipeline.
    // Restore the stage-0 texture stage state that an earlier device test set
    // to an unmodeled op; the engine sets a valid stage before drawing.
    for (std::uint32_t i = 0; i < 6u; ++i) {
        static const std::uint32_t kDefaultStage[6] = {4u, 2u, 1u, 4u, 2u, 1u};
        check(call_v(process, device, 0x10Cu, 0u, i + 1u, kDefaultStage[i]) ==
                  kSOk,
              "DrawSubset: restore default texture stage 0 state");
    }
    check(call_v(process, device, 0xA4u) == kSOk,
          "DrawSubset: BeginScene before drawing");
    (void)memory.wr32(b2_lock, 0u);
    check(call_v(process, b2_mesh, 0x0Cu, 0u) == kSOk,
          "ID3DXMesh DrawSubset(0): S_OK");
    (void)memory.wr32(b2_lock, 0u);
    check(call_v(process, device, 0x168u, b2_lock) == kSOk &&
              guest_u32(process, b2_lock) == 0x002u,
          "DrawSubset sets the device FVF to the mesh FVF");
    (void)memory.wr32(b2_lock, 0u);
    check(call_v(process, device, 0x1A4u, b2_lock) == kSOk &&
              guest_u32(process, b2_lock) == b2_ib,
          "DrawSubset binds the mesh index buffer");
    (void)memory.wr32(b2_lock, 0u);
    (void)memory.wr32(b2_lock + 4u, 0u);
    (void)memory.wr32(b2_lock + 8u, 0u);
    check(call_v(process, device, 0x194u, 0u, b2_lock, b2_lock + 4u,
                 b2_lock + 8u) == kSOk &&
              guest_u32(process, b2_lock) == b2_vb &&
              guest_u32(process, b2_lock + 8u) == 12u,
          "DrawSubset binds the mesh vertex buffer with stride 12");
    // GetStreamSource/GetIndices take a reference each; release them
    // unconditionally (the && short-circuit would hide a leak).
    (void)call_v(process, b2_vb, 0x08u);
    (void)call_v(process, b2_ib, 0x08u);
    check(call_v(process, b2_mesh, 0x0Cu, 7u) == kSOk,
          "DrawSubset(absent attribId): draws nothing and returns S_OK");
    check(call_v(process, device, 0xA8u) == kSOk,
          "DrawSubset: EndScene after drawing");
    // Unbind the device-owned VB/IB references so the later mesh release
    // heap-accounting checks see every buffer freed.
    check(call_v(process, device, 0x190u, 0u, 0u, 0u, 0u) == kSOk,
          "DrawSubset: unbind stream source");
    check(call_v(process, device, 0x1A0u, 0u) == kSOk,
          "DrawSubset: unbind indices");
    check(process.com().ref_count(b2_vb) == 1u &&
              process.com().ref_count(b2_ib) == 1u,
          "DrawSubset: only the mesh holds VB/IB references again");

    (void)memory.wr32(b2_mesh_out, 0xDEADBEEFu);
    check(call_v(process, b2_mesh, 0x2Cu, 0u, 0x012u, device, b2_mesh_out) ==
              kSOk,
          "ID3DXMesh CloneMeshFVF(add D3DFVF_NORMAL): S_OK");
    const std::uint32_t b2_clone = guest_u32(process, b2_mesh_out);
    check(b2_clone != 0u && com.iface_of(b2_clone) == "ID3DXMesh" &&
              com.ref_count(b2_clone) == 1u &&
              call_v(process, b2_mesh, 0x18u) == 0x002u,
          "CloneMeshFVF: new mesh object; source FVF unchanged");
    check(call_v(process, b2_clone, 0x18u) == 0x012u &&
              call_v(process, b2_clone, 0x20u) == 24u &&
              call_v(process, b2_clone, 0x14u) == 3u &&
              call_v(process, b2_clone, 0x10u) == 1u,
          "CloneMeshFVF widened mesh: FVF 0x012, stride 24, 3 vertices/1 face");

    check(call_v(process, b2_clone, 0x3Cu, 0u, b2_lock) == kSOk,
          "Clone LockVertexBuffer: S_OK");
    std::uint32_t b2_clone_data = guest_u32(process, b2_lock);
    bool clone_zero = b2_clone_data != 0u;
    for (std::uint32_t v = 0; v < 3u && clone_zero; ++v) {
        for (std::uint32_t k = 0; k < 3u; ++k) {
            if (guest_f32(b2_clone_data + v * 24u + 12u + k * 4u) != 0.0f) {
                clone_zero = false;
            }
        }
    }
    check(clone_zero, "CloneMeshFVF: new NORMAL fields start at (0,0,0)");
    check(call_v(process, b2_clone, 0x40u) == kSOk,
          "Clone UnlockVertexBuffer: S_OK");
    check(win32::d3dx9_43::D3DXComputeNormals(*thread, 0u, 0u) == kInvalidArg,
          "D3DXComputeNormals(NULL): E_INVALIDARG");
    check(win32::d3dx9_43::D3DXComputeNormals(*thread, b2_mesh, 0u) ==
              kD3dxErrInvalidData,
          "D3DXComputeNormals without NORMAL: D3DXERR_INVALIDDATA");
    check(win32::d3dx9_43::D3DXComputeNormals(*thread, b2_clone, 0u) == kSOk,
          "D3DXComputeNormals(widened unit triangle): S_OK");
    check(call_v(process, b2_clone, 0x3Cu, 0u, b2_lock) == kSOk,
          "Normals LockVertexBuffer: S_OK");
    b2_clone_data = guest_u32(process, b2_lock);
    bool normal_ok = b2_clone_data != 0u;
    for (std::uint32_t v = 0; v < 3u && normal_ok; ++v) {
        const float nx = guest_f32(b2_clone_data + v * 24u + 12u);
        const float ny = guest_f32(b2_clone_data + v * 24u + 16u);
        const float nz = guest_f32(b2_clone_data + v * 24u + 20u);
        if (std::fabs(nx) > 1e-5f || std::fabs(ny) > 1e-5f ||
            std::fabs(std::fabs(nz) - 1.0f) > 1e-5f) {
            normal_ok = false;
        }
    }
    check(normal_ok,
          "D3DXComputeNormals: all three unit-triangle normals are (0,0,+/-1)");
    check(std::fabs(guest_f32(b2_clone_data + 0u)) < 1e-6f &&
              std::fabs(guest_f32(b2_clone_data + 24u) - 1.0f) < 1e-6f &&
              std::fabs(guest_f32(b2_clone_data + 2u * 24u + 4u) - 1.0f) <
                  1e-6f,
          "CloneMeshFVF: POSITION/TEX attributes copied to the widened layout");
    check(call_v(process, b2_clone, 0x40u) == kSOk,
          "Normals UnlockVertexBuffer: S_OK");

    (void)memory.wr32(b2_mesh_out, 0xDEADBEEFu);
    check(call_v(process, b2_clone, 0x2Cu, 0u, 0x012u, device,
                 b2_mesh_out) == kSOk,
          "ID3DXMesh CloneMeshFVF(same FVF): S_OK");
    const std::uint32_t b2_clone_same = guest_u32(process, b2_mesh_out);
    check(b2_clone_same != 0u &&
              com.iface_of(b2_clone_same) == "ID3DXMesh" &&
              call_v(process, b2_clone_same, 0x18u) == 0x012u &&
              call_v(process, b2_clone_same, 0x20u) == 24u &&
              call_v(process, b2_clone_same, 0x14u) == 3u &&
              call_v(process, b2_clone_same, 0x10u) == 1u,
          "Same-FVF clone preserves FVF/stride/counts");
    check(call_v(process, b2_clone_same, 0x3Cu, 0u, b2_lock) == kSOk,
          "Same-FVF clone LockVertexBuffer: S_OK");
    check(guest_u32(process, b2_lock) != 0u &&
              std::fabs(guest_f32(guest_u32(process, b2_lock) + 12u + 8u) -
                        1.0f) < 1e-5f,
          "Same-FVF clone copies the computed NORMAL bytes");
    check(call_v(process, b2_clone_same, 0x40u) == kSOk,
          "Same-FVF clone UnlockVertexBuffer: S_OK");

    check(release_any(b2_clone_same) == 0u && !com.find(b2_clone_same),
          "Batch 2d: same-FVF clone released at zero");
    check(release_any(b2_clone) == 0u && !com.find(b2_clone),
          "Batch 2d: widened clone released at zero");
    check(release_any(b2_mesh) == 0u && !com.find(b2_mesh),
          "Batch 2e: loaded mesh released at zero");
    check(same_heap_usage(heap_allocator.stats(), before_mesh),
          "Batch 2d/2e success path: all mesh/VB/IB/state allocations released");

    // Guest callback rollback: the first container succeeds, the second fails.
    const std::string x_two = make_b2_x(2u, false);
    put_text(b2_xdata, x_two);
    reset_fake_load();
    g_fake_load.container_fail_index = 1u;
    (void)memory.wr32(b2_out_frame, 0xDEADBEEFu);
    (void)memory.wr32(b2_out_anim, 0xDEADBEEFu);
    const std::uint32_t rollback_hr =
        win32::d3dx9_43::D3DXLoadMeshHierarchyFromXInMemory(
            *thread, b2_xdata, static_cast<std::uint32_t>(x_two.size()),
            0u, device, b2_alloc_obj, 0u, b2_out_frame, b2_out_anim);
    check(rollback_hr == kFail,
          "D3DXLoadMeshHierarchyFromXInMemory: failed CreateMeshContainer returns E_FAIL");
    check(guest_u32(process, b2_out_frame) == 0u &&
              guest_u32(process, b2_out_anim) == 0u,
          "Batch 2e rollback: both output pointers stay cleared");
    check(g_fake_load.frame_calls == 1u &&
              g_fake_load.container_calls == 2u &&
              g_fake_load.destroy_frame_calls == 1u &&
              g_fake_load.destroy_container_calls == 1u,
          "Batch 2e rollback: 1 CreateFrame, 2 CreateContainer, 1 DestroyContainer, 1 DestroyFrame");
    check(g_fake_load.event_count == 5u &&
              g_fake_load.events[0] == 1u &&
              g_fake_load.events[1] == 2u &&
              g_fake_load.events[2] == 2u &&
              g_fake_load.events[3] == 3u &&
              g_fake_load.events[4] == 4u,
          "Batch 2e rollback: callbacks run in reverse creation order");
    check(g_fake_load.mesh_objects[0] != 0u &&
              g_fake_load.mesh_objects[1] != 0u &&
              !com.find(g_fake_load.mesh_objects[0]) &&
              !com.find(g_fake_load.mesh_objects[1]),
          "Batch 2e rollback: both mesh objects released (container + loader)");
    check(same_heap_usage(heap_allocator.stats(), before_mesh),
          "Batch 2e rollback: all loader allocations released");

    // Invalid .x header: fail-closed and zero guest callbacks.
    reset_fake_load();
    const std::string bad_x = "xof 0303xyz 0032\n";
    put_text(b2_xdata, bad_x);
    (void)memory.wr32(b2_out_frame, 0xDEADBEEFu);
    (void)memory.wr32(b2_out_anim, 0xDEADBEEFu);
    const std::uint32_t bad_hr =
        win32::d3dx9_43::D3DXLoadMeshHierarchyFromXInMemory(
            *thread, b2_xdata, static_cast<std::uint32_t>(bad_x.size()),
            0u, device, b2_alloc_obj, 0u, b2_out_frame, b2_out_anim);
    check(bad_hr == kD3dxErrInvalidData,
          "D3DXLoadMeshHierarchyFromXInMemory(invalid header): D3DXERR_INVALIDDATA");
    check(guest_u32(process, b2_out_frame) == 0u &&
              guest_u32(process, b2_out_anim) == 0u,
          "Batch 2e invalid header: output pointers cleared");
    check(g_fake_load.frame_calls == 0u &&
              g_fake_load.container_calls == 0u,
          "Batch 2e invalid header: zero guest callbacks");
    check(same_heap_usage(heap_allocator.stats(), before_mesh),
          "Batch 2e invalid header: no heap allocation left behind");
    process.set_guest_fn_lookup(nullptr);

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

    // ------------------------------------------------------------------
    // D3D9 consumer layer smoke: defaults, DrawPrimitiveUP, Sprite::Draw,
    // StateBlock capture/apply (SDL_GPU offscreen backend, no window needed).
    // ------------------------------------------------------------------
    {
        const std::uint32_t sbase = scratch + 0x3000u;
        auto wf = [&](std::uint32_t ea, float value) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            (void)memory.wr32(ea, bits);
        };
        auto near_u32 = [](std::uint32_t got, std::uint32_t want, int tol) {
            for (int shift = 0; shift <= 24; shift += 8) {
                const int a = static_cast<int>((got >> shift) & 0xFFu);
                const int b = static_cast<int>((want >> shift) & 0xFFu);
                if (std::abs(a - b) > tol) return false;
            }
            return true;
        };
        check(call_v(process, device, 0xE8u, 137u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 1u,
              "D3D9 defaults: D3DRS_LIGHTING(137)=1");
        check(call_v(process, device, 0xE8u, 8u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 3u,
              "D3D9 defaults: D3DRS_FILLMODE(8)=3 SOLID");
        check(call_v(process, device, 0x110u, 0u, 7u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 0u,
              "D3D9 defaults: sampler MIPFILTER(7)=0 NONE");
        check(call_v(process, device, 0xE8u, 138u, sbase) == kInvalidCall,
              "D3D9 defaults: invalid render state 138 rejected");

        const std::uint32_t tex_out = sbase + 0x100u;
        const std::uint32_t lock_ea = sbase + 0x120u;
        check(call_v(process, device, 0x5Cu, 4u, 4u, 1u, 0u, 21u, 0u,
                     tex_out, 0u) == kSOk,
              "D3D9 smoke: CreateTexture(4x4 A8R8G8B8): S_OK");
        const std::uint32_t smoke_tex = guest_u32(process, tex_out);
        check(smoke_tex != 0u &&
                  com.iface_of(smoke_tex) == "IDirect3DTexture9",
              "D3D9 smoke: texture object live");
        check(call_v(process, smoke_tex, 0x4Cu, 0u, lock_ea, 0u, 0u) ==
                  kSOk,
              "D3D9 smoke: texture LockRect: S_OK");
        const std::uint32_t tex_pitch = guest_u32(process, lock_ea);
        const std::uint32_t tex_bits = guest_u32(process, lock_ea + 4u);
        for (std::uint32_t y = 0; y < 4u; ++y) {
            for (std::uint32_t x = 0; x < 4u; ++x) {
                const std::uint32_t r = 0x20u + x * 0x40u;
                const std::uint32_t g = 0x30u + y * 0x40u;
                const std::uint32_t pixel =
                    0x80000080u | (r << 16) | (g << 8);
                (void)memory.wr32(tex_bits + y * tex_pitch + x * 4u,
                                  pixel);
            }
        }
        check(call_v(process, smoke_tex, 0x50u, 0u) == kSOk,
              "D3D9 smoke: texture UnlockRect: S_OK");

        check(call_v(process, device, 0x164u, 0x144u) == kSOk,
              "D3D9 smoke: SetFVF(XYZRHW|DIFFUSE|TEX1)");
        check(call_v(process, device, 0x10Cu, 0u, 1u, 4u) == kSOk &&
                  call_v(process, device, 0x10Cu, 0u, 2u, 2u) == kSOk &&
                  call_v(process, device, 0x10Cu, 0u, 3u, 1u) == kSOk &&
                  call_v(process, device, 0x10Cu, 0u, 4u, 4u) == kSOk &&
                  call_v(process, device, 0x10Cu, 0u, 5u, 2u) == kSOk &&
                  call_v(process, device, 0x10Cu, 0u, 6u, 1u) == kSOk,
              "D3D9 smoke: restore stage-0 MODULATE(TEXTURE,CURRENT)");
        check(call_v(process, device, 0x104u, 0u, smoke_tex) == kSOk &&
                  call_v(process, device, 0xE4u, 27u, 0u) == kSOk &&
                  call_v(process, device, 0xE4u, 19u, 2u) == kSOk &&
                  call_v(process, device, 0xE4u, 20u, 1u) == kSOk,
              "D3D9 smoke: bind texture, disable alpha blend");
        check(call_v(process, device, 0xACu, 0u, 0u, 1u, 0xFF000000u,
                     0x3F800000u, 0u) == kSOk,
              "D3D9 smoke: Clear target black");

        const std::uint32_t vbase = sbase + 0x200u;
        auto write_vert = [&](std::uint32_t i, float x, float y,
                              float u, float v) {
            const std::uint32_t ea = vbase + i * 28u;
            wf(ea + 0u, x); wf(ea + 4u, y); wf(ea + 8u, 0.0f);
            wf(ea + 12u, 0.5f);
            (void)memory.wr32(ea + 16u, 0xFFFFFFFFu);
            wf(ea + 20u, u); wf(ea + 24u, v);
        };
        write_vert(0u, 0.0f, 0.0f, 0.0f, 0.0f);
        write_vert(1u, 4.0f, 0.0f, 1.0f, 0.0f);
        write_vert(2u, 0.0f, 4.0f, 0.0f, 1.0f);
        write_vert(3u, 4.0f, 0.0f, 1.0f, 0.0f);
        write_vert(4u, 4.0f, 4.0f, 1.0f, 1.0f);
        write_vert(5u, 0.0f, 4.0f, 0.0f, 1.0f);
        check(call_v(process, device, 0xA4u) == kSOk &&
                  call_v(process, device, 0x14Cu, 4u, 2u, vbase, 28u) == kSOk,
              "DrawPrimitiveUP(TRIANGLELIST, 2, 6 vertices): S_OK");
        check(call_v(process, device, 0x14Cu, 4u, 2u, vbase, 24u) ==
                  kInvalidCall,
              "DrawPrimitiveUP stride < FVF minimum: INVALIDCALL");
        check(call_v(process, device, 0xA8u) == kSOk,
              "EndScene after DrawPrimitiveUP: S_OK");

        const std::uint32_t bb_out = sbase + 0x180u;
        const std::uint32_t bb_lock = sbase + 0x1A0u;
        check(call_v(process, device, 0x48u, 0u, 0u, 0u, bb_out) == kSOk,
              "D3D9 smoke: GetBackBuffer: S_OK");
        const std::uint32_t smoke_bb = guest_u32(process, bb_out);
        check(call_v(process, smoke_bb, 0x34u, bb_lock, 0u, 0u) == kSOk,
              "D3D9 smoke: backbuffer LockRect: S_OK");
        const std::uint32_t bb_pitch = guest_u32(process, bb_lock);
        const std::uint32_t bb_bits = guest_u32(process, bb_lock + 4u);
        bool up_pixels_ok = true;
        for (std::uint32_t y = 0; y < 4u; ++y) {
            for (std::uint32_t x = 0; x < 4u; ++x) {
                const std::uint32_t r = 0x20u + x * 0x40u;
                const std::uint32_t g = 0x30u + y * 0x40u;
                const std::uint32_t want =
                    0x80000080u | (r << 16) | (g << 8);
                const std::uint32_t got = guest_u32(
                    process, bb_bits + y * bb_pitch + x * 4u);
                if (!near_u32(got, want, 1)) {
                    up_pixels_ok = false;
                }
            }
        }
        check(up_pixels_ok,
              "DrawPrimitiveUP modulated textured quad pixels match 4x4 texture");
        check(call_v(process, smoke_bb, 0x38u) == kSOk,
              "D3D9 smoke: backbuffer UnlockRect: S_OK");
        (void)release_any(smoke_bb);

        // Sprite::Begin(ALPHABLEND) saves/writes/restores device state and
        // End composites 4x4 texture quads through the SDL_GPU backend.
        check(call_v(process, device, 0xE4u, 27u, 0u) == kSOk &&
                  call_v(process, device, 0xE4u, 19u, 2u) == kSOk &&
                  call_v(process, device, 0xE4u, 20u, 1u) == kSOk &&
                  call_v(process, device, 0xACu, 0u, 0u, 1u, 0xFF0000FFu,
                         0x3F800000u, 0u) == kSOk,
              "D3D9 smoke: Clear target blue before sprite");
        const std::uint32_t smoke_sprite =
            win32::d3d9::create_sprite_object(*thread, device);
        check(smoke_sprite != 0u &&
                  com.iface_of(smoke_sprite) == "ID3DXSprite",
              "D3D9 smoke: create ID3DXSprite");
        const std::uint32_t rect_ea = sbase + 0x300u;
        (void)memory.wr32(rect_ea + 0u, 0u);
        (void)memory.wr32(rect_ea + 4u, 0u);
        (void)memory.wr32(rect_ea + 8u, 4u);
        (void)memory.wr32(rect_ea + 12u, 4u);
        const std::uint32_t pos_ea = sbase + 0x310u;
        wf(pos_ea + 0u, 0.0f); wf(pos_ea + 4u, 0.0f);
        wf(pos_ea + 8u, 0.0f);
        check(call_v(process, device, 0xA4u) == kSOk &&
                  call_v(process, smoke_sprite, 0x20u, 0x10u) == kSOk,
              "Sprite Begin(ALPHABLEND): S_OK");
        check(call_v(process, smoke_sprite, 0x20u, 0x10u) == kInvalidCall,
              "Sprite nested Begin: INVALIDCALL");
        check(call_v(process, device, 0xE8u, 27u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 1u &&
                  call_v(process, device, 0xE8u, 19u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 5u &&
                  call_v(process, device, 0xE8u, 20u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 6u &&
                  call_v(process, device, 0x110u, 0u, 7u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 2u &&
                  call_v(process, device, 0x110u, 0u, 1u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 3u,
              "Sprite Begin(ALPHABLEND): writes 27=1/19=5/20=6 and sampler");
        check(call_v(process, smoke_sprite, 0x24u, smoke_tex, rect_ea, 0u,
                     pos_ea, 0xFFFFFFFFu) == kSOk,
              "Sprite Draw(texture, rect, position): S_OK");
        check(call_v(process, smoke_sprite, 0x28u) == kSOk,
              "Sprite Flush: S_OK");
        check(call_v(process, device, 0xE8u, 27u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 1u,
              "Sprite Flush keeps Begin state");
        check(call_v(process, smoke_sprite, 0x2Cu) == kSOk,
              "Sprite End: S_OK");
        check(call_v(process, device, 0xA8u) == kSOk,
              "EndScene after sprite: S_OK");
        check(call_v(process, device, 0xE8u, 27u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 0u &&
                  call_v(process, device, 0xE8u, 19u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 2u &&
                  call_v(process, device, 0xE8u, 20u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 1u &&
                  call_v(process, device, 0x110u, 0u, 7u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 0u &&
                  call_v(process, device, 0x110u, 0u, 1u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 1u,
              "Sprite End restores Begin state and stage-0 sampler");
        check(call_v(process, smoke_sprite, 0x2Cu) == kSOk,
              "Sprite End on empty closed batch: idempotent S_OK");
        check(call_v(process, device, 0x48u, 0u, 0u, 0u, bb_out) == kSOk,
              "D3D9 smoke: GetBackBuffer after sprite: S_OK");
        const std::uint32_t smoke_bb2 = guest_u32(process, bb_out);
        check(call_v(process, smoke_bb2, 0x34u, bb_lock, 0u, 0u) == kSOk,
              "D3D9 smoke: backbuffer LockRect after sprite: S_OK");
        const std::uint32_t bb_pitch2 = guest_u32(process, bb_lock);
        const std::uint32_t bb_bits2 = guest_u32(process, bb_lock + 4u);
        {
            const std::uint32_t got =
                guest_u32(process, bb_bits2 + 0u * bb_pitch2 + 0u * 4u);
            const std::uint32_t want =
                (16u << 16) | (24u << 8) | 191u |
                (191u << 24);
            check(near_u32(got, want, 3),
                  "Sprite Draw alpha-blended texture pixel matches source x color + dst");
        }
        check(call_v(process, smoke_bb2, 0x38u) == kSOk,
              "D3D9 smoke: backbuffer UnlockRect after sprite: S_OK");
        (void)release_any(smoke_bb2);
        check(release_any(smoke_sprite) == 0u &&
                  !com.find(smoke_sprite),
              "D3D9 smoke: sprite released at zero");

        // State block: CreateStateBlock captures on construction; Apply
        // writes back bindings/scalars; Capture re-arms the snapshot.
        const std::uint32_t sb_out = sbase + 0x180u;
        check(call_v(process, device, 0xECu, 1u, sb_out) == kSOk,
              "CreateStateBlock(D3DSBT_ALL): S_OK");
        const std::uint32_t smoke_sb = guest_u32(process, sb_out);
        check(smoke_sb != 0u &&
                  com.iface_of(smoke_sb) == "IDirect3DStateBlock9",
              "CreateStateBlock returns IDirect3DStateBlock9");
        check(call_v(process, device, 0xE4u, 19u, 4u) == kSOk &&
                  call_v(process, device, 0xE4u, 20u, 4u) == kSOk &&
                  call_v(process, device, 0x164u, 0x112u) == kSOk &&
                  call_v(process, device, 0x104u, 0u, 0u) == kSOk,
              "D3D9 smoke: mutate render state/FVF/texture after capture");
        check(call_v(process, smoke_sb, 0x14u) == kSOk,
              "StateBlock Apply: S_OK");
        check(call_v(process, device, 0xE8u, 19u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 2u &&
                  call_v(process, device, 0xE8u, 20u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 1u &&
                  call_v(process, device, 0x168u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 0x144u &&
                  call_v(process, device, 0x100u, 0u, sbase + 0x10u) == kSOk &&
                  guest_u32(process, sbase + 0x10u) == smoke_tex,
              "StateBlock Apply restores render states, FVF and texture binding");
        (void)release_any(guest_u32(process, sbase + 0x10u));
        check(call_v(process, device, 0xE4u, 19u, 7u) == kSOk &&
                  call_v(process, smoke_sb, 0x10u) == kSOk &&
                  call_v(process, device, 0xE4u, 19u, 3u) == kSOk &&
                  call_v(process, smoke_sb, 0x14u) == kSOk &&
                  call_v(process, device, 0xE8u, 19u, sbase) == kSOk &&
                  guest_u32(process, sbase) == 7u,
              "StateBlock Capture/Apply roundtrip after recapture");
        check(call_v(process, smoke_sb, 0x0Cu, sbase + 0x10u) == kSOk &&
                  guest_u32(process, sbase + 0x10u) == device,
              "StateBlock GetDevice returns the device object");
        check(release_any(smoke_sb) == 0u && !com.find(smoke_sb),
              "D3D9 smoke: state block released at zero");

        // VertexDeclaration roundtrip (element table + bind + GetDeclaration).
        const std::uint32_t elem_ea = sbase + 0x340u;
        const std::uint32_t decl_out = sbase + 0x380u;
        auto write_elem = [&](std::uint32_t i, std::uint16_t stream,
                              std::uint16_t offset, std::uint8_t type,
                              std::uint8_t usage, std::uint8_t usage_index) {
            const std::uint32_t ea = elem_ea + i * 8u;
            (void)memory.wr16(ea + 0u, stream);
            (void)memory.wr16(ea + 2u, offset);
            (void)memory.wr8(ea + 4u, type);
            (void)memory.wr8(ea + 5u, 0u);
            (void)memory.wr8(ea + 6u, usage);
            (void)memory.wr8(ea + 7u, usage_index);
        };
        write_elem(0u, 0u, 0u, 2u, 0u, 0u);  // stream0 POSITION FLOAT3
        write_elem(1u, 1u, 0u, 1u, 5u, 0u);  // stream1 TEXCOORD0 FLOAT2
        write_elem(2u, 0x00FFu, 0u, 0u, 0u, 0u);  // D3DDECL_END
        check(call_v(process, device, 0x158u, elem_ea, decl_out) == kSOk,
              "CreateVertexDeclaration: S_OK");
        const std::uint32_t smoke_decl = guest_u32(process, decl_out);
        check(smoke_decl != 0u &&
                  com.iface_of(smoke_decl) == "IDirect3DVertexDeclaration9",
              "CreateVertexDeclaration returns IDirect3DVertexDeclaration9");
        const std::uint32_t decl_copy = sbase + 0x3A0u;
        for (std::uint32_t i = 0; i < 24u; ++i) {
            (void)memory.wr8(decl_copy + i, 0u);
        }
        check(call_v(process, smoke_decl, 0x10u, decl_copy) == kSOk &&
                  guest_u32(process, decl_copy + 0u) == 0u &&
                  memory.rd8(decl_copy + 8u).has_value() &&
                  *memory.rd8(decl_copy + 8u) == 1u &&
                  memory.rd8(decl_copy + 12u).has_value() &&
                  *memory.rd8(decl_copy + 12u) == 1u &&
                  memory.rd8(decl_copy + 14u).has_value() &&
                  *memory.rd8(decl_copy + 14u) == 5u &&
                  memory.rd8(decl_copy + 16u).has_value() &&
                  *memory.rd8(decl_copy + 16u) == 0xFFu,
              "VertexDeclaration GetDeclaration copies the 24-byte element table");
        check(call_v(process, device, 0x15Cu, smoke_decl) == kSOk &&
                  call_v(process, device, 0x160u, decl_out) == kSOk &&
                  guest_u32(process, decl_out) == smoke_decl,
              "Set/GetVertexDeclaration roundtrip");
        (void)release_any(guest_u32(process, decl_out));
        check(call_v(process, device, 0x15Cu, 0u) == kSOk &&
                  call_v(process, device, 0x160u, decl_out) == kSOk &&
                  guest_u32(process, decl_out) == 0u,
              "SetVertexDeclaration(NULL) clears binding");
        check(release_any(smoke_decl) == 0u && !com.find(smoke_decl),
              "D3D9 smoke: vertex declaration released at zero");

        check(call_v(process, device, 0x104u, 0u, 0u) == kSOk,
              "D3D9 smoke: unbind texture before release");
        check(release_any(smoke_tex) == 0u && !com.find(smoke_tex),
              "D3D9 smoke: texture released at zero");
    }

    const std::uint32_t draw_primitive_token =
        vtable_token(process, device, 0x1D8u);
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
                      "method=unsupported+0x1D8",
                      "offset=0x1D8"});
    check_death_case(argv[0], "frame_null_root", 0u,
                     {"d3dx9_43!D3DXFrameFind", "pFrameRoot is NULL"});
    check_death_case(argv[0], "frame_bad_root", 0u,
                     {"d3dx9_43!D3DXFrameFind",
                      "pFrameRoot is not readable for 0x50 bytes"});
    check_death_case(argv[0], "frame_null_name", 0u,
                     {"d3dx9_43!D3DXFrameFind", "pName is NULL/unreadable"});
    check_death_case(argv[0], "frame_empty_name", 0u,
                     {"d3dx9_43!D3DXFrameFind", "pName is the empty string"});
    check_death_case(argv[0], "frame_child_cycle", 0u,
                     {"d3dx9_43!D3DXFrameFind",
                      "exceeds depth limit 64"});
    check_death_case(argv[0], "frame_sibling_cycle", 0u,
                     {"d3dx9_43!D3DXFrameFind",
                      "exceeded visited-node limit 100000"});

    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine d3d9 COM guard: all checks passed\n");
    return 0;
}
