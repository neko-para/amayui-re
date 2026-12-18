// Module 06 C++ EH + SEH4 metadata parsing first-slice probe (E1/S0-1
// precursor). Synthetic fixture asserts FuncInfo/UnwindMap/TryBlockMap/
// HandlerType parsing and boundary rejects; the optional real-AGE path reads
// one real PE, runs the same API, prints counts/evidence and compares
// read-only against the design reference numbers. It does not read `.c`,
// `.lst`, the AOT closure, known roots, EA tables, names, hashes, or pins.
//
// Usage: age_engine_06_eh_metadata_probe [<AGE.EXE-path>]

#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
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
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kEntryRva = 0x1000;
constexpr u32 kFileSize = 0x2000;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextSize = 0x1000;
constexpr u32 kRdataRawOffset = 0x1400;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kRdataSize = 0xA00;
constexpr u32 kFuncInfoMagic = 0x19930522u;

constexpr u32 kHandlerTargetEa = kImageBase + 0x1000;
constexpr u32 kActionEa = kImageBase + 0x1010;
constexpr u32 kHandlerAEa = kImageBase + 0x1020;
constexpr u32 kHandlerBEa = kImageBase + 0x1030;
constexpr u32 kCppHelperEa = kImageBase + 0x1040;
constexpr u32 kSeh4HelperEa = kImageBase + 0x1060;
constexpr u32 kHandlerEntryEa = kImageBase + 0x1100;
constexpr u32 kStub1Ea = kImageBase + 0x1101;
constexpr u32 kStub2Ea = kImageBase + 0x1120;
constexpr u32 kStub3Ea = kImageBase + 0x1140;
constexpr u32 kStub4Ea = kImageBase + 0x1160;
constexpr u32 kSeh4CallerEa = kImageBase + 0x1180;
constexpr u32 kInlineSeh4Ea = kImageBase + 0x11C0;
constexpr u32 kProlog3CallerEa = kImageBase + 0x11F0;
constexpr u32 kStdPrologEa = kImageBase + 0x1210;
constexpr u32 kStdUnresolvedEa = kImageBase + 0x1240;
constexpr u32 kNonStubHandlerEa = kImageBase + 0x1280;

constexpr u32 kFuncInfoEa = kImageBase + 0x2000;
constexpr u32 kUnwindEa = kImageBase + 0x2040;
constexpr u32 kTryBlockEa = kImageBase + 0x2060;
constexpr u32 kHandlerArrayEa = kImageBase + 0x2080;
constexpr u32 kCleanupFuncInfoEa = kImageBase + 0x20C0;
constexpr u32 kCleanupUnwindEa = kImageBase + 0x2100;
constexpr u32 kBadFuncInfoEa = kImageBase + 0x2140;
constexpr u32 kScopeTableEa = kImageBase + 0x2180;
constexpr u32 kTypeDescEa = kImageBase + 0x2300;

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

void put_code(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& code) {
    const std::size_t offset = text_offset(rva);
    std::copy(code.begin(), code.end(), bytes.begin() + offset);
}

void put_data(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& data) {
    const std::size_t offset = rdata_offset(rva);
    std::copy(data.begin(), data.end(), bytes.begin() + offset);
}

void emit_mov_jmp(std::vector<u8>& bytes, u32 rva, u32 imm, u32 target) {
    put_code(bytes, rva,
             {0xB8, static_cast<u8>(imm & 0xffu),
              static_cast<u8>((imm >> 8) & 0xffu),
              static_cast<u8>((imm >> 16) & 0xffu),
              static_cast<u8>((imm >> 24) & 0xffu), 0xE9, 0x00, 0x00, 0x00,
              0x00});
    const u32 rel = target - (kImageBase + rva + 10u);
    put_u32(bytes, text_offset(rva) + 6, rel);
}

void emit_call(std::vector<u8>& bytes, std::size_t offset, u32 call_ea,
               u32 target_ea) {
    put_u32(bytes, offset, target_ea - (call_ea + 5u));
}

