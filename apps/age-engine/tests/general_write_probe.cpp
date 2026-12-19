// Module 03 general 32-bit guest memory write probe.
//
// Runs the single unified path (analyze_function -> abi_facts_from_analysis ->
// infer_generic_abi_from_facts -> FunctionTable -> resolve_call_plans ->
// generate_function) over synthetic fixtures: the 0x4D88B0-shaped store
// function, EAX-base immediate stores, ECX-base negative-displacement stores,
// six non-frame GPR bases with reg/imm sources, a caller/target direct call
// with a 1-stack-arg target, and the exact-{EAX} target-writes boundary.
// Negative fixtures first pass analysis/ABI/validation, then fail closed at
// the frame-plan or emitter-support gate (8-bit/RMW/indexed/absolute/frame/
// arg-slot writes); analysis-level rejections (16-bit store, ESP-relative
// write) stay rejected. The optional real branch (argv[1]) reads the AGE image
// read-only and locates 0x4D88B0 only as an identity fixture; it does not pin
// aggregate coverage counts and does not claim WinMain generation.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/call_plan.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_codegen.h"
#include "codegen/function_extent.h"
#include "codegen/function_identity.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "loader/pe_image.h"
#include "unified_generator_fixture.h"

namespace {

using age::engine::Diagnostic;
using age::engine::FnId;
using age::engine::ModuleId;
using age::engine::ModuleFnDesc;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::u64;
using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::EcxRole;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::GuestParam;
using age::engine::abi::Location;
using age::engine::abi::ModuleImageRange;
using age::engine::abi::NonRootFunctionDesc;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::abi::RootIssue;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::CallResolutionError;
using age::engine::codegen::CallResolutionInputs;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionAnalysisOptions;
using age::engine::codegen::FunctionExtent;
using age::engine::codegen::FunctionExtentInputs;
using age::engine::codegen::GenerateInputs;
using age::engine::codegen::LeafCodegenResult;
using age::engine::codegen::MemoryWrite;

namespace loader = age::engine::loader;

using Bytes = std::vector<u8>;

constexpr ModuleId kFixtureModuleId = 0xFFFFu;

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

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

std::size_t count_occurrences(const std::string& haystack,
                              const std::string& needle) {
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

LeafCodegenResult sentinel_result() {
    LeafCodegenResult out;
    out.symbol = "SENTINEL_SYMBOL";
    out.declaration = "SENTINEL_DECL";
    out.definition = "SENTINEL_DEF";
    return out;
}

bool is_sentinel(const LeafCodegenResult& out) {
    return out.symbol == "SENTINEL_SYMBOL" &&
           out.declaration == "SENTINEL_DECL" &&
           out.definition == "SENTINEL_DEF";
}

void print_diagnostic(const char* label, const Diagnostic& d) {
    std::fprintf(stderr, "  %s: code=%s form=%s reason=%s insn=%s\n", label,
                 d.code.c_str(), d.form.value_or("").c_str(),
                 d.reason.c_str(),
                 d.insn_ea.has_value() ? "yes" : "no");
}

bool insert_root(FunctionTable* table, guest_ea ea, std::size_t length,
                 const GuestAbi& abi) {
    ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = 0;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), 1,
                          RangeRole::NormalBody};
    return table->insert(root, abi, range, nullptr);
}

// Real ABI inference over the function's own canonical facts (no hand-written
// test ABI for positive fixtures).
bool analyze_and_infer(const Bytes& code, guest_ea ea,
                       FunctionAnalysis* analysis, AbiFacts* facts,
                       GuestAbi* abi, Diagnostic* diagnostic) {
    if (!age::engine::codegen::analyze_function(bytes_span(code), ea, analysis,
                                                diagnostic)) {
        return false;
    }
    *facts = age::engine::codegen::abi_facts_from_analysis(*analysis);
    if (!age::engine::abi::infer_generic_abi_from_facts(
            *facts, ea, EcxRole::NotAParameter, abi, diagnostic)) {
        return false;
    }
    return true;
}

void check_memory_write(const MemoryWrite& write, guest_ea ea, Reg base,
                        u32 disp, u8 width_bits) {
    CHECK(write.ea == ea);
    CHECK(write.base == base);
    CHECK(write.disp == disp);
    CHECK(write.width_bits == width_bits);
    CHECK(!write.has_index);
    CHECK(write.index == Reg::NONE);
    CHECK(write.scale == 1);
}

