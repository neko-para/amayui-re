// Module 03 M4 test-only B3 barrier seam (design-03-m4-idiom §6.1/H-4).
//
// This neutral interface lives in age_engine_gen so the manager/ledger can hold
// an optional pointer without depending on age_engine_pass. The product never
// constructs or sets it (default nullptr); only test harnesses / the test-only
// pass library implement it. It carries no product barrier semantics: a profile
// supplies a B3 spec derived from the canonical BarrierSpec plus an ownership
// finalizer that fills B3 Preserved forward_to after the P2 run succeeds.
#pragma once

#include <vector>

#include "codegen/action_ir.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

struct BarrierSpec;  // barrier_ledger.h
struct FunctionAnalysis;  // validator.h / function analysis
struct PassReport;        // pass_pipeline.h

// Inert test-only B3 profile. Caller owns the object; the product passes null.
// The B3 spec is derived from canonical B3 with only the B3 test fields
// overridden (see design-03-m4-idiom §6.1). All other barriers stay canonical.
class B3TestProfile {
public:
    virtual ~B3TestProfile() = default;

    // Derived from canonical B3; only B3 fields overridden.
    virtual const BarrierSpec* b3_spec() const = 0;

    // Fills only B3 Preserved items' forward_to from the test-only ownership
    // policy. Inputs are the pass-input Action, the pending (uncommitted)
    // next_action (may be null) and the current Machine pointer for test-side
    // verification only. It must not read committed Action/ledger/store and
    // must not change dispositions/outputs/rule hits/next_action. Returns false
    // on invalid input and may append diagnostics.
    virtual bool finalize_b3(
        PassReport& pending_report,
        const action::ActionProgram& pass_input_action,
        const action::ActionProgram* pending_next_action,
        const FunctionAnalysis* machine_for_verification,
        std::vector<PassDiagnostic>* diagnostics) const = 0;

    // B3 test domain mapping (e.g. B3_PrimitiveActions -> B3); None for
    // everything else.
    virtual BarrierId barrier_for_b3_domain(InputDomainId domain) const = 0;
};

}  // namespace age::engine::codegen
