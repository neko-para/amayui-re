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

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_plan_binding.h"
#include "codegen/barrier_ledger.h"
#include "codegen/helper_catalog.h"
#include "codegen/m1a_observer.h"
#include "codegen/out_model.h"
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
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::make_m1a_helper_catalog;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::ProductBehavior;
using age::engine::codegen::RootDiagnosticBatch;
using age::engine::codegen::RootFrontendObservation;
using age::engine::codegen::UnaccountedReason;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::P7TerminalSet;
using age::engine::codegen::Pass;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::TerminalSetVersion;
using age::engine::codegen::kM1aTerminalSetVersion;
using age::engine::codegen::kM1bTerminalSetVersion;
using age::engine::codegen::make_m1a_terminal_set;
using age::engine::codegen::make_m1b_terminal_set;
using age::engine::codegen::SourceRef;
using age::engine::codegen::validate_terminal_use;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::LoweringReturnShape;
using age::engine::codegen::P7CppLoweringPass;
using age::engine::codegen::fill_function_lowering_binding;
using age::engine::codegen::kPassP7CppLowering;
using age::engine::abi::AbiClass;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::GuestAbi;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostSignature;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;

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
        // L-3: GapId / fallback filters on KnownGap entries.
        LedgerQuery by_gap;
        by_gap.gap_id = gaps.front().id;
        const auto found_gap = ledger.query(by_gap);
        CHECK(found_gap.size() == 1 && found_gap.front().known_gap.has_value() &&
              found_gap.front().known_gap->id == gaps.front().id);
        by_gap.fallback = GapFallback::FailClosed;
        CHECK(ledger.query(by_gap).size() == 1);
        by_gap.fallback = GapFallback::Abort;
        CHECK(ledger.query(by_gap).empty());
        CHECK(ledger.known_gaps(by_gap).empty());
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
        if (observed.action != nullptr && entry.outputs.size() == 1) {
            const auto* node =
                age::engine::codegen::action::action_node_by_id(
                    *observed.action, entry.outputs.front());
            if (node != nullptr &&
                node->kind ==
                    age::engine::codegen::action::ActionKind::Opaque) {
                saw_opaque = true;
                CHECK(entry.item.source_ea == node->sources.front().ea);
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
    // M1b additive machine-visible status from the observer pipeline driver:
    // B3/B7 are NotApplicable/NotEnumerated with a reason, never a zero-valued
    // Full/covered summary; M3a-1 removes the unconditional B6 NotApplicable
    // (B6 is observed from the unique writer), so an unmarked B6 stays
    // NotReached; B5 remains NotReached (no B5 pass yet).
    for (const BarrierId barrier :
         {BarrierId::B3_PrimitiveToComposite,
          BarrierId::B7_ModuleData}) {
        const BarrierSummary summary = ledger.summary(barrier);
        CHECK(summary.status == BarrierStatus::NotApplicable);
        CHECK(summary.domain_mode == BarrierDomainMode::NotEnumerated);
        CHECK(summary.input_items == 0 && summary.covered == 0 &&
              summary.accounted == 0);
        CHECK(summary.not_applicable_reason.has_value());
        CHECK(ledger.entries(barrier).empty());
    }
    CHECK(ledger.summary(BarrierId::B6_OutputToText).status ==
          BarrierStatus::NotReached);
    CHECK(ledger.summary(BarrierId::B5_ActionToOutput).status ==
          BarrierStatus::NotReached);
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
            // L-3: GapId/fallback filters work for B2 gaps too.
            LedgerQuery by_gap;
            by_gap.gap_id = gap.id;
            const auto by_id = ledger.query(by_gap);
            CHECK(by_id.size() == 1 && by_id.front().known_gap.has_value() &&
                  by_id.front().known_gap->id == gap.id);
            by_gap.fallback = GapFallback::FailClosed;
            CHECK(ledger.query(by_gap).size() == 1);
            by_gap.fallback = GapFallback::Abort;
            CHECK(ledger.query(by_gap).empty());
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
            UnaccountedReason::NoRuleForMachineForm, Owner::Module03,
            &diagnostics));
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
            UnaccountedReason::NoRuleForMachineForm, Owner::Module03,
            &diagnostics));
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
            UnaccountedReason::NoRuleForMachineForm, Owner::Module03,
            &diagnostics));
        // Invalid Unaccounted reason / undeclared barrier domain / Unknown owner.
        CHECK(!mixed.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item1()}, UnaccountedReason::None,
            Owner::Module03, &diagnostics));
        CHECK(!mixed.append_manager_unaccounted(
            BarrierId::B2_MachineToAction, {item1()},
            UnaccountedReason::NoRuleForMachineForm, Owner::Unknown,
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
                CHECK(item.reason == UnaccountedReason::PassFailed);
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

class ManagerInjectPass final : public Pass {
public:
    ManagerInjectPass(PassManifest manifest, ActionProgram program,
                      std::vector<CoverageItem> items,
                      std::vector<DropDecision> drops = {},
                      std::vector<KnownGap> gaps = {})
        : manifest_(std::move(manifest)),
          program_(std::move(program)),
          items_(std::move(items)),
          drops_(std::move(drops)),
          gaps_(std::move(gaps)) {}
    PassManifest manifest() const override { return manifest_; }
    PassResult run(const PassView& view) override {
        (void)view;
        PassResult result;
        result.ok = true;
        result.changed = true;
        result.next_action = program_;
        result.coverage_items = items_;
        result.drop_decisions = drops_;
        result.known_gaps = gaps_;
        return result;
    }

private:
    PassManifest manifest_;
    ActionProgram program_;
    std::vector<CoverageItem> items_;
    std::vector<DropDecision> drops_;
    std::vector<KnownGap> gaps_;
};

bool has_diag_code(const std::vector<PassDiagnostic>& diagnostics,
                   const char* code) {
    for (const PassDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

PassManifest manager_b2_manifest(
    const char* id, bool allow_drop, bool allow_gap,
    std::vector<ActionKind> terminal_legal = {},
    std::optional<TerminalSetVersion> terminal_version = std::nullopt) {
    PassManifest manifest;
    manifest.id = id;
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
    if (allow_drop) {
        manifest.coverage.allowed_drop_reasons = {DropReason::Nop};
    }
    if (allow_gap) {
        manifest.coverage.allowed_gap_reasons = {
            GapReason::FrontendInventoryNotImplemented};
    }
    manifest.coverage.terminal_legal = std::move(terminal_legal);
    manifest.coverage.terminal_set_version = terminal_version;
    manifest.reads_ir = {age::engine::codegen::IrKind::Machine};
    manifest.writes_ir = {age::engine::codegen::IrKind::Action};
    return manifest;
}

bool seed_old_b1_entry(BarrierLedger* ledger) {
    const std::vector<RootFrontendObservation> observations = {
        {0x90010000u, true, 0}};
    const RootDiagnosticBatch batch =
        age::engine::codegen::make_frontend_inventory_batch(observations);
    std::vector<PassDiagnostic> diagnostics;
    return ledger->commit_root_diagnostic_batch(batch, &diagnostics);
}

void test_terminal_use_helper() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea fn = 0x70050000u;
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
    const ActionProgram& program = extracted.program;
    const ActionNode* assign = nullptr;
    const ActionNode* ret = nullptr;
    for (const ActionNode& node : program.nodes) {
        if (node.kind == ActionKind::Assign) {
            assign = &node;
        }
        if (node.kind == ActionKind::Return) {
            ret = &node;
        }
    }
    CHECK(assign != nullptr && ret != nullptr);
    if (assign == nullptr || ret == nullptr) {
        return;
    }
    const P7TerminalSet terminal_set = make_m1a_terminal_set();

    auto coverage_item = [&](const ActionNode& node, const char* pass) {
        CoverageItem item;
        item.barrier = BarrierId::B2_MachineToAction;
        item.item = b2_item(fn, node.sources.front().ea);
        item.item.kind = ItemKind::ActionNode;
        item.kind = ItemKind::ActionNode;
        item.sources = node.sources;
        item.disposition = CoverageDisposition::Transformed;
        item.disposer = pass;
        item.outputs = {node.id};
        item.terminal_legal = true;
        return item;
    };

    auto check = [&](const char* label, const PassManifest& manifest,
                     const std::vector<CoverageItem>& items,
                     const P7TerminalSet* set, const ActionProgram* prog,
                     bool expect_ok, const char* expect_code) {
        std::vector<PassDiagnostic> diagnostics;
        const bool ok =
            validate_terminal_use(manifest, items, prog, set, &diagnostics);
        if (ok != expect_ok ||
            (!expect_ok && expect_code != nullptr &&
             !has_diag_code(diagnostics, expect_code))) {
            std::fprintf(stderr, "%s: validate_terminal_use ok=%d expected=%d\n",
                         label, ok ? 1 : 0, expect_ok ? 1 : 0);
            ++g_failures;
        }
        ++g_checks;
    };

    PassManifest manifest = manager_b2_manifest(
        "T.TerminalHelper", false, false, {ActionKind::Assign},
        kM1aTerminalSetVersion);
    // Legal Transformed terminal and legal Preserved terminal by source EA.
    CoverageItem transformed_item =
        coverage_item(*assign, "T.TerminalHelper");
    check("transformed_legal", manifest, {transformed_item}, &terminal_set,
          &program, true, nullptr);
    CoverageItem preserved_item = transformed_item;
    preserved_item.disposition = CoverageDisposition::Preserved;
    preserved_item.outputs.clear();
    check("preserved_legal", manifest, {preserved_item}, &terminal_set,
          &program, true, nullptr);
    // No terminal use at all never requires a terminal set.
    {
        PassManifest plain = manager_b2_manifest("T.TerminalHelper", false,
                                                 false);
        CoverageItem not_terminal = transformed_item;
        not_terminal.terminal_legal = false;
        check("no_terminal_use", plain, {not_terminal}, nullptr, &program,
              true, nullptr);
    }
    // Missing set / version / mismatch / illegal manifest kind.
    check("missing_set", manifest, {transformed_item}, nullptr, &program,
          false, "pm.terminal_set_missing");
    {
        PassManifest no_version = manifest;
        no_version.coverage.terminal_set_version.reset();
        check("missing_version", no_version, {transformed_item},
              &terminal_set, &program, false,
              "pm.terminal_set_version_missing");
    }
    {
        PassManifest mismatch = manifest;
        mismatch.coverage.terminal_set_version = TerminalSetVersion{2};
        check("version_mismatch", mismatch, {transformed_item},
              &terminal_set, &program, false, "pm.terminal_set_mismatch");
    }
    {
        PassManifest reserved_kind = manifest;
        reserved_kind.coverage.terminal_legal = {ActionKind::AbiCall};
        check("reserved_manifest_kind", reserved_kind, {transformed_item},
              &terminal_set, &program, false, "pm.terminal_illegal");
    }
    // Preserved kind AbiCall (reserved in the M1a set) fails.
    {
        PassManifest abicall = manifest;
        abicall.coverage.terminal_legal = {ActionKind::Assign,
                                           ActionKind::AbiCall};
        check("preserved_reserved_kind", abicall, {preserved_item},
              &terminal_set, &program, false, "pm.terminal_illegal");
    }
    // Transformed output kind not in the manifest terminal_legal list.
    {
        PassManifest return_only = manager_b2_manifest(
            "T.TerminalHelper", false, false, {ActionKind::Return},
            kM1aTerminalSetVersion);
        check("transformed_kind_not_manifest", return_only,
              {transformed_item}, &terminal_set, &program, false,
              "pm.terminal_illegal");
    }
    // Preserved item kind must be ActionNode.
    {
        CoverageItem bad_kind = preserved_item;
        bad_kind.kind = ItemKind::MachineInstruction;
        check("preserved_not_actionnode", manifest, {bad_kind},
              &terminal_set, &program, false, "pm.terminal_illegal");
    }
    // Preserved source EA must resolve to exactly one node.
    {
        CoverageItem missing = preserved_item;
        missing.item.source_ea = fn + 0x9000u;
        check("preserved_source_missing", manifest, {missing},
              &terminal_set, &program, false, "pm.terminal_illegal");
        ActionProgram duplicate = program;
        for (ActionNode& node : duplicate.nodes) {
            if (node.kind == ActionKind::Return) {
                node.sources.push_back(
                    age::engine::codegen::SourceRef{
                        assign->sources.front().ea, 1});
                break;
            }
        }
        check("preserved_source_multi", manifest, {preserved_item},
              &terminal_set, &duplicate, false, "pm.terminal_illegal");
    }
    // Other dispositions with terminal_legal=true fail closed.
    {
        CoverageItem dropped = transformed_item;
        dropped.disposition = CoverageDisposition::ExplicitDrop;
        dropped.outputs.clear();
        check("terminal_other_disposition", manifest, {dropped},
              &terminal_set, &program, false, "pm.terminal_illegal");
    }
    // M1b terminal set v2: AbiCall is legal (manifest/both legal kinds and a
    // Preserved AbiCall node by source EA); the same manifest/version with the
    // M1a v1 set stays a version mismatch, and a v1 manifest version with the
    // v2 set also fails closed.
    {
        ActionProgram abicall_program = program;
        guest_ea abicall_ea = 0;
        for (ActionNode& node : abicall_program.nodes) {
            if (node.kind == ActionKind::Return) {
                node.kind = ActionKind::AbiCall;
                abicall_ea = node.sources.front().ea;
                break;
            }
        }
        CHECK(abicall_ea != 0);
        if (abicall_ea == 0) {
            return;
        }
        const P7TerminalSet m1b_set = make_m1b_terminal_set();
        PassManifest m1b_manifest = manager_b2_manifest(
            "T.TerminalM1b", false, false, {ActionKind::AbiCall},
            kM1bTerminalSetVersion);
        CoverageItem m1b_item;
        m1b_item.barrier = BarrierId::B2_MachineToAction;
        m1b_item.item = b2_item(fn, abicall_ea);
        m1b_item.item.kind = ItemKind::ActionNode;
        m1b_item.kind = ItemKind::ActionNode;
        m1b_item.sources = {SourceRef{abicall_ea, 1}};
        m1b_item.disposition = CoverageDisposition::Preserved;
        m1b_item.disposer = "T.TerminalM1b";
        m1b_item.terminal_legal = true;
        check("m1b_preserved_abicall", m1b_manifest, {m1b_item}, &m1b_set,
              &abicall_program, true, nullptr);
        check("m1b_manifest_m1a_set", m1b_manifest, {m1b_item}, &terminal_set,
              &abicall_program, false, "pm.terminal_set_mismatch");
        PassManifest old_version = m1b_manifest;
        old_version.coverage.terminal_set_version = kM1aTerminalSetVersion;
        check("m1b_set_old_manifest_version", old_version, {m1b_item},
              &m1b_set, &abicall_program, false, "pm.terminal_set_mismatch");
    }
}

class M1bDomainPass final : public Pass {
public:
    M1bDomainPass(BarrierId barrier, InputDomainId domain, ItemKind kind)
        : barrier_(barrier), domain_(domain), kind_(kind) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.M1bDomain";
        manifest.owner = Owner::Module03;
        manifest.kind = age::engine::codegen::PassKind::Transform;
        manifest.barrier = barrier_;
        manifest.coverage.barrier = barrier_;
        manifest.coverage.input_domains = {domain_};
        CoverageObligation obligation;
        obligation.domain = domain_;
        obligation.kinds = {kind_};
        manifest.coverage.obligations = {obligation};
        manifest.coverage.drop_policy =
            age::engine::codegen::DropPolicy::NoDrop;
        manifest.reads_ir = {age::engine::codegen::IrKind::Machine,
                             age::engine::codegen::IrKind::Action};
        manifest.writes_ir = {age::engine::codegen::IrKind::Action};
        return manifest;
    }
    PassResult run(const PassView& view) override {
        (void)view;
        PassResult result;
        result.ok = true;
        result.changed = false;
        return result;
    }

private:
    BarrierId barrier_ = BarrierId::None;
    InputDomainId domain_ = InputDomainId::None;
    ItemKind kind_ = ItemKind::ActionNode;
};

void test_m1b_b4_b5_domains_and_not_applicable() {
    // B3/B6/B7 machine-visible NotApplicable/NotEnumerated status (no domain,
    // no entries, explicit reason; unmarked barriers stay NotReached).
    {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        CHECK(ledger.mark_barrier_not_applicable(
            BarrierId::B3_PrimitiveToComposite, "no P2/Composite", &diagnostics));
        CHECK(ledger.mark_barrier_not_applicable(
            BarrierId::B7_ModuleData, "product ModuleProgram is empty",
            &diagnostics));
        // M3a-1 (M1/M15): B6 has an implemented writer/domain and cannot be
        // marked NotApplicable.
        CHECK(!ledger.mark_barrier_not_applicable(
            BarrierId::B6_OutputToText, "no node-level text lowering",
            &diagnostics));
        for (const BarrierId barrier :
             {BarrierId::B3_PrimitiveToComposite,
              BarrierId::B7_ModuleData}) {
            const BarrierSummary summary = ledger.summary(barrier);
            CHECK(summary.status == BarrierStatus::NotApplicable);
            CHECK(summary.domain_mode == BarrierDomainMode::NotEnumerated);
            CHECK(summary.input_items == 0 && summary.covered == 0 &&
                  summary.accounted == 0);
            CHECK(summary.not_applicable_reason.has_value());
            CHECK(ledger.not_applicable_reason(barrier).has_value());
            CHECK(ledger.entries(barrier).empty());
        }
        CHECK(ledger.summary(BarrierId::B5_ActionToOutput).status ==
              BarrierStatus::NotReached);
        CHECK(!ledger.mark_barrier_not_applicable(
            BarrierId::B3_PrimitiveToComposite, "duplicate", &diagnostics));
        CHECK(!ledger.mark_barrier_not_applicable(BarrierId::B2_MachineToAction,
                                                  "", &diagnostics));
        // A marked barrier cannot accept a domain or Unaccounted items.
        InputDomain b3;
        b3.barrier = BarrierId::B3_PrimitiveToComposite;
        b3.mode = BarrierDomainMode::Full;
        CHECK(!ledger.declare_domain(b3, &diagnostics));
    }
    // Manager/owner Unaccounted append is now instantiated for B4/B5 with the
    // domain-appropriate reasons.
    {
        BarrierLedger ledger;
        std::vector<PassDiagnostic> diagnostics;
        ItemId item4;
        item4.barrier = BarrierId::B4_CallSiteAndPlan;
        item4.kind = ItemKind::ActionNode;
        item4.function_ea = 0x70031000u;
        item4.source_ea = 0x70031001u;
        InputDomain domain4;
        domain4.barrier = BarrierId::B4_CallSiteAndPlan;
        domain4.id = InputDomainId::B4_CallActions;
        domain4.mode = BarrierDomainMode::Full;
        domain4.items = {item4};
        CHECK(ledger.declare_domain(domain4, &diagnostics));
        CHECK(ledger.append_manager_unaccounted(
            BarrierId::B4_CallSiteAndPlan, {item4},
            UnaccountedReason::PlanMissing, Owner::Module03, &diagnostics));
        const BarrierSummary summary4 =
            ledger.summary(BarrierId::B4_CallSiteAndPlan);
        CHECK(summary4.status == BarrierStatus::Computed);
        CHECK(summary4.domain_mode == BarrierDomainMode::Full);
        CHECK(summary4.input_items == 1);
        CHECK(summary4.unaccounted == 1);
        CHECK(summary4.covered == 0 && summary4.accounted == 0);

        ItemId item5;
        item5.barrier = BarrierId::B5_ActionToOutput;
        item5.kind = ItemKind::ActionNode;
        item5.function_ea = 0x70031000u;
        item5.source_ea = 0x70031002u;
        InputDomain domain5;
        domain5.barrier = BarrierId::B5_ActionToOutput;
        domain5.id = InputDomainId::B5_LowerableActions;
        domain5.mode = BarrierDomainMode::Full;
        domain5.items = {item5};
        CHECK(ledger.declare_domain(domain5, &diagnostics));
        CHECK(ledger.append_manager_unaccounted(
            BarrierId::B5_ActionToOutput, {item5},
            UnaccountedReason::NoRuleForMachineForm, Owner::Module03,
            &diagnostics));
        const BarrierSummary summary5 =
            ledger.summary(BarrierId::B5_ActionToOutput);
        CHECK(summary5.unaccounted == 1);
        CHECK(ledger.entries(BarrierId::B5_ActionToOutput).front().reason ==
              UnaccountedReason::NoRuleForMachineForm);
    }
    // Manager B4_CallActions domain: enumerated from the pass-input Action and
    // missing dispositions fail closed with PlanMissing (not the B2 reason).
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xE8,
                            0x02, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        const guest_ea fn = 0x70032000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, fn, &analysis)) {
            return;
        }
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<M1bDomainPass>(
            BarrierId::B4_CallSiteAndPlan, InputDomainId::B4_CallActions,
            ItemKind::ActionNode));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag_code(run.diagnostics, "pm.coverage_missing"));
        CHECK(run.executions.size() == 2);
        if (run.executions.size() == 2) {
            int unaccounted = 0;
            for (const CoverageItem& item :
                 run.executions[1].report.coverage_items) {
                if (item.disposition == CoverageDisposition::Unaccounted) {
                    ++unaccounted;
                    CHECK(item.reason == UnaccountedReason::PassFailed);
                }
            }
            CHECK(unaccounted == 1);
        }
        CHECK(manager.ledger()
                  .entries(BarrierId::B4_CallSiteAndPlan)
                  .empty());
    }
    // Manager B5_LowerableActions domain: every pass-input Action node is an
    // item; a missing disposition fails closed with NoRuleForMachineForm.
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
        const guest_ea fn = 0x70033000u;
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
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<M1bDomainPass>(
            BarrierId::B5_ActionToOutput, InputDomainId::B5_LowerableActions,
            ItemKind::ActionNode));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag_code(run.diagnostics, "pm.coverage_missing"));
        if (run.executions.size() == 2) {
            int unaccounted = 0;
            for (const CoverageItem& item :
                 run.executions[1].report.coverage_items) {
                if (item.disposition == CoverageDisposition::Unaccounted) {
                    ++unaccounted;
                    CHECK(item.reason == UnaccountedReason::PassFailed);
                }
            }
            CHECK(static_cast<std::size_t>(unaccounted) ==
                  extracted.program.nodes.size());
        }
        CHECK(manager.ledger()
                  .entries(BarrierId::B5_ActionToOutput)
                  .empty());
    }
}

