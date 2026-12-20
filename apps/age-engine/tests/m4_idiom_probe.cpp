// Module 03 M4 test-only probe: P2 IdiomRewrites / Composite ZeroReg, B3 test
// profile/finalizer, initial Action seam and the existing helper positive path.
//
// Synthetic bytes and hand-built Action shapes only. No AGE asset, no real EA
// pin, no count pin, no product P2/B3 enablement. This probe links the test-only
// pass library (profile implementation/sidecar); the product never links it.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_idiom.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/b3_test_profile_impl.h"
#include "codegen/barrier_ledger.h"
#include "codegen/barrier_sidecar.h"
#include "codegen/helper_catalog.h"
#include "codegen/out_model.h"
#include "codegen/out_writer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using age::engine::abi::EcxRole;
using age::engine::abi::GuestAbi;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostSignature;
using age::engine::abi::Reg;
using age::engine::codegen::ActionAvailabilityFacts;
using age::engine::codegen::ActionEffectFacts;
using age::engine::codegen::ActionFlagsLiveness;
using age::engine::codegen::ActionLoweringFlags;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::B3OwnershipPolicy;
using age::engine::codegen::B3TestProfile;
using age::engine::codegen::BarrierDomainMode;
using age::engine::codegen::BarrierId;
using age::engine::codegen::BarrierLedger;
using age::engine::codegen::BarrierSidecarInput;
using age::engine::codegen::BarrierSpec;
using age::engine::codegen::BarrierStatus;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::CatalogVersion;
using age::engine::codegen::CoverageDisposition;
using age::engine::codegen::CoverageItem;
using age::engine::codegen::DropDecision;
using age::engine::codegen::DropLifetime;
using age::engine::codegen::DropPolicy;
using age::engine::codegen::DropReason;
using age::engine::codegen::Evidence;
using age::engine::codegen::EvidenceKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::FunctionLoweringBindingConfig;
using age::engine::codegen::GapReason;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::HelperId;
using age::engine::codegen::InputDependency;
using age::engine::codegen::InputDomainId;
using age::engine::codegen::InputKind;
using age::engine::codegen::IrKind;
using age::engine::codegen::ItemId;
using age::engine::codegen::ItemKind;
using age::engine::codegen::KnownGap;
using age::engine::codegen::LoweringDecision;
using age::engine::codegen::LoweringError;
using age::engine::codegen::LoweringErrorKind;
using age::engine::codegen::LoweringKind;
using age::engine::codegen::Pass;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PassExecution;
using age::engine::codegen::PassKind;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassReport;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::PlanBundle;
using age::engine::codegen::PlanView;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::P7TerminalSet;
using age::engine::codegen::Revision;
using age::engine::codegen::Scope;
using age::engine::codegen::SidecarGenerationObservation;
using age::engine::codegen::TestB3Profile;
using age::engine::codegen::UnaccountedReason;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;
using age::engine::codegen::ZeroIdiomMatch;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::ActionProgramValidation;
using age::engine::codegen::action::ActionIrVersion;
using age::engine::codegen::action::IntOpKind;
using age::engine::codegen::action::IntOpPayload;
using age::engine::codegen::action::MemoryKind;
using age::engine::codegen::NodeAvailability;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::ValueKind;
using age::engine::codegen::action::ValueRef;
using age::engine::codegen::action::ZeroRegPayload;

namespace action = age::engine::codegen::action;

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

