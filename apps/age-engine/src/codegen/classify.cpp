// Module 03 S0a: V1 closed-table classification + flags facts.
//
// The V1 table is intentionally tiny:
//   structural: nop (0x90 only), push ebp, pop ebp, mov ebp,esp,
//               mov esp,ebp, sub esp,imm8/imm32, leave, ret, ret imm16
//   value:      32-bit GPR mov r32,r32 / mov r32,imm, and
//               add/sub/and/or/xor/cmp/test r32,r32 / r32,imm
//   control:    direct jmp rel8/rel32, direct jcc rel8/rel32, ret
// Everything else is rejected with a Diagnostic; nothing is silently skipped,
// truncated, or treated as a no-op. No CFG/SSA/ABI facts/lowering is done here.
#include "codegen/classify.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

namespace age::engine::codegen {
namespace {

std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(ea));
    return buffer;
}

std::string hex_bytes(const std::array<u8, kMaxInstructionLength>& bytes,
                      u8 count) {
    std::string text;
    text.reserve(static_cast<std::size_t>(count) * 3);
    for (u8 i = 0; i < count && i < kMaxInstructionLength; ++i) {
        char buffer[4];
        std::snprintf(buffer, sizeof(buffer), "%02X", bytes[i]);
        if (i != 0) {
            text.push_back(' ');
        }
        text += buffer;
    }
    return text;
}

Diagnostic base_diagnostic(std::string module, std::optional<guest_ea> fn_ea,
                           guest_ea insn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.severity = "error";
    diagnostic.module = std::move(module);
    diagnostic.fn_ea = fn_ea;
    diagnostic.insn_ea = insn_ea;
    return diagnostic;
}

Diagnostic diagnostic_from_decode_error_impl(const DecodeError& error,
                                             std::string module,
                                             std::optional<guest_ea> fn_ea) {
    Diagnostic diagnostic =
        base_diagnostic(std::move(module), fn_ea, error.ea);
    if (error.kind == DecodeErrorKind::BackendInitFailed) {
        diagnostic.code = kDiagCodeDecodeErrorBackend;
        diagnostic.severity = "fatal";
    } else {
        diagnostic.code = kDiagCodeDecodeError;
    }
    diagnostic.mnemonic = error.mnemonic;
    diagnostic.form = std::string("decode_error:") +
                      decode_error_kind_name(error.kind);
    diagnostic.reason = "decode error at " + format_ea(error.ea) +
                        " (kind=" + decode_error_kind_name(error.kind) +
                        ", bytes=[" + hex_bytes(error.bytes, error.byte_count) +
                        "], zydis_status=0x";
    char status_text[16];
    std::snprintf(status_text, sizeof(status_text), "%08X",
                  static_cast<unsigned>(error.backend_status));
    diagnostic.reason += status_text;
    diagnostic.reason += "): ";
    diagnostic.reason += error.reason;
    return diagnostic;
}

