// P4a/P4b: shared straight-line function emitter. See straight_line_emitter.h
// for the input contract and for what stays in the legacy generate_* wrappers.
#include "codegen/straight_line_emitter.h"

#include <utility>

#include "codegen/classify.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::GuestParam;
using age::engine::abi::HostParam;
using age::engine::abi::Location;

constexpr FlagsMask kMaterializableFlags =
    kFlagCf | kFlagZf | kFlagSf | kFlagOf;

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

const char* reg_short_name(u8 index) {
    static constexpr const char* kNames[detail::kGprCount] = {
        "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    };
    return index < detail::kGprCount ? kNames[index] : "unknown";
}

}  // namespace

StraightLineFlagsPlan analyze_straight_line_flags(
    std::span<const StraightLineInsn> insns) {
    StraightLineFlagsPlan plan;
    plan.live_after.resize(insns.size());
    FlagsMask live = 0;
    for (std::size_t i = insns.size(); i-- > 0;) {
        plan.live_after[i] = live;
        const FlagsMask written =
            insns[i].facts.flags.written & kMaterializableFlags;
        const FlagsMask read = insns[i].facts.flags.read & kMaterializableFlags;
        live = (read | (live & ~written)) & kMaterializableFlags;
    }
    plan.entry_live = live;
    for (FlagsMask mask : plan.live_after) {
        plan.materialized |= mask;
    }
    plan.materialized &= kMaterializableFlags;
    return plan;
}

StraightLineEmitter::StraightLineEmitter(
    const abi::FunctionEntry& entry, const abi::HostSignature& signature,
    std::size_t code_size, StraightLineEmitterConfig config)
    : entry_(&entry),
      signature_(signature),
      code_size_(code_size),
      config_(std::move(config)) {
    fn_name_ = "lift_fn_" + std::to_string(entry.module) + "_" +
               detail::format_ea(entry.ea).substr(2);
    symbol_ = "age::engine::generated::" + fn_name_;
    signature_text_ = age::engine::abi::host_signature_text(fn_name_, signature_);
    declaration_ = signature_text_ + ";";

    if (named_registers()) {
        const abi::RetKind ret_kind = entry.abi.ret.kind;
        local_registers_[static_cast<u8>(Gpr32::Eax)] = true;
        local_registers_[static_cast<u8>(Gpr32::Ecx)] = true;
        local_registers_[static_cast<u8>(Gpr32::Edx)] = true;
        if (ret_kind == abi::RetKind::I64) {
            local_registers_[static_cast<u8>(Gpr32::Esi)] = true;
            local_registers_[static_cast<u8>(Gpr32::Edi)] = true;
        }
        for (std::size_t i = 0; i < detail::kGprCount; ++i) {
            if (local_registers_[i]) {
                regs_[i] = reg_var(static_cast<u8>(i));
            }
        }
        arg_slot_locals_ = ret_kind == abi::RetKind::F64;

        for (const HostParam& param : signature_.params) {
            if (param.origin != HostParam::Origin::This) {
                continue;
            }
            this_arg_ = param.name;
            if (param.guest_param_index >= entry.abi.params.size()) {
                continue;
            }
            const Location& loc =
                entry.abi.params[param.guest_param_index].loc;
            if (loc.kind != Location::Kind::Reg) {
                continue;
            }
            switch (loc.reg) {
                case abi::Reg::EAX:
                    this_reg_ = static_cast<u8>(Gpr32::Eax);
                    break;
                case abi::Reg::ECX:
                    this_reg_ = static_cast<u8>(Gpr32::Ecx);
                    break;
                case abi::Reg::EDX:
                    this_reg_ = static_cast<u8>(Gpr32::Edx);
                    break;
                default:
                    break;
            }
        }
        if (this_reg_.has_value()) {
            defined_[*this_reg_] = true;
            if (!regs_[*this_reg_].has_value()) {
                regs_[*this_reg_] = reg_var(*this_reg_);
            }
        }
    }
}

