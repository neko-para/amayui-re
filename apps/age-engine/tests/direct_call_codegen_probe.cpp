// Module 03 S2a-2 probe: direct-call codegen shape and negatives (no link).
//
// Synthetic byte fixtures only. Expected values come from the x86 encodings
// and the S2a-2 closed table (exact 02 FunctionTable target lookup, per-entry
// target GuestAbi, caller/target ABI shape, call-site argument mapping and
// cleanup, and the emitted typed host call). No AGE asset, old emulator, AOT or
// .lst is used as an oracle.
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
#include "codegen/call_facts.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/direct_call_codegen.h"
#include "codegen/leaf_codegen.h"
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
                    guest_ea code_base, const FunctionTable& table,
                    std::span<const guest_ea> special,
                    const char* expected_code,
                    std::optional<guest_ea> expected_insn_ea,
                    const char* label) {
    LeafCodegenResult out;
    out.symbol = "SENTINEL_SYMBOL";
    out.declaration = "SENTINEL_DECL";
    out.definition = "SENTINEL_DEF";
    Diagnostic diagnostic;
    const bool ok = age::engine::codegen::generate_direct_call_function(
        entry, bytes_span(code), code_base, table, &out, &diagnostic, special);
    ++g_checks;
    if (ok) {
        std::fprintf(stderr, "FAIL %s: generation succeeded; expected %s\n",
                     label, expected_code);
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
    const std::span<const guest_ea> no_special;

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
        CHECK(age::engine::codegen::generate_direct_call_function(
            *caller_entry, bytes_span(kCaller), 0x70001000u, main_table,
            &result, &diagnostic));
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
        CHECK(age::engine::codegen::generate_direct_call_function(
            *caller_entry, bytes_span(kCaller), 0x70001000u, main_table,
            &again, &again_diagnostic, no_special));
        CHECK(again.symbol == result.symbol);
        CHECK(again.declaration == result.declaration);
        CHECK(again.definition == result.definition);
    }

    // --- Positive call-free generation of the callee through the same path --
    {
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::generate_direct_call_function(
            *callee_entry, bytes_span(kCallee), 0x70002000u, main_table,
            &result, &diagnostic));
        CHECK(result.symbol == "age::engine::generated::lift_fn_1_70002000");
        CHECK(result.declaration ==
              "u32 lift_fn_1_70002000(std::uint8_t* base, u32 a0, u32 a1);");
        CHECK(result.definition.find("r_eax = a0;") != std::string::npos);
        CHECK(result.definition.find("r_eax = (r_eax - a1);") !=
              std::string::npos);
        CHECK(result.definition.find("lift_fn_1_70001000") ==
              std::string::npos);
    }

    // --- Positive: special_target_ea not matching leaves the call alone ----
    {
        const std::array<guest_ea, 1> unrelated = {0x99990000u};
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::generate_direct_call_function(
            *caller_entry, bytes_span(kCaller), 0x70001000u, main_table,
            &result, &diagnostic,
            std::span<const guest_ea>(unrelated.data(), unrelated.size())));
        CHECK(result.symbol == "age::engine::generated::lift_fn_1_70001000");
    }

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
            CHECK(age::engine::codegen::generate_direct_call_function(
                *entry, bytes_span(kCaller), 0x70001000u, table, &result,
                &diagnostic));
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
        const GuestAbi zero_caller_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003008u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003000u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003000u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::generate_direct_call_function(
                *entry, bytes_span(body), 0x70003000u, table, &result,
                &diagnostic));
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
        const GuestAbi zero_caller_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003200u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003100u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003100u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::generate_direct_call_function(
                *entry, bytes_span(body), 0x70003100u, table, &result,
                &diagnostic));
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
        const GuestAbi zero_caller_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003400u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003300u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003300u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::generate_direct_call_function(
                *entry, bytes_span(body), 0x70003300u, table, &result,
                &diagnostic));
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
        const GuestAbi zero_caller_abi =
            make_abi(0, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70003600u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003500u, body.size(), zero_caller_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70003500u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, 0x70003500u, table, no_special,
                           "gen.layout_mismatch", 0x70003508u,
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
            CHECK(age::engine::codegen::generate_direct_call_function(
                *entry, bytes_span(body), 0x70004000u, table, &result,
                &diagnostic));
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
            expect_failure(*entry, kCaller, 0x70001000u, table, no_special,
                           "gen.target_unresolved", 0x7000100Bu,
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
            expect_failure(*entry, kCaller, 0x70001000u, table, no_special,
                           "gen.target_unresolved", 0x7000100Bu,
                           "not nearest/enclosing lookup");
        }
    }

    // --- Negative: special_target_ea hit ------------------------------------
    {
        const std::array<guest_ea, 1> special = {0x70002000u};
        expect_failure(*caller_entry, kCaller, 0x70001000u, main_table,
                       std::span<const guest_ea>(special.data(), special.size()),
                       "gen.target_unresolved", 0x7000100Bu,
                       "special target");
    }

    // --- Negative: !callable product root is not a T0 target ----------------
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
            expect_failure(*entry, kCaller, 0x70001000u, table, no_special,
                           "gen.target_unresolved", 0x7000100Bu,
                           "non-callable target");
        }
    }

    // --- Negative: indirect call stays outside the shared call table --------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
        const FunctionEntry entry = with_range(*caller_entry, body.size());
        expect_failure(entry, body, 0x70001000u, main_table, no_special,
                       "gen.form_unsupported", 0x70001003u, "call eax");
    }
    // --- Negative: R2 S2a union-only forms rejected by the legacy T0 precheck
    {
        const auto expect_t0_reject = [&](const Bytes& body, guest_ea at,
                                          const char* label) {
            const FunctionEntry entry = with_range(*caller_entry, body.size());
            expect_failure(entry, body, 0x70001000u, main_table, no_special,
                           "gen.form_unsupported", at, label);
        };
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x8D, 0x45, 0xFC, 0x5D, 0xC3},
                         0x70001003u, "T0 lea");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x89, 0x01, 0x5D, 0xC3},
                         0x70001003u, "T0 general memory write");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x8B, 0x05, 0x78, 0x56, 0x34,
                          0x12, 0x5D, 0xC3},
                         0x70001003u, "T0 absolute memory read");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x88, 0x44, 0x8D, 0xF0, 0x5D,
                          0xC3},
                         0x70001003u, "T0 EBP-indexed memory");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x83, 0x45, 0xFC, 0x01, 0x5D,
                          0xC3},
                         0x70001003u, "T0 local RMW");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x66, 0x85, 0xC0, 0x5D, 0xC3},
                         0x70001003u, "T0 16-bit test");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x50, 0x5D, 0xC3},
                         0x70001003u, "T0 non-cluster push");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x83, 0xC4, 0x08, 0x5D, 0xC3},
                         0x70001003u, "T0 non-cluster add esp");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x58, 0x5D, 0xC3},
                         0x70001003u, "T0 value pop");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x8B, 0xC4, 0x5D, 0xC3},
                         0x70001003u, "T0 mov r32,esp");
        expect_t0_reject({0x55, 0x8B, 0xEC, 0x64, 0x8B, 0x05, 0x00, 0x00,
                          0x00, 0x00, 0x5D, 0xC3},
                         0x70001003u, "T0 body fs:[0]");
    }
    // --- Negative: push memory operand is not a call argument ---------------
    {
        const Bytes body = {0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0x5D, 0xC3};
        const FunctionEntry entry = with_range(*caller_entry, body.size());
        expect_failure(entry, body, 0x70001000u, main_table, no_special,
                       "gen.form_unsupported", 0x70001003u, "push [ebp+8]");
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
            expect_failure(*entry, body, 0x70001A00u, table, no_special,
                           "gen.abi_missing", 0x70001A05u,
                           "push ebx not a call argument");
        }
    }

    // --- Negative: target ABI shape mismatches ------------------------------
    const auto expect_target_abi_failure =
        [&](const GuestAbi& target_abi, guest_ea target_ea,
            const char* expected_code, guest_ea expected_insn,
            const char* label) {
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
                expect_failure(*entry, kCaller, 0x70001000u, table, no_special,
                               expected_code, expected_insn, label);
            }
        };
    {
        // Argument count mismatch: target has one parameter, caller pushes two.
        expect_target_abi_failure(
            make_abi(1, kEax, CleanupOwner::Caller, 0), 0x70002000u,
            "gen.abi_missing", 0x7000100Bu, "target arg count mismatch");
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
                                  0x7000100Bu, "target register parameter");
    }
    {
        // I64 / EDX:EAX return instead of I32 / EAX.
        GuestAbi i64_ret = make_abi(2, kEax, CleanupOwner::Caller, 0);
        i64_ret.ret.kind = RetKind::I64;
        i64_ret.ret.value_cls = AbiClass::I64;
        i64_ret.ret.regs = RegSet::of(Reg::EAX).with(Reg::EDX);
        i64_ret.ret.width_bits = 64;
        expect_target_abi_failure(i64_ret, 0x70002000u, "gen.abi_missing",
                                  0x7000100Bu, "target I64 return");
    }
    {
        // Target writes a non-return register (hidden output).
        expect_target_abi_failure(
            make_abi(2, kEaxEcx, CleanupOwner::Caller, 0), 0x70002000u,
            "gen.abi_missing", 0x7000100Bu, "target writes ECX");
    }
    {
        // Target cleanup owner unknown.
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Unknown, 0), 0x70002000u,
            "gen.abi_missing", 0x7000100Bu, "target cleanup owner unknown");
    }
    {
        // Target unique_ret false / normal_ret_count != 1.
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Caller, 0, false, 1), 0x70002000u,
            "gen.abi_missing", 0x7000100Bu, "target unique_ret false");
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Caller, 0, true, 2), 0x70002000u,
            "gen.abi_missing", 0x7000100Bu, "target normal_ret_count 2");
    }
    {
        // Target Caller cleanup with a ret-imm inconsistent with the layout.
        expect_target_abi_failure(
            make_abi(2, kEax, CleanupOwner::Caller, 8), 0x70002000u,
            "gen.abi_missing", 0x7000100Bu,
            "target Caller ret_imm 8");
    }
    {
        // Target stack_off hole (0, 8) is now a legal layout (L=12), but the
        // two pushed slots cover only 8 bytes, so the call args do not cover
        // the target layout L: still gen.abi_missing (now direct_call_args).
        GuestAbi hole = make_abi(2, kEax, CleanupOwner::Caller, 0);
        hole.params[1].loc.stack_off = 8;
        expect_target_abi_failure(
            hole, 0x70002000u, "gen.abi_missing", 0x7000100Bu,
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
            expect_failure(*entry, kCaller, 0x70001000u, table, no_special,
                           "gen.layout_mismatch", 0x70001010u,
                           "callee cleanup with add esp");
        }
        // Callee cleanup and no add esp: positive.
        const Bytes no_cleanup = make_caller_bytes(0x70001000u, 0x70002000u,
                                                   false);
        const FunctionEntry entry_no_cleanup =
            with_range(*entry, no_cleanup.size());
        LeafCodegenResult result;
        Diagnostic diagnostic;
        CHECK(age::engine::codegen::generate_direct_call_function(
            entry_no_cleanup, bytes_span(no_cleanup), 0x70001000u, table,
            &result, &diagnostic));
        CHECK(result.definition.find(
                  "r_eax = age::engine::generated::lift_fn_1_70002000(base, "
                  "r_eax, r_ecx);") != std::string::npos);
    }
    // --- Caller cleanup wrong size / missing (target Caller/0) --------------
    {
        Bytes wrong = kCaller;
        wrong[18] = 0x04u;  // add esp,4 instead of add esp,8
        expect_failure(*caller_entry, wrong, 0x70001000u, main_table,
                       no_special, "gen.layout_mismatch", 0x70001010u,
                       "caller cleanup wrong bytes");
        const Bytes no_cleanup =
            make_caller_bytes(0x70001000u, 0x70002000u, false);
        const FunctionEntry entry_no_cleanup =
            with_range(*caller_entry, no_cleanup.size());
        expect_failure(entry_no_cleanup, no_cleanup, 0x70001000u, main_table,
                       no_special, "gen.layout_mismatch", 0x7000100Bu,
                       "caller cleanup missing");
    }

    // --- Negative: ranges / code_base contract ------------------------------
    {
        FunctionEntry bad = *caller_entry;
        bad.ranges.clear();
        expect_failure(bad, kCaller, 0x70001000u, main_table, no_special,
                       "gen.layout_mismatch", std::nullopt, "zero ranges");
    }
    {
        // Multiple NormalBody ranges are now accepted; this input still fails
        // because the second range extends beyond the code hull (last.end !=
        // entry.ea + code.size()), not because there are two ranges.
        FunctionEntry bad = *caller_entry;
        bad.ranges.push_back(CodeRange{0x70001015u, 0x70001020u, 1,
                                       RangeRole::NormalBody});
        expect_failure(bad, kCaller, 0x70001000u, main_table, no_special,
                       "gen.layout_mismatch", std::nullopt,
                       "range list beyond code end");
    }
    {
        FunctionEntry bad = *caller_entry;
        bad.ranges[0].begin = 0x70001001u;
        expect_failure(bad, kCaller, 0x70001000u, main_table, no_special,
                       "gen.layout_mismatch", std::nullopt,
                       "range begin != entry.ea");
    }
    {
        FunctionEntry bad = *caller_entry;
        bad.ranges[0].end = 0x70001014u;  // one byte short
        expect_failure(bad, kCaller, 0x70001000u, main_table, no_special,
                       "gen.layout_mismatch", std::nullopt,
                       "range length mismatch");
    }
    {
        expect_failure(*caller_entry, kCaller, 0x70001001u, main_table,
                       no_special, "gen.layout_mismatch", std::nullopt,
                       "code_base != entry.ea");
    }
    {
        FunctionEntry bad = *caller_entry;
        bad.ea = 0;
        bad.ranges = {CodeRange{0, static_cast<guest_ea>(kCaller.size()), 1,
                                RangeRole::NormalBody}};
        expect_failure(bad, kCaller, 0u, main_table, no_special,
                       "gen.layout_mismatch", std::nullopt, "entry.ea == 0");
    }

    // --- Negative: caller ABI shape / cleanup -------------------------------
    {
        // Caller stack_off hole {0,8} (L=12) is a legal caller ABI, but the
        // body reads [ebp+0Ch] (slot 4), which is not declared: the
        // whole-function stack-arg mapping fails with gen.layout_mismatch.
        GuestAbi hole = make_abi(2, kEaxEcx, CleanupOwner::Caller, 0);
        hole.params[1].loc.stack_off = 8;
        expect_failure(with_abi(*caller_entry, hole), kCaller, 0x70001000u,
                       main_table, no_special, "gen.layout_mismatch",
                       std::nullopt,
                       "caller hole ABI with stack read at undeclared slot");
    }
    {
        GuestAbi void_ret = caller_abi;
        void_ret.ret.kind = RetKind::Void;
        expect_failure(with_abi(*caller_entry, void_ret), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller return Void");
    }
    {
        GuestAbi this_param = caller_abi;
        this_param.params[0].is_this = true;
        expect_failure(with_abi(*caller_entry, this_param), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller this parameter");
    }
    {
        GuestAbi cleanup_unknown = caller_abi;
        cleanup_unknown.cleanup.owner = CleanupOwner::Unknown;
        expect_failure(with_abi(*caller_entry, cleanup_unknown), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller cleanup owner unknown");
    }
    {
        GuestAbi not_unique = caller_abi;
        not_unique.cleanup.unique_ret = false;
        expect_failure(with_abi(*caller_entry, not_unique), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller unique_ret false");
    }
    {
        GuestAbi two_returns = caller_abi;
        two_returns.cleanup.normal_ret_count = 2;
        expect_failure(with_abi(*caller_entry, two_returns), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller normal_ret_count 2");
    }
    {
        GuestAbi caller_ret_imm = caller_abi;
        caller_ret_imm.cleanup.ret_imm_bytes = 8;
        expect_failure(with_abi(*caller_entry, caller_ret_imm), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller Caller ret_imm 8");
    }
    {
        // Callee/8 caller ABI with a plain ret C3 is caught by the emitter's
        // ret_imm check at the ret instruction.
        GuestAbi callee_cleanup = caller_abi;
        callee_cleanup.cleanup.owner = CleanupOwner::Callee;
        callee_cleanup.cleanup.ret_imm_bytes = 8;
        expect_failure(with_abi(*caller_entry, callee_cleanup), kCaller,
                       0x70001000u, main_table, no_special,
                       "gen.layout_mismatch", 0x70001014u,
                       "caller Callee/8 with plain ret");
    }
    {
        GuestAbi wrong_writes = caller_abi;
        wrong_writes.writes = kEax;
        expect_failure(with_abi(*caller_entry, wrong_writes), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
                       std::nullopt, "caller writes != exit_writes");
    }
    {
        GuestAbi wrong_count = caller_abi;
        wrong_count.params_count = 3;
        expect_failure(with_abi(*caller_entry, wrong_count), kCaller,
                       0x70001000u, main_table, no_special, "gen.abi_missing",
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
            expect_failure(*entry, body, 0x70005000u, table, no_special,
                           "gen.abi_missing", std::nullopt,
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
            expect_failure(*entry, body, 0x70001400u, table, no_special,
                           "gen.undef_value_use", std::nullopt,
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
        const GuestAbi caller_with_eax =
            make_abi(1, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70004600u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70003600u, body.size(), caller_with_eax));
        const FunctionEntry* entry = table.find_by_ea(0x70003600u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, 0x70003600u, table, no_special,
                           "gen.undef_value_use", std::nullopt,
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
        const GuestAbi flags_abi =
            make_abi(1, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, 0x70001D00u, 5u, target_abi));
        CHECK(insert_entry(table, 0x70001C00u, body.size(), flags_abi));
        const FunctionEntry* entry = table.find_by_ea(0x70001C00u);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, 0x70001C00u, table, no_special,
                           "gen.undef_value_use", 0x70001C11u,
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
            CHECK(age::engine::codegen::generate_direct_call_function(
                *entry, bytes_span(to_a), 0x70001000u, table, &result,
                &diagnostic));
            CHECK(result.definition.find("lift_fn_1_70002000") !=
                  std::string::npos);
        }
        // add esp,8 caller targeting B (Callee/8): layout mismatch.
        {
            const Bytes to_b = make_caller_bytes(0x70001000u, 0x70002100u, true);
            expect_failure(*entry, to_b, 0x70001000u, table, no_special,
                           "gen.layout_mismatch", 0x70001010u,
                           "shared AbiId target B Callee cleanup with add esp");
        }
        // add esp,8 caller targeting C (writes {EAX,ECX}): abi missing.
        {
            const Bytes to_c = make_caller_bytes(0x70001000u, 0x70002200u, true);
            expect_failure(*entry, to_c, 0x70001000u, table, no_special,
                           "gen.abi_missing", 0x7000100Bu,
                           "shared AbiId target C writes ECX");
        }
        // No-cleanup caller targeting B (Callee/8): positive.
        {
            const Bytes to_b = make_caller_bytes(0x70001000u, 0x70002100u, false);
            const FunctionEntry no_cleanup_entry =
                with_range(*entry, to_b.size());
            LeafCodegenResult result;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::generate_direct_call_function(
                no_cleanup_entry, bytes_span(to_b), 0x70001000u, table,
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
            expect_failure(no_cleanup_entry, to_a, 0x70001000u, table,
                           no_special, "gen.layout_mismatch", 0x7000100Bu,
                           "shared AbiId target A missing add esp");
        }
    }

    // --- Resolver contract: call_sites-only traversal, structured errors ----
    {
        using namespace age::engine::codegen;
        FunctionAnalysis analysis;
        Diagnostic analysis_diag;
        CHECK(analyze_function(bytes_span(kCaller), 0x70001000u, &analysis,
                               &analysis_diag));
        CHECK(analysis.facts.call_sites.size() == 1);
        // Prove the resolver does not read the legacy derived direct_calls:
        // replace it with garbage that would fail a target lookup.
        analysis.facts.direct_calls.clear();
        DirectCallFact bogus;
        bogus.call_ea = 0xDEADBEEFu;
        bogus.target_ea = 0xDEAD0000u;
        analysis.facts.direct_calls.push_back(bogus);

        CallResolutionConstraints constraints;
        constraints.require_target_writes_eax = true;
        constraints.require_t0_arg_gprs = true;
        constraints.require_t0_abi_shape = true;
        CallResolutionInputs inputs{*caller_entry, analysis, main_table};
        std::vector<CallEmitPlan> plans;
        CallResolutionError resolution_error;
        resolution_error.kind = CallResolutionError::Kind::TargetUnresolved;
        resolution_error.reason = "SENTINEL";
        CHECK(resolve_call_plans(inputs, constraints, &plans,
                                 &resolution_error));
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
        // special_target_ea is a resolver constraint only; failure leaves the
        // output vector untouched.
        {
            const std::array<guest_ea, 1> special = {0x70002000u};
            CallResolutionConstraints special_constraints = constraints;
            special_constraints.special_target_ea =
                std::span<const guest_ea>(special.data(), special.size());
            std::vector<CallEmitPlan> untouched(1);
            untouched[0].call_ea = 0xDEADBEEFu;
            untouched[0].host_symbol = "SENTINEL_SYMBOL";
            CallResolutionError error;
            CHECK(!resolve_call_plans(inputs, special_constraints, &untouched,
                                      &error));
            CHECK(error.kind == CallResolutionError::Kind::SpecialTarget);
            CHECK(error.call_ea == 0x7000100Bu);
            CHECK(error.target_ea == 0x70002000u);
            CHECK(untouched.size() == 1);
            CHECK(untouched[0].call_ea == 0xDEADBEEFu);
            CHECK(untouched[0].host_symbol == "SENTINEL_SYMBOL");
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
            CHECK(!resolve_call_plans(indirect_inputs, constraints, &untouched,
                                      &error));
            CHECK(error.kind == CallResolutionError::Kind::NoUsableCallPlan);
            CHECK(error.call_ea == 0x70001003u);
            CHECK(error.mnemonic.has_value() && *error.mnemonic == "call");
            CHECK(!error.reason.empty());
            CHECK(untouched.size() == 1);
            CHECK(untouched[0].call_ea == 0xDEADBEEFu);
            CHECK(untouched[0].host_symbol == "SENTINEL_SYMBOL");
        }
        // Legacy constraints gate the T0 closed-table target writes check.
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
                std::vector<CallEmitPlan> strict_plans;
                CallResolutionError strict_error;
                CHECK(!resolve_call_plans(writes_inputs, constraints,
                                          &strict_plans, &strict_error));
                CHECK(strict_error.kind ==
                      CallResolutionError::Kind::TargetAbiWrites);
                CHECK(strict_error.write_mask == kEaxEcx.mask());
                CHECK(strict_plans.empty());
                CallResolutionConstraints relaxed = constraints;
                relaxed.require_target_writes_eax = false;
                std::vector<CallEmitPlan> relaxed_plans;
                CallResolutionError relaxed_error;
                CHECK(resolve_call_plans(writes_inputs, relaxed,
                                         &relaxed_plans, &relaxed_error));
                CHECK(relaxed_error.kind == CallResolutionError::Kind::None);
                CHECK(relaxed_plans.size() == 1);
                if (relaxed_plans.size() == 1) {
                    CHECK(relaxed_plans[0].host_symbol ==
                          "age::engine::generated::lift_fn_1_70002000");
                }
            }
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
        "negatives, resolver call_sites-only/structured-error contract)\n",
        g_checks);
    return 0;
}
