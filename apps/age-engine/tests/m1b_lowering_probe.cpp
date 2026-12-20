// Module 03 M1b-1b P6 HelperSelection candidate pass probe (pure).
//
// Pure synthetic fixtures (analyze_function / hand-built ActionProgram ->
// real PassManager candidate passes). No AGE asset, no product generate_function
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
//   - support failure whose source EA has no B5 node fails closed.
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

#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_ir.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/barrier_ledger.h"
#include "codegen/function_validation.h"
#include "codegen/helper_catalog.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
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
using age::engine::codegen::EffectProofKind;
using age::engine::codegen::EmitterSupportFailure;
using age::engine::codegen::EmitterSupportFailureKind;
using age::engine::codegen::EvidenceKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GapFallback;
using age::engine::codegen::GapReason;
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
using age::engine::codegen::SegOverride;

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

}  // namespace

int main() {
    test_p6_manifest_and_plan_id();
    test_helper_matrix_and_nop_drop();
    test_branch_jump_direct();
    test_support_failure_h1_unclaimed();
    test_support_failures_order_and_mapping();
    test_indirect_call_mapping();
    test_eh_segment_owner_mapping();
    test_fs0_eh_support_mapping();
    test_b5_preserved_terminal_real_manager();
    test_terminal_catalog_version_gates();
    test_action_lowering_plan_stamp_and_dependencies();
    test_helper_capability_missing();
    test_support_failure_missing_node_fails_closed();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1b_lowering_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1b_lowering_probe: %d checks passed\n", g_checks);
    return 0;
}
