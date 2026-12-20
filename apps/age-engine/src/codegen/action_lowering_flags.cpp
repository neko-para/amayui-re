// Module 03 M1a corrective slice / M1b-2: the single F1 flags-lowering view.
// It calls the single neutral analyze_cfg_flags (flags_plan.h) and projects its
// plan by F1 instruction EA; it does not rewrite flags rules and does not read
// raw bytes. Product generation source (age_engine_gen).
#include "codegen/action_lowering_flags.h"

#include <cstddef>
#include <set>
#include <string>
#include <utility>

#include "codegen/flags_plan.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

namespace {

bool fail_with(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

// The legacy view is defined as the neutral flags plan's materializable mask.
static_assert(kLegacyFlagsLoweringMask == kCfgMaterializableFlags,
              "ActionLoweringFlags mask must equal kCfgMaterializableFlags");

}  // namespace

std::optional<FlagsMask> ActionLoweringFlags::live_after(guest_ea ea) const {
    const auto it = live_after_by_ea.find(ea);
    if (it == live_after_by_ea.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool ActionLoweringFlags::compatible_with(const PolicySnapshot& policy) const {
    return policy.id != PolicyId::None &&
           policy.tracked_flags == tracked &&
           tracked == kLegacyFlagsLoweringMask;
}

bool build_action_lowering_flags(const FunctionAnalysis& machine,
                                 ActionLoweringFlags* out, std::string* error) {
    if (out == nullptr) {
        return fail_with(error, "null ActionLoweringFlags output");
    }
    const Cfg& cfg = machine.cfg;
    if (cfg.insns.empty() ||
        cfg.insns.size() != machine.insns.size()) {
        return fail_with(error,
                         "Machine cfg.insns is empty or differs from insns size");
    }
    std::set<guest_ea> seen_eas;
    for (std::size_t i = 0; i < cfg.insns.size(); ++i) {
        const guest_ea ea = cfg.insns[i].insn.ea;
        if (ea != machine.insns[i].insn.ea) {
            return fail_with(
                error,
                "Machine cfg.insns and validated insns disagree on EA");
        }
        if (!seen_eas.insert(ea).second) {
            return fail_with(error, "Machine cfg.insns has a duplicate EA");
        }
    }
    const CfgFlagsPlan plan = analyze_cfg_flags(cfg);
    if (plan.live_after.size() != cfg.insns.size()) {
        return fail_with(error, "flags plan size differs from cfg.insns");
    }
    ActionLoweringFlags view;
    view.function_ea = machine.function_ea;
    view.tracked = kLegacyFlagsLoweringMask;
    view.entry_live = plan.entry_live;
    view.materialized = plan.materialized;
    for (std::size_t i = 0; i < cfg.insns.size(); ++i) {
        view.live_after_by_ea.emplace(cfg.insns[i].insn.ea, plan.live_after[i]);
    }
    *out = std::move(view);
    return true;
}

}  // namespace age::engine::codegen
