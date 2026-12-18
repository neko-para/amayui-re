// Module 02 discovery slice S2 probe: direct call/jmp target root candidates.
//
// The synthetic part builds a PE32 fixture in memory and asserts the S2 rules:
// decoded instruction boundaries (bytes inside an instruction are not scanned as
// opcodes), executable-target filtering, per-EA dedup with multiple evidence
// edges, direct call + near jmp + short jmp, jcc and indirect call/jmp exclusion.
// The optional real-AGE part reads the asset passed on the command line, runs the
// same discovery API, and prints the scan readings plus the comparison with the
// known probe-only roots. Known roots are verification inputs only; the
// discovery API never sees them and has no EA/name/byte special cases.
//
// This probe does NOT implement ABI inference, registration, FunctionTable,
// invokers, address-taken (S3), data-table (S4), API registration (S5), .lst
// (S6), non-proc (S7), or thunk/tail (S8) discovery. The real scan is linear per
// executable section, not a root-driven CFG walk; candidates are not final
// product function discovery.
//
// Usage: age_engine_02_direct_call_roots_probe [<AGE.EXE-path>] [--all-candidates]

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
using analysis::DirectBranchKind;
using analysis::DirectCallRootDiscovery;
using analysis::DirectBranchEvidence;
using analysis::FunctionRootCandidate;
using analysis::TargetRejection;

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
constexpr u32 kFileSize = 0x800;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kTextSize = 0x200;
constexpr u32 kRdataRawOffset = 0x600;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kRdataSize = 0x200;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kEntryRva = 0x1000;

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

void put_text(std::vector<u8>& bytes, u32 rva, const std::vector<u8>& code) {
    const std::size_t offset =
        kTextRawOffset + static_cast<std::size_t>(rva - kTextRva);
    std::copy(code.begin(), code.end(), bytes.begin() + offset);
}

void put_text_byte(std::vector<u8>& bytes, u32 rva, u8 value) {
    bytes[kTextRawOffset + static_cast<std::size_t>(rva - kTextRva)] = value;
}

