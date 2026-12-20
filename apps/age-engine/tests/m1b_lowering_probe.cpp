// Module 03 M1b-1b P6 HelperSelection + M1b-1b P7 CppLowering/ActionLowerer
// probe (pure; now part of the product action pipeline in age_engine_gen).
//
// Pure synthetic fixtures (analyze_function / hand-built ActionProgram ->
// real PassManager pipeline passes). No AGE asset, no product generate_function
// call, no global state, no aggregate count/EA pins. Covers:
//   - P6 manifest (Validate, B5 Full, only Nop drop, M1b terminal set v2,
//     requirements/reads/produces, no rule order);
//   - the frozen helper matrix (Direct/Helper for Load/Store/IntOp/Compare/
//     Branch/Jump/Return/CalleeSaved/AbiCall/Nop);
//   - Nop ExplicitDrop via A1 no_effect_proof (the only P6 drop);
//   - support failure enumeration / H1 unclaimed body push+AddEsp (KnownGap,
//     never ExplicitDrop), first-failure ordering and L-7 owner/target mapping
//     (M5/current-support, M5-EH, M6/route for indirect calls);
//   - B5 Preserved terminal_legal items through the real manager
//     validate_terminal_use commit (including M1b AbiCall);
//   - ActionLoweringPlan AnalysisId=5 type mapping, stamp
//     {Action,Machine,HelperCatalog,Policy} and TerminalSet version gate;
//   - helper capability missing -> Unsupported/KnownGap, not silent success;
//   - support failure whose source EA has no B5 node fails closed;
//   - P7 gate/versions/flags/plan/binding checks and the M12 binding builder;
//   - P7 ActionLowerer current-output expectations (the old CfgEmitter is
//     retired) and the lowering-error reachable/unreachable kind table (L-2).
//     The full product current-output/multi-fault regression lives in
//     m1b_regression_probe.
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
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_ir.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_flags.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/barrier_ledger.h"
#include "codegen/emit_util.h"
#include "codegen/function_validation.h"
#include "codegen/helper_catalog.h"
#include "codegen/out_model.h"
#include "codegen/out_writer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using age::engine::codegen::FlagsMask;
using age::engine::codegen::ActionEffectFacts;
using age::engine::codegen::ActionLoweringFlags;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::BarrierId;
using age::engine::codegen::BarrierSummary;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::CatalogVersion;
using age::engine::codegen::CoverageDisposition;
using age::engine::codegen::CoverageItem;
using age::engine::codegen::DropReason;
using age::engine::codegen::EffectProof;
using age::engine::codegen::EffectProofKind;
using age::engine::codegen::EmitterSupportFailure;
using age::engine::codegen::EmitterSupportFailureKind;
using age::engine::codegen::EvidenceKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GapFallback;
using age::engine::codegen::GapReason;
using age::engine::codegen::GenerationFallbackPolicy;
using age::engine::codegen::GenerationFallbackRule;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::HelperId;
using age::engine::codegen::InputDependency;
using age::engine::codegen::InputDomainId;
using age::engine::codegen::InputKind;
using age::engine::codegen::IrKind;
using age::engine::codegen::ItemKind;
using age::engine::codegen::KnownGap;
using age::engine::codegen::LedgerQuery;
using age::engine::codegen::kPassP6HelperSelection;
using age::engine::codegen::kM1bTerminalSetVersion;
using age::engine::codegen::LoweringDecision;
using age::engine::codegen::LoweringKind;
using age::engine::codegen::make_m1a_helper_catalog;
using age::engine::codegen::make_m1b_terminal_set;
using age::engine::codegen::make_m1a_terminal_set;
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
using age::engine::codegen::PlanIdentity;
using age::engine::codegen::PlanView;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::ProductBehavior;
using age::engine::codegen::P7TerminalSet;
using age::engine::codegen::Revision;
using age::engine::codegen::SourceRef;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;
using age::engine::codegen::make_plan_view;
using age::engine::codegen::p6_helper_selection_manifest;
using age::engine::codegen::action::AbiCallPayload;
using age::engine::codegen::action::ActionIrVersion;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::ActionProgramValidation;
using age::engine::codegen::action::AssignPayload;
using age::engine::codegen::action::BranchPayload;
using age::engine::codegen::action::CalleeSavedPayload;
using age::engine::codegen::action::CompareKind;
using age::engine::codegen::action::ComparePayload;
using age::engine::codegen::action::IntOpKind;
using age::engine::codegen::action::IntOpPayload;
using age::engine::codegen::action::JumpPayload;
using age::engine::codegen::action::LoadPayload;
using age::engine::codegen::action::MemoryKind;
using age::engine::codegen::action::MemoryRef;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::NopPayload;
using age::engine::codegen::action::OpaquePayload;
using age::engine::codegen::action::OpaqueReason;
using age::engine::codegen::action::ReturnPayload;
using age::engine::codegen::action::StorePayload;
using age::engine::codegen::action::ValueKind;
using age::engine::codegen::action::ValueRef;
using age::engine::codegen::Cond;
using age::engine::codegen::Gpr32;
using age::engine::codegen::kFlagZf;
using age::engine::codegen::SegOverride;
namespace action = age::engine::codegen::action;
using age::engine::codegen::ActionLowerer;
using age::engine::codegen::ActionLoweringFlags;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::FunctionLoweringBindingConfig;
using age::engine::codegen::build_function_lowering_binding;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::kPassP7CppLowering;
using age::engine::codegen::LoweringError;
using age::engine::codegen::LoweringErrorKind;
using age::engine::codegen::LoweringReturnShape;
using age::engine::codegen::P7CppLoweringPass;
using age::engine::codegen::p7_cpp_lowering_manifest;
using age::engine::codegen::lowering_error_to_pass_diagnostic;
using age::engine::codegen::fill_function_lowering_binding;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostParam;
using age::engine::abi::HostSignature;
using age::engine::abi::HostValueType;
using age::engine::abi::Location;
using age::engine::abi::Reg;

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
        for (const SourceRef& source : node.sources) {
            if (source.ea == ea) {
                return &node;
            }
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

PolicySnapshot fallback_policy_snapshot(
    const GenerationFallbackPolicy& fallback_policy) {
    PolicySnapshot snapshot;
    snapshot.fallback_policy = fallback_policy;
    if (!age::engine::codegen::is_default_generation_fallback_policy(
            fallback_policy)) {
        snapshot.revision = fallback_policy.revision;
    }
    return snapshot;
}

std::shared_ptr<const P7TerminalSet> m1b_terminal() {
    return std::make_shared<const P7TerminalSet>(make_m1b_terminal_set());
}

std::shared_ptr<const P7TerminalSet> m1a_terminal() {
    return std::make_shared<const P7TerminalSet>(make_m1a_terminal_set());
}

PipelineInputs base_inputs(const FunctionAnalysis& analysis,
                           std::shared_ptr<const PlanView> plans,
                           std::shared_ptr<const P7TerminalSet> terminal,
                           std::shared_ptr<const HelperCatalog> helpers = nullptr) {
    PipelineInputs inputs;
    inputs.machine = share(analysis);
    inputs.policy = default_policy();
    inputs.helpers = helpers != nullptr
                         ? std::move(helpers)
                         : std::make_shared<const HelperCatalog>(
                               make_m1a_helper_catalog());
    inputs.plans = std::move(plans);
    inputs.terminal_set = std::move(terminal);
    return inputs;
}

bool contains_diag(const std::vector<PassDiagnostic>& diags,
                   const char* code) {
    for (const PassDiagnostic& diag : diags) {
        if (diag.code == code) {
            return true;
        }
    }
    return false;
}

bool same_pass_diag(const PassDiagnostic& a, const PassDiagnostic& b) {
    return a.code == b.code && a.form == b.form && a.reason == b.reason &&
           a.function_ea == b.function_ea && a.insn_ea == b.insn_ea &&
           a.mnemonic == b.mnemonic && a.pass == b.pass;
}

bool same_generation_diag(const PassDiagnostic& a, const Diagnostic& b) {
    return a.code == b.code && a.form == b.form.value_or("") &&
           a.reason == b.reason && a.function_ea == b.fn_ea &&
           a.insn_ea == b.insn_ea && a.mnemonic == b.mnemonic;
}

const PassExecution* execution(const PassManagerResult& run,
                               const char* pass) {
    for (const PassExecution& exec : run.executions) {
        if (exec.pass == pass) {
            return &exec;
        }
    }
    return nullptr;
}

const LoweringDecision* decision_for_ea(const ActionProgram& action,
                                        const ActionLoweringPlan& plan,
                                        guest_ea ea) {
    const ActionNode* node = node_at(action, ea);
    if (node == nullptr) {
        return nullptr;
    }
    for (const LoweringDecision& decision : plan.decisions) {
        if (decision.node == node->id) {
            return &decision;
        }
    }
    return nullptr;
}

const KnownGap* gap_for_ea(const std::vector<KnownGap>& gaps, guest_ea ea) {
    for (const KnownGap& gap : gaps) {
        if (gap.item.source_ea == ea) {
            return &gap;
        }
    }
    return nullptr;
}

// Synthetic test-only pass that commits a hand-built ActionProgram so P6 can
// be exercised on exact Action shapes through the real PassManager (A1 runs on
// the committed Action; the Product path is not involved).
class CommitActionPass final : public Pass {
public:
    explicit CommitActionPass(ActionProgram program)
        : program_(std::move(program)) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.CommitSyntheticAction";
        manifest.owner = Owner::Module03;
        manifest.kind = PassKind::Transform;
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        manifest.reads_ir = {IrKind::Machine};
        manifest.writes_ir = {IrKind::Action};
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

MemoryRef make_memory(MemoryKind kind, u8 width, bool read, bool write,
                      std::int32_t disp = 0) {
    MemoryRef mem;
    mem.kind = kind;
    mem.width_bits = width;
    mem.read = read;
    mem.write = write;
    mem.address_width_bits = 32;
    mem.segment = SegOverride::None;
    if (kind == MemoryKind::StackArg || kind == MemoryKind::StackLocal) {
        mem.has_base = true;
        mem.base = Gpr32::Ebp;
        mem.disp = disp;
    } else if (kind == MemoryKind::General) {
        mem.has_base = true;
        mem.base = Gpr32::Eax;
        mem.disp = disp;
    }
    mem.may_alias_unknown =
        !((kind == MemoryKind::StackArg || kind == MemoryKind::StackLocal) &&
          mem.has_base && mem.base == Gpr32::Ebp && !mem.has_index);
    return mem;
}

ValueRef make_value_imm(u32 imm, u8 width) {
    ValueRef value;
    value.kind = ValueKind::Immediate;
    value.imm = imm;
    value.width_bits = width;
    return value;
}

ValueRef make_value_gpr(Gpr32 gpr, u8 width, u8 offset = 0) {
    ValueRef value;
    value.kind = ValueKind::GuestGpr;
    value.gpr = gpr;
    value.width_bits = width;
    value.byte_offset = offset;
    return value;
}

ValueRef make_value_mem(const MemoryRef& mem) {
    ValueRef value;
    value.kind = ValueKind::Memory;
    value.mem = mem;
    value.width_bits = mem.width_bits;
    return value;
}

ActionNode base_node(ActionKind kind, guest_ea ea) {
    ActionNode node;
    node.kind = kind;
    node.sources = {SourceRef{ea, 1}};
    return node;
}

ActionNode make_assign(guest_ea ea) {
    ActionNode node = base_node(ActionKind::Assign, ea);
    AssignPayload payload;
    payload.dst = Gpr32::Eax;
    payload.dst_width_bits = 32;
    payload.source_is_imm = false;
    payload.src = Gpr32::Ecx;
    payload.src_width_bits = 32;
    node.payload = payload;
    return node;
}

ActionNode make_load(guest_ea ea, MemoryKind kind, u8 width) {
    ActionNode node = base_node(ActionKind::Load, ea);
    LoadPayload payload;
    payload.dst = Gpr32::Eax;
    payload.dst_width_bits = width;
    payload.dst_byte_offset = 0;
    const std::int32_t disp =
        kind == MemoryKind::StackArg ? 8
        : kind == MemoryKind::StackLocal ? -4
                                         : 0;
    payload.mem = make_memory(kind, width, true, false, disp);
    node.payload = payload;
    node.effects.mems.push_back(payload.mem);
    return node;
}

ActionNode make_store(guest_ea ea, MemoryKind kind, u8 width) {
    ActionNode node = base_node(ActionKind::Store, ea);
    StorePayload payload;
    const std::int32_t disp =
        kind == MemoryKind::StackLocal ? -4 : 0;
    payload.mem = make_memory(kind, width, false, true, disp);
    payload.source_is_imm = false;
    payload.src = Gpr32::Ecx;
    payload.src_width_bits = width;
    node.payload = payload;
    node.effects.mems.push_back(payload.mem);
    return node;
}

ActionNode make_intop(guest_ea ea, IntOpKind op, bool has_source,
                      const ValueRef& source) {
    ActionNode node = base_node(ActionKind::IntOp, ea);
    IntOpPayload payload;
    payload.op = op;
    payload.dst = Gpr32::Eax;
    payload.width_bits = 32;
    payload.destination_read = true;
    payload.has_source = has_source;
    payload.source = source;
    node.payload = payload;
    return node;
}

ActionNode make_compare(guest_ea ea, u8 width, const ValueRef& rhs) {
    ActionNode node = base_node(ActionKind::Compare, ea);
    ComparePayload payload;
    payload.kind = CompareKind::Cmp;
    payload.width_bits = width;
    payload.lhs = make_value_gpr(Gpr32::Eax, width, 0);
    payload.rhs = rhs;
    node.payload = payload;
    return node;
}

ActionNode make_callee(guest_ea ea, bool save) {
    ActionNode node = base_node(
        save ? ActionKind::CalleeSavedSave : ActionKind::CalleeSavedRestore,
        ea);
    CalleeSavedPayload payload;
    payload.reg = Gpr32::Ebx;
    node.payload = payload;
    return node;
}

ActionNode make_abicall(guest_ea ea, guest_ea target) {
    ActionNode node = base_node(ActionKind::AbiCall, ea);
    node.effects.is_call = true;
    node.effects.unknown = true;
    node.effects.may_throw = true;
    AbiCallPayload payload;
    payload.call_ea = ea;
    payload.target_ea = target;
    payload.host_symbol = "age::engine::generated::lift_fn_1_70017000";
    payload.has_cleanup = false;
    payload.cleanup_bytes = 0;
    payload.cleanup_ea = 0;
    payload.result_gpr = Gpr32::Eax;
    payload.result_width_bits = 32;
    node.payload = payload;
    return node;
}

ActionNode make_nop(guest_ea ea) {
    ActionNode node = base_node(ActionKind::Nop, ea);
    node.payload = NopPayload{};
    return node;
}

ActionNode make_return(guest_ea ea) {
    ActionNode node = base_node(ActionKind::Return, ea);
    ReturnPayload payload;
    payload.ret_imm_bytes = 0;
    node.payload = payload;
    return node;
}

ActionNode make_opaque(guest_ea ea, OpaqueReason reason,
                       age::engine::codegen::Op op) {
    ActionNode node = base_node(ActionKind::Opaque, ea);
    OpaquePayload payload;
    payload.reason = reason;
    payload.op = op;
    payload.structure = age::engine::codegen::StructuralKind::None;
    node.payload = payload;
    node.effects.unknown = true;
    return node;
}

ActionProgram single_block_program(guest_ea fn,
                                   std::vector<ActionNode> nodes) {
    ActionProgram program;
    program.function_ea = fn;
    program.version = ActionIrVersion::M1a;
    for (const ActionNode& node : nodes) {
        if (node.kind == ActionKind::AbiCall) {
            program.version = ActionIrVersion::M1b;
        }
    }
    program.blocks.resize(1);
    program.blocks[0].label_ea = fn;
    program.entry = age::engine::codegen::action::BlockId{0};
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        nodes[i].id = NodeId{static_cast<u32>(i + 1)};
        program.blocks[0].nodes.push_back(nodes[i].id);
        program.nodes.push_back(std::move(nodes[i]));
    }
    return program;
}

std::shared_ptr<const ActionLoweringPlan> published_plan(
    const PassManager& manager, guest_ea fn, Revision action_revision,
    Revision machine_revision, CatalogVersion catalog_version,
    Revision policy_revision) {
    CacheStamp stamp;
    stamp.policy = PolicyId::M1aDefault;
    stamp.deps = {
        InputDependency{InputKind::Action, UnitId{UnitKind::Function, 0, fn},
                        action_revision, PlanIdentity{}},
        InputDependency{InputKind::Machine, UnitId{UnitKind::Function, 0, fn},
                        machine_revision, PlanIdentity{}},
        InputDependency{InputKind::HelperCatalog,
                        UnitId{UnitKind::HelperCatalog, 0, 0}, catalog_version,
                        PlanIdentity{}},
        InputDependency{InputKind::Policy,
                        UnitId{UnitKind::Policy, 0,
                               static_cast<u64>(PolicyId::M1aDefault)},
                        policy_revision, PlanIdentity{}},
    };
    std::string error;
    if (!age::engine::codegen::canonicalize(&stamp, &error)) {
        return nullptr;
    }
    return manager.analyses().get<ActionLoweringPlan>(
        AnalysisIdentity{AnalysisId::ActionLoweringPlan,
                         UnitId{UnitKind::Function, 0, fn}},
        stamp);
}

void test_p6_manifest_and_plan_id() {
    const PassManifest manifest = p6_helper_selection_manifest();
    CHECK(manifest.id == kPassP6HelperSelection);
    CHECK(manifest.kind == PassKind::Validate);
    CHECK(manifest.barrier == BarrierId::B5_ActionToOutput);
    CHECK(manifest.coverage.barrier == BarrierId::B5_ActionToOutput);
    CHECK(manifest.coverage.input_domains ==
          std::vector<InputDomainId>{InputDomainId::B5_LowerableActions});
    CHECK(manifest.coverage.allowed_drop_reasons ==
          std::vector<DropReason>{DropReason::Nop});
    CHECK(std::find(manifest.coverage.allowed_drop_reasons.begin(),
                    manifest.coverage.allowed_drop_reasons.end(),
                    DropReason::AbiStructuralAbsorbedIntoFramePlan) ==
          manifest.coverage.allowed_drop_reasons.end());
    CHECK(manifest.coverage.allowed_gap_reasons ==
          std::vector<GapReason>{GapReason::ActionLoweringNotImplemented});
    CHECK(manifest.coverage.drop_policy ==
          age::engine::codegen::DropPolicy::ExplicitDecisionOnly);
    CHECK(manifest.coverage.preserve_policy ==
          age::engine::codegen::PreservePolicy::TerminalOnly);
    const P7TerminalSet m1b = make_m1b_terminal_set();
    CHECK(manifest.coverage.terminal_legal == m1b.legal_actions);
    CHECK(manifest.coverage.terminal_set_version.has_value());
    if (manifest.coverage.terminal_set_version.has_value()) {
        CHECK(*manifest.coverage.terminal_set_version ==
              kM1bTerminalSetVersion);
    }
    CHECK((manifest.reads_ir ==
           std::vector<IrKind>{IrKind::Machine, IrKind::Action}));
    CHECK(manifest.writes_ir.empty());
    CHECK(manifest.reads_analysis ==
          std::vector<AnalysisId>{AnalysisId::ActionEffectFacts});
    CHECK(manifest.produces_analysis ==
          std::vector<AnalysisId>{AnalysisId::ActionLoweringPlan});
    bool saw_helpers = false;
    bool saw_terminal = false;
    bool saw_policy = false;
    for (const auto& requirement : manifest.requirements) {
        saw_helpers |= requirement.kind == InputKind::HelperCatalog;
        saw_terminal |= requirement.kind == InputKind::TerminalSet;
        saw_policy |= requirement.kind == InputKind::Policy;
    }
    CHECK(saw_helpers);
    CHECK(saw_terminal);
    CHECK(saw_policy);
    CHECK(manifest.rule_order.empty());
    CHECK(manifest.owner == Owner::Module03);
    CHECK(age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringPlan,
        typeid(std::shared_ptr<const ActionLoweringPlan>)));
    CHECK(!age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringPlan,
        typeid(std::shared_ptr<const ActionLoweringFlags>)));
    CHECK(age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringFlags,
        typeid(std::shared_ptr<const ActionLoweringFlags>)));
}

