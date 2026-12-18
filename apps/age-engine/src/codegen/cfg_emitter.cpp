// P4c: shared CFG function emitter. See cfg_emitter.h for the input contract
// and for what stays in the legacy generate_* wrappers.
#include "codegen/cfg_emitter.h"

#include <cstddef>
#include <cstdint>
#include <utility>

#include "codegen/emit_util.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::GuestParam;
using age::engine::abi::HostParam;
using age::engine::abi::Location;

constexpr FlagsMask kMaterializableFlags = kCfgMaterializableFlags;

const char* reg_short_name(u8 index) {
    static constexpr const char* kNames[detail::kGprCount] = {
        "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    };
    return index < detail::kGprCount ? kNames[index] : "unknown";
}

std::optional<u8> gpr_index_for_reg(abi::Reg reg) {
    switch (reg) {
        case abi::Reg::EAX: return static_cast<u8>(Gpr32::Eax);
        case abi::Reg::ECX: return static_cast<u8>(Gpr32::Ecx);
        case abi::Reg::EDX: return static_cast<u8>(Gpr32::Edx);
        case abi::Reg::EBX: return static_cast<u8>(Gpr32::Ebx);
        case abi::Reg::ESI: return static_cast<u8>(Gpr32::Esi);
        case abi::Reg::EDI: return static_cast<u8>(Gpr32::Edi);
        default: return std::nullopt;
    }
}

CfgEmitError make_error(CfgEmitErrorKind kind, const DecodedInsn& insn) {
    CfgEmitError error;
    error.kind = kind;
    error.insn_ea = insn.ea;
    if (!insn.mnemonic.empty()) {
        error.mnemonic = insn.mnemonic;
    }
    return error;
}

bool set_error(CfgEmitError* out, CfgEmitError error) {
    if (out != nullptr) {
        *out = std::move(error);
    }
    return false;
}

bool fail_at(CfgEmitError* out, CfgEmitErrorKind kind,
             const DecodedInsn& insn) {
    return set_error(out, make_error(kind, insn));
}

}  // namespace

CfgFlagsPlan analyze_cfg_flags(const Cfg& cfg) {
    CfgFlagsPlan plan;
    plan.live_after.assign(cfg.insns.size(), 0);
    std::vector<FlagsMask> block_live_in(cfg.blocks.size(), 0);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t bi = 0; bi < cfg.blocks.size(); ++bi) {
            FlagsMask live_out = 0;
            for (std::size_t successor : cfg.blocks[bi].successors) {
                live_out |= block_live_in[successor];
            }
            FlagsMask live = live_out & kMaterializableFlags;
            for (auto it = cfg.blocks[bi].insn_indices.rbegin();
                 it != cfg.blocks[bi].insn_indices.rend(); ++it) {
                const std::size_t index = *it;
                plan.live_after[index] = live;
                const FlagsFacts& flags = cfg.insns[index].facts.flags;
                const FlagsMask written = flags.written & kMaterializableFlags;
                const FlagsMask read = flags.read & kMaterializableFlags;
                live = (read | (live & ~written)) & kMaterializableFlags;
            }
            if (live != block_live_in[bi]) {
                block_live_in[bi] = live;
                changed = true;
            }
        }
    }
    if (cfg.entry_block < block_live_in.size()) {
        plan.entry_live = block_live_in[cfg.entry_block] & kMaterializableFlags;
    }
    for (FlagsMask live : plan.live_after) {
        plan.materialized |= live;
    }
    plan.materialized |= plan.entry_live;
    plan.materialized &= kMaterializableFlags;
    return plan;
}

CfgEmitter::CfgEmitter(const abi::GuestAbi& abi,
                       const abi::HostSignature& signature, const Cfg& cfg,
                       const CfgFlagsPlan& flags, CfgEmitterConfig config)
    : abi_(&abi),
      signature_(signature),
      cfg_(&cfg),
      live_after_(flags.live_after),
      materialized_flags_(flags.materialized),
      config_(std::move(config)) {}

std::string CfgEmitter::reg_var(u8 index) const {
    return std::string("r_") + reg_short_name(index);
}

