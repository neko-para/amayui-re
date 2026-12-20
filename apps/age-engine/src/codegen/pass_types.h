// Module 03 pass-pipeline shared value types (design-03-m1a-action-ir §5.1).
//
// M1a-1: this header carries only the value/identity types and the shared
// enums that action_ir/action_extract (and the later M1a-2 AnalysisStore /
// PassManager / BarrierLedger) need. No pass, analysis store, ledger or
// manager logic lives here; no product/emitter/analyzer dependency is
// included. Coverage/drop/gap value structs stay in barrier_ledger.h so the
// action IR -> coverage item dependency stays one-directional.
#pragma once

#include <compare>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "codegen/generation_fallback.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

using Revision = u64;
using PassId = std::string;  // stable key, not a human-readable reason
using RuleId = std::string;  // stable rule key

inline constexpr const char* kPassF0FrontendCandidates =
    "F0.FrontendCandidates";
inline constexpr const char* kPassF1MachineFrontend = "F1.MachineFrontend";
// M3a-1 P8 syntax stage (writer); not a PassManager pass.
inline constexpr const char* kStageP8OutWriter = "P8.OutWriter";
inline constexpr const char* kPassP1MachineToAction = "P1.MachineToAction";
// M4 test-only P2 IdiomRewrites pass. The product pipeline never registers it.
inline constexpr const char* kPassP2IdiomRewrites = "P2.IdiomRewrites";
inline constexpr const char* kPassP4CallResolution = "P4.CallResolution";
inline constexpr const char* kPassP3PlanBinding = "P3.PlanBinding";
inline constexpr const char* kPassP5EffectValidation = "P5.EffectValidation";
inline constexpr const char* kPassA1ActionAnalyses = "A1.ActionAnalyses";
inline constexpr const char* kPassP6HelperSelection = "P6.HelperSelection";
inline constexpr const char* kPassP7CppLowering = "P7.CppLowering";
// M4 ZeroIdiom rule id (recorded in P2 PassReport.rule_hits).
inline constexpr const char* kRuleZeroIdiom = "ZeroIdiom";

enum class Owner : u8 {
    Unknown = 0,
    Module01,
    Module02,
    Module03,
    Module04,
    Module05,
    Module06,
    Module10,
    Module11,
    Module12,
};

enum class AnalysisId : u16 {
    None = 0,
    ActionFlagsLiveness = 1,
    ActionAvailability = 2,
    ActionEffectFacts = 3,
    // M1a corrective slice: explicit F1 flags-lowering view (A1 publishes,
    // M1b P7 consumes later). M1b-1b enables 5 = ActionLoweringPlan (P6
    // publishes, P7 consumes later); never reuse 4.
    ActionLoweringFlags = 4,
    ActionLoweringPlan = 5,
};

enum class UnitKind : u8 { Function, Module, DataObject, Policy, HelperCatalog, Plan };

struct UnitId {
    UnitKind kind = UnitKind::Function;
    u32 module = 0;
    u64 id = 0;
    friend bool operator==(const UnitId&, const UnitId&) = default;
    friend auto operator<=>(const UnitId&, const UnitId&) = default;
};

struct AnalysisIdentity {
    AnalysisId id = AnalysisId::None;
    UnitId unit;
    friend bool operator==(const AnalysisIdentity&, const AnalysisIdentity&) = default;
    // M1a-2: ordered identity key for the typed AnalysisStore.
    friend auto operator<=>(const AnalysisIdentity&, const AnalysisIdentity&) = default;
};

enum class InputKind : u8 {
    Machine,
    Action,
    ModuleFacts,
    ModuleData,
    Plan,
    HelperCatalog,
    Policy,
    // M1b additive requirement/accessor kinds. TerminalSet is an explicit
    // version-gate input, never a CacheStamp dependency; ValidationInputs and
    // LoweringBinding are pass requirements too, never stamp dependencies.
    TerminalSet,
    ValidationInputs,
    LoweringBinding,
    // M2 additive stamp dependency: the caller ABI/merged allowance that A1
    // copies into ActionAvailability. Added to InputVersions only when a
    // FunctionValidationInputs is present; Function unit only. Never a
    // requirement/accessor (D-M2-3/M-3).
    CallerAbi,
};

enum class PlanKind : u8 { None, FramePlan, EhEmitPlan, CallPlan, Route };

struct PlanIdentity {
    PlanKind kind = PlanKind::None;
    u64 id = 0;
    Revision revision = 0;
    friend bool operator==(const PlanIdentity&, const PlanIdentity&) = default;
    friend auto operator<=>(const PlanIdentity&, const PlanIdentity&) = default;
};

struct InputDependency {
    InputKind kind = InputKind::Machine;
    UnitId unit;
    Revision revision = 0;
    PlanIdentity plan;
    friend bool operator==(const InputDependency&, const InputDependency&) = default;
    friend auto operator<=>(const InputDependency&, const InputDependency&) = default;
};

