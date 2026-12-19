// Module 03 M1a-2 barrier ledger / B1 root batch / B2 domain probe (pure).
//
// Synthetic ledger fixtures only: no AGE asset, no aggregate/real-EA pins, no
// product generation, no mutation. Covers root diagnostic batches, B2
// Transformed/Opaque accounting, DropDecision/KnownGap/Unaccounted validation,
// manager-computed missing items and query/summary relations.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_extract.h"
#include "codegen/barrier_ledger.h"
#include "codegen/m1a_observer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u8;
using age::engine::Diagnostic;
using age::engine::codegen::BarrierDomainMode;
using age::engine::codegen::BarrierId;
using age::engine::codegen::BarrierLedger;
using age::engine::codegen::BarrierStatus;
using age::engine::codegen::BarrierSummary;
using age::engine::codegen::CoverageDisposition;
using age::engine::codegen::CoverageItem;
using age::engine::codegen::CoverageObligation;
using age::engine::codegen::DropDecision;
using age::engine::codegen::DropLifetime;
using age::engine::codegen::DropReason;
using age::engine::codegen::EffectProof;
using age::engine::codegen::EffectProofKind;
using age::engine::codegen::Evidence;
using age::engine::codegen::EvidenceKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GapFallback;
using age::engine::codegen::GapKey;
using age::engine::codegen::GapReason;
using age::engine::codegen::InputDomain;
using age::engine::codegen::InputDomainId;
using age::engine::codegen::ItemId;
using age::engine::codegen::ItemKey;
using age::engine::codegen::ItemKind;
using age::engine::codegen::KnownGap;
using age::engine::codegen::LedgerQuery;
using age::engine::codegen::Owner;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassReport;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::PolicyId;
using age::engine::codegen::ProductBehavior;
using age::engine::codegen::RootDiagnosticBatch;
using age::engine::codegen::RootFrontendObservation;
using age::engine::codegen::UnaccountedReason;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::Pass;
using age::engine::codegen::PipelineInputs;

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
    Diagnostic diagnostic;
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

ItemId b1_item(guest_ea root_ea) {
    ItemKey key;
    key.barrier = BarrierId::B1_FunctionToMachine;
    key.kind = ItemKind::FunctionRoot;
    key.function_ea = root_ea;
    key.source_ea = root_ea;
    key.ordinal = 0;
    return key;
}

const char* kLedgerPass = "T.Ledger";

PassManifest ledger_manifest(bool allow_drop, bool allow_gap,
                             age::engine::codegen::DropPolicy policy =
                                 age::engine::codegen::DropPolicy::
                                     ExplicitDecisionOnly) {
    PassManifest manifest;
    manifest.id = kLedgerPass;
    manifest.owner = Owner::Module03;
    manifest.barrier = BarrierId::B2_MachineToAction;
    manifest.coverage.barrier = BarrierId::B2_MachineToAction;
    manifest.coverage.input_domains = {
        InputDomainId::B2_FunctionMachineInstructions};
    CoverageObligation obligation;
    obligation.domain = InputDomainId::B2_FunctionMachineInstructions;
    obligation.kinds = {ItemKind::MachineInstruction};
    manifest.coverage.obligations = {obligation};
    manifest.coverage.drop_policy = policy;
    if (allow_drop) {
        manifest.coverage.allowed_drop_reasons = {DropReason::Nop};
    }
    if (allow_gap) {
        manifest.coverage.allowed_gap_reasons = {
            GapReason::FrontendInventoryNotImplemented,
            GapReason::EhConsumeNotImplemented,
            GapReason::ActionLoweringNotImplemented,
            GapReason::CallResolutionNotImplemented};
    }
    return manifest;
}

CoverageItem transformed(const ItemId& item, const char* pass, u32 output) {
    CoverageItem coverage;
    coverage.barrier = BarrierId::B2_MachineToAction;
    coverage.item = item;
    coverage.kind = item.kind;
    coverage.sources.push_back(age::engine::codegen::SourceRef{item.source_ea, 1});
    coverage.disposition = CoverageDisposition::Transformed;
    coverage.disposer = pass;
    coverage.outputs.push_back(NodeId{output});
    return coverage;
}

DropDecision make_drop(const ItemId& item, const char* pass,
                       DropReason reason = DropReason::Nop,
                       DropLifetime lifetime = DropLifetime::Permanent) {
    DropDecision drop;
    drop.barrier = BarrierId::B2_MachineToAction;
    drop.item = item;
    drop.pass = pass;
    drop.input_revision = 1;
    drop.reason = reason;
    drop.lifetime = lifetime;
    drop.owner = Owner::Module03;
    drop.sources.push_back(age::engine::codegen::SourceRef{item.source_ea, 1});
    drop.evidence = Evidence{EvidenceKind::NoEffect, "structural evidence"};
    drop.effect_proof = EffectProof{EffectProofKind::NoObservableEffect,
                                    "no observable effect"};
    drop.policy = PolicyId::M1aDefault;
    drop.id = age::engine::codegen::make_drop_id(
        age::engine::codegen::DropKey{drop.barrier, drop.item, drop.pass,
                                      drop.reason});
    return drop;
}

