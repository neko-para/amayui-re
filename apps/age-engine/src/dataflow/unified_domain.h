// Unified Constraint Dataflow (v2.1) - Core abstract domain primitives.
//
// Defines the 4 primitives specified in
// docs/05-redesign/2026-12-30-unified-constraint-dataflow/design.md:
//   1. RegionId / RegionStorage (with monotone has_partial_write & strided_writes)
//   2. OffsetExpr (finite-height congruence lattice) & AccessOffset (query offset)
//   3. AbstractValue (bounded ConstVal / Scalar / PtrSet / FnPtr / Union / Top)
//      & Demand (monotone backward demand lattice)
//   4. AbiSummary (aligned with emit::RegArgMask, abi::CleanupOwner, abi::ReturnKind)
//
// Zero special cases, zero pattern matching, fully deterministic ordering.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "analysis/ir.h"
#include "emit/codegen_ir_data.h"

namespace age::engine::dataflow::unified {

namespace emit = age::engine::codegen::emit;
using age::engine::codegen::Gpr32;

// Default domain bounds (design.md §1.3 / §3.3).
inline constexpr std::size_t kMaxConstVals = 64;
inline constexpr std::size_t kMaxPtrSetSize = 8;
inline constexpr std::size_t kMaxFnTargets = 2048;
inline constexpr u32 kMaxStackArgBytes = 1024;

struct SolverConfig {
    std::size_t max_const_vals = kMaxConstVals;
    std::size_t max_ptr_set = kMaxPtrSetSize;
    std::size_t max_fn_targets = kMaxFnTargets;
    u32 max_stack_arg_bytes = kMaxStackArgBytes;
    std::size_t max_worklist_iters = 500000;
    std::size_t max_pass2_rounds = 16;
    std::size_t max_bounded_range_expand = 16384;
    std::size_t max_summary_consts = 16;
    bool enable_return_summaries = true;
    bool ignore_unbounded_for_pe_data = false;
};

// ---------------------------------------------------------------------------
// Overflow-safe arithmetic helpers for congruence offsets.
// ---------------------------------------------------------------------------

// Euclidean non-negative modulo: returns value in [0, s). Safe for INT64_MIN.
std::uint64_t emod(std::int64_t x, std::uint64_t s) noexcept;

// Exact |a - b| computed via unsigned subtraction (no signed int64_t overflow).
std::uint64_t abs_diff_i64(std::int64_t a, std::int64_t b) noexcept;

// Two's-complement 64-bit addition without signed overflow UB.
std::int64_t add_i64_wrap(std::int64_t a, std::int64_t b) noexcept;

// Unsigned 64-bit GCD.
std::uint64_t gcd_u64(std::uint64_t a, std::uint64_t b) noexcept;

// ---------------------------------------------------------------------------
// 1. OffsetExpr (value-lattice congruence offset, height <= 66).
//    BottomOffset < Const(c) < Congruent(rem, s >= 2, 0 <= rem < s) < Any
// ---------------------------------------------------------------------------

enum class OffsetKind : u8 {
    BottomOffset = 0,
    Const,
    Congruent,
    Any,
};

struct OffsetExpr {
    OffsetKind kind = OffsetKind::BottomOffset;
    std::int64_t c = 0;      // valid when Const
    std::uint64_t rem = 0;   // valid when Congruent: 0 <= rem < s
    std::uint64_t s = 0;     // valid when Congruent: s >= 2

    static constexpr OffsetExpr make_bottom() noexcept { return {}; }
    static constexpr OffsetExpr make_const(std::int64_t val) noexcept {
        OffsetExpr o;
        o.kind = OffsetKind::Const;
        o.c = val;
        return o;
    }
    static OffsetExpr make_congruent(std::int64_t sample, std::uint64_t stride) noexcept {
        if (stride == 0) return make_const(sample);
        if (stride == 1) return make_any();
        OffsetExpr o;
        o.kind = OffsetKind::Congruent;
        o.rem = emod(sample, stride);
        o.s = stride;
        return o;
    }
    static constexpr OffsetExpr make_any() noexcept {
        OffsetExpr o;
        o.kind = OffsetKind::Any;
        return o;
    }