// Real bytes used by the support-gate pipeline tests.
const Bytes kSimple = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
const Bytes kUnclaimed = {0x55, 0x8B, 0xEC, 0x50,
                          0x83, 0xC4, 0x04, 0x5D, 0xC3};
const Bytes kIndirect = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
const Bytes kSupportFailures = {0x55, 0x8B, 0xEC, 0x50, 0x66, 0x85,
                                0xC0, 0x8D, 0x45, 0xFC, 0x5D, 0xC3};
const Bytes kCaller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                       0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x0F,
                       0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
// EH/segment fixture (same shape as the Action IR EH probe): EH registration
// pushes, fs:[0] reads/writes, absolute read, ESP/EBP form and LEA.
const Bytes kEhFs0 = {
    0x55, 0x8B, 0xEC,
    0x6A, 0xFF,
    0x68, 0x78, 0x56, 0x34, 0x12,
    0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x50,
    0x83, 0xEC, 0x10,
    0x8B, 0x05, 0x00, 0x30, 0x00, 0x70,
    0x33, 0xC5,
    0x89, 0x45, 0xEC,
    0x8D, 0x45, 0xF4,
    0x64, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x8B, 0x4D, 0xF4,
    0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0x8B, 0xE5,
    0x5D, 0xC3,
};

PlanBundle caller_bundle() {
    PlanBundle bundle;
    bundle.call_plans_revision = 1;
    age::engine::codegen::CallEmitPlan plan;
    plan.call_ea = 0x7000100Bu;
    plan.host_symbol = "age::engine::generated::lift_fn_1_70002000";
    age::engine::codegen::CallArgSource arg0;
    arg0.kind = age::engine::codegen::CallArgSource::Kind::Gpr;
    arg0.gpr = Gpr32::Eax;
    arg0.push_ea = 0x7000100Au;
    age::engine::codegen::CallArgSource arg1;
    arg1.kind = age::engine::codegen::CallArgSource::Kind::Gpr;
    arg1.gpr = Gpr32::Ecx;
    arg1.push_ea = 0x70001009u;
    plan.args = {arg0, arg1};
    bundle.call_plans = {plan};
    return bundle;
}

void test_helper_matrix_and_nop_drop() {
    const guest_ea fn = 0x70100000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    const guest_ea base = fn + 0x200;
    u32 index = 0;
    const auto next_ea = [&]() { return base + 4 * (index++); };

    const MemoryRef load_general32 =
        make_memory(MemoryKind::General, 32, true, false, 0);
    const MemoryRef load_general8 =
        make_memory(MemoryKind::General, 8, true, false, 0);
    const MemoryRef int_general32 =
        make_memory(MemoryKind::General, 32, true, false, 0);
    const MemoryRef int_stack =
        make_memory(MemoryKind::StackLocal, 32, true, false, -4);
    const MemoryRef cmp_general32 =
        make_memory(MemoryKind::General, 32, true, false, 0);
    const MemoryRef cmp_general8 =
        make_memory(MemoryKind::General, 8, true, false, 0);
    const MemoryRef cmp_stack =
        make_memory(MemoryKind::StackLocal, 32, true, false, -4);

    const guest_ea ea_assign = next_ea();
    const guest_ea ea_load_arg = next_ea();
    const guest_ea ea_load_local = next_ea();
    const guest_ea ea_load_g32 = next_ea();
    const guest_ea ea_load_g8 = next_ea();
    const guest_ea ea_store_local32 = next_ea();
    const guest_ea ea_store_local8 = next_ea();
    const guest_ea ea_store_g32 = next_ea();
    const guest_ea ea_int_g32 = next_ea();
    const guest_ea ea_int_stack = next_ea();
    const guest_ea ea_int_imm = next_ea();
    const guest_ea ea_int_reg = next_ea();
    const guest_ea ea_int_inc = next_ea();
    const guest_ea ea_cmp_g32 = next_ea();
    const guest_ea ea_cmp_g8 = next_ea();
    const guest_ea ea_cmp_stack = next_ea();
    const guest_ea ea_cmp_imm = next_ea();
    const guest_ea ea_cmp_reg = next_ea();
    const guest_ea ea_save = next_ea();
    const guest_ea ea_restore = next_ea();
    const guest_ea ea_abicall = next_ea();
    const guest_ea ea_nop = next_ea();
    const guest_ea ea_return = next_ea();

    std::vector<ActionNode> nodes;
    nodes.push_back(make_assign(ea_assign));
    nodes.push_back(make_load(ea_load_arg, MemoryKind::StackArg, 32));
    nodes.push_back(make_load(ea_load_local, MemoryKind::StackLocal, 32));
    nodes.push_back(make_load(ea_load_g32, MemoryKind::General, 32));
    nodes.push_back(make_load(ea_load_g8, MemoryKind::General, 8));
    nodes.push_back(make_store(ea_store_local32, MemoryKind::StackLocal, 32));
    nodes.push_back(make_store(ea_store_local8, MemoryKind::StackLocal, 8));
    nodes.push_back(make_store(ea_store_g32, MemoryKind::General, 32));
    nodes.push_back(make_intop(ea_int_g32, IntOpKind::Add, true,
                               make_value_mem(int_general32)));
    nodes.push_back(make_intop(ea_int_stack, IntOpKind::Add, true,
                               make_value_mem(int_stack)));
    nodes.push_back(
        make_intop(ea_int_imm, IntOpKind::Add, true, make_value_imm(1, 32)));
    nodes.push_back(make_intop(ea_int_reg, IntOpKind::Add, true,
                               make_value_gpr(Gpr32::Ecx, 32)));
    nodes.push_back(
        make_intop(ea_int_inc, IntOpKind::Inc, false, ValueRef{}));
    nodes.push_back(make_compare(ea_cmp_g32, 32,
                                 make_value_mem(cmp_general32)));
    nodes.push_back(
        make_compare(ea_cmp_g8, 8, make_value_mem(cmp_general8)));
    nodes.push_back(
        make_compare(ea_cmp_stack, 32, make_value_mem(cmp_stack)));
    nodes.push_back(
        make_compare(ea_cmp_imm, 32, make_value_imm(1, 32)));
    nodes.push_back(
        make_compare(ea_cmp_reg, 32, make_value_gpr(Gpr32::Ecx, 32)));
    nodes.push_back(make_callee(ea_save, true));
    nodes.push_back(make_callee(ea_restore, false));
    nodes.push_back(make_abicall(ea_abicall, fn + 0x500));
    nodes.push_back(make_nop(ea_nop));
    nodes.push_back(make_return(ea_return));

    ActionProgram action = single_block_program(fn, std::move(nodes));
    ActionProgramValidation validation;
    CHECK(age::engine::codegen::action::validate_action_program(action,
                                                                 &validation));
    CHECK(action.version == ActionIrVersion::M1b);

    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitActionPass>(action));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.output == nullptr);
    CHECK(run.action != nullptr);
    if (run.action == nullptr) {
        return;
    }
    CHECK(run.action->revision == 1);
    const PassExecution* p6_exec =
        execution(run, kPassP6HelperSelection);
    CHECK(p6_exec != nullptr);
    if (p6_exec != nullptr) {
        CHECK(p6_exec->committed);
        CHECK(p6_exec->report.ok);
        CHECK(p6_exec->report.analysis_reads ==
              std::vector<AnalysisId>{AnalysisId::ActionEffectFacts});
    }
    const auto plan =
        published_plan(manager, fn, 1, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    CHECK(plan->action_revision == 1);
    CHECK(plan->terminal_set_version == kM1bTerminalSetVersion);
    CHECK(plan->helper_catalog_version == 1);
    CHECK(!plan->support_failure.has_value());
    CHECK(plan->decisions.size() == action.nodes.size());
    const auto expect_kind = [&](guest_ea ea, LoweringKind kind,
                                 std::optional<HelperId> helper) {
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, ea);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == kind);
            CHECK(decision->helper == helper);
            CHECK(!decision->failure.has_value());
        }
    };
    expect_kind(ea_assign, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_load_arg, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_load_local, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_load_g32, LoweringKind::Helper, HelperId::MemRd32);
    expect_kind(ea_load_g8, LoweringKind::Helper, HelperId::MemRd8);
    expect_kind(ea_store_local32, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_store_local8, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_store_g32, LoweringKind::Helper, HelperId::MemWr32);
    expect_kind(ea_int_g32, LoweringKind::Helper, HelperId::MemRd32);
    expect_kind(ea_int_stack, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_int_imm, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_int_reg, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_int_inc, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_cmp_g32, LoweringKind::Helper, HelperId::MemRd32);
    expect_kind(ea_cmp_g8, LoweringKind::Helper, HelperId::MemRd8);
    expect_kind(ea_cmp_stack, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_cmp_imm, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_cmp_reg, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_save, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_restore, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_abicall, LoweringKind::Direct, std::nullopt);
    expect_kind(ea_return, LoweringKind::Direct, std::nullopt);
    {
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, ea_nop);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == LoweringKind::ExplicitDrop);
            CHECK(!decision->helper.has_value());
            CHECK(!decision->failure.has_value());
        }
    }
    // Decisions are strictly ascending by NodeId and cover every node.
    for (std::size_t i = 1; i < plan->decisions.size(); ++i) {
        CHECK(plan->decisions[i - 1].node < plan->decisions[i].node);
    }
    for (const ActionNode& node : run.action->nodes) {
        bool found = false;
        for (const LoweringDecision& decision : plan->decisions) {
            if (decision.node == node.id) {
                found = true;
                break;
            }
        }
        CHECK(found);
    }
    const BarrierSummary b5 =
        manager.ledger().summary(BarrierId::B5_ActionToOutput);
    CHECK(b5.status == age::engine::codegen::BarrierStatus::Computed);
    CHECK(b5.domain_mode == age::engine::codegen::BarrierDomainMode::Full);
    CHECK(b5.input_items == action.nodes.size());
    CHECK(b5.explicit_drops == 1);
    CHECK(b5.known_gaps == 0);
    CHECK(b5.unaccounted == 0);
    CHECK(b5.preserved == action.nodes.size() - 1);
    CHECK(b5.covered == action.nodes.size());
    bool saw_nop_drop = false;
    bool saw_terminal_preserved = false;
    for (const auto& entry :
         manager.ledger().entries(BarrierId::B5_ActionToOutput)) {
        if (entry.disposition == CoverageDisposition::ExplicitDrop &&
            entry.item.source_ea == ea_nop) {
            saw_nop_drop = true;
            CHECK(entry.drop.has_value());
            if (entry.drop.has_value()) {
                CHECK(entry.drop->key.reason == DropReason::Nop);
                CHECK(entry.owner == Owner::Module03);
            }
        }
        if (entry.disposition == CoverageDisposition::Preserved &&
            entry.terminal_legal) {
            saw_terminal_preserved = true;
            CHECK(!entry.forward_to.has_value());
        }
    }
    CHECK(saw_nop_drop);
    CHECK(saw_terminal_preserved);
}

void test_branch_jump_direct() {
    const guest_ea fn = 0x70101000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    const guest_ea base = fn + 0x200;
    ActionNode compare = make_compare(
        base, 32, make_value_gpr(Gpr32::Ecx, 32));
    ActionNode branch = base_node(ActionKind::Branch, base + 4);
    BranchPayload branch_payload;
    branch_payload.cond = Cond::E;
    branch_payload.flags_read = age::engine::codegen::kFlagZf;
    branch_payload.target = age::engine::codegen::action::BlockId{1};
    branch.payload = branch_payload;
    ActionNode jump = base_node(ActionKind::Jump, base + 8);
    JumpPayload jump_payload;
    jump_payload.target = age::engine::codegen::action::BlockId{1};
    jump.payload = jump_payload;
    ActionNode ret = make_return(base + 12);

    ActionProgram program;
    program.function_ea = fn;
    program.version = ActionIrVersion::M1a;
    program.entry = age::engine::codegen::action::BlockId{0};
    program.blocks.resize(2);
    program.blocks[0].label_ea = fn;
    program.blocks[0].nodes = {NodeId{1}, NodeId{2}, NodeId{3}};
    program.blocks[0].successors = {
        age::engine::codegen::action::BlockId{1}};
    program.blocks[1].label_ea = fn + 0x100;
    program.blocks[1].nodes = {NodeId{4}};
    compare.id = NodeId{1};
    branch.id = NodeId{2};
    jump.id = NodeId{3};
    ret.id = NodeId{4};
    program.nodes = {compare, branch, jump, ret};
    ActionProgramValidation validation;
    CHECK(age::engine::codegen::action::validate_action_program(program,
                                                                 &validation));

    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitActionPass>(program));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const auto plan = published_plan(manager, fn, 1, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    const auto expect_direct = [&](guest_ea ea) {
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, ea);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == LoweringKind::Direct);
        }
    };
    expect_direct(base);
    expect_direct(base + 4);
    expect_direct(base + 8);
    expect_direct(base + 12);
    CHECK(manager.ledger()
              .summary(BarrierId::B5_ActionToOutput)
              .preserved == 4);
}