KnownGap make_gap(const ItemId& item, const char* recorder, GapReason reason,
                  GapFallback fallback, EffectProofKind proof,
                  const char* target = "M3b") {
    KnownGap gap;
    gap.recorder = recorder;
    gap.owner = Owner::Module03;
    gap.item = item;
    gap.input_revision = 1;
    gap.reason = reason;
    gap.target_slice = target;
    gap.deferred_plan = "deferred to later slice";
    gap.fallback = fallback;
    gap.product_behavior = fallback;
    gap.sources.push_back(age::engine::codegen::SourceRef{item.source_ea, 1});
    gap.effect_proof = EffectProof{proof, "proof detail"};
    gap.id = age::engine::codegen::make_gap_id(
        GapKey{item.barrier, item, reason, target});
    return gap;
}

ItemId item0() { return b2_item(0x90002000u, 0x90002000u); }
ItemId item1() { return b2_item(0x90002000u, 0x90002003u); }

InputDomain domain_two_items() {
    InputDomain domain;
    domain.barrier = BarrierId::B2_MachineToAction;
    domain.id = InputDomainId::B2_FunctionMachineInstructions;
    domain.mode = BarrierDomainMode::Full;
    domain.items = {item0(), item1()};
    return domain;
}

void test_b1_root_batch() {
    std::vector<PassDiagnostic> diagnostics;
    {
        BarrierLedger ledger;
        const RootDiagnosticBatch empty =
            age::engine::codegen::make_frontend_inventory_batch(
                std::span<const RootFrontendObservation>{});
        CHECK(ledger.commit_root_diagnostic_batch(empty, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).empty());
        const BarrierSummary summary =
            ledger.summary(BarrierId::B1_FunctionToMachine);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.domain_mode == BarrierDomainMode::RootDiagnosticOnly);
        CHECK(summary.input_items == 0);
        CHECK(summary.known_gaps == 0 && summary.unaccounted == 0);
        CHECK(summary.covered == 0 && summary.accounted == 0);
    }
    {
        const std::vector<RootFrontendObservation> observations = {
            {0x90001000u, true, 0},
            {0x90001100u, false, 0},
            {0x90001200u, true, 0},
        };
        const RootDiagnosticBatch batch =
            age::engine::codegen::make_frontend_inventory_batch(observations);
        CHECK(batch.gaps.size() == 2);
        BarrierLedger ledger;
        CHECK(ledger.commit_root_diagnostic_batch(batch, &diagnostics));
        const auto& entries =
            ledger.entries(BarrierId::B1_FunctionToMachine);
        CHECK(entries.size() == 2);
        for (const auto& entry : entries) {
            CHECK(entry.disposition == CoverageDisposition::KnownGap);
            CHECK(entry.known_gap.has_value());
            if (entry.known_gap.has_value()) {
                const KnownGap& gap = *entry.known_gap;
                CHECK(gap.reason ==
                      GapReason::FrontendInventoryNotImplemented);
                CHECK(gap.owner == Owner::Module03);
                CHECK(gap.target_slice == "M3b");
                CHECK(gap.fallback == GapFallback::FailClosed);
                CHECK(gap.product_behavior == ProductBehavior::FailClosed);
                CHECK(gap.recorder == "F1.MachineFrontend");
                CHECK(gap.input_revision == 0);
                CHECK(gap.item.kind == ItemKind::FunctionRoot);
                CHECK(gap.item.function_ea == gap.item.source_ea);
                CHECK(gap.item.function_ea != 0x90001100u);
                CHECK(gap.sources.size() == 1 &&
                      gap.sources.front().ea == gap.item.function_ea);
                CHECK(gap.effect_proof.kind == EffectProofKind::FailClosed);
            }
        }
        const auto gaps = ledger.known_gaps();
        CHECK(gaps.size() == entries.size());
        for (std::size_t i = 0; i < gaps.size() && i < entries.size(); ++i) {
            CHECK(entries[i].known_gap.has_value() &&
                  *entries[i].known_gap == gaps[i]);
        }
        const BarrierSummary summary =
            ledger.summary(BarrierId::B1_FunctionToMachine);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.domain_mode == BarrierDomainMode::RootDiagnosticOnly);
        CHECK(summary.input_items == entries.size());
        CHECK(summary.known_gaps == entries.size());
        CHECK(summary.covered == 0);
        CHECK(summary.accounted == summary.covered + summary.known_gaps);
        CHECK(summary.unaccounted == 0);

        LedgerQuery query;
        query.barrier = BarrierId::B1_FunctionToMachine;
        query.disposition = CoverageDisposition::KnownGap;
        CHECK(ledger.query(query).size() == entries.size());
        query.gap_reason = GapReason::FrontendInventoryNotImplemented;
        CHECK(ledger.query(query).size() == entries.size());
        query.target_slice = "M3b";
        CHECK(ledger.query(query).size() == entries.size());
        query.product_behavior = ProductBehavior::FailClosed;
        CHECK(ledger.query(query).size() == entries.size());
        query.owner = Owner::Module03;
        CHECK(ledger.query(query).size() == entries.size());
        LedgerQuery by_item;
        by_item.item = b1_item(0x90001000u);
        const auto found = ledger.query(by_item);
        CHECK(found.size() == 1 && found.front().known_gap.has_value());
        // B0/B3-B7 are not fabricated.
        CHECK(ledger.entries(BarrierId::B0_InstructionToFunction).empty());
        const BarrierSummary b0 =
            ledger.summary(BarrierId::B0_InstructionToFunction);
        CHECK(b0.status == BarrierStatus::NotReached);
        CHECK(b0.domain_mode == BarrierDomainMode::NotEnumerated);
        for (const BarrierId barrier :
             {BarrierId::B3_PrimitiveToComposite,
              BarrierId::B4_CallSiteAndPlan, BarrierId::B5_ActionToOutput,
              BarrierId::B6_OutputToText, BarrierId::B7_ModuleData}) {
            CHECK(ledger.entries(barrier).empty());
            const BarrierSummary summary = ledger.summary(barrier);
            CHECK(summary.status == BarrierStatus::NotReached);
            CHECK(summary.domain_mode == BarrierDomainMode::NotEnumerated);
        }
        // Re-committing the same batch fails atomically.
        CHECK(!ledger.commit_root_diagnostic_batch(batch, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).size() == 2);
    }
    // Tampered batches are rejected and leave the ledger unchanged.
    const std::vector<RootFrontendObservation> observations = {
        {0x90001000u, true, 0},
        {0x90001100u, false, 0},
        {0x90001200u, true, 0},
    };
    const RootDiagnosticBatch good =
        age::engine::codegen::make_frontend_inventory_batch(observations);
    {
        RootDiagnosticBatch bad = good;
        bad.gaps.pop_back();  // missing gap for one failed root
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).empty());
        CHECK(ledger.summary(BarrierId::B1_FunctionToMachine).status ==
              BarrierStatus::NotReached);
    }
    {
        RootDiagnosticBatch bad = good;
        bad.gaps.push_back(bad.gaps.front());  // duplicate/extra gap
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).empty());
    }
    {
        RootDiagnosticBatch bad = good;
        const std::vector<RootFrontendObservation> success = {
            {0x90001100u, true, 0}};
        bad.gaps.push_back(
            age::engine::codegen::make_frontend_inventory_batch(success)
                .gaps.front());
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).empty());
    }
    {
        RootDiagnosticBatch bad = good;
        const std::vector<RootFrontendObservation> unobserved = {
            {0x90001300u, true, 0}};
        bad.gaps.push_back(
            age::engine::codegen::make_frontend_inventory_batch(unobserved)
                .gaps.front());
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).empty());
    }
    {
        RootDiagnosticBatch bad = good;
        bad.observations.push_back(bad.observations.front());
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
        CHECK(ledger.entries(BarrierId::B1_FunctionToMachine).empty());
    }
    {
        RootDiagnosticBatch bad = good;
        bad.gaps.front().owner = Owner::Unknown;
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
    }
    {
        RootDiagnosticBatch bad = good;
        bad.gaps.front().effect_proof.kind = EffectProofKind::None;
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
    }
    {
        RootDiagnosticBatch bad = good;
        bad.mode = BarrierDomainMode::Full;
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
    }
    {
        RootDiagnosticBatch bad = good;
        bad.gaps.front().fallback = GapFallback::Abort;
        BarrierLedger ledger;
        CHECK(!ledger.commit_root_diagnostic_batch(bad, &diagnostics));
    }
}

