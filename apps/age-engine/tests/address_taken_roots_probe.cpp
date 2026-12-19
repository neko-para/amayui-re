// Module 02 discovery slice S3 probe: address-taken code pointer candidates.
//
// Synthetic part: builds a minimal PE32 fixture and asserts the S3 rules:
// decoded 32-bit absolute immediates (mov/push/other), decoded absolute `lea`,
// non-relative filtering, executable-target-only filtering, unaligned
// immediate discovery, aligned data-word scanning in non-executable sections,
// T-FNPTR run vs isolated T-DATA classification, rejected targets, per-EA
// dedup with all evidence, and no S3 evidence from a relative call or a
// non-lea absolute memory read.
//
// Real part: reads the real AGE asset, runs S2 and S3 separately, compares
// their deduplicated union with closure.txt (the closure file is a component
// root list, not a full function table), and prints historical checks. Known
// roots / historical EAs / closure entries are verification inputs only; the
// discovery API never sees them and has no EA/name/byte special cases.
//
// This probe does NOT implement ABI inference, registration, FunctionTable,
// invokers, S1, S4-S8, CFG, function extents, mid-function/tail splitting, or
// product discovery. Data tables inside executable sections (for example
// switch jump tables) are deliberately not swept; module 03 owns them.
//
// Usage: age_engine_02_address_taken_roots_probe [<AGE.EXE-path>]
//        [<closure.txt>] [--all-only-new]

#include "analysis/function_discovery.h"
#include "codegen/decode.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace analysis = age::engine::analysis;
namespace codegen = age::engine::codegen;
namespace loader = age::engine::loader;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using analysis::AddressTakenCandidate;
using analysis::AddressTakenClassification;
using analysis::AddressTakenDiscovery;
using analysis::AddressTakenEvidence;
using analysis::AddressTakenRejection;
using analysis::AddressTakenSourceKind;
using analysis::DirectCallRootDiscovery;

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
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;  // 0x178
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextSize = 0x400;
constexpr u32 kDataRawOffset = 0x800;
constexpr u32 kDataRva = 0x2000;
constexpr u32 kDataSize = 0x400;
constexpr u32 kFileSize = 0xC00;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kEntryRva = 0x1000;
constexpr u32 kNop = 0x90;
constexpr u32 kRet = 0xC3;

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

void put_data_u32(std::vector<u8>& bytes, u32 rva, u32 value) {
    const std::size_t offset =
        kDataRawOffset + static_cast<std::size_t>(rva - kDataRva);
    put_u32(bytes, offset, value);
}

void put_data_bytes(std::vector<u8>& bytes, u32 rva,
                    const std::vector<u8>& data) {
    const std::size_t offset =
        kDataRawOffset + static_cast<std::size_t>(rva - kDataRva);
    std::copy(data.begin(), data.end(), bytes.begin() + offset);
}

// Minimal PE32 with .text (executable) and .data (non-executable).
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
    // Resource data directory (index 2) covers 0x402300..0x402400. Words in
    // that range are resource data and must not be scanned as function pointer
    // tables even when they look like code addresses.
    put_u32(bytes, kOptionalOffset + 96 + 2 * 8, 0x2300);
    put_u32(bytes, kOptionalOffset + 96 + 2 * 8 + 4, 0x100);

    put_section_header(bytes, 0, ".text", kTextSize, kTextRva, kTextSize,
                       kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".data", kDataSize, kDataRva, kDataSize,
                       kDataRawOffset, 0x40000040);

    std::fill(bytes.begin() + kTextRawOffset,
              bytes.begin() + kTextRawOffset + kTextSize,
              static_cast<u8>(kNop));
    std::fill(bytes.begin() + kDataRawOffset,
              bytes.begin() + kDataRawOffset + kDataSize, static_cast<u8>(0));

    // 0x401000: push 0x00401200 (absolute 32-bit immediate, target .text)
    put_code(bytes, 0x1000, {0x68, 0x00, 0x12, 0x40, 0x00});
    // 0x401005: mov eax, 0x00401210
    put_code(bytes, 0x1005, {0xB8, 0x10, 0x12, 0x40, 0x00});
    // 0x40100A: cmp eax, 0x00401220
    put_code(bytes, 0x100A, {0x3D, 0x20, 0x12, 0x40, 0x00});
    // 0x40100F: add eax, 0x00401230
    put_code(bytes, 0x100F, {0x05, 0x30, 0x12, 0x40, 0x00});
    // 0x401014: mov eax, [0x00401240]. A non-lea absolute memory operand is a
    // data read, not address-taking; S3 must not record it as an edge.
    put_code(bytes, 0x1014, {0xA1, 0x40, 0x12, 0x40, 0x00});
    // 0x401019: lea eax, [0x00401250] (absolute lea -> address-taken value)
    put_code(bytes, 0x1019, {0x8D, 0x05, 0x50, 0x12, 0x40, 0x00});
    // 0x40101F: mov dword ptr [0x00402000], 0x00401260 (data write of a code
    // address immediate).
    put_code(bytes, 0x101F,
             {0xC7, 0x05, 0x00, 0x20, 0x40, 0x00, 0x60, 0x12, 0x40, 0x00});
    // 0x401029: call 0x00401300 (E8 rel32). S2 records it; S3 must not treat
    // the relative immediate as an absolute address value.
    put_code(bytes, 0x1029, {0xE8, 0xD2, 0x02, 0x00, 0x00});
    // 0x401101: push 0x00401270. The instruction starts unaligned and the
    // immediate itself is at 0x401102 (not 4-byte aligned). A decode-based
    // scan must find it; an aligned data-word scan would not.
    put_code(bytes, 0x1101, {0x68, 0x70, 0x12, 0x40, 0x00});
    // 0x401106: mov eax, 0x00402100 (.data target -> rejected).
    put_code(bytes, 0x1106, {0xB8, 0x00, 0x21, 0x40, 0x00});
    // 0x40110B: mov eax, 0x00500000 (outside image -> counted, not stored).
    put_code(bytes, 0x110B, {0xB8, 0x00, 0x00, 0x50, 0x00});
    // 0x401110: push 0x10 (imm8; not an absolute 32-bit address value).
    put_code(bytes, 0x1110, {0x6A, 0x10});

    // Code targets, each either a run target or an isolated/other target.
    for (const u32 rva : {0x1200u, 0x1210u, 0x1220u, 0x1230u, 0x1240u,
                          0x1250u, 0x1260u, 0x1270u, 0x1300u}) {
        const std::size_t offset =
            kTextRawOffset + static_cast<std::size_t>(rva - kTextRva);
        bytes[offset] = static_cast<u8>(kRet);
    }

    // .data: a run of three consecutive aligned code-pointer words (T-FNPTR).
    put_data_u32(bytes, 0x2000, 0x00401200u);
    put_data_u32(bytes, 0x2004, 0x00401210u);
    put_data_u32(bytes, 0x2008, 0x00401220u);
    // Isolated code-pointer word (T-DATA, not an entry).
    put_data_u32(bytes, 0x2020, 0x00401240u);
    // Image address that is not executable (rejected).
    put_data_u32(bytes, 0x2030, 0x00402100u);
    // Unaligned 32-bit code address at 0x402041; the aligned word at 0x402040
    // is 0x40124000 (not an image address) and the word at 0x402044 is zero.
    // A data scan that ignored alignment would report this pointer.
    bytes[kDataRawOffset + 0x40] = 0x00;
    put_data_bytes(bytes, 0x2041, {0x40, 0x12, 0x40, 0x00});
    // Resource-directory data: a code-pointer run at 0x402300 and an isolated
    // code address at 0x402310. Both are inside resource_rva/resource_size and
    // must be skipped entirely.
    put_data_u32(bytes, 0x2300, 0x00401200u);
    put_data_u32(bytes, 0x2304, 0x00401210u);
    put_data_u32(bytes, 0x2310, 0x00401230u);
    return bytes;
}

