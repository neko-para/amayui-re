// Module 03 function extent recovery probe (review-03-function-extent-design §3).
//
// Synthetic PE32 fixtures exercise the deterministic worklist:
//   - basic ret / branch arms / loop back-edge / call fallthrough / tail vs
//     non-tail direct jmp / no-boundary follow / indirect-register tail jmp /
//     indirect-memory jmp / indirect call / call followed by int3 padding;
//   - DecodeFailed, entry decode failure (hard failure, *out untouched),
//     entry-side hard failures (null out, entry in window, invalid window);
//   - unreachable holes, non-normal windows (fallthrough/branch/tail/wide),
//     overlapping instruction targets with deterministic worklist order;
//   - unsupported control flow (loop/loope/loopne, jecxz/jcxz, far call/jmp,
//     retf/iret, int/int1/int3/into, ud2, hlt, syscall/sysenter/sysret):
//     gap, no fallthrough, no target follow; entry unsupported is success+gap;
//   - FlowClass::None for non-control-flow Op::Unclassified (setne/imul);
//   - jcc/fallthrough into other_function_entries, lower-address direct-jmp
//     tail targets, TargetBeforeEntry for non-jmp edges, tail-target overlap,
//     multiple tail sites, vsize > raw_size;
//   - producer invariants (complete == gaps.empty(), sorted/dedup
//     tails/gaps, ranges merged only when adjacent, all ranges begin >= entry,
//     instruction boundaries).
//
// The optional argv[1] real-AGE branch loads the PE asset, derives the entry
// EA from the PE header and the export root from image.exports, and treats the
// startup-chain EAs (0x4EDA71 / 0x4BA890) as probe identity anchors only. It
// asserts generic structural invariants (no fixed ranges/counts; no .lst).
// 0x4B52F0 (the export root) is a structural readout, not required complete.
//
// Usage: age_engine_03_function_extent_probe [<AGE.EXE-path>]

#include "codegen/decode.h"
#include "codegen/function_extent.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace abi = age::engine::abi;
namespace codegen = age::engine::codegen;
namespace loader = age::engine::loader;
using age::engine::guest_ea;
using age::engine::ModuleId;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

int g_failures = 0;
int g_checks = 0;
const char* g_case = "<none>";

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL [%s] line %d: %s\n", g_case,        \
                         __LINE__, #condition);                            \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr ModuleId kModule = 7;

// ---------------------------------------------------------------------------
// Synthetic PE32 fixture builder (.text executable + .rdata non-executable).

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;  // 0x178
constexpr u32 kFileSize = 0x1000;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kRdataRawOffset = 0xA00;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;

guest_ea ea(const u32 rva) {
    return static_cast<guest_ea>(kImageBase + rva);
}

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

struct PeConfig {
    u32 entry_rva = 0x1000;
    u32 text_vsize = 0x200;
    u32 text_raw_size = 0x200;
    u32 rdata_vsize = 0x200;
    u32 rdata_raw_size = 0x200;
};

class PeBuilder {
public:
    explicit PeBuilder(PeConfig config = {}) : config_(config) {
        bytes_.assign(kFileSize, 0);
        bytes_[0] = 'M';
        bytes_[1] = 'Z';
        put_u32(bytes_, 0x3C, kPeOffset);
        bytes_[kPeOffset + 0] = 'P';
        bytes_[kPeOffset + 1] = 'E';
        put_u16(bytes_, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
        put_u16(bytes_, kPeOffset + 6, 2);       // NumberOfSections
        put_u16(bytes_, kPeOffset + 20, static_cast<u16>(kOptionalSize));
        put_u16(bytes_, kPeOffset + 22, 0x0102);  // EXECUTABLE_IMAGE | 32BIT_MACHINE

        put_u16(bytes_, kOptionalOffset + 0, 0x010B);  // PE32
        put_u32(bytes_, kOptionalOffset + 16, config_.entry_rva);
        put_u32(bytes_, kOptionalOffset + 28, kImageBase);
        put_u32(bytes_, kOptionalOffset + 32, 0x1000);  // SectionAlignment
        put_u32(bytes_, kOptionalOffset + 36, 0x200);   // FileAlignment
        put_u32(bytes_, kOptionalOffset + 56, kSizeOfImage);
        put_u32(bytes_, kOptionalOffset + 60, kSizeOfHeaders);
        put_u32(bytes_, kOptionalOffset + 72, 0x100000);  // SizeOfStackReserve
        put_u32(bytes_, kOptionalOffset + 92, 16);        // NumberOfRvaAndSizes

        put_section_header(0, ".text", config_.text_vsize, kTextRva,
                           config_.text_raw_size, kTextRawOffset, 0x60000020);
        put_section_header(1, ".rdata", config_.rdata_vsize, kRdataRva,
                           config_.rdata_raw_size, kRdataRawOffset, 0x40000040);
    }

    void put_text(const u32 rva, const std::vector<u8>& code) {
        if (rva < kTextRva) {
            fixture_write_error("rva below .text");
            return;
        }
        const u64 rel = static_cast<u64>(rva) - kTextRva;
        if (rel + code.size() > config_.text_raw_size) {
            fixture_write_error("write beyond .text raw-backed size");
            return;
        }
        const std::size_t offset =
            static_cast<std::size_t>(kTextRawOffset + rel);
        if (offset + code.size() > bytes_.size()) {
            fixture_write_error("write beyond file");
            return;
        }
        std::memcpy(bytes_.data() + offset, code.data(), code.size());
    }

    void put_text(const u32 rva, const std::initializer_list<u8> code) {
        put_text(rva, std::vector<u8>(code));
    }

    void put_text_byte(const u32 rva, const u8 value) {
        put_text(rva, std::vector<u8>{value});
    }

    loader::PeImage parse() const {
        loader::PeImage image;
        std::string error;
        if (!loader::parse_pe_image(bytes_, image, &error)) {
            std::fprintf(stderr, "fixture PE failed to parse: %s\n",
                         error.c_str());
            std::abort();
        }
        return image;
    }

private:
    static void fixture_write_error(const char* why) {
        std::fprintf(stderr, "fixture write error: %s\n", why);
        std::abort();
    }

    void put_section_header(const u32 index, const char* name,
                            const u32 vsize, const u32 va, const u32 raw_size,
                            const u32 raw_offset, const u32 characteristics) {
        const std::size_t offset =
            kSectionTableOffset + static_cast<std::size_t>(index) * 40u;
        std::memcpy(bytes_.data() + offset, name, std::strlen(name));
        put_u32(bytes_, offset + 8, vsize);
        put_u32(bytes_, offset + 12, va);
        put_u32(bytes_, offset + 16, raw_size);
        put_u32(bytes_, offset + 20, raw_offset);
        put_u32(bytes_, offset + 36, characteristics);
    }

    PeConfig config_;
    std::vector<u8> bytes_;
};

// ---------------------------------------------------------------------------
// Branch/call byte emitters.

std::vector<u8> emit_rel32(const u8 opcode, const guest_ea site,
                           const guest_ea target, const u32 length) {
    const u32 displacement =
        static_cast<u32>(static_cast<std::int64_t>(target) -
                         static_cast<std::int64_t>(site + length));
    return {opcode, static_cast<u8>(displacement & 0xffu),
            static_cast<u8>((displacement >> 8) & 0xffu),
            static_cast<u8>((displacement >> 16) & 0xffu),
            static_cast<u8>((displacement >> 24) & 0xffu)};
}

std::vector<u8> emit_e9(const guest_ea site, const guest_ea target) {
    return emit_rel32(0xE9, site, target, 5);
}

std::vector<u8> emit_e8(const guest_ea site, const guest_ea target) {
    return emit_rel32(0xE8, site, target, 5);
}

std::vector<u8> emit_short(const u8 opcode, const guest_ea site,
                           const guest_ea target) {
    const std::int64_t displacement =
        static_cast<std::int64_t>(target) -
        static_cast<std::int64_t>(site + 2);
    return {opcode, static_cast<u8>(displacement & 0xff)};
}

std::vector<u8> emit_jcc_rel32(const guest_ea site, const guest_ea target) {
    const u32 displacement =
        static_cast<u32>(static_cast<std::int64_t>(target) -
                         static_cast<std::int64_t>(site + 6));
    std::vector<u8> bytes = {0x0F, 0x84,
                             static_cast<u8>(displacement & 0xffu),
                             static_cast<u8>((displacement >> 8) & 0xffu),
                             static_cast<u8>((displacement >> 16) & 0xffu),
                             static_cast<u8>((displacement >> 24) & 0xffu)};
    return bytes;
}

// ---------------------------------------------------------------------------
// Test-local PE predicate (same public-field formula as the product; review §1.4).

bool executable_raw_backed(const loader::PeImage& image, const guest_ea address,
                           std::size_t* out_offset,
                           std::size_t* out_available) {
    if (address < image.image_base) {
        return false;
    }
    const u64 rva64 = static_cast<u64>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) {
        return false;
    }
    const u32 rva = static_cast<u32>(rva64);
    const loader::PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    const u64 delta = rva64 - section->va;
    if (delta >= section->raw_size) {
        return false;
    }
    const u64 span = std::min<u64>(section->vsize, section->raw_size);
    if (delta >= span) {
        return false;
    }
    const u64 offset = static_cast<u64>(section->raw_offset) + delta;
    if (offset >= image.bytes.size()) {
        return false;
    }
    u64 available = span - delta;
    available = std::min<u64>(available, image.bytes.size() - offset);
    if (available == 0) {
        return false;
    }
    if (out_offset != nullptr) {
        *out_offset = static_cast<std::size_t>(offset);
    }
    if (out_available != nullptr) {
        *out_available = static_cast<std::size_t>(available);
    }
    return true;
}

