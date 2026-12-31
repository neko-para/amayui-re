// Synthetic guard for Unified Constraint Dataflow (v2.1) core layer.
// Zero asset dependency: uses synthetic FakeOracle and hand-built programs.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "dataflow/unified_constraint.h"
#include "dataflow/unified_domain.h"
#include "dataflow/unified_export.h"
#include "dataflow/unified_extract.h"
#include "dataflow/unified_solver.h"

using namespace age::engine;
using namespace age::engine::dataflow::unified;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool has_diag(const SolverResult& res, DiagnosticCode code) {
    for (const auto& d : res.diagnostics) {
        if (d.code == code) return true;
    }
    return false;
}

class FakeOracle final : public GlobalMemoryOracle {
public:
    std::map<guest_ea, u32> ro_u32;
    std::map<guest_ea, u32> rw_u32;
    std::set<guest_ea> code_entries;
    guest_ea data_lo = 0x00500000u;
    guest_ea data_hi = 0x00600000u;
    mutable std::size_t read_u32_calls = 0;
    mutable std::size_t read_u16_calls = 0;
    mutable std::size_t read_u8_calls = 0;

    bool is_readonly(guest_ea addr) const override {
        return ro_u32.count(addr) != 0;
    }
    std::optional<u32> read_u32(guest_ea addr) const override {
        ++read_u32_calls;
        if (auto it = ro_u32.find(addr); it != ro_u32.end()) return it->second;
        if (auto it = rw_u32.find(addr); it != rw_u32.end()) return it->second;
        return std::nullopt;
    }
    std::optional<u16> read_u16(guest_ea addr) const override {
        ++read_u16_calls;
        if (auto it = ro_u32.find(addr); it != ro_u32.end()) {
            return static_cast<u16>(it->second & 0xFFFFu);
        }
        if (auto it = rw_u32.find(addr); it != rw_u32.end()) {
            return static_cast<u16>(it->second & 0xFFFFu);
        }
        return std::nullopt;
    }
    std::optional<u8> read_u8(guest_ea addr) const override {
        ++read_u8_calls;
        if (auto it = ro_u32.find(addr); it != ro_u32.end()) {
            return static_cast<u8>(it->second & 0xFFu);
        }
        if (auto it = rw_u32.find(addr); it != rw_u32.end()) {
            return static_cast<u8>(it->second & 0xFFu);
        }
        return std::nullopt;
    }
    bool in_pe_data_range(guest_ea addr) const override {
        return addr >= data_lo && addr < data_hi;
    }
    bool in_code_entries(guest_ea addr) const override {
        return code_entries.count(addr) != 0;
    }
};

// 1. OffsetExpr / AccessOffset algebraic laws, overflow safety, BottomOffset,
//    decrementing loops & negative indices.
void test_offset_and_access_lattice() {
    const auto bot = OffsetExpr::make_bottom();
    const auto any = OffsetExpr::make_any();
    const auto c0 = OffsetExpr::make_const(0);
    const auto c4 = OffsetExpr::make_const(4);
    const auto cm4 = OffsetExpr::make_const(-4);
    const auto c8 = OffsetExpr::make_const(8);
    const auto c6 = OffsetExpr::make_const(6);
    const auto cmin = OffsetExpr::make_const(std::numeric_limits<std::int64_t>::min());
    const auto cmax = OffsetExpr::make_const(std::numeric_limits<std::int64_t>::max());

    // Euclidean mod safety for negative values and INT64_MIN.
    check(emod(-1, 4) == 3, "emod(-1, 4) == 3");
    check(emod(-4, 4) == 0, "emod(-4, 4) == 0");
    check(emod(std::numeric_limits<std::int64_t>::min(), 4) == 0, "emod(INT64_MIN, 4) == 0");
    check(abs_diff_i64(std::numeric_limits<std::int64_t>::max(),
                       std::numeric_limits<std::int64_t>::min()) ==
              std::numeric_limits<std::uint64_t>::max(),
          "abs_diff_i64(INT64_MAX, INT64_MIN) exact unsigned");

    // Idempotence, commutativity, associativity.
    const std::vector<OffsetExpr> elems = {bot, c0, c4, cm4, c6, c8, any,
                                           OffsetExpr::make_congruent(0, 4),
                                           OffsetExpr::make_congruent(2, 4)};
    for (const auto& a : elems) {
        check(join_offset(a, a) == a, "join_offset idempotent");
        check(join_offset(bot, a) == a, "join_offset bot identity");
        check(join_offset(any, a) == any, "join_offset any absorber");
        for (const auto& b : elems) {
            check(join_offset(a, b) == join_offset(b, a), "join_offset commutative");
            check(leq_offset(a, join_offset(a, b)), "join_offset upper bound");
            check(leq_offset(b, join_offset(a, b)), "join_offset upper bound rhs");
            for (const auto& c : elems) {
                check(join_offset(join_offset(a, b), c) ==
                          join_offset(a, join_offset(b, c)),
                      "join_offset associative");
            }
        }
    }

    // Overflow-safe join of INT64_MIN and INT64_MAX.
    const OffsetExpr j_minmax = join_offset(cmin, cmax);
    check(j_minmax.kind == OffsetKind::Any || j_minmax.kind == OffsetKind::Congruent,
          "join_offset(INT64_MIN, INT64_MAX) no UB");
    check(j_minmax.kind == OffsetKind::Congruent ? j_minmax.s == std::numeric_limits<std::uint64_t>::max() : true,
          "join_offset(INT64_MIN, INT64_MAX) valid stride");

    // Decrementing loop & negative index converge cleanly.
    const OffsetExpr dec = join_offset(c8, add_offset(c8, cm4));
    check(dec.kind == OffsetKind::Congruent && dec.rem == 0 && dec.s == 4,
          "decrementing step -4 joins to mod(0,4)");
    check(join_offset(dec, cm4) == dec, "negative index -4 stays in mod(0,4)");
    check(join_offset(c4, c6) == OffsetExpr::make_congruent(0, 2),
          "join(4, 6) == mod(0, 2)");
    check(join_offset(OffsetExpr::make_const(4), OffsetExpr::make_const(5)) == any,
          "join(4, 5) == Any");

    // add_access_offset: BottomOffset MUST return nullopt.
    const auto r_acc = AccessOffset::make_strided_range(0x10, 4, true, 0x20);
    check(!add_access_offset(bot, r_acc).has_value(),
          "add_access_offset(BottomOffset, ...) == nullopt");
    const auto shifted = add_access_offset(c4, r_acc);
    check(shifted.has_value() && shifted->base_c == 0x14 && shifted->max_c == 0x24,
          "add_access_offset shifts bounded StridedRange");

    // matches symmetry and precision.
    const auto r1 = AccessOffset::make_strided_range(0, 6, true, 6);
    const auto r2 = AccessOffset::make_strided_range(4, 4, true, 8);
    check(!matches(r1, r2), "{0,6} and {4,8} do not intersect");
    check(!matches(r2, r1), "matches symmetric");
    check(matches(r_acc, AccessOffset::make_const(0x18)), "StridedRange matches in-bounds const");
    check(!matches(r_acc, AccessOffset::make_const(0x1A)), "StridedRange rejects unaligned const");
    check(!matches(r_acc, AccessOffset::make_const(0x24)), "StridedRange rejects out-of-bounds const");
    check(matches(AccessOffset::make_congruent(2, 4), AccessOffset::make_const(-2)),
          "Congruent(2,4) matches negative -2");
}

// 2. PtrSet multi-inheritance zero-merge (Derived+0x14 & BaseB+0 coexist).
void test_ptrset_multi_inheritance() {
    FakeOracle oracle;
    UnifiedProgram prog;
    const RegionId r_derived = RegionId::heap_or_param(1);
    const RegionId r_baseB = RegionId::heap_or_param(2);

    const VarId v_der = prog.new_var("der", 0x401000,
                                     AbstractValue::make_ptr(r_derived, OffsetExpr::make_const(0)));
    const VarId v_sub = prog.new_var("sub", 0x401000);
    const VarId v_b = prog.new_var("baseB", 0x402000,
                                   AbstractValue::make_ptr(r_baseB, OffsetExpr::make_const(0)));
    const VarId v_ecx = prog.new_var("ecx_param", 0x403000);

    prog.add_offset(0x401000, 0x401004, v_sub, v_der, OffsetExpr::make_const(0x14));
    prog.add_flow(0x401000, 0x401008, v_ecx, v_sub);
    prog.add_flow(0x402000, 0x402008, v_ecx, v_b);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "multi-inheritance converged");
    const AbstractValue& ecx_val = res.var_vals[v_ecx];
    check(ecx_val.kind() == ValueKind::PtrSet && ecx_val.ptrs.size() == 2,
          "ecx holds 2 distinct regions");
    check(ecx_val.ptrs.at(r_derived) == OffsetExpr::make_const(0x14),
          "Derived keeps offset 0x14");
    check(ecx_val.ptrs.at(r_baseB) == OffsetExpr::make_const(0),
          "BaseB keeps offset 0");
}

// 3. ConstVal + Demand zero-pollution promotion.
void test_zero_pollution_demand_promotion() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00418FC0u);

    const AbstractValue sc = AbstractValue::make_scalar();
    const AbstractValue p = AbstractValue::make_ptr(
        RegionId::heap_or_param(1), OffsetExpr::make_const(0x10));
    const AbstractValue c_fn = AbstractValue::make_const(0x00418FC0u);
    const AbstractValue c_data = AbstractValue::make_const(0x00501000u);
    const AbstractValue c_num = AbstractValue::make_const(42u);

    const Demand d_fn = Demand::used_as_fn_ptr();
    const Demand d_ptr = Demand::used_as_ptr();

    check(promote_value_by_demand(sc, d_fn, oracle, nullptr) == sc,
          "UsedAsFnPtr does not pollute Scalar");
    check(promote_value_by_demand(p, d_fn, oracle, nullptr) == p,
          "UsedAsFnPtr does not pollute PtrSet");
    check(promote_value_by_demand(sc, d_ptr, oracle, nullptr) == sc,
          "UsedAsPtr does not pollute Scalar");
    check(!promote_value_by_demand(c_num, d_fn, oracle, nullptr).has_fn(),
          "non-code constant 42 not promoted to FnPtr");
    const AbstractValue prom_fn = promote_value_by_demand(c_fn, d_fn, oracle, nullptr);
    check(prom_fn.has_fn() && prom_fn.fn_targets.count(0x00418FC0u) == 1,
          "code entry constant promoted to FnPtr");
    const AbstractValue prom_ptr = promote_value_by_demand(c_data, d_ptr, oracle, nullptr);
    check(prom_ptr.has_ptr() &&
              prom_ptr.ptrs.at(RegionId::global_data()) == OffsetExpr::make_const(0x00501000),
          "PE data constant promoted to GlobalData PtrSet");
    // Reverse: FnPtr not polluted by UsedAsPtr.
    const AbstractValue fp = AbstractValue::make_fn_ptr({0x00418FC0u});
    check(promote_value_by_demand(fp, d_ptr, oracle, nullptr) == fp,
          "UsedAsPtr does not pollute FnPtr");
}

// 4. Order-independent has_partial_write confluence invariant.
void test_partial_write_order_independence() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00401000u);

    auto run_order = [&](bool partial_first) -> AbstractValue {
        UnifiedProgram prog;
        const RegionId r = RegionId::heap_or_param(10);
        const VarId base = prog.new_var("obj", 0x401000,
                                        AbstractValue::make_ptr(r, OffsetExpr::make_const(0)));
        const VarId v_ptr = prog.new_var("ptr", 0x401000,
                                         AbstractValue::make_fn_ptr({0x00401000u}));
        const VarId v_byte = prog.new_var("b", 0x401000, AbstractValue::make_scalar());
        const VarId out = prog.new_var("out", 0x401000);
        if (partial_first) {
            prog.add_store(0x401000, 0x401001, base, AccessOffset::make_const(0), v_byte, 1);
            prog.add_store(0x401000, 0x401002, base, AccessOffset::make_const(0), v_ptr, 4);
        } else {
            prog.add_store(0x401000, 0x401001, base, AccessOffset::make_const(0), v_ptr, 4);
            prog.add_store(0x401000, 0x401002, base, AccessOffset::make_const(0), v_byte, 1);
        }
        prog.add_load(0x401000, 0x401003, out, base, AccessOffset::make_const(0), 4);
        return solve_unified(prog, oracle).var_vals[out];
    };

    const AbstractValue a = run_order(true);
    const AbstractValue b = run_order(false);
    check(a.is_top && b.is_top, "partial write + FnPtr yields Top in both orders");

    // Scalar-only partial write stays Scalar.
    {
        UnifiedProgram prog;
        const RegionId r = RegionId::heap_or_param(11);
        const VarId base = prog.new_var("obj", 0x401000,
                                        AbstractValue::make_ptr(r, OffsetExpr::make_const(0)));
        const VarId v_sc = prog.new_var("sc", 0x401000, AbstractValue::make_scalar());
        const VarId out = prog.new_var("out", 0x401000);
        prog.add_store(0x401000, 0x401001, base, AccessOffset::make_const(0), v_sc, 4);
        prog.add_store(0x401000, 0x401002, base, AccessOffset::make_const(0), v_sc, 1);
        prog.add_load(0x401000, 0x401003, out, base, AccessOffset::make_const(0), 4);
        const AbstractValue v = solve_unified(prog, oracle).var_vals[out];
        check(v.kind() == ValueKind::Scalar, "partial write + Scalar stays Scalar");
    }

    // Unaligned cross-slot write marks both [0,4) and [4,8).
    {
        RegionStorage rs;
        const auto changed = mark_partial_write_overlapping(rs, 2, 4);
        check(changed.size() == 2 && changed[0] == 0 && changed[1] == 4,
              "unaligned [2,6) marks slots 0 and 4");
        check(rs.fields[0].has_partial_write && rs.fields[4].has_partial_write,
              "both overlapping slots have has_partial_write");
    }
}

// 5. strided_writes isolation (exact slots preserved, Const load merges both).
void test_strided_writes_isolation() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00401111u);
    oracle.code_entries.insert(0x00402222u);

    UnifiedProgram prog;
    const RegionId r = RegionId::heap_or_param(20);
    const VarId base = prog.new_var("obj", 0x401000,
                                    AbstractValue::make_ptr(r, OffsetExpr::make_const(0)));
    const VarId exact_v = prog.new_var("exact", 0x401000, AbstractValue::make_const(0x00401111u));
    const VarId stride_v = prog.new_var("stride", 0x401000, AbstractValue::make_const(0x00402222u));
    const VarId out_in = prog.new_var("out_in", 0x401000);
    const VarId out_out = prog.new_var("out_out", 0x401000);

    prog.add_store(0x401000, 0x401001, base, AccessOffset::make_const(0x04), exact_v, 4);
    prog.add_store(0x401000, 0x401002, base,
                   AccessOffset::make_strided_range(0x00, 4, true, 0x10), stride_v, 4);
    prog.add_store(0x401000, 0x401003, base, AccessOffset::make_const(0x40), exact_v, 4);
    prog.add_load(0x401000, 0x401004, out_in, base, AccessOffset::make_const(0x04), 4);
    prog.add_load(0x401000, 0x401005, out_out, base, AccessOffset::make_const(0x40), 4);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.var_vals[out_in].consts.size() == 2,
          "Const load inside strided range merges exact + strided_writes");
    check(res.var_vals[out_out].consts.size() == 1 &&
              res.var_vals[out_out].consts.count(0x00401111u) == 1,
          "exact slot outside strided range untouched");
}

// 6. Store(Top, ...) does not pollute written_global_slots; unbounded global
//    indexed load never calls oracle.read_u32.
void test_global_top_store_and_unbounded_load() {
    FakeOracle oracle;
    oracle.rw_u32[0x00500100u] = 0x12345678u;

    UnifiedProgram prog;
    const VarId v_top = prog.new_var("top", 0x401000, AbstractValue::make_top());
    const VarId v_val = prog.new_var("val", 0x401000, AbstractValue::make_const(1u));
    const VarId v_g = prog.new_var("g", 0x401000,
                                   AbstractValue::make_ptr(RegionId::global_data(),
                                                           OffsetExpr::make_const(0x00500100)));
    const VarId out_c = prog.new_var("out_c", 0x401000);
    const VarId out_u = prog.new_var("out_u", 0x401000);

    prog.add_store(0x401000, 0x401001, v_top, AccessOffset::make_const(0), v_val, 4);
    prog.add_load(0x401000, 0x401002, out_c, v_g, AccessOffset::make_const(0), 4);

    const SolverResult res1 = solve_unified(prog, oracle);
    check(res1.written_global_slots.empty(),
          "Store(Top, ...) does NOT add Any to written_global_slots");
    check(res1.var_vals[out_c].consts.count(0x12345678u) == 1,
          "unwritten .data Const slot still injected despite Store(Top)");

    // Unbounded StridedRange global load must NOT call oracle.read_*.
    FakeOracle oracle2;
    oracle2.rw_u32[0x00500200u] = 0xDEADBEEFu;
    UnifiedProgram prog2;
    const VarId v_g2 = prog2.new_var("g2", 0x401000,
                                     AbstractValue::make_ptr(RegionId::global_data(),
                                                             OffsetExpr::make_const(0x00500200)));
    const VarId out2 = prog2.new_var("out2", 0x401000);
    prog2.add_load(0x401000, 0x401001, out2, v_g2,
                   AccessOffset::make_strided_range(0, 4, false, 0), 4);
    const SolverResult res2 = solve_unified(prog2, oracle2);
    check(oracle2.read_u32_calls == 0 && oracle2.read_u16_calls == 0 &&
              oracle2.read_u8_calls == 0,
          "unbounded global StridedRange load never scans PE oracle");
    check(has_diag(res2, DiagnosticCode::IndexedAccessUnknown),
          "unbounded global load emits indexed_access_unknown");
}

