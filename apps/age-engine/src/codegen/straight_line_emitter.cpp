// P4a: shared straight-line function emitter. See straight_line_emitter.h for
// the input contract and for what stays in the legacy generate_* wrappers.
#include "codegen/straight_line_emitter.h"

#include <utility>

#include "codegen/classify.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::GuestParam;
using age::engine::abi::HostParam;
using age::engine::abi::Location;

StraightLineEmitError make_error(StraightLineErrorKind kind,
                                 const DecodedInsn& insn) {
    StraightLineEmitError error;
    error.kind = kind;
    error.insn_ea = insn.ea;
    if (!insn.mnemonic.empty()) {
        error.mnemonic = insn.mnemonic;
    }
    return error;
}

bool set_error(StraightLineEmitError* out, StraightLineEmitError error) {
    if (out != nullptr) {
        *out = std::move(error);
    }
    return false;
}

bool fail_at(StraightLineEmitError* out, StraightLineErrorKind kind,
             const DecodedInsn& insn) {
    return set_error(out, make_error(kind, insn));
}

}  // namespace

StraightLineEmitter::StraightLineEmitter(
    const abi::FunctionEntry& entry, const abi::HostSignature& signature,
    std::size_t code_size, StraightLineFrame frame,
    StraightLineDefinitionComment comment)
    : entry_(&entry),
      signature_(signature),
      code_size_(code_size),
      frame_(frame),
      comment_(std::move(comment)) {
    fn_name_ = "lift_fn_" + std::to_string(entry.module) + "_" +
               detail::format_ea(entry.ea).substr(2);
    symbol_ = "age::engine::generated::" + fn_name_;
    signature_text_ = age::engine::abi::host_signature_text(fn_name_, signature_);
    declaration_ = signature_text_ + ";";
}

bool StraightLineEmitter::emit(const StraightLineInsn& item,
                               StraightLineEmitError* error) {
    if (done_) {
        return true;
    }
    if (!emit_impl(item, error)) {
        return false;
    }
    if (!done_) {
        offset_ += item.insn.length;
    }
    return true;
}

bool StraightLineEmitter::finish(LeafCodegenResult* out,
                                 StraightLineEmitError* error) {
    if (!done_) {
        StraightLineEmitError value;
        value.kind = StraightLineErrorKind::kNoReturn;
        return set_error(error, std::move(value));
    }
    if (out != nullptr) {
        *out = result_;
    }
    return true;
}

bool StraightLineEmitter::emit_impl(const StraightLineInsn& item,
                                    StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const InsnFacts& facts = item.facts;

    if (frame_ == StraightLineFrame::StandardEbp) {
        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                    if (offset_ != 0 || saw_push_ebp_) {
                        return fail_at(error,
                                       StraightLineErrorKind::kFramePushNotFirst,
                                       insn);
                    }
                    saw_push_ebp_ = true;
                    return true;
                case StructuralKind::SetFrameBase:
                    if (!saw_push_ebp_ || saw_frame_base_ || in_epilogue_) {
                        return fail_at(
                            error,
                            StraightLineErrorKind::kFrameSetBaseOutOfOrder, insn);
                    }
                    saw_frame_base_ = true;
                    return true;
                case StructuralKind::PopEbp:
                    if (!saw_frame_base_ || in_epilogue_) {
                        return fail_at(
                            error, StraightLineErrorKind::kFramePopOutOfOrder,
                            insn);
                    }
                    in_epilogue_ = true;
                    return true;
                case StructuralKind::Ret:
                case StructuralKind::RetImm:
                    if (!in_epilogue_) {
                        return fail_at(
                            error, StraightLineErrorKind::kFrameRetWithoutPop,
                            insn);
                    }
                    return emit_return(item, error);
                default:
                    return fail_at(
                        error, StraightLineErrorKind::kStructuralUnsupported,
                        insn);
            }
        }
        if (!saw_push_ebp_ || !saw_frame_base_) {
            return fail_at(error,
                           StraightLineErrorKind::kFramePrologueMissing, insn);
        }
        if (in_epilogue_) {
            return fail_at(
                error, StraightLineErrorKind::kFrameInstructionAfterEpilogue,
                insn);
        }
        if (facts.role != InsnRole::Direct) {
            return fail_at(error, StraightLineErrorKind::kRoleUnsupported,
                           insn);
        }
    } else {
        if (facts.role == InsnRole::Structural) {
            switch (facts.structure) {
                case StructuralKind::PushEbp:
                case StructuralKind::PopEbp:
                case StructuralKind::SetFrameBase:
                case StructuralKind::RestoreStack:
                case StructuralKind::Leave:
                case StructuralKind::SubEspImm:
                    return true;
                case StructuralKind::Ret:
                case StructuralKind::RetImm:
                    break;
                case StructuralKind::None:
                default:
                    return fail_at(
                        error, StraightLineErrorKind::kStructuralUnsupported,
                        insn);
            }
        } else if (facts.role != InsnRole::Direct) {
            return fail_at(error, StraightLineErrorKind::kRoleUnsupported,
                           insn);
        }
        if (facts.structure == StructuralKind::Ret ||
            facts.structure == StructuralKind::RetImm) {
            return emit_return(item, error);
        }
    }

    if (insn.op == Op::Nop) {
        return true;
    }

    if (insn.op == Op::Mov) {
        return emit_mov(item, error);
    }
    if (insn.op == Op::Movzx) {
        return emit_movzx(item, error);
    }

    const char* arithmetic_op = nullptr;
    switch (insn.op) {
        case Op::Add: arithmetic_op = "+"; break;
        case Op::Sub: arithmetic_op = "-"; break;
        case Op::And: arithmetic_op = "&"; break;
        case Op::Or: arithmetic_op = "|"; break;
        case Op::Xor: arithmetic_op = "^"; break;
        default: break;
    }
    if (arithmetic_op != nullptr) {
        return emit_arithmetic(item, arithmetic_op, error);
    }
    if (insn.op == Op::Div) {
        return emit_div(item, error);
    }

    return fail_at(error, StraightLineErrorKind::kUnknownOp, insn);
}

