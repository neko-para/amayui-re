// Module 03 M1a minimal barrier-ledger value types (design-03-m1a-action-ir §7.1).
//
// M1a-1 needs the canonical coverage/drop/gap value structs because
// P1ExtractionResult carries B2 CoverageItem values. The BarrierLedger class,
// query/summary/root-batch APIs and the D15 policy functions belong to the
// M1a-2 slice and are appended to this header there; no ledger state or logic
// is defined here (and no pass can mutate a ledger from this header).
#pragma once

#include <compare>
#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_ir.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

// Forward declarations: barrier_ledger.h must not include pass_pipeline.h
// (that header includes this one) and the M1a-2 domain enumeration only needs
// the FunctionAnalysis type in barrier_ledger.cpp.
struct FunctionAnalysis;
struct PassReport;

struct ItemKey {
    BarrierId barrier = BarrierId::None;
    ItemKind kind = ItemKind::Other;
    guest_ea function_ea = 0;
    guest_ea source_ea = 0;
    u64 ordinal = 0;  // only when necessary; B2 uses (function_ea, source_ea)
    friend auto operator<=>(const ItemKey&, const ItemKey&) = default;
    friend bool operator==(const ItemKey&, const ItemKey&) = default;
};
using ItemId = ItemKey;

struct DropKey {
    BarrierId barrier = BarrierId::None;
    ItemId item;
    PassId pass;
    DropReason reason = DropReason::Other;
    friend auto operator<=>(const DropKey&, const DropKey&) = default;
    friend bool operator==(const DropKey&, const DropKey&) = default;
};
struct DropId {
    DropKey key;
    friend auto operator<=>(const DropId&, const DropId&) = default;
    friend bool operator==(const DropId&, const DropId&) = default;
};

struct GapKey {
    BarrierId barrier = BarrierId::None;
    ItemId item;
    GapReason reason = GapReason::Other;
    std::string target_slice;
    friend auto operator<=>(const GapKey&, const GapKey&) = default;
    friend bool operator==(const GapKey&, const GapKey&) = default;
};
struct GapId {
    GapKey key;
    friend auto operator<=>(const GapId&, const GapId&) = default;
    friend bool operator==(const GapId&, const GapId&) = default;
};

enum class EffectProofKind : u8 {
    None = 0,
    NoObservableEffect,
    CoveredByOverwrite,
    Unreachable,
    FailClosed,
    SafetyProof,
    UnsupportedProof,
};

struct EffectProof {
    EffectProofKind kind = EffectProofKind::None;
    std::string detail;
    friend bool operator==(const EffectProof&, const EffectProof&) = default;
};

enum class EvidenceKind : u8 {
    None = 0,
    Padding,
    Data,
    Unreachable,
    Alignment,
    WindowExclusion,
    AbiStructural,
    ConsumedByCall,
    NoEffect,
    Other,
};

struct Evidence {
    EvidenceKind kind = EvidenceKind::None;
    std::string detail;
    friend bool operator==(const Evidence&, const Evidence&) = default;
};

struct DropDecision {
    DropId id;
    BarrierId barrier = BarrierId::None;
    PassId pass;
    ItemId item;
    Revision input_revision = 0;
    DropReason reason = DropReason::Other;
    DropLifetime lifetime = DropLifetime::Permanent;
    Owner owner = Owner::Unknown;
    std::vector<SourceRef> sources;
    Evidence evidence;
    EffectProof effect_proof;
    PolicyId policy = PolicyId::None;
    friend bool operator==(const DropDecision&, const DropDecision&) = default;
};

struct KnownGap {
    GapId id;
    PassId recorder;
    Owner owner = Owner::Unknown;
    ItemId item;
    Revision input_revision = 0;
    GapReason reason = GapReason::Other;
    std::string target_slice;
    std::string deferred_plan;
    GapFallback fallback = GapFallback::FailClosed;
    ProductBehavior product_behavior = ProductBehavior::FailClosed;
    std::vector<SourceRef> sources;
    EffectProof effect_proof;
    friend bool operator==(const KnownGap&, const KnownGap&) = default;
};

