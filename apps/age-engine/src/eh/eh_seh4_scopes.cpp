// Module 06 C++ EH + SEH4 SEH4 scope-table metadata first slice (E1/S0-1
// precursor). Reads the guest scope table referenced by accepted SEH4 frames.
// It does not read `.c`, `.lst`, the AOT closure, EA tables, names, hashes or
// pins. See eh_seh4_scopes.h for the non-goals and the count-inference rule.

#include "eh/eh_seh4_scopes.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace age::engine::eh {
namespace {

// Structural guard against an unbounded scan when no invalid terminator is
// ever seen. This is not a guest fact and is not a scope count.
constexpr std::size_t kMaxScopeRecords = 1024;
constexpr std::size_t kScopeHeaderSize = 16;
constexpr std::size_t kScopeRecordSize = 12;

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
    return std::string(buffer);
}

struct EaLocation {
    const loader::PeSection* section = nullptr;
    u32 section_index = 0;
    u32 rva = 0;
};

enum class EaSectionResult { Ok, OutsideImage, NotInSection };

EaSectionResult locate_section(const loader::PeImage& image, guest_ea ea,
                               EaLocation* out) {
    if (ea < image.image_base) {
        return EaSectionResult::OutsideImage;
    }
    const u64 rva64 = static_cast<u64>(ea) - image.image_base;
    if (rva64 >= static_cast<u64>(image.size_of_image) ||
        rva64 > 0xFFFFFFFFull) {
        return EaSectionResult::OutsideImage;
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) {
        return EaSectionResult::NotInSection;
    }
    if (out != nullptr) {
        out->section = section;
        out->section_index = static_cast<u32>(section - image.sections.data());
        out->rva = rva;
    }
    return EaSectionResult::Ok;
}

bool raw_backed(const loader::PeImage& image, const EaLocation& loc) {
    if (loc.section == nullptr) {
        return false;
    }
    const u32 span = std::min<u32>(loc.section->vsize, loc.section->raw_size);
    if (loc.rva < loc.section->va) {
        return false;
    }
    const u32 offset_in = loc.rva - loc.section->va;
    if (offset_in >= span) {
        return false;
    }
    const u64 file_offset =
        static_cast<u64>(loc.section->raw_offset) + offset_in;
    return file_offset < image.bytes.size();
}

// Raw-backed bytes available at an EA, limited by the section's raw-backed
// span and the file bytes actually present.
bool raw_view_at(const loader::PeImage& image, guest_ea ea,
                 std::size_t* file_offset, std::size_t* available) {
    EaLocation loc;
    if (locate_section(image, ea, &loc) != EaSectionResult::Ok) {
        return false;
    }
    if (!raw_backed(image, loc)) {
        return false;
    }
    const u32 span = std::min<u32>(loc.section->vsize, loc.section->raw_size);
    const u32 offset_in = loc.rva - loc.section->va;
    const u64 file = static_cast<u64>(loc.section->raw_offset) + offset_in;
    const u64 avail =
        std::min<u64>(static_cast<u64>(span) - offset_in,
                      static_cast<u64>(image.bytes.size()) - file);
    if (file_offset != nullptr) {
        *file_offset = static_cast<std::size_t>(file);
    }
    if (available != nullptr) {
        *available = static_cast<std::size_t>(avail);
    }
    return true;
}

enum class ExecResult { Ok, OutsideImage, NotInSection, NotExecutable };

ExecResult classify_exec(const loader::PeImage& image, guest_ea ea) {
    EaLocation loc;
    const EaSectionResult r = locate_section(image, ea, &loc);
    if (r == EaSectionResult::OutsideImage) {
        return ExecResult::OutsideImage;
    }
    if (r == EaSectionResult::NotInSection) {
        return ExecResult::NotInSection;
    }
    if (!loc.section->executable()) {
        return ExecResult::NotExecutable;
    }
    return ExecResult::Ok;
}

