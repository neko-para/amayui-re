// Module 03 M1a-2 Action-plane analyses (design-03-m1a-action-ir §5.5).
//
// These computations consume only the ActionProgram, the single
// FunctionAnalysis facts and the PolicySnapshot. They never call the
// analyzer, decoder, CFG builder, dataflow, call-plan resolver, emitter or
// generator, and never re-decode/re-classify/re-run definedness.
#include "codegen/action_analysis.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "codegen/action_lowering.h"
#include "codegen/action_lowering_inputs.h"

namespace age::engine::codegen {

bool analysis_value_type_matches(AnalysisId id, const std::type_info& type) {
    switch (id) {
        case AnalysisId::ActionFlagsLiveness:
            return type == typeid(std::shared_ptr<const ActionFlagsLiveness>);
        case AnalysisId::ActionAvailability:
            return type == typeid(std::shared_ptr<const ActionAvailabilityFacts>);
        case AnalysisId::ActionEffectFacts:
            return type == typeid(std::shared_ptr<const ActionEffectFacts>);
        case AnalysisId::ActionLoweringFlags:
            return type == typeid(std::shared_ptr<const ActionLoweringFlags>);
        case AnalysisId::ActionLoweringPlan:
            return type == typeid(std::shared_ptr<const ActionLoweringPlan>);
        default:
            return false;
    }
}

std::optional<FlagsMask> ActionFlagsLiveness::live_after(
    action::NodeId id) const {
    const auto it = live_after_by_node.find(id);
    if (it == live_after_by_node.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool validate_a1_action_program(const action::ActionProgram& program,
                                std::string* reason) {
    action::ActionProgramValidation validation;
    if (!action::validate_action_program(program, &validation)) {
        if (reason != nullptr) {
            *reason = validation.code + ": " + validation.reason;
        }
        return false;
    }
    guest_ea duplicate_ea = 0;
    action::NodeId first{};
    action::NodeId second{};
    if (!action::action_sources_unique(program, &duplicate_ea, &first, &second)) {
        if (reason != nullptr) {
            *reason = "duplicate source EA " +
                      std::to_string(duplicate_ea) + " across nodes " +
                      std::to_string(first.value) + " and " +
                      std::to_string(second.value);
        }
        return false;
    }
    return true;
}

BlockLive ActionFlagsLiveness::block_live(action::BlockId id) const {
    if (id.value >= blocks.size()) {
        return BlockLive{};
    }
    return blocks[id.value];
}

namespace {

FlagsMask transfer_backward(const action::ActionNode& node, FlagsMask live_after,
                            FlagsMask tracked) {
    if (node.effects.unknown) {
        return live_after | tracked;  // unknown barrier keeps every flag live
    }
    const FlagsMask read = node.effects.flags_read & tracked;
    const FlagsMask kill =
        (node.effects.flags_written | node.effects.flags_undefined) & tracked;
    return (live_after & ~kill) | read;
}

bool node_has_tracked_inputs(const action::ActionNode& node) {
    if (node.effects.flags_read != 0) {
        return true;
    }
    for (const action::RegEffect& reg : node.effects.regs) {
        if (reg.read) {
            return true;
        }
    }
    for (const action::MemoryRef& mem : node.effects.mems) {
        if (mem.read) {
            return true;
        }
    }
    for (const action::ValueRef& value : node.inputs) {
        if (value.kind == action::ValueKind::GuestGpr ||
            value.kind == action::ValueKind::Memory) {
            return true;
        }
    }
    return false;
}

bool is_fixed_ebp_slot(const action::MemoryRef& mem) {
    return (mem.kind == action::MemoryKind::StackArg ||
            mem.kind == action::MemoryKind::StackLocal) &&
           mem.has_base && mem.base == Gpr32::Ebp && !mem.has_index &&
           mem.segment == SegOverride::None && !mem.is_lea_address;
}

}  // namespace

ActionFlagsLiveness compute_action_flags_liveness(
    const action::ActionProgram& program, FlagsMask tracked_flags) {
    ActionFlagsLiveness result;
    result.tracked = tracked_flags;
    const std::size_t block_count = program.blocks.size();
    result.blocks.assign(block_count, BlockLive{});
    if (block_count == 0) {
        return result;
    }
    // Precondition violation (unvalidated program): return a failure-shaped
    // empty result instead of skipping nodes and publishing a partial map.
    const auto missing_node = [&]() {
        result.live_after_by_node.clear();
        result.blocks.clear();
        result.entry_live = 0;
        result.materialized = 0;
        return result;
    };
    std::vector<FlagsMask> live_in(block_count, 0);
    std::vector<FlagsMask> live_out(block_count, 0);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t b = 0; b < block_count; ++b) {
            FlagsMask out_mask = 0;
            for (const action::BlockId succ : program.blocks[b].successors) {
                if (succ.value < block_count) {
                    out_mask |= live_in[succ.value];
                }
            }
            FlagsMask live = out_mask;
            for (auto it = program.blocks[b].nodes.rbegin();
                 it != program.blocks[b].nodes.rend(); ++it) {
                const action::ActionNode* node =
                    action::action_node_by_id(program, *it);
                if (node == nullptr) {
                    return missing_node();
                }
                live = transfer_backward(*node, live, tracked_flags);
            }
            if (live_out[b] != out_mask || live_in[b] != live) {
                live_out[b] = out_mask;
                live_in[b] = live;
                changed = true;
            }
        }
    }
    for (std::size_t b = 0; b < block_count; ++b) {
        result.blocks[b].live_in = live_in[b];
        result.blocks[b].live_out = live_out[b];
        FlagsMask live = live_out[b];
        for (auto it = program.blocks[b].nodes.rbegin();
             it != program.blocks[b].nodes.rend(); ++it) {
            const action::ActionNode* node =
                action::action_node_by_id(program, *it);
            if (node == nullptr) {
                return missing_node();
            }
            result.live_after_by_node[node->id] = live;
            live = transfer_backward(*node, live, tracked_flags);
        }
    }
    if (program.entry.value < block_count) {
        result.entry_live = live_in[program.entry.value];
    }
    result.materialized = result.entry_live;
    for (const auto& [node_id, mask] : result.live_after_by_node) {
        (void)node_id;
        result.materialized |= mask;
    }
    for (const action::ActionNode& node : program.nodes) {
        if (node.effects.unknown) {
            result.has_unknown_barrier = true;
        }
    }
    return result;
}

const NodeAvailability* ActionAvailabilityFacts::node_for_source(
    guest_ea ea) const {
    const NodeAvailability* found = nullptr;
    for (const NodeAvailability& node : nodes) {
        bool has_source = false;
        for (const SourceRef& candidate : node.sources) {
            if (candidate.ea == ea) {
                has_source = true;
                break;
            }
        }
        if (!has_source) {
            continue;
        }
        if (found != nullptr) {
            return nullptr;  // ambiguous: multiple nodes claim this source EA
        }
        found = &node;
    }
    return found;
}

ActionAvailabilityFacts compute_action_availability(
    const FunctionAnalysis& analysis, const action::ActionProgram& program,
    const PolicySnapshot& policy) {
    return compute_action_availability(analysis, program, policy, nullptr);
}

ActionAvailabilityFacts compute_action_availability(
    const FunctionAnalysis& analysis, const action::ActionProgram& program,
    const PolicySnapshot& policy,
    const FunctionValidationInputs* validation) {
    (void)policy;  // projects provenance only; never re-runs ABI/flags rules
    ActionAvailabilityFacts result;
    result.function_ea = analysis.function_ea;
    result.function_entry_live_in = analysis.facts.entry_live_in;
    result.frame.stack_base_model = analysis.facts.stack_base_model;
    result.frame.frame_unknown = analysis.facts.frame_unknown;
    // M2: copy the already-merged caller ABI/allowance interface. Any missing/
    // mismatched/unmerged input leaves present=false; A1 never fails here and
    // never re-derives the allowlist or scans GuestAbi.params.
    if (validation != nullptr && validation->entry != nullptr &&
        validation->entry->ea == analysis.function_ea &&
        validation->validation.abi == &validation->entry->abi) {
        const abi::FunctionEntry& entry = *validation->entry;
        result.caller_abi.present = true;
        result.caller_abi.entry_ea = entry.ea;
        result.caller_abi.abi_id = entry.abi_id;
        result.caller_abi.table_abi_id = entry.abi.id;
        result.caller_abi.allowed_entry_live_in =
            validation->validation.allowed_entry_live_in;
        if (validation->abi_observation.present) {
            result.caller_abi.register_parameter_regs =
                validation->abi_observation.register_parameter_regs;
            result.caller_abi.this_at_index0_ecx =
                validation->abi_observation.this_at_index0_ecx;
            result.caller_abi.this_unused =
                validation->abi_observation.this_unused;
            result.caller_abi.has_stack_params =
                validation->abi_observation.has_stack_params;
            result.caller_abi.stack_param_count =
                validation->abi_observation.stack_param_count;
        }
    }
    result.caller_abi.entry_abi_allowance_applied =
        result.caller_abi.present;
    result.entry_abi_allowance_applied = result.caller_abi.present;
    std::map<guest_ea, std::vector<std::size_t>> facts_by_ea;
    for (std::size_t i = 0; i < analysis.facts.insn_definedness.size(); ++i) {
        facts_by_ea[analysis.facts.insn_definedness[i].ea].push_back(i);
    }
    result.nodes.reserve(program.nodes.size());
    for (const action::ActionNode& node : program.nodes) {
        NodeAvailability view;
        view.node = node.id;
        view.sources = node.sources;
        const bool tracked = node_has_tracked_inputs(node);
        if (node.sources.size() == 1) {
            view.source = node.sources.front();
            const auto it = facts_by_ea.find(node.sources.front().ea);
            if (it != facts_by_ea.end() && it->second.size() == 1) {
                const std::size_t index = it->second.front();
                const InsnDefinednessFact& fact =
                    analysis.facts.insn_definedness[index];
                view.fact_index = index;
                view.gpr_defined_before = fact.gpr_defined_before;
                view.gpr_clobbered_before = fact.gpr_clobbered_before;
                view.flags_defined_before = fact.flags_defined_before;
                view.flags_read = fact.flags_read;
                view.flags_missing = fact.flags_missing;
                view.gpr_reads = fact.gpr_reads;
                view.local_accesses = fact.local_accesses;
                view.after_restore_uses = fact.after_restore_uses;
                const bool any_fact_use =
                    !fact.gpr_reads.empty() || !fact.local_accesses.empty() ||
                    fact.flags_read != 0 || fact.flags_missing != 0 ||
                    !fact.after_restore_uses.empty();
                view.status = any_fact_use ? AvailabilityStatus::FactsProjected
                                           : AvailabilityStatus::NoTrackedInputs;
                result.nodes.push_back(std::move(view));
                continue;
            }
        }
        view.status = tracked ? AvailabilityStatus::UnknownProvenance
                              : AvailabilityStatus::NoTrackedInputs;
        result.nodes.push_back(std::move(view));
    }
    return result;
}

ActionEffectFacts compute_action_effect_facts(
    const action::ActionProgram& program, const PolicySnapshot& policy) {
    (void)policy;
    ActionEffectFacts result;
    result.nodes.reserve(program.nodes.size());
    for (const action::ActionNode& node : program.nodes) {
        NodeEffectFacts facts;
        facts.node = node.id;
        const bool control = node.kind == action::ActionKind::Branch ||
                             node.kind == action::ActionKind::Jump ||
                             node.kind == action::ActionKind::Return ||
                             node.kind == action::ActionKind::CallSite ||
                             node.kind == action::ActionKind::AbiCall;
        facts.has_control_effect = control;
        facts.unknown = node.effects.unknown;
        facts.may_throw = node.effects.may_throw;
        facts.barrier = node.effects.unknown ||
                        node.kind == action::ActionKind::Opaque ||
                        node.kind == action::ActionKind::CallSite ||
                        node.effects.is_call;
        const bool no_effects =
            node.effects.regs.empty() && node.effects.mems.empty() &&
            node.effects.flags_read == 0 && node.effects.flags_written == 0 &&
            node.effects.flags_undefined == 0 &&
            !node.effects.stack.has_value() && !node.effects.is_call;
        if (node.kind == action::ActionKind::Nop && !node.effects.unknown &&
            no_effects && !control) {
            facts.no_effect_proof = true;
            facts.has_side_effect = false;
        } else {
            facts.has_side_effect = true;
        }
        for (const action::MemoryRef& mem : node.effects.mems) {
            NodeMemoryEffect effect;
            effect.kind = mem.kind;
            effect.read = mem.read;
            effect.write = mem.write;
            effect.may_alias_unknown = mem.may_alias_unknown;
            facts.mems.push_back(effect);
        }
        result.nodes.push_back(std::move(facts));
    }
    return result;
}

bool may_alias(const action::MemoryRef& a, const action::MemoryRef& b) {
    if (a.may_alias_unknown || b.may_alias_unknown) {
        return true;
    }
    if (!is_fixed_ebp_slot(a) || !is_fixed_ebp_slot(b)) {
        return true;
    }
    if (a.width_bits == 0 || b.width_bits == 0 ||
        a.width_bits % 8 != 0 || b.width_bits % 8 != 0 ||
        a.address_width_bits != 32 || b.address_width_bits != 32) {
        return true;
    }
    const std::int64_t a_begin = a.disp;
    const std::int64_t a_end = a_begin + a.width_bits / 8;
    const std::int64_t b_begin = b.disp;
    const std::int64_t b_end = b_begin + b.width_bits / 8;
    return !(a_end <= b_begin || b_end <= a_begin);
}

PassManifest a1_action_analyses_manifest() {
    PassManifest manifest;
    manifest.id = kPassA1ActionAnalyses;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Analysis;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.barrier = BarrierId::None;
    manifest.coverage.barrier = BarrierId::None;
    manifest.reads_ir = {IrKind::Machine, IrKind::Action};
    manifest.writes_ir.clear();
    manifest.reads_analysis.clear();
    manifest.produces_analysis = {AnalysisId::ActionFlagsLiveness,
                                  AnalysisId::ActionAvailability,
                                  AnalysisId::ActionEffectFacts,
                                  AnalysisId::ActionLoweringFlags};
    RequirementRef policy_requirement;
    policy_requirement.kind = InputKind::Policy;
    policy_requirement.unit = UnitId{UnitKind::Policy, 0,
                                     static_cast<u64>(PolicyId::M1aDefault)};
    // M2 (D-M2-3): optional ValidationInputs lets A1-only fixtures keep
    // running and keeps the M1a stamp when no validation input is present.
    RequirementRef validation_requirement;
    validation_requirement.kind = InputKind::ValidationInputs;
    validation_requirement.optional = true;
    manifest.requirements = {policy_requirement, validation_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest A1ActionAnalysesPass::manifest() const {
    return a1_action_analyses_manifest();
}

PassResult A1ActionAnalysesPass::run(const PassView& view) {
    PassResult result;
    const auto fail = [&](const char* code, std::string reason) {
        result.ok = false;
        result.changed = false;
        PassDiagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.form = "a1_analysis";
        diagnostic.reason = std::move(reason);
        diagnostic.pass = std::string(kPassA1ActionAnalyses);
        result.diagnostics.push_back(std::move(diagnostic));
        return result;
    };
    const FunctionAnalysis* machine = view.machine();
    const action::ActionProgram* action = view.action();
    const PolicySnapshot* policy = view.policy();
    if (machine == nullptr || action == nullptr || policy == nullptr) {
        return fail("a1.input_missing",
                    "A1 requires Machine, Action and Policy snapshots");
    }
    if (action->function_ea != machine->function_ea) {
        return fail("a1.function_mismatch",
                    "ActionProgram and Machine function identity differ");
    }
    // M-3/M-1: validate the ActionProgram (structure + global source-EA
    // uniqueness) before computing or publishing anything; malformed input
    // fails closed and publishes no partial analysis set.
    std::string action_invalid_reason;
    if (!validate_a1_action_program(*action, &action_invalid_reason)) {
        return fail("a1.invalid_action", std::move(action_invalid_reason));
    }
    // Legacy flags-lowering view from the single neutral analyze_cfg_flags
    // (flags_plan.h). No second flags dataflow.
    ActionLoweringFlags lowering_flags;
    std::string lowering_error;
    if (!build_action_lowering_flags(*machine, &lowering_flags,
                                     &lowering_error)) {
        return fail("a1.flags_lowering_failed", std::move(lowering_error));
    }
    ActionFlagsLiveness liveness =
        compute_action_flags_liveness(*action, policy->tracked_flags);
    // M2: ValidationInputs is optional; a missing input leaves present=false.
    // An invalid/unmerged input never fails A1 (P5 owns the entry/validation
    // diagnostics and the fail-closed allowance check).
    const FunctionValidationInputs* validation_inputs =
        view.validation_inputs();
    ActionAvailabilityFacts availability = compute_action_availability(
        *machine, *action, *policy, validation_inputs);
    ActionEffectFacts effects = compute_action_effect_facts(*action, *policy);
    CacheStamp liveness_stamp;
    CacheStamp availability_stamp;
    CacheStamp effects_stamp;
    CacheStamp lowering_stamp;
    std::string error;
    const bool has_availability_stamp =
        validation_inputs == nullptr
            ? make_cache_stamp(view.versions(),
                               {InputKind::Machine, InputKind::Action,
                                InputKind::Policy},
                               &availability_stamp, &error)
            : make_cache_stamp(view.versions(),
                               {InputKind::Machine, InputKind::Action,
                                InputKind::Policy, InputKind::CallerAbi},
                               &availability_stamp, &error);
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Policy},
                          &liveness_stamp, &error) ||
        !has_availability_stamp ||
        !make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Policy},
                          &effects_stamp, &error) ||
        !make_cache_stamp(view.versions(),
                          {InputKind::Machine, InputKind::Policy},
                          &lowering_stamp, &error)) {
        return fail("a1.stamp_missing", std::move(error));
    }
    const UnitId unit{UnitKind::Function, 0, machine->function_ea};
    result.ok = true;
    result.changed = false;

    AnalysisSubmission liveness_submission;
    liveness_submission.id = AnalysisIdentity{AnalysisId::ActionFlagsLiveness, unit};
    liveness_submission.stamp = std::move(liveness_stamp);
    liveness_submission.value =
        std::make_shared<const ActionFlagsLiveness>(std::move(liveness));
    result.published_analyses.push_back(std::move(liveness_submission));

    AnalysisSubmission availability_submission;
    availability_submission.id =
        AnalysisIdentity{AnalysisId::ActionAvailability, unit};
    availability_submission.stamp = std::move(availability_stamp);
    availability_submission.value =
        std::make_shared<const ActionAvailabilityFacts>(std::move(availability));
    result.published_analyses.push_back(std::move(availability_submission));

    AnalysisSubmission effects_submission;
    effects_submission.id = AnalysisIdentity{AnalysisId::ActionEffectFacts, unit};
    effects_submission.stamp = std::move(effects_stamp);
    effects_submission.value =
        std::make_shared<const ActionEffectFacts>(std::move(effects));
    result.published_analyses.push_back(std::move(effects_submission));

    AnalysisSubmission lowering_submission;
    lowering_submission.id =
        AnalysisIdentity{AnalysisId::ActionLoweringFlags, unit};
    lowering_submission.stamp = std::move(lowering_stamp);
    lowering_submission.value = std::make_shared<const ActionLoweringFlags>(
        std::move(lowering_flags));
    result.published_analyses.push_back(std::move(lowering_submission));
    return result;
}

}  // namespace age::engine::codegen
