// Module 03 slice S1a: V1 leaf function (caller-supplied ABI) -> SSA low-level C++.
//
// See leaf_codegen.h for the closed instruction table, ABI/range requirements,
// diagnostics, and failure/output semantics.
#include "codegen/leaf_codegen.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/abi_facts.h"
#include "codegen/classify.h"
#include "codegen/decode.h"
#include "codegen/v2_fastcall_cfg.h"
#include "codegen/v3_cfg.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostParam;
using age::engine::abi::HostSignature;
using age::engine::abi::kUnknownAbi;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;

constexpr std::size_t kGprCount = 8;

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

std::string format_u32_literal(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08xu", static_cast<unsigned>(value));
    return buffer;
}

const char* gpr32_name(u8 index) {
    static constexpr const char* kNames[kGprCount] = {
        "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI",
    };
    return index < kGprCount ? kNames[index] : "?";
}

bool is_leaf_writable_gpr(u8 index) {
    return index == static_cast<u8>(Gpr32::Eax) ||
           index == static_cast<u8>(Gpr32::Ecx) ||
           index == static_cast<u8>(Gpr32::Edx);
}

bool is_frame_gpr(u8 index) {
    return index == static_cast<u8>(Gpr32::Esp) ||
           index == static_cast<u8>(Gpr32::Ebp);
}

bool is_value_gpr32(const Operand& operand, u8* index) {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 || operand.reg.index >= kGprCount) {
        return false;
    }
    if (is_frame_gpr(operand.reg.index)) {
        return false;
    }
    if (index != nullptr) {
        *index = operand.reg.index;
    }
    return true;
}

// xor r,r and sub r,r with the same non-ESP/EBP 32-bit GPR are zeroing
// idioms (design 02 §2.4.3; same predicate as abi_facts' is_zeroing_idiom).
// They read neither operand and define the destination as zero. Different
// registers (xor eax,ecx) and immediate forms remain read-modify-write.
bool is_zeroing_idiom(const DecodedInsn& insn, const Operand& dst,
                      const Operand& src) {
    if (insn.op != Op::Xor && insn.op != Op::Sub) {
        return false;
    }
    if (src.kind != OperandKind::Reg) {
        return false;
    }
    u8 dst_index = 0;
    u8 src_index = 0;
    if (!is_value_gpr32(dst, &dst_index) ||
        !is_value_gpr32(src, &src_index)) {
        return false;
    }
    return dst_index == src_index;
}

const char* ret_kind_name(RetKind kind) {
    switch (kind) {
        case RetKind::Void: return "Void";
        case RetKind::I32: return "I32";
        case RetKind::I64: return "I64";
        case RetKind::F32: return "F32";
        case RetKind::F64: return "F64";
        case RetKind::V128: return "V128";
        case RetKind::OtherRegs: return "OtherRegs";
        case RetKind::Sret: return "Sret";
    }
    return "Unknown";
}

const char* abi_class_name(AbiClass cls) {
    switch (cls) {
        case AbiClass::I32: return "I32";
        case AbiClass::I64: return "I64";
        case AbiClass::F32: return "F32";
        case AbiClass::F64: return "F64";
        case AbiClass::V128: return "V128";
        case AbiClass::ByvalAggregate: return "ByvalAggregate";
        case AbiClass::VarargBlock: return "VarargBlock";
        case AbiClass::VaListPtr: return "VaListPtr";
        case AbiClass::SretPtr: return "SretPtr";
        case AbiClass::Unknown: return "Unknown";
    }
    return "Unknown";
}

Diagnostic make_diagnostic(std::string code, std::string form,
                           std::string reason, guest_ea fn_ea,
                           std::optional<guest_ea> insn_ea,
                           std::optional<std::string> mnemonic) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = std::move(code);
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

// Caller must already have a non-null `out`; on failure `*out` stays intact.
bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

// Shape data helpers for the legacy per-scope ABI checks. They describe
// interface data only; the shared validate_abi_shape owns the comparisons.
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

GuestParamShape i32_ecx_param_shape() {
    GuestParamShape shape;
    shape.cls = AbiClass::I32;
    shape.size = 4;
    shape.is_this = true;
    shape.loc.kind = Location::Kind::Reg;
    shape.loc.reg = Reg::ECX;
    shape.loc.reg_hi = Reg::NONE;
    shape.loc.reg_width = 32;
    shape.loc.stack_off = 0;
    shape.loc.size = 4;
    return shape;
}

Location ecx_register_location() {
    Location loc;
    loc.kind = Location::Kind::Reg;
    loc.reg = Reg::ECX;
    loc.reg_hi = Reg::NONE;
    loc.reg_width = 32;
    loc.stack_off = 0;
    loc.size = 4;
    return loc;
}

// Single host-signature lowering for every generator in this file. The
// per-scope shape checks above/below stay as they are in P1; this helper only
// turns the validated GuestAbi data into the shared base-first host signature
// and parameter names. No ABI name, EA, or body byte is consulted.
bool lower_host_signature(const FunctionEntry& entry, const char* form,
                          HostSignature* signature, Diagnostic* diagnostic) {
    HostAbiContract contract;
    age::engine::abi::AbiLoweringError error;
    if (!age::engine::abi::lower_guest_abi(entry.abi, contract, signature,
                                           &error)) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing,
                                    error.form.empty() ? form : error.form,
                                    "host ABI lowering failed: " +
                                        error.reason,
                                    entry.ea, std::nullopt, std::nullopt));
    }
    return true;
}

// Validate the caller-supplied ABI against the V1 leaf contract. No field is
// ever inferred from the function body, name, or EA. The structural checks live
// in the shared validate_abi_shape; this wrapper only supplies shape data and
// maps violations back to the legacy V1 diagnostics/order.
bool validate_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "leaf_abi";

    // Legacy order: identity, then params_count/params, then arg area, then
    // return shape. The V1 contract never checked this/cleanup metadata.
    AbiShapeConstraints identity_and_params;
    identity_and_params.require_direct_arg_area = false;
    identity_and_params.check_this = false;
    identity_and_params.check_ret = false;
    identity_and_params.check_cleanup = false;
    identity_and_params.params_count = 0;
    identity_and_params.params.clear();
    AbiShapeViolation violation;
    if (!validate_abi_shape(entry, identity_and_params, &violation)) {
        switch (violation.kind) {
            case AbiShapeViolationKind::kUnknownAbiId:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, form,
                                "V1 leaf requires an ABI identity: "
                                "FunctionEntry.abi_id is kUnknownAbi (0)",
                                fn_ea, std::nullopt, std::nullopt));
            case AbiShapeViolationKind::kAbiIdMismatch:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, form,
                                "V1 leaf requires entry.abi.id == "
                                "entry.abi_id; got abi.id=" +
                                    std::to_string(abi.id) +
                                    " entry.abi_id=" +
                                    std::to_string(entry.abi_id),
                                fn_ea, std::nullopt, std::nullopt));
            case AbiShapeViolationKind::kParamCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, form,
                                "V1 leaf requires a zero-parameter ABI; got "
                                "params_count=" +
                                    std::to_string(abi.params_count) +
                                    " with " +
                                    std::to_string(abi.params.size()) +
                                    " declared parameter(s)",
                                fn_ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, form,
                                "V1 leaf ABI validation failed unexpectedly",
                                fn_ea, std::nullopt, std::nullopt));
        }
    }

    AbiShapeConstraints arg_area_and_return;
    arg_area_and_return.check_this = false;
    arg_area_and_return.check_cleanup = false;
    arg_area_and_return.params_count = 0;
    arg_area_and_return.params.clear();
    arg_area_and_return.ret_kind = RetKind::I32;
    arg_area_and_return.ret_value_cls = AbiClass::I32;
    arg_area_and_return.ret_regs = RegSet::of(Reg::EAX);
    arg_area_and_return.ret_width_bits = 32;
    if (validate_abi_shape(entry, arg_area_and_return, &violation)) {
        return true;
    }
    switch (violation.kind) {
        case AbiShapeViolationKind::kArgAreaMode:
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, form,
                            "V1 leaf requires ArgAreaMode::Direct; got " +
                                std::string(abi.arg_area_mode ==
                                                    ArgAreaMode::InMemory
                                                ? "InMemory"
                                                : "unknown"),
                            fn_ea, std::nullopt, std::nullopt));
        case AbiShapeViolationKind::kRetKind:
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, form,
                            "V1 leaf requires RetKind::I32; got " +
                                std::string(ret_kind_name(abi.ret.kind)),
                            fn_ea, std::nullopt, std::nullopt));
        case AbiShapeViolationKind::kRetValueClass:
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, form,
                            "V1 leaf requires ReturnDesc.value_cls == "
                            "AbiClass::I32; got " +
                                std::string(abi_class_name(abi.ret.value_cls)),
                            fn_ea, std::nullopt, std::nullopt));
        case AbiShapeViolationKind::kRetRegs:
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, form,
                            "V1 leaf requires ReturnDesc.regs == {EAX}; got "
                            "mask " +
                                format_u32_literal(abi.ret.regs.mask()),
                            fn_ea, std::nullopt, std::nullopt));
        case AbiShapeViolationKind::kRetWidth:
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, form,
                            "V1 leaf requires a 32-bit I32 return; got "
                            "width_bits=" +
                                std::to_string(abi.ret.width_bits),
                            fn_ea, std::nullopt, std::nullopt));
        default:
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, form,
                            "V1 leaf ABI validation failed unexpectedly",
                            fn_ea, std::nullopt, std::nullopt));
    }
}

// Validate the caller-supplied V2 simple-frame ABI. No field is inferred from
// the function body, name, or EA. The structural checks live in the shared
// validate_abi_shape; this wrapper only supplies shape data and maps
// violations back to the legacy V2 diagnostics/order. unique_cleanup_form is
// non-null only for callers whose legacy contract also required one unique
// normal return (the diagnostics kept a distinct form for that check).
bool validate_v2_abi(const FunctionEntry& entry, const char* scope_name,
                     bool allow_single_param, const char* unique_cleanup_form,
                     Diagnostic* diagnostic) {
    const std::string v2_scope = scope_name;
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.allow_this_loc_none = true;
    if (allow_single_param) {
        constraints.min_params_count = 1;
        constraints.max_params_count = 2;
        constraints.params.resize(2);
    } else {
        constraints.params_count = 2;
        constraints.params.resize(2);
    }
    for (std::size_t i = 0; i < constraints.params.size(); ++i) {
        constraints.params[i] =
            i32_stack_param_shape(static_cast<u16>(i * 4));
    }
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;
    constraints.check_cleanup_unique_or_count = unique_cleanup_form != nullptr;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(v2_scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(v2_scope + " requires entry.abi.id == "
                                     "entry.abi_id; got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(v2_scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(v2_scope +
                          " requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(
                v2_scope +
                (allow_single_param
                     ? " requires one or two I32 stack parameters; got "
                       "params_count="
                     : " requires exactly two I32 stack parameters; got "
                       "params_count=") +
                std::to_string(abi.params_count) + " with " +
                std::to_string(abi.params.size()) +
                " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(v2_scope + " parameter " +
                          std::to_string(violation.param_index) +
                          " must be I32 size 4 at Stack(stack_off " +
                          std::to_string(violation.param_index * 4) +
                          ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(v2_scope + " requires RetKind::I32; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                v2_scope +
                " requires ReturnDesc.value_cls == AbiClass::I32; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(v2_scope + " requires ReturnDesc.regs == {EAX}; "
                                     "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(v2_scope +
                          " requires a 32-bit I32 return; got width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(v2_scope +
                          " requires Caller cleanup with ret_imm_bytes == 0 "
                          "(cdecl)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeAbiMissing,
                    unique_cleanup_form != nullptr ? unique_cleanup_form
                                                   : form,
                    v2_scope +
                        " requires Caller cleanup with unique_ret and "
                        "normal_ret_count 1",
                    fn_ea, std::nullopt, std::nullopt));
        default:
            return reject(v2_scope +
                          " ABI validation failed unexpectedly");
    }
}

// Validate the caller-supplied V2 I64 ABI. No field is inferred from the
// function body, name, or EA. The structural checks live in the shared
// validate_abi_shape; this wrapper only supplies shape data and maps
// violations back to the legacy V2 I64 diagnostics/order.
bool validate_v2_i64_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const std::string scope = "V2 I64";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_i64_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.params_count = 1;
    constraints.params.resize(1);
    constraints.params[0] = i32_stack_param_shape(0);
    constraints.ret_kind = RetKind::I64;
    constraints.ret_value_cls = AbiClass::I64;
    constraints.ret_regs = RegSet::of(Reg::EAX).with(Reg::EDX);
    constraints.ret_width_bits = 64;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope + " requires entry.abi.id == entry.abi_id; "
                                  "got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(scope +
                          " requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires exactly one I32 stack parameter; got "
                          "params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(scope + " parameter " +
                          std::to_string(violation.param_index) +
                          " must be I32 size 4 at Stack(stack_off " +
                          std::to_string(violation.param_index * 4) +
                          ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::I64; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope +
                " requires ReturnDesc.value_cls == AbiClass::I64; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {EAX,EDX}; "
                                  "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope +
                          " requires a 64-bit I64 return; got width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Caller cleanup with ret_imm_bytes == 0 "
                          "(cdecl)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires Caller cleanup with unique_ret and "
                          "normal_ret_count 1");
        default:
            return reject(scope + " ABI validation failed unexpectedly");
    }
}

// Validate the caller-supplied V2 memory+shift ABI. No field is inferred from
// the function body, name, or EA. The structural checks live in the shared
// validate_abi_shape; this wrapper only supplies shape data and maps
// violations back to the legacy V2 shift diagnostics/order.
bool validate_v2_shift_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const std::string scope = "V2 shift";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_shift_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.params_count = 1;
    constraints.params.resize(1);
    constraints.params[0] = i32_stack_param_shape(0);
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope + " requires entry.abi.id == entry.abi_id; "
                                  "got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(scope +
                          " requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires exactly one I32 stack parameter; got "
                          "params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(scope + " parameter " +
                          std::to_string(violation.param_index) +
                          " must be I32 size 4 at Stack(stack_off " +
                          std::to_string(violation.param_index * 4) +
                          ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::I32; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope +
                " requires ReturnDesc.value_cls == AbiClass::I32; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {EAX}; "
                                  "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope +
                          " requires a 32-bit I32 return; got width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Caller cleanup with ret_imm_bytes == 0 "
                          "(cdecl)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires Caller cleanup with unique_ret and "
                          "normal_ret_count 1");
        default:
            return reject(scope + " ABI validation failed unexpectedly");
    }
}

// Validate the caller-supplied V2 FP ABI. No field is inferred from the
// function body, name, or EA. The structural checks live in the shared
// validate_abi_shape; this wrapper only supplies shape data and maps
// violations back to the legacy V2 FP diagnostics/order.
bool validate_v2_fp_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const std::string scope = "V2 FP";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_fp_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.params_count = 1;
    constraints.params.resize(1);
    constraints.params[0] = i32_stack_param_shape(0);
    constraints.ret_kind = RetKind::F64;
    constraints.ret_value_cls = AbiClass::F64;
    constraints.ret_regs = RegSet::of(Reg::ST0);
    constraints.ret_width_bits = 64;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope + " requires entry.abi.id == entry.abi_id; "
                                  "got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(scope +
                          " requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires exactly one I32 stack parameter; got "
                          "params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(scope + " parameter " +
                          std::to_string(violation.param_index) +
                          " must be I32 size 4 at Stack(stack_off " +
                          std::to_string(violation.param_index * 4) +
                          ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::F64; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope +
                " requires ReturnDesc.value_cls == AbiClass::F64; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {ST0}; "
                                  "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope +
                          " requires a 64-bit F64/ST0 return; got "
                          "width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Caller cleanup with ret_imm_bytes == 0 "
                          "(cdecl)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires Caller cleanup with unique_ret and "
                          "normal_ret_count 1");
        default:
            return reject(scope + " ABI validation failed unexpectedly");
    }
}

// Validate the caller-supplied V2 write/zeroing ABI. No field is inferred from
// the function body, name, or EA. The structural checks live in the shared
// validate_abi_shape; this wrapper only supplies shape data and maps
// violations back to the legacy V2 write diagnostics/order.
bool validate_v2_write_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const std::string scope = "V2 write";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_write_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.params_count = 1;
    constraints.params.resize(1);
    constraints.params[0] = i32_stack_param_shape(0);
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope + " requires entry.abi.id == entry.abi_id; "
                                  "got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(scope +
                          " requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires exactly one I32 stack parameter; got "
                          "params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(scope + " parameter " +
                          std::to_string(violation.param_index) +
                          " must be I32 size 4 at Stack(stack_off " +
                          std::to_string(violation.param_index * 4) +
                          ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::I32; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope +
                " requires ReturnDesc.value_cls == AbiClass::I32; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {EAX}; "
                                  "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope +
                          " requires a 32-bit I32 return; got width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Caller cleanup with ret_imm_bytes == 0 "
                          "(cdecl)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires Caller cleanup with unique_ret and "
                          "normal_ret_count 1");
        default:
            return reject(scope + " ABI validation failed unexpectedly");
    }
}

// Validate the caller-supplied V2 write/read (stdcall copy) ABI. No field is
// inferred from the function body, name, or EA. The structural checks live in
// the shared validate_abi_shape; this wrapper only supplies shape data and
// maps violations back to the legacy V2 write-read diagnostics/order.
bool validate_v2_write_read_abi(const FunctionEntry& entry,
                                Diagnostic* diagnostic) {
    const std::string scope = "V2 write-read";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_write_read_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.params_count = 2;
    constraints.params.resize(2);
    constraints.params[0] = i32_stack_param_shape(0);
    constraints.params[1] = i32_stack_param_shape(4);
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Callee;
    constraints.cleanup_ret_imm_bytes = 8;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope + " requires entry.abi.id == entry.abi_id; "
                                  "got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(scope +
                          " requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires exactly two I32 stack parameters; got "
                          "params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(scope + " parameter " +
                          std::to_string(violation.param_index) +
                          " must be I32 size 4 at Stack(stack_off " +
                          std::to_string(violation.param_index * 4) +
                          ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::I32; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope +
                " requires ReturnDesc.value_cls == AbiClass::I32; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {EAX}; "
                                  "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope +
                          " requires a 32-bit I32 return; got width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Callee cleanup with ret_imm_bytes == 8 "
                          "(stdcall; two I32 stack parameters)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires Callee cleanup with ret_imm_bytes 8, "
                          "unique_ret and normal_ret_count 1");
        default:
            return reject(scope + " ABI validation failed unexpectedly");
    }
}

