// Module 03 multi-normal-range probe: synthetic 2/3-range fixtures where gap
// bytes (handler ret / junk) are never decoded, classified, emitted or counted
// as normal returns, plus range-contract and gap/branch negatives.
//
// Synthetic byte fixtures only. Expected values come from the x86 encodings and
// the 03 design for multi-range NormalBody CFG/analysis/codegen. No AGE asset,
// old emulator, AOT or .lst is used as an oracle.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "codegen/cfg.h"
#include "codegen/direct_call_codegen.h"
#include "codegen/leaf_codegen.h"
#include "codegen/validator.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::codegen::Cfg;
using age::engine::codegen::CfgInsn;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::LeafCodegenResult;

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

GuestAbi make_abi() {
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = 0;
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = RegSet::of(Reg::EAX);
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

// Copy a table entry and substitute the range list under test.
bool setup_entry(FunctionTable& table, const std::vector<u8>& code,
                 guest_ea ea, const std::vector<CodeRange>& ranges,
                 FunctionEntry* out) {
    if (!insert_entry(table, ea, code.size(), make_abi())) {
        return false;
    }
    const FunctionEntry* base = table.find_by_ea(ea);
    if (base == nullptr) {
        return false;
    }
    *out = *base;
    out->ranges = ranges;
    return true;
}

CodeRange normal_range(guest_ea begin, guest_ea end) {
    return CodeRange{begin, end, 1, RangeRole::NormalBody};
}

std::span<const u8> bytes_span(const std::vector<u8>& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

std::span<const CodeRange> ranges_span(const std::vector<CodeRange>& ranges) {
    return std::span<const CodeRange>(ranges.data(), ranges.size());
}

std::string hex8(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08x", static_cast<unsigned>(ea));
    return buffer;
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

bool ea_in_ranges(guest_ea ea, const std::vector<CodeRange>& ranges) {
    for (const CodeRange& range : ranges) {
        if (range.begin <= ea && ea < range.end) {
            return true;
        }
    }
    return false;
}

void check_insns_in_ranges(const std::vector<CfgInsn>& insns,
                           const std::vector<CodeRange>& ranges,
                           const char* label) {
    for (const CfgInsn& entry : insns) {
        ++g_checks;
        if (!ea_in_ranges(entry.insn.ea, ranges)) {
            std::fprintf(stderr,
                         "FAIL %s: instruction 0x%08x is outside every "
                         "NormalBody range\n",
                         label, static_cast<unsigned>(entry.insn.ea));
            ++g_failures;
        }
    }
}

void check_gap_absent_from_cfg(const Cfg& cfg,
                               const std::vector<guest_ea>& gaps,
                               const char* label) {
    for (guest_ea gap : gaps) {
        bool found = false;
        for (const CfgInsn& entry : cfg.insns) {
            if (entry.insn.ea == gap) {
                found = true;
                break;
            }
        }
        ++g_checks;
        if (found) {
            std::fprintf(stderr, "FAIL %s: gap EA 0x%08x appears in cfg.insns\n",
                         label, static_cast<unsigned>(gap));
            ++g_failures;
        }
    }
}

void check_gap_absent_from_text(const std::string& text,
                                const std::vector<guest_ea>& gaps,
                                const char* label) {
    for (guest_ea gap : gaps) {
        const std::string needle = hex8(gap);
        ++g_checks;
        if (text.find(needle) != std::string::npos) {
            std::fprintf(stderr,
                         "FAIL %s: gap EA text %s appears in generated output\n",
                         label, needle.c_str());
            ++g_failures;
        }
    }
}

void expect_generate_failure(const FunctionEntry& entry,
                             const std::vector<u8>& code, guest_ea code_base,
                             const FunctionTable& table,
                             const char* expected_code,
                             const char* expected_form,
                             std::optional<guest_ea> expected_insn_ea,
                             const char* expected_phase, const char* label) {
    LeafCodegenResult out;
    out.symbol = "SENTINEL_SYMBOL";
    out.declaration = "SENTINEL_DECL";
    out.definition = "SENTINEL_DEF";
    Diagnostic diagnostic;
    const bool ok = age::engine::codegen::generate_direct_call_function(
        entry, bytes_span(code), code_base, table, &out, &diagnostic);
    ++g_checks;
    if (ok) {
        std::fprintf(stderr, "FAIL %s: generation succeeded; expected %s/%s\n",
                     label, expected_code, expected_form);
        ++g_failures;
        return;
    }
    ++g_checks;
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr, "FAIL %s: code=%s expected=%s (reason=%s)\n", label,
                     diagnostic.code.c_str(), expected_code,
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
    if (diagnostic.insn_ea != expected_insn_ea) {
        std::fprintf(stderr, "FAIL %s: insn_ea mismatch\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.phase != expected_phase) {
        std::fprintf(stderr, "FAIL %s: phase=%s expected=%s\n", label,
                     diagnostic.phase.c_str(), expected_phase);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.schema_version != 1 || diagnostic.severity != "error" ||
        !diagnostic.fn_ea.has_value() || *diagnostic.fn_ea != entry.ea) {
        std::fprintf(stderr, "FAIL %s: schema/severity/fn_ea mismatch\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (out.symbol != "SENTINEL_SYMBOL" || out.declaration != "SENTINEL_DECL" ||
        out.definition != "SENTINEL_DEF") {
        std::fprintf(stderr, "FAIL %s: *out was modified on failure\n", label);
        ++g_failures;
    }
}

void expect_analyze_failure(guest_ea function_ea, const std::vector<u8>& code,
                            const std::vector<CodeRange>& ranges,
                            const char* expected_code,
                            const char* expected_form,
                            std::optional<guest_ea> expected_insn_ea,
                            const char* label) {
    FunctionAnalysis out;
    out.cfg.entry_block = 0x12345678u;
    out.facts.flags_read = 0x5A5A5A5Au;
    out.insns.resize(1);
    Diagnostic diagnostic;
    const bool ok = age::engine::codegen::analyze_function(
        bytes_span(code), function_ea, ranges_span(ranges), &out, &diagnostic);
    ++g_checks;
    if (ok) {
        std::fprintf(stderr, "FAIL %s: analysis succeeded; expected %s/%s\n",
                     label, expected_code, expected_form);
        ++g_failures;
        return;
    }
    ++g_checks;
    if (diagnostic.code != expected_code) {
        std::fprintf(stderr, "FAIL %s: code=%s expected=%s (reason=%s)\n", label,
                     diagnostic.code.c_str(), expected_code,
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
    if (diagnostic.insn_ea != expected_insn_ea) {
        std::fprintf(stderr, "FAIL %s: insn_ea mismatch\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (diagnostic.phase != "analyze" || diagnostic.schema_version != 1 ||
        diagnostic.severity != "error" ||
        !diagnostic.fn_ea.has_value() || *diagnostic.fn_ea != function_ea) {
        std::fprintf(stderr, "FAIL %s: phase/schema/severity/fn_ea mismatch\n",
                     label);
        ++g_failures;
    }
    ++g_checks;
    if (out.cfg.entry_block != 0x12345678u ||
        out.facts.flags_read != 0x5A5A5A5Au || out.insns.size() != 1) {
        std::fprintf(stderr, "FAIL %s: *out was modified on failure\n", label);
        ++g_failures;
    }
}

void expect_positive_analysis(const std::vector<u8>& code, guest_ea ea,
                              const std::vector<CodeRange>& ranges,
                              const std::vector<guest_ea>& gaps,
                              guest_ea expected_ret_ea,
                              const char* label) {
    FunctionAnalysis analysis;
    Diagnostic diagnostic;
    diagnostic.code = "UNTOUCHED";
    const bool ok = age::engine::codegen::analyze_function(
        bytes_span(code), ea, ranges_span(ranges), &analysis, &diagnostic);
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL %s: analyze_function failed: code=%s "
                             "form=%s reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "<none>",
                     diagnostic.reason.c_str());
        ++g_failures;
        return;
    }
    ++g_checks;
    if (diagnostic.code != "UNTOUCHED") {
        std::fprintf(stderr, "FAIL %s: diagnostic modified on success\n", label);
        ++g_failures;
    }
    check_insns_in_ranges(analysis.cfg.insns, ranges, label);
    check_gap_absent_from_cfg(analysis.cfg, gaps, label);
    ++g_checks;
    if (analysis.facts.normal_returns.size() != 1) {
        std::fprintf(stderr,
                     "FAIL %s: normal_returns size=%zu expected=1\n", label,
                     analysis.facts.normal_returns.size());
        ++g_failures;
    } else {
        ++g_checks;
        if (analysis.facts.normal_returns[0].ea != expected_ret_ea) {
            std::fprintf(stderr,
                         "FAIL %s: normal return EA=0x%08x expected=0x%08x\n",
                         label,
                         static_cast<unsigned>(
                             analysis.facts.normal_returns[0].ea),
                         static_cast<unsigned>(expected_ret_ea));
            ++g_failures;
        }
        ++g_checks;
        for (guest_ea gap : gaps) {
            if (analysis.facts.normal_returns[0].ea == gap) {
                std::fprintf(stderr,
                             "FAIL %s: normal return came from gap EA 0x%08x\n",
                             label, static_cast<unsigned>(gap));
                ++g_failures;
            }
        }
        ++g_checks;
        if (analysis.facts.normal_returns[0].ret_imm_bytes != 0) {
            std::fprintf(stderr, "FAIL %s: ret_imm_bytes != 0\n", label);
            ++g_failures;
        }
    }
}

void expect_positive_generation(const FunctionEntry& entry,
                                const std::vector<u8>& code, guest_ea code_base,
                                const FunctionTable& table,
                                const std::vector<guest_ea>& gaps,
                                const char* expected_symbol,
                                const char* label) {
    LeafCodegenResult out;
    Diagnostic diagnostic;
    diagnostic.code = "UNTOUCHED";
    const bool ok = age::engine::codegen::generate_direct_call_function(
        entry, bytes_span(code), code_base, table, &out, &diagnostic);
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL %s: generation failed: code=%s form=%s "
                             "reason=%s\n",
                     label, diagnostic.code.c_str(),
                     diagnostic.form.has_value() ? diagnostic.form->c_str()
                                                 : "<none>",
                     diagnostic.reason.c_str());
        ++g_failures;
        return;
    }
    ++g_checks;
    if (diagnostic.code != "UNTOUCHED") {
        std::fprintf(stderr, "FAIL %s: diagnostic modified on success\n", label);
        ++g_failures;
    }
    ++g_checks;
    if (out.symbol != expected_symbol) {
        std::fprintf(stderr, "FAIL %s: symbol=%s expected=%s\n", label,
                     out.symbol.c_str(), expected_symbol);
        ++g_failures;
    }
    ++g_checks;
    if (count_occurrences(out.definition, "return r_eax;") != 1) {
        std::fprintf(stderr, "FAIL %s: expected exactly one return r_eax;\n",
                     label);
        ++g_failures;
    }
    ++g_checks;
    if (out.definition.find("r_esp") != std::string::npos ||
        out.definition.find("r_ebp") != std::string::npos) {
        std::fprintf(stderr, "FAIL %s: generated guest frame state found\n",
                     label);
        ++g_failures;
    }
    check_gap_absent_from_text(out.definition, gaps, label);
}

}  // namespace

int main() {
    const std::vector<u8> p1_code = {
        0x55, 0x8B, 0xEC,              // push ebp; mov ebp,esp
        0xB8, 0x2A, 0x00, 0x00, 0x00,  // mov eax,0x2a
        0xE9, 0x02, 0x00, 0x00, 0x00,  // jmp 0x7000100F (over the gap)
        0xC3, 0x0F,                    // gap: handler ret + junk prefix
        0x5D, 0xC3};                   // pop ebp; ret
    const std::vector<CodeRange> p1_ranges = {
        normal_range(0x70001000u, 0x7000100Du),
        normal_range(0x7000100Fu, 0x70001011u)};
    const std::vector<guest_ea> p1_gaps = {0x7000100Du, 0x7000100Eu};

    // --- P1: 2 ranges, gap ret/junk, jmp across gap, unique normal ret -----
    {
        FunctionTable table;
        FunctionEntry entry;
        const bool setup = setup_entry(table, p1_code, 0x70001000u, p1_ranges,
                                       &entry);
        CHECK(setup);
        std::string reason;
        CHECK(age::engine::codegen::validate_normal_ranges(
            bytes_span(p1_code), 0x70001000u, ranges_span(p1_ranges), &reason));
        if (setup) {
            expect_positive_generation(entry, p1_code, 0x70001000u, table,
                                       p1_gaps,
                                       "age::engine::generated::lift_fn_1_"
                                       "70001000",
                                       "P1 generate");
        }
        expect_positive_analysis(p1_code, 0x70001000u, p1_ranges, p1_gaps,
                                 0x70001010u, "P1 analyze");
    }

    // --- P2: 3 ranges, two gaps, chained jmp to the final ret --------------
    {
        const std::vector<u8> code = {
            0x55, 0x8B, 0xEC,              // push ebp; mov ebp,esp
            0xB8, 0x2A, 0x00, 0x00, 0x00,  // mov eax,0x2a (R1 ends at 0x0D)
            0xE9, 0x02, 0x00, 0x00, 0x00,  // jmp R2 start 0x7000200F
            0xC3, 0x0F,                    // gap1 [0x0D,0x0F)
            0xE9, 0x02, 0x00, 0x00, 0x00,  // R2 jmp R3 start 0x70002016
            0xCC, 0xC3,                    // gap2 [0x14,0x16)
            0x5D, 0xC3};                   // R3 pop ebp; ret at 0x70002017
        const std::vector<CodeRange> ranges = {
            normal_range(0x70002000u, 0x7000200Du),
            normal_range(0x7000200Fu, 0x70002014u),
            normal_range(0x70002016u, 0x70002018u)};
        const std::vector<guest_ea> gaps = {0x7000200Du, 0x7000200Eu,
                                           0x70002014u, 0x70002015u};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70002000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_positive_generation(entry, code, 0x70002000u, table, gaps,
                                       "age::engine::generated::lift_fn_1_"
                                       "70002000",
                                       "P2 generate");
        }
        expect_positive_analysis(code, 0x70002000u, ranges, gaps, 0x70002017u,
                                 "P2 analyze");
    }

    // --- Legacy single-range 4-arg analyze_function still works ------------
    {
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0xB8, 0x2A,
                                      0x00, 0x00, 0x00, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        Diagnostic diagnostic;
        diagnostic.code = "UNTOUCHED";
        const bool ok = age::engine::codegen::analyze_function(
            bytes_span(code), 0x70003000u, &analysis, &diagnostic);
        ++g_checks;
        if (!ok) {
            std::fprintf(stderr, "FAIL legacy analyze: code=%s reason=%s\n",
                         diagnostic.code.c_str(), diagnostic.reason.c_str());
            ++g_failures;
        } else {
            CHECK(diagnostic.code == "UNTOUCHED");
            CHECK(analysis.facts.normal_returns.size() == 1);
            if (analysis.facts.normal_returns.size() == 1) {
                CHECK(analysis.facts.normal_returns[0].ea == 0x70003009u);
            }
        }
    }

    // --- N1: straight-line fallthrough from R1 into the gap -----------------
    {
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0xB8, 0x2A, 0x00,
                                      0x00, 0x00, 0x90, 0xC3, 0x5D, 0xC3};
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x70001009u),
            normal_range(0x7000100Au, 0x7000100Cu)};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.form_unsupported", "gen_terminator",
                                    0x70001008u, "analyze", "N1 generate");
        }
        expect_analyze_failure(0x70001000u, code, ranges,
                               "gen.form_unsupported", "gen_terminator",
                               0x70001008u, "N1 analyze");
    }

    // --- N2: branch target inside the hull but in a gap ---------------------
    {
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0xE9, 0x00,
                                      0x00, 0x00, 0x00, 0xC3, 0x5D, 0xC3};
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x70001008u),
            normal_range(0x70001009u, 0x7000100Bu)};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.form_unsupported", "gen_branch_target",
                                    0x70001003u, "analyze", "N2 generate");
        }
        expect_analyze_failure(0x70001000u, code, ranges,
                               "gen.form_unsupported", "gen_branch_target",
                               0x70001003u, "N2 analyze");
    }

    // --- N3: jcc at the end of a range whose fallthrough enters the gap -----
    {
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x74,
                                      0xFE, 0xC3, 0x5D, 0xC3};
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x70001005u),
            normal_range(0x70001006u, 0x70001008u)};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.form_unsupported",
                                    "gen_branch_fallthrough", 0x70001003u,
                                    "analyze", "N3 generate");
        }
        expect_analyze_failure(0x70001000u, code, ranges,
                               "gen.form_unsupported",
                               "gen_branch_fallthrough", 0x70001003u,
                               "N3 analyze");
    }

    // --- N4: the second range has no incoming edge (unreachable) ------------
    {
        const std::vector<u8> code = {0x55, 0x8B, 0xEC, 0x5D,
                                      0xC3, 0xC3, 0x5D, 0xC3};
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x70001005u),
            normal_range(0x70001006u, 0x70001008u)};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.form_unsupported", "gen_unreachable",
                                    0x70001006u, "analyze", "N4 generate");
        }
        expect_analyze_failure(0x70001000u, code, ranges,
                               "gen.form_unsupported", "gen_unreachable",
                               0x70001006u, "N4 analyze");
    }

    // --- N5: gap folded into a single NormalBody range (handler ret becomes
    // an unreachable block; proves the gap cannot be treated as normal code) --
    {
        const std::vector<u8> code = {
            0x55, 0x8B, 0xEC, 0xB8, 0x2A, 0x00, 0x00,
            0x00, 0xE9, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0x5D, 0xC3};
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x70001010u)};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.form_unsupported", "gen_unreachable",
                                    0x7000100Du, "analyze", "N5 generate");
        }
        expect_analyze_failure(0x70001000u, code, ranges,
                               "gen.form_unsupported", "gen_unreachable",
                               0x7000100Du, "N5 analyze");
        // Old 4-arg single-range behavior is unchanged.
        FunctionAnalysis legacy;
        Diagnostic legacy_diagnostic;
        const bool legacy_ok = age::engine::codegen::analyze_function(
            bytes_span(code), 0x70001000u, &legacy, &legacy_diagnostic);
        ++g_checks;
        if (legacy_ok) {
            std::fprintf(stderr, "FAIL N5 legacy: analysis succeeded\n");
            ++g_failures;
        } else {
            CHECK(legacy_diagnostic.code == "gen.form_unsupported");
            CHECK(legacy_diagnostic.form.has_value() &&
                  *legacy_diagnostic.form == "gen_unreachable");
            CHECK(legacy_diagnostic.insn_ea.has_value() &&
                  *legacy_diagnostic.insn_ea == 0x7000100Du);
        }
    }

    // --- N6a-e: range contract failures (generator emit / analyze) ----------
    const auto expect_range_failure = [&](const std::vector<u8>& code,
                                          const std::vector<CodeRange>& ranges,
                                          const char* label) {
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.layout_mismatch", "function_range",
                                    std::nullopt, "emit", label);
        }
        expect_analyze_failure(0x70001000u, code, ranges,
                               "gen.layout_mismatch", "gen_function_range",
                               std::nullopt, label);
    };
    {
        const std::vector<CodeRange> empty;
        expect_range_failure(p1_code, empty, "N6a empty ranges");
    }
    {
        std::vector<CodeRange> ranges = p1_ranges;
        ranges[0].begin = 0x70001001u;
        expect_range_failure(p1_code, ranges, "N6b first.begin != entry.ea");
    }
    {
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x7000100Du),
            normal_range(0x7000100Au, 0x70001011u)};
        expect_range_failure(p1_code, ranges, "N6c overlapping ranges");
    }
    {
        std::vector<u8> code = p1_code;
        code.push_back(0x90);
        expect_range_failure(code, p1_ranges,
                             "N6d last.end short of code hull");
    }
    {
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x7000100Du),
            normal_range(0x7000100Du, 0x7000100Du),
            normal_range(0x7000100Fu, 0x70001011u)};
        expect_range_failure(p1_code, ranges, "N6e zero-length range");
    }

    // --- N7: branch target inside a range but not on an instruction boundary -
    {
        std::vector<u8> code = p1_code;
        code[9] = 0xF5u;  // rel32 = -0x0B: 0x0D - 0x0B = 0x02
        code[10] = 0xFFu;
        code[11] = 0xFFu;
        code[12] = 0xFFu;
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, p1_ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.form_unsupported", "gen_branch_target",
                                    0x70001008u, "analyze", "N7 generate");
        }
        expect_analyze_failure(0x70001000u, code, p1_ranges,
                               "gen.form_unsupported", "gen_branch_target",
                               0x70001008u, "N7 analyze");
    }

    // --- N8: instruction truncated at a range end ---------------------------
    {
        const std::vector<u8> code = {0x55, 0x8B, 0xEC,
                                      0xB8, 0x2A, 0x00};
        const std::vector<CodeRange> ranges = {
            normal_range(0x70001000u, 0x70001006u)};
        FunctionTable table;
        FunctionEntry entry;
        const bool setup =
            setup_entry(table, code, 0x70001000u, ranges, &entry);
        CHECK(setup);
        if (setup) {
            expect_generate_failure(entry, code, 0x70001000u, table,
                                    "gen.decode_error",
                                    "decode_error:truncated", 0x70001003u,
                                    "analyze", "N8 generate");
        }
        expect_analyze_failure(0x70001000u, code, ranges, "gen.decode_error",
                               "decode_error:truncated", 0x70001003u,
                               "N8 analyze");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "multi_range_probe: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf(
        "multi_range_probe: OK (%d checks; 2/3-range gap exclusion, range "
        "contract, gap/branch negatives)\n",
        g_checks);
    return 0;
}
