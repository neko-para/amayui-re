// Module 03 R3 S3 generate_function contract probe (built on the S2 probe).
//
// Synthetic fixtures only; no AGE asset, old emulator, AOT or .lst is used as
// an oracle. R4a-2b1: the remaining adapter/T0/GenerateInputs.header_comments
// assertions below are intentionally kept until R4b (see capability-ledger.md);
// the generic path does not depend on them. Covers the single generation entry:
//   - plan-only success through analyze_function -> call_plan_resolver ->
//     generate_function (no legacy adapter);
//   - call-plan completeness (missing/duplicate/extra/EA mismatch/provenance);
//   - entry/analysis field-level identity/window binding;
//   - unconditional generic whole-function rules with default/empty validation
//     (ABI writes == canonical exit_writes, return_defs contains the I32/EAX
//     return, stack_arg_reads map to ABI params, stack-only entry live-in is
//     empty, register-parameter allowed live-in, enforce_gpr forced, driver
//     flags cannot disable the generic rules);
//   - FramePlan/EhEmitPlan fail-closed predicates from canonical analysis
//     facts (LEA/indexed/EH/GS fixtures), missing/mismatch named diagnostics,
//     plan-check-before-validation ordering, extra plan ignored;
//   - out==nullptr function_result, failure atomicity, success diagnostic
//     untouched, generic code/form spellings;
//   - T0-only inputs (special_target_ea, target ABI shape/writes) stay out of
//     the generation entry / stay switch-gated in the resolver;
//   - resolver default-constraint generic target ABI shape positives and
//     negatives;
//   - call-only caller: canonical exit_writes not polluted by call clobber,
//     return_defs contains EAX, codegen_writes contains call clobber, ABI
//     evidence/entry.abi not rewritten, the legacy narrow exit-writes view is
//     adapter-only, and the legacy adapter path still succeeds.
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
#include "eh/eh_emit_plan.h"
#include "threads/frame_plan.h"
#include "unified_generator_fixture.h"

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
using age::engine::codegen::FrameAccessFact;
using age::engine::codegen::FrameAccessKind;
using age::engine::codegen::FrameAccessResolution;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::WholeFunctionViolation;
using age::engine::eh::EhEmitPlan;
using age::engine::eh::EhEmitSite;
using age::engine::eh::EhEmitSiteKind;
using age::engine::threads::FramePlan;
using age::engine::threads::FrameSlot;
using age::engine::threads::FrameSlotKind;
using age::engine::threads::FrameSlotPurpose;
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

GuestAbi make_reg_param_abi(Reg reg, RegSet writes, CleanupOwner owner,
                            u16 ret_imm) {
    GuestAbi abi = make_abi(0, writes, owner, ret_imm);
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

// Minimal standard EH frame (strict EH prefix, GS cookie triple, node
// registration and node-restore epilogue). The body reads EBX before write so
// the default generation validation would reject it; plan checks must run
// before that undefined-value diagnostic.
struct EhFixture {
    Bytes code;
    guest_ea entry = 0;
    guest_ea push_minus_one_ea = 0;
    guest_ea push_handler_ea = 0;
    guest_ea fs0_read_ea = 0;
    guest_ea fs0_push_ea = 0;
    guest_ea node_lea_ea = 0;
    guest_ea fs0_write_ea = 0;
    guest_ea esp_capture_ea = 0;
    guest_ea end = 0;
};

EhFixture make_eh_fixture(guest_ea entry) {
    EhFixture f;
    f.entry = entry;
    ByteBuilder a(entry);
    a.emit({0x55});              // push ebp
    a.emit({0x8B, 0xEC});        // mov ebp,esp
    f.push_minus_one_ea = a.ea();
    a.emit({0x6A, 0xFF});        // push -1
    f.push_handler_ea = a.ea();
    a.emit({0x68});
    a.le32(0x004B0000u);         // push handler imm32
    f.fs0_read_ea = a.ea();
    a.emit({0x64, 0x8B, 0x0D, 0, 0, 0, 0});  // mov ecx,fs:[0]
    f.fs0_push_ea = a.ea();
    a.emit({0x51});              // push ecx (saved fs chain)
    a.emit({0x83, 0xEC, 0x10});  // sub esp,0x10
    a.emit({0x8B, 0x15, 0x68, 0x9A, 0x55, 0x00});  // mov edx,[cookie]
    a.emit({0x33, 0xD5});        // xor edx,ebp
    a.emit({0x89, 0x55, 0xEC});  // mov [ebp-0x14],edx
    f.node_lea_ea = a.ea();
    a.emit({0x8D, 0x4D, 0xF4});  // lea ecx,[ebp-0xC]
    f.fs0_write_ea = a.ea();
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    f.esp_capture_ea = a.ea();
    a.emit({0x89, 0x65, 0xF0});  // mov [ebp-0x10],esp
    a.emit({0x8B, 0xC3});        // mov eax,ebx (undefined EBX live-in)
    a.emit({0x8B, 0x4D, 0xF4});  // mov ecx,[ebp-0xC]
    a.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    a.emit({0x8B, 0xE5});        // mov esp,ebp
    a.emit({0x5D});              // pop ebp
    a.emit({0xC3});              // ret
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

    // --- R4a-2b1 helper equivalence with the legacy adapter on a generic
    // positive: the unified test helper must emit the same symbol/declaration/
    // definition body as the old adapter; only the adapter's D1 transitional
    // `// guest fn ...` header comment line differs (the helper uses
    // GenerateInputs.header_comments = empty). R4b: delete with the adapter.
    {
        FunctionTable table;
        CHECK(insert_entry(table, kCalleeEa, kCallee.size(), callee_abi));
        CHECK(insert_entry(table, kCallerEa, kCaller.size(), caller_abi));
        const FunctionEntry* caller = table.find_by_ea(kCallerEa);
        CHECK(caller != nullptr);
        if (caller != nullptr) {
            LeafCodegenResult legacy_out;
            Diagnostic legacy_diag;
            CHECK(generate_direct_call_function(
                *caller, bytes_span(kCaller), kCallerEa, table, &legacy_out,
                &legacy_diag));
            LeafCodegenResult unified_out;
            Diagnostic unified_diag;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*caller, bytes_span(kCaller),
                                                table, &unified_out,
                                                &unified_diag));
            CHECK(legacy_out.symbol == unified_out.symbol);
            CHECK(legacy_out.declaration == unified_out.declaration);
            std::string legacy_body;
            std::size_t pos = 0;
            while (pos < legacy_out.definition.size()) {
                const std::size_t nl = legacy_out.definition.find('\n', pos);
                const std::size_t end =
                    nl == std::string::npos ? legacy_out.definition.size()
                                            : nl;
                const std::string line =
                    legacy_out.definition.substr(pos, end - pos);
                if (line.rfind("// guest fn ", 0) != 0) {
                    legacy_body += line;
                    if (nl != std::string::npos) {
                        legacy_body += '\n';
                    }
                }
                pos = nl == std::string::npos ? legacy_out.definition.size()
                                              : nl + 1;
            }
            CHECK(legacy_body == unified_out.definition);
        }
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

    // --- default/empty validation: unconditional generic whole-function rules
    {
        // Flags: mov eax,1; mov ecx,1; cmp ecx,ecx; shr eax,1; jl +2 (SF/OF
        // missing at jl). EAX/ECX are defined first so no entry live-in masks
        // the flags diagnostic.
        {
            constexpr guest_ea kEa = 0x70004000u;
            const Bytes code = {0x55, 0x8B, 0xEC,
                                0xB8, 0x01, 0x00, 0x00, 0x00,
                                0xB9, 0x01, 0x00, 0x00, 0x00,
                                0x39, 0xC9, 0xD1, 0xE8, 0x7C, 0x02,
                                0x5D, 0xC3, 0x90, 0x5D, 0xC3};
            const GuestAbi abi =
                make_abi(0, kEaxEcx, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "flags_undefined",
                               kEa + 0x11u, "default-validation flags failure");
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
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "local_undefined",
                               kEa + 0x06u, "default-validation local failure");
            }
        }
        // GPR with a register-parameter ABI: ABI declares ECX as an incoming
        // register parameter but the body reads EDX. The derived allowed set
        // is {ECX}; the driver can merge EDX in, and enforce_gpr cannot be
        // turned off at the generation entry.
        {
            constexpr guest_ea kEa = 0x70005000u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0xC2, 0x5D, 0xC3};
            const GuestAbi abi =
                make_reg_param_abi(Reg::ECX, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                GenerationValidationInputs validation;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "gpr_undefined",
                               kEa + 0x03u,
                               "default-validation GPR failure");

                // Driver cannot disable GPR definedness at the entry.
                GenerationValidationInputs relaxed = validation;
                relaxed.enforce_gpr_definedness = false;
                GenerateInputs relaxed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), relaxed);
                expect_failure(*entry, analysis, relaxed_inputs,
                               "gen.undef_value_use", "gpr_undefined",
                               kEa + 0x03u,
                               "enforce_gpr cannot be disabled");

                GenerationValidationInputs allowed = validation;
                allowed.allowed_entry_live_in = RegSet::of(Reg::EDX);
                LeafCodegenResult out;
                Diagnostic diagnostic = make_sentinel_diagnostic();
                GenerateInputs allowed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), allowed);
                CHECK(generate_function(*entry, analysis, allowed_inputs, &out,
                                        &diagnostic));
                CHECK(diagnostic_is_sentinel(diagnostic));
            }
        }
        // Legitimate entry live-in from an ABI register parameter passes under
        // default validation (no driver allowed set is needed).
        {
            constexpr guest_ea kEa = 0x70005100u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0x5D, 0xC3};
            const GuestAbi abi =
                make_reg_param_abi(Reg::ECX, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::ECX));
                GenerationValidationInputs validation;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                LeafCodegenResult out;
                Diagnostic diagnostic = make_sentinel_diagnostic();
                CHECK(generate_function(*entry, analysis, inputs, &out,
                                        &diagnostic));
                CHECK(diagnostic_is_sentinel(diagnostic));
            }
        }
        // Whole-function exit-writes mismatch: canonical facts exit_writes
        // {EAX} vs ABI writes {EAX,ECX}. The equal constraint is generic and
        // cannot be disabled by the driver; matching ABI writes passes.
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
                GenerationValidationInputs validation;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs, "gen.abi_missing",
                               "function_abi_writes", std::nullopt,
                               "default-validation whole exit_writes failure");

                GenerationValidationInputs relaxed = validation;
                relaxed.whole.require_exit_writes_equal_abi = false;
                GenerateInputs relaxed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), relaxed);
                expect_failure(*entry, analysis, relaxed_inputs,
                               "gen.abi_missing", "function_abi_writes",
                               std::nullopt,
                               "exit_writes equality cannot be disabled");

                const GuestAbi ok_abi =
                    make_abi(1, kEax, CleanupOwner::Caller, 0);
                FunctionTable ok_table;
                CHECK(insert_entry(ok_table, kEa, code.size(), ok_abi));
                const FunctionEntry* ok_entry = ok_table.find_by_ea(kEa);
                CHECK(ok_entry != nullptr);
                if (ok_entry != nullptr) {
                    FunctionAnalysis ok_analysis;
                    Diagnostic ok_diag;
                    CHECK(analyze_entry(*ok_entry, code, &ok_analysis,
                                        &ok_diag));
                    LeafCodegenResult out;
                    Diagnostic diagnostic = make_sentinel_diagnostic();
                    GenerateInputs ok_inputs = make_inputs(
                        std::span<const CallEmitPlan>(), validation);
                    CHECK(generate_function(*ok_entry, ok_analysis, ok_inputs,
                                            &out, &diagnostic));
                    CHECK(diagnostic_is_sentinel(diagnostic));
                }
            }
        }
        // Stack-only ABI entry live-in: mov eax,ecx reads ECX before write.
        // The generic stack-only entry set is empty and driver allowed_entry_
        // live_in cannot bypass it.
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
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use",
                               "function_entry_live_in", std::nullopt,
                               "default-validation whole entry live-in");

                GenerationValidationInputs allowed = validation;
                allowed.allowed_entry_live_in = RegSet::of(Reg::ECX);
                GenerateInputs allowed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), allowed);
                expect_failure(*entry, analysis, allowed_inputs,
                               "gen.undef_value_use",
                               "function_entry_live_in", std::nullopt,
                               "stack-only ABI rejects driver-allowed live-in");
            }
        }
        // Return-defs: the required EAX return is derived from the I32/EAX ABI
        // even with default validation; the driver's false boolean cannot
        // disable it. Unsupported return shapes fail at lowering (gen.abi_missing).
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
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.undef_value_use", "return_defs",
                               std::nullopt,
                               "default-validation return_defs failure");

                GenerationValidationInputs relaxed = validation;
                relaxed.require_return_defs_contain_eax = false;
                GenerateInputs relaxed_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), relaxed);
                expect_failure(*entry, analysis, relaxed_inputs,
                               "gen.undef_value_use", "return_defs",
                               std::nullopt,
                               "return_defs requirement cannot be disabled");

                GuestAbi bad_regs = abi;
                bad_regs.ret.regs = RegSet::of(Reg::EDX);
                FunctionTable bad_table;
                CHECK(insert_entry(bad_table, kEa, code.size(), bad_regs));
                const FunctionEntry* bad_entry = bad_table.find_by_ea(kEa);
                CHECK(bad_entry != nullptr);
                if (bad_entry != nullptr) {
                    expect_failure(*bad_entry, analysis, inputs,
                                   "gen.abi_missing", "function_abi",
                                   std::nullopt,
                                   "unsupported return register shape");
                }

                GuestAbi bad_kind = abi;
                bad_kind.ret.kind = RetKind::Void;
                FunctionTable bad_kind_table;
                CHECK(insert_entry(bad_kind_table, kEa, code.size(),
                                   bad_kind));
                const FunctionEntry* bad_kind_entry =
                    bad_kind_table.find_by_ea(kEa);
                CHECK(bad_kind_entry != nullptr);
                if (bad_kind_entry != nullptr) {
                    expect_failure(*bad_kind_entry, analysis, inputs,
                                   "gen.abi_missing", "function_abi",
                                   std::nullopt,
                                   "unsupported return kind");
                }

                const Bytes ok_code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00,
                                       0x00, 0x00, 0x5D, 0xC3};
                const GuestAbi ok_abi =
                    make_abi(0, kEax, CleanupOwner::Caller, 0);
                FunctionTable ok_table;
                CHECK(insert_entry(ok_table, kEa, ok_code.size(), ok_abi));
                const FunctionEntry* ok_entry = ok_table.find_by_ea(kEa);
                CHECK(ok_entry != nullptr);
                if (ok_entry != nullptr) {
                    FunctionAnalysis ok_analysis;
                    Diagnostic ok_diag;
                    CHECK(analyze_entry(*ok_entry, ok_code, &ok_analysis,
                                        &ok_diag));
                    LeafCodegenResult out;
                    Diagnostic diagnostic = make_sentinel_diagnostic();
                    GenerateInputs ok_inputs = make_inputs(
                        std::span<const CallEmitPlan>(), validation);
                    CHECK(generate_function(*ok_entry, ok_analysis, ok_inputs,
                                            &out, &diagnostic));
                    CHECK(diagnostic_is_sentinel(diagnostic));
                }
            }
        }
        // Stack-arg reads must map to declared ABI stack parameters with
        // default validation; declaring the parameter makes the same body pass.
        {
            constexpr guest_ea kEa = 0x70006200u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B,
                                0x45, 0x08, 0x5D, 0xC3};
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
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.layout_mismatch", "function_stack_arg",
                               std::nullopt,
                               "default-validation unmapped stack arg");

                const GuestAbi ok_abi =
                    make_abi(1, kEax, CleanupOwner::Caller, 0);
                FunctionTable ok_table;
                CHECK(insert_entry(ok_table, kEa, code.size(), ok_abi));
                const FunctionEntry* ok_entry = ok_table.find_by_ea(kEa);
                CHECK(ok_entry != nullptr);
                if (ok_entry != nullptr) {
                    FunctionAnalysis ok_analysis;
                    Diagnostic ok_diag;
                    CHECK(analyze_entry(*ok_entry, code, &ok_analysis,
                                        &ok_diag));
                    LeafCodegenResult out;
                    Diagnostic diagnostic = make_sentinel_diagnostic();
                    GenerateInputs ok_inputs = make_inputs(
                        std::span<const CallEmitPlan>(), validation);
                    CHECK(generate_function(*ok_entry, ok_analysis, ok_inputs,
                                            &out, &diagnostic));
                    CHECK(diagnostic_is_sentinel(diagnostic));
                }
            }
        }
    }

    // --- S3 plan fail-closed: FramePlan / EhEmitPlan -----------------------
    {
        // FramePlan: indexed write + fixed LEA requires a plan. Missing plan is
        // named and runs before (default) undefined-value validation.
        {
            constexpr guest_ea kEa = 0x70008000u;
            const Bytes code = {0x55, 0x8B, 0xEC,
                                0x88, 0x44, 0x8D, 0xF0,
                                0x8D, 0x45, 0xFC, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                CHECK(!analysis.facts.lea_facts.empty());
                bool found_indexed = false;
                for (const FrameAccessFact& fact :
                     analysis.facts.frame_accesses) {
                    if (fact.source_ea == kEa + 0x03u &&
                        fact.has_index && fact.fail_closed) {
                        found_indexed = true;
                    }
                }
                CHECK(found_indexed);

                GenerationValidationInputs validation;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, inputs,
                               "gen.frame_plan_missing",
                               "function_frame_plan", kEa + 0x03u,
                               "indexed frame access without FramePlan");

                // Plan missing runs before a failing validation constraint.
                GenerationValidationInputs failing;
                failing.whole.entry_live_in = RegSet::of(Reg::EBX);
                GenerateInputs failing_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), failing);
                expect_failure(*entry, analysis, failing_inputs,
                               "gen.frame_plan_missing",
                               "function_frame_plan", kEa + 0x03u,
                               "frame plan check precedes validation");
            }
        }
        // Fixed LEA fixture: FramePlan identity/coverage mismatch and a
        // covering plan that lets validation proceed (proved by the ABI-writes
        // failure). An extra plan on a non-requiring function is ignored.
        {
            constexpr guest_ea kEa = 0x70008100u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8D,
                                0x45, 0xFC, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                CHECK(analysis.facts.lea_facts.size() == 1);
                GenerationValidationInputs validation;
                GenerateInputs missing_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                expect_failure(*entry, analysis, missing_inputs,
                               "gen.frame_plan_missing",
                               "function_frame_plan", kEa + 0x03u,
                               "LEA frame access without FramePlan");

                FramePlan bad_identity = make_frame_plan(kEa + 1u);
                GenerateInputs bad_identity_inputs;
                bad_identity_inputs.frame_plan = &bad_identity;
                bad_identity_inputs.validation = validation;
                expect_failure(*entry, analysis, bad_identity_inputs,
                               "gen.frame_plan_mismatch",
                               "function_frame_plan", std::nullopt,
                               "FramePlan identity mismatch");

                FramePlan empty_plan = make_frame_plan(kEa);
                GenerateInputs empty_plan_inputs;
                empty_plan_inputs.frame_plan = &empty_plan;
                empty_plan_inputs.validation = validation;
                expect_failure(*entry, analysis, empty_plan_inputs,
                               "gen.frame_plan_mismatch",
                               "function_frame_plan", kEa + 0x03u,
                               "FramePlan empty materialized coverage");

                FramePlan covering = make_frame_plan(kEa);
                FrameSlot slot;
                slot.ebp_disp = -4;
                slot.size_bytes = 4;
                slot.kind = FrameSlotKind::Materialized;
                slot.purpose = FrameSlotPurpose::AddressTakenLocal;
                covering.materialized.push_back(slot);
                const GuestAbi wrong_writes_abi =
                    make_abi(0, kEaxEcx, CleanupOwner::Caller, 0);
                FunctionTable wrong_table;
                CHECK(insert_entry(wrong_table, kEa, code.size(),
                                   wrong_writes_abi));
                const FunctionEntry* wrong_entry =
                    wrong_table.find_by_ea(kEa);
                CHECK(wrong_entry != nullptr);
                if (wrong_entry != nullptr) {
                    FunctionAnalysis wrong_analysis;
                    Diagnostic wrong_diag;
                    CHECK(analyze_entry(*wrong_entry, code, &wrong_analysis,
                                        &wrong_diag));
                    GenerateInputs covering_inputs;
                    covering_inputs.frame_plan = &covering;
                    covering_inputs.validation = validation;
                    expect_failure(*wrong_entry, wrong_analysis,
                                   covering_inputs, "gen.abi_missing",
                                   "function_abi_writes", std::nullopt,
                                   "covering FramePlan reaches validation");
                }

                // A covering FramePlan only satisfies the plan gate; it does
                // not make LEA emittable. With a matching ABI the generic
                // emitter-support predicate still fails closed at the LEA.
                {
                    const GuestAbi correct_writes_abi =
                        make_abi(0, kEax, CleanupOwner::Caller, 0);
                    FunctionTable correct_table;
                    CHECK(insert_entry(correct_table, kEa, code.size(),
                                       correct_writes_abi));
                    const FunctionEntry* correct_entry =
                        correct_table.find_by_ea(kEa);
                    CHECK(correct_entry != nullptr);
                    if (correct_entry != nullptr) {
                        FunctionAnalysis correct_analysis;
                        Diagnostic correct_diag;
                        CHECK(analyze_entry(*correct_entry, code,
                                            &correct_analysis, &correct_diag));
                        GenerateInputs correct_inputs;
                        correct_inputs.frame_plan = &covering;
                        correct_inputs.validation = validation;
                        expect_failure(*correct_entry, correct_analysis,
                                       correct_inputs, "gen.form_unsupported",
                                       "function_emit", kEa + 0x03u,
                                       "covering FramePlan does not make LEA "
                                       "emittable");
                    }
                }

                // No FramePlan is required for a standard fixed-EBP function;
                // an extra plan with mismatching identity is not consumed.
                constexpr guest_ea kStdEa = 0x70008200u;
                const Bytes std_code = {0x55, 0x8B, 0xEC, 0xB8, 0x01,
                                        0x00, 0x00, 0x00, 0x5D, 0xC3};
                const GuestAbi std_abi =
                    make_abi(0, kEax, CleanupOwner::Caller, 0);
                FunctionTable std_table;
                CHECK(insert_entry(std_table, kStdEa, std_code.size(),
                                   std_abi));
                const FunctionEntry* std_entry =
                    std_table.find_by_ea(kStdEa);
                CHECK(std_entry != nullptr);
                if (std_entry != nullptr) {
                    FunctionAnalysis std_analysis;
                    Diagnostic std_diag;
                    CHECK(analyze_entry(*std_entry, std_code, &std_analysis,
                                        &std_diag));
                    CHECK(std_analysis.facts.lea_facts.empty());
                    FramePlan extra_plan = make_frame_plan(kStdEa + 7u);
                    GenerateInputs extra_inputs;
                    extra_inputs.frame_plan = &extra_plan;
                    extra_inputs.validation = validation;
                    LeafCodegenResult out;
                    Diagnostic diagnostic = make_sentinel_diagnostic();
                    CHECK(generate_function(*std_entry, std_analysis,
                                            extra_inputs, &out, &diagnostic));
                    CHECK(diagnostic_is_sentinel(diagnostic));
                }
            }
        }
        // R4a-3: a covering FramePlan for an ESP capture only satisfies the
        // plan gate; the current emitter has no guest-ESP value local, so the
        // generic support predicate fails closed at mov [mem],esp.
        {
            constexpr guest_ea kEa = 0x70008300u;
            const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x89,
                                0x65, 0xFC, 0x5D, 0xC3};
            const GuestAbi abi = make_abi(1, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, code, &analysis, &analyze_diag));
                FramePlan esp_plan = make_frame_plan(kEa);
                FrameSlot slot;
                slot.ebp_disp = -4;
                slot.size_bytes = 4;
                slot.kind = FrameSlotKind::Materialized;
                slot.purpose = FrameSlotPurpose::EspCapture;
                esp_plan.materialized.push_back(slot);
                GenerationValidationInputs validation;
                GenerateInputs inputs;
                inputs.frame_plan = &esp_plan;
                inputs.validation = validation;
                expect_failure(*entry, analysis, inputs,
                               "gen.form_unsupported", "function_emit",
                               kEa + 0x06u,
                               "covering FramePlan does not make guest ESP "
                               "capture emittable");
            }
        }
        // EhEmitPlan: minimal EH/GS/node/FS analysis requires a plan; missing
        // plan is named and runs before default undefined-value validation.
        {
            constexpr guest_ea kEa = 0x70009000u;
            const EhFixture fixture = make_eh_fixture(kEa);
            const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, kEa, fixture.code.size(), abi));
            const FunctionEntry* entry = table.find_by_ea(kEa);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                FunctionAnalysis analysis;
                Diagnostic analyze_diag;
                CHECK(analyze_entry(*entry, fixture.code, &analysis,
                                    &analyze_diag));
                CHECK(analysis.facts.eh_region.has_eh_frame_prologue);
                CHECK(!analysis.facts.segment_accesses.empty());
                CHECK(analysis.facts.entry_live_in ==
                      RegSet::of(Reg::EBX));
                CHECK(fixture.esp_capture_ea != 0);
                CHECK(analysis.facts.eh_region.prologue.esp_capture_ea ==
                      fixture.esp_capture_ea);
                bool found_esp_capture_fact = false;
                for (const FrameAccessFact& fact :
                     analysis.facts.frame_accesses) {
                    if (fact.source_ea == fixture.esp_capture_ea &&
                        fact.kind == FrameAccessKind::EspCapture) {
                        found_esp_capture_fact = true;
                    }
                }
                CHECK(found_esp_capture_fact);

                // The EH node registration uses a fixed EBP-relative LEA and
                // the body has a fixed ESP capture, so a covering FramePlan
                // with both required materialized slots is supplied to isolate
                // the EH checks.
                FramePlan eh_frame_plan = make_frame_plan(kEa);
                FrameSlot node_slot;
                node_slot.ebp_disp = -12;
                node_slot.size_bytes = 4;
                node_slot.kind = FrameSlotKind::Materialized;
                node_slot.purpose = FrameSlotPurpose::EhState;
                eh_frame_plan.materialized.push_back(node_slot);
                FrameSlot esp_slot;
                esp_slot.ebp_disp = -16;
                esp_slot.size_bytes = 4;
                esp_slot.kind = FrameSlotKind::Materialized;
                esp_slot.purpose = FrameSlotPurpose::EspCapture;
                eh_frame_plan.materialized.push_back(esp_slot);

                GenerationValidationInputs validation;
                GenerateInputs inputs = make_inputs(
                    std::span<const CallEmitPlan>(), validation);
                inputs.frame_plan = &eh_frame_plan;
                expect_failure(*entry, analysis, inputs,
                               "gen.eh_emit_plan_missing",
                               "function_eh_emit_plan", std::nullopt,
                               "EH analysis without EhEmitPlan");

                GenerationValidationInputs failing;
                failing.whole.entry_live_in = RegSet::of(Reg::EBX);
                GenerateInputs failing_inputs = make_inputs(
                    std::span<const CallEmitPlan>(), failing);
                failing_inputs.frame_plan = &eh_frame_plan;
                expect_failure(*entry, analysis, failing_inputs,
                               "gen.eh_emit_plan_missing",
                               "function_eh_emit_plan", std::nullopt,
                               "EH plan check precedes validation");

                const EhEmitPlan base = make_eh_plan(*entry, analysis);
                bool base_has_esp_site = false;
                for (const EhEmitSite& site : base.sites) {
                    if (site.ea == fixture.esp_capture_ea &&
                        site.kind == EhEmitSiteKind::PrologueEspCapture) {
                        base_has_esp_site = true;
                    }
                }
                CHECK(base_has_esp_site);

                // A complete/entry-bound plan missing the canonical ESP
                // capture site must fail as a mismatch at that site EA (and
                // before the default validation that would reject EBX).
                EhEmitPlan no_esp_site = base;
                for (auto it = no_esp_site.sites.begin();
                     it != no_esp_site.sites.end();) {
                    if (it->ea == fixture.esp_capture_ea &&
                        it->kind == EhEmitSiteKind::PrologueEspCapture) {
                        it = no_esp_site.sites.erase(it);
                    } else {
                        ++it;
                    }
                }
                GenerateInputs no_esp_site_inputs;
                no_esp_site_inputs.frame_plan = &eh_frame_plan;
                no_esp_site_inputs.eh_emit_plan = &no_esp_site;
                no_esp_site_inputs.validation = validation;
                expect_failure(*entry, analysis, no_esp_site_inputs,
                               "gen.eh_emit_plan_mismatch",
                               "function_eh_emit_plan",
                               fixture.esp_capture_ea,
                               "EhEmitPlan missing ESP capture site");

                EhEmitPlan incomplete = base;
                incomplete.complete = false;
                GenerateInputs incomplete_inputs;
                incomplete_inputs.frame_plan = &eh_frame_plan;
                incomplete_inputs.eh_emit_plan = &incomplete;
                incomplete_inputs.validation = validation;
                expect_failure(*entry, analysis, incomplete_inputs,
                               "gen.eh_emit_plan_mismatch",
                               "function_eh_emit_plan", std::nullopt,
                               "EhEmitPlan incomplete");

                EhEmitPlan unbound = base;
                unbound.entry_bound = false;
                GenerateInputs unbound_inputs;
                unbound_inputs.frame_plan = &eh_frame_plan;
                unbound_inputs.eh_emit_plan = &unbound;
                unbound_inputs.validation = validation;
                expect_failure(*entry, analysis, unbound_inputs,
                               "gen.eh_emit_plan_mismatch",
                               "function_eh_emit_plan", std::nullopt,
                               "EhEmitPlan not entry-bound");

                EhEmitPlan wrong_entry = base;
                wrong_entry.function_entry_ea = kEa + 1u;
                GenerateInputs wrong_entry_inputs;
                wrong_entry_inputs.frame_plan = &eh_frame_plan;
                wrong_entry_inputs.eh_emit_plan = &wrong_entry;
                wrong_entry_inputs.validation = validation;
                expect_failure(*entry, analysis, wrong_entry_inputs,
                               "gen.eh_emit_plan_mismatch",
                               "function_eh_emit_plan", std::nullopt,
                               "EhEmitPlan entry EA mismatch");

                EhEmitPlan no_sites = base;
                no_sites.sites.clear();
                GenerateInputs no_sites_inputs;
                no_sites_inputs.frame_plan = &eh_frame_plan;
                no_sites_inputs.eh_emit_plan = &no_sites;
                no_sites_inputs.validation = validation;
                expect_failure(*entry, analysis, no_sites_inputs,
                               "gen.eh_emit_plan_mismatch",
                               "function_eh_emit_plan",
                               fixture.push_minus_one_ea,
                               "EhEmitPlan missing prologue sites");

                EhEmitPlan foreign_site = base;
                EhEmitSite bogus;
                bogus.ea = kEa + 0x1000u;
                bogus.kind = EhEmitSiteKind::EpilogueNodeRead;
                foreign_site.sites.push_back(bogus);
                GenerateInputs foreign_inputs;
                foreign_inputs.frame_plan = &eh_frame_plan;
                foreign_inputs.eh_emit_plan = &foreign_site;
                foreign_inputs.validation = validation;
                expect_failure(*entry, analysis, foreign_inputs,
                               "gen.eh_emit_plan_mismatch",
                               "function_eh_emit_plan", bogus.ea,
                               "EhEmitPlan site outside analysis");

                // A complete/entry-bound/EA/site-matching plan passes the plan
                // check; validation then fails on the ABI writes mismatch.
                const GuestAbi mismatch_abi =
                    make_reg_param_abi(Reg::EBX, RegSet{},
                                       CleanupOwner::Caller, 0);
                FunctionTable mismatch_table;
                CHECK(insert_entry(mismatch_table, kEa,
                                   fixture.code.size(), mismatch_abi));
                const FunctionEntry* mismatch_entry =
                    mismatch_table.find_by_ea(kEa);
                CHECK(mismatch_entry != nullptr);
                if (mismatch_entry != nullptr) {
                    FunctionAnalysis mismatch_analysis;
                    Diagnostic mismatch_diag;
                    CHECK(analyze_entry(*mismatch_entry, fixture.code,
                                        &mismatch_analysis, &mismatch_diag));
                    CHECK(mismatch_analysis.facts.exit_writes.contains(
                        Reg::EAX));
                    const EhEmitPlan good =
                        make_eh_plan(*mismatch_entry, mismatch_analysis);
                    GenerateInputs good_inputs;
                    good_inputs.frame_plan = &eh_frame_plan;
                    good_inputs.eh_emit_plan = &good;
                    good_inputs.validation = validation;
                    expect_failure(*mismatch_entry, mismatch_analysis,
                                   good_inputs, "gen.abi_missing",
                                   "function_abi_writes", std::nullopt,
                                   "covering EhEmitPlan reaches validation");
                }
            }
        }
    }

    // --- R4a-3 generic caller ABI support contract --------------------------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3};
        const auto check_caller_failure =
            [&](const GuestAbi& abi, const char* code, const char* form,
                const char* label) {
                constexpr guest_ea kEa = 0x7000A000u;
                FunctionTable table;
                CHECK(insert_entry(table, kEa, body.size(), abi));
                const FunctionEntry* entry = table.find_by_ea(kEa);
                CHECK(entry != nullptr);
                if (entry != nullptr) {
                    FunctionAnalysis analysis;
                    Diagnostic analyze_diag;
                    CHECK(analyze_entry(*entry, body, &analysis,
                                        &analyze_diag));
                    GenerationValidationInputs validation;
                    GenerateInputs inputs = make_inputs(
                        std::span<const CallEmitPlan>(), validation);
                    expect_failure(*entry, analysis, inputs, code, form,
                                   std::nullopt, label);
                }
            };
        {
            GuestAbi this_param = make_abi(1, kEax, CleanupOwner::Caller, 0);
            this_param.params[0].is_this = true;
            check_caller_failure(this_param, "gen.abi_missing", "function_abi",
                                 "caller this parameter");
        }
        {
            GuestAbi unknown_owner = make_abi(1, kEax, CleanupOwner::Caller, 0);
            unknown_owner.cleanup.owner = CleanupOwner::Unknown;
            check_caller_failure(unknown_owner, "gen.abi_missing",
                                 "function_abi", "caller cleanup owner Unknown");
        }
        {
            GuestAbi not_unique = make_abi(1, kEax, CleanupOwner::Caller, 0);
            not_unique.cleanup.unique_ret = false;
            check_caller_failure(not_unique, "gen.abi_missing", "function_abi",
                                 "caller unique_ret false");
        }
        {
            GuestAbi two_returns = make_abi(1, kEax, CleanupOwner::Caller, 0);
            two_returns.cleanup.normal_ret_count = 2;
            check_caller_failure(two_returns, "gen.abi_missing", "function_abi",
                                 "caller normal_ret_count 2");
        }
        {
            GuestAbi overlap = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
            overlap.params[1].loc.stack_off = 0;
            check_caller_failure(overlap, "gen.layout_mismatch",
                                 "function_stack_arg",
                                 "caller stack_off overlap");
        }
        {
            GuestAbi unaligned = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
            unaligned.params[1].loc.stack_off = 2;
            check_caller_failure(unaligned, "gen.layout_mismatch",
                                 "function_stack_arg",
                                 "caller stack_off unaligned");
        }
        {
            GuestAbi ret_imm = make_abi(1, kEax, CleanupOwner::Caller, 8);
            check_caller_failure(ret_imm, "gen.layout_mismatch",
                                 "function_ret_imm",
                                 "caller ret_imm disagrees with Caller cleanup");
        }
    }

    // --- R4a-3 generic emitter-support predicate in generate_function -------
    {
        const auto check_support_failure =
            [&](const Bytes& code, const char* form, guest_ea insn,
                const char* label) {
                constexpr guest_ea kEa = 0x7000B000u;
                const GuestAbi abi =
                    make_abi(1, kEax, CleanupOwner::Caller, 0);
                FunctionTable table;
                CHECK(insert_entry(table, kEa, code.size(), abi));
                const FunctionEntry* entry = table.find_by_ea(kEa);
                CHECK(entry != nullptr);
                if (entry != nullptr) {
                    FunctionAnalysis analysis;
                    Diagnostic analyze_diag;
                    CHECK(analyze_entry(*entry, code, &analysis,
                                        &analyze_diag));
                    GenerationValidationInputs validation;
                    GenerateInputs inputs = make_inputs(
                        std::span<const CallEmitPlan>(), validation);
                    expect_failure(*entry, analysis, inputs,
                                   "gen.form_unsupported", form, insn, label);
                }
            };
        check_support_failure(
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x66, 0x85, 0xC0, 0x5D, 0xC3},
            "function_emit", 0x7000B006u, "16-bit test support predicate");
        check_support_failure(
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50, 0x5D, 0xC3},
            "function_structure", 0x7000B006u,
            "non-cluster body push support predicate");
        check_support_failure(
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xC4, 0x5D, 0xC3},
            "function_emit", 0x7000B006u,
            "mov r32,esp support predicate");
        check_support_failure(
            {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x31, 0xE8, 0x5D, 0xC3},
            "function_emit", 0x7000B006u,
            "xor r32,ebp support predicate");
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
        // Negative: target writes beyond exactly {EAX} (hidden ECX output) are
        // rejected under generic default constraints too; the T0 exact-{EAX}
        // switch is now equivalent, not the only gate.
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
                CHECK(!age::engine::codegen::resolve_call_plans(
                    writes_inputs, defaults, &generic_plans, &generic_error));
                CHECK(generic_error.kind ==
                      CallResolutionError::Kind::TargetAbiWrites);
                CHECK(generic_plans.empty());

                CallResolutionConstraints t0 = defaults;
                t0.require_target_writes_eax = true;
                std::vector<CallEmitPlan> t0_plans;
                CallResolutionError t0_error;
                CHECK(!age::engine::codegen::resolve_call_plans(
                    writes_inputs, t0, &t0_plans, &t0_error));
                CHECK(t0_error.kind ==
                      CallResolutionError::Kind::TargetAbiWrites);
                CHECK(t0_plans.empty());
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
        const RegSet call_only_writes =
            codegen_writes_from_facts(analysis.facts);
        CHECK(call_only_writes == kEaxEcxEdx);
        CHECK(call_only_writes.contains(Reg::EAX) &&
              call_only_writes.contains(Reg::ECX) &&
              call_only_writes.contains(Reg::EDX));
        CHECK(!call_only_writes.contains(Reg::EBX));
        const AbiFacts projected = abi_facts_from_analysis(analysis);
        CHECK(projected.exit_writes.mask() == 0);
        CHECK(caller->abi.writes.mask() == 0);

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
        CHECK(caller->abi.writes.mask() == 0);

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
            // The legacy narrow exit-writes view is adapter-only: the same
            // legacy ABI with default validation (no view) compares canonical
            // exit_writes (empty) against abi.writes {EAX} and fails.
            GenerationValidationInputs no_view_validation;
            GenerateInputs no_view_inputs = make_inputs(
                std::span<const CallEmitPlan>(plans), no_view_validation);
            expect_failure(*legacy_caller, analysis, no_view_inputs,
                           "gen.abi_missing", "function_abi_writes",
                           std::nullopt,
                           "legacy narrow exit_writes view is adapter-only");

            LeafCodegenResult legacy_out;
            Diagnostic legacy_diag = make_sentinel_diagnostic();
            CHECK(generate_direct_call_function(
                *legacy_caller, bytes_span(body), kCallOnlyEa, legacy_table,
                &legacy_out, &legacy_diag));
            CHECK(diagnostic_is_sentinel(legacy_diag));
            CHECK(legacy_out.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70007100("
                      "base);") != std::string::npos);
            CHECK(legacy_caller->abi.writes == kEax);
            CHECK(legacy_caller->abi_id != 0);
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
        "call-plan completeness, entry/analysis binding, default-validation "
        "generic whole-function rules, frame/EH plan fail-closed, out-null "
        "function_result, failure atomicity, generic diagnostics, "
        "default-constraint target ABI shape, call-only views)\n",
        g_checks);
    return 0;
}