    friend constexpr bool operator==(const OffsetExpr&, const OffsetExpr&) = default;
};

OffsetExpr join_offset(const OffsetExpr& a, const OffsetExpr& b) noexcept;
OffsetExpr add_offset(const OffsetExpr& a, const OffsetExpr& b) noexcept;
bool leq_offset(const OffsetExpr& a, const OffsetExpr& b) noexcept;
std::string format_offset(const OffsetExpr& o);

// ---------------------------------------------------------------------------
// 2. AccessOffset (query-phase memory operand offset).
//    Const(c) | StridedRange(base_c, s >= 1, has_max, max_c) |
//    Congruent(rem, s >= 2) | Any
// ---------------------------------------------------------------------------

enum class AccessOffsetKind : u8 {
    Const = 0,
    StridedRange,
    Congruent,
    Any,
};

struct AccessOffset {
    AccessOffsetKind kind = AccessOffsetKind::Any;
    std::int64_t base_c = 0;  // Const: c; StridedRange: base_c
    std::uint64_t rem = 0;    // Congruent: 0 <= rem < s
    std::uint64_t s = 1;      // StridedRange: s >= 1; Congruent: s >= 2
    bool has_max = false;     // StridedRange: true if bounded above
    std::int64_t max_c = 0;   // StridedRange: inclusive upper bound when has_max

    static constexpr AccessOffset make_const(std::int64_t c) noexcept {
        AccessOffset o;
        o.kind = AccessOffsetKind::Const;
        o.base_c = c;
        o.s = 1;
        return o;
    }
    static constexpr AccessOffset make_strided_range(std::int64_t base,
                                                     std::uint64_t stride,
                                                     bool bounded,
                                                     std::int64_t max_val = 0) noexcept {
        AccessOffset o;
        o.kind = AccessOffsetKind::StridedRange;
        o.base_c = base;
        o.s = (stride == 0) ? 1 : stride;
        o.has_max = bounded;
        o.max_c = max_val;
        return o;
    }
    static AccessOffset make_congruent(std::int64_t sample, std::uint64_t stride) noexcept {
        if (stride == 0) return make_const(sample);
        if (stride == 1) return make_any();
        AccessOffset o;
        o.kind = AccessOffsetKind::Congruent;
        o.rem = emod(sample, stride);
        o.s = stride;
        return o;
    }
    static constexpr AccessOffset make_any() noexcept {
        AccessOffset o;
        o.kind = AccessOffsetKind::Any;
        return o;
    }

    friend constexpr bool operator==(const AccessOffset&, const AccessOffset&) = default;
};

// Returns std::nullopt when base_off == BottomOffset.
std::optional<AccessOffset> add_access_offset(const OffsetExpr& base_off,
                                              const AccessOffset& acc_off) noexcept;

// Symmetric intersection predicate between two AccessOffset values.
bool matches(const AccessOffset& a, const AccessOffset& b) noexcept;

std::string format_access_offset(const AccessOffset& o);

// ---------------------------------------------------------------------------
// 3. RegionId (total order: GlobalData < FuncStack(ea) < HeapOrParam(site_id)).
// ---------------------------------------------------------------------------

enum class RegionKind : u8 {
    GlobalData = 0,
    FuncStack = 1,
    HeapOrParam = 2,
};

struct RegionId {
    RegionKind kind = RegionKind::GlobalData;
    std::uint64_t id = 0;

    static constexpr RegionId global_data() noexcept {
        return {RegionKind::GlobalData, 0};
    }
    static constexpr RegionId func_stack(guest_ea func_ea) noexcept {
        return {RegionKind::FuncStack, func_ea};
    }
    static constexpr RegionId heap_or_param(std::uint64_t site_id) noexcept {
        return {RegionKind::HeapOrParam, site_id};
    }

