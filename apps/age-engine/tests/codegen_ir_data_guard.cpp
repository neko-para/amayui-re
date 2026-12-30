// Synthetic unit test guard for codegen_ir_data.{h,cpp} (no corpus asset).
// Covers TSV round-trips, merge precedence, snapshot sorting/lookup, and
// malformed TSV rejection.

#include "codegen/emit/codegen_ir_data.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using age::engine::abi::CleanupOwner;
using age::engine::abi::ReturnKind;
using age::engine::codegen::emit::CodegenSnapshot;
using age::engine::codegen::emit::DataflowFactRecord;
using age::engine::codegen::emit::FunctionAbiRecord;
using age::engine::codegen::emit::IndirectCallAbiRecord;
using age::engine::codegen::emit::RecordSource;
using age::engine::codegen::emit::RegArgMask;
using age::engine::codegen::emit::VTableSlotRecord;
using age::engine::codegen::emit::merge_function_abis;
using age::engine::codegen::emit::merge_indirect_abis;
using age::engine::codegen::emit::merge_vtable_slots;
using age::engine::codegen::emit::parse_dataflow_facts_tsv;
using age::engine::codegen::emit::parse_function_abis_tsv;
using age::engine::codegen::emit::parse_indirect_abis_tsv;
using age::engine::codegen::emit::parse_vtable_slots_tsv;
using age::engine::codegen::emit::serialize_dataflow_facts_tsv;
using age::engine::codegen::emit::serialize_function_abis_tsv;
using age::engine::codegen::emit::serialize_indirect_abis_tsv;
using age::engine::codegen::emit::serialize_vtable_slots_tsv;

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void test_function_abi_round_trip() {
    const std::vector<FunctionAbiRecord> input = {
        FunctionAbiRecord{
            .entry_ea = 0x00401000u,
            .symbol = "fn_00401000",
            .generated = true,
            .reg_args = RegArgMask::Ecx | RegArgMask::Edx,
            .stack_args = 2,
            .return_kind = ReturnKind::U32,
            .cleanup = CleanupOwner::Callee,
            .noreturn = false,
            .source = RecordSource::Auto,
            .note = "thiscall sample",
        },
        FunctionAbiRecord{
            .entry_ea = 0x00402000u,
            .symbol = "fn_00402000",
            .generated = false,
            .reg_args = RegArgMask::None,
            .stack_args = 0,
            .return_kind = ReturnKind::Void,
            .cleanup = CleanupOwner::Caller,
            .noreturn = true,
            .source = RecordSource::Override,
            .note = "noreturn override",
        },
    };

    const std::string tsv = serialize_function_abis_tsv(input);
    std::vector<FunctionAbiRecord> parsed;
    std::string error;
    check(parse_function_abis_tsv(tsv, parsed, error), "parse_function_abis_tsv succeeds");
    check(error.empty(), "parse_function_abis_tsv leaves error empty");
    check(parsed.size() == input.size(), "function_abis round-trip count matches");
    if (parsed.size() != input.size()) {
        return;
    }

    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto& a = input[i];
        const auto& b = parsed[i];
        check(a.entry_ea == b.entry_ea, "FunctionAbiRecord.entry_ea matches");
        check(a.symbol == b.symbol, "FunctionAbiRecord.symbol matches");
        check(a.generated == b.generated, "FunctionAbiRecord.generated matches");
        check(a.reg_args == b.reg_args, "FunctionAbiRecord.reg_args matches");
        check(a.stack_args == b.stack_args, "FunctionAbiRecord.stack_args matches");
        check(a.return_kind == b.return_kind, "FunctionAbiRecord.return_kind matches");
        check(a.cleanup == b.cleanup, "FunctionAbiRecord.cleanup matches");
        check(a.noreturn == b.noreturn, "FunctionAbiRecord.noreturn matches");
        check(a.source == b.source, "FunctionAbiRecord.source matches");
        check(a.note == b.note, "FunctionAbiRecord.note matches");
    }
}

