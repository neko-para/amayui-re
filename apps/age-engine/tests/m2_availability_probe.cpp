// Module 03 M2 F2a policy / ActionAvailability migration probe (pure).
//
// Synthetic fixtures only; no AGE asset, no real EA, no aggregate count pins,
// no mutation. Covers the M2 design §6.3 matrix:
//   - H-1: Function-unit CallerAbi dependency shape, canonicalize/publish,
//     requirement branch, A1/P5 stamp hit/miss;
//   - A1 ActionAvailability without/with ValidationInputs (optional), caller
//     ABI/allowance copy, observation/frame exposure, mechanism revision,
//     stamp invalidation by Machine/Action/Policy/CallerAbi, no Plan dep;
//   - L-5/M-1: source-EA projection facts vs Machine facts, missing/duplicate/
//     multi-source/no-node cases, NoTrackedInputs-with-fact, P5 fail-closed
//     even when ECX is an allowed entry live-in, old fact-null shape;
//   - P5 F2a Reg-argument rule matrix (H-2 index >= 8, non-ECX/EBP/ESP/NONE,
//     clobber not cleared by entry allowance, args/plan order, first failure);
//   - P5 availability identity/allowance fail-closed and P5 expected stamp;
//   - product-level P5 first failure through generate_function (A1 before P5
//     succeeds and does not leak a diagnostic);
//   - P1 -> P4 -> P3 output independently passes validate_a1_action_program;
//   - P5 does not read exposure-only observation/frame fields (behavior).
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_effect_validation.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/analysis_store.h"
#include "codegen/call_plan.h"
#include "codegen/function_codegen.h"
#include "codegen/generation_entry.h"
#include "codegen/generation_validation.h"
#include "codegen/helper_catalog.h"
#include "codegen/out_model.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::codegen::ActionAvailabilityFacts;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::AnalysisStore;
using age::engine::codegen::AnalysisSubmission;
using age::engine::codegen::AvailabilityStatus;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::CallArgSource;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallerAbiObservation;
using age::engine::codegen::CallerAbiAvailability;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionValidationInputs;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::Gpr32;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::InputDependency;
using age::engine::codegen::InputKind;
using age::engine::codegen::IrKind;
using age::engine::codegen::IterationKind;
using age::engine::codegen::IterationSpec;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::NodeAvailability;
using age::engine::codegen::Owner;
using age::engine::codegen::Pass;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PassExecution;
using age::engine::codegen::PassKind;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::PlanBundle;
using age::engine::codegen::PlanView;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::RequirementRef;
using age::engine::codegen::Revision;
using age::engine::codegen::Scope;
using age::engine::codegen::SourceRef;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;
using age::engine::codegen::kPassA1ActionAnalyses;
using age::engine::codegen::kPassP1MachineToAction;
using age::engine::codegen::kPassP5EffectValidation;
using age::engine::codegen::make_m1a_helper_catalog;
using age::engine::codegen::make_plan_view;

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

// Synthetic byte fixtures (no real AGE EA).
const Bytes kSimple = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
const Bytes kNoInput = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                        0x5D, 0xC3};
// prologue + mov eax,1 + direct call at +8 + return
const Bytes kCall = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                     0xE8, 0x02, 0x00, 0x00, 0x00, 0x5D, 0xC3};
// prologue + mov eax,1 + mov ecx,5 + direct call at +13 + return
const Bytes kCallEcxDefined = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                               0xB9, 0x05, 0x00, 0x00, 0x00, 0xE8, 0x02, 0x00,
                               0x00, 0x00, 0x5D, 0xC3};
// prologue + mov eax,1 + mov ecx,5 + call at +13 + call at +18 + return (ECX
// defined then clobbered by the first call before the second call point)
const Bytes kCallClobber = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0xB9, 0x05, 0x00, 0x00, 0x00, 0xE8, 0x05, 0x00,
                            0x00, 0x00, 0xE8, 0x02, 0x00, 0x00, 0x00, 0x5D,
                            0xC3};
// prologue + cmp eax,ecx + branch + two returns (flags reads)
const Bytes kFlags = {0x55, 0x8B, 0xEC, 0x39, 0xC8, 0x74, 0x02,
                      0x5D, 0xC3, 0x5D, 0xC3};
// prologue + mov [ebp-4],eax + mov eax,[ebp-4] + return (local accesses)
const Bytes kLocal = {0x55, 0x8B, 0xEC, 0x89, 0x45, 0xFC, 0x8B,
                      0x45, 0xFC, 0x5D, 0xC3};
// prologue + mov ecx,5 + call + ordinary read mov eax,ecx + return
const Bytes kOrdinaryRead = {0x55, 0x8B, 0xEC, 0xB9, 0x05, 0x00, 0x00, 0x00,
                             0xE8, 0x02, 0x00, 0x00, 0x00, 0x8B, 0xC1, 0x5D,
                             0xC3};
// Caller fixture for P1 -> P4 -> P3 (two pushes, call at +0x0B, cleanup).
const Bytes kCaller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
                       0x51, 0x50, 0xE8, 0xF0, 0x0F, 0x00, 0x00, 0x83, 0xC4,
                       0x08, 0x5D, 0xC3};

