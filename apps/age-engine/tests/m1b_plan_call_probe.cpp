// Module 03 M1b-1a (second half) P4/P3/P5 candidate pass probe.
//
// Pure synthetic fixtures (analyze_function -> P1 -> manager candidate passes).
// No AGE asset, no product generate_function call, no global state, no
// aggregate count/EA pins. Covers:
//   - ActionIrVersion M1a/M1b dispatch and AbiCall payload validation;
//   - P4 CallResolution over Gpr/Imm32/Reg sources + cleanup, AbiCall payload,
//     removed claimed arg/cleanup with sparse NodeIds;
//   - P4 preserved non-Direct CallSite / unclaimed body push+AddEsp (not
//     dropped) and call-plan failure with no commit;
//   - P3 PlanBinding FrameStructure ExplicitDrop, plan validation, extra plan
//     ignored, plan-bound Preserved, sparse NodeIds;
//   - P4 -> P3 -> A1 on an M1b AbiCall action;
//   - P5 EffectValidation success/failure + PlanBundle-bound calls;
//   - shared support-failure per-EA enumeration equals the old first failure;
//   - M1a/M1b terminal sets and the P6/P7 manifests/boundaries.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_effect_validation.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_ir.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_validation.h"
#include "codegen/helper_catalog.h"
#include "codegen/import_thunks.h"
#include "codegen/ir.h"
#include "codegen/out_model.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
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
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallArgSource;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallResolutionError;
using age::engine::codegen::CallResolutionInputs;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::ImportThunkTable;
using age::engine::codegen::EmitterSupportFailure;
using age::engine::codegen::EmitterSupportFailureKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionValidationInputs;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::InputKind;
using age::engine::codegen::IrKind;
using age::engine::codegen::PassExecution;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::PlanBundle;
using age::engine::codegen::PlanIdentity;
using age::engine::codegen::PlanKind;
using age::engine::codegen::PlanView;
using age::engine::codegen::P3PlanBindingPass;
using age::engine::codegen::P4CallResolutionPass;
using age::engine::codegen::P5EffectValidationPass;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::kFlagCf;
using age::engine::codegen::kFlagOf;
using age::engine::codegen::kFlagSf;
using age::engine::codegen::kFlagZf;
using age::engine::codegen::kPassP3PlanBinding;
using age::engine::codegen::kPassP4CallResolution;
using age::engine::codegen::kPassP5EffectValidation;
using age::engine::codegen::kPassP1MachineToAction;
using age::engine::codegen::kPassA1ActionAnalyses;
using age::engine::codegen::make_m1a_helper_catalog;
using age::engine::codegen::make_plan_view;
using age::engine::codegen::p6_helper_selection_manifest;
using age::engine::codegen::kPassP7CppLowering;
using age::engine::codegen::P7CppLoweringPass;
using age::engine::codegen::p7_cpp_lowering_manifest;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::LoweringReturnShape;
using age::engine::codegen::fill_function_lowering_binding;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostSignature;
using age::engine::codegen::action::AbiCallArg;
using age::engine::codegen::action::AbiCallArgKind;
using age::engine::codegen::action::AbiCallPayload;
using age::engine::codegen::action::ActionIrVersion;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::ActionProgramValidation;
using age::engine::codegen::action::CallSitePayload;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::action_node_by_id;
using age::engine::codegen::action::validate_action_program;
using age::engine::codegen::Gpr32;
using age::engine::codegen::SourceRef;
using age::engine::codegen::ActionEffectFacts;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::AnalysisSubmission;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::InputDependency;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;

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

std::shared_ptr<const FunctionAnalysis> share(const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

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

const ActionNode* node_at(const ActionProgram& program, guest_ea ea) {
    for (const ActionNode& node : program.nodes) {
        if (!node.sources.empty() && node.sources.front().ea == ea) {
            return &node;
        }
    }
    return nullptr;
}

std::shared_ptr<const PlanView> plans_for(
    guest_ea function_ea, std::shared_ptr<const PlanBundle> bundle) {
    return std::make_shared<const PlanView>(
        make_plan_view(function_ea, std::move(bundle)));
}

std::shared_ptr<const PolicySnapshot> default_policy() {
    return std::make_shared<const PolicySnapshot>(PolicySnapshot{});
}

PipelineInputs base_inputs(const FunctionAnalysis& analysis,
                           std::shared_ptr<const PlanView> plans) {
    PipelineInputs inputs;
    inputs.machine = share(analysis);
    inputs.policy = default_policy();
    inputs.helpers =
        std::make_shared<const age::engine::codegen::HelperCatalog>(
            make_m1a_helper_catalog());
    inputs.plans = std::move(plans);
    return inputs;
}

bool contains_diag(const std::vector<age::engine::codegen::PassDiagnostic>& diags,
                   const char* code) {
    for (const auto& diag : diags) {
        if (diag.code == code) {
            return true;
        }
    }
    return false;
}

bool same_diagnostic(const Diagnostic& a, const Diagnostic& b) {
    return a.code == b.code && a.form == b.form && a.reason == b.reason &&
           a.fn_ea == b.fn_ea && a.insn_ea == b.insn_ea &&
           a.mnemonic == b.mnemonic;
}

// kCaller: 0x70001000, two stack-arg pushes (push ecx at +9, push eax at
// +10), direct call at +0x0B to 0x70002000 and add esp,8 cleanup at +0x10.
const Bytes kCaller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                       0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x0F,
                       0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
// kSimple: prologue + mov eax,ecx + return.
const Bytes kSimple = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
// kLeaveSimple: prologue + mov eax,ecx + leave epilogue.
const Bytes kLeaveSimple = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0xC9, 0xC3};
// kCallNoArgs: prologue + direct call (no pushes/cleanup) + return.
const Bytes kCallNoArgs = {0x55, 0x8B, 0xEC, 0xE8,
                           0x02, 0x00, 0x00, 0x00, 0x5D, 0xC3};
// kImmCall: prologue + push 5 + direct call + return.
const Bytes kImmCall = {0x55, 0x8B, 0xEC, 0x6A, 0x05, 0xE8,
                        0x02, 0x00, 0x00, 0x00, 0x5D, 0xC3};
// kIndirect: prologue + call eax + return.
const Bytes kIndirect = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
// kStackArgCall: prologue + push [ebp+8] + direct call + add esp,4 + return.
const Bytes kStackArgCall = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xE8,
                             0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04,
                             0x5D, 0xC3};
// kUnclaimed: prologue + body push eax + add esp,4 (no call) + return.
const Bytes kUnclaimed = {0x55, 0x8B, 0xEC, 0x50,
                          0x83, 0xC4, 0x04, 0x5D, 0xC3};
// kLea: prologue + lea eax,[ebp-4] + return (FramePlan required).
const Bytes kLea = {0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D, 0xC3};
// kP5Success: prologue + mov eax,1 + return (writes EAX, no reads).
const Bytes kP5Success = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00,
                          0x00, 0x5D, 0xC3};
// kCallEax: mov eax,1 + direct call (no args) + return.
const Bytes kCallEax = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                        0xE8, 0x02, 0x00, 0x00, 0x00, 0x5D, 0xC3};
// kEcxSetupCall: prologue + mov edx,imm + push edx + mov ecx,edx + direct
// call at +0x0B + mov eax,1 + return. The push is a call arg collected across
// the immediately preceding mov ecx,edx setup.
const Bytes kEcxSetupCall = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00,
                             0x52, 0x89, 0xD1, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
// kEcxSetupAbsoluteCall: prologue saving EBX + mov ebx,imm + push 0x22 +
// push ebx + mov ecx,[abs32] + direct call at +0x15 (decimal 21) +
// add esp,8 + mov eax,1 + pop ebx; pop ebp; ret. The two pushes are call args
// collected across the absolute memory ECX setup.
const Bytes kEcxSetupAbsoluteCall = {
    0x55, 0x8B, 0xEC, 0x53, 0xBB, 0x34, 0x12, 0x00, 0x00, 0x68, 0x22, 0x00,
    0x00, 0x00, 0x53, 0x8B, 0x0D, 0x00, 0x00, 0x40, 0x00, 0xE8, 0x00, 0x00,
    0x00, 0x00, 0x83, 0xC4, 0x08, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5B, 0x5D,
    0xC3};
// kEcxSetupLeaCall: the same shape with `lea ecx,[ebp-4]` at +0x0F and the
// direct call at +0x12 (decimal 18).
const Bytes kEcxSetupLeaCall = {
    0x55, 0x8B, 0xEC, 0x53, 0xBB, 0x34, 0x12, 0x00, 0x00, 0x68, 0x22, 0x00,
    0x00, 0x00, 0x53, 0x8D, 0x4D, 0xFC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x83,
    0xC4, 0x08, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5B, 0x5D, 0xC3};
// kValueComputeCall: prologue + push 0x11 + mov ecx,0x22 + push ecx + direct
// call at +0x0B + add esp,8 + mov eax,1 + return. The push ecx is a call arg
// collected across the immediately preceding mov ecx,imm value computation.
const Bytes kValueComputeCall = {
    0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xB9, 0x22, 0x00, 0x00, 0x00, 0x51,
    0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x08, 0xBA, 0x78, 0x56,
    0x34, 0x12, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};

// Covers support failures of at least three kinds in insn order: unclaimed
// body push (+3), 16-bit test (+4), LEA (+7).
const Bytes kSupportFailures = {0x55, 0x8B, 0xEC, 0x50, 0x66, 0x85, 0xC0,
                                0x8D, 0x45, 0xFC, 0x5D, 0xC3};

void test_action_ir_m1b_version_and_abicall() {
    const guest_ea fn = 0x70090000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kSimple, fn, &analysis)) {
        return;
    }
    const auto extracted = age::engine::codegen::extract_actions_m1a(analysis);
    CHECK(extracted.ok);
    if (!extracted.ok) {
        return;
    }
    CHECK(extracted.program.version == ActionIrVersion::M1a);

    // Build a valid M1b AbiCall in place of one Assign node.
    ActionProgram program = extracted.program;
    program.version = ActionIrVersion::M1b;
    ActionNode* target = nullptr;
    for (ActionNode& node : program.nodes) {
        if (node.kind == ActionKind::Assign) {
            target = &node;
            break;
        }
    }
    CHECK(target != nullptr);
    if (target == nullptr) {
        return;
    }
    const NodeId abi_id = target->id;
    target->kind = ActionKind::AbiCall;
    target->inputs.clear();
    target->outputs.clear();
    target->requirements.clear();
    target->effects = age::engine::codegen::action::EffectSet{};
    target->effects.is_call = true;
    target->effects.unknown = true;
    target->effects.may_throw = true;
    AbiCallPayload payload;
    payload.call_ea = target->sources.front().ea;
    payload.target_ea = 0x70092345u;
    payload.host_symbol = "age::engine::generated::lift_fn_1_70092345";
    AbiCallArg arg;
    arg.kind = AbiCallArgKind::Gpr;
    arg.gpr = Gpr32::Eax;
    arg.width_bits = 32;
    arg.push_ea = 0x70090011u;
    payload.args.push_back(arg);
    payload.has_cleanup = true;
    payload.cleanup_bytes = 8;
    payload.cleanup_ea = 0x70090012u;
    payload.result_gpr = Gpr32::Eax;
    payload.result_width_bits = 32;
    target->payload = payload;
    ActionProgramValidation validation;
    CHECK(validate_action_program(program, &validation));
    CHECK(action_node_by_id(program, abi_id) != nullptr);
    CHECK(action_node_by_id(program, abi_id)->kind == ActionKind::AbiCall);

    // M1a branch keeps rejecting AbiCall.
    ActionProgram m1a = program;
    m1a.version = ActionIrVersion::M1a;
    CHECK(!validate_action_program(m1a, &validation));
    CHECK(validation.code == "action.abicall_unimplemented");

    // Unsupported versions are rejected.
    ActionProgram bad_version = program;
    bad_version.version = static_cast<ActionIrVersion>(99);
    CHECK(!validate_action_program(bad_version, &validation));
    CHECK(validation.code == "action.version");

    // Reg argument must be ECX at args[0] with push_ea 0.
    {
        ActionProgram bad = program;
        ActionNode* node = nullptr;
        for (ActionNode& candidate : bad.nodes) {
            if (candidate.id == abi_id) {
                node = &candidate;
            }
        }
        auto& p = std::get<AbiCallPayload>(node->payload);
        p.args.clear();
        AbiCallArg reg;
        reg.kind = AbiCallArgKind::Reg;
        reg.gpr = Gpr32::Eax;
        reg.push_ea = 0;
        p.args.push_back(reg);
        CHECK(!validate_action_program(bad, &validation));
        CHECK(validation.code == "action.abicall_arg");
    }
    // Cleanup metadata consistency.
    {
        ActionProgram bad = program;
        for (ActionNode& candidate : bad.nodes) {
            if (candidate.id == abi_id) {
                auto& p = std::get<AbiCallPayload>(candidate.payload);
                p.has_cleanup = true;
                p.cleanup_ea = 0;
            }
        }
        CHECK(!validate_action_program(bad, &validation));
        CHECK(validation.code == "action.abicall_cleanup");
    }
    // AbiCall must keep exactly the call source EA.
    {
        ActionProgram bad = program;
        for (ActionNode& candidate : bad.nodes) {
            if (candidate.id == abi_id) {
                candidate.sources.push_back(
                    age::engine::codegen::SourceRef{
                        candidate.sources.front().ea + 4, 1});
            }
        }
        CHECK(!validate_action_program(bad, &validation));
        CHECK(validation.code == "action.abicall_source");
    }
    // Result is the 32-bit EAX return.
    {
        ActionProgram bad = program;
        for (ActionNode& candidate : bad.nodes) {
            if (candidate.id == abi_id) {
                auto& p = std::get<AbiCallPayload>(candidate.payload);
                p.result_gpr = Gpr32::Ecx;
            }
        }
        CHECK(!validate_action_program(bad, &validation));
        CHECK(validation.code == "action.abicall_result");
    }
}

