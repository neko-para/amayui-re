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
#include "codegen/b3_test_profile.h"
#include "codegen/out_trace.h"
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
    // M3a-1 additive: B6 canonical OutNodePath; empty for every other barrier.
    OutNodePath path;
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

// EffectProofKind/EffectProof are the neutral D15 values defined once in
// generation_fallback.h (included via pass_types.h).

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
    // M3a-2a additive provenance: the policy that supplied the recorded
    // fallback rule (None when no policy rule was involved).
    PolicyId policy = PolicyId::None;
    friend bool operator==(const KnownGap&, const KnownGap&) = default;
};

// M3a-1 additive: non-Action coverage outputs (B0/B1/B6/B7). Action barriers
// (B2/B4/B5) keep using CoverageItem::outputs + the Action snapshot; for every
// Transformed item exactly one of outputs / output_refs is the canonical form.
enum class CoverageOutputKind : u8 {
    ActionNode,
    MachineCandidate,
    MachineIrMember,
    FunctionObligation,
    FunctionSlice,
    OutNode,
    TextRange,
    DataObject,
    OutputRoot,
};

struct CoverageOutputRef {
    CoverageOutputKind kind = CoverageOutputKind::OutNode;
    action::NodeId action_node;
    ItemId item;
    OutNodePath out_node_path;
    std::optional<OutputTextRange> text_range;
    DataId data;
    SourceRef source;
    friend bool operator==(const CoverageOutputRef&,
                           const CoverageOutputRef&) = default;
};

struct CoverageItem {
    BarrierId barrier = BarrierId::None;
    ItemId item;
    ItemKind kind = ItemKind::Other;
    std::vector<SourceRef> sources;
    CoverageDisposition disposition = CoverageDisposition::Unaccounted;
    PassId disposer;  // Unaccounted must be empty (passes may not self-report)
    std::vector<action::NodeId> outputs;
    std::vector<CoverageOutputRef> output_refs;  // M3a-1 non-Action outputs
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
    std::vector<CoverageOutputRef> output_refs;  // M3a-1 additive
    std::optional<DropId> drop;
    // M3a-1 additive: the full canonical DropDecision so the sidecar can
    // serialize reason/lifetime/owner/sources/evidence/effect_proof/policy.
    std::optional<DropDecision> drop_decision;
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
    // M3a-1 descriptive only (never a gate): true only for a Full barrier whose
    // declared domain is fully committed with no uncommitted observation.
    bool domain_complete = false;
};

// GenerationOutcome/KnownGapFallbackMarker/outcome_for_fallback/is_clean_success
// are the neutral D15 values defined once in generation_fallback.h.

// D15 pure policy function (M1a data/policy layer; P6 records KnownGaps).
bool validate_known_gap_policy(const KnownGap& gap, std::string* reason);

// Canonical value-key constructors (not traversal ordinals).
GapId make_gap_id(const GapKey& key);
DropId make_drop_id(const DropKey& key);

// ---------------------------------------------------------------------------
// M3a-1 canonical barrier registry (design-03-m3-coverage §3.2, M15).
// The single BarrierSpec table is the only whitelist source for barrier
// mode/domain validity, root/inventory/output batch eligibility, manager
// Unaccounted eligibility and NotApplicable status. Ledger/observer/sidecar
// code must derive these rules from this table rather than keeping a second
// hard-coded barrier list.
// ---------------------------------------------------------------------------
struct BarrierSpec {
    BarrierId id = BarrierId::None;
    const char* name = "";
    Scope scope = Scope::Function;
    std::vector<PassId> pass_group;
    std::vector<std::string> observers;
    InputDomainId domain = InputDomainId::None;
    // Additional domains for one barrier (B4 has two mutually exclusive
    // domains); empty for every other barrier.
    std::vector<InputDomainId> extra_domains;
    const char* input_domain_rule = "";
    std::vector<BarrierDomainMode> allowed_modes;
    bool supports_root_batch = false;
    bool supports_inventory_batch = false;
    bool supports_output_batch = false;
    bool supports_manager_unaccounted = false;
    bool supports_not_applicable = false;
    // True only for the Action barriers (B2/B4/B5): Transformed outputs are
    // Action NodeIds checked against the Action snapshot. Non-Action barriers
    // use CoverageItem::output_refs and never the Action snapshot.
    bool uses_action_outputs = false;
    // Deterministic default machine-visible reason for NotApplicable barriers.
    const char* default_not_applicable_reason = "";
    // Default owner for manager/owner-computed dispositions when a manifest or
    // owner batch does not provide one (never Unknown).
    Owner default_owner = Owner::Module03;
    std::vector<DropReason> allowed_drops;
    std::vector<GapReason> allowed_gaps;
    std::vector<action::ActionKind> legal_terminal;
    // M3b-2 additive per-domain mode eligibility. When a domain has entries
    // here, barrier_spec_has_mode checks only those modes (the barrier-level
    // allowed_modes remains the root/default rule). B0/B1 root diagnostic
    // domains stay RootDiagnosticOnly while their candidate domains are Full.
    std::vector<std::pair<InputDomainId, BarrierDomainMode>> domain_modes;
};

