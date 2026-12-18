// Module 06 C++ EH + SEH4 FuncInfo metadata parsing first slice (E1/S0-1
// precursor). This file consumes the 01 parsed PE image, the 03 decoder, and
// `recognize_eh_patterns`: it reads FuncInfo/TryBlockMap/HandlerType/UnwindMap
// for accepted handler stubs and derives candidate owner links plus separate
// SEH4 frame counts. It does not read `.c`, `.lst`, the AOT closure, EA tables,
// names, hashes, or pins. See eh_metadata.h for the non-goals.

#include "eh/eh_metadata.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "codegen/decode.h"
#include "codegen/ir.h"

namespace age::engine::eh {
namespace {

constexpr u32 kFuncInfoMagic = 0x19930522u;
constexpr u32 kFuncInfoMagicNumberMask = 0x1FFFFFFFu;  // 29-bit magicNumber
constexpr std::size_t kFuncInfoSize = 36;
constexpr std::size_t kUnwindEntrySize = 8;
constexpr std::size_t kTryBlockEntrySize = 20;
constexpr std::size_t kHandlerTypeSize = 16;
// __ehhandler$... bodies are short security-cookie preamble + mov/jmp stubs in
// the real image. The bound is a guard against a bad/non-stub target, not a
// semantic function extent.
constexpr std::size_t kOwnerScanLimit = 64;

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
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
    if (rva64 >= static_cast<u64>(image.size_of_image) || rva64 > 0xFFFFFFFFull) {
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
bool raw_view_at(const loader::PeImage& image, guest_ea ea, EaLocation* out,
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
    if (out != nullptr) {
        *out = loc;
    }
    if (file_offset != nullptr) {
        *file_offset = static_cast<std::size_t>(file);
    }
    if (available != nullptr) {
        *available = static_cast<std::size_t>(avail);
    }
    return true;
}

enum class RegionResult {
    Ok,
    OutsideImage,
    NotInSection,
    NotRawBacked,
    Truncated,
};

// Validate that `need` bytes starting at `ea` are all raw-backed image data.
// This is the common data boundary check for FuncInfo/UnwindMap/TryBlockMap/
// HandlerType arrays.
RegionResult classify_region(const loader::PeImage& image, guest_ea ea,
                             u64 need, EaLocation* out = nullptr,
                             std::size_t* file_offset = nullptr,
                             std::size_t* available = nullptr) {
    if (need > 0 &&
        static_cast<u64>(ea) + need > 0x100000000ull) {
        return RegionResult::OutsideImage;
    }
    EaLocation loc;
    const EaSectionResult r = locate_section(image, ea, &loc);
    if (r == EaSectionResult::OutsideImage) {
        return RegionResult::OutsideImage;
    }
    if (r == EaSectionResult::NotInSection) {
        return RegionResult::NotInSection;
    }
    if (!raw_backed(image, loc)) {
        return RegionResult::NotRawBacked;
    }
    std::size_t file = 0;
    std::size_t avail = 0;
    if (!raw_view_at(image, ea, nullptr, &file, &avail)) {
        return RegionResult::NotRawBacked;
    }
    if (need > static_cast<u64>(avail)) {
        return RegionResult::Truncated;
    }
    if (out != nullptr) {
        *out = loc;
    }
    if (file_offset != nullptr) {
        *file_offset = file;
    }
    if (available != nullptr) {
        *available = avail;
    }
    return RegionResult::Ok;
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

bool read_u32(const loader::PeImage& image, guest_ea ea, u32* value) {
    EaLocation loc;
    std::size_t file = 0;
    std::size_t avail = 0;
    if (!raw_view_at(image, ea, &loc, &file, &avail) || avail < 4) {
        return false;
    }
    std::memcpy(value, image.bytes.data() + file, 4);
    return true;
}

bool decode_at(const loader::PeImage& image, guest_ea ea,
               codegen::DecodedInsn* out) {
    EaLocation loc;
    std::size_t file = 0;
    std::size_t avail = 0;
    if (!raw_view_at(image, ea, &loc, &file, &avail)) {
        return false;
    }
    const codegen::DecodeResult decoded = codegen::decode_instruction(
        std::span<const u8>(image.bytes.data() + file, avail), ea);
    if (!decoded.ok()) {
        return false;
    }
    *out = *decoded.insn;
    return true;
}

bool reject_funcinfo(EhFuncInfoRecord* record, EhMetadataRejection rejection,
                     std::string reason) {
    record->parsed = false;
    record->rejection = rejection;
    record->reason = std::move(reason);
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
    return std::string(buffer);
}

// Parse one FuncInfo and its arrays. On success, entries are appended to the
// flat manifest lists; on failure the record carries a rejection reason and no
// entries are appended for that FuncInfo.
bool parse_funcinfo(const loader::PeImage& image, EhFuncInfoRecord* record,
                    std::vector<EhUnwindMapEntry>* unwind_entries,
                    std::vector<EhTryBlockRecord>* try_blocks,
                    std::vector<EhHandlerRecord>* handlers) {
    EaLocation loc;
    if (locate_section(image, record->funcinfo_ea, &loc) ==
        EaSectionResult::Ok) {
        record->rva = loc.rva;
        record->section_index = loc.section_index;
        record->section_name = loc.section->name;
    }

    const RegionResult fi_region =
        classify_region(image, record->funcinfo_ea, kFuncInfoSize);
    if (fi_region == RegionResult::OutsideImage ||
        fi_region == RegionResult::NotInSection) {
        return reject_funcinfo(record, EhMetadataRejection::FuncInfoOutsideImage,
                               "FuncInfo EA " +
                                   hex32(record->funcinfo_ea) +
                                   " is not in a mapped image section");
    }
    if (fi_region == RegionResult::NotRawBacked) {
        return reject_funcinfo(record, EhMetadataRejection::FuncInfoNotRawBacked,
                               "FuncInfo EA " +
                                   hex32(record->funcinfo_ea) +
                                   " is not raw-backed image data");
    }
    if (fi_region == RegionResult::Truncated) {
        return reject_funcinfo(record, EhMetadataRejection::FuncInfoTruncated,
                               "FuncInfo EA " +
                                   hex32(record->funcinfo_ea) +
                                   " has fewer than 36 raw-backed bytes");
    }

    u32 fields[9] = {};
    for (std::size_t i = 0; i < 9; ++i) {
        if (!read_u32(image, record->funcinfo_ea + static_cast<u32>(i * 4),
                      &fields[i])) {
            return reject_funcinfo(
                record, EhMetadataRejection::FuncInfoTruncated,
                "FuncInfo field " + std::to_string(i) + " at EA " +
                    hex32(record->funcinfo_ea + static_cast<u32>(i * 4)) +
                    " is not readable");
        }
    }
    record->magic = fields[0];
    record->magic_number = fields[0] & kFuncInfoMagicNumberMask;
    record->bbt_flags = fields[0] >> 29;
    record->max_state = fields[1];
    record->unwind_map_ea = fields[2];
    record->n_try_blocks = fields[3];
    record->try_block_map_ea = fields[4];
    record->n_ip_map_entries = fields[5];
    record->ip_to_state_map_ea = fields[6];
    record->es_type_list_ea = fields[7];
    record->eh_flags = fields[8];

    if (record->magic_number != kFuncInfoMagic) {
        return reject_funcinfo(
            record, EhMetadataRejection::FuncInfoMagicMismatch,
            "FuncInfo magic " + hex32(record->magic) + " has magicNumber " +
                hex32(record->magic_number) + ", expected " +
                hex32(kFuncInfoMagic));
    }
    if (record->bbt_flags != 0) {
        return reject_funcinfo(
            record, EhMetadataRejection::FuncInfoBbtFlagsNotZero,
            "FuncInfo bbtFlags=" + std::to_string(record->bbt_flags) +
                " at EA " + hex32(record->funcinfo_ea));
    }
    if (record->n_ip_map_entries != 0 ||
        record->ip_to_state_map_ea != 0) {
        return reject_funcinfo(
            record, EhMetadataRejection::UnsupportedIPMap,
            "FuncInfo IP map is non-empty (nIPMapEntries=" +
                std::to_string(record->n_ip_map_entries) +
                ", pIPToStateMap=" + hex32(record->ip_to_state_map_ea) +
                ") at EA " + hex32(record->funcinfo_ea));
    }
    if (record->es_type_list_ea != 0) {
        return reject_funcinfo(
            record, EhMetadataRejection::UnsupportedESTypeList,
            "FuncInfo pESTypeList=" + hex32(record->es_type_list_ea) +
                " is non-zero at EA " + hex32(record->funcinfo_ea));
    }
    if ((record->eh_flags & ~1u) != 0) {
        return reject_funcinfo(
            record, EhMetadataRejection::UnsupportedEHFlags,
            "FuncInfo EHFlags=" + hex32(record->eh_flags) +
                " has unsupported bits at EA " +
                hex32(record->funcinfo_ea));
    }

    std::vector<EhUnwindMapEntry> local_unwind;
    if (record->max_state > 0) {
        const u64 need = static_cast<u64>(record->max_state) * kUnwindEntrySize;
        const RegionResult r =
            classify_region(image, record->unwind_map_ea, need);
        if (r == RegionResult::OutsideImage ||
            r == RegionResult::NotInSection) {
            return reject_funcinfo(
                record, EhMetadataRejection::UnwindMapOutsideImage,
                "UnwindMap EA " + hex32(record->unwind_map_ea) +
                    " for maxState=" + std::to_string(record->max_state) +
                    " is not in a mapped image section");
        }
        if (r == RegionResult::NotRawBacked) {
            return reject_funcinfo(
                record, EhMetadataRejection::UnwindMapNotRawBacked,
                "UnwindMap EA " + hex32(record->unwind_map_ea) +
                    " for maxState=" + std::to_string(record->max_state) +
                    " is not raw-backed image data");
        }
        if (r == RegionResult::Truncated) {
            return reject_funcinfo(
                record, EhMetadataRejection::UnwindMapTruncated,
                "UnwindMap EA " + hex32(record->unwind_map_ea) +
                    " does not have maxState=" +
                    std::to_string(record->max_state) + " entries");
        }
        local_unwind.reserve(record->max_state);
        for (u32 i = 0; i < record->max_state; ++i) {
            const u64 offset = static_cast<u64>(i) * kUnwindEntrySize;
            const guest_ea entry_ea = static_cast<guest_ea>(
                static_cast<u64>(record->unwind_map_ea) + offset);
            u32 to_state = 0;
            u32 action = 0;
            if (!read_u32(image, entry_ea, &to_state) ||
                !read_u32(image, entry_ea + 4, &action)) {
                return reject_funcinfo(
                    record, EhMetadataRejection::UnwindMapTruncated,
                    "UnwindMap entry " + std::to_string(i) + " at EA " +
                        hex32(entry_ea) + " is not readable");
            }
            EhUnwindMapEntry entry;
            entry.funcinfo_ea = record->funcinfo_ea;
            entry.index = i;
            entry.to_state = static_cast<std::int32_t>(to_state);
            entry.action_ea = action;
            if (action != 0) {
                const ExecResult ex = classify_exec(image, action);
                if (ex == ExecResult::OutsideImage ||
                    ex == ExecResult::NotInSection) {
                    return reject_funcinfo(
                        record, EhMetadataRejection::UnwindActionOutsideImage,
                        "UnwindMap action at entry " + std::to_string(i) +
                            " EA " + hex32(action) +
                            " is not in a mapped image section");
                }
                if (ex == ExecResult::NotExecutable) {
                    return reject_funcinfo(
                        record, EhMetadataRejection::UnwindActionNotExecutable,
                        "UnwindMap action at entry " + std::to_string(i) +
                            " EA " + hex32(action) +
                            " is not in an executable section");
                }
                entry.action_executable = true;
            }
            local_unwind.push_back(entry);
        }
    }

    std::vector<EhTryBlockRecord> local_try_blocks;
    std::vector<EhHandlerRecord> local_handlers;
    if (record->n_try_blocks > 0) {
        const u64 need =
            static_cast<u64>(record->n_try_blocks) * kTryBlockEntrySize;
        const RegionResult r =
            classify_region(image, record->try_block_map_ea, need);
        if (r == RegionResult::OutsideImage ||
            r == RegionResult::NotInSection) {
            return reject_funcinfo(
                record, EhMetadataRejection::TryBlockMapOutsideImage,
                "TryBlockMap EA " + hex32(record->try_block_map_ea) +
                    " for nTryBlocks=" + std::to_string(record->n_try_blocks) +
                    " is not in a mapped image section");
        }
        if (r == RegionResult::NotRawBacked) {
            return reject_funcinfo(
                record, EhMetadataRejection::TryBlockMapNotRawBacked,
                "TryBlockMap EA " + hex32(record->try_block_map_ea) +
                    " for nTryBlocks=" + std::to_string(record->n_try_blocks) +
                    " is not raw-backed image data");
        }
        if (r == RegionResult::Truncated) {
            return reject_funcinfo(
                record, EhMetadataRejection::TryBlockMapTruncated,
                "TryBlockMap EA " + hex32(record->try_block_map_ea) +
                    " does not have nTryBlocks=" +
                    std::to_string(record->n_try_blocks) + " entries");
        }
        local_try_blocks.reserve(record->n_try_blocks);
        for (u32 i = 0; i < record->n_try_blocks; ++i) {
            const u64 offset = static_cast<u64>(i) * kTryBlockEntrySize;
            const guest_ea entry_ea = static_cast<guest_ea>(
                static_cast<u64>(record->try_block_map_ea) + offset);
            u32 values[5] = {};
            for (std::size_t j = 0; j < 5; ++j) {
                if (!read_u32(image, entry_ea + static_cast<u32>(j * 4),
                              &values[j])) {
                    return reject_funcinfo(
                        record, EhMetadataRejection::TryBlockMapTruncated,
                        "TryBlockMap entry " + std::to_string(i) + " field " +
                            std::to_string(j) + " is not readable at EA " +
                            hex32(entry_ea + static_cast<u32>(j * 4)));
                }
            }
            EhTryBlockRecord tb;
            tb.funcinfo_ea = record->funcinfo_ea;
            tb.index = i;
            tb.try_low = values[0];
            tb.try_high = values[1];
            tb.catch_high = values[2];
            tb.n_catches = values[3];
            tb.handler_array_ea = values[4];

            if (!(tb.try_low <= tb.try_high &&
                  tb.try_high < tb.catch_high &&
                  tb.catch_high <= record->max_state)) {
                return reject_funcinfo(
                    record, EhMetadataRejection::TryBlockRangeInvalid,
                    "TryBlockMap entry " + std::to_string(i) + " states [" +
                        std::to_string(tb.try_low) + "," +
                        std::to_string(tb.try_high) + "," +
                        std::to_string(tb.catch_high) +
                        "] violate tryLow<=tryHigh<catchHigh<=maxState (" +
                        std::to_string(record->max_state) + ") at EA " +
                        hex32(record->funcinfo_ea));
            }

            if (tb.n_catches > 0) {
                const u64 handler_need =
                    static_cast<u64>(tb.n_catches) * kHandlerTypeSize;
                const RegionResult hr = classify_region(
                    image, tb.handler_array_ea, handler_need);
                if (hr == RegionResult::OutsideImage ||
                    hr == RegionResult::NotInSection) {
                    return reject_funcinfo(
                        record,
                        EhMetadataRejection::HandlerArrayOutsideImage,
                        "HandlerType array EA " +
                            hex32(tb.handler_array_ea) + " for nCatches=" +
                            std::to_string(tb.n_catches) +
                            " is not in a mapped image section");
                }
                if (hr == RegionResult::NotRawBacked) {
                    return reject_funcinfo(
                        record,
                        EhMetadataRejection::HandlerArrayNotRawBacked,
                        "HandlerType array EA " +
                            hex32(tb.handler_array_ea) + " for nCatches=" +
                            std::to_string(tb.n_catches) +
                            " is not raw-backed image data");
                }
                if (hr == RegionResult::Truncated) {
                    return reject_funcinfo(
                        record,
                        EhMetadataRejection::HandlerArrayTruncated,
                        "HandlerType array EA " +
                            hex32(tb.handler_array_ea) +
                            " does not have nCatches=" +
                            std::to_string(tb.n_catches) + " entries");
                }
                for (u32 k = 0; k < tb.n_catches; ++k) {
                    const guest_ea ht_ea = static_cast<guest_ea>(
                        static_cast<u64>(tb.handler_array_ea) +
                        static_cast<u64>(k) * kHandlerTypeSize);
                    u32 ht[4] = {};
                    for (std::size_t j = 0; j < 4; ++j) {
                        if (!read_u32(image, ht_ea + static_cast<u32>(j * 4),
                                      &ht[j])) {
                            return reject_funcinfo(
                                record,
                                EhMetadataRejection::HandlerArrayTruncated,
                                "HandlerType entry " + std::to_string(k) +
                                    " field " + std::to_string(j) +
                                    " is not readable at EA " +
                                    hex32(ht_ea + static_cast<u32>(j * 4)));
                        }
                    }
                    EhHandlerRecord handler;
                    handler.funcinfo_ea = record->funcinfo_ea;
                    handler.try_block_index = i;
                    handler.handler_index = k;
                    handler.handler_type_ea = ht_ea;
                    handler.adjectives = ht[0];
                    handler.type_descriptor_ea = ht[1];
                    handler.disp_catch_obj =
                        static_cast<std::int32_t>(ht[2]);
                    handler.address_of_handler_ea = ht[3];
                    handler.catch_all = (handler.type_descriptor_ea == 0);

                    if (!(handler.adjectives == 0u ||
                          handler.adjectives == 8u ||
                          handler.adjectives == 9u ||
                          handler.adjectives == 0x40u)) {
                        return reject_funcinfo(
                            record,
                            EhMetadataRejection::HandlerAdjectivesUnsupported,
                            "HandlerType adjectives=" +
                                hex32(handler.adjectives) + " at EA " +
                                hex32(ht_ea) +
                                " is not one of {0,8,9,0x40}");
                    }
                    if (handler.type_descriptor_ea != 0) {
                        const RegionResult tr = classify_region(
                            image, handler.type_descriptor_ea, 1);
                        if (tr == RegionResult::OutsideImage ||
                            tr == RegionResult::NotInSection) {
                            return reject_funcinfo(
                                record,
                                EhMetadataRejection::HandlerTypeTypeDescOutsideImage,
                                "HandlerType pType=" +
                                    hex32(handler.type_descriptor_ea) +
                                    " at EA " + hex32(ht_ea) +
                                    " is not in a mapped image section");
                        }
                        if (tr == RegionResult::NotRawBacked ||
                            tr == RegionResult::Truncated) {
                            return reject_funcinfo(
                                record,
                                EhMetadataRejection::HandlerTypeTypeDescNotRawBacked,
                                "HandlerType pType=" +
                                    hex32(handler.type_descriptor_ea) +
                                    " at EA " + hex32(ht_ea) +
                                    " is not raw-backed image data");
                        }
                    }
                    const ExecResult ex =
                        classify_exec(image, handler.address_of_handler_ea);
                    if (ex == ExecResult::OutsideImage ||
                        ex == ExecResult::NotInSection) {
                        return reject_funcinfo(
                            record,
                            EhMetadataRejection::HandlerAddressOutsideImage,
                            "HandlerType addressOfHandler=" +
                                hex32(handler.address_of_handler_ea) +
                                " at EA " + hex32(ht_ea) +
                                " is not in a mapped image section");
                    }
                    if (ex == ExecResult::NotExecutable) {
                        return reject_funcinfo(
                            record,
                            EhMetadataRejection::HandlerAddressNotExecutable,
                            "HandlerType addressOfHandler=" +
                                hex32(handler.address_of_handler_ea) +
                                " at EA " + hex32(ht_ea) +
                                " is not in an executable section");
                    }
                    local_handlers.push_back(handler);
                }
            }
            local_try_blocks.push_back(tb);
        }
    }

    record->parsed = true;
    record->rejection = EhMetadataRejection::None;
    record->reason.clear();
    unwind_entries->insert(unwind_entries->end(), local_unwind.begin(),
                           local_unwind.end());
    try_blocks->insert(try_blocks->end(), local_try_blocks.begin(),
                       local_try_blocks.end());
    handlers->insert(handlers->end(), local_handlers.begin(),
                     local_handlers.end());
    return true;
}

bool prologue_kind(EhPatternKind kind) {
    return kind == EhPatternKind::CppEhStandardPrologue ||
           kind == EhPatternKind::CppEhPrologueHelperCall;
}

}  // namespace

const char* eh_metadata_rejection_name(
    EhMetadataRejection rejection) noexcept {
    switch (rejection) {
        case EhMetadataRejection::None: return "none";
        case EhMetadataRejection::FuncInfoOutsideImage:
            return "funcinfo_outside_image";
        case EhMetadataRejection::FuncInfoNotRawBacked:
            return "funcinfo_not_raw_backed";
        case EhMetadataRejection::FuncInfoTruncated:
            return "funcinfo_truncated";
        case EhMetadataRejection::FuncInfoMagicMismatch:
            return "funcinfo_magic_mismatch";
        case EhMetadataRejection::FuncInfoBbtFlagsNotZero:
            return "funcinfo_bbt_flags_not_zero";
        case EhMetadataRejection::UnsupportedIPMap:
            return "unsupported_ip_map";
        case EhMetadataRejection::UnsupportedESTypeList:
            return "unsupported_es_type_list";
        case EhMetadataRejection::UnsupportedEHFlags:
            return "unsupported_eh_flags";
        case EhMetadataRejection::UnwindMapOutsideImage:
            return "unwind_map_outside_image";
        case EhMetadataRejection::UnwindMapNotRawBacked:
            return "unwind_map_not_raw_backed";
        case EhMetadataRejection::UnwindMapTruncated:
            return "unwind_map_truncated";
        case EhMetadataRejection::UnwindActionOutsideImage:
            return "unwind_action_outside_image";
        case EhMetadataRejection::UnwindActionNotExecutable:
            return "unwind_action_not_executable";
        case EhMetadataRejection::TryBlockMapOutsideImage:
            return "try_block_map_outside_image";
        case EhMetadataRejection::TryBlockMapNotRawBacked:
            return "try_block_map_not_raw_backed";
        case EhMetadataRejection::TryBlockMapTruncated:
            return "try_block_map_truncated";
        case EhMetadataRejection::TryBlockRangeInvalid:
            return "try_block_range_invalid";
        case EhMetadataRejection::HandlerArrayOutsideImage:
            return "handler_array_outside_image";
        case EhMetadataRejection::HandlerArrayNotRawBacked:
            return "handler_array_not_raw_backed";
        case EhMetadataRejection::HandlerArrayTruncated:
            return "handler_array_truncated";
        case EhMetadataRejection::HandlerAdjectivesUnsupported:
            return "handler_adjectives_unsupported";
        case EhMetadataRejection::HandlerTypeTypeDescOutsideImage:
            return "handler_type_desc_outside_image";
        case EhMetadataRejection::HandlerTypeTypeDescNotRawBacked:
            return "handler_type_desc_not_raw_backed";
        case EhMetadataRejection::HandlerAddressOutsideImage:
            return "handler_address_outside_image";
        case EhMetadataRejection::HandlerAddressNotExecutable:
            return "handler_address_not_executable";
    }
    return "unknown";
}

bool parse_eh_metadata(const loader::PeImage& image,
                       const EhRecognitionManifest& recognition,
                       EhFuncInfoManifest* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "EH metadata output pointer is null");
    }
    *out = EhFuncInfoManifest{};
    EhFuncInfoManifest result;