ClassifyResult failure(const DecodedInsn& insn, const char* code,
                       std::string form, std::string reason,
                       std::string module, std::optional<guest_ea> fn_ea) {
    Diagnostic diagnostic =
        base_diagnostic(std::move(module), fn_ea, insn.ea);
    diagnostic.code = code;
    if (!insn.mnemonic.empty()) {
        diagnostic.mnemonic = insn.mnemonic;
    }
    if (!form.empty()) {
        diagnostic.form = std::move(form);
    }
    diagnostic.reason = "[" + format_ea(insn.ea) + "] " + std::move(reason);
    if (!insn.mnemonic.empty()) {
        diagnostic.reason += " (mnemonic=" + insn.mnemonic + ")";
    }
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

bool is_frame_register(const Reg& reg) {
    return is_esp(reg) || is_ebp(reg);
}

bool operand_uses_frame_register(const Operand& operand) {
    if (operand.kind == OperandKind::Reg) {
        return operand.reg.cls == RegClass::Gpr32 &&
               is_frame_register(operand.reg);
    }
    if (operand.kind == OperandKind::Mem) {
        const bool base_is_frame =
            operand.mem.has_base && operand.mem.base.cls == RegClass::Gpr32 &&
            is_frame_register(operand.mem.base);
        const bool index_is_frame =
            operand.mem.has_index && operand.mem.index.cls == RegClass::Gpr32 &&
            is_frame_register(operand.mem.index);
        return base_is_frame || index_is_frame;
    }
    return false;
}

bool instruction_uses_frame_register(const DecodedInsn& insn) {
    for (u8 i = 0; i < insn.operand_count && i < 3; ++i) {
        if (operand_uses_frame_register(insn.operands[i])) {
            return true;
        }
    }
    return false;
}

// ESP/EBP reads/writes/addresses are allowed only in the structural forms
// recognized here (design 03 §2.3 row 10 / §5.1). Any other visible use is
// gen.esp_unsupported, even when the opcode itself would otherwise be a value
// form.
bool is_recognized_frame_structure(const DecodedInsn& insn) {
    switch (insn.op) {
        case Op::Push:
            return insn.operand_count == 1 && is_gpr32(insn.operands[0]) &&
                   is_ebp(insn.operands[0].reg);
        case Op::Pop:
            return insn.operand_count == 1 && is_gpr32(insn.operands[0]) &&
                   is_ebp(insn.operands[0].reg);
        case Op::Mov:
            if (insn.operand_count != 2 || !is_gpr32(insn.operands[0]) ||
                !is_gpr32(insn.operands[1])) {
                return false;
            }
            return (is_ebp(insn.operands[0].reg) && is_esp(insn.operands[1].reg)) ||
                   (is_esp(insn.operands[0].reg) && is_ebp(insn.operands[1].reg));
        case Op::Sub: {
            if (insn.operand_count != 2 || !is_gpr32(insn.operands[0]) ||
                !is_esp(insn.operands[0].reg)) {
                return false;
            }
            const Operand& src = insn.operands[1];
            return src.kind == OperandKind::Imm && src.width_bits == 32 &&
                   !src.imm_relative &&
                   (src.imm_width_bits == 8 || src.imm_width_bits == 32);
        }
        case Op::Leave:
        case Op::Ret:
            // No visible ESP/EBP operands; their hidden frame effects are
            // structural by definition.
            return true;
        default:
            return false;
    }
}

bool is_logical_binary(Op op) {
    return op == Op::And || op == Op::Or || op == Op::Xor || op == Op::Test;
}

FlagsMask condition_reads(Cond cond) {
    switch (cond) {
        case Cond::O:
        case Cond::No:
            return kFlagOf;
        case Cond::B:
        case Cond::Ae:
            return kFlagCf;
        case Cond::E:
        case Cond::Ne:
            return kFlagZf;
        case Cond::Be:
        case Cond::A:
            return kFlagCf | kFlagZf;
        case Cond::S:
        case Cond::Ns:
            return kFlagSf;
        case Cond::P:
        case Cond::Np:
            return kFlagPf;
        case Cond::L:
        case Cond::Ge:
            return kFlagSf | kFlagOf;
        case Cond::Le:
        case Cond::G:
            return kFlagZf | kFlagSf | kFlagOf;
        case Cond::None:
            return 0;
    }
    return 0;
}

std::string prefix_reason(const DecodedInsn& insn) {
    std::string parts;
    auto append = [&parts](const char* part) {
        if (!parts.empty()) {
            parts += ", ";
        }
        parts += part;
    };
    if (insn.lock) append("lock");
    if (insn.rep == 0xF2) append("repne");
    if (insn.rep == 0xF3) append("rep");
    switch (insn.seg_override) {
        case SegOverride::Cs: append("seg:cs"); break;
        case SegOverride::Ss: append("seg:ss"); break;
        case SegOverride::Ds: append("seg:ds"); break;
        case SegOverride::Es: append("seg:es"); break;
        case SegOverride::Fs: append("seg:fs"); break;
        case SegOverride::Gs: append("seg:gs"); break;
        case SegOverride::None: break;
    }
    if (insn.operand_size_override) append("operand-size(66)");
    if (insn.address_size_override) append("address-size(67)");
    if (insn.has_other_prefix) append("unknown-prefix");
    if (parts.empty() && insn.legacy_prefix_count != 0) {
        append("legacy-prefix");
    }
    return parts;
}

std::string operand_form(const Operand& operand) {
    switch (operand.kind) {
        case OperandKind::Reg:
            switch (operand.reg.cls) {
                case RegClass::Gpr8: return "r8";
                case RegClass::Gpr16: return "r16";
                case RegClass::Gpr32: return "r32";
                case RegClass::Gpr64: return "r64";
                case RegClass::Xmm: return "xmm";
                case RegClass::Mm: return "mm";
                case RegClass::St: return "st";
                case RegClass::Segment: return "seg";
                case RegClass::Flags: return "flags";
                case RegClass::Ip: return "ip";
                default: return "reg";
            }
        case OperandKind::Imm: return "imm" + std::to_string(operand.imm_width_bits);
        case OperandKind::Mem: return "mem" + std::to_string(operand.width_bits);
        case OperandKind::Pointer: return "ptr";
        case OperandKind::None: return "none";
    }
    return "unknown";
}

std::string form_summary(const DecodedInsn& insn) {
    std::string summary = insn.mnemonic.empty() ? "instruction" : insn.mnemonic;
    for (u8 i = 0; i < insn.operand_count && i < 3; ++i) {
        summary += (i == 0 ? " " : ",") + operand_form(insn.operands[i]);
    }
    return summary;
}


// V2 probe-only simple-frame memory operand: 32-bit [ebp+disp] read with a
// positive, 4-byte-aligned displacement >= 8 (EBP+4 is the return address and
// EBP+0 is the saved frame pointer), no index register, 32-bit addressing.
bool v2_arg_slot_operand(const Operand& operand, u32* out_disp) {
    if (operand.kind != OperandKind::Mem || operand.width_bits != 32) {
        return false;
    }
    const MemOperand& mem = operand.mem;
    if (!mem.has_base || mem.has_index) {
        return false;
    }
    if (mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    if (mem.address_width_bits != 32 || !mem.has_disp) {
        return false;
    }
    if (mem.disp < 8 || mem.disp > 0x7FFFFFFF) {
        return false;
    }
    if ((mem.disp % 4) != 0) {
        return false;
    }
    if (out_disp != nullptr) {
        *out_disp = static_cast<u32>(mem.disp);
    }
    return true;
}

// V2 memory-scope general guest memory read: [base+disp] with a non-frame
// 32-bit GPR base, no index register, 32-bit address width, a signed 32-bit
// displacement (0 when absent), and the requested element width (32 for
// mov/arithmetic, 8 for the byte-only movzx form). The displacement is
// returned normalized as a u32 so generated code does 32-bit wrapping EA
// arithmetic.
bool v2_memory_read_operand_width(const Operand& operand, u32* out_disp,
                                  u8 element_width_bits) {
    if (operand.kind != OperandKind::Mem ||
        operand.width_bits != element_width_bits) {
        return false;
    }
    const MemOperand& mem = operand.mem;
    if (!mem.has_base || mem.has_index) {
        return false;
    }
    if (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8) {
        return false;
    }
    if (mem.base.index == static_cast<u8>(Gpr32::Esp) ||
        mem.base.index == static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    if (mem.address_width_bits != 32) {
        return false;
    }
    const std::int64_t disp = mem.has_disp ? mem.disp : 0;
    if (disp < -2147483648LL || disp > 2147483647LL) {
        return false;
    }
    if (out_disp != nullptr) {
        *out_disp = static_cast<u32>(static_cast<std::int32_t>(disp));
    }
    return true;
}

bool v2_memory_read_operand_impl(const Operand& operand, u32* out_disp) {
    return v2_memory_read_operand_width(operand, out_disp, 32);
}

bool v2_memory_read8_operand_impl(const Operand& operand, u32* out_disp) {
    return v2_memory_read_operand_width(operand, out_disp, 8);
}

// V2 memory uses: mov r32,[ebp+arg] and div [ebp+arg] only. A memory write
// (mov [ebp+arg],r32) or any other memory base is deliberately not a valid V2
// use and is reported as ESP/EBP-unsupported or form-unsupported accordingly.
bool is_v2_frame_memory_use(const DecodedInsn& insn) {
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        return is_gpr32(dst) && !is_frame_register(dst.reg) &&
               v2_arg_slot_operand(src, nullptr);
    }
    if (insn.op == Op::Div && insn.operand_count == 1) {
        return v2_arg_slot_operand(insn.operands[0], nullptr);
    }
    return false;
}

bool is_v2_writable_value_gpr(const Operand& operand) {
    return is_gpr32(operand) && !is_frame_register(operand.reg) &&
           (operand.reg.index == static_cast<u8>(Gpr32::Eax) ||
            operand.reg.index == static_cast<u8>(Gpr32::Ecx) ||
            operand.reg.index == static_cast<u8>(Gpr32::Edx));
}

}  // namespace

Diagnostic diagnostic_from_decode_error(const DecodeError& error,
                                        std::string module,
                                        std::optional<guest_ea> fn_ea) {
    return diagnostic_from_decode_error_impl(error, std::move(module), fn_ea);
}

ClassifyResult classify_v1(const DecodedInsn& insn, std::string module,
                           std::optional<guest_ea> fn_ea) {
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       "unrecognized ESP/EBP read/write/address use; ESP/EBP "
                       "must be part of a recognized structural form (push/pop "
                       "ebp, mov ebp,esp, mov esp,ebp, sub esp,imm, leave, ret)",
                       std::move(module), fn_ea);
    }

    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Sbb || insn.op == Op::Neg || insn.op == Op::Lea ||
        insn.op == Op::Shl || insn.op == Op::Shr || insn.op == Op::Inc ||
        insn.op == Op::Shld ||
        insn.op == Op::Cdq) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       "decoded instruction is not in the S0a normalized op table; "
                       "no V1 role exists",
                       std::move(module), fn_ea);
    }

    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       "non-legacy instruction encoding is not supported by S0a",
                       std::move(module), fn_ea);
    }

    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       "legacy prefixes are outside the S0a table: [" +
                           prefix_reason(insn) + "]",
                       std::move(module), fn_ea);
    }

    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return failure(insn, kDiagCodeFormUnsupported, "width",
                       "S0a requires a 32-bit guest address/stack width",
                       std::move(module), fn_ea);
    }

    switch (insn.op) {
        case Op::Nop: {
            if (insn.operand_count != 0 || insn.length != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "only the single-byte 0x90 nop is in the S0a table; "
                               "multi-byte/operand-bearing NOP forms are rejected",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Push: {
            if (insn.operand_count != 1 ||
                !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a only allows push ebp (32-bit), not other "
                               "push operands/forms",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);
        }

        case Op::Pop: {
            if (insn.operand_count != 1 ||
                !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a only allows pop ebp (32-bit), not other "
                               "pop operands/forms",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);
        }

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "mov requires exactly two operands in S0a",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a mov destination must be a 32-bit GPR; memory "
                               "and 8/16-bit destinations are rejected",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   "S0a mov source register must be a 32-bit GPR",
                                   std::move(module), fn_ea);
                }
                if (is_ebp(dst.reg) && is_esp(src.reg)) {
                    return success(InsnRole::Structural,
                                   StructuralKind::SetFrameBase);
                }
                if (is_esp(dst.reg) && is_ebp(src.reg)) {
                    return success(InsnRole::Structural,
                                   StructuralKind::RestoreStack);
                }
                if (is_frame_register(dst.reg) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                                   "unrecognized ESP/EBP value mov; only mov ebp,esp "
                                   "and mov esp,ebp are structural forms",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (src.imm_width_bits != 32 || src.width_bits != 32 ||
                    src.imm_relative) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   "S0a mov r32,imm requires a non-relative 32-bit "
                                   "immediate normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                if (is_frame_register(dst.reg)) {
                    return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                                   "unrecognized ESP/EBP value mov destination",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           "S0a mov accepts only r32,r32 and r32,imm; memory "
                           "forms and other operand kinds are rejected",
                           std::move(module), fn_ea);
        }

        case Op::Movzx:
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           "movzx is outside the V1 table (only the V2 memory "
                           "scope accepts movzx r32, byte ptr [base+disp])",
                           std::move(module), fn_ea);

        case Op::Sar:
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           "sar is outside the V1 table (only the V3 CFG "
                           "probe scope accepts sar r32, imm8)",
                           std::move(module), fn_ea);

        case Op::Div:
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           "div is outside the V1 table (V2 simple-frame "
                           "handles only div with an EBP stack-argument "
                           "divisor)",
                           std::move(module), fn_ea);

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test: {
            if (insn.op == Op::Sub && is_recognized_frame_structure(insn)) {
                // Standard frame allocation: the guest ESP update is stripped
                // by structure handling, but x86 SUB still defines the six
                // arithmetic flags. Record them as facts rather than silently
                // treating the instruction as flag-free.
                FlagsFacts flags;
                flags.written = kArithmeticFlags;
                return success(InsnRole::Structural, StructuralKind::SubEspImm,
                               flags);
            }
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a binary value forms require exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a value destination must be a 32-bit GPR; memory "
                               "and 8/16-bit forms are rejected",
                               std::move(module), fn_ea);
            }
            if (is_frame_register(dst.reg) ||
                (src.kind == OperandKind::Reg && is_frame_register(src.reg))) {
                return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                               "unrecognized ESP/EBP value operation; ESP/EBP "
                               "reads/writes must be structural",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   "S0a value source register must be a 32-bit GPR",
                                   std::move(module), fn_ea);
                }
            } else if (src.kind == OperandKind::Imm) {
                if (src.width_bits != 32 || src.imm_relative ||
                    !(src.imm_width_bits == 8 || src.imm_width_bits == 32)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   "S0a r32,imm forms require an 8- or 32-bit "
                                   "immediate normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
            } else {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a accepts only r32,r32 and r32,imm; memory "
                               "operands are rejected",
                               std::move(module), fn_ea);
            }

            FlagsFacts flags;
            if (is_logical_binary(insn.op)) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            } else {
                flags.written = kArithmeticFlags;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Leave: {
            if (insn.operand_count != 0) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "leave must have no visible operands",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::Leave);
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
                                   "S0a accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           "S0a accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Jmp: {
            if (insn.operand_count != 1 || insn.branch != BranchKind::Direct ||
                !insn.branch_target.has_value() ||
                insn.operands[0].kind != OperandKind::Imm ||
                !insn.operands[0].imm_relative ||
                insn.operands[0].width_bits != 32 ||
                !(insn.operands[0].imm_width_bits == 8 ||
                  insn.operands[0].imm_width_bits == 32)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a only allows direct jmp rel8/rel32; indirect "
                               "register/memory jumps and other forms are rejected",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Jcc: {
            if (insn.cond == Cond::None || insn.operand_count != 1 ||
                insn.branch != BranchKind::Direct ||
                !insn.branch_target.has_value() ||
                insn.operands[0].kind != OperandKind::Imm ||
                !insn.operands[0].imm_relative ||
                insn.operands[0].width_bits != 32 ||
                !(insn.operands[0].imm_width_bits == 8 ||
                  insn.operands[0].imm_width_bits == 32)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "S0a only allows direct jcc rel8/rel32 with a known "
                               "condition",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.read = condition_reads(insn.cond);
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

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
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   "instruction form is not handled by the S0a classifier",
                   std::move(module), fn_ea);
}


bool v2_simple_frame_arg_slot(const Operand& operand, u32* ebp_disp) {
    return v2_arg_slot_operand(operand, ebp_disp);
}

namespace {

ClassifyResult classify_v2_impl(const DecodedInsn& insn, std::string module,
                                std::optional<guest_ea> fn_ea,
                                bool memory_scope) {
    const std::string scope_name =
        memory_scope ? "V2 memory" : "V2 simple frame";
    // ESP/EBP uses must be either a V2 frame structure or one of the closed
    // V2 stack-argument memory reads. Anything else is loud.
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope_name + " has an unrecognized ESP/EBP use; only "
                       "push ebp / mov ebp,esp / pop ebp / ret and the closed "
                       "[ebp+positive] stack-argument reads are allowed",
                       std::move(module), fn_ea);
    }

    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Sbb || insn.op == Op::Neg || insn.op == Op::Lea ||
        insn.op == Op::Shl || insn.op == Op::Shr || insn.op == Op::Inc ||
        insn.op == Op::Shld ||
        insn.op == Op::Cdq) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope_name +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table",
                       std::move(module), fn_ea);
    }

    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope_name +
                           " does not support non-legacy instruction encodings",
                       std::move(module), fn_ea);
    }

    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope_name + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
                       std::move(module), fn_ea);
    }

    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return failure(insn, kDiagCodeFormUnsupported, "width",
                       scope_name +
                           " requires a 32-bit guest address/stack width",
                       std::move(module), fn_ea);
    }

    switch (insn.op) {
        case Op::Nop: {
            if (insn.operand_count != 0 || insn.length != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name +
                                   " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Push: {
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name + " only allows push ebp (32-bit)",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);
        }

        case Op::Pop: {
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name + " only allows pop ebp (32-bit)",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);
        }

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name +
                                   " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (src.kind == OperandKind::Mem) {
                const bool is_arg_slot = v2_arg_slot_operand(src, nullptr);
                const bool is_general_read =
                    memory_scope && v2_memory_read_operand_impl(src, nullptr);
                if (!is_v2_writable_value_gpr(dst) ||
                    (!is_arg_slot && !is_general_read)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        memory_scope
                            ? "V2 memory only allows mov r32,[ebp+positive] "
                              "stack-argument reads and 32-bit [base+disp] "
                              "guest memory reads; memory writes, locals, "
                              "indexed reads and other bases are rejected"
                            : "V2 simple frame only allows mov "
                              "r32,[ebp+positive] stack-argument reads; "
                              "memory writes, locals and other bases are "
                              "rejected",
                        std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (dst.kind == OperandKind::Mem) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name + " has no guest memory writes",
                               std::move(module), fn_ea);
            }
            if (!is_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "V2 mov destination must be a 32-bit GPR; memory "
                               "and 8/16-bit destinations are rejected",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   scope_name +
                                       " mov source register must be a 32-bit "
                                       "GPR",
                                   std::move(module), fn_ea);
                }
                if (is_ebp(dst.reg) && is_esp(src.reg)) {
                    return success(InsnRole::Structural,
                                   StructuralKind::SetFrameBase);
                }
                if (is_esp(dst.reg) && is_ebp(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope_name +
                                       " requires the standard pop ebp epilogue; "
                                       "mov esp,ebp is outside the closed table",
                                   std::move(module), fn_ea);
                }
                if (is_frame_register(dst.reg) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                                   scope_name +
                                       " has an unrecognized ESP/EBP value mov",
                                   std::move(module), fn_ea);
                }
                if (!is_v2_writable_value_gpr(dst)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   scope_name +
                                       " limits writes to EAX/ECX/EDX",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (src.imm_width_bits != 32 || src.width_bits != 32 ||
                    src.imm_relative) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   scope_name +
                                       " mov r32,imm requires a non-relative "
                                       "32-bit immediate normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                if (is_frame_register(dst.reg)) {
                    return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                                   "unrecognized ESP/EBP value mov destination",
                                   std::move(module), fn_ea);
                }
                if (!is_v2_writable_value_gpr(dst)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   scope_name +
                                       " limits writes to EAX/ECX/EDX",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           memory_scope
                               ? "V2 memory mov accepts only r32,r32, r32,imm, "
                                 "r32,[ebp+positive] stack-argument reads and "
                                 "r32,[base+disp] guest memory reads"
                               : "V2 mov accepts only r32,r32, r32,imm and "
                                 "r32,[ebp+positive] stack-argument reads",
                           std::move(module), fn_ea);
        }

        case Op::Sar: {
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope_name +
                               " does not support sar; the V3 CFG probe scope "
                               "owns it",
                           std::move(module), fn_ea);
        }

        case Op::Movzx: {
            if (!memory_scope) {
                return failure(insn, kDiagCodeFormUnsupported,
                               form_summary(insn),
                               "V2 simple frame does not support movzx; the "
                               "byte movzx form belongs to the V2 memory/"
                               "V2 I64/V2 Shift/V3 CFG scopes",
                               std::move(module), fn_ea);
            }
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported,
                               form_summary(insn),
                               "V2 memory movzx requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported,
                               form_summary(insn),
                               "V2 memory movzx destination must be a 32-bit "
                               "EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand_impl(src, nullptr)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    "V2 memory only allows movzx r32, byte ptr [base+disp] "
                    "with a non-frame 32-bit base and no index; other movzx "
                    "element widths, register sources and other bases are "
                    "rejected",
                    std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor: {
            if (is_recognized_frame_structure(insn)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name +
                                   " requires the standard push ebp / mov "
                                   "ebp,esp / pop ebp epilogue; sub esp and "
                                   "mov esp,ebp are rejected",
                               std::move(module), fn_ea);
            }
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name +
                                   " binary value forms require exactly two "
                                   "operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_gpr32(dst) || !is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope_name +
                                   " value writes are limited to 32-bit "
                                   "EAX/ECX/EDX; memory destinations and "
                                   "8/16-bit forms are rejected",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   scope_name +
                                       " value source register must be a 32-bit "
                                       "non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (src.kind == OperandKind::Imm) {
                if (src.width_bits != 32 || src.imm_relative ||
                    !(src.imm_width_bits == 8 || src.imm_width_bits == 32)) {
                    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                                   scope_name +
                                       " r32,imm forms require an 8- or 32-bit "
                                       "immediate normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
            } else if (src.kind == OperandKind::Mem && memory_scope &&
                       v2_memory_read_operand_impl(src, nullptr)) {
                // 32-bit general guest memory source read.
            } else {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    memory_scope
                        ? "V2 memory value forms accept only r32,r32, "
                          "r32,imm and r32,[base+disp] guest memory reads"
                        : "V2 value forms accept only r32,r32 and r32,imm",
                    std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = is_logical_binary(insn.op) ? kLogicFlags : kArithmeticFlags;
            if (is_logical_binary(insn.op)) {
                flags.undefined = kFlagAf;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Div: {
            if (memory_scope) {
                return failure(insn, kDiagCodeFormUnsupported,
                               form_summary(insn),
                               "V2 memory does not support div; its closed "
                               "table has only guest memory reads",
                               std::move(module), fn_ea);
            }
            if (insn.operand_count != 1 || insn.operands[0].kind != OperandKind::Mem ||
                !v2_arg_slot_operand(insn.operands[0], nullptr)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               "V2 simple frame only allows div with a 32-bit "
                               "[ebp+positive] stack-argument divisor",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.undefined = kArithmeticFlags;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Cmp:
        case Op::Test: {
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope_name +
                               " rejects cmp/test (no flag consumers in this "
                               "straight-line leaf)",
                           std::move(module), fn_ea);
        }

        case Op::Leave: {
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope_name +
                               " requires the standard pop ebp epilogue; "
                               "leave is rejected",
                           std::move(module), fn_ea);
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
                                   scope_name +
                                       " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope_name + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Jmp:
        case Op::Jcc: {
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope_name +
                               " is straight-line; branches and indirect "
                               "control transfers are rejected",
                           std::move(module), fn_ea);
        }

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
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   memory_scope
                       ? "instruction form is not handled by the V2 memory "
                         "classifier"
                       : "instruction form is not handled by the V2 simple-frame "
                         "classifier",
                   std::move(module), fn_ea);
}


// ---- Probe-only V2 flag straight-line scope helpers ------------------------
//
// This scope is distinct from V1/V2 simple-frame/V2 memory. It is the minimal
// straight-line extension needed for a flag consumer (sbb reads CF) without a
// CFG: standard EBP frame, two EBP stack args, read-only 32-bit memory
// operands in mov/cmp/test, cmp/test/sbb/neg, LEA arithmetic, and mov.

bool is_v2_flag_nonframe_gpr32(const Operand& operand) {
    return is_gpr32(operand) && !is_frame_register(operand.reg);
}

bool is_v2_flag_imm32(const Operand& src) {
    return src.kind == OperandKind::Imm && src.width_bits == 32 &&
           !src.imm_relative &&
           (src.imm_width_bits == 8 || src.imm_width_bits == 32);
}

// A read-only 32-bit memory operand: either a standard [ebp+positive]
// stack-argument slot or the V2 memory [base+disp] general read shape.
bool is_v2_flag_memory_read(const Operand& operand) {
    return v2_arg_slot_operand(operand, nullptr) ||
           v2_memory_read_operand_impl(operand, nullptr);
}

// Any valid use of an EBP stack slot in this scope is read-only: a mov r32
// source, or a cmp/test operand. The form checks below still validate the
// complete instruction.
bool is_v2_flag_frame_memory_use(const DecodedInsn& insn) {
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        return is_gpr32(dst) && !is_frame_register(dst.reg) &&
               src.kind == OperandKind::Mem &&
               v2_arg_slot_operand(src, nullptr);
    }
    if ((insn.op == Op::Cmp || insn.op == Op::Test) &&
        insn.operand_count == 2) {
        for (u8 i = 0; i < 2; ++i) {
            const Operand& operand = insn.operands[i];
            if (operand.kind == OperandKind::Mem &&
                v2_arg_slot_operand(operand, nullptr)) {
                return true;
            }
        }
    }
    return false;
}