void check_4d88b0_abi(const AbiFacts& facts, const GuestAbi& abi) {
    CHECK(facts.exit_writes.contains(Reg::EAX));
    CHECK(facts.exit_writes.contains(Reg::ECX));
    CHECK(abi.arg_area_mode == ArgAreaMode::Direct);
    CHECK(abi.params.size() == 1);
    if (abi.params.size() == 1) {
        CHECK(abi.params[0].loc.kind == Location::Kind::Stack);
        CHECK(abi.params[0].loc.stack_off == 0);
        CHECK(abi.params[0].loc.size == 4);
        CHECK(abi.params[0].cls == AbiClass::I32);
    }
    CHECK(abi.ret.kind == RetKind::I32);
    CHECK(abi.ret.regs.contains(Reg::EAX));
    CHECK(abi.cleanup.owner == CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.this_unused);
    CHECK(abi.writes.contains(Reg::EAX));
    CHECK(abi.writes.contains(Reg::ECX));
}

// 0x4D88B0-shaped synthetic body: standard EBP frame, [ebp+8] -> ECX, zero
// EAX, four 32-bit stores through ECX at 0/4/8/0xC.
const Bytes k4d88b0Shape = {
    0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x01, 0x89,
    0x41, 0x04, 0x89, 0x41, 0x08, 0x89, 0x41, 0x0C, 0x5D, 0xC3,
};

std::string expected_4d88b0_definition() {
    return "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0) {\n"
           "    u32 r_eax = 0u;\n"
           "    u32 r_ecx = 0u;\n"
           "    u32 r_edx = 0u;\n"
           "    u32 r_ebx = 0u;\n"
           "    u32 r_esi = 0u;\n"
           "    u32 r_edi = 0u;\n"
           "L_70001000:\n"
           "{\n"
           "        r_ecx = a0;\n"
           "        r_eax = 0u;\n"
           "        age::engine::mem::wr32(base, r_ecx, r_eax);\n"
           "        age::engine::mem::wr32(base, (r_ecx + 0x00000004u), "
           "r_eax);\n"
           "        age::engine::mem::wr32(base, (r_ecx + 0x00000008u), "
           "r_eax);\n"
           "        age::engine::mem::wr32(base, (r_ecx + 0x0000000cu), "
           "r_eax);\n"
           "        return r_eax;\n"
           "}\n"
           "}";
}

// ---------------------------------------------------------------------------
// Positive fixtures.
// ---------------------------------------------------------------------------
void test_positive_4d88b0_shape() {
    constexpr guest_ea kEa = 0x70001000u;
    FunctionAnalysis analysis;
    AbiFacts facts;
    GuestAbi abi;
    Diagnostic diagnostic;
    CHECK(analyze_and_infer(k4d88b0Shape, kEa, &analysis, &facts, &abi,
                            &diagnostic));
    CHECK(analysis.function_ea == kEa);
    CHECK(analysis.facts.exit_writes.contains(Reg::EAX));
    CHECK(analysis.facts.exit_writes.contains(Reg::ECX));
    CHECK(facts.memory_reads.empty());
    CHECK(facts.memory_writes.size() == 4);
    if (facts.memory_writes.size() == 4) {
        check_memory_write(facts.memory_writes[0], kEa + 0x08u, Reg::ECX, 0u,
                           32);
        check_memory_write(facts.memory_writes[1], kEa + 0x0Au, Reg::ECX, 4u,
                           32);
        check_memory_write(facts.memory_writes[2], kEa + 0x0Du, Reg::ECX, 8u,
                           32);
        check_memory_write(facts.memory_writes[3], kEa + 0x10u, Reg::ECX, 12u,
                           32);
    }
    CHECK(facts.stack_arg_reads.size() == 1);
    if (facts.stack_arg_reads.size() == 1) {
        CHECK(facts.stack_arg_reads[0].ebp_relative);
        CHECK(facts.stack_arg_reads[0].ebp_disp == 8u);
        CHECK(facts.stack_arg_reads[0].width_bits == 32);
    }
    check_4d88b0_abi(facts, abi);

    FunctionTable table;
    CHECK(insert_root(&table, kEa, k4d88b0Shape.size(), abi));
    const FunctionEntry* entry = table.find_by_ea(kEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    LeafCodegenResult result;
    Diagnostic gen_diagnostic;
    gen_diagnostic.schema_version = 0;
    gen_diagnostic.code = "UNTOUCHED";
    CHECK(age::engine::codegen::unified_test::generate_unified_function(
        *entry, bytes_span(k4d88b0Shape), table, &result, &gen_diagnostic));
    CHECK(gen_diagnostic.code == "UNTOUCHED");
    CHECK(result.symbol == "age::engine::generated::lift_fn_1_70001000");
    CHECK(result.declaration ==
          "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0);");
    CHECK(result.definition == expected_4d88b0_definition());
    CHECK(count_occurrences(result.definition,
                            "age::engine::mem::wr32(") == 4);
    CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
    CHECK(result.definition.find("age::engine::mem::rd") == std::string::npos);
    if (result.definition != expected_4d88b0_definition()) {
        std::fprintf(stderr, "--- actual definition ---\n%s\n",
                     result.definition.c_str());
    }
}

void test_positive_eax_immediates() {
    constexpr guest_ea kEa = 0x70001000u;
    // push ebp; mov ebp,esp; mov eax,[ebp+8];
    // mov dword [eax],0; mov dword [eax+8],0x12345678; pop ebp; ret
    const Bytes body = {
        0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC7, 0x00, 0x00, 0x00, 0x00,
        0x00, 0xC7, 0x40, 0x08, 0x78, 0x56, 0x34, 0x12, 0x5D, 0xC3,
    };
    FunctionAnalysis analysis;
    AbiFacts facts;
    GuestAbi abi;
    Diagnostic diagnostic;
    CHECK(analyze_and_infer(body, kEa, &analysis, &facts, &abi, &diagnostic));
    CHECK(facts.memory_writes.size() == 2);
    if (facts.memory_writes.size() == 2) {
        check_memory_write(facts.memory_writes[0], kEa + 0x06u, Reg::EAX, 0u,
                           32);
        check_memory_write(facts.memory_writes[1], kEa + 0x0Cu, Reg::EAX, 8u,
                           32);
    }
    CHECK(abi.writes.contains(Reg::EAX));
    CHECK(abi.params.size() == 1);

    FunctionTable table;
    CHECK(insert_root(&table, kEa, body.size(), abi));
    const FunctionEntry* entry = table.find_by_ea(kEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    LeafCodegenResult result;
    Diagnostic gen_diagnostic;
    CHECK(age::engine::codegen::unified_test::generate_unified_function(
        *entry, bytes_span(body), table, &result, &gen_diagnostic));
    CHECK(result.definition.find(
              "age::engine::mem::wr32(base, r_eax, 0x00000000u);") !=
          std::string::npos);
    CHECK(result.definition.find(
              "age::engine::mem::wr32(base, (r_eax + 0x00000008u), "
              "0x12345678u);") != std::string::npos);
    CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
    CHECK(count_occurrences(result.definition,
                            "age::engine::mem::wr32(") == 2);
}

void test_positive_ecx_negative_disp() {
    constexpr guest_ea kEa = 0x70001000u;
    // push ebp; mov ebp,esp; mov ecx,[ebp+8]; xor eax,eax;
    // mov dword [ecx-4],eax; pop ebp; ret
    const Bytes body = {
        0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x41, 0xFC,
        0x5D, 0xC3,
    };
    FunctionAnalysis analysis;
    AbiFacts facts;
    GuestAbi abi;
    Diagnostic diagnostic;
    CHECK(analyze_and_infer(body, kEa, &analysis, &facts, &abi, &diagnostic));
    CHECK(facts.memory_writes.size() == 1);
    if (facts.memory_writes.size() == 1) {
        check_memory_write(facts.memory_writes[0], kEa + 0x08u, Reg::ECX,
                           0xFFFFFFFCu, 32);
    }
    CHECK(facts.exit_writes.contains(Reg::EAX));
    CHECK(facts.exit_writes.contains(Reg::ECX));
    CHECK(abi.writes.contains(Reg::EAX));
    CHECK(abi.writes.contains(Reg::ECX));

    FunctionTable table;
    CHECK(insert_root(&table, kEa, body.size(), abi));
    const FunctionEntry* entry = table.find_by_ea(kEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    LeafCodegenResult result;
    Diagnostic gen_diagnostic;
    CHECK(age::engine::codegen::unified_test::generate_unified_function(
        *entry, bytes_span(body), table, &result, &gen_diagnostic));
    CHECK(result.definition.find(
              "age::engine::mem::wr32(base, (r_ecx + 0xfffffffcu), "
              "r_eax);") != std::string::npos);
    CHECK(count_occurrences(result.definition,
                            "age::engine::mem::wr32(") == 1);
}

struct GprBaseCase {
    const char* name;
    u8 index;
    Reg reg;
};

void test_six_gpr_bases() {
    // Each base is loaded from the stack argument; EAX is defined (zeroed when
    // it is not the base) so the I32/EAX return contract and exit_writes are
    // satisfied. Two stores per base: [base] = 0xA5A5A5A5, [base+8] = EAX.
    const GprBaseCase cases[] = {
        {"r_eax", 0, Reg::EAX}, {"r_ecx", 1, Reg::ECX},
        {"r_edx", 2, Reg::EDX}, {"r_ebx", 3, Reg::EBX},
        {"r_esi", 6, Reg::ESI}, {"r_edi", 7, Reg::EDI},
    };
    guest_ea ea = 0x70001000u;
    for (const GprBaseCase& item : cases) {
        const u8 index = item.index;
        Bytes body;
        body.push_back(0x55);
        body.push_back(0x8B);
        body.push_back(0xEC);
        // mov <base>,[ebp+8]
        body.push_back(0x8B);
        body.push_back(static_cast<u8>(0x40u | (index << 3) | 5u));
        body.push_back(0x08);
        if (index != 0) {
            // xor eax,eax (zero the return register)
            body.push_back(0x33);
            body.push_back(0xC0);
        }
        // mov dword [<base>], 0xA5A5A5A5 (C7 /0, rm = base, no displacement)
        body.push_back(0xC7);
        body.push_back(index);
        body.push_back(0xA5);
        body.push_back(0xA5);
        body.push_back(0xA5);
        body.push_back(0xA5);
        // mov [<base>+8], eax (89 /r, reg = EAX, rm = base, disp8 8)
        body.push_back(0x89);
        body.push_back(static_cast<u8>(0x40u | index));
        body.push_back(0x08);
        body.push_back(0x5D);
        body.push_back(0xC3);

        FunctionAnalysis analysis;
        AbiFacts facts;
        GuestAbi abi;
        Diagnostic diagnostic;
        CHECK(analyze_and_infer(body, ea, &analysis, &facts, &abi,
                                &diagnostic));
        const guest_ea first_store_ea = ea + (index != 0 ? 0x08u : 0x06u);
        const guest_ea second_store_ea = first_store_ea + 6u;
        CHECK(facts.memory_writes.size() == 2);
        if (facts.memory_writes.size() == 2) {
            check_memory_write(facts.memory_writes[0], first_store_ea,
                               item.reg, 0u, 32);
            check_memory_write(facts.memory_writes[1], second_store_ea,
                               item.reg, 8u, 32);
        }
        CHECK(facts.exit_writes.contains(Reg::EAX));
        CHECK(facts.exit_writes.contains(item.reg));
        CHECK(abi.writes == facts.exit_writes);
        CHECK(abi.params.size() == 1);

        FunctionTable table;
        CHECK(insert_root(&table, ea, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            ea += 0x100u;
            continue;
        }
        LeafCodegenResult result;
        Diagnostic gen_diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *entry, bytes_span(body), table, &result, &gen_diagnostic));
        const std::string first_line =
            std::string("age::engine::mem::wr32(base, ") + item.name +
            ", 0xa5a5a5a5u);";
        const std::string second_line =
            std::string("age::engine::mem::wr32(base, (") + item.name +
            " + 0x00000008u), r_eax);";
        CHECK(result.definition.find(first_line) != std::string::npos);
        CHECK(result.definition.find(second_line) != std::string::npos);
        CHECK(count_occurrences(result.definition,
                                "age::engine::mem::wr32(") == 2);
        CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
        if (result.definition.find(first_line) == std::string::npos ||
            result.definition.find(second_line) == std::string::npos) {
            std::fprintf(stderr, "base=%s definition mismatch:\n%s\n",
                         item.name, result.definition.c_str());
        }
        ea += 0x100u;
    }
}

void test_caller_target_positive() {
    constexpr guest_ea kCallerEa = 0x70001000u;
    constexpr guest_ea kTargetEa = 0x70002000u;
    // target: push ebp; mov ebp,esp; mov eax,[ebp+8]; mov [eax],0; pop ebp; ret
    const Bytes target = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC7, 0x00,
                          0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3};
    // caller: push ebp; mov ebp,esp; push 0; call target; add esp,4;
    //         xor eax,eax; pop ebp; ret
    Bytes caller = {0x55, 0x8B, 0xEC, 0x6A, 0x00, 0xE8, 0x00, 0x00, 0x00,
                    0x00, 0x83, 0xC4, 0x04, 0x33, 0xC0, 0x5D, 0xC3};
    const u32 rel =
        static_cast<u32>(kTargetEa - (kCallerEa + 0x0Au));
    caller[6] = static_cast<u8>(rel & 0xFFu);
    caller[7] = static_cast<u8>((rel >> 8) & 0xFFu);
    caller[8] = static_cast<u8>((rel >> 16) & 0xFFu);
    caller[9] = static_cast<u8>((rel >> 24) & 0xFFu);

    FunctionAnalysis target_analysis;
    AbiFacts target_facts;
    GuestAbi target_abi;
    Diagnostic diagnostic;
    CHECK(analyze_and_infer(target, kTargetEa, &target_analysis, &target_facts,
                            &target_abi, &diagnostic));
    CHECK(target_abi.params.size() == 1);
    CHECK(target_abi.writes == RegSet::of(Reg::EAX));
    CHECK(target_facts.memory_writes.size() == 1);
    if (target_facts.memory_writes.size() == 1) {
        check_memory_write(target_facts.memory_writes[0], kTargetEa + 0x06u,
                           Reg::EAX, 0u, 32);
    }

    FunctionAnalysis caller_analysis;
    AbiFacts caller_facts;
    GuestAbi caller_abi;
    CHECK(analyze_and_infer(caller, kCallerEa, &caller_analysis,
                            &caller_facts, &caller_abi, &diagnostic));
    CHECK(caller_facts.exit_writes == RegSet::of(Reg::EAX));
    CHECK(caller_abi.writes == RegSet::of(Reg::EAX));
    CHECK(caller_abi.params.empty());

    FunctionTable table;
    CHECK(insert_root(&table, kTargetEa, target.size(), target_abi));
    CHECK(insert_root(&table, kCallerEa, caller.size(), caller_abi));
    const FunctionEntry* target_entry = table.find_by_ea(kTargetEa);
    const FunctionEntry* caller_entry = table.find_by_ea(kCallerEa);
    CHECK(target_entry != nullptr);
    CHECK(caller_entry != nullptr);
    if (target_entry == nullptr || caller_entry == nullptr) {
        return;
    }

    // The target itself generates through the general-write emitter.
    LeafCodegenResult target_result;
    Diagnostic target_diag;
    CHECK(age::engine::codegen::unified_test::generate_unified_function(
        *target_entry, bytes_span(target), table, &target_result,
        &target_diag));
    CHECK(count_occurrences(target_result.definition,
                            "age::engine::mem::wr32(base, r_eax, "
                            "0x00000000u);") == 1);
    CHECK(target_result.definition.find("age::engine::mem::rd") ==
          std::string::npos);

    // The caller emits a direct host call to the target and no wr32 itself.
    LeafCodegenResult caller_result;
    Diagnostic caller_diag;
    CHECK(age::engine::codegen::unified_test::generate_unified_function(
        *caller_entry, bytes_span(caller), table, &caller_result,
        &caller_diag));
    const std::string target_symbol =
        age::engine::codegen::generated_function_symbol(*target_entry);
    CHECK(count_occurrences(caller_result.definition, target_symbol) == 1);
    CHECK(caller_result.definition.find("age::engine::mem::wr32(") ==
          std::string::npos);
}

void test_caller_target_writes_negative() {
    constexpr guest_ea kCallerEa = 0x70001000u;
    constexpr guest_ea kTargetEa = 0x70002000u;
    // Target writes {EAX,ECX}: the 0x4D88B0 shape is still blocked as a call
    // target by the exact-{EAX} target-writes contract.
    const Bytes target = k4d88b0Shape;
    Bytes caller = {0x55, 0x8B, 0xEC, 0x6A, 0x00, 0xE8, 0x00, 0x00, 0x00,
                    0x00, 0x83, 0xC4, 0x04, 0x33, 0xC0, 0x5D, 0xC3};
    const u32 rel =
        static_cast<u32>(kTargetEa - (kCallerEa + 0x0Au));
    caller[6] = static_cast<u8>(rel & 0xFFu);
    caller[7] = static_cast<u8>((rel >> 8) & 0xFFu);
    caller[8] = static_cast<u8>((rel >> 16) & 0xFFu);
    caller[9] = static_cast<u8>((rel >> 24) & 0xFFu);

    FunctionAnalysis target_analysis;
    AbiFacts target_facts;
    GuestAbi target_abi;
    Diagnostic diagnostic;
    CHECK(analyze_and_infer(target, kTargetEa, &target_analysis, &target_facts,
                            &target_abi, &diagnostic));
    CHECK(target_abi.writes.contains(Reg::EAX));
    CHECK(target_abi.writes.contains(Reg::ECX));
    CHECK(target_abi.writes != RegSet::of(Reg::EAX));

    FunctionAnalysis caller_analysis;
    AbiFacts caller_facts;
    GuestAbi caller_abi;
    CHECK(analyze_and_infer(caller, kCallerEa, &caller_analysis,
                            &caller_facts, &caller_abi, &diagnostic));
    CHECK(caller_abi.writes == RegSet::of(Reg::EAX));
    CHECK(caller_abi.params.empty());

    FunctionTable table;
    CHECK(insert_root(&table, kTargetEa, target.size(), target_abi));
    CHECK(insert_root(&table, kCallerEa, caller.size(), caller_abi));
    const FunctionEntry* caller_entry = table.find_by_ea(kCallerEa);
    CHECK(caller_entry != nullptr);
    if (caller_entry == nullptr) {
        return;
    }
    LeafCodegenResult out = sentinel_result();
    Diagnostic gen_diag;
    const bool ok =
        age::engine::codegen::unified_test::generate_unified_function(
            *caller_entry, bytes_span(caller), table, &out, &gen_diag);
    CHECK(!ok);
    if (ok) {
        std::fprintf(stderr,
                     "target-writes negative unexpectedly generated\n");
        return;
    }
    CHECK(gen_diag.code == "gen.abi_missing");
    CHECK(gen_diag.form.has_value() &&
          gen_diag.form.value() == "function_call_target_writes");
    CHECK(gen_diag.insn_ea.has_value() &&
          gen_diag.insn_ea.value() == kCallerEa + 0x05u);
    CHECK(gen_diag.mnemonic.has_value() && gen_diag.mnemonic.value() == "call");
    CHECK(is_sentinel(out));
    if (gen_diag.form.value_or("") != "function_call_target_writes") {
        print_diagnostic("target_writes", gen_diag);
    }
}

// ---------------------------------------------------------------------------
// Negative fixtures: complete functions that pass analysis/inference/table,
// then fail closed at the gate under test.
// ---------------------------------------------------------------------------
void expect_generation_failure(const Bytes& code, guest_ea ea,
                               const char* expected_code,
                               const char* expected_form,
                               guest_ea expected_insn, const char* label) {
    FunctionAnalysis analysis;
    AbiFacts facts;
    GuestAbi abi;
    Diagnostic diagnostic;
    if (!analyze_and_infer(code, ea, &analysis, &facts, &abi, &diagnostic)) {
        std::fprintf(stderr,
                     "FAIL %s: fixture did not reach generation "
                     "(analyze/infer failed)\n",
                     label);
        print_diagnostic(label, diagnostic);
        ++g_failures;
        return;
    }
    CHECK(facts.exit_writes == abi.writes);
    FunctionTable table;
    CHECK(insert_root(&table, ea, code.size(), abi));
    const FunctionEntry* entry = table.find_by_ea(ea);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    LeafCodegenResult out = sentinel_result();
    Diagnostic gen_diag;
    gen_diag.code = "UNTOUCHED";
    const bool ok =
        age::engine::codegen::unified_test::generate_unified_function(
            *entry, bytes_span(code), table, &out, &gen_diag);
    CHECK(!ok);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: generation succeeded\n", label);
        return;
    }
    CHECK(gen_diag.code == expected_code);
    CHECK(gen_diag.form.has_value() && gen_diag.form.value() == expected_form);
    CHECK(gen_diag.insn_ea.has_value() &&
          gen_diag.insn_ea.value() == expected_insn);
    CHECK(gen_diag.fn_ea.has_value() && gen_diag.fn_ea.value() == ea);
    CHECK(is_sentinel(out));
    if (gen_diag.code != expected_code ||
        gen_diag.form.value_or("") != expected_form ||
        !gen_diag.insn_ea.has_value() ||
        gen_diag.insn_ea.value() != expected_insn) {
        print_diagnostic(label, gen_diag);
    }
}