// Validate the caller-supplied V2 thiscall ABI. No field is inferred from the
// function body, name, or EA. The structural checks live in the shared
// validate_abi_shape; this wrapper only supplies shape data and maps
// violations back to the legacy V2 thiscall diagnostics/order.
bool validate_v2_this_abi(const FunctionEntry& entry,
                          Diagnostic* diagnostic) {
    const std::string scope = "V2 thiscall";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_this_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = false;
    constraints.allow_this_loc_none = false;
    constraints.allowed_this_loc = ecx_register_location();
    constraints.params_count = 3;
    constraints.params.resize(3);
    constraints.params[0] = i32_ecx_param_shape();
    constraints.params[1] = i32_stack_param_shape(0);
    constraints.params[2] = i32_stack_param_shape(4);
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Callee;
    constraints.cleanup_ret_imm_bytes = 8;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope + " requires entry.abi.id == entry.abi_id; "
                                  "got abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(scope + " requires ArgAreaMode::Direct; got " +
                          std::string(abi.arg_area_mode ==
                                              ArgAreaMode::InMemory
                                          ? "InMemory"
                                          : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(
                scope +
                " requires this_unused=false and this_loc == Register ECX "
                "(width 32, size 4); the guest this pointer is an ECX "
                "register parameter");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires params_count=3 (params[0] this + two "
                          "I32 stack parameters); got params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam: {
            if (violation.param_index == 0) {
                return reject(
                    scope +
                    " params[0] must be the ECX this: index 0, I32/size 4 at "
                    "Register ECX (width 32, size 4), is_this=true; the "
                    "this is in GuestAbi.params, not only in this_loc");
            }
            const std::size_t index = violation.param_index;
            return reject(scope + " params[" + std::to_string(index) +
                          "] must be I32 size 4 at Stack(stack_off " +
                          std::to_string((index - 1) * 4) +
                          ", size 4), index " + std::to_string(index) +
                          ", is_this=false");
        }
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::I32; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope +
                " requires ReturnDesc.value_cls == AbiClass::I32; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {EAX}; "
                                  "got mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope +
                          " requires a 32-bit I32 return; got width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Callee cleanup with ret_imm_bytes == 8 "
                          "(thiscall; two I32 stack parameters)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires Callee cleanup with ret_imm_bytes 8, "
                          "unique_ret and normal_ret_count 1");
        default:
            return reject(scope + " ABI validation failed unexpectedly");
    }
}

// Validate the single NormalBody range against the supplied code slice.
bool validate_range(const FunctionEntry& entry, std::span<const u8> code,
                    guest_ea code_base, const char* leaf_kind,
                    Diagnostic* diagnostic) {
    const char* form = "function_range";
    const std::string prefix = std::string(leaf_kind) + " requires ";
    if (entry.ea == 0) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, "function_ea",
                        prefix + "a non-zero function EA; 0 is the "
                                 "reserved null guest_fn32",
                        entry.ea, std::nullopt, std::nullopt));
    }
    if (entry.ranges.size() != 1) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        prefix + "FunctionEntry.ranges to contain exactly "
                                 "one NormalBody range; got " +
                            std::to_string(entry.ranges.size()) + " range(s)",
                        entry.ea, std::nullopt, std::nullopt));
    }
    const CodeRange& range = entry.ranges.front();
    if (range.role != RangeRole::NormalBody) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeLayoutMismatch, form,
                                    prefix + "the single range to be "
                                             "NormalBody",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (range.begin != entry.ea) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        prefix + "range.begin == entry.ea; range.begin=" +
                            format_ea(range.begin) +
                            " entry.ea=" + format_ea(entry.ea),
                        entry.ea, std::nullopt, std::nullopt));
    }
    if (range.end < range.begin) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        prefix + "range.end >= range.begin; begin=" +
                            format_ea(range.begin) + " end=" +
                            format_ea(range.end),
                        entry.ea, std::nullopt, std::nullopt));
    }
    const u64 range_size =
        static_cast<u64>(range.end) - static_cast<u64>(range.begin);
    if (range_size != static_cast<u64>(code.size())) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, form,
                        prefix + "range.end - range.begin == code.size(); "
                                 "range size=" +
                            std::to_string(range_size) + " code.size()=" +
                            std::to_string(code.size()),
                        entry.ea, std::nullopt, std::nullopt));
    }
    if (code_base != entry.ea) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeLayoutMismatch, "code_base",
                        prefix + "code_base == entry.ea; code_base=" +
                            format_ea(code_base) +
                            " entry.ea=" + format_ea(entry.ea),
                        entry.ea, std::nullopt, std::nullopt));
    }
    return true;
}
}  // namespace

bool generate_leaf_function(const FunctionEntry& entry,
                            std::span<const u8> code, guest_ea code_base,
                            LeafCodegenResult* out, Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "leaf_result",
                                    "generate_leaf_function requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, "V1 leaf", diagnostic)) {
        return false;
    }
    if (!validate_abi(entry, diagnostic)) {
        return false;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "leaf_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    if (code.empty()) {
        // Empty guest code is a decode failure (EmptyInput); produce the same
        // shared diagnostic shape as every other decode failure.
        DecodeResult decoded = decode_instruction(code, entry.ea);
        if (decoded.error.has_value()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeDecodeError, "leaf_code",
                                    "empty guest code range produced no "
                                    "instruction",
                                    entry.ea, entry.ea, std::nullopt));
    }

    std::array<std::optional<std::string>, kGprCount> regs;
    std::vector<std::string> body_lines;
    u32 next_value = 0;

    auto emit_value = [&](std::string expression) -> std::string {
        std::string name = "v" + std::to_string(next_value++);
        body_lines.push_back("    const u32 " + name + " = " + expression + ";");
        return name;
    };

    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "leaf_instruction",
                                        "decoder returned an invalid instruction "
                                        "length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }

        ClassifyResult classified = classify_v1(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            if (value.code == kDiagCodeEspUnsupported) {
                // The V1 leaf restriction is stricter than S0a: any ESP/EBP
                // value operation is gen.form_unsupported here.
                value.code = kDiagCodeFormUnsupported;
                if (!value.form.has_value() || value.form->empty()) {
                    value.form = "leaf_frame_register";
                }
                value.reason =
                    "V1 leaf does not allow guest ESP/EBP value operations "
                    "(structure-only): " +
                    value.reason;
            }
            return fail(diagnostic, std::move(value));
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code, std::string form,
                           std::string reason) {
            return fail(diagnostic,
                        make_diagnostic(
                            code, std::move(form), std::move(reason), entry.ea,
                            insn.ea,
                            insn.mnemonic.empty()
                                ? std::nullopt
                                : std::optional<std::string>(insn.mnemonic)));
        };

        // Structural forms are skipped: there is no guest ESP/EBP state in
        // the output and no guest stack operation is emitted.
        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::PopEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::SubEspImm:
                    offset += insn.length;
                    continue;
                case StructuralKind::Ret:
                case StructuralKind::RetImm:
                    break;
                case StructuralKind::None:
                default:
                    return fail_at(kDiagCodeFormUnsupported,
                                   "leaf_structure",
                                   "structural form is outside the V1 leaf table");
            }
        } else if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "leaf_role",
                           "instruction role is outside the V1 leaf table");
        }

        if (facts.structure == StructuralKind::Ret ||
            facts.structure == StructuralKind::RetImm) {
            if (!regs[static_cast<u8>(Gpr32::Eax)].has_value()) {
                return fail_at(kDiagCodeUndefValueUse, "ret_return_value",
                               "ret at " + format_ea(insn.ea) +
                                   " reached without a defined EAX SSA value");
            }
            const u32 ret_imm =
                facts.structure == StructuralKind::RetImm
                    ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                    : 0;
            if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                return fail_at(
                    kDiagCodeLayoutMismatch, "ret_imm",
                    "ret immediate does not match ABI cleanup.ret_imm_bytes; "
                    "ret_imm=" +
                        std::to_string(ret_imm) +
                        " abi.cleanup.ret_imm_bytes=" +
                        std::to_string(entry.abi.cleanup.ret_imm_bytes));
            }
            if (offset + insn.length != code.size()) {
                const std::size_t trailing =
                    code.size() - (offset + insn.length);
                return fail_at(
                    kDiagCodeFormUnsupported, "ret_trailing_bytes",
                    "ret at " + format_ea(insn.ea) + " leaves " +
                        std::to_string(trailing) + " trailing byte(s) at " +
                        format_ea(insn.ea + static_cast<guest_ea>(insn.length)) +
                        "; the V1 leaf range must end at ret");
            }

            std::string definition;
            definition += "// guest fn " + format_ea(entry.ea) + "\n";
            definition += signature + " {\n";
            for (const std::string& line : body_lines) {
                definition += line;
                definition += "\n";
            }
            definition +=
                "    return " + regs[static_cast<u8>(Gpr32::Eax)].value() +
                ";\n";
            definition += "}";

            LeafCodegenResult result;
            result.symbol = symbol;
            result.declaration = declaration;
            result.definition = std::move(definition);
            *out = std::move(result);
            return true;
        }

        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        auto read_value_reg = [&](const Operand& operand,
                                  std::string* value_out) -> bool {
            if (operand.kind != OperandKind::Reg ||
                operand.reg.cls != RegClass::Gpr32 ||
                operand.reg.index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_operand",
                               "V1 leaf value source must be a 32-bit GPR");
            }
            const u8 index = operand.reg.index;
            if (is_frame_gpr(index)) {
                return fail_at(kDiagCodeFormUnsupported,
                               "leaf_frame_register",
                               "V1 leaf does not allow guest ESP/EBP value "
                               "operations (structure-only)");
            }
            if (!regs[index].has_value()) {
                return fail_at(kDiagCodeUndefValueUse, "read_undef_reg",
                               "read of undefined GPR " +
                                   std::string(gpr32_name(index)) +
                                   " at " + format_ea(insn.ea) +
                                   "; all GPRs are undefined at V1 leaf entry");
            }
            *value_out = regs[index].value();
            return true;
        };

        auto require_value_dst = [&](const Operand& operand, u8* index_out) -> bool {
            if (operand.kind != OperandKind::Reg ||
                operand.reg.cls != RegClass::Gpr32 ||
                operand.reg.index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_operand",
                               "V1 leaf value destination must be a 32-bit GPR");
            }
            if (!is_leaf_writable_gpr(operand.reg.index)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "leaf_register_restriction",
                    "V1 leaf allows writes only to EAX/ECX/EDX; destination " +
                        std::string(gpr32_name(operand.reg.index)) +
                        " is outside the leaf restriction");
            }
            *index_out = operand.reg.index;
            return true;
        };

        const char* arithmetic_op = nullptr;
        switch (insn.op) {
            case Op::Add: arithmetic_op = "+"; break;
            case Op::Sub: arithmetic_op = "-"; break;
            case Op::And: arithmetic_op = "&"; break;
            case Op::Or: arithmetic_op = "|"; break;
            case Op::Xor: arithmetic_op = "^"; break;
            default: break;
        }

        if (insn.op == Op::Mov) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_mov",
                               "mov requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            std::string value_name;
            if (src.kind == OperandKind::Imm) {
                value_name =
                    emit_value(format_u32_literal(static_cast<u32>(src.imm)));
            } else if (src.kind == OperandKind::Reg) {
                std::string source_value;
                if (!read_value_reg(src, &source_value)) {
                    return false;
                }
                value_name = emit_value(std::move(source_value));
            } else {
                return fail_at(kDiagCodeFormUnsupported, "leaf_mov",
                               "V1 leaf mov accepts only r32,r32 and r32,imm; "
                               "memory and other operand kinds are rejected");
            }
            regs[dst_index] = std::move(value_name);
            offset += insn.length;
            continue;
        }

        if (arithmetic_op != nullptr) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "leaf_arithmetic",
                               "V1 leaf arithmetic requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            // xor r,r / sub r,r (same non-ESP/EBP 32-bit GPR) are zeroing
            // idioms: they read neither operand, do not require a defined
            // GPR, and write the destination to a zero SSA value. Still use
            // the V1 write restriction checked above. Flags remain unmodelled.
            if (is_zeroing_idiom(insn, insn.operands[0], insn.operands[1])) {
                regs[dst_index] = emit_value("0u");
                offset += insn.length;
                continue;
            }
            // Other arithmetic forms are read-modify-write: the destination is
            // also a source (a write restriction was reported first).
            std::string lhs_value;
            if (!read_value_reg(insn.operands[0], &lhs_value)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            std::string rhs_value;
            if (src.kind == OperandKind::Imm) {
                rhs_value = format_u32_literal(static_cast<u32>(src.imm));
            } else if (src.kind == OperandKind::Reg) {
                if (!read_value_reg(src, &rhs_value)) {
                    return false;
                }
            } else {
                return fail_at(kDiagCodeFormUnsupported, "leaf_arithmetic",
                               "V1 leaf arithmetic accepts only r32,r32 and "
                               "r32,imm; memory operands are rejected");
            }
            std::string value_name = emit_value("(" + lhs_value + " " +
                                                arithmetic_op + " " +
                                                rhs_value + ")");
            regs[dst_index] = std::move(value_name);
            offset += insn.length;
            continue;
        }

        std::string form = "leaf_op";
        if (!insn.mnemonic.empty()) {
            form += ":" + insn.mnemonic;
        }
        return fail_at(
            kDiagCodeFormUnsupported, form,
            "instruction is outside the V1 leaf table (only nop/structural "
            "frame forms, 32-bit GPR mov, and 32-bit GPR add/sub/and/or/xor "
            "are supported; branches, cmp/test, calls, memory, narrow/wide "
            "forms, x87/SSE/MMX, rep/lock/segment prefixes are rejected)");
    }

    return fail(diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "leaf_epilogue",
                                "V1 leaf function has no ret within its code "
                                "range",
                                entry.ea, std::nullopt, std::nullopt));
}