// LEA is accepted only as 32-bit arithmetic over non-frame 32-bit GPRs plus
// a signed 32-bit constant displacement. It is never a guest memory read and
// never records an address-taken fact. At least one arithmetic term (base,
// index, or displacement) must be present.
bool is_v2_flag_lea_source(const Operand& operand) {
    if (operand.kind != OperandKind::Mem || operand.width_bits != 32) {
        return false;
    }
    const MemOperand& mem = operand.mem;
    if (mem.address_width_bits != 32) {
        return false;
    }
    if (!mem.has_base && !mem.has_index && !mem.has_disp) {
        return false;
    }
    if (mem.has_base) {
        if (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8 ||
            is_frame_register(mem.base)) {
            return false;
        }
    }
    if (mem.has_index) {
        if (mem.index.cls != RegClass::Gpr32 || mem.index.index >= 8 ||
            is_frame_register(mem.index)) {
            return false;
        }
        if (mem.scale != 1 && mem.scale != 2 && mem.scale != 4 &&
            mem.scale != 8) {
            return false;
        }
    }
    const std::int64_t disp = mem.has_disp ? mem.disp : 0;
    if (disp < -2147483648LL || disp > 2147483647LL) {
        return false;
    }
    return true;
}

}  // namespace

bool v2_memory_read_operand(const Operand& operand, u32* disp) {
    return v2_memory_read_operand_impl(operand, disp);
}