bool analyze_bytes(const Bytes& bytes, guest_ea ea, FunctionAnalysis* out) {
    Diagnostic diagnostic;
    if (!age::engine::codegen::analyze_function(bytes_span(bytes), ea, out,
                                                &diagnostic)) {
        std::fprintf(stderr, "analyze failed: %s %s %s\n",
                     diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

std::shared_ptr<const FunctionAnalysis> share_analysis(
    const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

std::shared_ptr<const PolicySnapshot> default_policy() {
    return std::make_shared<const PolicySnapshot>(PolicySnapshot{});
}

std::shared_ptr<const PlanView> plan_view_for(
    guest_ea function_ea, std::shared_ptr<const PlanBundle> bundle) {
    return std::make_shared<const PlanView>(
        make_plan_view(function_ea, std::move(bundle)));
}

std::shared_ptr<const PlanView> empty_plan_view(guest_ea function_ea) {
    return plan_view_for(function_ea,
                         std::make_shared<const PlanBundle>(PlanBundle{}));
}

PipelineInputs base_inputs(
    const FunctionAnalysis& analysis,
    std::shared_ptr<const PlanView> plans = nullptr) {
    PipelineInputs inputs;
    inputs.machine = share_analysis(analysis);
    inputs.policy = default_policy();
    inputs.helpers = std::make_shared<const HelperCatalog>(
        make_m1a_helper_catalog());
    inputs.plans = plans != nullptr
                       ? std::move(plans)
                       : std::make_shared<const PlanView>(PlanView{});
    return inputs;
}

GuestAbi make_abi_base(RegSet writes) {
    GuestAbi abi;
    abi.arg_area_mode = age::engine::abi::ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

void add_stack_param(GuestAbi* abi, u16 stack_off) {
    GuestParam p;
    p.index = static_cast<u16>(abi->params.size());
    p.cls = AbiClass::I32;
    p.size = 4;
    p.is_this = false;
    p.loc.kind = Location::Kind::Stack;
    p.loc.reg = Reg::NONE;
    p.loc.reg_hi = Reg::NONE;
    p.loc.reg_width = 32;
    p.loc.stack_off = stack_off;
    p.loc.size = 4;
    abi->params.push_back(p);
    abi->params_count = static_cast<u16>(abi->params.size());
}

void add_reg_param(GuestAbi* abi, Reg reg, bool is_this) {
    GuestParam p;
    p.index = static_cast<u16>(abi->params.size());
    p.cls = AbiClass::I32;
    p.size = 4;
    p.is_this = is_this;
    p.loc.kind = Location::Kind::Reg;
    p.loc.reg = reg;
    p.loc.reg_hi = Reg::NONE;
    p.loc.reg_width = 32;
    p.loc.size = 4;
    abi->params.push_back(p);
    abi->params_count = static_cast<u16>(abi->params.size());
    if (is_this) {
        abi->this_unused = false;
        abi->this_loc.kind = Location::Kind::Reg;
        abi->this_loc.reg = Reg::ECX;
        abi->this_loc.reg_hi = Reg::NONE;
        abi->this_loc.reg_width = 32;
        abi->this_loc.size = 4;
    }
}

GuestAbi make_abi_this_stack(int stack_params) {
    GuestAbi abi = make_abi_base(RegSet::of(Reg::EAX));
    add_reg_param(&abi, Reg::ECX, true);
    for (int i = 0; i < stack_params; ++i) {
        add_stack_param(&abi, static_cast<u16>(4 * i));
    }
    return abi;
}

GuestAbi make_abi_reg_param(Reg reg) {
    GuestAbi abi = make_abi_base(RegSet::of(Reg::EAX));
    add_reg_param(&abi, reg, false);
    return abi;
}

bool insert_entry(FunctionTable& table, guest_ea ea, std::size_t length,
                  const GuestAbi& abi) {
    age::engine::ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = 0;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), 1,
                          RangeRole::NormalBody};
    return table.insert(root, abi, range, nullptr);
}

std::shared_ptr<const FunctionValidationInputs> make_fvi(
    const FunctionEntry& entry, Revision revision = 0,
    CallerAbiObservation observation = CallerAbiObservation{}) {
    auto fvi = std::make_shared<FunctionValidationInputs>();
    fvi->entry = &entry;
    fvi->validation = age::engine::codegen::merge_generation_validation(
        entry, GenerateInputs{}.validation);
    fvi->revision = revision;
    fvi->abi_observation = observation;
    return fvi;
}

std::shared_ptr<const PlanView> plan_with(guest_ea function_ea,
                                          CallEmitPlan plan) {
    auto bundle = std::make_shared<PlanBundle>();
    bundle->call_plans.push_back(std::move(plan));
    return plan_view_for(function_ea, std::move(bundle));
}

CallEmitPlan reg_plan(guest_ea call_ea, Gpr32 gpr) {
    CallEmitPlan plan;
    plan.call_ea = call_ea;
    plan.host_symbol = "age::engine::generated::lift_fn_1_7002F000";
    CallArgSource arg;
    arg.kind = CallArgSource::Kind::Reg;
    arg.gpr = gpr;
    arg.push_ea = 0;
    plan.args.push_back(arg);
    return plan;
}

bool has_kind(const CacheStamp& stamp, InputKind kind) {
    return std::any_of(stamp.deps.begin(), stamp.deps.end(),
                       [kind](const InputDependency& dep) {
                           return dep.kind == kind;
                       });
}

int kind_count(const CacheStamp& stamp, InputKind kind) {
    int count = 0;
    for (const InputDependency& dep : stamp.deps) {
        if (dep.kind == kind) {
            ++count;
        }
    }
    return count;
}

const InputDependency* dep_of(const CacheStamp& stamp, InputKind kind) {
    for (const InputDependency& dep : stamp.deps) {
        if (dep.kind == kind) {
            return &dep;
        }
    }
    return nullptr;
}

const PassDiagnostic* find_diag(const PassManagerResult& run,
                                const char* code) {
    for (const PassDiagnostic& diagnostic : run.diagnostics) {
        if (diagnostic.code == code) {
            return &diagnostic;
        }
    }
    return nullptr;
}

const PassExecution* find_execution(const PassManagerResult& run,
                                    const char* pass) {
    for (const PassExecution& execution : run.executions) {
        if (execution.pass == pass) {
            return &execution;
        }
    }
    return nullptr;
}

const age::engine::codegen::action::ActionNode* node_at(
    const age::engine::codegen::action::ActionProgram& program, guest_ea ea) {
    for (const auto& node : program.nodes) {
        for (const SourceRef& source : node.sources) {
            if (source.ea == ea) {
                return &node;
            }
        }
    }
    return nullptr;
}

bool extract_program(const FunctionAnalysis& analysis,
                     age::engine::codegen::action::ActionProgram* out) {
    const auto extracted = age::engine::codegen::extract_actions_m1a(analysis);
    if (!extracted.ok) {
        std::fprintf(stderr, "extract failed: %s\n",
                     extracted.diagnostics.empty()
                         ? "<none>"
                         : extracted.diagnostics.front().reason.c_str());
        ++g_failures;
        return false;
    }
    *out = extracted.program;
    return true;
}

// Test-only availability publisher used to feed P5 malformed/adversarial
// availability values through the real manager (no second product producer).
class PublishAvailabilityPass final : public Pass {
public:
    PublishAvailabilityPass(ActionAvailabilityFacts facts, bool publish,
                            bool include_callerabi = true)
        : facts_(std::move(facts)),
          publish_(publish),
          include_callerabi_(include_callerabi) {}

    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.M2.PublishAvailability";
        manifest.scope = Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = IterationSpec{IterationKind::Once, 0};
        manifest.reads_ir = {IrKind::Machine};
        manifest.produces_analysis = {AnalysisId::ActionAvailability};
        manifest.owner = Owner::Module03;
        return manifest;
    }

    PassResult run(const PassView& view) override {
        PassResult result;
        result.ok = true;
        if (!publish_) {
            return result;
        }
        const FunctionAnalysis* machine = view.machine();
        if (machine == nullptr) {
            result.ok = false;
            return result;
        }
        CacheStamp stamp;
        std::string error;
        bool made = false;
        if (include_callerabi_) {
            made = age::engine::codegen::make_cache_stamp(
                view.versions(),
                {InputKind::Machine, InputKind::Action, InputKind::Policy,
                 InputKind::CallerAbi},
                &stamp, &error);
        } else {
            made = age::engine::codegen::make_cache_stamp(
                view.versions(),
                {InputKind::Machine, InputKind::Action, InputKind::Policy},
                &stamp, &error);
        }
        if (!made) {
            PassDiagnostic diagnostic;
            diagnostic.code = "t.m2.publish_availability";
            diagnostic.form = "test";
            diagnostic.reason = error;
            diagnostic.pass = manifest().id;
            result.ok = false;
            result.diagnostics.push_back(std::move(diagnostic));
            return result;
        }
        AnalysisSubmission submission;
        submission.id = AnalysisIdentity{
            AnalysisId::ActionAvailability,
            UnitId{UnitKind::Function, 0, machine->function_ea}};
        submission.stamp = std::move(stamp);
        submission.value =
            std::make_shared<const ActionAvailabilityFacts>(facts_);
        result.published_analyses.push_back(std::move(submission));
        return result;
    }

private:
    ActionAvailabilityFacts facts_;
    bool publish_ = true;
    bool include_callerabi_ = true;
};

class CallerAbiRequirementPass final : public Pass {
public:
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.M2.CallerAbiRequirement";
        manifest.scope = Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = IterationSpec{IterationKind::Once, 0};
        manifest.reads_ir = {};
        RequirementRef requirement;
        requirement.kind = InputKind::CallerAbi;
        manifest.requirements = {requirement};
        manifest.owner = Owner::Module03;
        return manifest;
    }
    PassResult run(const PassView&) override {
        PassResult result;
        result.ok = true;
        return result;
    }
};

PassManagerResult run_p1_a1_p5(const FunctionAnalysis& analysis,
                               std::shared_ptr<const FunctionValidationInputs> fvi,
                               std::shared_ptr<const PlanView> plans) {
    PipelineInputs inputs = base_inputs(analysis, std::move(plans));
    inputs.validation = std::move(fvi);
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P5EffectValidationPass>());
    return manager.run();
}

std::shared_ptr<const FunctionValidationInputs> fvi_for_entry(
    FunctionTable& table, guest_ea ea, std::size_t length, const GuestAbi& abi,
    Revision revision = 0,
    CallerAbiObservation observation = CallerAbiObservation{}) {
    if (!insert_entry(table, ea, length, abi)) {
        ++g_failures;
        return nullptr;
    }
    const FunctionEntry* entry = table.find_by_ea(ea);
    if (entry == nullptr) {
        ++g_failures;
        return nullptr;
    }
    return make_fvi(*entry, revision, observation);
}

