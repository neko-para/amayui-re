// Module 03 R2 S1a: canonical codegen::FrameAccessFact -> 05 FrameAccessFact
// bridge.
//
// threads::FrameAccessFact (threads/frame_plan.h) is the fixed 05 input type;
// it has no index/scale/dynamic fields. The canonical 03 fact type lives in
// codegen/abi_facts.h. This bridge is the only conversion point: only Fixed
// and ProvenEnvelope facts become 05 accesses. Any DynamicUnresolved,
// dynamic_address, fail_closed, EspRelative or otherwise unproven indexed fact
// is copied verbatim into `unresolved` and the function returns false. Callers
// must treat a non-empty `unresolved` (or a false return) as failure and must
// not silently filter it away.
#pragma once

#include <vector>

#include "codegen/abi_facts.h"
#include "threads/frame_plan.h"

namespace age::engine::codegen {

struct FunctionFacts;

// Convert one function's canonical frame access facts. `out` receives only
// Fixed/ProvenEnvelope accesses (cleared first); `unresolved` receives every
// unconvertible original fact (cleared first). Returns true iff every fact
// was converted and no unresolved fact remains. Null output pointers are
// allowed: conversion/failure is still evaluated, but the corresponding list
// is not written.
bool frame_plan_accesses_from_facts(
    const FunctionFacts& facts, std::vector<threads::FrameAccessFact>* out,
    std::vector<FrameAccessFact>* unresolved);

}  // namespace age::engine::codegen
