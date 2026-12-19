// Module 03 R3 S2: the single generation entry. See the header comment for
// the contract, order and failure semantics.
#include "codegen/function_codegen.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/cfg_emitter.h"
#include "codegen/emit_util.h"
#include "codegen/function_identity.h"
#include "codegen/leaf_codegen.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::AbiClass;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostParam;
using age::engine::abi::HostSignature;
using age::engine::abi::HostValueType;
using age::engine::abi::kUnknownAbi;

// classify.h owns this spelling, but function_codegen must not include the
// classifier header. The diagnostic string is the shared public contract.
constexpr const char* kFormUnsupported = "gen.form_unsupported";

Diagnostic make_diag(const char* code, std::string form, std::string reason,
                     guest_ea fn_ea, std::optional<guest_ea> insn_ea,
                     std::optional<std::string> mnemonic) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.insn_ea = insn_ea;
    if (mnemonic.has_value() && !mnemonic->empty()) {
        diagnostic.mnemonic = std::move(mnemonic);
    }
    if (!form.empty()) {
        diagnostic.form = std::move(form);
    }
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

// Lower a GuestAbi to the base-first host signature and check the closed host
// shape used by the current emitter (U32 return, base first, U32 guest stack
// params). This is the entry's generic ABI identity/lowering check; target
// ABI validation belongs to call_plan_resolver.
bool lower_signature(const GuestAbi& abi, HostSignature* signature,
                     std::string* reason) {
    HostAbiContract contract;
    AbiLoweringError error;
    if (!age::engine::abi::lower_guest_abi(abi, contract, signature, &error)) {
        *reason = "host ABI lowering failed: " + error.reason;
        return false;
    }
    if (signature->ret != HostValueType::U32) {
        *reason = "lowered host return type is not U32";
        return false;
    }
    if (signature->params.empty() ||
        signature->params.front().origin != HostParam::Origin::Base ||
        signature->params.front().type != HostValueType::Ptr) {
        *reason = "lowered host signature has no base-first parameter";
        return false;
    }
    for (std::size_t i = 0; i < signature->params.size(); ++i) {
        const HostParam& param = signature->params[i];
        if (i == 0) {
            continue;
        }
        if (param.origin == HostParam::Origin::Base ||
            param.type != HostValueType::U32) {
            *reason =
                "lowered host parameter " + std::to_string(i) +
                " is not a U32 guest stack parameter";
            return false;
        }
    }
    return true;
}

// Entry/analysis window identity: the analyzed normal windows must be present
// and match the entry ranges (begin/end; module/role are provenance, not
// window identity, per R2 analysis_matches_entry).
bool window_matches_entry(const FunctionAnalysis& analysis,
                          const FunctionEntry& entry) {
    if (analysis.normal_ranges.empty() ||
        analysis.normal_ranges.size() != entry.ranges.size()) {
        return false;
    }
    for (std::size_t i = 0; i < analysis.normal_ranges.size(); ++i) {
        if (analysis.normal_ranges[i].begin != entry.ranges[i].begin ||
            analysis.normal_ranges[i].end != entry.ranges[i].end) {
            return false;
        }
    }
    return true;
}

bool same_arg(const CallArgSource& plan_arg, const CallArgFact& site_arg) {
    if (plan_arg.push_ea != site_arg.source_ea) {
        return false;
    }
    if (plan_arg.kind == CallArgSource::Kind::Gpr) {
        return site_arg.kind == CallArgFact::Kind::Gpr &&
               static_cast<u8>(plan_arg.gpr) ==
                   static_cast<u8>(site_arg.gpr);
    }
    return site_arg.kind == CallArgFact::Kind::Imm32 &&
           plan_arg.imm == site_arg.imm;
}

// Call-plan completeness over analysis.facts.call_sites (the only canonical
// input). The target ABI/params/stack_off/hole/surplus checks are the
// resolver's responsibility and are not repeated here.
bool validate_call_plans(const FunctionEntry& entry,
                         const FunctionAnalysis& analysis,
                         std::span<const CallEmitPlan> calls,
                         Diagnostic* diagnostic) {
    const std::vector<CallSiteFact>& sites = analysis.facts.call_sites;
    std::vector<const CallEmitPlan*> plans;
    plans.reserve(calls.size());
    for (const CallEmitPlan& plan : calls) {
        plans.push_back(&plan);
    }
    // Deterministic order: stable sort by call_ea; duplicates are adjacent.
    std::stable_sort(plans.begin(), plans.end(),
                     [](const CallEmitPlan* a, const CallEmitPlan* b) {
                         return a->call_ea < b->call_ea;
                     });
    for (std::size_t i = 1; i < plans.size(); ++i) {
        if (plans[i]->call_ea == plans[i - 1]->call_ea) {
            return fail(
                diagnostic,
                make_diag("gen.call_plan_mismatch", "function_call_plan",
                          "duplicate CallEmitPlan for call EA " +
                              detail::format_ea(plans[i]->call_ea),
                          entry.ea, plans[i]->call_ea,
                          std::string("call")));
        }
    }
    auto has_site = [&sites](guest_ea ea) {
        for (const CallSiteFact& site : sites) {
            if (site.ea == ea) {
                return true;
            }
        }
        return false;
    };
    for (const CallEmitPlan* plan : plans) {
        if (!has_site(plan->call_ea)) {
            return fail(
                diagnostic,
                make_diag("gen.call_plan_mismatch", "function_call_plan",
                          "CallEmitPlan for " +
                              detail::format_ea(plan->call_ea) +
                              " has no matching call site",
                          entry.ea, plan->call_ea,
                          std::string("call")));
        }
    }
    for (const CallSiteFact& site : sites) {
        const CallEmitPlan* match = nullptr;
        for (const CallEmitPlan* plan : plans) {
            if (plan->call_ea == site.ea) {
                match = plan;
                break;
            }
        }
        if (match == nullptr) {
            return fail(
                diagnostic,
                make_diag("gen.call_plan_missing", "function_call_plan",
                          "call site " + detail::format_ea(site.ea) +
                              " has no matching CallEmitPlan",
                          entry.ea, site.ea, std::string("call")));
        }
        // Each plan argument must come one-to-one from this site's
        // direct-cluster push arguments (order/filtering is the resolver's
        // responsibility; provenance is the entry's).
        std::vector<bool> used(site.args.size(), false);
        for (const CallArgSource& plan_arg : match->args) {
            bool found = false;
            for (std::size_t i = 0; i < site.args.size(); ++i) {
                if (used[i] || !same_arg(plan_arg, site.args[i])) {
                    continue;
                }
                used[i] = true;
                found = true;
                break;
            }
            if (!found) {
                return fail(
                    diagnostic,
                    make_diag("gen.call_plan_mismatch", "function_call_plan",
                              "CallEmitPlan argument for call site " +
                                  detail::format_ea(site.ea) +
                                  " does not come from the call site's push "
                                  "arguments (push EA " +
                                  detail::format_ea(plan_arg.push_ea) + ")",
                              entry.ea, site.ea, std::string("call")));
            }
        }
    }
    return true;
}

