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

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/classify_result.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

struct CfgInsn {
    DecodedInsn insn;
    InsnFacts facts;
    // R2 S2a: one classification payload. Empty for the frozen V1/V2/V3
    // classifiers that only fill facts; the unified analyzer consumes this
    // payload instead of re-classifying the instruction.
    std::optional<InsnEffects> effects;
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
    // Appended after the legacy fields so existing aggregate initializers keep
    // working. Reports a NormalBody range-list contract failure.
    const char* range = "cfg_range";
};

// Validate a NormalBody range list over `code` (the contiguous function hull
// starting at function_ea). The contract is: non-empty; every range is
// NormalBody; begin < end; sorted ascending and pairwise disjoint;
// first.begin == function_ea; last.end == function_ea + code.size(). The
// complement of the ranges inside the hull is gap bytes: gaps between ranges
// are allowed and are never decoded. `range.module` is not checked. On failure
// returns false and (when non-null) fills `reason`; on success clears `reason`.
bool validate_normal_ranges(std::span<const u8> code, guest_ea function_ea,
                            std::span<const abi::CodeRange> normal_ranges,
                            std::string* reason);

// Build the CFG for `code` (whose first byte is at function_ea). Requires
// function_ea != 0 and non-empty code; the caller has already validated the
// function range/code_base. This legacy overload treats the whole code span as
// one contiguous NormalBody range; its behavior and diagnostics are unchanged.
// On failure *out is untouched and *diagnostic is filled with an analyze-phase
// Diagnostic (gen.decode_error, gen.op_unclassified,
// gen.form_unsupported, gen.esp_unsupported, gen.layout_mismatch). On success
// *out is replaced and *diagnostic is untouched.
bool build_cfg(std::span<const u8> code, guest_ea function_ea,
               CfgInsnClassifier classify, const CfgDiagnosticForms& forms,
               Cfg* out, Diagnostic* diagnostic);

// Build the CFG from only the instructions inside `normal_ranges`.
//
// `code` is the contiguous hull [function_ea, function_ea + code.size()) and
// must cover every range (see validate_normal_ranges); bytes between ranges
// are gap bytes and are never decoded or classified. Each range is decoded
// against a subspan ending at its own range end so an instruction cannot
// cross a range boundary. Branch targets must land on an instruction boundary
// inside some range; a target in a gap is rejected. Each range's first
// instruction is a leader, so a block cannot cross a gap. A fallthrough edge
// is allowed only when the next decoded instruction starts at last.ea +
// last.length (adjacent ranges may fall through; a gap is rejected). Every
// block must be reachable from entry. A range-list contract failure is an
// analyze-phase gen.layout_mismatch with form forms.range and no insn_ea.
bool build_cfg(std::span<const u8> code, guest_ea function_ea,
               std::span<const abi::CodeRange> normal_ranges,
               CfgInsnClassifier classify, const CfgDiagnosticForms& forms,
               Cfg* out, Diagnostic* diagnostic);

}  // namespace age::engine::codegen
