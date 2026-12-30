// Common basic-block CFG builder used by the unified analysis path.
//
// Scope-neutral: the caller supplies the semantic closed-table classifier.
// The structural rules here are identical for every caller: direct branch
// targets must be inside the function and on instruction boundaries, leaders
// are entry/targets/post-transfer instructions, every non-return block has
// explicit successors, and every block must be reachable from entry.
#include "analysis/cfg.h"

#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "analysis/decode.h"
#include "analysis/emit_util.h"
#include "analysis/result.h"

namespace age::engine::codegen {
namespace {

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

bool validate_normal_ranges(std::span<const u8> code, guest_ea function_ea,
                            std::span<const abi::CodeRange> normal_ranges,
                            std::string* reason) {
    auto reject = [reason](std::string text) {
        if (reason != nullptr) {
            *reason = std::move(text);
        }
        return false;
    };
    if (normal_ranges.empty()) {
        return reject(
            "normal range list is empty; expected at least one NormalBody "
            "range");
    }
    const u64 expected_end =
        static_cast<u64>(function_ea) + static_cast<u64>(code.size());
    guest_ea previous_end = 0;
    for (std::size_t i = 0; i < normal_ranges.size(); ++i) {
        const abi::CodeRange& range = normal_ranges[i];
        if (range.role != abi::RangeRole::NormalBody) {
            return reject("normal range " + std::to_string(i) +
                          " is not NormalBody");
        }
        if (range.begin >= range.end) {
            return reject("normal range " + std::to_string(i) +
                          " is empty or reversed [" +
                          detail::format_ea(range.begin) + ", " +
                          detail::format_ea(range.end) + ")");
        }
        if (i == 0) {
            if (range.begin != function_ea) {
                return reject("first normal range begins at " +
                              detail::format_ea(range.begin) +
                              " but the function hull begins at " +
                              detail::format_ea(function_ea));
            }
        } else if (range.begin < previous_end) {
            return reject("normal ranges are not sorted and disjoint: range " +
                          std::to_string(i) + " begins at " +
                          detail::format_ea(range.begin) +
                          " before the previous end " +
                          detail::format_ea(previous_end));
        }
        previous_end = range.end;
    }
    const abi::CodeRange& last = normal_ranges.back();
    if (static_cast<u64>(last.end) != expected_end) {
        return reject("last normal range ends at " + detail::format_ea(last.end) +
                      " but the function hull ends at " +
                      std::to_string(expected_end));
    }
    if (reason != nullptr) {
        reason->clear();
    }
    return true;
}

bool build_cfg(std::span<const u8> code, guest_ea function_ea,
               std::span<const abi::CodeRange> normal_ranges,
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

    std::string range_reason;
    if (!validate_normal_ranges(code, function_ea, normal_ranges,
                                &range_reason)) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeLayoutMismatch,
                                    forms.range != nullptr ? forms.range
                                                           : "cfg_range",
                                    std::move(range_reason), function_ea));
    }

    Cfg result;
    // First instruction index (into result.insns) of each NormalBody range.
    std::vector<std::size_t> range_first_indices;
    range_first_indices.reserve(normal_ranges.size());
    for (const abi::CodeRange& range : normal_ranges) {
        const std::size_t begin_offset =
            static_cast<std::size_t>(range.begin - function_ea);
        const std::size_t end_offset =
            static_cast<std::size_t>(range.end - function_ea);
        range_first_indices.push_back(result.insns.size());
        std::size_t offset = begin_offset;
        while (offset < end_offset) {
            const guest_ea insn_ea =
                function_ea + static_cast<guest_ea>(offset);
            DecodeResult decoded = decode_instruction(
                code.subspan(offset, end_offset - offset), insn_ea);
            if (!decoded.ok()) {
                Diagnostic diagnostic_value =
                    diagnostic_from_decode_error(*decoded.error, {}, function_ea);
                diagnostic_value.phase = "analyze";
                return fail(diagnostic, std::move(diagnostic_value));
            }
            const DecodedInsn& insn = decoded.insn.value();
            if (insn.length == 0 || insn.length > end_offset - offset) {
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
            entry.effects = classified.effects;
            result.insns.push_back(std::move(entry));
            offset += insn.length;
        }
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
            if (insn.op == Op::Jmp) {
                // Direct tail jmp: the target is outside this function's
                // body and is recorded as a tail return. The function extent
                // owns the executable/target evidence.
                continue;
            }
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                forms.branch_target,
                                "branch target " + detail::format_ea(target) +
                                    " is outside the function body [" +
                                    detail::format_ea(function_ea) + ", " +
                                    detail::format_ea(end) + ")",
                                function_ea, insn.ea, mnemonic_of(insn)));
        }
        if (!instruction_index_for_ea(result.insns, target).has_value()) {
            bool inside_range = false;
            for (const abi::CodeRange& range : normal_ranges) {
                if (range.begin <= target && target < range.end) {
                    inside_range = true;
                    break;
                }
            }
            return fail(
                diagnostic,
                make_diagnostic(
                    "analyze", kDiagCodeFormUnsupported, forms.branch_target,
                    "branch target " + detail::format_ea(target) +
                        (inside_range
                             ? " is not an instruction boundary"
                             : " is in a gap outside all NormalBody ranges"),
                    function_ea, insn.ea, mnemonic_of(insn)));
        }
    }

    // Leaders: entry, every branch target, every instruction after a
    // control-transfer instruction, and the first instruction of every range
    // (so no block can cross a gap or a range boundary).
    std::vector<bool> leader(result.insns.size(), false);
    leader[0] = true;
    for (std::size_t first_index : range_first_indices) {
        if (first_index < leader.size()) {
            leader[first_index] = true;
        }
    }
    for (std::size_t i = 0; i < result.insns.size(); ++i) {
        const DecodedInsn& insn = result.insns[i].insn;
        if (insn.op == Op::Jmp || insn.op == Op::Jcc) {
            const guest_ea target = insn.branch_target.value_or(0);
            const guest_ea end =
                function_ea + static_cast<guest_ea>(code.size());
            const std::optional<std::size_t> target_index =
                instruction_index_for_ea(result.insns, target);
            if (!target_index.has_value()) {
                if (insn.op == Op::Jmp &&
                    (target < function_ea || target >= end)) {
                    continue;
                }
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
             insn.op == Op::Int3 ||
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
        if (last.op == Op::Int3 || last.flow == FlowClass::Trap) {
            // int3 is a noreturn terminal trap with no fallthrough.
            continue;
        }
        if (last.op == Op::Call) {
            const guest_ea next_ea =
                last.ea + static_cast<guest_ea>(last.length);
            if (bi + 1 >= result.blocks.size() ||
                result.blocks[bi + 1].begin != next_ea) {
                // WORKAROUND: the function extent ends the body at a call
                // followed by int3 padding (noreturn/tail call). Treat the
                // call as terminal instead of a missing fallthrough.
                continue;
            }
        }
        if (last.op == Op::Jmp) {
            const guest_ea target_ea = last.branch_target.value_or(0);
            const std::optional<std::size_t> target =
                block_index_for_ea(target_ea);
            if (!target.has_value()) {
                const guest_ea end =
                    function_ea + static_cast<guest_ea>(code.size());
                if (target_ea < function_ea || target_ea >= end) {
                    // Direct tail jmp: terminal block with no in-function
                    // successor.
                    continue;
                }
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
            const guest_ea next_ea =
                last.ea + static_cast<guest_ea>(last.length);
            if (bi + 1 >= result.blocks.size() ||
                result.blocks[bi + 1].begin != next_ea) {
                return fail(
                    diagnostic,
                    make_diagnostic(
                        "analyze", kDiagCodeFormUnsupported,
                        forms.branch_fallthrough,
                        "jcc fallthrough at " + detail::format_ea(last.ea) +
                            " does not continue at " + detail::format_ea(next_ea) +
                            (bi + 1 < result.blocks.size()
                                 ? " (next block begins at " +
                                       detail::format_ea(result.blocks[bi + 1].begin) +
                                       ")"
                                 : " (no next block)"),
                        function_ea, last.ea));
            }
            block.successors.push_back(bi + 1);
            continue;
        }
        // A block can also end because a branch target splits straight-line
        // code; its fallthrough is the next block only when the bytes are
        // contiguous (same range or adjacent ranges, never across a gap).
        const guest_ea next_ea =
            last.ea + static_cast<guest_ea>(last.length);
        if (bi + 1 >= result.blocks.size() ||
            result.blocks[bi + 1].begin != next_ea) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "analyze", kDiagCodeFormUnsupported, forms.terminator,
                    "code does not end in a control transfer and cannot fall "
                    "through at " + detail::format_ea(next_ea) +
                        (bi + 1 < result.blocks.size()
                             ? " (next block begins at " +
                                   detail::format_ea(result.blocks[bi + 1].begin) + ")"
                             : " (no next block)"),
                    function_ea, last.ea));
        }
        block.successors.push_back(bi + 1);
    }

    // Prune unreachable basic blocks (e.g., trailing alignment padding after
    // ret/jmp) and compact block indices in successors.
    if (result.blocks.empty()) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    forms.unreachable,
                                    "entry basic block is empty",
                                    function_ea, function_ea));
    }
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
    std::vector<std::size_t> remap(result.blocks.size(), result.blocks.size());
    std::vector<CfgBlock> kept;
    kept.reserve(result.blocks.size());
    for (std::size_t bi = 0; bi < result.blocks.size(); ++bi) {
        if (!reachable[bi]) {
            continue;
        }
        remap[bi] = kept.size();
        kept.push_back(std::move(result.blocks[bi]));
    }
    for (CfgBlock& block : kept) {
        for (std::size_t& successor : block.successors) {
            successor = remap[successor];
        }
    }
    result.blocks = std::move(kept);
    result.entry_block = remap[0];
    *out = std::move(result);
    return true;
}

bool build_cfg(std::span<const u8> code, guest_ea function_ea,
               CfgInsnClassifier classify, const CfgDiagnosticForms& forms,
               Cfg* out, Diagnostic* diagnostic) {
    const abi::CodeRange range{
        function_ea,
        static_cast<guest_ea>(function_ea +
                              static_cast<guest_ea>(code.size())),
        0, abi::RangeRole::NormalBody};
    return build_cfg(code, function_ea,
                     std::span<const abi::CodeRange>(&range, 1), classify,
                     forms, out, diagnostic);
}

}  // namespace age::engine::codegen
