// Module 03 M1a minimal barrier-ledger value types (design-03-m1a-action-ir §7.1).
//
// M1a-1 needs the canonical coverage/drop/gap value structs because
// P1ExtractionResult carries B2 CoverageItem values. The BarrierLedger class,
// query/summary/root-batch APIs and the D15 policy functions belong to the
// M1a-2 slice and are appended to this header there; no ledger state or logic
// is defined here (and no pass can mutate a ledger from this header).
#pragma once

#include <compare>
#include <optional>
#include <string>
#include <vector>

#include "codegen/action_ir.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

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

}  // namespace age::engine::codegen