std::string StraightLineEmitter::reg_var(u8 index) const {
    return std::string("r_") + reg_short_name(index);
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

    std::string return_expression;
    switch (entry_->abi.ret.kind) {
        case abi::RetKind::F64:
            return_expression = "st0";
            break;
        case abi::RetKind::I64:
            return_expression =
                "(static_cast<u64>(" +
                regs_[static_cast<u8>(Gpr32::Edx)].value() +
                ") << 32) | static_cast<u64>(" +
                regs_[static_cast<u8>(Gpr32::Eax)].value() + ")";
            break;
        case abi::RetKind::I32:
        default:
            return_expression =
                regs_[static_cast<u8>(Gpr32::Eax)].value();
            break;
    }

    std::string definition;
    definition += "// guest fn " + detail::format_ea(entry_->ea);
    std::string comment;
    if (!config_.comment.before_read_helpers.empty() ||
        config_.comment.include_read_helpers) {
        comment += config_.comment.before_read_helpers;
        if (config_.comment.include_read_helpers) {
            comment += read_helpers_text();
            comment += config_.comment.after_read_helpers;
        }
    }
    definition += comment;
    definition += "\n";
    for (const std::string& line : config_.comment.header_lines) {
        definition += line;
        definition += "\n";
    }
    definition += signature_text_ + " {\n";

    const struct {
        FlagsMask bit;
        const char* short_name;
    } flag_decls[] = {
        {kFlagCf, "cf"},
        {kFlagZf, "zf"},
        {kFlagSf, "sf"},
        {kFlagOf, "of"},
    };
    for (const auto& flag : flag_decls) {
        if ((config_.materialized_flags & flag.bit) != 0) {
            definition += "    bool f_";
            definition += flag.short_name;
            definition += " = false;\n";
        }
    }

    if (named_registers()) {
        const std::size_t local_order[] = {
            static_cast<std::size_t>(Gpr32::Eax),
            static_cast<std::size_t>(Gpr32::Ecx),
            static_cast<std::size_t>(Gpr32::Edx),
            static_cast<std::size_t>(Gpr32::Esi),
            static_cast<std::size_t>(Gpr32::Edi),
        };
        for (std::size_t index : local_order) {
            if (!local_registers_[index]) {
                continue;
            }
            const bool is_this =
                this_reg_.has_value() && *this_reg_ == static_cast<u8>(index);
            definition += "    u32 " + reg_var(static_cast<u8>(index)) +
                          " = " + (is_this ? this_arg_ : "0u") + ";\n";
        }
        const std::size_t saved_order[] = {
            static_cast<std::size_t>(Gpr32::Esi),
            static_cast<std::size_t>(Gpr32::Edi),
        };
        for (std::size_t index : saved_order) {
            if (saved_slots_[index]) {
                definition += "    u32 saved_";
                definition += reg_short_name(static_cast<u8>(index));
                definition += " = 0u;\n";
            }
        }
        if (arg_slot_locals_) {
            for (std::size_t i = 0; i < entry_->abi.params.size(); ++i) {
                definition += "    u32 arg_slot_" + std::to_string(i) +
                              " = " + param_expr(i) + ";\n";
            }
            definition += "    double st0 = 0.0;\n";
        }
    }

    for (const std::string& line : body_lines_) {
        definition += line;
        definition += "\n";
    }
    definition += "    return " + return_expression + ";\n";
    definition += "}";

    result_.symbol = symbol_;
    result_.declaration = declaration_;
    result_.definition = std::move(definition);
    if (out != nullptr) {
        *out = result_;
    }
    return true;
}