bool v2_memory_read8_operand(const Operand& operand, u32* disp) {
    return v2_memory_read8_operand_impl(operand, disp);
}

ClassifyResult classify_v2_simple_frame(const DecodedInsn& insn,
                                        std::string module,
                                        std::optional<guest_ea> fn_ea) {
    return classify_v2_impl(insn, std::move(module), fn_ea, false);
}

ClassifyResult classify_v2_memory(const DecodedInsn& insn,
                                  std::string module,
                                  std::optional<guest_ea> fn_ea) {
    return classify_v2_impl(insn, std::move(module), fn_ea, true);
}

ClassifyResult classify_v2_flag(const DecodedInsn& insn, std::string module,
                                std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 flag";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_flag_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and the closed read-only [ebp+positive] stack-"
                           "argument uses are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Shl || insn.op == Op::Shr || insn.op == Op::Inc ||
        insn.op == Op::Shld ||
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
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp (32-bit)",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);

        case Op::Pop:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp (32-bit)",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " has no guest memory writes",
                               std::move(module), fn_ea);
            }
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_flag_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (src.width_bits != 32 || src.imm_width_bits != 32 ||
                    src.imm_relative) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a non-relative "
                                           "32-bit immediate normalized to 32 "
                                           "bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (!is_v2_flag_memory_read(src)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " mov source memory must be a read-only 32-bit "
                            "[ebp+positive] stack slot or [base+disp] read with "
                            "a non-frame base and no index",
                        std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " rejects this mov form", std::move(module),
                           fn_ea);
        }

        case Op::Cmp:
        case Op::Test: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " cmp/test requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const bool dst_is_mem = dst.kind == OperandKind::Mem;
            if (dst_is_mem) {
                if (!is_v2_flag_memory_read(dst)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " cmp/test memory destination must be a read-only "
                            "32-bit [ebp+positive] stack slot or [base+disp] "
                            "read with a non-frame base and no index",
                        std::move(module), fn_ea);
                }
            } else if (!is_v2_flag_nonframe_gpr32(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " cmp/test destination must be a 32-bit "
                                       "non-frame GPR or a read-only 32-bit "
                                       "memory operand",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_flag_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " cmp/test source register must be a "
                                           "32-bit non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (src.kind == OperandKind::Imm) {
                if (!is_v2_flag_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " cmp/test r32,imm requires an 8- or "
                                           "32-bit non-relative immediate "
                                           "normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
            } else if (src.kind == OperandKind::Mem) {
                if (dst_is_mem) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " cmp/test has no memory-memory form",
                                   std::move(module), fn_ea);
                }
                if (!is_v2_flag_memory_read(src)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " cmp/test memory source must be a read-only "
                            "32-bit [ebp+positive] stack slot or [base+disp] "
                            "read with a non-frame base and no index",
                        std::move(module), fn_ea);
                }
            } else {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " rejects this cmp/test source",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            if (insn.op == Op::Test) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            } else {
                flags.written = kArithmeticFlags;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Sbb: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " sbb requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " sbb destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_flag_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " sbb source register must be a "
                                           "32-bit non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (src.kind == OperandKind::Imm) {
                if (!is_v2_flag_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " sbb r32,imm requires an 8- or "
                                           "32-bit non-relative immediate "
                                           "normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
            } else {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " sbb accepts only r32,r32 and r32,imm",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.read = kFlagCf;
            flags.written = kArithmeticFlags;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Neg: {
            if (insn.operand_count != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " neg requires exactly one operand",
                               std::move(module), fn_ea);
            }
            if (!is_v2_writable_value_gpr(insn.operands[0])) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " neg destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kArithmeticFlags;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Lea: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " lea requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " lea destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (!is_v2_flag_lea_source(src)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " lea is accepted only as 32-bit arithmetic "
                        "(base + index*scale + disp) with non-frame GPRs and a "
                        "signed 32-bit constant displacement; it is not a "
                        "memory read or address-taking form",
                    std::move(module), fn_ea);
            }
            // LEA writes no flags and reads no memory.
            return success(InsnRole::Direct, StructuralKind::None);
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Movzx:
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Sar:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Div:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (straight-line flag "
                       "scope: no branches/calls/memory writes/add-sub-logic/"
                       "div/movzx/locals/FP/SSE/MMX/EH)",
                   std::move(module), fn_ea);
}


// ---- Probe-only V2 I64 straight-line scope helpers ------------------------
//
// This scope is distinct from V1/V2 simple-frame/V2 memory/V2 flag/V3. It is
// the minimal straight-line extension needed for a real function whose
// semantic return is EDX:EAX (I64) and which assembles a 64-bit value with
// mov/movzx/cdq/shl/shld/or while saving/restoring the callee-saved ESI/EDI.

namespace {

bool is_v2_i64_writable_gpr(const Operand& operand) {
    if (!is_gpr32(operand) || is_frame_register(operand.reg)) {
        return false;
    }
    return operand.reg.index != static_cast<u8>(Gpr32::Ebx);
}

bool is_v2_i64_callee_saved(const Reg& reg) {
    return reg.cls == RegClass::Gpr32 &&
           (reg.index == static_cast<u8>(Gpr32::Esi) ||
            reg.index == static_cast<u8>(Gpr32::Edi));
}

bool is_v2_i64_nonframe_gpr32(const Operand& operand) {
    return is_gpr32(operand) && !is_frame_register(operand.reg);
}

bool is_v2_i64_imm8_count(const Operand& operand) {
    return operand.kind == OperandKind::Imm && !operand.imm_relative &&
           operand.width_bits == 8 && operand.imm_width_bits == 8;
}

bool is_v2_i64_imm32(const Operand& operand) {
    return operand.kind == OperandKind::Imm && !operand.imm_relative &&
           operand.width_bits == 32 && operand.imm_width_bits == 32;
}

bool is_v2_i64_imm32_or_narrow(const Operand& operand) {
    return operand.kind == OperandKind::Imm && !operand.imm_relative &&
           operand.width_bits == 32 &&
           (operand.imm_width_bits == 8 || operand.imm_width_bits == 32);
}

// Only a read-only [ebp+positive] stack-argument read may use EBP in this
// scope (the frame forms themselves are recognized separately).
bool is_v2_i64_frame_memory_use(const DecodedInsn& insn) {
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        return is_gpr32(dst) && !is_frame_register(dst.reg) &&
               src.kind == OperandKind::Mem &&
               v2_arg_slot_operand(src, nullptr);
    }
    return false;
}

}  // namespace

ClassifyResult classify_v2_i64(const DecodedInsn& insn, std::string module,
                               std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 I64";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_i64_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and the closed read-only [ebp+positive] stack-"
                           "argument uses are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Shr || insn.op == Op::Inc) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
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
            if (is_v2_i64_callee_saved(insn.operands[0].reg)) {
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
            if (is_v2_i64_callee_saved(insn.operands[0].reg)) {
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
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " has no guest memory writes",
                               std::move(module), fn_ea);
            }
            if (!is_v2_i64_writable_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_i64_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a non-relative "
                                           "32-bit immediate normalized to 32 "
                                           "bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_arg_slot_operand(src, nullptr) ||
                    v2_memory_read_operand_impl(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " mov source memory must be a read-only 32-bit "
                        "[ebp+positive] stack-argument slot or a read-only "
                        "32-bit [base+disp] guest memory read",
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
            if (!is_v2_i64_writable_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " movzx destination must be a 32-bit "
                                   "non-frame EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand_impl(src, nullptr)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " movzx accepts only byte ptr [base+disp] with a "
                        "non-frame 32-bit base and no index",
                    std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Cdq: {
            if (insn.operand_count != 0) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " cdq has no explicit operands",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Shl: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " shl requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& count = insn.operands[1];
            if (!is_v2_i64_writable_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " shl destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (!is_v2_i64_imm8_count(count)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only accepts shl r32, imm8",
                               std::move(module), fn_ea);
            }
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            FlagsFacts flags;
            if (masked != 0u) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Shld: {
            if (insn.operand_count != 3) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " shld requires exactly three operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            const Operand& count = insn.operands[2];
            if (!is_v2_i64_writable_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " shld destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (!is_v2_i64_nonframe_gpr32(src)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " shld source must be a 32-bit non-frame "
                                       "GPR",
                               std::move(module), fn_ea);
            }
            if (!is_v2_i64_imm8_count(count)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only accepts shld r32, r32, imm8",
                               std::move(module), fn_ea);
            }
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            FlagsFacts flags;
            if (masked != 0u) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Or: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " or requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_i64_writable_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " or destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX/ESI/EDI GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_i64_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " or source register must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (!is_v2_i64_imm32_or_narrow(src)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " or accepts only r32,r32 and r32,imm",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test:
        case Op::Sar:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Div:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (straight-line I64 "
                       "scope: no branches/calls/memory writes/div/FP/SSE/MMX/"
                       "EH)",
                   std::move(module), fn_ea);
}

ClassifyResult classify_v2_shift(const DecodedInsn& insn, std::string module,
                                 std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 shift";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_i64_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and the closed read-only [ebp+positive] stack-"
                           "argument uses are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Shr || insn.op == Op::Inc) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);

        case Op::Pop:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " has no guest memory writes",
                               std::move(module), fn_ea);
            }
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_i64_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a non-relative "
                                           "32-bit immediate normalized to 32 "
                                           "bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_arg_slot_operand(src, nullptr) ||
                    v2_memory_read_operand_impl(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " mov source memory must be a read-only 32-bit "
                        "[ebp+positive] stack-argument slot or a read-only "
                        "32-bit [base+disp] guest memory read",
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
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " movzx destination must be a 32-bit "
                                   "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind != OperandKind::Mem ||
                !v2_memory_read8_operand_impl(src, nullptr)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " movzx accepts only byte ptr [base+disp] with a "
                        "non-frame 32-bit base and no index",
                    std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
        }

        case Op::Shl: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " shl requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& count = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " shl destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (!is_v2_i64_imm8_count(count)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only accepts shl r32, imm8",
                               std::move(module), fn_ea);
            }
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            FlagsFacts flags;
            if (masked != 0u) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Or: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " or requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " or destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_v2_i64_nonframe_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " or source register must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (!is_v2_i64_imm32_or_narrow(src)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " or accepts only r32,r32 and r32,imm",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Xor:
        case Op::Cdq:
        case Op::Shld:
        case Op::Cmp:
        case Op::Test:
        case Op::Sar:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Div:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (straight-line "
                       "memory+shift scope: no branches/calls/memory writes/"
                       "div/FP/SSE/MMX/EH)",
                   std::move(module), fn_ea);
}

// Probe-only V2 FP leaf scope. See classify.h for the closed table and
// diagnostics. This function reuses the repository's existing frame/operand
// predicates and does not relax any older scope.
namespace {

bool is_v2_fp_frame_memory_use(const DecodedInsn& insn) {
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        if (is_gpr32(dst) && !is_frame_register(dst.reg) &&
            src.kind == OperandKind::Mem &&
            v2_arg_slot_operand(src, nullptr)) {
            return true;
        }
        if (dst.kind == OperandKind::Mem &&
            v2_arg_slot_operand(dst, nullptr) && is_gpr32(src) &&
            !is_frame_register(src.reg)) {
            return true;
        }
        return false;
    }
    if (insn.op == Op::Fld && insn.operand_count == 1 &&
        insn.operands[0].kind == OperandKind::Mem &&
        v2_arg_slot_operand(insn.operands[0], nullptr)) {
        return true;
    }
    return false;
}

}  // namespace