std::vector<u8> make_fixture() {
    std::vector<u8> bytes(kFileSize, 0);

    bytes[0] = 'M';
    bytes[1] = 'Z';
    put_u32(bytes, 0x3C, kPeOffset);
    bytes[kPeOffset + 0] = 'P';
    bytes[kPeOffset + 1] = 'E';
    put_u16(bytes, kPeOffset + 4, 0x014C);
    put_u16(bytes, kPeOffset + 6, 2);
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, 0x0102);

    put_u16(bytes, kOptionalOffset + 0, 0x010B);
    put_u32(bytes, kOptionalOffset + 16, kEntryRva);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, 0x1000);
    put_u32(bytes, kOptionalOffset + 36, 0x200);
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u32(bytes, kOptionalOffset + 72, 0x100000);
    put_u32(bytes, kOptionalOffset + 92, 16);

    put_section_header(bytes, 0, ".text", kTextSize, kTextRva, kTextSize,
                       kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".rdata", kRdataSize, kRdataRva, kRdataSize,
                       kRdataRawOffset, 0x40000040);

    std::fill(bytes.begin() + kTextRawOffset,
              bytes.begin() + kTextRawOffset + kTextSize, 0xCC);

    // Executable leaf targets.
    put_code(bytes, 0x1000, {0xC3});
    put_code(bytes, 0x1010, {0xC3});
    put_code(bytes, 0x1020, {0xC3});
    put_code(bytes, 0x1030, {0xC3});
    put_code(bytes, 0x1280, {0xC3});

    // C++ EH prolog3 helper: push eax; fs:[0] read; ...; fs:[0] write; ret.
    put_code(bytes, 0x1040,
             {0x50, 0x64, 0xFF, 0x35, 0x00, 0x00, 0x00, 0x00, 0x8D, 0x44,
              0x24, 0x0C, 0x83, 0xEC, 0x04, 0x64, 0xA3, 0x00, 0x00, 0x00,
              0x00, 0xC3});

    // SEH4 prolog4 helper: push <executable handler>; fs:[0] read; ...;
    // fs:[0] write; ret.
    put_code(bytes, 0x1060,
             {0x68, static_cast<u8>(kHandlerTargetEa & 0xffu),
              static_cast<u8>((kHandlerTargetEa >> 8) & 0xffu),
              static_cast<u8>((kHandlerTargetEa >> 16) & 0xffu),
              static_cast<u8>((kHandlerTargetEa >> 24) & 0xffu), 0x64, 0xFF,
              0x35, 0x00, 0x00, 0x00, 0x00, 0x8D, 0x44, 0x24, 0x0C, 0x64,
              0xA3, 0x00, 0x00, 0x00, 0x00, 0xC3});

    // Handler entry: nop; mov eax, FuncInfo; jmp target. The accepted handler
    // stub anchor is the mov at kStub1Ea.
    put_code(bytes, 0x1100, {0x90});
    emit_mov_jmp(bytes, 0x1101, kFuncInfoEa, kHandlerTargetEa);
    emit_mov_jmp(bytes, 0x1120, kFuncInfoEa, kHandlerTargetEa);
    emit_mov_jmp(bytes, 0x1140, kCleanupFuncInfoEa, kHandlerTargetEa);
    emit_mov_jmp(bytes, 0x1160, kBadFuncInfoEa, kHandlerTargetEa);

    // SEH4 prolog4 caller: push 0x14; push scope; call helper.
    put_code(bytes, 0x1180,
             {0x6A, 0x14, 0x68, static_cast<u8>(kScopeTableEa & 0xffu),
              static_cast<u8>((kScopeTableEa >> 8) & 0xffu),
              static_cast<u8>((kScopeTableEa >> 16) & 0xffu),
              static_cast<u8>((kScopeTableEa >> 24) & 0xffu), 0xE8, 0x00,
              0x00, 0x00, 0x00});
    emit_call(bytes, text_offset(0x1180) + 8, kImageBase + 0x1180 + 7u,
              kSeh4HelperEa);

    // Inline SEH4: push -2; push scope; push handler; fs read; push eax;
    // fs write; ret.
    put_code(bytes, 0x11C0,
             {0x6A, 0xFE, 0x68, static_cast<u8>(kScopeTableEa & 0xffu),
              static_cast<u8>((kScopeTableEa >> 8) & 0xffu),
              static_cast<u8>((kScopeTableEa >> 16) & 0xffu),
              static_cast<u8>((kScopeTableEa >> 24) & 0xffu), 0x68,
              static_cast<u8>(kHandlerTargetEa & 0xffu),
              static_cast<u8>((kHandlerTargetEa >> 8) & 0xffu),
              static_cast<u8>((kHandlerTargetEa >> 16) & 0xffu),
              static_cast<u8>((kHandlerTargetEa >> 24) & 0xffu), 0x64, 0xA1,
              0x00, 0x00, 0x00, 0x00, 0x50, 0x64, 0xA3, 0x00, 0x00, 0x00,
              0x00, 0xC3});

    // prolog3 caller: push 8; mov eax, handler entry; call C++ helper.
    put_code(bytes, 0x11F0,
             {0x6A, 0x08, 0xB8,
              static_cast<u8>(kHandlerEntryEa & 0xffu),
              static_cast<u8>((kHandlerEntryEa >> 8) & 0xffu),
              static_cast<u8>((kHandlerEntryEa >> 16) & 0xffu),
              static_cast<u8>((kHandlerEntryEa >> 24) & 0xffu), 0xE8, 0x00,
              0x00, 0x00, 0x00});
    emit_call(bytes, text_offset(0x11F0) + 8, kImageBase + 0x11F0 + 7u,
              kCppHelperEa);

    // Standard C++ EH prologue: push -1; push handler entry; fs read;
    // push; lea; fs write; ret.
    auto emit_std_prologue = [&](u32 rva, u32 handler) {
        put_code(bytes, rva,
                 {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68,
                  static_cast<u8>(handler & 0xffu),
                  static_cast<u8>((handler >> 8) & 0xffu),
                  static_cast<u8>((handler >> 16) & 0xffu),
                  static_cast<u8>((handler >> 24) & 0xffu), 0x64, 0xA1, 0x00,
                  0x00, 0x00, 0x00, 0x50, 0x8D, 0x45, 0xF4, 0x64, 0xA3, 0x00,
                  0x00, 0x00, 0x00, 0xC3});
    };
    emit_std_prologue(0x1210, kHandlerEntryEa);
    emit_std_prologue(0x1240, kNonStubHandlerEa);

    // Valid FuncInfo at kFuncInfoEa with one try block, two handlers.
    put_data(bytes, 0x2000,
             {0x22, 0x05, 0x93, 0x19, 0x02, 0x00, 0x00, 0x00,
              static_cast<u8>(kUnwindEa & 0xffu),
              static_cast<u8>((kUnwindEa >> 8) & 0xffu),
              static_cast<u8>((kUnwindEa >> 16) & 0xffu),
              static_cast<u8>((kUnwindEa >> 24) & 0xffu),
              0x01, 0x00, 0x00, 0x00,
              static_cast<u8>(kTryBlockEa & 0xffu),
              static_cast<u8>((kTryBlockEa >> 8) & 0xffu),
              static_cast<u8>((kTryBlockEa >> 16) & 0xffu),
              static_cast<u8>((kTryBlockEa >> 24) & 0xffu),
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00});
    // UnwindMap: entry 0 terminal/no action, entry 1 action in .text.
    put_data(bytes, 0x2040,
             {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00,
              static_cast<u8>(kActionEa & 0xffu),
              static_cast<u8>((kActionEa >> 8) & 0xffu),
              static_cast<u8>((kActionEa >> 16) & 0xffu),
              static_cast<u8>((kActionEa >> 24) & 0xffu)});
    // TryBlockMap: tryLow=0, tryHigh=0, catchHigh=1, nCatches=2.
    put_data(bytes, 0x2060,
             {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
              static_cast<u8>(kHandlerArrayEa & 0xffu),
              static_cast<u8>((kHandlerArrayEa >> 8) & 0xffu),
              static_cast<u8>((kHandlerArrayEa >> 16) & 0xffu),
              static_cast<u8>((kHandlerArrayEa >> 24) & 0xffu)});
    // HandlerType 0: catch-all (pType=0), adjectives=0x40.
    // HandlerType 1: typed pType=TypeDescriptor, adjectives=9, disp=-4.
    put_data(bytes, 0x2080,
             {0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00,
              static_cast<u8>(kHandlerAEa & 0xffu),
              static_cast<u8>((kHandlerAEa >> 8) & 0xffu),
              static_cast<u8>((kHandlerAEa >> 16) & 0xffu),
              static_cast<u8>((kHandlerAEa >> 24) & 0xffu),
              0x09, 0x00, 0x00, 0x00,
              static_cast<u8>(kTypeDescEa & 0xffu),
              static_cast<u8>((kTypeDescEa >> 8) & 0xffu),
              static_cast<u8>((kTypeDescEa >> 16) & 0xffu),
              static_cast<u8>((kTypeDescEa >> 24) & 0xffu),
              0xFC, 0xFF, 0xFF, 0xFF,
              static_cast<u8>(kHandlerBEa & 0xffu),
              static_cast<u8>((kHandlerBEa >> 8) & 0xffu),
              static_cast<u8>((kHandlerBEa >> 16) & 0xffu),
              static_cast<u8>((kHandlerBEa >> 24) & 0xffu)});

    // Cleanup-only FuncInfo at kCleanupFuncInfoEa (nTryBlocks=0).
    put_data(bytes, 0x20C0,
             {0x22, 0x05, 0x93, 0x19, 0x02, 0x00, 0x00, 0x00,
              static_cast<u8>(kCleanupUnwindEa & 0xffu),
              static_cast<u8>((kCleanupUnwindEa >> 8) & 0xffu),
              static_cast<u8>((kCleanupUnwindEa >> 16) & 0xffu),
              static_cast<u8>((kCleanupUnwindEa >> 24) & 0xffu),
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
    put_data(bytes, 0x2100,
             {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
              0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00});

    // Bad FuncInfo at kBadFuncInfoEa: valid magic, invalid pUnwindMap.
    put_data(bytes, 0x2140,
             {0x22, 0x05, 0x93, 0x19, 0x02, 0x00, 0x00, 0x00,
              0xFF, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});

    // Scope table bytes (not parsed in this slice).
    put_data(bytes, 0x2180, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
                             15, 16});

    // Guest TypeDescriptor-looking data (name is not parsed here).
    put_data(bytes, 0x2300, {0, 0, 0, 0, 0, 0, 0, 0, '.', '?', 'A', 'V',
                             'F', 'i', 'x', 't', 'u', 'r', 'e', '@', '@', 0});

    return bytes;
}

