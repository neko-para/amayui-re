#include "dataflow/indirect_dataflow.h"

#include <algorithm>
#include <tuple>

#include "analysis/emit_util.h"
#include "core/text_util.h"

namespace age::engine::dataflow {

namespace {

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
        if (!util::read_file_text(opts.vtables_path, text, result.error)) {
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
        if (!util::read_file_text(opts.derived_facts_path, text, result.error)) {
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
        if (!util::read_file_text(opts.overrides_path, text, result.error)) {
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

std::string serialize_dataflow_warnings_tsv(
    const std::vector<DataflowWarning>& warnings) {
    std::vector<DataflowWarning> sorted = warnings;
    std::sort(sorted.begin(), sorted.end(),
              [](const DataflowWarning& a, const DataflowWarning& b) {
                  return std::tie(a.func_ea, a.site_ea, a.kind, a.detail) <
                         std::tie(b.func_ea, b.site_ea, b.kind, b.detail);
              });

    std::string out = "code\tfunc_ea\tinsn_ea\tdetail\n";
    for (const DataflowWarning& w : sorted) {
        out += warning_kind_name(w.kind);
        out.push_back('\t');
        out += codegen::detail::format_ea_upper(w.func_ea);
        out.push_back('\t');
        out += codegen::detail::format_ea_upper(w.site_ea);
        out.push_back('\t');
        out += util::sanitize_tsv_field(w.detail);
        out.push_back('\n');
    }
    return out;
}

std::string serialize_types_tsv(const std::vector<Type>& records) {
    struct Row {
        TypeId type_id = 0;
        std::int32_t offset = 0;
        std::int32_t end_offset = 0;
        std::string kind;
        std::string target;
    };

    std::vector<Row> rows;
    for (const Type& rec : records) {
        if (rec.kind != TypeKind::Record) {
            continue;
        }
        for (const auto& [off, fe] : rec.fields) {
            const Type ft =
                fe.has_type() ? fe.type() : Type::make_bottom();
            rows.push_back(Row{
                rec.record_id,
                off,
                fe.end_offset,
                type_kind_name(ft.kind),
                util::sanitize_tsv_field(format_type_summary(ft)),
            });
        }
    }

    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return std::tie(a.type_id, a.offset, a.end_offset, a.kind, a.target) <
               std::tie(b.type_id, b.offset, b.end_offset, b.kind, b.target);
    });

    std::string out = "type_id\toffset\tend_offset\tkind\ttarget\n";
    for (const Row& r : rows) {
        out.push_back('T');
        out += std::to_string(r.type_id);
        out.push_back('\t');
        out += std::to_string(r.offset);
        out.push_back('\t');
        out += std::to_string(r.end_offset);
        out.push_back('\t');
        out += r.kind;
        out.push_back('\t');
        out += r.target;
        out.push_back('\n');
    }
    return out;
}

}  // namespace age::engine::dataflow
