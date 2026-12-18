// Module 02: shared guest ABI data -> host signature lowering (P1).
//
// This is the single host-signature lowering for every generator in
// src/codegen/leaf_codegen.cpp. It is a pure build-time function over the
// canonical GuestAbi data: no function EA/name/bytes, no body facts, and no
// per-shape ABI branch. Every ABI shape is expressed only by the GuestAbi
// fields (params/this location/return/cleanup/ret_imm/this_unused):
//
//   - parameters are emitted in GuestAbi host-canonical order;
//   - the host base parameter is always first (params[0], a mutable
//     std::uint8_t* arena base by default, not a guest parameter);
//   - a `this` host parameter comes only from a GuestAbi param with
//     is_this=true; this_loc is metadata and never adds a parameter, so a
//     zero-stack thiscall and a single-ECX fastcall-like shape lower to the
//     same host signature;
//   - the host return type follows ReturnDesc (kind/value_cls/width_bits);
//   - cleanup/ret_imm are ABI/guest-call metadata and do not change the host
//     signature: the host has no guest stack, so the host signature carries
//     no cleanup parameter or return. A caller that needs cleanup reads
//     GuestAbi.cleanup directly.
//
// The lowerer rejects shapes it has no host mapping for (InMemory arg area,
// unsupported parameter locations/classes, unsupported return kinds) instead
// of guessing. It never invents an ABI name or keys on one.
#pragma once

#include <string>
#include <vector>

#include "abi/abi_model.h"

namespace age::engine::abi {

enum class HostValueType : u8 { Void, U32, U64, F32, F64, Ptr };

struct HostParam {
    HostValueType type = HostValueType::U32;
    // "base" for the host arena base, "this_ptr" for a GuestAbi is_this
    // parameter, otherwise "a" + the ordinal among non-this guest parameters
    // (so a thiscall with this + two stack params is
    // base/this_ptr/a0/a1, while a plain two-stack cdecl is base/a0/a1).
    std::string name;
    enum class Origin : u8 { Base, Param, This } origin = Origin::Param;
    // Index into GuestAbi.params; 0 for the synthetic base parameter.
    u16 guest_param_index = 0;
};

struct HostSignature {
    HostValueType ret = HostValueType::Void;
    // params[0] is always the base parameter.
    std::vector<HostParam> params;
};

struct HostAbiContract { HostValueType base_type = HostValueType::Ptr; };

struct AbiLoweringError {
    std::string code;
    std::string form;
    std::string reason;
};

// Lower a GuestAbi to its host signature. On failure *out is untouched and
// *error (when non-null) is filled. On success *error is left untouched.
[[nodiscard]] bool lower_guest_abi(const GuestAbi& abi,
                                   const HostAbiContract& contract,
                                   HostSignature* out,
                                   AbiLoweringError* error);

// Host C++ type spelling used by generated snippets:
// Void -> "void", U32 -> "u32", U64 -> "u64", F32 -> "float",
// F64 -> "double", Ptr -> "std::uint8_t*" (mutable base).
const char* host_value_type_text(HostValueType type);

// Serialize a HostSignature as the function header text without the trailing
// ";" or body: "<ret> <fn_name>(<type> <name>, ...)".
std::string host_signature_text(const std::string& fn_name,
                                const HostSignature& signature);

}  // namespace age::engine::abi