std::shared_ptr<const FunctionAnalysis> share(
    const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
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

std::shared_ptr<const PlanView> empty_plans(guest_ea fn) {
    return std::make_shared<const PlanView>(age::engine::codegen::make_plan_view(
        fn, std::make_shared<const PlanBundle>(PlanBundle{})));
}

std::shared_ptr<const PolicySnapshot> default_policy() {
    return std::make_shared<const PolicySnapshot>(PolicySnapshot{});
}

std::shared_ptr<const HelperCatalog> helpers_v1() {
    return std::make_shared<const HelperCatalog>(
        age::engine::codegen::make_m1a_helper_catalog());
}

UnitId function_unit(guest_ea fn) {
    return UnitId{UnitKind::Function, 0, fn};
}

InputDependency dep_action(guest_ea fn, Revision revision) {
    return InputDependency{InputKind::Action, function_unit(fn), revision,
                           age::engine::codegen::PlanIdentity{}};
}

InputDependency dep_machine(guest_ea fn, Revision revision) {
    return InputDependency{InputKind::Machine, function_unit(fn), revision,
                           age::engine::codegen::PlanIdentity{}};
}

InputDependency dep_policy(Revision revision) {
    return InputDependency{
        InputKind::Policy,
        UnitId{UnitKind::Policy, 0, static_cast<u64>(PolicyId::M1aDefault)},
        revision, age::engine::codegen::PlanIdentity{}};
}

InputDependency dep_helpers(CatalogVersion version) {
    return InputDependency{
        InputKind::HelperCatalog, UnitId{UnitKind::HelperCatalog, 0, 0},
        version, age::engine::codegen::PlanIdentity{}};
}

bool make_stamp(std::vector<InputDependency> deps, CacheStamp* out) {
    CacheStamp stamp;
    stamp.deps = std::move(deps);
    stamp.policy = PolicyId::M1aDefault;
    std::string error;
    return age::engine::codegen::canonicalize(&stamp, &error) && (*out = stamp,
                                                                   true);
}

bool contains_code(const std::vector<PassDiagnostic>& diagnostics,
                   const char* code) {
    for (const PassDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

bool contains_text(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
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

const ActionNode* node_at(const ActionProgram& program, guest_ea ea) {
    for (const ActionNode& node : program.nodes) {
        for (const auto& source : node.sources) {
            if (source.ea == ea) {
                return &node;
            }
        }
    }
    return nullptr;
}

bool has_zero_reg(const ActionProgram& program) {
    for (const ActionNode& node : program.nodes) {
        if (node.kind == ActionKind::ZeroReg) {
            return true;
        }
    }
    return false;
}

const LoweringDecision* decision_for(const ActionLoweringPlan& plan,
                                     action::NodeId id) {
    for (const LoweringDecision& decision : plan.decisions) {
        if (decision.node == id) {
            return &decision;
        }
    }
    return nullptr;
}

struct Fixture {
    FunctionAnalysis analysis;
    GuestAbi abi;
    HostSignature host;
    FunctionLoweringBinding binding;
    ActionProgram p1_action;
};

// Synthetic fixture with an XOR/SUB zeroing node, a stack-arg Load, general
// memory 32/8-bit Loads and a general 32-bit Store (existing P1 shapes; no new
// helper/catalog). `sbb eax,eax` after the zeroing makes legacy flags live when
// requested by `flags_live`.
Bytes zeroing_body(bool sub, bool flags_live) {
    Bytes body = {
        0x55,              // push ebp
        0x8B, 0xEC,        // mov ebp,esp
        0x8B, 0x4D, 0x08,  // mov ecx,[ebp+8]
    };
    body.push_back(sub ? 0x29 : 0x31);  // sub eax,eax / xor eax,eax
    body.push_back(0xC0);
    if (flags_live) {
        body.push_back(0x1B);  // sbb eax,eax (reads CF from the zeroing)
        body.push_back(0xC0);
    }
    const Bytes rest = {
        0x8B, 0x11,        // mov edx,[ecx]     (General 32 Load)
        0x8A, 0x11,        // mov dl,[ecx]      (General 8 Load)
        0x89, 0x41, 0xFC,  // mov [ecx-4],eax   (General 32 Store)
        0x5D, 0xC3,        // pop ebp; ret
    };
    body.insert(body.end(), rest.begin(), rest.end());
    return body;
}

constexpr guest_ea kFn = 0x70001000u;

bool build_fixture(const Bytes& body, guest_ea ea, Fixture* out) {
    if (!analyze_bytes(body, ea, &out->analysis)) {
        return false;
    }
    const age::engine::codegen::AbiFacts facts =
        age::engine::codegen::abi_facts_from_analysis(out->analysis);
    Diagnostic diagnostic;
    if (!age::engine::abi::infer_generic_abi_from_facts(
            facts, ea, EcxRole::NotAParameter, &out->abi, &diagnostic)) {
        std::fprintf(stderr, "infer abi failed: %s %s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    age::engine::abi::AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(out->abi, HostAbiContract{},
                                           &out->host, &lowering_error)) {
        std::fprintf(stderr, "lower abi failed: %s %s\n",
                     lowering_error.code.c_str(),
                     lowering_error.reason.c_str());
        ++g_failures;
        return false;
    }
    FunctionLoweringBindingConfig config;
    config.symbol = "age::engine::generated::lift_fn_1_70001000";
    config.function_name = "lift_fn_1_70001000";
    config.local_registers = {
        static_cast<u8>(age::engine::codegen::Gpr32::Eax),
        static_cast<u8>(age::engine::codegen::Gpr32::Ecx),
        static_cast<u8>(age::engine::codegen::Gpr32::Edx),
        static_cast<u8>(age::engine::codegen::Gpr32::Ebx),
        static_cast<u8>(age::engine::codegen::Gpr32::Esi),
        static_cast<u8>(age::engine::codegen::Gpr32::Edi),
    };
    for (const age::engine::codegen::SavedRestored& saved :
         out->analysis.facts.saved_restored) {
        switch (saved.reg) {
            case Reg::EBX:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(age::engine::codegen::Gpr32::Ebx));
                break;
            case Reg::ESI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(age::engine::codegen::Gpr32::Esi));
                break;
            case Reg::EDI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(age::engine::codegen::Gpr32::Edi));
                break;
            default:
                break;
        }
    }
    for (const age::engine::codegen::LocalSlotFact& local :
         out->analysis.facts.local_slots) {
        age::engine::codegen::LoweringLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    std::string binding_error;
    if (!age::engine::codegen::build_function_lowering_binding(
            out->abi, out->host, config, &out->binding, &binding_error)) {
        std::fprintf(stderr, "binding failed: %s\n", binding_error.c_str());
        ++g_failures;
        return false;
    }
    const age::engine::codegen::P1ExtractionResult p1 =
        age::engine::codegen::extract_actions_m1a(out->analysis);
    (void)p1;
    if (!p1.ok) {
        ++g_failures;
        return false;
    }
    out->p1_action = p1.program;
    return true;
}

ItemId item_for_ea(BarrierId barrier, guest_ea fn, guest_ea ea) {
    ItemId item;
    item.barrier = barrier;
    item.kind = ItemKind::ActionNode;
    item.function_ea = fn;
    item.source_ea = ea;
    return item;
}

ActionProgram make_call_action_program(guest_ea fn) {
    ActionProgram program;
    program.version = ActionIrVersion::M1a;
    program.function_ea = fn;
    program.blocks.resize(1);
    program.blocks[0].label_ea = fn;
    program.entry = age::engine::codegen::action::BlockId{0};
    ActionNode push;
    push.id = NodeId{1};
    push.kind = ActionKind::CallArgPush;
    push.sources = {age::engine::codegen::SourceRef{fn + 0x10u, 1}};
    action::CallArgPushPayload push_payload;
    push_payload.is_imm = true;
    push_payload.imm = 0;
    push_payload.width_bits = 32;
    push.payload = push_payload;
    ActionNode cleanup;
    cleanup.id = NodeId{2};
    cleanup.kind = ActionKind::CallCleanup;
    cleanup.sources = {age::engine::codegen::SourceRef{fn + 0x12u, 1}};
    action::CallCleanupPayload cleanup_payload;
    cleanup_payload.imm_bytes = 4;
    cleanup.payload = cleanup_payload;
    ActionNode call;
    call.id = NodeId{3};
    call.kind = ActionKind::CallSite;
    call.sources = {age::engine::codegen::SourceRef{fn + 0x13u, 5}};
    call.effects.is_call = true;
    action::CallSitePayload call_payload;
    call_payload.target_form = action::CallTargetForm::Direct;
    call_payload.fact.call_ea = fn + 0x13u;
    call_payload.arg_nodes = {NodeId{1}};
    call_payload.has_cleanup = true;
    call_payload.cleanup_node = NodeId{2};
    call_payload.cleanup_bytes = 4;
    call.payload = call_payload;
    ActionNode assign;
    assign.id = NodeId{4};
    assign.kind = ActionKind::Assign;
    assign.sources = {age::engine::codegen::SourceRef{fn + 0x20u, 2}};
    action::AssignPayload assign_payload;
    assign_payload.dst = age::engine::codegen::Gpr32::Eax;
    assign_payload.dst_width_bits = 32;
    assign_payload.source_is_imm = false;
    assign_payload.src = age::engine::codegen::Gpr32::Ecx;
    assign_payload.src_width_bits = 32;
    assign.payload = assign_payload;
    program.nodes = {push, cleanup, call, assign};
    program.blocks[0].nodes = {NodeId{1}, NodeId{2}, NodeId{3}, NodeId{4}};
    return program;
}

B3OwnershipPolicy ownership_policy(const FunctionAnalysis& machine,
                                   const ActionProgram& p1_action) {
    B3OwnershipPolicy policy;
    const auto b4_call =
        age::engine::codegen::enumerate_b4_call_action_domain(p1_action);
    const auto b4_plan =
        age::engine::codegen::enumerate_b4_plan_bound_domain(machine,
                                                             p1_action);
    for (const ItemId& item : b4_call) {
        ItemId key = item;
        key.barrier = BarrierId::B3_PrimitiveToComposite;
        policy.b4_items.insert(key);
    }
    for (const ItemId& item : b4_plan) {
        ItemId key = item;
        key.barrier = BarrierId::B3_PrimitiveToComposite;
        policy.b4_items.insert(key);
    }
    return policy;
}

// Test-only profile wrapper that records the H-4 timing/inputs while delegating
// to the concrete test profile.
class RecordingProfile final : public B3TestProfile {
public:
    RecordingProfile(B3OwnershipPolicy policy, BarrierLedger* ledger)
        : inner_(std::move(policy)), ledger_(ledger) {}
    const BarrierSpec* b3_spec() const override { return inner_.b3_spec(); }
    BarrierId barrier_for_b3_domain(InputDomainId domain) const override {
        return inner_.barrier_for_b3_domain(domain);
    }
    bool finalize_b3(PassReport& pending_report,
                     const action::ActionProgram& pass_input_action,
                     const action::ActionProgram* pending_next_action,
                     const FunctionAnalysis* machine,
                     std::vector<PassDiagnostic>* diagnostics) const override {
        called = true;
        ledger_empty_during_finalize =
            ledger_ == nullptr ||
            ledger_->entries(BarrierId::B3_PrimitiveToComposite).empty();
        pass_input_has_zero = has_zero_reg(pass_input_action);
        pending_next_present = pending_next_action != nullptr;
        pending_next_has_zero =
            pending_next_action != nullptr &&
            has_zero_reg(*pending_next_action);
        pass_input_revision = pass_input_action.revision;
        return inner_.finalize_b3(pending_report, pass_input_action,
                                  pending_next_action, machine, diagnostics);
    }

    mutable bool called = false;
    mutable bool ledger_empty_during_finalize = false;
    mutable bool pass_input_has_zero = false;
    mutable bool pending_next_present = false;
    mutable bool pending_next_has_zero = false;
    mutable Revision pass_input_revision = 0;

private:
    TestB3Profile inner_;
    BarrierLedger* ledger_;
};

class MutatingProfile final : public B3TestProfile {
public:
    MutatingProfile(B3OwnershipPolicy policy, int mode)
        : inner_(std::move(policy)), mode_(mode) {}
    const BarrierSpec* b3_spec() const override { return inner_.b3_spec(); }
    BarrierId barrier_for_b3_domain(InputDomainId domain) const override {
        return inner_.barrier_for_b3_domain(domain);
    }
    bool finalize_b3(PassReport& pending_report,
                     const action::ActionProgram& pass_input_action,
                     const action::ActionProgram* pending_next_action,
                     const FunctionAnalysis* machine,
                     std::vector<PassDiagnostic>* diagnostics) const override {
        const bool ok = inner_.finalize_b3(pending_report, pass_input_action,
                                           pending_next_action, machine,
                                           diagnostics);
        if (mode_ == 1 && !pending_report.coverage_items.empty()) {
            pending_report.coverage_items.front().disposition =
                CoverageDisposition::ExplicitDrop;
            return true;
        }
        if (mode_ == 2) {
            if (diagnostics != nullptr) {
                PassDiagnostic diag;
                diag.code = "t.finalizer.fail";
                diag.form = "b3_finalizer";
                diag.reason = "test finalizer rejection";
                diag.pass = "T.Finalizer";
                diagnostics->push_back(std::move(diag));
            }
            return false;
        }
        return ok;
    }

private:
    TestB3Profile inner_;
    int mode_;
};

PassManagerResult run_stage1(const Fixture& fixture,
                             const B3TestProfile* profile,
                             BarrierLedger* ledger) {
    PipelineInputs inputs;
    inputs.machine = share(fixture.analysis);
    inputs.machine_revision = 0;
    inputs.helpers = helpers_v1();
    inputs.policy = default_policy();
    inputs.plans = empty_plans(fixture.analysis.function_ea);
    inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(fixture.binding);
    inputs.initial_revision = 0;
    inputs.ledger = ledger;
    inputs.b3_test_profile = profile;
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(std::make_unique<age::engine::codegen::P2IdiomRewritesPass>());
    return manager.run();
}

void test_ir_shapes_and_predicates() {
    // The single Action predicate matches XOR/SUB same-GPR only.
    ActionNode xor_same;
    xor_same.id = NodeId{1};
    xor_same.kind = ActionKind::IntOp;
    IntOpPayload xor_payload;
    xor_payload.op = IntOpKind::Xor;
    xor_payload.dst = age::engine::codegen::Gpr32::Eax;
    xor_payload.width_bits = 32;
    xor_payload.has_source = true;
    xor_payload.source.kind = ValueKind::GuestGpr;
    xor_payload.source.gpr = age::engine::codegen::Gpr32::Eax;
    xor_payload.source.width_bits = 32;
    xor_same.payload = xor_payload;
    CHECK(age::engine::codegen::action::is_zeroing_intop(xor_same));
    ActionNode sub_same = xor_same;
    IntOpPayload sub_payload = xor_payload;
    sub_payload.op = IntOpKind::Sub;
    sub_same.payload = sub_payload;
    CHECK(age::engine::codegen::action::is_zeroing_intop(sub_same));
    ActionNode xor_diff = xor_same;
    IntOpPayload diff_payload = xor_payload;
    diff_payload.source.gpr = age::engine::codegen::Gpr32::Ecx;
    xor_diff.payload = diff_payload;
    CHECK(!age::engine::codegen::action::is_zeroing_intop(xor_diff));
    ActionNode add_same = xor_same;
    IntOpPayload add_payload = xor_payload;
    add_payload.op = IntOpKind::Add;
    add_same.payload = add_payload;
    CHECK(!age::engine::codegen::action::is_zeroing_intop(add_same));

    // Valid M1b ZeroReg shape; validator accepts M1b and rejects M1a; v3 stays
    // invalid; malformed payload/multi-source/fields are rejected.
    auto make_zero_program = [](ActionIrVersion version, ActionNode* node_out) {
        ActionProgram program;
        program.function_ea = 0x71000000u;
        program.version = version;
        program.blocks.resize(1);
        program.blocks[0].label_ea = 0x71000000u;
        program.entry = age::engine::codegen::action::BlockId{0};
        ActionNode node;
        node.id = NodeId{1};
        node.kind = ActionKind::ZeroReg;
        node.sources = {age::engine::codegen::SourceRef{0x71000000u, 2}};
        ValueRef output;
        output.kind = ValueKind::GuestGpr;
        output.gpr = age::engine::codegen::Gpr32::Eax;
        output.width_bits = 32;
        node.outputs = {output};
        age::engine::codegen::action::RegEffect effect;
        effect.gpr = age::engine::codegen::Gpr32::Eax;
        effect.width_bits = 32;
        effect.write = true;
        node.effects.regs = {effect};
        node.payload = ZeroRegPayload{age::engine::codegen::Gpr32::Eax, 32};
        node.origin_nodes = {NodeId{1}};
        node.effect_proof = age::engine::codegen::EffectProof{
            age::engine::codegen::EffectProofKind::SafetyProof,
            "test zero"};
        program.nodes = {node};
        program.blocks[0].nodes = {NodeId{1}};
        if (node_out != nullptr) {
            *node_out = node;
        }
        return program;
    };
    ActionProgramValidation validation;
    ActionProgram fixed = make_zero_program(ActionIrVersion::M1b, nullptr);
    CHECK(age::engine::codegen::action::validate_action_program(fixed,
                                                                &validation));
    ActionProgram m1a = make_zero_program(ActionIrVersion::M1a, nullptr);
    CHECK(!age::engine::codegen::action::validate_action_program(m1a,
                                                                 &validation));
    CHECK(validation.code == "action.zeroreg_unimplemented");
    ActionProgram v3 = make_zero_program(ActionIrVersion::M1b, nullptr);
    v3.version = static_cast<ActionIrVersion>(3);
    CHECK(!age::engine::codegen::action::validate_action_program(v3,
                                                                 &validation));
    CHECK(validation.code == "action.version");
    ActionNode malformed = make_zero_program(ActionIrVersion::M1b, nullptr)
                               .nodes.front();
    malformed.origin_nodes.clear();
    ActionProgram no_origin = make_zero_program(ActionIrVersion::M1b, nullptr);
    no_origin.nodes[0].origin_nodes.clear();
    CHECK(!age::engine::codegen::action::validate_action_program(no_origin,
                                                                 &validation));
    CHECK(validation.code == "action.zeroreg_origin");
    ActionProgram no_proof = make_zero_program(ActionIrVersion::M1b, nullptr);
    no_proof.nodes[0].effect_proof.reset();
    CHECK(!age::engine::codegen::action::validate_action_program(no_proof,
                                                                 &validation));
    CHECK(validation.code == "action.zeroreg_proof");
    ActionProgram multi = make_zero_program(ActionIrVersion::M1b, nullptr);
    multi.nodes[0].sources.push_back(
        age::engine::codegen::SourceRef{0x71000010u, 2});
    CHECK(!age::engine::codegen::action::validate_action_program(multi,
                                                                 &validation));
    CHECK(validation.code == "action.zeroreg_source");
    ActionProgram bad_effect = make_zero_program(ActionIrVersion::M1b, nullptr);
    bad_effect.nodes[0].effects.flags_read = age::engine::codegen::kFlagCf;
    CHECK(!age::engine::codegen::action::validate_action_program(bad_effect,
                                                                 &validation));
    CHECK(validation.code == "action.zeroreg_effects");
    // A1 accepts M1b Zero and rejects M1a Zero (via the same validator).
    std::string reason;
    CHECK(age::engine::codegen::validate_a1_action_program(fixed, &reason));
    CHECK(!age::engine::codegen::validate_a1_action_program(m1a, &reason));
    (void)malformed;

    // Zero effect facts: side effect true, no-effect proof false, no control/
    // memory/call/barrier.
    const ActionEffectFacts effects = age::engine::codegen::compute_action_effect_facts(
        fixed, PolicySnapshot{});
    CHECK(effects.nodes.size() == 1);
    if (effects.nodes.size() == 1) {
        CHECK(effects.nodes[0].has_side_effect);
        CHECK(!effects.nodes[0].no_effect_proof);
        CHECK(!effects.nodes[0].has_control_effect);
        CHECK(!effects.nodes[0].may_throw);
        CHECK(!effects.nodes[0].unknown);
        CHECK(!effects.nodes[0].barrier);
        CHECK(effects.nodes[0].mems.empty());
    }

    // Version constants stay 1/2; terminal v2 unchanged and v3 additive.
    CHECK(static_cast<u8>(ActionIrVersion::M1a) == 1);
    CHECK(static_cast<u8>(ActionIrVersion::M1b) == 2);
    const P7TerminalSet v1 = age::engine::codegen::make_m1a_terminal_set();
    const P7TerminalSet v2 = age::engine::codegen::make_m1b_terminal_set();
    const P7TerminalSet v3set = age::engine::codegen::make_m4_terminal_set();
    CHECK(v1.version == age::engine::codegen::kM1aTerminalSetVersion);
    CHECK(v2.version == age::engine::codegen::kM1bTerminalSetVersion);
    CHECK(v3set.version == age::engine::codegen::kM4TerminalSetVersion);
    CHECK(!v2.is_legal_action(ActionKind::ZeroReg));
    CHECK(!v1.is_legal_action(ActionKind::AbiCall));
    CHECK(v2.is_legal_action(ActionKind::AbiCall));
    CHECK(v3set.is_legal_action(ActionKind::ZeroReg));
    CHECK(v3set.is_legal_action(ActionKind::AbiCall));
    CHECK(v3set.legal_helpers == v2.legal_helpers);

    // P6 default manifest/terminal stays v2; explicit v3 is construct-only.
    const PassManifest p6_default =
        age::engine::codegen::p6_helper_selection_manifest();
    CHECK(p6_default.coverage.terminal_set_version.has_value() &&
          *p6_default.coverage.terminal_set_version ==
              age::engine::codegen::kM1bTerminalSetVersion);
    const PassManifest p6_v3 =
        age::engine::codegen::p6_helper_selection_manifest(
            age::engine::codegen::kM4TerminalSetVersion);
    CHECK(p6_v3.coverage.terminal_set_version.has_value() &&
          *p6_v3.coverage.terminal_set_version ==
              age::engine::codegen::kM4TerminalSetVersion);
    CHECK(std::find(p6_v3.coverage.terminal_legal.begin(),
                    p6_v3.coverage.terminal_legal.end(),
                    ActionKind::ZeroReg) !=
          p6_v3.coverage.terminal_legal.end());
    CHECK(std::find(p6_default.coverage.terminal_legal.begin(),
                    p6_default.coverage.terminal_legal.end(),
                    ActionKind::ZeroReg) ==
          p6_default.coverage.terminal_legal.end());

    // P7 error mapping for the Zero flags-live contract failure.
    LoweringError zero_error;
    zero_error.kind = LoweringErrorKind::kZeroFlagsLive;
    const PassDiagnostic mapped =
        age::engine::codegen::lowering_error_to_pass_diagnostic(
            zero_error, 0x71000000u,
            std::string(age::engine::codegen::kPassP7CppLowering));
    CHECK(mapped.code == "gen.form_unsupported");
    CHECK(mapped.form == "function_emit");
}

void test_stage1_xor_sub_b3_and_invalidation() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    const guest_ea zero_ea = kFn + 6;  // xor eax,eax

    // A1 availability for XOR/SUB zeroing is NoTrackedInputs (L-6): run a
    // separate P1->A1 manager and query the published analysis.
    {
        PipelineInputs inputs;
        inputs.machine = share(fixture.analysis);
        inputs.machine_revision = 0;
        inputs.helpers = helpers_v1();
        inputs.policy = default_policy();
        inputs.plans = empty_plans(kFn);
        inputs.initial_revision = 0;
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.action != nullptr);
        CacheStamp stamp;
        CHECK(make_stamp({dep_machine(kFn, 0), dep_action(kFn, run.revision),
                          dep_policy(0)},
                         &stamp));
        const auto availability =
            manager.analyses().get<ActionAvailabilityFacts>(
                AnalysisIdentity{AnalysisId::ActionAvailability,
                                 function_unit(kFn)},
                stamp);
        CHECK(availability != nullptr);
        if (availability != nullptr) {
            const NodeAvailability* node =
                availability->node_for_source(zero_ea);
            CHECK(node != nullptr);
            if (node != nullptr) {
                CHECK(node->status ==
                      age::engine::codegen::AvailabilityStatus::NoTrackedInputs);
            }
        }
    }

    const B3OwnershipPolicy policy =
        ownership_policy(fixture.analysis, fixture.p1_action);
    BarrierLedger ledger;
    RecordingProfile profile(policy, &ledger);
    ledger.set_b3_test_profile(&profile);

    PipelineInputs inputs;
    inputs.machine = share(fixture.analysis);
    inputs.machine_revision = 0;
    inputs.helpers = helpers_v1();
    inputs.policy = default_policy();
    inputs.plans = empty_plans(kFn);
    inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(fixture.binding);
    inputs.initial_revision = 0;
    inputs.ledger = &ledger;
    inputs.b3_test_profile = &profile;
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P2IdiomRewritesPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.executions.size() == 3);
    if (run.executions.size() == 3) {
        CHECK(run.executions[0].pass ==
              age::engine::codegen::kPassP1MachineToAction);
        CHECK(run.executions[1].pass ==
              age::engine::codegen::kPassA1ActionAnalyses);
        CHECK(run.executions[2].pass ==
              age::engine::codegen::kPassP2IdiomRewrites);
        CHECK(run.executions[2].committed);
    }
    CHECK(run.action != nullptr);
    if (run.action != nullptr) {
        CHECK(run.action->version == ActionIrVersion::M1b);
        CHECK(has_zero_reg(*run.action));
        const ActionNode* zero = node_at(*run.action, zero_ea);
        CHECK(zero != nullptr);
        if (zero != nullptr) {
            CHECK(zero->kind == ActionKind::ZeroReg);
            CHECK(zero->origin_nodes.size() == 1);
            CHECK(zero->effect_proof.has_value());
            CHECK(zero->inputs.empty());
            CHECK(zero->outputs.size() == 1);
            const auto& payload =
                std::get<ZeroRegPayload>(zero->payload);
            CHECK(payload.dst == age::engine::codegen::Gpr32::Eax);
            CHECK(payload.width_bits == 32);
        }
    }
    const PassExecution* p2 =
        execution(run, age::engine::codegen::kPassP2IdiomRewrites);
    CHECK(p2 != nullptr);
    if (p2 != nullptr) {
        CHECK(p2->report.coverage_items.size() ==
              fixture.p1_action.nodes.size());
        bool matched = false;
        for (const PassDiagnostic& diag : p2->report.diagnostics) {
            CHECK(diag.code != "p2.analysis_missing");
        }
        for (const auto& hit : p2->report.rule_hits) {
            if (hit.rule == age::engine::codegen::kRuleZeroIdiom &&
                hit.outcome == age::engine::codegen::RuleOutcome::Matched) {
                matched = true;
            }
        }
        CHECK(matched);
        for (const CoverageItem& item : p2->report.coverage_items) {
            CHECK(item.disposition == CoverageDisposition::Transformed ||
                  item.disposition == CoverageDisposition::Preserved);
            if (item.disposition == CoverageDisposition::Transformed) {
                CHECK(!item.forward_to.has_value());
                CHECK(!item.outputs.empty());
            } else {
                CHECK(item.forward_to.has_value());
                const bool b4 =
                    policy.b4_items.count(item.item) != 0;
                CHECK(*item.forward_to ==
                      (b4 ? BarrierId::B4_CallSiteAndPlan
                          : BarrierId::B5_ActionToOutput));
            }
        }
    }
    CHECK(profile.called);
    CHECK(profile.ledger_empty_during_finalize);
    CHECK(!profile.pass_input_has_zero);
    CHECK(profile.pending_next_present);
    CHECK(profile.pending_next_has_zero);
    CHECK(profile.pass_input_revision != 0);

    const age::engine::codegen::BarrierSummary summary =
        ledger.summary(BarrierId::B3_PrimitiveToComposite);
    CHECK(summary.status == BarrierStatus::Computed);
    CHECK(summary.domain_mode == BarrierDomainMode::Full);
    CHECK(summary.domain_complete);
    CHECK(summary.input_items == fixture.p1_action.nodes.size());
    CHECK(summary.known_gaps == 0);
    CHECK(summary.unaccounted == 0);
    CHECK(summary.transformed > 0);
    CHECK(summary.preserved > 0);

    // M-4 single-manager invalidation: after P2 commits revision+1, the old
    // A1 stamps and the new Action stamp both miss (A1 is not recomputed).
    const Revision old_action_rev = run.revision - 1;
    const Revision new_action_rev = run.revision;
    CacheStamp old_liveness;
    CacheStamp old_availability;
    CacheStamp old_effects;
    CacheStamp new_liveness;
    CHECK(make_stamp({dep_action(kFn, old_action_rev), dep_policy(0)},
                     &old_liveness));
    CHECK(make_stamp({dep_machine(kFn, 0), dep_action(kFn, old_action_rev),
                      dep_policy(0)},
                     &old_availability));
    CHECK(make_stamp({dep_action(kFn, old_action_rev), dep_policy(0)},
                     &old_effects));
    CHECK(make_stamp({dep_action(kFn, new_action_rev), dep_policy(0)},
                     &new_liveness));
    const AnalysisIdentity liveness_id{AnalysisId::ActionFlagsLiveness,
                                       function_unit(kFn)};
    const AnalysisIdentity availability_id{AnalysisId::ActionAvailability,
                                           function_unit(kFn)};
    const AnalysisIdentity effects_id{AnalysisId::ActionEffectFacts,
                                      function_unit(kFn)};
    CHECK(manager.analyses().get<ActionFlagsLiveness>(liveness_id,
                                                      old_liveness) == nullptr);
    CHECK(manager.analyses()
              .get<ActionAvailabilityFacts>(availability_id,
                                            old_availability) == nullptr);
    CHECK(manager.analyses().get<ActionEffectFacts>(effects_id,
                                                    old_effects) == nullptr);
    CHECK(manager.analyses().get<ActionFlagsLiveness>(liveness_id,
                                                      new_liveness) == nullptr);

    // M-4 mechanism-only manager: P1 -> A1 -> P6(v3) -> P2. P6 publishes the
    // ActionLoweringPlan at Action R1; P2's commit invalidates it. The B5
    // coverage recorded here is scratch/non-final (not the post-P2 B5
    // coverage) and is only asserted as present to mark the mechanism.
    {
        TestB3Profile mech_profile(
            ownership_policy(fixture.analysis, fixture.p1_action));
        BarrierLedger mech_ledger;
        mech_ledger.set_b3_test_profile(&mech_profile);
        PipelineInputs mech_inputs;
        mech_inputs.machine = share(fixture.analysis);
        mech_inputs.machine_revision = 0;
        mech_inputs.helpers = helpers_v1();
        mech_inputs.policy = default_policy();
        mech_inputs.plans = empty_plans(kFn);
        mech_inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            age::engine::codegen::make_m4_terminal_set());
        mech_inputs.initial_revision = 0;
        mech_inputs.ledger = &mech_ledger;
        mech_inputs.b3_test_profile = &mech_profile;
        PassManager mech_manager(std::move(mech_inputs));
        mech_manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        mech_manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        mech_manager.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>(
                age::engine::codegen::kM4TerminalSetVersion));
        mech_manager.add_pass(
            std::make_unique<age::engine::codegen::P2IdiomRewritesPass>());
        const PassManagerResult mech_run = mech_manager.run();
        CHECK(mech_run.ok);
        if (mech_run.ok) {
            const Revision plan_revision = mech_run.revision;
            CacheStamp old_plan;
            CacheStamp new_plan;
            CHECK(make_stamp({dep_action(kFn, plan_revision - 1),
                              dep_machine(kFn, 0),
                              dep_helpers(
                                  age::engine::codegen::kM1aHelperCatalogVersion),
                              dep_policy(0)},
                             &old_plan));
            CHECK(make_stamp({dep_action(kFn, plan_revision),
                              dep_machine(kFn, 0),
                              dep_helpers(
                                  age::engine::codegen::kM1aHelperCatalogVersion),
                              dep_policy(0)},
                             &new_plan));
            const AnalysisIdentity plan_id{
                AnalysisId::ActionLoweringPlan, function_unit(kFn)};
            CHECK(mech_manager.analyses().get<ActionLoweringPlan>(
                      plan_id, old_plan) == nullptr);
            CHECK(mech_manager.analyses().get<ActionLoweringPlan>(
                      plan_id, new_plan) == nullptr);
            // Scratch B5 coverage from the mechanism-only P6 run exists; it is
            // NOT the final post-P2 B5 coverage.
            CHECK(!mech_ledger
                       .entries(BarrierId::B5_ActionToOutput)
                       .empty());
        }
    }

    // SUB same-GPR zeroing matches the same rule (XOR+SUB alignment, M-3).
    {
        const Bytes sub_body = zeroing_body(/*sub=*/true,
                                            /*flags_live=*/false);
        Fixture sub_fixture;
        if (build_fixture(sub_body, kFn, &sub_fixture)) {
            TestB3Profile sub_profile(ownership_policy(
                sub_fixture.analysis, sub_fixture.p1_action));
            BarrierLedger sub_ledger;
            sub_ledger.set_b3_test_profile(&sub_profile);
            const PassResult sub_avail = [&]() {
                const PolicySnapshot sub_policy{};
                const ActionAvailabilityFacts facts =
                    age::engine::codegen::compute_action_availability(
                        sub_fixture.analysis, sub_fixture.p1_action,
                        sub_policy);
                const NodeAvailability* node =
                    facts.node_for_source(kFn + 6);
                PassResult result;
                result.ok = node != nullptr &&
                            node->status ==
                                age::engine::codegen::AvailabilityStatus::
                                    NoTrackedInputs;
                return result;
            }();
            CHECK(sub_avail.ok);
            const PassManagerResult sub_run =
                run_stage1(sub_fixture, &sub_profile, &sub_ledger);
            CHECK(sub_run.ok);
            CHECK(sub_run.action != nullptr &&
                  has_zero_reg(*sub_run.action));
            const PassExecution* sub_p2 =
                execution(sub_run,
                          age::engine::codegen::kPassP2IdiomRewrites);
            CHECK(sub_p2 != nullptr);
            if (sub_p2 != nullptr) {
                bool matched = false;
                for (const auto& hit : sub_p2->report.rule_hits) {
                    if (hit.rule == age::engine::codegen::kRuleZeroIdiom &&
                        hit.outcome ==
                            age::engine::codegen::RuleOutcome::Matched) {
                        matched = true;
                    }
                }
                CHECK(matched);
            }
        } else {
            CHECK(false);
        }
    }
}