bool StraightLineEmitter::emit_return(const StraightLineInsn& item,
                                      StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const InsnFacts& facts = item.facts;

    if (!regs_[static_cast<u8>(Gpr32::Eax)].has_value()) {
        return fail_at(error,
                       StraightLineErrorKind::kReturnValueUndefined, insn);
    }
    const u32 ret_imm =
        facts.structure == StructuralKind::RetImm
            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
            : 0;
    if (ret_imm != entry_->abi.cleanup.ret_imm_bytes) {
        StraightLineEmitError value = make_error(
            StraightLineErrorKind::kRetImmMismatch, insn);
        value.ret_imm = ret_imm;
        value.abi_ret_imm = entry_->abi.cleanup.ret_imm_bytes;
        return set_error(error, std::move(value));
    }
    if (offset_ + insn.length != code_size_) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kTrailingBytes, insn);
        value.trailing_bytes =
            static_cast<u32>(code_size_ - (offset_ + insn.length));
        value.trailing_ea = insn.ea + static_cast<guest_ea>(insn.length);
        return set_error(error, std::move(value));
    }

    std::string definition;
    definition += "// guest fn " + detail::format_ea(entry_->ea);
    std::string comment;
    if (!comment_.before_read_helpers.empty() ||
        comment_.include_read_helpers) {
        comment += comment_.before_read_helpers;
        if (comment_.include_read_helpers) {
            comment += read_helpers_text();
            comment += comment_.after_read_helpers;
        }
    }
    definition += comment;
    definition += "\n";
    definition += signature_text_ + " {\n";
    for (const std::string& line : body_lines_) {
        definition += line;
        definition += "\n";
    }
    definition += "    return " +
                  regs_[static_cast<u8>(Gpr32::Eax)].value() + ";\n";
    definition += "}";

    result_.symbol = symbol_;
    result_.declaration = declaration_;
    result_.definition = std::move(definition);
    done_ = true;
    return true;
}

bool StraightLineEmitter::emit_mov(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kMovArity, insn);
    }
    u8 dst_index = 0;
    if (!require_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    const Operand& src = insn.operands[1];
    std::string value_name;
    if (src.kind == OperandKind::Reg) {
        std::string source_value;
        if (!read_value_reg(src, &source_value, insn, error)) {
            return false;
        }
        const u8 src_index = src.reg.index;
        value_name = emit_value(std::move(source_value));
        known_zero_[dst_index] = known_zero_[src_index];
    } else if (src.kind == OperandKind::Imm) {
        value_name =
            emit_value(detail::format_u32_literal(static_cast<u32>(src.imm)));
        known_zero_[dst_index] = static_cast<u32>(src.imm) == 0u;
    } else if (src.kind == OperandKind::Mem) {
        u32 disp = 0;
        if (v2_simple_frame_arg_slot(src, &disp)) {
            const std::optional<std::size_t> index = param_for_disp(disp);
            if (!index.has_value()) {
                StraightLineEmitError value =
                    make_error(StraightLineErrorKind::kStackArgUnmapped, insn);
                value.stack_disp = disp;
                return set_error(error, std::move(value));
            }
            value_name = emit_value(param_expr(*index));
            known_zero_[dst_index] = false;
        } else if (v2_memory_read_operand(src, nullptr)) {
            if (!read_memory_u32(src, &value_name, insn, error)) {
                return false;
            }
            known_zero_[dst_index] = false;
        } else {
            return fail_at(
                error, StraightLineErrorKind::kMovMemorySourceUnsupported,
                insn);
        }
    } else {
        return fail_at(error, StraightLineErrorKind::kMovSourceUnsupported,
                       insn);
    }
    regs_[dst_index] = std::move(value_name);
    return true;
}

