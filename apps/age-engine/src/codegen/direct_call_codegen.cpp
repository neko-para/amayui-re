// Module 03 slice S2a-2: T0 direct guest call -> typed host call. See the
// header comment for the closed table, diagnostics and failure semantics.
#include "codegen/direct_call_codegen.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/abi_facts.h"
#include "codegen/call_facts.h"
#include "codegen/cfg_emitter.h"
#include "codegen/classify.h"
#include "codegen/emit_util.h"
#include "codegen/generation_validation.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::AbiClass;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostParam;
using age::engine::abi::HostSignature;
using age::engine::abi::HostValueType;
using age::engine::abi::kUnknownAbi;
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
    shape.loc.reg = Reg::NONE;
    shape.loc.reg_hi = Reg::NONE;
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
    constraints.ret_regs = RegSet::of(Reg::EAX);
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
            p.size != 4 || p.loc.size != 4 || p.loc.reg != Reg::NONE ||
            p.loc.reg_hi != Reg::NONE || p.loc.reg_width != 32 ||
            p.is_this) {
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

// Validate the shared ABI shape and cleanup fields for a caller or target.
// `kind` ("caller"/"target") is only a diagnostic label.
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
        if (reg == Reg::NONE || reg == Reg::EBP || reg == Reg::ESP) {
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

// Lower a GuestAbi to the base-first host signature and check the closed host
// shape used by this slice (U32 return, base first, U32 guest stack params).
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

// Map the shared CFG emitter's structured failure to this slice's emit-phase
// diagnostic. The emitter never sees this vocabulary.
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
            return reject(kDiagCodeLayoutMismatch, "direct_call_plan",
                          "CallDirect at " + detail::format_ea(error.insn_ea) +
                              " has no valid CfgCallEmit plan (missing plan or "
                              "not a fully qualified lift_fn symbol)");
        case CfgEmitErrorKind::kCallArgUnsupported:
            return reject(kDiagCodeFormUnsupported, "direct_call_arg",
                          "CallDirect argument register is not available to "
                          "the emitter");
        case CfgEmitErrorKind::kCallReturnRegisterMissing:
            return reject(kDiagCodeAbiMissing, "direct_call_return_register",
                          "CallDirect requires r_eax in local_registers");
        case CfgEmitErrorKind::kStructuralUnsupported:
            return reject(kDiagCodeFormUnsupported, "direct_call_structure",
                          "structural form is outside the direct-call table");
        case CfgEmitErrorKind::kRoleUnsupported:
            return reject(kDiagCodeFormUnsupported, "direct_call_role",
                          "instruction role is outside the direct-call table");
        case CfgEmitErrorKind::kRetImmMismatch:
            return reject(kDiagCodeLayoutMismatch, "direct_call_ret_imm",
                          "ret immediate does not match ABI "
                          "cleanup.ret_imm_bytes");
        case CfgEmitErrorKind::kStackArgUnmapped:
            return reject(kDiagCodeLayoutMismatch, "direct_call_stack_arg",
                          "stack-argument read does not map to a declared "
                          "caller ABI parameter");
        case CfgEmitErrorKind::kCalleeSavedSaveUnsupported:
        case CfgEmitErrorKind::kCalleeSavedRestoreUnsupported:
            return reject(kDiagCodeFormUnsupported, "direct_call_save",
                          "callee-saved save/restore has no configured slot");
        case CfgEmitErrorKind::kMovSourceUnsupported:
        case CfgEmitErrorKind::kOperandNotValueSource:
        case CfgEmitErrorKind::kJccConditionUnsupported:
        case CfgEmitErrorKind::kMovzxShape:
        case CfgEmitErrorKind::kReturnKindUnsupported:
        case CfgEmitErrorKind::kUnknownOp:
        case CfgEmitErrorKind::kInternalWriterFailure:
        case CfgEmitErrorKind::kNone:
            return reject(kDiagCodeFormUnsupported, "direct_call_emit",
                          "instruction form is outside the direct-call "
                          "emission table");
    }
    return reject(kDiagCodeFormUnsupported, "direct_call_emit",
                  "unknown emitter failure");
}

}  // namespace