// 7. Pass 2 retract-and-rerun when a newly discovered pointer writes to an
//    injected .data slot.
void test_pass2_retraction() {
    FakeOracle oracle;
    // Slot 0x00500010 holds pointer to slot 0x00500020 (only discovered in Pass 2!).
    oracle.rw_u32[0x00500010u] = 0x00500020u;
    oracle.rw_u32[0x00500020u] = 0xCAFEBABEu;

    UnifiedProgram prog;
    const VarId g10 = prog.new_var("g10", 0x401000,
                                   AbstractValue::make_ptr(RegionId::global_data(),
                                                           OffsetExpr::make_const(0x00500010)));
    const VarId g20 = prog.new_var("g20", 0x401000,
                                   AbstractValue::make_ptr(RegionId::global_data(),
                                                           OffsetExpr::make_const(0x00500020)));
    const VarId loaded_ptr = prog.new_var("loaded_ptr", 0x401000);
    const VarId val_new = prog.new_var("val_new", 0x401000, AbstractValue::make_const(0x99u));
    const VarId read_20 = prog.new_var("read_20", 0x401000);

    // Read .data[0x500020] BEFORE discovering the indirect write via .data[0x500010],
    // forcing Pass 2 round 1 to inject 0xCAFEBABE and round 2 to cleanly retract it!
    prog.add_load(0x401000, 0x401001, read_20, g20, AccessOffset::make_const(0), 4);
    prog.add_load(0x401000, 0x401002, loaded_ptr, g10, AccessOffset::make_const(0), 4);
    prog.add_store(0x401000, 0x401003, loaded_ptr, AccessOffset::make_const(0), val_new, 4);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "Pass 2 retraction converged");
    check(res.pass2_rounds >= 2, "Pass 2 re-ran after retracting newly written .data slot");
    check(res.retracted_global_slots.count(0x00500020) == 1,
          "slot 0x00500020 retracted");
    check(res.var_vals[read_20].consts.count(0xCAFEBABEu) == 0,
          "retracted PE initial value 0xCAFEBABE absent after clean re-run");
    check(has_diag(res, DiagnosticCode::MutableGlobalSlot),
          "retracted slot emits mutable_global_slot");
}

// 8. Call ecx reg_arg_mask gating + A -> B -> C tailcall full AbiSummary propagation.
void test_call_gating_and_tailcall_propagation() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00401000u);  // A
    oracle.code_entries.insert(0x00402000u);  // B
    oracle.code_entries.insert(0x00403000u);  // C
    oracle.code_entries.insert(0x00404000u);  // cdecl callback

    UnifiedProgram prog;
    AbiSummary c_abi;
    c_abi.reg_arg_mask = emit::RegArgMask::Ecx | emit::RegArgMask::Edx;
    c_abi.stack_arg_bytes = StackArgBytes::known(8);
    c_abi.ret_bytes = RetBytesLat::known(8);
    c_abi.cleanup = CleanupLat::Callee;
    c_abi.return_kind = ReturnKindLat::U32;
    c_abi.noreturn = NoReturnLat::Returns;

    auto& fA = prog.add_function(0x00401000u);
    auto& fB = prog.add_function(0x00402000u);
    auto& fC = prog.add_function(0x00403000u, c_abi);
    auto& fCdecl = prog.add_function(0x00404000u);  // reg_arg_mask == None

    const VarId c_ecx_in = prog.new_var("C_ecx", 0x00403000u);
    fC.entry_regs[Gpr32::Ecx] = c_ecx_in;
    const VarId cdecl_ecx_in = prog.new_var("cdecl_ecx", 0x00404000u);
    fCdecl.entry_regs[Gpr32::Ecx] = cdecl_ecx_in;

    const VarId v_target_B = prog.new_var("tgtB", 0x00401000u,
                                          AbstractValue::make_fn_ptr({0x00402000u}));
    const VarId v_target_C = prog.new_var("tgtC", 0x00402000u,
                                          AbstractValue::make_fn_ptr({0x00403000u}));
    const VarId v_target_cdecl = prog.new_var("tgtCdecl", 0x00401000u,
                                              AbstractValue::make_fn_ptr({0x00404000u}));
    const VarId v_caller_ecx = prog.new_var("caller_ecx", 0x00401000u,
                                            AbstractValue::make_ptr(RegionId::heap_or_param(99),
                                                                    OffsetExpr::make_const(0)));
    (void)fA;
    (void)fB;

    // A tail-calls B; B tail-calls C.
    prog.add_call(0x00401000u, 0x00401010u, v_target_B, {}, kInvalidVar, /*is_tail=*/true, "direct");
    prog.add_call(0x00402000u, 0x00402010u, v_target_C, {}, kInvalidVar, /*is_tail=*/true, "direct");
    // Call to both C and cdecl with ecx live.
    prog.add_call(0x00401000u, 0x00401020u, v_target_C,
                  {{Gpr32::Ecx, std::nullopt, v_caller_ecx}}, kInvalidVar, false, "reg");
    prog.add_call(0x00401000u, 0x00401030u, v_target_cdecl,
                  {{Gpr32::Ecx, std::nullopt, v_caller_ecx}}, kInvalidVar, false, "reg");

    const SolverResult res = solve_unified(prog, oracle);
    check(res.var_vals[c_ecx_in].has_ptr(),
          "C receives ecx when reg_arg_mask includes Ecx");
    check(res.var_vals[cdecl_ecx_in].is_bottom(),
          "cdecl callback does NOT absorb ecx");
    const AbiSummary& a_abi = res.func_abis.at(0x00401000u);
    check(emit::has_reg_arg(a_abi.reg_arg_mask, emit::RegArgMask::Ecx) &&
              emit::has_reg_arg(a_abi.reg_arg_mask, emit::RegArgMask::Edx) &&
              a_abi.stack_arg_bytes == StackArgBytes::known(8) &&
              a_abi.ret_bytes == RetBytesLat::known(8) &&
              a_abi.cleanup == CleanupLat::Callee &&
              a_abi.return_kind == ReturnKindLat::U32 &&
              a_abi.noreturn == NoReturnLat::Returns,
          "A inherits FULL AbiSummary from tail call chain A -> B -> C");
}

// 9. Offset dual-reg scale==1, Congruent backward UsedAsPtr, FnPtr arithmetic.
void test_offset_dual_congruent_and_fn_arith() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00401000u);

    const RegionId r1 = RegionId::heap_or_param(1);
    const RegionId r2 = RegionId::heap_or_param(2);
    const AbstractValue p1 = AbstractValue::make_ptr(r1, OffsetExpr::make_const(0x10));
    const AbstractValue p2 = AbstractValue::make_ptr(r2, OffsetExpr::make_const(0x0));
    const AbstractValue c4 = AbstractValue::make_const(4u);
    const AbstractValue sc = AbstractValue::make_scalar();

    const AbstractValue d1 = apply_offset_dual(p1, c4, 8);
    check(d1.ptrs.at(r1) == OffsetExpr::make_const(0x1C),
          "dual-reg PtrSet + single ConstVal(4) + disp(8) == Const(0x1C)");
    const AbstractValue d2 = apply_offset_dual(sc, p2, 0);
    check(d2.ptrs.at(r2) == OffsetExpr::make_any(),
          "dual-reg Scalar + PtrSet symmetric -> Any offset");
    const AbstractValue d3 = apply_offset_dual(p1, p2, 0);
    check(d3.is_top, "dual-reg PtrSet + PtrSet -> Top");

    // Congruent backward UsedAsPtr + FnPtr arithmetic diagnostic.
    UnifiedProgram prog;
    const VarId base_c = prog.new_var("base_c", 0x401000u, AbstractValue::make_const(0x00500100u));
    const VarId derived = prog.new_var("derived", 0x401000u);
    const VarId sink = prog.new_var("sink", 0x401000u);
    const VarId fn_v = prog.new_var("fn_v", 0x401000u, AbstractValue::make_fn_ptr({0x00401000u}));
    const VarId fn_bad = prog.new_var("fn_bad", 0x401000u);

    prog.add_offset(0x401000u, 0x401001u, derived, base_c, OffsetExpr::make_congruent(0, 4));
    prog.add_load(0x401000u, 0x401002u, sink, derived, AccessOffset::make_const(0), 4);
    prog.add_arith(0x401000u, 0x401003u, fn_bad, fn_v,
                   prog.new_var("one", 0x401000u, AbstractValue::make_const(1u)), ArithOp::Add);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.var_dems[base_c].as_ptr,
          "Congruent Offset propagates UsedAsPtr backward to base");
    check(res.var_vals[fn_bad].is_top, "FnPtr arithmetic degrades to Top");
    check(has_diag(res, DiagnosticCode::FnPtrArithmetic),
          "FnPtr arithmetic emits fn_ptr_arithmetic");
}

// 10. locked priority & conflict diagnostic.
void test_locked_priority() {
    FakeOracle oracle;
    UnifiedProgram prog;

    AbiSummary locked_abi;
    locked_abi.cleanup = CleanupLat::Callee;
    locked_abi.locks.cleanup = true;
    prog.add_function(0x00401000u, locked_abi);

    AbiSummary conflict_abi;
    conflict_abi.cleanup = CleanupLat::Caller;
    prog.add_function(0x00402000u, conflict_abi);

    const VarId t2 = prog.new_var("t2", 0x00401000u,
                                  AbstractValue::make_fn_ptr({0x00402000u}));
    prog.add_call(0x00401000u, 0x00401010u, t2, {}, kInvalidVar, /*is_tail=*/true, "direct");

    const VarId locked_v = prog.new_var("lv", 0x00401000u);
    prog.lock_var(locked_v, AbstractValue::make_const(0x777u));
    const VarId other_v = prog.new_var("ov", 0x00401000u, AbstractValue::make_const(0x888u));
    prog.add_flow(0x00401000u, 0x00401020u, locked_v, other_v);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.func_abis.at(0x00401000u).cleanup == CleanupLat::Callee,
          "locked ABI field not overwritten");
    check(has_diag(res, DiagnosticCode::AbiConflict),
          "locked ABI conflict emits abi_conflict");
    check(res.var_vals[locked_v].consts.size() == 1 &&
              res.var_vals[locked_v].consts.count(0x777u) == 1,
          "locked var not overwritten by join");
}

// 11. Synthetic VM dispatch table (rep stosd + const Store + bounded Load + Call
//     + zero pollution on sibling sub-object at +0xAA514).
void test_synthetic_vm_dispatch_table() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00418E30u);  // default handler (rep stosd)
    oracle.code_entries.insert(0x00418FC0u);  // override handler
    oracle.code_entries.insert(0x004904D0u);  // sibling Reg object vtable

    UnifiedProgram prog;
    const RegionId esi_r = RegionId::heap_or_param(42);
    const VarId esi = prog.new_var("esi", 0x00415640u,
                                   AbstractValue::make_ptr(esi_r, OffsetExpr::make_const(0)));
    const VarId h_default = prog.new_var("h_default", 0x00415640u,
                                         AbstractValue::make_const(0x00418E30u));
    const VarId h_ovr = prog.new_var("h_ovr", 0x00415640u,
                                     AbstractValue::make_const(0x00418FC0u));
    const VarId sub_vtbl = prog.new_var("sub_vtbl", 0x00415640u,
                                        AbstractValue::make_const(0x004904D0u));
    const VarId fn = prog.new_var("fn", 0x00411900u);

    // rep stosd at [esi+0xA509C..0xA6098]
    prog.add_store(0x00415640u, 0x00415E06u, esi,
                   AccessOffset::make_strided_range(0xA509C, 4, true, 0xA6098), h_default, 4);
    // Const override store at [esi+0xA50A0]
    prog.add_store(0x00415640u, 0x00415E20u, esi,
                   AccessOffset::make_const(0xA50A0), h_ovr, 4);
    // Sibling sub-object at [esi+0xAA514]
    prog.add_store(0x00415640u, 0x00415E50u, esi,
                   AccessOffset::make_const(0xAA514), sub_vtbl, 4);
    // Bounded load + indirect call in sub_411900
    prog.add_load(0x00411900u, 0x00411A6Fu, fn, esi,
                  AccessOffset::make_strided_range(0xA509C, 4, true, 0xA6098), 4);
    prog.add_call(0x00411900u, 0x00411A75u, fn, {}, kInvalidVar, false, "mem");

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "VM dispatch table converged");
    const AbstractValue& fn_val = res.var_vals[fn];
    check(fn_val.fn_targets.count(0x00418E30u) == 1 &&
              fn_val.fn_targets.count(0x00418FC0u) == 1 &&
              fn_val.fn_targets.count(0x004904D0u) == 0,
          "VM dispatch recovers exact handlers and excludes sibling +0xAA514");
    const FieldSlot& sib_slot = res.regions.at(esi_r).fields.at(0xAA514);
    check(!sib_slot.val.has_fn() && !sib_slot.dem.as_fn_ptr,
          "sibling sub-object +0xAA514 has zero FnPtr pollution");
}

// 12. Remaining diagnostics coverage.
void test_remaining_diagnostics() {
    FakeOracle oracle;

    // ptrset_overflow & targets_overflow
    {
        SolverConfig cfg;
        cfg.max_ptr_set = 2;
        cfg.max_fn_targets = 2;
        UnifiedProgram prog;
        const VarId p = prog.new_var("p", 0x401000u);
        for (u32 i = 1; i <= 3; ++i) {
            const VarId pi = prog.new_var("pi", 0x401000u,
                                          AbstractValue::make_ptr(RegionId::heap_or_param(i),
                                                                  OffsetExpr::make_const(0)));
            prog.add_flow(0x401000u, 0x401000u + i, p, pi);
        }
        const VarId f = prog.new_var("f", 0x401000u);
        for (u32 i = 1; i <= 3; ++i) {
            const VarId fi = prog.new_var("fi", 0x401000u,
                                          AbstractValue::make_fn_ptr({0x405000u + i * 0x10u}));
            prog.add_flow(0x401000u, 0x401010u + i, f, fi);
        }
        const SolverResult res = solve_unified(prog, oracle, cfg);
        check(has_diag(res, DiagnosticCode::PtrSetOverflow), "emits ptrset_overflow");
        check(has_diag(res, DiagnosticCode::TargetsOverflow), "emits targets_overflow");
    }

    // strided_ptr_loop & missing_promoted_reg_arg
    {
        UnifiedProgram prog;
        const RegionId r = RegionId::heap_or_param(5);
        const VarId p = prog.new_var("p", 0x401000u,
                                     AbstractValue::make_ptr(r, OffsetExpr::make_const(0)));
        const VarId p_next = prog.new_var("p_next", 0x401000u);
        prog.add_offset(0x401000u, 0x401001u, p_next, p, OffsetExpr::make_const(-4));
        prog.add_flow(0x401000u, 0x401002u, p, p_next, /*is_backedge=*/true);

        AbiSummary need_ecx;
        need_ecx.reg_arg_mask = emit::RegArgMask::Ecx;
        prog.add_function(0x402000u, need_ecx);
        const VarId tgt = prog.new_var("tgt", 0x401000u, AbstractValue::make_fn_ptr({0x402000u}));
        prog.add_call(0x401000u, 0x401010u, tgt, {}, kInvalidVar, false, "direct",
                      emit::RegArgMask::Eax);  // Ecx missing!

        const SolverResult res = solve_unified(prog, oracle);
        check(has_diag(res, DiagnosticCode::StridedPtrLoop), "emits strided_ptr_loop");
        check(has_diag(res, DiagnosticCode::MissingPromotedRegArg),
              "emits missing_promoted_reg_arg");
    }

    // round_limit_reached
    {
        SolverConfig cfg;
        cfg.max_worklist_iters = 0;
        UnifiedProgram prog;
        const VarId a = prog.new_var("a", 0x401000u, AbstractValue::make_const(1u));
        const VarId b = prog.new_var("b", 0x401000u);
        prog.add_flow(0x401000u, 0x401001u, b, a);
        const SolverResult res = solve_unified(prog, oracle, cfg);
        check(has_diag(res, DiagnosticCode::RoundLimitReached),
              "emits round_limit_reached");
    }
}

// 13. 5 TSV exports headers & byte-for-byte determinism across repeated runs.
void test_tsv_exports_and_determinism() {
    FakeOracle oracle;
    oracle.code_entries.insert(0x00401000u);
    UnifiedProgram prog;
    AbiSummary abi;
    abi.reg_arg_mask = emit::RegArgMask::Ecx;
    abi.cleanup = CleanupLat::Callee;
    abi.ret_bytes = RetBytesLat::known(4);
    abi.stack_arg_bytes = StackArgBytes::known(4);
    abi.return_kind = ReturnKindLat::U32;
    abi.noreturn = NoReturnLat::Returns;
    prog.add_function(0x00401000u, abi);
    const VarId r_var = prog.new_var("r", 0x00401000u,
                                     AbstractValue::make_ptr(RegionId::func_stack(0x00401000u),
                                                             OffsetExpr::make_const(0)));
    const VarId c_var = prog.new_var("c", 0x00401000u, AbstractValue::make_const(0x00401000u));
    prog.add_store(0x00401000u, 0x00401004u, r_var, AccessOffset::make_const(0), c_var, 4);
    const VarId t = prog.new_var("t", 0x00401000u, AbstractValue::make_fn_ptr({0x00401000u}));
    prog.add_call(0x00401000u, 0x00401008u, t, {}, kInvalidVar, false, "direct");

    const SolverResult r1 = solve_unified(prog, oracle);
    const SolverResult r2 = solve_unified(prog, oracle);

    const std::string reg1 = export_regions_tsv(r1);
    const std::string fld1 = export_fields_tsv(r1);
    const std::string fn1 = export_fn_ptrs_tsv(r1);
    const std::string abi1 = export_abi_summary_tsv(r1);
    const std::string diag1 = export_diagnostics_tsv(r1);

    check(reg1.rfind("region_id\tcanonical_id\tkind\tsize_hint\tfield_count\n", 0) == 0,
          "regions.tsv header exact");
    check(fld1.rfind("canonical_region\toffset_expr\twidth\tabstract_value\tsources\n", 0) == 0,
          "fields.tsv header exact");
    check(fn1.rfind("site_ea\ttarget_kind\ttarget_var\ttargets\tabi_reg_mask\t"
                    "stack_args\tret_bytes\tcleanup\treturn_kind\tnoreturn\tsource\n", 0) == 0,
          "fn_ptrs.tsv header exact");
    check(abi1.rfind("func_ea\treg_arg_mask\tstack_args\tret_bytes\tcleanup\t"
                     "return_kind\tnoreturn\tsource\n", 0) == 0,
          "abi_summary.tsv header exact");
    check(diag1.rfind("code\tfunc_ea\tea\tregion\toffset\tdetail\n", 0) == 0,
          "diagnostics.tsv header exact");

    check(reg1 == export_regions_tsv(r2) &&
              fld1 == export_fields_tsv(r2) &&
              fn1 == export_fn_ptrs_tsv(r2) &&
              abi1 == export_abi_summary_tsv(r2) &&
              diag1 == export_diagnostics_tsv(r2),
          "all 5 TSV exports deterministic across runs");
}

