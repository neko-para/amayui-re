// Module 03 R3 S2: the single generation entry. See the header comment for
// the contract, order and failure semantics.
#include "codegen/function_codegen.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/cfg_emitter.h"
#include "codegen/emit_util.h"
#include "codegen/function_identity.h"
#include "codegen/operand_shape.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "eh/eh_emit_plan.h"
#include "threads/frame_plan.h"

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
using age::engine::abi::RetKind;
using age::engine::abi::kUnknownAbi;

// The diagnostic string is the shared public contract (kDiagCodeFormUnsupported
// in result.h); no classifier header is needed here.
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
    // The current generation path supports only the I32/EAX/32 return shape.
    // Fail closed on other declared return registers instead of skipping the
    // return-definition requirement.
    if (abi.ret.kind != RetKind::I32 ||
        abi.ret.regs != abi::RegSet::of(abi::Reg::EAX)) {
        *reason = "caller ABI return is not the supported I32/EAX/32 shape";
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

// ---------------------------------------------------------------------------
// Caller ABI support contract (R4a-3).
//
// The current generator entry supports:
//   - Direct arg area; I32 return with value_cls I32, width 32, regs exactly
//     {EAX};
//   - I32/size 4 parameters in canonical order (index i), either a Stack slot
//     (reg NONE, reg_hi NONE, width 32, stack_off) or a Reg value parameter in
//     one of the six emitted value GPRs (EAX/ECX/EDX/EBX/ESI/EDI);
//   - F2a: an `is_this` parameter is accepted only as index 0 Reg ECX with
//     I32/size 4/width 32 metadata, and may be followed by Stack parameters
//     (this + stack). `this_loc`, when given, must be Reg ECX; a this
//     parameter requires this_loc=Reg ECX. `this_unused` is informational
//     (not checked here). Non-this Reg + Stack, this + another Reg, a this
//     outside index 0 or a duplicate Reg parameter fail closed;
//   - Stack params are 4-byte aligned, strictly increasing/non-overlapping
//     (holes are allowed), with span <= 0xFFFF; Reg/this params do not enter
//     the stack layout or the cleanup span;
//   - cleanup owner Caller or Callee, unique_ret=true, normal_ret_count=1 and
//     ret_imm_bytes consistent with the stack layout (Caller 0, Callee span).
// ---------------------------------------------------------------------------
struct CallerAbiFailure {
    enum class Kind : u8 { None, Shape, Layout, RetImm };
    Kind kind = Kind::None;
    std::string reason;
};

bool is_supported_value_gpr(abi::Reg reg) {
    switch (reg) {
        case abi::Reg::EAX:
        case abi::Reg::ECX:
        case abi::Reg::EDX:
        case abi::Reg::EBX:
        case abi::Reg::ESI:
        case abi::Reg::EDI:
            return true;
        default:
            return false;
    }
}

GuestParamShape i32_stack_param_shape(u16 stack_off) {
    GuestParamShape shape;
    shape.cls = AbiClass::I32;
    shape.size = 4;
    shape.is_this = false;
    shape.loc.kind = abi::Location::Kind::Stack;
    shape.loc.reg = abi::Reg::NONE;
    shape.loc.reg_hi = abi::Reg::NONE;
    shape.loc.reg_width = 32;
    shape.loc.stack_off = stack_off;
    shape.loc.size = 4;
    return shape;
}

GuestParamShape i32_reg_param_shape(const abi::GuestParam& param) {
    GuestParamShape shape;
    shape.cls = AbiClass::I32;
    shape.size = 4;
    shape.is_this = param.is_this;
    shape.loc = param.loc;
    shape.loc.reg_hi = abi::Reg::NONE;
    shape.loc.reg_width = 32;
    shape.loc.size = 4;
    return shape;
}

std::string caller_shape_violation_text(const AbiShapeViolation& violation) {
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
                   " is not a supported I32/size 4/index i Stack or value-GPR "
                   "parameter (is_this only at index 0 Reg ECX)";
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

bool check_caller_abi(const FunctionEntry& entry, CallerAbiFailure* failure) {
    const GuestAbi& abi = entry.abi;
    AbiShapeConstraints constraints;
    constraints.require_direct_arg_area = true;
    constraints.check_this = false;
    constraints.params_count = abi.params.size();
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = abi::RegSet::of(abi::Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.check_cleanup = false;
    bool saw_stack_param = false;
    bool saw_reg_param = false;
    bool saw_this_param = false;
    abi::RegSet seen_reg_params;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const abi::GuestParam& param = abi.params[i];
        if (param.loc.kind == abi::Location::Kind::Stack) {
            saw_stack_param = true;
            constraints.params.push_back(i32_stack_param_shape(
                param.loc.stack_off));
        } else if (param.loc.kind == abi::Location::Kind::Reg &&
                   is_supported_value_gpr(param.loc.reg)) {
            if (seen_reg_params.contains(param.loc.reg)) {
                failure->kind = CallerAbiFailure::Kind::Shape;
                failure->reason = "caller has a duplicate Reg parameter for "
                                  "one register";
                return false;
            }
            seen_reg_params.add(param.loc.reg);
            if (param.is_this) {
                if (i != 0 || param.loc.reg != abi::Reg::ECX) {
                    failure->kind = CallerAbiFailure::Kind::Shape;
                    failure->reason =
                        "caller this parameter must be index 0 Reg ECX";
                    return false;
                }
                if (saw_this_param) {
                    failure->kind = CallerAbiFailure::Kind::Shape;
                    failure->reason = "caller has more than one this parameter";
                    return false;
                }
                saw_this_param = true;
            } else {
                saw_reg_param = true;
            }
            constraints.params.push_back(i32_reg_param_shape(param));
        } else {
            failure->kind = CallerAbiFailure::Kind::Shape;
            failure->reason = "caller parameter " + std::to_string(i) +
                              " location is not a supported Stack slot or "
                              "value-GPR Reg parameter";
            return false;
        }
    }
    if (saw_stack_param && saw_reg_param) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason =
            "mixed Stack and non-this Reg caller parameters are not supported "
            "by the current generator";
        return false;
    }
    if (saw_this_param && saw_reg_param) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason =
            "a caller this parameter cannot coexist with another Reg "
            "parameter";
        return false;
    }
    if (abi.this_loc.kind != abi::Location::Kind::None &&
        (abi.this_loc.kind != abi::Location::Kind::Reg ||
         abi.this_loc.reg != abi::Reg::ECX ||
         abi.this_loc.reg_hi != abi::Reg::NONE ||
         abi.this_loc.reg_width != 32)) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason = "caller this_loc must be Reg ECX (or absent)";
        return false;
    }
    if (saw_this_param &&
        !(abi.this_loc.kind == abi::Location::Kind::Reg &&
          abi.this_loc.reg == abi::Reg::ECX)) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason = "a caller this parameter requires this_loc=Reg ECX";
        return false;
    }
    AbiShapeViolation violation;
    if (!validate_abi_shape(entry, constraints, &violation)) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason =
            "caller ABI shape: " + caller_shape_violation_text(violation);
        return false;
    }
    // Stack layout: 4-byte aligned, strictly increasing/non-overlapping in
    // parameter order; holes are allowed and count in the span L.
    u32 arg_bytes = 0;
    u32 prev_off = 0;
    bool have_prev = false;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const abi::GuestParam& param = abi.params[i];
        if (param.loc.kind != abi::Location::Kind::Stack) {
            continue;
        }
        const u32 off = param.loc.stack_off;
        if ((off % 4u) != 0u) {
            failure->kind = CallerAbiFailure::Kind::Layout;
            failure->reason = "caller parameter " + std::to_string(i) +
                              " stack_off " + std::to_string(off) +
                              " is not 4-byte aligned";
            return false;
        }
        if (have_prev && off < prev_off + 4u) {
            failure->kind = CallerAbiFailure::Kind::Layout;
            failure->reason = "caller parameter " + std::to_string(i) +
                              " stack_off " + std::to_string(off) +
                              " overlaps or precedes the previous stack_off " +
                              std::to_string(prev_off) +
                              " (stack_off must be strictly increasing)";
            return false;
        }
        prev_off = off;
        have_prev = true;
        const u32 end = off + 4u;
        if (end > arg_bytes) {
            arg_bytes = end;
        }
    }
    if (arg_bytes > 0xFFFFu) {
        failure->kind = CallerAbiFailure::Kind::Layout;
        failure->reason = "caller stack argument layout " +
                          std::to_string(arg_bytes) +
                          " bytes exceeds 0xFFFF (cleanup.ret_imm_bytes is a "
                          "u16)";
        return false;
    }
    if (abi.cleanup.owner != abi::CleanupOwner::Caller &&
        abi.cleanup.owner != abi::CleanupOwner::Callee) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason = "caller cleanup owner must be Caller or Callee";
        return false;
    }
    if (!abi.cleanup.unique_ret || abi.cleanup.normal_ret_count != 1) {
        failure->kind = CallerAbiFailure::Kind::Shape;
        failure->reason =
            "caller cleanup requires unique_ret and normal_ret_count 1";
        return false;
    }
    const u16 expected_ret_imm =
        abi.cleanup.owner == abi::CleanupOwner::Caller
            ? static_cast<u16>(0u)
            : static_cast<u16>(arg_bytes);
    if (abi.cleanup.ret_imm_bytes != expected_ret_imm) {
        failure->kind = CallerAbiFailure::Kind::RetImm;
        failure->reason = "caller cleanup.ret_imm_bytes " +
                          std::to_string(abi.cleanup.ret_imm_bytes) +
                          " does not match the caller stack layout (expected " +
                          std::to_string(expected_ret_imm) + ")";
        return false;
    }
    return true;
}