bool StraightLineEmitter::emit_impl(const StraightLineInsn& item,
                                    StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const InsnFacts& facts = item.facts;

    if (config_.frame == StraightLineFrame::StandardEbp) {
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
                case StructuralKind::PushCalleeSaved:
                    if (in_epilogue_) {
                        return fail_at(
                            error,
                            StraightLineErrorKind::kFrameInstructionAfterEpilogue,
                            insn);
                    }
                    return emit_push_callee_saved(item, error);
                case StructuralKind::PopCalleeSaved:
                    if (in_epilogue_) {
                        return fail_at(
                            error,
                            StraightLineErrorKind::kFrameInstructionAfterEpilogue,
                            insn);
                    }
                    return emit_pop_callee_saved(item, error);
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
                case StructuralKind::PushCalleeSaved:
                case StructuralKind::PopCalleeSaved:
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
    if (insn.op == Op::Shl) {
        return emit_shift(item, error);
    }
    if (insn.op == Op::Shld) {
        return emit_shld(item, error);
    }
    if (insn.op == Op::Cdq) {
        return emit_cdq(item, error);
    }
    if (insn.op == Op::Cmp || insn.op == Op::Test) {
        return emit_cmp_test(item, error);
    }
    if (insn.op == Op::Sbb) {
        return emit_sbb(item, error);
    }
    if (insn.op == Op::Neg) {
        return emit_neg(item, error);
    }
    if (insn.op == Op::Lea) {
        return emit_lea(item, error);
    }
    if (insn.op == Op::Fld) {
        return emit_fld(item, error);
    }

    return fail_at(error, StraightLineErrorKind::kUnknownOp, insn);
}

bool StraightLineEmitter::emit_return(const StraightLineInsn& item,
                                      StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const InsnFacts& facts = item.facts;

    auto check_cleanup = [&]() -> bool {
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
        return true;
    };

    auto check_trailing = [&]() -> bool {
        if (offset_ + insn.length != code_size_) {
            StraightLineEmitError value =
                make_error(StraightLineErrorKind::kTrailingBytes, insn);
            value.trailing_bytes =
                static_cast<u32>(code_size_ - (offset_ + insn.length));
            value.trailing_ea = insn.ea + static_cast<guest_ea>(insn.length);
            return set_error(error, std::move(value));
        }
        return true;
    };

    auto check_value = [&]() -> bool {
        switch (entry_->abi.ret.kind) {
            case abi::RetKind::F64:
                return true;
            case abi::RetKind::I64: {
                std::string value;
                if (!read_gpr_value(static_cast<u8>(Gpr32::Eax), &value, insn,
                                    error) ||
                    !read_gpr_value(static_cast<u8>(Gpr32::Edx), &value, insn,
                                    error)) {
                    return false;
                }
                return true;
            }
            case abi::RetKind::I32:
            default:
                if (named_registers()) {
                    std::string value;
                    return read_gpr_value(static_cast<u8>(Gpr32::Eax), &value,
                                          insn, error);
                }
                if (!defined_[static_cast<u8>(Gpr32::Eax)]) {
                    return fail_at(error,
                                   StraightLineErrorKind::kReturnValueUndefined,
                                   insn);
                }
                return true;
        }
    };

    if (config_.return_check_order ==
        StraightLineReturnCheckOrder::CleanupThenValue) {
        if (!check_cleanup() || !check_value() || !check_trailing()) {
            return false;
        }
    } else {
        if (!check_value() || !check_cleanup() || !check_trailing()) {
            return false;
        }
    }
    done_ = true;
    return true;
}

bool StraightLineEmitter::emit_mov(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kMovArity, insn);
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind == OperandKind::Mem) {
        return emit_mov_memory_destination(item, error);
    }
    u8 dst_index = 0;
    if (!begin_value_dst(dst, &dst_index, insn, error)) {
        return false;
    }
    std::string value_name;
    bool zero = false;
    if (src.kind == OperandKind::Reg) {
        std::string source_value;
        if (!read_value_reg(src, &source_value, insn, error)) {
            return false;
        }
        value_name = std::move(source_value);
        zero = known_zero_[src.reg.index];
    } else if (src.kind == OperandKind::Imm) {
        value_name =
            detail::format_u32_literal(static_cast<u32>(src.imm));
        zero = static_cast<u32>(src.imm) == 0u;
    } else if (src.kind == OperandKind::Mem) {
        u32 disp = 0;
        if (v2_simple_frame_arg_slot(src, &disp)) {
            if (!stack_arg_value(disp, &value_name, insn, error)) {
                return false;
            }
            zero = false;
        } else if (v2_memory_read_operand(src, nullptr)) {
            if (!read_memory_expr(src, false, &value_name, insn, error)) {
                return false;
            }
            zero = false;
        } else {
            return fail_at(
                error, StraightLineErrorKind::kMovMemorySourceUnsupported,
                insn);
        }
    } else {
        return fail_at(error, StraightLineErrorKind::kMovSourceUnsupported,
                       insn);
    }
    if (!assign_reg(dst_index, value_name, insn, error)) {
        return false;
    }
    known_zero_[dst_index] = zero;
    return true;
}

