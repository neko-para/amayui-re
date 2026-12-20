// Module 03 R3 S2: the single generation entry. See the header comment for
// the contract, order and failure semantics.
//
// M1b-1c: the entry-only checks (out null, ABI identity/lowering, caller ABI,
// identity/window) live in generation_entry.{h,cpp} so the test-only
// lower_via_action candidate body runs the same implementation. This product
// entry still uses the single old CfgEmitter until M1b-2.
#include "codegen/function_codegen.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "codegen/cfg_emitter.h"
#include "codegen/diagnostic_util.h"
#include "codegen/emit_util.h"
#include "codegen/function_identity.h"
#include "codegen/function_validation.h"
#include "codegen/generation_entry.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::FunctionEntry;
using age::engine::abi::HostSignature;

// The diagnostic string is the shared public contract (kDiagCodeFormUnsupported
// in result.h); no classifier header is needed here.
constexpr const char* kFormUnsupported = "gen.form_unsupported";

using detail::fail;
using detail::make_diag;

// Map the shared CFG emitter's structured failure to the generation-entry
// diagnostic (emit phase, fn_ea = entry.ea, instruction EA/mnemonic kept).
bool map_emit_error(const FunctionEntry& entry, const CfgEmitError& error,
                    Diagnostic* diagnostic) {
    auto reject = [&](const char* code, const char* form,
                      std::string reason) {
        return fail(diagnostic,
                    make_diag(code, form, std::move(reason), entry.ea,
                              error.insn_ea, error.mnemonic));
    };
    switch (error.kind) {
        case CfgEmitErrorKind::kCallPlanMissing:
            return reject(kDiagCodeLayoutMismatch, "function_call_plan",
                          "CallDirect at " + detail::format_ea(error.insn_ea) +
                              " has no valid CallEmitPlan (missing plan or "
                              "not a fully qualified lift_fn symbol)");
        case CfgEmitErrorKind::kCallArgUnsupported:
            return reject(kFormUnsupported, "function_call_arg",
                          "CallDirect argument register is not available to "
                          "the emitter");
        case CfgEmitErrorKind::kCallReturnRegisterMissing:
            return reject(kDiagCodeAbiMissing, "function_return_register",
                          "CallDirect requires r_eax in local_registers");
        case CfgEmitErrorKind::kStructuralUnsupported:
            return reject(kFormUnsupported, "function_structure",
                          "structural form is outside the generation "
                          "emission table");
        case CfgEmitErrorKind::kRoleUnsupported:
            return reject(kFormUnsupported, "function_role",
                          "instruction role is outside the generation "
                          "emission table");
        case CfgEmitErrorKind::kRetImmMismatch:
            return reject(kDiagCodeLayoutMismatch, "function_ret_imm",
                          "ret immediate does not match ABI "
                          "cleanup.ret_imm_bytes");
        case CfgEmitErrorKind::kStackArgUnmapped:
            return reject(kDiagCodeLayoutMismatch, "function_stack_arg",
                          "stack-argument read does not map to a declared "
                          "caller ABI parameter");
        case CfgEmitErrorKind::kCalleeSavedSaveUnsupported:
        case CfgEmitErrorKind::kCalleeSavedRestoreUnsupported:
            return reject(kFormUnsupported, "function_save",
                          "callee-saved save/restore has no configured slot");
        case CfgEmitErrorKind::kMovSourceUnsupported:
        case CfgEmitErrorKind::kOperandNotValueSource:
        case CfgEmitErrorKind::kJccConditionUnsupported:
        case CfgEmitErrorKind::kMovzxShape:
        case CfgEmitErrorKind::kReturnKindUnsupported:
        case CfgEmitErrorKind::kUnknownOp:
        case CfgEmitErrorKind::kInternalWriterFailure:
        case CfgEmitErrorKind::kNone:
            return reject(kFormUnsupported, "function_emit",
                          "instruction form is outside the generation "
                          "emission table");
    }
    return reject(kFormUnsupported, "function_emit",
                  "unknown emitter failure");
}

}  // namespace