// Minimal PE32 with .text (executable) and .rdata (non-executable), no exports.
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

    put_section_header(bytes, 0, ".text", kTextSize, kTextRva, kTextSize,
                       kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".rdata", kRdataSize, kRdataRva, kRdataSize,
                       kRdataRawOffset, 0x40000040);

    // 0x401000: call 0x401030 (E8 rel32)
    const u32 call_target = kImageBase + 0x1030;
    put_text(bytes, kTextRva,
             {0xE8, static_cast<u8>((call_target - (kImageBase + 0x1005)) & 0xffu),
              static_cast<u8>(((call_target - (kImageBase + 0x1005)) >> 8) & 0xffu),
              static_cast<u8>(((call_target - (kImageBase + 0x1005)) >> 16) & 0xffu),
              static_cast<u8>(((call_target - (kImageBase + 0x1005)) >> 24) & 0xffu)});
    // 0x401005: jmp near 0x401030 (E9 rel32)
    put_text(bytes, kTextRva + 5,
             {0xE9, static_cast<u8>((call_target - (kImageBase + 0x100A)) & 0xffu),
              static_cast<u8>(((call_target - (kImageBase + 0x100A)) >> 8) & 0xffu),
              static_cast<u8>(((call_target - (kImageBase + 0x100A)) >> 16) & 0xffu),
              static_cast<u8>(((call_target - (kImageBase + 0x100A)) >> 24) & 0xffu)});
    // 0x40100A: jmp short 0x401030 (EB rel8)
    put_text(bytes, kTextRva + 0x0A,
             {0xEB, static_cast<u8>((call_target - (kImageBase + 0x100C)) & 0xffu)});
    // 0x40100C: jcc short to 0x401034 (74 rel8); jcc must not be a root.
    put_text(bytes, kTextRva + 0x0C,
             {0x74, static_cast<u8>((kImageBase + 0x1034 - (kImageBase + 0x100E)) & 0xffu)});
    // 0x40100E: call eax (FF D0), indirect; must not be a root.
    put_text(bytes, kTextRva + 0x0E, {0xFF, 0xD0});
    // 0x401010: jmp eax (FF E0), indirect; must not be a root.
    put_text(bytes, kTextRva + 0x10, {0xFF, 0xE0});
    // 0x401012: call 0x402000 (E8 rel32) -> .rdata, must be rejected (not exec).
    const u32 rdata_call = kImageBase + 0x2000;
    put_text(bytes, kTextRva + 0x12,
             {0xE8, static_cast<u8>((rdata_call - (kImageBase + 0x1017)) & 0xffu),
              static_cast<u8>(((rdata_call - (kImageBase + 0x1017)) >> 8) & 0xffu),
              static_cast<u8>(((rdata_call - (kImageBase + 0x1017)) >> 16) & 0xffu),
              static_cast<u8>(((rdata_call - (kImageBase + 0x1017)) >> 24) & 0xffu)});
    // 0x401017: jmp near 0x402010 (E9 rel32) -> .rdata, rejected.
    const u32 rdata_jmp = kImageBase + 0x2010;
    put_text(bytes, kTextRva + 0x17,
             {0xE9, static_cast<u8>((rdata_jmp - (kImageBase + 0x101C)) & 0xffu),
              static_cast<u8>(((rdata_jmp - (kImageBase + 0x101C)) >> 8) & 0xffu),
              static_cast<u8>(((rdata_jmp - (kImageBase + 0x101C)) >> 16) & 0xffu),
              static_cast<u8>(((rdata_jmp - (kImageBase + 0x101C)) >> 24) & 0xffu)});
    // 0x40101C: mov eax, 0x000E00E8 -> B8 E8 0E 00 00. The interior E8 at
    // 0x40101D is not an instruction start; a boundary-ignoring scan would
    // decode it as call 0x401030 and add a fourth evidence edge.
    put_text(bytes, kTextRva + 0x1C, {0xB8, 0xE8, 0x0E, 0x00, 0x00});
    // 0x401035: FE FF is an invalid encoding. The one-byte resync lands on
    // 0x401036, where FF C3 decodes (inc ebx), then the direct call at
    // 0x401038 is still discovered. This covers decode_failures/resync_bytes.
    put_text(bytes, kTextRva + 0x35, {0xFE, 0xFF, 0xC3});
    const u32 resync_target = kImageBase + 0x1040;
    put_text(bytes, kTextRva + 0x38,
             {0xE8, static_cast<u8>((resync_target - (kImageBase + 0x103D)) & 0xffu),
              static_cast<u8>(((resync_target - (kImageBase + 0x103D)) >> 8) & 0xffu),
              static_cast<u8>(((resync_target - (kImageBase + 0x103D)) >> 16) & 0xffu),
              static_cast<u8>(((resync_target - (kImageBase + 0x103D)) >> 24) & 0xffu)});
    // Targets used by the valid branches.
    put_text_byte(bytes, 0x1030, 0xC3);  // ret
    put_text_byte(bytes, 0x1034, 0xC3);  // ret (jcc-only target)
    put_text_byte(bytes, 0x1040, 0xC3);  // ret (resync-recovered call target)
    // The zero padding from 0x401041 is an odd byte count. Put a one-byte
    // ret at the last byte so the fixture does not also end on a truncated
    // instruction (decode_failures should count only the FE FF above).
    put_text_byte(bytes, 0x11FF, 0xC3);
    return bytes;
}