// ---------------------------------------------------------------------------
// H-1: CallerAbi dependency shape/canonicalize/publish/requirement.
// ---------------------------------------------------------------------------
void test_callerabi_dependency_shape_and_requirement() {
    const guest_ea fn = 0x70020000u;
    {
        CacheStamp ok;
        ok.deps.push_back(InputDependency{
            InputKind::CallerAbi, UnitId{UnitKind::Function, 0, fn}, 0,
            age::engine::codegen::PlanIdentity{}});
        ok.policy = PolicyId::None;
        std::string error;
        CHECK(age::engine::codegen::canonicalize(&ok, &error));

        AnalysisStore store;
        const AnalysisIdentity identity{AnalysisId::ActionAvailability,
                                        UnitId{UnitKind::Function, 0, fn}};
        CHECK(store.publish<ActionAvailabilityFacts>(
            identity, ok,
            std::make_shared<const ActionAvailabilityFacts>(
                ActionAvailabilityFacts{})));
        CHECK(store.get<ActionAvailabilityFacts>(identity, ok) != nullptr);
    }
    for (const UnitKind kind :
         {UnitKind::Module, UnitKind::DataObject, UnitKind::Policy,
          UnitKind::HelperCatalog, UnitKind::Plan}) {
        CacheStamp bad;
        bad.deps.push_back(InputDependency{
            InputKind::CallerAbi, UnitId{kind, 0, fn}, 0,
            age::engine::codegen::PlanIdentity{}});
        bad.policy = PolicyId::None;
        std::string error;
        CHECK(!age::engine::codegen::canonicalize(&bad, &error));
        AnalysisStore store;
        const AnalysisIdentity identity{AnalysisId::ActionAvailability,
                                        UnitId{UnitKind::Function, 0, fn}};
        CHECK(!store.publish<ActionAvailabilityFacts>(
            identity, bad,
            std::make_shared<const ActionAvailabilityFacts>(
                ActionAvailabilityFacts{})));
    }
    // requirement_satisfied CallerAbi branch: passes with validation inputs,
    // fails the pipeline requirement check without them.
    {
        FunctionAnalysis analysis;
        if (!analyze_bytes(kSimple, fn, &analysis)) {
            return;
        }
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kSimple.size(),
                                 make_abi_base(RegSet::of(Reg::EAX)));
        CHECK(fvi != nullptr);
        if (fvi != nullptr) {
            PipelineInputs inputs = base_inputs(analysis, empty_plan_view(fn));
            inputs.validation = fvi;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<CallerAbiRequirementPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
        }
        PipelineInputs inputs = base_inputs(analysis, empty_plan_view(fn));
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<CallerAbiRequirementPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "pipeline.requirement_unavailable") != nullptr);
    }
}

