// Module 06 C++ EH + SEH4 SEH4 scope-table metadata first-slice probe
// (E1/S0-1 precursor). Synthetic fixture asserts header/record parsing,
// filter/cleanup shapes, enclosing chains, shared tables, invalid/truncated
// tables and evidence cross-checking; the optional real-AGE path reads one real
// PE, runs the same API, prints counts/evidence and compares read-only against
// design reference numbers. It does not read `.c`, `.lst`, the AOT closure,
// known roots, EA tables, names, hashes, or pins.
//
// Usage: age_engine_06_eh_seh4_scopes_probe [<AGE.EXE-path>]

#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

namespace eh = age::engine::eh;
namespace loader = age::engine::loader;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x4000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kFileSize = 0x2420;

constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextSize = 0x1000;
constexpr u32 kRdataRawOffset = 0x1400;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kRdataSize = 0x1000;
constexpr u32 kTruncRawOffset = 0x2400;
constexpr u32 kTruncRva = 0x3000;
constexpr u32 kTruncSize = 0x20;

// Code frame anchors (pattern sites, not function entries).
constexpr u32 kFrameAEa = kImageBase + 0x1100;  // prolog4, valid T1
constexpr u32 kFrameBEa = kImageBase + 0x1120;  // inline, valid T2
constexpr u32 kFrameCEa = kImageBase + 0x1140;  // prolog4, valid T1 (shared)
constexpr u32 kFrameDEa = kImageBase + 0x1160;  // prolog4, unaligned T4
constexpr u32 kFrameEEa = kImageBase + 0x1180;  // prolog4, truncated header T5
constexpr u32 kFrameFEa = kImageBase + 0x11A0;  // prolog4, truncated record T6
constexpr u32 kFrameGEa = kImageBase + 0x11C0;  // inline, handler=0 T3
constexpr u32 kFrameHEa = kImageBase + 0x11E0;  // prolog4, bad enclosing T7
constexpr u32 kFrameIEa = kImageBase + 0x1200;  // prolog4, bad filter T8

constexpr u32 kSeh4HelperEa = kImageBase + 0x1840;
constexpr u32 kSeh4HandlerEa = kImageBase + 0x1830;
constexpr u32 kFilterAEa = kImageBase + 0x1800;
constexpr u32 kHandlerAEa = kImageBase + 0x1804;
constexpr u32 kCleanupAEa = kImageBase + 0x1808;
constexpr u32 kFilterBEa = kImageBase + 0x180C;
constexpr u32 kHandlerBEa = kImageBase + 0x1810;
constexpr u32 kCleanupBEa = kImageBase + 0x1814;
constexpr u32 kCleanupFEa = kImageBase + 0x1820;
constexpr u32 kHandlerHEa = kImageBase + 0x1824;
constexpr u32 kHandlerIEa = kImageBase + 0x1828;

constexpr u32 kTable1Ea = kImageBase + 0x2200;
constexpr u32 kTable2Ea = kImageBase + 0x2240;
constexpr u32 kTable3Ea = kImageBase + 0x2270;
constexpr u32 kTable4Ea = kImageBase + 0x2282;  // deliberately unaligned
constexpr u32 kTable7Ea = kImageBase + 0x2290;
constexpr u32 kTable8Ea = kImageBase + 0x22B0;
constexpr u32 kTable5Ea = kImageBase + 0x2FF8;  // end of .rdata: header truncated
constexpr u32 kTable6Ea = kImageBase + 0x3000;  // .trunc: record truncated
constexpr u32 kInvalidFilterEa = 0xFFFFFFFEu;

constexpr u32 kCookieHeader[4] = {0xFFFFFFFEu, 0u, 0u, 0u};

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

std::size_t text_offset(u32 rva) {
    return kTextRawOffset + static_cast<std::size_t>(rva - kTextRva);
}

std::size_t rdata_offset(u32 rva) {
    return kRdataRawOffset + static_cast<std::size_t>(rva - kRdataRva);
}

std::size_t trunc_offset(u32 rva) {
    return kTruncRawOffset + static_cast<std::size_t>(rva - kTruncRva);
}

void put_code(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& code) {
    const std::size_t offset = text_offset(rva);
    std::copy(code.begin(), code.end(), bytes.begin() + offset);
}

void put_words(std::vector<u8>& bytes, std::size_t file_offset,
               const std::vector<u32>& words) {
    for (std::size_t i = 0; i < words.size(); ++i) {
        put_u32(bytes, file_offset + i * 4u, words[i]);
    }
}

void put_rdata_words(std::vector<u8>& bytes, u32 rva,
                     const std::vector<u32>& words) {
    put_words(bytes, rdata_offset(rva), words);
}

void put_trunc_words(std::vector<u8>& bytes, u32 rva,
                     const std::vector<u32>& words) {
    put_words(bytes, trunc_offset(rva), words);
}

void emit_call(std::vector<u8>& bytes, std::size_t offset, u32 call_ea,
               u32 target_ea) {
    put_u32(bytes, offset, target_ea - (call_ea + 5u));
}

void emit_prolog4(std::vector<u8>& bytes, u32 rva, u32 scope_ea) {
    put_code(bytes, rva,
             {0x6A, 0x14, 0x68, static_cast<u8>(scope_ea & 0xffu),
              static_cast<u8>((scope_ea >> 8) & 0xffu),
              static_cast<u8>((scope_ea >> 16) & 0xffu),
              static_cast<u8>((scope_ea >> 24) & 0xffu), 0xE8, 0x00, 0x00,
              0x00, 0x00});
    emit_call(bytes, text_offset(rva) + 8, kImageBase + rva + 7u,
              kSeh4HelperEa);
}

