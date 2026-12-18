// Probe-only V3 CFG leaf: classifier, CFG builder and AbiFacts analysis.
//
// This is a distinct closed scope; V1/V2 classification, facts and codegen
// are unchanged. It is not a general 03 S2/S3 implementation: no calls,
// memory writes, locals/LEA/address-taking, FP/SSE/MMX, prefixes, EH or 05
// FramePlan. See v3_cfg.h / abi_facts.h for the exact closed table.
#include "codegen/v3_cfg.h"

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

ClassifyResult failure(const DecodedInsn& insn, const char* code,
                       std::string form, std::string reason,
                       std::string module, std::optional<guest_ea> fn_ea) {
    Diagnostic diagnostic =
        make_diagnostic("analyze", code, std::move(form),
                        "[" + format_ea(insn.ea) + "] " + std::move(reason),
                        fn_ea.value_or(0), insn.ea,
                        insn.mnemonic.empty()
                            ? std::nullopt
                            : std::optional<std::string>(insn.mnemonic));
    diagnostic.module = std::move(module);
    ClassifyResult result;
    result.diagnostic = std::move(diagnostic);
    return result;
}

ClassifyResult success(InsnRole role, StructuralKind structure,
                       FlagsFacts flags = {}) {
    ClassifyResult result;
    result.facts = InsnFacts{role, structure, flags};
    return result;
}

bool is_gpr32(const Operand& operand) {
    return operand.kind == OperandKind::Reg &&
           operand.reg.cls == RegClass::Gpr32 && operand.reg.index < 8 &&
           operand.width_bits == 32;
}

bool is_esp(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 && reg.index == static_cast<u8>(Gpr32::Esp);
}

bool is_ebp(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 && reg.index == static_cast<u8>(Gpr32::Ebp);
}

bool is_nonframe_gpr32(const Operand& operand, u8* index = nullptr) {
    if (!is_gpr32(operand)) {
        return false;
    }
    if (is_esp(operand.reg) || is_ebp(operand.reg)) {
        return false;
    }
    if (index != nullptr) {
        *index = operand.reg.index;
    }
    return true;
}

// Writes are limited to the caller-saved value registers plus the two
// callee-saved registers this scope understands (saved/restored ESI/EDI).
bool is_v3_writable_gpr32(const Operand& operand, u8* index = nullptr) {
    if (!is_nonframe_gpr32(operand, index)) {
        return false;
    }
    const u8 i = operand.reg.index;
    return i == static_cast<u8>(Gpr32::Eax) || i == static_cast<u8>(Gpr32::Ecx) ||
           i == static_cast<u8>(Gpr32::Edx) || i == static_cast<u8>(Gpr32::Esi) ||
           i == static_cast<u8>(Gpr32::Edi);
}

bool is_callee_saved(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 &&
           (reg.index == static_cast<u8>(Gpr32::Esi) ||
            reg.index == static_cast<u8>(Gpr32::Edi));
}

bool is_v3_condition(Cond cond) {
    switch (cond) {
        case Cond::B:
        case Cond::Ae:
        case Cond::E:
        case Cond::Ne:
        case Cond::Be:
        case Cond::A:
            return true;
        default:
            return false;
    }
}

FlagsMask v3_condition_reads(Cond cond) {
    switch (cond) {
        case Cond::B:
        case Cond::Ae:
            return kFlagCf;
        case Cond::E:
        case Cond::Ne:
            return kFlagZf;
        case Cond::Be:
        case Cond::A:
            return kFlagCf | kFlagZf;
        default:
            return 0;
    }
}

bool is_v3_value_source(const Operand& src) {
    if (src.kind == OperandKind::Reg) {
        return is_nonframe_gpr32(src);
    }
    if (src.kind == OperandKind::Imm) {
        if (src.width_bits != 32 || src.imm_relative ||
            !(src.imm_width_bits == 8 || src.imm_width_bits == 32)) {
            return false;
        }
        return true;
    }
    if (src.kind == OperandKind::Mem) {
        return v2_memory_read_operand(src, nullptr);
    }
    return false;
}

bool is_immediate32(const Operand& src) {
    return src.kind == OperandKind::Imm && src.width_bits == 32 &&
           src.imm_width_bits == 32 && !src.imm_relative;
}