void test_synthetic() {
    std::vector<u8> bytes = make_fixture_pe();
    loader::PeImage image;
    std::string error;
    CHECK(loader::parse_pe_image(bytes, image, &error));
    CHECK(error.empty());

    DirectCallRootDiscovery result;
    CHECK(analysis::discover_direct_call_jmp_targets(image, &result, &error));
    CHECK(error.empty());

    // 0x401030 from three direct transfers, plus 0x401040 recovered after the
    // invalid FE FF bytes at 0x401035 (one failed decode, one-byte resync).
    CHECK(result.candidates.size() == 2);
    if (result.candidates.size() == 2) {
        const FunctionRootCandidate& candidate = result.candidates[0];
        CHECK(candidate.ea == 0x00401030u);
        CHECK(candidate.rva == 0x1030u);
        CHECK(candidate.section_index == 0u);
        CHECK(candidate.section_name == ".text");
        CHECK(candidate.evidence.size() == 3);
        if (candidate.evidence.size() == 3) {
            CHECK(candidate.evidence[0].kind == DirectBranchKind::Call);
            CHECK(candidate.evidence[0].source_ea == 0x00401000u);
            CHECK(candidate.evidence[0].target_ea == 0x00401030u);
            CHECK(candidate.evidence[0].mnemonic == "call");
            CHECK(candidate.evidence[0].length == 5);
            CHECK(candidate.evidence[0].byte_count == 5);
            CHECK(candidate.evidence[1].kind == DirectBranchKind::Jmp);
            CHECK(candidate.evidence[1].source_ea == 0x00401005u);
            CHECK(candidate.evidence[1].mnemonic == "jmp");
            CHECK(candidate.evidence[1].length == 5);
            CHECK(candidate.evidence[2].kind == DirectBranchKind::Jmp);
            CHECK(candidate.evidence[2].source_ea == 0x0040100Au);
            CHECK(candidate.evidence[2].length == 2);  // EB rel8
        }

        const FunctionRootCandidate& resync_candidate = result.candidates[1];
        CHECK(resync_candidate.ea == 0x00401040u);
        CHECK(resync_candidate.rva == 0x1040u);
        CHECK(resync_candidate.section_name == ".text");
        CHECK(resync_candidate.evidence.size() == 1);
        if (resync_candidate.evidence.size() == 1) {
            CHECK(resync_candidate.evidence[0].kind == DirectBranchKind::Call);
            CHECK(resync_candidate.evidence[0].source_ea == 0x00401038u);
            CHECK(resync_candidate.evidence[0].target_ea == 0x00401040u);
            CHECK(resync_candidate.evidence[0].mnemonic == "call");
        }
    }
    CHECK(result.candidates.size() == 2 &&
          std::none_of(result.candidates.begin(), result.candidates.end(),
                       [](const FunctionRootCandidate& c) {
                           return c.ea == 0x00401034u || c.ea == 0x00402000u ||
                                  c.ea == 0x00402010u;
                       }));

    CHECK(result.executable_sections_scanned == 1);
    CHECK(result.instructions_decoded > 0);
    CHECK(result.decode_failures == 1);  // FE FF at 0x401035
    CHECK(result.resync_bytes == 1);
    CHECK(result.direct_call_sites == 3);  // 0x401000 + 0x401012 + 0x401038
    CHECK(result.direct_jmp_sites == 3);   // 0x401005 + 0x40100A + 0x401017
    CHECK(result.accepted_edges == 4);
    CHECK(result.rejected_edges == 2);
    CHECK(result.rejected.size() == 2);
    if (result.rejected.size() == 2) {
        CHECK(result.rejected[0].evidence.source_ea == 0x00401012u);
        CHECK(result.rejected[0].evidence.kind == DirectBranchKind::Call);
        CHECK(result.rejected[0].evidence.target_ea == 0x00402000u);
        CHECK(result.rejected[0].reason == TargetRejection::NotExecutable);
        CHECK(result.rejected[1].evidence.source_ea == 0x00401017u);
        CHECK(result.rejected[1].evidence.kind == DirectBranchKind::Jmp);
        CHECK(result.rejected[1].evidence.target_ea == 0x00402010u);
        CHECK(result.rejected[1].reason == TargetRejection::NotExecutable);
    }
}

// Error-path fixture: a section whose exclusive raw-backed end is exactly
// 4 GiB (u32 cursor would wrap) and a section whose base+end exceeds 4 GiB.
// Both must fail, leave *out cleared, and not report partial counters.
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

        DirectCallRootDiscovery result;
        result.instructions_decoded = 123;
        result.candidates.resize(1);
        result.rejected.resize(1);
        error.clear();
        CHECK(!analysis::discover_direct_call_jmp_targets(image, &result, &error));
        CHECK(!error.empty());
        CHECK(result.candidates.empty());
        CHECK(result.rejected.empty());
        CHECK(result.instructions_decoded == 0);
        CHECK(result.executable_sections_scanned == 0);
    }
    {
        loader::PeImage image;
        image.image_base = 0xFFFFF800u;
        image.size_of_image = 0x2000u;
        loader::PeSection section;
        section.name = ".text";
        section.va = 0;
        section.vsize = 0x1000u;
        section.raw_offset = 0;
        section.raw_size = 0x1000u;
        section.characteristics = 0x20000000u;  // executable
        image.sections.push_back(section);
        image.bytes.assign(0x1000u, 0x00);

        DirectCallRootDiscovery result;
        result.instructions_decoded = 7;
        error.clear();
        CHECK(!analysis::discover_direct_call_jmp_targets(image, &result, &error));
        CHECK(!error.empty());
        CHECK(result.candidates.empty());
        CHECK(result.rejected.empty());
        CHECK(result.instructions_decoded == 0);
        CHECK(result.executable_sections_scanned == 0);
    }
    error.clear();
    CHECK(!analysis::discover_direct_call_jmp_targets(loader::PeImage{}, nullptr,
                                                      &error));
    CHECK(!error.empty());
}

