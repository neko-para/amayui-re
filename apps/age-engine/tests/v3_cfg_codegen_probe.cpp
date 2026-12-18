// Module 03 V3 CFG codegen probe (host-side source shape only; the real
// compare probe compiles/links/calls the generated source).
//
// Uses the real 0x401000 compare body as an embedded V3 closed-shape fixture,
// plus small hand-assembled V3 fixtures for CF-only flags and an undefined
// register read. Expected source-shape assertions are derived from the V3
// codegen contract (base-first host signature = base + three guest params,
// labels, two returns, local guest
// save/restore, mem helpers, flag liveness), not from old emulator/AOT
// behavior. No game/saves/corpus input is read here.
#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "codegen/abi_facts.h"
#include "codegen/classify.h"
#include "codegen/leaf_codegen.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionEntry;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::LeafCodegenResult;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

const std::array<u8, 118> kTargetBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x08, 0x56, 0x8B, 0x75,
    0x10, 0x57, 0x83, 0xFE, 0x04, 0x72, 0x14, 0x8B, 0x02, 0x3B, 0x01, 0x75,
    0x12, 0x83, 0xEE, 0x04, 0x83, 0xC1, 0x04, 0x83, 0xC2, 0x04, 0x83, 0xFE,
    0x04, 0x73, 0xEC, 0x85, 0xF6, 0x74, 0x45, 0x0F, 0xB6, 0x02, 0x0F, 0xB6,
    0x39, 0x2B, 0xC7, 0x75, 0x31, 0x83, 0xFE, 0x01, 0x76, 0x36, 0x0F, 0xB6,
    0x42, 0x01, 0x0F, 0xB6, 0x79, 0x01, 0x2B, 0xC7, 0x75, 0x20, 0x83, 0xFE,
    0x02, 0x76, 0x25, 0x0F, 0xB6, 0x42, 0x02, 0x0F, 0xB6, 0x79, 0x02, 0x2B,
    0xC7, 0x75, 0x0F, 0x83, 0xFE, 0x03, 0x76, 0x14, 0x0F, 0xB6, 0x42, 0x03,
    0x0F, 0xB6, 0x49, 0x03, 0x2B, 0xC1, 0xC1, 0xF8, 0x1F, 0x5F, 0x83, 0xC8,
    0x01, 0x5E, 0x5D, 0xC3, 0x5F, 0x33, 0xC0, 0x5E, 0x5D, 0xC3,
};

// CF-only flags fixture: jb consumes CF only, so f_zf must not be emitted.
const std::array<u8, 33> kCfOnlyBody = {
    0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x10,
    0x56, 0x57, 0x39, 0xC8, 0x72, 0x06, 0x31, 0xC0, 0x5F, 0x5E, 0x5D, 0xC3,
    0xB8, 0x01, 0x00, 0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3,
};

// Same V3 frame/3-arg/2-return/save-restore shape, but reads EBX before any
// write: facts succeed (entry_live_in=EBX) while the 3xI32 stack ABI must
// reject it / codegen must report an undefined register use.
const std::array<u8, 30> kLiveInBody = {
    0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x10,
    0x56, 0x57, 0x89, 0xD8, 0x85, 0xC0, 0x74, 0x04, 0x5F, 0x5E, 0x5D, 0xC3,
    0x31, 0xC0, 0x5F, 0x5E, 0x5D, 0xC3,
};

// SAR-ZF fixture: cmp eax,ecx; sar eax,31; jz zero; ...; two returns.
const std::array<u8, 36> kSarBody = {
    0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x10,
    0x56, 0x57, 0x39, 0xC8, 0xC1, 0xF8, 0x1F, 0x74, 0x09, 0xB8, 0x01, 0x00,
    0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3, 0x31, 0xC0, 0x5F, 0x5E, 0x5D, 0xC3,
};

template <std::size_t N>
std::span<const u8> span_of(const std::array<u8, N>& bytes) {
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

bool insert_fixture(FunctionTable* table, guest_ea ea, std::size_t length,
                    const GuestAbi& abi) {
    age::engine::ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = 1;
    root.owner = 1;
    root.rva = ea - 0x00400000u;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    const CodeRange range{ea, static_cast<guest_ea>(ea + length), 1,
                          RangeRole::NormalBody};
    return table->insert(root, abi, range, nullptr);
}

bool analyze_and_infer(std::span<const u8> bytes, guest_ea ea, AbiFacts* facts,
                       GuestAbi* abi) {
    Diagnostic diagnostic;
    if (!age::engine::codegen::analyze_v3_cfg_facts(bytes, ea, ea, facts,
                                                    &diagnostic)) {
        return false;
    }
    return age::engine::abi::infer_v3_cfg_abi_from_facts(*facts, ea, abi,
                                                         &diagnostic);
}

}  // namespace

