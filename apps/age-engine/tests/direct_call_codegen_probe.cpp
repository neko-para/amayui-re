// Module 03 R4a-3 probe: direct-call generator shape and negatives through
// the test-only unified helper (analyze_function -> resolve_call_plans ->
// generate_function). Covers the generic emitter-support/caller-ABI
// fail-closed checks, the {EAX,ECX,EDX} target writes / {EAX} return contract
// and six value-GPR call arguments. Synthetic byte fixtures only; expected values come
// from the x86 encodings and the generic generator contract. No AGE asset, old
// emulator, AOT or .lst is used as an oracle.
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
#include "codegen/abi_facts.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_codegen.h"
#include "codegen/function_identity.h"
#include "codegen/import_thunks.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "loader/pe_image.h"
#include "unified_generator_fixture.h"

namespace {

namespace loader = age::engine::loader;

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
using age::engine::codegen::LeafCodegenResult;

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
                  u16 ret_imm, bool unique_ret = true,
                  u8 normal_ret_count = 1) {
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
    abi.cleanup.unique_ret = unique_ret;
    abi.cleanup.normal_ret_count = normal_ret_count;
    abi.writes = writes;
    return abi;
}

GuestAbi make_this_abi(RegSet writes, CleanupOwner owner, u16 ret_imm) {
    GuestAbi abi = make_abi(0, writes, owner, ret_imm);
    GuestParam this_param;
    this_param.index = 0;
    this_param.cls = AbiClass::I32;
    this_param.size = 4;
    this_param.is_this = true;
    this_param.loc.kind = Location::Kind::Reg;
    this_param.loc.reg = Reg::ECX;
    this_param.loc.reg_hi = Reg::NONE;
    this_param.loc.reg_width = 32;
    this_param.loc.size = 4;
    abi.params.push_back(this_param);
    abi.params_count = 1;
    abi.this_unused = false;
    abi.this_loc.kind = Location::Kind::Reg;
    abi.this_loc.reg = Reg::ECX;
    abi.this_loc.reg_hi = Reg::NONE;
    abi.this_loc.reg_width = 32;
    abi.this_loc.size = 4;
    return abi;
}