struct ExpectedEdge {
    guest_ea source_ea;
    DirectBranchKind kind;
};

struct KnownRoot {
    guest_ea ea;
    const char* probe;
    const char* supplied;
    std::vector<ExpectedEdge> expected;
};

// Verification inputs (from the existing probe-only roots in this checkout and
// the parent-supplied known-root list). These never enter the discovery API.
const std::vector<KnownRoot>& known_roots() {
    static const std::vector<KnownRoot> roots = {
        {0x00401000u, "v3 compare", "direct call",
         {{0x00401584u, DirectBranchKind::Call}}},
        {0x004CC2D0u, "v2 arith", "probe-only root seed",
         {{0x004CC5DEu, DirectBranchKind::Call}}},
        // Parent evidence: address-taken push 0x4E4BD0 at 0x4E4CAF. The call at
        // 0x4E4CBE is qsort (target 0x4ED5C0), not a direct call to 0x4E4BD0, so
        // S2 must not invent an edge here.
        {0x004E4BD0u, "v2 memory", "address-taken", {}},
        {0x004D7090u, "v2 getter", "direct call",
         {{0x004D7650u, DirectBranchKind::Call}}},
        {0x004D9AA0u, "v2 flag compare", "address-taken", {}},
        {0x004D7100u, "v2 i64", "direct call",
         {{0x004D7674u, DirectBranchKind::Call}}},
        {0x004D7190u, "v2 shift", "direct call",
         {{0x004D7680u, DirectBranchKind::Call}}},
        {0x004D9E30u, "v2 fp", "direct call",
         {{0x004DD56Du, DirectBranchKind::Call},
          {0x004DD937u, DirectBranchKind::Call}}},
        {0x004D88B0u, "v2 write", "direct call",
         {{0x0048CA3Du, DirectBranchKind::Call},
          {0x0048D09Au, DirectBranchKind::Call}}},
        // Parent listed this among direct-call roots, but the decoded scan
        // finds no direct call/jmp to it; only the data address-taken evidence
        // (S3, out of scope) exists. Kept as a reported deviation.
        {0x004D1820u, "v2 stdcall copy", "address-taken (parent: direct call)",
         {}},
        {0x004D49E0u, "v2 thiscall", "direct call",
         {{0x004D5061u, DirectBranchKind::Call},
          {0x004D518Au, DirectBranchKind::Call}}},
        {0x004E2FD0u, "v2 fastcall", "direct call",
         {{0x004E3092u, DirectBranchKind::Call},
          {0x004E3184u, DirectBranchKind::Call}}},
        {0x004E4810u, "v2 bitlength", "direct call",
         {{0x004E3054u, DirectBranchKind::Call},
          {0x004E3287u, DirectBranchKind::Call},
          {0x004E5E24u, DirectBranchKind::Call},
          {0x004E5E47u, DirectBranchKind::Call},
          {0x004E623Eu, DirectBranchKind::Call},
          {0x004E6256u, DirectBranchKind::Call}}},
        // Parent clue said "thunk 0x4769F0 jmp 0x476970"; the decoded jmp is the
        // tail jmp at 0x476A06 inside the wrapper that starts at 0x4769F0. The
        // scan result, not the clue, is authoritative.
        {0x00476970u, "v5 thiscall search", "thunk/wrapper 0x4769F0 (jmp 0x476970)",
         {{0x00476A06u, DirectBranchKind::Jmp}}},
        {0x004D3DA0u, "v1 real (address-taken selected)",
         "address-taken; S2 finds tail jmp",
         {{0x004029FAu, DirectBranchKind::Jmp},
          {0x0047DC13u, DirectBranchKind::Jmp}}},
        // Parent listed 0x4D4BD0 among direct-call roots; the decoded scan
        // finds no direct call/jmp to it (address-taken only, S3 out of scope).
        {0x004D4BD0u, "parent sample", "parent: direct call + address-taken", {}},
    };
    return roots;
}

const FunctionRootCandidate* find_candidate(const DirectCallRootDiscovery& result,
                                            guest_ea ea) {
    for (const FunctionRootCandidate& candidate : result.candidates) {
        if (candidate.ea == ea) {
            return &candidate;
        }
    }
    return nullptr;
}

