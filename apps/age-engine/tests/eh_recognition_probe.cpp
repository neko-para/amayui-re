// Module 06 C++ EH + SEH4 recognition first-slice probe (E1/S0-1 precursor).
//
// The synthetic part builds a PE32 fixture in memory and asserts the
// recognition rules:
//  - handler stub = mov eax,<FuncInfo magic pointer>; jmp <executable target>
//    (direct target, direct-to-import-thunk, or indirect jmp through a named
//    01 import slot); a plain mov eax,imm;jmp is retained as uncertain or
//    rejected, never promoted to a stub;
//  - C++ EH standard prologue registration shape;
//  - __EH_prolog3-family helper-call shape (requires a helper body with an
//    fs:[0] read/write and a register handler push);
//  - SEH4 __SEH_prolog4-family helper-call shape and the inline push -2 shape;
//  - fs:[0] access inventory and fs:[0]-restore helper-call candidates;
//  - an interior byte pattern that is not an instruction boundary is not found.
//
// The optional real-AGE part reads the asset passed on the command line, runs
// the same API, prints counts/evidence/target groups and compares (read-out
// only, never input) against the design reference numbers. It does not load
// `.c`, `.lst`, AOT closure, known roots, names, EA tables, hashes, or pins.
// This probe does not produce an EhFunctionPlan/FunctionEntry/ABI/FunctionTable
// entry, Stage 0 disposition, lowering, or runtime.
//
// Usage: age_engine_06_eh_recognition_probe [<AGE.EXE-path>]

#include "eh/eh_recognition.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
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
constexpr u32 kFileSize = 0x1000;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextSize = 0x400;
constexpr u32 kRdataRawOffset = 0x800;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kRdataSize = 0x600;
constexpr u32 kImportDirRva = 0x2100;
constexpr u32 kImportDirSize = 0x40;
constexpr u32 kFuncInfoMagic = 0x19930522u;

constexpr u32 kHandlerTargetEa = kImageBase + 0x1000;
constexpr u32 kThunkHandlerTargetEa = kImageBase + 0x1010;
constexpr u32 kCppHelperEa = kImageBase + 0x1020;
constexpr u32 kSeh4HelperEa = kImageBase + 0x1050;
constexpr u32 kEpilogHelperEa = kImageBase + 0x1080;
constexpr u32 kNonHelperEa = kImageBase + 0x10A0;
constexpr u32 kFuncInfoEa = kImageBase + 0x2500;
constexpr u32 kNoMagicDataEa = kImageBase + 0x2520;
constexpr u32 kScopeTableEa = kImageBase + 0x2540;
constexpr u32 kSlotEa = kImageBase + 0x2300;

constexpr u32 kStub1Rva = 0x1100;
constexpr u32 kStub2Rva = 0x1120;
constexpr u32 kImportStubRva = 0x1140;
constexpr u32 kThunkStubRva = 0x1150;
constexpr u32 kNonStubRva = 0x1160;
constexpr u32 kUncertainStubRva = 0x1170;
constexpr u32 kBadJmpStubRva = 0x1180;
constexpr u32 kProlog3CallerRva = 0x11A0;
constexpr u32 kProlog3RejectedRva = 0x11C0;
constexpr u32 kSeh4CallerRva = 0x11E0;
constexpr u32 kInlineSeh4Rva = 0x1220;
constexpr u32 kStdPrologRva = 0x1260;
constexpr u32 kStdNoWriteRva = 0x12A0;
constexpr u32 kPushMinusOnePlainRva = 0x12C0;
constexpr u32 kEpilogCallRva = 0x12E0;
constexpr u32 kFsOtherRva = 0x1300;
constexpr u32 kInteriorPatternRva = 0x1320;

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

void set_directory(std::vector<u8>& bytes, u32 index, u32 rva, u32 size) {
    const std::size_t offset =
        kOptionalOffset + 96u + static_cast<std::size_t>(index) * 8u;
    put_u32(bytes, offset, rva);
    put_u32(bytes, offset + 4, size);
}

std::size_t text_offset(u32 rva) {
    return kTextRawOffset + static_cast<std::size_t>(rva - kTextRva);
}

std::size_t rdata_offset(u32 rva) {
    return kRdataRawOffset + static_cast<std::size_t>(rva - kRdataRva);
}

void put_text(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& code) {
    const std::size_t offset = text_offset(rva);
    std::copy(code.begin(), code.end(), bytes.begin() + offset);
}

void put_rdata(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& data) {
    const std::size_t offset = rdata_offset(rva);
    std::copy(data.begin(), data.end(), bytes.begin() + offset);
}

