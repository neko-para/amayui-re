// Layer 2: Indirect dataflow analysis interface (no-op stub).
//
// Currently derives 0 new facts automatically, loads optional vtables,
// override facts, and previous-round derived facts TSVs, merges with
// Override > Auto/Derived precedence, and returns sorted target/fact lists.
#pragma once

#include <string>
#include <vector>

#include "emit/codegen_ir_data.h"

namespace age::engine::dataflow {

struct DataflowOptions {
    // Optional input TSV paths (empty or "-" to skip).
    std::string vtables_path;
    std::string overrides_path;
    std::string derived_facts_path;
};

struct DataflowResult {
    std::vector<codegen::emit::DataflowFactRecord> dataflow_targets;
    std::vector<codegen::emit::DataflowFactRecord> derived_facts;
    std::size_t vtable_slot_count = 0;
    std::size_t override_count = 0;
    std::size_t prev_derived_count = 0;
    std::string error;
    bool ok = true;
};

// Runs one Layer 2 dataflow pass (currently a 0-derivation stub).
DataflowResult run_dataflow_pass(const DataflowOptions& opts);

}  // namespace age::engine::dataflow
