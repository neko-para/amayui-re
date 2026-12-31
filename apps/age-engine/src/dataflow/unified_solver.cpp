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
                       const AccessOffset& query,
                       bool ignore_unbounded = false) noexcept {
    for (const auto& w : written) {
        if (ignore_unbounded &&
            (w.kind == AccessOffsetKind::Any ||
             w.kind == AccessOffsetKind::Congruent ||
             (w.kind == AccessOffsetKind::StridedRange && !w.has_max))) {
            continue;
        }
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

// ---------------------------------------------------------------------------
// Phase 1.5: Pre-solve static ReturnSummary inference (v1.1 §3).
// ---------------------------------------------------------------------------

enum class StaticOffKind : u8 {
    Unset = 0,
    Exact,
    Unknown,
};

struct StaticOff {
    StaticOffKind kind = StaticOffKind::Unset;
    std::int64_t val = 0;

    static constexpr StaticOff unset() noexcept { return {}; }
    static constexpr StaticOff exact(std::int64_t v) noexcept {
        return {StaticOffKind::Exact, v};
    }
    static constexpr StaticOff unknown() noexcept {
        return {StaticOffKind::Unknown, 0};
    }
    friend constexpr bool operator==(const StaticOff&, const StaticOff&) = default;
};

bool join_static_off_into(StaticOff& dst, const StaticOff& src) noexcept {
    if (src.kind == StaticOffKind::Unset) return false;
    if (dst.kind == StaticOffKind::Unknown) return false;
    if (src.kind == StaticOffKind::Unknown) {
        dst = StaticOff::unknown();
        return true;
    }
    if (dst.kind == StaticOffKind::Unset) {
        dst = src;
        return true;
    }
    if (dst.val != src.val) {
        dst = StaticOff::unknown();
        return true;
    }
    return false;
}

StaticOff add_static_off(const StaticOff& base, std::int64_t delta) noexcept {
    if (base.kind == StaticOffKind::Exact) {
        return StaticOff::exact(add_i64_wrap(base.val, delta));
    }
    return base;
}

bool is_pure_fn_ptr(const AbstractValue& v) noexcept {
    return v.has_fn() && !v.is_top && !v.has_scalar && !v.has_ptr() &&
           v.consts.empty();
}

bool is_pure_const_val(const AbstractValue& v) noexcept {
    return v.has_const() && !v.is_top && !v.has_scalar && !v.has_ptr() &&
           !v.has_fn();
}

bool is_exact_single_ptr(const AbstractValue& v, const RegionId& expected,
                         std::int64_t& out_off) noexcept {
    if (v.is_top || v.has_scalar || !v.consts.empty() || v.has_fn()) {
        return false;
    }
    if (v.ptrs.size() != 1) return false;
    const auto& [r, off] = *v.ptrs.begin();
    if (r != expected || off.kind != OffsetKind::Const) return false;
    out_off = off.c;
    return true;
}

ReturnSummary eval_arith_summary(const ReturnSummary& lhs,
                                 const ReturnSummary& rhs,
                                 bool has_rhs,
                                 ArithOp op,
                                 std::size_t max_summary_consts) {
    if (!has_rhs) {
        // Unary Arith (e.g. Not / Neg, P2-3): never index rhs.
        if (lhs.kind == ReturnSummaryKind::Unset) {
            return ReturnSummary::make_unset();
        }
        if (lhs.kind == ReturnSummaryKind::ConstOnly) {
            std::set<u32> out;
            bool folded = true;
            for (u32 a : lhs.consts) {
                switch (op) {
                case ArithOp::Not: out.insert(~a); break;
                case ArithOp::Neg: out.insert(0u - a); break;
                default: folded = false; break;
                }
                if (!folded) break;
            }
            if (folded && !out.empty()) {
                return ReturnSummary::make_const_only(std::move(out),
                                                      max_summary_consts);
            }
        }
        return ReturnSummary::make_general();
    }

    if (lhs.kind == ReturnSummaryKind::Unset ||
        rhs.kind == ReturnSummaryKind::Unset) {
        return ReturnSummary::make_unset();
    }
    if (lhs.kind == ReturnSummaryKind::ConstOnly &&
        rhs.kind == ReturnSummaryKind::ConstOnly &&
        lhs.consts.size() * rhs.consts.size() <= max_summary_consts) {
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
            return ReturnSummary::make_const_only(std::move(out),
                                                  max_summary_consts);
        }
    }
    return ReturnSummary::make_general();
}

VarId find_arg_var(const std::vector<ArgBinding>& arg_map,
                   const ParamSource& src) noexcept {
    for (const auto& ab : arg_map) {
        if (src.kind == ParamSourceKind::Reg) {
            if (ab.reg.has_value() && *ab.reg == src.gpr) {
                return ab.src_var;
            }
        } else {
            if (ab.stack_off.has_value() && *ab.stack_off == src.stack_off) {
                return ab.src_var;
            }
        }
    }
    return kInvalidVar;
}

const ReturnSummary& lookup_summary(
    const std::map<guest_ea, ReturnSummary>& summaries,
    guest_ea ea) noexcept {
    static const ReturnSummary kGeneral = ReturnSummary::make_general();
    auto it = summaries.find(ea);
    if (it != summaries.end()) return it->second;
    return kGeneral;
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

struct CallEspMap {
    static constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> call_to_esp_off;
    std::vector<bool> is_call_esp_off;
};

// Match post-call ESP adjustment Offset(esp_<EA>, esp_before, Any) constraints
// emitted by unified_extract.cpp to their corresponding non-tail Call by
// (func_ea, ea). Order-independent (survives constraint shuffling/reversal).
CallEspMap build_call_esp_map(const UnifiedProgram& program) {
    const std::size_t n = program.constraints.size();
    CallEspMap out;
    out.call_to_esp_off.assign(n, CallEspMap::kNone);
    out.is_call_esp_off.assign(n, false);

    std::map<std::pair<guest_ea, guest_ea>, std::size_t> call_by_site;
    std::set<std::pair<guest_ea, guest_ea>> dup_sites;
    for (std::size_t ci = 0; ci < n; ++ci) {
        const Constraint& c = program.constraints[ci];
        if (c.kind != ConstraintKind::Call || c.is_tail ||
            c.func_ea == 0 || c.ea == 0) {
            continue;
        }
        const auto key = std::make_pair(c.func_ea, c.ea);
        if (!call_by_site.emplace(key, ci).second) {
            dup_sites.insert(key);
        }
    }
    std::set<std::pair<guest_ea, guest_ea>> dup_off_sites;
    for (std::size_t oi = 0; oi < n; ++oi) {
        const Constraint& c = program.constraints[oi];
        if (c.kind != ConstraintKind::Offset ||
            c.func_ea == 0 || c.ea == 0 ||
            c.dst == kInvalidVar || c.base == kInvalidVar ||
            c.opt_base2 != kInvalidVar ||
            c.offset_expr.kind != OffsetKind::Any) {
            continue;
        }
        if (c.dst >= program.vars.size()) continue;
        if (program.vars[c.dst].name.rfind("esp_", 0) != 0) continue;
        const auto key = std::make_pair(c.func_ea, c.ea);
        if (dup_sites.count(key) != 0 || dup_off_sites.count(key) != 0) continue;
        auto it = call_by_site.find(key);
        if (it == call_by_site.end()) continue;
        const std::size_t ci = it->second;
        if (out.call_to_esp_off[ci] != CallEspMap::kNone) {
            dup_off_sites.insert(key);
            out.is_call_esp_off[out.call_to_esp_off[ci]] = false;
            out.call_to_esp_off[ci] = CallEspMap::kNone;
            continue;
        }
        out.call_to_esp_off[ci] = oi;
        out.is_call_esp_off[oi] = true;
    }
    return out;
}

PassOutcome run_fixpoint_pass(
    const UnifiedProgram& program,
    const GlobalMemoryOracle& oracle,
    const SolverConfig& cfg,
    bool is_pass2,
    const std::map<guest_ea, ReturnSummary>& return_summaries,
    const CallEspMap& call_esp,
    SolverState& st,
    const std::vector<AccessOffset>& written_global_slots,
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
        if (c.kind == ConstraintKind::Call && call_esp.call_to_esp_off[ci] != CallEspMap::kNone) {
            add_user(program.constraints[call_esp.call_to_esp_off[ci]].base, ci);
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
            if (is_offset_written(written_global_slots, AccessOffset::make_const(addr_i64),
                                  cfg.ignore_unbounded_for_pe_data)) {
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
            if (call_esp.is_call_esp_off[ci]) break;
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
                    bool slot_locked = false;
                    auto fit = rs.fields.find(slot_off.base_c);
                    if (fit != rs.fields.end()) {
                        FieldSlot& slot = fit->second;
                        slot_locked = slot.locked;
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
                    // Also merge matching strided_writes entries unless the exact slot is locked.
                    if (!slot_locked) {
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
                if (call_esp.call_to_esp_off[ci] != CallEspMap::kNone) {
                    const Constraint& oc = program.constraints[call_esp.call_to_esp_off[ci]];
                    update_var_val(oc.dst, AbstractValue::make_scalar());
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
                    // Directed callee -> caller return value propagation (read-only summary dispatch, §4.1).
                    if (fmeta.ret_var != kInvalidVar) {
                        const ReturnSummary& sum = lookup_summary(return_summaries, callee_ea);
                        auto fallback_general = [&]() {
                            if (eff_ret_var != kInvalidVar) {
                                update_var_val(eff_ret_var, st.vals[fmeta.ret_var]);
                                update_var_dem(fmeta.ret_var, st.dems[eff_ret_var]);
                            }
                        };
                        if (sum.kind == ReturnSummaryKind::FreshAlloc) {
                            // Bypass fmeta.ret_var; instantiate outer HeapOrParam(site_id).
                            any_external_or_nobody = true;
                            if (eff_ret_var != kInvalidVar && !sum.consts.empty()) {
                                update_var_val(
                                    eff_ret_var,
                                    AbstractValue::make_consts(sum.consts, cfg.max_const_vals));
                            }
                        } else if (sum.kind == ReturnSummaryKind::Param) {
                            bool gate_ok = true;
                            if (sum.param_src.kind == ParamSourceKind::Reg) {
                                const emit::RegArgMask bit = reg_arg_bit(sum.param_src.gpr);
                                if (callee_abi.locks.reg_arg_mask &&
                                    (bit == emit::RegArgMask::None ||
                                     !emit::has_reg_arg(callee_abi.reg_arg_mask, bit))) {
                                    gate_ok = false;
                                }
                            }
                            const VarId arg_v =
                                gate_ok ? find_arg_var(c.arg_map, sum.param_src)
                                        : kInvalidVar;
                            if (arg_v != kInvalidVar && arg_v < st.vals.size()) {
                                // Bypass fmeta.ret_var.
                                if (eff_ret_var != kInvalidVar) {
                                    if (sum.param_offset == 0) {
                                        update_var_val(eff_ret_var, st.vals[arg_v]);
                                        update_var_dem(arg_v, st.dems[eff_ret_var]);
                                    } else {
                                        update_var_val(
                                            eff_ret_var,
                                            apply_offset(
                                                st.vals[arg_v],
                                                OffsetExpr::make_const(sum.param_offset),
                                                cfg));
                                        // P1-5: non-zero offset only propagates UsedAsPtr.
                                        if (st.dems[eff_ret_var].as_ptr) {
                                            update_var_dem(arg_v, Demand::used_as_ptr());
                                        }
                                    }
                                    if (!sum.consts.empty()) {
                                        update_var_val(
                                            eff_ret_var,
                                            AbstractValue::make_consts(
                                                sum.consts, cfg.max_const_vals));
                                    }
                                }
                            } else {
                                fallback_general();
                            }
                        } else {
                            // General / ConstOnly / Unset: original fmeta.ret_var path.
                            fallback_general();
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
            // Post-call ESP SSA adjustment: use exact ret_bytes when all targets
            // agree on Known(rb), else preserve FuncStack tracking with Any.
            if (call_esp.call_to_esp_off[ci] != CallEspMap::kNone &&
                !tval.fn_targets.empty()) {
                const Constraint& oc = program.constraints[call_esp.call_to_esp_off[ci]];
                bool all_known_same = true;
                bool first = true;
                u16 rb = 0;
                for (guest_ea callee_ea : tval.fn_targets) {
                    const AbiSummary cabi = abi_lookup(callee_ea);
                    if (cabi.ret_bytes.kind != RetBytesKind::Known) {
                        all_known_same = false;
                        break;
                    }
                    if (first) {
                        rb = cabi.ret_bytes.bytes;
                        first = false;
                    } else if (rb != cabi.ret_bytes.bytes) {
                        all_known_same = false;
                        break;
                    }
                }
                if (all_known_same && !first) {
                    update_var_val(
                        oc.dst,
                        apply_offset(st.vals[oc.base],
                                     OffsetExpr::make_const(static_cast<std::int64_t>(rb)),
                                     cfg));
                } else {
                    // Avoid FuncStack(F)+Any cross-slot explosion on pop/[esp+...]
                    // after calls with unknown/conflicting ret_bytes.
                    update_var_val(oc.dst, AbstractValue::make_scalar());
                }
            }
            break;
        }
        }
    }

    return outcome;
}

std::vector<AccessOffset> collect_converged_written_global_slots(
    const UnifiedProgram& program,
    const SolverState& st,
    const SolverConfig& /*cfg*/) {
    std::vector<AccessOffset> out;
    for (const Constraint& c : program.constraints) {
        if (c.kind != ConstraintKind::Store) continue;
        if (c.base == kInvalidVar || c.src == kInvalidVar) continue;
        if (c.base >= st.vals.size()) continue;
        const AbstractValue& bval = st.vals[c.base];
        // Strictly enforce design.md §3.2: Store(Top, ...) MUST NOT pollute
        // written_global_slots (even if worklist transiently saw GlobalData+Any).
        if (bval.is_top) continue;
        for (const auto& [r, b_off] : bval.ptrs) {
            if (r.kind != RegionKind::GlobalData) continue;
            auto slot_off_opt = add_access_offset(b_off, c.access_offset);
            if (!slot_off_opt.has_value()) continue;
            record_written_global(out, *slot_off_opt);
        }
    }
    return out;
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

std::map<guest_ea, ReturnSummary> compute_return_summaries(
    const UnifiedProgram& program,
    const SolverConfig& cfg) {
    struct ResolvedCall {
        bool unresolved = false;
        std::vector<guest_ea> targets;
    };

    const std::size_t n_constraints = program.constraints.size();
    const std::size_t max_sconst = cfg.max_summary_consts;
    const CallEspMap call_esp = build_call_esp_map(program);

    // Group constraint indices by enclosing function.
    std::map<guest_ea, std::vector<std::size_t>> func_constraints;
    for (std::size_t ci = 0; ci < n_constraints; ++ci) {
        const guest_ea fea = program.constraints[ci].func_ea;
        if (fea != 0) {
            func_constraints[fea].push_back(ci);
        }
    }

    // Collect internal functions (ret_var != kInvalidVar) in ascending func_ea order.
    std::vector<guest_ea> internal_funcs;
    internal_funcs.reserve(program.functions.size());
    for (const auto& [ea, fm] : program.functions) {
        if (fm.ret_var != kInvalidVar) {
            internal_funcs.push_back(ea);
        }
    }

    // Look up GlobalData initial_regions for locked IAT slot resolution (§3.1).
    const RegionStorage* global_init = nullptr;
    if (auto git = program.initial_regions.find(RegionId::global_data());
        git != program.initial_regions.end()) {
        global_init = &git->second;
    }

    // §3.1 Pre-step A: Static call target resolution (direct Flow chains + 1-step locked IAT Load).
    std::vector<ResolvedCall> resolved_calls(n_constraints);

    for (guest_ea fea : internal_funcs) {
        const auto& fm = program.functions.at(fea);
        auto fcit = func_constraints.find(fea);
        if (fcit == func_constraints.end()) continue;
        const auto& cis = fcit->second;

        std::unordered_map<VarId, std::vector<VarId>> flow_defs;
        std::unordered_map<VarId, std::vector<std::size_t>> load_defs;
        std::unordered_set<VarId> other_defs;
        std::unordered_set<VarId> local_vars;
        std::unordered_map<VarId, StaticOff> global_off;

        auto touch_var = [&](VarId v) {
            if (v == kInvalidVar || v >= program.vars.size()) return;
            if (local_vars.insert(v).second) {
                std::int64_t goff = 0;
                if (is_exact_single_ptr(program.vars[v].initial_val,
                                        RegionId::global_data(), goff)) {
                    global_off[v] = StaticOff::exact(goff);
                }
            }
        };

        for (std::size_t ci : cis) {
            const Constraint& c = program.constraints[ci];
            touch_var(c.dst);
            touch_var(c.src);
            touch_var(c.rhs);
            touch_var(c.base);
            touch_var(c.opt_base2);
            touch_var(c.target);
            touch_var(c.ret_val);
            for (const auto& ab : c.arg_map) touch_var(ab.src_var);

            switch (c.kind) {
            case ConstraintKind::Flow:
                if (c.dst != kInvalidVar && c.src != kInvalidVar) {
                    flow_defs[c.dst].push_back(c.src);
                }
                break;
            case ConstraintKind::Load:
                if (c.dst != kInvalidVar) {
                    load_defs[c.dst].push_back(ci);
                }
                break;
            case ConstraintKind::Offset:
            case ConstraintKind::Arith:
                if (c.dst != kInvalidVar) {
                    other_defs.insert(c.dst);
                }
                break;
            case ConstraintKind::Call:
                if (c.ret_val != kInvalidVar) {
                    other_defs.insert(c.ret_val);
                } else if (c.is_tail && fm.ret_var != kInvalidVar) {
                    other_defs.insert(fm.ret_var);
                }
                break;
            case ConstraintKind::Store:
                break;
            }
        }

        // Propagate GlobalData constant offsets within F.
        bool goff_changed = true;
        while (goff_changed) {
            goff_changed = false;
            for (std::size_t ci : cis) {
                const Constraint& c = program.constraints[ci];
                if (c.kind == ConstraintKind::Flow &&
                    c.dst != kInvalidVar && c.src != kInvalidVar) {
                    auto it = global_off.find(c.src);
                    if (it != global_off.end()) {
                        if (join_static_off_into(global_off[c.dst], it->second)) {
                            goff_changed = true;
                        }
                    }
                } else if (c.kind == ConstraintKind::Offset &&
                           c.dst != kInvalidVar && c.base != kInvalidVar) {
                    if (c.opt_base2 == kInvalidVar &&
                        c.offset_expr.kind == OffsetKind::Const) {
                        auto it = global_off.find(c.base);
                        if (it != global_off.end()) {
                            if (join_static_off_into(
                                    global_off[c.dst],
                                    add_static_off(it->second, c.offset_expr.c))) {
                                goff_changed = true;
                            }
                        }
                    } else {
                        auto it1 = global_off.find(c.base);
                        auto it2 = (c.opt_base2 != kInvalidVar)
                                       ? global_off.find(c.opt_base2)
                                       : global_off.end();
                        if ((it1 != global_off.end() &&
                             it1->second.kind != StaticOffKind::Unset) ||
                            (it2 != global_off.end() &&
                             it2->second.kind != StaticOffKind::Unset)) {
                            if (join_static_off_into(global_off[c.dst],
                                                     StaticOff::unknown())) {
                                goff_changed = true;
                            }
                        }
                    }
                }
            }
        }

        // Resolve each Call constraint in F.
        for (std::size_t ci : cis) {
            const Constraint& c = program.constraints[ci];
            if (c.kind != ConstraintKind::Call) continue;
            ResolvedCall& rc = resolved_calls[ci];
            if (c.target == kInvalidVar || c.target >= program.vars.size()) {
                rc.unresolved = true;
                continue;
            }

            std::set<guest_ea> targets;
            std::unordered_set<VarId> visited;
            std::vector<VarId> stack = {c.target};
            bool ok = true;

            while (!stack.empty() && ok) {
                const VarId v = stack.back();
                stack.pop_back();
                if (!visited.insert(v).second) continue;

                const AbstractValue& init = program.vars[v].initial_val;
                bool has_any_source = false;

                if (!init.is_bottom()) {
                    has_any_source = true;
                    if (is_pure_fn_ptr(init)) {
                        targets.insert(init.fn_targets.begin(), init.fn_targets.end());
                    } else {
                        ok = false;
                        break;
                    }
                }
                if (other_defs.count(v)) {
                    ok = false;
                    break;
                }
                if (auto lit = load_defs.find(v); lit != load_defs.end()) {
                    has_any_source = true;
                    for (std::size_t lci : lit->second) {
                        const Constraint& lc = program.constraints[lci];
                        if (lc.width != 4 ||
                            lc.access_offset.kind != AccessOffsetKind::Const ||
                            !global_init) {
                            ok = false;
                            break;
                        }
                        auto git = global_off.find(lc.base);
                        if (git == global_off.end() ||
                            git->second.kind != StaticOffKind::Exact) {
                            ok = false;
                            break;
                        }
                        const std::int64_t slot_ea =
                            add_i64_wrap(git->second.val, lc.access_offset.base_c);
                        auto sit = global_init->fields.find(slot_ea);
                        if (sit == global_init->fields.end() ||
                            !sit->second.locked ||
                            !is_pure_fn_ptr(sit->second.val)) {
                            ok = false;
                            break;
                        }
                        targets.insert(sit->second.val.fn_targets.begin(),
                                       sit->second.val.fn_targets.end());
                    }
                    if (!ok) break;
                }
                if (auto fit = flow_defs.find(v); fit != flow_defs.end()) {
                    has_any_source = true;
                    for (VarId src : fit->second) {
                        stack.push_back(src);
                    }
                }
                if (!has_any_source) {
                    ok = false;
                    break;
                }
            }

            if (!ok || targets.empty()) {
                rc.unresolved = true;
                rc.targets.clear();
            } else {
                rc.unresolved = false;
                rc.targets.assign(targets.begin(), targets.end());
            }
        }
    }

    // §3.2 Pre-step B: Static reg_arg_mask closure (P0-2).
    std::unordered_map<guest_ea, u8> static_reg_mask;
    for (const auto& [ea, fm] : program.functions) {
        if (fm.ret_var != kInvalidVar) {
            static_reg_mask[ea] = static_cast<u8>(fm.initial_abi.reg_arg_mask);
        } else {
            static_reg_mask[ea] =
                fm.initial_abi.locks.reg_arg_mask
                    ? static_cast<u8>(fm.initial_abi.reg_arg_mask)
                    : static_cast<u8>(0x3Fu);
        }
    }

    auto lookup_reg_mask = [&](guest_ea ea) -> u8 {
        auto it = static_reg_mask.find(ea);
        return (it != static_reg_mask.end()) ? it->second : static_cast<u8>(0x3Fu);
    };

    bool mask_changed = true;
    while (mask_changed) {
        mask_changed = false;
        for (guest_ea fea : internal_funcs) {
            const auto& fm = program.functions.at(fea);
            if (fm.initial_abi.locks.reg_arg_mask) continue;
            auto fcit = func_constraints.find(fea);
            if (fcit == func_constraints.end()) continue;
            u8& cur_mask = static_reg_mask[fea];
            for (std::size_t ci : fcit->second) {
                const Constraint& c = program.constraints[ci];
                if (c.kind != ConstraintKind::Call) continue;
                const ResolvedCall& rc = resolved_calls[ci];
                u8 add = 0;
                if (rc.unresolved) {
                    add = c.is_tail ? static_cast<u8>(0x3Fu) : c.passthrough_reg_mask;
                } else {
                    u8 m = 0;
                    for (guest_ea g : rc.targets) {
                        m |= lookup_reg_mask(g);
                    }
                    add = c.is_tail ? m : static_cast<u8>(m & c.passthrough_reg_mask);
                }
                if ((cur_mask | add) != cur_mask) {
                    cur_mask |= add;
                    mask_changed = true;
                }
            }
        }
    }

    auto call_consumed_regs = [&](std::size_t ci) -> u8 {
        const ResolvedCall& rc = resolved_calls[ci];
        if (rc.unresolved || rc.targets.empty()) return static_cast<u8>(0x3Fu);
        u8 m = 0;
        for (guest_ea g : rc.targets) {
            m |= lookup_reg_mask(g);
        }
        return m;
    };

    // §3.3 Pre-step C: Local FuncStack(F) constant offset & safe single-slot spill.
    // §3.4 Pre-compute impure_alloc_site(F, ci) before interprocedural fixpoint.
    std::vector<std::optional<std::int64_t>> safe_store_slot(n_constraints);
    std::vector<std::optional<std::int64_t>> safe_load_slot(n_constraints);
    std::vector<bool> impure_alloc_site(n_constraints, true);

    for (guest_ea fea : internal_funcs) {
        const auto& fm = program.functions.at(fea);
        auto fcit = func_constraints.find(fea);
        if (fcit == func_constraints.end()) continue;
        const auto& cis = fcit->second;
        const RegionId stack_region = RegionId::func_stack(fea);

        // P0-4 (Phase 2 unlocked):
        // - If a Call has NO paired post-call esp SSA Offset (legacy/hand-built IR
        //   that may reuse esp across the call), require statically proven
        //   ret_bytes == 0, else disable FuncStack slot passthrough for F (keeps G6(e)).
        // - If a Call HAS a paired post-call esp SSA Offset, keep FuncStack slot
        //   passthrough enabled and track esp_after precisely (Known rb) or as Unknown.
        bool stack_spill_enabled = true;
        for (std::size_t ci : cis) {
            const Constraint& c = program.constraints[ci];
            if (c.kind != ConstraintKind::Call) continue;
            if (call_esp.call_to_esp_off[ci] != CallEspMap::kNone) {
                continue;
            }
            const ResolvedCall& rc = resolved_calls[ci];
            if (rc.unresolved || rc.targets.empty()) {
                stack_spill_enabled = false;
                break;
            }
            for (guest_ea g : rc.targets) {
                auto git = program.functions.find(g);
                if (git == program.functions.end()) {
                    stack_spill_enabled = false;
                    break;
                }
                const auto& gfm = git->second;
                const bool ret0 = (gfm.initial_abi.ret_bytes.kind == RetBytesKind::Known &&
                                   gfm.initial_abi.ret_bytes.bytes == 0);
                const bool stub_ok = (gfm.ret_var != kInvalidVar) ||
                                     gfm.initial_abi.locks.ret_bytes;
                if (!ret0 || !stub_ok) {
                    stack_spill_enabled = false;
                    break;
                }
            }
            if (!stack_spill_enabled) break;
        }

        std::unordered_set<std::int64_t> has_exact_load_of_slot;

        if (stack_spill_enabled) {
            std::unordered_map<VarId, StaticOff> stack_off;
            std::unordered_set<VarId> local_vars;
            auto touch = [&](VarId v) {
                if (v == kInvalidVar || v >= program.vars.size()) return;
                if (local_vars.insert(v).second) {
                    std::int64_t soff = 0;
                    if (is_exact_single_ptr(program.vars[v].initial_val,
                                            stack_region, soff)) {
                        stack_off[v] = StaticOff::exact(soff);
                    }
                }
            };
            touch(fm.ret_var);
            for (std::size_t ci : cis) {
                const Constraint& c = program.constraints[ci];
                touch(c.dst);
                touch(c.src);
                touch(c.rhs);
                touch(c.base);
                touch(c.opt_base2);
                touch(c.target);
                touch(c.ret_val);
                for (const auto& ab : c.arg_map) touch(ab.src_var);
            }

            bool soff_changed = true;
            while (soff_changed) {
                soff_changed = false;
                for (std::size_t ci : cis) {
                    const Constraint& c = program.constraints[ci];
                    if (c.kind == ConstraintKind::Flow &&
                        c.dst != kInvalidVar && c.src != kInvalidVar) {
                        if (auto it = stack_off.find(c.src); it != stack_off.end()) {
                            if (join_static_off_into(stack_off[c.dst], it->second)) {
                                soff_changed = true;
                            }
                        }
                    } else if (c.kind == ConstraintKind::Offset &&
                               c.dst != kInvalidVar && c.base != kInvalidVar) {
                        if (call_esp.is_call_esp_off[ci]) continue;
                        if (c.opt_base2 == kInvalidVar &&
                            c.offset_expr.kind == OffsetKind::Const) {
                            if (auto it = stack_off.find(c.base); it != stack_off.end()) {
                                if (join_static_off_into(
                                        stack_off[c.dst],
                                        add_static_off(it->second, c.offset_expr.c))) {
                                    soff_changed = true;
                                }
                            }
                        } else {
                            auto it1 = stack_off.find(c.base);
                            auto it2 = (c.opt_base2 != kInvalidVar)
                                           ? stack_off.find(c.opt_base2)
                                           : stack_off.end();
                            if ((it1 != stack_off.end() &&
                                 it1->second.kind != StaticOffKind::Unset) ||
                                (it2 != stack_off.end() &&
                                 it2->second.kind != StaticOffKind::Unset)) {
                                if (join_static_off_into(stack_off[c.dst],
                                                         StaticOff::unknown())) {
                                    soff_changed = true;
                                }
                            }
                        }
                    } else if (c.kind == ConstraintKind::Call &&
                               call_esp.call_to_esp_off[ci] != CallEspMap::kNone) {
                        const Constraint& oc =
                            program.constraints[call_esp.call_to_esp_off[ci]];
                        auto bit = stack_off.find(oc.base);
                        if (bit == stack_off.end() ||
                            bit->second.kind == StaticOffKind::Unset) {
                            continue;
                        }
                        const ResolvedCall& rc = resolved_calls[ci];
                        bool all_known_same = !rc.unresolved && !rc.targets.empty();
                        bool first = true;
                        u16 rb = 0;
                        if (all_known_same) {
                            for (guest_ea g : rc.targets) {
                                auto git = program.functions.find(g);
                                if (git == program.functions.end()) {
                                    all_known_same = false;
                                    break;
                                }
                                const auto& gfm = git->second;
                                const bool known_rb =
                                    gfm.initial_abi.ret_bytes.kind ==
                                    RetBytesKind::Known;
                                const bool stub_ok =
                                    (gfm.ret_var != kInvalidVar) ||
                                    gfm.initial_abi.locks.ret_bytes;
                                if (!known_rb || !stub_ok) {
                                    all_known_same = false;
                                    break;
                                }
                                if (first) {
                                    rb = gfm.initial_abi.ret_bytes.bytes;
                                    first = false;
                                } else if (rb != gfm.initial_abi.ret_bytes.bytes) {
                                    all_known_same = false;
                                    break;
                                }
                            }
                        }
                        const StaticOff next_off =
                            (all_known_same && !first)
                                ? add_static_off(bit->second,
                                                 static_cast<std::int64_t>(rb))
                                : StaticOff::unknown();
                        if (join_static_off_into(stack_off[oc.dst], next_off)) {
                            soff_changed = true;
                        }
                    } else if (c.kind == ConstraintKind::Arith &&
                               c.dst != kInvalidVar) {
                        auto it1 = (c.src != kInvalidVar) ? stack_off.find(c.src)
                                                          : stack_off.end();
                        auto it2 = (c.rhs != kInvalidVar) ? stack_off.find(c.rhs)
                                                          : stack_off.end();
                        if ((it1 != stack_off.end() &&
                             it1->second.kind != StaticOffKind::Unset) ||
                            (it2 != stack_off.end() &&
                             it2->second.kind != StaticOffKind::Unset)) {
                            if (join_static_off_into(stack_off[c.dst],
                                                     StaticOff::unknown())) {
                                soff_changed = true;
                            }
                        }
                    }
                }
            }

            auto is_stack_derived = [&](VarId v) -> bool {
                auto it = stack_off.find(v);
                return it != stack_off.end() &&
                       it->second.kind != StaticOffKind::Unset;
            };

            // Preconditions 1 & 2.
            if (is_stack_derived(fm.ret_var)) {
                stack_spill_enabled = false;
            }
            for (std::size_t ci : cis) {
                if (!stack_spill_enabled) break;
                const Constraint& c = program.constraints[ci];
                if (c.kind == ConstraintKind::Store) {
                    if (is_stack_derived(c.src)) {
                        stack_spill_enabled = false;
                        break;
                    }
                    auto bit = stack_off.find(c.base);
                    if (bit != stack_off.end()) {
                        if (bit->second.kind == StaticOffKind::Unknown ||
                            (bit->second.kind == StaticOffKind::Exact &&
                             c.access_offset.kind != AccessOffsetKind::Const)) {
                            stack_spill_enabled = false;
                            break;
                        }
                    }
                } else if (c.kind == ConstraintKind::Call) {
                    const u8 consumed = call_consumed_regs(ci);
                    for (const auto& ab : c.arg_map) {
                        if (!is_stack_derived(ab.src_var)) continue;
                        if (ab.stack_off.has_value() ||
                            (ab.reg.has_value() &&
                             (consumed & static_cast<u8>(reg_arg_bit(*ab.reg))) != 0)) {
                            stack_spill_enabled = false;
                            break;
                        }
                    }
                    if (c.ret_val != kInvalidVar && is_stack_derived(c.ret_val)) {
                        stack_spill_enabled = false;
                    }
                }
            }

            // Precondition 3: per-slot overlap / non-full-width writes.
            if (stack_spill_enabled) {
                std::unordered_set<std::int64_t> unsafe_slots;
                auto floor_align4 = [](std::int64_t x) noexcept -> std::int64_t {
                    return static_cast<std::int64_t>(
                        static_cast<std::uint64_t>(x) - emod(x, 4u));
                };

                for (std::size_t ci : cis) {
                    const Constraint& c = program.constraints[ci];
                    if (c.kind != ConstraintKind::Store) continue;
                    auto bit = stack_off.find(c.base);
                    if (bit == stack_off.end() ||
                        bit->second.kind != StaticOffKind::Exact) {
                        continue;
                    }
                    const std::int64_t w_off =
                        add_i64_wrap(bit->second.val, c.access_offset.base_c);
                    if (c.width != 4 || emod(w_off, 4u) != 0) {
                        const std::int64_t start_s = floor_align4(w_off);
                        const std::int64_t end_b =
                            (c.width > 0)
                                ? add_i64_wrap(w_off,
                                               static_cast<std::int64_t>(c.width) - 1)
                                : w_off;
                        const std::int64_t end_s = floor_align4(end_b);
                        for (std::int64_t s = start_s; s <= end_s;
                             s = add_i64_wrap(s, 4)) {
                            unsafe_slots.insert(s);
                            if (s == end_s) break;
                        }
                    }
                }

                for (std::size_t ci : cis) {
                    const Constraint& c = program.constraints[ci];
                    if (c.kind == ConstraintKind::Store) {
                        auto bit = stack_off.find(c.base);
                        if (bit != stack_off.end() &&
                            bit->second.kind == StaticOffKind::Exact &&
                            c.access_offset.kind == AccessOffsetKind::Const &&
                            c.width == 4) {
                            const std::int64_t w_off =
                                add_i64_wrap(bit->second.val, c.access_offset.base_c);
                            if (emod(w_off, 4u) == 0 && !unsafe_slots.count(w_off)) {
                                safe_store_slot[ci] = w_off;
                            }
                        }
                    } else if (c.kind == ConstraintKind::Load) {
                        auto bit = stack_off.find(c.base);
                        if (bit != stack_off.end() &&
                            bit->second.kind == StaticOffKind::Exact &&
                            c.access_offset.kind == AccessOffsetKind::Const &&
                            c.width == 4) {
                            const std::int64_t r_off =
                                add_i64_wrap(bit->second.val, c.access_offset.base_c);
                            if (emod(r_off, 4u) == 0 && !unsafe_slots.count(r_off)) {
                                safe_load_slot[ci] = r_off;
                                has_exact_load_of_slot.insert(r_off);
                            }
                        }
                    }
                }
            }
        }

        // §3.4 Pre-compute impure_alloc_site(F, ci) for each Call in F.
        for (std::size_t ci : cis) {
            const Constraint& c = program.constraints[ci];
            if (c.kind != ConstraintKind::Call) continue;
            if (c.is_tail && c.ret_val == kInvalidVar) {
                impure_alloc_site[ci] = false;
                continue;
            }
            if (c.ret_val == kInvalidVar) {
                impure_alloc_site[ci] = true;
                continue;
            }

            // P0-1: allow_stack_spill_for_alloc(F, ci).
            bool allow_spill = stack_spill_enabled;
            if (allow_spill) {
                for (std::size_t cj : cis) {
                    if (cj == ci) continue;
                    const Constraint& oc = program.constraints[cj];
                    if (oc.kind != ConstraintKind::Call) continue;
                    const ResolvedCall& orc = resolved_calls[cj];
                    if (orc.unresolved || orc.targets.empty()) {
                        allow_spill = false;
                        break;
                    }
                    for (guest_ea g : orc.targets) {
                        auto git = program.functions.find(g);
                        if (git == program.functions.end()) {
                            allow_spill = false;
                            break;
                        }
                        const auto& gfm = git->second;
                        const bool zero_stack =
                            (gfm.initial_abi.stack_arg_bytes.kind ==
                                 StackArgKind::Known &&
                             gfm.initial_abi.stack_arg_bytes.bytes == 0);
                        const bool stub_ok = (gfm.ret_var != kInvalidVar) ||
                                             gfm.initial_abi.locks.stack_arg_bytes;
                        if (!zero_stack || !stub_ok) {
                            allow_spill = false;
                            break;
                        }
                    }
                    if (!allow_spill) break;
                }
            }

            // Forward closure alloc_derived(F, ci).
            std::unordered_set<VarId> derived;
            derived.insert(c.ret_val);
            std::unordered_set<std::int64_t> derived_slots;
            bool d_changed = true;
            while (d_changed) {
                d_changed = false;
                for (std::size_t ck : cis) {
                    const Constraint& k = program.constraints[ck];
                    switch (k.kind) {
                    case ConstraintKind::Flow:
                        if (k.dst != kInvalidVar && k.src != kInvalidVar &&
                            derived.count(k.src)) {
                            if (derived.insert(k.dst).second) d_changed = true;
                        }
                        break;
                    case ConstraintKind::Offset:
                        if (k.dst != kInvalidVar &&
                            ((k.base != kInvalidVar && derived.count(k.base)) ||
                             (k.opt_base2 != kInvalidVar &&
                              derived.count(k.opt_base2)))) {
                            if (derived.insert(k.dst).second) d_changed = true;
                        }
                        break;
                    case ConstraintKind::Arith:
                        if (k.dst != kInvalidVar &&
                            ((k.src != kInvalidVar && derived.count(k.src)) ||
                             (k.rhs != kInvalidVar && derived.count(k.rhs)))) {
                            if (derived.insert(k.dst).second) d_changed = true;
                        }
                        break;
                    case ConstraintKind::Store:
                        if (allow_spill && safe_store_slot[ck].has_value() &&
                            k.src != kInvalidVar && derived.count(k.src)) {
                            if (derived_slots.insert(*safe_store_slot[ck]).second) {
                                d_changed = true;
                            }
                        }
                        break;
                    case ConstraintKind::Load:
                        if (allow_spill && safe_load_slot[ck].has_value() &&
                            k.dst != kInvalidVar &&
                            derived_slots.count(*safe_load_slot[ck])) {
                            if (derived.insert(k.dst).second) d_changed = true;
                        }
                        break;
                    case ConstraintKind::Call:
                        break;
                    }
                }
            }

            // Violation checks V1–V4.
            bool impure = false;
            for (std::size_t ck : cis) {
                if (impure) break;
                const Constraint& k = program.constraints[ck];
                if (k.kind == ConstraintKind::Store) {
                    // V1: write to derived allocation memory.
                    if (k.base != kInvalidVar && derived.count(k.base)) {
                        impure = true;
                        break;
                    }
                    // V2: escape through memory write (strictly gated).
                    if (k.src != kInvalidVar && derived.count(k.src)) {
                        const bool exempt =
                            allow_spill && safe_store_slot[ck].has_value() &&
                            has_exact_load_of_slot.count(*safe_store_slot[ck]) != 0;
                        if (!exempt) {
                            impure = true;
                            break;
                        }
                    }
                } else if (k.kind == ConstraintKind::Call) {
                    // V4: used as call target.
                    if (k.target != kInvalidVar && derived.count(k.target)) {
                        impure = true;
                        break;
                    }
                    // V3: passed as consumed argument to any Call.
                    const u8 consumed = call_consumed_regs(ck);
                    for (const auto& ab : k.arg_map) {
                        if (ab.src_var == kInvalidVar || !derived.count(ab.src_var)) {
                            continue;
                        }
                        if (ab.stack_off.has_value() ||
                            (ab.reg.has_value() &&
                             (consumed & static_cast<u8>(reg_arg_bit(*ab.reg))) != 0)) {
                            impure = true;
                            break;
                        }
                    }
                }
            }
            impure_alloc_site[ci] = impure;
        }
    }

    // Build reverse static call graph callers_of[callee_ea] for internal functions.
    std::map<guest_ea, std::vector<guest_ea>> callers_of;
    {
        std::map<guest_ea, std::set<guest_ea>> callers_set;
        for (guest_ea fea : internal_funcs) {
            auto fcit = func_constraints.find(fea);
            if (fcit == func_constraints.end()) continue;
            for (std::size_t ci : fcit->second) {
                if (program.constraints[ci].kind != ConstraintKind::Call) continue;
                const ResolvedCall& rc = resolved_calls[ci];
                if (rc.unresolved) continue;
                for (guest_ea g : rc.targets) {
                    auto git = program.functions.find(g);
                    if (git != program.functions.end() &&
                        git->second.ret_var != kInvalidVar) {
                        callers_set[g].insert(fea);
                    }
                }
            }
        }
        for (auto& [callee, cs] : callers_set) {
            callers_of[callee].assign(cs.begin(), cs.end());
        }
    }

    // §3.5(a) Local evaluation helper.
    std::map<guest_ea, ReturnSummary> global_summaries;
    for (guest_ea fea : internal_funcs) {
        global_summaries[fea] = ReturnSummary::make_unset();
    }

    auto eval_function_summary = [&](guest_ea fea) -> ReturnSummary {
        const auto& fm = program.functions.at(fea);
        if (program.vars[fm.ret_var].locked) {
            return ReturnSummary::make_general();
        }
        auto fcit = func_constraints.find(fea);
        if (fcit == func_constraints.end()) {
            return ReturnSummary::make_unset();
        }
        const auto& cis = fcit->second;

        std::unordered_map<VarId, ReturnSummary> local_env;
        auto touch_var = [&](VarId v) {
            if (v == kInvalidVar || v >= program.vars.size()) return;
            if (local_env.find(v) != local_env.end()) return;
            const VarInfo& vi = program.vars[v];
            if (vi.locked) {
                local_env.emplace(v, ReturnSummary::make_general());
            } else if (is_pure_const_val(vi.initial_val)) {
                local_env.emplace(
                    v, ReturnSummary::make_const_only(vi.initial_val.consts,
                                                      max_sconst));
            } else if (!vi.initial_val.is_bottom()) {
                local_env.emplace(v, ReturnSummary::make_general());
            } else {
                local_env.emplace(v, ReturnSummary::make_unset());
            }
        };

        touch_var(fm.ret_var);
        for (const auto& [r, v] : fm.entry_regs) {
            touch_var(v);
            if (!program.vars[v].locked && reg_arg_bit(r) != emit::RegArgMask::None) {
                local_env[v] = ReturnSummary::make_param(ParamSource::make_reg(r), 0,
                                                         {}, max_sconst);
            }
        }
        for (const auto& [off, v] : fm.entry_stack_args) {
            touch_var(v);
            if (!program.vars[v].locked) {
                local_env[v] = ReturnSummary::make_param(
                    ParamSource::make_stack_arg(off), 0, {}, max_sconst);
            }
        }
        for (std::size_t ci : cis) {
            const Constraint& c = program.constraints[ci];
            touch_var(c.dst);
            touch_var(c.src);
            touch_var(c.rhs);
            touch_var(c.base);
            touch_var(c.opt_base2);
            touch_var(c.target);
            touch_var(c.ret_val);
            for (const auto& ab : c.arg_map) touch_var(ab.src_var);
        }

        auto get_local = [&](VarId v) -> const ReturnSummary& {
            static const ReturnSummary kUnset = ReturnSummary::make_unset();
            auto it = local_env.find(v);
            return (it != local_env.end()) ? it->second : kUnset;
        };

        std::unordered_map<std::int64_t, ReturnSummary> slot_summary;
        std::unordered_set<std::int64_t> has_exact_store;
        for (std::size_t ci : cis) {
            if (program.constraints[ci].kind == ConstraintKind::Store &&
                safe_store_slot[ci].has_value()) {
                has_exact_store.insert(*safe_store_slot[ci]);
            }
        }
        const ReturnSummary kGeneral = ReturnSummary::make_general();

        bool local_changed = true;
        while (local_changed) {
            local_changed = false;
            for (std::size_t ci : cis) {
                const Constraint& c = program.constraints[ci];
                switch (c.kind) {
                case ConstraintKind::Flow:
                    if (c.dst != kInvalidVar && c.src != kInvalidVar) {
                        if (join_summary_into(local_env[c.dst], get_local(c.src),
                                              max_sconst)) {
                            local_changed = true;
                        }
                    }
                    break;
                case ConstraintKind::Offset:
                    if (c.dst != kInvalidVar && c.base != kInvalidVar) {
                        if (c.opt_base2 == kInvalidVar &&
                            c.offset_expr.kind == OffsetKind::Const) {
                            const ReturnSummary shifted = shift_summary(
                                get_local(c.base), c.offset_expr.c, max_sconst);
                            if (join_summary_into(local_env[c.dst], shifted,
                                                  max_sconst)) {
                                local_changed = true;
                            }
                        } else {
                            if (get_local(c.base).kind != ReturnSummaryKind::Unset ||
                                (c.opt_base2 != kInvalidVar &&
                                 get_local(c.opt_base2).kind !=
                                     ReturnSummaryKind::Unset)) {
                                if (join_summary_into(local_env[c.dst], kGeneral,
                                                      max_sconst)) {
                                    local_changed = true;
                                }
                            }
                        }
                    }
                    break;
                case ConstraintKind::Arith:
                    if (c.dst != kInvalidVar && c.src != kInvalidVar) {
                        const bool has_rhs = (c.rhs != kInvalidVar);
                        const ReturnSummary res = eval_arith_summary(
                            get_local(c.src),
                            has_rhs ? get_local(c.rhs) : kGeneral,
                            has_rhs, c.arith_op, max_sconst);
                        if (join_summary_into(local_env[c.dst], res, max_sconst)) {
                            local_changed = true;
                        }
                    }
                    break;
                case ConstraintKind::Load:
                    if (c.dst != kInvalidVar) {
                        if (safe_load_slot[ci].has_value()) {
                            const std::int64_t rslot = *safe_load_slot[ci];
                            auto sit = slot_summary.find(rslot);
                            if (sit != slot_summary.end()) {
                                if (join_summary_into(local_env[c.dst], sit->second,
                                                      max_sconst)) {
                                    local_changed = true;
                                }
                            } else if (!has_exact_store.count(rslot)) {
                                // Unwritten FuncStack slot (caller frame / post-call drift).
                                if (join_summary_into(local_env[c.dst], kGeneral,
                                                      max_sconst)) {
                                    local_changed = true;
                                }
                            }
                        } else {
                            if (join_summary_into(local_env[c.dst], kGeneral,
                                                  max_sconst)) {
                                local_changed = true;
                            }
                        }
                    }
                    break;
                case ConstraintKind::Store:
                    if (safe_store_slot[ci].has_value() && c.src != kInvalidVar) {
                        if (join_summary_into(slot_summary[*safe_store_slot[ci]],
                                              get_local(c.src), max_sconst)) {
                            local_changed = true;
                        }
                    }
                    break;
                case ConstraintKind::Call: {
                    const VarId eff_dst =
                        (c.ret_val != kInvalidVar)
                            ? c.ret_val
                            : (c.is_tail ? fm.ret_var : kInvalidVar);
                    if (eff_dst == kInvalidVar) break;
                    const ResolvedCall& rc = resolved_calls[ci];
                    if (rc.unresolved) {
                        if (join_summary_into(local_env[eff_dst], kGeneral,
                                              max_sconst)) {
                            local_changed = true;
                        }
                        break;
                    }
                    ReturnSummary raw = ReturnSummary::make_unset();
                    for (guest_ea g : rc.targets) {
                        auto git = program.functions.find(g);
                        ReturnSummary callee_sum;
                        if (git != program.functions.end() &&
                            git->second.ret_var != kInvalidVar) {
                            callee_sum = global_summaries.at(g);
                        } else {
                            // External / no-body stub treated as FreshAlloc({}).
                            callee_sum = ReturnSummary::make_fresh_alloc({});
                        }
                        ReturnSummary composed;
                        switch (callee_sum.kind) {
                        case ReturnSummaryKind::Unset:
                            composed = ReturnSummary::make_unset();
                            break;
                        case ReturnSummaryKind::General:
                            composed = kGeneral;
                            break;
                        case ReturnSummaryKind::ConstOnly:
                        case ReturnSummaryKind::FreshAlloc:
                            composed = callee_sum;
                            break;
                        case ReturnSummaryKind::Param: {
                            const VarId arg_v =
                                find_arg_var(c.arg_map, callee_sum.param_src);
                            if (arg_v == kInvalidVar) {
                                composed = kGeneral;
                            } else {
                                const ReturnSummary& arg_sum = get_local(arg_v);
                                if (arg_sum.kind == ReturnSummaryKind::FreshAlloc) {
                                    composed = kGeneral;
                                } else {
                                    const ReturnSummary shifted = shift_summary(
                                        arg_sum, callee_sum.param_offset,
                                        max_sconst);
                                    composed =
                                        callee_sum.consts.empty()
                                            ? shifted
                                            : join_summary(
                                                  shifted,
                                                  ReturnSummary::make_const_only(
                                                      callee_sum.consts,
                                                      max_sconst),
                                                  max_sconst);
                                }
                            }
                            break;
                        }
                        }
                        join_summary_into(raw, composed, max_sconst);
                    }
                    // Monotone static purity filter_ci (P0-3).
                    if (raw.kind == ReturnSummaryKind::FreshAlloc &&
                        impure_alloc_site[ci]) {
                        raw = kGeneral;
                    }
                    if (join_summary_into(local_env[eff_dst], raw, max_sconst)) {
                        local_changed = true;
                    }
                    break;
                }
                }
            }
        }

        ReturnSummary res = get_local(fm.ret_var);
        // P1-5: locked ABI compatibility check.
        if (res.kind == ReturnSummaryKind::Param &&
            res.param_src.kind == ParamSourceKind::Reg &&
            fm.initial_abi.locks.reg_arg_mask &&
            !emit::has_reg_arg(fm.initial_abi.reg_arg_mask,
                               reg_arg_bit(res.param_src.gpr))) {
            res = kGeneral;
        }
        return res;
    };

    // §3.5(b) Interprocedural FIFO worklist fixpoint (ascending func_ea order).
    std::deque<guest_ea> q;
    std::unordered_set<guest_ea> in_q;
    for (guest_ea fea : internal_funcs) {
        q.push_back(fea);
        in_q.insert(fea);
    }

    while (!q.empty()) {
        const guest_ea fea = q.front();
        q.pop_front();
        in_q.erase(fea);

        const ReturnSummary new_sum = eval_function_summary(fea);
        if (join_summary_into(global_summaries[fea], new_sum, max_sconst)) {
            if (auto cit = callers_of.find(fea); cit != callers_of.end()) {
                for (guest_ea caller : cit->second) {
                    if (in_q.insert(caller).second) {
                        q.push_back(caller);
                    }
                }
            }
        }
    }

    return global_summaries;
}

SolverResult solve_unified(const UnifiedProgram& program,
                           const GlobalMemoryOracle& oracle,
                           const SolverConfig& cfg) {
    SolverResult result;

    // Phase 1.5: pre-solve static ReturnSummary inference (strictly read-only in Phase 2).
    if (cfg.enable_return_summaries) {
        result.return_summaries = compute_return_summaries(program, cfg);
    }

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
    const CallEspMap call_esp = build_call_esp_map(program);
    PassOutcome p1 = run_fixpoint_pass(
        program, oracle, cfg, /*is_pass2=*/false, result.return_summaries,
        call_esp, st, result.written_global_slots, result.retracted_global_slots);
    result.pass1_iters = p1.iters;
    bool hit_limit = p1.hit_iter_limit;
    // Rebuild written_global_slots strictly from the converged Pass 1 state so
    // transient worklist GlobalData+Any/mod(...) values that later widen to Top
    // cannot pollute Pass 2 PE .data injection.
    result.written_global_slots =
        collect_converged_written_global_slots(program, st, cfg);

    // Save Pass 1 baseline snapshot for clean Pass 2 re-runs.
    const SolverState pass1_baseline = st;

    // --- Pass 2: inject unwritten .data slots + retract-and-rerun on new writes ---
    bool pass2_hit_iter_limit = false;
    bool pass2_retracted_at_limit = false;
    for (std::size_t round = 0; round < cfg.max_pass2_rounds; ++round) {
        ++result.pass2_rounds;
        st = pass1_baseline;
        PassOutcome p2 = run_fixpoint_pass(
            program, oracle, cfg, /*is_pass2=*/true, result.return_summaries,
            call_esp, st, result.written_global_slots, result.retracted_global_slots);
        result.pass2_iters += p2.iters;
        if (p2.hit_iter_limit) {
            pass2_hit_iter_limit = true;
            hit_limit = true;
            break;
        }

        // Collect newly discovered global writes from the converged Pass 2 state.
        const std::vector<AccessOffset> pass2_written =
            collect_converged_written_global_slots(program, st, cfg);
        for (const auto& off : pass2_written) {
            record_written_global(result.written_global_slots, off);
        }

        // Check if any injected .data slot was hit by a newly discovered Store.
        std::vector<std::int64_t> newly_retracted;
        for (std::int64_t addr : p2.injected_data_slots) {
            if (is_offset_written(result.written_global_slots,
                                  AccessOffset::make_const(addr),
                                  cfg.ignore_unbounded_for_pe_data)) {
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