void put_cstr_rdata(std::vector<u8>& bytes, u32 rva, const char* text) {
    const std::size_t offset = rdata_offset(rva);
    const std::size_t length = std::strlen(text);
    std::copy(text, text + length + 1, bytes.begin() + offset);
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
    set_directory(bytes, 1, kImportDirRva, kImportDirSize);

    put_section_header(bytes, 0, ".text", kTextSize, kTextRva, kTextSize,
                       kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".rdata", kRdataSize, kRdataRva, kRdataSize,
                       kRdataRawOffset, 0x40000040);

    // Fill the code section with one-byte `int3` so every explicitly placed
    // code block starts on a linear-decode instruction boundary.
    std::fill(bytes.begin() + kTextRawOffset,
              bytes.begin() + kTextRawOffset + kTextSize, 0xCC);

    // Import descriptor at 0x2100: OriginalFirstThunk=0, FirstThunk=0x2300;
    // the thunk/name array points at one hint/name entry.
    put_u32(bytes, rdata_offset(0x2100) + 0, 0);
    put_u32(bytes, rdata_offset(0x2100) + 4, 0);
    put_u32(bytes, rdata_offset(0x2100) + 8, 0);
    put_u32(bytes, rdata_offset(0x2100) + 12, 0x2200);
    put_u32(bytes, rdata_offset(0x2100) + 16, 0x2300);
    put_cstr_rdata(bytes, 0x2200, "MSVCRT.dll");
    put_u32(bytes, rdata_offset(0x2300), 0x2400);
    put_u32(bytes, rdata_offset(0x2304), 0);
    put_u16(bytes, rdata_offset(0x2400), 0);
    put_cstr_rdata(bytes, 0x2402, "___CxxFrameHandler3");

    // Data targets.
    put_u32(bytes, rdata_offset(0x2500), kFuncInfoMagic);
    put_u32(bytes, rdata_offset(0x2520), 0);
    put_rdata(bytes, 0x2540, {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08});

    // Handler target (ret), a one-instruction import thunk target, and helper
    // bodies.
    put_text(bytes, 0x1000, {0xC3});
    put_text(bytes, 0x1010,
             {0xFF, 0x25, static_cast<u8>(kSlotEa & 0xffu),
              static_cast<u8>((kSlotEa >> 8) & 0xffu),
              static_cast<u8>((kSlotEa >> 16) & 0xffu),
              static_cast<u8>((kSlotEa >> 24) & 0xffu)});
    put_text(bytes, 0x1020, {0x50, 0x64, 0xFF, 0x35, 0x00, 0x00, 0x00, 0x00,
                             0x8D, 0x44, 0x24, 0x0C, 0x83, 0xEC, 0x04, 0x64,
                             0xA3, 0x00, 0x00, 0x00, 0x00, 0xC3});
    put_text(bytes, 0x1050, {0x68, 0x00, 0x10, 0x40, 0x00, 0x64, 0xFF, 0x35,
                             0x00, 0x00, 0x00, 0x00, 0x8D, 0x44, 0x24, 0x0C,
                             0x64, 0xA3, 0x00, 0x00, 0x00, 0x00, 0xC3});
    put_text(bytes, 0x1080, {0x8B, 0x4D, 0xF0, 0x64, 0x89, 0x0D, 0x00, 0x00,
                             0x00, 0x00, 0xC3});
    put_text(bytes, 0x10A0, {0xC3});

    auto emit_mov_jmp = [&](u32 rva, u32 imm, u32 target) {
        put_text(bytes, rva, {0xB8, static_cast<u8>(imm & 0xffu),
                              static_cast<u8>((imm >> 8) & 0xffu),
                              static_cast<u8>((imm >> 16) & 0xffu),
                              static_cast<u8>((imm >> 24) & 0xffu),
                              0xE9, 0x00, 0x00, 0x00, 0x00});
        const u32 rel = target - (kImageBase + rva + 10u);
        put_u32(bytes, text_offset(rva) + 6, rel);
    };

    emit_mov_jmp(kStub1Rva, kFuncInfoEa, kHandlerTargetEa);
    emit_mov_jmp(kStub2Rva, kFuncInfoEa, kHandlerTargetEa);
    // Indirect jmp through the named import slot: B8 imm32; FF 25 slot_ea.
    put_text(bytes, kImportStubRva,
             {0xB8, static_cast<u8>(kFuncInfoEa & 0xffu),
              static_cast<u8>((kFuncInfoEa >> 8) & 0xffu),
              static_cast<u8>((kFuncInfoEa >> 16) & 0xffu),
              static_cast<u8>((kFuncInfoEa >> 24) & 0xffu), 0xFF, 0x25,
              static_cast<u8>(kSlotEa & 0xffu),
              static_cast<u8>((kSlotEa >> 8) & 0xffu),
              static_cast<u8>((kSlotEa >> 16) & 0xffu),
              static_cast<u8>((kSlotEa >> 24) & 0xffu)});
    emit_mov_jmp(kThunkStubRva, kFuncInfoEa, kThunkHandlerTargetEa);
    emit_mov_jmp(kNonStubRva, 1, kHandlerTargetEa);
    emit_mov_jmp(kUncertainStubRva, kNoMagicDataEa, kHandlerTargetEa);
    emit_mov_jmp(kBadJmpStubRva, kFuncInfoEa, kScopeTableEa);

    // prolog3-family caller (push 8; mov eax,handler; call cpp helper) and a
    // same-shape call to a non-helper (rejected).
    auto emit_prolog3 = [&](u32 rva, u32 helper_ea) {
        put_text(bytes, rva, {0x6A, 0x08, 0xB8,
                              static_cast<u8>(kHandlerTargetEa & 0xffu),
                              static_cast<u8>((kHandlerTargetEa >> 8) & 0xffu),
                              static_cast<u8>((kHandlerTargetEa >> 16) & 0xffu),
                              static_cast<u8>((kHandlerTargetEa >> 24) & 0xffu),
                              0xE8, 0x00, 0x00, 0x00, 0x00});
        const u32 rel = helper_ea - (kImageBase + rva + 12u);
        put_u32(bytes, text_offset(rva) + 8, rel);
    };
    emit_prolog3(kProlog3CallerRva, kCppHelperEa);
    emit_prolog3(kProlog3RejectedRva, kNonHelperEa);

    // SEH4 prolog4-family caller (push frame; push scope; call helper).
    put_text(bytes, kSeh4CallerRva,
             {0x6A, 0x14, 0x68, static_cast<u8>(kScopeTableEa & 0xffu),
              static_cast<u8>((kScopeTableEa >> 8) & 0xffu),
              static_cast<u8>((kScopeTableEa >> 16) & 0xffu),
              static_cast<u8>((kScopeTableEa >> 24) & 0xffu), 0xE8, 0x00,
              0x00, 0x00, 0x00});
    put_u32(bytes, text_offset(kSeh4CallerRva) + 8,
            kSeh4HelperEa - (kImageBase + kSeh4CallerRva + 12u));

    // Inline SEH4: push -2; push scope; push handler; mov eax,fs:[0];
    // push eax; mov fs:[0],eax; ret.
    put_text(bytes, kInlineSeh4Rva,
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

    // Standard C++ EH prologue with handler = stub1.
    put_text(bytes, kStdPrologRva,
             {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68,
              static_cast<u8>((kImageBase + kStub1Rva) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 8) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 16) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 24) & 0xffu),
              0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x50, 0x8D, 0x45, 0xF4,
              0x64, 0xA3, 0x00, 0x00, 0x00, 0x00, 0xC3});

    // Same shape without an fs:[0] write (uncertain).
    put_text(bytes, kStdNoWriteRva,
             {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68,
              static_cast<u8>((kImageBase + kStub1Rva) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 8) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 16) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 24) & 0xffu),
              0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x50, 0xC3});

    // push -1; push <imm>; no fs:[0] read: not a prologue shape at all.
    put_text(bytes, kPushMinusOnePlainRva,
             {0x6A, 0xFF, 0x68,
              static_cast<u8>((kImageBase + kStub1Rva) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 8) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 16) & 0xffu),
              static_cast<u8>(((kImageBase + kStub1Rva) >> 24) & 0xffu), 0xB8,
              0x01, 0x00, 0x00, 0x00, 0xC3});

    // Call to an fs:[0]-restore helper.
    put_text(bytes, kEpilogCallRva, {0xE8, 0x00, 0x00, 0x00, 0x00});
    put_u32(bytes, text_offset(kEpilogCallRva) + 1,
            kEpilogHelperEa - (kImageBase + kEpilogCallRva + 5u));

    // fs:[0] read with no registration shape.
    put_text(bytes, kFsOtherRva, {0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0xC3});

    // Interior bytes that look like `B8 .. .. .. .. E9 .. .. .. ..` but are
    // not instruction boundaries: 8B 05 B8 00 00 00 is `mov eax,[0xB8]` and
    // B8 E9 00 00 00 is an instruction at its end. A byte-scanning
    // implementation would invent a mov-eax/jmp site at 0x401322.
    put_text(bytes, kInteriorPatternRva,
             {0x8B, 0x05, 0xB8, 0x00, 0x00, 0x00, 0xB8, 0xE9, 0x00, 0x00,
              0x00, 0xC3});

    return bytes;
}

