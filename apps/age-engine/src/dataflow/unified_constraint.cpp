#include "dataflow/unified_constraint.h"

namespace age::engine::dataflow::unified {

VarId UnifiedProgram::new_var(std::string name, guest_ea func_ea,
                              AbstractValue initial_val, bool locked,
                              std::string source) {
    const VarId id = static_cast<VarId>(vars.size());
    VarInfo info;
    info.name = std::move(name);
    info.func_ea = func_ea;
    info.initial_val = std::move(initial_val);
    info.locked = locked;
    info.source = std::move(source);
    vars.push_back(std::move(info));
    return id;
}

void UnifiedProgram::lock_var(VarId v, AbstractValue val, std::string source) {
    if (v >= vars.size()) return;
    vars[v].initial_val = std::move(val);
    vars[v].locked = true;
    vars[v].source = std::move(source);
}

RegionStorage& UnifiedProgram::ensure_region(const RegionId& r) {
    return initial_regions[r];
}

void UnifiedProgram::lock_global_slot(std::int64_t addr, AbstractValue val,
                                      u8 width, std::string source) {
    RegionStorage& rs = ensure_region(RegionId::global_data());
    FieldSlot& slot = rs.fields[addr];
    slot.val = std::move(val);
    slot.locked = true;
    slot.width = width;
    slot.sources.insert(std::move(source));
}

FunctionMeta& UnifiedProgram::add_function(guest_ea entry_ea,
                                           AbiSummary initial_abi) {
    auto [it, inserted] = functions.try_emplace(entry_ea);
    it->second.entry_ea = entry_ea;
    if (inserted) {
        it->second.initial_abi = std::move(initial_abi);
    } else {
        join_abi_into(it->second.initial_abi, initial_abi);
    }
    return it->second;
}

void UnifiedProgram::add_flow(guest_ea func_ea, guest_ea ea, VarId dst, VarId src,
                              bool is_backedge) {
    Constraint c;
    c.kind = ConstraintKind::Flow;
    c.func_ea = func_ea;
    c.ea = ea;
    c.dst = dst;
    c.src = src;
    c.is_backedge = is_backedge;
    constraints.push_back(std::move(c));
}

void UnifiedProgram::add_load(guest_ea func_ea, guest_ea ea, VarId dst, VarId base,
                              AccessOffset off, u8 width) {
    Constraint c;
    c.kind = ConstraintKind::Load;
    c.func_ea = func_ea;
    c.ea = ea;
    c.dst = dst;
    c.base = base;
    c.access_offset = off;
    c.width = width;
    constraints.push_back(std::move(c));
}

void UnifiedProgram::add_store(guest_ea func_ea, guest_ea ea, VarId base,
                               AccessOffset off, VarId src, u8 width) {
    Constraint c;
    c.kind = ConstraintKind::Store;
    c.func_ea = func_ea;
    c.ea = ea;
    c.base = base;
    c.access_offset = off;
    c.src = src;
    c.width = width;
    constraints.push_back(std::move(c));
}

void UnifiedProgram::add_offset(guest_ea func_ea, guest_ea ea, VarId dst,
                                VarId base, OffsetExpr off) {
    Constraint c;
    c.kind = ConstraintKind::Offset;
    c.func_ea = func_ea;
    c.ea = ea;
    c.dst = dst;
    c.base = base;
    c.offset_expr = off;
    constraints.push_back(std::move(c));
}

void UnifiedProgram::add_offset_dual(guest_ea func_ea, guest_ea ea, VarId dst,
                                     VarId base1, VarId base2,
                                     std::int64_t disp) {
    Constraint c;
    c.kind = ConstraintKind::Offset;
    c.func_ea = func_ea;
    c.ea = ea;
    c.dst = dst;
    c.base = base1;
    c.opt_base2 = base2;
    c.offset_expr = OffsetExpr::make_const(disp);
    constraints.push_back(std::move(c));
}

void UnifiedProgram::add_call(guest_ea func_ea, guest_ea site_ea, VarId target,
                              std::vector<ArgBinding> arg_map, VarId ret_val,
                              bool is_tail, std::string target_kind,
                              std::optional<emit::RegArgMask> caller_live_regs,
                              u8 passthrough_reg_mask, u8 clobbered_reg_mask) {
    Constraint c;
    c.kind = ConstraintKind::Call;
    c.func_ea = func_ea;
    c.ea = site_ea;
    c.target = target;
    c.arg_map = std::move(arg_map);
    c.ret_val = ret_val;
    c.is_tail = is_tail;
    c.target_kind = std::move(target_kind);
    c.caller_live_regs = caller_live_regs;
    c.passthrough_reg_mask = passthrough_reg_mask;
    c.clobbered_reg_mask = clobbered_reg_mask;
    constraints.push_back(std::move(c));
}

void UnifiedProgram::add_arith(guest_ea func_ea, guest_ea ea, VarId dst,
                               VarId lhs, VarId rhs, ArithOp op) {
    Constraint c;
    c.kind = ConstraintKind::Arith;
    c.func_ea = func_ea;
    c.ea = ea;
    c.dst = dst;
    c.src = lhs;
    c.rhs = rhs;
    c.arith_op = op;
    constraints.push_back(std::move(c));
}

}  // namespace age::engine::dataflow::unified