bool StraightLineEmitter::emit_mov_memory_destination(
    const StraightLineInsn& item, StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (arg_slot_locals_) {
        u32 disp = 0;
        if (!v2_simple_frame_arg_slot(dst, &disp) ||
            !detail::is_value_gpr32(src, nullptr)) {
            return fail_at(error,
                           StraightLineErrorKind::kArgSlotWriteShape, insn);
        }
        if (disp != 8u) {
            StraightLineEmitError value = make_error(
                StraightLineErrorKind::kArgSlotWriteNotModeled, insn);
            value.stack_disp = disp;
            return set_error(error, std::move(value));
        }
        std::string source_value;
        if (!read_value_reg(src, &source_value, insn, error)) {
            return false;
        }
        std::string slot;
        if (!stack_arg_value(disp, &slot, insn, error)) {
            return false;
        }
        body_lines_.push_back("    " + slot + " = " + source_value + ";");
        return true;
    }
    u32 disp = 0;
    if (!v2_memory_read_operand(dst, &disp) ||
        !detail::is_value_gpr32(src, nullptr)) {
        return fail_at(error, StraightLineErrorKind::kMemoryStoreShape, insn);
    }
    std::string base_value;
    if (!read_gpr_value(dst.mem.base.index, &base_value, insn, error)) {
        return false;
    }
    std::string source_value;
    if (!read_value_reg(src, &source_value, insn, error)) {
        return false;
    }
    std::string ea = base_value;
    if (disp != 0u) {
        ea = "(" + base_value + " + " + detail::format_u32_literal(disp) + ")";
    }
    body_lines_.push_back("    age::engine::mem::wr32(base, " + ea + ", " +
                          source_value + ");");
    return true;
}

bool StraightLineEmitter::emit_movzx(const StraightLineInsn& item,
                                     StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kMovzxArity, insn);
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    u8 dst_index = 0;
    if (named_registers()) {
        if (!detail::is_value_gpr32(dst, &dst_index) || src.kind != OperandKind::Mem ||
            !v2_memory_read8_operand(src, nullptr)) {
            return fail_at(error, StraightLineErrorKind::kMovzxShape, insn);
        }
    } else {
        if (!begin_value_dst(dst, &dst_index, insn, error)) {
            return false;
        }
        if (src.kind != OperandKind::Mem ||
            !v2_memory_read8_operand(src, nullptr)) {
            return fail_at(error, StraightLineErrorKind::kMovzxShape, insn);
        }
    }
    std::string value_name;
    if (!read_memory_expr(src, true, &value_name, insn, error)) {
        return false;
    }
    if (!assign_reg(dst_index, value_name, insn, error)) {
        return false;
    }
    known_zero_[dst_index] = false;
    return true;
}

bool StraightLineEmitter::emit_arithmetic(const StraightLineInsn& item,
                                          const char* op,
                                          StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    const Operand& dst_operand = insn.operands[0];
    u8 dst_index = 0;
    if (!begin_value_dst(dst_operand, &dst_index, insn, error)) {
        return false;
    }
    if (detail::is_zeroing_idiom(insn, insn.operands[0], insn.operands[1])) {
        if (!assign_reg(dst_index, "0u", insn, error)) {
            return false;
        }
        known_zero_[dst_index] = true;
        return true;
    }
    std::string lhs_value;
    if (!read_value_reg(dst_operand, &lhs_value, insn, error)) {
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
        if (!read_memory_expr(src, false, &rhs_value, insn, error)) {
            return false;
        }
        if (!named_registers()) {
            rhs_value = materialize_value(std::move(rhs_value));
        }
    } else {
        return fail_at(error,
                       StraightLineErrorKind::kArithmeticSourceUnsupported,
                       insn);
    }
    const std::string expression =
        "(" + lhs_value + " " + op + " " + rhs_value + ")";
    if (!assign_reg(dst_index, expression, insn, error)) {
        return false;
    }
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
    const bool eax_defined = defined_[static_cast<u8>(Gpr32::Eax)];
    const bool edx_defined = defined_[static_cast<u8>(Gpr32::Edx)];
    if (!eax_defined || !edx_defined) {
        return fail_at(error, StraightLineErrorKind::kDivOperandUndefined,
                       insn);
    }
    if (!known_zero_[static_cast<u8>(Gpr32::Edx)]) {
        return fail_at(error, StraightLineErrorKind::kDivEdxNotZero, insn);
    }
    const std::string div_value = "v" + std::to_string(next_value_++);
    body_lines_.push_back(
        "    const age::engine::rt::U32DivResult " + div_value +
        " = age::engine::rt::div_u32_zero_edx(" +
        regs_[static_cast<u8>(Gpr32::Eax)].value() + ", " +
        param_expr(*index) + ");");
    const std::string quotient = "v" + std::to_string(next_value_++);
    body_lines_.push_back("    const u32 " + quotient + " = " + div_value +
                          ".quotient;");
    const std::string remainder = "v" + std::to_string(next_value_++);
    body_lines_.push_back("    const u32 " + remainder + " = " + div_value +
                          ".remainder;");
    regs_[static_cast<u8>(Gpr32::Eax)] = quotient;
    regs_[static_cast<u8>(Gpr32::Edx)] = remainder;
    defined_[static_cast<u8>(Gpr32::Eax)] = true;
    defined_[static_cast<u8>(Gpr32::Edx)] = true;
    known_zero_[static_cast<u8>(Gpr32::Eax)] = false;
    known_zero_[static_cast<u8>(Gpr32::Edx)] = false;
    return true;
}