Seh4ScopeRejection exec_to_rejection(ExecResult result, bool filter) {
    switch (result) {
        case ExecResult::OutsideImage:
            return filter ? Seh4ScopeRejection::ScopeRecordFilterOutsideImage
                          : Seh4ScopeRejection::ScopeRecordHandlerOutsideImage;
        case ExecResult::NotInSection:
        case ExecResult::NotExecutable:
            return filter ? Seh4ScopeRejection::ScopeRecordFilterNotExecutable
                          : Seh4ScopeRejection::ScopeRecordHandlerNotExecutable;
        case ExecResult::Ok:
            break;
    }
    return Seh4ScopeRejection::None;
}

std::string join_reason(const std::string& first, const std::string& second) {
    if (first.empty()) {
        return second;
    }
    if (second.empty()) {
        return first;
    }
    return first + "; " + second;
}

struct RecordValidation {
    Seh4ScopeRejection rejection = Seh4ScopeRejection::None;
    std::string reason;
};

RecordValidation validate_record(const loader::PeImage& image, u32 index,
                                 std::int32_t enclosing, guest_ea filter_ea,
                                 guest_ea handler_ea, guest_ea record_ea) {
    RecordValidation out;
    if (enclosing != -2 && !(enclosing >= 0 &&
                             static_cast<u32>(enclosing) < index)) {
        out.rejection = Seh4ScopeRejection::ScopeRecordEnclosingInvalid;
        out.reason = "record " + std::to_string(index) + " at " +
                     hex32(static_cast<u32>(record_ea)) +
                     ": EnclosingLevel " + std::to_string(enclosing) +
                     " is neither -2 nor an earlier record index";
        return out;
    }
    if (handler_ea == 0) {
        out.rejection = Seh4ScopeRejection::ScopeRecordHandlerMissing;
        out.reason = "record " + std::to_string(index) + " at " +
                     hex32(static_cast<u32>(record_ea)) +
                     ": HandlerFunc is 0";
        return out;
    }
    const ExecResult handler = classify_exec(image, handler_ea);
    if (handler != ExecResult::Ok) {
        out.rejection = exec_to_rejection(handler, false);
        out.reason = "record " + std::to_string(index) + " at " +
                     hex32(static_cast<u32>(record_ea)) + ": HandlerFunc " +
                     hex32(static_cast<u32>(handler_ea)) +
                     (handler == ExecResult::OutsideImage
                          ? " is outside the image"
                          : " is not in an executable section");
        return out;
    }
    if (filter_ea != 0) {
        const ExecResult filter = classify_exec(image, filter_ea);
        if (filter != ExecResult::Ok) {
            out.rejection = exec_to_rejection(filter, true);
            out.reason = "record " + std::to_string(index) + " at " +
                         hex32(static_cast<u32>(record_ea)) + ": FilterFunc " +
                         hex32(static_cast<u32>(filter_ea)) +
                         (filter == ExecResult::OutsideImage
                              ? " is outside the image"
                              : " is not in an executable section");
            return out;
        }
    }
    return out;
}

