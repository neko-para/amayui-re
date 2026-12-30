// Module 03 R2 S1a: canonical FunctionAnalysis -> AbiFacts projection.
#include "analysis/analysis_projection.h"

#include <cstddef>

#include "analysis/validator.h"

namespace age::engine::codegen {

AbiFacts abi_facts_from_analysis(const FunctionAnalysis& analysis) {
    const FunctionFacts& facts = analysis.facts;
    AbiFacts out;
    out.scope = AbiFactsScope::UnifiedFunction;

    out.entry_live_in = facts.entry_live_in;
    out.exit_writes = facts.exit_writes;
    out.normal_returns = facts.normal_returns;
    out.stack_base_model = facts.stack_base_model;
    out.frame_unknown = facts.frame_unknown;
    out.stack_arg_reads = facts.stack_arg_reads;
    out.memory_writes = facts.memory_writes;
    out.memory_reads = facts.memory_reads;
    out.arg_address_taken = facts.arg_address_taken;
    out.saved_restored = facts.saved_restored;
    out.cfg_blocks = facts.cfg_blocks;
    out.branches = facts.branches;
    out.flags_read = facts.flags_read;
    out.flags_written = facts.flags_written;

    out.call_sites = facts.call_sites;
    out.frame_local_aliases = facts.frame_local_aliases;
    out.return_outputs = facts.return_outputs;
    out.stack_slot_uses = facts.stack_slot_uses;
    out.stack_slot_analysis_unknown = facts.stack_slot_analysis_unknown;
    out.eh_region = facts.eh_region;
    // The window identity is owned by FunctionAnalysis; the eh_region mirror
    // in facts must not override it.
    out.eh_region.normal_code_windows = analysis.normal_ranges;
    out.eh_region.excluded_ranges = analysis.excluded_ranges;
    return out;
}

bool analysis_matches_entry(const FunctionAnalysis& analysis,
                            const abi::FunctionEntry& entry) {
    if (analysis.function_ea != entry.ea || analysis.normal_ranges.empty() ||
        analysis.normal_ranges.size() != entry.ranges.size()) {
        return false;
    }
    for (std::size_t i = 0; i < analysis.normal_ranges.size(); ++i) {
        if (analysis.normal_ranges[i].begin != entry.ranges[i].begin ||
            analysis.normal_ranges[i].end != entry.ranges[i].end) {
            return false;
        }
    }
    return true;
}

}  // namespace age::engine::codegen