struct CoverageItem {
    BarrierId barrier = BarrierId::None;
    ItemId item;
    ItemKind kind = ItemKind::Other;
    std::vector<SourceRef> sources;
    CoverageDisposition disposition = CoverageDisposition::Unaccounted;
    PassId disposer;  // Unaccounted must be empty (passes may not self-report)
    std::vector<action::NodeId> outputs;
    std::optional<DropDecision> drop;
    std::optional<KnownGap> known_gap;
    std::optional<BarrierId> forward_to;
    bool terminal_legal = false;
    UnaccountedReason reason = UnaccountedReason::None;
    Owner owner = Owner::Unknown;
    friend bool operator==(const CoverageItem&, const CoverageItem&) = default;
};

// ---------------------------------------------------------------------------
// M1a-2 ledger state/query/D15/policy types (design §7).
// ---------------------------------------------------------------------------

struct CoverageLedgerEntry {
    BarrierId barrier = BarrierId::None;
    ItemId item;
    guest_ea function_ea = 0;
    ItemKind kind = ItemKind::Other;
    std::vector<SourceRef> sources;
    CoverageDisposition disposition = CoverageDisposition::Unaccounted;
    PassId disposer;
    std::vector<action::NodeId> outputs;
    std::optional<DropId> drop;
    // Retained for LedgerQuery::drop_lifetime/summary (the DropId key does not
    // carry the lifetime).
    std::optional<DropLifetime> drop_lifetime;
    std::optional<KnownGap> known_gap;
    std::optional<BarrierId> forward_to;
    bool terminal_legal = false;
    UnaccountedReason reason = UnaccountedReason::None;
    Owner owner = Owner::Unknown;
};

struct BarrierSummary {
    BarrierId barrier = BarrierId::None;
    BarrierStatus status = BarrierStatus::NotReached;
    BarrierDomainMode domain_mode = BarrierDomainMode::NotEnumerated;
    // Set only when the barrier was explicitly marked NotApplicable.
    std::optional<std::string> not_applicable_reason;
    std::size_t input_items = 0;
    std::size_t transformed = 0;
    std::size_t preserved = 0;
    std::size_t explicit_drops = 0;
    std::size_t temporary_drops = 0;
    std::size_t permanent_drops = 0;
    std::size_t known_gaps = 0;
    std::size_t unaccounted = 0;
    std::size_t covered = 0;   // transformed + preserved + explicit_drops
    std::size_t accounted = 0; // covered + known_gaps; Unaccounted excluded
};

enum class GenerationOutcome : u8 {
    Generated,
    GeneratedWithKnownGapFallback,
    Failed,
};

struct KnownGapFallbackMarker {
    GenerationOutcome outcome = GenerationOutcome::GeneratedWithKnownGapFallback;
    std::vector<GapId> known_gap_ids;
    ProductBehavior product_behavior = ProductBehavior::FailClosed;
    GapFallback fallback = GapFallback::FailClosed;  // must equal product_behavior
};

// D15 pure policy functions (M1a data/policy layer only; not wired to product).
GenerationOutcome outcome_for_fallback(GapFallback fallback);
bool is_clean_success(GenerationOutcome outcome);
bool validate_known_gap_policy(const KnownGap& gap, std::string* reason);

// Canonical value-key constructors (not traversal ordinals).
GapId make_gap_id(const GapKey& key);
DropId make_drop_id(const DropKey& key);

struct InputDomain {
    BarrierId barrier = BarrierId::None;
    InputDomainId id = InputDomainId::None;
    BarrierDomainMode mode = BarrierDomainMode::NotEnumerated;
    std::vector<ItemId> items;  // canonical sort, no duplicates
};

struct LedgerQuery {
    std::optional<BarrierId> barrier;
    std::optional<PassId> pass;
    std::optional<ItemId> item;
    std::optional<CoverageDisposition> disposition;
    std::optional<DropReason> drop_reason;
    std::optional<GapReason> gap_reason;
    std::optional<UnaccountedReason> unaccounted_reason;
    std::optional<Owner> owner;
    std::optional<std::string> target_slice;
    std::optional<ProductBehavior> product_behavior;
    std::optional<DropLifetime> drop_lifetime;
    // L-3: filter KnownGap entries by canonical GapId and/or fallback policy.
    std::optional<GapId> gap_id;
    std::optional<GapFallback> fallback;
};

// Root-level frontend observation owner API (not a pass, not a PassReport).
struct RootFrontendObservation {
    guest_ea root_ea = 0;
    bool analysis_failed = false;  // from the real product analyze_function result
    Revision input_revision = 0;   // M1a failed root has no Machine snapshot => 0
};