ClassifyResult classify_v2_fp(const DecodedInsn& insn, std::string module,
                              std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 FP";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_fp_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and closed [ebp+positive] stack-argument slot "
                           "reads/writes plus fld dword [ebp+arg] are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Unclassified || insn.op == Op::Call || insn.op == Op::Shr ||
        insn.op == Op::Inc) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);

        case Op::Pop:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                if (!v2_arg_slot_operand(dst, nullptr) || !is_gpr32(src) ||
                    is_frame_register(src.reg)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " only allows mov [ebp+positive],r32 to a stack-"
                            "argument slot (modeled as a local; not guest "
                            "memory); other memory writes are rejected",
                        std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a "
                                           "non-relative 32-bit immediate "
                                           "normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_arg_slot_operand(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " mov source memory must be a read-only [ebp+positive] "
                        "stack-argument slot; general guest memory reads and "
                        "writes are rejected",
                    std::move(module), fn_ea);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " rejects this mov form", std::move(module),
                           fn_ea);
        }

        case Op::And:
        case Op::Or: {
            const char* op_text = insn.op == Op::And ? "and" : "or";
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " " + op_text +
                                   " requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " " + op_text +
                                   " destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " " + op_text +
                                       " source register must be a 32-bit "
                                       "non-frame GPR",
                                   std::move(module), fn_ea);
                }
            } else if (!is_v2_i64_imm32_or_narrow(src)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " " + op_text +
                                   " accepts only r32,r32 and r32,imm",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Fld: {
            if (insn.operand_count != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " fld requires exactly one operand",
                               std::move(module), fn_ea);
            }
            const Operand& src = insn.operands[0];
            if (src.kind != OperandKind::Mem || src.width_bits != 32 ||
                !v2_arg_slot_operand(src, nullptr)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " only accepts fld dword ptr [ebp+positive] (a 32-bit "
                        "stack-argument slot); qword/tbyte, st(i), fldcw, x87 "
                        "arithmetic and other x87 forms are rejected",
                    std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Add:
        case Op::Sub:
        case Op::Xor:
        case Op::Movzx:
        case Op::Sar:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Div:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (probe-only V2 FP leaf "
                       "scope: no branches/calls/memory writes/general memory/"
                       "locals/div/FP arithmetic/fenv/SSE/MMX/EH)",
                   std::move(module), fn_ea);
}

// Probe-only V2 write/zeroing leaf scope. See classify.h for the closed table
// and diagnostics. This function reuses the repository's existing frame and
// operand predicates and does not relax any older scope.
namespace {

// The only EBP-relative memory use accepted by V2 write is the read-only
// stack-argument slot `mov r32,[ebp+positive]`. The guest memory write is
// `[base+disp]` with a non-frame base and does not touch EBP.
bool is_v2_write_frame_memory_use(const DecodedInsn& insn) {
    if (insn.op == Op::Mov && insn.operand_count == 2) {
        const Operand& dst = insn.operands[0];
        const Operand& src = insn.operands[1];
        return is_gpr32(dst) && !is_frame_register(dst.reg) &&
               src.kind == OperandKind::Mem &&
               v2_arg_slot_operand(src, nullptr);
    }
    return false;
}

}  // namespace

ClassifyResult classify_v2_write(const DecodedInsn& insn, std::string module,
                                 std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 write";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_write_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and the closed read-only [ebp+8] stack-"
                           "argument read are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Shr || insn.op == Op::Inc) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);

        case Op::Pop:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand_impl(dst, &disp) ||
                    !is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " only allows mov [base+disp],r32 guest memory "
                            "writes with a non-frame 32-bit base and no index; "
                            "other memory destinations are rejected",
                        std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a "
                                           "non-relative 32-bit immediate "
                                           "normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_arg_slot_operand(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " mov source memory must be the read-only "
                        "[ebp+positive] stack-argument slot; general guest "
                        "memory reads are rejected",
                    std::move(module), fn_ea);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " rejects this mov form", std::move(module),
                           fn_ea);
        }

        case Op::Xor: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " xor requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst) || src.kind != OperandKind::Reg ||
                !is_gpr32(src) || dst.reg.index != src.reg.index) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " only accepts the zeroing idiom xor r,r on a 32-bit "
                        "non-frame EAX/ECX/EDX GPR; other xor forms are rejected",
                    std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Movzx:
        case Op::Sar:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Div:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (probe-only V2 write "
                       "scope: no branches/calls/general reads/div/FP/SSE/EH)",
                   std::move(module), fn_ea);
}

ClassifyResult classify_v2_write_read(const DecodedInsn& insn,
                                      std::string module,
                                      std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 write-read";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_write_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and the closed read-only [ebp+positive] stack-"
                           "argument read are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Shr || insn.op == Op::Inc) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);

        case Op::Pop:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand_impl(dst, &disp) ||
                    !is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " only allows mov [base+disp],r32 guest memory "
                            "writes with a non-frame 32-bit base and no index; "
                            "other memory destinations are rejected",
                        std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a "
                                           "non-relative 32-bit immediate "
                                           "normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_arg_slot_operand(src, nullptr) ||
                    v2_memory_read_operand_impl(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " mov source memory must be the read-only "
                        "[ebp+positive] stack-argument slot or a 32-bit "
                        "[base+disp] guest memory read with a non-frame base "
                        "and no index",
                    std::move(module), fn_ea);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " rejects this mov form", std::move(module),
                           fn_ea);
        }

        case Op::Xor: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " xor requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst) || src.kind != OperandKind::Reg ||
                !is_gpr32(src) || dst.reg.index != src.reg.index) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " only accepts the zeroing idiom xor r,r on a 32-bit "
                        "non-frame EAX/ECX/EDX GPR; other xor forms are rejected",
                    std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Movzx:
        case Op::Sar:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Div:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (probe-only V2 "
                       "write-read stdcall copy scope: no branches/calls/CFG/"
                       "div/FP/SSE/EH/locals/LEA)",
                   std::move(module), fn_ea);
}

