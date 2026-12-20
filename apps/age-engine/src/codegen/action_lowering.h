// Module 03 M1b lowering-side value types (design-03-m1b-action-lowering §3.2).
//
// M1b-1a (second half) defines FunctionLoweringBinding and its supporting
// value types so the binding (including abi_ret_imm_bytes, H2) exists as data.
// M1b-1b adds the P6-published ActionLoweringPlan (AnalysisId=5), its
// LoweringDecision/Helper selection values and the pure P7 ActionLowerer
// interface. P6 HelperSelection fills the plan; P7/ActionLowerer consumes it
// and never re-selects helpers or recomputes flags. The header deliberately
// avoids validator/FunctionAnalysis/plan/out-writer headers so the future P7
// can include it without reading Machine/plans.
//
// Note for translation units that construct or destroy FunctionLoweringBinding
// (P6 review L-3): out::CommentLine is only forward-declared here, so those
// TUs must include codegen/out_model.h to have the complete type. The header
// directly includes action_ir.h/pass_types.h/helper_catalog.h/abi_lowering.h
// (P6 review L-4) so it no longer depends on helper_catalog's transitive
// includes.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "abi/abi_lowering.h"
#include "age/contracts/types.h"
#include "codegen/action_ir.h"
#include "codegen/helper_catalog.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen::out {
struct CommentLine;  // out_model.h; forward-declared so the M1b type mapping
                     // does not pull out_* into the M1a closure
struct Function;     // out_model.h; P7 output slot (pointer only here)
}  // namespace age::engine::codegen::out

namespace age::engine::codegen {

struct ActionLoweringFlags;  // action_lowering_flags.h (P7 gate input)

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
    // false when param_for_disp matched an ABI Stack parameter but
    // out::param_var_for_guest could not resolve its host signature position;
    // P7 then fails with the old internal emitter error (param_expr).
    bool mapped = true;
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

// P7/ActionLowerer internal failure kinds. The first block mirrors the
// complete old CfgEmitErrorKind set (same names/semantics; product mapping to
// code/form/reason/insn_ea/mnemonic stays identical). kMovzxShape is never
// produced by P7 (L-1: F1 does not accept Movzx and M1a has no ActionKind) and
// kInternalWriterFailure is only returned for builder/out-node failures (the
// old emitter used it for the same internal cases). The second block holds
// P7-only fail-closed contract failures that are not old emitter errors.
enum class LoweringErrorKind : u8 {
    kNone = 0,
    kStructuralUnsupported,
    kRoleUnsupported,
    kRetImmMismatch,
    kReturnKindUnsupported,
    kCalleeSavedSaveUnsupported,
    kCalleeSavedRestoreUnsupported,
    kMovSourceUnsupported,
    kStackArgUnmapped,
    kOperandNotValueSource,
    kJccConditionUnsupported,
    kMovzxShape,
    kUnknownOp,
    kCallPlanMissing,
    kCallArgUnsupported,
    kCallReturnRegisterMissing,
    kInternalWriterFailure,
    // P7 contract failures (not old emitter errors).
    kUnsupportedDecision,  // plan decision Unsupported; diagnostic may be stored
    kInvalidAction,        // invalid ActionProgram / duplicate or multi source
    kInvalidPlan,          // missing/duplicate/extra decision or version
    kMissingFlagsView,     // flags view identity/revision or live_after missing
    // M4 test-only: ZeroReg is a Composite whose flags were proven dead when
    // P2 produced it; if legacy flags are live at the ZeroReg source EA the
    // lowering must fail closed instead of dropping an observable flag write.
    kZeroFlagsLive,
};

// Structured P7 failure. *error is overwritten on failure and left untouched
// on success. mnemonic is intentionally absent from the pure lowerer (P7 never
// reads Machine); generate_function fills it from analysis.insns by insn_ea.
struct LoweringError {
    LoweringErrorKind kind = LoweringErrorKind::kNone;
    guest_ea insn_ea = 0;
    u32 stack_disp = 0;
    u32 ret_imm = 0;
    u32 abi_ret_imm = 0;
    // P7 never fills this (no Machine read); generate_function fills it from
    // analysis.insns by insn_ea before mapping to the product Diagnostic.
    std::optional<std::string> mnemonic;
    std::string detail;  // contract-failure detail; never emitted as text
    // Stored P6 PassDiagnostic for an Unsupported decision (kind ==
    // kUnsupportedDecision). When absent the caller uses the old generic
    // form_unsupported/function_emit wording.
    std::optional<PassDiagnostic> diagnostic;
};

// Pure Action -> out::Function lowerer (P7 implementation body). It consumes
// only the ActionProgram, the A1 ActionLoweringFlags view, the P6
// ActionLoweringPlan, the FunctionLoweringBinding and the frozen terminal set.
// It never reads Machine/plans/GuestAbi/FunctionEntry, never computes flags and
// never re-selects helpers (decision.helper maps 1:1 to out::HelperId). On
// success *out is replaced; on failure *out is untouched and *error is filled.
// L-4 precondition for direct/P7-only harness callers: a plan carrying
// support_failure is rejected, Helper decisions must name a legal helper and
// Direct decisions must not carry one (the P7 pass gate checks the full
// support/terminal/plan/flags set first). Contradictory plans must never lower
// successfully; use P7CppLoweringPass when the full gate is required.
class ActionLowerer {
public:
    bool lower(const action::ActionProgram& action,
               const ActionLoweringFlags& flags,
               const ActionLoweringPlan& plan,
               const FunctionLoweringBinding& binding,
               const P7TerminalSet& terminal_set, out::Function* out,
               LoweringError* error) const;
};

}  // namespace age::engine::codegen