PlanBundle caller_bundle() {
    PlanBundle bundle;
    bundle.call_plans_revision = 1;
    CallEmitPlan plan;
    plan.call_ea = 0x7000100Bu;
    plan.host_symbol = "age::engine::generated::lift_fn_1_70002000";
    CallArgSource arg0;
    arg0.kind = CallArgSource::Kind::Gpr;
    arg0.gpr = Gpr32::Eax;
    arg0.push_ea = 0x7000100Au;
    CallArgSource arg1;
    arg1.kind = CallArgSource::Kind::Gpr;
    arg1.gpr = Gpr32::Ecx;
    arg1.push_ea = 0x70001009u;
    plan.args = {arg0, arg1};
    bundle.call_plans = {plan};
    return bundle;
}

void test_p4_all_sources_cleanup() {
    const guest_ea fn = 0x70001000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kCaller, fn, &analysis)) {
        return;
    }
    PlanBundle bundle = caller_bundle();
    PipelineInputs inputs = base_inputs(
        analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.revision == 2);
    CHECK(run.action != nullptr);
    CHECK(run.action != nullptr && run.action->version == ActionIrVersion::M1b);
    CHECK(run.executions.size() == 2);
    if (run.action == nullptr) {
        return;
    }
    const ActionNode* abi = node_at(*run.action, 0x7000100Bu);
    CHECK(abi != nullptr);
    if (abi == nullptr) {
        return;
    }
    CHECK(abi->kind == ActionKind::AbiCall);
    CHECK(abi->sources.size() == 1);
    CHECK(abi->effects.is_call);
    CHECK(abi->effects.unknown);
    const auto& payload = std::get<AbiCallPayload>(abi->payload);
    CHECK(payload.call_ea == 0x7000100Bu);
    CHECK(payload.target_ea == 0x70002000u);
    CHECK(payload.host_symbol ==
          "age::engine::generated::lift_fn_1_70002000");
    CHECK(payload.args.size() == 2);
    if (payload.args.size() == 2) {
        CHECK(payload.args[0].kind == AbiCallArgKind::Gpr);
        CHECK(payload.args[0].gpr == Gpr32::Eax);
        CHECK(payload.args[0].push_ea == 0x7000100Au);
        CHECK(payload.args[1].kind == AbiCallArgKind::Gpr);
        CHECK(payload.args[1].gpr == Gpr32::Ecx);
        CHECK(payload.args[1].push_ea == 0x70001009u);
    }
    CHECK(payload.has_cleanup);
    CHECK(payload.cleanup_bytes == 8);
    CHECK(payload.cleanup_ea == 0x70001010u);
    CHECK(payload.result_gpr == Gpr32::Eax);
    CHECK(payload.result_width_bits == 32);
    // Claimed arg/cleanup nodes are removed; NodeIds stay sparse (no
    // renumbering).
    CHECK(node_at(*run.action, 0x70001009u) == nullptr);
    CHECK(node_at(*run.action, 0x7000100Au) == nullptr);
    CHECK(node_at(*run.action, 0x70001010u) == nullptr);
    bool saw_high_id = false;
    for (const ActionNode& node : run.action->nodes) {
        if (node.kind == ActionKind::Return) {
            saw_high_id = node.id.value >= 10;
        }
    }
    CHECK(saw_high_id);
    ActionProgramValidation validation;
    CHECK(validate_action_program(*run.action, &validation));

}

