// Probe-only V2 single-ECX frameless CFG: CFG wrapper and AbiFacts analysis.
//
// This is a distinct closed scope; V1/V2/V3 classification, facts and codegen
// are unchanged. Its structural CFG containers/builder are the shared
// Cfg/CfgInsn/CfgBlock/build_cfg in codegen/cfg.h; this scope supplies only its
// own single-ECX classifier callback and legacy diagnostic form names. It has
// no V3 EBP frame, three stack arguments, two returns or ESI/EDI assumptions.
// See classify.h / abi_facts.h for the exact closed table. This probe-only
// scope is the single Register ECX parameter equivalence class: a
// single-argument fastcall and a zero-stack thiscall are behavior-equivalent
// and are not distinguished; no general fastcall/call-site/method-slot
// classification is implemented (the corpus 0x4DCD50 two-register special case
// is out of scope).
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
#include "codegen/validator.h"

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
                           Cfg* out, Diagnostic* diagnostic) {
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
    static constexpr CfgDiagnosticForms kForms{
        "v2_fastcall_cfg_instruction", "v2_fastcall_branch_target",
        "v2_fastcall_branch_fallthrough", "v2_fastcall_cfg_terminator",
        "v2_fastcall_cfg_unreachable"};
    return build_cfg(code, function_ea, &classify_v2_fastcall, kForms, out,
                     diagnostic);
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

    Cfg cfg;
    if (!build_v2_fastcall_cfg(code, function_ea, &cfg, diagnostic)) {
        return false;
    }

    auto make_at = [&](const CfgInsn& entry, const char* code_name,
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

    auto process_block = [&](const CfgBlock& block, State state,
                             std::array<bool, 8>* live_in,
                             Diagnostic* error) -> std::optional<State> {
        auto fail_at = [&](const CfgInsn& entry, const char* code_name,
                           std::string reason) {
            if (error != nullptr) {
                *error = make_at(entry, code_name, form_summary(entry.insn),
                                 std::move(reason));
            }
            return false;
        };
        auto fail_state = [&](const CfgInsn& entry, const char* code_name,
                              std::string reason) -> std::optional<State> {
            fail_at(entry, code_name, std::move(reason));
            return std::nullopt;
        };
        auto read_gpr = [&](const CfgInsn& entry, u8 index) {
            if (index >= 8) {
                return fail_at(entry, kDiagCodeFormUnsupported,
                               "V2 fastcall GPR index is invalid");
            }
            if (state.written[index] == 0 && live_in != nullptr) {
                (*live_in)[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](const CfgInsn& entry, u8 index) {
            if (index >= 8) {
                return fail_at(entry, kDiagCodeFormUnsupported,
                               "V2 fastcall GPR index is invalid");
            }
            state.written[index] = 1;
            return true;
        };
        auto read_source = [&](const CfgInsn& entry, const Operand& src) {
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
            const CfgInsn& entry = cfg.insns[idx];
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
    for (const CfgBlock& block : cfg.blocks) {
        CfgBlockFact block_fact;
        block_fact.begin = block.begin;
        block_fact.end = block.end;
        for (std::size_t successor : block.successors) {
            block_fact.successors.push_back(cfg.blocks[successor].begin);
        }
        result.cfg_blocks.push_back(std::move(block_fact));
    }
    std::array<bool, 8> may_writes{};
    for (const CfgInsn& entry : cfg.insns) {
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
    result.normal_returns = collect_normal_returns(cfg);

    WholeFunctionConstraints return_constraints;
    return_constraints.normal_return_count = 1;
    return_constraints.require_plain_returns = true;
    WholeFunctionViolation return_violation;
    if (!validate_whole_function(result, nullptr, return_constraints,
                                 &return_violation)) {
        if (return_violation.kind ==
            WholeFunctionViolationKind::kNormalReturnCount) {
            return fail(
                diagnostic,
                make_diagnostic(
                    "analyze", kDiagCodeFormUnsupported,
                    "v2_fastcall_normal_returns",
                    "V2 fastcall requires exactly one normal return; got " +
                        std::to_string(return_violation.normal_return_count),
                    function_ea));
        }
        return fail(
            diagnostic,
            make_diagnostic(
                "analyze", kDiagCodeFormUnsupported, "v2_fastcall_ret_imm",
                "V2 fastcall requires a plain ret with ret_imm 0 at " +
                    format_ea(return_violation.ret_ea),
                function_ea, return_violation.ret_ea));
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

    WholeFunctionConstraints whole_constraints;
    whole_constraints.entry_live_in = abi::RegSet::of(abi::Reg::ECX);
    whole_constraints.require_exit_writes_contain_eax = true;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(result, nullptr, whole_constraints,
                                 &whole_violation)) {
        if (whole_violation.kind == WholeFunctionViolationKind::kEntryLiveIn) {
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
