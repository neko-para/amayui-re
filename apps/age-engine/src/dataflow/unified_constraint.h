// Unified Constraint Dataflow (v2.1) - Constraint IR and program builder.
//
// Exactly 6 mechanical constraints (design.md §1.4):
//   1. Flow(dst, src)
//   2. Load(dst, base, off, width)
//   3. Store(base, off, src, width)
//   4. Offset(dst, base, off, opt_base2)
//   5. Call(site, target, arg_map, ret_val, is_tail)
//   6. Arith(dst, lhs, rhs, op)
#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "dataflow/unified_domain.h"

namespace age::engine::dataflow::unified {

using VarId = u32;
inline constexpr VarId kInvalidVar = std::numeric_limits<VarId>::max();

enum class ConstraintKind : u8 {
    Flow = 0,
    Load,
    Store,
    Offset,
    Call,
    Arith,
};

enum class ArithOp : u8 {
    Add = 0,
    Sub,
    Mul,
    Div,
    And,
    Or,
    Xor,
    Shl,
    Shr,
    Sar,
    Not,
    Neg,
    Other,
};

struct ArgBinding {
    std::optional<Gpr32> reg;      // e.g. Ecx, Edx, Eax
    std::optional<std::int64_t> stack_off;   // e.g. 0, 4, 8 (relative to first stack arg)
    VarId src_var = kInvalidVar;
};

struct Constraint {
    ConstraintKind kind = ConstraintKind::Flow;
    guest_ea func_ea = 0;
    guest_ea ea = 0;

    // Shared variable operands.
    VarId dst = kInvalidVar;
    VarId src = kInvalidVar;       // Flow: src; Store: src; Arith: lhs
    VarId rhs = kInvalidVar;       // Arith: rhs
    VarId base = kInvalidVar;      // Load/Store/Offset: base
    VarId opt_base2 = kInvalidVar; // Offset: optional second reg for scale==1 LEA

    // Offsets & width.
    OffsetExpr offset_expr;        // Offset: value-lattice offset (or disp for dual-reg)
    AccessOffset access_offset;    // Load/Store: query offset
    u8 width = 4;                  // Load/Store: width in {1, 2, 4, 8}

    // Flow metadata.
    bool is_backedge = false;      // CFG loop back-edge (for strided_ptr_loop diagnostic)

    // Arith metadata.
    ArithOp arith_op = ArithOp::Other;

    // Call metadata.
    VarId target = kInvalidVar;
    std::string target_kind = "unknown";  // reg | abs | mem | ebp | direct | unknown
    std::vector<ArgBinding> arg_map;
    VarId ret_val = kInvalidVar;
    bool is_tail = false;
    // Optional mask of caller-defined (explicitly assigned) registers at call
    // site (for detecting missing_promoted_reg_arg). When unset, caller
    // provides whatever bindings appear in arg_map.
    std::optional<emit::RegArgMask> caller_live_regs;
    // v2.2: 6-bit RegArgMask of entry registers unmodified at this call site
    // (eligible for normal-call passthrough promotion into caller.abi.reg_arg_mask).
    u8 passthrough_reg_mask = 0;
    // v2.2: 6-bit RegArgMask of registers clobbered by a prior unrelated call
    // along some path reaching this call site (diagnostic precision).
    u8 clobbered_reg_mask = 0;
    bool caller_eax_consumed = false;
    bool caller_edx_consumed = false;
    bool caller_st0_consumed = false;
};

struct VarInfo {
    std::string name;
    guest_ea func_ea = 0;
    AbstractValue initial_val;
    Demand initial_dem;
    bool locked = false;
    std::string source = "auto";
};

struct FunctionMeta {
    guest_ea entry_ea = 0;
    VarId ret_var = kInvalidVar;
    std::map<Gpr32, VarId> entry_regs;
    std::map<std::int64_t, VarId> entry_stack_args;
    AbiSummary initial_abi;
};

struct UnifiedProgram {
    std::vector<VarInfo> vars;
    std::vector<Constraint> constraints;
    std::map<guest_ea, FunctionMeta> functions;
    std::map<RegionId, RegionStorage> initial_regions;

    VarId new_var(std::string name = {}, guest_ea func_ea = 0,
                  AbstractValue initial_val = AbstractValue::make_bottom(),
                  bool locked = false, std::string source = "auto");

    void lock_var(VarId v, AbstractValue val, std::string source = "override");

    RegionStorage& ensure_region(const RegionId& r);

    // Pre-seed a locked GlobalData slot (e.g., IAT import entry).
    void lock_global_slot(std::int64_t addr, AbstractValue val,
                          u8 width = 4, std::string source = "override");

    FunctionMeta& add_function(guest_ea entry_ea, AbiSummary initial_abi = {});

    // Constraint builders (6 kinds only).
    void add_flow(guest_ea func_ea, guest_ea ea, VarId dst, VarId src,
                  bool is_backedge = false);

    void add_load(guest_ea func_ea, guest_ea ea, VarId dst, VarId base,
                  AccessOffset off, u8 width = 4);

    void add_store(guest_ea func_ea, guest_ea ea, VarId base, AccessOffset off,
                   VarId src, u8 width = 4);

    void add_offset(guest_ea func_ea, guest_ea ea, VarId dst, VarId base,
                    OffsetExpr off);

    void add_offset_dual(guest_ea func_ea, guest_ea ea, VarId dst, VarId base1,
                         VarId base2, std::int64_t disp);

    void add_call(guest_ea func_ea, guest_ea site_ea, VarId target,
                  std::vector<ArgBinding> arg_map, VarId ret_val,
                  bool is_tail = false, std::string target_kind = "unknown",
                  std::optional<emit::RegArgMask> caller_live_regs = std::nullopt,
                  u8 passthrough_reg_mask = 0, u8 clobbered_reg_mask = 0);

    void add_arith(guest_ea func_ea, guest_ea ea, VarId dst, VarId lhs,
                   VarId rhs, ArithOp op);
};

}  // namespace age::engine::dataflow::unified