    result.handler_stub_signature_sites =
        recognition.handler_stub_signature_sites;

    // Group accepted handler stubs by FuncInfo EA (dedupe by EA; retain every
    // stub link as multiple evidence on the same record).
    std::map<guest_ea, EhFuncInfoRecord> by_funcinfo;
    for (const EhCandidate& candidate : recognition.candidates) {
        if (candidate.kind != EhPatternKind::HandlerStub) {
            continue;
        }
        if (candidate.status == EhCandidateStatus::PatternCandidate) {
            ++result.handler_stub_accepted;
        } else if (candidate.status == EhCandidateStatus::Uncertain) {
            ++result.handler_stub_uncertain;
            continue;
        } else {
            ++result.handler_stub_rejected;
            continue;
        }
        if (!candidate.has_funcinfo_ea) {
            result.stubs_without_funcinfo.push_back(candidate.ea);
            continue;
        }
        EhFuncInfoRecord& record = by_funcinfo[candidate.funcinfo_ea];
        record.funcinfo_ea = candidate.funcinfo_ea;
        EhHandlerStubLink link;
        link.handler_stub_ea = candidate.ea;
        link.has_transfer_target = candidate.has_transfer_target;
        link.transfer_target_ea = candidate.transfer_target_ea;
        link.resolved_via_import = candidate.resolved_via_import;
        link.has_import_slot = candidate.has_import_slot;
        link.import_slot_ea = candidate.import_slot_ea;
        link.import_dll = candidate.import_dll;
        link.import_symbol = candidate.import_symbol;
        record.handler_stubs.push_back(std::move(link));
    }