void emit_inline(std::vector<u8>& bytes, u32 rva, u32 scope_ea,
                 u32 handler_ea) {
    put_code(bytes, rva,
             {0x6A, 0xFE, 0x68, static_cast<u8>(scope_ea & 0xffu),
              static_cast<u8>((scope_ea >> 8) & 0xffu),
              static_cast<u8>((scope_ea >> 16) & 0xffu),
              static_cast<u8>((scope_ea >> 24) & 0xffu), 0x68,
              static_cast<u8>(handler_ea & 0xffu),
              static_cast<u8>((handler_ea >> 8) & 0xffu),
              static_cast<u8>((handler_ea >> 16) & 0xffu),
              static_cast<u8>((handler_ea >> 24) & 0xffu), 0x64, 0xA1, 0x00,
              0x00, 0x00, 0x00, 0x50, 0x64, 0xA3, 0x00, 0x00, 0x00, 0x00,
              0xC3});
}

std::vector<u32> table_header(u32 eh_cookie) {
    return {kCookieHeader[0], kCookieHeader[1], eh_cookie, kCookieHeader[3]};
}

std::vector<u8> make_fixture() {
    std::vector<u8> bytes(kFileSize, 0);

    bytes[0] = 'M';
    bytes[1] = 'Z';
    put_u32(bytes, 0x3C, kPeOffset);
    bytes[kPeOffset + 0] = 'P';
    bytes[kPeOffset + 1] = 'E';
    put_u16(bytes, kPeOffset + 4, 0x014C);
    put_u16(bytes, kPeOffset + 6, 3);
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, 0x0102);

    put_u16(bytes, kOptionalOffset + 0, 0x010B);
    put_u32(bytes, kOptionalOffset + 16, kTextRva);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, kTextSize);
    put_u32(bytes, kOptionalOffset + 36, 0x200);
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u32(bytes, kOptionalOffset + 72, 0x100000);
    put_u32(bytes, kOptionalOffset + 92, 16);

    put_section_header(bytes, 0, ".text", kTextSize, kTextRva, kTextSize,
                       kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".rdata", kRdataSize, kRdataRva, kRdataSize,
                       kRdataRawOffset, 0x40000040);
    put_section_header(bytes, 2, ".trunc", kTruncSize, kTruncRva, kTruncSize,
                       kTruncRawOffset, 0x40000040);

    std::fill(bytes.begin() + kTextRawOffset,
              bytes.begin() + kTextRawOffset + kTextSize, 0xCC);

    // Executable filter/cleanup/handler targets and the shared frame handler.
    for (u32 rva = 0x1800; rva < 0x1840; rva += 4) {
        put_code(bytes, rva, {0xC3});
    }
    // SEH4 prolog4 helper: push <handler>; fs:[0] read; ...; fs:[0] write;
    // ret.
    put_code(bytes, 0x1840,
             {0x68, static_cast<u8>(kSeh4HandlerEa & 0xffu),
              static_cast<u8>((kSeh4HandlerEa >> 8) & 0xffu),
              static_cast<u8>((kSeh4HandlerEa >> 16) & 0xffu),
              static_cast<u8>((kSeh4HandlerEa >> 24) & 0xffu), 0x64, 0xFF,
              0x35, 0x00, 0x00, 0x00, 0x00, 0x8D, 0x44, 0x24, 0x0C, 0x64,
              0xA3, 0x00, 0x00, 0x00, 0x00, 0xC3});

    emit_prolog4(bytes, 0x1100, kTable1Ea);  // A
    emit_inline(bytes, 0x1120, kTable2Ea, kSeh4HandlerEa);  // B
    emit_prolog4(bytes, 0x1140, kTable1Ea);  // C (shared T1)
    emit_prolog4(bytes, 0x1160, kTable4Ea);  // D
    emit_prolog4(bytes, 0x1180, kTable5Ea);  // E
    emit_prolog4(bytes, 0x11A0, kTable6Ea);  // F
    emit_inline(bytes, 0x11C0, kTable3Ea, kSeh4HandlerEa);  // G
    emit_prolog4(bytes, 0x11E0, kTable7Ea);  // H
    emit_prolog4(bytes, 0x1200, kTable8Ea);  // I

    // T1: 3 records: filtered (terminal), cleanup (inside 0), filtered
    // (inside 0); the following all-zero record-shaped entry terminates.
    {
        std::vector<u32> w = table_header(0xFFFFFFECu);
        w.insert(w.end(), {0xFFFFFFFEu, kFilterAEa, kHandlerAEa});
        w.insert(w.end(), {0u, 0u, kCleanupAEa});
        w.insert(w.end(), {0u, kFilterBEa, kHandlerBEa});
        put_rdata_words(bytes, 0x2200, w);
    }
    // T2: 1 cleanup record; the next zero entry terminates.
    {
        std::vector<u32> w = table_header(0xFFFFFFE8u);
        w.insert(w.end(), {0xFFFFFFFEu, 0u, kCleanupBEa});
        put_rdata_words(bytes, 0x2240, w);
    }
    // T3: first record has HandlerFunc=0 -> rejected.
    {
        std::vector<u32> w = table_header(0xFFFFFFE4u);
        w.insert(w.end(), {0xFFFFFFFEu, 0u, 0u});
        put_rdata_words(bytes, 0x2270, w);
    }
    // T7: first record EnclosingLevel=0 (self) -> rejected.
    {
        std::vector<u32> w = table_header(0xFFFFFFE0u);
        w.insert(w.end(), {0u, 0u, kHandlerHEa});
        put_rdata_words(bytes, 0x2290, w);
    }
    // T8: first record FilterFunc outside the image -> rejected.
    {
        std::vector<u32> w = table_header(0xFFFFFFDCu);
        w.insert(w.end(), {0xFFFFFFFEu, kInvalidFilterEa, kHandlerIEa});
        put_rdata_words(bytes, 0x22B0, w);
    }
    // T5 sits 8 raw-backed bytes before the end of .rdata -> header
    // truncated. T4 is unaligned (no data needed for its rejection).
    // T6: header + 1 valid record + 4 raw bytes -> record truncated at the
    // next record.
    {
        std::vector<u32> w = table_header(0xFFFFFFD8u);
        w.insert(w.end(), {0xFFFFFFFEu, 0u, kCleanupFEa});
        put_trunc_words(bytes, 0x3000, w);
    }

    return bytes;
}

