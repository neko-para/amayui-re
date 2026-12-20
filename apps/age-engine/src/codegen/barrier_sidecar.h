// Module 03 M3a-1 barrier-coverage sidecar data model and serializer
// (design-03-m3-coverage §4.2/§4.5/§4.6). Test/coverage-only; linked into
// age_engine_pass, never into the product. The serializer is deterministic:
// no timestamps, absolute paths, pointers or environment values; arrays use
// the fixed order from the design and canonical item/gap/drop ids.
#pragma once

#include <array>
#include <string>
#include <utility>
#include <vector>

#include "codegen/barrier_ledger.h"
#include "codegen/out_trace.h"
#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

// Fixed sidecar sibling name (design-03-m3-coverage §4.5/L1): same directory
// as the legacy closure-coverage JSON, independent of a custom legacy basename.
inline constexpr const char* kBarrierCoverageSidecarFileName =
    "closure-barrier-coverage.json";
std::string barrier_sidecar_path_for_legacy_json(
    const std::string& legacy_json_path);

struct BarrierCoverageInputs {
    std::string asset_sha256;
    u64 asset_size_bytes = 0;
    u64 module_id = 0;
    std::string module_id_role;
    std::string extent_other_entries;
    std::string non_normal_windows;
    std::string ecx_role;
    std::string frame_plan;
    std::string eh_emit_plan;
    std::string function_table;
    u64 closure_total_lines = 0;
    u64 closure_comment_lines = 0;
    u64 closure_blank_lines = 0;
    u64 closure_data_lines = 0;
    u64 closure_unique_roots = 0;
    std::string closure_sha256;
    std::array<u64, 4> closure_tag_counts{};
};

struct BarrierLedgerSnapshot {
    std::vector<CoverageLedgerEntry> entries;
    std::vector<InputDomain> domains;
    std::vector<std::pair<BarrierId, std::string>> not_applicable;
};

BarrierLedgerSnapshot snapshot_ledger(const BarrierLedger& ledger);

struct SidecarRootObservation {
    guest_ea ea = 0;
    std::string tag;
    std::string legacy_headline;
};

struct SidecarGenerationObservation {
    guest_ea root_ea = 0;
    guest_ea function_ea = 0;
    BarrierLedgerSnapshot ledger;
    std::vector<PassExecution> executions;
    bool has_writer = false;
    bool writer_success = false;
    std::vector<CoverageItem> writer_uncommitted_items;
    WriterTrace writer_trace;
    PassId writer_pass = kStageP8OutWriter;
    std::string writer_error_code;
};

struct BarrierSidecarInput {
    BarrierCoverageInputs inputs;
    // B0/B1 root owner batches (+ B3/B7 NotApplicable marks).
    BarrierLedgerSnapshot root_ledger;
    // Pass1 P1->A1 observation (the sole B2 authority).
    BarrierLedgerSnapshot b2_ledger;
    std::vector<PassExecution> b2_executions;
    std::vector<SidecarRootObservation> roots;
    // Pass2 observed generation runs (B4/B5/B6 authority; B2 entries filtered).
    std::vector<SidecarGenerationObservation> generations;
};

// Serializes `input` to the stable `age-engine-barrier-coverage/1` JSON text.
// Returns false and fills *error on a structural invariant/duplicate/owner
// violation (the harness maps this to exit 3 without replacing the old JSON).
// `b3_test_profile` is the M4 test-only profile (default null = product
// canonical B3). When set, only B3's pass_group/input_domain/status metadata
// are taken from the profile spec; every other barrier and byte of the product
// sidecar stays canonical.
bool serialize_barrier_sidecar(const BarrierSidecarInput& input,
                               std::string* output, std::string* error,
                               const B3TestProfile* b3_test_profile = nullptr);

}  // namespace age::engine::codegen
