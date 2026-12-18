// Module 02 discovery slice S6 probe: .lst function candidates / boundary hints.
//
// Synthetic part: builds a minimal PE32 fixture plus a matching .lst text and
// asserts the S6 rules: proc near / COLLAPSED FUNCTION are entry candidates;
// START OF FUNCTION CHUNK / COLLAPSED CHUNK are chunk hints only; loc_* labels
// are boundary hints only; every marker EA is re-validated against PE bytes
// (executable section, raw-backed bytes, decodable instruction, instruction
// boundary in a linear sweep); malformed marker EAs become parse issues;
// overlap conflicts are kept and flagged; jump-table/switch target syntax does
// not synthesize entries.
//
// Real part: reads the real AGE asset, its .lst view and closure.txt, runs S2,
// S3 and S6 separately, compares the deduplicated union with closure.txt (a
// component root list, not a full function table) and prints historical checks.
// Known roots / closure entries are verification inputs only; the discovery
// API never sees them and has no EA/name/byte special cases.
//
// This probe does NOT implement ABI inference, registration, FunctionTable,
// invokers, S1/S4/S5/S7/S8, CFG, function extents, mid-function/tail splitting,
// or product discovery. Chunk/funclet and loc hints are never normal entries.
//
// Usage: age_engine_02_lst_candidates_probe [<AGE.EXE-path> <AGE.lst-path>
//                                            [<closure.txt>]]

#include "analysis/function_discovery.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace analysis = age::engine::analysis;
namespace loader = age::engine::loader;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using analysis::LstCandidate;
using analysis::LstCandidateDiscovery;
using analysis::LstEntryDisposition;
using analysis::LstEvidence;
using analysis::LstMarkerKind;
using analysis::LstParseIssue;
using analysis::LstPeCheck;
using analysis::LstRangeEndKind;
using analysis::LstRejectedMarker;
using analysis::LstRejectionReason;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

const char* marker_kind_name(LstMarkerKind kind) {
    switch (kind) {
        case LstMarkerKind::ProcNear: return "proc-near";
        case LstMarkerKind::CollapsedFunction: return "collapsed-function";
        case LstMarkerKind::StartOfFunctionChunk: return "start-chunk";
        case LstMarkerKind::CollapsedChunk: return "collapsed-chunk";
        case LstMarkerKind::LocationLabel: return "loc-label";
    }
    return "?";
}

const char* disposition_name(LstEntryDisposition disposition) {
    switch (disposition) {
        case LstEntryDisposition::EntryCandidate: return "entry-candidate";
        case LstEntryDisposition::ChunkHint: return "chunk-hint";
        case LstEntryDisposition::BoundaryHint: return "boundary-hint";
    }
    return "?";
}

const char* rejection_name(LstRejectionReason reason) {
    switch (reason) {
        case LstRejectionReason::OutsideImage: return "outside-image";
        case LstRejectionReason::NotInSection: return "not-in-section";
        case LstRejectionReason::NotExecutable: return "not-executable";
        case LstRejectionReason::NotRawBacked: return "not-raw-backed";
        case LstRejectionReason::DecodeFailed: return "decode-failed";
        case LstRejectionReason::NotInstructionBoundary:
            return "not-instruction-boundary";
    }
    return "?";
}

const char* range_end_name(LstRangeEndKind kind) {
    switch (kind) {
        case LstRangeEndKind::None: return "none";
        case LstRangeEndKind::EndpMarker: return "endp";
        case LstRangeEndKind::EndOfChunkMarker: return "end-of-chunk";
        case LstRangeEndKind::CollapsedByteSize: return "collapsed-bytes";
    }
    return "?";
}

const LstCandidate* find_candidate(const LstCandidateDiscovery& result,
                                   guest_ea ea) {
    for (const LstCandidate& candidate : result.candidates) {
        if (candidate.ea == ea) {
            return &candidate;
        }
    }
    return nullptr;
}

const LstRejectedMarker* find_rejected(const LstCandidateDiscovery& result,
                                       guest_ea ea) {
    for (const LstRejectedMarker& rejected : result.rejected) {
        if (rejected.evidence.ea == ea) {
            return &rejected;
        }
    }
    return nullptr;
}

void print_evidence(const LstEvidence& evidence) {
    std::printf("  line=%zu kind=%s ea=0x%08X name=\"%s\" range=[0x%08X,0x%08X) "
                "end=%s%s",
                evidence.line_no, marker_kind_name(evidence.kind),
                static_cast<unsigned>(evidence.ea), evidence.name.c_str(),
                static_cast<unsigned>(evidence.range.start_ea),
                static_cast<unsigned>(evidence.range.end_ea),
                range_end_name(evidence.range.end_kind),
                evidence.range.has_end
                    ? (evidence.range.end_is_exclusive ? "" : " (marker)")
                    : " (none)");
    if (!evidence.parent_names.empty()) {
        std::printf(" parents=");
        for (std::size_t i = 0; i < evidence.parent_names.size(); ++i) {
            std::printf("%s%s", i == 0 ? "" : ",",
                        evidence.parent_names[i].c_str());
        }
    }
    std::printf("\n");
}

void print_candidate(const LstCandidate& candidate) {
    std::printf(
        "[s6-candidate] ea=0x%08X rva=0x%X section=%s kind=%s disposition=%s "
        "entry=%s peer=%s overlap=%s duplicate_fn=%s evidence=%zu "
        "range=[0x%08X,0x%08X) end=%s\n",
        static_cast<unsigned>(candidate.ea),
        static_cast<unsigned>(candidate.rva), candidate.section_name.c_str(),
        marker_kind_name(candidate.strongest_kind),
        disposition_name(candidate.disposition),
        candidate.normal_entry_candidate ? "yes" : "no",
        candidate.upgrade_requires_peer_evidence ? "yes" : "no",
        candidate.overlap_conflict ? "yes" : "no",
        candidate.duplicate_function_start ? "yes" : "no",
        candidate.evidence.size(),
        static_cast<unsigned>(candidate.range.start_ea),
        static_cast<unsigned>(candidate.range.end_ea),
        range_end_name(candidate.range.end_kind));
    for (const LstEvidence& evidence : candidate.evidence) {
        print_evidence(evidence);
    }
}

