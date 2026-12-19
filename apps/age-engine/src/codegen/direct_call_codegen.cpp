// Module 03 slice S2a-2: T0 direct guest call -> typed host call. See the
// header comment for the closed table, diagnostics and failure semantics.
//
// R3 S2: this legacy adapter is now thin. It keeps only the out==nullptr /
// range / T0 caller ABI shape prechecks, analyze_function, the T0 precheck
// over the already-classified facts, the unique call_plan_resolver, the T0
// GenerateInputs.validation constraints, and the old diagnostic form mapping.
// The post-analysis core (entry ABI identity/lowering, entry/analysis
// binding, call-plan completeness, shared validate_generation_inputs, flags
// liveness, CfgEmitterConfig/CfgEmitter) lives in generate_function.
#include "codegen/direct_call_codegen.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/abi_facts.h"
#include "codegen/call_facts.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/classify.h"
#include "codegen/emit_util.h"
#include "codegen/function_codegen.h"
#include "codegen/generation_validation.h"
#include "codegen/leaf_codegen.h"
#include "codegen/out_model.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::AbiClass;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;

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

GuestParamShape i32_stack_param_shape(u16 stack_off) {
    GuestParamShape shape;
    shape.cls = AbiClass::I32;
    shape.size = 4;
    shape.is_this = false;
    shape.loc.kind = Location::Kind::Stack;
    shape.loc.reg = age::engine::abi::Reg::NONE;
    shape.loc.reg_hi = age::engine::abi::Reg::NONE;
    shape.loc.reg_width = 32;
    shape.loc.stack_off = stack_off;
    shape.loc.size = 4;
    return shape;
}

// Structural shape expectations for a caller/target ABI. Parameters are
// expected to be I32 Stack(size 4) slots, index i, is_this=false; the
// declared stack_off is carried through unchanged here and its alignment /
// strict order / non-overlap is checked separately by
// stack_argument_layout() (holes are allowed). `check_this` is off (no this
// parameter is accepted; this_unused may be true or false). Cleanup is
// checked separately because its ret_imm depends on the caller/target cleanup
// owner.
AbiShapeConstraints param_constraints(const GuestAbi& abi) {
    AbiShapeConstraints constraints;
    constraints.require_direct_arg_area = true;
    constraints.check_this = false;
    constraints.params_count = abi.params.size();
    constraints.params.resize(abi.params.size());
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        constraints.params[i] = i32_stack_param_shape(
            abi.params[i].loc.stack_off);
    }
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(age::engine::abi::Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.check_cleanup = false;
    return constraints;
}

std::string shape_violation_text(const AbiShapeViolation& violation) {
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return "abi identity is kUnknownAbi";
        case AbiShapeViolationKind::kAbiIdMismatch:
            return "abi.id does not equal entry.abi_id";
        case AbiShapeViolationKind::kArgAreaMode:
            return "ArgAreaMode is not Direct";
        case AbiShapeViolationKind::kThis:
            return "this metadata is not accepted";
        case AbiShapeViolationKind::kParamCount:
            return "params_count does not match the declared parameter list";
        case AbiShapeViolationKind::kParam:
            return "parameter " + std::to_string(violation.param_index) +
                   " is not I32/size 4/Stack/is_this=false/index i";
        case AbiShapeViolationKind::kRetKind:
            return "return kind is not I32";
        case AbiShapeViolationKind::kRetValueClass:
            return "return value_cls is not I32";
        case AbiShapeViolationKind::kRetRegs:
            return "return regs is not {EAX}";
        case AbiShapeViolationKind::kRetWidth:
            return "return width_bits is not 32";
        case AbiShapeViolationKind::kCleanupCombined:
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return "cleanup metadata mismatch";
        case AbiShapeViolationKind::kNone:
            return "unexpected shape violation";
    }
    return "unexpected shape violation";
}