struct RootDiagnosticBatch {
    BarrierId barrier = BarrierId::B1_FunctionToMachine;
    InputDomainId domain_id = InputDomainId::B1_FrontendAnalyzeFailedRoots;
    BarrierDomainMode mode = BarrierDomainMode::RootDiagnosticOnly;
    std::vector<RootFrontendObservation> observations;  // all observed roots
    std::vector<KnownGap> gaps;  // exactly one per analysis_failed root
};

// Build the canonical root batch: only analysis_failed observations produce
// gaps / domain items; successful roots never enter the B1 root domain.
RootDiagnosticBatch make_frontend_inventory_batch(
    std::span<const RootFrontendObservation> observations);

// B2 declared machine-instruction domain for one analyzed function, in
// CFG-block -> instruction order.
std::vector<ItemId> enumerate_b2_machine_domain(
    const FunctionAnalysis& analysis);

// M1b additive domains (manager-owned enumeration from the pass-input Action):
//   - B4_CallActions: CallSite/CallArgPush/CallCleanup nodes;
//   - B4_PlanBoundActions: FrameStructure/AddressOf, plan-bound Opaque reasons,
//     and nodes whose source EA is a requires-plan frame_access or lea_fact
//     (never CallSite/CallArgPush/CallCleanup);
//   - B5_LowerableActions: every node of the pass-input Action.
// Item keys use barrier + ActionNode + function_ea + node source EA.
std::vector<ItemId> enumerate_b4_call_action_domain(
    const action::ActionProgram& program);
bool b4_plan_bound_action(const action::ActionNode& node,
                          const FunctionAnalysis& analysis);
std::vector<ItemId> enumerate_b4_plan_bound_domain(
    const FunctionAnalysis& analysis, const action::ActionProgram& program);
std::vector<ItemId> enumerate_b5_lowerable_domain(
    const action::ActionProgram& program);

class BarrierLedger {
public:
    // Owner/manager API: declare/merge an input domain. Items must be unique
    // and must not overlap already-declared items/entries for the barrier.
    // M1a instantiates only B1 (RootDiagnosticOnly) and B2 (Full).
    bool declare_domain(const InputDomain& domain,
                        std::vector<PassDiagnostic>* diagnostics);

    // Manager preflight (read-only, no ledger mutation) / no-fail append.
    bool preflight_append(const PassReport& report, const InputDomain* domain,
                          std::vector<PassDiagnostic>* diagnostics) const;
    void append_preflighted(const PassReport& report,
                            const InputDomain* domain);
    bool append_committed_report(const PassReport& report,
                                 const InputDomain* domain,
                                 std::vector<PassDiagnostic>* diagnostics);

    // Manager/owner-only explicit Unaccounted append (never exposed to passes).
    bool append_manager_unaccounted(BarrierId barrier,
                                    const std::vector<ItemId>& items,
                                    UnaccountedReason reason,
                                    std::vector<PassDiagnostic>* diagnostics);

    // M1b additive machine-visible barrier status: mark a barrier with no
    // domain/entry as NotApplicable (summary: NotApplicable/NotEnumerated,
    // zero counts, reason). Only barriers never instantiated may be marked;
    // empty reason or duplicate/conflicting marks fail.
    bool mark_barrier_not_applicable(
        BarrierId barrier, const std::string& reason,
        std::vector<PassDiagnostic>* diagnostics);
    std::optional<std::string> not_applicable_reason(
        BarrierId barrier) const;

    // M1a-2 root owner API: atomic B1 root-diagnostic domain + KnownGap commit.
    bool commit_root_diagnostic_batch(const RootDiagnosticBatch& batch,
                                      std::vector<PassDiagnostic>* diagnostics);

    std::vector<CoverageLedgerEntry> query(const LedgerQuery& query) const;
    std::vector<KnownGap> known_gaps(const LedgerQuery& query = {}) const;
    const std::vector<CoverageLedgerEntry>& entries(BarrierId barrier) const;
    BarrierSummary summary(BarrierId barrier) const;

private:
    std::map<BarrierId, std::vector<CoverageLedgerEntry>> entries_;
    std::map<std::pair<BarrierId, InputDomainId>, InputDomain> domains_;
    std::map<BarrierId, std::string> not_applicable_;
    std::vector<CoverageLedgerEntry> empty_entries_;
};

}  // namespace age::engine::codegen
