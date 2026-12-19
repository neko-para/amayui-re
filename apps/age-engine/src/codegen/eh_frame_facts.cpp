// Module 03 M1b / R2 S2c: standard C++ EH-frame AbiFacts adapter
// (AbiFactsScope::EhFrameCfgFacts).
//
// This file is a thin compatibility adapter over the single unified
// analyze_function. It does not decode, classify, build a CFG, recognize a
// frame, or run a dataflow of its own:
//   1. EH-only parameter checks (null output / zero function EA);
//   2. forward EhFrameFactsInputs windows to FunctionAnalysisOptions;
//   3. call the one analyze_function (EH/standard structure + the single
//      classifier/dataflow, including the S2b EH/GS/node model);
//   4. enforce the legacy EH-only provenance (a standard C++ EH frame
//      prologue is required; ordinary EBP frames stay rejected here until S4);
//   5. map a failure diagnostic's form to the legacy eh_facts_* names;
//   6. project AbiFacts through abi_facts_from_analysis and stamp the legacy
//      scope. Success leaves *diagnostic untouched; failure leaves *out
//      untouched.
//
// No scope/EA/name dispatch selects behavior: the frame shape is chosen by
// the unified analyzer from instruction order/form. EhFrameFactsInputs and
// AbiFactsScope::EhFrameCfgFacts are compatibility types kept until S4.
#include "codegen/abi_facts.h"

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "codegen/analysis_projection.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x",
                  static_cast<unsigned>(ea));
    return buffer;
}

Diagnostic make_fn_diagnostic(const char* code, const char* form,
                              std::string reason, guest_ea fn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.form = form;
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

bool fail_fn(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

// Legacy adapter form mapping (design-03-s2-impl §2.4): only the diagnostic
// form is renamed; code/fn_ea/insn_ea/reason/phase/severity/mnemonic stay as
// produced by the unified analyzer.
void map_eh_diagnostic_form(Diagnostic* diagnostic) {
    if (diagnostic == nullptr || !diagnostic->form.has_value()) {
        return;
    }
    const std::string_view form = *diagnostic->form;
    if (form == "gen_instruction") {
        diagnostic->form = "eh_facts_instruction";
    } else if (form == "gen_branch_target") {
        diagnostic->form = "eh_facts_branch_target";
    } else if (form == "gen_branch_fallthrough") {
        diagnostic->form = "eh_facts_branch_fallthrough";
    } else if (form == "gen_terminator") {
        diagnostic->form = "eh_facts_terminator";
    } else if (form == "gen_unreachable") {
        diagnostic->form = "eh_facts_unreachable";
    } else if (form == "gen_function_range") {
        diagnostic->form = "eh_facts_windows";
    } else if (form == "frame_prologue") {
        diagnostic->form = "eh_frame_prologue";
    } else if (form == "frame_epilogue") {
        diagnostic->form = "eh_frame_epilogue";
    }
}

// Mirror the legacy EH prologue-prefix check over the unified analyzer's
// already-classified effects (no re-decode). Returns the first instruction
// index that does not match the strict standard C++ EH prefix
// (push ebp; mov ebp,esp; push -1; push imm; mov r,fs:[0]; push r), or nullopt
// when the prefix matches or the function is too short for the legacy
// function-level failure.
std::optional<std::size_t> first_eh_prefix_mismatch(
    const FunctionAnalysis& analysis) {
    const std::vector<ValidatedInsn>& insns = analysis.insns;
    if (insns.size() < 6) {
        return std::nullopt;
    }
    const auto is_frame_reg = [](Gpr32 reg) {
        return reg == Gpr32::Ebp || reg == Gpr32::Esp;
    };
    const InsnEffects& e0 = insns[0];
    if (!(e0.is_push && e0.push_reg && e0.push_reg_index == Gpr32::Ebp)) {
        return 0;
    }
    if (!insns[1].is_mov_ebp_esp) {
        return 1;
    }
    const InsnEffects& e2 = insns[2];
    if (!(e2.is_push && e2.push_imm && e2.push_imm_value == 0xFFFFFFFFu)) {
        return 2;
    }
    const InsnEffects& e3 = insns[3];
    if (!(e3.is_push && e3.push_imm)) {
        return 3;
    }
    const InsnEffects& e4 = insns[4];
    if (!(e4.is_fs0 && e4.fs0_read) || is_frame_reg(e4.fs0_reg)) {
        return 4;
    }
    const InsnEffects& e5 = insns[5];
    if (!(e5.is_push && e5.push_reg && e5.push_reg_index == e4.fs0_reg)) {
        return 5;
    }
    return std::nullopt;
}

}  // namespace

bool analyze_eh_frame_facts(std::span<const u8> code, guest_ea function_ea,
                            const EhFrameFactsInputs& inputs, AbiFacts* out,
                            Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail_fn(
            diagnostic,
            make_fn_diagnostic(
                kDiagCodeFormUnsupported, "eh_facts_output",
                "analyze_eh_frame_facts requires a non-null output pointer",
                function_ea));
    }
    if (function_ea == 0) {
        return fail_fn(
            diagnostic,
            make_fn_diagnostic(
                kDiagCodeFormUnsupported, "function_ea",
                "analyze_eh_frame_facts requires a non-zero function EA; 0 is "
                "the reserved null guest_fn32",
                function_ea));
    }

    // Windows are forwarded verbatim; the unified analyzer owns window
    // validation/normalization. On failure it leaves *out untouched.
    FunctionAnalysisOptions options;
    options.normal_ranges = inputs.normal_code_windows;
    options.non_normal_ranges = inputs.non_normal_ranges;
    FunctionAnalysis analysis;
    if (!analyze_function(code, function_ea, options, &analysis, diagnostic)) {
        map_eh_diagnostic_form(diagnostic);
        return false;
    }

    // Legacy EH-only provenance: the unified analyzer accepts both standard
    // EBP and EH frames; the EH adapter accepts only the latter until S4.
    if (!analysis.facts.eh_region.has_eh_frame_prologue) {
        Diagnostic failure;
        failure.schema_version = 1;
        failure.phase = "analyze";
        failure.code = kDiagCodeFormUnsupported;
        failure.severity = "error";
        failure.fn_ea = function_ea;
        failure.form = "eh_frame_prologue";
        const std::optional<std::size_t> mismatch =
            first_eh_prefix_mismatch(analysis);
        if (mismatch.has_value() && *mismatch < analysis.insns.size()) {
            const ValidatedInsn& insn = analysis.insns[*mismatch];
            failure.insn_ea = insn.insn.ea;
            if (!insn.insn.mnemonic.empty()) {
                failure.mnemonic = insn.insn.mnemonic;
            }
            failure.reason =
                "[" + format_ea(insn.insn.ea) +
                "] the EH-frame scope requires the standard C++ EH frame "
                "prologue";
        } else {
            failure.reason =
                "the EH-frame scope requires the standard C++ EH frame "
                "prologue";
        }
        if (diagnostic != nullptr) {
            *diagnostic = std::move(failure);
        }
        return false;
    }

    AbiFacts result = abi_facts_from_analysis(analysis);
    result.scope = AbiFactsScope::EhFrameCfgFacts;
    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen
