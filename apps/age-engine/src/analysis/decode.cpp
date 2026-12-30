// Module 03 S0a: Zydis-backed x86-32 decoder.
//
// Mode is ZYDIS_MACHINE_MODE_LEGACY_32 / ZYDIS_STACK_WIDTH_32: the guest is a
// standalone 32-bit PE image, not a 32-bit compatibility sub-mode of long mode.
// Zydis is a build-time dependency only; no Zydis type appears in the IR or in
// any public header.
#include "analysis/decode.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace age::engine::codegen {
namespace {

constexpr ZydisMachineMode kMachineMode = ZYDIS_MACHINE_MODE_LEGACY_32;
constexpr ZydisStackWidth kStackWidth = ZYDIS_STACK_WIDTH_32;

Reg map_register(ZydisRegister reg) {
    if (reg == ZYDIS_REGISTER_NONE) {
        return {};
    }
    const ZydisRegisterClass cls = ZydisRegisterGetClass(reg);
    const ZyanI8 id = ZydisRegisterGetId(reg);
    const u8 index = id >= 0 ? static_cast<u8>(id) : 0;
    switch (cls) {
        case ZYDIS_REGCLASS_GPR8: return {RegClass::Gpr8, index};
        case ZYDIS_REGCLASS_GPR16: return {RegClass::Gpr16, index};
        case ZYDIS_REGCLASS_GPR32: return {RegClass::Gpr32, index};
        case ZYDIS_REGCLASS_GPR64: return {RegClass::Gpr64, index};
        case ZYDIS_REGCLASS_X87: return {RegClass::St, index};
        case ZYDIS_REGCLASS_MMX: return {RegClass::Mm, index};
        case ZYDIS_REGCLASS_XMM: return {RegClass::Xmm, index};
        case ZYDIS_REGCLASS_SEGMENT: return {RegClass::Segment, index};
        case ZYDIS_REGCLASS_FLAGS: return {RegClass::Flags, index};
        case ZYDIS_REGCLASS_IP: return {RegClass::Ip, index};
        default: return {RegClass::Other, index};
    }
}

// 32-bit GPR index for a 32/16/8-bit register alias (EAX..EDI), or -1 when
// the register is not a general-purpose register. GPR8 ids 4..7 are
// AH/CH/DH/BH and alias EAX/ECX/EDX/EBX.
int map_gpr32_index(ZydisRegister reg) {
    if (reg == ZYDIS_REGISTER_NONE) {
        return -1;
    }
    const ZydisRegisterClass cls = ZydisRegisterGetClass(reg);
    const ZyanI8 id = ZydisRegisterGetId(reg);
    if (id < 0) {
        return -1;
    }
    switch (cls) {
        case ZYDIS_REGCLASS_GPR32:
            return id < 8 ? static_cast<int>(id) : -1;
        case ZYDIS_REGCLASS_GPR16:
            return id < 8 ? static_cast<int>(id) : -1;
        case ZYDIS_REGCLASS_GPR8:
            if (id < 4) return static_cast<int>(id);
            if (id < 8) return static_cast<int>(id) - 4;
            return -1;
        default:
            return -1;
    }
}

bool action_reads(ZydisOperandActions actions) {
    return (actions & ZYDIS_OPERAND_ACTION_MASK_READ) != 0;
}

bool action_writes(ZydisOperandActions actions) {
    return (actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0;
}

bool is_fp_or_vector_category(ZydisInstructionCategory category) {
    switch (category) {
        case ZYDIS_CATEGORY_X87_ALU:
        case ZYDIS_CATEGORY_FCMOV:
        case ZYDIS_CATEGORY_MMX:
        case ZYDIS_CATEGORY_SSE:
        case ZYDIS_CATEGORY_AVX:
        case ZYDIS_CATEGORY_AVX2:
        case ZYDIS_CATEGORY_AVX2GATHER:
        case ZYDIS_CATEGORY_AVX512:
        case ZYDIS_CATEGORY_AVX512_4FMAPS:
        case ZYDIS_CATEGORY_AVX512_4VNNIW:
        case ZYDIS_CATEGORY_AVX512_BITALG:
        case ZYDIS_CATEGORY_AVX512_VBMI:
        case ZYDIS_CATEGORY_AVX512_VP2INTERSECT:
        case ZYDIS_CATEGORY_AVX_IFMA:
        case ZYDIS_CATEGORY_FMA4:
        case ZYDIS_CATEGORY_VFMA:
        case ZYDIS_CATEGORY_VAES:
        case ZYDIS_CATEGORY_VPCLMULQDQ:
        case ZYDIS_CATEGORY_AES:
        case ZYDIS_CATEGORY_PCLMULQDQ:
        case ZYDIS_CATEGORY_GFNI:
        case ZYDIS_CATEGORY_SHA:
        case ZYDIS_CATEGORY_SHA512:
        case ZYDIS_CATEGORY_FP16:
            return true;
        default:
            return false;
    }
}

bool is_fp_or_vector_register(ZydisRegister reg) {
    if (reg == ZYDIS_REGISTER_NONE) {
        return false;
    }
    const ZydisRegisterClass cls = ZydisRegisterGetClass(reg);
    return cls == ZYDIS_REGCLASS_X87 || cls == ZYDIS_REGCLASS_MMX ||
           cls == ZYDIS_REGCLASS_XMM || cls == ZYDIS_REGCLASS_YMM ||
           cls == ZYDIS_REGCLASS_ZMM;
}

SegOverride map_segment(ZydisRegister reg) {
    if (reg == ZYDIS_REGISTER_NONE) {
        return SegOverride::None;
    }
    if (ZydisRegisterGetClass(reg) != ZYDIS_REGCLASS_SEGMENT) {
        return SegOverride::None;
    }
    switch (ZydisRegisterGetId(reg)) {
        case 0: return SegOverride::Es;
        case 1: return SegOverride::Cs;
        case 2: return SegOverride::Ss;
        case 3: return SegOverride::Ds;
        case 4: return SegOverride::Fs;
        case 5: return SegOverride::Gs;
        default: return SegOverride::None;
    }
}

OperandVisibility map_visibility(ZydisOperandVisibility visibility) {
    switch (visibility) {
        case ZYDIS_OPERAND_VISIBILITY_EXPLICIT: return OperandVisibility::Explicit;
        case ZYDIS_OPERAND_VISIBILITY_IMPLICIT: return OperandVisibility::Implicit;
        case ZYDIS_OPERAND_VISIBILITY_HIDDEN: return OperandVisibility::Hidden;
        default: return OperandVisibility::Unknown;
    }
}

InstructionEncoding map_encoding(ZydisInstructionEncoding encoding) {
    switch (encoding) {
        case ZYDIS_INSTRUCTION_ENCODING_LEGACY: return InstructionEncoding::Legacy;
        case ZYDIS_INSTRUCTION_ENCODING_3DNOW: return InstructionEncoding::ThreeDNow;
        case ZYDIS_INSTRUCTION_ENCODING_XOP: return InstructionEncoding::Xop;
        case ZYDIS_INSTRUCTION_ENCODING_VEX: return InstructionEncoding::Vex;
        case ZYDIS_INSTRUCTION_ENCODING_EVEX: return InstructionEncoding::Evex;
        case ZYDIS_INSTRUCTION_ENCODING_MVEX: return InstructionEncoding::Mvex;
        default: return InstructionEncoding::Other;
    }
}

u8 immediate_encoding_width(ZydisOperandEncoding encoding) {
    switch (encoding) {
        case ZYDIS_OPERAND_ENCODING_UIMM8:
        case ZYDIS_OPERAND_ENCODING_SIMM8:
        case ZYDIS_OPERAND_ENCODING_JIMM8:
            return 8;
        case ZYDIS_OPERAND_ENCODING_UIMM16:
        case ZYDIS_OPERAND_ENCODING_SIMM16:
        case ZYDIS_OPERAND_ENCODING_JIMM16:
            return 16;
        case ZYDIS_OPERAND_ENCODING_UIMM32:
        case ZYDIS_OPERAND_ENCODING_SIMM32:
        case ZYDIS_OPERAND_ENCODING_JIMM32:
            return 32;
        case ZYDIS_OPERAND_ENCODING_UIMM64:
        case ZYDIS_OPERAND_ENCODING_SIMM64:
        case ZYDIS_OPERAND_ENCODING_JIMM64:
            return 64;
        default:
            return 0;
    }
}

// Conditional-branch mnemonics as emitted by Zydis (Intel spelling aliases:
// JZ/JNZ, JNB, JNBE, JNL, JNLE).
Cond map_condition(ZydisMnemonic mnemonic) {
    switch (mnemonic) {
        case ZYDIS_MNEMONIC_JO: return Cond::O;
        case ZYDIS_MNEMONIC_JNO: return Cond::No;
        case ZYDIS_MNEMONIC_JB: return Cond::B;
        case ZYDIS_MNEMONIC_JNB: return Cond::Ae;
        case ZYDIS_MNEMONIC_JZ: return Cond::E;
        case ZYDIS_MNEMONIC_JNZ: return Cond::Ne;
        case ZYDIS_MNEMONIC_JBE: return Cond::Be;
        case ZYDIS_MNEMONIC_JNBE: return Cond::A;
        case ZYDIS_MNEMONIC_JS: return Cond::S;
        case ZYDIS_MNEMONIC_JNS: return Cond::Ns;
        case ZYDIS_MNEMONIC_JP: return Cond::P;
        case ZYDIS_MNEMONIC_JNP: return Cond::Np;
        case ZYDIS_MNEMONIC_JL: return Cond::L;
        case ZYDIS_MNEMONIC_JNL: return Cond::Ge;
        case ZYDIS_MNEMONIC_JLE: return Cond::Le;
        case ZYDIS_MNEMONIC_JNLE: return Cond::G;
        default: return Cond::None;
    }
}

// SETcc mnemonics as emitted by Zydis. Kept separate from the Jcc table so a
// normalized SETcc never enters the branch/CFG paths.
Cond map_setcc_condition(ZydisMnemonic mnemonic) {
    switch (mnemonic) {
        case ZYDIS_MNEMONIC_SETO: return Cond::O;
        case ZYDIS_MNEMONIC_SETNO: return Cond::No;
        case ZYDIS_MNEMONIC_SETB: return Cond::B;
        case ZYDIS_MNEMONIC_SETNB: return Cond::Ae;
        case ZYDIS_MNEMONIC_SETZ: return Cond::E;
        case ZYDIS_MNEMONIC_SETNZ: return Cond::Ne;
        case ZYDIS_MNEMONIC_SETBE: return Cond::Be;
        case ZYDIS_MNEMONIC_SETNBE: return Cond::A;
        case ZYDIS_MNEMONIC_SETS: return Cond::S;
        case ZYDIS_MNEMONIC_SETNS: return Cond::Ns;
        case ZYDIS_MNEMONIC_SETP: return Cond::P;
        case ZYDIS_MNEMONIC_SETNP: return Cond::Np;
        case ZYDIS_MNEMONIC_SETL: return Cond::L;
        case ZYDIS_MNEMONIC_SETNL: return Cond::Ge;
        case ZYDIS_MNEMONIC_SETLE: return Cond::Le;
        case ZYDIS_MNEMONIC_SETNLE: return Cond::G;
        default: return Cond::None;
    }
}

Op map_op(const ZydisDecodedInstruction& instruction) {
    if (map_condition(instruction.mnemonic) != Cond::None) {
        return Op::Jcc;
    }
    if (map_setcc_condition(instruction.mnemonic) != Cond::None) {
        return Op::Setcc;
    }
    switch (instruction.mnemonic) {
        case ZYDIS_MNEMONIC_NOP: return Op::Nop;
        case ZYDIS_MNEMONIC_PUSH: return Op::Push;
        case ZYDIS_MNEMONIC_POP: return Op::Pop;
        case ZYDIS_MNEMONIC_MOV: return Op::Mov;
        case ZYDIS_MNEMONIC_MOVZX: return Op::Movzx;
        case ZYDIS_MNEMONIC_ADD: return Op::Add;
        // Only the listed mnemonics are normalized; the unified classifier
        // decides acceptance and rejects other forms loudly.
        case ZYDIS_MNEMONIC_INC: return Op::Inc;
        case ZYDIS_MNEMONIC_DEC: return Op::Dec;
        case ZYDIS_MNEMONIC_SUB: return Op::Sub;
        case ZYDIS_MNEMONIC_AND: return Op::And;
        case ZYDIS_MNEMONIC_OR: return Op::Or;
        case ZYDIS_MNEMONIC_XOR: return Op::Xor;
        case ZYDIS_MNEMONIC_SAR: return Op::Sar;
        case ZYDIS_MNEMONIC_SHR: return Op::Shr;
        case ZYDIS_MNEMONIC_SHL: return Op::Shl;
        case ZYDIS_MNEMONIC_SHLD: return Op::Shld;
        // 32-bit rotate/double-shift forms; RCL stays Unclassified.
        case ZYDIS_MNEMONIC_ROL: return Op::Rol;
        case ZYDIS_MNEMONIC_ROR: return Op::Ror;
        case ZYDIS_MNEMONIC_SHRD: return Op::Shrd;
        case ZYDIS_MNEMONIC_RCR: return Op::Rcr;
        // Scalar flag / table / sign-extension instructions normalized for
        // the body emitter.
        case ZYDIS_MNEMONIC_SAHF: return Op::Sahf;
        case ZYDIS_MNEMONIC_XLAT: return Op::Xlat;
        case ZYDIS_MNEMONIC_BT: return Op::Bt;
        case ZYDIS_MNEMONIC_BTS: return Op::Bts;
        case ZYDIS_MNEMONIC_BTR: return Op::Btr;
        case ZYDIS_MNEMONIC_BTC: return Op::Btc;
        case ZYDIS_MNEMONIC_CWDE: return Op::Cwde;
        case ZYDIS_MNEMONIC_CBW: return Op::Cbw;
        case ZYDIS_MNEMONIC_CWD: return Op::Cwd;
        case ZYDIS_MNEMONIC_BSWAP: return Op::Bswap;
        // S2a normalized ops. Only these mnemonics are normalized; unsupported
        // forms (8/16-bit imul, 8/16-bit adc, movsx to 16-bit, ...) are left
        // for the emitter to reject as manual instead of being guessed.
        case ZYDIS_MNEMONIC_NOT: return Op::Not;
        case ZYDIS_MNEMONIC_IMUL: return Op::Imul;
        case ZYDIS_MNEMONIC_ADC: return Op::Adc;
        case ZYDIS_MNEMONIC_MOVSX: return Op::Movsx;
        case ZYDIS_MNEMONIC_CDQ: return Op::Cdq;
        case ZYDIS_MNEMONIC_DIV: return Op::Div;
        case ZYDIS_MNEMONIC_IDIV: return Op::Idv;
        case ZYDIS_MNEMONIC_MUL: return Op::Mul;
        // Only STOSD is normalized; stosb/stosw and other string mnemonics
        // stay Unclassified and are rejected.
        case ZYDIS_MNEMONIC_STOSD: return Op::Stosd;
        case ZYDIS_MNEMONIC_CMP: return Op::Cmp;
        case ZYDIS_MNEMONIC_TEST: return Op::Test;
        case ZYDIS_MNEMONIC_SBB: return Op::Sbb;
        case ZYDIS_MNEMONIC_NEG: return Op::Neg;
        case ZYDIS_MNEMONIC_LEA: return Op::Lea;
        // Only FLD is normalized; other x87 mnemonics (fldz/fldcw/fadd/...)
        // stay Unclassified and are rejected.
        case ZYDIS_MNEMONIC_FLD: return Op::Fld;
        case ZYDIS_MNEMONIC_LEAVE: return Op::Leave;
        case ZYDIS_MNEMONIC_JMP: return Op::Jmp;
        // 03-S2a: CALL is normalized; the shared validator accepts only the
        // direct 32-bit relative form and rejects indirect/far calls loudly.
        case ZYDIS_MNEMONIC_CALL: return Op::Call;
        case ZYDIS_MNEMONIC_RET:
            // Zydis uses the same RET mnemonic for near and far returns; only
            // the near forms 0xC2/0xC3 are in the S0a table. Far returns stay
            // unclassified (loud rejection, not a silently mistaken ret).
            return (instruction.opcode == 0xCA || instruction.opcode == 0xCB)
                       ? Op::Unclassified
                       : Op::Ret;
        // `int3` is a legal noreturn terminal instruction; the unified
        // classifier accepts only the single-byte CC breakpoint encoding.
        case ZYDIS_MNEMONIC_INT3: return Op::Int3;
        default: return Op::Unclassified;
    }
}

// Structural control-flow fact (see FlowClass in ir.h). Uses Zydis's
// instruction category + branch type (+ a few mnemonics for trap/stop forms);
// attributes are not used because ZYDIS_ATTRIB has no far-branch/control-flow
// bit. This is independent of the normalized Op table: far CALL/JMP keep
// Op::Call/Op::Jmp but are not near transfers and must fail closed.
FlowClass map_flow(const ZydisDecodedInstruction& instruction, Op op) {
    const ZydisInstructionCategory category = instruction.meta.category;
    const ZydisBranchType branch_type = instruction.meta.branch_type;
    const bool far_branch = branch_type == ZYDIS_BRANCH_TYPE_FAR;
    const bool no_branch_type = branch_type == ZYDIS_BRANCH_TYPE_NONE;

    switch (category) {
        case ZYDIS_CATEGORY_CALL:
            if (!far_branch && !no_branch_type && op == Op::Call) {
                return FlowClass::Call;
            }
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_UNCOND_BR:
            // Near jmp only. far jmp is FAR; xabort is UNCOND_BR with no branch
            // type and must stay fail-closed (not a jmp).
            if (!far_branch && !no_branch_type && op == Op::Jmp) {
                return FlowClass::Jump;
            }
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_COND_BR:
            // Normalized near jcc only; loop/loope/loopne/jcxz/jecxz and
            // xbegin/xend are COND_BR but are not Op::Jcc.
            if (op == Op::Jcc) {
                return FlowClass::Conditional;
            }
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_RET:
            // ret / ret imm16 are Op::Ret; retf and iret* are Unclassified or
            // FAR and must fail closed.
            if (!far_branch && op == Op::Ret) {
                return FlowClass::Return;
            }
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_INTERRUPT:
            if (op == Op::Int3) return FlowClass::Trap;
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_SYSCALL:
        case ZYDIS_CATEGORY_SYSRET:
        case ZYDIS_CATEGORY_UINTR:
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_VTX:
            // VMCALL/VMLAUNCH/VMRESUME/VMXOFF are control transfers not
            // represented by the normalized Op table: fail closed.
            return FlowClass::Unsupported;
        case ZYDIS_CATEGORY_SYSTEM:
            // hlt stops the flow; VMMCALL (SYSTEM category) is a control
            // transfer too. Other SYSTEM-category instructions are not control
            // transfers for the extent walker.
            if (instruction.mnemonic == ZYDIS_MNEMONIC_HLT ||
                instruction.mnemonic == ZYDIS_MNEMONIC_VMMCALL) {
                return FlowClass::Unsupported;
            }
            return FlowClass::None;
        case ZYDIS_CATEGORY_MISC:
            // ud0/ud1/ud2 raise an invalid-opcode fault: fail closed.
            if (instruction.mnemonic == ZYDIS_MNEMONIC_UD0 ||
                instruction.mnemonic == ZYDIS_MNEMONIC_UD1 ||
                instruction.mnemonic == ZYDIS_MNEMONIC_UD2) {
                return FlowClass::Unsupported;
            }
            return FlowClass::None;
        default:
            return FlowClass::None;
    }
}

void copy_bytes(const std::span<const u8> bytes, DecodeError* error) {
    const std::size_t count =
        std::min<std::size_t>(bytes.size(), kMaxInstructionLength);
    error->byte_count = static_cast<u8>(count);
    if (count != 0) {
        std::memcpy(error->bytes.data(), bytes.data(), count);
    }
}

DecodeResult make_error(const DecodeErrorKind kind, guest_ea ea,
                        const std::span<const u8> bytes, u32 status,
                        std::optional<std::string> mnemonic, std::string reason) {
    DecodeError error;
    error.kind = kind;
    error.ea = ea;
    error.backend_status = status;
    error.mnemonic = std::move(mnemonic);
    error.reason = std::move(reason);
    copy_bytes(bytes, &error);
    DecodeResult result;
    result.error = std::move(error);
    return result;
}

}  // namespace

DecodeResult decode_instruction(std::span<const u8> bytes, guest_ea ea) {
    if (bytes.empty()) {
        return make_error(DecodeErrorKind::EmptyInput, ea, bytes, 0, std::nullopt,
                          "no guest bytes available at instruction EA");
    }

    ZydisDecoder decoder;
    const ZyanStatus init_status =
        ZydisDecoderInit(&decoder, kMachineMode, kStackWidth);
    if (ZYAN_FAILED(init_status)) {
        return make_error(DecodeErrorKind::BackendInitFailed, ea, bytes, init_status,
                          std::nullopt,
                          "ZydisDecoderInit(LEGACY_32, STACK_WIDTH_32) failed; "
                          "this is a build-tool/configuration failure, not an instruction error");
    }

    ZydisDecodedInstruction instruction{};
    ZydisDecodedOperand zoperands[ZYDIS_MAX_OPERAND_COUNT] = {};
    const ZyanStatus status =
        ZydisDecoderDecodeFull(&decoder, bytes.data(), bytes.size(), &instruction,
                               zoperands);
    if (ZYAN_FAILED(status)) {
        DecodeErrorKind kind = DecodeErrorKind::InvalidEncoding;
        if (status == ZYDIS_STATUS_NO_MORE_DATA) {
            kind = DecodeErrorKind::Truncated;
        } else if (status == ZYDIS_STATUS_INSTRUCTION_TOO_LONG) {
            kind = DecodeErrorKind::InstructionTooLong;
        }
        char ea_text[16];
        std::snprintf(ea_text, sizeof(ea_text), "%08X",
                      static_cast<unsigned>(ea));
        std::string reason =
            std::string("instruction decode failed at 0x") + ea_text +
            " (kind=" + decode_error_kind_name(kind) +
            "); available bytes are insufficient, invalid, or longer than the x86 maximum";
        DecodeResult result = make_error(kind, ea, bytes, status, std::nullopt,
                                         std::move(reason));
        result.error->reason += " (zydis_status=0x";
        char status_text[16];
        std::snprintf(status_text, sizeof(status_text), "%08X",
                      static_cast<unsigned>(status));
        result.error->reason += status_text;
        result.error->reason += ")";
        return result;
    }

    if (instruction.length == 0 ||
        instruction.length > kMaxInstructionLength ||
        instruction.length > bytes.size()) {
        return make_error(DecodeErrorKind::Truncated, ea, bytes, status, std::nullopt,
                          "decoder returned an invalid instruction length for the "
                          "supplied buffer");
    }

    const char* mnemonic_text = ZydisMnemonicGetString(instruction.mnemonic);
    std::optional<std::string> mnemonic;
    if (mnemonic_text != nullptr) {
        mnemonic = mnemonic_text;
    }

    if (instruction.operand_count_visible > 3) {
        std::string reason =
            "instruction has " +
            std::to_string(static_cast<unsigned>(instruction.operand_count_visible)) +
            " visible operands; the S0a IR holds at most 3 and refuses to truncate";
        return make_error(DecodeErrorKind::UnsupportedOperandCount, ea, bytes, status,
                          mnemonic, std::move(reason));
    }

    DecodedInsn out;
    out.ea = ea;
    out.length = instruction.length;
    std::memcpy(out.raw.data(), bytes.data(), instruction.length);
    out.op = map_op(instruction);
    out.flow = map_flow(instruction, out.op);
    if (out.op == Op::Int3 &&
        !(out.length == 1 && out.raw[0] == 0xCCu)) {
        // Longer INT3 spellings (e.g. CD 03) are not the CC breakpoint; fail
        // closed until a form-specific lowering exists.
        out.flow = FlowClass::Unsupported;
    }
    if (mnemonic) {
        out.mnemonic = *mnemonic;
    }
    out.operand_width_bits = instruction.operand_width;
    out.address_width_bits = instruction.address_width;
    out.stack_width_bits = instruction.stack_width;
    out.encoding = map_encoding(instruction.encoding);

    out.legacy_prefix_count = instruction.raw.prefix_count;
    for (u8 i = 0; i < instruction.raw.prefix_count; ++i) {
        const u8 value = instruction.raw.prefixes[i].value;
        const bool is_mandatory =
            instruction.raw.prefixes[i].type == ZYDIS_PREFIX_TYPE_MANDATORY;
        switch (value) {
            case 0xF0: out.lock = true; break;
            case 0xF2:
                if (!is_mandatory) out.rep = 0xF2;
                break;
            case 0xF3:
                if (!is_mandatory) out.rep = 0xF3;
                break;
            case 0x2E: out.seg_override = SegOverride::Cs; break;
            case 0x36: out.seg_override = SegOverride::Ss; break;
            case 0x3E: out.seg_override = SegOverride::Ds; break;
            case 0x26: out.seg_override = SegOverride::Es; break;
            case 0x64: out.seg_override = SegOverride::Fs; break;
            case 0x65: out.seg_override = SegOverride::Gs; break;
            case 0x66: out.operand_size_override = true; break;
            case 0x67: out.address_size_override = true; break;
            default: out.has_other_prefix = true; break;
        }
    }

    // Attribute fallbacks (raw prefix bytes above are the primary source).
    if (instruction.attributes & ZYDIS_ATTRIB_HAS_LOCK) {
        out.lock = true;
    }
    if (out.rep == 0) {
        if (instruction.attributes & ZYDIS_ATTRIB_HAS_REP) {
            out.rep = 0xF3;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_REPE) {
            out.rep = 0xF3;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_REPNE) {
            out.rep = 0xF2;
        }
    }
    // `rep ret` (F3 C3 / F3 C2 imm16) is an MSVC/AMD branch-predictor
    // padding spelling of near `ret` with no repeat semantics.
    if (out.op == Op::Ret && out.rep == 0xF3) {
        out.rep = 0;
    }
    if (out.seg_override == SegOverride::None) {
        if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_CS) {
            out.seg_override = SegOverride::Cs;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_SS) {
            out.seg_override = SegOverride::Ss;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_DS) {
            out.seg_override = SegOverride::Ds;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_ES) {
            out.seg_override = SegOverride::Es;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_FS) {
            out.seg_override = SegOverride::Fs;
        } else if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_GS) {
            out.seg_override = SegOverride::Gs;
        }
    }
    if (instruction.attributes & ZYDIS_ATTRIB_HAS_OPERANDSIZE) {
        out.operand_size_override = true;
    }
    if (instruction.attributes & ZYDIS_ATTRIB_HAS_ADDRESSSIZE) {
        out.address_size_override = true;
    }

    // Operand actions -> register access masks over all operands (visible and
    // hidden). Memory base/index registers count as reads of the address
    // computation regardless of whether the memory access is a load or store.
    const u8 visible = instruction.operand_count_visible;
    out.fp_or_vector = is_fp_or_vector_category(instruction.meta.category);
    if (instruction.mnemonic == ZYDIS_MNEMONIC_CVTTSD2SI ||
        instruction.mnemonic == ZYDIS_MNEMONIC_CVTSD2SI ||
        instruction.mnemonic == ZYDIS_MNEMONIC_CVTTSS2SI ||
        instruction.mnemonic == ZYDIS_MNEMONIC_CVTSS2SI) {
        out.fp_or_vector = true;
    }
    for (ZyanU8 i = 0; i < instruction.operand_count && i < ZYDIS_MAX_OPERAND_COUNT;
         ++i) {
        const ZydisDecodedOperand& source = zoperands[i];
        const bool visible_operand = i < visible;
        const bool reads = action_reads(source.actions);
        const bool writes = action_writes(source.actions);
        if (source.type == ZYDIS_OPERAND_TYPE_REGISTER) {
            if (is_fp_or_vector_register(source.reg.value)) {
                out.fp_or_vector = true;
            }
            const int index = map_gpr32_index(source.reg.value);
            if (index >= 0) {
                if (reads) {
                    out.gpr_read_mask |= static_cast<u8>(1u << index);
                    if (visible_operand) {
                        out.visible_gpr_read_mask |= static_cast<u8>(1u << index);
                    }
                }
                if (writes) {
                    out.gpr_write_mask |= static_cast<u8>(1u << index);
                    if (visible_operand) {
                        out.visible_gpr_write_mask |= static_cast<u8>(1u << index);
                    }
                }
            }
        } else if (source.type == ZYDIS_OPERAND_TYPE_MEMORY) {
            const int base_index = map_gpr32_index(source.mem.base);
            const int index_index = map_gpr32_index(source.mem.index);
            if (base_index >= 0) {
                out.gpr_read_mask |= static_cast<u8>(1u << base_index);
                if (visible_operand) {
                    out.visible_gpr_read_mask |= static_cast<u8>(1u << base_index);
                }
            }
            if (index_index >= 0) {
                out.gpr_read_mask |= static_cast<u8>(1u << index_index);
                if (visible_operand) {
                    out.visible_gpr_read_mask |= static_cast<u8>(1u << index_index);
                }
            }
        }
    }

    out.operand_count = visible;
    for (u8 i = 0; i < visible; ++i) {
        const ZydisDecodedOperand& source = zoperands[i];
        Operand& target = out.operands[i];
        target.visibility = map_visibility(source.visibility);
        target.width_bits = static_cast<u8>(source.size);
        target.read = action_reads(source.actions);
        target.write = action_writes(source.actions);
        switch (source.type) {
            case ZYDIS_OPERAND_TYPE_REGISTER:
                target.kind = OperandKind::Reg;
                target.reg = map_register(source.reg.value);
                break;
            case ZYDIS_OPERAND_TYPE_MEMORY: {
                target.kind = OperandKind::Mem;
                target.mem.has_base = source.mem.base != ZYDIS_REGISTER_NONE;
                target.mem.base = map_register(source.mem.base);
                target.mem.has_index = source.mem.index != ZYDIS_REGISTER_NONE;
                target.mem.index = map_register(source.mem.index);
                target.mem.scale = target.mem.has_index ? source.mem.scale : 1;
                if (target.mem.scale == 0) {
                    target.mem.scale = 1;
                }
                target.mem.has_disp = source.mem.disp.has_displacement;
                target.mem.disp = source.mem.disp.value;
                target.mem.segment = map_segment(source.mem.segment);
                target.mem.address_width_bits = instruction.address_width;
                break;
            }
            case ZYDIS_OPERAND_TYPE_IMMEDIATE: {
                target.kind = OperandKind::Imm;
                target.imm_signed = source.imm.is_signed;
                target.imm_relative = source.imm.is_relative;
                target.imm_width_bits = immediate_encoding_width(source.encoding);
                if (target.imm_width_bits == 0) {
                    target.imm_width_bits = static_cast<u8>(source.size);
                }
                const u64 raw_value = source.imm.is_signed
                                          ? static_cast<u64>(source.imm.value.s)
                                          : source.imm.value.u;
                // A signed immediate narrower than the instruction operand size
                // is sign-extended to that operand size (e.g. ADD r32, imm8).
                u8 logical_width = static_cast<u8>(source.size);
                if (source.imm.is_signed &&
                    logical_width < instruction.operand_width) {
                    logical_width = instruction.operand_width;
                }
                target.width_bits = logical_width;
                const u64 mask = logical_width >= 64
                                     ? ~u64{0}
                                     : ((u64{1} << logical_width) - 1);
                target.imm = raw_value & mask;
                break;
            }
            case ZYDIS_OPERAND_TYPE_POINTER:
                target.kind = OperandKind::Pointer;
                target.pointer.segment = source.ptr.segment;
                target.pointer.offset = source.ptr.offset;
                break;
            default:
                target.kind = OperandKind::None;
                break;
        }
    }

    out.cond = map_condition(instruction.mnemonic);
    if (out.cond == Cond::None) {
        out.cond = map_setcc_condition(instruction.mnemonic);
    }
    // Branch facts are driven by the normalized op, not by cond: SETcc also
    // carries a condition but never produces CFG edges.
    const bool is_branch = out.op == Op::Jmp || out.op == Op::Call ||
                           out.op == Op::Jcc;
    if (is_branch) {
        for (u8 i = 0; i < visible; ++i) {
            const Operand& operand = out.operands[i];
            if (operand.kind == OperandKind::Imm && operand.imm_relative) {
                out.branch = BranchKind::Direct;
                // Relative signed immediates are normalized to the effective
                // operand width. A 16-bit operand-size near branch (0x66)
                // truncates the target IP to 16 bits; the normal 32-bit form
                // wraps at 32 bits.
                const u32 displacement = static_cast<u32>(operand.imm);
                const u32 raw_target =
                    static_cast<u32>(ea + instruction.length + displacement);
                out.branch_target = static_cast<guest_ea>(
                    operand.width_bits == 16 ? (raw_target & 0xFFFFu) : raw_target);
                break;
            }
            if (operand.kind == OperandKind::Reg) {
                out.branch = BranchKind::IndirectReg;
                break;
            }
            if (operand.kind == OperandKind::Mem) {
                out.branch = BranchKind::IndirectMem;
                break;
            }
        }
    }

    DecodeResult result;
    result.insn = std::move(out);
    return result;
}

}  // namespace age::engine::codegen
