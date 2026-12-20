// Module 03 M1b-1b: the single pure P7 ActionLowerer (design §4.6).
//
// It consumes only the ActionProgram, the A1 ActionLoweringFlags view, the P6
// ActionLoweringPlan, the FunctionLoweringBinding and the frozen terminal set.
// It mirrors the old CfgEmitter expression/statement construction (ported from
// the read-only old emitter, not included or called here), never reads
// Machine/plans/GuestAbi, never computes flags and never re-selects helpers.
#include "codegen/action_lowering.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "codegen/action_lowering_flags.h"
#include "codegen/out_builder.h"
#include "codegen/out_model.h"

namespace age::engine::codegen {
namespace {

using action::ActionKind;
using action::ActionNode;
using action::IntOpKind;
using action::MemoryRef;

constexpr FlagsMask kLegacyMask = kLegacyFlagsLoweringMask;
constexpr u8 kGprCount = 8;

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
                    conditional_node.else_value = clone_expr(*node.else_value);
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

// The old v2_simple_frame_arg_slot shape over the Action MemoryRef.
bool is_simple_frame_arg_slot(const MemoryRef& mem) {
    if (mem.width_bits != 32 || !mem.has_base || mem.has_index ||
        mem.base != Gpr32::Ebp || mem.address_width_bits != 32) {
        return false;
    }
    if (mem.disp < 8 || (mem.disp % 4) != 0) {
        return false;
    }
    return true;
}

// The old CfgEmitter::is_local_mem shape over the Action MemoryRef.
bool is_local_memory(const MemoryRef& mem) {
    if (!mem.has_base || mem.has_index || mem.base != Gpr32::Ebp) {
        return false;
    }
    return mem.disp < 0;
}

// The old CfgEmitter::is_general_mem_read shape over the Action MemoryRef.
bool is_general_memory_read(const MemoryRef& mem) {
    if (!mem.has_base || mem.address_width_bits != 32) {
        return false;
    }
    if (mem.base == Gpr32::Esp || mem.base == Gpr32::Ebp) {
        return false;
    }
    if (mem.width_bits != 8 && mem.width_bits != 32) {
        return false;
    }
    if (mem.has_index) {
        if (mem.index == Gpr32::Esp || mem.index == Gpr32::Ebp) {
            return false;
        }
        if (mem.scale != 1 && mem.scale != 2 && mem.scale != 4 &&
            mem.scale != 8) {
            return false;
        }
    }
    return true;
}

// The old v2_memory_write_operand shape over the Action MemoryRef.
bool is_general_memory_write(const MemoryRef& mem) {
    if (mem.width_bits != 32 || !mem.has_base || mem.has_index ||
        mem.address_width_bits != 32) {
        return false;
    }
    if (mem.base == Gpr32::Esp || mem.base == Gpr32::Ebp) {
        return false;
    }
    return true;
}

out::HelperId to_out_helper(HelperId id) {
    switch (id) {
        case HelperId::MemRd32:
            return out::HelperId::MemRd32;
        case HelperId::MemRd8:
            return out::HelperId::MemRd8;
        case HelperId::MemWr32:
            return out::HelperId::MemWr32;
    }
    return out::HelperId::MemRd32;  // unreachable for the frozen enum
}

class Lowerer {
public:
    Lowerer(const action::ActionProgram& action,
            const ActionLoweringFlags& flags,
            const ActionLoweringPlan& plan,
            const FunctionLoweringBinding& binding,
            const P7TerminalSet& terminal, LoweringError* error)
        : action_(action),
          flags_(flags),
          plan_(plan),
          binding_(binding),
          terminal_(terminal),
          error_(error) {}

    bool run(out::Function* out);

private:
    bool fail(LoweringErrorKind kind, std::optional<guest_ea> insn_ea = std::nullopt,
              std::string detail = {});
    bool fail_unsupported(const LoweringDecision& decision, guest_ea ea);
    guest_ea node_ea(const ActionNode& node) const;
    bool require_direct(const LoweringDecision& decision, guest_ea ea);
    bool require_helper(const LoweringDecision& decision, guest_ea ea,
                        HelperId* out);
    bool append(out::StmtPtr stmt);
    bool new_temp(out::ExprPtr expr, out::VarId* out);
    bool base_expr(out::ExprPtr* out);
    bool param_expr(u32 host_param_index, out::ExprPtr* out);
    bool stack_arg_expr(u32 disp, out::ExprPtr* out, guest_ea ea);
    bool local_slot_exists(std::int32_t disp) const;
    bool saved_slot_available(u8 reg) const;
    bool local_register_available(u8 reg) const;
    out::ExprPtr local_read_expr(std::int32_t disp, u8 width_bits) const;
    bool append_local_write(std::int32_t disp, u8 width_bits,
                            out::ExprPtr value);
    out::ExprPtr reg8_read_expr(u8 gpr, u8 byte_offset) const;
    bool append_reg8_write(u8 gpr, u8 byte_offset, out::ExprPtr value);
    out::ExprPtr ea_expression(const MemoryRef& mem) const;
    bool source_expr_memory(const MemoryRef& mem,
                            const LoweringDecision& decision, guest_ea ea,
                            out::ExprPtr* out);
    bool source_expr_value(const action::ValueRef& value,
                           const LoweringDecision& decision, guest_ea ea,
                           out::ExprPtr* out);
    out::ExprPtr payload_source_expr(bool is_imm, u32 imm, Gpr32 src,
                                     u8 width_bits, u8 byte_offset) const;
    bool condition_expr(Cond cond, guest_ea ea, out::ExprPtr* out);
    bool emit_node(const ActionNode& node, const LoweringDecision& decision,
                   FlagsMask needed);
    bool emit_assign(const ActionNode& node, const LoweringDecision& decision,
                     guest_ea ea);
    bool emit_load(const ActionNode& node, const LoweringDecision& decision,
                   guest_ea ea);
    bool emit_store(const ActionNode& node, const LoweringDecision& decision,
                    guest_ea ea);
    bool emit_intop(const ActionNode& node, const LoweringDecision& decision,
                    FlagsMask needed, guest_ea ea);
    bool emit_compare(const ActionNode& node, const LoweringDecision& decision,
                      FlagsMask needed, guest_ea ea);
    bool emit_binary(const action::IntOpPayload& payload,
                     const out::VarId& dst_var,
                     const LoweringDecision& decision, FlagsMask needed,
                     guest_ea ea);
    bool emit_zero_reg(const out::VarId& dst_var, FlagsMask needed);
    bool emit_zero(const ActionNode& node, const LoweringDecision& decision,
                   FlagsMask needed, guest_ea ea);
    bool emit_sbb(const action::IntOpPayload& payload,
                  const out::VarId& dst_var,
                  const LoweringDecision& decision, FlagsMask needed,
                  guest_ea ea);
    bool emit_shift(IntOpKind op, const out::VarId& dst_var, u32 imm,
                    FlagsMask needed);
    bool emit_inc(const out::VarId& dst_var, FlagsMask needed);
    bool emit_branch(const ActionNode& node, const LoweringDecision& decision,
                     guest_ea ea);
    bool emit_jump(const ActionNode& node, const LoweringDecision& decision,
                   guest_ea ea);
    bool emit_return(const ActionNode& node, const LoweringDecision& decision,
                     guest_ea ea);
    bool emit_callee_save(const ActionNode& node,
                          const LoweringDecision& decision, guest_ea ea);
    bool emit_callee_restore(const ActionNode& node,
                             const LoweringDecision& decision, guest_ea ea);
    bool emit_abicall(const ActionNode& node,
                      const LoweringDecision& decision, guest_ea ea);