const eh::EhFuncInfoRecord* find_fi(const eh::EhFuncInfoManifest& manifest,
                                    guest_ea ea) {
    for (const eh::EhFuncInfoRecord& record : manifest.func_infos) {
        if (record.funcinfo_ea == ea) {
            return &record;
        }
    }
    return nullptr;
}

const eh::EhOwnerCandidate* find_owner_by_handler(
    const eh::EhFuncInfoManifest& manifest, guest_ea handler_ea,
    eh::EhPatternKind kind) {
    for (const eh::EhOwnerCandidate& owner : manifest.owner_candidates) {
        if (owner.registered_handler_ea == handler_ea &&
            owner.registration_kind == kind) {
            return &owner;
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

bool ea_raw_backed(const loader::PeImage& image, guest_ea ea) {
    if (ea < image.image_base) {
        return false;
    }
    const u32 rva = ea - image.image_base;
    if (rva >= image.size_of_image) {
        return false;
    }
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) {
        return false;
    }
    const u32 span = std::min<u32>(section->vsize, section->raw_size);
    return rva >= section->va && rva - section->va < span;
}

bool write_u32_at(loader::PeImage& image, guest_ea ea, u32 value) {
    if (ea < image.image_base) {
        return false;
    }
    const u32 rva = ea - image.image_base;
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr) {
        return false;
    }
    const u32 span = std::min<u32>(section->vsize, section->raw_size);
    if (rva < section->va || rva - section->va + 4 > span) {
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(section->raw_offset) +
                               (rva - section->va);
    if (offset + 4 > image.bytes.size()) {
        return false;
    }
    put_u32(image.bytes, offset, value);
    return true;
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
    CHECK(recognition.handler_stub_candidates == 4);
    CHECK(recognition.standard_prologue_candidates == 2);
    CHECK(recognition.prolog3_helper_calls == 1);
    CHECK(recognition.seh4_prologue_candidates == 1);
    CHECK(recognition.seh4_inline_candidates == 1);

    eh::EhFuncInfoManifest result;
    error = "stale";
    CHECK(eh::parse_eh_metadata(image, recognition, &result, &error));
    CHECK(error.empty());

    CHECK(result.handler_stub_accepted == 4);
    CHECK(result.handler_stub_uncertain == 0);
    CHECK(result.handler_stub_rejected == 0);
    CHECK(result.handler_stub_signature_sites ==
          result.handler_stub_accepted + result.handler_stub_uncertain +
              result.handler_stub_rejected);
    CHECK(result.stubs_without_funcinfo.empty());

    CHECK(result.func_infos.size() == 3);
    CHECK(result.func_infos_parsed == 2);
    CHECK(result.func_infos_rejected == 1);
    CHECK(result.func_infos_with_try_blocks == 1);
    CHECK(result.cleanup_only_func_infos == 1);
    CHECK(result.func_infos_with_multiple_handler_stubs == 1);
    CHECK(result.eh_flags_zero_func_infos == 1);
    CHECK(result.eh_flags_one_func_infos == 1);

    const eh::EhFuncInfoRecord* valid = find_fi(result, kFuncInfoEa);
    CHECK(valid != nullptr);
    if (valid != nullptr) {
        CHECK(valid->parsed);
        CHECK(valid->rejection == eh::EhMetadataRejection::None);
        CHECK(valid->reason.empty());
        CHECK(valid->magic == kFuncInfoMagic);
        CHECK(valid->magic_number == kFuncInfoMagic);
        CHECK(valid->bbt_flags == 0);
        CHECK(valid->max_state == 2);
        CHECK(valid->unwind_map_ea == kUnwindEa);
        CHECK(valid->n_try_blocks == 1);
        CHECK(valid->try_block_map_ea == kTryBlockEa);
        CHECK(valid->n_ip_map_entries == 0);
        CHECK(valid->ip_to_state_map_ea == 0);
        CHECK(valid->es_type_list_ea == 0);
        CHECK(valid->eh_flags == 1);
        CHECK(valid->handler_stubs.size() == 2);
        if (valid->handler_stubs.size() == 2) {
            CHECK(valid->handler_stubs[0].handler_stub_ea == kStub1Ea);
            CHECK(valid->handler_stubs[1].handler_stub_ea == kStub2Ea);
            CHECK(valid->handler_stubs[0].has_transfer_target);
            CHECK(valid->handler_stubs[0].transfer_target_ea ==
                  kHandlerTargetEa);
            CHECK(!valid->handler_stubs[0].resolved_via_import);
        }
    }
    const eh::EhFuncInfoRecord* cleanup =
        find_fi(result, kCleanupFuncInfoEa);
    CHECK(cleanup != nullptr);
    if (cleanup != nullptr) {
        CHECK(cleanup->parsed);
        CHECK(cleanup->n_try_blocks == 0);
        CHECK(cleanup->eh_flags == 0);
        CHECK(cleanup->handler_stubs.size() == 1);
        if (cleanup->handler_stubs.size() == 1) {
            CHECK(cleanup->handler_stubs[0].handler_stub_ea == kStub3Ea);
        }
    }
    const eh::EhFuncInfoRecord* bad = find_fi(result, kBadFuncInfoEa);
    CHECK(bad != nullptr);
    if (bad != nullptr) {
        CHECK(!bad->parsed);
        CHECK(bad->rejection ==
              eh::EhMetadataRejection::UnwindMapOutsideImage);
        CHECK(!bad->reason.empty());
        CHECK(bad->handler_stubs.size() == 1);
    }

    CHECK(result.unwind_entries_total == 4);
    CHECK(result.unwind_entries.size() == 4);
    CHECK(result.unwind_entries_with_action == 1);
    CHECK(result.distinct_unwind_action_eas == 1);
    bool saw_terminal = false;
    bool saw_action = false;
    for (const eh::EhUnwindMapEntry& entry : result.unwind_entries) {
        CHECK(entry.funcinfo_ea == kFuncInfoEa ||
              entry.funcinfo_ea == kCleanupFuncInfoEa);
        if (entry.funcinfo_ea == kFuncInfoEa && entry.index == 0) {
            CHECK(entry.to_state == -1);
            CHECK(entry.action_ea == 0);
            saw_terminal = true;
        }
        if (entry.funcinfo_ea == kFuncInfoEa && entry.index == 1) {
            CHECK(entry.to_state == 0);
            CHECK(entry.action_ea == kActionEa);
            CHECK(entry.action_executable);
            saw_action = true;
        }
    }
    CHECK(saw_terminal);
    CHECK(saw_action);

    CHECK(result.try_blocks_total == 1);
    CHECK(result.try_blocks.size() == 1);
    if (result.try_blocks.size() == 1) {
        const eh::EhTryBlockRecord& tb = result.try_blocks[0];
        CHECK(tb.funcinfo_ea == kFuncInfoEa);
        CHECK(tb.index == 0);
        CHECK(tb.try_low == 0);
        CHECK(tb.try_high == 0);
        CHECK(tb.catch_high == 1);
        CHECK(tb.n_catches == 2);
        CHECK(tb.handler_array_ea == kHandlerArrayEa);
    }

    CHECK(result.handlers_total == 2);
    CHECK(result.catch_all_handlers == 1);
    CHECK(result.typed_handlers == 1);
    if (result.handlers.size() == 2) {
        const eh::EhHandlerRecord& h0 = result.handlers[0];
        CHECK(h0.funcinfo_ea == kFuncInfoEa);
        CHECK(h0.try_block_index == 0);
        CHECK(h0.handler_index == 0);
        CHECK(h0.handler_type_ea == kHandlerArrayEa);
        CHECK(h0.adjectives == 0x40);
        CHECK(h0.type_descriptor_ea == 0);
        CHECK(h0.catch_all);
        CHECK(h0.address_of_handler_ea == kHandlerAEa);
        const eh::EhHandlerRecord& h1 = result.handlers[1];
        CHECK(h1.handler_type_ea == kHandlerArrayEa + 16);
        CHECK(h1.adjectives == 9);
        CHECK(h1.type_descriptor_ea == kTypeDescEa);
        CHECK(h1.disp_catch_obj == -4);
        CHECK(h1.address_of_handler_ea == kHandlerBEa);
        CHECK(!h1.catch_all);
    }

    CHECK(result.owner_candidates_total == 3);
    CHECK(result.owner_candidates_resolved == 2);
    CHECK(result.owner_candidates_unresolved == 1);
    CHECK(result.owner_candidates_on_try_func_infos == 2);
    CHECK(result.owner_candidates_on_cleanup_only_func_infos == 0);
    CHECK(result.owner_candidates_on_rejected_func_infos == 0);
    CHECK(result.shared_func_infos_multiple_owners == 1);
    CHECK(result.owners_on_shared_func_infos == 2);
    CHECK(result.max_owners_per_funcinfo == 2);
    const eh::EhOwnerCandidate* std_owner = find_owner_by_handler(
        result, kHandlerEntryEa, eh::EhPatternKind::CppEhStandardPrologue);
    CHECK(std_owner != nullptr);
    if (std_owner != nullptr) {
        CHECK(std_owner->resolved);
        CHECK(std_owner->funcinfo_ea == kFuncInfoEa);
        CHECK(std_owner->handler_stub_ea == kStub1Ea);
        CHECK(std_owner->reason.empty());
    }
    const eh::EhOwnerCandidate* p3_owner = find_owner_by_handler(
        result, kHandlerEntryEa, eh::EhPatternKind::CppEhPrologueHelperCall);
    CHECK(p3_owner != nullptr);
    if (p3_owner != nullptr) {
        CHECK(p3_owner->resolved);
        CHECK(p3_owner->funcinfo_ea == kFuncInfoEa);
        CHECK(p3_owner->handler_stub_ea == kStub1Ea);
    }
    const eh::EhOwnerCandidate* unresolved_owner = find_owner_by_handler(
        result, kNonStubHandlerEa,
        eh::EhPatternKind::CppEhStandardPrologue);
    CHECK(unresolved_owner != nullptr);
    if (unresolved_owner != nullptr) {
        CHECK(!unresolved_owner->resolved);
        CHECK(unresolved_owner->funcinfo_ea == 0);
        CHECK(!unresolved_owner->reason.empty());
    }

    CHECK(result.seh4_total_frames == 2);
    CHECK(result.seh4_prolog4_frames == 1);
    CHECK(result.seh4_inline_frames == 1);
    CHECK(result.seh4_frames.size() == 2);
    CHECK(result.seh4_prologue_rejected == 0);
    for (const eh::EhSeh4FrameCandidate& frame : result.seh4_frames) {
        CHECK(frame.scope_table_ea == kScopeTableEa);
        CHECK(frame.handler_ea == kHandlerTargetEa);
    }
    bool saw_inline = false;
    bool saw_prolog4 = false;
    for (const eh::EhSeh4FrameCandidate& frame : result.seh4_frames) {
        if (frame.inline_frame) {
            saw_inline = true;
        } else {
            saw_prolog4 = true;
        }
    }
    CHECK(saw_inline);
    CHECK(saw_prolog4);

    // Null output error path.
    eh::EhFuncInfoManifest null_out;
    error = "stale";
    CHECK(!eh::parse_eh_metadata(image, recognition, nullptr, &error));
    CHECK(!error.empty());

    // A malformed input manifest with an accepted stub missing its FuncInfo EA
    // must retain the stub EA instead of silently dropping it.
    eh::EhRecognitionManifest missing = recognition;
    bool cleared = false;
    for (eh::EhCandidate& candidate : missing.candidates) {
        if (candidate.kind == eh::EhPatternKind::HandlerStub &&
            candidate.status == eh::EhCandidateStatus::PatternCandidate &&
            candidate.has_funcinfo_ea) {
            candidate.has_funcinfo_ea = false;
            cleared = true;
            break;
        }
    }
    CHECK(cleared);
    eh::EhFuncInfoManifest missing_result;
    CHECK(eh::parse_eh_metadata(image, missing, &missing_result, &error));
    CHECK(missing_result.stubs_without_funcinfo.size() == 1);
    CHECK(missing_result.handler_stub_accepted == 4);

    // Mutate the parsed image after recognition so the metadata parser must
    // re-validate magic and every boundary itself. Each case expects a rejected
    // FuncInfo record with the named reason, never a silent drop.
    auto check_rejected = [&](const char* label, guest_ea fi_ea, auto mutate,
                              eh::EhMetadataRejection expected) {
        loader::PeImage mutated = image;
        CHECK(mutate(mutated));
        eh::EhFuncInfoManifest m;
        std::string e;
        const bool ok = eh::parse_eh_metadata(mutated, recognition, &m, &e);
        if (!ok || !e.empty()) {
            std::fprintf(stderr, "FAIL %s: parse_eh_metadata error: %s\n",
                         label, e.c_str());
            ++g_failures;
            return;
        }
        const eh::EhFuncInfoRecord* record = find_fi(m, fi_ea);
        if (record == nullptr) {
            std::fprintf(stderr, "FAIL %s: FuncInfo record missing\n", label);
            ++g_failures;
            return;
        }
        if (record->parsed ||
            record->rejection != expected || record->reason.empty()) {
            std::fprintf(stderr,
                         "FAIL %s: parsed=%d rejection=%s expected=%s\n",
                         label, record->parsed ? 1 : 0,
                         eh::eh_metadata_rejection_name(record->rejection),
                         eh::eh_metadata_rejection_name(expected));
            ++g_failures;
            return;
        }
        CHECK(m.func_infos.size() == 3);
    };

    check_rejected(
        "magic_mismatch", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa, 0u);
        },
        eh::EhMetadataRejection::FuncInfoMagicMismatch);
    check_rejected(
        "bbt_flags", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa, 0x39930522u);
        },
        eh::EhMetadataRejection::FuncInfoBbtFlagsNotZero);
    check_rejected(
        "ip_map", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa + 20, 1u);
        },
        eh::EhMetadataRejection::UnsupportedIPMap);
    check_rejected(
        "es_type_list", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa + 28, kTypeDescEa);
        },
        eh::EhMetadataRejection::UnsupportedESTypeList);
    check_rejected(
        "eh_flags", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa + 32, 2u);
        },
        eh::EhMetadataRejection::UnsupportedEHFlags);
    check_rejected(
        "unwind_map_outside", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa + 8, 0x7FFFFFFFu);
        },
        eh::EhMetadataRejection::UnwindMapOutsideImage);
    check_rejected(
        "unwind_map_truncated", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa + 4, 0x100000u);
        },
        eh::EhMetadataRejection::UnwindMapTruncated);
    check_rejected(
        "unwind_action_not_exec", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kUnwindEa + 12, kTypeDescEa);
        },
        eh::EhMetadataRejection::UnwindActionNotExecutable);
    check_rejected(
        "try_block_map_outside", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kFuncInfoEa + 16, 0x7FFFFFFFu);
        },
        eh::EhMetadataRejection::TryBlockMapOutsideImage);
    check_rejected(
        "try_range_invalid", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kTryBlockEa + 4, 1u);
        },
        eh::EhMetadataRejection::TryBlockRangeInvalid);
    check_rejected(
        "handler_array_truncated", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kTryBlockEa + 12, 0x1000u);
        },
        eh::EhMetadataRejection::HandlerArrayTruncated);
    check_rejected(
        "handler_array_outside", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kTryBlockEa + 16, 0x7FFFFFFFu);
        },
        eh::EhMetadataRejection::HandlerArrayOutsideImage);
    check_rejected(
        "handler_adjectives", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kHandlerArrayEa, 0x10u);
        },
        eh::EhMetadataRejection::HandlerAdjectivesUnsupported);
    check_rejected(
        "handler_type_desc_outside", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kHandlerArrayEa + 4, 0x7FFFFFFFu);
        },
        eh::EhMetadataRejection::HandlerTypeTypeDescOutsideImage);
    check_rejected(
        "handler_address_not_exec", kFuncInfoEa,
        [&](loader::PeImage& m) {
            return write_u32_at(m, kHandlerArrayEa + 12, kTypeDescEa);
        },
        eh::EhMetadataRejection::HandlerAddressNotExecutable);

    std::printf(
        "[eh-meta-synthetic] fi=%zu/%zu try=%zu handlers=%zu(/%zu+%zu) "
        "unwind=%zu/%zu owners=%zu/%zu seh4=%zu(%zu+%zu)\n",
        result.func_infos_parsed, result.func_infos_rejected,
        result.try_blocks_total, result.handlers_total,
        result.catch_all_handlers, result.typed_handlers,
        result.unwind_entries_total, result.unwind_entries_with_action,
        result.owner_candidates_resolved,
        result.owner_candidates_unresolved, result.seh4_total_frames,
        result.seh4_prolog4_frames, result.seh4_inline_frames);
}