void test_manager_terminal_and_ledger_negatives() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea fn = 0x70051000u;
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
    auto base_items = [&](const char* pass_id) {
        std::vector<CoverageItem> items = extracted.coverage_items;
        for (CoverageItem& item : items) {
            item.disposer = pass_id;
        }
        return items;
    };
    auto expect_failure = [&](const char* label, const char* expect_code,
                              PassManifest manifest,
                              std::vector<CoverageItem> items,
                              std::vector<DropDecision> drops = {},
                              std::vector<KnownGap> gaps = {},
                              std::shared_ptr<const P7TerminalSet> terminal =
                                  nullptr) {
        BarrierLedger ledger;
        CHECK(seed_old_b1_entry(&ledger));
        const std::size_t old_b1 =
            ledger.entries(BarrierId::B1_FunctionToMachine).size();
        CHECK(old_b1 != 0);
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.ledger = &ledger;
        inputs.terminal_set = std::move(terminal);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<ManagerInjectPass>(
            manifest, extracted.program, std::move(items), std::move(drops),
            std::move(gaps)));
        PassManagerResult run = manager.run();
        if (run.ok || !has_diag_code(run.diagnostics, expect_code)) {
            std::fprintf(stderr, "%s: expected %s\n", label, expect_code);
            for (const PassDiagnostic& diagnostic : run.diagnostics) {
                std::fprintf(stderr, "  diag %s: %s\n",
                             diagnostic.code.c_str(),
                             diagnostic.reason.c_str());
            }
            ++g_failures;
        }
        ++g_checks;
        CHECK(run.revision == 0);
        CHECK(run.executions.empty() ||
              !run.executions.back().committed);
        CHECK(manager.analyses().size() == 0);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
        CHECK(manager.ledger()
                  .entries(BarrierId::B1_FunctionToMachine)
                  .size() == old_b1);
    };

    // Terminal manager-level: valid B2 pass with a terminal_legal Return item.
    {
        const char* pass_id = "T.TerminalValid";
        PassManifest manifest = manager_b2_manifest(
            pass_id, false, false, {ActionKind::Return},
            kM1aTerminalSetVersion);
        std::vector<CoverageItem> items = base_items(pass_id);
        for (CoverageItem& item : items) {
            if (item.outputs.size() != 1) {
                continue;
            }
            const ActionNode* node =
                age::engine::codegen::action::action_node_by_id(
                    extracted.program, item.outputs.front());
            if (node != nullptr && node->kind == ActionKind::Return) {
                item.terminal_legal = true;
            }
        }
        BarrierLedger ledger;
        CHECK(seed_old_b1_entry(&ledger));
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.ledger = &ledger;
        inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            make_m1a_terminal_set());
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<ManagerInjectPass>(
            manifest, extracted.program, items));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.executions.size() == 1 && run.executions[0].committed);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .size() == items.size());
        CHECK(manager.ledger()
                  .entries(BarrierId::B1_FunctionToMachine)
                  .size() == 1);
    }
    // Manifest terminal_legal set but no terminal_legal item: still needs the
    // frozen set/version/kind and the pass commits normally.
    {
        const char* pass_id = "T.TerminalManifestOnly";
        PassManifest manifest = manager_b2_manifest(
            pass_id, false, false, {ActionKind::Return},
            kM1aTerminalSetVersion);
        std::vector<CoverageItem> items = base_items(pass_id);
        BarrierLedger ledger;
        CHECK(seed_old_b1_entry(&ledger));
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.ledger = &ledger;
        inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            make_m1a_terminal_set());
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<ManagerInjectPass>(
            manifest, extracted.program, items));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.executions.size() == 1 && run.executions[0].committed);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .size() == items.size());
    }
    // Missing set / version mismatch / illegal manifest kind: validate_pipeline
    // fails before any execution or commit; old B1 entry stays.
    {
        const char* pass_id = "T.TerminalNoSet";
        std::vector<CoverageItem> items = base_items(pass_id);
        for (CoverageItem& item : items) {
            if (item.outputs.size() == 1) {
                const ActionNode* node =
                    age::engine::codegen::action::action_node_by_id(
                        extracted.program, item.outputs.front());
                if (node != nullptr && node->kind == ActionKind::Return) {
                    item.terminal_legal = true;
                }
            }
        }
        PassManifest manifest = manager_b2_manifest(
            pass_id, false, false, {ActionKind::Return},
            kM1aTerminalSetVersion);
        expect_failure("terminal_missing_set", "pm.terminal_set_missing",
                       manifest, items, {}, {}, nullptr);
        // Version mismatch.
        PassManifest mismatch = manifest;
        mismatch.coverage.terminal_set_version = TerminalSetVersion{2};
        expect_failure("terminal_version_mismatch",
                       "pm.terminal_set_mismatch", mismatch, items, {}, {},
                       std::make_shared<const P7TerminalSet>(
                           make_m1a_terminal_set()));
        // Illegal manifest kind.
        PassManifest illegal = manifest;
        illegal.coverage.terminal_legal = {ActionKind::AbiCall};
        expect_failure("terminal_illegal_kind", "pm.terminal_illegal",
                       illegal, items, {}, {},
                       std::make_shared<const P7TerminalSet>(
                           make_m1a_terminal_set()));
        // Valid pipeline, but the terminal item's node kind is not legal.
        std::vector<CoverageItem> wrong_items = base_items(pass_id);
        for (CoverageItem& item : wrong_items) {
            if (item.outputs.size() == 1) {
                const ActionNode* node =
                    age::engine::codegen::action::action_node_by_id(
                        extracted.program, item.outputs.front());
                if (node != nullptr && node->kind == ActionKind::Assign) {
                    item.terminal_legal = true;
                }
            }
        }
        expect_failure("terminal_item_kind_illegal", "pm.terminal_illegal",
                       manifest, wrong_items, {}, {},
                       std::make_shared<const P7TerminalSet>(
                           make_m1a_terminal_set()));
    }

    // Manager-level illegal drop / gap / duplicates / out-of-domain items.
    {
        const char* pass_id = "T.ManagerDrop";
        std::vector<CoverageItem> items = base_items(pass_id);
        DropDecision drop = make_drop(items.front().item, pass_id,
                                      DropReason::Nop);
        drop.evidence.kind = EvidenceKind::None;
        items.front().disposition = CoverageDisposition::ExplicitDrop;
        items.front().outputs.clear();
        items.front().drop = drop;
        items.front().owner = Owner::Module03;
        expect_failure("manager_drop_invalid", "ledger.drop_invalid",
                       manager_b2_manifest(pass_id, true, false), items,
                       {drop});
    }
    {
        const char* pass_id = "T.ManagerDropReason";
        std::vector<CoverageItem> items = base_items(pass_id);
        DropDecision drop = make_drop(items.front().item, pass_id,
                                      DropReason::Other);
        items.front().disposition = CoverageDisposition::ExplicitDrop;
        items.front().outputs.clear();
        items.front().drop = drop;
        items.front().owner = Owner::Module03;
        expect_failure("manager_drop_reason", "ledger.drop_reason_not_allowed",
                       manager_b2_manifest(pass_id, true, false), items,
                       {drop});
    }
    {
        const char* pass_id = "T.ManagerGap";
        std::vector<CoverageItem> items = base_items(pass_id);
        KnownGap gap = make_gap(
            items.front().item, pass_id,
            GapReason::FrontendInventoryNotImplemented, GapFallback::FailClosed,
            EffectProofKind::None);
        items.front().disposition = CoverageDisposition::KnownGap;
        items.front().outputs.clear();
        items.front().known_gap = gap;
        items.front().owner = gap.owner;
        expect_failure("manager_gap_invalid", "ledger.gap_invalid",
                       manager_b2_manifest(pass_id, false, true), items, {},
                       {gap});
    }
    {
        const char* pass_id = "T.ManagerDuplicateItem";
        std::vector<CoverageItem> items = base_items(pass_id);
        items.push_back(items.front());
        expect_failure("manager_duplicate_item",
                       "ledger.duplicate_disposition",
                       manager_b2_manifest(pass_id, false, false), items);
    }
    {
        const char* pass_id = "T.ManagerDuplicateDrop";
        std::vector<CoverageItem> items = base_items(pass_id);
        DropDecision drop = make_drop(items.front().item, pass_id,
                                      DropReason::Nop);
        items.front().disposition = CoverageDisposition::ExplicitDrop;
        items.front().outputs.clear();
        items.front().drop = drop;
        items.front().owner = Owner::Module03;
        expect_failure("manager_duplicate_drop", "ledger.drop_duplicate",
                       manager_b2_manifest(pass_id, true, false), items,
                       {drop, drop});
    }
    {
        const char* pass_id = "T.ManagerDuplicateGap";
        std::vector<CoverageItem> items = base_items(pass_id);
        KnownGap gap = make_gap(
            items.front().item, pass_id,
            GapReason::FrontendInventoryNotImplemented, GapFallback::FailClosed,
            EffectProofKind::FailClosed);
        items.front().disposition = CoverageDisposition::KnownGap;
        items.front().outputs.clear();
        items.front().known_gap = gap;
        items.front().owner = gap.owner;
        expect_failure("manager_duplicate_gap", "ledger.gap_duplicate",
                       manager_b2_manifest(pass_id, false, true), items, {},
                       {gap, gap});
    }
    {
        const char* pass_id = "T.ManagerForeign";
        std::vector<CoverageItem> items = base_items(pass_id);
        CoverageItem foreign = transformed(
            b2_item(fn, fn + 0x9000u), pass_id,
            extracted.program.nodes.front().id.value);
        items.push_back(foreign);
        expect_failure("manager_item_not_in_domain",
                       "ledger.item_not_in_domain",
                       manager_b2_manifest(pass_id, false, false), items);
    }
}