void test_fallback_policy_p6_and_stamp() {
    const guest_ea fn = 0x7010D000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kUnclaimed, fn, &machine)) {
        return;
    }
    const auto rule = [](GapFallback fallback, EffectProofKind proof_kind,
                         const char* detail) {
        GenerationFallbackRule r;
        r.reason = GapReason::ActionLoweringNotImplemented;
        r.owner = Owner::Module03;
        r.target_slice = "M5/current-support";
        r.policy = PolicyId::M1aDefault;
        r.fallback = fallback;
        r.proof = EffectProof{proof_kind, detail};
        return r;
    };
    const auto run = [&](const GenerationFallbackPolicy& fallback_policy,
                         PassManagerResult* out,
                         std::unique_ptr<PassManager>* storage) -> PassManager* {
        auto snapshot = std::make_shared<const PolicySnapshot>(
            fallback_policy_snapshot(fallback_policy));
        PipelineInputs inputs = base_inputs(machine, nullptr, m1b_terminal());
        inputs.policy = std::move(snapshot);
        auto manager = std::make_unique<PassManager>(std::move(inputs));
        manager->add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager->add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager->add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager->add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        *out = manager->run();
        *storage = std::move(manager);
        return storage->get();
    };
    const auto gaps_by_ea = [](const PassManager& manager, guest_ea ea) {
        std::vector<KnownGap> gaps;
        const auto all = manager.ledger().known_gaps();
        for (const KnownGap& gap : all) {
            if (gap.item.source_ea == ea) {
                gaps.push_back(gap);
            }
        }
        return gaps;
    };

    // Explicit FailClosed rule: the rule's proof is recorded verbatim; the
    // policy revision enters the P6 plan stamp; the old support failure is
    // unchanged (no new marker/termination).
    {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = 7;
        policy.rules.push_back(rule(GapFallback::FailClosed,
                                    EffectProofKind::FailClosed,
                                    "owner fail-closed proof"));
        PassManagerResult run_result;
        std::unique_ptr<PassManager> storage;
        PassManager* manager = run(policy, &run_result, &storage);
        CHECK(run_result.ok);
        if (!run_result.ok || run_result.action == nullptr) {
            return;
        }
        const auto plan = published_plan(*manager, fn,
                                         run_result.action->revision, 0, 1, 7);
        CHECK(plan != nullptr);
        CHECK(published_plan(*manager, fn, run_result.action->revision, 0, 1,
                             0) == nullptr);
        if (plan == nullptr) {
            return;
        }
        CHECK(plan->support_failure.has_value());
        if (plan->support_failure.has_value()) {
            CHECK(plan->support_failure->form == "function_structure");
            CHECK(plan->support_failure->reason.find("body push") !=
                  std::string::npos);
        }
        const std::vector<KnownGap> gaps = gaps_by_ea(*manager, fn + 3);
        CHECK(gaps.size() == 1);
        for (const KnownGap& gap : gaps) {
            CHECK(gap.target_slice == "M5/current-support");
            CHECK(gap.fallback == GapFallback::FailClosed);
            CHECK(gap.product_behavior == ProductBehavior::FailClosed);
            CHECK(gap.effect_proof.kind == EffectProofKind::FailClosed);
            CHECK(gap.effect_proof.detail == "owner fail-closed proof");
            CHECK(gap.policy == PolicyId::M1aDefault);
        }
    }
    // Explicit Unsupported rule: recorded Unsupported with the rule proof.
    {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = 8;
        policy.rules.push_back(rule(GapFallback::Unsupported,
                                    EffectProofKind::UnsupportedProof,
                                    "owner unsupported proof"));
        PassManagerResult run_result;
        std::unique_ptr<PassManager> storage;
        PassManager* manager = run(policy, &run_result, &storage);
        CHECK(run_result.ok);
        if (!run_result.ok || run_result.action == nullptr) {
            return;
        }
        const auto plan = published_plan(*manager, fn,
                                         run_result.action->revision, 0, 1, 8);
        CHECK(plan != nullptr);
        const std::vector<KnownGap> gaps = gaps_by_ea(*manager, fn + 3);
        CHECK(gaps.size() == 1);
        for (const KnownGap& gap : gaps) {
            CHECK(gap.fallback == GapFallback::Unsupported);
            CHECK(gap.product_behavior == ProductBehavior::Unsupported);
            CHECK(gap.effect_proof.kind == EffectProofKind::UnsupportedProof);
            CHECK(gap.effect_proof.detail == "owner unsupported proof");
        }
    }
    // Explicit Abort/Trap rules: M3a-2a never activates them. The recorded
    // KnownGap fallback/product_behavior is Unsupported (never Abort/Trap),
    // the proof states the 07/12 runtime is not ready, and the product still
    // fails with the old support-gate code/form.
    for (const GapFallback requested :
         {GapFallback::Abort, GapFallback::Trap}) {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = requested == GapFallback::Abort ? 9u : 10u;
        policy.rules.push_back(rule(requested, EffectProofKind::SafetyProof,
                                    "owner safety proof"));
        PassManagerResult run_result;
        std::unique_ptr<PassManager> storage;
        PassManager* manager = run(policy, &run_result, &storage);
        CHECK(run_result.ok);
        if (!run_result.ok || run_result.action == nullptr) {
            return;
        }
        const auto plan = published_plan(*manager, fn,
                                         run_result.action->revision, 0, 1,
                                         policy.revision);
        CHECK(plan != nullptr);
        if (plan == nullptr) {
            return;
        }
        CHECK(plan->support_failure.has_value());
        if (plan->support_failure.has_value()) {
            CHECK(plan->support_failure->code == "gen.form_unsupported");
            CHECK(plan->support_failure->form == "function_structure");
            CHECK(plan->support_failure->reason.find("07/12") !=
                  std::string::npos);
            CHECK(plan->support_failure->reason.find("runtime") !=
                  std::string::npos);
        }
        const std::vector<KnownGap> gaps = gaps_by_ea(*manager, fn + 3);
        CHECK(gaps.size() == 1);
        for (const KnownGap& gap : gaps) {
            CHECK(gap.fallback == GapFallback::Unsupported);
            CHECK(gap.product_behavior == ProductBehavior::Unsupported);
            CHECK(gap.fallback != requested);
            CHECK(gap.effect_proof.kind == EffectProofKind::UnsupportedProof);
            CHECK(gap.effect_proof.detail.find("07/12") != std::string::npos);
            CHECK(gap.effect_proof.detail.find("owner safety proof") !=
                  std::string::npos);
        }
    }
    // A snapshot whose revision does not match the non-default fallback
    // policy is rejected (stale/inconsistent policy gate).
    {
        GenerationFallbackPolicy policy;
        policy.id = PolicyId::M1aDefault;
        policy.revision = 11;
        policy.rules.push_back(rule(GapFallback::FailClosed,
                                    EffectProofKind::FailClosed,
                                    "owner fail-closed proof"));
        PolicySnapshot snapshot = fallback_policy_snapshot(policy);
        snapshot.revision = 0;
        PipelineInputs inputs = base_inputs(machine, nullptr, m1b_terminal());
        inputs.policy = std::make_shared<const PolicySnapshot>(snapshot);
        auto manager = std::make_unique<PassManager>(std::move(inputs));
        manager->add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager->add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager->add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager->add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult run_result = manager->run();
        CHECK(!run_result.ok);
        CHECK(contains_diag(run_result.diagnostics,
                            "p6.fallback_policy_invalid"));
    }
}

void test_support_failure_h1_unclaimed() {
    const guest_ea fn = 0x70102000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kUnclaimed, fn, &machine)) {
        return;
    }
    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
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
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const auto plan = published_plan(manager, fn, run.action->revision, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    // Old support-gate first failure: unclaimed body push at fn+3 (H1), still
    // the exact old form/reason/mnemonic; pass is P6.
    CHECK(plan->support_failure.has_value());
    if (plan->support_failure.has_value()) {
        const PassDiagnostic& failure = *plan->support_failure;
        CHECK(failure.code == "gen.form_unsupported");
        CHECK(failure.form == "function_structure");
        CHECK(failure.reason.find("body push") != std::string::npos);
        CHECK(failure.insn_ea == fn + 3);
        CHECK(failure.mnemonic == std::optional<std::string>("push"));
        CHECK(failure.pass ==
              std::optional<std::string>(kPassP6HelperSelection));
        Diagnostic old_first;
        CHECK(!age::engine::codegen::validate_emitter_support(
            fn, machine, &old_first));
        CHECK(same_generation_diag(failure, old_first));
    }
    const LoweringDecision* push_decision =
        decision_for_ea(*run.action, *plan, fn + 3);
    CHECK(push_decision != nullptr);
    if (push_decision != nullptr) {
        CHECK(push_decision->kind == LoweringKind::Unsupported);
        CHECK(push_decision->failure.has_value());
        if (push_decision->failure.has_value() &&
            plan->support_failure.has_value()) {
            CHECK(same_pass_diag(*push_decision->failure,
                                 *plan->support_failure));
        }
    }
    const LoweringDecision* cleanup_decision =
        decision_for_ea(*run.action, *plan, fn + 4);
    CHECK(cleanup_decision != nullptr);
    if (cleanup_decision != nullptr) {
        CHECK(cleanup_decision->kind == LoweringKind::Unsupported);
        CHECK(cleanup_decision->failure.has_value());
    }
    const LoweringDecision* ret_decision =
        decision_for_ea(*run.action, *plan, fn + 8);
    CHECK(ret_decision != nullptr);
    if (ret_decision != nullptr) {
        CHECK(ret_decision->kind == LoweringKind::Direct);
    }
    // H1: unclaimed AddEsp/cleanup is a KnownGap, never an ExplicitDrop;
    // the only P6 drop reason is Nop (manifest asserted above).
    LedgerQuery explicit_drop_query;
    explicit_drop_query.barrier = BarrierId::B5_ActionToOutput;
    explicit_drop_query.disposition = CoverageDisposition::ExplicitDrop;
    CHECK(manager.ledger().query(explicit_drop_query).empty());
    const auto gaps = manager.ledger().known_gaps();
    CHECK(gaps.size() == 2);
    const KnownGap* push_gap = gap_for_ea(gaps, fn + 3);
    const KnownGap* cleanup_gap = gap_for_ea(gaps, fn + 4);
    CHECK(push_gap != nullptr);
    CHECK(cleanup_gap != nullptr);
    for (const KnownGap* gap : {push_gap, cleanup_gap}) {
        if (gap == nullptr) {
            continue;
        }
        CHECK(gap->recorder == kPassP6HelperSelection);
        CHECK(gap->owner == Owner::Module03);
        CHECK(gap->target_slice == "M5/current-support");
        CHECK(gap->reason == GapReason::ActionLoweringNotImplemented);
        CHECK(gap->fallback == GapFallback::Unsupported);
        CHECK(gap->product_behavior == ProductBehavior::Unsupported);
        CHECK(gap->effect_proof.kind == EffectProofKind::UnsupportedProof);
        CHECK(!gap->sources.empty());
        CHECK(!gap->deferred_plan.empty());
    }
    const BarrierSummary b5 =
        manager.ledger().summary(BarrierId::B5_ActionToOutput);
    CHECK(b5.known_gaps == 2);
    CHECK(b5.explicit_drops == 0);
    CHECK(b5.preserved == 1);
    CHECK(b5.unaccounted == 0);
    CHECK(b5.input_items == 3);
    const PassExecution* p6_exec = execution(run, kPassP6HelperSelection);
    CHECK(p6_exec != nullptr);
    if (p6_exec != nullptr) {
        CHECK(p6_exec->report.drop_decisions.empty());
    }
}

void test_support_failures_order_and_mapping() {
    const guest_ea fn = 0x70103000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSupportFailures, fn, &machine)) {
        return;
    }
    // The LEA requires a FramePlan, as in the P3 probe: materialize the
    // address-taken slot.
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
        machine, plans_for(fn, std::make_shared<const PlanBundle>(bundle)),
        m1b_terminal());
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
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const std::vector<EmitterSupportFailure> failures =
        age::engine::codegen::collect_emitter_support_failures(fn, machine);
    CHECK(failures.size() == 3);
    if (failures.size() == 3) {
        CHECK(failures[0].kind == EmitterSupportFailureKind::UnclaimedBodyPush);
        CHECK(failures[0].insn_ea == fn + 3);
        CHECK(failures[1].kind == EmitterSupportFailureKind::Test16);
        CHECK(failures[1].insn_ea == fn + 4);
        CHECK(failures[2].kind == EmitterSupportFailureKind::Lea);
        CHECK(failures[2].insn_ea == fn + 7);
    }
    const auto plan = published_plan(manager, fn, run.action->revision, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    CHECK(plan->support_failure.has_value());
    if (plan->support_failure.has_value()) {
        CHECK(plan->support_failure->insn_ea == fn + 3);
        CHECK(plan->support_failure->form == "function_structure");
        CHECK(plan->support_failure->mnemonic ==
              std::optional<std::string>("push"));
    }
    const auto expect_unsupported = [&](guest_ea ea, const char* form,
                                        const char* reason_substring,
                                        const char* mnemonic) {
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, ea);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == LoweringKind::Unsupported);
            CHECK(decision->failure.has_value());
            if (decision->failure.has_value()) {
                CHECK(decision->failure->code == "gen.form_unsupported");
                CHECK(decision->failure->form == form);
                CHECK(decision->failure->reason.find(reason_substring) !=
                      std::string::npos);
                CHECK(decision->failure->mnemonic ==
                      std::optional<std::string>(mnemonic));
                CHECK(decision->failure->pass ==
                      std::optional<std::string>(kPassP6HelperSelection));
            }
        }
    };
    expect_unsupported(fn + 3, "function_structure", "body push", "push");
    expect_unsupported(fn + 4, "function_emit", "16-bit", "test");
    expect_unsupported(fn + 7, "function_emit", "LEA", "lea");
    const LoweringDecision* ret_decision =
        decision_for_ea(*run.action, *plan, fn + 11);
    CHECK(ret_decision != nullptr);
    if (ret_decision != nullptr) {
        CHECK(ret_decision->kind == LoweringKind::Direct);
    }
    const auto gaps = manager.ledger().known_gaps();
    CHECK(gaps.size() == 3);
    for (guest_ea ea : {fn + 3, fn + 4, fn + 7}) {
        const KnownGap* gap = gap_for_ea(gaps, ea);
        CHECK(gap != nullptr);
        if (gap != nullptr) {
            CHECK(gap->owner == Owner::Module03);
            CHECK(gap->target_slice == "M5/current-support");
            CHECK(gap->reason == GapReason::ActionLoweringNotImplemented);
            CHECK(gap->fallback == GapFallback::Unsupported);
        }
    }
    const BarrierSummary b5 =
        manager.ledger().summary(BarrierId::B5_ActionToOutput);
    CHECK(b5.known_gaps == 3);
    CHECK(b5.preserved == 1);
    CHECK(b5.unaccounted == 0);
}

void test_indirect_call_mapping() {
    const guest_ea fn = 0x70104000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kIndirect, fn, &machine)) {
        return;
    }
    const std::vector<EmitterSupportFailure> failures =
        age::engine::codegen::collect_emitter_support_failures(fn, machine);
    CHECK(failures.size() == 1);
    if (failures.size() == 1) {
        CHECK(failures[0].kind == EmitterSupportFailureKind::IndirectCall);
        CHECK(failures[0].insn_ea == fn + 3);
        CHECK(failures[0].diagnostic.form ==
              std::optional<std::string>("function_structure"));
        CHECK(failures[0].diagnostic.reason.find("structural") !=
              std::string::npos);
    }
    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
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
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const auto plan = published_plan(manager, fn, run.action->revision, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    CHECK(plan->support_failure.has_value());
    if (plan->support_failure.has_value()) {
        CHECK(plan->support_failure->insn_ea == fn + 3);
        CHECK(plan->support_failure->form == "function_structure");
        CHECK(plan->support_failure->mnemonic ==
              std::optional<std::string>("call"));
    }
    const LoweringDecision* site_decision =
        decision_for_ea(*run.action, *plan, fn + 3);
    CHECK(site_decision != nullptr);
    if (site_decision != nullptr) {
        CHECK(site_decision->kind == LoweringKind::Unsupported);
    }
    const auto gaps = manager.ledger().known_gaps();
    const KnownGap* gap = gap_for_ea(gaps, fn + 3);
    CHECK(gap != nullptr);
    if (gap != nullptr) {
        CHECK(gap->owner == Owner::Module03);
        CHECK(gap->target_slice == "M6/route");
        CHECK(gap->reason == GapReason::ActionLoweringNotImplemented);
        CHECK(gap->fallback == GapFallback::Unsupported);
        CHECK(gap->effect_proof.kind == EffectProofKind::UnsupportedProof);
    }
}

void test_eh_segment_owner_mapping() {
    const guest_ea fn = 0x70105000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    const guest_ea base = fn + 0x200;
    const guest_ea ea_eh = base;
    const guest_ea ea_segment = base + 4;
    const guest_ea ea_frame_reg = base + 8;
    const guest_ea ea_other_structural = base + 12;
    const guest_ea ea_return = base + 16;
    // No matching Machine support failure for these hand-built nodes: they are
    // the defensive Unsupported branch, whose owner/target mapping still follows
    // the L-7 form (EH/segment -> Module06/M5-EH).
    std::vector<ActionNode> nodes;
    nodes.push_back(make_opaque(ea_eh, OpaqueReason::EhStructuralForm,
                                age::engine::codegen::Op::Push));
    nodes.push_back(make_opaque(ea_segment, OpaqueReason::SegmentAccessForm,
                                age::engine::codegen::Op::Mov));
    nodes.push_back(make_opaque(ea_frame_reg, OpaqueReason::FrameRegisterValue,
                                age::engine::codegen::Op::Xor));
    nodes.push_back(make_opaque(ea_other_structural,
                                OpaqueReason::UnsupportedStructuralForm,
                                age::engine::codegen::Op::Sub));
    nodes.push_back(make_return(ea_return));
    ActionProgram action = single_block_program(fn, std::move(nodes));
    ActionProgramValidation validation;
    CHECK(age::engine::codegen::action::validate_action_program(action,
                                                                 &validation));
    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitActionPass>(action));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const auto plan = published_plan(manager, fn, 1, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    // Only the support predicate supplies support_failure; defensive
    // Unsupported nodes store their failure on the decision only.
    CHECK(!plan->support_failure.has_value());
    for (guest_ea ea : {ea_eh, ea_segment, ea_frame_reg,
                        ea_other_structural}) {
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, ea);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == LoweringKind::Unsupported);
            CHECK(decision->failure.has_value());
            if (decision->failure.has_value()) {
                CHECK(decision->failure->code == "gen.form_unsupported");
                CHECK(decision->failure->form == "function_emit");
                CHECK(!decision->failure->mnemonic.has_value());
                CHECK(decision->failure->pass ==
                      std::optional<std::string>(kPassP6HelperSelection));
            }
        }
    }
    const auto gaps = manager.ledger().known_gaps();
    CHECK(gaps.size() == 4);
    const auto expect_gap = [&](guest_ea ea, Owner owner,
                                const char* target) {
        const KnownGap* gap = gap_for_ea(gaps, ea);
        CHECK(gap != nullptr);
        if (gap != nullptr) {
            CHECK(gap->owner == owner);
            CHECK(gap->target_slice == target);
            CHECK(gap->reason == GapReason::ActionLoweringNotImplemented);
            CHECK(gap->fallback == GapFallback::Unsupported);
        }
    };
    expect_gap(ea_eh, Owner::Module06, "M5-EH");
    expect_gap(ea_segment, Owner::Module06, "M5-EH");
    expect_gap(ea_frame_reg, Owner::Module03, "M5/current-support");
    expect_gap(ea_other_structural, Owner::Module03, "M5/current-support");
    const BarrierSummary b5 =
        manager.ledger().summary(BarrierId::B5_ActionToOutput);
    CHECK(b5.known_gaps == 4);
    CHECK(b5.preserved == 1);
    CHECK(b5.unaccounted == 0);
}

