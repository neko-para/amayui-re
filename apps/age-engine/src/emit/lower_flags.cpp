#include "emit/lower_internal.h"

namespace age::engine::codegen::emit {
namespace lower_detail {

FlagBits Lowerer::bits_for(const FlagInfo& info) const {
    FlagBits bits;
    std::string sign;
    if (info.width == 0 || info.width > 32) {
        sign = detail::format_u32_literal(0x80000000u);
    } else {
        sign = detail::format_u32_literal(1u << (info.width - 1));
    }
    const std::string& lhs = info.lhs;
    const std::string& rhs = info.rhs;
    const std::string& result = info.result;
    const auto set_zsp = [&]() {
        bits.has_zf = true;
        bits.has_sf = true;
        bits.has_pf = true;
        bits.zf = "(" + result + " == 0x00000000u)";
        bits.sf = "((" + result + " & " + sign + ") != 0x00000000u)";
        bits.pf = parity_even(result);
    };
    switch (info.kind) {
        case FlagKind::Cmp:
        case FlagKind::Sub:
            bits.has_cf = true;
            bits.cf = "(" + lhs + " < " + rhs + ")";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + rhs + ") & (" + lhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Sbb:
            bits.has_cf = true;
            bits.cf = "((" + lhs + " < " + rhs + ") || (" + info.cf_in +
                      " && (" + lhs + " == " + rhs + ")))";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + rhs + ") & (" + lhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Adc:
            bits.has_cf = true;
            bits.cf = "((" + result + " < " + lhs + ") || (" + info.cf_in +
                      " && (" + result + " == " + lhs + ")))";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + result + ") & (" + rhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Add:
            bits.has_cf = true;
            bits.cf = "(" + result + " < " + lhs + ")";
            bits.has_of = true;
            bits.of = "(((" + lhs + " ^ " + result + ") & (" + rhs + " ^ " +
                      result + ")) & " + sign + ")";
            bits.of = "(" + bits.of + " != 0x00000000u)";
            set_zsp();
            break;
        case FlagKind::Test:
        case FlagKind::And:
        case FlagKind::Or:
        case FlagKind::Xor:
            bits.has_cf = true;
            bits.has_of = true;
            bits.cf = "(false)";
            bits.of = "(false)";
            set_zsp();
            break;
        case FlagKind::Inc:
            bits.has_of = true;
            bits.of = "(" + result + " == " + sign + ")";
            set_zsp();
            break;
        case FlagKind::Dec:
            bits.has_of = true;
            bits.of = "(" + lhs + " == " + sign + ")";
            set_zsp();
            break;
        case FlagKind::Neg:
            bits.has_cf = true;
            bits.cf = "(" + lhs + " != 0x00000000u)";
            bits.has_of = true;
            bits.of = "(" + lhs + " == " + sign + ")";
            set_zsp();
            break;
        case FlagKind::Shl:
            if (info.count != 0 && info.count <= info.width) {
                bits.has_cf = true;
                bits.cf = "(((" + lhs + " >> " +
                          detail::format_u32_literal(info.width - info.count) +
                          ") & 0x00000001u) != 0x00000000u)";
            }
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + result + " ^ " + lhs + ") & " + sign +
                          ") != 0x00000000u)";
            }
            set_zsp();
            break;
        case FlagKind::Shr:
        case FlagKind::Sar:
            if (info.count != 0 && info.count <= info.width) {
                bits.has_cf = true;
                bits.cf = "(((" + lhs + " >> " +
                          detail::format_u32_literal(info.count - 1) +
                          ") & 0x00000001u) != 0x00000000u)";
            }
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = info.kind == FlagKind::Shr
                              ? "((" + lhs + " & " + sign +
                                    ") != 0x00000000u)"
                              : "(false)";
            }
            set_zsp();
            break;
        case FlagKind::Rol:
            bits.has_cf = true;
            bits.cf = "((" + result + " & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + result + " >> " + detail::format_u32_literal(info.width - 1) +
                          ") ^ (" + result + " & 0x00000001u)) != 0x00000000u)";
            }
            break;
        case FlagKind::Ror:
            bits.has_cf = true;
            bits.cf = "(((" + result + " >> " + detail::format_u32_literal(info.width - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((((" + result + " >> " +
                          detail::format_u32_literal(info.width - 1) + ") ^ (" + result +
                          " >> " + detail::format_u32_literal(info.width - 2) +
                          ")) & 0x00000001u) != 0x00000000u))";
            }
            break;
        case FlagKind::Shld:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      detail::format_u32_literal(info.count == 0 ? 0u : 32u - info.count) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + lhs + " ^ " + result + ") & " + sign +
                          ") != 0x00000000u)";
            }
            set_zsp();
            break;
        case FlagKind::Shrd:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      detail::format_u32_literal(info.count == 0 ? 0u : info.count - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + lhs + " ^ " + result + ") & " + sign +
                          ") != 0x00000000u)";
            }
            set_zsp();
            break;
        case FlagKind::Rcr:
            bits.has_cf = true;
            bits.cf = "(((" + lhs + " >> " +
                      detail::format_u32_literal(info.count == 0 ? 0u : info.count - 1) +
                      ") & 0x00000001u) != 0x00000000u)";
            if (info.count == 1) {
                bits.has_of = true;
                bits.of = "(((" + info.cf_in +
                          " ? 0x00000001u : 0x00000000u) ^ (" + lhs +
                          " & 0x00000001u)) != 0x00000000u)";
            }
            break;
        case FlagKind::Sahf:
            bits.has_cf = true;
            bits.cf = "((" + lhs + " & 0x00000001u) != 0x00000000u)";
            bits.has_pf = true;
            bits.pf = "((" + lhs + " & 0x00000004u) != 0x00000000u)";
            bits.has_zf = true;
            bits.zf = "((" + lhs + " & 0x00000040u) != 0x00000000u)";
            bits.has_sf = true;
            bits.sf = "((" + lhs + " & 0x00000080u) != 0x00000000u)";
            bits.has_of = true;
            bits.of = "(false)";
            break;
        case FlagKind::Bt:
            bits.has_cf = true;
            bits.cf = "(" + result + " != 0x00000000u)";
            break;
        case FlagKind::Mul:
            bits.has_cf = true;
            bits.has_of = true;
            bits.cf = "(" + result + " != 0x00000000u)";
            bits.of = bits.cf;
            break;
        case FlagKind::Imul:
            bits.has_cf = true;
            bits.has_of = true;
            bits.cf = "(static_cast<std::int64_t>(static_cast<std::int32_t>(" +
                      lhs + ")) * static_cast<std::int64_t>(" +
                      "static_cast<std::int32_t>(" + rhs + ")) != " +
                      "static_cast<std::int64_t>(static_cast<std::int32_t>(" +
                      result + ")))";
            bits.of = bits.cf;
            break;
        case FlagKind::None:
            break;
    }
    return bits;
}

ProducerMeta Lowerer::meta_for_insn(const DecodedInsn& insn) const {
    ProducerMeta meta;
    if (is_supported_atomic_form(insn)) {
        if (insn.mnemonic.rfind("xadd", 0) == 0) {
            meta.kind = FlagKind::Add;
            meta.width = 32;
            return meta;
        }
        if (insn.mnemonic.rfind("cmpxchg", 0) == 0) {
            meta.kind = FlagKind::Cmp;
            meta.width = 32;
            return meta;
        }
    }
    switch (insn.op) {
        case Op::Cmp:
            meta.kind = FlagKind::Cmp;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Test:
            meta.kind = FlagKind::Test;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Add:
            meta.kind = FlagKind::Add;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Sub:
            meta.kind = FlagKind::Sub;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::And:
            meta.kind = FlagKind::And;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Or:
            meta.kind = FlagKind::Or;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Xor:
            meta.kind = FlagKind::Xor;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Inc:
            meta.kind = FlagKind::Inc;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Dec:
            meta.kind = FlagKind::Dec;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Neg:
            meta.kind = FlagKind::Neg;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Shl:
        case Op::Shr:
        case Op::Sar: {
            if (insn.op == Op::Shl) meta.kind = FlagKind::Shl;
            if (insn.op == Op::Shr) meta.kind = FlagKind::Shr;
            if (insn.op == Op::Sar) meta.kind = FlagKind::Sar;
            // Shifts by CL use the same 5-bit count mask as immediates, but
            // the count is unknown until runtime.
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        }
        case Op::Rol:
            meta.kind = FlagKind::Rol;
            meta.width = 32;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Ror:
            meta.kind = FlagKind::Ror;
            meta.width = 32;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Shld:
        case Op::Shrd:
            meta.kind = insn.op == Op::Shld ? FlagKind::Shld
                                            : FlagKind::Shrd;
            meta.width = 32;
            if (insn.operand_count == 3) {
                if (insn.operands[2].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[2].imm) & 31u;
                } else if (insn.operands[2].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Rcr:
            meta.kind = FlagKind::Rcr;
            meta.width = 32;
            if (insn.operand_count == 2) {
                if (insn.operands[1].kind == OperandKind::Imm) {
                    meta.count =
                        static_cast<u32>(insn.operands[1].imm) & 31u;
                } else if (insn.operands[1].kind == OperandKind::Reg) {
                    meta.variable_count = true;
                }
            }
            return meta;
        case Op::Sahf:
            meta.kind = FlagKind::Sahf;
            meta.width = 32;
            return meta;
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
            meta.kind = FlagKind::Bt;
            meta.width = 32;
            return meta;
        case Op::Sbb:
            meta.kind = FlagKind::Sbb;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Adc:
            meta.kind = FlagKind::Adc;
            if (insn.operand_count >= 1) meta.width = insn.operands[0].width_bits;
            return meta;
        case Op::Mul:
            meta.kind = FlagKind::Mul;
            meta.width = 32;
            return meta;
        case Op::Imul:
            meta.kind = FlagKind::Imul;
            meta.width = 32;
            return meta;
        default:
            return meta;
    }
}

bool Lowerer::cond_required_bits(Cond cond, u8* bits) {
    bool cf = false;
    bool zf = false;
    bool sf = false;
    bool of = false;
    bool pf = false;
    *bits = 0;
    if (!cond_requires(cond, &cf, &zf, &sf, &of, &pf)) return false;
    if (cf) *bits |= kFlagCf;
    if (zf) *bits |= kFlagZf;
    if (sf) *bits |= kFlagSf;
    if (of) *bits |= kFlagOf;
    if (pf) *bits |= kFlagPf;
    return true;
}

bool Lowerer::bit_components(FlagKind kind, u8 width, u32 count, u8 bits,
                             bool* need_lhs, bool* need_rhs, bool* need_result) {
    *need_lhs = false;
    *need_rhs = false;
    *need_result = false;
    if (bits == 0) return true;
    const bool cf = (bits & kFlagCf) != 0;
    const bool zf = (bits & kFlagZf) != 0;
    const bool sf = (bits & kFlagSf) != 0;
    const bool of = (bits & kFlagOf) != 0;
    const bool pf = (bits & kFlagPf) != 0;
    const bool zsp = zf || sf || pf;
    switch (kind) {
        case FlagKind::Cmp:
        case FlagKind::Sub:
        case FlagKind::Sbb:
            *need_lhs = cf || of;
            *need_rhs = cf || of;
            *need_result = zsp || of;
            return true;
        case FlagKind::Add:
            *need_lhs = cf || of;
            *need_rhs = of;
            *need_result = zsp || cf || of;
            return true;
        case FlagKind::Adc:
            *need_lhs = cf || of;
            *need_rhs = of;
            *need_result = zsp || cf || of;
            return true;
        case FlagKind::And:
        case FlagKind::Or:
        case FlagKind::Xor:
        case FlagKind::Test:
            *need_result = zsp;
            return true;
        case FlagKind::Inc:
            *need_result = zsp || of;
            return true;
        case FlagKind::Dec:
            *need_lhs = of;
            *need_result = zsp;
            return true;
        case FlagKind::Neg:
            *need_lhs = cf || of;
            *need_result = zsp;
            return true;
        case FlagKind::Shl:
            *need_lhs = cf || (of && count == 1);
            *need_result = zsp || (of && count == 1);
            return true;
        case FlagKind::Shr:
            *need_lhs = cf || (of && count == 1);
            *need_result = zsp;
            return true;
        case FlagKind::Sar:
            *need_lhs = cf;
            *need_result = zsp;
            return true;
        case FlagKind::Rol:
            *need_result = cf || (of && count == 1);
            return true;
        case FlagKind::Ror:
            *need_result = cf || (of && count == 1);
            return true;
        case FlagKind::Shld:
        case FlagKind::Shrd:
            *need_lhs = cf || (of && count == 1);
            *need_result = zsp || (of && count == 1);
            return true;
        case FlagKind::Rcr:
            *need_lhs = cf || (of && count == 1);
            return true;
        case FlagKind::Sahf:
            *need_lhs = cf || zf || sf || pf;
            return true;
        case FlagKind::Bt:
            *need_result = cf;
            return true;
        case FlagKind::Mul:
            *need_result = cf || of;
            return true;
        case FlagKind::Imul:
            *need_lhs = cf || of;
            *need_rhs = cf || of;
            *need_result = cf || of;
            return true;
        case FlagKind::None:
            return false;
    }
    (void)width;
    return false;
}

FlagEffect Lowerer::flag_effect_for(std::size_t index, bool carry_lowered) const {
    const DecodedInsn& insn = insns_[index];
    FlagEffect effect;
    if (insn.op == Op::Jmp || insn.op == Op::Ret || insn.op == Op::Int3) {
        effect.non_fallthrough = true;
        return effect;
    }
    if (states_[index].structural) {
        if (is_sub_add_esp_imm(insn)) {
            effect.writes = kFlagAll;
        }
        return effect;
    }
    if (insn.op == Op::Call) {
        effect.writes = kFlagAll;
        return effect;
    }
    const ProducerMeta meta = meta_for_insn(insn);
    if (!states_[index].manual_pre && meta.kind != FlagKind::None) {
        if ((meta.kind == FlagKind::Sbb || meta.kind == FlagKind::Adc ||
             meta.kind == FlagKind::Rcr) &&
            !carry_lowered) {
            if (meta.kind == FlagKind::Rcr && !meta.variable_count &&
                meta.count == 0) {
                return effect;
            }
            effect.writes = kFlagAll;
            return effect;
        }
        switch (meta.kind) {
            case FlagKind::Cmp:
            case FlagKind::Test:
            case FlagKind::Add:
            case FlagKind::Sub:
            case FlagKind::And:
            case FlagKind::Or:
            case FlagKind::Xor:
            case FlagKind::Neg:
            case FlagKind::Sbb:
            case FlagKind::Adc:
                effect.writes = kFlagAll;
                effect.defines = kFlagAll;
                return effect;
            case FlagKind::Inc:
            case FlagKind::Dec:
                effect.writes = kFlagZf | kFlagSf | kFlagOf | kFlagPf;
                effect.defines = effect.writes;
                return effect;
            case FlagKind::Shl:
            case FlagKind::Shr:
            case FlagKind::Sar:
                if (meta.variable_count) {
                    // CL may be zero (flags untouched) or nonzero (flags
                    // overwritten); conservatively write every flag bit
                    // without defining any static expression.
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                if (meta.width != 8 && meta.width != 16 && meta.width != 32) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                // A nonzero count defines ZF/SF/PF from the width-masked
                // result. CF is the last bit shifted out, defined only while
                // the count is within the operand width. OF is defined only
                // for a 1-bit shift.
                effect.writes = kFlagAll;
                effect.defines = kFlagZf | kFlagSf | kFlagPf;
                if (meta.count <= meta.width) effect.defines |= kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Rol:
                if (meta.variable_count) {
                    // The CL count is unknown; never fuse a static CF/OF
                    // expression from this producer.
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagCf | kFlagOf;
                effect.defines = kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Ror:
                if (meta.variable_count) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagCf | kFlagOf;
                effect.defines = kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Shld:
            case FlagKind::Shrd:
                if (meta.variable_count) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagAll;
                effect.defines = kFlagCf | kFlagZf | kFlagSf | kFlagPf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Rcr:
                if (meta.variable_count) {
                    effect.writes = kFlagAll;
                    return effect;
                }
                if (meta.count == 0) return effect;
                effect.writes = kFlagCf | kFlagOf;
                effect.defines = kFlagCf;
                if (meta.count == 1) effect.defines |= kFlagOf;
                return effect;
            case FlagKind::Sahf:
                effect.writes = kFlagAll;
                effect.defines = kFlagAll;
                return effect;
            case FlagKind::Bt:
                effect.writes = kFlagAll;
                effect.defines = kFlagCf;
                return effect;
            case FlagKind::Mul:
            case FlagKind::Imul:
                effect.writes = kFlagAll;
                effect.defines = kFlagCf | kFlagOf;
                return effect;
            case FlagKind::None:
                return effect;
        }
    }
    // Unsupported / manual_pre instructions.
    if (insn.op == Op::Mov || insn.op == Op::Movzx || insn.op == Op::Movsx ||
        insn.op == Op::Not || insn.op == Op::Lea || insn.op == Op::Push ||
        insn.op == Op::Pop || insn.op == Op::Nop || insn.op == Op::Cdq ||
        insn.op == Op::Leave || insn.op == Op::Setcc || insn.op == Op::Jcc ||
        insn.op == Op::Fld || insn.op == Op::Stosd || insn.op == Op::Xlat ||
        insn.op == Op::Bswap || insn.op == Op::Cwde || insn.op == Op::Cbw ||
        insn.op == Op::Cwd) {
        return effect;
    }
    if (meta.kind != FlagKind::None) {
        // A producer shape that was rejected by check_instruction: its flag
        // effect is unknown, so block without tracing through it.
        effect.writes = kFlagAll;
        return effect;
    }
    // String ops: movs/stos/lods/ins/outs leave EFLAGS untouched; scas/cmps
    // write the arithmetic flags without a statically fused expression, so
    // conservative flag scanning (writes=kFlagAll, defines=0) refuses to
    // trace flags through them to an earlier producer such as cmp.
    StringOpPlan string_plan;
    if (classify_string_op(insn, &string_plan)) {
        if (string_plan.kind == StringOpKind::Scas ||
            string_plan.kind == StringOpKind::Cmps) {
            effect.writes = kFlagAll;
            return effect;
        }
        return effect;
    }
    if (is_known_no_flag_mnemonic(insn.mnemonic)) {
        return effect;
    }
    effect.writes = kFlagAll;
    return effect;
}

std::string Lowerer::bit_expr_from_info(const FlagInfo& info, u8 bit) const {
    const FlagBits bits = bits_for(info);
    switch (bit) {
        case kFlagCf: return bits.has_cf ? bits.cf : std::string();
        case kFlagZf: return bits.has_zf ? bits.zf : std::string();
        case kFlagSf: return bits.has_sf ? bits.sf : std::string();
        case kFlagOf: return bits.has_of ? bits.of : std::string();
        case kFlagPf: return bits.has_pf ? bits.pf : std::string();
        default: return std::string();
    }
}

FlagInfo Lowerer::producer_info_for_plan(std::size_t index) const {
    FlagInfo info;
    if (index >= insns_.size()) return info;
    const ProducerMeta meta = meta_for_insn(insns_[index]);
    info.kind = meta.kind;
    info.width = meta.width;
    info.count = meta.count;
    if (index < producer_plans_.size()) {
        const ProducerPlan& plan = producer_plans_[index];
        if (plan.need_lhs) info.lhs = plan.lhs_temp;
        if (plan.need_rhs) info.rhs = plan.rhs_temp;
        if (plan.need_result) info.result = plan.result_temp;
    }
    return info;
}

bool Lowerer::condition_from_plan(std::size_t index,
                                  std::string* condition) const {
    const ConsumerPlan& plan = consumer_plans_[index];
    if (!plan.analyzed || !plan.ok) return false;
    std::string cf;
    std::string zf;
    std::string sf;
    std::string of;
    std::string pf;
    bool ready = true;
    const auto take = [&](int b, u8 bit, std::string* out) {
        if (!plan.phi_expr[b].empty()) {
            *out = plan.phi_expr[b];
            return;
        }
        const std::size_t src = plan.src[b];
        if (src == kNpos) {
            ready = false;
            return;
        }
        const std::string expr = bit_expr_from_info(producer_infos_[src], bit);
        if (expr.empty()) {
            ready = false;
            return;
        }
        *out = expr;
    };
    if ((plan.required & kFlagCf) != 0) take(0, kFlagCf, &cf);
    if ((plan.required & kFlagZf) != 0) take(1, kFlagZf, &zf);
    if ((plan.required & kFlagSf) != 0) take(2, kFlagSf, &sf);
    if ((plan.required & kFlagOf) != 0) take(3, kFlagOf, &of);
    if ((plan.required & kFlagPf) != 0) take(4, kFlagPf, &pf);
    if (!ready) return false;
    *condition = cond_from_bits(insns_[index].cond, cf, zf, sf, of, pf);
    return !condition->empty();
}

bool Lowerer::cf_from_plan(std::size_t index, std::string* cf_expr) const {
    const ConsumerPlan& plan = consumer_plans_[index];
    if (!plan.analyzed || !plan.ok) return false;
    if (!plan.phi_expr[0].empty()) {
        *cf_expr = plan.phi_expr[0];
        return true;
    }
    if (plan.src[0] == kNpos) return false;
    *cf_expr = bit_expr_from_info(producer_infos_[plan.src[0]], kFlagCf);
    return !cf_expr->empty();
}

bool Lowerer::call_gate_reliable(const abi::BodyAbiResolution& abi) const {
    if (!abi.generated || abi.width_unconfirmed || abi.type_unconfirmed ||
        !abi.unsupported_reason.empty()) {
        return false;
    }
    for (const std::string& token : split_reason_tokens(abi.unknown_reasons)) {
        if (!is_allowed_unknown_reason(token)) return false;
    }
    return true;
}

std::string Lowerer::blocking_unknown_reasons(
    const abi::BodyAbiResolution& abi) const {
    std::string out;
    for (const std::string& token : split_reason_tokens(abi.unknown_reasons)) {
        if (is_allowed_unknown_reason(token)) continue;
        if (!out.empty()) out += ",";
        out += token;
    }
    return out;
}

std::vector<u32> Lowerer::callee_stack_offsets(
    const abi::BodyAbiResolution& abi) const {
    std::vector<u32> offsets;
    if (!abi.stack_params.empty()) {
        for (const abi::BodyStackArg& arg : abi.stack_params) {
            const u32 width = arg.width_bits == 0 ? 32u : arg.width_bits;
            const u32 slots = width <= 32u ? 1u : (width + 31u) / 32u;
            for (u32 q = 0; q < slots; ++q) {
                offsets.push_back(arg.stack_off + q * 4u);
            }
        }
    } else {
        offsets = abi.stack_offsets;
    }
    std::sort(offsets.begin(), offsets.end());
    offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
    return offsets;
}

u32 Lowerer::callee_stack_slots(const abi::BodyAbiResolution& abi) const {
    const std::vector<u32> offsets = callee_stack_offsets(abi);
    return offsets.empty() ? 0u : (offsets.back() / 4u + 1u);
}

void Lowerer::analyze_flags() {
    const std::size_t count = insns_.size();
    producer_plans_.assign(count, ProducerPlan{});
    consumer_plans_.assign(count, ConsumerPlan{});
    producer_infos_.assign(count, FlagInfo{});
    is_branch_target_.assign(count, false);
    temp_counter_ = 0;

    for (std::size_t i = 0; i < count; ++i) {
        const DecodedInsn& insn = insns_[i];
        if ((insn.flow == FlowClass::Jump ||
             insn.flow == FlowClass::Conditional) &&
            insn.branch == BranchKind::Direct && insn.branch_target) {
            const auto found = index_by_ea_.find(*insn.branch_target);
            if (found != index_by_ea_.end()) {
                is_branch_target_[found->second] = true;
            }
        }
    }
    flag_effects_.assign(count, FlagEffect{});
    for (std::size_t i = 0; i < count; ++i) {
        const Op op = insns_[i].op;
        flag_effects_[i] =
            flag_effect_for(i, op != Op::Sbb && op != Op::Adc &&
                                   op != Op::Rcr);
    }

    // Block-exit flag producer dataflow (for cross-block / branch-target
    // flag Phi merging). Value kNpos = no definite producer, kUninit = top
    // (not yet initialized); conflicting predecessor producers collapse to
    // kNpos. Sbb/Adc producers are not used by the merge (their CF input is
    // an expression, not a plain producer), so they remain conservative.
    flag_block_out_.clear();
    flag_phi_edges_.assign(count, {});
    flag_phi_decls_.clear();
    if (entry_block_ != kNpos && entry_block_ < blocks_.size()) {
        const std::size_t kUninit = kNpos - 2;
        const std::size_t kNoProducer = kNpos;
        std::vector<std::array<std::size_t, 5>> block_in(
            blocks_.size()), block_out(blocks_.size());
        for (std::size_t b = 0; b < blocks_.size(); ++b) {
            block_in[b].fill(kUninit);
            block_out[b].fill(kUninit);
        }
        block_in[entry_block_].fill(kNoProducer);
        bool stable = false;
        const std::size_t limit = blocks_.size() * 12u + 32u;
        for (std::size_t iter = 0; iter < limit; ++iter) {
            bool changed = false;
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                if (!blocks_[b].reachable) continue;
                std::array<std::size_t, 5> in;
                if (b == entry_block_) {
                    in.fill(kNoProducer);
                } else {
                    in.fill(kUninit);
                    bool any = false;
                    for (const std::size_t p : block_preds_[b]) {
                        if (p >= blocks_.size() || !blocks_[p].reachable) {
                            continue;
                        }
                        any = true;
                        for (int bit = 0; bit < 5; ++bit) {
                            const std::size_t val = block_out[p][bit];
                            if (val == kUninit) continue;
                            if (in[bit] == kUninit) {
                                in[bit] = val;
                            } else if (in[bit] != val) {
                                in[bit] = kNoProducer;
                            }
                        }
                    }
                    if (!any) in.fill(kNoProducer);
                }
                if (in != block_in[b]) {
                    block_in[b] = in;
                    changed = true;
                }
                std::array<std::size_t, 5> out = in;
                for (std::size_t i = blocks_[b].begin; i < blocks_[b].end;
                     ++i) {
                    const FlagEffect& eff = flag_effects_[i];
                    for (int bit = 0; bit < 5; ++bit) {
                        const u8 mask = static_cast<u8>(1u << bit);
                        if ((eff.writes & mask) == 0) continue;
                        out[bit] = (eff.defines & mask) != 0
                                       ? i
                                       : kNoProducer;
                    }
                }
                if (out != block_out[b]) {
                    block_out[b] = out;
                    changed = true;
                }
            }
            if (!changed) {
                stable = true;
                break;
            }
        }
        if (stable) {
            flag_block_out_.assign(blocks_.size(), {});
            for (std::size_t b = 0; b < blocks_.size(); ++b) {
                for (int bit = 0; bit < 5; ++bit) {
                    const std::size_t val =
                        blocks_[b].reachable ? block_out[b][bit] : kNoProducer;
                    flag_block_out_[b][bit] =
                        val == kUninit ? kNoProducer : val;
                }
            }
        }
    }

    std::vector<u8> used_bits(count, 0);
    std::vector<bool> producer_cross(count, false);
    const auto attribute = [&](std::size_t consumer, const ConsumerPlan& plan) {
        for (int b = 0; b < 5; ++b) {
            const u8 bit = static_cast<u8>(1u << b);
            if ((plan.required & bit) == 0) continue;
            if (!plan.phi_expr[b].empty()) continue;
            const std::size_t src = plan.src[b];
            if (src == kNpos) continue;
            used_bits[src] = static_cast<u8>(used_bits[src] | bit);
            if (block_of_insn(src) != block_of_insn(consumer)) {
                producer_cross[src] = true;
            }
        }
        for (const auto& item : plan.merge_sources) {
            const std::size_t src = item.first;
            if (src >= used_bits.size()) continue;
            used_bits[src] = static_cast<u8>(used_bits[src] | item.second);
            producer_cross[src] = true;
        }
    };
    const auto plan_consumer = [&](std::size_t i, u8 required,
                                   ConsumerPlan* plan) {
        plan->required = required;
        plan->ok = scan_flag_sources(i, required, plan);
        if (plan->ok) return;
        if (plan->reason != Reason::FlagLabelBetween &&
            !(i < is_branch_target_.size() && is_branch_target_[i])) {
            return;
        }
        ConsumerPlan merged;
        merged.analyzed = true;
        merged.required = required;
        if (resolve_flag_merge(i, required, &merged)) {
            *plan = merged;
        }
    };

    for (std::size_t i = 0; i < count; ++i) {
        const DecodedInsn& insn = insns_[i];
        if (states_[i].structural || states_[i].manual_pre) continue;
        if (insn.op == Op::Jcc) {
            if (insn.branch != BranchKind::Direct || !insn.branch_target ||
                block_for_start(*insn.branch_target) == kNpos) {
                continue;  // manual branch for target/indirect reasons
            }
            ConsumerPlan plan;
            plan.analyzed = true;
            u8 required = 0;
            if (!cond_required_bits(insn.cond, &required) || required == 0) {
                plan.ok = false;
                plan.reason = Reason::FlagPrevNoProduce;
                plan.detail = "condition has no flag requirement";
                consumer_plans_[i] = plan;
                continue;
            }
            plan_consumer(i, required, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) attribute(i, plan);
            continue;
        }
        if (insn.op == Op::Setcc) {
            ConsumerPlan plan;
            plan.analyzed = true;
            u8 required = 0;
            if (!cond_required_bits(insn.cond, &required) || required == 0) {
                plan.ok = false;
                plan.reason = Reason::FlagPrevNoProduce;
                plan.detail = "condition has no flag requirement";
                consumer_plans_[i] = plan;
                continue;
            }
            plan_consumer(i, required, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) attribute(i, plan);
            continue;
        }
        if (insn.op == Op::Sbb || insn.op == Op::Adc) {
            ConsumerPlan plan;
            plan.analyzed = true;
            plan_consumer(i, kFlagCf, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) {
                attribute(i, plan);
                flag_effects_[i] = flag_effect_for(i, true);
            }
            continue;
        }
        if (insn.op == Op::Rcr) {
            const ProducerMeta meta = meta_for_insn(insn);
            if (meta.count == 0) continue;  // rotate by zero: no CF read
            ConsumerPlan plan;
            plan.analyzed = true;
            plan_consumer(i, kFlagCf, &plan);
            consumer_plans_[i] = plan;
            if (plan.ok) {
                attribute(i, plan);
                flag_effects_[i] = flag_effect_for(i, true);
            }
            continue;
        }
    }

    for (std::size_t i = 0; i < count; ++i) {
        if (states_[i].structural || states_[i].manual_pre) continue;
        const ProducerMeta meta = meta_for_insn(insns_[i]);
        if (meta.kind == FlagKind::None) continue;
        if ((insns_[i].op == Op::Sbb || insns_[i].op == Op::Adc ||
             insns_[i].op == Op::Rcr) &&
            !(consumer_plans_[i].analyzed && consumer_plans_[i].ok)) {
            continue;  // Sbb/Adc/Rcr rejected by the CF gate: manual writer
        }
        if (used_bits[i] == 0) continue;
        bool need_lhs = false;
        bool need_rhs = false;
        bool need_result = false;
        if (!bit_components(meta.kind, meta.width, meta.count, used_bits[i],
                            &need_lhs, &need_rhs, &need_result)) {
            continue;
        }
        ProducerPlan plan;
        plan.active = true;
        plan.need_lhs = need_lhs;
        plan.need_rhs = need_rhs;
        plan.need_result = need_result;
        plan.cross = producer_cross[i];
        if (need_lhs) plan.lhs_temp = new_temp();
        if (need_rhs) plan.rhs_temp = new_temp();
        if (need_result) plan.result_temp = new_temp();
        producer_plans_[i] = plan;
    }
}

bool Lowerer::scan_flag_sources(std::size_t consumer_index, u8 required,
                                ConsumerPlan* plan) const {
    plan->required = required;
    for (int b = 0; b < 5; ++b) plan->src[b] = kNpos;
    if (required == 0) {
        plan->ok = false;
        plan->reason = Reason::FlagPrevNoProduce;
        plan->detail = "condition has no flag requirement";
        return false;
    }
    u8 fail_reason[5] = {0, 0, 0, 0, 0};
    const char* const bit_names[5] = {"CF", "ZF", "SF", "OF", "PF"};
    u8 remaining = required;
    const auto block_bits = [&](u8 bits, Reason reason) {
        for (int b = 0; b < 5; ++b) {
            const u8 bit = static_cast<u8>(1u << b);
            if ((bits & bit) == 0) continue;
            if (fail_reason[b] == 0) {
                fail_reason[b] = static_cast<u8>(reason);
            }
            remaining = static_cast<u8>(remaining & ~bit);
        }
    };
    if (is_branch_target_[consumer_index]) {
        block_bits(required, Reason::FlagLabelBetween);
        plan->ok = false;
        plan->reason = Reason::FlagLabelBetween;
        plan->detail = "consumer itself is a branch target";
        return false;
    }
    const std::size_t consumer_block = block_of_insn(consumer_index);
    const bool consumer_reachable =
        consumer_block != kNpos && blocks_[consumer_block].reachable;
    std::size_t j = consumer_index;
    while (remaining != 0) {
        if (j == 0) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        --j;
        if (insns_[j].ea + insns_[j].length != insns_[j + 1].ea) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        const std::size_t jb = block_of_insn(j);
        if (consumer_reachable && jb != kNpos && !blocks_[jb].reachable) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        const FlagEffect effect = flag_effects_[j];
        if (effect.non_fallthrough) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
        const u8 written = static_cast<u8>(remaining & effect.writes);
        if (written != 0) {
            const u8 defined = static_cast<u8>(written & effect.defines);
            for (int b = 0; b < 5; ++b) {
                const u8 bit = static_cast<u8>(1u << b);
                if ((defined & bit) != 0) {
                    plan->src[b] = j;
                    remaining = static_cast<u8>(remaining & ~bit);
                }
            }
            const u8 undefined_bits =
                static_cast<u8>(written & static_cast<u8>(~effect.defines));
            if (undefined_bits != 0) {
                block_bits(undefined_bits, Reason::FlagPrevNoProduce);
            }
        }
        if (remaining == 0) break;
        if (is_branch_target_[j]) {
            block_bits(remaining, Reason::FlagLabelBetween);
            break;
        }
        // The entry instruction may not be the lowest index: insns_ is sorted
        // by EA and a shared out-of-line chunk can live below the entry. Stop
        // only when the backward scan actually reaches the entry instruction
        // (flags there come from the caller); scans inside a lower chunk stop
        // at the chunk start (gap, unreachable block or index 0) instead.
        if (j == entry_index_) {
            block_bits(remaining, Reason::FlagPrevNotAdjacent);
            break;
        }
    }
    if (remaining != 0) {
        // Defensive: the loop should have blocked every unresolved bit.
        block_bits(remaining, Reason::FlagPrevNotAdjacent);
    }
    // Deterministic reason precedence: no_produce > label_between > not_adjacent.
    bool saw_no_produce = false;
    bool saw_label = false;
    bool saw_not_adjacent = false;
    for (int b = 0; b < 5; ++b) {
        if (fail_reason[b] == static_cast<u8>(Reason::FlagPrevNoProduce)) {
            saw_no_produce = true;
        } else if (fail_reason[b] == static_cast<u8>(Reason::FlagLabelBetween)) {
            saw_label = true;
        } else if (fail_reason[b] ==
                   static_cast<u8>(Reason::FlagPrevNotAdjacent)) {
            saw_not_adjacent = true;
        }
    }
    if (!saw_no_produce && !saw_label && !saw_not_adjacent) {
        plan->ok = true;
        return true;
    }
    plan->ok = false;
    plan->reason = saw_no_produce
                       ? Reason::FlagPrevNoProduce
                       : (saw_label ? Reason::FlagLabelBetween
                                    : (saw_not_adjacent
                                           ? Reason::FlagPrevNotAdjacent
                                           : Reason::FlagPrevNoProduce));
    std::string detail;
    for (int b = 0; b < 5; ++b) {
        if (fail_reason[b] == 0) continue;
        if (!detail.empty()) detail += "; ";
        detail += bit_names[b];
        detail += "=";
        detail += reason_name(static_cast<Reason>(fail_reason[b]));
    }
    plan->detail = detail;
    return false;
}

bool Lowerer::resolve_flag_merge(std::size_t consumer_index, u8 required,
                                 ConsumerPlan* plan) {
    if (required == 0 || plan == nullptr) return false;
    if (flag_block_out_.size() != blocks_.size()) return false;
    const std::size_t cb = block_of_insn(consumer_index);
    if (cb == kNpos || cb >= blocks_.size() || !blocks_[cb].reachable) {
        return false;
    }
    // The merge consumes flags defined at block entry; allow a
    // flag-preserving fallthrough prefix between the block label and the
    // consumer instruction (never on the entry block itself).
    if (cb == entry_block_) return false;
    if (!is_branch_target_[blocks_[cb].begin]) return false;
    for (std::size_t j = blocks_[cb].begin; j < consumer_index; ++j) {
        if (j > blocks_[cb].begin && is_branch_target_[j]) return false;
        if (insns_[j].ea + insns_[j].length != insns_[j + 1].ea) return false;
        if (insns_[j].op == Op::Jcc || insns_[j].flow == FlowClass::Trap) {
            return false;
        }
        if (flag_effects_[j].non_fallthrough) return false;
        if ((flag_effects_[j].writes & required) != 0) return false;
    }
    std::vector<std::size_t> preds;
    for (const std::size_t p : block_preds_[cb]) {
        if (p < blocks_.size() && blocks_[p].reachable) preds.push_back(p);
    }
    if (preds.empty()) return false;

    std::array<std::vector<std::size_t>, 5> sources;
    for (int b = 0; b < 5; ++b) {
        const u8 bit = static_cast<u8>(1u << b);
        if ((required & bit) == 0) continue;
        for (const std::size_t p : preds) {
            const std::size_t src = flag_block_out_[p][b];
            if (src >= insns_.size()) return false;
            if (states_[src].structural || states_[src].manual_pre) {
                return false;
            }
            const ProducerMeta meta = meta_for_insn(insns_[src]);
            if (meta.kind == FlagKind::None || meta.kind == FlagKind::Sbb ||
                meta.kind == FlagKind::Adc || meta.kind == FlagKind::Rcr) {
                return false;
            }
            if ((flag_effects_[src].defines & bit) == 0) return false;
            bool need_lhs = false;
            bool need_rhs = false;
            bool need_result = false;
            if (!bit_components(meta.kind, meta.width, meta.count, bit,
                                &need_lhs, &need_rhs, &need_result)) {
                return false;
            }
            sources[b].push_back(src);
        }
    }

    for (int b = 0; b < 5; ++b) {
        const u8 bit = static_cast<u8>(1u << b);
        if ((required & bit) == 0) continue;
        if (sources[b].size() != preds.size()) return false;
        const std::string var =
            "fj_" + detail::format_ea_bare(static_cast<u32>(blocks_[cb].start)) + "_" +
            std::to_string(b);
        if (std::find(flag_phi_decls_.begin(), flag_phi_decls_.end(), var) ==
            flag_phi_decls_.end()) {
            flag_phi_decls_.push_back(var);
        }
        plan->phi_expr[b] = var;
        for (std::size_t idx = 0; idx < preds.size(); ++idx) {
            const std::size_t p = preds[idx];
            const std::size_t src = sources[b][idx];
            bool exists = false;
            for (const FlagPhiEdge& edge : flag_phi_edges_[p]) {
                if (edge.to == cb && edge.var == var && edge.bit == bit) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                FlagPhiEdge edge;
                edge.to = cb;
                edge.var = var;
                edge.producer = src;
                edge.bit = bit;
                flag_phi_edges_[p].push_back(std::move(edge));
            }
            plan->merge_sources.emplace_back(src, bit);
        }
    }
    for (int b = 0; b < 5; ++b) plan->src[b] = kNpos;
    plan->analyzed = true;
    plan->ok = true;
    plan->reason = Reason::OpUnsupported;
    plan->detail.clear();
    return true;
}

void Lowerer::emit_flag_phi_edge(std::size_t from, std::size_t to,
                                 std::string& code,
                                 const std::string& indent) const {
    if (from >= flag_phi_edges_.size()) return;
    if (from < blocks_.size() && !blocks_[from].reachable) return;
    for (const FlagPhiEdge& edge : flag_phi_edges_[from]) {
        if (edge.to != to) continue;
        if (edge.producer >= insns_.size()) continue;
        const std::string expr = bit_expr_from_info(
            producer_info_for_plan(edge.producer), edge.bit);
        if (expr.empty()) continue;
        code += indent + edge.var + " = " + expr + ";\n";
    }
}


}  // namespace lower_detail
}  // namespace age::engine::codegen::emit