void test_p7_lower_output_slot_real_pipeline() {
    const auto make_binding = [](const GuestAbi& abi,
                                 const HostSignature& host,
                                 const std::string& symbol) {
        FunctionLoweringBinding binding;
        binding.symbol = symbol;
        binding.function_name = symbol.substr(symbol.rfind("::") + 2);
        binding.local_registers = {0, 1, 2, 3, 6, 7};
        binding.return_shape = LoweringReturnShape::I32;
        binding.abi_ret_imm_bytes = abi.cleanup.ret_imm_bytes;
        std::string error;
        CHECK(fill_function_lowering_binding(abi, host, &binding, &error));
        return binding;
    };
    const auto make_abi = []() {
        GuestAbi abi;
        abi.arg_area_mode = ArgAreaMode::Direct;
        abi.params_count = 0;
        abi.ret.kind = RetKind::I32;
        abi.ret.value_cls = AbiClass::I32;
        abi.ret.regs = RegSet::of(Reg::EAX);
        abi.ret.width_bits = 32;
        abi.cleanup.owner = CleanupOwner::Caller;
        abi.cleanup.ret_imm_bytes = 0;
        abi.cleanup.unique_ret = true;
        abi.cleanup.normal_ret_count = 1;
        return abi;
    };
    // Success: P6's committed B5 terminal coverage stays visible and P7 (the
    // terminal Lower pass) sets the manager output without changing revision.
    {
        const guest_ea fn = 0x70052000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, fn, &analysis)) {
            return;
        }
        const GuestAbi abi = make_abi();
        HostSignature host;
        AbiLoweringError lower_error;
        CHECK(age::engine::abi::lower_guest_abi(abi, HostAbiContract{}, &host,
                                                &lower_error));
        const std::string symbol =
            "age::engine::generated::lift_fn_1_70052000";
        const FunctionLoweringBinding binding =
            make_binding(abi, host, symbol);
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.policy =
            std::make_shared<const PolicySnapshot>(PolicySnapshot{});
        inputs.helpers =
            std::make_shared<const HelperCatalog>(make_m1a_helper_catalog());
        inputs.terminal_set =
            std::make_shared<const P7TerminalSet>(make_m1b_terminal_set());
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        inputs.plans = std::make_shared<const age::engine::codegen::PlanView>(
            age::engine::codegen::PlanView{});
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P6HelperSelectionPass>());
        manager.add_pass(std::make_unique<P7CppLoweringPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.output != nullptr);
        if (run.output != nullptr) {
            CHECK(run.output->symbol == symbol);
        }
        const age::engine::codegen::BarrierSummary b5 =
            manager.ledger().summary(BarrierId::B5_ActionToOutput);
        CHECK(b5.status == BarrierStatus::Computed);
        CHECK(b5.domain_mode == BarrierDomainMode::Full);
        CHECK(b5.preserved > 0);
        CHECK(b5.unaccounted == 0);
        CHECK(b5.known_gaps == 0);
        CHECK(manager.analyses().size() == 5);
        bool saw_p7 = false;
        for (const auto& execution : run.executions) {
            if (execution.pass != kPassP7CppLowering) {
                continue;
            }
            saw_p7 = true;
            CHECK(execution.committed);
            CHECK((execution.report.analysis_reads ==
                   std::vector<age::engine::codegen::AnalysisId>{
                       age::engine::codegen::AnalysisId::ActionLoweringPlan,
                       age::engine::codegen::AnalysisId::ActionLoweringFlags}));
        }
        CHECK(saw_p7);
    }
    // Failure: P6 commits B5, P7 fails the ret-imm check and never sets output.
    {
        const guest_ea fn = 0x70053000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x5D, 0xC2, 0x04, 0x00};
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, fn, &analysis)) {
            return;
        }
        const GuestAbi abi = make_abi();
        HostSignature host;
        AbiLoweringError lower_error;
        CHECK(age::engine::abi::lower_guest_abi(abi, HostAbiContract{}, &host,
                                                &lower_error));
        const std::string symbol =
            "age::engine::generated::lift_fn_1_70053000";
        const FunctionLoweringBinding binding =
            make_binding(abi, host, symbol);
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.policy =
            std::make_shared<const PolicySnapshot>(PolicySnapshot{});
        inputs.helpers =
            std::make_shared<const HelperCatalog>(make_m1a_helper_catalog());
        inputs.terminal_set =
            std::make_shared<const P7TerminalSet>(make_m1b_terminal_set());
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        inputs.plans = std::make_shared<const age::engine::codegen::PlanView>(
            age::engine::codegen::PlanView{});
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P6HelperSelectionPass>());
        manager.add_pass(std::make_unique<P7CppLoweringPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(!manager.ledger()
                   .entries(BarrierId::B5_ActionToOutput)
                   .empty());
        bool saw_p6 = false;
        bool saw_p7 = false;
        for (const auto& execution : run.executions) {
            if (execution.pass == "P6.HelperSelection") {
                saw_p6 = true;
                CHECK(execution.committed);
            }
            if (execution.pass == kPassP7CppLowering) {
                saw_p7 = true;
                CHECK(!execution.committed);
            }
        }
        CHECK(saw_p6);
        CHECK(saw_p7);
        CHECK(!run.diagnostics.empty());
        if (!run.diagnostics.empty()) {
            CHECK(run.diagnostics.front().code == "gen.layout_mismatch");
            CHECK(run.diagnostics.front().form == "function_ret_imm");
        }
    }
}

}  // namespace

int main() {
    test_b1_root_batch();
    test_b2_observation();
    test_append_validation();
    test_manager_missing_and_dangling();
    test_terminal_use_helper();
    test_m1b_b4_b5_domains_and_not_applicable();
    test_manager_terminal_and_ledger_negatives();
    test_p7_lower_output_slot_real_pipeline();
    if (g_failures != 0) {
        std::fprintf(stderr, "pass_ledger_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("pass_ledger_probe: %d checks passed\n", g_checks);
    return 0;
}