// ---------------------------------------------------------------------------
// Phase 1 Extractor Guards (synthetic x86-32 machine code bytes)
// ---------------------------------------------------------------------------

// 14. fs:[0] SEH read produces zero GlobalData memory access.
void test_extract_seh_exemption() {
    // 64 A1 00 00 00 00  = mov eax, fs:[0]
    // 64 A3 00 00 00 00  = mov fs:[0], eax
    // C3                 = ret
    const std::vector<u8> code = {
        0x64, 0xA1, 0x00, 0x00, 0x00, 0x00,
        0x64, 0xA3, 0x00, 0x00, 0x00, 0x00,
        0xC3,
    };
    UnifiedProgram prog;
    const auto stats = extract_function_from_bytes(prog, 0x00401000u, code, 0x00401000u);
    check(stats.seh_exempt_loads == 1 && stats.seh_exempt_stores == 1,
          "fs:[0] read and write exempted as SEH");
    bool any_mem = false;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Load || c.kind == ConstraintKind::Store) {
            any_mem = true;
        }
    }
    check(!any_mem, "fs:[0] produces zero Load/Store constraints");
}

// 15. rep stosd with constant ecx = 0x400 produces bounded StridedRange(0, 4, 0xFFC) Store.
void test_extract_rep_stosd_bounded() {
    // B9 00 04 00 00  = mov ecx, 0x400
    // F3 AB           = rep stosd
    // C3              = ret
    const std::vector<u8> code = {
        0xB9, 0x00, 0x04, 0x00, 0x00,
        0xF3, 0xAB,
        0xC3,
    };
    UnifiedProgram prog;
    const auto stats = extract_function_from_bytes(prog, 0x00401000u, code, 0x00401000u);
    check(stats.string_stosd == 1, "rep stosd recognized");
    bool found_bounded = false;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Store &&
            c.access_offset.kind == AccessOffsetKind::StridedRange &&
            c.access_offset.base_c == 0 &&
            c.access_offset.s == 4 &&
            c.access_offset.has_max &&
            c.access_offset.max_c == 0xFFC &&
            c.width == 4) {
            found_bounded = true;
        }
    }
    check(found_bounded, "rep stosd (ecx=0x400) emits StridedRange(0,4,0xFFC) Store");
}

// 16. String rep movsd produces Load + Store; SSE2 movsd xmm0, [eax] is NOT misclassified.
void test_extract_rep_movsd_vs_sse2() {
    // F3 A5        = rep movsd (string)
    // F2 0F 10 00  = movsd xmm0, [eax] (SSE2)
    // C3           = ret
    const std::vector<u8> code = {
        0xF3, 0xA5,
        0xF2, 0x0F, 0x10, 0x00,
        0xC3,
    };
    UnifiedProgram prog;
    const auto stats = extract_function_from_bytes(prog, 0x00401000u, code, 0x00401000u);
    check(stats.string_movsd == 1,
          "only string rep movsd counted; SSE2 movsd xmm0,[eax] not misclassified");
    std::size_t loads = 0;
    std::size_t stores = 0;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Load) ++loads;
        if (c.kind == ConstraintKind::Store) ++stores;
    }
    check(loads == 1 && stores == 1,
          "rep movsd emits 1 Load + 1 Store; SSE2 movsd emits none");
}

// 17. SwitchTableFact-driven indirect jmp preserves all case blocks in CFG and emits no Call.
void test_extract_switch_table_in_cfg() {
    // 0x401000: FF 24 85 00 50 40 00  = jmp dword ptr [eax*4 + 0x405000]  (7 bytes)
    // 0x401007: B8 01 00 00 00        = mov eax, 1  (case 0, 5 bytes)
    // 0x40100C: C3                    = ret
    // 0x40100D: B8 02 00 00 00        = mov eax, 2  (case 1, 5 bytes)
    // 0x401012: C3                    = ret
    // 0x401013: 31 C0                 = xor eax, eax (default, 2 bytes)
    // 0x401015: C3                    = ret
    const std::vector<u8> code = {
        0xFF, 0x24, 0x85, 0x00, 0x50, 0x40, 0x00,
        0xB8, 0x01, 0x00, 0x00, 0x00,
        0xC3,
        0xB8, 0x02, 0x00, 0x00, 0x00,
        0xC3,
        0x31, 0xC0,
        0xC3,
    };
    codegen::SwitchTableFact sw;
    sw.site_ea = 0x00401000u;
    sw.default_ea = 0x00401013u;
    sw.table_ea = 0x00405000u;
    sw.cases = {{0, 0x00401007u}, {1, 0x0040100Du}};

    FunctionExtractInput in;
    in.entry_ea = 0x00401000u;
    in.normal_ranges.push_back({0x00401000u, 0x00401000u + static_cast<guest_ea>(code.size())});
    in.switch_tables.push_back(sw);
    CodeBytesReader reader = [&](guest_ea ea) -> std::span<const u8> {
        if (ea < 0x00401000u) return {};
        const std::size_t off = ea - 0x00401000u;
        if (off >= code.size()) return {};
        return std::span<const u8>(code.data() + off, code.size() - off);
    };
    const ExtractCfg cfg = build_extract_cfg(in, reader);
    check(cfg.switch_sites_applied == 1, "switch site applied in self-built CFG");
    check(cfg.blocks.size() == 4, "switch CFG keeps entry + 2 cases + default blocks");
    check(cfg.blocks[0].succs.size() == 3, "entry block has 3 switch successor edges");

    UnifiedProgram prog;
    extract_function_from_bytes(prog, 0x00401000u, code, 0x00401000u, {sw});
    bool has_call = false;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Call) has_call = true;
    }
    check(!has_call, "switch indirect jmp does NOT emit Call constraint");
}

// 18. Range guards: test+js+cmp+jge -> StridedRange(0xA509C, 4, 0xA6098);
//     and eax, 0xF -> StridedRange(disp, 4, disp + 0x3C).
void test_extract_range_guards() {
    // 0x401000: 85 C0                    = test eax, eax (2)
    // 0x401002: 78 13                    = js +0x13 -> 0x401017 (2)
    // 0x401004: 3D 00 04 00 00           = cmp eax, 0x400 (5)
    // 0x401009: 7D 0C                    = jge +0x0C -> 0x401017 (2)
    // 0x40100B: 8B 8C 86 9C 50 0A 00     = mov ecx, [esi+eax*4+0xA509C] (7)
    // 0x401012: 83 E0 0F                 = and eax, 0xF (3)
    // 0x401015: 8B 14 86                 = mov edx, [esi+eax*4] (3) -> wait disp=0x10? let's use disp=0x10
    // 0x401017: C3                       = ret
    const std::vector<u8> code = {
        0x85, 0xC0,
        0x78, 0x14,                                     // js 0x401018
        0x3D, 0x00, 0x04, 0x00, 0x00,
        0x7D, 0x0D,                                     // jge 0x401018
        0x8B, 0x8C, 0x86, 0x9C, 0x50, 0x0A, 0x00,       // mov ecx, [esi+eax*4+0xA509C]
        0x83, 0xE0, 0x0F,                               // and eax, 0xF
        0x8B, 0x54, 0x86, 0x10,                         // mov edx, [esi+eax*4+0x10]
        0xC3,
    };
    UnifiedProgram prog;
    extract_function_from_bytes(prog, 0x00401000u, code, 0x00401000u);

    bool found_vm_range = false;
    bool found_and_range = false;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Load &&
            c.access_offset.kind == AccessOffsetKind::StridedRange &&
            c.access_offset.has_max &&
            c.access_offset.s == 4) {
            if (c.access_offset.base_c == 0xA509C && c.access_offset.max_c == 0xA6098) {
                found_vm_range = true;
            }
            if (c.access_offset.base_c == 0x10 && c.access_offset.max_c == 0x10 + 0x3C) {
                found_and_range = true;
            }
        }
    }
    check(found_vm_range,
          "test+js+cmp 0x400+jge extracts StridedRange(0xA509C, 4, 0xA6098)");
    check(found_and_range,
          "and eax, 0xF extracts StridedRange(0x10, 4, 0x4C)");
}

// 19. push/pop emit Offset(esp', esp, ±4) + Store/Load; lea unconditionally emits Offset.
void test_extract_push_pop_and_lea() {
    // 50           = push eax
    // 5B           = pop ebx
    // 8D 4E 14     = lea ecx, [esi+0x14]
    // C3           = ret
    const std::vector<u8> code = {
        0x50,
        0x5B,
        0x8D, 0x4E, 0x14,
        0xC3,
    };
    UnifiedProgram prog;
    extract_function_from_bytes(prog, 0x00401000u, code, 0x00401000u);

    bool has_push_off = false;
    bool has_push_store = false;
    bool has_pop_load = false;
    bool has_pop_off = false;
    bool has_lea_off = false;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Offset && c.offset_expr == OffsetExpr::make_const(-4)) {
            has_push_off = true;
        }
        if (c.kind == ConstraintKind::Store && c.access_offset == AccessOffset::make_const(0) &&
            c.width == 4) {
            has_push_store = true;
        }
        if (c.kind == ConstraintKind::Load && c.access_offset == AccessOffset::make_const(0) &&
            c.width == 4) {
            has_pop_load = true;
        }
        if (c.kind == ConstraintKind::Offset && c.offset_expr == OffsetExpr::make_const(4)) {
            has_pop_off = true;
        }
        if (c.kind == ConstraintKind::Offset && c.offset_expr == OffsetExpr::make_const(0x14)) {
            has_lea_off = true;
        }
    }
    check(has_push_off && has_push_store, "push emits Offset(-4) + Store(0, 4)");
    check(has_pop_load && has_pop_off, "pop emits Load(0, 4) + Offset(+4)");
    check(has_lea_off, "lea unconditionally emits Offset(+0x14)");
}

// 20. import-contracts.tsv stack_slots -> stack_arg_bytes (* 4) & locked IAT FnPtr pre-seed.
void test_extract_import_contracts_preseed() {
    const std::string tsv =
        "# comment\n"
        "slot_ea\tdll\timport_key\tlisting_name\tproto_conv\tproto_nargs\tvarargs\tstack_slots\tstatus\tprototype\n"
        "0x0051D000\tADVAPI32.dll\tRegQueryValueExA\tRegQueryValueExA\t__stdcall\t6\t0\t6\tok\tproto\n"
        "0x0051D004\tUSER32.dll\twsprintfA\twsprintfA\t__cdecl\t2\t1\t2\tok\tproto\n";
    std::map<guest_ea, ImportContract> contracts;
    std::string err;
    check(parse_import_contracts_tsv(tsv, contracts, &err),
          "parse_import_contracts_tsv succeeds");
    check(contracts.size() == 2, "parsed 2 import contracts");

    const AbiSummary reg_abi = contracts.at(0x0051D000u).to_abi_summary();
    check(reg_abi.stack_arg_bytes == StackArgBytes::known(24) &&
              reg_abi.ret_bytes == RetBytesLat::known(24) &&
              reg_abi.cleanup == CleanupLat::Callee &&
              reg_abi.locks.stack_arg_bytes && reg_abi.locks.ret_bytes &&
              reg_abi.locks.cleanup,
          "stdcall stack_slots=6 converted to 24 bytes and locked");

    loader::PeImage empty_pe;
    UnifiedProgram prog;
    const std::size_t seeded = preseed_iat_imports(prog, empty_pe, contracts);
    check(seeded == 2, "preseed_iat_imports seeded 2 slots");
    const auto& slot = prog.initial_regions.at(RegionId::global_data()).fields.at(0x0051D000);
    check(slot.locked && slot.val.has_fn() &&
              slot.val.fn_targets.count(0x0051D000u) == 1 &&
              slot.val.fn_abi.stack_arg_bytes == StackArgBytes::known(24),
          "IAT slot pre-seeded as locked external FnPtr with 24 stack_arg_bytes");
}

// 21. Non-const width=1 Store overlapping an existing exact PtrSet/FnPtr slot
//     sets has_partial_write and widens it to Top.
void test_nonconst_partial_write_widens_slot() {
    FakeOracle oracle;
    UnifiedProgram prog;
    const RegionId heap = RegionId::heap_or_param(100);
    prog.ensure_region(heap);

    const VarId base_ptr = prog.new_var(
        "base", 0x1000, AbstractValue::make_ptr(heap, OffsetExpr::make_const(0)));
    const VarId fn_v = prog.new_var(
        "fn", 0x1000, AbstractValue::make_fn_ptr({0x00405000u}));
    const VarId byte_v = prog.new_var(
        "byte", 0x1000, AbstractValue::make_const(0xABu));

    // Exact 4-byte FnPtr store at [heap + 0x10].
    prog.add_store(0x1000, 0x1000, base_ptr, AccessOffset::make_const(0x10), fn_v, 4);
    // Non-const width=1 store at StridedRange(0x11, 4, true, 0x19) overlapping [0x10, 0x14).
    prog.add_store(0x1000, 0x1004, base_ptr,
                   AccessOffset::make_strided_range(0x11, 4, true, 0x19), byte_v, 1);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "non-const partial write test converged");
    const auto& slot = res.regions.at(heap).fields.at(0x10);
    check(slot.has_partial_write && slot.val.is_top,
          "non-const width=1 Store overlapping FnPtr slot sets has_partial_write and widens to Top");
}

// 22. Locked GlobalData slot does not emit mutable_global_slot even when
//     covered by a Congruent mod(0, 4) global write.
void test_locked_global_skips_mutable_diag() {
    FakeOracle oracle;
    oracle.data_lo = 0x00500000u;
    oracle.data_hi = 0x00501000u;

    UnifiedProgram prog;
    prog.lock_global_slot(0x00500100,
                          AbstractValue::make_fn_ptr({0x00500100u}),
                          4, "override");

    const VarId gbase_cong = prog.new_var(
        "gbase_cong", 0x1000,
        AbstractValue::make_ptr(RegionId::global_data(),
                                OffsetExpr::make_congruent(0, 4)));
    const VarId wval = prog.new_var("wval", 0x1000, AbstractValue::make_scalar());
    prog.add_store(0x1000, 0x1000, gbase_cong, AccessOffset::make_const(0), wval, 4);

    const VarId gbase_slot = prog.new_var(
        "gbase_slot", 0x1000,
        AbstractValue::make_ptr(RegionId::global_data(),
                                OffsetExpr::make_const(0x00500100)));
    const VarId ld = prog.new_var("ld", 0x1000);
    prog.add_load(0x1000, 0x1004, ld, gbase_slot, AccessOffset::make_const(0), 4);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "locked global diag test converged");
    bool found_mutable = false;
    for (const auto& d : res.diagnostics) {
        if (d.code == DiagnosticCode::MutableGlobalSlot) {
            found_mutable = true;
        }
    }
    check(!found_mutable,
          "locked GlobalData slot does not emit mutable_global_slot under mod(0,4) write");
}

// 23. Phase 1 synthetic function body AbiSummary extraction.
void test_extract_initial_abi_summary() {
    // 53           = push ebx
    // 31 C0        = xor eax, eax
    // 89 C8        = mov eax, ecx
    // 8B 54 24 08  = mov edx, [esp+8]
    // 5B           = pop ebx
    // C2 08 00     = ret 8
    const std::vector<u8> code = {
        0x53,
        0x31, 0xC0,
        0x89, 0xC8,
        0x8B, 0x54, 0x24, 0x08,
        0x5B,
        0xC2, 0x08, 0x00,
    };
    UnifiedProgram prog;
    extract_function_from_bytes(prog, 0x00402000u, code, 0x00402000u);

    const AbiSummary& abi = prog.functions.at(0x00402000u).initial_abi;
    check(emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Ecx),
          "initial_abi reg_arg_mask includes Ecx");
    check(!emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Ebx),
          "initial_abi reg_arg_mask excludes callee-saved push/pop Ebx");
    check(!emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Eax),
          "initial_abi reg_arg_mask excludes self-zeroed Eax");
    check(abi.stack_arg_bytes.kind == StackArgKind::Known &&
              abi.stack_arg_bytes.bytes >= 4,
          "initial_abi stack_arg_bytes >= 4 for [esp+8] after push ebx");
    check(abi.ret_bytes == RetBytesLat::known(8),
          "initial_abi ret_bytes == 8");
    check(abi.cleanup == CleanupLat::Callee,
          "initial_abi cleanup == Callee");
    check(abi.noreturn == NoReturnLat::Returns,
          "initial_abi noreturn == Returns");
    check(abi.return_kind == ReturnKindLat::U32,
          "initial_abi return_kind == U32");
}

// 24. v2.2: Stack-slot callee-saved save/restore (mov [ebp-4], edi ... mov edi, [ebp-4])
//     excludes edi from reg_arg_mask.
void test_v22_callee_saved_stack_slot() {
    // 89 7D FC        = mov [ebp-4], edi
    // BF 01 00 00 00  = mov edi, 1
    // 89 F8           = mov eax, edi
    // 8B 7D FC        = mov edi, [ebp-4]
    // C3              = ret
    const std::vector<u8> code = {
        0x89, 0x7D, 0xFC,
        0xBF, 0x01, 0x00, 0x00, 0x00,
        0x89, 0xF8,
        0x8B, 0x7D, 0xFC,
        0xC3,
    };
    UnifiedProgram prog;
    extract_function_from_bytes(prog, 0x00403000u, code, 0x00403000u);
    const AbiSummary& abi = prog.functions.at(0x00403000u).initial_abi;
    check(!emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Edi),
          "v2.2 #24: mov [ebp-4], edi / mov edi, [ebp-4] excluded from reg_arg_mask");
}

// 25. v2.2: Normal-call (is_tail == false) entry-register passthrough promotion:
//     caller does not touch edi and calls callee requiring Edi -> caller gets Edi
//     and no missing_promoted_reg_arg is emitted.
void test_v22_normal_call_passthrough_promotion() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea caller_ea = 0x00404000u;
    const guest_ea callee_ea = 0x00404100u;
    AbiSummary callee_abi;
    callee_abi.reg_arg_mask = emit::RegArgMask::Edi;
    prog.add_function(caller_ea);
    prog.add_function(callee_ea, callee_abi);

    // caller: call callee_ea (E8 FB 00 00 00); ret (C3)
    const std::vector<u8> caller_code = {
        0xE8, 0xFB, 0x00, 0x00, 0x00,
        0xC3,
    };
    const std::set<guest_ea> known = {caller_ea, callee_ea};
    extract_function_from_bytes(prog, caller_ea, caller_code, caller_ea, {}, {}, &known);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "v2.2 #25 converged");
    check(emit::has_reg_arg(res.func_abis.at(caller_ea).reg_arg_mask,
                            emit::RegArgMask::Edi),
          "v2.2 #25: caller.abi.reg_arg_mask monotonically promoted with Edi");
    check(!has_diag(res, DiagnosticCode::MissingPromotedRegArg),
          "v2.2 #25: legal entry passthrough does not emit missing_promoted_reg_arg");
}

