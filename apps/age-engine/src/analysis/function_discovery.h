#pragma once

// Module 02 discovery, slice S2: direct call/jmp target root candidates.
//
// Design 02 §2.2.1 S2: "the targets of all direct `call rel32` / `jmp rel32`
// decoded by 03, when they land in an executable section". This slice is a
// probe-only, build-time discovery pass: it linearly decodes the raw-backed
// part of every executable section and records decoded direct `call` / `jmp`
// transfers whose target lands in an executable section. It does not build a
// CFG, does not decode function bodies from roots, does not resolve indirect
// targets, and does not classify thunks/wrappers.
//
// Explicitly OUT of this slice:
//  - S1 PE entry/export roots (module 01 owns them);
//  - S3 address-taken immediates, S4 data tables/vtables/EH metadata;
//  - S5 API registration, S6 .lst hints, S7 non-proc blocks, S8 tail/thunk
//    chains;
//  - executable-vs-data classification of targets beyond the PE section
//    permission bit; function extents; ABI inference; ModuleFnDesc
//    registration; FunctionTable insertion; invoker/address-taken runtime
//    paths.
// It reads only the PE image bytes already parsed by module 01. No `.c`,
// `.lst`, probe seed, EA table, hash, pin, or name is consulted. Every
// candidate and every piece of evidence is anchored by guest EA and the
// decoded instruction bytes.
//
// The scan is per-section linear from the first raw byte of the section, not
// a root-driven CFG walk. Embedded data inside an executable section can
// therefore yield a decoded-for-target candidate; such a target is a
// candidate, not a confirmed function. Likewise, `jmp` short/near and direct
// `call` are recorded, but a `jmp` target is not guessed to be a thunk. Future
// slices (S6/S8, CFG, function extents) are expected to confirm/reject these
// candidates. This API is not the final product function discovery.

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "loader/pe_image.h"

namespace age::engine::analysis {

// Kind of the decoded direct transfer that produced an evidence edge.
// Direct `jmp` includes the 8-bit short form (EB rel8), the 32-bit near form
// (E9 rel32), and the 16-bit operand-size near form when the decoder produces
// one. Conditional branches (jcc) are never a root produce (design 02 §2.2.1
// S2); indirect `call`/`jmp` are not direct transfers. `Thunk` is deliberately
// not a value here: thunk/alias classification is S8 and is not done in this
// slice.
enum class DirectBranchKind : u8 {
    Call,
    Jmp,
};

// Why a decoded direct transfer target was not emitted as a candidate.
// These records keep the rejected edges visible for verification instead of
// silently dropping them.
enum class TargetRejection : u8 {
    // The target EA is outside image_base .. image_base + SizeOfImage
    // (including wraparound) or is below image_base.
    OutsideImage,
    // The target RVA is inside the image but no section covers it.
    NotInSection,
    // The target RVA lies in a section whose IMAGE_SCN_MEM_EXECUTE is clear.
    NotExecutable,
};

// One decoded instruction that is a direct `call` or direct `jmp`, including
// the target it computes. `bytes`/`byte_count` are the decoded instruction's
// actual bytes (length <= 15); they are evidence, not a decoding input.
struct DirectBranchEvidence {
    DirectBranchKind kind = DirectBranchKind::Call;
    guest_ea source_ea = 0;
    u32 source_rva = 0;
    u32 source_section_index = 0;
    std::string source_section_name;
    guest_ea target_ea = 0;
    std::string mnemonic;  // decoder diagnostic spelling ("call"/"jmp")
    u8 length = 0;
    std::array<u8, 15> bytes{};
    u8 byte_count = 0;
};

// A distinct executable target (deduplicated by target EA) with every direct
// evidence edge seen. `rva`, `section_index`, and `section_name` describe where
// the target lands; the target is executable by construction (see
// TargetRejection for edges that did not qualify).
struct FunctionRootCandidate {
    guest_ea ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    std::vector<DirectBranchEvidence> evidence;
};

// A direct transfer edge whose target was rejected before candidate
// construction, with the mechanical reason. Evidence/counters are preserved
// so a test can prove the target filter is live.
struct RejectedDirectTarget {
    DirectBranchEvidence evidence;
    TargetRejection reason = TargetRejection::OutsideImage;
};

// Result of the S2 scan. Counters are read-only readings for the probe; they
// are not part of root identity.
struct DirectCallRootDiscovery {
    std::vector<FunctionRootCandidate> candidates;  // ascending target EA
    std::vector<RejectedDirectTarget> rejected;     // ascending source EA
    std::size_t executable_sections_scanned = 0;
    std::size_t instructions_decoded = 0;
    std::size_t decode_failures = 0;
    std::size_t resync_bytes = 0;
    std::size_t direct_call_sites = 0;
    std::size_t direct_jmp_sites = 0;
    std::size_t accepted_edges = 0;
    std::size_t rejected_edges = 0;
};

// Discover S2 direct call/jmp target candidates from an already parsed PE32
// image. Only the raw-backed span of executable sections is decoded; the
// scan linearly decodes from the first byte of each such span and advances one
// byte after a decoder failure (the rejected byte is counted in
// `decode_failures`/`resync_bytes`). Each successful decode advances by the
// decoded instruction length, so bytes inside an instruction are not treated
// as instruction starts.
//
// The target is emitted as a candidate only if:
//  - the instruction is a decoded direct `call` or direct `jmp`;
//  - the target EA maps to a section whose executable bit is set.
// Candidates are deduplicated by target EA, preserving all evidence edges.
// Conditional branches, indirect branches, `ret`, and all other instructions
// never produce candidates.
//
// Null `out` is an error. On error `*out` is cleared and `*error` (if non-null)
// explains why; there is no partial result. `*error` is cleared on success.
// The returned references point into `image`'s sections only through copied
// strings, so the result does not require the image's section vector to
// outlive it (the scan itself uses `image` only during the call).
bool discover_direct_call_jmp_targets(const loader::PeImage& image,
                                      DirectCallRootDiscovery* out,
                                      std::string* error);

}  // namespace age::engine::analysis