void test_support_negatives() {
    constexpr guest_ea kEa = 0x70001000u;
    // 8-bit general write: mov byte [ecx], al
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x88, 0x01, 0x5D,
         0xC3},
        kEa, "gen.form_unsupported", "function_emit", kEa + 0x08u,
        "8-bit general write");
    // RMW general write: or dword [ecx], 1
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x83, 0x09, 0x01,
         0x5D, 0xC3},
        kEa, "gen.form_unsupported", "function_emit", kEa + 0x08u,
        "RMW general write");
    // Indexed general write: mov [ecx+eax*4], eax
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x89, 0x04, 0x81,
         0x5D, 0xC3},
        kEa, "gen.form_unsupported", "function_emit", kEa + 0x08u,
        "indexed general write");
    // Absolute destination: mov [0x12345678], eax
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x33, 0xC0, 0x89, 0x05, 0x78, 0x56, 0x34, 0x12,
         0x5D, 0xC3},
        kEa, "gen.form_unsupported", "function_emit", kEa + 0x05u,
        "absolute destination");
    // Frame-indexed write without a FramePlan: mov [ebp+ecx*4-4], edx
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x33, 0xD2, 0x89,
         0x54, 0x8D, 0xFC, 0x5D, 0xC3},
        kEa, "gen.frame_plan_missing", "function_frame_plan", kEa + 0x0Au,
        "frame-indexed write without FramePlan");
    // EBP frame-other write: mov [ebp], eax
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x33, 0xC0, 0x89, 0x45, 0x00, 0x5D, 0xC3}, kEa,
        "gen.form_unsupported", "function_emit", kEa + 0x05u,
        "frame-other write");
    // Argument-slot write: mov [ebp+8], eax (StackArg is not a general base)
    expect_generation_failure(
        {0x55, 0x8B, 0xEC, 0x33, 0xC0, 0x89, 0x45, 0x08, 0x5D, 0xC3}, kEa,
        "gen.form_unsupported", "function_emit", kEa + 0x05u,
        "argument-slot write");
}