// 26. v2.2: Clobbered required reg & locked caller passthrough conflict both
//     emit missing_promoted_reg_arg (and locked mask is never overwritten).
void test_v22_clobbered_and_locked_conflict_diag() {
    FakeOracle oracle;

    // Subcase A: prior unrelated call clobbers ecx before calling callee needing ecx.
    {
        UnifiedProgram prog;
        const guest_ea caller_ea = 0x00405000u;
        const guest_ea helper_ea = 0x00405100u;
        const guest_ea callee_ea = 0x00405200u;
        AbiSummary callee_abi;
        callee_abi.reg_arg_mask = emit::RegArgMask::Ecx;
        prog.add_function(caller_ea);
        prog.add_function(helper_ea);
        prog.add_function(callee_ea, callee_abi);

        // call 0x405100 (E8 FB 00 00 00); call 0x405200 (E8 F6 01 00 00); ret (C3)
        const std::vector<u8> code = {
            0xE8, 0xFB, 0x00, 0x00, 0x00,
            0xE8, 0xF6, 0x01, 0x00, 0x00,
            0xC3,
        };
        const std::set<guest_ea> known = {caller_ea, helper_ea, callee_ea};
        extract_function_from_bytes(prog, caller_ea, code, caller_ea, {}, {}, &known);

        const SolverResult res = solve_unified(prog, oracle);
        check(res.converged, "v2.2 #26A converged");
        check(has_diag(res, DiagnosticCode::MissingPromotedRegArg),
              "v2.2 #26A: clobbered ecx before callee emits missing_promoted_reg_arg");
    }

    // Subcase B: caller has locked reg_arg_mask = None while callee requires Edi via passthrough.
    {
        UnifiedProgram prog;
        const guest_ea caller_ea = 0x00406000u;
        const guest_ea callee_ea = 0x00406100u;
        AbiSummary caller_locked;
        caller_locked.reg_arg_mask = emit::RegArgMask::None;
        caller_locked.locks.reg_arg_mask = true;
        AbiSummary callee_abi;
        callee_abi.reg_arg_mask = emit::RegArgMask::Edi;
        prog.add_function(caller_ea, caller_locked);
        prog.add_function(callee_ea, callee_abi);

        const std::vector<u8> code = {
            0xE8, 0xFB, 0x00, 0x00, 0x00,
            0xC3,
        };
        const std::set<guest_ea> known = {caller_ea, callee_ea};
        extract_function_from_bytes(prog, caller_ea, code, caller_ea, {}, {}, &known);

        const SolverResult res = solve_unified(prog, oracle);
        check(res.converged, "v2.2 #26B converged");
        check(!emit::has_reg_arg(res.func_abis.at(caller_ea).reg_arg_mask,
                                 emit::RegArgMask::Edi),
              "v2.2 #26B: locked caller reg_arg_mask is not overwritten");
        check(has_diag(res, DiagnosticCode::MissingPromotedRegArg),
              "v2.2 #26B: locked caller conflict emits missing_promoted_reg_arg");
    }
}

// 27. v2.2: All 6 GPRs (including ebx/esi/edi) are bound in Call.arg_map and
//     flow into callee entry regs when gated by callee reg_arg_mask.
void test_v22_full_6_gpr_arg_binding() {
    FakeOracle oracle;
    UnifiedProgram prog;
    const guest_ea caller_ea = 0x00407000u;
    const guest_ea callee_ea = 0x00407100u;

    AbiSummary callee_abi;
    callee_abi.reg_arg_mask =
        emit::RegArgMask::Ebx | emit::RegArgMask::Esi | emit::RegArgMask::Edi;
    auto& callee_meta = prog.add_function(callee_ea, callee_abi);
    const VarId in_ebx = prog.new_var("callee_in_ebx", callee_ea);
    const VarId in_esi = prog.new_var("callee_in_esi", callee_ea);
    const VarId in_edi = prog.new_var("callee_in_edi", callee_ea);
    callee_meta.entry_regs[Gpr32::Ebx] = in_ebx;
    callee_meta.entry_regs[Gpr32::Esi] = in_esi;
    callee_meta.entry_regs[Gpr32::Edi] = in_edi;

    // mov ebx, 0x11; mov esi, 0x22; mov edi, 0x33; call 0x407100; ret
    const std::vector<u8> code = {
        0xBB, 0x11, 0x00, 0x00, 0x00,
        0xBE, 0x22, 0x00, 0x00, 0x00,
        0xBF, 0x33, 0x00, 0x00, 0x00,
        0xE8, 0xEC, 0x00, 0x00, 0x00,
        0xC3,
    };
    const std::set<guest_ea> known = {caller_ea, callee_ea};
    extract_function_from_bytes(prog, caller_ea, code, caller_ea, {}, {}, &known);

    // Check Call.arg_map has all 6 GPR bindings.
    bool saw_call = false;
    u8 bound_mask = 0;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Call) {
            saw_call = true;
            for (const auto& ab : c.arg_map) {
                if (ab.reg.has_value()) {
                    bound_mask |= static_cast<u8>(reg_arg_bit(*ab.reg));
                }
            }
        }
    }
    check(saw_call && bound_mask == 0x3Fu,
          "v2.2 #27: Call.arg_map binds all 6 GPRs (mask=0x3F)");

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "v2.2 #27 converged");
    check(res.var_vals[in_ebx].consts.count(0x11u) == 1 &&
              res.var_vals[in_esi].consts.count(0x22u) == 1 &&
              res.var_vals[in_edi].consts.count(0x33u) == 1,
          "v2.2 #27: ebx/esi/edi values flow into callee gated by reg_arg_mask");
}

// 28. v2.2b: `leave` does NOT trigger eh_callee_saved_exempt (only restores
//     ebp/esp), and [ebp+disp] with disp >= 0 is NOT excluded as a callee-saved
//     local stack-slot save.
void test_v22b_leave_and_ebp_param_slot_not_exempt() {
    // Subcase A: push ebp; mov ebp, esp; push edi; mov eax, edi; leave; ret
    {
        const std::vector<u8> code = {
            0x55,
            0x89, 0xE5,
            0x57,
            0x89, 0xF8,
            0xC9,
            0xC3,
        };
        UnifiedProgram prog;
        extract_function_from_bytes(prog, 0x00408000u, code, 0x00408000u);
        const AbiSummary& abi = prog.functions.at(0x00408000u).initial_abi;
        check(emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Edi),
              "v2.2b #28A: leave does not exempt push edi without pop edi or EH frame");
    }

    // Subcase B: mov [ebp+8], edi; mov edi, 1; mov eax, edi; mov edi, [ebp+8]; ret
    {
        const std::vector<u8> code = {
            0x89, 0x7D, 0x08,
            0xBF, 0x01, 0x00, 0x00, 0x00,
            0x89, 0xF8,
            0x8B, 0x7D, 0x08,
            0xC3,
        };
        UnifiedProgram prog;
        extract_function_from_bytes(prog, 0x00408100u, code, 0x00408100u);
        const AbiSummary& abi = prog.functions.at(0x00408100u).initial_abi;
        check(emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Edi),
              "v2.2b #28B: [ebp+8] save/restore (disp >= 0) is not excluded");
    }
}

// 29. v2.2b: ESP-based callee-saved stack-slot save/restore normalizes offsets
//     relative to entry ESP (disp + esp_delta).
void test_v22b_esp_normalized_slot_save() {
    // Subcase A (same normalized slot): mov [esp], edi; push eax; mov edi, [esp+4]; pop eax; ret
    {
        const std::vector<u8> code = {
            0x89, 0x3C, 0x24,
            0x50,
            0x8B, 0x7C, 0x24, 0x04,
            0x58,
            0xC3,
        };
        UnifiedProgram prog;
        extract_function_from_bytes(prog, 0x00409000u, code, 0x00409000u);
        const AbiSummary& abi = prog.functions.at(0x00409000u).initial_abi;
        check(!emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Edi),
              "v2.2b #29A: mov [esp], edi / push / mov edi, [esp+4] matches same entry slot");
    }

    // Subcase B (different normalized slot): mov [esp], edi; push eax; mov edi, [esp]; pop eax; ret
    {
        const std::vector<u8> code = {
            0x89, 0x3C, 0x24,
            0x50,
            0x8B, 0x3C, 0x24,
            0x58,
            0xC3,
        };
        UnifiedProgram prog;
        extract_function_from_bytes(prog, 0x00409100u, code, 0x00409100u);
        const AbiSummary& abi = prog.functions.at(0x00409100u).initial_abi;
        check(emit::has_reg_arg(abi.reg_arg_mask, emit::RegArgMask::Edi),
              "v2.2b #29B: mov [esp], edi / push / mov edi, [esp] does NOT match different slot");
    }
}

// 30. v2.2b: Non-sequential block numbering (only predecessor has index p > b)
//     still preserves unmodified_entry_regs / passthrough_reg_mask via fixed-point
//     and promotes caller.abi.reg_arg_mask.
void test_v22b_nonsequential_block_passthrough() {
    FakeOracle oracle;
    UnifiedProgram prog;
    const guest_ea caller_ea = 0x0040A000u;
    const guest_ea callee_ea = 0x0040A100u;

    AbiSummary callee_abi;
    callee_abi.reg_arg_mask = emit::RegArgMask::Edi;
    prog.add_function(caller_ea);
    prog.add_function(callee_ea, callee_abi);

    // Block 0 (0x40A000): jmp 0x40A008   (EB 06)
    // Block 1 (0x40A002): call 0x40A100  (E8 F9 00 00 00); ret (C3)
    // Block 2 (0x40A008): jmp 0x40A002   (EB F8)
    const std::vector<u8> code = {
        0xEB, 0x06,
        0xE8, 0xF9, 0x00, 0x00, 0x00,
        0xC3,
        0xEB, 0xF8,
    };
    const std::set<guest_ea> known = {caller_ea, callee_ea};
    extract_function_from_bytes(prog, caller_ea, code, caller_ea, {}, {}, &known);

    bool saw_pt_edi = false;
    for (const auto& c : prog.constraints) {
        if (c.kind == ConstraintKind::Call &&
            (c.passthrough_reg_mask & static_cast<u8>(emit::RegArgMask::Edi)) != 0) {
            saw_pt_edi = true;
        }
    }
    check(saw_pt_edi,
          "v2.2b #30: call in block with only p > b predecessor keeps Edi passthrough");

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "v2.2b #30 converged");
    check(emit::has_reg_arg(res.func_abis.at(caller_ea).reg_arg_mask,
                            emit::RegArgMask::Edi),
          "v2.2b #30: caller.abi.reg_arg_mask promoted with Edi");
    check(!has_diag(res, DiagnosticCode::MissingPromotedRegArg),
          "v2.2b #30: no missing_promoted_reg_arg on legal late-predecessor passthrough");
}

// 31. v2.3: ret_var return value propagation + tail-call passthrough +
//     demand-driven HeapOrParam allocation from external alloc().
//     Chain: Caller -> B (normal call C) -> C (normal call alloc)
//            Caller -> A (tail call C) -> C (normal call alloc)
//     Caller stores returned pointers into global g1 / g2 and dereferences +4.
//     Backward UsedAsPtr drives alloc() to allocate a single HeapOrParam(alloc_site)
//     that flows all the way back through ret_var to g1 and g2.
void test_v23_ret_var_and_tailcall_heap_param() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea alloc_ea = 0x0040B000u;   // external (no body / no ret_var)
    const guest_ea func_C   = 0x0040B100u;   // calls alloc(), returns eax
    const guest_ea func_B   = 0x0040B200u;   // calls C(), returns eax
    const guest_ea func_A   = 0x0040B300u;   // tail-calls C()
    const guest_ea caller   = 0x0040B400u;   // calls B and A, stores to g1/g2, loads +4
    const std::int64_t g1_addr = 0x00550010;
    const std::int64_t g2_addr = 0x00550014;

    prog.add_function(alloc_ea);  // no ret_var -> external stub
    auto& fC = prog.add_function(func_C);
    fC.ret_var = prog.new_var("C_ret", func_C);
    auto& fB = prog.add_function(func_B);
    fB.ret_var = prog.new_var("B_ret", func_B);
    auto& fA = prog.add_function(func_A);
    fA.ret_var = prog.new_var("A_ret", func_A);
    prog.add_function(caller);

    // C: ret_c = call alloc(); return ret_c;
    const VarId t_alloc = prog.new_var("t_alloc", func_C, AbstractValue::make_fn_ptr({alloc_ea}));
    const VarId c_ret_v = prog.new_var("c_call_ret", func_C);
    prog.add_call(func_C, 0x0040B110u, t_alloc, {}, c_ret_v, false, "direct");
    prog.add_flow(func_C, 0x0040B118u, fC.ret_var, c_ret_v);

    // B: ret_b = call C(); return ret_b;
    const VarId t_C_in_B = prog.new_var("t_C_in_B", func_B, AbstractValue::make_fn_ptr({func_C}));
    const VarId b_ret_v = prog.new_var("b_call_ret", func_B);
    prog.add_call(func_B, 0x0040B210u, t_C_in_B, {}, b_ret_v, false, "direct");
    prog.add_flow(func_B, 0x0040B218u, fB.ret_var, b_ret_v);

    // A: tail-call C() (ret_val = kInvalidVar -> connects fC.ret_var <-> fA.ret_var)
    const VarId t_C_in_A = prog.new_var("t_C_in_A", func_A, AbstractValue::make_fn_ptr({func_C}));
    prog.add_call(func_A, 0x0040B310u, t_C_in_A, {}, kInvalidVar, /*is_tail=*/true, "direct");

    // Caller: r1 = call B(); *g1 = r1; load [r1+4]
    //         r2 = call A(); *g2 = r2; load [r2+4]
    const VarId t_B = prog.new_var("t_B", caller, AbstractValue::make_fn_ptr({func_B}));
    const VarId r1 = prog.new_var("r1", caller);
    prog.add_call(caller, 0x0040B410u, t_B, {}, r1, false, "direct");
    const VarId g1_ptr = prog.new_var("g1_ptr", caller,
                                      AbstractValue::make_ptr(RegionId::global_data(),
                                                              OffsetExpr::make_const(g1_addr)));
    prog.add_store(caller, 0x0040B418u, g1_ptr, AccessOffset::make_const(0), r1, 4);
    const VarId ld1 = prog.new_var("ld1", caller);
    prog.add_load(caller, 0x0040B41Cu, ld1, r1, AccessOffset::make_const(4), 4);

    const VarId t_A = prog.new_var("t_A", caller, AbstractValue::make_fn_ptr({func_A}));
    const VarId r2 = prog.new_var("r2", caller);
    prog.add_call(caller, 0x0040B430u, t_A, {}, r2, false, "direct");
    const VarId g2_ptr = prog.new_var("g2_ptr", caller,
                                      AbstractValue::make_ptr(RegionId::global_data(),
                                                              OffsetExpr::make_const(g2_addr)));
    prog.add_store(caller, 0x0040B438u, g2_ptr, AccessOffset::make_const(0), r2, 4);
    const VarId ld2 = prog.new_var("ld2", caller);
    prog.add_load(caller, 0x0040B43Cu, ld2, r2, AccessOffset::make_const(4), 4);

    // With return summaries disabled, verify the exact v2.3 fallback baseline:
    // both g1 and g2 share inner HeapOrParam(0x0040B110)+0.
    {
        SolverConfig legacy_cfg;
        legacy_cfg.enable_return_summaries = false;
        const SolverResult res = solve_unified(prog, oracle, legacy_cfg);
        check(res.converged, "v2.3 #31 (legacy) converged");

        const RegionId expected_heap = RegionId::heap_or_param(0x0040B110u);
        auto git = res.regions.find(RegionId::global_data());
        check(git != res.regions.end(), "v2.3 #31 global region exists");
        if (git != res.regions.end()) {
            auto f1 = git->second.fields.find(g1_addr);
            check(f1 != git->second.fields.end() && f1->second.val.ptrs.size() == 1 &&
                      f1->second.val.ptrs.count(expected_heap) == 1 &&
                      f1->second.val.ptrs.at(expected_heap) == OffsetExpr::make_const(0),
                  "v2.3 #31 (legacy): g1 receives exact single HeapOrParam(0x0040B110)+0 via B->C->alloc");
            auto f2 = git->second.fields.find(g2_addr);
            check(f2 != git->second.fields.end() && f2->second.val.ptrs.size() == 1 &&
                      f2->second.val.ptrs.count(expected_heap) == 1 &&
                      f2->second.val.ptrs.at(expected_heap) == OffsetExpr::make_const(0),
                  "v2.3 #31 (legacy): g2 receives exact single HeapOrParam(0x0040B110)+0 via tail-call A->C->alloc");
        }
    }

    // With default context-sensitive return summaries enabled, g1 and g2 each
    // receive their own outer call-site HeapOrParam region.
    {
        const SolverResult res = solve_unified(prog, oracle);
        check(res.converged, "v2.3 #31 (summaries) converged");
        const RegionId heap_g1 = RegionId::heap_or_param(0x0040B410u);
        const RegionId heap_g2 = RegionId::heap_or_param(0x0040B430u);
        auto git = res.regions.find(RegionId::global_data());
        check(git != res.regions.end(), "v2.3 #31 (summaries) global region exists");
        if (git != res.regions.end()) {
            auto f1 = git->second.fields.find(g1_addr);
            check(f1 != git->second.fields.end() && f1->second.val.ptrs.size() == 1 &&
                      f1->second.val.ptrs.count(heap_g1) == 1 &&
                      f1->second.val.ptrs.at(heap_g1) == OffsetExpr::make_const(0),
                  "v2.3 #31 (summaries): g1 receives isolated HeapOrParam(0x0040B410)+0");
            auto f2 = git->second.fields.find(g2_addr);
            check(f2 != git->second.fields.end() && f2->second.val.ptrs.size() == 1 &&
                      f2->second.val.ptrs.count(heap_g2) == 1 &&
                      f2->second.val.ptrs.at(heap_g2) == OffsetExpr::make_const(0),
                  "v2.3 #31 (summaries): g2 receives isolated HeapOrParam(0x0040B430)+0");
        }
    }
}