// Validate the declared stack-argument layout and compute its span L.
//
// Every parameter must be an I32 / size 4 / Stack slot (reg NONE, reg_hi NONE,
// width 32) with index i and is_this=false. Declared stack_off values must be
// 4-byte aligned and strictly increasing / non-overlapping in params order:
// stack_off[i] >= stack_off[i-1] + 4. Gaps are allowed (they are holes inside
// the layout, not compacted). L = max(stack_off + 4) over the parameter list,
// or 0 when there are no parameters. L > 0xFFFF is rejected because
// Cleanup.ret_imm_bytes is a u16.
bool stack_argument_layout(const GuestAbi& abi, u32* bytes_out,
                           std::string* reason) {
    u32 bytes = 0;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& p = abi.params[i];
        if (p.index != static_cast<u16>(i) ||
            p.loc.kind != Location::Kind::Stack || p.cls != AbiClass::I32 ||
            p.size != 4 || p.loc.size != 4 ||
            p.loc.reg != age::engine::abi::Reg::NONE ||
            p.loc.reg_hi != age::engine::abi::Reg::NONE ||
            p.loc.reg_width != 32 || p.is_this) {
            *reason = "parameter " + std::to_string(i) +
                      " is not I32/size 4/Stack(reg NONE,width 32)/"
                      "is_this=false/index i";
            return false;
        }
        const u32 off = p.loc.stack_off;
        if ((off % 4u) != 0u) {
            *reason = "parameter " + std::to_string(i) + " stack_off " +
                      std::to_string(off) + " is not 4-byte aligned";
            return false;
        }
        if (i > 0) {
            const u32 prev = abi.params[i - 1].loc.stack_off;
            if (off < prev + 4u) {
                *reason = "parameter " + std::to_string(i) + " stack_off " +
                          std::to_string(off) +
                          " overlaps or precedes parameter " +
                          std::to_string(i - 1) + " stack_off " +
                          std::to_string(prev) +
                          " (stack_off must be strictly increasing)";
                return false;
            }
        }
        const u32 end = off + 4u;
        if (end > bytes) {
            bytes = end;
        }
    }
    if (bytes > 0xFFFFu) {
        *reason = "stack argument layout " + std::to_string(bytes) +
                  " bytes exceeds 0xFFFF (cleanup.ret_imm_bytes is a u16)";
        return false;
    }
    *bytes_out = bytes;
    return true;
}

// T0 legacy caller ABI shape/cleanup precheck. T0 target ABI constraints are
// the resolver's CallResolutionConstraints; the entry ABI identity/lowering
// is checked by generate_function.
bool validate_call_abi(const FunctionEntry& entry, const char* kind,
                       u32* arg_bytes_out, std::string* reason) {
    const GuestAbi& abi = entry.abi;
    const std::string prefix = std::string(kind) + " ";
    const AbiShapeConstraints constraints = param_constraints(abi);
    AbiShapeViolation violation;
    if (!validate_abi_shape(entry, constraints, &violation)) {
        *reason = prefix + "ABI shape: " + shape_violation_text(violation);
        return false;
    }
    u32 arg_bytes = 0;
    std::string layout_reason;
    if (!stack_argument_layout(abi, &arg_bytes, &layout_reason)) {
        *reason = prefix + "stack argument layout: " + layout_reason;
        return false;
    }
    if (abi.cleanup.owner != CleanupOwner::Caller &&
        abi.cleanup.owner != CleanupOwner::Callee) {
        *reason = prefix + "cleanup owner must be Caller or Callee";
        return false;
    }
    if (!abi.cleanup.unique_ret || abi.cleanup.normal_ret_count != 1) {
        *reason = prefix + "cleanup requires unique_ret and normal_ret_count 1";
        return false;
    }
    const u16 expected_ret_imm =
        abi.cleanup.owner == CleanupOwner::Caller ? static_cast<u16>(0u)
                                                  : static_cast<u16>(arg_bytes);
    if (abi.cleanup.ret_imm_bytes != expected_ret_imm) {
        *reason = prefix + "cleanup.ret_imm_bytes " +
                  std::to_string(abi.cleanup.ret_imm_bytes) +
                  " does not match the argument layout (expected " +
                  std::to_string(expected_ret_imm) + ")";
        return false;
    }
    *arg_bytes_out = arg_bytes;
    return true;
}