void test_fs0_eh_support_mapping() {
    const guest_ea fn = 0x7010A000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kEhFs0, fn, &machine)) {
        return;
    }
    // The fixture is a complex EH function; P3 plan validation is deliberately
    // not part of this mapping test (P1 -> A1 -> P6 suffices for the support
    // gate). FrameStructure nodes therefore stay as defensive Unsupported
    // gaps; the assertions below focus on the EH/fs0/LEA support failures.
    const std::vector<EmitterSupportFailure> failures =
        age::engine::codegen::collect_emitter_support_failures(fn, machine);
    bool saw_fs0 = false;
    for (const EmitterSupportFailure& failure : failures) {
        if (failure.kind == EmitterSupportFailureKind::Fs0 &&
            failure.insn_ea == fn + 10) {
            saw_fs0 = true;
            CHECK(failure.diagnostic.form ==
                  std::optional<std::string>("function_emit"));
            CHECK(failure.diagnostic.reason.find("fs:[0]") !=
                  std::string::npos);
        }
    }
    CHECK(saw_fs0);
    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const auto plan = published_plan(manager, fn, run.action->revision, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    CHECK(plan->support_failure.has_value());
    if (plan->support_failure.has_value()) {
        CHECK(plan->support_failure->insn_ea == fn + 3);
        CHECK(plan->support_failure->form == "function_structure");
        CHECK(plan->support_failure->pass ==
              std::optional<std::string>(kPassP6HelperSelection));
    }
    const auto gaps = manager.ledger().known_gaps();
    const auto expect_gap = [&](guest_ea ea, Owner owner,
                                const char* target) {
        const KnownGap* gap = gap_for_ea(gaps, ea);
        CHECK(gap != nullptr);
        if (gap != nullptr) {
            CHECK(gap->owner == owner);
            CHECK(gap->target_slice == target);
            CHECK(gap->reason == GapReason::ActionLoweringNotImplemented);
            CHECK(gap->fallback == GapFallback::Unsupported);
            CHECK(gap->effect_proof.kind == EffectProofKind::UnsupportedProof);
        }
    };
    expect_gap(fn + 3, Owner::Module06, "M5-EH");   // EH prologue push
    expect_gap(fn + 10, Owner::Module06, "M5-EH");  // fs:[0] read (Fs0)
    expect_gap(fn + 21, Owner::Module03, "M5/current-support");
    expect_gap(fn + 32, Owner::Module03, "M5/current-support");  // LEA
    expect_gap(fn + 35, Owner::Module06, "M5-EH");               // fs:[0] write
}

void test_b5_preserved_terminal_real_manager() {
    const guest_ea fn = 0x70001000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kCaller, fn, &machine)) {
        return;
    }
    PlanBundle bundle = caller_bundle();
    PipelineInputs inputs = base_inputs(
        machine, plans_for(fn, std::make_shared<const PlanBundle>(bundle)),
        m1b_terminal());
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P4CallResolutionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P3PlanBindingPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.output == nullptr);
    if (!run.ok || run.action == nullptr) {
        return;
    }
    CHECK(run.action->version == ActionIrVersion::M1b);
    CHECK(age::engine::codegen::action::action_sources_unique(*run.action));
    // P4/P3 removed claimed arg/cleanup and FrameStructure nodes without
    // renumbering: NodeIds stay sparse and the plan decisions are keyed by the
    // surviving NodeIds.
    bool saw_sparse_node_ids = false;
    for (std::size_t i = 1; i < run.action->nodes.size(); ++i) {
        if (run.action->nodes[i].id.value !=
            run.action->nodes[i - 1].id.value + 1) {
            saw_sparse_node_ids = true;
        }
    }
    CHECK(saw_sparse_node_ids);
    const ActionNode* abi = node_at(*run.action, fn + 0x0B);
    CHECK(abi != nullptr && abi->kind == ActionKind::AbiCall);
    const auto plan = published_plan(manager, fn, run.action->revision, 0, 1, 0);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    CHECK(plan->decisions.size() == 4);
    const auto expect_direct = [&](guest_ea ea) {
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, ea);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == LoweringKind::Direct);
            CHECK(!decision->helper.has_value());
        }
    };
    expect_direct(fn + 3);
    expect_direct(fn + 6);
    expect_direct(fn + 0x0B);
    expect_direct(fn + 0x14);
    const BarrierSummary b5 =
        manager.ledger().summary(BarrierId::B5_ActionToOutput);
    CHECK(b5.status == age::engine::codegen::BarrierStatus::Computed);
    CHECK(b5.domain_mode == age::engine::codegen::BarrierDomainMode::Full);
    CHECK(b5.input_items == 4);
    CHECK(b5.preserved == 4);
    CHECK(b5.known_gaps == 0);
    CHECK(b5.explicit_drops == 0);
    CHECK(b5.unaccounted == 0);
    CHECK(b5.covered == 4);
    bool saw_abicall_terminal = false;
    for (const auto& entry :
         manager.ledger().entries(BarrierId::B5_ActionToOutput)) {
        CHECK(entry.disposition == CoverageDisposition::Preserved);
        CHECK(entry.terminal_legal);
        CHECK(!entry.forward_to.has_value());
        if (entry.item.source_ea == fn + 0x0B) {
            saw_abicall_terminal = true;
        }
    }
    CHECK(saw_abicall_terminal);
    const PassExecution* p6_exec = execution(run, kPassP6HelperSelection);
    CHECK(p6_exec != nullptr);
    if (p6_exec != nullptr) {
        CHECK(p6_exec->committed);
        CHECK(std::find(p6_exec->report.analysis_reads.begin(),
                        p6_exec->report.analysis_reads.end(),
                        AnalysisId::ActionEffectFacts) !=
              p6_exec->report.analysis_reads.end());
    }
}

void test_terminal_catalog_version_gates() {
    const guest_ea fn = 0x70106000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    const auto expect_p6_pipeline_failure =
        [&](std::shared_ptr<const P7TerminalSet> terminal,
            std::shared_ptr<const HelperCatalog> helpers, const char* code,
            std::size_t expected_analyses) {
            PipelineInputs inputs = base_inputs(
                machine, nullptr, std::move(terminal), std::move(helpers));
            PassManager manager(std::move(inputs));
            manager.add_pass(
                std::make_unique<
                    age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(
                std::make_unique<age::engine::codegen::P3PlanBindingPass>());
            manager.add_pass(
                std::make_unique<
                    age::engine::codegen::A1ActionAnalysesPass>());
            manager.add_pass(
                std::make_unique<
                    age::engine::codegen::P6HelperSelectionPass>());
            const PassManagerResult run = manager.run();
            CHECK(!run.ok);
            CHECK(contains_diag(run.diagnostics, code));
            CHECK(manager.ledger()
                      .entries(BarrierId::B5_ActionToOutput)
                      .empty());
            CHECK(manager.analyses().size() == expected_analyses);
        };
    // M1a terminal set v1 vs the P6 manifest's v2 -> pipeline gate fails before
    // any pass runs (no analyses, no B5 commit).
    expect_p6_pipeline_failure(m1a_terminal(), nullptr,
                               "pm.terminal_set_mismatch", 0);
    // Missing terminal set -> manifest terminal use fails closed at pipeline
    // validation (no analyses, no B5 commit).
    expect_p6_pipeline_failure(nullptr, nullptr,
                               "pm.terminal_set_missing", 0);
    // HelperCatalog version differs from the terminal set -> P6 fails closed
    // after A1 (which published four analyses) and before publishing/committing
    // its plan or B5 coverage.
    HelperCatalog bad_catalog = make_m1a_helper_catalog();
    bad_catalog.version = 2;
    expect_p6_pipeline_failure(
        m1b_terminal(),
        std::make_shared<const HelperCatalog>(bad_catalog),
        "p6.helper_catalog_mismatch", 4);
}

void test_action_lowering_plan_stamp_and_dependencies() {
    const guest_ea fn = 0x70107000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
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
    if (!run.ok || run.action == nullptr) {
        return;
    }
    const AnalysisIdentity identity{AnalysisId::ActionLoweringPlan,
                                    UnitId{UnitKind::Function, 0, fn}};
    CacheStamp published;
    CHECK(manager.analyses().find_entry_stamp(identity, &published));
    CHECK(published.policy == PolicyId::M1aDefault);
    int action_deps = 0;
    int machine_deps = 0;
    int helper_deps = 0;
    int policy_deps = 0;
    int terminal_deps = 0;
    for (const InputDependency& dep : published.deps) {
        action_deps += dep.kind == InputKind::Action ? 1 : 0;
        machine_deps += dep.kind == InputKind::Machine ? 1 : 0;
        helper_deps += dep.kind == InputKind::HelperCatalog ? 1 : 0;
        policy_deps += dep.kind == InputKind::Policy ? 1 : 0;
        terminal_deps += dep.kind == InputKind::TerminalSet ? 1 : 0;
    }
    CHECK(action_deps == 1);
    CHECK(machine_deps == 1);
    CHECK(helper_deps == 1);
    CHECK(policy_deps == 1);
    CHECK(terminal_deps == 0);
    CHECK(published.deps.size() == 4);
    // The same stamp hits (action revision after P1/P3 is 2).
    const auto hit = manager.analyses().get<ActionLoweringPlan>(
        identity, published);
    CHECK(hit != nullptr);
    // Any Action/Machine/HelperCatalog/Policy revision change misses.
    const auto miss_with = [&](const auto& mutate) {
        CacheStamp stamp = published;
        mutate(stamp);
        return manager.analyses().get<ActionLoweringPlan>(identity, stamp) ==
               nullptr;
    };
    CHECK(miss_with([](CacheStamp& stamp) {
        for (InputDependency& dep : stamp.deps) {
            if (dep.kind == InputKind::Action) {
                dep.revision += 1;
            }
        }
    }));
    CHECK(miss_with([](CacheStamp& stamp) {
        for (InputDependency& dep : stamp.deps) {
            if (dep.kind == InputKind::Machine) {
                dep.revision += 1;
            }
        }
    }));
    CHECK(miss_with([](CacheStamp& stamp) {
        for (InputDependency& dep : stamp.deps) {
            if (dep.kind == InputKind::HelperCatalog) {
                dep.revision += 1;
            }
        }
    }));
    CHECK(miss_with([](CacheStamp& stamp) {
        for (InputDependency& dep : stamp.deps) {
            if (dep.kind == InputKind::Policy) {
                dep.revision += 1;
            }
        }
    }));
    // A real P6 rerun with a changed Machine revision / HelperCatalog version /
    // Policy revision publishes a different plan stamp; the old stamp no longer
    // hits in the new store.
    const auto rerun_changed_stamp = [&](PipelineInputs changed_inputs,
                                         Revision machine_revision,
                                         CatalogVersion catalog_version,
                                         Revision policy_revision) {
        PassManager changed_manager(std::move(changed_inputs));
        changed_manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        changed_manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        changed_manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        changed_manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult changed_run = changed_manager.run();
        CHECK(changed_run.ok);
        if (!changed_run.ok || changed_run.action == nullptr) {
            return;
        }
        CHECK(changed_manager.analyses().get<ActionLoweringPlan>(
                  identity, published) == nullptr);
        const auto changed_plan = published_plan(
            changed_manager, fn, changed_run.action->revision, machine_revision,
            catalog_version, policy_revision);
        CHECK(changed_plan != nullptr);
        if (changed_plan != nullptr) {
            CHECK(changed_plan->terminal_set_version ==
                  kM1bTerminalSetVersion);
        }
    };
    {
        PipelineInputs inputs = base_inputs(machine, nullptr, m1b_terminal());
        inputs.machine_revision = 1;
        rerun_changed_stamp(std::move(inputs), 1, 1, 0);
    }
    {
        PipelineInputs inputs = base_inputs(machine, nullptr, m1b_terminal());
        PolicySnapshot changed_policy;
        changed_policy.revision = 1;
        inputs.policy =
            std::make_shared<const PolicySnapshot>(changed_policy);
        rerun_changed_stamp(std::move(inputs), 0, 1, 1);
    }
    {
        HelperCatalog changed_catalog = make_m1a_helper_catalog();
        changed_catalog.version = 2;
        P7TerminalSet changed_terminal = make_m1b_terminal_set();
        changed_terminal.helper_catalog_version = 2;
        PipelineInputs inputs = base_inputs(
            machine, nullptr,
            std::make_shared<const P7TerminalSet>(changed_terminal),
            std::make_shared<const HelperCatalog>(changed_catalog));
        rerun_changed_stamp(std::move(inputs), 0, 2, 0);
    }
    // P6 cannot run without the A1 analysis producer (reads_analysis gate).
    {
        PipelineInputs no_a1 = base_inputs(machine, nullptr, m1b_terminal());
        PassManager no_a1_manager(std::move(no_a1));
        no_a1_manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        no_a1_manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult failed = no_a1_manager.run();
        CHECK(!failed.ok);
        CHECK(contains_diag(failed.diagnostics,
                            "pipeline.reads_analysis_unavailable"));
        CHECK(no_a1_manager.ledger()
                  .entries(BarrierId::B5_ActionToOutput)
                  .empty());
    }
}

void test_helper_capability_missing() {
    const guest_ea fn = 0x70108000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    const auto run_with_catalog = [&](const HelperCatalog& catalog) {
        const guest_ea base = fn + 0x200;
        std::vector<ActionNode> nodes;
        nodes.push_back(make_load(base, MemoryKind::General, 32));
        nodes.push_back(make_return(base + 4));
        ActionProgram action = single_block_program(fn, std::move(nodes));
        PipelineInputs inputs = base_inputs(
            machine, nullptr, m1b_terminal(),
            std::make_shared<const HelperCatalog>(catalog));
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<CommitActionPass>(action));
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        if (!run.ok || run.action == nullptr) {
            return;
        }
        const auto plan =
            published_plan(manager, fn, 1, 0, catalog.version, 0);
        CHECK(plan != nullptr);
        if (plan == nullptr) {
            return;
        }
        const LoweringDecision* decision =
            decision_for_ea(*run.action, *plan, base);
        CHECK(decision != nullptr);
        if (decision != nullptr) {
            CHECK(decision->kind == LoweringKind::Unsupported);
            CHECK(decision->failure.has_value());
            if (decision->failure.has_value()) {
                CHECK(decision->failure->code == "gen.form_unsupported");
                CHECK(decision->failure->form == "function_emit");
                CHECK(decision->failure->pass ==
                      std::optional<std::string>(kPassP6HelperSelection));
            }
        }
        const LoweringDecision* ret =
            decision_for_ea(*run.action, *plan, base + 4);
        CHECK(ret != nullptr);
        if (ret != nullptr) {
            CHECK(ret->kind == LoweringKind::Direct);
        }
        const auto gaps = manager.ledger().known_gaps();
        CHECK(gaps.size() == 1);
        const KnownGap* gap = gap_for_ea(gaps, base);
        CHECK(gap != nullptr);
        if (gap != nullptr) {
            CHECK(gap->owner == Owner::Module03);
            CHECK(gap->target_slice == "M5/current-support");
            CHECK(gap->reason == GapReason::ActionLoweringNotImplemented);
        }
        CHECK(manager.ledger()
                  .summary(BarrierId::B5_ActionToOutput)
                  .known_gaps == 1);
        CHECK(manager.ledger()
                  .summary(BarrierId::B5_ActionToOutput)
                  .preserved == 1);
    };
    HelperCatalog not_implemented = make_m1a_helper_catalog();
    for (auto& capability : not_implemented.capabilities) {
        if (capability.id == HelperId::MemRd32) {
            capability.implemented = false;
        }
    }
    run_with_catalog(not_implemented);
    HelperCatalog non_linear = make_m1a_helper_catalog();
    for (auto& capability : non_linear.capabilities) {
        if (capability.id == HelperId::MemRd32) {
            capability.supports_linear_guest_address = false;
        }
    }
    run_with_catalog(non_linear);
    HelperCatalog wrong_width = make_m1a_helper_catalog();
    for (auto& capability : wrong_width.capabilities) {
        if (capability.id == HelperId::MemRd32) {
            capability.width_bits = 8;
        }
    }
    run_with_catalog(wrong_width);
}

void test_support_failure_missing_node_fails_closed() {
    const guest_ea fn = 0x70109000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSupportFailures, fn, &machine)) {
        return;
    }
    // A valid Action whose only node has no source EA among the Machine
    // support failures: P6 must fail closed with the old support diagnostic,
    // not fabricate a B5 gap or drop anything.
    ActionProgram action =
        single_block_program(fn, {make_return(fn + 0x900)});
    ActionProgramValidation validation;
    CHECK(age::engine::codegen::action::validate_action_program(action,
                                                                 &validation));
    PipelineInputs inputs =
        base_inputs(machine, nullptr, m1b_terminal());
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitActionPass>(action));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
    const PassManagerResult run = manager.run();
    CHECK(!run.ok);
    CHECK(contains_diag(run.diagnostics, "gen.form_unsupported"));
    bool saw_first = false;
    for (const PassDiagnostic& diagnostic : run.diagnostics) {
        if (diagnostic.code == "gen.form_unsupported") {
            saw_first = true;
            CHECK(diagnostic.form == "function_structure");
            CHECK(diagnostic.reason.find("body push") != std::string::npos);
            CHECK(diagnostic.insn_ea == fn + 3);
            CHECK(diagnostic.mnemonic == std::optional<std::string>("push"));
            CHECK(diagnostic.pass ==
                  std::optional<std::string>(kPassP6HelperSelection));
        }
    }
    CHECK(saw_first);
    CHECK(manager.ledger()
              .entries(BarrierId::B5_ActionToOutput)
              .empty());
    CHECK(manager.analyses().size() == 4);  // A1 only, no published plan
}

// ---------------------------------------------------------------------------
// M1b-1b P7 CppLowering / ActionLowerer / M12 binding builder tests.
// ---------------------------------------------------------------------------

GuestAbi p7_make_abi(const std::vector<u16>& stack_offs) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = static_cast<u16>(stack_offs.size());
    u16 index = 0;
    for (u16 off : stack_offs) {
        GuestParam param;
        param.index = index++;
        param.cls = age::engine::abi::AbiClass::I32;
        param.size = 4;
        param.is_this = false;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = off;
        param.loc.size = 4;
        abi.params.push_back(param);
    }
    abi.ret.kind = age::engine::abi::RetKind::I32;
    abi.ret.value_cls = age::engine::abi::AbiClass::I32;
    abi.ret.regs = age::engine::abi::RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = age::engine::abi::RegSet::of(Reg::EAX)
                     .with(Reg::ECX)
                     .with(Reg::EBX);
    return abi;
}

