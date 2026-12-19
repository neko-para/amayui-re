// Module 03 R2 S1b: shared generation-input validation over canonical analysis
// facts.
#include "codegen/generation_validation.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>

#include "codegen/ir.h"

namespace age::engine::codegen {
namespace {

constexpr const char* kGenerationUndefValueUse = "gen.undef_value_use";
constexpr FlagsMask kGenerationTrackedFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

std::string hex_u32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x",
                  static_cast<unsigned>(value));
    return buffer;
}

const char* reg_name(abi::Reg reg) {
    switch (reg) {
        case abi::Reg::EAX: return "EAX";
        case abi::Reg::ECX: return "ECX";
        case abi::Reg::EDX: return "EDX";
        case abi::Reg::EBX: return "EBX";
        case abi::Reg::ESP: return "ESP";
        case abi::Reg::EBP: return "EBP";
        case abi::Reg::ESI: return "ESI";
        case abi::Reg::EDI: return "EDI";
        case abi::Reg::ST0: return "ST0";
        case abi::Reg::XMM0: return "XMM0";
        case abi::Reg::NONE: return "NONE";
    }
    return "?";
}

abi::RegSet merge_reg_sets(const abi::RegSet& a, const abi::RegSet& b) {
    abi::RegSet out;
    for (u8 i = 0; i < static_cast<u8>(abi::Reg::NONE); ++i) {
        const abi::Reg reg = static_cast<abi::Reg>(i);
        if (a.contains(reg) || b.contains(reg)) {
            out.add(reg);
        }
    }
    return out;
}

bool gpr_missing_allowed(const abi::RegSet& allowed, abi::Reg reg) {
    if (reg == abi::Reg::NONE || reg == abi::Reg::EBP ||
        reg == abi::Reg::ESP) {
        return false;
    }
    return allowed.contains(reg);
}

GenerationValidationFailure make_failure(
    const FunctionAnalysis& analysis, GenerationValidationFailureKind kind) {
    GenerationValidationFailure failure;
    failure.kind = kind;
    failure.fn_ea = analysis.function_ea;
    return failure;
}

}  // namespace