    // Parse every distinct FuncInfo (sorted by EA).
    result.func_infos.reserve(by_funcinfo.size());
    for (auto& item : by_funcinfo) {
        EhFuncInfoRecord record = std::move(item.second);
        parse_funcinfo(image, &record, &result.unwind_entries,
                       &result.try_blocks, &result.handlers);
        result.func_infos.push_back(std::move(record));
    }

    for (EhFuncInfoRecord& record : result.func_infos) {
        if (record.parsed) {
            ++result.func_infos_parsed;
            if (record.n_try_blocks > 0) {
                ++result.func_infos_with_try_blocks;
            } else {
                ++result.cleanup_only_func_infos;
            }
            if (record.eh_flags == 0) {
                ++result.eh_flags_zero_func_infos;
            } else if (record.eh_flags == 1) {
                ++result.eh_flags_one_func_infos;
            }
        } else {
            ++result.func_infos_rejected;
        }
        if (record.handler_stubs.size() > 1) {
            ++result.func_infos_with_multiple_handler_stubs;
        }
    }

    result.unwind_entries_total = result.unwind_entries.size();
    std::set<guest_ea> distinct_actions;
    for (const EhUnwindMapEntry& entry : result.unwind_entries) {
        if (entry.action_ea != 0) {
            ++result.unwind_entries_with_action;
            distinct_actions.insert(entry.action_ea);
        }
    }
    result.distinct_unwind_action_eas = distinct_actions.size();