    friend constexpr auto operator<=>(const RegionId&, const RegionId&) = default;
    friend constexpr bool operator==(const RegionId&, const RegionId&) = default;
};

const char* region_kind_name(RegionKind kind) noexcept;
std::string format_region(const RegionId& r);

// ---------------------------------------------------------------------------
// 4. RegArgMask interop & AbiSummary (aligned with emit:: / abi::).
// ---------------------------------------------------------------------------

emit::RegArgMask reg_arg_bit(Gpr32 gpr) noexcept;
std::optional<Gpr32> gpr32_from_reg_arg_bit(emit::RegArgMask bit) noexcept;
std::string format_reg_mask_hex(emit::RegArgMask mask);

enum class StackArgKind : u8 {
    Unset = 0,
    Known,
    Unknown,
};

struct StackArgBytes {
    StackArgKind kind = StackArgKind::Unset;
    u32 bytes = 0;

    static constexpr StackArgBytes unset() noexcept { return {}; }
    static constexpr StackArgBytes known(u32 b) noexcept {
        return {StackArgKind::Known, b};
    }
    static constexpr StackArgBytes unknown() noexcept {
        return {StackArgKind::Unknown, 0};
    }

    friend constexpr bool operator==(const StackArgBytes&, const StackArgBytes&) = default;
};

// Explicit byte <-> 4-byte slot conversions.
u8 stack_arg_bytes_to_slots(const StackArgBytes& sab) noexcept;
u32 stack_slots_to_bytes(u8 slots) noexcept;

enum class RetBytesKind : u8 {
    Unset = 0,
    Known,
    Conflict,
};

struct RetBytesLat {
    RetBytesKind kind = RetBytesKind::Unset;
    u16 bytes = 0;

    static constexpr RetBytesLat unset() noexcept { return {}; }
    static constexpr RetBytesLat known(u16 b) noexcept { return {RetBytesKind::Known, b}; }
    static constexpr RetBytesLat conflict() noexcept { return {RetBytesKind::Conflict, 0}; }

    friend constexpr bool operator==(const RetBytesLat&, const RetBytesLat&) = default;
};

enum class CleanupLat : u8 {
    Unset = 0,
    Caller,
    Callee,
    Conflict,
};

enum class ReturnKindLat : u8 {
    Unset = 0,
    Void,
    U32,
    U64,
    Double,
    Conflict,
};

enum class NoReturnLat : u8 {
    Unset = 0,
    Returns,
    NoReturn,
    Conflict,
};

abi::CleanupOwner to_abi_cleanup(CleanupLat c) noexcept;
CleanupLat from_abi_cleanup(abi::CleanupOwner c) noexcept;
const char* cleanup_lat_name(CleanupLat c) noexcept;

abi::ReturnKind to_abi_return_kind(ReturnKindLat rk) noexcept;
ReturnKindLat from_abi_return_kind(abi::ReturnKind rk) noexcept;
const char* return_kind_lat_name(ReturnKindLat rk) noexcept;

const char* noreturn_lat_name(NoReturnLat nr) noexcept;

// Per-field lock flags for AbiSummary.
struct AbiLocks {
    bool reg_arg_mask = false;
    bool stack_arg_bytes = false;
    bool ret_bytes = false;
    bool cleanup = false;
    bool return_kind = false;
    bool noreturn = false;

    constexpr bool any() const noexcept {
        return reg_arg_mask || stack_arg_bytes || ret_bytes || cleanup ||
               return_kind || noreturn;
    }
    friend constexpr bool operator==(const AbiLocks&, const AbiLocks&) = default;
};

struct AbiSummary {
    emit::RegArgMask reg_arg_mask = emit::RegArgMask::None;
    StackArgBytes stack_arg_bytes;
    RetBytesLat ret_bytes;
    CleanupLat cleanup = CleanupLat::Unset;
    ReturnKindLat return_kind = ReturnKindLat::Unset;
    NoReturnLat noreturn = NoReturnLat::Unset;
    AbiLocks locks;

