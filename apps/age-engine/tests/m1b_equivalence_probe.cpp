// Module 03 M1b-1c equivalent-output hard gate (pure synthetic fixtures).
//
// This probe is the M1b-1c zero-diff gate (design §7.1 M-4/M-7/M8): the old
// generate_function (still the product path with the single old CfgEmitter) is
// the oracle and the test-only lower_via_action candidate body runs the full
// P1 -> P4 -> P3 -> P5 -> A1 -> P6 -> P7 pipeline. Every fixture compares the
// full LeafCodegenResult (symbol/declaration/definition bytes), the full
// Diagnostic fields (code/form/reason/fn_ea/insn_ea/mnemonic and the rest),
// failure atomicity (*out untouched on failure, *diagnostic untouched on
// success) and the first-failure order for multi-fault inputs.
//
// Also covers:
//   - the P5 full sequence and P5 failure gate (L-2/P6 L-6);
//   - P7 reachable error diagnostics with mnemonic filling (L-3/L-7);
//   - the P7-only gate harness over a hand-built legal plan (L-4) and direct
//     lowerer contradictory-plan fail-closed checks;
//   - direct CfgEmitter fixture migration paths (M8): old direct emitter vs
//     P1 -> P4 -> P3 -> A1 -> P6 -> P7 with the same binding/config; the old
//     fixture expected bytes stay identical.
//
// Synthetic bytes only; no AGE asset, no real EA, no aggregate count pins, no
// mutation. The old emitter/generate_function are only the test oracle here.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_lowering.h"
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
#include "codegen/action_generate_candidate.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_flags.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/analysis_projection.h"
#include "codegen/barrier_ledger.h"
#include "codegen/call_plan.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/cfg_emitter.h"
#include "codegen/emit_util.h"
#include "codegen/function_codegen.h"
#include "codegen/function_identity.h"
#include "codegen/generation_entry.h"
#include "codegen/generation_validation.h"
#include "codegen/helper_catalog.h"
#include "codegen/out_model.h"
#include "codegen/out_writer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "eh/eh_emit_plan.h"
#include "threads/frame_plan.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::AbiLoweringError;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::EcxRole;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::HostAbiContract;
using age::engine::abi::HostSignature;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::ActionLowerer;
using age::engine::codegen::ActionLoweringFlags;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisSubmission;
using age::engine::codegen::BarrierId;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallResolutionError;
using age::engine::codegen::CallResolutionInputs;
using age::engine::codegen::CfgEmitError;
using age::engine::codegen::CfgEmitErrorKind;
using age::engine::codegen::CfgEmitter;
using age::engine::codegen::CfgEmitterConfig;
using age::engine::codegen::CfgFlagsPlan;
using age::engine::codegen::CfgLocalSlot;
using age::engine::eh::EhEmitPlan;
using age::engine::eh::EhEmitSite;
using age::engine::eh::EhEmitSiteKind;
using age::engine::threads::FramePlan;
using age::engine::threads::FrameSlot;
using age::engine::threads::FrameSlotKind;
using age::engine::threads::FrameSlotPurpose;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::FunctionLoweringBindingConfig;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::Gpr32;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::HelperId;
using age::engine::codegen::IrKind;
using age::engine::codegen::IterationKind;
using age::engine::codegen::IterationSpec;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::LoweringDecision;
using age::engine::codegen::LoweringError;
using age::engine::codegen::LoweringErrorKind;
using age::engine::codegen::LoweringKind;
using age::engine::codegen::LoweringLocalSlot;
using age::engine::codegen::make_m1a_helper_catalog;
using age::engine::codegen::make_m1b_terminal_set;
using age::engine::codegen::make_plan_view;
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
using age::engine::codegen::P7TerminalSet;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::Scope;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;
using age::engine::codegen::analysis_value_type_matches;
using age::engine::codegen::build_action_lowering_flags;
using age::engine::codegen::build_function_lowering_binding;
using age::engine::codegen::extract_actions_m1a;
using age::engine::codegen::generated_function_symbol;
using age::engine::codegen::kPassA1ActionAnalyses;
using age::engine::codegen::kPassP1MachineToAction;
using age::engine::codegen::kPassP3PlanBinding;
using age::engine::codegen::kPassP4CallResolution;
using age::engine::codegen::kPassP5EffectValidation;
using age::engine::codegen::kPassP6HelperSelection;
using age::engine::codegen::kPassP7CppLowering;
using age::engine::codegen::kM1bTerminalSetVersion;
using age::engine::codegen::lower_via_action;
using age::engine::codegen::lowering_error_to_pass_diagnostic;
using age::engine::codegen::out::CommentLine;
using age::engine::codegen::out::RenderedFunction;
using age::engine::codegen::out::write_function;
namespace action = age::engine::codegen::action;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::NodeId;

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

LeafCodegenResult make_sentinel_result() {
    LeafCodegenResult result;
    result.symbol = "SENTINEL_SYMBOL";
    result.declaration = "SENTINEL_DECL";
    result.definition = "SENTINEL_DEF";
    return result;
}

bool result_is_sentinel(const LeafCodegenResult& result) {
    return result.symbol == "SENTINEL_SYMBOL" &&
           result.declaration == "SENTINEL_DECL" &&
           result.definition == "SENTINEL_DEF";
}

Diagnostic make_sentinel_diagnostic() {
    Diagnostic diagnostic;
    diagnostic.schema_version = 777u;
    diagnostic.phase = "SENTINEL_PHASE";
    diagnostic.code = "SENTINEL_CODE";
    diagnostic.severity = "SENTINEL_SEVERITY";
    diagnostic.module = "SENTINEL_MODULE";
    diagnostic.fn_ea = 0x11111111u;
    diagnostic.insn_ea = 0x22222222u;
    diagnostic.mnemonic = "SENTINEL_MNEMONIC";
    diagnostic.form = "SENTINEL_FORM";
    diagnostic.reason = "SENTINEL_REASON";
    diagnostic.candidates = {"SENTINEL_CANDIDATE_0",
                             "SENTINEL_CANDIDATE_1"};
    diagnostic.report_anchor = "SENTINEL_ANCHOR";
    return diagnostic;
}

bool diagnostic_is_sentinel(const Diagnostic& diagnostic) {
    return diagnostic.schema_version == 777u &&
           diagnostic.phase == "SENTINEL_PHASE" &&
           diagnostic.code == "SENTINEL_CODE" &&
           diagnostic.severity == "SENTINEL_SEVERITY" &&
           diagnostic.module == "SENTINEL_MODULE" &&
           diagnostic.fn_ea == std::optional<guest_ea>(0x11111111u) &&
           diagnostic.insn_ea == std::optional<guest_ea>(0x22222222u) &&
           diagnostic.mnemonic ==
               std::optional<std::string>("SENTINEL_MNEMONIC") &&
           diagnostic.form == std::optional<std::string>("SENTINEL_FORM") &&
           diagnostic.reason == "SENTINEL_REASON" &&
           diagnostic.candidates ==
               std::vector<std::string>{"SENTINEL_CANDIDATE_0",
                                        "SENTINEL_CANDIDATE_1"} &&
           diagnostic.report_anchor == "SENTINEL_ANCHOR";
}

bool same_result(const LeafCodegenResult& a, const LeafCodegenResult& b) {
    return a.symbol == b.symbol && a.declaration == b.declaration &&
           a.definition == b.definition;
}

bool same_diagnostic(const Diagnostic& a, const Diagnostic& b) {
    return a.schema_version == b.schema_version && a.phase == b.phase &&
           a.code == b.code && a.severity == b.severity &&
           a.module == b.module && a.fn_ea == b.fn_ea &&
           a.insn_ea == b.insn_ea && a.mnemonic == b.mnemonic &&
           a.form == b.form && a.reason == b.reason &&
           a.candidates == b.candidates &&
           a.report_anchor == b.report_anchor;
}

void print_diagnostic(const char* label, const Diagnostic& d) {
    std::fprintf(stderr,
                 "  %s: code=%s form=%s reason=%s fn=%s insn=%s mnem=%s\n",
                 label, d.code.c_str(),
                 d.form.has_value() ? d.form->c_str() : "<none>",
                 d.reason.c_str(),
                 d.fn_ea.has_value() ? "set" : "null",
                 d.insn_ea.has_value() ? "set" : "null",
                 d.mnemonic.has_value() ? d.mnemonic->c_str() : "<none>");
}

void print_result_diff(const char* label, const LeafCodegenResult& old_result,
                       const LeafCodegenResult& new_result) {
    std::fprintf(stderr, "FAIL %s: candidate result differs from oracle\n",
                 label);
    if (old_result.symbol != new_result.symbol) {
        std::fprintf(stderr, "  symbol: old=%s new=%s\n",
                     old_result.symbol.c_str(), new_result.symbol.c_str());
    }
    if (old_result.declaration != new_result.declaration) {
        std::fprintf(stderr, "  declaration: old=%s new=%s\n",
                     old_result.declaration.c_str(),
                     new_result.declaration.c_str());
    }
    if (old_result.definition != new_result.definition) {
        std::fprintf(stderr, "  old definition (%zu bytes):\n<<<\n%s\n>>>\n",
                     old_result.definition.size(),
                     old_result.definition.c_str());
        std::fprintf(stderr, "  new definition (%zu bytes):\n<<<\n%s\n>>>\n",
                     new_result.definition.size(),
                     new_result.definition.c_str());
    }
}