// ---------------------------------------------------------------------------
// A1 ActionAvailability: no validation (M1a shape/stamp), with validation,
// optional requirement, observation/frame exposure, mechanism revision.
// ---------------------------------------------------------------------------
void test_a1_availability_optional_and_callerabi() {
    const guest_ea fn = 0x70021000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kSimple, fn, &analysis)) {
        return;
    }
    age::engine::codegen::action::ActionProgram extracted;
    if (!extract_program(analysis, &extracted)) {
        return;
    }
    const AnalysisIdentity identity{AnalysisId::ActionAvailability,
                                    UnitId{UnitKind::Function, 0, fn}};

    // (a) No ValidationInputs: M1a shape, stamp {Machine, Action, Policy}.
    {
        PipelineInputs inputs = base_inputs(analysis, empty_plan_view(fn));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CacheStamp stamp;
        CHECK(manager.analyses().find_entry_stamp(identity, &stamp));
        CHECK(kind_count(stamp, InputKind::Machine) == 1);
        CHECK(kind_count(stamp, InputKind::Action) == 1);
        CHECK(kind_count(stamp, InputKind::Policy) == 1);
        CHECK(kind_count(stamp, InputKind::CallerAbi) == 0);
        const auto availability =
            manager.analyses().get<ActionAvailabilityFacts>(identity, stamp);
        CHECK(availability != nullptr);
        if (availability != nullptr) {
            CHECK(!availability->entry_abi_allowance_applied);
            CHECK(!availability->caller_abi.present);
            CHECK(!availability->caller_abi.entry_abi_allowance_applied);
            CHECK(availability->frame.stack_base_model ==
                  analysis.facts.stack_base_model);
            CHECK(availability->frame.frame_unknown ==
                  analysis.facts.frame_unknown);
            CHECK(availability->function_entry_live_in ==
                  analysis.facts.entry_live_in);
            CHECK(availability->nodes.size() == extracted.nodes.size());
        }
    }

    // (b) Stack-only ABI (empty allowlist) with ValidationInputs: present and
    // applied are true; observation is absent (summary defaults).
    {
        FunctionTable table;
        const GuestAbi abi = make_abi_base(RegSet::of(Reg::EAX));
        auto fvi = fvi_for_entry(table, fn, kSimple.size(), abi);
        CHECK(fvi != nullptr);
        if (fvi == nullptr) {
            return;
        }
        const auto merged = age::engine::codegen::merge_generation_validation(
            *fvi->entry, GenerateInputs{}.validation);
        CHECK(merged.allowed_entry_live_in.mask() == 0);
        PipelineInputs inputs = base_inputs(analysis, empty_plan_view(fn));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CacheStamp stamp;
        CHECK(manager.analyses().find_entry_stamp(identity, &stamp));
        CHECK(kind_count(stamp, InputKind::CallerAbi) == 1);
        const InputDependency* caller_dep =
            dep_of(stamp, InputKind::CallerAbi);
        CHECK(caller_dep != nullptr);
        if (caller_dep != nullptr) {
            CHECK(caller_dep->unit.kind == UnitKind::Function);
            CHECK(caller_dep->unit.id == fn);
            CHECK(caller_dep->revision == 0);  // product revision constant
        }
        const auto availability =
            manager.analyses().get<ActionAvailabilityFacts>(identity, stamp);
        CHECK(availability != nullptr);
        if (availability != nullptr) {
            CHECK(availability->caller_abi.present);
            CHECK(availability->caller_abi.entry_abi_allowance_applied);
            CHECK(availability->entry_abi_allowance_applied);
            CHECK(availability->caller_abi.entry_ea == fn);
            CHECK(availability->caller_abi.abi_id == fvi->entry->abi_id);
            CHECK(availability->caller_abi.table_abi_id == fvi->entry->abi.id);
            CHECK((availability->caller_abi.allowed_entry_live_in ==
                   merged.allowed_entry_live_in));
            CHECK(availability->caller_abi.allowed_entry_live_in.mask() == 0);
            CHECK(availability->caller_abi.register_parameter_regs.mask() == 0);
            CHECK(!availability->caller_abi.this_at_index0_ecx);
            CHECK(availability->caller_abi.stack_param_count == 0);
        }
    }

    // (b2) Merged allowlist includes the driver's extra allowed entry live-in
    // (and still excludes EBP/ESP); A1 copies that merged result verbatim.
    {
        FunctionTable table;
        const GuestAbi abi = make_abi_this_stack(1);
        CHECK(insert_entry(table, fn, kSimple.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            GenerateInputs driver;
            driver.validation.allowed_entry_live_in = RegSet::of(Reg::EBX);
            auto fvi = std::make_shared<FunctionValidationInputs>();
            fvi->entry = entry;
            fvi->validation = age::engine::codegen::merge_generation_validation(
                *entry, driver.validation);
            CHECK(fvi->validation.allowed_entry_live_in.contains(Reg::ECX));
            CHECK(fvi->validation.allowed_entry_live_in.contains(Reg::EBX));
            CHECK(!fvi->validation.allowed_entry_live_in.contains(Reg::EBP));
            CHECK(!fvi->validation.allowed_entry_live_in.contains(Reg::ESP));
            PipelineInputs inputs =
                base_inputs(analysis, empty_plan_view(fn));
            inputs.validation = fvi;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CacheStamp stamp;
            CHECK(manager.analyses().find_entry_stamp(identity, &stamp));
            const auto availability =
                manager.analyses().get<ActionAvailabilityFacts>(identity,
                                                                 stamp);
            CHECK(availability != nullptr);
            if (availability != nullptr) {
                CHECK((availability->caller_abi.allowed_entry_live_in ==
                       fvi->validation.allowed_entry_live_in));
            }
        }
    }

    // (c) Mechanism revision + this+stack observation copy; stamp misses on
    // revision/Machine/Action/Policy changes; Plan changes do not matter.
    {
        FunctionTable table;
        const GuestAbi abi = make_abi_this_stack(2);
        CallerAbiObservation observation;
        observation.present = true;
        observation.register_parameter_regs = RegSet::of(Reg::ECX);
        observation.this_at_index0_ecx = true;
        observation.this_unused = false;
        observation.has_stack_params = true;
        observation.stack_param_count = 2;
        auto fvi = fvi_for_entry(table, fn, kSimple.size(), abi, 5, observation);
        CHECK(fvi != nullptr);
        if (fvi == nullptr) {
            return;
        }
        const auto merged = age::engine::codegen::merge_generation_validation(
            *fvi->entry, GenerateInputs{}.validation);
        CHECK(merged.allowed_entry_live_in.contains(Reg::ECX));
        CHECK(!merged.allowed_entry_live_in.contains(Reg::EBP));
        CHECK(!merged.allowed_entry_live_in.contains(Reg::ESP));

        auto run_a1 = [&](std::shared_ptr<const PlanView> plans,
                          CacheStamp* out_stamp) {
            PipelineInputs inputs = base_inputs(analysis, std::move(plans));
            inputs.validation = fvi;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(manager.analyses().find_entry_stamp(identity, out_stamp));
            const auto availability =
                manager.analyses().get<ActionAvailabilityFacts>(identity,
                                                                 *out_stamp);
            CHECK(availability != nullptr);
            if (availability != nullptr) {
                CHECK((availability->caller_abi.allowed_entry_live_in ==
                       merged.allowed_entry_live_in));
                CHECK(availability->caller_abi.present);
                CHECK(availability->caller_abi.entry_abi_allowance_applied);
                CHECK(availability->caller_abi.register_parameter_regs ==
                      RegSet::of(Reg::ECX));
                CHECK(availability->caller_abi.this_at_index0_ecx);
                CHECK(!availability->caller_abi.this_unused);
                CHECK(availability->caller_abi.has_stack_params);
                CHECK(availability->caller_abi.stack_param_count == 2);
                CHECK(availability->frame.stack_base_model ==
                      analysis.facts.stack_base_model);
                CHECK(availability->frame.frame_unknown ==
                      analysis.facts.frame_unknown);
            }
        };
        CacheStamp stamp;
        run_a1(empty_plan_view(fn), &stamp);
        const InputDependency* caller_dep =
            dep_of(stamp, InputKind::CallerAbi);
        CHECK(caller_dep != nullptr && caller_dep->revision == 5);
        // Mechanism injection: a different CallerAbi revision misses.
        {
            CacheStamp miss = stamp;
            for (InputDependency& dep : miss.deps) {
                if (dep.kind == InputKind::CallerAbi) {
                    dep.revision += 1;
                }
            }
            PipelineInputs inputs = base_inputs(analysis, empty_plan_view(fn));
            inputs.validation = fvi;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(manager.analyses()
                      .get<ActionAvailabilityFacts>(identity, miss) == nullptr);
        }
        std::shared_ptr<const PlanView> different_plans;
        {
            auto bundle = std::make_shared<PlanBundle>();
            bundle->call_plans_revision = 9;
            CallEmitPlan plan;
            plan.call_ea = fn + 0x100;
            bundle->call_plans.push_back(plan);
            different_plans = plan_view_for(fn, bundle);
        }
        CacheStamp other_stamp;
        run_a1(different_plans, &other_stamp);
        CHECK(stamp == other_stamp);  // availability does not depend on Plan
    }

    // (d) A1 never fails on missing/mismatched/unmerged validation inputs.
    {
        FunctionTable table;
        const GuestAbi abi = make_abi_base(RegSet::of(Reg::EAX));
        CHECK(insert_entry(table, fn, kSimple.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        const PolicySnapshot policy;
        // entry null
        {
            FunctionValidationInputs fvi;
            const auto availability =
                age::engine::codegen::compute_action_availability(
                    analysis, extracted, policy, &fvi);
            CHECK(!availability.caller_abi.present);
            CHECK(!availability.entry_abi_allowance_applied);
        }
        // entry EA mismatch
        {
            FunctionEntry wrong = *entry;
            wrong.ea = fn + 0x100;
            FunctionValidationInputs fvi;
            fvi.entry = &wrong;
            fvi.validation = age::engine::codegen::merge_generation_validation(
                wrong, GenerateInputs{}.validation);
            const auto availability =
                age::engine::codegen::compute_action_availability(
                    analysis, extracted, policy, &fvi);
            CHECK(!availability.caller_abi.present);
        }
        // unmerged validation (abi pointer not the entry ABI)
        {
            FunctionValidationInputs fvi;
            fvi.entry = entry;
            fvi.validation = GenerateInputs{}.validation;
            const auto availability =
                age::engine::codegen::compute_action_availability(
                    analysis, extracted, policy, &fvi);
            CHECK(!availability.caller_abi.present);
            // A1 itself still commits and publishes present=false.
            auto shared = std::make_shared<FunctionValidationInputs>(fvi);
            PipelineInputs inputs = base_inputs(analysis, empty_plan_view(fn));
            inputs.validation = shared;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CacheStamp stamp;
            CHECK(manager.analyses().find_entry_stamp(identity, &stamp));
            const auto published =
                manager.analyses().get<ActionAvailabilityFacts>(identity,
                                                                 stamp);
            CHECK(published != nullptr);
            if (published != nullptr) {
                CHECK(!published->caller_abi.present);
                CHECK(!published->entry_abi_allowance_applied);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// L-5/M-1: source-EA projection facts and Machine-fact equality.
// ---------------------------------------------------------------------------
bool same_gpr_reads(
    const std::vector<age::engine::codegen::GprReadDefinednessFact>& a,
    const std::vector<age::engine::codegen::GprReadDefinednessFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].reg != b[i].reg || a[i].width_bits != b[i].width_bits ||
            a[i].byte_offset != b[i].byte_offset ||
            a[i].missing_mask != b[i].missing_mask ||
            a[i].clobbered_mask != b[i].clobbered_mask) {
            return false;
        }
    }
    return true;
}

bool same_locals(
    const std::vector<age::engine::codegen::LocalAccessDefinednessFact>& a,
    const std::vector<age::engine::codegen::LocalAccessDefinednessFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].ebp_disp != b[i].ebp_disp ||
            a[i].width_bits != b[i].width_bits || a[i].read != b[i].read ||
            a[i].write != b[i].write ||
            a[i].defined_before_mask != b[i].defined_before_mask ||
            a[i].missing_mask != b[i].missing_mask) {
            return false;
        }
    }
    return true;
}

bool same_after_restore(
    const std::vector<age::engine::codegen::GprUseAfterRestoreFact>& a,
    const std::vector<age::engine::codegen::GprUseAfterRestoreFact>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].reg != b[i].reg || a[i].write != b[i].write ||
            a[i].byte_offset != b[i].byte_offset ||
            a[i].width_bits != b[i].width_bits) {
            return false;
        }
    }
    return true;
}