void print_rejected(const LstRejectedMarker& rejected) {
    std::printf(
        "[s6-rejected] ea=0x%08X reason=%s in_image=%d in_section=%d "
        "exec=%d raw=%d decode=%d boundary=%d line=%zu\n",
        static_cast<unsigned>(rejected.evidence.ea),
        rejection_name(rejected.reason), rejected.pe.in_image ? 1 : 0,
        rejected.pe.in_section ? 1 : 0,
        rejected.pe.executable_section ? 1 : 0,
        rejected.pe.raw_backed ? 1 : 0, rejected.pe.decodable ? 1 : 0,
        rejected.pe.instruction_boundary ? 1 : 0,
        rejected.evidence.line_no);
    print_evidence(rejected.evidence);
}

// ---------------------------------------------------------------------------
// Synthetic fixture

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;  // 0x178
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextVSize = 0x400;
constexpr u32 kTextRawSize = 0x300;
constexpr u32 kDataRawOffset = 0x800;
constexpr u32 kDataRva = 0x2000;
constexpr u32 kDataSize = 0x200;
constexpr u32 kFileSize = 0xC00;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kEntryRva = 0x1000;
constexpr u8 kNop = 0x90;

void put_u16(std::vector<u8>& bytes, std::size_t offset, u16 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
}

void put_u32(std::vector<u8>& bytes, std::size_t offset, u32 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
    bytes[offset + 2] = static_cast<u8>((value >> 16) & 0xffu);
    bytes[offset + 3] = static_cast<u8>((value >> 24) & 0xffu);
}

void put_section_header(std::vector<u8>& bytes, u32 index, const char* name,
                        u32 vsize, u32 va, u32 raw_size, u32 raw_offset,
                        u32 characteristics) {
    const std::size_t offset =
        kSectionTableOffset + static_cast<std::size_t>(index) * 40u;
    std::memcpy(bytes.data() + offset, name, std::strlen(name));
    put_u32(bytes, offset + 8, vsize);
    put_u32(bytes, offset + 12, va);
    put_u32(bytes, offset + 16, raw_size);
    put_u32(bytes, offset + 20, raw_offset);
    put_u32(bytes, offset + 36, characteristics);
}

void put_code(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& code) {
    const std::size_t offset =
        kTextRawOffset + static_cast<std::size_t>(rva - kTextRva);
    std::copy(code.begin(), code.end(), bytes.begin() + offset);
}

std::vector<u8> make_fixture_pe() {
    std::vector<u8> bytes(kFileSize, 0);

    bytes[0] = 'M';
    bytes[1] = 'Z';
    put_u32(bytes, 0x3C, kPeOffset);
    bytes[kPeOffset + 0] = 'P';
    bytes[kPeOffset + 1] = 'E';
    put_u16(bytes, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
    put_u16(bytes, kPeOffset + 6, 2);       // NumberOfSections
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, 0x0102);  // EXECUTABLE_IMAGE | 32BIT_MACHINE

    put_u16(bytes, kOptionalOffset + 0, 0x010B);  // PE32
    put_u32(bytes, kOptionalOffset + 16, kEntryRva);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, 0x1000);  // SectionAlignment
    put_u32(bytes, kOptionalOffset + 36, 0x200);   // FileAlignment
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u32(bytes, kOptionalOffset + 72, 0x100000);  // SizeOfStackReserve
    put_u32(bytes, kOptionalOffset + 92, 16);        // NumberOfRvaAndSizes

    put_section_header(bytes, 0, ".text", kTextVSize, kTextRva, kTextRawSize,
                       kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".data", kDataSize, kDataRva, kDataSize,
                       kDataRawOffset, 0x40000040);

    std::fill(bytes.begin() + kTextRawOffset,
              bytes.begin() + kTextRawOffset + kTextRawSize, kNop);
    std::fill(bytes.begin() + kDataRawOffset,
              bytes.begin() + kDataRawOffset + kDataSize, static_cast<u8>(0));

    // 0x401000: push ebp; mov ebp, esp; pop ebp; ret. The endp marker in .lst
    // is at 0x401004 (the ret), so the exclusive range hint is 0x401005.
    put_code(bytes, 0x1000, {0x55, 0x8B, 0xEC, 0x5D, 0xC3});
    // 0x401022: ret; the chunk-end marker is at this EA.
    put_code(bytes, 0x1022, {0xC3});
    // 0x401070: call rel32 (5 bytes). 0x401071 is inside this instruction and
    // decodes successfully on its own, but is not a boundary of the sweep.
    put_code(bytes, 0x1070, {0xE8, 0x00, 0x00, 0x00, 0x00});
    // 0x4012FF: last raw-backed byte, an incomplete call opcode (needs 5
    // bytes). Decoding at this EA fails.
    put_code(bytes, 0x12FF, {0xE8});

    return bytes;
}