const eh::EhCandidate* find_candidate(const eh::EhRecognitionManifest& result,
                                      guest_ea ea) {
    for (const eh::EhCandidate& candidate : result.candidates) {
        if (candidate.ea == ea) {
            return &candidate;
        }
    }
    return nullptr;
}

bool has_evidence_role(const eh::EhCandidate& candidate,
                       const std::string& role) {
    for (const eh::EhInstructionEvidence& ev : candidate.evidence) {
        if (ev.role == role) {
            return true;
        }
    }
    return false;
}

std::size_t count_kind_status(const eh::EhRecognitionManifest& result,
                              eh::EhPatternKind kind,
                              eh::EhCandidateStatus status) {
    std::size_t count = 0;
    for (const eh::EhCandidate& candidate : result.candidates) {
        if (candidate.kind == kind && candidate.status == status) {
            ++count;
        }
    }
    return count;
}

bool read_image_u32(const loader::PeImage& image, guest_ea ea, u32* value) {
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
    std::memcpy(value, image.bytes.data() + offset, 4);
    return true;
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
    CHECK(image.imports.size() == 1);
    if (image.imports.size() == 1) {
        CHECK(image.imports[0].slot_ea == kSlotEa);
        CHECK(image.imports[0].key.name == "___CxxFrameHandler3");
    }

    eh::EhRecognitionManifest result;
    error = "stale";
    CHECK(eh::recognize_eh_patterns(image, &result, &error));
    CHECK(error.empty());

    // Handler stubs.
    CHECK(result.handler_stub_signature_sites == 7);
    CHECK(result.handler_stub_candidates == 4);
    CHECK(result.handler_stub_uncertain == 1);
    CHECK(result.handler_stub_rejected == 2);
    CHECK(result.handler_stub_target_counts.size() == 2);
    CHECK(result.handler_stub_target_counts[kHandlerTargetEa] == 2);
    CHECK(result.handler_stub_target_counts[kThunkHandlerTargetEa] == 1);

    const eh::EhCandidate* stub1 =
        find_candidate(result, kImageBase + kStub1Rva);
    CHECK(stub1 != nullptr);
    if (stub1 != nullptr) {
        CHECK(stub1->kind == eh::EhPatternKind::HandlerStub);
        CHECK(stub1->status == eh::EhCandidateStatus::PatternCandidate);
        CHECK(stub1->has_funcinfo_ea);
        CHECK(stub1->funcinfo_ea == kFuncInfoEa);
        CHECK(stub1->has_transfer_target);
        CHECK(stub1->transfer_target_ea == kHandlerTargetEa);
        CHECK(stub1->target_reference_count == 2);
        CHECK(has_evidence_role(*stub1, "handler_stub_mov_eax_imm32"));
        CHECK(has_evidence_role(*stub1, "handler_stub_jmp"));
        CHECK(stub1->evidence.size() >= 2);
    }
    const eh::EhCandidate* import_stub =
        find_candidate(result, kImageBase + kImportStubRva);
    CHECK(import_stub != nullptr);
    if (import_stub != nullptr) {
        CHECK(import_stub->status == eh::EhCandidateStatus::PatternCandidate);
        CHECK(import_stub->resolved_via_import);
        CHECK(import_stub->has_import_slot);
        CHECK(import_stub->import_slot_ea == kSlotEa);
        CHECK(import_stub->import_symbol == "___CxxFrameHandler3");
        CHECK(import_stub->import_dll == "MSVCRT.dll");
        CHECK(!import_stub->has_transfer_target);
    }
    const eh::EhCandidate* thunk_stub =
        find_candidate(result, kImageBase + kThunkStubRva);
    CHECK(thunk_stub != nullptr);
    if (thunk_stub != nullptr) {
        CHECK(thunk_stub->status == eh::EhCandidateStatus::PatternCandidate);
        CHECK(thunk_stub->has_transfer_target);
        CHECK(thunk_stub->transfer_target_ea == kThunkHandlerTargetEa);
        CHECK(thunk_stub->resolved_via_import);
        CHECK(thunk_stub->has_import_slot);
        CHECK(thunk_stub->import_slot_ea == kSlotEa);
        CHECK(thunk_stub->import_symbol == "___CxxFrameHandler3");
    }
    const eh::EhCandidate* non_stub =
        find_candidate(result, kImageBase + kNonStubRva);
    CHECK(non_stub != nullptr);
    if (non_stub != nullptr) {
        CHECK(non_stub->status == eh::EhCandidateStatus::Rejected);
        CHECK(non_stub->rejection ==
              eh::EhRejectionReason::FuncInfoOutsideImage);
    }
    const eh::EhCandidate* uncertain_stub =
        find_candidate(result, kImageBase + kUncertainStubRva);
    CHECK(uncertain_stub != nullptr);
    if (uncertain_stub != nullptr) {
        CHECK(uncertain_stub->status == eh::EhCandidateStatus::Uncertain);
        CHECK(uncertain_stub->rejection ==
              eh::EhRejectionReason::FuncInfoMagicMissing);
    }
    const eh::EhCandidate* bad_jmp =
        find_candidate(result, kImageBase + kBadJmpStubRva);
    CHECK(bad_jmp != nullptr);
    if (bad_jmp != nullptr) {
        CHECK(bad_jmp->status == eh::EhCandidateStatus::Rejected);
        CHECK(bad_jmp->rejection ==
              eh::EhRejectionReason::JmpTargetNotExecutable);
    }

    // C++ EH standard prologue and the missing-write negative.
    const eh::EhCandidate* std_prolog =
        find_candidate(result, kImageBase + kStdPrologRva + 3);
    CHECK(std_prolog != nullptr);
    if (std_prolog != nullptr) {
        CHECK(std_prolog->kind ==
              eh::EhPatternKind::CppEhStandardPrologue);
        CHECK(std_prolog->status == eh::EhCandidateStatus::PatternCandidate);
        CHECK(std_prolog->has_handler_ea);
        CHECK(std_prolog->handler_ea == kImageBase + kStub1Rva);
        CHECK(has_evidence_role(*std_prolog, "push_minus_one"));
        CHECK(has_evidence_role(*std_prolog, "push_handler"));
        CHECK(has_evidence_role(*std_prolog, "fs0_read"));
        CHECK(has_evidence_role(*std_prolog, "fs0_write"));
    }
    const eh::EhCandidate* std_no_write =
        find_candidate(result, kImageBase + kStdNoWriteRva + 3);
    CHECK(std_no_write != nullptr);
    if (std_no_write != nullptr) {
        CHECK(std_no_write->status == eh::EhCandidateStatus::Uncertain);
        CHECK(std_no_write->rejection ==
              eh::EhRejectionReason::MissingFs0Write);
    }
    CHECK(find_candidate(result, kImageBase + kPushMinusOnePlainRva) ==
          nullptr);

    // prolog3-family helper call.
    const eh::EhCandidate* prolog3 =
        find_candidate(result, kImageBase + kProlog3CallerRva);
    CHECK(prolog3 != nullptr);
    if (prolog3 != nullptr) {
        CHECK(prolog3->kind == eh::EhPatternKind::CppEhPrologueHelperCall);
        CHECK(prolog3->status == eh::EhCandidateStatus::PatternCandidate);
        CHECK(prolog3->has_transfer_target);
        CHECK(prolog3->transfer_target_ea == kCppHelperEa);
        CHECK(prolog3->has_handler_ea);
        CHECK(prolog3->handler_ea == kHandlerTargetEa);
        CHECK(has_evidence_role(*prolog3, "prologue_frame_size_push"));
        CHECK(has_evidence_role(*prolog3, "handler_address_mov_eax"));
        CHECK(has_evidence_role(*prolog3, "prologue_helper_call"));
        CHECK(has_evidence_role(*prolog3, "helper_fs0_read"));
        CHECK(has_evidence_role(*prolog3, "helper_fs0_write"));
    }
    const eh::EhCandidate* prolog3_rejected =
        find_candidate(result, kImageBase + kProlog3RejectedRva);
    CHECK(prolog3_rejected != nullptr);
    if (prolog3_rejected != nullptr) {
        CHECK(prolog3_rejected->status == eh::EhCandidateStatus::Rejected);
        CHECK(prolog3_rejected->rejection ==
              eh::EhRejectionReason::HelperBodyNotFsPrologue);
    }
    CHECK(result.prolog3_shape_sites == 2);
    CHECK(result.prolog3_helper_calls == 1);
    CHECK(result.prolog3_rejected == 1);

    // SEH4 prolog4-family helper call.
    const eh::EhCandidate* seh4 =
        find_candidate(result, kImageBase + kSeh4CallerRva);
    CHECK(seh4 != nullptr);
    if (seh4 != nullptr) {
        CHECK(seh4->kind == eh::EhPatternKind::Seh4PrologueHelperCall);
        CHECK(seh4->status == eh::EhCandidateStatus::PatternCandidate);
        CHECK(seh4->has_transfer_target);
        CHECK(seh4->transfer_target_ea == kSeh4HelperEa);
        CHECK(seh4->has_scope_table_ea);
        CHECK(seh4->scope_table_ea == kScopeTableEa);
        CHECK(seh4->has_handler_ea);
        CHECK(seh4->handler_ea == kHandlerTargetEa);
    }
    CHECK(result.seh4_prologue_shape_sites == 1);
    CHECK(result.seh4_prologue_candidates == 1);
    CHECK(result.seh4_prologue_rejected == 0);

    // Inline SEH4.
    const eh::EhCandidate* inline_seh4 =
        find_candidate(result, kImageBase + kInlineSeh4Rva);
    CHECK(inline_seh4 != nullptr);
    if (inline_seh4 != nullptr) {
        CHECK(inline_seh4->kind == eh::EhPatternKind::Seh4InlinePrologue);
        CHECK(inline_seh4->status ==
              eh::EhCandidateStatus::PatternCandidate);
        CHECK(inline_seh4->scope_table_ea == kScopeTableEa);
        CHECK(inline_seh4->handler_ea == kHandlerTargetEa);
        CHECK(has_evidence_role(*inline_seh4, "fs0_read"));
        CHECK(has_evidence_role(*inline_seh4, "fs0_write"));
    }
    CHECK(result.seh4_inline_candidates == 1);

    // fs:[0] restore helper call (family unresolved).
    const eh::EhCandidate* epilog =
        find_candidate(result, kImageBase + kEpilogCallRva);
    CHECK(epilog != nullptr);
    if (epilog != nullptr) {
        CHECK(epilog->kind == eh::EhPatternKind::EpilogueHelperCall);
        CHECK(epilog->status == eh::EhCandidateStatus::Uncertain);
        CHECK(epilog->has_transfer_target);
        CHECK(epilog->transfer_target_ea == kEpilogHelperEa);
    }
    CHECK(result.epilogue_helper_calls == 1);

    // fs:[0] inventory and consumption.
    CHECK(result.fs0_reads == 6);
    CHECK(result.fs0_writes == 5);
    CHECK(result.fs0_other == 0);
    std::size_t consumed = 0;
    for (const eh::EhFs0Access& access : result.fs0_accesses) {
        if (access.consumed) {
            ++consumed;
            CHECK(access.consumed_by_ea ==
                      kImageBase + kStdPrologRva + 3 ||
                  access.consumed_by_ea ==
                      kImageBase + kStdNoWriteRva + 3 ||
                  access.consumed_by_ea == kImageBase + kInlineSeh4Rva);
        }
    }
    CHECK(consumed == 5);

    // Helper facts.
    CHECK(result.direct_call_targets_analyzed == 4);
    CHECK(result.fs_body_call_targets == 3);
    CHECK(result.fs_prologue_helpers == 2);
    CHECK(result.fs_epilogue_helpers == 1);
    CHECK(result.fs_helpers.size() == 3);
    bool saw_cpp_helper = false;
    bool saw_seh4_helper = false;
    bool saw_epilog_helper = false;
    for (const eh::EhHelperFact& helper : result.fs_helpers) {
        if (helper.ea == kCppHelperEa) {
            saw_cpp_helper = true;
            CHECK(helper.returns);
            CHECK(helper.has_fs0_read);
            CHECK(helper.has_fs0_write);
            CHECK(helper.starts_with_push_reg32);
            CHECK(helper.starts_with_push_eax);
            CHECK(!helper.starts_with_push_imm32);
        } else if (helper.ea == kSeh4HelperEa) {
            saw_seh4_helper = true;
            CHECK(helper.returns);
            CHECK(helper.has_fs0_read);
            CHECK(helper.has_fs0_write);
            CHECK(helper.starts_with_push_imm32);
            CHECK(helper.first_push_imm32 == kHandlerTargetEa);
        } else if (helper.ea == kEpilogHelperEa) {
            saw_epilog_helper = true;
            CHECK(helper.returns);
            CHECK(!helper.has_fs0_read);
            CHECK(helper.has_fs0_write);
        }
    }
    CHECK(saw_cpp_helper && saw_seh4_helper && saw_epilog_helper);

    // Imports.
    CHECK(result.import_slots_scanned == 1);
    CHECK(result.handler_import_symbol_present);
    CHECK(result.handler_import_dll == "MSVCRT.dll");
    CHECK(result.handler_import_symbol == "___CxxFrameHandler3");
    CHECK(result.eh_imports.size() == 1);

    // Interior bytes are not an instruction boundary and must not create a
    // handler-stub candidate.
    CHECK(find_candidate(result, kImageBase + kInteriorPatternRva + 2) ==
          nullptr);

    // Candidates are unique and ascending by EA.
    std::set<guest_ea> seen;
    guest_ea previous = 0;
    bool first = true;
    for (const eh::EhCandidate& candidate : result.candidates) {
        CHECK(seen.insert(candidate.ea).second);
        if (!first) {
            CHECK(previous < candidate.ea);
        }
        previous = candidate.ea;
        first = false;
        CHECK(!candidate.evidence.empty());
    }
    CHECK(result.candidates.size() == 14);

    // Error path: null output.
    std::string err;
    CHECK(!eh::recognize_eh_patterns(image, nullptr, &err));
    CHECK(!err.empty());

    std::printf(
        "[eh-synthetic] candidates=%zu handler=%zu/%zu/%zu prolog3=%zu "
        "seh4=%zu inline=%zu epilog=%zu fs=%zu/%zu helpers=%zu imports=%zu\n",
        result.candidates.size(), result.handler_stub_candidates,
        result.handler_stub_uncertain, result.handler_stub_rejected,
        result.prolog3_helper_calls, result.seh4_prologue_candidates,
        result.seh4_inline_candidates, result.epilogue_helper_calls,
        result.fs0_reads, result.fs0_writes, result.fs_helpers.size(),
        result.eh_imports.size());
}