bool analyze_whole(const Bytes& bytes, guest_ea ea, FunctionAnalysis* analysis) {
    Diagnostic diagnostic;
    if (!age::engine::codegen::analyze_function(bytes_span(bytes), ea, analysis,
                                                 &diagnostic)) {
        std::fprintf(stderr, "analyze failed at 0x%08x: %s %s\n",
                     static_cast<unsigned>(ea), diagnostic.code.c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

bool analyze_entry(const FunctionEntry& entry, const Bytes& bytes,
                   FunctionAnalysis* analysis, Diagnostic* diagnostic) {
    return age::engine::codegen::analyze_function(
        bytes_span(bytes), entry.ea,
        std::span<const CodeRange>(entry.ranges.data(), entry.ranges.size()),
        analysis, diagnostic);
}

GuestAbi make_abi_offsets(const std::vector<u16>& stack_offs, RegSet writes,
                          CleanupOwner owner, u16 ret_imm) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = static_cast<u16>(stack_offs.size());
    u16 index = 0;
    for (u16 off : stack_offs) {
        GuestParam p;
        p.index = index++;
        p.cls = AbiClass::I32;
        p.size = 4;
        p.is_this = false;
        p.loc.kind = Location::Kind::Stack;
        p.loc.reg = Reg::NONE;
        p.loc.reg_hi = Reg::NONE;
        p.loc.reg_width = 32;
        p.loc.stack_off = off;
        p.loc.size = 4;
        abi.params.push_back(p);
    }
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = owner;
    abi.cleanup.ret_imm_bytes = ret_imm;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = writes;
    return abi;
}

GuestAbi make_reg_param_abi(Reg reg, RegSet writes, CleanupOwner owner,
                            u16 ret_imm) {
    GuestAbi abi = make_abi_offsets({}, writes, owner, ret_imm);
    GuestParam p;
    p.index = 0;
    p.cls = AbiClass::I32;
    p.size = 4;
    p.is_this = false;
    p.loc.kind = Location::Kind::Reg;
    p.loc.reg = reg;
    p.loc.reg_hi = Reg::NONE;
    p.loc.reg_width = 32;
    p.loc.size = 4;
    abi.params.push_back(p);
    abi.params_count = 1;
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

bool resolve_plans(const FunctionEntry& caller,
                   const FunctionAnalysis& analysis,
                   const FunctionTable& table,
                   std::vector<CallEmitPlan>* plans) {
    CallResolutionInputs inputs{caller, analysis, table};
    CallResolutionError error;
    if (!age::engine::codegen::resolve_call_plans(inputs, plans, &error)) {
        std::fprintf(stderr, "resolver failed: %s\n", error.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

bool make_direct_binding(const FunctionAnalysis& analysis,
                         const GuestAbi& abi, const HostSignature& host,
                         const std::string& symbol,
                         const std::string& fn_name,
                         const std::vector<CommentLine>& comments,
                         FunctionLoweringBinding* out);

// Compare the old product generate_function (oracle) and the candidate
// lower_via_action on the exact same inputs: full result bytes, full diagnostic
// fields, failure atomicity and optional expected first-failure identity.
void compare_generation(const FunctionEntry& entry,
                        const FunctionAnalysis& analysis,
                        const GenerateInputs& inputs, const char* label,
                        const char* expect_code = nullptr,
                        const char* expect_form = nullptr,
                        const char* expect_mnemonic = nullptr) {
    LeafCodegenResult old_out = make_sentinel_result();
    LeafCodegenResult new_out = make_sentinel_result();
    Diagnostic old_diag = make_sentinel_diagnostic();
    Diagnostic new_diag = make_sentinel_diagnostic();
    const bool old_ok =
        age::engine::codegen::generate_function(entry, analysis, inputs,
                                                &old_out, &old_diag);
    const bool new_ok =
        lower_via_action(entry, analysis, inputs, &new_out, &new_diag);
    CHECK(old_ok == new_ok);
    if (old_ok != new_ok) {
        std::fprintf(stderr, "FAIL %s: old_ok=%d new_ok=%d\n", label,
                     static_cast<int>(old_ok), static_cast<int>(new_ok));
        if (!old_ok) {
            print_diagnostic("old", old_diag);
        }
        if (!new_ok) {
            print_diagnostic("new", new_diag);
        }
        return;
    }
    // No expected failure given => this is a success fixture; both must
    // succeed (not merely fail identically).
    if (expect_code == nullptr && !old_ok) {
        std::fprintf(stderr, "FAIL %s: success fixture failed\n", label);
        print_diagnostic("old", old_diag);
        ++g_failures;
        return;
    }
    // L-1: a fixture that declares an expected failure must actually fail in
    // both the oracle and the candidate. Without this check a fixture that
    // accidentally became a success would be compared on the success path and
    // silently lose its expected code/form/mnemonic coverage.
    if (expect_code != nullptr) {
        CHECK(!old_ok);
        CHECK(!new_ok);
        if (old_ok || new_ok) {
            std::fprintf(stderr,
                         "FAIL %s: failure fixture unexpectedly succeeded\n",
                         label);
            print_diagnostic("old", old_diag);
            print_diagnostic("new", new_diag);
            ++g_failures;
            return;
        }
    }
    if (old_ok) {
        if (!same_result(old_out, new_out)) {
            print_result_diff(label, old_out, new_out);
            ++g_failures;
        }
        CHECK(!old_out.symbol.empty());
        CHECK(diagnostic_is_sentinel(old_diag));
        CHECK(diagnostic_is_sentinel(new_diag));
        return;
    }
    CHECK(result_is_sentinel(old_out));
    CHECK(result_is_sentinel(new_out));
    if (!same_diagnostic(old_diag, new_diag)) {
        std::fprintf(stderr, "FAIL %s: candidate diagnostic differs\n", label);
        print_diagnostic("old", old_diag);
        print_diagnostic("new", new_diag);
        ++g_failures;
    }
    if (expect_code != nullptr) {
        if (old_diag.code != expect_code ||
            !old_diag.form.has_value() ||
            *old_diag.form != expect_form) {
            std::fprintf(stderr,
                         "FAIL %s: fixture expected %s/%s, got %s/%s\n", label,
                         expect_code, expect_form, old_diag.code.c_str(),
                         old_diag.form.has_value() ? old_diag.form->c_str()
                                                   : "<none>");
            print_diagnostic("old", old_diag);
            ++g_failures;
        }
    }
    if (expect_mnemonic != nullptr) {
        if (old_diag.mnemonic !=
            std::optional<std::string>(expect_mnemonic)) {
            std::fprintf(stderr,
                         "FAIL %s: fixture expected mnemonic %s, got %s\n",
                         label, expect_mnemonic,
                         old_diag.mnemonic.has_value()
                             ? old_diag.mnemonic->c_str()
                             : "<none>");
            ++g_failures;
        }
    }
}

std::shared_ptr<const FunctionAnalysis> share_analysis(
    const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

std::shared_ptr<const PolicySnapshot> default_policy() {
    return std::make_shared<const PolicySnapshot>(PolicySnapshot{});
}

std::shared_ptr<const P7TerminalSet> m1b_terminal() {
    return std::make_shared<const P7TerminalSet>(make_m1b_terminal_set());
}

std::shared_ptr<const PlanView> empty_plans(guest_ea function_ea) {
    return std::make_shared<const PlanView>(
        make_plan_view(function_ea,
                       std::make_shared<const PlanBundle>(PlanBundle{})));
}

PipelineInputs base_inputs(const FunctionAnalysis& analysis,
                           std::shared_ptr<const PlanView> plans = nullptr) {
    PipelineInputs inputs;
    inputs.machine = share_analysis(analysis);
    inputs.helpers = std::make_shared<const HelperCatalog>(
        make_m1a_helper_catalog());
    inputs.policy = default_policy();
    if (plans != nullptr) {
        inputs.plans = std::move(plans);
    } else {
        inputs.plans = std::make_shared<const PlanView>(PlanView{});
    }
    inputs.terminal_set = m1b_terminal();
    return inputs;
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

// ---------------------------------------------------------------------------
// Test-only passes for the P7-only gate harness / ReadAudit negative.
// ---------------------------------------------------------------------------
class PublishLoweringPlanPass final : public Pass {
public:
    explicit PublishLoweringPlanPass(ActionLoweringPlan plan)
        : plan_(std::move(plan)) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.Eq.PublishPlan";
        manifest.scope = Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = IterationSpec{IterationKind::Once, 0};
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
                {age::engine::codegen::InputKind::Action,
                 age::engine::codegen::InputKind::Machine,
                 age::engine::codegen::InputKind::HelperCatalog,
                 age::engine::codegen::InputKind::Policy},
                &stamp, &error)) {
            result.ok = false;
            PassDiagnostic diagnostic;
            diagnostic.code = "t.eq.publish_plan";
            diagnostic.form = "test";
            diagnostic.reason =
                action == nullptr ? "missing action" : error;
            diagnostic.pass = "T.Eq.PublishPlan";
            result.diagnostics.push_back(std::move(diagnostic));
            return result;
        }
        AnalysisSubmission submission;
        submission.id = age::engine::codegen::AnalysisIdentity{
            AnalysisId::ActionLoweringPlan,
            UnitId{UnitKind::Function, 0, action->function_ea}};
        submission.stamp = std::move(stamp);
        submission.value =
            std::make_shared<const ActionLoweringPlan>(plan_);
        result.ok = true;
        result.published_analyses.push_back(std::move(submission));
        return result;
    }

private:
    ActionLoweringPlan plan_;
};

// A pass that reads view.plans() without declaring a Plan requirement.
class UndeclaredPlanReadPass final : public Pass {
public:
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.Eq.UndeclaredPlanRead";
        manifest.scope = Scope::Function;
        manifest.kind = PassKind::Validate;
        manifest.iteration = IterationSpec{IterationKind::Once, 0};
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        manifest.reads_ir = {};
        manifest.owner = Owner::Module03;
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        const PlanView* plans = view.plans();
        result.ok = plans != nullptr;
        if (plans == nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = "t.eq.plan_read";
            diagnostic.form = "test";
            diagnostic.reason = "plan read was rejected";
            diagnostic.pass = "T.Eq.UndeclaredPlanRead";
            result.diagnostics.push_back(std::move(diagnostic));
        }
        return result;
    }
};

// ---------------------------------------------------------------------------
// Plan/ABI fixtures copied from the contract probe for multi-fault ordering.
// ---------------------------------------------------------------------------
struct ByteBuilder {
    explicit ByteBuilder(guest_ea base_ea) : base(base_ea) {}
    guest_ea ea() const {
        return static_cast<guest_ea>(base + static_cast<guest_ea>(code.size()));
    }
    void emit(std::initializer_list<u8> bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    }
    void le32(u32 value) {
        code.push_back(static_cast<u8>(value & 0xFFu));
        code.push_back(static_cast<u8>((value >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((value >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    }
    guest_ea base = 0;
    Bytes code;
};

struct EhFixture {
    Bytes code;
    guest_ea entry = 0;
    guest_ea esp_capture_ea = 0;
    guest_ea end = 0;
};

EhFixture make_eh_fixture(guest_ea entry) {
    EhFixture f;
    f.entry = entry;
    ByteBuilder a(entry);
    a.emit({0x55});                  // push ebp
    a.emit({0x8B, 0xEC});            // mov ebp,esp
    a.emit({0x6A, 0xFF});            // push -1
    a.emit({0x68});
    a.le32(0x004B0000u);             // push handler imm32
    a.emit({0x64, 0x8B, 0x0D, 0, 0, 0, 0});  // mov ecx,fs:[0]
    a.emit({0x51});                  // push ecx (saved fs chain)
    a.emit({0x83, 0xEC, 0x10});      // sub esp,0x10
    a.emit({0x8B, 0x15, 0x68, 0x9A, 0x55, 0x00});  // mov edx,[cookie]
    a.emit({0x33, 0xD5});            // xor edx,ebp
    a.emit({0x89, 0x55, 0xEC});      // mov [ebp-0x14],edx
    a.emit({0x8D, 0x4D, 0xF4});      // lea ecx,[ebp-0xC]
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    f.esp_capture_ea = a.ea();
    a.emit({0x89, 0x65, 0xF0});      // mov [ebp-0x10],esp
    a.emit({0x8B, 0xC3});            // mov eax,ebx (undefined EBX)
    a.emit({0x8B, 0x4D, 0xF4});      // mov ecx,[ebp-0xC]
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    a.emit({0x8B, 0xE5});            // mov esp,ebp
    a.emit({0x5D});                  // pop ebp
    a.emit({0xC3});                  // ret
    f.end = a.ea();
    f.code = std::move(a.code);
    return f;
}

EhEmitPlan make_eh_plan(const FunctionEntry& entry,
                        const FunctionAnalysis& analysis) {
    EhEmitPlan plan;
    plan.entry_bound = true;
    plan.function_entry_ea = entry.ea;
    plan.complete = true;
    auto add_site = [&plan](guest_ea ea, EhEmitSiteKind kind) {
        if (ea == 0) {
            return;
        }
        EhEmitSite site;
        site.ea = ea;
        site.kind = kind;
        plan.sites.push_back(site);
    };
    const auto& prologue = analysis.facts.eh_region.prologue;
    add_site(prologue.push_minus_one_ea,
             EhEmitSiteKind::ProloguePushMinusOne);
    add_site(prologue.push_handler_ea, EhEmitSiteKind::ProloguePushHandler);
    add_site(prologue.fs0_read_ea, EhEmitSiteKind::PrologueFs0Read);
    add_site(prologue.fs0_push_ea,
             EhEmitSiteKind::ProloguePushSavedFsChain);
    add_site(prologue.node_lea_ea, EhEmitSiteKind::PrologueNodeLea);
    add_site(prologue.fs0_write_ea, EhEmitSiteKind::PrologueFs0Write);
    add_site(prologue.esp_capture_ea, EhEmitSiteKind::PrologueEspCapture);
    return plan;
}

FramePlan make_frame_plan(guest_ea function_ea) {
    FramePlan plan;
    plan.function_ea = function_ea;
    plan.extent.lo = -16;
    plan.extent.hi = 0;
    plan.handle_offset = 16;
    plan.host_frame_bytes = 16;
    return plan;
}

// ---------------------------------------------------------------------------
// Full-pipeline success fixtures (old generate_function vs candidate).
// ---------------------------------------------------------------------------
void test_success_fixtures() {
    // Simple immediate write + return (no call, no flags).
    {
        const guest_ea ea = 0x71000000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts = age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "simple_immediate");
            }
        }
    }
    // Direct call with two push args and add esp,8 cleanup.
    {
        const guest_ea caller_ea = 0x71001000u;
        const guest_ea target_ea = 0x71002000u;
        const Bytes caller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                              0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x0F,
                              0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
        const Bytes target = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                              0x45, 0x0C, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(caller, caller_ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, target_ea, target.size(),
                make_abi_offsets({0, 4}, RegSet::of(Reg::EAX),
                                 CleanupOwner::Caller, 0)));
            CHECK(insert_entry(
                table, caller_ea, caller.size(),
                make_abi_offsets({0, 4}, facts.exit_writes,
                                 CleanupOwner::Caller, 0)));
            const FunctionEntry* caller_entry = table.find_by_ea(caller_ea);
            CHECK(caller_entry != nullptr);
            if (caller_entry != nullptr) {
                std::vector<CallEmitPlan> plans;
                if (resolve_plans(*caller_entry, analysis, table, &plans)) {
                    GenerateInputs inputs;
                    inputs.calls = std::span<const CallEmitPlan>(plans);
                    compare_generation(*caller_entry, analysis, inputs,
                                       "call_cleanup");
                }
            }
        }
    }
    // Body sub esp (structural no-op; P3 ExplicitDrop) plus a return.
    {
        const guest_ea ea = 0x71003000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0xB8,
                            0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "body_sub_esp");
            }
        }
    }
    // Callee cleanup ret imm (ret 4) with one stack parameter.
    {
        const guest_ea ea = 0x71004000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D,
                            0xC2, 0x04, 0x00};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, ea, code.size(),
                make_abi_offsets({0}, facts.exit_writes, CleanupOwner::Callee,
                                 4)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "ret_imm_callee");
            }
        }
    }
    // Explicit Nop (old emitter no-op; P6 ExplicitDrop(Nop)).
    {
        const guest_ea ea = 0x71004500u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x90, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "nop_noop");
            }
        }
    }
    // 8-bit compound read/write with a local slot (low/high registers).
    {
        const guest_ea ea = 0x71005000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                            0x4D, 0x0C, 0x89, 0xC3, 0x89, 0x5D, 0xFC,
                            0x88, 0x5D, 0xFC, 0x88, 0x7D, 0xFC, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, ea, code.size(),
                make_abi_offsets({0, 4}, facts.exit_writes,
                                 CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "byte_local_compound");
            }
        }
    }
    // Zeroing idioms xor r,r and sub r,r.
    {
        const guest_ea ea = 0x71006000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x33, 0xC0, 0x2B,
                            0xC9, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "zeroing_idioms");
            }
        }
    }
    // Loop / branch: mov eax,0; L: inc eax; cmp eax,5; jl L; ret.
    {
        const guest_ea ea = 0x71007000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00,
                            0x00, 0x40, 0x83, 0xF8, 0x05, 0x7C, 0xFA,
                            0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "loop_branch");
            }
        }
    }
    // General Sbb (different registers) and Shr with flag consumers.
    {
        const guest_ea ea = 0x71008000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                            0x4D, 0x0C, 0x8B, 0x55, 0x10, 0x39, 0xC8,
                            0x19, 0xD0, 0xC1, 0xE8, 0x03, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, ea, code.size(),
                make_abi_offsets({0, 4, 8}, facts.exit_writes,
                                 CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "general_sbb_shr");
            }
        }
    }
    // General 32-bit store (MemWr32 helper).
    {
        const guest_ea ea = 0x71009000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0xB8,
                            0x78, 0x56, 0x34, 0x12, 0x89, 0x01, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({0}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "general_store_wr32");
            }
        }
    }
    // Register parameter ABI (ECX) with mov eax,ecx + inc eax.
    {
        const guest_ea ea = 0x7100A000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0x40, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_reg_param_abi(
                                   Reg::ECX, facts.exit_writes,
                                   CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "reg_param_ecx");
            }
        }
    }
    // Imm32 call plan source.
    {
        const guest_ea ea = 0x7100B000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x6A, 0x05, 0xE8, 0x02,
                            0x00, 0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CallEmitPlan plan;
                plan.call_ea = ea + 5;
                plan.host_symbol =
                    "age::engine::generated::lift_fn_1_" +
                    age::engine::codegen::detail::format_ea(ea + 0x0C)
                        .substr(2);
                age::engine::codegen::CallArgSource arg;
                arg.kind = age::engine::codegen::CallArgSource::Kind::Imm32;
                arg.imm = 5;
                arg.push_ea = ea + 3;
                plan.args = {arg};
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&plan, 1);
                compare_generation(*entry, analysis, inputs, "call_imm32");
            }
        }
    }
    // Reg (F2a ECX) call plan source.
    {
        const guest_ea ea = 0x7100C000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xE8, 0x02, 0x00, 0x00,
                            0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_reg_param_abi(
                                   Reg::ECX, facts.exit_writes,
                                   CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CallEmitPlan plan;
                plan.call_ea = ea + 3;
                plan.host_symbol =
                    "age::engine::generated::lift_fn_1_" +
                    age::engine::codegen::detail::format_ea(ea + 0x0A)
                        .substr(2);
                age::engine::codegen::CallArgSource arg;
                arg.kind = age::engine::codegen::CallArgSource::Kind::Reg;
                arg.gpr = Gpr32::Ecx;
                arg.push_ea = 0;
                plan.args = {arg};
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&plan, 1);
                compare_generation(*entry, analysis, inputs, "call_reg_ecx");
            }
        }
    }
    // Direct call with no arguments and no cleanup.
    {
        const guest_ea caller_ea = 0x7100D000u;
        const guest_ea target_ea = caller_ea + 0x100u;
        const Bytes caller = {0x55, 0x8B, 0xEC, 0xE8, 0xF8, 0x00, 0x00,
                              0x00, 0x5D, 0xC3};
        const Bytes target = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                              0x45, 0x0C, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(caller, caller_ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, target_ea, target.size(),
                make_abi_offsets({}, RegSet::of(Reg::EAX),
                                 CleanupOwner::Caller, 0)));
            CHECK(insert_entry(table, caller_ea, caller.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                std::vector<CallEmitPlan> plans;
                if (resolve_plans(*entry, analysis, table, &plans)) {
                    GenerateInputs inputs;
                    inputs.calls = std::span<const CallEmitPlan>(plans);
                    compare_generation(*entry, analysis, inputs,
                                       "call_no_cleanup");
                }
            }
        }
    }
    // All 14 supported Jcc conditions with flag consumers (CF/ZF/SF/OF).
    {
        const std::vector<u8> condition_opcodes = {
            0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78,
            0x79, 0x70, 0x71, 0x7C, 0x7D, 0x7E, 0x7F};
        for (u8 opcode : condition_opcodes) {
            const guest_ea ea = 0x7100E000u + (opcode << 4);
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                                0x4D, 0x0C, 0x39, 0xC8, opcode, 0x05, 0xB8,
                                0x00, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00,
                                0x00, 0x00, 0x5D, 0xC3};
            FunctionAnalysis analysis;
            if (!analyze_whole(code, ea, &analysis)) {
                continue;
            }
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({0, 4}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "jcc_condition_family");
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Full-pipeline failure / multi-fault fixtures.
// ---------------------------------------------------------------------------
void test_failure_and_multifault_fixtures() {
    // out null is the very first entry failure (with other faults present).
    {
        const guest_ea ea = 0x72000000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionEntry bad = *entry;
                bad.abi_id = 0;
                FunctionAnalysis bad_analysis = analysis;
                bad_analysis.function_ea = ea + 2;
                Diagnostic old_diag = make_sentinel_diagnostic();
                Diagnostic new_diag = make_sentinel_diagnostic();
                CHECK(!age::engine::codegen::generate_function(
                    bad, bad_analysis, GenerateInputs{}, nullptr, &old_diag));
                CHECK(!lower_via_action(bad, bad_analysis, GenerateInputs{},
                                        nullptr, &new_diag));
                CHECK(same_diagnostic(old_diag, new_diag));
                CHECK(old_diag.code == "gen.form_unsupported");
                CHECK(old_diag.form ==
                      std::optional<std::string>("function_result"));
            }
        }
    }
    // Entry ABI identity (bad abi_id) wins over identity + plan faults.
    {
        const guest_ea ea = 0x72001000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionEntry bad = *entry;
                bad.abi_id = 0;
                FunctionAnalysis bad_analysis = analysis;
                bad_analysis.function_ea = ea + 2;
                CallEmitPlan bogus;
                bogus.call_ea = ea + 0x40;
                bogus.host_symbol = "bad";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&bogus, 1);
                compare_generation(bad, bad_analysis, inputs,
                                   "autofault_abi_identity", "gen.abi_missing",
                                   "function_abi");
            }
        }
    }
    // Caller ABI ret-imm mismatch wins over plan + validation faults.
    {
        const guest_ea ea = 0x72002000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionEntry bad = *entry;
                bad.abi.cleanup.ret_imm_bytes = 4;
                CallEmitPlan bogus;
                bogus.call_ea = ea + 0x40;
                bogus.host_symbol = "bad";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&bogus, 1);
                inputs.validation.whole.entry_live_in = RegSet::of(Reg::EBX);
                compare_generation(bad, analysis, inputs,
                                   "autofault_caller_ret_imm",
                                   "gen.layout_mismatch", "function_ret_imm");
            }
        }
    }
    // Identity mismatch wins over plan/validation faults.
    {
        const guest_ea ea = 0x72003000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis bad = analysis;
                bad.function_ea = ea + 2;
                CallEmitPlan bogus;
                bogus.call_ea = ea + 0x40;
                bogus.host_symbol = "bad";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&bogus, 1);
                compare_generation(*entry, bad, inputs,
                                   "autofault_identity",
                                   "gen.layout_mismatch", "function_identity");
            }
        }
    }
    // Window mismatch wins over plan/validation faults.
    {
        const guest_ea ea = 0x72004000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis bad = analysis;
                bad.normal_ranges[0].end -= 1u;
                CallEmitPlan bogus;
                bogus.call_ea = ea + 0x40;
                bogus.host_symbol = "bad";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&bogus, 1);
                compare_generation(*entry, bad, inputs,
                                   "autofault_window", "gen.layout_mismatch",
                                   "function_window");
            }
        }
    }
    // P4 call-plan mismatch wins over the required FramePlan check.
    {
        const guest_ea ea = 0x72005000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CallEmitPlan bogus;
                bogus.call_ea = ea + 0x40;
                bogus.host_symbol = "bad";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&bogus, 1);
                compare_generation(*entry, analysis, inputs,
                                   "multifault_p4_before_frame",
                                   "gen.call_plan_mismatch",
                                   "function_call_plan");
            }
        }
    }
    // Frame-plan failure wins over validation failure.
    {
        const guest_ea ea = 0x72006000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x88, 0x44, 0x8D, 0xF0,
                            0x8D, 0x45, 0xFC, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                GenerateInputs inputs;
                inputs.validation.whole.entry_live_in = RegSet::of(Reg::EBX);
                compare_generation(*entry, analysis, inputs,
                                   "multifault_frame_before_validation",
                                   "gen.frame_plan_missing",
                                   "function_frame_plan");
            }
        }
    }
    // FramePlan identity mismatch.
    {
        const guest_ea ea = 0x72007000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FramePlan plan = make_frame_plan(ea + 1u);
                GenerateInputs inputs;
                inputs.frame_plan = &plan;
                compare_generation(*entry, analysis, inputs,
                                   "frame_plan_identity_mismatch",
                                   "gen.frame_plan_mismatch",
                                   "function_frame_plan");
            }
        }
    }
    // EH fixture: missing FramePlan wins over missing EhEmitPlan + validation.
    {
        const guest_ea ea = 0x72008000u;
        const EhFixture fixture = make_eh_fixture(ea);
        FunctionTable table;
        CHECK(insert_entry(table, ea, fixture.code.size(),
                           make_abi_offsets({}, RegSet::of(Reg::EAX),
                                            CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analyze_diag;
            if (analyze_entry(*entry, fixture.code, &analysis,
                              &analyze_diag)) {
                GenerateInputs inputs;
                inputs.validation.whole.entry_live_in = RegSet::of(Reg::EBX);
                compare_generation(*entry, analysis, inputs,
                                   "multifault_eh_frame_missing",
                                   "gen.frame_plan_missing",
                                   "function_frame_plan");
            }
        }
    }
    // P4 call-plan fault wins over frame + EH + validation faults.
    {
        const guest_ea ea = 0x72008500u;
        const EhFixture fixture = make_eh_fixture(ea);
        FunctionTable table;
        CHECK(insert_entry(table, ea, fixture.code.size(),
                           make_abi_offsets({}, RegSet::of(Reg::EAX),
                                            CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analyze_diag;
            if (analyze_entry(*entry, fixture.code, &analysis,
                              &analyze_diag)) {
                CallEmitPlan bogus;
                bogus.call_ea = ea + 0x40;
                bogus.host_symbol = "bad";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&bogus, 1);
                inputs.validation.whole.entry_live_in = RegSet::of(Reg::EBX);
                compare_generation(*entry, analysis, inputs,
                                   "multifault_p4_frame_eh",
                                   "gen.call_plan_mismatch",
                                   "function_call_plan");
            }
        }
    }
    // EH fixture: covering FramePlan + missing EhEmitPlan wins over validation.
    {
        const guest_ea ea = 0x72009000u;
        const EhFixture fixture = make_eh_fixture(ea);
        FunctionTable table;
        CHECK(insert_entry(table, ea, fixture.code.size(),
                           make_abi_offsets({}, RegSet::of(Reg::EAX),
                                            CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analyze_diag;
            if (analyze_entry(*entry, fixture.code, &analysis,
                              &analyze_diag)) {
                FramePlan frame_plan = make_frame_plan(ea);
                FrameSlot node_slot;
                node_slot.ebp_disp = -12;
                node_slot.size_bytes = 4;
                node_slot.kind = FrameSlotKind::Materialized;
                node_slot.purpose = FrameSlotPurpose::EhState;
                frame_plan.materialized.push_back(node_slot);
                FrameSlot esp_slot;
                esp_slot.ebp_disp = -16;
                esp_slot.size_bytes = 4;
                esp_slot.kind = FrameSlotKind::Materialized;
                esp_slot.purpose = FrameSlotPurpose::EspCapture;
                frame_plan.materialized.push_back(esp_slot);
                GenerateInputs inputs;
                inputs.frame_plan = &frame_plan;
                inputs.validation.whole.entry_live_in = RegSet::of(Reg::EBX);
                compare_generation(*entry, analysis, inputs,
                                   "multifault_eh_before_validation",
                                   "gen.eh_emit_plan_missing",
                                   "function_eh_emit_plan");
                // Complete plan missing the canonical ESP capture site.
                EhEmitPlan no_esp = make_eh_plan(*entry, analysis);
                for (auto it = no_esp.sites.begin();
                     it != no_esp.sites.end();) {
                    if (it->ea == fixture.esp_capture_ea &&
                        it->kind ==
                            EhEmitSiteKind::PrologueEspCapture) {
                        it = no_esp.sites.erase(it);
                    } else {
                        ++it;
                    }
                }
                GenerateInputs mismatch_inputs;
                mismatch_inputs.frame_plan = &frame_plan;
                mismatch_inputs.eh_emit_plan = &no_esp;
                compare_generation(*entry, analysis, mismatch_inputs,
                                   "eh_emit_plan_site_mismatch",
                                   "gen.eh_emit_plan_mismatch",
                                   "function_eh_emit_plan");
            }
        }
    }
    // LEA with a covering FramePlan reaches the support gate (before any
    // emitter) after validation passes.
    {
        const guest_ea ea = 0x7200A000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FramePlan plan = make_frame_plan(ea);
                FrameSlot slot;
                slot.ebp_disp = -4;
                slot.size_bytes = 4;
                slot.kind = FrameSlotKind::Materialized;
                slot.purpose = FrameSlotPurpose::AddressTakenLocal;
                plan.materialized.push_back(slot);
                GenerateInputs inputs;
                inputs.frame_plan = &plan;
                compare_generation(*entry, analysis, inputs,
                                   "lea_support_failure",
                                   "gen.form_unsupported", "function_emit");
            }
        }
    }
    // Several support failures + validation success (first is the body push).
    {
        const guest_ea ea = 0x7200B000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x50, 0x66, 0x85,
                            0xC0, 0x8D, 0x45, 0xFC, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_reg_param_abi(
                                   Reg::EAX, facts.exit_writes,
                                   CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FramePlan plan = make_frame_plan(ea);
                FrameSlot slot;
                slot.ebp_disp = -4;
                slot.size_bytes = 4;
                slot.kind = FrameSlotKind::Materialized;
                slot.purpose = FrameSlotPurpose::AddressTakenLocal;
                plan.materialized.push_back(slot);
                GenerateInputs inputs;
                inputs.frame_plan = &plan;
                compare_generation(*entry, analysis, inputs,
                                   "two_support_failures",
                                   "gen.form_unsupported",
                                   "function_structure", "push");
            }
        }
    }
    // Unknown/non-Direct CallSite preserved by P4 reaches the P6 support gate
    // (old support failure diagnostic).
    {
        const guest_ea ea = 0x7200B500u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_reg_param_abi(
                                   Reg::EAX, facts.exit_writes,
                                   CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CallEmitPlan plan;
                plan.call_ea = ea + 3;
                plan.host_symbol = "unused::symbol";
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&plan, 1);
                compare_generation(*entry, analysis, inputs,
                                   "non_direct_callsite_support",
                                   "gen.form_unsupported",
                                   "function_structure", "call");
            }
        }
    }
    // Support failure wins over a later P7 ret-imm error.
    {
        const guest_ea ea = 0x7200C000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00,
                            0x00, 0x50, 0x83, 0xC4, 0x04, 0x5D, 0xC2,
                            0x04, 0x00};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, facts.exit_writes,
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "support_before_lowerer",
                                   "gen.form_unsupported",
                                   "function_structure", "push");
            }
        }
    }
    // Validation failure wins over the support failure.
    {
        const guest_ea ea = 0x7200D000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00,
                            0x00, 0x50, 0x83, 0xC4, 0x04, 0x5D, 0xC2,
                            0x04, 0x00};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX)
                                                         .with(Reg::ECX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "validation_before_support",
                                   "gen.abi_missing",
                                   "function_abi_writes");
            }
        }
    }
    // P7 ret-imm mismatch alone (support + validation pass).
    {
        const guest_ea ea = 0x7200E000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x00, 0x00, 0x00,
                            0x00, 0x5D, 0xC2, 0x04, 0x00};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "p7_ret_imm_mismatch",
                                   "gen.layout_mismatch", "function_ret_imm",
                                   "ret");
            }
        }
    }
    // P4 call-plan missing.
    {
        const guest_ea caller_ea = 0x7200F000u;
        const guest_ea target_ea = 0x7200F100u;
        const Bytes caller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                              0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x00,
                              0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
        const Bytes target = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                              0x45, 0x0C, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(caller, caller_ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, target_ea, target.size(),
                make_abi_offsets({0, 4}, RegSet::of(Reg::EAX),
                                 CleanupOwner::Caller, 0)));
            CHECK(insert_entry(
                table, caller_ea, caller.size(),
                make_abi_offsets({0, 4}, facts.exit_writes,
                                 CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "p4_call_plan_missing",
                                   "gen.call_plan_missing",
                                   "function_call_plan");
            }
        }
    }
    // P7 kCallPlanMissing (plan host symbol not fully qualified).
    {
        const guest_ea caller_ea = 0x72010000u;
        const guest_ea target_ea = 0x72010100u;
        const Bytes caller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                              0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x00,
                              0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
        const Bytes target = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                              0x45, 0x0C, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(caller, caller_ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            FunctionTable table;
            CHECK(insert_entry(
                table, target_ea, target.size(),
                make_abi_offsets({0, 4}, RegSet::of(Reg::EAX),
                                 CleanupOwner::Caller, 0)));
            CHECK(insert_entry(
                table, caller_ea, caller.size(),
                make_abi_offsets({0, 4}, facts.exit_writes,
                                 CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                std::vector<CallEmitPlan> plans;
                if (resolve_plans(*entry, analysis, table, &plans) &&
                    !plans.empty()) {
                    plans[0].host_symbol = "not_fully_qualified";
                    GenerateInputs inputs;
                    inputs.calls = std::span<const CallEmitPlan>(plans);
                    compare_generation(*entry, analysis, inputs,
                                       "p7_call_plan_missing",
                                       "gen.layout_mismatch",
                                       "function_call_plan", "call");
                }
            }
        }
    }
    // P5 validation failures: undefined entry live-in, stack arg unmapped,
    // ABI writes mismatch and F2a Reg call-arg undefined.
    {
        const guest_ea ea = 0x72011000u;
        const Bytes undefined_ebx = {0x55, 0x8B, 0xEC, 0x8B, 0xC3, 0x5D,
                                     0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(undefined_ebx, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, undefined_ebx.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "p5_entry_live_in",
                                   "gen.undef_value_use",
                                   "function_entry_live_in");
            }
        }
    }
    {
        const guest_ea ea = 0x72012000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "p5_stack_arg_unmapped",
                                   "gen.layout_mismatch",
                                   "function_stack_arg");
            }
        }
    }
    {
        const guest_ea ea = 0x72013000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({0}, RegSet::of(Reg::EAX)
                                                          .with(Reg::ECX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                compare_generation(*entry, analysis, GenerateInputs{},
                                   "p5_abi_writes_mismatch",
                                   "gen.abi_missing",
                                   "function_abi_writes");
            }
        }
    }
    {
        const guest_ea ea = 0x72014000u;
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00,
                            0x00, 0xE8, 0x02, 0x00, 0x00, 0x00, 0x5D,
                            0xC3};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            FunctionTable table;
            CHECK(insert_entry(table, ea, code.size(),
                               make_abi_offsets({}, RegSet::of(Reg::EAX),
                                                CleanupOwner::Caller, 0)));
            const FunctionEntry* entry = table.find_by_ea(ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CallEmitPlan plan;
                plan.call_ea = ea + 8;
                plan.host_symbol =
                    "age::engine::generated::lift_fn_1_" +
                    age::engine::codegen::detail::format_ea(ea + 0x0F)
                        .substr(2);
                age::engine::codegen::CallArgSource arg;
                arg.kind = age::engine::codegen::CallArgSource::Kind::Reg;
                arg.gpr = Gpr32::Ecx;
                arg.push_ea = 0;
                plan.args = {arg};
                GenerateInputs inputs;
                inputs.calls = std::span<const CallEmitPlan>(&plan, 1);
                compare_generation(*entry, analysis, inputs,
                                   "p5_call_arg_gpr_undefined",
                                   "gen.undef_value_use",
                                   "call_arg_gpr_undefined");
            }
        }
    }
}