bool decode_range_exactly(const loader::PeImage& image, const guest_ea begin,
                          const guest_ea end) {
    guest_ea current = begin;
    std::size_t guard = 0;
    while (current < end) {
        if (++guard > 0x100000u) {
            return false;
        }
        std::size_t offset = 0;
        std::size_t available = 0;
        if (!executable_raw_backed(image, current, &offset, &available)) {
            return false;
        }
        const auto decoded = codegen::decode_instruction(
            std::span<const u8>(image.bytes.data() + offset, available),
            current);
        if (!decoded.ok()) {
            return false;
        }
        const u64 next = static_cast<u64>(current) + decoded.insn->length;
        if (next > end) {
            return false;
        }
        current = static_cast<guest_ea>(next);
    }
    return current == end;
}

// ---------------------------------------------------------------------------
// Extent run + assertion helpers.

struct ExtentRun {
    bool returned = false;
    codegen::FunctionExtent extent;
    std::string error = "<unset>";
};

ExtentRun run_extent(
    const loader::PeImage& image, const guest_ea entry,
    const std::vector<guest_ea>& others = {},
    const std::vector<codegen::FunctionExtentWindow>& windows = {},
    const ModuleId module = kModule) {
    ExtentRun run;
    codegen::FunctionExtentInputs inputs;
    inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    inputs.non_normal_windows =
        std::span<const codegen::FunctionExtentWindow>(windows.data(),
                                                       windows.size());
    run.returned = codegen::recover_function_extent(image, module, entry,
                                                     inputs, &run.extent,
                                                     &run.error);
    return run;
}

bool has_gap(const codegen::FunctionExtent& extent,
             const codegen::FunctionExtentGapKind kind, const guest_ea site,
             const guest_ea target) {
    for (const auto& gap : extent.gaps) {
        if (gap.kind == kind && gap.site_ea == site &&
            gap.target_ea == target) {
            return true;
        }
    }
    return false;
}

bool has_tail(const codegen::FunctionExtent& extent, const guest_ea site,
              const guest_ea target) {
    for (const auto& tail : extent.tail_targets) {
        if (tail.site_ea == site && tail.target_ea == target) {
            return true;
        }
    }
    return false;
}

bool single_range(const codegen::FunctionExtent& extent, const guest_ea begin,
                  const guest_ea end) {
    return extent.normal_ranges.size() == 1 &&
           extent.normal_ranges[0].begin == begin &&
           extent.normal_ranges[0].end == end;
}

bool ea_in_ranges(const std::vector<abi::CodeRange>& ranges,
                  const guest_ea address) {
    for (const auto& range : ranges) {
        if (range.begin <= address && address < range.end) {
            return true;
        }
    }
    return false;
}

bool ranges_overlap(const std::vector<abi::CodeRange>& a,
                    const std::vector<abi::CodeRange>& b) {
    for (const auto& x : a) {
        for (const auto& y : b) {
            if (x.begin < y.end && y.begin < x.end) {
                return true;
            }
        }
    }
    return false;
}

void dump_extent(const char* tag, const codegen::FunctionExtent& extent) {
    std::fprintf(stderr,
                 "  [%s] entry=0x%08X module=%u complete=%d insns=%zu "
                 "ranges=%zu tails=%zu gaps=%zu\n",
                 tag, static_cast<unsigned>(extent.entry_ea),
                 static_cast<unsigned>(extent.module),
                 extent.complete ? 1 : 0, extent.reachable_instructions,
                 extent.normal_ranges.size(), extent.tail_targets.size(),
                 extent.gaps.size());
    for (const auto& range : extent.normal_ranges) {
        std::fprintf(stderr, "    range [0x%08X, 0x%08X)\n",
                     static_cast<unsigned>(range.begin),
                     static_cast<unsigned>(range.end));
    }
    for (const auto& tail : extent.tail_targets) {
        std::fprintf(stderr, "    tail site=0x%08X target=0x%08X\n",
                     static_cast<unsigned>(tail.site_ea),
                     static_cast<unsigned>(tail.target_ea));
    }
    for (const auto& gap : extent.gaps) {
        std::fprintf(stderr, "    gap kind=%u site=0x%08X target=0x%08X\n",
                     static_cast<unsigned>(gap.kind),
                     static_cast<unsigned>(gap.site_ea),
                     static_cast<unsigned>(gap.target_ea));
    }
}

void print_extent(const char* tag, const codegen::FunctionExtent& extent) {
    std::printf("[extent] %-36s complete=%d ranges=%zu tails=%zu gaps=%zu "
                "insns=%zu\n",
                tag, extent.complete ? 1 : 0, extent.normal_ranges.size(),
                extent.tail_targets.size(), extent.gaps.size(),
                extent.reachable_instructions);
}

bool same_extent(const codegen::FunctionExtent& a,
                 const codegen::FunctionExtent& b) {
    if (a.entry_ea != b.entry_ea || a.module != b.module ||
        a.complete != b.complete ||
        a.reachable_instructions != b.reachable_instructions) {
        return false;
    }
    if (a.normal_ranges != b.normal_ranges) {
        return false;
    }
    if (a.tail_targets.size() != b.tail_targets.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.tail_targets.size(); ++i) {
        if (a.tail_targets[i].site_ea != b.tail_targets[i].site_ea ||
            a.tail_targets[i].target_ea != b.tail_targets[i].target_ea) {
            return false;
        }
    }
    if (a.gaps.size() != b.gaps.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.gaps.size(); ++i) {
        if (a.gaps[i].kind != b.gaps[i].kind ||
            a.gaps[i].site_ea != b.gaps[i].site_ea ||
            a.gaps[i].target_ea != b.gaps[i].target_ea ||
            a.gaps[i].detail != b.gaps[i].detail) {
            return false;
        }
    }
    return true;
}