// xor r,r and sub r,r with the same non-frame 32-bit GPR are zeroing idioms
// (same predicate as the V1/V2 analyzers): neither operand is read.
bool is_zeroing_idiom_v3(const DecodedInsn& insn, const Operand& dst,
                         const Operand& src) {
    if (insn.op != Op::Xor && insn.op != Op::Sub) {
        return false;
    }
    if (src.kind != OperandKind::Reg) {
        return false;
    }
    u8 dst_index = 0;
    u8 src_index = 0;
    if (!is_nonframe_gpr32(dst, &dst_index) ||
        !is_nonframe_gpr32(src, &src_index)) {
        return false;
    }
    return dst_index == src_index;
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

constexpr const char* kV3UndefValueUse = "gen.undef_value_use";

bool is_direct_branch_form(const DecodedInsn& insn) {
    if (insn.operand_count != 1 || insn.branch != BranchKind::Direct ||
        !insn.branch_target.has_value() ||
        insn.operands[0].kind != OperandKind::Imm ||
        !insn.operands[0].imm_relative ||
        insn.operands[0].width_bits != 32 ||
        !(insn.operands[0].imm_width_bits == 8 ||
          insn.operands[0].imm_width_bits == 32)) {
        return false;
    }
    return true;
}

}  // namespace