bool generate_function(const FunctionEntry& entry,
                       const FunctionAnalysis& analysis,
                       const GenerateInputs& inputs, LeafCodegenResult* out,
                       Diagnostic* diagnostic) {
    // Shared entry checks: out null -> ABI identity/lowering -> caller ABI
    // support contract -> entry/analysis identity/window (same order and
    // diagnostics as before; shared with the M1b candidate body).
    HostSignature host_signature;
    if (!check_generation_entry(entry, analysis, out, &host_signature,
                                diagnostic)) {
        return false;
    }

    // Call-plan completeness (after binding, before shared validation).
    if (!validate_call_plans(entry.ea, analysis, inputs.calls, diagnostic)) {
        return false;
    }

    // Frame/EH plan completeness (after call plans, before shared validation;
    // required-ness comes from analysis facts, never from plan presence).
    if (!validate_frame_plan(entry.ea, analysis, inputs.frame_plan,
                             diagnostic)) {
        return false;
    }
    if (!validate_eh_emit_plan(entry.ea, analysis, inputs.eh_emit_plan,
                               diagnostic)) {
        return false;
    }

    // Shared generation validation: exactly one call, with the entry ABI
    // forced as the validation ABI and the generic whole-function/return-defs/
    // allowed-live-in constraints derived unconditionally from entry.abi and
    // analysis facts. GenerateInputs.validation adds driver constraints only.
    GenerationValidationInputs validation =
        merge_generation_validation(entry, inputs.validation);
    // F2a: the entry unconditionally supplies the resolved call plans for the
    // call-argument register-source validation (never left to the driver).
    validation.calls = inputs.calls;
    GenerationValidationFailure failure;
    if (!validate_generation_inputs(analysis, validation, &failure)) {
        return map_validation_failure(entry.ea, analysis, failure, diagnostic);
    }

    // Generation-side derived write set: explicit exit_writes union call-site
    // caller-saved clobbers union prologue setup writes. It never flows back
    // into exit_writes/AbiFacts/entry.abi and is NOT compared with ABI writes;
    // here it is used for a generation-side coverage check of the ABI return
    // register(s). The emitter does not consume the full set in R3 (it does
    // not model call clobbers); see impl-03-r3-s3.md.
    const abi::RegSet codegen_writes = codegen_writes_from_facts(analysis.facts);
    for (u8 i = 0; i < static_cast<u8>(abi::Reg::NONE); ++i) {
        const abi::Reg reg = static_cast<abi::Reg>(i);
        if (!entry.abi.ret.regs.contains(reg) ||
            codegen_writes.contains(reg)) {
            continue;
        }
        return fail(
            diagnostic,
            make_diag(kDiagCodeAbiMissing, "function_abi_writes",
                      "generation-side codegen write set (exit_writes ∪ call "
                      "clobbers ∪ prologue setup) does not cover the ABI return "
                      "register(s): abi.ret.regs mask=" +
                          detail::format_u32_literal(entry.abi.ret.regs.mask()) +
                          " codegen_writes mask=" +
                          detail::format_u32_literal(codegen_writes.mask()),
                      entry.ea, std::nullopt, std::nullopt));
    }

    // Generic emitter-support fail-closed: reject forms the current emitter
    // cannot lower correctly even when a FramePlan/EhEmitPlan is supplied
    // (silent push drop, 16-bit flags, undeclared r_esp/r_ebp, unsupported
    // memory/LEA/FS shapes). Runs after shared validation so validation
    // diagnostics are unchanged, and before the emitter so nothing is emitted
    // or silently lost.
    if (!validate_emitter_support(entry.ea, analysis, diagnostic)) {
        return false;
    }

    // Emitter flags liveness plan (the emitter still consumes it). Entry-live
    // undefined flags are enforced by the shared generation validation above.
    CfgFlagsPlan flag_plan = analyze_cfg_flags(analysis.cfg);

    const std::string symbol = generated_function_symbol(entry);
    const std::string fn_name =
        symbol.substr(symbol.rfind("::") == std::string::npos
                          ? 0
                          : symbol.rfind("::") + 2);

    CfgEmitterConfig config;
    config.symbol = symbol;
    config.function_name = fn_name;
    config.local_registers = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi),
    };
    for (const SavedRestored& saved : analysis.facts.saved_restored) {
        switch (saved.reg) {
            case age::engine::abi::Reg::EBX:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Ebx));
                break;
            case age::engine::abi::Reg::ESI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Esi));
                break;
            case age::engine::abi::Reg::EDI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Edi));
                break;
            default:
                break;
        }
    }
    for (const LocalSlotFact& local : analysis.facts.local_slots) {
        CfgLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    config.calls.assign(inputs.calls.begin(), inputs.calls.end());

    CfgEmitter emitter(entry.abi, host_signature, analysis.cfg, flag_plan,
                       std::move(config));
    CfgEmitError emit_error;
    if (!emitter.emit(out, &emit_error)) {
        return map_emit_error(entry, emit_error, diagnostic);
    }
    return true;
}

}  // namespace age::engine::codegen
