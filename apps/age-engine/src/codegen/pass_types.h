// Module 03 pass-pipeline shared value types.
//
// This header carries the value/identity types and the shared enums that the
// action pipeline (P1/P4/P3/A1/P5/P6/P7) and the typed AnalysisStore need. No
// pass, analysis store or manager logic lives here; no product/emitter/analyzer
// dependency is included.
#pragma once

#include <compare>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

using Revision = u64;
using PassId = std::string;  // stable key, not a human-readable reason
using RuleId = std::string;  // stable rule key

inline constexpr const char* kPassP1MachineToAction = "P1.MachineToAction";
inline constexpr const char* kPassP4CallResolution = "P4.CallResolution";
inline constexpr const char* kPassP3PlanBinding = "P3.PlanBinding";
inline constexpr const char* kPassP5EffectValidation = "P5.EffectValidation";
inline constexpr const char* kPassA1ActionAnalyses = "A1.ActionAnalyses";
inline constexpr const char* kPassP6HelperSelection = "P6.HelperSelection";
inline constexpr const char* kPassP7CppLowering = "P7.CppLowering";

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
    // Explicit F1 flags-lowering view (A1 publishes, P7 consumes).
    ActionLoweringFlags = 4,
    // P6 publishes, P7 consumes.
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
    // Ordered identity key for the typed AnalysisStore.
    friend auto operator<=>(const AnalysisIdentity&, const AnalysisIdentity&) = default;
};

enum class InputKind : u8 {
    Machine,
    Action,
    Plan,
    HelperCatalog,
    Policy,
    // Requirement/accessor kinds. TerminalSet is an explicit version-gate
    // input, never a CacheStamp dependency; ValidationInputs and
    // LoweringBinding are pass requirements too, never stamp dependencies.
    TerminalSet,
    ValidationInputs,
    LoweringBinding,
    // Caller ABI/merged allowance that A1 copies into ActionAvailability. A
    // stamp dependency only when a FunctionValidationInputs is present;
    // Function unit only. Never a requirement/accessor.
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

struct PolicySnapshot {
    PolicyId id = PolicyId::M1aDefault;
    Revision revision = 0;
    FlagsMask tracked_flags = kFlagCf | kFlagZf | kFlagSf | kFlagOf;
    friend bool operator==(const PolicySnapshot&, const PolicySnapshot&) = default;
};

struct PlanBundle;  // defined in action_lowering_inputs.h

// Read-only view of external plans. M1b carries the immutable PlanBundle the
// driver built for this synchronous run.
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

// Implemented by the store/manager unit; declared here as shared API.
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

// Pass metadata enums.
enum class Scope : u8 { Function, Module, Both };
enum class PassKind : u8 { Analysis, Transform, Bind, Validate, Lower, Materialize, Emit };
enum class IrKind : u8 { Machine, Action, Module };
enum class IterationKind : u8 { Once, BoundedFixpoint, RuleTable };

}  // namespace age::engine::codegen