enum class PolicyId : u16 { None = 0, M1aDefault = 1 };

enum class GapReason : u16 {
    EhConsumeNotImplemented,
    ActionLoweringNotImplemented,
    CallResolutionNotImplemented,
    FrontendInventoryNotImplemented,
    UnknownTargetPolicyPending,
    Other,
    FrontendHandlerNotImplemented,
};

// M3a-2a D15 fallback policy value (design-03-m3-coverage §3.5). The empty/
// default policy is FailClosed. A rule matches by the fixed key
// (reason, owner, target_slice, policy_id); there is no wildcard/default
// Abort/Trap rule. Abort/Trap remain type/policy contract values only: M3a-2a
// never activates them and never emits termination output.
struct GenerationFallbackRule {
    GapReason reason = GapReason::Other;
    Owner owner = Owner::Unknown;
    std::string target_slice;
    PolicyId policy = PolicyId::None;
    GapFallback fallback = GapFallback::FailClosed;
    EffectProof proof;  // supplied by owner/policy, never invented by P6
    friend bool operator==(const GenerationFallbackRule&,
                           const GenerationFallbackRule&) = default;
};

struct GenerationFallbackPolicy {
    PolicyId id = PolicyId::None;
    Revision revision = 0;
    std::vector<GenerationFallbackRule> rules;
    friend bool operator==(const GenerationFallbackPolicy&,
                           const GenerationFallbackPolicy&) = default;
};

bool is_default_generation_fallback_policy(
    const GenerationFallbackPolicy& policy);
bool validate_generation_fallback_policy(const GenerationFallbackPolicy& policy,
                                         std::string* reason);
const GenerationFallbackRule* match_generation_fallback_rule(
    const GenerationFallbackPolicy& policy, GapReason reason, Owner owner,
    const std::string& target_slice, PolicyId policy_id);
// M3a-2a product behavior for a requested fallback: FailClosed/Unsupported are
// explicit failure; Abort/Trap are not activated and fail as Unsupported.
GapFallback effective_generation_fallback(GapFallback requested);

struct PolicySnapshot {
    PolicyId id = PolicyId::M1aDefault;
    Revision revision = 0;
    FlagsMask tracked_flags = kFlagCf | kFlagZf | kFlagSf | kFlagOf;
    // M3a-2a additive read-only D15 fallback policy. P6 matches/records rules;
    // P7 keeps its existing Policy read/stamp and never reads these rules.
    // A non-default fallback policy carries a non-zero revision which the
    // caller folds into `revision` so the existing Policy dependency (and the
    // P6 plan stamp) changes.
    GenerationFallbackPolicy fallback_policy;
    friend bool operator==(const PolicySnapshot&, const PolicySnapshot&) = default;
};

struct PlanBundle;  // defined in action_lowering_inputs.h

// Read-only view of external plans. M1a uses identity/revision only (empty);
// M1b adds the immutable PlanBundle the driver built for this synchronous run.
struct PlanView {
    Revision revision = 0;
    std::vector<PlanIdentity> identities;  // canonical order
    std::shared_ptr<const PlanBundle> bundle;
    bool empty() const { return identities.empty(); }
};

struct CacheStamp {
    std::vector<InputDependency> deps;  // canonical order
    PolicyId policy = PolicyId::None;
    friend bool operator==(const CacheStamp&, const CacheStamp&) = default;
};

// Current pipeline input revisions (PassView.versions() source).
struct InputVersions {
    std::vector<InputDependency> deps;  // canonical order
    PolicyId policy = PolicyId::None;
    friend bool operator==(const InputVersions&, const InputVersions&) = default;
};

// Invalidation key: kind + unit + plan (kind, id), without revisions.
struct DependencyKey {
    InputKind kind = InputKind::Machine;
    UnitId unit;
    PlanKind plan_kind = PlanKind::None;
    u64 plan_id = 0;
    friend bool operator==(const DependencyKey&, const DependencyKey&) = default;
    friend auto operator<=>(const DependencyKey&, const DependencyKey&) = default;
};

// Implemented by the M1a-2 store/manager unit; declared here as shared API.
bool canonicalize(CacheStamp*, std::string* error);
bool make_cache_stamp(const InputVersions& current,
                      std::initializer_list<InputKind> kinds,
                      CacheStamp* out, std::string* error);
DependencyKey dependency_key(const InputDependency&);

struct SourceRef {
    guest_ea ea = 0;
    u16 length = 0;
    friend bool operator==(const SourceRef&, const SourceRef&) = default;
    friend auto operator<=>(const SourceRef&, const SourceRef&) = default;
};

struct DataId {
    u64 value = 0;
    friend auto operator<=>(const DataId&, const DataId&) = default;
};