void test_p4_imm32_and_reg_sources() {
    // Imm32 argument + no cleanup.
    {
        const guest_ea fn = 0x70003000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kImmCall, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        CallEmitPlan plan;
        plan.call_ea = fn + 5;
        plan.host_symbol = "age::engine::generated::lift_fn_1_7000300C";
        CallArgSource arg;
        arg.kind = CallArgSource::Kind::Imm32;
        arg.imm = 5;
        arg.push_ea = fn + 3;
        plan.args = {arg};
        bundle.call_plans = {plan};
        PipelineInputs inputs = base_inputs(
            analysis,
            plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* abi = node_at(*run.action, fn + 5);
        CHECK(abi != nullptr && abi->kind == ActionKind::AbiCall);
        if (abi == nullptr) {
            return;
        }
        const auto& payload = std::get<AbiCallPayload>(abi->payload);
        CHECK(payload.args.size() == 1);
        if (payload.args.size() == 1) {
            CHECK(payload.args[0].kind == AbiCallArgKind::Imm32);
            CHECK(payload.args[0].imm == 5);
            CHECK(payload.args[0].push_ea == fn + 3);
        }
        CHECK(!payload.has_cleanup);
        CHECK(payload.cleanup_bytes == 0);
        CHECK(payload.cleanup_ea == 0);
        CHECK(node_at(*run.action, fn + 3) == nullptr);
    }
    // Reg (F2a ECX) source with no pushes.
    {
        const guest_ea fn = 0x70004000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kCallNoArgs, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        CallEmitPlan plan;
        plan.call_ea = fn + 3;
        plan.host_symbol = "age::engine::generated::lift_fn_1_7000400A";
        CallArgSource arg;
        arg.kind = CallArgSource::Kind::Reg;
        arg.gpr = Gpr32::Ecx;
        arg.push_ea = 0;
        plan.args = {arg};
        bundle.call_plans = {plan};
        PipelineInputs inputs = base_inputs(
            analysis,
            plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* abi = node_at(*run.action, fn + 3);
        CHECK(abi != nullptr && abi->kind == ActionKind::AbiCall);
        if (abi == nullptr) {
            return;
        }
        const auto& payload = std::get<AbiCallPayload>(abi->payload);
        CHECK(payload.args.size() == 1);
        if (payload.args.size() == 1) {
            CHECK(payload.args[0].kind == AbiCallArgKind::Reg);
            CHECK(payload.args[0].gpr == Gpr32::Ecx);
            CHECK(payload.args[0].push_ea == 0);
        }
        // The Reg-plan call resolved with no arg/cleanup nodes left behind.
        CHECK(node_at(*run.action, fn + 3) == abi);
    }
}

void test_p4_stack_arg_source() {
    const guest_ea fn = 0x7000D000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kStackArgCall, fn, &analysis)) {
        return;
    }
    CHECK(analysis.facts.call_sites.size() == 1);
    if (analysis.facts.call_sites.size() == 1) {
        const CallSiteFact& site = analysis.facts.call_sites[0];
        CHECK(site.ea == fn + 6);
        CHECK(site.args.size() == 1);
        if (site.args.size() == 1) {
            CHECK(site.args[0].kind == CallArgFact::Kind::StackArg);
            CHECK(site.args[0].stack_disp == 8);
            CHECK(site.args[0].source_ea == fn + 3);
            CHECK(site.args[0].stack_off == 0u);
        }
    }
    const auto run_with_disp = [&](std::int32_t stack_disp,
                                   CallArgSource::Kind kind,
                                   PassManagerResult* out) {
        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        CallEmitPlan plan;
        plan.call_ea = fn + 6;
        plan.host_symbol = "age::engine::generated::lift_fn_1_7000D100";
        CallArgSource arg;
        arg.kind = kind;
        arg.stack_disp = stack_disp;
        arg.imm = static_cast<u32>(stack_disp);
        arg.push_ea = fn + 3;
        plan.args = {arg};
        bundle.call_plans = {plan};
        PipelineInputs inputs = base_inputs(
            analysis,
            plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        *out = manager.run();
    };

    PassManagerResult run;
    run_with_disp(8, CallArgSource::Kind::StackArg, &run);
    CHECK(run.ok);
    CHECK(run.revision == 2);
    CHECK(run.action != nullptr);
    if (run.action == nullptr) {
        return;
    }
    const ActionNode* abi = node_at(*run.action, fn + 6);
    CHECK(abi != nullptr && abi->kind == ActionKind::AbiCall);
    if (abi != nullptr) {
        const auto& payload = std::get<AbiCallPayload>(abi->payload);
        CHECK(payload.args.size() == 1);
        if (payload.args.size() == 1) {
            CHECK(payload.args[0].kind == AbiCallArgKind::StackArg);
            CHECK(payload.args[0].stack_disp == 8);
            CHECK(payload.args[0].push_ea == fn + 3);
        }
    }
    CHECK(node_at(*run.action, fn + 3) == nullptr);
    ActionProgramValidation validation;
    CHECK(validate_action_program(*run.action, &validation));

    // A plan stack dispersion that disagrees with the CallArgFact is rejected
    // by validate_call_plans; P4 does not commit.
    PassManagerResult bad;
    run_with_disp(12, CallArgSource::Kind::StackArg, &bad);
    CHECK(!bad.ok);
    CHECK(bad.revision == 1);
    CHECK(bad.action != nullptr &&
          bad.action->version == ActionIrVersion::M1a);
    CHECK(contains_diag(bad.diagnostics, "gen.call_plan_mismatch"));

    // A plan that claims Imm32 for a StackArg fact is likewise rejected.
    PassManagerResult wrong_kind;
    run_with_disp(8, CallArgSource::Kind::Imm32, &wrong_kind);
    CHECK(!wrong_kind.ok);
    CHECK(wrong_kind.revision == 1);
    CHECK(contains_diag(wrong_kind.diagnostics, "gen.call_plan_mismatch"));
}

void test_p4_preserved_non_direct_and_unclaimed() {
    // Non-Direct CallSite with a plan: preserved, not converted.
    {
        const guest_ea fn = 0x70005000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kIndirect, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        CallEmitPlan plan;
        plan.call_ea = fn + 3;
        plan.host_symbol = "unused::symbol";
        bundle.call_plans = {plan};
        PipelineInputs inputs = base_inputs(
            analysis,
            plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 1);  // P4 changed nothing
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* site = node_at(*run.action, fn + 3);
        CHECK(site != nullptr && site->kind == ActionKind::CallSite);
        CHECK(run.action->version == ActionIrVersion::M1a);
    }
    // Unclaimed body push + unclaimed add esp: preserved, never dropped (H1).
    {
        const guest_ea fn = 0x70006000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kUnclaimed, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        bundle.call_plans_revision = 0;
        PipelineInputs inputs = base_inputs(
            analysis,
            plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        bool saw_push = false;
        bool saw_cleanup = false;
        for (const ActionNode& node : run.action->nodes) {
            if (node.kind == ActionKind::CallArgPush) {
                saw_push = true;
            }
            if (node.kind == ActionKind::CallCleanup) {
                saw_cleanup = true;
            }
        }
        CHECK(saw_push);
        CHECK(saw_cleanup);
    }
}

void test_p4_failure_atomic() {
    const guest_ea fn = 0x70007000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kCaller, fn, &analysis)) {
        return;
    }
    // No plan for the direct call site: shared validate_call_plans fails with
    // the old diagnostic; P1 is committed, P4 is not.
    PlanBundle bundle;
    PipelineInputs inputs = base_inputs(
        analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    const PassManagerResult run = manager.run();
    CHECK(!run.ok);
    CHECK(run.revision == 1);
    CHECK(run.action != nullptr);
    CHECK(run.action != nullptr &&
          run.action->revision == 1);
    CHECK(run.action != nullptr &&
          run.action->version == ActionIrVersion::M1a);
    CHECK(run.executions.size() == 2);
    if (run.executions.size() == 2) {
        CHECK(run.executions[0].committed);
        CHECK(!run.executions[1].committed);
    }
    CHECK(contains_diag(run.diagnostics, "gen.call_plan_missing"));
    bool saw_call = false;
    for (const auto& diagnostic : run.diagnostics) {
        if (diagnostic.code == "gen.call_plan_missing") {
            saw_call = true;
            CHECK(diagnostic.form == "function_call_plan");
            CHECK(diagnostic.function_ea == fn);
            CHECK(diagnostic.insn_ea == fn + 0x0B);
            CHECK(diagnostic.mnemonic == std::optional<std::string>("call"));
            CHECK(diagnostic.pass ==
                  std::optional<std::string>(kPassP4CallResolution));
        }
    }
    CHECK(saw_call);
}

void test_p3_frame_structure_drop() {
    const guest_ea fn = 0x70008000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kSimple, fn, &analysis)) {
        return;
    }
    PlanBundle bundle;
    PipelineInputs inputs = base_inputs(
        analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P3PlanBindingPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.revision == 2);
    CHECK(run.action != nullptr);
    if (run.action == nullptr) {
        return;
    }
    CHECK(run.action->version == ActionIrVersion::M1a);
    for (const ActionNode& node : run.action->nodes) {
        CHECK(node.kind != ActionKind::FrameStructure);
    }
    // NodeIds are sparse (no renumbering): the Assign/Return keep their P1
    // IDs (3 and 6) while 1/2/5 are gone.
    const ActionNode* assign = node_at(*run.action, fn + 3);
    CHECK(assign != nullptr);
    if (assign != nullptr) {
        CHECK(assign->id.value == 3);
    }
    ActionProgramValidation validation;
    CHECK(validate_action_program(*run.action, &validation));

    // Leave epilogue: P1 maps the single leave instruction to
    // FrameStructure/Leave and P3 absorbs it with the other frame structures
    // (NodeIds stay sparse and the program stays valid).
    {
        const guest_ea leave_fn = 0x70008080u;
        FunctionAnalysis leave_analysis;
        if (!analyze_bytes(kLeaveSimple, leave_fn, &leave_analysis)) {
            return;
        }
        PlanBundle leave_bundle;
        PipelineInputs leave_inputs = base_inputs(
            leave_analysis, plans_for(leave_fn,
                                      std::make_shared<const PlanBundle>(
                                          leave_bundle)));
        PassManager leave_manager(std::move(leave_inputs));
        leave_manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        leave_manager.add_pass(std::make_unique<P3PlanBindingPass>());
        const PassManagerResult leave_run = leave_manager.run();
        CHECK(leave_run.ok);
        CHECK(leave_run.revision == 2);
        CHECK(leave_run.action != nullptr);
        if (leave_run.action == nullptr) {
            return;
        }
        for (const ActionNode& node : leave_run.action->nodes) {
            CHECK(node.kind != ActionKind::FrameStructure);
        }
        CHECK(node_at(*leave_run.action, leave_fn + 5u) == nullptr);
        const ActionNode* assign =
            node_at(*leave_run.action, leave_fn + 3u);
        CHECK(assign != nullptr);
        if (assign != nullptr) {
            CHECK(assign->id.value == 3);
        }
        const ActionNode* ret = node_at(*leave_run.action, leave_fn + 6u);
        CHECK(ret != nullptr);
        if (ret != nullptr) {
            CHECK(ret->id.value == 5);
        }
        ActionProgramValidation leave_validation;
        CHECK(validate_action_program(*leave_run.action, &leave_validation));
        guest_ea duplicate_ea = 0;
        NodeId first;
        NodeId second;
        CHECK(age::engine::codegen::action::action_sources_unique(
            *leave_run.action, &duplicate_ea, &first, &second));
    }

    // Hotpatch entry prefix: P3 still drops the FrameStructure nodes but keeps
    // the prefix Nop; only P6 drops the Nop (ExplicitDrop via A1 no-effect).
    {
        const guest_ea hotpatch_fn = 0x70008090u;
        const Bytes hotpatch_simple = {0x8B, 0xFF, 0x55, 0x8B, 0xEC,
                                       0x89, 0xC8, 0xC9, 0xC3};
        FunctionAnalysis hotpatch_analysis;
        if (!analyze_bytes(hotpatch_simple, hotpatch_fn, &hotpatch_analysis)) {
            return;
        }
        PlanBundle hotpatch_bundle;
        PipelineInputs hotpatch_inputs = base_inputs(
            hotpatch_analysis,
            plans_for(hotpatch_fn,
                      std::make_shared<const PlanBundle>(hotpatch_bundle)));
        PassManager hotpatch_manager(std::move(hotpatch_inputs));
        hotpatch_manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        hotpatch_manager.add_pass(std::make_unique<P3PlanBindingPass>());
        const PassManagerResult hotpatch_run = hotpatch_manager.run();
        CHECK(hotpatch_run.ok);
        CHECK(hotpatch_run.revision == 2);
        CHECK(hotpatch_run.action != nullptr);
        if (hotpatch_run.action == nullptr) {
            return;
        }
        for (const ActionNode& node : hotpatch_run.action->nodes) {
            CHECK(node.kind != ActionKind::FrameStructure);
        }
        const ActionNode* prefix = node_at(*hotpatch_run.action, hotpatch_fn);
        CHECK(prefix != nullptr);
        if (prefix != nullptr) {
            CHECK(prefix->kind == ActionKind::Nop);
            CHECK(prefix->id.value == 1);
        }
        CHECK(node_at(*hotpatch_run.action, hotpatch_fn + 2u) == nullptr);
        CHECK(node_at(*hotpatch_run.action, hotpatch_fn + 3u) == nullptr);
        CHECK(node_at(*hotpatch_run.action, hotpatch_fn + 7u) == nullptr);
        const ActionNode* assign =
            node_at(*hotpatch_run.action, hotpatch_fn + 5u);
        CHECK(assign != nullptr);
        if (assign != nullptr) {
            CHECK(assign->id.value == 4);
        }
        const ActionNode* ret =
            node_at(*hotpatch_run.action, hotpatch_fn + 8u);
        CHECK(ret != nullptr);
        if (ret != nullptr) {
            CHECK(ret->id.value == 6);
        }
        ActionProgramValidation hotpatch_validation;
        CHECK(
            validate_action_program(*hotpatch_run.action, &hotpatch_validation));
        guest_ea hotpatch_duplicate_ea = 0;
        NodeId hotpatch_first;
        NodeId hotpatch_second;
        CHECK(age::engine::codegen::action::action_sources_unique(
            *hotpatch_run.action, &hotpatch_duplicate_ea, &hotpatch_first,
            &hotpatch_second));

        PlanBundle p6_bundle;
        PipelineInputs p6_inputs = base_inputs(
            hotpatch_analysis,
            plans_for(
                hotpatch_fn,
                std::make_shared<const PlanBundle>(p6_bundle)));
        p6_inputs.terminal_set =
            std::make_shared<const age::engine::codegen::P7TerminalSet>(
                age::engine::codegen::make_m1b_terminal_set());
        PassManager p6_manager(std::move(p6_inputs));
        p6_manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        p6_manager.add_pass(std::make_unique<P3PlanBindingPass>());
        p6_manager.add_pass(std::make_unique<
                            age::engine::codegen::A1ActionAnalysesPass>());
        p6_manager.add_pass(std::make_unique<
                            age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult p6_run = p6_manager.run();
        CHECK(p6_run.ok);
        CHECK(p6_run.action != nullptr);
        const AnalysisIdentity plan_identity{
            AnalysisId::ActionLoweringPlan,
            UnitId{UnitKind::Function, 0, hotpatch_fn}};
        CacheStamp plan_stamp;
        CHECK(p6_manager.analyses().find_entry_stamp(plan_identity,
                                                     &plan_stamp));
        const std::shared_ptr<const age::engine::codegen::ActionLoweringPlan>
            plan = p6_manager.analyses()
                       .get<age::engine::codegen::ActionLoweringPlan>(
                           plan_identity, plan_stamp);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(!plan->support_failure.has_value());
            bool saw_nop_drop = false;
            for (const auto& decision : plan->decisions) {
                if (decision.node.value == 1) {
                    saw_nop_drop = true;
                    CHECK(decision.kind ==
                          age::engine::codegen::LoweringKind::ExplicitDrop);
                }
            }
            CHECK(saw_nop_drop);
        }
    }
}

void test_p3_plan_validation_and_extra_plan_ignored() {
    // LEA requires a FramePlan: missing fails with the old diagnostic.
    {
        const guest_ea fn = 0x7000A000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kLea, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P3PlanBindingPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.revision == 1);
        CHECK(run.executions.size() == 2);
        CHECK(contains_diag(run.diagnostics, "gen.frame_plan_missing"));
        for (const auto& diagnostic : run.diagnostics) {
            if (diagnostic.code == "gen.frame_plan_missing") {
                CHECK(diagnostic.form == "function_frame_plan");
                CHECK(diagnostic.function_ea == fn);
                CHECK(diagnostic.insn_ea == fn + 3);
                CHECK(diagnostic.pass ==
                      std::optional<std::string>(kPassP3PlanBinding));
            }
        }
    }
    // Present FramePlan: LEA AddressOf is Preserved, frame structures dropped.
    {
        const guest_ea fn = 0x7000B000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kLea, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        bundle.frame_plan_revision = 1;
        age::engine::threads::FramePlan frame;
        frame.function_ea = fn;
        age::engine::threads::FrameSlot slot;
        slot.ebp_disp = -4;
        slot.size_bytes = 4;
        slot.kind = age::engine::threads::FrameSlotKind::Materialized;
        slot.purpose = age::engine::threads::FrameSlotPurpose::AddressTakenLocal;
        frame.materialized.push_back(slot);
        bundle.frame_plan = frame;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P3PlanBindingPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* address = node_at(*run.action, fn + 3);
        CHECK(address != nullptr &&
              address->kind == ActionKind::AddressOf);
        for (const ActionNode& node : run.action->nodes) {
            CHECK(node.kind != ActionKind::FrameStructure);
        }
    }
    // Extra frame/EH plans for a function that does not require them are
    // ignored (wrong identity / incomplete plan never fails P3).
    {
        const guest_ea fn = 0x7000C000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kSimple, fn, &analysis)) {
            return;
        }
        PlanBundle bundle;
        bundle.frame_plan_revision = 7;
        age::engine::threads::FramePlan frame;
        frame.function_ea = 0xDEADBEEFu;
        bundle.frame_plan = frame;
        bundle.eh_plan_revision = 7;
        age::engine::eh::EhEmitPlan eh;
        eh.complete = false;
        eh.entry_bound = false;
        eh.function_entry_ea = 0xDEADBEEFu;
        bundle.eh_emit_plan = eh;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P3PlanBindingPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action != nullptr) {
            for (const ActionNode& node : run.action->nodes) {
                CHECK(node.kind != ActionKind::FrameStructure);
            }
        }
    }
    // EH plan required (synthetic segment-access fact on an otherwise simple
    // analysis): missing fails; a complete/entry-bound plan passes.
    {
        const guest_ea fn = 0x7000D000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kSimple, fn, &analysis)) {
            return;
        }
        age::engine::codegen::SegmentAccessFact access;
        access.site_ea = fn + 3;
        access.segment = age::engine::codegen::SegmentAccessFact::Segment::Fs;
        access.access = age::engine::codegen::SegmentAccessFact::Access::Read;
        access.offset = 0;
        access.width_bits = 32;
        access.reg = Reg::EAX;
        access.eh_node = false;
        analysis.facts.segment_accesses.push_back(access);
        {
            PlanBundle bundle;
            PipelineInputs inputs = base_inputs(
                analysis,
                plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<P3PlanBindingPass>());
            const PassManagerResult run = manager.run();
            CHECK(!run.ok);
            CHECK(contains_diag(run.diagnostics, "gen.eh_emit_plan_missing"));
        }
        {
            PlanBundle bundle;
            bundle.eh_plan_revision = 1;
            age::engine::eh::EhEmitPlan eh;
            eh.complete = true;
            eh.entry_bound = true;
            eh.function_entry_ea = fn;
            bundle.eh_emit_plan = eh;
            PipelineInputs inputs = base_inputs(
                analysis,
                plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<P3PlanBindingPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(run.action != nullptr);
        }
    }
}