bool StraightLineEmitter::emit_shift(const StraightLineInsn& item,
                                     StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    u8 dst_index = 0;
    if (!begin_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    std::string lhs_value;
    if (!read_value_reg(insn.operands[0], &lhs_value, insn, error)) {
        return false;
    }
    const u32 count = static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
    if (count != 0u) {
        const std::string expression =
            "(" + lhs_value + " << " + std::to_string(count) + ")";
        if (!assign_reg(dst_index, expression, insn, error)) {
            return false;
        }
    } else if (!mark_reg_written(dst_index, insn, error)) {
        return false;
    }
    known_zero_[dst_index] = false;
    return true;
}

bool StraightLineEmitter::emit_shld(const StraightLineInsn& item,
                                    StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 3) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    u8 dst_index = 0;
    if (!begin_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    std::string dst_value;
    if (!read_value_reg(insn.operands[0], &dst_value, insn, error)) {
        return false;
    }
    std::string src_value;
    if (!read_value_reg(insn.operands[1], &src_value, insn, error)) {
        return false;
    }
    const u32 count = static_cast<u32>(insn.operands[2].imm) & 0x1Fu;
    if (count != 0u) {
        const std::string expression =
            "((" + dst_value + " << " + std::to_string(count) + ") | (" +
            src_value + " >> " + std::to_string(32u - count) + "))";
        if (!assign_reg(dst_index, expression, insn, error)) {
            return false;
        }
    } else if (!mark_reg_written(dst_index, insn, error)) {
        return false;
    }
    known_zero_[dst_index] = false;
    return true;
}

bool StraightLineEmitter::emit_cdq(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    std::string eax_value;
    if (!read_gpr_value(static_cast<u8>(Gpr32::Eax), &eax_value, insn,
                        error)) {
        return false;
    }
    const std::string expression =
        "((" + eax_value + " & 0x80000000u) != 0u ? 0xffffffffu : 0u)";
    if (!assign_reg(static_cast<u8>(Gpr32::Edx), expression, insn, error)) {
        return false;
    }
    return true;
}

bool StraightLineEmitter::emit_cmp_test(const StraightLineInsn& item,
                                        StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kCmpTestArity, insn);
    }
    std::string lhs;
    std::string rhs;
    if (!read_operand_expr(insn.operands[0], &lhs, insn, error) ||
        !read_operand_expr(insn.operands[1], &rhs, insn, error)) {
        return false;
    }
    const bool test = insn.op == Op::Test;
    const FlagsMask live =
        item.live_flags_after & config_.materialized_flags;
    if ((live & kFlagCf) != 0) {
        body_lines_.push_back(
            test ? "    f_cf = false;"
                 : "    f_cf = (" + lhs + " < " + rhs + ");");
    }
    if ((live & kFlagZf) != 0) {
        body_lines_.push_back(
            test ? "    f_zf = ((" + lhs + " & " + rhs + ") == 0u);"
                 : "    f_zf = (" + lhs + " == " + rhs + ");");
    }
    if ((live & kFlagSf) != 0) {
        if (test) {
            body_lines_.push_back("    f_sf = ((" + lhs + " & " + rhs +
                                  ") & 0x80000000u) != 0u;");
        } else {
            body_lines_.push_back("    f_sf = ((" + lhs + " - " + rhs +
                                  ") & 0x80000000u) != 0u;");
        }
    }
    if ((live & kFlagOf) != 0) {
        if (test) {
            body_lines_.push_back("    f_of = false;");
        } else {
            body_lines_.push_back(
                "    f_of = ((((" + lhs + " ^ " + rhs + ") & (" + lhs +
                " ^ (" + lhs + " - " + rhs + "))) & 0x80000000u) != 0u);");
        }
    }
    return true;
}