namespace {

bool generate_v2_impl(const FunctionEntry& entry, std::span<const u8> code,
                      guest_ea code_base, bool memory_scope,
                      LeafCodegenResult* out, Diagnostic* diagnostic) {
    const char* scope_name =
        memory_scope ? "V2 memory" : "V2 simple-frame";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "v2_leaf_result",
                                    std::string(scope_name) +
                                        " codegen requires a non-null output "
                                        "pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_abi(entry, scope_name, memory_scope, nullptr,
                         diagnostic)) {
        return false;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    // Every generated guest function has the host ABI base first (a host
    // pointer, not a guest parameter), then the guest ABI parameters. The
    // base is not counted in GuestAbi and does not change guest order/value/
    // cleanup.
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_abi", &host_signature, diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    if (code.empty()) {
        DecodeResult decoded = decode_instruction(code, entry.ea);
        if (decoded.error.has_value()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeDecodeError, "v2_leaf_code",
                                    "empty guest code range produced no "
                                    "instruction",
                                    entry.ea, entry.ea, std::nullopt));
    }

    std::array<std::optional<std::string>, kGprCount> regs;
    std::array<bool, kGprCount> known_zero{};
    std::vector<std::string> body_lines;
    u32 next_value = 0;
    bool used_rd32 = false;
    bool used_rd8 = false;

    auto emit_value = [&](std::string expression) -> std::string {
        std::string name = "v" + std::to_string(next_value++);
        body_lines.push_back("    const u32 " + name + " = " + expression + ";");
        return name;
    };

    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };

    auto param_expr = [&](std::size_t index) -> std::string {
        return host_signature.params[1 + index].name;
    };

    bool saw_push_ebp = false;
    bool saw_frame_base = false;
    bool in_epilogue = false;
    std::size_t offset = 0;

    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v2_leaf_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }

        ClassifyResult classified =
            memory_scope ? classify_v2_memory(insn, {}, entry.ea)
                         : classify_v2_simple_frame(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        const InsnFacts& facts = *classified.facts;

        auto fail_at = [&](const char* code_name, std::string form,
                           std::string reason) {
            return fail(diagnostic,
                        make_diagnostic(
                            code_name, std::move(form), std::move(reason),
                            entry.ea, insn.ea,
                            insn.mnemonic.empty()
                                ? std::nullopt
                                : std::optional<std::string>(insn.mnemonic)));
        };

        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset != 0 || saw_push_ebp) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_prologue",
                            std::string(scope_name) +
                                " requires push ebp as the first instruction");
                    }
                    saw_push_ebp = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp || saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_prologue",
                            std::string(scope_name) +
                                " requires mov ebp,esp immediately after push "
                                "ebp");
                    }
                    saw_frame_base = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base || in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_epilogue",
                            std::string(scope_name) +
                                " allows exactly one pop ebp, after the body");
                    }
                    in_epilogue = true;
                    offset += insn.length;
                    continue;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    if (!in_epilogue) {
                        return fail_at(
                            kDiagCodeFormUnsupported, "v2_frame_epilogue",
                            std::string(scope_name) +
                                " requires pop ebp immediately before the "
                                "return");
                    }
                    if (!regs[static_cast<u8>(Gpr32::Eax)].has_value()) {
                        return fail_at(
                            kDiagCodeUndefValueUse, "ret_return_value",
                            "ret at " + format_ea(insn.ea) +
                                " reached without a defined EAX SSA value");
                    }
                    const u32 ret_imm =
                        facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_at(
                            kDiagCodeLayoutMismatch, "ret_imm",
                            "ret immediate does not match ABI "
                            "cleanup.ret_imm_bytes; ret_imm=" +
                                std::to_string(ret_imm) +
                                " abi.cleanup.ret_imm_bytes=" +
                                std::to_string(
                                    entry.abi.cleanup.ret_imm_bytes));
                    }
                    if (offset + insn.length != code.size()) {
                        const std::size_t trailing =
                            code.size() - (offset + insn.length);
                        return fail_at(
                            kDiagCodeFormUnsupported, "ret_trailing_bytes",
                            "ret at " + format_ea(insn.ea) + " leaves " +
                                std::to_string(trailing) +
                                " trailing byte(s) at " +
                                format_ea(insn.ea +
                                          static_cast<guest_ea>(insn.length)) +
                                std::string(scope_name) +
                                " requires the range to end at ret");
                    }

                    std::string definition;
                    definition += "// guest fn " + format_ea(entry.ea);
                    if (memory_scope) {
                        std::string read_helpers =
                            "age::engine::mem::rd32";
                        if (used_rd32 && used_rd8) {
                            read_helpers = "age::engine::mem::rd32/rd8";
                        } else if (used_rd8) {
                            read_helpers = "age::engine::mem::rd8";
                        }
                        definition +=
                            " (probe-only V2 memory simple-frame leaf; host "
                            "params from stack args; guest memory reads via " +
                            read_helpers + "; no guest stack)\n";
                    } else {
                        definition +=
                            " (probe-only V2 simple-frame leaf; host params "
                            "from stack args; no guest stack)\n";
                    }
                    definition += signature + " {\n";
                    for (const std::string& line : body_lines) {
                        definition += line;
                        definition += "\n";
                    }
                    definition += "    return " +
                                  regs[static_cast<u8>(Gpr32::Eax)].value() +
                                  ";\n";
                    definition += "}";

                    LeafCodegenResult result;
                    result.symbol = symbol;
                    result.declaration = declaration;
                    result.definition = std::move(definition);
                    *out = std::move(result);
                    return true;
                }
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_frame_structure",
                        std::string(scope_name) +
                            " rejects this structural form");
            }
        }

        if (!saw_push_ebp || !saw_frame_base) {
            return fail_at(kDiagCodeFormUnsupported, "v2_frame_prologue",
                           std::string(scope_name) +
                               " requires push ebp; mov ebp,esp before the "
                               "body");
        }
        if (in_epilogue) {
            return fail_at(kDiagCodeFormUnsupported, "v2_frame_epilogue",
                           "instruction appears after the pop ebp epilogue");
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(kDiagCodeFormUnsupported, "v2_leaf_role",
                           std::string(scope_name) +
                               " rejects instructions outside its facts role");
        }
        if (insn.op == Op::Nop) {
            offset += insn.length;
            continue;
        }

        auto read_gpr_value = [&](u8 index, std::string* value_out) -> bool {
            if (index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "v2_leaf_operand",
                               "V2 value source register index is invalid");
            }
            if (is_frame_gpr(index)) {
                return fail_at(kDiagCodeFormUnsupported,
                               "v2_frame_register",
                               std::string(scope_name) +
                                   " does not allow guest ESP/EBP value "
                                   "operations");
            }
            if (!regs[index].has_value()) {
                return fail_at(kDiagCodeUndefValueUse, "read_undef_reg",
                               "read of undefined GPR " +
                                   std::string(gpr32_name(index)) + " at " +
                                   format_ea(insn.ea) +
                                   "; all GPRs are undefined at " +
                                   std::string(scope_name) + " entry");
            }
            *value_out = regs[index].value();
            return true;
        };

        auto read_value_reg = [&](const Operand& operand,
                                  std::string* value_out) -> bool {
            if (operand.kind != OperandKind::Reg ||
                operand.reg.cls != RegClass::Gpr32 ||
                operand.reg.index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "v2_leaf_operand",
                               std::string(scope_name) +
                                   " value source must be a 32-bit GPR");
            }
            return read_gpr_value(operand.reg.index, value_out);
        };

        // Emit an unchecked 32-bit guest memory read through the 04 helper.
        // The EA is kept in the u32 guest domain: base SSA + disp (u32 wrap);
        // no host pointer is ever computed in generated code.
        auto read_memory_u32 = [&](const Operand& operand,
                                   std::string* value_out) -> bool {
            u32 disp = 0;
            if (!v2_memory_read_operand(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_memory",
                    std::string(scope_name) +
                        " requires a 32-bit [base+disp] guest memory read "
                        "with a non-frame base GPR and no index");
            }
            std::string base_value;
            if (!read_gpr_value(operand.mem.base.index, &base_value)) {
                return false;
            }
            std::string ea_value = base_value;
            if (disp != 0u) {
                ea_value = emit_value("(" + base_value + " + " +
                                      format_u32_literal(disp) + ")");
            }
            *value_out =
                emit_value("age::engine::mem::rd32(base, " + ea_value + ")");
            used_rd32 = true;
            return true;
        };

        // Emit an unchecked 8-bit guest memory read (movzx source) through
        // the 04 helper, with an explicit u32 conversion for the x86 zero
        // extension. The EA stays in the u32 guest domain.
        auto read_memory_u8 = [&](const Operand& operand,
                                  std::string* value_out) -> bool {
            u32 disp = 0;
            if (!v2_memory_read8_operand(operand, &disp)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_memory",
                    std::string(scope_name) +
                        " requires an 8-bit [base+disp] guest memory read "
                        "with a non-frame base GPR and no index");
            }
            std::string base_value;
            if (!read_gpr_value(operand.mem.base.index, &base_value)) {
                return false;
            }
            std::string ea_value = base_value;
            if (disp != 0u) {
                ea_value = emit_value("(" + base_value + " + " +
                                      format_u32_literal(disp) + ")");
            }
            *value_out = emit_value(
                "static_cast<u32>(age::engine::mem::rd8(base, " +
                ea_value + "))");
            used_rd8 = true;
            return true;
        };

        auto require_value_dst = [&](const Operand& operand, u8* index_out) -> bool {
            if (operand.kind != OperandKind::Reg ||
                operand.reg.cls != RegClass::Gpr32 ||
                operand.reg.index >= kGprCount) {
                return fail_at(kDiagCodeFormUnsupported, "v2_leaf_operand",
                               std::string(scope_name) +
                                   " value destination must be a 32-bit GPR");
            }
            if (!is_leaf_writable_gpr(operand.reg.index)) {
                return fail_at(kDiagCodeFormUnsupported,
                               "v2_register_restriction",
                               std::string(scope_name) +
                                   " allows writes only to EAX/ECX/EDX; "
                                   "destination " +
                                   std::string(gpr32_name(operand.reg.index)) +
                                   " is outside the restriction");
            }
            *index_out = operand.reg.index;
            return true;
        };

        const char* arithmetic_op = nullptr;
        switch (insn.op) {
            case Op::Add: arithmetic_op = "+"; break;
            case Op::Sub: arithmetic_op = "-"; break;
            case Op::And: arithmetic_op = "&"; break;
            case Op::Or: arithmetic_op = "|"; break;
            case Op::Xor: arithmetic_op = "^"; break;
            default: break;
        }

        if (insn.op == Op::Mov) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "v2_mov",
                               std::string(scope_name) +
                                   " mov requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            std::string value_name;
            if (src.kind == OperandKind::Reg) {
                std::string source_value;
                if (!read_value_reg(src, &source_value)) {
                    return false;
                }
                const u8 src_index = src.reg.index;
                value_name = emit_value(std::move(source_value));
                known_zero[dst_index] = known_zero[src_index];
            } else if (src.kind == OperandKind::Imm) {
                value_name =
                    emit_value(format_u32_literal(static_cast<u32>(src.imm)));
                known_zero[dst_index] = static_cast<u32>(src.imm) == 0u;
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    const std::optional<std::size_t> index =
                        param_for_disp(disp);
                    if (!index.has_value()) {
                        return fail_at(kDiagCodeLayoutMismatch, "v2_stack_arg",
                                       "stack-argument read [ebp+" +
                                           std::to_string(disp) +
                                           "] does not map to a declared V2 "
                                           "ABI stack parameter");
                    }
                    value_name = emit_value(param_expr(*index));
                    known_zero[dst_index] = false;
                } else if (memory_scope &&
                           v2_memory_read_operand(src, nullptr)) {
                    if (!read_memory_u32(src, &value_name)) {
                        return false;
                    }
                    known_zero[dst_index] = false;
                } else {
                    return fail_at(
                        kDiagCodeFormUnsupported, "v2_stack_arg",
                        memory_scope
                            ? "V2 memory mov source must be a 32-bit "
                              "[ebp+positive] stack-argument slot or a "
                              "32-bit [base+disp] guest memory read"
                            : "V2 simple frame only allows mov "
                              "r32,[ebp+positive] stack-argument reads");
                }
            } else {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_mov",
                    memory_scope
                        ? "V2 memory mov accepts only r32,r32, r32,imm, "
                          "r32,[ebp+positive] stack-argument reads and "
                          "r32,[base+disp] guest memory reads"
                        : "V2 mov accepts only r32,r32, r32,imm and "
                          "r32,[ebp+positive] stack-argument reads");
            }
            regs[dst_index] = std::move(value_name);
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Movzx) {
            if (!memory_scope) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_movzx",
                    "V2 simple frame does not support movzx; the byte movzx "
                    "form belongs to the V2 memory/V2 I64/V2 Shift/V3 CFG "
                    "scopes");
            }
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "v2_movzx",
                               "V2 memory movzx requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_movzx",
                    "V2 memory movzx only accepts movzx r32, byte ptr "
                    "[base+disp] with a non-frame 32-bit base and no index");
            }
            std::string value_name;
            if (!read_memory_u8(src, &value_name)) {
                return false;
            }
            known_zero[dst_index] = false;
            regs[dst_index] = std::move(value_name);
            offset += insn.length;
            continue;
        }

        if (arithmetic_op != nullptr) {
            if (insn.operand_count != 2) {
                return fail_at(kDiagCodeFormUnsupported, "v2_arithmetic",
                               std::string(scope_name) +
                                   " arithmetic requires exactly two operands");
            }
            u8 dst_index = 0;
            if (!require_value_dst(insn.operands[0], &dst_index)) {
                return false;
            }
            if (is_zeroing_idiom(insn, insn.operands[0], insn.operands[1])) {
                regs[dst_index] = emit_value("0u");
                known_zero[dst_index] = true;
                offset += insn.length;
                continue;
            }
            std::string lhs_value;
            if (!read_value_reg(insn.operands[0], &lhs_value)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            std::string rhs_value;
            if (src.kind == OperandKind::Imm) {
                rhs_value = format_u32_literal(static_cast<u32>(src.imm));
            } else if (src.kind == OperandKind::Reg) {
                if (!read_value_reg(src, &rhs_value)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Mem && memory_scope &&
                       v2_memory_read_operand(src, nullptr)) {
                if (!read_memory_u32(src, &rhs_value)) {
                    return false;
                }
            } else {
                return fail_at(
                    kDiagCodeFormUnsupported, "v2_arithmetic",
                    memory_scope
                        ? "V2 memory arithmetic accepts only r32,r32, r32,imm "
                          "and r32,[base+disp] guest memory reads"
                        : "V2 arithmetic accepts only r32,r32 and r32,imm");
            }
            std::string value_name = emit_value("(" + lhs_value + " " +
                                                arithmetic_op + " " +
                                                rhs_value + ")");
            regs[dst_index] = std::move(value_name);
            known_zero[dst_index] = false;
            offset += insn.length;
            continue;
        }

        if (insn.op == Op::Div) {
            if (memory_scope) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div",
                               "V2 memory does not support div; its closed "
                               "table has only guest memory reads");
            }
            if (insn.operand_count != 1 ||
                insn.operands[0].kind != OperandKind::Mem) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div",
                               "V2 div requires a 32-bit [ebp+positive] "
                               "stack-argument divisor");
            }
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(insn.operands[0], &disp)) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div",
                               "V2 div divisor is not a 32-bit "
                               "[ebp+positive] stack-argument slot");
            }
            const std::optional<std::size_t> index = param_for_disp(disp);
            if (!index.has_value()) {
                return fail_at(kDiagCodeLayoutMismatch, "v2_stack_arg",
                               "div divisor [ebp+" + std::to_string(disp) +
                                   "] does not map to a declared V2 ABI "
                                   "stack parameter");
            }
            const std::optional<std::string>& eax_value =
                regs[static_cast<u8>(Gpr32::Eax)];
            const std::optional<std::string>& edx_value =
                regs[static_cast<u8>(Gpr32::Edx)];
            if (!eax_value.has_value() || !edx_value.has_value()) {
                return fail_at(kDiagCodeUndefValueUse, "v2_div_operand",
                               "V2 div requires defined EAX and EDX SSA "
                               "values for the EDX:EAX dividend");
            }
            if (!known_zero[static_cast<u8>(Gpr32::Edx)]) {
                return fail_at(kDiagCodeFormUnsupported, "v2_div_edx_zero",
                               "V2 div requires EDX to be provably zero "
                               "(xor edx,edx / mov edx,0) at the div site");
            }
            const std::string div_value = "v" + std::to_string(next_value++);
            body_lines.push_back(
                "    const age::engine::rt::U32DivResult " + div_value +
                " = age::engine::rt::div_u32_zero_edx(" + eax_value.value() +
                ", " + param_expr(*index) + ");");
            const std::string quotient = "v" + std::to_string(next_value++);
            body_lines.push_back("    const u32 " + quotient + " = " +
                                 div_value + ".quotient;");
            const std::string remainder = "v" + std::to_string(next_value++);
            body_lines.push_back("    const u32 " + remainder + " = " +
                                 div_value + ".remainder;");
            regs[static_cast<u8>(Gpr32::Eax)] = quotient;
            regs[static_cast<u8>(Gpr32::Edx)] = remainder;
            known_zero[static_cast<u8>(Gpr32::Eax)] = false;
            known_zero[static_cast<u8>(Gpr32::Edx)] = false;
            offset += insn.length;
            continue;
        }

        std::string form = "v2_leaf_op";
        if (!insn.mnemonic.empty()) {
            form += ":" + insn.mnemonic;
        }
        return fail_at(kDiagCodeFormUnsupported, form,
                       std::string(scope_name) +
                           " rejects this instruction form");
    }

    return fail(diagnostic,
                make_diagnostic(kDiagCodeFormUnsupported, "v2_leaf_epilogue",
                                std::string(scope_name) +
                                    " function has no ret within its code "
                                    "range",
                                entry.ea, std::nullopt, std::nullopt));
}

}  // namespace

bool generate_v2_simple_frame_function(const FunctionEntry& entry,
                                       std::span<const u8> code,
                                       guest_ea code_base,
                                       LeafCodegenResult* out,
                                       Diagnostic* diagnostic) {
    return generate_v2_impl(entry, code, code_base, false, out, diagnostic);
}

bool generate_v2_memory_function(const FunctionEntry& entry,
                                 std::span<const u8> code, guest_ea code_base,
                                 LeafCodegenResult* out,
                                 Diagnostic* diagnostic) {
    return generate_v2_impl(entry, code, code_base, true, out, diagnostic);
}


bool generate_v2_flag_function(const FunctionEntry& entry,
                               std::span<const u8> code, guest_ea code_base,
                               LeafCodegenResult* out,
                               Diagnostic* diagnostic) {
    const char* scope_name = "V2 flag";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "v2_flag_result",
                                    "V2 flag codegen requires a non-null output "
                                    "pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_abi(entry, scope_name, false, "v2_flag_abi",
                         diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_flag_facts(code, entry.ea, entry.ea, &facts,
                               diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet{};
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_stack_arg_reads_map_to_abi_params = true;
    whole_constraints.normal_return_count = 1;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_flag_entry_live_in",
                                "V2 flag has a GPR read before write; the "
                                "two-parameter stack ABI has no register "
                                "parameters",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_flag_abi_writes",
                                "V2 flag requires GuestAbi.writes to equal "
                                "the analyzed exit_writes; abi.writes mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_flag_stack_arg",
                                "V2 flag stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 flag ABI "
                                    "stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_flag_returns",
                                "V2 flag codegen requires one normal return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_flag_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct FlagInsn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<FlagInsn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v2_flag_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }
        ClassifyResult classified = classify_v2_flag(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        FlagInsn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    const FlagsMask kFlagMask = kFlagCf | kFlagZf;
    std::vector<FlagsMask> live_after(insns.size(), 0);
    FlagsMask live = 0;
    for (std::size_t i = insns.size(); i-- > 0;) {
        live_after[i] = live;
        const FlagsMask written = insns[i].facts.flags.written & kFlagMask;
        const FlagsMask read = insns[i].facts.flags.read & kFlagMask;
        live = (read | (live & ~written)) & kFlagMask;
    }
    if (live != 0) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeUndefValueUse, "v2_flag_entry_flags",
                                    "V2 flag consumes CF/ZF before any definition "
                                    "on entry",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    bool cf_used = false;
    bool zf_used = false;
    for (FlagsMask mask : live_after) {
        cf_used = cf_used || ((mask & kFlagCf) != 0);
        zf_used = zf_used || ((mask & kFlagZf) != 0);
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_abi", &host_signature, diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    std::array<std::optional<std::string>, kGprCount> regs;
    std::vector<std::string> body_lines;
    u32 next_value = 0;
    auto emit_value = [&](std::string expression) -> std::string {
        std::string name = "v" + std::to_string(next_value++);
        body_lines.push_back("    const u32 " + name + " = " + expression + ";");
        return name;
    };
    auto param_expr = [&](std::size_t index) -> std::string {
        return host_signature.params[1 + index].name;
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_gpr_value = [&](const DecodedInsn& insn, u8 index,
                              std::string* value_out) -> bool {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported,
                             "v2_flag_register",
                             "V2 flag register index is invalid");
        }
        if (!regs[index].has_value()) {
            return fail_insn(insn, kDiagCodeUndefValueUse, "read_undef_reg",
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        *value_out = regs[index].value();
        return true;
    };
    auto read_operand_expr = [&](const DecodedInsn& insn,
                                 const Operand& operand,
                                 std::string* value_out) -> bool {
        if (operand.kind == OperandKind::Reg) {
            return read_gpr_value(insn, operand.reg.index, value_out);
        }
        if (operand.kind == OperandKind::Imm) {
            *value_out = format_u32_literal(static_cast<u32>(operand.imm));
            return true;
        }
        if (operand.kind == OperandKind::Mem) {
            u32 disp = 0;
            if (v2_simple_frame_arg_slot(operand, &disp)) {
                const std::optional<std::size_t> index =
                    param_for_disp(disp);
                if (!index.has_value()) {
                    return fail_insn(insn, kDiagCodeLayoutMismatch,
                                     "v2_flag_stack_arg",
                                     "stack-argument read [ebp+" +
                                         std::to_string(disp) +
                                         "] does not map to a declared V2 "
                                         "flag ABI stack parameter");
                }
                *value_out = param_expr(*index);
                return true;
            }
            if (!v2_memory_read_operand(operand, &disp)) {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_flag_memory",
                                 "memory operand is outside the V2 flag "
                                 "read-only 32-bit [base+disp] shape");
            }
            std::string base_value;
            if (!read_gpr_value(insn, operand.mem.base.index, &base_value)) {
                return false;
            }
            std::string ea_value = base_value;
            if (disp != 0u) {
                ea_value = emit_value("(" + base_value + " + " +
                                      format_u32_literal(disp) + ")");
            }
            *value_out = emit_value(
                "age::engine::mem::rd32(base, " + ea_value + ")");
            return true;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_flag_operand",
                         "operand is not a V2 flag value source");
    };
    auto require_writable_dst = [&](const DecodedInsn& insn,
                                    const Operand& operand,
                                    u8* index_out) -> bool {
        if (operand.kind != OperandKind::Reg ||
            operand.reg.cls != RegClass::Gpr32 ||
            operand.reg.index >= kGprCount ||
            !is_leaf_writable_gpr(operand.reg.index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported,
                             "v2_flag_register",
                             "V2 flag writes are limited to 32-bit EAX/ECX/EDX");
        }
        *index_out = operand.reg.index;
        return true;
    };

    bool emitted_return = false;
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const DecodedInsn& insn = insns[i].insn;
        const InsnFacts& insn_facts = insns[i].facts;
        const FlagsMask needed = live_after[i] & kFlagMask;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_flag_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    const std::optional<std::string>& eax_value =
                        regs[static_cast<u8>(Gpr32::Eax)];
                    if (!eax_value.has_value()) {
                        return fail_insn(insn, kDiagCodeUndefValueUse,
                                         "ret_return_value",
                                         "ret reached without a defined EAX SSA "
                                         "value");
                    }
                    body_lines.push_back("    return " + eax_value.value() +
                                         ";");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_flag_structure",
                                     "structural form is outside the V2 flag "
                                     "table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported, "v2_flag_role",
                             "instruction role is outside the V2 flag table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst_index = 0;
            if (!require_writable_dst(insn, dst, &dst_index)) {
                return false;
            }
            std::string value_name;
            if (src.kind == OperandKind::Reg) {
                std::string source_value;
                if (!read_gpr_value(insn, src.reg.index, &source_value)) {
                    return false;
                }
                value_name = emit_value(std::move(source_value));
            } else if (src.kind == OperandKind::Imm) {
                value_name =
                    emit_value(format_u32_literal(static_cast<u32>(src.imm)));
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    const std::optional<std::size_t> index =
                        param_for_disp(disp);
                    if (!index.has_value()) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_flag_stack_arg",
                                         "stack-argument read [ebp+" +
                                             std::to_string(disp) +
                                             "] does not map to a declared V2 "
                                             "flag ABI stack parameter");
                    }
                    value_name = emit_value(param_expr(*index));
                } else if (v2_memory_read_operand(src, &disp)) {
                    std::string base_value;
                    if (!read_gpr_value(insn, src.mem.base.index,
                                        &base_value)) {
                        return false;
                    }
                    std::string ea_value = base_value;
                    if (disp != 0u) {
                        ea_value = emit_value("(" + base_value + " + " +
                                              format_u32_literal(disp) + ")");
                    }
                    value_name = emit_value(
                        "age::engine::mem::rd32(base, " + ea_value + ")");
                } else {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_flag_mov",
                                     "mov source is outside the V2 flag "
                                     "read-only memory table");
                }
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_flag_mov",
                                 "mov source is outside the V2 flag table");
            }
            regs[dst_index] = std::move(value_name);
            continue;
        }
        if (insn.op == Op::Cmp || insn.op == Op::Test) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            std::string lhs;
            std::string rhs;
            if (!read_operand_expr(insn, dst, &lhs) ||
                !read_operand_expr(insn, src, &rhs)) {
                return false;
            }
            if ((needed & kFlagCf) != 0 && cf_used) {
                if (insn.op == Op::Cmp) {
                    body_lines.push_back("    f_cf = (" + lhs + " < " + rhs +
                                         ");");
                } else {
                    body_lines.push_back("    f_cf = false;");
                }
            }
            if ((needed & kFlagZf) != 0 && zf_used) {
                if (insn.op == Op::Cmp) {
                    body_lines.push_back("    f_zf = (" + lhs + " == " + rhs +
                                         ");");
                } else {
                    body_lines.push_back("    f_zf = ((" + lhs + " & " + rhs +
                                         ") == 0u);");
                }
            }
            continue;
        }
        if (insn.op == Op::Sbb) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst_index = 0;
            if (!require_writable_dst(insn, dst, &dst_index)) {
                return false;
            }
            std::string lhs;
            if (!read_gpr_value(insn, dst.reg.index, &lhs)) {
                return false;
            }
            std::string rhs;
            if (src.kind == OperandKind::Reg) {
                if (!read_gpr_value(insn, src.reg.index, &rhs)) {
                    return false;
                }
            } else if (src.kind == OperandKind::Imm) {
                rhs = format_u32_literal(static_cast<u32>(src.imm));
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_flag_sbb",
                                 "sbb source is outside the V2 flag table");
            }
            if (!cf_used) {
                return fail_insn(insn, kDiagCodeUndefValueUse,
                                 "v2_flag_undef_flag",
                                 "V2 flag sbb consumes CF but CF is not live");
            }
            const std::string result = emit_value(
                "(" + lhs + " - " + rhs + " - static_cast<u32>(f_cf))");
            if ((needed & kFlagCf) != 0 && cf_used) {
                body_lines.push_back("    f_cf = ((" + lhs + " < " + rhs +
                                     ") || (f_cf && (" + lhs + " == " + rhs +
                                     ")));");
            }
            if ((needed & kFlagZf) != 0 && zf_used) {
                body_lines.push_back("    f_zf = (" + result + " == 0u);");
            }
            regs[dst_index] = result;
            continue;
        }
        if (insn.op == Op::Neg) {
            const Operand& dst = insn.operands[0];
            u8 dst_index = 0;
            if (!require_writable_dst(insn, dst, &dst_index)) {
                return false;
            }
            std::string lhs;
            if (!read_gpr_value(insn, dst.reg.index, &lhs)) {
                return false;
            }
            const std::string result = emit_value("(0u - " + lhs + ")");
            if ((needed & kFlagCf) != 0 && cf_used) {
                body_lines.push_back("    f_cf = (" + lhs + " != 0u);");
            }
            if ((needed & kFlagZf) != 0 && zf_used) {
                body_lines.push_back("    f_zf = (" + result + " == 0u);");
            }
            regs[dst_index] = result;
            continue;
        }
        if (insn.op == Op::Lea) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            u8 dst_index = 0;
            if (!require_writable_dst(insn, dst, &dst_index)) {
                return false;
            }
            if (src.kind != OperandKind::Mem) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_flag_lea",
                                 "lea source is not a V2 flag arithmetic "
                                 "operand");
            }
            std::vector<std::string> terms;
            if (src.mem.has_base) {
                std::string base_value;
                if (!read_gpr_value(insn, src.mem.base.index, &base_value)) {
                    return false;
                }
                terms.push_back(std::move(base_value));
            }
            if (src.mem.has_index) {
                std::string index_value;
                if (!read_gpr_value(insn, src.mem.index.index, &index_value)) {
                    return false;
                }
                if (src.mem.scale == 1) {
                    terms.push_back(std::move(index_value));
                } else {
                    terms.push_back("(" + index_value + " * " +
                                    std::to_string(src.mem.scale) + ")");
                }
            }
            if (src.mem.has_disp) {
                const u32 disp = static_cast<u32>(
                    static_cast<std::int32_t>(src.mem.disp));
                if (disp != 0u) {
                    terms.push_back(format_u32_literal(disp));
                }
            }
            std::string expression;
            if (terms.empty()) {
                expression = "0u";
            } else {
                expression = terms[0];
                for (std::size_t t = 1; t < terms.size(); ++t) {
                    expression += " + " + terms[t];
                }
                expression = "(" + expression + ")";
            }
            regs[dst_index] = emit_value(std::move(expression));
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_flag_emit",
                         "instruction form is outside the V2 flag emission "
                         "table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_flag_epilogue",
                                    "V2 flag function has no return within its "
                                    "code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V2 flag straight-line leaf; two stack args; "
                  "host params from stack args; CF materialized only for sbb; "
                  "guest memory reads via age::engine::mem::rd32; lea is "
                  "arithmetic; no guest stack/branches/CFG)\n";
    definition += signature + " {\n";
    if (cf_used) {
        definition += "    bool f_cf = false;\n";
    }
    if (zf_used) {
        definition += "    bool f_zf = false;\n";
    }
    for (const std::string& line : body_lines) {
        definition += line;
        definition += "\n";
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}