// Map a shared validation failure to the generic generation-entry diagnostic.
// Non-whole failures keep R2 make_generation_validation_diagnostic's code and
// forms (flags_undefined/local_undefined/gpr_undefined/gpr_after_restore/
// return_defs); whole-function failures are mapped here so the existing
// gen.undef_value_use / gen.abi_missing / gen.layout_mismatch semantics are
// preserved instead of the adapter-less WholeFunction fallback.
bool map_validation_failure(const FunctionEntry& entry,
                            const FunctionAnalysis& analysis,
                            const GenerationValidationFailure& failure,
                            Diagnostic* diagnostic) {
    if (failure.kind == GenerationValidationFailureKind::WholeFunction) {
        const WholeFunctionViolation& violation = failure.whole;
        switch (violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(
                    diagnostic,
                    make_diag(kDiagCodeUndefValueUse,
                              "function_entry_live_in",
                              "caller has a GPR read before write; the entry "
                              "live-in is not allowed by the supplied "
                              "validation constraints",
                              entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
            case WholeFunctionViolationKind::kExitWritesRequireEax:
                return fail(
                    diagnostic,
                    make_diag(
                        kDiagCodeAbiMissing, "function_abi_writes",
                        "caller requires GuestAbi.writes to equal the analyzed "
                        "exit_writes and to contain EAX; abi.writes mask=" +
                            detail::format_u32_literal(
                                violation.expected.mask()) +
                            " facts.exit_writes mask=" +
                            detail::format_u32_literal(violation.actual.mask()),
                        entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(
                    diagnostic,
                    make_diag(kDiagCodeLayoutMismatch, "function_stack_arg",
                              "caller stack-argument read [ebp+" +
                                  std::to_string(violation.stack_arg_disp) +
                                  "] does not map to a declared caller ABI "
                                  "stack parameter",
                              entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diag(kDiagCodeAbiMissing, "function_abi",
                                      "caller whole-function check failed",
                                      entry.ea, std::nullopt, std::nullopt));
        }
    }
    Diagnostic mapped =
        make_generation_validation_diagnostic(analysis, failure);
    return fail(diagnostic, std::move(mapped));
}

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
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diag(kFormUnsupported, "function_result",
                              "generate_function requires a non-null output "
                              "pointer",
                              entry.ea, std::nullopt, std::nullopt));
    }

    // Entry ABI identity + lowering (the entry ABI is authoritative; target
    // ABI validation is the resolver's responsibility).
    if (entry.abi_id == kUnknownAbi || entry.abi.id != entry.abi_id) {
        return fail(
            diagnostic,
            make_diag(kDiagCodeAbiMissing, "function_abi",
                      "entry ABI identity is missing or inconsistent "
                      "(abi_id/abi.id)",
                      entry.ea, std::nullopt, std::nullopt));
    }
    HostSignature host_signature;
    std::string lower_reason;
    if (!lower_signature(entry.abi, &host_signature, &lower_reason)) {
        return fail(diagnostic,
                    make_diag(kDiagCodeAbiMissing, "function_abi",
                              std::move(lower_reason), entry.ea,
                              std::nullopt, std::nullopt));
    }

    // Entry/analysis field-level binding (no byte/instruction fallback).
    if (entry.ea == 0 || analysis.function_ea == 0 ||
        analysis.function_ea != entry.ea) {
        return fail(
            diagnostic,
            make_diag(kDiagCodeLayoutMismatch, "function_identity",
                      "analysis.function_ea does not match entry.ea",
                      entry.ea, std::nullopt, std::nullopt));
    }
    if (!window_matches_entry(analysis, entry)) {
        return fail(
            diagnostic,
            make_diag(kDiagCodeLayoutMismatch, "function_window",
                      "analysis.normal_ranges do not match entry.ranges",
                      entry.ea, std::nullopt, std::nullopt));
    }

    // Call-plan completeness (after binding, before shared validation).
    if (!validate_call_plans(entry, analysis, inputs.calls, diagnostic)) {
        return false;
    }

    // Shared generation validation: exactly one call, with the entry ABI
    // forced as the validation ABI.
    GenerationValidationInputs validation = inputs.validation;
    validation.abi = &entry.abi;
    GenerationValidationFailure failure;
    if (!validate_generation_inputs(analysis, validation, &failure)) {
        return map_validation_failure(entry, analysis, failure, diagnostic);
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
    config.header_comments = inputs.header_comments;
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