bool has_edge(const FunctionRootCandidate* candidate, guest_ea source_ea,
              DirectBranchKind kind) {
    if (candidate == nullptr) {
        return false;
    }
    for (const DirectBranchEvidence& evidence : candidate->evidence) {
        if (evidence.source_ea == source_ea && evidence.kind == kind) {
            return true;
        }
    }
    return false;
}

void print_evidence(const FunctionRootCandidate& candidate) {
    std::size_t calls = 0;
    std::size_t jmps = 0;
    for (const DirectBranchEvidence& evidence : candidate.evidence) {
        if (evidence.kind == DirectBranchKind::Call) {
            ++calls;
        } else {
            ++jmps;
        }
    }
    std::printf("  ea=0x%08X rva=0x%X section=%s evidence=%zu (call=%zu jmp=%zu) sources=",
                static_cast<unsigned>(candidate.ea),
                static_cast<unsigned>(candidate.rva),
                candidate.section_name.c_str(), candidate.evidence.size(),
                calls, jmps);
    for (std::size_t i = 0; i < candidate.evidence.size(); ++i) {
        const DirectBranchEvidence& evidence = candidate.evidence[i];
        std::printf("%s0x%08X:%s", i == 0 ? "" : ",",
                    static_cast<unsigned>(evidence.source_ea),
                    evidence.kind == DirectBranchKind::Call ? "call" : "jmp");
    }
    std::printf("\n");
}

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

// Read-only closure.txt loader for the AOT comparison. This is an independent
// verification input; it is never passed to the discovery API and never changes
// a candidate. The closure file is a component-root list, not a full function
// table.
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
            continue;  // blank or comment-only line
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

bool read_image_bytes(const loader::PeImage& image, guest_ea ea,
                      std::size_t count, std::vector<u8>* out) {
    if (ea < image.image_base) {
        return false;
    }
    const u32 rva = static_cast<u32>(ea - image.image_base);
    u32 offset = 0;
    if (!image.rva_to_file_offset(rva, &offset)) {
        return false;
    }
    if (static_cast<std::size_t>(offset) + count > image.bytes.size()) {
        return false;
    }
    out->assign(image.bytes.begin() + offset,
                image.bytes.begin() + offset + count);
    return true;
}

const char* aot_tag_miss_class(const std::string& tag) {
    if (tag == "call-target") {
        return "call-target (direct-call hard root; S2 miss)";
    }
    if (tag == "indirect-entry") {
        return "indirect-entry seed (not a direct call/jmp target; S3-S8/CFG pending)";
    }
    if (tag == "ida-fn-start") {
        return "manual ida-fn-start overlay (S6/CFG pending)";
    }
    if (tag == "pe-entry") {
        return "PE entry (S1, not S2)";
    }
    return "other/unknown tag";
}

void print_evidence(const FunctionRootCandidate& candidate);

bool has_any_call(const FunctionRootCandidate& candidate) {
    for (const DirectBranchEvidence& evidence : candidate.evidence) {
        if (evidence.kind == DirectBranchKind::Call) {
            return true;
        }
    }
    return false;
}