namespace {

// Compatibility wrapper for the old V3 diagnostic contract: the structural
// ABI checks live in validate_abi_shape; this function only supplies the
// expected shape data and maps violations to the legacy V3 messages.
bool validate_v3_abi(const FunctionEntry& entry, Diagnostic* diagnostic) {
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v3_abi";

    AbiShapeConstraints constraints;
    constraints.this_unused = true;
    constraints.allow_this_loc_none = true;
    constraints.params_count = 3;
    constraints.params.resize(3);
    for (std::size_t i = 0; i < constraints.params.size(); ++i) {
        GuestParamShape& p = constraints.params[i];
        p.cls = AbiClass::I32;
        p.size = 4;
        p.is_this = false;
        p.loc.kind = Location::Kind::Stack;
        p.loc.reg = Reg::NONE;
        p.loc.reg_hi = Reg::NONE;
        p.loc.reg_width = 32;
        p.loc.stack_off = static_cast<u16>(i * 4);
        p.loc.size = 4;
    }
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 2;
    constraints.combined_cleanup_check = true;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject("V3 CFG requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject("V3 CFG requires entry.abi.id == entry.abi_id; got "
                          "abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject("V3 CFG requires ArgAreaMode::Direct");
        case AbiShapeViolationKind::kThis:
            return reject(
                "V3 CFG requires this_unused and no this location");
        case AbiShapeViolationKind::kParamCount:
            return reject(
                "V3 CFG requires exactly three I32 stack parameters; got "
                "params_count=" +
                std::to_string(abi.params_count) + " with " +
                std::to_string(abi.params.size()) +
                " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(
                "V3 CFG parameter " +
                std::to_string(violation.param_index) +
                " must be I32 size 4 at Stack(stack_off " +
                std::to_string(violation.param_index * 4) +
                ", size 4), is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject("V3 CFG requires RetKind::I32");
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                "V3 CFG requires ReturnDesc.value_cls == AbiClass::I32");
        case AbiShapeViolationKind::kRetRegs:
            return reject("V3 CFG requires ReturnDesc.regs == {EAX}");
        case AbiShapeViolationKind::kRetWidth:
            return reject("V3 CFG requires a 32-bit I32 return");
        case AbiShapeViolationKind::kCleanupCombined:
            return reject("V3 CFG requires Caller cleanup with ret_imm_bytes "
                          "0, unique_ret, and normal_ret_count 2");
        default:
            return true;
    }
}

bool generate_v3_impl(const FunctionEntry& entry, std::span<const u8> code,
                      guest_ea code_base, LeafCodegenResult* out,
                      Diagnostic* diagnostic) {
    const char* scope_name = "V3 CFG";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "v3_leaf_result",
                                    "V3 CFG codegen requires a non-null output "
                                    "pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v3_abi(entry, diagnostic)) {
        return false;
    }

    AbiFacts facts;
    if (!analyze_v3_cfg_facts(code, entry.ea, entry.ea, &facts,
                              diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet{};
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_stack_arg_reads_map_to_abi_params = true;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        if (whole_violation.kind ==
            WholeFunctionViolationKind::kEntryLiveIn) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeUndefValueUse,
                                        "v3_entry_live_in",
                                        "V3 CFG has a GPR read before write; "
                                        "the three-parameter stack ABI has no "
                                        "register parameters",
                                        entry.ea, std::nullopt, std::nullopt));
        }
        if (whole_violation.kind ==
            WholeFunctionViolationKind::kStackArgUnmapped) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeLayoutMismatch,
                                        "v3_stack_arg",
                                        "V3 stack-argument read [ebp+" +
                                            std::to_string(
                                                whole_violation
                                                    .stack_arg_disp) +
                                            "] does not map to a declared V3 "
                                            "ABI stack parameter",
                                        entry.ea, std::nullopt, std::nullopt));
        }
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, "v3_abi_writes",
                                    "V3 CFG requires GuestAbi.writes to equal "
                                    "the analyzed exit_writes (saved/restored "
                                    "callee-saved registers are not listed as "
                                    "clobbers); abi.writes mask=" +
                                        format_u32_literal(
                                            whole_violation.expected.mask()) +
                                        " facts.exit_writes mask=" +
                                        format_u32_literal(
                                            whole_violation.actual.mask()),
                                    entry.ea, std::nullopt, std::nullopt));
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints return_constraints;
    return_constraints.normal_return_count = 2;
    WholeFunctionViolation return_violation;
    if (!validate_whole_function(facts, nullptr, return_constraints,
                                 &return_violation)) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeLayoutMismatch, "v3_returns",
                                    "V3 codegen requires two normal returns",
                                    entry.ea, std::nullopt, std::nullopt));
    }

    V3Cfg cfg;
    if (!build_v3_cfg(code, entry.ea, &cfg, diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    const FlagsMask kConditionFlags = kFlagCf | kFlagZf;

    // Flags liveness over the CFG (CF/ZF only). live_after[i] is the set the
    // next instructions consume before redefining, so only those bits are
    // materialized at instruction i.
    std::vector<FlagsMask> live_after(cfg.insns.size(), 0);
    std::vector<FlagsMask> block_live_in(cfg.blocks.size(), 0);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
            FlagsMask live_out = 0;
            for (std::size_t successor : cfg.blocks[bi].successors) {
                live_out |= block_live_in[successor];
            }
            FlagsMask live = live_out & kConditionFlags;
            for (auto it = cfg.blocks[bi].insn_indices.rbegin();
                 it != cfg.blocks[bi].insn_indices.rend(); ++it) {
                const std::size_t index = *it;
                live_after[index] = live;
                const FlagsFacts& flags = cfg.insns[index].facts.flags;
                const FlagsMask written = flags.written & kConditionFlags;
                const FlagsMask read = flags.read & kConditionFlags;
                live = (read | (live & ~written)) & kConditionFlags;
            }
            if (live != block_live_in[bi]) {
                block_live_in[bi] = live;
                changed = true;
            }
        }
    }
    if ((block_live_in[cfg.entry_block] & kConditionFlags) != 0) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeUndefValueUse, "v3_entry_flags",
                                    "V3 CFG consumes CF/ZF before any definition "
                                    "on entry",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    bool cf_used = false;
    bool zf_used = false;
    for (FlagsMask live : live_after) {
        cf_used = cf_used || ((live & kFlagCf) != 0);
        zf_used = zf_used || ((live & kFlagZf) != 0);
    }
    cf_used = cf_used || ((block_live_in[cfg.entry_block] & kFlagCf) != 0);
    zf_used = zf_used || ((block_live_in[cfg.entry_block] & kFlagZf) != 0);

    bool saved_esi = false;
    bool saved_edi = false;
    for (const SavedRestored& saved : facts.saved_restored) {
        if (saved.reg == Reg::ESI) {
            saved_esi = true;
        } else if (saved.reg == Reg::EDI) {
            saved_edi = true;
        } else {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v3_saved_restored",
                                        "V3 codegen only supports saved/restored "
                                        "ESI/EDI (a closed V3 callee-saved set)",
                                        entry.ea, std::nullopt, std::nullopt));
        }
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    // Base-first host ABI: base is a host pointer argument, not a guest
    // parameter; the guest parameters follow from the shared lowering.
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v3_abi", &host_signature, diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V3 CFG leaf; host params from stack args; "
                  "guest memory reads via age::engine::mem::rd32/rd8; no guest "
                  "stack)\n";
    definition += "// Guest callee-saved ESI/EDI have no host register state: "
                  "they are function-local u32s initialized to 0; push saves "
                  "and pop restores the local, preserving the guest save/"
                  "restore without a guest stack. Both ret sites return r_eax.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = 0u;\n";
    definition += "    u32 r_edx = 0u;\n";
    definition += "    u32 r_ebx = 0u;\n";
    definition += "    u32 r_esi = 0u;\n";
    definition += "    u32 r_edi = 0u;\n";
    if (saved_esi) {
        definition += "    u32 saved_esi = 0u;\n";
    }
    if (saved_edi) {
        definition += "    u32 saved_edi = 0u;\n";
    }
    if (cf_used) {
        definition += "    bool f_cf = false;\n";
    }
    if (zf_used) {
        definition += "    bool f_zf = false;\n";
    }

    u32 next_temp = 0;
    auto append_line = [&](std::string line) {
        definition += "        ";
        definition += line;
        definition += "\n";
    };
    auto new_temp = [&](std::string expression) -> std::string {
        const std::string name = "t" + std::to_string(next_temp++);
        append_line("const u32 " + name + " = " + expression + ";");
        return name;
    };
    auto label_for_ea = [](guest_ea ea) {
        return "L_" + format_ea(ea).substr(2);
    };
    auto ea_expression = [&](const Operand& mem) -> std::string {
        // The classifier already validated the [base+disp] shape and its
        // signed 32-bit displacement. Read it directly here so both the
        // 32-bit rd32 and the 8-bit rd8 source forms keep their displacement.
        u32 disp = 0;
        if (mem.mem.has_disp) {
            disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
        }
        const std::string base_reg = reg_name(mem.mem.base.index);
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + format_u32_literal(disp) + ")";
    };

    bool saw_error = false;
    Diagnostic error;
    auto fail_insn = [&](const V3CfgInsn& insn_entry, const char* code_name,
                         const char* form, std::string reason) {
        error = make_diagnostic(
            code_name, form, std::move(reason), entry.ea,
            insn_entry.insn.ea,
            insn_entry.insn.mnemonic.empty()
                ? std::nullopt
                : std::optional<std::string>(insn_entry.insn.mnemonic));
        saw_error = true;
    };

    auto source_expression = [&](const V3CfgInsn& insn_entry,
                                 const Operand& src,
                                 std::string* value_out) -> bool {
        if (src.kind == OperandKind::Reg) {
            *value_out = reg_name(src.reg.index);
            return true;
        }
        if (src.kind == OperandKind::Imm) {
            *value_out = format_u32_literal(static_cast<u32>(src.imm));
            return true;
        }
        if (src.kind == OperandKind::Mem &&
            v2_memory_read_operand(src, nullptr)) {
            *value_out = new_temp(
                "age::engine::mem::rd32(base, " + ea_expression(src) + ")");
            return true;
        }
        fail_insn(insn_entry, kDiagCodeFormUnsupported, "v3_source",
                  "source operand is not a V3 value source");
        return false;
    };

    for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
        const V3CfgBlock& block = cfg.blocks[bi];
        definition += label_for_ea(block.begin) + ":\n{\n";
        for (std::size_t index : block.insn_indices) {
            if (saw_error) {
                return fail(diagnostic, std::move(error));
            }
            const V3CfgInsn& insn_entry = cfg.insns[index];
            const DecodedInsn& insn = insn_entry.insn;
            const InsnFacts& insn_facts = insn_entry.facts;
            const FlagsMask needed = live_after[index] & kConditionFlags;

            if (insn_facts.role == InsnRole::Structural) {
                switch (insn_facts.structure) {
                    case StructuralKind::PushEbp:
                    case StructuralKind::SetFrameBase:
                    case StructuralKind::PopEbp:
                        break;
                    case StructuralKind::PushCalleeSaved: {
                        const u8 reg = insn.operands[0].reg.index;
                        if (reg == static_cast<u8>(Gpr32::Esi) && saved_esi) {
                            append_line("saved_esi = r_esi;");
                        } else if (reg == static_cast<u8>(Gpr32::Edi) &&
                                   saved_edi) {
                            append_line("saved_edi = r_edi;");
                        } else {
                            fail_insn(insn_entry, kDiagCodeFormUnsupported,
                                      "v3_save",
                                      "V3 push of callee-saved register has no "
                                      "save slot");
                            return fail(diagnostic, std::move(error));
                        }
                        break;
                    }
                    case StructuralKind::PopCalleeSaved: {
                        const u8 reg = insn.operands[0].reg.index;
                        if (reg == static_cast<u8>(Gpr32::Esi) && saved_esi) {
                            append_line("r_esi = saved_esi;");
                        } else if (reg == static_cast<u8>(Gpr32::Edi) &&
                                   saved_edi) {
                            append_line("r_edi = saved_edi;");
                        } else {
                            fail_insn(insn_entry, kDiagCodeFormUnsupported,
                                      "v3_restore",
                                      "V3 pop of callee-saved register has no "
                                      "save slot");
                            return fail(diagnostic, std::move(error));
                        }
                        break;
                    }
                    case StructuralKind::Ret:
                    case StructuralKind::RetImm: {
                        const u32 ret_imm =
                            insn_facts.structure == StructuralKind::RetImm
                                ? static_cast<u32>(insn.operands[0].imm &
                                                   0xFFFFu)
                                : 0u;
                        if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                            fail_insn(insn_entry, kDiagCodeLayoutMismatch,
                                      "v3_ret_imm",
                                      "ret immediate does not match ABI "
                                      "cleanup.ret_imm_bytes");
                            return fail(diagnostic, std::move(error));
                        }
                        append_line("return r_eax;");
                        break;
                    }
                    case StructuralKind::SubEspImm:
                    case StructuralKind::RestoreStack:
                    case StructuralKind::Leave:
                    case StructuralKind::None:
                    default:
                        fail_insn(insn_entry, kDiagCodeFormUnsupported,
                                  "v3_structure",
                                  "structural form is outside the V3 table");
                        return fail(diagnostic, std::move(error));
                }
                continue;
            }

            if (insn_facts.role != InsnRole::Direct) {
                fail_insn(insn_entry, kDiagCodeFormUnsupported, "v3_role",
                          "instruction role is outside the V3 table");
                return fail(diagnostic, std::move(error));
            }

            if (insn.op == Op::Nop) {
                continue;
            }

            if (insn.op == Op::Mov) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                if (src.kind == OperandKind::Mem &&
                    v2_simple_frame_arg_slot(src, nullptr)) {
                    u32 disp = 0;
                    v2_simple_frame_arg_slot(src, &disp);
                    const std::optional<std::size_t> param =
                        param_for_disp(disp);
                    if (!param.has_value()) {
                        fail_insn(insn_entry, kDiagCodeLayoutMismatch,
                                  "v3_stack_arg",
                                  "stack-argument read does not map to a "
                                  "declared V3 ABI parameter");
                        return fail(diagnostic, std::move(error));
                    }
                    append_line(reg_name(dst.reg.index) + " = " +
                                host_signature.params[1 + *param].name + ";");
                } else if (src.kind == OperandKind::Mem &&
                           v2_memory_read_operand(src, nullptr)) {
                    append_line(reg_name(dst.reg.index) +
                                " = age::engine::mem::rd32(base, " +
                                ea_expression(src) + ");");
                } else if (src.kind == OperandKind::Reg) {
                    append_line(reg_name(dst.reg.index) + " = " +
                                reg_name(src.reg.index) + ";");
                } else if (src.kind == OperandKind::Imm) {
                    append_line(reg_name(dst.reg.index) + " = " +
                                format_u32_literal(static_cast<u32>(src.imm)) +
                                ";");
                } else {
                    fail_insn(insn_entry, kDiagCodeFormUnsupported, "v3_mov",
                              "mov source is outside the V3 table");
                    return fail(diagnostic, std::move(error));
                }
                continue;
            }

            if (insn.op == Op::Movzx) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                append_line(reg_name(dst.reg.index) +
                            " = static_cast<u32>(age::engine::mem::rd8(base, " +
                            ea_expression(src) + "));");
                continue;
            }

            if (insn.op == Op::Sar) {
                const u8 dst_index = insn.operands[0].reg.index;
                const std::string dst = reg_name(dst_index);
                const u32 count =
                    static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
                if (count == 0u) {
                    continue;
                }
                const std::string count_text = std::to_string(count);
                const std::string shift_text =
                    std::to_string(32u - count);
                const std::string sar_expression =
                    "((" + dst + " >> 31) != 0u ? ((" + dst + " >> " +
                    count_text + ") | (0xffffffffu << " + shift_text +
                    ")) : (" + dst + " >> " + count_text + "))";
                if (needed == 0u) {
                    // Preserve the original dead-flags emission (no extra
                    // temporary) when no CF/ZF consumer exists.
                    append_line(dst + " = " + sar_expression + ";");
                    continue;
                }
                const std::string result = new_temp(sar_expression);
                if ((needed & kFlagCf) != 0 && cf_used) {
                    append_line("f_cf = (((" + dst + " >> " +
                                std::to_string(count - 1) +
                                ") & 1u) != 0u);");
                }
                if ((needed & kFlagZf) != 0 && zf_used) {
                    append_line("f_zf = (" + result + " == 0u);");
                }
                append_line(dst + " = " + result + ";");
                continue;
            }

            if (insn.op == Op::Add || insn.op == Op::Sub ||
                insn.op == Op::And || insn.op == Op::Or ||
                insn.op == Op::Xor || insn.op == Op::Cmp ||
                insn.op == Op::Test) {
                const Operand& dst_op = insn.operands[0];
                const Operand& src_op = insn.operands[1];
                const bool compare_only =
                    insn.op == Op::Cmp || insn.op == Op::Test;
                const bool zeroing = !compare_only &&
                                     is_zeroing_idiom(insn, dst_op, src_op);
                const std::string dst = reg_name(dst_op.reg.index);

                if (compare_only) {
                    std::string rhs;
                    if (!source_expression(insn_entry, src_op, &rhs)) {
                        return fail(diagnostic, std::move(error));
                    }
                    if (insn.op == Op::Cmp) {
                        if ((needed & kFlagCf) != 0 && cf_used) {
                            append_line("f_cf = (" + dst + " < " + rhs +
                                        ");");
                        }
                        if ((needed & kFlagZf) != 0 && zf_used) {
                            append_line("f_zf = (" + dst + " == " + rhs +
                                        ");");
                        }
                    } else {
                        if ((needed & kFlagCf) != 0 && cf_used) {
                            append_line("f_cf = false;");
                        }
                        if ((needed & kFlagZf) != 0 && zf_used) {
                            append_line("f_zf = ((" + dst + " & " + rhs +
                                        ") == 0u);");
                        }
                    }
                    continue;
                }

                if (zeroing) {
                    append_line(dst + " = 0u;");
                    if ((needed & kFlagCf) != 0 && cf_used) {
                        append_line("f_cf = false;");
                    }
                    if ((needed & kFlagZf) != 0 && zf_used) {
                        append_line("f_zf = true;");
                    }
                    continue;
                }

                std::string rhs;
                if (!source_expression(insn_entry, src_op, &rhs)) {
                    return fail(diagnostic, std::move(error));
                }
                const char* op_text = "+";
                switch (insn.op) {
                    case Op::Add: op_text = "+"; break;
                    case Op::Sub: op_text = "-"; break;
                    case Op::And: op_text = "&"; break;
                    case Op::Or: op_text = "|"; break;
                    case Op::Xor: op_text = "^"; break;
                    default: break;
                }
                if (needed == 0u) {
                    append_line(dst + " = (" + dst + " " + op_text + " " +
                                rhs + ");");
                } else {
                    const std::string result = new_temp(
                        "(" + dst + " " + op_text + " " + rhs + ")");
                    if ((needed & kFlagCf) != 0 && cf_used) {
                        if (insn.op == Op::Add) {
                            append_line("f_cf = (" + result + " < " + dst +
                                        ");");
                        } else if (insn.op == Op::Sub) {
                            append_line("f_cf = (" + dst + " < " + rhs +
                                        ");");
                        } else {
                            append_line("f_cf = false;");
                        }
                    }
                    if ((needed & kFlagZf) != 0 && zf_used) {
                        append_line("f_zf = (" + result + " == 0u);");
                    }
                    append_line(dst + " = " + result + ";");
                }
                continue;
            }

            if (insn.op == Op::Jmp) {
                append_line("goto " +
                            label_for_ea(insn.branch_target.value_or(0)) + ";");
                continue;
            }
            if (insn.op == Op::Jcc) {
                std::string condition;
                switch (insn.cond) {
                    case Cond::B: condition = "f_cf"; break;
                    case Cond::Ae: condition = "!f_cf"; break;
                    case Cond::E: condition = "f_zf"; break;
                    case Cond::Ne: condition = "!f_zf"; break;
                    case Cond::Be: condition = "(f_cf || f_zf)"; break;
                    case Cond::A: condition = "(!f_cf && !f_zf)"; break;
                    default:
                        fail_insn(insn_entry, kDiagCodeFormUnsupported,
                                  "v3_jcc",
                                  "jcc condition is outside the V3 table");
                        return fail(diagnostic, std::move(error));
                }
                append_line("if (" + condition + ") goto " +
                            label_for_ea(insn.branch_target.value_or(0)) + ";");
                continue;
            }

            fail_insn(insn_entry, kDiagCodeFormUnsupported, "v3_emit",
                      "instruction form is outside the V3 emission table");
            return fail(diagnostic, std::move(error));
        }
        definition += "}\n";
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

}  // namespace

