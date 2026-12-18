// P4c: shared CFG function emitter. See cfg_emitter.h for the input contract
// and for what stays in the legacy generate_* wrappers.
#include "codegen/cfg_emitter.h"

#include <cstddef>
#include <cstdint>
#include <limits>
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

// A CfgCallEmit symbol must be the fully qualified leaf_codegen convention:
// "age::engine::generated::lift_fn_<decimal module>_<8 lowercase hex EA>".
// Symbols are identity/diagnostic data, never a behaviour selector.
bool is_fully_qualified_call_symbol(const std::string& symbol) {
    const std::string prefix = "age::engine::generated::lift_fn_";
    if (symbol.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string rest = symbol.substr(prefix.size());
    const std::size_t separator = rest.find('_');
    if (separator == std::string::npos || separator == 0) {
        return false;
    }
    for (std::size_t i = 0; i < separator; ++i) {
        const char c = rest[i];
        if (c < '0' || c > '9') {
            return false;
        }
    }
    const std::string ea = rest.substr(separator + 1);
    if (ea.size() != 8) {
        return false;
    }
    for (char c : ea) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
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
                const FlagsMask undefined = flags.undefined & kMaterializableFlags;
                const FlagsMask read = flags.read & kMaterializableFlags;
                live = (read | (live & ~(written | undefined))) &
                       kMaterializableFlags;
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
    if (!mem.mem.has_index) {
        if (disp == 0u) {
            return base_reg;
        }
        return "(" + base_reg + " + " + detail::format_u32_literal(disp) + ")";
    }
    const std::string index_reg = reg_var(mem.mem.index.index);
    const std::string scale =
        std::to_string(static_cast<unsigned>(mem.mem.scale));
    std::string expression =
        "(" + base_reg + " + (" + index_reg + " * " + scale + "u)";
    if (disp != 0u) {
        expression += " + " + detail::format_u32_literal(disp);
    }
    expression += ")";
    return expression;
}

bool CfgEmitter::reg8_parts(const Reg& reg, u8* parent,
                            u8* byte_offset) const {
    if (reg.cls != RegClass::Gpr8 || reg.index >= 8) {
        return false;
    }
    if (reg.index < 4) {
        if (parent != nullptr) {
            *parent = reg.index;
        }
        if (byte_offset != nullptr) {
            *byte_offset = 0;
        }
    } else {
        if (parent != nullptr) {
            *parent = static_cast<u8>(reg.index - 4);
        }
        if (byte_offset != nullptr) {
            *byte_offset = 1;
        }
    }
    return true;
}

std::string CfgEmitter::reg8_read_expr(const Reg& reg) const {
    u8 parent = 0;
    u8 byte_offset = 0;
    if (!reg8_parts(reg, &parent, &byte_offset)) {
        return "0u";
    }
    const std::string base = reg_var(parent);
    if (byte_offset == 0) {
        return "(" + base + " & 0xffu)";
    }
    return "((" + base + " >> 8) & 0xffu)";
}

void CfgEmitter::append_reg8_write(const Reg& reg, const std::string& value) {
    u8 parent = 0;
    u8 byte_offset = 0;
    if (!reg8_parts(reg, &parent, &byte_offset)) {
        return;
    }
    const std::string base = reg_var(parent);
    if (byte_offset == 0) {
        append_line(base + " = (" + base +
                    " & 0xffffff00u) | (static_cast<u32>(" + value +
                    ") & 0xffu);");
    } else {
        append_line(base + " = (" + base +
                    " & 0xffff00ffu) | ((static_cast<u32>(" + value +
                    ") & 0xffu) << 8);");
    }
}

std::optional<std::size_t> CfgEmitter::local_for_disp(
    std::int32_t disp) const {
    for (std::size_t i = 0; i < config_.local_slots.size(); ++i) {
        if (config_.local_slots[i].ebp_disp == disp) {
            return i;
        }
    }
    return std::nullopt;
}

std::string CfgEmitter::local_var(std::int32_t disp) const {
    const std::int64_t value = disp;
    const std::int64_t magnitude = value < 0 ? -value : value;
    return std::string("local_") + (value < 0 ? "m" : "p") +
           std::to_string(magnitude);
}

std::string CfgEmitter::local_read_expr(std::int32_t disp,
                                        u8 width_bits) const {
    const std::string var = local_var(disp);
    if (width_bits == 8) {
        return "(" + var + " & 0xffu)";
    }
    return var;
}

void CfgEmitter::append_local_write(std::int32_t disp, u8 width_bits,
                                    const std::string& value) {
    const std::string var = local_var(disp);
    if (width_bits == 8) {
        append_line(var + " = (" + var +
                    " & 0xffffff00u) | (static_cast<u32>(" + value +
                    ") & 0xffu);");
        return;
    }
    append_line(var + " = " + value + ";");
}

bool CfgEmitter::is_local_mem(const Operand& operand,
                              std::int32_t* disp) const {
    if (operand.kind != OperandKind::Mem || !operand.mem.has_base ||
        operand.mem.has_index || operand.mem.base.cls != RegClass::Gpr32 ||
        operand.mem.base.index != static_cast<u8>(Gpr32::Ebp) ||
        !operand.mem.has_disp) {
        return false;
    }
    const std::int64_t raw = operand.mem.disp;
    if (raw < static_cast<std::int64_t>(
                      std::numeric_limits<std::int32_t>::min()) ||
        raw > static_cast<std::int64_t>(
                      std::numeric_limits<std::int32_t>::max())) {
        return false;
    }
    const std::int32_t value = static_cast<std::int32_t>(raw);
    if (value >= 0) {
        return false;
    }
    if (disp != nullptr) {
        *disp = value;
    }
    return true;
}

bool CfgEmitter::is_general_mem_read(const Operand& operand) const {
    if (operand.kind != OperandKind::Mem || !operand.mem.has_base ||
        operand.mem.address_width_bits != 32) {
        return false;
    }
    if (operand.mem.base.cls != RegClass::Gpr32 ||
        operand.mem.base.index >= 8) {
        return false;
    }
    if (operand.mem.base.index == static_cast<u8>(Gpr32::Esp) ||
        operand.mem.base.index == static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    if (operand.width_bits != 8 && operand.width_bits != 32) {
        return false;
    }
    if (operand.mem.has_index) {
        if (operand.mem.index.cls != RegClass::Gpr32 ||
            operand.mem.index.index >= 8 ||
            operand.mem.index.index == static_cast<u8>(Gpr32::Esp) ||
            operand.mem.index.index == static_cast<u8>(Gpr32::Ebp)) {
            return false;
        }
        if (operand.mem.scale != 1 && operand.mem.scale != 2 &&
            operand.mem.scale != 4 && operand.mem.scale != 8) {
            return false;
        }
    }
    return true;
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

bool CfgEmitter::local_register_available(u8 index) const {
    for (u8 reg : config_.local_registers) {
        if (reg == index) {
            return true;
        }
    }
    return false;
}

bool CfgEmitter::emit_call(const CfgInsn& entry, CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const CfgCallEmit* plan = nullptr;
    for (const CfgCallEmit& candidate : config_.calls) {
        if (candidate.call_ea == insn.ea) {
            plan = &candidate;
            break;
        }
    }
    if (plan == nullptr || !is_fully_qualified_call_symbol(plan->symbol)) {
        return fail_at(error, CfgEmitErrorKind::kCallPlanMissing, insn);
    }
    if (!local_register_available(static_cast<u8>(Gpr32::Eax))) {
        return fail_at(error, CfgEmitErrorKind::kCallReturnRegisterMissing,
                       insn);
    }
    std::string args_text;
    for (const CallArgSource& arg : plan->args) {
        std::string text;
        if (arg.kind == CallArgSource::Kind::Gpr) {
            const u8 index = static_cast<u8>(arg.gpr);
            if (index >= detail::kGprCount ||
                !local_register_available(index)) {
                return fail_at(error, CfgEmitErrorKind::kCallArgUnsupported,
                               insn);
            }
            text = reg_var(index);
        } else {
            text = detail::format_u32_literal(arg.imm);
        }
        if (!args_text.empty()) {
            args_text += ", ";
        }
        args_text += text;
    }
    std::string base_name = "base";
    for (const HostParam& param : signature_.params) {
        if (param.origin == HostParam::Origin::Base) {
            base_name = param.name;
            break;
        }
    }
    std::string call_text = plan->symbol + "(" + base_name;
    if (!args_text.empty()) {
        call_text += ", " + args_text;
    }
    call_text += ");";
    append_line(reg_var(static_cast<u8>(Gpr32::Eax)) + " = " + call_text);
    return true;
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
    for (const CfgLocalSlot& local : config_.local_slots) {
        definition += "    u32 " + local_var(local.ebp_disp) + " = 0u;\n";
    }
    if ((materialized_flags_ & kFlagCf) != 0) {
        definition += "    bool f_cf = false;\n";
    }
    if ((materialized_flags_ & kFlagZf) != 0) {
        definition += "    bool f_zf = false;\n";
    }
    if ((materialized_flags_ & kFlagSf) != 0) {
        definition += "    bool f_sf = false;\n";
    }
    if ((materialized_flags_ & kFlagOf) != 0) {
        definition += "    bool f_of = false;\n";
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
            case StructuralKind::RestoreStack:
            case StructuralKind::SubEspImm:
            case StructuralKind::PopEbp:
                return true;
            case StructuralKind::PushCalleeSaved:
                return emit_push_callee_saved(entry, error);
            case StructuralKind::PopCalleeSaved:
                return emit_pop_callee_saved(entry, error);
            case StructuralKind::Ret:
            case StructuralKind::RetImm:
                return emit_return(entry, error);
            // 03-S2a call cluster: guest argument pushes and the immediate
            // `add esp` cleanup are ABI metadata; the host has no guest stack.
            case StructuralKind::PushCallArg:
            case StructuralKind::AddEspImm:
                return true;
            case StructuralKind::CallDirect:
                return emit_call(entry, error);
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
        case Op::Sbb:
            return emit_sbb(entry, needed, error);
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
                case Cond::S: condition = "f_sf"; break;
                case Cond::Ns: condition = "!f_sf"; break;
                case Cond::O: condition = "f_of"; break;
                case Cond::No: condition = "!f_of"; break;
                case Cond::L: condition = "(f_sf != f_of)"; break;
                case Cond::Ge: condition = "(f_sf == f_of)"; break;
                case Cond::Le: condition = "(f_zf || (f_sf != f_of))"; break;
                case Cond::G: condition = "(!f_zf && (f_sf == f_of))"; break;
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
    if (insn.operand_count != 2) {
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
    }
    const Operand& dst = insn.operands[0];
    const Operand& src = insn.operands[1];
    if (dst.kind == OperandKind::Mem) {
        std::int32_t disp = 0;
        if (!is_local_mem(dst, &disp) ||
            !local_for_disp(disp).has_value() ||
            (dst.width_bits != 32 && dst.width_bits != 8)) {
            return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported,
                           insn);
        }
        std::string rhs;
        if (!emit_source_expression(entry, src, &rhs, error)) {
            return false;
        }
        append_local_write(disp, dst.width_bits, rhs);
        return true;
    }
    if (dst.kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
    }
    if (dst.reg.cls == RegClass::Gpr8 && dst.width_bits == 8) {
        std::string rhs;
        if (!emit_source_expression(entry, src, &rhs, error)) {
            return false;
        }
        append_reg8_write(dst.reg, rhs);
        return true;
    }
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
    if (src.kind == OperandKind::Mem) {
        std::int32_t disp = 0;
        if (is_local_mem(src, &disp) && local_for_disp(disp).has_value()) {
            append_line(dst_name + " = " +
                        local_read_expr(disp, src.width_bits) + ";");
            return true;
        }
        if (is_general_mem_read(src) && src.width_bits == 32) {
            append_line(dst_name + " = age::engine::mem::rd32(base, " +
                        ea_expression(src) + ");");
            return true;
        }
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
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
        if (src.reg.cls == RegClass::Gpr8 && src.width_bits == 8) {
            *value_out = reg8_read_expr(src.reg);
            return true;
        }
        *value_out = reg_var(src.reg.index);
        return true;
    }
    if (src.kind == OperandKind::Imm) {
        if (src.width_bits == 8) {
            *value_out = detail::format_u32_literal(
                static_cast<u32>(src.imm) & 0xffu);
            return true;
        }
        *value_out =
            detail::format_u32_literal(static_cast<u32>(src.imm));
        return true;
    }
    if (src.kind == OperandKind::Mem &&
        v2_simple_frame_arg_slot(src, nullptr)) {
        u32 disp = 0;
        v2_simple_frame_arg_slot(src, &disp);
        const std::optional<std::size_t> param = param_for_disp(disp);
        if (!param.has_value()) {
            CfgEmitError value =
                make_error(CfgEmitErrorKind::kStackArgUnmapped, entry.insn);
            value.stack_disp = disp;
            return set_error(error, std::move(value));
        }
        *value_out = param_expr(*param);
        return true;
    }
    if (src.kind == OperandKind::Mem) {
        std::int32_t disp = 0;
        if (is_local_mem(src, &disp) && local_for_disp(disp).has_value()) {
            *value_out = local_read_expr(disp, src.width_bits);
            return true;
        }
    }
    if (src.kind == OperandKind::Mem &&
        v2_memory_read_operand(src, nullptr)) {
        *value_out = new_temp(
            "age::engine::mem::rd32(base, " + ea_expression(src) + ")");
        return true;
    }
    if (src.kind == OperandKind::Mem && is_general_mem_read(src)) {
        if (src.width_bits == 32) {
            *value_out = new_temp(
                "age::engine::mem::rd32(base, " + ea_expression(src) + ")");
            return true;
        }
        if (src.width_bits == 8) {
            *value_out = new_temp(
                "static_cast<u32>(age::engine::mem::rd8(base, " +
                ea_expression(src) + "))");
            return true;
        }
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
    if (dst_op.width_bits == 8 || src_op.width_bits == 8) {
        if ((insn.op != Op::Cmp && insn.op != Op::Test) ||
            dst_op.width_bits != 8 || src_op.width_bits != 8 ||
            dst_op.kind != OperandKind::Reg ||
            dst_op.reg.cls != RegClass::Gpr8) {
            return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource,
                           insn);
        }
        const std::string lhs = reg8_read_expr(dst_op.reg);
        std::string rhs;
        if (!emit_source_expression(entry, src_op, &rhs, error)) {
            return false;
        }
        if (needed == 0u) {
            return true;
        }
        const std::string masked_rhs = "(" + rhs + " & 0xffu)";
        if (insn.op == Op::Cmp) {
            const bool need_result =
                (needed & (kFlagZf | kFlagSf | kFlagOf)) != 0;
            std::string result;
            if (need_result) {
                result = new_temp("((" + lhs + " - " + masked_rhs +
                                  ") & 0xffu)");
            }
            if ((needed & kFlagCf) != 0) {
                append_line("f_cf = (" + lhs + " < " + masked_rhs + ");");
            }
            if ((needed & kFlagZf) != 0) {
                append_line("f_zf = (" + result + " == 0u);");
            }
            if ((needed & kFlagSf) != 0) {
                append_line("f_sf = ((" + result + " & 0x80u) != 0u);");
            }
            if ((needed & kFlagOf) != 0) {
                append_line("f_of = ((((" + lhs + " ^ " + masked_rhs +
                            ") & (" + lhs + " ^ " + result +
                            ")) & 0x80u) != 0u);");
            }
        } else {
            const bool need_result =
                (needed & (kFlagZf | kFlagSf)) != 0;
            std::string result;
            if (need_result) {
                result = new_temp("((" + lhs + " & " + masked_rhs +
                                  ") & 0xffu)");
            }
            if ((needed & kFlagCf) != 0) {
                append_line("f_cf = false;");
            }
            if ((needed & kFlagZf) != 0) {
                append_line("f_zf = (" + result + " == 0u);");
            }
            if ((needed & kFlagSf) != 0) {
                append_line("f_sf = ((" + result + " & 0x80u) != 0u);");
            }
            if ((needed & kFlagOf) != 0) {
                append_line("f_of = false;");
            }
        }
        return true;
    }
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
            if ((needed & (kFlagSf | kFlagOf)) != 0) {
                const std::string result =
                    new_temp("(" + dst + " - " + rhs + ")");
                if ((needed & kFlagSf) != 0) {
                    append_line("f_sf = ((" + result + " >> 31) != 0u);");
                }
                if ((needed & kFlagOf) != 0) {
                    append_line("f_of = ((((" + dst + " ^ " + rhs +
                                ") & (" + dst + " ^ " + result +
                                ")) & 0x80000000u) != 0u);");
                }
            }
        } else {
            if ((needed & kFlagCf) != 0) {
                append_line("f_cf = false;");
            }
            if ((needed & kFlagZf) != 0) {
                append_line("f_zf = ((" + dst + " & " + rhs + ") == 0u);");
            }
            if ((needed & (kFlagSf | kFlagOf)) != 0) {
                const std::string result =
                    new_temp("(" + dst + " & " + rhs + ")");
                if ((needed & kFlagSf) != 0) {
                    append_line("f_sf = ((" + result + " >> 31) != 0u);");
                }
                if ((needed & kFlagOf) != 0) {
                    append_line("f_of = false;");
                }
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
        if ((needed & kFlagSf) != 0) {
            append_line("f_sf = false;");
        }
        if ((needed & kFlagOf) != 0) {
            append_line("f_of = false;");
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
    if ((needed & kFlagSf) != 0) {
        append_line("f_sf = ((" + result + " >> 31) != 0u);");
    }
    if ((needed & kFlagOf) != 0) {
        if (insn.op == Op::Add) {
            append_line("f_of = ((((" + dst + " ^ " + result + ") & (" +
                        rhs + " ^ " + result + ")) & 0x80000000u) != 0u);");
        } else if (insn.op == Op::Sub) {
            append_line("f_of = ((((" + dst + " ^ " + rhs + ") & (" + dst +
                        " ^ " + result + ")) & 0x80000000u) != 0u);");
        } else {
            append_line("f_of = false;");
        }
    }
    append_line(dst + " = " + result + ";");
    return true;
}

bool CfgEmitter::emit_sbb(const CfgInsn& entry, FlagsMask needed,
                          CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 2 ||
        insn.operands[0].kind != OperandKind::Reg ||
        insn.operands[0].reg.cls != RegClass::Gpr32 ||
        insn.operands[0].width_bits != 32) {
        return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource, insn);
    }
    const Operand& dst_op = insn.operands[0];
    const Operand& src_op = insn.operands[1];
    std::string rhs;
    if (!emit_source_expression(entry, src_op, &rhs, error)) {
        return false;
    }
    const std::string dst = reg_var(dst_op.reg.index);
    const bool same_register =
        src_op.kind == OperandKind::Reg &&
        src_op.reg.cls == RegClass::Gpr32 &&
        src_op.reg.index == dst_op.reg.index;
    if (same_register) {
        // sbb r,r is the common borrow capture: result = -(CF), CF_out = CF_in,
        // and OF is always 0. Keeping CF unchanged when it is live avoids
        // tautological self-comparisons in the generated source.
        const std::string borrow_capture =
            new_temp("(0u - (f_cf ? 1u : 0u))");
        if ((needed & kFlagZf) != 0) {
            append_line("f_zf = (" + borrow_capture + " == 0u);");
        }
        if ((needed & kFlagSf) != 0) {
            append_line("f_sf = ((" + borrow_capture + " >> 31) != 0u);");
        }
        if ((needed & kFlagOf) != 0) {
            append_line("f_of = false;");
        }
        append_line(dst + " = " + borrow_capture + ";");
        return true;
    }
    const std::string result = new_temp(
        "(" + dst + " - " + rhs + " - (f_cf ? 1u : 0u))");
    if ((needed & kFlagCf) != 0) {
        append_line("f_cf = ((" + dst + " < " + rhs + ") || (f_cf && " +
                    dst + " == " + rhs + "));");
    }
    if ((needed & kFlagZf) != 0) {
        append_line("f_zf = (" + result + " == 0u);");
    }
    if ((needed & kFlagSf) != 0) {
        append_line("f_sf = ((" + result + " >> 31) != 0u);");
    }
    if ((needed & kFlagOf) != 0) {
        append_line("f_of = ((((" + dst + " ^ " + rhs + ") & (" + dst +
                    " ^ " + result + ")) & 0x80000000u) != 0u);");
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
    const bool need_sf_of = (needed & (kFlagSf | kFlagOf)) != 0;
    if ((needed & kFlagZf) != 0) {
        const std::string result = new_temp("(" + dst + " + 1u)");
        append_line("f_zf = (" + result + " == 0u);");
        if ((needed & kFlagSf) != 0) {
            append_line("f_sf = ((" + result + " >> 31) != 0u);");
        }
        if ((needed & kFlagOf) != 0) {
            append_line("f_of = ((((" + dst + " ^ 1u) & (" + dst + " ^ " +
                        result + ")) & 0x80000000u) != 0u);");
        }
        append_line(dst + " = " + result + ";");
    } else if (need_sf_of) {
        const std::string result = new_temp("(" + dst + " + 1u)");
        if ((needed & kFlagSf) != 0) {
            append_line("f_sf = ((" + result + " >> 31) != 0u);");
        }
        if ((needed & kFlagOf) != 0) {
            append_line("f_of = ((((" + dst + " ^ 1u) & (" + dst + " ^ " +
                        result + ")) & 0x80000000u) != 0u);");
        }
        append_line(dst + " = " + result + ";");
    } else {
        append_line(dst + " = (" + dst + " + 1u);");
    }
    return true;
}

}  // namespace age::engine::codegen