bool fail_caller_abi(const FunctionEntry& entry,
                     const CallerAbiFailure& failure, Diagnostic* diagnostic) {
    switch (failure.kind) {
        case CallerAbiFailure::Kind::None:
            return true;
        case CallerAbiFailure::Kind::Shape:
            return fail(diagnostic,
                        make_diag(kDiagCodeAbiMissing, "function_abi",
                                  failure.reason, entry.ea, std::nullopt,
                                  std::nullopt));
        case CallerAbiFailure::Kind::Layout:
            return fail(diagnostic,
                        make_diag(kDiagCodeLayoutMismatch, "function_stack_arg",
                                  failure.reason, entry.ea, std::nullopt,
                                  std::nullopt));
        case CallerAbiFailure::Kind::RetImm:
            return fail(diagnostic,
                        make_diag(kDiagCodeLayoutMismatch, "function_ret_imm",
                                  failure.reason, entry.ea, std::nullopt,
                                  std::nullopt));
    }
    return true;
}

// Generic emitter-support predicate over canonical analysis facts. These are
// the forms the current CfgEmitter cannot lower correctly even when a
// FramePlan/EhEmitPlan is supplied: silently dropped body pushes, 16-bit test
// with only 32-bit flag lowering, guest ESP/EBP value references with no host
// local, LEA/FS lowering, read-modify-write/non-local writes (except the
// supported 32-bit general store) and absolute or indexed frame reads. Fail
// closed instead of letting the emitter skip a form or reference an undeclared
// host local.
bool validate_emitter_support(const FunctionEntry& entry,
                              const FunctionAnalysis& analysis,
                              Diagnostic* diagnostic) {
    std::vector<guest_ea> consumed_push_eas;
    for (const CallSiteFact& site : analysis.facts.call_sites) {
        for (const CallArgFact& arg : site.args) {
            consumed_push_eas.push_back(arg.source_ea);
        }
    }
    auto reject = [&](const ValidatedInsn& validated, const char* form,
                      std::string reason) {
        std::optional<std::string> mnemonic;
        if (!validated.insn.mnemonic.empty()) {
            mnemonic = validated.insn.mnemonic;
        }
        return fail(diagnostic,
                    make_diag(kFormUnsupported, form, std::move(reason),
                              entry.ea, validated.insn.ea, std::move(mnemonic)));
    };
    for (const ValidatedInsn& validated : analysis.insns) {
        const InsnEffects& eff = validated;
        if (eff.role == InsnRole::Structural &&
            eff.structure == StructuralKind::None) {
            return reject(validated, "function_structure",
                          "structural instruction form is not emitted by the "
                          "current emitter");
        }
        if (eff.is_lea) {
            return reject(validated, "function_emit",
                          "LEA is not emitted by the current emitter");
        }
        if (eff.is_fs0) {
            return reject(validated, "function_emit",
                          "fs:[0] is not emitted by the current emitter");
        }
        if (eff.is_16bit_test) {
            return reject(validated, "function_emit",
                          "16-bit test is outside the current emitter's "
                          "32-bit flag model");
        }
        if (eff.is_xor_ebp) {
            return reject(validated, "function_emit",
                          "xor r32,ebp references guest EBP, which has no "
                          "declared host local");
        }
        if (eff.is_mov_reg_esp) {
            return reject(validated, "function_emit",
                          "mov r32,esp references guest ESP, which has no "
                          "declared host local");
        }
        if (eff.is_mov_mem_ebp_esp) {
            return reject(validated, "function_emit",
                          "mov [mem],esp references guest ESP, which has no "
                          "declared host local");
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
                return reject(validated, "function_structure",
                              "body push is not part of an adjacent direct-call "
                              "argument cluster and would be silently dropped");
            }
        }
        if (eff.mem.has_value()) {
            const ValidatedMemAccess& mem = *eff.mem;
            if (mem.read && mem.write) {
                return reject(validated, "function_emit",
                              "read-modify-write memory is not emitted by the "
                              "current emitter");
            }
            if (mem.write &&
                mem.kind != ValidatedMemKind::StackLocal) {
                // The only supported non-local store is the 32-bit general
                // mov dword [base+disp], r32/imm32 with a non-frame GPR base
                // and no index. The operand-shape predicates are shared with
                // CfgEmitter::emit_mov; everything else stays fail-closed.
                const bool supported_general_write =
                    mem.kind == ValidatedMemKind::General && !mem.read &&
                    mem.width_bits == 32 &&
                    validated.insn.op == Op::Mov &&
                    validated.insn.operand_count == 2 &&
                    validated.insn.operands[0].kind == OperandKind::Mem &&
                    v2_memory_write_operand(validated.insn.operands[0]) &&
                    v2_memory_write_source_operand(
                        validated.insn.operands[1]);
                if (!supported_general_write) {
                    return reject(validated, "function_emit",
                                  "non-local memory write is not emitted by "
                                  "the current emitter");
                }
            }
            if (!mem.write &&
                (mem.kind == ValidatedMemKind::Absolute ||
                 mem.kind == ValidatedMemKind::FrameIndexed ||
                 mem.kind == ValidatedMemKind::FrameOther)) {
                return reject(validated, "function_emit",
                              "absolute/frame-indexed/frame-other memory read "
                              "is not emitted by the current emitter");
            }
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
    if (plan_arg.kind == CallArgSource::Kind::Imm32) {
        return site_arg.kind == CallArgFact::Kind::Imm32 &&
               plan_arg.imm == site_arg.imm;
    }
    // Kind::Reg is not a push source and is checked separately; no other
    // source kind may match a push argument.
    return false;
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
        // Each non-Reg plan argument must come one-to-one from this site's
        // direct-cluster push arguments (order/filtering is the resolver's
        // responsibility; provenance is the entry's). Kind::Reg (F2a) is a
        // call-point register source, never a push source; fail closed unless
        // it is the single ECX source at args[0] with push_ea 0.
        std::vector<bool> used(site.args.size(), false);
        std::size_t reg_arg_count = 0;
        for (std::size_t arg_index = 0; arg_index < match->args.size();
             ++arg_index) {
            const CallArgSource& plan_arg = match->args[arg_index];
            if (plan_arg.kind == CallArgSource::Kind::Reg) {
                ++reg_arg_count;
                if (arg_index != 0 || reg_arg_count > 1) {
                    return fail(
                        diagnostic,
                        make_diag("gen.call_plan_mismatch",
                                  "function_call_plan",
                                  "CallEmitPlan for call site " +
                                      detail::format_ea(site.ea) +
                                      " has a register source outside args[0] "
                                      "or more than one register source",
                                  entry.ea, site.ea, std::string("call")));
                }
                if (plan_arg.push_ea != 0) {
                    return fail(
                        diagnostic,
                        make_diag("gen.call_plan_mismatch",
                                  "function_call_plan",
                                  "CallEmitPlan register source for call site " +
                                      detail::format_ea(site.ea) +
                                      " has a non-zero push EA",
                                  entry.ea, site.ea, std::string("call")));
                }
                const u8 reg_index = static_cast<u8>(plan_arg.gpr);
                if (reg_index != static_cast<u8>(Gpr32::Ecx)) {
                    return fail(
                        diagnostic,
                        make_diag("gen.call_plan_mismatch",
                                  "function_call_plan",
                                  "CallEmitPlan register source for call site " +
                                      detail::format_ea(site.ea) +
                                      " is not ECX; F2a register sources are "
                                      "only ECX",
                                  entry.ea, site.ea, std::string("call")));
                }
                continue;
            }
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

// Registers that an ABI declares as incoming register parameters. EBP/ESP are
// never incoming value registers for the generation entry.
abi::RegSet abi_register_parameter_regs(const GuestAbi& abi) {
    abi::RegSet allowed;
    auto add = [&allowed](abi::Reg reg) {
        if (reg == abi::Reg::NONE || reg == abi::Reg::EBP ||
            reg == abi::Reg::ESP) {
            return;
        }
        allowed.add(reg);
    };
    for (const abi::GuestParam& param : abi.params) {
        if (param.loc.kind == abi::Location::Kind::Reg) {
            add(param.loc.reg);
        } else if (param.loc.kind == abi::Location::Kind::RegPair) {
            add(param.loc.reg);
            add(param.loc.reg_hi);
        }
    }
    return allowed;
}

// Merge the ABI-derived register-parameter set with the driver's extra
// allowed set. Neither EBP nor ESP ever enters the allowed entry live-in set.
abi::RegSet merge_allowed_entry_live_in(const abi::RegSet& abi_regs,
                                        const abi::RegSet& driver_allowed) {
    abi::RegSet allowed;
    for (u8 i = 0; i < static_cast<u8>(abi::Reg::NONE); ++i) {
        const abi::Reg reg = static_cast<abi::Reg>(i);
        if (reg == abi::Reg::EBP || reg == abi::Reg::ESP) {
            continue;
        }
        if (abi_regs.contains(reg) || driver_allowed.contains(reg)) {
            allowed.add(reg);
        }
    }
    return allowed;
}

// Generic whole-function constraints derived at the generation entry from
// entry.abi + analysis facts are unconditional; GenerateInputs.validation only
// adds caller/driver extra constraints.
GenerationValidationInputs merge_generation_validation(
    const FunctionEntry& entry, const GenerationValidationInputs& driver) {
    GenerationValidationInputs validation = driver;
    validation.abi = &entry.abi;
    const abi::RegSet abi_regs = abi_register_parameter_regs(entry.abi);
    // Canonical exit_writes must equal entry.abi.writes; stack-arg reads must
    // map to declared ABI stack parameters. call clobbers are never written
    // into ABI evidence.
    validation.whole.require_exit_writes_equal_abi = true;
    validation.whole.require_stack_arg_reads_map_to_abi_params = true;
    // The supported return shape is I32/EAX/32; its return register must be in
    // return_defs. This is derived from the ABI, not an optional driver switch.
    validation.require_return_defs_contain_eax = true;
    validation.enforce_gpr_definedness = true;
    validation.allowed_entry_live_in =
        merge_allowed_entry_live_in(abi_regs, driver.allowed_entry_live_in);
    if (abi_regs.mask() == 0) {
        // Stack-only (or parameter-less) ABI: the generic entry expected set is
        // empty, so any entry live-in is rejected.
        validation.whole.entry_live_in = abi::RegSet{};
    } else {
        // Register-parameter ABI: legitimate entry live-in values are covered
        // by the derived allowed set above. Keep only an explicit driver
        // constraint as an extra exact check; do not require exact equality
        // with all register parameters.
        validation.whole.entry_live_in = driver.whole.entry_live_in;
    }
    return validation;
}

bool frame_access_requires_plan(const FrameAccessFact& access) {
    if (access.fail_closed || access.dynamic_address || access.has_index ||
        access.has_envelope) {
        return true;
    }
    if (access.resolution != FrameAccessResolution::Fixed) {
        return true;
    }
    switch (access.kind) {
        case FrameAccessKind::AddressFormed:
        case FrameAccessKind::EspCapture:
        case FrameAccessKind::EspRelative:
            return true;
        case FrameAccessKind::Read:
        case FrameAccessKind::Write:
        case FrameAccessKind::ReadModifyWrite:
            return false;
    }
    return true;
}

bool frame_plan_required(const FunctionAnalysis& analysis,
                         guest_ea* first_site) {
    const FunctionFacts& facts = analysis.facts;
    for (const FrameAccessFact& access : facts.frame_accesses) {
        if (!frame_access_requires_plan(access)) {
            continue;
        }
        if (first_site != nullptr) {
            *first_site = access.source_ea;
        }
        return true;
    }
    if (!facts.lea_facts.empty()) {
        if (first_site != nullptr) {
            *first_site = facts.lea_facts.front().site_ea;
        }
        return true;
    }
    return false;
}

bool materialized_slot_covers_point(const threads::FramePlan& plan,
                                    std::int32_t disp,
                                    bool require_esp_capture) {
    for (const threads::FrameSlot& slot : plan.materialized) {
        if (slot.size_bytes == 0) {
            continue;
        }
        const std::int64_t slot_lo = slot.ebp_disp;
        const std::int64_t slot_hi =
            slot_lo + static_cast<std::int64_t>(slot.size_bytes);
        if (slot_lo <= static_cast<std::int64_t>(disp) &&
            static_cast<std::int64_t>(disp) < slot_hi) {
            if (!require_esp_capture ||
                slot.purpose == threads::FrameSlotPurpose::EspCapture) {
                return true;
            }
        }
    }
    return false;
}

bool materialized_slots_cover_range(const threads::FramePlan& plan,
                                    std::int64_t lo, std::int64_t hi) {
    if (hi <= lo) {
        return false;
    }
    std::vector<std::pair<std::int64_t, std::int64_t>> spans;
    for (const threads::FrameSlot& slot : plan.materialized) {
        if (slot.size_bytes == 0) {
            continue;
        }
        const std::int64_t slot_lo = slot.ebp_disp;
        const std::int64_t slot_hi =
            slot_lo + static_cast<std::int64_t>(slot.size_bytes);
        spans.emplace_back(slot_lo, slot_hi);
    }
    std::sort(spans.begin(), spans.end());
    std::int64_t cursor = lo;
    for (const auto& [span_lo, span_hi] : spans) {
        if (span_hi <= cursor) {
            continue;
        }
        if (span_lo > cursor) {
            break;
        }
        cursor = std::max(cursor, span_hi);
        if (cursor >= hi) {
            return true;
        }
    }
    return cursor >= hi;
}

// FramePlan fail-closed check. Required-ness is derived from canonical analysis
// facts (never from plan presence); a required plan must exist, match the
// entry identity and cover the required materialized slots/ranges. An extra
// plan for a function whose facts do not require one is not passed to the
// emitter.
bool validate_frame_plan(const FunctionEntry& entry,
                         const FunctionAnalysis& analysis,
                         const threads::FramePlan* frame_plan,
                         Diagnostic* diagnostic) {
    guest_ea first_site = 0;
    if (!frame_plan_required(analysis, &first_site)) {
        return true;
    }
    const std::optional<guest_ea> site_ea =
        first_site != 0 ? std::optional<guest_ea>(first_site) : std::nullopt;
    if (frame_plan == nullptr) {
        return fail(
            diagnostic,
            make_diag("gen.frame_plan_missing", "function_frame_plan",
                      "analysis requires a FramePlan for frame access/LEA/"
                      "indexed/address formation, but GenerateInputs."
                      "frame_plan is null",
                      entry.ea, site_ea, std::nullopt));
    }
    if (frame_plan->function_ea != entry.ea) {
        return fail(
            diagnostic,
            make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                      "FramePlan.function_ea " +
                          detail::format_ea(frame_plan->function_ea) +
                          " does not match entry.ea " +
                          detail::format_ea(entry.ea),
                      entry.ea, std::nullopt, std::nullopt));
    }
    for (const FrameAccessFact& access : analysis.facts.frame_accesses) {
        if (!frame_access_requires_plan(access)) {
            continue;
        }
        const std::optional<guest_ea> at =
            access.source_ea != 0
                ? std::optional<guest_ea>(access.source_ea)
                : std::nullopt;
        if (access.fail_closed || access.dynamic_address ||
            access.resolution == FrameAccessResolution::DynamicUnresolved ||
            access.kind == FrameAccessKind::EspRelative) {
            return fail(
                diagnostic,
                make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                          "frame access at " +
                              detail::format_ea(access.source_ea) +
                              " is fail-closed/dynamic and cannot be covered "
                              "by a FramePlan",
                          entry.ea, at, std::nullopt));
        }
        if (access.resolution == FrameAccessResolution::ProvenEnvelope) {
            if (!access.has_envelope || access.envelope_span_bytes == 0) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "indexed frame access at " +
                                  detail::format_ea(access.source_ea) +
                                  " has no proven envelope",
                              entry.ea, at, std::nullopt));
            }
            const std::int64_t lo = access.envelope_low_disp;
            const std::int64_t hi =
                lo + static_cast<std::int64_t>(access.envelope_span_bytes);
            if (!materialized_slots_cover_range(*frame_plan, lo, hi)) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "FramePlan materialized slots do not cover the "
                              "frame envelope of access at " +
                                  detail::format_ea(access.source_ea),
                              entry.ea, at, std::nullopt));
            }
            continue;
        }
        if (access.has_index) {
            return fail(
                diagnostic,
                make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                          "indexed frame access at " +
                              detail::format_ea(access.source_ea) +
                              " is not a proven envelope",
                          entry.ea, at, std::nullopt));
        }
        if (access.kind == FrameAccessKind::AddressFormed) {
            if (!materialized_slot_covers_point(*frame_plan, access.disp,
                                                false)) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "FramePlan has no materialized slot covering the "
                              "address-formed frame location of access at " +
                                  detail::format_ea(access.source_ea),
                              entry.ea, at, std::nullopt));
            }
            continue;
        }
        if (access.kind == FrameAccessKind::EspCapture) {
            if (!materialized_slot_covers_point(*frame_plan, access.disp,
                                                true)) {
                return fail(
                    diagnostic,
                    make_diag("gen.frame_plan_mismatch", "function_frame_plan",
                              "FramePlan has no materialized EspCapture slot "
                              "covering the ESP capture at " +
                                  detail::format_ea(access.source_ea),
                              entry.ea, at, std::nullopt));
            }
            continue;
        }
        // Fixed Read/Write/ReadModifyWrite accesses to host locals / stack
        // args need no FramePlan materialization.
    }
    return true;
}