// Verification-only historical checks requested by the parent/user. None of
// these EAs, bytes, or tags enters discovery; they are readouts that show how
// the S2 mechanism relates to the historical AOT failures.
void test_historical(const loader::PeImage& image,
                     const DirectCallRootDiscovery& result,
                     const std::vector<AotRoot>& closure,
                     bool have_closure) {
    std::map<guest_ea, std::string> closure_tags;
    for (const AotRoot& root : closure) {
        closure_tags[root.ea] = root.tag;
    }

    // BUG-27: the EnumSystemLocalesA callback EA 0x4F80E0 appears only as the
    // unaligned immediate of `push 0x4F80E0`: opcode 0x68 at 0x4F822A, immediate
    // at 0x4F822B. S3/S5 (address-taken) is out of this slice, so S2 must not
    // find it. The raw immediate is still rechecked here as verification only.
    {
        std::vector<u8> code;
        const bool read_ok = read_image_bytes(image, 0x004F822Au, 5, &code);
        CHECK(read_ok);
        if (read_ok) {
            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(code.data(), code.size()), 0x004F822Au);
            CHECK(decoded.ok());
            if (decoded.ok()) {
                CHECK(decoded.insn->op == codegen::Op::Push);
                CHECK(decoded.insn->operand_count >= 1);
                if (decoded.insn->operand_count >= 1) {
                    CHECK(decoded.insn->operands[0].kind ==
                          codegen::OperandKind::Imm);
                    CHECK(decoded.insn->operands[0].imm == 0x004F80E0ull);
                }
            }
            CHECK(code.size() == 5 && code[0] == 0x68u);
        }
        CHECK(find_candidate(result, 0x004F80E0u) == nullptr);
    }

    // BUG-40: 0x479050 is a loop header inside sub_479010; its only incoming
    // edge in the defect analysis is the jcc at 0x47908D (`jl short 0x479050`).
    // S2 records only direct call/jmp, so it must not emit this jcc target.
    {
        std::vector<u8> code;
        const bool read_ok = read_image_bytes(image, 0x0047908Du, 2, &code);
        CHECK(read_ok);
        if (read_ok) {
            const codegen::DecodeResult decoded = codegen::decode_instruction(
                std::span<const u8>(code.data(), code.size()), 0x0047908Du);
            CHECK(decoded.ok());
            if (decoded.ok()) {
                CHECK(decoded.insn->op == codegen::Op::Jcc);
                CHECK(decoded.insn->branch == codegen::BranchKind::Direct);
                CHECK(decoded.insn->branch_target.has_value());
                if (decoded.insn->branch_target.has_value()) {
                    CHECK(*decoded.insn->branch_target == 0x00479050u);
                }
            }
        }
        CHECK(find_candidate(result, 0x00479050u) == nullptr);
    }

    // 2026-12-14 closure 3,376 -> 1,332: these two return/jcc landing blocks
    // were batch-promoted as roots and split sub_401A70. They are not direct
    // call/jmp targets and must not be S2 candidates (a 1-byte advance / byte
    // E8/E9 scan would be the kind of mechanism that could pull such bytes in).
    CHECK(find_candidate(result, 0x00401A7Bu) == nullptr);
    CHECK(find_candidate(result, 0x00401A81u) == nullptr);

    const struct {
        guest_ea ea;
        const char* role;
    } cases[] = {
        {0x004F80E0u,
         "BUG-27 EnumSystemLocalesA callback immediate (push at 0x4F822A, imm 0x4F822B)"},
        {0x00479050u,
         "BUG-40 loop header (jcc 0x47908D -> 0x479050), not a direct call/jmp target"},
        {0x00401A7Bu, "2026-12-14 batch-promoted call-return/jcc block"},
        {0x00401A81u, "2026-12-14 batch-promoted call-return/jcc block"},
    };
    for (const auto& item : cases) {
        const FunctionRootCandidate* candidate =
            find_candidate(result, item.ea);
        std::printf("[historic] ea=0x%08X role=\"%s\" s2=%s", 
                    static_cast<unsigned>(item.ea), item.role,
                    candidate == nullptr ? "not-found" : "found");
        if (have_closure) {
            const auto it = closure_tags.find(item.ea);
            std::printf(" closure=%s",
                        it == closure_tags.end() ? "no" : it->second.c_str());
        }
        std::printf("\n");
        if (candidate != nullptr) {
            print_evidence(*candidate);
        }
    }
}