bool generate_v3_cfg_function(const FunctionEntry& entry,
                              std::span<const u8> code, guest_ea code_base,
                              LeafCodegenResult* out, Diagnostic* diagnostic) {
    return generate_v3_impl(entry, code, code_base, out, diagnostic);
}

bool generate_v2_i64_function(const FunctionEntry& entry,
                              std::span<const u8> code, guest_ea code_base,
                              LeafCodegenResult* out,
                              Diagnostic* diagnostic) {
    const char* scope_name = "V2 I64";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "v2_i64_result",
                                    "V2 I64 codegen requires a non-null output "
                                    "pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_i64_abi(entry, diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_i64_facts(code, entry.ea, entry.ea, &facts,
                              diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet{};
    whole_constraints.require_no_flags_read = true;
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_stack_arg_reads_map_to_abi_params = true;
    whole_constraints.normal_return_count = 1;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_i64_entry_live_in",
                                "V2 I64 has a GPR read before write; the "
                                "one-parameter stack ABI has no register "
                                "parameters",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kFlagsRead:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeFormUnsupported, "v2_i64_flags",
                                "V2 I64 consumes flags; this straight-line "
                                "scope has no flag consumer",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_i64_abi_writes",
                                "V2 I64 requires GuestAbi.writes to equal the "
                                "analyzed exit_writes; abi.writes mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_i64_stack_arg",
                                "V2 I64 stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 I64 ABI "
                                    "stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_i64_returns",
                                "V2 I64 codegen requires one normal return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_i64_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct I64Insn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<I64Insn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v2_i64_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }
        ClassifyResult classified = classify_v2_i64(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        I64Insn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    bool saved_esi = false;
    bool saved_edi = false;
    for (const SavedRestored& saved : facts.saved_restored) {
        if (saved.reg == age::engine::abi::Reg::ESI) {
            saved_esi = true;
        } else if (saved.reg == age::engine::abi::Reg::EDI) {
            saved_edi = true;
        } else {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v2_i64_saved_restored",
                                        "V2 I64 codegen only supports "
                                        "saved/restored ESI/EDI",
                                        entry.ea, std::nullopt,
                                        std::nullopt));
        }
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_i64_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V2 I64 straight-line leaf; one stack arg; "
                  "base-first host ABI; guest EDX:EAX returned as host u64; "
                  "cdq/shl/shld/or; ESI/EDI save/restore; guest memory reads "
                  "via age::engine::mem::rd32/rd8; no guest stack; no "
                  "branches/CFG)\n";
    definition += "// Guest ESI/EDI have no host register state: they are "
                  "function-local u32s; push saves and pop restores the local, "
                  "preserving the guest save/restore without a guest stack. "
                  "Both halves of EDX:EAX are combined into the u64 return.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = 0u;\n";
    definition += "    u32 r_edx = 0u;\n";
    definition += "    u32 r_esi = 0u;\n";
    definition += "    u32 r_edi = 0u;\n";
    if (saved_esi) {
        definition += "    u32 saved_esi = 0u;\n";
    }
    if (saved_edi) {
        definition += "    u32 saved_edi = 0u;\n";
    }

    std::array<bool, kGprCount> defined{};
    std::array<bool, kGprCount> restored_frozen{};

    auto append_line = [&](const std::string& line) {
        definition += "    ";
        definition += line;
        definition += "\n";
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_reg = [&](const DecodedInsn& insn, u8 index, const char* form) {
        if (index >= kGprCount || is_frame_gpr(index) ||
            restored_frozen[index]) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 I64 register read is not a live non-frame "
                             "GPR");
        }
        if (!defined[index]) {
            return fail_insn(insn, kDiagCodeUndefValueUse, form,
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        return true;
    };
    auto write_reg = [&](const DecodedInsn& insn, u8 index,
                         const char* form) {
        if (index >= kGprCount || is_frame_gpr(index) ||
            restored_frozen[index]) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 I64 register write is not a live non-frame "
                             "GPR");
        }
        defined[index] = true;
        return true;
    };
    auto ea_expression = [&](const Operand& mem) -> std::string {
        u32 disp = 0;
        if (mem.mem.has_disp) {
            disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
        }
        const std::string base_reg = reg_name(mem.mem.base.index);
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + format_u32_literal(disp) + ")";
    };

    bool emitted_return = false;
    for (const I64Insn& insn_entry : insns) {
        const DecodedInsn& insn = insn_entry.insn;
        const InsnFacts& insn_facts = insn_entry.facts;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::PushCalleeSaved: {
                    const u8 reg = insn.operands[0].reg.index;
                    if (reg == static_cast<u8>(Gpr32::Esi) && saved_esi) {
                        append_line("saved_esi = r_esi;");
                    } else if (reg == static_cast<u8>(Gpr32::Edi) &&
                               saved_edi) {
                        append_line("saved_edi = r_edi;");
                    } else {
                        return fail_insn(insn, kDiagCodeFormUnsupported,
                                         "v2_i64_save",
                                         "V2 I64 push of callee-saved register "
                                         "has no save slot");
                    }
                    break;
                }
                case StructuralKind::PopCalleeSaved: {
                    const u8 reg = insn.operands[0].reg.index;
                    if (reg == static_cast<u8>(Gpr32::Esi) && saved_esi) {
                        append_line("r_esi = saved_esi;");
                    } else if (reg == static_cast<u8>(Gpr32::Edi) &&
                               saved_edi) {
                        append_line("r_edi = saved_edi;");
                    } else {
                        return fail_insn(insn, kDiagCodeFormUnsupported,
                                         "v2_i64_restore",
                                         "V2 I64 pop of callee-saved register "
                                         "has no save slot");
                    }
                    defined[reg] = true;
                    restored_frozen[reg] = true;
                    break;
                }
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_i64_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    if (!read_reg(insn, static_cast<u8>(Gpr32::Eax),
                                  "v2_i64_return") ||
                        !read_reg(insn, static_cast<u8>(Gpr32::Edx),
                                  "v2_i64_return")) {
                        return false;
                    }
                    append_line(
                        "return (static_cast<u64>(r_edx) << 32) | "
                        "static_cast<u64>(r_eax);");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_i64_structure",
                                     "structural form is outside the V2 I64 "
                                     "table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_role",
                             "instruction role is outside the V2 I64 table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_mov",
                                 "mov destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_i64_mov")) {
                    return false;
                }
                if (!write_reg(insn, dst_index, "v2_i64_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            reg_name(src.reg.index) + ";");
            } else if (src.kind == OperandKind::Imm) {
                if (!write_reg(insn, dst_index, "v2_i64_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            format_u32_literal(static_cast<u32>(src.imm)) +
                            ";");
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    const std::optional<std::size_t> param =
                        param_for_disp(disp);
                    if (!param.has_value()) {
                        return fail_insn(
                            insn, kDiagCodeLayoutMismatch, "v2_i64_stack_arg",
                            "stack-argument read does not map to a declared V2 "
                            "I64 ABI parameter");
                    }
                    if (!write_reg(insn, dst_index, "v2_i64_mov")) {
                        return false;
                    }
                    append_line(reg_name(dst_index) + " = " +
                                host_signature.params[1 + *param].name + ";");
                } else if (v2_memory_read_operand(src, nullptr)) {
                    if (!read_reg(insn, src.mem.base.index, "v2_i64_mov")) {
                        return false;
                    }
                    if (!write_reg(insn, dst_index, "v2_i64_mov")) {
                        return false;
                    }
                    append_line(reg_name(dst_index) +
                                " = age::engine::mem::rd32(base, " +
                                ea_expression(src) + ");");
                } else {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_i64_mov",
                                     "mov source is outside the V2 I64 "
                                     "read-only memory table");
                }
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_mov",
                                 "mov source is outside the V2 I64 table");
            }
            continue;
        }
        if (insn.op == Op::Movzx) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr) ||
                src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_movzx",
                                 "movzx form is outside the V2 I64 table");
            }
            if (!read_reg(insn, src.mem.base.index, "v2_i64_movzx")) {
                return false;
            }
            if (!write_reg(insn, dst.reg.index, "v2_i64_movzx")) {
                return false;
            }
            append_line(reg_name(dst.reg.index) +
                        " = static_cast<u32>(age::engine::mem::rd8(base, " +
                        ea_expression(src) + "));");
            continue;
        }
        if (insn.op == Op::Cdq) {
            if (!read_reg(insn, static_cast<u8>(Gpr32::Eax),
                          "v2_i64_cdq") ||
                !write_reg(insn, static_cast<u8>(Gpr32::Edx),
                           "v2_i64_cdq")) {
                return false;
            }
            append_line(
                "r_edx = ((r_eax & 0x80000000u) != 0u ? 0xffffffffu : 0u);");
            continue;
        }
        if (insn.op == Op::Shl) {
            const u8 dst_index = insn.operands[0].reg.index;
            const u32 count =
                static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
            if (!read_reg(insn, dst_index, "v2_i64_shl") ||
                !write_reg(insn, dst_index, "v2_i64_shl")) {
                return false;
            }
            if (count != 0u) {
                append_line(reg_name(dst_index) + " = (" +
                            reg_name(dst_index) + " << " +
                            std::to_string(count) + ");");
            }
            continue;
        }
        if (insn.op == Op::Shld) {
            const u8 dst_index = insn.operands[0].reg.index;
            const u8 src_index = insn.operands[1].reg.index;
            const u32 count =
                static_cast<u32>(insn.operands[2].imm) & 0x1Fu;
            if (!read_reg(insn, dst_index, "v2_i64_shld") ||
                !read_reg(insn, src_index, "v2_i64_shld") ||
                !write_reg(insn, dst_index, "v2_i64_shld")) {
                return false;
            }
            if (count != 0u) {
                append_line(reg_name(dst_index) + " = ((" +
                            reg_name(dst_index) + " << " +
                            std::to_string(count) + ") | (" +
                            reg_name(src_index) + " >> " +
                            std::to_string(32u - count) + "));");
            }
            continue;
        }
        if (insn.op == Op::Or) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_or",
                                 "or destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (!read_reg(insn, dst_index, "v2_i64_or")) {
                return false;
            }
            std::string rhs;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_i64_or")) {
                    return false;
                }
                rhs = reg_name(src.reg.index);
            } else if (src.kind == OperandKind::Imm) {
                rhs = format_u32_literal(static_cast<u32>(src.imm));
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_or",
                                 "or source is outside the V2 I64 table");
            }
            if (!write_reg(insn, dst_index, "v2_i64_or")) {
                return false;
            }
            append_line(reg_name(dst_index) + " = (" +
                        reg_name(dst_index) + " | " + rhs + ");");
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_i64_emit",
                         "instruction form is outside the V2 I64 emission "
                         "table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_i64_epilogue",
                                    "V2 I64 function has no return within its "
                                    "code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

bool generate_v2_shift_function(const FunctionEntry& entry,
                                std::span<const u8> code, guest_ea code_base,
                                LeafCodegenResult* out,
                                Diagnostic* diagnostic) {
    const char* scope_name = "V2 shift";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_shift_result",
                                    "V2 shift codegen requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_shift_abi(entry, diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_shift_facts(code, entry.ea, entry.ea, &facts,
                                diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet{};
    whole_constraints.require_no_flags_read = true;
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_stack_arg_reads_map_to_abi_params = true;
    whole_constraints.normal_return_count = 1;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_shift_entry_live_in",
                                "V2 shift has a GPR read before write; the "
                                "one-parameter stack ABI has no register "
                                "parameters",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kFlagsRead:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeFormUnsupported, "v2_shift_flags",
                                "V2 shift consumes flags; this straight-line "
                                "scope has no flag consumer",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_shift_abi_writes",
                                "V2 shift requires GuestAbi.writes to equal the "
                                "analyzed exit_writes; abi.writes mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_shift_stack_arg",
                                "V2 shift stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 shift ABI "
                                    "stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_shift_returns",
                                "V2 shift codegen requires one normal return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_shift_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct ShiftInsn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<ShiftInsn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v2_shift_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }
        ClassifyResult classified = classify_v2_shift(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        ShiftInsn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_shift_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V2 memory+shift straight-line leaf; one stack "
                  "arg; base-first host ABI; mov/movzx/shl r32,imm8/or; guest "
                  "memory reads via age::engine::mem::rd32/rd8; no guest stack; "
                  "flags facts only/not materialized; no branches/CFG)\n";
    definition += "// Guest GPRs have no host register state: EAX/ECX/EDX are "
                  "function-local u32s. shl is a 32-bit wrapping shift with the "
                  "imm8 count masked by 0x1F (masked count 0 emits no "
                  "assignment); or is 32-bit wrapping. The return is the EAX "
                  "u32.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = 0u;\n";
    definition += "    u32 r_edx = 0u;\n";

    std::array<bool, kGprCount> defined{};

    auto append_line = [&](const std::string& line) {
        definition += "    ";
        definition += line;
        definition += "\n";
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_reg = [&](const DecodedInsn& insn, u8 index, const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 shift register read is not a live non-frame "
                             "GPR");
        }
        if (!defined[index]) {
            return fail_insn(insn, kDiagCodeUndefValueUse, form,
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        return true;
    };
    auto write_reg = [&](const DecodedInsn& insn, u8 index,
                         const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 shift register write is not a live non-frame "
                             "GPR");
        }
        defined[index] = true;
        return true;
    };
    auto ea_expression = [&](const Operand& mem) -> std::string {
        u32 disp = 0;
        if (mem.mem.has_disp) {
            disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
        }
        const std::string base_reg = reg_name(mem.mem.base.index);
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + format_u32_literal(disp) + ")";
    };

    bool emitted_return = false;
    for (const ShiftInsn& insn_entry : insns) {
        const DecodedInsn& insn = insn_entry.insn;
        const InsnFacts& insn_facts = insn_entry.facts;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_shift_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    if (!read_reg(insn, static_cast<u8>(Gpr32::Eax),
                                  "v2_shift_return")) {
                        return false;
                    }
                    append_line("return r_eax;");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_shift_structure",
                                     "structural form is outside the V2 shift "
                                     "table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported, "v2_shift_role",
                             "instruction role is outside the V2 shift table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_shift_mov",
                                 "mov destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_shift_mov")) {
                    return false;
                }
                if (!write_reg(insn, dst_index, "v2_shift_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            reg_name(src.reg.index) + ";");
            } else if (src.kind == OperandKind::Imm) {
                if (!write_reg(insn, dst_index, "v2_shift_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            format_u32_literal(static_cast<u32>(src.imm)) +
                            ";");
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    const std::optional<std::size_t> param =
                        param_for_disp(disp);
                    if (!param.has_value()) {
                        return fail_insn(
                            insn, kDiagCodeLayoutMismatch,
                            "v2_shift_stack_arg",
                            "stack-argument read does not map to a declared V2 "
                            "shift ABI parameter");
                    }
                    if (!write_reg(insn, dst_index, "v2_shift_mov")) {
                        return false;
                    }
                    append_line(reg_name(dst_index) + " = " +
                                host_signature.params[1 + *param].name + ";");
                } else if (v2_memory_read_operand(src, nullptr)) {
                    if (!read_reg(insn, src.mem.base.index, "v2_shift_mov")) {
                        return false;
                    }
                    if (!write_reg(insn, dst_index, "v2_shift_mov")) {
                        return false;
                    }
                    append_line(reg_name(dst_index) +
                                " = age::engine::mem::rd32(base, " +
                                ea_expression(src) + ");");
                } else {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_shift_mov",
                                     "mov source is outside the V2 shift "
                                     "read-only memory table");
                }
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_shift_mov",
                                 "mov source is outside the V2 shift table");
            }
            continue;
        }
        if (insn.op == Op::Movzx) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr) ||
                src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_shift_movzx",
                                 "movzx form is outside the V2 shift table");
            }
            if (!read_reg(insn, src.mem.base.index, "v2_shift_movzx")) {
                return false;
            }
            if (!write_reg(insn, dst.reg.index, "v2_shift_movzx")) {
                return false;
            }
            append_line(reg_name(dst.reg.index) +
                        " = static_cast<u32>(age::engine::mem::rd8(base, " +
                        ea_expression(src) + "));");
            continue;
        }
        if (insn.op == Op::Shl) {
            const u8 dst_index = insn.operands[0].reg.index;
            const u32 count =
                static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
            if (!read_reg(insn, dst_index, "v2_shift_shl") ||
                !write_reg(insn, dst_index, "v2_shift_shl")) {
                return false;
            }
            if (count != 0u) {
                append_line(reg_name(dst_index) + " = (" +
                            reg_name(dst_index) + " << " +
                            std::to_string(count) + ");");
            }
            continue;
        }
        if (insn.op == Op::Or) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_shift_or",
                                 "or destination is not a 32-bit non-frame GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (!read_reg(insn, dst_index, "v2_shift_or")) {
                return false;
            }
            std::string rhs;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_shift_or")) {
                    return false;
                }
                rhs = reg_name(src.reg.index);
            } else if (src.kind == OperandKind::Imm) {
                rhs = format_u32_literal(static_cast<u32>(src.imm));
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_shift_or",
                                 "or source is outside the V2 shift table");
            }
            if (!write_reg(insn, dst_index, "v2_shift_or")) {
                return false;
            }
            append_line(reg_name(dst_index) + " = (" +
                        reg_name(dst_index) + " | " + rhs + ");");
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_shift_emit",
                         "instruction form is outside the V2 shift emission "
                         "table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_shift_epilogue",
                                    "V2 shift function has no return within its "
                                    "code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}