// EhEmitPlan fail-closed check. EH shape is derived from canonical analysis
// facts (EH prologue/GS/node/fs facts, segment accesses, excluded windows and
// EH-funclet call sites), never from plan presence.
bool eh_plan_required(const FunctionAnalysis& analysis) {
    const FunctionFacts& facts = analysis.facts;
    const EhRegionFacts& region = facts.eh_region;
    if (region.has_eh_frame_prologue) {
        return true;
    }
    if (!region.excluded_ranges.empty() || !analysis.excluded_ranges.empty()) {
        return true;
    }
    if (!facts.segment_accesses.empty()) {
        return true;
    }
    if (facts.prologue_setup_writes.mask() != 0) {
        return true;
    }
    const EhFramePrologueFacts& prologue = region.prologue;
    if (prologue.push_minus_one_ea != 0 || prologue.push_handler_ea != 0 ||
        prologue.handler_push_imm != 0 || prologue.fs0_read_ea != 0 ||
        prologue.fs0_push_ea != 0 || prologue.node_lea_ea != 0 ||
        prologue.fs0_write_ea != 0 || prologue.esp_capture_ea != 0 ||
        prologue.node_ebp_disp != 0 || prologue.esp_capture_ebp_disp != 0) {
        return true;
    }
    for (const CallSiteFact& site : facts.call_sites) {
        if (site.in_eh_funclet) {
            return true;
        }
    }
    return false;
}

