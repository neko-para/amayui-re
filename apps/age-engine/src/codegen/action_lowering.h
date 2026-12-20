// Module 03 M1b lowering-side value types (design-03-m1b-action-lowering §3.2).
//
// M1b-1a (second half) defines FunctionLoweringBinding and its supporting
// value types so the binding (including abi_ret_imm_bytes, H2) exists as data.
// M1b-1b adds the P6-published ActionLoweringPlan (AnalysisId=5) and its
// LoweringDecision/Helper selection values. P6 HelperSelection fills the plan;
// P7/ActionLowerer consumes it later (not implemented in this step). The header
// deliberately avoids validator/FunctionAnalysis/plan/out-writer headers so the
// future P7 can include it without reading Machine/plans.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "age/contracts/types.h"
#include "codegen/helper_catalog.h"

namespace age::engine::codegen::out {
struct CommentLine;  // out_model.h; forward-declared so the ActionLoweringPlan
                     // type mapping does not pull out_* into the M1a closure
}  // namespace age::engine::codegen::out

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

// P6 HelperSelection decision for one B5 remaining Action node (M13: P6
// selects the helper, P7 consumes decision.helper and never re-selects by
// MemoryKind/width). Unsupported carries the precise product diagnostic when
// one exists (support-gate failures and defensive unsupported forms).
enum class LoweringKind : u8 { Direct, Helper, Unsupported, ExplicitDrop };

struct LoweringDecision {
    action::NodeId node;
    LoweringKind kind = LoweringKind::Direct;
    std::optional<HelperId> helper;
    std::optional<PassDiagnostic> failure;
};

// P6-published AnalysisId=5 value. The CacheStamp is
// {Action, Machine, HelperCatalog, Policy}; TerminalSet is an explicit
// version-gate input (its version/helper-catalog version are carried in the
// plan and checked by the consumer) and is deliberately not a CacheStamp
// dependency. decisions are ordered by NodeId ascending and cover every
// remaining Action node of the P6 input snapshot.
struct ActionLoweringPlan {
    Revision action_revision = 0;
    TerminalSetVersion terminal_set_version{};
    CatalogVersion helper_catalog_version = 0;
    std::vector<LoweringDecision> decisions;
    std::optional<PassDiagnostic> support_failure;
};

}  // namespace age::engine::codegen