bool StraightLineEmitter::emit_sbb(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    u8 dst_index = 0;
    if (!begin_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    std::string lhs;
    if (!read_value_reg(insn.operands[0], &lhs, insn, error)) {
        return false;
    }
    const Operand& src = insn.operands[1];
    std::string rhs;
    if (src.kind == OperandKind::Reg) {
        if (!read_value_reg(src, &rhs, insn, error)) {
            return false;
        }
    } else if (src.kind == OperandKind::Imm) {
        rhs = detail::format_u32_literal(static_cast<u32>(src.imm));
    } else {
        return fail_at(error, StraightLineErrorKind::kSbbSourceUnsupported,
                       insn);
    }
    if ((config_.materialized_flags & kFlagCf) == 0) {
        return fail_at(error, StraightLineErrorKind::kSbbFlagNotLive, insn);
    }
    const std::string expression =
        "(" + lhs + " - " + rhs + " - static_cast<u32>(f_cf))";
    if (!assign_reg(dst_index, expression, insn, error)) {
        return false;
    }
    const std::string result = regs_[dst_index].value();
    const FlagsMask live =
        item.live_flags_after & config_.materialized_flags;
    if ((live & kFlagCf) != 0) {
        body_lines_.push_back("    f_cf = ((" + lhs + " < " + rhs +
                              ") || (f_cf && (" + lhs + " == " + rhs +
                              ")));");
    }
    if ((live & kFlagZf) != 0) {
        body_lines_.push_back("    f_zf = (" + result + " == 0u);");
    }
    if ((live & kFlagSf) != 0) {
        body_lines_.push_back("    f_sf = ((" + result +
                              " & 0x80000000u) != 0u);");
    }
    if ((live & kFlagOf) != 0) {
        body_lines_.push_back(
            "    f_of = ((((" + lhs + " ^ " + rhs + ") & (" + lhs + " ^ " +
            result + ")) & 0x80000000u) != 0u);");
    }
    return true;
}

bool StraightLineEmitter::emit_neg(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 1) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    u8 dst_index = 0;
    if (!begin_value_dst(insn.operands[0], &dst_index, insn, error)) {
        return false;
    }
    std::string lhs;
    if (!read_value_reg(insn.operands[0], &lhs, insn, error)) {
        return false;
    }
    if (!assign_reg(dst_index, "(0u - " + lhs + ")", insn, error)) {
        return false;
    }
    const std::string result = regs_[dst_index].value();
    const FlagsMask live =
        item.live_flags_after & config_.materialized_flags;
    if ((live & kFlagCf) != 0) {
        body_lines_.push_back("    f_cf = (" + lhs + " != 0u);");
    }
    if ((live & kFlagZf) != 0) {
        body_lines_.push_back("    f_zf = (" + result + " == 0u);");
    }
    if ((live & kFlagSf) != 0) {
        body_lines_.push_back("    f_sf = ((" + result +
                              " & 0x80000000u) != 0u);");
    }
    if ((live & kFlagOf) != 0) {
        body_lines_.push_back("    f_of = (" + lhs + " == 0x80000000u);");
    }
    return true;
}

bool StraightLineEmitter::emit_lea(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 2) {
        return fail_at(error, StraightLineErrorKind::kArithmeticArity, insn);
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    u8 dst_index = 0;
    if (!begin_value_dst(dst, &dst_index, insn, error)) {
        return false;
    }
    if (src.kind != OperandKind::Mem) {
        return fail_at(error, StraightLineErrorKind::kLeaSourceUnsupported,
                       insn);
    }
    std::vector<std::string> terms;
    if (src.mem.has_base) {
        std::string base_value;
        if (!read_gpr_value(src.mem.base.index, &base_value, insn, error)) {
            return false;
        }
        terms.push_back(std::move(base_value));
    }
    if (src.mem.has_index) {
        std::string index_value;
        if (!read_gpr_value(src.mem.index.index, &index_value, insn, error)) {
            return false;
        }
        if (src.mem.scale == 1) {
            terms.push_back(std::move(index_value));
        } else {
            terms.push_back("(" + index_value + " * " +
                            std::to_string(src.mem.scale) + ")");
        }
    }
    if (src.mem.has_disp) {
        const u32 disp = static_cast<u32>(
            static_cast<std::int32_t>(src.mem.disp));
        if (disp != 0u) {
            terms.push_back(detail::format_u32_literal(disp));
        }
    }
    std::string expression;
    if (terms.empty()) {
        expression = "0u";
    } else {
        expression = terms[0];
        for (std::size_t t = 1; t < terms.size(); ++t) {
            expression += " + " + terms[t];
        }
        expression = "(" + expression + ")";
    }
    return assign_reg(dst_index, expression, insn, error);
}