void compare_aot(const DirectCallRootDiscovery& result,
                 const std::vector<AotRoot>& closure,
                 const std::vector<KnownRoot>& known, bool print_all_aot,
                 bool print_all_only_new) {
    std::set<guest_ea> s2_eas;
    for (const FunctionRootCandidate& candidate : result.candidates) {
        s2_eas.insert(candidate.ea);
    }
    std::set<guest_ea> closure_eas;
    std::map<guest_ea, std::string> closure_tags;
    struct TagStats {
        std::size_t total = 0;
        std::size_t found = 0;
    };
    std::map<std::string, TagStats> stats;
    for (const AotRoot& root : closure) {
        closure_eas.insert(root.ea);
        closure_tags[root.ea] = root.tag;
        TagStats& tag_stats = stats[root.tag];
        ++tag_stats.total;
        if (s2_eas.find(root.ea) != s2_eas.end()) {
            ++tag_stats.found;
        }
    }

    std::size_t intersection = 0;
    std::size_t only_aot = 0;
    for (const AotRoot& root : closure) {
        if (s2_eas.find(root.ea) != s2_eas.end()) {
            ++intersection;
        } else {
            ++only_aot;
        }
    }
    std::printf("[closure] roots=%zu unique=%zu\n", closure.size(),
                closure_eas.size());
    for (const auto& [tag, tag_stats] : stats) {
        std::printf("[aot-tag] tag=%s total=%zu s2_found=%zu only_aot=%zu\n",
                    tag.c_str(), tag_stats.total, tag_stats.found,
                    tag_stats.total - tag_stats.found);
    }

    // Print each missed AOT root with its tag classification. Default prints a
    // small per-tag sample; --all-aot prints every miss. The classification is
    // attribution only: "call-target" misses are unexpected and are reported,
    // while indirect/ida-fn-start/pe-entry misses are expected because this
    // slice is only S2.
    std::map<std::string, std::size_t> printed_per_tag;
    std::size_t misses_printed = 0;
    for (const AotRoot& root : closure) {
        if (s2_eas.find(root.ea) != s2_eas.end()) {
            continue;
        }
        std::size_t& printed = printed_per_tag[root.tag];
        if (!print_all_aot && printed >= 8) {
            continue;
        }
        ++printed;
        ++misses_printed;
        std::printf("[aot-miss] ea=0x%08X tag=%s class=\"%s\"\n",
                    static_cast<unsigned>(root.ea), root.tag.c_str(),
                    aot_tag_miss_class(root.tag));
    }

    // Non-call-target closure roots that S2 also finds are interesting: they
    // are direct-transfer targets even though the AOT closure classified them
    // as manual/indirect seeds. Print a per-tag sample (all with --all-aot).
    std::map<std::string, std::size_t> hits_printed_per_tag;
    for (const AotRoot& root : closure) {
        if (s2_eas.find(root.ea) == s2_eas.end() ||
            root.tag == "call-target") {
            continue;
        }
        std::size_t& printed = hits_printed_per_tag[root.tag];
        if (!print_all_aot && printed >= 8) {
            continue;
        }
        ++printed;
        std::printf("[aot-hit] ea=0x%08X tag=%s\n",
                    static_cast<unsigned>(root.ea), root.tag.c_str());
    }

    std::size_t only_new = 0;
    std::size_t only_new_with_call = 0;
    std::size_t only_new_jmp_only = 0;
    std::size_t only_new_known = 0;
    for (const FunctionRootCandidate& candidate : result.candidates) {
        if (closure_eas.find(candidate.ea) != closure_eas.end()) {
            continue;
        }
        ++only_new;
        if (has_any_call(candidate)) {
            ++only_new_with_call;
        } else {
            ++only_new_jmp_only;
        }
        bool is_known = false;
        for (const KnownRoot& known_root : known) {
            if (known_root.ea == candidate.ea) {
                is_known = true;
                break;
            }
        }
        if (is_known) {
            ++only_new_known;
        }
    }

    // Known probe-only roots that are S2-only (not in the AOT closure). These
    // are the smallest extra set: the new mechanism finds real direct roots
    // that the minimal AOT closure intentionally does not list as roots.
    for (const KnownRoot& known_root : known) {
        if (closure_eas.find(known_root.ea) != closure_eas.end()) {
            continue;
        }
        const FunctionRootCandidate* candidate =
            find_candidate(result, known_root.ea);
        if (candidate != nullptr) {
            std::printf("[s2-only-known] ea=0x%08X probe=\"%s\" ",
                        static_cast<unsigned>(known_root.ea),
                        known_root.probe);
            print_evidence(*candidate);
        }
    }

    std::size_t sample = 0;
    for (const FunctionRootCandidate& candidate : result.candidates) {
        if (closure_eas.find(candidate.ea) != closure_eas.end()) {
            continue;
        }
        bool is_known = false;
        for (const KnownRoot& known_root : known) {
            if (known_root.ea == candidate.ea) {
                is_known = true;
                break;
            }
        }
        if (is_known) {
            continue;  // already printed above
        }
        if (!print_all_only_new && sample >= 12) {
            continue;
        }
        ++sample;
        std::printf("[only-new] ");
        print_evidence(candidate);
    }

    std::printf(
        "[aot-diff] closure_roots=%zu s2_candidates=%zu intersection=%zu "
        "only_aot=%zu only_aot_printed=%zu only_new=%zu "
        "only_new_with_call=%zu only_new_jmp_only=%zu only_new_known=%zu\n",
        closure.size(), result.candidates.size(), intersection, only_aot,
        misses_printed, only_new, only_new_with_call, only_new_jmp_only,
        only_new_known);
}

void test_real(const std::string& asset_path, const std::string& closure_path,
               bool print_all_candidates, bool print_all_aot) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(asset_path, image, &error)) {
        std::fprintf(stderr, "FAIL: cannot load real AGE asset: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    DirectCallRootDiscovery result;
    if (!analysis::discover_direct_call_jmp_targets(image, &result, &error)) {
        std::fprintf(stderr, "FAIL: discovery failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }

    std::size_t rejected_outside = 0;
    std::size_t rejected_no_section = 0;
    std::size_t rejected_non_exec = 0;
    for (const analysis::RejectedDirectTarget& rejected : result.rejected) {
        if (rejected.reason == TargetRejection::OutsideImage) {
            ++rejected_outside;
        } else if (rejected.reason == TargetRejection::NotInSection) {
            ++rejected_no_section;
        } else {
            ++rejected_non_exec;
        }
    }
    std::printf(
        "[direct-roots] image_base=0x%08X entry_rva=0x%08X size_of_image=0x%X "
        "sections=%zu executable_sections_scanned=%zu\n",
        static_cast<unsigned>(image.image_base),
        static_cast<unsigned>(image.entry_rva),
        static_cast<unsigned>(image.size_of_image), image.sections.size(),
        result.executable_sections_scanned);
    std::printf(
        "[direct-roots] instructions_decoded=%zu decode_failures=%zu "
        "resync_bytes=%zu direct_call_sites=%zu direct_jmp_sites=%zu "
        "accepted_edges=%zu rejected_edges=%zu candidates=%zu\n",
        result.instructions_decoded, result.decode_failures,
        result.resync_bytes, result.direct_call_sites,
        result.direct_jmp_sites, result.accepted_edges,
        result.rejected_edges, result.candidates.size());
    std::printf(
        "[direct-roots] rejected outside_image=%zu not_in_section=%zu "
        "not_executable=%zu\n",
        rejected_outside, rejected_no_section, rejected_non_exec);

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

    const std::vector<KnownRoot>& roots = known_roots();

    test_historical(image, result, closure, have_closure);

    std::size_t known_found = 0;
    for (const KnownRoot& known : roots) {
        const FunctionRootCandidate* candidate =
            find_candidate(result, known.ea);
        if (candidate != nullptr) {
            ++known_found;
            std::printf("[known] ea=0x%08X probe=\"%s\" supplied=\"%s\" "
                        "s2=found",
                        static_cast<unsigned>(known.ea), known.probe,
                        known.supplied);
            if (have_closure) {
                bool in_closure = false;
                for (const AotRoot& root : closure) {
                    if (root.ea == known.ea) {
                        in_closure = true;
                        break;
                    }
                }
                std::printf(" closure=%s", in_closure ? "yes" : "no");
            }
            std::printf("\n");
            print_evidence(*candidate);
        } else {
            std::printf("[known] ea=0x%08X probe=\"%s\" supplied=\"%s\" "
                        "s2=not-found",
                        static_cast<unsigned>(known.ea), known.probe,
                        known.supplied);
            if (have_closure) {
                bool in_closure = false;
                for (const AotRoot& root : closure) {
                    if (root.ea == known.ea) {
                        in_closure = true;
                        break;
                    }
                }
                std::printf(" closure=%s", in_closure ? "yes" : "no");
            }
            std::printf("\n");
        }
        for (const ExpectedEdge& expected : known.expected) {
            CHECK(has_edge(candidate, expected.source_ea, expected.kind));
        }
    }
    // Verification-only fixed absences: these four known roots have no direct
    // call/jmp transfer in the real asset (see report §3/§5). The assertions
    // lock in that reading without feeding the EA list to discovery.
    CHECK(find_candidate(result, 0x004E4BD0u) == nullptr);
    CHECK(find_candidate(result, 0x004D9AA0u) == nullptr);
    CHECK(find_candidate(result, 0x004D1820u) == nullptr);
    CHECK(find_candidate(result, 0x004D4BD0u) == nullptr);

    if (have_closure) {
        compare_aot(result, closure, roots, print_all_aot,
                    print_all_candidates);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string asset_path;
    std::string closure_path;
    bool print_all_candidates = false;
    bool print_all_aot = false;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--all-candidates") {
            print_all_candidates = true;
        } else if (arg == "--all-aot") {
            print_all_aot = true;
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
        test_real(asset_path, closure_path, print_all_candidates,
                  print_all_aot);
    } else {
        std::printf("[direct-roots] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_02_direct_call_roots_probe: ok\n");
    return 0;
}