bool validate_generation_inputs(const FunctionAnalysis& analysis,
                                const GenerationValidationInputs& inputs,
                                GenerationValidationFailure* failure) {
    const FunctionFacts& facts = analysis.facts;

    // 1. Whole-function constraints through the shared validator. Build a
    // temporary facts view from canonical analysis facts; no decode/dataflow
    // is run and analysis is not modified.
    AbiFacts whole_facts;
    whole_facts.entry_live_in = facts.entry_live_in;
    whole_facts.exit_writes = facts.exit_writes;
    whole_facts.flags_read = facts.flags_read;
    whole_facts.stack_arg_reads = facts.stack_arg_reads;
    whole_facts.memory_reads = facts.memory_reads;
    whole_facts.memory_writes = facts.memory_writes;
    whole_facts.normal_returns = facts.normal_returns;
    WholeFunctionViolation whole_violation;
    if (!validate_whole_function(whole_facts, inputs.abi, inputs.whole,
                                 &whole_violation)) {
        GenerationValidationFailure result =
            make_failure(analysis,
                         GenerationValidationFailureKind::WholeFunction);
        result.insn_ea = 0;
        result.whole = whole_violation;
        if (failure != nullptr) {
            *failure = result;
        }
        return false;
    }

    // 2. Return-definition requirement (function-level, no insn EA).
    if (inputs.require_return_defs_contain_eax &&
        !facts.return_defs.contains(abi::Reg::EAX)) {
        GenerationValidationFailure result =
            make_failure(analysis,
                         GenerationValidationFailureKind::ReturnDefsMissingEax);
        result.insn_ea = 0;
        if (failure != nullptr) {
            *failure = result;
        }
        return false;
    }

    // 3. Per-instruction facts in instruction order, fixed sub-order:
    // flags -> local -> post-restore -> GPR read missing.
    for (const InsnDefinednessFact& fact : facts.insn_definedness) {
        const FlagsMask flags_missing =
            fact.flags_missing & kGenerationTrackedFlags;
        if (flags_missing != 0) {
            GenerationValidationFailure result = make_failure(
                analysis, GenerationValidationFailureKind::FlagsReadBeforeWrite);
            result.insn_ea = fact.ea;
            result.flags_missing = flags_missing;
            if (failure != nullptr) {
                *failure = result;
            }
            return false;
        }
        for (const LocalAccessDefinednessFact& access : fact.local_accesses) {
            if (access.read && access.missing_mask != 0) {
                GenerationValidationFailure result = make_failure(
                    analysis,
                    GenerationValidationFailureKind::LocalReadBeforeWrite);
                result.insn_ea = fact.ea;
                result.local_disp = access.ebp_disp;
                result.missing_mask = access.missing_mask;
                if (failure != nullptr) {
                    *failure = result;
                }
                return false;
            }
        }
        for (const GprUseAfterRestoreFact& use : fact.after_restore_uses) {
            GenerationValidationFailure result = make_failure(
                analysis, use.write
                              ? GenerationValidationFailureKind::GprWriteAfterRestore
                              : GenerationValidationFailureKind::GprReadAfterRestore);
            result.insn_ea = fact.ea;
            result.reg = use.reg;
            result.byte_offset = use.byte_offset;
            if (failure != nullptr) {
                *failure = result;
            }
            return false;
        }
        if (inputs.enforce_gpr_definedness) {
            for (const GprReadDefinednessFact& read : fact.gpr_reads) {
                if (read.missing_mask == 0) {
                    continue;
                }
                if (gpr_missing_allowed(inputs.allowed_entry_live_in,
                                        read.reg)) {
                    continue;
                }
                GenerationValidationFailure result = make_failure(
                    analysis,
                    GenerationValidationFailureKind::GprReadBeforeWrite);
                result.insn_ea = fact.ea;
                result.reg = read.reg;
                result.byte_offset = read.byte_offset;
                result.missing_mask = read.missing_mask;
                if (failure != nullptr) {
                    *failure = result;
                }
                return false;
            }
        }
    }

    // 4. F2a call-plan register arguments (Kind::Reg). A Reg argument is a
    // call-point read of the caller's local GPR; it is valid only when the
    // call-point bytes are fully must-defined (or covered by an allowed entry
    // live-in register) AND not clobbered by an earlier call. An entry ABI
    // register parameter cannot clear a clobber. Ordinary-read rejection and
    // return_defs tightening remain F2b.
    for (const CallEmitPlan& plan : inputs.calls) {
        for (const CallArgSource& arg : plan.args) {
            if (arg.kind != CallArgSource::Kind::Reg) {
                continue;
            }
            const u8 index = static_cast<u8>(arg.gpr);
            const abi::Reg reg =
                index < 8 ? static_cast<abi::Reg>(index) : abi::Reg::NONE;
            const InsnDefinednessFact* fact = nullptr;
            for (const InsnDefinednessFact& candidate :
                 facts.insn_definedness) {
                if (candidate.ea == plan.call_ea) {
                    fact = &candidate;
                    break;
                }
            }
            u8 defined = 0;
            u8 clobbered = 0;
            if (fact != nullptr && index < 8) {
                defined = static_cast<u8>(
                    fact->gpr_defined_before[index] & 0x0Fu);
                clobbered = static_cast<u8>(
                    fact->gpr_clobbered_before[index] & 0x0Fu);
            }
            const u8 missing = static_cast<u8>(~defined & 0x0Fu);
            const bool valid_reg =
                reg != abi::Reg::NONE && reg != abi::Reg::EBP &&
                reg != abi::Reg::ESP && reg == abi::Reg::ECX;
            const bool entry_allowed =
                valid_reg &&
                gpr_missing_allowed(inputs.allowed_entry_live_in, reg);
            const bool ok = fact != nullptr && valid_reg &&
                            clobbered == 0 && (missing == 0 || entry_allowed);
            if (ok) {
                continue;
            }
            GenerationValidationFailure result = make_failure(
                analysis,
                GenerationValidationFailureKind::CallArgReadBeforeWrite);
            result.insn_ea = plan.call_ea;
            result.reg = reg;
            result.missing_mask = missing;
            result.clobbered_mask = clobbered;
            if (failure != nullptr) {
                *failure = result;
            }
            return false;
        }
    }
    return true;
}