// 32. v2.3: Function entry parameter that receives a known caller PtrSet
//     is NOT polluted with a spurious extra HeapOrParam region.
void test_v23_known_caller_param_not_polluted() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea alloc_ea = 0x0040C000u;
    const guest_ea ctor_ea  = 0x0040C100u;
    const guest_ea caller   = 0x0040C200u;

    prog.add_function(alloc_ea);  // external stub (no ret_var)
    AbiSummary ctor_abi;
    ctor_abi.reg_arg_mask = emit::RegArgMask::Ecx;
    auto& fCtor = prog.add_function(ctor_ea, ctor_abi);
    const VarId ctor_ecx = prog.new_var("ctor_in_ecx", ctor_ea);
    fCtor.entry_regs[Gpr32::Ecx] = ctor_ecx;
    fCtor.ret_var = prog.new_var("ctor_ret", ctor_ea);
    prog.add_function(caller);

    // ctor: [ecx + 0] = 0x1234; return ecx;
    const VarId val_c = prog.new_var("val_c", ctor_ea, AbstractValue::make_const(0x1234u));
    prog.add_store(ctor_ea, 0x0040C104u, ctor_ecx, AccessOffset::make_const(0), val_c, 4);
    prog.add_flow(ctor_ea, 0x0040C10Au, fCtor.ret_var, ctor_ecx);

    // caller: p = call alloc(); call ctor(ecx=p); load [p + 0]
    const VarId t_alloc = prog.new_var("t_alloc", caller, AbstractValue::make_fn_ptr({alloc_ea}));
    const VarId p = prog.new_var("p", caller);
    prog.add_call(caller, 0x0040C210u, t_alloc, {}, p, false, "direct");
    const VarId t_ctor = prog.new_var("t_ctor", caller, AbstractValue::make_fn_ptr({ctor_ea}));
    const VarId ctor_ret = prog.new_var("ctor_ret_v", caller);
    prog.add_call(caller, 0x0040C220u, t_ctor,
                  {{Gpr32::Ecx, std::nullopt, p}}, ctor_ret, false, "direct");
    const VarId ld = prog.new_var("ld", caller);
    prog.add_load(caller, 0x0040C228u, ld, ctor_ret, AccessOffset::make_const(0), 4);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "v2.3 #32 converged");
    const RegionId expected_heap = RegionId::heap_or_param(0x0040C210u);
    check(res.var_vals[ctor_ecx].ptrs.size() == 1 &&
              res.var_vals[ctor_ecx].ptrs.count(expected_heap) == 1,
          "v2.3 #32: ctor ecx contains ONLY caller's HeapOrParam, no spurious extra region");
    check(res.var_vals[ctor_ret].ptrs.size() == 1 &&
              res.var_vals[ctor_ret].ptrs.count(expected_heap) == 1,
          "v2.3 #32: ctor return preserves single HeapOrParam");
}

// 33. v2.3: (1) extract_function_from_bytes wires Op::Ret -> Flow(fmeta.ret_var, eax)
//     and propagates eax end-to-end back to caller; (2) tail call with tval.is_top
//     propagates Top to caller.ret_var.
void test_v23_extract_ret_var_and_tail_top() {
    // Subcase A: real extraction of Op::Ret -> Flow(fmeta.ret_var, eax) end-to-end.
    {
        FakeOracle oracle;
        UnifiedProgram prog;

        const guest_ea callee_ea = 0x0040D000u;
        const guest_ea caller_ea = 0x0040D100u;
        const std::set<guest_ea> known = {callee_ea, caller_ea};

        // callee: mov eax, 0x12345678; ret
        const std::vector<u8> callee_code = {
            0xB8, 0x78, 0x56, 0x34, 0x12,
            0xC3,
        };
        extract_function_from_bytes(prog, callee_ea, callee_code, callee_ea, {}, {}, &known);

        // caller: call 0x0040D000; ret
        const std::vector<u8> caller_code = {
            0xE8, 0xFB, 0xFE, 0xFF, 0xFF,
            0xC3,
        };
        extract_function_from_bytes(prog, caller_ea, caller_code, caller_ea, {}, {}, &known);

        const auto& callee_meta = prog.functions.at(callee_ea);
        const auto& caller_meta = prog.functions.at(caller_ea);
        check(callee_meta.ret_var != kInvalidVar,
              "v2.3 #33A: extracted callee has valid ret_var");

        bool has_ret_flow = false;
        for (const auto& c : prog.constraints) {
            if (c.kind == ConstraintKind::Flow && c.dst == callee_meta.ret_var &&
                c.src != kInvalidVar) {
                has_ret_flow = true;
            }
        }
        check(has_ret_flow,
              "v2.3 #33A: Op::Ret emits Flow(fmeta.ret_var, eax)");

        const SolverResult res = solve_unified(prog, oracle);
        check(res.converged, "v2.3 #33A converged");
        check(res.var_vals[callee_meta.ret_var].consts.count(0x12345678u) == 1,
              "v2.3 #33A: callee ret_var holds 0x12345678");
        check(caller_meta.ret_var != kInvalidVar &&
                  res.var_vals[caller_meta.ret_var].consts.count(0x12345678u) == 1,
              "v2.3 #33A: caller receives 0x12345678 end-to-end via callee ret_var");
    }

    // Subcase B: tail call with tval.is_top propagates Top to caller.ret_var.
    {
        FakeOracle oracle;
        UnifiedProgram prog;

        const guest_ea caller_ea = 0x0040D200u;
        auto& fCaller = prog.add_function(caller_ea);
        fCaller.ret_var = prog.new_var("caller_ret", caller_ea);

        const VarId t_top = prog.new_var("t_top", caller_ea, AbstractValue::make_top());
        prog.add_call(caller_ea, 0x0040D210u, t_top, {}, kInvalidVar,
                      /*is_tail=*/true, "indirect");

        const SolverResult res = solve_unified(prog, oracle);
        check(res.converged, "v2.3 #33B converged");
        check(res.var_vals[fCaller.ret_var].is_top,
              "v2.3 #33B: tail call tval.is_top propagates Top to caller.ret_var");
    }
}

// ===========================================================================
// Context-Sensitive Heap & ReturnSummary guards (G1-G10, design v1.1 §7.2)
// ===========================================================================

// Helper: bind all 6 GPRs in a synthetic Call.arg_map (matching unified_extract.cpp).
std::vector<ArgBinding> bind_all_6_gprs(VarId eax, VarId ecx, VarId edx,
                                        VarId ebx, VarId esi, VarId edi) {
    return {
        {Gpr32::Eax, std::nullopt, eax},
        {Gpr32::Ecx, std::nullopt, ecx},
        {Gpr32::Edx, std::nullopt, edx},
        {Gpr32::Ebx, std::nullopt, ebx},
        {Gpr32::Esi, std::nullopt, esi},
        {Gpr32::Edi, std::nullopt, edi},
    };
}

// G1: 3-level alloc wrapper op_new -> malloc -> _heap_alloc -> call [__imp_HeapAlloc]
//     (with locked IAT Load + NULL branch), called by 12 outer call sites and dereferenced.
void test_summary_multi_level_alloc_with_null_and_iat() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea iat_slot = 0x00501000u;
    const guest_ea fn_heap_alloc = 0x00410000u;
    const guest_ea fn_malloc = 0x00410100u;
    const guest_ea fn_op_new = 0x00410200u;

    AbiSummary iat_abi;
    iat_abi.cleanup = CleanupLat::Callee;
    iat_abi.locks.cleanup = true;
    iat_abi.reg_arg_mask = emit::RegArgMask::None;
    iat_abi.locks.reg_arg_mask = true;
    iat_abi.stack_arg_bytes = StackArgBytes::known(12);
    iat_abi.locks.stack_arg_bytes = true;
    iat_abi.ret_bytes = RetBytesLat::known(12);
    iat_abi.locks.ret_bytes = true;

    prog.lock_global_slot(static_cast<std::int64_t>(iat_slot),
                          AbstractValue::make_fn_ptr({iat_slot}, iat_abi), 4, "iat");
    prog.add_function(iat_slot, iat_abi);

    // _heap_alloc: call [iat_slot]; ret
    auto& fHeap = prog.add_function(fn_heap_alloc);
    fHeap.ret_var = prog.new_var("heap_ret", fn_heap_alloc);
    const VarId gbase = prog.new_var(
        "gbase", fn_heap_alloc,
        AbstractValue::make_ptr(RegionId::global_data(),
                                OffsetExpr::make_const(static_cast<std::int64_t>(iat_slot))));
    const VarId iat_t = prog.new_var("iat_t", fn_heap_alloc);
    const VarId raw_p = prog.new_var("raw_p", fn_heap_alloc);
    const VarId null0 = prog.new_var("null0", fn_heap_alloc, AbstractValue::make_const(0));
    prog.add_load(fn_heap_alloc, 0x00410004u, iat_t, gbase, AccessOffset::make_const(0), 4);
    prog.add_call(fn_heap_alloc, 0x00410008u, iat_t, {}, raw_p, /*is_tail=*/false, "mem");
    prog.add_flow(fn_heap_alloc, 0x0041000Cu, fHeap.ret_var, raw_p);
    prog.add_flow(fn_heap_alloc, 0x00410010u, fHeap.ret_var, null0);

    // malloc: call _heap_alloc; ret
    auto& fMalloc = prog.add_function(fn_malloc);
    fMalloc.ret_var = prog.new_var("malloc_ret", fn_malloc);
    const VarId t_heap = prog.new_var("t_heap", fn_malloc, AbstractValue::make_fn_ptr({fn_heap_alloc}));
    const VarId mp = prog.new_var("mp", fn_malloc);
    prog.add_call(fn_malloc, 0x00410104u, t_heap, {}, mp, false, "direct");
    prog.add_flow(fn_malloc, 0x00410108u, fMalloc.ret_var, mp);

    // op_new: call malloc; ret
    auto& fNew = prog.add_function(fn_op_new);
    fNew.ret_var = prog.new_var("new_ret", fn_op_new);
    const VarId t_malloc = prog.new_var("t_malloc", fn_op_new, AbstractValue::make_fn_ptr({fn_malloc}));
    const VarId np = prog.new_var("np", fn_op_new);
    prog.add_call(fn_op_new, 0x00410204u, t_malloc, {}, np, false, "direct");
    prog.add_flow(fn_op_new, 0x00410208u, fNew.ret_var, np);

    // 12 distinct callers calling op_new and dereferencing offset 0.
    std::vector<VarId> caller_rets;
    std::vector<guest_ea> outer_sites;
    for (int i = 0; i < 12; ++i) {
        const guest_ea fea = 0x00420000u + static_cast<guest_ea>(i * 0x100);
        const guest_ea site = fea + 0x10u;
        outer_sites.push_back(site);
        auto& fc = prog.add_function(fea);
        fc.ret_var = prog.new_var("cret", fea);
        const VarId tc = prog.new_var("tc", fea, AbstractValue::make_fn_ptr({fn_op_new}));
        const VarId p = prog.new_var("p", fea);
        const VarId loaded = prog.new_var("ld", fea);
        prog.add_call(fea, site, tc, {}, p, false, "direct");
        prog.add_load(fea, fea + 0x18u, loaded, p, AccessOffset::make_const(0), 4);
        caller_rets.push_back(p);
    }

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "G1 converged");
    check(!has_diag(res, DiagnosticCode::PtrSetOverflow), "G1 zero ptrset_overflow");

    const auto& s_heap = res.return_summaries.at(fn_heap_alloc);
    const auto& s_malloc = res.return_summaries.at(fn_malloc);
    const auto& s_new = res.return_summaries.at(fn_op_new);
    check(s_heap.kind == ReturnSummaryKind::FreshAlloc && s_heap.consts == std::set<u32>{0},
          "G1 _heap_alloc summary FreshAlloc({0})");
    check(s_malloc.kind == ReturnSummaryKind::FreshAlloc && s_malloc.consts == std::set<u32>{0},
          "G1 malloc summary FreshAlloc({0})");
    check(s_new.kind == ReturnSummaryKind::FreshAlloc && s_new.consts == std::set<u32>{0},
          "G1 op_new summary FreshAlloc({0})");

    std::set<RegionId> seen_heaps;
    for (int i = 0; i < 12; ++i) {
        const AbstractValue& v = res.var_vals[caller_rets[i]];
        const RegionId expected = RegionId::heap_or_param(outer_sites[i]);
        check(!v.is_top && v.has_ptr() && v.ptrs.size() == 1 && v.ptrs.count(expected) == 1,
              "G1 caller gets distinct HeapOrParam(outer_site_i)");
        check(v.has_const() && v.consts == std::set<u32>{0},
              "G1 caller retains ConstVal({0}) union");
        seen_heaps.insert(expected);
    }
    check(seen_heaps.size() == 12, "G1 12 distinct heap regions");
    check(res.regions.count(RegionId::heap_or_param(0x00410008u)) == 0,
          "G1 inner alloc_site does not spawn redundant HeapOrParam");
}

// G2: call [__imp_HeapAlloc]; mov esi, eax; call _unlock; mov eax, esi; ret
//     (_unlock is __cdecl with locked reg_arg_mask == 0).
void test_summary_alloc_with_cdecl_unlock_call() {
    UnifiedProgram prog;
    const guest_ea iat_slot = 0x00501010u;
    const guest_ea fn_unlock = 0x00411000u;
    const guest_ea fn_alloc = 0x00411100u;

    AbiSummary iat_abi;
    iat_abi.reg_arg_mask = emit::RegArgMask::None;
    iat_abi.locks.reg_arg_mask = true;
    iat_abi.ret_bytes = RetBytesLat::known(12);
    iat_abi.locks.ret_bytes = true;
    prog.lock_global_slot(static_cast<std::int64_t>(iat_slot),
                          AbstractValue::make_fn_ptr({iat_slot}, iat_abi), 4, "iat");
    prog.add_function(iat_slot, iat_abi);

    AbiSummary unlock_abi;
    unlock_abi.cleanup = CleanupLat::Caller;
    unlock_abi.locks.cleanup = true;
    unlock_abi.reg_arg_mask = emit::RegArgMask::None;
    unlock_abi.locks.reg_arg_mask = true;
    unlock_abi.ret_bytes = RetBytesLat::known(0);
    unlock_abi.locks.ret_bytes = true;
    prog.add_function(fn_unlock, unlock_abi);

    auto& fAlloc = prog.add_function(fn_alloc);
    fAlloc.ret_var = prog.new_var("alloc_ret", fn_alloc);
    const VarId gbase = prog.new_var(
        "gbase", fn_alloc,
        AbstractValue::make_ptr(RegionId::global_data(),
                                OffsetExpr::make_const(static_cast<std::int64_t>(iat_slot))));
    const VarId iat_t = prog.new_var("iat_t", fn_alloc);
    const VarId raw_p = prog.new_var("raw_p", fn_alloc);
    const VarId esi_save = prog.new_var("esi_save", fn_alloc);
    const VarId dummy = prog.new_var("dummy", fn_alloc);
    const VarId t_unlock = prog.new_var("t_unlock", fn_alloc, AbstractValue::make_fn_ptr({fn_unlock}));
    const VarId unlock_ret = prog.new_var("unlock_ret", fn_alloc);

    prog.add_load(fn_alloc, 0x00411104u, iat_t, gbase, AccessOffset::make_const(0), 4);
    prog.add_call(fn_alloc, 0x00411108u, iat_t, {}, raw_p, false, "mem");
    prog.add_flow(fn_alloc, 0x0041110Cu, esi_save, raw_p);
    // All 6 GPRs bound, esi carries raw_p, but _unlock has locked reg_arg_mask == 0.
    prog.add_call(fn_alloc, 0x00411110u, t_unlock,
                  bind_all_6_gprs(dummy, dummy, dummy, dummy, esi_save, dummy),
                  unlock_ret, false, "direct");
    prog.add_flow(fn_alloc, 0x00411114u, fAlloc.ret_var, esi_save);

    const auto sums = compute_return_summaries(prog);
    check(sums.at(fn_alloc).kind == ReturnSummaryKind::FreshAlloc &&
              sums.at(fn_alloc).consts.empty(),
          "G2 alloc with locked __cdecl _unlock stays FreshAlloc({})");
}

// G3: Factory stores vtbl into newly allocated object (V1 violation -> General).
void test_summary_factory_store_downgrades_general() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea fn_new = 0x00412000u;
    const guest_ea fn_factory = 0x00412100u;
    const guest_ea fn_caller = 0x00412200u;
    const guest_ea fn_ext = 0x00700001u;
    const u32 vtbl_ea = 0x00520000u;

    auto& fNew = prog.add_function(fn_new);
    fNew.ret_var = prog.new_var("new_ret", fn_new);
    const VarId t_ext = prog.new_var("t_ext", fn_new, AbstractValue::make_fn_ptr({fn_ext}));
    const VarId p_new = prog.new_var("p_new", fn_new);
    prog.add_call(fn_new, 0x00412004u, t_ext, {}, p_new, false, "direct");
    prog.add_flow(fn_new, 0x00412008u, fNew.ret_var, p_new);

    auto& fFac = prog.add_function(fn_factory);
    fFac.ret_var = prog.new_var("fac_ret", fn_factory);
    const VarId t_new = prog.new_var("t_new", fn_factory, AbstractValue::make_fn_ptr({fn_new}));
    const VarId fp = prog.new_var("fp", fn_factory);
    const VarId v_vtbl = prog.new_var("vtbl", fn_factory, AbstractValue::make_const(vtbl_ea));
    prog.add_call(fn_factory, 0x00412104u, t_new, {}, fp, false, "direct");
    prog.add_store(fn_factory, 0x00412108u, fp, AccessOffset::make_const(0), v_vtbl, 4);
    prog.add_flow(fn_factory, 0x0041210Cu, fFac.ret_var, fp);

    auto& fCaller = prog.add_function(fn_caller);
    fCaller.ret_var = prog.new_var("caller_ret", fn_caller);
    const VarId t_fac = prog.new_var("t_fac", fn_caller, AbstractValue::make_fn_ptr({fn_factory}));
    const VarId obj = prog.new_var("obj", fn_caller);
    const VarId loaded_vtbl = prog.new_var("loaded_vtbl", fn_caller);
    prog.add_call(fn_caller, 0x00412204u, t_fac, {}, obj, false, "direct");
    prog.add_load(fn_caller, 0x00412208u, loaded_vtbl, obj, AccessOffset::make_const(0), 4);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "G3 converged");
    check(res.return_summaries.at(fn_new).kind == ReturnSummaryKind::FreshAlloc,
          "G3 op_new is FreshAlloc");
    check(res.return_summaries.at(fn_factory).kind == ReturnSummaryKind::General,
          "G3 factory downgrades to General (V1)");
    check(res.var_vals[loaded_vtbl].has_const() &&
              res.var_vals[loaded_vtbl].consts.count(vtbl_ea) == 1,
          "G3 caller observes vtbl written by factory");
}

