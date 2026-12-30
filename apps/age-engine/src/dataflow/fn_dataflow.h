// Stage 2: Single-function CFG bidirectional type-dataflow analysis.
//
// Operates directly on a decoded codegen::Cfg (from build_cfg) and uses the
// Stage 1 type lattice (Type, join_types, apply_arithmetic, clear_if_unlocked).
// Zero pattern matching, zero C++ vtable/COM heuristics: only structural
// forward transfer over reachable blocks + simple monotone backward constraint
// propagation from indirect call sites back through loads/copies to entry regs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "age/contracts/types.h"
#include "analysis/cfg.h"
#include "dataflow/type_lattice.h"

namespace age::engine::dataflow {

using RegState = std::array<Type, 8>;  // indexed by Gpr32 (Eax..Edi)

struct IndirectCallSite {
    guest_ea call_ea = 0;
    Type target_type;
    std::int8_t base_reg = -1;       // Gpr32 index if call [base+disp] or via mov reg, [base+disp]
    std::int32_t base_offset = 0;    // displacement used at the load/call
    std::vector<DataflowWarning> warnings;
};

struct FnDataflowInput {
    const codegen::Cfg* cfg = nullptr;
    RegState entry_reg_types{};
    const std::set<guest_ea>* known_entries = nullptr;
    std::function<std::optional<u32>(guest_ea)> read_u32_at_va;
    guest_ea func_ea = 0;
    TypeId initial_record_id = 1;
    std::size_t max_iterations = 64;

    FnDataflowInput() {
        for (Type& t : entry_reg_types) {
            t = Type::make_bottom();
        }
    }
};

struct FnDataflowResult {
    // Register state after each instruction EA (eax..edi).
    std::map<guest_ea, RegState> insn_states;
    // Entry register types after forward + backward constraint propagation.
    RegState inferred_entry_regs{};
    // Inferred record fields: (record_id, offset) -> Type.
    std::map<std::pair<TypeId, std::int32_t>, Type> record_fields;
    // Indirect call sites observed in reachable blocks.
    std::vector<IndirectCallSite> indirect_calls;
    // Warnings emitted during forward/backward analysis.
    std::vector<DataflowWarning> warnings;
    // Optional map from imm32 data-table VA to allocated TypeId.
    std::map<guest_ea, TypeId> data_table_types;
    bool converged = true;
};

// Runs forward worklist type-dataflow + monotone backward constraint pass over
// the reachable basic blocks of input.cfg.
FnDataflowResult analyze_function_dataflow(const FnDataflowInput& input);

}  // namespace age::engine::dataflow