const char kFixtureLst[] =
    ".text:00401000 sub_401000 proc near\n"
    ".text:00401004 sub_401000 endp\n"
    ".text:00401010 ; [00000002 BYTES: COLLAPSED FUNCTION coll_401010. PRESS CTRL-NUMPAD+ TO EXPAND]\n"
    ".text:00401020 ; START OF FUNCTION CHUNK FOR sub_401000\n"
    ".text:00401020 ;   ADDITIONAL PARENT FUNCTION sub_401200\n"
    ".text:00401022 ; END OF FUNCTION CHUNK FOR sub_401000\n"
    ".text:00401030 ; [00000002 BYTES: COLLAPSED CHUNK OF FUNCTION sub_401000. PRESS CTRL-NUMPAD+ TO EXPAND]\n"
    ".text:00401040 loc_401040:\n"
    ".text:00401041 jmp loc_401041\n"
    ".text:00401042 jpt_401042 dd offset loc_401043\n"
    ".text:00401050 sub_401050 proc near\n"
    ".text:00401050 ; START OF FUNCTION CHUNK FOR sub_401000\n"
    ".text:00401052 ; END OF FUNCTION CHUNK FOR sub_401000\n"
    ".data:00402000 sub_402000 proc near\n"
    ".text:00404000 sub_404000 proc near\n"
    ".text:00401500 sub_401500 proc near\n"
    ".text:00401380 sub_401380 proc near\n"
    ".text:004012FF sub_4012FF proc near\n"
    ".text:00401071 sub_401071 proc near\n"
    ".text:ZZZZZZZZ sub_badhex proc near\n"
    ".text:1234 sub_shorthex proc near\n"
    "no_prefix sub_noprefix proc near\n";

