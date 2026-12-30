#pragma once

// Module 03 function extent recovery (design 02 §2.2.2 / §2.3, design 03
// §8.4; revised by review-03-function-extent-design).
//
// `recover_function_extent` recovers the structurally reachable normal-code
// ranges of one function from PE bytes by a deterministic worklist over
// single-instruction decoding (`decode_instruction`). It does NOT use
// `build_cfg`, the shared semantic classifier, `.lst`/`.c`, 06 EH metadata,
// 02 discovery results, or any EA/name special case. It only reads control
// flow facts (`DecodedInsn::flow`) and PE section metadata.
//
// Producer invariants on success (the caller may rely on them):
//   - entry_ea == input entry; module == input module;
//   - normal_ranges is non-empty, sorted by begin, pairwise disjoint,
//     half-open [begin,end), each begin < end, every range has
//     role == RangeRole::NormalBody and range.module == module;
//   - every range begins at an instruction boundary, ends at an instruction
//     boundary, and every begin >= entry_ea; the first range begins at entry_ea
//     (this preserves the 02 `begin >= entry_ea` / at-least-one-range-at-entry
//     invariants: non-jmp normal edges to an EA below entry become a
//     TargetBeforeEntry gap, never a range; a direct jmp to lower executable
//     code is recorded as a tail target instead);
//   - ranges merge only adjacent reachable instructions; unreachable holes
//     (EH handlers, padding, data) are never included and produce no gap;
//   - tail_targets sorted by (site_ea,target_ea), deduplicated; they record
//     direct jmp edges to caller-supplied other_function_entries and direct
//     jmp edges to lower executable targets that are not known entries. A
//     tail target is evidence, not a proof that the target is an entry/alias,
//     and is not included in normal_ranges;
//   - gaps sorted by (site_ea,target_ea,kind), deduplicated;
//   - complete == gaps.empty();
//   - reachable_instructions == number of successfully decoded visited
//     instructions (diagnostic only; not a semantic count of "valid code").
//
// Gap site/target semantics (uniform table; detail is human-readable only and
// must not be branched on):
//   kind                             site_ea                 target_ea
//   IndirectJmp                      jmp instruction EA      0
//                                    (indirect-memory / missing target only;
//                                     indirect-register jmp is a terminal)
//   UnsupportedControlFlow           instruction EA          0
//   DecodeFailed                     incoming edge source EA decode-failed EA
//   OverlappingInstruction           incoming edge source EA overlapping EA
//   TargetNotExecutable              branch instruction EA   target EA
//   FallthroughNotExecutable         previous instruction EA  fallthrough EA
//   TargetBeforeEntry                non-jmp incoming edge source EA target EA (< entry)
//   EdgeIntoNonNormalWindow          incoming edge source EA target EA in window
//   ConditionalBranchToOtherFunction jcc instruction EA      target EA (other entry)
//   FallthroughIntoOtherFunction     previous instruction EA  fallthrough EA (other entry)
// A single instruction that itself produces a gap (IndirectJmp /
// UnsupportedControlFlow) is still part of normal_ranges. For DecodeFailed /
// OverlappingInstruction the smallest incoming edge source EA is recorded.
// An indirect-register jmp is a terminal tail return without a concrete target
// and therefore produces no gap and no tail_target record.
//
// Inputs:
//   - other_function_entries: other entry EAs the caller has confirmed (or is
//     separately recovering) for the same module/image. Normalized internally
//     (entry removed, deduplicated, sorted). The caller must NOT pass all 02 S2
//     direct-jmp targets: S2 includes in-function labels and would truncate
//     normal jmp edges. This slice does not decide ownership or validate that
//     an unused entry is really a function.
//   - non_normal_windows: optional half-open [begin,end) ranges supplied by the
//     caller (normally empty in this slice; 06 must later supply exact windows).
//     begin < end is required. Windows have no module/role; they are not
//     normal ranges. Entering a window from a normal edge is a
//     EdgeIntoNonNormalWindow gap (both branch and fallthrough). An entry EA
//     inside a window is a hard failure (configuration conflict).
//
// Failure semantics:
//   - hard failure: return false; `*out` is left completely untouched (a
//     sentinel is preserved); `*error` is non-empty when non-null. Causes:
//     out == nullptr; entry_ea == 0; entry not in an executable + raw-backed
//     section; entry instruction fails to decode; entry inside a non-normal
//     window; any window with begin >= end.
//   - success with complete == false: return true; `*out` is filled with the
//     recovered partial ranges and gaps. Every §gap kind above is such a
//     recoverable gap, including an entry whose own instruction is an
//     unsupported control flow. Callers (02) must treat complete == false as
//     unusable for ownership/ABI/range conclusions.
//   - `*error` is cleared on success. Error/detail strings are diagnostics, not
//     an API contract.
//
// PE predicate used by the walker: an EA is usable iff ea >= image_base,
// rva = ea - image_base resolves through PeImage::section_of_rva(rva), that
// section is executable, and rva - section.va < section.raw_size. The decode
// span is limited to min(vsize, raw_size) within that section (never crossing
// a section boundary, never reading raw padding beyond vsize).
//
// Compatibility with 02: the first four fields (entry_ea, module,
// normal_ranges, complete) keep their original order/meaning; 02's
// check_extent reads only those. tail_targets/gaps/reachable_instructions are
// appended after `complete`, so `FunctionExtent{entry_ea, module, ranges,
// complete}` aggregate initialization remains valid.

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "analysis/switch_facts.h"

namespace age::engine::loader {
struct PeImage;
}

namespace age::engine::codegen {

struct FunctionTailTarget {
    guest_ea site_ea = 0;    // direct jmp instruction EA
    guest_ea target_ea = 0;  // other entry EA reached by that direct jmp
};

enum class FunctionExtentGapKind : u8 {
    IndirectJmp,                      // indirect-memory / missing-target jmp (register tail jmp is terminal)
    UnsupportedControlFlow,           // FlowClass::Unsupported (loop/far/iret/int/trap...)
    DecodeFailed,                     // reachable successor could not be decoded (entry failure is hard)
    OverlappingInstruction,           // new instruction span intersects already-decoded instructions
    TargetNotExecutable,              // direct branch target is not executable + raw-backed
    FallthroughNotExecutable,         // fallthrough leaves executable + raw-backed range
    TargetBeforeEntry,                // normal edge points below entry_ea (02 would reject the range)
    EdgeIntoNonNormalWindow,          // branch or fallthrough enters an explicit non-normal window
    ConditionalBranchToOtherFunction, // jcc target is a caller-supplied other entry
    FallthroughIntoOtherFunction,     // fallthrough lands on a caller-supplied other entry
};

struct FunctionExtentGap {
    FunctionExtentGapKind kind = FunctionExtentGapKind::DecodeFailed;
    guest_ea site_ea = 0;
    guest_ea target_ea = 0;
    std::string detail;  // diagnostics only; never branch on this text
};

struct FunctionExtentWindow {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive; requires begin < end
};

struct FunctionExtentInputs {
    // Borrowed for the duration of the call. Not owned/stored.
    std::span<const guest_ea> other_function_entries;
    std::span<const FunctionExtentWindow> non_normal_windows;
};

struct FunctionExtent {
    guest_ea entry_ea = 0;                      // index 0; unchanged
    ModuleId module = 0;                        // index 1; unchanged
    std::vector<abi::CodeRange> normal_ranges;  // index 2; half-open, NormalBody
    bool complete = false;                      // index 3; true iff gaps is empty
    std::vector<FunctionTailTarget> tail_targets;  // appended after complete
    std::vector<FunctionExtentGap> gaps;           // appended; empty iff complete
    std::size_t reachable_instructions = 0;        // appended; diagnostic only
    // Proved switch jump-table sites (sorted by site_ea). A site listed here
    // does not produce an IndirectJmp gap and its unique case targets are part
    // of the recovered normal ranges.
    std::vector<SwitchTableFact> switch_tables;
};

// Recover the normal-code extent for `entry_ea` from `image`. See the file
// header for input/gap/failure semantics. `error` may be null.
bool recover_function_extent(const loader::PeImage& image, ModuleId module,
                             guest_ea entry_ea, const FunctionExtentInputs& inputs,
                             FunctionExtent* out, std::string* error);

}  // namespace age::engine::codegen