bool generate_v2_fp_function(const FunctionEntry& entry,
                             std::span<const u8> code, guest_ea code_base,
                             LeafCodegenResult* out, Diagnostic* diagnostic) {
    const char* scope_name = "V2 FP";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported, "v2_fp_result",
                                    "V2 FP codegen requires a non-null output "
                                    "pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_fp_abi(entry, diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_fp_facts(code, entry.ea, entry.ea, &facts, diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet{};
    whole_constraints.require_no_flags_read = true;
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_stack_arg_reads_map_to_abi_params = true;
    whole_constraints.normal_return_count = 1;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_fp_entry_live_in",
                                "V2 FP has a GPR read before write; the "
                                "one-parameter stack ABI has no register "
                                "parameters",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kFlagsRead:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeFormUnsupported, "v2_fp_flags",
                                "V2 FP consumes flags; this straight-line "
                                "scope has no flag consumer",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_fp_abi_writes",
                                "V2 FP requires GuestAbi.writes to equal the "
                                "analyzed exit_writes; abi.writes mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_fp_stack_arg",
                                "V2 FP stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 FP ABI "
                                    "stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_fp_returns",
                                "V2 FP codegen requires one normal return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_fp_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct FpInsn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<FpInsn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeFormUnsupported,
                                        "v2_fp_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        entry.ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }
        ClassifyResult classified = classify_v2_fp(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        FpInsn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_fp_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V2 FP straight-line leaf; one stack arg; "
                  "base-first host ABI; mov/and/or 32-bit; [ebp+8] arg-slot "
                  "write modeled as a local; fld dword -> host double; guest "
                  "ST0 return mapped to host double; no guest stack; no "
                  "fenv/MXCSR/x87 stack; flags facts only/not materialized; "
                  "no branches/CFG)\n";
    definition += "// Guest GPRs have no host register state: EAX/ECX/EDX are "
                  "function-local u32s. The guest [ebp+8] slot is a local u32 "
                  "initialized from a0; mov [ebp+8],r32 updates it (not guest "
                  "memory). fld dword [ebp+8] bit-casts the 32-bit pattern to "
                  "host float and widens it to double (exact for finite/inf/"
                  "zero; NaN payload is host-defined and not claimed); no "
                  "fenv/MXCSR/x87 stack is modeled. The return is the ST0 "
                  "double. The module-12 wrapper supplies <bit> for "
                  "std::bit_cast.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = 0u;\n";
    definition += "    u32 r_edx = 0u;\n";
    for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
        definition += "    u32 arg_slot_" + std::to_string(i) + " = " +
                      host_signature.params[1 + i].name + ";\n";
    }
    definition += "    double st0 = 0.0;\n";

    std::array<bool, kGprCount> defined{};

    auto append_line = [&](const std::string& line) {
        definition += "    ";
        definition += line;
        definition += "\n";
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_reg = [&](const DecodedInsn& insn, u8 index, const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 FP register read is not a live non-frame GPR");
        }
        if (!defined[index]) {
            return fail_insn(insn, kDiagCodeUndefValueUse, form,
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        return true;
    };
    auto write_reg = [&](const DecodedInsn& insn, u8 index,
                         const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 FP register write is not a live non-frame GPR");
        }
        defined[index] = true;
        return true;
    };
    auto arg_slot_for_disp = [&](const DecodedInsn& insn, u32 disp,
                                 const char* form)
        -> std::optional<std::string> {
        const std::optional<std::size_t> param = param_for_disp(disp);
        if (!param.has_value()) {
            fail_insn(insn, kDiagCodeLayoutMismatch, form,
                      "V2 FP stack-argument slot [ebp+" +
                          std::to_string(disp) +
                          "] does not map to a declared ABI parameter");
            return std::nullopt;
        }
        return "arg_slot_" + std::to_string(*param);
    };

    bool emitted_return = false;
    for (const FpInsn& insn_entry : insns) {
        const DecodedInsn& insn = insn_entry.insn;
        const InsnFacts& insn_facts = insn_entry.facts;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_fp_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    append_line("return st0;");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_fp_structure",
                                     "structural form is outside the V2 FP "
                                     "table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported, "v2_fp_role",
                             "instruction role is outside the V2 FP table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_simple_frame_arg_slot(dst, &disp) ||
                    !is_value_gpr32(src, nullptr)) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_fp_mov",
                                     "V2 FP arg-slot write must be "
                                     "mov [ebp+positive],r32");
                }
                if (disp != 8) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_fp_mov",
                                     "V2 FP only models the [ebp+8] arg-slot "
                                     "write as a local");
                }
                if (!read_reg(insn, src.reg.index, "v2_fp_mov")) {
                    return false;
                }
                const std::optional<std::string> slot =
                    arg_slot_for_disp(insn, disp, "v2_fp_mov");
                if (!slot.has_value()) {
                    return false;
                }
                append_line(*slot + " = " + reg_name(src.reg.index) + ";");
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_fp_mov",
                                 "mov destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_fp_mov")) {
                    return false;
                }
                if (!write_reg(insn, dst_index, "v2_fp_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            reg_name(src.reg.index) + ";");
            } else if (src.kind == OperandKind::Imm) {
                if (!write_reg(insn, dst_index, "v2_fp_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            format_u32_literal(static_cast<u32>(src.imm)) +
                            ";");
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_simple_frame_arg_slot(src, &disp)) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_fp_mov",
                                     "mov source memory is not a [ebp+positive] "
                                     "stack-argument slot");
                }
                if (!write_reg(insn, dst_index, "v2_fp_mov")) {
                    return false;
                }
                const std::optional<std::string> slot =
                    arg_slot_for_disp(insn, disp, "v2_fp_mov");
                if (!slot.has_value()) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " + *slot + ";");
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_fp_mov",
                                 "mov source is outside the V2 FP table");
            }
            continue;
        }
        if (insn.op == Op::And || insn.op == Op::Or) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_fp_logic",
                                 "and/or destination is not a 32-bit "
                                 "non-frame GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (!read_reg(insn, dst_index, "v2_fp_logic")) {
                return false;
            }
            std::string rhs;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_fp_logic")) {
                    return false;
                }
                rhs = reg_name(src.reg.index);
            } else if (src.kind == OperandKind::Imm) {
                rhs = format_u32_literal(static_cast<u32>(src.imm));
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_fp_logic",
                                 "and/or source is outside the V2 FP table");
            }
            if (!write_reg(insn, dst_index, "v2_fp_logic")) {
                return false;
            }
            const char* op_text = insn.op == Op::And ? " & " : " | ";
            append_line(reg_name(dst_index) + " = (" +
                        reg_name(dst_index) + op_text + rhs + ");");
            continue;
        }
        if (insn.op == Op::Fld) {
            const Operand& src = insn.operands[0];
            u32 disp = 0;
            if (!v2_simple_frame_arg_slot(src, &disp) ||
                src.width_bits != 32) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_fp_fld",
                                 "V2 FP only accepts fld dword ptr [ebp+arg]");
            }
            const std::optional<std::string> slot =
                arg_slot_for_disp(insn, disp, "v2_fp_fld");
            if (!slot.has_value()) {
                return false;
            }
            append_line("st0 = static_cast<double>(std::bit_cast<float>(" +
                        *slot + "));");
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_fp_emit",
                         "instruction form is outside the V2 FP emission "
                         "table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_fp_epilogue",
                                    "V2 FP function has no return within its "
                                    "code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