void expect_analysis_failure(const Bytes& code, guest_ea ea,
                             const char* expected_code,
                             const char* expected_form, guest_ea expected_insn,
                             const char* label) {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool ok = age::engine::codegen::analyze_function(
        bytes_span(code), ea, &analysis, &diagnostic);
    CHECK(!ok);
    if (ok) {
        std::fprintf(stderr, "FAIL %s: analysis succeeded\n", label);
        return;
    }
    CHECK(diagnostic.code == expected_code);
    CHECK(diagnostic.form.has_value() && diagnostic.form.value() == expected_form);
    CHECK(diagnostic.insn_ea.has_value() &&
          diagnostic.insn_ea.value() == expected_insn);
    if (diagnostic.code != expected_code ||
        diagnostic.form.value_or("") != expected_form ||
        !diagnostic.insn_ea.has_value() ||
        diagnostic.insn_ea.value() != expected_insn) {
        print_diagnostic(label, diagnostic);
    }
}

void test_analysis_negatives() {
    constexpr guest_ea kEa = 0x70001000u;
    // 16-bit store: mov word [ecx], ax (operand-size override is rejected by
    // the unified classifier; the store is outside the 8/32-bit table).
    expect_analysis_failure(
        {0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08, 0x33, 0xC0, 0x66, 0x89, 0x01,
         0x5D, 0xC3},
        kEa, "gen.form_unsupported", "gen_instruction", kEa + 0x08u,
        "16-bit store");
    // ESP-relative write: mov [esp+4], eax
    expect_analysis_failure(
        {0x55, 0x8B, 0xEC, 0x33, 0xC0, 0x89, 0x44, 0x24, 0x04, 0x5D, 0xC3},
        kEa, "gen.esp_unsupported", "gen_instruction", kEa + 0x05u,
        "ESP-relative write");
}

