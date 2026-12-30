// Block-level 32-bit GPR liveness analysis (backward dataflow fixed-point).
//
// Migrated from apps/emulator-lift/src/gen/lift_gen_emit.cpp with two extra
// pure-write special cases (same-register `xor r32, r32` and `sub r32, r32`).
// Bit i of every mask corresponds to Gpr32 index i (0=EAX..7=EDI).
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "analysis/ir.h"

namespace age::engine::abi {

struct GprRW {
    std::uint8_t read = 0;
    std::uint8_t write = 0;
};

// A basic block summarized as (use, def) for backward liveness, or built from
// decoded instructions via summarize_block_gpr().
struct GprBlockSummary {
    std::uint8_t use = 0;
    std::uint8_t def = 0;
    std::vector<std::size_t> succs;
};

// Compute per-instruction GPR read/write bitmaps.
// - Full 32-bit register writes set `write` (kill).
// - 8/16-bit partial writes conservatively set `read` (preserving old bits)
//   and do NOT kill.
// - Conditional writes (e.g. Setcc) conservatively stay out of `write`.
// - `xor r32, r32` and `sub r32, r32` with identical 32-bit registers are
//   treated as pure zeroing writes (`read = 0, write = 1 << reg`).
// - Unclassified ops fall back to `insn.gpr_read_mask` (conservative: no kill).
GprRW gpr_rw_of(const codegen::DecodedInsn& insn) noexcept;

// Compute (use, def) for a sequential slice of decoded instructions.
// Within a block:
//   use |= rw.read & ~def
//   def |= rw.write & ~use  (actually standard: only pure defs not previously
//                            read? Standard backward liveness within a block:
//                            use = read before write; def = written anywhere)
// In backward dataflow:
//   live_in[B] = use[B] | (live_out[B] & ~def[B])
GprBlockSummary summarize_block_gpr(
    std::span<const codegen::DecodedInsn> insns) noexcept;

// Run a worklist backward fixed-point solver over `blocks` and return the true
// `live_in` bitmap of `entry_index` (does NOT force-seed the entry block to
// 0xFF). Returns 0 if `entry_index` is out of range.
std::uint8_t compute_entry_live_in(
    std::span<const GprBlockSummary> blocks,
    std::size_t entry_index = 0);

}  // namespace age::engine::abi
