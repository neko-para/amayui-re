#pragma once

#include "codegen/emit/emit.h"

namespace age::engine::codegen::emit {

// Implemented in lower.cpp. Kept separate from the public entry so the tables
// and rendering helpers stay independently testable.
EmitResult lower_function(const EmitInput& input, const EmitOptions& options);

}  // namespace age::engine::codegen::emit