bool analysis_has_insn(const FunctionAnalysis& analysis, guest_ea ea) {
    for (const ValidatedInsn& insn : analysis.insns) {
        if (insn.insn.ea == ea) {
            return true;
        }
    }
    return false;
}

bool validate_eh_emit_plan(const FunctionEntry& entry,
                           const FunctionAnalysis& analysis,
                           const eh::EhEmitPlan* plan,
                           Diagnostic* diagnostic) {
    if (!eh_plan_required(analysis)) {
        return true;
    }
    if (plan == nullptr) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_missing", "function_eh_emit_plan",
                      "analysis requires an EhEmitPlan for EH/GS/node/FS "
                      "shape, but GenerateInputs.eh_emit_plan is null",
                      entry.ea, std::nullopt, std::nullopt));
    }
    if (!plan->complete) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                      "EhEmitPlan.complete is false",
                      entry.ea, std::nullopt, std::nullopt));
    }
    if (!plan->entry_bound) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                      "EhEmitPlan.entry_bound is false",
                      entry.ea, std::nullopt, std::nullopt));
    }
    if (plan->function_entry_ea != entry.ea) {
        return fail(
            diagnostic,
            make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                      "EhEmitPlan.function_entry_ea " +
                          detail::format_ea(plan->function_entry_ea) +
                          " does not match entry.ea " +
                          detail::format_ea(entry.ea),
                      entry.ea, std::nullopt, std::nullopt));
    }
    for (const eh::EhEmitSite& site : plan->sites) {
        if (site.ea == 0 || !analysis_has_insn(analysis, site.ea)) {
            const std::optional<guest_ea> at =
                site.ea != 0 ? std::optional<guest_ea>(site.ea) : std::nullopt;
            return fail(
                diagnostic,
                make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                          "EhEmitPlan site " +
                              detail::format_ea(site.ea) +
                              " is not an instruction of the analyzed function",
                          entry.ea, at, std::nullopt));
        }
    }
    // Canonical EH prologue facts must be represented by matching plan sites.
    const EhFramePrologueFacts& prologue =
        analysis.facts.eh_region.prologue;
    struct ExpectedSite {
        guest_ea ea;
        eh::EhEmitSiteKind kind;
        const char* name;
    };
    const ExpectedSite expected[] = {
        {prologue.push_minus_one_ea,
         eh::EhEmitSiteKind::ProloguePushMinusOne, "push -1"},
        {prologue.push_handler_ea, eh::EhEmitSiteKind::ProloguePushHandler,
         "push handler"},
        {prologue.fs0_read_ea, eh::EhEmitSiteKind::PrologueFs0Read,
         "fs:[0] read"},
        {prologue.fs0_push_ea,
         eh::EhEmitSiteKind::ProloguePushSavedFsChain,
         "saved fs-chain push"},
        {prologue.node_lea_ea, eh::EhEmitSiteKind::PrologueNodeLea,
         "EH node LEA"},
        {prologue.fs0_write_ea, eh::EhEmitSiteKind::PrologueFs0Write,
         "fs:[0] write"},
        {prologue.esp_capture_ea, eh::EhEmitSiteKind::PrologueEspCapture,
         "ESP capture"},
    };
    for (const ExpectedSite& expect : expected) {
        if (expect.ea == 0) {
            continue;
        }
        bool found = false;
        for (const eh::EhEmitSite& site : plan->sites) {
            if (site.ea == expect.ea && site.kind == expect.kind) {
                found = true;
                break;
            }
        }
        if (!found) {
            return fail(
                diagnostic,
                make_diag("gen.eh_emit_plan_mismatch", "function_eh_emit_plan",
                          std::string("EhEmitPlan has no matching ") +
                              expect.name + " site for the canonical EH "
                              "prologue at " +
                              detail::format_ea(expect.ea),
                          entry.ea, std::optional<guest_ea>(expect.ea),
                          std::nullopt));
        }
    }
    return true;
}

// Map a shared validation failure to the generic generation-entry diagnostic.
// Non-whole failures keep R2 make_generation_validation_diagnostic's code and
// forms (flags_undefined/local_undefined/gpr_undefined/gpr_after_restore/
// return_defs); whole-function failures are mapped here so the existing
// gen.undef_value_use / gen.abi_missing / gen.layout_mismatch semantics are
// preserved instead of the generic WholeFunction fallback.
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
    // Caller ABI support contract (shape/layout/cleanup/ret_imm) is generic and
    // unconditional; target ABI shape belongs to the resolver.
    CallerAbiFailure caller_failure;
    if (!check_caller_abi(entry, &caller_failure)) {
        return fail_caller_abi(entry, caller_failure, diagnostic);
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

    // Frame/EH plan completeness (after call plans, before shared validation;
    // required-ness comes from analysis facts, never from plan presence).
    if (!validate_frame_plan(entry, analysis, inputs.frame_plan, diagnostic)) {
        return false;
    }
    if (!validate_eh_emit_plan(entry, analysis, inputs.eh_emit_plan,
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
        return map_validation_failure(entry, analysis, failure, diagnostic);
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
    if (!validate_emitter_support(entry, analysis, diagnostic)) {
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