const AddressTakenCandidate* find_candidate(const AddressTakenDiscovery& result,
                                            guest_ea ea) {
    for (const AddressTakenCandidate& candidate : result.candidates) {
        if (candidate.ea == ea) {
            return &candidate;
        }
    }
    return nullptr;
}

const AddressTakenEvidence* find_evidence(const AddressTakenCandidate* candidate,
                                          guest_ea source_ea,
                                          AddressTakenSourceKind kind) {
    if (candidate == nullptr) {
        return nullptr;
    }
    for (const AddressTakenEvidence& evidence : candidate->evidence) {
        if (evidence.source_ea == source_ea && evidence.source_kind == kind) {
            return &evidence;
        }
    }
    return nullptr;
}

const char* classification_name(AddressTakenClassification c) {
    switch (c) {
        case AddressTakenClassification::T_FNPTR: return "T-FNPTR";
        case AddressTakenClassification::T_DATA: return "T-DATA";
        case AddressTakenClassification::Pending: return "pending";
    }
    return "?";
}

const char* source_kind_name(AddressTakenSourceKind k) {
    switch (k) {
        case AddressTakenSourceKind::CodeImmediate: return "code-imm";
        case AddressTakenSourceKind::CodeLeaAbsolute: return "code-lea";
        case AddressTakenSourceKind::DataWord: return "data-word";
    }
    return "?";
}

const char* rejection_name(AddressTakenRejection r) {
    switch (r) {
        case AddressTakenRejection::OutsideImage: return "outside-image";
        case AddressTakenRejection::NotInSection: return "not-in-section";
        case AddressTakenRejection::NotExecutable: return "not-executable";
    }
    return "?";
}