// G4: Factory ctor/escape/uncontracted IAT downgrade (a)-(e).
void test_summary_factory_ctor_and_escape_downgrade() {
    FakeOracle oracle;
    const guest_ea fn_ext = 0x00700010u;

    auto make_op_new = [&](UnifiedProgram& prog, guest_ea fea) {
        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("new_ret", fea);
        const VarId t = prog.new_var("t_ext", fea, AbstractValue::make_fn_ptr({fn_ext}));
        const VarId p = prog.new_var("p", fea);
        prog.add_call(fea, fea + 4, t, {}, p, false, "direct");
        prog.add_flow(fea, fea + 8, f.ret_var, p);
    };

    // (a) p = op_new(); mov ecx, p; call Foo::Foo; return p;
    {
        UnifiedProgram prog;
        const guest_ea fn_new = 0x00413000u;
        const guest_ea fn_ctor = 0x00413100u;
        const guest_ea fn_fac = 0x00413200u;
        const guest_ea fn_caller = 0x00413300u;
        const u32 marker = 0x00531234u;
        make_op_new(prog, fn_new);

        AbiSummary ctor_abi;
        ctor_abi.reg_arg_mask = emit::RegArgMask::Ecx;
        auto& fCtor = prog.add_function(fn_ctor, ctor_abi);
        fCtor.ret_var = prog.new_var("ctor_ret", fn_ctor);
        const VarId in_ecx = prog.new_var("in_ecx", fn_ctor);
        fCtor.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId v_m = prog.new_var("m", fn_ctor, AbstractValue::make_const(marker));
        prog.add_store(fn_ctor, 0x00413104u, in_ecx, AccessOffset::make_const(0x04), v_m, 4);
        prog.add_flow(fn_ctor, 0x00413108u, fCtor.ret_var, in_ecx);

        auto& fFac = prog.add_function(fn_fac);
        fFac.ret_var = prog.new_var("fac_ret", fn_fac);
        const VarId t_new = prog.new_var("t_new", fn_fac, AbstractValue::make_fn_ptr({fn_new}));
        const VarId p = prog.new_var("p", fn_fac);
        const VarId t_ctor = prog.new_var("t_ctor", fn_fac, AbstractValue::make_fn_ptr({fn_ctor}));
        const VarId cr = prog.new_var("cr", fn_fac);
        prog.add_call(fn_fac, 0x00413204u, t_new, {}, p, false, "direct");
        prog.add_call(fn_fac, 0x00413208u, t_ctor, {{Gpr32::Ecx, std::nullopt, p}}, cr, false, "direct");
        prog.add_flow(fn_fac, 0x0041320Cu, fFac.ret_var, p);

        auto& fCaller = prog.add_function(fn_caller);
        fCaller.ret_var = prog.new_var("caller_ret", fn_caller);
        const VarId t_fac = prog.new_var("t_fac", fn_caller, AbstractValue::make_fn_ptr({fn_fac}));
        const VarId obj = prog.new_var("obj", fn_caller);
        const VarId fld = prog.new_var("fld", fn_caller);
        prog.add_call(fn_caller, 0x00413304u, t_fac, {}, obj, false, "direct");
        prog.add_load(fn_caller, 0x00413308u, fld, obj, AccessOffset::make_const(0x04), 4);

        const SolverResult res = solve_unified(prog, oracle);
        check(res.return_summaries.at(fn_fac).kind == ReturnSummaryKind::General,
              "G4(a) factory calling ctor downgrades to General");
        check(res.var_vals[fld].has_const() && res.var_vals[fld].consts.count(marker) == 1,
              "G4(a) caller observes field written by Foo::Foo");
    }

    // (b) p = op_new(); mov [g_last], p; return p;
    {
        UnifiedProgram prog;
        const guest_ea fn_new = 0x00413400u;
        const guest_ea fn_fac = 0x00413500u;
        const guest_ea fn_caller = 0x00413600u;
        const std::int64_t g_last = 0x00550000;
        make_op_new(prog, fn_new);

        auto& fFac = prog.add_function(fn_fac);
        fFac.ret_var = prog.new_var("fac_ret", fn_fac);
        const VarId t_new = prog.new_var("t_new", fn_fac, AbstractValue::make_fn_ptr({fn_new}));
        const VarId p = prog.new_var("p", fn_fac);
        const VarId gbase = prog.new_var(
            "gbase", fn_fac,
            AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(g_last)));
        prog.add_call(fn_fac, 0x00413504u, t_new, {}, p, false, "direct");
        prog.add_store(fn_fac, 0x00413508u, gbase, AccessOffset::make_const(0), p, 4);
        prog.add_flow(fn_fac, 0x0041350Cu, fFac.ret_var, p);

        auto& fCaller = prog.add_function(fn_caller);
        fCaller.ret_var = prog.new_var("caller_ret", fn_caller);
        const VarId t_fac = prog.new_var("t_fac", fn_caller, AbstractValue::make_fn_ptr({fn_fac}));
        const VarId obj = prog.new_var("obj", fn_caller);
        const VarId ld = prog.new_var("ld", fn_caller);
        prog.add_call(fn_caller, 0x00413604u, t_fac, {}, obj, false, "direct");
        prog.add_load(fn_caller, 0x00413608u, ld, obj, AccessOffset::make_const(0), 4);

        const SolverResult res = solve_unified(prog, oracle);
        check(res.return_summaries.at(fn_fac).kind == ReturnSummaryKind::General,
              "G4(b) global escape downgrades to General");
        const AbstractValue& gval =
            res.regions.at(RegionId::global_data()).fields.at(g_last).val;
        check(gval.has_ptr() && res.var_vals[obj].has_ptr() &&
                  gval.ptrs == res.var_vals[obj].ptrs,
              "G4(b) g_last and return value point to same HeapOrParam");
    }

    // (c) p = op_new(); push p; call memset; return p; (stack_off arg binding)
    {
        UnifiedProgram prog;
        const guest_ea fn_new = 0x00413700u;
        const guest_ea fn_memset = 0x00413780u;
        const guest_ea fn_fac = 0x00413800u;
        make_op_new(prog, fn_new);
        AbiSummary ms_abi;
        ms_abi.cleanup = CleanupLat::Caller;
        ms_abi.ret_bytes = RetBytesLat::known(0);
        ms_abi.locks.ret_bytes = true;
        ms_abi.stack_arg_bytes = StackArgBytes::known(12);
        ms_abi.locks.stack_arg_bytes = true;
        prog.add_function(fn_memset, ms_abi);

        auto& fFac = prog.add_function(fn_fac);
        fFac.ret_var = prog.new_var("fac_ret", fn_fac);
        const VarId t_new = prog.new_var("t_new", fn_fac, AbstractValue::make_fn_ptr({fn_new}));
        const VarId p = prog.new_var("p", fn_fac);
        const VarId t_ms = prog.new_var("t_ms", fn_fac, AbstractValue::make_fn_ptr({fn_memset}));
        const VarId mr = prog.new_var("mr", fn_fac);
        prog.add_call(fn_fac, 0x00413804u, t_new, {}, p, false, "direct");
        prog.add_call(fn_fac, 0x00413808u, t_ms, {{std::nullopt, 0, p}}, mr, false, "direct");
        prog.add_flow(fn_fac, 0x0041380Cu, fFac.ret_var, p);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fn_fac).kind == ReturnSummaryKind::General,
              "G4(c) stack arg escape to memset downgrades to General");
    }

    // (d) P0-1: sub esp, 4; mov [esp], p; call memset; mov eax, [esp]; ret
    //     (no stack_off in arg_map, memset may consume stack args -> disallow spill exemption!)
    {
        UnifiedProgram prog;
        const guest_ea fn_new = 0x00413900u;
        const guest_ea fn_memset = 0x00413980u;
        const guest_ea fn_fac = 0x00413A00u;
        make_op_new(prog, fn_new);
        auto& new_abi = prog.functions.at(fn_new).initial_abi;
        new_abi.ret_bytes = RetBytesLat::known(0);
        new_abi.locks.ret_bytes = true;
        new_abi.stack_arg_bytes = StackArgBytes::known(0);
        new_abi.locks.stack_arg_bytes = true;
        AbiSummary ms_abi;
        ms_abi.cleanup = CleanupLat::Caller;
        ms_abi.ret_bytes = RetBytesLat::known(0);
        ms_abi.locks.ret_bytes = true;
        ms_abi.reg_arg_mask = emit::RegArgMask::None;
        ms_abi.locks.reg_arg_mask = true;
        ms_abi.stack_arg_bytes = StackArgBytes::known(12);
        ms_abi.locks.stack_arg_bytes = true;
        prog.add_function(fn_memset, ms_abi);

        auto& fFac = prog.add_function(fn_fac);
        fFac.ret_var = prog.new_var("fac_ret", fn_fac);
        const VarId esp0 = prog.new_var(
            "esp0", fn_fac,
            AbstractValue::make_ptr(RegionId::func_stack(fn_fac), OffsetExpr::make_const(0)));
        const VarId esp1 = prog.new_var("esp1", fn_fac);
        const VarId t_new = prog.new_var("t_new", fn_fac, AbstractValue::make_fn_ptr({fn_new}));
        const VarId p = prog.new_var("p", fn_fac);
        const VarId t_ms = prog.new_var("t_ms", fn_fac, AbstractValue::make_fn_ptr({fn_memset}));
        const VarId mr = prog.new_var("mr", fn_fac);
        const VarId reload = prog.new_var("reload", fn_fac);
        prog.add_call(fn_fac, 0x00413A04u, t_new, {}, p, false, "direct");
        prog.add_offset(fn_fac, 0x00413A08u, esp1, esp0, OffsetExpr::make_const(-4));
        prog.add_store(fn_fac, 0x00413A0Cu, esp1, AccessOffset::make_const(0), p, 4);
        prog.add_call(fn_fac, 0x00413A10u, t_ms, {}, mr, false, "direct");
        prog.add_load(fn_fac, 0x00413A14u, reload, esp1, AccessOffset::make_const(0), 4);
        prog.add_flow(fn_fac, 0x00413A18u, fFac.ret_var, reload);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fn_fac).kind == ReturnSummaryKind::General,
              "G4(d) P0-1 stack spill across stack-arg call triggers V2 -> General");
    }

    // (e) P0-2: uncontracted IAT stub (ret_var == kInvalidVar && !locks.reg_arg_mask)
    //     must conservatively assume 0x3F consumed regs -> V3 -> General.
    {
        UnifiedProgram prog;
        const guest_ea fn_new = 0x00413B00u;
        const guest_ea iat_unknown = 0x00501020u;
        const guest_ea fn_fac = 0x00413C00u;
        make_op_new(prog, fn_new);

        AbiSummary unk_abi;  // locks.reg_arg_mask == false!
        prog.lock_global_slot(static_cast<std::int64_t>(iat_unknown),
                              AbstractValue::make_fn_ptr({iat_unknown}, unk_abi), 4, "iat");
        prog.add_function(iat_unknown, unk_abi);

        auto& fFac = prog.add_function(fn_fac);
        fFac.ret_var = prog.new_var("fac_ret", fn_fac);
        const VarId t_new = prog.new_var("t_new", fn_fac, AbstractValue::make_fn_ptr({fn_new}));
        const VarId p = prog.new_var("p", fn_fac);
        const VarId gbase = prog.new_var(
            "gbase", fn_fac,
            AbstractValue::make_ptr(RegionId::global_data(),
                                    OffsetExpr::make_const(static_cast<std::int64_t>(iat_unknown))));
        const VarId iat_t = prog.new_var("iat_t", fn_fac);
        const VarId ur = prog.new_var("ur", fn_fac);
        prog.add_call(fn_fac, 0x00413C04u, t_new, {}, p, false, "direct");
        prog.add_load(fn_fac, 0x00413C08u, iat_t, gbase, AccessOffset::make_const(0), 4);
        prog.add_call(fn_fac, 0x00413C0Cu, iat_t, {{Gpr32::Ecx, std::nullopt, p}}, ur, false, "mem");
        prog.add_flow(fn_fac, 0x00413C10u, fFac.ret_var, p);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fn_fac).kind == ReturnSummaryKind::General,
              "G4(e) P0-2 uncontracted IAT consumes 0x3F -> V3 -> General");
    }
}

// G5: Constructor calls op_new(), stores into [ecx+0x10], returns ecx.
//     12 callers stay isolated with zero ptrset_overflow.
void test_summary_ctor_alloc_member_returns_this() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea fn_ext = 0x00700020u;
    const guest_ea fn_new = 0x00414000u;
    const guest_ea fn_ctor = 0x00414100u;

    auto& fNew = prog.add_function(fn_new);
    fNew.ret_var = prog.new_var("new_ret", fn_new);
    const VarId t_ext = prog.new_var("t_ext", fn_new, AbstractValue::make_fn_ptr({fn_ext}));
    const VarId p_new = prog.new_var("p_new", fn_new);
    prog.add_call(fn_new, 0x00414004u, t_ext, {}, p_new, false, "direct");
    prog.add_flow(fn_new, 0x00414008u, fNew.ret_var, p_new);

    AbiSummary ctor_abi;
    ctor_abi.reg_arg_mask = emit::RegArgMask::Ecx;
    auto& fCtor = prog.add_function(fn_ctor, ctor_abi);
    fCtor.ret_var = prog.new_var("ctor_ret", fn_ctor);
    const VarId in_ecx = prog.new_var("in_ecx", fn_ctor);
    fCtor.entry_regs[Gpr32::Ecx] = in_ecx;
    const VarId t_new = prog.new_var("t_new", fn_ctor, AbstractValue::make_fn_ptr({fn_new}));
    const VarId member = prog.new_var("member", fn_ctor);
    prog.add_call(fn_ctor, 0x00414104u, t_new, {}, member, false, "direct");
    prog.add_store(fn_ctor, 0x00414108u, in_ecx, AccessOffset::make_const(0x10), member, 4);
    prog.add_flow(fn_ctor, 0x0041410Cu, fCtor.ret_var, in_ecx);

    std::vector<VarId> caller_rets;
    std::vector<RegionId> expected_regions;
    for (int i = 0; i < 12; ++i) {
        const guest_ea fea = 0x00422000u + static_cast<guest_ea>(i * 0x100);
        const RegionId r = RegionId::heap_or_param(9000u + static_cast<std::uint64_t>(i));
        expected_regions.push_back(r);
        auto& fc = prog.add_function(fea);
        fc.ret_var = prog.new_var("cret", fea);
        const VarId obj = prog.new_var(
            "obj", fea, AbstractValue::make_ptr(r, OffsetExpr::make_const(0)));
        const VarId tc = prog.new_var("tc", fea, AbstractValue::make_fn_ptr({fn_ctor}));
        const VarId rval = prog.new_var("rval", fea);
        prog.add_call(fea, fea + 0x10u, tc, {{Gpr32::Ecx, std::nullopt, obj}}, rval, false, "direct");
        caller_rets.push_back(rval);
    }

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "G5 converged");
    check(res.return_summaries.at(fn_new).kind == ReturnSummaryKind::FreshAlloc,
          "G5 op_new is FreshAlloc");
    const auto& cs = res.return_summaries.at(fn_ctor);
    check(cs.kind == ReturnSummaryKind::Param &&
              cs.param_src == ParamSource::make_reg(Gpr32::Ecx) &&
              cs.param_offset == 0 && cs.consts.empty(),
          "G5 ctor summary is Param(Ecx, 0, {})");
    for (int i = 0; i < 12; ++i) {
        const AbstractValue& v = res.var_vals[caller_rets[i]];
        check(!v.is_top && !v.ptrset_overflow && v.ptrs.size() == 1 &&
                  v.ptrs.count(expected_regions[i]) == 1,
              "G5 caller return isolated without overflow");
    }
}

