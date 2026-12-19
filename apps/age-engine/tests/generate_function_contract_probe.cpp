// Module 03 R3 S2 generate_function contract probe.
//
// Synthetic fixtures only; no AGE asset, old emulator, AOT or .lst is used as
// an oracle. Covers the single generation entry:
//   - plan-only success through analyze_function -> call_plan_resolver ->
//     generate_function (no legacy adapter);
//   - call-plan completeness (missing/duplicate/extra/EA mismatch/provenance);
//   - entry/analysis field-level identity/window binding;
//   - shared generation validation inputs (flags/local/GPR/whole/return_defs)
//     plus the fact that generate_function does not run a second hardcoded
//     validation;
//   - out==nullptr function_result, failure atomicity, success diagnostic
//     untouched, generic code/form spellings;
//   - T0-only inputs (special_target_ea, target ABI shape/writes) stay out of
//     the generation entry / stay switch-gated in the resolver;
//   - resolver default-constraint generic target ABI shape positives and
//     negatives;
//   - call-only caller: canonical exit_writes not polluted by call clobber,
//     return_defs contains EAX, codegen_writes contains call clobber, and the
//     legacy adapter path still succeeds with its legacy exit-writes view.
#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/analysis_projection.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/direct_call_codegen.h"
#include "codegen/function_codegen.h"
#include "codegen/generation_validation.h"
#include "codegen/leaf_codegen.h"
#include "codegen/out_model.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u16;
using age::engine::u32;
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
using age::engine::codegen::AbiFacts;
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallArgSource;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallResolutionConstraints;
using age::engine::codegen::CallResolutionError;
using age::engine::codegen::CallResolutionInputs;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::WholeFunctionViolation;
using age::engine::codegen::abi_facts_from_analysis;
using age::engine::codegen::analyze_function;
using age::engine::codegen::codegen_writes_from_facts;
using age::engine::codegen::generate_direct_call_function;
using age::engine::codegen::generate_function;
using age::engine::codegen::out::CommentLine;
using age::engine::codegen::validate_generation_inputs;

using Bytes = std::vector<u8>;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