void test_indirect_abi_round_trip() {
    const std::vector<IndirectCallAbiRecord> input = {
        IndirectCallAbiRecord{
            .call_ea = 0x00410010u,
            .target_kind = "reg",
            .target_ea = 0x00420000u,
            .candidates = {0x00420000u, 0x00420100u, 0x00420200u},
            .reg_args = RegArgMask::Eax | RegArgMask::Esi,
            .stack_args = 1,
            .return_kind = ReturnKind::U64,
            .cleanup = CleanupOwner::Caller,
            .source = RecordSource::Derived,
            .note = "multi candidate",
        },
        IndirectCallAbiRecord{
            .call_ea = 0x00410050u,
            .target_kind = "unknown",
            .target_ea = 0u,
            .candidates = {},
            .reg_args = RegArgMask::None,
            .stack_args = 0,
            .return_kind = ReturnKind::Unknown,
            .cleanup = CleanupOwner::Unknown,
            .source = RecordSource::Conflict,
            .note = "empty candidates",
        },
    };

    const std::string tsv = serialize_indirect_abis_tsv(input);
    check(tsv.find("\t-\t") != std::string::npos, "empty candidate list serializes as '-'");

    std::vector<IndirectCallAbiRecord> parsed;
    std::string error;
    check(parse_indirect_abis_tsv(tsv, parsed, error), "parse_indirect_abis_tsv succeeds");
    check(error.empty(), "parse_indirect_abis_tsv leaves error empty");
    check(parsed.size() == input.size(), "indirect_abis round-trip count matches");
    if (parsed.size() != input.size()) {
        return;
    }

    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto& a = input[i];
        const auto& b = parsed[i];
        check(a.call_ea == b.call_ea, "IndirectCallAbiRecord.call_ea matches");
        check(a.target_kind == b.target_kind, "IndirectCallAbiRecord.target_kind matches");
        check(a.target_ea == b.target_ea, "IndirectCallAbiRecord.target_ea matches");
        check(a.candidates == b.candidates, "IndirectCallAbiRecord.candidates matches");
        check(a.reg_args == b.reg_args, "IndirectCallAbiRecord.reg_args matches");
        check(a.stack_args == b.stack_args, "IndirectCallAbiRecord.stack_args matches");
        check(a.return_kind == b.return_kind, "IndirectCallAbiRecord.return_kind matches");
        check(a.cleanup == b.cleanup, "IndirectCallAbiRecord.cleanup matches");
        check(a.source == b.source, "IndirectCallAbiRecord.source matches");
        check(a.note == b.note, "IndirectCallAbiRecord.note matches");
    }
}

void test_vtable_slot_round_trip() {
    const std::vector<VTableSlotRecord> input = {
        VTableSlotRecord{
            .vtable_ea = 0x00501000u,
            .slot_off = 0x08u,
            .target_ea = 0x00431234u,
            .this_adjust = -12,
            .verified_by_ctor = true,
            .source = RecordSource::Override,
            .note = "negative adjust",
        },
        VTableSlotRecord{
            .vtable_ea = 0x00501000u,
            .slot_off = 0x10u,
            .target_ea = 0x00435678u,
            .this_adjust = 0,
            .verified_by_ctor = false,
            .source = RecordSource::Auto,
            .note = "unverified slot",
        },
    };

    const std::string tsv = serialize_vtable_slots_tsv(input);
    std::vector<VTableSlotRecord> parsed;
    std::string error;
    check(parse_vtable_slots_tsv(tsv, parsed, error), "parse_vtable_slots_tsv succeeds");
    check(error.empty(), "parse_vtable_slots_tsv leaves error empty");
    check(parsed.size() == input.size(), "vtable_slots round-trip count matches");
    if (parsed.size() != input.size()) {
        return;
    }

    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto& a = input[i];
        const auto& b = parsed[i];
        check(a.vtable_ea == b.vtable_ea, "VTableSlotRecord.vtable_ea matches");
        check(a.slot_off == b.slot_off, "VTableSlotRecord.slot_off matches");
        check(a.target_ea == b.target_ea, "VTableSlotRecord.target_ea matches");
        check(a.this_adjust == b.this_adjust, "VTableSlotRecord.this_adjust matches");
        check(a.verified_by_ctor == b.verified_by_ctor, "VTableSlotRecord.verified_by_ctor matches");
        check(a.source == b.source, "VTableSlotRecord.source matches");
        check(a.note == b.note, "VTableSlotRecord.note matches");
    }
}

void test_dataflow_fact_round_trip() {
    const std::vector<DataflowFactRecord> input = {
        DataflowFactRecord{
            .site_ea = 0x00440000u,
            .location = "ecx",
            .vtable_ea = 0x00501000u,
            .candidates = {0x00450000u, 0x00450100u},
            .source = RecordSource::Derived,
            .note = "param vptr",
        },
        DataflowFactRecord{
            .site_ea = 0x00440020u,
            .location = "stack:+0x04",
            .vtable_ea = 0u,
            .candidates = {},
            .source = RecordSource::Auto,
            .note = "empty candidates",
        },
    };

    const std::string tsv = serialize_dataflow_facts_tsv(input);
    std::vector<DataflowFactRecord> parsed;
    std::string error;
    check(parse_dataflow_facts_tsv(tsv, parsed, error), "parse_dataflow_facts_tsv succeeds");
    check(error.empty(), "parse_dataflow_facts_tsv leaves error empty");
    check(parsed.size() == input.size(), "dataflow_facts round-trip count matches");
    if (parsed.size() != input.size()) {
        return;
    }

    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto& a = input[i];
        const auto& b = parsed[i];
        check(a.site_ea == b.site_ea, "DataflowFactRecord.site_ea matches");
        check(a.location == b.location, "DataflowFactRecord.location matches");
        check(a.vtable_ea == b.vtable_ea, "DataflowFactRecord.vtable_ea matches");
        check(a.candidates == b.candidates, "DataflowFactRecord.candidates matches");
        check(a.source == b.source, "DataflowFactRecord.source matches");
        check(a.note == b.note, "DataflowFactRecord.note matches");
    }
}