bool p7_lower_host(const GuestAbi& abi, HostSignature* host) {
    age::engine::abi::AbiLoweringError error;
    if (!age::engine::abi::lower_guest_abi(abi, HostAbiContract{}, host,
                                           &error)) {
        std::fprintf(stderr, "lower_guest_abi failed: %s %s\n",
                     error.code.c_str(), error.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

std::string p7_symbol(guest_ea fn) {
    return "age::engine::generated::lift_fn_1_" +
           age::engine::codegen::detail::format_ea(fn).substr(2);
}

FunctionLoweringBinding p7_binding_from_analysis(
    const GuestAbi& abi, const HostSignature& host,
    const FunctionAnalysis& analysis, const std::string& symbol,
    const std::vector<age::engine::codegen::out::CommentLine>& comments = {}) {
    FunctionLoweringBindingConfig config;
    config.symbol = symbol;
    config.function_name = symbol.substr(symbol.rfind("::") + 2);
    config.header_comments = comments;
    config.local_registers = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi),
    };
    for (const age::engine::codegen::SavedRestored& saved :
         analysis.facts.saved_restored) {
        switch (saved.reg) {
            case Reg::EBX:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Ebx));
                break;
            case Reg::ESI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Esi));
                break;
            case Reg::EDI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Edi));
                break;
            default:
                break;
        }
    }
    for (const age::engine::codegen::LocalSlotFact& local :
         analysis.facts.local_slots) {
        age::engine::codegen::LoweringLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    FunctionLoweringBinding binding;
    std::string error;
    CHECK(build_function_lowering_binding(abi, host, config, &binding,
                                          &error));
    return binding;
}

FunctionLoweringBinding p7_manual_binding(
    const GuestAbi& abi, const HostSignature& host, const std::string& symbol,
    std::vector<u8> local_registers, std::vector<u8> saved_slot_registers,
    std::vector<age::engine::codegen::LoweringLocalSlot> local_slots,
    LoweringReturnShape return_shape, u16 abi_ret_imm_bytes) {
    FunctionLoweringBindingConfig config;
    config.symbol = symbol;
    config.function_name = symbol.substr(symbol.rfind("::") + 2);
    config.local_registers = std::move(local_registers);
    config.saved_slot_registers = std::move(saved_slot_registers);
    config.local_slots = std::move(local_slots);
    FunctionLoweringBinding binding;
    std::string error;
    CHECK(build_function_lowering_binding(abi, host, config, &binding,
                                          &error));
    // Direct-lowerer fixtures may intentionally override the ABI-derived
    // return shape/ret-imm to exercise defensive paths.
    binding.return_shape = return_shape;
    binding.abi_ret_imm_bytes = abi_ret_imm_bytes;
    return binding;
}

ActionLoweringFlags p7_flags(guest_ea fn, const ActionProgram& action,
                             FlagsMask live, FlagsMask materialized) {
    ActionLoweringFlags flags;
    flags.function_ea = fn;
    flags.tracked = age::engine::codegen::kLegacyFlagsLoweringMask;
    flags.materialized = materialized;
    for (const ActionNode& node : action.nodes) {
        if (!node.sources.empty()) {
            flags.live_after_by_ea[node.sources.front().ea] = live;
        }
    }
    return flags;
}

LoweringDecision p7_direct_decision(NodeId id) {
    LoweringDecision decision;
    decision.node = id;
    decision.kind = LoweringKind::Direct;
    return decision;
}

ActionLoweringPlan p7_plan_direct(const ActionProgram& action) {
    ActionLoweringPlan plan;
    plan.action_revision = action.revision;
    plan.terminal_set_version = kM1bTerminalSetVersion;
    plan.helper_catalog_version = 1;
    for (const ActionNode& node : action.nodes) {
        plan.decisions.push_back(p7_direct_decision(node.id));
    }
    return plan;
}

bool p7_lower(const ActionProgram& action,
              const ActionLoweringFlags& flags,
              const ActionLoweringPlan& plan,
              const FunctionLoweringBinding& binding,
              age::engine::codegen::out::Function* out,
              LoweringError* error) {
    ActionLowerer lowerer;
    return lowerer.lower(action, flags, plan, binding, make_m1b_terminal_set(),
                         out, error);
}

bool p7_contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

// Reused synthetic byte fixtures (same shapes as the old emitter pattern
// probe; pure, no asset input).
const Bytes kP7FofBody = {
    0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x45u, 0x08u, 0x8Bu, 0x4Du, 0x0Cu,
    0x39u, 0xC8u, 0x70u, 0x02u, 0x5Du, 0xC3u, 0xB8u, 0x01u, 0x00u,
    0x00u, 0x00u, 0x5Du, 0xC3u,
};
const Bytes kP7ByteLocalBody = {
    0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x45u, 0x08u, 0x8Bu, 0x4Du, 0x0Cu,
    0x89u, 0xC3u, 0x89u, 0x5Du, 0xFCu, 0x88u, 0x5Du, 0xFCu, 0x88u,
    0x7Du, 0xFCu, 0x5Du, 0xC3u,
};
const Bytes kP7GeneralRd32Body = {
    0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x4Du, 0x08u, 0x8Bu, 0x01u, 0x5Du, 0xC3u,
};
const Bytes kP7GeneralRd8Body = {
    0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x4Du, 0x08u, 0x8Au, 0x01u, 0x5Du, 0xC3u,
};
const Bytes kP7GeneralStoreBody = {
    0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x4Du, 0x08u, 0xB8u, 0x78u, 0x56u,
    0x34u, 0x12u, 0x89u, 0x01u, 0x5Du, 0xC3u,
};
const Bytes kP7CalleeSavedBody = {
    0x55u, 0x8Bu, 0xECu, 0x53u, 0x5Bu, 0x5Du, 0xC3u,
};
const Bytes kP7CmpSbbBody = {
    0x55u, 0x8Bu, 0xECu, 0x39u, 0xC8u, 0x19u, 0xC0u, 0x5Du, 0xC3u,
};
const Bytes kP7SarBody = {
    0x55u, 0x8Bu, 0xECu, 0xC1u, 0xF8u, 0x03u, 0x5Du, 0xC3u,
};
const Bytes kP7IncBody = {
    0x55u, 0x8Bu, 0xECu, 0x40u, 0x5Du, 0xC3u,
};
const Bytes kP7Cmp8Body = {
    0x55u, 0x8Bu, 0xECu, 0x3Au, 0xC1u, 0x74u, 0x02u, 0x5Du,
    0xC3u, 0xB8u, 0x01u, 0x00u, 0x00u, 0x00u, 0x5Du, 0xC3u,
};
const Bytes kP7Test8Body = {
    0x55u, 0x8Bu, 0xECu, 0x84u, 0xC8u, 0x74u, 0x02u, 0x5Du,
    0xC3u, 0xB8u, 0x01u, 0x00u, 0x00u, 0x00u, 0x5Du, 0xC3u,
};

const char* kP7ExpectedFof =
    R"AGE03(// pattern fixture: f_of nested mask (cmp/jo)
u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    bool f_of = false;
L_70001000:
{
        r_eax = a0;
        r_ecx = a1;
        const u32 t0 = (r_eax - r_ecx);
        f_of = ((((r_eax ^ r_ecx) & (r_eax ^ t0)) & 0x80000000u) != 0u);
        if (f_of) goto L_7000100f;
}
L_7000100d:
{
        return r_eax;
}
L_7000100f:
{
        r_eax = 0x00000001u;
        return r_eax;
}
})AGE03";
const char* kP7ExpectedByteLocal =
    R"AGE03(// pattern fixture: 8-bit reads/local writes
u32 lift_fn_1_70002000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    u32 local_m4 = 0u;
L_70002000:
{
        r_eax = a0;
        r_ecx = a1;
        r_ebx = r_eax;
        local_m4 = r_ebx;
        local_m4 = (local_m4 & 0xffffff00u) | (static_cast<u32>((r_ebx & 0xffu)) & 0xffu);
        local_m4 = (local_m4 & 0xffffff00u) | (static_cast<u32>(((r_ebx >> 8) & 0xffu)) & 0xffu);
        return r_eax;
}
})AGE03";
const char* kP7ExpectedGeneralRd32 =
    R"AGE03(// pattern fixture: general memory read (rd32)
u32 lift_fn_1_70003000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70003000:
{
        r_ecx = a0;
        r_eax = age::engine::mem::rd32(base, r_ecx);
        return r_eax;
}
})AGE03";
const char* kP7ExpectedSimple =
    R"AGE03(u32 lift_fn_1_70008000(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70008000:
{
        r_eax = r_ecx;
        return r_eax;
}
})AGE03";
const char* kP7ExpectedCaller =
    R"AGE03(u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70001000:
{
        r_eax = a0;
        r_ecx = a1;
        r_eax = age::engine::generated::lift_fn_1_70002000(base, r_eax, r_ecx);
        return r_eax;
}
})AGE03";
const char* kP7ExpectedGeneralStore =
    R"AGE03(u32 lift_fn_1_70009000(std::uint8_t* base, u32 a0) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70009000:
{
        r_ecx = a0;
        r_eax = 0x12345678u;
        age::engine::mem::wr32(base, r_ecx, r_eax);
        return r_eax;
}
})AGE03";
const char* kP7ExpectedCalleeSaved =
    R"AGE03(u32 lift_fn_1_70009100(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    u32 saved_ebx = 0u;
L_70009100:
{
        saved_ebx = r_ebx;
        r_ebx = saved_ebx;
        return r_eax;
}
})AGE03";
const char* kP7ExpectedCmpSbb =
    R"AGE03(u32 lift_fn_1_70009200(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    bool f_cf = false;
L_70009200:
{
        f_cf = (r_eax < r_ecx);
        const u32 t0 = (0u - (f_cf ? 1u : 0u));
        r_eax = t0;
        return r_eax;
}
})AGE03";
const char* kP7ExpectedSar =
    R"AGE03(u32 lift_fn_1_70009300(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70009300:
{
        r_eax = (((r_eax >> 31) != 0u) ? ((r_eax >> 3) | (0xffffffffu << 29)) : (r_eax >> 3));
        return r_eax;
}
})AGE03";
const char* kP7ExpectedInc =
    R"AGE03(u32 lift_fn_1_70009400(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70009400:
{
        r_eax = (r_eax + 1u);
        return r_eax;
}
})AGE03";
const char* kP7ExpectedCmp8Je =
    R"AGE03(u32 lift_fn_1_70009500(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    bool f_zf = false;
L_70009500:
{
        const u32 t0 = (((r_eax & 0xffu) - ((r_ecx & 0xffu) & 0xffu)) & 0xffu);
        f_zf = (t0 == 0u);
        if (f_zf) goto L_70009509;
}
L_70009507:
{
        return r_eax;
}
L_70009509:
{
        r_eax = 0x00000001u;
        return r_eax;
}
})AGE03";
const char* kP7ExpectedTest8Jz =
    R"AGE03(u32 lift_fn_1_70009600(std::uint8_t* base) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
    bool f_zf = false;
L_70009600:
{
        const u32 t0 = (((r_eax & 0xffu) & ((r_ecx & 0xffu) & 0xffu)) & 0xffu);
        f_zf = (t0 == 0u);
        if (f_zf) goto L_70009609;
}
L_70009607:
{
        return r_eax;
}
L_70009609:
{
        r_eax = 0x00000001u;
        return r_eax;
}
})AGE03";
const char* kP7ExpectedGeneralRd8 =
    R"AGE03(// pattern fixture: general memory read (rd8)
u32 lift_fn_1_70004000(std::uint8_t* base, u32 a0, u32 a1) {
    u32 r_eax = 0u;
    u32 r_ecx = 0u;
    u32 r_edx = 0u;
    u32 r_ebx = 0u;
    u32 r_esi = 0u;
    u32 r_edi = 0u;
L_70004000:
{
        r_ecx = a0;
        const u32 t0 = static_cast<u32>(age::engine::mem::rd8(base, r_ecx));
        r_eax = (r_eax & 0xffffff00u) | (static_cast<u32>(t0) & 0xffu);
        return r_eax;
}
})AGE03";

void test_p7_manifest() {
    const PassManifest manifest = p7_cpp_lowering_manifest();
    CHECK(manifest.id == kPassP7CppLowering);
    CHECK(manifest.id == "P7.CppLowering");
    CHECK(manifest.kind == PassKind::Lower);
    CHECK(manifest.scope == age::engine::codegen::Scope::Function);
    CHECK(manifest.barrier == BarrierId::None);
    CHECK(manifest.coverage.barrier == BarrierId::None);
    CHECK(manifest.coverage.input_domains.empty());
    CHECK(manifest.coverage.terminal_legal.empty());
    CHECK(!manifest.coverage.terminal_set_version.has_value());
    CHECK(manifest.reads_ir == std::vector<IrKind>{IrKind::Action});
    CHECK(std::find(manifest.reads_ir.begin(), manifest.reads_ir.end(),
                    IrKind::Machine) == manifest.reads_ir.end());
    CHECK(manifest.writes_ir.empty());
    CHECK((manifest.reads_analysis ==
           std::vector<AnalysisId>{AnalysisId::ActionLoweringFlags,
                                   AnalysisId::ActionLoweringPlan}));
    CHECK(manifest.produces_analysis.empty());
    CHECK(manifest.rule_order.empty());
    CHECK(manifest.owner == Owner::Module03);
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
    CHECK(saw_helpers);
    CHECK(saw_terminal);
    CHECK(saw_policy);
    CHECK(saw_binding);
    CHECK(manifest.requirements.size() == 4);
}

