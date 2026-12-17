// Module 02 slice 02-0: canonical ABI data model (V1 subset).
//
// This header owns the canonical ABI vocabulary/data that design 02 §4.1
// defines for module 02. It is a build-time data layer only:
//
//  - A GuestAbi stored here is caller-supplied: either an explicit ABI (this
//    02-0 slice, a probe, or a later integration step) or the minimal V1 leaf
//    ABI inferred from 03's AbiFacts by 02-1 (src/abi/abi_inference.*).
//    FunctionTable does not care where a GuestAbi came from, and storing one
//    is not itself evidence that it was inferred.
//  - Function discovery/extent recovery, ABI inference (02-1 lives in
//    src/abi/abi_inference.*), root registration
//    (register_module_functions), call-site resolution, EH/varargs/sret/
//    fastcall detection, T0–T5, synthetic guest_fn32 values, invokers, and
//    runtime dispatch are NOT part of this data model slice.
//  - Fields that belong to inference provenance (Confidence/ParamSource/
//    Evidence/variants), varargs/sret/fastcall, EH windows, host lowering
//    (HostTypeSpec), runtime entry (host_fn/invoker), ABI compatibility
//    (accepted_abi_ids/AbiCompat), and host-varargs entries are deliberately
//    absent instead of being filled with invented defaults.
//
// Field names/types/semantics follow design 02 §4.1 for the fields that are
// present. `Location::Kind` is a scoped enum here so its `Reg` enumerator does
// not collide with the namespace-level `Reg` type used by `Location::reg`.
#pragma once

#include <cstddef>
#include <vector>

#include "age/contracts/module.h"
#include "age/contracts/types.h"

namespace age::engine::abi {

// AbiId 0 is the design's "unknown ABI" sentinel (CallSiteAbi/FnTableEntry);
// allocated ABI ids start at 1. FnId 0 is a 02-0 implementation convention for
// "no function" (the design does not define an FnId sentinel); allocated FnIds
// also start at 1.
inline constexpr AbiId kUnknownAbi = 0;
inline constexpr FnId kInvalidFnId = 0;

// Parameter/return value classes (design 02 §4.1). VarargBlock is the
// guest/T variadic-area marker, not a host-owned varargs entry.
enum class AbiClass : u8 {
    I32,
    I64,
    F32,
    F64,
    V128,
    ByvalAggregate,
    VarargBlock,
    VaListPtr,
    SretPtr,
    Unknown,
};

enum class CleanupOwner : u8 { Unknown, Caller, Callee };
enum class ArgAreaMode : u8 { Direct, InMemory };

enum class RetKind : u8 { Void, I32, I64, F32, F64, V128, OtherRegs, Sret };

// Guest register identities used for parameter/return locations/writes
// (design 02 §4.1). NONE means "no register".
enum class Reg : u8 { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI, ST0, XMM0, NONE };

// Register set over `Reg` bit positions. Used for ReturnDesc.regs and
// GuestAbi.writes. Reg::NONE is never a member.
class RegSet {
public:
    constexpr RegSet() noexcept = default;

    static constexpr RegSet of(Reg reg) noexcept {
        RegSet set;
        set.add(reg);
        return set;
    }

    constexpr RegSet& add(Reg reg) noexcept {
        if (reg != Reg::NONE) {
            bits_ |= (u32{1} << static_cast<u32>(reg));
        }
        return *this;
    }

    [[nodiscard]] constexpr RegSet with(Reg reg) const noexcept {
        RegSet set = *this;
        set.add(reg);
        return set;
    }

    [[nodiscard]] constexpr bool contains(Reg reg) const noexcept {
        if (reg == Reg::NONE) {
            return false;
        }
        return (bits_ & (u32{1} << static_cast<u32>(reg))) != 0;
    }

    [[nodiscard]] constexpr u32 mask() const noexcept { return bits_; }

    friend constexpr bool operator==(const RegSet&, const RegSet&) = default;

private:
    u32 bits_ = 0;
};

static_assert(static_cast<u32>(Reg::NONE) < 32,
              "RegSet uses a 32-bit mask over Reg values");

// A guest location (design 02 §4.1). For a register location the whole
// register is the location; `reg_width` records the access width (8/16/32).
// `stack_off` is relative to the first stack parameter (Direct) or to the
// arg_area (InMemory).
struct Location {
    enum class Kind : u8 { None, Reg, RegPair, Stack, VarargSlot, SretPtr, OutSlot };

    Kind kind = Kind::None;
    Reg reg = Reg::NONE;
    Reg reg_hi = Reg::NONE;  // high half for Kind::RegPair
    u8 reg_width = 32;
    u16 stack_off = 0;
    u16 size = 4;