void test_stage2_initial_action_and_helper_positive() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    const guest_ea zero_ea = kFn + 6;
    const guest_ea load32_ea = kFn + 8;
    const guest_ea load8_ea = kFn + 10;
    const guest_ea store32_ea = kFn + 12;
    const B3OwnershipPolicy policy =
        ownership_policy(fixture.analysis, fixture.p1_action);
    BarrierLedger ledger;
    TestB3Profile profile(policy);
    ledger.set_b3_test_profile(&profile);
    const PassManagerResult stage1 = run_stage1(fixture, &profile, &ledger);
    CHECK(stage1.ok);
    CHECK(stage1.action != nullptr);
    if (!stage1.ok || stage1.action == nullptr) {
        return;
    }
    CHECK(stage1.action->revision != 0);

    // Stage 2: exactly P4 -> P3 -> A1 -> P6(v3) -> P7 (no P1/P5), started from
    // the stage-1 committed Action with the same Machine.
    PipelineInputs inputs;
    inputs.machine = share(fixture.analysis);
    inputs.machine_revision = 0;
    inputs.helpers = helpers_v1();
    inputs.policy = default_policy();
    inputs.plans = empty_plans(kFn);
    inputs.terminal_set = std::make_shared<const P7TerminalSet>(
        age::engine::codegen::make_m4_terminal_set());
    inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(fixture.binding);
    inputs.initial_action = stage1.action;
    inputs.initial_revision = stage1.revision;
    inputs.validation = nullptr;
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P4CallResolutionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::P3PlanBindingPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(std::make_unique<age::engine::codegen::P6HelperSelectionPass>(
        age::engine::codegen::kM4TerminalSetVersion));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P7CppLoweringPass>());
    const PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.output != nullptr);
    const std::vector<std::string> expected_order = {
        age::engine::codegen::kPassP4CallResolution,
        age::engine::codegen::kPassP3PlanBinding,
        age::engine::codegen::kPassA1ActionAnalyses,
        age::engine::codegen::kPassP6HelperSelection,
        age::engine::codegen::kPassP7CppLowering};
    CHECK(run.executions.size() == expected_order.size());
    if (run.executions.size() == expected_order.size()) {
        for (std::size_t i = 0; i < expected_order.size(); ++i) {
            CHECK(run.executions[i].pass == expected_order[i]);
            CHECK(run.executions[i].pass !=
                  age::engine::codegen::kPassP1MachineToAction);
            CHECK(run.executions[i].pass !=
                  age::engine::codegen::kPassP5EffectValidation);
        }
    }
    CHECK(run.action != nullptr);
    if (run.action != nullptr) {
        CHECK(has_zero_reg(*run.action));
        CHECK(node_at(*run.action, load32_ea) != nullptr);
        CHECK(node_at(*run.action, load8_ea) != nullptr);
        CHECK(node_at(*run.action, store32_ea) != nullptr);
    }
    // P6 v3 plan: Zero Direct; General Load/Store use existing helpers.
    CacheStamp plan_stamp;
    const Revision final_action_rev =
        run.action != nullptr ? run.action->revision : 0;
    CHECK(make_stamp({dep_action(kFn, final_action_rev), dep_machine(kFn, 0),
                      dep_helpers(age::engine::codegen::kM1aHelperCatalogVersion),
                      dep_policy(0)},
                     &plan_stamp));
    const auto plan = manager.analyses().get<ActionLoweringPlan>(
        AnalysisIdentity{AnalysisId::ActionLoweringPlan, function_unit(kFn)},
        plan_stamp);
    CHECK(plan != nullptr);
    if (plan != nullptr && run.action != nullptr) {
        CHECK(plan->terminal_set_version ==
              age::engine::codegen::kM4TerminalSetVersion);
        CHECK(plan->helper_catalog_version ==
              age::engine::codegen::kM1aHelperCatalogVersion);
        CHECK(!plan->support_failure.has_value());
        const ActionNode* zero = node_at(*run.action, zero_ea);
        const ActionNode* load32 = node_at(*run.action, load32_ea);
        const ActionNode* load8 = node_at(*run.action, load8_ea);
        const ActionNode* store32 = node_at(*run.action, store32_ea);
        CHECK(zero != nullptr && load32 != nullptr && load8 != nullptr &&
              store32 != nullptr);
        if (zero != nullptr) {
            const LoweringDecision* d = decision_for(*plan, zero->id);
            CHECK(d != nullptr && d->kind == LoweringKind::Direct);
        }
        if (load32 != nullptr) {
            const LoweringDecision* d = decision_for(*plan, load32->id);
            CHECK(d != nullptr && d->kind == LoweringKind::Helper &&
                  d->helper.has_value() &&
                  *d->helper == HelperId::MemRd32);
        }
        if (load8 != nullptr) {
            const LoweringDecision* d = decision_for(*plan, load8->id);
            CHECK(d != nullptr && d->kind == LoweringKind::Helper &&
                  d->helper.has_value() &&
                  *d->helper == HelperId::MemRd8);
        }
        if (store32 != nullptr) {
            const LoweringDecision* d = decision_for(*plan, store32->id);
            CHECK(d != nullptr && d->kind == LoweringKind::Helper &&
                  d->helper.has_value() &&
                  *d->helper == HelperId::MemWr32);
        }
    }
    if (run.output != nullptr) {
        age::engine::codegen::out::RenderedFunction rendered;
        age::engine::codegen::out::WriterError writer_error;
        CHECK(age::engine::codegen::out::write_function(
            *run.output, &rendered, &writer_error));
        CHECK(contains_text(rendered.definition, "age::engine::mem::rd32("));
        CHECK(contains_text(rendered.definition, "age::engine::mem::rd8("));
        CHECK(contains_text(rendered.definition, "age::engine::mem::wr32("));
        CHECK(!contains_text(rendered.definition, "memcpy"));

        // Equivalence: the same pipeline without P2 (P1's existing IntOp
        // zeroing path) renders the same definition through the single shared
        // emit_zero_reg helper; no second zeroing lowering.
        PipelineInputs base_inputs;
        base_inputs.machine = share(fixture.analysis);
        base_inputs.machine_revision = 0;
        base_inputs.helpers = helpers_v1();
        base_inputs.policy = default_policy();
        base_inputs.plans = empty_plans(kFn);
        base_inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            age::engine::codegen::make_m4_terminal_set());
        base_inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(fixture.binding);
        base_inputs.initial_revision = 0;
        PassManager baseline(std::move(base_inputs));
        baseline.add_pass(std::make_unique<
                          age::engine::codegen::P1MachineToActionPass>());
        baseline.add_pass(std::make_unique<
                          age::engine::codegen::P4CallResolutionPass>());
        baseline.add_pass(std::make_unique<
                          age::engine::codegen::P3PlanBindingPass>());
        baseline.add_pass(std::make_unique<
                          age::engine::codegen::A1ActionAnalysesPass>());
        baseline.add_pass(
            std::make_unique<age::engine::codegen::P6HelperSelectionPass>(
                age::engine::codegen::kM4TerminalSetVersion));
        baseline.add_pass(std::make_unique<
                          age::engine::codegen::P7CppLoweringPass>());
        const PassManagerResult baseline_run = baseline.run();
        CHECK(baseline_run.ok);
        CHECK(baseline_run.output != nullptr);
        if (baseline_run.output != nullptr) {
            age::engine::codegen::out::RenderedFunction baseline_rendered;
            age::engine::codegen::out::WriterError baseline_error;
            CHECK(age::engine::codegen::out::write_function(
                *baseline_run.output, &baseline_rendered, &baseline_error));
            CHECK(baseline_rendered.definition == rendered.definition);
        }
    }

    // B4 call and plan-bound domains are disjoint; the policy B4 key set
    // matches the actual B4 domains and every other B3 Preserved item goes B5.
    const auto b4_call =
        age::engine::codegen::enumerate_b4_call_action_domain(
            fixture.p1_action);
    const auto b4_plan =
        age::engine::codegen::enumerate_b4_plan_bound_domain(
            fixture.analysis, fixture.p1_action);
    for (const ItemId& call_item : b4_call) {
        for (const ItemId& plan_item : b4_plan) {
            CHECK(!(call_item == plan_item));
        }
    }
    std::set<ItemId> actual_b4;
    for (const ItemId& item : b4_call) {
        ItemId key = item;
        key.barrier = BarrierId::B3_PrimitiveToComposite;
        actual_b4.insert(key);
    }
    for (const ItemId& item : b4_plan) {
        ItemId key = item;
        key.barrier = BarrierId::B3_PrimitiveToComposite;
        actual_b4.insert(key);
    }
    CHECK(actual_b4 == policy.b4_items);
}

