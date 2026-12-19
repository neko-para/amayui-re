// Module 03 R3 S1: shared host-function identity spelling.
//
// The fully-qualified host symbol is identity/diagnostic data, never a
// behaviour selector. The resolver, the legacy direct-call adapter and the
// generator use this single spelling.
#pragma once

#include <string>

#include "abi/abi_model.h"

namespace age::engine::codegen {

// Fully-qualified host symbol for a FunctionEntry:
// "age::engine::generated::lift_fn_<module>_<8hex>" (the same convention as
// leaf_codegen). The module id and EA are identity data, not selectors.
std::string generated_function_symbol(
    const age::engine::abi::FunctionEntry& entry);

}  // namespace age::engine::codegen