struct DesignReference {
    std::size_t handler_stubs = 544;
    std::size_t func_infos = 544;
    std::size_t try_functions = 75;
    std::size_t try_blocks = 108;
    std::size_t handlers = 146;
    std::size_t catch_all = 94;
    std::size_t typed = 52;
    std::size_t unwind_with_action = 1464;
    std::size_t distinct_actions = 1463;
    std::size_t eh_flags_zero = 362;
    std::size_t eh_flags_one = 182;
    std::size_t shared_func_infos = 94;
    std::size_t owners_on_shared = 367;
    std::size_t owner_functions = 817;
    std::size_t try_owner_functions = 75;
    std::size_t cleanup_only_functions = 742;
    std::size_t max_owners_per_funcinfo = 21;
    std::size_t seh4_frames = 39;
    std::size_t seh4_prolog4 = 38;
    std::size_t seh4_inline = 1;
};

void print_delta(const char* name, std::size_t actual,
                 std::size_t reference) {
    const long delta = static_cast<long>(actual) - static_cast<long>(reference);
    std::printf("[eh-meta-ref] %-28s design=%zu actual=%zu delta=%+ld\n", name,
                reference, actual, delta);
}

void print_fi(const eh::EhFuncInfoRecord& record) {
    std::printf(
        "  fi=0x%08X parsed=%d magic=0x%08X maxState=%u unwind=0x%08X "
        "nTry=%u try=0x%08X nIP=%u pIP=0x%08X pES=0x%08X EHFlags=%u "
        "stubs=%zu",
        record.funcinfo_ea, record.parsed ? 1 : 0, record.magic,
        record.max_state, record.unwind_map_ea, record.n_try_blocks,
        record.try_block_map_ea, record.n_ip_map_entries,
        record.ip_to_state_map_ea, record.es_type_list_ea, record.eh_flags,
        record.handler_stubs.size());
    if (!record.parsed) {
        std::printf(" rejection=%s reason=%s",
                    eh::eh_metadata_rejection_name(record.rejection),
                    record.reason.c_str());
    }
    std::printf("\n");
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
    eh::EhFuncInfoManifest result;
    if (!eh::parse_eh_metadata(image, recognition, &result, &error)) {
        std::fprintf(stderr, "FAIL: metadata parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    std::printf(
        "[eh-meta] handler_stubs accepted/uncertain/rejected=%zu/%zu/%zu "
        "signature_sites=%zu stub_without_fi=%zu\n",
        result.handler_stub_accepted, result.handler_stub_uncertain,
        result.handler_stub_rejected, result.handler_stub_signature_sites,
        result.stubs_without_funcinfo.size());
    std::printf(
        "[eh-meta] fi parsed/rejected=%zu/%zu with_try=%zu cleanup=%zu "
        "multi_stub=%zu EHFlags0/1=%zu/%zu\n",
        result.func_infos_parsed, result.func_infos_rejected,
        result.func_infos_with_try_blocks, result.cleanup_only_func_infos,
        result.func_infos_with_multiple_handler_stubs,
        result.eh_flags_zero_func_infos, result.eh_flags_one_func_infos);
    std::printf(
        "[eh-meta] try_blocks=%zu handlers=%zu catch_all=%zu typed=%zu "
        "unwind_entries=%zu with_action=%zu distinct_actions=%zu\n",
        result.try_blocks_total, result.handlers_total,
        result.catch_all_handlers, result.typed_handlers,
        result.unwind_entries_total, result.unwind_entries_with_action,
        result.distinct_unwind_action_eas);
    std::printf(
        "[eh-meta] owners total/resolved/unresolved=%zu/%zu/%zu "
        "try_owners=%zu cleanup_owners=%zu rejected_fi_owners=%zu "
        "shared_fi=%zu owners_on_shared=%zu max_owners=%zu\n",
        result.owner_candidates_total, result.owner_candidates_resolved,
        result.owner_candidates_unresolved,
        result.owner_candidates_on_try_func_infos,
        result.owner_candidates_on_cleanup_only_func_infos,
        result.owner_candidates_on_rejected_func_infos,
        result.shared_func_infos_multiple_owners,
        result.owners_on_shared_func_infos, result.max_owners_per_funcinfo);
    std::printf(
        "[eh-meta] seh4 frames=%zu prolog4=%zu inline=%zu "
        "prologue_rejected=%zu (separate from C++ EH metadata)\n",
        result.seh4_total_frames, result.seh4_prolog4_frames,
        result.seh4_inline_frames, result.seh4_prologue_rejected);

    // Mechanically check the real result. These are invariants of the parse,
    // not design-reference number assertions.
    CHECK(result.handler_stub_accepted ==
          recognition.handler_stub_candidates);
    CHECK(result.handler_stub_uncertain ==
          recognition.handler_stub_uncertain);
    CHECK(result.handler_stub_rejected ==
          recognition.handler_stub_rejected);
    CHECK(result.handler_stub_accepted + result.handler_stub_uncertain +
              result.handler_stub_rejected ==
          result.handler_stub_signature_sites);
    CHECK(result.func_infos_parsed + result.func_infos_rejected ==
          result.func_infos.size());
    CHECK(result.func_infos_parsed > 0);
    CHECK(result.try_blocks_total > 0);
    CHECK(result.handlers_total ==
          result.catch_all_handlers + result.typed_handlers);
    CHECK(result.seh4_total_frames ==
          result.seh4_prolog4_frames + result.seh4_inline_frames);
    CHECK(result.seh4_total_frames ==
          recognition.seh4_prologue_candidates +
              recognition.seh4_inline_candidates);

    for (const eh::EhFuncInfoRecord& record : result.func_infos) {
        CHECK(record.handler_stubs.size() >= 1);
        if (!record.parsed) {
            CHECK(record.rejection != eh::EhMetadataRejection::None);
            CHECK(!record.reason.empty());
            continue;
        }
        CHECK(record.magic_number == kFuncInfoMagic);
        CHECK(record.bbt_flags == 0);
        CHECK(record.n_ip_map_entries == 0);
        CHECK(record.ip_to_state_map_ea == 0);
        CHECK(record.es_type_list_ea == 0);
        CHECK(record.eh_flags == 0 || record.eh_flags == 1);
        CHECK(record.reason.empty());
        for (const eh::EhHandlerStubLink& link : record.handler_stubs) {
            if (link.has_transfer_target) {
                CHECK(ea_executable(image, link.transfer_target_ea));
            }
        }
    }
    for (const eh::EhUnwindMapEntry& entry : result.unwind_entries) {
        if (entry.action_ea != 0) {
            CHECK(entry.action_executable);
            CHECK(ea_executable(image, entry.action_ea));
        }
        CHECK(entry.to_state == -1 || entry.to_state >= 0);
    }
    for (const eh::EhTryBlockRecord& tb : result.try_blocks) {
        CHECK(tb.try_low <= tb.try_high);
        CHECK(tb.try_high < tb.catch_high);
        const eh::EhFuncInfoRecord* fi = find_fi(result, tb.funcinfo_ea);
        CHECK(fi != nullptr);
        if (fi != nullptr) {
            CHECK(tb.catch_high <= fi->max_state);
        }
    }
    for (const eh::EhHandlerRecord& handler : result.handlers) {
        CHECK(handler.handler_type_ea != 0);
        CHECK(handler.adjectives == 0 || handler.adjectives == 8 ||
              handler.adjectives == 9 || handler.adjectives == 0x40);
        CHECK(handler.catch_all == (handler.type_descriptor_ea == 0));
        if (handler.type_descriptor_ea != 0) {
            CHECK(ea_raw_backed(image, handler.type_descriptor_ea));
        }
        CHECK(ea_executable(image, handler.address_of_handler_ea));
    }
    for (const eh::EhOwnerCandidate& owner : result.owner_candidates) {
        CHECK(owner.registration_anchor_ea != 0);
        if (owner.resolved) {
            CHECK(owner.funcinfo_ea != 0);
            CHECK(owner.handler_stub_ea != 0);
            CHECK(ea_executable(image, owner.registered_handler_ea));
        } else {
            CHECK(!owner.reason.empty());
        }
    }

    // Sample read-outs.
    std::size_t printed = 0;
    for (const eh::EhFuncInfoRecord& record : result.func_infos) {
        if (printed >= 3) {
            break;
        }
        print_fi(record);
        ++printed;
    }
    std::size_t printed_try = 0;
    for (const eh::EhTryBlockRecord& tb : result.try_blocks) {
        if (printed_try >= 3) {
            break;
        }
        std::printf(
            "    try fi=0x%08X index=%u low=%u high=%u catchHigh=%u "
            "nCatches=%u handlers=0x%08X\n",
            tb.funcinfo_ea, tb.index, tb.try_low, tb.try_high, tb.catch_high,
            tb.n_catches, tb.handler_array_ea);
        ++printed_try;
    }
    std::size_t printed_handler = 0;
    for (const eh::EhHandlerRecord& handler : result.handlers) {
        if (printed_handler >= 4) {
            break;
        }
        std::printf(
            "    handler fi=0x%08X tb=%u idx=%u ht=0x%08X adjectives=0x%X "
            "pType=0x%08X disp=%d addr=0x%08X catch_all=%d\n",
            handler.funcinfo_ea, handler.try_block_index,
            handler.handler_index, handler.handler_type_ea,
            handler.adjectives, handler.type_descriptor_ea,
            handler.disp_catch_obj, handler.address_of_handler_ea,
            handler.catch_all ? 1 : 0);
        ++printed_handler;
    }
    std::size_t printed_unwind = 0;
    for (const eh::EhUnwindMapEntry& entry : result.unwind_entries) {
        if (entry.action_ea == 0) {
            continue;
        }
        if (printed_unwind >= 3) {
            break;
        }
        std::printf(
            "    action fi=0x%08X index=%u toState=%d action=0x%08X\n",
            entry.funcinfo_ea, entry.index, entry.to_state, entry.action_ea);
        ++printed_unwind;
    }
    std::size_t printed_owner = 0;
    for (const eh::EhOwnerCandidate& owner : result.owner_candidates) {
        if (printed_owner >= 3) {
            break;
        }
        std::printf(
            "    owner anchor=0x%08X kind=%s handler=0x%08X stub=0x%08X "
            "fi=0x%08X resolved=%d reason=%s\n",
            owner.registration_anchor_ea,
            eh::eh_pattern_kind_name(owner.registration_kind),
            owner.registered_handler_ea, owner.handler_stub_ea,
            owner.funcinfo_ea, owner.resolved ? 1 : 0, owner.reason.c_str());
        ++printed_owner;
    }
    std::size_t printed_seh4 = 0;
    for (const eh::EhSeh4FrameCandidate& frame : result.seh4_frames) {
        if (printed_seh4 >= 3) {
            break;
        }
        std::printf(
            "    seh4 anchor=0x%08X kind=%s scope=0x%08X handler=0x%08X\n",
            frame.anchor_ea, frame.inline_frame ? "inline" : "prolog4",
            frame.scope_table_ea, frame.handler_ea);
        ++printed_seh4;
    }
    for (const eh::EhFuncInfoRecord& record : result.func_infos) {
        if (!record.parsed) {
            std::printf("[eh-meta-unresolved] fi=0x%08X reason=%s detail=%s\n",
                        record.funcinfo_ea,
                        eh::eh_metadata_rejection_name(record.rejection),
                        record.reason.c_str());
        }
    }
    for (const eh::EhOwnerCandidate& owner : result.owner_candidates) {
        if (!owner.resolved) {
            std::printf(
                "[eh-meta-unresolved] owner anchor=0x%08X handler=0x%08X "
                "reason=%s\n",
                owner.registration_anchor_ea, owner.registered_handler_ea,
                owner.reason.c_str());
        }
    }

    const DesignReference ref;
    print_delta("handler_stubs", result.handler_stub_accepted,
                ref.handler_stubs);
    print_delta("func_infos", result.func_infos.size(), ref.func_infos);
    print_delta("try_functions", result.func_infos_with_try_blocks,
                ref.try_functions);
    print_delta("try_blocks", result.try_blocks_total, ref.try_blocks);
    print_delta("handlers", result.handlers_total, ref.handlers);
    print_delta("catch_all_handlers", result.catch_all_handlers,
                ref.catch_all);
    print_delta("typed_handlers", result.typed_handlers, ref.typed);
    print_delta("unwind_with_action", result.unwind_entries_with_action,
                ref.unwind_with_action);
    print_delta("distinct_actions", result.distinct_unwind_action_eas,
                ref.distinct_actions);
    print_delta("eh_flags_zero", result.eh_flags_zero_func_infos,
                ref.eh_flags_zero);
    print_delta("eh_flags_one", result.eh_flags_one_func_infos,
                ref.eh_flags_one);
    print_delta("shared_func_infos",
                result.shared_func_infos_multiple_owners,
                ref.shared_func_infos);
    print_delta("owners_on_shared", result.owners_on_shared_func_infos,
                ref.owners_on_shared);
    print_delta("owner_functions", result.owner_candidates_total,
                ref.owner_functions);
    print_delta("try_owner_functions",
                result.owner_candidates_on_try_func_infos,
                ref.try_owner_functions);
    print_delta("cleanup_only_functions",
                result.owner_candidates_on_cleanup_only_func_infos,
                ref.cleanup_only_functions);
    print_delta("max_owners_per_funcinfo",
                result.max_owners_per_funcinfo,
                ref.max_owners_per_funcinfo);
    print_delta("seh4_frames", result.seh4_total_frames, ref.seh4_frames);
    print_delta("seh4_prolog4", result.seh4_prolog4_frames,
                ref.seh4_prolog4);
    print_delta("seh4_inline", result.seh4_inline_frames, ref.seh4_inline);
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
        std::printf("[eh-meta] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_06_eh_metadata_probe: ok\n");
    return 0;
}
