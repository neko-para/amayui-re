// Module 03 R3 S1: unique FunctionTable / target-ABI call-plan resolver. Direct
// T1 import thunks may additionally resolve through the supplied import table.
// See the header comment for the boundary and failure semantics.
#include "codegen/call_plan_resolver.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/emit_util.h"
#include "codegen/import_thunks.h"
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

GuestParamShape i32_reg_param_shape(const GuestParam& param) {
    GuestParamShape shape;
    shape.cls = AbiClass::I32;
    shape.size = 4;
    shape.is_this = param.is_this;
    shape.loc = param.loc;
    shape.loc.reg_hi = age::engine::abi::Reg::NONE;
    shape.loc.reg_width = 32;
    shape.loc.size = 4;
    return shape;
}

// F2a target parameter grammar (data only, no EA/name selector):
//   - pure Stack parameters (any count, holes allowed by the layout check);
//   - index 0 `Reg ECX, is_this=true` + 0..N Stack parameters (thiscall);
//   - index 0 `Reg ECX, is_this=false` and no Stack parameter (single-ECX
//     Reg equivalence class; never selected automatically).
// Other GPRs, non-this Reg + Stack, `is_this` on a Stack parameter, a Reg
// parameter outside index 0, more than one Reg parameter, and a `this_loc`
// that is not Reg ECX are rejected. `this_unused` is informational.
bool validate_target_params(const GuestAbi& abi, std::string* reason) {
    bool saw_reg = false;
    bool saw_this_param = false;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& p = abi.params[i];
        if (p.index != static_cast<u16>(i)) {
            *reason = "parameter " + std::to_string(i) + " index does not "
                      "match its vector position";
            return false;
        }
        if (p.cls != AbiClass::I32 || p.size != 4 || p.loc.size != 4) {
            *reason = "parameter " + std::to_string(i) +
                      " is not I32/size 4";
            return false;
        }
        if (p.loc.kind == Location::Kind::Stack) {
            if (p.is_this) {
                *reason = "Stack parameter " + std::to_string(i) +
                          " cannot be is_this; only index 0 Reg ECX may be a "
                          "this parameter";
                return false;
            }
            if (p.loc.reg != age::engine::abi::Reg::NONE ||
                p.loc.reg_hi != age::engine::abi::Reg::NONE ||
                p.loc.reg_width != 32) {
                *reason = "Stack parameter " + std::to_string(i) +
                          " must have reg NONE/reg_hi NONE/width 32";
                return false;
            }
        } else if (p.loc.kind == Location::Kind::Reg) {
            if (p.loc.reg != age::engine::abi::Reg::ECX) {
                *reason = "target register parameter " + std::to_string(i) +
                          " must be ECX (other GPR parameters are outside the "
                          "current contract)";
                return false;
            }
            if (p.loc.reg_hi != age::engine::abi::Reg::NONE ||
                p.loc.reg_width != 32) {
                *reason = "target register parameter " + std::to_string(i) +
                          " must have reg_hi NONE/width 32";
                return false;
            }
            if (i != 0) {
                *reason = "target register parameter must be at index 0, not " +
                          std::to_string(i);
                return false;
            }
            if (saw_reg) {
                *reason = "target has more than one register parameter";
                return false;
            }
            saw_reg = true;
            if (p.is_this) {
                saw_this_param = true;
            }
        } else {
            *reason = "target parameter " + std::to_string(i) +
                      " is neither a Stack slot nor a Reg parameter";
            return false;
        }
    }
    if (saw_reg) {
        const GuestParam& first = abi.params[0];
        if (!first.is_this && abi.params.size() != 1) {
            *reason = "a non-this register parameter must be the only target "
                      "parameter (non-this Reg + Stack is rejected)";
            return false;
        }
    }
    if (abi.this_loc.kind != Location::Kind::None) {
        if (abi.this_loc.kind != Location::Kind::Reg ||
            abi.this_loc.reg != age::engine::abi::Reg::ECX ||
            abi.this_loc.reg_hi != age::engine::abi::Reg::NONE ||
            abi.this_loc.reg_width != 32) {
            *reason = "target this_loc must be Reg ECX (or absent)";
            return false;
        }
    }
    if (saw_this_param &&
        !(abi.this_loc.kind == Location::Kind::Reg &&
          abi.this_loc.reg == age::engine::abi::Reg::ECX)) {
        *reason = "a target this parameter requires this_loc=Reg ECX";
        return false;
    }
    return true;
}