void test_synthetic() {
    std::vector<u8> bytes = make_fixture_pe();
    loader::PeImage image;
    std::string error;
    CHECK(loader::parse_pe_image(bytes, image, &error));
    CHECK(error.empty());

    AddressTakenDiscovery result;
    CHECK(analysis::discover_address_taken_targets(image, &result, &error));
    CHECK(error.empty());

    CHECK(result.executable_sections_scanned == 1);
    CHECK(result.non_executable_sections_scanned == 1);
    CHECK(result.instructions_decoded > 0);
    CHECK(result.decode_failures == 0);
    CHECK(result.code_immediate_operands == 8);
    CHECK(result.code_lea_absolute_operands == 1);
    CHECK(result.code_values_outside_image == 1);
    CHECK(result.data_words_scanned == 192);
    CHECK(result.data_words_in_image == 5);
    CHECK(result.data_words_outside_image == 187);
    CHECK(result.data_words_resource_skipped == 64);
    CHECK(result.accepted_edges == 11);
    CHECK(result.rejected_edges == 2);
    CHECK(result.rejected_outside_image == 0);
    CHECK(result.rejected_not_in_section == 0);
    CHECK(result.rejected_not_executable == 2);
    CHECK(result.fnptr_edges == 3);
    CHECK(result.data_edges == 1);
    CHECK(result.pending_edges == 7);
    CHECK(result.candidates.size() == 8);

    // Ascending target EA order.
    const struct {
        guest_ea ea;
        AddressTakenClassification cls;
        std::size_t evidence;
    } expected[] = {
        {0x00401200u, AddressTakenClassification::T_FNPTR, 2},
        {0x00401210u, AddressTakenClassification::T_FNPTR, 2},
        {0x00401220u, AddressTakenClassification::T_FNPTR, 2},
        {0x00401230u, AddressTakenClassification::Pending, 1},
        {0x00401240u, AddressTakenClassification::T_DATA, 1},
        {0x00401250u, AddressTakenClassification::Pending, 1},
        {0x00401260u, AddressTakenClassification::Pending, 1},
        {0x00401270u, AddressTakenClassification::Pending, 1},
    };
    if (result.candidates.size() == 8) {
        for (std::size_t i = 0; i < 8; ++i) {
            const AddressTakenCandidate& candidate = result.candidates[i];
            CHECK(candidate.ea == expected[i].ea);
            CHECK(candidate.classification == expected[i].cls);
            CHECK(candidate.evidence.size() == expected[i].evidence);
            CHECK(candidate.section_index == 0);
            CHECK(candidate.section_name == ".text");
        }
    }

    // 0x401200: push at 0x401000 + data-run slot at 0x402000. The data-run
    // T-FNPTR evidence overrides the pending code evidence.
    {
        const AddressTakenCandidate* candidate =
            find_candidate(result, 0x00401200u);
        const AddressTakenEvidence* code = find_evidence(
            candidate, 0x00401000u, AddressTakenSourceKind::CodeImmediate);
        const AddressTakenEvidence* data = find_evidence(
            candidate, 0x00402000u, AddressTakenSourceKind::DataWord);
        CHECK(code != nullptr);
        CHECK(data != nullptr);
        if (code != nullptr) {
            CHECK(code->classification == AddressTakenClassification::Pending);
            CHECK(code->source_is_code);
            CHECK(code->raw_value == 0x00401200u);
            CHECK(code->target_ea == 0x00401200u);
            CHECK(code->mnemonic == "push");
            CHECK(code->operand_index == 0);
            CHECK(code->length == 5);
            CHECK(code->byte_count == 5);
            CHECK(code->bytes[0] == 0x68);
        }
        if (data != nullptr) {
            CHECK(data->classification == AddressTakenClassification::T_FNPTR);
            CHECK(!data->source_is_code);
            CHECK(data->raw_value == 0x00401200u);
            CHECK(data->data_run_length == 3);
            CHECK(data->data_run_start_ea == 0x00402000u);
            CHECK(data->mnemonic.empty());
        }
    }
    // 0x401240: isolated data word only. The absolute memory read at
    // 0x401014 is not an S3 edge.
    {
        const AddressTakenCandidate* candidate =
            find_candidate(result, 0x00401240u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->classification ==
                  AddressTakenClassification::T_DATA);
            CHECK(candidate->evidence.size() == 1);
            CHECK(find_evidence(candidate, 0x00401014u,
                                AddressTakenSourceKind::CodeImmediate) ==
                  nullptr);
            const AddressTakenEvidence* data = find_evidence(
                candidate, 0x00402020u, AddressTakenSourceKind::DataWord);
            CHECK(data != nullptr);
            if (data != nullptr) {
                CHECK(data->classification ==
                      AddressTakenClassification::T_DATA);
                CHECK(data->data_run_length == 1);
                CHECK(data->data_run_start_ea == 0x00402020u);
            }
        }
    }
    // 0x401250: absolute lea gives a pending code-lea edge.
    {
        const AddressTakenCandidate* candidate =
            find_candidate(result, 0x00401250u);
        const AddressTakenEvidence* lea = find_evidence(
            candidate, 0x00401019u, AddressTakenSourceKind::CodeLeaAbsolute);
        CHECK(lea != nullptr);
        if (lea != nullptr) {
            CHECK(lea->classification == AddressTakenClassification::Pending);
            CHECK(lea->raw_value == 0x00401250u);
            CHECK(lea->mnemonic == "lea");
            CHECK(lea->operand_index == 1);
        }
    }
    // 0x401260: data write immediate.
    {
        const AddressTakenCandidate* candidate =
            find_candidate(result, 0x00401260u);
        const AddressTakenEvidence* imm = find_evidence(
            candidate, 0x0040101Fu, AddressTakenSourceKind::CodeImmediate);
        CHECK(imm != nullptr);
        if (imm != nullptr) {
            CHECK(imm->mnemonic == "mov");
            CHECK(imm->operand_index == 1);
            CHECK(imm->raw_value == 0x00401260u);
        }
    }
    // 0x401270: unaligned push instruction (immediate at 0x401102).
    {
        const AddressTakenCandidate* candidate =
            find_candidate(result, 0x00401270u);
        const AddressTakenEvidence* imm = find_evidence(
            candidate, 0x00401101u, AddressTakenSourceKind::CodeImmediate);
        CHECK(imm != nullptr);
        if (imm != nullptr) {
            CHECK(imm->classification == AddressTakenClassification::Pending);
            CHECK(imm->raw_value == 0x00401270u);
            CHECK(imm->mnemonic == "push");
            CHECK(imm->length == 5);
        }
    }
    // The relative call at 0x401029 must not produce an S3 edge/target.
    CHECK(find_candidate(result, 0x00401300u) == nullptr);

    // Rejected targets: code mov at 0x401106 and data word at 0x402030, both
    // to .data (0x402100).
    CHECK(result.rejected.size() == 2);
    if (result.rejected.size() == 2) {
        CHECK(result.rejected[0].evidence.source_ea == 0x00401106u);
        CHECK(result.rejected[0].evidence.source_kind ==
              AddressTakenSourceKind::CodeImmediate);
        CHECK(result.rejected[0].evidence.raw_value == 0x00402100u);
        CHECK(result.rejected[0].reason ==
              AddressTakenRejection::NotExecutable);
        CHECK(result.rejected[1].evidence.source_ea == 0x00402030u);
        CHECK(result.rejected[1].evidence.source_kind ==
              AddressTakenSourceKind::DataWord);
        CHECK(result.rejected[1].evidence.raw_value == 0x00402100u);
        CHECK(result.rejected[1].reason ==
              AddressTakenRejection::NotExecutable);
    }

    // No candidate target outside .text and no candidate for the unaligned
    // data pointer at 0x402041 / 0x402044.
    CHECK(find_candidate(result, 0x00402100u) == nullptr);
    CHECK(find_candidate(result, 0x00401240u) != nullptr);  // from aligned only
    // The aligned data scan only sees 0x402020; 0x402041 is not a source.
    for (const AddressTakenCandidate& candidate : result.candidates) {
        for (const AddressTakenEvidence& evidence : candidate.evidence) {
            CHECK(evidence.source_ea != 0x00402041u);
            CHECK(evidence.source_ea != 0x00402044u);
            CHECK(evidence.source_ea != 0x00402300u);
            CHECK(evidence.source_ea != 0x00402304u);
            CHECK(evidence.source_ea != 0x00402310u);
            if (evidence.source_kind != AddressTakenSourceKind::DataWord) {
                CHECK(evidence.source_ea != 0x00401014u);
            }
        }
    }
}