void print_candidate(const eh::EhCandidate& candidate) {
    std::printf("  ea=0x%08X kind=%s status=%s", candidate.ea,
                eh::eh_pattern_kind_name(candidate.kind),
                eh::eh_candidate_status_name(candidate.status));
    if (candidate.has_funcinfo_ea) {
        std::printf(" funcinfo=0x%08X", candidate.funcinfo_ea);
    }
    if (candidate.has_handler_ea) {
        std::printf(" handler=0x%08X", candidate.handler_ea);
    }
    if (candidate.has_scope_table_ea) {
        std::printf(" scope=0x%08X", candidate.scope_table_ea);
    }
    if (candidate.has_transfer_target) {
        std::printf(" target=0x%08X", candidate.transfer_target_ea);
    }
    if (candidate.has_import_slot) {
        std::printf(" import=%s!%s slot=0x%08X",
                    candidate.import_dll.c_str(),
                    candidate.import_symbol.c_str(), candidate.import_slot_ea);
    }
    if (candidate.status != eh::EhCandidateStatus::PatternCandidate &&
        candidate.rejection != eh::EhRejectionReason::None) {
        std::printf(" reason=%s",
                    eh::eh_rejection_reason_name(candidate.rejection));
    }
    if (candidate.target_reference_count > 0) {
        std::printf(" refs=%zu", candidate.target_reference_count);
    }
    std::printf("\n");
}

