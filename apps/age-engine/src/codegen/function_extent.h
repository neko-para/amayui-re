#pragma once

// Function-extent input data (design 02 §2.2.2 / §2.3; 03 later owns the
// producer). This header defines ONLY the data type used by the 02
// entry-ownership builder. It deliberately does not declare or define
// `recover_function_extent`: recovering a function extent from PE bytes / a CFG
// is module 03's later slice, and the current 02 ownership slice must not
// pretend such a producer exists.
//
// Until the 03 extent slice lands, tests and callers supply `FunctionExtent`
// values directly as fixtures. A fixture is caller-supplied input, not a
// product claim that the range was recovered. The ownership builder reads the
// fields below and never reads PE bytes, `.lst`, `.c`, names, or known-EA
// tables to produce or extend ranges.
//
// Field semantics:
//   - entry_ea: the candidate/root entry EA the extent belongs to.
//   - module: the module that owns the extent.
//   - normal_ranges: half-open `[begin, end)` ranges; only
//     RangeRole::NormalBody is accepted here. Future chunk/EH slices must not
//     smuggle non-normal roles into this field.
//   - complete: fail-closed completeness flag. Only complete == true is usable
//     for ownership. `complete == false` (e.g. undecodable bytes or an
//     unsupported indirect control-flow edge in the future 03 producer) must
//     never be used as an ownership range; the ownership builder treats it as
//     incomplete, not as a best-effort range.
//
// Invariants the ownership builder validates (see src/abi/entry_ownership.h):
//   - entry_ea != 0;
//   - normal_ranges is non-empty;
//   - for every range: begin < end, role == RangeRole::NormalBody,
//     range.module == module, begin >= entry_ea;
//   - at least one range begins at entry_ea;
//   - ranges are pairwise non-overlapping and non-duplicated.
//
// This slice does not define a `tail_targets` field. Tail targets are not
// needed for the first ownership slice: the builder decides tail/ordinary jmp
// from the owner's own ranges plus the S2 direct-jump evidence. A later 03
// extent slice may add tail-target evidence, but it must remain evidence and
// must not by itself prove a function entry.
//
// The ownership builder also does not validate ranges against a module image
// window or `ea == image_base + rva`; those are later table/12 checks.

#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"

namespace age::engine::codegen {

struct FunctionExtent {
    guest_ea entry_ea = 0;                       // candidate/root entry EA
    ModuleId module = 0;                         // owning module
    std::vector<abi::CodeRange> normal_ranges;   // half-open [begin,end); NormalBody only
    bool complete = false;                       // true only when usable for ownership
};

}  // namespace age::engine::codegen
