// Module 03 M1b-1b: P7 CppLowering candidate pass (see the header).
#include "codegen/action_cpp_lowering.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_lowering_flags.h"
#include "codegen/diagnostic_util.h"
#include "codegen/emit_util.h"
#include "codegen/out_model.h"
#include "codegen/result.h"

namespace age::engine::codegen {
namespace {

PassResult fail_result(PassResult result, const char* code,
                       std::string reason, guest_ea function_ea,
                       std::optional<guest_ea> insn_ea = std::nullopt) {
    result.ok = false;
    result.changed = false;
    result.next_output.reset();
    PassDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.form = "p7_cpp_lowering";
    diagnostic.reason = std::move(reason);
    diagnostic.function_ea = function_ea;
    diagnostic.insn_ea = insn_ea;
    diagnostic.pass = std::string(kPassP7CppLowering);
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

PassResult fail_diagnostic(PassResult result, PassDiagnostic diagnostic) {
    result.ok = false;
    result.changed = false;
    result.next_output.reset();
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

guest_ea first_source_ea(const action::ActionNode& node) {
    return node.sources.empty() ? 0 : node.sources.front().ea;
}

PassResult fail_lowering(PassResult result, const LoweringError& error,
                         const action::ActionProgram& action) {
    if (error.kind == LoweringErrorKind::kUnsupportedDecision) {
        if (error.diagnostic.has_value()) {
            return fail_diagnostic(std::move(result), *error.diagnostic);
        }
        PassDiagnostic diagnostic;
        diagnostic.code = kDiagCodeFormUnsupported;
        diagnostic.form = "function_emit";
        diagnostic.reason =
            "instruction form is outside the generation emission table";
        diagnostic.function_ea = action.function_ea;
        diagnostic.insn_ea = error.insn_ea;
        diagnostic.pass = std::string(kPassP7CppLowering);
        return fail_diagnostic(std::move(result), std::move(diagnostic));
    }
    if (error.kind == LoweringErrorKind::kInvalidAction) {
        return fail_result(std::move(result), "lower.action_invalid",
                           error.detail.empty()
                               ? "ActionProgram is invalid or its source EAs "
                                 "are not unique"
                               : error.detail,
                           action.function_ea);
    }
    if (error.kind == LoweringErrorKind::kInvalidPlan) {
        return fail_result(std::move(result), "lower.plan_invalid",
                           error.detail.empty() ? "ActionLoweringPlan is invalid"
                                                : error.detail,
                           action.function_ea, error.insn_ea);
    }
    if (error.kind == LoweringErrorKind::kMissingFlagsView) {
        return fail_result(std::move(result), "lower.flags_node_missing",
                           error.detail.empty()
                               ? "ActionLoweringFlags has no live_after for a "
                                 "surviving Action node"
                               : error.detail,
                           action.function_ea, error.insn_ea);
    }
    if (error.kind == LoweringErrorKind::kZeroFlagsLive) {
        // M4 L-4 contract: the Zero flags-live failure is reported with
        // form="function_emit" (same form as the shared lowering mapping),
        // not the generic p7_cpp_lowering pass-commit form.
        PassDiagnostic diagnostic;
        diagnostic.code = "lower.zero_flags_live";
        diagnostic.form = "function_emit";
        diagnostic.reason = error.detail.empty()
                                ? "ZeroReg lowering requires dead legacy flags "
                                  "at the source EA"
                                : error.detail;
        diagnostic.function_ea = action.function_ea;
        diagnostic.insn_ea = error.insn_ea;
        diagnostic.pass = std::string(kPassP7CppLowering);
        return fail_diagnostic(std::move(result), std::move(diagnostic));
    }
    PassDiagnostic diagnostic = lowering_error_to_pass_diagnostic(
        error, action.function_ea, kPassP7CppLowering);
    if (error.mnemonic.has_value() && !error.mnemonic->empty()) {
        diagnostic.mnemonic = error.mnemonic;
    }
    return fail_diagnostic(std::move(result), std::move(diagnostic));
}

}  // namespace

PassDiagnostic lowering_error_to_pass_diagnostic(const LoweringError& error,
                                                 guest_ea function_ea,
                                                 const PassId& pass) {
    PassDiagnostic diagnostic;
    diagnostic.function_ea = function_ea;
    diagnostic.insn_ea = error.insn_ea;
    if (error.mnemonic.has_value() && !error.mnemonic->empty()) {
        diagnostic.mnemonic = error.mnemonic;
    }
    diagnostic.pass = pass;
    auto reject = [&](const char* code, const char* form,
                      std::string reason) {
        diagnostic.code = code;
        diagnostic.form = form;
        diagnostic.reason = std::move(reason);
        return diagnostic;
    };
    switch (error.kind) {
        case LoweringErrorKind::kCallPlanMissing:
            return reject(
                kDiagCodeLayoutMismatch, "function_call_plan",
                "CallDirect at " + detail::format_ea(error.insn_ea) +
                    " has no valid CallEmitPlan (missing plan or not a fully "
                    "qualified lift_fn symbol)");
        case LoweringErrorKind::kCallArgUnsupported:
            return reject(kDiagCodeFormUnsupported, "function_call_arg",
                          "CallDirect argument register is not available to "
                          "the emitter");
        case LoweringErrorKind::kCallReturnRegisterMissing:
            return reject(kDiagCodeAbiMissing, "function_return_register",
                          "CallDirect requires r_eax in local_registers");
        case LoweringErrorKind::kStructuralUnsupported:
            return reject(kDiagCodeFormUnsupported, "function_structure",
                          "structural form is outside the generation "
                          "emission table");
        case LoweringErrorKind::kRoleUnsupported:
            return reject(kDiagCodeFormUnsupported, "function_role",
                          "instruction role is outside the generation "
                          "emission table");
        case LoweringErrorKind::kRetImmMismatch:
            return reject(kDiagCodeLayoutMismatch, "function_ret_imm",
                          "ret immediate does not match ABI "
                          "cleanup.ret_imm_bytes");
        case LoweringErrorKind::kStackArgUnmapped:
            return reject(kDiagCodeLayoutMismatch, "function_stack_arg",
                          "stack-argument read does not map to a declared "
                          "caller ABI parameter");
        case LoweringErrorKind::kCalleeSavedSaveUnsupported:
        case LoweringErrorKind::kCalleeSavedRestoreUnsupported:
            return reject(kDiagCodeFormUnsupported, "function_save",
                          "callee-saved save/restore has no configured slot");
        case LoweringErrorKind::kMovSourceUnsupported:
        case LoweringErrorKind::kOperandNotValueSource:
        case LoweringErrorKind::kJccConditionUnsupported:
        case LoweringErrorKind::kMovzxShape:
        case LoweringErrorKind::kReturnKindUnsupported:
        case LoweringErrorKind::kUnknownOp:
        case LoweringErrorKind::kInternalWriterFailure:
        case LoweringErrorKind::kZeroFlagsLive:
        case LoweringErrorKind::kNone:
            return reject(kDiagCodeFormUnsupported, "function_emit",
                          "instruction form is outside the generation "
                          "emission table");
        case LoweringErrorKind::kUnsupportedDecision:
        case LoweringErrorKind::kInvalidAction:
        case LoweringErrorKind::kInvalidPlan:
        case LoweringErrorKind::kMissingFlagsView:
            break;
    }
    return reject(kDiagCodeFormUnsupported, "function_emit",
                  "instruction form is outside the generation emission table");
}

PassManifest p7_cpp_lowering_manifest() {
    PassManifest manifest;
    manifest.id = kPassP7CppLowering;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Lower;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.barrier = BarrierId::None;
    manifest.coverage.barrier = BarrierId::None;
    // P7 reads the Action (not Machine content), the A1 lowering-flags view
    // (ID=4) and the P6 lowering plan (ID=5); it never declares a Machine IR
    // read or produces an Action/analysis.
    manifest.reads_ir = {IrKind::Action};
    manifest.writes_ir.clear();
    manifest.reads_analysis = {AnalysisId::ActionLoweringFlags,
                               AnalysisId::ActionLoweringPlan};
    manifest.produces_analysis.clear();
    RequirementRef helpers_requirement;
    helpers_requirement.kind = InputKind::HelperCatalog;
    RequirementRef terminal_requirement;
    terminal_requirement.kind = InputKind::TerminalSet;
    RequirementRef policy_requirement;
    policy_requirement.kind = InputKind::Policy;
    policy_requirement.unit = UnitId{UnitKind::Policy, 0,
                                     static_cast<u64>(PolicyId::M1aDefault)};
    RequirementRef binding_requirement;
    binding_requirement.kind = InputKind::LoweringBinding;
    manifest.requirements = {helpers_requirement, terminal_requirement,
                             policy_requirement, binding_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P7CppLoweringPass::manifest() const {
    return p7_cpp_lowering_manifest();
}

PassResult P7CppLoweringPass::run(const PassView& view) {
    PassResult result;
    const action::ActionProgram* action = view.action();
    if (action == nullptr) {
        return fail_result(std::move(result), "lower.input_missing",
                           "P7 requires an ActionProgram input", 0);
    }
    const guest_ea function_ea = action->function_ea;

    // Plan first: support_failure is the old support gate's first failure and
    // must be returned before any flags/lowering work (H1). The expected stamp
    // is constructed from versions() metadata only.
    std::string stamp_error;
    CacheStamp plan_stamp;
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Machine,
                           InputKind::HelperCatalog, InputKind::Policy},
                          &plan_stamp, &stamp_error)) {
        return fail_result(std::move(result), "lower.stamp_missing",
                           std::move(stamp_error), function_ea);
    }
    const std::shared_ptr<const ActionLoweringPlan> plan =
        view.analyses().get<ActionLoweringPlan>(
            AnalysisId::ActionLoweringPlan, plan_stamp);
    if (plan == nullptr) {
        return fail_result(
            std::move(result), "lower.plan_missing",
            "P7 requires the P6 ActionLoweringPlan under the expected "
            "{Action, Machine, HelperCatalog, Policy} stamp",
            function_ea);
    }
    if (plan->support_failure.has_value()) {
        return fail_diagnostic(std::move(result), *plan->support_failure);
    }

    const PolicySnapshot* policy = view.policy();
    const P7TerminalSet* terminal = view.terminal_set();
    const FunctionLoweringBinding* binding = view.lowering_binding();
    if (policy == nullptr || terminal == nullptr || binding == nullptr) {
        return fail_result(std::move(result), "lower.input_missing",
                           "P7 requires TerminalSet, Policy and "
                           "LoweringBinding inputs",
                           function_ea);
    }

    action::ActionProgramValidation action_validation;
    if (!action::validate_action_program(*action, &action_validation)) {
        return fail_result(std::move(result), "lower.action_invalid",
                           action_validation.code + ": " +
                               action_validation.reason,
                           function_ea);
    }
    if (!action::action_sources_unique(*action)) {
        return fail_result(std::move(result), "lower.duplicate_source",
                           "ActionProgram source EAs are not globally unique",
                           function_ea);
    }

    // Flags view: expected {Machine, Policy} from versions() metadata only.
    CacheStamp flags_stamp;
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Machine, InputKind::Policy},
                          &flags_stamp, &stamp_error)) {
        return fail_result(std::move(result), "lower.stamp_missing",
                           std::move(stamp_error), function_ea);
    }
    const std::shared_ptr<const ActionLoweringFlags> flags =
        view.analyses().get<ActionLoweringFlags>(
            AnalysisId::ActionLoweringFlags, flags_stamp);
    if (flags == nullptr) {
        return fail_result(
            std::move(result), "lower.flags_missing",
            "P7 requires the A1 ActionLoweringFlags analysis under the "
            "expected {Machine, Policy} stamp",
            function_ea);
    }
    if (flags->function_ea != action->function_ea) {
        return fail_result(std::move(result), "lower.flags_function_mismatch",
                           "ActionLoweringFlags.function_ea differs from "
                           "ActionProgram.function_ea",
                           function_ea);
    }
    if (flags->tracked != kLegacyFlagsLoweringMask) {
        return fail_result(std::move(result), "lower.flags_policy_mismatch",
                           "ActionLoweringFlags.tracked is not the fixed "
                           "legacy four-flag mask",
                           function_ea);
    }
    if (!flags->compatible_with(*policy)) {
        return fail_result(std::move(result), "lower.flags_policy_mismatch",
                           "ActionLoweringFlags is not compatible with the "
                           "current Policy snapshot",
                           function_ea);
    }

    // Terminal/helper catalog version gates (explicit version-gate inputs).
    if (!(plan->terminal_set_version == terminal->version)) {
        return fail_result(std::move(result), "lower.terminal_set_version",
                           "ActionLoweringPlan terminal_set_version differs "
                           "from the TerminalSet version",
                           function_ea);
    }
    if (plan->helper_catalog_version != terminal->helper_catalog_version) {
        return fail_result(
            std::move(result), "lower.helper_catalog_version",
            "ActionLoweringPlan helper_catalog_version differs from the "
            "TerminalSet helper catalog version",
            function_ea);
    }
    if (plan->action_revision != action->revision) {
        return fail_result(std::move(result), "lower.plan_action_revision",
                           "ActionLoweringPlan action_revision differs from "
                           "the current Action revision",
                           function_ea);
    }

    // Decisions must cover exactly every Action node by NodeId (sparse-safe).
    std::map<action::NodeId, const LoweringDecision*> decisions;
    bool have_prev = false;
    action::NodeId prev{};
    for (const LoweringDecision& decision : plan->decisions) {
        const action::ActionNode* node =
            action::action_node_by_id(*action, decision.node);
        if (node == nullptr) {
            return fail_result(
                std::move(result), "lower.plan_decision_extra",
                "ActionLoweringPlan decision names a node outside the Action",
                function_ea);
        }
        if (!decisions.emplace(decision.node, &decision).second) {
            return fail_result(
                std::move(result), "lower.plan_decision_duplicate",
                "ActionLoweringPlan repeats a NodeId decision", function_ea);
        }
        if (have_prev && !(prev < decision.node)) {
            return fail_result(
                std::move(result), "lower.plan_decision_order",
                "ActionLoweringPlan decisions are not in NodeId order",
                function_ea);
        }
        prev = decision.node;
        have_prev = true;
        switch (decision.kind) {
            case LoweringKind::Direct:
                if (decision.helper.has_value()) {
                    return fail_result(
                        std::move(result), "lower.plan_helper_invalid",
                        "Direct decision must not carry a helper", function_ea);
                }
                break;
            case LoweringKind::Helper:
                if (!decision.helper.has_value()) {
                    return fail_result(
                        std::move(result), "lower.plan_helper_missing",
                        "Helper decision must name a helper", function_ea);
                }
                if (!terminal->is_legal_helper(*decision.helper)) {
                    return fail_result(
                        std::move(result), "lower.plan_helper_illegal",
                        "plan helper is not legal in the TerminalSet",
                        function_ea);
                }
                break;
            case LoweringKind::ExplicitDrop:
                if (node->kind != action::ActionKind::Nop) {
                    return fail_result(
                        std::move(result), "lower.plan_drop_illegal",
                        "P7 may skip only an old-emitter no-op Nop; the plan "
                        "would drop a flag-emitting/visible node",
                        function_ea, first_source_ea(*node));
                }
                break;
            case LoweringKind::Unsupported:
                break;
        }
    }
    if (plan->decisions.size() != action->nodes.size()) {
        return fail_result(
            std::move(result), "lower.plan_decision_missing",
            "ActionLoweringPlan decisions do not cover every Action node",
            function_ea);
    }
    for (const action::ActionNode& node : action->nodes) {
        if (decisions.find(node.id) == decisions.end()) {
            return fail_result(
                std::move(result), "lower.plan_decision_missing",
                "Action node has no ActionLoweringPlan decision", function_ea,
                first_source_ea(node));
        }
        if (node.sources.size() != 1) {
            return fail_result(
                std::move(result), "lower.action_invalid",
                "surviving Action node must have exactly one source EA",
                function_ea);
        }
        if (!flags->live_after(node.sources.front().ea).has_value()) {
            return fail_result(
                std::move(result), "lower.flags_node_missing",
                "ActionLoweringFlags has no live_after for a surviving Action "
                "node",
                function_ea, node.sources.front().ea);
        }
        const LoweringDecision& decision = *decisions[node.id];
        if (decision.kind == LoweringKind::Direct ||
            decision.kind == LoweringKind::Helper) {
            if (!terminal->is_legal_action(node.kind) ||
                terminal->is_reserved_action(node.kind)) {
                return fail_result(
                    std::move(result), "lower.plan_node_illegal",
                    "surviving Action node kind is not legal in the "
                    "TerminalSet",
                    function_ea, node.sources.front().ea);
            }
        }
    }

    out::Function function;
    LoweringError lowering_error;
    ActionLowerer lowerer;
    if (!lowerer.lower(*action, *flags, *plan, *binding, *terminal, &function,
                       &lowering_error)) {
        return fail_lowering(std::move(result), lowering_error, *action);
    }
    result.ok = true;
    result.changed = false;
    result.next_output = std::make_shared<out::Function>(std::move(function));
    return result;
}

}  // namespace age::engine::codegen