// G6: Callee-saved register (real x86) & FuncStack spill positive/negative (a)-(e).
void test_summary_callee_saved_reg_and_funcstack_spill() {
    // (a) Real x86: push esi; mov esi, ecx; mov dword ptr [esi], 0x501000; mov eax, esi; pop esi; ret
    {
        const std::vector<u8> code = {
            0x56,                               // push esi
            0x89, 0xCE,                         // mov esi, ecx
            0xC7, 0x06, 0x00, 0x10, 0x50, 0x00, // mov dword ptr [esi], 0x501000
            0x89, 0xF0,                         // mov eax, esi
            0x5E,                               // pop esi
            0xC3,                               // ret
        };
        UnifiedProgram prog;
        extract_function_from_bytes(prog, 0x00415000u, code, 0x00415000u);
        const auto sums = compute_return_summaries(prog);
        const auto& s = sums.at(0x00415000u);
        check(s.kind == ReturnSummaryKind::Param &&
                  s.param_src == ParamSource::make_reg(Gpr32::Ecx) &&
                  s.param_offset == 0 && s.consts.empty(),
              "G6(a) real x86 push esi; mov esi, ecx; mov [esi], ..; mov eax, esi; pop esi; ret -> Param(Ecx, 0)");
    }

    // (b) Safe FuncStack single slot spill: mov [ebp-4], ecx; mov eax, [ebp-4]; ret
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00415100u;
        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("ret", fea);
        const VarId in_ecx = prog.new_var("in_ecx", fea);
        f.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId ebp = prog.new_var(
            "ebp", fea,
            AbstractValue::make_ptr(RegionId::func_stack(fea), OffsetExpr::make_const(0)));
        const VarId tmp = prog.new_var("tmp", fea);
        prog.add_store(fea, fea + 4, ebp, AccessOffset::make_const(-4), in_ecx, 4);
        prog.add_load(fea, fea + 8, tmp, ebp, AccessOffset::make_const(-4), 4);
        prog.add_flow(fea, fea + 12, f.ret_var, tmp);

        const auto sums = compute_return_summaries(prog);
        const auto& s = sums.at(fea);
        check(s.kind == ReturnSummaryKind::Param &&
                  s.param_src == ParamSource::make_reg(Gpr32::Ecx) &&
                  s.param_offset == 0,
              "G6(b) safe FuncStack spill -> Param(Ecx, 0)");
    }

    // (c) Slot overwritten by edx -> General.
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00415200u;
        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("ret", fea);
        const VarId in_ecx = prog.new_var("in_ecx", fea);
        const VarId in_edx = prog.new_var("in_edx", fea);
        f.entry_regs[Gpr32::Ecx] = in_ecx;
        f.entry_regs[Gpr32::Edx] = in_edx;
        const VarId ebp = prog.new_var(
            "ebp", fea,
            AbstractValue::make_ptr(RegionId::func_stack(fea), OffsetExpr::make_const(0)));
        const VarId tmp = prog.new_var("tmp", fea);
        prog.add_store(fea, fea + 4, ebp, AccessOffset::make_const(-4), in_ecx, 4);
        prog.add_store(fea, fea + 8, ebp, AccessOffset::make_const(-4), in_edx, 4);
        prog.add_load(fea, fea + 12, tmp, ebp, AccessOffset::make_const(-4), 4);
        prog.add_flow(fea, fea + 16, f.ret_var, tmp);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "G6(c) FuncStack overwrite with edx -> General");
    }

    // (d) Stack address escapes to helper -> General.
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00415300u;
        const guest_ea helper = 0x00415380u;
        AbiSummary h_abi;
        h_abi.reg_arg_mask = emit::RegArgMask::Eax;
        h_abi.ret_bytes = RetBytesLat::known(0);
        h_abi.locks.ret_bytes = true;
        prog.add_function(helper, h_abi);

        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("ret", fea);
        const VarId in_ecx = prog.new_var("in_ecx", fea);
        f.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId ebp = prog.new_var(
            "ebp", fea,
            AbstractValue::make_ptr(RegionId::func_stack(fea), OffsetExpr::make_const(0)));
        const VarId slot_addr = prog.new_var("slot_addr", fea);
        const VarId t_h = prog.new_var("t_h", fea, AbstractValue::make_fn_ptr({helper}));
        const VarId hr = prog.new_var("hr", fea);
        const VarId tmp = prog.new_var("tmp", fea);
        prog.add_store(fea, fea + 4, ebp, AccessOffset::make_const(-4), in_ecx, 4);
        prog.add_offset(fea, fea + 8, slot_addr, ebp, OffsetExpr::make_const(-4));
        prog.add_call(fea, fea + 12, t_h, {{Gpr32::Eax, std::nullopt, slot_addr}}, hr, false, "direct");
        prog.add_load(fea, fea + 16, tmp, ebp, AccessOffset::make_const(-4), 4);
        prog.add_flow(fea, fea + 20, f.ret_var, tmp);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "G6(d) stack addr escape disables FuncStack spill -> General");
    }

    // (e) P0-4: cross-stdcall stack spill disabled -> General.
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00415400u;
        const guest_ea fn_std4 = 0x00415480u;
        AbiSummary s4_abi;
        s4_abi.cleanup = CleanupLat::Callee;
        s4_abi.ret_bytes = RetBytesLat::known(4);
        s4_abi.locks.ret_bytes = true;
        s4_abi.reg_arg_mask = emit::RegArgMask::None;
        s4_abi.locks.reg_arg_mask = true;
        prog.add_function(fn_std4, s4_abi);

        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("ret", fea);
        const VarId in_ecx = prog.new_var("in_ecx", fea);
        f.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId esp0 = prog.new_var(
            "esp0", fea,
            AbstractValue::make_ptr(RegionId::func_stack(fea), OffsetExpr::make_const(0)));
        const VarId esp1 = prog.new_var("esp1", fea);
        const VarId t_s4 = prog.new_var("t_s4", fea, AbstractValue::make_fn_ptr({fn_std4}));
        const VarId sr = prog.new_var("sr", fea);
        const VarId tmp = prog.new_var("tmp", fea);
        prog.add_offset(fea, fea + 4, esp1, esp0, OffsetExpr::make_const(-4));
        prog.add_store(fea, fea + 8, esp1, AccessOffset::make_const(0), in_ecx, 4);
        prog.add_call(fea, fea + 12, t_s4, {}, sr, false, "direct");
        prog.add_load(fea, fea + 16, tmp, esp1, AccessOffset::make_const(0), 4);
        prog.add_flow(fea, fea + 20, f.ret_var, tmp);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "G6(e) P0-4 cross-stdcall FuncStack spill disabled -> General");
    }
}

// G7: this-adjust tail-call thunk: sub ecx, 0x14; jmp Base::ctor.
void test_summary_this_adjust_tail_thunk() {
    FakeOracle oracle;
    UnifiedProgram prog;

    const guest_ea fn_base = 0x00416000u;
    const guest_ea fn_thunk = 0x00416100u;
    const guest_ea fn_caller = 0x00416200u;
    const RegionId r_der = RegionId::heap_or_param(777);

    AbiSummary ecx_abi;
    ecx_abi.reg_arg_mask = emit::RegArgMask::Ecx;

    auto& fBase = prog.add_function(fn_base, ecx_abi);
    fBase.ret_var = prog.new_var("base_ret", fn_base);
    const VarId base_ecx = prog.new_var("base_ecx", fn_base);
    fBase.entry_regs[Gpr32::Ecx] = base_ecx;
    prog.add_flow(fn_base, 0x00416004u, fBase.ret_var, base_ecx);

    auto& fThunk = prog.add_function(fn_thunk, ecx_abi);
    fThunk.ret_var = prog.new_var("thunk_ret", fn_thunk);
    const VarId th_ecx = prog.new_var("th_ecx", fn_thunk);
    fThunk.entry_regs[Gpr32::Ecx] = th_ecx;
    const VarId adj = prog.new_var("adj", fn_thunk);
    const VarId t_base = prog.new_var("t_base", fn_thunk, AbstractValue::make_fn_ptr({fn_base}));
    prog.add_offset(fn_thunk, 0x00416104u, adj, th_ecx, OffsetExpr::make_const(-0x14));
    prog.add_call(fn_thunk, 0x00416108u, t_base, {{Gpr32::Ecx, std::nullopt, adj}},
                  kInvalidVar, /*is_tail=*/true, "direct");

    auto& fCaller = prog.add_function(fn_caller);
    fCaller.ret_var = prog.new_var("caller_ret", fn_caller);
    const VarId der_sub = prog.new_var(
        "der_sub", fn_caller,
        AbstractValue::make_ptr(r_der, OffsetExpr::make_const(0x14)));
    const VarId t_th = prog.new_var("t_th", fn_caller, AbstractValue::make_fn_ptr({fn_thunk}));
    const VarId res_v = prog.new_var("res_v", fn_caller);
    prog.add_call(fn_caller, 0x00416204u, t_th, {{Gpr32::Ecx, std::nullopt, der_sub}},
                  res_v, false, "direct");

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "G7 converged");
    const auto& ts = res.return_summaries.at(fn_thunk);
    check(ts.kind == ReturnSummaryKind::Param &&
              ts.param_src == ParamSource::make_reg(Gpr32::Ecx) &&
              ts.param_offset == -0x14 && ts.consts.empty(),
          "G7 thunk summary is Param(Ecx, -0x14, {})");
    check(res.var_vals[res_v].ptrs.count(r_der) == 1 &&
              res.var_vals[res_v].ptrs.at(r_der) == OffsetExpr::make_const(0),
          "G7 caller return converges to Derived+0");
    check(res.var_vals[base_ecx].ptrs.count(r_der) == 1 &&
              res.var_vals[base_ecx].ptrs.at(r_der) == OffsetExpr::make_const(0),
          "G7 Base::ctor receives Derived+0");
}

// G8: Param null union & backward Demand (off == 0 vs off != 0 vs locked ABI exclusion).
void test_summary_param_null_and_backward_demand() {
    FakeOracle oracle;
    const guest_ea fn_target_code = 0x00418000u;
    oracle.code_entries.insert(fn_target_code);

    // (a) Param(Ecx, 0, {0}) consumed by Call -> propagates UsedAsFnPtr back to arg_v.
    {
        UnifiedProgram prog;
        const guest_ea fn_id = 0x00417000u;
        const guest_ea fn_caller = 0x00417100u;
        AbiSummary abi;
        abi.reg_arg_mask = emit::RegArgMask::Ecx;
        auto& fId = prog.add_function(fn_id, abi);
        fId.ret_var = prog.new_var("id_ret", fn_id);
        const VarId in_ecx = prog.new_var("in_ecx", fn_id);
        fId.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId c0 = prog.new_var("c0", fn_id, AbstractValue::make_const(0));
        prog.add_flow(fn_id, 0x00417004u, fId.ret_var, in_ecx);
        prog.add_flow(fn_id, 0x00417008u, fId.ret_var, c0);

        auto& fCaller = prog.add_function(fn_caller);
        fCaller.ret_var = prog.new_var("cret", fn_caller);
        const VarId arg = prog.new_var("arg", fn_caller, AbstractValue::make_const(fn_target_code));
        const VarId t_id = prog.new_var("t_id", fn_caller, AbstractValue::make_fn_ptr({fn_id}));
        const VarId rval = prog.new_var("rval", fn_caller);
        const VarId call_ret = prog.new_var("call_ret", fn_caller);
        prog.add_call(fn_caller, 0x00417104u, t_id, {{Gpr32::Ecx, std::nullopt, arg}},
                      rval, false, "direct");
        prog.add_call(fn_caller, 0x00417108u, rval, {}, call_ret, false, "reg");

        const SolverResult res = solve_unified(prog, oracle);
        check(res.var_dems[arg].as_fn_ptr,
              "G8(a) Param(Ecx, 0, {0}) propagates UsedAsFnPtr back to arg");
        check(res.var_vals[arg].has_fn() &&
                  res.var_vals[arg].fn_targets.count(fn_target_code) == 1,
              "G8(a) arg constant promoted to FnPtr");
    }

    // (b) Param(Ecx, 0x14, {}) consumed by Call and Load -> propagates UsedAsPtr, NOT UsedAsFnPtr.
    {
        UnifiedProgram prog;
        const guest_ea fn_off = 0x00417200u;
        const guest_ea fn_caller = 0x00417300u;
        AbiSummary abi;
        abi.reg_arg_mask = emit::RegArgMask::Ecx;
        auto& fOff = prog.add_function(fn_off, abi);
        fOff.ret_var = prog.new_var("off_ret", fn_off);
        const VarId in_ecx = prog.new_var("in_ecx", fn_off);
        fOff.entry_regs[Gpr32::Ecx] = in_ecx;
        prog.add_offset(fn_off, 0x00417204u, fOff.ret_var, in_ecx, OffsetExpr::make_const(0x14));

        auto& fCaller = prog.add_function(fn_caller);
        fCaller.ret_var = prog.new_var("cret", fn_caller);
        const VarId arg = prog.new_var("arg", fn_caller, AbstractValue::make_const(fn_target_code));
        const VarId t_off = prog.new_var("t_off", fn_caller, AbstractValue::make_fn_ptr({fn_off}));
        const VarId rval = prog.new_var("rval", fn_caller);
        const VarId call_ret = prog.new_var("call_ret", fn_caller);
        const VarId ld = prog.new_var("ld", fn_caller);
        prog.add_call(fn_caller, 0x00417304u, t_off, {{Gpr32::Ecx, std::nullopt, arg}},
                      rval, false, "direct");
        prog.add_call(fn_caller, 0x00417308u, rval, {}, call_ret, false, "reg");
        prog.add_load(fn_caller, 0x0041730Cu, ld, rval, AccessOffset::make_const(0), 4);

        const SolverResult res = solve_unified(prog, oracle);
        check(res.var_dems[arg].as_ptr && !res.var_dems[arg].as_fn_ptr,
              "G8(b) Param(Ecx, 0x14) propagates UsedAsPtr only, never UsedAsFnPtr");
    }

    // (c) Locked ABI excluding Ecx downgrades summary to General.
    {
        UnifiedProgram prog;
        const guest_ea fn_locked = 0x00417400u;
        AbiSummary abi;
        abi.reg_arg_mask = emit::RegArgMask::None;
        abi.locks.reg_arg_mask = true;
        auto& fL = prog.add_function(fn_locked, abi);
        fL.ret_var = prog.new_var("l_ret", fn_locked);
        const VarId in_ecx = prog.new_var("in_ecx", fn_locked);
        fL.entry_regs[Gpr32::Ecx] = in_ecx;
        prog.add_flow(fn_locked, 0x00417404u, fL.ret_var, in_ecx);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fn_locked).kind == ReturnSummaryKind::General,
              "G8(c) locked ABI excluding Ecx downgrades to General");
    }
}

// G9: Recursion, unresolved indirect, and dual-call purity confluence (a)-(d).
void test_summary_recursion_and_unresolved_indirect() {
    const guest_ea fn_ext = 0x00700030u;

    // (a) alloc_retry: returns ext() | 0 | alloc_retry() -> FreshAlloc({0}).
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00418000u;
        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("ret", fea);
        const VarId t_ext = prog.new_var("t_ext", fea, AbstractValue::make_fn_ptr({fn_ext}));
        const VarId t_self = prog.new_var("t_self", fea, AbstractValue::make_fn_ptr({fea}));
        const VarId p = prog.new_var("p", fea);
        const VarId r = prog.new_var("r", fea);
        const VarId c0 = prog.new_var("c0", fea, AbstractValue::make_const(0));
        prog.add_call(fea, 0x00418004u, t_ext, {}, p, false, "direct");
        prog.add_call(fea, 0x00418008u, t_self, {}, r, false, "direct");
        prog.add_flow(fea, 0x0041800Cu, f.ret_var, p);
        prog.add_flow(fea, 0x00418010u, f.ret_var, r);
        prog.add_flow(fea, 0x00418014u, f.ret_var, c0);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::FreshAlloc &&
                  sums.at(fea).consts == std::set<u32>{0},
              "G9(a) recursive alloc_retry -> FreshAlloc({0})");
    }

    // (b) advance(p): returns p | advance(p + 4) -> General (terminates).
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00418100u;
        AbiSummary abi;
        abi.reg_arg_mask = emit::RegArgMask::Ecx;
        auto& f = prog.add_function(fea, abi);
        f.ret_var = prog.new_var("ret", fea);
        const VarId in_ecx = prog.new_var("in_ecx", fea);
        f.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId p4 = prog.new_var("p4", fea);
        const VarId t_self = prog.new_var("t_self", fea, AbstractValue::make_fn_ptr({fea}));
        const VarId r = prog.new_var("r", fea);
        prog.add_offset(fea, 0x00418104u, p4, in_ecx, OffsetExpr::make_const(4));
        prog.add_call(fea, 0x00418108u, t_self, {{Gpr32::Ecx, std::nullopt, p4}}, r, false, "direct");
        prog.add_flow(fea, 0x0041810Cu, f.ret_var, in_ecx);
        prog.add_flow(fea, 0x00418110u, f.ret_var, r);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "G9(b) offset-incrementing recursion -> General");
    }

    // (c) Unresolved indirect call flowing into ret_var -> General.
    {
        UnifiedProgram prog;
        const guest_ea fea = 0x00418200u;
        auto& f = prog.add_function(fea);
        f.ret_var = prog.new_var("ret", fea);
        const VarId in_ecx = prog.new_var("in_ecx", fea);
        f.entry_regs[Gpr32::Ecx] = in_ecx;
        const VarId ind_ret = prog.new_var("ind_ret", fea);
        prog.add_call(fea, 0x00418204u, in_ecx, {}, ind_ret, false, "reg");
        prog.add_flow(fea, 0x00418208u, f.ret_var, ind_ret);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "G9(c) unresolved indirect call -> General");
    }

    // (d) P0-3: dual-call purity confluence in same function:
    //     call #1 produces pure FreshAlloc flowing to ret_var;
    //     call #2 produces FreshAlloc that escapes to a global.
    {
        auto build = [&](bool reverse_order) -> std::map<guest_ea, ReturnSummary> {
            UnifiedProgram prog;
            const guest_ea fn_new = 0x00418300u;
            const guest_ea fn_dual = 0x00418400u;
            const std::int64_t g_slot = 0x00550100;

            auto add_new = [&]() {
                auto& fn = prog.add_function(fn_new);
                fn.ret_var = prog.new_var("new_ret", fn_new);
                const VarId te = prog.new_var("te", fn_new, AbstractValue::make_fn_ptr({fn_ext}));
                const VarId np = prog.new_var("np", fn_new);
                prog.add_call(fn_new, 0x00418304u, te, {}, np, false, "direct");
                prog.add_flow(fn_new, 0x00418308u, fn.ret_var, np);
            };
            auto add_dual = [&]() {
                auto& fd = prog.add_function(fn_dual);
                fd.ret_var = prog.new_var("dual_ret", fn_dual);
                const VarId tn1 = prog.new_var("tn1", fn_dual, AbstractValue::make_fn_ptr({fn_new}));
                const VarId tn2 = prog.new_var("tn2", fn_dual, AbstractValue::make_fn_ptr({fn_new}));
                const VarId p1 = prog.new_var("p1", fn_dual);
                const VarId p2 = prog.new_var("p2", fn_dual);
                const VarId gb = prog.new_var(
                    "gb", fn_dual,
                    AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(g_slot)));
                if (reverse_order) {
                    prog.add_call(fn_dual, 0x00418408u, tn2, {}, p2, false, "direct");
                    prog.add_store(fn_dual, 0x0041840Cu, gb, AccessOffset::make_const(0), p2, 4);
                    prog.add_call(fn_dual, 0x00418404u, tn1, {}, p1, false, "direct");
                    prog.add_flow(fn_dual, 0x00418410u, fd.ret_var, p1);
                } else {
                    prog.add_call(fn_dual, 0x00418404u, tn1, {}, p1, false, "direct");
                    prog.add_flow(fn_dual, 0x00418410u, fd.ret_var, p1);
                    prog.add_call(fn_dual, 0x00418408u, tn2, {}, p2, false, "direct");
                    prog.add_store(fn_dual, 0x0041840Cu, gb, AccessOffset::make_const(0), p2, 4);
                }
            };
            if (reverse_order) {
                add_dual();
                add_new();
            } else {
                add_new();
                add_dual();
            }
            return compute_return_summaries(prog);
        };

        const auto fwd = build(false);
        const auto rev = build(true);
        check(fwd == rev, "G9(d) forward/reverse order produce identical summaries");
        check(fwd.at(0x00418300u).kind == ReturnSummaryKind::FreshAlloc,
              "G9(d) fn_new stays FreshAlloc");
        check(fwd.at(0x00418400u).kind == ReturnSummaryKind::FreshAlloc,
              "G9(d) escaping call #2 does not poison pure call #1");
    }
}