void test_p4_then_p3_then_a1() {
    const guest_ea fn = 0x70001000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kCaller, fn, &analysis)) {
        return;
    }
    PlanBundle bundle = caller_bundle();
    PipelineInputs inputs = base_inputs(
        analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    manager.add_pass(std::make_unique<P3PlanBindingPass>());
    manager.add_pass(std::make_unique<
                     age::engine::codegen::A1ActionAnalysesPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.revision == 3);  // P1, P4, P3 (A1 does not bump revision)
    CHECK(run.action != nullptr);
    if (run.action == nullptr) {
        return;
    }
    CHECK(run.action->version == ActionIrVersion::M1b);
    const ActionNode* abi = node_at(*run.action, fn + 0x0B);
    CHECK(abi != nullptr && abi->kind == ActionKind::AbiCall);
    CHECK(manager.analyses().size() == 4);
    // A1 published ActionEffectFacts for the M1b AbiCall with the control
    // effect consistent with CallSite.
    CacheStamp effects_stamp;
    effects_stamp.policy = PolicyId::M1aDefault;
    effects_stamp.deps = {
        InputDependency{age::engine::codegen::InputKind::Action,
                        UnitId{UnitKind::Function, 0, fn}, run.revision,
                        PlanIdentity{}},
        InputDependency{age::engine::codegen::InputKind::Policy,
                        UnitId{UnitKind::Policy, 0,
                               static_cast<u64>(PolicyId::M1aDefault)},
                        0, PlanIdentity{}}};
    std::string error;
    CHECK(age::engine::codegen::canonicalize(&effects_stamp, &error));
    const std::shared_ptr<const ActionEffectFacts> facts =
        manager.analyses().get<ActionEffectFacts>(
            AnalysisIdentity{AnalysisId::ActionEffectFacts,
                             UnitId{UnitKind::Function, 0, fn}},
            effects_stamp);
    CHECK(facts != nullptr);
    if (facts != nullptr && abi != nullptr) {
        bool saw_control = false;
        for (const auto& node : facts->nodes) {
            if (node.node == abi->id) {
                saw_control = node.has_control_effect;
            }
        }
        CHECK(saw_control);
    }
}

bool insert_entry(FunctionTable& table, guest_ea ea, std::size_t length,
                  const GuestAbi& abi) {
    ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = 0;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), 1,
                          RangeRole::NormalBody};
    return table.insert(root, abi, range, nullptr);
}

GuestAbi make_abi(RegSet writes, RegSet ret_regs) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = 0;
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = ret_regs;
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

GuestAbi make_call_target_abi(bool is_this, std::size_t stack_params,
                              CleanupOwner owner, u16 ret_imm) {
    GuestAbi abi = make_abi(RegSet::of(Reg::EAX), RegSet::of(Reg::EAX));
    abi.cleanup.owner = owner;
    abi.cleanup.ret_imm_bytes = ret_imm;
    if (is_this) {
        GuestParam this_param;
        this_param.index = 0;
        this_param.cls = AbiClass::I32;
        this_param.size = 4;
        this_param.is_this = true;
        this_param.loc.kind = Location::Kind::Reg;
        this_param.loc.reg = Reg::ECX;
        this_param.loc.reg_hi = Reg::NONE;
        this_param.loc.reg_width = 32;
        this_param.loc.size = 4;
        abi.params.push_back(this_param);
        abi.this_unused = false;
        abi.this_loc.kind = Location::Kind::Reg;
        abi.this_loc.reg = Reg::ECX;
        abi.this_loc.reg_hi = Reg::NONE;
        abi.this_loc.reg_width = 32;
        abi.this_loc.size = 4;
    }
    for (std::size_t i = 0; i < stack_params; ++i) {
        GuestParam p;
        p.index = static_cast<u16>(abi.params.size());
        p.cls = AbiClass::I32;
        p.size = 4;
        p.is_this = false;
        p.loc.kind = Location::Kind::Stack;
        p.loc.reg = Reg::NONE;
        p.loc.reg_hi = Reg::NONE;
        p.loc.reg_width = 32;
        p.loc.stack_off = static_cast<u16>(i * 4);
        p.loc.size = 4;
        abi.params.push_back(p);
    }
    abi.params_count = static_cast<u16>(abi.params.size());
    return abi;
}

GenerationValidationInputs merged_validation(const FunctionEntry& entry) {
    GenerationValidationInputs validation;
    validation.abi = &entry.abi;
    validation.whole.entry_live_in = RegSet{};
    validation.whole.require_exit_writes_equal_abi = true;
    validation.whole.require_exit_writes_contain_eax = false;
    validation.whole.require_stack_arg_reads_map_to_abi_params = true;
    validation.require_return_defs_contain_eax = true;
    validation.enforce_gpr_definedness = true;
    validation.allowed_entry_live_in = RegSet{};
    validation.whole.entry_live_in = RegSet{};
    return validation;
}

void test_p5_effect_validation() {
    const RegSet eax = RegSet::of(Reg::EAX);
    // Success: P1 -> A1 -> P5. P5 still reads no Action IR, but it consumes
    // A1's ActionAvailability; the PlanBundle is empty and validation is merged
    // from entry+driver.
    {
        const guest_ea fn = 0x70010000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kP5Success, fn, &analysis)) {
            return;
        }
        FunctionTable table;
        CHECK(insert_entry(table, fn, kP5Success.size(),
                           make_abi(eax, eax)));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        FunctionValidationInputs fvi;
        fvi.entry = entry;
        fvi.validation = merged_validation(*entry);
        PlanBundle bundle;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 1);
        CHECK(run.action != nullptr);
        CHECK(run.output == nullptr);
        CHECK(run.executions.size() == 3);
        if (run.executions.size() == 3) {
            CHECK(run.executions[0].pass == kPassP1MachineToAction);
            CHECK(run.executions[0].committed);
            CHECK(run.executions[1].pass == kPassA1ActionAnalyses);
            CHECK(run.executions[1].committed);
            CHECK(run.executions[2].pass == kPassP5EffectValidation);
            CHECK(run.executions[2].committed);
        }
    }
    // Failure: entry ABI writes disagree with canonical exit_writes -> old
    // gen.abi_missing / function_abi_writes mapping, no commit.
    {
        const guest_ea fn = 0x70011000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kP5Success, fn, &analysis)) {
            return;
        }
        FunctionTable table;
        RegSet eax_ecx = RegSet::of(Reg::EAX);
        eax_ecx.add(Reg::ECX);
        CHECK(insert_entry(table, fn, kP5Success.size(),
                           make_abi(eax_ecx, eax)));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        FunctionValidationInputs fvi;
        fvi.entry = entry;
        fvi.validation = merged_validation(*entry);
        PlanBundle bundle;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(contains_diag(run.diagnostics, "gen.abi_missing"));
        for (const auto& diagnostic : run.diagnostics) {
            if (diagnostic.code == "gen.abi_missing") {
                CHECK(diagnostic.form == "function_abi_writes");
                CHECK(diagnostic.function_ea == fn);
                CHECK(diagnostic.pass ==
                      std::optional<std::string>(kPassP5EffectValidation));
            }
        }
    }
    // Failure: codegen_writes does not cover a declared return register.
    {
        const guest_ea fn = 0x70012000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kP5Success, fn, &analysis)) {
            return;
        }
        FunctionTable table;
        RegSet eax_edx = RegSet::of(Reg::EAX);
        eax_edx.add(Reg::EDX);
        CHECK(insert_entry(table, fn, kP5Success.size(),
                           make_abi(eax, eax_edx)));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        FunctionValidationInputs fvi;
        fvi.entry = entry;
        fvi.validation = merged_validation(*entry);
        PlanBundle bundle;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(contains_diag(run.diagnostics, "gen.abi_missing"));
        for (const auto& diagnostic : run.diagnostics) {
            if (diagnostic.code == "gen.abi_missing") {
                CHECK(diagnostic.form == "function_abi_writes");
                CHECK(diagnostic.reason.find("codegen write set") !=
                      std::string::npos);
            }
        }
    }
    // PlanBundle-bound calls: a Reg ECX plan for a call where ECX is undefined
    // fails the F2a call-argument check (no dangling span).
    {
        const guest_ea fn = 0x70013000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kCallEax, fn, &analysis)) {
            return;
        }
        FunctionTable table;
        CHECK(insert_entry(table, fn, kCallEax.size(), make_abi(eax, eax)));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        FunctionValidationInputs fvi;
        fvi.entry = entry;
        fvi.validation = merged_validation(*entry);
        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        CallEmitPlan plan;
        plan.call_ea = fn + 8;
        plan.host_symbol = "age::engine::generated::lift_fn_1_7001300F";
        CallArgSource arg;
        arg.kind = CallArgSource::Kind::Reg;
        arg.gpr = Gpr32::Ecx;
        arg.push_ea = 0;
        plan.args = {arg};
        bundle.call_plans = {plan};
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(contains_diag(run.diagnostics, "gen.undef_value_use"));
        for (const auto& diagnostic : run.diagnostics) {
            if (diagnostic.code == "gen.undef_value_use") {
                CHECK(diagnostic.form == "call_arg_gpr_undefined");
                CHECK(diagnostic.insn_ea == fn + 8);
            }
        }
    }
}