void check_extent_invariants(const codegen::FunctionExtent& extent,
                             const loader::PeImage& image,
                             const guest_ea entry,
                             const ModuleId module) {
    CHECK(extent.entry_ea == entry);
    CHECK(extent.module == module);
    CHECK(extent.complete == extent.gaps.empty());
    CHECK(!extent.normal_ranges.empty());
    if (!extent.normal_ranges.empty()) {
        CHECK(extent.normal_ranges.front().begin == entry);
    }
    bool first = true;
    guest_ea previous_end = 0;
    for (const auto& range : extent.normal_ranges) {
        CHECK(range.begin < range.end);
        CHECK(range.begin >= entry);
        CHECK(range.module == module);
        CHECK(range.role == abi::RangeRole::NormalBody);
        if (!first) {
            CHECK(previous_end < range.begin);
        }
        first = false;
        if (range.begin < range.end) {
            CHECK(executable_raw_backed(image, range.begin, nullptr, nullptr));
            CHECK(executable_raw_backed(image, range.end - 1, nullptr,
                                        nullptr));
            CHECK(decode_range_exactly(image, range.begin, range.end));
        }
        previous_end = range.end;
    }
    for (std::size_t i = 0; i < extent.tail_targets.size(); ++i) {
        const auto& tail = extent.tail_targets[i];
        CHECK(tail.target_ea != entry);
        CHECK(executable_raw_backed(image, tail.target_ea, nullptr, nullptr));
        CHECK(!ea_in_ranges(extent.normal_ranges, tail.target_ea));
        if (i > 0) {
            const auto& prev = extent.tail_targets[i - 1];
            CHECK(prev.site_ea < tail.site_ea ||
                  (prev.site_ea == tail.site_ea &&
                   prev.target_ea < tail.target_ea));
        }
    }
    for (std::size_t i = 1; i < extent.gaps.size(); ++i) {
        const auto& prev = extent.gaps[i - 1];
        const auto& cur = extent.gaps[i];
        const bool less =
            prev.site_ea < cur.site_ea ||
            (prev.site_ea == cur.site_ea &&
             (prev.target_ea < cur.target_ea ||
              (prev.target_ea == cur.target_ea &&
               static_cast<unsigned>(prev.kind) <
                   static_cast<unsigned>(cur.kind))));
        CHECK(less);
    }
}

void check_hard_failure(const char* name, const loader::PeImage& image,
                        const guest_ea entry,
                        const std::vector<guest_ea>& others = {},
                        const std::vector<codegen::FunctionExtentWindow>&
                            windows = {}) {
    g_case = name;
    const int before = g_failures;
    codegen::FunctionExtent sentinel;
    sentinel.entry_ea = 0x0BADF00Du;
    sentinel.module = 1234;
    sentinel.normal_ranges.push_back(
        abi::CodeRange{0x0BAD0000u, 0x0BAD0010u, 1234,
                       abi::RangeRole::NormalBody});
    sentinel.complete = true;
    sentinel.tail_targets.push_back({0x0BAD0001u, 0x0BAD0002u});
    codegen::FunctionExtentGap gap;
    gap.kind = codegen::FunctionExtentGapKind::IndirectJmp;
    gap.site_ea = 0x0BAD0003u;
    gap.target_ea = 0x0BAD0004u;
    gap.detail = "sentinel detail";
    sentinel.gaps.push_back(gap);
    sentinel.reachable_instructions = 77;
    const codegen::FunctionExtent expected = sentinel;

    std::string error = "sentinel_error";
    codegen::FunctionExtentInputs inputs;
    inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    inputs.non_normal_windows = std::span<const codegen::FunctionExtentWindow>(
        windows.data(), windows.size());
    const bool ok = codegen::recover_function_extent(image, kModule, entry,
                                                     inputs, &sentinel,
                                                     &error);
    CHECK(!ok);
    CHECK(!error.empty());
    CHECK(same_extent(sentinel, expected));
    if (g_failures != before) {
        dump_extent(name, sentinel);
        std::fprintf(stderr, "  hard-failure returned=%d error='%s'\n",
                     ok ? 1 : 0, error.c_str());
    }
}

// ---------------------------------------------------------------------------
// Synthetic cases.

void case_mov_ret() {
    g_case = "synthetic #1 mov+ret";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    CHECK(run.error.empty());
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 6));
    CHECK(run.extent.reachable_instructions == 2);
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_branch_arms() {
    g_case = "synthetic #2 jcc arms";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0x85, 0xC0, 0x74, 0x02, 0xB0, 0x01, 0xC3});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    CHECK(run.error.empty());
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 7));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_loop_back_edge() {
    g_case = "synthetic #3 loop back edge";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0xB9, 0x03, 0x00, 0x00, 0x00, 0x49, 0x75, 0xFD,
                           0xC3});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    CHECK(run.error.empty());
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 9));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_call_fallthrough() {
    g_case = "synthetic #4 call fallthrough";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    pe.put_text(kTextRva, emit_e8(entry, ea(kRdataRva)));  // call into .rdata
    pe.put_text_byte(kTextRva + 5, 0xC3);
    const auto image = pe.parse();
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    CHECK(run.error.empty());
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 6));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_tail_and_non_tail_jmp() {
    g_case = "synthetic #5/#6 tail vs in-function jmp";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea target = ea(kTextRva + 0x10);
    pe.put_text(kTextRva, emit_e9(entry, target));
    pe.put_text_byte(kTextRva + 0x10, 0xC3);
    const auto image = pe.parse();

    {
        g_case = "synthetic #5 jmp to other entry is tail";
        const auto run = run_extent(image, entry, {target});
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.error.empty());
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(single_range(run.extent, entry, entry + 5));
            CHECK(run.extent.tail_targets.size() == 1);
            CHECK(has_tail(run.extent, entry, target));
            CHECK(run.extent.reachable_instructions == 1);
            if (g_failures != before) dump_extent(g_case, run.extent);
        }
    }
    {
        g_case = "synthetic #6 jmp without other entries is followed";
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.error.empty());
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(run.extent.tail_targets.empty());
            CHECK(run.extent.normal_ranges.size() == 2);
            if (run.extent.normal_ranges.size() == 2) {
                CHECK(run.extent.normal_ranges[0].begin == entry);
                CHECK(run.extent.normal_ranges[0].end == entry + 5);
                CHECK(run.extent.normal_ranges[1].begin == target);
                CHECK(run.extent.normal_ranges[1].end == target + 1);
            }
            CHECK(run.extent.reachable_instructions == 2);
            if (g_failures != before) dump_extent(g_case, run.extent);
        }
    }
}

void case_indirect_jmp() {
    const int before = g_failures;
    {
        g_case = "synthetic #7 jmp eax";
        PeBuilder pe;
        pe.put_text(kTextRva, {0xFF, 0xE0});
        const auto image = pe.parse();
        const guest_ea entry = ea(kTextRva);
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.error.empty());
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(single_range(run.extent, entry, entry + 2));
            CHECK(run.extent.tail_targets.empty());
        }
    }
    {
        g_case = "synthetic #8 jmp [eax*4+table]";
        PeBuilder pe;
        pe.put_text(kTextRva, {0xFF, 0x24, 0x85, 0x00, 0x20, 0x40, 0x00});
        const auto image = pe.parse();
        const guest_ea entry = ea(kTextRva);
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.error.empty());
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::IndirectJmp, entry,
                          0));
            CHECK(single_range(run.extent, entry, entry + 7));
            CHECK(run.extent.tail_targets.empty());
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (indirect jmp case failed)\n");
    }
}

