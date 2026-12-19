// Module 03 R3 S1: unique FunctionTable / target-ABI call-plan resolver.
//
// This is the only component that reads FunctionTable::find_by_ea and target
// GuestAbi for call emission. It iterates ONLY analysis.facts.call_sites
// (never the legacy derived direct_calls view), reads no guest bytes, does not
// re-decode/re-analyze, and constructs no emitter/AST. The legacy direct-call
// adapter passes its T0 closed-table switches through CallResolutionConstraints
// and maps the structured CallResolutionError to its old diagnostic vocabulary;
// a unified driver leaves those constraints empty/false and maps
// NoUsableCallPlan to gen.call_plan_missing. Target ABI identity/lowering/
// shape/layout/params/cleanup, exact {EAX} return regs and exact {EAX} target
// writes are always validated regardless of the legacy switches. GuestAbi.
// writes is the target's normal-return write set (including hidden outputs),
// not the caller's conservative clobber set; the current host call models only
// the U32/EAX return and does not propagate ECX/EDX target outputs, so any
// writes beyond {EAX} fail closed (ECX/EDX output propagation is a feature).
// require_t0_abi_shape no longer widens or narrows the generic shape check.
//
// On success *out is replaced with one CallEmitPlan per call site (in
// call_sites order) and *error is reset; on failure *out is left untouched and
// *error is filled. `entry` is the caller identity used for diagnostics by
// callers; the resolver itself reads only the caller's analysis facts.
#pragma once

#include <vector>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "codegen/call_plan.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

struct CallResolutionInputs {
    const abi::FunctionEntry& entry;
    const FunctionAnalysis& analysis;
    const abi::FunctionTable& functions;
};

bool resolve_call_plans(const CallResolutionInputs& inputs,
                        const CallResolutionConstraints& constraints,
                        std::vector<CallEmitPlan>* out,
                        CallResolutionError* error);

}  // namespace age::engine::codegen