Seh4ScopeTable parse_scope_table(const loader::PeImage& image,
                                 guest_ea table_ea) {
    Seh4ScopeTable table;
    table.scope_table_ea = table_ea;

    EaLocation loc;
    const EaSectionResult loc_result =
        locate_section(image, table_ea, &loc);
    if (loc_result == EaSectionResult::OutsideImage) {
        table.status = Seh4ScopeStatus::Rejected;
        table.rejection = Seh4ScopeRejection::ScopeTableOutsideImage;
        table.reason = "scope table " + hex32(static_cast<u32>(table_ea)) +
                       " is outside the image";
        return table;
    }
    if (loc_result == EaSectionResult::NotInSection) {
        table.status = Seh4ScopeStatus::Rejected;
        table.rejection = Seh4ScopeRejection::ScopeTableNotInSection;
        table.reason = "scope table " + hex32(static_cast<u32>(table_ea)) +
                       " is not inside a section";
        return table;
    }
    table.rva = loc.rva;
    table.section_index = loc.section_index;
    table.section_name = loc.section->name;
    if (!raw_backed(image, loc)) {
        table.status = Seh4ScopeStatus::Rejected;
        table.rejection = Seh4ScopeRejection::ScopeTableNotRawBacked;
        table.reason = "scope table " + hex32(static_cast<u32>(table_ea)) +
                       " is not raw-backed";
        return table;
    }
    if ((table_ea & 3u) != 0) {
        table.status = Seh4ScopeStatus::Rejected;
        table.rejection = Seh4ScopeRejection::ScopeTableUnaligned;
        table.reason = "scope table " + hex32(static_cast<u32>(table_ea)) +
                       " is not 4-byte aligned";
        return table;
    }

    std::size_t file = 0;
    std::size_t avail = 0;
    if (!raw_view_at(image, table_ea, &file, &avail)) {
        table.status = Seh4ScopeStatus::Rejected;
        table.rejection = Seh4ScopeRejection::ScopeTableNotRawBacked;
        table.reason = "scope table " + hex32(static_cast<u32>(table_ea)) +
                       " has no raw-backed bytes";
        return table;
    }
    if (avail < kScopeHeaderSize) {
        table.status = Seh4ScopeStatus::Rejected;
        table.rejection = Seh4ScopeRejection::ScopeTableHeaderTruncated;
        table.reason = "scope table " + hex32(static_cast<u32>(table_ea)) +
                       ": only " + std::to_string(avail) +
                       " raw-backed bytes are available for the 16-byte header";
        return table;
    }

    u32 raw_words[4] = {0, 0, 0, 0};
    for (std::size_t i = 0; i < 4; ++i) {
        std::memcpy(&raw_words[i],
                    image.bytes.data() + file + i * sizeof(u32),
                    sizeof(u32));
        table.header.raw[i] = raw_words[i];
    }
    table.header.gs_cookie_offset = static_cast<std::int32_t>(raw_words[0]);
    table.header.gs_cookie_xor_offset = static_cast<std::int32_t>(raw_words[1]);
    table.header.eh_cookie_offset = static_cast<std::int32_t>(raw_words[2]);
    table.header.eh_cookie_xor_offset = static_cast<std::int32_t>(raw_words[3]);
    table.header_valid = true;

    for (std::size_t i = 0;; ++i) {
        if (i >= kMaxScopeRecords) {
            table.status = Seh4ScopeStatus::Uncertain;
            table.rejection = Seh4ScopeRejection::ScopeRecordLimitReached;
            table.count_basis = Seh4ScopeCountBasis::LimitReached;
            table.reason = "scope table " +
                           hex32(static_cast<u32>(table_ea)) +
                           ": more than " + std::to_string(kMaxScopeRecords) +
                           " records validated; no invalid terminator";
            return table;
        }
        const u64 record_offset =
            static_cast<u64>(kScopeHeaderSize) +
            static_cast<u64>(i) * kScopeRecordSize;
        if (record_offset > static_cast<u64>(avail) ||
            static_cast<u64>(avail) - record_offset < kScopeRecordSize) {
            table.status = Seh4ScopeStatus::Uncertain;
            table.rejection = Seh4ScopeRejection::ScopeRecordTruncated;
            table.count_basis = Seh4ScopeCountBasis::RecordTruncated;
            table.reason = "scope table " +
                           hex32(static_cast<u32>(table_ea)) + ": record " +
                           std::to_string(i) +
                           " is truncated by the raw-backed span";
            return table;
        }

        const guest_ea record_ea =
            table_ea + static_cast<guest_ea>(record_offset);
        u32 words[3] = {0, 0, 0};
        for (std::size_t w = 0; w < 3; ++w) {
            std::memcpy(&words[w],
                        image.bytes.data() + file + record_offset +
                            w * sizeof(u32),
                        sizeof(u32));
        }
        const std::int32_t enclosing = static_cast<std::int32_t>(words[0]);
        const guest_ea filter_ea = words[1];
        const guest_ea handler_ea = words[2];
        const RecordValidation validation = validate_record(
            image, static_cast<u32>(i), enclosing, filter_ea, handler_ea,
            record_ea);
        if (validation.rejection != Seh4ScopeRejection::None) {
            Seh4ScopeTerminator terminator;
            terminator.present = true;
            terminator.record_ea = record_ea;
            terminator.index = static_cast<u32>(i);
            terminator.raw_enclosing_level = enclosing;
            terminator.raw_filter_ea = filter_ea;
            terminator.raw_handler_ea = handler_ea;
            terminator.rejection = validation.rejection;
            terminator.reason = validation.reason;
            table.terminator = terminator;
            if (i == 0) {
                table.status = Seh4ScopeStatus::Rejected;
                table.rejection = validation.rejection;
                table.count_basis = Seh4ScopeCountBasis::NotParsed;
                table.reason = validation.reason;
            } else {
                table.status = Seh4ScopeStatus::Parsed;
                table.rejection = Seh4ScopeRejection::None;
                table.count_basis =
                    Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid;
                table.reason.clear();
            }
            return table;
        }

        Seh4ScopeRecord record;
        record.scope_table_ea = table_ea;
        record.record_ea = record_ea;
        record.index = static_cast<u32>(i);
        record.enclosing_level = enclosing;
        record.enclosing_terminal = enclosing == -2;
        record.filter_ea = filter_ea;
        record.handler_ea = handler_ea;
        record.filter_present = filter_ea != 0;
        record.filter_executable = filter_ea != 0;
        record.handler_executable = true;
        record.depth =
            enclosing == -2 ? 1u : table.records[static_cast<std::size_t>(
                                              enclosing)]
                                          .depth +
                                          1u;
        if (record.filter_present) {
            ++table.filtered_count;
        } else {
            ++table.cleanup_count;
        }
        table.max_depth = std::max(table.max_depth, record.depth);
        table.records.push_back(record);
        table.record_count = static_cast<u32>(table.records.size());
    }
}