void test_merge_precedence_and_sorting() {
    // merge_function_abis
    const std::vector<FunctionAbiRecord> fn_auto = {
        FunctionAbiRecord{.entry_ea = 0x00403000u, .symbol = "auto_3000", .source = RecordSource::Auto},
        FunctionAbiRecord{.entry_ea = 0x00401000u, .symbol = "auto_1000", .source = RecordSource::Auto},
    };
    const std::vector<FunctionAbiRecord> fn_ovr = {
        FunctionAbiRecord{.entry_ea = 0x00401000u, .symbol = "ovr_1000", .source = RecordSource::Auto},
        FunctionAbiRecord{.entry_ea = 0x00402000u, .symbol = "ovr_2000", .source = RecordSource::Derived},
    };
    const auto fn_merged = merge_function_abis(fn_auto, fn_ovr);
    check(fn_merged.size() == 3, "merge_function_abis size == 3");
    if (fn_merged.size() == 3) {
        check(fn_merged[0].entry_ea == 0x00401000u && fn_merged[1].entry_ea == 0x00402000u &&
                  fn_merged[2].entry_ea == 0x00403000u,
              "merge_function_abis output is sorted");
        check(fn_merged[0].symbol == "ovr_1000" && fn_merged[0].source == RecordSource::Override,
              "merge_function_abis Override beats Auto");
        check(fn_merged[1].symbol == "ovr_2000" && fn_merged[1].source == RecordSource::Override,
              "merge_function_abis marks new override record as Override");
        check(fn_merged[2].symbol == "auto_3000" && fn_merged[2].source == RecordSource::Auto,
              "merge_function_abis preserves non-overridden Auto record");
    }

    // merge_indirect_abis
    const std::vector<IndirectCallAbiRecord> ind_auto = {
        IndirectCallAbiRecord{.call_ea = 0x00412000u, .target_kind = "reg", .source = RecordSource::Auto},
        IndirectCallAbiRecord{.call_ea = 0x00410000u, .target_kind = "mem", .source = RecordSource::Auto},
    };
    const std::vector<IndirectCallAbiRecord> ind_ovr = {
        IndirectCallAbiRecord{.call_ea = 0x00410000u, .target_kind = "abs", .source = RecordSource::Auto},
    };
    const auto ind_merged = merge_indirect_abis(ind_auto, ind_ovr);
    check(ind_merged.size() == 2, "merge_indirect_abis size == 2");
    if (ind_merged.size() == 2) {
        check(ind_merged[0].call_ea == 0x00410000u && ind_merged[1].call_ea == 0x00412000u,
              "merge_indirect_abis output is sorted");
        check(ind_merged[0].target_kind == "abs" && ind_merged[0].source == RecordSource::Override,
              "merge_indirect_abis Override beats Auto");
        check(ind_merged[1].target_kind == "reg" && ind_merged[1].source == RecordSource::Auto,
              "merge_indirect_abis preserves Auto record");
    }

    // merge_vtable_slots
    const std::vector<VTableSlotRecord> vt_auto = {
        VTableSlotRecord{.vtable_ea = 0x00502000u, .slot_off = 0x04u, .target_ea = 0x00460000u, .source = RecordSource::Auto},
        VTableSlotRecord{.vtable_ea = 0x00501000u, .slot_off = 0x08u, .target_ea = 0x00450008u, .source = RecordSource::Auto},
        VTableSlotRecord{.vtable_ea = 0x00501000u, .slot_off = 0x04u, .target_ea = 0x00450004u, .source = RecordSource::Auto},
    };
    const std::vector<VTableSlotRecord> vt_ovr = {
        VTableSlotRecord{.vtable_ea = 0x00501000u, .slot_off = 0x08u, .target_ea = 0x00499999u, .source = RecordSource::Auto},
    };
    const auto vt_merged = merge_vtable_slots(vt_auto, vt_ovr);
    check(vt_merged.size() == 3, "merge_vtable_slots size == 3");
    if (vt_merged.size() == 3) {
        check(vt_merged[0].vtable_ea == 0x00501000u && vt_merged[0].slot_off == 0x04u &&
                  vt_merged[1].vtable_ea == 0x00501000u && vt_merged[1].slot_off == 0x08u &&
                  vt_merged[2].vtable_ea == 0x00502000u && vt_merged[2].slot_off == 0x04u,
              "merge_vtable_slots output is sorted by (vtable_ea, slot_off)");
        check(vt_merged[1].target_ea == 0x00499999u && vt_merged[1].source == RecordSource::Override,
              "merge_vtable_slots Override beats Auto");
    }
}