void test_p7_synthetic_emitter_comparison() {
    struct Case {
        const char* name;
        guest_ea ea;
        const Bytes* code;
        std::vector<u16> stack_offs;
        bool with_call;
        const char* header;
        const char* expected_definition;
    };
    const std::vector<Case> cases = {
        {"simple", 0x70008000u, &kSimple, {}, false, nullptr,
         kP7ExpectedSimple},
        {"caller", 0x70001000u, &kCaller, {0, 4}, true, nullptr,
         kP7ExpectedCaller},
        {"fof", 0x70001000u, &kP7FofBody, {0, 4}, false,
         "pattern fixture: f_of nested mask (cmp/jo)", kP7ExpectedFof},
        {"byteLocal", 0x70002000u, &kP7ByteLocalBody, {0, 4}, false,
         "pattern fixture: 8-bit reads/local writes",
         kP7ExpectedByteLocal},
        {"rd32", 0x70003000u, &kP7GeneralRd32Body, {0, 4}, false,
         "pattern fixture: general memory read (rd32)",
         kP7ExpectedGeneralRd32},
        {"rd8", 0x70004000u, &kP7GeneralRd8Body, {0, 4}, false,
         "pattern fixture: general memory read (rd8)",
         kP7ExpectedGeneralRd8},
        {"general_store", 0x70009000u, &kP7GeneralStoreBody, {0}, false,
         nullptr, kP7ExpectedGeneralStore},
        {"callee_saved", 0x70009100u, &kP7CalleeSavedBody, {}, false, nullptr,
         kP7ExpectedCalleeSaved},
        {"cmp_sbb", 0x70009200u, &kP7CmpSbbBody, {}, false, nullptr,
         kP7ExpectedCmpSbb},
        {"sar", 0x70009300u, &kP7SarBody, {}, false, nullptr, kP7ExpectedSar},
        {"inc", 0x70009400u, &kP7IncBody, {}, false, nullptr, kP7ExpectedInc},
        {"cmp8_je", 0x70009500u, &kP7Cmp8Body, {}, false, nullptr,
         kP7ExpectedCmp8Je},
        {"test8_jz", 0x70009600u, &kP7Test8Body, {}, false, nullptr,
         kP7ExpectedTest8Jz},
    };
    for (const Case& item : cases) {
        FunctionAnalysis machine;
        if (!analyze_bytes(*item.code, item.ea, &machine)) {
            continue;
        }
        const GuestAbi abi = p7_make_abi(item.stack_offs);
        HostSignature host;
        if (!p7_lower_host(abi, &host)) {
            continue;
        }
        const std::string symbol = p7_symbol(item.ea);
        std::vector<age::engine::codegen::out::CommentLine> comments;
        if (item.header != nullptr) {
            age::engine::codegen::out::CommentLine line;
            line.body = item.header;
            comments.push_back(line);
        }
        const FunctionLoweringBinding binding = p7_binding_from_analysis(
            abi, host, machine, symbol, comments);
        const PlanBundle bundle = item.with_call ? caller_bundle() : PlanBundle{};

        PipelineInputs inputs = base_inputs(
            machine,
            plans_for(item.ea, std::make_shared<const PlanBundle>(bundle)),
            m1b_terminal());
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P4CallResolutionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        manager.add_pass(std::make_unique<P7CppLoweringPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        if (!run.ok) {
            for (const PassDiagnostic& diagnostic : run.diagnostics) {
                std::fprintf(stderr, "p7 compare %s diag %s (%s): %s\n",
                             item.name, diagnostic.code.c_str(),
                             diagnostic.form.c_str(),
                             diagnostic.reason.c_str());
            }
            continue;
        }
        CHECK(run.output != nullptr);
        if (run.output == nullptr) {
            continue;
        }
        age::engine::codegen::out::RenderedFunction rendered;
        age::engine::codegen::out::WriterError writer_error;
        CHECK(age::engine::codegen::out::write_function(*run.output, &rendered,
                                                        &writer_error));
        CHECK(rendered.symbol == symbol);
        CHECK(!rendered.declaration.empty());
        CHECK(!rendered.definition.empty());
        if (item.expected_definition != nullptr) {
            CHECK(rendered.definition == item.expected_definition);
        }
        const PassExecution* p7_exec = execution(run, kPassP7CppLowering);
        CHECK(p7_exec != nullptr);
        if (p7_exec != nullptr) {
            CHECK(p7_exec->committed);
            CHECK(p7_exec->report.ok);
            CHECK((p7_exec->report.analysis_reads ==
                   std::vector<AnalysisId>{AnalysisId::ActionLoweringPlan,
                                           AnalysisId::ActionLoweringFlags}));
        }
    }
}

void test_p7_direct_lowerer_basic() {
    const guest_ea fn = 0x7ff00000u;
    const GuestAbi abi = p7_make_abi({});
    HostSignature host;
    if (!p7_lower_host(abi, &host)) {
        return;
    }
    const std::string symbol = p7_symbol(fn);
    FunctionLoweringBinding binding = p7_manual_binding(
        abi, host, symbol, {0, 1, 3}, {3}, {{-4, 32}},
        LoweringReturnShape::I32, 0);

    std::vector<ActionNode> nodes;
    ActionNode assign = make_assign(fn + 4);
    {
        auto& payload = std::get<AssignPayload>(assign.payload);
        payload.source_is_imm = true;
        payload.imm = 0x12345678u;
        payload.src_width_bits = 32;
    }
    nodes.push_back(assign);
    ActionNode assign8 = make_assign(fn + 8);
    {
        auto& payload = std::get<AssignPayload>(assign8.payload);
        payload.dst = Gpr32::Eax;
        payload.dst_width_bits = 8;
        payload.dst_byte_offset = 0;
        payload.source_is_imm = true;
        payload.imm = 0x7fu;
        payload.src_width_bits = 8;
        payload.src_byte_offset = 0;
    }
    nodes.push_back(assign8);
    ActionNode assign_hi = make_assign(fn + 12);
    {
        auto& payload = std::get<AssignPayload>(assign_hi.payload);
        payload.dst = Gpr32::Ebx;
        payload.dst_width_bits = 8;
        payload.dst_byte_offset = 1;
        payload.source_is_imm = false;
        payload.src = Gpr32::Ecx;
        payload.src_width_bits = 8;
        payload.src_byte_offset = 0;
    }
    nodes.push_back(assign_hi);
    nodes.push_back(make_callee(fn + 16, true));
    nodes.push_back(make_callee(fn + 20, false));
    nodes.push_back(make_intop(fn + 24, IntOpKind::Add, true,
                               make_value_gpr(Gpr32::Ecx, 32)));
    nodes.push_back(make_return(fn + 28));
    ActionProgram action = single_block_program(fn, std::move(nodes));
    action.revision = 7;
    ActionProgramValidation validation;
    CHECK(action::validate_action_program(action, &validation));
    ActionLoweringFlags flags =
        p7_flags(fn, action, 0,
                 age::engine::codegen::kLegacyFlagsLoweringMask);
    flags.live_after_by_ea[fn + 24] =
        age::engine::codegen::kLegacyFlagsLoweringMask;
    const ActionLoweringPlan plan = p7_plan_direct(action);
    age::engine::codegen::out::Function function;
    LoweringError error;
    CHECK(p7_lower(action, flags, plan, binding, &function, &error));
    age::engine::codegen::out::RenderedFunction rendered;
    age::engine::codegen::out::WriterError writer_error;
    CHECK(age::engine::codegen::out::write_function(function, &rendered,
                                                    &writer_error));
    CHECK(p7_contains(rendered.definition, "u32 local_m4 = 0u;"));
    CHECK(p7_contains(rendered.definition, "u32 saved_ebx = 0u;"));
    CHECK(p7_contains(rendered.definition, "bool f_cf = false;"));
    CHECK(p7_contains(rendered.definition, "bool f_zf = false;"));
    CHECK(p7_contains(rendered.definition, "bool f_sf = false;"));
    CHECK(p7_contains(rendered.definition, "bool f_of = false;"));
    CHECK(p7_contains(rendered.definition, "r_eax = 0x12345678u;"));
    CHECK(p7_contains(rendered.definition, "r_eax = (r_eax & 0xffffff00u)"));
    CHECK(p7_contains(rendered.definition, "r_ebx = (r_ebx & 0xffff00ffu)"));
    CHECK(p7_contains(rendered.definition, "saved_ebx = r_ebx;"));
    CHECK(p7_contains(rendered.definition, "r_ebx = saved_ebx;"));
    CHECK(p7_contains(rendered.definition,
                      "const u32 t0 = (r_eax + r_ecx);"));
    CHECK(p7_contains(rendered.definition, "return r_eax;"));

    // Return I64 shape keeps the old edx:eax expression.
    FunctionLoweringBinding i64_binding = p7_manual_binding(
        abi, host, symbol, {0, 1, 3}, {}, {}, LoweringReturnShape::I64, 0);
    ActionProgram i64_action =
        single_block_program(fn, {make_return(fn + 40)});
    const auto i64_plan = p7_plan_direct(i64_action);
    const auto i64_flags = p7_flags(fn, i64_action, 0, 0);
    age::engine::codegen::out::Function i64_fn;
    LoweringError i64_error;
    CHECK(p7_lower(i64_action, i64_flags, i64_plan, i64_binding, &i64_fn,
                   &i64_error));
    age::engine::codegen::out::RenderedFunction i64_rendered;
    CHECK(age::engine::codegen::out::write_function(i64_fn, &i64_rendered,
                                                    &writer_error));
    CHECK(p7_contains(i64_rendered.definition, "static_cast<u64>(r_edx)"));
    CHECK(p7_contains(i64_rendered.definition, "static_cast<u64>(r_eax)"));
}

void test_p7_direct_sparse_branch_jump() {
    const guest_ea fn = 0x7ff01000u;
    const guest_ea ea_branch = fn + 4;
    const guest_ea ea_jump = fn + 0x10;
    const guest_ea ea_ret = fn + 0x20;
    const GuestAbi abi = p7_make_abi({});
    HostSignature host;
    if (!p7_lower_host(abi, &host)) {
        return;
    }
    FunctionLoweringBinding binding = p7_manual_binding(
        abi, host, p7_symbol(fn), {0, 1}, {}, {}, LoweringReturnShape::I32,
        0);

    ActionProgram action;
    action.function_ea = fn;
    action.version = ActionIrVersion::M1a;
    action.revision = 3;
    action.entry = action::BlockId{0};
    action.blocks.resize(3);
    action.blocks[0].label_ea = fn;
    action.blocks[0].successors = {action::BlockId{1}};
    action.blocks[1].label_ea = ea_jump;
    action.blocks[1].successors = {action::BlockId{2}};
    action.blocks[2].label_ea = ea_ret;
    ActionNode compare =
        make_compare(fn, 32, make_value_gpr(Gpr32::Ecx, 32));
    compare.id = NodeId{2};
    ActionNode branch = base_node(ActionKind::Branch, ea_branch);
    {
        BranchPayload payload;
        payload.cond = Cond::E;
        payload.flags_read = age::engine::codegen::kFlagZf;
        payload.target = action::BlockId{1};
        branch.payload = payload;
    }
    branch.id = NodeId{5};
    ActionNode jump = base_node(ActionKind::Jump, ea_jump);
    {
        JumpPayload payload;
        payload.target = action::BlockId{2};
        jump.payload = payload;
    }
    jump.id = NodeId{9};
    ActionNode ret = make_return(ea_ret);
    ret.id = NodeId{12};
    action.blocks[0].nodes = {NodeId{2}, NodeId{5}};
    action.blocks[1].nodes = {NodeId{9}};
    action.blocks[2].nodes = {NodeId{12}};
    action.nodes = {compare, branch, jump, ret};
    ActionProgramValidation validation;
    CHECK(action::validate_action_program(action, &validation));
    ActionLoweringFlags flags = p7_flags(fn, action, 0, kFlagZf);
    flags.live_after_by_ea[fn] = kFlagZf;
    const ActionLoweringPlan plan = p7_plan_direct(action);
    age::engine::codegen::out::Function function;
    LoweringError error;
    CHECK(p7_lower(action, flags, plan, binding, &function, &error));
    age::engine::codegen::out::RenderedFunction rendered;
    age::engine::codegen::out::WriterError writer_error;
    CHECK(age::engine::codegen::out::write_function(function, &rendered,
                                                    &writer_error));
    CHECK(p7_contains(rendered.definition, "bool f_zf = false;"));
    CHECK(p7_contains(rendered.definition, "f_zf = (r_eax == r_ecx);"));
    CHECK(p7_contains(rendered.definition,
                      "if (f_zf) goto " +
                          std::string("L_") +
                          age::engine::codegen::detail::format_ea(ea_jump)
                              .substr(2) +
                          ";"));
    CHECK(p7_contains(rendered.definition,
                      "goto " + std::string("L_") +
                          age::engine::codegen::detail::format_ea(ea_ret)
                              .substr(2) +
                          ";"));
}

void test_p7_direct_abicall() {
    const guest_ea fn = 0x7ff02000u;
    const GuestAbi abi = p7_make_abi({});
    HostSignature host;
    if (!p7_lower_host(abi, &host)) {
        return;
    }
    const std::string symbol = p7_symbol(fn);
    FunctionLoweringBinding binding = p7_manual_binding(
        abi, host, symbol, {0, 1}, {}, {}, LoweringReturnShape::I32, 0);
    ActionNode call = make_abicall(fn + 4, fn + 0x100);
    call.id = NodeId{1};
    auto& payload = std::get<AbiCallPayload>(call.payload);
    payload.call_ea = fn + 4;
    payload.host_symbol = p7_symbol(fn + 0x100);
    payload.has_cleanup = true;
    payload.cleanup_bytes = 8;
    payload.cleanup_ea = fn + 9;
    payload.args.clear();
    {
        action::AbiCallArg arg;
        arg.kind = action::AbiCallArgKind::Reg;
        arg.gpr = Gpr32::Ecx;
        arg.width_bits = 32;
        arg.push_ea = 0;
        payload.args.push_back(arg);
    }
    {
        action::AbiCallArg arg;
        arg.kind = action::AbiCallArgKind::Gpr;
        arg.gpr = Gpr32::Eax;
        arg.width_bits = 32;
        arg.push_ea = fn + 1;
        payload.args.push_back(arg);
    }
    {
        action::AbiCallArg arg;
        arg.kind = action::AbiCallArgKind::Imm32;
        arg.gpr = Gpr32::Eax;
        arg.width_bits = 32;
        arg.imm = 0xcafebabeu;
        arg.push_ea = fn + 2;
        payload.args.push_back(arg);
    }
    ActionProgram action = single_block_program(
        fn, {call, make_return(fn + 16)});
    ActionProgramValidation validation;
    CHECK(action::validate_action_program(action, &validation));
    const ActionLoweringFlags flags = p7_flags(fn, action, 0, 0);
    const ActionLoweringPlan plan = p7_plan_direct(action);
    age::engine::codegen::out::Function function;
    LoweringError error;
    CHECK(p7_lower(action, flags, plan, binding, &function, &error));
    age::engine::codegen::out::RenderedFunction rendered;
    age::engine::codegen::out::WriterError writer_error;
    CHECK(age::engine::codegen::out::write_function(function, &rendered,
                                                    &writer_error));
    const std::string expected_call =
        "r_eax = " + p7_symbol(fn + 0x100) +
        "(base, r_ecx, r_eax, 0xcafebabeu);";
    CHECK(p7_contains(rendered.definition, expected_call));
    // Cleanup metadata produces no statement (the host has no guest stack).
    CHECK(!p7_contains(rendered.definition, "add esp"));
    CHECK(!p7_contains(rendered.definition, "cleanup"));

    // Old emit_call error surface: malformed symbol, missing EAX, missing arg
    // register.
    {
        ActionNode bad = call;
        std::get<AbiCallPayload>(bad.payload).host_symbol =
            "lift_fn_1_7ff02100";
        ActionProgram action_bad =
            single_block_program(fn, {bad, make_return(fn + 16)});
        const auto flags_bad = p7_flags(fn, action_bad, 0, 0);
        const auto plan_bad = p7_plan_direct(action_bad);
        age::engine::codegen::out::Function out_bad;
        LoweringError error_bad;
        CHECK(!p7_lower(action_bad, flags_bad, plan_bad, binding, &out_bad,
                        &error_bad));
        CHECK(error_bad.kind == LoweringErrorKind::kCallPlanMissing);
    }
    {
        FunctionLoweringBinding no_eax = p7_manual_binding(
            abi, host, symbol, {1, 3}, {}, {}, LoweringReturnShape::I32, 0);
        ActionProgram action_bad =
            single_block_program(fn, {call, make_return(fn + 16)});
        const auto flags_bad = p7_flags(fn, action_bad, 0, 0);
        const auto plan_bad = p7_plan_direct(action_bad);
        age::engine::codegen::out::Function out_bad;
        LoweringError error_bad;
        CHECK(!p7_lower(action_bad, flags_bad, plan_bad, no_eax, &out_bad,
                        &error_bad));
        CHECK(error_bad.kind ==
              LoweringErrorKind::kCallReturnRegisterMissing);
    }
    {
        FunctionLoweringBinding no_ecx = p7_manual_binding(
            abi, host, symbol, {0, 3}, {}, {}, LoweringReturnShape::I32, 0);
        ActionProgram action_bad =
            single_block_program(fn, {call, make_return(fn + 16)});
        const auto flags_bad = p7_flags(fn, action_bad, 0, 0);
        const auto plan_bad = p7_plan_direct(action_bad);
        age::engine::codegen::out::Function out_bad;
        LoweringError error_bad;
        CHECK(!p7_lower(action_bad, flags_bad, plan_bad, no_ecx, &out_bad,
                        &error_bad));
        CHECK(error_bad.kind == LoweringErrorKind::kCallArgUnsupported);
    }
}

LoweringError p7_run_lower_error(const ActionProgram& action,
                                 const ActionLoweringFlags& flags,
                                 const ActionLoweringPlan& plan,
                                 const FunctionLoweringBinding& binding,
                                 bool* ok) {
    age::engine::codegen::out::Function out;
    LoweringError error;
    *ok = p7_lower(action, flags, plan, binding, &out, &error);
    return error;
}

void test_p7_direct_lowerer_failures() {
    const guest_ea fn = 0x7ff03000u;
    const GuestAbi abi = p7_make_abi({});
    HostSignature host;
    if (!p7_lower_host(abi, &host)) {
        return;
    }
    const std::string symbol = p7_symbol(fn);
    const FunctionLoweringBinding base = p7_manual_binding(
        abi, host, symbol, {0, 1}, {}, {{-4, 32}},
        LoweringReturnShape::I32, 0);
    const FunctionLoweringBinding no_saved = p7_manual_binding(
        abi, host, symbol, {0, 1}, {}, {{-4, 32}},
        LoweringReturnShape::I32, 0);
    const FunctionLoweringBinding no_local = p7_manual_binding(
        abi, host, symbol, {0, 1}, {}, {}, LoweringReturnShape::I32, 0);

    // H2 ret imm mismatch carries the old ret/abi fields.
    {
        ActionNode ret = make_return(fn + 4);
        std::get<ReturnPayload>(ret.payload).ret_imm_bytes = 4;
        ActionProgram action = single_block_program(fn, {ret});
        const auto flags = p7_flags(fn, action, 0, 0);
        const auto plan = p7_plan_direct(action);
        bool ok = true;
        const LoweringError error =
            p7_run_lower_error(action, flags, plan, base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kRetImmMismatch);
        CHECK(error.insn_ea == fn + 4);
        CHECK(error.ret_imm == 4u);
        CHECK(error.abi_ret_imm == 0u);
    }
    // Return shape Unsupported.
    {
        const FunctionLoweringBinding unsupported = p7_manual_binding(
            abi, host, symbol, {0, 1}, {}, {}, LoweringReturnShape::Unsupported,
            0);
        ActionProgram action =
            single_block_program(fn, {make_return(fn + 4)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action),
            unsupported, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kReturnKindUnsupported);
    }
    // Callee-saved without a configured slot.
    {
        ActionProgram action =
            single_block_program(fn, {make_callee(fn + 4, true)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action),
            no_saved, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kCalleeSavedSaveUnsupported);
    }
    {
        ActionProgram action =
            single_block_program(fn, {make_callee(fn + 4, false)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action),
            no_saved, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kCalleeSavedRestoreUnsupported);
    }
    // StackArg with no matching ABI stack parameter (old kStackArgUnmapped).
    {
        ActionProgram action =
            single_block_program(fn, {make_load(fn + 4, MemoryKind::StackArg,
                                                32)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kStackArgUnmapped);
        CHECK(error.stack_disp == 8u);
        CHECK(error.insn_ea == fn + 4);
    }
    // param_for_disp matched but the host signature position is missing: old
    // internal emitter error (param_expr), no fabricated mapping.
    {
        FunctionLoweringBinding mapped_false = base;
        age::engine::codegen::StackArgBinding entry;
        entry.stack_disp = 8;
        entry.host_param_index = 0;
        entry.mapped = false;
        mapped_false.stack_args.push_back(entry);
        ActionProgram action =
            single_block_program(fn, {make_load(fn + 4, MemoryKind::StackArg,
                                                32)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action),
            mapped_false, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kInternalWriterFailure);
        CHECK(error.insn_ea == 0u);
    }
    // Stack local load with no configured local slot (old kMovSourceUnsupported).
    {
        ActionProgram action = single_block_program(
            fn, {make_load(fn + 4, MemoryKind::StackLocal, 32)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action),
            no_local, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kMovSourceUnsupported);
        CHECK(error.insn_ea == fn + 4);
    }
    // Compare with a non-value source (Flags) is a defensive old error.
    {
        ActionNode cmp = make_compare(fn + 4, 32, make_value_imm(1, 32));
        auto& payload = std::get<ComparePayload>(cmp.payload);
        payload.rhs.kind = ValueKind::Flags;
        payload.rhs.flags = kFlagZf;
        payload.rhs.width_bits = 32;
        ActionProgram action = single_block_program(fn, {cmp});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kOperandNotValueSource);
    }
    // Unsupported Jcc condition (P/Np are outside the old condition table).
    {
        ActionNode branch = base_node(ActionKind::Branch, fn + 4);
        BranchPayload payload;
        payload.cond = Cond::P;
        payload.target = action::BlockId{0};
        branch.payload = payload;
        ActionProgram action = single_block_program(fn, {branch});
        action.blocks[0].successors = {action::BlockId{0}};
        ActionProgramValidation validation;
        CHECK(action::validate_action_program(action, &validation));
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kJccConditionUnsupported);
    }
    // Direct Nop/Opaque decisions are plan-contract violations: fail closed
    // with the old generic emitter error, never silently drop.
    {
        ActionProgram action =
            single_block_program(fn, {make_nop(fn + 4)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kUnknownOp);
    }
    {
        ActionProgram action = single_block_program(
            fn, {make_opaque(fn + 4, OpaqueReason::NoExtractionRule,
                             age::engine::codegen::Op::Nop)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kUnknownOp);
    }
    // Unsupported decisions surface the stored P6 diagnostic (or the caller's
    // generic wording when absent).
    {
        ActionProgram action =
            single_block_program(fn, {make_return(fn + 4)});
        ActionLoweringPlan plan = p7_plan_direct(action);
        PassDiagnostic stored;
        stored.code = "gen.form_unsupported";
        stored.form = "function_structure";
        stored.reason = "body push is not part of an adjacent direct-call "
                        "argument cluster";
        stored.function_ea = fn;
        stored.insn_ea = fn + 4;
        stored.pass = kPassP6HelperSelection;
        plan.decisions[0].kind = LoweringKind::Unsupported;
        plan.decisions[0].failure = stored;
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), plan, base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kUnsupportedDecision);
        CHECK(error.diagnostic.has_value());
        if (error.diagnostic.has_value()) {
            CHECK(same_pass_diag(*error.diagnostic, stored));
        }
    }
    {
        ActionProgram action =
            single_block_program(fn, {make_return(fn + 4)});
        ActionLoweringPlan plan = p7_plan_direct(action);
        plan.decisions[0].kind = LoweringKind::Unsupported;
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), plan, base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kUnsupportedDecision);
        CHECK(!error.diagnostic.has_value());
        CHECK(error.insn_ea == fn + 4);
    }
    // ExplicitDrop skips the only old-emitter no-op (Nop); dropping anything
    // else fails closed (M-2).
    {
        ActionProgram action =
            single_block_program(fn, {make_nop(fn + 4)});
        ActionLoweringPlan plan = p7_plan_direct(action);
        plan.decisions[0].kind = LoweringKind::ExplicitDrop;
        age::engine::codegen::out::Function out;
        LoweringError error;
        CHECK(p7_lower(action, p7_flags(fn, action, 0, 0), plan, base, &out,
                       &error));
    }
    {
        ActionProgram action =
            single_block_program(fn, {make_assign(fn + 4)});
        ActionLoweringPlan plan = p7_plan_direct(action);
        plan.decisions[0].kind = LoweringKind::ExplicitDrop;
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), plan, base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
    }
    // Decision coverage: missing, duplicate, extra, out of order.
    {
        ActionProgram action = single_block_program(
            fn, {make_assign(fn + 4), make_assign(fn + 8)});
        const auto flags = p7_flags(fn, action, 0, 0);
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.decisions.pop_back();
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.decisions[1] = plan.decisions[0];
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.decisions.push_back(p7_direct_decision(NodeId{999}));
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            std::swap(plan.decisions[0], plan.decisions[1]);
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
    }
    // Duplicate source EA and multi-source nodes fail the lowerer contract.
    {
        ActionProgram action = single_block_program(
            fn, {make_assign(fn + 4), make_assign(fn + 4)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kInvalidAction);
    }
    {
        ActionNode node = make_assign(fn + 4);
        node.sources.push_back(SourceRef{fn + 8, 1});
        ActionProgram action = single_block_program(fn, {node});
        ActionProgramValidation validation;
        CHECK(action::validate_action_program(action, &validation));
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action), base,
            &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kInvalidAction);
    }
    // Flags view failures.
    {
        ActionProgram action =
            single_block_program(fn, {make_assign(fn + 4)});
        ActionLoweringFlags flags = p7_flags(fn, action, 0, 0);
        flags.live_after_by_ea.erase(fn + 4);
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, flags, p7_plan_direct(action), base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kMissingFlagsView);
        CHECK(error.insn_ea == fn + 4);
    }
    {
        ActionProgram action =
            single_block_program(fn, {make_assign(fn + 4)});
        ActionLoweringFlags flags = p7_flags(fn, action, 0, 0);
        flags.function_ea = fn + 1;
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, flags, p7_plan_direct(action), base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kMissingFlagsView);
    }
    // Version gates.
    {
        ActionProgram action =
            single_block_program(fn, {make_assign(fn + 4)});
        const auto flags = p7_flags(fn, action, 0, 0);
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.terminal_set_version = age::engine::codegen::kM1aTerminalSetVersion;
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.helper_catalog_version = 2;
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.action_revision = action.revision + 1;
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
    }
    // M13: P7 uses decision.helper 1:1 and does not re-select by width.
    {
        ActionProgram action = single_block_program(
            fn, {make_load(fn + 4, MemoryKind::General, 8)});
        const auto flags = p7_flags(fn, action, 0, 0);
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.decisions[0].kind = LoweringKind::Helper;
            plan.decisions[0].helper = HelperId::MemRd32;
            age::engine::codegen::out::Function out;
            LoweringError error;
            CHECK(p7_lower(action, flags, plan, base, &out, &error));
            age::engine::codegen::out::RenderedFunction rendered;
            age::engine::codegen::out::WriterError writer_error;
            CHECK(age::engine::codegen::out::write_function(out, &rendered,
                                                            &writer_error));
            CHECK(p7_contains(rendered.definition, "age::engine::mem::rd32("));
            CHECK(!p7_contains(rendered.definition, "age::engine::mem::rd8("));
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = p7_plan_direct(action);
            plan.decisions[0].kind = LoweringKind::Helper;
            bool ok = true;
            const LoweringError error =
                p7_run_lower_error(action, flags, plan, base, &ok);
            CHECK(!ok);
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
    }
    {
        // A Helper decision on a direct local load is a plan contradiction.
        ActionProgram action = single_block_program(
            fn, {make_load(fn + 4, MemoryKind::StackLocal, 32)});
        ActionLoweringPlan plan = p7_plan_direct(action);
        plan.decisions[0].kind = LoweringKind::Helper;
        plan.decisions[0].helper = HelperId::MemRd32;
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), plan, base, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
    }
}

