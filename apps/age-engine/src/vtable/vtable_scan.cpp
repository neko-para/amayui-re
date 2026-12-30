#include "vtable/vtable_scan.h"

#include <fstream>
#include <sstream>

namespace age::engine::vtable {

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

}  // namespace

VTableScanResult run_vtable_scan(const VTableScanOptions& opts) {
    VTableScanResult result;

    // Stub: Layer 1 currently detects 0 vtables automatically.
    std::vector<codegen::emit::VTableSlotRecord> auto_records;
    std::vector<codegen::emit::VTableSlotRecord> override_records;

    if (!opts.overrides_path.empty() && opts.overrides_path != "-") {
        std::string text;
        if (!read_file_text(opts.overrides_path, text, result.error)) {
            result.ok = false;
            return result;
        }
        if (!codegen::emit::parse_vtable_slots_tsv(text, override_records, result.error)) {
            result.ok = false;
            return result;
        }
        for (auto& rec : override_records) {
            rec.source = codegen::emit::RecordSource::Override;
        }
    }

    result.auto_count = auto_records.size();
    result.override_count = override_records.size();
    result.slots = codegen::emit::merge_vtable_slots(auto_records, override_records);
    return result;
}

}  // namespace age::engine::vtable