std::span<const BarrierSpec> barrier_specs();
const BarrierSpec* find_barrier_spec(BarrierId barrier);
BarrierId barrier_for_input_domain(InputDomainId domain);
bool barrier_mode_allowed(const BarrierSpec& spec, BarrierDomainMode mode);
bool barrier_spec_has_mode(BarrierId barrier, InputDomainId domain,
                           BarrierDomainMode mode);

// Canonical enum-name text used by the canonical item/gap ids and sidecar
// (stable English names, never numeric enum order).
const char* barrier_name(BarrierId barrier);
const char* barrier_scope_name(Scope scope);
const char* barrier_status_name(BarrierStatus status);
const char* barrier_domain_mode_name(BarrierDomainMode mode);
const char* item_kind_name(ItemKind kind);
const char* gap_reason_name(GapReason reason);
const char* unaccounted_reason_name(UnaccountedReason reason);
const char* drop_reason_name(DropReason reason);
const char* drop_lifetime_name(DropLifetime lifetime);
const char* coverage_disposition_name(CoverageDisposition disposition);
const char* coverage_output_kind_name(CoverageOutputKind kind);
const char* owner_name(Owner owner);
const char* gap_fallback_name(GapFallback fallback);

// L-r2-3 canonical text GapId/item key. Fixed field names, fixed order, enum
// names, fixed 16-digit lowercase hex EAs and length-prefixed raw UTF-8 text
// make the encoding injective and stably sortable. The marker, sidecar and
// items must all use this one encoder.
std::string gap_id_text(const GapId& id);
std::string item_id_text(const ItemId& item);
std::string drop_id_text(const DropId& id);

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

// M3a-1 additive B0 root owner batch (design-03-m3-coverage §3.4/M3): every
// selected closure root is a FunctionCandidate item with a root-level KnownGap
// (recorder F0, owner 03, target M3b, FailClosed). B0 has its own canonical
// kind/validation; it never reuses the B1 FunctionRoot check.
struct RootCandidateBatch {
    BarrierId barrier = BarrierId::B0_InstructionToFunction;
    InputDomainId domain_id = InputDomainId::B0_FunctionCandidates;
    BarrierDomainMode mode = BarrierDomainMode::RootDiagnosticOnly;
    std::vector<guest_ea> roots;
    std::vector<KnownGap> gaps;
};
RootCandidateBatch make_frontend_candidate_batch(
    std::span<const guest_ea> roots);

// M3b-2 frontend inventory owner batch (design-03-m3-coverage §3.4/H6/M14).
// The native inventory result is converted by the test-only observer; this
// batch is the single owner commit path into the one ledger. Inventory never
// signs Unaccounted: declared items that are absent from evaluated_items and
// unresolved_items (plus every unresolved item) are computed by the owner with
// unresolved_reason. evaluated_items may not contain an Unaccounted item.
struct FrontendInventoryBatch {
    BarrierId barrier = BarrierId::None;
    InputDomainId domain = InputDomainId::None;
    BarrierDomainMode mode = BarrierDomainMode::Full;
    std::vector<ItemId> declared_items;
    std::vector<CoverageItem> evaluated_items;
    std::vector<DropDecision> drops;
    std::vector<KnownGap> gaps;
    std::vector<ItemId> unresolved_items;
    Owner owner = Owner::Module03;
    PassId recorder;
    // Deterministic owner-chosen reason for Unaccounted items computed from
    // unresolved/missing declared items (never reported by the inventory).
    UnaccountedReason unresolved_reason = UnaccountedReason::FrontendReject;
};

