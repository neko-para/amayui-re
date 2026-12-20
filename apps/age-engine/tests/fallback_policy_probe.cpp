// Module 03 M1a-2 D15 fallback/KnownGap policy probe (pure synthetic tier).
//
// Asserts the policy table/marker/proof requirements and that KnownGap stays
// distinct from ExplicitDrop/Unaccounted in the ledger. Does not call or
// assert new generate_function behavior; no AGE asset, no count pins.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_lowering.h"
#include "codegen/action_plan_binding.h"
#include "codegen/barrier_ledger.h"
#include "codegen/helper_catalog.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace {

using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::BarrierDomainMode;
using age::engine::codegen::BarrierId;
using age::engine::codegen::BarrierLedger;
using age::engine::codegen::BarrierStatus;
using age::engine::codegen::CoverageDisposition;
using age::engine::codegen::CoverageItem;
using age::engine::codegen::CoverageObligation;
using age::engine::codegen::DropReason;
using age::engine::codegen::EffectProof;
using age::engine::codegen::EffectProofKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GapFallback;
using age::engine::codegen::GapKey;
using age::engine::codegen::GapReason;
using age::engine::codegen::GenerationFallbackPolicy;
using age::engine::codegen::GenerationFallbackRule;
using age::engine::codegen::GenerationOutcome;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::InputDomain;
using age::engine::codegen::InputDomainId;
using age::engine::codegen::ItemId;
using age::engine::codegen::ItemKey;
using age::engine::codegen::ItemKind;
using age::engine::codegen::KnownGap;
using age::engine::codegen::KnownGapFallbackMarker;
using age::engine::codegen::Owner;
using age::engine::codegen::Pass;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassReport;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::P7TerminalSet;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::PlanView;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::ProductBehavior;
using age::engine::codegen::UnaccountedReason;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;
using age::engine::codegen::make_m1a_helper_catalog;
using age::engine::codegen::make_m1b_terminal_set;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

using Bytes = std::vector<u8>;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

