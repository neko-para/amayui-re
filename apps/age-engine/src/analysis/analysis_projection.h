// Module 03 R2 S1a: canonical FunctionAnalysis -> AbiFacts projection.
//
// This header is deliberately independent of validator.h (the canonical
// FunctionAnalysis definition). It only forward-declares FunctionAnalysis and
// includes abi_facts.h, so abi_facts.h never includes validator.h and
// validator.h never includes this projection header. Only the projection
// implementation .cpp and its callers include this header.
#pragma once

#include "analysis/abi_facts.h"

namespace age::engine::codegen {

struct FunctionAnalysis;

// Pure, total projection from one successful FunctionAnalysis to the 02
// AbiFacts DTO. Fixed field table:
//   scope = UnifiedFunction;
//   entry_live_in/exit_writes/normal_returns/stack_base_model/frame_unknown/
//   stack_arg_reads/memory_writes/memory_reads/arg_address_taken/
//   saved_restored/cfg_blocks/branches/flags_read/flags_written copied from
//   analysis.facts;
//   call_sites/frame_local_aliases/return_outputs copied from analysis.facts;
//   stack_slot_uses/stack_slot_analysis_unknown copied from analysis.facts;
//   eh_region copied from analysis.facts except its normal_code_windows/
//   excluded_ranges are taken from analysis.normal_ranges/excluded_ranges.
// It never decodes, never reruns dataflow, never fails, and does not modify
// its input. Facts that are not part of the 02 contract (return_defs,
// frame_accesses, lea_facts, segment_accesses, prologue_setup_writes,
// insn_liveness, entry_flags_live_in) are not projected.
AbiFacts abi_facts_from_analysis(const FunctionAnalysis& analysis);

// Read-only entry/analysis binding check used by generation callers without
// re-decoding guest bytes: function_ea must equal entry.ea and the actual
// normal window set must equal entry.ranges (same sorted begin/end list).
// Module/role provenance on the ranges is not part of the window identity.
bool analysis_matches_entry(const FunctionAnalysis& analysis,
                            const abi::FunctionEntry& entry);

}  // namespace age::engine::codegen
