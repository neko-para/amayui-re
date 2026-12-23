// age-engine Win32 semantic layer: D3DX9 Batch 2c effect state.
//
// Implements:
//   D3DXCreateEffectFromResourceA (9 parameters) -> headless ID3DXEffect COM
//   object (79-slot SDK vtable; the slots below are the core state machine,
//   every other slot stays an auto-generated loud trap).
//
// The effect resource is read from the mapped guest PE image at
// layout::kImageBase via runtime/pe_resource (RT_RCDATA, numeric id or ANSI
// name).  No shader compiler or GPU pipeline exists on this line: resource
// bytes are validated as a present RT_RCDATA blob and their identity/size is
// recorded in the guest-visible state block, but the FX text is not compiled
// and no draw is submitted.  Parameters/values are a small deterministic
// guest-memory name/blob table so Set*/GetValue round-trips are observable.
//
// D3DXHANDLE is an LPCSTR in the DirectX 9 D3DX API (callers routinely pass
// string literals directly to SetMatrix/SetFloat); GetTechniqueByName and
// GetParameterByName therefore return the caller's valid NUL-terminated name
// EA.  Names are capped at 255 bytes and must be readable guest memory.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/address_layout.h"
#include "runtime/com.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/pe_resource.h"
#include "win32_com_thunks.hpp"
#include "win32_shims.hpp"

