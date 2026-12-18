#pragma once

// Module 06 C++ EH + SEH4: SEH4 scope-table metadata first slice (E1/S0-1
// precursor, not E1/S0-1 complete).
//
// This slice consumes the 01 parsed PE image, the `recognize_eh_patterns`
// manifest, and optionally the `parse_eh_metadata` manifest. For every accepted
// SEH4 frame it reads the guest scope table referenced by the prolog4/inline
// shape:
//
//   header: 4 cookie dwords {GSCookieOffset, GSCookieXOROffset,
//                            EHCookieOffset, EHCookieXOROffset}
//   record: {EnclosingLevel, FilterFunc, HandlerFunc} x N
//
// The SEH4 scope table has no magic field and no explicit record count. The
// record count is inferred by validating records from index 0 until the first
// record-shaped entry whose fields are structurally invalid. That inference is
// recorded explicitly (`Seh4ScopeCountBasis`, `Seh4ScopeTerminator`) and never
// silently hides the terminator. Record validation mirrors the shared guest
// handler's index use: EnclosingLevel is -2 (terminal) or an earlier record
// index, FilterFunc is 0 (cleanup shape) or an executable guest EA, and
// HandlerFunc is an executable guest EA. Header cookie fields are preserved as
// raw data and are not range-checked here: their frame-relative meaning needs
// the frame extent, which this slice does not derive.
//
// The input is the 01 PE image (`PeImage`) plus the 06 recognition/metadata
// manifests. It never reads `.c`, `.lst`, the AOT closure, EA tables, names,
// hashes, pins, 02 ownership, CFG/state, or any file besides the parsed PE. It
// does not modify the image.
//
// This is NOT an EhFunctionPlan/FunctionPlan, FunctionEntry, ABI,
// FunctionTable, Stage 0 disposition, lowering plan, SEH4 T route/E6, filter
// execution, handler dispatch, throw_selected, C++ EH FuncInfo parsing (that is
// eh_metadata.h), runtime, 07/08/10/11, or product manifest. It does not name
// the shared handler and does not invent a handler-import symbol. It does not
// recover SEH4 state writes or scope ranges; `state` is absent on purpose.

#include <cstdint>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "loader/pe_image.h"

namespace age::engine::eh {

enum class Seh4ScopeFrameKind : u8 {
    PrologueHelper,
    Inline,
};

const char* seh4_scope_frame_kind_name(Seh4ScopeFrameKind kind) noexcept;

enum class Seh4ScopeStatus : u8 {
    // The table header and at least one record validated; the record count is
    // the validated prefix before the first invalid record-shaped entry.
    Parsed,
    // The frame/table is retained but its record count or evidence is not
    // fully established (truncated raw bytes, record cap, missing cross-check
    // evidence, or conflicting evidence).
    Uncertain,
    // The table or frame failed a mechanical check. The frame is retained so
    // the failure is visible, never silently dropped.
    Rejected,
};

const char* seh4_scope_status_name(Seh4ScopeStatus status) noexcept;

// Why a table/frame/record was rejected or why the scan stopped. Frame-level
// evidence codes are used only when no more specific table/record code applies.
enum class Seh4ScopeRejection : u8 {
    None,
    FrameEvidenceMismatch,
    FrameMissingRecognitionEvidence,
    FrameMissingMetadataEvidence,
    FrameScopeTableMissing,
    FrameHandlerMissing,
    FrameHandlerOutsideImage,
    FrameHandlerNotExecutable,
    ScopeTableOutsideImage,
    ScopeTableNotInSection,
    ScopeTableNotRawBacked,
    ScopeTableUnaligned,
    ScopeTableHeaderTruncated,
    ScopeRecordTruncated,
    ScopeRecordEnclosingInvalid,
    ScopeRecordFilterOutsideImage,
    ScopeRecordFilterNotExecutable,
    ScopeRecordHandlerMissing,
    ScopeRecordHandlerOutsideImage,
    ScopeRecordHandlerNotExecutable,
    ScopeRecordLimitReached,
};

const char* seh4_scope_rejection_name(
    Seh4ScopeRejection rejection) noexcept;

// How the record count was obtained. A SEH4 scope table has no explicit count.
enum class Seh4ScopeCountBasis : u8 {
    NotParsed,
    // At least one valid record, then the first invalid record-shaped entry.
    ValidatedPrefixUntilInvalid,
    // Raw-backed bytes ended before the next record could be read.
    RecordTruncated,
    // The structural record cap was reached without an invalid terminator.
    LimitReached,
};

const char* seh4_scope_count_basis_name(Seh4ScopeCountBasis basis) noexcept;

// The four-dword scope-table header. Values are signed frame-relative cookie
// offsets in the guest handler's use; only the raw data is validated here.
struct Seh4ScopeHeader {
    u32 raw[4] = {0, 0, 0, 0};
    std::int32_t gs_cookie_offset = 0;
    std::int32_t gs_cookie_xor_offset = 0;
    std::int32_t eh_cookie_offset = 0;
    std::int32_t eh_cookie_xor_offset = 0;
};

struct Seh4ScopeRecord {
    guest_ea scope_table_ea = 0;
    guest_ea record_ea = 0;
    u32 index = 0;
    std::int32_t enclosing_level = 0;
    bool enclosing_terminal = false;  // EnclosingLevel == -2 (handler loop end)
    guest_ea filter_ea = 0;
    guest_ea handler_ea = 0;
    bool filter_present = false;      // FilterFunc != 0 (filtered shape)
    bool filter_executable = false;
    bool handler_executable = false;
    // 1 + depth of the enclosing record; terminal records have depth 1.
    u32 depth = 0;
};

// Evidence for the record-shaped entry that stopped the validated prefix. It
// is not part of the table's records; it is retained so the inferred count can
// be audited. `rejection` is the first failed structural check.
struct Seh4ScopeTerminator {
    bool present = false;
    guest_ea record_ea = 0;
    u32 index = 0;
    std::int32_t raw_enclosing_level = 0;
    guest_ea raw_filter_ea = 0;
    guest_ea raw_handler_ea = 0;
    Seh4ScopeRejection rejection = Seh4ScopeRejection::None;
    std::string reason;
};

// One deduplicated scope table (by table EA). Multiple frames may reference
// the same table; `frame_anchors` retains every such frame.
struct Seh4ScopeTable {
    guest_ea scope_table_ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;

    Seh4ScopeStatus status = Seh4ScopeStatus::Rejected;
    Seh4ScopeRejection rejection = Seh4ScopeRejection::None;
    std::string reason;
    Seh4ScopeCountBasis count_basis = Seh4ScopeCountBasis::NotParsed;

    bool header_valid = false;
    Seh4ScopeHeader header;

    // Validated prefix only, ascending record index.
    std::vector<Seh4ScopeRecord> records;
    u32 record_count = 0;
    u32 filtered_count = 0;  // FilterFunc != 0
    u32 cleanup_count = 0;   // FilterFunc == 0 (cleanup shape)
    u32 max_depth = 0;
    Seh4ScopeTerminator terminator;

    // Every frame anchor that references this table, ascending, deduplicated.
    std::vector<guest_ea> frame_anchors;
};

// One recognized SEH4 frame, deduplicated by anchor EA (multi-evidence merged).
// A rejected/uncertain frame stays in the manifest; its table is parsed when
// the table pointer is usable.
struct Seh4ScopeFrame {
    guest_ea anchor_ea = 0;
    Seh4ScopeFrameKind kind = Seh4ScopeFrameKind::PrologueHelper;
    bool inline_frame = false;
    guest_ea scope_table_ea = 0;
    guest_ea handler_ea = 0;

    bool has_recognition_evidence = false;
    bool has_metadata_evidence = false;

    Seh4ScopeStatus status = Seh4ScopeStatus::Rejected;
    Seh4ScopeRejection rejection = Seh4ScopeRejection::None;
    std::string reason;

    bool has_table = false;
    u32 table_index = 0;  // index into Seh4ScopeManifest::tables

    u32 record_count = 0;
    u32 filtered_count = 0;
    u32 cleanup_count = 0;
    u32 max_depth = 0;
    // Ascending record order. Nonzero FilterFunc EAs and FilterFunc==0 handler
    // EAs respectively.
    std::vector<guest_ea> filter_eas;
    std::vector<guest_ea> cleanup_eas;
};

// Result of SEH4 scope parsing. Frames are ascending anchor; tables are
// ascending table EA. Counters are read-only readings, not identities.
struct Seh4ScopeManifest {
    std::vector<Seh4ScopeFrame> frames;
    std::vector<Seh4ScopeTable> tables;

    std::size_t frames_total = 0;
    std::size_t frames_prolog4 = 0;
    std::size_t frames_inline = 0;
    std::size_t frames_parsed = 0;
    std::size_t frames_uncertain = 0;
    std::size_t frames_rejected = 0;

    std::size_t tables_total = 0;
    std::size_t tables_parsed = 0;
    std::size_t tables_uncertain = 0;
    std::size_t tables_rejected = 0;
    std::size_t tables_with_no_records = 0;
    std::size_t shared_scope_tables = 0;
    std::size_t frames_on_shared_scope_tables = 0;

    // Unique-table record totals (shared tables counted once).
    std::size_t records_total = 0;
    std::size_t filtered_records = 0;
    std::size_t cleanup_records = 0;
    std::size_t max_depth = 0;

    std::size_t frames_with_filter_records = 0;
    std::size_t frames_with_cleanup_records = 0;
    std::size_t frames_filter_only = 0;
    std::size_t frames_cleanup_only = 0;
    std::size_t frames_mixed = 0;
    std::size_t frames_with_no_records = 0;

    // Input/evidence accounting. Recognition frames are the primary input;
    // metadata frames are an optional cross-check.
    std::size_t recognition_input_frames = 0;
    std::size_t metadata_input_frames = 0;
    std::size_t frames_with_recognition_evidence = 0;
    std::size_t frames_with_metadata_evidence = 0;
    std::size_t frames_missing_recognition_evidence = 0;
    std::size_t frames_missing_metadata_evidence = 0;
    std::size_t frame_evidence_mismatches = 0;
    std::size_t duplicate_frame_evidence_merged = 0;
    std::size_t frames_missing_scope_table = 0;
    std::size_t input_seh4_prologue_rejected = 0;
};

// Parse SEH4 scope tables for the accepted SEH4 frames.
//
// Frame set:
//   - `recognition` accepted `Seh4PrologueHelperCall` / `Seh4InlinePrologue`
//     candidates are the primary frames;
//   - when `metadata` is non-null, its `seh4_frames` enter the same union and
//     are cross-checked. Frames present in only one manifest are retained and
//     marked uncertain with the missing-evidence reason. A field mismatch is
//     retained and marked uncertain with both facts in the reason.
//
// Null `out` is an error. On an error `*out` is cleared and `*error` (if
// non-null) explains why; there is no partial result. Per-frame/table failures
// are manifest records with reasons, not function errors. The image and input
// manifests are only read; no code is generated, lowered, or executed.
bool parse_seh4_scopes(const loader::PeImage& image,
                       const EhRecognitionManifest& recognition,
                       const EhFuncInfoManifest* metadata,
                       Seh4ScopeManifest* out, std::string* error);

}  // namespace age::engine::eh