    result.try_blocks_total = result.try_blocks.size();
    result.handlers_total = result.handlers.size();
    for (const EhHandlerRecord& handler : result.handlers) {
        if (handler.catch_all) {
            ++result.catch_all_handlers;
        } else {
            ++result.typed_handlers;
        }
    }

    // Candidate owner links: scan from each accepted C++ EH registration's
    // registered handler entry to an accepted handler stub. This is candidate
    // association only (02 owns real windows/ownership).
    std::map<guest_ea, guest_ea> stub_to_funcinfo;
    for (const EhCandidate& candidate : recognition.candidates) {
        if (candidate.kind == EhPatternKind::HandlerStub &&
            candidate.status == EhCandidateStatus::PatternCandidate &&
            candidate.has_funcinfo_ea) {
            stub_to_funcinfo.emplace(candidate.ea, candidate.funcinfo_ea);
        }
    }
    std::map<guest_ea, const EhFuncInfoRecord*> funcinfo_by_ea;
    for (const EhFuncInfoRecord& record : result.func_infos) {
        funcinfo_by_ea.emplace(record.funcinfo_ea, &record);
    }

    for (const EhCandidate& candidate : recognition.candidates) {
        if (!prologue_kind(candidate.kind) ||
            candidate.status != EhCandidateStatus::PatternCandidate) {
            continue;
        }
        EhOwnerCandidate owner;
        owner.registration_anchor_ea = candidate.ea;
        owner.registration_kind = candidate.kind;
        if (!candidate.has_handler_ea) {
            owner.reason = "registration has no handler EA";
        } else {
            owner.registered_handler_ea = candidate.handler_ea;
            const ExecResult ex = classify_exec(image, candidate.handler_ea);
            if (ex != ExecResult::Ok) {
                owner.reason =
                    ex == ExecResult::OutsideImage ||
                            ex == ExecResult::NotInSection
                        ? "registered handler is not in a mapped image section"
                        : "registered handler is not in an executable section";
            } else {
                guest_ea cursor = candidate.handler_ea;
                for (std::size_t step = 0; step < kOwnerScanLimit; ++step) {
                    const auto stub = stub_to_funcinfo.find(cursor);
                    if (stub != stub_to_funcinfo.end()) {
                        owner.resolved = true;
                        owner.handler_stub_ea = cursor;
                        owner.funcinfo_ea = stub->second;
                        break;
                    }
                    codegen::DecodedInsn insn;
                    if (!decode_at(image, cursor, &insn)) {
                        owner.reason =
                            "registered handler body decode failed before an "
                            "accepted handler stub";
                        break;
                    }
                    if (insn.op == codegen::Op::Ret ||
                        insn.op == codegen::Op::Jmp) {
                        owner.reason =
                            "registered handler body ended before an accepted "
                            "handler stub";
                        break;
                    }
                    const u64 next = static_cast<u64>(cursor) + insn.length;
                    if (next > 0xFFFFFFFFull || insn.length == 0) {
                        owner.reason =
                            "registered handler body left the 32-bit address "
                            "space";
                        break;
                    }
                    cursor = static_cast<guest_ea>(next);
                }
                if (!owner.resolved && owner.reason.empty()) {
                    owner.reason =
                        "registered handler body scan limit reached before an "
                        "accepted handler stub";
                }
            }
        }
        result.owner_candidates.push_back(std::move(owner));
    }
    std::sort(result.owner_candidates.begin(), result.owner_candidates.end(),
              [](const EhOwnerCandidate& a, const EhOwnerCandidate& b) {
                  return a.registration_anchor_ea < b.registration_anchor_ea;
              });