void test_early_push_p4_p5() {
    // Synthetic thiscall A(L=0) + pure Stack B(L=8): early immediate push is
    // deferred across A and consumed by B; P4 claims/removes by plan push_ea.
    {
        constexpr guest_ea fn = 0x7000A000u;
        constexpr guest_ea target_a_ea = 0x7000B000u;
        constexpr guest_ea target_b_ea = 0x7000C000u;
        const guest_ea early_push_ea = fn + 8u;
        const guest_ea call_a_ea = fn + 15u;
        const guest_ea own_push_ea = fn + 20u;
        const guest_ea call_b_ea = fn + 25u;
        const guest_ea setup_ea = fn + 13u;
        Bytes code = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00, 0x68,
                      0x11, 0x11, 0x11, 0x11, 0x89, 0xD1, 0xE8, 0x00, 0x00,
                      0x00, 0x00, 0x68, 0x22, 0x22, 0x22, 0x22, 0xE8, 0x00,
                      0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D,
                      0xC3};
        const auto patch_call = [](Bytes& bytes, std::size_t rel_at,
                                   guest_ea call_ea, guest_ea target_ea) {
            const u32 rel = static_cast<u32>(target_ea - (call_ea + 5u));
            bytes[rel_at + 0] = static_cast<u8>(rel & 0xFFu);
            bytes[rel_at + 1] = static_cast<u8>((rel >> 8) & 0xFFu);
            bytes[rel_at + 2] = static_cast<u8>((rel >> 16) & 0xFFu);
            bytes[rel_at + 3] = static_cast<u8>((rel >> 24) & 0xFFu);
        };
        patch_call(code, 16, call_a_ea, target_a_ea);
        patch_call(code, 26, call_b_ea, target_b_ea);

        FunctionTable table;
        CHECK(insert_entry(
            table, target_a_ea, 4,
            make_call_target_abi(true, 0, CleanupOwner::Caller, 0)));
        CHECK(insert_entry(
            table, target_b_ea, 4,
            make_call_target_abi(false, 2, CleanupOwner::Callee, 8)));
        const GuestAbi caller_abi = make_abi(
            RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX),
            RegSet::of(Reg::EAX));
        CHECK(insert_entry(table, fn, code.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(fn);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return;
        }
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, fn, &analysis)) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 2);
        if (analysis.facts.call_sites.size() == 2) {
            const CallSiteFact& a_site = analysis.facts.call_sites[0];
            CHECK(a_site.ea == call_a_ea);
            CHECK(a_site.args_across_ecx_setup);
            CHECK(a_site.args.size() == 1);
            if (a_site.args.size() == 1) {
                CHECK(a_site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(a_site.args[0].source_ea == early_push_ea);
                CHECK(a_site.args[0].imm == 0x11111111u);
            }
            const CallSiteFact& b_site = analysis.facts.call_sites[1];
            CHECK(b_site.ea == call_b_ea);
            CHECK(b_site.args.size() == 1);
            if (b_site.args.size() == 1) {
                CHECK(b_site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(b_site.args[0].source_ea == own_push_ea);
                CHECK(b_site.args[0].imm == 0x22222222u);
            }
        }
        CallResolutionInputs resolution{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution, &plans, &resolution_error));
        CHECK(plans.size() == 2);
        if (plans.size() != 2) {
            return;
        }
        CHECK(plans[0].args.size() == 1);
        if (plans[0].args.size() == 1) {
            CHECK(plans[0].args[0].kind == CallArgSource::Kind::Reg);
            CHECK(plans[0].args[0].gpr == Gpr32::Ecx);
            CHECK(plans[0].args[0].push_ea == 0u);
        }
        CHECK(plans[1].args.size() == 2);
        if (plans[1].args.size() == 2) {
            CHECK(plans[1].args[0].kind == CallArgSource::Kind::Imm32);
            CHECK(plans[1].args[0].imm == 0x22222222u);
            CHECK(plans[1].args[0].push_ea == own_push_ea);
            CHECK(plans[1].args[1].kind == CallArgSource::Kind::Imm32);
            CHECK(plans[1].args[1].imm == 0x11111111u);
            CHECK(plans[1].args[1].push_ea == early_push_ea);
        }

        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        bundle.call_plans = plans;
        const auto shared_bundle =
            std::make_shared<const PlanBundle>(bundle);

        // P1 -> P4: both calls become AbiCall, both push nodes are removed by
        // the plans' push_eas, the setup node is preserved, and no CallSite
        // arg_nodes remain.
        {
            PipelineInputs inputs =
                base_inputs(analysis, plans_for(fn, shared_bundle));
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<P4CallResolutionPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(run.action != nullptr);
            if (run.action == nullptr) {
                return;
            }
            const ActionNode* a_call = node_at(*run.action, call_a_ea);
            const ActionNode* b_call = node_at(*run.action, call_b_ea);
            CHECK(a_call != nullptr && a_call->kind == ActionKind::AbiCall);
            CHECK(b_call != nullptr && b_call->kind == ActionKind::AbiCall);
            if (a_call != nullptr) {
                const auto& a_payload =
                    std::get<AbiCallPayload>(a_call->payload);
                CHECK(a_payload.args.size() == 1);
                if (a_payload.args.size() == 1) {
                    CHECK(a_payload.args[0].kind == AbiCallArgKind::Reg);
                    CHECK(a_payload.args[0].gpr == Gpr32::Ecx);
                    CHECK(a_payload.args[0].push_ea == 0u);
                }
            }
            if (b_call != nullptr) {
                const auto& b_payload =
                    std::get<AbiCallPayload>(b_call->payload);
                CHECK(b_payload.args.size() == 2);
                if (b_payload.args.size() == 2) {
                    CHECK(b_payload.args[0].kind == AbiCallArgKind::Imm32);
                    CHECK(b_payload.args[0].imm == 0x22222222u);
                    CHECK(b_payload.args[0].push_ea == own_push_ea);
                    CHECK(b_payload.args[1].kind == AbiCallArgKind::Imm32);
                    CHECK(b_payload.args[1].imm == 0x11111111u);
                    CHECK(b_payload.args[1].push_ea == early_push_ea);
                }
            }
            CHECK(node_at(*run.action, early_push_ea) == nullptr);
            CHECK(node_at(*run.action, own_push_ea) == nullptr);
            const ActionNode* setup = node_at(*run.action, setup_ea);
            CHECK(setup != nullptr && setup->kind == ActionKind::Assign);
            bool has_call_site = false;
            for (const ActionNode& node : run.action->nodes) {
                if (node.kind == ActionKind::CallSite) {
                    has_call_site = true;
                }
            }
            CHECK(!has_call_site);
            ActionProgramValidation validation;
            CHECK(validate_action_program(*run.action, &validation));
        }

        // P1 -> P4 -> A1 -> P5: Reg ECX is defined by the preserved setup and
        // the deferred early immediate is not a P5 register-argument source.
        {
            FunctionValidationInputs fvi;
            fvi.entry = caller;
            fvi.validation = merged_validation(*caller);
            PipelineInputs inputs =
                base_inputs(analysis, plans_for(fn, shared_bundle));
            inputs.validation =
                std::make_shared<const FunctionValidationInputs>(fvi);
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<P4CallResolutionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            manager.add_pass(std::make_unique<P5EffectValidationPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(run.action != nullptr);
        }
    }

    // Register import pair (LoadIconA shape): early immediate push across an
    // argless thiscall, then push eax and `mov esi,[IAT]; call esi`. The import
    // plan consumes both pushes in stack order; P4 claims both by push_ea. The
    // absolute IAT load and setup remain for P6/P7 to fail closed.
    {
        constexpr guest_ea fn = 0x7000D000u;
        constexpr guest_ea target_a_ea = 0x7000E000u;
        constexpr guest_ea iat_slot_ea = 0x405000u;
        const guest_ea early_push_ea = fn + 8u;
        const guest_ea call_a_ea = fn + 15u;
        const guest_ea push_eax_ea = fn + 20u;
        const guest_ea iat_setup_ea = fn + 21u;
        const guest_ea import_call_ea = fn + 27u;
        Bytes code = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00, 0x68,
                      0x11, 0x11, 0x11, 0x11, 0x89, 0xD1, 0xE8, 0x00, 0x00,
                      0x00, 0x00, 0x50, 0x8B, 0x35, 0x00, 0x50, 0x40, 0x00,
                      0xFF, 0xD6, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        const u32 rel =
            static_cast<u32>(target_a_ea - (call_a_ea + 5u));
        code[16] = static_cast<u8>(rel & 0xFFu);
        code[17] = static_cast<u8>((rel >> 8) & 0xFFu);
        code[18] = static_cast<u8>((rel >> 16) & 0xFFu);
        code[19] = static_cast<u8>((rel >> 24) & 0xFFu);

        ImportThunkTable thunks;
        thunks.slots.push_back(
            age::engine::codegen::ImportSlotTarget{
                iat_slot_ea,
                "age::engine::generated::lift_import_00405000"});
        FunctionTable table;
        CHECK(insert_entry(
            table, target_a_ea, 4,
            make_call_target_abi(true, 0, CleanupOwner::Caller, 0)));
        const GuestAbi caller_abi = make_abi(
            RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX),
            RegSet::of(Reg::EAX));
        CHECK(insert_entry(table, fn, code.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(fn);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return;
        }
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, fn, &analysis)) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 2);
        if (analysis.facts.call_sites.size() == 2) {
            const CallSiteFact& a_site = analysis.facts.call_sites[0];
            CHECK(a_site.ea == call_a_ea);
            CHECK(a_site.args_across_ecx_setup);
            const CallSiteFact& import_site = analysis.facts.call_sites[1];
            CHECK(import_site.ea == import_call_ea);
            CHECK(import_site.kind == CallTargetKind::Register);
            CHECK(import_site.target_reg == Reg::ESI);
            CHECK(import_site.target_reg_abs_source == iat_slot_ea);
            CHECK(import_site.args.size() == 1);
            if (import_site.args.size() == 1) {
                CHECK(import_site.args[0].kind == CallArgFact::Kind::Gpr);
                CHECK(import_site.args[0].gpr == Gpr32::Eax);
                CHECK(import_site.args[0].source_ea == push_eax_ea);
            }
        }
        CallResolutionInputs resolution{*caller, analysis, table, &thunks};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        CHECK(age::engine::codegen::resolve_call_plans(
            resolution, &plans, &resolution_error));
        CHECK(plans.size() == 2);
        if (plans.size() != 2) {
            return;
        }
        CHECK(plans[0].args.size() == 1);
        CHECK(plans[1].host_symbol ==
              "age::engine::generated::lift_import_00405000");
        CHECK(plans[1].args.size() == 2);
        if (plans[1].args.size() == 2) {
            CHECK(plans[1].args[0].kind == CallArgSource::Kind::Gpr);
            CHECK(plans[1].args[0].gpr == Gpr32::Eax);
            CHECK(plans[1].args[0].push_ea == push_eax_ea);
            CHECK(plans[1].args[1].kind == CallArgSource::Kind::Imm32);
            CHECK(plans[1].args[1].imm == 0x11111111u);
            CHECK(plans[1].args[1].push_ea == early_push_ea);
        }
        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        bundle.call_plans = plans;
        PipelineInputs inputs = base_inputs(
            analysis, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* a_call = node_at(*run.action, call_a_ea);
        const ActionNode* import_call =
            node_at(*run.action, import_call_ea);
        CHECK(a_call != nullptr && a_call->kind == ActionKind::AbiCall);
        CHECK(import_call != nullptr &&
              import_call->kind == ActionKind::AbiCall);
        if (import_call != nullptr) {
            const auto& payload =
                std::get<AbiCallPayload>(import_call->payload);
            CHECK(payload.args.size() == 2);
            if (payload.args.size() == 2) {
                CHECK(payload.args[0].kind == AbiCallArgKind::Gpr);
                CHECK(payload.args[0].gpr == Gpr32::Eax);
                CHECK(payload.args[0].push_ea == push_eax_ea);
                CHECK(payload.args[1].kind == AbiCallArgKind::Imm32);
                CHECK(payload.args[1].imm == 0x11111111u);
                CHECK(payload.args[1].push_ea == early_push_ea);
            }
        }
        CHECK(node_at(*run.action, early_push_ea) == nullptr);
        CHECK(node_at(*run.action, push_eax_ea) == nullptr);
        const ActionNode* setup = node_at(*run.action, iat_setup_ea);
        CHECK(setup != nullptr);
        ActionProgramValidation validation;
        CHECK(validate_action_program(*run.action, &validation));
    }
}

