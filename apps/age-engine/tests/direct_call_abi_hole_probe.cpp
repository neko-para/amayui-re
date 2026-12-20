// Module 03 slice 03-call-stack-hole-surplus probe (synthetic pure).
//
// Locks the direct-call ABI stack-layout rules with holes + in-layout surplus
// call-site slots:
//   - GuestAbi params are I32 Stack 4-byte slots with strictly increasing,
//     non-overlapping stack_off values; a declared parameter's address is its
//     stack_off, holes are allowed, and the layout span L is
//     max(stack_off + 4) (0 for an empty parameter list);
//   - the adjacent push cluster at a call site must cover exactly the target
//     layout L (args.size() * 4 == L); holes inside L are surplus slots whose
//     pushed value is ignored and never reaches the host call;
//   - host arguments follow target GuestAbi.params order, taking
//     fact.args[stack_off / 4] (not the first N pushes);
//   - cleanup/ret-imm cross-checks use L (Caller: ret_imm 0 + add esp L when
//     L > 0; Callee: ret_imm L + no add esp).
//
// Synthetic byte fixtures only. No AGE asset, old emulator, AOT or .lst is
// used as an oracle. All negative cases also assert form, insn_ea, phase and
// that *out is left untouched.
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/abi_facts.h"
#include "codegen/validator.h"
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
using age::engine::codegen::CallArgFact;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::CallTargetKind;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::LeafCodegenResult;

using Bytes = std::vector<u8>;

constexpr guest_ea kCallerEa = 0x70001000u;
constexpr guest_ea kTargetEa = 0x70002000u;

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