// ---------------------------------------------------------------------------
// Real-AGE branch: 0x4D88B0 is only a fixture identity locator.
// ---------------------------------------------------------------------------
bool read_image_bytes(const loader::PeImage& image, guest_ea begin,
                      guest_ea end, std::vector<u8>* out) {
    out->clear();
    out->reserve(static_cast<std::size_t>(end - begin));
    for (guest_ea ea = begin; ea < end; ++ea) {
        if (ea < image.image_base) {
            return false;
        }
        const u32 rva = ea - image.image_base;
        const loader::PeSection* section = image.section_of_rva(rva);
        if (section == nullptr) {
            return false;
        }
        const u64 delta = static_cast<u64>(rva) - section->va;
        if (delta >= section->raw_size || delta >= section->vsize) {
            return false;
        }
        const u64 offset = static_cast<u64>(section->raw_offset) + delta;
        if (offset >= image.bytes.size()) {
            return false;
        }
        out->push_back(image.bytes[static_cast<std::size_t>(offset)]);
    }
    return true;
}

void test_real_asset(const std::string& asset) {
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[general-write-real] asset=%s loaded=%s error='%s'\n",
                asset.c_str(), loaded ? "yes" : "no", error.c_str());
    CHECK(loaded);
    if (!loaded) {
        return;
    }
    constexpr guest_ea kEa = 0x004D88B0u;  // identity locator only
    const guest_ea entry_ea = image.image_base + image.entry_rva;
    const std::vector<guest_ea> others = {entry_ea};
    FunctionExtentInputs extent_inputs;
    extent_inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    FunctionExtent extent;
    const bool extent_ok = age::engine::codegen::recover_function_extent(
        image, kFixtureModuleId, kEa, extent_inputs, &extent, &error);
    std::printf(
        "[general-write-real] extent complete=%d ranges=%zu insns=%zu "
        "error='%s'\n",
        extent.complete ? 1 : 0, extent.normal_ranges.size(),
        extent.reachable_instructions, error.c_str());
    CHECK(extent_ok);
    if (!extent_ok) {
        return;
    }
    CHECK(!extent.normal_ranges.empty());
    CHECK(extent.normal_ranges.front().begin == kEa);
    CHECK(extent.complete);
    if (extent.normal_ranges.empty()) {
        return;
    }

    const guest_ea hull_begin = extent.normal_ranges.front().begin;
    const guest_ea hull_end = extent.normal_ranges.back().end;
    std::vector<u8> hull(static_cast<std::size_t>(hull_end - hull_begin), 0);
    for (const CodeRange& range : extent.normal_ranges) {
        std::vector<u8> bytes;
        CHECK(read_image_bytes(image, range.begin, range.end, &bytes));
        if (bytes.size() !=
            static_cast<std::size_t>(range.end - range.begin)) {
            CHECK(false);
            return;
        }
        std::copy(bytes.begin(), bytes.end(),
                  hull.begin() + static_cast<std::ptrdiff_t>(range.begin -
                                                             hull_begin));
    }

    FunctionAnalysisOptions options;
    options.normal_ranges = std::span<const CodeRange>(
        extent.normal_ranges.data(), extent.normal_ranges.size());
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    const bool analyzed = age::engine::codegen::analyze_function(
        std::span<const u8>(hull.data(), hull.size()), kEa, options, &analysis,
        &diagnostic);
    CHECK(analyzed);
    if (!analyzed) {
        print_diagnostic("real analyze", diagnostic);
        return;
    }
    CHECK(analysis.function_ea == kEa);
    CHECK(analysis.normal_ranges == extent.normal_ranges);

    const AbiFacts facts = age::engine::codegen::abi_facts_from_analysis(
        analysis);
    CHECK(facts.memory_reads.empty());
    CHECK(facts.memory_writes.size() == 4);
    const u32 expected_disps[4] = {0u, 4u, 8u, 12u};
    if (facts.memory_writes.size() == 4) {
        for (std::size_t i = 0; i < 4; ++i) {
            check_memory_write(facts.memory_writes[i],
                               facts.memory_writes[i].ea, Reg::ECX,
                               expected_disps[i], 32);
        }
        CHECK(facts.memory_writes[0].ea == kEa + 0x08u);
        CHECK(facts.memory_writes[1].ea == kEa + 0x0Au);
        CHECK(facts.memory_writes[2].ea == kEa + 0x0Du);
        CHECK(facts.memory_writes[3].ea == kEa + 0x10u);
    }
    CHECK(facts.stack_arg_reads.size() == 1);
    if (facts.stack_arg_reads.size() == 1) {
        CHECK(facts.stack_arg_reads[0].ebp_relative);
        CHECK(facts.stack_arg_reads[0].ebp_disp == 8u);
        CHECK(facts.stack_arg_reads[0].width_bits == 32);
    }
    CHECK(facts.exit_writes.contains(Reg::EAX));
    CHECK(facts.exit_writes.contains(Reg::ECX));

    GuestAbi guest_abi;
    Diagnostic abi_diagnostic;
    const bool inferred = age::engine::abi::infer_generic_abi_from_facts(
        facts, kEa, EcxRole::NotAParameter, &guest_abi, &abi_diagnostic);
    CHECK(inferred);
    if (!inferred) {
        print_diagnostic("real abi", abi_diagnostic);
        return;
    }
    check_4d88b0_abi(facts, guest_abi);
    CHECK(guest_abi.writes == facts.exit_writes);

    FunctionTable table;
    RootIssue issue;
    CHECK(table.add_module_image(
        ModuleImageRange{kFixtureModuleId, image.image_base,
                         image.size_of_image},
        &issue));
    NonRootFunctionDesc desc;
    desc.module_id = kFixtureModuleId;
    desc.ea = kEa;
    desc.rva = static_cast<u32>(kEa - image.image_base);
    FnId fn = 0;
    CHECK(table.register_module_function(desc, &fn, &issue));
    CHECK(table.attach_function_abi(fn, guest_abi, &issue));
    const FunctionEntry* entry = table.find_by_ea(kEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    FunctionEntry caller = *entry;
    caller.ranges = extent.normal_ranges;

    CallResolutionInputs resolution_inputs{caller, analysis, table};
    std::vector<CallEmitPlan> plans;
    CallResolutionError resolution_error;
    const bool resolved = age::engine::codegen::resolve_call_plans(
        resolution_inputs, &plans, &resolution_error);
    CHECK(resolved);
    if (!resolved) {
        std::fprintf(stderr, "real resolve_call_plans failed: %s\n",
                     resolution_error.reason.c_str());
        return;
    }
    CHECK(plans.empty());
    CHECK(analysis.facts.call_sites.empty());

    GenerateInputs inputs;
    inputs.calls = std::span<const CallEmitPlan>(plans.data(), plans.size());
    LeafCodegenResult result;
    Diagnostic gen_diag;
    const bool generated = age::engine::codegen::generate_function(
        caller, analysis, inputs, &result, &gen_diag);
    CHECK(generated);
    if (!generated) {
        print_diagnostic("real generate", gen_diag);
        return;
    }
    CHECK(!result.symbol.empty());
    CHECK(!result.declaration.empty());
    CHECK(!result.definition.empty());
    CHECK(result.symbol ==
          "age::engine::generated::lift_fn_65535_004d88b0");
    CHECK(count_occurrences(result.definition,
                            "age::engine::mem::wr32(") == 4);
    CHECK(result.definition.find("age::engine::mem::rd32(") ==
          std::string::npos);
    CHECK(result.definition.find("age::engine::mem::rd8(") ==
          std::string::npos);
    CHECK(result.definition.find("reinterpret_cast") == std::string::npos);
    std::printf(
        "[general-write-real] 0x4D88B0 generated symbol_bytes=%zu "
        "definition_bytes=%zu wr32=%zu\n",
        result.symbol.size(), result.definition.size(),
        count_occurrences(result.definition, "age::engine::mem::wr32("));
}

void test_synthetic() {
    test_positive_4d88b0_shape();
    test_positive_eax_immediates();
    test_positive_ecx_negative_disp();
    test_six_gpr_bases();
    test_caller_target_positive();
    test_caller_target_writes_negative();
    test_support_negatives();
    test_analysis_negatives();
}

}  // namespace

int main(int argc, char** argv) {
    test_synthetic();
    if (argc > 1) {
        test_real_asset(argv[1]);
    }
    std::printf("[general-write] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
