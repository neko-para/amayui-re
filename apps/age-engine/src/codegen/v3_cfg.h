// Internal V3 CFG builder shared by the V3 facts analyzer and V3 codegen.
//
// It decodes the caller-supplied guest interval linearly, classifies every
// instruction with the V3 closed table, validates direct branch targets
// (inside the function and on instruction boundaries), and splits the
// instruction stream into basic blocks. It does not analyze ABI/values/flags
// and is not a general CFG builder; it is scoped to the probe-only V3 CFG
// leaf and rejects anything outside that closed table.
#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/classify.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

struct V3CfgInsn {
    DecodedInsn insn;
    InsnFacts facts;
};

struct V3CfgBlock {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive
    // Indices into V3Cfg::insns (in ascending EA order).
    std::vector<std::size_t> insn_indices;
    // Indices into V3Cfg::blocks.
    std::vector<std::size_t> successors;
};

struct V3Cfg {
    std::vector<V3CfgInsn> insns;
    std::vector<V3CfgBlock> blocks;
    std::size_t entry_block = 0;
};

// Build the V3 CFG for `code` (whose first byte is at function_ea). Requires
// function_ea != 0 and non-empty code; the caller has already validated the
// function range/code_base. On failure *out is untouched and *diagnostic is
// filled with an analyze-phase Diagnostic (gen.decode_error,
// gen.op_unclassified, gen.form_unsupported, gen.esp_unsupported,
// gen.layout_mismatch). On success *out is replaced and *diagnostic is
// untouched.
bool build_v3_cfg(std::span<const u8> code, guest_ea function_ea,
                  V3Cfg* out, Diagnostic* diagnostic);

}  // namespace age::engine::codegen
