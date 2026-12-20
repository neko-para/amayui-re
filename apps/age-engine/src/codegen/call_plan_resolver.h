// Module 03 R3 S1: unique FunctionTable / target-ABI call-plan resolver.
//
// This is the only component that reads FunctionTable::find_by_ea and target
// GuestAbi for call emission. It may additionally consume a caller-supplied T1
// ImportThunkTable for a direct call target with no usable FunctionTable entry,
// a T1b absolute `call dword ptr [IAT slot]` memory target, or a T1b
// `mov reg,[IAT]; call reg` register target whose source the analyzer recorded.
// It consumes analysis.facts.call_sites (the canonical call input) together
// with the canonical analysis.cfg / analysis.insns facts to order calls inside
// each basic block and to observe stack adjustments between them. It reads no
// guest bytes, does not re-decode/re-analyze, and constructs no emitter/AST.
//
// FunctionFacts.call_sites[].args is the analyzer's candidate push cluster,
// not the final attribution: the resolver may defer a candidate push across a
// later call whose target ABI consumes fewer stack slots and attribute it to a
// later call in the same block (pending early push). A deferred push consumed
// later must be an immediate (push-time value is not preserved across calls for
// Gpr/StackArg). Pending pushes cannot cross a block/branch boundary or a
// non-adjacent stack adjustment (add/sub esp, pop, leave, mov esp). The final
// attribution is recorded in each CallEmitPlan and claimed by P4.
//
// Target ABI identity/lowering/shape/layout/
// params/cleanup, exact {EAX} return regs and target writes are always
// validated. Target writes may only be EAX/ECX/EDX; the caller treats
// ECX/EDX as clobbered after the call. The I32/EAX return is carried by
// ret.regs, so canonical call-only targets may have writes without EAX. F2a
// target shapes are
// pure Stack, index-0 this Reg ECX + Stack, and index-0 non-this Reg ECX with
// no Stack; plan args follow target GuestAbi.params order, with Stack args
// from adjacent/pending pushes and a Reg arg as CallArgSource::Kind::Reg
// (push_ea 0).
// GuestAbi.writes is the target's normal-return write set (including hidden
// outputs), not the caller's conservative clobber set; the host call does not
// propagate ECX/EDX target outputs.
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

struct ImportThunkTable;

struct CallResolutionInputs {
    const abi::FunctionEntry& entry;
    const FunctionAnalysis& analysis;
    const abi::FunctionTable& functions;
    // Optional T1 import-thunk targets. Used only when a direct call target has
    // no usable FunctionTable entry.
    const ImportThunkTable* imports = nullptr;
};

bool resolve_call_plans(const CallResolutionInputs& inputs,
                        std::vector<CallEmitPlan>* out,
                        CallResolutionError* error);

}  // namespace age::engine::codegen
