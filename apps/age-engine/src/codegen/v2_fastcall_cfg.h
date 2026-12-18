// Probe-only V2 single-ECX frameless CFG entry points over the common builder.
//
// This is a distinct closed scope; V3 CFG classification/facts/codegen and
// every older scope are unchanged. The CFG containers and structural builder
// (Cfg / CfgInsn / CfgBlock / build_cfg) are shared with V3; this scope only
// supplies its own single-ECX classifier callback and legacy diagnostic form
// names. It has no EBP/3-stack-argument/2-return/ESI-EDI assumptions. This
// probe-only scope is the single Register ECX parameter equivalence class
// (single-argument fastcall vs zero-stack thiscall is not distinguished; no
// general fastcall classification; 0x4DCD50 two-register case not implemented).
#pragma once

#include <span>

#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/cfg.h"

namespace age::engine::codegen {

// Build the V2 fastcall frameless CFG for `code` (whose first byte is at
// function_ea). Requires function_ea != 0 and non-empty code. Branch targets
// must be inside the function and on instruction boundaries; every block must
// be reachable from entry. On failure *out is untouched and *diagnostic is
// filled. On success *out is replaced and *diagnostic is untouched.
bool build_v2_fastcall_cfg(std::span<const u8> code, guest_ea function_ea,
                           Cfg* out, Diagnostic* diagnostic);

}  // namespace age::engine::codegen
