// Shared CFG function emitter. See cfg_emitter.h for the input contract.
#include "codegen/cfg_emitter.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <variant>

#include "codegen/emit_util.h"
#include "codegen/operand_shape.h"
#include "codegen/out_builder.h"
#include "codegen/out_writer.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::GuestParam;
using age::engine::abi::HostParam;
using age::engine::abi::Location;

constexpr FlagsMask kMaterializableFlags = kCfgMaterializableFlags;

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

bool fail_internal(CfgEmitError* out, const DecodedInsn* insn = nullptr) {
    CfgEmitError error;
    error.kind = CfgEmitErrorKind::kInternalWriterFailure;
    if (insn != nullptr) {
        error.insn_ea = insn->ea;
        if (!insn->mnemonic.empty()) {
            error.mnemonic = insn->mnemonic;
        }
    }
    return set_error(out, std::move(error));
}

// Deep copy of an output-side expression. The emitter reuses a few logical
// operands (e.g. the 8-bit destination read) in several flags statements; the
// old string path interpolated the same text each time, so the AST path needs
// independent nodes for each occurrence.
out::ExprPtr clone_expr(const out::Expr& src) {
    auto copy = std::make_unique<out::Expr>();
    copy->type = src.type;
    copy->source_ea = src.source_ea;
    std::visit(
        [&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, out::IntLit> ||
                          std::is_same_v<T, out::BoolLit> ||
                          std::is_same_v<T, out::VarExpr>) {
                copy->node = node;
            } else if constexpr (std::is_same_v<T, out::GroupExpr>) {
                out::GroupExpr group_node;
                if (node.inner) {
                    group_node.inner = clone_expr(*node.inner);
                }
                copy->node = std::move(group_node);
            } else if constexpr (std::is_same_v<T, out::UnaryExpr>) {
                out::UnaryExpr unary_node;
                unary_node.op = node.op;
                if (node.value) {
                    unary_node.value = clone_expr(*node.value);
                }
                copy->node = std::move(unary_node);
            } else if constexpr (std::is_same_v<T, out::BinaryExpr>) {
                out::BinaryExpr binary_node;
                binary_node.op = node.op;
                if (node.lhs) {
                    binary_node.lhs = clone_expr(*node.lhs);
                }
                if (node.rhs) {
                    binary_node.rhs = clone_expr(*node.rhs);
                }
                copy->node = std::move(binary_node);
            } else if constexpr (std::is_same_v<T, out::ConditionalExpr>) {
                out::ConditionalExpr conditional_node;
                if (node.cond) {
                    conditional_node.cond = clone_expr(*node.cond);
                }
                if (node.then_value) {
                    conditional_node.then_value =
                        clone_expr(*node.then_value);
                }
                if (node.else_value) {
                    conditional_node.else_value =
                        clone_expr(*node.else_value);
                }
                copy->node = std::move(conditional_node);
            } else if constexpr (std::is_same_v<T, out::CastExpr>) {
                out::CastExpr cast_node;
                cast_node.type = node.type;
                if (node.value) {
                    cast_node.value = clone_expr(*node.value);
                }
                copy->node = std::move(cast_node);
            } else if constexpr (std::is_same_v<T, out::CallExpr>) {
                out::CallExpr call_node;
                call_node.callee = node.callee;
                call_node.helper = node.helper;
                call_node.symbol = node.symbol;
                for (const auto& arg : node.args) {
                    call_node.args.push_back(arg ? clone_expr(*arg) : nullptr);
                }
                copy->node = std::move(call_node);
            }
        },
        src.node);
    return copy;
}

out::ExprPtr flag_expr(out::FlagSlot slot) {
    return out::var_expr(out::flag_var(slot), out::Ty::Bool);
}

// x86 overflow formula: ((((x1 ^ y) & (x2 ^ z)) & mask) != 0u).
out::ExprPtr of_mask_expr(out::ExprPtr x1, out::ExprPtr y, out::ExprPtr x2,
                          out::ExprPtr z, u32 mask) {
    out::ExprPtr lhs = out::group(
        out::binary(out::BinaryOp::BitXor, std::move(x1), std::move(y)));
    out::ExprPtr rhs = out::group(
        out::binary(out::BinaryOp::BitXor, std::move(x2), std::move(z)));
    out::ExprPtr inner = out::group(
        out::binary(out::BinaryOp::BitAnd, std::move(lhs), std::move(rhs)));
    out::ExprPtr masked = out::group(out::binary(
        out::BinaryOp::BitAnd, std::move(inner),
        out::int_lit(out::IntFormat::HexU32, mask)));
    return out::group(out::binary(
        out::BinaryOp::Ne, std::move(masked),
        out::int_lit(out::IntFormat::DecU32, 0u)));
}

// A CallEmitPlan host_symbol must be the fully qualified generated-symbol
// convention:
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

std::optional<out::VarId> CfgEmitter::reg_param_var(u8 index) const {
    for (std::size_t i = 0; i < abi_->params.size(); ++i) {
        const GuestParam& param = abi_->params[i];
        if (param.loc.kind != Location::Kind::Reg) {
            continue;
        }
        const std::optional<u8> reg = gpr_index_for_reg(param.loc.reg);
        if (!reg.has_value() || *reg != index) {
            continue;
        }
        for (std::size_t j = 0; j < signature_.params.size(); ++j) {
            const HostParam& host_param = signature_.params[j];
            if (host_param.origin == HostParam::Origin::Base) {
                continue;
            }
            if (static_cast<std::size_t>(host_param.guest_param_index) == i) {
                out::VarId var;
                var.kind = out::VarKind::Param;
                var.index = static_cast<u32>(j);
                return var;
            }
        }
    }
    return std::nullopt;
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

bool CfgEmitter::param_expr(std::size_t index, out::ExprPtr* out,
                            CfgEmitError* error) const {
    out::VarId var;
    out::BuilderError builder_error;
    if (!out::param_var_for_guest(signature_, index, &var, &builder_error)) {
        return fail_internal(error, nullptr);
    }
    *out = out::var_expr(var);
    return true;
}

out::ExprPtr CfgEmitter::ea_expression(const Operand& mem) const {
    u32 disp = 0;
    if (mem.mem.has_disp) {
        disp = static_cast<u32>(static_cast<std::int32_t>(mem.mem.disp));
    }
    const out::VarId base_var = out::guest_reg_var(mem.mem.base.index);
    if (!mem.mem.has_index) {
        if (disp == 0u) {
            return out::var_expr(base_var);
        }
        return out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(base_var),
            out::int_lit(out::IntFormat::HexFixed8U32, disp)));
    }
    const out::VarId index_var = out::guest_reg_var(mem.mem.index.index);
    const u32 scale = static_cast<u32>(mem.mem.scale);
    out::ExprPtr sum = out::binary(
        out::BinaryOp::Add, out::var_expr(base_var),
        out::group(out::binary(
            out::BinaryOp::Mul, out::var_expr(index_var),
            out::int_lit(out::IntFormat::DecU32, scale))));
    if (disp != 0u) {
        sum = out::binary(
            out::BinaryOp::Add, std::move(sum),
            out::int_lit(out::IntFormat::HexFixed8U32, disp));
    }
    return out::group(std::move(sum));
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

out::ExprPtr CfgEmitter::reg8_read_expr(const Reg& reg) const {
    u8 parent = 0;
    u8 byte_offset = 0;
    if (!reg8_parts(reg, &parent, &byte_offset)) {
        return out::int_lit(out::IntFormat::DecU32, 0u);
    }
    const out::VarId base = out::guest_reg_var(parent);
    if (byte_offset == 0) {
        return out::group(out::binary(
            out::BinaryOp::BitAnd, out::var_expr(base),
            out::int_lit(out::IntFormat::HexU32, 0xffu)));
    }
    return out::group(out::binary(
        out::BinaryOp::BitAnd,
        out::group(out::binary(
            out::BinaryOp::Shr, out::var_expr(base),
            out::int_lit(out::IntFormat::Dec, 8u))),
        out::int_lit(out::IntFormat::HexU32, 0xffu)));
}

bool CfgEmitter::append_reg8_write(const Reg& reg, out::ExprPtr value,
                                   CfgEmitError* error) {
    u8 parent = 0;
    u8 byte_offset = 0;
    if (!reg8_parts(reg, &parent, &byte_offset)) {
        return true;
    }
    const out::VarId base = out::guest_reg_var(parent);
    out::ExprPtr rhs;
    if (byte_offset == 0) {
        rhs = out::binary(
            out::BinaryOp::BitOr,
            out::group(out::binary(
                out::BinaryOp::BitAnd, out::var_expr(base),
                out::int_lit(out::IntFormat::HexU32, 0xffffff00u))),
            out::group(out::binary(
                out::BinaryOp::BitAnd,
                out::cast(out::Ty::U32, std::move(value)),
                out::int_lit(out::IntFormat::HexU32, 0xffu))));
    } else {
        rhs = out::binary(
            out::BinaryOp::BitOr,
            out::group(out::binary(
                out::BinaryOp::BitAnd, out::var_expr(base),
                out::int_lit(out::IntFormat::HexU32, 0xffff00ffu))),
            out::group(out::binary(
                out::BinaryOp::Shl,
                out::group(out::binary(
                    out::BinaryOp::BitAnd,
                    out::cast(out::Ty::U32, std::move(value)),
                    out::int_lit(out::IntFormat::HexU32, 0xffu))),
                out::int_lit(out::IntFormat::Dec, 8u))));
    }
    return append(out::assign(base, std::move(rhs)), error);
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

out::ExprPtr CfgEmitter::local_read_expr(std::int32_t disp,
                                         u8 width_bits) const {
    const out::VarId var = out::local_slot_var(disp);
    if (width_bits == 8) {
        return out::group(out::binary(
            out::BinaryOp::BitAnd, out::var_expr(var),
            out::int_lit(out::IntFormat::HexU32, 0xffu)));
    }
    return out::var_expr(var);
}

bool CfgEmitter::append_local_write(std::int32_t disp, u8 width_bits,
                                    out::ExprPtr value,
                                    CfgEmitError* error) {
    const out::VarId var = out::local_slot_var(disp);
    if (width_bits == 8) {
        out::ExprPtr rhs = out::binary(
            out::BinaryOp::BitOr,
            out::group(out::binary(
                out::BinaryOp::BitAnd, out::var_expr(var),
                out::int_lit(out::IntFormat::HexU32, 0xffffff00u))),
            out::group(out::binary(
                out::BinaryOp::BitAnd,
                out::cast(out::Ty::U32, std::move(value)),
                out::int_lit(out::IntFormat::HexU32, 0xffu))));
        return append(out::assign(var, std::move(rhs)), error);
    }
    return append(out::assign(var, std::move(value)), error);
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

bool CfgEmitter::base_expr(out::ExprPtr* out, CfgEmitError* error) const {
    out::VarId base;
    out::BuilderError builder_error;
    if (!out::base_var_for_host(signature_, &base, &builder_error)) {
        return fail_internal(error, nullptr);
    }
    *out = out::var_expr(base);
    return true;
}

bool CfgEmitter::append(out::StmtPtr stmt, CfgEmitError* error) {
    out::BuilderError builder_error;
    if (!builder_.add_stmt(std::move(stmt), &builder_error)) {
        return fail_internal(error, nullptr);
    }
    return true;
}

bool CfgEmitter::new_temp(out::ExprPtr expression, out::VarId* out,
                          CfgEmitError* error) {
    out::BuilderError builder_error;
    if (!builder_.add_const_temp(std::move(expression), out,
                                 &builder_error)) {
        return fail_internal(error, nullptr);
    }
    return true;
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
    const CallEmitPlan* plan = nullptr;
    for (const CallEmitPlan& candidate : config_.calls) {
        if (candidate.call_ea == insn.ea) {
            plan = &candidate;
            break;
        }
    }
    if (plan == nullptr ||
        !is_fully_qualified_call_symbol(plan->host_symbol)) {
        return fail_at(error, CfgEmitErrorKind::kCallPlanMissing, insn);
    }
    if (!local_register_available(static_cast<u8>(Gpr32::Eax))) {
        return fail_at(error, CfgEmitErrorKind::kCallReturnRegisterMissing,
                       insn);
    }
    std::vector<out::ExprPtr> arg_exprs;
    arg_exprs.reserve(plan->args.size());
    for (const CallArgSource& arg : plan->args) {
        switch (arg.kind) {
            case CallArgSource::Kind::Gpr: {
                const u8 index = static_cast<u8>(arg.gpr);
                if (index >= detail::kGprCount ||
                    !local_register_available(index)) {
                    return fail_at(error,
                                   CfgEmitErrorKind::kCallArgUnsupported,
                                   insn);
                }
                arg_exprs.push_back(
                    out::var_expr(out::guest_reg_var(index)));
                break;
            }
            case CallArgSource::Kind::Imm32:
                arg_exprs.push_back(
                    out::int_lit(out::IntFormat::HexFixed8U32, arg.imm));
                break;
            case CallArgSource::Kind::Reg: {
                // F2a call-point register source: pass the caller's local
                // value (ECX for this/single-ECX Reg target parameters).
                const u8 index = static_cast<u8>(arg.gpr);
                if (index >= detail::kGprCount ||
                    !local_register_available(index)) {
                    return fail_at(error,
                                   CfgEmitErrorKind::kCallArgUnsupported,
                                   insn);
                }
                arg_exprs.push_back(
                    out::var_expr(out::guest_reg_var(index)));
                break;
            }
            default:
                // Unknown argument-source kinds fail closed (never fall
                // through to an immediate value).
                return fail_at(error, CfgEmitErrorKind::kCallArgUnsupported,
                               insn);
        }
    }
    out::ExprPtr base;
    if (!base_expr(&base, error)) {
        return false;
    }
    std::vector<out::ExprPtr> call_args;
    call_args.reserve(arg_exprs.size() + 1);
    call_args.push_back(std::move(base));
    for (out::ExprPtr& arg : arg_exprs) {
        call_args.push_back(std::move(arg));
    }
    out::ExprPtr call =
        out::direct_call(plan->host_symbol, std::move(call_args));
    return append(
        out::assign(out::guest_reg_var(static_cast<u8>(Gpr32::Eax)),
                    std::move(call)),
        error);
}

bool CfgEmitter::return_expression(out::ExprPtr* out,
                                   CfgEmitErrorKind* failure) const {
    if (failure != nullptr) {
        *failure = CfgEmitErrorKind::kNone;
    }
    switch (abi_->ret.kind) {
        case abi::RetKind::I32:
            *out = out::var_expr(
                out::guest_reg_var(static_cast<u8>(Gpr32::Eax)));
            return true;
        case abi::RetKind::I64:
            *out = out::binary(
                out::BinaryOp::BitOr,
                out::group(out::binary(
                    out::BinaryOp::Shl,
                    out::cast(out::Ty::U64,
                              out::var_expr(out::guest_reg_var(
                                  static_cast<u8>(Gpr32::Edx)))),
                    out::int_lit(out::IntFormat::Dec, 32u))),
                out::cast(out::Ty::U64,
                          out::var_expr(out::guest_reg_var(
                              static_cast<u8>(Gpr32::Eax)))));
            return true;
        default:
            if (failure != nullptr) {
                *failure = CfgEmitErrorKind::kReturnKindUnsupported;
            }
            return false;
    }
}

bool CfgEmitter::emit(LeafCodegenResult* out, CfgEmitError* error) {
    out::BuilderError builder_error;
    if (!builder_.init(config_.symbol, config_.function_name, signature_,
                       &builder_error)) {
        return fail_internal(error, nullptr);
    }
    for (const out::CommentLine& comment : config_.header_comments) {
        if (!builder_.add_header_comment(comment, &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    for (u8 index : config_.local_registers) {
        out::ExprPtr init;
        const std::optional<out::VarId> param = reg_param_var(index);
        if (param.has_value()) {
            init = out::var_expr(*param);
        } else {
            init = out::int_lit(out::IntFormat::DecU32, 0u);
        }
        if (!builder_.add_top_level_decl(out::guest_reg_var(index),
                                         out::Ty::U32, false, std::move(init),
                                         &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    for (u8 index : config_.saved_slot_registers) {
        if (!builder_.add_top_level_decl(
                out::saved_slot_var(index), out::Ty::U32, false,
                out::int_lit(out::IntFormat::DecU32, 0u), &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    for (const CfgLocalSlot& local : config_.local_slots) {
        if (!builder_.add_top_level_decl(
                out::local_slot_var(local.ebp_disp), out::Ty::U32, false,
                out::int_lit(out::IntFormat::DecU32, 0u), &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    if ((materialized_flags_ & kFlagCf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Cf), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    if ((materialized_flags_ & kFlagZf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Zf), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    if ((materialized_flags_ & kFlagSf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Sf), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    if ((materialized_flags_ & kFlagOf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Of), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    for (const CfgBlock& block : cfg_->blocks) {
        if (!builder_.begin_block(block.begin, &builder_error)) {
            return fail_internal(error, nullptr);
        }
        for (std::size_t index : block.insn_indices) {
            const FlagsMask live =
                index < live_after_.size() ? live_after_[index] : 0;
            if (!emit_insn(cfg_->insns[index],
                           live & kMaterializableFlags, error)) {
                return false;
            }
        }
        if (!builder_.end_block(&builder_error)) {
            return fail_internal(error, nullptr);
        }
    }
    out::RenderedFunction rendered;
    out::WriterError writer_error;
    if (!out::write_function(builder_.function(), &rendered,
                             &writer_error)) {
        return fail_internal(error, nullptr);
    }
    LeafCodegenResult result;
    result.symbol = std::move(rendered.symbol);
    result.declaration = std::move(rendered.declaration);
    result.definition = std::move(rendered.definition);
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
            return append(
                out::goto_stmt(insn.branch_target.value_or(0)), error);
        case Op::Jcc: {
            out::ExprPtr condition;
            switch (insn.cond) {
                case Cond::B:
                    condition = flag_expr(out::FlagSlot::Cf);
                    break;
                case Cond::Ae:
                    condition = out::unary(out::UnaryOp::Not,
                                           flag_expr(out::FlagSlot::Cf));
                    break;
                case Cond::E:
                    condition = flag_expr(out::FlagSlot::Zf);
                    break;
                case Cond::Ne:
                    condition = out::unary(out::UnaryOp::Not,
                                           flag_expr(out::FlagSlot::Zf));
                    break;
                case Cond::Be:
                    condition = out::group(out::binary(
                        out::BinaryOp::LogOr, flag_expr(out::FlagSlot::Cf),
                        flag_expr(out::FlagSlot::Zf)));
                    break;
                case Cond::A:
                    condition = out::group(out::binary(
                        out::BinaryOp::LogAnd,
                        out::unary(out::UnaryOp::Not,
                                   flag_expr(out::FlagSlot::Cf)),
                        out::unary(out::UnaryOp::Not,
                                   flag_expr(out::FlagSlot::Zf))));
                    break;
                case Cond::S:
                    condition = flag_expr(out::FlagSlot::Sf);
                    break;
                case Cond::Ns:
                    condition = out::unary(out::UnaryOp::Not,
                                           flag_expr(out::FlagSlot::Sf));
                    break;
                case Cond::O:
                    condition = flag_expr(out::FlagSlot::Of);
                    break;
                case Cond::No:
                    condition = out::unary(out::UnaryOp::Not,
                                           flag_expr(out::FlagSlot::Of));
                    break;
                case Cond::L:
                    condition = out::group(out::binary(
                        out::BinaryOp::Ne, flag_expr(out::FlagSlot::Sf),
                        flag_expr(out::FlagSlot::Of)));
                    break;
                case Cond::Ge:
                    condition = out::group(out::binary(
                        out::BinaryOp::Eq, flag_expr(out::FlagSlot::Sf),
                        flag_expr(out::FlagSlot::Of)));
                    break;
                case Cond::Le:
                    condition = out::group(out::binary(
                        out::BinaryOp::LogOr, flag_expr(out::FlagSlot::Zf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            flag_expr(out::FlagSlot::Sf),
                            flag_expr(out::FlagSlot::Of)))));
                    break;
                case Cond::G:
                    condition = out::group(out::binary(
                        out::BinaryOp::LogAnd,
                        out::unary(out::UnaryOp::Not,
                                   flag_expr(out::FlagSlot::Zf)),
                        out::group(out::binary(
                            out::BinaryOp::Eq,
                            flag_expr(out::FlagSlot::Sf),
                            flag_expr(out::FlagSlot::Of)))));
                    break;
                default:
                    return fail_at(
                        error, CfgEmitErrorKind::kJccConditionUnsupported,
                        insn);
            }
            return append(
                out::if_goto(std::move(condition),
                             insn.branch_target.value_or(0)),
                error);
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
    out::ExprPtr expression;
    if (!return_expression(&expression, &failure)) {
        return fail_at(error, failure, insn);
    }
    return append(out::return_stmt(std::move(expression)), error);
}

bool CfgEmitter::emit_push_callee_saved(const CfgInsn& entry,
                                         CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const u8 reg = insn.operands[0].reg.index;
    if (!saved_slot_available(reg)) {
        return fail_at(
            error, CfgEmitErrorKind::kCalleeSavedSaveUnsupported, insn);
    }
    return append(out::assign(out::saved_slot_var(reg),
                              out::var_expr(out::guest_reg_var(reg))),
                  error);
}

bool CfgEmitter::emit_pop_callee_saved(const CfgInsn& entry,
                                        CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    const u8 reg = insn.operands[0].reg.index;
    if (!saved_slot_available(reg)) {
        return fail_at(
            error, CfgEmitErrorKind::kCalleeSavedRestoreUnsupported, insn);
    }
    return append(out::assign(out::guest_reg_var(reg),
                              out::var_expr(out::saved_slot_var(reg))),
                  error);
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
        if (is_local_mem(dst, &disp) && local_for_disp(disp).has_value() &&
            (dst.width_bits == 32 || dst.width_bits == 8)) {
            out::ExprPtr rhs;
            if (!emit_source_expression(entry, src, &rhs, error)) {
                return false;
            }
            return append_local_write(disp, dst.width_bits, std::move(rhs),
                                      error);
        }
        // General 32-bit guest store: mov dword [base+disp], r32/imm32 with a
        // non-frame GPR base and no index. The shape predicates are shared
        // with validate_emitter_support so support and emission agree.
        if (v2_memory_write_operand(dst) &&
            v2_memory_write_source_operand(src)) {
            out::ExprPtr base;
            if (!base_expr(&base, error)) {
                return false;
            }
            out::ExprPtr value;
            if (!emit_source_expression(entry, src, &value, error)) {
                return false;
            }
            std::vector<out::ExprPtr> args;
            args.push_back(std::move(base));
            args.push_back(ea_expression(dst));
            args.push_back(std::move(value));
            out::StmtPtr stmt = out::helper_call_stmt(
                out::HelperId::MemWr32, std::move(args));
            if (!stmt) {
                return fail_at(error,
                               CfgEmitErrorKind::kMovSourceUnsupported, insn);
            }
            return append(std::move(stmt), error);
        }
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
    }
    if (dst.kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
    }
    if (dst.reg.cls == RegClass::Gpr8 && dst.width_bits == 8) {
        out::ExprPtr rhs;
        if (!emit_source_expression(entry, src, &rhs, error)) {
            return false;
        }
        return append_reg8_write(dst.reg, std::move(rhs), error);
    }
    const out::VarId dst_var = out::guest_reg_var(dst.reg.index);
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
        out::ExprPtr param_value;
        if (!param_expr(*param, &param_value, error)) {
            return false;
        }
        return append(out::assign(dst_var, std::move(param_value)), error);
    }
    if (src.kind == OperandKind::Mem &&
        v2_memory_read_operand(src, nullptr)) {
        out::ExprPtr base;
        if (!base_expr(&base, error)) {
            return false;
        }
        std::vector<out::ExprPtr> args;
        args.push_back(std::move(base));
        args.push_back(ea_expression(src));
        return append(
            out::assign(dst_var,
                        out::helper_call(out::HelperId::MemRd32,
                                         std::move(args))),
            error);
    }
    if (src.kind == OperandKind::Mem) {
        std::int32_t disp = 0;
        if (is_local_mem(src, &disp) && local_for_disp(disp).has_value()) {
            return append(
                out::assign(dst_var, local_read_expr(disp, src.width_bits)),
                error);
        }
        if (is_general_mem_read(src) && src.width_bits == 32) {
            out::ExprPtr base;
            if (!base_expr(&base, error)) {
                return false;
            }
            std::vector<out::ExprPtr> args;
            args.push_back(std::move(base));
            args.push_back(ea_expression(src));
            return append(
                out::assign(dst_var,
                            out::helper_call(out::HelperId::MemRd32,
                                             std::move(args))),
                error);
        }
        return fail_at(error, CfgEmitErrorKind::kMovSourceUnsupported, insn);
    }
    if (src.kind == OperandKind::Reg) {
        return append(
            out::assign(dst_var,
                        out::var_expr(out::guest_reg_var(src.reg.index))),
            error);
    }
    if (src.kind == OperandKind::Imm) {
        return append(
            out::assign(dst_var,
                        out::int_lit(out::IntFormat::HexFixed8U32,
                                     static_cast<u32>(src.imm))),
            error);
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
    out::ExprPtr base;
    if (!base_expr(&base, error)) {
        return false;
    }
    std::vector<out::ExprPtr> args;
    args.push_back(std::move(base));
    args.push_back(ea_expression(insn.operands[1]));
    out::ExprPtr read = out::cast(
        out::Ty::U32,
        out::helper_call(out::HelperId::MemRd8, std::move(args)));
    return append(
        out::assign(out::guest_reg_var(insn.operands[0].reg.index),
                    std::move(read)),
        error);
}

bool CfgEmitter::emit_source_expression(const CfgInsn& entry,
                                         const Operand& src,
                                         out::ExprPtr* value_out,
                                         CfgEmitError* error) {
    if (src.kind == OperandKind::Reg) {
        if (src.reg.cls == RegClass::Gpr8 && src.width_bits == 8) {
            *value_out = reg8_read_expr(src.reg);
            return true;
        }
        *value_out = out::var_expr(out::guest_reg_var(src.reg.index));
        return true;
    }
    if (src.kind == OperandKind::Imm) {
        if (src.width_bits == 8) {
            *value_out = out::int_lit(
                out::IntFormat::HexFixed8U32,
                static_cast<u32>(src.imm) & 0xffu);
            return true;
        }
        *value_out = out::int_lit(out::IntFormat::HexFixed8U32,
                                  static_cast<u32>(src.imm));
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
        return param_expr(*param, value_out, error);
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
        out::ExprPtr base;
        if (!base_expr(&base, error)) {
            return false;
        }
        std::vector<out::ExprPtr> args;
        args.push_back(std::move(base));
        args.push_back(ea_expression(src));
        out::VarId temp;
        if (!new_temp(
                out::helper_call(out::HelperId::MemRd32, std::move(args)),
                &temp, error)) {
            return false;
        }
        *value_out = out::var_expr(temp);
        return true;
    }
    if (src.kind == OperandKind::Mem && is_general_mem_read(src)) {
        if (src.width_bits == 32) {
            out::ExprPtr base;
            if (!base_expr(&base, error)) {
                return false;
            }
            std::vector<out::ExprPtr> args;
            args.push_back(std::move(base));
            args.push_back(ea_expression(src));
            out::VarId temp;
            if (!new_temp(
                    out::helper_call(out::HelperId::MemRd32,
                                     std::move(args)),
                    &temp, error)) {
                return false;
            }
            *value_out = out::var_expr(temp);
            return true;
        }
        if (src.width_bits == 8) {
            out::ExprPtr base;
            if (!base_expr(&base, error)) {
                return false;
            }
            std::vector<out::ExprPtr> args;
            args.push_back(std::move(base));
            args.push_back(ea_expression(src));
            out::VarId temp;
            out::ExprPtr read = out::cast(
                out::Ty::U32,
                out::helper_call(out::HelperId::MemRd8, std::move(args)));
            if (!new_temp(std::move(read), &temp, error)) {
                return false;
            }
            *value_out = out::var_expr(temp);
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
        out::ExprPtr lhs = reg8_read_expr(dst_op.reg);
        out::ExprPtr rhs;
        if (!emit_source_expression(entry, src_op, &rhs, error)) {
            return false;
        }
        if (needed == 0u) {
            return true;
        }
        auto masked = [&]() {
            return out::group(out::binary(
                out::BinaryOp::BitAnd, clone_expr(*rhs),
                out::int_lit(out::IntFormat::HexU32, 0xffu)));
        };
        if (insn.op == Op::Cmp) {
            const bool need_result =
                (needed & (kFlagZf | kFlagSf | kFlagOf)) != 0;
            out::VarId result_var;
            if (need_result) {
                out::ExprPtr result_expr = out::group(out::binary(
                    out::BinaryOp::BitAnd,
                    out::group(out::binary(
                        out::BinaryOp::Sub, clone_expr(*lhs), masked())),
                    out::int_lit(out::IntFormat::HexU32, 0xffu)));
                if (!new_temp(std::move(result_expr), &result_var, error)) {
                    return false;
                }
            }
            if ((needed & kFlagCf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Cf),
                            out::group(out::binary(
                                out::BinaryOp::Lt, clone_expr(*lhs),
                                masked()))),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagZf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Zf),
                            out::group(out::binary(
                                out::BinaryOp::Eq,
                                out::var_expr(result_var),
                                out::int_lit(out::IntFormat::DecU32, 0u)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagSf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Sf),
                            out::group(out::binary(
                                out::BinaryOp::Ne,
                                out::group(out::binary(
                                    out::BinaryOp::BitAnd,
                                    out::var_expr(result_var),
                                    out::int_lit(out::IntFormat::HexU32,
                                                 0x80u))),
                                out::int_lit(out::IntFormat::DecU32, 0u)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagOf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Of),
                            of_mask_expr(
                                clone_expr(*lhs), masked(),
                                clone_expr(*lhs),
                                out::var_expr(result_var), 0x80u)),
                        error)) {
                    return false;
                }
            }
        } else {
            const bool need_result =
                (needed & (kFlagZf | kFlagSf)) != 0;
            out::VarId result_var;
            if (need_result) {
                out::ExprPtr result_expr = out::group(out::binary(
                    out::BinaryOp::BitAnd,
                    out::group(out::binary(
                        out::BinaryOp::BitAnd, clone_expr(*lhs), masked())),
                    out::int_lit(out::IntFormat::HexU32, 0xffu)));
                if (!new_temp(std::move(result_expr), &result_var, error)) {
                    return false;
                }
            }
            if ((needed & kFlagCf) != 0) {
                if (!append(
                        out::assign(out::flag_var(out::FlagSlot::Cf),
                                    out::bool_lit(false)),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagZf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Zf),
                            out::group(out::binary(
                                out::BinaryOp::Eq,
                                out::var_expr(result_var),
                                out::int_lit(out::IntFormat::DecU32, 0u)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagSf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Sf),
                            out::group(out::binary(
                                out::BinaryOp::Ne,
                                out::group(out::binary(
                                    out::BinaryOp::BitAnd,
                                    out::var_expr(result_var),
                                    out::int_lit(out::IntFormat::HexU32,
                                                 0x80u))),
                                out::int_lit(out::IntFormat::DecU32, 0u)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagOf) != 0) {
                if (!append(
                        out::assign(out::flag_var(out::FlagSlot::Of),
                                    out::bool_lit(false)),
                        error)) {
                    return false;
                }
            }
        }
        return true;
    }
    const bool compare_only = insn.op == Op::Cmp || insn.op == Op::Test;
    const bool zeroing =
        !compare_only && detail::is_zeroing_idiom(insn, dst_op, src_op);
    const out::VarId dst_var = out::guest_reg_var(dst_op.reg.index);

    if (compare_only) {
        out::ExprPtr rhs;
        if (!emit_source_expression(entry, src_op, &rhs, error)) {
            return false;
        }
        if (insn.op == Op::Cmp) {
            if ((needed & kFlagCf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Cf),
                            out::group(out::binary(
                                out::BinaryOp::Lt, out::var_expr(dst_var),
                                clone_expr(*rhs)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagZf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Zf),
                            out::group(out::binary(
                                out::BinaryOp::Eq, out::var_expr(dst_var),
                                clone_expr(*rhs)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & (kFlagSf | kFlagOf)) != 0) {
                out::VarId result_var;
                out::ExprPtr result_expr = out::group(out::binary(
                    out::BinaryOp::Sub, out::var_expr(dst_var),
                    clone_expr(*rhs)));
                if (!new_temp(std::move(result_expr), &result_var, error)) {
                    return false;
                }
                if ((needed & kFlagSf) != 0) {
                    if (!append(
                            out::assign(
                                out::flag_var(out::FlagSlot::Sf),
                                out::group(out::binary(
                                    out::BinaryOp::Ne,
                                    out::group(out::binary(
                                        out::BinaryOp::Shr,
                                        out::var_expr(result_var),
                                        out::int_lit(out::IntFormat::Dec,
                                                     31u))),
                                    out::int_lit(out::IntFormat::DecU32,
                                                 0u)))),
                            error)) {
                        return false;
                    }
                }
                if ((needed & kFlagOf) != 0) {
                    if (!append(
                            out::assign(
                                out::flag_var(out::FlagSlot::Of),
                                of_mask_expr(
                                    out::var_expr(dst_var),
                                    clone_expr(*rhs),
                                    out::var_expr(dst_var),
                                    out::var_expr(result_var),
                                    0x80000000u)),
                            error)) {
                        return false;
                    }
                }
            }
        } else {
            if ((needed & kFlagCf) != 0) {
                if (!append(
                        out::assign(out::flag_var(out::FlagSlot::Cf),
                                    out::bool_lit(false)),
                        error)) {
                    return false;
                }
            }
            if ((needed & kFlagZf) != 0) {
                if (!append(
                        out::assign(
                            out::flag_var(out::FlagSlot::Zf),
                            out::group(out::binary(
                                out::BinaryOp::Eq,
                                out::group(out::binary(
                                    out::BinaryOp::BitAnd,
                                    out::var_expr(dst_var),
                                    clone_expr(*rhs))),
                                out::int_lit(out::IntFormat::DecU32, 0u)))),
                        error)) {
                    return false;
                }
            }
            if ((needed & (kFlagSf | kFlagOf)) != 0) {
                out::VarId result_var;
                out::ExprPtr result_expr = out::group(out::binary(
                    out::BinaryOp::BitAnd, out::var_expr(dst_var),
                    clone_expr(*rhs)));
                if (!new_temp(std::move(result_expr), &result_var, error)) {
                    return false;
                }
                if ((needed & kFlagSf) != 0) {
                    if (!append(
                            out::assign(
                                out::flag_var(out::FlagSlot::Sf),
                                out::group(out::binary(
                                    out::BinaryOp::Ne,
                                    out::group(out::binary(
                                        out::BinaryOp::Shr,
                                        out::var_expr(result_var),
                                        out::int_lit(out::IntFormat::Dec,
                                                     31u))),
                                    out::int_lit(out::IntFormat::DecU32,
                                                 0u)))),
                            error)) {
                        return false;
                    }
                }
                if ((needed & kFlagOf) != 0) {
                    if (!append(
                            out::assign(out::flag_var(out::FlagSlot::Of),
                                        out::bool_lit(false)),
                            error)) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    if (zeroing) {
        if (!append(out::assign(dst_var,
                                out::int_lit(out::IntFormat::DecU32, 0u)),
                    error)) {
            return false;
        }
        if ((needed & kFlagCf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                    out::bool_lit(false)),
                        error)) {
                return false;
            }
        }
        if ((needed & kFlagZf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Zf),
                                    out::bool_lit(true)),
                        error)) {
                return false;
            }
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Sf),
                                    out::bool_lit(false)),
                        error)) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                    out::bool_lit(false)),
                        error)) {
                return false;
            }
        }
        return true;
    }

    out::ExprPtr rhs;
    if (!emit_source_expression(entry, src_op, &rhs, error)) {
        return false;
    }
    out::BinaryOp op = out::BinaryOp::Add;
    switch (insn.op) {
        case Op::Add: op = out::BinaryOp::Add; break;
        case Op::Sub: op = out::BinaryOp::Sub; break;
        case Op::And: op = out::BinaryOp::BitAnd; break;
        case Op::Or: op = out::BinaryOp::BitOr; break;
        case Op::Xor: op = out::BinaryOp::BitXor; break;
        default: break;
    }
    if (needed == 0u) {
        return append(
            out::assign(dst_var,
                        out::group(out::binary(
                            op, out::var_expr(dst_var),
                            std::move(rhs)))),
            error);
    }
    out::VarId result_var;
    out::ExprPtr result_expr = out::group(out::binary(
        op, out::var_expr(dst_var), clone_expr(*rhs)));
    if (!new_temp(std::move(result_expr), &result_var, error)) {
        return false;
    }
    if ((needed & kFlagCf) != 0) {
        out::ExprPtr cf;
        if (insn.op == Op::Add) {
            cf = out::group(out::binary(
                out::BinaryOp::Lt, out::var_expr(result_var),
                out::var_expr(dst_var)));
        } else if (insn.op == Op::Sub) {
            cf = out::group(out::binary(
                out::BinaryOp::Lt, out::var_expr(dst_var),
                clone_expr(*rhs)));
        } else {
            cf = out::bool_lit(false);
        }
        if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                std::move(cf)),
                    error)) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq, out::var_expr(result_var),
                        out::int_lit(out::IntFormat::DecU32, 0u)))),
                error)) {
            return false;
        }
    }
    if ((needed & kFlagSf) != 0) {
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Sf),
                    out::group(out::binary(
                        out::BinaryOp::Ne,
                        out::group(out::binary(
                            out::BinaryOp::Shr, out::var_expr(result_var),
                            out::int_lit(out::IntFormat::Dec, 31u))),
                        out::int_lit(out::IntFormat::DecU32, 0u)))),
                error)) {
            return false;
        }
    }
    if ((needed & kFlagOf) != 0) {
        out::ExprPtr of;
        if (insn.op == Op::Add) {
            of = of_mask_expr(out::var_expr(dst_var),
                              out::var_expr(result_var),
                              clone_expr(*rhs),
                              out::var_expr(result_var), 0x80000000u);
        } else if (insn.op == Op::Sub) {
            of = of_mask_expr(out::var_expr(dst_var), clone_expr(*rhs),
                              out::var_expr(dst_var),
                              out::var_expr(result_var), 0x80000000u);
        } else {
            of = out::bool_lit(false);
        }
        if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                std::move(of)),
                    error)) {
            return false;
        }
    }
    return append(out::assign(dst_var, out::var_expr(result_var)), error);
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
    out::ExprPtr rhs;
    if (!emit_source_expression(entry, src_op, &rhs, error)) {
        return false;
    }
    const out::VarId dst_var = out::guest_reg_var(dst_op.reg.index);
    const bool same_register =
        src_op.kind == OperandKind::Reg &&
        src_op.reg.cls == RegClass::Gpr32 &&
        src_op.reg.index == dst_op.reg.index;
    if (same_register) {
        // sbb r,r is the common borrow capture: result = -(CF), CF_out = CF_in,
        // and OF is always 0. Keeping CF unchanged when it is live avoids
        // tautological self-comparisons in the generated source.
        out::ExprPtr borrow_expr = out::group(out::binary(
            out::BinaryOp::Sub, out::int_lit(out::IntFormat::DecU32, 0u),
            out::group(out::conditional(
                flag_expr(out::FlagSlot::Cf),
                out::int_lit(out::IntFormat::DecU32, 1u),
                out::int_lit(out::IntFormat::DecU32, 0u)))));
        out::VarId borrow_var;
        if (!new_temp(std::move(borrow_expr), &borrow_var, error)) {
            return false;
        }
        if ((needed & kFlagZf) != 0) {
            if (!append(
                    out::assign(
                        out::flag_var(out::FlagSlot::Zf),
                        out::group(out::binary(
                            out::BinaryOp::Eq, out::var_expr(borrow_var),
                            out::int_lit(out::IntFormat::DecU32, 0u)))),
                    error)) {
                return false;
            }
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(
                    out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::Shr, out::var_expr(borrow_var),
                                out::int_lit(out::IntFormat::Dec, 31u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))),
                    error)) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                    out::bool_lit(false)),
                        error)) {
                return false;
            }
        }
        return append(out::assign(dst_var, out::var_expr(borrow_var)),
                      error);
    }
    out::ExprPtr result_expr = out::group(out::binary(
        out::BinaryOp::Sub,
        out::binary(out::BinaryOp::Sub, out::var_expr(dst_var),
                    clone_expr(*rhs)),
        out::group(out::conditional(
            flag_expr(out::FlagSlot::Cf),
            out::int_lit(out::IntFormat::DecU32, 1u),
            out::int_lit(out::IntFormat::DecU32, 0u)))));
    out::VarId result_var;
    if (!new_temp(std::move(result_expr), &result_var, error)) {
        return false;
    }
    if ((needed & kFlagCf) != 0) {
        out::ExprPtr cf = out::group(out::binary(
            out::BinaryOp::LogOr,
            out::group(out::binary(
                out::BinaryOp::Lt, out::var_expr(dst_var),
                clone_expr(*rhs))),
            out::group(out::binary(
                out::BinaryOp::LogAnd, flag_expr(out::FlagSlot::Cf),
                out::binary(out::BinaryOp::Eq, out::var_expr(dst_var),
                            clone_expr(*rhs))))));
        if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                std::move(cf)),
                    error)) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq, out::var_expr(result_var),
                        out::int_lit(out::IntFormat::DecU32, 0u)))),
                error)) {
            return false;
        }
    }
    if ((needed & kFlagSf) != 0) {
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Sf),
                    out::group(out::binary(
                        out::BinaryOp::Ne,
                        out::group(out::binary(
                            out::BinaryOp::Shr, out::var_expr(result_var),
                            out::int_lit(out::IntFormat::Dec, 31u))),
                        out::int_lit(out::IntFormat::DecU32, 0u)))),
                error)) {
            return false;
        }
    }
    if ((needed & kFlagOf) != 0) {
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Of),
                    of_mask_expr(out::var_expr(dst_var), clone_expr(*rhs),
                                 out::var_expr(dst_var),
                                 out::var_expr(result_var),
                                 0x80000000u)),
                error)) {
            return false;
        }
    }
    return append(out::assign(dst_var, out::var_expr(result_var)), error);
}

bool CfgEmitter::emit_shift(const CfgInsn& entry, FlagsMask needed,
                            CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 2 ||
        insn.operands[0].kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource, insn);
    }
    const out::VarId dst_var =
        out::guest_reg_var(insn.operands[0].reg.index);
    const u32 count = static_cast<u32>(insn.operands[1].imm) & 0x1Fu;
    if (count == 0u) {
        return true;
    }
    out::ExprPtr expression;
    if (insn.op == Op::Sar) {
        const u32 shift = 32u - count;
        out::ExprPtr condition = out::group(out::binary(
            out::BinaryOp::Ne,
            out::group(out::binary(
                out::BinaryOp::Shr, out::var_expr(dst_var),
                out::int_lit(out::IntFormat::Dec, 31u))),
            out::int_lit(out::IntFormat::DecU32, 0u)));
        out::ExprPtr then_value = out::group(out::binary(
            out::BinaryOp::BitOr,
            out::group(out::binary(
                out::BinaryOp::Shr, out::var_expr(dst_var),
                out::int_lit(out::IntFormat::Dec, count))),
            out::group(out::binary(
                out::BinaryOp::Shl,
                out::int_lit(out::IntFormat::HexU32, 0xffffffffu),
                out::int_lit(out::IntFormat::Dec, shift)))));
        out::ExprPtr else_value = out::group(out::binary(
            out::BinaryOp::Shr, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::Dec, count)));
        expression = out::group(out::conditional(
            std::move(condition), std::move(then_value),
            std::move(else_value)));
    } else {
        expression = out::group(out::binary(
            out::BinaryOp::Shr, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::Dec, count)));
    }
    if (needed == 0u) {
        return append(out::assign(dst_var, std::move(expression)), error);
    }
    out::VarId result_var;
    if (!new_temp(std::move(expression), &result_var, error)) {
        return false;
    }
    if ((needed & kFlagCf) != 0) {
        out::ExprPtr cf = out::group(out::binary(
            out::BinaryOp::Ne,
            out::group(out::binary(
                out::BinaryOp::BitAnd,
                out::group(out::binary(
                    out::BinaryOp::Shr, out::var_expr(dst_var),
                    out::int_lit(out::IntFormat::Dec, count - 1u))),
                out::int_lit(out::IntFormat::DecU32, 1u))),
            out::int_lit(out::IntFormat::DecU32, 0u)));
        if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                std::move(cf)),
                    error)) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq, out::var_expr(result_var),
                        out::int_lit(out::IntFormat::DecU32, 0u)))),
                error)) {
            return false;
        }
    }
    return append(out::assign(dst_var, out::var_expr(result_var)), error);
}

