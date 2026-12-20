// Module 03 M1b-2: the single generation entry on the action pipeline.
//
// See the header comment for the public contract and failure semantics. The
// old per-instruction CfgEmitter path has been deleted; generate_function now
// runs one per-call PassManager: P1.MachineToAction -> P4.CallResolution ->
// P3.PlanBinding -> A1.ActionAnalyses -> P5.EffectValidation ->
// P6.HelperSelection -> P7.CppLowering (the single ActionLowerer), then the
// single out::writer. Every failure is mapped back to the old product
// Diagnostic shape and ordering.
#include "codegen/function_codegen.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_effect_validation.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/barrier_ledger.h"
#include "codegen/diagnostic_util.h"
#include "codegen/function_identity.h"
#include "codegen/generation_entry.h"
#include "codegen/helper_catalog.h"
#include "codegen/out_model.h"
#include "codegen/out_writer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace age::engine::codegen {
namespace {

using age::engine::abi::FunctionEntry;
using age::engine::abi::HostSignature;

constexpr const char* kFormUnsupported = "gen.form_unsupported";

// Shared non-owning view over the caller-owned FunctionAnalysis for the
// synchronous manager run (never outlives generate_function).
std::shared_ptr<const FunctionAnalysis> share_analysis(
    const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

// Old generate_function's internal emitter failure mapping
// (kInternalWriterFailure): gen.form_unsupported / function_emit,
// fn_ea = entry.ea, insn_ea = 0, no mnemonic.
bool fail_internal(const FunctionEntry& entry, Diagnostic* diagnostic) {
    return detail::fail(
        diagnostic,
        detail::make_diag(kFormUnsupported, "function_emit",
                          "instruction form is outside the generation emission "
                          "table",
                          entry.ea, std::optional<guest_ea>(0),
                          std::nullopt));
}

// Map the first manager failure back to the single product Diagnostic shape.
// The old product fields are carried as-is (code/form/reason/fn_ea/insn_ea/
// mnemonic). P7 lowering errors carry no mnemonic by design (P7 never reads
// Machine); generate_function fills it from analysis.insns by insn_ea, exactly
// like the old map_emit_error kept the failing instruction's mnemonic. P7 and
// P6 defensive Unsupported failures are filled here (P6 support failures
// already carry the old mnemonic); P4/P3/P5 validation diagnostics never had a
// mnemonic in the old path, so they are not filled.
Diagnostic map_pass_diagnostic(const PassDiagnostic& failure,
                               const FunctionEntry& entry,
                               const FunctionAnalysis& analysis) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = failure.code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = failure.function_ea.has_value()
                           ? failure.function_ea
                           : std::optional<guest_ea>(entry.ea);
    diagnostic.insn_ea = failure.insn_ea;
    if (!failure.form.empty()) {
        diagnostic.form = failure.form;
    }
    diagnostic.reason = failure.reason;
    if (failure.mnemonic.has_value() && !failure.mnemonic->empty()) {
        diagnostic.mnemonic = failure.mnemonic;
    } else if (failure.pass.has_value() &&
               (*failure.pass == kPassP7CppLowering ||
                *failure.pass == kPassP6HelperSelection) &&
               diagnostic.insn_ea.has_value()) {
        for (const ValidatedInsn& validated : analysis.insns) {
            if (validated.insn.ea != *diagnostic.insn_ea) {
                continue;
            }
            if (!validated.insn.mnemonic.empty()) {
                diagnostic.mnemonic = validated.insn.mnemonic;
            }
            break;
        }
    }
    return diagnostic;
}

}  // namespace