    const action::ActionProgram& action_;
    const ActionLoweringFlags& flags_;
    const ActionLoweringPlan& plan_;
    const FunctionLoweringBinding& binding_;
    const P7TerminalSet& terminal_;
    LoweringError* error_;
    out::FunctionBuilder builder_;
    std::map<action::NodeId, const LoweringDecision*> decisions_;
};

bool Lowerer::fail(LoweringErrorKind kind, std::optional<guest_ea> insn_ea,
                   std::string detail) {
    if (error_ != nullptr) {
        error_->kind = kind;
        error_->insn_ea = insn_ea.value_or(0);
        error_->stack_disp = 0;
        error_->ret_imm = 0;
        error_->abi_ret_imm = 0;
        error_->detail = std::move(detail);
        error_->diagnostic.reset();
        // L-5: a reused LoweringError must not leak a previous mnemonic.
        error_->mnemonic.reset();
    }
    return false;
}

bool Lowerer::fail_unsupported(const LoweringDecision& decision,
                               guest_ea ea) {
    if (error_ != nullptr) {
        error_->kind = LoweringErrorKind::kUnsupportedDecision;
        error_->insn_ea = ea;
        error_->stack_disp = 0;
        error_->ret_imm = 0;
        error_->abi_ret_imm = 0;
        error_->detail.clear();
        error_->diagnostic.reset();
        error_->mnemonic.reset();
        if (decision.failure.has_value()) {
            error_->diagnostic = *decision.failure;
        }
    }
    return false;
}

guest_ea Lowerer::node_ea(const ActionNode& node) const {
    return node.sources.size() == 1 ? node.sources.front().ea : 0;
}

bool Lowerer::require_direct(const LoweringDecision& decision, guest_ea ea) {
    if (decision.kind != LoweringKind::Direct ||
        decision.helper.has_value()) {
        return fail(LoweringErrorKind::kInvalidPlan, ea,
                    "plan decision is not a Direct decision");
    }
    return true;
}

bool Lowerer::require_helper(const LoweringDecision& decision, guest_ea ea,
                             HelperId* out) {
    if (decision.kind != LoweringKind::Helper ||
        !decision.helper.has_value()) {
        return fail(LoweringErrorKind::kInvalidPlan, ea,
                    "plan decision does not provide the required helper");
    }
    *out = *decision.helper;
    return true;
}

bool Lowerer::append(out::StmtPtr stmt) {
    out::BuilderError builder_error;
    if (!builder_.add_stmt(std::move(stmt), &builder_error)) {
        return fail(LoweringErrorKind::kInternalWriterFailure);
    }
    return true;
}

bool Lowerer::new_temp(out::ExprPtr expr, out::VarId* out) {
    out::BuilderError builder_error;
    if (!builder_.add_const_temp(std::move(expr), out, &builder_error)) {
        return fail(LoweringErrorKind::kInternalWriterFailure);
    }
    return true;
}

bool Lowerer::base_expr(out::ExprPtr* out) {
    out::VarId var;
    out::BuilderError builder_error;
    if (!out::base_var_for_host(binding_.host_signature, &var,
                                &builder_error)) {
        return fail(LoweringErrorKind::kInternalWriterFailure);
    }
    *out = out::var_expr(var);
    return true;
}

bool Lowerer::param_expr(u32 host_param_index, out::ExprPtr* out) {
    if (host_param_index >= binding_.host_signature.params.size()) {
        return fail(LoweringErrorKind::kInternalWriterFailure);
    }
    out::VarId var;
    var.kind = out::VarKind::Param;
    var.index = host_param_index;
    *out = out::var_expr(var);
    return true;
}

bool Lowerer::stack_arg_expr(u32 disp, out::ExprPtr* out, guest_ea ea) {
    if (disp < 8 || ((disp - 8) % 4) != 0) {
        fail(LoweringErrorKind::kStackArgUnmapped, ea);
        if (error_ != nullptr) {
            error_->stack_disp = disp;
        }
        return false;
    }
    for (const StackArgBinding& entry : binding_.stack_args) {
        if (entry.stack_disp != disp) {
            continue;
        }
        if (!entry.mapped) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
        return param_expr(entry.host_param_index, out);
    }
    fail(LoweringErrorKind::kStackArgUnmapped, ea);
    if (error_ != nullptr) {
        error_->stack_disp = disp;
    }
    return false;
}

bool Lowerer::local_slot_exists(std::int32_t disp) const {
    for (const LoweringLocalSlot& slot : binding_.local_slots) {
        if (slot.ebp_disp == disp) {
            return true;
        }
    }
    return false;
}

bool Lowerer::saved_slot_available(u8 reg) const {
    for (u8 saved : binding_.saved_slot_registers) {
        if (saved == reg) {
            return true;
        }
    }
    return false;
}

bool Lowerer::local_register_available(u8 reg) const {
    for (u8 local : binding_.local_registers) {
        if (local == reg) {
            return true;
        }
    }
    return false;
}

out::ExprPtr Lowerer::local_read_expr(std::int32_t disp,
                                      u8 width_bits) const {
    const out::VarId var = out::local_slot_var(disp);
    if (width_bits == 8) {
        return out::group(out::binary(
            out::BinaryOp::BitAnd, out::var_expr(var),
            out::int_lit(out::IntFormat::HexU32, 0xffu)));
    }
    return out::var_expr(var);
}

bool Lowerer::append_local_write(std::int32_t disp, u8 width_bits,
                                 out::ExprPtr value) {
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
        return append(out::assign(var, std::move(rhs)));
    }
    return append(out::assign(var, std::move(value)));
}

out::ExprPtr Lowerer::reg8_read_expr(u8 gpr, u8 byte_offset) const {
    if (gpr >= kGprCount) {
        return out::int_lit(out::IntFormat::DecU32, 0u);
    }
    const out::VarId base = out::guest_reg_var(gpr);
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

bool Lowerer::append_reg8_write(u8 gpr, u8 byte_offset, out::ExprPtr value) {
    if (gpr >= kGprCount || byte_offset > 1) {
        return true;
    }
    const out::VarId base = out::guest_reg_var(gpr);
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
    return append(out::assign(base, std::move(rhs)));
}

out::ExprPtr Lowerer::ea_expression(const MemoryRef& mem) const {
    u32 disp = static_cast<u32>(static_cast<std::int32_t>(mem.disp));
    const out::VarId base_var = out::guest_reg_var(
        static_cast<u8>(mem.has_base ? mem.base : Gpr32::Eax));
    if (!mem.has_index) {
        if (disp == 0u) {
            return out::var_expr(base_var);
        }
        return out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(base_var),
            out::int_lit(out::IntFormat::HexFixed8U32, disp)));
    }
    const out::VarId index_var = out::guest_reg_var(
        static_cast<u8>(mem.index));
    const u32 scale = static_cast<u32>(mem.scale);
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

bool Lowerer::source_expr_memory(const MemoryRef& mem,
                                 const LoweringDecision& decision, guest_ea ea,
                                 out::ExprPtr* out) {
    if (is_simple_frame_arg_slot(mem)) {
        if (!require_direct(decision, ea)) {
            return false;
        }
        return stack_arg_expr(static_cast<u32>(mem.disp), out, ea);
    }
    if (is_local_memory(mem) && local_slot_exists(mem.disp)) {
        if (!require_direct(decision, ea)) {
            return false;
        }
        *out = local_read_expr(mem.disp, mem.width_bits);
        return true;
    }
    if (is_general_memory_read(mem)) {
        if (mem.width_bits != 32 && mem.width_bits != 8) {
            return fail(LoweringErrorKind::kOperandNotValueSource, ea);
        }
        HelperId helper_id;
        if (!require_helper(decision, ea, &helper_id)) {
            return false;
        }
        out::ExprPtr base;
        if (!base_expr(&base)) {
            return false;
        }
        std::vector<out::ExprPtr> args;
        args.push_back(std::move(base));
        args.push_back(ea_expression(mem));
        out::ExprPtr call =
            out::helper_call(to_out_helper(helper_id), std::move(args));
        if (!call) {
            return fail(LoweringErrorKind::kInvalidPlan, ea,
                        "plan helper cannot be used as a value helper");
        }
        out::VarId temp;
        if (mem.width_bits == 8) {
            if (!new_temp(out::cast(out::Ty::U32, std::move(call)), &temp)) {
                return false;
            }
        } else if (!new_temp(std::move(call), &temp)) {
            return false;
        }
        *out = out::var_expr(temp);
        return true;
    }
    return fail(LoweringErrorKind::kOperandNotValueSource, ea);
}

bool Lowerer::source_expr_value(const action::ValueRef& value,
                                const LoweringDecision& decision, guest_ea ea,
                                out::ExprPtr* out) {
    switch (value.kind) {
        case action::ValueKind::Immediate:
            if (value.width_bits == 8) {
                *out = out::int_lit(out::IntFormat::HexFixed8U32,
                                    value.imm & 0xffu);
            } else {
                *out = out::int_lit(out::IntFormat::HexFixed8U32, value.imm);
            }
            return true;
        case action::ValueKind::GuestGpr:
            if (!require_direct(decision, ea)) {
                return false;
            }
            if (value.width_bits == 8) {
                *out = reg8_read_expr(static_cast<u8>(value.gpr),
                                      value.byte_offset);
            } else {
                *out = out::var_expr(
                    out::guest_reg_var(static_cast<u8>(value.gpr)));
            }
            return true;
        case action::ValueKind::Memory:
            return source_expr_memory(value.mem, decision, ea, out);
        default:
            return fail(LoweringErrorKind::kOperandNotValueSource, ea);
    }
}

out::ExprPtr Lowerer::payload_source_expr(bool is_imm, u32 imm, Gpr32 src,
                                          u8 width_bits,
                                          u8 byte_offset) const {
    if (is_imm) {
        if (width_bits == 8) {
            return out::int_lit(out::IntFormat::HexFixed8U32, imm & 0xffu);
        }
        return out::int_lit(out::IntFormat::HexFixed8U32, imm);
    }
    if (width_bits == 8) {
        return reg8_read_expr(static_cast<u8>(src), byte_offset);
    }
    return out::var_expr(out::guest_reg_var(static_cast<u8>(src)));
}

bool Lowerer::condition_expr(Cond cond, guest_ea ea, out::ExprPtr* out) {
    switch (cond) {
        case Cond::B:
            *out = flag_expr(out::FlagSlot::Cf);
            return true;
        case Cond::Ae:
            *out = out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Cf));
            return true;
        case Cond::E:
            *out = flag_expr(out::FlagSlot::Zf);
            return true;
        case Cond::Ne:
            *out = out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Zf));
            return true;
        case Cond::Be:
            *out = out::group(out::binary(
                out::BinaryOp::LogOr, flag_expr(out::FlagSlot::Cf),
                flag_expr(out::FlagSlot::Zf)));
            return true;
        case Cond::A:
            *out = out::group(out::binary(
                out::BinaryOp::LogAnd,
                out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Cf)),
                out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Zf))));
            return true;
        case Cond::S:
            *out = flag_expr(out::FlagSlot::Sf);
            return true;
        case Cond::Ns:
            *out = out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Sf));
            return true;
        case Cond::O:
            *out = flag_expr(out::FlagSlot::Of);
            return true;
        case Cond::No:
            *out = out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Of));
            return true;
        case Cond::L:
            *out = out::group(out::binary(
                out::BinaryOp::Ne, flag_expr(out::FlagSlot::Sf),
                flag_expr(out::FlagSlot::Of)));
            return true;
        case Cond::Ge:
            *out = out::group(out::binary(
                out::BinaryOp::Eq, flag_expr(out::FlagSlot::Sf),
                flag_expr(out::FlagSlot::Of)));
            return true;
        case Cond::Le:
            *out = out::group(out::binary(
                out::BinaryOp::LogOr, flag_expr(out::FlagSlot::Zf),
                out::group(out::binary(
                    out::BinaryOp::Ne, flag_expr(out::FlagSlot::Sf),
                    flag_expr(out::FlagSlot::Of)))));
            return true;
        case Cond::G:
            *out = out::group(out::binary(
                out::BinaryOp::LogAnd,
                out::unary(out::UnaryOp::Not, flag_expr(out::FlagSlot::Zf)),
                out::group(out::binary(
                    out::BinaryOp::Eq, flag_expr(out::FlagSlot::Sf),
                    flag_expr(out::FlagSlot::Of)))));
            return true;
        default:
            return fail(LoweringErrorKind::kJccConditionUnsupported, ea);
    }
}

