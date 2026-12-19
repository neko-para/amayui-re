#pragma once

// Module 05 (stack/threads/TLS): fixed EBP FramePlan, pure build-time data
// contract (design 05 §3.4.1; design-05-frameplan §3.2/§3.3, slice
// 05-FramePlan-1).
//
// This slice is DATA ONLY and builders are pure functions. It describes the
// physical layout and stability requirements of one emitted function's fixed
// EBP frame: the extent envelope, the stable frame-handle geometry, the
// materialized slots/ranges and the argument-materialization capability.
//
// It deliberately carries NO 03 data (no SSA values, C++ types, register
// allocation, control flow or flags), no 06 EH keep/drop decisions and no 11
// GS-cookie semantics: access/materialize requests are caller-supplied and
// the builder only checks physical extent/coverage. The frame handle itself
// has no concrete value in the plan: `FrameHandle` is a per-call 32-bit guest
// EA produced at runtime by host FrameAnchor; the plan only carries the
// geometry recipe (`handle_offset`, etc.).
//
// `materialized` contains only physically materialized slots/ranges
// (`Materialized` / `ArgMaterialized`); SSA remains a 03-internal decision.
// The stack mode is fixed to FixedEbpHostStackInArena (host C++ stack on the
// arena stack). Dynamic alloca, fuzzy-sp, ESP-relative accesses and thread
// stacks are not supported and fail closed. Runtime helpers
// (`frame_base` / `frame_materialize_arg`) are NOT declared or implemented in
// this slice; they belong to age_engine_core in a later slice.
//
// build_fixed_frame_plan rules (design §3.3):
//   1. function_ea != 0; stack_mode == FixedEbpHostStackInArena;
//      required_align must be a power of two, and this slice supports at most
//      16 (values below 16 are raised to 16; other values fail closed).
//   2. has_dynamic_alloca / has_fuzzy_sp -> UnsupportedDynamicStack; any
//      EspRelative access -> EspRelativeAccessUnsupported.
//   3. Initial extent: lo = -declared_stack_bytes, hi = 0 (i32 bounds).
//   4. Every access: span_bytes > 0 and [low_disp, low_disp+span) must fit in
//      i32; the range expands the extent. An EspCapture access also requires
//      esp_value_known and its esp_value_disp must fall in the final extent;
//      two EspCapture facts for the same low_disp with different values fail.
//   5. Every materialize request: size_bytes > 0 and fits in i32; expands the
//      extent. Exact duplicate slots are deduplicated; overlapping different
//      slots fail with SlotOverlap.
//   6. Final extent is aligned outward to 16; lo <= 0 <= hi; lo == hi is
//      EmptyExtent; handle_offset = -lo, host_frame_bytes = hi - lo (both
//      must fit their field types).
//   7. Coverage: AddressFormed needs its low_disp in a materialized span;
//      EspCapture needs its low_disp in a materialized span whose purpose is
//      EspCapture; span_is_envelope needs its full span covered by the union
//      of materialized spans.
//   8. On success `materialized` is sorted by (ebp_disp, size_bytes), every
//      slot lies in [extent.lo, extent.hi), `*out` is replaced as a whole and
//      `*error` is cleared. On failure `*out` is left completely untouched
//      and `*error` is set to a named kind (when non-null). The builder is
//      deterministic and idempotent and never modifies its inputs.
//
// This header includes only age/contracts/types.h and the standard library.

#include <cstdint>
#include <span>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::threads {

// Runtime guest-domain 32-bit handle. No concrete handle value is stored in a
// FramePlan; this alias documents the runtime type.
using FrameHandle = std::uint32_t;

// EBP-relative signed byte offset.
using FrameOffset = std::int32_t;

enum class FrameStackMode : u8 {
    // Main scheme: the host C++ stack is on the arena stack; the frame handle
    // is the guest EA of the host stack storage anchor.
    FixedEbpHostStackInArena,
};

enum class FrameSlotKind : u8 {
    Materialized,     // stable guest memory / address for a fixed frame slot
    ArgMaterialized,  // 02 argument materialized into a frame slot by 05
    // No Ssa: SSA is a 03-internal decision.
};

enum class FrameSlotPurpose : u8 {
    AddressTakenLocal,  // LEA / address-taken local
    IndexedFrameRange,  // indexed/dynamic frame range (proven envelope)
    StackArgument,      // argument materialization slot
    GsCookie,           // GS cookie slot (semantics/route belong to 11)
    EhState,            // EH state slot (keep/drop belongs to 06)
    EhRegistration,     // EH registration/node slot (keep/drop belongs to 06)
    EspCapture,         // target of `mov [ebp+disp], esp`
    EhFrameBlob,        // other EH frame object/structure
    Other,
};