Diagnostic make_generation_validation_diagnostic(
    const FunctionAnalysis& analysis,
    const GenerationValidationFailure& failure) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = kGenerationUndefValueUse;
    diagnostic.severity = "error";
    diagnostic.fn_ea = analysis.function_ea;
    if (failure.insn_ea != 0) {
        diagnostic.insn_ea = failure.insn_ea;
    }
    switch (failure.kind) {
        case GenerationValidationFailureKind::FlagsReadBeforeWrite:
            diagnostic.form = "flags_undefined";
            diagnostic.reason =
                "instruction consumes a CF/ZF/SF/OF flag that is not "
                "must-defined on this path (missing mask " +
                hex_u32(failure.flags_missing) + ")";
            break;
        case GenerationValidationFailureKind::LocalReadBeforeWrite:
            diagnostic.form = "local_undefined";
            diagnostic.reason =
                "host-local slot [ebp" +
                std::string(failure.local_disp < 0 ? "" : "+") +
                std::to_string(failure.local_disp) +
                "] is read before any write on this path (missing mask " +
                hex_u32(failure.missing_mask) + ")";
            break;
        case GenerationValidationFailureKind::GprReadBeforeWrite:
            diagnostic.form = "gpr_undefined";
            diagnostic.reason =
                "read of GPR " + std::string(reg_name(failure.reg)) +
                " at byte offset " + std::to_string(failure.byte_offset) +
                " misses must-defined bytes (mask " +
                hex_u32(failure.missing_mask) + ")";
            break;
        case GenerationValidationFailureKind::GprReadAfterRestore:
            diagnostic.form = "gpr_after_restore";
            diagnostic.reason =
                "read of callee-saved register " +
                std::string(reg_name(failure.reg)) +
                " at byte offset " + std::to_string(failure.byte_offset) +
                " after its pop restore";
            break;
        case GenerationValidationFailureKind::GprWriteAfterRestore:
            diagnostic.form = "gpr_after_restore";
            diagnostic.reason =
                "write to callee-saved register " +
                std::string(reg_name(failure.reg)) +
                " at byte offset " + std::to_string(failure.byte_offset) +
                " after its pop restore";
            break;
        case GenerationValidationFailureKind::ReturnDefsMissingEax:
            diagnostic.form = "return_defs";
            diagnostic.reason =
                "caller return path(s) do not all define EAX";
            break;
        case GenerationValidationFailureKind::CallArgReadBeforeWrite:
            diagnostic.form = "call_arg_gpr_undefined";
            diagnostic.reason =
                "call argument register " +
                std::string(reg_name(failure.reg)) +
                " is not usable at the call point (missing must-defined mask " +
                hex_u32(failure.missing_mask) + ", clobbered mask " +
                hex_u32(failure.clobbered_mask) +
                "); an entry ABI register parameter cannot clear a call "
                "clobber";
            break;
        case GenerationValidationFailureKind::WholeFunction:
            // The caller maps whole-function violations to its own code and
            // form; this fallback is deterministic but not that mapping.
            diagnostic.code = "gen.layout_mismatch";
            diagnostic.form = "whole_function";
            diagnostic.reason = "whole-function constraint violated";
            break;
        case GenerationValidationFailureKind::None:
            diagnostic.code = "gen.layout_mismatch";
            diagnostic.form = "generation_validation";
            diagnostic.reason = "no generation-validation failure recorded";
            break;
    }
    return diagnostic;
}

abi::RegSet codegen_writes_from_facts(const FunctionFacts& facts) {
    abi::RegSet writes =
        merge_reg_sets(facts.exit_writes, facts.prologue_setup_writes);
    for (const CallSiteFact& site : facts.call_sites) {
        writes = merge_reg_sets(writes, site.caller_saved_writes);
    }
    return writes;
}

}  // namespace age::engine::codegen