void test_b2_observation() {
    // 16-bit test becomes Opaque; B2 records it once as Transformed.
    const Bytes code = {0x55, 0x8B, 0xEC, 0x66, 0x85, 0xC0, 0x5D, 0xC3};
    const guest_ea fn = 0x70020000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    BarrierLedger ledger;
    const auto observed =
        age::engine::codegen::observe_function_action(share(analysis), 0,
                                                      &ledger);
    CHECK(observed.ok);
    CHECK(observed.revision == 1);
    const auto& entries = ledger.entries(BarrierId::B2_MachineToAction);
    CHECK(entries.size() == analysis.insns.size());
    bool saw_opaque = false;
    for (const auto& entry : entries) {
        CHECK(entry.disposition == CoverageDisposition::Transformed);
        CHECK(entry.outputs.size() == 1);
        CHECK(!entry.drop.has_value());
        CHECK(!entry.known_gap.has_value());
        if (observed.action != nullptr && entry.outputs.size() == 1 &&
            entry.outputs.front().value >= 1 &&
            entry.outputs.front().value <= observed.action->nodes.size()) {
            const auto& node =
                observed.action->nodes[entry.outputs.front().value - 1];
            if (node.kind ==
                age::engine::codegen::action::ActionKind::Opaque) {
                saw_opaque = true;
                CHECK(entry.item.source_ea == node.sources.front().ea);
            }
        }
    }
    CHECK(saw_opaque);
    const BarrierSummary summary =
        ledger.summary(BarrierId::B2_MachineToAction);
    CHECK(summary.status == BarrierStatus::Computed);
    CHECK(summary.domain_mode == BarrierDomainMode::Full);
    CHECK(summary.transformed == entries.size());
    CHECK(summary.known_gaps == 0 && summary.unaccounted == 0);
    CHECK(summary.covered == summary.transformed);
    CHECK(summary.accounted == summary.covered + summary.known_gaps);
    // No B3/B5 double accounting in M1a.
    CHECK(ledger.entries(BarrierId::B3_PrimitiveToComposite).empty());
    CHECK(ledger.entries(BarrierId::B5_ActionToOutput).empty());
    CHECK(ledger.known_gaps().empty());
    LedgerQuery query;
    query.pass = "P1.MachineToAction";
    CHECK(ledger.query(query).size() == entries.size());
    query.disposition = CoverageDisposition::Transformed;
    CHECK(ledger.query(query).size() == entries.size());
}