void test_synthetic() {
    const std::vector<u8> bytes = make_fixture_pe();
    loader::PeImage image;
    std::string error;
    CHECK(loader::parse_pe_image(bytes, image, &error));

    LstCandidateDiscovery result;
    CHECK(analysis::discover_lst_function_candidates(
        image, kFixtureLst, &result, &error));

    // Only the six PE-valid marker EAs become candidates.
    CHECK(result.candidates.size() == 6);
    std::printf(
        "[synthetic] lines=%zu proc=%zu collapsed_fn=%zu start_chunk=%zu "
        "collapsed_chunk=%zu loc=%zu add_parent=%zu end_chunk=%zu endp=%zu "
        "accepted=%zu rejected=%zu parse_issues=%zu entry=%zu chunk_hints=%zu "
        "boundary_hints=%zu overlap=%zu boundaries=%zu\n",
        result.lines_scanned, result.proc_markers,
        result.collapsed_function_markers, result.start_chunk_markers,
        result.collapsed_chunk_markers, result.loc_label_markers,
        result.additional_parent_lines, result.end_chunk_lines,
        result.endp_lines, result.accepted_evidence, result.rejected_evidence,
        result.parse_issues.size(), result.entry_candidates,
        result.chunk_hints, result.boundary_hints,
        result.overlap_conflicts, result.instruction_boundaries);

    // proc near: PE-valid entry candidate, endp range hint computed by
    // decoding the last instruction (ret at 0x401004 -> end 0x401005).
    {
        const LstCandidate* candidate = find_candidate(result, 0x00401000u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind == LstMarkerKind::ProcNear);
            CHECK(candidate->disposition ==
                  LstEntryDisposition::EntryCandidate);
            CHECK(candidate->normal_entry_candidate);
            CHECK(!candidate->upgrade_requires_peer_evidence);
            CHECK(!candidate->overlap_conflict);
            CHECK(candidate->evidence.size() == 1);
            CHECK(candidate->range.has_end);
            CHECK(candidate->range.end_ea == 0x00401005u);
            CHECK(candidate->range.end_is_exclusive);
            CHECK(candidate->range.end_kind == LstRangeEndKind::EndpMarker);
            CHECK(candidate->pe.executable_section);
            CHECK(candidate->pe.raw_backed);
            CHECK(candidate->pe.decodable);
            CHECK(candidate->pe.instruction_boundary);
        }
    }
    // COLLAPSED FUNCTION: byte-size range hint; entry candidate.
    {
        const LstCandidate* candidate = find_candidate(result, 0x00401010u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind ==
                  LstMarkerKind::CollapsedFunction);
            CHECK(candidate->disposition ==
                  LstEntryDisposition::EntryCandidate);
            CHECK(candidate->normal_entry_candidate);
            CHECK(candidate->range.end_ea == 0x00401012u);
            CHECK(candidate->range.end_is_exclusive);
            CHECK(candidate->range.end_kind ==
                  LstRangeEndKind::CollapsedByteSize);
            CHECK(candidate->range.declared_byte_size == 2);
            CHECK(candidate->evidence.size() == 1);
            CHECK(candidate->evidence[0].name == "coll_401010");
        }
    }
    // START OF FUNCTION CHUNK + ADDITIONAL PARENT + END: chunk hint, never a
    // normal entry; parent names and end marker are preserved.
    {
        const LstCandidate* candidate = find_candidate(result, 0x00401020u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind ==
                  LstMarkerKind::StartOfFunctionChunk);
            CHECK(candidate->disposition == LstEntryDisposition::ChunkHint);
            CHECK(!candidate->normal_entry_candidate);
            CHECK(candidate->upgrade_requires_peer_evidence);
            CHECK(candidate->evidence.size() == 1);
            CHECK(candidate->evidence[0].parent_names.size() == 2);
            CHECK(candidate->evidence[0].parent_names[0] == "sub_401000");
            CHECK(candidate->evidence[0].parent_names[1] == "sub_401200");
            CHECK(candidate->range.end_ea == 0x00401023u);
            CHECK(candidate->range.end_is_exclusive);
            CHECK(candidate->range.end_kind ==
                  LstRangeEndKind::EndOfChunkMarker);
        }
    }
    // COLLAPSED CHUNK: chunk hint with collapsed byte-size range.
    {
        const LstCandidate* candidate = find_candidate(result, 0x00401030u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind ==
                  LstMarkerKind::CollapsedChunk);
            CHECK(candidate->disposition == LstEntryDisposition::ChunkHint);
            CHECK(!candidate->normal_entry_candidate);
            CHECK(candidate->evidence.size() == 1);
            CHECK(candidate->evidence[0].parent_names.size() == 1);
            CHECK(candidate->evidence[0].parent_names[0] == "sub_401000");
            CHECK(candidate->range.end_ea == 0x00401032u);
            CHECK(candidate->range.end_kind ==
                  LstRangeEndKind::CollapsedByteSize);
        }
    }
    // loc_* label: boundary hint only, never a function entry. Neither the
    // jmp reference nor the jump-table `dd offset loc_*` line creates entries.
    {
        const LstCandidate* candidate = find_candidate(result, 0x00401040u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind ==
                  LstMarkerKind::LocationLabel);
            CHECK(candidate->disposition ==
                  LstEntryDisposition::BoundaryHint);
            CHECK(!candidate->normal_entry_candidate);
            CHECK(candidate->upgrade_requires_peer_evidence);
            CHECK(candidate->evidence.size() == 1);
            CHECK(candidate->evidence[0].name == "loc_401040");
        }
        CHECK(find_candidate(result, 0x00401041u) == nullptr);
        CHECK(find_candidate(result, 0x00401043u) == nullptr);
    }
    // Overlap: proc near + START OF FUNCTION CHUNK at the same EA. Both
    // markers are kept; the candidate is still an entry candidate but flagged.
    {
        const LstCandidate* candidate = find_candidate(result, 0x00401050u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind == LstMarkerKind::ProcNear);
            CHECK(candidate->disposition ==
                  LstEntryDisposition::EntryCandidate);
            CHECK(candidate->normal_entry_candidate);
            CHECK(candidate->overlap_conflict);
            CHECK(!candidate->duplicate_function_start);
            CHECK(candidate->evidence.size() == 2);
            CHECK(candidate->evidence[0].kind == LstMarkerKind::ProcNear);
            CHECK(candidate->evidence[1].kind ==
                  LstMarkerKind::StartOfFunctionChunk);
        }
    }

    // Rejected markers: every PE re-validation failure reason, preserved with
    // evidence and partial PE check.
    struct RejectedExpectation {
        guest_ea ea;
        LstRejectionReason reason;
    };
    const RejectedExpectation rejected[] = {
        {0x00402000u, LstRejectionReason::NotExecutable},
        {0x00404000u, LstRejectionReason::OutsideImage},
        {0x00401500u, LstRejectionReason::NotInSection},
        {0x00401380u, LstRejectionReason::NotRawBacked},
        {0x004012FFu, LstRejectionReason::DecodeFailed},
        {0x00401071u, LstRejectionReason::NotInstructionBoundary},
    };
    CHECK(result.rejected.size() == 6);
    for (const RejectedExpectation& expected : rejected) {
        const LstRejectedMarker* marker =
            find_rejected(result, expected.ea);
        CHECK(marker != nullptr);
        if (marker != nullptr) {
            CHECK(marker->reason == expected.reason);
            CHECK(!marker->pe.instruction_boundary ||
                  marker->reason !=
                      LstRejectionReason::NotInstructionBoundary);
        }
    }
    {
        const LstRejectedMarker* marker =
            find_rejected(result, 0x00401071u);
        CHECK(marker != nullptr);
        if (marker != nullptr) {
            CHECK(marker->pe.in_image);
            CHECK(marker->pe.executable_section);
            CHECK(marker->pe.raw_backed);
            CHECK(marker->pe.decodable);
            CHECK(!marker->pe.instruction_boundary);
        }
    }
    {
        const LstRejectedMarker* marker =
            find_rejected(result, 0x00402000u);
        CHECK(marker != nullptr);
        if (marker != nullptr) {
            CHECK(marker->pe.in_image);
            CHECK(marker->pe.in_section);
            CHECK(!marker->pe.executable_section);
        }
    }
    {
        const LstRejectedMarker* marker =
            find_rejected(result, 0x00401380u);
        CHECK(marker != nullptr);
        if (marker != nullptr) {
            CHECK(marker->pe.executable_section);
            CHECK(!marker->pe.raw_backed);
        }
    }
    {
        const LstRejectedMarker* marker =
            find_rejected(result, 0x004012FFu);
        CHECK(marker != nullptr);
        if (marker != nullptr) {
            CHECK(marker->pe.raw_backed);
            CHECK(!marker->pe.decodable);
        }
    }

    // Malformed marker EAs are parse issues, not silently skipped candidates.
    CHECK(result.parse_issues.size() == 3);
    for (const LstParseIssue& issue : result.parse_issues) {
        CHECK(!issue.reason.empty());
        CHECK(!issue.source_line.empty());
    }
    CHECK(result.parse_issues.size() == 3 &&
          result.parse_issues[0].line_no == 20 &&
          result.parse_issues[1].line_no == 21 &&
          result.parse_issues[2].line_no == 22);

    // Error paths: null output is an error; a non-null error pointer is
    // optional on success.
    {
        error.clear();
        CHECK(!analysis::discover_lst_function_candidates(
            image, kFixtureLst, nullptr, &error));
        CHECK(!error.empty());
        LstCandidateDiscovery succeeded;
        CHECK(analysis::discover_lst_function_candidates(
            image, kFixtureLst, &succeeded, nullptr));
        CHECK(succeeded.candidates.size() == 6);
    }
}

// ---------------------------------------------------------------------------
// Real AGE part

struct AotRoot {
    guest_ea ea = 0;
    std::string tag;
};

std::string trim_whitespace(const std::string& text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

bool parse_hex_ea(const std::string& text, guest_ea* out) {
    if (text.size() < 3 || text[0] != '0' ||
        (text[1] != 'x' && text[1] != 'X')) {
        return false;
    }
    u64 value = 0;
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char c = text[i];
        unsigned digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<unsigned>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<unsigned>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<unsigned>(c - 'A' + 10);
        } else {
            return false;
        }
        value = value * 16u + digit;
        if (value > 0xFFFFFFFFull) {
            return false;
        }
    }
    *out = static_cast<guest_ea>(value);
    return true;
}

bool read_file_text(const std::string& path, std::string* out,
                    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open file: " + path;
        }
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    if (file.bad()) {
        if (error != nullptr) {
            *error = "cannot read file: " + path;
        }
        return false;
    }
    *out = std::move(text);
    return true;
}

bool load_aot_closure(const std::string& path, std::vector<AotRoot>* out,
                      std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "closure output pointer is null";
        }
        return false;
    }
    out->clear();
    std::ifstream file(path);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open closure file: " + path;
        }
        return false;
    }
    std::set<guest_ea> seen;
    std::string line;
    std::size_t line_no = 0;
    while (std::getline(file, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::size_t hash = line.find('#');
        const std::string before =
            trim_whitespace(hash == std::string::npos ? line
                                                      : line.substr(0, hash));
        if (before.empty()) {
            continue;
        }
        guest_ea ea = 0;
        if (!parse_hex_ea(before, &ea) || ea == 0) {
            if (error != nullptr) {
                *error = path + ":" + std::to_string(line_no) +
                         ": root EA is not a non-zero 0x hex value";
            }
            return false;
        }
        if (hash == std::string::npos) {
            if (error != nullptr) {
                *error = path + ":" + std::to_string(line_no) +
                         ": root line has no '# why: <tag>'";
            }
            return false;
        }
        const std::string comment = trim_whitespace(line.substr(hash + 1));
        if (comment.rfind("why:", 0) != 0) {
            if (error != nullptr) {
                *error = path + ":" + std::to_string(line_no) +
                         ": expected '# why: <tag>', got '# " + comment + "'";
            }
            return false;
        }
        const std::string tag = trim_whitespace(comment.substr(4));
        if (tag.empty()) {
            if (error != nullptr) {
                *error = path + ":" + std::to_string(line_no) +
                         ": empty root tag";
            }
            return false;
        }
        if (!seen.insert(ea).second) {
            if (error != nullptr) {
                *error = path + ":" + std::to_string(line_no) +
                         ": duplicate root EA 0x" + std::to_string(ea);
            }
            return false;
        }
        out->push_back({ea, tag});
    }
    if (out->empty()) {
        if (error != nullptr) {
            *error = "closure file has no roots: " + path;
        }
        return false;
    }
    return true;
}

void print_s6_readings(const LstCandidateDiscovery& s6) {
    std::size_t proc = 0;
    std::size_t collapsed_fn = 0;
    std::size_t start_chunk = 0;
    std::size_t collapsed_chunk = 0;
    std::size_t loc = 0;
    for (const LstCandidate& candidate : s6.candidates) {
        for (const LstEvidence& evidence : candidate.evidence) {
            switch (evidence.kind) {
                case LstMarkerKind::ProcNear: ++proc; break;
                case LstMarkerKind::CollapsedFunction: ++collapsed_fn; break;
                case LstMarkerKind::StartOfFunctionChunk:
                    ++start_chunk;
                    break;
                case LstMarkerKind::CollapsedChunk: ++collapsed_chunk; break;
                case LstMarkerKind::LocationLabel: ++loc; break;
            }
        }
    }
    std::printf(
        "[s6] lines=%zu exec_sections=%zu boundaries=%zu proc_markers=%zu "
        "collapsed_function=%zu start_chunk=%zu collapsed_chunk=%zu "
        "loc_labels=%zu additional_parent=%zu end_chunk=%zu endp=%zu\n",
        s6.lines_scanned, s6.executable_sections_scanned,
        s6.instruction_boundaries, s6.proc_markers,
        s6.collapsed_function_markers, s6.start_chunk_markers,
        s6.collapsed_chunk_markers, s6.loc_label_markers,
        s6.additional_parent_lines, s6.end_chunk_lines, s6.endp_lines);
    std::printf(
        "[s6] accepted_evidence=%zu rejected_evidence=%zu parse_issues=%zu "
        "candidates=%zu entry_candidates=%zu chunk_hints=%zu boundary_hints=%zu "
        "overlap_conflicts=%zu duplicate_function_starts=%zu\n",
        s6.accepted_evidence, s6.rejected_evidence, s6.parse_issues.size(),
        s6.candidates.size(), s6.entry_candidates, s6.chunk_hints,
        s6.boundary_hints, s6.overlap_conflicts,
        s6.duplicate_function_starts);
    std::printf(
        "[s6] accepted_by_kind proc=%zu collapsed_fn=%zu start_chunk=%zu "
        "collapsed_chunk=%zu loc=%zu\n",
        proc, collapsed_fn, start_chunk, collapsed_chunk, loc);
    std::size_t counts[6] = {0};
    for (const LstRejectedMarker& rejected : s6.rejected) {
        ++counts[static_cast<std::size_t>(rejected.reason)];
    }
    std::printf(
        "[s6] rejected outside=%zu not_in_section=%zu not_exec=%zu "
        "not_raw_backed=%zu decode_failed=%zu not_boundary=%zu\n",
        counts[static_cast<std::size_t>(LstRejectionReason::OutsideImage)],
        counts[static_cast<std::size_t>(LstRejectionReason::NotInSection)],
        counts[static_cast<std::size_t>(LstRejectionReason::NotExecutable)],
        counts[static_cast<std::size_t>(LstRejectionReason::NotRawBacked)],
        counts[static_cast<std::size_t>(LstRejectionReason::DecodeFailed)],
        counts[static_cast<std::size_t>(
            LstRejectionReason::NotInstructionBoundary)]);
    std::size_t printed = 0;
    for (const LstRejectedMarker& rejected : s6.rejected) {
        if (printed >= 12) {
            break;
        }
        ++printed;
        print_rejected(rejected);
    }
    printed = 0;
    for (const LstParseIssue& issue : s6.parse_issues) {
        if (printed >= 12) {
            break;
        }
        ++printed;
        std::printf("[s6-parse-issue] line=%zu reason=\"%s\" source=\"%s\"\n",
                    issue.line_no, issue.reason.c_str(),
                    issue.source_line.c_str());
    }
}