void case_call_int3_padding() {
    g_case = "synthetic #7b call followed by int3 padding";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0xE8, 0x00, 0x00, 0x00, 0x00, 0xCC});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    CHECK(run.error.empty());
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 5));
    CHECK(run.extent.reachable_instructions == 1);
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_target_not_executable() {
    const int before = g_failures;
    {
        g_case = "synthetic #9a jmp to .rdata";
        PeBuilder pe;
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = ea(kRdataRva);
        pe.put_text(kTextRva, emit_e9(entry, target));
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.error.empty());
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::TargetNotExecutable,
                          entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #9b jmp outside image";
        PeBuilder pe;
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = 0x00500000u;
        pe.put_text(kTextRva, emit_e9(entry, target));
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::TargetNotExecutable,
                          entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #9c jcc to .rdata keeps fallthrough";
        PeBuilder pe;
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = ea(kRdataRva);
        pe.put_text(kTextRva, emit_jcc_rel32(entry, target));
        pe.put_text_byte(kTextRva + 6, 0xC3);
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::TargetNotExecutable,
                          entry, target));
            CHECK(single_range(run.extent, entry, entry + 7));
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (target-not-executable case failed)\n");
    }
}

void case_decode_failed_successor() {
    g_case = "synthetic #10 decode failed successor";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0x90, 0xFE, 0xFF});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.error.empty());
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    // DecodeFailed: site is the incoming edge source (the nop), target is the
    // failed EA (review §2.2 table).
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::DecodeFailed, entry,
                  entry + 1));
    CHECK(single_range(run.extent, entry, entry + 1));
    CHECK(run.extent.reachable_instructions == 1);
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_entry_decode_failure_and_null_out() {
    g_case = "synthetic #11 entry decode failure";
    PeBuilder pe;
    pe.put_text(kTextRva, {0xFE, 0xFF});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    check_hard_failure("synthetic #11 entry FE FF hard failure", image, entry);

    {
        g_case = "synthetic #11b null out";
        const int before = g_failures;
        std::string error = "sentinel_error";
        codegen::FunctionExtentInputs inputs;
        const bool ok = codegen::recover_function_extent(
            image, kModule, entry, inputs, nullptr, &error);
        CHECK(!ok);
        CHECK(!error.empty());
        if (g_failures != before) {
            std::fprintf(stderr, "  null-out returned=%d error='%s'\n",
                         ok ? 1 : 0, error.c_str());
        }
    }
}

void case_entry_hard_failures() {
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3});
    const auto image = pe.parse();
    check_hard_failure("synthetic entry 0 hard failure", image, 0);
    check_hard_failure("synthetic entry in .rdata hard failure", image,
                       ea(kRdataRva));
    check_hard_failure("synthetic entry below image_base hard failure", image,
                       0x00100000u);

    PeConfig config;
    config.text_vsize = 0x100;
    config.text_raw_size = 0x40;
    PeBuilder pe_vsize(config);
    const guest_ea entry_in_virtual_tail = ea(kTextRva + 0x50);
    check_hard_failure("synthetic entry in vsize non-raw tail hard failure",
                       pe_vsize.parse(), entry_in_virtual_tail);
    if (g_failures != before) {
        std::fprintf(stderr, "  (entry hard-failure case failed)\n");
    }
}

void case_hole_and_window_hole() {
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    pe.put_text(kTextRva, emit_short(0xEB, entry, ea(kTextRva + 5)));
    pe.put_text_byte(kTextRva + 5, 0xC3);
    const auto image = pe.parse();

    {
        g_case = "synthetic #12 hole skipped";
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.error.empty());
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(run.extent.tail_targets.empty());
            CHECK(run.extent.normal_ranges.size() == 2);
            if (run.extent.normal_ranges.size() == 2) {
                CHECK(run.extent.normal_ranges[0].begin == entry);
                CHECK(run.extent.normal_ranges[0].end == entry + 2);
                CHECK(run.extent.normal_ranges[1].begin == entry + 5);
                CHECK(run.extent.normal_ranges[1].end == entry + 6);
            }
        }
    }
    {
        g_case = "synthetic #12b window over hole unchanged";
        const std::vector<codegen::FunctionExtentWindow> windows = {
            {entry + 2, entry + 5}};
        const auto run = run_extent(image, entry, {}, windows);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(run.extent.normal_ranges.size() == 2);
            if (run.extent.normal_ranges.size() == 2) {
                CHECK(run.extent.normal_ranges[0].end == entry + 2);
                CHECK(run.extent.normal_ranges[1].begin == entry + 5);
            }
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (hole case failed)\n");
    }
}

