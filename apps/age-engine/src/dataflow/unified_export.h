// Unified Constraint Dataflow (v2.1) - Deterministic TSV export.
//
// Exports the 5 tables specified in design.md §5.1, sorted ascending by
// primary key:
//   - regions.tsv
//   - fields.tsv
//   - fn_ptrs.tsv
//   - abi_summary.tsv
//   - diagnostics.tsv
#pragma once

#include <string>

#include "dataflow/unified_solver.h"

namespace age::engine::dataflow::unified {

std::string export_regions_tsv(const SolverResult& result);
std::string export_fields_tsv(const SolverResult& result);
std::string export_fn_ptrs_tsv(const SolverResult& result);
std::string export_abi_summary_tsv(const SolverResult& result);
std::string export_diagnostics_tsv(const SolverResult& result);

}  // namespace age::engine::dataflow::unified
