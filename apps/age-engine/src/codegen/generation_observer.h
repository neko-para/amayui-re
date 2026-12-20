// Module 03 M3a-1 test/coverage-only observed generation wrapper
// (design-03-m3-coverage §4.5). It calls the SAME internal generation core used
// by the public generate_function, never re-runs the pipeline, never changes
// product results and is only linked into age_engine_pass (test-only). The
// wrapper adds the B6 output-to-text owner batch (success) or the uncommitted
// writer-failure observation (failure) to the observation snapshot.
#pragma once

#include <string>
#include <vector>

#include "codegen/function_codegen.h"
#include "codegen/result.h"

namespace age::engine::codegen {

struct ObservedGenerationResult {
    bool generated = false;
    LeafCodegenResult result;
    Diagnostic diagnostic;
    GenerationObservation observation;
};

// Returns the same boolean as generate_function. `out` receives the product
// result/diagnostic plus the observation snapshot. `out` must be non-null.
bool observe_generate_function(const abi::FunctionEntry& entry,
                               const FunctionAnalysis& analysis,
                               const GenerateInputs& inputs,
                               ObservedGenerationResult* out);

}  // namespace age::engine::codegen