bool generate_v2_write_function(const FunctionEntry& entry,
                                std::span<const u8> code, guest_ea code_base,
                                LeafCodegenResult* out,
                                Diagnostic* diagnostic) {
    const char* scope_name = "V2 write";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_write_result",
                                    "V2 write codegen requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_write_abi(entry, diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_write_facts(code, entry.ea, entry.ea, &facts,
                                diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet{};
    whole_constraints.require_no_flags_read = true;
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_stack_arg_reads_map_to_abi_params = true;
    whole_constraints.normal_return_count = 1;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_write_entry_live_in",
                                "V2 write has a GPR read before write; the "
                                "one-parameter stack ABI has no register "
                                "parameters",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kFlagsRead:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeFormUnsupported, "v2_write_flags",
                                "V2 write consumes flags; this straight-line "
                                "scope has no flag consumer",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_write_abi_writes",
                                "V2 write requires GuestAbi.writes to equal "
                                "the analyzed exit_writes; abi.writes mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_write_stack_arg",
                                "V2 write stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 write ABI "
                                    "stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_write_returns",
                                "V2 write codegen requires one normal return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_write_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct WriteInsn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<WriteInsn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "v2_write_instruction",
                    "decoder returned an invalid instruction length", entry.ea,
                    insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        }
        ClassifyResult classified = classify_v2_write(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        WriteInsn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_write_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V2 write/zeroing straight-line leaf; one stack "
                  "arg; base-first host ABI; mov/xor r,r zeroing; guest "
                  "memory stores via age::engine::mem::wr32; no guest stack; "
                  "flags facts only/not materialized; no branches/CFG)\n";
    definition += "// Guest GPRs have no host register state: EAX/ECX/EDX are "
                  "function-local u32s. The zeroing idiom xor r,r emits an "
                  "assignment of 0u (it reads neither operand). Each "
                  "mov [base+disp],r32 becomes an unchecked "
                  "age::engine::mem::wr32(base, ea, value) store with the "
                  "32-bit wrapping EA (base_gpr + disp); no host pointer enters "
                  "the guest value domain. The return is the EAX u32. The "
                  "module-12 wrapper supplies core/mem_helper.h.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = 0u;\n";
    definition += "    u32 r_edx = 0u;\n";

    std::array<bool, kGprCount> defined{};

    auto append_line = [&](const std::string& line) {
        definition += "    ";
        definition += line;
        definition += "\n";
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_reg = [&](const DecodedInsn& insn, u8 index, const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 write register read is not a live non-frame "
                             "GPR");
        }
        if (!defined[index]) {
            return fail_insn(insn, kDiagCodeUndefValueUse, form,
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        return true;
    };
    auto write_reg = [&](const DecodedInsn& insn, u8 index,
                         const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 write register write is not a live non-frame "
                             "GPR");
        }
        defined[index] = true;
        return true;
    };
    auto ea_expression = [&](const Operand& mem) -> std::string {
        u32 disp = 0;
        if (mem.mem.has_disp) {
            disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
        }
        const std::string base_reg = reg_name(mem.mem.base.index);
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + format_u32_literal(disp) + ")";
    };

    bool emitted_return = false;
    for (const WriteInsn& insn_entry : insns) {
        const DecodedInsn& insn = insn_entry.insn;
        const InsnFacts& insn_facts = insn_entry.facts;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_write_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    if (!read_reg(insn, static_cast<u8>(Gpr32::Eax),
                                  "v2_write_return")) {
                        return false;
                    }
                    append_line("return r_eax;");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_write_structure",
                                     "structural form is outside the V2 write "
                                     "table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported, "v2_write_role",
                             "instruction role is outside the V2 write table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Xor) {
            const Operand& dst = insn.operands[0];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_write_xor",
                                 "xor destination is not a 32-bit non-frame "
                                 "GPR");
            }
            if (!write_reg(insn, dst.reg.index, "v2_write_xor")) {
                return false;
            }
            append_line(reg_name(dst.reg.index) + " = 0u;");
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand(dst, &disp) ||
                    !is_value_gpr32(src, nullptr)) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_write_mov",
                                     "guest store must be mov [base+disp],r32 "
                                     "with a non-frame 32-bit base and no "
                                     "index");
                }
                if (!read_reg(insn, dst.mem.base.index, "v2_write_mov")) {
                    return false;
                }
                if (!read_reg(insn, src.reg.index, "v2_write_mov")) {
                    return false;
                }
                append_line("age::engine::mem::wr32(base, " +
                            ea_expression(dst) + ", " +
                            reg_name(src.reg.index) + ");");
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_write_mov",
                                 "mov destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_write_mov")) {
                    return false;
                }
                if (!write_reg(insn, dst_index, "v2_write_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            reg_name(src.reg.index) + ";");
            } else if (src.kind == OperandKind::Imm) {
                if (!write_reg(insn, dst_index, "v2_write_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            format_u32_literal(static_cast<u32>(src.imm)) +
                            ";");
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_simple_frame_arg_slot(src, &disp)) {
                    return fail_insn(
                        insn, kDiagCodeFormUnsupported, "v2_write_mov",
                        "mov source memory is not a [ebp+positive] "
                        "stack-argument slot; general guest reads are "
                        "rejected");
                }
                const std::optional<std::size_t> param =
                    param_for_disp(disp);
                if (!param.has_value()) {
                    return fail_insn(
                        insn, kDiagCodeLayoutMismatch, "v2_write_stack_arg",
                        "stack-argument read does not map to a declared V2 "
                        "write ABI parameter");
                }
                if (!write_reg(insn, dst_index, "v2_write_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            host_signature.params[1 + *param].name + ";");
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_write_mov",
                                 "mov source is outside the V2 write table");
            }
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_write_emit",
                         "instruction form is outside the V2 write emission "
                         "table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_write_epilogue",
                                    "V2 write function has no return within its "
                                    "code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

bool generate_v2_write_read_function(const FunctionEntry& entry,
                                     std::span<const u8> code,
                                     guest_ea code_base,
                                     LeafCodegenResult* out,
                                     Diagnostic* diagnostic) {
    const char* scope_name = "V2 write-read";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_write_read_result",
                                    "V2 write-read codegen requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_write_read_abi(entry, diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_write_read_facts(code, entry.ea, entry.ea, &facts,
                                     diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints preamble_constraints;
    preamble_constraints.entry_live_in = abi::RegSet{};
    preamble_constraints.require_no_flags_read = true;
    preamble_constraints.require_exit_writes_equal_abi = true;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, preamble_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_write_read_entry_live_in",
                                "V2 write-read has a GPR read before write; the "
                                "two-parameter stack ABI has no register "
                                "parameters",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kFlagsRead:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeFormUnsupported,
                                "v2_write_read_flags",
                                "V2 write-read consumes flags; this "
                                "straight-line scope has no flag consumer",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_write_read_abi_writes",
                                "V2 write-read requires GuestAbi.writes to "
                                "equal the analyzed exit_writes; abi.writes "
                                "mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_write_read_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }
    if (facts.memory_reads.size() != 1 ||
        facts.memory_writes.size() != 1) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeLayoutMismatch, "v2_write_read_memory_facts",
                "V2 write-read requires exactly one general memory read fact "
                "and one general memory write fact; got reads=" +
                    std::to_string(facts.memory_reads.size()) +
                    " writes=" + std::to_string(facts.memory_writes.size()),
                entry.ea, std::nullopt, std::nullopt));
    }

    WholeFunctionConstraints tail_constraints;
    tail_constraints.require_stack_arg_reads_map_to_abi_params = true;
    tail_constraints.normal_return_count = 1;
    if (!validate_whole_function(facts, &entry.abi, tail_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch,
                                "v2_write_read_stack_arg",
                                "V2 write-read stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 "
                                    "write-read ABI stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch,
                                "v2_write_read_returns",
                                "V2 write-read codegen requires one normal "
                                "return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_write_read_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct WriteReadInsn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<WriteReadInsn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "v2_write_read_instruction",
                    "decoder returned an invalid instruction length", entry.ea,
                    insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        }
        ClassifyResult classified =
            classify_v2_write_read(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        WriteReadInsn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_write_read_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition +=
        "// guest fn " + format_ea(entry.ea) +
        " (probe-only V2 write-read stdcall copy straight-line leaf; two "
        "stack args; base-first host ABI; one 32-bit guest read via "
        "age::engine::mem::rd32; one 32-bit guest store via "
        "age::engine::mem::wr32; stdcall Callee cleanup/ret 8 is guest ABI "
        "metadata only and emits no guest stack operation; no guest stack; "
        "flags facts only/not materialized; no branches/CFG)\n";
    definition +=
        "// Guest GPRs have no host register state: EAX/ECX/EDX are "
        "function-local u32s. The zeroing idiom xor r,r emits an assignment of "
        "0u (it reads neither operand). Each mov r32,[base+disp] becomes an "
        "unchecked age::engine::mem::rd32(base, ea) read and each "
        "mov [base+disp],r32 becomes an unchecked "
        "age::engine::mem::wr32(base, ea, value) store with the 32-bit "
        "wrapping EA (base_gpr + disp); no host pointer enters the guest value "
        "domain. The return is the EAX u32. The given ret_imm (8) is guest "
        "ABI/function-table cleanup metadata: the two guest stack arguments "
        "are received as host parameters and no guest stack cleanup is "
        "emitted (there is no 05 stack). The module-12 wrapper supplies "
        "core/mem_helper.h.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = 0u;\n";
    definition += "    u32 r_edx = 0u;\n";

    std::array<bool, kGprCount> defined{};

    auto append_line = [&](const std::string& line) {
        definition += "    ";
        definition += line;
        definition += "\n";
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_reg = [&](const DecodedInsn& insn, u8 index, const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 write-read register read is not a live "
                             "non-frame GPR");
        }
        if (!defined[index]) {
            return fail_insn(insn, kDiagCodeUndefValueUse, form,
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        return true;
    };
    auto write_reg = [&](const DecodedInsn& insn, u8 index,
                         const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 write-read register write is not a live "
                             "non-frame GPR");
        }
        defined[index] = true;
        return true;
    };
    auto ea_expression = [&](const Operand& mem) -> std::string {
        u32 disp = 0;
        if (mem.mem.has_disp) {
            disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
        }
        const std::string base_reg = reg_name(mem.mem.base.index);
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + format_u32_literal(disp) + ")";
    };

    bool emitted_return = false;
    for (const WriteReadInsn& insn_entry : insns) {
        const DecodedInsn& insn = insn_entry.insn;
        const InsnFacts& insn_facts = insn_entry.facts;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_write_read_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    if (!read_reg(insn, static_cast<u8>(Gpr32::Eax),
                                  "v2_write_read_return")) {
                        return false;
                    }
                    append_line("return r_eax;");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_write_read_structure",
                                     "structural form is outside the V2 "
                                     "write-read table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported,
                             "v2_write_read_role",
                             "instruction role is outside the V2 write-read "
                             "table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Xor) {
            const Operand& dst = insn.operands[0];
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_write_read_xor",
                                 "xor destination is not a 32-bit non-frame "
                                 "GPR");
            }
            if (!write_reg(insn, dst.reg.index, "v2_write_read_xor")) {
                return false;
            }
            append_line(reg_name(dst.reg.index) + " = 0u;");
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand(dst, &disp) ||
                    !is_value_gpr32(src, nullptr)) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_write_read_mov",
                                     "guest store must be mov [base+disp],r32 "
                                     "with a non-frame 32-bit base and no "
                                     "index");
                }
                if (!read_reg(insn, dst.mem.base.index,
                              "v2_write_read_mov")) {
                    return false;
                }
                if (!read_reg(insn, src.reg.index, "v2_write_read_mov")) {
                    return false;
                }
                append_line("age::engine::mem::wr32(base, " +
                            ea_expression(dst) + ", " +
                            reg_name(src.reg.index) + ");");
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_write_read_mov",
                                 "mov destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_write_read_mov")) {
                    return false;
                }
                if (!write_reg(insn, dst_index, "v2_write_read_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            reg_name(src.reg.index) + ";");
            } else if (src.kind == OperandKind::Imm) {
                if (!write_reg(insn, dst_index, "v2_write_read_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            format_u32_literal(static_cast<u32>(src.imm)) +
                            ";");
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (v2_simple_frame_arg_slot(src, &disp)) {
                    const std::optional<std::size_t> param =
                        param_for_disp(disp);
                    if (!param.has_value()) {
                        return fail_insn(
                            insn, kDiagCodeLayoutMismatch,
                            "v2_write_read_stack_arg",
                            "stack-argument read does not map to a declared V2 "
                            "write-read ABI parameter");
                    }
                    if (!write_reg(insn, dst_index, "v2_write_read_mov")) {
                        return false;
                    }
                    append_line(reg_name(dst_index) + " = " +
                                host_signature.params[1 + *param].name + ";");
                } else if (v2_memory_read_operand(src, &disp)) {
                    if (!read_reg(insn, src.mem.base.index,
                                  "v2_write_read_mov")) {
                        return false;
                    }
                    if (!write_reg(insn, dst_index, "v2_write_read_mov")) {
                        return false;
                    }
                    append_line(reg_name(dst_index) +
                                " = age::engine::mem::rd32(base, " +
                                ea_expression(src) + ");");
                } else {
                    return fail_insn(
                        insn, kDiagCodeFormUnsupported, "v2_write_read_mov",
                        "mov source memory is not a [ebp+positive] "
                        "stack-argument slot or a 32-bit [base+disp] guest "
                        "memory read");
                }
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_write_read_mov",
                                 "mov source is outside the V2 write-read "
                                 "table");
            }
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported,
                         "v2_write_read_emit",
                         "instruction form is outside the V2 write-read "
                         "emission table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_write_read_epilogue",
                                    "V2 write-read function has no return "
                                    "within its code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

bool generate_v2_this_function(const FunctionEntry& entry,
                               std::span<const u8> code, guest_ea code_base,
                               LeafCodegenResult* out, Diagnostic* diagnostic) {
    const char* scope_name = "V2 thiscall";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_this_result",
                                    "V2 thiscall codegen requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_this_abi(entry, diagnostic)) {
        return false;
    }
    AbiFacts facts;
    if (!analyze_v2_this_facts(code, entry.ea, entry.ea, &facts,
                               diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    auto param_for_disp = [&](u32 disp) -> std::optional<std::size_t> {
        if (disp < 8 || ((disp - 8) % 4) != 0) {
            return std::nullopt;
        }
        const u32 off = disp - 8;
        for (std::size_t i = 0; i < entry.abi.params.size(); ++i) {
            const GuestParam& p = entry.abi.params[i];
            if (p.loc.kind == Location::Kind::Stack &&
                p.loc.stack_off == off) {
                return i;
            }
        }
        return std::nullopt;
    };
    WholeFunctionConstraints preamble_constraints;
    preamble_constraints.entry_live_in = RegSet::of(abi::Reg::ECX);
    preamble_constraints.require_no_flags_read = true;
    preamble_constraints.require_exit_writes_equal_abi = true;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, preamble_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kEntryLiveIn:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeUndefValueUse,
                                "v2_this_entry_live_in",
                                "V2 thiscall requires ECX as the only entry "
                                "live-in (the guest this pointer); other "
                                "register parameters are rejected",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kFlagsRead:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeFormUnsupported, "v2_this_flags",
                                "V2 thiscall consumes flags; this "
                                "straight-line scope has no flag consumer",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kExitWrites:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeAbiMissing, "v2_this_abi_writes",
                                "V2 thiscall requires GuestAbi.writes to equal "
                                "the analyzed exit_writes; abi.writes mask=" +
                                    format_u32_literal(
                                        whole_violation.expected.mask()) +
                                    " facts.exit_writes mask=" +
                                    format_u32_literal(
                                        whole_violation.actual.mask()),
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_this_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }
    if (!facts.memory_reads.empty() || facts.memory_writes.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic(
                kDiagCodeLayoutMismatch, "v2_this_memory_facts",
                "V2 thiscall requires no general memory read facts and exactly "
                "two general memory write facts; got reads=" +
                    std::to_string(facts.memory_reads.size()) +
                    " writes=" + std::to_string(facts.memory_writes.size()),
                entry.ea, std::nullopt, std::nullopt));
    }
    for (const MemoryWrite& write : facts.memory_writes) {
        if (write.base != abi::Reg::ECX || write.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeLayoutMismatch, "v2_this_memory_facts",
                    "V2 thiscall memory-write facts must all be 32-bit guest "
                    "writes based on the ECX this pointer",
                    entry.ea, std::nullopt, std::nullopt));
        }
    }

    WholeFunctionConstraints tail_constraints;
    tail_constraints.require_stack_arg_reads_map_to_abi_params = true;
    tail_constraints.normal_return_count = 1;
    if (!validate_whole_function(facts, &entry.abi, tail_constraints,
                                 &whole_violation)) {
        switch (whole_violation.kind) {
            case WholeFunctionViolationKind::kStackArgUnmapped:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_this_stack_arg",
                                "V2 thiscall stack-argument read [ebp+" +
                                    std::to_string(
                                        whole_violation.stack_arg_disp) +
                                    "] does not map to a declared V2 thiscall "
                                    "ABI stack parameter",
                                entry.ea, std::nullopt, std::nullopt));
            case WholeFunctionViolationKind::kNormalReturnCount:
                return fail(diagnostic,
                            make_diagnostic(
                                kDiagCodeLayoutMismatch, "v2_this_returns",
                                "V2 thiscall codegen requires one normal "
                                "return",
                                entry.ea, std::nullopt, std::nullopt));
            default:
                return fail(diagnostic,
                            make_diagnostic(kDiagCodeFormUnsupported,
                                            "v2_this_whole_function",
                                            "unexpected whole-function "
                                            "violation",
                                            entry.ea, std::nullopt,
                                            std::nullopt));
        }
    }

    struct ThisInsn {
        DecodedInsn insn;
        InsnFacts facts;
    };
    std::vector<ThisInsn> insns;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea = entry.ea + static_cast<guest_ea>(offset);
        DecodeResult decoded =
            decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic value =
                diagnostic_from_decode_error(*decoded.error, {}, entry.ea);
            value.phase = "emit";
            return fail(diagnostic, std::move(value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(
                diagnostic,
                make_diagnostic(
                    kDiagCodeFormUnsupported, "v2_this_instruction",
                    "decoder returned an invalid instruction length", entry.ea,
                    insn.ea,
                    insn.mnemonic.empty()
                        ? std::nullopt
                        : std::optional<std::string>(insn.mnemonic)));
        }
        ClassifyResult classified =
            classify_v2_this(insn, {}, entry.ea);
        if (!classified.ok()) {
            Diagnostic value = *classified.diagnostic;
            value.phase = "emit";
            value.fn_ea = entry.ea;
            return fail(diagnostic, std::move(value));
        }
        ThisInsn entry_insn;
        entry_insn.insn = insn;
        entry_insn.facts = *classified.facts;
        insns.push_back(std::move(entry_insn));
        offset += insn.length;
    }

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_this_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    auto gpr_index_for_abi_reg = [](abi::Reg reg) -> std::optional<u8> {
        switch (reg) {
            case abi::Reg::EAX: return static_cast<u8>(Gpr32::Eax);
            case abi::Reg::ECX: return static_cast<u8>(Gpr32::Ecx);
            case abi::Reg::EDX: return static_cast<u8>(Gpr32::Edx);
            default: return std::nullopt;
        }
    };
    std::string this_host_arg;
    std::optional<u8> this_reg_index;
    for (const HostParam& host_param : host_signature.params) {
        if (host_param.origin == HostParam::Origin::This) {
            this_host_arg = host_param.name;
            this_reg_index = gpr_index_for_abi_reg(
                entry.abi.params[host_param.guest_param_index].loc.reg);
        }
    }
    if (this_host_arg.empty() || !this_reg_index.has_value()) {
        return fail(diagnostic,
                    make_diagnostic(
                        kDiagCodeAbiMissing, "v2_this_params",
                        "V2 thiscall requires a live is_this param whose "
                        "Location is a host GPR",
                        entry.ea, std::nullopt, std::nullopt));
    }
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition +=
        "// guest fn " + format_ea(entry.ea) +
        " (probe-only V2 thiscall straight-line leaf; guest this pointer in "
        "ECX -> host this_ptr; two guest stack args; base-first mutable host "
        "ABI; two 32-bit guest stores via age::engine::mem::wr32 based on the "
        "ECX this pointer; thiscall Callee cleanup/ret 8 is guest ABI metadata "
        "only and emits no guest stack operation; no guest stack; no guest "
        "memory reads; flags facts only/not materialized; no branches/CFG)\n";
    definition +=
        "// Guest GPRs have no host register state: EAX/ECX/EDX are "
        "function-local u32s. ECX is the incoming this pointer (r_ecx = "
        "this_ptr); the two guest stack arguments are received as host "
        "parameters (a0/a1) and the ret_imm 8 (Callee) is guest ABI/function-"
        "table metadata only (there is no 05 stack, no guest stack cleanup is "
        "emitted). Each guest stack-argument read becomes an assignment from "
        "the matching host argument; each mov [ecx+disp],r32 becomes an "
        "unchecked "
        "age::engine::mem::wr32(base, (r_ecx + disp), value) store with the "
        "32-bit wrapping EA; no host pointer enters the guest value domain. "
        "The return is the EAX u32. The module-12 wrapper supplies "
        "core/mem_helper.h.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = " + this_host_arg + ";\n";
    definition += "    u32 r_edx = 0u;\n";

    std::array<bool, kGprCount> defined{};
    defined[*this_reg_index] = true;

    auto append_line = [&](const std::string& line) {
        definition += "    ";
        definition += line;
        definition += "\n";
    };
    auto fail_insn = [&](const DecodedInsn& insn, const char* code_name,
                         const char* form, std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(code_name, form, std::move(reason),
                                    entry.ea, insn.ea,
                                    insn.mnemonic.empty()
                                        ? std::nullopt
                                        : std::optional<std::string>(
                                              insn.mnemonic)));
    };
    auto read_reg = [&](const DecodedInsn& insn, u8 index, const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 thiscall register read is not a live "
                             "non-frame GPR");
        }
        if (!defined[index]) {
            return fail_insn(insn, kDiagCodeUndefValueUse, form,
                             "read of undefined GPR " +
                                 std::string(gpr32_name(index)) + " at " +
                                 format_ea(insn.ea));
        }
        return true;
    };
    auto write_reg = [&](const DecodedInsn& insn, u8 index,
                         const char* form) {
        if (index >= kGprCount || is_frame_gpr(index)) {
            return fail_insn(insn, kDiagCodeFormUnsupported, form,
                             "V2 thiscall register write is not a live "
                             "non-frame GPR");
        }
        defined[index] = true;
        return true;
    };
    auto ea_expression = [&](const Operand& mem) -> std::string {
        u32 disp = 0;
        if (mem.mem.has_disp) {
            disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
        }
        const std::string base_reg = reg_name(mem.mem.base.index);
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + format_u32_literal(disp) + ")";
    };

    bool emitted_return = false;
    for (const ThisInsn& insn_entry : insns) {
        const DecodedInsn& insn = insn_entry.insn;
        const InsnFacts& insn_facts = insn_entry.facts;
        if (insn_facts.role == InsnRole::Structural) {
            switch (insn_facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::PopEbp:
                    break;
                case StructuralKind::Ret:
                case StructuralKind::RetImm: {
                    const u32 ret_imm =
                        insn_facts.structure == StructuralKind::RetImm
                            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
                            : 0u;
                    if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                        return fail_insn(insn, kDiagCodeLayoutMismatch,
                                         "v2_this_ret_imm",
                                         "ret immediate does not match ABI "
                                         "cleanup.ret_imm_bytes");
                    }
                    if (!read_reg(insn, static_cast<u8>(Gpr32::Eax),
                                  "v2_this_return")) {
                        return false;
                    }
                    append_line("return r_eax;");
                    emitted_return = true;
                    break;
                }
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
                case StructuralKind::SubEspImm:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::None:
                default:
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_this_structure",
                                     "structural form is outside the V2 "
                                     "thiscall table");
            }
            continue;
        }
        if (insn_facts.role != InsnRole::Direct) {
            return fail_insn(insn, kDiagCodeFormUnsupported, "v2_this_role",
                             "instruction role is outside the V2 thiscall "
                             "table");
        }
        if (insn.op == Op::Nop) {
            continue;
        }
        if (insn.op == Op::Mov) {
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand(dst, &disp) ||
                    !is_value_gpr32(src, nullptr)) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_this_mov",
                                     "guest store must be mov [base+disp],r32 "
                                     "with a non-frame 32-bit base and no "
                                     "index");
                }
                if (dst.mem.base.index != static_cast<u8>(Gpr32::Ecx)) {
                    return fail_insn(insn, kDiagCodeFormUnsupported,
                                     "v2_this_mov",
                                     "V2 thiscall store base must be ECX (the "
                                     "incoming this pointer)");
                }
                if (!read_reg(insn, dst.mem.base.index, "v2_this_mov")) {
                    return false;
                }
                if (!read_reg(insn, src.reg.index, "v2_this_mov")) {
                    return false;
                }
                append_line("age::engine::mem::wr32(base, " +
                            ea_expression(dst) + ", " +
                            reg_name(src.reg.index) + ");");
                continue;
            }
            if (!is_value_gpr32(dst, nullptr)) {
                return fail_insn(insn, kDiagCodeFormUnsupported, "v2_this_mov",
                                 "mov destination is not a 32-bit non-frame "
                                 "GPR");
            }
            const u8 dst_index = dst.reg.index;
            if (src.kind == OperandKind::Reg) {
                if (!read_reg(insn, src.reg.index, "v2_this_mov")) {
                    return false;
                }
                if (!write_reg(insn, dst_index, "v2_this_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            reg_name(src.reg.index) + ";");
            } else if (src.kind == OperandKind::Imm) {
                if (!write_reg(insn, dst_index, "v2_this_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            format_u32_literal(static_cast<u32>(src.imm)) +
                            ";");
            } else if (src.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_simple_frame_arg_slot(src, &disp)) {
                    return fail_insn(
                        insn, kDiagCodeFormUnsupported, "v2_this_mov",
                        "mov source memory is not a [ebp+positive] "
                        "stack-argument slot; general guest reads are "
                        "rejected");
                }
                const std::optional<std::size_t> param =
                    param_for_disp(disp);
                if (!param.has_value()) {
                    return fail_insn(
                        insn, kDiagCodeLayoutMismatch, "v2_this_stack_arg",
                        "stack-argument read does not map to a declared V2 "
                        "thiscall ABI parameter");
                }
                if (!write_reg(insn, dst_index, "v2_this_mov")) {
                    return false;
                }
                append_line(reg_name(dst_index) + " = " +
                            host_signature.params[1 + *param].name + ";");
            } else {
                return fail_insn(insn, kDiagCodeFormUnsupported,
                                 "v2_this_mov",
                                 "mov source is outside the V2 thiscall "
                                 "table");
            }
            continue;
        }
        return fail_insn(insn, kDiagCodeFormUnsupported, "v2_this_emit",
                         "instruction form is outside the V2 thiscall "
                         "emission table");
    }
    if (!emitted_return) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_this_epilogue",
                                    "V2 thiscall function has no return within "
                                    "its code range",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}