// M3a-1 additive B6 output-to-text owner batch. Only the unique writer's
// successful observed run commits: declared OutNode items + Transformed items
// whose output_refs are canonical TextRanges. Writer failure is observed as
// uncommitted items and never committed to the ledger.
struct OutputToTextBatch {
    BarrierId barrier = BarrierId::B6_OutputToText;
    InputDomainId domain_id = InputDomainId::B6_OutNodes;
    BarrierDomainMode mode = BarrierDomainMode::Full;
    guest_ea function_ea = 0;
    std::vector<ItemId> declared_items;
    std::vector<CoverageItem> transformed_items;
    PassId recorder = kStageP8OutWriter;
    Owner owner = Owner::Module03;
};
ItemId make_out_node_item(guest_ea function_ea, const OutNodePath& path);
// Build the same declared B6 domain items from writer trace paths.
std::vector<ItemId> out_node_items_from_paths(
    guest_ea function_ea, std::span<const OutNodePath> paths);
// Observed writer failure: every declared node is an uncommitted
// Unaccounted(OutputWriterFailed, owner 03) item, no TextRange/drop/gap.
std::vector<CoverageItem> make_output_writer_failed_items(
    guest_ea function_ea, std::span<const OutNodePath> declared_paths);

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
// M4 test-only B3 domain: every node of the pass-input Action (B3_PrimitiveActions).
std::vector<ItemId> enumerate_b3_primitive_actions_domain(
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
    // M3a-1 (M5): owner is required and must not be Unknown.
    bool append_manager_unaccounted(BarrierId barrier,
                                    const std::vector<ItemId>& items,
                                    UnaccountedReason reason, Owner owner,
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
    // M3a-1 additive B0 root candidate owner batch (its own canonical kind).
    bool commit_root_candidate_batch(const RootCandidateBatch& batch,
                                     std::vector<PassDiagnostic>* diagnostics);
    // M3a-1 additive B6 output-to-text owner batch (successful writer only).
    bool commit_output_to_text_batch(const OutputToTextBatch& batch,
                                     std::vector<PassDiagnostic>* diagnostics);
    // M3b-2 additive frontend inventory owner batch (B0/B1 candidate domains).
    // This is the only inventory commit path; there is no retire/replace API.
    bool commit_frontend_inventory_batch(
        const FrontendInventoryBatch& batch,
        std::vector<PassDiagnostic>* diagnostics);

    std::vector<CoverageLedgerEntry> query(const LedgerQuery& query) const;
    std::vector<KnownGap> known_gaps(const LedgerQuery& query = {}) const;
    const std::vector<CoverageLedgerEntry>& entries(BarrierId barrier) const;
    BarrierSummary summary(BarrierId barrier) const;
    // M3a-1 additive read-only snapshots (registry order / canonical order).
    std::vector<BarrierSummary> all_summaries() const;
    std::vector<CoverageLedgerEntry> all_entries() const;
    std::vector<InputDomain> domains() const;

    // M4 test-only: optional B3 test profile. When null (product default) the
    // ledger uses the canonical BarrierSpec table unchanged. Only the B3
    // spec/domain/mode/unaccounted/not-applicable determinations use it.
    void set_b3_test_profile(const B3TestProfile* profile) {
        b3_test_profile_ = profile;
    }
    const B3TestProfile* b3_test_profile() const { return b3_test_profile_; }

private:
    const BarrierSpec* effective_spec(BarrierId barrier) const;
    std::map<BarrierId, std::vector<CoverageLedgerEntry>> entries_;
    std::map<std::pair<BarrierId, InputDomainId>, InputDomain> domains_;
    std::map<BarrierId, std::string> not_applicable_;
    std::vector<CoverageLedgerEntry> empty_entries_;
    const B3TestProfile* b3_test_profile_ = nullptr;
};

}  // namespace age::engine::codegen
