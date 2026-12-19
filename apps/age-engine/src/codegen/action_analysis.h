// Module 03 M1a Action-plane analyses (design-03-m1a-action-ir §5.5).
//
// ActionFlagsLiveness (conservative backward liveness over ActionProgram),
// ActionAvailability (projection of the single FunctionAnalysis definedness
// facts; never recomputed) and ActionEffectFacts (conservative effect/alias/
// barrier facts). They are published by A1.ActionAnalyses through the real
// PassManager. M1a has no P5/P7 consumer and P7 never runs analyses.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

#include "abi/abi_model.h"
#include "codegen/action_ir.h"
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
    // live_after_by_node[NodeId.value - 1] = flags still needed after the node.
    std::vector<FlagsMask> live_after_by_node;
    std::vector<BlockLive> blocks;
    FlagsMask entry_live = 0;
    FlagsMask materialized = 0;
    bool has_unknown_barrier = false;

    FlagsMask live_after(action::NodeId id) const;
    BlockLive block_live(action::BlockId id) const;
};

enum class AvailabilityStatus : u8 {
    FactsProjected,
    UnknownProvenance,
    NoTrackedInputs,
};

// Action-level view copied from the single F1 insn_definedness fact of the
// node's source EA. No dataflow is recomputed and no entry ABI allowance is
// applied.
struct NodeAvailability {
    action::NodeId node;
    std::optional<SourceRef> source;
    std::optional<std::size_t> fact_index;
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

struct ActionAvailabilityFacts {
    guest_ea function_ea = 0;
    abi::RegSet function_entry_live_in;
    bool entry_abi_allowance_applied = false;  // M1a never applies it
    std::vector<NodeAvailability> nodes;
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

ActionFlagsLiveness compute_action_flags_liveness(
    const action::ActionProgram& program, FlagsMask tracked_flags);
ActionAvailabilityFacts compute_action_availability(
    const FunctionAnalysis& analysis, const action::ActionProgram& program,
    const PolicySnapshot& policy);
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
