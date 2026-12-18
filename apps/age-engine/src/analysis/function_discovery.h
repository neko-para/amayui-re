#pragma once

// Module 02 discovery, slices S2 (direct call/jmp target root candidates),
// S3 (address-taken code pointer candidates), and S6 (.lst function
// candidate / boundary hints).
//
// Design 02 §2.2.1 S2: "the targets of all direct `call rel32` / `jmp rel32`
// decoded by 03, when they land in an executable section". This slice is a
// probe-only, build-time discovery pass: it linearly decodes the raw-backed
// part of every executable section and records decoded direct `call` / `jmp`
// transfers whose target lands in an executable section. It does not build a
// CFG, does not decode function bodies from roots, does not resolve indirect
// targets, and does not classify thunks/wrappers.
//
// Explicitly OUT of the S2 slice:
//  - S1 PE entry/export roots (module 01 owns them);
//  - S3 address-taken immediates (implemented by the S3 section below),
//    S4 data tables/vtables/EH metadata;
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
#include <string_view>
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

// ---------------------------------------------------------------------------
// Slice S3: address-taken code pointer candidates (design 02 §2.2.1 S3,
// §2.2.3). Probe-only build-time discovery. It consumes module 01's parsed PE
// image and module 03's decoded instructions; it does not parse RTTI/EH
// metadata, resolve imports, prove dataflow, build a CFG, or decide function
// extents. No `.c`, `.lst`, EA, name, known-root, or hash input is consulted.

// Where the raw code address value was observed.
enum class AddressTakenSourceKind : u8 {
    // A decoded instruction operand with kind Imm, 32-bit encoding width and
    // not PC-relative (mov/push and any other immediate operand). Relative
    // branch displacements (call/jmp/jcc rel32) are never S3 values.
    CodeImmediate,
    // A decoded `lea` memory operand with no base/index and an absolute
    // displacement (e.g. `lea eax, [0x4E4BD0]`). Non-lea absolute memory
    // operands are data accesses, not address-taking, and are not recorded.
    CodeLeaAbsolute,
    // A 4-byte-aligned 32-bit word in a non-executable, raw-backed section.
    DataWord,
};

// Mechanical candidate classification (design 02 §2.2.3). It is deliberately
// incomplete: T-FNPTR is only assigned by the structural table rule below,
// T-DATA by the isolated-data-word rule, and code immediates stay Pending
// because function-pointer use requires 03 dataflow / 05 API prototypes /
// 08/11 context that this slice does not consume.
enum class AddressTakenClassification : u8 {
    T_FNPTR,  // run of >= 2 consecutive aligned code-pointer data words
    T_DATA,   // isolated data word; code_pointer_suspect, not an entry
    Pending,  // code immediate/lea whose function-pointer use is unproven
};

// Why a potential image address value was rejected. A value that falls outside
// the image is only counted (never stored as a rejected target);
// `OutsideImage` is retained for classification parity with S2 and is not
// emitted by this slice.
enum class AddressTakenRejection : u8 {
    OutsideImage,
    NotInSection,
    NotExecutable,
};

struct AddressTakenEvidence {
    AddressTakenSourceKind source_kind = AddressTakenSourceKind::CodeImmediate;
    // Classification of this evidence edge. A candidate's classification is
    // the strongest edge classification (T-FNPTR > Pending > T_DATA).
    AddressTakenClassification classification = AddressTakenClassification::Pending;
    bool source_is_code = true;
    guest_ea source_ea = 0;
    u32 source_rva = 0;
    u32 source_section_index = 0;
    std::string source_section_name;
    guest_ea target_ea = 0;
    u32 raw_value = 0;  // normalized 32-bit immediate/displacement/word
    std::string mnemonic;  // decoder spelling for code sources; empty for data
    u8 operand_index = 0;  // 0-based visible operand index for code sources
    u8 length = 0;
    std::array<u8, 15> bytes{};
    u8 byte_count = 0;
    // Data-word shape used by the structural T-FNPTR rule (0 for code sources).
    u32 data_run_length = 0;  // consecutive aligned code-pointer words
    guest_ea data_run_start_ea = 0;
};

