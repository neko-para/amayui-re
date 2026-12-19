// Module 03 R3 S1: unique FunctionTable / target-ABI call-plan resolver. See
// the header comment for the boundary and failure semantics.
#include "codegen/call_plan_resolver.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/emit_util.h"
#include "codegen/function_identity.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::AbiClass;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::CleanupOwner;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostParam;
using age::engine::abi::HostSignature;
using age::engine::abi::HostValueType;
using age::engine::abi::kUnknownAbi;
using age::engine::abi::Location;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;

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

// Structural shape expectations for a target ABI (legacy T0 constraints).
// Parameters are expected to be I32 Stack(size 4) slots, index i,
// is_this=false; the declared stack_off is carried through unchanged here and
// its alignment / strict order / non-overlap is checked separately by
// stack_argument_layout() (holes are allowed). `check_this` is off (no this
// parameter is accepted; this_unused may be true or false). Cleanup is
// checked separately because its ret_imm depends on the cleanup owner.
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
            p.loc.reg_width != 32 ||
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

// Validate the target ABI identity/shape/layout/cleanup. All target ABI
// checks are unconditional: the target must be a Direct-arg-area I32
// stack-argument ABI with I32/EAX/32 return (return regs exactly {EAX}; the
// host call returns only U32 in EAX), 4-byte aligned strictly increasing
// stack_off, supported cleanup owner/unique_ret/normal_ret_count and a
// ret_imm consistent with the layout. The legacy T0 require_t0_abi_shape flag
// no longer widens or narrows this contract (R4b deletes it); exact {EAX} is
// the generator's current target-return support contract.
bool validate_target_abi(const FunctionEntry& entry, u32* arg_bytes_out,
                         std::string* reason) {
    const GuestAbi& abi = entry.abi;
    const std::string prefix = "target ";
    const AbiShapeConstraints full_constraints = param_constraints(abi);
    AbiShapeViolation violation;
    if (!validate_abi_shape(entry, full_constraints, &violation)) {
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

// Lower a GuestAbi to the base-first host signature and check the closed host
// shape used by the direct-call path (U32 return, base first, U32 guest stack
// params).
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

// The legacy direct-call view and the canonical call_sites share this exact
// argument conversion (same kind/gpr/imm/push EA, same stack order).
CallArgSource to_arg_source(const CallArgFact& arg) {
    CallArgSource source;
    source.push_ea = arg.source_ea;
    if (arg.kind == CallArgFact::Kind::Gpr) {
        source.kind = CallArgSource::Kind::Gpr;
        source.gpr = arg.gpr;
    } else {
        source.kind = CallArgSource::Kind::Imm32;
        source.imm = arg.imm;
    }
    return source;
}

CallResolutionError make_error(CallResolutionError::Kind kind,
                               guest_ea call_ea, guest_ea target_ea,
                               std::string reason,
                               std::optional<std::string> mnemonic) {
    CallResolutionError error;
    error.kind = kind;
    error.call_ea = call_ea;
    error.target_ea = target_ea;
    error.mnemonic = std::move(mnemonic);
    error.reason = std::move(reason);
    return error;
}

}  // namespace

bool resolve_call_plans(const CallResolutionInputs& inputs,
                        const CallResolutionConstraints& constraints,
                        std::vector<CallEmitPlan>* out,
                        CallResolutionError* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = make_error(
                CallResolutionError::Kind::InvalidInput, 0, 0,
                "resolve_call_plans requires a non-null output vector",
                std::nullopt);
        }
        return false;
    }
    if (error != nullptr) {
        *error = CallResolutionError{};
    }
    auto fail_with = [error](CallResolutionError value) {
        if (error != nullptr) {
            *error = std::move(value);
        }
        return false;
    };

    // ONLY analysis.facts.call_sites is iterated; the legacy derived
    // direct_calls view never determines recognition or plan completeness.
    std::vector<CallEmitPlan> plans;
    plans.reserve(inputs.analysis.facts.call_sites.size());
    for (const CallSiteFact& site : inputs.analysis.facts.call_sites) {
        const guest_ea call_ea = site.ea;
        if (site.kind != CallTargetKind::Direct) {
            return fail_with(make_error(
                CallResolutionError::Kind::NoUsableCallPlan, call_ea, 0,
                "call site is not a direct guest call; no usable CallEmitPlan "
                "exists (call target kind is not Direct)",
                std::string("call")));
        }

        // Same argument order/conversion as the legacy direct-call view.
        std::vector<CallArgSource> site_args;
        site_args.reserve(site.args.size());
        for (const CallArgFact& arg : site.args) {
            site_args.push_back(to_arg_source(arg));
        }

        // Exact per-entry target lookup (no nearest/enclosing lookup). The
        // target ABI is read strictly from target->abi.
        const FunctionEntry* target =
            inputs.functions.find_by_ea(site.target_ea);
        if (target == nullptr) {
            return fail_with(make_error(
                CallResolutionError::Kind::TargetUnresolved, call_ea,
                site.target_ea,
                "direct call target " + detail::format_ea(site.target_ea) +
                    " is not an exact FunctionTable entry",
                std::string("call")));
        }
        const guest_ea target_ea = target->ea;
        if (!target->callable) {
            return fail_with(make_error(
                CallResolutionError::Kind::TargetNotCallable, call_ea,
                target_ea,
                "direct call target " + detail::format_ea(target_ea) +
                    " is not callable",
                std::string("call")));
        }
        if (target->kind != age::engine::abi::FnKind::GuestFunction) {
            return fail_with(make_error(
                CallResolutionError::Kind::TargetNotGuestFunction, call_ea,
                target_ea,
                "direct call target " + detail::format_ea(target_ea) +
                    " is not a GuestFunction",
                std::string("call")));
        }
        bool special = false;
        for (guest_ea special_ea : constraints.special_target_ea) {
            if (special_ea == target_ea) {
                special = true;
                break;
            }
        }
        if (special) {
            return fail_with(make_error(
                CallResolutionError::Kind::SpecialTarget, call_ea, target_ea,
                "direct call target " + detail::format_ea(target_ea) +
                    " is in special_target_ea (06 helper/route target)",
                std::string("call")));
        }
        if (target->abi_id == kUnknownAbi ||
            target->abi.id != target->abi_id) {
            return fail_with(make_error(
                CallResolutionError::Kind::TargetAbiMissing, call_ea, target_ea,
                "target ABI identity is missing or inconsistent "
                "(abi_id/abi.id)",
                std::string("call")));
        }
        u32 target_L = 0;
        std::string target_reason;
        if (!validate_target_abi(*target, &target_L, &target_reason)) {
            return fail_with(make_error(
                CallResolutionError::Kind::TargetAbiMissing, call_ea, target_ea,
                std::move(target_reason), std::string("call")));
        }
        // Generic target-writes support contract: GuestAbi.writes is the set
        // of guest locations written on the target's normal return paths
        // (including hidden outputs), NOT the caller's conservative clobber
        // set. The current host call returns only U32/EAX and CfgEmitter's
        // emit_call only assigns r_eax; it does not propagate ECX/EDX (or any
        // other target output). Therefore the generic contract is exactly
        // {EAX}; ECX/EDX/callee-saved writes and a missing EAX fail closed.
        // ECX/EDX target output propagation is a future feature (call model /
        // emitter modeling), not part of R4a-3. The legacy T0 exact-{EAX}
        // constraint below is now equivalent and is retained only until R4b.
        if (target->abi.writes !=
            RegSet::of(age::engine::abi::Reg::EAX)) {
            CallResolutionError value = make_error(
                CallResolutionError::Kind::TargetAbiWrites, call_ea, target_ea,
                "target GuestAbi.writes must be exactly {EAX} (the current "
                "host call models only the U32/EAX return; ECX/EDX target "
                "output propagation is not implemented); got mask " +
                    detail::format_u32_literal(target->abi.writes.mask()),
                std::string("call"));
            value.write_mask = target->abi.writes.mask();
            return fail_with(std::move(value));
        }
        // Legacy T0 exact-{EAX} switch: equivalent to the generic check above
        // now; retained until R4b deletes the T0 constraints.
        if (constraints.require_target_writes_eax &&
            target->abi.writes !=
                RegSet::of(age::engine::abi::Reg::EAX)) {
            CallResolutionError value = make_error(
                CallResolutionError::Kind::TargetAbiWrites, call_ea, target_ea,
                "target GuestAbi.writes must be {EAX}; got mask " +
                    detail::format_u32_literal(target->abi.writes.mask()),
                std::string("call"));
            value.write_mask = target->abi.writes.mask();
            return fail_with(std::move(value));
        }
        HostSignature target_signature;
        std::string target_lower_reason;
        if (!lower_signature(target->abi, &target_signature,
                             &target_lower_reason)) {
            return fail_with(make_error(
                CallResolutionError::Kind::TargetLoweringFailed, call_ea,
                target_ea, std::move(target_lower_reason),
                std::string("call")));
        }
        // The adjacent push cluster must cover exactly the declared stack
        // layout span L (site.args[k] is the guest stack slot at 4*k). A hole
        // inside L is a surplus slot: it must be pushed so the guest stack
        // shape / cleanup is right, but its value is ignored and never becomes
        // a host call argument. Pushes beyond L are rejected.
        if (site.args.size() * 4 != static_cast<std::size_t>(target_L)) {
            return fail_with(make_error(
                CallResolutionError::Kind::ArgsShape, call_ea, target_ea,
                "direct call has " + std::to_string(site.args.size()) +
                    " push slot(s) (" +
                    std::to_string(site.args.size() * 4) +
                    " bytes); target stack layout L is " +
                    std::to_string(target_L) + " bytes (" +
                    std::to_string(target_L / 4u) +
                    " slot(s)); in-layout holes must be pushed and pushes "
                    "beyond L are rejected",
                std::string("call")));
        }
        // Legacy T0 closed table: every pushed argument GPR, including
        // surplus/hole slots, must be EAX/ECX/EDX.
        if (constraints.require_t0_arg_gprs) {
            for (std::size_t i = 0; i < site.args.size(); ++i) {
                if (site.args[i].kind == CallArgFact::Kind::Gpr) {
                    const u8 gpr = static_cast<u8>(site.args[i].gpr);
                    if (gpr != static_cast<u8>(Gpr32::Eax) &&
                        gpr != static_cast<u8>(Gpr32::Ecx) &&
                        gpr != static_cast<u8>(Gpr32::Edx)) {
                        CallResolutionError value = make_error(
                            CallResolutionError::Kind::ArgsShape, call_ea,
                            target_ea,
                            "direct call argument " + std::to_string(i) +
                                " uses a GPR outside the call-argument set "
                                "EAX/ECX/EDX",
                            std::string("call"));
                        value.arg_index = i;
                        return fail_with(std::move(value));
                    }
                }
            }
        }
        // Host call arguments follow the target GuestAbi.params order and take
        // site.args[stack_off / 4]; surplus slots are filtered out here and
        // never reach the host call.
        CallEmitPlan plan;
        plan.call_ea = site.ea;
        plan.host_symbol = generated_function_symbol(*target);
        plan.args.reserve(target->abi.params.size());
        for (std::size_t i = 0; i < target->abi.params.size(); ++i) {
            const GuestParam& param = target->abi.params[i];
            if (param.loc.kind != Location::Kind::Stack ||
                (param.loc.stack_off % 4u) != 0u) {
                CallResolutionError value = make_error(
                    CallResolutionError::Kind::ArgsShape, call_ea, target_ea,
                    "target argument " + std::to_string(i) +
                        " is not a 4-byte-aligned stack slot",
                    std::string("call"));
                value.arg_index = i;
                value.stack_off = param.loc.stack_off;
                return fail_with(std::move(value));
            }
            const std::size_t slot =
                static_cast<std::size_t>(param.loc.stack_off / 4u);
            if (slot >= site_args.size()) {
                CallResolutionError value = make_error(
                    CallResolutionError::Kind::ArgsShape, call_ea, target_ea,
                    "target argument " + std::to_string(i) + " stack_off " +
                        std::to_string(param.loc.stack_off) +
                        " is outside the pushed call layout",
                    std::string("call"));
                value.arg_index = i;
                value.stack_off = param.loc.stack_off;
                return fail_with(std::move(value));
            }
            plan.args.push_back(site_args[slot]);
        }
        // Cleanup agreement between the call site and the target ABI. The
        // target ABI check above already compared ret_imm_bytes with target L;
        // the explicit comparisons below keep the call-site rule
        // self-contained. L counts in-layout hole slots.
        if (target->abi.cleanup.owner == CleanupOwner::Caller) {
            // A zero-layout call has no immediate add esp cleanup in normal
            // source. For Caller cleanup: ret_imm stays 0; a non-zero layout
            // requires exactly one immediate add esp of L bytes; a zero layout
            // accepts no cleanup instruction or add esp,0 (a non-zero cleanup
            // with a zero-layout target is rejected).
            const bool cleanup_ok =
                target_L == 0
                    ? (!site.has_cleanup || site.cleanup_bytes == 0)
                    : (site.has_cleanup && site.cleanup_bytes == target_L);
            if (!cleanup_ok || target->abi.cleanup.ret_imm_bytes != 0) {
                CallResolutionError value = make_error(
                    CallResolutionError::Kind::CleanupMismatch, call_ea,
                    target_ea,
                    "target Caller cleanup requires ret_imm 0 and, for "
                    "non-zero stack arguments, one immediate add esp," +
                        std::to_string(target_L) +
                        " after the call (zero stack arguments accept no add "
                        "esp or add esp,0 and reject a non-zero cleanup)",
                    site.has_cleanup ? std::string("add")
                                     : std::string("call"));
                value.cleanup_ea = site.cleanup_ea;
                value.has_cleanup = site.has_cleanup;
                return fail_with(std::move(value));
            }
        } else {
            if (site.has_cleanup ||
                target->abi.cleanup.ret_imm_bytes != target_L) {
                CallResolutionError value = make_error(
                    CallResolutionError::Kind::CleanupMismatch, call_ea,
                    target_ea,
                    "target Callee cleanup requires no add esp after the call "
                    "and ret_imm " +
                        std::to_string(target_L),
                    site.has_cleanup ? std::string("add")
                                     : std::string("call"));
                value.cleanup_ea = site.cleanup_ea;
                value.has_cleanup = site.has_cleanup;
                return fail_with(std::move(value));
            }
        }
        plans.push_back(std::move(plan));
    }

    *out = std::move(plans);
    if (error != nullptr) {
        *error = CallResolutionError{};
    }
    return true;
}

}  // namespace age::engine::codegen