struct FrameDraft {
    Seh4ScopeFrame frame;
    bool frame_rejected = false;
    bool frame_uncertain = false;
    // A rejected issue dominates an uncertain issue when both are present.
    bool frame_rejection_is_rejection = false;
    Seh4ScopeRejection frame_rejection = Seh4ScopeRejection::None;
    std::string frame_reason;
};

struct RawFrame {
    guest_ea anchor_ea = 0;
    guest_ea scope_table_ea = 0;
    guest_ea handler_ea = 0;
    bool inline_frame = false;
};

void apply_frame_issue(FrameDraft* draft, bool rejected,
                       Seh4ScopeRejection rejection,
                       const std::string& reason) {
    if (rejected) {
        draft->frame_rejected = true;
    } else {
        draft->frame_uncertain = true;
    }
    if (draft->frame_rejection == Seh4ScopeRejection::None ||
        (rejected && !draft->frame_rejection_is_rejection)) {
        draft->frame_rejection = rejection;
        draft->frame_reason = reason;
        draft->frame_rejection_is_rejection = rejected;
    } else {
        draft->frame_reason = join_reason(draft->frame_reason, reason);
    }
}

}  // namespace

const char* seh4_scope_frame_kind_name(Seh4ScopeFrameKind kind) noexcept {
    switch (kind) {
        case Seh4ScopeFrameKind::PrologueHelper: return "prologue_helper";
        case Seh4ScopeFrameKind::Inline: return "inline";
    }
    return "unknown";
}