// Registers that an ABI declares as incoming register parameters. The legacy
// T0 caller ABI is stack-only, so this is empty there; deriving it keeps the
// shared GPR-definedness check correct for register-parameter ABIs. EBP/ESP
// are never allowed as an entry live-in.
abi::RegSet caller_register_parameter_regs(const GuestAbi& abi) {
    abi::RegSet allowed;
    auto add = [&allowed](Reg reg) {
        if (reg == age::engine::abi::Reg::NONE ||
            reg == age::engine::abi::Reg::EBP ||
            reg == age::engine::abi::Reg::ESP) {
            return;
        }
        allowed.add(reg);
    };
    for (const GuestParam& param : abi.params) {
        if (param.loc.kind == Location::Kind::Reg) {
            add(param.loc.reg);
        } else if (param.loc.kind == Location::Kind::RegPair) {
            add(param.loc.reg);
            add(param.loc.reg_hi);
        }
    }
    return allowed;
}

bool validate_entry_range(const FunctionEntry& entry,
                          std::span<const u8> code, guest_ea code_base,
                          Diagnostic* diagnostic) {
    const char* form = "function_range";
    if (entry.ea == 0) {
        return fail(diagnostic,
                    make_diag(kDiagCodeLayoutMismatch, "function_ea",
                              "direct call codegen requires a non-zero function "
                              "EA; 0 is the reserved null guest_fn32",
                              entry.ea, std::nullopt, std::nullopt));
    }
    // Legacy degenerate path: empty code with one zero-length NormalBody range
    // at entry.ea used to reach analyze_function and fail there with
    // gen.decode_error. Keep that behavior by letting analyze_function decide.
    const bool legacy_empty_zero_range =
        code.empty() && entry.ranges.size() == 1 &&
        entry.ranges.front().role == RangeRole::NormalBody &&
        entry.ranges.front().begin == entry.ea &&
        entry.ranges.front().end == entry.ea;
    if (!legacy_empty_zero_range) {
        std::string range_reason;
        if (!validate_normal_ranges(code, entry.ea, entry.ranges,
                                    &range_reason)) {
            return fail(diagnostic,
                        make_diag(kDiagCodeLayoutMismatch, form,
                                  std::move(range_reason), entry.ea,
                                  std::nullopt, std::nullopt));
        }
    }
    if (code_base != entry.ea) {
        return fail(diagnostic,
                    make_diag(kDiagCodeLayoutMismatch, "code_base",
                              "direct call codegen requires code_base == "
                              "entry.ea; code_base=" +
                                  detail::format_ea(code_base) +
                                  " entry.ea=" + detail::format_ea(entry.ea),
                              entry.ea, std::nullopt, std::nullopt));
    }
    return true;
}

// Map the resolver's structured error to this legacy adapter's old
// direct_call_* code/form/EA/mnemonic vocabulary. The resolver itself never
// emits legacy diagnostic words.
bool map_resolution_error(const FunctionEntry& entry,
                          const CallResolutionError& error,
                          Diagnostic* diagnostic) {
    auto reject_call = [&](const char* code, const char* form,
                           std::string reason) {
        return fail(diagnostic,
                    make_diag(code, form, std::move(reason), entry.ea,
                              error.call_ea, error.mnemonic));
    };
    switch (error.kind) {
        case CallResolutionError::Kind::TargetUnresolved:
        case CallResolutionError::Kind::TargetNotCallable:
        case CallResolutionError::Kind::TargetNotGuestFunction:
            return reject_call(kDiagCodeTargetUnresolved, "direct_call_target",
                               error.reason);
        case CallResolutionError::Kind::SpecialTarget:
            return reject_call(kDiagCodeTargetUnresolved,
                               "direct_call_special_target", error.reason);
        case CallResolutionError::Kind::TargetAbiMissing:
            return reject_call(kDiagCodeAbiMissing, "direct_call_target_abi",
                               error.reason);
        case CallResolutionError::Kind::TargetAbiWrites:
            return reject_call(kDiagCodeAbiMissing, "direct_call_target_writes",
                               error.reason);
        case CallResolutionError::Kind::TargetLoweringFailed:
            return reject_call(kDiagCodeAbiMissing, "direct_call_target_lower",
                               error.reason);
        case CallResolutionError::Kind::ArgsShape:
            return reject_call(kDiagCodeAbiMissing, "direct_call_args",
                               error.reason);
        case CallResolutionError::Kind::CleanupMismatch: {
            const guest_ea at =
                error.has_cleanup ? error.cleanup_ea : error.call_ea;
            return fail(diagnostic,
                        make_diag(kDiagCodeLayoutMismatch,
                                  "direct_call_cleanup", error.reason,
                                  entry.ea, at, error.mnemonic));
        }
        case CallResolutionError::Kind::NoUsableCallPlan:
            return reject_call(kDiagCodeFormUnsupported,
                               "direct_call_structure", error.reason);
        case CallResolutionError::Kind::None:
        case CallResolutionError::Kind::InvalidInput:
            return reject_call(kDiagCodeFormUnsupported, "direct_call_emit",
                               error.reason);
    }
    return reject_call(kDiagCodeFormUnsupported, "direct_call_emit",
                       "unknown call resolution failure");
}