void case_fallthrough_into_window() {
    g_case = "synthetic #13 fallthrough into window";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    pe.put_text(kTextRva, {0x90, 0xC3});
    const auto image = pe.parse();
    const std::vector<codegen::FunctionExtentWindow> windows = {
        {entry + 1, entry + 2}};
    const auto run = run_extent(image, entry, {}, windows);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::EdgeIntoNonNormalWindow,
                  entry, entry + 1));
    CHECK(single_range(run.extent, entry, entry + 1));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_branch_into_window() {
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea target = ea(kTextRva + 0x10);
    pe.put_text(kTextRva, emit_e9(entry, target));
    pe.put_text_byte(kTextRva + 0x10, 0xC3);
    const auto image = pe.parse();
    {
        g_case = "synthetic #14a jmp target in window";
        const std::vector<codegen::FunctionExtentWindow> windows = {
            {target, target + 1}};
        const auto run = run_extent(image, entry, {}, windows);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(
                run.extent,
                codegen::FunctionExtentGapKind::EdgeIntoNonNormalWindow,
                entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #14b wide window cuts normal epilogue";
        const std::vector<codegen::FunctionExtentWindow> windows = {
            {target, target + 0x10}};
        const auto run = run_extent(image, entry, {}, windows);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(
                run.extent,
                codegen::FunctionExtentGapKind::EdgeIntoNonNormalWindow,
                entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (branch-into-window case failed)\n");
    }
}

void case_overlapping_target_worklist_order() {
    g_case = "synthetic #15 overlap target order";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    pe.put_text(kTextRva, {0x74, 0x02, 0xB8, 0x03, 0x00, 0x00, 0x00, 0xC3});
    const auto image = pe.parse();
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::OverlappingInstruction,
                  entry, entry + 4));
    CHECK(single_range(run.extent, entry, entry + 8));
    CHECK(run.extent.reachable_instructions == 3);
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_jmp_self_loop() {
    g_case = "synthetic #16 jmp self";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0xEB, 0xFE});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 2));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_other_entry_normalization_and_invalid_window() {
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea target = ea(kTextRva + 0x10);
    pe.put_text(kTextRva, emit_e9(entry, target));
    pe.put_text_byte(kTextRva + 0x10, 0xC3);
    const auto image = pe.parse();
    {
        g_case = "synthetic #17 other entries normalize";
        const auto run = run_extent(image, entry,
                                    {entry, target, target, entry});
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(run.extent.tail_targets.size() == 1);
            CHECK(has_tail(run.extent, entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    g_case = "synthetic #17b invalid window begin==end";
    check_hard_failure(g_case, image, entry, {},
                       {{target, target}});
    g_case = "synthetic #17c invalid window begin>end";
    check_hard_failure(g_case, image, entry, {},
                       {{target + 4, target}});
    if (g_failures != before) {
        std::fprintf(stderr, "  (normalization/invalid-window case failed)\n");
    }
}

void check_unsupported_entry(const char* name, const std::vector<u8>& code,
                             const u32 expected_length) {
    g_case = name;
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, code);
    // Put a ret right after: an unsupported flow must NOT fall through to it.
    pe.put_text_byte(kTextRva + static_cast<u32>(code.size()), 0xC3);
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.error.empty());
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::UnsupportedControlFlow,
                  entry, 0));
    CHECK(single_range(run.extent, entry, entry + expected_length));
    CHECK(run.extent.tail_targets.empty());
    CHECK(run.extent.reachable_instructions == 1);
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_unsupported_flows() {
    check_unsupported_entry("synthetic #18 loop", {0xE2, 0xFE}, 2);
    check_unsupported_entry("synthetic #18 loope", {0xE1, 0x00}, 2);
    check_unsupported_entry("synthetic #18 loopne", {0xE0, 0x00}, 2);
    check_unsupported_entry("synthetic #19 jecxz", {0xE3, 0x00}, 2);
    check_unsupported_entry("synthetic #19 jcxz", {0x67, 0xE3, 0x00}, 3);
    check_unsupported_entry("synthetic #20 far call 9A",
                            {0x9A, 0x00, 0x10, 0x40, 0x00, 0x1B, 0x00}, 7);
    check_unsupported_entry("synthetic #20 far jmp EA",
                            {0xEA, 0x00, 0x10, 0x40, 0x00, 0x1B, 0x00}, 7);
    check_unsupported_entry("synthetic #20 far jmp FF /5",
                            {0xFF, 0x2D, 0x00, 0x20, 0x40, 0x00}, 6);
    check_unsupported_entry("synthetic #20 far call FF /3",
                            {0xFF, 0x1D, 0x00, 0x20, 0x40, 0x00}, 6);
    check_unsupported_entry("synthetic #21 retf CB", {0xCB}, 1);
    check_unsupported_entry("synthetic #21 retf imm CA",
                            {0xCA, 0x08, 0x00}, 3);
    check_unsupported_entry("synthetic #21 iret CF", {0xCF}, 1);
    check_unsupported_entry("synthetic #22 int3 CC", {0xCC}, 1);
    check_unsupported_entry("synthetic #22 int CD 03", {0xCD, 0x03}, 2);
    check_unsupported_entry("synthetic #22 int1 F1", {0xF1}, 1);
    check_unsupported_entry("synthetic #22 into CE", {0xCE}, 1);
    check_unsupported_entry("synthetic #22 ud2", {0x0F, 0x0B}, 2);
    check_unsupported_entry("synthetic #22 hlt", {0xF4}, 1);
    check_unsupported_entry("synthetic #22 syscall", {0x0F, 0x05}, 2);
    check_unsupported_entry("synthetic #22 sysenter", {0x0F, 0x34}, 2);
    check_unsupported_entry("synthetic #22 sysret", {0x0F, 0x07}, 2);
    // Review L1/L3: VTX category (VMCALL/VMLAUNCH/VMRESUME/VMXOFF), SYSTEM
    // VMMCALL, RTM and UINTR fail closed.
    check_unsupported_entry("synthetic #L1 vmcall", {0x0F, 0x01, 0xC1}, 3);
    check_unsupported_entry("synthetic #L1 vmlaunch", {0x0F, 0x01, 0xC2}, 3);
    check_unsupported_entry("synthetic #L1 vmresume", {0x0F, 0x01, 0xC3}, 3);
    check_unsupported_entry("synthetic #L1 vmxoff", {0x0F, 0x01, 0xC4}, 3);
    check_unsupported_entry("synthetic #L1 vmmcall", {0x0F, 0x01, 0xD9}, 3);
    check_unsupported_entry("synthetic #L3 xbegin",
                            {0xC7, 0xF8, 0x00, 0x00, 0x00, 0x00}, 6);
    check_unsupported_entry("synthetic #L3 xabort", {0xC6, 0xF8, 0x00}, 3);
    check_unsupported_entry("synthetic #L3 xend", {0x0F, 0x01, 0xD5}, 3);
    // Entry unsupported flow is success + gap, not a hard failure (#33).
    check_unsupported_entry("synthetic #33 entry unsupported loop",
                            {0xE2, 0xFE}, 2);
}

void case_none_flow_unclassified() {
    const int before = g_failures;
    {
        g_case = "synthetic #23 setne falls through";
        PeBuilder pe;
        pe.put_text(kTextRva, {0x0F, 0x95, 0xC0, 0xC3});
        const auto image = pe.parse();
        const guest_ea entry = ea(kTextRva);
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(single_range(run.extent, entry, entry + 4));
        }
    }
    {
        g_case = "synthetic #23 imul falls through";
        PeBuilder pe;
        pe.put_text(kTextRva, {0x0F, 0xAF, 0xC0, 0xC3});
        const auto image = pe.parse();
        const guest_ea entry = ea(kTextRva);
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(single_range(run.extent, entry, entry + 4));
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (none-flow case failed)\n");
    }
}

void case_indirect_call_fallthrough() {
    g_case = "synthetic #24 indirect call falls through";
    const int before = g_failures;
    PeBuilder pe;
    pe.put_text(kTextRva, {0xFF, 0xD0, 0xC3});
    const auto image = pe.parse();
    const guest_ea entry = ea(kTextRva);
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(single_range(run.extent, entry, entry + 3));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_jcc_to_other_entry() {
    g_case = "synthetic #25 jcc target other entry";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea other_entry = entry + 5;  // je +3 -> next+3
    pe.put_text(kTextRva, {0x74, 0x03, 0xC3, 0xCC, 0xCC, 0xC3});
    const auto image = pe.parse();
    const auto run = run_extent(image, entry, {other_entry});
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(
        run.extent,
        codegen::FunctionExtentGapKind::ConditionalBranchToOtherFunction,
        entry, other_entry));
    CHECK(single_range(run.extent, entry, entry + 3));
    CHECK(run.extent.tail_targets.empty());
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_fallthrough_into_other_entry() {
    g_case = "synthetic #26 fallthrough other entry";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    pe.put_text(kTextRva, {0x90, 0xC3});
    const auto image = pe.parse();
    const auto run = run_extent(image, entry, {entry + 1});
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::FallthroughIntoOtherFunction,
                  entry, entry + 1));
    CHECK(single_range(run.extent, entry, entry + 1));
    CHECK(run.extent.tail_targets.empty());
    CHECK(run.extent.reachable_instructions == 1);
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_target_before_entry() {
    const int before = g_failures;
    PeConfig config;
    config.entry_rva = 0x1010;
    PeBuilder pe(config);
    const guest_ea entry = ea(0x1010);
    const guest_ea lower = ea(kTextRva);
    pe.put_text_byte(kTextRva, 0xC3);
    pe.put_text(0x1010, emit_e9(entry, lower));
    const auto image = pe.parse();
    {
        g_case = "synthetic #27a lower target is a tail";
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(has_tail(run.extent, entry, lower));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #27b lower other entry is tail";
        const auto run = run_extent(image, entry, {lower});
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
            CHECK(has_tail(run.extent, entry, lower));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (target-before-entry case failed)\n");
    }
}

