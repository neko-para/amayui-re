// Probe-only V2 single-ECX frameless CFG: builder and AbiFacts analysis.
//
// This is a distinct closed scope; V1/V2/V3 classification, facts and codegen
// are unchanged. It reuses the generic V3Cfg containers but not V3's EBP
// frame, three stack arguments, two returns or ESI/EDI assumptions. See
// classify.h / abi_facts.h for the exact closed table. This probe-only scope is
// the single Register ECX parameter equivalence class: a single-argument
// fastcall and a zero-stack thiscall are behavior-equivalent and are not
// distinguished; no general fastcall/call-site/method-slot classification is
// implemented (the corpus 0x4DCD50 two-register special case is out of scope).
#include "codegen/v2_fastcall_cfg.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/abi_facts.h"
#include "codegen/classify.h"
#include "codegen/decode.h"

namespace age::engine::codegen {
namespace {

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(ea));
    return buffer;
}

inline constexpr const char* kCodeUndefValueUse = "gen.undef_value_use";
inline constexpr const char* kCodeLayoutMismatch = "gen.layout_mismatch";

const char* gpr32_name(u8 index) {
    static constexpr const char* kNames[8] = {
        "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI",
    };
    return index < 8 ? kNames[index] : "?";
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

std::string form_summary(const DecodedInsn& insn) {
    return insn.mnemonic.empty() ? std::string("form") : insn.mnemonic;
}

std::optional<std::size_t> instruction_index_for_ea(
    const std::vector<V3CfgInsn>& insns, guest_ea ea) {
    for (std::size_t i = 0; i < insns.size(); ++i) {
        if (insns[i].insn.ea == ea) {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<abi::Reg> abi_reg_for_gpr32(u8 index) {
    switch (index) {
        case static_cast<u8>(Gpr32::Eax): return abi::Reg::EAX;
        case static_cast<u8>(Gpr32::Ecx): return abi::Reg::ECX;
        case static_cast<u8>(Gpr32::Edx): return abi::Reg::EDX;
        case static_cast<u8>(Gpr32::Ebx): return abi::Reg::EBX;
        case static_cast<u8>(Gpr32::Esi): return abi::Reg::ESI;
        case static_cast<u8>(Gpr32::Edi): return abi::Reg::EDI;
        default: return std::nullopt;
    }
}

bool is_fastcall_writable_gpr32(const Operand& operand, u8* index) {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 || operand.width_bits != 32 ||
        operand.reg.index >= 8) {
        return false;
    }
    if (operand.reg.index != static_cast<u8>(Gpr32::Eax) &&
        operand.reg.index != static_cast<u8>(Gpr32::Ecx) &&
        operand.reg.index != static_cast<u8>(Gpr32::Edx)) {
        return false;
    }
    if (index != nullptr) {
        *index = operand.reg.index;
    }
    return true;
}

}  // namespace

bool build_v2_fastcall_cfg(std::span<const u8> code, guest_ea function_ea,
                           V3Cfg* out, Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v2_fastcall_cfg_result",
                                    "build_v2_fastcall_cfg requires a non-null "
                                    "output pointer",
                                    function_ea));
    }
    if (function_ea == 0) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "function_ea",
                                    "V2 fastcall CFG requires a non-zero "
                                    "function EA; 0 is the reserved null "
                                    "guest_fn32",
                                    function_ea));
    }
    if (code.empty()) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeDecodeError, "decode_error",
                            "empty guest code range produced no instruction",
                            function_ea, function_ea));
    }

    V3Cfg result;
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
                                        "v2_fastcall_cfg_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        function_ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }
        ClassifyResult classified =
            classify_v2_fastcall(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        V3CfgInsn entry;
        entry.insn = insn;
        entry.facts = *classified.facts;
        result.insns.push_back(std::move(entry));
        offset += insn.length;
    }

    for (const V3CfgInsn& entry : result.insns) {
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
                                "v2_fastcall_branch_target",
                                "branch target " + format_ea(target) +
                                    " is outside the function body [" +
                                    format_ea(function_ea) + ", " +
                                    format_ea(end) + ")",
                                function_ea, insn.ea,
                                insn.mnemonic.empty()
                                    ? std::nullopt
                                    : std::optional<std::string>(
                                          insn.mnemonic)));
        }
        if (!instruction_index_for_ea(result.insns, target).has_value()) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                "v2_fastcall_branch_target",
                                "branch target " + format_ea(target) +
                                    " is not an instruction boundary",
                                function_ea, insn.ea,
                                insn.mnemonic.empty()
                                    ? std::nullopt
                                    : std::optional<std::string>(
                                          insn.mnemonic)));
        }
    }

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
                                    "v2_fastcall_branch_target",
                                    "branch target disappeared while building "
                                    "the CFG",
                                    function_ea, insn.ea));
            }
            leader[*target_index] = true;
        }
        if ((insn.op == Op::Jmp || insn.op == Op::Jcc || insn.op == Op::Ret ||
             result.insns[i].facts.structure == StructuralKind::Ret ||
             result.insns[i].facts.structure == StructuralKind::RetImm) &&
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
        V3CfgBlock block;
        const std::size_t begin_index = leader_indices[li];
        const std::size_t end_index =
            (li + 1 < leader_indices.size()) ? leader_indices[li + 1]
                                             : result.insns.size();
        block.begin = result.insns[begin_index].insn.ea;
        for (std::size_t i = begin_index; i < end_index; ++i) {
            block.insn_indices.push_back(i);
        }
        const DecodedInsn& last = result.insns[end_index - 1].insn;
        block.end = last.ea + static_cast<guest_ea>(last.length);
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
        V3CfgBlock& block = result.blocks[bi];
        const DecodedInsn& last =
            result.insns[block.insn_indices.back()].insn;
        if (last.op == Op::Ret ||
            result.insns[block.insn_indices.back()].facts.structure ==
                StructuralKind::Ret ||
            result.insns[block.insn_indices.back()].facts.structure ==
                StructuralKind::RetImm) {
            continue;
        }
        if (last.op == Op::Jmp) {
            const std::optional<std::size_t> target =
                block_index_for_ea(last.branch_target.value_or(0));
            if (!target.has_value()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v2_fastcall_branch_target",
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
                                    "v2_fastcall_branch_target",
                                    "jcc target did not map to a CFG block",
                                    function_ea, last.ea));
            }
            block.successors.push_back(*target);
            if (bi + 1 >= result.blocks.size()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v2_fastcall_branch_fallthrough",
                                    "jcc at the end of the code range has no "
                                    "fallthrough block",
                                    function_ea, last.ea));
            }
            block.successors.push_back(bi + 1);
            continue;
        }
        if (bi + 1 >= result.blocks.size()) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                "v2_fastcall_cfg_terminator",
                                "code range does not end in a control transfer",
                                function_ea, last.ea));
        }
        block.successors.push_back(bi + 1);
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
    for (std::size_t bi = 0; bi < result.blocks.size(); ++bi) {
        if (!reachable[bi]) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                "v2_fastcall_cfg_unreachable",
                                "unreachable basic block at " +
                                    format_ea(result.blocks[bi].begin),
                                function_ea, result.blocks[bi].begin));
        }
    }

    result.entry_block = 0;
    *out = std::move(result);
    return true;
}