bool CfgEmitter::emit_inc(const CfgInsn& entry, FlagsMask needed,
                          CfgEmitError* error) {
    const DecodedInsn& insn = entry.insn;
    if (insn.operand_count != 1 ||
        insn.operands[0].kind != OperandKind::Reg) {
        return fail_at(error, CfgEmitErrorKind::kOperandNotValueSource, insn);
    }
    const out::VarId dst_var =
        out::guest_reg_var(insn.operands[0].reg.index);
    const bool need_sf_of = (needed & (kFlagSf | kFlagOf)) != 0;
    if ((needed & kFlagZf) != 0) {
        out::ExprPtr result_expr = out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::DecU32, 1u)));
        out::VarId result_var;
        if (!new_temp(std::move(result_expr), &result_var, error)) {
            return false;
        }
        if (!append(
                out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq, out::var_expr(result_var),
                        out::int_lit(out::IntFormat::DecU32, 0u)))),
                error)) {
            return false;
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(
                    out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::Shr, out::var_expr(result_var),
                                out::int_lit(out::IntFormat::Dec, 31u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))),
                    error)) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(
                    out::assign(
                        out::flag_var(out::FlagSlot::Of),
                        of_mask_expr(
                            out::var_expr(dst_var),
                            out::int_lit(out::IntFormat::DecU32, 1u),
                            out::var_expr(dst_var),
                            out::var_expr(result_var), 0x80000000u)),
                    error)) {
                return false;
            }
        }
        return append(out::assign(dst_var, out::var_expr(result_var)),
                      error);
    } else if (need_sf_of) {
        out::ExprPtr result_expr = out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::DecU32, 1u)));
        out::VarId result_var;
        if (!new_temp(std::move(result_expr), &result_var, error)) {
            return false;
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(
                    out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::Shr, out::var_expr(result_var),
                                out::int_lit(out::IntFormat::Dec, 31u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))),
                    error)) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(
                    out::assign(
                        out::flag_var(out::FlagSlot::Of),
                        of_mask_expr(
                            out::var_expr(dst_var),
                            out::int_lit(out::IntFormat::DecU32, 1u),
                            out::var_expr(dst_var),
                            out::var_expr(result_var), 0x80000000u)),
                    error)) {
                return false;
            }
        }
        return append(out::assign(dst_var, out::var_expr(result_var)),
                      error);
    }
    return append(
        out::assign(dst_var,
                    out::group(out::binary(
                        out::BinaryOp::Add, out::var_expr(dst_var),
                        out::int_lit(out::IntFormat::DecU32, 1u)))),
        error);
}

}  // namespace age::engine::codegen
