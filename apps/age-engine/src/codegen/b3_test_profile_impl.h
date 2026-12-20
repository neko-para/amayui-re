// Module 03 M4 test-only concrete B3 profile (age_engine_pass).
//
// The neutral B3TestProfile interface lives in age_engine_gen; the product
// never constructs this implementation. It derives the B3 spec from the
// canonical BarrierSpec and fills B3 Preserved forward_to from an explicit
// test-only ownership policy (never by reading Machine/FunctionAnalysis).
#pragma once

#include <set>
#include <vector>

#include "codegen/b3_test_profile.h"
#include "codegen/barrier_ledger.h"

namespace age::engine::codegen {

struct B3OwnershipPolicy {
    // Test-only explicit B4-owned item keys. Every other B3 Preserved item
    // forwards to B5. The fixture computes the set with the existing B4/B5
    // domain predicates; the finalizer only consumes the key set.
    std::set<ItemId> b4_items;
};

class TestB3Profile final : public B3TestProfile {
public:
    explicit TestB3Profile(B3OwnershipPolicy policy = {});
    const BarrierSpec* b3_spec() const override;
    bool finalize_b3(PassReport& pending_report,
                     const action::ActionProgram& pass_input_action,
                     const action::ActionProgram* pending_next_action,
                     const FunctionAnalysis* machine_for_verification,
                     std::vector<PassDiagnostic>* diagnostics) const override;
    BarrierId barrier_for_b3_domain(InputDomainId domain) const override;

    const B3OwnershipPolicy& ownership_policy() const { return policy_; }

private:
    BarrierSpec spec_;
    B3OwnershipPolicy policy_;
};

}  // namespace age::engine::codegen