void test_availability_projection_and_machine_facts() {
    const std::vector<Bytes> fixtures = {kSimple, kNoInput, kCall, kFlags,
                                         kLocal};
    guest_ea fn = 0x70022000u;
    for (const Bytes& bytes : fixtures) {
        FunctionAnalysis analysis;
        if (!analyze_bytes(bytes, fn, &analysis)) {
            ++fn;
            continue;
        }
        age::engine::codegen::action::ActionProgram program;
        if (!extract_program(analysis, &program)) {
            ++fn;
            continue;
        }
        const PolicySnapshot policy;
        const auto availability =
            age::engine::codegen::compute_action_availability(analysis,
                                                              program, policy);
        CHECK(availability.nodes.size() == program.nodes.size());
        CHECK(availability.function_ea == fn);
        CHECK(availability.function_entry_live_in ==
              analysis.facts.entry_live_in);
        CHECK(availability.frame.stack_base_model ==
              analysis.facts.stack_base_model);
        CHECK(availability.frame.frame_unknown ==
              analysis.facts.frame_unknown);
        for (const NodeAvailability& view : availability.nodes) {
            const auto* node =
                age::engine::codegen::action::action_node_by_id(program,
                                                                view.node);
            CHECK(node != nullptr);
            if (node == nullptr) {
                continue;
            }
            CHECK(view.sources == node->sources);
            if (node->sources.size() == 1) {
                CHECK(view.source.has_value());
                if (view.source.has_value()) {
                    CHECK(*view.source == node->sources.front());
                }
            } else {
                CHECK(!view.source.has_value());
            }
            if (view.fact_index.has_value()) {
                CHECK(view.source.has_value());
                CHECK(*view.fact_index <
                      analysis.facts.insn_definedness.size());
                if (view.source.has_value() &&
                    *view.fact_index <
                        analysis.facts.insn_definedness.size()) {
                    const auto& fact =
                        analysis.facts.insn_definedness[*view.fact_index];
                    CHECK(fact.ea == view.source->ea);
                    CHECK(view.gpr_defined_before == fact.gpr_defined_before);
                    CHECK(view.gpr_clobbered_before ==
                          fact.gpr_clobbered_before);
                    CHECK(view.flags_defined_before ==
                          fact.flags_defined_before);
                    CHECK(view.flags_read == fact.flags_read);
                    CHECK(view.flags_missing == fact.flags_missing);
                    CHECK(same_gpr_reads(view.gpr_reads, fact.gpr_reads));
                    CHECK(same_locals(view.local_accesses,
                                      fact.local_accesses));
                    CHECK(same_after_restore(view.after_restore_uses,
                                             fact.after_restore_uses));
                }
            }
        }
        ++fn;
    }

    // Baseline status/fact distinctions and L-5 facts.
    const guest_ea simple_ea = 0x70023000u;
    FunctionAnalysis simple;
    if (!analyze_bytes(kSimple, simple_ea, &simple)) {
        return;
    }
    age::engine::codegen::action::ActionProgram simple_program;
    if (!extract_program(simple, &simple_program)) {
        return;
    }
    const PolicySnapshot policy;
    const auto baseline =
        age::engine::codegen::compute_action_availability(simple,
                                                          simple_program,
                                                          policy);
    const NodeAvailability* read_node =
        baseline.node_for_source(simple_ea + 3);
    CHECK(read_node != nullptr);
    if (read_node != nullptr) {
        CHECK(read_node->status == AvailabilityStatus::FactsProjected);
        CHECK(read_node->fact_index.has_value());
        CHECK(read_node->sources.size() == 1);
        CHECK(read_node->source.has_value());
    }
    CHECK(baseline.node_for_source(simple_ea + 0x1000) == nullptr);

    // Duplicate fact for the same EA: no unique projection, UnknownProvenance.
    {
        FunctionAnalysis duplicate = simple;
        const auto it = std::find_if(
            duplicate.facts.insn_definedness.begin(),
            duplicate.facts.insn_definedness.end(),
            [&](const age::engine::codegen::InsnDefinednessFact& fact) {
                return fact.ea == simple_ea + 3;
            });
        CHECK(it != duplicate.facts.insn_definedness.end());
        if (it != duplicate.facts.insn_definedness.end()) {
            const auto copy = *it;
            duplicate.facts.insn_definedness.push_back(copy);
        }
        std::string reason;
        CHECK(age::engine::codegen::validate_a1_action_program(
            simple_program, &reason));
        const auto availability =
            age::engine::codegen::compute_action_availability(
                duplicate, simple_program, policy);
        const NodeAvailability* node =
            availability.node_for_source(simple_ea + 3);
        CHECK(node != nullptr);
        if (node != nullptr) {
            CHECK(!node->fact_index.has_value());
            CHECK(node->status == AvailabilityStatus::UnknownProvenance);
            CHECK(node->sources.size() == 1);
        }
    }

    // Missing fact: tracked node -> UnknownProvenance, untracked -> NoTracked.
    {
        FunctionAnalysis missing = simple;
        missing.facts.insn_definedness.erase(
            std::remove_if(missing.facts.insn_definedness.begin(),
                           missing.facts.insn_definedness.end(),
                           [&](const age::engine::codegen::InsnDefinednessFact&
                                   fact) {
                               return fact.ea == simple_ea + 3;
                           }),
            missing.facts.insn_definedness.end());
        const auto availability =
            age::engine::codegen::compute_action_availability(
                missing, simple_program, policy);
        const NodeAvailability* node =
            availability.node_for_source(simple_ea + 3);
        CHECK(node != nullptr);
        if (node != nullptr) {
            CHECK(!node->fact_index.has_value());
            CHECK(node->status == AvailabilityStatus::UnknownProvenance);
        }
    }
    {
        const guest_ea no_input_ea = 0x70024000u;
        FunctionAnalysis no_input;
        if (analyze_bytes(kNoInput, no_input_ea, &no_input)) {
            age::engine::codegen::action::ActionProgram no_input_program;
            if (extract_program(no_input, &no_input_program)) {
                const auto availability =
                    age::engine::codegen::compute_action_availability(
                        no_input, no_input_program, policy);
                const NodeAvailability* node =
                    availability.node_for_source(no_input_ea + 3);
                CHECK(node != nullptr);
                if (node != nullptr) {
                    CHECK(node->fact_index.has_value());
                    CHECK(node->status == AvailabilityStatus::NoTrackedInputs);
                }
                FunctionAnalysis missing = no_input;
                missing.facts.insn_definedness.erase(
                    std::remove_if(
                        missing.facts.insn_definedness.begin(),
                        missing.facts.insn_definedness.end(),
                        [&](const age::engine::codegen::InsnDefinednessFact&
                                fact) {
                            return fact.ea == no_input_ea + 3;
                        }),
                    missing.facts.insn_definedness.end());
                const auto missing_availability =
                    age::engine::codegen::compute_action_availability(
                        missing, no_input_program, policy);
                const NodeAvailability* missing_node =
                    missing_availability.node_for_source(no_input_ea + 3);
                CHECK(missing_node != nullptr);
                if (missing_node != nullptr) {
                    CHECK(!missing_node->fact_index.has_value());
                    CHECK(missing_node->status ==
                          AvailabilityStatus::NoTrackedInputs);
                }
            }
        }
    }

    // A1 availability does not consume AbiCall payload: the same call source
    // has identical facts/status before (CallSite) and after P4 (AbiCall).
    {
        const guest_ea call_ea = 0x7002B000u;
        FunctionAnalysis call_analysis;
        if (analyze_bytes(kCall, call_ea, &call_analysis)) {
            age::engine::codegen::action::ActionProgram p1_program;
            if (extract_program(call_analysis, &p1_program)) {
                const auto before =
                    age::engine::codegen::compute_action_availability(
                        call_analysis, p1_program, policy);
                auto bundle = std::make_shared<PlanBundle>();
                CallEmitPlan plan;
                plan.call_ea = call_ea + 8;
                plan.host_symbol =
                    "age::engine::generated::lift_fn_1_7002F000";
                bundle->call_plans.push_back(plan);
                PipelineInputs inputs = base_inputs(
                    call_analysis, plan_view_for(call_ea, bundle));
                PassManager manager(std::move(inputs));
                manager.add_pass(std::make_unique<
                                 age::engine::codegen::
                                     P1MachineToActionPass>());
                manager.add_pass(std::make_unique<
                                 age::engine::codegen::
                                     P4CallResolutionPass>());
                const PassManagerResult run = manager.run();
                CHECK(run.ok);
                CHECK(run.action != nullptr);
                if (run.action != nullptr) {
                    const auto* call_node =
                        node_at(*run.action, call_ea + 8);
                    CHECK(call_node != nullptr &&
                          call_node->kind ==
                              age::engine::codegen::action::ActionKind::AbiCall);
                    const auto after =
                        age::engine::codegen::compute_action_availability(
                            call_analysis, *run.action, policy);
                    const NodeAvailability* b =
                        before.node_for_source(call_ea + 8);
                    const NodeAvailability* a =
                        after.node_for_source(call_ea + 8);
                    CHECK(a != nullptr && b != nullptr);
                    if (a != nullptr && b != nullptr) {
                        CHECK(a->node == b->node);
                        CHECK(a->sources == b->sources);
                        CHECK(a->source == b->source);
                        CHECK(a->fact_index == b->fact_index);
                        CHECK(a->status == b->status);
                        CHECK(a->gpr_defined_before ==
                              b->gpr_defined_before);
                        CHECK(a->gpr_clobbered_before ==
                              b->gpr_clobbered_before);
                        CHECK(a->flags_defined_before ==
                              b->flags_defined_before);
                        CHECK(a->flags_read == b->flags_read);
                        CHECK(a->flags_missing == b->flags_missing);
                        CHECK(same_gpr_reads(a->gpr_reads, b->gpr_reads));
                        CHECK(same_locals(a->local_accesses,
                                          b->local_accesses));
                        CHECK(same_after_restore(a->after_restore_uses,
                                                 b->after_restore_uses));
                    }
                }
            }
        }
    }

    // Multi-source node: source cleared, no fact; status follows tracked.
    {
        auto multi = simple_program;
        for (auto& node : multi.nodes) {
            if (node.sources.size() == 1 &&
                node.sources.front().ea == simple_ea + 3) {
                node.sources.push_back(
                    SourceRef{simple_ea + 0x1000, 2});
                break;
            }
        }
        const auto availability =
            age::engine::codegen::compute_action_availability(
                simple, multi, policy);
        const NodeAvailability* node =
            availability.node_for_source(simple_ea + 3);
        CHECK(node != nullptr);
        if (node != nullptr) {
            CHECK(node->sources.size() == 2);
            CHECK(!node->source.has_value());
            CHECK(!node->fact_index.has_value());
            CHECK(node->status == AvailabilityStatus::UnknownProvenance);
        }
        // node_for_source still returns the single node (the caller must fail
        // closed on sources.size()!=1); duplicate nodes make it ambiguous.
        auto duplicated = availability;
        if (node != nullptr) {
            duplicated.nodes.push_back(*node);
            CHECK(duplicated.node_for_source(simple_ea + 3) == nullptr);
        }
    }
}