void case_tail_target_overlaps_instruction() {
    g_case = "synthetic #28 tail target inside instruction";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea inside = entry + 2;  // jmp self target inside its own 5 bytes
    pe.put_text(kTextRva, emit_e9(entry, inside));
    const auto image = pe.parse();
    const auto run = run_extent(image, entry, {inside});
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::OverlappingInstruction,
                  entry, inside));
    CHECK(single_range(run.extent, entry, entry + 5));
    CHECK(run.extent.tail_targets.empty());
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_tail_target_crossed_by_later_instruction() {
    g_case = "synthetic #28b tail crossed by later instruction";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea other = ea(kTextRva + 0x10);
    // 0x401000: je +5 -> 0x401007
    // 0x401002: jmp 0x401010 (other entry; tail recorded here first)
    // 0x401007: jmp 0x401030
    // 0x401009: 9-byte mov eax,1 (0x2E prefixes) spanning 0x401010
    // 0x401012: ret
    // 0x401030: jmp 0x401009 (decoded after the tail was recorded)
    pe.put_text(kTextRva, {0x74, 0x05});
    pe.put_text(kTextRva + 2, emit_e9(ea(kTextRva + 2), other));
    pe.put_text(kTextRva + 7, {0xEB, 0x27});
    pe.put_text(kTextRva + 9,
                {0x2E, 0x2E, 0x2E, 0x2E, 0xB8, 0x01, 0x00, 0x00, 0x00});
    pe.put_text_byte(kTextRva + 0x12, 0xC3);
    pe.put_text(kTextRva + 0x30,
                emit_e9(ea(kTextRva + 0x30), ea(kTextRva + 9)));
    const auto image = pe.parse();
    const auto run = run_extent(image, entry, {other});
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.complete == run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.empty());
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::OverlappingInstruction,
                  ea(kTextRva + 2), other));
    // The crossing 9-byte mov necessarily covers the other-entry byte; the
    // other entry is no longer silently recorded as a tail target.
    CHECK(run.extent.normal_ranges.size() == 2);
    if (run.extent.normal_ranges.size() == 2) {
        CHECK(run.extent.normal_ranges[0].begin == entry);
        CHECK(run.extent.normal_ranges[0].end == entry + 0x13);
        CHECK(run.extent.normal_ranges[1].begin == ea(kTextRva + 0x30));
        CHECK(run.extent.normal_ranges[1].end == ea(kTextRva + 0x35));
    }
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_decode_gap_min_site() {
    g_case = "synthetic #34b multi-edge decode gap min site";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea failing = ea(kTextRva + 5);
    // entry -> 0x401030 (je to failing target + fallthrough 0x401032)
    // 0x401032: jmp 0x401010
    // 0x401010: jmp 0x401005 (failing target; smaller incoming site discovered
    // later, after the target already failed from 0x401030)
    pe.put_text(kTextRva, emit_e9(entry, ea(kTextRva + 0x30)));
    pe.put_text(kTextRva + 5, {0xFE, 0xFF});
    pe.put_text(kTextRva + 0x10,
                emit_e9(ea(kTextRva + 0x10), ea(kTextRva + 5)));
    pe.put_text(kTextRva + 0x30, {0x74, 0xD3});  // je 0x401005
    pe.put_text(kTextRva + 0x32,
                emit_e9(ea(kTextRva + 0x32), ea(kTextRva + 0x10)));
    const auto image = pe.parse();
    const auto run = run_extent(image, entry);
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.tail_targets.empty());
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::DecodeFailed,
                  ea(kTextRva + 0x10), failing));
    CHECK(run.extent.normal_ranges.size() == 3);
    if (run.extent.normal_ranges.size() == 3) {
        CHECK(run.extent.normal_ranges[0].begin == entry);
        CHECK(run.extent.normal_ranges[0].end == entry + 5);
        CHECK(run.extent.normal_ranges[1].begin == ea(kTextRva + 0x10));
        CHECK(run.extent.normal_ranges[1].end == ea(kTextRva + 0x15));
        CHECK(run.extent.normal_ranges[2].begin == ea(kTextRva + 0x30));
        CHECK(run.extent.normal_ranges[2].end == ea(kTextRva + 0x37));
    }
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_multiple_tail_sites() {
    g_case = "synthetic #29 multiple jmp sites same tail";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea target = ea(kTextRva + 0x20);
    pe.put_text(kTextRva, {0x85, 0xC0, 0x74, 0x05});
    pe.put_text(kTextRva + 4, emit_e9(ea(kTextRva + 4), target));
    pe.put_text(kTextRva + 9, emit_e9(ea(kTextRva + 9), target));
    const auto image = pe.parse();
    const auto run = run_extent(image, entry, {target});
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(run.extent.complete);
    CHECK(run.extent.gaps.empty());
    CHECK(run.extent.tail_targets.size() == 2);
    CHECK(has_tail(run.extent, ea(kTextRva + 4), target));
    CHECK(has_tail(run.extent, ea(kTextRva + 9), target));
    if (run.extent.tail_targets.size() == 2) {
        CHECK(run.extent.tail_targets[0].site_ea == ea(kTextRva + 4));
        CHECK(run.extent.tail_targets[1].site_ea == ea(kTextRva + 9));
    }
    CHECK(single_range(run.extent, entry, entry + 14));
    if (g_failures != before) dump_extent(g_case, run.extent);
}

void case_vsize_greater_than_raw_size() {
    const int before = g_failures;
    PeConfig config;
    config.text_vsize = 0x100;
    config.text_raw_size = 0x40;
    {
        g_case = "synthetic #30a target in vsize beyond raw";
        PeBuilder pe(config);
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = ea(kTextRva + 0x50);
        pe.put_text(kTextRva, emit_e9(entry, target));
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::TargetNotExecutable,
                          entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #30b truncated target at raw end";
        PeBuilder pe(config);
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = ea(kTextRva + 0x3E);
        pe.put_text(kTextRva, emit_e9(entry, target));
        pe.put_text(0x103E, {0xE9, 0x00});  // E9 needs 5 bytes; only 2 available
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::DecodeFailed, entry,
                          target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #30c fallthrough past raw-backed end";
        PeConfig entry_config = config;
        entry_config.entry_rva = 0x103F;
        PeBuilder pe(entry_config);
        const guest_ea entry = ea(0x103F);
        pe.put_text_byte(0x103F, 0x90);
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(
                run.extent,
                codegen::FunctionExtentGapKind::FallthroughNotExecutable,
                entry, entry + 1));
            CHECK(single_range(run.extent, entry, entry + 1));
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (vsize>raw_size case failed)\n");
    }
}

void case_raw_size_greater_than_vsize() {
    const int before = g_failures;
    PeConfig config;
    config.text_vsize = 0x40;
    config.text_raw_size = 0x100;
    {
        g_case = "synthetic #L3a branch target in raw beyond vsize";
        PeBuilder pe(config);
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = ea(kTextRva + 0x50);
        pe.put_text(kTextRva, emit_e9(entry, target));
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(run.extent,
                          codegen::FunctionExtentGapKind::TargetNotExecutable,
                          entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
        }
    }
    {
        g_case = "synthetic #L3b fallthrough into raw beyond vsize";
        PeConfig entry_config = config;
        entry_config.entry_rva = 0x103F;
        PeBuilder pe(entry_config);
        const guest_ea entry = ea(0x103F);
        pe.put_text_byte(0x103F, 0x90);
        // Raw-backed file bytes beyond VirtualSize are not mapped.
        pe.put_text_byte(0x1040, 0xC3);
        const auto image = pe.parse();
        const auto run = run_extent(image, entry);
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(
                run.extent,
                codegen::FunctionExtentGapKind::FallthroughNotExecutable,
                entry, entry + 1));
            CHECK(single_range(run.extent, entry, entry + 1));
        }
    }
    {
        g_case = "synthetic #L3c entry in raw beyond vsize hard failure";
        PeBuilder pe(config);
        check_hard_failure(g_case, pe.parse(), ea(kTextRva + 0x50));
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (raw_size>vsize case failed)\n");
    }
}