// G10: Mixed indirect call resolving {f_param, f_fresh, f_general} in Pass 2 + confluence.
void test_summary_mixed_indirect_call_and_confluence() {
    FakeOracle oracle;
    const guest_ea fn_param = 0x00419000u;
    const guest_ea fn_fresh = 0x00419100u;
    const guest_ea fn_gen = 0x00419200u;
    const guest_ea fn_caller = 0x00419300u;
    const guest_ea fn_ext = 0x00700040u;
    const guest_ea site_ea = 0x00419320u;
    const std::int64_t rw_slot_param = 0x00560000;
    const std::int64_t rw_slot_fresh = 0x00560004;
    const std::int64_t rw_slot_gen = 0x00560008;
    const u32 gen_const = 0x12345678u;

    oracle.rw_u32[static_cast<guest_ea>(rw_slot_param)] = fn_param;
    oracle.rw_u32[static_cast<guest_ea>(rw_slot_fresh)] = fn_fresh;
    oracle.rw_u32[static_cast<guest_ea>(rw_slot_gen)] = fn_gen;
    oracle.code_entries.insert(fn_param);
    oracle.code_entries.insert(fn_fresh);
    oracle.code_entries.insert(fn_gen);

    const RegionId r_arg = RegionId::heap_or_param(555);

    auto run_once = [&](bool reverse_constraints) {
        UnifiedProgram prog;

        AbiSummary p_abi;
        p_abi.reg_arg_mask = emit::RegArgMask::Ecx;
        auto& fP = prog.add_function(fn_param, p_abi);
        fP.ret_var = prog.new_var("p_ret", fn_param);
        const VarId in_ecx = prog.new_var("in_ecx", fn_param);
        fP.entry_regs[Gpr32::Ecx] = in_ecx;
        prog.add_flow(fn_param, 0x00419004u, fP.ret_var, in_ecx);

        auto& fF = prog.add_function(fn_fresh);
        fF.ret_var = prog.new_var("f_ret", fn_fresh);
        const VarId t_ext = prog.new_var("t_ext", fn_fresh, AbstractValue::make_fn_ptr({fn_ext}));
        const VarId fp = prog.new_var("fp", fn_fresh);
        prog.add_call(fn_fresh, 0x00419104u, t_ext, {}, fp, false, "direct");
        prog.add_flow(fn_fresh, 0x00419108u, fF.ret_var, fp);

        auto& fG = prog.add_function(fn_gen);
        fG.ret_var = prog.new_var("g_ret", fn_gen);
        const VarId gc = prog.new_var("gc", fn_gen, AbstractValue::make_const(gen_const));
        prog.add_flow(fn_gen, 0x00419204u, fG.ret_var, gc);

        auto& fC = prog.add_function(fn_caller);
        fC.ret_var = prog.new_var("c_ret", fn_caller);
        const VarId arg = prog.new_var(
            "arg", fn_caller, AbstractValue::make_ptr(r_arg, OffsetExpr::make_const(0)));
        const VarId g1 = prog.new_var(
            "g1", fn_caller,
            AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(rw_slot_param)));
        const VarId g2 = prog.new_var(
            "g2", fn_caller,
            AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(rw_slot_fresh)));
        const VarId g3 = prog.new_var(
            "g3", fn_caller,
            AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(rw_slot_gen)));
        const VarId tgt = prog.new_var("tgt", fn_caller);
        const VarId rval = prog.new_var("rval", fn_caller);
        const VarId ld = prog.new_var("ld", fn_caller);
        prog.add_load(fn_caller, 0x00419304u, tgt, g1, AccessOffset::make_const(0), 4);
        prog.add_load(fn_caller, 0x00419308u, tgt, g2, AccessOffset::make_const(0), 4);
        prog.add_load(fn_caller, 0x0041930Cu, tgt, g3, AccessOffset::make_const(0), 4);
        prog.add_call(fn_caller, site_ea, tgt, {{Gpr32::Ecx, std::nullopt, arg}},
                      rval, false, "reg");
        prog.add_load(fn_caller, 0x00419328u, ld, rval, AccessOffset::make_const(0), 4);

        if (reverse_constraints) {
            std::reverse(prog.constraints.begin(), prog.constraints.end());
        }
        return std::make_pair(rval, solve_unified(prog, oracle));
    };

    const auto [rval_f, res_f] = run_once(false);
    const auto [rval_r, res_r] = run_once(true);

    check(res_f.converged && res_r.converged, "G10 both orders converged");
    const AbstractValue& rv = res_f.var_vals[rval_f];
    check(rv.ptrs.count(r_arg) == 1, "G10 ret contains f_param arg region");
    check(rv.ptrs.count(RegionId::heap_or_param(site_ea)) == 1,
          "G10 ret contains HeapOrParam(site_ea) from f_fresh");
    check(rv.consts.count(gen_const) == 1,
          "G10 ret contains f_general.ret_var constant");
    check(res_f.var_vals == res_r.var_vals, "G10 var_vals identical across constraint orders");
    check(res_f.diagnostics.size() == res_r.diagnostics.size(),
          "G10 diagnostics identical across constraint orders");
    for (std::size_t i = 0; i < res_f.diagnostics.size(); ++i) {
        check(res_f.diagnostics[i].code == res_r.diagnostics[i].code &&
                  res_f.diagnostics[i].ea == res_r.diagnostics[i].ea &&
                  res_f.diagnostics[i].detail == res_r.diagnostics[i].detail,
              "G10 diagnostic entry matches across orders");
    }
}

// #34: Phase 2 unlock — post-call ESP SSA VarId isolation + ebp-frame across stdcall.
void test_post_call_esp_ssa_and_ebp_frame_stdcall() {
    FakeOracle oracle;

    // (a) ebp-frame saving ecx in [ebp-4] across push 1; call stdcall_4; reload [ebp-4].
    {
        // 0x0041A000: 55              push ebp
        // 0x0041A001: 89 E5           mov ebp, esp
        // 0x0041A003: 83 EC 04        sub esp, 4
        // 0x0041A006: 89 4D FC        mov [ebp-4], ecx
        // 0x0041A009: 6A 01           push 1
        // 0x0041A00B: E8 70 00 00 00  call 0x0041A080 (stdcall_4)
        // 0x0041A010: 8B 45 FC        mov eax, [ebp-4]
        // 0x0041A013: 5D              pop ebp
        // 0x0041A014: C3              ret
        const std::vector<u8> code = {
            0x55,
            0x89, 0xE5,
            0x83, 0xEC, 0x04,
            0x89, 0x4D, 0xFC,
            0x6A, 0x01,
            0xE8, 0x70, 0x00, 0x00, 0x00,
            0x8B, 0x45, 0xFC,
            0x5D,
            0xC3,
        };
        const guest_ea fea = 0x0041A000u;
        const guest_ea fn_std4 = 0x0041A080u;
        UnifiedProgram prog;
        AbiSummary s4_abi;
        s4_abi.cleanup = CleanupLat::Callee;
        s4_abi.ret_bytes = RetBytesLat::known(4);
        s4_abi.locks.ret_bytes = true;
        s4_abi.reg_arg_mask = emit::RegArgMask::None;
        s4_abi.locks.reg_arg_mask = true;
        prog.add_function(fn_std4, s4_abi);
        extract_function_from_bytes(prog, fea, code, fea);

        // Verify post-call ESP received a distinct SSA VarId paired with the call.
        VarId esp_before = kInvalidVar;
        VarId esp_after = kInvalidVar;
        for (const auto& c : prog.constraints) {
            if (c.kind == ConstraintKind::Offset && c.ea == 0x0041A00Bu &&
                c.offset_expr.kind == OffsetKind::Any) {
                esp_before = c.base;
                esp_after = c.dst;
            }
        }
        check(esp_before != kInvalidVar && esp_after != kInvalidVar &&
                  esp_before != esp_after,
              "#34(a) post-call esp has fresh distinct SSA VarId");

        const SolverResult res = solve_unified(prog, oracle);
        const auto& s = res.return_summaries.at(fea);
        check(s.kind == ReturnSummaryKind::Param &&
                  s.param_src == ParamSource::make_reg(Gpr32::Ecx) &&
                  s.param_offset == 0 && s.consts.empty(),
              "#34(a) ebp-frame across known stdcall_4 yields Param(Ecx, 0)");
        // esp0=0, push ebp=-4, sub esp,4=-8, push 1=-12, call stdcall_4 => esp_after=-8.
        const AbstractValue& ea_val = res.var_vals[esp_after];
        check(ea_val.ptrs.size() == 1 &&
                  ea_val.ptrs.count(RegionId::func_stack(fea)) == 1 &&
                  ea_val.ptrs.at(RegionId::func_stack(fea)) == OffsetExpr::make_const(-8),
              "#34(a) Phase 2 balances post-call esp to FuncStack(-8)");
    }

    // (b) No ebp-frame: sub esp, 4; mov [esp], ecx; call stdcall_4; mov eax, [esp]; ret
    //     Fresh post-call esp (-4 + 4 = 0 != -4) must NOT match saved slot at -4.
    {
        // 0x0041A100: 83 EC 04        sub esp, 4
        // 0x0041A103: 89 0C 24        mov [esp], ecx
        // 0x0041A106: E8 75 00 00 00  call 0x0041A180 (stdcall_4)
        // 0x0041A10B: 8B 04 24        mov eax, [esp]
        // 0x0041A10E: 83 C4 04        add esp, 4
        // 0x0041A111: C3              ret
        const std::vector<u8> code = {
            0x83, 0xEC, 0x04,
            0x89, 0x0C, 0x24,
            0xE8, 0x75, 0x00, 0x00, 0x00,
            0x8B, 0x04, 0x24,
            0x83, 0xC4, 0x04,
            0xC3,
        };
        const guest_ea fea = 0x0041A100u;
        const guest_ea fn_std4 = 0x0041A180u;
        UnifiedProgram prog;
        AbiSummary s4_abi;
        s4_abi.cleanup = CleanupLat::Callee;
        s4_abi.ret_bytes = RetBytesLat::known(4);
        s4_abi.locks.ret_bytes = true;
        s4_abi.reg_arg_mask = emit::RegArgMask::None;
        s4_abi.locks.reg_arg_mask = true;
        prog.add_function(fn_std4, s4_abi);
        extract_function_from_bytes(prog, fea, code, fea);

        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "#34(b) esp-frame across stdcall_4 isolates post-call esp -> General");
    }

    // (c) ebp-frame with unresolved indirect call followed by push eax (uses esp_after)
    //     must conservatively disable FuncStack slot passthrough -> General.
    {
        // 0x0041A200: 55        push ebp
        // 0x0041A201: 89 E5     mov ebp, esp
        // 0x0041A203: 83 EC 04  sub esp, 4
        // 0x0041A206: 89 4D FC  mov [ebp-4], ecx
        // 0x0041A209: FF D0     call eax (unresolved)
        // 0x0041A20B: 50        push eax (Store via unknown post-call esp)
        // 0x0041A20C: 8B 45 FC  mov eax, [ebp-4]
        // 0x0041A20F: C3        ret
        const std::vector<u8> code = {
            0x55,
            0x89, 0xE5,
            0x83, 0xEC, 0x04,
            0x89, 0x4D, 0xFC,
            0xFF, 0xD0,
            0x50,
            0x8B, 0x45, 0xFC,
            0xC3,
        };
        const guest_ea fea = 0x0041A200u;
        UnifiedProgram prog;
        extract_function_from_bytes(prog, fea, code, fea);
        const auto sums = compute_return_summaries(prog);
        check(sums.at(fea).kind == ReturnSummaryKind::General,
              "#34(c) unresolved call + post-call push disables slot passthrough -> General");
    }
}

// #35: Locked GlobalData IAT/override slot ignores non-exact strided_writes (mod / any).
void test_locked_global_slot_ignores_strided_writes() {
    FakeOracle oracle;
    const guest_ea fn_caller = 0x004EA540u;
    const guest_ea iat_slot = 0x0051D254u;

    for (const AccessOffset& sw_off : {AccessOffset::make_congruent(0, 4), AccessOffset::make_any()}) {
        UnifiedProgram prog;
        prog.lock_global_slot(static_cast<std::int64_t>(iat_slot),
                              AbstractValue::make_fn_ptr({iat_slot}), 4, "iat");

        auto& fc = prog.add_function(fn_caller);
        fc.ret_var = prog.new_var("ret", fn_caller);

        const VarId g0 = prog.new_var(
            "g0", fn_caller,
            AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(0)));
        const VarId top_v = prog.new_var("top_v", fn_caller, AbstractValue::make_top());
        const VarId g_iat = prog.new_var(
            "g_iat", fn_caller,
            AbstractValue::make_ptr(RegionId::global_data(),
                                    OffsetExpr::make_const(static_cast<std::int64_t>(iat_slot))));
        const VarId dst = prog.new_var("dst", fn_caller);
        const VarId call_ret = prog.new_var("call_ret", fn_caller);

        prog.add_store(fn_caller, 0x004EA550u, g0, sw_off, top_v, 4);
        prog.add_load(fn_caller, 0x004EA558u, dst, g_iat, AccessOffset::make_const(0), 4);
        prog.add_call(fn_caller, 0x004EA55Eu, dst, {}, call_ret, false, "mem");

        const SolverResult res = solve_unified(prog, oracle);
        check(res.converged, "#35 locked global slot converged");
        const AbstractValue& dv = res.var_vals[dst];
        check(!dv.is_top, "#35 locked global slot not polluted to Top by strided_writes");
        check(dv.fn_targets == std::set<guest_ea>{iat_slot},
              "#35 locked global slot resolves exact fn_targets == {0x0051D254}");
    }
}

// #36: Transient GlobalData + Any in Pass 1 worklist that converges to Top
//      (e.g. via FnPtr arithmetic) must NOT pollute written_global_slots.
void test_transient_store_top_does_not_pollute_written_global_slots() {
    FakeOracle oracle;
    oracle.rw_u32[0x00500300u] = 0x13572468u;
    oracle.code_entries.insert(0x00401000u);

    UnifiedProgram prog;
    const VarId v_g_any = prog.new_var(
        "g_any", 0x401000u,
        AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_any()));
    const VarId v_base = prog.new_var("base", 0x401000u);
    const VarId v_val = prog.new_var("val", 0x401000u, AbstractValue::make_const(1u));
    const VarId v_fn = prog.new_var(
        "fn", 0x401000u, AbstractValue::make_fn_ptr({0x00401000u}));
    const VarId v_one = prog.new_var("one", 0x401000u, AbstractValue::make_const(1u));
    const VarId v_top_arith = prog.new_var("top_arith", 0x401000u);
    const VarId v_g_300 = prog.new_var(
        "g_300", 0x401000u,
        AbstractValue::make_ptr(RegionId::global_data(), OffsetExpr::make_const(0x00500300)));
    const VarId out_300 = prog.new_var("out_300", 0x401000u);

    // FIFO worklist order:
    // 1. v_base transiently receives GlobalData + Any.
    // 2. Store(v_base, 0, v_val) runs while v_base is still GlobalData + Any.
    // 3. FnPtr arithmetic produces Top and flows into v_base, widening it to Top.
    prog.add_flow(0x401000u, 0x401001u, v_base, v_g_any);
    prog.add_store(0x401000u, 0x401002u, v_base, AccessOffset::make_const(0), v_val, 4);
    prog.add_arith(0x401000u, 0x401003u, v_top_arith, v_fn, v_one, ArithOp::Add);
    prog.add_flow(0x401000u, 0x401004u, v_base, v_top_arith);
    prog.add_load(0x401000u, 0x401005u, out_300, v_g_300, AccessOffset::make_const(0), 4);

    const SolverResult res = solve_unified(prog, oracle);
    check(res.converged, "#36 converged");
    check(res.var_vals[v_base].is_top, "#36 store base converged to Top");
    check(res.written_global_slots.empty(),
          "#36 transient GlobalData+Any before Top does NOT pollute written_global_slots");
    check(res.var_vals[out_300].consts.count(0x13572468u) == 1,
          "#36 unwritten .data slot 0x00500300 still injected in Pass 2");
}

}  // namespace

int main() {
    test_offset_and_access_lattice();
    test_ptrset_multi_inheritance();
    test_zero_pollution_demand_promotion();
    test_partial_write_order_independence();
    test_strided_writes_isolation();
    test_global_top_store_and_unbounded_load();
    test_pass2_retraction();
    test_call_gating_and_tailcall_propagation();
    test_offset_dual_congruent_and_fn_arith();
    test_locked_priority();
    test_synthetic_vm_dispatch_table();
    test_remaining_diagnostics();
    test_tsv_exports_and_determinism();

    test_extract_seh_exemption();
    test_extract_rep_stosd_bounded();
    test_extract_rep_movsd_vs_sse2();
    test_extract_switch_table_in_cfg();
    test_extract_range_guards();
    test_extract_push_pop_and_lea();
    test_extract_import_contracts_preseed();

    test_nonconst_partial_write_widens_slot();
    test_locked_global_skips_mutable_diag();
    test_extract_initial_abi_summary();

    test_v22_callee_saved_stack_slot();
    test_v22_normal_call_passthrough_promotion();
    test_v22_clobbered_and_locked_conflict_diag();
    test_v22_full_6_gpr_arg_binding();

    test_v22b_leave_and_ebp_param_slot_not_exempt();
    test_v22b_esp_normalized_slot_save();
    test_v22b_nonsequential_block_passthrough();

    test_v23_ret_var_and_tailcall_heap_param();
    test_v23_known_caller_param_not_polluted();
    test_v23_extract_ret_var_and_tail_top();

    test_summary_multi_level_alloc_with_null_and_iat();
    test_summary_alloc_with_cdecl_unlock_call();
    test_summary_factory_store_downgrades_general();
    test_summary_factory_ctor_and_escape_downgrade();
    test_summary_ctor_alloc_member_returns_this();
    test_summary_callee_saved_reg_and_funcstack_spill();
    test_summary_this_adjust_tail_thunk();
    test_summary_param_null_and_backward_demand();
    test_summary_recursion_and_unresolved_indirect();
    test_summary_mixed_indirect_call_and_confluence();
    test_post_call_esp_ssa_and_ebp_frame_stdcall();
    test_locked_global_slot_ignores_strided_writes();
    test_transient_store_top_does_not_pollute_written_global_slots();

    if (g_failures > 0) {
        std::fprintf(stderr, "unified_dataflow_guard: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("unified_dataflow_guard: all checks passed\n");
    return 0;
}