// ---------------------------------------------------------------------------
// P5 F2a rule matrix through P1 -> A1 -> P5.
// ---------------------------------------------------------------------------
void test_p5_rule_matrix() {
    const guest_ea fn = 0x70025000u;
    FunctionAnalysis call_analysis;
    if (!analyze_bytes(kCall, fn, &call_analysis)) {
        return;
    }

    // (a) ECX undefined, entry stack-only: old call-arg failure shape.
    {
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCall.size(),
                                 make_abi_base(RegSet::of(Reg::EAX)));
        CHECK(fvi != nullptr);
        if (fvi != nullptr) {
            const auto run = run_p1_a1_p5(
                call_analysis, fvi,
                plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
            CHECK(!run.ok);
            CHECK(run.output == nullptr);
            CHECK(run.executions.size() == 3);
            if (run.executions.size() == 3) {
                CHECK(run.executions[0].pass == kPassP1MachineToAction &&
                      run.executions[0].committed);
                CHECK(run.executions[1].pass == kPassA1ActionAnalyses &&
                      run.executions[1].committed);
                CHECK(run.executions[2].pass == kPassP5EffectValidation &&
                      !run.executions[2].committed);
            }
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->form == "call_arg_gpr_undefined");
                CHECK(diagnostic->insn_ea ==
                      std::optional<guest_ea>(fn + 8));
                CHECK(diagnostic->reason.find("call argument register ECX") !=
                      std::string::npos);
                CHECK(diagnostic->reason.find("0x0000000f") !=
                      std::string::npos);
                CHECK(diagnostic->reason.find("0x00000000") !=
                      std::string::npos);
                CHECK(diagnostic->pass ==
                      std::optional<std::string>(kPassP5EffectValidation));
            }
        }
    }

    // (b) ECX undefined but allowed by the entry ABI: passes.
    {
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCall.size(),
                                 make_abi_reg_param(Reg::ECX));
        CHECK(fvi != nullptr);
        if (fvi != nullptr) {
            CHECK(fvi->validation.allowed_entry_live_in.contains(Reg::ECX));
            const auto run = run_p1_a1_p5(
                call_analysis, fvi,
                plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
            CHECK(run.ok);
            CHECK(run.output == nullptr);
            CHECK(run.executions.size() == 3);
            if (run.executions.size() == 3) {
                CHECK(run.executions[2].committed);
            }
        }
    }

    // (c) ECX defined before the call: passes even without entry allowance.
    {
        FunctionTable table;
        auto fvi = fvi_for_entry(
            table, fn, kCallEcxDefined.size(),
            make_abi_base(RegSet::of(Reg::EAX).with(Reg::ECX)));
        CHECK(fvi != nullptr);
        FunctionAnalysis analysis;
        if (fvi != nullptr && analyze_bytes(kCallEcxDefined, fn, &analysis)) {
            const auto run = run_p1_a1_p5(
                analysis, fvi,
                plan_with(fn, reg_plan(fn + 13, Gpr32::Ecx)));
            CHECK(run.ok);
        }
    }

    // (d) ECX clobbered by an earlier call: entry allowance cannot clear it.
    {
        GuestAbi clobber_abi = make_abi_reg_param(Reg::ECX);
        clobber_abi.writes = RegSet::of(Reg::EAX).with(Reg::ECX);
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCallClobber.size(), clobber_abi);
        CHECK(fvi != nullptr);
        FunctionAnalysis analysis;
        if (fvi != nullptr && analyze_bytes(kCallClobber, fn, &analysis)) {
            const auto run = run_p1_a1_p5(
                analysis, fvi,
                plan_with(fn, reg_plan(fn + 18, Gpr32::Ecx)));
            CHECK(!run.ok);
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->form == "call_arg_gpr_undefined");
                CHECK(diagnostic->insn_ea ==
                      std::optional<guest_ea>(fn + 18));
                CHECK(diagnostic->reason.find("call argument register ECX") !=
                      std::string::npos);
                CHECK(diagnostic->reason.find("0x00000000") !=
                      std::string::npos);  // missing mask
                CHECK(diagnostic->reason.find("0x0000000f") !=
                      std::string::npos);  // clobbered mask
            }
        }
    }

    // (e) H-2 index >= 8: reg NONE, missing 0x0F, clobbered 0 (no OOB read).
    {
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCall.size(),
                                 make_abi_reg_param(Reg::ECX));
        CHECK(fvi != nullptr);
        if (fvi != nullptr) {
            const auto run = run_p1_a1_p5(
                call_analysis, fvi,
                plan_with(fn, reg_plan(fn + 8, static_cast<Gpr32>(9))));
            CHECK(!run.ok);
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->form == "call_arg_gpr_undefined");
                CHECK(diagnostic->reason.find("call argument register NONE") !=
                      std::string::npos);
                CHECK(diagnostic->reason.find("0x0000000f") !=
                      std::string::npos);
                CHECK(diagnostic->reason.find("0x00000000") !=
                      std::string::npos);
            }
        }
    }

    // (f) non-ECX / EBP / ESP names are rejected (old equivalent shapes).
    for (const auto& [gpr, name] :
         std::vector<std::pair<Gpr32, const char*>>{
             {Gpr32::Eax, "EAX"}, {Gpr32::Ebp, "EBP"}, {Gpr32::Esp, "ESP"}}) {
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCall.size(),
                                 make_abi_base(RegSet::of(Reg::EAX)));
        CHECK(fvi != nullptr);
        if (fvi != nullptr) {
            const auto run = run_p1_a1_p5(
                call_analysis, fvi, plan_with(fn, reg_plan(fn + 8, gpr)));
            CHECK(!run.ok);
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->form == "call_arg_gpr_undefined");
                CHECK(diagnostic->reason.find(
                          std::string("call argument register ") + name) !=
                      std::string::npos);
            }
        }
    }

    // (g) args/plan order and first failure (first plan, first arg).
    {
        GuestAbi clobber_abi = make_abi_reg_param(Reg::ECX);
        clobber_abi.writes = RegSet::of(Reg::EAX).with(Reg::ECX);
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCallClobber.size(), clobber_abi);
        CHECK(fvi != nullptr);
        FunctionAnalysis analysis;
        if (fvi != nullptr && analyze_bytes(kCallClobber, fn, &analysis)) {
            auto bundle = std::make_shared<PlanBundle>();
            // Plan order puts the +18 call first even though its EA is later.
            bundle->call_plans.push_back(reg_plan(fn + 18, Gpr32::Eax));
            bundle->call_plans.push_back(reg_plan(fn + 13, Gpr32::Ecx));
            const auto run = run_p1_a1_p5(
                analysis, fvi, plan_view_for(fn, bundle));
            CHECK(!run.ok);
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->insn_ea ==
                      std::optional<guest_ea>(fn + 18));
                CHECK(diagnostic->reason.find("call argument register EAX") !=
                      std::string::npos);
            }
        }
    }
    {
        FunctionTable table;
        auto fvi = fvi_for_entry(table, fn, kCall.size(),
                                 make_abi_base(RegSet::of(Reg::EAX)));
        CHECK(fvi != nullptr);
        if (fvi != nullptr) {
            CallEmitPlan plan;
            plan.call_ea = fn + 8;
            plan.host_symbol =
                "age::engine::generated::lift_fn_1_7002F000";
            CallArgSource first;
            first.kind = CallArgSource::Kind::Reg;
            first.gpr = Gpr32::Eax;
            CallArgSource second;
            second.kind = CallArgSource::Kind::Reg;
            second.gpr = Gpr32::Ecx;
            plan.args = {first, second};
            const auto run = run_p1_a1_p5(
                call_analysis, fvi, plan_with(fn, plan));
            CHECK(!run.ok);
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->reason.find(
                          "call argument register EAX") != std::string::npos);
            }
        }
    }

    // (h) ordinary read of a call-clobbered register is rejected.
    {
        const guest_ea fn2 = 0x70026000u;
        FunctionAnalysis analysis;
        if (analyze_bytes(kOrdinaryRead, fn2, &analysis)) {
            FunctionTable table;
            auto fvi = fvi_for_entry(
                table, fn2, kOrdinaryRead.size(),
                make_abi_base(RegSet::of(Reg::EAX).with(Reg::ECX)));
            CHECK(fvi != nullptr);
            if (fvi != nullptr) {
                CallEmitPlan plan;
                plan.call_ea = fn2 + 8;
                plan.host_symbol =
                    "age::engine::generated::lift_fn_1_7002F000";
                const auto run = run_p1_a1_p5(
                    analysis, fvi, plan_with(fn2, plan));
                CHECK(!run.ok);
                const PassDiagnostic* diagnostic =
                    find_diag(run, "gen.undef_value_use");
                CHECK(diagnostic != nullptr);
                if (diagnostic != nullptr) {
                    CHECK(diagnostic->form == "gpr_clobbered");
                    CHECK(diagnostic->insn_ea.has_value() &&
                          *diagnostic->insn_ea == fn2 + 13u);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// L-5 crafted availability: P5 fail-closed on missing/multi-source/no-node/
// duplicate facts, even when ECX is an allowed entry live-in; NoTrackedInputs
// with a fact still works; availability identity/allowance fail-closed.
// ---------------------------------------------------------------------------
void test_p5_availability_fail_closed() {
    const guest_ea fn = 0x70027000u;
    FunctionAnalysis call_analysis;
    if (!analyze_bytes(kCall, fn, &call_analysis)) {
        return;
    }
    age::engine::codegen::action::ActionProgram call_program;
    if (!extract_program(call_analysis, &call_program)) {
        return;
    }
    FunctionTable table;
    auto fvi = fvi_for_entry(table, fn, kCall.size(),
                             make_abi_reg_param(Reg::ECX));
    CHECK(fvi != nullptr);
    if (fvi == nullptr) {
        return;
    }
    CHECK(fvi->validation.allowed_entry_live_in.contains(Reg::ECX));
    const PolicySnapshot policy;
    const auto baseline =
        age::engine::codegen::compute_action_availability(
            call_analysis, call_program, policy, fvi.get());
    const NodeAvailability* baseline_node = baseline.node_for_source(fn + 8);
    CHECK(baseline_node != nullptr);
    if (baseline_node == nullptr) {
        return;
    }

    auto expect_call_arg_failure = [&](const ActionAvailabilityFacts& facts,
                                       const char* label,
                                       bool include_callerabi = true) {
        PipelineInputs inputs = base_inputs(
            call_analysis, plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            facts, true, include_callerabi));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        const PassDiagnostic* diagnostic =
            find_diag(run, "gen.undef_value_use");
        if (diagnostic == nullptr) {
            std::fprintf(stderr,
                         "FAIL %s: expected gen.undef_value_use, got %s\n",
                         label,
                         run.diagnostics.empty()
                             ? "<none>"
                             : run.diagnostics.front().code.c_str());
            ++g_failures;
            return;
        }
        CHECK(diagnostic->form == "call_arg_gpr_undefined");
        CHECK(diagnostic->insn_ea == std::optional<guest_ea>(fn + 8));
        CHECK(diagnostic->reason.find("call argument register ECX") !=
              std::string::npos);
        // Old fact==nullptr shape: missing=0x0F, clobbered=0.
        CHECK(diagnostic->reason.find("0x0000000f") != std::string::npos);
        CHECK(diagnostic->reason.find("0x00000000") != std::string::npos);
    };

    // Missing fact (even with defined arrays forced to 0x0F and ECX allowed).
    {
        auto facts = baseline;
        for (NodeAvailability& node : facts.nodes) {
            if (node.node == baseline_node->node) {
                node.fact_index.reset();
                node.gpr_defined_before.fill(0x0F);
                node.gpr_clobbered_before.fill(0x00);
                node.status = AvailabilityStatus::FactsProjected;
            }
        }
        expect_call_arg_failure(facts, "missing_fact");
    }
    // Multi-source node with a fact present: fail closed on sources.size()!=1.
    {
        auto facts = baseline;
        for (NodeAvailability& node : facts.nodes) {
            if (node.node == baseline_node->node) {
                node.sources.push_back(SourceRef{fn + 0x100, 1});
                node.source.reset();
            }
        }
        expect_call_arg_failure(facts, "multi_source");
    }
    // No node for the call EA.
    {
        auto facts = baseline;
        facts.nodes.erase(
            std::remove_if(facts.nodes.begin(), facts.nodes.end(),
                           [&](const NodeAvailability& node) {
                               return node.node == baseline_node->node;
                           }),
            facts.nodes.end());
        expect_call_arg_failure(facts, "no_node");
    }
    // Duplicate fact: A1 projects no fact for the call EA; P5 fails closed
    // even though ECX is an allowed entry live-in.
    {
        FunctionAnalysis duplicate = call_analysis;
        const auto it = std::find_if(
            duplicate.facts.insn_definedness.begin(),
            duplicate.facts.insn_definedness.end(),
            [&](const age::engine::codegen::InsnDefinednessFact& fact) {
                return fact.ea == fn + 8;
            });
        CHECK(it != duplicate.facts.insn_definedness.end());
        if (it != duplicate.facts.insn_definedness.end()) {
            const auto copy = *it;
            duplicate.facts.insn_definedness.push_back(copy);
            const auto facts =
                age::engine::codegen::compute_action_availability(
                    duplicate, call_program, policy, fvi.get());
            const NodeAvailability* node = facts.node_for_source(fn + 8);
            CHECK(node != nullptr);
            if (node != nullptr) {
                CHECK(!node->fact_index.has_value());
            }
            // P5 consumes the same crafted availability facts.
            PipelineInputs inputs = base_inputs(
                call_analysis,
                plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
            inputs.validation = fvi;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<PublishAvailabilityPass>(
                facts, true, true));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P5EffectValidationPass>());
            const PassManagerResult run = manager.run();
            CHECK(!run.ok);
            const PassDiagnostic* diagnostic =
                find_diag(run, "gen.undef_value_use");
            CHECK(diagnostic != nullptr);
            if (diagnostic != nullptr) {
                CHECK(diagnostic->form == "call_arg_gpr_undefined");
                CHECK(diagnostic->insn_ea ==
                      std::optional<guest_ea>(fn + 8));
                CHECK(diagnostic->reason.find("0x0000000f") !=
                      std::string::npos);
                CHECK(diagnostic->reason.find("0x00000000") !=
                      std::string::npos);
            }
        }
    }

    // NoTrackedInputs status with a fact present is valid: positive (ECX
    // defined) and negative (ECX missing, not entry allowed).
    {
        const guest_ea fn2 = 0x70028000u;
        FunctionAnalysis analysis;
        if (analyze_bytes(kCallEcxDefined, fn2, &analysis)) {
            age::engine::codegen::action::ActionProgram program;
            if (extract_program(analysis, &program)) {
                FunctionTable t2;
                auto fvi2 = fvi_for_entry(
                    t2, fn2, kCallEcxDefined.size(),
                    make_abi_base(RegSet::of(Reg::EAX).with(Reg::ECX)));
                CHECK(fvi2 != nullptr);
                if (fvi2 != nullptr) {
                    auto facts =
                        age::engine::codegen::compute_action_availability(
                            analysis, program, policy, fvi2.get());
                    const NodeAvailability* target =
                        facts.node_for_source(fn2 + 13);
                    CHECK(target != nullptr);
                    if (target != nullptr) {
                        const auto target_id = target->node;
                        for (NodeAvailability& node : facts.nodes) {
                            if (node.node == target_id) {
                                node.status =
                                    AvailabilityStatus::NoTrackedInputs;
                            }
                        }
                    }
                    PipelineInputs inputs = base_inputs(
                        analysis,
                        plan_with(fn2, reg_plan(fn2 + 13, Gpr32::Ecx)));
                    inputs.validation = fvi2;
                    PassManager manager(std::move(inputs));
                    manager.add_pass(std::make_unique<
                                     age::engine::codegen::
                                         P1MachineToActionPass>());
                    manager.add_pass(std::make_unique<PublishAvailabilityPass>(
                        facts, true, true));
                    manager.add_pass(std::make_unique<
                                     age::engine::codegen::
                                         P5EffectValidationPass>());
                    const PassManagerResult run = manager.run();
                    CHECK(run.ok);
                }
            }
        }
    }

    // No P1 => no Action revision: P5 expected {Machine,Action,CallerAbi}
    // stamp cannot be built -> p5.availability_stamp_missing (no output).
    {
        auto fvi3 = std::make_shared<FunctionValidationInputs>();
        const FunctionEntry* entry = table.find_by_ea(fn);
        fvi3->entry = entry;
        fvi3->validation = age::engine::codegen::merge_generation_validation(
            *entry, GenerateInputs{}.validation);
        PipelineInputs inputs =
            base_inputs(call_analysis, empty_plan_view(fn));
        inputs.validation = fvi3;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            baseline, false, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_stamp_missing") != nullptr);
    }
    // Availability missing entirely (producer publishes nothing).
    {
        PipelineInputs inputs =
            base_inputs(call_analysis, empty_plan_view(fn));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            baseline, false, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_missing") != nullptr);
    }
    // Availability function identity mismatch.
    {
        auto facts = baseline;
        facts.function_ea = fn + 0x1000;
        PipelineInputs inputs =
            base_inputs(call_analysis, empty_plan_view(fn));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            facts, true, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_mismatch") != nullptr);
    }
    // Availability stamped without CallerAbi cannot satisfy P5's expected
    // stamp (M-7 includes CallerAbi).
    {
        PipelineInputs inputs = base_inputs(
            call_analysis,
            plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            baseline, true, false));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_missing") != nullptr);
    }
    // Caller ABI allowance not applied / mismatched / identity mismatch for a
    // Reg argument: internal fail-closed, not a call-arg semantic failure.
    {
        auto facts = baseline;
        facts.caller_abi.present = false;
        facts.caller_abi.entry_abi_allowance_applied = false;
        facts.entry_abi_allowance_applied = false;
        PipelineInputs inputs = base_inputs(
            call_analysis,
            plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            facts, true, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_allowance_unapplied") !=
              nullptr);
    }
    {
        auto facts = baseline;
        facts.caller_abi.allowed_entry_live_in =
            facts.caller_abi.allowed_entry_live_in.with(Reg::EBX);
        PipelineInputs inputs = base_inputs(
            call_analysis,
            plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            facts, true, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_allowance_mismatch") !=
              nullptr);
    }
    {
        auto facts = baseline;
        facts.caller_abi.abi_id = facts.caller_abi.abi_id + 1;
        PipelineInputs inputs = base_inputs(
            call_analysis,
            plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            facts, true, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(find_diag(run, "p5.availability_abi_mismatch") != nullptr);
    }

    // Exposure boundary behavior: P5 ignores the observation/frame fields;
    // changing them does not change the Reg rule result.
    {
        auto facts = baseline;
        facts.caller_abi.register_parameter_regs = RegSet{};
        facts.caller_abi.this_at_index0_ecx = false;
        facts.caller_abi.this_unused = true;
        facts.caller_abi.has_stack_params = true;
        facts.caller_abi.stack_param_count = 7;
        facts.frame.stack_base_model =
            age::engine::codegen::StackBaseModel::Unknown;
        facts.frame.frame_unknown = true;
        PipelineInputs inputs = base_inputs(
            call_analysis,
            plan_with(fn, reg_plan(fn + 8, Gpr32::Ecx)));
        inputs.validation = fvi;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<PublishAvailabilityPass>(
            facts, true, true));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
    }
}

// ---------------------------------------------------------------------------
// Product-level P5 first failure (A1 before P5 succeeds; no A1 diagnostic)
// and P1 -> P4 -> P3 output passing validate_a1_action_program (M-1/M-2).
// ---------------------------------------------------------------------------
void test_product_p5_and_p1_p4_p3_invariant() {
    const guest_ea fn = 0x70029000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kCall, fn, &analysis)) {
        return;
    }
    FunctionTable table;
    CHECK(insert_entry(table, fn, kCall.size(),
                       make_abi_base(RegSet::of(Reg::EAX))));
    const FunctionEntry* entry = table.find_by_ea(fn);
    CHECK(entry != nullptr);
    if (entry != nullptr) {
        CallEmitPlan plan = reg_plan(fn + 8, Gpr32::Ecx);
        GenerateInputs inputs;
        inputs.calls = std::span<const CallEmitPlan>(&plan, 1);
        LeafCodegenResult out;
        out.symbol = "SENTINEL_SYMBOL";
        out.declaration = "SENTINEL_DECL";
        out.definition = "SENTINEL_DEF";
        Diagnostic diagnostic;
        diagnostic.code = "SENTINEL_CODE";
        diagnostic.reason = "SENTINEL_REASON";
        const bool ok = age::engine::codegen::generate_function(
            *entry, analysis, inputs, &out, &diagnostic);
        CHECK(!ok);
        CHECK(out.symbol == "SENTINEL_SYMBOL" &&
              out.declaration == "SENTINEL_DECL" &&
              out.definition == "SENTINEL_DEF");
        CHECK(diagnostic.code == "gen.undef_value_use");
        CHECK(diagnostic.form ==
              std::optional<std::string>("call_arg_gpr_undefined"));
        CHECK(diagnostic.insn_ea == std::optional<guest_ea>(fn + 8));
    }

    // P1 -> P4 -> P3 output (call/claimed args/cleanup removed, sparse ids)
    // independently passes validate_a1_action_program.
    {
        const guest_ea caller_ea = 0x7002A000u;
        FunctionAnalysis caller;
        if (analyze_bytes(kCaller, caller_ea, &caller)) {
            auto bundle = std::make_shared<PlanBundle>();
            bundle->call_plans_revision = 1;
            CallEmitPlan plan;
            plan.call_ea = caller_ea + 0x0B;
            plan.host_symbol =
                "age::engine::generated::lift_fn_1_7002B000";
            CallArgSource arg0;
            arg0.kind = CallArgSource::Kind::Gpr;
            arg0.gpr = Gpr32::Eax;
            arg0.push_ea = caller_ea + 0x0A;
            CallArgSource arg1;
            arg1.kind = CallArgSource::Kind::Gpr;
            arg1.gpr = Gpr32::Ecx;
            arg1.push_ea = caller_ea + 0x09;
            plan.args = {arg0, arg1};
            bundle->call_plans = {plan};
            PipelineInputs inputs =
                base_inputs(caller, plan_view_for(caller_ea, bundle));
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P4CallResolutionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P3PlanBindingPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(run.action != nullptr);
            if (run.action != nullptr) {
                std::string reason;
                CHECK(age::engine::codegen::validate_a1_action_program(
                    *run.action, &reason));
            }
        }
    }
}

}  // namespace

int main() {
    test_callerabi_dependency_shape_and_requirement();
    test_a1_availability_optional_and_callerabi();
    test_availability_projection_and_machine_facts();
    test_p5_rule_matrix();
    test_p5_availability_fail_closed();
    test_product_p5_and_p1_p4_p3_invariant();
    if (g_failures != 0) {
        std::fprintf(stderr, "m2_availability_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m2_availability_probe: %d checks passed\n", g_checks);
    return 0;
}