    friend bool operator==(const Location&, const Location&) = default;
};

// One fixed parameter in host canonical order. Fields that the design uses
// only for analysis provenance (source/conf) or for features outside this
// slice (byval/sret/varargs/address-taken) are not declared here.
struct GuestParam {
    u16 index = 0;  // host canonical order; must equal the vector position
    AbiClass cls = AbiClass::Unknown;
    u32 size = 0;  // bytes
    Location loc;  // guest parameter location
    bool is_this = false;
    const char* name_hint = nullptr;  // diagnostics only; not part of AbiId
};

// Return description (V1 subset of design 02 §4.1). For an I32 return the
// caller supplies kind = I32, value_cls = I32, and regs containing EAX.
struct ReturnDesc {
    RetKind kind = RetKind::Void;
    AbiClass value_cls = AbiClass::I32;
    RegSet regs;  // observed/declared return locations
    u8 width_bits = 32;
};

// Cleanup metadata (V1 subset). ret_imm_bytes is the unique normal `ret imm`
// immediate; 0 is a valid value. Multiple conflicting ret imm values have no
// representation in this slice (unique_ret/normal_ret_count are copied as
// given).
struct Cleanup {
    CleanupOwner owner = CleanupOwner::Unknown;
    u16 ret_imm_bytes = 0;
    bool unique_ret = false;
    u8 normal_ret_count = 0;
};

// Canonical ABI description (V1 subset of design 02 §4.1). Only the fields
// the V1 slice can represent are declared: zero or more fixed params,
// return, cleanup/ret_imm, `this_unused`, and writes. `id` is the ABI table
// index; FunctionTable assigns it (input ids are ignored) from the structural
// AbiKey, never from an address or a hash.
struct GuestAbi {
    AbiId id = kUnknownAbi;
    ArgAreaMode arg_area_mode = ArgAreaMode::Direct;
    Location this_loc;
    bool this_unused = false;  // target does not read ECX this; not part of AbiId
    u16 params_count = 0;      // must equal params.size()
    std::vector<GuestParam> params;
    ReturnDesc ret;
    Cleanup cleanup;
    RegSet writes;  // guest locations written on normal return paths
};

// Function kind (design 02 §4.1). This slice only constructs GuestFunction
// entries (explicit guest-mirror roots); the remaining values are the
// canonical vocabulary for later slices.
enum class FnKind : u8 {
    GuestFunction,
    AdjustorThunk,
    ImportThunk,
    ExportThunk,
    WrapperThunk,
    ShimFunction,
    ComMethod,
    DynamicExport,
    HostVarargs,
    EhHandlerStub,
    EhFunclet,
    SharedChunk,
    Unknown,
};

// Range roles from design 02 §4.1. This slice only constructs NormalBody
// ranges; chunk/thunk roles arrive together with function/EH extent discovery.
enum class RangeRole : u8 {
    NormalBody,
};

// Half-open guest range [begin, end) owned by one module.
struct CodeRange {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive
    ModuleId module = 0;
    RangeRole role = RangeRole::NormalBody;

    friend bool operator==(const CodeRange&, const CodeRange&) = default;
};

// One function entry (V1 subset of design 02 §4.1). `guest_fn32` is the
// guest-visible function value; for the guest-mirror entries constructed by
// this slice it always equals `ea`. The root fields are copied verbatim from
// ModuleFnDesc.
//
// `exported` in 02-0 is defined as "this root descriptor itself is an Export
// root" (root_kind == Export). It is never inferred from the name text. The
// edge case where an Entry/other root is simultaneously a PE export (current
// 01 root dedup drops the export identity) is deferred to later manifest/export
// facts.
//
// `export_name` is a diagnostic, non-owning pointer:
//   - FunctionTable::insert copies the name into table-owned storage, so the
//     entry points at stable table storage and ModuleFnDesc.export_name only
//     needs to be valid during the insert call;
//   - the pure make_function_entry helper preserves the caller's pointer, so
//     the caller must keep that name storage alive while using the entry.
//
// Fields not declared here (name_hint, address_taken, chunks, alias_of,
// tail_target, accepted_abi_ids/compat, host_type, host_symbol/host_fn/invoker,
// runtime origins, evidence/conflicts, EH window, etc.) have no input in this
// slice and are not defaulted to invented values.
struct FunctionEntry {
    FnId id = kInvalidFnId;
    guest_ea ea = 0;
    ModuleId module = 0;
    u32 rva = 0;
    guest_fn32 guest_fn32 = 0;
    FnKind kind = FnKind::Unknown;
    bool exported = false;
    bool is_root = false;
    RootKind root_kind{};
    RootOwnerId root_owner = 0;
    const char* export_name = nullptr;  // non-owning; see lifetime note above
    u16 export_ordinal = 0;
    bool has_export_ordinal = false;
    bool callable = true;
    std::vector<CodeRange> ranges;
    GuestAbi abi;
    AbiId abi_id = kUnknownAbi;
    bool this_unused = false;
};

}  // namespace age::engine::abi