bool StraightLineEmitter::emit_fld(const StraightLineInsn& item,
                                   StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    if (insn.operand_count != 1) {
        return fail_at(error, StraightLineErrorKind::kFpFldShape, insn);
    }
    const Operand& src = insn.operands[0];
    u32 disp = 0;
    if (!arg_slot_locals_ || !v2_simple_frame_arg_slot(src, &disp) ||
        src.width_bits != 32) {
        return fail_at(error, StraightLineErrorKind::kFpFldShape, insn);
    }
    std::string slot;
    if (!stack_arg_value(disp, &slot, insn, error)) {
        return false;
    }
    body_lines_.push_back(
        "    st0 = static_cast<double>(std::bit_cast<float>(" + slot + "));");
    return true;
}

bool StraightLineEmitter::emit_push_callee_saved(
    const StraightLineInsn& item, StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const u8 reg = insn.operands[0].reg.index;
    if (reg != static_cast<u8>(Gpr32::Esi) &&
        reg != static_cast<u8>(Gpr32::Edi)) {
        return fail_at(
            error, StraightLineErrorKind::kCalleeSavedSaveUnsupported, insn);
    }
    saved_slots_[reg] = true;
    body_lines_.push_back("    saved_" + std::string(reg_short_name(reg)) +
                          " = " + reg_var(reg) + ";");
    return true;
}

bool StraightLineEmitter::emit_pop_callee_saved(
    const StraightLineInsn& item, StraightLineEmitError* error) {
    const DecodedInsn& insn = item.insn;
    const u8 reg = insn.operands[0].reg.index;
    if ((reg != static_cast<u8>(Gpr32::Esi) &&
         reg != static_cast<u8>(Gpr32::Edi)) ||
        !saved_slots_[reg]) {
        return fail_at(
            error, StraightLineErrorKind::kCalleeSavedRestoreUnsupported,
            insn);
    }
    body_lines_.push_back("    " + reg_var(reg) + " = saved_" +
                          std::string(reg_short_name(reg)) + ";");
    defined_[reg] = true;
    frozen_[reg] = true;
    regs_[reg] = reg_var(reg);
    return true;
}

std::string StraightLineEmitter::emit_value(std::string expression) {
    std::string name = "v" + std::to_string(next_value_++);
    body_lines_.push_back("    const u32 " + name + " = " + expression + ";");
    return name;
}

std::string StraightLineEmitter::materialize_value(std::string expression) {
    if (named_registers()) {
        return expression;
    }
    return emit_value(std::move(expression));
}

bool StraightLineEmitter::assign_reg(u8 index, const std::string& expression,
                                     const DecodedInsn& insn,
                                     StraightLineEmitError* error) {
    if (named_registers()) {
        if (!check_write_allowed(index, insn, error)) {
            return false;
        }
        body_lines_.push_back("    " + reg_var(index) + " = " + expression +
                              ";");
        regs_[index] = reg_var(index);
        defined_[index] = true;
        return true;
    }
    regs_[index] = emit_value(expression);
    defined_[index] = true;
    return true;
}

bool StraightLineEmitter::mark_reg_written(u8 index, const DecodedInsn& insn,
                                           StraightLineEmitError* error) {
    if (named_registers()) {
        if (!check_write_allowed(index, insn, error)) {
            return false;
        }
        regs_[index] = reg_var(index);
    }
    defined_[index] = true;
    return true;
}

bool StraightLineEmitter::check_write_allowed(
    u8 index, const DecodedInsn& insn,
    StraightLineEmitError* error) const {
    if (index >= detail::kGprCount || detail::is_frame_gpr(index) ||
        frozen_[index]) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kWriteRegisterUnavailable, insn);
        value.gpr = index;
        return set_error(error, std::move(value));
    }
    return true;
}

