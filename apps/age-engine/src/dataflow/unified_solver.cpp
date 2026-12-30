#include "dataflow/unified_solver.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace age::engine::dataflow::unified {

const char* diagnostic_code_name(DiagnosticCode code) noexcept {
    switch (code) {
    case DiagnosticCode::FnPtrArithmetic:       return "fn_ptr_arithmetic";
    case DiagnosticCode::StridedPtrLoop:        return "strided_ptr_loop";
    case DiagnosticCode::IndexedAccessUnknown:  return "indexed_access_unknown";
    case DiagnosticCode::AbiConflict:           return "abi_conflict";
    case DiagnosticCode::MutableGlobalSlot:     return "mutable_global_slot";
    case DiagnosticCode::MissingPromotedRegArg: return "missing_promoted_reg_arg";
    case DiagnosticCode::PtrSetOverflow:        return "ptrset_overflow";
    case DiagnosticCode::TargetsOverflow:       return "targets_overflow";
    case DiagnosticCode::RoundLimitReached:     return "round_limit_reached";
    }
    return "unknown";
}

namespace {

std::string format_hex_u32(u32 v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", v);
    return buf;
}

bool is_offset_written(const std::vector<AccessOffset>& written,
                       const AccessOffset& query) noexcept {
    for (const auto& w : written) {
        if (matches(query, w)) return true;
    }
    return false;
}

void record_written_global(std::vector<AccessOffset>& written,
                           const AccessOffset& off) {
    for (const auto& existing : written) {
        if (existing == off) return;
    }
    written.push_back(off);
}

AbstractValue eval_arith_value(const AbstractValue& lhs,
                               const AbstractValue& rhs,
                               ArithOp op,
                               const SolverConfig& cfg) {
    if (lhs.is_bottom() || rhs.is_bottom()) {
        return AbstractValue::make_bottom();
    }
    if (lhs.is_top || rhs.is_top) {
        return AbstractValue::make_top();
    }
    // FnPtr arithmetic degrades to Top (design.md §2.5).
    if (lhs.has_fn() || rhs.has_fn()) {
        return AbstractValue::make_top();
    }
    // Exact constant folding when both operands are small ConstVal sets.
    if (!lhs.has_scalar && !rhs.has_scalar &&
        !lhs.ptrs.size() && !rhs.ptrs.size() &&
        !lhs.consts.empty() && !rhs.consts.empty() &&
        lhs.consts.size() * rhs.consts.size() <= cfg.max_const_vals) {
        std::set<u32> out;
        bool folded = true;
        for (u32 a : lhs.consts) {
            for (u32 b : rhs.consts) {
                switch (op) {
                case ArithOp::Add: out.insert(a + b); break;
                case ArithOp::Sub: out.insert(a - b); break;
                case ArithOp::Mul: out.insert(a * b); break;
                case ArithOp::And: out.insert(a & b); break;
                case ArithOp::Or:  out.insert(a | b); break;
                case ArithOp::Xor: out.insert(a ^ b); break;
                case ArithOp::Shl: out.insert(b < 32 ? (a << b) : 0u); break;
                case ArithOp::Shr: out.insert(b < 32 ? (a >> b) : 0u); break;
                case ArithOp::Div:
                    if (b == 0) {
                        folded = false;
                    } else {
                        out.insert(a / b);
                    }
                    break;
                case ArithOp::Not: out.insert(~a); break;
                case ArithOp::Neg: out.insert(0u - a); break;
                case ArithOp::Sar:
                    out.insert(b < 32 ? static_cast<u32>(static_cast<std::int32_t>(a) >> b)
                                      : ((a & 0x80000000u) ? 0xFFFFFFFFu : 0u));
                    break;
                case ArithOp::Other:
                    folded = false;
                    break;
                }
                if (!folded) break;
            }
            if (!folded) break;
        }
        if (folded && !out.empty()) {
            return AbstractValue::make_consts(std::move(out), cfg.max_const_vals);
        }
    }
    return AbstractValue::make_scalar();
}

struct SolverState {
    std::vector<AbstractValue> vals;
    std::vector<Demand> dems;
    std::map<RegionId, RegionStorage> regions;
    std::map<guest_ea, AbiSummary> func_abis;
    std::set<guest_ea> abi_locked_conflicts;
};

struct PassOutcome {
    std::size_t iters = 0;
    bool hit_iter_limit = false;
    std::set<std::int64_t> injected_data_slots;
};

PassOutcome run_fixpoint_pass(
    const UnifiedProgram& program,
    const GlobalMemoryOracle& oracle,
    const SolverConfig& cfg,
    bool is_pass2,
    SolverState& st,
    std::vector<AccessOffset>& written_global_slots,
    const std::set<std::int64_t>& retracted_global_slots) {
    PassOutcome outcome;

    const std::size_t n_constraints = program.constraints.size();
    std::deque<std::size_t> worklist;
    std::vector<bool> in_queue(n_constraints, false);

    // Fine-grained reverse dependency indexes (zero whole-program wakeups).
    struct ConstraintIdSet {
        std::vector<std::size_t> ids;
        std::unordered_set<std::size_t> seen;
        void add(std::size_t ci) {
            if (seen.insert(ci).second) ids.push_back(ci);
        }
    };

    std::vector<std::vector<std::size_t>> var_users(program.vars.size());
    std::map<RegionId, ConstraintIdSet> loads_by_region;
    std::map<RegionId, ConstraintIdSet> stores_by_region;
    std::map<RegionId, ConstraintIdSet> loads_by_nonconst;
    std::map<RegionId, ConstraintIdSet> stores_by_nonconst;
    std::map<RegionId, std::unordered_map<std::int64_t, ConstraintIdSet>> loads_by_const;
    std::map<RegionId, std::unordered_map<std::int64_t, ConstraintIdSet>> stores_by_const;
    std::unordered_map<guest_ea, ConstraintIdSet> calls_by_callee;

    auto add_user = [&](VarId v, std::size_t ci) {
        if (v != kInvalidVar && v < var_users.size()) {
            var_users[v].push_back(ci);
        }
    };

    for (std::size_t ci = 0; ci < n_constraints; ++ci) {
        const Constraint& c = program.constraints[ci];
        add_user(c.dst, ci);
        add_user(c.src, ci);
        add_user(c.rhs, ci);
        add_user(c.base, ci);
        add_user(c.opt_base2, ci);
        add_user(c.target, ci);
        add_user(c.ret_val, ci);
        if (c.kind == ConstraintKind::Call && c.is_tail &&
            c.ret_val == kInvalidVar && c.func_ea != 0) {
            if (auto caller_it = program.functions.find(c.func_ea);
                caller_it != program.functions.end() &&
                caller_it->second.ret_var != kInvalidVar) {
                add_user(caller_it->second.ret_var, ci);
            }
        }
        for (const auto& ab : c.arg_map) {
            add_user(ab.src_var, ci);
        }
        if (c.kind == ConstraintKind::Call && c.target != kInvalidVar &&
            c.target < st.vals.size()) {
            for (guest_ea callee_ea : st.vals[c.target].fn_targets) {
                calls_by_callee[callee_ea].add(ci);
            }
        }
    }

    auto enqueue = [&](std::size_t ci) {
        if (ci < n_constraints && !in_queue[ci]) {
            in_queue[ci] = true;
            worklist.push_back(ci);
        }
    };
    auto wake_var = [&](VarId v) {
        if (v == kInvalidVar || v >= var_users.size()) return;
        for (std::size_t ci : var_users[v]) {
            enqueue(ci);
        }
    };
    auto register_mem_access = [&](bool is_load, const RegionId& r,
                                   const AccessOffset& slot_off, std::size_t ci) {
        if (is_load) {
            loads_by_region[r].add(ci);
            if (slot_off.kind == AccessOffsetKind::Const) {
                loads_by_const[r][slot_off.base_c].add(ci);
            } else {
                loads_by_nonconst[r].add(ci);
            }
        } else {
            stores_by_region[r].add(ci);
            if (slot_off.kind == AccessOffsetKind::Const) {
                stores_by_const[r][slot_off.base_c].add(ci);
            } else {
                stores_by_nonconst[r].add(ci);
            }
        }
    };
    auto wake_region_slot = [&](const RegionId& r, std::int64_t off) {
        if (auto rit = loads_by_const.find(r); rit != loads_by_const.end()) {
            if (auto oit = rit->second.find(off); oit != rit->second.end()) {
                for (std::size_t ci : oit->second.ids) enqueue(ci);
            }
        }
        if (auto rit = stores_by_const.find(r); rit != stores_by_const.end()) {
            if (auto oit = rit->second.find(off); oit != rit->second.end()) {
                for (std::size_t ci : oit->second.ids) enqueue(ci);
            }
        }
        if (auto rit = loads_by_nonconst.find(r); rit != loads_by_nonconst.end()) {
            for (std::size_t ci : rit->second.ids) enqueue(ci);
        }
        if (auto rit = stores_by_nonconst.find(r); rit != stores_by_nonconst.end()) {
            for (std::size_t ci : rit->second.ids) enqueue(ci);
        }
    };
    auto wake_region_mem = [&](const RegionId& r) {
        if (auto rit = loads_by_region.find(r); rit != loads_by_region.end()) {
            for (std::size_t ci : rit->second.ids) enqueue(ci);
        }
        if (auto rit = stores_by_region.find(r); rit != stores_by_region.end()) {
            for (std::size_t ci : rit->second.ids) enqueue(ci);
        }
    };
    auto wake_callee_calls = [&](guest_ea callee_ea) {
        if (auto it = calls_by_callee.find(callee_ea); it != calls_by_callee.end()) {
            for (std::size_t ci : it->second.ids) enqueue(ci);
        }
    };

    auto abi_lookup = [&](guest_ea ea) -> AbiSummary {
        auto it = st.func_abis.find(ea);
        if (it != st.func_abis.end()) return it->second;
        return {};
    };

    auto update_var_val = [&](VarId v, const AbstractValue& add) -> bool {
        if (v == kInvalidVar || v >= st.vals.size()) return false;
        if (program.vars[v].locked) return false;
        bool changed = join_value_into(st.vals[v], add, cfg);
        // Immediately apply demand-driven zero-pollution promotion.
        const AbstractValue promoted =
            promote_value_by_demand(st.vals[v], st.dems[v], oracle, abi_lookup, cfg);
        if (join_value_into(st.vals[v], promoted, cfg)) {
            changed = true;
        }
        if (changed) {
            wake_var(v);
        }
        return changed;
    };

    auto update_var_dem = [&](VarId v, const Demand& dem) -> bool {
        if (v == kInvalidVar || v >= st.dems.size()) return false;
        bool changed = join_demand_into(st.dems[v], dem, cfg.max_stack_arg_bytes);
        // Demand arrival can promote ConstVal -> FnPtr / PtrSet.
        if (!program.vars[v].locked) {
            const AbstractValue promoted =
                promote_value_by_demand(st.vals[v], st.dems[v], oracle, abi_lookup, cfg);
            if (join_value_into(st.vals[v], promoted, cfg)) {
                changed = true;
                wake_var(v);
            }
        }
        if (changed) {
            wake_var(v);
        }
        return changed;
    };

    auto update_func_abi = [&](guest_ea func_ea, const AbiSummary& add) -> bool {
        auto& dst = st.func_abis[func_ea];
        const AbiJoinResult res = join_abi_into(dst, add, cfg.max_stack_arg_bytes);
        if (res.locked_conflict) {
            st.abi_locked_conflicts.insert(func_ea);
        }
        if (res.changed) {
            wake_callee_calls(func_ea);
        }
        return res.changed;
    };

    // Helper: inject a GlobalData slot from PE oracle if permitted in current pass.
    auto maybe_inject_global_slot = [&](std::int64_t addr_i64, u8 width) {
        if (addr_i64 < 0 || addr_i64 > 0xFFFFFFFFLL) return;
        const guest_ea addr = static_cast<guest_ea>(addr_i64);
        RegionStorage& rs = st.regions[RegionId::global_data()];
        auto it = rs.fields.find(addr_i64);
        if (it != rs.fields.end() && it->second.locked) {
            // Never overwrite locked (e.g., IAT pre-seed) slots.
            return;
        }
        const bool ro = oracle.is_readonly(addr);
        if (!ro) {
            if (!is_pass2) return;
            if (retracted_global_slots.count(addr_i64)) return;
            if (is_offset_written(written_global_slots, AccessOffset::make_const(addr_i64))) {
                return;
            }
        }
        AbstractValue injected = AbstractValue::make_bottom();
        if (width == 4) {
            auto v = oracle.read_u32(addr);
            if (!v.has_value()) return;
            injected = AbstractValue::make_const(*v);
        } else if (width == 2) {
            if (!oracle.read_u16(addr).has_value()) return;
            injected = AbstractValue::make_scalar();
        } else if (width == 1) {
            if (!oracle.read_u8(addr).has_value()) return;
            injected = AbstractValue::make_scalar();
        } else {
            // width == 8: scalar
            if (!oracle.read_u32(addr).has_value()) return;
            injected = AbstractValue::make_scalar();
        }
        FieldSlot& slot = rs.fields[addr_i64];
        bool changed = join_value_into(slot.val, injected, cfg);
        if (changed) {
            slot.sources.insert(ro ? "pe_ro" : "pe_data");
            if (slot.width < width) slot.width = width;
            // Also promote if demand already exists on slot.
            const AbstractValue promoted =
                promote_value_by_demand(slot.val, slot.dem, oracle, abi_lookup, cfg);
            join_value_into(slot.val, promoted, cfg);
        }
        if (!ro) {
            outcome.injected_data_slots.insert(addr_i64);
        }
    };

    // Seed all constraints into the worklist once.
    for (std::size_t ci = 0; ci < n_constraints; ++ci) {
        enqueue(ci);
    }

    // Scale default 500k worklist cap up proportionally on large programs,
    // while honoring explicit small caps used by tests / CLI.
    const std::size_t effective_max_iters =
        (cfg.max_worklist_iters == 500000)
            ? std::max<std::size_t>(5000000, n_constraints * 10)
            : cfg.max_worklist_iters;

    while (!worklist.empty()) {
        if (outcome.iters >= effective_max_iters) {
            outcome.hit_iter_limit = true;
            break;
        }
        ++outcome.iters;
        const std::size_t ci = worklist.front();
        worklist.pop_front();
        in_queue[ci] = false;

        const Constraint& c = program.constraints[ci];
        switch (c.kind) {
        case ConstraintKind::Flow: {
            if (c.dst != kInvalidVar && c.src != kInvalidVar) {
                update_var_val(c.dst, st.vals[c.src]);
                update_var_dem(c.src, st.dems[c.dst]);
            }
            break;
        }

        case ConstraintKind::Offset: {
            if (c.dst == kInvalidVar || c.base == kInvalidVar) break;
            if (c.opt_base2 != kInvalidVar) {
                // Dual-register scale==1: lea dst, [r1 + r2 + disp].
                const std::int64_t disp =
                    (c.offset_expr.kind == OffsetKind::Const) ? c.offset_expr.c : 0;
                const AbstractValue res =
                    apply_offset_dual(st.vals[c.base], st.vals[c.opt_base2], disp, cfg);
                update_var_val(c.dst, res);
                // Backward UsedAsPtr on dual reg when disp is Const.
                if (st.dems[c.dst].as_ptr) {
                    if (st.vals[c.base].has_ptr()) {
                        update_var_dem(c.base, Demand::used_as_ptr());
                    }
                    if (st.vals[c.opt_base2].has_ptr()) {
                        update_var_dem(c.opt_base2, Demand::used_as_ptr());
                    }
                }
            } else {
                const AbstractValue res =
                    apply_offset(st.vals[c.base], c.offset_expr, cfg);
                update_var_val(c.dst, res);
                // Backward UsedAsPtr supports Const and Congruent offsets (v2.1 §2.3).
                if (st.dems[c.dst].as_ptr &&
                    (c.offset_expr.kind == OffsetKind::Const ||
                     c.offset_expr.kind == OffsetKind::Congruent)) {
                    update_var_dem(c.base, Demand::used_as_ptr());
                }
            }
            break;
        }

        case ConstraintKind::Arith: {
            if (c.dst == kInvalidVar || c.src == kInvalidVar) break;
            const AbstractValue lhs = st.vals[c.src];
            const AbstractValue rhs =
                (c.rhs != kInvalidVar) ? st.vals[c.rhs] : AbstractValue::make_bottom();
            const AbstractValue res = (c.rhs != kInvalidVar)
                                          ? eval_arith_value(lhs, rhs, c.arith_op, cfg)
                                          : eval_arith_value(lhs, AbstractValue::make_const(0),
                                                             c.arith_op, cfg);
            update_var_val(c.dst, res);
            break;
        }

        case ConstraintKind::Load: {
            if (c.base == kInvalidVar || c.dst == kInvalidVar) break;
            update_var_dem(c.base, Demand::used_as_ptr());
            const AbstractValue& bval = st.vals[c.base];
            if (bval.is_top) {
                update_var_val(c.dst, AbstractValue::make_top());
                break;
            }
            for (const auto& [r, b_off] : bval.ptrs) {
                auto slot_off_opt = add_access_offset(b_off, c.access_offset);
                if (!slot_off_opt.has_value()) continue;
                const AccessOffset& slot_off = *slot_off_opt;
                register_mem_access(/*is_load=*/true, r, slot_off, ci);

                RegionStorage& rs = st.regions[r];
                const bool is_global = (r.kind == RegionKind::GlobalData);

                if (slot_off.kind == AccessOffsetKind::Const) {
                    update_size_hint(rs, slot_off.base_c, c.width);
                    if (is_global) {
                        maybe_inject_global_slot(slot_off.base_c, c.width);
                    }
                    AbstractValue loaded = AbstractValue::make_bottom();
                    auto fit = rs.fields.find(slot_off.base_c);
                    if (fit != rs.fields.end()) {
                        FieldSlot& slot = fit->second;
                        if (join_demand_into(slot.dem, st.dems[c.dst],
                                             cfg.max_stack_arg_bytes)) {
                            if (!slot.locked) {
                                const AbstractValue prom = promote_value_by_demand(
                                    slot.val, slot.dem, oracle, abi_lookup, cfg);
                                join_value_into(slot.val, prom, cfg);
                            }
                            wake_region_slot(r, slot_off.base_c);
                        }
                        if (c.width == 4) {
                            join_value_into(loaded, effective_slot_value(slot, cfg), cfg);
                        } else {
                            join_value_into(loaded, AbstractValue::make_scalar(), cfg);
                        }
                    }
                    // Also merge matching strided_writes entries.
                    for (auto& sw : rs.strided_writes) {
                        if (matches(slot_off, sw.acc_off)) {
                            if (c.width == 4) {
                                join_value_into(loaded, sw.val, cfg);
                            } else {
                                join_value_into(loaded, AbstractValue::make_scalar(), cfg);
                            }
                            for (VarId sv : sw.source_vars) {
                                update_var_dem(sv, st.dems[c.dst]);
                            }
                        }
                    }
                    update_var_val(c.dst, loaded);
                } else {
                    // StridedRange / Congruent / Any.
                    // GlobalData: only inject bounded StridedRange (NEVER unbounded/Congruent/Any!).
                    if (is_global &&
                        slot_off.kind == AccessOffsetKind::StridedRange &&
                        slot_off.has_max) {
                        std::size_t expanded = 0;
                        std::int64_t cur = slot_off.base_c;
                        while (cur <= slot_off.max_c &&
                               expanded < cfg.max_bounded_range_expand) {
                            maybe_inject_global_slot(cur, c.width);
                            ++expanded;
                            if (abs_diff_i64(slot_off.max_c, cur) < slot_off.s) break;
                            cur = add_i64_wrap(cur, static_cast<std::int64_t>(slot_off.s));
                        }
                    }

                    AbstractValue loaded = AbstractValue::make_bottom();
                    for (auto& [fc, slot] : rs.fields) {
                        if (!matches(slot_off, AccessOffset::make_const(fc))) continue;
                        if (join_demand_into(slot.dem, st.dems[c.dst],
                                             cfg.max_stack_arg_bytes)) {
                            if (!slot.locked) {
                                const AbstractValue prom = promote_value_by_demand(
                                    slot.val, slot.dem, oracle, abi_lookup, cfg);
                                join_value_into(slot.val, prom, cfg);
                            }
                            wake_region_slot(r, fc);
                        }
                        if (c.width == 4) {
                            join_value_into(loaded, effective_slot_value(slot, cfg), cfg);
                        } else {
                            join_value_into(loaded, AbstractValue::make_scalar(), cfg);
                        }
                    }
                    for (auto& sw : rs.strided_writes) {
                        if (!matches(slot_off, sw.acc_off)) continue;
                        if (c.width == 4) {
                            join_value_into(loaded, sw.val, cfg);
                        } else {
                            join_value_into(loaded, AbstractValue::make_scalar(), cfg);
                        }
                        for (VarId sv : sw.source_vars) {
                            update_var_dem(sv, st.dems[c.dst]);
                        }
                    }
                    update_var_val(c.dst, loaded);
                }
            }
            break;
        }

        case ConstraintKind::Store: {
            if (c.base == kInvalidVar || c.src == kInvalidVar) break;
            update_var_dem(c.base, Demand::used_as_ptr());
            const AbstractValue& bval = st.vals[c.base];
            // CRITICAL (v2.1 §3.2): Store(Top, ...) MUST NOT inject Any into
            // written_global_slots!
            if (bval.is_top) {
                break;
            }
            for (const auto& [r, b_off] : bval.ptrs) {
                auto slot_off_opt = add_access_offset(b_off, c.access_offset);
                if (!slot_off_opt.has_value()) continue;
                const AccessOffset& slot_off = *slot_off_opt;
                register_mem_access(/*is_load=*/false, r, slot_off, ci);

                RegionStorage& rs = st.regions[r];
                if (r.kind == RegionKind::GlobalData) {
                    record_written_global(written_global_slots, slot_off);
                }

                if (slot_off.kind == AccessOffsetKind::Const) {
                    update_size_hint(rs, slot_off.base_c, c.width);
                    const bool is_partial_or_unaligned =
                        (c.width != 4) || (emod(slot_off.base_c, 4u) != 0);

                    if (is_partial_or_unaligned) {
                        auto changed_slots = mark_partial_write_overlapping(
                            rs, slot_off.base_c, c.width, cfg);
                        for (std::int64_t ch_off : changed_slots) {
                            wake_region_slot(r, ch_off);
                        }
                    } else {
                        FieldSlot& slot = rs.fields[slot_off.base_c];
                        if (!slot.locked) {
                            bool changed = join_value_into(slot.val, st.vals[c.src], cfg);
                            // Enforce order-independent has_partial_write confluence invariant!
                            if (slot.has_partial_write) {
                                const AbstractValue eff = effective_slot_value(slot, cfg);
                                if (join_value_into(slot.val, eff, cfg)) {
                                    changed = true;
                                }
                            }
                            const AbstractValue prom = promote_value_by_demand(
                                slot.val, slot.dem, oracle, abi_lookup, cfg);
                            if (join_value_into(slot.val, prom, cfg)) {
                                changed = true;
                            }
                            if (changed) {
                                slot.sources.insert("store");
                                wake_region_slot(r, slot_off.base_c);
                            }
                        }
                        // Propagate slot demand back to src.
                        update_var_dem(c.src, slot.dem);
                    }
                } else {
                    // StridedRange / Congruent / Any write goes into strided_writes overlay.
                    AbstractValue wval = (c.width == 4)
                                             ? st.vals[c.src]
                                             : AbstractValue::make_scalar();
                    if (c.width != 4) {
                        for (auto& [fc, slot] : rs.fields) {
                            const u8 slot_w = slot.width > 0 ? slot.width : 4;
                            bool overlaps = false;
                            for (u8 delta = 0; delta < slot_w; ++delta) {
                                if (matches(slot_off, AccessOffset::make_const(
                                                          add_i64_wrap(fc, delta)))) {
                                    overlaps = true;
                                    break;
                                }
                            }
                            if (!overlaps) continue;
                            bool slot_changed = false;
                            if (!slot.has_partial_write) {
                                slot.has_partial_write = true;
                                slot_changed = true;
                            }
                            if (!slot.locked) {
                                const AbstractValue eff = effective_slot_value(slot, cfg);
                                if (join_value_into(slot.val, eff, cfg)) {
                                    slot_changed = true;
                                }
                            }
                            if (slot_changed) {
                                wake_region_slot(r, fc);
                            }
                        }
                    }
                    bool found = false;
                    for (auto& sw : rs.strided_writes) {
                        if (sw.acc_off == slot_off && sw.width == c.width) {
                            bool changed = join_value_into(sw.val, wval, cfg);
                            if (std::find(sw.source_vars.begin(), sw.source_vars.end(),
                                          c.src) == sw.source_vars.end()) {
                                sw.source_vars.push_back(c.src);
                                changed = true;
                            }
                            if (changed) {
                                wake_region_mem(r);
                            }
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        StridedWriteEntry entry;
                        entry.acc_off = slot_off;
                        entry.val = std::move(wval);
                        entry.width = c.width;
                        entry.source_vars.push_back(c.src);
                        entry.sources.insert("strided_store");
                        rs.strided_writes.push_back(std::move(entry));
                        wake_region_mem(r);
                    }
                }
            }
            break;
        }

        case ConstraintKind::Call: {
            if (c.target == kInvalidVar) break;
            // Establish backward UsedAsFnPtr demand on target.
            AbiSummary site_req;
            if (c.caller_eax_consumed) {
                site_req.return_kind = ReturnKindLat::U32;
            }
            update_var_dem(c.target, Demand::used_as_fn_ptr(site_req));

            // Effective return var: for normal calls this is c.ret_val; for
            // tail calls with ret_val == kInvalidVar it is caller's ret_var.
            VarId eff_ret_var = c.ret_val;
            if (eff_ret_var == kInvalidVar && c.is_tail && c.func_ea != 0) {
                if (auto caller_it = program.functions.find(c.func_ea);
                    caller_it != program.functions.end()) {
                    eff_ret_var = caller_it->second.ret_var;
                }
            }

            const AbstractValue& tval = st.vals[c.target];
            if (tval.is_top) {
                if (eff_ret_var != kInvalidVar) {
                    update_var_val(eff_ret_var, AbstractValue::make_top());
                }
                break;
            }

            // Collect candidate ABI view & dynamically register calls_by_callee.
            AbiSummary call_abi;
            emit::RegArgMask callee_req_mask = emit::RegArgMask::None;
            bool any_external_or_nobody = false;
            for (guest_ea callee_ea : tval.fn_targets) {
                calls_by_callee[callee_ea].add(ci);
                const AbiSummary callee_abi = abi_lookup(callee_ea);
                join_abi_into(call_abi, callee_abi, cfg.max_stack_arg_bytes);
                callee_req_mask = callee_req_mask | callee_abi.reg_arg_mask;

                auto fit = program.functions.find(callee_ea);
                if (fit != program.functions.end()) {
                    const FunctionMeta& fmeta = fit->second;
                    // Directed caller -> callee arg propagation.
                    for (const auto& ab : c.arg_map) {
                        if (ab.src_var == kInvalidVar) continue;
                        if (ab.reg.has_value()) {
                            // CRITICAL (design.md §2.4): register arg gating by callee reg_arg_mask!
                            const emit::RegArgMask bit = reg_arg_bit(*ab.reg);
                            if (bit != emit::RegArgMask::None &&
                                emit::has_reg_arg(callee_abi.reg_arg_mask, bit)) {
                                auto rit = fmeta.entry_regs.find(*ab.reg);
                                if (rit != fmeta.entry_regs.end()) {
                                    update_var_val(rit->second, st.vals[ab.src_var]);
                                    update_var_dem(ab.src_var, st.dems[rit->second]);
                                }
                            }
                        } else if (ab.stack_off.has_value()) {
                            auto sit = fmeta.entry_stack_args.find(*ab.stack_off);
                            if (sit != fmeta.entry_stack_args.end()) {
                                update_var_val(sit->second, st.vals[ab.src_var]);
                                update_var_dem(ab.src_var, st.dems[sit->second]);
                            }
                        }
                    }
                    // Directed callee -> caller return value propagation.
                    if (fmeta.ret_var != kInvalidVar) {
                        if (eff_ret_var != kInvalidVar) {
                            update_var_val(eff_ret_var, st.vals[fmeta.ret_var]);
                            update_var_dem(fmeta.ret_var, st.dems[eff_ret_var]);
                        }
                    } else {
                        // External/IAT/host-override stub (added to program.functions
                        // without a body or ret_var).
                        any_external_or_nobody = true;
                    }
                } else {
                    any_external_or_nobody = true;
                }
            }

            // v2.3 (§2.2): Demand-driven HeapOrParam(site_id) allocation for
            // external / no-body call return values used as pointers.
            if (any_external_or_nobody && eff_ret_var != kInvalidVar &&
                st.dems[eff_ret_var].as_ptr) {
                const std::uint64_t site_id =
                    (c.ea != 0)
                        ? static_cast<std::uint64_t>(c.ea)
                        : ((std::uint64_t{1} << 48) |
                           static_cast<std::uint64_t>(eff_ret_var));
                update_var_val(
                    eff_ret_var,
                    AbstractValue::make_ptr(RegionId::heap_or_param(site_id),
                                            OffsetExpr::make_const(0)));
            }

            // v2.2: Normal-call entry-register passthrough promotion (is_tail == false):
            // monotonically promote caller.abi.reg_arg_mask |= (callee_req & passthrough).
            // If caller.abi.reg_arg_mask is locked and conflicts, update_func_abi does
            // NOT overwrite it and records abi_locked_conflicts; post-fixpoint
            // diagnostics emit missing_promoted_reg_arg.
            if (!c.is_tail && c.func_ea != 0 && c.passthrough_reg_mask != 0 &&
                !tval.fn_targets.empty()) {
                const u8 promote_bits = static_cast<u8>(
                    static_cast<u8>(callee_req_mask) & c.passthrough_reg_mask);
                if (promote_bits != 0) {
                    AbiSummary promote_abi;
                    promote_abi.reg_arg_mask = static_cast<emit::RegArgMask>(promote_bits);
                    update_func_abi(c.func_ea, promote_abi);
                }
            }

            // Tail call: propagate FULL callee AbiSummary back into current caller function!
            if (c.is_tail && c.func_ea != 0 && !tval.fn_targets.empty()) {
                update_func_abi(c.func_ea, call_abi);
            }
            break;
        }
        }
    }

    return outcome;
}

bool st_has_fn(const std::vector<AbstractValue>& vals, VarId v) noexcept {
    return v != kInvalidVar && v < vals.size() && vals[v].has_fn();
}

void collect_diagnostics(const UnifiedProgram& program,
                         const GlobalMemoryOracle& oracle,
                         const SolverResult& result,
                         const std::set<guest_ea>& abi_locked_conflicts,
                         bool hit_round_limit,
                         std::vector<Diagnostic>& out) {
    // Emit all 9 diagnostic codes deterministically in post-fixpoint read-only pass.

    // 1. fn_ptr_arithmetic, 2. strided_ptr_loop, 3. indexed_access_unknown,
    // 5. mutable_global_slot, 6. missing_promoted_reg_arg.
    for (const Constraint& c : program.constraints) {
        if (c.kind == ConstraintKind::Offset) {
            bool has_fn = st_has_fn(result.var_vals, c.base) ||
                          st_has_fn(result.var_vals, c.opt_base2);
            if (has_fn) {
                out.push_back({DiagnosticCode::FnPtrArithmetic, c.func_ea, c.ea,
                               "", format_offset(c.offset_expr),
                               "Offset operand holds FnPtr"});
            }
        } else if (c.kind == ConstraintKind::Arith) {
            if (st_has_fn(result.var_vals, c.src) ||
                st_has_fn(result.var_vals, c.rhs)) {
                out.push_back({DiagnosticCode::FnPtrArithmetic, c.func_ea, c.ea,
                               "", "", "Arith operand holds FnPtr"});
            }
        } else if (c.kind == ConstraintKind::Flow && c.is_backedge) {
            if (c.dst != kInvalidVar && c.dst < result.var_vals.size()) {
                for (const auto& [r, off] : result.var_vals[c.dst].ptrs) {
                    if (off.kind == OffsetKind::Congruent) {
                        out.push_back({DiagnosticCode::StridedPtrLoop, c.func_ea, c.ea,
                                       format_region(r), format_offset(off),
                                       "loop backedge converged to congruent offset"});
                    }
                }
            }
        } else if (c.kind == ConstraintKind::Load) {
            if (c.base == kInvalidVar || c.base >= result.var_vals.size()) continue;
            const auto& bval = result.var_vals[c.base];
            for (const auto& [r, b_off] : bval.ptrs) {
                auto slot_off_opt = add_access_offset(b_off, c.access_offset);
                if (!slot_off_opt.has_value()) continue;
                const AccessOffset& slot_off = *slot_off_opt;

                if (r.kind == RegionKind::GlobalData) {
                    if (slot_off.kind == AccessOffsetKind::Const) {
                        if (slot_off.base_c >= 0 &&
                            slot_off.base_c <= 0xFFFFFFFFLL &&
                            !oracle.is_readonly(static_cast<guest_ea>(slot_off.base_c)) &&
                            is_offset_written(result.written_global_slots, slot_off)) {
                            bool is_locked = false;
                            if (auto rit = result.regions.find(r); rit != result.regions.end()) {
                                if (auto fit = rit->second.fields.find(slot_off.base_c);
                                    fit != rit->second.fields.end() && fit->second.locked) {
                                    is_locked = true;
                                }
                            }
                            if (!is_locked) {
                                out.push_back({DiagnosticCode::MutableGlobalSlot, c.func_ea, c.ea,
                                               format_region(r), format_access_offset(slot_off),
                                               "global slot is written; PE initial value rejected"});
                            }
                        }
                    } else {
                        // Non-const global read: check if any matching slot exists.
                        bool any_match = false;
                        auto rit = result.regions.find(r);
                        if (rit != result.regions.end()) {
                            for (const auto& [fc, _] : rit->second.fields) {
                                if (matches(slot_off, AccessOffset::make_const(fc))) {
                                    any_match = true;
                                    break;
                                }
                            }
                            if (!any_match) {
                                for (const auto& sw : rit->second.strided_writes) {
                                    if (matches(slot_off, sw.acc_off)) {
                                        any_match = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (!any_match) {
                            out.push_back({DiagnosticCode::IndexedAccessUnknown, c.func_ea, c.ea,
                                           format_region(r), format_access_offset(slot_off),
                                           "unbounded/unmatched global indexed load"});
                        }
                    }
                } else if (slot_off.kind != AccessOffsetKind::Const) {
                    bool any_match = false;
                    auto rit = result.regions.find(r);
                    if (rit != result.regions.end()) {
                        for (const auto& [fc, _] : rit->second.fields) {
                            if (matches(slot_off, AccessOffset::make_const(fc))) {
                                any_match = true;
                                break;
                            }
                        }
                        if (!any_match) {
                            for (const auto& sw : rit->second.strided_writes) {
                                if (matches(slot_off, sw.acc_off)) {
                                    any_match = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (!any_match) {
                        out.push_back({DiagnosticCode::IndexedAccessUnknown, c.func_ea, c.ea,
                                       format_region(r), format_access_offset(slot_off),
                                       "indexed load has no matching slot"});
                    }
                }
            }
        } else if (c.kind == ConstraintKind::Call) {
            if (c.target == kInvalidVar || c.target >= result.var_vals.size()) continue;
            const auto& tval = result.var_vals[c.target];
            if (!c.caller_live_regs.has_value() && c.passthrough_reg_mask == 0 &&
                c.clobbered_reg_mask == 0) {
                continue;
            }
            const u8 live = c.caller_live_regs.has_value()
                                ? static_cast<u8>(*c.caller_live_regs)
                                : 0u;
            const u8 passthrough = c.passthrough_reg_mask;
            const u8 clobbered = c.clobbered_reg_mask;
            const auto caller_ait = result.func_abis.find(c.func_ea);
            const bool caller_has_abi = (caller_ait != result.func_abis.end());
            const u8 caller_mask =
                caller_has_abi ? static_cast<u8>(caller_ait->second.reg_arg_mask) : 0u;
            const bool caller_mask_locked =
                caller_has_abi && caller_ait->second.locks.reg_arg_mask;

            for (guest_ea callee_ea : tval.fn_targets) {
                auto ait = result.func_abis.find(callee_ea);
                if (ait == result.func_abis.end()) continue;
                const u8 req = static_cast<u8>(ait->second.reg_arg_mask);
                // Legal entry passthrough (when not conflicting with locked
                // caller signature) and explicit caller assignments do NOT warn.
                u8 missing = static_cast<u8>(req & ~(live | passthrough));
                const u8 pt_req = static_cast<u8>(req & passthrough);
                const bool locked_conflict =
                    caller_mask_locked && ((pt_req & ~caller_mask) != 0);
                if (locked_conflict) {
                    missing |= static_cast<u8>(pt_req & ~caller_mask);
                }
                if (missing != 0) {
                    char detail[128];
                    std::snprintf(
                        detail, sizeof(detail),
                        "callee 0x%08X requires reg_mask=0x%02X, missing=0x%02X (live=0x%02X, pt=0x%02X, clob=0x%02X%s)",
                        callee_ea, req, missing, live, passthrough, clobbered,
                        locked_conflict ? ", locked_conflict" : "");
                    out.push_back({DiagnosticCode::MissingPromotedRegArg, c.func_ea, c.ea,
                                   "", "", detail});
                }
            }
        }
    }

    // Retracted global slots in Pass 2 always emit mutable_global_slot.
    for (std::int64_t addr : result.retracted_global_slots) {
        out.push_back({DiagnosticCode::MutableGlobalSlot, 0,
                       static_cast<guest_ea>(addr),
                       "global", format_access_offset(AccessOffset::make_const(addr)),
                       "retracted during Pass 2 after newly discovered Store"});
    }

    // 4. abi_conflict (functions and call sites).
    for (const auto& [func_ea, abi] : result.func_abis) {
        if (abi.has_conflict() || abi_locked_conflicts.count(func_ea)) {
            out.push_back({DiagnosticCode::AbiConflict, func_ea, func_ea,
                           "", "",
                           abi_locked_conflicts.count(func_ea)
                               ? "conflict with locked ABI field"
                               : "ABI field entered Conflict"});
        }
    }
    for (const auto& cs : result.call_sites) {
        if (cs.abi.has_conflict()) {
            out.push_back({DiagnosticCode::AbiConflict, cs.func_ea, cs.site_ea,
                           "", "", "call site candidates have conflicting ABI"});
        }
    }

    // 7. ptrset_overflow & 8. targets_overflow.
    for (VarId v = 0; v < result.var_vals.size(); ++v) {
        if (result.var_vals[v].ptrset_overflow) {
            out.push_back({DiagnosticCode::PtrSetOverflow,
                           program.vars[v].func_ea, 0,
                           "", program.vars[v].name, "PtrSet exceeded bound K"});
        }
        if (result.var_vals[v].targets_overflow) {
            out.push_back({DiagnosticCode::TargetsOverflow,
                           program.vars[v].func_ea, 0,
                           "", program.vars[v].name, "FnPtr targets exceeded bound M_fn"});
        }
    }
    for (const auto& [r, rs] : result.regions) {
        for (const auto& [off, slot] : rs.fields) {
            if (slot.val.ptrset_overflow) {
                out.push_back({DiagnosticCode::PtrSetOverflow, 0, 0,
                               format_region(r),
                               format_access_offset(AccessOffset::make_const(off)),
                               "field PtrSet exceeded bound K"});
            }
            if (slot.val.targets_overflow) {
                out.push_back({DiagnosticCode::TargetsOverflow, 0, 0,
                               format_region(r),
                               format_access_offset(AccessOffset::make_const(off)),
                               "field FnPtr targets exceeded bound M_fn"});
            }
        }
    }

    // 9. round_limit_reached.
    if (hit_round_limit) {
        out.push_back({DiagnosticCode::RoundLimitReached, 0, 0,
                       "", "", "solver reached worklist or Pass 2 round limit"});
    }

    // Deterministic sort.
    std::sort(out.begin(), out.end(), [](const Diagnostic& a, const Diagnostic& b) {
        return std::tie(a.code, a.func_ea, a.ea, a.region, a.offset, a.detail) <
               std::tie(b.code, b.func_ea, b.ea, b.region, b.offset, b.detail);
    });
}

}  // namespace

SolverResult solve_unified(const UnifiedProgram& program,
                           const GlobalMemoryOracle& oracle,
                           const SolverConfig& cfg) {
    SolverResult result;

    // Build initial state.
    SolverState st;
    st.vals.resize(program.vars.size());
    st.dems.resize(program.vars.size());
    for (std::size_t i = 0; i < program.vars.size(); ++i) {
        st.vals[i] = program.vars[i].initial_val;
        st.dems[i] = program.vars[i].initial_dem;
    }
    st.regions = program.initial_regions;
    for (const auto& [ea, meta] : program.functions) {
        st.func_abis[ea] = meta.initial_abi;
    }

    // --- Pass 1: readonly PE slots + complete written_global_slots collection ---
    PassOutcome p1 = run_fixpoint_pass(
        program, oracle, cfg, /*is_pass2=*/false, st,
        result.written_global_slots, result.retracted_global_slots);
    result.pass1_iters = p1.iters;
    bool hit_limit = p1.hit_iter_limit;

    // Save Pass 1 baseline snapshot for clean Pass 2 re-runs.
    const SolverState pass1_baseline = st;

    // --- Pass 2: inject unwritten .data slots + retract-and-rerun on new writes ---
    bool pass2_hit_iter_limit = false;
    bool pass2_retracted_at_limit = false;
    for (std::size_t round = 0; round < cfg.max_pass2_rounds; ++round) {
        ++result.pass2_rounds;
        st = pass1_baseline;
        PassOutcome p2 = run_fixpoint_pass(
            program, oracle, cfg, /*is_pass2=*/true, st,
            result.written_global_slots, result.retracted_global_slots);
        result.pass2_iters += p2.iters;
        if (p2.hit_iter_limit) {
            pass2_hit_iter_limit = true;
            hit_limit = true;
            break;
        }

        // Check if any injected .data slot was hit by a newly discovered Store.
        std::vector<std::int64_t> newly_retracted;
        for (std::int64_t addr : p2.injected_data_slots) {
            if (is_offset_written(result.written_global_slots,
                                  AccessOffset::make_const(addr))) {
                if (result.retracted_global_slots.insert(addr).second) {
                    newly_retracted.push_back(addr);
                }
            }
        }
        if (newly_retracted.empty()) {
            break;
        }
        if (round + 1 == cfg.max_pass2_rounds) {
            pass2_retracted_at_limit = true;
            hit_limit = true;
        }
    }
    result.converged =
        !p1.hit_iter_limit && !pass2_hit_iter_limit && !pass2_retracted_at_limit;

    result.var_vals = std::move(st.vals);
    result.var_dems = std::move(st.dems);
    result.regions = std::move(st.regions);
    result.func_abis = std::move(st.func_abis);

    // Build deterministic CallSiteAbiResult summary table.
    for (const Constraint& c : program.constraints) {
        if (c.kind != ConstraintKind::Call) continue;
        CallSiteAbiResult cs;
        cs.site_ea = c.ea;
        cs.func_ea = c.func_ea;
        cs.target_kind = c.target_kind;
        cs.target_var = c.target;
        if (c.target != kInvalidVar && c.target < result.var_vals.size()) {
            const auto& tv = result.var_vals[c.target];
            for (guest_ea ea : tv.fn_targets) {
                cs.targets.push_back(ea);
                auto ait = result.func_abis.find(ea);
                if (ait != result.func_abis.end()) {
                    join_abi_into(cs.abi, ait->second, cfg.max_stack_arg_bytes);
                }
            }
            if (cs.abi.has_conflict()) {
                cs.source = emit::RecordSource::Conflict;
            } else if (!cs.targets.empty()) {
                cs.source = emit::RecordSource::Derived;
            } else {
                cs.source = emit::RecordSource::Auto;
            }
        }
        result.call_sites.push_back(std::move(cs));
    }
    std::sort(result.call_sites.begin(), result.call_sites.end(),
              [](const CallSiteAbiResult& a, const CallSiteAbiResult& b) {
                  return std::tie(a.site_ea, a.func_ea, a.target_var) <
                         std::tie(b.site_ea, b.func_ea, b.target_var);
              });

    // Post-fixpoint read-only diagnostic pass.
    collect_diagnostics(program, oracle, result, st.abi_locked_conflicts,
                        hit_limit, result.diagnostics);

    return result;
}

}  // namespace age::engine::dataflow::unified
