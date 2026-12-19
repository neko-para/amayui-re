// Module 03: neutral operand-shape predicates shared by the CFG emitter and
// the main analysis path.
//
// Extracted in R4a-1 so `CfgEmitter` and the main path no longer include the
// legacy probe headers (same predicate, same boundary).
#pragma once

#include "age/contracts/types.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// True iff `operand` is the simple-frame stack-argument memory operand
// [ebp+disp] with a 32-bit element width, no index register, and a positive
// 4-byte-aligned displacement of at least 8 (EBP+4 is the return address).
// The predicate name is retained from the retired V2 path; this is the
// current shared predicate.
// Explicit segment overrides are rejected by the analyzer before this
// predicate is applied; the predicate checks only the normalized memory shape.
// `ebp_disp` (when non-null) receives the positive displacement.
bool v2_simple_frame_arg_slot(const Operand& operand, u32* ebp_disp = nullptr);

// True iff `operand` is a general 32-bit guest memory read:
// a 32-bit memory operand [base+disp] with a non-frame 32-bit GPR base, no
// index register, 32-bit address width, and a displacement that fits a signed
// 32-bit x86 displacement (0 when absent). `disp` (when non-null) receives
// the displacement normalized as a u32 (negative displacements wrap). This
// predicate checks only the normalized memory shape; the classifier rejects
// prefixes and non-frame uses before applying it. It deliberately excludes
// ESP/EBP bases so EBP-relative stack arguments stay stack-argument reads.
bool v2_memory_read_operand(const Operand& operand, u32* disp = nullptr);

// True iff `operand` is the byte guest memory read used by
// `movzx r32, byte ptr [base+disp]`: same non-frame 32-bit base, no index,
// 32-bit address width and signed 32-bit displacement as
// v2_memory_read_operand, but with an 8-bit element width. `disp` (when
// non-null) receives the same u32-normalized displacement. This is the
// read-only zero-extension source shape; it never becomes a stack argument.
bool v2_memory_read8_operand(const Operand& operand, u32* disp = nullptr);

// True iff `operand` is the 32-bit general guest memory write destination
// accepted by the current emitter: the same non-frame 32-bit GPR base, no
// index, 32-bit address width and signed 32-bit displacement (u32-normalized)
// shape as v2_memory_read_operand, with a 32-bit element width. This predicate
// is shared by the generator's emitter-support check and CfgEmitter so the
// two cannot diverge; it checks only the normalized operand shape (no
// instruction op, facts, EA or name). Absolute/frame destinations and 8-bit
// or indexed stores never satisfy it.
bool v2_memory_write_operand(const Operand& operand, u32* disp = nullptr);

// True iff `operand` is a value source accepted by the general 32-bit store
// emitter: a non-frame 32-bit GPR (not ESP/EBP) or a 32-bit immediate. The
// immediate is a guest u32 value only; it is never resolved as an
// address/symbol. Shared by the support check and CfgEmitter::emit_mov.
bool v2_memory_write_source_operand(const Operand& operand);

}  // namespace age::engine::codegen
