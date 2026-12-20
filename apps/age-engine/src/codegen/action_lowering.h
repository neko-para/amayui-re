// Module 03 M1b lowering-side value types (design-03-m1b-action-lowering §3.2).
//
// M1b-1a (second half) defines FunctionLoweringBinding and its supporting
// value types so the binding (including abi_ret_imm_bytes, H2) exists as data.
// P7/ActionLowerer consumes them in M1b-1b; no lowering logic is implemented
// here. The header deliberately avoids validator/FunctionAnalysis/plan/out
// writer headers so the future P7 can include it without reading Machine/plans.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "age/contracts/types.h"
#include "codegen/out_model.h"

namespace age::engine::codegen {

struct LoweringLocalSlot {
    std::int32_t ebp_disp = 0;
    u8 width_bits = 32;
};

struct RegParamBinding {
    u8 guest_gpr = 0;
    u32 host_param_index = 0;
};

struct StackArgBinding {
    u32 stack_disp = 0;
    u32 host_param_index = 0;
};

enum class LoweringReturnShape : u8 { I32, I64, Unsupported };

struct FunctionLoweringBinding {
    std::string symbol;
    std::string function_name;
    std::vector<out::CommentLine> header_comments;
    abi::HostSignature host_signature;  // already lowered; P7 never reads GuestAbi
    std::vector<u8> local_registers;
    std::vector<u8> saved_slot_registers;
    std::vector<LoweringLocalSlot> local_slots;
    std::vector<RegParamBinding> reg_params;  // same construction order as old reg_param_var
    std::vector<StackArgBinding> stack_args;  // same construction order as old param_for_disp
    LoweringReturnShape return_shape = LoweringReturnShape::I32;
    // H2: copied from entry.abi.cleanup.ret_imm_bytes by the generation driver.
    // P7 compares ReturnPayload.ret_imm_bytes against this without reading GuestAbi.
    u16 abi_ret_imm_bytes = 0;
};

}  // namespace age::engine::codegen