bool StraightLineEmitter::emit_movzx(const StraightLineInsn& item,
                                     StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kMovzxArity, insn);
    }
    u8 dst_index = 0;
    if (!require_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    const Operand& src = insn.operands[1];
    if (src.kind != OperandKind::Mem ||
        !v2_memory_read8_operand(src, nullptr)) {
        return fail_at(error, StraightLineErrorKind::kMovzxShape, insn);
    }
    std::string value_name;
    if (!read_memory_u8(src, &value_name, insn, error)) {
        return false;
    }
    known_zero_[dst_index] = false;
    regs_[dst_index] = std::move(value_name);
    return true;
}

bool StraightLineEmitter::emit_arithmetic(const StraightLineInsn& item,
                                          const char* op,
                                          StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    u8 dst_index = 0;
    if (!require_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    if (detail::is_zeroing_idiom(insn, insn.operands[0], insn.operands[1])) {
        regs_[dst_index] = emit_value("0u");
        known_zero_[dst_index] = true;
        return true;
    }
    std::string lhs_value;
    if (!read_value_reg(insn.operands[0], &lhs_value, insn, error)) {
        return false;
    }
    const Operand& src = insn.operands[1];
    std::string rhs_value;
    if (src.kind == OperandKind::Imm) {
        rhs_value = detail::format_u32_literal(static_cast<u32>(src.imm));
    } else if (src.kind == OperandKind::Reg) {
        if (!read_value_reg(src, &rhs_value, insn, error)) {
            return false;
        }
    } else if (src.kind == OperandKind::Mem &&
               v2_memory_read_operand(src, nullptr)) {
        if (!read_memory_u32(src, &rhs_value, insn, error)) {
            return false;
        }
    } else {
        return fail_at(error,
                       StraightLineErrorKind::kArithmeticSourceUnsupported,
                       insn);
    }
    regs_[dst_index] =
        emit_value("(" + lhs_value + " " + op + " " + rhs_value + ")");
    known_zero_[dst_index] = false;
    return true;
}

bool StraightLineEmitter::emit_div(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Mem) {
        return fail_at(error, StraightLineErrorKind::kDivOperandShape, insn);
    }
    u32 disp = 0;
    if (!v2_simple_frame_arg_slot(insn.operands[0], &disp)) {
        return fail_at(error,
                       StraightLineErrorKind::kDivDivisorNotStackArg, insn);
    }
    const std::optional<std::size_t> index = param_for_disp(disp);
    if (!index.has_value()) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kDivStackArgUnmapped, insn);
        value.stack_disp = disp;
        return set_error(error, std::move(value));
    }
    const std::optional<std::string>& eax_value =
        regs_[static_cast<u8>(Gpr32::Eax)];
    const std::optional<std::string>& edx_value =
        regs_[static_cast<u8>(Gpr32::Edx)];
    if (!eax_value.has_value() || !edx_value.has_value()) {
        return fail_at(error, StraightLineErrorKind::kDivOperandUndefined,
                       insn);
    }
    if (!known_zero_[static_cast<u8>(Gpr32::Edx)]) {
        return fail_at(error, StraightLineErrorKind::kDivEdxNotZero, insn);
    }
    const std::string div_value = "v" + std::to_string(next_value_++);
    body_lines_.push_back(
        "    const age::engine::rt::U32DivResult " + div_value +
        " = age::engine::rt::div_u32_zero_edx(" + eax_value.value() + ", " +
        param_expr(*index) + ");");
    const std::string quotient = "v" + std::to_string(next_value_++);
    body_lines_.push_back("    const u32 " + quotient + " = " + div_value +
                          ".quotient;");
    const std::string remainder = "v" + std::to_string(next_value_++);
    body_lines_.push_back("    const u32 " + remainder + " = " + div_value +
                          ".remainder;");
    regs_[static_cast<u8>(Gpr32::Eax)] = quotient;
    regs_[static_cast<u8>(Gpr32::Edx)] = remainder;
    known_zero_[static_cast<u8>(Gpr32::Eax)] = false;
    known_zero_[static_cast<u8>(Gpr32::Edx)] = false;
    return true;
}

std::string StraightLineEmitter::emit_value(std::string expression) {
    std::string name = "v" + std::to_string(next_value_++);
    body_lines_.push_back("    const u32 " + name + " = " + expression + ";");
    return name;
}