// Design 06 §1.3/§2.2 reference numbers. These are read-only comparison
// values for the real-AGE printout; they are never passed to recognition and
// are not assertions.
struct DesignReference {
    std::size_t handler_stubs = 544;
    std::size_t standard_prologues = 707;
    std::size_t prolog3_calls = 110;
    std::size_t seh4_prolog4 = 38;
    std::size_t seh4_inline = 1;
    std::size_t seh4_frames = 39;
    std::size_t epilog3_calls = 107;
    std::size_t seh4_epilog4_calls = 36;
    std::size_t try_functions = 75;
};

void print_delta(const char* name, std::size_t actual,
                 std::size_t reference, bool recognized) {
    if (!recognized) {
        std::printf(
            "[eh-ref] %-22s design=%zu actual=not-recognized (metadata parser "
            "missing)\n",
            name, reference);
        return;
    }
    const long delta = static_cast<long>(actual) - static_cast<long>(reference);
    std::printf("[eh-ref] %-22s design=%zu actual=%zu delta=%+ld\n", name,
                reference, actual, delta);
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

    eh::EhRecognitionManifest result;
    if (!eh::recognize_eh_patterns(image, &result, &error)) {
        std::fprintf(stderr, "FAIL: recognition failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }

    std::printf(
        "[eh-real] image_base=0x%08X entry_rva=0x%08X size_of_image=0x%X "
        "sections=%zu exec_scanned=%zu insns=%zu decode_failures=%zu "
        "resync=%zu\n",
        image.image_base, image.entry_rva, image.size_of_image,
        image.sections.size(), result.executable_sections_scanned,
        result.instructions_decoded, result.decode_failures,
        result.resync_bytes);
    std::printf(
        "[eh-real] candidates=%zu handler=%zu/%zu/%zu signature_sites=%zu "
        "std_prolog=%zu/%zu/%zu prolog3=%zu/%zu shapes=%zu "
        "seh4_prolog=%zu/%zu shapes=%zu inline=%zu epilog_helper=%zu\n",
        result.candidates.size(), result.handler_stub_candidates,
        result.handler_stub_uncertain, result.handler_stub_rejected,
        result.handler_stub_signature_sites,
        result.standard_prologue_candidates,
        result.standard_prologue_uncertain,
        result.standard_prologue_rejected, result.prolog3_helper_calls,
        result.prolog3_rejected, result.prolog3_shape_sites,
        result.seh4_prologue_candidates, result.seh4_prologue_rejected,
        result.seh4_prologue_shape_sites, result.seh4_inline_candidates,
        result.epilogue_helper_calls);
    std::printf(
        "[eh-real] fs0 read/write/other=%zu/%zu/%zu helpers prologue=%zu "
        "epilogue=%zu analyzed=%zu import_slots=%zu eh_imports=%zu "
        "handler_import=%s\n",
        result.fs0_reads, result.fs0_writes, result.fs0_other,
        result.fs_prologue_helpers, result.fs_epilogue_helpers,
        result.direct_call_targets_analyzed, result.import_slots_scanned,
        result.eh_imports.size(),
        result.handler_import_symbol_present ? "present" : "absent");

    // Mechanically check every accepted handler-stub candidate.
    std::size_t accepted_stubs = 0;
    std::size_t direct_accepted_stubs = 0;
    for (const eh::EhCandidate& candidate : result.candidates) {
        if (candidate.kind != eh::EhPatternKind::HandlerStub) {
            continue;
        }
        if (candidate.status != eh::EhCandidateStatus::PatternCandidate) {
            continue;
        }
        ++accepted_stubs;
        CHECK(candidate.has_funcinfo_ea);
        u32 magic = 0;
        CHECK(read_image_u32(image, candidate.funcinfo_ea, &magic));
        CHECK(magic == kFuncInfoMagic);
        CHECK(has_evidence_role(candidate, "handler_stub_mov_eax_imm32"));
        CHECK(has_evidence_role(candidate, "handler_stub_jmp"));
        if (candidate.has_transfer_target) {
            ++direct_accepted_stubs;
            CHECK(ea_executable(image, candidate.transfer_target_ea));
            CHECK(candidate.target_reference_count >= 1);
        } else {
            CHECK(candidate.resolved_via_import);
        }
    }
    CHECK(accepted_stubs > 0);
    CHECK(direct_accepted_stubs > 0);
    // Not every mov eax,imm;jmp is accepted.
    CHECK(result.handler_stub_rejected > 0);
    CHECK(accepted_stubs < result.handler_stub_signature_sites);

    // Mechanically check standard prologue evidence.
    for (const eh::EhCandidate& candidate : result.candidates) {
        if (candidate.kind != eh::EhPatternKind::CppEhStandardPrologue ||
            candidate.status != eh::EhCandidateStatus::PatternCandidate) {
            continue;
        }
        CHECK(candidate.has_handler_ea);
        CHECK(ea_executable(image, candidate.handler_ea));
        CHECK(has_evidence_role(candidate, "push_minus_one"));
        CHECK(has_evidence_role(candidate, "push_handler"));
        CHECK(has_evidence_role(candidate, "fs0_read"));
        CHECK(has_evidence_role(candidate, "fs0_write"));
    }

    // Counts by kind/status and target groups.
    for (eh::EhPatternKind kind :
         {eh::EhPatternKind::HandlerStub,
          eh::EhPatternKind::CppEhStandardPrologue,
          eh::EhPatternKind::CppEhPrologueHelperCall,
          eh::EhPatternKind::Seh4PrologueHelperCall,
          eh::EhPatternKind::Seh4InlinePrologue,
          eh::EhPatternKind::EpilogueHelperCall}) {
        std::size_t pc = 0, unc = 0, rej = 0;
        for (const eh::EhCandidate& candidate : result.candidates) {
            if (candidate.kind != kind) {
                continue;
            }
            if (candidate.status == eh::EhCandidateStatus::PatternCandidate) {
                ++pc;
            } else if (candidate.status == eh::EhCandidateStatus::Uncertain) {
                ++unc;
            } else {
                ++rej;
            }
        }
        std::printf("[eh-kind] %-28s candidates=%zu uncertain=%zu rejected=%zu\n",
                    eh::eh_pattern_kind_name(kind), pc, unc, rej);
    }
    for (const auto& [target, count] : result.handler_stub_target_counts) {
        std::printf("[eh-handler-target] ea=0x%08X accepted_stubs=%zu\n",
                    target, count);
    }
    for (const eh::EhHelperFact& helper : result.fs_helpers) {
        CHECK(helper.returns);
        if (helper.has_fs0_read) {
            CHECK(helper.has_fs0_write);
            CHECK(helper.starts_with_push_eax ||
                  (helper.starts_with_push_imm32 &&
                   ea_executable(image, helper.first_push_imm32)));
        } else {
            CHECK(helper.has_fs0_write);
        }
    }
    std::map<guest_ea, std::size_t> epilog_targets;
    for (const eh::EhCandidate& candidate : result.candidates) {
        if (candidate.kind == eh::EhPatternKind::EpilogueHelperCall &&
            candidate.has_transfer_target) {
            ++epilog_targets[candidate.transfer_target_ea];
        }
    }
    for (const auto& [target, count] : epilog_targets) {
        std::printf("[eh-epilog-target] ea=0x%08X calls=%zu\n", target,
                    count);
    }
    std::printf("[eh-import] ");
    if (result.eh_imports.empty()) {
        std::printf("none\n");
    } else {
        for (const eh::EhImportFact& fact : result.eh_imports) {
            std::printf("%s!%s@0x%08X%s ", fact.dll_name.c_str(),
                        fact.symbol.c_str(), fact.slot_ea,
                        fact.handler ? "(handler)" : "");
        }
        std::printf("\n");
    }
    std::printf("[eh-helper] ");
    for (const eh::EhHelperFact& helper : result.fs_helpers) {
        std::printf("0x%08X%s%s%s ", helper.ea,
                    helper.has_fs0_read ? "R" : "",
                    helper.has_fs0_write ? "W" : "",
                    helper.starts_with_push_imm32
                        ? "I"
                        : (helper.starts_with_push_reg32 ? "P" : ""));
    }
    std::printf("\n");

    // Sample evidence per kind (first three accepted candidates, plus all
    // rejected/uncertain handler stubs).
    std::map<eh::EhPatternKind, std::size_t> printed;
    for (const eh::EhCandidate& candidate : result.candidates) {
        const bool sample_kind =
            candidate.status == eh::EhCandidateStatus::PatternCandidate &&
            printed[candidate.kind] < 3;
        const bool rejected_handler_uncertain =
            candidate.kind == eh::EhPatternKind::HandlerStub &&
            candidate.status != eh::EhCandidateStatus::PatternCandidate;
        if (!sample_kind && !rejected_handler_uncertain) {
            continue;
        }
        if (sample_kind) {
            ++printed[candidate.kind];
        }
        print_candidate(candidate);
        for (const eh::EhInstructionEvidence& ev : candidate.evidence) {
            if (ev.role == "handler_stub_mov_eax_imm32" ||
                ev.role == "handler_stub_jmp" || ev.role == "fs0_read" ||
                ev.role == "fs0_write" || ev.role == "push_minus_one" ||
                ev.role == "push_handler" || ev.role == "handler_push" ||
                ev.role == "scope_table_push") {
                std::printf(
                    "    evidence ea=0x%08X role=%s mnemonic=%s len=%u "
                    "bytes=",
                    ev.ea, ev.role.c_str(), ev.mnemonic.c_str(), ev.length);
                for (u8 i = 0; i < ev.byte_count; ++i) {
                    std::printf("%02X", ev.bytes[i]);
                }
                if (ev.has_target) {
                    std::printf(" target=0x%08X", ev.target_ea);
                }
                if (ev.has_immediate) {
                    std::printf(" imm=0x%llX",
                                static_cast<unsigned long long>(ev.immediate));
                }
                std::printf("\n");
            }
        }
    }

    // Unknown/unrecognized read-out: reasons for uncertain/rejected
    // candidates and counts for shape sites that were not promoted.
    std::map<std::string, std::size_t> reason_counts;
    for (const eh::EhCandidate& candidate : result.candidates) {
        if (candidate.status == eh::EhCandidateStatus::PatternCandidate) {
            continue;
        }
        const std::string key =
            std::string(eh::eh_pattern_kind_name(candidate.kind)) + "/" +
            eh::eh_candidate_status_name(candidate.status) + "/" +
            eh::eh_rejection_reason_name(candidate.rejection);
        ++reason_counts[key];
    }
    for (const auto& [key, count] : reason_counts) {
        std::printf("[eh-unresolved] %s count=%zu\n", key.c_str(), count);
    }

    const DesignReference ref;
    print_delta("handler_stubs", result.handler_stub_candidates,
                ref.handler_stubs, true);
    print_delta("standard_prologues", result.standard_prologue_candidates,
                ref.standard_prologues, true);
    print_delta("prolog3_calls", result.prolog3_helper_calls,
                ref.prolog3_calls, true);
    print_delta("seh4_prolog4", result.seh4_prologue_candidates,
                ref.seh4_prolog4, true);
    print_delta("seh4_inline", result.seh4_inline_candidates,
                ref.seh4_inline, true);
    print_delta("seh4_frames", result.seh4_prologue_candidates +
                                   result.seh4_inline_candidates,
                ref.seh4_frames, true);
    print_delta("epilog_helper_total", result.epilogue_helper_calls,
                ref.epilog3_calls + ref.seh4_epilog4_calls, true);
    print_delta("try_functions", 0, ref.try_functions, false);

    // Determine whether an extra target group exists (list all groups above);
    // this is read-out only, not an assertion.
    if (epilog_targets.size() > 2) {
        std::printf(
            "[eh-limitation] more than two fs:[0]-restore helper targets; "
            "family split not attempted\n");
    }

    // Internal consistency checks.
    CHECK(result.handler_stub_candidates + result.handler_stub_uncertain +
              result.handler_stub_rejected ==
          result.handler_stub_signature_sites);
    std::set<guest_ea> seen;
    guest_ea previous = 0;
    bool first = true;
    for (const eh::EhCandidate& candidate : result.candidates) {
        CHECK(seen.insert(candidate.ea).second);
        if (!first) {
            CHECK(previous < candidate.ea);
        }
        previous = candidate.ea;
        first = false;
        CHECK(!candidate.evidence.empty());
    }
    CHECK(result.fs0_accesses.size() ==
          result.fs0_reads + result.fs0_writes + result.fs0_other);
    std::size_t fs_consumed = 0;
    for (const eh::EhFs0Access& access : result.fs0_accesses) {
        if (access.consumed) {
            ++fs_consumed;
        }
    }
    std::printf("[eh-real] fs0_consumed=%zu\n", fs_consumed);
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
        std::printf("[eh-real] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_06_eh_recognition_probe: ok\n");
    return 0;
}
