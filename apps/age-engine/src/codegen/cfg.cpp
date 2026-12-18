// Common basic-block CFG builder shared by the probe-only CFG scopes.
//
// Scope-neutral: the caller supplies the semantic closed-table classifier.
// The structural rules here are identical for every caller: direct branch
// targets must be inside the function and on instruction boundaries, leaders
// are entry/targets/post-transfer instructions, every non-return block has
// explicit successors, and every block must be reachable from entry.
#include "codegen/cfg.h"

#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/decode.h"

namespace age::engine::codegen {
namespace {

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

Diagnostic make_diagnostic(std::string phase, std::string code,
                           std::string form, std::string reason,
                           guest_ea fn_ea,
                           std::optional<guest_ea> insn_ea = std::nullopt,
                           std::optional<std::string> mnemonic = std::nullopt) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = std::move(phase);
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

bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

std::optional<std::size_t> instruction_index_for_ea(
    const std::vector<CfgInsn>& insns, guest_ea ea) {
    for (std::size_t i = 0; i < insns.size(); ++i) {
        if (insns[i].insn.ea == ea) {
            return i;
        }
    }
    return std::nullopt;
}

bool is_ret_structure(const InsnFacts& facts) {
    return facts.structure == StructuralKind::Ret ||
           facts.structure == StructuralKind::RetImm;
}

std::optional<std::string> mnemonic_of(const DecodedInsn& insn) {
    return insn.mnemonic.empty()
               ? std::nullopt
               : std::optional<std::string>(insn.mnemonic);
}

}  // namespace

bool build_cfg(std::span<const u8> code, guest_ea function_ea,
               CfgInsnClassifier classify, const CfgDiagnosticForms& forms,
               Cfg* out, Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "cfg_result",
                                    "build_cfg requires a non-null output "
                                    "pointer",
                                    function_ea));
    }
    if (function_ea == 0) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "function_ea",
                                    "CFG requires a non-zero function EA; 0 "
                                    "is the reserved null guest_fn32",
                                    function_ea));
    }
    if (code.empty()) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeDecodeError, "decode_error",
                            "empty guest code range produced no instruction",
                            function_ea, function_ea));
    }
    if (classify == nullptr) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "cfg_classifier",
                                    "build_cfg requires an instruction "
                                    "classifier callback",
                                    function_ea));
    }

    Cfg result;
    std::size_t offset = 0;
    while (offset < code.size()) {
        const guest_ea insn_ea =
            function_ea + static_cast<guest_ea>(offset);
        DecodeResult decoded = decode_instruction(code.subspan(offset), insn_ea);
        if (!decoded.ok()) {
            Diagnostic diagnostic_value =
                diagnostic_from_decode_error(*decoded.error, {}, function_ea);
            diagnostic_value.phase = "analyze";
            return fail(diagnostic, std::move(diagnostic_value));
        }
        const DecodedInsn& insn = decoded.insn.value();
        if (insn.length == 0 || insn.length > code.size() - offset) {
            return fail(diagnostic,
                        make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                        forms.instruction,
                                        "decoder returned an invalid "
                                        "instruction length",
                                        function_ea, insn.ea,
                                        mnemonic_of(insn)));
        }
        ClassifyResult classified = classify(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        CfgInsn entry;
        entry.insn = insn;
        entry.facts = *classified.facts;
        result.insns.push_back(std::move(entry));
        offset += insn.length;
    }

    // Validate every branch target before splitting blocks.
    for (const CfgInsn& entry : result.insns) {
        const DecodedInsn& insn = entry.insn;
        if (insn.op != Op::Jmp && insn.op != Op::Jcc) {
            continue;
        }
        const guest_ea target = insn.branch_target.value_or(0);
        const guest_ea end =
            function_ea + static_cast<guest_ea>(code.size());
        if (target < function_ea || target >= end) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                forms.branch_target,
                                "branch target " + format_ea(target) +
                                    " is outside the function body [" +
                                    format_ea(function_ea) + ", " +
                                    format_ea(end) + ")",
                                function_ea, insn.ea, mnemonic_of(insn)));
        }
        if (!instruction_index_for_ea(result.insns, target).has_value()) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                forms.branch_target,
                                "branch target " + format_ea(target) +
                                    " is not an instruction boundary",
                                function_ea, insn.ea, mnemonic_of(insn)));
        }
    }

    // Leaders: entry, every branch target, and every instruction after a
    // control-transfer instruction.
    std::vector<bool> leader(result.insns.size(), false);
    leader[0] = true;
    for (std::size_t i = 0; i < result.insns.size(); ++i) {
        const DecodedInsn& insn = result.insns[i].insn;
        if (insn.op == Op::Jmp || insn.op == Op::Jcc) {
            const guest_ea target = insn.branch_target.value_or(0);
            const std::optional<std::size_t> target_index =
                instruction_index_for_ea(result.insns, target);
            if (!target_index.has_value()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    forms.branch_target,
                                    "branch target disappeared while building "
                                    "the CFG",
                                    function_ea, insn.ea));
            }
            leader[*target_index] = true;
        }
        if ((insn.op == Op::Jmp || insn.op == Op::Jcc || insn.op == Op::Ret ||
             is_ret_structure(result.insns[i].facts)) &&
            i + 1 < result.insns.size()) {
            leader[i + 1] = true;
        }
    }

    std::vector<std::size_t> leader_indices;
    for (std::size_t i = 0; i < result.insns.size(); ++i) {
        if (leader[i]) {
            leader_indices.push_back(i);
        }
    }
    for (std::size_t li = 0; li < leader_indices.size(); ++li) {
        CfgBlock block;
        const std::size_t begin_index = leader_indices[li];
        const std::size_t end_index =
            (li + 1 < leader_indices.size()) ? leader_indices[li + 1]
                                             : result.insns.size();
        block.begin = result.insns[begin_index].insn.ea;
        for (std::size_t i = begin_index; i < end_index; ++i) {
            block.insn_indices.push_back(i);
        }
        const DecodedInsn& last = result.insns[end_index - 1].insn;
        block.end =
            last.ea + static_cast<guest_ea>(last.length);
        result.blocks.push_back(std::move(block));
    }

    auto block_index_for_ea = [&result](guest_ea ea) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < result.blocks.size(); ++i) {
            if (result.blocks[i].begin == ea) {
                return i;
            }
        }
        return std::nullopt;
    };

    for (std::size_t bi = 0; bi < result.blocks.size(); ++bi) {
        CfgBlock& block = result.blocks[bi];
        const DecodedInsn& last =
            result.insns[block.insn_indices.back()].insn;
        if (last.op == Op::Ret ||
            is_ret_structure(result.insns[block.insn_indices.back()].facts)) {
            // Return has no successors.
            continue;
        }
        if (last.op == Op::Jmp) {
            const std::optional<std::size_t> target =
                block_index_for_ea(last.branch_target.value_or(0));
            if (!target.has_value()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    forms.branch_target,
                                    "jmp target did not map to a CFG block",
                                    function_ea, last.ea));
            }
            block.successors.push_back(*target);
            continue;
        }
        if (last.op == Op::Jcc) {
            const std::optional<std::size_t> target =
                block_index_for_ea(last.branch_target.value_or(0));
            if (!target.has_value()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    forms.branch_target,
                                    "jcc target did not map to a CFG block",
                                    function_ea, last.ea));
            }
            block.successors.push_back(*target);
            if (bi + 1 >= result.blocks.size()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    forms.branch_fallthrough,
                                    "jcc at the end of the code range has no "
                                    "fallthrough block",
                                    function_ea, last.ea));
            }
            block.successors.push_back(bi + 1);
            continue;
        }
        // A block can also end because a branch target splits straight-line
        // code; its fallthrough is the next block.
        if (bi + 1 >= result.blocks.size()) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                forms.terminator,
                                "code range does not end in a control transfer",
                                function_ea, last.ea));
        }
        block.successors.push_back(bi + 1);
    }

    // Every block must be reachable from entry; unreachable code/padding is
    // outside the closed scope (never silently skipped).
    std::vector<bool> reachable(result.blocks.size(), false);
    std::vector<std::size_t> worklist{0};
    reachable[0] = true;
    while (!worklist.empty()) {
        const std::size_t bi = worklist.back();
        worklist.pop_back();
        for (std::size_t successor : result.blocks[bi].successors) {
            if (!reachable[successor]) {
                reachable[successor] = true;
                worklist.push_back(successor);
            }
        }
    }
    for (std::size_t bi = 0; bi < result.blocks.size(); ++bi) {
        if (!reachable[bi]) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                forms.unreachable,
                                "unreachable basic block at " +
                                    format_ea(result.blocks[bi].begin),
                                function_ea, result.blocks[bi].begin));
        }
    }

    result.entry_block = 0;
    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen
