// Module 03: neutral operand-shape predicates shared by the CFG emitter and
// the retained probe classifiers/analyzers.
//
// Extracted from classify.h/.cpp in R4a-1 so `CfgEmitter` no longer includes
// the legacy probe headers while the legacy classifier implementation keeps
// calling the exact same predicates (same predicate, same boundary).
#pragma once

#include "age/contracts/types.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// True iff `operand` is the V2 simple-frame stack-argument memory operand
// [ebp+disp] with a 32-bit element width, no index register, and a positive
// 4-byte-aligned displacement of at least 8 (EBP+4 is the return address).
// Explicit segment overrides are rejected by classify_v2_simple_frame before
// this predicate is applied; the predicate checks only the normalized memory
// shape. `ebp_disp` (when non-null) receives the positive displacement.
bool v2_simple_frame_arg_slot(const Operand& operand, u32* ebp_disp = nullptr);

// True iff `operand` is a V2 memory-scope general 32-bit guest memory read:
// a 32-bit memory operand [base+disp] with a non-frame 32-bit GPR base, no
// index register, 32-bit address width, and a displacement that fits a signed
// 32-bit x86 displacement (0 when absent). `disp` (when non-null) receives
// the displacement normalized as a u32 (negative displacements wrap). This
// predicate checks only the normalized memory shape; the classifier rejects
// prefixes and non-frame uses before applying it. It deliberately excludes
// ESP/EBP bases so EBP-relative stack arguments stay stack-argument reads.
bool v2_memory_read_operand(const Operand& operand, u32* disp = nullptr);

// True iff `operand` is the V2 memory-scope byte guest memory read used by
// `movzx r32, byte ptr [base+disp]`: same non-frame 32-bit base, no index,
// 32-bit address width and signed 32-bit displacement as
// v2_memory_read_operand, but with an 8-bit element width. `disp` (when
// non-null) receives the same u32-normalized displacement. This is the
// read-only zero-extension source shape; it never becomes a stack argument.
bool v2_memory_read8_operand(const Operand& operand, u32* disp = nullptr);

}  // namespace age::engine::codegen