void test_p4_p5_args_across_ecx_setup() {
    const guest_ea fn = 0x70019000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kEcxSetupCall, fn, &analysis)) {
        return;
    }
    CHECK(analysis.facts.call_sites.size() == 1);
    if (analysis.facts.call_sites.size() != 1) {
        return;
    }
    const CallSiteFact& site = analysis.facts.call_sites[0];
    CHECK(site.ea == fn + 11u);
    CHECK(site.args_across_ecx_setup);
    CHECK(site.args.size() == 1);
    if (site.args.size() == 1) {
        CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
        CHECK(site.args[0].gpr == Gpr32::Edx);
        CHECK(site.args[0].stack_off == 0u);
        CHECK(site.args[0].source_ea == fn + 8u);
    }

    PlanBundle bundle;
    bundle.call_plans_revision = 1;
    CallEmitPlan plan;
    plan.call_ea = fn + 11u;
    plan.host_symbol = "age::engine::generated::lift_fn_1_70003000";
    CallArgSource reg_arg;
    reg_arg.kind = CallArgSource::Kind::Reg;
    reg_arg.gpr = Gpr32::Ecx;
    reg_arg.push_ea = 0;
    CallArgSource gpr_arg;
    gpr_arg.kind = CallArgSource::Kind::Gpr;
    gpr_arg.gpr = Gpr32::Edx;
    gpr_arg.push_ea = fn + 8u;
    plan.args = {reg_arg, gpr_arg};
    bundle.call_plans = {plan};
    const auto shared_bundle =
        std::make_shared<const PlanBundle>(bundle);

    // P4: the call becomes an AbiCall with [Reg ECX, Gpr EDX]; the setup
    // mov ecx,edx remains an ordinary Direct/Assign node and the claimed push
    // node is removed.
    {
        PipelineInputs inputs = base_inputs(analysis, plans_for(fn,
                                                               shared_bundle));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* call = node_at(*run.action, fn + 11u);
        CHECK(call != nullptr && call->kind == ActionKind::AbiCall);
        if (call != nullptr) {
            const auto& payload = std::get<AbiCallPayload>(call->payload);
            CHECK(payload.args.size() == 2);
            if (payload.args.size() == 2) {
                CHECK(payload.args[0].kind == AbiCallArgKind::Reg);
                CHECK(payload.args[0].gpr == Gpr32::Ecx);
                CHECK(payload.args[0].push_ea == 0u);
                CHECK(payload.args[1].kind == AbiCallArgKind::Gpr);
                CHECK(payload.args[1].gpr == Gpr32::Edx);
                CHECK(payload.args[1].push_ea == fn + 8u);
            }
        }
        CHECK(node_at(*run.action, fn + 8u) == nullptr);
        const ActionNode* setup = node_at(*run.action, fn + 9u);
        CHECK(setup != nullptr && setup->kind == ActionKind::Assign);
    }

    // P5: with ECX defined by the retained setup, the Reg ECX call argument
    // passes the caller-register definedness check.
    {
        const RegSet eax_ecx_edx = RegSet::of(Reg::EAX)
                                       .with(Reg::ECX)
                                       .with(Reg::EDX);
        FunctionTable table;
        CHECK(insert_entry(table, fn, kEcxSetupCall.size(),
                           make_abi(eax_ecx_edx, RegSet::of(Reg::EAX))));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        FunctionValidationInputs fvi;
        fvi.entry = entry;
        fvi.validation = merged_validation(*entry);
        PipelineInputs inputs = base_inputs(analysis, plans_for(fn,
                                                               shared_bundle));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
    }
}

void test_p4_p5_known_vtable_call() {
    const guest_ea fn = 0x7001E000u;
    const guest_ea ctor_ea = 0x00401AA0u;
    const guest_ea target_ea = 0x00401C60u;
    Bytes code = {0x55, 0x8B, 0xEC, 0x56, 0xE8, 0x00, 0x00, 0x00, 0x00,
                  0x8B, 0xF0, 0x8B, 0x16, 0x6A, 0x01, 0x8B, 0xCE, 0x8B,
                  0x02, 0xFF, 0xD0, 0x5E, 0xB8, 0x01, 0x00, 0x00, 0x00,
                  0x8B, 0xE5, 0x5D, 0xC3};
    const u32 rel = static_cast<u32>(ctor_ea - (fn + 9u));
    code[5] = static_cast<u8>(rel & 0xFFu);
    code[6] = static_cast<u8>((rel >> 8) & 0xFFu);
    code[7] = static_cast<u8>((rel >> 16) & 0xFFu);
    code[8] = static_cast<u8>((rel >> 24) & 0xFFu);

    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    CHECK(analysis.facts.call_sites.size() == 2);
    if (analysis.facts.call_sites.size() != 2) {
        return;
    }
    CHECK(analysis.facts.call_sites[0].ea == fn + 4u);
    CHECK(analysis.facts.call_sites[0].target_ea == ctor_ea);
    const CallSiteFact& site = analysis.facts.call_sites[1];
    CHECK(site.ea == fn + 19u);
    CHECK(site.kind == CallTargetKind::Direct);
    CHECK(site.target_ea == target_ea);
    CHECK(site.args_across_ecx_setup);
    CHECK(site.args.size() == 1);
    if (site.args.size() == 1) {
        CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
        CHECK(site.args[0].imm == 1u);
        CHECK(site.args[0].source_ea == fn + 13u);
    }

    FunctionTable table;
    const RegSet caller_writes =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);
    CHECK(insert_entry(table, fn, code.size(),
                       make_abi(caller_writes, RegSet::of(Reg::EAX))));
    CHECK(insert_entry(table, ctor_ea, 5,
                       make_abi(RegSet::of(Reg::EAX), RegSet::of(Reg::EAX))));
    CHECK(insert_entry(table, target_ea, 5,
                       make_call_target_abi(true, 1, CleanupOwner::Callee, 4)));
    const FunctionEntry* caller = table.find_by_ea(fn);
    CHECK(caller != nullptr);
    if (caller == nullptr) {
        return;
    }
    CallResolutionInputs resolution{*caller, analysis, table};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    CHECK(resolve_call_plans(resolution, &plans, &resolution_error));
    CHECK(plans.size() == 2);
    if (plans.size() != 2) {
        return;
    }
    CHECK(plans[1].call_ea == fn + 19u);
    CHECK(plans[1].host_symbol.find("00401c60") != std::string::npos);
    CHECK(plans[1].args.size() == 2);
    if (plans[1].args.size() == 2) {
        CHECK(plans[1].args[0].kind == CallArgSource::Kind::Reg);
        CHECK(plans[1].args[0].gpr == Gpr32::Ecx);
        CHECK(plans[1].args[0].push_ea == 0u);
        CHECK(plans[1].args[1].kind == CallArgSource::Kind::Imm32);
        CHECK(plans[1].args[1].imm == 1u);
        CHECK(plans[1].args[1].push_ea == fn + 13u);
    }

    PlanBundle bundle;
    bundle.call_plans_revision = 1;
    bundle.call_plans = plans;
    const auto shared_bundle = std::make_shared<const PlanBundle>(bundle);

    // P4 claims the push argument, keeps the vtable/slot and ECX setup nodes,
    // and turns the vtable call into an AbiCall with [Reg ECX, Imm32 1].
    {
        PipelineInputs inputs =
            base_inputs(analysis, plans_for(fn, shared_bundle));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* call = node_at(*run.action, fn + 19u);
        CHECK(call != nullptr && call->kind == ActionKind::AbiCall);
        if (call != nullptr) {
            const auto& payload = std::get<AbiCallPayload>(call->payload);
            CHECK(payload.call_ea == fn + 19u);
            CHECK(payload.target_ea == target_ea);
            CHECK(payload.args.size() == 2);
            if (payload.args.size() == 2) {
                CHECK(payload.args[0].kind == AbiCallArgKind::Reg);
                CHECK(payload.args[0].gpr == Gpr32::Ecx);
                CHECK(payload.args[0].push_ea == 0u);
                CHECK(payload.args[1].kind == AbiCallArgKind::Imm32);
                CHECK(payload.args[1].imm == 1u);
                CHECK(payload.args[1].push_ea == fn + 13u);
            }
        }
        CHECK(node_at(*run.action, fn + 13u) == nullptr);
        const ActionNode* vtable_load = node_at(*run.action, fn + 11u);
        const ActionNode* this_setup = node_at(*run.action, fn + 15u);
        CHECK(vtable_load != nullptr && vtable_load->kind == ActionKind::Load);
        CHECK(this_setup != nullptr && this_setup->kind == ActionKind::Assign);
    }

    // P5: ECX is defined by the retained this setup, so the Reg ECX argument
    // passes the caller-register definedness check.
    {
        FunctionValidationInputs fvi;
        fvi.entry = caller;
        fvi.validation = merged_validation(*caller);
        PipelineInputs inputs =
            base_inputs(analysis, plans_for(fn, shared_bundle));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
    }
}

void test_p4_p5_args_across_ecx_memory_setup() {
    const RegSet eax_ecx = RegSet::of(Reg::EAX).with(Reg::ECX);
    struct SetupFixture {
        const Bytes* code = nullptr;
        guest_ea fn = 0;
        guest_ea call_off = 0;
        guest_ea setup_off = 0;
        guest_ea cleanup_off = 0;
        ActionKind setup_kind = ActionKind::Opaque;
    };
    const SetupFixture fixtures[] = {
        {&kEcxSetupAbsoluteCall, 0x7001B000u, 21u, 15u, 26u,
         ActionKind::Opaque},
        {&kEcxSetupLeaCall, 0x7001C000u, 18u, 15u, 23u,
         ActionKind::AddressOf},
    };
    for (const SetupFixture& fixture : fixtures) {
        const guest_ea fn = fixture.fn;
        FunctionAnalysis analysis;
        if (!analyze_bytes(*fixture.code, fn, &analysis)) {
            return;
        }
        CHECK(analysis.facts.call_sites.size() == 1);
        if (analysis.facts.call_sites.size() != 1) {
            continue;
        }
        const CallSiteFact& site = analysis.facts.call_sites[0];
        CHECK(site.ea == fn + fixture.call_off);
        CHECK(site.kind == age::engine::codegen::CallTargetKind::Direct);
        CHECK(site.args_across_ecx_setup);
        CHECK(site.args.size() == 2);
        if (site.args.size() == 2) {
            CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
            CHECK(site.args[0].gpr == Gpr32::Ebx);
            CHECK(site.args[0].stack_off == 0u);
            CHECK(site.args[0].source_ea == fn + 14u);
            CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
            CHECK(site.args[1].imm == 0x22u);
            CHECK(site.args[1].stack_off == 4u);
            CHECK(site.args[1].source_ea == fn + 9u);
        }
        CHECK(site.has_cleanup);
        CHECK(site.cleanup_ea == fn + fixture.cleanup_off);
        CHECK(site.cleanup_bytes == 8u);

        PlanBundle bundle;
        bundle.call_plans_revision = 1;
        CallEmitPlan plan;
        plan.call_ea = fn + fixture.call_off;
        plan.host_symbol = "age::engine::generated::lift_fn_1_70003000";
        CallArgSource reg_arg;
        reg_arg.kind = CallArgSource::Kind::Reg;
        reg_arg.gpr = Gpr32::Ecx;
        reg_arg.push_ea = 0;
        CallArgSource ebx_arg;
        ebx_arg.kind = CallArgSource::Kind::Gpr;
        ebx_arg.gpr = Gpr32::Ebx;
        ebx_arg.push_ea = fn + 14u;
        CallArgSource imm_arg;
        imm_arg.kind = CallArgSource::Kind::Imm32;
        imm_arg.imm = 0x22u;
        imm_arg.push_ea = fn + 9u;
        plan.args = {reg_arg, ebx_arg, imm_arg};
        bundle.call_plans = {plan};
        const auto shared_bundle =
            std::make_shared<const PlanBundle>(bundle);

        // P4: the call becomes an AbiCall with [Reg ECX, Gpr EBX, Imm32 0x22];
        // the setup node stays (Opaque for the absolute read, AddressOf for the
        // LEA) and the two claimed push nodes are removed.
        {
            PipelineInputs inputs =
                base_inputs(analysis, plans_for(fn, shared_bundle));
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<P4CallResolutionPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(run.action != nullptr);
            if (run.action == nullptr) {
                continue;
            }
            const ActionNode* call =
                node_at(*run.action, fn + fixture.call_off);
            CHECK(call != nullptr && call->kind == ActionKind::AbiCall);
            if (call != nullptr && call->kind == ActionKind::AbiCall) {
                const auto& payload = std::get<AbiCallPayload>(call->payload);
                CHECK(payload.args.size() == 3);
                if (payload.args.size() == 3) {
                    CHECK(payload.args[0].kind == AbiCallArgKind::Reg);
                    CHECK(payload.args[0].gpr == Gpr32::Ecx);
                    CHECK(payload.args[0].push_ea == 0u);
                    CHECK(payload.args[1].kind == AbiCallArgKind::Gpr);
                    CHECK(payload.args[1].gpr == Gpr32::Ebx);
                    CHECK(payload.args[1].push_ea == fn + 14u);
                    CHECK(payload.args[2].kind == AbiCallArgKind::Imm32);
                    CHECK(payload.args[2].imm == 0x22u);
                    CHECK(payload.args[2].push_ea == fn + 9u);
                }
            }
            CHECK(node_at(*run.action, fn + 9u) == nullptr);
            CHECK(node_at(*run.action, fn + 14u) == nullptr);
            const ActionNode* setup =
                node_at(*run.action, fn + fixture.setup_off);
            CHECK(setup != nullptr && setup->kind == fixture.setup_kind);
            if (setup != nullptr) {
                CHECK(setup->sources.size() == 1 &&
                      setup->sources[0].ea == fn + fixture.setup_off);
                bool wrote_ecx = false;
                for (const auto& effect : setup->effects.regs) {
                    if (effect.gpr == Gpr32::Ecx &&
                        effect.width_bits == 32 &&
                        effect.byte_offset == 0 && effect.write) {
                        wrote_ecx = true;
                    }
                }
                CHECK(wrote_ecx);
            }
        }

        // P5: the retained setup defines ECX before the call, so the Reg ECX
        // argument passes the caller-register definedness check.
        {
            FunctionTable table;
            CHECK(insert_entry(table, fn, fixture.code->size(),
                               make_abi(eax_ecx, RegSet::of(Reg::EAX))));
            const FunctionEntry* entry = table.find_by_ea(fn);
            CHECK(entry != nullptr);
            if (entry == nullptr) {
                continue;
            }
            FunctionValidationInputs fvi;
            fvi.entry = entry;
            fvi.validation = merged_validation(*entry);
            PipelineInputs inputs =
                base_inputs(analysis, plans_for(fn, shared_bundle));
            inputs.validation =
                std::make_shared<const FunctionValidationInputs>(fvi);
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            manager.add_pass(std::make_unique<P5EffectValidationPass>());
            const PassManagerResult run = manager.run();
            CHECK(run.ok);
            CHECK(run.action != nullptr);
        }
    }
}