ClassifyResult classify_v3_cfg(const DecodedInsn& insn, std::string module,
                               std::optional<guest_ea> fn_ea) {
    const std::string scope = "V3 CFG";
    if (insn.op == Op::Fld ||
        insn.op == Op::Unclassified || insn.op == Op::Sbb ||
        insn.op == Op::Neg || insn.op == Op::Lea || insn.op == Op::Shl ||
        insn.op == Op::Shr || insn.op == Op::Inc || insn.op == Op::Shld ||
        insn.op == Op::Cdq) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope +
                           " does not support non-legacy instruction encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects prefixes",
                       std::move(module), fn_ea);
    }
    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return failure(insn, kDiagCodeFormUnsupported, "width",
                       scope + " requires a 32-bit guest address/stack width",
                       std::move(module), fn_ea);
    }

    switch (insn.op) {
        case Op::Nop:
            if (insn.operand_count != 0 || insn.length != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push: {
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0])) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp/esi/edi",
                               std::move(module), fn_ea);
            }
            if (is_ebp(insn.operands[0].reg)) {
                return success(InsnRole::Structural, StructuralKind::PushEbp);
            }
            if (is_callee_saved(insn.operands[0].reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::PushCalleeSaved);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " only allows push ebp/esi/edi",
                           std::move(module), fn_ea);
        }

        case Op::Pop: {
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0])) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp/esi/edi",
                               std::move(module), fn_ea);
            }
            if (is_ebp(insn.operands[0].reg)) {
                return success(InsnRole::Structural, StructuralKind::PopEbp);
            }
            if (is_callee_saved(insn.operands[0].reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::PopCalleeSaved);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " only allows pop ebp/esi/edi",
                           std::move(module), fn_ea);
        }

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (is_gpr32(dst) && is_ebp(dst.reg) && is_gpr32(src) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " has no guest memory writes",
                               std::move(module), fn_ea);
            }
            if (!is_v3_writable_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " mov destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeEspUnsupported,
                                   form_summary(insn),
                                   scope +
                                       " mov source register must be a 32-bit "
                                       "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_immediate32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope +
                                       " mov r32,imm requires a non-relative "
                                       "32-bit immediate",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_simple_frame_arg_slot(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                if (v2_memory_read_operand(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " mov source must be a 32-bit [ebp+positive] "
                                   "stack-argument slot or a read-only 32-bit "
                                   "[base+disp] guest memory read",
                               std::move(module), fn_ea);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " rejects this mov form", std::move(module),
                           fn_ea);
        }

        case Op::Movzx: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " movzx requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v3_writable_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " movzx destination must be a 32-bit "
                                   "non-frame EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand(src, nullptr)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " movzx accepts only byte ptr [base+disp] with "
                                   "a non-frame 32-bit base and no index",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " binary value forms require exactly two "
                                   "operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const bool compare_only = insn.op == Op::Cmp || insn.op == Op::Test;
            if (compare_only) {
                if (!is_nonframe_gpr32(dst)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope +
                                       " cmp/test destination must be a 32-bit "
                                       "non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (!is_v3_writable_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " value destinations are limited to 32-bit "
                                   "non-frame EAX/ECX/EDX/ESI/EDI GPRs",
                               std::move(module), fn_ea);
            }
            if (!is_v3_value_source(src)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " source must be a non-frame r32, an "
                                   "imm8/imm32, or a read-only 32-bit "
                                   "[base+disp] guest memory read",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            if (insn.op == Op::And || insn.op == Op::Or ||
                insn.op == Op::Xor || insn.op == Op::Test) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            } else {
                flags.written = kArithmeticFlags;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Sar: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " sar requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& count = insn.operands[1];
            if (!is_v3_writable_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " sar destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (count.kind != OperandKind::Imm || count.imm_relative ||
                count.width_bits != 8 || count.imm_width_bits != 8) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only accepts sar r32, imm8",
                               std::move(module), fn_ea);
            }
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            FlagsFacts flags;
            if (masked != 0u) {
                // SAR writes CF (last bit shifted out) and ZF (result == 0),
                // plus SF/PF (outside this scope's CF/ZF-only consumers). It
                // leaves the flags unchanged when the masked count is 0.
                flags.written = kFlagCf | kFlagZf;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Jmp: {
            if (!is_direct_branch_form(insn)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " only accepts a direct jmp rel8/rel32 with a "
                                   "known in-function target",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Jcc: {
            if (!is_v3_condition(insn.cond) ||
                !is_direct_branch_form(insn)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " only accepts direct jcc rel8/rel32 for "
                                   "CF/ZF conditions b/ae/e/ne/be/a; other "
                                   "conditions are unsupported",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.read = v3_condition_reads(insn.cond);
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Ret: {
            if (insn.operand_count == 0) {
                return success(InsnRole::Structural, StructuralKind::Ret);
            }
            if (insn.operand_count == 1) {
                const Operand& imm = insn.operands[0];
                if (imm.kind != OperandKind::Imm || imm.width_bits != 16 ||
                    imm.imm_width_bits != 16 || imm.imm_relative) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope +
                                       " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Leave:
        case Op::Div:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope + " rejects this instruction form", std::move(module),
                   fn_ea);
}

// ---------------------------------------------------------------------------
// V3 CFG builder
// ---------------------------------------------------------------------------

namespace {

struct DecodedV3 {
    std::vector<V3CfgInsn> insns;
};

std::optional<std::size_t> instruction_index_for_ea(
    const std::vector<V3CfgInsn>& insns, guest_ea ea) {
    for (std::size_t i = 0; i < insns.size(); ++i) {
        if (insns[i].insn.ea == ea) {
            return i;
        }
    }
    return std::nullopt;
}

}  // namespace

bool build_v3_cfg(std::span<const u8> code, guest_ea function_ea, V3Cfg* out,
                  Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v3_cfg_result",
                                    "build_v3_cfg requires a non-null output "
                                    "pointer",
                                    function_ea));
    }
    if (function_ea == 0) {
        return fail(diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "function_ea",
                                    "V3 CFG facts require a non-zero function "
                                    "EA; 0 is the reserved null guest_fn32",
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
                                        "v3_cfg_instruction",
                                        "decoder returned an invalid "
                                        "instruction length",
                                        function_ea, insn.ea,
                                        insn.mnemonic.empty()
                                            ? std::nullopt
                                            : std::optional<std::string>(
                                                  insn.mnemonic)));
        }
        ClassifyResult classified = classify_v3_cfg(insn, {}, function_ea);
        if (!classified.ok()) {
            return fail(diagnostic, *classified.diagnostic);
        }
        V3CfgInsn entry;
        entry.insn = insn;
        entry.facts = *classified.facts;
        result.insns.push_back(std::move(entry));
        offset += insn.length;
    }

    // Validate every branch target before splitting blocks.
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
                                "v3_branch_target",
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
                                "v3_branch_target",
                                "branch target " + format_ea(target) +
                                    " is not an instruction boundary",
                                function_ea, insn.ea,
                                insn.mnemonic.empty()
                                    ? std::nullopt
                                    : std::optional<std::string>(
                                          insn.mnemonic)));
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
                                    "v3_branch_target",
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
        V3CfgBlock& block = result.blocks[bi];
        const DecodedInsn& last =
            result.insns[block.insn_indices.back()].insn;
        if (last.op == Op::Ret ||
            result.insns[block.insn_indices.back()].facts.structure ==
                StructuralKind::Ret ||
            result.insns[block.insn_indices.back()].facts.structure ==
                StructuralKind::RetImm) {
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
                                    "v3_branch_target",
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
                                    "v3_branch_target",
                                    "jcc target did not map to a CFG block",
                                    function_ea, last.ea));
            }
            block.successors.push_back(*target);
            if (bi + 1 >= result.blocks.size()) {
                return fail(
                    diagnostic,
                    make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                    "v3_branch_fallthrough",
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
                                "v3_cfg_terminator",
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
                                "v3_cfg_unreachable",
                                "unreachable basic block at " +
                                    format_ea(result.blocks[bi].begin),
                                function_ea, result.blocks[bi].begin));
        }
    }

    result.entry_block = 0;
    *out = std::move(result);
    return true;
}