std::string CfgEmitter::reg_param_arg(u8 index) const {
    for (std::size_t i = 0; i < abi_->params.size(); ++i) {
        const GuestParam& param = abi_->params[i];
        if (param.loc.kind != Location::Kind::Reg) {
            continue;
        }
        const std::optional<u8> reg = gpr_index_for_reg(param.loc.reg);
        if (!reg.has_value() || *reg != index) {
            continue;
        }
        for (const HostParam& host_param : signature_.params) {
            if (host_param.origin == HostParam::Origin::Base) {
                continue;
            }
            if (static_cast<std::size_t>(host_param.guest_param_index) == i) {
                return host_param.name;
            }
        }
    }
    return {};
}

bool CfgEmitter::saved_slot_available(u8 index) const {
    for (u8 saved : config_.saved_slot_registers) {
        if (saved == index) {
            return true;
        }
    }
    return false;
}

std::optional<std::size_t> CfgEmitter::param_for_disp(u32 disp) const {
    if (disp < 8 || ((disp - 8) % 4) != 0) {
        return std::nullopt;
    }
    const u32 off = disp - 8;
    for (std::size_t i = 0; i < abi_->params.size(); ++i) {
        const GuestParam& p = abi_->params[i];
        if (p.loc.kind == Location::Kind::Stack && p.loc.stack_off == off) {
            return i;
        }
    }
    return std::nullopt;
}

std::string CfgEmitter::param_expr(std::size_t index) const {
    for (const HostParam& p : signature_.params) {
        if (p.origin != HostParam::Origin::Base &&
            static_cast<std::size_t>(p.guest_param_index) == index) {
            return p.name;
        }
    }
    if (1 + index < signature_.params.size()) {
        return signature_.params[1 + index].name;
    }
    return "a" + std::to_string(index);
}

std::string CfgEmitter::ea_expression(const Operand& mem) const {
    u32 disp = 0;
    if (mem.mem.has_disp) {
        disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
    }
    const std::string base_reg = reg_var(mem.mem.base.index);
    if (disp == 0u) {
        return base_reg;
    }
    return "(" + base_reg + " + " + detail::format_u32_literal(disp) + ")";
}

std::string CfgEmitter::new_temp(std::string expression) {
    const std::string name = "t" + std::to_string(next_temp_++);
    append_line("const u32 " + name + " = " + expression + ";");
    return name;
}

void CfgEmitter::append_line(std::string line) {
    body_ += "        ";
    body_ += line;
    body_ += "\n";
}

std::string CfgEmitter::return_expression(CfgEmitErrorKind* failure) const {
    if (failure != nullptr) {
        *failure = CfgEmitErrorKind::kNone;
    }
    switch (abi_->ret.kind) {
        case abi::RetKind::I32:
            return reg_var(static_cast<u8>(Gpr32::Eax));
        case abi::RetKind::I64:
            return "(static_cast<u64>(" +
                   reg_var(static_cast<u8>(Gpr32::Edx)) +
                   ") << 32) | static_cast<u64>(" +
                   reg_var(static_cast<u8>(Gpr32::Eax)) + ")";
        default:
            if (failure != nullptr) {
                *failure = CfgEmitErrorKind::kReturnKindUnsupported;
            }
            return {};
    }
}

bool CfgEmitter::emit(LeafCodegenResult* out, CfgEmitError* error) {
    body_.clear();
    next_temp_ = 0;
    for (const CfgBlock& block : cfg_->blocks) {
        body_ += "L_" + detail::format_ea(block.begin).substr(2) + ":\n{\n";
        for (std::size_t index : block.insn_indices) {
            const FlagsMask live =
                index < live_after_.size() ? live_after_[index] : 0;
            if (!emit_insn(cfg_->insns[index],
                           live & kMaterializableFlags, error)) {
                return false;
            }
        }
        body_ += "}\n";
    }

    std::string definition;
    for (const std::string& line : config_.header_lines) {
        definition += line;
        definition += "\n";
    }
    definition += config_.signature_text;
    definition += " {\n";
    for (u8 index : config_.local_registers) {
        std::string init = "0u";
        const std::string arg = reg_param_arg(index);
        if (!arg.empty()) {
            init = arg;
        }
        definition += "    u32 " + reg_var(index) + " = " + init + ";\n";
    }
    for (u8 index : config_.saved_slot_registers) {
        definition += "    u32 saved_";
        definition += reg_short_name(index);
        definition += " = 0u;\n";
    }
    if ((materialized_flags_ & kFlagCf) != 0) {
        definition += "    bool f_cf = false;\n";
    }
    if ((materialized_flags_ & kFlagZf) != 0) {
        definition += "    bool f_zf = false;\n";
    }
    definition += body_;
    definition += "}";

    LeafCodegenResult result;
    result.symbol = config_.symbol;
    result.declaration = config_.declaration;
    result.definition = std::move(definition);
    if (out != nullptr) {
        *out = std::move(result);
    }
    return true;
}

bool CfgEmitter::emit_insn(const CfgInsn& entry, FlagsMask needed,
                           CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const InsnFacts& facts = entry.facts;

    if (facts.role == InsnRole::Structural) {
        switch (facts.structure) {
            case StructuralKind::PushEbp:
            case StructuralKind::SetFrameBase:
            case StructuralKind::PopEbp:
                return true;
            case StructuralKind::PushCalleeSaved:
                return emit_push_callee_saved(entry, error);
            case StructuralKind::PopCalleeSaved:
                return emit_pop_callee_saved(entry, error);
            case StructuralKind::Ret:
            case StructuralKind::RetImm:
                return emit_return(entry, error);
            default:
                return fail_at(error, CfgEmitErrorKind::kStructuralUnsupported,
                               insn);
        }
    }
    if (facts.role != InsnRole::Direct) {
        return fail_at(error, CfgEmitErrorKind::kRoleUnsupported, insn);
    }
    if (insn.op == Op::Nop) {
        return true;
    }

    switch (insn.op) {
        case Op::Mov:
            return emit_mov(entry, error);
        case Op::Movzx:
            return emit_movzx(entry, error);
        case Op::Add:
        case Op::Sub:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test:
            return emit_binary(entry, needed, error);
        case Op::Sar:
        case Op::Shr:
            return emit_shift(entry, needed, error);
        case Op::Inc:
            return emit_inc(entry, needed, error);
        case Op::Jmp:
            append_line("goto L_" +
                        detail::format_ea(insn.branch_target.value_or(0))
                            .substr(2) +
                        ";");
            return true;
        case Op::Jcc: {
            std::string condition;
            switch (insn.cond) {
                case Cond::B: condition = "f_cf"; break;
                case Cond::Ae: condition = "!f_cf"; break;
                case Cond::E: condition = "f_zf"; break;
                case Cond::Ne: condition = "!f_zf"; break;
                case Cond::Be: condition = "(f_cf || f_zf)"; break;
                case Cond::A: condition = "(!f_cf && !f_zf)"; break;
                default:
                    return fail_at(
                        error, CfgEmitErrorKind::kJccConditionUnsupported,
                        insn);
            }
            append_line("if (" + condition + ") goto L_" +
                        detail::format_ea(insn.branch_target.value_or(0))
                            .substr(2) +
                        ";");
            return true;
        }
        default:
            return fail_at(error, CfgEmitErrorKind::kUnknownOp, insn);
    }
}

bool CfgEmitter::emit_return(const CfgInsn& entry, CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const u32 ret_imm =
        entry.facts.structure == StructuralKind::RetImm
            ? static_cast<u32>(insn.operands[0].imm & 0xFFFFu)
            : 0u;
    if (ret_imm != abi_->cleanup.ret_imm_bytes) {
        CfgEmitError value =
            make_error(CfgEmitErrorKind::kRetImmMismatch, insn);
        value.ret_imm = ret_imm;
        value.abi_ret_imm = abi_->cleanup.ret_imm_bytes;
        return set_error(error, std::move(value));
    }
    CfgEmitErrorKind failure = CfgEmitErrorKind::kNone;
    const std::string expression = return_expression(&failure);
    if (failure != CfgEmitErrorKind::kNone) {
        return fail_at(error, failure, insn);
    }
    append_line("return " + expression + ";");
    return true;
}

bool CfgEmitter::emit_push_callee_saved(const CfgInsn& entry,
                                         CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const u8 reg = insn.operands[0].reg.index;
    if (!saved_slot_available(reg)) {
        return fail_at(
            error, CfgEmitErrorKind::kCalleeSavedSaveUnsupported, insn);
    }
    append_line("saved_" + std::string(reg_short_name(reg)) + " = " +
                reg_var(reg) + ";");
    return true;
}

bool CfgEmitter::emit_pop_callee_saved(const CfgInsn& entry,
                                        CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const u8 reg = insn.operands[0].reg.index;
    if (!saved_slot_available(reg)) {
        return fail_at(
            error, CfgEmitErrorKind::kCalleeSavedRestoreUnsupported, insn);
    }
    append_line(reg_var(reg) + " = saved_" +
                std::string(reg_short_name(reg)) + ";");
    return true;
}

bool CfgEmitter::emit_mov(const CfgInsn& entry, CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 2 || insn.operands[0].kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    const std::string dst_name = reg_var(dst.reg.index);
    if (src.kind == OperandKind::Mem &&
        v2_simple_frame_arg_slot(src, nullptr)) {
        u32 disp = 0;
        v2_simple_frame_arg_slot(src, &disp);
        const std::optional<std::size_t> param = param_for_disp(disp);
        if (!param.has_value()) {
            CfgEmitError value =
                make_error(CfgEmitErrorKind::kStackArgUnmapped, insn);
            value.stack_disp = disp;
            return set_error(error, std::move(value));
        }
        append_line(dst_name + " = " + param_expr(*param) + ";");
        return true;
    }
    if (src.kind == OperandKind::Mem &&
        v2_memory_read_operand(src, nullptr)) {
        append_line(dst_name + " = age::engine::mem::rd32(base, " +
                    ea_expression(src) + ");");
        return true;
    }
    if (src.kind == OperandKind::Reg) {
        append_line(dst_name + " = " + reg_var(src.reg.index) + ";");
        return true;
    }
    if (src.kind == OperandKind::Imm) {
        append_line(dst_name + " = " +
                    detail::format_u32_literal(static_cast<u32>(src.imm)) +
                    ";");
        return true;
    }
    return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
}

bool CfgEmitter::emit_movzx(const CfgInsn& entry, CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 2 ||
        insn.operands[0].kind != OperandKind::Reg ||
        insn.operands[1].kind != OperandKind::Mem ||
        !v2_memory_read8_operand(insn.operands[1], nullptr)) {
        return fail_at(error, CfgEmitErrorKind::kMovzxShape, insn);
    }
    append_line(reg_var(insn.operands[0].reg.index) +
                " = static_cast<u32>(age::engine::mem::rd8(base, " +
                ea_expression(insn.operands[1]) + "));");
    return true;
}

bool CfgEmitter::emit_source_expression(const CfgInsn& entry,
                                         const Operand& src,
                                         std::string* value_out,
                                         CfgEmitError* error) {
    if (src.kind == OperandKind::Reg) {
        *value_out = reg_var(src.reg.index);
        return true;
    }
    if (src.kind == OperandKind::Imm) {
        *value_out =
            detail::format_u32_literal(static_cast<u32>(src.imm));
        return true;
    }
    if (src.kind == OperandKind::Mem &&
        v2_memory_read_operand(src, nullptr)) {
        *value_out = new_temp(
            "age::engine::mem::rd32(base, " + ea_expression(src) + ")");
        return true;
    }
    return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource,
                   entry.insn);
}