    result.owner_candidates_total = result.owner_candidates.size();
    std::map<guest_ea, std::size_t> owner_counts;
    for (const EhOwnerCandidate& owner : result.owner_candidates) {
        if (!owner.resolved) {
            ++result.owner_candidates_unresolved;
            continue;
        }
        ++result.owner_candidates_resolved;
        ++owner_counts[owner.funcinfo_ea];
        const auto fi = funcinfo_by_ea.find(owner.funcinfo_ea);
        if (fi == funcinfo_by_ea.end()) {
            ++result.owner_candidates_on_rejected_func_infos;
            continue;
        }
        if (!fi->second->parsed) {
            ++result.owner_candidates_on_rejected_func_infos;
            continue;
        }
        if (fi->second->n_try_blocks > 0) {
            ++result.owner_candidates_on_try_func_infos;
        } else {
            ++result.owner_candidates_on_cleanup_only_func_infos;
        }
    }
    for (const auto& item : owner_counts) {
        if (item.second > 1) {
            ++result.shared_func_infos_multiple_owners;
            result.owners_on_shared_func_infos += item.second;
        }
        result.max_owners_per_funcinfo =
            std::max(result.max_owners_per_funcinfo, item.second);
    }

    // SEH4 frames stay a separate section; scope tables/records are not parsed.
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
        EhSeh4FrameCandidate frame;
        frame.anchor_ea = candidate.ea;
        frame.inline_frame = inline_frame;
        frame.scope_table_ea =
            candidate.has_scope_table_ea ? candidate.scope_table_ea : 0;
        frame.handler_ea = candidate.has_handler_ea ? candidate.handler_ea : 0;
        result.seh4_frames.push_back(frame);
        if (prolog4) {
            ++result.seh4_prolog4_frames;
        } else {
            ++result.seh4_inline_frames;
        }
    }
    result.seh4_total_frames = result.seh4_frames.size();
    result.seh4_prologue_rejected = recognition.seh4_prologue_rejected;

    *out = std::move(result);
    return true;
}

}  // namespace age::engine::eh