const char* seh4_scope_status_name(Seh4ScopeStatus status) noexcept {
    switch (status) {
        case Seh4ScopeStatus::Parsed: return "parsed";
        case Seh4ScopeStatus::Uncertain: return "uncertain";
        case Seh4ScopeStatus::Rejected: return "rejected";
    }
    return "unknown";
}

const char* seh4_scope_rejection_name(
    Seh4ScopeRejection rejection) noexcept {
    switch (rejection) {
        case Seh4ScopeRejection::None: return "none";
        case Seh4ScopeRejection::FrameEvidenceMismatch:
            return "frame_evidence_mismatch";
        case Seh4ScopeRejection::FrameMissingRecognitionEvidence:
            return "frame_missing_recognition_evidence";
        case Seh4ScopeRejection::FrameMissingMetadataEvidence:
            return "frame_missing_metadata_evidence";
        case Seh4ScopeRejection::FrameScopeTableMissing:
            return "frame_scope_table_missing";
        case Seh4ScopeRejection::FrameHandlerMissing:
            return "frame_handler_missing";
        case Seh4ScopeRejection::FrameHandlerOutsideImage:
            return "frame_handler_outside_image";
        case Seh4ScopeRejection::FrameHandlerNotExecutable:
            return "frame_handler_not_executable";
        case Seh4ScopeRejection::ScopeTableOutsideImage:
            return "scope_table_outside_image";
        case Seh4ScopeRejection::ScopeTableNotInSection:
            return "scope_table_not_in_section";
        case Seh4ScopeRejection::ScopeTableNotRawBacked:
            return "scope_table_not_raw_backed";
        case Seh4ScopeRejection::ScopeTableUnaligned:
            return "scope_table_unaligned";
        case Seh4ScopeRejection::ScopeTableHeaderTruncated:
            return "scope_table_header_truncated";
        case Seh4ScopeRejection::ScopeRecordTruncated:
            return "scope_record_truncated";
        case Seh4ScopeRejection::ScopeRecordEnclosingInvalid:
            return "scope_record_enclosing_invalid";
        case Seh4ScopeRejection::ScopeRecordFilterOutsideImage:
            return "scope_record_filter_outside_image";
        case Seh4ScopeRejection::ScopeRecordFilterNotExecutable:
            return "scope_record_filter_not_executable";
        case Seh4ScopeRejection::ScopeRecordHandlerMissing:
            return "scope_record_handler_missing";
        case Seh4ScopeRejection::ScopeRecordHandlerOutsideImage:
            return "scope_record_handler_outside_image";
        case Seh4ScopeRejection::ScopeRecordHandlerNotExecutable:
            return "scope_record_handler_not_executable";
        case Seh4ScopeRejection::ScopeRecordLimitReached:
            return "scope_record_limit_reached";
    }
    return "unknown";
}

const char* seh4_scope_count_basis_name(Seh4ScopeCountBasis basis) noexcept {
    switch (basis) {
        case Seh4ScopeCountBasis::NotParsed: return "not_parsed";
        case Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid:
            return "validated_prefix_until_invalid";
        case Seh4ScopeCountBasis::RecordTruncated:
            return "record_truncated";
        case Seh4ScopeCountBasis::LimitReached: return "limit_reached";
    }
    return "unknown";
}