bool Lowerer::run(out::Function* out) {
    // Defensive re-validation of the consumed contract (the P7 adapter gates
    // these before calling the lowerer).
    if (out == nullptr) {
        return fail(LoweringErrorKind::kInternalWriterFailure);
    }
    action::ActionProgramValidation validation;
    if (!action::validate_action_program(action_, &validation)) {
        return fail(LoweringErrorKind::kInvalidAction, std::nullopt,
                    validation.code + ": " + validation.reason);
    }
    if (!action::action_sources_unique(action_)) {
        return fail(LoweringErrorKind::kInvalidAction, std::nullopt,
                    "ActionProgram source EAs are not globally unique");
    }
    // L-4: a P7-only/direct harness must not succeed with a contradictory plan.
    // The P7 pass gate already returns support_failure before calling the
    // lowerer; this defensive check keeps a direct ActionLowerer caller from
    // lowering a plan that still carries a support failure.
    if (plan_.support_failure.has_value()) {
        return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                    "plan carries a support failure and must not be lowered");
    }
    if (!(plan_.terminal_set_version == terminal_.version)) {
        return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                    "plan terminal_set_version differs from the terminal set");
    }
    if (plan_.helper_catalog_version != terminal_.helper_catalog_version) {
        return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                    "plan helper_catalog_version differs from the terminal set");
    }
    if (plan_.action_revision != action_.revision) {
        return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                    "plan action_revision differs from the Action revision");
    }
    if (flags_.function_ea != action_.function_ea) {
        return fail(LoweringErrorKind::kMissingFlagsView, std::nullopt,
                    "ActionLoweringFlags.function_ea differs from the Action");
    }
    if (flags_.tracked != kLegacyMask) {
        return fail(LoweringErrorKind::kMissingFlagsView, std::nullopt,
                    "ActionLoweringFlags.tracked is not the legacy four flags");
    }
    decisions_.clear();
    bool have_prev = false;
    action::NodeId prev{};
    for (const LoweringDecision& decision : plan_.decisions) {
        if (action::action_node_by_id(action_, decision.node) == nullptr) {
            return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                        "plan decision names a node outside the Action");
        }
        if (!decisions_.emplace(decision.node, &decision).second) {
            return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                        "plan decision list repeats a NodeId");
        }
        if (have_prev && !(prev < decision.node)) {
            return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                        "plan decisions are not in NodeId order");
        }
        prev = decision.node;
        have_prev = true;
        // L-4: the P7 pass gate validates Direct/Helper helper legality before
        // calling the lowerer; a direct lowerer caller must not bypass it.
        if (decision.kind == LoweringKind::Direct &&
            decision.helper.has_value()) {
            return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                        "Direct decision must not carry a helper");
        }
        if (decision.kind == LoweringKind::Helper &&
            (!decision.helper.has_value() ||
             !terminal_.is_legal_helper(*decision.helper))) {
            return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                        "Helper decision names a missing or illegal helper");
        }
    }
    if (decisions_.size() != action_.nodes.size()) {
        return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                    "plan decisions do not cover every Action node");
    }

    out::BuilderError builder_error;
    if (!builder_.init(binding_.symbol, binding_.function_name,
                       binding_.host_signature, &builder_error)) {
        return fail(LoweringErrorKind::kInternalWriterFailure);
    }
    for (const out::CommentLine& comment : binding_.header_comments) {
        if (!builder_.add_header_comment(comment, &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    for (u8 index : binding_.local_registers) {
        out::ExprPtr init;
        bool mapped = false;
        for (const RegParamBinding& param : binding_.reg_params) {
            if (param.guest_gpr != index) {
                continue;
            }
            out::VarId var;
            var.kind = out::VarKind::Param;
            var.index = param.host_param_index;
            init = out::var_expr(var);
            mapped = true;
            break;
        }
        if (!mapped) {
            init = out::int_lit(out::IntFormat::DecU32, 0u);
        }
        if (!builder_.add_top_level_decl(
                out::guest_reg_var(index), out::Ty::U32, false,
                std::move(init), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    for (u8 index : binding_.saved_slot_registers) {
        if (!builder_.add_top_level_decl(
                out::saved_slot_var(index), out::Ty::U32, false,
                out::int_lit(out::IntFormat::DecU32, 0u), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    for (const LoweringLocalSlot& local : binding_.local_slots) {
        if (!builder_.add_top_level_decl(
                out::local_slot_var(local.ebp_disp), out::Ty::U32, false,
                out::int_lit(out::IntFormat::DecU32, 0u), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    if ((flags_.materialized & kFlagCf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Cf), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    if ((flags_.materialized & kFlagZf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Zf), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    if ((flags_.materialized & kFlagSf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Sf), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    if ((flags_.materialized & kFlagOf) != 0) {
        if (!builder_.add_top_level_decl(
                out::flag_var(out::FlagSlot::Of), out::Ty::Bool, false,
                out::bool_lit(false), &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }

    for (const action::ActionBlock& block : action_.blocks) {
        if (!builder_.begin_block(block.label_ea.value_or(0),
                                  &builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
        for (const action::NodeId id : block.nodes) {
            const ActionNode* node = action::action_node_by_id(action_, id);
            if (node == nullptr) {
                return fail(LoweringErrorKind::kInvalidAction, std::nullopt,
                            "block references a missing Action node");
            }
            const auto decision_it = decisions_.find(id);
            if (decision_it == decisions_.end()) {
                return fail(LoweringErrorKind::kInvalidPlan, std::nullopt,
                            "Action node has no plan decision");
            }
            if (node->sources.size() != 1) {
                return fail(LoweringErrorKind::kInvalidAction,
                            std::nullopt,
                            "surviving Action node must have one source EA");
            }
            const guest_ea ea = node->sources.front().ea;
            const std::optional<FlagsMask> live = flags_.live_after(ea);
            if (!live.has_value()) {
                return fail(LoweringErrorKind::kMissingFlagsView, ea,
                            "ActionLoweringFlags has no live_after for the "
                            "node source EA");
            }
            if (!emit_node(*node, *decision_it->second,
                           *live & kLegacyMask)) {
                return false;
            }
        }
        if (!builder_.end_block(&builder_error)) {
            return fail(LoweringErrorKind::kInternalWriterFailure);
        }
    }
    *out = std::move(builder_.function());
    return true;
}

bool Lowerer::emit_node(const ActionNode& node,
                        const LoweringDecision& decision, FlagsMask needed) {
    const guest_ea ea = node_ea(node);
    if (decision.kind == LoweringKind::ExplicitDrop) {
        if (node.kind != ActionKind::Nop) {
            return fail(LoweringErrorKind::kInvalidPlan, ea,
                        "only an old-emitter no-op Nop may be skipped");
        }
        return true;
    }
    if (decision.kind == LoweringKind::Unsupported) {
        return fail_unsupported(decision, ea);
    }
    switch (node.kind) {
        case ActionKind::Assign:
            return emit_assign(node, decision, ea);
        case ActionKind::Load:
            return emit_load(node, decision, ea);
        case ActionKind::Store:
            return emit_store(node, decision, ea);
        case ActionKind::IntOp:
            return emit_intop(node, decision, needed, ea);
        case ActionKind::Compare:
            return emit_compare(node, decision, needed, ea);
        case ActionKind::Branch:
            return emit_branch(node, decision, ea);
        case ActionKind::Jump:
            return emit_jump(node, decision, ea);
        case ActionKind::Return:
            return emit_return(node, decision, ea);
        case ActionKind::CalleeSavedSave:
            return emit_callee_save(node, decision, ea);
        case ActionKind::CalleeSavedRestore:
            return emit_callee_restore(node, decision, ea);
        case ActionKind::AbiCall:
            return emit_abicall(node, decision, ea);
        case ActionKind::ZeroReg:
            return emit_zero(node, decision, needed, ea);
        case ActionKind::FrameStructure:
        case ActionKind::CallArgPush:
        case ActionKind::CallCleanup:
            // P3/P4/P6 remove or reject these; a Direct/Helper decision here
            // would silently drop a structural form, so fail closed.
            return fail(LoweringErrorKind::kStructuralUnsupported, ea);
        case ActionKind::Nop:
        case ActionKind::Opaque:
        case ActionKind::AddressOf:
        case ActionKind::CallSite:
        default:
            return fail(LoweringErrorKind::kUnknownOp, ea);
    }
}

bool Lowerer::emit_assign(const ActionNode& node,
                          const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::AssignPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    out::ExprPtr rhs = payload_source_expr(
        payload.source_is_imm, payload.imm, payload.src,
        payload.src_width_bits, payload.src_byte_offset);
    if (payload.dst_width_bits == 8) {
        return append_reg8_write(static_cast<u8>(payload.dst),
                                 payload.dst_byte_offset, std::move(rhs));
    }
    return append(out::assign(
        out::guest_reg_var(static_cast<u8>(payload.dst)), std::move(rhs)));
}

bool Lowerer::emit_load(const ActionNode& node,
                        const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::LoadPayload>(node.payload);
    const MemoryRef& mem = payload.mem;
    if (payload.dst_width_bits == 8) {
        // Old emit_mov: Gpr8 destination first lowers the source expression
        // (general reads become a cast/rd8 temp) and then writes the 8-bit
        // register.
        out::ExprPtr rhs;
        if (!source_expr_memory(mem, decision, ea, &rhs)) {
            return false;
        }
        return append_reg8_write(static_cast<u8>(payload.dst),
                                 payload.dst_byte_offset, std::move(rhs));
    }
    if (is_simple_frame_arg_slot(mem)) {
        if (!require_direct(decision, ea)) {
            return false;
        }
        out::ExprPtr value;
        if (!stack_arg_expr(static_cast<u32>(mem.disp), &value, ea)) {
            return false;
        }
        return append(out::assign(
            out::guest_reg_var(static_cast<u8>(payload.dst)),
            std::move(value)));
    }
    if (is_general_memory_read(mem)) {
        if (mem.width_bits != 32) {
            return fail(LoweringErrorKind::kMovSourceUnsupported, ea);
        }
        HelperId helper_id;
        if (!require_helper(decision, ea, &helper_id)) {
            return false;
        }
        out::ExprPtr base;
        if (!base_expr(&base)) {
            return false;
        }
        std::vector<out::ExprPtr> args;
        args.push_back(std::move(base));
        args.push_back(ea_expression(mem));
        out::ExprPtr call =
            out::helper_call(to_out_helper(helper_id), std::move(args));
        if (!call) {
            return fail(LoweringErrorKind::kInvalidPlan, ea,
                        "plan helper cannot be used as a value helper");
        }
        return append(out::assign(
            out::guest_reg_var(static_cast<u8>(payload.dst)),
            std::move(call)));
    }
    if (is_local_memory(mem) && local_slot_exists(mem.disp)) {
        if (!require_direct(decision, ea)) {
            return false;
        }
        return append(out::assign(
            out::guest_reg_var(static_cast<u8>(payload.dst)),
            local_read_expr(mem.disp, mem.width_bits)));
    }
    return fail(LoweringErrorKind::kMovSourceUnsupported, ea);
}

bool Lowerer::emit_store(const ActionNode& node,
                         const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::StorePayload>(node.payload);
    const MemoryRef& mem = payload.mem;
    if (is_local_memory(mem) && local_slot_exists(mem.disp) &&
        (mem.width_bits == 32 || mem.width_bits == 8)) {
        if (!require_direct(decision, ea)) {
            return false;
        }
        out::ExprPtr rhs = payload_source_expr(
            payload.source_is_imm, payload.imm, payload.src,
            payload.src_width_bits, payload.src_byte_offset);
        return append_local_write(mem.disp, mem.width_bits, std::move(rhs));
    }
    bool source_ok = false;
    if (payload.source_is_imm) {
        source_ok = payload.src_width_bits == 32;
    } else {
        source_ok = payload.src_width_bits == 32 &&
                    payload.src_byte_offset == 0 &&
                    payload.src != Gpr32::Esp && payload.src != Gpr32::Ebp;
    }
    if (is_general_memory_write(mem) && source_ok) {
        HelperId helper_id;
        if (!require_helper(decision, ea, &helper_id)) {
            return false;
        }
        out::ExprPtr base;
        if (!base_expr(&base)) {
            return false;
        }
        out::ExprPtr value = payload_source_expr(
            payload.source_is_imm, payload.imm, payload.src,
            payload.src_width_bits, payload.src_byte_offset);
        std::vector<out::ExprPtr> args;
        args.push_back(std::move(base));
        args.push_back(ea_expression(mem));
        args.push_back(std::move(value));
        out::StmtPtr stmt =
            out::helper_call_stmt(to_out_helper(helper_id), std::move(args));
        if (!stmt) {
            return fail(LoweringErrorKind::kMovSourceUnsupported, ea);
        }
        return append(std::move(stmt));
    }
    return fail(LoweringErrorKind::kMovSourceUnsupported, ea);
}

bool Lowerer::emit_intop(const ActionNode& node,
                         const LoweringDecision& decision, FlagsMask needed,
                         guest_ea ea) {
    const auto& payload = std::get<action::IntOpPayload>(node.payload);
    if (payload.width_bits != 32) {
        return fail(LoweringErrorKind::kOperandNotValueSource, ea);
    }
    const out::VarId dst_var =
        out::guest_reg_var(static_cast<u8>(payload.dst));
    switch (payload.op) {
        case IntOpKind::Inc:
            if (!require_direct(decision, ea)) {
                return false;
            }
            return emit_inc(dst_var, needed);
        case IntOpKind::Sar:
        case IntOpKind::Shr:
            if (!require_direct(decision, ea)) {
                return false;
            }
            if (!payload.has_source ||
                payload.source.kind != action::ValueKind::Immediate) {
                return fail(LoweringErrorKind::kOperandNotValueSource, ea);
            }
            return emit_shift(payload.op, dst_var, payload.source.imm,
                              needed);
        case IntOpKind::SubBorrow:
            if (!payload.has_source) {
                return fail(LoweringErrorKind::kOperandNotValueSource, ea);
            }
            return emit_sbb(payload, dst_var, decision, needed, ea);
        case IntOpKind::Add:
        case IntOpKind::Sub:
        case IntOpKind::And:
        case IntOpKind::Or:
        case IntOpKind::Xor:
            if (!payload.has_source) {
                return fail(LoweringErrorKind::kOperandNotValueSource, ea);
            }
            return emit_binary(payload, dst_var, decision, needed, ea);
    }
    return fail(LoweringErrorKind::kUnknownOp, ea);
}

// M4 shared zeroing emitter: both the existing IntOp XOR/SUB same-GPR path
// and the ZeroReg Composite lower through this single helper. No second
// zeroing lowering/opcode table exists.
bool Lowerer::emit_zero_reg(const out::VarId& dst_var, FlagsMask needed) {
    if (!append(out::assign(
            dst_var, out::int_lit(out::IntFormat::DecU32, 0u)))) {
        return false;
    }
    if ((needed & kFlagCf) != 0) {
        if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                out::bool_lit(false)))) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(out::assign(out::flag_var(out::FlagSlot::Zf),
                                out::bool_lit(true)))) {
            return false;
        }
    }
    if ((needed & kFlagSf) != 0) {
        if (!append(out::assign(out::flag_var(out::FlagSlot::Sf),
                                out::bool_lit(false)))) {
            return false;
        }
    }
    if ((needed & kFlagOf) != 0) {
        if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                out::bool_lit(false)))) {
            return false;
        }
    }
    return true;
}

bool Lowerer::emit_zero(const ActionNode& node,
                        const LoweringDecision& decision, FlagsMask needed,
                        guest_ea ea) {
    const auto& payload = std::get<action::ZeroRegPayload>(node.payload);
    if (payload.width_bits != 32 || payload.dst == Gpr32::Esp ||
        payload.dst == Gpr32::Ebp) {
        return fail(LoweringErrorKind::kInvalidAction, ea,
                    "ZeroReg payload is not a 32-bit non-frame register");
    }
    if (!require_direct(decision, ea)) {
        return false;
    }
    if (needed != 0u) {
        return fail(LoweringErrorKind::kZeroFlagsLive, ea,
                    "ZeroReg lowering requires dead legacy flags (flags are "
                    "live at the ZeroReg source EA)");
    }
    const out::VarId dst_var =
        out::guest_reg_var(static_cast<u8>(payload.dst));
    return emit_zero_reg(dst_var, 0u);
}

bool Lowerer::emit_binary(const action::IntOpPayload& payload,
                          const out::VarId& dst_var,
                          const LoweringDecision& decision, FlagsMask needed,
                          guest_ea ea) {
    const bool zeroing = action::is_zeroing_intop_payload(payload);
    if (zeroing) {
        if (!require_direct(decision, ea)) {
            return false;
        }
        return emit_zero_reg(dst_var, needed);
    }
    if (payload.source.kind != action::ValueKind::Memory) {
        if (!require_direct(decision, ea)) {
            return false;
        }
    }
    out::ExprPtr rhs;
    if (!source_expr_value(payload.source, decision, ea, &rhs)) {
        return false;
    }
    out::BinaryOp op = out::BinaryOp::Add;
    switch (payload.op) {
        case IntOpKind::Add: op = out::BinaryOp::Add; break;
        case IntOpKind::Sub: op = out::BinaryOp::Sub; break;
        case IntOpKind::And: op = out::BinaryOp::BitAnd; break;
        case IntOpKind::Or: op = out::BinaryOp::BitOr; break;
        case IntOpKind::Xor: op = out::BinaryOp::BitXor; break;
        default: break;
    }
    if (needed == 0u) {
        return append(out::assign(
            dst_var,
            out::group(out::binary(op, out::var_expr(dst_var),
                                   std::move(rhs)))));
    }
    out::VarId result_var;
    out::ExprPtr result_expr = out::group(out::binary(
        op, out::var_expr(dst_var), clone_expr(*rhs)));
    if (!new_temp(std::move(result_expr), &result_var)) {
        return false;
    }
    if ((needed & kFlagCf) != 0) {
        out::ExprPtr cf;
        if (payload.op == IntOpKind::Add) {
            cf = out::group(out::binary(
                out::BinaryOp::Lt, out::var_expr(result_var),
                out::var_expr(dst_var)));
        } else if (payload.op == IntOpKind::Sub) {
            cf = out::group(out::binary(
                out::BinaryOp::Lt, out::var_expr(dst_var),
                clone_expr(*rhs)));
        } else {
            cf = out::bool_lit(false);
        }
        if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                std::move(cf)))) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Zf),
                out::group(out::binary(
                    out::BinaryOp::Eq, out::var_expr(result_var),
                    out::int_lit(out::IntFormat::DecU32, 0u)))))) {
            return false;
        }
    }
    if ((needed & kFlagSf) != 0) {
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Sf),
                out::group(out::binary(
                    out::BinaryOp::Ne,
                    out::group(out::binary(
                        out::BinaryOp::Shr, out::var_expr(result_var),
                        out::int_lit(out::IntFormat::Dec, 31u))),
                    out::int_lit(out::IntFormat::DecU32, 0u)))))) {
            return false;
        }
    }
    if ((needed & kFlagOf) != 0) {
        out::ExprPtr of;
        if (payload.op == IntOpKind::Add) {
            of = of_mask_expr(out::var_expr(dst_var),
                              out::var_expr(result_var), clone_expr(*rhs),
                              out::var_expr(result_var), 0x80000000u);
        } else if (payload.op == IntOpKind::Sub) {
            of = of_mask_expr(out::var_expr(dst_var), clone_expr(*rhs),
                              out::var_expr(dst_var),
                              out::var_expr(result_var), 0x80000000u);
        } else {
            of = out::bool_lit(false);
        }
        if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                std::move(of)))) {
            return false;
        }
    }
    return append(out::assign(dst_var, out::var_expr(result_var)));
}