// A distinct executable target (deduplicated by target EA) with every S3
// evidence edge seen. Classification is the strongest edge classification.
struct AddressTakenCandidate {
    guest_ea ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    AddressTakenClassification classification = AddressTakenClassification::Pending;
    std::vector<AddressTakenEvidence> evidence;
};

struct RejectedAddressTakenTarget {
    AddressTakenEvidence evidence;
    AddressTakenRejection reason = AddressTakenRejection::NotExecutable;
};

// Result of the S3 scan. Counters are read-only readings for the probe; they
// are not part of candidate identity.
struct AddressTakenDiscovery {
    std::vector<AddressTakenCandidate> candidates;  // ascending target EA
    std::vector<RejectedAddressTakenTarget> rejected;  // ascending source EA
    // Code pass (executable sections).
    std::size_t executable_sections_scanned = 0;
    std::size_t instructions_decoded = 0;
    std::size_t decode_failures = 0;
    std::size_t resync_bytes = 0;
    std::size_t code_immediate_operands = 0;
    std::size_t code_lea_absolute_operands = 0;
    std::size_t code_values_outside_image = 0;
    // Data pass (non-executable sections).
    std::size_t non_executable_sections_scanned = 0;
    std::size_t data_words_scanned = 0;
    std::size_t data_words_in_image = 0;
    std::size_t data_words_outside_image = 0;
    std::size_t data_words_resource_skipped = 0;
    // Edge outcomes.
    std::size_t accepted_edges = 0;
    std::size_t rejected_edges = 0;
    std::size_t rejected_outside_image = 0;
    std::size_t rejected_not_in_section = 0;
    std::size_t rejected_not_executable = 0;
    // Classification counters (accepted evidence edges).
    std::size_t fnptr_edges = 0;
    std::size_t data_edges = 0;
    std::size_t pending_edges = 0;
};

// Discover S3 address-taken code pointer candidates from an already parsed
// PE32 image. Both passes use the same raw-backed image visibility as module
// 01 (only min(vsize, raw_size) bytes; no virtual tail). The code pass
// linearly decodes every executable section from its first raw-backed byte and
// advances one byte after a decoder failure (counted), exactly like S2. The
// data pass scans 4-byte-aligned words of non-executable sections only;
// executable-section bytes are never swept as data (switch jump tables live
// there and are module 03's to classify). Words inside the PE resource
// directory (01's `resource_rva` / `resource_size`) are resource data, not
// function-pointer tables, and are skipped (counted in
// `data_words_resource_skipped`); resource bytes that happen to look like a
// pair of code addresses therefore do not become T-FNPTR.
//
// A value becomes a candidate only when its target EA maps to a section whose
// executable bit is set. Code immediates/lea values that target an image
// non-executable section or an image gap are recorded as rejected; values
// outside the image are counted (`code_values_outside_image`) and not stored.
// Data words that target an image non-executable section/gap are recorded as
// rejected; data words outside the image are ordinary data constants and are
// only counted. `rejected_outside_image` stays zero for S3; the reason enum
// retains OutsideImage for parity with S2 and any future refined scan.
//
// Data-word classification: a run of >= 2 consecutive aligned code-pointer
// words in one non-exec section is T-FNPTR (vtable / function-pointer table
// shape); an isolated word is T_DATA. This slice does not identify named
// CRT-init/atexit tables, RTTI COL ownership, API callbacks, or allocated
// objects: those need 01/05/08/11 context and remain unclassified. Code
// immediate/lea edges are always Pending. No mid-function/tail split is
// attempted; the target is just an EA.
//
// Null `out` is an error. On error `*out` is cleared and `*error` (if non-null)
// explains why; there is no partial result. `*error` is cleared on success.
bool discover_address_taken_targets(const loader::PeImage& image,
                                    AddressTakenDiscovery* out,
                                    std::string* error);


// ---------------------------------------------------------------------------
// Slice S6: `.lst` function candidates / boundary hints (design 02 §2.2.1 S6,
// §2.3, §2.5). Probe-only build-time discovery. The `.lst` text is a
// read-only corpus/IDA view, not a product input and not an ABI/function-table
// oracle. It contributes candidate starts and boundary hints only; every marker
// EA is re-validated against the PE image.
//
// Parsed markers: `proc near`, `COLLAPSED FUNCTION`, `START OF FUNCTION CHUNK`,
// `COLLAPSED CHUNK`, additional chunk-parent lines, chunk-end/endp marker EAs,
// and `loc_*` labels. A marker line must carry an 8-hex-digit EA after a
// `<segment>:` prefix; malformed marker lines are recorded as parse issues, not
// silently dropped.
//
// PE re-validation (design 02 §2.5): the EA must be inside the image, inside a
// section with IMAGE_SCN_MEM_EXECUTE, raw-backed by the loaded file bytes,
// decodable as one instruction at that EA, and a start EA in a linear decode
// sweep of that executable section (so an EA inside another instruction is not
// accepted). The sweep uses the same raw-backed span and one-byte resync as
// S2/S3.
//
// Disposition (design 02 §2.3):
//  - `proc near` / `COLLAPSED FUNCTION` -> EntryCandidate (still only a hint;
//    this slice does not own final entry/ABI/registration decisions);
//  - `START OF FUNCTION CHUNK` / `COLLAPSED CHUNK` -> ChunkHint, never a normal
//    entry by default (R-2/R-5: upgrade needs independent call/address-taken
//    evidence, which this slice does not invent);
//  - `loc_*` -> BoundaryHint, never a function entry.
// Names and parent names are diagnostic strings only and never select ABI or
// semantics. No `.c`, closure list, EA table, known-root list, or hash is
// consulted. `loc_*` jump-table/switch targets are not synthesized into
// entries: only actual `.lst` label lines become BoundaryHint records.
//
// Candidates are deduplicated by EA and keep every marker at that EA. A
// function-start marker and a chunk marker at the same EA are kept together and
// flagged `overlap_conflict`; duplicate function-start markers are flagged
// `duplicate_function_start`. These conflicts are reported, not resolved here.

enum class LstMarkerKind : u8 {
    ProcNear,
    CollapsedFunction,
    StartOfFunctionChunk,
    CollapsedChunk,
    LocationLabel,
};

enum class LstEntryDisposition : u8 {
    EntryCandidate,  // proc near / collapsed FUNCTION (hint, not final)
    ChunkHint,       // START/COLLAPSED CHUNK: non-callable chunk by default
    BoundaryHint,    // loc_* label: boundary only, not an entry
};

// How a declared `.lst` range hint was terminated. The range is a hint only;
// the PE/CFG (later slice) owns actual function extents.
enum class LstRangeEndKind : u8 {
    None,
    EndpMarker,          // `name endp`; end marker EA is the last instruction
    EndOfChunkMarker,    // `END OF FUNCTION CHUNK FOR name`
    CollapsedByteSize,   // `[NN BYTES: COLLAPSED ...]`
};

// Why a marker EA did not pass PE re-validation.
enum class LstRejectionReason : u8 {
    OutsideImage,
    NotInSection,
    NotExecutable,
    NotRawBacked,
    DecodeFailed,
    NotInstructionBoundary,
};

// Declared range hint from `.lst` (not a function extent). For marker-derived
// ends, `end_is_exclusive` is true only if the end marker instruction was
// decoded and its length added; otherwise `end_ea` is the end marker EA.
struct LstRangeHint {
    guest_ea start_ea = 0;
    guest_ea end_ea = 0;
    bool has_end = false;
    bool end_is_exclusive = false;
    LstRangeEndKind end_kind = LstRangeEndKind::None;
    u32 declared_byte_size = 0;
};