bool parse_seh4_scopes(const loader::PeImage& image,
                       const EhRecognitionManifest& recognition,
                       const EhFuncInfoManifest* metadata,
                       Seh4ScopeManifest* out, std::string* error) {
    if (out == nullptr) {
        return fail(error, "parse_seh4_scopes: null output manifest");
    }
    if (error != nullptr) {
        error->clear();
    }
    *out = Seh4ScopeManifest{};

    Seh4ScopeManifest result;
    const bool cross_check = metadata != nullptr;

    std::map<guest_ea, RawFrame> recognition_frames;
    for (const EhCandidate& candidate : recognition.candidates) {
        if (candidate.status != EhCandidateStatus::PatternCandidate) {
            continue;
        }
        const bool prolog4 =
            candidate.kind == EhPatternKind::Seh4PrologueHelperCall;
        const bool inline_frame =
            candidate.kind == EhPatternKind::Seh4InlinePrologue;
        if (!prolog4 && !inline_frame) {
            continue;
        }
        ++result.recognition_input_frames;
        RawFrame raw;
        raw.anchor_ea = candidate.ea;
        raw.scope_table_ea =
            candidate.has_scope_table_ea ? candidate.scope_table_ea : 0;
        raw.handler_ea =
            candidate.has_handler_ea ? candidate.handler_ea : 0;
        raw.inline_frame = inline_frame;
        const auto inserted = recognition_frames.emplace(candidate.ea, raw);
        if (!inserted.second) {
            ++result.duplicate_frame_evidence_merged;
        }
    }

    std::map<guest_ea, RawFrame> metadata_frames;
    if (metadata != nullptr) {
        result.metadata_input_frames = metadata->seh4_frames.size();
        result.input_seh4_prologue_rejected =
            metadata->seh4_prologue_rejected;
        for (const EhSeh4FrameCandidate& frame : metadata->seh4_frames) {
            RawFrame raw;
            raw.anchor_ea = frame.anchor_ea;
            raw.scope_table_ea = frame.scope_table_ea;
            raw.handler_ea = frame.handler_ea;
            raw.inline_frame = frame.inline_frame;
            const auto inserted = metadata_frames.emplace(frame.anchor_ea, raw);
            if (!inserted.second) {
                ++result.duplicate_frame_evidence_merged;
            }
        }
    } else {
        result.input_seh4_prologue_rejected =
            recognition.seh4_prologue_rejected;
    }

    std::set<guest_ea> anchors;
    for (const auto& item : recognition_frames) {
        anchors.insert(item.first);
    }
    for (const auto& item : metadata_frames) {
        anchors.insert(item.first);
    }

    std::vector<FrameDraft> drafts;
    drafts.reserve(anchors.size());
    std::set<guest_ea> table_eas;

    for (guest_ea anchor : anchors) {
        FrameDraft draft;
        Seh4ScopeFrame& frame = draft.frame;
        frame.anchor_ea = anchor;

        const auto rec_it = recognition_frames.find(anchor);
        const auto meta_it = metadata_frames.find(anchor);
        const bool has_rec = rec_it != recognition_frames.end();
        const bool has_meta = meta_it != metadata_frames.end();
        frame.has_recognition_evidence = has_rec;
        frame.has_metadata_evidence = has_meta;

        const RawFrame* primary = has_rec ? &rec_it->second
                                          : &meta_it->second;
        frame.scope_table_ea = primary->scope_table_ea;
        frame.handler_ea = primary->handler_ea;
        frame.inline_frame = primary->inline_frame;
        frame.kind = frame.inline_frame ? Seh4ScopeFrameKind::Inline
                                        : Seh4ScopeFrameKind::PrologueHelper;

        if (cross_check) {
            if (has_rec && has_meta) {
                const RawFrame& rec = rec_it->second;
                const RawFrame& meta = meta_it->second;
                if (rec.inline_frame != meta.inline_frame ||
                    rec.scope_table_ea != meta.scope_table_ea ||
                    rec.handler_ea != meta.handler_ea) {
                    ++result.frame_evidence_mismatches;
                    apply_frame_issue(
                        &draft, false,
                        Seh4ScopeRejection::FrameEvidenceMismatch,
                        "recognition/metadata frame evidence differs: "
                        "recognition(kind=" +
                            std::string(rec.inline_frame ? "inline"
                                                         : "prolog4") +
                            ", scope=" + hex32(static_cast<u32>(
                                                 rec.scope_table_ea)) +
                            ", handler=" +
                            hex32(static_cast<u32>(rec.handler_ea)) +
                            ") metadata(kind=" +
                            std::string(meta.inline_frame ? "inline"
                                                          : "prolog4") +
                            ", scope=" + hex32(static_cast<u32>(
                                                 meta.scope_table_ea)) +
                            ", handler=" +
                            hex32(static_cast<u32>(meta.handler_ea)) + ")");
                    // Recognition is the primary fact here; metadata's
                    // differing table is retained in the reason, not silently
                    // parsed as a second frame.
                }
            } else if (has_rec) {
                ++result.frames_missing_metadata_evidence;
                apply_frame_issue(
                    &draft, false,
                    Seh4ScopeRejection::FrameMissingMetadataEvidence,
                    "accepted recognition SEH4 frame is absent from the "
                    "metadata manifest");
            } else {
                ++result.frames_missing_recognition_evidence;
                apply_frame_issue(
                    &draft, false,
                    Seh4ScopeRejection::FrameMissingRecognitionEvidence,
                    "metadata SEH4 frame is absent from the recognition "
                    "manifest; retained as metadata-only evidence");
            }
        }

        if (frame.handler_ea == 0) {
            apply_frame_issue(&draft, true,
                              Seh4ScopeRejection::FrameHandlerMissing,
                              "frame handler is 0");
        } else {
            const ExecResult handler = classify_exec(image, frame.handler_ea);
            if (handler == ExecResult::OutsideImage) {
                apply_frame_issue(
                    &draft, true,
                    Seh4ScopeRejection::FrameHandlerOutsideImage,
                    "frame handler " +
                        hex32(static_cast<u32>(frame.handler_ea)) +
                        " is outside the image");
            } else if (handler == ExecResult::NotInSection ||
                       handler == ExecResult::NotExecutable) {
                apply_frame_issue(
                    &draft, true,
                    Seh4ScopeRejection::FrameHandlerNotExecutable,
                    "frame handler " +
                        hex32(static_cast<u32>(frame.handler_ea)) +
                        " is not in an executable section");
            }
        }

        if (frame.scope_table_ea == 0) {
            ++result.frames_missing_scope_table;
            apply_frame_issue(&draft, true,
                              Seh4ScopeRejection::FrameScopeTableMissing,
                              "frame has no scope-table pointer");
        } else {
            table_eas.insert(frame.scope_table_ea);
        }
        drafts.push_back(std::move(draft));
    }

    std::vector<Seh4ScopeTable> tables;
    tables.reserve(table_eas.size());
    for (guest_ea table_ea : table_eas) {
        tables.push_back(parse_scope_table(image, table_ea));
    }
    std::map<guest_ea, u32> table_index_by_ea;
    for (std::size_t i = 0; i < tables.size(); ++i) {
        table_index_by_ea.emplace(tables[i].scope_table_ea,
                                  static_cast<u32>(i));
    }

    for (FrameDraft& draft : drafts) {
        Seh4ScopeFrame& frame = draft.frame;
        if (frame.scope_table_ea != 0) {
            const auto it = table_index_by_ea.find(frame.scope_table_ea);
            if (it != table_index_by_ea.end()) {
                Seh4ScopeTable& table = tables[it->second];
                frame.has_table = true;
                frame.table_index = it->second;
                frame.record_count = table.record_count;
                frame.filtered_count = table.filtered_count;
                frame.cleanup_count = table.cleanup_count;
                frame.max_depth = table.max_depth;
                for (const Seh4ScopeRecord& record : table.records) {
                    if (record.filter_present) {
                        frame.filter_eas.push_back(record.filter_ea);
                    } else {
                        frame.cleanup_eas.push_back(record.handler_ea);
                    }
                }
                table.frame_anchors.push_back(frame.anchor_ea);

                frame.status = table.status;
                frame.rejection = table.rejection;
                frame.reason = table.reason;
                if (draft.frame_rejected) {
                    if (frame.status == Seh4ScopeStatus::Parsed) {
                        frame.status = Seh4ScopeStatus::Rejected;
                        frame.rejection = draft.frame_rejection;
                        frame.reason = draft.frame_reason;
                    } else if (frame.status == Seh4ScopeStatus::Uncertain) {
                        frame.status = Seh4ScopeStatus::Rejected;
                        frame.rejection = draft.frame_rejection;
                        frame.reason =
                            join_reason(frame.reason, draft.frame_reason);
                    } else {
                        frame.reason =
                            join_reason(frame.reason, draft.frame_reason);
                    }
                } else if (draft.frame_uncertain) {
                    if (frame.status == Seh4ScopeStatus::Parsed) {
                        frame.status = Seh4ScopeStatus::Uncertain;
                        frame.rejection = draft.frame_rejection;
                        frame.reason = draft.frame_reason;
                    } else {
                        frame.reason =
                            join_reason(frame.reason, draft.frame_reason);
                    }
                }
            } else {
                frame.status = Seh4ScopeStatus::Rejected;
                frame.rejection = Seh4ScopeRejection::ScopeTableNotInSection;
                frame.reason = "scope table index lookup failed";
            }
        } else {
            frame.status = Seh4ScopeStatus::Rejected;
            frame.rejection = draft.frame_rejection;
            frame.reason = draft.frame_reason;
        }
        result.frames.push_back(std::move(draft.frame));
    }

    // Table-level accounting and frame-anchor deduplication (frames are
    // already ascending and anchors unique).
    for (Seh4ScopeTable& table : tables) {
        std::sort(table.frame_anchors.begin(), table.frame_anchors.end());
        table.frame_anchors.erase(
            std::unique(table.frame_anchors.begin(),
                        table.frame_anchors.end()),
            table.frame_anchors.end());
        if (table.frame_anchors.size() > 1) {
            ++result.shared_scope_tables;
            result.frames_on_shared_scope_tables +=
                table.frame_anchors.size();
        }
        switch (table.status) {
            case Seh4ScopeStatus::Parsed: ++result.tables_parsed; break;
            case Seh4ScopeStatus::Uncertain: ++result.tables_uncertain; break;
            case Seh4ScopeStatus::Rejected: ++result.tables_rejected; break;
        }
        if (table.record_count == 0) {
            ++result.tables_with_no_records;
        }
        result.records_total += table.record_count;
        result.filtered_records += table.filtered_count;
        result.cleanup_records += table.cleanup_count;
        result.max_depth = std::max<std::size_t>(result.max_depth,
                                                 table.max_depth);
    }
    result.tables_total = tables.size();

    for (const Seh4ScopeFrame& frame : result.frames) {
        switch (frame.status) {
            case Seh4ScopeStatus::Parsed: ++result.frames_parsed; break;
            case Seh4ScopeStatus::Uncertain: ++result.frames_uncertain; break;
            case Seh4ScopeStatus::Rejected: ++result.frames_rejected; break;
        }
        if (frame.inline_frame) {
            ++result.frames_inline;
        } else {
            ++result.frames_prolog4;
        }
        if (frame.has_recognition_evidence) {
            ++result.frames_with_recognition_evidence;
        }
        if (frame.has_metadata_evidence) {
            ++result.frames_with_metadata_evidence;
        }
        if (frame.record_count == 0) {
            ++result.frames_with_no_records;
        }
        const bool has_filter = frame.filtered_count > 0;
        const bool has_cleanup = frame.cleanup_count > 0;
        if (has_filter) {
            ++result.frames_with_filter_records;
        }
        if (has_cleanup) {
            ++result.frames_with_cleanup_records;
        }
        if (has_filter && has_cleanup) {
            ++result.frames_mixed;
        } else if (has_filter) {
            ++result.frames_filter_only;
        } else if (has_cleanup) {
            ++result.frames_cleanup_only;
        }
    }
    result.frames_total = result.frames.size();
    result.tables = std::move(tables);

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::eh