bool analyze_bytes(const Bytes& bytes, guest_ea ea, FunctionAnalysis* out) {
    age::engine::Diagnostic diagnostic;
    if (!age::engine::codegen::analyze_function(bytes_span(bytes), ea, out,
                                                &diagnostic)) {
        std::fprintf(stderr, "analyze failed: %s %s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

std::shared_ptr<const FunctionAnalysis> share(const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

ItemId b2_item(guest_ea fn, guest_ea ea) {
    ItemKey key;
    key.barrier = BarrierId::B2_MachineToAction;
    key.kind = ItemKind::MachineInstruction;
    key.function_ea = fn;
    key.source_ea = ea;
    key.ordinal = 0;
    return key;
}

ItemId item0() { return b2_item(0x90004000u, 0x90004000u); }
ItemId item1() { return b2_item(0x90004000u, 0x90004003u); }

KnownGap make_gap(const ItemId& item, const char* recorder, GapReason reason,
                  GapFallback fallback, EffectProofKind proof) {
    KnownGap gap;
    gap.recorder = recorder;
    gap.owner = Owner::Module03;
    gap.item = item;
    gap.input_revision = 1;
    gap.reason = reason;
    gap.target_slice = "M3b";
    gap.deferred_plan = "deferred to later slice";
    gap.fallback = fallback;
    gap.product_behavior = fallback;
    gap.sources.push_back(age::engine::codegen::SourceRef{item.source_ea, 1});
    gap.effect_proof = EffectProof{proof, "proof detail"};
    gap.id = age::engine::codegen::make_gap_id(
        GapKey{item.barrier, item, reason, "M3b"});
    return gap;
}

CoverageItem transformed(const ItemId& item, const char* pass, u32 output) {
    CoverageItem coverage;
    coverage.barrier = BarrierId::B2_MachineToAction;
    coverage.item = item;
    coverage.kind = item.kind;
    coverage.disposition = CoverageDisposition::Transformed;
    coverage.disposer = pass;
    coverage.outputs.push_back(age::engine::codegen::action::NodeId{output});
    return coverage;
}

PassManifest ledger_manifest(bool allow_gap, bool allow_drop) {
    PassManifest manifest;
    manifest.id = "T.FallbackLedger";
    manifest.owner = Owner::Module03;
    manifest.barrier = BarrierId::B2_MachineToAction;
    manifest.coverage.barrier = BarrierId::B2_MachineToAction;
    manifest.coverage.input_domains = {
        InputDomainId::B2_FunctionMachineInstructions};
    CoverageObligation obligation;
    obligation.domain = InputDomainId::B2_FunctionMachineInstructions;
    obligation.kinds = {ItemKind::MachineInstruction};
    manifest.coverage.obligations = {obligation};
    manifest.coverage.drop_policy =
        age::engine::codegen::DropPolicy::ExplicitDecisionOnly;
    if (allow_gap) {
        manifest.coverage.allowed_gap_reasons = {
            GapReason::FrontendInventoryNotImplemented,
            GapReason::EhConsumeNotImplemented};
    }
    if (allow_drop) {
        manifest.coverage.allowed_drop_reasons = {DropReason::Nop};
    }
    return manifest;
}

InputDomain domain_two() {
    InputDomain domain;
    domain.barrier = BarrierId::B2_MachineToAction;
    domain.id = InputDomainId::B2_FunctionMachineInstructions;
    domain.mode = BarrierDomainMode::Full;
    domain.items = {item0(), item1()};
    return domain;
}

void test_policy_table() {
    CHECK(age::engine::codegen::outcome_for_fallback(GapFallback::FailClosed) ==
          GenerationOutcome::Failed);
    CHECK(age::engine::codegen::outcome_for_fallback(GapFallback::Unsupported) ==
          GenerationOutcome::Failed);
    CHECK(age::engine::codegen::outcome_for_fallback(GapFallback::Abort) ==
          GenerationOutcome::GeneratedWithKnownGapFallback);
    CHECK(age::engine::codegen::outcome_for_fallback(GapFallback::Trap) ==
          GenerationOutcome::GeneratedWithKnownGapFallback);
    CHECK(age::engine::codegen::is_clean_success(GenerationOutcome::Generated));
    CHECK(!age::engine::codegen::is_clean_success(
        GenerationOutcome::GeneratedWithKnownGapFallback));
    CHECK(!age::engine::codegen::is_clean_success(
        GenerationOutcome::Failed));
    KnownGapFallbackMarker marker;
    CHECK(marker.outcome ==
          GenerationOutcome::GeneratedWithKnownGapFallback);
    CHECK(marker.fallback == ProductBehavior::FailClosed);
    CHECK(marker.product_behavior == marker.fallback);
    CHECK(marker.known_gap_ids.empty());
    marker.product_behavior = ProductBehavior::Abort;
    marker.fallback = GapFallback::Abort;
    CHECK(marker.product_behavior == marker.fallback);
    // Unaccounted is not a GapFallback value (the enum has no such value).
    CHECK(static_cast<int>(GapFallback::FailClosed) == 0);
    // M3a-2a clean result defaults: Generated outcome with no marker.
    const age::engine::codegen::LeafCodegenResult leaf;
    CHECK(leaf.outcome == GenerationOutcome::Generated);
    CHECK(!leaf.known_gap_fallback.has_value());
}

GenerationFallbackRule fallback_rule(GapReason reason, Owner owner,
                                     const char* target, PolicyId policy,
                                     GapFallback fallback,
                                     EffectProofKind proof_kind,
                                     const char* proof_detail) {
    GenerationFallbackRule rule;
    rule.reason = reason;
    rule.owner = owner;
    rule.target_slice = target;
    rule.policy = policy;
    rule.fallback = fallback;
    rule.proof = EffectProof{proof_kind, proof_detail};
    return rule;
}

void test_generation_fallback_policy() {
    const GenerationFallbackPolicy empty;
    CHECK(age::engine::codegen::is_default_generation_fallback_policy(empty));
    std::string why;
    CHECK(age::engine::codegen::validate_generation_fallback_policy(empty, &why));
    CHECK(age::engine::codegen::match_generation_fallback_rule(
              empty, GapReason::ActionLoweringNotImplemented,
              Owner::Module03, "M5/current-support", PolicyId::M1aDefault) ==
          nullptr);
    // Empty rules = FailClosed, but a labeled non-default policy still needs a
    // non-zero revision (and id/revision must be consistent).
    {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        CHECK(!age::engine::codegen::validate_generation_fallback_policy(policy,
                                                                         &why));
        policy.revision = 2;
        CHECK(age::engine::codegen::validate_generation_fallback_policy(policy,
                                                                         &why));
        CHECK(!age::engine::codegen::is_default_generation_fallback_policy(
            policy));
        policy.id = PolicyId::None;
        CHECK(!age::engine::codegen::validate_generation_fallback_policy(policy,
                                                                         &why));
    }
    // Default FailClosed policy has no rule; the product matches/records.
    {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = 3;
        policy.rules.push_back(fallback_rule(
            GapReason::ActionLoweringNotImplemented, Owner::Module03,
            "M5/current-support", PolicyId::M1aDefault, GapFallback::FailClosed,
            EffectProofKind::FailClosed, "owner fail-closed proof"));
        CHECK(age::engine::codegen::validate_generation_fallback_policy(policy,
                                                                         &why));
        const auto* match = age::engine::codegen::match_generation_fallback_rule(
            policy, GapReason::ActionLoweringNotImplemented, Owner::Module03,
            "M5/current-support", PolicyId::M1aDefault);
        CHECK(match != nullptr);
        if (match != nullptr) {
            CHECK(match->fallback == GapFallback::FailClosed);
            CHECK(match->proof.detail == "owner fail-closed proof");
        }
        CHECK(age::engine::codegen::match_generation_fallback_rule(
                  policy, GapReason::ActionLoweringNotImplemented,
                  Owner::Module03, "M5/current-support", PolicyId::None) ==
              nullptr);
        CHECK(age::engine::codegen::match_generation_fallback_rule(
                  policy, GapReason::ActionLoweringNotImplemented,
                  Owner::Module06, "M5/current-support",
                  PolicyId::M1aDefault) == nullptr);
        CHECK(age::engine::codegen::match_generation_fallback_rule(
                  policy, GapReason::EhConsumeNotImplemented, Owner::Module03,
                  "M5/current-support", PolicyId::M1aDefault) == nullptr);
        CHECK(age::engine::codegen::match_generation_fallback_rule(
                  policy, GapReason::ActionLoweringNotImplemented,
                  Owner::Module03, "M5-EH", PolicyId::M1aDefault) == nullptr);
        // Duplicate/conflicting rule key is rejected.
        GenerationFallbackPolicy duplicate = policy;
        duplicate.rules.push_back(fallback_rule(
            GapReason::ActionLoweringNotImplemented, Owner::Module03,
            "M5/current-support", PolicyId::M1aDefault, GapFallback::Unsupported,
            EffectProofKind::UnsupportedProof, "duplicate"));
        CHECK(!age::engine::codegen::validate_generation_fallback_policy(
            duplicate, &why));
    }
    // A rule needs an owner/target/policy/proof matching its requested
    // fallback; P6 can never self-generate a proof.
    {
        const GenerationFallbackRule base = fallback_rule(
            GapReason::ActionLoweringNotImplemented, Owner::Module03,
            "M5/current-support", PolicyId::M1aDefault, GapFallback::FailClosed,
            EffectProofKind::FailClosed, "proof");
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = 4;
        {
            GenerationFallbackPolicy bad = policy;
            GenerationFallbackRule rule = base;
            rule.owner = Owner::Unknown;
            bad.rules.push_back(rule);
            CHECK(!age::engine::codegen::validate_generation_fallback_policy(
                bad, &why));
        }
        {
            GenerationFallbackPolicy bad = policy;
            GenerationFallbackRule rule = base;
            rule.proof.kind = EffectProofKind::SafetyProof;
            bad.rules.push_back(rule);
            CHECK(!age::engine::codegen::validate_generation_fallback_policy(
                bad, &why));
        }
        {
            GenerationFallbackPolicy bad = policy;
            GenerationFallbackRule rule = base;
            rule.proof.detail.clear();
            bad.rules.push_back(rule);
            CHECK(!age::engine::codegen::validate_generation_fallback_policy(
                bad, &why));
        }
        {
            GenerationFallbackPolicy bad = policy;
            GenerationFallbackRule rule = base;
            rule.policy = PolicyId::None;
            bad.rules.push_back(rule);
            CHECK(!age::engine::codegen::validate_generation_fallback_policy(
                bad, &why));
        }
        {
            GenerationFallbackPolicy bad = policy;
            GenerationFallbackRule rule = base;
            rule.target_slice.clear();
            bad.rules.push_back(rule);
            CHECK(!age::engine::codegen::validate_generation_fallback_policy(
                bad, &why));
        }
    }
    // Abort/Trap are valid type/policy values (with owner SafetyProof) but
    // M3a-2a never activates them: the effective product behavior is
    // Unsupported, never Abort/Trap.
    {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = 5;
        policy.rules.push_back(fallback_rule(
            GapReason::ActionLoweringNotImplemented, Owner::Module03,
            "M5/current-support", PolicyId::M1aDefault, GapFallback::Abort,
            EffectProofKind::SafetyProof, "owner safety proof"));
        policy.rules.push_back(fallback_rule(
            GapReason::EhConsumeNotImplemented, Owner::Module06, "M5-EH",
            PolicyId::M1aDefault, GapFallback::Trap,
            EffectProofKind::SafetyProof, "eh safety proof"));
        CHECK(age::engine::codegen::validate_generation_fallback_policy(policy,
                                                                         &why));
        CHECK(age::engine::codegen::effective_generation_fallback(
                  GapFallback::Abort) == GapFallback::Unsupported);
        CHECK(age::engine::codegen::effective_generation_fallback(
                  GapFallback::Trap) == GapFallback::Unsupported);
        CHECK(age::engine::codegen::effective_generation_fallback(
                  GapFallback::FailClosed) == GapFallback::FailClosed);
        CHECK(age::engine::codegen::effective_generation_fallback(
                  GapFallback::Unsupported) == GapFallback::Unsupported);
    }
    // Marker type-level validation: Abort/Trap only, matching
    // product_behavior/fallback, canonical non-empty sorted gap ids.
    {
        KnownGapFallbackMarker marker;
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        const std::string hex = "0000000090004000";
        const auto canonical = [](const std::string& fn,
                                  const std::string& src,
                                  const std::string& ordinal,
                                  const std::string& plen,
                                  const std::string& path,
                                  const std::string& tlen,
                                  const std::string& target) {
            return "gapv1;b=B2;ib=B2;k=MachineInstruction;fn=" + fn +
                   ";src=" + src + ";ord=" + ordinal + ";plen=" + plen + ":" +
                   path + ";r=Other;tlen=" + tlen + ":" + target;
        };
        const std::string valid_a = canonical(hex, hex, "0", "0", "", "1", "a");
        const std::string valid_b = canonical(hex, hex, "0", "0", "", "1", "b");
        const std::string valid_path =
            canonical(hex, hex, "0", "5", "p;q:r", "5", "a;b:c");
        marker.product_behavior = ProductBehavior::Abort;
        marker.fallback = GapFallback::Abort;
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.known_gap_ids = {valid_a, valid_b};
        CHECK(age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.known_gap_ids = {valid_path};
        CHECK(age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        // Full canonical grammar negatives: prefix/field order/hex case and
        // width/decimal leading zeros/length prefixes/trailing bytes/name
        // characters.
        const std::vector<std::string> bad_ids = {
            "gapv1;a",
            "itemv1;a",
            "gapv2;b=B2;ib=B2;k=MachineInstruction;fn=" + hex + ";src=" +
                hex + ";ord=0;plen=0:;r=Other;tlen=1:a",
            "gapv1;ib=B2;b=B2;k=MachineInstruction;fn=" + hex + ";src=" +
                hex + ";ord=0;plen=0:;r=Other;tlen=1:a",
            canonical("000000009000400A", hex, "0", "0", "", "1", "a"),
            canonical("000000009000400", hex, "0", "0", "", "1", "a"),
            canonical(hex, hex, "01", "0", "", "1", "a"),
            canonical(hex, hex, "0", "1", "", "1", "a"),
            canonical(hex, hex, "0", "0", "", "2", "a"),
            canonical(hex, hex, "0", "0", "", "1", "aX"),
            "gapv1;b=B-2;ib=B2;k=MachineInstruction;fn=" + hex + ";src=" +
                hex + ";ord=0;plen=0:;r=Other;tlen=1:a",
        };
        for (const std::string& bad : bad_ids) {
            marker.known_gap_ids = {bad};
            CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
                marker, &why));
        }
        marker.known_gap_ids = {valid_a, valid_b};
        marker.product_behavior = ProductBehavior::Trap;
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.product_behavior = ProductBehavior::Trap;
        marker.fallback = GapFallback::Trap;
        CHECK(age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.fallback = GapFallback::Unsupported;
        marker.product_behavior = ProductBehavior::Unsupported;
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.fallback = GapFallback::Abort;
        marker.product_behavior = ProductBehavior::Abort;
        marker.known_gap_ids = {valid_b, valid_a};
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.known_gap_ids = {"itemv1;a"};
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.known_gap_ids = {};
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
        marker.known_gap_ids = {valid_a};
        marker.outcome = GenerationOutcome::Generated;
        CHECK(!age::engine::codegen::validate_known_gap_fallback_marker(
            marker, &why));
    }
}

void test_validate_known_gap_policy() {
    std::string why;
    const KnownGap base = make_gap(
        item0(), "T.Policy", GapReason::FrontendInventoryNotImplemented,
        GapFallback::FailClosed, EffectProofKind::FailClosed);
    CHECK(age::engine::codegen::validate_known_gap_policy(base, &why));
    {
        KnownGap gap = base;
        gap.effect_proof.kind = EffectProofKind::None;
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.effect_proof.detail.clear();
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    for (const GapFallback fallback :
         {GapFallback::Abort, GapFallback::Trap}) {
        KnownGap gap = make_gap(item0(), "T.Policy",
                                GapReason::FrontendInventoryNotImplemented,
                                fallback, EffectProofKind::SafetyProof);
        CHECK(age::engine::codegen::validate_known_gap_policy(gap, &why));
        gap.effect_proof.kind = EffectProofKind::FailClosed;
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
        gap.effect_proof.kind = EffectProofKind::SafetyProof;
        gap.effect_proof.detail.clear();
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = make_gap(item0(), "T.Policy",
                                GapReason::FrontendInventoryNotImplemented,
                                GapFallback::Unsupported,
                                EffectProofKind::UnsupportedProof);
        CHECK(age::engine::codegen::validate_known_gap_policy(gap, &why));
        gap.effect_proof.kind = EffectProofKind::SafetyProof;
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.recorder.clear();
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.owner = Owner::Unknown;
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.target_slice.clear();
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.deferred_plan.clear();
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.sources.clear();
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.product_behavior = ProductBehavior::Abort;
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.id = age::engine::codegen::make_gap_id(
            GapKey{item0().barrier, item0(), GapReason::Other, "M3b"});
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
    {
        KnownGap gap = base;
        gap.item.barrier = BarrierId::None;
        CHECK(!age::engine::codegen::validate_known_gap_policy(gap, &why));
    }
}

void test_ledger_known_gap_vs_drop() {
    std::vector<PassDiagnostic> diagnostics;
    const InputDomain domain = domain_two();
    // KnownGap not counted as covered; ExplicitDrop counted as covered.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain, &diagnostics));
        const PassManifest manifest = ledger_manifest(true, true);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        CoverageItem gapped = transformed(item0(), manifest.id.c_str(), 1);
        gapped.disposition = CoverageDisposition::KnownGap;
        gapped.outputs.clear();
        const KnownGap gap = make_gap(
            item0(), manifest.id.c_str(),
            GapReason::FrontendInventoryNotImplemented,
            GapFallback::FailClosed, EffectProofKind::FailClosed);
        gapped.known_gap = gap;
        gapped.owner = gap.owner;
        report.coverage_items = {
            gapped, transformed(item1(), manifest.id.c_str(), 2)};
        report.known_gaps = {gap};
        CHECK(ledger.append_committed_report(report, &domain, &diagnostics));
        const auto summary =
            ledger.summary(BarrierId::B2_MachineToAction);
        CHECK(summary.known_gaps == 1);
        CHECK(summary.transformed == 1);
        CHECK(summary.covered == summary.transformed + summary.preserved +
                                      summary.explicit_drops);
        CHECK(summary.covered == 1);  // KnownGap not covered
        CHECK(summary.accounted == summary.covered + summary.known_gaps);
    }
    // A KnownGap item without its canonical record (or a DropDecision in its
    // place) is rejected; an ExplicitDrop with a gap record is rejected too.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain, &diagnostics));
        const PassManifest manifest = ledger_manifest(true, true);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        CoverageItem gapped = transformed(item0(), manifest.id.c_str(), 1);
        gapped.disposition = CoverageDisposition::KnownGap;
        gapped.outputs.clear();
        // No known_gap record; attach a DropDecision instead.
        gapped.drop = age::engine::codegen::DropDecision{};
        report.coverage_items = {
            gapped, transformed(item1(), manifest.id.c_str(), 2)};
        CHECK(!ledger.append_committed_report(report, &domain, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
    }
    // A KnownGap with an unproven fallback fails ledger validation.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain, &diagnostics));
        const PassManifest manifest = ledger_manifest(true, true);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        CoverageItem gapped = transformed(item0(), manifest.id.c_str(), 1);
        gapped.disposition = CoverageDisposition::KnownGap;
        gapped.outputs.clear();
        const KnownGap gap = make_gap(
            item0(), manifest.id.c_str(), GapReason::EhConsumeNotImplemented,
            GapFallback::Abort, EffectProofKind::FailClosed);
        gapped.known_gap = gap;
        report.coverage_items = {
            gapped, transformed(item1(), manifest.id.c_str(), 2)};
        report.known_gaps = {gap};
        CHECK(!ledger.append_committed_report(report, &domain, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
    }
    // An unimplemented-handler gap cannot be smuggled as ExplicitDrop when the
    // manifest does not allow that drop reason.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain, &diagnostics));
        const PassManifest manifest = ledger_manifest(true, false);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        CoverageItem dropped = transformed(item0(), manifest.id.c_str(), 1);
        dropped.disposition = CoverageDisposition::ExplicitDrop;
        dropped.outputs.clear();
        age::engine::codegen::DropDecision drop;
        drop.barrier = BarrierId::B2_MachineToAction;
        drop.item = item0();
        drop.pass = manifest.id;
        drop.reason = DropReason::Other;
        drop.owner = Owner::Module03;
        drop.sources.push_back(
            age::engine::codegen::SourceRef{item0().source_ea, 1});
        drop.evidence = age::engine::codegen::Evidence{
            age::engine::codegen::EvidenceKind::Other, "handler"};
        drop.effect_proof = EffectProof{EffectProofKind::FailClosed, "fail"};
        drop.policy = PolicyId::M1aDefault;
        drop.id = age::engine::codegen::make_drop_id(
            age::engine::codegen::DropKey{
                drop.barrier, drop.item, drop.pass, drop.reason});
        dropped.drop = drop;
        report.coverage_items = {
            dropped, transformed(item1(), manifest.id.c_str(), 2)};
        report.drop_decisions = {drop};
        CHECK(!ledger.append_committed_report(report, &domain, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
    }
    // Self-reported Unaccounted / invalid drop fail validation.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain, &diagnostics));
        const PassManifest manifest = ledger_manifest(false, false);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        CoverageItem unaccounted = transformed(item0(), manifest.id.c_str(), 1);
        unaccounted.disposition = CoverageDisposition::Unaccounted;
        unaccounted.disposer.clear();
        unaccounted.outputs.clear();
        unaccounted.reason = UnaccountedReason::NoRuleForMachineForm;
        report.coverage_items = {
            unaccounted, transformed(item1(), manifest.id.c_str(), 2)};
        CHECK(!ledger.append_committed_report(report, &domain, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
    }
    // Empty B1 failed set (no gaps) is valid and has no KnownGap entries.
    {
        BarrierLedger ledger;
        const auto batch =
            age::engine::codegen::make_frontend_inventory_batch(
                std::span<const age::engine::codegen::RootFrontendObservation>{});
        CHECK(ledger.commit_root_diagnostic_batch(batch, &diagnostics));
        const auto summary =
            ledger.summary(BarrierId::B1_FunctionToMachine);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.domain_mode == BarrierDomainMode::RootDiagnosticOnly);
        CHECK(summary.known_gaps == 0);
    }
}

class GapCoveragePass final : public Pass {
public:
    GapCoveragePass(const char* id, ActionProgram program,
                    std::vector<CoverageItem> items)
        : id_(id), program_(std::move(program)), items_(std::move(items)) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = id_;
        manifest.owner = Owner::Module03;
        manifest.barrier = BarrierId::B2_MachineToAction;
        manifest.coverage.barrier = BarrierId::B2_MachineToAction;
        manifest.coverage.input_domains = {
            InputDomainId::B2_FunctionMachineInstructions};
        CoverageObligation obligation;
        obligation.domain = InputDomainId::B2_FunctionMachineInstructions;
        obligation.kinds = {ItemKind::MachineInstruction};
        manifest.coverage.obligations = {obligation};
        manifest.coverage.drop_policy =
            age::engine::codegen::DropPolicy::NoDrop;
        manifest.coverage.allowed_gap_reasons = {
            GapReason::FrontendInventoryNotImplemented};
        manifest.reads_ir = {age::engine::codegen::IrKind::Machine};
        manifest.writes_ir = {age::engine::codegen::IrKind::Action};
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        (void)view;
        result.ok = true;
        result.changed = true;
        result.next_action = program_;
        result.coverage_items = items_;
        for (const CoverageItem& item : items_) {
            if (item.disposition == CoverageDisposition::KnownGap &&
                item.known_gap.has_value()) {
                result.known_gaps.push_back(*item.known_gap);
            }
        }
        return result;
    }

private:
    std::string id_;
    ActionProgram program_;
    std::vector<CoverageItem> items_;
};

void test_known_gap_pipeline_continues() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea fn = 0x70040000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    const auto extracted =
        age::engine::codegen::extract_actions_m1a(analysis);
    CHECK(extracted.ok);
    if (!extracted.ok) {
        return;
    }
    std::vector<CoverageItem> items = extracted.coverage_items;
    CHECK(!items.empty());
    if (items.empty()) {
        return;
    }
    for (CoverageItem& item : items) {
        item.disposer = "T.GapCoverage";
    }
    CoverageItem gapped = items.front();
    gapped.disposition = CoverageDisposition::KnownGap;
    gapped.outputs.clear();
    gapped.known_gap = make_gap(
        gapped.item, "T.GapCoverage",
        GapReason::FrontendInventoryNotImplemented, GapFallback::FailClosed,
        EffectProofKind::FailClosed);
    gapped.owner = Owner::Module03;
    items.front() = gapped;

    PipelineInputs inputs;
    inputs.machine = share(analysis);
    inputs.policy = std::make_shared<const age::engine::codegen::PolicySnapshot>(
        age::engine::codegen::PolicySnapshot{});
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<GapCoveragePass>(
        "T.GapCoverage", extracted.program, items));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    PassManagerResult run = manager.run();
    if (!run.ok) {
        for (const auto& diagnostic : run.diagnostics) {
            std::fprintf(stderr, "gap pipeline diag: %s %s\n",
                         diagnostic.code.c_str(), diagnostic.reason.c_str());
        }
    }
    CHECK(run.ok);
    CHECK(run.revision == 1);
    CHECK(run.executions.size() == 2);
    if (run.executions.size() == 2) {
        CHECK(run.executions[0].committed && run.executions[1].committed);
    }
    // A1 publishes its analyses after the Action-changing pass (existence of
    // the four contracted analyses, not a count pin).
    const UnitId analysis_unit{UnitKind::Function, 0, fn};
    for (const AnalysisId id :
         {AnalysisId::ActionFlagsLiveness, AnalysisId::ActionAvailability,
          AnalysisId::ActionEffectFacts,
          AnalysisId::ActionLoweringFlags}) {
        CacheStamp stamp;
        CHECK(manager.analyses().find_entry_stamp(AnalysisIdentity{id, analysis_unit},
                                                  &stamp));
    }
    const auto& entries = manager.ledger().entries(BarrierId::B2_MachineToAction);
    CHECK(entries.size() == extracted.coverage_items.size());
    bool saw_gap = false;
    for (const auto& entry : entries) {
        if (entry.disposition == CoverageDisposition::KnownGap) {
            saw_gap = true;
            CHECK(entry.known_gap.has_value());
        }
    }
    CHECK(saw_gap);
    const auto summary =
        manager.ledger().summary(BarrierId::B2_MachineToAction);
    CHECK(summary.known_gaps == 1);
    CHECK(summary.covered == summary.transformed + summary.preserved +
                                  summary.explicit_drops);
    CHECK(summary.known_gaps <= summary.accounted);
    CHECK(summary.accounted == summary.covered + summary.known_gaps);
}

void test_p6_fallback_rule_explicit_failure() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x50,
                        0x83, 0xC4, 0x04, 0x5D, 0xC3};
    const guest_ea fn = 0x70050000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    for (const GapFallback requested :
         {GapFallback::Abort, GapFallback::Trap}) {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = requested == GapFallback::Abort ? 21u : 22u;
        GenerationFallbackRule rule;
        rule.reason = GapReason::ActionLoweringNotImplemented;
        rule.owner = Owner::Module03;
        rule.target_slice = "M5/current-support";
        rule.policy = PolicyId::M1aDefault;
        rule.fallback = requested;
        rule.proof =
            EffectProof{EffectProofKind::SafetyProof, "owner safety proof"};
        policy.rules.push_back(rule);
        PolicySnapshot snapshot;
        snapshot.fallback_policy = policy;
        snapshot.revision = policy.revision;
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.helpers =
            std::make_shared<const HelperCatalog>(make_m1a_helper_catalog());
        inputs.policy = std::make_shared<const PolicySnapshot>(snapshot);
        inputs.plans = std::make_shared<const PlanView>(PlanView{});
        inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            make_m1b_terminal_set());
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        if (!run.ok) {
            continue;
        }
        const UnitId unit{UnitKind::Function, 0, fn};
        CacheStamp stamp;
        CHECK(manager.analyses().find_entry_stamp(
            AnalysisIdentity{AnalysisId::ActionLoweringPlan, unit}, &stamp));
        bool saw_policy = false;
        for (const auto& dep : stamp.deps) {
            if (dep.kind == age::engine::codegen::InputKind::Policy) {
                saw_policy = true;
                CHECK(dep.revision == policy.revision);
                CHECK(dep.unit.id ==
                      static_cast<u64>(PolicyId::M1aDefault));
            }
        }
        CHECK(saw_policy);
        const auto plan = manager.analyses().get<ActionLoweringPlan>(
            AnalysisIdentity{AnalysisId::ActionLoweringPlan, unit}, stamp);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->support_failure.has_value());
            if (plan->support_failure.has_value()) {
                CHECK(plan->support_failure->code == "gen.form_unsupported");
                CHECK(plan->support_failure->reason.find("07/12") !=
                      std::string::npos);
                CHECK(plan->support_failure->reason.find("runtime") !=
                      std::string::npos);
            }
        }
        const auto gaps = manager.ledger().known_gaps();
        CHECK(!gaps.empty());
        for (const KnownGap& gap : gaps) {
            CHECK(gap.fallback == GapFallback::Unsupported);
            CHECK(gap.product_behavior == ProductBehavior::Unsupported);
            CHECK(gap.fallback != requested);
            CHECK(gap.effect_proof.kind == EffectProofKind::UnsupportedProof);
            CHECK(gap.effect_proof.detail.find("07/12") != std::string::npos);
            CHECK(gap.policy == PolicyId::M1aDefault);
        }
    }
    // No matching rule (default empty policy): the provenance is None and the
    // legacy P6 gap stays Unsupported (product still fails closed). No policy
    // id is fabricated.
    {
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.helpers =
            std::make_shared<const HelperCatalog>(make_m1a_helper_catalog());
        inputs.policy =
            std::make_shared<const PolicySnapshot>(PolicySnapshot{});
        inputs.plans = std::make_shared<const PlanView>(PlanView{});
        inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            make_m1b_terminal_set());
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        if (run.ok) {
            const auto gaps = manager.ledger().known_gaps();
            CHECK(!gaps.empty());
            for (const KnownGap& gap : gaps) {
                CHECK(gap.policy == PolicyId::None);
                CHECK(gap.fallback == GapFallback::Unsupported);
                CHECK(gap.product_behavior == ProductBehavior::Unsupported);
                CHECK(gap.effect_proof.kind ==
                      EffectProofKind::UnsupportedProof);
                CHECK(gap.effect_proof.detail.find("07/12") ==
                      std::string::npos);
            }
        }
    }
}

}  // namespace

int main() {
    test_policy_table();
    test_generation_fallback_policy();
    test_p6_fallback_rule_explicit_failure();
    test_validate_known_gap_policy();
    test_ledger_known_gap_vs_drop();
    test_known_gap_pipeline_continues();
    if (g_failures != 0) {
        std::fprintf(stderr, "fallback_policy_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("fallback_policy_probe: %d checks passed\n", g_checks);
    return 0;
}