    bool has_conflict() const noexcept {
        return ret_bytes.kind == RetBytesKind::Conflict ||
               cleanup == CleanupLat::Conflict ||
               return_kind == ReturnKindLat::Conflict ||
               noreturn == NoReturnLat::Conflict;
    }

    friend bool operator==(const AbiSummary&, const AbiSummary&) = default;
};

struct AbiJoinResult {
    bool changed = false;
    bool locked_conflict = false;
};

// Monotone join: dst = dst ⊔ src (respecting dst.locks; locked fields are
// never overwritten). Returns whether dst changed and whether any locked field
// conflicted with src.
AbiJoinResult join_abi_into(AbiSummary& dst, const AbiSummary& src,
                            u32 max_stack_arg_bytes = kMaxStackArgBytes) noexcept;

AbiSummary join_abi(const AbiSummary& a, const AbiSummary& b,
                    u32 max_stack_arg_bytes = kMaxStackArgBytes) noexcept;

// ---------------------------------------------------------------------------
// 5. AbstractValue (Bottom / ConstVal / Scalar / PtrSet / FnPtr / Union / Top)
// ---------------------------------------------------------------------------

enum class ValueKind : u8 {
    Bottom = 0,
    ConstVal,
    Scalar,
    PtrSet,
    FnPtr,
    Union,
    Top,
};

struct AbstractValue {
    bool is_top = false;
    bool ptrset_overflow = false;
    bool targets_overflow = false;

    // Component 1: scalar_or_const (has_scalar absorbs consts).
    bool has_scalar = false;
    std::set<u32> consts;  // non-empty iff !has_scalar && ConstVal component active

    // Component 2: ptr_set.
    std::map<RegionId, OffsetExpr> ptrs;

    // Component 3: fn_ptr.
    std::set<guest_ea> fn_targets;
    AbiSummary fn_abi;

    static AbstractValue make_bottom() noexcept { return {}; }
    static AbstractValue make_scalar() noexcept {
        AbstractValue v;
        v.has_scalar = true;
        return v;
    }
    static AbstractValue make_const(u32 val) {
        AbstractValue v;
        v.consts.insert(val);
        return v;
    }
    static AbstractValue make_consts(std::set<u32> vals,
                                     std::size_t max_consts = kMaxConstVals) {
        if (vals.empty()) return make_bottom();
        if (vals.size() > max_consts) return make_scalar();
        AbstractValue v;
        v.consts = std::move(vals);
        return v;
    }
    static AbstractValue make_ptr(RegionId region, OffsetExpr off) {
        if (off.kind == OffsetKind::BottomOffset) return make_bottom();
        AbstractValue v;
        v.ptrs.emplace(region, off);
        return v;
    }
    static AbstractValue make_fn_ptr(std::set<guest_ea> targets,
                                     AbiSummary abi = {},
                                     std::size_t max_targets = kMaxFnTargets) {
        if (targets.empty()) return make_bottom();
        if (targets.size() > max_targets) {
            AbstractValue t = make_top();
            t.targets_overflow = true;
            return t;
        }
        AbstractValue v;
        v.fn_targets = std::move(targets);
        v.fn_abi = std::move(abi);
        return v;
    }
    static AbstractValue make_top() noexcept {
        AbstractValue v;
        v.is_top = true;
        return v;
    }

    bool has_const() const noexcept { return !is_top && !has_scalar && !consts.empty(); }
    bool has_ptr() const noexcept { return !is_top && !ptrs.empty(); }
    bool has_fn() const noexcept { return !is_top && !fn_targets.empty(); }
    bool has_ptr_or_fn() const noexcept { return has_ptr() || has_fn(); }
    bool is_bottom() const noexcept {
        return !is_top && !has_scalar && consts.empty() && ptrs.empty() && fn_targets.empty();
    }

    ValueKind kind() const noexcept;