void test_p7_binding_builder() {
    const guest_ea fn = 0x7ff04000u;
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_loc.kind = Location::Kind::Reg;
    abi.this_loc.reg = Reg::ECX;
    abi.this_loc.reg_width = 32;
    auto add_reg = [&abi](Reg reg, bool is_this) {
        GuestParam param;
        param.index = static_cast<u16>(abi.params.size());
        param.cls = age::engine::abi::AbiClass::I32;
        param.size = 4;
        param.is_this = is_this;
        param.loc.kind = Location::Kind::Reg;
        param.loc.reg = reg;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.size = 4;
        abi.params.push_back(param);
    };
    auto add_stack = [&abi](u16 off) {
        GuestParam param;
        param.index = static_cast<u16>(abi.params.size());
        param.cls = age::engine::abi::AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = off;
        param.loc.size = 4;
        abi.params.push_back(param);
    };
    add_reg(Reg::EAX, false);  // 0
    add_reg(Reg::EAX, false);  // 1 duplicate register
    add_stack(0);              // 2
    add_stack(0);              // 3 duplicate stack slot
    add_stack(2);              // 4 unaligned stack slot
    add_reg(Reg::ECX, true);   // 5 this (Origin::This, not Base)
    add_reg(Reg::EDX, false);  // 6
    add_stack(4);              // 7
    abi.params_count = static_cast<u16>(abi.params.size());
    abi.ret.kind = age::engine::abi::RetKind::I32;
    abi.ret.value_cls = age::engine::abi::AbiClass::I32;
    abi.ret.regs = age::engine::abi::RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;

    HostSignature host;
    host.ret = HostValueType::U32;
    auto add_host = [&host](HostValueType type, const char* name,
                            HostParam::Origin origin, u16 guest_index) {
        HostParam param;
        param.type = type;
        param.name = name;
        param.origin = origin;
        param.guest_param_index = guest_index;
        host.params.push_back(param);
    };
    add_host(HostValueType::Ptr, "base", HostParam::Origin::Base, 0);
    add_host(HostValueType::U32, "a", HostParam::Origin::Param, 0);
    add_host(HostValueType::U32, "b", HostParam::Origin::Param, 1);
    add_host(HostValueType::U32, "c", HostParam::Origin::Param, 2);
    add_host(HostValueType::U32, "d", HostParam::Origin::Param, 3);
    add_host(HostValueType::U32, "e", HostParam::Origin::Param, 4);
    add_host(HostValueType::U32, "this_ptr", HostParam::Origin::This, 5);
    add_host(HostValueType::U32, "f", HostParam::Origin::Param, 6);
    add_host(HostValueType::U32, "g", HostParam::Origin::Param, 7);

    FunctionLoweringBinding binding = p7_manual_binding(
        abi, host, p7_symbol(fn), {0, 1, 2}, {}, {},
        LoweringReturnShape::I32, 8);
    CHECK(binding.host_signature.params.size() == 9);
    CHECK(binding.abi_ret_imm_bytes == 8);
    CHECK(binding.reg_params.size() == 4);
    if (binding.reg_params.size() == 4) {
        CHECK(binding.reg_params[0].guest_gpr ==
              static_cast<u8>(Gpr32::Eax));
        CHECK(binding.reg_params[0].host_param_index == 1);
        CHECK(binding.reg_params[1].guest_gpr ==
              static_cast<u8>(Gpr32::Eax));
        CHECK(binding.reg_params[1].host_param_index == 2);
        CHECK(binding.reg_params[2].guest_gpr ==
              static_cast<u8>(Gpr32::Ecx));
        CHECK(binding.reg_params[2].host_param_index == 6);
        CHECK(binding.reg_params[3].guest_gpr ==
              static_cast<u8>(Gpr32::Edx));
        CHECK(binding.reg_params[3].host_param_index == 7);
    }
    CHECK(binding.stack_args.size() == 3);
    if (binding.stack_args.size() == 3) {
        CHECK(binding.stack_args[0].stack_disp == 8);
        CHECK(binding.stack_args[0].host_param_index == 3);
        CHECK(binding.stack_args[0].mapped);
        CHECK(binding.stack_args[1].stack_disp == 8);
        CHECK(binding.stack_args[1].host_param_index == 4);
        CHECK(binding.stack_args[1].mapped);
        CHECK(binding.stack_args[2].stack_disp == 12);
        CHECK(binding.stack_args[2].host_param_index == 8);
        CHECK(binding.stack_args[2].mapped);
    }
    // P7 uses the M12 first-match/This/Base/duplicate predicates in its output.
    {
        ActionProgram action = single_block_program(
            fn, {make_load(fn + 4, MemoryKind::StackArg, 32)});
        age::engine::codegen::out::Function out;
        LoweringError error;
        CHECK(p7_lower(action, p7_flags(fn, action, 0, 0),
                       p7_plan_direct(action), binding, &out, &error));
        age::engine::codegen::out::RenderedFunction rendered;
        age::engine::codegen::out::WriterError writer_error;
        CHECK(age::engine::codegen::out::write_function(out, &rendered,
                                                        &writer_error));
        CHECK(p7_contains(rendered.definition, "r_eax = a;"));
        CHECK(p7_contains(rendered.definition, "r_ecx = this_ptr;"));
        CHECK(p7_contains(rendered.definition, "r_edx = f;"));
        CHECK(p7_contains(rendered.definition, "r_eax = c;"));
    }
    // The full builder derives H2 abi_ret_imm_bytes and return_shape from the
    // GuestAbi (matching the old emitter's abi_->cleanup/ret switch).
    {
        GuestAbi h2_abi = abi;
        h2_abi.cleanup.ret_imm_bytes = 8;
        FunctionLoweringBindingConfig config;
        config.symbol = p7_symbol(fn);
        config.function_name = "lift_fn_1_7ff04000";
        config.local_registers = {0, 1, 2};
        FunctionLoweringBinding built;
        std::string error;
        CHECK(build_function_lowering_binding(h2_abi, host, config, &built,
                                              &error));
        CHECK(built.abi_ret_imm_bytes == 8);
        CHECK(built.return_shape == LoweringReturnShape::I32);
        CHECK(built.symbol == config.symbol);
        CHECK(built.function_name == config.function_name);
        GuestAbi i64_abi = abi;
        i64_abi.ret.kind = age::engine::abi::RetKind::I64;
        FunctionLoweringBinding built_i64;
        CHECK(build_function_lowering_binding(i64_abi, host, config,
                                              &built_i64, &error));
        CHECK(built_i64.return_shape == LoweringReturnShape::I64);
        GuestAbi void_abi = abi;
        void_abi.ret.kind = age::engine::abi::RetKind::Void;
        FunctionLoweringBinding built_void;
        CHECK(build_function_lowering_binding(void_abi, host, config,
                                              &built_void, &error));
        CHECK(built_void.return_shape == LoweringReturnShape::Unsupported);
    }
    // Missing host signature position is recorded as mapped=false and P7 fails
    // with the old internal emitter error.
    {
        GuestAbi stack_abi = p7_make_abi({0});
        HostSignature base_only;
        base_only.ret = HostValueType::U32;
        HostParam base_param;
        base_param.type = HostValueType::Ptr;
        base_param.name = "base";
        base_param.origin = HostParam::Origin::Base;
        base_param.guest_param_index = 0;
        base_only.params.push_back(base_param);
        FunctionLoweringBinding missing = p7_manual_binding(
            stack_abi, base_only, p7_symbol(fn), {0}, {}, {},
            LoweringReturnShape::I32, 0);
        CHECK(missing.stack_args.size() == 1);
        if (missing.stack_args.size() == 1) {
            CHECK(!missing.stack_args[0].mapped);
        }
        ActionProgram action = single_block_program(
            fn, {make_load(fn + 4, MemoryKind::StackArg, 32)});
        bool ok = true;
        const LoweringError error = p7_run_lower_error(
            action, p7_flags(fn, action, 0, 0), p7_plan_direct(action),
            missing, &ok);
        CHECK(!ok);
        CHECK(error.kind == LoweringErrorKind::kInternalWriterFailure);
        CHECK(error.insn_ea == 0u);
    }
}

void test_p7_error_mapping_complete() {
    struct Expect {
        LoweringErrorKind kind;
        const char* code;
        const char* form;
        std::string reason;
    };
    const std::string generic =
        "instruction form is outside the generation emission table";
    const std::string at_ea =
        "CallDirect at " + age::engine::codegen::detail::format_ea(0x1234) +
        " has no valid CallEmitPlan (missing plan or not a fully qualified "
        "lift_fn symbol)";
    const std::vector<Expect> table = {
        {LoweringErrorKind::kNone, "gen.form_unsupported", "function_emit",
         generic},
        {LoweringErrorKind::kStructuralUnsupported, "gen.form_unsupported",
         "function_structure",
         "structural form is outside the generation emission table"},
        {LoweringErrorKind::kRoleUnsupported, "gen.form_unsupported",
         "function_role",
         "instruction role is outside the generation emission table"},
        {LoweringErrorKind::kRetImmMismatch, "gen.layout_mismatch",
         "function_ret_imm",
         "ret immediate does not match ABI cleanup.ret_imm_bytes"},
        {LoweringErrorKind::kReturnKindUnsupported, "gen.form_unsupported",
         "function_emit", generic},
        {LoweringErrorKind::kCalleeSavedSaveUnsupported,
         "gen.form_unsupported", "function_save",
         "callee-saved save/restore has no configured slot"},
        {LoweringErrorKind::kCalleeSavedRestoreUnsupported,
         "gen.form_unsupported", "function_save",
         "callee-saved save/restore has no configured slot"},
        {LoweringErrorKind::kMovSourceUnsupported, "gen.form_unsupported",
         "function_emit", generic},
        {LoweringErrorKind::kStackArgUnmapped, "gen.layout_mismatch",
         "function_stack_arg",
         "stack-argument read does not map to a declared caller ABI "
         "parameter"},
        {LoweringErrorKind::kOperandNotValueSource, "gen.form_unsupported",
         "function_emit", generic},
        {LoweringErrorKind::kJccConditionUnsupported, "gen.form_unsupported",
         "function_emit", generic},
        // L-1: F1 never accepts Movzx and M1a has no ActionKind; P7 never
        // produces kMovzxShape, but the complete old mapping stays covered.
        {LoweringErrorKind::kMovzxShape, "gen.form_unsupported",
         "function_emit", generic},
        {LoweringErrorKind::kUnknownOp, "gen.form_unsupported",
         "function_emit", generic},
        {LoweringErrorKind::kCallPlanMissing, "gen.layout_mismatch",
         "function_call_plan", at_ea},
        {LoweringErrorKind::kCallArgUnsupported, "gen.form_unsupported",
         "function_call_arg",
         "CallDirect argument register is not available to the emitter"},
        {LoweringErrorKind::kCallReturnRegisterMissing, "gen.abi_missing",
         "function_return_register",
         "CallDirect requires r_eax in local_registers"},
        {LoweringErrorKind::kInternalWriterFailure, "gen.form_unsupported",
         "function_emit", generic},
    };
    for (const Expect& expect : table) {
        LoweringError error;
        error.kind = expect.kind;
        error.insn_ea = 0x1234;
        error.mnemonic = std::string("mov");
        const PassDiagnostic diagnostic = lowering_error_to_pass_diagnostic(
            error, 0x70009000u, kPassP7CppLowering);
        CHECK(diagnostic.code == expect.code);
        CHECK(diagnostic.form == expect.form);
        CHECK(diagnostic.reason == expect.reason);
        CHECK(diagnostic.function_ea ==
              std::optional<guest_ea>(0x70009000u));
        CHECK(diagnostic.insn_ea == std::optional<guest_ea>(0x1234));
        CHECK(diagnostic.mnemonic == std::optional<std::string>("mov"));
        CHECK(diagnostic.pass ==
              std::optional<std::string>(kPassP7CppLowering));
    }
}

// Test-only publish/declare/transform passes for the P7 gate harness.
class P7PublishFlagsPass final : public Pass {
public:
    explicit P7PublishFlagsPass(ActionLoweringFlags view)
        : view_(std::move(view)) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.P7.PublishFlags";
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = age::engine::codegen::IterationSpec{
            age::engine::codegen::IterationKind::Once, 0};
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        manifest.reads_ir = {IrKind::Action};
        manifest.produces_analysis = {AnalysisId::ActionLoweringFlags};
        manifest.owner = Owner::Module03;
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        const ActionProgram* action = view.action();
        age::engine::codegen::CacheStamp stamp;
        std::string error;
        if (action == nullptr ||
            !age::engine::codegen::make_cache_stamp(
                view.versions(),
                {InputKind::Machine, InputKind::Policy}, &stamp, &error)) {
            result.ok = false;
            PassDiagnostic diagnostic;
            diagnostic.code = "t.publish_flags";
            diagnostic.form = "test";
            diagnostic.reason =
                action == nullptr ? "missing action" : error;
            diagnostic.pass = "T.P7.PublishFlags";
            result.diagnostics.push_back(std::move(diagnostic));
            return result;
        }
        age::engine::codegen::AnalysisSubmission submission;
        submission.id = AnalysisIdentity{
            AnalysisId::ActionLoweringFlags,
            UnitId{UnitKind::Function, 0, action->function_ea}};
        submission.stamp = std::move(stamp);
        submission.value =
            std::make_shared<const ActionLoweringFlags>(view_);
        result.ok = true;
        result.published_analyses.push_back(std::move(submission));
        return result;
    }