void test_error_path() {
    std::string error;
    {
        loader::PeImage image;
        image.image_base = 0;
        image.size_of_image = 0xFFFFFFFFu;
        loader::PeSection section;
        section.name = ".text";
        section.va = 0xFFFFF000u;
        section.vsize = 0x1000u;
        section.raw_offset = 0;
        section.raw_size = 0x1000u;
        section.characteristics = 0x20000000u;  // executable
        image.sections.push_back(section);
        image.bytes.assign(0x1000u, 0x00);

        AddressTakenDiscovery result;
        result.instructions_decoded = 7;
        result.candidates.resize(1);
        result.rejected.resize(1);
        error.clear();
        CHECK(!analysis::discover_address_taken_targets(image, &result,
                                                        &error));
        CHECK(!error.empty());
        CHECK(result.candidates.empty());
        CHECK(result.rejected.empty());
        CHECK(result.instructions_decoded == 0);
        CHECK(result.executable_sections_scanned == 0);
        CHECK(result.non_executable_sections_scanned == 0);
    }
    {
        loader::PeImage image;
        image.image_base = 0;
        image.size_of_image = 0xFFFFFFFFu;
        loader::PeSection section;
        section.name = ".data";
        section.va = 0xFFFFF000u;
        section.vsize = 0x1000u;
        section.raw_offset = 0;
        section.raw_size = 0x1000u;
        section.characteristics = 0x40000040u;
        image.sections.push_back(section);
        image.bytes.assign(0x1000u, 0x00);

        AddressTakenDiscovery result;
        result.instructions_decoded = 123;
        result.candidates.resize(1);
        result.rejected.resize(1);
        error.clear();
        CHECK(!analysis::discover_address_taken_targets(image, &result,
                                                        &error));
        CHECK(!error.empty());
        CHECK(result.candidates.empty());
        CHECK(result.rejected.empty());
        CHECK(result.instructions_decoded == 0);
        CHECK(result.executable_sections_scanned == 0);
        CHECK(result.non_executable_sections_scanned == 0);
    }
    error.clear();
    CHECK(!analysis::discover_address_taken_targets(
        loader::PeImage{}, nullptr, &error));
    CHECK(!error.empty());
}

// ---------------------------- real-AGE part -------------------------------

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

struct ExpectedAddressEvidence {
    guest_ea source_ea;
    AddressTakenSourceKind kind;
};

struct KnownAddressRoot {
    guest_ea ea;
    const char* probe;
    const char* expected;
    bool check_class = true;
    AddressTakenClassification classification =
        AddressTakenClassification::Pending;
    std::vector<ExpectedAddressEvidence> expected_evidence;
};

const std::vector<KnownAddressRoot>& known_roots() {
    static const std::vector<KnownAddressRoot> roots = {
        // Parent evidence: push 0x4E4BD0 at .text:0x4E4CAF (qsort compare
        // argument). No direct call/jmp to it; S3 must find the immediate.
        {0x004E4BD0u, "v2 memory", "address-taken push 0x4E4CAF", true,
         AddressTakenClassification::Pending,
         {{0x004E4CAFu, AddressTakenSourceKind::CodeImmediate}}},
        // Parent evidence: push CompareFunction (0x4D9AA0) at .text:0x4D9B85.
        {0x004D9AA0u, "v2 flag compare", "address-taken push 0x4D9B85", true,
         AddressTakenClassification::Pending,
         {{0x004D9B85u, AddressTakenSourceKind::CodeImmediate}}},
        // vtable slot at .data:0x52F318.
        {0x004D1820u, "v2 stdcall copy", "address-taken vtable 0x52F318", true,
         AddressTakenClassification::T_FNPTR,
         {{0x0052F318u, AddressTakenSourceKind::DataWord}}},
        // vtable slots at .data:0x5284F0 and 0x52F61C.
        {0x004D4BD0u, "parent sample", "address-taken vtable 0x5284F0/0x52F61C",
         true, AddressTakenClassification::T_FNPTR,
         {{0x005284F0u, AddressTakenSourceKind::DataWord},
          {0x0052F61Cu, AddressTakenSourceKind::DataWord}}},
        // Tail jmp found by S2; S3 must also find the vtable slots (25 in the
        // .lst are verification context, this probe asserts concrete slots).
        {0x004D3DA0u, "v1 real address-taken", "address-taken vtable + S2 tail jmp",
         true, AddressTakenClassification::T_FNPTR,
         {{0x0051D934u, AddressTakenSourceKind::DataWord},
          {0x0051DA04u, AddressTakenSourceKind::DataWord},
          {0x0051DC44u, AddressTakenSourceKind::DataWord},
          {0x0051DC54u, AddressTakenSourceKind::DataWord}}},
        // Callback registration examples (design 10 §... callback list):
        // WndProc stored into a window-class field at .text:0x4BA973, and the
        // DDraw enum callback passed as a push argument at .text:0x43C471.
        // No API prototype context is consumed here, so both stay Pending.
        {0x004B92F0u, "WndProc callback", "address-taken mov 0x4BA973", true,
         AddressTakenClassification::Pending,
         {{0x004BA973u, AddressTakenSourceKind::CodeImmediate}}},
        {0x0043BEA0u, "DDraw enum callback", "address-taken push 0x43C471",
         true, AddressTakenClassification::Pending,
         {{0x0043C471u, AddressTakenSourceKind::CodeImmediate}}},
    };
    return roots;
}