void test_append_validation() {
    std::vector<PassDiagnostic> diagnostics;
    // Baseline: two Transformed items.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain_two_items(), &diagnostics));
        const PassManifest manifest = ledger_manifest(false, false);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        report.coverage_items = {transformed(item0(), kLedgerPass, 1),
                                 transformed(item1(), kLedgerPass, 2)};
        const InputDomain domain = domain_two_items();
        CHECK(ledger.preflight_append(report, &domain, &diagnostics));
        std::vector<PassDiagnostic> preflight_diags;
        CHECK(ledger.preflight_append(report, nullptr, &preflight_diags) ==
              false);
        CHECK(ledger.append_committed_report(report, &domain, &diagnostics));
        const auto& entries = ledger.entries(BarrierId::B2_MachineToAction);
        CHECK(entries.size() == 2);
        const BarrierSummary summary =
            ledger.summary(BarrierId::B2_MachineToAction);
        CHECK(summary.covered == summary.transformed + summary.preserved +
                                      summary.explicit_drops);
        CHECK(summary.accounted == summary.covered + summary.known_gaps);
        // Query filters and sorting.
        LedgerQuery query;
        query.barrier = BarrierId::B2_MachineToAction;
        query.disposition = CoverageDisposition::Transformed;
        query.pass = kLedgerPass;
        const auto found = ledger.query(query);
        CHECK(found.size() == 2);
        for (std::size_t i = 1; i < found.size(); ++i) {
            CHECK(!(found[i].item < found[i - 1].item));
        }
        CHECK(ledger.known_gaps().empty());
        // Repeating the append fails.
        CHECK(!ledger.append_committed_report(report, &domain, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).size() == 2);
    }
    // ExplicitDrop: valid drop and rejections.
    {
        const PassManifest manifest = ledger_manifest(true, false);
        const InputDomain domain = domain_two_items();
        const DropDecision drop = make_drop(item0(), kLedgerPass);
        auto make_report = [&]() {
            PassReport report;
            report.manifest = manifest;
            report.ok = true;
            CoverageItem dropped = transformed(item0(), kLedgerPass, 1);
            dropped.disposition = CoverageDisposition::ExplicitDrop;
            dropped.outputs.clear();
            dropped.drop = drop;
            dropped.owner = Owner::Module03;
            report.coverage_items = {
                dropped, transformed(item1(), kLedgerPass, 2)};
            report.drop_decisions = {drop};
            return report;
        };
        {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            const PassReport report = make_report();
            CHECK(ledger.append_committed_report(report, &domain,
                                                 &diagnostics));
            const BarrierSummary summary =
                ledger.summary(BarrierId::B2_MachineToAction);
            CHECK(summary.explicit_drops == 1);
            CHECK(summary.permanent_drops == 1);
            CHECK(summary.temporary_drops == 0);
            CHECK(summary.transformed == 1);
            CHECK(summary.covered == 2);
            CHECK(summary.accounted == 2);
            LedgerQuery query;
            query.drop_reason = DropReason::Nop;
            CHECK(ledger.query(query).size() == 1);
            query.drop_lifetime = DropLifetime::Permanent;
            CHECK(ledger.query(query).size() == 1);
            query.drop_lifetime = DropLifetime::Temporary;
            CHECK(ledger.query(query).empty());
            query = LedgerQuery{};
            query.owner = Owner::Module03;
            CHECK(ledger.query(query).size() == 1);
            query.disposition = CoverageDisposition::ExplicitDrop;
            CHECK(ledger.query(query).size() == 1);
        }
        auto expect_reject = [&](auto mutate, const char* label) {
            PassReport report = make_report();
            mutate(report);
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            if (ledger.append_committed_report(report, &domain,
                                               &diagnostics)) {
                std::fprintf(stderr, "%s: expected rejection\n", label);
                ++g_failures;
            }
            CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        };
        expect_reject(
            [](PassReport& r) {
                auto& drop = r.coverage_items[0].drop.value();
                drop.evidence.kind = EvidenceKind::None;
                r.drop_decisions[0] = drop;
            },
            "drop_no_evidence");
        expect_reject(
            [](PassReport& r) {
                auto& drop = r.coverage_items[0].drop.value();
                drop.effect_proof.kind = EffectProofKind::None;
                r.drop_decisions[0] = drop;
            },
            "drop_no_proof");
        expect_reject(
            [](PassReport& r) {
                auto& drop = r.coverage_items[0].drop.value();
                drop.pass.clear();
                drop.id = age::engine::codegen::make_drop_id(
                    age::engine::codegen::DropKey{drop.barrier, drop.item,
                                                  drop.pass, drop.reason});
                r.drop_decisions[0] = drop;
            },
            "drop_no_pass");
        expect_reject(
            [](PassReport& r) { r.drop_decisions.clear(); },
            "drop_no_canonical");
        expect_reject(
            [](PassReport& r) {
                r.coverage_items[0].drop.reset();
            },
            "drop_item_missing");
        // Drop decision with NoDrop manifest.
        {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            PassReport report = make_report();
            report.manifest = ledger_manifest(true, false,
                                              age::engine::codegen::DropPolicy::NoDrop);
            CHECK(!ledger.append_committed_report(report, &domain,
                                                  &diagnostics));
            CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        }
        // Drop reason not in manifest allowed_drop_reasons.
        {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            PassReport report = make_report();
            report.manifest = ledger_manifest(false, false);
            CHECK(!ledger.append_committed_report(report, &domain,
                                                  &diagnostics));
            CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        }
    }
    // KnownGap valid and proof-policy rejections.
    {
        const PassManifest manifest = ledger_manifest(false, true);
        const InputDomain domain = domain_two_items();
        auto gap_report = [&](const KnownGap& gap) {
            PassReport report;
            report.manifest = manifest;
            report.ok = true;
            CoverageItem gapped = transformed(item0(), kLedgerPass, 1);
            gapped.disposition = CoverageDisposition::KnownGap;
            gapped.outputs.clear();
            gapped.known_gap = gap;
            gapped.owner = gap.owner;
            report.coverage_items = {
                gapped, transformed(item1(), kLedgerPass, 2)};
            report.known_gaps = {gap};
            return report;
        };
        {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            const KnownGap gap =
                make_gap(item0(), kLedgerPass,
                         GapReason::FrontendInventoryNotImplemented,
                         GapFallback::FailClosed, EffectProofKind::FailClosed);
            CHECK(ledger.append_committed_report(gap_report(gap), &domain,
                                                 &diagnostics));
            const BarrierSummary summary =
                ledger.summary(BarrierId::B2_MachineToAction);
            CHECK(summary.known_gaps == 1);
            CHECK(summary.transformed == 1);
            CHECK(summary.covered == 1);
            CHECK(summary.accounted == 2);
            const auto gaps = ledger.known_gaps();
            CHECK(gaps.size() == 1 && gaps.front().id == gap.id);
            LedgerQuery query;
            query.gap_reason = GapReason::FrontendInventoryNotImplemented;
            CHECK(ledger.query(query).size() == 1);
            query = LedgerQuery{};
            query.target_slice = "M3b";
            CHECK(ledger.query(query).size() == 1);
            query = LedgerQuery{};
            query.product_behavior = ProductBehavior::FailClosed;
            CHECK(ledger.query(query).size() == 1);
            query = LedgerQuery{};
            query.owner = Owner::Module03;
            CHECK(ledger.query(query).size() == 1);
        }
        auto expect_reject = [&](KnownGap gap, const char* label) {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            if (ledger.append_committed_report(gap_report(gap), &domain,
                                               &diagnostics)) {
                std::fprintf(stderr, "%s: expected rejection\n", label);
                ++g_failures;
            }
            CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        };
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::FailClosed,
                                    EffectProofKind::None);
            expect_reject(gap, "gap_failclosed_no_proof");
        }
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::Abort,
                                    EffectProofKind::FailClosed);
            expect_reject(gap, "gap_abort_needs_safety");
        }
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::Unsupported,
                                    EffectProofKind::SafetyProof);
            expect_reject(gap, "gap_unsupported_needs_unsupported_proof");
        }
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::Abort,
                                    EffectProofKind::SafetyProof);
            gap.product_behavior = ProductBehavior::FailClosed;
            expect_reject(gap, "gap_behavior_mismatch");
        }
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::FailClosed,
                                    EffectProofKind::FailClosed);
            gap.target_slice.clear();
            expect_reject(gap, "gap_empty_target");
        }
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::FailClosed,
                                    EffectProofKind::FailClosed);
            gap.owner = Owner::Unknown;
            expect_reject(gap, "gap_unknown_owner");
        }
        {
            KnownGap gap = make_gap(item0(), kLedgerPass,
                                    GapReason::FrontendInventoryNotImplemented,
                                    GapFallback::FailClosed,
                                    EffectProofKind::FailClosed);
            gap.recorder = "T.Other";
            expect_reject(gap, "gap_recorder_mismatch");
        }
        {
            // Valid Abort/Trap/Unsupported gaps are accepted.
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            const KnownGap abort_gap =
                make_gap(item0(), kLedgerPass, GapReason::EhConsumeNotImplemented,
                         GapFallback::Abort, EffectProofKind::SafetyProof);
            CHECK(ledger.append_committed_report(gap_report(abort_gap), &domain,
                                                 &diagnostics));
            const BarrierSummary summary =
                ledger.summary(BarrierId::B2_MachineToAction);
            CHECK(summary.known_gaps == 1 && summary.covered == 1);
        }
    }
    // Preserved forward/terminal rules.
    {
        const PassManifest manifest = ledger_manifest(false, false);
        const InputDomain domain = domain_two_items();
        auto preserved_report = [&](std::optional<BarrierId> forward,
                                    bool terminal) {
            PassReport report;
            report.manifest = manifest;
            report.ok = true;
            CoverageItem preserved = transformed(item0(), kLedgerPass, 1);
            preserved.disposition = CoverageDisposition::Preserved;
            preserved.outputs.clear();
            preserved.forward_to = forward;
            preserved.terminal_legal = terminal;
            report.coverage_items = {
                preserved, transformed(item1(), kLedgerPass, 2)};
            return report;
        };
        {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            CHECK(ledger.append_committed_report(
                preserved_report(BarrierId::B3_PrimitiveToComposite, false),
                &domain, &diagnostics));
            const BarrierSummary summary =
                ledger.summary(BarrierId::B2_MachineToAction);
            CHECK(summary.preserved == 1 && summary.covered == 2);
        }
        {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            CHECK(ledger.append_committed_report(
                preserved_report(std::nullopt, true), &domain, &diagnostics));
        }
        for (const auto& bad :
             {preserved_report(std::nullopt, false),
              preserved_report(BarrierId::B1_FunctionToMachine, false),
              preserved_report(BarrierId::B2_MachineToAction, false),
              preserved_report(BarrierId::None, false)}) {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            CHECK(!ledger.append_committed_report(bad, &domain, &diagnostics));
            CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        }
    }
    // Duplicate/out-of-domain/missing/self-unaccounted/inconsistent items.
    {
        const PassManifest manifest = ledger_manifest(false, false);
        const InputDomain domain = domain_two_items();
        auto reject = [&](PassReport report, const char* label) {
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            if (ledger.append_committed_report(report, &domain, &diagnostics)) {
                std::fprintf(stderr, "%s: expected rejection\n", label);
                ++g_failures;
            }
            CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        };
        auto base = [&]() {
            PassReport report;
            report.manifest = manifest;
            report.ok = true;
            report.coverage_items = {transformed(item0(), kLedgerPass, 1),
                                     transformed(item1(), kLedgerPass, 2)};
            return report;
        };
        {
            PassReport report = base();
            report.coverage_items.push_back(
                transformed(item0(), kLedgerPass, 1));
            reject(report, "duplicate_item");
        }
        {
            PassReport report = base();
            report.coverage_items.pop_back();  // missing declared item
            reject(report, "missing_item");
        }
        {
            PassReport report = base();
            report.coverage_items.back() =
                transformed(b2_item(0x90002000u, 0x90002099u), kLedgerPass, 2);
            reject(report, "foreign_item");
        }
        {
            PassReport report = base();
            report.coverage_items[0].disposition =
                CoverageDisposition::Unaccounted;
            report.coverage_items[0].disposer.clear();
            report.coverage_items[0].reason = UnaccountedReason::Other;
            reject(report, "pass_self_unaccounted");
        }
        {
            PassReport report = base();
            report.coverage_items[0].disposer = "T.Other";
            reject(report, "disposer_mismatch");
        }
        {
            PassReport report = base();
            report.coverage_items[0].outputs.clear();
            reject(report, "transformed_no_output");
        }
        {
            PassReport report = base();
            report.ok = false;
            reject(report, "report_not_ok");
        }
        {
            PassReport report = base();
            report.coverage_items[0].item.barrier =
                BarrierId::B1_FunctionToMachine;
            reject(report, "item_barrier_mismatch");
        }
    }
    // ExplicitDrop without a canonical record and KnownGap without record.
    {
        const InputDomain domain = domain_two_items();
        {
            const PassManifest manifest = ledger_manifest(true, false);
            const DropDecision drop = make_drop(item0(), kLedgerPass);
            PassReport report;
            report.manifest = manifest;
            report.ok = true;
            CoverageItem dropped = transformed(item0(), kLedgerPass, 1);
            dropped.disposition = CoverageDisposition::ExplicitDrop;
            dropped.outputs.clear();
            dropped.drop = drop;
            report.coverage_items = {
                dropped, transformed(item1(), kLedgerPass, 2)};
            report.drop_decisions.clear();
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            CHECK(!ledger.append_committed_report(report, &domain,
                                                  &diagnostics));
        }
        {
            const PassManifest manifest = ledger_manifest(false, true);
            PassReport report;
            report.manifest = manifest;
            report.ok = true;
            CoverageItem gapped = transformed(item0(), kLedgerPass, 1);
            gapped.disposition = CoverageDisposition::KnownGap;
            gapped.outputs.clear();
            report.coverage_items = {
                gapped, transformed(item1(), kLedgerPass, 2)};
            report.known_gaps.clear();
            BarrierLedger ledger;
            CHECK(ledger.declare_domain(domain, &diagnostics));
            CHECK(!ledger.append_committed_report(report, &domain,
                                                  &diagnostics));
        }
    }
    // Manager-computed Unaccounted append and summary relations.
    {
        BarrierLedger ledger;
        CHECK(ledger.declare_domain(domain_two_items(), &diagnostics));
        const PassManifest manifest = ledger_manifest(false, false);
        PassReport report;
        report.manifest = manifest;
        report.ok = true;
        report.coverage_items = {transformed(item0(), kLedgerPass, 1)};
        // Ledger itself rejects the incomplete report (missing item).
        const InputDomain domain = domain_two_items();
        CHECK(!ledger.append_committed_report(report, &domain, &diagnostics));
        CHECK(ledger.entries(BarrierId::B2_MachineToAction).empty());
        // Complete report for item0 only cannot be built through the pass
        // path; use append_manager_unaccounted for the remaining item.
        BarrierLedger partial;
        InputDomain single;
        single.barrier = BarrierId::B2_MachineToAction;
        single.id = InputDomainId::B2_FunctionMachineInstructions;
        single.mode = BarrierDomainMode::Full;
        single.items = {item0(), item1()};
        CHECK(partial.declare_domain(single, &diagnostics));
        // Full coverage of both items, then Unaccounted not possible for them;
        // use a fresh ledger where only one item is covered via a one-item
        // domain and the other item is appended as manager Unaccounted.
        BarrierLedger mixed;
        InputDomain one;
        one.barrier = BarrierId::B2_MachineToAction;
        one.id = InputDomainId::B2_FunctionMachineInstructions;
        one.mode = BarrierDomainMode::Full;
        one.items = {item0()};
        CHECK(mixed.declare_domain(one, &diagnostics));
        PassReport single_report;
        single_report.manifest = manifest;
        single_report.ok = true;
        single_report.coverage_items = {transformed(item0(), kLedgerPass, 1)};
        CHECK(mixed.append_committed_report(single_report, &one, &diagnostics));
        // item1 is not in the declared domain => Unaccounted append fails.
        CHECK(!mixed.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item1()},
            UnaccountedReason::NoRuleForMachineForm, &diagnostics));
        // Extend the declared domain with item1 (no entries yet) and append it
        // as manager Unaccounted. declare_domain merges the same domain id with
        // new disjoint items.
        InputDomain rest;
        rest.barrier = BarrierId::B2_MachineToAction;
        rest.id = InputDomainId::B2_FunctionMachineInstructions;
        rest.mode = BarrierDomainMode::Full;
        rest.items = {item1()};
        CHECK(mixed.declare_domain(rest, &diagnostics));
        CHECK(mixed.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item1()},
            UnaccountedReason::NoRuleForMachineForm, &diagnostics));
        const BarrierSummary summary =
            mixed.summary(BarrierId::B2_MachineToAction);
        CHECK(summary.transformed == 1);
        CHECK(summary.unaccounted == 1);
        CHECK(summary.covered == 1);
        CHECK(summary.accounted == summary.covered + summary.known_gaps);
        CHECK(summary.known_gaps == 0);
        LedgerQuery query;
        query.unaccounted_reason = UnaccountedReason::NoRuleForMachineForm;
        const auto found = mixed.query(query);
        CHECK(found.size() == 1);
        if (!found.empty()) {
            CHECK(found.front().disposition == CoverageDisposition::Unaccounted);
            CHECK(found.front().disposer.empty());
        }
        // Duplicate Unaccounted append fails.
        CHECK(!mixed.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item1()},
            UnaccountedReason::NoRuleForMachineForm, &diagnostics));
        // Invalid Unaccounted reason / undeclared barrier domain.
        CHECK(!mixed.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item1()}, UnaccountedReason::None,
            &diagnostics));
    }
    // Empty domain / empty report boundary and invalid domain declarations.
    {
        BarrierLedger ledger;
        InputDomain empty;
        empty.barrier = BarrierId::B2_MachineToAction;
        empty.id = InputDomainId::B2_FunctionMachineInstructions;
        empty.mode = BarrierDomainMode::Full;
        CHECK(ledger.declare_domain(empty, &diagnostics));
        PassReport report = PassReport{};
        report.manifest = ledger_manifest(false, false);
        report.ok = true;
        CHECK(ledger.append_committed_report(report, &empty, &diagnostics));
        const BarrierSummary summary =
            ledger.summary(BarrierId::B2_MachineToAction);
        CHECK(summary.status == BarrierStatus::Computed);
        CHECK(summary.input_items == 0);
        CHECK(summary.covered == 0 && summary.accounted == 0);
        // B0 / B3+ domains are not instantiated in M1a.
        InputDomain b0 = empty;
        b0.barrier = BarrierId::B0_InstructionToFunction;
        b0.id = InputDomainId::None;
        CHECK(!ledger.declare_domain(b0, &diagnostics));
        InputDomain wrong_mode = empty;
        wrong_mode.mode = BarrierDomainMode::RootDiagnosticOnly;
        CHECK(!ledger.declare_domain(wrong_mode, &diagnostics));
    }
}