// Map a failure produced by generate_function back to the legacy adapter's
// old form vocabulary. Codes and EAs are unchanged; only the form spelling is
// transitional (R4b deletes this adapter).
void map_generation_diagnostic(const Diagnostic* source,
                               Diagnostic* diagnostic) {
    if (source == nullptr || diagnostic == nullptr) {
        return;
    }
    Diagnostic mapped = *source;
    if (mapped.form.has_value()) {
        const std::string& form = *mapped.form;
        const char* legacy = nullptr;
        if (form == "function_result") {
            legacy = "direct_call_result";
        } else if (form == "function_abi") {
            legacy = "direct_call_abi";
        } else if (form == "function_abi_writes") {
            legacy = "direct_call_abi_writes";
        } else if (form == "function_entry_live_in") {
            legacy = "direct_call_entry_live_in";
        } else if (form == "function_stack_arg") {
            legacy = "direct_call_stack_arg";
        } else if (form == "function_ret_imm") {
            legacy = "direct_call_ret_imm";
        } else if (form == "flags_undefined") {
            legacy = "direct_call_entry_flags";
        } else if (form == "local_undefined") {
            legacy = "direct_call_local";
        } else if (form == "gpr_undefined") {
            legacy = "direct_call_gpr";
        } else if (form == "gpr_after_restore") {
            legacy = "direct_call_after_restore";
        } else if (form == "return_defs") {
            legacy = "direct_call_return_defs";
        } else if (form == "function_call_plan") {
            legacy = "direct_call_plan";
        } else if (form == "function_call_arg") {
            legacy = "direct_call_arg";
        } else if (form == "function_return_register") {
            legacy = "direct_call_return_register";
        } else if (form == "function_structure") {
            legacy = "direct_call_structure";
        } else if (form == "function_role") {
            legacy = "direct_call_role";
        } else if (form == "function_save") {
            legacy = "direct_call_save";
        } else if (form == "function_emit") {
            legacy = "direct_call_emit";
        }
        if (legacy != nullptr) {
            mapped.form = legacy;
        }
    }
    *diagnostic = std::move(mapped);
}

}  // namespace