void print_historical(const loader::PeImage& image,
                      const LstCandidateDiscovery& s6,
                      const std::set<guest_ea>& s2_eas,
                      const std::set<guest_ea>& s3_eas,
                      const std::set<guest_ea>& closure_eas,
                      bool have_closure) {
    // BUG-27: 0x4F80E0 is a collapsed function in the .lst view, reached as a
    // runtime callback immediate (S3) and absent from closure.txt.
    {
        const LstCandidate* candidate = find_candidate(s6, 0x004F80E0u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind ==
                  LstMarkerKind::CollapsedFunction);
            CHECK(candidate->disposition ==
                  LstEntryDisposition::EntryCandidate);
            CHECK(candidate->pe.executable_section && candidate->pe.decodable &&
                  candidate->pe.instruction_boundary);
            CHECK(candidate->evidence.size() >= 1);
            if (!candidate->evidence.empty()) {
                CHECK(candidate->evidence[0].name == "LanguageEnumProc(x)");
                CHECK(candidate->range.has_end);
                CHECK(candidate->range.end_kind ==
                      LstRangeEndKind::CollapsedByteSize);
                CHECK(candidate->range.declared_byte_size == 0xC0);
            }
        }
        std::printf(
            "[historical] ea=0x004F80E0 role=\"BUG-27 callback collapsed fn\" "
            "s6=%s kind=%s disposition=%s s2=%s s3=%s closure=%s\n",
            candidate == nullptr ? "not-found" : "found",
            candidate == nullptr ? "n/a"
                                 : marker_kind_name(candidate->strongest_kind),
            candidate == nullptr
                ? "n/a"
                : disposition_name(candidate->disposition),
            s2_eas.count(0x004F80E0u) != 0 ? "found" : "not-found",
            s3_eas.count(0x004F80E0u) != 0 ? "found" : "not-found",
            have_closure && closure_eas.count(0x004F80E0u) != 0 ? "yes" : "no");
        if (candidate != nullptr) {
            print_candidate(*candidate);
        }
    }
    // BUG-40 loop header: present in .lst only as loc_479050, so S6 records a
    // boundary hint and must not promote it to an entry candidate.
    {
        const LstCandidate* candidate = find_candidate(s6, 0x00479050u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind == LstMarkerKind::LocationLabel);
            CHECK(candidate->disposition ==
                  LstEntryDisposition::BoundaryHint);
            CHECK(!candidate->normal_entry_candidate);
            CHECK(candidate->upgrade_requires_peer_evidence);
        }
        std::printf(
            "[historical] ea=0x00479050 role=\"BUG-40 loop header (jcc target)\" "
            "s6=%s kind=%s disposition=%s entry=%s closure=%s\n",
            candidate == nullptr ? "not-found" : "found",
            candidate == nullptr ? "n/a"
                                 : marker_kind_name(candidate->strongest_kind),
            candidate == nullptr
                ? "n/a"
                : disposition_name(candidate->disposition),
            candidate == nullptr
                ? "n/a"
                : (candidate->normal_entry_candidate ? "yes" : "no"),
            have_closure && closure_eas.count(0x00479050u) != 0 ? "yes" : "no");
        if (candidate != nullptr) {
            print_candidate(*candidate);
        }
    }
    // 2026-12-14 closure split: sub_401A70 is the proc; 0x401A7B/0x401A81 were
    // batch-promoted return/jcc landing blocks. The .lst has no proc/collapsed/
    // chunk/loc marker at those two EAs, so S6 does not synthesize entries.
    {
        const LstCandidate* proc = find_candidate(s6, 0x00401A70u);
        CHECK(proc != nullptr);
        if (proc != nullptr) {
            CHECK(proc->strongest_kind == LstMarkerKind::ProcNear);
            CHECK(proc->normal_entry_candidate);
        }
        CHECK(find_candidate(s6, 0x00401A7Bu) == nullptr);
        CHECK(find_candidate(s6, 0x00401A81u) == nullptr);
        std::printf(
            "[historical] 2026-12-14 split sub_401A70 s6_proc=%s "
            "s6_401A7B=%s s6_401A81=%s closure_401A70=%s "
            "closure_401A7B=%s closure_401A81=%s\n",
            proc == nullptr ? "not-found" : "found",
            find_candidate(s6, 0x00401A7Bu) == nullptr ? "not-found"
                                                        : "found",
            find_candidate(s6, 0x00401A81u) == nullptr ? "not-found"
                                                        : "found",
            have_closure && closure_eas.count(0x00401A70u) != 0 ? "yes" : "no",
            have_closure && closure_eas.count(0x00401A7Bu) != 0 ? "yes" : "no",
            have_closure && closure_eas.count(0x00401A81u) != 0 ? "yes" : "no");
    }
    // 0x4D3DA0: proc in .lst, also S2 tail-jmp and S3 vtable target.
    {
        const LstCandidate* candidate = find_candidate(s6, 0x004D3DA0u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind == LstMarkerKind::ProcNear);
            CHECK(candidate->normal_entry_candidate);
        }
        std::printf(
            "[historical] ea=0x004D3DA0 s2=%s s3=%s s6=%s s6_kind=%s\n",
            s2_eas.count(0x004D3DA0u) != 0 ? "found" : "not-found",
            s3_eas.count(0x004D3DA0u) != 0 ? "found" : "not-found",
            candidate == nullptr ? "not-found" : "found",
            candidate == nullptr ? "n/a"
                                 : marker_kind_name(candidate->strongest_kind));
    }
    // PE entry: S6 sees the .lst collapsed-function marker at 0x4EDBDE, but
    // the PE entry root itself belongs to S1 (not implemented here).
    {
        const LstCandidate* candidate = find_candidate(s6, 0x004EDBDEu);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->strongest_kind ==
                  LstMarkerKind::CollapsedFunction);
        }
        std::printf(
            "[historical] ea=0x004EDBDE role=\"PE entry (S1 owns root)\" "
            "s6=%s s6_kind=%s closure=%s\n",
            candidate == nullptr ? "not-found" : "found",
            candidate == nullptr ? "n/a"
                                 : marker_kind_name(candidate->strongest_kind),
            have_closure && closure_eas.count(0x004EDBDEu) != 0 ? "yes" : "no");
    }
    // Historical 0x4D4BD0/0x4E4BD0 etc. are outside S6's markers.
    (void)image;
}