class MissingItemPass final : public Pass {
public:
    MissingItemPass(ActionProgram program, std::vector<CoverageItem> items,
                    bool drop_last)
        : program_(std::move(program)),
          items_(std::move(items)),
          drop_last_(drop_last) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.CoverageInject";
        manifest.owner = Owner::Module03;
        manifest.barrier = BarrierId::B2_MachineToAction;
        manifest.coverage.barrier = BarrierId::B2_MachineToAction;
        manifest.coverage.input_domains = {
            InputDomainId::B2_FunctionMachineInstructions};
        CoverageObligation obligation;
        obligation.domain = InputDomainId::B2_FunctionMachineInstructions;
        obligation.kinds = {ItemKind::MachineInstruction};
        manifest.coverage.obligations = {obligation};
        manifest.coverage.drop_policy = age::engine::codegen::DropPolicy::NoDrop;
        manifest.reads_ir = {age::engine::codegen::IrKind::Machine};
        manifest.writes_ir = {age::engine::codegen::IrKind::Action};
        manifest.produces_analysis.clear();
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        result.ok = true;
        result.changed = true;
        (void)view;
        result.next_action = program_;
        result.coverage_items = items_;
        if (drop_last_ && !result.coverage_items.empty()) {
            result.coverage_items.pop_back();
        }
        return result;
    }