GuestAbi make_this_stack_abi(RegSet writes, CleanupOwner owner, u16 ret_imm,
                             std::size_t stack_params) {
    GuestAbi abi = make_this_abi(writes, owner, ret_imm);
    for (std::size_t i = 0; i < stack_params; ++i) {
        GuestParam p;
        p.index = static_cast<u16>(abi.params.size());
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
    abi.params_count = static_cast<u16>(abi.params.size());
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

// Copy of an entry with a substituted GuestAbi. The ABI identity is kept
// consistent so shape checks (not the identity check) decide the outcome.
FunctionEntry with_abi(const FunctionEntry& base, const GuestAbi& abi) {
    FunctionEntry entry = base;
    entry.abi = abi;
    entry.abi.id = entry.abi_id;
    return entry;
}

FunctionEntry with_range(const FunctionEntry& base, std::size_t length) {
    FunctionEntry entry = base;
    entry.ranges = {CodeRange{entry.ea,
                              static_cast<guest_ea>(entry.ea + length),
                              entry.module, RangeRole::NormalBody}};
    return entry;
}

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

// Positive caller fixtures (21 bytes with cleanup, 18 bytes without). The
// call is at caller_ea + 0x0B (E8 rel32); its next EA is caller_ea + 0x10.
Bytes make_caller_bytes(guest_ea caller_ea, guest_ea target_ea, bool cleanup) {
    Bytes bytes =
        cleanup
            ? Bytes{0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D,
                    0x0C, 0x51, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
                    0x83, 0xC4, 0x08, 0x5D, 0xC3}
            : Bytes{0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D,
                    0x0C, 0x51, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
                    0x5D, 0xC3};
    const guest_ea next = caller_ea + 0x10u;
    const u32 rel = static_cast<u32>(target_ea - next);
    bytes[12] = static_cast<u8>(rel & 0xFFu);
    bytes[13] = static_cast<u8>((rel >> 8) & 0xFFu);
    bytes[14] = static_cast<u8>((rel >> 16) & 0xFFu);
    bytes[15] = static_cast<u8>((rel >> 24) & 0xFFu);
    return bytes;
}

void expect_failure(const FunctionEntry& entry, const Bytes& code,
                    const FunctionTable& table, const char* expected_code,
                    const char* expected_form,
                    std::optional<guest_ea> expected_insn_ea,
                    const char* label) {
    LeafCodegenResult out;
    out.symbol = "SENTINEL_SYMBOL";
    out.declaration = "SENTINEL_DECL";
    out.definition = "SENTINEL_DEF";
    Diagnostic diagnostic;
    const bool ok =
        age::engine::codegen::unified_test::generate_unified_function(
            entry, bytes_span(code), table, &out, &diagnostic);
    ++g_checks;
    if (ok) {
        std::fprintf(stderr, "FAIL %s: generation succeeded; expected %s/%s\n",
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
    if (diagnostic.form.value_or("") != expected_form) {
        std::fprintf(stderr, "FAIL %s: form=%s expected=%s\n", label,
                     diagnostic.form.value_or("").c_str(), expected_form);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.schema_version != 1 || diagnostic.severity != "error") {
        std::fprintf(stderr, "FAIL %s: schema=%u severity=%s\n", label,
                     static_cast<unsigned>(diagnostic.schema_version),
                     diagnostic.severity.c_str());
        ++g_failures;
    }
    ++g_checks;
    if (!diagnostic.fn_ea.has_value() || *diagnostic.fn_ea != entry.ea) {
        std::fprintf(stderr, "FAIL %s: fn_ea mismatch\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.insn_ea != expected_insn_ea) {
        std::fprintf(stderr, "FAIL %s: insn_ea mismatch (has=%d expected=%d)\n",
                     label, diagnostic.insn_ea.has_value() ? 1 : 0,
                     expected_insn_ea.has_value() ? 1 : 0);
        ++g_failures;
    }
    ++g_checks;
    if (out.symbol != "SENTINEL_SYMBOL" || out.declaration != "SENTINEL_DECL" ||
        out.definition != "SENTINEL_DEF") {
        std::fprintf(stderr, "FAIL %s: *out was modified on failure\n", label);
        ++g_failures;
    }
}

}  // namespace

int main() {
    const Bytes kCaller = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D,
                           0x0C, 0x51, 0x50, 0xE8, 0xF0, 0x0F, 0x00, 0x00,
                           0x83, 0xC4, 0x08, 0x5D, 0xC3};
    const Bytes kCallee = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x2B,
                           0x45, 0x0C, 0x5D, 0xC3};
    const RegSet kEax = RegSet::of(Reg::EAX);
    const RegSet kEaxEcx = RegSet::of(Reg::EAX).with(Reg::ECX);
    const RegSet kEaxEcxEdx =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);

    // --- Positive main fixture and shared-AbiId per-entry caller writes ----
    // Callee inserted first: the canonical shape cache sees writes {EAX}.
    // The caller entry has the same AbiKey (shared AbiId) but per-entry
    // writes {EAX,ECX}; the generator must read the per-entry ABI.
    const GuestAbi callee_abi =
        make_abi(2, kEax, CleanupOwner::Caller, 0);
    const GuestAbi caller_abi =
        make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
    FunctionTable main_table;
    CHECK(insert_entry(main_table, 0x70002000u, kCallee.size(), callee_abi));
    CHECK(insert_entry(main_table, 0x70001000u, kCaller.size(), caller_abi));
    const FunctionEntry* caller_entry = main_table.find_by_ea(0x70001000u);
    const FunctionEntry* callee_entry = main_table.find_by_ea(0x70002000u);
    CHECK(caller_entry != nullptr);
    CHECK(callee_entry != nullptr);
    if (caller_entry == nullptr || callee_entry == nullptr) {
        std::fprintf(stderr, "direct_call_codegen_probe: fixture setup failed\n");
        return 2;
    }
    CHECK(caller_entry->abi_id != 0);
    CHECK(caller_entry->abi_id == callee_entry->abi_id);
    CHECK(callee_entry->abi.writes == kEax);
    CHECK(caller_entry->abi.writes == kEaxEcx);
    CHECK(age::engine::codegen::generated_function_symbol(*caller_entry) ==
          "age::engine::generated::lift_fn_1_70001000");
    {
        LeafCodegenResult result;
        Diagnostic diagnostic;
        diagnostic.schema_version = 0;
        diagnostic.code = "UNTOUCHED";
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *caller_entry, bytes_span(kCaller), main_table, &result,
            &diagnostic));
        CHECK(diagnostic.code == "UNTOUCHED");
        CHECK(result.symbol == "age::engine::generated::lift_fn_1_70001000");
        CHECK(result.declaration ==
              "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, u32 a1);");
        CHECK(result.definition.find("r_eax = a0;") != std::string::npos);
        CHECK(result.definition.find("r_ecx = a1;") != std::string::npos);
        CHECK(result.definition.find(
                  "r_eax = age::engine::generated::lift_fn_1_70002000(base, "
                  "r_eax, r_ecx);") != std::string::npos);
        CHECK(result.definition.find("return r_eax;") != std::string::npos);
        CHECK(result.definition.find("r_esp") == std::string::npos);
        CHECK(result.definition.find("r_ebp") == std::string::npos);
        CHECK(result.definition.find("push") == std::string::npos);
        CHECK(result.definition.find("pop") == std::string::npos);
        CHECK(result.definition.find("IAT") == std::string::npos);
        CHECK(result.definition.find("lookup") == std::string::npos);
        CHECK(result.definition.find("invoker") == std::string::npos);
        CHECK(result.definition.find("r_esp") == std::string::npos &&
              result.declaration.find("r_esp") == std::string::npos);
        // Determinism: a second generation is byte-identical.
        LeafCodegenResult again;
        Diagnostic again_diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *caller_entry, bytes_span(kCaller), main_table, &again,
            &again_diagnostic));
        CHECK(again.symbol == result.symbol);
        CHECK(again.declaration == result.declaration);
        CHECK(again.definition == result.definition);
    }

    // --- Positive call-free generation of the callee through the same path --
    {
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            *callee_entry, bytes_span(kCallee), main_table, &result,
            &diagnostic));
        CHECK(result.symbol == "age::engine::generated::lift_fn_1_70002000");
        CHECK(result.declaration ==
              "u32 lift_fn_1_70002000(std::uint8_t* base, u32 a0, u32 a1);");
        CHECK(result.definition.find("r_eax = a0;") != std::string::npos);
        CHECK(result.definition.find("r_eax = (r_eax - a1);") !=
              std::string::npos);
        CHECK(result.definition.find("lift_fn_1_70001000") ==
              std::string::npos);
    }

    // --- Positive: leave epilogue target and caller generation --------------
    {
        const guest_ea caller_leave_ea = 0x70004600u;
        const guest_ea target_leave_ea = 0x70004700u;
        const Bytes leave_callee = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC9,
                                    0xC3};
        // push ebp; mov ebp,esp; push [ebp+8]; call target; add esp,4;
        // pop ebp; ret
        Bytes leave_caller = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xE8,
                              0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04,
                              0x5D, 0xC3};
        const u32 leave_rel =
            static_cast<u32>(target_leave_ea - (caller_leave_ea + 0x0Bu));
        leave_caller[7] = static_cast<u8>(leave_rel & 0xFFu);
        leave_caller[8] = static_cast<u8>((leave_rel >> 8) & 0xFFu);
        leave_caller[9] = static_cast<u8>((leave_rel >> 16) & 0xFFu);
        leave_caller[10] = static_cast<u8>((leave_rel >> 24) & 0xFFu);
        const GuestAbi target_leave_abi =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        const GuestAbi caller_leave_abi =
            make_abi(1, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable leave_table;
        CHECK(insert_entry(leave_table, target_leave_ea, leave_callee.size(),
                           target_leave_abi));
        CHECK(insert_entry(leave_table, caller_leave_ea, leave_caller.size(),
                           caller_leave_abi));
        const FunctionEntry* leave_target =
            leave_table.find_by_ea(target_leave_ea);
        const FunctionEntry* leave_caller_entry =
            leave_table.find_by_ea(caller_leave_ea);
        CHECK(leave_target != nullptr);
        CHECK(leave_caller_entry != nullptr);
        if (leave_target != nullptr && leave_caller_entry != nullptr) {
            LeafCodegenResult target_result;
            Diagnostic target_diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*leave_target,
                                                bytes_span(leave_callee),
                                                leave_table, &target_result,
                                                &target_diagnostic));
            CHECK(target_result.definition.find("r_eax = a0;") !=
                  std::string::npos);
            CHECK(target_result.definition.find("return r_eax;") !=
                  std::string::npos);
            CHECK(target_result.definition.find("r_ebp") == std::string::npos);
            CHECK(target_result.definition.find("r_esp") == std::string::npos);
            CHECK(target_result.definition.find("push") == std::string::npos);
            CHECK(target_result.definition.find("pop") == std::string::npos);

            LeafCodegenResult caller_result;
            Diagnostic caller_diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*leave_caller_entry,
                                                bytes_span(leave_caller),
                                                leave_table, &caller_result,
                                                &caller_diagnostic));
            CHECK(caller_result.declaration ==
                  "u32 lift_fn_1_70004600(std::uint8_t* base, u32 a0);");
            CHECK(caller_result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70004700("
                      "base, a0);") != std::string::npos);
            CHECK(caller_result.definition.find("return r_eax;") !=
                  std::string::npos);
            CHECK(caller_result.definition.find("r_ebp") == std::string::npos);
            CHECK(caller_result.definition.find("r_esp") == std::string::npos);
            CHECK(caller_result.definition.find("push") == std::string::npos);
            CHECK(caller_result.definition.find("pop") == std::string::npos);
        }
    }

    // --- Positive: hotpatch entry prefix target and caller generation --------
    {
        const guest_ea caller_hotpatch_ea = 0x70004800u;
        const guest_ea target_hotpatch_ea = 0x70004900u;
        const Bytes hotpatch_callee = {0x8B, 0xFF, 0x55, 0x8B, 0xEC,
                                       0x8B, 0x45, 0x08, 0xC9, 0xC3};
        // push ebp; mov ebp,esp; push [ebp+8]; call target; add esp,4;
        // pop ebp; ret
        Bytes hotpatch_caller = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xE8,
                                 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04,
                                 0x5D, 0xC3};
        const u32 hotpatch_rel = static_cast<u32>(
            target_hotpatch_ea - (caller_hotpatch_ea + 0x0Bu));
        hotpatch_caller[7] = static_cast<u8>(hotpatch_rel & 0xFFu);
        hotpatch_caller[8] = static_cast<u8>((hotpatch_rel >> 8) & 0xFFu);
        hotpatch_caller[9] = static_cast<u8>((hotpatch_rel >> 16) & 0xFFu);
        hotpatch_caller[10] = static_cast<u8>((hotpatch_rel >> 24) & 0xFFu);
        const GuestAbi target_hotpatch_abi =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        const GuestAbi caller_hotpatch_abi =
            make_abi(1, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable hotpatch_table;
        CHECK(insert_entry(hotpatch_table, target_hotpatch_ea,
                           hotpatch_callee.size(), target_hotpatch_abi));
        CHECK(insert_entry(hotpatch_table, caller_hotpatch_ea,
                           hotpatch_caller.size(), caller_hotpatch_abi));
        const FunctionEntry* hotpatch_target =
            hotpatch_table.find_by_ea(target_hotpatch_ea);
        const FunctionEntry* hotpatch_caller_entry =
            hotpatch_table.find_by_ea(caller_hotpatch_ea);
        CHECK(hotpatch_target != nullptr);
        CHECK(hotpatch_caller_entry != nullptr);
        if (hotpatch_target != nullptr && hotpatch_caller_entry != nullptr) {
            LeafCodegenResult target_result;
            Diagnostic target_diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*hotpatch_target,
                                                bytes_span(hotpatch_callee),
                                                hotpatch_table, &target_result,
                                                &target_diagnostic));
            CHECK(target_result.definition.find("r_eax = a0;") !=
                  std::string::npos);
            CHECK(target_result.definition.find("return r_eax;") !=
                  std::string::npos);
            // r_edi appears only in the fixed register boilerplate
            // declaration (`u32 r_edi = 0u;`), never as a use/assignment.
            CHECK(count_occurrences(target_result.definition, "r_edi") == 1);
            CHECK(target_result.definition.find("r_edi = r_edi;") ==
                  std::string::npos);
            CHECK(target_result.definition.find("r_ebp") == std::string::npos);
            CHECK(target_result.definition.find("r_esp") == std::string::npos);
            CHECK(target_result.definition.find("push") == std::string::npos);
            CHECK(target_result.definition.find("pop") == std::string::npos);

            LeafCodegenResult caller_result;
            Diagnostic caller_diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*hotpatch_caller_entry,
                                                bytes_span(hotpatch_caller),
                                                hotpatch_table, &caller_result,
                                                &caller_diagnostic));
            CHECK(caller_result.declaration ==
                  "u32 lift_fn_1_70004800(std::uint8_t* base, u32 a0);");
            CHECK(caller_result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70004900("
                      "base, a0);") != std::string::npos);
            CHECK(caller_result.definition.find("return r_eax;") !=
                  std::string::npos);
            CHECK(count_occurrences(caller_result.definition, "r_edi") == 1);
            CHECK(caller_result.definition.find("r_edi = r_edi;") ==
                  std::string::npos);
            CHECK(caller_result.definition.find("r_ebp") == std::string::npos);
            CHECK(caller_result.definition.find("r_esp") == std::string::npos);
            CHECK(caller_result.definition.find("push") == std::string::npos);
            CHECK(caller_result.definition.find("pop") == std::string::npos);
        }
    }

    // Target-exclusion / special-target routing is a 06 concern, not part of
    // the generic resolver contract; it is recorded in capability-ledger.md.

    // --- Positive: this_unused=false is still a no-this ABI -----------------
    {
        GuestAbi target_no_this = callee_abi;
        target_no_this.this_unused = false;
        GuestAbi caller_no_this = caller_abi;
        caller_no_this.this_unused = false;
        FunctionTable table;
        CHECK(insert_entry(table, 0x70002000u, kCallee.size(),
                           target_no_this));
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(),
                           caller_no_this));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(kCaller),
                                                table, &result, &diagnostic));
            CHECK(result.definition.find("lift_fn_1_70002000") !=
                  std::string::npos);
        }
    }

    // --- Positive: 0-argument call with a Callee-cleanup target ------------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(0, kEax, CleanupOwner::Callee, 0);
        // Canonical call-only caller: explicit exit_writes is empty.
        const GuestAbi zero_caller_abi =
            make_abi(0, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003008u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003000u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(body), table,
                                                &result, &diagnostic));
            CHECK(result.symbol ==
                  "age::engine::generated::lift_fn_1_70003000");
            CHECK(result.declaration ==
                  "u32 lift_fn_1_70003000(std::uint8_t* base);");
            CHECK(result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70003008("
                      "base);") != std::string::npos);
            CHECK(result.definition.find("return r_eax;") !=
                  std::string::npos);
        }
    }

    // --- Positive: 0-argument Caller/0 target with no add esp ----------------
    // A zero-argument call has no immediate add esp cleanup in normal source;
    // a Caller-cleanup target with zero stack bytes must accept that.
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xE8, 0xF8, 0x00,
                            0x00, 0x00, 0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        // Canonical call-only caller: explicit exit_writes is empty.
        const GuestAbi zero_caller_abi =
            make_abi(0, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003200u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003100u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003100u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(body), table,
                                                &result, &diagnostic));
            CHECK(result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70003200("
                      "base);") != std::string::npos);
            CHECK(result.definition.find("return r_eax;") !=
                  std::string::npos);
        }
    }

    // --- Positive: 0-argument Caller/0 target with add esp,0 ----------------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xE8, 0xF8, 0x00, 0x00, 0x00,
                            0x83, 0xC4, 0x00, 0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        // Canonical call-only caller: explicit exit_writes is empty.
        const GuestAbi zero_caller_abi =
            make_abi(0, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003400u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003300u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003300u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(body), table,
                                                &result, &diagnostic));
            CHECK(result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70003400("
                      "base);") != std::string::npos);
        }
    }

    // --- Negative: 0-argument Caller/0 target with add esp,4 ----------------
    // A non-zero cleanup is invalid when the target's stack layout is empty.
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xE8, 0xF8, 0x00, 0x00, 0x00,
                            0x83, 0xC4, 0x04, 0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        // Canonical call-only caller: explicit exit_writes is empty.
        const GuestAbi zero_caller_abi =
            make_abi(0, RegSet{}, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003600u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003500u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003500u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_call_cleanup", 0x70003508u,
                           "0-arg Caller target with add esp,4");
        }
    }

    // --- Positive: multiple calls, each with its own argument and cleanup --
    {
        const Bytes body = {
            0x55, 0x8B, 0xEC,              // push ebp; mov ebp,esp
            0x8B, 0x45, 0x08,              // mov eax,[ebp+8]
            0x50,                          // push eax
            0xE8, 0xF4, 0x00, 0x00, 0x00,  // call 0x70004100
            0x83, 0xC4, 0x04,              // add esp,4
            0x8B, 0x4D, 0x0C,              // mov ecx,[ebp+0Ch]
            0x51,                          // push ecx
            0xE8, 0xE8, 0x01, 0x00, 0x00,  // call 0x70004200
            0x83, 0xC4, 0x04,              // add esp,4
            0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        const GuestAbi multi_abi =
            make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70004100u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70004200u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70004000u, body.size(), multi_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70004000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(body), table,
                                                &result, &diagnostic));
            CHECK(count_occurrences(
                      result.definition,
                      "r_eax = age::engine::generated::lift_fn_1_") == 2);
            CHECK(result.definition.find(
                      "age::engine::generated::lift_fn_1_70004100(base, "
                      "r_eax);") != std::string::npos);
            CHECK(result.definition.find(
                      "age::engine::generated::lift_fn_1_70004200(base, "
                      "r_ecx);") != std::string::npos);
            CHECK(result.definition.find("r_esp") == std::string::npos);
        }
    }

    // --- Negative: unknown target (exact lookup miss) ----------------------
    {
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, kCaller, table, "gen.target_unresolved",
                           "function_call_target", 0x7000100Bu,
                           "unknown target");
        }
    }

    // --- Negative: exact lookup does not use an enclosing/nearest entry ----
    {
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        // A dummy entry whose range encloses 0x70002000 but starts elsewhere.
        CHECK(insert_entry(table, 0x70001F00u, 0x200u, callee_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, kCaller, table, "gen.target_unresolved",
                           "function_call_target", 0x7000100Bu,
                           "not nearest/enclosing lookup");
        }
    }

    // --- Negative: !callable product root is not a target -------------------
    {
        FunctionTable table;
        age::engine::abi::ModuleImageRange image{};
        image.module = 1;
        image.base = 0x70000000u;
        image.size = 0x10000u;
        CHECK(table.add_module_image(image));
        ModuleFnDesc root{};
        root.ea = 0x70002000u;
        root.module_id = 1;
        root.owner = 1;
        root.rva = 0;
        root.root_kind = age::engine::RootKind::OtherAddressTaken;
        const std::array<ModuleFnDesc, 1> roots = {root};
        const age::engine::abi::RootRegistrationResult registered =
            table.register_module_functions(
                std::span<const ModuleFnDesc>(roots.data(), roots.size()));
        CHECK(registered.ok);
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        const FunctionEntry* target = table.find_by_ea(0x70002000u);
        CHECK(entry != nullptr && target != nullptr);
        CHECK(target != nullptr && !target->callable);
        if (entry != nullptr && target != nullptr) {
            expect_failure(*entry, kCaller, table, "gen.target_unresolved",
                           "function_call_target", 0x7000100Bu,
                           "non-callable target");
        }
    }

    // --- Negative: indirect call stays outside the shared call table --------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
        const FunctionEntry entry = with_range(*caller_entry, body.size());
        expect_failure(entry, body, main_table, "gen.call_plan_missing",
                       "function_call_plan", 0x70001003u, "call eax");
    }
    // --- Generic fail-closed coverage for unsupported emitter forms --------
    // The generic pipeline rejects all of these unconditionally via its own
    // layers (analyzer / FramePlan / shared validation / generic
    // emitter-support predicate / emitter); none is silently accepted.
    {
        const GuestAbi one_param_eax =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        const auto fail_generic = [&](const Bytes& body, const GuestAbi& abi,
                                      const char* code, const char* form,
                                      guest_ea insn, const char* label) {
            const FunctionEntry entry =
                with_abi(with_range(*caller_entry, body.size()), abi);
            expect_failure(entry, body, main_table, code, form, insn, label);
        };
        fail_generic({0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D, 0xC3},
                     caller_abi, "gen.frame_plan_missing",
                     "function_frame_plan", 0x70001003u, "lea needs FramePlan");
        // R4a-3: forms the current emitter would otherwise accept silently or
        // lower with the wrong semantics (16-bit test is lowered as 32-bit;
        // body push is dropped; mov r32,esp / xor r32,ebp would reference
        // undeclared r_esp/r_ebp host locals).
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x66, 0x85, 0xC0,
                      0x5D, 0xC3},
                     one_param_eax, "gen.form_unsupported", "function_emit",
                     0x70001006u, "16-bit test is not supported");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50, 0x5D, 0xC3},
                     one_param_eax, "gen.form_unsupported",
                     "function_structure", 0x70001006u,
                     "body push not in a call cluster");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0xC4, 0x5D,
                      0xC3},
                     one_param_eax, "gen.form_unsupported", "function_emit",
                     0x70001006u, "mov r32,esp has no host local");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x31, 0xE8, 0x5D,
                      0xC3},
                     one_param_eax, "gen.form_unsupported", "function_emit",
                     0x70001006u, "xor r32,ebp has no host local");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x0D, 0x78,
                      0x56, 0x34, 0x12, 0x5D, 0xC3},
                     caller_abi, "gen.form_unsupported", "function_emit",
                     0x70001006u, "absolute memory read");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C,
                      0x88, 0x44, 0x8D, 0xF0, 0x5D, 0xC3},
                     caller_abi, "gen.frame_plan_missing",
                     "function_frame_plan", 0x70001009u,
                     "EBP-indexed memory needs FramePlan");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0x45, 0xFC,
                      0x01, 0x5D, 0xC3},
                     one_param_eax, "gen.undef_value_use", "local_undefined",
                     0x70001006u, "local RMW read-before-write");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xC4, 0x08,
                      0x5D, 0xC3},
                     one_param_eax, "gen.form_unsupported", "function_structure",
                     0x70001006u, "non-cluster add esp");
        fail_generic({0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x58, 0x5D, 0xC3},
                     one_param_eax, "gen.form_unsupported", "function_structure",
                     0x70001006u, "value pop");
        fail_generic({0x55, 0x8B, 0xEC, 0x64, 0x8B, 0x05, 0x00, 0x00, 0x00,
                      0x00, 0x5D, 0xC3},
                     caller_abi, "gen.form_unsupported", "frame_body_fs0",
                     0x70001003u, "body fs:[0]");

        // General 32-bit guest memory store is now in the emitter support
        // contract when the shape is base+disp r32/imm32 with a non-frame
        // GPR base and no index. The same two-stack-arg ABI shape still
        // lowers and emits `age::engine::mem::wr32` for the [ecx] store.
        const Bytes memory_write = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                                    0x8B, 0x4D, 0x0C, 0x89, 0x01, 0x5D,
                                    0xC3};
        const FunctionEntry memory_write_entry =
            with_abi(with_range(*caller_entry, memory_write.size()),
                     caller_abi);
        LeafCodegenResult memory_write_result;
        Diagnostic memory_write_diagnostic;
        memory_write_diagnostic.schema_version = 0;
        memory_write_diagnostic.code = "UNTOUCHED";
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            memory_write_entry, bytes_span(memory_write), main_table,
            &memory_write_result, &memory_write_diagnostic));
        CHECK(memory_write_diagnostic.code == "UNTOUCHED");
        CHECK(count_occurrences(
                  memory_write_result.definition,
                  "age::engine::mem::wr32(base, r_ecx, r_eax);") == 1);
        CHECK(memory_write_result.declaration.find(
                  "(std::uint8_t* base, u32 a0, u32 a1)") !=
              std::string::npos);
        CHECK(memory_write_result.definition.find("r_eax = a0;") !=
              std::string::npos);
        CHECK(memory_write_result.definition.find("r_ecx = a1;") !=
              std::string::npos);
    }
    // --- Positive: push dword ptr [ebp+disp] as a call argument ------------
    // The push reads the caller's incoming [ebp+8] stack parameter, the
    // resolver keeps that provenance, and P7 folds it to the caller's host
    // parameter (a0).
    {
        using namespace age::engine::codegen;
        const guest_ea caller_ea = 0x70004200u;
        const guest_ea target_ea = 0x70004300u;
        Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xE8,
                      0x00, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04, 0x5D, 0xC3};
        const u32 rel = static_cast<u32>(target_ea - (caller_ea + 0x0Bu));
        body[7] = static_cast<u8>(rel & 0xFFu);
        body[8] = static_cast<u8>((rel >> 8) & 0xFFu);
        body[9] = static_cast<u8>((rel >> 16) & 0xFFu);
        body[10] = static_cast<u8>((rel >> 24) & 0xFFu);
        const GuestAbi caller_one =
            make_abi(1, RegSet{}, CleanupOwner::Caller, 0);
        const GuestAbi target_one =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, target_ea, 5u, target_one));
        CHECK(insert_entry(table, caller_ea, body.size(), caller_one));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analyze_diag;
            CHECK(analyze_function(bytes_span(body), caller_ea, &analysis,
                                   &analyze_diag));
            CHECK(analysis.facts.call_sites.size() == 1);
            if (analysis.facts.call_sites.size() == 1) {
                const CallSiteFact& site = analysis.facts.call_sites[0];
                CHECK(site.ea == caller_ea + 6u);
                CHECK(site.args.size() == 1);
                if (site.args.size() == 1) {
                    CHECK(site.args[0].kind == CallArgFact::Kind::StackArg);
                    CHECK(site.args[0].stack_disp == 8);
                    CHECK(site.args[0].source_ea == caller_ea + 3u);
                    CHECK(site.args[0].stack_off == 0u);
                }
                CHECK(site.has_cleanup && site.cleanup_bytes == 4u);
                CHECK(site.cleanup_ea == caller_ea + 0x0Bu);
            }
            CHECK(analysis.facts.stack_arg_reads.size() == 1);
            if (analysis.facts.stack_arg_reads.size() == 1) {
                const auto& read = analysis.facts.stack_arg_reads[0];
                CHECK(read.ebp_relative && read.ebp_disp == 8u);
                CHECK(read.width_bits == 32);
            }
            CallResolutionInputs resolution{*entry, analysis, table};
            std::vector<CallEmitPlan> plans;
            CallResolutionError resolution_error;
            CHECK(resolve_call_plans(resolution, &plans, &resolution_error));
            CHECK(plans.size() == 1);
            if (plans.size() == 1) {
                CHECK(plans[0].args.size() == 1);
                if (plans[0].args.size() == 1) {
                    CHECK(plans[0].args[0].kind ==
                          CallArgSource::Kind::StackArg);
                    CHECK(plans[0].args[0].stack_disp == 8);
                    CHECK(plans[0].args[0].push_ea == caller_ea + 3u);
                }
            }
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(body),
                                                table, &result, &diagnostic));
            CHECK(result.symbol ==
                  "age::engine::generated::lift_fn_1_70004200");
            CHECK(result.declaration ==
                  "u32 lift_fn_1_70004200(std::uint8_t* base, u32 a0);");
            CHECK(result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70004300("
                      "base, a0);") != std::string::npos);
            CHECK(result.definition.find("r_esp") == std::string::npos);
            CHECK(result.definition.find("r_ebp") == std::string::npos);
            CHECK(result.definition.find("push") == std::string::npos);
            CHECK(result.definition.find("pop") == std::string::npos);
        }
    }
    // --- Negative: unclaimed body push [ebp+8] is rejected by P6 -----------
    {
        const guest_ea caller_ea = 0x70004400u;
        const Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xB8, 0x01,
                            0x00, 0x00, 0x00, 0x5D, 0xC3};
        const GuestAbi caller_one =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, caller_ea, body.size(), caller_one));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.form_unsupported",
                           "function_structure", caller_ea + 3u,
                           "unclaimed push [ebp+8]");
        }
    }
    // --- Negative: only the [ebp+disp] stack-argument push form is allowed ---
    {
        const auto fail_analyzer = [&](const Bytes& body, const char* code,
                                       guest_ea insn_ea, const char* label) {
            const guest_ea caller_ea = 0x70004500u;
            const GuestAbi caller_one =
                make_abi(1, RegSet{}, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, caller_ea, body.size(), caller_one));
            const FunctionEntry* entry = table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, table, code, "gen_instruction",
                               insn_ea, label);
            }
        };
        fail_analyzer({0x55, 0x8B, 0xEC, 0xFF, 0x33, 0x5D, 0xC3},
                      "gen.form_unsupported", 0x70004503u, "push [ebx]");
        fail_analyzer({0x55, 0x8B, 0xEC, 0xFF, 0x35, 0x78, 0x56, 0x34, 0x12,
                       0x5D, 0xC3},
                      "gen.form_unsupported", 0x70004503u, "push [abs]");
        fail_analyzer({0x55, 0x8B, 0xEC, 0xFF, 0x75, 0xFC, 0x5D, 0xC3},
                      "gen.form_unsupported", 0x70004503u, "push [ebp-4]");
        fail_analyzer({0x55, 0x8B, 0xEC, 0xFF, 0x74, 0x24, 0x04, 0x5D, 0xC3},
                      "gen.esp_unsupported", 0x70004503u, "push [esp+4]");
    }
    // --- Negative: an address-taken or written stack argument stays closed --
    {
        const guest_ea caller_ea = 0x70004600u;
        const guest_ea target_ea = 0x70004700u;
        const GuestAbi caller_one =
            make_abi(1, RegSet{}, CleanupOwner::Caller, 0);
        const GuestAbi target_one =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        const auto call_block = [&](Bytes& body) {
            const u32 rel =
                static_cast<u32>(target_ea - (caller_ea + 0x0Bu));
            body[7] = static_cast<u8>(rel & 0xFFu);
            body[8] = static_cast<u8>((rel >> 8) & 0xFFu);
            body[9] = static_cast<u8>((rel >> 16) & 0xFFu);
            body[10] = static_cast<u8>((rel >> 24) & 0xFFu);
        };
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08,
                          0xE8, 0x00, 0x00, 0x00, 0x00,
                          0x83, 0xC4, 0x04,
                          0x8D, 0x45, 0x08, 0x5D, 0xC3};
            call_block(body);
            FunctionTable table;
            CHECK(insert_entry(table, target_ea, 5u, target_one));
            CHECK(insert_entry(table, caller_ea, body.size(), caller_one));
            const FunctionEntry* entry = table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, table, "gen.frame_plan_missing",
                               "function_frame_plan", caller_ea + 0x0Eu,
                               "stack arg address taken");
            }
        }
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08,
                          0xE8, 0x00, 0x00, 0x00, 0x00,
                          0x83, 0xC4, 0x04,
                          0x89, 0x45, 0x08, 0x5D, 0xC3};
            call_block(body);
            FunctionTable table;
            CHECK(insert_entry(table, target_ea, 5u, target_one));
            CHECK(insert_entry(table, caller_ea, body.size(), caller_one));
            const FunctionEntry* entry = table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, table, "gen.form_unsupported",
                               "function_emit", caller_ea + 0x0Eu,
                               "stack arg written");
            }
        }
    }
    // --- Negative: push ebx is a callee-saved save, not a call argument -----
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0x53, 0x50, 0xE8, 0xF6,
                            0x00, 0x00, 0x00, 0x5B, 0x5D, 0xC3};
        const GuestAbi two_param_target =
            make_abi(2, kEax, CleanupOwner::Caller, 0);
        const GuestAbi one_param_caller =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001B00u, 5u, two_param_target));
        CHECK(insert_entry(table, 0x70001A00u, body.size(), one_param_caller));
        const FunctionEntry* entry = table.find_by_ea(0x70001A00u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            // Only push eax is an argument; target expects two params, so the
            // argument count mismatch is gen.abi_missing at the call site.
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_args", 0x70001A05u,
                           "push ebx not a call argument");
        }
    }

    // --- Positive: generic call args support the six emitted value GPRs -----
    // The emitter declares EAX/ECX/EDX/EBX/ESI/EDI and passes any of them as a
    // host call argument. EBX/ESI/EDI are tested end-to-end here.
    {
        const auto check_gpr_arg = [&](const char* label, Reg arg_reg,
                                       const Bytes& body, const char* call_text) {
            const GuestAbi caller_one =
                make_abi(1, RegSet::of(arg_reg), CleanupOwner::Caller, 0);
            const GuestAbi target_one =
                make_abi(1, kEax, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, 0x70002000u, 5u, target_one));
            CHECK(insert_entry(table, 0x70001000u, body.size(), caller_one));
            const FunctionEntry* entry = table.find_by_ea(0x70001000u);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                LeafCodegenResult result;
                Diagnostic diagnostic;
                CHECK(age::engine::codegen::unified_test::
                          generate_unified_function(*entry, bytes_span(body),
                                                    table, &result,
                                                    &diagnostic));
                CHECK(result.definition.find(call_text) != std::string::npos);
            }
            (void)label;
        };
        // call at entry.ea+7, next EA entry.ea+0x0C; target 0x70002000.
        const auto patch_call = [](Bytes& body, guest_ea caller_ea,
                                   guest_ea target_ea) {
            const u32 rel = static_cast<u32>(
                target_ea - (caller_ea + 0x0Cu));
            body[8] = static_cast<u8>(rel & 0xFFu);
            body[9] = static_cast<u8>((rel >> 8) & 0xFFu);
            body[10] = static_cast<u8>((rel >> 16) & 0xFFu);
            body[11] = static_cast<u8>((rel >> 24) & 0xFFu);
        };
        Bytes ebx_body = {0x55, 0x8B, 0xEC, 0x8B, 0x5D, 0x08, 0x53,
                          0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4,
                          0x04, 0x5D, 0xC3};
        patch_call(ebx_body, 0x70001000u, 0x70002000u);
        check_gpr_arg("ebx", Reg::EBX, ebx_body,
                      "lift_fn_1_70002000(base, r_ebx)");
        Bytes esi_body = {0x55, 0x8B, 0xEC, 0x8B, 0x75, 0x08, 0x56,
                          0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4,
                          0x04, 0x5D, 0xC3};
        patch_call(esi_body, 0x70001000u, 0x70002000u);
        check_gpr_arg("esi", Reg::ESI, esi_body,
                      "lift_fn_1_70002000(base, r_esi)");
        Bytes edi_body = {0x55, 0x8B, 0xEC, 0x8B, 0x7D, 0x08, 0x57,
                          0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4,
                          0x04, 0x5D, 0xC3};
        patch_call(edi_body, 0x70001000u, 0x70002000u);
        check_gpr_arg("edi", Reg::EDI, edi_body,
                      "lift_fn_1_70002000(base, r_edi)");
    }

    // --- Negative: target ABI shape mismatches ------------------------------
    const auto expect_target_abi_failure =
        [&](const GuestAbi& target_abi, guest_ea target_ea,
            const char* expected_code, const char* expected_form,
            guest_ea expected_insn, const char* label) {
            FunctionTable table;
            const bool inserted_target =
                insert_entry(table, target_ea, 5u, target_abi);
            CHECK(inserted_target);
            const bool inserted_caller =
                insert_entry(table, 0x70001000u, kCaller.size(), caller_abi);
            CHECK(inserted_caller);
            const FunctionEntry* entry = table.find_by_ea(0x70001000u);
            CHECK(entry != nullptr);
            if (entry != nullptr && inserted_target && inserted_caller) {
                expect_failure(*entry, kCaller, table, expected_code,
                               expected_form, expected_insn, label);
            }
        };
    {
        // Argument count mismatch: target has one parameter, caller pushes two.
        expect_target_abi_failure(
            make_abi(1, kEax, CleanupOwner::Caller, 0), 0x70002000u,
            "gen.abi_missing", "function_call_args", 0x7000100Bu,
            "target arg count mismatch");
    }
    {
        // Register parameter instead of a Stack parameter.
        GuestAbi reg_param = make_abi(2, kEax, CleanupOwner::Caller, 0);
        reg_param.params[0].loc.kind = Location::Kind::Reg;
        reg_param.params[0].loc.reg = Reg::ECX;
        reg_param.params[0].loc.reg_width = 32;
        reg_param.params[0].loc.stack_off = 0;
        reg_param.params[0].loc.size = 4;
        expect_target_abi_failure(reg_param, 0x70002000u, "gen.abi_missing",
                                  "function_call_target_abi", 0x7000100Bu,
                                  "target register parameter");
    }
    {
        // I64 / EDX:EAX return instead of I32 / EAX.
        GuestAbi i64_ret = make_abi(2, kEax, CleanupOwner::Caller, 0);
        i64_ret.ret.kind = RetKind::I64;
        i64_ret.ret.value_cls = AbiClass::I64;
        i64_ret.ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
        i64_ret.ret.width_bits = 64;
        expect_target_abi_failure(i64_ret, 0x70002000u, "gen.abi_missing",
                                  "function_call_target_abi", 0x7000100Bu,
                                  "target I64 return");
    }
    {
        // I32/32 but an extra declared return register: the host call returns
        // only U32 in EAX, so the target return set must be exactly {EAX}.
        GuestAbi extra_ret = make_abi(2, kEax, CleanupOwner::Caller, 0);
        extra_ret.ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
        expect_target_abi_failure(extra_ret, 0x70002000u, "gen.abi_missing",
                                  "function_call_target_abi", 0x7000100Bu,
                                  "target return regs not exactly {EAX}");
    }
    {
        // Target writes a callee-saved register: not modeled by the host call
        // (the caller analysis only clobbers EAX/ECX/EDX), so fail closed.
        GuestAbi callee_saved = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        callee_saved.writes = RegSet::of(Reg::EAX).with(Reg::EBX);
        expect_target_abi_failure(callee_saved, 0x70002000u, "gen.abi_missing",
                                  "function_call_target_writes", 0x7000100Bu,
                                  "target writes callee-saved EBX");
    }
    {
        // Canonical call-only target: ret is I32/EAX but writes omit EAX
        // (the return value is a call result, not an explicit exit write).
        // The host call still returns U32/EAX through ret.regs, so the plan
        // resolves and generates.
        const GuestAbi no_eax = make_abi(2, RegSet::of(Reg::ECX),
                                         CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70002000u, 5u, no_eax));
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(kCaller),
                                                table, &result, &diagnostic));
            CHECK(result.definition.find("lift_fn_1_70002000") !=
                  std::string::npos);
        }
    }
    {
        // Target this parameter: the current target call-argument model is
        // stack arguments only, so a this parameter is outside the contract.
        GuestAbi this_param = make_abi(2, kEax, CleanupOwner::Caller, 0);
        this_param.params[0].is_this = true;
        expect_target_abi_failure(this_param, 0x70002000u, "gen.abi_missing",
                                  "function_call_target_abi", 0x7000100Bu,
                                  "target this parameter");
    }
    {
        // Target writes may include ECX/EDX (the caller treats them as
        // clobbered after the call). A caller that does not read them can be
        // generated; the call emits only the U32/EAX result.
        const GuestAbi target_writes_ecx =
            make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70002000u, 5u, target_writes_ecx));
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(kCaller),
                                                table, &result, &diagnostic));
            CHECK(result.definition.find("lift_fn_1_70002000") !=
                  std::string::npos);
        }
    }
    {
        // A caller that reads ECX/EDX after a call sees them as clobbered:
        // the host call returns only U32/EAX and does not propagate hidden
        // outputs. The target write set is legal; generation validation must
        // reject the stale read.
        const auto check_call_then_read = [&](Reg hidden, u8 mov_eax_from,
                                             const char* label) {
            const GuestAbi target_abi =
                make_abi(1, kEax.with(hidden), CleanupOwner::Caller, 0);
            const GuestAbi caller_one =
                make_abi(1, kEax, CleanupOwner::Caller, 0);
            Bytes body = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50,
                          0xE8, 0x00, 0x00, 0x00, 0x00, 0x83, 0xC4,
                          0x04, 0x89, mov_eax_from, 0x5D, 0xC3};
            const u32 rel = static_cast<u32>(
                0x70002000u - (0x70001000u + 0x0Cu));
            body[8] = static_cast<u8>(rel & 0xFFu);
            body[9] = static_cast<u8>((rel >> 8) & 0xFFu);
            body[10] = static_cast<u8>((rel >> 16) & 0xFFu);
            body[11] = static_cast<u8>((rel >> 24) & 0xFFu);
            FunctionTable table;
            CHECK(insert_entry(table, 0x70002000u, 5u, target_abi));
            CHECK(insert_entry(table, 0x70001000u, body.size(), caller_one));
            const FunctionEntry* entry = table.find_by_ea(0x70001000u);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, table, "gen.undef_value_use",
                               "gpr_clobbered", 0x7000100Fu, label);
            }
        };
        // mov eax,ecx = 89 C8 ; mov eax,edx = 89 D0.
        check_call_then_read(Reg::ECX, 0xC8,
                             "caller reads ECX after target writes ECX");
        check_call_then_read(Reg::EDX, 0xD0,
                             "caller reads EDX after target writes EDX");
    }
    {
        // Target cleanup owner unknown.
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Unknown, 0), 0x70002000u,
            "gen.abi_missing", "function_call_target_abi", 0x7000100Bu,
            "target cleanup owner unknown");
    }
    {
        // Target unique_ret false is still rejected.
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Caller, 0, false, 1), 0x70002000u,
            "gen.abi_missing", "function_call_target_abi", 0x7000100Bu,
            "target unique_ret false");
        // Multiple normal returns sharing one unique ret imm are callable.
        using namespace age::engine::codegen;
        const GuestAbi target_multi =
            make_abi(2, kEax, CleanupOwner::Caller, 0, true, 2);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70002000u, 5u, target_multi));
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analysis_diag;
            CHECK(analyze_function(bytes_span(kCaller), 0x70001000u, &analysis,
                                   &analysis_diag));
            CallResolutionInputs multi_inputs{*entry, analysis, table};
            std::vector<CallEmitPlan> multi_plans;
            CallResolutionError multi_error;
            CHECK(resolve_call_plans(multi_inputs, &multi_plans,
                                     &multi_error));
            CHECK(multi_plans.size() == 1);
        }
    }
    {
        // Target Caller cleanup with a ret-imm inconsistent with the layout.
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Caller, 8), 0x70002000u,
            "gen.abi_missing", "function_call_target_abi", 0x7000100Bu,
            "target Caller ret_imm 8");
    }
    {
        // Target stack_off hole (0, 8) is now a legal layout (L=12), but the
        // two pushed slots cover only 8 bytes, so the call args do not cover
        // the target layout L: still gen.abi_missing (function_call_args).
        GuestAbi hole = make_abi(2, kEax, CleanupOwner::Caller, 0);
        hole.params[1].loc.stack_off = 8;
        expect_target_abi_failure(
            hole, 0x70002000u, "gen.abi_missing", "function_call_args",
            0x7000100Bu,
            "target stack_off hole not covered by call args (L=12)");
    }

    // --- Callee-cleanup target compatibility --------------------------------
    {
        const GuestAbi callee_cleanup =
            make_abi(2, kEax, CleanupOwner::Callee, 8);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70002000u, 5u, callee_cleanup));
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            // Callee cleanup but the caller still cleans up: layout mismatch
            // at the add esp EA.
            expect_failure(*entry, kCaller, table, "gen.layout_mismatch",
                           "function_call_cleanup", 0x70001010u,
                           "callee cleanup with add esp");
        }
        // Callee cleanup and no add esp: positive.
        const Bytes no_cleanup = make_caller_bytes(0x70001000u, 0x70002000u,
                                                   false);
        const FunctionEntry entry_no_cleanup =
            with_range(*entry, no_cleanup.size());
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            entry_no_cleanup, bytes_span(no_cleanup), table, &result,
            &diagnostic));
        CHECK(result.definition.find(
                  "r_eax = age::engine::generated::lift_fn_1_70002000(base, "
                  "r_eax, r_ecx);") != std::string::npos);
    }
    // --- Caller cleanup wrong size / missing (target Caller/0) --------------
    {
        Bytes wrong = kCaller;
        wrong[18] = 0x04u;  // add esp,4 instead of add esp,8
        expect_failure(*caller_entry, wrong, main_table,
                       "gen.layout_mismatch", "function_call_cleanup",
                       0x70001010u, "caller cleanup wrong bytes");
        const Bytes no_cleanup =
            make_caller_bytes(0x70001000u, 0x70002000u, false);
        const FunctionEntry entry_no_cleanup =
            with_range(*caller_entry, no_cleanup.size());
        expect_failure(entry_no_cleanup, no_cleanup, main_table,
                       "gen.layout_mismatch", "function_call_cleanup",
                       0x7000100Bu, "caller cleanup missing");
    }

    // --- Negative: range contract (analyze-function side) -------------------
    {
        FunctionEntry bad = *caller_entry;
        bad.ranges.clear();
        expect_failure(bad, kCaller, main_table, "gen.layout_mismatch",
                       "gen_function_range", std::nullopt, "zero ranges");
    }
    {
        // Multiple NormalBody ranges are now accepted; this input still fails
        // because the second range extends beyond the code hull (last.end !=
        // entry.ea + code.size()), not because there are two ranges.
        FunctionEntry bad = *caller_entry;
        bad.ranges.push_back(CodeRange{0x70001015u, 0x70001020u, 1,
                                       RangeRole::NormalBody});
        expect_failure(bad, kCaller, main_table, "gen.layout_mismatch",
                       "gen_function_range", std::nullopt,
                       "range list beyond code end");
    }
    {
        FunctionEntry bad = *caller_entry;
        bad.ranges[0].begin = 0x70001001u;
        expect_failure(bad, kCaller, main_table, "gen.layout_mismatch",
                       "gen_function_range", std::nullopt,
                       "range begin != entry.ea");
    }
    {
        FunctionEntry bad = *caller_entry;
        bad.ranges[0].end = 0x70001014u;  // one byte short
        expect_failure(bad, kCaller, main_table, "gen.layout_mismatch",
                       "gen_function_range", std::nullopt,
                       "range length mismatch");
    }
    // R4a-2b1: the adapter-only code_base != entry.ea precheck is retired
    // (the unified helper passes entry.ea to analyze_function; the entry
    // range contract is still covered above). Recorded in capability-ledger.md.
    {
        FunctionEntry bad = *caller_entry;
        bad.ea = 0;
        bad.ranges = {CodeRange{0, static_cast<guest_ea>(kCaller.size()), 1,
                                RangeRole::NormalBody}};
        expect_failure(bad, kCaller, main_table, "gen.form_unsupported",
                       "function_ea", std::nullopt, "entry.ea == 0");
    }

    // --- Negative: caller ABI shape / cleanup -------------------------------
    {
        // Caller stack_off hole {0,8} (L=12) is a legal caller ABI, but the
        // body reads [ebp+0Ch] (slot 4), which is not declared: the
        // whole-function stack-arg mapping fails with gen.layout_mismatch.
        GuestAbi hole = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        hole.params[1].loc.stack_off = 8;
        expect_failure(with_abi(*caller_entry, hole), kCaller, main_table,
                       "gen.layout_mismatch", "function_stack_arg",
                       std::nullopt,
                       "caller hole ABI with stack read at undeclared slot");
    }
    {
        GuestAbi void_ret = caller_abi;
        void_ret.ret.kind = RetKind::Void;
        expect_failure(with_abi(*caller_entry, void_ret), kCaller, main_table,
                       "gen.abi_missing", "function_abi", std::nullopt,
                       "caller return Void");
    }
    // R4a-3: the caller ABI shape/layout/cleanup prechecks are now generic and
    // unconditional in generate_function (shared by every driver).
    {
        GuestAbi this_param = caller_abi;
        this_param.params[0].is_this = true;
        expect_failure(with_abi(*caller_entry, this_param), kCaller,
                       main_table, "gen.abi_missing", "function_abi",
                       std::nullopt, "caller this stack parameter");
    }
    {
        GuestAbi unknown_owner = caller_abi;
        unknown_owner.cleanup.owner = CleanupOwner::Unknown;
        expect_failure(with_abi(*caller_entry, unknown_owner), kCaller,
                       main_table, "gen.abi_missing", "function_abi",
                       std::nullopt, "caller cleanup owner Unknown");
    }
    {
        GuestAbi not_unique = caller_abi;
        not_unique.cleanup.unique_ret = false;
        expect_failure(with_abi(*caller_entry, not_unique), kCaller,
                       main_table, "gen.abi_missing", "function_abi",
                       std::nullopt, "caller unique_ret false");
    }
    {
        GuestAbi two_returns = caller_abi;
        two_returns.cleanup.normal_ret_count = 2;
        expect_failure(with_abi(*caller_entry, two_returns), kCaller,
                       main_table, "gen.abi_missing", "function_abi",
                       std::nullopt, "caller normal_ret_count 2");
    }
    {
        GuestAbi overlap = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        overlap.params[1].loc.stack_off = 0;
        expect_failure(with_abi(*caller_entry, overlap), kCaller, main_table,
                       "gen.layout_mismatch", "function_stack_arg",
                       std::nullopt, "caller stack_off overlap");
    }
    {
        GuestAbi unaligned = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        unaligned.params[1].loc.stack_off = 2;
        expect_failure(with_abi(*caller_entry, unaligned), kCaller,
                       main_table, "gen.layout_mismatch", "function_stack_arg",
                       std::nullopt, "caller stack_off unaligned");
    }
    {
        GuestAbi esp_param = make_abi(1, kEax, CleanupOwner::Caller, 0);
        esp_param.params[0].loc.kind = Location::Kind::Reg;
        esp_param.params[0].loc.reg = Reg::ESP;
        esp_param.params[0].loc.reg_hi = Reg::NONE;
        esp_param.params[0].loc.reg_width = 32;
        esp_param.params[0].loc.stack_off = 0;
        esp_param.params[0].loc.size = 4;
        expect_failure(with_abi(*caller_entry, esp_param), kCaller, main_table,
                       "gen.abi_missing", "function_abi", std::nullopt,
                       "caller ESP register parameter");
    }
    {
        GuestAbi extra_ret = caller_abi;
        extra_ret.ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
        expect_failure(with_abi(*caller_entry, extra_ret), kCaller, main_table,
                       "gen.abi_missing", "function_abi", std::nullopt,
                       "caller return regs not exactly {EAX}");
    }
    {
        // Positive: a register-only caller parameter in one of the six emitted
        // value GPRs is supported (the existing contract probe covers ECX;
        // this also checks EBX through the unified helper).
        GuestAbi reg_abi = make_abi(0, RegSet::of(Reg::EAX), CleanupOwner::Caller, 0);
        GuestParam p;
        p.index = 0;
        p.cls = AbiClass::I32;
        p.size = 4;
        p.is_this = false;
        p.loc.kind = Location::Kind::Reg;
        p.loc.reg = Reg::EBX;
        p.loc.reg_hi = Reg::NONE;
        p.loc.reg_width = 32;
        p.loc.size = 4;
        reg_abi.params.push_back(p);
        reg_abi.params_count = 1;
        const Bytes body = {0x55, 0x8B, 0xEC, 0x8B, 0xC3, 0x5D, 0xC3};
        const FunctionEntry entry =
            with_abi(with_range(*caller_entry, body.size()), reg_abi);
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            entry, bytes_span(body), main_table, &result, &diagnostic));
    }
    {
        // Negative: mixed Stack and Reg caller parameters are outside the
        // current caller ABI support contract (not silently widened).
        GuestAbi mixed = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        mixed.params[1].loc.kind = Location::Kind::Reg;
        mixed.params[1].loc.reg = Reg::ECX;
        mixed.params[1].loc.reg_hi = Reg::NONE;
        mixed.params[1].loc.reg_width = 32;
        mixed.params[1].loc.stack_off = 0;
        mixed.params[1].loc.size = 4;
        expect_failure(with_abi(*caller_entry, mixed), kCaller, main_table,
                       "gen.abi_missing", "function_abi", std::nullopt,
                       "mixed Stack/Reg caller parameters");
    }
    {
        // Positive: a legal caller stack layout with a hole {0,8} (L=12) is
        // accepted when the body reads only declared slots.
        GuestAbi hole_abi = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        hole_abi.params[1].loc.stack_off = 8;
        const Bytes body = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                            0x8B, 0x4D, 0x10, 0x5D, 0xC3};
        const FunctionEntry entry =
            with_abi(with_range(*caller_entry, body.size()), hole_abi);
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::unified_test::generate_unified_function(
            entry, bytes_span(body), main_table, &result, &diagnostic));
    }
    {
        GuestAbi caller_ret_imm = caller_abi;
        caller_ret_imm.cleanup.ret_imm_bytes = 8;
        expect_failure(with_abi(*caller_entry, caller_ret_imm), kCaller,
                       main_table, "gen.layout_mismatch", "function_ret_imm",
                       std::nullopt, "caller Caller ret_imm 8");
    }
    {
        // Callee/8 caller ABI with a plain ret C3 is caught by the emitter's
        // ret_imm check at the ret instruction.
        GuestAbi callee_cleanup = caller_abi;
        callee_cleanup.cleanup.owner = CleanupOwner::Callee;
        callee_cleanup.cleanup.ret_imm_bytes = 8;
        expect_failure(with_abi(*caller_entry, callee_cleanup), kCaller,
                       main_table, "gen.layout_mismatch", "function_ret_imm",
                       0x70001014u, "caller Callee/8 with plain ret");
    }
    {
        GuestAbi wrong_writes = caller_abi;
        wrong_writes.writes = kEax;
        expect_failure(with_abi(*caller_entry, wrong_writes), kCaller,
                       main_table, "gen.abi_missing", "function_abi_writes",
                       std::nullopt, "caller writes != exit_writes");
    }
    {
        GuestAbi wrong_count = caller_abi;
        wrong_count.params_count = 3;
        expect_failure(with_abi(*caller_entry, wrong_count), kCaller,
                       main_table, "gen.abi_missing", "function_abi",
                       std::nullopt, "caller params_count mismatch");
    }

    // --- Negative: call-free function whose exit_writes != ABI.writes -------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x5D, 0xC3};
        const GuestAbi abi = make_abi(1, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70005000u, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(0x70005000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_abi_writes", std::nullopt,
                           "exit_writes != ABI writes");
        }
    }

    // --- Negative: entry live-in (undefined GPR read by a push) -------------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0x51, 0x50, 0xE8, 0xF6,
                            0x00, 0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(2, kEax, CleanupOwner::Caller, 0);
        const GuestAbi live_caller_abi =
            make_abi(2, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001500u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70001400u, body.size(), live_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001400u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.undef_value_use",
                           "function_entry_live_in", std::nullopt,
                           "entry live-in");
        }
    }

    // --- Negative: call returns EAX on one path, another ret lacks EAX ------
    // Two normal returns: the jz path reaches a ret without the call and
    // without an EAX definition, so return_defs lacks EAX even though the
    // exit_writes union (and thus the ABI writes check) contains EAX.
    {
        const Bytes body = {
            0x55, 0x8B, 0xEC,              // push ebp; mov ebp,esp
            0x8B, 0x4D, 0x08,              // mov ecx,[ebp+8]
            0x85, 0xC9,                    // test ecx,ecx
            0x74, 0x07,                    // jz +7 -> offset 17
            0xE8, 0xF1, 0x0F, 0x00, 0x00,  // call 0x70004600
            0x5D, 0xC3,                    // return (with call result)
            0x5D, 0xC3};                   // return (no EAX definition)
        const GuestAbi target_abi =
            make_abi(0, kEax, CleanupOwner::Callee, 0);
        // Canonical exit_writes for this body is {ECX} (the call result is a
        // call clobber, not an explicit exit write); the ABI must match it.
        const GuestAbi caller_with_ecx =
            make_abi(1, RegSet::of(Reg::ECX), CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70004600u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003600u, body.size(), caller_with_ecx));
        const FunctionEntry* entry = table.find_by_ea(0x70003600u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.undef_value_use",
                           "return_defs", std::nullopt,
                           "return_defs lacks EAX");
        }
    }

    // --- Negative: flags consumed across a call ------------------------------
    {
        const Bytes body = {
            0x55, 0x8B, 0xEC,              // push ebp; mov ebp,esp
            0x8B, 0x4D, 0x08,              // mov ecx,[ebp+8]
            0x39, 0xC9,                    // cmp ecx,ecx
            0x51,                          // push ecx
            0xE8, 0xF2, 0x00, 0x00, 0x00,  // call 0x70001D00
            0x83, 0xC4, 0x04,              // add esp,4
            0x74, 0x00,                    // jz next (flags undefined)
            0x5D, 0xC3};
        const GuestAbi target_abi =
            make_abi(1, kEax, CleanupOwner::Caller, 0);
        // Canonical exit_writes for this body is {ECX}; the call clobber is
        // not part of explicit exit_writes.
        const GuestAbi flags_abi =
            make_abi(1, RegSet::of(Reg::ECX), CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001D00u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70001C00u, body.size(), flags_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001C00u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.undef_value_use",
                           "flags_undefined", 0x70001C11u,
                           "flags consumed after call");
        }
    }

    // --- Shared AbiId: per-entry target writes / cleanup ---------------------
    {
        const GuestAbi target_a = make_abi(2, kEax, CleanupOwner::Caller, 0);
        const GuestAbi target_b = make_abi(2, kEax, CleanupOwner::Callee, 8);
        const GuestAbi target_c =
            make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70002000u, 5u, target_a));
        CHECK(insert_entry(table, 0x70002100u, 5u, target_b));
        CHECK(insert_entry(table, 0x70002200u, 5u, target_c));
        CHECK(insert_entry(table, 0x70001000u, kCaller.size(), caller_abi));
        const FunctionEntry* ta = table.find_by_ea(0x70002000u);
        const FunctionEntry* tb = table.find_by_ea(0x70002100u);
        const FunctionEntry* tc = table.find_by_ea(0x70002200u);
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(ta != nullptr && tb != nullptr && tc != nullptr &&
              entry != nullptr);
        if (ta == nullptr || tb == nullptr || tc == nullptr ||
            entry == nullptr) {
            std::fprintf(stderr,
                         "direct_call_codegen_probe: shared-table setup failed\n");
            return 2;
        }
        CHECK(ta->abi_id == tb->abi_id);
        CHECK(tb->abi_id == tc->abi_id);
        CHECK(ta->abi.cleanup.owner == CleanupOwner::Caller);
        CHECK(tb->abi.cleanup.owner == CleanupOwner::Callee);
        CHECK(ta->abi.writes == kEax);
        CHECK(tb->abi.writes == kEax);
        CHECK(tc->abi.writes == kEaxEcx);

        // add esp,8 caller targeting A (Caller/0): positive.
        const Bytes to_a = make_caller_bytes(0x70001000u, 0x70002000u, true);
        {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(to_a), table,
                                                &result, &diagnostic));
            CHECK(result.definition.find("lift_fn_1_70002000") !=
                  std::string::npos);
        }
        // add esp,8 caller targeting B (Callee/8): layout mismatch.
        {
            const Bytes to_b = make_caller_bytes(0x70001000u, 0x70002100u, true);
            expect_failure(*entry, to_b, table, "gen.layout_mismatch",
                           "function_call_cleanup", 0x70001010u,
                           "shared AbiId target B Callee cleanup with add esp");
        }
        // add esp,8 caller targeting C (writes {EAX,ECX}): the per-entry write
        // set is legal; the caller does not read the clobbered ECX, so the
        // call generates. The shared AbiId must not hide the per-entry writes
        // difference from the resolver.
        {
            const Bytes to_c = make_caller_bytes(0x70001000u, 0x70002200u, true);
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(to_c), table,
                                                &result, &diagnostic));
            CHECK(result.definition.find("lift_fn_1_70002200") !=
                  std::string::npos);
        }
        // No-cleanup caller targeting B (Callee/8): positive.
        {
            const Bytes to_b = make_caller_bytes(0x70001000u, 0x70002100u, false);
            const FunctionEntry no_cleanup_entry =
                with_range(*entry, to_b.size());
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(no_cleanup_entry,
                                                bytes_span(to_b), table,
                                                &result, &diagnostic));
            CHECK(result.definition.find(
                      "r_eax = age::engine::generated::lift_fn_1_70002100(base, "
                      "r_eax, r_ecx);") != std::string::npos);
        }
        // No-cleanup caller targeting A (Caller/0): cleanup missing.
        {
            const Bytes to_a = make_caller_bytes(0x70001000u, 0x70002000u, false);
            const FunctionEntry no_cleanup_entry =
                with_range(*entry, to_a.size());
            expect_failure(no_cleanup_entry, to_a, table,
                           "gen.layout_mismatch", "function_call_cleanup",
                           0x7000100Bu,
                           "shared AbiId target A missing add esp");
        }
    }

    // --- Resolver contract: canonical facts traversal, structured errors ---
    {
        using namespace age::engine::codegen;
        FunctionAnalysis analysis;
        Diagnostic analysis_diag;
        CHECK(analyze_function(bytes_span(kCaller), 0x70001000u, &analysis,
                               &analysis_diag));
        CHECK(analysis.facts.call_sites.size() == 1);
        // The resolver consumes analysis.facts.call_sites together with the
        // canonical analysis.cfg / analysis.insns facts (call order and stack
        // adjustments); facts.args is a candidate cluster, not final
        // attribution.
        CallResolutionInputs inputs{*caller_entry, analysis, main_table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        resolution_error.kind = CallResolutionError::Kind::TargetUnresolved;
        resolution_error.reason = "SENTINEL";
        CHECK(resolve_call_plans(inputs, &plans, &resolution_error));
        CHECK(resolution_error.kind == CallResolutionError::Kind::None);
        CHECK(resolution_error.reason.empty());
        CHECK(plans.size() == 1);
        if (plans.size() == 1) {
            CHECK(plans[0].call_ea == 0x7000100Bu);
            CHECK(plans[0].host_symbol ==
                  "age::engine::generated::lift_fn_1_70002000");
            CHECK(plans[0].args.size() == 2);
            if (plans[0].args.size() == 2) {
                CHECK(plans[0].args[0].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[0].gpr == Gpr32::Eax);
                CHECK(plans[0].args[0].push_ea == 0x7000100Au);
                CHECK(plans[0].args[1].kind == CallArgSource::Kind::Gpr);
                CHECK(plans[0].args[1].gpr == Gpr32::Ecx);
                CHECK(plans[0].args[1].push_ea == 0x70001009u);
            }
        }
        // Indirect call (call eax) -> structured NoUsableCallPlan, no plan
        // written.
        {
            const Bytes indirect = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
            FunctionAnalysis indirect_analysis;
            Diagnostic indirect_diag;
            CHECK(analyze_function(bytes_span(indirect), 0x70001000u,
                                   &indirect_analysis, &indirect_diag));
            CHECK(indirect_analysis.facts.call_sites.size() == 1);
            CallResolutionInputs indirect_inputs{*caller_entry,
                                                indirect_analysis,
                                                main_table};
            std::vector<CallEmitPlan> untouched(1);
            untouched[0].call_ea = 0xDEADBEEFu;
            untouched[0].host_symbol = "SENTINEL_SYMBOL";
            CallResolutionError error;
            CHECK(!resolve_call_plans(indirect_inputs, &untouched, &error));
            CHECK(error.kind == CallResolutionError::Kind::NoUsableCallPlan);
            CHECK(error.call_ea == 0x70001003u);
            CHECK(error.mnemonic.has_value() && *error.mnemonic == "call");
            CHECK(!error.reason.empty());
            CHECK(untouched.size() == 1);
            CHECK(untouched[0].call_ea == 0xDEADBEEFu);
            CHECK(untouched[0].host_symbol == "SENTINEL_SYMBOL");
        }
        // The generic resolver accepts a per-entry target ABI whose writes are
        // {EAX,ECX}; the caller treats ECX as clobbered after the call. Only
        // out-of-contract writes (e.g. callee-saved) fail; the EAX return is
        // carried by ret.regs.
        {
            const GuestAbi target_writes_ecx =
                make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
            FunctionTable table;
            CHECK(insert_entry(table, 0x70002000u, 5u, target_writes_ecx));
            CHECK(insert_entry(table, 0x70001000u, kCaller.size(),
                               caller_abi));
            const FunctionEntry* entry = table.find_by_ea(0x70001000u);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CallResolutionInputs writes_inputs{*entry, analysis, table};
                std::vector<CallEmitPlan> generic_plans;
                CallResolutionError generic_error;
                CHECK(resolve_call_plans(writes_inputs, &generic_plans,
                                         &generic_error));
                CHECK(generic_plans.size() == 1);
                CHECK(generic_error.kind == CallResolutionError::Kind::None);
            }
        }
    }

    // --- Known-WinMain constant vtable call: analyzer rewrite + resolver ----
    {
        using namespace age::engine::codegen;
        const guest_ea fn = 0x70001000u;
        const guest_ea ctor_ea = 0x00401AA0u;
        const guest_ea target_ea = 0x00401C60u;
        Bytes code = {0x55, 0x8B, 0xEC, 0x56, 0xE8, 0x00, 0x00, 0x00, 0x00,
                      0x8B, 0xF0, 0x8B, 0x16, 0x6A, 0x01, 0x8B, 0xCE, 0x8B,
                      0x02, 0xFF, 0xD0, 0x5E, 0xB8, 0x01, 0x00, 0x00, 0x00,
                      0x8B, 0xE5, 0x5D, 0xC3};
        const u32 rel = static_cast<u32>(ctor_ea - (fn + 9u));
        code[5] = static_cast<u8>(rel & 0xFFu);
        code[6] = static_cast<u8>((rel >> 8) & 0xFFu);
        code[7] = static_cast<u8>((rel >> 16) & 0xFFu);
        code[8] = static_cast<u8>((rel >> 24) & 0xFFu);
        FunctionAnalysis analysis;
        Diagnostic analysis_diag;
        CHECK(analyze_function(bytes_span(code), fn, &analysis,
                               &analysis_diag));
        CHECK(analysis.facts.call_sites.size() == 2);
        if (analysis.facts.call_sites.size() == 2) {
            const CallSiteFact& site = analysis.facts.call_sites[1];
            CHECK(site.ea == fn + 19u);
            CHECK(site.kind == CallTargetKind::Direct);
            CHECK(site.target_ea == target_ea);
            CHECK(site.args_across_ecx_setup);
            CHECK(site.args.size() == 1);
            if (site.args.size() == 1) {
                CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                CHECK(site.args[0].imm == 1u);
                CHECK(site.args[0].source_ea == fn + 13u);
            }
        }
        const RegSet writes =
            RegSet::of(age::engine::abi::Reg::EAX)
                .with(age::engine::abi::Reg::ECX)
                .with(age::engine::abi::Reg::EDX);
        FunctionTable table;
        CHECK(insert_entry(table, fn, code.size(),
                           make_abi(0, writes, CleanupOwner::Caller, 0)));
        CHECK(insert_entry(table, ctor_ea, 5,
                           make_abi(0, RegSet::of(age::engine::abi::Reg::EAX),
                                    CleanupOwner::Caller, 0)));
        const GuestAbi target_abi = make_this_stack_abi(
            RegSet::of(age::engine::abi::Reg::EAX), CleanupOwner::Callee, 4,
            1);
        CHECK(insert_entry(table, target_ea, 5, target_abi));
        const FunctionEntry* caller = table.find_by_ea(fn);
        CHECK(caller != nullptr);
        if (caller != nullptr) {
            CallResolutionInputs inputs{*caller, analysis, table};
            std::vector<CallEmitPlan> plans;
            CallResolutionError error;
            CHECK(resolve_call_plans(inputs, &plans, &error));
            CHECK(error.kind == CallResolutionError::Kind::None);
            CHECK(plans.size() == 2);
            if (plans.size() == 2) {
                const CallEmitPlan& plan = plans[1];
                CHECK(plan.call_ea == fn + 19u);
                CHECK(plan.host_symbol.find("00401c60") !=
                      std::string::npos);
                CHECK(plan.args.size() == 2);
                if (plan.args.size() == 2) {
                    CHECK(plan.args[0].kind == CallArgSource::Kind::Reg);
                    CHECK(plan.args[0].gpr == Gpr32::Ecx);
                    CHECK(plan.args[0].push_ea == 0u);
                    CHECK(plan.args[1].kind == CallArgSource::Kind::Imm32);
                    CHECK(plan.args[1].imm == 1u);
                    CHECK(plan.args[1].push_ea == fn + 13u);
                }
            }
        }
        // Negative: a target ABI without index-0 Reg ECX (this) must fail
        // closed because the call was collected across the ECX setup.
        {
            FunctionTable bad_table;
            CHECK(insert_entry(bad_table, fn, code.size(),
                               make_abi(0, writes, CleanupOwner::Caller, 0)));
            CHECK(insert_entry(
                bad_table, ctor_ea, 5,
                make_abi(0, RegSet::of(age::engine::abi::Reg::EAX),
                         CleanupOwner::Caller, 0)));
            CHECK(insert_entry(
                bad_table, target_ea, 5,
                make_abi(1, RegSet::of(age::engine::abi::Reg::EAX),
                         CleanupOwner::Callee, 4)));
            const FunctionEntry* bad_caller = bad_table.find_by_ea(fn);
            CHECK(bad_caller != nullptr);
            if (bad_caller != nullptr) {
                CallResolutionInputs bad_inputs{*bad_caller, analysis,
                                                bad_table};
                std::vector<CallEmitPlan> bad_plans;
                CallResolutionError bad_error;
                CHECK(!resolve_call_plans(bad_inputs, &bad_plans,
                                          &bad_error));
                CHECK(bad_error.kind == CallResolutionError::Kind::ArgsShape);
                CHECK(bad_error.call_ea == fn + 19u);
            }
        }
    }

    // --- Import thunk resolution: direct target absent from FunctionTable ----
    {
        using namespace age::engine::codegen;
        loader::PeImage image;
        image.image_base = 0x400000u;
        loader::PeSection section;
        section.name = ".text";
        section.va = 0x1000u;
        section.vsize = 0x20u;
        section.raw_offset = 0u;
        section.raw_size = 0x20u;
        section.characteristics = 0x20000000u;
        image.sections.push_back(section);
        image.bytes.assign(0x20u, 0xCCu);
        constexpr guest_ea kImportSlot = 0x405000u;
        image.bytes[0] = 0xFFu;
        image.bytes[1] = 0x25u;
        image.bytes[2] = static_cast<u8>(kImportSlot & 0xFFu);
        image.bytes[3] = static_cast<u8>((kImportSlot >> 8) & 0xFFu);
        image.bytes[4] = static_cast<u8>((kImportSlot >> 16) & 0xFFu);
        image.bytes[5] = static_cast<u8>((kImportSlot >> 24) & 0xFFu);
        loader::ImportSlot slot;
        slot.slot_ea = kImportSlot;
        image.imports.push_back(slot);
        ImportThunkTable thunks;
        std::string error;
        CHECK(build_import_thunk_table(image, &thunks, &error));
        CHECK(thunks.targets.size() == 1);
        if (thunks.targets.size() == 1) {
            CHECK(thunks.targets[0].thunk_ea == 0x401000u);
            CHECK(thunks.targets[0].slot_ea == kImportSlot);
            CHECK(thunks.targets[0].host_symbol ==
                  "age::engine::generated::lift_import_00405000");
        }
        const Bytes body = make_caller_bytes(0x70001000u, 0x401000u, true);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001000u, body.size(), caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            FunctionAnalysis analysis;
            Diagnostic analysis_diag;
            CHECK(analyze_function(bytes_span(body), 0x70001000u, &analysis,
                                   &analysis_diag));
            CallResolutionInputs input{*entry, analysis, table, &thunks};
            std::vector<CallEmitPlan> plans;
            CallResolutionError resolution_error;
            CHECK(resolve_call_plans(input, &plans, &resolution_error));
            CHECK(plans.size() == 1);
            if (plans.size() == 1) {
                CHECK(plans[0].host_symbol ==
                      "age::engine::generated::lift_import_00405000");
                CHECK(plans[0].args.size() == 2);
                if (plans[0].args.size() == 2) {
                    CHECK(plans[0].args[0].kind ==
                          CallArgSource::Kind::Gpr);
                    CHECK(plans[0].args[0].gpr == Gpr32::Eax);
                    CHECK(plans[0].args[1].kind ==
                          CallArgSource::Kind::Gpr);
                    CHECK(plans[0].args[1].gpr == Gpr32::Ecx);
                }
                GenerateInputs generate_inputs;
                generate_inputs.calls = std::span<const CallEmitPlan>(
                    plans.data(), plans.size());
                LeafCodegenResult leaf;
                Diagnostic gen_diag;
                CHECK(generate_function(*entry, analysis, generate_inputs,
                                        &leaf, &gen_diag));
                CHECK(leaf.definition.find("lift_import_00405000") !=
                      std::string::npos);
            }
        }

        // Direct import thunk with a push before a mov ecx,reg setup: the
        // resolver has no target ABI to verify a thiscall shape, so the
        // cross-setup collection must be rejected fail-closed (before that
        // collection this looked like an ordinary zero-arg import call).
        {
            const guest_ea setup_caller_ea = 0x70001000u;
            Bytes setup_body = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00,
                                0x00, 0x50, 0x89, 0xC1, 0xE8, 0x00, 0x00,
                                0x00, 0x00, 0x5D, 0xC3};
            const guest_ea next = setup_caller_ea + 16u;
            const u32 rel = static_cast<u32>(0x401000u - next);
            setup_body[12] = static_cast<u8>(rel & 0xFFu);
            setup_body[13] = static_cast<u8>((rel >> 8) & 0xFFu);
            setup_body[14] = static_cast<u8>((rel >> 16) & 0xFFu);
            setup_body[15] = static_cast<u8>((rel >> 24) & 0xFFu);
            FunctionTable setup_table;
            CHECK(insert_entry(setup_table, setup_caller_ea, setup_body.size(),
                               caller_abi));
            const FunctionEntry* setup_entry =
                setup_table.find_by_ea(setup_caller_ea);
            CHECK(setup_entry != nullptr);
            if (setup_entry != nullptr) {
                FunctionAnalysis setup_analysis;
                Diagnostic setup_analysis_diag;
                CHECK(analyze_function(bytes_span(setup_body),
                                       setup_caller_ea, &setup_analysis,
                                       &setup_analysis_diag));
                CHECK(setup_analysis.facts.call_sites.size() == 1);
                if (setup_analysis.facts.call_sites.size() == 1) {
                    const CallSiteFact& site =
                        setup_analysis.facts.call_sites[0];
                    CHECK(site.kind == CallTargetKind::Direct);
                    CHECK(site.target_ea == 0x401000u);
                    CHECK(site.args_across_ecx_setup);
                    CHECK(site.args.size() == 1);
                    if (site.args.size() == 1) {
                        CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                        CHECK(site.args[0].gpr == Gpr32::Eax);
                        CHECK(site.args[0].stack_off == 0u);
                    }
                }
                CallResolutionInputs setup_input{
                    *setup_entry, setup_analysis, setup_table, &thunks};
                std::vector<CallEmitPlan> setup_plans;
                CallResolutionError setup_error;
                CHECK(!resolve_call_plans(setup_input, &setup_plans,
                                          &setup_error));
                CHECK(setup_error.kind ==
                      CallResolutionError::Kind::ArgsShape);
                CHECK(setup_error.call_ea == setup_caller_ea + 11u);
                CHECK(setup_error.target_ea == 0x401000u);
            }
        }

        // Direct import thunk with a push before a mov ecx,[abs32] memory
        // setup: like the register setup above, the resolver has no target ABI
        // to verify a thiscall shape and must reject fail-closed.
        {
            const guest_ea setup_caller_ea = 0x70001000u;
            Bytes setup_body = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00,
                                0x00, 0x50, 0x8B, 0x0D, 0x00, 0x00, 0x40,
                                0x00, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D,
                                0xC3};
            const guest_ea next = setup_caller_ea + 20u;
            const u32 rel = static_cast<u32>(0x401000u - next);
            setup_body[16] = static_cast<u8>(rel & 0xFFu);
            setup_body[17] = static_cast<u8>((rel >> 8) & 0xFFu);
            setup_body[18] = static_cast<u8>((rel >> 16) & 0xFFu);
            setup_body[19] = static_cast<u8>((rel >> 24) & 0xFFu);
            FunctionTable setup_table;
            CHECK(insert_entry(setup_table, setup_caller_ea, setup_body.size(),
                               caller_abi));
            const FunctionEntry* setup_entry =
                setup_table.find_by_ea(setup_caller_ea);
            CHECK(setup_entry != nullptr);
            if (setup_entry != nullptr) {
                FunctionAnalysis setup_analysis;
                Diagnostic setup_analysis_diag;
                CHECK(analyze_function(bytes_span(setup_body),
                                       setup_caller_ea, &setup_analysis,
                                       &setup_analysis_diag));
                CHECK(setup_analysis.facts.call_sites.size() == 1);
                if (setup_analysis.facts.call_sites.size() == 1) {
                    const CallSiteFact& site =
                        setup_analysis.facts.call_sites[0];
                    CHECK(site.kind == CallTargetKind::Direct);
                    CHECK(site.target_ea == 0x401000u);
                    CHECK(site.ea == setup_caller_ea + 15u);
                    CHECK(site.args_across_ecx_setup);
                    CHECK(site.args.size() == 1);
                    if (site.args.size() == 1) {
                        CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                        CHECK(site.args[0].gpr == Gpr32::Eax);
                        CHECK(site.args[0].stack_off == 0u);
                        CHECK(site.args[0].source_ea == setup_caller_ea + 8u);
                    }
                }
                CallResolutionInputs setup_input{
                    *setup_entry, setup_analysis, setup_table, &thunks};
                std::vector<CallEmitPlan> setup_plans;
                CallResolutionError setup_error;
                CHECK(!resolve_call_plans(setup_input, &setup_plans,
                                          &setup_error));
                CHECK(setup_error.kind ==
                      CallResolutionError::Kind::ArgsShape);
                CHECK(setup_error.call_ea == setup_caller_ea + 15u);
                CHECK(setup_error.target_ea == 0x401000u);
            }
        }

        // Direct import thunk with a value-computed push: the new
        // args_across_value_computation fact makes no thiscall ABI assumption
        // and does not trigger the this-setup import rejection; the observed
        // two pushes still resolve with matching cleanup.
        {
            const guest_ea vc_caller_ea = 0x70001000u;
            Bytes vc_body = {0x55, 0x8B, 0xEC, 0x6A, 0x11, 0xB8, 0x22, 0x00,
                             0x00, 0x00, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
                             0x83, 0xC4, 0x08, 0x5D, 0xC3};
            const guest_ea next = vc_caller_ea + 16u;
            const u32 rel = static_cast<u32>(0x401000u - next);
            vc_body[12] = static_cast<u8>(rel & 0xFFu);
            vc_body[13] = static_cast<u8>((rel >> 8) & 0xFFu);
            vc_body[14] = static_cast<u8>((rel >> 16) & 0xFFu);
            vc_body[15] = static_cast<u8>((rel >> 24) & 0xFFu);
            FunctionTable vc_table;
            CHECK(insert_entry(vc_table, vc_caller_ea, vc_body.size(),
                               caller_abi));
            const FunctionEntry* vc_entry =
                vc_table.find_by_ea(vc_caller_ea);
            CHECK(vc_entry != nullptr);
            if (vc_entry != nullptr) {
                FunctionAnalysis vc_analysis;
                Diagnostic vc_analysis_diag;
                CHECK(analyze_function(bytes_span(vc_body), vc_caller_ea,
                                       &vc_analysis, &vc_analysis_diag));
                CHECK(vc_analysis.facts.call_sites.size() == 1);
                if (vc_analysis.facts.call_sites.size() == 1) {
                    const CallSiteFact& site =
                        vc_analysis.facts.call_sites[0];
                    CHECK(site.kind == CallTargetKind::Direct);
                    CHECK(site.target_ea == 0x401000u);
                    CHECK(site.args_across_value_computation);
                    CHECK(!site.args_across_ecx_setup);
                    CHECK(site.args.size() == 2);
                    if (site.args.size() == 2) {
                        CHECK(site.args[0].kind == CallArgFact::Kind::Gpr);
                        CHECK(site.args[0].gpr == Gpr32::Eax);
                        CHECK(site.args[0].stack_off == 0u);
                        CHECK(site.args[0].source_ea == vc_caller_ea + 10u);
                        CHECK(site.args[1].kind == CallArgFact::Kind::Imm32);
                        CHECK(site.args[1].imm == 0x11u);
                        CHECK(site.args[1].stack_off == 4u);
                        CHECK(site.args[1].source_ea == vc_caller_ea + 3u);
                    }
                    CHECK(site.has_cleanup);
                    CHECK(site.cleanup_bytes == 8u);
                }
                CallResolutionInputs vc_input{*vc_entry, vc_analysis, vc_table,
                                              &thunks};
                std::vector<CallEmitPlan> vc_plans;
                CallResolutionError vc_error;
                CHECK(resolve_call_plans(vc_input, &vc_plans, &vc_error));
                CHECK(vc_plans.size() == 1);
                if (vc_plans.size() == 1) {
                    CHECK(vc_plans[0].host_symbol ==
                          "age::engine::generated::lift_import_00405000");
                    CHECK(vc_plans[0].args.size() == 2);
                    if (vc_plans[0].args.size() == 2) {
                        CHECK(vc_plans[0].args[0].kind ==
                              CallArgSource::Kind::Gpr);
                        CHECK(vc_plans[0].args[0].gpr == Gpr32::Eax);
                        CHECK(vc_plans[0].args[0].push_ea ==
                              vc_caller_ea + 10u);
                        CHECK(vc_plans[0].args[1].kind ==
                              CallArgSource::Kind::Imm32);
                        CHECK(vc_plans[0].args[1].imm == 0x11u);
                        CHECK(vc_plans[0].args[1].push_ea ==
                              vc_caller_ea + 3u);
                    }
                }
            }
        }

        // T1b: call dword ptr [IAT slot] resolves through the same import
        // slot table and is converted by P4 into an AbiCall.
        CHECK(thunks.slots.size() == 1);
        CHECK(thunks.find_slot(kImportSlot) != nullptr);
        const Bytes memory_body = {
            0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x51, 0x50,
            0xFF, 0x15, 0x00, 0x50, 0x40, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3};
        FunctionTable memory_table;
        CHECK(insert_entry(memory_table, 0x70001000u, memory_body.size(),
                           caller_abi));
        const FunctionEntry* memory_entry =
            memory_table.find_by_ea(0x70001000u);
        CHECK(memory_entry != nullptr);
        if (memory_entry != nullptr) {
            FunctionAnalysis memory_analysis;
            Diagnostic memory_diag;
            CHECK(analyze_function(bytes_span(memory_body), 0x70001000u,
                                   &memory_analysis, &memory_diag));
            CallResolutionInputs memory_input{*memory_entry, memory_analysis,
                                              memory_table, &thunks};
            std::vector<CallEmitPlan> memory_plans;
            CallResolutionError memory_error;
            CHECK(resolve_call_plans(memory_input, &memory_plans,
                                     &memory_error));
            CHECK(memory_plans.size() == 1);
            if (memory_plans.size() == 1) {
                CHECK(memory_plans[0].host_symbol ==
                      "age::engine::generated::lift_import_00405000");
                CHECK(memory_plans[0].args.size() == 2);
                GenerateInputs memory_inputs;
                memory_inputs.calls = std::span<const CallEmitPlan>(
                    memory_plans.data(), memory_plans.size());
                LeafCodegenResult memory_leaf;
                Diagnostic memory_gen_diag;
                CHECK(generate_function(*memory_entry, memory_analysis,
                                        memory_inputs, &memory_leaf,
                                        &memory_gen_diag));
                CHECK(memory_leaf.definition.find(
                          "lift_import_00405000") != std::string::npos);
            }
        }

        // T1b: mov reg,[IAT slot]; call reg resolves through the in-block
        // provenance fact.
        const Bytes register_body = {
            0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x56, 0x8B,
            0x35, 0x00, 0x50, 0x40, 0x00, 0x51, 0x50, 0xFF, 0xD6, 0x83, 0xC4,
            0x08, 0x5E, 0x5D, 0xC3};
        FunctionTable register_table;
        CHECK(insert_entry(register_table, 0x70001000u,
                           register_body.size(), caller_abi));
        const FunctionEntry* register_entry =
            register_table.find_by_ea(0x70001000u);
        CHECK(register_entry != nullptr);
        if (register_entry != nullptr) {
            FunctionAnalysis register_analysis;
            Diagnostic register_diag;
            CHECK(analyze_function(bytes_span(register_body), 0x70001000u,
                                   &register_analysis, &register_diag));
            CHECK(register_analysis.facts.call_sites.size() == 1);
            if (register_analysis.facts.call_sites.size() == 1) {
                const CallSiteFact& site =
                    register_analysis.facts.call_sites[0];
                CHECK(site.kind == CallTargetKind::Register);
                CHECK(site.target_reg == age::engine::abi::Reg::ESI);
                CHECK(site.target_reg_abs_source == kImportSlot);
            }
            CallResolutionInputs register_input{*register_entry,
                                                register_analysis,
                                                register_table, &thunks};
            std::vector<CallEmitPlan> register_plans;
            CallResolutionError register_error;
            CHECK(resolve_call_plans(register_input, &register_plans,
                                     &register_error));
            CHECK(register_plans.size() == 1);
            if (register_plans.size() == 1) {
                CHECK(register_plans[0].host_symbol ==
                      "age::engine::generated::lift_import_00405000");
                CHECK(register_plans[0].args.size() == 2);
                // The source `mov esi,[IAT]` instruction itself still needs
                // T1 folding/lowering; this slice verifies the call plan only.
            }
        }
    }

    // --- Early push across argless thiscall + register target setup --------
    // Synthetic thiscall A(L=0) + pure Stack B(L=8): the early immediate push
    // is deferred across A and becomes B's stack_off 4 argument.
    {
        constexpr guest_ea caller_ea = 0x7000A000u;
        constexpr guest_ea target_a_ea = 0x7000B000u;
        constexpr guest_ea target_b_ea = 0x7000C000u;
        const guest_ea call_a_ea = caller_ea + 15u;
        const guest_ea call_b_ea = caller_ea + 25u;
        const guest_ea early_push_ea = caller_ea + 8u;
        const guest_ea own_push_ea = caller_ea + 20u;
        const GuestAbi target_a = make_this_abi(kEax, CleanupOwner::Caller, 0);
        const GuestAbi target_b =
            make_abi(2, kEax, CleanupOwner::Callee, 8);
        const GuestAbi caller_abi =
            make_abi(0, kEaxEcxEdx, CleanupOwner::Caller, 0);
        const auto patch_rel = [](Bytes& bytes, std::size_t rel_at,
                                  guest_ea call_ea, guest_ea target_ea) {
            const u32 rel = static_cast<u32>(target_ea - (call_ea + 5u));
            bytes[rel_at + 0] = static_cast<u8>(rel & 0xFFu);
            bytes[rel_at + 1] = static_cast<u8>((rel >> 8) & 0xFFu);
            bytes[rel_at + 2] = static_cast<u8>((rel >> 16) & 0xFFu);
            bytes[rel_at + 3] = static_cast<u8>((rel >> 24) & 0xFFu);
        };
        FunctionTable table;
        CHECK(insert_entry(table, target_a_ea, 4, target_a));
        CHECK(insert_entry(table, target_b_ea, 4, target_b));

        // Positive: mov ecx,edx (non-LEA) setup so generation is not blocked
        // by an LEA; B's callee cleanup ret 8 needs no add esp.
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00, 0x68,
                          0x11, 0x11, 0x11, 0x11, 0x89, 0xD1, 0xE8, 0x00, 0x00,
                          0x00, 0x00, 0x68, 0x22, 0x22, 0x22, 0x22, 0xE8, 0x00,
                          0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D,
                          0xC3};
            patch_rel(body, 16, call_a_ea, target_a_ea);
            patch_rel(body, 26, call_b_ea, target_b_ea);
            FunctionTable positive_table = table;
            CHECK(insert_entry(positive_table, caller_ea, body.size(),
                               caller_abi));
            const FunctionEntry* entry =
                positive_table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                LeafCodegenResult result;
                Diagnostic diagnostic;
                CHECK(age::engine::codegen::unified_test::
                          generate_unified_function(*entry, bytes_span(body),
                                                    positive_table, &result,
                                                    &diagnostic));
                CHECK(result.symbol ==
                      "age::engine::generated::lift_fn_1_7000a000");
                CHECK(result.definition.find(
                          "lift_fn_1_7000b000(base, r_ecx)") !=
                      std::string::npos);
                CHECK(result.definition.find(
                          "lift_fn_1_7000c000(base, 0x22222222u, "
                          "0x11111111u)") != std::string::npos);
                CHECK(result.definition.find("push") == std::string::npos);
                CHECK(result.definition.find("pop") == std::string::npos);
            }
        }

        // Negative: an early Gpr push may not cross a call; generation must
        // fail at B's call site instead of emitting the call-point register.
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00,
                          0xB8, 0x55, 0x00, 0x00, 0x00, 0x50, 0x89, 0xD1,
                          0xE8, 0x00, 0x00, 0x00, 0x00, 0x68, 0x22, 0x22,
                          0x22, 0x22, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xB8,
                          0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
            const guest_ea gpr_call_a_ea = caller_ea + 16u;
            const guest_ea gpr_call_b_ea = caller_ea + 26u;
            patch_rel(body, 17, gpr_call_a_ea, target_a_ea);
            patch_rel(body, 27, gpr_call_b_ea, target_b_ea);
            FunctionTable negative_table = table;
            CHECK(insert_entry(negative_table, caller_ea, body.size(),
                               caller_abi));
            const FunctionEntry* entry =
                negative_table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, negative_table, "gen.abi_missing",
                               "function_call_args", gpr_call_b_ea,
                               "early Gpr push across call fails closed");
            }
        }

        // Negative: an early immediate with no later consumer reaches block end
        // and fails closed (not silently dropped).
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00, 0x68,
                          0x11, 0x11, 0x11, 0x11, 0x89, 0xD1, 0xE8, 0x00, 0x00,
                          0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
            patch_rel(body, 16, call_a_ea, target_a_ea);
            FunctionTable negative_table = table;
            CHECK(insert_entry(negative_table, caller_ea, body.size(),
                               caller_abi));
            const FunctionEntry* entry =
                negative_table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, negative_table, "gen.abi_missing",
                               "function_call_args", call_a_ea,
                               "unconsumed early push fails closed");
            }
        }
        // Negative: a memory write between the deferred push and B fails
        // closed (the pending stack slot could be overwritten), even though B
        // would otherwise consume it.
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0xBA, 0x34, 0x12, 0x00, 0x00, 0x68,
                          0x11, 0x11, 0x11, 0x11, 0x89, 0xD1, 0xE8, 0x00, 0x00,
                          0x00, 0x00, 0xC7, 0x45, 0xFC, 0xEF, 0xBE, 0xAD, 0xDE,
                          0x68, 0x22, 0x22, 0x22, 0x22, 0xE8, 0x00, 0x00, 0x00,
                          0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x5D, 0xC3};
            const guest_ea store_call_a_ea = caller_ea + 15u;
            const guest_ea store_call_b_ea = caller_ea + 32u;
            patch_rel(body, 16, store_call_a_ea, target_a_ea);
            patch_rel(body, 33, store_call_b_ea, target_b_ea);
            FunctionTable negative_table = table;
            CHECK(insert_entry(negative_table, caller_ea, body.size(),
                               caller_abi));
            const FunctionEntry* entry =
                negative_table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, negative_table, "gen.abi_missing",
                               "function_call_args", store_call_a_ea,
                               "memory write with pending early push fails "
                               "closed");
            }
        }

        // Negative: a body save/temp push between the deferred push and B
        // fails closed; only a candidate push of the NEXT call is allowed.
        {
            Bytes body = {0x55, 0x8B, 0xEC, 0x53, 0xBA, 0x34, 0x12, 0x00, 0x00,
                          0x68, 0x11, 0x11, 0x11, 0x11, 0x89, 0xD1, 0xE8, 0x00,
                          0x00, 0x00, 0x00, 0x53, 0x90, 0x68, 0x22, 0x22, 0x22,
                          0x22, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00,
                          0x00, 0x00, 0x5B, 0x5D, 0xC3};
            const guest_ea save_call_a_ea = caller_ea + 16u;
            const guest_ea save_call_b_ea = caller_ea + 28u;
            patch_rel(body, 17, save_call_a_ea, target_a_ea);
            patch_rel(body, 29, save_call_b_ea, target_b_ea);
            FunctionTable negative_table = table;
            CHECK(insert_entry(negative_table, caller_ea, body.size(),
                               caller_abi));
            const FunctionEntry* entry =
                negative_table.find_by_ea(caller_ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                expect_failure(*entry, body, negative_table, "gen.abi_missing",
                               "function_call_args", save_call_a_ea,
                               "body save push with pending early push fails "
                               "closed");
            }
        }
        (void)early_push_ea;
        (void)own_push_ea;
    }

    // --- Negative: analyzer accepts MUL/SETcc, P6 rejects the Opaque node --
    {
        const guest_ea caller_ea = 0x70004800u;
        const Bytes body = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0xBA, 0x02, 0x00, 0x00, 0x00, 0xF7, 0xE2, 0x0F,
                            0x90, 0xC1, 0x5D, 0xC3};
        const GuestAbi abi =
            make_abi(0, kEaxEcxEdx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, caller_ea, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.form_unsupported",
                           "function_emit", caller_ea + 13u,
                           "mul/setcc Opaque P6 rejection");
        }
    }
    // --- Negative: analyzer accepts CDQ/IDIV, P6 rejects the Opaque node ---
    {
        const guest_ea caller_ea = 0x70004A00u;
        const Bytes body = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0xB9, 0x02, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
                            0x00, 0x00, 0x99, 0xF7, 0xF9, 0x5D, 0xC3};
        const GuestAbi abi =
            make_abi(0, kEaxEcxEdx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, caller_ea, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.form_unsupported",
                           "function_emit", caller_ea + 18u,
                           "cdq/idiv Opaque P6 rejection");
        }
    }
    // --- Negative: analyzer accepts ROL, P6 rejects the Opaque node ---------
    {
        const guest_ea caller_ea = 0x70004C00u;
        const Bytes body = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0xC1, 0xC0, 0x0B, 0x5D, 0xC3};
        const GuestAbi abi = make_abi(0, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, caller_ea, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.form_unsupported",
                           "function_emit", caller_ea + 8u,
                           "rol Opaque P6 rejection");
        }
    }
    // --- Negative: analyzer accepts a base-less indexed LEA, but generation
    // still fails closed before emission (the LEA address form requires a
    // FramePlan, which the unified generator fixture does not supply). -------
    {
        const guest_ea caller_ea = 0x70004B00u;
        const Bytes body = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0x8D, 0x0C, 0x85, 0x04, 0x00, 0x00, 0x00, 0x5D,
                            0xC3};
        const GuestAbi abi = make_abi(0, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, caller_ea, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.frame_plan_missing",
                           "function_frame_plan", caller_ea + 8u,
                           "base-less indexed LEA fails closed");
        }
    }
    // --- Negative: REP STOSD is rejected by the support predicate first ----
    {
        const guest_ea caller_ea = 0x70004900u;
        const Bytes body = {0x55, 0x8B, 0xEC, 0x57, 0xB8, 0x01, 0x00, 0x00,
                            0x00, 0xB9, 0x04, 0x00, 0x00, 0x00, 0xBF, 0x00,
                            0x01, 0x00, 0x00, 0xF3, 0xAB, 0x5F, 0x5D, 0xC3};
        const GuestAbi abi =
            make_abi(0, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, caller_ea, body.size(), abi));
        const FunctionEntry* entry = table.find_by_ea(caller_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.form_unsupported",
                           "function_emit", caller_ea + 19u,
                           "rep stosd non-local write");
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "direct_call_codegen_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "direct_call_codegen_probe: OK (%d checks; direct call host call, "
        "args order, cleanup, shared-AbiId per-entry ABI, ranges/ABI/call "
        "negatives, resolver canonical-facts/structured-error contract)\n",
        g_checks);
    return 0;
}