void test_initial_action_preflight_and_profile_mismatch() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    BarrierLedger ledger;
    TestB3Profile profile(ownership_policy(fixture.analysis,
                                           fixture.p1_action));
    ledger.set_b3_test_profile(&profile);
    const PassManagerResult stage1 = run_stage1(fixture, &profile, &ledger);
    CHECK(stage1.ok && stage1.action != nullptr);
    if (!stage1.ok || stage1.action == nullptr) {
        return;
    }
    auto run_stage2_with = [&](std::shared_ptr<const ActionProgram> action,
                               Revision initial_revision,
                               std::shared_ptr<const FunctionAnalysis> machine)
        -> PassManagerResult {
        PipelineInputs inputs;
        inputs.machine = std::move(machine);
        inputs.machine_revision = 0;
        inputs.helpers = helpers_v1();
        inputs.policy = default_policy();
        inputs.plans = empty_plans(kFn);
        inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            age::engine::codegen::make_m4_terminal_set());
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(fixture.binding);
        inputs.initial_action = std::move(action);
        inputs.initial_revision = initial_revision;
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P4CallResolutionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P3PlanBindingPass>());
        return manager.run();
    };
    {
        const PassManagerResult bad_rev = run_stage2_with(
            stage1.action, stage1.revision + 1, share(fixture.analysis));
        CHECK(!bad_rev.ok);
        CHECK(contains_code(bad_rev.diagnostics, "pm.initial_action_revision"));
    }
    {
        const PassManagerResult zero_rev =
            run_stage2_with(stage1.action, 0, share(fixture.analysis));
        CHECK(!zero_rev.ok);
        CHECK(contains_code(zero_rev.diagnostics, "pm.initial_action_revision"));
    }
    {
        const PassManagerResult no_machine =
            run_stage2_with(stage1.action, stage1.revision, nullptr);
        CHECK(!no_machine.ok);
        CHECK(contains_code(no_machine.diagnostics,
                            "pm.initial_action_machine_missing"));
    }
    {
        auto wrong_fn =
            std::make_shared<ActionProgram>(*stage1.action);
        wrong_fn->function_ea += 0x1000u;
        const PassManagerResult mismatch = run_stage2_with(
            wrong_fn, stage1.revision, share(fixture.analysis));
        CHECK(!mismatch.ok);
        CHECK(contains_code(mismatch.diagnostics,
                            "pm.initial_action_machine_mismatch"));
    }
    {
        auto invalid = std::make_shared<ActionProgram>(*stage1.action);
        invalid->version = static_cast<ActionIrVersion>(3);
        const PassManagerResult bad_action = run_stage2_with(
            invalid, stage1.revision, share(fixture.analysis));
        CHECK(!bad_action.ok);
        CHECK(contains_code(bad_action.diagnostics,
                            "pm.initial_action_invalid"));
    }
    {
        // L-9: manager and ledger must hold the same test profile.
        BarrierLedger plain_ledger;
        const PassManagerResult mismatched = run_stage1(
            fixture, &profile, &plain_ledger);
        CHECK(!mismatched.ok);
        CHECK(contains_code(mismatched.diagnostics,
                            "pipeline.b3_profile_mismatch"));
    }
}