GuestAbi make_abi(std::size_t params, RegSet writes, CleanupOwner owner,
                  u16 ret_imm) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = static_cast<u16>(params);
    for (std::size_t i = 0; i < params; ++i) {
        GuestParam p;
        p.index = static_cast<u16>(i);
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

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

Diagnostic make_sentinel_diagnostic() {
    Diagnostic diagnostic;
    diagnostic.schema_version = 777u;
    diagnostic.phase = "SENTINEL_PHASE";
    diagnostic.code = "SENTINEL_CODE";
    diagnostic.severity = "SENTINEL_SEVERITY";
    diagnostic.fn_ea = 0x11111111u;
    diagnostic.insn_ea = 0x22222222u;
    diagnostic.mnemonic = "SENTINEL_MNEMONIC";
    diagnostic.form = "SENTINEL_FORM";
    diagnostic.reason = "SENTINEL_REASON";
    return diagnostic;
}

bool diagnostic_is_sentinel(const Diagnostic& diagnostic) {
    return diagnostic.schema_version == 777u &&
           diagnostic.phase == "SENTINEL_PHASE" &&
           diagnostic.code == "SENTINEL_CODE" &&
           diagnostic.severity == "SENTINEL_SEVERITY" &&
           diagnostic.fn_ea == std::optional<guest_ea>(0x11111111u) &&
           diagnostic.insn_ea == std::optional<guest_ea>(0x22222222u) &&
           diagnostic.mnemonic ==
               std::optional<std::string>("SENTINEL_MNEMONIC") &&
           diagnostic.form == std::optional<std::string>("SENTINEL_FORM") &&
           diagnostic.reason == "SENTINEL_REASON";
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

bool analyze_entry(const FunctionEntry& entry, const Bytes& bytes,
                   FunctionAnalysis* analysis, Diagnostic* diagnostic) {
    return analyze_function(
        bytes_span(bytes), entry.ea,
        std::span<const CodeRange>(entry.ranges.data(), entry.ranges.size()),
        analysis, diagnostic);
}

GenerationValidationInputs generic_validation(const FunctionEntry& entry,
                                             bool require_exit_equal,
                                             bool require_exit_contain_eax,
                                             bool require_return_defs) {
    (void)entry;
    GenerationValidationInputs validation;
    validation.whole.entry_live_in = RegSet{};
    validation.whole.require_exit_writes_equal_abi = require_exit_equal;
    validation.whole.require_exit_writes_contain_eax = require_exit_contain_eax;
    validation.whole.require_stack_arg_reads_map_to_abi_params = true;
    validation.require_return_defs_contain_eax = require_return_defs;
    validation.enforce_gpr_definedness = true;
    validation.allowed_entry_live_in = RegSet{};
    return validation;
}

GenerateInputs make_inputs(std::span<const CallEmitPlan> plans,
                           GenerationValidationInputs validation) {
    GenerateInputs inputs;
    inputs.calls = plans;
    inputs.validation = validation;
    return inputs;
}

void expect_failure(const FunctionEntry& entry,
                    const FunctionAnalysis& analysis,
                    const GenerateInputs& inputs, const char* expected_code,
                    const char* expected_form,
                    std::optional<guest_ea> expected_insn, const char* label) {
    LeafCodegenResult out = make_sentinel_result();
    Diagnostic diagnostic = make_sentinel_diagnostic();
    const bool ok =
        generate_function(entry, analysis, inputs, &out, &diagnostic);
    ++g_checks;
    if (ok) {
        std::fprintf(stderr,
                     "FAIL %s: generate_function succeeded; expected %s/%s\n",
                     label, expected_code, expected_form);
        ++g_failures;
        return;
    }
    ++g_checks;
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr, "FAIL %s: code=%s expected=%s (reason=%s)\n",
                     label, diagnostic.code.c_str(), expected_code,
                     diagnostic.reason.c_str());
        ++g_failures;
    }
    ++g_checks;
    if (!diagnostic.form.has_value() || *diagnostic.form != expected_form) {
        std::fprintf(stderr, "FAIL %s: form=%s expected=%s\n", label,
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "<none>",
                     expected_form);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.schema_version != 1 || diagnostic.severity != "error" ||
        diagnostic.phase != "emit") {
        std::fprintf(stderr, "FAIL %s: schema/severity/phase mismatch\n",
                     label);
        ++g_failures;
    }
    ++g_checks;
    if (!diagnostic.fn_ea.has_value() || *diagnostic.fn_ea != entry.ea) {
        std::fprintf(stderr, "FAIL %s: fn_ea mismatch\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.insn_ea != expected_insn) {
        std::fprintf(stderr, "FAIL %s: insn_ea mismatch\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (!result_is_sentinel(out)) {
        std::fprintf(stderr, "FAIL %s: *out was modified on failure\n",
                     label);
        ++g_failures;
    }
}

// Call fixture: caller at 0x70001000 (21 bytes) calls target 0x70002000
// (11 bytes) with two pushed stack arguments and add esp,8 cleanup.
const Bytes kCaller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B,
                       0x4D, 0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x0F,
                       0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
const Bytes kCallee = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                       0x45, 0x0C, 0x5D, 0xC3};
constexpr guest_ea kCallerEa = 0x70001000u;
constexpr guest_ea kCalleeEa = 0x70002000u;
constexpr guest_ea kCallEa = kCallerEa + 0x0Bu;

// Resolve the standard two-argument caller with default constraints.
bool resolve_standard_caller(const FunctionEntry& caller,
                             const FunctionAnalysis& analysis,
                             const FunctionTable& table,
                             std::vector<CallEmitPlan>* plans) {
    CallResolutionConstraints defaults;
    CallResolutionInputs inputs{caller, analysis, table};
    CallResolutionError error;
    if (!age::engine::codegen::resolve_call_plans(inputs, defaults, plans,
                                                  &error)) {
        std::fprintf(stderr, "FAIL: resolver default constraints failed: %s\n",
                     error.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

}  // namespace

int main() {
    const RegSet kEax = RegSet::of(Reg::EAX);
    const RegSet kEaxEcx = RegSet::of(Reg::EAX).with(Reg::ECX);
    const RegSet kEaxEcxEdx =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);

    const GuestAbi callee_abi = make_abi(2, kEax, CleanupOwner::Caller, 0);
    const GuestAbi caller_abi = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);

    // --- plan-only success: analyze -> resolver -> generate_function --------
    {
        FunctionTable table;
        CHECK(insert_entry(table, kCalleeEa, kCallee.size(), callee_abi));
        CHECK(insert_entry(table, kCallerEa, kCaller.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        const FunctionEntry* target = table.find_by_ea(kCalleeEa);
        CHECK(caller != nullptr && target != nullptr);
        if (caller == nullptr || target == nullptr) {
            std::fprintf(stderr,
                         "generate_function_contract_probe: fixture setup "
                         "failed\n");
            return 2;
        }
        FunctionAnalysis analysis;
        Diagnostic analyze_diag;
        CHECK(analyze_entry(*caller, kCaller, &analysis, &analyze_diag));
        CHECK(analysis.function_ea == kCallerEa);
        CHECK(analysis.facts.call_sites.size() == 1);

        std::vector<CallEmitPlan> plans;
        CHECK(resolve_standard_caller(*caller, analysis, table, &plans));
        CHECK(plans.size() == 1);
        if (plans.size() != 1) {
            std::fprintf(stderr,
                         "generate_function_contract_probe: resolver plans "
                         "unexpected\n");
            return 2;
        }
        CHECK(plans[0].call_ea == kCallEa);
        CHECK(plans[0].host_symbol ==
              "age::engine::generated::lift_fn_1_70002000");

        GenerateInputs inputs =
            make_inputs(plans, generic_validation(*caller, true, false, true));
        inputs.header_comments = {CommentLine{"contract header comment"}};
        LeafCodegenResult out;
        Diagnostic diagnostic = make_sentinel_diagnostic();
        CHECK(generate_function(*caller, analysis, inputs, &out, &diagnostic));
        CHECK(diagnostic_is_sentinel(diagnostic));
        CHECK(out.symbol == "age::engine::generated::lift_fn_1_70001000");
        CHECK(out.declaration ==
              "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 a1);");
        CHECK(out.definition.find("// contract header comment") !=
              std::string::npos);
        CHECK(out.definition.find(
                  "r_eax = age::engine::generated::lift_fn_1_70002000(base, "
                  "r_eax, r_ecx);") != std::string::npos);
        CHECK(out.definition.find("return r_eax;") != std::string::npos);
    }

    // --- call-plan completeness (generic code/form; *out untouched) ---------
    {
        FunctionTable table;
        CHECK(insert_entry(table, kCalleeEa, kCallee.size(), callee_abi));
        CHECK(insert_entry(table, kCallerEa, kCaller.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return 2;
        }
        FunctionAnalysis analysis;
        Diagnostic analyze_diag;
        CHECK(analyze_entry(*caller, kCaller, &analysis, &analyze_diag));
        std::vector<CallEmitPlan> plans;
        CHECK(resolve_standard_caller(*caller, analysis, table, &plans));
        CHECK(plans.size() == 1);
        if (plans.size() != 1) {
            return 2;
        }
        const GenerationValidationInputs valid_validation =
            generic_validation(*caller, true, false, true);

        // Missing plan. The validation input would fail if validation ran, so
        // this also proves plan completeness runs before validation.
        {
            GenerationValidationInputs failing_validation;
            failing_validation.whole.entry_live_in = RegSet::of(Reg::EBX);
            GenerateInputs inputs =
                make_inputs(std::span<const CallEmitPlan>(), failing_validation);
            expect_failure(*caller, analysis, inputs, "gen.call_plan_missing",
                           "function_call_plan", kCallEa, "missing call plan");
        }
        // Duplicate plan.
        {
            std::vector<CallEmitPlan> duplicate{plans[0], plans[0]};
            GenerateInputs inputs =
                make_inputs(std::span<const CallEmitPlan>(duplicate),
                            valid_validation);
            expect_failure(*caller, analysis, inputs,
                           "gen.call_plan_mismatch", "function_call_plan",
                           kCallEa, "duplicate call plan");
        }
        // Extra plan.
        {
            CallEmitPlan extra;
            extra.call_ea = kCallEa + 0x10u;
            extra.host_symbol =
                "age::engine::generated::lift_fn_1_70002999";
            std::vector<CallEmitPlan> extra_plans{plans[0], extra};
            GenerateInputs inputs =
                make_inputs(std::span<const CallEmitPlan>(extra_plans),
                            valid_validation);
            expect_failure(*caller, analysis, inputs,
                           "gen.call_plan_mismatch", "function_call_plan",
                           extra.call_ea, "extra call plan");
        }
        // EA mismatch: the plan's call EA does not match any call site.
        {
            std::vector<CallEmitPlan> wrong_ea{plans[0]};
            wrong_ea[0].call_ea = kCallEa + 0x20u;
            GenerateInputs inputs =
                make_inputs(std::span<const CallEmitPlan>(wrong_ea),
                            valid_validation);
            expect_failure(*caller, analysis, inputs,
                           "gen.call_plan_mismatch", "function_call_plan",
                           wrong_ea[0].call_ea, "call plan EA mismatch");
        }
        // Args provenance mismatch: the plan arg push EA is not from the site.
        {
            std::vector<CallEmitPlan> bad_args{plans[0]};
            CHECK(!bad_args[0].args.empty());
            if (!bad_args[0].args.empty()) {
                bad_args[0].args[0].push_ea += 1u;
            }
            GenerateInputs inputs =
                make_inputs(std::span<const CallEmitPlan>(bad_args),
                            valid_validation);
            expect_failure(*caller, analysis, inputs,
                           "gen.call_plan_mismatch", "function_call_plan",
                           kCallEa, "call plan args provenance");
        }
        // Indirect call (call eax) has no plan -> missing.
        {
            const Bytes indirect = {0x55, 0x8B, 0xEC, 0xFF,
                                    0xD0, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable indirect_table;
            CHECK(insert_entry(indirect_table, 0x70001200u, indirect.size(),
                               abi));
            const FunctionEntry* entry =
                indirect_table.find_by_ea(0x70001200u);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis indirect_analysis;
                Diagnostic diag;
                CHECK(analyze_entry(*entry, indirect, &indirect_analysis,
                                    &diag));
                CHECK(indirect_analysis.facts.call_sites.size() == 1);
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(),
                    generic_validation(*entry, true, false, true));
                expect_failure(*entry, indirect_analysis, inputs,
                               "gen.call_plan_missing", "function_call_plan",
                               0x70001203u, "indirect call has no plan");
            }
        }
    }

    // --- entry/analysis field-level binding ---------------------------------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0x8B,
                            0x45, 0x08, 0x5D, 0xC3};
        const GuestAbi abi = make_abi(1, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70006000u, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(0x70006000u);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return 2;
        }
        FunctionAnalysis analysis;
        Diagnostic analyze_diag;
        CHECK(analyze_entry(*entry, body, &analysis, &analyze_diag));
        const GenerationValidationInputs validation =
            generic_validation(*entry, true, false, true);

        // Identity mismatch (binding runs before plan completeness: empty
        // plans would otherwise report a missing call plan).
        {
            FunctionAnalysis bad = analysis;
            bad.function_ea = entry->ea + 1u;
            GenerateInputs inputs = make_inputs(
                std::span<const CallEmitPlan>(), validation);
            expect_failure(*entry, bad, inputs, "gen.layout_mismatch",
                           "function_identity", std::nullopt,
                           "analysis.function_ea mismatch");
        }
        // Window mismatch (range end) and missing window.
        {
            FunctionAnalysis bad = analysis;
            bad.normal_ranges[0].end -= 1u;
            GenerateInputs inputs = make_inputs(
                std::span<const CallEmitPlan>(), validation);
            expect_failure(*entry, bad, inputs, "gen.layout_mismatch",
                           "function_window", std::nullopt,
                           "analysis window mismatch");
        }
        {
            FunctionAnalysis bad = analysis;
            bad.normal_ranges.clear();
            GenerateInputs inputs = make_inputs(
                std::span<const CallEmitPlan>(), validation);
            expect_failure(*entry, bad, inputs, "gen.layout_mismatch",
                           "function_window", std::nullopt,
                           "analysis window missing");
        }
        // Entry ABI identity is checked before binding/plan (gen.abi_missing).
        {
            FunctionEntry bad = *entry;
            bad.abi_id = 0;
            FunctionAnalysis bad_analysis = analysis;
            bad_analysis.function_ea = bad.ea + 2u;
            GenerateInputs inputs = make_inputs(
                std::span<const CallEmitPlan>(), validation);
            expect_failure(bad, bad_analysis, inputs, "gen.abi_missing",
                           "function_abi", std::nullopt,
                           "entry ABI identity missing");
        }
    }

    // --- GenerateInputs.validation drives the shared checks ----------------
    {
        // Flags: cmp ecx,ecx; shr eax,1; jl +2 (SF/OF missing at jl).
        {
            constexpr guest_ea kEa = 0x70004000u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x39, 0xC9, 0xD1,
                                0xE8, 0x7C, 0x02, 0x5D, 0xC3, 0x90,
                                0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                validation.enforce_gpr_definedness = false;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "flags_undefined",
                               kEa + 0x07u, "validation flags failure");
            }
        }
        // Local: mov eax,[ebp-4] reads a local before write.
        {
            constexpr guest_ea kEa = 0x70018000u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08,
                                0x8B, 0x45, 0xFC, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                validation.enforce_gpr_definedness = false;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "local_undefined",
                               kEa + 0x06u, "validation local failure");
            }
        }
        // GPR: mov eax,ecx reads ECX before write. With enforce_gpr on and
        // no allowed live-in it is rejected; with allowed_entry_live_in or
        // enforce_gpr off it succeeds, proving the inputs drive the check.
        {
            constexpr guest_ea kEa = 0x70005000u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                validation.enforce_gpr_definedness = true;
                validation.allowed_entry_live_in = RegSet{};
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "gpr_undefined",
                               kEa + 0x03u, "validation GPR failure");

                GenerationValidationInputs allowed = validation;
                allowed.allowed_entry_live_in = RegSet::of(Reg::ECX);
                LeafCodegenResult out;
                Diagnostic diagnostic = make_sentinel_diagnostic();
                GenerateInputs allowed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), allowed);
                CHECK(generate_function(*entry, analysis, allowed_inputs, &out,
                                        &diagnostic));
                CHECK(diagnostic_is_sentinel(diagnostic));

                GenerationValidationInputs relaxed = validation;
                relaxed.enforce_gpr_definedness = false;
                LeafCodegenResult relaxed_out;
                Diagnostic relaxed_diag = make_sentinel_diagnostic();
                GenerateInputs relaxed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), relaxed);
                CHECK(generate_function(*entry, analysis, relaxed_inputs,
                                        &relaxed_out, &relaxed_diag));
                CHECK(diagnostic_is_sentinel(relaxed_diag));
            }
        }
        // Whole-function exit-writes mismatch: canonical facts exit_writes
        // {EAX} vs ABI writes {EAX,ECX}; with the equal constraint off it
        // succeeds.
        {
            constexpr guest_ea kEa = 0x70006100u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B,
                                0x45, 0x08, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(1, kEaxEcx, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation =
                    generic_validation(*entry, true, false, true);
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs, "gen.abi_missing",
                               "function_abi_writes", std::nullopt,
                               "validation whole exit_writes failure");

                GenerationValidationInputs relaxed = validation;
                relaxed.whole.require_exit_writes_equal_abi = false;
                LeafCodegenResult out;
                Diagnostic diagnostic = make_sentinel_diagnostic();
                GenerateInputs relaxed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), relaxed);
                CHECK(generate_function(*entry, analysis, relaxed_inputs, &out,
                                        &diagnostic));
                CHECK(diagnostic_is_sentinel(diagnostic));
            }
        }
        // Whole-function entry live-in: mov eax,ecx reads ECX before write; an
        // empty entry_live_in constraint rejects it, leaving it unset and
        // allowing ECX as incoming succeeds.
        {
            constexpr guest_ea kEa = 0x70005200u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                validation.whole.entry_live_in = RegSet{};
                validation.enforce_gpr_definedness = false;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use",
                               "function_entry_live_in", std::nullopt,
                               "validation whole entry live-in failure");

                GenerationValidationInputs allowed;
                allowed.enforce_gpr_definedness = true;
                allowed.allowed_entry_live_in = RegSet::of(Reg::ECX);
                LeafCodegenResult out;
                Diagnostic diagnostic = make_sentinel_diagnostic();
                GenerateInputs allowed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), allowed);
                CHECK(generate_function(*entry, analysis, allowed_inputs, &out,
                                        &diagnostic));
                CHECK(diagnostic_is_sentinel(diagnostic));
            }
        }
        // Return-defs failure and pass.
        {
            constexpr guest_ea kEa = 0x70007200u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, RegSet{}, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                validation.require_return_defs_contain_eax = true;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "return_defs",
                               std::nullopt, "validation return_defs failure");

                validation.require_return_defs_contain_eax = false;
                LeafCodegenResult out;
                Diagnostic diagnostic = make_sentinel_diagnostic();
                GenerateInputs relaxed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                CHECK(generate_function(*entry, analysis, relaxed_inputs, &out,
                                        &diagnostic));
                CHECK(diagnostic_is_sentinel(diagnostic));
            }
        }
    }

    // --- out == nullptr and legacy adapter out-null compatibility ----------
    {
        FunctionTable table;
        CHECK(insert_entry(table, kCallerEa, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analyze_diag;
            CHECK(analyze_entry(*entry, kCaller, &analysis, &analyze_diag));
            GenerateInputs inputs = make_inputs(
                std::span<const CallEmitPlan>(),
                generic_validation(*entry, true, false, true));
            Diagnostic diagnostic = make_sentinel_diagnostic();
            CHECK(!generate_function(*entry, analysis, inputs, nullptr,
                                     &diagnostic));
            CHECK(diagnostic.code == "gen.form_unsupported");
            CHECK(diagnostic.form.has_value() &&
                  diagnostic.form.value() == "function_result");
            CHECK(diagnostic.phase == "emit");
            CHECK(diagnostic.fn_ea.has_value() &&
                  diagnostic.fn_ea.value() == entry->ea);
            CHECK(!diagnostic.insn_ea.has_value());
            CHECK(diagnostic.schema_version == 1 &&
                  diagnostic.severity == "error");

            Diagnostic legacy_diag = make_sentinel_diagnostic();
            CHECK(!generate_direct_call_function(
                *entry, bytes_span(kCaller), kCallerEa, table, nullptr,
                &legacy_diag));
            CHECK(legacy_diag.code == "gen.form_unsupported");
            CHECK(legacy_diag.form.has_value() &&
                  legacy_diag.form.value() == "direct_call_result");
        }
    }

    // --- T0 special_target_ea/target ABI shape stay out of the entry: a
    // manually supplied plan with a symbol not present in any table is
    // emitted as-is (no FunctionTable/target lookup / special_target input).
    {
        FunctionTable table;
        CHECK(insert_entry(table, kCalleeEa, kCallee.size(), callee_abi));
        CHECK(insert_entry(table, kCallerEa, kCaller.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return 2;
        }
        FunctionAnalysis analysis;
        Diagnostic analyze_diag;
        CHECK(analyze_entry(*caller, kCaller, &analysis, &analyze_diag));
        CHECK(analysis.facts.call_sites.size() == 1);
        CallEmitPlan manual;
        manual.call_ea = kCallEa;
        manual.host_symbol = "age::engine::generated::lift_fn_1_70009999";
        const CallSiteFact& site = analysis.facts.call_sites[0];
        for (const CallArgFact& arg : site.args) {
            CallArgSource source;
            source.push_ea = arg.source_ea;
            if (arg.kind == CallArgFact::Kind::Gpr) {
                source.kind = CallArgSource::Kind::Gpr;
                source.gpr = arg.gpr;
            } else {
                source.kind = CallArgSource::Kind::Imm32;
                source.imm = arg.imm;
            }
            manual.args.push_back(source);
        }
        std::vector<CallEmitPlan> manual_plans{manual};
        GenerateInputs inputs = make_inputs(
            std::span<const CallEmitPlan>(manual_plans),
            generic_validation(*caller, true, false, true));
        LeafCodegenResult out;
        Diagnostic diagnostic = make_sentinel_diagnostic();
        CHECK(generate_function(*caller, analysis, inputs, &out, &diagnostic));
        CHECK(diagnostic_is_sentinel(diagnostic));
        CHECK(out.definition.find(
                  "age::engine::generated::lift_fn_1_70009999") !=
              std::string::npos);
        CHECK(out.definition.find("lift_fn_1_70002000") == std::string::npos);
    }

    // --- resolver default constraints: generic target ABI shape ------------
    {
        FunctionTable table;
        CHECK(insert_entry(table, kCalleeEa, 5u, callee_abi));
        CHECK(insert_entry(table, kCallerEa, kCaller.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return 2;
        }
        FunctionAnalysis analysis;
        Diagnostic analyze_diag;
        CHECK(analyze_entry(*caller, kCaller, &analysis, &analyze_diag));
        CallResolutionConstraints defaults;
        CallResolutionInputs inputs{*caller, analysis, table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError error;
        CHECK(age::engine::codegen::resolve_call_plans(inputs, defaults, &plans,
                                                       &error));
        CHECK(error.kind == CallResolutionError::Kind::None);
        CHECK(plans.size() == 1);

        // Negative: target declares I32 return in EDX (missing EAX). The
        // generic target ABI shape check must reject it under default
        // constraints, not only when the T0 switch is on.
        {
            GuestAbi bad_ret = callee_abi;
            bad_ret.ret.regs = RegSet::of(Reg::EDX);
            FunctionTable bad_table;
            CHECK(insert_entry(bad_table, kCalleeEa, 5u, bad_ret));
            CHECK(insert_entry(bad_table, kCallerEa, kCaller.size(),
                               caller_abi));
            const FunctionEntry* bad_caller = bad_table.find_by_ea(kCallerEa);
            CHECK(bad_caller != nullptr);
            if (bad_caller != nullptr) {
                CallResolutionInputs bad_inputs{*bad_caller, analysis,
                                                bad_table};
                std::vector<CallEmitPlan> untouched(1);
                untouched[0].call_ea = 0xDEADBEEFu;
                CallResolutionError bad_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    bad_inputs, defaults, &untouched, &bad_error));
                CHECK(bad_error.kind ==
                      CallResolutionError::Kind::TargetAbiMissing);
                CHECK(untouched.size() == 1 &&
                      untouched[0].call_ea == 0xDEADBEEFu);
            }
        }
        // Negative: I64/EDX:EAX return is not the generic I32/EAX shape.
        {
            GuestAbi bad_ret = callee_abi;
            bad_ret.ret.kind = RetKind::I64;
            bad_ret.ret.value_cls = AbiClass::I64;
            bad_ret.ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
            bad_ret.ret.width_bits = 64;
            FunctionTable bad_table;
            CHECK(insert_entry(bad_table, kCalleeEa, 5u, bad_ret));
            CHECK(insert_entry(bad_table, kCallerEa, kCaller.size(),
                               caller_abi));
            const FunctionEntry* bad_caller = bad_table.find_by_ea(kCallerEa);
            CHECK(bad_caller != nullptr);
            if (bad_caller != nullptr) {
                CallResolutionInputs bad_inputs{*bad_caller, analysis,
                                                bad_table};
                std::vector<CallEmitPlan> untouched(1);
                CallResolutionError bad_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    bad_inputs, defaults, &untouched, &bad_error));
                CHECK(bad_error.kind ==
                      CallResolutionError::Kind::TargetAbiMissing);
            }
        }
        // Positive: writes != {EAX} is a legacy T0 closed-table constraint,
        // not a generic target ABI shape constraint; default constraints
        // accept it while T0 constraints still reject it.
        {
            const GuestAbi writes_ecx =
                make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
            FunctionTable writes_table;
            CHECK(insert_entry(writes_table, kCalleeEa, 5u, writes_ecx));
            CHECK(insert_entry(writes_table, kCallerEa, kCaller.size(),
                               caller_abi));
            const FunctionEntry* writes_caller =
                writes_table.find_by_ea(kCallerEa);
            CHECK(writes_caller != nullptr);
            if (writes_caller != nullptr) {
                CallResolutionInputs writes_inputs{*writes_caller, analysis,
                                                   writes_table};
                std::vector<CallEmitPlan> generic_plans;
                CallResolutionError generic_error;
                CHECK(age::engine::codegen::resolve_call_plans(
                    writes_inputs, defaults, &generic_plans, &generic_error));
                CHECK(generic_error.kind == CallResolutionError::Kind::None);
                CHECK(generic_plans.size() == 1);

                CallResolutionConstraints t0 = defaults;
                t0.require_target_writes_eax = true;
                std::vector<CallEmitPlan> t0_plans;
                CallResolutionError t0_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    writes_inputs, t0, &t0_plans, &t0_error));
                CHECK(t0_error.kind ==
                      CallResolutionError::Kind::TargetAbiWrites);
            }
        }
    }

    // --- call-only caller: canonical views not polluted; generic + adapter -
    {
        // push ebp; mov ebp,esp; call 0x70007100; pop ebp; ret
        const Bytes body = {0x55, 0x8B, 0xEC, 0xE8, 0xF8,
                            0x00, 0x00, 0x00, 0x5D, 0xC3};
        constexpr guest_ea kCallOnlyEa = 0x70007000u;
        constexpr guest_ea kTargetEa = 0x70007100u;
        const GuestAbi target_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        const GuestAbi generic_caller_abi =
            make_abi(0, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_abi));
        CHECK(insert_entry(table, kCallOnlyEa, body.size(),
                           generic_caller_abi));
        const FunctionEntry* caller = table.find_by_ea(kCallOnlyEa);
        CHECK(caller != nullptr);
        if (caller == nullptr) {
            return 2;
        }
        FunctionAnalysis analysis;
        Diagnostic analyze_diag;
        CHECK(analyze_entry(*caller, body, &analysis, &analyze_diag));
        CHECK(analysis.facts.exit_writes.mask() == 0);
        CHECK(analysis.facts.return_defs.contains(Reg::EAX));
        CHECK(codegen_writes_from_facts(analysis.facts) == kEaxEcxEdx);
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.exit_writes.mask() == 0);

        std::vector<CallEmitPlan> plans;
        CHECK(resolve_standard_caller(*caller, analysis, table, &plans));
        CHECK(plans.size() == 1);
        GenerateInputs inputs = make_inputs(
            plans, generic_validation(*caller, true, false, true));
        LeafCodegenResult out;
        Diagnostic diagnostic = make_sentinel_diagnostic();
        CHECK(generate_function(*caller, analysis, inputs, &out, &diagnostic));
        CHECK(diagnostic_is_sentinel(diagnostic));
        CHECK(out.definition.find(
                  "r_eax = age::engine::generated::lift_fn_1_70007100(base);") !=
              std::string::npos);

        // Legacy adapter path: same bytes/analysis shape, caller ABI with the
        // legacy T0 writes {EAX}; the adapter supplies its legacy narrow
        // exit_writes view to generate_function.
        const GuestAbi legacy_caller_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        FunctionTable legacy_table;
        CHECK(insert_entry(legacy_table, kTargetEa, 5u, target_abi));
        CHECK(insert_entry(legacy_table, kCallOnlyEa, body.size(),
                           legacy_caller_abi));
        const FunctionEntry* legacy_caller =
            legacy_table.find_by_ea(kCallOnlyEa);
        CHECK(legacy_caller != nullptr);
        if (legacy_caller != nullptr) {
            LeafCodegenResult legacy_out;
            Diagnostic legacy_diag = make_sentinel_diagnostic();
            CHECK(generate_direct_call_function(
                *legacy_caller, bytes_span(body), kCallOnlyEa, legacy_table,
                &legacy_out, &legacy_diag));
            CHECK(diagnostic_is_sentinel(legacy_diag));
            CHECK(legacy_out.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70007100("
                      "base);") != std::string::npos);
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "generate_function_contract_probe: %d failure(s) in %d "
                     "checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "generate_function_contract_probe: OK (%d checks; plan-only success, "
        "call-plan completeness, entry/analysis binding, validation inputs, "
        "out-null function_result, failure atomicity, generic diagnostics, "
        "default-constraint target ABI shape, call-only views)\n",
        g_checks);
    return 0;
}
