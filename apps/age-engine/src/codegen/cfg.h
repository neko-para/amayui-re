// Common basic-block CFG builder shared by the probe-only CFG scopes.
//
// The builder owns only the scope-neutral structure: linear decode, block
// leaders, basic blocks, branch/fallthrough edges, branch-target validation
// and reachability. The semantic closed table is supplied by the caller as an
// instruction classifier callback; classification does not build blocks and
// this builder does not choose a scope, ABI, or capability profile. It also
// does not analyze values/flags/ABI or emit code.
//
// Multiple returns are structurally supported: each ret/ret imm ends its
// block with no successors. Callers that require a specific return count
// enforce that in their own facts analysis.
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/classify.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

struct CfgInsn {
    DecodedInsn insn;
    InsnFacts facts;
};

struct CfgBlock {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive
    // Indices into Cfg::insns (in ascending EA order).
    std::vector<std::size_t> insn_indices;
    // Indices into Cfg::blocks.
    std::vector<std::size_t> successors;
};

struct Cfg {
    std::vector<CfgInsn> insns;
    std::vector<CfgBlock> blocks;
    std::size_t entry_block = 0;
};

// Semantic validation hook: classify one decoded instruction against the
// caller's closed table and return its facts (or a diagnostic). The callback
// must not build the CFG or inspect branch targets.
using CfgInsnClassifier = ClassifyResult (*)(
    const DecodedInsn& insn, std::string module,
    std::optional<guest_ea> fn_ea);

// Diagnostic form names for structural failures. Callers keep their own
// legacy names; these labels never select instruction semantics.
struct CfgDiagnosticForms {
    const char* instruction = "cfg_instruction";
    const char* branch_target = "cfg_branch_target";
    const char* branch_fallthrough = "cfg_branch_fallthrough";
    const char* terminator = "cfg_terminator";
    const char* unreachable = "cfg_unreachable";
};

// Build the CFG for `code` (whose first byte is at function_ea). Requires
// function_ea != 0 and non-empty code; the caller has already validated the
// function range/code_base. On failure *out is untouched and *diagnostic is
// filled with an analyze-phase Diagnostic (gen.decode_error,
// gen.op_unclassified, gen.form_unsupported, gen.esp_unsupported,
// gen.layout_mismatch). On success *out is replaced and *diagnostic is
// untouched.
bool build_cfg(std::span<const u8> code, guest_ea function_ea,
               CfgInsnClassifier classify, const CfgDiagnosticForms& forms,
               Cfg* out, Diagnostic* diagnostic);

}  // namespace age::engine::codegen