void case_windows_remaining() {
    const int before = g_failures;
    {
        g_case = "synthetic #31a entry in window hard failure";
        PeBuilder pe;
        pe.put_text(kTextRva, {0x90, 0xC3});
        const auto image = pe.parse();
        const guest_ea entry = ea(kTextRva);
        check_hard_failure(g_case, image, entry, {},
                           {{entry, entry + 2}});
    }
    {
        g_case = "synthetic #31b tail target in window";
        PeBuilder pe;
        const guest_ea entry = ea(kTextRva);
        const guest_ea target = ea(kTextRva + 0x10);
        pe.put_text(kTextRva, emit_e9(entry, target));
        pe.put_text_byte(kTextRva + 0x10, 0xC3);
        const auto image = pe.parse();
        const auto run = run_extent(image, entry, {target},
                                    {{target, target + 1}});
        CHECK(run.returned);
        if (run.returned) {
            print_extent(g_case, run.extent);
            check_extent_invariants(run.extent, image, entry, kModule);
            CHECK(!run.extent.complete);
            CHECK(run.extent.gaps.size() == 1);
            CHECK(has_gap(
                run.extent,
                codegen::FunctionExtentGapKind::EdgeIntoNonNormalWindow,
                entry, target));
            CHECK(single_range(run.extent, entry, entry + 5));
            CHECK(run.extent.tail_targets.empty());
        }
    }
    if (g_failures != before) {
        std::fprintf(stderr, "  (windows-remaining case failed)\n");
    }
}

void case_non_executable_tail_entry() {
    g_case = "synthetic #32 non-exec other entry";
    const int before = g_failures;
    PeBuilder pe;
    const guest_ea entry = ea(kTextRva);
    const guest_ea target = ea(kRdataRva);
    pe.put_text(kTextRva, emit_e9(entry, target));
    const auto image = pe.parse();
    const auto run = run_extent(image, entry, {target});
    CHECK(run.returned);
    if (!run.returned) {
        dump_extent(g_case, run.extent);
        return;
    }
    print_extent(g_case, run.extent);
    check_extent_invariants(run.extent, image, entry, kModule);
    CHECK(!run.extent.complete);
    CHECK(run.extent.gaps.size() == 1);
    CHECK(has_gap(run.extent,
                  codegen::FunctionExtentGapKind::TargetNotExecutable, entry,
                  target));
    CHECK(single_range(run.extent, entry, entry + 5));
    CHECK(run.extent.tail_targets.empty());
    if (g_failures != before) dump_extent(g_case, run.extent);
}

// ---------------------------------------------------------------------------
// Flow field assertions (#35).

void check_flow(const char* name, const std::vector<u8>& bytes,
                const codegen::FlowClass expected_flow,
                const codegen::Op expected_op,
                const char* expected_mnemonic = nullptr) {
    g_case = name;
    const auto result = codegen::decode_instruction(
        std::span<const u8>(bytes.data(), bytes.size()), ea(kTextRva));
    CHECK(result.ok());
    if (!result.ok()) {
        if (result.error) {
            std::fprintf(stderr, "  decode failed: %s\n",
                         result.error->reason.c_str());
        }
        return;
    }
    const codegen::DecodedInsn& insn = *result.insn;
    CHECK(insn.flow == expected_flow);
    CHECK(insn.op == expected_op);
    if (expected_mnemonic != nullptr) {
        CHECK(insn.mnemonic == expected_mnemonic);
    }
    switch (expected_flow) {
        case codegen::FlowClass::Call:
            CHECK(insn.op == codegen::Op::Call);
            break;
        case codegen::FlowClass::Jump:
            CHECK(insn.op == codegen::Op::Jmp);
            break;
        case codegen::FlowClass::Conditional:
            CHECK(insn.op == codegen::Op::Jcc);
            break;
        case codegen::FlowClass::Return:
            CHECK(insn.op == codegen::Op::Ret);
            break;
        default:
            break;
    }
}

