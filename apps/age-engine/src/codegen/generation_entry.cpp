// Module 03 M1b-1c: shared generation-entry checks (see the header). The code
// is the verbatim M1b-1c extraction of the old generate_function entry checks;
// diagnostics and ordering are unchanged.
#include "codegen/generation_entry.h"

#include <cstddef>
#include <string>
#include <utility>

#include "codegen/diagnostic_util.h"
#include "codegen/result.h"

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

constexpr const char* kFormUnsupported = "gen.form_unsupported";

using detail::fail;
using detail::make_diag;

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
    // WORKAROUND: only I32/EAX/32 returns are modeled; reject other shapes
    // until multi-register/width return lowering exists.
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

}  // namespace

// Registers that an ABI declares as incoming register parameters. EBP/ESP are
// never incoming value registers for the generation entry. Exported (M2) so
// the driver builds the exposure-only CallerAbiObservation with this single
// parameter interpretation instead of duplicating it in A1.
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

bool check_generation_entry(const abi::FunctionEntry& entry,
                            const FunctionAnalysis& analysis,
                            LeafCodegenResult* out,
                            abi::HostSignature* host_signature,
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
    HostSignature signature;
    std::string lower_reason;
    if (!lower_signature(entry.abi, &signature, &lower_reason)) {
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
    *host_signature = std::move(signature);
    return true;
}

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

}  // namespace age::engine::codegen