void test_snapshot_sort_and_lookup() {
    CodegenSnapshot snap;
    snap.function_abis = {
        FunctionAbiRecord{.entry_ea = 0x00405000u, .symbol = "f5"},
        FunctionAbiRecord{.entry_ea = 0x00401000u, .symbol = "f1"},
        FunctionAbiRecord{.entry_ea = 0x00403000u, .symbol = "f3"},
    };
    snap.indirect_abis = {
        IndirectCallAbiRecord{.call_ea = 0x00419000u, .target_kind = "mem"},
        IndirectCallAbiRecord{.call_ea = 0x00411000u, .target_kind = "reg"},
    };
    snap.vtable_slots = {
        VTableSlotRecord{.vtable_ea = 0x00502000u, .slot_off = 0x00u, .target_ea = 0x00470000u},
        VTableSlotRecord{.vtable_ea = 0x00501000u, .slot_off = 0x0Cu, .target_ea = 0x0046000Cu},
        VTableSlotRecord{.vtable_ea = 0x00501000u, .slot_off = 0x04u, .target_ea = 0x00460004u},
    };
    snap.dataflow_facts = {
        DataflowFactRecord{.site_ea = 0x00440010u, .location = "edx"},
        DataflowFactRecord{.site_ea = 0x00440010u, .location = "eax"},
        DataflowFactRecord{.site_ea = 0x00440000u, .location = "ecx"},
    };

    snap.sort_all();

    const auto* fn_hit = snap.find_function_abi(0x00403000u);
    check(fn_hit != nullptr && fn_hit->symbol == "f3", "find_function_abi hit");
    check(snap.find_function_abi(0x00402000u) == nullptr, "find_function_abi miss");

    const auto* ind_hit = snap.find_indirect_abi(0x00419000u);
    check(ind_hit != nullptr && ind_hit->target_kind == "mem", "find_indirect_abi hit");
    check(snap.find_indirect_abi(0x00415000u) == nullptr, "find_indirect_abi miss");

    const auto* vt_hit = snap.find_vtable_slot(0x00501000u, 0x0Cu);
    check(vt_hit != nullptr && vt_hit->target_ea == 0x0046000Cu, "find_vtable_slot hit");
    check(snap.find_vtable_slot(0x00501000u, 0x08u) == nullptr, "find_vtable_slot miss (slot_off)");
    check(snap.find_vtable_slot(0x00509000u, 0x04u) == nullptr, "find_vtable_slot miss (vtable_ea)");

    check(snap.dataflow_facts[0].site_ea == 0x00440000u &&
              snap.dataflow_facts[1].location == "eax" &&
              snap.dataflow_facts[2].location == "edx",
          "sort_all sorts dataflow_facts by (site_ea, location)");
}

void test_malformed_tsv_rejection() {
    std::vector<FunctionAbiRecord> fns;
    std::string error;

    // Invalid hex EA
    check(!parse_function_abis_tsv(
              "0xZZZZ\tfn\t1\tecx\t0\tvoid\tcaller\t0\tauto\tnote\n", fns, error) &&
              !error.empty(),
          "rejects invalid hex entry_ea");

    // Wrong column count
    check(!parse_function_abis_tsv("0x00401000\tfn\t1\tecx\n", fns, error) && !error.empty(),
          "rejects wrong column count");

    // Invalid reg_args
    check(!parse_function_abis_tsv(
              "0x00401000\tfn\t1\tebp\t0\tvoid\tcaller\t0\tauto\tnote\n", fns, error) &&
              !error.empty(),
          "rejects invalid reg_args");

    // Invalid return_kind
    check(!parse_function_abis_tsv(
              "0x00401000\tfn\t1\tecx\t0\tfloat128\tcaller\t0\tauto\tnote\n", fns, error) &&
              !error.empty(),
          "rejects invalid return_kind");

    // Invalid source
    check(!parse_function_abis_tsv(
              "0x00401000\tfn\t1\tecx\t0\tvoid\tcaller\t0\tbogus\tnote\n", fns, error) &&
              !error.empty(),
          "rejects invalid source");
}

}  // namespace

int main() {
    test_function_abi_round_trip();
    test_indirect_abi_round_trip();
    test_vtable_slot_round_trip();
    test_dataflow_fact_round_trip();
    test_merge_precedence_and_sorting();
    test_snapshot_sort_and_lookup();
    test_malformed_tsv_rejection();

    if (g_failures != 0) {
        std::fprintf(stderr, "codegen_ir_data_guard: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("codegen_ir_data_guard: all checks passed\n");
    return 0;
}