bool StraightLineEmitter::begin_value_dst(const Operand& operand,
                                          u8* index_out,
                                          const DecodedInsn& insn,
                                          StraightLineEmitError* error) const {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 ||
        operand.reg.index >= detail::kGprCount) {
        return fail_at(error, StraightLineErrorKind::kWriteDestinationNotGpr,
                       insn);
    }
    if (named_registers()) {
        if (detail::is_frame_gpr(operand.reg.index)) {
            return fail_at(error,
                           StraightLineErrorKind::kWriteDestinationNotGpr,
                           insn);
        }
    } else if (!detail::is_leaf_writable_gpr(operand.reg.index)) {
        StraightLineEmitError value = make_error(
            StraightLineErrorKind::kWriteRegisterRestriction, insn);
        value.gpr = operand.reg.index;
        return set_error(error, std::move(value));
    }
    *index_out = operand.reg.index;
    return true;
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
    if (frozen_[index]) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kReadFrozenGpr, insn);
        value.gpr = index;
        return set_error(error, std::move(value));
    }
    if (!defined_[index]) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kReadUndefinedGpr, insn);
        value.gpr = index;
        return set_error(error, std::move(value));
    }
    *value_out = regs_[index].value();
    return true;
}

bool StraightLineEmitter::read_value_reg(const Operand& operand,
                                         std::string* value_out,
                                         const DecodedInsn& insn,
                                         StraightLineEmitError* error) const {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32) {
        return fail_at(error, StraightLineErrorKind::kReadSourceNotGpr, insn);
    }
    return read_gpr_value(operand.reg.index, value_out, insn, error);
}

bool StraightLineEmitter::read_operand_expr(const Operand& operand,
                                            std::string* value_out,
                                            const DecodedInsn& insn,
                                            StraightLineEmitError* error) {
    if (operand.kind == OperandKind::Reg) {
        return read_value_reg(operand, value_out, insn, error);
    }
    if (operand.kind == OperandKind::Imm) {
        *value_out = detail::format_u32_literal(static_cast<u32>(operand.imm));
        return true;
    }
    if (operand.kind == OperandKind::Mem) {
        u32 disp = 0;
        if (v2_simple_frame_arg_slot(operand, &disp)) {
            return stack_arg_value(disp, value_out, insn, error);
        }
        std::string expression;
        if (!read_memory_expr(operand, false, &expression, insn, error)) {
            return false;
        }
        *value_out = materialize_value(std::move(expression));
        return true;
    }
    return fail_at(error, StraightLineErrorKind::kOperandNotValueSource,
                   insn);
}

bool StraightLineEmitter::read_memory_expr(const Operand& operand, bool byte,
                                           std::string* value_out,
                                           const DecodedInsn& insn,
                                           StraightLineEmitError* error) {
    u32 disp = 0;
    if (byte) {
        if (!v2_memory_read8_operand(operand, &disp)) {
            return fail_at(
                error, StraightLineErrorKind::kMemoryReadUnsupported8, insn);
        }
    } else if (!v2_memory_read_operand(operand, &disp)) {
        return fail_at(
            error, StraightLineErrorKind::kMemoryReadUnsupported32, insn);
    }
    std::string base_value;
    if (!read_gpr_value(operand.mem.base.index, &base_value, insn, error)) {
        return false;
    }
    std::string ea_value = base_value;
    if (disp != 0u) {
        if (named_registers()) {
            ea_value = "(" + base_value + " + " +
                       detail::format_u32_literal(disp) + ")";
        } else {
            ea_value = emit_value("(" + base_value + " + " +
                                  detail::format_u32_literal(disp) + ")");
        }
    }
    if (byte) {
        *value_out = "static_cast<u32>(age::engine::mem::rd8(base, " +
                     ea_value + "))";
        used_rd8_ = true;
    } else {
        *value_out = "age::engine::mem::rd32(base, " + ea_value + ")";
        used_rd32_ = true;
    }
    return true;
}

bool StraightLineEmitter::stack_arg_value(u32 disp, std::string* value_out,
                                          const DecodedInsn& insn,
                                          StraightLineEmitError* error) const {
    const std::optional<std::size_t> index = param_for_disp(disp);
    if (!index.has_value()) {
        StraightLineEmitError value =
            make_error(StraightLineErrorKind::kStackArgUnmapped, insn);
        value.stack_disp = disp;
        return set_error(error, std::move(value));
    }
    if (arg_slot_locals_) {
        *value_out = "arg_slot_" + std::to_string(*index);
    } else {
        *value_out = param_expr(*index);
    }
    return true;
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