const eh::Seh4ScopeFrame* find_frame(const eh::Seh4ScopeManifest& manifest,
                                     guest_ea anchor) {
    for (const eh::Seh4ScopeFrame& frame : manifest.frames) {
        if (frame.anchor_ea == anchor) {
            return &frame;
        }
    }
    return nullptr;
}

const eh::Seh4ScopeTable* find_table(const eh::Seh4ScopeManifest& manifest,
                                     guest_ea table_ea) {
    for (const eh::Seh4ScopeTable& table : manifest.tables) {
        if (table.scope_table_ea == table_ea) {
            return &table;
        }
    }
    return nullptr;
}

bool ea_executable(const loader::PeImage& image, guest_ea ea) {
    if (ea < image.image_base) {
        return false;
    }
    const u32 rva = ea - image.image_base;
    if (rva >= image.size_of_image) {
        return false;
    }
    const loader::PeSection* section = image.section_of_rva(rva);
    return section != nullptr && section->executable();
}

void test_synthetic() {
    const std::vector<u8> bytes = make_fixture();
    loader::PeImage image;
    std::string error;
    if (!loader::parse_pe_image(bytes, image, &error)) {
        std::fprintf(stderr, "FAIL: synthetic PE parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    eh::EhRecognitionManifest recognition;
    CHECK(eh::recognize_eh_patterns(image, &recognition, &error));
    CHECK(error.empty());
    CHECK(recognition.seh4_prologue_candidates == 7);
    CHECK(recognition.seh4_inline_candidates == 2);
    CHECK(recognition.seh4_prologue_rejected == 0);

    eh::EhFuncInfoManifest metadata;
    error = "stale";
    CHECK(eh::parse_eh_metadata(image, recognition, &metadata, &error));
    CHECK(error.empty());
    CHECK(metadata.seh4_total_frames == 9);
    CHECK(metadata.seh4_prolog4_frames == 7);
    CHECK(metadata.seh4_inline_frames == 2);

    eh::Seh4ScopeManifest result;
    error = "stale";
    CHECK(eh::parse_seh4_scopes(image, recognition, &metadata, &result,
                                &error));
    CHECK(error.empty());

    CHECK(result.frames_total == 9);
    CHECK(result.frames_prolog4 == 7);
    CHECK(result.frames_inline == 2);
    CHECK(result.frames_parsed == 3);
    CHECK(result.frames_uncertain == 1);
    CHECK(result.frames_rejected == 5);
    CHECK(result.tables_total == 8);
    CHECK(result.tables_parsed == 2);
    CHECK(result.tables_uncertain == 1);
    CHECK(result.tables_rejected == 5);
    CHECK(result.records_total == 5);
    CHECK(result.filtered_records == 2);
    CHECK(result.cleanup_records == 3);
    CHECK(result.max_depth == 2);
    CHECK(result.tables_with_no_records == 5);
    CHECK(result.shared_scope_tables == 1);
    CHECK(result.frames_on_shared_scope_tables == 2);
    CHECK(result.frames_with_filter_records == 2);
    CHECK(result.frames_with_cleanup_records == 4);
    CHECK(result.frames_mixed == 2);
    CHECK(result.frames_filter_only == 0);
    CHECK(result.frames_cleanup_only == 2);
    CHECK(result.frames_with_no_records == 5);
    CHECK(result.frames_with_recognition_evidence == 9);
    CHECK(result.frames_with_metadata_evidence == 9);
    CHECK(result.frames_missing_recognition_evidence == 0);
    CHECK(result.frames_missing_metadata_evidence == 0);
    CHECK(result.frame_evidence_mismatches == 0);
    CHECK(result.duplicate_frame_evidence_merged == 0);
    CHECK(result.frames_missing_scope_table == 0);
    CHECK(result.recognition_input_frames == 9);
    CHECK(result.metadata_input_frames == 9);

    CHECK(result.frames_total == result.frames_parsed + result.frames_uncertain +
                                    result.frames_rejected);
    CHECK(result.tables_total == result.tables_parsed + result.tables_uncertain +
                                    result.tables_rejected);
    CHECK(result.records_total ==
          result.filtered_records + result.cleanup_records);
    const eh::Seh4ScopeFrame* frame_a = find_frame(result, kFrameAEa);
    CHECK(frame_a != nullptr);
    if (frame_a != nullptr) {
        CHECK(frame_a->kind == eh::Seh4ScopeFrameKind::PrologueHelper);
        CHECK(!frame_a->inline_frame);
        CHECK(frame_a->scope_table_ea == kTable1Ea);
        CHECK(frame_a->handler_ea == kSeh4HandlerEa);
        CHECK(frame_a->status == eh::Seh4ScopeStatus::Parsed);
        CHECK(frame_a->rejection == eh::Seh4ScopeRejection::None);
        CHECK(frame_a->reason.empty());
        CHECK(frame_a->has_table);
        CHECK(frame_a->record_count == 3);
        CHECK(frame_a->filtered_count == 2);
        CHECK(frame_a->cleanup_count == 1);
        CHECK(frame_a->max_depth == 2);
        CHECK(frame_a->filter_eas.size() == 2);
        CHECK(frame_a->cleanup_eas.size() == 1);
        if (frame_a->filter_eas.size() == 2) {
            CHECK(frame_a->filter_eas[0] == kFilterAEa);
            CHECK(frame_a->filter_eas[1] == kFilterBEa);
        }
        if (frame_a->cleanup_eas.size() == 1) {
            CHECK(frame_a->cleanup_eas[0] == kCleanupAEa);
        }
    }

    const eh::Seh4ScopeTable* table1 = find_table(result, kTable1Ea);
    CHECK(table1 != nullptr);
    if (table1 != nullptr) {
        CHECK(table1->status == eh::Seh4ScopeStatus::Parsed);
        CHECK(table1->header_valid);
        CHECK(table1->header.raw[0] == 0xFFFFFFFEu);
        CHECK(table1->header.raw[1] == 0u);
        CHECK(table1->header.raw[2] == 0xFFFFFFECu);
        CHECK(table1->header.raw[3] == 0u);
        CHECK(table1->header.gs_cookie_offset == -2);
        CHECK(table1->header.eh_cookie_offset == -0x14);
        CHECK(table1->record_count == 3);
        CHECK(table1->filtered_count == 2);
        CHECK(table1->cleanup_count == 1);
        CHECK(table1->max_depth == 2);
        CHECK(table1->count_basis ==
              eh::Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid);
        CHECK(table1->terminator.present);
        CHECK(table1->terminator.index == 3u);
        CHECK(table1->terminator.rejection ==
              eh::Seh4ScopeRejection::ScopeRecordHandlerMissing);
        CHECK(!table1->terminator.reason.empty());
        CHECK(table1->records.size() == 3);
        if (table1->records.size() == 3) {
            CHECK(table1->records[0].index == 0u);
            CHECK(table1->records[0].enclosing_terminal);
            CHECK(table1->records[0].filter_present);
            CHECK(table1->records[0].filter_executable);
            CHECK(table1->records[0].handler_executable);
            CHECK(table1->records[0].depth == 1u);
            CHECK(table1->records[1].index == 1u);
            CHECK(table1->records[1].enclosing_level == 0);
            CHECK(!table1->records[1].filter_present);
            CHECK(!table1->records[1].filter_executable);
            CHECK(table1->records[1].depth == 2u);
            CHECK(table1->records[1].handler_ea == kCleanupAEa);
            CHECK(table1->records[2].index == 2u);
            CHECK(table1->records[2].filter_present);
            CHECK(table1->records[2].depth == 2u);
        }
        CHECK(table1->frame_anchors.size() == 2);
        if (table1->frame_anchors.size() == 2) {
            CHECK(table1->frame_anchors[0] == kFrameAEa);
            CHECK(table1->frame_anchors[1] == kFrameCEa);
        }
    }

    const eh::Seh4ScopeFrame* frame_b = find_frame(result, kFrameBEa);
    CHECK(frame_b != nullptr);
    if (frame_b != nullptr) {
        CHECK(frame_b->kind == eh::Seh4ScopeFrameKind::Inline);
        CHECK(frame_b->inline_frame);
        CHECK(frame_b->status == eh::Seh4ScopeStatus::Parsed);
        CHECK(frame_b->record_count == 1);
        CHECK(frame_b->filtered_count == 0);
        CHECK(frame_b->cleanup_count == 1);
        CHECK(frame_b->filter_eas.empty());
        CHECK(frame_b->cleanup_eas.size() == 1);
        if (frame_b->cleanup_eas.size() == 1) {
            CHECK(frame_b->cleanup_eas[0] == kCleanupBEa);
        }
    }

    const eh::Seh4ScopeFrame* frame_c = find_frame(result, kFrameCEa);
    CHECK(frame_c != nullptr);
    if (frame_c != nullptr) {
        CHECK(frame_c->status == eh::Seh4ScopeStatus::Parsed);
        CHECK(frame_c->record_count == 3);
        CHECK(frame_c->filter_eas.size() == 2);
    }

    const eh::Seh4ScopeFrame* frame_d = find_frame(result, kFrameDEa);
    CHECK(frame_d != nullptr);
    if (frame_d != nullptr) {
        CHECK(frame_d->status == eh::Seh4ScopeStatus::Rejected);
        CHECK(frame_d->rejection ==
              eh::Seh4ScopeRejection::ScopeTableUnaligned);
        CHECK(frame_d->record_count == 0);
        CHECK(frame_d->has_table);
    }

    const eh::Seh4ScopeFrame* frame_e = find_frame(result, kFrameEEa);
    CHECK(frame_e != nullptr);
    if (frame_e != nullptr) {
        CHECK(frame_e->status == eh::Seh4ScopeStatus::Rejected);
        CHECK(frame_e->rejection ==
              eh::Seh4ScopeRejection::ScopeTableHeaderTruncated);
        CHECK(frame_e->record_count == 0);
    }

    const eh::Seh4ScopeFrame* frame_f = find_frame(result, kFrameFEa);
    CHECK(frame_f != nullptr);
    if (frame_f != nullptr) {
        CHECK(frame_f->status == eh::Seh4ScopeStatus::Uncertain);
        CHECK(frame_f->rejection ==
              eh::Seh4ScopeRejection::ScopeRecordTruncated);
        CHECK(frame_f->record_count == 1);
        CHECK(frame_f->cleanup_count == 1);
        CHECK(frame_f->cleanup_eas.size() == 1);
        if (frame_f->cleanup_eas.size() == 1) {
            CHECK(frame_f->cleanup_eas[0] == kCleanupFEa);
        }
    }

    const eh::Seh4ScopeTable* table6 = find_table(result, kTable6Ea);
    CHECK(table6 != nullptr);
    if (table6 != nullptr) {
        CHECK(table6->status == eh::Seh4ScopeStatus::Uncertain);
        CHECK(table6->rejection == eh::Seh4ScopeRejection::ScopeRecordTruncated);
        CHECK(table6->count_basis ==
              eh::Seh4ScopeCountBasis::RecordTruncated);
        CHECK(table6->record_count == 1);
        CHECK(table6->header_valid);
        CHECK(!table6->terminator.present);
    }

    const eh::Seh4ScopeFrame* frame_g = find_frame(result, kFrameGEa);
    CHECK(frame_g != nullptr);
    if (frame_g != nullptr) {
        CHECK(frame_g->status == eh::Seh4ScopeStatus::Rejected);
        CHECK(frame_g->rejection ==
              eh::Seh4ScopeRejection::ScopeRecordHandlerMissing);
    }
    const eh::Seh4ScopeFrame* frame_h = find_frame(result, kFrameHEa);
    CHECK(frame_h != nullptr);
    if (frame_h != nullptr) {
        CHECK(frame_h->status == eh::Seh4ScopeStatus::Rejected);
        CHECK(frame_h->rejection ==
              eh::Seh4ScopeRejection::ScopeRecordEnclosingInvalid);
    }
    const eh::Seh4ScopeFrame* frame_i = find_frame(result, kFrameIEa);
    CHECK(frame_i != nullptr);
    if (frame_i != nullptr) {
        CHECK(frame_i->status == eh::Seh4ScopeStatus::Rejected);
        CHECK(frame_i->rejection ==
              eh::Seh4ScopeRejection::ScopeRecordFilterOutsideImage);
    }

    for (const eh::Seh4ScopeFrame& frame : result.frames) {
        if (!frame.reason.empty()) {
            CHECK(frame.status != eh::Seh4ScopeStatus::Parsed);
        }
        if (frame.has_table) {
            CHECK(frame.table_index < result.tables.size());
            const eh::Seh4ScopeTable& table =
                result.tables[frame.table_index];
            CHECK(table.scope_table_ea == frame.scope_table_ea);
            CHECK(table.record_count == frame.record_count);
            CHECK(table.filtered_count == frame.filtered_count);
            CHECK(table.cleanup_count == frame.cleanup_count);
            CHECK(table.max_depth == frame.max_depth);
        }
    }
    for (const eh::Seh4ScopeTable& table : result.tables) {
        if (table.status == eh::Seh4ScopeStatus::Parsed) {
            CHECK(table.header_valid);
            CHECK(table.record_count > 0);
            CHECK(table.terminator.present);
            CHECK(table.terminator.rejection != eh::Seh4ScopeRejection::None);
            CHECK(table.count_basis ==
                  eh::Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid);
        }
        if (table.status == eh::Seh4ScopeStatus::Uncertain) {
            CHECK(table.rejection ==
                      eh::Seh4ScopeRejection::ScopeRecordTruncated ||
                  table.rejection ==
                      eh::Seh4ScopeRejection::ScopeRecordLimitReached);
        }
        if (table.status == eh::Seh4ScopeStatus::Rejected) {
            CHECK(table.rejection != eh::Seh4ScopeRejection::None);
            CHECK(!table.reason.empty());
            CHECK(table.record_count == 0);
        }
        for (const eh::Seh4ScopeRecord& record : table.records) {
            CHECK(record.index < table.records.size());
            CHECK(record.handler_executable);
            CHECK(ea_executable(image, record.handler_ea));
            CHECK(record.enclosing_terminal ||
                  (record.enclosing_level >= 0 &&
                   static_cast<u32>(record.enclosing_level) < record.index));
            CHECK(record.filter_present == (record.filter_ea != 0));
            if (record.filter_present) {
                CHECK(record.filter_executable);
                CHECK(ea_executable(image, record.filter_ea));
            } else {
                CHECK(!record.filter_executable);
            }
            CHECK(record.depth >= 1);
        }
        for (guest_ea anchor : table.frame_anchors) {
            CHECK(find_frame(result, anchor) != nullptr);
        }
    }

    // Evidence cross-check: a duplicate metadata frame is merged, not counted
    // twice.
    {
        eh::EhFuncInfoManifest duplicate_meta = metadata;
        duplicate_meta.seh4_frames.push_back(duplicate_meta.seh4_frames.front());
        eh::Seh4ScopeManifest duplicate_result;
        CHECK(eh::parse_seh4_scopes(image, recognition, &duplicate_meta,
                                    &duplicate_result, &error));
        CHECK(duplicate_result.frames_total == 9);
        CHECK(duplicate_result.duplicate_frame_evidence_merged == 1);
        CHECK(duplicate_result.metadata_input_frames == 10);
    }

    // Evidence cross-check: a recognition frame missing from metadata is
    // retained and marked uncertain; its table is still parsed.
    {
        eh::EhFuncInfoManifest missing_meta = metadata;
        const guest_ea removed_anchor = missing_meta.seh4_frames.front().anchor_ea;
        missing_meta.seh4_frames.erase(missing_meta.seh4_frames.begin());
        eh::Seh4ScopeManifest missing_result;
        CHECK(eh::parse_seh4_scopes(image, recognition, &missing_meta,
                                    &missing_result, &error));
        CHECK(missing_result.frames_total == 9);
        CHECK(missing_result.frames_missing_metadata_evidence == 1);
        const eh::Seh4ScopeFrame* removed =
            find_frame(missing_result, removed_anchor);
        CHECK(removed != nullptr);
        if (removed != nullptr) {
            CHECK(removed->status == eh::Seh4ScopeStatus::Uncertain);
            CHECK(removed->rejection ==
                  eh::Seh4ScopeRejection::FrameMissingMetadataEvidence);
            CHECK(removed->has_table);
            CHECK(removed->record_count == 3);
        }
    }

    // Evidence cross-check: a metadata-only frame is retained and marked
    // uncertain; its table is parsed.
    {
        eh::EhFuncInfoManifest extra_meta = metadata;
        eh::EhSeh4FrameCandidate extra;
        extra.anchor_ea = kImageBase + 0x1F00;
        extra.inline_frame = false;
        extra.scope_table_ea = kTable2Ea;
        extra.handler_ea = kSeh4HandlerEa;
        extra_meta.seh4_frames.push_back(extra);
        eh::Seh4ScopeManifest extra_result;
        CHECK(eh::parse_seh4_scopes(image, recognition, &extra_meta,
                                    &extra_result, &error));
        CHECK(extra_result.frames_total == 10);
        CHECK(extra_result.frames_missing_recognition_evidence == 1);
        const eh::Seh4ScopeFrame* added =
            find_frame(extra_result, extra.anchor_ea);
        CHECK(added != nullptr);
        if (added != nullptr) {
            CHECK(added->status == eh::Seh4ScopeStatus::Uncertain);
            CHECK(added->rejection ==
                  eh::Seh4ScopeRejection::FrameMissingRecognitionEvidence);
            CHECK(added->has_table);
            CHECK(added->record_count == 1);
        }
    }

    // Evidence cross-check: differing metadata scope table is reported, and
    // recognition stays the primary fact.
    {
        eh::EhFuncInfoManifest mismatch_meta = metadata;
        const guest_ea anchor = mismatch_meta.seh4_frames.front().anchor_ea;
        mismatch_meta.seh4_frames.front().scope_table_ea = kTable3Ea;
        eh::Seh4ScopeManifest mismatch_result;
        CHECK(eh::parse_seh4_scopes(image, recognition, &mismatch_meta,
                                    &mismatch_result, &error));
        CHECK(mismatch_result.frame_evidence_mismatches == 1);
        const eh::Seh4ScopeFrame* mismatched =
            find_frame(mismatch_result, anchor);
        CHECK(mismatched != nullptr);
        if (mismatched != nullptr) {
            CHECK(mismatched->status == eh::Seh4ScopeStatus::Uncertain);
            CHECK(mismatched->rejection ==
                  eh::Seh4ScopeRejection::FrameEvidenceMismatch);
            CHECK(mismatched->scope_table_ea == kTable1Ea);
            CHECK(mismatched->record_count == 3);
        }
    }

    // Evidence cross-check: a metadata-only frame with no scope table is
    // retained and rejected with the specific missing-scope-table reason.
    {
        eh::EhFuncInfoManifest no_scope_meta = metadata;
        eh::EhSeh4FrameCandidate extra;
        extra.anchor_ea = kImageBase + 0x1F04;
        extra.inline_frame = false;
        extra.scope_table_ea = 0;
        extra.handler_ea = kSeh4HandlerEa;
        no_scope_meta.seh4_frames.push_back(extra);
        eh::Seh4ScopeManifest no_scope_result;
        CHECK(eh::parse_seh4_scopes(image, recognition, &no_scope_meta,
                                    &no_scope_result, &error));
        CHECK(no_scope_result.frames_total == 10);
        CHECK(no_scope_result.frames_missing_scope_table == 1);
        CHECK(no_scope_result.frames_missing_recognition_evidence == 1);
        const eh::Seh4ScopeFrame* added =
            find_frame(no_scope_result, extra.anchor_ea);
        CHECK(added != nullptr);
        if (added != nullptr) {
            CHECK(added->status == eh::Seh4ScopeStatus::Rejected);
            CHECK(added->rejection ==
                  eh::Seh4ScopeRejection::FrameScopeTableMissing);
            CHECK(!added->has_table);
            CHECK(added->record_count == 0);
        }
    }

    // The optional metadata manifest can be omitted; recognition-only frames
    // are then accepted as parsed (no missing-metadata noise).
    {
        eh::Seh4ScopeManifest recognition_only;
        CHECK(eh::parse_seh4_scopes(image, recognition, nullptr,
                                    &recognition_only, &error));
        CHECK(recognition_only.frames_total == 9);
        CHECK(recognition_only.frames_parsed == 3);
        CHECK(recognition_only.frames_uncertain == 1);
        CHECK(recognition_only.frames_rejected == 5);
        CHECK(recognition_only.frames_missing_metadata_evidence == 0);
        CHECK(recognition_only.metadata_input_frames == 0);
    }

    // Null output is an error; no partial success.
    {
        std::string null_error = "stale";
        CHECK(!eh::parse_seh4_scopes(image, recognition, &metadata, nullptr,
                                     &null_error));
        CHECK(!null_error.empty());
    }
}

struct DesignReference {
    std::size_t frames = 39;
    std::size_t prolog4 = 38;
    std::size_t inline_frames = 1;
    std::size_t tables = 39;
    std::size_t records = 47;
    std::size_t filtered = 14;
    std::size_t cleanup = 33;
    std::size_t frames_with_filter = 14;
    std::size_t frames_with_cleanup = 27;
    std::size_t frames_mixed = 2;
    std::size_t frames_filter_only = 12;
    std::size_t frames_cleanup_only = 25;
    std::size_t frames_no_records = 0;
    std::size_t max_depth = 2;
};

void print_delta(const char* name, std::size_t actual, std::size_t design) {
    const long long delta = static_cast<long long>(actual) -
                            static_cast<long long>(design);
    std::printf("[seh4-ref] %-28s design=%zu actual=%zu delta=%+lld\n", name,
                design, actual, delta);
}

void test_real(const std::string& asset_path) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(asset_path, image, &error)) {
        std::fprintf(stderr, "FAIL: cannot load real AGE asset: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    eh::EhRecognitionManifest recognition;
    if (!eh::recognize_eh_patterns(image, &recognition, &error)) {
        std::fprintf(stderr, "FAIL: recognition failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    eh::EhFuncInfoManifest metadata;
    if (!eh::parse_eh_metadata(image, recognition, &metadata, &error)) {
        std::fprintf(stderr, "FAIL: metadata parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    eh::Seh4ScopeManifest result;
    if (!eh::parse_seh4_scopes(image, recognition, &metadata, &result,
                               &error)) {
        std::fprintf(stderr, "FAIL: SEH4 scope parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    std::printf(
        "[seh4] frames total/prolog4/inline=%zu/%zu/%zu "
        "parsed/uncertain/rejected=%zu/%zu/%zu\n",
        result.frames_total, result.frames_prolog4, result.frames_inline,
        result.frames_parsed, result.frames_uncertain, result.frames_rejected);
    std::printf(
        "[seh4] tables total/parsed/uncertain/rejected=%zu/%zu/%zu/%zu "
        "empty=%zu shared=%zu frames_on_shared=%zu\n",
        result.tables_total, result.tables_parsed, result.tables_uncertain,
        result.tables_rejected, result.tables_with_no_records,
        result.shared_scope_tables, result.frames_on_shared_scope_tables);
    std::printf(
        "[seh4] records total/filtered/cleanup=%zu/%zu/%zu max_depth=%zu "
        "frames(filter/cleanup/mixed/filter_only/cleanup_only/none)="
        "%zu/%zu/%zu/%zu/%zu/%zu\n",
        result.records_total, result.filtered_records,
        result.cleanup_records, result.max_depth,
        result.frames_with_filter_records,
        result.frames_with_cleanup_records, result.frames_mixed,
        result.frames_filter_only, result.frames_cleanup_only,
        result.frames_with_no_records);
    std::printf(
        "[seh4] evidence recognition/metadata=%zu/%zu "
        "missing_recognition/metadata=%zu/%zu mismatches=%zu merged=%zu "
        "missing_scope_table=%zu input_prologue_rejected=%zu\n",
        result.frames_with_recognition_evidence,
        result.frames_with_metadata_evidence,
        result.frames_missing_recognition_evidence,
        result.frames_missing_metadata_evidence,
        result.frame_evidence_mismatches,
        result.duplicate_frame_evidence_merged,
        result.frames_missing_scope_table,
        result.input_seh4_prologue_rejected);

    // Mechanical invariants of the parse, not design-reference number
    // assertions.
    CHECK(result.frames_total ==
          result.frames_prolog4 + result.frames_inline);
    CHECK(result.frames_total ==
          result.frames_parsed + result.frames_uncertain +
              result.frames_rejected);
    CHECK(result.tables_total ==
          result.tables_parsed + result.tables_uncertain +
              result.tables_rejected);
    CHECK(result.records_total ==
          result.filtered_records + result.cleanup_records);
    CHECK(result.frames_with_filter_records ==
          result.frames_mixed + result.frames_filter_only);
    CHECK(result.frames_with_cleanup_records ==
          result.frames_mixed + result.frames_cleanup_only);
    CHECK(result.frames_mixed + result.frames_filter_only +
              result.frames_cleanup_only + result.frames_with_no_records ==
          result.frames_total);
    CHECK(result.frames_with_recognition_evidence == result.frames_total);
    CHECK(result.frames_with_metadata_evidence == result.frames_total);
    CHECK(result.frames_missing_recognition_evidence == 0);
    CHECK(result.frames_missing_metadata_evidence == 0);
    CHECK(result.frame_evidence_mismatches == 0);
    CHECK(result.duplicate_frame_evidence_merged == 0);
    CHECK(result.frames_missing_scope_table == 0);
    CHECK(result.frames_parsed > 0);
    CHECK(result.tables_parsed > 0);
    CHECK(result.records_total > 0);
    CHECK(result.frames_total == metadata.seh4_frames.size());
    CHECK(result.frames_total == result.recognition_input_frames);
    CHECK(result.frames_total == result.metadata_input_frames);

    // Every accepted real frame is expected to parse completely in this
    // slice; rejected/uncertain frames are retained and would be printed
    // below.
    CHECK(result.frames_rejected == 0);
    CHECK(result.frames_uncertain == 0);

    for (const eh::Seh4ScopeFrame& frame : result.frames) {
        CHECK(frame.has_table);
        CHECK(frame.status == eh::Seh4ScopeStatus::Parsed);
        CHECK(frame.rejection == eh::Seh4ScopeRejection::None);
        CHECK(frame.reason.empty());
        CHECK(frame.record_count > 0);
        CHECK(frame.filter_eas.size() == frame.filtered_count);
        CHECK(frame.cleanup_eas.size() == frame.cleanup_count);
        CHECK(frame.has_table && frame.table_index < result.tables.size());
        if (frame.has_table && frame.table_index < result.tables.size()) {
            const eh::Seh4ScopeTable& table =
                result.tables[frame.table_index];
            CHECK(table.scope_table_ea == frame.scope_table_ea);
            CHECK(table.record_count == frame.record_count);
            CHECK(table.filtered_count == frame.filtered_count);
            CHECK(table.cleanup_count == frame.cleanup_count);
            CHECK(table.max_depth == frame.max_depth);
        }
        for (guest_ea filter_ea : frame.filter_eas) {
            CHECK(ea_executable(image, filter_ea));
        }
        for (guest_ea cleanup_ea : frame.cleanup_eas) {
            CHECK(ea_executable(image, cleanup_ea));
        }
    }
    for (const eh::Seh4ScopeTable& table : result.tables) {
        CHECK(table.header_valid);
        CHECK(table.record_count > 0);
        CHECK(table.records.size() == table.record_count);
        CHECK(table.filtered_count + table.cleanup_count ==
              table.record_count);
        CHECK(table.status == eh::Seh4ScopeStatus::Parsed);
        CHECK(table.count_basis ==
              eh::Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid);
        CHECK(table.terminator.present);
        CHECK(table.terminator.rejection != eh::Seh4ScopeRejection::None);
        CHECK(!table.terminator.reason.empty());
        CHECK(table.terminator.index == table.records.size());
        for (const eh::Seh4ScopeRecord& record : table.records) {
            CHECK(record.index < table.records.size());
            CHECK(record.scope_table_ea == table.scope_table_ea);
            CHECK(record.enclosing_terminal ||
                  (record.enclosing_level >= 0 &&
                   static_cast<u32>(record.enclosing_level) < record.index));
            CHECK(record.handler_executable);
            CHECK(ea_executable(image, record.handler_ea));
            CHECK(record.filter_present == (record.filter_ea != 0));
            if (record.filter_present) {
                CHECK(record.filter_executable);
                CHECK(ea_executable(image, record.filter_ea));
            } else {
                CHECK(!record.filter_executable);
            }
            CHECK(record.depth >= 1);
            if (record.enclosing_terminal) {
                CHECK(record.depth == 1);
            } else {
                CHECK(record.enclosing_level >= 0 &&
                      static_cast<u32>(record.enclosing_level) <
                          table.records.size());
                if (record.enclosing_level >= 0) {
                    CHECK(record.depth ==
                          table.records[static_cast<std::size_t>(
                              record.enclosing_level)]
                                  .depth +
                              1);
                }
            }
        }
        for (guest_ea anchor : table.frame_anchors) {
            CHECK(find_frame(result, anchor) != nullptr);
        }
    }

    std::size_t printed_frames = 0;
    for (const eh::Seh4ScopeFrame& frame : result.frames) {
        if (printed_frames >= 4) {
            break;
        }
        std::printf(
            "    frame anchor=0x%08X kind=%s scope=0x%08X handler=0x%08X "
            "status=%s records=%u(filtered=%u cleanup=%u) depth=%u "
            "basis=%s\n",
            frame.anchor_ea,
            eh::seh4_scope_frame_kind_name(frame.kind),
            frame.scope_table_ea, frame.handler_ea,
            eh::seh4_scope_status_name(frame.status),
            frame.record_count, frame.filtered_count, frame.cleanup_count,
            frame.max_depth,
            frame.has_table
                ? eh::seh4_scope_count_basis_name(
                      result.tables[frame.table_index].count_basis)
                : "n/a");
        ++printed_frames;
    }
    std::size_t printed_records = 0;
    for (const eh::Seh4ScopeTable& table : result.tables) {
        for (const eh::Seh4ScopeRecord& record : table.records) {
            if (printed_records >= 6) {
                break;
            }
            std::printf(
                "    record table=0x%08X idx=%u ea=0x%08X enclosing=%d "
                "filter=0x%08X handler=0x%08X kind=%s depth=%u\n",
                table.scope_table_ea, record.index, record.record_ea,
                record.enclosing_level, record.filter_ea, record.handler_ea,
                record.filter_present ? "filtered" : "cleanup", record.depth);
            ++printed_records;
        }
        if (printed_records >= 6) {
            break;
        }
    }
    for (const eh::Seh4ScopeFrame& frame : result.frames) {
        if (frame.status == eh::Seh4ScopeStatus::Parsed) {
            continue;
        }
        std::printf(
            "[seh4-unresolved] frame anchor=0x%08X status=%s rejection=%s "
            "reason=%s\n",
            frame.anchor_ea, eh::seh4_scope_status_name(frame.status),
            eh::seh4_scope_rejection_name(frame.rejection),
            frame.reason.c_str());
    }

    const DesignReference ref;
    print_delta("frames", result.frames_total, ref.frames);
    print_delta("prolog4", result.frames_prolog4, ref.prolog4);
    print_delta("inline", result.frames_inline, ref.inline_frames);
    print_delta("tables", result.tables_total, ref.tables);
    print_delta("records", result.records_total, ref.records);
    print_delta("filtered_records", result.filtered_records, ref.filtered);
    print_delta("cleanup_records", result.cleanup_records, ref.cleanup);
    print_delta("frames_with_filter", result.frames_with_filter_records,
                ref.frames_with_filter);
    print_delta("frames_with_cleanup", result.frames_with_cleanup_records,
                ref.frames_with_cleanup);
    print_delta("frames_mixed", result.frames_mixed, ref.frames_mixed);
    print_delta("frames_filter_only", result.frames_filter_only,
                ref.frames_filter_only);
    print_delta("frames_cleanup_only", result.frames_cleanup_only,
                ref.frames_cleanup_only);
    print_delta("frames_no_records", result.frames_with_no_records,
                ref.frames_no_records);
    print_delta("max_depth", result.max_depth, ref.max_depth);
}

}  // namespace

int main(int argc, char** argv) {
    std::string asset_path;
    if (argc > 1) {
        asset_path = argv[1];
    }

    test_synthetic();
    if (!asset_path.empty()) {
        test_real(asset_path);
    } else {
        std::printf("[seh4] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