struct ImportDecisionId {
    u64 value = 0;
    friend auto operator<=>(const ImportDecisionId&, const ImportDecisionId&) = default;
};

// Shared diagnostic value (not the product Diagnostic type).
struct PassDiagnostic {
    std::string code;
    std::string form;
    std::string reason;
    std::optional<guest_ea> function_ea;
    std::optional<guest_ea> insn_ea;
    std::optional<std::string> mnemonic;
    std::optional<PassId> pass;
};

// ---------------------------------------------------------------------------
// Shared coverage / barrier enums. The single definition of these enums lives
// in pass_types.h so pass_pipeline.h and barrier_ledger.h never include each
// other.
// ---------------------------------------------------------------------------

enum class BarrierId : u8 {
    None = 0,
    B0_InstructionToFunction,
    B1_FunctionToMachine,
    B2_MachineToAction,
    B3_PrimitiveToComposite,
    B4_CallSiteAndPlan,
    B5_ActionToOutput,
    B6_OutputToText,
    B7_ModuleData,
};

enum class BarrierStatus : u8 { Computed, NotReached, NotApplicable };
enum class BarrierDomainMode : u8 { Full, RootDiagnosticOnly, NotEnumerated };

enum class InputDomainId : u16 {
    None = 0,
    B1_FrontendAnalyzeFailedRoots = 1,
    B2_FunctionMachineInstructions = 2,
    // M1b additive domains (P4/P3/P6; P6/P7 passes are part of the product
    // action pipeline since M1b-2).
    B4_CallActions = 3,
    B4_PlanBoundActions = 4,
    B5_LowerableActions = 5,
    // M3a-1 additive domains. B0/B1 root diagnostic domains are distinct from
    // the (M3b) per-candidate/CFG-IR domains; B6 is the writer out-node domain.
    B0_FunctionCandidates = 6,
    B0_CodeCandidates = 7,
    B1_InstructionCandidates = 8,
    B1_CfgIrObligations = 9,
    B1_CfgIrMembers = 10,
    B6_OutNodes = 11,
    B7_DataObjects = 12,
    // M4 test-only additive domain: P2 pass-input Action nodes. Only the
    // test-side B3 profile maps/enumerates it; canonical B3 stays N/A.
    B3_PrimitiveActions = 13,
};

enum class ItemKind : u8 {
    FunctionRoot,
    MachineInstruction,
    ActionNode,
    DataObject,
    Other,
    // M3a-1 additive kinds. B0 root items are FunctionCandidate; B6 items are
    // OutNode; the rest are reserved for the M3b inventory (additive only).
    FunctionCandidate,
    CodeCandidate,
    FunctionObligation,
    InstructionCandidate,
    CfgIrMember,
    OutNode,
};
enum class CoverageDisposition : u8 { Transformed, Preserved, ExplicitDrop, KnownGap, Unaccounted };

enum class DropReason : u16 {
    Padding,
    Data,
    Unreachable,
    Alignment,
    ExcludedWindow,
    EhHandlerOrFunclet,
    DuplicateOrMidEntry,
    DeadCode,
    NoObservableEffect,
    Nop,
    DeadDef,
    AbiStructuralAbsorbedIntoFramePlan,
    ConsumedIntoAbiCall,
    Other,
};

enum class DropLifetime : u8 { Permanent, Temporary };

enum class UnaccountedReason : u16 {
    None,
    FrontendReject,
    FrontendCfgFailed,
    NoRuleForMachineForm,
    NoTargetAbi,
    NoRoute,
    TargetNotCallable,
    TargetAbiWritesNotSupported,
    PlanMissing,
    PlanMismatch,
    HelperMissing,
    HelperCapabilityMissing,
    ImportUnresolved,
    ImportMaterializationMissing,
    DataBindingMissing,
    UnconsumedData,
    ValidationFailed,
    MeasurementError,
    Other,
    // M3a-1 additive reasons: failed pass declared-domain gaps (PassFailed),
    // B6 writer failure (OutputWriterFailed) and the F1 failed-stage vocabulary
    // reserved for the M3b frontend inventory bridge.
    OutputWriterFailed,
    PassFailed,
    FrontendWindowFailed,
    FrontendStructureFailed,
    FrontendDataflowFailed,
};

enum class DropPolicy : u8 { ExplicitDecisionOnly, NoDrop };
enum class PreservePolicy : u8 { MustForward, TerminalOnly };

// Pass metadata enums (shared with pass_pipeline.h in M1a-2).
enum class Scope : u8 { Function, Module, Both };
enum class PassKind : u8 { Analysis, Transform, Bind, Validate, Lower, Materialize, Emit };
enum class IrKind : u8 { Machine, Action, Module };
enum class IterationKind : u8 { Once, BoundedFixpoint, RuleTable };

}  // namespace age::engine::codegen