bool analyze_v2_fastcall_facts(std::span<const u8> code, guest_ea code_base,
                               guest_ea function_ea, AbiFacts* out,
                               Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported,
                            "facts_result",
                            "analyze_v2_fastcall_facts requires a non-null "
                            "output pointer",
                            function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kCodeLayoutMismatch, "function_ea",
                            "V2 fastcall facts require a non-zero function EA; "
                            "0 is the reserved null guest_fn32",
                            function_ea));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kCodeLayoutMismatch, "code_base",
                            "V2 fastcall facts require code_base == "
                            "function_ea; code_base=" + format_ea(code_base) +
                                " function_ea=" + format_ea(function_ea),
                            function_ea));
    }

    V3Cfg cfg;
    if (!build_v2_fastcall_cfg(code, function_ea, &cfg, diagnostic)) {
        return false;
    }

    auto make_at = [&](const V3CfgInsn& entry, const char* code_name,
                       std::string form, std::string reason) {
        return make_diagnostic(
            "analyze", code_name, std::move(form), std::move(reason),
            function_ea, entry.insn.ea,
            entry.insn.mnemonic.empty()
                ? std::nullopt
                : std::optional<std::string>(entry.insn.mnemonic));
    };

    struct State {
        std::array<u8, 8> written{};
        FlagsMask flags_defined = 0;
    };

    auto same_state = [](const State& a, const State& b) {
        return a.written == b.written && a.flags_defined == b.flags_defined;
    };
    auto meet_state = [](const State& a, const State& b) {
        State merged;
        for (std::size_t i = 0; i < 8; ++i) {
            merged.written[i] = static_cast<u8>(a.written[i] && b.written[i]);
        }
        merged.flags_defined = a.flags_defined & b.flags_defined;
        return merged;
    };

    const FlagsMask kConditionFlags = kFlagCf | kFlagZf;

    auto process_block = [&](const V3CfgBlock& block, State state,
                             std::array<bool, 8>* live_in,
                             Diagnostic* error) -> std::optional<State> {
        auto fail_at = [&](const V3CfgInsn& entry, const char* code_name,
                           std::string reason) {
            if (error != nullptr) {
                *error = make_at(entry, code_name, form_summary(entry.insn),
                                 std::move(reason));
            }
            return false;
        };
        auto fail_state = [&](const V3CfgInsn& entry, const char* code_name,
                              std::string reason) -> std::optional<State> {
            fail_at(entry, code_name, std::move(reason));
            return std::nullopt;
        };
        auto read_gpr = [&](const V3CfgInsn& entry, u8 index) {
            if (index >= 8) {
                return fail_at(entry, kDiagCodeFormUnsupported,
                               "V2 fastcall GPR index is invalid");
            }
            if (state.written[index] == 0 && live_in != nullptr) {
                (*live_in)[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](const V3CfgInsn& entry, u8 index) {
            if (index >= 8) {
                return fail_at(entry, kDiagCodeFormUnsupported,
                               "V2 fastcall GPR index is invalid");
            }
            state.written[index] = 1;
            return true;
        };
        auto read_source = [&](const V3CfgInsn& entry, const Operand& src) {
            if (src.kind == OperandKind::Reg) {
                return read_gpr(entry, src.reg.index);
            }
            if (src.kind == OperandKind::Imm) {
                return true;
            }
            return fail_at(entry, kDiagCodeFormUnsupported,
                           "source operand is not a closed V2 fastcall value "
                           "source");
        };

        for (std::size_t idx : block.insn_indices) {
            const V3CfgInsn& entry = cfg.insns[idx];
            const DecodedInsn& insn = entry.insn;
            const InsnFacts& facts = entry.facts;

            if (facts.role == InsnRole::Structural) {
                if (facts.structure == StructuralKind::Ret ||
                    facts.structure == StructuralKind::RetImm) {
                    if (state.written[static_cast<u8>(Gpr32::Eax)] == 0) {
                        return fail_state(entry, kCodeUndefValueUse,
                                          "ret is reached without a defined EAX "
                                          "value");
                    }
                    continue;
                }
                return fail_state(entry, kDiagCodeFormUnsupported,
                                  "structural form is outside the frameless "
                                  "V2 fastcall table");
            }
            if (facts.role != InsnRole::Direct) {
                return fail_state(entry, kDiagCodeFormUnsupported,
                                  "instruction role is outside the V2 fastcall "
                                  "closed table");
            }

            if (insn.op == Op::Nop) {
                continue;
            }
            if (insn.op == Op::Mov) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_index = 0;
                if (!is_fastcall_writable_gpr32(dst, &dst_index)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                      "mov destination is not a V2 fastcall "
                                      "writable GPR");
                }
                if (!read_source(entry, src)) {
                    return std::nullopt;
                }
                if (!write_gpr(entry, dst_index)) {
                    return std::nullopt;
                }
                continue;
            }
            if (insn.op == Op::Xor) {
                const Operand& dst = insn.operands[0];
                u8 dst_index = 0;
                if (!is_fastcall_writable_gpr32(dst, &dst_index)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                      "xor destination is not a V2 fastcall "
                                      "writable GPR");
                }
                // Classifier accepts only the zeroing idiom xor r,r: neither
                // operand is read.
                if (!write_gpr(entry, dst_index)) {
                    return std::nullopt;
                }
                state.flags_defined |= facts.flags.written & kConditionFlags;
                continue;
            }
            if (insn.op == Op::Test) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                if (!read_gpr(entry, dst.reg.index) ||
                    !read_source(entry, src)) {
                    return std::nullopt;
                }
                state.flags_defined |= facts.flags.written & kConditionFlags;
                continue;
            }
            if (insn.op == Op::Inc) {
                const Operand& dst = insn.operands[0];
                u8 dst_index = 0;
                if (!is_fastcall_writable_gpr32(dst, &dst_index)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                      "inc destination is not a V2 fastcall "
                                      "writable GPR");
                }
                if (!read_gpr(entry, dst_index) ||
                    !write_gpr(entry, dst_index)) {
                    return std::nullopt;
                }
                // INC leaves CF unchanged; its written mask excludes CF so a
                // CF read after INC still requires an earlier CF definition,
                // while ZF (and the others) are must-defined.
                state.flags_defined |= facts.flags.written & kConditionFlags;
                continue;
            }
            if (insn.op == Op::And || insn.op == Op::Add) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_index = 0;
                if (!is_fastcall_writable_gpr32(dst, &dst_index)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                      "and/add destination is not a V2 "
                                      "fastcall writable GPR");
                }
                if (!read_gpr(entry, dst_index) ||
                    !read_source(entry, src) ||
                    !write_gpr(entry, dst_index)) {
                    return std::nullopt;
                }
                state.flags_defined |= facts.flags.written & kConditionFlags;
                continue;
            }
            if (insn.op == Op::Shr) {
                const Operand& dst = insn.operands[0];
                u8 dst_index = 0;
                if (!is_fastcall_writable_gpr32(dst, &dst_index)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                      "shr destination is not a V2 fastcall "
                                      "writable GPR");
                }
                const u32 count =
                    static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
                if (count == 0u) {
                    // A zero masked count leaves the register and flags
                    // unchanged (the instruction is an effective no-op). It
                    // still references the destination, so record a read-before-
                    // write live-in conservatively, but do not add a clobber.
                    if (!read_gpr(entry, dst_index)) {
                        return std::nullopt;
                    }
                    continue;
                }
                if (!read_gpr(entry, dst_index) ||
                    !write_gpr(entry, dst_index)) {
                    return std::nullopt;
                }
                state.flags_defined |= facts.flags.written & kConditionFlags;
                continue;
            }
            if (insn.op == Op::Jmp || insn.op == Op::Jcc) {
                if (insn.op == Op::Jcc) {
                    const FlagsMask required =
                        facts.flags.read & kConditionFlags;
                    if ((required & ~state.flags_defined) != 0) {
                        return fail_state(entry, kCodeUndefValueUse,
                                          "jcc condition reads a flag that is "
                                          "not must-defined on this path");
                    }
                }
                continue;
            }
            return fail_state(entry, kDiagCodeFormUnsupported,
                              "instruction form is outside the V2 fastcall "
                              "facts closed table");
        }
        return state;
    };

    std::vector<std::optional<State>> in_states(cfg.blocks.size());
    in_states[0] = State{};
    std::vector<std::size_t> worklist{0};
    std::vector<bool> queued(cfg.blocks.size(), false);
    queued[0] = true;
    std::size_t iterations = 0;
    while (!worklist.empty()) {
        if (++iterations > 100000) {
            return fail(diagnostic,
                        make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                        "v2_fastcall_cfg_dataflow",
                                        "V2 fastcall CFG dataflow did not "
                                        "converge",
                                        function_ea));
        }
        const std::size_t bi = worklist.back();
        worklist.pop_back();
        queued[bi] = false;
        Diagnostic error;
        std::optional<State> out_state =
            process_block(cfg.blocks[bi], *in_states[bi], nullptr, &error);
        if (!out_state.has_value()) {
            return fail(diagnostic, std::move(error));
        }
        for (std::size_t successor : cfg.blocks[bi].successors) {
            if (!in_states[successor].has_value()) {
                in_states[successor] = *out_state;
                if (!queued[successor]) {
                    queued[successor] = true;
                    worklist.push_back(successor);
                }
            } else {
                State merged = meet_state(*in_states[successor], *out_state);
                if (!same_state(merged, *in_states[successor])) {
                    in_states[successor] = std::move(merged);
                    if (!queued[successor]) {
                        queued[successor] = true;
                        worklist.push_back(successor);
                    }
                }
            }
        }
    }

    std::array<bool, 8> live_in{};
    for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
        if (!in_states[bi].has_value()) {
            return fail(diagnostic,
                        make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                        "v2_fastcall_cfg_state",
                                        "reachable block has no dataflow state "
                                        "at " +
                                            format_ea(cfg.blocks[bi].begin),
                                        function_ea, cfg.blocks[bi].begin));
        }
        Diagnostic error;
        std::optional<State> out_state = process_block(
            cfg.blocks[bi], *in_states[bi], &live_in, &error);
        if (!out_state.has_value()) {
            return fail(diagnostic, std::move(error));
        }
    }

    // Collect branch/CFG/flag/return facts and the may-write clobber set.
    AbiFacts result;
    result.scope = AbiFactsScope::V2FastcallLeaf;
    for (const V3CfgBlock& block : cfg.blocks) {
        CfgBlockFact block_fact;
        block_fact.begin = block.begin;
        block_fact.end = block.end;
        for (std::size_t successor : block.successors) {
            block_fact.successors.push_back(cfg.blocks[successor].begin);
        }
        result.cfg_blocks.push_back(std::move(block_fact));
    }
    std::array<bool, 8> may_writes{};
    for (const V3CfgInsn& entry : cfg.insns) {
        const DecodedInsn& insn = entry.insn;
        if (insn.op == Op::Jmp || insn.op == Op::Jcc) {
            BranchFact branch;
            branch.ea = insn.ea;
            branch.target = insn.branch_target.value_or(0);
            branch.conditional = insn.op == Op::Jcc;
            branch.condition = insn.cond;
            result.branches.push_back(branch);
            if (insn.op == Op::Jcc) {
                result.flags_read |= entry.facts.flags.read & kConditionFlags;
            }
        }
        result.flags_written |= entry.facts.flags.written & kConditionFlags;
        if (entry.facts.structure == StructuralKind::Ret ||
            entry.facts.structure == StructuralKind::RetImm) {
            NormalReturn normal_return;
            normal_return.ea = insn.ea;
            normal_return.ret_imm_bytes =
                entry.facts.structure == StructuralKind::RetImm
                    ? static_cast<u16>(insn.operands[0].imm & 0xFFFFu)
                    : 0;
            normal_return.tail_jump = false;
            result.normal_returns.push_back(normal_return);
            continue;
        }
        if (insn.op == Op::Mov || insn.op == Op::Xor || insn.op == Op::And ||
            insn.op == Op::Add || insn.op == Op::Inc ||
            (insn.op == Op::Shr &&
             (static_cast<u32>(insn.operands[1].imm) & 0x1Fu) != 0u)) {
            const Operand& dst = insn.operands[0];
            if (dst.kind == OperandKind::Reg && dst.reg.cls == RegClass::Gpr32 &&
                dst.reg.index < 8) {
                may_writes[dst.reg.index] = true;
            }
        }
    }

    if (result.normal_returns.size() != 1) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v2_fastcall_normal_returns",
                                    "V2 fastcall requires exactly one normal "
                                    "return; got " +
                                        std::to_string(
                                            result.normal_returns.size()),
                                    function_ea));
    }
    if (result.normal_returns[0].ret_imm_bytes != 0) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported,
                            "v2_fastcall_ret_imm",
                            "V2 fastcall requires a plain ret with ret_imm 0 at " +
                                format_ea(result.normal_returns[0].ea),
                            function_ea, result.normal_returns[0].ea));
    }

    for (u8 index = 0; index < 8; ++index) {
        const std::optional<abi::Reg> reg = abi_reg_for_gpr32(index);
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[index]) {
            result.entry_live_in.add(*reg);
        }
        if (may_writes[index]) {
            result.exit_writes.add(*reg);
        }
    }

    if (result.entry_live_in != abi::RegSet::of(abi::Reg::ECX)) {
        return fail(
            diagnostic,
            make_diagnostic(
                "analyze", kDiagCodeFormUnsupported,
                "v2_fastcall_entry_live_in",
                "V2 single-ECX requires ECX as the only GPR read before write "
                "(the single Register ECX parameter); any other entry live-in "
                "(including EBX/ESI/EDI) is rejected",
                function_ea));
    }
    if (!result.exit_writes.contains(abi::Reg::EAX)) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v2_fastcall_exit_writes",
                                    "V2 fastcall requires EAX to be written "
                                    "on a normal return path",
                                    function_ea));
    }

    result.stack_base_model = StackBaseModel::NoStackAccess;
    result.frame_unknown = false;
    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen
