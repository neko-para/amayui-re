// Module 03 R2 S1b probe: shared generation-input validation over canonical
// analysis facts, the unified generator wiring (test helper
// analyze_function -> resolve_call_plans -> generate_function), and
// codegen_writes_from_facts.
//
// Pure synthetic fixtures only. Expected values come from the x86 encodings and
// the R2 S1b contract; no AGE asset, old emulator, AOT or .lst is used as an
// oracle.
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/analysis_projection.h"
#include "codegen/abi_facts.h"
#include "codegen/generation_validation.h"
#include "codegen/ir.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "unified_generator_fixture.h"

namespace {

using age::engine::Diagnostic;
using age::engine::ModuleFnDesc;
using age::engine::guest_ea;
using age::engine::u16;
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
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionFacts;
using age::engine::codegen::GenerationValidationFailure;
using age::engine::codegen::GenerationValidationFailureKind;
using age::engine::codegen::GenerationValidationInputs;
using age::engine::codegen::InsnDefinednessFact;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::codegen_writes_from_facts;
using age::engine::codegen::kFlagOf;
using age::engine::codegen::kFlagZf;
using age::engine::codegen::make_generation_validation_diagnostic;
using age::engine::codegen::validate_generation_inputs;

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

bool analyze_bytes(std::initializer_list<u8> bytes, guest_ea ea,
                   FunctionAnalysis* analysis, Diagnostic* diagnostic) {
    return age::engine::codegen::analyze_function(
        std::span<const u8>(bytes.begin(), bytes.size()), ea, analysis,
        diagnostic);
}

const InsnDefinednessFact* find_fact(const FunctionAnalysis& analysis,
                                     guest_ea ea) {
    for (const InsnDefinednessFact& fact : analysis.facts.insn_definedness) {
        if (fact.ea == ea) {
            return &fact;
        }
    }
    return nullptr;
}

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

// --- flags missing --------------------------------------------------------
void test_flags_missing() {
    constexpr guest_ea kEa = 0x70010000u;
    // push ebp; mov ebp,esp; jz next; pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x74, 0x00, 0x5D, 0xC3}, kEa,
                        &analysis, &diagnostic));
    const InsnDefinednessFact* fact = find_fact(analysis, kEa + 3u);
    CHECK(fact != nullptr);
    if (fact != nullptr) {
        CHECK((fact->flags_missing & kFlagZf) != 0);
    }
    GenerationValidationInputs inputs;
    GenerationValidationFailure failure;
    CHECK(!validate_generation_inputs(analysis, inputs, &failure));
    CHECK(failure.kind == GenerationValidationFailureKind::FlagsReadBeforeWrite);
    CHECK(failure.fn_ea == kEa);
    CHECK(failure.insn_ea == kEa + 3u);
    CHECK((failure.flags_missing & kFlagZf) != 0);
    const Diagnostic mapped =
        make_generation_validation_diagnostic(analysis, failure);
    CHECK(mapped.code == "gen.undef_value_use");
    CHECK(mapped.phase == "emit");
    CHECK(mapped.fn_ea.has_value() && mapped.fn_ea.value() == kEa);
    CHECK(mapped.insn_ea.has_value() && mapped.insn_ea.value() == kEa + 3u);
    CHECK(mapped.form.has_value() && mapped.form.value() == "flags_undefined");
}

// --- local read before write ---------------------------------------------
void test_local_missing() {
    constexpr guest_ea kEa = 0x70011000u;
    // push ebp; mov ebp,esp; sub esp,8; mov eax,[ebp-4]; pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0xFC, 0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    const InsnDefinednessFact* fact = find_fact(analysis, kEa + 6u);
    CHECK(fact != nullptr);
    if (fact != nullptr) {
        CHECK(fact->local_accesses.size() == 1);
        if (fact->local_accesses.size() == 1) {
            CHECK(fact->local_accesses[0].read);
            CHECK(!fact->local_accesses[0].write);
            CHECK(fact->local_accesses[0].ebp_disp == -4);
            CHECK((fact->local_accesses[0].missing_mask & 0x0Fu) == 0x0Fu);
        }
    }
    GenerationValidationInputs inputs;
    GenerationValidationFailure failure;
    CHECK(!validate_generation_inputs(analysis, inputs, &failure));
    CHECK(failure.kind ==
          GenerationValidationFailureKind::LocalReadBeforeWrite);
    CHECK(failure.fn_ea == kEa);
    CHECK(failure.insn_ea == kEa + 6u);
    CHECK(failure.local_disp == -4);
    CHECK((failure.missing_mask & 0x0Fu) == 0x0Fu);
    const Diagnostic mapped =
        make_generation_validation_diagnostic(analysis, failure);
    CHECK(mapped.code == "gen.undef_value_use");
    CHECK(mapped.insn_ea.has_value() && mapped.insn_ea.value() == kEa + 6u);
    CHECK(mapped.form.has_value() && mapped.form.value() == "local_undefined");
}

// --- GPR missing and allowed entry live-in -------------------------------
void test_gpr_missing_and_allowed_entry_live_in() {
    constexpr guest_ea kEa = 0x70012000u;
    // push ebp; mov ebp,esp; mov eax,ecx; pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0xC1, 0x5D, 0xC3}, kEa,
                        &analysis, &diagnostic));
    CHECK(analysis.facts.entry_live_in == RegSet::of(Reg::ECX));
    const InsnDefinednessFact* fact = find_fact(analysis, kEa + 3u);
    CHECK(fact != nullptr);
    if (fact != nullptr) {
        bool found_ecx = false;
        for (const auto& read : fact->gpr_reads) {
            if (read.reg == Reg::ECX && read.missing_mask == 0x0Fu) {
                found_ecx = true;
            }
        }
        CHECK(found_ecx);
    }

    GenerationValidationInputs inputs;
    GenerationValidationFailure failure;
    CHECK(!validate_generation_inputs(analysis, inputs, &failure));
    CHECK(failure.kind == GenerationValidationFailureKind::GprReadBeforeWrite);
    CHECK(failure.fn_ea == kEa);
    CHECK(failure.insn_ea == kEa + 3u);
    CHECK(failure.reg == Reg::ECX);
    CHECK(failure.byte_offset == 0);
    CHECK(failure.missing_mask == 0x0Fu);
    const Diagnostic mapped =
        make_generation_validation_diagnostic(analysis, failure);
    CHECK(mapped.code == "gen.undef_value_use");
    CHECK(mapped.insn_ea.has_value() && mapped.insn_ea.value() == kEa + 3u);
    CHECK(mapped.form.has_value() && mapped.form.value() == "gpr_undefined");

    // A declared register parameter lives in allowed_entry_live_in and the
    // whole-function entry-live-in expectation matches the analysis facts.
    GenerationValidationInputs legal;
    legal.whole.entry_live_in = RegSet::of(Reg::ECX);
    legal.allowed_entry_live_in = RegSet::of(Reg::ECX);
    GenerationValidationFailure legal_failure;
    CHECK(validate_generation_inputs(analysis, legal, &legal_failure));
    CHECK(legal_failure.kind == GenerationValidationFailureKind::None);

    // Even when the whole-function entry-live-in check passes, a missing GPR
    // byte that is not allowed by allowed_entry_live_in is still rejected.
    GenerationValidationInputs declared_only;
    declared_only.whole.entry_live_in = RegSet::of(Reg::ECX);
    GenerationValidationFailure declared_failure;
    CHECK(!validate_generation_inputs(analysis, declared_only,
                                      &declared_failure));
    CHECK(declared_failure.kind ==
          GenerationValidationFailureKind::GprReadBeforeWrite);

    // enforce_gpr_definedness=false skips only the GPR missing check.
    GenerationValidationInputs relaxed;
    relaxed.enforce_gpr_definedness = false;
    GenerationValidationFailure relaxed_failure;
    CHECK(validate_generation_inputs(analysis, relaxed, &relaxed_failure));
}

// --- post-restore read/write ----------------------------------------------
void test_after_restore() {
    {
        constexpr guest_ea kEa = 0x70013000u;
        // push ebp; mov ebp,esp; push ebx; pop ebx; mov eax,ebx; pop ebp; ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x5B, 0x8B, 0xC3, 0x5D,
                             0xC3},
                            kEa, &analysis, &diagnostic));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::GprReadAfterRestore);
        CHECK(failure.fn_ea == kEa);
        CHECK(failure.insn_ea == kEa + 5u);
        CHECK(failure.reg == Reg::EBX);
        CHECK(failure.byte_offset == 0);
        const Diagnostic mapped =
            make_generation_validation_diagnostic(analysis, failure);
        CHECK(mapped.code == "gen.undef_value_use");
        CHECK(mapped.insn_ea.has_value() &&
              mapped.insn_ea.value() == kEa + 5u);
        CHECK(mapped.form.has_value() &&
              mapped.form.value() == "gpr_after_restore");
    }
    {
        constexpr guest_ea kEa = 0x70014000u;
        // push ebp; mov ebp,esp; push ebx; pop ebx; mov ebx,eax; pop ebp; ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x53, 0x5B, 0x8B, 0xD8, 0x5D,
                             0xC3},
                            kEa, &analysis, &diagnostic));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::GprWriteAfterRestore);
        CHECK(failure.fn_ea == kEa);
        CHECK(failure.insn_ea == kEa + 5u);
        CHECK(failure.reg == Reg::EBX);
        const Diagnostic mapped =
            make_generation_validation_diagnostic(analysis, failure);
        CHECK(mapped.code == "gen.undef_value_use");
        CHECK(mapped.form.has_value() &&
              mapped.form.value() == "gpr_after_restore");
    }
}

// --- required return_defs -------------------------------------------------
void test_return_defs() {
    {
        constexpr guest_ea kEa = 0x70015000u;
        // push ebp; mov ebp,esp; pop ebp; ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x5D, 0xC3}, kEa, &analysis,
                            &diagnostic));
        CHECK(!analysis.facts.return_defs.contains(Reg::EAX));
        GenerationValidationInputs inputs;
        inputs.require_return_defs_contain_eax = true;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::ReturnDefsMissingEax);
        CHECK(failure.fn_ea == kEa);
        CHECK(failure.insn_ea == 0);
        const Diagnostic mapped =
            make_generation_validation_diagnostic(analysis, failure);
        CHECK(mapped.code == "gen.undef_value_use");
        CHECK(!mapped.insn_ea.has_value());
        CHECK(mapped.form.has_value() && mapped.form.value() == "return_defs");
    }
    {
        constexpr guest_ea kEa = 0x70016000u;
        // push ebp; mov ebp,esp; mov eax,1; pop ebp; ret
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        GenerationValidationInputs inputs;
        inputs.require_return_defs_contain_eax = true;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
    }
}

// --- whole-function violations (canonical exit_writes) --------------------
void test_whole_function() {
    constexpr guest_ea kEa = 0x70017000u;
    // push ebp; mov ebp,esp; mov eax,1; pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3}, kEa,
        &analysis, &diagnostic));

    GenerationValidationInputs entry_inputs;
    entry_inputs.whole.entry_live_in = RegSet::of(Reg::ECX);
    GenerationValidationFailure entry_failure;
    CHECK(!validate_generation_inputs(analysis, entry_inputs, &entry_failure));
    CHECK(entry_failure.kind == GenerationValidationFailureKind::WholeFunction);
    CHECK(entry_failure.fn_ea == kEa);
    CHECK(entry_failure.insn_ea == 0);
    CHECK(entry_failure.whole.kind ==
          age::engine::codegen::WholeFunctionViolationKind::kEntryLiveIn);

    // Canonical exit_writes (contains EAX) passes the require-EAX constraint
    // with no ABI pointer.
    GenerationValidationInputs canonical_inputs;
    canonical_inputs.whole.require_exit_writes_contain_eax = true;
    GenerationValidationFailure canonical_failure;
    CHECK(validate_generation_inputs(analysis, canonical_inputs,
                                     &canonical_failure));
}

// --- fixed per-instruction order: local before a later flags read --------
void test_instruction_order() {
    constexpr guest_ea kEa = 0x70019000u;
    // push ebp; mov ebp,esp; sub esp,8; mov eax,[ebp-4]; jz next; pop ebp; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0xFC, 0x74, 0x00,
         0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    const InsnDefinednessFact* jz_fact = find_fact(analysis, kEa + 9u);
    CHECK(jz_fact != nullptr);
    if (jz_fact != nullptr) {
        CHECK((jz_fact->flags_missing & kFlagZf) != 0);
    }
    GenerationValidationInputs inputs;
    GenerationValidationFailure failure;
    CHECK(!validate_generation_inputs(analysis, inputs, &failure));
    CHECK(failure.kind ==
          GenerationValidationFailureKind::LocalReadBeforeWrite);
    CHECK(failure.insn_ea == kEa + 6u);
}

// --- unified generator is wired to the shared validation entry ------------
void test_unified_generator_local_rejected() {
    constexpr guest_ea kEa = 0x70018000u;
    // push ebp; mov ebp,esp; sub esp,8; mov eax,[ebp-4]; pop ebp; ret
    const std::vector<u8> body = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B,
                                  0x45, 0xFC, 0x5D, 0xC3};
    const GuestAbi caller_abi =
        make_abi(0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
    FunctionTable table;
    CHECK(insert_entry(table, kEa, body.size(), caller_abi));
    const FunctionEntry* entry = table.find_by_ea(kEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    // The analyzer accepts this function and records the local missing fact.
    FunctionAnalysis analysis;
    Diagnostic analyze_diagnostic;
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45,
                         0xFC, 0x5D, 0xC3},
                        kEa, &analysis, &analyze_diagnostic));
    const InsnDefinednessFact* fact = find_fact(analysis, kEa + 6u);
    CHECK(fact != nullptr);

    LeafCodegenResult out;
    out.symbol = "SENTINEL_SYMBOL";
    out.declaration = "SENTINEL_DECL";
    out.definition = "SENTINEL_DEF";
    Diagnostic diagnostic;
    const bool ok =
        age::engine::codegen::unified_test::generate_unified_function(
            *entry, std::span<const u8>(body.data(), body.size()), table, &out,
            &diagnostic);
    CHECK(!ok);
    CHECK(diagnostic.code == "gen.undef_value_use");
    CHECK(diagnostic.phase == "emit");
    CHECK(diagnostic.fn_ea.has_value() && diagnostic.fn_ea.value() == kEa);
    CHECK(diagnostic.insn_ea.has_value() &&
          diagnostic.insn_ea.value() == kEa + 6u);
    CHECK(diagnostic.form.has_value() &&
          diagnostic.form.value() == "local_undefined");
    CHECK(out.symbol == "SENTINEL_SYMBOL");
    CHECK(out.declaration == "SENTINEL_DECL");
    CHECK(out.definition == "SENTINEL_DEF");
}

// --- codegen_writes_from_facts -------------------------------------------
void test_codegen_writes_from_facts() {
    FunctionFacts facts;
    facts.exit_writes = RegSet::of(Reg::EAX).with(Reg::EBX);
    facts.prologue_setup_writes = RegSet::of(Reg::ESI);
    CallSiteFact site;
    site.caller_saved_writes =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);
    facts.call_sites.push_back(site);
    const RegSet writes = codegen_writes_from_facts(facts);
    const RegSet expected = RegSet::of(Reg::EAX)
                                .with(Reg::ECX)
                                .with(Reg::EDX)
                                .with(Reg::EBX)
                                .with(Reg::ESI);
    CHECK(writes == expected);
    CHECK(!writes.contains(Reg::EDI));
    CHECK(!writes.contains(Reg::EBP));

    FunctionFacts canonical_only;
    canonical_only.exit_writes = RegSet::of(Reg::EDX);
    canonical_only.prologue_setup_writes = RegSet::of(Reg::EDI);
    CHECK(codegen_writes_from_facts(canonical_only) ==
          RegSet::of(Reg::EDX).with(Reg::EDI));
}

// --- leave epilogue adds no EBP/ESP reads or entry live-in ---------------
void test_leave_epilogue_no_frame_live_in() {
    constexpr guest_ea kEa = 0x70012200u;
    // push ebp; mov ebp,esp; mov eax,[ebp+8]; leave; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC9, 0xC3},
                        kEa, &analysis, &diagnostic));
    CHECK(analysis.facts.entry_live_in.mask() == 0);
    const InsnDefinednessFact* leave_fact = find_fact(analysis, kEa + 6u);
    CHECK(leave_fact != nullptr);
    if (leave_fact != nullptr) {
        CHECK(leave_fact->gpr_reads.empty());
    }
    for (const InsnDefinednessFact& fact :
         analysis.facts.insn_definedness) {
        for (const auto& read : fact.gpr_reads) {
            CHECK(read.reg != Reg::EBP);
            CHECK(read.reg != Reg::ESP);
        }
    }
    const GuestAbi abi = make_abi(1, RegSet::of(Reg::EAX), CleanupOwner::Caller,
                                  0);
    GenerationValidationInputs inputs;
    inputs.abi = &abi;
    inputs.whole.entry_live_in = RegSet{};
    inputs.whole.require_exit_writes_contain_eax = true;
    inputs.require_return_defs_contain_eax = true;
    GenerationValidationFailure failure;
    CHECK(validate_generation_inputs(analysis, inputs, &failure));
}

// Function-entry MSVC hotpatch nop adds no EDI read/write or frame live-in;
// ABI writes stay exactly {EAX}.
void test_hotpatch_entry_no_frame_live_in() {
    constexpr guest_ea kEa = 0x70012300u;
    // mov edi,edi; push ebp; mov ebp,esp; mov eax,[ebp+8]; leave; ret
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                         0xC9, 0xC3},
                        kEa, &analysis, &diagnostic));
    CHECK(analysis.facts.entry_live_in.mask() == 0);
    CHECK(analysis.facts.exit_writes == RegSet::of(Reg::EAX));
    const InsnDefinednessFact* prefix_fact = find_fact(analysis, kEa);
    CHECK(prefix_fact != nullptr);
    if (prefix_fact != nullptr) {
        CHECK(prefix_fact->gpr_reads.empty());
    }
    for (const InsnDefinednessFact& fact :
         analysis.facts.insn_definedness) {
        for (const auto& read : fact.gpr_reads) {
            CHECK(read.reg != Reg::EBP);
            CHECK(read.reg != Reg::ESP);
            CHECK(read.reg != Reg::EDI);
        }
    }
    CHECK(!codegen_writes_from_facts(analysis.facts).contains(Reg::EDI));
    const GuestAbi abi = make_abi(1, RegSet::of(Reg::EAX), CleanupOwner::Caller,
                                  0);
    GenerationValidationInputs inputs;
    inputs.abi = &abi;
    inputs.whole.entry_live_in = RegSet{};
    inputs.whole.require_exit_writes_contain_eax = true;
    inputs.require_return_defs_contain_eax = true;
    GenerationValidationFailure failure;
    CHECK(validate_generation_inputs(analysis, inputs, &failure));
}

// --- MUL/SETcc flag facts and partial-byte GPR writes ---------------------
void test_mul_setcc_flags() {
    {
        // push ebp; mov ebp,esp; mov eax,1; mov edx,2; mul edx; seto cl;
        // pop ebp; ret
        constexpr guest_ea kEa = 0x70012400u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
             0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90, 0xC1, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* seto = find_fact(analysis, kEa + 15u);
        CHECK(seto != nullptr);
        if (seto != nullptr) {
            CHECK(seto->flags_read == kFlagOf);
            CHECK(seto->flags_missing == 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
    {
        // Bare seto cl: analysis succeeds, generation validation rejects the
        // OF read before write.
        constexpr guest_ea kEa = 0x70012500u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes({0x55, 0x8B, 0xEC, 0x0F, 0x90, 0xC1, 0x5D, 0xC3},
                            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 3u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagOf) != 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 3u);
        CHECK((failure.flags_missing & kFlagOf) != 0);
    }
    {
        // mul edx leaves ZF undefined; the following jz reads a missing ZF.
        constexpr guest_ea kEa = 0x70012600u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
             0x00, 0x00, 0xF7, 0xE2, 0x74, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 15u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagZf) != 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 15u);
        CHECK((failure.flags_missing & kFlagZf) != 0);
    }
    {
        // seto cl writes only the low byte; the later 32-bit read of ECX is
        // missing the three untouched high bytes.
        constexpr guest_ea kEa = 0x70012700u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
             0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90, 0xC1, 0x8B, 0xC1, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 18u);
        CHECK(fact != nullptr);
        bool saw_ecx_high_missing = false;
        if (fact != nullptr) {
            for (const auto& read : fact->gpr_reads) {
                if (read.reg == Reg::ECX && read.missing_mask == 0x0Eu) {
                    saw_ecx_high_missing = true;
                }
            }
        }
        CHECK(saw_ecx_high_missing);
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::GprReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 18u);
        CHECK(failure.reg == Reg::ECX);
        CHECK(failure.byte_offset == 0);
        CHECK(failure.missing_mask == 0x0Eu);
    }
    {
        // idiv marks the tracked arithmetic flags undefined; the following jz
        // reads a missing ZF.
        constexpr guest_ea kEa = 0x70012800u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xB9, 0x02, 0x00,
             0x00, 0x00, 0xBA, 0x02, 0x00, 0x00, 0x00, 0xF7, 0xF9, 0x74, 0x00,
             0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 20u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagZf) != 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 20u);
        CHECK((failure.flags_missing & kFlagZf) != 0);
    }
    {
        // cdq preserves flags: cmp; cdq; jz keeps ZF defined and valid.
        constexpr guest_ea kEa = 0x70012900u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x39, 0xC0, 0x99,
             0x74, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 11u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK(fact->flags_read == kFlagZf);
            CHECK(fact->flags_missing == 0);
        }
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes.contains(Reg::EAX));
        CHECK(analysis.facts.exit_writes.contains(Reg::EDX));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
    {
        // cdq defines EDX for the immediately following idiv ecx: no missing
        // EDX bytes and no entry live-in.
        constexpr guest_ea kEa = 0x70012A00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xB9, 0x02, 0x00,
             0x00, 0x00, 0x99, 0xF7, 0xF9, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 14u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            for (const auto& read : fact->gpr_reads) {
                CHECK(read.missing_mask == 0);
            }
        }
        CHECK(analysis.facts.entry_live_in.mask() == 0);
        CHECK(analysis.facts.exit_writes ==
              RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
    {
        // idiv without a preceding cdq reads an undefined EDX and reports the
        // missing EDX bytes.
        constexpr guest_ea kEa = 0x70012B00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xB9, 0x02, 0x00,
             0x00, 0x00, 0xF7, 0xF9, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 13u);
        CHECK(fact != nullptr);
        bool saw_edx_missing = false;
        if (fact != nullptr) {
            for (const auto& read : fact->gpr_reads) {
                if (read.reg == Reg::EDX && read.missing_mask == 0x0Fu) {
                    saw_edx_missing = true;
                }
            }
        }
        CHECK(saw_edx_missing);
        CHECK(analysis.facts.entry_live_in.contains(Reg::EDX));
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::GprReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 13u);
        CHECK(failure.reg == Reg::EDX);
        CHECK(failure.byte_offset == 0);
        CHECK(failure.missing_mask == 0x0Fu);
    }
}

// --- ROL flag facts -------------------------------------------------------
void test_rol_flags() {
    {
        // test eax,eax defines ZF; rol eax,0Bh writes CF and marks OF
        // undefined but leaves ZF untouched, so the following jz has no
        // missing flag.
        constexpr guest_ea kEa = 0x70012C00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x85, 0xC0,
             0xC1, 0xC0, 0x0B, 0x74, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 13u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK(fact->flags_missing == 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
    {
        // rol eax,0Bh leaves OF undefined (count > 1); a following jo reads a
        // missing OF.
        constexpr guest_ea kEa = 0x70012D00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC1, 0xC0,
             0x0B, 0x70, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 11u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK((fact->flags_missing & kFlagOf) != 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(!validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind ==
              GenerationValidationFailureKind::FlagsReadBeforeWrite);
        CHECK(failure.insn_ea == kEa + 11u);
        CHECK((failure.flags_missing & kFlagOf) != 0);
    }
    {
        // rol eax,1 defines both CF and OF; the following jo has no missing
        // OF.
        constexpr guest_ea kEa = 0x70012E00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC1, 0xC0,
             0x01, 0x70, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 11u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK(fact->flags_missing == 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
    {
        // rol eax,0Bh defines CF for any nonzero count; the following jc has
        // no missing CF.
        constexpr guest_ea kEa = 0x70012F00u;
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        CHECK(analyze_bytes(
            {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC1, 0xC0,
             0x0B, 0x72, 0x00, 0x5D, 0xC3},
            kEa, &analysis, &diagnostic));
        const InsnDefinednessFact* fact = find_fact(analysis, kEa + 11u);
        CHECK(fact != nullptr);
        if (fact != nullptr) {
            CHECK(fact->flags_missing == 0);
        }
        GenerationValidationInputs inputs;
        GenerationValidationFailure failure;
        CHECK(validate_generation_inputs(analysis, inputs, &failure));
        CHECK(failure.kind == GenerationValidationFailureKind::None);
    }
}

void test_eh_push_cookie_generation_validation() {
    // Standard C++ EH frame with push-form GS cookie triple and a body that
    // writes EAX: the GS push reads an EAX already defined by prologue setup,
    // so there is no entry live-in or LocalReadBeforeWrite, and the canonical
    // exit_writes contain EAX.
    constexpr guest_ea kEa = 0x7001A000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x02, 0x99, 0x51, 0x00,
         0x64, 0xA1, 0, 0, 0, 0, 0x50, 0x83, 0xEC, 0x20,
         0x53, 0x56, 0x57, 0xA1, 0x68, 0x9A, 0x55, 0x00, 0x33, 0xC5,
         0x50, 0x8D, 0x45, 0xF4, 0x64, 0xA3, 0, 0, 0, 0,
         0xB8, 0x01, 0, 0, 0, 0x8B, 0x4D, 0xF4, 0x64, 0x89, 0x0D, 0, 0, 0, 0,
         0x59, 0x5F, 0x5E, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3},
        kEa, &analysis, &diagnostic));
    CHECK(analysis.facts.entry_live_in.mask() == 0);
    CHECK(analysis.facts.exit_writes.contains(Reg::EAX));
    const InsnDefinednessFact* push_fact = find_fact(analysis, kEa + 0x1Eu);
    CHECK(push_fact != nullptr);
    if (push_fact != nullptr) {
        bool saw_eax_read = false;
        for (const auto& read : push_fact->gpr_reads) {
            if (read.reg == Reg::EAX) {
                saw_eax_read = true;
                CHECK(read.missing_mask == 0);
            }
        }
        CHECK(saw_eax_read);
    }
    GenerationValidationInputs inputs;
    inputs.whole.require_exit_writes_contain_eax = true;
    GenerationValidationFailure failure;
    CHECK(validate_generation_inputs(analysis, inputs, &failure));
}

// Restricted frameless shape: ABI and entry live-in match, the call sets EAX
// (return_defs), callee-saved EDI/ESI are restored, and no post-call clobbered
// read is reported as gpr_clobbered.
void test_frameless_shape_validation_positive() {
    constexpr guest_ea kEa = 0x7001B000u;
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    CHECK(analyze_bytes(
        {0x56, 0x57,                    // push esi; push edi (entry saves)
         0x8B, 0xF9,                    // mov edi,ecx
         0x8D, 0x77, 0x10,             // lea esi,[edi+10h]
         0x56, 0x6A, 0x04,             // push esi; push 4
         0xE8, 0x00, 0x00, 0x00, 0x00, // call next (opaque direct)
         0x83, 0xC4, 0x08,             // add esp,8
         0x5F, 0x5E,                   // pop edi; pop esi
         0xC3},                        // ret
        kEa, &analysis, &diagnostic));
    const age::engine::codegen::AbiFacts projected =
        age::engine::codegen::abi_facts_from_analysis(analysis);
    CHECK(projected.stack_base_model ==
          age::engine::codegen::StackBaseModel::NoStackAccess);
    CHECK(!projected.frame_unknown);
    CHECK(projected.entry_live_in == RegSet::of(Reg::ECX));
    CHECK(projected.saved_restored.size() == 2);
    CHECK(projected.call_sites.size() == 1);
    age::engine::abi::GuestAbi abi;
    Diagnostic abi_diagnostic;
    CHECK(age::engine::abi::infer_generic_abi_from_facts(
        projected, kEa, age::engine::abi::EcxRolePolicy::AutoFromFacts,
        age::engine::abi::EcxRole::NotAParameter, &abi, &abi_diagnostic));
    CHECK(abi.writes == projected.exit_writes);
    GenerationValidationInputs inputs;
    inputs.abi = &abi;
    inputs.whole.entry_live_in = RegSet::of(Reg::ECX);
    inputs.whole.require_exit_writes_equal_abi = true;
    inputs.require_return_defs_contain_eax = true;
    inputs.allowed_entry_live_in = RegSet::of(Reg::ECX);
    GenerationValidationFailure failure;
    CHECK(validate_generation_inputs(analysis, inputs, &failure));
    CHECK(failure.kind == GenerationValidationFailureKind::None);
}

}  // namespace

int main() {
    test_flags_missing();
    test_local_missing();
    test_gpr_missing_and_allowed_entry_live_in();
    test_leave_epilogue_no_frame_live_in();
    test_hotpatch_entry_no_frame_live_in();
    test_after_restore();
    test_return_defs();
    test_whole_function();
    test_instruction_order();
    test_unified_generator_local_rejected();
    test_codegen_writes_from_facts();
    test_mul_setcc_flags();
    test_rol_flags();
    test_eh_push_cookie_generation_validation();
    test_frameless_shape_validation_positive();

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "generation_validation_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "generation_validation_probe: OK (%d checks; flags/local/GPR facts, "
        "after-restore, return_defs, whole constraints, allowed entry live-in, "
        "unified generator wiring, codegen_writes)\n",
        g_checks);
    return 0;
}