class BumpActionPass final : public Pass {
public:
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.BumpAction";
        manifest.owner = age::engine::codegen::Owner::Module03;
        manifest.kind = PassKind::Transform;
        manifest.reads_ir = {IrKind::Action};
        manifest.writes_ir = {IrKind::Action};
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        result.ok = true;
        result.changed = true;
        result.next_action = *view.action();
        return result;
    }
};

void test_p2_missing_and_per_node_semantics() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    // Whole-analysis missing/stamp mismatch: BumpAction advances the Action
    // after A1, invalidating A1's Action stamp; P2 fails closed.
    {
        TestB3Profile profile(ownership_policy(fixture.analysis,
                                               fixture.p1_action));
        BarrierLedger ledger;
        ledger.set_b3_test_profile(&profile);
        PipelineInputs inputs;
        inputs.machine = share(fixture.analysis);
        inputs.machine_revision = 0;
        inputs.helpers = helpers_v1();
        inputs.policy = default_policy();
        inputs.plans = empty_plans(kFn);
        inputs.initial_revision = 0;
        inputs.ledger = &ledger;
        inputs.b3_test_profile = &profile;
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<BumpActionPass>());
        manager.add_pass(
            std::make_unique<age::engine::codegen::P2IdiomRewritesPass>());
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(contains_code(run.diagnostics, "p2.analysis_missing"));
        const PassExecution* p2 =
            execution(run, age::engine::codegen::kPassP2IdiomRewrites);
        CHECK(p2 != nullptr && !p2->committed);
        CHECK(ledger.entries(BarrierId::B3_PrimitiveToComposite).empty());
    }
    // Per-node precondition failure -> Preserved/Rejected (not fail-closed).
    const PolicySnapshot policy{};
    const ActionFlagsLiveness liveness =
        age::engine::codegen::compute_action_flags_liveness(
            fixture.p1_action, policy.tracked_flags);
    const ActionEffectFacts effects =
        age::engine::codegen::compute_action_effect_facts(fixture.p1_action,
                                                          policy);
    const ActionAvailabilityFacts availability =
        age::engine::codegen::compute_action_availability(
            fixture.analysis, fixture.p1_action, policy);
    const ActionNode* xor_node = node_at(fixture.p1_action, kFn + 6);
    CHECK(xor_node != nullptr && xor_node->kind == ActionKind::IntOp);
    if (xor_node != nullptr) {
        const ZeroIdiomMatch match = age::engine::codegen::match_zero_idiom(
            *xor_node, liveness, availability, effects, policy);
        CHECK(match.pattern);
        CHECK(match.accepted());
        ActionFlagsLiveness live_flags = liveness;
        live_flags.live_after_by_node[xor_node->id] =
            age::engine::codegen::kFlagCf;
        CHECK(age::engine::codegen::match_zero_idiom(
                  *xor_node, live_flags, availability, effects, policy)
                  .reject_reason == "flags_live");
        ActionFlagsLiveness missing_flags = liveness;
        missing_flags.live_after_by_node.erase(xor_node->id);
        CHECK(age::engine::codegen::match_zero_idiom(
                  *xor_node, missing_flags, availability, effects, policy)
                  .reject_reason == "flags_missing");
        ActionEffectFacts missing_effects = effects;
        missing_effects.nodes.clear();
        CHECK(age::engine::codegen::match_zero_idiom(
                  *xor_node, liveness, availability, missing_effects, policy)
                  .reject_reason == "effect_missing");
        ActionEffectFacts unsafe_effects = effects;
        for (age::engine::codegen::NodeEffectFacts& fact :
             unsafe_effects.nodes) {
            if (fact.node == xor_node->id) {
                fact.barrier = true;
            }
        }
        CHECK(age::engine::codegen::match_zero_idiom(
                  *xor_node, liveness, availability, unsafe_effects, policy)
                  .reject_reason == "effect_not_safe");
        ActionAvailabilityFacts missing_avail = availability;
        missing_avail.nodes.clear();
        CHECK(age::engine::codegen::match_zero_idiom(
                  *xor_node, liveness, missing_avail, effects, policy)
                  .reject_reason == "availability_missing");
        ActionAvailabilityFacts unknown_avail = availability;
        for (NodeAvailability& node : unknown_avail.nodes) {
            if (node.node == xor_node->id) {
                node.status =
                    age::engine::codegen::AvailabilityStatus::UnknownProvenance;
            }
        }
        CHECK(age::engine::codegen::match_zero_idiom(
                  *xor_node, liveness, unknown_avail, effects, policy)
                  .reject_reason == "availability_unknown");
        ActionNode multi = *xor_node;
        multi.sources.push_back(
            age::engine::codegen::SourceRef{kFn + 0x100u, 1});
        CHECK(age::engine::codegen::match_zero_idiom(
                  multi, liveness, availability, effects, policy)
                  .reject_reason == "source_count");
    }
}

