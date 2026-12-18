#pragma once

// Module 06 C++ EH + SEH4: FuncInfo metadata parsing first slice (E1/S0-1
// precursor, not E1/S0-1 complete).
//
// This slice consumes the 01 parsed PE image, the 03 decoder, and the
// `recognize_eh_patterns` manifest. From each accepted handler stub it reads
// the guest FuncInfo (magic 0x19930522), UnwindMap, TryBlockMap and
// HandlerType records, validating image/raw-backed/executable boundaries.
// It never reads `.c`, `.lst`, the AOT closure, EA tables, names, hashes or
// pins, and it does not modify the image.
//
// The manifest also carries candidate parent-function links: an accepted
// C++ EH standard/prologue-helper registration is scanned from its registered
// handler entry to an accepted handler stub. Those links are candidates for
// 02's future EH-window/ownership slice, not proven function entries or
// owners. It never infers a handler-import symbol name: if the 01 import table
// has no CxxFrameHandler-family name, the direct transfer target stays an
// unnamed guest EA.
//
// SEH4 frame candidates are listed separately from C++ EH FuncInfo parsing.
// This slice counts/records the recognition slice's accepted SEH4 prolog4 and
// inline frames but does not parse SEH4 scope-table records, filters, cleanups
// or the shared handler; that is the SEH4 metadata/T slice.
//
// Not produced here: EhFunctionPlan/FunctionPlan, FunctionEntry, ABI,
// FunctionTable, Stage 0 disposition, lowering, runtime, exception objects,
// ThrowInfo/CTA/CT, type_match, exception_ptr/PTD, SEH4 T/E6, product tables,
// or owner/parent proof.

#include <cstdint>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "eh/eh_recognition.h"
#include "loader/pe_image.h"

namespace age::engine::eh {

// Why a FuncInfo record could not be parsed. `None` means parsed. Every
// accepted handler stub's FuncInfo is retained in the manifest; a failed parse
// is a rejected record with this reason, never a silently dropped entry.
enum class EhMetadataRejection : u8 {
    None,
    FuncInfoOutsideImage,
    FuncInfoNotRawBacked,
    FuncInfoTruncated,
    FuncInfoMagicMismatch,
    FuncInfoBbtFlagsNotZero,
    UnsupportedIPMap,
    UnsupportedESTypeList,
    UnsupportedEHFlags,
    UnwindMapOutsideImage,
    UnwindMapNotRawBacked,
    UnwindMapTruncated,
    UnwindActionOutsideImage,
    UnwindActionNotExecutable,
    TryBlockMapOutsideImage,
    TryBlockMapNotRawBacked,
    TryBlockMapTruncated,
    TryBlockRangeInvalid,
    HandlerArrayOutsideImage,
    HandlerArrayNotRawBacked,
    HandlerArrayTruncated,
    HandlerAdjectivesUnsupported,
    HandlerTypeTypeDescOutsideImage,
    HandlerTypeTypeDescNotRawBacked,
    HandlerAddressOutsideImage,
    HandlerAddressNotExecutable,
};

const char* eh_metadata_rejection_name(EhMetadataRejection rejection) noexcept;

// One accepted handler stub linked to its FuncInfo. The transfer target is a
// guest EA diagnostic fact; no symbol name is invented when the 01 import
// table has no handler-family name. `resolved_via_import` and the import
// fields are copied from the recognition slice.
struct EhHandlerStubLink {
    guest_ea handler_stub_ea = 0;
    bool has_transfer_target = false;
    guest_ea transfer_target_ea = 0;
    bool resolved_via_import = false;
    bool has_import_slot = false;
    u32 import_slot_ea = 0;
    std::string import_dll;
    std::string import_symbol;
};

// One UnwindMap entry read from `{toState, action}`. `to_state` is a signed
// guest state value (observed -1 as the terminal state); it is recorded, not
// interpreted. `action_ea` is an executable guest EA when non-zero.
struct EhUnwindMapEntry {
    guest_ea funcinfo_ea = 0;
    u32 index = 0;
    std::int32_t to_state = 0;
    guest_ea action_ea = 0;
    bool action_executable = false;
};

// One TryBlockMap entry. `handler_array_ea` points to `n_catches` HandlerType
// records; the records themselves are emitted in `handlers`.
struct EhTryBlockRecord {
    guest_ea funcinfo_ea = 0;
    u32 index = 0;
    u32 try_low = 0;
    u32 try_high = 0;
    u32 catch_high = 0;
    u32 n_catches = 0;
    guest_ea handler_array_ea = 0;
};

// One HandlerType record. `type_descriptor_ea == 0` is the catch-all shape;
// otherwise it is the guest TypeDescriptor pointer. The TypeDescriptor name is
// not parsed in this slice.
struct EhHandlerRecord {
    guest_ea funcinfo_ea = 0;
    u32 try_block_index = 0;
    u32 handler_index = 0;
    guest_ea handler_type_ea = 0;
    u32 adjectives = 0;
    guest_ea type_descriptor_ea = 0;
    std::int32_t disp_catch_obj = 0;
    guest_ea address_of_handler_ea = 0;
    bool catch_all = false;
};

// One FuncInfo record. Fields are filled even when a later validation fails,
// so the rejection reason can be tied to the actual guest data. `parsed` is
// true only when the whole FuncInfo/UnwindMap/TryBlockMap/HandlerType graph
// validated; parsed records contribute entries to the flat manifest lists.
struct EhFuncInfoRecord {
    guest_ea funcinfo_ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;