std::optional<std::size_t> StraightLineEmitter::param_for_disp(
    u32 disp) const {
    if (disp < 8 || ((disp - 8) % 4) != 0) {
        return std::nullopt;
    }
    const u32 off = disp - 8;
    for (std::size_t i = 0; i < entry_->abi.params.size(); ++i) {
        const GuestParam& p = entry_->abi.params[i];
        if (p.loc.kind == Location::Kind::Stack && p.loc.stack_off == off) {
            return i;
        }
    }
    return std::nullopt;
}

std::string StraightLineEmitter::param_expr(std::size_t index) const {
    for (const HostParam& p : signature_.params) {
        if (p.origin != HostParam::Origin::Base &&
            p.guest_param_index == index) {
            return p.name;
        }
    }
    return signature_.params[1 + index].name;
}

bool StraightLineEmitter::read_value_reg(const Operand& operand,
                                         std::string* value_out,
                                         const DecodedInsn& insn,
                                         StraightLineEmitError* error) const {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 ||
        operand.reg.index >= detail::kGprCount) {
        return fail_at(error, StraightLineErrorKind::kReadSourceNotGpr, insn);
    }
    return read_gpr_value(operand.reg.index, value_out, insn, error);
}

bool StraightLineEmitter::read_gpr_value(u8 index, std::string* value_out,
                                         const DecodedInsn& insn,
                                         StraightLineEmitError* error) const {
    if (index >= detail::kGprCount) {
        return fail_at(error,
                       StraightLineErrorKind::kReadRegisterIndexInvalid, insn);
    }
    if (detail::is_frame_gpr(index)) {
        return fail_at(error, StraightLineErrorKind::kReadFrameRegister, insn);
    }
    if (!regs_[index].has_value()) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kReadUndefinedGpr, insn);
        value.gpr = index;
        return set_error(error, std::move(value));
    }
    *value_out = regs_[index].value();
    return true;
}

bool StraightLineEmitter::require_value_dst(const Operand& operand,
                                            u8* index_out,
                                            const DecodedInsn& insn,
                                            StraightLineEmitError* error) const {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 ||
        operand.reg.index >= detail::kGprCount) {
        return fail_at(error, StraightLineErrorKind::kWriteDestinationNotGpr,
                       insn);
    }
    if (!detail::is_leaf_writable_gpr(operand.reg.index)) {
        StraightLineEmitError value = make_error(
            StraightLineErrorKind::kWriteRegisterRestriction, insn);
        value.gpr = operand.reg.index;
        return set_error(error, std::move(value));
    }
    *index_out = operand.reg.index;
    return true;
}

bool StraightLineEmitter::read_memory_u32(const Operand& operand,
                                          std::string* value_out,
                                          const DecodedInsn& insn,
                                          StraightLineEmitError* error) {
    u32 disp = 0;
    if (!v2_memory_read_operand(operand, &disp)) {
        return fail_at(error,
                       StraightLineErrorKind::kMemoryReadUnsupported32, insn);
    }
    std::string base_value;
    if (!read_gpr_value(operand.mem.base.index, &base_value, insn, error)) {
        return false;
    }
    std::string ea_value = base_value;
    if (disp != 0u) {
        ea_value = emit_value("(" + base_value + " + " +
                              detail::format_u32_literal(disp) + ")");
    }
    *value_out =
        emit_value("age::engine::mem::rd32(base, " + ea_value + ")");
    used_rd32_ = true;
    return true;
}

bool StraightLineEmitter::read_memory_u8(const Operand& operand,
                                         std::string* value_out,
                                         const DecodedInsn& insn,
                                         StraightLineEmitError* error) {
    u32 disp = 0;
    if (!v2_memory_read8_operand(operand, &disp)) {
        return fail_at(error,
                       StraightLineErrorKind::kMemoryReadUnsupported8, insn);
    }
    std::string base_value;
    if (!read_gpr_value(operand.mem.base.index, &base_value, insn, error)) {
        return false;
    }
    std::string ea_value = base_value;
    if (disp != 0u) {
        ea_value = emit_value("(" + base_value + " + " +
                              detail::format_u32_literal(disp) + ")");
    }
    *value_out = emit_value(
        "static_cast<u32>(age::engine::mem::rd8(base, " + ea_value + "))");
    used_rd8_ = true;
    return true;
}

std::string StraightLineEmitter::read_helpers_text() const {
    if (used_rd32_ && used_rd8_) {
        return "age::engine::mem::rd32/rd8";
    }
    if (used_rd8_) {
        return "age::engine::mem::rd8";
    }
    return "age::engine::mem::rd32";
}

}  // namespace age::engine::codegen
