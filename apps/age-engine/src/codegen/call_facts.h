// Module 03-S2a internal direct-call facts (analysis-only).
//
// These are provisional 03-internal facts produced by analyze_function from
// the decoded direct-call cluster (adjacent push arguments + call + optional
// immediate add esp cleanup). They are NOT the design's 02 CallSiteAbi and must
// not be placed in AbiFacts or any 02/AbiFacts public header: argument sources
// here are only the literal push positions/immediates, not 02's
// CallSiteAbi.shape.provided plus stack/CFG values. The later S2a-2 generator
// verifies the target FunctionEntry ABI against these facts before emitting.
#pragma once

#include <vector>

#include "age/contracts/types.h"

#include "codegen/abi_facts.h"
#include "codegen/call_plan.h"

namespace age::engine::codegen {

// CallArgSource/CallEmitPlan now live in the neutral call_plan.h. CallArgSource
// stays visible to this header's consumers through the include above.

// One direct call site recognized by the shared analysis. This is a 03
// internal provisional fact, not ABI evidence.
struct DirectCallFact {
    guest_ea call_ea = 0;
    guest_ea target_ea = 0;
    // Arguments in guest stack order: args[0] = last push = stack_off 0.
    std::vector<CallArgSource> args;
    // Immediate cleanup `add esp,imm32` directly after the call (the analysis
    // records its presence/bytes; Caller-vs-Callee ABI agreement is the
    // generator's check).
    bool has_cleanup = false;
    guest_ea cleanup_ea = 0;
    u32 cleanup_bytes = 0;
};

// R2 S2a legacy view: derive the old DirectCallFact vector from the canonical
// call_sites (Direct kind only, same source order and arg/cleanup data). The
// canonical analyzer no longer builds direct_calls independently; this helper
// is the only derivation point (removed with the legacy adapter in R4b).
std::vector<DirectCallFact> legacy_direct_calls_from_call_sites(
    const std::vector<CallSiteFact>& call_sites);

}  // namespace age::engine::codegen