void test_p4_p5_args_across_value_computation() {
    const guest_ea fn = 0x7001A000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kValueComputeCall, fn, &analysis)) {
        return;
    }
    CHECK(analysis.facts.call_sites.size() == 1);
    if (analysis.facts.call_sites.size() != 1) {
        return;
    }
    const CallSiteFact& site = analysis.facts.call_sites[0];
    CHECK(site.ea == fn + 11u);
    CHECK(site.args_across_value_computation);
    CHECK(!site.args_across_ecx_setup);
    CHECK(site.args.size() == 2);
    if (site.args.size() == 2) {
        CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
        CHECK(site.args[0].gpr == Gpr32::Ecx);
        CHECK(site.args[0].stack_off == 0u);
        CHECK(site.args[0].source_ea == fn + 10u);
        CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
        CHECK(site.args[1].imm == 0x11u);
        CHECK(site.args[1].stack_off == 4u);
        CHECK(site.args[1].source_ea == fn + 3u);
    }
    CHECK(site.has_cleanup);
    CHECK(site.cleanup_ea == fn + 16u);
    CHECK(site.cleanup_bytes == 8u);

    PlanBundle bundle;
    bundle.call_plans_revision = 1;
    CallEmitPlan plan;
    plan.call_ea = fn + 11u;
    plan.host_symbol = "age::engine::generated::lift_fn_1_70003000";
    CallArgSource reg_arg;
    reg_arg.kind = CallArgSource::Kind::Reg;
    reg_arg.gpr = Gpr32::Ecx;
    reg_arg.push_ea = 0;
    CallArgSource gpr_arg;
    gpr_arg.kind = CallArgSource::Kind::Gpr;
    gpr_arg.gpr = Gpr32::Ecx;
    gpr_arg.push_ea = fn + 10u;
    CallArgSource imm_arg;
    imm_arg.kind = CallArgSource::Kind::Imm32;
    imm_arg.imm = 0x11u;
    imm_arg.push_ea = fn + 3u;
    plan.args = {reg_arg, gpr_arg, imm_arg};
    bundle.call_plans = {plan};
    const auto shared_bundle = std::make_shared<const PlanBundle>(bundle);

    // P4: the call becomes an AbiCall with [Reg ECX, Gpr ECX, Imm32 0x11];
    // the two CallArgPush nodes (and cleanup) are removed, while the retained
    // mov ecx,0x22 value computation stays an Assign node.
    {
        PipelineInputs inputs =
            base_inputs(analysis, plans_for(fn, shared_bundle));
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P4CallResolutionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        if (run.action == nullptr) {
            return;
        }
        const ActionNode* call = node_at(*run.action, fn + 11u);
        CHECK(call != nullptr && call->kind == ActionKind::AbiCall);
        if (call != nullptr && call->kind == ActionKind::AbiCall) {
            const auto& payload = std::get<AbiCallPayload>(call->payload);
            CHECK(payload.args.size() == 3);
            if (payload.args.size() == 3) {
                CHECK(payload.args[0].kind == AbiCallArgKind::Reg);
                CHECK(payload.args[0].gpr == Gpr32::Ecx);
                CHECK(payload.args[0].push_ea == 0u);
                CHECK(payload.args[1].kind == AbiCallArgKind::Gpr);
                CHECK(payload.args[1].gpr == Gpr32::Ecx);
                CHECK(payload.args[1].push_ea == fn + 10u);
                CHECK(payload.args[2].kind == AbiCallArgKind::Imm32);
                CHECK(payload.args[2].imm == 0x11u);
                CHECK(payload.args[2].push_ea == fn + 3u);
            }
            CHECK(payload.has_cleanup);
            CHECK(payload.cleanup_bytes == 8u);
            CHECK(payload.cleanup_ea == fn + 16u);
        }
        CHECK(node_at(*run.action, fn + 3u) == nullptr);
        CHECK(node_at(*run.action, fn + 10u) == nullptr);
        CHECK(node_at(*run.action, fn + 16u) == nullptr);
        const ActionNode* compute = node_at(*run.action, fn + 5u);
        CHECK(compute != nullptr && compute->kind == ActionKind::Assign);
    }

    // P5: with ECX defined by the retained mov ecx,0x22 computation, the
    // Reg ECX call argument passes the caller-register definedness check.
    {
        const RegSet eax_ecx_edx = RegSet::of(Reg::EAX)
                                       .with(Reg::ECX)
                                       .with(Reg::EDX);
        FunctionTable table;
        CHECK(insert_entry(table, fn, kValueComputeCall.size(),
                           make_abi(eax_ecx_edx, RegSet::of(Reg::EAX))));
        const FunctionEntry* entry = table.find_by_ea(fn);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        FunctionValidationInputs fvi;
        fvi.entry = entry;
        fvi.validation = merged_validation(*entry);
        PipelineInputs inputs =
            base_inputs(analysis, plans_for(fn, shared_bundle));
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(fvi);
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<P5EffectValidationPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
    }
}

void test_support_failure_enumeration() {
    const guest_ea fn = 0x70014000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kSupportFailures, fn, &analysis)) {
        return;
    }
    const std::vector<EmitterSupportFailure> failures =
        age::engine::codegen::collect_emitter_support_failures(fn, analysis);
    CHECK(failures.size() == 3);
    if (failures.size() != 3) {
        return;
    }
    CHECK(failures[0].kind == EmitterSupportFailureKind::UnclaimedBodyPush);
    CHECK(failures[0].insn_ea == fn + 3);
    CHECK(failures[1].kind == EmitterSupportFailureKind::Test16);
    CHECK(failures[1].insn_ea == fn + 4);
    CHECK(failures[2].kind == EmitterSupportFailureKind::Lea);
    CHECK(failures[2].insn_ea == fn + 7);
    CHECK(!failures[0].mnemonic.has_value() ||
          !failures[0].mnemonic->empty());
    Diagnostic first;
    CHECK(!age::engine::codegen::validate_emitter_support(fn, analysis,
                                                          &first));
    CHECK(same_diagnostic(first, failures.front().diagnostic));
    // A supported function yields no failures and validate true.
    const guest_ea ok_fn = 0x70015000u;
    FunctionAnalysis ok_analysis;
    if (!analyze_bytes(kSimple, ok_fn, &ok_analysis)) {
        return;
    }
    CHECK(age::engine::codegen::collect_emitter_support_failures(ok_fn,
                                                                 ok_analysis)
              .empty());
    Diagnostic untouched;
    untouched.code = "SENTINEL";
    CHECK(age::engine::codegen::validate_emitter_support(ok_fn, ok_analysis,
                                                         &untouched));
    CHECK(untouched.code == "SENTINEL");
}