void compare_with_closure(const LstCandidateDiscovery& s6,
                          const std::set<guest_ea>& s2_eas,
                          const std::set<guest_ea>& s3_eas,
                          const std::vector<AotRoot>& closure,
                          bool have_closure) {
    if (!have_closure) {
        return;
    }
    std::set<guest_ea> closure_eas;
    for (const AotRoot& root : closure) {
        closure_eas.insert(root.ea);
    }
    std::map<guest_ea, const LstCandidate*> s6_by_ea;
    for (const LstCandidate& candidate : s6.candidates) {
        s6_by_ea[candidate.ea] = &candidate;
    }
    std::set<guest_ea> s6_eas;
    for (const LstCandidate& candidate : s6.candidates) {
        s6_eas.insert(candidate.ea);
    }

    // S6 candidate composition and overlap with S2/S3/closure.
    std::size_t s6_entry = 0;
    std::size_t s6_chunk = 0;
    std::size_t s6_boundary = 0;
    std::size_t s6_in_s2 = 0;
    std::size_t s6_in_s3 = 0;
    std::size_t s6_in_both_s2_s3 = 0;
    std::size_t s6_in_closure = 0;
    std::size_t s6_only_new = 0;
    std::map<LstEntryDisposition, std::size_t> only_new_by_disposition;
    for (const LstCandidate& candidate : s6.candidates) {
        switch (candidate.disposition) {
            case LstEntryDisposition::EntryCandidate: ++s6_entry; break;
            case LstEntryDisposition::ChunkHint: ++s6_chunk; break;
            case LstEntryDisposition::BoundaryHint: ++s6_boundary; break;
        }
        const bool in_s2 = s2_eas.count(candidate.ea) != 0;
        const bool in_s3 = s3_eas.count(candidate.ea) != 0;
        if (in_s2) ++s6_in_s2;
        if (in_s3) ++s6_in_s3;
        if (in_s2 && in_s3) ++s6_in_both_s2_s3;
        if (closure_eas.count(candidate.ea) != 0) ++s6_in_closure;
        if (!in_s2 && !in_s3 && closure_eas.count(candidate.ea) == 0) {
            ++s6_only_new;
            ++only_new_by_disposition[candidate.disposition];
        }
    }
    std::printf(
        "[s6-diff] candidates=%zu entry=%zu chunk=%zu boundary=%zu "
        "in_s2=%zu in_s3=%zu in_both_s2_s3=%zu in_closure=%zu "
        "only_new_vs_s2s3_closure=%zu\n",
        s6.candidates.size(), s6_entry, s6_chunk, s6_boundary, s6_in_s2,
        s6_in_s3, s6_in_both_s2_s3, s6_in_closure, s6_only_new);
    for (const auto& [disposition, count] : only_new_by_disposition) {
        std::printf("[s6-only-new] disposition=%s count=%zu\n",
                    disposition_name(disposition), count);
    }

    // closure tag breakdown for S2/S3/S6 union.
    struct TagStats {
        std::size_t total = 0;
        std::size_t s2_found = 0;
        std::size_t s3_found = 0;
        std::size_t s6_found = 0;
        std::size_t union_found = 0;
    };
    std::map<std::string, TagStats> stats;
    std::map<std::string, std::size_t> s6_by_tag;
    for (const AotRoot& root : closure) {
        TagStats& tag = stats[root.tag];
        ++tag.total;
        const bool in_s2 = s2_eas.count(root.ea) != 0;
        const bool in_s3 = s3_eas.count(root.ea) != 0;
        const bool in_s6 = s6_eas.count(root.ea) != 0;
        if (in_s2) ++tag.s2_found;
        if (in_s3) ++tag.s3_found;
        if (in_s6) ++tag.s6_found;
        if (in_s2 || in_s3 || in_s6) ++tag.union_found;
        if (in_s6) ++s6_by_tag[root.tag];
    }
    std::printf("[closure] roots=%zu unique=%zu\n", closure.size(),
                closure_eas.size());
    for (const auto& [tag, tag_stats] : stats) {
        std::printf(
            "[aot-tag] tag=%s total=%zu s2_found=%zu s3_found=%zu "
            "s6_found=%zu union_found=%zu\n",
            tag.c_str(), tag_stats.total, tag_stats.s2_found,
            tag_stats.s3_found, tag_stats.s6_found, tag_stats.union_found);
    }

    // The only-AOT set carried from S2/S3: closure roots missed by both S2 and
    // S3. Report S6 coverage per tag and every still-missing EA.
    std::size_t only_aot_total = 0;
    std::size_t only_aot_s6_found = 0;
    std::map<std::string, std::size_t> only_aot_by_tag;
    std::map<std::string, std::size_t> only_aot_s6_by_tag;
    std::map<std::string, std::size_t> only_aot_still_by_tag;
    for (const AotRoot& root : closure) {
        if (s2_eas.count(root.ea) != 0 || s3_eas.count(root.ea) != 0) {
            continue;
        }
        ++only_aot_total;
        ++only_aot_by_tag[root.tag];
        const bool in_s6 = s6_eas.count(root.ea) != 0;
        if (in_s6) {
            ++only_aot_s6_found;
            ++only_aot_s6_by_tag[root.tag];
            const LstCandidate* candidate = s6_by_ea[root.ea];
            std::printf(
                "[only-aot] ea=0x%08X tag=%s s6=found kind=%s disposition=%s "
                "entry=%s\n",
                static_cast<unsigned>(root.ea), root.tag.c_str(),
                marker_kind_name(candidate->strongest_kind),
                disposition_name(candidate->disposition),
                candidate->normal_entry_candidate ? "yes" : "no");
        } else {
            ++only_aot_still_by_tag[root.tag];
            std::printf("[only-aot] ea=0x%08X tag=%s s6=not-found\n",
                        static_cast<unsigned>(root.ea), root.tag.c_str());
        }
    }
    std::printf(
        "[only-aot-diff] total=%zu s6_found=%zu still_missing=%zu\n",
        only_aot_total, only_aot_s6_found, only_aot_total - only_aot_s6_found);
    for (const auto& [tag, count] : only_aot_by_tag) {
        std::printf(
            "[only-aot-tag] tag=%s total=%zu s6_found=%zu still_missing=%zu\n",
            tag.c_str(), count, only_aot_s6_by_tag[tag],
            only_aot_still_by_tag[tag]);
    }

    // Historical 99 ida-fn-start manual roots: S6 coverage is a .lst hint, not
    // independent machine evidence. Print the remaining EAs.
    std::size_t ida_total = 0;
    std::size_t ida_s6 = 0;
    for (const AotRoot& root : closure) {
        if (root.tag != "ida-fn-start") {
            continue;
        }
        ++ida_total;
        if (s6_eas.count(root.ea) != 0) {
            ++ida_s6;
        } else {
            std::printf("[ida-miss] ea=0x%08X s6=not-found\n",
                        static_cast<unsigned>(root.ea));
        }
    }
    std::printf("[ida-diff] total=%zu s6_found=%zu s6_missing=%zu\n", ida_total,
                ida_s6, ida_total - ida_s6);
}

