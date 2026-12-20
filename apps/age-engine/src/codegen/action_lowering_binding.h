// Module 03 M1b-1b: driver/candidate data layer for the M12
// FunctionLoweringBinding builder (design-03-m1b-action-lowering §3.2/§10).
//
// This is the pure builder the generation driver will use (M1b-2) to turn the
// caller-supplied GuestAbi + lowered HostSignature + function config/facts into
// the P7 binding. It mirrors the old CfgEmitter construction order and
// predicates exactly:
//   - reg_param_var: GuestAbi.params order, Location::Reg only, first
//     non-Base HostParam whose guest_param_index is that GuestAbi index;
//     Base is skipped, This keeps the old Origin::This behaviour;
//   - param_for_disp: stack_disp >= 8, (disp-8)%4 == 0, first GuestAbi Stack
//     param with matching stack_off (first-match on duplicate);
//   - out::param_var_for_guest for the stack host parameter position (a
//     missing host position is recorded as mapped=false so P7 can fail with
//     the old internal/emit error instead of inventing a mapping);
//   - return_shape from guest_abi.ret.kind (I32/I64, everything else
//     Unsupported, matching the old emitter's return_expression switch) and
//     abi_ret_imm_bytes from guest_abi.cleanup.ret_imm_bytes (H2).
//
// P7 itself never reads GuestAbi and never calls this builder; the product
// still uses the old CfgEmitter. This file is test-only (age_engine_pass) and
// is not referenced by any product target.
#pragma once

#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "codegen/action_lowering.h"
#include "codegen/out_model.h"  // out::CommentLine complete for the config

namespace age::engine::codegen {

// Driver/config fields of a binding (everything except the ABI-derived
// host_signature/reg_params/stack_args and the H2/return-shape fields derived
// from GuestAbi).
struct FunctionLoweringBindingConfig {
    std::string symbol;
    std::string function_name;
    std::vector<out::CommentLine> header_comments;
    std::vector<u8> local_registers;
    std::vector<u8> saved_slot_registers;
    std::vector<LoweringLocalSlot> local_slots;
};

// Full M12 builder: fills symbol/function_name/header_comments/local/saved/
// local slots from config, host_signature/reg_params/stack_args from the ABI
// predicates above, return_shape/abi_ret_imm_bytes from guest_abi. On failure
// *out is untouched and *error is filled (configuration errors such as null
// out; the ABI predicates themselves do not fail).
bool build_function_lowering_binding(
    const abi::GuestAbi& guest_abi, const abi::HostSignature& host_signature,
    const FunctionLoweringBindingConfig& config,
    FunctionLoweringBinding* out, std::string* error);

// Lower-level fill used by the full builder and by tests/fixtures that already
// have a prefilled binding: sets host_signature/reg_params/stack_args only and
// leaves symbol/local slots/return_shape/abi_ret_imm_bytes as supplied.
bool fill_function_lowering_binding(const abi::GuestAbi& guest_abi,
                                    const abi::HostSignature& host_signature,
                                    FunctionLoweringBinding* binding,
                                    std::string* error);

}  // namespace age::engine::codegen
