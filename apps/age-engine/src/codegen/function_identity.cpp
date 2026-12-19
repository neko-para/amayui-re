// Module 03 R3 S1: shared host-function identity spelling.
#include "codegen/function_identity.h"

#include <string>

#include "codegen/emit_util.h"

namespace age::engine::codegen {

std::string generated_function_symbol(
    const age::engine::abi::FunctionEntry& entry) {
    return "age::engine::generated::lift_fn_" +
           std::to_string(entry.module) + "_" +
           detail::format_ea(entry.ea).substr(2);
}

}  // namespace age::engine::codegen