void test_flags_live_rejection_pipeline() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/true);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    BarrierLedger ledger;
    TestB3Profile profile(ownership_policy(fixture.analysis,
                                           fixture.p1_action));
    ledger.set_b3_test_profile(&profile);
    const PassManagerResult run = run_stage1(fixture, &profile, &ledger);
    CHECK(run.ok);
    CHECK(run.action != nullptr);
    const PassExecution* p2 =
        execution(run, age::engine::codegen::kPassP2IdiomRewrites);
    CHECK(p2 != nullptr);
    if (p2 != nullptr) {
        bool rejected = false;
        for (const auto& hit : p2->report.rule_hits) {
            if (hit.rule == age::engine::codegen::kRuleZeroIdiom &&
                hit.outcome == age::engine::codegen::RuleOutcome::Rejected &&
                hit.reason_code == "flags_live") {
                rejected = true;
            }
        }
        CHECK(rejected);
        for (const CoverageItem& item : p2->report.coverage_items) {
            CHECK(item.disposition == CoverageDisposition::Preserved);
        }
    }
    if (run.action != nullptr) {
        CHECK(!has_zero_reg(*run.action));
    }
}

void test_finalizer_failure_contract() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    const B3OwnershipPolicy policy =
        ownership_policy(fixture.analysis, fixture.p1_action);
    // Mutation outside the allowed forward_to change fails the pass with no
    // preflight/commit (no next_action commit, no ledger entries).
    {
        BarrierLedger ledger;
        MutatingProfile profile(policy, 1);
        ledger.set_b3_test_profile(&profile);
        const PassManagerResult run = run_stage1(fixture, &profile, &ledger);
        CHECK(!run.ok);
        CHECK(contains_code(run.diagnostics,
                            "pm.b3_finalizer_mutation"));
        const PassExecution* p2 =
            execution(run, age::engine::codegen::kPassP2IdiomRewrites);
        CHECK(p2 != nullptr && !p2->committed);
        CHECK(ledger.entries(BarrierId::B3_PrimitiveToComposite).empty());
        // P2 did not commit: the Action stays the P1 output (no ZeroReg).
        CHECK(run.action != nullptr && !has_zero_reg(*run.action));
    }
    // Finalizer returning false fails the pass with its diagnostic and no
    // preflight/commit.
    {
        BarrierLedger ledger;
        MutatingProfile profile(policy, 2);
        ledger.set_b3_test_profile(&profile);
        const PassManagerResult run = run_stage1(fixture, &profile, &ledger);
        CHECK(!run.ok);
        CHECK(contains_code(run.diagnostics, "t.finalizer.fail"));
        const PassExecution* p2 =
            execution(run, age::engine::codegen::kPassP2IdiomRewrites);
        CHECK(p2 != nullptr && !p2->committed);
        CHECK(ledger.entries(BarrierId::B3_PrimitiveToComposite).empty());
    }
}

void test_p6_v2_zero_negative_and_p7_zero_flags_live() {
    const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
    Fixture fixture;
    if (!build_fixture(body, kFn, &fixture)) {
        CHECK(false);
        return;
    }
    BarrierLedger ledger;
    TestB3Profile profile(ownership_policy(fixture.analysis,
                                           fixture.p1_action));
    ledger.set_b3_test_profile(&profile);
    const PassManagerResult stage1 = run_stage1(fixture, &profile, &ledger);
    CHECK(stage1.ok && stage1.action != nullptr);
    if (!stage1.ok || stage1.action == nullptr) {
        return;
    }
    // P6 v2 sees ZeroReg -> KnownGap/Unsupported (product default stays v2).
    {
        PipelineInputs inputs;
        inputs.machine = share(fixture.analysis);
        inputs.machine_revision = 0;
        inputs.helpers = helpers_v1();
        inputs.policy = default_policy();
        inputs.plans = empty_plans(kFn);
        inputs.terminal_set = std::make_shared<const P7TerminalSet>(
            age::engine::codegen::make_m1b_terminal_set());
        inputs.initial_action = stage1.action;
        inputs.initial_revision = stage1.revision;
        PassManager manager(std::move(inputs));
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
        CacheStamp stamp;
        const Revision final_rev =
            run.action != nullptr ? run.action->revision : 0;
        CHECK(make_stamp(
            {dep_action(kFn, final_rev), dep_machine(kFn, 0),
             dep_helpers(age::engine::codegen::kM1aHelperCatalogVersion),
             dep_policy(0)},
            &stamp));
        const auto plan = manager.analyses().get<ActionLoweringPlan>(
            AnalysisIdentity{AnalysisId::ActionLoweringPlan,
                             function_unit(kFn)},
            stamp);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->terminal_set_version ==
                  age::engine::codegen::kM1bTerminalSetVersion);
            const ActionNode* zero_node =
                run.action != nullptr ? node_at(*run.action, kFn + 6)
                                      : nullptr;
            CHECK(zero_node != nullptr);
            if (zero_node != nullptr) {
                for (const LoweringDecision& decision : plan->decisions) {
                    if (decision.node == zero_node->id) {
                        CHECK(decision.kind == LoweringKind::Unsupported);
                    }
                }
            }
        }
        const auto b5 =
            manager.ledger().summary(BarrierId::B5_ActionToOutput);
        CHECK(b5.known_gaps > 0);
    }

    // P7 ZeroReg with legacy flags live -> lower.zero_flags_live (L-4). Build a
    // flags-live Machine + an M1b Action with ZeroReg at the same EA.
    {
        const Bytes live_body =
            zeroing_body(/*sub=*/false, /*flags_live=*/true);
        Fixture live_fixture;
        if (build_fixture(live_body, kFn, &live_fixture)) {
            ActionProgram action = live_fixture.p1_action;
            action.version = ActionIrVersion::M1b;
            action.revision = 1;
            bool replaced = false;
            for (ActionNode& node : action.nodes) {
                if (node.kind == ActionKind::IntOp &&
                    age::engine::codegen::action::is_zeroing_intop(node)) {
                    ActionNode zero;
                    zero.id = node.id;
                    zero.kind = ActionKind::ZeroReg;
                    zero.sources = node.sources;
                    ValueRef out;
                    out.kind = ValueKind::GuestGpr;
                    out.gpr = age::engine::codegen::Gpr32::Eax;
                    out.width_bits = 32;
                    zero.outputs = {out};
                    age::engine::codegen::action::RegEffect effect;
                    effect.gpr = age::engine::codegen::Gpr32::Eax;
                    effect.width_bits = 32;
                    effect.write = true;
                    zero.effects.regs = {effect};
                    zero.payload =
                        ZeroRegPayload{age::engine::codegen::Gpr32::Eax, 32};
                    zero.origin_nodes = {NodeId{1}};
                    zero.effect_proof = age::engine::codegen::EffectProof{
                        age::engine::codegen::EffectProofKind::SafetyProof,
                        "test zero"};
                    node = std::move(zero);
                    replaced = true;
                }
            }
            CHECK(replaced);
            PipelineInputs inputs;
            inputs.machine = share(live_fixture.analysis);
            inputs.machine_revision = 0;
            inputs.helpers = helpers_v1();
            inputs.policy = default_policy();
            inputs.plans = empty_plans(kFn);
            inputs.terminal_set = std::make_shared<const P7TerminalSet>(
                age::engine::codegen::make_m4_terminal_set());
            inputs.binding = std::make_shared<const FunctionLoweringBinding>(
                live_fixture.binding);
            inputs.initial_action =
                std::make_shared<const ActionProgram>(std::move(action));
            inputs.initial_revision = 1;
            PassManager manager(std::move(inputs));
            manager.add_pass(
                std::make_unique<age::engine::codegen::P3PlanBindingPass>());
            manager.add_pass(std::make_unique<
                             age::engine::codegen::A1ActionAnalysesPass>());
            manager.add_pass(
                std::make_unique<age::engine::codegen::P6HelperSelectionPass>(
                    age::engine::codegen::kM4TerminalSetVersion));
            manager.add_pass(
                std::make_unique<age::engine::codegen::P7CppLoweringPass>());
            const PassManagerResult run = manager.run();
            CHECK(!run.ok);
            CHECK(contains_code(run.diagnostics, "lower.zero_flags_live"));
            bool zero_form_ok = false;
            for (const PassDiagnostic& diagnostic : run.diagnostics) {
                if (diagnostic.code == "lower.zero_flags_live" &&
                    diagnostic.form == "function_emit" &&
                    diagnostic.pass.has_value() &&
                    *diagnostic.pass ==
                        age::engine::codegen::kPassP7CppLowering) {
                    zero_form_ok = true;
                }
            }
            CHECK(zero_form_ok);
            const PassExecution* p7 =
                execution(run, age::engine::codegen::kPassP7CppLowering);
            CHECK(p7 != nullptr && !p7->committed);
        } else {
            CHECK(false);
        }
    }
}