void test_p4_shared_reference_protection() {
    class CommitActionPass final : public age::engine::codegen::Pass {
    public:
        explicit CommitActionPass(ActionProgram program)
            : program_(std::move(program)) {}
        PassManifest manifest() const override {
            PassManifest manifest;
            manifest.id = "T.CommitSyntheticAction";
            manifest.owner = age::engine::codegen::Owner::Module03;
            manifest.kind = age::engine::codegen::PassKind::Transform;
            manifest.reads_ir = {age::engine::codegen::IrKind::Machine};
            manifest.writes_ir = {age::engine::codegen::IrKind::Action};
            return manifest;
        }
        PassResult run(const PassView&) override {
            PassResult result;
            result.ok = true;
            result.changed = true;
            result.next_action = program_;
            return result;
        }

    private:
        ActionProgram program_;
    };

    const guest_ea fn = 0x70016000u;
    const guest_ea direct_ea = fn + 0x10;
    const guest_ea register_ea = fn + 0x20;
    const guest_ea push_ea = fn + 0x30;

    ActionProgram program;
    program.function_ea = fn;
    program.blocks.resize(1);
    program.blocks[0].label_ea = fn;
    program.entry = age::engine::codegen::action::BlockId{0};
    auto make_call = [&](age::engine::codegen::action::NodeId id,
                         guest_ea call_ea,
                         age::engine::codegen::action::CallTargetForm form) {
        ActionNode node;
        node.id = id;
        node.kind = ActionKind::CallSite;
        node.sources.push_back(SourceRef{call_ea, 5});
        node.effects.is_call = true;
        node.effects.unknown = true;
        CallSitePayload payload;
        payload.target_form = form;
        payload.fact.call_ea = call_ea;
        payload.target_ea = form == age::engine::codegen::action::CallTargetForm::Direct
                                ? 0x70017000u
                                : 0;
        payload.target_reg = Gpr32::Eax;
        payload.arg_nodes = {NodeId{3}};
        node.payload = payload;
        return node;
    };
    ActionNode direct = make_call(
        NodeId{1}, direct_ea,
        age::engine::codegen::action::CallTargetForm::Direct);
    ActionNode register_call = make_call(
        NodeId{2}, register_ea,
        age::engine::codegen::action::CallTargetForm::Register);
    ActionNode push;
    push.id = NodeId{3};
    push.kind = ActionKind::CallArgPush;
    push.sources.push_back(SourceRef{push_ea, 1});
    age::engine::codegen::action::CallArgPushPayload push_payload;
    push_payload.is_reg = true;
    push_payload.reg = Gpr32::Eax;
    push_payload.width_bits = 32;
    push.payload = push_payload;
    program.nodes = {direct, register_call, push};
    program.blocks[0].nodes = {NodeId{1}, NodeId{2}, NodeId{3}};
    ActionProgramValidation validation;
    CHECK(validate_action_program(program, &validation));

    // Machine facts for validate_call_plans: the push is a recorded candidate
    // of both call sites, but only the direct plan claims it. The preserved
    // (non-converted) register CallSite still references the same push through
    // arg_nodes, so the shared-reference guard must keep the node.
    FunctionAnalysis machine;
    machine.function_ea = fn;
    age::engine::codegen::CallArgFact arg;
    arg.kind = age::engine::codegen::CallArgFact::Kind::Gpr;
    arg.gpr = Gpr32::Eax;
    arg.source_ea = push_ea;
    arg.width_bits = 32;
    age::engine::codegen::CallSiteFact direct_site;
    direct_site.ea = direct_ea;
    direct_site.kind = age::engine::codegen::CallTargetKind::Direct;
    direct_site.target_ea = 0x70017000u;
    direct_site.args = {arg};
    age::engine::codegen::CallSiteFact register_site;
    register_site.ea = register_ea;
    register_site.kind = age::engine::codegen::CallTargetKind::Register;
    register_site.target_reg = Reg::EAX;
    register_site.args = {arg};
    machine.facts.call_sites = {direct_site, register_site};

    PlanBundle bundle;
    bundle.call_plans_revision = 1;
    CallEmitPlan direct_plan;
    direct_plan.call_ea = direct_ea;
    direct_plan.host_symbol = "age::engine::generated::lift_fn_1_70017000";
    CallArgSource plan_arg;
    plan_arg.kind = CallArgSource::Kind::Gpr;
    plan_arg.gpr = Gpr32::Eax;
    plan_arg.push_ea = push_ea;
    direct_plan.args = {plan_arg};
    CallEmitPlan register_plan;
    register_plan.call_ea = register_ea;
    register_plan.host_symbol = "unused::register";
    register_plan.args = {};
    bundle.call_plans = {direct_plan, register_plan};

    PipelineInputs inputs = base_inputs(
        machine, plans_for(fn, std::make_shared<const PlanBundle>(bundle)));
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitActionPass>(program));
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.action != nullptr);
    if (run.action == nullptr) {
        return;
    }
    const ActionNode* abi = node_at(*run.action, direct_ea);
    CHECK(abi != nullptr && abi->kind == ActionKind::AbiCall);
    const ActionNode* still_site = node_at(*run.action, register_ea);
    CHECK(still_site != nullptr && still_site->kind == ActionKind::CallSite);
    const ActionNode* shared_arg = node_at(*run.action, push_ea);
    CHECK(shared_arg != nullptr && shared_arg->kind == ActionKind::CallArgPush);

    // A candidate push may be attributed to at most one plan argument across
    // all plans; a second plan claiming the same push_ea fails validation.
    {
        PlanBundle duplicate_bundle = bundle;
        duplicate_bundle.call_plans[1].args = {plan_arg};
        PipelineInputs duplicate_inputs = base_inputs(
            machine,
            plans_for(fn,
                      std::make_shared<const PlanBundle>(duplicate_bundle)));
        PassManager duplicate_manager(std::move(duplicate_inputs));
        duplicate_manager.add_pass(
            std::make_unique<CommitActionPass>(program));
        duplicate_manager.add_pass(
            std::make_unique<P4CallResolutionPass>());
        const PassManagerResult duplicate_run = duplicate_manager.run();
        CHECK(!duplicate_run.ok);
        CHECK(contains_diag(duplicate_run.diagnostics,
                            "gen.call_plan_mismatch"));
    }
}

void test_m1b_terminal_set() {
    const age::engine::codegen::P7TerminalSet m1a =
        age::engine::codegen::make_m1a_terminal_set();
    const age::engine::codegen::P7TerminalSet m1b =
        age::engine::codegen::make_m1b_terminal_set();
    CHECK(m1a.version == age::engine::codegen::kM1aTerminalSetVersion);
    CHECK(m1b.version == age::engine::codegen::kM1bTerminalSetVersion);
    CHECK(!m1a.is_legal_action(ActionKind::AbiCall));
    CHECK(m1a.is_reserved_action(ActionKind::AbiCall));
    CHECK(m1b.is_legal_action(ActionKind::AbiCall));
    CHECK(!m1b.is_reserved_action(ActionKind::AbiCall));
    CHECK(m1b.legal_actions.size() == m1a.legal_actions.size() + 1);
    CHECK(m1b.reserved_actions.empty());
    CHECK(m1b.legal_helpers == m1a.legal_helpers);
    CHECK(m1b.helper_catalog_version == m1a.helper_catalog_version);
    const auto catalog = make_m1a_helper_catalog();
    ActionNode abi;
    abi.kind = ActionKind::AbiCall;
    CHECK(m1b.accepts(abi, catalog));
    CHECK(!m1a.accepts(abi, catalog));
}

void test_p6_manifest_and_boundary() {
    // M1b-1b P6 boundary: the manifest maps ActionEffectFacts ->
    // ActionLoweringPlan and AnalysisId=5 is a typed publishable analysis
    // (P6 publishes it; P7 consumes later).
    const PassManifest manifest = p6_helper_selection_manifest();
    CHECK(manifest.id == "P6.HelperSelection");
    CHECK(manifest.kind == age::engine::codegen::PassKind::Validate);
    CHECK(manifest.reads_analysis ==
          std::vector<AnalysisId>{AnalysisId::ActionEffectFacts});
    CHECK(manifest.produces_analysis ==
          std::vector<AnalysisId>{AnalysisId::ActionLoweringPlan});
    CHECK(age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringPlan,
        typeid(std::shared_ptr<const age::engine::codegen::ActionLoweringPlan>)));
    // P6 cannot run before its A1 producer (pipeline reads_analysis gate).
    {
        const guest_ea fn = 0x70018000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kSimple, fn, &analysis)) {
            return;
        }
        PipelineInputs inputs = base_inputs(analysis, nullptr);
        inputs.terminal_set =
            std::make_shared<const age::engine::codegen::P7TerminalSet>(
                age::engine::codegen::make_m1b_terminal_set());
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(contains_diag(run.diagnostics,
                            "pipeline.reads_analysis_unavailable"));
    }
    // P1 -> P3 -> A1 -> P6 on a simple synthetic function runs through the real
    // manager and publishes the ActionLoweringPlan under AnalysisId=5.
    {
        const guest_ea fn = 0x70019000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(kSimple, fn, &analysis)) {
            return;
        }
        PipelineInputs inputs = base_inputs(analysis, nullptr);
        inputs.terminal_set =
            std::make_shared<const age::engine::codegen::P7TerminalSet>(
                age::engine::codegen::make_m1b_terminal_set());
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<P3PlanBindingPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.output == nullptr);
        CHECK(run.action != nullptr);
        const AnalysisIdentity plan_identity{
            AnalysisId::ActionLoweringPlan,
            UnitId{UnitKind::Function, 0, fn}};
        CacheStamp plan_stamp;
        CHECK(manager.analyses().find_entry_stamp(plan_identity, &plan_stamp));
        const std::shared_ptr<const age::engine::codegen::ActionLoweringPlan>
            plan = manager.analyses()
                       .get<age::engine::codegen::ActionLoweringPlan>(
                           plan_identity, plan_stamp);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(!plan->support_failure.has_value());
            CHECK(plan->terminal_set_version ==
                  age::engine::codegen::kM1bTerminalSetVersion);
            CHECK(!plan->decisions.empty());
            if (run.action != nullptr) {
                CHECK(plan->action_revision == run.action->revision);
            }
        }
        // A1's four analyses plus P6's ActionLoweringPlan.
        CHECK(manager.analyses().size() == 5);
    }
}

void test_p7_manifest_and_boundary() {
    const PassManifest manifest = p7_cpp_lowering_manifest();
    CHECK(manifest.id == kPassP7CppLowering);
    CHECK(manifest.id == "P7.CppLowering");
    CHECK(manifest.kind == age::engine::codegen::PassKind::Lower);
    CHECK(manifest.reads_ir == std::vector<IrKind>{IrKind::Action});
    CHECK(manifest.writes_ir.empty());
    CHECK((manifest.reads_analysis ==
           std::vector<AnalysisId>{AnalysisId::ActionLoweringFlags,
                                   AnalysisId::ActionLoweringPlan}));
    CHECK(manifest.produces_analysis.empty());
    bool saw_helpers = false;
    bool saw_terminal = false;
    bool saw_policy = false;
    bool saw_binding = false;
    for (const auto& requirement : manifest.requirements) {
        saw_helpers |= requirement.kind == InputKind::HelperCatalog;
        saw_terminal |= requirement.kind == InputKind::TerminalSet;
        saw_policy |= requirement.kind == InputKind::Policy;
        saw_binding |= requirement.kind == InputKind::LoweringBinding;
    }
    CHECK(saw_helpers && saw_terminal && saw_policy && saw_binding);

    // Real P1 -> P3 -> A1 -> P6 -> P7 pipeline: P6 publishes the plan, P7 is
    // the terminal Lower pass and sets the manager output; P7 still declares
    // no Machine IR read.
    const guest_ea fn = 0x7001a000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(kSimple, fn, &analysis)) {
        return;
    }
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
    HostSignature host;
    AbiLoweringError lower_error;
    CHECK(age::engine::abi::lower_guest_abi(abi, HostAbiContract{}, &host,
                                            &lower_error));
    FunctionLoweringBinding binding;
    binding.symbol = "age::engine::generated::lift_fn_1_7001a000";
    binding.function_name = "lift_fn_1_7001a000";
    binding.local_registers = {0, 1, 2, 3, 6, 7};
    binding.return_shape = LoweringReturnShape::I32;
    binding.abi_ret_imm_bytes = 0;
    std::string binding_error;
    CHECK(fill_function_lowering_binding(abi, host, &binding, &binding_error));

    PipelineInputs inputs = base_inputs(
        analysis,
        std::make_shared<const PlanView>(make_plan_view(fn, nullptr)));
    inputs.terminal_set =
        std::make_shared<const age::engine::codegen::P7TerminalSet>(
            age::engine::codegen::make_m1b_terminal_set());
    inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(binding);
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P3PlanBindingPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    manager.add_pass(std::make_unique<P7CppLoweringPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.output != nullptr);
    if (run.output != nullptr) {
        CHECK(run.output->symbol ==
              "age::engine::generated::lift_fn_1_7001a000");
        CHECK(!run.output->body.empty());
    }
    bool saw_p7 = false;
    for (const PassExecution& execution : run.executions) {
        if (execution.pass != kPassP7CppLowering) {
            continue;
        }
        saw_p7 = true;
        CHECK(execution.committed);
        CHECK((execution.report.analysis_reads ==
               std::vector<AnalysisId>{AnalysisId::ActionLoweringPlan,
                                       AnalysisId::ActionLoweringFlags}));
    }
    CHECK(saw_p7);
    CHECK(manager.analyses().size() == 5);
}

}  // namespace

int main() {
    test_action_ir_m1b_version_and_abicall();
    test_p4_all_sources_cleanup();
    test_p4_imm32_and_reg_sources();
    test_p4_stack_arg_source();
    test_p4_preserved_non_direct_and_unclaimed();
    test_p4_failure_atomic();
    test_p3_frame_structure_drop();
    test_p3_plan_validation_and_extra_plan_ignored();
    test_p4_then_p3_then_a1();
    test_p5_effect_validation();
    test_early_push_p4_p5();
    test_p4_p5_args_across_ecx_setup();
    test_p4_p5_known_vtable_call();
    test_p4_p5_args_across_ecx_memory_setup();
    test_p4_p5_args_across_value_computation();
    test_support_failure_enumeration();
    test_p4_shared_reference_protection();
    test_m1b_terminal_set();
    test_p6_manifest_and_boundary();
    test_p7_manifest_and_boundary();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1b_plan_call_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1b_plan_call_probe: %d checks passed\n", g_checks);
    return 0;
}
