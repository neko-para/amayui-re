// Module 03 M1a Action-plane analyses (design-03-m1a-action-ir §5.5).
//
// ActionFlagsLiveness (conservative backward liveness over ActionProgram),
// ActionAvailability (projection of the single FunctionAnalysis definedness
// facts; never recomputed) and ActionEffectFacts (conservative effect/alias/
// barrier facts). They are published by A1.ActionAnalyses through the real
// PassManager. Since M2, P5 consumes ActionAvailability (the only consumer);
// P7 never runs analyses.
#pragma once

#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "codegen/action_ir.h"
#include "codegen/action_lowering_flags.h"
#include "codegen/analysis_store.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

struct BlockLive {
    FlagsMask live_in = 0;
    FlagsMask live_out = 0;
    friend bool operator==(const BlockLive&, const BlockLive&) = default;
};

struct ActionFlagsLiveness {
    FlagsMask tracked = 0;
    // Flags still needed after each node, keyed by NodeId (sparse-safe; never
    // indexed by NodeId.value - 1). Missing IDs are absent, not 0.
    std::map<action::NodeId, FlagsMask> live_after_by_node;
    std::vector<BlockLive> blocks;
    FlagsMask entry_live = 0;
    FlagsMask materialized = 0;
    bool has_unknown_barrier = false;

    // Missing/out-of-range NodeId returns nullopt, never a fabricated 0.
    std::optional<FlagsMask> live_after(action::NodeId id) const;
    BlockLive block_live(action::BlockId id) const;
};

enum class AvailabilityStatus : u8 {
    FactsProjected,
    UnknownProvenance,
    NoTrackedInputs,
};

// M2 (design §3.2): caller ABI interface copied from an already-merged
// FunctionValidationInputs. `present`/`entry_abi_allowance_applied` mark that
// the caller ABI/allowance input was supplied and applied; they do not mean
// the allowlist is non-empty (stack-only/empty ABIs still apply). The summary
// fields are exposure only (D-M2-6/M-4): copied from the driver/entry
// CallerAbiObservation, never reinterpreted here, never read by P5.
struct CallerAbiAvailability {
    bool present = false;
    bool entry_abi_allowance_applied = false;
    guest_ea entry_ea = 0;
    AbiId abi_id = abi::kUnknownAbi;
    AbiId table_abi_id = abi::kUnknownAbi;
    abi::RegSet allowed_entry_live_in;
    abi::RegSet register_parameter_regs;  // observation only
    bool this_at_index0_ecx = false;      // observation only
    bool this_unused = false;             // observation only
    bool has_stack_params = false;        // observation only
    u16 stack_param_count = 0;            // observation only
};

// M2 (design §3.2): pure copy of the F1 frameless/stack facts. Exposure only;
// P5 does not read it and M2 does not re-identify frameless functions.
struct FrameAvailability {
    StackBaseModel stack_base_model = StackBaseModel::Unknown;
    bool frame_unknown = true;
};

// Action-level view copied from the single F1 insn_definedness fact of the
// node's source EA. No dataflow is recomputed and no entry ABI allowance is
// applied to the copied definedness/clobber fields.
struct NodeAvailability {
    action::NodeId node;
    // M2 additive: all node sources, for source-EA lookup/fail-closed checks.
    std::vector<SourceRef> sources;
    std::optional<SourceRef> source;  // set iff sources.size() == 1
    std::optional<std::size_t> fact_index;  // absent => no unique projected fact
    AvailabilityStatus status = AvailabilityStatus::UnknownProvenance;
    std::array<u8, 8> gpr_defined_before{};
    std::array<u8, 8> gpr_clobbered_before{};
    FlagsMask flags_defined_before = 0;
    FlagsMask flags_read = 0;
    FlagsMask flags_missing = 0;
    std::vector<GprReadDefinednessFact> gpr_reads;
    std::vector<LocalAccessDefinednessFact> local_accesses;
    std::vector<GprUseAfterRestoreFact> after_restore_uses;
};

struct FunctionValidationInputs;

struct ActionAvailabilityFacts {
    guest_ea function_ea = 0;
    abi::RegSet function_entry_live_in;  // F1 facts copy (unchanged)
    // M1a compat mirror: equals caller_abi.present (M2). It only says the
    // caller ABI/allowance input was supplied/applied, not that it is non-empty.
    bool entry_abi_allowance_applied = false;
    CallerAbiAvailability caller_abi;  // M2 additive
    FrameAvailability frame;           // M2 additive (exposure only; P5 must not read)
    std::vector<NodeAvailability> nodes;

    // M2 lookup: unique node whose sources contain `ea` (nullptr when zero or
    // multiple nodes match). Not a codegen helper; callers must still fail
    // closed on nullptr / sources.size() != 1 / missing source / fact_index.
    const NodeAvailability* node_for_source(guest_ea ea) const;
};

struct NodeMemoryEffect {
    action::MemoryKind kind = action::MemoryKind::Unknown;
    bool read = false;
    bool write = false;
    bool may_alias_unknown = true;
    friend bool operator==(const NodeMemoryEffect&, const NodeMemoryEffect&) = default;
};

struct NodeEffectFacts {
    action::NodeId node;
    bool has_side_effect = true;
    bool no_effect_proof = false;
    bool has_control_effect = false;
    bool may_throw = true;
    bool unknown = false;
    bool barrier = false;
    std::vector<NodeMemoryEffect> mems;
};

struct ActionEffectFacts {
    std::vector<NodeEffectFacts> nodes;
};

// A1 ActionProgram precondition: structural validation plus global source-EA
// uniqueness. A1 calls this before computing/publishing anything; on failure
// *reason is filled and A1 fails closed with a1.invalid_action.
bool validate_a1_action_program(const action::ActionProgram& program,
                                std::string* reason);

// Pure computations; their precondition is a validate_a1_action_program input
// (A1 is the only publisher and performs the validation). A malformed program
// is never partially published.
ActionFlagsLiveness compute_action_flags_liveness(
    const action::ActionProgram& program, FlagsMask tracked_flags);
// M1a 3-argument overload (no caller ABI input) retained for M1a fixtures and
// stamp stability. The 4-argument M2 overload copies the caller ABI/allowance
// input when one is supplied; it never fails on missing/invalid validation
// (present=false instead).
ActionAvailabilityFacts compute_action_availability(
    const FunctionAnalysis& analysis, const action::ActionProgram& program,
    const PolicySnapshot& policy);
ActionAvailabilityFacts compute_action_availability(
    const FunctionAnalysis& analysis, const action::ActionProgram& program,
    const PolicySnapshot& policy,
    const FunctionValidationInputs* validation);
ActionEffectFacts compute_action_effect_facts(
    const action::ActionProgram& program, const PolicySnapshot& policy);

// Conservative memory alias predicate: false only for two fixed EBP-relative
// StackArg/StackLocal slots without an index whose byte intervals do not
// overlap; true for everything else (General/Absolute/FrameIndexed/FrameOther
// /Unknown/indexed/width-unknown).
bool may_alias(const action::MemoryRef& a, const action::MemoryRef& b);

class A1ActionAnalysesPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest a1_action_analyses_manifest();

}  // namespace age::engine::codegen
