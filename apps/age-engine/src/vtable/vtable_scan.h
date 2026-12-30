// Layer 1: VTable scanner interface (no-op stub).
//
// Currently detects 0 vtables automatically, loads an optional human override
// TSV, merges with Override > Auto precedence, and returns the sorted list.
#pragma once

#include <string>
#include <vector>

#include "emit/codegen_ir_data.h"

namespace age::engine::vtable {

struct VTableScanOptions {
    // Optional path to human override TSV (empty or "-" to skip).
    std::string overrides_path;
};

struct VTableScanResult {
    std::vector<codegen::emit::VTableSlotRecord> slots;
    std::size_t auto_count = 0;
    std::size_t override_count = 0;
    std::string error;
    bool ok = true;
};

// Runs the Layer 1 vtable scan pass (currently a 0-detection stub).
VTableScanResult run_vtable_scan(const VTableScanOptions& opts);

}  // namespace age::engine::vtable