void print_evidence(const AddressTakenCandidate& candidate) {
    std::printf("  ea=0x%08X rva=0x%X section=%s class=%s evidence=%zu sources=",
                static_cast<unsigned>(candidate.ea),
                static_cast<unsigned>(candidate.rva),
                candidate.section_name.c_str(),
                classification_name(candidate.classification),
                candidate.evidence.size());
    for (std::size_t i = 0; i < candidate.evidence.size(); ++i) {
        const AddressTakenEvidence& evidence = candidate.evidence[i];
        std::printf("%s0x%08X:%s:%s", i == 0 ? "" : ",",
                    static_cast<unsigned>(evidence.source_ea),
                    source_kind_name(evidence.source_kind),
                    classification_name(evidence.classification));
        if (evidence.source_kind == AddressTakenSourceKind::CodeImmediate ||
            evidence.source_kind == AddressTakenSourceKind::CodeLeaAbsolute) {
            std::printf("(%s#%u raw=0x%08X)", evidence.mnemonic.c_str(),
                        static_cast<unsigned>(evidence.operand_index),
                        static_cast<unsigned>(evidence.raw_value));
        } else {
            std::printf("(run=%u)", static_cast<unsigned>(evidence.data_run_length));
        }
    }
    std::printf("\n");
}

void test_historical(const loader::PeImage& image,
                     const AddressTakenDiscovery& s3,
                     const DirectCallRootDiscovery& s2,
                     const std::vector<AotRoot>& closure, bool have_closure) {
    std::set<guest_ea> closure_eas;
    for (const AotRoot& root : closure) {
        closure_eas.insert(root.ea);
    }

    // BUG-27: 0x4F80E0 is a code address immediate at 0x4F822A (push imm32;
    // immediate bytes at 0x4F822B, not 4-byte aligned). The current closure
    // does not carry it; S3 must still find it from decoded instructions.
    {
        const AddressTakenCandidate* candidate =
            find_candidate(s3, 0x004F80E0u);
        CHECK(candidate != nullptr);
        if (candidate != nullptr) {
            CHECK(candidate->classification ==
                  AddressTakenClassification::Pending);
            const AddressTakenEvidence* evidence = find_evidence(
                candidate, 0x004F822Au,
                AddressTakenSourceKind::CodeImmediate);
            CHECK(evidence != nullptr);
            if (evidence != nullptr) {
                CHECK(evidence->raw_value == 0x004F80E0u);
                CHECK(evidence->mnemonic == "push");
                CHECK(evidence->operand_index == 0);
                CHECK(evidence->length == 5);
                CHECK(evidence->target_ea == 0x004F80E0u);
            }
        }
        // Verification-only re-decode of the exact instruction bytes.
        std::vector<u8> code;
        const u32 rva = 0x004F822Au - image.image_base;
        u32 file_offset = 0;
        if (image.rva_to_file_offset(rva, &file_offset) &&
            static_cast<std::size_t>(file_offset) + 5 <= image.bytes.size()) {
            code.assign(image.bytes.begin() + file_offset,
                        image.bytes.begin() + file_offset + 5);
            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(code.data(), code.size()), 0x004F822Au);
            CHECK(decoded.ok());
            if (decoded.ok()) {
                CHECK(decoded.insn->op == codegen::Op::Push);
                CHECK(decoded.insn->operand_count >= 1);
                if (decoded.insn->operand_count >= 1) {
                    const codegen::Operand& operand = decoded.insn->operands[0];
                    CHECK(operand.kind == codegen::OperandKind::Imm);
                    CHECK(operand.imm_width_bits == 32);
                    CHECK(!operand.imm_relative);
                    CHECK(operand.imm == 0x004F80E0ull);
                }
            }
            CHECK(code.size() == 5 && code[0] == 0x68u);
            std::printf(
                "[historical] BUG-27 ea=0x004F80E0 imm_ea=0x%08X "
                "unaligned_imm_offset=%u s3=%s closure=%s\n",
                static_cast<unsigned>(0x004F822Au + 1u),
                static_cast<unsigned>((0x004F822Au + 1u) % 4u),
                candidate == nullptr ? "not-found" : "found",
                have_closure && closure_eas.count(0x004F80E0u) != 0 ? "yes"
                                                                    : "no");
        }
    }

    // BUG-40: 0x479050 is a loop header inside sub_479010 reached only by
    // jcc at 0x47908D. It has no S2/S3 evidence.
    CHECK(find_candidate(s3, 0x00479050u) == nullptr);
    // 2026-12-14 closure 3,376 -> 1,332 batch-promoted return/jcc landing
    // blocks split sub_401A70; neither is an S3 code/data address value.
    CHECK(find_candidate(s3, 0x00401A7Bu) == nullptr);
    CHECK(find_candidate(s3, 0x00401A81u) == nullptr);

    const struct {
        guest_ea ea;
        const char* role;
        bool s3_found;
    } cases[] = {
        {0x004F80E0u, "BUG-27 EnumSystemLocalesA callback immediate "
                      "(push at 0x4F822A, imm 0x4F822B)", true},
        {0x00479050u, "BUG-40 loop header (jcc 0x47908D -> 0x479050)", false},
        {0x00401A7Bu, "2026-12-14 batch-promoted call-return/jcc block",
         false},
        {0x00401A81u, "2026-12-14 batch-promoted call-return/jcc block",
         false},
    };
    for (const auto& item : cases) {
        const AddressTakenCandidate* candidate = find_candidate(s3, item.ea);
        CHECK((candidate != nullptr) == item.s3_found);
        std::printf("[historical] ea=0x%08X role=\"%s\" s3=%s", 
                    static_cast<unsigned>(item.ea), item.role,
                    candidate == nullptr ? "not-found" : "found");
        if (have_closure) {
            std::printf(" closure=%s",
                        closure_eas.count(item.ea) != 0 ? "yes" : "no");
        }
        std::printf("\n");
        if (candidate != nullptr) {
            print_evidence(*candidate);
        }
    }

    // 0x4D3DA0 is both an S2 tail-jmp target and an S3 vtable target.
    {
        bool s2_found = false;
        for (const auto& candidate : s2.candidates) {
            if (candidate.ea == 0x004D3DA0u) {
                s2_found = true;
                break;
            }
        }
        const AddressTakenCandidate* s3_candidate =
            find_candidate(s3, 0x004D3DA0u);
        std::printf(
            "[historical] ea=0x004D3DA0 s2_tail_jmp=%s s3=%s s3_class=%s\n",
            s2_found ? "found" : "not-found",
            s3_candidate == nullptr ? "not-found" : "found",
            s3_candidate == nullptr
                ? "n/a"
                : classification_name(s3_candidate->classification));
        CHECK(s2_found);
        CHECK(s3_candidate != nullptr);
    }
}