GuestAbi make_abi(std::initializer_list<u16> stack_offs, RegSet writes,
                  CleanupOwner owner, u16 ret_imm, bool unique_ret = true,
                  u8 normal_ret_count = 1) {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = static_cast<u16>(stack_offs.size());
    std::size_t i = 0;
    for (u16 off : stack_offs) {
        GuestParam p;
        p.index = static_cast<u16>(i);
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
        ++i;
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

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

void patch_call_rel32(Bytes& bytes, std::size_t call_offset,
                      guest_ea caller_ea, guest_ea target_ea) {
    const u32 next = static_cast<u32>(caller_ea + call_offset + 5u);
    const u32 rel = static_cast<u32>(target_ea - next);
    bytes[call_offset] = 0xE8u;
    bytes[call_offset + 1] = static_cast<u8>(rel & 0xFFu);
    bytes[call_offset + 2] = static_cast<u8>((rel >> 8) & 0xFFu);
    bytes[call_offset + 3] = static_cast<u8>((rel >> 16) & 0xFFu);
    bytes[call_offset + 4] = static_cast<u8>((rel >> 24) & 0xFFu);
}

// push ebp; mov ebp,esp; push imm32 * immediates (first pushed = highest
// stack slot); call rel32; optional add esp,imm8; pop ebp; ret.
Bytes make_push_body(guest_ea caller_ea, guest_ea target_ea,
                     std::initializer_list<u32> immediates,
                     std::optional<u8> cleanup_bytes = std::nullopt) {
    Bytes bytes = {0x55u, 0x8Bu, 0xECu};
    for (u32 imm : immediates) {
        bytes.push_back(0x68u);
        bytes.push_back(static_cast<u8>(imm & 0xFFu));
        bytes.push_back(static_cast<u8>((imm >> 8) & 0xFFu));
        bytes.push_back(static_cast<u8>((imm >> 16) & 0xFFu));
        bytes.push_back(static_cast<u8>((imm >> 24) & 0xFFu));
    }
    const std::size_t call_offset = bytes.size();
    bytes.insert(bytes.end(), {0xE8u, 0x00u, 0x00u, 0x00u, 0x00u});
    patch_call_rel32(bytes, call_offset, caller_ea, target_ea);
    if (cleanup_bytes.has_value()) {
        bytes.push_back(0x83u);
        bytes.push_back(0xC4u);
        bytes.push_back(*cleanup_bytes);
    }
    bytes.push_back(0x5Du);
    bytes.push_back(0xC3u);
    return bytes;
}

std::string trimmed_line_containing(const std::string& text,
                                    const std::string& needle) {
    const std::size_t pos = text.find(needle);
    if (pos == std::string::npos) {
        return {};
    }
    std::size_t begin = text.rfind('\n', pos);
    begin = (begin == std::string::npos) ? 0 : begin + 1;
    std::size_t end = text.find('\n', pos);
    if (end == std::string::npos) {
        end = text.size();
    }
    std::string line = text.substr(begin, end - begin);
    while (!line.empty() &&
           (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) {
        line.pop_back();
    }
    std::size_t first = 0;
    while (first < line.size() &&
           (line[first] == ' ' || line[first] == '\t')) {
        ++first;
    }
    return line.substr(first);
}

bool expect_success(const FunctionEntry& entry, const Bytes& code,
                    const FunctionTable& table, LeafCodegenResult* result,
                    Diagnostic* diagnostic, const char* label) {
    const bool ok =
        age::engine::codegen::unified_test::generate_unified_function(
            entry, bytes_span(code), table, result, diagnostic);
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL %s: generation failed (expected success): "
                     "code=%s form=%s reason=%s\n",
                     label, diagnostic->code.c_str(),
                     diagnostic->form.value_or("").c_str(),
                     diagnostic->reason.c_str());
        ++g_failures;
    }
    return ok;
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
    if (diagnostic.code != expected_code ||
        diagnostic.form.value_or("") != expected_form) {
        std::fprintf(stderr,
                     "FAIL %s: code/form=%s/%s expected=%s/%s (reason=%s)\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(), expected_code,
                     expected_form, diagnostic.reason.c_str());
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
    const RegSet kEax = RegSet::of(Reg::EAX);
    const RegSet kEaxEcx = RegSet::of(Reg::EAX).with(Reg::ECX);
    const RegSet kEaxEcxEdx =
        RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX);

    const GuestAbi target_hole3_callee16 =
        make_abi({0, 8, 12}, kEax, CleanupOwner::Callee, 16);
    const GuestAbi caller_zero =
        make_abi({}, kEax, CleanupOwner::Caller, 0);
    // Canonical call-only caller: explicit non-call exit_writes is empty; the
    // generic path compares canonical exit_writes against abi.writes.
    const GuestAbi call_only_caller =
        make_abi({}, RegSet{}, CleanupOwner::Caller, 0);

    // --- P1: target hole {0,8,12} + 4 push slots (slot 4 surplus) ----------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u});
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_hole3_callee16));
        CHECK(insert_entry(table, kCallerEa, body.size(), call_only_caller));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            // R2 S2a canonical call_sites cross-check: the same body is a
            // direct call with 4 pushed slots (last push = args[0]), no
            // cleanup (target is Callee/16), and no explicit non-call writes.
            {
                FunctionAnalysis analysis;
                Diagnostic analyze_diagnostic;
                const CodeRange range{kCallerEa,
                                      kCallerEa +
                                          static_cast<guest_ea>(body.size()),
                                      1, RangeRole::NormalBody};
                CHECK(age::engine::codegen::analyze_function(
                    std::span<const u8>(body.data(), body.size()), kCallerEa,
                    std::span<const CodeRange>(&range, 1), &analysis,
                    &analyze_diagnostic));
                CHECK(analysis.facts.exit_writes.mask() == 0);
                CHECK(analysis.facts.return_defs ==
                      RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
                CHECK(analysis.facts.call_sites.size() == 1);
                if (analysis.facts.call_sites.size() == 1) {
                    const CallSiteFact& site =
                        analysis.facts.call_sites[0];
                    CHECK(site.kind == CallTargetKind::Direct);
                    CHECK(site.ea == kCallerEa + 23u);
                    CHECK(site.target_ea == kTargetEa);
                    CHECK(site.args.size() == 4);
                    if (site.args.size() == 4) {
                        CHECK(site.args[0].kind == CallArgFact::Kind::Imm32);
                        CHECK(site.args[0].imm == 0x11111111u);
                        CHECK(site.args[0].source_ea == kCallerEa + 18u);
                        CHECK(site.args[0].stack_off == 0u);
                        CHECK(site.args[1].imm == 0x22222222u);
                        CHECK(site.args[1].stack_off == 4u);
                        CHECK(site.args[2].imm == 0x33333333u);
                        CHECK(site.args[2].stack_off == 8u);
                        CHECK(site.args[3].imm == 0x44444444u);
                        CHECK(site.args[3].stack_off == 12u);
                    }
                    CHECK(!site.has_cleanup);
                    CHECK(site.fallthrough_ea == kCallerEa + 28u);
                    CHECK(site.caller_saved_writes ==
                          RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX));
                }
            }
            LeafCodegenResult result;
            Diagnostic diagnostic;
            diagnostic.code = "UNTOUCHED";
            if (expect_success(*entry, body, table, &result, &diagnostic,
                               "P1")) {
                CHECK(diagnostic.code == "UNTOUCHED");
                CHECK(result.symbol ==
                      "age::engine::generated::lift_fn_1_70001000");
                CHECK(result.declaration ==
                      "u32 lift_fn_1_70001000(std::uint8_t* base);");
                const std::string call_line = trimmed_line_containing(
                    result.definition, "lift_fn_1_70002000(base");
                CHECK(call_line ==
                      "r_eax = age::engine::generated::lift_fn_1_70002000("
                      "base, 0x11111111u, 0x33333333u, 0x44444444u);");
                CHECK(call_line.find("0x22222222") == std::string::npos);
                CHECK(result.definition.find("0x22222222") ==
                      std::string::npos);
                CHECK(result.definition.find("r_esp") == std::string::npos);
                CHECK(result.definition.find("r_ebp") == std::string::npos);
                CHECK(result.definition.find("add esp") == std::string::npos);
                CHECK(result.definition.find("return r_eax;") !=
                      std::string::npos);
            }
        }
    }

    // --- P2: caller+target double hole + 4 slots + ret 0x10 ----------------
    {
        Bytes body = {
            0x55u, 0x8Bu, 0xECu,              // push ebp; mov ebp,esp
            0x8Bu, 0x45u, 0x08u,              // mov eax,[ebp+8]
            0x8Bu, 0x4Du, 0x10u,              // mov ecx,[ebp+0x10]
            0x8Bu, 0x55u, 0x14u,              // mov edx,[ebp+0x14]
            0x52u,                            // push edx (slot 12)
            0x51u,                            // push ecx (slot 8)
            0x68u, 0x88u, 0x77u, 0x66u, 0x55u,  // push 0x55667788 (slot 4)
            0x50u,                            // push eax (slot 0)
            0xE8u, 0x00u, 0x00u, 0x00u, 0x00u,  // call target
            0x5Du,                            // pop ebp
            0xC2u, 0x10u, 0x00u,              // ret 0x10
        };
        patch_call_rel32(body, 20u, kCallerEa, kTargetEa);
        const GuestAbi caller_hole3_callee16 =
            make_abi({0, 8, 12}, kEaxEcxEdx, CleanupOwner::Callee, 16);
        FunctionTable table;
        // Insert the caller first so the canonical shape cache first sees the
        // caller's writes; the target's per-entry {EAX} must still be used.
        CHECK(insert_entry(table, kCallerEa, body.size(),
                           caller_hole3_callee16));
        CHECK(insert_entry(table, kTargetEa, 5u, target_hole3_callee16));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            if (expect_success(*entry, body, table, &result, &diagnostic,
                               "P2")) {
                CHECK(result.symbol ==
                      "age::engine::generated::lift_fn_1_70001000");
                CHECK(result.declaration ==
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, "
                      "u32 a1, u32 a2);");
                CHECK(result.definition.find("r_eax = a0;") !=
                      std::string::npos);
                CHECK(result.definition.find("r_ecx = a1;") !=
                      std::string::npos);
                CHECK(result.definition.find("r_edx = a2;") !=
                      std::string::npos);
                const std::string call_line = trimmed_line_containing(
                    result.definition, "lift_fn_1_70002000(base");
                CHECK(call_line ==
                      "r_eax = age::engine::generated::lift_fn_1_70002000("
                      "base, r_eax, r_ecx, r_edx);");
                CHECK(call_line.find("0x55667788") == std::string::npos);
                CHECK(result.definition.find("0x55667788") ==
                      std::string::npos);
                CHECK(result.definition.find("r_esp") == std::string::npos);
                CHECK(result.definition.find("r_ebp") == std::string::npos);
                CHECK(result.definition.find("return r_eax;") !=
                      std::string::npos);
            }
        }
    }

    // --- P3: old contiguous ABI regression (2 params 0/4, Caller/0) --------
    {
        Bytes body = {
            0x55u, 0x8Bu, 0xECu,              // push ebp; mov ebp,esp
            0x8Bu, 0x45u, 0x08u,              // mov eax,[ebp+8]
            0x8Bu, 0x4Du, 0x0Cu,              // mov ecx,[ebp+0Ch]
            0x51u,                            // push ecx
            0x50u,                            // push eax
            0xE8u, 0x00u, 0x00u, 0x00u, 0x00u,  // call target
            0x83u, 0xC4u, 0x08u,              // add esp,8
            0x5Du, 0xC3u,                     // pop ebp; ret
        };
        patch_call_rel32(body, 11u, kCallerEa, kTargetEa);
        const GuestAbi target_contig2_caller0 =
            make_abi({0, 4}, kEax, CleanupOwner::Caller, 0);
        const GuestAbi caller_contig2_caller0 =
            make_abi({0, 4}, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_contig2_caller0));
        CHECK(insert_entry(table, kCallerEa, body.size(),
                           caller_contig2_caller0));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult result;
            Diagnostic diagnostic;
            if (expect_success(*entry, body, table, &result, &diagnostic,
                               "P3")) {
                CHECK(result.symbol ==
                      "age::engine::generated::lift_fn_1_70001000");
                CHECK(result.declaration ==
                      "u32 lift_fn_1_70001000(std::uint8_t* base, u32 a0, "
                      "u32 a1);");
                CHECK(result.definition.find("r_eax = a0;") !=
                      std::string::npos);
                CHECK(result.definition.find("r_ecx = a1;") !=
                      std::string::npos);
                const std::string call_line = trimmed_line_containing(
                    result.definition, "lift_fn_1_70002000(base");
                CHECK(call_line ==
                      "r_eax = age::engine::generated::lift_fn_1_70002000("
                      "base, r_eax, r_ecx);");
                CHECK(result.definition.find("r_esp") == std::string::npos);
                CHECK(result.definition.find("r_ebp") == std::string::npos);
                CHECK(result.definition.find("return r_eax;") !=
                      std::string::npos);
            }
        }
    }

    // R4a-3: the former adapter-only N1/N2 caller stack-layout cases are now
    // generic caller ABI support checks in generate_function (overlap {0,0} /
    // unaligned {0,2} fail closed before any emission).
    {
        const Bytes body = {0x55u, 0x8Bu, 0xECu, 0x5Du, 0xC3u};
        const GuestAbi caller_overlap =
            make_abi({0, 0}, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_overlap));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_stack_arg", std::nullopt,
                           "N1 caller overlap stack_off");
        }
    }
    {
        const Bytes body = {0x55u, 0x8Bu, 0xECu, 0x5Du, 0xC3u};
        const GuestAbi caller_unaligned =
            make_abi({0, 2}, kEaxEcx, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_unaligned));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_stack_arg", std::nullopt,
                           "N2 caller unaligned stack_off");
        }
    }

    // --- N3: target params {0,0,12} overlap (hole ABI, bad order) ----------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u});
        const GuestAbi target_overlap =
            make_abi({0, 0, 12}, kEax, CleanupOwner::Callee, 16);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_overlap));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_target_abi", kCallerEa + 23u,
                           "N3 target overlap stack_off");
        }
    }

    // --- N3b: target params {0,6} not 4-byte aligned ------------------------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u});
        const GuestAbi target_unaligned =
            make_abi({0, 6}, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_unaligned));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_target_abi", kCallerEa + 23u,
                           "N3b target unaligned stack_off");
        }
    }

    // --- N4: caller hole {0,8} reads undeclared slot [ebp+0xC] --------------
    {
        const Bytes body = {0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x45u, 0x08u,
                            0x8Bu, 0x4Du, 0x0Cu, 0x5Du, 0xC3u};
        const GuestAbi caller_hole = make_abi({0, 8}, kEaxEcx,
                                              CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_hole));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_stack_arg", std::nullopt,
                           "N4 caller hole undeclared stack read");
        }
    }

    // --- N5: target {0,8,12} L=16, caller pushes only 3 slots (12 B) --------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa, {0x03030303u, 0x02020202u, 0x01010101u});
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_hole3_callee16));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_args", kCallerEa + 18u,
                           "N5 args below target layout L");
        }
    }

    // --- N6: target {0,8} L=12, caller pushes 4 slots (16 B) ----------------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x04040404u, 0x03030303u, 0x02020202u, 0x01010101u});
        const GuestAbi target_hole2_caller0 =
            make_abi({0, 8}, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_hole2_caller0));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_args", kCallerEa + 23u,
                           "N6 args above target layout L");
        }
    }

    // --- N7a: target {0,8,12} Callee/16, caller has add esp,16 --------------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u},
            static_cast<u8>(16));
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_hole3_callee16));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_call_cleanup", kCallerEa + 28u,
                           "N7a Callee target with add esp");
        }
    }

    // --- N7b: target {0,8,12} Caller/0 L=16, caller has add esp,12 ----------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u},
            static_cast<u8>(12));
        const GuestAbi target_hole3_caller0 =
            make_abi({0, 8, 12}, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_hole3_caller0));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_call_cleanup", kCallerEa + 28u,
                           "N7b Caller target cleanup below L");
        }
    }

    // --- N8: target {0,8,12} Callee/12 (ret_imm != L=16) --------------------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u});
        const GuestAbi target_bad_ret =
            make_abi({0, 8, 12}, kEax, CleanupOwner::Callee, 12);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_bad_ret));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_target_abi", kCallerEa + 23u,
                           "N8 target ret_imm does not match hole layout L");
        }
    }

    // --- P4: target hole ABI writes {EAX,ECX} is callable -------------------
    // GuestAbi.writes is the target's normal-return write set. The host call
    // returns U32/EAX and does not propagate ECX; a caller that does not read
    // ECX after the call may be generated. A stale post-call read is rejected
    // by generation validation as gpr_clobbered.
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u});
        const GuestAbi target_writes_ecx =
            make_abi({0, 8, 12}, kEaxEcx, CleanupOwner::Callee, 16);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_writes_ecx));
        CHECK(insert_entry(table, kCallerEa, body.size(), call_only_caller));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            LeafCodegenResult out;
            Diagnostic diagnostic;
            CHECK(age::engine::codegen::unified_test::
                      generate_unified_function(*entry, bytes_span(body), table,
                                                &out, &diagnostic));
            CHECK(out.definition.find("lift_fn_1_70002000") !=
                  std::string::npos);
        }
    }

    // --- N10: caller hole {0,8,12} Callee/16 ends in plain ret C3 -----------
    {
        const Bytes body = {0x55u, 0x8Bu, 0xECu, 0x8Bu, 0x45u,
                            0x08u, 0x5Du, 0xC3u};
        const GuestAbi caller_hole3_callee16 =
            make_abi({0, 8, 12}, kEax, CleanupOwner::Callee, 16);
        FunctionTable table;
        CHECK(insert_entry(table, kCallerEa, body.size(),
                           caller_hole3_callee16));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.layout_mismatch",
                           "function_ret_imm", kCallerEa + 7u,
                           "N10 caller ret imm mismatch with hole layout");
        }
    }

    // --- N11: target hole ABI unique_ret false ------------------------------
    {
        const Bytes body = make_push_body(
            kCallerEa, kTargetEa,
            {0x44444444u, 0x33333333u, 0x22222222u, 0x11111111u});
        const GuestAbi target_not_unique =
            make_abi({0, 8, 12}, kEax, CleanupOwner::Callee, 16, false, 1);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_not_unique));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_target_abi", kCallerEa + 23u,
                           "N11 target unique_ret false");
        }
    }

    // --- N12: 0-param target L=0, caller pushes 1 slot ----------------------
    {
        const Bytes body =
            make_push_body(kCallerEa, kTargetEa, {0x01010101u});
        const GuestAbi target_zero =
            make_abi({}, kEax, CleanupOwner::Caller, 0);
        FunctionTable table;
        CHECK(insert_entry(table, kTargetEa, 5u, target_zero));
        CHECK(insert_entry(table, kCallerEa, body.size(), caller_zero));
        const FunctionEntry* entry = table.find_by_ea(kCallerEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            expect_failure(*entry, body, table, "gen.abi_missing",
                           "function_call_args", kCallerEa + 8u,
                           "N12 zero-layout target with push");
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "direct_call_abi_hole_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "direct_call_abi_hole_probe: OK (%d checks; ABI stack holes, "
        "in-layout surplus push slots, layout-ordered host args, cleanup/ret "
        "imm, negative diagnostics)\n",
        g_checks);
    return 0;
}