void case_flow_fields() {
    const int before = g_failures;
    check_flow("flow near call rel32", {0xE8, 0x00, 0x00, 0x00, 0x00},
               codegen::FlowClass::Call, codegen::Op::Call, "call");
    check_flow("flow near call eax", {0xFF, 0xD0}, codegen::FlowClass::Call,
               codegen::Op::Call, "call");
    check_flow("flow near jmp rel32", {0xE9, 0x00, 0x00, 0x00, 0x00},
               codegen::FlowClass::Jump, codegen::Op::Jmp, "jmp");
    check_flow("flow near jmp short", {0xEB, 0x00}, codegen::FlowClass::Jump,
               codegen::Op::Jmp, "jmp");
    check_flow("flow near jmp eax", {0xFF, 0xE0}, codegen::FlowClass::Jump,
               codegen::Op::Jmp, "jmp");
    check_flow("flow jcc", {0x74, 0x00}, codegen::FlowClass::Conditional,
               codegen::Op::Jcc);
    check_flow("flow ret", {0xC3}, codegen::FlowClass::Return,
               codegen::Op::Ret, "ret");
    check_flow("flow ret imm", {0xC2, 0x10, 0x00}, codegen::FlowClass::Return,
               codegen::Op::Ret, "ret");
    check_flow("flow loop", {0xE2, 0xFE},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "loop");
    check_flow("flow loope", {0xE1, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "loope");
    check_flow("flow loopne", {0xE0, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "loopne");
    check_flow("flow jecxz", {0xE3, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "jecxz");
    check_flow("flow jcxz", {0x67, 0xE3, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "jcxz");
    check_flow("flow far call", {0x9A, 0x00, 0x10, 0x40, 0x00, 0x1B, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Call, "call");
    check_flow("flow far jmp", {0xEA, 0x00, 0x10, 0x40, 0x00, 0x1B, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Jmp, "jmp");
    check_flow("flow far jmp FF /5", {0xFF, 0x2D, 0x00, 0x20, 0x40, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Jmp, "jmp");
    check_flow("flow far call FF /3", {0xFF, 0x1D, 0x00, 0x20, 0x40, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Call, "call");
    check_flow("flow retf", {0xCB}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "ret");
    check_flow("flow retf imm", {0xCA, 0x08, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "ret");
    check_flow("flow iret", {0xCF}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified);
    check_flow("flow int3", {0xCC}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "int3");
    check_flow("flow int", {0xCD, 0x03}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "int");
    check_flow("flow int1", {0xF1}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "int1");
    check_flow("flow into", {0xCE}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "into");
    check_flow("flow ud2", {0x0F, 0x0B}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "ud2");
    check_flow("flow hlt", {0xF4}, codegen::FlowClass::Unsupported,
               codegen::Op::Unclassified, "hlt");
    check_flow("flow syscall", {0x0F, 0x05},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "syscall");
    check_flow("flow sysenter", {0x0F, 0x34},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "sysenter");
    check_flow("flow sysret", {0x0F, 0x07},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "sysret");
    check_flow("flow vmcall", {0x0F, 0x01, 0xC1},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "vmcall");
    check_flow("flow vmlaunch", {0x0F, 0x01, 0xC2},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "vmlaunch");
    check_flow("flow vmresume", {0x0F, 0x01, 0xC3},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "vmresume");
    check_flow("flow vmxoff", {0x0F, 0x01, 0xC4},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "vmxoff");
    check_flow("flow vmmcall", {0x0F, 0x01, 0xD9},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "vmmcall");
    check_flow("flow xbegin", {0xC7, 0xF8, 0x00, 0x00, 0x00, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "xbegin");
    check_flow("flow xabort", {0xC6, 0xF8, 0x00},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "xabort");
    check_flow("flow xend", {0x0F, 0x01, 0xD5},
               codegen::FlowClass::Unsupported, codegen::Op::Unclassified,
               "xend");
    // UIRET (F3 0F 01 EC) is not decodable by Zydis in LEGACY_32 (invalid
    // encoding), so there is no legacy-32 flow assertion for the UINTR path.
    // SETcc is normalized to Op::Setcc but is not a control transfer: the
    // decoded condition must not turn it into a CFG branch.
    check_flow("flow setne", {0x0F, 0x95, 0xC0},
               codegen::FlowClass::None, codegen::Op::Setcc);
    check_flow("flow imul", {0x0F, 0xAF, 0xC0}, codegen::FlowClass::None,
               codegen::Op::Unclassified);
    if (g_failures != before) {
        std::fprintf(stderr, "  (flow-field case failed)\n");
    }
}

// ---------------------------------------------------------------------------
// Real AGE asset branch (§3.2): generic structural invariants only.

constexpr guest_ea kStartupTmainEa = 0x004EDA71u;
constexpr guest_ea kStartupWinMainEa = 0x004BA890u;
constexpr const char* kExportRootName = "_GetClassObject@4";

void print_real_extent(const char* tag,
                       const codegen::FunctionExtent& extent) {
    std::printf("[extent-real] %-12s entry=0x%08X complete=%d ranges=%zu "
                "tails=%zu gaps=%zu insns=%zu\n",
                tag, static_cast<unsigned>(extent.entry_ea),
                extent.complete ? 1 : 0, extent.normal_ranges.size(),
                extent.tail_targets.size(), extent.gaps.size(),
                extent.reachable_instructions);
    for (const auto& range : extent.normal_ranges) {
        std::printf("[extent-real] %-12s range [0x%08X, 0x%08X)\n", tag,
                    static_cast<unsigned>(range.begin),
                    static_cast<unsigned>(range.end));
    }
    for (const auto& tail : extent.tail_targets) {
        std::printf("[extent-real] %-12s tail site=0x%08X target=0x%08X\n",
                    tag, static_cast<unsigned>(tail.site_ea),
                    static_cast<unsigned>(tail.target_ea));
    }
    for (const auto& gap : extent.gaps) {
        std::printf("[extent-real] %-12s gap kind=%u site=0x%08X "
                    "target=0x%08X\n",
                    tag, static_cast<unsigned>(gap.kind),
                    static_cast<unsigned>(gap.site_ea),
                    static_cast<unsigned>(gap.target_ea));
    }
}

void test_real_asset(const std::string& asset) {
    g_case = "real asset";
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[extent-real] asset=%s loaded=%s error='%s'\n", asset.c_str(),
                loaded ? "yes" : "no", error.c_str());
    CHECK(loaded);
    if (!loaded) {
        return;
    }
    const guest_ea entry_ea = image.image_base + image.entry_rva;
    std::printf("[extent-real] image_base=0x%08X entry_rva=0x%08X "
                "entry_ea=0x%08X sections=%zu exports=%zu\n",
                static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.entry_rva),
                static_cast<unsigned>(entry_ea), image.sections.size(),
                image.exports.size());

    const loader::ExportDesc* export_root = nullptr;
    for (const auto& export_desc : image.exports) {
        if (export_desc.name == kExportRootName) {
            export_root = &export_desc;
            break;
        }
    }
    CHECK(export_root != nullptr);
    if (export_root == nullptr) {
        return;
    }
    const guest_ea export_root_ea = image.image_base + export_root->rva;
    std::printf("[extent-real] export_root name='%s' ea=0x%08X\n",
                export_root->name.c_str(),
                static_cast<unsigned>(export_root_ea));

    struct Target {
        const char* tag;
        guest_ea address;
        std::vector<guest_ea> others;
        bool require_complete;
    };
    const std::vector<Target> targets = {
        {"entry", entry_ea, {kStartupTmainEa, kStartupWinMainEa}, true},
        {"tmain", kStartupTmainEa, {entry_ea, kStartupWinMainEa}, true},
        {"winmain", kStartupWinMainEa, {entry_ea, kStartupTmainEa}, true},
        {"exportroot", export_root_ea,
         {entry_ea, kStartupTmainEa, kStartupWinMainEa}, false},
    };

    std::vector<std::vector<abi::CodeRange>> startup_ranges;
    for (const Target& target : targets) {
        g_case = "real asset target";
        const int before = g_failures;
        const auto run =
            run_extent(image, target.address, target.others, {});
        CHECK(run.returned);
        if (!run.returned) {
            std::fprintf(stderr, "  target=%s ea=0x%08X error='%s'\n",
                         target.tag, static_cast<unsigned>(target.address),
                         run.error.c_str());
            continue;
        }
        CHECK(run.error.empty());
        print_real_extent(target.tag, run.extent);
        check_extent_invariants(run.extent, image, target.address, kModule);
        CHECK(run.extent.complete == run.extent.gaps.empty());
        if (target.require_complete) {
            CHECK(run.extent.complete);
            CHECK(run.extent.gaps.empty());
        }
        if (g_failures != before) {
            dump_extent(target.tag, run.extent);
        }
        const bool is_entry = std::strcmp(target.tag, "entry") == 0;
        const bool is_startup =
            is_entry || std::strcmp(target.tag, "tmain") == 0 ||
            std::strcmp(target.tag, "winmain") == 0;
        if (is_startup) {
            startup_ranges.push_back(run.extent.normal_ranges);
        }
        if (is_entry) {
            // Relationship: the entry extent must not include tmain's EA.
            CHECK(!ea_in_ranges(run.extent.normal_ranges, kStartupTmainEa));
        }
    }
    CHECK(startup_ranges.size() == 3);
    if (startup_ranges.size() == 3) {
        CHECK(!ranges_overlap(startup_ranges[0], startup_ranges[1]));
        CHECK(!ranges_overlap(startup_ranges[0], startup_ranges[2]));
        CHECK(!ranges_overlap(startup_ranges[1], startup_ranges[2]));
    }
}

void test_synthetic() {
    case_mov_ret();
    case_branch_arms();
    case_loop_back_edge();
    case_call_fallthrough();
    case_tail_and_non_tail_jmp();
    case_indirect_jmp();
    case_call_int3_padding();
    case_target_not_executable();
    case_decode_failed_successor();
    case_entry_decode_failure_and_null_out();
    case_entry_hard_failures();
    case_hole_and_window_hole();
    case_fallthrough_into_window();
    case_branch_into_window();
    case_overlapping_target_worklist_order();
    case_jmp_self_loop();
    case_other_entry_normalization_and_invalid_window();
    case_unsupported_flows();
    case_none_flow_unclassified();
    case_indirect_call_fallthrough();
    case_jcc_to_other_entry();
    case_fallthrough_into_other_entry();
    case_target_before_entry();
    case_tail_target_overlaps_instruction();
    case_tail_target_crossed_by_later_instruction();
    case_decode_gap_min_site();
    case_multiple_tail_sites();
    case_vsize_greater_than_raw_size();
    case_raw_size_greater_than_vsize();
    case_windows_remaining();
    case_non_executable_tail_entry();
    case_flow_fields();
}

}  // namespace

int main(const int argc, char** argv) {
    test_synthetic();
    if (argc > 1) {
        test_real_asset(argv[1]);
    }
    std::printf("[function-extent] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