bool CfgEmitter::emit_binary(const CfgInsn& entry, FlagsMask needed,
                             CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 2 ||
        insn.operands[0].kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource, insn);
    }
    const Operand& dst_op = insn.operands[0];
    const Operand& src_op = insn.operands[1];
    const bool compare_only = insn.op == Op::Cmp || insn.op == Op::Test;
    const bool zeroing =
        !compare_only && detail::is_zeroing_idiom(insn, dst_op, src_op);
    const std::string dst = reg_var(dst_op.reg.index);

    if (compare_only) {
        std::string rhs;
        if (!emit_source_expression(entry, src_op, &rhs, error)) {
            return false;
        }
        if (insn.op == Op::Cmp) {
            if ((needed & kFlagCf) != 0) {
                append_line("f_cf = (" + dst + " < " + rhs + ");");
            }
            if ((needed & kFlagZf) != 0) {
                append_line("f_zf = (" + dst + " == " + rhs + ");");
            }
        } else {
            if ((needed & kFlagCf) != 0) {
                append_line("f_cf = false;");
            }
            if ((needed & kFlagZf) != 0) {
                append_line("f_zf = ((" + dst + " & " + rhs + ") == 0u);");
            }
        }
        return true;
    }

    if (zeroing) {
        append_line(dst + " = 0u;");
        if ((needed & kFlagCf) != 0) {
            append_line("f_cf = false;");
        }
        if ((needed & kFlagZf) != 0) {
            append_line("f_zf = true;");
        }
        return true;
    }

    std::string rhs;
    if (!emit_source_expression(entry, src_op, &rhs, error)) {
        return false;
    }
    const char* op_text = "+";
    switch (insn.op) {
        case Op::Add: op_text = "+"; break;
        case Op::Sub: op_text = "-"; break;
        case Op::And: op_text = "&"; break;
        case Op::Or: op_text = "|"; break;
        case Op::Xor: op_text = "^"; break;
        default: break;
    }
    if (needed == 0u) {
        append_line(dst + " = (" + dst + " " + op_text + " " + rhs + ");");
        return true;
    }
    const std::string result =
        new_temp("(" + dst + " " + op_text + " " + rhs + ")");
    if ((needed & kFlagCf) != 0) {
        if (insn.op == Op::Add) {
            append_line("f_cf = (" + result + " < " + dst + ");");
        } else if (insn.op == Op::Sub) {
            append_line("f_cf = (" + dst + " < " + rhs + ");");
        } else {
            append_line("f_cf = false;");
        }
    }
    if ((needed & kFlagZf) != 0) {
        append_line("f_zf = (" + result + " == 0u);");
    }
    append_line(dst + " = " + result + ";");
    return true;
}

bool CfgEmitter::emit_shift(const CfgInsn& entry, FlagsMask needed,
                            CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 2 ||
        insn.operands[0].kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource, insn);
    }
    const u8 dst_index = insn.operands[0].reg.index;
    const std::string dst = reg_var(dst_index);
    const u32 count = static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
    if (count == 0u) {
        return true;
    }
    const std::string count_text = std::to_string(count);
    std::string expression;
    if (insn.op == Op::Sar) {
        const std::string shift_text = std::to_string(32u - count);
        expression = "((" + dst + " >> 31) != 0u ? ((" + dst + " >> " +
                     count_text + ") | (0xffffffffu << " + shift_text +
                     ")) : (" + dst + " >> " + count_text + "))";
    } else {
        expression = "(" + dst + " >> " + count_text + ")";
    }
    if (needed == 0u) {
        append_line(dst + " = " + expression + ";");
        return true;
    }
    const std::string result = new_temp(expression);
    if ((needed & kFlagCf) != 0) {
        append_line("f_cf = (((" + dst + " >> " +
                    std::to_string(count - 1) + ") & 1u) != 0u);");
    }
    if ((needed & kFlagZf) != 0) {
        append_line("f_zf = (" + result + " == 0u);");
    }
    append_line(dst + " = " + result + ";");
    return true;
}

bool CfgEmitter::emit_inc(const CfgInsn& entry, FlagsMask needed,
                          CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource, insn);
    }
    const std::string dst = reg_var(insn.operands[0].reg.index);
    if ((needed & kFlagZf) != 0) {
        const std::string result = new_temp("(" + dst + " + 1u)");
        append_line("f_zf = (" + result + " == 0u);");
        append_line(dst + " = " + result + ";");
    } else {
        append_line(dst + " = (" + dst + " + 1u);");
    }
    return true;
}

}  // namespace age::engine::codegen