    u32 magic = 0;
    u32 magic_number = 0;
    u32 bbt_flags = 0;
    u32 max_state = 0;
    guest_ea unwind_map_ea = 0;
    u32 n_try_blocks = 0;
    guest_ea try_block_map_ea = 0;
    u32 n_ip_map_entries = 0;
    guest_ea ip_to_state_map_ea = 0;
    guest_ea es_type_list_ea = 0;
    u32 eh_flags = 0;

    bool parsed = false;
    EhMetadataRejection rejection = EhMetadataRejection::None;
    std::string reason;
    std::vector<EhHandlerStubLink> handler_stubs;
};

// A candidate parent-function link derived from a recognized C++ EH
// registration shape. `registration_anchor_ea` is the recognition pattern
// anchor (push -1 site or prolog3 call site), not a function entry: 02 has not
// yet produced function windows/ownership. `registered_handler_ea` is the
// handler entry the prologue registered; `handler_stub_ea` is the accepted
// handler stub reached by scanning that entry body. `resolved` only says that
// scan succeeded.
struct EhOwnerCandidate {
    guest_ea funcinfo_ea = 0;
    guest_ea registration_anchor_ea = 0;
    guest_ea registered_handler_ea = 0;
    guest_ea handler_stub_ea = 0;
    EhPatternKind registration_kind = EhPatternKind::CppEhStandardPrologue;
    bool resolved = false;
    std::string reason;
};

// One accepted SEH4 frame candidate copied from the recognition slice. This is
// separate from C++ EH FuncInfo data; scope-table records are not parsed here.
struct EhSeh4FrameCandidate {
    guest_ea anchor_ea = 0;
    bool inline_frame = false;
    guest_ea scope_table_ea = 0;
    guest_ea handler_ea = 0;
};

// Result of metadata parsing. The lists are deterministic in ascending
// (funcinfo_ea, index), ascending owner registration anchor, and ascending
// SEH4 frame anchor order. Counters are read-only readings, not identities.
struct EhFuncInfoManifest {
    // One record per distinct FuncInfo EA referenced by an accepted handler
    // stub, ascending EA. Failed parses remain as rejected records.
    std::vector<EhFuncInfoRecord> func_infos;
    // Parsed entries only, ascending FuncInfo EA and wrapper index.
    std::vector<EhUnwindMapEntry> unwind_entries;
    std::vector<EhTryBlockRecord> try_blocks;
    std::vector<EhHandlerRecord> handlers;

    // Candidate owner links, one per accepted C++ EH registration candidate,
    // ascending registration anchor EA. Unresolved links remain present.
    std::vector<EhOwnerCandidate> owner_candidates;
    // Accepted handler stubs that had no funcinfo_ea in the input manifest.
    // Recognition never emits one today; retaining the EAs keeps the drop
    // visible if a future caller supplies a malformed manifest.
    std::vector<guest_ea> stubs_without_funcinfo;

    // SEH4 frames, separately from C++ EH. Only accepted recognition frames;
    // the rejected-frame count is carried in `seh4_prologue_rejected`.
    std::vector<EhSeh4FrameCandidate> seh4_frames;

    // Handler-stub recognition accounting (all read-only from the input
    // recognition manifest; every signature site is accounted for).
    std::size_t handler_stub_signature_sites = 0;
    std::size_t handler_stub_accepted = 0;
    std::size_t handler_stub_uncertain = 0;
    std::size_t handler_stub_rejected = 0;

    std::size_t func_infos_parsed = 0;
    std::size_t func_infos_rejected = 0;
    std::size_t func_infos_with_try_blocks = 0;
    std::size_t cleanup_only_func_infos = 0;
    std::size_t func_infos_with_multiple_handler_stubs = 0;
    std::size_t eh_flags_zero_func_infos = 0;
    std::size_t eh_flags_one_func_infos = 0;

    std::size_t unwind_entries_total = 0;
    std::size_t unwind_entries_with_action = 0;
    std::size_t distinct_unwind_action_eas = 0;

    std::size_t try_blocks_total = 0;
    std::size_t handlers_total = 0;
    std::size_t catch_all_handlers = 0;
    std::size_t typed_handlers = 0;

    // Owner candidate accounting. "parsed try/cleanup" only counts resolved
    // candidates whose FuncInfo record parsed; unresolved and rejected-FuncInfo
    // candidates are not folded into those two buckets.
    std::size_t owner_candidates_total = 0;
    std::size_t owner_candidates_resolved = 0;
    std::size_t owner_candidates_unresolved = 0;
    std::size_t owner_candidates_on_try_func_infos = 0;
    std::size_t owner_candidates_on_cleanup_only_func_infos = 0;
    std::size_t owner_candidates_on_rejected_func_infos = 0;
    std::size_t shared_func_infos_multiple_owners = 0;
    std::size_t owners_on_shared_func_infos = 0;
    std::size_t max_owners_per_funcinfo = 0;

    // SEH4 frame accounting, separate from all C++ EH counts above.
    std::size_t seh4_prolog4_frames = 0;
    std::size_t seh4_inline_frames = 0;
    std::size_t seh4_total_frames = 0;
    std::size_t seh4_prologue_rejected = 0;
};

// Parse FuncInfo/TryBlockMap/HandlerType/UnwindMap metadata for accepted
// handler stubs in `recognition`, and derive separate SEH4 frame counts and
// candidate owner links.
//
// Null `out` is an error. On an error `*out` is cleared and `*error` (if
// non-null) explains why; there is no partial result. `*error` is cleared on
// success. Per-FuncInfo validation failures are not function errors: they are
// rejected manifest records with reasons. The image and recognition manifest
// are only read; no code is generated, lowered, or executed.
bool parse_eh_metadata(const loader::PeImage& image,
                       const EhRecognitionManifest& recognition,
                       EhFuncInfoManifest* out, std::string* error);

}  // namespace age::engine::eh