bool Lowerer::emit_sbb(const action::IntOpPayload& payload,
                       const out::VarId& dst_var,
                       const LoweringDecision& decision, FlagsMask needed,
                       guest_ea ea) {
    const bool same_register =
        payload.source.kind == action::ValueKind::GuestGpr &&
        payload.source.width_bits == 32 &&
        payload.source.byte_offset == 0 &&
        payload.source.gpr == payload.dst;
    if (same_register ||
        payload.source.kind != action::ValueKind::Memory) {
        if (!require_direct(decision, ea)) {
            return false;
        }
    }
    out::ExprPtr rhs;
    if (!source_expr_value(payload.source, decision, ea, &rhs)) {
        return false;
    }
    if (same_register) {
        out::ExprPtr borrow_expr = out::group(out::binary(
            out::BinaryOp::Sub, out::int_lit(out::IntFormat::DecU32, 0u),
            out::group(out::conditional(
                flag_expr(out::FlagSlot::Cf),
                out::int_lit(out::IntFormat::DecU32, 1u),
                out::int_lit(out::IntFormat::DecU32, 0u)))));
        out::VarId borrow_var;
        if (!new_temp(std::move(borrow_expr), &borrow_var)) {
            return false;
        }
        if ((needed & kFlagZf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq, out::var_expr(borrow_var),
                        out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                return false;
            }
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Sf),
                    out::group(out::binary(
                        out::BinaryOp::Ne,
                        out::group(out::binary(
                            out::BinaryOp::Shr, out::var_expr(borrow_var),
                            out::int_lit(out::IntFormat::Dec, 31u))),
                        out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                    out::bool_lit(false)))) {
                return false;
            }
        }
        return append(out::assign(dst_var, out::var_expr(borrow_var)));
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
    if (!new_temp(std::move(result_expr), &result_var)) {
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
                                std::move(cf)))) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Zf),
                out::group(out::binary(
                    out::BinaryOp::Eq, out::var_expr(result_var),
                    out::int_lit(out::IntFormat::DecU32, 0u)))))) {
            return false;
        }
    }
    if ((needed & kFlagSf) != 0) {
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Sf),
                out::group(out::binary(
                    out::BinaryOp::Ne,
                    out::group(out::binary(
                        out::BinaryOp::Shr, out::var_expr(result_var),
                        out::int_lit(out::IntFormat::Dec, 31u))),
                    out::int_lit(out::IntFormat::DecU32, 0u)))))) {
            return false;
        }
    }
    if ((needed & kFlagOf) != 0) {
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Of),
                of_mask_expr(out::var_expr(dst_var), clone_expr(*rhs),
                             out::var_expr(dst_var),
                             out::var_expr(result_var), 0x80000000u)))) {
            return false;
        }
    }
    return append(out::assign(dst_var, out::var_expr(result_var)));
}