bool generate_direct_call_function(
    const FunctionEntry& entry, std::span<const u8> code, guest_ea code_base,
    const age::engine::abi::FunctionTable& functions, LeafCodegenResult* out,
    Diagnostic* diagnostic, std::span<const guest_ea> special_target_ea) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diag(kDiagCodeFormUnsupported, "direct_call_result",
                              "direct call codegen requires a non-null output "
                              "pointer",
                              entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_entry_range(entry, code, code_base, diagnostic)) {
        return false;
    }
    u32 caller_arg_bytes = 0;
    std::string reason;
    if (!validate_call_abi(entry, "caller", &caller_arg_bytes, &reason)) {
        return fail(diagnostic,
                    make_diag(kDiagCodeAbiMissing, "direct_call_abi",
                              std::move(reason), entry.ea, std::nullopt,
                              std::nullopt));
    }
    (void)caller_arg_bytes;

    FunctionAnalysis analysis;
    if (!analyze_function(
            code, entry.ea,
            std::span<const CodeRange>(entry.ranges.data(),
                                       entry.ranges.size()),
            &analysis, diagnostic)) {
        return false;
    }

    // R2 S2a legacy T0 adapter precheck (legacy-only; removed with the adapter
    // in R4b). The unified analyzer accepts the union of the shared table and
    // the EH-frame facts table; the T0 emitter only supports the old shared
    // subset. This filter consumes the already-classified facts/call_sites
    // (never re-decodes or re-parses) and fails closed with the legacy
    // gen.form_unsupported / instruction EA.
    {
        auto reject_insn = [&](const ValidatedInsn& validated,
                               const char* form, std::string why) {
            return fail(
                diagnostic,
                make_diag(kDiagCodeFormUnsupported, form, std::move(why),
                          entry.ea, validated.insn.ea,
                          validated.insn.mnemonic.empty()
                              ? std::nullopt
                              : std::optional<std::string>(
                                    validated.insn.mnemonic)));
        };
        for (const CallSiteFact& site : analysis.facts.call_sites) {
            if (site.kind != CallTargetKind::Direct) {
                return fail(
                    diagnostic,
                    make_diag(kDiagCodeFormUnsupported,
                              "direct_call_structure",
                              "indirect call target is outside the T0 "
                              "direct-call adapter table",
                              entry.ea, site.ea, std::string("call")));
            }
        }
        std::vector<guest_ea> consumed_push_eas;
        for (const CallSiteFact& site : analysis.facts.call_sites) {
            for (const CallArgFact& arg : site.args) {
                consumed_push_eas.push_back(arg.source_ea);
            }
        }
        std::vector<guest_ea> restore_eas;
        for (const SavedRestored& saved : analysis.facts.saved_restored) {
            for (guest_ea ea : saved.restore_eas) {
                restore_eas.push_back(ea);
            }
        }
        for (const ValidatedInsn& validated : analysis.insns) {
            const InsnEffects& eff = validated;
            if (eff.is_lea) {
                return reject_insn(validated, "direct_call_structure",
                                   "lea is outside the T0 direct-call "
                                   "adapter table");
            }
            if (eff.is_fs0) {
                return reject_insn(validated, "direct_call_structure",
                                   "fs:[0] is outside the T0 direct-call "
                                   "adapter table");
            }
            if (eff.is_16bit_test) {
                return reject_insn(validated, "direct_call_structure",
                                   "16-bit test is outside the T0 direct-call "
                                   "adapter table");
            }
            if (eff.is_xor_ebp) {
                return reject_insn(validated, "direct_call_structure",
                                   "GS-cookie xor is outside the T0 "
                                   "direct-call adapter table");
            }
            if (eff.is_mov_reg_esp) {
                return reject_insn(validated, "direct_call_structure",
                                   "mov r32,esp is outside the T0 direct-call "
                                   "adapter table");
            }
            if (eff.is_mov_mem_ebp_esp) {
                return reject_insn(validated, "direct_call_structure",
                                   "mov [mem],esp is outside the T0 direct-call "
                                   "adapter table");
            }
            if (eff.mem.has_value()) {
                const ValidatedMemAccess& mem = *eff.mem;
                if (mem.read && mem.write) {
                    return reject_insn(validated, "direct_call_structure",
                                       "read-modify-write memory is outside "
                                       "the T0 direct-call adapter table");
                }
                if (mem.write) {
                    if (mem.kind != ValidatedMemKind::StackLocal) {
                        return reject_insn(validated, "direct_call_structure",
                                           "non-local memory write is outside "
                                           "the T0 direct-call adapter table");
                    }
                } else if (mem.kind == ValidatedMemKind::FrameIndexed ||
                           mem.kind == ValidatedMemKind::FrameOther ||
                           mem.kind == ValidatedMemKind::Absolute) {
                    return reject_insn(validated, "direct_call_structure",
                                       "EBP-indexed/frame-other/absolute memory "
                                       "is outside the T0 direct-call adapter "
                                       "table");
                }
            }
            if (eff.is_push && eff.structure == StructuralKind::PushCallArg) {
                bool consumed = false;
                for (guest_ea ea : consumed_push_eas) {
                    if (ea == validated.insn.ea) {
                        consumed = true;
                        break;
                    }
                }
                if (!consumed) {
                    return reject_insn(validated, "direct_call_structure",
                                       "body push is not part of an adjacent "
                                       "direct-call argument cluster");
                }
            }
            if (eff.is_pop &&
                eff.structure != StructuralKind::PopEbp) {
                bool restore = eff.structure ==
                               StructuralKind::PopCalleeSaved;
                if (restore) {
                    bool found = false;
                    for (guest_ea ea : restore_eas) {
                        if (ea == validated.insn.ea) {
                            found = true;
                            break;
                        }
                    }
                    restore = found;
                }
                if (!restore) {
                    return reject_insn(validated, "direct_call_structure",
                                       "value pop is outside the T0 "
                                       "direct-call adapter table");
                }
            }
            if (eff.is_add_esp_imm &&
                eff.structure != StructuralKind::AddEspImm) {
                return reject_insn(validated, "direct_call_structure",
                                   "add esp,imm is not a direct-call cleanup");
            }
        }
    }

    // Resolve every direct call through the unique resolver (the only
    // FunctionTable / target-ABI reader). The resolver iterates
    // analysis.facts.call_sites, builds CallEmitPlan and returns a structured
    // error; this adapter only supplies the legacy T0 constraints and maps the
    // error to its old diagnostic vocabulary.
    CallResolutionConstraints constraints;
    constraints.special_target_ea = special_target_ea;
    constraints.require_target_writes_eax = true;
    constraints.require_t0_arg_gprs = true;
    constraints.require_t0_abi_shape = true;
    CallResolutionInputs resolution_inputs{entry, analysis, functions};
    std::vector<CallEmitPlan> plan;
    CallResolutionError resolution_error;
    if (!resolve_call_plans(resolution_inputs, constraints, &plan,
                            &resolution_error)) {
        return map_resolution_error(entry, resolution_error, diagnostic);
    }

    // The legacy T0 validation inputs. The shared generation validation is
    // called exactly once inside generate_function; this adapter no longer
    // calls it directly. The legacy T0 caller has no register parameters, so
    // allowed_entry_live_in is empty (derived from the ABI).
    GenerationValidationInputs validation;
    validation.abi = &entry.abi;
    validation.whole.entry_live_in = RegSet{};
    validation.whole.require_exit_writes_equal_abi = true;
    validation.whole.require_exit_writes_contain_eax = true;
    validation.whole.require_stack_arg_reads_map_to_abi_params = true;
    validation.require_return_defs_contain_eax = true;
    // Legacy T0 narrow write view: canonical explicit non-call exit_writes plus
    // EAX when there is any direct call site (the fixed I32/EAX assumption).
    // Caller-saved clobber ECX/EDX stay out of this ABI evidence view.
    abi::RegSet legacy_exit_writes = analysis.facts.exit_writes;
    for (const CallSiteFact& site : analysis.facts.call_sites) {
        if (site.kind == CallTargetKind::Direct) {
            legacy_exit_writes.add(age::engine::abi::Reg::EAX);
            break;
        }
    }
    validation.exit_writes_view = &legacy_exit_writes;
    validation.enforce_gpr_definedness = true;
    validation.allowed_entry_live_in =
        caller_register_parameter_regs(entry.abi);

    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plan.data(), plan.size());
    inputs.header_comments = {
        out::CommentLine{"guest fn " + detail::format_ea(entry.ea) +
                         " (03-S2a-2 T0 direct guest call; host params from "
                         "stack args; no guest stack state)"},
    };
    inputs.validation = validation;

    if (!generate_function(entry, analysis, inputs, out, diagnostic)) {
        map_generation_diagnostic(diagnostic, diagnostic);
        return false;
    }
    return true;
}

}  // namespace age::engine::codegen
