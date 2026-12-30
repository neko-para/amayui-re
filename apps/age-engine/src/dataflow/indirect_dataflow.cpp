#include "dataflow/indirect_dataflow.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <tuple>

namespace age::engine::dataflow {

namespace {

bool read_file_text(const std::string& path, std::string& out, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "failed to open file: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool should_load(const std::string& path) noexcept {
    return !path.empty() && path != "-";
}

std::vector<codegen::emit::DataflowFactRecord> merge_dataflow_facts(
    const std::vector<codegen::emit::DataflowFactRecord>& base_records,
    const std::vector<codegen::emit::DataflowFactRecord>& overrides) {
    std::vector<codegen::emit::DataflowFactRecord> merged = base_records;
    auto key_of = [](const codegen::emit::DataflowFactRecord& r) {
        return std::tie(r.site_ea, r.location);
    };
    std::sort(merged.begin(), merged.end(),
              [&](const auto& a, const auto& b) { return key_of(a) < key_of(b); });

    for (const auto& ov : overrides) {
        auto it = std::lower_bound(
            merged.begin(), merged.end(), ov,
            [&](const auto& a, const auto& b) { return key_of(a) < key_of(b); });
        if (it != merged.end() && key_of(*it) == key_of(ov)) {
            *it = ov;
        } else {
            merged.insert(it, ov);
        }
    }
    return merged;
}

}  // namespace

DataflowResult run_dataflow_pass(const DataflowOptions& opts) {
    DataflowResult result;

    std::vector<codegen::emit::VTableSlotRecord> vtable_slots;
    if (should_load(opts.vtables_path)) {
        std::string text;
        if (!read_file_text(opts.vtables_path, text, result.error)) {
            result.ok = false;
            return result;
        }
        if (!codegen::emit::parse_vtable_slots_tsv(text, vtable_slots, result.error)) {
            result.ok = false;
            return result;
        }
    }

    std::vector<codegen::emit::DataflowFactRecord> prev_derived;
    if (should_load(opts.derived_facts_path)) {
        std::string text;
        if (!read_file_text(opts.derived_facts_path, text, result.error)) {
            result.ok = false;
            return result;
        }
        if (!codegen::emit::parse_dataflow_facts_tsv(text, prev_derived, result.error)) {
            result.ok = false;
            return result;
        }
    }

    std::vector<codegen::emit::DataflowFactRecord> overrides;
    if (should_load(opts.overrides_path)) {
        std::string text;
        if (!read_file_text(opts.overrides_path, text, result.error)) {
            result.ok = false;
            return result;
        }
        if (!codegen::emit::parse_dataflow_facts_tsv(text, overrides, result.error)) {
            result.ok = false;
            return result;
        }
        for (auto& rec : overrides) {
            rec.source = codegen::emit::RecordSource::Override;
        }
    }

    // Stub: Layer 2 currently derives 0 new facts automatically.
    // Preserve previous derived facts and apply Override > Auto/Derived precedence.
    result.vtable_slot_count = vtable_slots.size();
    result.prev_derived_count = prev_derived.size();
    result.override_count = overrides.size();

    result.derived_facts = merge_dataflow_facts(prev_derived, overrides);
    result.dataflow_targets = result.derived_facts;
    return result;
}

}  // namespace age::engine::dataflow