const char* aot_tag_context(const std::string& tag) {
    if (tag == "call-target") {
        return "hard direct-call root";
    }
    if (tag == "indirect-entry") {
        return "indirect-entry seed (待核; not necessarily a code/data address)";
    }
    if (tag == "ida-fn-start") {
        return "manual ida-fn-start overlay (S6/CFG pending)";
    }
    if (tag == "pe-entry") {
        return "PE entry (S1, not S2/S3)";
    }
    return "other/unknown tag";
}

void compare_s2_s3_and_aot(const DirectCallRootDiscovery& s2,
                           const AddressTakenDiscovery& s3,
                           const std::vector<AotRoot>& closure,
                           const std::vector<KnownAddressRoot>& known,
                           bool print_all_only_new) {
    std::set<guest_ea> s2_eas;
    for (const auto& candidate : s2.candidates) {
        s2_eas.insert(candidate.ea);
    }
    std::map<guest_ea, const AddressTakenCandidate*> s3_by_ea;
    for (const auto& candidate : s3.candidates) {
        s3_by_ea[candidate.ea] = &candidate;
    }
    std::set<guest_ea> closure_eas;
    for (const AotRoot& root : closure) {
        closure_eas.insert(root.ea);
    }

    std::size_t both = 0;
    for (const auto& candidate : s3.candidates) {
        if (s2_eas.count(candidate.ea) != 0) {
            ++both;
        }
    }
    const std::size_t only_s2 = s2_eas.size() - both;
    const std::size_t only_s3 = s3.candidates.size() - both;
    const std::size_t union_size = s2_eas.size() + only_s3;
    std::printf(
        "[merge] s2_candidates=%zu s3_candidates=%zu intersection=%zu "
        "only_s2=%zu only_s3=%zu union=%zu\n",
        s2.candidates.size(), s3.candidates.size(), both, only_s2, only_s3,
        union_size);

    auto s3_class_of = [&](guest_ea ea) {
        const auto it = s3_by_ea.find(ea);
        if (it == s3_by_ea.end()) {
            return AddressTakenClassification::Pending;
        }
        return it->second->classification;
    };
    auto in_s3 = [&](guest_ea ea) { return s3_by_ea.count(ea) != 0; };
    auto in_s2 = [&](guest_ea ea) { return s2_eas.count(ea) != 0; };

    struct TagStats {
        std::size_t total = 0;
        std::size_t s2_found = 0;
        std::size_t s3_found = 0;
        std::size_t union_found = 0;
        std::size_t s3_fnptr = 0;
        std::size_t s3_tdata = 0;
        std::size_t s3_pending = 0;
    };
    std::map<std::string, TagStats> stats;
    std::map<std::string, std::size_t> union_miss_by_tag;
    std::map<std::string, std::size_t> s3_miss_by_tag;
    for (const AotRoot& root : closure) {
        TagStats& tag_stats = stats[root.tag];
        ++tag_stats.total;
        const bool f2 = in_s2(root.ea);
        const bool f3 = in_s3(root.ea);
        if (f2) {
            ++tag_stats.s2_found;
        }
        if (f3) {
            ++tag_stats.s3_found;
            switch (s3_class_of(root.ea)) {
                case AddressTakenClassification::T_FNPTR:
                    ++tag_stats.s3_fnptr;
                    break;
                case AddressTakenClassification::T_DATA:
                    ++tag_stats.s3_tdata;
                    break;
                case AddressTakenClassification::Pending:
                    ++tag_stats.s3_pending;
                    break;
            }
        }
        if (f2 || f3) {
            ++tag_stats.union_found;
        } else {
            ++union_miss_by_tag[root.tag];
        }
        if (!f3) {
            ++s3_miss_by_tag[root.tag];
        }
    }
    std::printf("[closure] roots=%zu unique=%zu\n", closure.size(),
                closure_eas.size());
    for (const auto& [tag, tag_stats] : stats) {
        std::printf(
            "[aot-tag] tag=%s total=%zu s2_found=%zu s3_found=%zu "
            "union_found=%zu s3_fnptr=%zu s3_tdata=%zu s3_pending=%zu\n",
            tag.c_str(), tag_stats.total, tag_stats.s2_found,
            tag_stats.s3_found, tag_stats.union_found, tag_stats.s3_fnptr,
            tag_stats.s3_tdata, tag_stats.s3_pending);
    }
    // only-AOT (S3) and only-AOT (S2+S3 union), by tag. Reports counts for
    // every tag/class; samples are limited unless print_all_only_new.
    for (const auto& [tag, count] : s3_miss_by_tag) {
        std::printf(
            "[aot-miss] set=s3 tag=%s count=%zu class=\"%s\"\n",
            tag.c_str(), count, aot_tag_context(tag));
    }
    for (const auto& [tag, count] : union_miss_by_tag) {
        std::printf(
            "[aot-miss] set=union tag=%s count=%zu class=\"%s\"\n",
            tag.c_str(), count, aot_tag_context(tag));
    }
    std::map<std::string, std::size_t> miss_printed;
    for (const AotRoot& root : closure) {
        if (in_s3(root.ea)) {
            continue;
        }
        std::size_t& printed = miss_printed[root.tag];
        if (!print_all_only_new && printed >= 8) {
            continue;
        }
        ++printed;
        std::printf("[aot-miss-sample] set=s3 ea=0x%08X tag=%s class=\"%s\"\n",
                    static_cast<unsigned>(root.ea), root.tag.c_str(),
                    aot_tag_context(root.tag));
    }
    // Closure roots found by S3 but not by S2: these are the address-taken
    // targets S3 adds to S2. Print per-tag counts and a bounded sample.
    std::map<std::string, std::size_t> added_total;
    std::map<std::string, std::size_t> added_printed;
    for (const AotRoot& root : closure) {
        if (!in_s3(root.ea) || in_s2(root.ea)) {
            continue;
        }
        ++added_total[root.tag];
        std::size_t& printed = added_printed[root.tag];
        if (!print_all_only_new && printed >= 8) {
            continue;
        }
        ++printed;
        const AddressTakenCandidate* candidate = s3_by_ea[root.ea];
        std::printf("[aot-s3-added] ea=0x%08X tag=%s ", 
                    static_cast<unsigned>(root.ea), root.tag.c_str());
        print_evidence(*candidate);
    }
    for (const auto& [tag, count] : added_total) {
        std::printf("[aot-s3-added-count] tag=%s count=%zu\n", tag.c_str(),
                    count);
    }
    // Union only-new (S2 or S3 candidate not present in closure), broken by
    // whether S2/S3/both found it; the S3-only subset is the address-taken
    // contribution. Print bounded samples.
    std::size_t only_new_union = 0;
    std::size_t only_new_s2_only = 0;
    std::size_t only_new_s3_only = 0;
    std::size_t only_new_both = 0;
    std::map<AddressTakenClassification, std::size_t> only_new_s3_class;
    std::set<guest_ea> printed_only_new;
    for (const auto& candidate : s2.candidates) {
        if (closure_eas.count(candidate.ea) != 0) {
            continue;
        }
        ++only_new_union;
        if (in_s3(candidate.ea)) {
            ++only_new_both;
        } else {
            ++only_new_s2_only;
        }
    }
    for (const auto& candidate : s3.candidates) {
        if (closure_eas.count(candidate.ea) != 0 || in_s2(candidate.ea)) {
            continue;
        }
        ++only_new_union;
        ++only_new_s3_only;
        ++only_new_s3_class[candidate.classification];
    }
    std::size_t only_new_known = 0;
    for (const KnownAddressRoot& known_root : known) {
        if (closure_eas.count(known_root.ea) != 0) {
            continue;
        }
        if (in_s3(known_root.ea) || in_s2(known_root.ea)) {
            ++only_new_known;
        }
    }
    std::printf(
        "[aot-diff] closure_roots=%zu s2_candidates=%zu s3_candidates=%zu "
        "union_candidates=%zu s2_s3_intersection=%zu s2_only=%zu s3_only=%zu "
        "union_only_new=%zu only_new_s2_only=%zu only_new_s3_only=%zu "
        "only_new_both=%zu only_new_known=%zu\n",
        closure.size(), s2.candidates.size(), s3.candidates.size(), union_size,
        both, only_s2, only_s3, only_new_union, only_new_s2_only,
        only_new_s3_only, only_new_both, only_new_known);
    for (const auto& [cls, count] : only_new_s3_class) {
        std::printf("[only-new-s3-class] class=%s count=%zu\n",
                    classification_name(cls), count);
    }
    // Print all known roots (verification output) with S2/S3/closure status.
    for (const KnownAddressRoot& known_root : known) {
        const AddressTakenCandidate* candidate =
            find_candidate(s3, known_root.ea);
        std::printf(
            "[known] ea=0x%08X probe=\"%s\" supplied=\"%s\" s3=%s s2=%s "
            "closure=%s",
            static_cast<unsigned>(known_root.ea), known_root.probe,
            known_root.expected, candidate == nullptr ? "not-found" : "found",
            in_s2(known_root.ea) ? "found" : "not-found",
            closure_eas.count(known_root.ea) != 0 ? "yes" : "no");
        if (candidate != nullptr) {
            std::printf(" s3_class=%s",
                        classification_name(candidate->classification));
        }
        std::printf("\n");
        if (candidate != nullptr) {
            print_evidence(*candidate);
        }
    }
    // Bounded only-new samples (S3-only subset first).
    std::size_t printed = 0;
    for (const auto& candidate : s3.candidates) {
        if (closure_eas.count(candidate.ea) != 0 || in_s2(candidate.ea)) {
            continue;
        }
        if (!print_all_only_new && printed >= 12) {
            continue;
        }
        ++printed;
        std::printf("[only-new-s3] ");
        print_evidence(candidate);
    }
    std::size_t printed_s2 = 0;
    for (const auto& candidate : s2.candidates) {
        if (closure_eas.count(candidate.ea) != 0 || in_s3(candidate.ea)) {
            continue;
        }
        if (!print_all_only_new && printed_s2 >= 6) {
            continue;
        }
        ++printed_s2;
        std::printf(
            "[only-new-s2] ea=0x%08X type=%s\n",
            static_cast<unsigned>(candidate.ea),
            candidate.evidence.front().kind ==
                    analysis::DirectBranchKind::Call
                ? "call"
                : "jmp");
    }
}