private:
    ActionLoweringFlags view_;
};

class P7PublishPlanPass final : public Pass {
public:
    explicit P7PublishPlanPass(ActionLoweringPlan plan)
        : plan_(std::move(plan)) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.P7.PublishPlan";
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = age::engine::codegen::IterationSpec{
            age::engine::codegen::IterationKind::Once, 0};
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        manifest.reads_ir = {IrKind::Action};
        manifest.produces_analysis = {AnalysisId::ActionLoweringPlan};
        manifest.owner = Owner::Module03;
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        const ActionProgram* action = view.action();
        age::engine::codegen::CacheStamp stamp;
        std::string error;
        if (action == nullptr ||
            !age::engine::codegen::make_cache_stamp(
                view.versions(),
                {InputKind::Action, InputKind::Machine,
                 InputKind::HelperCatalog, InputKind::Policy},
                &stamp, &error)) {
            result.ok = false;
            PassDiagnostic diagnostic;
            diagnostic.code = "t.publish_plan";
            diagnostic.form = "test";
            diagnostic.reason =
                action == nullptr ? "missing action" : error;
            diagnostic.pass = "T.P7.PublishPlan";
            result.diagnostics.push_back(std::move(diagnostic));
            return result;
        }
        age::engine::codegen::AnalysisSubmission submission;
        submission.id = AnalysisIdentity{
            AnalysisId::ActionLoweringPlan,
            UnitId{UnitKind::Function, 0, action->function_ea}};
        submission.stamp = std::move(stamp);
        submission.value = std::make_shared<const ActionLoweringPlan>(plan_);
        result.ok = true;
        result.published_analyses.push_back(std::move(submission));
        return result;
    }

private:
    ActionLoweringPlan plan_;
};

class P7DeclareOnlyPass final : public Pass {
public:
    explicit P7DeclareOnlyPass(AnalysisId id) : id_(id) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.P7.DeclareOnly";
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = age::engine::codegen::IterationSpec{
            age::engine::codegen::IterationKind::Once, 0};
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        manifest.produces_analysis = {id_};
        manifest.owner = Owner::Module03;
        return manifest;
    }
    PassResult run(const PassView&) override {
        PassResult result;
        result.ok = true;
        return result;
    }

private:
    AnalysisId id_;
};

class P7ActionRevisionPass final : public Pass {
public:
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.P7.ActionRevision";
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.kind = PassKind::Transform;
        manifest.iteration = age::engine::codegen::IterationSpec{
            age::engine::codegen::IterationKind::Once, 0};
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        manifest.reads_ir = {IrKind::Action};
        manifest.writes_ir = {IrKind::Action};
        manifest.owner = Owner::Module03;
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        const ActionProgram* action = view.action();
        if (action == nullptr) {
            result.ok = false;
            PassDiagnostic diagnostic;
            diagnostic.code = "t.action_revision";
            diagnostic.form = "test";
            diagnostic.reason = "missing action";
            diagnostic.pass = "T.P7.ActionRevision";
            result.diagnostics.push_back(std::move(diagnostic));
            return result;
        }
        result.ok = true;
        result.changed = true;
        result.next_action = *action;
        return result;
    }
};

void test_p7_pass_gates() {
    const guest_ea fn = 0x7ff05000u;
    FunctionAnalysis machine;
    if (!analyze_bytes(kSimple, fn, &machine)) {
        return;
    }
    const GuestAbi abi = p7_make_abi({});
    HostSignature host;
    if (!p7_lower_host(abi, &host)) {
        return;
    }
    const std::string symbol = p7_symbol(fn);
    const FunctionLoweringBinding binding =
        p7_binding_from_analysis(abi, host, machine, symbol);

    ActionProgram action = single_block_program(
        fn, {make_assign(fn + 3), make_return(fn + 6)});
    action.revision = 1;
    ActionProgramValidation validation;
    CHECK(action::validate_action_program(action, &validation));
    const ActionLoweringFlags base_flags = p7_flags(fn, action, 0, 0);
    const ActionLoweringPlan base_plan = p7_plan_direct(action);

    const auto run_pipeline =
        [&](std::vector<std::unique_ptr<Pass>> passes,
            std::shared_ptr<const PolicySnapshot> policy = nullptr) {
            PipelineInputs inputs = base_inputs(machine, nullptr,
                                                m1b_terminal());
            if (policy != nullptr) {
                inputs.policy = std::move(policy);
            }
            inputs.binding =
                std::make_shared<const FunctionLoweringBinding>(binding);
            PassManager manager(std::move(inputs));
            for (std::unique_ptr<Pass>& pass : passes) {
                manager.add_pass(std::move(pass));
            }
            return manager.run();
        };
    const auto p7_success_passes = [&]() {
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        return passes;
    };

    // Success: P7 is the terminal Lower pass and sets the manager output; the
    // read audit records only the two declared analyses.
    {
        PassManagerResult run = run_pipeline(p7_success_passes());
        CHECK(run.ok);
        CHECK(run.revision == 1);
        CHECK(run.output != nullptr);
        if (run.output != nullptr) {
            age::engine::codegen::out::RenderedFunction rendered;
            age::engine::codegen::out::WriterError writer_error;
            CHECK(age::engine::codegen::out::write_function(*run.output,
                                                            &rendered,
                                                            &writer_error));
            CHECK(p7_contains(rendered.definition, "r_eax = r_ecx;"));
            CHECK(p7_contains(rendered.definition, "return r_eax;"));
        }
        const PassExecution* p7_exec = execution(run, kPassP7CppLowering);
        CHECK(p7_exec != nullptr);
        if (p7_exec != nullptr) {
            CHECK(p7_exec->committed);
            CHECK((p7_exec->report.analysis_reads ==
                   std::vector<AnalysisId>{AnalysisId::ActionLoweringPlan,
                                           AnalysisId::ActionLoweringFlags}));
        }
    }
    // Failure leaves output null and the P7 execution uncommitted.
    {
        ActionLoweringPlan plan = base_plan;
        plan.action_revision = 99;
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.plan_action_revision"));
        const PassExecution* p7_exec = execution(run, kPassP7CppLowering);
        CHECK(p7_exec != nullptr);
        if (p7_exec != nullptr) {
            CHECK(!p7_exec->committed);
        }
    }
    // Lower pass must be unique and last (P-5 manager preflight).
    {
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        passes.push_back(std::make_unique<P7ActionRevisionPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "pipeline.lower_not_last"));
    }
    {
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "pipeline.lower_multiple"));
    }
    // Flags view gates.
    {
        ActionLoweringFlags flags = base_flags;
        flags.function_ea = fn + 1;
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7PublishFlagsPass>(flags));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics,
                            "lower.flags_function_mismatch"));
    }
    {
        ActionLoweringFlags flags = base_flags;
        flags.tracked = age::engine::codegen::kFlagCf;
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7PublishFlagsPass>(flags));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.flags_policy_mismatch"));
    }
    {
        ActionLoweringFlags flags = base_flags;
        flags.live_after_by_ea.erase(fn + 3);
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7PublishFlagsPass>(flags));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.flags_node_missing"));
    }
    {
        auto policy = std::make_shared<PolicySnapshot>(PolicySnapshot{});
        policy->tracked_flags = age::engine::codegen::kFlagCf;
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes), policy);
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.flags_policy_mismatch"));
    }
    {
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<P7DeclareOnlyPass>(
            AnalysisId::ActionLoweringFlags));
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.flags_missing"));
    }
    // H1: plan support_failure is returned before flags/lowering (even when
    // the flags analysis was never published and the decisions are missing).
    {
        ActionLoweringPlan plan = base_plan;
        PassDiagnostic stored;
        stored.code = "gen.form_unsupported";
        stored.form = "function_structure";
        stored.reason = "body push is not part of an adjacent direct-call "
                        "argument cluster";
        stored.function_ea = fn;
        stored.insn_ea = fn + 3;
        stored.mnemonic = std::string("push");
        stored.pass = kPassP6HelperSelection;
        plan.support_failure = stored;
        plan.decisions.clear();
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<P7DeclareOnlyPass>(
            AnalysisId::ActionLoweringFlags));
        passes.push_back(std::make_unique<P7PublishPlanPass>(plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(run.diagnostics.size() == 1);
        if (run.diagnostics.size() == 1) {
            CHECK(same_pass_diag(run.diagnostics.front(), stored));
        }
    }
    // Terminal/helper catalog version gates.
    {
        ActionLoweringPlan plan = base_plan;
        plan.terminal_set_version =
            age::engine::codegen::kM1aTerminalSetVersion;
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.terminal_set_version"));
    }
    {
        ActionLoweringPlan plan = base_plan;
        plan.helper_catalog_version = 2;
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.helper_catalog_version"));
    }
    // Decision coverage (missing/duplicate/extra/order) and drop legality.
    {
        struct Mutation {
            const char* label;
            const char* code;
            void (*apply)(ActionLoweringPlan&);
        };
        const std::vector<Mutation> mutations = {
            {"missing", "lower.plan_decision_missing",
             [](ActionLoweringPlan& plan) { plan.decisions.pop_back(); }},
            {"duplicate", "lower.plan_decision_duplicate",
             [](ActionLoweringPlan& plan) {
                 plan.decisions[1] = plan.decisions[0];
             }},
            {"extra", "lower.plan_decision_extra",
             [](ActionLoweringPlan& plan) {
                 plan.decisions.push_back(p7_direct_decision(NodeId{999}));
             }},
            {"order", "lower.plan_decision_order",
             [](ActionLoweringPlan& plan) {
                 std::swap(plan.decisions[0], plan.decisions[1]);
             }},
            {"drop", "lower.plan_drop_illegal",
             [](ActionLoweringPlan& plan) {
                 plan.decisions[0].kind = LoweringKind::ExplicitDrop;
             }},
            {"helper", "lower.plan_helper_invalid",
             [](ActionLoweringPlan& plan) {
                 plan.decisions[0].helper = HelperId::MemRd32;
             }},
            {"helper_missing", "lower.plan_helper_missing",
             [](ActionLoweringPlan& plan) {
                 plan.decisions[0].kind = LoweringKind::Helper;
             }},
        };
        for (const Mutation& mutation : mutations) {
            ActionLoweringPlan plan = base_plan;
            mutation.apply(plan);
            std::vector<std::unique_ptr<Pass>> passes;
            passes.push_back(std::make_unique<CommitActionPass>(action));
            passes.push_back(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            passes.push_back(std::make_unique<P7PublishPlanPass>(plan));
            passes.push_back(std::make_unique<P7CppLoweringPass>());
            PassManagerResult run = run_pipeline(std::move(passes));
            CHECK(!run.ok);
            CHECK(run.output == nullptr);
            if (!contains_diag(run.diagnostics, mutation.code)) {
                std::fprintf(stderr, "p7 gate %s: expected %s\n",
                             mutation.label, mutation.code);
                for (const PassDiagnostic& diagnostic : run.diagnostics) {
                    std::fprintf(stderr, "  diag %s: %s\n",
                                 diagnostic.code.c_str(),
                                 diagnostic.reason.c_str());
                }
                ++g_failures;
            }
            ++g_checks;
        }
    }
    // Plan node legality: a Direct decision on an old-emitter Nop is rejected
    // by the terminal-set gate before lowering.
    {
        ActionProgram nop_action = single_block_program(
            fn, {make_nop(fn), make_return(fn + 6)});
        nop_action.revision = 1;
        ActionProgramValidation nop_validation;
        CHECK(action::validate_action_program(nop_action, &nop_validation));
        ActionLoweringPlan nop_plan = p7_plan_direct(nop_action);
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(nop_action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(nop_plan));
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.plan_node_illegal"));
    }
    // P7 expected plan stamp uses the current Action revision: an Action
    // revision change after the plan was published makes the plan miss.
    {
        std::vector<std::unique_ptr<Pass>> passes;
        passes.push_back(std::make_unique<CommitActionPass>(action));
        passes.push_back(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        passes.push_back(std::make_unique<P7PublishPlanPass>(base_plan));
        passes.push_back(std::make_unique<P7ActionRevisionPass>());
        passes.push_back(std::make_unique<P7CppLoweringPass>());
        PassManagerResult run = run_pipeline(std::move(passes));
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(contains_diag(run.diagnostics, "lower.plan_missing"));
    }
}

void test_p7_real_pipeline_failures() {
    // (1) Unclaimed body push support failure preempts the return ret-imm
    // mismatch (old support gate runs before the emitter).
    {
        const guest_ea fn = 0x7ff06000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x50,
                            0x5D, 0xC2, 0x04, 0x00};
        FunctionAnalysis machine;
        if (!analyze_bytes(code, fn, &machine)) {
            return;
        }
        const GuestAbi abi = p7_make_abi({});
        HostSignature host;
        if (!p7_lower_host(abi, &host)) {
            return;
        }
        const FunctionLoweringBinding binding = p7_binding_from_analysis(
            abi, host, machine, p7_symbol(fn));
        PipelineInputs inputs = base_inputs(
            machine,
            plans_for(fn, std::make_shared<const PlanBundle>(PlanBundle{})),
            m1b_terminal());
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P4CallResolutionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        manager.add_pass(std::make_unique<P7CppLoweringPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        const PassExecution* p6 = execution(run, kPassP6HelperSelection);
        CHECK(p6 != nullptr);
        if (p6 != nullptr) {
            CHECK(p6->committed);
        }
        const PassExecution* p7 = execution(run, kPassP7CppLowering);
        CHECK(p7 != nullptr);
        if (p7 != nullptr) {
            CHECK(!p7->committed);
        }
        CHECK(!manager.ledger()
                   .entries(BarrierId::B5_ActionToOutput)
                   .empty());
        CHECK(run.diagnostics.size() == 1);
        if (run.diagnostics.size() == 1) {
            const PassDiagnostic& diagnostic = run.diagnostics.front();
            CHECK(diagnostic.code == "gen.form_unsupported");
            CHECK(diagnostic.form == "function_structure");
            CHECK(p7_contains(diagnostic.reason, "body push"));
            CHECK(diagnostic.insn_ea == std::optional<guest_ea>(fn + 3));
            CHECK(diagnostic.mnemonic ==
                  std::optional<std::string>("push"));
            CHECK(diagnostic.pass ==
                  std::optional<std::string>(kPassP6HelperSelection));
        }
    }
    // (2) A return ret-imm mismatch reaches P7 (no support failure) and maps
    // to the old diagnostic fields; generate_function fills the mnemonic from
    // analysis.insns by insn_ea (P7 never reads Machine content).
    {
        const guest_ea fn = 0x7ff07000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x5D, 0xC2, 0x04, 0x00};
        FunctionAnalysis machine;
        if (!analyze_bytes(code, fn, &machine)) {
            return;
        }
        const GuestAbi abi = p7_make_abi({});
        HostSignature host;
        if (!p7_lower_host(abi, &host)) {
            return;
        }
        const FunctionLoweringBinding binding = p7_binding_from_analysis(
            abi, host, machine, p7_symbol(fn));
        // The retired direct emitter produced kRetImmMismatch at the ret
        // (fn + 4) with mnemonic "ret"; that expectation is now the explicit
        // current-output expectation.
        const guest_ea expected_insn_ea = fn + 4;
        const std::optional<std::string> expected_mnemonic =
            std::string("ret");

        PipelineInputs inputs = base_inputs(
            machine,
            plans_for(fn, std::make_shared<const PlanBundle>(PlanBundle{})),
            m1b_terminal());
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P4CallResolutionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>());
        manager.add_pass(std::make_unique<P7CppLoweringPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(run.diagnostics.size() == 1);
        if (run.diagnostics.size() == 1) {
            PassDiagnostic filled = run.diagnostics.front();
            if (!filled.mnemonic.has_value() && filled.insn_ea.has_value()) {
                for (const auto& validated : machine.insns) {
                    if (validated.insn.ea == *filled.insn_ea &&
                        !validated.insn.mnemonic.empty()) {
                        filled.mnemonic = validated.insn.mnemonic;
                        break;
                    }
                }
            }
            LoweringError expected_error;
            expected_error.kind = LoweringErrorKind::kRetImmMismatch;
            expected_error.insn_ea = expected_insn_ea;
            expected_error.mnemonic = expected_mnemonic;
            const PassDiagnostic expected =
                lowering_error_to_pass_diagnostic(
                    expected_error, fn, kPassP7CppLowering);
            CHECK(same_pass_diag(filled, expected));
            CHECK(filled.code == "gen.layout_mismatch");
            CHECK(filled.form == "function_ret_imm");
            CHECK(filled.insn_ea ==
                  std::optional<guest_ea>(expected_insn_ea));
        }
    }
}

}  // namespace

int main() {
    test_p6_manifest_and_plan_id();
    test_helper_matrix_and_nop_drop();
    test_branch_jump_direct();
    test_support_failure_h1_unclaimed();
    test_fallback_policy_p6_and_stamp();
    test_support_failures_order_and_mapping();
    test_indirect_call_mapping();
    test_eh_segment_owner_mapping();
    test_fs0_eh_support_mapping();
    test_b5_preserved_terminal_real_manager();
    test_terminal_catalog_version_gates();
    test_action_lowering_plan_stamp_and_dependencies();
    test_helper_capability_missing();
    test_support_failure_missing_node_fails_closed();
    test_p7_manifest();
    test_p7_synthetic_emitter_comparison();
    test_p7_direct_lowerer_basic();
    test_p7_direct_sparse_branch_jump();
    test_p7_direct_abicall();
    test_p7_direct_lowerer_failures();
    test_p7_binding_builder();
    test_p7_error_mapping_complete();
    test_p7_pass_gates();
    test_p7_real_pipeline_failures();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1b_lowering_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1b_lowering_probe: %d checks passed\n", g_checks);
    return 0;
}