namespace age::runtime::win32::d3dx9_43 {
namespace {

constexpr std::uint32_t kSOk = 0u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kFail = 0x80004005u;
constexpr std::uint32_t kOutOfMemory = 0x8007000Eu;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kD3dxErrInvalidData = 0x88760B59u;

constexpr std::uint16_t kRtRcData = 10u;
constexpr std::uint32_t kEffectMagic = 0x31465845u;  // 'EXF1'
constexpr std::uint32_t kNameBytes = 256u;
constexpr std::uint32_t kParamCountMax = 16u;
constexpr std::uint32_t kParamValueMax = 256u;
constexpr std::uint32_t kCreatorBytes = 32u;
constexpr std::uint32_t kMaxEffectResourceBytes = 16u * 1024u * 1024u;

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
// IID_ID3DXEffect for D3DX_SDK_VERSION >= 28 (f6ceb4b3-4e4c-40dd-b883-8d8de5ea0cd5).
constexpr std::uint8_t kIidID3DXEffect[16] = {
    0xB3, 0xB4, 0xCE, 0xF6, 0x4C, 0x4E, 0xDD, 0x40,
    0xB8, 0x83, 0x8D, 0x8D, 0xE5, 0xEA, 0x0C, 0xD5};

struct EffectParam {
    char name[kNameBytes];
    std::uint32_t size;
    std::uint32_t reserved;
    std::uint8_t value[kParamValueMax];
};

struct EffectState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t device;
    std::uint32_t flags;
    std::uint32_t resource_id;
    std::uint32_t resource_size;
    std::uint32_t resource_named;
    std::uint32_t current_technique;
    std::uint32_t began;
    std::uint32_t pass_active;
    std::uint32_t begin_count;
    std::uint32_t begin_pass_count;
    std::uint32_t commit_count;
    std::uint32_t end_pass_count;
    std::uint32_t end_count;
    std::uint32_t lost_count;
    std::uint32_t reset_count;
    std::uint32_t param_count;
    char technique_name[kNameBytes];
    char creator[kCreatorBytes];
    EffectParam params[kParamCountMax];
};

[[noreturn]] void effect_abort(const char* method, const char* what,
                               std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: d3dx9_43!%s: %s (0x%08X)\n", method,
                 what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

void warn_message(const char* method, const char* what) {
    std::fprintf(stderr, "age-engine win32 shim: d3dx9_43!%s: %s\n", method,
                 what);
    std::fflush(stderr);
}

bool commit_guest(ThreadCtx& thread, std::uint32_t ea, std::uint32_t bytes) {
    if (thread.process == nullptr || ea == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    const std::uint32_t page_base = ea & ~4095u;
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + 4095u) & ~static_cast<std::uint64_t>(4095u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base,
               MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

std::uint32_t alloc_guest_block(ThreadCtx& thread, std::uint32_t bytes) {
    if (thread.process == nullptr || bytes == 0u) return 0u;
    auto& heap = thread.process->heap();
    const std::uint32_t ea = heap.allocate(bytes, 16u);
    if (ea == 0u) return 0u;
    if (!commit_guest(thread, ea, bytes)) {
        (void)heap.release(ea);
        return 0u;
    }
    std::memset(thread.process->memory().base() + ea, 0, bytes);
    return ea;
}

bool iids_equal(const std::uint8_t got[16], const std::uint8_t want[16]) {
    return std::memcmp(got, want, 16u) == 0;
}

bool read_guest_bytes(ThreadCtx& thread, std::uint32_t ea, void* out,
                      std::uint32_t size) {
    if (thread.process == nullptr || out == nullptr) return false;
    if (ea == 0u && size != 0u) return false;
    if (static_cast<std::uint64_t>(ea) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    const auto& memory = thread.process->memory();
    auto* dst = static_cast<std::uint8_t*>(out);
    for (std::uint32_t i = 0; i < size; ++i) {
        const auto byte = memory.rd8(ea + i);
        if (!byte.has_value()) return false;
        dst[i] = *byte;
    }
    return true;
}

bool write_guest_bytes(ThreadCtx& thread, std::uint32_t ea, const void* in,
                       std::uint32_t size) {
    if (thread.process == nullptr || (ea == 0u && size != 0u)) return false;
    if (static_cast<std::uint64_t>(ea) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    const auto* src = static_cast<const std::uint8_t*>(in);
    for (std::uint32_t i = 0; i < size; ++i) {
        if (!memory.wr8(ea + i, src[i])) return false;
    }
    return true;
}

bool read_guest_u32(ThreadCtx& thread, std::uint32_t ea, std::uint32_t* out) {
    if (thread.process == nullptr || out == nullptr) return false;
    const auto value = thread.process->memory().rd32(ea);
    if (!value.has_value()) return false;
    *out = *value;
    return true;
}

// Reads a NUL-terminated ANSI name of at most kNameBytes-1 bytes into `out`.
// Returns false for NULL/unreadable/overlong/empty names.
bool read_guest_name(ThreadCtx& thread, std::uint32_t ea, char* out) {
    if (thread.process == nullptr || ea == 0u || out == nullptr) return false;
    const auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < kNameBytes; ++i) {
        const std::uint64_t at = static_cast<std::uint64_t>(ea) + i;
        if (at > 0xFFFFFFFFull) return false;
        const auto byte = memory.rd8(static_cast<std::uint32_t>(at));
        if (!byte.has_value()) return false;
        out[i] = static_cast<char>(*byte);
        if (*byte == 0u) return i != 0u;
    }
    return false;
}

EffectState* effect_state_of(ThreadCtx& thread, std::uint32_t self,
                             const char* method) {
    if (thread.process == nullptr) {
        effect_abort(method, "process state is null", self);
    }
    auto& com = thread.process->com();
    if (!com.is_interface(self, "ID3DXEffect")) {
        effect_abort(method, "this is not a live ID3DXEffect object", self);
    }
    const std::uint32_t state_ea = com.user_of(self);
    if (state_ea == 0u) {
        effect_abort(method, "ID3DXEffect object has no state block", self);
    }
    auto* state = reinterpret_cast<EffectState*>(
        thread.process->memory().base() + state_ea);
    if (state->magic != kEffectMagic) {
        effect_abort(method, "ID3DXEffect state magic is invalid", state_ea);
    }
    return state;
}

std::uint32_t effect_state_ea(ThreadCtx& thread, std::uint32_t self,
                              const char* method) {
    if (thread.process == nullptr) {
        effect_abort(method, "process state is null", self);
    }
    auto& com = thread.process->com();
    if (!com.is_interface(self, "ID3DXEffect")) {
        effect_abort(method, "this is not a live ID3DXEffect object", self);
    }
    const std::uint32_t state_ea = com.user_of(self);
    if (state_ea == 0u) {
        effect_abort(method, "ID3DXEffect object has no state block", self);
    }
    return state_ea;
}

EffectParam* find_param(EffectState* state, const char* name) {
    for (std::uint32_t i = 0; i < state->param_count && i < kParamCountMax;
         ++i) {
        if (std::strcmp(state->params[i].name, name) == 0) {
            return &state->params[i];
        }
    }
    return nullptr;
}

EffectParam* ensure_param(EffectState* state, const char* name) {
    EffectParam* existing = find_param(state, name);
    if (existing != nullptr) return existing;
    if (state->param_count >= kParamCountMax) return nullptr;
    EffectParam* param = &state->params[state->param_count++];
    std::memset(param, 0, sizeof(*param));
    std::strncpy(param->name, name, kNameBytes - 1u);
    param->name[kNameBytes - 1u] = '\0';
    return param;
}

std::uint32_t store_param_blob(ThreadCtx& thread, std::uint32_t self,
                               const char* method, std::uint32_t name_ea,
                               const std::uint8_t* bytes,
                               std::uint32_t byte_count) {
    EffectState* state = effect_state_of(thread, self, method);
    char name[kNameBytes];
    if (!read_guest_name(thread, name_ea, name)) return kInvalidCall;
    if (byte_count > kParamValueMax) return kInvalidCall;
    EffectParam* param = ensure_param(state, name);
    if (param == nullptr) return kOutOfMemory;
    std::memset(param->value, 0, sizeof(param->value));
    if (byte_count != 0u) std::memcpy(param->value, bytes, byte_count);
    param->size = byte_count;
    return kSOk;
}

std::uint32_t store_param_u32(ThreadCtx& thread, std::uint32_t self,
                              const char* method, std::uint32_t name_ea,
                              std::uint32_t bits) {
    return store_param_blob(thread, self, method, name_ea,
                            reinterpret_cast<const std::uint8_t*>(&bits), 4u);
}

bool add_object_ref_to_out(ThreadCtx& thread, std::uint32_t out_ea,
                           std::uint32_t obj) {
    auto& memory = thread.process->memory();
    if (out_ea == 0u || !memory.wr32(out_ea, 0u)) return false;
    if (obj == 0u) return true;
    auto& com = thread.process->com();
    if (!com.find(obj)) return false;
    if (com.add_ref(thread, obj) == 0u) return false;
    if (!memory.wr32(out_ea, obj)) {
        (void)com.release(thread, obj);
        return false;
    }
    return true;
}

void destroy_effect_state(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    auto* state = reinterpret_cast<EffectState*>(
        thread.process->memory().base() + state_ea);
    if (state->magic != kEffectMagic) return;
    state->magic = 0u;
    (void)thread.process->heap().release(state_ea);
}

}  // namespace

// ---------------------------------------------------------------------------
// ID3DXEffect COM methods (slot offsets per SDK d3dx9effect.h, 79 slots)
// ---------------------------------------------------------------------------

std::uint32_t com_ID3DXEffect_QueryInterface(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t riid,
                                             std::uint32_t ppv) {
    (void)effect_state_of(thread, self, "ID3DXEffect::QueryInterface");
    auto& memory = thread.process->memory();
    if (ppv == 0u || !memory.wr32(ppv, 0u)) return kInvalidArg;
    if (riid == 0u) return kInvalidArg;
    std::uint8_t got[16] = {};
    if (!read_guest_bytes(thread, riid, got, 16u)) return kInvalidArg;
    if (!iids_equal(got, kIidUnknown) && !iids_equal(got, kIidID3DXEffect)) {
        return kNoInterface;
    }
    auto& com = thread.process->com();
    if (com.add_ref(thread, self) == 0u) {
        effect_abort("ID3DXEffect::QueryInterface",
                     "invalid this during QueryInterface", self);
    }
    if (!memory.wr32(ppv, self)) {
        (void)com.release(thread, self);
        return kInvalidArg;
    }
    return kSOk;
}

std::uint32_t com_ID3DXEffect_GetDesc(ThreadCtx& thread, std::uint32_t self,
                                      std::uint32_t desc_ea) {
    EffectState* state = effect_state_of(thread, self, "ID3DXEffect::GetDesc");
    auto& memory = thread.process->memory();
    if (!memory.range_writable(desc_ea, 16u)) return kInvalidCall;
    const std::uint32_t state_ea =
        effect_state_ea(thread, self, "ID3DXEffect::GetDesc");
    const std::uint32_t creator_ea = static_cast<std::uint32_t>(
        state_ea + offsetof(EffectState, creator));
    (void)memory.wr32(desc_ea + 0u, creator_ea);
    (void)memory.wr32(desc_ea + 4u, state->param_count);
    (void)memory.wr32(desc_ea + 8u, state->current_technique != 0u ? 1u : 0u);
    (void)memory.wr32(desc_ea + 12u, 0u);
    return kSOk;
}

std::uint32_t com_ID3DXEffect_GetParameterByName(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t parameter,
                                                  std::uint32_t name_ea) {
    (void)parameter;
    (void)effect_state_of(thread, self,
                          "ID3DXEffect::GetParameterByName");
    char name[kNameBytes];
    if (!read_guest_name(thread, name_ea, name)) return 0u;
    return name_ea;
}

std::uint32_t com_ID3DXEffect_GetTechniqueByName(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t name_ea) {
    (void)effect_state_of(thread, self, "ID3DXEffect::GetTechniqueByName");
    char name[kNameBytes];
    if (!read_guest_name(thread, name_ea, name)) return 0u;
    return name_ea;
}

std::uint32_t com_ID3DXEffect_SetValue(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t parameter,
                                       std::uint32_t data_ea,
                                       std::uint32_t bytes) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::SetValue");
    char name[kNameBytes];
    if (!read_guest_name(thread, parameter, name)) return kInvalidCall;
    if (bytes > kParamValueMax) return kInvalidCall;
    std::uint8_t data[kParamValueMax] = {};
    if (bytes != 0u && !read_guest_bytes(thread, data_ea, data, bytes)) {
        return kInvalidCall;
    }
    EffectParam* param = ensure_param(state, name);
    if (param == nullptr) return kOutOfMemory;
    std::memset(param->value, 0, sizeof(param->value));
    if (bytes != 0u) std::memcpy(param->value, data, bytes);
    param->size = bytes;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_GetValue(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t parameter,
                                       std::uint32_t data_ea,
                                       std::uint32_t bytes) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::GetValue");
    char name[kNameBytes];
    if (!read_guest_name(thread, parameter, name)) return kInvalidCall;
    EffectParam* param = find_param(state, name);
    if (param == nullptr) return kD3dxErrInvalidData;
    if (bytes > param->size) return kInvalidCall;
    if (!thread.process->memory().range_writable(data_ea, bytes)) {
        return kInvalidCall;
    }
    if (bytes != 0u &&
        !write_guest_bytes(thread, data_ea, param->value, bytes)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_ID3DXEffect_SetBool(ThreadCtx& thread, std::uint32_t self,
                                      std::uint32_t parameter,
                                      std::uint32_t b) {
    return store_param_u32(thread, self, "ID3DXEffect::SetBool", parameter,
                           b != 0u ? 1u : 0u);
}

std::uint32_t com_ID3DXEffect_SetInt(ThreadCtx& thread, std::uint32_t self,
                                     std::uint32_t parameter,
                                     std::uint32_t n) {
    return store_param_u32(thread, self, "ID3DXEffect::SetInt", parameter, n);
}

std::uint32_t com_ID3DXEffect_SetFloat(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t parameter,
                                       std::uint32_t bits) {
    return store_param_u32(thread, self, "ID3DXEffect::SetFloat", parameter,
                           bits);
}

std::uint32_t com_ID3DXEffect_SetVector(ThreadCtx& thread,
                                        std::uint32_t self,
                                        std::uint32_t parameter,
                                        std::uint32_t vector_ea) {
    std::uint8_t bytes[16];
    if (!read_guest_bytes(thread, vector_ea, bytes, 16u)) return kInvalidCall;
    return store_param_blob(thread, self, "ID3DXEffect::SetVector",
                            parameter, bytes, 16u);
}

std::uint32_t com_ID3DXEffect_SetMatrix(ThreadCtx& thread,
                                        std::uint32_t self,
                                        std::uint32_t parameter,
                                        std::uint32_t matrix_ea) {
    std::uint8_t bytes[64];
    if (!read_guest_bytes(thread, matrix_ea, bytes, 64u)) return kInvalidCall;
    return store_param_blob(thread, self, "ID3DXEffect::SetMatrix",
                            parameter, bytes, 64u);
}

std::uint32_t com_ID3DXEffect_SetTexture(ThreadCtx& thread,
                                         std::uint32_t self,
                                         std::uint32_t parameter,
                                         std::uint32_t texture) {
    // The state records the EA only (no AddRef), matching
    // IDirect3DDevice9::SetTexture and the lift effect state: the caller owns
    // the texture and must keep it alive while the effect references it.
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::SetTexture");
    if (texture != 0u &&
        !thread.process->com().is_interface(texture, "IDirect3DTexture9")) {
        return kInvalidCall;
    }
    char name[kNameBytes];
    if (!read_guest_name(thread, parameter, name)) return kInvalidCall;
    EffectParam* param = ensure_param(state, name);
    if (param == nullptr) return kOutOfMemory;
    std::memset(param->value, 0, sizeof(param->value));
    std::memcpy(param->value, &texture, 4u);
    param->size = 4u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_SetTechnique(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t technique) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::SetTechnique");
    if (technique == 0u) {
        state->current_technique = 0u;
        state->technique_name[0] = '\0';
        return kSOk;
    }
    char name[kNameBytes];
    if (!read_guest_name(thread, technique, name)) return kInvalidCall;
    state->current_technique = technique;
    std::strncpy(state->technique_name, name, kNameBytes - 1u);
    state->technique_name[kNameBytes - 1u] = '\0';
    return kSOk;
}

std::uint32_t com_ID3DXEffect_GetCurrentTechnique(ThreadCtx& thread,
                                                  std::uint32_t self) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::GetCurrentTechnique");
    return state->current_technique;
}

std::uint32_t com_ID3DXEffect_ValidateTechnique(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t technique) {
    (void)effect_state_of(thread, self, "ID3DXEffect::ValidateTechnique");
    char name[kNameBytes];
    if (!read_guest_name(thread, technique, name)) return kInvalidCall;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_Begin(ThreadCtx& thread, std::uint32_t self,
                                    std::uint32_t passes_ea,
                                    std::uint32_t flags) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::Begin");
    (void)flags;
    if (passes_ea == 0u ||
        !thread.process->memory().wr32(passes_ea, 0u)) {
        return kInvalidCall;
    }
    if (state->began != 0u) return kInvalidCall;
    if (!thread.process->memory().wr32(passes_ea, 1u)) return kInvalidCall;
    state->began = 1u;
    state->pass_active = 0u;
    state->begin_count += 1u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_BeginPass(ThreadCtx& thread,
                                        std::uint32_t self,
                                        std::uint32_t pass) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::BeginPass");
    if (state->began == 0u || state->pass_active != 0u || pass != 0u) {
        return kInvalidCall;
    }
    state->pass_active = 1u;
    state->begin_pass_count += 1u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_CommitChanges(ThreadCtx& thread,
                                            std::uint32_t self) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::CommitChanges");
    state->commit_count += 1u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_EndPass(ThreadCtx& thread, std::uint32_t self) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::EndPass");
    if (state->began == 0u || state->pass_active == 0u) return kInvalidCall;
    state->pass_active = 0u;
    state->end_pass_count += 1u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_End(ThreadCtx& thread, std::uint32_t self) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::End");
    if (state->began == 0u || state->pass_active != 0u) return kInvalidCall;
    state->began = 0u;
    state->end_count += 1u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_GetDevice(ThreadCtx& thread,
                                        std::uint32_t self,
                                        std::uint32_t out_ea) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::GetDevice");
    if (!add_object_ref_to_out(thread, out_ea, state->device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_ID3DXEffect_OnLostDevice(ThreadCtx& thread,
                                           std::uint32_t self) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::OnLostDevice");
    state->lost_count += 1u;
    return kSOk;
}

std::uint32_t com_ID3DXEffect_OnResetDevice(ThreadCtx& thread,
                                            std::uint32_t self) {
    EffectState* state =
        effect_state_of(thread, self, "ID3DXEffect::OnResetDevice");
    state->reset_count += 1u;
    return kSOk;
}

// ---------------------------------------------------------------------------
// D3DXCreateEffectFromResourceA
// ---------------------------------------------------------------------------

std::uint32_t D3DXCreateEffectFromResourceA(
    ThreadCtx& thread, std::uint32_t pDevice, std::uint32_t hSrcModule,
    std::uint32_t pSrcResource, std::uint32_t pDefines,
    std::uint32_t pInclude, std::uint32_t Flags, std::uint32_t pPool,
    std::uint32_t ppEffect, std::uint32_t ppCompilationErrors) {
    if (thread.process == nullptr) return kFail;
    auto& memory = thread.process->memory();
    if (ppEffect == 0u || !memory.wr32(ppEffect, 0u)) return kInvalidCall;
    if (pDevice == 0u ||
        !thread.process->com().is_interface(pDevice, "IDirect3DDevice9")) {
        return kInvalidCall;
    }
    if (hSrcModule != 0u && hSrcModule != layout::kImageBase) {
        warn_message("D3DXCreateEffectFromResourceA",
                     "hSrcModule is neither NULL nor the main image base");
        return kInvalidCall;
    }
    if (pDefines != 0u || pInclude != 0u) {
        effect_abort("D3DXCreateEffectFromResourceA",
                     "pDefines/pInclude non-NULL is unsupported (no macro/include expansion)",
                     pDefines != 0u ? pDefines : pInclude);
    }
    if (pPool != 0u) {
        effect_abort("D3DXCreateEffectFromResourceA",
                     "pPool non-NULL is unsupported (no effect pool object)",
                     pPool);
    }
    if (ppCompilationErrors != 0u &&
        !memory.wr32(ppCompilationErrors, 0u)) {
        return kInvalidCall;
    }
    if (pSrcResource == 0u) {
        warn_message("D3DXCreateEffectFromResourceA",
                     "pSrcResource is MAKEINTRESOURCE(0)");
        return kInvalidCall;
    }

    const bool by_name = (pSrcResource >> 16) != 0u;
    std::string wanted_name;
    std::uint32_t numeric_id = 0u;
    if (by_name) {
        char raw_name[kNameBytes];
        if (!read_guest_name(thread, pSrcResource, raw_name)) {
            warn_message("D3DXCreateEffectFromResourceA",
                         "pSrcResource name pointer is NULL/unreadable/overlong");
            return kInvalidCall;
        }
        wanted_name.assign(raw_name);
    } else {
        numeric_id = pSrcResource & 0xFFFFu;
        if (numeric_id == 0u) {
            warn_message("D3DXCreateEffectFromResourceA",
                         "pSrcResource numeric id 0");
            return kInvalidCall;
        }
    }

    ::age::runtime::PeResourceData resource;
    std::string resource_error;
    if (!::age::runtime::read_mapped_pe_resource(
            *thread.process, layout::kImageBase, kRtRcData, numeric_id,
            by_name ? wanted_name.c_str() : nullptr, &resource,
            &resource_error)) {
        std::fprintf(stderr,
                     "age-engine win32 shim: d3dx9_43!D3DXCreateEffectFromResourceA: "
                     "RT_RCDATA lookup failed (%s)\n",
                     resource_error.c_str());
        std::fflush(stderr);
        return kFail;
    }
    if (resource.bytes.size() > kMaxEffectResourceBytes) {
        warn_message("D3DXCreateEffectFromResourceA",
                     "RT_RCDATA resource exceeds the 16 MiB headless cap");
        return kFail;
    }

    const std::uint32_t state_ea = alloc_guest_block(thread, sizeof(EffectState));
    if (state_ea == 0u) return kOutOfMemory;
    auto* state = reinterpret_cast<EffectState*>(memory.base() + state_ea);
    state->magic = kEffectMagic;
    state->device = pDevice;
    state->flags = Flags;
    state->resource_id = by_name ? 0u : numeric_id;
    state->resource_size = static_cast<std::uint32_t>(resource.bytes.size());
    state->resource_named = by_name ? 1u : 0u;
    std::strncpy(state->creator, "age-engine headless effect",
                 kCreatorBytes - 1u);
    state->creator[kCreatorBytes - 1u] = '\0';
    state->technique_name[0] = '\0';

    const ComVtableSpec* spec = ::age::generated::com::find_com_vtable("ID3DXEffect");
    if (spec == nullptr) {
        destroy_effect_state(thread, state_ea);
        return kFail;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroy_effect_state);
    if (obj == 0u) {
        destroy_effect_state(thread, state_ea);
        return kFail;
    }
    state->object = obj;
    if (!memory.wr32(ppEffect, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

}  // namespace age::runtime::win32::d3dx9_43