// Structural shape expectations for a target ABI (generic support contract).
// Parameters are expected to be I32 Stack(size 4) slots or the F2a index-0
// Reg ECX shape; the declared stack_off is carried through unchanged here and
// its alignment / strict order / non-overlap is checked separately by
// stack_argument_layout() (holes are allowed). `check_this` is off (this_loc
// and placement are validated explicitly in validate_target_params;
// this_unused may be true or false). Cleanup is checked separately because
// its ret_imm depends on the cleanup owner.
AbiShapeConstraints param_constraints(const GuestAbi& abi) {
    AbiShapeConstraints constraints;
    constraints.require_direct_arg_area = true;
    constraints.check_this = false;
    constraints.params_count = abi.params.size();
    constraints.params.resize(abi.params.size());
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& param = abi.params[i];
        if (param.loc.kind == Location::Kind::Reg) {
            constraints.params[i] = i32_reg_param_shape(param);
        } else {
            constraints.params[i] =
                i32_stack_param_shape(param.loc.stack_off);
        }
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
                   " is not a supported I32/size 4 parameter shape (Stack, or "
                   "index 0 Reg ECX this/single Reg)";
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
// Every Stack parameter must be an I32 / size 4 slot (reg NONE, reg_hi NONE,
// width 32) with index i and is_this=false. Reg parameters (F2a: only index-0
// Reg ECX, validated by validate_target_params) do not participate in the
// stack layout or the span L. Declared stack_off values must be 4-byte aligned
// and strictly increasing / non-overlapping in params order:
// stack_off[i] >= stack_off[i-1] + 4. Gaps are allowed (holes inside the
// layout, not compacted). L = max(stack_off + 4) over the Stack parameters,
// or 0 when there are no Stack parameters. L > 0xFFFF is rejected because
// Cleanup.ret_imm_bytes is a u16.
bool stack_argument_layout(const GuestAbi& abi, u32* bytes_out,
                           std::string* reason) {
    u32 bytes = 0;
    u32 prev_off = 0;
    bool have_prev = false;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& p = abi.params[i];
        if (p.loc.kind == Location::Kind::Reg) {
            continue;
        }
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
        if (have_prev && off < prev_off + 4u) {
            *reason = "parameter " + std::to_string(i) + " stack_off " +
                      std::to_string(off) +
                      " overlaps or precedes the previous stack parameter "
                      "stack_off " +
                      std::to_string(prev_off) +
                      " (stack_off must be strictly increasing)";
            return false;
        }
        prev_off = off;
        have_prev = true;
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
// checks are unconditional: the target must be a Direct-arg-area I32 ABI with
// I32/EAX/32 return (return regs exactly {EAX}; the host call returns only U32
// in EAX), F2a allowed parameter grammar (pure Stack / index-0 this Reg ECX +
// Stack / index-0 non-this Reg ECX with no Stack), 4-byte aligned strictly
// increasing stack_off, a supported cleanup owner, a unique ret_imm (more than
// one normal return site is allowed when all sites share that cleanup), and a
// ret_imm consistent with the layout. Target writes may only be EAX/ECX/EDX
// (the caller treats ECX/EDX as clobbered after the call); the retained EAX
// return output is checked through the target's ret.regs below.
bool validate_target_abi(const FunctionEntry& entry, u32* arg_bytes_out,
                         std::string* reason) {
    const GuestAbi& abi = entry.abi;
    const std::string prefix = "target ";
    std::string params_reason;
    if (!validate_target_params(abi, &params_reason)) {
        *reason = prefix + "ABI shape: " + params_reason;
        return false;
    }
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
    if (!abi.cleanup.unique_ret || abi.cleanup.normal_ret_count == 0) {
        *reason = prefix + "cleanup requires a unique ret and at least one "
                          "normal return";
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

// Canonical call_sites argument conversion (kind/gpr/imm/stack_disp/push EA,
// stack order). Explicit switch so a new CallArgFact kind can never silently
// fall into Imm32.
CallArgSource to_arg_source(const CallArgFact& arg) {
    CallArgSource source;
    source.push_ea = arg.source_ea;
    switch (arg.kind) {
        case CallArgFact::Kind::Gpr:
            source.kind = CallArgSource::Kind::Gpr;
            source.gpr = arg.gpr;
            break;
        case CallArgFact::Kind::Imm32:
            source.kind = CallArgSource::Kind::Imm32;
            source.imm = arg.imm;
            break;
        case CallArgFact::Kind::StackArg:
            source.kind = CallArgSource::Kind::StackArg;
            source.stack_disp = arg.stack_disp;
            break;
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

    // ONLY analysis.facts.call_sites (the canonical call input) is iterated.
    std::vector<CallEmitPlan> plans;
    plans.reserve(inputs.analysis.facts.call_sites.size());
    for (const CallSiteFact& site : inputs.analysis.facts.call_sites) {
        const guest_ea call_ea = site.ea;

        // Canonical argument order/conversion (args[0] = last push).
        std::vector<CallArgSource> site_args;
        site_args.reserve(site.args.size());
        for (const CallArgFact& arg : site.args) {
            site_args.push_back(to_arg_source(arg));
        }

        // T1b: `call dword ptr [IAT slot]` is a direct import call through a
        // memory target. The call site has no guest FunctionTable target.
        if (site.kind == CallTargetKind::Memory &&
            inputs.imports != nullptr && !site.target_has_base &&
            !site.target_has_index) {
            const ImportSlotTarget* slot =
                inputs.imports->find_slot(site.target_disp);
            if (slot != nullptr) {
                // WORKAROUND: 02/10 import binding/shim ABI catalog is not
                // implemented yet; derive the T1 stack argument order and
                // caller cleanup from the observed call site.
                if (site.args_across_ecx_setup) {
                    return fail_with(make_error(
                        CallResolutionError::Kind::ArgsShape, call_ea,
                        site.target_disp,
                        "call-site arguments collected across an ECX setup "
                        "cannot be resolved through an import-slot call (no "
                        "target ABI shape is available to validate them)",
                        std::string("call")));
                }
                if (site.has_cleanup &&
                    site.cleanup_bytes != site.args.size() * 4u) {
                    CallResolutionError value = make_error(
                        CallResolutionError::Kind::CleanupMismatch, call_ea,
                        site.target_disp,
                        "import-slot memory call cleanup bytes do not match "
                        "the observed push count",
                        std::string("call"));
                    value.cleanup_ea = site.cleanup_ea;
                    value.has_cleanup = site.has_cleanup;
                    return fail_with(std::move(value));
                }
                CallEmitPlan plan;
                plan.call_ea = site.ea;
                plan.host_symbol = slot->host_symbol;
                plan.args = site_args;
                plans.push_back(std::move(plan));
                continue;
            }
        }

        // T1b register call: the target register's last in-block write was an
        // absolute memory load from an import slot (`mov reg,[IAT]; call reg`).
        if (site.kind == CallTargetKind::Register &&
            inputs.imports != nullptr && site.target_reg_abs_source != 0) {
            const ImportSlotTarget* slot =
                inputs.imports->find_slot(site.target_reg_abs_source);
            if (slot != nullptr) {
                // WORKAROUND: 02/10 import binding/shim ABI catalog is not
                // implemented yet; derive the T1 stack argument order and
                // caller cleanup from the observed call site.
                if (site.args_across_ecx_setup) {
                    return fail_with(make_error(
                        CallResolutionError::Kind::ArgsShape, call_ea,
                        site.target_reg_abs_source,
                        "call-site arguments collected across an ECX setup "
                        "cannot be resolved through an import-register call "
                        "(no target ABI shape is available to validate them)",
                        std::string("call")));
                }
                if (site.has_cleanup &&
                    site.cleanup_bytes != site.args.size() * 4u) {
                    CallResolutionError value = make_error(
                        CallResolutionError::Kind::CleanupMismatch, call_ea,
                        site.target_reg_abs_source,
                        "import-register call cleanup bytes do not match the "
                        "observed push count",
                        std::string("call"));
                    value.cleanup_ea = site.cleanup_ea;
                    value.has_cleanup = site.has_cleanup;
                    return fail_with(std::move(value));
                }
                CallEmitPlan plan;
                plan.call_ea = site.ea;
                plan.host_symbol = slot->host_symbol;
                plan.args = site_args;
                plans.push_back(std::move(plan));
                continue;
            }
        }

        if (site.kind != CallTargetKind::Direct) {
            return fail_with(make_error(
                CallResolutionError::Kind::NoUsableCallPlan, call_ea, 0,
                "call site is not a direct guest call, an import-slot memory "
                "call, or an import-sourced register call; no usable "
                "CallEmitPlan exists",
                std::string("call")));
        }

        // Exact per-entry target lookup (no nearest/enclosing lookup). The
        // target ABI is read strictly from target->abi. A direct import-thunk
        // target (jmp [IAT]) has no guest ABI; when the exact entry is absent
        // or not callable, the optional T1 import table supplies its host
        // target.
        const FunctionEntry* target =
            inputs.functions.find_by_ea(site.target_ea);
        const ImportThunkTarget* import = nullptr;
        if ((target == nullptr || !target->callable) &&
            inputs.imports != nullptr) {
            import = inputs.imports->find(site.target_ea);
        }
        if (import != nullptr) {
            // WORKAROUND: 02/10 import binding/shim ABI catalog is not
            // implemented yet; derive the T1 stack argument order and caller
            // cleanup from the observed direct call site. The host target is
            // base-first and returns U32/EAX; ECX/EDX are clobbered by the
            // existing call fact.
            if (site.args_across_ecx_setup) {
                return fail_with(make_error(
                    CallResolutionError::Kind::ArgsShape, call_ea,
                    site.target_ea,
                    "call-site arguments collected across an ECX setup "
                    "cannot be resolved through an import thunk (no target "
                    "ABI shape is available to validate them)",
                    std::string("call")));
            }
            if (site.has_cleanup &&
                site.cleanup_bytes != site.args.size() * 4u) {
                CallResolutionError value = make_error(
                    CallResolutionError::Kind::CleanupMismatch, call_ea,
                    site.target_ea,
                    "import thunk call site cleanup bytes do not match the "
                    "observed push count",
                    site.has_cleanup ? std::string("add")
                                     : std::string("call"));
                value.cleanup_ea = site.cleanup_ea;
                value.has_cleanup = site.has_cleanup;
                return fail_with(std::move(value));
            }
            CallEmitPlan plan;
            plan.call_ea = site.ea;
            plan.host_symbol = import->host_symbol;
            plan.args = site_args;
            plans.push_back(std::move(plan));
            continue;
        }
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
        if (site.args_across_ecx_setup) {
            const bool thiscall_shape =
                !target->abi.params.empty() &&
                target->abi.params[0].loc.kind == Location::Kind::Reg &&
                target->abi.params[0].loc.reg ==
                    age::engine::abi::Reg::ECX;
            if (!thiscall_shape) {
                return fail_with(make_error(
                    CallResolutionError::Kind::ArgsShape, call_ea, target_ea,
                    "call-site arguments collected across an ECX setup require "
                    "a thiscall target with index-0 Reg ECX",
                    std::string("call")));
            }
        }
        // Generic target-writes support contract: GuestAbi.writes is the set
        // of guest locations written on the target's normal return paths
        // (including hidden outputs), NOT the caller's conservative clobber
        // set. The host call returns only U32/EAX; ECX/EDX may be declared
        // (the caller treats them as clobbered after the call; their values
        // are not propagated). Any callee-saved write or any write outside
        // {EAX,ECX,EDX} fails closed.
        //
        // WORKAROUND: canonical exit_writes excludes call results, so a
        // function whose EAX return is itself a call result has ret=I32/EAX
        // but writes without EAX. The retained U32/EAX return is carried by
        // ret.regs (already validated to be exactly {EAX}), so EAX is not also
        // required in writes.
        const RegSet allowed_target_writes =
            RegSet::of(age::engine::abi::Reg::EAX)
                .with(age::engine::abi::Reg::ECX)
                .with(age::engine::abi::Reg::EDX);
        if (!target->abi.ret.regs.contains(age::engine::abi::Reg::EAX) ||
            (target->abi.writes.mask() & ~allowed_target_writes.mask()) != 0) {
            CallResolutionError value = make_error(
                CallResolutionError::Kind::TargetAbiWrites, call_ea, target_ea,
                "target GuestAbi.ret must return EAX and GuestAbi.writes may "
                "only be EAX/ECX/EDX (the host call returns U32/EAX; ECX/EDX "
                "are clobbered, not propagated); got writes mask " +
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
        // Host call arguments follow the target GuestAbi.params order (after
        // the host base). Stack params take site.args[stack_off / 4] (surplus
        // slots are filtered out); F2a Reg params become a Kind::Reg source
        // with push_ea 0, read from the caller's local register at the call
        // point. The target shape check above only allows index-0 ECX here;
        // this is re-checked fail-closed.
        CallEmitPlan plan;
        plan.call_ea = site.ea;
        plan.host_symbol = generated_function_symbol(*target);
        plan.args.reserve(target->abi.params.size());
        for (std::size_t i = 0; i < target->abi.params.size(); ++i) {
            const GuestParam& param = target->abi.params[i];
            if (param.loc.kind == Location::Kind::Reg) {
                if (i != 0 ||
                    param.loc.reg != age::engine::abi::Reg::ECX) {
                    CallResolutionError value = make_error(
                        CallResolutionError::Kind::ArgsShape, call_ea,
                        target_ea,
                        "target register argument " + std::to_string(i) +
                            " is not the F2a index-0 ECX shape",
                        std::string("call"));
                    value.arg_index = i;
                    return fail_with(std::move(value));
                }
                CallArgSource source;
                source.kind = CallArgSource::Kind::Reg;
                source.gpr = Gpr32::Ecx;
                source.push_ea = 0;
                plan.args.push_back(source);
                continue;
            }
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