bool Lowerer::emit_shift(IntOpKind op, const out::VarId& dst_var, u32 imm,
                         FlagsMask needed) {
    const u32 count = imm & 0x1Fu;
    if (count == 0u) {
        return true;
    }
    out::ExprPtr expression;
    if (op == IntOpKind::Sar) {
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
        return append(out::assign(dst_var, std::move(expression)));
    }
    out::VarId result_var;
    if (!new_temp(std::move(expression), &result_var)) {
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
                                std::move(cf)))) {
            return false;
        }
    }
    if ((needed & kFlagZf) != 0) {
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Zf),
                out::group(out::binary(
                    out::BinaryOp::Eq, out::var_expr(result_var),
                    out::int_lit(out::IntFormat::DecU32, 0u)))))) {
            return false;
        }
    }
    return append(out::assign(dst_var, out::var_expr(result_var)));
}

bool Lowerer::emit_inc(const out::VarId& dst_var, FlagsMask needed) {
    const bool need_sf_of = (needed & (kFlagSf | kFlagOf)) != 0;
    if ((needed & kFlagZf) != 0) {
        out::ExprPtr result_expr = out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::DecU32, 1u)));
        out::VarId result_var;
        if (!new_temp(std::move(result_expr), &result_var)) {
            return false;
        }
        if (!append(out::assign(
                out::flag_var(out::FlagSlot::Zf),
                out::group(out::binary(
                    out::BinaryOp::Eq, out::var_expr(result_var),
                    out::int_lit(out::IntFormat::DecU32, 0u)))))) {
            return false;
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Sf),
                    out::group(out::binary(
                        out::BinaryOp::Ne,
                        out::group(out::binary(
                            out::BinaryOp::Shr, out::var_expr(result_var),
                            out::int_lit(out::IntFormat::Dec, 31u))),
                        out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Of),
                    of_mask_expr(
                        out::var_expr(dst_var),
                        out::int_lit(out::IntFormat::DecU32, 1u),
                        out::var_expr(dst_var),
                        out::var_expr(result_var), 0x80000000u)))) {
                return false;
            }
        }
        return append(out::assign(dst_var, out::var_expr(result_var)));
    } else if (need_sf_of) {
        out::ExprPtr result_expr = out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::DecU32, 1u)));
        out::VarId result_var;
        if (!new_temp(std::move(result_expr), &result_var)) {
            return false;
        }
        if ((needed & kFlagSf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Sf),
                    out::group(out::binary(
                        out::BinaryOp::Ne,
                        out::group(out::binary(
                            out::BinaryOp::Shr, out::var_expr(result_var),
                            out::int_lit(out::IntFormat::Dec, 31u))),
                        out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                return false;
            }
        }
        if ((needed & kFlagOf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Of),
                    of_mask_expr(
                        out::var_expr(dst_var),
                        out::int_lit(out::IntFormat::DecU32, 1u),
                        out::var_expr(dst_var),
                        out::var_expr(result_var), 0x80000000u)))) {
                return false;
            }
        }
        return append(out::assign(dst_var, out::var_expr(result_var)));
    }
    return append(out::assign(
        dst_var,
        out::group(out::binary(
            out::BinaryOp::Add, out::var_expr(dst_var),
            out::int_lit(out::IntFormat::DecU32, 1u)))));
}