void test_real(const std::string& asset_path, const std::string& closure_path,
               bool print_all_only_new) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(asset_path, image, &error)) {
        std::fprintf(stderr, "FAIL: cannot load real AGE asset: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    DirectCallRootDiscovery s2;
    if (!analysis::discover_direct_call_jmp_targets(image, &s2, &error)) {
        std::fprintf(stderr, "FAIL: S2 discovery failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    AddressTakenDiscovery s3;
    if (!analysis::discover_address_taken_targets(image, &s3, &error)) {
        std::fprintf(stderr, "FAIL: S3 discovery failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }

    std::size_t s3_fnptr = 0;
    std::size_t s3_tdata = 0;
    std::size_t s3_pending = 0;
    for (const AddressTakenCandidate& candidate : s3.candidates) {
        switch (candidate.classification) {
            case AddressTakenClassification::T_FNPTR:
                ++s3_fnptr;
                break;
            case AddressTakenClassification::T_DATA:
                ++s3_tdata;
                break;
            case AddressTakenClassification::Pending:
                ++s3_pending;
                break;
        }
    }
    std::printf(
        "[s2] instructions_decoded=%zu decode_failures=%zu direct_call_sites=%zu "
        "direct_jmps=%zu accepted=%zu rejected=%zu candidates=%zu\n",
        s2.instructions_decoded, s2.decode_failures, s2.direct_call_sites,
        s2.direct_jmp_sites, s2.accepted_edges, s2.rejected_edges,
        s2.candidates.size());
    std::printf(
        "[s3] sections_exec=%zu sections_non_exec=%zu instructions=%zu "
        "decode_failures=%zu resync_bytes=%zu code_imm_operands=%zu "
        "code_lea_operands=%zu code_outside=%zu\n",
        s3.executable_sections_scanned, s3.non_executable_sections_scanned,
        s3.instructions_decoded, s3.decode_failures, s3.resync_bytes,
        s3.code_immediate_operands, s3.code_lea_absolute_operands,
        s3.code_values_outside_image);
    std::printf(
        "[s3] data_words=%zu data_in_image=%zu data_outside=%zu "
        "data_resource_skipped=%zu accepted=%zu "
        "rejected=%zu rejected_not_exec=%zu rejected_not_in_section=%zu "
        "rejected_outside=%zu fnptr_edges=%zu data_edges=%zu pending_edges=%zu\n",
        s3.data_words_scanned, s3.data_words_in_image,
        s3.data_words_outside_image, s3.data_words_resource_skipped,
        s3.accepted_edges, s3.rejected_edges,
        s3.rejected_not_executable, s3.rejected_not_in_section,
        s3.rejected_outside_image, s3.fnptr_edges, s3.data_edges,
        s3.pending_edges);
    std::printf(
        "[s3] candidates=%zu t_fnptr=%zu t_data=%zu pending=%zu\n",
        s3.candidates.size(), s3_fnptr, s3_tdata, s3_pending);
    {
        std::map<std::pair<std::string, AddressTakenClassification>,
                 std::size_t>
            source_counts;
        for (const AddressTakenCandidate& candidate : s3.candidates) {
            for (const AddressTakenEvidence& evidence : candidate.evidence) {
                ++source_counts[{evidence.source_section_name,
                                 evidence.classification}];
            }
        }
        for (const auto& [key, count] : source_counts) {
            std::printf(
                "[s3-source] section=%s class=%s edges=%zu\n",
                key.first.empty() ? "<unnamed>" : key.first.c_str(),
                classification_name(key.second), count);
        }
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

    test_historical(image, s3, s2, closure, have_closure);

    // Known-root verification: the expected evidence is asserted; the known
    // roots never enter discovery.
    const std::vector<KnownAddressRoot>& roots = known_roots();
    for (const KnownAddressRoot& known : roots) {
        const AddressTakenCandidate* candidate =
            find_candidate(s3, known.ea);
        CHECK(candidate != nullptr);
        if (candidate != nullptr && known.check_class) {
            CHECK(candidate->classification == known.classification);
        }
        for (const ExpectedAddressEvidence& expected : known.expected_evidence) {
            CHECK(find_evidence(candidate, expected.source_ea, expected.kind) !=
                  nullptr);
        }
    }

    if (have_closure) {
        compare_s2_s3_and_aot(s2, s3, closure, roots, print_all_only_new);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string asset_path;
    std::string closure_path;
    bool print_all_only_new = false;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--all-only-new") {
            print_all_only_new = true;
        } else {
            positional.push_back(arg);
        }
    }
    if (positional.size() >= 1) {
        asset_path = positional[0];
    }
    if (positional.size() >= 2) {
        closure_path = positional[1];
    }

    test_synthetic();
    test_error_path();
    if (!asset_path.empty()) {
        test_real(asset_path, closure_path, print_all_only_new);
    } else {
        std::printf(
            "[address-taken] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_02_address_taken_roots_probe: ok\n");
    return 0;
}