void test_b3_contract_fixture_and_sidecar_profile() {
    // Canonical B3 stays N/A; the profile derives its spec without changing the
    // canonical table.
    const BarrierSpec* canonical = age::engine::codegen::find_barrier_spec(
        BarrierId::B3_PrimitiveToComposite);
    CHECK(canonical != nullptr);
    if (canonical != nullptr) {
        CHECK(canonical->pass_group.empty());
        CHECK(canonical->domain == InputDomainId::None);
        CHECK(canonical->allowed_modes ==
              std::vector<BarrierDomainMode>{BarrierDomainMode::NotEnumerated});
        CHECK(canonical->supports_not_applicable);
        CHECK(!canonical->supports_manager_unaccounted);
        CHECK(std::string(canonical->default_not_applicable_reason) ==
              "no P2/Composite pass in the M1b pipeline");
    }
    TestB3Profile profile;
    const BarrierSpec* test_spec = profile.b3_spec();
    CHECK(test_spec != nullptr);
    if (test_spec != nullptr) {
        CHECK(test_spec->pass_group ==
              std::vector<std::string>{
                  age::engine::codegen::kPassP2IdiomRewrites});
        CHECK(test_spec->domain == InputDomainId::B3_PrimitiveActions);
        CHECK(test_spec->allowed_modes ==
              std::vector<BarrierDomainMode>{BarrierDomainMode::Full});
        CHECK(test_spec->supports_manager_unaccounted);
        CHECK(test_spec->uses_action_outputs);
        // Not in the design's test-profile override list: stays canonical.
        CHECK(test_spec->supports_not_applicable);
    }
    CHECK(profile.barrier_for_b3_domain(InputDomainId::B3_PrimitiveActions) ==
          BarrierId::B3_PrimitiveToComposite);
    CHECK(profile.barrier_for_b3_domain(InputDomainId::B5_LowerableActions) ==
          BarrierId::None);

    // B3 ownership: call kinds (CallSite/CallArgPush/CallCleanup) are B4-owned;
    // a non-call item goes B5. This uses the test-only ownership policy key
    // set computed from the existing B4 call-domain predicate.
    {
        const guest_ea call_fn = 0x73000000u;
        const ActionProgram call_action = make_call_action_program(call_fn);
        ActionProgramValidation call_validation;
        CHECK(age::engine::codegen::action::validate_action_program(
            call_action, &call_validation));
        const auto b4_call =
            age::engine::codegen::enumerate_b4_call_action_domain(
                call_action);
        CHECK(b4_call.size() == 3);
        B3OwnershipPolicy call_policy;
        for (const ItemId& item : b4_call) {
            ItemId key = item;
            key.barrier = BarrierId::B3_PrimitiveToComposite;
            call_policy.b4_items.insert(key);
        }
        TestB3Profile call_profile(call_policy);
        PassReport report;
        report.ok = true;
        for (const ItemId& item : b4_call) {
            ItemId key = item;
            key.barrier = BarrierId::B3_PrimitiveToComposite;
            CoverageItem coverage;
            coverage.barrier = BarrierId::B3_PrimitiveToComposite;
            coverage.item = key;
            coverage.kind = ItemKind::ActionNode;
            coverage.sources = {
                age::engine::codegen::SourceRef{key.source_ea, 1}};
            coverage.disposition = CoverageDisposition::Preserved;
            report.coverage_items.push_back(coverage);
        }
        CoverageItem non_call;
        non_call.barrier = BarrierId::B3_PrimitiveToComposite;
        non_call.item = item_for_ea(BarrierId::B3_PrimitiveToComposite,
                                    call_fn, call_fn + 0x20u);
        non_call.kind = ItemKind::ActionNode;
        non_call.sources = {
            age::engine::codegen::SourceRef{call_fn + 0x20u, 2}};
        non_call.disposition = CoverageDisposition::Preserved;
        report.coverage_items.push_back(non_call);
        std::vector<PassDiagnostic> diagnostics;
        CHECK(call_profile.finalize_b3(report, call_action, nullptr, nullptr,
                                       &diagnostics));
        for (std::size_t i = 0; i < report.coverage_items.size(); ++i) {
            const CoverageItem& item = report.coverage_items[i];
            if (i < b4_call.size()) {
                CHECK(item.forward_to.has_value() &&
                      *item.forward_to ==
                          BarrierId::B4_CallSiteAndPlan);
            } else {
                CHECK(item.forward_to.has_value() &&
                      *item.forward_to == BarrierId::B5_ActionToOutput);
            }
        }
    }

    // B3 ownership: an ordinary kind (IntOp) whose source EA has a requires-plan
    // lea_fact is B4 plan-bound; an identical ordinary node without the plan
    // fact is B5 and is in neither B4 domain.
    {
        const guest_ea plan_fn = 0x74000000u;
        const guest_ea plan_ea = plan_fn + 0x30u;
        const guest_ea plain_ea = plan_fn + 0x40u;
        FunctionAnalysis machine;
        machine.function_ea = plan_fn;
        age::engine::codegen::LeaFact lea;
        lea.site_ea = plan_ea;
        machine.facts.lea_facts.push_back(lea);
        auto make_intop = [](guest_ea ea, NodeId id) {
            ActionNode node;
            node.id = id;
            node.kind = ActionKind::IntOp;
            node.sources = {
                age::engine::codegen::SourceRef{ea, 2}};
            IntOpPayload payload;
            payload.op = IntOpKind::Add;
            payload.dst = age::engine::codegen::Gpr32::Eax;
            payload.width_bits = 32;
            payload.has_source = true;
            payload.source.kind = ValueKind::Immediate;
            payload.source.imm = 1;
            payload.source.width_bits = 32;
            node.payload = payload;
            return node;
        };
        ActionProgram program;
        program.version = ActionIrVersion::M1a;
        program.function_ea = plan_fn;
        program.blocks.resize(1);
        program.blocks[0].label_ea = plan_fn;
        program.entry = age::engine::codegen::action::BlockId{0};
        program.nodes = {make_intop(plan_ea, NodeId{1}),
                         make_intop(plain_ea, NodeId{2})};
        program.blocks[0].nodes = {NodeId{1}, NodeId{2}};
        CHECK(age::engine::codegen::b4_plan_bound_action(
            program.nodes[0], machine));
        CHECK(!age::engine::codegen::b4_plan_bound_action(
            program.nodes[1], machine));
        const auto b4_call =
            age::engine::codegen::enumerate_b4_call_action_domain(program);
        const auto b4_plan =
            age::engine::codegen::enumerate_b4_plan_bound_domain(machine,
                                                                 program);
        CHECK(b4_call.empty());
        const ItemId plan_b4_item =
            item_for_ea(BarrierId::B4_CallSiteAndPlan, plan_fn, plan_ea);
        const ItemId plain_b4_item =
            item_for_ea(BarrierId::B4_CallSiteAndPlan, plan_fn, plain_ea);
        CHECK(std::find(b4_plan.begin(), b4_plan.end(), plan_b4_item) !=
              b4_plan.end());
        CHECK(std::find(b4_plan.begin(), b4_plan.end(), plain_b4_item) ==
              b4_plan.end());
        CHECK(std::find(b4_call.begin(), b4_call.end(), plain_b4_item) ==
              b4_call.end());
        const ItemId plan_b3_item =
            item_for_ea(BarrierId::B3_PrimitiveToComposite, plan_fn,
                        plan_ea);
        const ItemId plain_b3_item =
            item_for_ea(BarrierId::B3_PrimitiveToComposite, plan_fn,
                        plain_ea);
        B3OwnershipPolicy plan_policy;
        plan_policy.b4_items.insert(plan_b3_item);
        TestB3Profile plan_profile(plan_policy);
        PassReport report;
        report.ok = true;
        for (const ItemId& key : {plan_b3_item, plain_b3_item}) {
            CoverageItem coverage;
            coverage.barrier = BarrierId::B3_PrimitiveToComposite;
            coverage.item = key;
            coverage.kind = ItemKind::ActionNode;
            coverage.sources = {
                age::engine::codegen::SourceRef{key.source_ea, 2}};
            coverage.disposition = CoverageDisposition::Preserved;
            report.coverage_items.push_back(coverage);
        }
        std::vector<PassDiagnostic> diagnostics;
        CHECK(plan_profile.finalize_b3(report, program, nullptr, nullptr,
                                       &diagnostics));
        if (report.coverage_items.size() == 2) {
            CHECK(report.coverage_items[0].forward_to.has_value() &&
                  *report.coverage_items[0].forward_to ==
                      BarrierId::B4_CallSiteAndPlan);
            CHECK(report.coverage_items[1].forward_to.has_value() &&
                  *report.coverage_items[1].forward_to ==
                      BarrierId::B5_ActionToOutput);
        } else {
            CHECK(false);
        }
    }

    // Five dispositions: P2 main line T/P (already covered by stage1), an
    // independent test-only contract fixture for ExplicitDrop/KnownGap, and
    // manager-computed Unaccounted(PassFailed) for a missing item.
    const guest_ea contract_fn = 0x72000000u;
    const guest_ea drop_ea = contract_fn + 0x10u;
    const guest_ea gap_ea = contract_fn + 0x20u;
    BarrierLedger contract_ledger;
    contract_ledger.set_b3_test_profile(&profile);
    {
        PassManifest drop_manifest;
        drop_manifest.id = "T.B3ContractDrop";
        drop_manifest.owner = age::engine::codegen::Owner::Module03;
        drop_manifest.barrier = BarrierId::B3_PrimitiveToComposite;
        drop_manifest.coverage.barrier = drop_manifest.barrier;
        drop_manifest.coverage.input_domains = {
            InputDomainId::B3_PrimitiveActions};
        age::engine::codegen::CoverageObligation obligation;
        obligation.domain = InputDomainId::B3_PrimitiveActions;
        obligation.kinds = {ItemKind::ActionNode};
        drop_manifest.coverage.obligations = {obligation};
        drop_manifest.coverage.drop_policy = DropPolicy::ExplicitDecisionOnly;
        drop_manifest.coverage.allowed_drop_reasons = {DropReason::Nop};
        const ItemId item = item_for_ea(BarrierId::B3_PrimitiveToComposite,
                                        contract_fn, drop_ea);
        PassReport report;
        report.manifest = drop_manifest;
        report.ok = true;
        CoverageItem coverage;
        coverage.barrier = BarrierId::B3_PrimitiveToComposite;
        coverage.item = item;
        coverage.kind = ItemKind::ActionNode;
        coverage.sources = {age::engine::codegen::SourceRef{drop_ea, 2}};
        coverage.disposition = CoverageDisposition::ExplicitDrop;
        coverage.disposer = drop_manifest.id;
        DropDecision drop;
        drop.barrier = coverage.barrier;
        drop.pass = drop_manifest.id;
        drop.item = item;
        drop.input_revision = 1;
        drop.reason = DropReason::Nop;
        drop.lifetime = DropLifetime::Permanent;
        drop.owner = age::engine::codegen::Owner::Module03;
        drop.sources = coverage.sources;
        drop.evidence = Evidence{EvidenceKind::NoEffect, "test drop evidence"};
        drop.effect_proof = age::engine::codegen::EffectProof{
            age::engine::codegen::EffectProofKind::NoObservableEffect,
            "test drop proof"};
        drop.policy = PolicyId::M1aDefault;
        age::engine::codegen::DropKey drop_key;
        drop_key.barrier = drop.barrier;
        drop_key.item = drop.item;
        drop_key.pass = drop.pass;
        drop_key.reason = drop.reason;
        drop.id = age::engine::codegen::make_drop_id(drop_key);
        coverage.drop = drop;
        report.coverage_items = {coverage};
        report.drop_decisions = {drop};
        age::engine::codegen::InputDomain domain;
        domain.barrier = BarrierId::B3_PrimitiveToComposite;
        domain.id = InputDomainId::B3_PrimitiveActions;
        domain.mode = BarrierDomainMode::Full;
        domain.items = {item};
        std::vector<PassDiagnostic> diagnostics;
        CHECK(contract_ledger.append_committed_report(report, &domain,
                                                       &diagnostics));
    }
    {
        PassManifest gap_manifest;
        gap_manifest.id = "T.B3ContractGap";
        gap_manifest.owner = age::engine::codegen::Owner::Module03;
        gap_manifest.barrier = BarrierId::B3_PrimitiveToComposite;
        gap_manifest.coverage.barrier = gap_manifest.barrier;
        gap_manifest.coverage.input_domains = {
            InputDomainId::B3_PrimitiveActions};
        age::engine::codegen::CoverageObligation obligation;
        obligation.domain = InputDomainId::B3_PrimitiveActions;
        obligation.kinds = {ItemKind::ActionNode};
        gap_manifest.coverage.obligations = {obligation};
        gap_manifest.coverage.allowed_gap_reasons = {
            GapReason::ActionLoweringNotImplemented};
        const ItemId item = item_for_ea(BarrierId::B3_PrimitiveToComposite,
                                        contract_fn, gap_ea);
        PassReport report;
        report.manifest = gap_manifest;
        report.ok = true;
        CoverageItem coverage;
        coverage.barrier = BarrierId::B3_PrimitiveToComposite;
        coverage.item = item;
        coverage.kind = ItemKind::ActionNode;
        coverage.sources = {age::engine::codegen::SourceRef{gap_ea, 2}};
        coverage.disposition = CoverageDisposition::KnownGap;
        coverage.disposer = gap_manifest.id;
        KnownGap gap;
        gap.item = item;
        gap.recorder = gap_manifest.id;
        gap.owner = age::engine::codegen::Owner::Module03;
        gap.input_revision = 1;
        gap.reason = GapReason::ActionLoweringNotImplemented;
        gap.target_slice = "M5/current-support";
        gap.deferred_plan = "M5/current-support form lowering (contract test)";
        gap.fallback = age::engine::codegen::GapFallback::FailClosed;
        gap.product_behavior = age::engine::codegen::ProductBehavior::FailClosed;
        gap.sources = coverage.sources;
        gap.effect_proof = age::engine::codegen::EffectProof{
            age::engine::codegen::EffectProofKind::FailClosed,
            "contract test known gap; product fails closed"};
        gap.policy = PolicyId::None;
        age::engine::codegen::GapKey gap_key;
        gap_key.barrier = gap.item.barrier;
        gap_key.item = gap.item;
        gap_key.reason = gap.reason;
        gap_key.target_slice = gap.target_slice;
        gap.id = age::engine::codegen::make_gap_id(gap_key);
        coverage.known_gap = gap;
        report.coverage_items = {coverage};
        report.known_gaps = {gap};
        age::engine::codegen::InputDomain domain;
        domain.barrier = BarrierId::B3_PrimitiveToComposite;
        domain.id = InputDomainId::B3_PrimitiveActions;
        domain.mode = BarrierDomainMode::Full;
        domain.items = {item};
        std::vector<PassDiagnostic> diagnostics;
        CHECK(contract_ledger.append_committed_report(report, &domain,
                                                       &diagnostics));
    }
    // P2 main line never reports ExplicitDrop/KnownGap: the contract items are
    // independent (different function EA/items) from the P2 main items.
    CHECK(contract_ledger.summary(BarrierId::B3_PrimitiveToComposite)
              .explicit_drops == 1);
    CHECK(contract_ledger.summary(BarrierId::B3_PrimitiveToComposite)
              .known_gaps == 1);

    // Unaccounted(PassFailed): a test pass declares the B3 domain and returns
    // ok with no dispositions; the manager computes the missing items.
    {
        const Bytes body = zeroing_body(/*sub=*/false, /*flags_live=*/false);
        Fixture fixture;
        if (build_fixture(body, kFn, &fixture)) {
            class EmptyB3Pass final : public Pass {
            public:
                PassManifest manifest() const override {
                    PassManifest manifest;
                    manifest.id = "T.B3Missing";
                    manifest.owner =
                        age::engine::codegen::Owner::Module03;
                    manifest.kind = PassKind::Transform;
                    manifest.barrier = BarrierId::B3_PrimitiveToComposite;
                    manifest.coverage.barrier = manifest.barrier;
                    manifest.coverage.input_domains = {
                        InputDomainId::B3_PrimitiveActions};
                    age::engine::codegen::CoverageObligation obligation;
                    obligation.domain = InputDomainId::B3_PrimitiveActions;
                    obligation.kinds = {ItemKind::ActionNode};
                    manifest.coverage.obligations = {obligation};
                    manifest.coverage.drop_policy = DropPolicy::NoDrop;
                    return manifest;
                }
                PassResult run(const PassView&) override {
                    PassResult result;
                    result.ok = true;
                    return result;
                }
            };
            TestB3Profile test_profile;
            BarrierLedger ledger;
            ledger.set_b3_test_profile(&test_profile);
            PipelineInputs inputs;
            inputs.machine = share(fixture.analysis);
            inputs.machine_revision = 0;
            inputs.policy = default_policy();
            inputs.initial_revision = 0;
            inputs.ledger = &ledger;
            inputs.b3_test_profile = &test_profile;
            PassManager manager(std::move(inputs));
            manager.add_pass(std::make_unique<
                             age::engine::codegen::P1MachineToActionPass>());
            manager.add_pass(std::make_unique<EmptyB3Pass>());
            const PassManagerResult run = manager.run();
            CHECK(!run.ok);
            CHECK(contains_code(run.diagnostics, "pm.coverage_missing"));
            const PassExecution* missing =
                execution(run, "T.B3Missing");
            CHECK(missing != nullptr && !missing->committed);
            if (missing != nullptr) {
                CHECK(missing->declared_domain.has_value());
                CHECK(!missing->uncommitted_items.empty());
                for (const CoverageItem& item : missing->uncommitted_items) {
                    CHECK(item.disposition ==
                          CoverageDisposition::Unaccounted);
                    CHECK(item.reason == UnaccountedReason::PassFailed);
                    CHECK(item.owner !=
                          age::engine::codegen::Owner::Unknown);
                    CHECK(item.disposer.empty());
                }
            }
        } else {
            CHECK(false);
        }
    }

    // Sidecar: test profile overload exposes B3 pass_group/input_domain; the
    // product default call (null profile) keeps canonical B3 N/A metadata.
    {
        BarrierSidecarInput input;
        input.inputs.asset_sha256 = "test";
        input.inputs.module_id = 1;
        input.inputs.module_id_role = "test-fixture";
        input.inputs.closure_unique_roots = 1;
        input.inputs.closure_sha256 = "test";
        std::string json;
        std::string error;
        CHECK(age::engine::codegen::serialize_barrier_sidecar(input, &json,
                                                              &error));
        const std::size_t b3 = json.find("\"id\": \"B3\"");
        CHECK(b3 != std::string::npos);
        if (b3 != std::string::npos) {
            const std::string window = json.substr(b3, 700);
            CHECK(contains_text(window, "\"pass_group\": []"));
            CHECK(contains_text(window, "no P2/Composite pass in the pipeline"));
            CHECK(contains_text(window, "no P2/Composite pass in the M1b pipeline"));
        }
    }
    {
        BarrierSidecarInput input;
        input.inputs.asset_sha256 = "test";
        input.inputs.module_id = 1;
        input.inputs.module_id_role = "test-fixture";
        input.inputs.closure_unique_roots = 1;
        input.inputs.closure_sha256 = "test";
        SidecarGenerationObservation generation;
        generation.root_ea = contract_fn;
        generation.function_ea = contract_fn;
        generation.ledger =
            age::engine::codegen::snapshot_ledger(contract_ledger);
        input.generations = {generation};
        std::string json;
        std::string error;
        CHECK(age::engine::codegen::serialize_barrier_sidecar(
            input, &json, &error, &profile));
        const std::size_t b3 = json.find("\"id\": \"B3\"");
        CHECK(b3 != std::string::npos);
        if (b3 != std::string::npos) {
            const std::string window = json.substr(b3, 900);
            CHECK(contains_text(window,
                                "\"pass_group\": [\"P2.IdiomRewrites\"]"));
            CHECK(contains_text(window,
                                "P2 pass-input Action nodes (test-only B3 domain)"));
        }
        // Product canonical call (null profile) on the same data still shows
        // canonical B3 metadata.
        std::string product_json;
        CHECK(age::engine::codegen::serialize_barrier_sidecar(
            input, &product_json, &error));
        const std::size_t product_b3 = product_json.find("\"id\": \"B3\"");
        CHECK(product_b3 != std::string::npos);
        if (product_b3 != std::string::npos) {
            const std::string window = product_json.substr(product_b3, 700);
            CHECK(contains_text(window, "\"pass_group\": []"));
            CHECK(contains_text(window,
                                "no P2/Composite pass in the pipeline"));
        }
    }
}

}  // namespace

int main() {
    test_ir_shapes_and_predicates();
    test_stage1_xor_sub_b3_and_invalidation();
    test_stage2_initial_action_and_helper_positive();
    test_initial_action_preflight_and_profile_mismatch();
    test_p2_missing_and_per_node_semantics();
    test_flags_live_rejection_pipeline();
    test_finalizer_failure_contract();
    test_p6_v2_zero_negative_and_p7_zero_flags_live();
    test_b3_contract_fixture_and_sidecar_profile();
    if (g_failures != 0) {
        std::fprintf(stderr, "m4_idiom_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m4_idiom_probe: %d checks passed\n", g_checks);
    return 0;
}