namespace {

// Compatibility wrapper for the old V2 fastcall diagnostic contract: the
// structural ABI checks live in validate_abi_shape; this function only
// supplies the expected shape data and maps violations to the legacy V2
// messages. No field is inferred from the function body, name, or EA. This is
// the probe-only single Register ECX parameter equivalence class (a
// single-argument fastcall and a zero-stack-argument thiscall are
// behavior-equivalent and are not distinguished). The target reads ECX at
// entry, so this_unused must be false. this_loc is informational metadata (not
// in AbiKey): absent in the canonical inference, or an equivalent Register ECX
// form for a zero-stack thiscall metadata entry.
bool validate_v2_fastcall_abi(const FunctionEntry& entry,
                              Diagnostic* diagnostic) {
    const std::string scope = "V2 fastcall";
    const GuestAbi& abi = entry.abi;
    const guest_ea fn_ea = entry.ea;
    const char* form = "v2_fastcall_abi";

    Location this_loc;
    this_loc.kind = Location::Kind::Reg;
    this_loc.reg = Reg::ECX;
    this_loc.reg_hi = Reg::NONE;
    this_loc.reg_width = 32;
    this_loc.stack_off = 0;
    this_loc.size = 4;

    AbiShapeConstraints constraints;
    constraints.this_unused = false;
    constraints.allow_this_loc_none = true;
    constraints.allowed_this_loc = this_loc;
    constraints.params_count = 1;
    constraints.params.resize(1);
    constraints.params[0].cls = AbiClass::I32;
    constraints.params[0].size = 4;
    constraints.params[0].is_this = false;
    constraints.params[0].loc = this_loc;
    constraints.ret_kind = RetKind::I32;
    constraints.ret_value_cls = AbiClass::I32;
    constraints.ret_regs = RegSet::of(Reg::EAX);
    constraints.ret_width_bits = 32;
    constraints.cleanup_owner = CleanupOwner::Caller;
    constraints.cleanup_ret_imm_bytes = 0;
    constraints.cleanup_unique_ret = true;
    constraints.cleanup_normal_ret_count = 1;
    constraints.combined_cleanup_check = false;

    AbiShapeViolation violation;
    if (validate_abi_shape(entry, constraints, &violation)) {
        return true;
    }
    auto reject = [&](std::string reason) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, form,
                                    std::move(reason), fn_ea, std::nullopt,
                                    std::nullopt));
    };
    switch (violation.kind) {
        case AbiShapeViolationKind::kUnknownAbiId:
            return reject(scope +
                          " requires an ABI identity: "
                          "FunctionEntry.abi_id is kUnknownAbi (0)");
        case AbiShapeViolationKind::kAbiIdMismatch:
            return reject(scope +
                          " requires entry.abi.id == entry.abi_id; got "
                          "abi.id=" +
                          std::to_string(abi.id) + " entry.abi_id=" +
                          std::to_string(entry.abi_id));
        case AbiShapeViolationKind::kArgAreaMode:
            return reject(
                scope + " requires ArgAreaMode::Direct; got " +
                std::string(abi.arg_area_mode == ArgAreaMode::InMemory
                                ? "InMemory"
                                : "unknown"));
        case AbiShapeViolationKind::kThis:
            return reject(
                scope +
                " requires this_unused=false (the target reads the single ECX "
                "parameter) and this_loc absent or the informational Register "
                "ECX (width 32, size 4); this is the single-ECX equivalence "
                "shape, not a call-site/method-slot classification");
        case AbiShapeViolationKind::kParamCount:
            return reject(scope +
                          " requires params_count=1 (one Register ECX "
                          "parameter); got params_count=" +
                          std::to_string(abi.params_count) + " with " +
                          std::to_string(abi.params.size()) +
                          " declared parameter(s)");
        case AbiShapeViolationKind::kParam:
            return reject(
                scope +
                " params[0] must be the single Register ECX parameter: index "
                "0, I32/size 4 at Register ECX (width 32, size 4), "
                "is_this=false");
        case AbiShapeViolationKind::kRetKind:
            return reject(scope + " requires RetKind::I32; got " +
                          std::string(ret_kind_name(abi.ret.kind)));
        case AbiShapeViolationKind::kRetValueClass:
            return reject(
                scope + " requires ReturnDesc.value_cls == AbiClass::I32; got " +
                std::string(abi_class_name(abi.ret.value_cls)));
        case AbiShapeViolationKind::kRetRegs:
            return reject(scope + " requires ReturnDesc.regs == {EAX}; got "
                                  "mask " +
                          format_u32_literal(abi.ret.regs.mask()));
        case AbiShapeViolationKind::kRetWidth:
            return reject(scope + " requires a 32-bit I32 return; got "
                                  "width_bits=" +
                          std::to_string(abi.ret.width_bits));
        case AbiShapeViolationKind::kCleanupOwnerOrRetImm:
            return reject(scope +
                          " requires Caller cleanup with ret_imm_bytes 0 "
                          "(plain ret; no stack parameters)");
        case AbiShapeViolationKind::kCleanupUniqueOrCount:
            return reject(scope +
                          " requires unique_ret and normal_ret_count 1");
        default:
            return true;
    }
}

}  // namespace

bool generate_v2_fastcall_function(const FunctionEntry& entry,
                                   std::span<const u8> code, guest_ea code_base,
                                   LeafCodegenResult* out,
                                   Diagnostic* diagnostic) {
    const char* scope_name = "V2 fastcall";
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_fastcall_result",
                                    "V2 fastcall codegen requires a non-null "
                                    "output pointer",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    if (!validate_range(entry, code, code_base, scope_name, diagnostic)) {
        return false;
    }
    if (!validate_v2_fastcall_abi(entry, diagnostic)) {
        return false;
    }

    AbiFacts facts;
    if (!analyze_v2_fastcall_facts(code, entry.ea, entry.ea, &facts,
                                   diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = RegSet::of(abi::Reg::ECX);
    whole_constraints.require_exit_writes_equal_abi = true;
    whole_constraints.require_no_stack_arg_reads = true;
    whole_constraints.require_no_memory_reads = true;
    whole_constraints.require_no_memory_writes = true;
    whole_constraints.normal_return_count = 1;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(facts, &entry.abi, whole_constraints,
                                 &whole_violation)) {
        if (whole_violation.kind ==
            WholeFunctionViolationKind::kEntryLiveIn) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeUndefValueUse,
                                        "v2_fastcall_entry_live_in",
                                        "V2 single-ECX requires ECX as the only "
                                        "entry live-in (the single Register ECX "
                                        "parameter); other register parameters "
                                        "are rejected",
                                        entry.ea, std::nullopt, std::nullopt));
        }
        if (whole_violation.kind ==
            WholeFunctionViolationKind::kExitWrites) {
            return fail(diagnostic,
                        make_diagnostic(
                            kDiagCodeAbiMissing, "v2_fastcall_abi_writes",
                            "V2 fastcall requires GuestAbi.writes to equal the "
                            "analyzed exit_writes; abi.writes mask=" +
                                format_u32_literal(
                                    whole_violation.expected.mask()) +
                                " facts.exit_writes mask=" +
                                format_u32_literal(
                                    whole_violation.actual.mask()),
                            entry.ea, std::nullopt, std::nullopt));
        }
        if (whole_violation.kind ==
            WholeFunctionViolationKind::kNormalReturnCount) {
            return fail(diagnostic,
                        make_diagnostic(kDiagCodeLayoutMismatch,
                                        "v2_fastcall_returns",
                                        "V2 fastcall codegen requires one "
                                        "normal return",
                                        entry.ea, std::nullopt, std::nullopt));
        }
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeFormUnsupported,
                                    "v2_fastcall_memory_facts",
                                    "V2 fastcall frameless scope has no stack "
                                    "arguments or guest memory",
                                    entry.ea, std::nullopt, std::nullopt));
    }

    V3Cfg cfg;
    if (!build_v2_fastcall_cfg(code, entry.ea, &cfg, diagnostic)) {
        if (diagnostic != nullptr) {
            diagnostic->phase = "emit";
            diagnostic->fn_ea = entry.ea;
        }
        return false;
    }
    const FlagsMask kConditionFlags = kFlagCf | kFlagZf;

    // Flags liveness over the CFG (CF/ZF only). live_after[i] is the set the
    // next instructions consume before redefining, so only those bits are
    // materialized at instruction i.
    std::vector<FlagsMask> live_after(cfg.insns.size(), 0);
    std::vector<FlagsMask> block_live_in(cfg.blocks.size(), 0);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
            FlagsMask live_out = 0;
            for (std::size_t successor : cfg.blocks[bi].successors) {
                live_out |= block_live_in[successor];
            }
            FlagsMask live = live_out & kConditionFlags;
            for (auto it = cfg.blocks[bi].insn_indices.rbegin();
                 it != cfg.blocks[bi].insn_indices.rend(); ++it) {
                const std::size_t index = *it;
                live_after[index] = live;
                const FlagsFacts& flags = cfg.insns[index].facts.flags;
                const FlagsMask written = flags.written & kConditionFlags;
                const FlagsMask read = flags.read & kConditionFlags;
                live = (read | (live & ~written)) & kConditionFlags;
            }
            if (live != block_live_in[bi]) {
                block_live_in[bi] = live;
                changed = true;
            }
        }
    }
    if ((block_live_in[cfg.entry_block] & kConditionFlags) != 0) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeUndefValueUse,
                                    "v2_fastcall_entry_flags",
                                    "V2 fastcall consumes CF/ZF before any "
                                    "definition on entry",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    bool cf_used = false;
    bool zf_used = false;
    for (FlagsMask live : live_after) {
        cf_used = cf_used || ((live & kFlagCf) != 0);
        zf_used = zf_used || ((live & kFlagZf) != 0);
    }
    cf_used = cf_used || ((block_live_in[cfg.entry_block] & kFlagCf) != 0);
    zf_used = zf_used || ((block_live_in[cfg.entry_block] & kFlagZf) != 0);

    const std::string fn_name = "lift_fn_" + std::to_string(entry.module) +
                                "_" + format_ea(entry.ea).substr(2);
    const std::string symbol = "age::engine::generated::" + fn_name;
    HostSignature host_signature;
    if (!lower_host_signature(entry, "v2_fastcall_abi", &host_signature,
                              diagnostic)) {
        return false;
    }
    std::string ecx_host_arg;
    for (const HostParam& host_param : host_signature.params) {
        if (host_param.origin != HostParam::Origin::Param) {
            continue;
        }
        const GuestParam& guest_param =
            entry.abi.params[host_param.guest_param_index];
        if (guest_param.loc.kind == Location::Kind::Reg &&
            guest_param.loc.reg == abi::Reg::ECX) {
            ecx_host_arg = host_param.name;
        }
    }
    if (ecx_host_arg.empty()) {
        return fail(diagnostic,
                    make_diagnostic(kDiagCodeAbiMissing, "v2_fastcall_params",
                                    "V2 single-ECX requires the ECX register "
                                    "parameter to map to a host argument",
                                    entry.ea, std::nullopt, std::nullopt));
    }
    // Base-first host ABI: base is a host pointer argument, not a guest
    // parameter; the one ECX register parameter follows from the shared
    // lowering.
    const std::string signature =
        age::engine::abi::host_signature_text(fn_name, host_signature);
    const std::string declaration = signature + ";";

    auto reg_name = [](u8 index) -> std::string {
        static constexpr const char* kNames[8] = {
            "r_eax", "r_ecx", "r_edx", "r_ebx",
            "r_esp", "r_ebp", "r_esi", "r_edi",
        };
        return index < 8 ? kNames[index] : "r_unknown";
    };

    std::string definition;
    definition += "// guest fn " + format_ea(entry.ea) +
                  " (probe-only V2 single-ECX frameless CFG leaf; one Register "
                  "ECX parameter a0; probe-only equivalence class for a "
                  "single-argument fastcall and a zero-stack thiscall; no EBP "
                  "frame/guest stack; CFG labels/goto; flags materialized only "
                  "when live)\n";
    definition += "// Guest EAX/ECX/EDX have no host register state: they are "
                  "function-local u32s. ECX is initialized from the host "
                  "parameter a0 (the single Register ECX parameter; this "
                  "probe-only equivalence shape does not classify fastcall vs "
                  "thiscall and claims no call-site/method-slot classification); "
                  "EAX/EDX start at 0. No guest stack, EBP/ESP "
                  "state, global base, host pointer, memory helper or call is "
                  "emitted; base is unused by this memory-free target. ZF/CF "
                  "are computed with x86 logical-shift/flag semantics where "
                  "the CFG consumes them. The return is the EAX u32.\n";
    definition += signature + " {\n";
    definition += "    u32 r_eax = 0u;\n";
    definition += "    u32 r_ecx = " + ecx_host_arg + ";\n";
    definition += "    u32 r_edx = 0u;\n";
    if (cf_used) {
        definition += "    bool f_cf = false;\n";
    }
    if (zf_used) {
        definition += "    bool f_zf = false;\n";
    }

    u32 next_temp = 0;
    auto append_line = [&](std::string line) {
        definition += "        ";
        definition += line;
        definition += "\n";
    };
    auto new_temp = [&](std::string expression) -> std::string {
        const std::string name = "t" + std::to_string(next_temp++);
        append_line("const u32 " + name + " = " + expression + ";");
        return name;
    };
    auto label_for_ea = [](guest_ea ea) {
        return "L_" + format_ea(ea).substr(2);
    };

    bool saw_error = false;
    Diagnostic error;
    auto fail_insn = [&](const V3CfgInsn& insn_entry, const char* code_name,
                         const char* form, std::string reason) {
        error = make_diagnostic(
            code_name, form, std::move(reason), entry.ea,
            insn_entry.insn.ea,
            insn_entry.insn.mnemonic.empty()
                ? std::nullopt
                : std::optional<std::string>(insn_entry.insn.mnemonic));
        saw_error = true;
    };

    auto source_expression = [&](const V3CfgInsn& insn_entry,
                                 const Operand& src,
                                 std::string* value_out) -> bool {
        if (src.kind == OperandKind::Reg) {
            *value_out = reg_name(src.reg.index);
            return true;
        }
        if (src.kind == OperandKind::Imm) {
            *value_out = format_u32_literal(static_cast<u32>(src.imm));
            return true;
        }
        fail_insn(insn_entry, kDiagCodeFormUnsupported, "v2_fastcall_source",
                  "source operand is not a V2 fastcall value source");
        return false;
    };

    for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
        const V3CfgBlock& block = cfg.blocks[bi];
        definition += label_for_ea(block.begin) + ":\n{\n";
        for (std::size_t index : block.insn_indices) {
            if (saw_error) {
                return fail(diagnostic, std::move(error));
            }
            const V3CfgInsn& insn_entry = cfg.insns[index];
            const DecodedInsn& insn = insn_entry.insn;
            const InsnFacts& insn_facts = insn_entry.facts;
            const FlagsMask needed = live_after[index] & kConditionFlags;

            if (insn_facts.role == InsnRole::Structural) {
                switch (insn_facts.structure) {
                    case StructuralKind::Ret:
                    case StructuralKind::RetImm: {
                        const u32 ret_imm =
                            insn_facts.structure == StructuralKind::RetImm
                                ? static_cast<u32>(insn.operands[0].imm &
                                                   0xFFFFu)
                                : 0u;
                        if (ret_imm != entry.abi.cleanup.ret_imm_bytes) {
                            fail_insn(insn_entry, kDiagCodeLayoutMismatch,
                                      "v2_fastcall_ret_imm",
                                      "ret immediate does not match ABI "
                                      "cleanup.ret_imm_bytes");
                            return fail(diagnostic, std::move(error));
                        }
                        append_line("return r_eax;");
                        break;
                    }
                    case StructuralKind::PushEbp:
                    case StructuralKind::SetFrameBase:
                    case StructuralKind::PopEbp:
                    case StructuralKind::PushCalleeSaved:
                    case StructuralKind::PopCalleeSaved:
                    case StructuralKind::SubEspImm:
                    case StructuralKind::RestoreStack:
                    case StructuralKind::Leave:
                    case StructuralKind::None:
                    default:
                        fail_insn(insn_entry, kDiagCodeFormUnsupported,
                                  "v2_fastcall_structure",
                                  "structural form is outside the frameless V2 "
                                  "fastcall table");
                        return fail(diagnostic, std::move(error));
                }
                continue;
            }

            if (insn_facts.role != InsnRole::Direct) {
                fail_insn(insn_entry, kDiagCodeFormUnsupported,
                          "v2_fastcall_role",
                          "instruction role is outside the V2 fastcall table");
                return fail(diagnostic, std::move(error));
            }

            if (insn.op == Op::Nop) {
                continue;
            }

            if (insn.op == Op::Mov) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                std::string rhs;
                if (!source_expression(insn_entry, src, &rhs)) {
                    return fail(diagnostic, std::move(error));
                }
                append_line(reg_name(dst.reg.index) + " = " + rhs + ";");
                continue;
            }

            if (insn.op == Op::Xor) {
                const Operand& dst = insn.operands[0];
                const std::string dst_name = reg_name(dst.reg.index);
                append_line(dst_name + " = 0u;");
                if ((needed & kFlagCf) != 0 && cf_used) {
                    append_line("f_cf = false;");
                }
                if ((needed & kFlagZf) != 0 && zf_used) {
                    append_line("f_zf = true;");
                }
                continue;
            }

            if (insn.op == Op::Test) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                std::string rhs;
                if (!source_expression(insn_entry, src, &rhs)) {
                    return fail(diagnostic, std::move(error));
                }
                const std::string lhs = reg_name(dst.reg.index);
                if ((needed & kFlagCf) != 0 && cf_used) {
                    append_line("f_cf = false;");
                }
                if ((needed & kFlagZf) != 0 && zf_used) {
                    append_line("f_zf = ((" + lhs + " & " + rhs +
                                ") == 0u);");
                }
                continue;
            }

            if (insn.op == Op::And || insn.op == Op::Add) {
                const Operand& dst_op = insn.operands[0];
                const Operand& src_op = insn.operands[1];
                const std::string dst = reg_name(dst_op.reg.index);
                std::string rhs;
                if (!source_expression(insn_entry, src_op, &rhs)) {
                    return fail(diagnostic, std::move(error));
                }
                const char* op_text = insn.op == Op::And ? "&" : "+";
                if (needed == 0u) {
                    append_line(dst + " = (" + dst + " " + op_text + " " +
                                rhs + ");");
                } else {
                    const std::string result = new_temp(
                        "(" + dst + " " + op_text + " " + rhs + ")");
                    if ((needed & kFlagCf) != 0 && cf_used) {
                        if (insn.op == Op::Add) {
                            append_line("f_cf = (" + result + " < " + dst +
                                        ");");
                        } else {
                            append_line("f_cf = false;");
                        }
                    }
                    if ((needed & kFlagZf) != 0 && zf_used) {
                        append_line("f_zf = (" + result + " == 0u);");
                    }
                    append_line(dst + " = " + result + ";");
                }
                continue;
            }

            if (insn.op == Op::Inc) {
                const Operand& dst_op = insn.operands[0];
                const std::string dst = reg_name(dst_op.reg.index);
                // INC is u32 + 1 with wraparound. It defines ZF but leaves CF
                // unchanged, so only live ZF is materialized here; f_cf is
                // never touched by INC.
                if ((needed & kFlagZf) != 0 && zf_used) {
                    const std::string result =
                        new_temp("(" + dst + " + 1u)");
                    append_line("f_zf = (" + result + " == 0u);");
                    append_line(dst + " = " + result + ";");
                } else {
                    append_line(dst + " = (" + dst + " + 1u);");
                }
                continue;
            }

            if (insn.op == Op::Shr) {
                const u8 dst_index = insn.operands[0].reg.index;
                const std::string dst = reg_name(dst_index);
                const u32 count =
                    static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
                if (count == 0u) {
                    // SHR with count 0 leaves the register and flags
                    // unchanged; the classifier records no written flags.
                    continue;
                }
                const std::string count_text = std::to_string(count);
                const std::string shr_expression =
                    "(" + dst + " >> " + count_text + ")";
                if (needed == 0u) {
                    append_line(dst + " = " + shr_expression + ";");
                    continue;
                }
                const std::string result = new_temp(shr_expression);
                if ((needed & kFlagCf) != 0 && cf_used) {
                    append_line("f_cf = (((" + dst + " >> " +
                                std::to_string(count - 1) +
                                ") & 1u) != 0u);");
                }
                if ((needed & kFlagZf) != 0 && zf_used) {
                    append_line("f_zf = (" + result + " == 0u);");
                }
                append_line(dst + " = " + result + ";");
                continue;
            }

            if (insn.op == Op::Jmp) {
                append_line("goto " +
                            label_for_ea(insn.branch_target.value_or(0)) + ";");
                continue;
            }
            if (insn.op == Op::Jcc) {
                std::string condition;
                switch (insn.cond) {
                    case Cond::B: condition = "f_cf"; break;
                    case Cond::Ae: condition = "!f_cf"; break;
                    case Cond::E: condition = "f_zf"; break;
                    case Cond::Ne: condition = "!f_zf"; break;
                    case Cond::Be: condition = "(f_cf || f_zf)"; break;
                    case Cond::A: condition = "(!f_cf && !f_zf)"; break;
                    default:
                        fail_insn(insn_entry, kDiagCodeFormUnsupported,
                                  "v2_fastcall_jcc",
                                  "jcc condition is outside the V2 fastcall "
                                  "table");
                        return fail(diagnostic, std::move(error));
                }
                append_line("if (" + condition + ") goto " +
                            label_for_ea(insn.branch_target.value_or(0)) + ";");
                continue;
            }

            fail_insn(insn_entry, kDiagCodeFormUnsupported, "v2_fastcall_emit",
                      "instruction form is outside the V2 fastcall emission "
                      "table");
            return fail(diagnostic, std::move(error));
        }
        definition += "}\n";
    }
    definition += "}";

    LeafCodegenResult result;
    result.symbol = symbol;
    result.declaration = declaration;
    result.definition = std::move(definition);
    *out = std::move(result);
    return true;
}


}  // namespace age::engine::codegen
