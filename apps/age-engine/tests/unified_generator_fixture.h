// Module 03 R4a-2b1 test-only unified generator fixture.
//
// This is a test helper, NOT a product driver/tool. It runs the single
// generation pipeline in the test process:
//
//   analyze_function (entry.ea + entry.ranges)
//     -> resolve_call_plans (generic CallResolutionConstraints, all
//        T0 switches left empty/false)
//     -> generate_function (generic GenerateInputs, default validation, no
//        header_comments)
//
// Failures leave *out untouched. Resolver errors are mapped to the generic
// diagnostic vocabulary (function_call_* forms / gen.call_plan_missing); the
// legacy adapter's direct_call_* spelling is intentionally not used here.
// The helper adds no emission/analysis logic and is not compiled into any
// product target.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/call_plan.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_codegen.h"
#include "codegen/out_model.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace age::engine::codegen::unified_test {

namespace detail {

inline Diagnostic make_emit_diag(const char* code, std::string form,
                                 std::string reason, guest_ea fn_ea,
                                 std::optional<guest_ea> insn_ea,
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

inline bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

// Map resolve_call_plans' structured error to the generic generation
// vocabulary. TargetNoUsableCallPlan uses gen.call_plan_missing per
// call_plan.h's unified-path contract; target/call-shape errors use
// function_call_* forms with the existing gen.* codes.
inline bool fail_resolution(const abi::FunctionEntry& entry,
                            const CallResolutionError& error,
                            Diagnostic* diagnostic) {
    const auto call_at = std::optional<guest_ea>(error.call_ea);
    const auto cleanup_at = error.has_cleanup
                                ? std::optional<guest_ea>(error.cleanup_ea)
                                : call_at;
    switch (error.kind) {
        case CallResolutionError::Kind::TargetUnresolved:
        case CallResolutionError::Kind::TargetNotCallable:
        case CallResolutionError::Kind::TargetNotGuestFunction:
        case CallResolutionError::Kind::SpecialTarget:
            return fail(diagnostic,
                        make_emit_diag("gen.target_unresolved",
                                       "function_call_target", error.reason,
                                       entry.ea, call_at, error.mnemonic));
        case CallResolutionError::Kind::TargetAbiMissing:
            return fail(diagnostic,
                        make_emit_diag("gen.abi_missing",
                                       "function_call_target_abi",
                                       error.reason, entry.ea, call_at,
                                       error.mnemonic));
        case CallResolutionError::Kind::TargetAbiWrites:
            return fail(diagnostic,
                        make_emit_diag("gen.abi_missing",
                                       "function_call_target_writes",
                                       error.reason, entry.ea, call_at,
                                       error.mnemonic));
        case CallResolutionError::Kind::TargetLoweringFailed:
            return fail(diagnostic,
                        make_emit_diag("gen.abi_missing",
                                       "function_call_target_lower",
                                       error.reason, entry.ea, call_at,
                                       error.mnemonic));
        case CallResolutionError::Kind::ArgsShape:
            return fail(diagnostic,
                        make_emit_diag("gen.abi_missing", "function_call_args",
                                       error.reason, entry.ea, call_at,
                                       error.mnemonic));
        case CallResolutionError::Kind::CleanupMismatch:
            return fail(diagnostic,
                        make_emit_diag("gen.layout_mismatch",
                                       "function_call_cleanup", error.reason,
                                       entry.ea, cleanup_at, error.mnemonic));
        case CallResolutionError::Kind::NoUsableCallPlan:
            return fail(diagnostic,
                        make_emit_diag("gen.call_plan_missing",
                                       "function_call_plan", error.reason,
                                       entry.ea, call_at, error.mnemonic));
        case CallResolutionError::Kind::None:
        case CallResolutionError::Kind::InvalidInput:
            return fail(diagnostic,
                        make_emit_diag("gen.form_unsupported",
                                       "function_call_plan", error.reason,
                                       entry.ea, call_at, error.mnemonic));
    }
    return fail(diagnostic,
                make_emit_diag("gen.form_unsupported", "function_call_plan",
                               "unknown call resolution failure", entry.ea,
                               call_at, error.mnemonic));
}

}  // namespace detail

// Analyze entry.ea/entry.ranges through the single analyzer.
inline bool analyze_entry(const abi::FunctionEntry& entry,
                          std::span<const u8> code, FunctionAnalysis* analysis,
                          Diagnostic* diagnostic) {
    return analyze_function(
        code, entry.ea,
        std::span<const abi::CodeRange>(entry.ranges.data(),
                                        entry.ranges.size()),
        analysis, diagnostic);
}

// Full test pipeline: analyze_function -> resolve_call_plans (generic
// constraints) -> generate_function (generic inputs). On failure *out is
// untouched and *diagnostic is filled. On success *out is replaced and
// *diagnostic is untouched.
//
// `header_comments` is the caller-supplied D1 transitional channel
// (GenerateInputs.header_comments). It defaults to empty for the generic
// path; R0 characterization passes the legacy header comment so the baseline
// output stays byte-identical until R4b removes the field.
inline bool generate_unified_function(
    const abi::FunctionEntry& entry, std::span<const u8> code,
    const abi::FunctionTable& functions, LeafCodegenResult* out,
    Diagnostic* diagnostic, std::vector<out::CommentLine> header_comments = {}) {
    FunctionAnalysis analysis;
    if (!analyze_entry(entry, code, &analysis, diagnostic)) {
        return false;
    }
    CallResolutionConstraints constraints;  // generic: no T0 switches
    CallResolutionInputs resolution_inputs{entry, analysis, functions};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    if (!resolve_call_plans(resolution_inputs, constraints, &plans,
                            &resolution_error)) {
        return detail::fail_resolution(entry, resolution_error, diagnostic);
    }
    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plans.data(), plans.size());
    inputs.header_comments = std::move(header_comments);
    // inputs.validation stays default (generate_function merges the generic
    // whole-function/return-defs/allowed-live-in rules).
    return generate_function(entry, analysis, inputs, out, diagnostic);
}

}  // namespace age::engine::codegen::unified_test