bool Lowerer::emit_compare(const ActionNode& node,
                           const LoweringDecision& decision, FlagsMask needed,
                           guest_ea ea) {
    const auto& payload = std::get<action::ComparePayload>(node.payload);
    const u8 width = payload.width_bits;
    if (width != 32 && width != 8) {
        return fail(LoweringErrorKind::kOperandNotValueSource, ea);
    }
    if (payload.lhs.kind != action::ValueKind::GuestGpr ||
        payload.lhs.width_bits != width) {
        return fail(LoweringErrorKind::kOperandNotValueSource, ea);
    }
    if (payload.rhs.width_bits != width) {
        return fail(LoweringErrorKind::kOperandNotValueSource, ea);
    }
    if (payload.rhs.kind != action::ValueKind::Memory) {
        if (!require_direct(decision, ea)) {
            return false;
        }
    }
    out::ExprPtr rhs;
    if (!source_expr_value(payload.rhs, decision, ea, &rhs)) {
        return false;
    }

    if (width == 8) {
        out::ExprPtr lhs = reg8_read_expr(
            static_cast<u8>(payload.lhs.gpr), payload.lhs.byte_offset);
        if (needed == 0u) {
            return true;
        }
        auto masked = [&]() {
            return out::group(out::binary(
                out::BinaryOp::BitAnd, clone_expr(*rhs),
                out::int_lit(out::IntFormat::HexU32, 0xffu)));
        };
        if (payload.kind == action::CompareKind::Cmp) {
            const bool need_result =
                (needed & (kFlagZf | kFlagSf | kFlagOf)) != 0;
            out::VarId result_var;
            if (need_result) {
                out::ExprPtr result_expr = out::group(out::binary(
                    out::BinaryOp::BitAnd,
                    out::group(out::binary(
                        out::BinaryOp::Sub, clone_expr(*lhs), masked())),
                    out::int_lit(out::IntFormat::HexU32, 0xffu)));
                if (!new_temp(std::move(result_expr), &result_var)) {
                    return false;
                }
            }
            if ((needed & kFlagCf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Cf),
                        out::group(out::binary(
                            out::BinaryOp::Lt, clone_expr(*lhs),
                            masked()))))) {
                    return false;
                }
            }
            if ((needed & kFlagZf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Zf),
                        out::group(out::binary(
                            out::BinaryOp::Eq, out::var_expr(result_var),
                            out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                    return false;
                }
            }
            if ((needed & kFlagSf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::BitAnd,
                                out::var_expr(result_var),
                                out::int_lit(out::IntFormat::HexU32, 0x80u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                    return false;
                }
            }
            if ((needed & kFlagOf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Of),
                        of_mask_expr(clone_expr(*lhs), masked(),
                                     clone_expr(*lhs),
                                     out::var_expr(result_var), 0x80u)))) {
                    return false;
                }
            }
        } else {
            const bool need_result = (needed & (kFlagZf | kFlagSf)) != 0;
            out::VarId result_var;
            if (need_result) {
                out::ExprPtr result_expr = out::group(out::binary(
                    out::BinaryOp::BitAnd,
                    out::group(out::binary(
                        out::BinaryOp::BitAnd, clone_expr(*lhs), masked())),
                    out::int_lit(out::IntFormat::HexU32, 0xffu)));
                if (!new_temp(std::move(result_expr), &result_var)) {
                    return false;
                }
            }
            if ((needed & kFlagCf) != 0) {
                if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                        out::bool_lit(false)))) {
                    return false;
                }
            }
            if ((needed & kFlagZf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Zf),
                        out::group(out::binary(
                            out::BinaryOp::Eq, out::var_expr(result_var),
                            out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                    return false;
                }
            }
            if ((needed & kFlagSf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::BitAnd,
                                out::var_expr(result_var),
                                out::int_lit(out::IntFormat::HexU32, 0x80u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                    return false;
                }
            }
            if ((needed & kFlagOf) != 0) {
                if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                        out::bool_lit(false)))) {
                    return false;
                }
            }
        }
        return true;
    }

    const out::VarId dst_var =
        out::guest_reg_var(static_cast<u8>(payload.lhs.gpr));
    if (payload.kind == action::CompareKind::Cmp) {
        if ((needed & kFlagCf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Cf),
                    out::group(out::binary(
                        out::BinaryOp::Lt, out::var_expr(dst_var),
                        clone_expr(*rhs)))))) {
                return false;
            }
        }
        if ((needed & kFlagZf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq, out::var_expr(dst_var),
                        clone_expr(*rhs)))))) {
                return false;
            }
        }
        if ((needed & (kFlagSf | kFlagOf)) != 0) {
            out::VarId result_var;
            out::ExprPtr result_expr = out::group(out::binary(
                out::BinaryOp::Sub, out::var_expr(dst_var),
                clone_expr(*rhs)));
            if (!new_temp(std::move(result_expr), &result_var)) {
                return false;
            }
            if ((needed & kFlagSf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::Shr,
                                out::var_expr(result_var),
                                out::int_lit(out::IntFormat::Dec, 31u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                    return false;
                }
            }
            if ((needed & kFlagOf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Of),
                        of_mask_expr(
                            out::var_expr(dst_var), clone_expr(*rhs),
                            out::var_expr(dst_var),
                            out::var_expr(result_var), 0x80000000u)))) {
                    return false;
                }
            }
        }
    } else {
        if ((needed & kFlagCf) != 0) {
            if (!append(out::assign(out::flag_var(out::FlagSlot::Cf),
                                    out::bool_lit(false)))) {
                return false;
            }
        }
        if ((needed & kFlagZf) != 0) {
            if (!append(out::assign(
                    out::flag_var(out::FlagSlot::Zf),
                    out::group(out::binary(
                        out::BinaryOp::Eq,
                        out::group(out::binary(
                            out::BinaryOp::BitAnd, out::var_expr(dst_var),
                            clone_expr(*rhs))),
                        out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                return false;
            }
        }
        if ((needed & (kFlagSf | kFlagOf)) != 0) {
            out::VarId result_var;
            out::ExprPtr result_expr = out::group(out::binary(
                out::BinaryOp::BitAnd, out::var_expr(dst_var),
                clone_expr(*rhs)));
            if (!new_temp(std::move(result_expr), &result_var)) {
                return false;
            }
            if ((needed & kFlagSf) != 0) {
                if (!append(out::assign(
                        out::flag_var(out::FlagSlot::Sf),
                        out::group(out::binary(
                            out::BinaryOp::Ne,
                            out::group(out::binary(
                                out::BinaryOp::Shr,
                                out::var_expr(result_var),
                                out::int_lit(out::IntFormat::Dec, 31u))),
                            out::int_lit(out::IntFormat::DecU32, 0u)))))) {
                    return false;
                }
            }
            if ((needed & kFlagOf) != 0) {
                if (!append(out::assign(out::flag_var(out::FlagSlot::Of),
                                        out::bool_lit(false)))) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool Lowerer::emit_branch(const ActionNode& node,
                          const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::BranchPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    if (payload.target.value >= action_.blocks.size()) {
        return fail(LoweringErrorKind::kInvalidPlan, ea,
                    "branch target block is out of range");
    }
    out::ExprPtr condition;
    if (!condition_expr(payload.cond, ea, &condition)) {
        return false;
    }
    return append(out::if_goto(
        std::move(condition),
        action_.blocks[payload.target.value].label_ea.value_or(0)));
}

bool Lowerer::emit_jump(const ActionNode& node,
                        const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::JumpPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    if (payload.target.value >= action_.blocks.size()) {
        return fail(LoweringErrorKind::kInvalidPlan, ea,
                    "jump target block is out of range");
    }
    return append(out::goto_stmt(
        action_.blocks[payload.target.value].label_ea.value_or(0)));
}

bool Lowerer::emit_return(const ActionNode& node,
                          const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::ReturnPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    if (payload.ret_imm_bytes != binding_.abi_ret_imm_bytes) {
        fail(LoweringErrorKind::kRetImmMismatch, ea);
        if (error_ != nullptr) {
            error_->ret_imm = payload.ret_imm_bytes;
            error_->abi_ret_imm = binding_.abi_ret_imm_bytes;
        }
        return false;
    }
    out::ExprPtr expression;
    switch (binding_.return_shape) {
        case LoweringReturnShape::I32:
            expression = out::var_expr(
                out::guest_reg_var(static_cast<u8>(Gpr32::Eax)));
            break;
        case LoweringReturnShape::I64:
            expression = out::binary(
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
            break;
        case LoweringReturnShape::Unsupported:
        default:
            return fail(LoweringErrorKind::kReturnKindUnsupported, ea);
    }
    return append(out::return_stmt(std::move(expression)));
}

bool Lowerer::emit_callee_save(const ActionNode& node,
                               const LoweringDecision& decision,
                               guest_ea ea) {
    const auto& payload = std::get<action::CalleeSavedPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    const u8 reg = static_cast<u8>(payload.reg);
    if (!saved_slot_available(reg)) {
        return fail(LoweringErrorKind::kCalleeSavedSaveUnsupported, ea);
    }
    return append(out::assign(out::saved_slot_var(reg),
                              out::var_expr(out::guest_reg_var(reg))));
}

bool Lowerer::emit_callee_restore(const ActionNode& node,
                                  const LoweringDecision& decision,
                                  guest_ea ea) {
    const auto& payload = std::get<action::CalleeSavedPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    const u8 reg = static_cast<u8>(payload.reg);
    if (!saved_slot_available(reg)) {
        return fail(LoweringErrorKind::kCalleeSavedRestoreUnsupported, ea);
    }
    return append(out::assign(out::guest_reg_var(reg),
                              out::var_expr(out::saved_slot_var(reg))));
}

bool Lowerer::emit_abicall(const ActionNode& node,
                           const LoweringDecision& decision, guest_ea ea) {
    const auto& payload = std::get<action::AbiCallPayload>(node.payload);
    if (!require_direct(decision, ea)) {
        return false;
    }
    if (!is_fully_qualified_call_symbol(payload.host_symbol)) {
        return fail(LoweringErrorKind::kCallPlanMissing, ea);
    }
    const u8 result_gpr = static_cast<u8>(payload.result_gpr);
    if (result_gpr >= kGprCount || !local_register_available(result_gpr)) {
        return fail(LoweringErrorKind::kCallReturnRegisterMissing, ea);
    }
    std::vector<out::ExprPtr> arg_exprs;
    arg_exprs.reserve(payload.args.size());
    for (const action::AbiCallArg& arg : payload.args) {
        switch (arg.kind) {
            case action::AbiCallArgKind::Gpr:
            case action::AbiCallArgKind::Reg: {
                const u8 index = static_cast<u8>(arg.gpr);
                if (index >= kGprCount ||
                    !local_register_available(index)) {
                    return fail(LoweringErrorKind::kCallArgUnsupported, ea);
                }
                arg_exprs.push_back(
                    out::var_expr(out::guest_reg_var(index)));
                break;
            }
            case action::AbiCallArgKind::Imm32:
                arg_exprs.push_back(
                    out::int_lit(out::IntFormat::HexFixed8U32, arg.imm));
                break;
            default:
                return fail(LoweringErrorKind::kCallArgUnsupported, ea);
        }
    }
    out::ExprPtr base;
    if (!base_expr(&base)) {
        return false;
    }
    std::vector<out::ExprPtr> call_args;
    call_args.reserve(arg_exprs.size() + 1);
    call_args.push_back(std::move(base));
    for (out::ExprPtr& arg : arg_exprs) {
        call_args.push_back(std::move(arg));
    }
    out::ExprPtr call =
        out::direct_call(payload.host_symbol, std::move(call_args));
    return append(out::assign(out::guest_reg_var(result_gpr),
                              std::move(call)));
}

}  // namespace

bool ActionLowerer::lower(const action::ActionProgram& action,
                          const ActionLoweringFlags& flags,
                          const ActionLoweringPlan& plan,
                          const FunctionLoweringBinding& binding,
                          const P7TerminalSet& terminal_set,
                          out::Function* out, LoweringError* error) const {
    Lowerer lowerer(action, flags, plan, binding, terminal_set, error);
    return lowerer.run(out);
}

}  // namespace age::engine::codegen
