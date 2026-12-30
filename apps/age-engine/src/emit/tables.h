// Instruction classification/census helpers for the body emitter.
#pragma once

#include <string>

#include "analysis/ir.h"

namespace age::engine::codegen::emit {

// Human-readable C++ condition built from per-bit boolean expressions:
// cf/zf/sf/of/pf are C++ bool expressions (never variables of the emitter).
// Returns an empty string for Cond::None.
std::string cond_from_bits(Cond cond, const std::string& cf,
                           const std::string& zf, const std::string& sf,
                           const std::string& of, const std::string& pf);

// True when the op has a value lowering (control transfers are handled by the
// caller and are not included here).
bool op_supported(Op op) noexcept;

// Census columns for a decoded instruction.
std::string instruction_class(const DecodedInsn& insn);
std::string instruction_form(const DecodedInsn& insn);

}  // namespace age::engine::codegen::emit