// One `.lst` marker line at a candidate EA. `source_line` is the trimmed
// listing line (evidence), `name` / `parent_names` are IDA labels only.
struct LstEvidence {
    LstMarkerKind kind = LstMarkerKind::ProcNear;
    guest_ea ea = 0;
    std::size_t line_no = 0;
    std::string source_line;
    std::string name;
    std::vector<std::string> parent_names;
    LstRangeHint range;
};

// PE re-validation details. For a rejected marker the fields stop becoming true
// at the failing check; `reason` is stored separately in LstRejectedMarker.
struct LstPeCheck {
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    bool in_image = false;
    bool in_section = false;
    bool executable_section = false;
    bool raw_backed = false;
    bool decodable = false;
    bool instruction_boundary = false;
    u8 instruction_length = 0;
    std::string mnemonic;
    std::array<u8, 15> bytes{};
    u8 byte_count = 0;
};

// A distinct PE-validated marker EA (deduplicated by EA) with every marker.
struct LstCandidate {
    guest_ea ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    LstMarkerKind strongest_kind = LstMarkerKind::ProcNear;
    LstEntryDisposition disposition = LstEntryDisposition::EntryCandidate;
    // True only for proc near / collapsed FUNCTION. False for chunks/loc.
    bool normal_entry_candidate = false;
    // True for chunks/loc: an independent call/address-taken/CFG hint is needed
    // before R-5 would even consider an entry. This slice supplies no such hint.
    bool upgrade_requires_peer_evidence = false;
    bool overlap_conflict = false;          // function start + chunk at same EA
    bool duplicate_function_start = false;  // >1 function-start marker at EA
    std::vector<LstEvidence> evidence;
    LstRangeHint range;  // copied from the strongest-kind evidence
    LstPeCheck pe;
};

// A `.lst` marker whose EA failed PE re-validation. Evidence and the partial PE
// check are preserved; nothing is silently dropped.
struct LstRejectedMarker {
    LstEvidence evidence;
    LstRejectionReason reason = LstRejectionReason::OutsideImage;
    LstPeCheck pe;
};

// A marker line that could not even yield an EA (malformed prefix/hex). Kept
// verbatim as a textual parse issue (not a candidate).
struct LstParseIssue {
    std::size_t line_no = 0;
    std::string source_line;
    std::string reason;
};

// Result of the S6 scan. Counters are read-only readings for the probe; they
// are not part of candidate identity.
struct LstCandidateDiscovery {
    std::vector<LstCandidate> candidates;  // ascending EA, PE-validated
    std::vector<LstRejectedMarker> rejected;  // asc EA, then line
    std::vector<LstParseIssue> parse_issues;  // asc line
    std::size_t lines_scanned = 0;
    std::size_t executable_sections_scanned = 0;
    std::size_t instruction_boundaries = 0;
    std::size_t proc_markers = 0;
    std::size_t collapsed_function_markers = 0;
    std::size_t start_chunk_markers = 0;
    std::size_t collapsed_chunk_markers = 0;
    std::size_t loc_label_markers = 0;
    std::size_t additional_parent_lines = 0;
    std::size_t end_chunk_lines = 0;
    std::size_t endp_lines = 0;
    std::size_t accepted_evidence = 0;
    std::size_t rejected_evidence = 0;
    std::size_t entry_candidates = 0;
    std::size_t chunk_hints = 0;
    std::size_t boundary_hints = 0;
    std::size_t overlap_conflicts = 0;
    std::size_t duplicate_function_starts = 0;
};

// Discover S6 `.lst` candidates/boundary hints from `.lst` text and an already
// parsed PE32 image. The text is consumed only for marker lines; names are
// recorded as evidence, never interpreted. Every accepted EA has been
// re-decoded from PE bytes and is an instruction boundary of the section's
// linear sweep. Chunks and `loc_*` labels are never normal entries here.
//
// Null `out` is an error. On error `*out` is cleared and `*error` (if non-null)
// explains why; there is no partial result. `*error` is cleared on success.
bool discover_lst_function_candidates(const loader::PeImage& image,
                                      std::string_view lst_text,
                                      LstCandidateDiscovery* out,
                                      std::string* error);

}  // namespace age::engine::analysis
