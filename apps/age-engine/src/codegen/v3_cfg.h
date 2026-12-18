// V3 CFG leaf entry points over the common CFG builder.
//
// The V3 closed table is supplied to the common builder as a classifier
// callback; the CFG containers are the shared Cfg/CfgInsn/CfgBlock structures.
// The V3* names are retained as compatibility aliases for the existing V3
// facts analyzer, emitter and probes. V3 classification/facts semantics are
// unchanged and remain a probe-only narrow closed scope.
#pragma once

#include <span>

#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/cfg.h"

namespace age::engine::codegen {

using V3CfgInsn = CfgInsn;
using V3CfgBlock = CfgBlock;
using V3Cfg = Cfg;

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