std::string generated_function_symbol(const FunctionEntry& entry) {
    return "age::engine::generated::lift_fn_" +
           std::to_string(entry.module) + "_" +
           detail::format_ea(entry.ea).substr(2);
}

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

    // Resolve every direct call against an exact FunctionTable entry and build
    // the CfgCallEmit plan. The target ABI is read strictly from the per-entry
    // target->abi (never from a canonical/cached shape).
    std::vector<CfgCallEmit> plan;
    plan.reserve(analysis.facts.direct_calls.size());
    for (const DirectCallFact& fact : analysis.facts.direct_calls) {
        const guest_ea call_ea = fact.call_ea;
        auto fail_at = [&](guest_ea at, const char* mnemonic, const char* code,
                           const char* form, std::string why) {
            return fail(diagnostic,
                        make_diag(code, form, std::move(why), entry.ea, at,
                                  std::string(mnemonic)));
        };
        auto fail_call = [&](const char* code, const char* form,
                             std::string why) {
            return fail_at(call_ea, "call", code, form, std::move(why));
        };

        const FunctionEntry* target = functions.find_by_ea(fact.target_ea);
        if (target == nullptr) {
            return fail_call(kDiagCodeTargetUnresolved, "direct_call_target",
                             "direct call target " +
                                 detail::format_ea(fact.target_ea) +
                                 " is not an exact FunctionTable entry");
        }
        if (!target->callable) {
            return fail_call(kDiagCodeTargetUnresolved, "direct_call_target",
                             "direct call target " +
                                 detail::format_ea(fact.target_ea) +
                                 " is not callable");
        }
        if (target->kind != age::engine::abi::FnKind::GuestFunction) {
            return fail_call(kDiagCodeTargetUnresolved, "direct_call_target",
                             "direct call target " +
                                 detail::format_ea(fact.target_ea) +
                                 " is not a GuestFunction");
        }
        bool special = false;
        for (guest_ea special_ea : special_target_ea) {
            if (special_ea == target->ea) {
                special = true;
                break;
            }
        }
        if (special) {
            return fail_call(
                kDiagCodeTargetUnresolved, "direct_call_special_target",
                "direct call target " + detail::format_ea(target->ea) +
                    " is in special_target_ea (06 helper/route target)");
        }
        if (target->abi_id == kUnknownAbi ||
            target->abi.id != target->abi_id) {
            return fail_call(kDiagCodeAbiMissing, "direct_call_target_abi",
                             "target ABI identity is missing or inconsistent "
                             "(abi_id/abi.id)");
        }
        u32 target_L = 0;
        std::string target_reason;
        if (!validate_call_abi(*target, "target", &target_L,
                               &target_reason)) {
            return fail_call(kDiagCodeAbiMissing, "direct_call_target_abi",
                             std::move(target_reason));
        }
        if (target->abi.writes !=
            RegSet::of(age::engine::abi::Reg::EAX)) {
            return fail_call(kDiagCodeAbiMissing, "direct_call_target_writes",
                             "target GuestAbi.writes must be {EAX}; got mask " +
                                 detail::format_u32_literal(
                                     target->abi.writes.mask()));
        }
        HostSignature target_signature;
        std::string target_lower_reason;
        if (!lower_signature(target->abi, &target_signature,
                             &target_lower_reason)) {
            return fail_call(kDiagCodeAbiMissing, "direct_call_target_lower",
                             std::move(target_lower_reason));
        }
        // The adjacent push cluster must cover exactly the declared stack
        // layout span L (fact.args[k] is the guest stack slot at 4*k). A
        // hole inside L is a surplus slot: it must be pushed so that the
        // guest stack shape / cleanup is right, but its value is ignored and
        // never becomes a host call argument. Pushes beyond L are rejected
        // (this slice does not model out-of-layout surplus).
        if (fact.args.size() * 4 != static_cast<std::size_t>(target_L)) {
            return fail_call(
                kDiagCodeAbiMissing, "direct_call_args",
                "direct call has " + std::to_string(fact.args.size()) +
                    " push slot(s) (" +
                    std::to_string(fact.args.size() * 4) +
                    " bytes); target stack layout L is " +
                    std::to_string(target_L) + " bytes (" +
                    std::to_string(target_L / 4u) +
                    " slot(s)); in-layout holes must be pushed and pushes "
                    "beyond L are rejected");
        }
        // Keep the call-argument GPR set to EAX/ECX/EDX for every pushed
        // argument, including surplus/hole slots (a tampered fact must fail
        // closed).
        for (std::size_t i = 0; i < fact.args.size(); ++i) {
            if (fact.args[i].kind == CallArgSource::Kind::Gpr) {
                const u8 gpr = static_cast<u8>(fact.args[i].gpr);
                if (gpr != static_cast<u8>(Gpr32::Eax) &&
                    gpr != static_cast<u8>(Gpr32::Ecx) &&
                    gpr != static_cast<u8>(Gpr32::Edx)) {
                    return fail_call(
                        kDiagCodeAbiMissing, "direct_call_args",
                        "direct call argument " + std::to_string(i) +
                            " uses a GPR outside the call-argument set "
                            "EAX/ECX/EDX");
                }
            }
        }
        // Host call arguments follow the target GuestAbi.params order and
        // take fact.args[stack_off / 4]; surplus slots are filtered out here
        // and never reach the host call.
        CfgCallEmit emit_plan;
        emit_plan.call_ea = fact.call_ea;
        emit_plan.symbol = generated_function_symbol(*target);
        emit_plan.args.reserve(target->abi.params.size());
        for (std::size_t i = 0; i < target->abi.params.size(); ++i) {
            const GuestParam& param = target->abi.params[i];
            if (param.loc.kind != Location::Kind::Stack ||
                (param.loc.stack_off % 4u) != 0u) {
                return fail_call(kDiagCodeAbiMissing, "direct_call_args",
                                 "target argument " + std::to_string(i) +
                                     " is not a 4-byte-aligned stack slot");
            }
            const std::size_t slot =
                static_cast<std::size_t>(param.loc.stack_off / 4u);
            if (slot >= fact.args.size()) {
                return fail_call(
                    kDiagCodeAbiMissing, "direct_call_args",
                    "target argument " + std::to_string(i) + " stack_off " +
                        std::to_string(param.loc.stack_off) +
                        " is outside the pushed call layout");
            }
            emit_plan.args.push_back(fact.args[slot]);
        }
        // Cleanup agreement between the call fact and the target ABI. The
        // target ABI shape check above already compared ret_imm_bytes with
        // the target layout L; the explicit comparisons below keep the
        // call-site rule self-contained. L counts in-layout hole slots.
        if (target->abi.cleanup.owner == CleanupOwner::Caller) {
            // A zero-layout call has no immediate add esp cleanup in normal
            // source. For Caller cleanup: ret_imm stays 0; a non-zero layout
            // requires exactly one immediate add esp of L bytes; a zero
            // layout accepts no cleanup instruction or add esp,0 (a non-zero
            // cleanup with a zero-layout target is rejected).
            const bool cleanup_ok =
                target_L == 0
                    ? (!fact.has_cleanup || fact.cleanup_bytes == 0)
                    : (fact.has_cleanup && fact.cleanup_bytes == target_L);
            if (!cleanup_ok || target->abi.cleanup.ret_imm_bytes != 0) {
                return fail_at(
                    fact.has_cleanup ? fact.cleanup_ea : call_ea,
                    fact.has_cleanup ? "add" : "call",
                    kDiagCodeLayoutMismatch, "direct_call_cleanup",
                    "target Caller cleanup requires ret_imm 0 and, for "
                    "non-zero stack arguments, one immediate add esp," +
                        std::to_string(target_L) +
                        " after the call (zero stack arguments accept no add "
                        "esp or add esp,0 and reject a non-zero cleanup)");
            }
        } else {
            if (fact.has_cleanup ||
                target->abi.cleanup.ret_imm_bytes != target_L) {
                return fail_at(
                    fact.has_cleanup ? fact.cleanup_ea : call_ea,
                    fact.has_cleanup ? "add" : "call",
                    kDiagCodeLayoutMismatch, "direct_call_cleanup",
                    "target Callee cleanup requires no add esp after the call "
                    "and ret_imm " +
                        std::to_string(target_L));
            }
        }
        plan.push_back(std::move(emit_plan));
    }

    // Caller checks through the shared generation-validation entry (R2 S1b):
    // empty entry_live_in, exit_writes == caller ABI writes, exit_writes
    // contains EAX, stack_arg_reads map to caller ABI stack params,
    // return_defs contains EAX on every normal return, and the per-instruction
    // flags/local/GPR/post-restore definedness facts. The legacy T0 caller has
    // no register parameters, so allowed_entry_live_in is empty.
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
    GenerationValidationFailure failure;
    if (!validate_generation_inputs(analysis, validation, &failure)) {
        if (failure.kind == GenerationValidationFailureKind::WholeFunction) {
            const WholeFunctionViolation& violation = failure.whole;
            switch (violation.kind) {
                case WholeFunctionViolationKind::kEntryLiveIn:
                    return fail(
                        diagnostic,
                        make_diag(kDiagCodeUndefValueUse,
                                  "direct_call_entry_live_in",
                                  "caller has a GPR read before write; the "
                                  "stack-only caller ABI has no register "
                                  "parameters",
                                  entry.ea, std::nullopt, std::nullopt));
                case WholeFunctionViolationKind::kExitWrites:
                case WholeFunctionViolationKind::kExitWritesRequireEax:
                    return fail(
                        diagnostic,
                        make_diag(
                            kDiagCodeAbiMissing, "direct_call_abi_writes",
                            "caller requires GuestAbi.writes to equal the "
                            "analyzed exit_writes and to contain EAX; "
                            "abi.writes mask=" +
                                detail::format_u32_literal(
                                    violation.expected.mask()) +
                                " facts.exit_writes mask=" +
                                detail::format_u32_literal(
                                    violation.actual.mask()),
                            entry.ea, std::nullopt, std::nullopt));
                case WholeFunctionViolationKind::kStackArgUnmapped:
                    return fail(
                        diagnostic,
                        make_diag(kDiagCodeLayoutMismatch,
                                  "direct_call_stack_arg",
                                  "caller stack-argument read [ebp+" +
                                      std::to_string(violation.stack_arg_disp) +
                                      "] does not map to a declared caller ABI "
                                      "stack parameter",
                                  entry.ea, std::nullopt, std::nullopt));
                default:
                    return fail(
                        diagnostic,
                        make_diag(kDiagCodeAbiMissing, "direct_call_abi",
                                  "caller whole-function check failed",
                                  entry.ea, std::nullopt, std::nullopt));
            }
        }
        if (failure.kind ==
            GenerationValidationFailureKind::ReturnDefsMissingEax) {
            return fail(
                diagnostic,
                make_diag(kDiagCodeUndefValueUse, "direct_call_return_defs",
                          "caller return path(s) do not all define EAX",
                          entry.ea, std::nullopt, std::nullopt));
        }
        // Preserve the legacy direct-call form names; the insn EA is now the
        // exact offending instruction from the analysis facts.
        const char* form = "direct_call_emit";
        switch (failure.kind) {
            case GenerationValidationFailureKind::FlagsReadBeforeWrite:
                form = "direct_call_entry_flags";
                break;
            case GenerationValidationFailureKind::LocalReadBeforeWrite:
                form = "direct_call_local";
                break;
            case GenerationValidationFailureKind::GprReadBeforeWrite:
                form = "direct_call_gpr";
                break;
            case GenerationValidationFailureKind::GprReadAfterRestore:
            case GenerationValidationFailureKind::GprWriteAfterRestore:
                form = "direct_call_after_restore";
                break;
            default:
                break;
        }
        std::optional<guest_ea> insn_ea;
        if (failure.insn_ea != 0) {
            insn_ea = failure.insn_ea;
        }
        return fail(
            diagnostic,
            make_diag(kDiagCodeUndefValueUse, form,
                      "caller consumes a value that is not must-defined on "
                      "every path in the shared analysis facts",
                      entry.ea, insn_ea, std::nullopt));
    }

    HostSignature host_signature;
    std::string lower_reason;
    if (!lower_signature(entry.abi, &host_signature, &lower_reason)) {
        return fail(diagnostic,
                    make_diag(kDiagCodeAbiMissing, "direct_call_abi",
                              std::move(lower_reason), entry.ea, std::nullopt,
                              std::nullopt));
    }

    // The flags entry-live undefined-value check is now part of the shared
    // generation validation above (with the precise instruction EA). flag_plan
    // is still consumed by the emitter.
    CfgFlagsPlan flag_plan = analyze_cfg_flags(analysis.cfg);

    const std::string fn_name = "lift_fn_" +
                                std::to_string(entry.module) + "_" +
                                detail::format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;

    CfgEmitterConfig config;
    config.symbol = symbol;
    config.function_name = fn_name;
    config.header_comments = {
        out::CommentLine{"guest fn " + detail::format_ea(entry.ea) +
                         " (03-S2a-2 T0 direct guest call; host params from "
                         "stack args; no guest stack state)"},
    };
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
    config.calls = std::move(plan);

    CfgEmitter emitter(entry.abi, host_signature, analysis.cfg, flag_plan,
                       std::move(config));
    CfgEmitError emit_error;
    if (!emitter.emit(out, &emit_error)) {
        return map_emit_error(entry, emit_error, diagnostic);
    }
    return true;
}

}  // namespace age::engine::codegen