bool analyze_v3_cfg_facts(std::span<const u8> code, guest_ea code_base,
                          guest_ea function_ea, AbiFacts* out,
                          Diagnostic* diagnostic) {
    if (out == nullptr) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported,
                            "facts_result",
                            "analyze_v3_cfg_facts requires a non-null output "
                            "pointer",
                            function_ea));
    }
    if (function_ea == 0) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported, "function_ea",
                            "V3 CFG facts require a non-zero function EA; 0 is "
                            "the reserved null guest_fn32",
                            function_ea));
    }
    if (code_base != function_ea) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported, "code_base",
                            "V3 CFG facts require code_base == function_ea; "
                            "code_base=" + format_ea(code_base) +
                                " function_ea=" + format_ea(function_ea),
                            function_ea));
    }

    V3Cfg cfg;
    if (!build_v3_cfg(code, function_ea, &cfg, diagnostic)) {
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

    // The standard EBP frame must begin with push ebp; mov ebp,esp.
    if (cfg.insns.size() < 2 ||
        cfg.insns[0].facts.structure != StructuralKind::PushEbp ||
        cfg.insns[1].facts.structure != StructuralKind::SetFrameBase) {
        return fail(
            diagnostic,
            make_at(cfg.insns.empty() ? V3CfgInsn{} : cfg.insns[0],
                    kDiagCodeFormUnsupported, "v3_frame_prologue",
                    "V3 CFG requires the standard EBP frame beginning with "
                    "push ebp; mov ebp,esp"));
    }

    struct State {
        std::array<u8, 8> written{};
        std::array<u8, 8> restored_frozen{};
        std::vector<u8> saved;
        bool frame_pushed = false;
        bool frame_ready = false;
        bool frame_popped = false;
        FlagsMask flags_defined = 0;
    };

    auto same_state = [](const State& a, const State& b) {
        return a.written == b.written &&
               a.restored_frozen == b.restored_frozen && a.saved == b.saved &&
               a.frame_pushed == b.frame_pushed &&
               a.frame_ready == b.frame_ready &&
               a.frame_popped == b.frame_popped &&
               a.flags_defined == b.flags_defined;
    };

    auto meet_state = [](const State& a, const State& b, State* out_state) {
        if (a.frame_pushed != b.frame_pushed ||
            a.frame_ready != b.frame_ready ||
            a.frame_popped != b.frame_popped || a.saved != b.saved) {
            return false;
        }
        State merged;
        for (std::size_t i = 0; i < 8; ++i) {
            merged.written[i] = static_cast<u8>(a.written[i] && b.written[i]);
            merged.restored_frozen[i] =
                static_cast<u8>(a.restored_frozen[i] && b.restored_frozen[i]);
        }
        merged.saved = a.saved;
        merged.frame_pushed = a.frame_pushed;
        merged.frame_ready = a.frame_ready;
        merged.frame_popped = a.frame_popped;
        merged.flags_defined = a.flags_defined & b.flags_defined;
        *out_state = std::move(merged);
        return true;
    };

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
            if (state.restored_frozen[index] != 0) {
                return fail_at(entry, kV3UndefValueUse,
                               "read of callee-saved register " +
                                   std::string(gpr32_name(index)) +
                                   " after its pop restore");
            }
            if (state.written[index] == 0 && live_in != nullptr) {
                (*live_in)[index] = true;
            }
            return true;
        };
        auto write_gpr = [&](const V3CfgInsn& entry, u8 index) {
            if (state.restored_frozen[index] != 0) {
                return fail_at(entry, kDiagCodeFormUnsupported,
                               "write to callee-saved register " +
                                   std::string(gpr32_name(index)) +
                                   " after its pop restore");
            }
            state.written[index] = 1;
            return true;
        };
        auto read_source = [&](const V3CfgInsn& entry, const Operand& src) {
            if (src.kind == OperandKind::Reg) {
                return read_gpr(entry, src.reg.index);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_simple_frame_arg_slot(src, nullptr)) {
                    return true;
                }
                if (v2_memory_read_operand(src, nullptr)) {
                    return read_gpr(entry, src.mem.base.index);
                }
                return fail_at(entry, kDiagCodeFormUnsupported,
                               "source memory operand is not a closed V3 read");
            }
            if (src.kind == OperandKind::Imm) {
                return true;
            }
            return fail_at(entry, kDiagCodeFormUnsupported,
                           "source operand is not a closed V3 value source");
        };

        for (std::size_t idx : block.insn_indices) {
            const V3CfgInsn& entry = cfg.insns[idx];
            const DecodedInsn& insn = entry.insn;
            const InsnFacts& facts = entry.facts;

            if (facts.role == InsnRole::Structural) {
                switch (facts.structure) {
                    case StructuralKind::PushEbp:
                        if (state.frame_pushed || state.frame_ready ||
                            state.frame_popped) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "push ebp appears outside the "
                                           "standard frame prologue");
                        }
                        state.frame_pushed = true;
                        break;
                    case StructuralKind::SetFrameBase:
                        if (!state.frame_pushed || state.frame_ready ||
                            state.frame_popped) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "mov ebp,esp appears outside the "
                                           "standard frame prologue");
                        }
                        state.frame_ready = true;
                        break;
                    case StructuralKind::PushCalleeSaved: {
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "callee-saved save appears outside "
                                           "the standard frame body");
                        }
                        const Reg reg = insn.operands[0].reg;
                        if (!is_callee_saved(reg)) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "push is not a supported callee-"
                                           "saved register");
                        }
                        const u8 index = reg.index;
                        if (state.restored_frozen[index] != 0) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "callee-saved register is saved "
                                           "again after its restore");
                        }
                        if (state.written[index] != 0) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "callee-saved register is saved "
                                           "after it was written; V3 only "
                                           "supports saving the incoming value");
                        }
                        if (std::find(state.saved.begin(), state.saved.end(),
                                      index) != state.saved.end()) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "callee-saved register is saved "
                                           "twice");
                        }
                        state.saved.push_back(index);
                        break;
                    }
                    case StructuralKind::PopCalleeSaved: {
                        if (!state.frame_ready || state.frame_popped) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "callee-saved restore appears "
                                           "outside the standard frame body");
                        }
                        const Reg reg = insn.operands[0].reg;
                        if (!is_callee_saved(reg)) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "pop is not a supported callee-"
                                           "saved register");
                        }
                        const u8 index = reg.index;
                        if (state.saved.empty() ||
                            state.saved.back() != index) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "callee-saved restore does not "
                                           "match the LIFO save order");
                        }
                        state.saved.pop_back();
                        state.restored_frozen[index] = 1;
                        state.written[index] = 1;
                        break;
                    }
                    case StructuralKind::PopEbp:
                        if (!state.frame_ready || state.frame_popped ||
                            !state.saved.empty()) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "pop ebp appears before all "
                                           "callee-saved registers are "
                                           "restored or outside the epilogue");
                        }
                        state.frame_popped = true;
                        break;
                    case StructuralKind::Ret:
                    case StructuralKind::RetImm: {
                        if (!state.frame_ready || !state.frame_popped) {
                            return fail_state(entry, kDiagCodeFormUnsupported,
                                           "ret appears outside the standard "
                                           "pop ebp epilogue");
                        }
                        if (state.written[static_cast<u8>(Gpr32::Eax)] == 0) {
                            return fail_state(entry, kV3UndefValueUse,
                                           "ret is reached without a defined "
                                           "EAX value");
                        }
                        break;
                    }
                    case StructuralKind::RestoreStack:
                    case StructuralKind::Leave:
                    case StructuralKind::SubEspImm:
                    case StructuralKind::None:
                    default:
                        return fail_state(entry, kDiagCodeFormUnsupported,
                                       "structural form is outside the V3 "
                                       "closed frame table");
                }
                continue;
            }

            if (facts.role != InsnRole::Direct) {
                return fail_state(entry, kDiagCodeFormUnsupported,
                               "instruction role is outside the V3 closed "
                               "table");
            }
            if (!state.frame_ready || state.frame_popped) {
                return fail_state(entry, kDiagCodeFormUnsupported,
                               "instruction appears outside the standard EBP "
                               "frame body");
            }

            if (insn.op == Op::Nop) {
                continue;
            }

            if (insn.op == Op::Mov) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                if (!is_v3_writable_gpr32(dst)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                   "mov destination is not a V3 writable GPR");
                }
                if (!read_source(entry, src)) {
                    return std::nullopt;
                }
                if (!write_gpr(entry, dst.reg.index)) {
                    return std::nullopt;
                }
                continue;
            }

            if (insn.op == Op::Movzx) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                if (!is_v3_writable_gpr32(dst)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                   "movzx destination is not a V3 writable GPR");
                }
                if (src.kind != OperandKind::Mem ||
                    !v2_memory_read8_operand(src, nullptr)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                   "movzx source is not a V3 byte guest read");
                }
                if (!read_gpr(entry, src.mem.base.index)) {
                    return std::nullopt;
                }
                if (!write_gpr(entry, dst.reg.index)) {
                    return std::nullopt;
                }
                continue;
            }

            if (insn.op == Op::Sar) {
                const Operand& dst = insn.operands[0];
                if (!is_v3_writable_gpr32(dst)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                   "sar destination is not a V3 writable GPR");
                }
                if (!read_gpr(entry, dst.reg.index)) {
                    return std::nullopt;
                }
                if (!write_gpr(entry, dst.reg.index)) {
                    return std::nullopt;
                }
                state.flags_defined |= facts.flags.written &
                                       (kFlagCf | kFlagZf);
                continue;
            }

            if (insn.op == Op::Add || insn.op == Op::Sub ||
                insn.op == Op::And || insn.op == Op::Or ||
                insn.op == Op::Xor || insn.op == Op::Cmp ||
                insn.op == Op::Test) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                const bool compare_only =
                    insn.op == Op::Cmp || insn.op == Op::Test;
                const bool zeroing = !compare_only &&
                                     is_zeroing_idiom_v3(insn, dst, src);
                if (!compare_only && !is_v3_writable_gpr32(dst)) {
                    return fail_state(entry, kDiagCodeFormUnsupported,
                                   "value destination is not a V3 writable GPR");
                }
                if (!zeroing) {
                    if (!is_nonframe_gpr32(dst)) {
                        return fail_state(entry, kDiagCodeFormUnsupported,
                                       "value destination is not a non-frame "
                                       "32-bit GPR");
                    }
                    if (!read_gpr(entry, dst.reg.index)) {
                        return std::nullopt;
                    }
                    if (!read_source(entry, src)) {
                        return std::nullopt;
                    }
                }
                // Zeroing idiom: neither operand is read.
                if (!compare_only) {
                    if (!write_gpr(entry, dst.reg.index)) {
                        return std::nullopt;
                    }
                }
                state.flags_defined |= facts.flags.written &
                                       (kFlagCf | kFlagZf);
                continue;
            }

            if (insn.op == Op::Jmp || insn.op == Op::Jcc) {
                if (insn.op == Op::Jcc) {
                    const FlagsMask required =
                        facts.flags.read & (kFlagCf | kFlagZf);
                    if ((required & ~state.flags_defined) != 0) {
                        return fail_state(entry, kV3UndefValueUse,
                                       "jcc condition reads a flag that is not "
                                       "must-defined on this path");
                    }
                }
                continue;
            }

            return fail_state(entry, kDiagCodeFormUnsupported,
                           "instruction form is outside the V3 facts closed "
                           "table");
        }
        return state;
    };

    std::vector<std::optional<State>> in_states(cfg.blocks.size());
    State initial;
    in_states[0] = initial;
    std::vector<std::size_t> worklist{0};
    std::vector<bool> queued(cfg.blocks.size(), false);
    queued[0] = true;
    std::size_t iterations = 0;
    while (!worklist.empty()) {
        if (++iterations > 100000) {
            return fail(diagnostic,
                        make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                        "v3_cfg_dataflow",
                                        "V3 CFG dataflow did not converge",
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
                State merged;
                if (!meet_state(*in_states[successor], *out_state, &merged)) {
                    return fail(
                        diagnostic,
                        make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                        "v3_cfg_join",
                                        "CFG paths join with different "
                                        "frame/callee-saved state at " +
                                            format_ea(cfg.blocks[successor].begin),
                                        function_ea,
                                        cfg.blocks[successor].begin));
                }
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

    // Final pass: collect entry live-ins and exit writes with the converged
    // must-defined states, and make sure every reachable ret is reached with
    // EAX defined. (The worklist already validated the path checks.)
    std::array<bool, 8> live_in{};
    std::array<bool, 8> written_at_ret{};
    for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
        if (!in_states[bi].has_value()) {
            return fail(diagnostic,
                        make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                        "v3_cfg_state",
                                        "reachable block has no dataflow state at " +
                                            format_ea(cfg.blocks[bi].begin),
                                        function_ea,
                                        cfg.blocks[bi].begin));
        }
        Diagnostic error;
        std::optional<State> out_state = process_block(
            cfg.blocks[bi], *in_states[bi], &live_in, &error);
        if (!out_state.has_value()) {
            return fail(diagnostic, std::move(error));
        }
        const V3CfgInsn& last = cfg.insns[cfg.blocks[bi].insn_indices.back()];
        if (last.facts.structure == StructuralKind::Ret ||
            last.facts.structure == StructuralKind::RetImm) {
            for (std::size_t i = 0; i < 8; ++i) {
                written_at_ret[i] =
                    static_cast<u8>(written_at_ret[i] ||
                                    out_state->written[i] != 0);
            }
        }
    }

    // Collect stack-argument reads, saved/restored registers, branches,
    // normal returns and flags facts from the validated instruction stream.
    AbiFacts result;
    result.scope = AbiFactsScope::V3CfgLeaf;
    for (const V3CfgBlock& block : cfg.blocks) {
        CfgBlockFact block_fact;
        block_fact.begin = block.begin;
        block_fact.end = block.end;
        for (std::size_t successor : block.successors) {
            block_fact.successors.push_back(cfg.blocks[successor].begin);
        }
        result.cfg_blocks.push_back(std::move(block_fact));
    }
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
                result.flags_read |= entry.facts.flags.read &
                                     (kFlagCf | kFlagZf);
            }
        }
        result.flags_written |= entry.facts.flags.written &
                                (kFlagCf | kFlagZf);
        if (insn.op == Op::Mov && insn.operand_count == 2 &&
            insn.operands[1].kind == OperandKind::Mem &&
            v2_simple_frame_arg_slot(insn.operands[1], nullptr)) {
            u32 disp = 0;
            v2_simple_frame_arg_slot(insn.operands[1], &disp);
            bool duplicate = false;
            for (const StackArgRead& existing : result.stack_arg_reads) {
                if (existing.ebp_relative && existing.ebp_disp == disp &&
                    existing.width_bits == insn.operands[1].width_bits) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) {
                StackArgRead read;
                read.address = 0;
                read.width_bits = insn.operands[1].width_bits;
                read.written_before_read = false;
                read.byval_copy = false;
                read.object_field = false;
                read.ebp_relative = true;
                read.ebp_disp = disp;
                result.stack_arg_reads.push_back(read);
            }
        }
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
        }
    }

    // Closed V3 stack shape: exactly [ebp+8], [ebp+0Ch], [ebp+10h], all
    // 32-bit read-before-write slots.
    if (result.stack_arg_reads.size() != 3) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported,
                            "v3_stack_args",
                            "V3 CFG requires exactly three 32-bit EBP stack-"
                            "argument reads; got " +
                                std::to_string(result.stack_arg_reads.size()),
                            function_ea));
    }
    std::array<bool, 3> slots_seen{};
    for (const StackArgRead& read : result.stack_arg_reads) {
        if (!read.ebp_relative || read.written_before_read ||
            read.byval_copy || read.object_field || read.width_bits != 32) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                "v3_stack_args",
                                "V3 stack-argument read is not a plain 32-bit "
                                "read-before-write EBP slot",
                                function_ea));
        }
        if (read.ebp_disp == 8) {
            slots_seen[0] = true;
        } else if (read.ebp_disp == 12) {
            slots_seen[1] = true;
        } else if (read.ebp_disp == 16) {
            slots_seen[2] = true;
        } else {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                "v3_stack_args",
                                "V3 only accepts stack-argument slots "
                                "[ebp+8]/[ebp+0Ch]/[ebp+10h]; got [ebp+" +
                                    std::to_string(read.ebp_disp) + "]",
                                function_ea));
        }
    }
    if (!slots_seen[0] || !slots_seen[1] || !slots_seen[2]) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported,
                            "v3_stack_args",
                            "V3 CFG requires all of [ebp+8], [ebp+0Ch] and "
                            "[ebp+10h] to be read",
                            function_ea));
    }

    // Callee-saved save/restore facts (V3 accepts at most one save per
    // register and requires LIFO-matched restores on every normal path).
    for (const V3CfgInsn& entry : cfg.insns) {
        if (entry.facts.structure != StructuralKind::PushCalleeSaved) {
            continue;
        }
        SavedRestored saved;
        saved.reg = abi_reg_for_gpr32(entry.insn.operands[0].reg.index)
                        .value_or(abi::Reg::NONE);
        saved.save_ea = entry.insn.ea;
        for (const V3CfgInsn& other : cfg.insns) {
            if (other.facts.structure == StructuralKind::PopCalleeSaved &&
                other.insn.operands[0].reg.index ==
                    entry.insn.operands[0].reg.index) {
                saved.restore_eas.push_back(other.insn.ea);
            }
        }
        result.saved_restored.push_back(std::move(saved));
    }

    if (result.normal_returns.size() != 2) {
        return fail(
            diagnostic,
            make_diagnostic("analyze", kDiagCodeFormUnsupported,
                            "v3_normal_returns",
                            "V3 CFG requires exactly two normal returns; got " +
                                std::to_string(result.normal_returns.size()),
                            function_ea));
    }
    for (const NormalReturn& normal_return : result.normal_returns) {
        if (normal_return.ret_imm_bytes != 0) {
            return fail(
                diagnostic,
                make_diagnostic("analyze", kDiagCodeFormUnsupported,
                                "v3_ret_imm",
                                "V3 CFG requires plain ret with ret_imm 0 at " +
                                    format_ea(normal_return.ea),
                                function_ea, normal_return.ea));
        }
    }

    std::array<bool, 8> callee_saved_restored{};
    for (const SavedRestored& saved : result.saved_restored) {
        if (saved.reg == abi::Reg::ESI) {
            callee_saved_restored[static_cast<u8>(Gpr32::Esi)] = true;
        } else if (saved.reg == abi::Reg::EDI) {
            callee_saved_restored[static_cast<u8>(Gpr32::Edi)] = true;
        }
    }
    for (u8 index = 0; index < 8; ++index) {
        const std::optional<abi::Reg> reg = abi_reg_for_gpr32(index);
        if (!reg.has_value()) {
            continue;
        }
        if (live_in[index]) {
            result.entry_live_in.add(*reg);
        }
        if (written_at_ret[index] && !callee_saved_restored[index]) {
            result.exit_writes.add(*reg);
        }
    }

    result.stack_base_model = StackBaseModel::EbpFrame;
    result.frame_unknown = false;
    *out = std::move(result);
    return true;
}


}  // namespace age::engine::codegen