    friend bool operator==(const AbstractValue&, const AbstractValue&) = default;
};

AbstractValue join_value(const AbstractValue& a, const AbstractValue& b,
                         const SolverConfig& cfg = {});

// Monotone join into dst; returns true if dst changed.
bool join_value_into(AbstractValue& dst, const AbstractValue& src,
                     const SolverConfig& cfg = {});

AbstractValue apply_offset(const AbstractValue& base, const OffsetExpr& off,
                           const SolverConfig& cfg = {});

// Dual-register scale==1 LEA: lea dst, [r1 + r2 + disp].
AbstractValue apply_offset_dual(const AbstractValue& r1, const AbstractValue& r2,
                                std::int64_t disp, const SolverConfig& cfg = {});

std::string format_value(const AbstractValue& v);

// ---------------------------------------------------------------------------
// 6. Demand (backward demand lattice) & zero-pollution promotion.
// ---------------------------------------------------------------------------

enum class DemandKind : u8 {
    None = 0,
    UsedAsPtr,
    UsedAsFnPtr,
    Both,
};

struct Demand {
    bool as_ptr = false;
    bool as_fn_ptr = false;
    AbiSummary abi_req;

    static Demand none() noexcept { return {}; }
    static Demand used_as_ptr() noexcept {
        Demand d;
        d.as_ptr = true;
        return d;
    }
    static Demand used_as_fn_ptr(AbiSummary req = {}) {
        Demand d;
        d.as_fn_ptr = true;
        d.abi_req = std::move(req);
        return d;
    }

    DemandKind kind() const noexcept {
        if (as_ptr && as_fn_ptr) return DemandKind::Both;
        if (as_ptr) return DemandKind::UsedAsPtr;
        if (as_fn_ptr) return DemandKind::UsedAsFnPtr;
        return DemandKind::None;
    }

    friend bool operator==(const Demand&, const Demand&) = default;
};

bool join_demand_into(Demand& dst, const Demand& src,
                      u32 max_stack_arg_bytes = kMaxStackArgBytes) noexcept;

// Abstract PE memory / code entry oracle (decouples solver from PeImage).
class GlobalMemoryOracle {
public:
    virtual ~GlobalMemoryOracle() = default;
    virtual bool is_readonly(guest_ea addr) const = 0;
    virtual std::optional<u32> read_u32(guest_ea addr) const = 0;
    virtual std::optional<u16> read_u16(guest_ea addr) const = 0;
    virtual std::optional<u8> read_u8(guest_ea addr) const = 0;
    virtual bool in_pe_data_range(guest_ea addr) const = 0;
    virtual bool in_code_entries(guest_ea addr) const = 0;
};

using FunctionAbiLookup = std::function<AbiSummary(guest_ea)>;

// Zero-pollution demand-driven promotion:
//   - UsedAsFnPtr: promotes ConstVal v with in_code_entries(v) into FnPtr
//   - UsedAsPtr:   promotes ConstVal v with in_pe_data_range(v) into GlobalData PtrSet
//   - Never turns Scalar/PtrSet into FnPtr or Scalar/FnPtr into PtrSet.
AbstractValue promote_value_by_demand(const AbstractValue& val,
                                      const Demand& dem,
                                      const GlobalMemoryOracle& oracle,
                                      const FunctionAbiLookup& abi_lookup,
                                      const SolverConfig& cfg = {});

// ---------------------------------------------------------------------------
// 7. RegionStorage (fields + strided_writes + order-independent partial write)
// ---------------------------------------------------------------------------

struct FieldSlot {
    AbstractValue val;
    Demand dem;
    bool has_partial_write = false;
    bool locked = false;
    u8 width = 4;  // representative width (4 for aligned tracked slot)
    std::set<std::string> sources;
};

struct StridedWriteEntry {
    AccessOffset acc_off;
    AbstractValue val;
    u8 width = 4;
    std::vector<u32> source_vars;
    std::set<std::string> sources;
};

struct RegionStorage {
    std::map<std::int64_t, FieldSlot> fields;
    std::vector<StridedWriteEntry> strided_writes;
    u64 size_hint = 0;  // max(c + width) over observed Const(c >= 0) accesses
};

// Effective value of a field slot respecting the order-independent
// has_partial_write confluence invariant.
AbstractValue effective_slot_value(const FieldSlot& slot,
                                   const SolverConfig& cfg = {});

// Mark all 4-byte aligned slots overlapping [off, off + width) with
// has_partial_write = true, joining Scalar and widening PtrSet/FnPtr to Top.
// Returns vector of slot offsets that changed.
std::vector<std::int64_t> mark_partial_write_overlapping(
    RegionStorage& rs, std::int64_t off, u8 width,
    const SolverConfig& cfg = {});

// Record size_hint update for Const(c >= 0) access.
void update_size_hint(RegionStorage& rs, std::int64_t c, u8 width) noexcept;

// ---------------------------------------------------------------------------
// 8. Parameterized ReturnSummary lattice (Phase 1.5, context-sensitive heap).
//    Unset < ConstOnly(C, |C| >= 1) < {Param(src, off, C), FreshAlloc(C)} < General
// ---------------------------------------------------------------------------

inline constexpr std::size_t kMaxSummaryConsts = 16;

enum class ParamSourceKind : u8 {
    Reg = 0,
    StackArg,
};

struct ParamSource {
    ParamSourceKind kind = ParamSourceKind::Reg;
    Gpr32 gpr = Gpr32::Eax;
    std::int64_t stack_off = 0;