ClassifyResult classify_v2_this(const DecodedInsn& insn, std::string module,
                                std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 thiscall";
    if (instruction_uses_frame_register(insn) &&
        !is_recognized_frame_structure(insn) &&
        !is_v2_write_frame_memory_use(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " has an unrecognized ESP/EBP use; only the standard "
                           "frame and the closed read-only [ebp+positive] stack-"
                           "argument read are allowed",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Shr || insn.op == Op::Inc) {
        return failure(insn, kDiagCodeOpUnclassified, "op",
                       scope +
                           " has no role for a decoded instruction outside the "
                           "S0a normalized op table (calls and other forms are "
                           "not supported)",
                       std::move(module), fn_ea);
    }
    if (insn.encoding != InstructionEncoding::Legacy) {
        return failure(insn, kDiagCodeFormUnsupported, "encoding",
                       scope + " does not support non-legacy instruction "
                               "encodings",
                       std::move(module), fn_ea);
    }
    if (insn.legacy_prefix_count != 0 || insn.lock || insn.rep != 0 ||
        insn.seg_override != SegOverride::None || insn.operand_size_override ||
        insn.address_size_override || insn.has_other_prefix) {
        return failure(insn, kDiagCodeFormUnsupported, "prefix",
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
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
                               scope + " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Push:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows push ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PushEbp);

        case Op::Pop:
            if (insn.operand_count != 1 || !is_gpr32(insn.operands[0]) ||
                !is_ebp(insn.operands[0].reg)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only allows pop ebp",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Structural, StructuralKind::PopEbp);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (dst.kind == OperandKind::Reg && src.kind == OperandKind::Reg &&
                is_gpr32(dst) && is_gpr32(src) && is_ebp(dst.reg) &&
                is_esp(src.reg)) {
                return success(InsnRole::Structural,
                               StructuralKind::SetFrameBase);
            }
            if (dst.kind == OperandKind::Mem) {
                u32 disp = 0;
                if (!v2_memory_read_operand_impl(dst, &disp) ||
                    !is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(
                        insn, kDiagCodeFormUnsupported, form_summary(insn),
                        scope +
                            " only allows mov [base+disp],r32 guest memory "
                            "writes with a non-frame 32-bit base and no index; "
                            "other memory destinations are rejected",
                        std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov destination must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_gpr32(src) || is_frame_register(src.reg)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov source must be a 32-bit "
                                           "non-frame GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope + " mov r32,imm requires a "
                                           "non-relative 32-bit immediate "
                                           "normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Mem) {
                if (v2_arg_slot_operand(src, nullptr)) {
                    return success(InsnRole::Direct, StructuralKind::None);
                }
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " mov source memory must be the read-only "
                        "[ebp+positive] stack-argument slot; general guest "
                        "memory reads are rejected",
                    std::move(module), fn_ea);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " rejects this mov form", std::move(module),
                           fn_ea);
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Movzx:
        case Op::Sar:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Div:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Leave:
        case Op::Fld:
        case Op::Shr:
        case Op::Inc:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (probe-only V2 thiscall "
                       "scope: no branches/calls/general reads/div/FP/SSE/EH/"
                       "locals/LEA)",
                       std::move(module), fn_ea);
}

ClassifyResult classify_v2_fastcall(const DecodedInsn& insn,
                                    std::string module,
                                    std::optional<guest_ea> fn_ea) {
    const std::string scope = "V2 fastcall";
    // Frameless, no-stack scope: any visible ESP/EBP use is rejected. The
    // structural frame forms (push/pop ebp, mov ebp,esp, sub esp, leave) are
    // rejected below as unsupported forms; ret is the only structural form.
    if (instruction_uses_frame_register(insn)) {
        return failure(insn, kDiagCodeEspUnsupported, form_summary(insn),
                       scope +
                           " is frameless and has no stack: ESP/EBP operands "
                           "are rejected",
                       std::move(module), fn_ea);
    }
    if (insn.op == Op::Fld || insn.op == Op::Unclassified || insn.op == Op::Call ||
        insn.op == Op::Sbb || insn.op == Op::Neg || insn.op == Op::Lea ||
        insn.op == Op::Shl || insn.op == Op::Shld || insn.op == Op::Cdq) {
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
                       scope + " rejects legacy prefixes: [" +
                           prefix_reason(insn) + "]",
                       std::move(module), fn_ea);
    }
    if (insn.address_width_bits != 32 || insn.stack_width_bits != 32) {
        return failure(insn, kDiagCodeFormUnsupported, "width",
                       scope + " requires a 32-bit guest address/stack width",
                       std::move(module), fn_ea);
    }

    auto is_fastcall_gpr32 = [](const Operand& operand) {
        return is_v2_writable_value_gpr(operand);
    };
    auto is_fastcall_value_source = [&](const Operand& src) {
        if (src.kind == OperandKind::Reg) {
            return is_fastcall_gpr32(src);
        }
        if (src.kind == OperandKind::Imm) {
            return src.width_bits == 32 && !src.imm_relative &&
                   (src.imm_width_bits == 8 || src.imm_width_bits == 32);
        }
        return false;
    };
    auto is_fastcall_condition = [](Cond cond) {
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
    };
    auto is_direct_branch_form = [](const DecodedInsn& branch) {
        return branch.operand_count == 1 &&
               branch.branch == BranchKind::Direct &&
               branch.branch_target.has_value() &&
               branch.operands[0].kind == OperandKind::Imm &&
               branch.operands[0].imm_relative &&
               branch.operands[0].width_bits == 32 &&
               (branch.operands[0].imm_width_bits == 8 ||
                branch.operands[0].imm_width_bits == 32);
    };

    switch (insn.op) {
        case Op::Nop:
            if (insn.operand_count != 0 || insn.length != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " only accepts the single-byte 0x90 nop",
                               std::move(module), fn_ea);
            }
            return success(InsnRole::Direct, StructuralKind::None);

        case Op::Mov: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " mov requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " mov destination must be a 32-bit "
                                   "non-frame EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (src.kind == OperandKind::Reg) {
                if (!is_fastcall_gpr32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope +
                                       " mov source must be a 32-bit "
                                       "non-frame EAX/ECX/EDX GPR",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            if (src.kind == OperandKind::Imm) {
                if (!is_v2_i64_imm32(src)) {
                    return failure(insn, kDiagCodeFormUnsupported,
                                   form_summary(insn),
                                   scope +
                                       " mov r32,imm requires a non-relative "
                                       "32-bit immediate normalized to 32 bits",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Direct, StructuralKind::None);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope +
                               " has no guest memory operands; mov accepts "
                               "only r32,r32 and r32,imm32",
                           std::move(module), fn_ea);
        }

        case Op::Xor: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " xor requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst) || src.kind != OperandKind::Reg ||
                !is_fastcall_gpr32(src) || dst.reg.index != src.reg.index) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " only accepts the zeroing idiom xor r,r on a 32-bit "
                        "non-frame EAX/ECX/EDX GPR; other xor forms are rejected",
                    std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Test: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " test requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_fastcall_gpr32(dst) || !is_fastcall_value_source(src)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " test accepts only a 32-bit non-frame EAX/ECX/EDX "
                        "destination and an r32/imm8/imm32 source",
                    std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.written = kLogicFlags;
            flags.undefined = kFlagAf;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Inc: {
            if (insn.operand_count != 1) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " inc requires exactly one operand",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " inc accepts only a 32-bit non-frame EAX/ECX/EDX GPR "
                        "operand",
                    std::move(module), fn_ea);
            }
            // INC writes PF/AF/ZF/SF/OF but leaves CF unchanged (Intel SDM);
            // it is not ADD r32,1. Only CF/ZF are tracked as condition flags
            // in this scope, so CF is deliberately absent from written.
            FlagsFacts flags;
            flags.written = kArithmeticFlags & ~kFlagCf;
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::And:
        case Op::Add: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " and/add require exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& src = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst) ||
                !is_fastcall_value_source(src)) {
                return failure(
                    insn, kDiagCodeFormUnsupported, form_summary(insn),
                    scope +
                        " and/add accept only a 32-bit non-frame EAX/ECX/EDX "
                        "destination and an r32/imm8/imm32 source",
                    std::move(module), fn_ea);
            }
            FlagsFacts flags;
            if (insn.op == Op::And) {
                flags.written = kLogicFlags;
                flags.undefined = kFlagAf;
            } else {
                flags.written = kArithmeticFlags;
            }
            return success(InsnRole::Direct, StructuralKind::None, flags);
        }

        case Op::Shr: {
            if (insn.operand_count != 2) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " shr requires exactly two operands",
                               std::move(module), fn_ea);
            }
            const Operand& dst = insn.operands[0];
            const Operand& count = insn.operands[1];
            if (!is_v2_writable_value_gpr(dst)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " shr destination must be a 32-bit non-frame "
                                   "EAX/ECX/EDX GPR",
                               std::move(module), fn_ea);
            }
            if (count.kind != OperandKind::Imm || count.imm_relative ||
                count.width_bits != 8 || count.imm_width_bits != 8) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope + " only accepts shr r32, imm8",
                               std::move(module), fn_ea);
            }
            const u32 masked = static_cast<u32>(count.imm) & 0x1Fu;
            FlagsFacts flags;
            if (masked != 0u) {
                // SHR writes CF (last bit shifted out) and ZF (result == 0).
                // The other flags are outside this scope's CF/ZF-only consumers.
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
            if (!is_fastcall_condition(insn.cond) ||
                !is_direct_branch_form(insn)) {
                return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                               scope +
                                   " only accepts direct jcc rel8/rel32 for "
                                   "CF/ZF conditions b/ae/e/ne/be/a; other "
                                   "conditions are unsupported",
                               std::move(module), fn_ea);
            }
            FlagsFacts flags;
            flags.read = condition_reads(insn.cond);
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
                                   scope + " accepts ret and ret imm16 only",
                                   std::move(module), fn_ea);
                }
                return success(InsnRole::Structural, StructuralKind::RetImm);
            }
            return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                           scope + " accepts ret and ret imm16 only",
                           std::move(module), fn_ea);
        }

        case Op::Push:
        case Op::Pop:
        case Op::Leave:
        case Op::Sub:
        case Op::Or:
        case Op::Movzx:
        case Op::Sar:
        case Op::Shl:
        case Op::Shld:
        case Op::Cdq:
        case Op::Div:
        case Op::Cmp:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Fld:
        case Op::Unclassified:
        case Op::Call:
            break;
    }

    return failure(insn, kDiagCodeFormUnsupported, form_summary(insn),
                   scope +
                       " rejects this instruction form (probe-only V2 fastcall "
                       "frameless CFG scope: no EBP/stack/memory/call/FP/SSE/"
                       "MMX/EBX/callee-saved)",
                   std::move(module), fn_ea);
}


}  // namespace age::engine::codegen