void test_real(const std::string& asset_path, const std::string& lst_path,
               const std::string& closure_path) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(asset_path, image, &error)) {
        std::fprintf(stderr, "FAIL: cannot load real AGE asset: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    std::string lst_text;
    if (!read_file_text(lst_path, &lst_text, &error)) {
        std::fprintf(stderr, "FAIL: cannot load real .lst view: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    analysis::DirectCallRootDiscovery s2;
    if (!analysis::discover_direct_call_jmp_targets(image, &s2, &error)) {
        std::fprintf(stderr, "FAIL: S2 discovery failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    analysis::AddressTakenDiscovery s3;
    if (!analysis::discover_address_taken_targets(image, &s3, &error)) {
        std::fprintf(stderr, "FAIL: S3 discovery failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    LstCandidateDiscovery s6;
    if (!analysis::discover_lst_function_candidates(image, lst_text, &s6,
                                                    &error)) {
        std::fprintf(stderr, "FAIL: S6 discovery failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }

    std::set<guest_ea> s2_eas;
    for (const auto& candidate : s2.candidates) {
        s2_eas.insert(candidate.ea);
    }
    std::set<guest_ea> s3_eas;
    for (const auto& candidate : s3.candidates) {
        s3_eas.insert(candidate.ea);
    }
    std::printf("[s2] candidates=%zu\n", s2.candidates.size());
    std::printf("[s3] candidates=%zu\n", s3.candidates.size());
    print_s6_readings(s6);
    std::printf(
        "[s6-note] S6 markers are .lst hints re-validated against PE; "
        "closure.txt is a component root list, not a full function table; "
        "S6 hits are not independent machine evidence\n");

    // Structural invariants over the real result.
    for (const LstCandidate& candidate : s6.candidates) {
        CHECK(candidate.pe.in_image);
        CHECK(candidate.pe.in_section);
        CHECK(candidate.pe.executable_section);
        CHECK(candidate.pe.raw_backed);
        CHECK(candidate.pe.decodable);
        CHECK(candidate.pe.instruction_boundary);
        CHECK(candidate.disposition == LstEntryDisposition::EntryCandidate ||
              !candidate.normal_entry_candidate);
        CHECK(candidate.normal_entry_candidate ==
              (candidate.disposition ==
               LstEntryDisposition::EntryCandidate));
        CHECK(candidate.upgrade_requires_peer_evidence ==
              !candidate.normal_entry_candidate);
    }
    for (const LstRejectedMarker& rejected : s6.rejected) {
        CHECK(rejected.reason != LstRejectionReason::OutsideImage ||
              !rejected.pe.in_image);
    }

    std::vector<AotRoot> closure;
    std::string closure_error;
    bool have_closure = false;
    if (!closure_path.empty()) {
        if (!load_aot_closure(closure_path, &closure, &closure_error)) {
            std::fprintf(stderr, "FAIL: cannot load AOT closure: %s\n",
                         closure_error.c_str());
            ++g_failures;
        } else {
            have_closure = true;
            std::printf("[closure] path=%s\n", closure_path.c_str());
        }
    }
    std::set<guest_ea> closure_eas;
    for (const AotRoot& root : closure) {
        closure_eas.insert(root.ea);
    }

    print_historical(image, s6, s2_eas, s3_eas, closure_eas, have_closure);
    compare_with_closure(s6, s2_eas, s3_eas, closure, have_closure);
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        positional.push_back(argv[i]);
    }

    test_synthetic();
    if (positional.size() >= 2) {
        const std::string closure_path =
            positional.size() >= 3 ? positional[2] : std::string();
        test_real(positional[0], positional[1], closure_path);
    } else {
        std::printf(
            "[lst-candidates] no asset and .lst paths given; synthetic tests "
            "only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_02_lst_candidates_probe: ok\n");
    return 0;
}