private:
    ActionProgram program_;
    std::vector<CoverageItem> items_;
    bool drop_last_ = false;
};

void test_manager_missing_and_dangling() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea fn = 0x70030000u;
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
    {
        // Missing item: manager fails and returns a failure report with a
        // manager-computed Unaccounted item; ledger stays untouched.
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<MissingItemPass>(
            extracted.program, extracted.coverage_items, true));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.size() == 1 && !run.executions[0].committed);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
        const PassReport& report = run.executions[0].report;
        bool saw_unaccounted = false;
        for (const CoverageItem& item : report.coverage_items) {
            if (item.disposition == CoverageDisposition::Unaccounted) {
                saw_unaccounted = true;
                CHECK(item.disposer.empty());
                CHECK(item.reason == UnaccountedReason::NoRuleForMachineForm);
            }
        }
        CHECK(saw_unaccounted);
    }
    {
        // Dangling output NodeId is rejected before any commit.
        std::vector<CoverageItem> items = extracted.coverage_items;
        CHECK(!items.empty());
        items.front().outputs.front() = NodeId{9999};
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<MissingItemPass>(
            extracted.program, items, false));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
}

}  // namespace

int main() {
    test_b1_root_batch();
    test_b2_observation();
    test_append_validation();
    test_manager_missing_and_dangling();
    if (g_failures != 0) {
        std::fprintf(stderr, "pass_ledger_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("pass_ledger_probe: %d checks passed\n", g_checks);
    return 0;
}