    static constexpr ParamSource make_reg(Gpr32 r) noexcept {
        return {ParamSourceKind::Reg, r, 0};
    }
    static constexpr ParamSource make_stack_arg(std::int64_t off) noexcept {
        return {ParamSourceKind::StackArg, Gpr32::Eax, off};
    }

    friend constexpr bool operator==(const ParamSource&, const ParamSource&) = default;
    friend constexpr auto operator<=>(const ParamSource&, const ParamSource&) = default;
};

enum class ReturnSummaryKind : u8 {
    Unset = 0,
    ConstOnly,
    Param,
    FreshAlloc,
    General,
};

struct ReturnSummary {
    ReturnSummaryKind kind = ReturnSummaryKind::Unset;
    ParamSource param_src;
    std::int64_t param_offset = 0;
    std::set<u32> consts;

    static ReturnSummary make_unset() noexcept { return {}; }
    static ReturnSummary make_const_only(std::set<u32> c,
                                         std::size_t max_consts = kMaxSummaryConsts) {
        if (c.empty()) return make_unset();
        if (c.size() > max_consts) return make_general();
        ReturnSummary s;
        s.kind = ReturnSummaryKind::ConstOnly;
        s.consts = std::move(c);
        return s;
    }
    static ReturnSummary make_param(ParamSource src, std::int64_t off = 0,
                                    std::set<u32> c = {},
                                    std::size_t max_consts = kMaxSummaryConsts) {
        if (c.size() > max_consts) return make_general();
        ReturnSummary s;
        s.kind = ReturnSummaryKind::Param;
        s.param_src = src;
        s.param_offset = off;
        s.consts = std::move(c);
        return s;
    }
    static ReturnSummary make_fresh_alloc(std::set<u32> c = {},
                                          std::size_t max_consts = kMaxSummaryConsts) {
        if (c.size() > max_consts) return make_general();
        ReturnSummary s;
        s.kind = ReturnSummaryKind::FreshAlloc;
        s.consts = std::move(c);
        return s;
    }
    static ReturnSummary make_general() noexcept {
        ReturnSummary s;
        s.kind = ReturnSummaryKind::General;
        return s;
    }

    friend bool operator==(const ReturnSummary&, const ReturnSummary&) = default;
};

ReturnSummary join_summary(const ReturnSummary& a, const ReturnSummary& b,
                           std::size_t max_summary_consts = kMaxSummaryConsts);
bool join_summary_into(ReturnSummary& dst, const ReturnSummary& src,
                       std::size_t max_summary_consts = kMaxSummaryConsts);
ReturnSummary shift_summary(const ReturnSummary& s, std::int64_t delta,
                            std::size_t max_summary_consts = kMaxSummaryConsts);
std::string format_return_summary(const ReturnSummary& s);

}  // namespace age::engine::dataflow::unified