bool run_generation_core(const FunctionEntry& entry,
                         const FunctionAnalysis& analysis,
                         const GenerateInputs& inputs, LeafCodegenResult* out,
                         Diagnostic* diagnostic,
                         GenerationObservation* observation) {
    if (observation != nullptr) {
        *observation = GenerationObservation{};
    }
    // 1. Entry checks shared with the old generate_function (out null -> ABI
    // identity/lowering -> caller ABI -> identity/window).
    HostSignature host_signature;
    if (!check_generation_entry(entry, analysis, out, &host_signature,
                                diagnostic)) {
        return false;
    }
    if (observation != nullptr) {
        observation->entry_ok = true;
    }

    // 2. Immutable per-call driver inputs (one synchronous run; no cache).
    auto bundle = std::make_shared<PlanBundle>();
    bundle->call_plans.assign(inputs.calls.begin(), inputs.calls.end());
    if (inputs.frame_plan != nullptr) {
        bundle->frame_plan = *inputs.frame_plan;
    }
    if (inputs.eh_emit_plan != nullptr) {
        bundle->eh_emit_plan = *inputs.eh_emit_plan;
    }
    std::shared_ptr<const PlanBundle> const_bundle = bundle;
    auto plans = std::make_shared<const PlanView>(
        make_plan_view(entry.ea, std::move(const_bundle)));

    auto validation = std::make_shared<FunctionValidationInputs>();
    validation->entry = &entry;
    validation->validation = merge_generation_validation(entry, inputs.validation);
    // M2 (D-M2-6/M-4): fill the exposure-only caller ABI observation here in
    // the driver using the existing parameter helper. A1 only copies it; P5
    // never reads it. revision stays 0 (fresh input per generate_function call).
    {
        CallerAbiObservation observation;
        observation.present = entry.abi_id != abi::kUnknownAbi;
        if (observation.present) {
            observation.register_parameter_regs =
                abi_register_parameter_regs(entry.abi);
            observation.this_at_index0_ecx =
                !entry.abi.params.empty() &&
                entry.abi.params.front().is_this &&
                entry.abi.params.front().loc.kind ==
                    abi::Location::Kind::Reg &&
                entry.abi.params.front().loc.reg == abi::Reg::ECX;
            observation.this_unused = entry.abi.this_unused;
            for (const abi::GuestParam& param : entry.abi.params) {
                if (param.loc.kind != abi::Location::Kind::Stack) {
                    continue;
                }
                observation.has_stack_params = true;
                ++observation.stack_param_count;
            }
        }
        validation->abi_observation = observation;
    }

    FunctionLoweringBindingConfig config;
    config.symbol = generated_function_symbol(entry);
    config.function_name =
        config.symbol.substr(config.symbol.rfind("::") == std::string::npos
                                 ? 0
                                 : config.symbol.rfind("::") + 2);
    config.local_registers = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi),
    };
    for (const SavedRestored& saved : analysis.facts.saved_restored) {
        switch (saved.reg) {
            case age::engine::abi::Reg::EBX:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Ebx));
                break;
            case age::engine::abi::Reg::ESI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Esi));
                break;
            case age::engine::abi::Reg::EDI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Edi));
                break;
            default:
                break;
        }
    }
    for (const LocalSlotFact& local : analysis.facts.local_slots) {
        LoweringLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    auto binding = std::make_shared<FunctionLoweringBinding>();
    std::string binding_error;
    if (!build_function_lowering_binding(entry.abi, host_signature, config,
                                         binding.get(), &binding_error)) {
        return fail_internal(entry, diagnostic);
    }
    if (observation != nullptr) {
        observation->binding_ok = true;
    }

    // M3a-2a: carry the driver's additive fallback policy read-only into the
    // Policy snapshot. A non-default fallback policy's revision becomes the
    // Policy snapshot revision (so the existing Policy dependency/P6 stamp
    // changes); the default empty PolicySnapshot{} stays byte-for-byte the old
    // one (revision 0). P6 validates/matches the rules; P7 keeps its existing
    // view.policy() read and never reads the fallback rules.
    PolicySnapshot policy_snapshot;
    policy_snapshot.fallback_policy = inputs.fallback_policy;
    if (!is_default_generation_fallback_policy(inputs.fallback_policy)) {
        // The non-default fallback policy drives both the snapshot id and
        // revision; the existing Policy dependency/P6 stamp carries both.
        // (No new PolicyId values are introduced in M3a-2a.)
        if (inputs.fallback_policy.id != PolicyId::None) {
            policy_snapshot.id = inputs.fallback_policy.id;
        }
        policy_snapshot.revision = inputs.fallback_policy.revision;
    }
    auto policy =
        std::make_shared<const PolicySnapshot>(std::move(policy_snapshot));
    auto helpers = std::make_shared<const HelperCatalog>(
        make_m1a_helper_catalog());
    auto terminal = std::make_shared<const P7TerminalSet>(
        make_m1b_terminal_set());

    // 3. One per-call manager: P1 -> P4 -> P3 -> A1 -> P5 -> P6 -> P7 (M2
    // D-M2-1: P5 consumes A1's ActionAvailability).
    BarrierLedger ledger;
    PipelineInputs pipeline;
    pipeline.machine = share_analysis(analysis);
    pipeline.machine_revision = 0;
    pipeline.helpers = helpers;
    pipeline.policy = policy;
    pipeline.plans = plans;
    pipeline.terminal_set = terminal;
    pipeline.validation = validation;
    pipeline.binding = binding;
    pipeline.ledger = &ledger;
    pipeline.initial_revision = 0;

    PassManager manager(std::move(pipeline));
    manager.add_pass(std::make_unique<P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    manager.add_pass(std::make_unique<P3PlanBindingPass>());
    manager.add_pass(std::make_unique<A1ActionAnalysesPass>());
    manager.add_pass(std::make_unique<P5EffectValidationPass>());
    manager.add_pass(std::make_unique<P6HelperSelectionPass>());
    manager.add_pass(std::make_unique<P7CppLoweringPass>());
    PassManagerResult run = manager.run();
    if (observation != nullptr) {
        observation->manager_ok = run.ok;
        observation->output_present = run.output != nullptr;
        observation->executions = run.executions;
        observation->ledger = ledger;
        observation->diagnostics = run.diagnostics;
    }

    // Driver-side machine-visible barrier status (B3/B7 have no pass in this
    // pipeline; B4/B5 stay Full; B6 is observed from the unique writer result,
    // never marked NotApplicable). Marking is idempotent and ignored on
    // failure, as in the observer.
    const auto mark = [&ledger](BarrierId barrier, const char* reason) {
        if (ledger.not_applicable_reason(barrier).has_value()) {
            return;
        }
        std::vector<PassDiagnostic> ignored;
        ledger.mark_barrier_not_applicable(barrier, reason, &ignored);
    };
    mark(BarrierId::B3_PrimitiveToComposite,
         "no P2/Composite pass in the M1b pipeline");
    mark(BarrierId::B7_ModuleData, "product ModuleProgram is empty");
    if (observation != nullptr) {
        observation->ledger = ledger;
    }

    if (!run.ok) {
        if (run.diagnostics.empty()) {
            return fail_internal(entry, diagnostic);
        }
        detail::fail(diagnostic, map_pass_diagnostic(run.diagnostics.front(),
                                                     entry, analysis));
        return false;
    }
    if (run.output == nullptr) {
        return fail_internal(entry, diagnostic);
    }

    // 4. Single out::writer -> LeafCodegenResult. The optional trace is only
    // filled when a test-only observation exists; the default path passes no
    // trace and keeps the exact same output bytes.
    out::RenderedFunction rendered;
    out::WriterError writer_error;
    WriterTrace* writer_trace =
        observation != nullptr ? &observation->writer_trace : nullptr;
    if (observation != nullptr) {
        observation->writer_attempted = true;
    }
    if (!out::write_function(*run.output, &rendered, &writer_error,
                             writer_trace)) {
        if (observation != nullptr) {
            observation->writer_ok = false;
            observation->writer_error_code =
                out::write_error_kind_name(writer_error.kind);
        }
        return fail_internal(entry, diagnostic);
    }
    if (observation != nullptr) {
        observation->writer_ok = true;
    }
    LeafCodegenResult result;
    result.symbol = std::move(rendered.symbol);
    result.declaration = std::move(rendered.declaration);
    result.definition = std::move(rendered.definition);
    // M3a-2a: a product success is always the clean Generated outcome with no
    // fallback marker (GeneratedWithKnownGapFallback is unreachable until the
    // separately designed M3a-2b termination path).
    result.outcome = GenerationOutcome::Generated;
    *out = std::move(result);
    return true;
}

bool generate_function(const FunctionEntry& entry,
                       const FunctionAnalysis& analysis,
                       const GenerateInputs& inputs, LeafCodegenResult* out,
                       Diagnostic* diagnostic) {
    return run_generation_core(entry, analysis, inputs, out, diagnostic,
                               nullptr);
}

}  // namespace age::engine::codegen
