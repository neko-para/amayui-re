#include "codegen/emit/tables.h"

#include <string>

#include "codegen/ir.h"

namespace age::engine::codegen::emit {

namespace {

std::string negate(const std::string& expr) {
    return "!(" + expr + ")";
}

bool is_string_mnemonic(const std::string& mnemonic) {
    static const char* const kStringMnemonics[] = {
        "movsb", "movsw", "movsd", "movsq", "stosb", "stosw", "stosd",
        "stosq", "lodsb", "lodsw", "lodsd", "lodsq", "scasb", "scasw",
        "scasd", "scasq", "cmpsb", "cmpsw", "cmpsd", "cmpsq",
    };
    for (const char* candidate : kStringMnemonics) {
        if (mnemonic == candidate) return true;
    }
    return false;
}

}  // namespace

std::string cond_from_bits(Cond cond, const std::string& cf,
                           const std::string& zf, const std::string& sf,
                           const std::string& of, const std::string& pf) {
    switch (cond) {
        case Cond::O: return of;
        case Cond::No: return negate(of);
        case Cond::B: return cf;
        case Cond::Ae: return negate(cf);
        case Cond::E: return zf;
        case Cond::Ne: return negate(zf);
        case Cond::Be: return "(" + cf + " || " + zf + ")";
        case Cond::A: return "(!" + cf + " && !" + zf + ")";
        case Cond::S: return sf;
        case Cond::Ns: return negate(sf);
        case Cond::P: return pf;
        case Cond::Np: return negate(pf);
        case Cond::L: return "(" + sf + " != " + of + ")";
        case Cond::Ge: return "(" + sf + " == " + of + ")";
        case Cond::Le: return "(" + zf + " || (" + sf + " != " + of + "))";
        case Cond::G: return "(!" + zf + " && (" + sf + " == " + of + "))";
        case Cond::None: return std::string();
    }
    return std::string();
}

bool op_supported(Op op) noexcept {
    switch (op) {
        case Op::Nop:
        case Op::Push:
        case Op::Pop:
        case Op::Leave:
        case Op::Ret:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Mov:
        case Op::Movzx:
        case Op::Add:
        case Op::Inc:
        case Op::Dec:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Sar:
        case Op::Shr:
        case Op::Shl:
        case Op::Cdq:
        case Op::Cmp:
        case Op::Test:
        case Op::Sbb:
        case Op::Neg:
        case Op::Lea:
        case Op::Mul:
        case Op::Setcc:
        case Op::Rol:
        case Op::Div:
        case Op::Idv:
        case Op::Not:
        case Op::Imul:
        case Op::Adc:
        case Op::Movsx:
        case Op::Ror:
        case Op::Shld:
        case Op::Shrd:
        case Op::Rcr:
        case Op::Sahf:
        case Op::Xlat:
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
        case Op::Cwde:
        case Op::Cbw:
        case Op::Cwd:
        case Op::Bswap:
            return true;
        default:
            return false;
    }
}

std::string instruction_class(const DecodedInsn& insn) {
    if (insn.mnemonic == "emms") return "mmx";
    for (u8 i = 0; i < insn.operand_count; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind != OperandKind::Reg) continue;
        if (operand.reg.cls == RegClass::St) return "x87";
        if (operand.reg.cls == RegClass::Mm) return "mmx";
        if (operand.reg.cls == RegClass::Xmm) return "sse";
    }
    if (insn.fp_or_vector) {
        if (insn.op == Op::Fld || insn.mnemonic == "wait" ||
            (!insn.mnemonic.empty() && insn.mnemonic[0] == 'f')) {
            return "x87";
        }
        return "sse";
    }
    if (insn.lock) return "atomic";
    if (insn.mnemonic.rfind("xchg", 0) == 0 ||
        insn.mnemonic.rfind("xadd", 0) == 0 ||
        insn.mnemonic.rfind("cmpxchg", 0) == 0) {
        return "atomic";
    }
    if (insn.rep != 0 || insn.op == Op::Stosd) return "string";
    // Exact string-instruction mnemonics only: movsx/movsxd are integer
    // sign-extending moves and must stay "gp".
    if (is_string_mnemonic(insn.mnemonic)) return "string";
    for (u8 i = 0; i < insn.operand_count; ++i) {
        const Operand& operand = insn.operands[i];
        if (operand.kind == OperandKind::Reg &&
            operand.reg.cls == RegClass::Segment) {
            return "segment";
        }
    }
    return "gp";
}

namespace {

std::string reg_token(const Reg& reg) {
    switch (reg.cls) {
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
        case RegClass::Other: return "other";
        case RegClass::None: return "none";
    }
    return "none";
}

std::string mem_token(const DecodedInsn& insn, const Operand& operand) {
    const MemOperand& mem = operand.mem;
    std::string token;
    if (insn.seg_override == SegOverride::Fs ||
        mem.segment == SegOverride::Fs) {
        token = "m_fs";
    } else if (insn.seg_override == SegOverride::Gs ||
               mem.segment == SegOverride::Gs) {
        token = "m_gs";
    } else if (insn.seg_override != SegOverride::None) {
        token = "m_seg";
    } else {
        const bool base_ebp = mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                              mem.base.index == static_cast<u8>(Gpr32::Ebp);
        const bool base_esp = mem.has_base && mem.base.cls == RegClass::Gpr32 &&
                              mem.base.index == static_cast<u8>(Gpr32::Esp);
        const bool index_ebp = mem.has_index &&
                               mem.index.cls == RegClass::Gpr32 &&
                               mem.index.index == static_cast<u8>(Gpr32::Ebp);
        const bool index_esp = mem.has_index &&
                               mem.index.cls == RegClass::Gpr32 &&
                               mem.index.index == static_cast<u8>(Gpr32::Esp);
        if (base_ebp && mem.has_index) {
            token = "m_ebp_idx";
        } else if (index_ebp) {
            token = "m_ebp_idx";
        } else if (base_ebp) {
            token = "m_ebp";
        } else if (base_esp || index_esp) {
            token = "m_esp";
        } else if (!mem.has_base && !mem.has_index) {
            token = "m_abs";
        } else {
            token = "m_mem";
        }
    }
    if (operand.width_bits != 0) {
        token += std::to_string(operand.width_bits);
    }
    return token;
}

}  // namespace

std::string instruction_form(const DecodedInsn& insn) {
    std::string form;
    if (insn.lock) form += "lock:";
    if (insn.rep == 0xF2) form += "repne:";
    if (insn.rep == 0xF3) form += "rep:";
    form += insn.mnemonic.empty() ? std::string(op_name(insn.op))
                                  : insn.mnemonic;
    form += "(";
    for (u8 i = 0; i < insn.operand_count; ++i) {
        if (i != 0) form += ",";
        const Operand& operand = insn.operands[i];
        switch (operand.kind) {
            case OperandKind::Reg:
                form += reg_token(operand.reg);
                break;
            case OperandKind::Imm:
                if (insn.op == Op::Call && insn.branch == BranchKind::Direct) {
                    form += "sym";
                } else if ((insn.op == Op::Jmp || insn.op == Op::Jcc) &&
                           operand.imm_relative) {
                    form += "rel";
                } else {
                    form += "imm";
                }
                break;
            case OperandKind::Mem:
                form += mem_token(insn, operand);
                break;
            case OperandKind::Pointer:
                form += "ptr";
                break;
            case OperandKind::None:
                form += "none";
                break;
        }
    }
    form += ")";
    return form;
}

}  // namespace age::engine::codegen::emit