// ---------------------------------------------------------------------------
// P5 full sequence + P5 failure gate + P5 fail-closed branches (L-2, P6 L-6,
// 1a candidate L-1).
// ---------------------------------------------------------------------------
void test_p5_sequence_and_gate() {
    const guest_ea caller_ea = 0x73000000u;
    const guest_ea target_ea = 0x73000100u;
    const Bytes caller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                          0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x00,
                          0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
    const Bytes target = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                          0x45, 0x0C, 0x5D, 0xC3};
    FunctionAnalysis analysis;
    if (analyze_whole(caller, caller_ea, &analysis)) {
        const AbiFacts facts =
            age::engine::codegen::abi_facts_from_analysis(analysis);
        FunctionTable table;
        CHECK(insert_entry(
            table, target_ea, target.size(),
            make_abi_offsets({0, 4}, RegSet::of(Reg::EAX),
                             CleanupOwner::Caller, 0)));
        CHECK(insert_entry(table, caller_ea, caller.size(),
                           make_abi_offsets({0, 4}, facts.exit_writes,
                                            CleanupOwner::Caller, 0)));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            std::vector<CallEmitPlan> plans;
            if (resolve_plans(*entry, analysis, table, &plans)) {
                auto bundle = std::make_shared<PlanBundle>();
                bundle->call_plans = plans;
                auto plan_view = std::make_shared<const PlanView>(
                    make_plan_view(caller_ea, bundle));
                HostSignature host;
                AbiLoweringError lower_error;
                CHECK(age::engine::abi::lower_guest_abi(
                    entry->abi, HostAbiContract{}, &host, &lower_error));
                FunctionLoweringBindingConfig config;
                config.symbol = generated_function_symbol(*entry);
                config.function_name =
                    config.symbol.substr(config.symbol.rfind("::") + 2);
                config.local_registers = {
                    static_cast<u8>(Gpr32::Eax),
                    static_cast<u8>(Gpr32::Ecx),
                    static_cast<u8>(Gpr32::Edx),
                    static_cast<u8>(Gpr32::Ebx),
                    static_cast<u8>(Gpr32::Esi),
                    static_cast<u8>(Gpr32::Edi),
                };
                FunctionLoweringBinding binding;
                std::string binding_error;
                CHECK(build_function_lowering_binding(
                    entry->abi, host, config, &binding, &binding_error));
                auto fvi = std::make_shared<
                    age::engine::codegen::FunctionValidationInputs>();
                fvi->entry = entry;
                fvi->validation = age::engine::codegen::merge_generation_validation(
                    *entry, GenerateInputs{}.validation);
                PipelineInputs pipeline = base_inputs(analysis, plan_view);
                pipeline.validation = fvi;
                pipeline.binding =
                    std::make_shared<const FunctionLoweringBinding>(binding);
                PassManager manager(std::move(pipeline));
                manager.add_pass(std::make_unique<
                    age::engine::codegen::P1MachineToActionPass>());
                manager.add_pass(std::make_unique<
                    age::engine::codegen::P4CallResolutionPass>());
                manager.add_pass(std::make_unique<
                    age::engine::codegen::P3PlanBindingPass>());
                manager.add_pass(std::make_unique<
                    age::engine::codegen::P5EffectValidationPass>());
                manager.add_pass(std::make_unique<
                    age::engine::codegen::A1ActionAnalysesPass>());
                manager.add_pass(std::make_unique<
                    age::engine::codegen::P6HelperSelectionPass>());
                manager.add_pass(std::make_unique<
                    age::engine::codegen::P7CppLoweringPass>());
                const PassManagerResult run = manager.run();
                CHECK(run.ok);
                CHECK(run.output != nullptr);
                const std::vector<std::string> expected_order = {
                    kPassP1MachineToAction, kPassP4CallResolution,
                    kPassP3PlanBinding, kPassP5EffectValidation,
                    kPassA1ActionAnalyses, kPassP6HelperSelection,
                    kPassP7CppLowering};
                CHECK(run.executions.size() == expected_order.size());
                if (run.executions.size() == expected_order.size()) {
                    for (std::size_t i = 0; i < expected_order.size(); ++i) {
                        CHECK(run.executions[i].pass == expected_order[i]);
                        CHECK(run.executions[i].committed);
                    }
                }
                // The P7 output equals the old generate_function output.
                if (run.output != nullptr) {
                    RenderedFunction rendered;
                    age::engine::codegen::out::WriterError writer_error;
                    CHECK(write_function(*run.output, &rendered,
                                         &writer_error));
                    GenerateInputs inputs;
                    inputs.calls = std::span<const CallEmitPlan>(plans);
                    LeafCodegenResult old_result;
                    Diagnostic old_diag = make_sentinel_diagnostic();
                    CHECK(age::engine::codegen::generate_function(
                        *entry, analysis, inputs, &old_result, &old_diag));
                    CHECK(rendered.symbol == old_result.symbol);
                    CHECK(rendered.declaration == old_result.declaration);
                    CHECK(rendered.definition == old_result.definition);
                }
                // P5 failure: undefined EBX stops before A1/P6/P7.
                {
                    const guest_ea fail_ea = 0x73001000u;
                    const Bytes fail_code = {0x55, 0x8B, 0xEC, 0x8B,
                                             0xC3, 0x5D, 0xC3};
                    FunctionAnalysis fail_analysis;
                    if (analyze_whole(fail_code, fail_ea, &fail_analysis)) {
                        FunctionTable fail_table;
                        const GuestAbi fail_abi = make_abi_offsets(
                            {}, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
                        CHECK(insert_entry(fail_table, fail_ea,
                                           fail_code.size(), fail_abi));
                        const FunctionEntry* fail_entry =
                            fail_table.find_by_ea(fail_ea);
                        CHECK(fail_entry != nullptr);
                        if (fail_entry != nullptr) {
                            auto fail_fvi = std::make_shared<age::engine::codegen::
                                                                FunctionValidationInputs>();
                            fail_fvi->entry = fail_entry;
                            fail_fvi->validation =
                                age::engine::codegen::merge_generation_validation(
                                    *fail_entry, GenerateInputs{}.validation);
                            HostAbiContract fail_contract;
                            HostSignature fail_host;
                            AbiLoweringError fail_lower_error;
                            CHECK(age::engine::abi::lower_guest_abi(
                                fail_abi, fail_contract, &fail_host,
                                &fail_lower_error));
                            const std::string fail_symbol =
                                "age::engine::generated::lift_fn_1_" +
                                age::engine::codegen::detail::format_ea(fail_ea)
                                    .substr(2);
                            FunctionLoweringBinding fail_binding;
                            CHECK(make_direct_binding(
                                fail_analysis, fail_abi, fail_host, fail_symbol,
                                fail_symbol.substr(fail_symbol.rfind("::") + 2),
                                {}, &fail_binding));
                            PipelineInputs fail_pipeline =
                                base_inputs(fail_analysis);
                            fail_pipeline.validation = fail_fvi;
                            fail_pipeline.binding =
                                std::make_shared<const FunctionLoweringBinding>(
                                    fail_binding);
                            PassManager fail_manager(std::move(fail_pipeline));
                            fail_manager.add_pass(std::make_unique<
                                age::engine::codegen::P1MachineToActionPass>());
                            fail_manager.add_pass(std::make_unique<age::engine::codegen::
                                                                      P4CallResolutionPass>());
                            fail_manager.add_pass(std::make_unique<age::engine::codegen::
                                                                      P3PlanBindingPass>());
                            fail_manager.add_pass(std::make_unique<age::engine::codegen::
                                                                      P5EffectValidationPass>());
                            fail_manager.add_pass(std::make_unique<age::engine::codegen::
                                                                      A1ActionAnalysesPass>());
                            fail_manager.add_pass(std::make_unique<age::engine::codegen::
                                                                      P6HelperSelectionPass>());
                            fail_manager.add_pass(std::make_unique<age::engine::codegen::
                                                                      P7CppLoweringPass>());
                            const PassManagerResult fail_run =
                                fail_manager.run();
                            CHECK(!fail_run.ok);
                            CHECK(fail_run.output == nullptr);
                            CHECK(fail_run.executions.size() == 4);
                            if (fail_run.executions.size() >= 4) {
                                CHECK(fail_run.executions.back().pass ==
                                      kPassP5EffectValidation);
                                CHECK(!fail_run.executions.back().committed);
                            }
                            CHECK(find_execution(fail_run,
                                                 kPassA1ActionAnalyses) ==
                                  nullptr);
                            CHECK(find_execution(fail_run,
                                                 kPassP6HelperSelection) ==
                                  nullptr);
                            CHECK(find_execution(fail_run, kPassP7CppLowering) ==
                                  nullptr);
                        }
                    }
                }
                // P5 fail-closed: missing entry, unmerged validation, missing
                // PlanBundle for call sites.
                {
                    auto missing_entry =
                        std::make_shared<age::engine::codegen::FunctionValidationInputs>();
                    PipelineInputs p5_inputs = base_inputs(analysis, plan_view);
                    p5_inputs.validation = missing_entry;
                    PassManager p5_manager(std::move(p5_inputs));
                    p5_manager.add_pass(std::make_unique<age::engine::codegen::
                                                            P5EffectValidationPass>());
                    const PassManagerResult run5 = p5_manager.run();
                    CHECK(!run5.ok);
                    bool saw = false;
                    for (const PassDiagnostic& d : run5.diagnostics) {
                        if (d.code == "p5.entry_missing") {
                            saw = true;
                        }
                    }
                    CHECK(saw);
                }
                {
                    auto unmerged =
                        std::make_shared<age::engine::codegen::FunctionValidationInputs>();
                    unmerged->entry = entry;
                    unmerged->validation = GenerateInputs{}.validation;
                    PipelineInputs p5_inputs = base_inputs(analysis, plan_view);
                    p5_inputs.validation = unmerged;
                    PassManager p5_manager(std::move(p5_inputs));
                    p5_manager.add_pass(std::make_unique<age::engine::codegen::
                                                            P5EffectValidationPass>());
                    const PassManagerResult run5 = p5_manager.run();
                    CHECK(!run5.ok);
                    bool saw = false;
                    for (const PassDiagnostic& d : run5.diagnostics) {
                        if (d.code == "p5.validation_unmerged") {
                            saw = true;
                        }
                    }
                    CHECK(saw);
                }
                {
                    auto fvi2 =
                        std::make_shared<age::engine::codegen::FunctionValidationInputs>();
                    fvi2->entry = entry;
                    fvi2->validation =
                        age::engine::codegen::merge_generation_validation(
                            *entry, GenerateInputs{}.validation);
                    PipelineInputs p5_inputs = base_inputs(analysis);
                    p5_inputs.validation = fvi2;
                    PassManager p5_manager(std::move(p5_inputs));
                    p5_manager.add_pass(std::make_unique<age::engine::codegen::
                                                            P5EffectValidationPass>());
                    const PassManagerResult run5 = p5_manager.run();
                    CHECK(!run5.ok);
                    bool saw = false;
                    for (const PassDiagnostic& d : run5.diagnostics) {
                        if (d.code == "p5.plan_bundle_missing") {
                            saw = true;
                        }
                    }
                    CHECK(saw);
                }
                // Undeclared Plan read is recorded as an audit violation.
                {
                    PipelineInputs audit_inputs = base_inputs(analysis);
                    audit_inputs.validation = fvi;
                    PassManager audit_manager(std::move(audit_inputs));
                    audit_manager.add_pass(
                        std::make_unique<UndeclaredPlanReadPass>());
                    const PassManagerResult audit_run = audit_manager.run();
                    CHECK(!audit_run.ok);
                    bool saw = false;
                    for (const PassDiagnostic& d : audit_run.diagnostics) {
                        if (d.code == "read.undeclared_ir") {
                            saw = true;
                        }
                    }
                    CHECK(saw);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Direct CfgEmitter fixture migration (M8): old direct emitter vs
// P1 -> P4 -> P3 -> A1 -> P6 -> P7 with the same binding/config.
// ---------------------------------------------------------------------------
bool run_direct_old_emitter(const FunctionAnalysis& analysis,
                            const GuestAbi& abi, const std::string& symbol,
                            const std::string& fn_name,
                            const std::vector<CommentLine>& comments,
                            LeafCodegenResult* out, CfgEmitError* error) {
    HostAbiContract contract;
    HostSignature host;
    AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(abi, contract, &host,
                                           &lowering_error)) {
        ++g_failures;
        return false;
    }
    const CfgFlagsPlan flags =
        age::engine::codegen::analyze_cfg_flags(analysis.cfg);
    CfgEmitterConfig config;
    config.symbol = symbol;
    config.function_name = fn_name;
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
        CfgLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    CfgEmitter emitter(abi, host, analysis.cfg, flags, std::move(config));
    return emitter.emit(out, error);
}

bool make_direct_binding(const FunctionAnalysis& analysis,
                         const GuestAbi& abi, const HostSignature& host,
                         const std::string& symbol,
                         const std::string& fn_name,
                         const std::vector<CommentLine>& comments,
                         FunctionLoweringBinding* out) {
    FunctionLoweringBindingConfig config;
    config.symbol = symbol;
    config.function_name = fn_name;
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
        LoweringLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    std::string error;
    return build_function_lowering_binding(abi, host, config, out, &error);
}

bool run_direct_p7_path(const FunctionAnalysis& analysis,
                        const FunctionLoweringBinding& binding,
                        LeafCodegenResult* out,
                        std::vector<PassDiagnostic>* diagnostics) {
    PipelineInputs inputs =
        base_inputs(analysis, empty_plans(analysis.function_ea));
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
    manager.add_pass(
        std::make_unique<age::engine::codegen::P7CppLoweringPass>());
    const PassManagerResult run = manager.run();
    if (!run.ok) {
        if (diagnostics != nullptr) {
            *diagnostics = run.diagnostics;
        }
        return false;
    }
    if (run.output == nullptr) {
        return false;
    }
    RenderedFunction rendered;
    age::engine::codegen::out::WriterError writer_error;
    if (!write_function(*run.output, &rendered, &writer_error)) {
        return false;
    }
    LeafCodegenResult result;
    result.symbol = std::move(rendered.symbol);
    result.declaration = std::move(rendered.declaration);
    result.definition = std::move(rendered.definition);
    *out = std::move(result);
    return true;
}

void compare_direct_fixture(const FunctionAnalysis& analysis,
                            const GuestAbi& abi, const std::string& symbol,
                            const std::string& fn_name,
                            const std::vector<CommentLine>& comments,
                            const char* label) {
    HostAbiContract contract;
    HostSignature host;
    AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(abi, contract, &host,
                                           &lowering_error)) {
        std::fprintf(stderr, "FAIL %s: lower_guest_abi failed\n", label);
        ++g_failures;
        return;
    }
    LeafCodegenResult old_result = make_sentinel_result();
    CfgEmitError old_error;
    const bool old_ok = run_direct_old_emitter(analysis, abi, symbol, fn_name,
                                               comments, &old_result,
                                               &old_error);
    CHECK(old_ok);
    if (!old_ok) {
        std::fprintf(stderr, "FAIL %s: old CfgEmitter failed kind=%d\n", label,
                     static_cast<int>(old_error.kind));
        return;
    }
    FunctionLoweringBinding binding;
    if (!make_direct_binding(analysis, abi, host, symbol, fn_name, comments,
                             &binding)) {
        std::fprintf(stderr, "FAIL %s: binding builder failed\n", label);
        ++g_failures;
        return;
    }
    LeafCodegenResult new_result = make_sentinel_result();
    std::vector<PassDiagnostic> diagnostics;
    const bool new_ok =
        run_direct_p7_path(analysis, binding, &new_result, &diagnostics);
    CHECK(new_ok);
    if (!new_ok) {
        std::fprintf(stderr, "FAIL %s: P7 direct path failed\n", label);
        for (const PassDiagnostic& diagnostic : diagnostics) {
            std::fprintf(stderr, "  diag %s (%s) insn=%s pass=%s\n",
                         diagnostic.code.c_str(), diagnostic.form.c_str(),
                         diagnostic.insn_ea.has_value() ? "set" : "null",
                         diagnostic.pass.has_value()
                             ? diagnostic.pass->c_str()
                             : "<none>");
        }
        return;
    }
    if (!same_result(old_result, new_result)) {
        print_result_diff(label, old_result, new_result);
        ++g_failures;
    }
}

void test_direct_fixture_migration() {
    // cfg_emitter_output_patterns direct fixtures: f_of, byteLocal, rd32, rd8.
    {
        const Bytes fof = {0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x45u, 0x08u,
                           0x8Bu, 0x4Du, 0x0Cu, 0x39u, 0xC8u, 0x70u,
                           0x02u, 0x5Du, 0xC3u, 0xB8u, 0x01u, 0x00u,
                           0x00u, 0x00u, 0x5Du, 0xC3u};
        const Bytes byte_local = {
            0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x45u, 0x08u, 0x8Bu, 0x4Du,
            0x0Cu, 0x89u, 0xC3u, 0x89u, 0x5Du, 0xFCu, 0x88u, 0x5Du,
            0xFCu, 0x88u, 0x7Du, 0xFCu, 0x5Du, 0xC3u};
        const Bytes rd32 = {0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x4Du, 0x08u,
                            0x8Bu, 0x01u, 0x5Du, 0xC3u};
        const Bytes rd8 = {0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x4Du, 0x08u,
                           0x8Au, 0x01u, 0x5Du, 0xC3u};
        struct Case {
            const char* label;
            guest_ea ea;
            const Bytes* bytes;
            const char* header;
        };
        const std::vector<Case> cases = {
            {"direct_fof", 0x70001000u, &fof,
             "pattern fixture: f_of nested mask (cmp/jo)"},
            {"direct_byte_local", 0x70002000u, &byte_local,
             "pattern fixture: 8-bit reads/local writes"},
            {"direct_rd32", 0x70003000u, &rd32,
             "pattern fixture: general memory read (rd32)"},
            {"direct_rd8", 0x70004000u, &rd8,
             "pattern fixture: general memory read (rd8)"},
        };
        for (const Case& item : cases) {
            FunctionAnalysis analysis;
            if (!analyze_whole(*item.bytes, item.ea, &analysis)) {
                continue;
            }
            const std::string fn_name =
                "lift_fn_1_" +
                age::engine::codegen::detail::format_ea(item.ea).substr(2);
            const std::string symbol =
                "age::engine::generated::" + fn_name;
            const GuestAbi abi = make_abi_offsets(
                {0, 4},
                RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EBX),
                CleanupOwner::Caller, 0);
            compare_direct_fixture(analysis, abi, symbol, fn_name,
                                   {CommentLine{item.header}}, item.label);
        }
    }
    // cfg_emitter_characterization fixture 6 (two-return V3 CF branch, direct
    // CfgEmitter because the inferred ABI is normal_ret_count=2).
    {
        const std::array<u8, 33> body = {
            0x55u, 0x89u, 0xE5u, 0x56u, 0x57u, 0x8Bu, 0x45u, 0x08u, 0x8Bu,
            0x4Du, 0x0Cu, 0x8Bu, 0x55u, 0x10u, 0x39u, 0xC8u, 0x72u, 0x06u,
            0x31u, 0xC0u, 0x5Fu, 0x5Eu, 0x5Du, 0xC3u, 0xB8u, 0x01u, 0x00u,
            0x00u, 0x00u, 0x5Fu, 0x5Eu, 0x5Du, 0xC3u,
        };
        const guest_ea ea = 0x00402000u;
        FunctionAnalysis analysis;
        if (analyze_whole(Bytes(body.begin(), body.end()), ea, &analysis)) {
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            GuestAbi abi;
            Diagnostic infer_diag;
            if (age::engine::abi::infer_generic_abi_from_facts(
                    facts, ea, EcxRole::NotAParameter, &abi, &infer_diag)) {
                compare_direct_fixture(
                    analysis, abi,
                    "age::engine::generated::lift_fn_1_00402000",
                    "lift_fn_1_00402000",
                    {CommentLine{"guest fn 0x00402000 (probe-only V3 CFG leaf; "
                                 "host params from stack args; guest memory "
                                 "reads via age::engine::mem::rd32/rd8; no "
                                 "guest stack)"},
                     CommentLine{"Guest callee-saved ESI/EDI have no host "
                                 "register state: they are function-local u32s "
                                 "initialized to 0; push saves and pop restores "
                                 "the local, preserving the guest save/restore "
                                 "without a guest stack. Both ret sites return "
                                 "r_eax."}},
                    "direct_branch_v3_cf_only");
            }
        }
    }
    // v3_cfg_codegen direct fixtures (CF-only, SAR) and v3_cfg_sar fixture.
    {
        const std::array<u8, 33> cf_only = {
            0x55, 0x89, 0xE5, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
            0x8B, 0x55, 0x10, 0x39, 0xC8, 0x72, 0x06, 0x31, 0xC0, 0x5F, 0x5E,
            0x5D, 0xC3, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3,
        };
        const std::array<u8, 36> sar = {
            0x55, 0x89, 0xE5, 0x56, 0x57, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
            0x8B, 0x55, 0x10, 0x39, 0xC8, 0xC1, 0xF8, 0x1F, 0x74, 0x09, 0xB8,
            0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3, 0x31, 0xC0, 0x5F,
            0x5E, 0x5D, 0xC3,
        };
        struct Case {
            const char* label;
            guest_ea ea;
            const u8* data;
            std::size_t size;
            const char* symbol;
            const char* fn_name;
        };
        const std::vector<Case> cases = {
            {"direct_v3_cf_only", 0x00402000u, cf_only.data(), cf_only.size(),
             "age::engine::generated::lift_fn_1_00402000",
             "lift_fn_1_00402000"},
            {"direct_v3_sar", 0x00407000u, sar.data(), sar.size(),
             "age::engine::generated::lift_fn_1_00407000",
             "lift_fn_1_00407000"},
            {"direct_v3_sar_fixture", 0x70002000u, sar.data(), sar.size(),
             "age::engine::generated::lift_fn_65535_70002000",
             "lift_fn_65535_70002000"},
        };
        for (const Case& item : cases) {
            FunctionAnalysis analysis;
            if (!analyze_whole(Bytes(item.data, item.data + item.size),
                               item.ea, &analysis)) {
                continue;
            }
            const AbiFacts facts =
                age::engine::codegen::abi_facts_from_analysis(analysis);
            GuestAbi abi;
            Diagnostic infer_diag;
            if (age::engine::abi::infer_generic_abi_from_facts(
                    facts, item.ea, EcxRole::NotAParameter, &abi,
                    &infer_diag)) {
                compare_direct_fixture(analysis, abi, item.symbol,
                                       item.fn_name, {}, item.label);
            }
        }
    }
    // Characterization direct failure: ret-imm mismatch (ABI ret_imm 8 vs a
    // real ret with 0). The old direct CfgEmitter error fields and the P7
    // structured/diagnostic fields must match.
    {
        const guest_ea ea = 0x70004000u;
        const Bytes code = {0x55u, 0x8Bu, 0xECu, 0x5Du, 0xC3u};
        FunctionAnalysis analysis;
        if (analyze_whole(code, ea, &analysis)) {
            const GuestAbi abi =
                make_abi_offsets({}, RegSet::of(Reg::EAX),
                                 CleanupOwner::Caller, 8);
            HostAbiContract contract;
            HostSignature host;
            AbiLoweringError lowering_error;
            CHECK(age::engine::abi::lower_guest_abi(
                abi, contract, &host, &lowering_error));
            const std::string symbol =
                "age::engine::generated::lift_fn_1_70004000";
            const std::string fn_name = "lift_fn_1_70004000";
            const std::vector<CommentLine> comments = {
                CommentLine{"guest fn 0x70004000 (characterization direct "
                            "CfgEmitter failure fixture)"}};
            LeafCodegenResult old_result = make_sentinel_result();
            CfgEmitError old_error;
            CHECK(!run_direct_old_emitter(analysis, abi, symbol, fn_name,
                                          comments, &old_result, &old_error));
            CHECK(result_is_sentinel(old_result));
            CHECK(old_error.kind == CfgEmitErrorKind::kRetImmMismatch);
            CHECK(old_error.insn_ea == ea + 4);
            CHECK(old_error.mnemonic ==
                  std::optional<std::string>("ret"));
            CHECK(old_error.ret_imm == 0);
            CHECK(old_error.abi_ret_imm == 8);

            FunctionLoweringBinding binding;
            CHECK(make_direct_binding(analysis, abi, host, symbol, fn_name,
                                      comments, &binding));
            LeafCodegenResult new_result = make_sentinel_result();
            std::vector<PassDiagnostic> diagnostics;
            CHECK(!run_direct_p7_path(analysis, binding, &new_result,
                                      &diagnostics));
            CHECK(result_is_sentinel(new_result));
            CHECK(diagnostics.size() == 1);
            if (diagnostics.size() == 1) {
                PassDiagnostic diagnostic = diagnostics.front();
                // The M1b-2 driver fills the old instruction mnemonic by
                // insn_ea for P7 errors (P7 itself never reads Machine).
                CHECK(!diagnostic.mnemonic.has_value());
                for (const auto& validated : analysis.insns) {
                    if (diagnostic.insn_ea.has_value() &&
                        validated.insn.ea == *diagnostic.insn_ea &&
                        !validated.insn.mnemonic.empty()) {
                        diagnostic.mnemonic = validated.insn.mnemonic;
                    }
                }
                CHECK(diagnostic.code == "gen.layout_mismatch");
                CHECK(diagnostic.form == "function_ret_imm");
                CHECK(diagnostic.reason ==
                      "ret immediate does not match ABI cleanup.ret_imm_bytes");
                CHECK(diagnostic.function_ea ==
                      std::optional<guest_ea>(ea));
                CHECK(diagnostic.insn_ea ==
                      std::optional<guest_ea>(old_error.insn_ea));
                CHECK(diagnostic.mnemonic == old_error.mnemonic);
                CHECK(diagnostic.pass ==
                      std::optional<std::string>(kPassP7CppLowering));
            }
            // Structured P7 lowerer error fields (after P1/P4/P3).
            {
                PipelineInputs dry_inputs =
                    base_inputs(analysis, empty_plans(ea));
                dry_inputs.binding =
                    std::make_shared<const FunctionLoweringBinding>(binding);
                PassManager dry(std::move(dry_inputs));
                dry.add_pass(std::make_unique<
                    age::engine::codegen::P1MachineToActionPass>());
                dry.add_pass(std::make_unique<
                    age::engine::codegen::P4CallResolutionPass>());
                dry.add_pass(std::make_unique<
                    age::engine::codegen::P3PlanBindingPass>());
                const PassManagerResult dry_run = dry.run();
                CHECK(dry_run.ok);
                CHECK(dry_run.action != nullptr);
                if (dry_run.action != nullptr) {
                    ActionLoweringFlags flags;
                    std::string flags_error;
                    CHECK(build_action_lowering_flags(analysis, &flags,
                                                      &flags_error));
                    ActionLoweringPlan plan;
                    plan.action_revision = dry_run.action->revision;
                    plan.terminal_set_version = kM1bTerminalSetVersion;
                    plan.helper_catalog_version = 1;
                    for (const ActionNode& node : dry_run.action->nodes) {
                        LoweringDecision decision;
                        decision.node = node.id;
                        decision.kind = LoweringKind::Direct;
                        plan.decisions.push_back(decision);
                    }
                    std::sort(plan.decisions.begin(), plan.decisions.end(),
                              [](const LoweringDecision& a,
                                 const LoweringDecision& b) {
                                  return a.node < b.node;
                              });
                    age::engine::codegen::out::Function out;
                    LoweringError error;
                    ActionLowerer lowerer;
                    CHECK(!lowerer.lower(*dry_run.action, flags, plan, binding,
                                         make_m1b_terminal_set(), &out,
                                         &error));
                    CHECK(error.kind == LoweringErrorKind::kRetImmMismatch);
                    CHECK(error.insn_ea == old_error.insn_ea);
                    CHECK(!error.mnemonic.has_value());
                    CHECK(error.ret_imm == old_error.ret_imm);
                    CHECK(error.abi_ret_imm == old_error.abi_ret_imm);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// P7-only gate harness (L-4): P1 -> P4 -> P3 -> A1 -> hand-built legal plan
// -> P7. Skips P6 support/entry/P5; P7 still runs its full gate. Contradictory
// plans fail closed.
// ---------------------------------------------------------------------------
void test_p7_only_gate_harness() {
    const guest_ea ea = 0x7ff05000u;
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    FunctionAnalysis analysis;
    if (!analyze_whole(code, ea, &analysis)) {
        return;
    }
    const AbiFacts facts =
        age::engine::codegen::abi_facts_from_analysis(analysis);
    const GuestAbi abi =
        make_reg_param_abi(Reg::ECX, facts.exit_writes, CleanupOwner::Caller,
                           0);
    HostAbiContract contract;
    HostSignature host;
    AbiLoweringError lowering_error;
    if (!age::engine::abi::lower_guest_abi(abi, contract, &host,
                                           &lowering_error)) {
        return;
    }
    const std::string symbol =
        "age::engine::generated::lift_fn_1_" +
        age::engine::codegen::detail::format_ea(ea).substr(2);
    const std::string fn_name =
        symbol.substr(symbol.rfind("::") + 2);
    FunctionLoweringBinding binding;
    if (!make_direct_binding(analysis, abi, host, symbol, fn_name, {},
                             &binding)) {
        return;
    }

    // Dry run P1 -> P4 -> P3 to learn the post-P3 action and revision.
    PipelineInputs dry_inputs = base_inputs(analysis, empty_plans(ea));
    dry_inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(binding);
    PassManager dry(std::move(dry_inputs));
    dry.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    dry.add_pass(
        std::make_unique<age::engine::codegen::P4CallResolutionPass>());
    dry.add_pass(
        std::make_unique<age::engine::codegen::P3PlanBindingPass>());
    const PassManagerResult dry_run = dry.run();
    CHECK(dry_run.ok);
    CHECK(dry_run.action != nullptr);
    if (!dry_run.ok || dry_run.action == nullptr) {
        return;
    }
    ActionLoweringPlan legal_plan;
    legal_plan.action_revision = dry_run.action->revision;
    legal_plan.terminal_set_version = kM1bTerminalSetVersion;
    legal_plan.helper_catalog_version = 1;
    for (const ActionNode& node : dry_run.action->nodes) {
        LoweringDecision decision;
        decision.node = node.id;
        decision.kind = LoweringKind::Direct;
        legal_plan.decisions.push_back(decision);
    }
    std::sort(legal_plan.decisions.begin(), legal_plan.decisions.end(),
              [](const LoweringDecision& a, const LoweringDecision& b) {
                  return a.node < b.node;
              });
    CHECK(legal_plan.decisions.size() == dry_run.action->nodes.size());

    const auto run_harness = [&](const ActionLoweringPlan& plan) {
        PipelineInputs inputs = base_inputs(analysis, empty_plans(ea));
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
            age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
            age::engine::codegen::P4CallResolutionPass>());
        manager.add_pass(std::make_unique<
            age::engine::codegen::P3PlanBindingPass>());
        manager.add_pass(std::make_unique<
            age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(
            std::make_unique<PublishLoweringPlanPass>(plan));
        manager.add_pass(std::make_unique<age::engine::codegen::P7CppLoweringPass>());
        return manager.run();
    };

    // Legal hand-built plan: P7 succeeds and equals the old direct emitter.
    {
        LeafCodegenResult old_result = make_sentinel_result();
        CfgEmitError old_error;
        CHECK(run_direct_old_emitter(analysis, abi, symbol, fn_name, {},
                                     &old_result, &old_error));
        const PassManagerResult run = run_harness(legal_plan);
        CHECK(run.ok);
        CHECK(run.output != nullptr);
        if (run.output != nullptr) {
            RenderedFunction rendered;
            age::engine::codegen::out::WriterError writer_error;
            CHECK(write_function(*run.output, &rendered, &writer_error));
            CHECK(rendered.symbol == old_result.symbol);
            CHECK(rendered.declaration == old_result.declaration);
            CHECK(rendered.definition == old_result.definition);
        }
        const PassExecution* p7 = find_execution(run, kPassP7CppLowering);
        CHECK(p7 != nullptr);
        if (p7 != nullptr) {
            CHECK(p7->committed);
        }
    }
    // support_failure is returned by P7 before flags/lowering work (H1).
    {
        ActionLoweringPlan plan = legal_plan;
        PassDiagnostic support;
        support.code = "gen.form_unsupported";
        support.form = "function_structure";
        support.reason = "body push is not part of an adjacent direct-call "
                         "argument cluster";
        support.function_ea = ea;
        support.insn_ea = ea + 3;
        support.pass = std::string(kPassP6HelperSelection);
        plan.support_failure = support;
        const PassManagerResult run = run_harness(plan);
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
        CHECK(!run.diagnostics.empty());
        if (!run.diagnostics.empty()) {
            CHECK(run.diagnostics.front().code == support.code);
            CHECK(run.diagnostics.front().form == support.form);
            CHECK(run.diagnostics.front().pass == support.pass);
        }
        const PassExecution* p7 = find_execution(run, kPassP7CppLowering);
        CHECK(p7 != nullptr);
        if (p7 != nullptr) {
            CHECK(!p7->committed);
        }
    }
    // Direct decision carrying a helper is rejected by the P7 gate.
    {
        ActionLoweringPlan plan = legal_plan;
        CHECK(!plan.decisions.empty());
        if (!plan.decisions.empty()) {
            plan.decisions[0].helper = HelperId::MemRd32;
            const PassManagerResult run = run_harness(plan);
            CHECK(!run.ok);
            bool saw = false;
            for (const PassDiagnostic& d : run.diagnostics) {
                if (d.code == "lower.plan_helper_invalid") {
                    saw = true;
                }
            }
            CHECK(saw);
        }
    }
    // Dropping a non-Nop node is rejected by the P7 gate.
    {
        ActionLoweringPlan plan = legal_plan;
        CHECK(!plan.decisions.empty());
        if (!plan.decisions.empty()) {
            plan.decisions[0].kind = LoweringKind::ExplicitDrop;
            plan.decisions[0].helper.reset();
            const PassManagerResult run = run_harness(plan);
            CHECK(!run.ok);
            bool saw = false;
            for (const PassDiagnostic& d : run.diagnostics) {
                if (d.code == "lower.plan_drop_illegal") {
                    saw = true;
                }
            }
            CHECK(saw);
        }
    }
    // Direct lowerer defensive checks (L-4): contradictory plans never lower.
    {
        ActionLoweringFlags flags;
        std::string flags_error;
        CHECK(build_action_lowering_flags(analysis, &flags, &flags_error));
        age::engine::codegen::out::Function out;
        LoweringError error;
        ActionLowerer lowerer;
        {
            ActionLoweringPlan plan = legal_plan;
            PassDiagnostic support;
            support.code = "gen.form_unsupported";
            support.form = "function_structure";
            support.reason = "support failure";
            support.function_ea = ea;
            support.insn_ea = ea + 3;
            plan.support_failure = support;
            CHECK(!lowerer.lower(*dry_run.action, flags, plan, binding,
                                 make_m1b_terminal_set(), &out, &error));
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = legal_plan;
            if (!plan.decisions.empty()) {
                plan.decisions[0].helper = HelperId::MemRd32;
            }
            CHECK(!lowerer.lower(*dry_run.action, flags, plan, binding,
                                 make_m1b_terminal_set(), &out, &error));
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        {
            ActionLoweringPlan plan = legal_plan;
            if (!plan.decisions.empty()) {
                plan.decisions[0].kind = LoweringKind::Helper;
                plan.decisions[0].helper.reset();
            }
            CHECK(!lowerer.lower(*dry_run.action, flags, plan, binding,
                                 make_m1b_terminal_set(), &out, &error));
            CHECK(error.kind == LoweringErrorKind::kInvalidPlan);
        }
        // Reused LoweringError does not leak a stale mnemonic (L-5).
        {
            ActionLoweringPlan plan = legal_plan;
            if (!plan.decisions.empty()) {
                plan.decisions[0].kind = LoweringKind::ExplicitDrop;
                plan.decisions[0].helper.reset();
            }
            LoweringError reused;
            reused.mnemonic = std::string("stale");
            CHECK(!lowerer.lower(*dry_run.action, flags, plan, binding,
                                 make_m1b_terminal_set(), &out, &reused));
            CHECK(!reused.mnemonic.has_value());
        }
        // The legal hand-built plan lowers successfully through the lowerer.
        CHECK(lowerer.lower(*dry_run.action, flags, legal_plan, binding,
                            make_m1b_terminal_set(), &out, &error));
    }
}

// Old map_emit_error full kind table: every old CfgEmitErrorKind stays mapped
// to the same code/form/reason (the P7-only contract kinds are not old emitter
// errors). kMovzxShape is covered for completeness but never produced (F1 has
// no Movzx ActionKind, L-1); kNone is success; kInternalWriterFailure is the
// writer/P8 mapping. This is the L-2 diagnostic gate.
void test_old_map_emit_error_table() {
    const std::string generic =
        "instruction form is outside the generation emission table";
    const std::string at_ea =
        "CallDirect at " +
        age::engine::codegen::detail::format_ea(0x1234) +
        " has no valid CallEmitPlan (missing plan or not a fully qualified "
        "lift_fn symbol)";
    struct Expect {
        LoweringErrorKind kind;
        const char* code;
        const char* form;
        std::string reason;
    };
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

}  // namespace

int main() {
    test_success_fixtures();
    test_failure_and_multifault_fixtures();
    test_p5_sequence_and_gate();
    test_direct_fixture_migration();
    test_p7_only_gate_harness();
    test_old_map_emit_error_table();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1b_equivalence_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1b_equivalence_probe: %d checks passed\n", g_checks);
    return 0;
}