struct FrameSlot {
    FrameOffset ebp_disp = 0;  // low byte of the slot/range, EBP-relative
    u32 size_bytes = 0;        // > 0; [ebp_disp, ebp_disp + size_bytes)
    FrameSlotKind kind = FrameSlotKind::Materialized;
    FrameSlotPurpose purpose = FrameSlotPurpose::Other;

    friend bool operator==(const FrameSlot&, const FrameSlot&) = default;
};

struct FrameExtent {
    FrameOffset lo = 0;  // inclusive; aligned outward; <= 0
    FrameOffset hi = 0;  // exclusive; aligned outward; >= 0
};

struct FramePlan {
    guest_ea function_ea = 0;  // identity/diagnostic, not guest-visible state
    FrameStackMode stack_mode = FrameStackMode::FixedEbpHostStackInArena;

    // Envelope of all emitted frame accesses + declared stack allocation +
    // materialized slots/ranges.
    FrameExtent extent{};
    u32 align = 16;  // max(guest requirement, host ABI 16); fixed at 16 here
    FrameOffset handle_offset = 0;  // == -extent.lo; fh = storage_guest + this
    u32 host_frame_bytes = 0;       // == extent.hi - extent.lo

    // Sorted by ebp_disp ascending; spans never overlap.
    std::vector<FrameSlot> materialized;
};

enum class FrameAccessKind : u8 {
    Read,             // read [ebp+low_disp, +span)
    Write,            // write
    ReadModifyWrite,  // read-modify-write
    AddressFormed,    // lea/take-address; no memory access but address formed
    EspCapture,       // mov [ebp+low_disp], esp; low_disp is the slot
    EspRelative,      // [esp+...] access; explicitly rejected in this slice
};

struct FrameAccessFact {
    guest_ea site_ea = 0;         // instruction EA, diagnostic/location only
    FrameOffset low_disp = 0;     // low byte, EBP-relative
    u32 span_bytes = 0;           // > 0; proven envelope for dynamic/indexed
    FrameAccessKind kind = FrameAccessKind::Read;
    bool span_is_envelope = false;     // proven envelope of indexed/dynamic
    bool esp_value_known = false;      // EspCapture only
    FrameOffset esp_value_disp = 0;    // EspCapture only: guest ESP relative
                                        // to EBP at the capture point
};

struct FrameMaterializeRequest {
    FrameOffset ebp_disp = 0;
    u32 size_bytes = 0;
    FrameSlotKind kind = FrameSlotKind::Materialized;
    FrameSlotPurpose purpose = FrameSlotPurpose::Other;
};

struct FramePlanInputs {
    guest_ea function_ea = 0;  // identity
    FrameStackMode stack_mode = FrameStackMode::FixedEbpHostStackInArena;
    // Total stack allocation below EBP (including prologue pushes / confirmed
    // helper effects). Caller-supplied fact; this builder never decodes code.
    u32 declared_stack_bytes = 0;
    std::span<const FrameAccessFact> accesses;
    std::span<const FrameMaterializeRequest> materialize;
    u32 required_align = 16;          // power of two; <= 16 supported here
    bool has_dynamic_alloca = false;  // must be false; fail closed otherwise
    bool has_fuzzy_sp = false;        // must be false; fail closed otherwise
};

enum class FramePlanErrorKind : u8 {
    None,
    InvalidIdentity,
    UnsupportedStackMode,
    UnsupportedDynamicStack,  // alloca / fuzzy-sp
    InvalidDeclaredStack,
    InvalidAlignment,
    InvalidAccess,  // 0 span / offset overflow / out of i32
    EmptyExtent,
    EspRelativeAccessUnsupported,
    AddressNotMaterialized,   // AddressFormed/EspCapture target not materialized
    EnvelopeNotMaterialized,  // span_is_envelope not fully covered
    SlotOverlap,              // materialized spans overlap (different entries)
    EspValueUnknown,
    EspValueOutsideExtent,
    Overflow,
};

struct FramePlanError {
    FramePlanErrorKind kind = FramePlanErrorKind::None;
    guest_ea site_ea = 0;
    FrameOffset ebp_disp = 0;
};

// Build one fixed-EBP FramePlan from synthetic/caller-supplied neutral facts.
// `*out` is replaced only on success; on failure it is untouched. `*error`
// (when non-null) is cleared on success and set to a named kind on failure.
// Null `out` fails with InvalidIdentity. Deterministic and idempotent.
bool build_fixed_frame_plan(const FramePlanInputs& inputs, FramePlan* out,
                            FramePlanError* error);

}  // namespace age::engine::threads