int main() {
    Diagnostic diagnostic;
    FunctionTable table;
    AbiFacts target_facts;
    GuestAbi target_abi;
    CHECK(analyze_and_infer(span_of(kTargetBody), 0x00401000u, &target_facts,
                            &target_abi));
    CHECK(insert_fixture(&table, 0x00401000u, kTargetBody.size(), target_abi));
    const FunctionEntry* target_entry_ptr = table.find_by_ea(0x00401000u);
    CHECK(target_entry_ptr != nullptr);
    if (target_entry_ptr == nullptr) {
        return 1;
    }
    // FunctionTable::insert may reallocate its entries vector (later test
    // inserts below), so keep a copy of the target entry for later cases.
    const FunctionEntry target_entry = *target_entry_ptr;

    LeafCodegenResult result;
    diagnostic.code = "sentinel";
    CHECK(age::engine::codegen::generate_v3_cfg_function(
        target_entry, span_of(kTargetBody), 0x00401000u, &result,
        &diagnostic));
    CHECK(diagnostic.code == "sentinel");  // success leaves diagnostic intact
    CHECK(result.symbol ==
          "age::engine::generated::lift_fn_1_00401000");
    CHECK(result.declaration ==
          "u32 lift_fn_1_00401000(std::uint8_t* base, u32 a0, u32 a1, "
          "u32 a2);");
    CHECK(result.definition.find("L_00401000:") != std::string::npos);
    CHECK(result.definition.find("L_00401070:") != std::string::npos);
    CHECK(result.definition.find("saved_esi = r_esi;") != std::string::npos);
    CHECK(result.definition.find("saved_edi = r_edi;") != std::string::npos);
    CHECK(result.definition.find("r_edi = saved_edi;") != std::string::npos);
    CHECK(result.definition.find("r_esi = saved_esi;") != std::string::npos);
    CHECK(count_occurrences(result.definition, "saved_esi = r_esi;") == 1);
    CHECK(count_occurrences(result.definition, "saved_edi = r_edi;") == 1);
    // Both return paths restore EDI then ESI, with the matching saved slot
    // (no cross-wiring of the two guest callee-saved registers).
    CHECK(count_occurrences(result.definition, "r_edi = saved_edi;") == 2);
    CHECK(count_occurrences(result.definition, "r_esi = saved_esi;") == 2);
    CHECK(result.definition.find("r_esi = saved_edi;") == std::string::npos);
    CHECK(result.definition.find("r_edi = saved_esi;") == std::string::npos);
    CHECK(result.definition.find("age::engine::mem::rd32(") != std::string::npos);
    CHECK(result.definition.find("age::engine::mem::rd8(") != std::string::npos);
    // Base-first host ABI: base is the first host parameter and the body never
    // reads a global base; every memory helper call passes that base first.
    CHECK(result.definition.find(
              "u32 lift_fn_1_00401000(std::uint8_t* base, u32 a0, u32 "
              "a1, u32 a2) {") != std::string::npos);
    CHECK(result.definition.find("g_base") == std::string::npos);
    CHECK(result.definition.find("set_base") == std::string::npos);
    CHECK(result.definition.find("age::engine::mem::rd32(base, ") !=
          std::string::npos);
    CHECK(result.definition.find("age::engine::mem::rd8(base, ") !=
          std::string::npos);
    CHECK(result.definition.find("r_ecx = a1;") != std::string::npos);
    CHECK(result.definition.find("r_edx = a0;") != std::string::npos);
    CHECK(result.definition.find("r_esi = a2;") != std::string::npos);
    CHECK(result.definition.find("r_esp") == std::string::npos);
    CHECK(result.definition.find("r_ebp") == std::string::npos);
    CHECK(count_occurrences(result.definition, "return r_eax;") == 2);
    CHECK(result.definition.find("f_cf") != std::string::npos);
    CHECK(result.definition.find("f_zf") != std::string::npos);

    // Determinism.
    LeafCodegenResult again;
    CHECK(age::engine::codegen::generate_v3_cfg_function(
        target_entry, span_of(kTargetBody), 0x00401000u, &again, &diagnostic));
    CHECK(again.symbol == result.symbol);
    CHECK(again.declaration == result.declaration);
    CHECK(again.definition == result.definition);

    // CF-only fixture: only f_cf is materialized/declared.
    AbiFacts cf_facts;
    GuestAbi cf_abi;
    CHECK(analyze_and_infer(span_of(kCfOnlyBody), 0x00402000u, &cf_facts,
                            &cf_abi));
    CHECK(cf_facts.flags_read == age::engine::codegen::kFlagCf);
    CHECK(insert_fixture(&table, 0x00402000u, kCfOnlyBody.size(), cf_abi));
    const FunctionEntry* cf_entry = table.find_by_ea(0x00402000u);
    CHECK(cf_entry != nullptr);
    if (cf_entry != nullptr) {
        LeafCodegenResult cf_result;
        CHECK(age::engine::codegen::generate_v3_cfg_function(
            *cf_entry, span_of(kCfOnlyBody), 0x00402000u, &cf_result,
            &diagnostic));
        CHECK(cf_result.definition.find("f_cf") != std::string::npos);
        CHECK(cf_result.definition.find("f_zf") == std::string::npos);
        CHECK(count_occurrences(cf_result.definition, "return r_eax;") == 2);
    }

    // SAR-ZF fixture: the SAR must materialize ZF for the following jz (and
    // its own CF/ZF flags replace the preceding cmp's flags).
    {
        AbiFacts sar_facts;
        GuestAbi sar_abi;
        CHECK(analyze_and_infer(span_of(kSarBody), 0x00407000u, &sar_facts,
                                &sar_abi));
        CHECK(sar_facts.flags_read == age::engine::codegen::kFlagZf);
        CHECK(sar_facts.flags_written ==
              (age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf));
        CHECK(insert_fixture(&table, 0x00407000u, kSarBody.size(), sar_abi));
        const FunctionEntry* sar_entry = table.find_by_ea(0x00407000u);
        CHECK(sar_entry != nullptr);
        if (sar_entry != nullptr) {
            LeafCodegenResult sar_result;
            CHECK(age::engine::codegen::generate_v3_cfg_function(
                *sar_entry, span_of(kSarBody), 0x00407000u, &sar_result,
                &diagnostic));
            CHECK(sar_result.definition.find("f_zf") != std::string::npos);
            CHECK(count_occurrences(sar_result.definition,
                                    "return r_eax;") == 2);
        }
    }

    // ABI writes promise: a saved/restored ESI in writes is rejected by
    // codegen (writes must equal facts.exit_writes).
    {
        FunctionEntry bad_writes = target_entry;
        bad_writes.abi.writes.add(Reg::ESI);
        LeafCodegenResult out;
        out.symbol = "sentinel";
        Diagnostic d;
        CHECK(!age::engine::codegen::generate_v3_cfg_function(
            bad_writes, span_of(kTargetBody), 0x00401000u, &out, &d));
        CHECK(d.code == "gen.abi_missing");
        CHECK(d.form.has_value() && d.form.value() == "v3_abi_writes");
        CHECK(out.symbol == "sentinel");
    }

    // Undefined read-before-write (EBX) is a facts-level entry_live_in; the
    // 3xI32 stack ABI must not infer it and codegen must reject it.
    AbiFacts livein_facts;
    CHECK(age::engine::codegen::analyze_v3_cfg_facts(
        span_of(kLiveInBody), 0x00403000u, 0x00403000u, &livein_facts,
        &diagnostic));
    CHECK(livein_facts.entry_live_in.contains(
        age::engine::abi::Reg::EBX));
    CHECK(livein_facts.entry_live_in.mask() != 0);
    {
        GuestAbi livein_abi;
        Diagnostic d;
        CHECK(!age::engine::abi::infer_v3_cfg_abi_from_facts(
            livein_facts, 0x00403000u, &livein_abi, &d));
        CHECK(d.code == "gen.abi_missing");
        CHECK(d.form.has_value() && d.form.value() == "facts_entry_live_in");
    }
    // Multi-fault diagnostic order: each normal return is checked tail_jump
    // first then ret_imm, so the earlier non-zero ret_imm (return 0) wins over
    // the later tail_jump (return 1), matching the old per-return loop.
    {
        AbiFacts order_facts = target_facts;
        CHECK(order_facts.normal_returns.size() == 2);
        if (order_facts.normal_returns.size() == 2) {
            order_facts.normal_returns[0].ret_imm_bytes = 4;
            order_facts.normal_returns[1].tail_jump = true;
            GuestAbi order_abi;
            Diagnostic d;
            CHECK(!age::engine::abi::infer_v3_cfg_abi_from_facts(
                order_facts, 0x00401000u, &order_abi, &d));
            CHECK(d.code == "gen.abi_missing");
            CHECK(d.form.has_value() &&
                  d.form.value() == "facts_ret_imm_bytes");
        }
    }
    CHECK(insert_fixture(&table, 0x00403000u, kLiveInBody.size(), target_abi));
    const FunctionEntry* livein_entry = table.find_by_ea(0x00403000u);
    CHECK(livein_entry != nullptr);
    if (livein_entry != nullptr) {
        LeafCodegenResult livein_result;
        livein_result.symbol = "sentinel";
        Diagnostic d;
        CHECK(!age::engine::codegen::generate_v3_cfg_function(
            *livein_entry, span_of(kLiveInBody), 0x00403000u, &livein_result,
            &d));
        CHECK(d.code == "gen.undef_value_use");
        CHECK(livein_result.symbol == "sentinel");  // no partial output
    }

    // ABI negative: wrong parameter count -> gen.abi_missing, no partial out.
    {
        FunctionEntry bad_abi = target_entry;
        bad_abi.abi.params_count = 2;
        LeafCodegenResult out;
        out.symbol = "sentinel";
        Diagnostic d;
        CHECK(!age::engine::codegen::generate_v3_cfg_function(
            bad_abi, span_of(kTargetBody), 0x00401000u, &out, &d));
        CHECK(d.code == "gen.abi_missing");
        CHECK(out.symbol == "sentinel");
    }

    // Codegen negatives through the closed facts/ABI path.
    auto check_codegen_failure = [&](guest_ea ea, std::span<const u8> bytes,
                                     const char* expected_code) {
        if (!insert_fixture(&table, ea, bytes.size(), target_abi)) {
            std::fprintf(stderr, "FAIL insert fixture at 0x%x\n",
                         static_cast<unsigned>(ea));
            ++g_failures;
            return;
        }
        const FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        LeafCodegenResult out;
        out.symbol = "sentinel";
        Diagnostic d;
        CHECK(!age::engine::codegen::generate_v3_cfg_function(
            *entry, bytes, ea, &out, &d));
        CHECK(d.code == expected_code);
        CHECK(out.symbol == "sentinel");
    };

    {
        const std::array<u8, 5> no_frame = {0x8B, 0x45, 0x08, 0x5D, 0xC3};
        check_codegen_failure(0x00404000u, span_of(no_frame),
                              age::engine::codegen::kDiagCodeFormUnsupported);
    }
    {
        std::array<u8, 118> bad_jcc = kTargetBody;
        bad_jcc[0x11] = 0x7C;  // jl: unsupported condition.
        check_codegen_failure(0x00405000u, span_of(bad_jcc),
                              age::engine::codegen::kDiagCodeFormUnsupported);
    }
    {
        const std::array<u8, 8> memory_write = {
            0x55, 0x8B, 0xEC, 0x89, 0x45, 0x08, 0x5D, 0xC3};
        check_codegen_failure(0x00406000u, span_of(memory_write),
                              age::engine::codegen::kDiagCodeFormUnsupported);
    }
    {
        // Range/code_base mismatch is rejected before generation.
        LeafCodegenResult out;
        out.symbol = "sentinel";
        Diagnostic d;
        CHECK(!age::engine::codegen::generate_v3_cfg_function(
            target_entry, span_of(kTargetBody), 0x00401001u, &out, &d));
        CHECK(d.code == "gen.layout_mismatch");
        CHECK(out.symbol == "sentinel");
    }

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v3_cfg_codegen_probe: OK (V3 CFG codegen: base-first host signature "
        "(base + 3 guest params), labels, two "
        "returns, local ESI/EDI save/restore, rd32/rd8 helpers, CF/ZF flag "
        "liveness, deterministic output, negative cases and no partial "
        "results)\n");
    return 0;
}
