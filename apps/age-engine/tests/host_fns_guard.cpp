// Host-implemented CRT functions guard: executes the real host_override
// guest_fn_* definitions for _memset (0x004E7400), _memcpy (0x004E74B0),
// _memcpy_0 (0x004E78E0) and _itoa_s (0x004E8D8C) through the real
// MemoryArena. Covers n == 0 (returns dst without touching memory),
// overlapping copies in both directions (memmove semantics), a copy/fill
// across a page boundary, memset's low-byte conversion, return dst, and
// MSVC _itoa_s digits/sign/radix/ERANGE/EINVAL contracts.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"
#include "runtime/address_layout.h"
#include "runtime/dynamic_dispatch.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/vfs.h"
#include "runtime/win32/kernel32_cp932.h"
#include "win32_com_thunks.hpp"
#include "win32_dynamic_exports.hpp"
#include "win32_shims.hpp"

namespace {

using age::runtime::MemoryArena;
using age::runtime::ProcessState;
using age::runtime::ThreadActivation;

int g_failures = 0;

void check(bool condition, const char* label) {
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s\n", label);
}

std::uint8_t read_byte(ProcessState& process, std::uint32_t address) {
    const auto value = process.memory().rd8(address);
    check(value.has_value(), "read_byte: committed address");
    return value.has_value() ? *value : 0u;
}

void write_byte(ProcessState& process, std::uint32_t address,
                std::uint8_t value) {
    check(process.memory().wr8(address, value), "write_byte: write succeeds");
}

void write_bytes(ProcessState& process, std::uint32_t address,
                 const char* text, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        write_byte(process, static_cast<std::uint32_t>(address + i),
                   static_cast<std::uint8_t>(text[i]));
    }
}

void write_u16(ProcessState& process, std::uint32_t address,
               std::uint16_t value) {
    check(process.memory().wr16(address, value), "write_u16: write succeeds");
}

std::uint16_t read_u16(ProcessState& process, std::uint32_t address) {
    const auto value = process.memory().rd16(address);
    check(value.has_value(), "read_u16: committed address");
    return value.has_value() ? *value : 0u;
}

void write_u32(ProcessState& process, std::uint32_t address,
               std::uint32_t value) {
    check(process.memory().wr32(address, value), "write_u32: write succeeds");
}

void fill_bytes(ProcessState& process, std::uint32_t address, std::uint32_t n,
                std::uint8_t value) {
    for (std::uint32_t i = 0; i < n; ++i) {
        write_byte(process, address + i, value);
    }
}

bool bytes_are(ProcessState& process, std::uint32_t address, const char* text,
               std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        if (read_byte(process, static_cast<std::uint32_t>(address + i)) !=
            static_cast<std::uint8_t>(text[i])) {
            return false;
        }
    }
    return true;
}

bool bytes_filled(ProcessState& process, std::uint32_t address,
                  std::uint8_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        if (read_byte(process, static_cast<std::uint32_t>(address + i)) !=
            value) {
            return false;
        }
    }
    return true;
}

void guard_memcpy_impl(const char* name, std::uint32_t (*fn)(std::uint32_t,
                                                             std::uint32_t,
                                                             std::uint32_t),
                       ProcessState& process, std::uint32_t base) {
    const std::uint32_t src = base + 0x200u;
    const std::uint32_t dst = base + 0x300u;
    for (std::uint32_t i = 0; i < 0x40u; ++i) {
        write_byte(process, src + i, static_cast<std::uint8_t>(i * 3u + 1u));
        write_byte(process, dst + i, 0xEEu);
    }
    write_byte(process, dst - 1u, 0xEEu);
    write_byte(process, dst + 0x40u, 0xEEu);
    const std::uint32_t result = fn(dst, src, 0x40u);
    check(result == dst, name);
    bool copied = true;
    for (std::uint32_t i = 0; i < 0x40u; ++i) {
        if (read_byte(process, dst + i) !=
            static_cast<std::uint8_t>(i * 3u + 1u)) {
            copied = false;
            break;
        }
    }
    check(copied, "copy: exact bytes");
    check(read_byte(process, dst - 1u) == 0xEEu &&
              read_byte(process, dst + 0x40u) == 0xEEu,
          "copy: sentinels outside [dst, dst + n) untouched");
    check(read_byte(process, src) == 1u &&
              read_byte(process, src + 0x3Fu) ==
                  static_cast<std::uint8_t>(0x3Fu * 3u + 1u),
          "copy: source unchanged");

    // n == 0 returns dst even when the pointer values name no guest memory.
    const std::string n0_label =
        std::string(name) + ": n == 0 returns dst (invalid pointers untouched)";
    check(fn(0xFFFFFFFFu, 0u, 0u) == 0xFFFFFFFFu, n0_label.c_str());
    write_byte(process, dst, 0x77u);
    check(fn(dst, src, 0u) == dst && read_byte(process, dst) == 0x77u,
          "copy: n == 0 leaves the destination byte unchanged");

    // Overlapping copy, destination above source (memmove forward case).
    const std::uint32_t buf = base + 0x400u;
    write_bytes(process, buf, "0123456789", 10u);
    check(fn(buf + 2u, buf, 6u) == buf + 2u,
          "copy: overlapping forward returns dst");
    check(bytes_are(process, buf, "0101234589", 10u),
          "copy: overlapping forward is memmove-correct");

    // Overlapping copy, destination below source (memmove backward case).
    write_bytes(process, buf, "0123456789", 10u);
    check(fn(buf, buf + 2u, 6u) == buf,
          "copy: overlapping backward returns dst");
    check(bytes_are(process, buf, "2345676789", 10u),
          "copy: overlapping backward is memmove-correct");

    // Copy across the boundary between two committed guest pages.
    const std::uint32_t page_edge = base + 0x1000u - 4u;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        write_byte(process, src + i, static_cast<std::uint8_t>(0xA0u + i));
    }
    check(fn(page_edge, src, 8u) == page_edge,
          "copy: page-boundary copy returns dst");
    bool crossing = true;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        if (read_byte(process, page_edge + i) !=
            static_cast<std::uint8_t>(0xA0u + i)) {
            crossing = false;
            break;
        }
    }
    check(crossing, "copy: page-boundary copy crosses into the next page");
}

void guard_strlen(ProcessState& process, std::uint32_t base) {
    using age::generated::guest_fn_004F4620;
    const std::uint32_t buf = base + 0xA00u;

    // Empty string: the NUL at the start is still readable and returns 0.
    write_byte(process, buf, 0u);
    check(guest_fn_004F4620(buf) == 0u, "strlen: empty string returns 0");

    // Scan length covers alignments 0..3, exercising the original's byte-wise
    // prologue / aligned 4-byte loop boundaries.
    for (std::uint32_t align = 0u; align < 4u; ++align) {
        const std::uint32_t s = buf + align;
        write_bytes(process, s, "hello", 5u);
        write_byte(process, s + 5u, 0u);
        check(guest_fn_004F4620(s) == 5u,
              "strlen: returns length for each alignment");
    }

    // Embedded NUL: scanning stops at the first NUL; bytes behind it are
    // never part of the length.
    write_bytes(process, buf, "abc", 3u);
    write_byte(process, buf + 3u, 0u);
    write_bytes(process, buf + 4u, "defgh", 5u);
    check(guest_fn_004F4620(buf) == 3u,
          "strlen: stops at the first NUL, ignoring trailing bytes");

    // String spanning two committed guest pages, with the NUL in the second.
    const std::uint32_t edge = base + 0x1000u - 2u;
    write_bytes(process, edge, "xy", 2u);
    write_byte(process, edge + 2u, 'z');
    write_byte(process, edge + 3u, 0u);
    write_byte(process, edge + 4u, 0xCCu);
    check(guest_fn_004F4620(edge) == 3u,
          "strlen: scans across a page boundary");

    // NUL as the last byte of the first page: no read into the next page is
    // needed for the result and the untouched sentinel stays intact.
    const std::uint32_t last = base + 0x1000u - 1u;
    write_bytes(process, last - 3u, "abc", 3u);
    write_byte(process, last, 0u);
    write_byte(process, last + 1u, 0xCCu);
    check(guest_fn_004F4620(last - 3u) == 3u &&
              read_byte(process, last) == 0u &&
              read_byte(process, last + 1u) == 0xCCu,
          "strlen: NUL on the page edge stops exactly there");
}

// __initterm_e (0x004EE130) guard: host walks 4-byte slots in
// [pfbegin, pfend), skips null slots, calls each non-null `u32 (void)` entry
// and returns the first non-zero result.  0x0050FC0C is a generated guest
// function with that exact signature whose body returns 2 without touching
// memory.
void guard_initterm_e(ProcessState& process, std::uint32_t base) {
    using age::generated::guest_fn_004EE130;

    // Empty intervals return 0 without touching any guest pointer slot.
    check(guest_fn_004EE130(0u, 0u) == 0u,
          "initterm_e: equal-begin-end at 0 returns 0");
    check(guest_fn_004EE130(base + 0xC00u, base + 0xC00u) == 0u,
          "initterm_e: empty interval returns 0");
    check(guest_fn_004EE130(0xFFFFFFFFu, 0xFFFFFFFFu) == 0u,
          "initterm_e: empty interval at an unmapped address returns 0");

    const std::uint32_t table = base + 0xC00u;
    write_u32(process, table, 0u);
    write_u32(process, table + 4u, 0u);
    write_u32(process, table + 8u, 0u);
    check(guest_fn_004EE130(table, table + 12u) == 0u,
          "initterm_e: NULL entries are skipped and return 0");

    // A leading NULL is skipped, then the 0x0050FC0C entry is called and its
    // return value (2) becomes the result.
    write_u32(process, table, 0u);
    write_u32(process, table + 4u, 0x0050FC0Cu);
    check(guest_fn_004EE130(table, table + 8u) == 2u,
          "initterm_e: skips NULL and calls the non-NULL u32(void) guest fn");

    // The loop must stop after the first non-zero result: the second slot is
    // not a generated entry and resolve_fn would abort if it were reached.
    write_u32(process, table, 0x0050FC0Cu);
    write_u32(process, table + 4u, 0xDEADBEEFu);
    check(guest_fn_004EE130(table, table + 8u) == 2u,
          "initterm_e: stops at the first non-zero result");
}

// Byte-faithful __IsNonwritableInCurrentImage (0x00505240) guard.  The
// original instructions at 0x005052A7..0x005052AD are
//   mov eax, [eax+0x24] ; shr eax, 0x1F ; mov eax, 1
// so a matching section returns 1 regardless of IMAGE_SCN_MEM_WRITE.  The
// synthetic PE32 image below has a read-only .rdata (0x40000040) and a
// writable .data (0xC0000040); both must return 1, while addresses outside
// every section and malformed/unmapped images return 0 without faulting.
void guard_is_nonwritable_in_current_image(ProcessState& process) {
    using age::runtime::MemoryProtection;
    constexpr std::uint32_t kImageBase = age::runtime::layout::kImageBase;
    constexpr std::uint32_t kImageBytes = 0x2000u;
    constexpr std::uint32_t kPeOffset = 0x80u;
    constexpr std::uint32_t kOptionalSize = 0xE0u;
    constexpr std::uint32_t kSectionTable = kPeOffset + 0x18u + kOptionalSize;

    struct Section {
        const char* name;
        std::uint32_t virtual_size;
        std::uint32_t virtual_address;
        std::uint32_t characteristics;
    };
    constexpr Section sections[] = {
        {".text", 0x2000u, 0x1000u, 0x60000020u},
        {".rdata", 0x0800u, 0x3000u, 0x40000040u},
        {".data", 0x1000u, 0x4000u, 0xC0000040u},
    };

    std::vector<std::uint8_t> image(kImageBytes, 0u);
    const auto put16 = [&](std::uint32_t offset, std::uint16_t value) {
        image[offset] = static_cast<std::uint8_t>(value & 0xFFu);
        image[offset + 1u] =
            static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    };
    const auto put32 = [&](std::uint32_t offset, std::uint32_t value) {
        for (std::uint32_t i = 0; i < 4u; ++i) {
            image[offset + i] = static_cast<std::uint8_t>(
                (value >> (8u * i)) & 0xFFu);
        }
    };
    put16(0x00u, 0x5A4Du);          // DOS signature "MZ"
    put32(0x3Cu, kPeOffset);        // e_lfanew
    put32(kPeOffset, 0x00004550u);  // "PE\0\0"
    put16(kPeOffset + 4u, 0x014Cu); // Machine = IMAGE_FILE_MACHINE_I386
    put16(kPeOffset + 6u, 3u);      // NumberOfSections
    put16(kPeOffset + 0x14u, kOptionalSize);
    put16(kPeOffset + 0x18u, 0x010Bu); // OptionalHeader.Magic = PE32
    for (std::uint32_t i = 0; i < 3u; ++i) {
        const std::uint32_t header = kSectionTable + i * 40u;
        for (std::uint32_t j = 0; sections[i].name[j] != '\0'; ++j) {
            image[header + j] =
                static_cast<std::uint8_t>(sections[i].name[j]);
        }
        put32(header + 0x08u, sections[i].virtual_size);
        put32(header + 0x0Cu, sections[i].virtual_address);
        put32(header + 0x24u, sections[i].characteristics);
    }

    const auto stats_before = process.memory().stats();
    const std::uint32_t mapped = process.memory().map_image_section(
        kImageBase, image.data(), image.size(), MemoryProtection::ReadWrite);
    check(mapped == kImageBase,
          "IsNonwritable: synthetic PE32 image maps at 0x00400000");
    if (mapped != kImageBase) return;

    const auto expect = [&](std::uint32_t target, std::uint32_t expected,
                            const char* label) {
        const std::uint32_t got =
            age::generated::guest_fn_00505240(target);
        if (got != expected) {
            std::printf("FAIL %s: target=0x%08X got=%u expected=%u\n", label,
                        static_cast<unsigned>(target),
                        static_cast<unsigned>(got),
                        static_cast<unsigned>(expected));
        }
        check(got == expected, label);
    };

    expect(kImageBase + 0x1000u, 1u,
           "IsNonwritable: .text first byte returns 1");
    expect(kImageBase + 0x2FFFu, 1u,
           "IsNonwritable: .text last byte returns 1");
    expect(kImageBase + 0x3000u, 1u,
           "IsNonwritable: .rdata (read-only) returns 1");
    expect(kImageBase + 0x37FFu, 1u,
           "IsNonwritable: .rdata last byte returns 1");
    expect(kImageBase + 0x4000u, 1u,
           "IsNonwritable: .data (writable) returns 1 (0x005052A7 shr+mov)");
    expect(kImageBase + 0x4FFFu, 1u,
           "IsNonwritable: .data last byte returns 1");
    expect(kImageBase + 0x0000u, 0u,
           "IsNonwritable: PE headers are outside sections -> 0");
    expect(kImageBase + 0x0FFFu, 0u,
           "IsNonwritable: gap before .text returns 0");
    expect(kImageBase + 0x3800u, 0u,
           "IsNonwritable: gap after .rdata returns 0");
    expect(kImageBase + 0x5000u, 0u,
           "IsNonwritable: just past .data returns 0");
    expect(kImageBase - 1u, 0u,
           "IsNonwritable: address below image base returns 0");
    expect(0u, 0u, "IsNonwritable: null pointer returns 0");
    expect(0xFFFFFFFFu, 0u,
           "IsNonwritable: 0xFFFFFFFF returns 0");
    expect(age::runtime::layout::kDynamicBase + 0x1000u, 0u,
           "IsNonwritable: dynamic-window address returns 0");

    // Invalid image headers fail closed.  Every mutation is restored so the
    // valid-image cases above remain the baseline for later checks.
    write_u16(process, kImageBase + 0x00u, 0u);
    expect(kImageBase + 0x1000u, 0u,
           "IsNonwritable: bad DOS magic returns 0");
    write_u16(process, kImageBase + 0x00u, 0x5A4Du);

    write_u32(process, kImageBase + 0x3Cu, 0xFFFFFFFFu);
    expect(kImageBase + 0x1000u, 0u,
           "IsNonwritable: e_lfanew into unmapped/high memory returns 0");
    write_u32(process, kImageBase + 0x3Cu, kPeOffset);

    write_u16(process, kImageBase + kPeOffset + 0x18u, 0x020Bu);
    expect(kImageBase + 0x1000u, 0u,
           "IsNonwritable: PE32+ optional magic returns 0");
    write_u16(process, kImageBase + kPeOffset + 0x18u, 0x010Bu);

    write_u16(process, kImageBase + kPeOffset + 0x06u, 0u);
    expect(kImageBase + 0x1000u, 0u,
           "IsNonwritable: zero sections returns 0");
    write_u16(process, kImageBase + kPeOffset + 0x06u, 3u);

    check(process.memory().unmap_image_section(kImageBase),
          "IsNonwritable: synthetic PE32 image unmaps");
    expect(kImageBase + 0x1000u, 0u,
           "IsNonwritable: unmapped image returns 0");

    const auto stats_after = process.memory().stats();
    check(stats_after.regions == stats_before.regions &&
              stats_after.image_regions == stats_before.image_regions &&
              stats_after.image_bytes == stats_before.image_bytes &&
              stats_after.committed_pages == stats_before.committed_pages,
          "IsNonwritable: synthetic image mapping is fully released");
}

// __cinit (0x004EE154) host override guard.  A synthetic PE32 image maps
// 0x00400000..0x00600000 so the guest globals and initializer tables exist in
// guest memory.  The C initializer table stops at its first non-null entry
// 0x0050FC0C (returns 2), so this observes the pre-_atexit contract:
//   - [0x0052FDA0] != 0 and IsNonwritableInCurrentImage == 1 dispatch the
//     resolved u32(u32) target (0x004E8C12) with arg0, then
//     __initp_misc_cfltcvt_tab encodes all ten pointer slots;
//   - IsNonwritableInCurrentImage == 0 (target outside every section) skips
//     that dispatch, so an invalid target is never resolved/called;
//   - [0x0052FDA0] == 0 skips the branch;
//   - a non-zero __initterm_e result is returned unchanged.
void guard_cinit(ProcessState& process) {
    using age::generated::guest_fn_004EE154;
    using age::generated::guest_fn_00505240;
    using age::runtime::MemoryProtection;
    constexpr std::uint32_t kImageBase = age::runtime::layout::kImageBase;
    constexpr std::uint32_t kImageSize = 0x200000u;
    constexpr std::uint32_t kPeOffset = 0x80u;
    constexpr std::uint32_t kOptionalSize = 0xE0u;
    constexpr std::uint32_t kSectionTable = kPeOffset + 0x18u + kOptionalSize;
    constexpr std::uint32_t kFpmathGlobal = 0x0052FDA0u;
    constexpr std::uint32_t kCInitializerTable = 0x0051D568u;
    constexpr std::uint32_t kEncodedPointers = 0x0055A3B4u;
    constexpr std::uint32_t kCvtProbe = 0x0055E3DCu;
    constexpr std::uint32_t kDispatchTarget = 0x004E8C12u;  // mov [0x55E3DC], arg0
    constexpr std::uint32_t kEarlyStop = 0x0050FC0Cu;       // returns 2
    constexpr std::uint32_t kArg = 0x0000002Au;
    constexpr std::uint32_t kPointerCookie = 0x5A17C0DEu;
    constexpr std::uint32_t kUntouched = 0xCAFEBABEu;
    constexpr std::uint32_t kInvalidTarget = 0xDEADBEEFu;

    std::vector<std::uint8_t> image(kImageSize, 0u);
    const auto put16 = [&](std::uint32_t offset, std::uint16_t value) {
        image[offset] = static_cast<std::uint8_t>(value & 0xFFu);
        image[offset + 1u] =
            static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    };
    const auto put32 = [&](std::uint32_t offset, std::uint32_t value) {
        for (std::uint32_t i = 0; i < 4u; ++i) {
            image[offset + i] = static_cast<std::uint8_t>(
                (value >> (8u * i)) & 0xFFu);
        }
    };
    put16(0x00u, 0x5A4Du);          // DOS signature "MZ"
    put32(0x3Cu, kPeOffset);        // e_lfanew
    put32(kPeOffset, 0x00004550u);  // "PE\0\0"
    put16(kPeOffset + 4u, 0x014Cu); // Machine = I386
    put16(kPeOffset + 6u, 1u);      // NumberOfSections
    put16(kPeOffset + 0x14u, kOptionalSize);
    put16(kPeOffset + 0x18u, 0x010Bu); // PE32
    // One section [0x00401000, 0x005F1000) covers both checked globals.
    put32(kSectionTable + 0x08u, 0x001F0000u); // VirtualSize
    put32(kSectionTable + 0x0Cu, 0x00001000u); // VirtualAddress
    put32(kSectionTable + 0x24u, 0x40000040u);

    const auto stats_before = process.memory().stats();
    const std::uint32_t mapped = process.memory().map_image_section(
        kImageBase, image.data(), image.size(), MemoryProtection::ReadWrite);
    check(mapped == kImageBase,
          "cinit: synthetic PE32 image maps at 0x00400000");
    if (mapped != kImageBase) return;

    const auto read_u32 = [&](std::uint32_t address) {
        const auto value = process.memory().rd32(address);
        if (!value.has_value()) {
            check(false, "cinit: mapped guest dword is readable");
            return 0u;
        }
        return *value;
    };

    write_u32(process, kFpmathGlobal, kDispatchTarget);
    write_u32(process, kCvtProbe, kUntouched);
    write_u32(process, kCInitializerTable, kEarlyStop);
    check(guest_fn_00505240(kFpmathGlobal) == 1u,
          "cinit: section covers [0x0052FDA0]");
    check(guest_fn_004EE154(kArg) == 2u,
          "cinit: returns the non-zero __initterm_e result");
    check(read_u32(kCvtProbe) == kArg,
          "cinit: [0x0052FDA0] target receives arg0");
    bool all_encoded = true;
    for (std::uint32_t i = 0u; i < 10u; ++i) {
        all_encoded =
            all_encoded &&
            read_u32(kEncodedPointers + i * 4u) == kPointerCookie;
    }
    check(all_encoded,
          "cinit: __initp_misc_cfltcvt_tab encodes all ten pointers");

    // Shrink the section so 0x0052FDA0 is outside it while the mapped page
    // remains readable.  An invalid target must be skipped, not resolved.
    write_u32(process, kImageBase + kSectionTable + 0x08u, 0x000F0000u);
    write_u32(process, kFpmathGlobal, kInvalidTarget);
    write_u32(process, kCvtProbe, kUntouched);
    check(guest_fn_00505240(kFpmathGlobal) == 0u,
          "cinit: shrunken section excludes 0x0052FDA0");
    check(guest_fn_004EE154(kArg) == 2u,
          "cinit: skips [0x0052FDA0] when IsNonwritable returns 0");
    check(read_u32(kCvtProbe) == kUntouched,
          "cinit: skipped target is not resolved or called");

    // Zero [0x0052FDA0] skips the branch before the predicate call.
    write_u32(process, kFpmathGlobal, 0u);
    write_u32(process, kCvtProbe, kUntouched);
    check(guest_fn_004EE154(kArg) == 2u,
          "cinit: skips the fpmath branch for a zero slot");
    check(read_u32(kCvtProbe) == kUntouched,
          "cinit: zero [0x0052FDA0] does not dispatch");

    check(process.memory().rd32(0x0055E3FCu).value_or(1u) == 0u &&
              age::generated::guest_fn_004EC889() == 0u,
          "0x004EC889: returns 0 when [0x0055E3FC] == 0");

    check(process.memory().unmap_image_section(kImageBase),
          "cinit: synthetic PE32 image unmaps");
    const auto stats_after = process.memory().stats();
    check(stats_after.regions == stats_before.regions &&
              stats_after.image_regions == stats_before.image_regions &&
              stats_after.image_bytes == stats_before.image_bytes &&
              stats_after.committed_pages == stats_before.committed_pages,
          "cinit: synthetic image mapping is fully released");
}

void guard_memset(ProcessState& process, std::uint32_t base) {
    const std::uint32_t buf = base + 0x600u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        write_byte(process, buf + i, 0xAAu);
    }
    check(age::generated::guest_fn_004E7400(buf + 2u, 0x5Au, 5u) == buf + 2u,
          "memset: returns dst");
    bool exact = read_byte(process, buf) == 0xAAu &&
                 read_byte(process, buf + 1u) == 0xAAu;
    for (std::uint32_t i = 2u; i < 7u; ++i) {
        exact = exact && read_byte(process, buf + i) == 0x5Au;
    }
    exact = exact && bytes_filled(process, buf + 7u, 0xAAu, 9u);
    check(exact, "memset: only [dst, dst + n) changed");
    check(read_byte(process, buf - 1u) == 0x00u,
          "memset: byte before dst untouched");

    // memset takes int c and converts it to unsigned char.
    for (std::uint32_t i = 0; i < 8u; ++i) {
        write_byte(process, buf + i, 0x00u);
    }
    check(age::generated::guest_fn_004E7400(buf, 0x1234u, 4u) == buf,
          "memset: c above 0xFF returns dst");
    check(bytes_filled(process, buf, 0x34u, 4u) &&
              read_byte(process, buf + 4u) == 0x00u,
          "memset: c is truncated to its low byte");

    // n == 0 returns dst even for an unmapped/invalid destination.
    check(age::generated::guest_fn_004E7400(0xDEADBEEFu, 0x5Au, 0u) ==
              0xDEADBEEFu,
          "memset: n == 0 returns dst without touching memory");
    write_byte(process, buf, 0x77u);
    check(age::generated::guest_fn_004E7400(buf, 0x5Au, 0u) == buf &&
              read_byte(process, buf) == 0x77u,
          "memset: n == 0 leaves the destination byte unchanged");

    // Fill across the page boundary.
    const std::uint32_t page_edge = base + 0x1000u - 3u;
    for (std::uint32_t i = 0; i < 6u; ++i) {
        write_byte(process, page_edge + i, 0x00u);
    }
    check(age::generated::guest_fn_004E7400(page_edge, 0x6Bu, 6u) == page_edge,
          "memset: page-boundary fill returns dst");
    check(bytes_filled(process, page_edge, 0x6Bu, 6u),
          "memset: page-boundary fill crosses into the next page");
}

std::string read_c_string(ProcessState& process, std::uint32_t address) {
    std::string out;
    for (std::uint32_t i = 0; i < 64u; ++i) {
        const auto value = process.memory().rd8(address + i);
        if (!value.has_value() || *value == 0u) break;
        out.push_back(static_cast<char>(*value));
    }
    return out;
}

void guard_itoa_s(ProcessState& process, std::uint32_t base) {
    using age::generated::guest_fn_004E8D8C;
    const std::uint32_t buf = base + 0x800u;
    auto fill = [&](std::uint32_t address, std::uint32_t n,
                    std::uint8_t value) {
        for (std::uint32_t i = 0; i < n; ++i) {
            write_byte(process, address + i, value);
        }
    };
    auto expect_ok = [&](std::uint32_t value, std::uint32_t radix,
                         const char* expected, const char* label) {
        fill(buf, 48u, 0xCCu);
        const std::uint32_t result = guest_fn_004E8D8C(value, buf, 40u, radix);
        check(result == 0u, label);
        const std::string text = read_c_string(process, buf);
        const bool equal = text == expected;
        if (!equal) {
            std::printf("FAIL %s: got '%s' expected '%s'\n", label,
                        text.c_str(), expected);
        }
        check(equal, "itoa_s: exact digits");
        check(read_byte(process, buf + static_cast<std::uint32_t>(text.size())) ==
                  0u,
              "itoa_s: NUL terminated");
        check(read_byte(process, buf + 40u) == 0xCCu,
              "itoa_s: does not write past the reported size");
    };

    expect_ok(0u, 10u, "0", "itoa_s decimal zero");
    expect_ok(12345u, 10u, "12345", "itoa_s decimal positive");
    expect_ok(static_cast<std::uint32_t>(-123), 10u, "-123",
              "itoa_s decimal negative");
    expect_ok(0x80000000u, 10u, "-2147483648",
              "itoa_s decimal INT32_MIN");
    expect_ok(0xDEADBEEFu, 16u, "deadbeef", "itoa_s hex lowercase");
    expect_ok(255u, 16u, "ff", "itoa_s hex ff");
    expect_ok(5u, 2u, "101", "itoa_s binary");
    expect_ok(42u, 2u, "101010", "itoa_s binary 42");
    expect_ok(1295u, 36u, "zz", "itoa_s radix 36");
    expect_ok(71u, 36u, "1z", "itoa_s radix 36 mixed");
    expect_ok(0xFFFFFFFFu, 16u, "ffffffff",
              "itoa_s non-decimal is unsigned");

    // Exact fit: "12345" + NUL is 6 bytes.
    fill(buf, 16u, 0xCCu);
    check(guest_fn_004E8D8C(12345u, buf, 6u, 10u) == 0u,
          "itoa_s exact buffer size succeeds");
    check(read_c_string(process, buf) == "12345",
          "itoa_s exact buffer size writes the string");

    // Too small: ERANGE (34) and Buffer[0] = '\0'.
    fill(buf, 16u, 0xCCu);
    check(guest_fn_004E8D8C(12345u, buf, 5u, 10u) == 34u,
          "itoa_s too-small buffer returns ERANGE");
    check(read_byte(process, buf) == 0u,
          "itoa_s too-small buffer zeroes Buffer[0]");
    fill(buf, 16u, 0xCCu);
    check(guest_fn_004E8D8C(0x80000000u, buf, 11u, 10u) == 34u,
          "itoa_s INT32_MIN one byte short returns ERANGE");
    check(read_byte(process, buf) == 0u,
          "itoa_s INT32_MIN one byte short zeroes Buffer[0]");

    // Invalid radix: EINVAL (22) and Buffer[0] = '\0'.
    for (const std::uint32_t radix : {0u, 1u, 37u, 100u}) {
        fill(buf, 8u, 0xCCu);
        check(guest_fn_004E8D8C(123u, buf, 8u, radix) == 22u,
              "itoa_s invalid radix returns EINVAL");
        check(read_byte(process, buf) == 0u,
              "itoa_s invalid radix zeroes Buffer[0]");
    }

    // NULL buffer / zero size: EINVAL (22), without touching memory.
    check(guest_fn_004E8D8C(123u, 0u, 16u, 10u) == 22u,
          "itoa_s NULL buffer returns EINVAL");
    check(guest_fn_004E8D8C(123u, 0u, 0u, 10u) == 22u,
          "itoa_s NULL buffer zero size returns EINVAL");
    fill(buf, 8u, 0xCCu);
    check(guest_fn_004E8D8C(123u, buf, 0u, 10u) == 22u,
          "itoa_s zero size returns EINVAL");
    check(read_byte(process, buf) == 0xCCu,
          "itoa_s zero size leaves the buffer untouched");
}

std::uint32_t lo_word(double value) {
    return static_cast<std::uint32_t>(std::bit_cast<std::uint64_t>(value));
}

std::uint32_t hi_word(double value) {
    return static_cast<std::uint32_t>(
        std::bit_cast<std::uint64_t>(value) >> 32);
}

bool near(double a, double b, double eps = 1e-12) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    if (a == b) return true;
    const double scale =
        std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= eps * scale;
}

double read_guest_double(ProcessState& process, std::uint32_t address) {
    const auto lo = process.memory().rd32(address);
    const auto hi = process.memory().rd32(address + 4u);
    if (!lo.has_value() || !hi.has_value()) {
        check(false, "read_guest_double: committed address");
        return 0.0;
    }
    const std::uint64_t bits =
        static_cast<std::uint64_t>(*lo) |
        (static_cast<std::uint64_t>(*hi) << 32);
    return std::bit_cast<double>(bits);
}

std::int32_t read_guest_int(ProcessState& process, std::uint32_t address) {
    const auto value = process.memory().rd32(address);
    check(value.has_value(), "read_guest_int: committed address");
    return static_cast<std::int32_t>(value.value_or(0u));
}

void guard_crt_math(ProcessState& process, std::uint32_t base) {
    using namespace age::generated;
    // __setdefaultprecision is a successful no-op under the fixed CW=0x027F
    // (IEEE-754 double / 53-bit) model: _controlfp_s(NULL, _PC_53, _MCW_PC).
    check(guest_fn_004F2525() == 0u,
          "__setdefaultprecision: host no-op returns 0u (controlfp_s success)");
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double pi = 3.14159265358979323846264338327950288;
    const double e = 2.71828182845904523536028747135266250;

    const auto one = [&](const char* label,
                         double (*fn)(std::uint32_t, std::uint32_t),
                         double input, double expected) {
        const double got = fn(lo_word(input), hi_word(input));
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };
    const auto two = [&](const char* label,
                         double (*fn)(std::uint32_t, std::uint32_t,
                                      std::uint32_t, std::uint32_t),
                         double a, double b, double expected) {
        const double got =
            fn(lo_word(a), hi_word(a), lo_word(b), hi_word(b));
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };
    const auto ci1 = [&](const char* label, double (*fn)(double),
                         double input, double expected) {
        const double got = fn(input);
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };
    const auto ci2 = [&](const char* label, double (*fn)(double, double),
                         double first, double second, double expected) {
        const double got = fn(first, second);
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };

    // floor / ceil and their x87-less default fallbacks.
    one("floor: 3.7 -> 3", &guest_fn_004ED080, 3.7, 3.0);
    one("floor: -3.2 -> -4", &guest_fn_004ED080, -3.2, -4.0);
    one("floor: exact 2.0", &guest_fn_004ED080, 2.0, 2.0);
    one("floor: inf", &guest_fn_004ED080, inf, inf);
    one("floor: nan", &guest_fn_004ED080, nan, nan);
    one("floor_default: 3.7 -> 3", &guest_fn_00502D60, 3.7, 3.0);
    one("floor_default: -3.2 -> -4", &guest_fn_00502D60, -3.2, -4.0);
    one("ceil: 3.2 -> 4", &guest_fn_004EA1E0, 3.2, 4.0);
    one("ceil: -3.7 -> -3", &guest_fn_004EA1E0, -3.7, -3.0);
    one("ceil: exact 2.0", &guest_fn_004EA1E0, 2.0, 2.0);
    one("ceil: nan", &guest_fn_004EA1E0, nan, nan);
    one("ceil_default: 3.2 -> 4", &guest_fn_004FA0B2, 3.2, 4.0);
    one("ceil_default: -3.7 -> -3", &guest_fn_004FA0B2, -3.7, -3.0);

    // sqrt / fabs / basic transcendental wrappers and intrinsic entries.
    one("sqrt: 4 -> 2", &guest_fn_004E7F84, 4.0, 2.0);
    one("sqrt: 2", &guest_fn_004E7F84, 2.0, std::sqrt(2.0));
    one("sqrt: -1 -> nan", &guest_fn_004E7F84, -1.0, nan);
    ci1("CIsqrt: 9 -> 3", &guest_fn_004E7F70, 9.0, 3.0);
    ci1("CIsqrt: -4 -> nan", &guest_fn_004E7F70, -4.0, nan);
    one("fabs: -3.5 -> 3.5", &guest_fn_00511116, -3.5, 3.5);
    one("fabs: -inf -> inf", &guest_fn_00511116, -inf, inf);
    one("fabs: nan -> nan", &guest_fn_00511116, nan, nan);
    one("cos: 0 -> 1", &guest_fn_004E9C30, 0.0, 1.0);
    one("cos: pi -> -1", &guest_fn_004E9C30, pi, -1.0);
    one("sin: 0 -> 0", &guest_fn_004E9D60, 0.0, 0.0);
    one("sin: pi/2 -> 1", &guest_fn_004E9D60, pi / 2.0, 1.0);
    one("sin: -pi/2 -> -1", &guest_fn_004E9D60, -pi / 2.0, -1.0);
    one("log: 1 -> 0", &guest_fn_004ECDE0, 1.0, 0.0);
    one("log: e -> 1", &guest_fn_004ECDE0, e, 1.0);
    one("log: 0 -> -inf", &guest_fn_004ECDE0, 0.0, -inf);
    one("atan: 0 -> 0", &guest_fn_004ED410, 0.0, 0.0);
    one("atan: 1 -> pi/4", &guest_fn_004ED410, 1.0, pi / 4.0);
    one("atan: -1 -> -pi/4", &guest_fn_004ED410, -1.0, -pi / 4.0);
    one("exp: 0 -> 1", &guest_fn_004EED00, 0.0, 1.0);
    one("exp: 1 -> e", &guest_fn_004EED00, 1.0, e);
    one("exp: -inf -> 0", &guest_fn_004EED00, -inf, 0.0);
    one("acos: 1 -> 0", &guest_fn_004EEE60, 1.0, 0.0);
    one("acos: 0 -> pi/2", &guest_fn_004EEE60, 0.0, pi / 2.0);
    one("acos: -1 -> pi", &guest_fn_004EEE60, -1.0, pi);
    one("acos: 2 -> nan", &guest_fn_004EEE60, 2.0, nan);

    ci1("CIcos: 0 -> 1", &guest_fn_004E9C70, 0.0, 1.0);
    ci1("CIcos: pi -> -1", &guest_fn_004E9C70, pi, -1.0);
    ci1("CIsin: pi/2 -> 1", &guest_fn_004E9DA0, pi / 2.0, 1.0);
    ci1("CIsin: -pi/2 -> -1", &guest_fn_004E9DA0, -pi / 2.0, -1.0);
    ci1("CIlog: e -> 1", &guest_fn_004ECE20, e, 1.0);
    ci1("CIlog: 1 -> 0", &guest_fn_004ECE20, 1.0, 0.0);
    ci1("CIatan: 1 -> pi/4", &guest_fn_004ED450, 1.0, pi / 4.0);
    ci1("CIatan: -1 -> -pi/4", &guest_fn_004ED450, -1.0, -pi / 4.0);
    ci1("CIexp: 0 -> 1", &guest_fn_004EED3C, 0.0, 1.0);
    ci1("CIexp: 1 -> e", &guest_fn_004EED3C, 1.0, e);

    ci1("CIcos_pentium4: pi -> -1", &guest_fn_004F9AF0, pi, -1.0);
    ci1("CIsin_pentium4: pi/2 -> 1", &guest_fn_004F9CA0, pi / 2.0, 1.0);
    ci1("CIlog_pentium4: e -> 1", &guest_fn_00502AF0, e, 1.0);
    ci1("CIatan_pentium4: 1 -> pi/4", &guest_fn_00503AD0, 1.0, pi / 4.0);
    ci1("CIexp_pentium4: 1 -> e", &guest_fn_005060A0, 1.0, e);
    ci1("CIacos_pentium4: 0 -> pi/2", &guest_fn_00506360, 0.0, pi / 2.0);

    // Two-argument public wrappers / intrinsic entries.
    two("pow: 2^3 -> 8", &guest_fn_004E8030, 2.0, 3.0, 8.0);
    two("pow: 9^0.5 -> 3", &guest_fn_004E8030, 9.0, 0.5, 3.0);
    two("pow: (-2)^3 -> -8", &guest_fn_004E8030, -2.0, 3.0, -8.0);
    two("pow: 2^-1 -> 0.5", &guest_fn_004E8030, 2.0, -1.0, 0.5);
    two("pow: 0^0 -> 1", &guest_fn_004E8030, 0.0, 0.0, 1.0);
    two("fmod: 5.5,2 -> 1.5", &guest_fn_004E8CB0, 5.5, 2.0, 1.5);
    two("fmod: -5.5,2 -> -1.5", &guest_fn_004E8CB0, -5.5, 2.0, -1.5);
    two("fmod: 5.5,-2 -> 1.5", &guest_fn_004E8CB0, 5.5, -2.0, 1.5);
    two("fmod: 1,0 -> nan", &guest_fn_004E8CB0, 1.0, 0.0, nan);
    two("pow_pentium4: 2^10 -> 1024", &guest_fn_004F2929, 2.0, 10.0,
        1024.0);
    ci2("CIpow: 2^3 -> 8 (st1=base, st0=exponent)", &guest_fn_004E8070, 2.0,
        3.0, 8.0);
    ci2("CIpow: 3^2 -> 9 (argument order)", &guest_fn_004E8070, 3.0, 2.0,
        9.0);
    ci2("CIfmod: fmod(5.5,2) -> 1.5", &guest_fn_004E8CBA, 5.5, 2.0, 1.5);
    ci2("CIfmod: fmod(-5.5,2) -> -1.5", &guest_fn_004E8CBA, -5.5, 2.0,
        -1.5);
    ci2("CIpow_pentium4: 2^3 -> 8", &guest_fn_004F2910, 2.0, 3.0, 8.0);

    // _modf / __modf_default write the integer part to guest memory.
    const std::uint32_t dbl_out = base + 0x1400u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        write_byte(process, dbl_out + i, 0xCCu);
    }
    {
        const double frac =
            guest_fn_004E7D90(lo_word(3.75), hi_word(3.75), dbl_out);
        check(near(frac, 0.75), "modf: 3.75 fractional part 0.75");
        check(near(read_guest_double(process, dbl_out), 3.0),
              "modf: 3.75 writes integer part 3.0 to guest memory");
        check(read_byte(process, dbl_out + 8u) == 0xCCu,
              "modf: does not write past the 8-byte output");
        const double neg_frac =
            guest_fn_004E7D90(lo_word(-3.75), hi_word(-3.75), dbl_out);
        check(near(neg_frac, -0.75), "modf: -3.75 fractional part -0.75");
        check(near(read_guest_double(process, dbl_out), -3.0),
              "modf: -3.75 writes integer part -3.0");
        const double inf_frac =
            guest_fn_004E7D90(lo_word(inf), hi_word(inf), dbl_out);
        check(near(inf_frac, 0.0) && !std::signbit(inf_frac),
              "modf: +inf fractional part +0.0");
        check(near(read_guest_double(process, dbl_out), inf),
              "modf: +inf writes +inf integer part");
        const double nan_frac =
            guest_fn_004E7D90(lo_word(nan), hi_word(nan), dbl_out);
        check(std::isnan(nan_frac) &&
                  std::isnan(read_guest_double(process, dbl_out)),
              "modf: nan propagates to fraction and integer part");
    }
    {
        const double frac =
            guest_fn_004F1654(lo_word(7.125), hi_word(7.125), dbl_out);
        check(near(frac, 0.125), "modf_default: 7.125 fractional part 0.125");
        check(near(read_guest_double(process, dbl_out), 7.0),
              "modf_default: writes integer part 7.0 to guest memory");
    }

    // _frexp writes the exponent to guest memory; null exponent returns 0.0.
    const std::uint32_t int_out = base + 0x1420u;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        write_byte(process, int_out + i, 0xCCu);
    }
    {
        const double frac =
            guest_fn_004EED8B(lo_word(8.0), hi_word(8.0), int_out);
        check(near(frac, 0.5), "frexp: 8 -> mantissa 0.5");
        check(read_guest_int(process, int_out) == 4,
              "frexp: 8 -> exponent 4 written to guest memory");
        check(read_byte(process, int_out + 4u) == 0xCCu,
              "frexp: does not write past the 4-byte output");
        const double neg =
            guest_fn_004EED8B(lo_word(-0.5), hi_word(-0.5), int_out);
        check(near(neg, -0.5) && read_guest_int(process, int_out) == 0,
              "frexp: -0.5 -> mantissa -0.5 exponent 0");
        const double zero =
            guest_fn_004EED8B(lo_word(0.0), hi_word(0.0), int_out);
        check(near(zero, 0.0) && read_guest_int(process, int_out) == 0,
              "frexp: 0 -> mantissa 0 exponent 0");
        check(guest_fn_004EED8B(lo_word(8.0), hi_word(8.0), 0u) == 0.0,
              "frexp: null exponent pointer returns 0.0");
    }

    // _ldexp.
    check(near(guest_fn_004EEB4C(lo_word(0.5), hi_word(0.5), 4u), 8.0),
          "ldexp: 0.5 * 2^4 -> 8");
    check(near(guest_fn_004EEB4C(lo_word(-0.75), hi_word(-0.75),
                                 2u),
               -3.0),
          "ldexp: -0.75 * 2^2 -> -3");
    check(near(guest_fn_004EEB4C(lo_word(1.0), hi_word(1.0), 1024u),
               inf),
          "ldexp: overflow -> inf");

    // __ftol2_sse / __ftol2_sse_excpt: trunc toward zero, 32-bit sentinel.
    const auto check_ftol32 = [&](const char* label, double input,
                                  std::uint32_t expected) {
        check(guest_fn_004E82C0(input) == expected, label);
        check(guest_fn_004E82DC(input) == expected, label);
    };
    check_ftol32("ftol2_sse: 3.9 -> 3", 3.9, 3u);
    check_ftol32("ftol2_sse: -3.9 -> -3", -3.9,
                 static_cast<std::uint32_t>(-3));
    check_ftol32("ftol2_sse: 2.5 -> 2", 2.5, 2u);
    check_ftol32("ftol2_sse: -2.5 -> -2", -2.5,
                 static_cast<std::uint32_t>(-2));
    check_ftol32("ftol2_sse: 2147483647.0", 2147483647.0, 0x7FFFFFFFu);
    check_ftol32("ftol2_sse: -2147483648.0", -2147483648.0, 0x80000000u);
    check_ftol32("ftol2_sse: 2147483648.0 out of range", 2147483648.0,
                 0x80000000u);
    check_ftol32("ftol2_sse: -2147483649.0 out of range", -2147483649.0,
                 0x80000000u);
    check_ftol32("ftol2_sse: +inf sentinel", inf, 0x80000000u);
    check_ftol32("ftol2_sse: -inf sentinel", -inf, 0x80000000u);
    check_ftol32("ftol2_sse: nan sentinel", nan, 0x80000000u);

    // __ftol2: 64-bit EDX:EAX result with INT64_MIN sentinel.
    const auto check_ftol64 = [&](const char* label, double input,
                                  std::uint64_t expected) {
        check(guest_fn_004E82F6(input) == expected, label);
    };
    check_ftol64("ftol2: 3.9 -> 3", 3.9, 3ull);
    check_ftol64("ftol2: -3.9 -> -3", -3.9,
                 static_cast<std::uint64_t>(static_cast<std::int64_t>(-3)));
    check_ftol64("ftol2: 9223372036854774784.0",
                 9223372036854774784.0, 9223372036854774784ull);
    check_ftol64("ftol2: -9223372036854774784.0", -9223372036854774784.0,
                 static_cast<std::uint64_t>(
                     static_cast<std::int64_t>(-9223372036854774784ll)));
    check_ftol64("ftol2: 9223372036854775808.0 out of range",
                 9223372036854775808.0, 0x8000000000000000ull);
    check_ftol64("ftol2: -9223372036854775808.0 min value",
                 -9223372036854775808.0, 0x8000000000000000ull);
    check_ftol64("ftol2: +inf sentinel", inf, 0x8000000000000000ull);
    check_ftol64("ftol2: -inf sentinel", -inf, 0x8000000000000000ull);
    check_ftol64("ftol2: nan sentinel", nan, 0x8000000000000000ull);
}

void guard_arena_ranges(ProcessState& process, std::uint32_t base) {
    MemoryArena& memory = process.memory();
    check(memory.range_readable(base, 0x2000u),
          "arena range: committed region is readable");
    check(memory.range_writable(base, 0x2000u),
          "arena range: committed region is writable");
    check(memory.range_readable(base, 0u) && memory.range_writable(base, 0u),
          "arena range: size 0 is accepted");
    check(!memory.range_readable(0xFFFFFFF0u, 0x20u),
          "arena range: 32-bit wrap is rejected");
    check(!memory.range_writable(base, 0x2001u),
          "arena range: range beyond the mapped region is rejected");
    check(!memory.range_readable(base + 0x2000u, 1u),
          "arena range: uncommitted address is rejected");
}

void guard_crt_locale(ProcessState& process, std::uint32_t base) {
    using age::generated::guest_fn_004F9988;
    using age::generated::guest_fn_004F9E68;
    const std::uint32_t locinfo = base + 0x1500u;
    const std::uint32_t locdata = base + 0x1520u;
    const std::uint32_t src = base + 0x1600u;
    const std::uint32_t dst = base + 0x1700u;
    const std::uint32_t types = base + 0x1800u;

    const auto set_locale = [&](std::uint32_t code_page) {
        write_u32(process, locinfo, locdata);
        write_u32(process, locdata + 4u, code_page);
    };
    const auto stats_before = process.memory().stats();

    // GetStringTypeA: ANSI -> UTF-16 -> GetStringTypeW (CT_CTYPE1), explicit
    // code page and exact write count.
    set_locale(932u);
    write_bytes(process, src, "A1 a", 4u);
    fill_bytes(process, types, 12u, 0xCCu);
    check(guest_fn_004F9988(locinfo, 1u, src, 4u, types, 932u, 0u) == 1u,
          "GetStringTypeA: CT_CTYPE1 returns BOOL 1");
    check(read_u16(process, types + 0u) == 0x0381u,
          "GetStringTypeA: 'A' is upper|xdigit|alpha|defined");
    check(read_u16(process, types + 2u) == 0x0284u,
          "GetStringTypeA: '1' is digit|xdigit|defined");
    check(read_u16(process, types + 4u) == 0x0248u,
          "GetStringTypeA: space is space|blank|defined");
    check(read_u16(process, types + 6u) == 0x0382u,
          "GetStringTypeA: 'a' is lower|xdigit|alpha|defined");
    check(read_u16(process, types + 8u) == 0xCCCCu,
          "GetStringTypeA: does not write past cchSrc words");

    // dwInfoType is passed through to GetStringTypeW (CT_CTYPE2 here).
    write_bytes(process, src, "1", 1u);
    fill_bytes(process, types, 8u, 0xCCu);
    check(guest_fn_004F9988(locinfo, 2u, src, 1u, types, 932u, 0u) == 1u,
          "GetStringTypeA: CT_CTYPE2 returns BOOL 1");
    check(read_u16(process, types) == 0x0003u,
          "GetStringTypeA: CT_CTYPE2 digit is EUROPENUMBER");
    check(read_u16(process, types + 2u) == 0xCCCCu,
          "GetStringTypeA: CT_CTYPE2 writes one word for one char");

    // code_page == 0 resolves [localeinfo_struct]->code_page (+4) in guest
    // memory instead of assuming CP932.
    write_bytes(process, src, "A1", 2u);
    fill_bytes(process, types, 8u, 0xCCu);
    set_locale(932u);
    check(guest_fn_004F9988(locinfo, 1u, src, 2u, types, 0u, 0u) == 1u,
          "GetStringTypeA: code_page 0 falls back to localeinfo_struct");
    check(read_u16(process, types) == 0x0381u &&
              read_u16(process, types + 2u) == 0x0284u &&
              read_u16(process, types + 4u) == 0xCCCCu,
          "GetStringTypeA: localeinfo code page classifies the input");

    // cchSrc == -1 scans through the NUL terminator and classifies the NUL
    // unit as well (control|defined).
    write_bytes(process, src, "A", 1u);
    write_byte(process, src + 1u, 0u);
    fill_bytes(process, types, 8u, 0xCCu);
    check(guest_fn_004F9988(locinfo, 1u, src, 0xFFFFFFFFu, types, 932u,
                            0u) == 1u,
          "GetStringTypeA: cchSrc == -1 succeeds");
    check(read_u16(process, types) == 0x0381u &&
              read_u16(process, types + 2u) == 0x0220u &&
              read_u16(process, types + 4u) == 0xCCCCu,
          "GetStringTypeA: cchSrc == -1 includes NUL in GetStringTypeW");

    // Strict bError flag rejects a dangling CP932 lead byte in the sizing
    // conversion; the output must remain untouched.
    write_byte(process, src, 0x81u);
    fill_bytes(process, types, 8u, 0xCCu);
    check(guest_fn_004F9988(locinfo, 1u, src, 1u, types, 932u, 1u) == 0u,
          "GetStringTypeA: bError rejects invalid CP932 sequence");
    check(read_u16(process, types) == 0xCCCCu,
          "GetStringTypeA: failed strict conversion leaves output untouched");

    // cbMultiByte == 0 is invalid for MultiByteToWideChar sizing.
    write_bytes(process, src, "A", 1u);
    fill_bytes(process, types, 8u, 0xCCu);
    check(guest_fn_004F9988(locinfo, 1u, src, 0u, types, 932u, 0u) == 0u,
          "GetStringTypeA: cbMultiByte 0 returns 0");

    // An unsupported dwInfoType fails in GetStringTypeW after conversion.
    check(guest_fn_004F9988(locinfo, 8u, src, 1u, types, 932u, 0u) == 0u,
          "GetStringTypeA: invalid dwInfoType returns 0");
    check(read_u16(process, types) == 0xCCCCu,
          "GetStringTypeA: invalid dwInfoType leaves output untouched");

    // A NUL-only input must not bypass the shared MultiByteToWideChar
    // code_page validation just because the NUL-splitting path never starts a
    // conversion for it.
    write_byte(process, src, 0u);
    fill_bytes(process, types, 8u, 0xCCu);
    check(guest_fn_004F9988(locinfo, 1u, src, 1u, types, 9999u, 0u) == 0u,
          "GetStringTypeA: NUL-only input with unsupported code page returns 0");
    check(read_u16(process, types) == 0xCCCCu,
          "GetStringTypeA: rejected NUL-only input leaves output untouched");
    check(guest_fn_004F9988(locinfo, 1u, src, 0xFFFFFFFFu, types, 9999u,
                            0u) == 0u &&
              read_u16(process, types) == 0xCCCCu,
          "GetStringTypeA: NUL-only cchSrc == -1 with bad code page fails closed");

    // LCMapStringA: cchDest == 0 is a sizing query and must not touch the
    // supplied destination pointer even when it is non-null.
    set_locale(932u);
    write_bytes(process, src, "abc", 3u);
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 3u, dst, 0u,
                            932u, 0u) == 3u,
          "LCMapStringA: UPPERCASE cchDest == 0 returns required bytes");
    check(bytes_filled(process, dst, 0xAAu, 8u),
          "LCMapStringA: cchDest == 0 does not write destination");

    // Uppercase write; cchSrc = 3 excludes the terminator so only 3 bytes are
    // written and the 4th guest byte stays untouched.
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 3u, dst, 8u,
                            932u, 0u) == 3u,
          "LCMapStringA: UPPERCASE returns mapped byte count");
    check(bytes_are(process, dst, "ABC", 3u) &&
              read_byte(process, dst + 3u) == 0xAAu,
          "LCMapStringA: UPPERCASE writes exactly the mapped bytes");

    // Exact destination size succeeds.
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 3u, dst, 3u,
                            932u, 0u) == 3u &&
              bytes_are(process, dst, "ABC", 3u) &&
              read_byte(process, dst + 3u) == 0xAAu,
          "LCMapStringA: exact cchDest succeeds without touching past it");

    // cchSrc == -1 includes the NUL in the mapped output.
    write_bytes(process, src, "AbC", 3u);
    write_byte(process, src + 3u, 0u);
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000100u, src, 0xFFFFFFFFu,
                            dst, 8u, 932u, 0u) == 4u,
          "LCMapStringA: cchSrc == -1 returns mapped count including NUL");
    check(bytes_are(process, dst, "abc", 3u) &&
              read_byte(process, dst + 3u) == 0u &&
              read_byte(process, dst + 4u) == 0xAAu,
          "LCMapStringA: cchSrc == -1 lowercases and keeps the NUL");

    // Positive cchSrc is clamped to first-NUL+1 just like the original scan:
    // "Ab\0xy" with cchSrc 5 maps only "Ab\0" -> "ab\0" (3 bytes).
    write_bytes(process, src, "Ab", 2u);
    write_byte(process, src + 2u, 0u);
    write_bytes(process, src + 3u, "xy", 2u);
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000100u, src, 5u, dst, 8u,
                            932u, 0u) == 3u,
          "LCMapStringA: positive cchSrc clamps at embedded NUL");
    check(bytes_are(process, dst, "ab", 2u) &&
              read_byte(process, dst + 2u) == 0u &&
              read_byte(process, dst + 3u) == 0xAAu &&
              read_byte(process, dst + 4u) == 0xAAu,
          "LCMapStringA: clamped cchSrc ignores bytes after the NUL");

    // CP932 double-byte round-trip: 0x82A0 (hiragana a) survives while ASCII
    // 'A' lowercases to 'a' through the shared code-page tables.
    write_byte(process, src, 0x82u);
    write_byte(process, src + 1u, 0xA0u);
    write_byte(process, src + 2u, 'A');
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000100u, src, 3u, dst, 8u,
                            932u, 0u) == 3u,
          "LCMapStringA: CP932 multibyte round-trip returns byte count");
    check(read_byte(process, dst) == 0x82u &&
              read_byte(process, dst + 1u) == 0xA0u &&
              read_byte(process, dst + 2u) == 'a' &&
              read_byte(process, dst + 3u) == 0xAAu,
          "LCMapStringA: CP932 multibyte is preserved and ASCII is mapped");

    // code_page == 0 resolves through localeinfo_struct for lcmap as well.
    write_bytes(process, src, "AbC", 3u);
    fill_bytes(process, dst, 8u, 0xAAu);
    set_locale(932u);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 3u, dst, 8u,
                            0u, 0u) == 3u &&
              bytes_are(process, dst, "ABC", 3u),
          "LCMapStringA: code_page 0 uses localeinfo_struct");

    // Too-small destination: WideCharToMultiByte fails with 0 and does not
    // partially write the destination.
    write_bytes(process, src, "abc", 3u);
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 3u, dst, 2u,
                            932u, 0u) == 0u,
          "LCMapStringA: too-small cchDest returns 0");
    check(bytes_filled(process, dst, 0xAAu, 8u),
          "LCMapStringA: too-small cchDest leaves destination untouched");

    // Unsupported code page / strict conversion failure / invalid map flags
    // all fail closed with 0.
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 3u, dst, 8u,
                            9999u, 0u) == 0u,
          "LCMapStringA: unsupported code page returns 0");
    write_byte(process, src, 0x81u);
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000200u, src, 1u, dst, 8u,
                            932u, 1u) == 0u,
          "LCMapStringA: bError rejects invalid CP932 sequence");
    check(bytes_filled(process, dst, 0xAAu, 8u),
          "LCMapStringA: failed strict conversion leaves destination untouched");
    write_bytes(process, src, "abc", 3u);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000000u, src, 3u, dst, 8u,
                            932u, 0u) == 0u,
          "LCMapStringA: invalid dwMapFlags returns 0");
    // The shared LCMapStringW shim only supports 0x100/0x200, so the
    // LCMAP_SORTKEY flag fails closed there (no unreachable sort-key branch).
    fill_bytes(process, dst, 8u, 0xAAu);
    check(guest_fn_004F9E68(locinfo, 0x0411u, 0x00000400u, src, 3u, dst, 8u,
                            932u, 0u) == 0u,
          "LCMapStringA: LCMAP_SORTKEY returns 0");
    check(bytes_filled(process, dst, 0xAAu, 8u),
          "LCMapStringA: rejected LCMAP_SORTKEY leaves destination untouched");

    // All temporary guest scratch regions must be released before returning.
    const auto stats_after = process.memory().stats();
    check(stats_after.regions == stats_before.regions &&
              stats_after.reserved_bytes == stats_before.reserved_bytes,
          "crt_locale: temporary guest scratch is released");
}

void guard_vfs_cp932_paths(ProcessState& process, std::uint32_t base) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path temp_root =
        fs::temp_directory_path(ec) / "age_engine_vfs_cp932_guard";
    check(!ec, "vfs_cp932: temp_directory_path succeeds");
    fs::remove_all(temp_root, ec);
    ec.clear();
    fs::create_directories(temp_root, ec);
    check(!ec, "vfs_cp932: create temp overlay root");

    auto& vfs = process.vfs();
    vfs.set_appdata_root(temp_root);

    // (a) VFS accepts non-ASCII UTF-8 segments without ERROR_NO_UNICODE_TRANSLATION.
    const fs::path utf8_rel =
        age::runtime::win32::kernel32::fs_path_from_utf8("日本語/表示/能力");
    check(vfs.create_directories(utf8_rel),
          "vfs_cp932: create_directories with non-ASCII UTF-8 segments");
    check(vfs.is_directory(utf8_rel),
          "vfs_cp932: is_directory finds non-ASCII UTF-8 segments");
    check(vfs.resolve(utf8_rel, true).has_value(),
          "vfs_cp932: resolve finds non-ASCII UTF-8 segments");

    // (b) MakeSureDirectoryPathExists decodes CP932 before slash normalization,
    //     so Shift-JIS 0x5C trail bytes (表=95 5C, 能=94 5C) are not split on '/'.
    const std::string cp932_guest =
        "C:\\\x95\x5C\x8E\xA6\\\x94\x5C\x97\xCD\\file.txt";
    const std::uint32_t guest_path_addr = base + 0x400u;
    write_bytes(process, guest_path_addr, cp932_guest.c_str(),
                cp932_guest.size() + 1u);
    auto& thread = age::runtime::current_thread();
    const std::uint32_t ok =
        age::runtime::win32::imagehlp::MakeSureDirectoryPathExists(
            thread, guest_path_addr);
    check(ok == 1u,
          "vfs_cp932: MakeSureDirectoryPathExists succeeds on CP932 0x5C trail bytes");

    const fs::path expected_rel =
        age::runtime::win32::kernel32::fs_path_from_utf8("表示/能力");
    check(vfs.is_directory(expected_rel),
          "vfs_cp932: decoded CP932 directory 表示/能力 exists in VFS");
    const fs::path expected_host = temp_root / expected_rel;
    check(fs::is_directory(expected_host, ec) && !ec,
          "vfs_cp932: decoded CP932 directory 表示/能力 exists on host");

    // Ensure no split directories were created under temp_root (only 日本語 and 表示).
    std::size_t top_entries = 0u;
    for (const auto& entry : fs::directory_iterator(temp_root, ec)) {
        (void)entry;
        ++top_entries;
    }
    check(top_entries == 2u,
          "vfs_cp932: CP932 0x5C trail byte did not split directory hierarchy");

    vfs.set_appdata_root({});
    fs::remove_all(temp_root, ec);
}

struct EnumFontGuardState {
    ProcessState* process = nullptr;
    std::vector<std::string> names;
    std::uint32_t font_type_ok = 1u;
    std::uint32_t charset_ok = 1u;
    std::uint32_t stop_after = 0u;
    std::uint32_t last_lparam = 0u;
};

EnumFontGuardState* g_enum_font_state = nullptr;

std::uint32_t fake_enum_font_cb(std::uint32_t lf_ea, std::uint32_t tm_ea,
                                std::uint32_t font_type, std::uint32_t lparam) {
    (void)tm_ea;
    auto* st = g_enum_font_state;
    st->last_lparam = lparam;
    if (font_type != 4u) {
        st->font_type_ok = 0u;
    }
    const auto charset = st->process->memory().rd8(lf_ea + 23u);
    if (!charset.has_value() || *charset != 0x80u) {
        st->charset_ok = 0u;
    }
    std::string face;
    for (std::uint32_t i = 0; i < 32u; ++i) {
        const auto ch = st->process->memory().rd8(lf_ea + 28u + i);
        if (!ch.has_value() || *ch == 0u) break;
        face.push_back(static_cast<char>(*ch));
    }
    st->names.push_back(std::move(face));
    if (st->stop_after != 0u && st->names.size() >= st->stop_after) {
        return 0u;
    }
    return 7u;
}

bool fake_enum_font_lookup(std::uint32_t ea,
                           age::runtime::dynamic_dispatch::SignatureTag expected,
                           std::uintptr_t* out_addr, const char** out_module,
                           const char** out_name) {
    constexpr auto kSig =
        age::runtime::dynamic_dispatch::fn_traits<
            std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t)>::signature;
    if (ea != 0x00401234u || expected != kSig) {
        return false;
    }
    *out_addr = reinterpret_cast<std::uintptr_t>(&fake_enum_font_cb);
    *out_module = "guard";
    *out_name = "fake_enum_font_cb";
    return true;
}

void guard_enum_font_families() {
    constexpr std::uint32_t kHeapBase = 0x20000000u;
    constexpr std::uint32_t kHeapSize = 0x00010000u;
    ProcessState process(kHeapBase, kHeapSize);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    process.set_guest_fn_lookup(&fake_enum_font_lookup);

    const std::uint32_t lf_in = process.memory().virtual_alloc(0x1000u);
    check(lf_in != 0u, "enum_font: allocate LOGFONTA input");
    check(process.memory().wr8(lf_in + 23u, 0x80u),
          "enum_font: write requested lfCharSet=0x80");

    const std::uint32_t hdc =
        age::runtime::win32::gdi32::CreateICA(*thread, 0u, 0u, 0u, 0u);
    check(hdc != 0u, "enum_font: CreateICA succeeds");

    EnumFontGuardState st;
    st.process = &process;
    g_enum_font_state = &st;

    const std::uint32_t full_ret =
        age::runtime::win32::gdi32::EnumFontFamiliesExA(
            *thread, hdc, lf_in, 0x00401234u, 0xCAFEBABEu, 0u);
    check(full_ret == 7u, "enum_font: returns last callback value");
    check(st.names.size() == 16u, "enum_font: enumerates all 16 families");
    check(st.font_type_ok == 1u, "enum_font: FontType == TRUETYPE_FONTTYPE (4)");
    check(st.charset_ok == 1u, "enum_font: echoes lfCharSet == 0x80");
    check(st.last_lparam == 0xCAFEBABEu, "enum_font: forwards lParam");
    check(std::find(st.names.begin(), st.names.end(), "MS Gothic") !=
              st.names.end(),
          "enum_font: includes MS Gothic");
    check(!st.names.empty() && st.names[0] == "Amayui CN",
          "enum_font: first family is Amayui CN");
    check(process.heap().stats().allocated_blocks == 0u,
          "enum_font: releases guest heap buffer after full enumeration");

    // Early stop when callback returns 0.
    st = EnumFontGuardState{};
    st.process = &process;
    st.stop_after = 3u;
    const std::uint32_t stop_ret =
        age::runtime::win32::gdi32::EnumFontFamiliesExA(
            *thread, hdc, lf_in, 0x00401234u, 0x12345678u, 0u);
    check(stop_ret == 0u, "enum_font: returns 0 when callback returns 0");
    check(st.names.size() == 3u, "enum_font: stops immediately on 0");
    check(process.heap().stats().allocated_blocks == 0u,
          "enum_font: releases guest heap buffer after early stop");

    g_enum_font_state = nullptr;
    check(age::runtime::win32::gdi32::DeleteDC(*thread, hdc) == 1u,
          "enum_font: DeleteDC succeeds");
}

struct EnumLocalesGuardState {
    ProcessState* process = nullptr;
    std::vector<std::string> lcids;
    std::size_t stop_after = 0u;
};

EnumLocalesGuardState* g_enum_locales_state = nullptr;

std::uint32_t fake_enum_locales_cb(std::uint32_t lcid_ea) {
    EnumLocalesGuardState* st = g_enum_locales_state;
    if (st == nullptr || st->process == nullptr) {
        return 0u;
    }
    std::string text;
    for (std::uint32_t i = 0; i < 32u; ++i) {
        const auto ch = st->process->memory().rd8(lcid_ea + i);
        if (!ch.has_value() || *ch == 0u) {
            break;
        }
        text.push_back(static_cast<char>(*ch));
    }
    st->lcids.push_back(text);
    if (st->stop_after != 0u && st->lcids.size() >= st->stop_after) {
        return 0u;
    }
    return 1u;
}

bool fake_enum_locales_lookup(
    std::uint32_t ea, age::runtime::dynamic_dispatch::SignatureTag expected,
    std::uintptr_t* out_addr, const char** out_module, const char** out_name) {
    constexpr auto kSig =
        age::runtime::dynamic_dispatch::fn_traits<
            std::uint32_t(std::uint32_t)>::signature;
    if (ea != 0x00405678u || expected != kSig) {
        return false;
    }
    *out_addr = reinterpret_cast<std::uintptr_t>(&fake_enum_locales_cb);
    *out_module = "guard";
    *out_name = "fake_enum_locales_cb";
    return true;
}

void guard_batch2a_win32_shims() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path temp_root =
        fs::temp_directory_path(ec) / "age_engine_batch2a_guard";
    fs::remove_all(temp_root, ec);
    const fs::path install_dir = temp_root / "install";
    const fs::path appdata_dir = temp_root / "appdata";
    fs::create_directories(install_dir, ec);
    fs::create_directories(appdata_dir, ec);

    {
        constexpr std::uint32_t kHeapBase = 0x20000000u;
        constexpr std::uint32_t kHeapSize = 0x00010000u;
        ProcessState process(kHeapBase, kHeapSize);
        auto thread = process.create_thread();
        ThreadActivation active(*thread);
        const std::uint32_t buf = process.memory().virtual_alloc(0x1000u);
        check(buf != 0u, "batch2a: buffer alloc succeeds");

        // 1. SHGetFolderPathA
        check(age::runtime::win32::shell32::SHGetFolderPathA(
                  *thread, 0u, 0x001Au, 0u, 0u, buf) == 0x80070005u,
              "SHGetFolderPathA: no overlay -> E_ACCESSDENIED");
        process.vfs().set_install_root(install_dir);
        process.vfs().set_appdata_root(appdata_dir);
        check(age::runtime::win32::shell32::SHGetFolderPathA(
                  *thread, 0u, 0x0099u, 0u, 0u, buf) == 0x80004005u,
              "SHGetFolderPathA: unknown CSIDL -> E_FAIL");
        check(age::runtime::win32::shell32::SHGetFolderPathA(
                  *thread, 0u, 0x001Au, 0u, 0u, 0u) == 0x80070057u,
              "SHGetFolderPathA: NULL pszPath -> E_INVALIDARG");
        check(age::runtime::win32::shell32::SHGetFolderPathA(
                  *thread, 0u, 0x801Au, 0u, 0u, buf) == 0u,
              "SHGetFolderPathA: CSIDL_APPDATA|CREATE -> S_OK");
        std::string folder_path;
        for (std::uint32_t i = 0; i < 64u; ++i) {
            const auto ch = process.memory().rd8(buf + i);
            if (!ch.has_value() || *ch == 0u) break;
            folder_path.push_back(static_cast<char>(*ch));
        }
        check(folder_path == "C:\\Users\\Amayui\\AppData\\Roaming",
              "SHGetFolderPathA: writes AppData\\Roaming path");
        check(fs::is_directory(appdata_dir / "Roaming", ec),
              "SHGetFolderPathA: CSIDL_FLAG_CREATE creates Roaming dir");

        // 2. EnumSystemLocalesA
        process.set_guest_fn_lookup(&fake_enum_locales_lookup);
        EnumLocalesGuardState loc_st;
        loc_st.process = &process;
        g_enum_locales_state = &loc_st;
        check(age::runtime::win32::kernel32::EnumSystemLocalesA(
                  *thread, 0x00405678u, 0x00000002u) == 1u,
              "EnumSystemLocalesA: returns TRUE on full enum");
        check(loc_st.lcids.size() == 2u && loc_st.lcids[0] == "00000409" &&
                  loc_st.lcids[1] == "00000411",
              "EnumSystemLocalesA: emits 00000409 then 00000411");
        check(process.heap().stats().allocated_blocks == 0u,
              "EnumSystemLocalesA: frees guest heap buffer");
        loc_st = EnumLocalesGuardState{};
        loc_st.process = &process;
        loc_st.stop_after = 1u;
        check(age::runtime::win32::kernel32::EnumSystemLocalesA(
                  *thread, 0x00405678u, 0x00000002u) == 1u,
              "EnumSystemLocalesA: returns TRUE on early stop");
        check(loc_st.lcids.size() == 1u && loc_st.lcids[0] == "00000409",
              "EnumSystemLocalesA: stops when callback returns 0");
        check(process.heap().stats().allocated_blocks == 0u,
              "EnumSystemLocalesA: frees guest heap buffer after stop");
        g_enum_locales_state = nullptr;

        // 3. ScreenToClient / ClientToScreen
        const std::uint32_t cls_name = buf + 0x100u;
        write_bytes(process, cls_name, "Batch2aCls", 11u);
        const std::uint32_t hwnd =
            age::runtime::win32::user32::CreateWindowExA(
                *thread, 0u, cls_name, 0u, 0u, 120u, 80u, 320u, 240u, 0u, 0u,
                0u, 0u);
        check(hwnd != 0u, "ScreenToClient: CreateWindowExA succeeds");
        const std::uint32_t pt = buf + 0x200u;
        check(process.memory().wr32(pt, 10u) &&
                  process.memory().wr32(pt + 4u, 20u),
              "ClientToScreen: write initial POINT");
        check(age::runtime::win32::user32::ClientToScreen(*thread, hwnd, pt) ==
                  1u,
              "ClientToScreen: returns TRUE");
        check(process.memory().rd32(pt) == 130u &&
                  process.memory().rd32(pt + 4u) == 100u,
              "ClientToScreen: adds window origin (120, 80)");
        check(age::runtime::win32::user32::ScreenToClient(*thread, hwnd, pt) ==
                  1u,
              "ScreenToClient: returns TRUE");
        check(process.memory().rd32(pt) == 10u &&
                  process.memory().rd32(pt + 4u) == 20u,
              "ScreenToClient: subtracts window origin (120, 80)");
        check(age::runtime::win32::user32::DestroyWindow(*thread, hwnd) == 1u,
              "ScreenToClient: DestroyWindow succeeds");

        // 4. GetTempFileNameA
        const std::uint32_t dir_ea = buf + 0x300u;
        const std::uint32_t pfx_ea = buf + 0x340u;
        const std::uint32_t out_ea = buf + 0x380u;
        const char kTempDir[] = "C:\\Users\\Amayui\\AppData\\Local\\Temp";
        write_bytes(process, dir_ea, kTempDir, sizeof(kTempDir));
        write_bytes(process, pfx_ea, "TST", 4u);
        check(age::runtime::win32::kernel32::GetTempFileNameA(
                  *thread, dir_ea, pfx_ea, 0x1234u, out_ea) == 0x1234u,
              "GetTempFileNameA: uUnique!=0 returns uUnique");
        const auto no_file = process.vfs().resolve(
            "Local/Temp/TST1234.TMP", true);
        check(!no_file.has_value() || !no_file->exists,
              "GetTempFileNameA: uUnique!=0 does not create file");
        const std::uint32_t created_id =
            age::runtime::win32::kernel32::GetTempFileNameA(
                *thread, dir_ea, pfx_ea, 0u, out_ea);
        check(created_id == 1u, "GetTempFileNameA: uUnique==0 picks 1");
        const auto yes_file = process.vfs().resolve(
            "Local/Temp/TST0001.TMP", true);
        check(yes_file.has_value() && yes_file->exists,
              "GetTempFileNameA: uUnique==0 creates empty file");
        check(fs::exists(appdata_dir / "Local" / "Temp" / "TST0001.TMP", ec) &&
                  !fs::exists(appdata_dir / "Users", ec),
              "GetTempFileNameA: stores temp file under Local/Temp overlay");

        // 5. SetStdHandle / GetStdHandle
        check(age::runtime::win32::kernel32::GetStdHandle(
                  *thread, 0xFFFFFFF5u) == 0xFFFFF010u,
              "GetStdHandle: default stdout pseudo handle");
        check(age::runtime::win32::kernel32::SetStdHandle(
                  *thread, 0xFFFFFFF5u, 0x00000042u) == 1u,
              "SetStdHandle: updates stdout handle");
        check(age::runtime::win32::kernel32::GetStdHandle(
                  *thread, 0xFFFFFFF5u) == 0x00000042u,
              "GetStdHandle: returns updated stdout handle");
        check(age::runtime::win32::kernel32::SetStdHandle(
                  *thread, 0x12345678u, 0x00000042u) == 0u &&
                  thread->last_error == 87u,
              "SetStdHandle: invalid selector -> FALSE + 87");
    }

    fs::remove_all(temp_root, ec);
}

void guard_quartz_dshow_com() {
    ProcessState process(age::runtime::layout::kGuestHeapBase,
                         age::runtime::layout::kGuestHeapSize);
    const std::uint32_t heap_reserved = process.memory().virtual_alloc(
        age::runtime::layout::kGuestHeapBase,
        age::runtime::layout::kGuestHeapSize,
        MemoryArena::AllocMode::Reserve,
        age::runtime::MemoryProtection::ReadWrite);
    check(heap_reserved == age::runtime::layout::kGuestHeapBase,
          "quartz: guest heap region reserved");
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    auto& mem = process.memory();
    const std::uint32_t buf = mem.virtual_alloc(0x1000u);
    check(buf != 0u, "quartz: scratch page allocated");
    if (buf == 0u) return;

    auto put_guid = [&](std::uint32_t ea, const std::uint8_t g[16]) {
        for (std::uint32_t i = 0u; i < 16u; ++i) {
            write_byte(process, ea + i, g[i]);
        }
    };
    auto read_u32 = [&](std::uint32_t ea) {
        return mem.rd32(ea).value_or(0u);
    };
    auto call_qi = [&](std::uint32_t obj, const std::uint8_t iid[16],
                       std::uint32_t* out_obj) -> std::uint32_t {
        const std::uint32_t iid_ea = buf + 0x100u;
        const std::uint32_t ppv_ea = buf + 0x200u;
        put_guid(iid_ea, iid);
        write_u32(process, ppv_ea, 0xDEADBEEFu);
        const std::uint32_t vt = read_u32(obj);
        const auto fn =
            age::runtime::dynamic_dispatch::resolve_fn<std::uint32_t(
                std::uint32_t, std::uint32_t, std::uint32_t)>(read_u32(vt + 0x00u));
        const std::uint32_t hr = fn(obj, iid_ea, ppv_ea);
        if (out_obj != nullptr) *out_obj = read_u32(ppv_ea);
        return hr;
    };
    auto call_release = [&](std::uint32_t obj) -> std::uint32_t {
        const std::uint32_t vt = read_u32(obj);
        const auto fn =
            age::runtime::dynamic_dispatch::resolve_fn<std::uint32_t(std::uint32_t)>(
                read_u32(vt + 0x08u));
        return fn(obj);
    };

    static constexpr std::uint8_t kClsidFilterGraph[16] = {
        0xB3, 0xEB, 0x36, 0xE4, 0x4F, 0x52, 0xCE, 0x11,
        0x9F, 0x53, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kClsidAmMultiMediaStream[16] = {
        0xE5, 0x7C, 0xC4, 0x49, 0xA4, 0x9B, 0xD0, 0x11,
        0x82, 0x12, 0x00, 0xC0, 0x4F, 0xC3, 0x2C, 0x45};
    static constexpr std::uint8_t kClsidMemoryAllocator[16] = {
        0xC0, 0x1C, 0x65, 0x1E, 0x99, 0xB1, 0xD0, 0x11,
        0x82, 0x12, 0x00, 0xC0, 0x4F, 0xC3, 0x2C, 0x45};

    static constexpr std::uint8_t kIidGraphBuilder[16] = {
        0xA9, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidMediaControl[16] = {
        0xB1, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidMediaEvent[16] = {
        0xB6, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidMediaSeeking[16] = {
        0x80, 0x38, 0xB7, 0x36, 0xC8, 0xC2, 0xCF, 0x11,
        0x8B, 0x46, 0x00, 0x80, 0x5F, 0x6C, 0xEF, 0x60};
    static constexpr std::uint8_t kIidMediaPosition[16] = {
        0xB2, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidVideoWindow[16] = {
        0xB4, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidBasicAudio[16] = {
        0xB3, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidBasicVideo[16] = {
        0xB5, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
        0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70};
    static constexpr std::uint8_t kIidAmMultiMediaStream[16] = {
        0x5C, 0x59, 0xBE, 0xBE, 0x6F, 0x9A, 0xD0, 0x11,
        0x8F, 0xDE, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D};
    static constexpr std::uint8_t kIidUnknownEngine[16] = {
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
        0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01};

    const std::uint32_t clsid_ea = buf + 0x00u;
    const std::uint32_t iid_ea = buf + 0x20u;
    const std::uint32_t ppv_ea = buf + 0x40u;
    const std::uint32_t out_ea = buf + 0x60u;

    // 1. CLSID_FilterGraph + IID_IGraphBuilder -> QI all 7 sibling interfaces.
    put_guid(clsid_ea, kClsidFilterGraph);
    put_guid(iid_ea, kIidGraphBuilder);
    write_u32(process, ppv_ea, 0u);
    check(age::runtime::win32::ole32::CoCreateInstance(
              *thread, clsid_ea, 0u, 1u, iid_ea, ppv_ea) == 0u,
          "quartz: CoCreateInstance(CLSID_FilterGraph, IID_IGraphBuilder) == S_OK");
    const std::uint32_t graph = read_u32(ppv_ea);
    check(graph != 0u, "quartz: IGraphBuilder non-null");

    std::uint32_t mc = 0u, me = 0u, ms = 0u, mp = 0u, vw = 0u, ba = 0u, bv = 0u;
    check(call_qi(graph, kIidMediaControl, &mc) == 0u && mc != 0u,
          "quartz: QI IMediaControl");
    check(call_qi(graph, kIidMediaEvent, &me) == 0u && me != 0u,
          "quartz: QI IMediaEvent");
    check(call_qi(graph, kIidMediaSeeking, &ms) == 0u && ms != 0u,
          "quartz: QI IMediaSeeking");
    check(call_qi(graph, kIidMediaPosition, &mp) == 0u && mp != 0u,
          "quartz: QI IMediaPosition");
    check(call_qi(graph, kIidVideoWindow, &vw) == 0u && vw != 0u,
          "quartz: QI IVideoWindow");
    check(call_qi(graph, kIidBasicAudio, &ba) == 0u && ba != 0u,
          "quartz: QI IBasicAudio");
    check(call_qi(graph, kIidBasicVideo, &bv) == 0u && bv != 0u,
          "quartz: QI IBasicVideo");

    // Run / GetState / WaitForCompletion (EC_COMPLETE=1).
    const std::uint32_t mc_vt = read_u32(mc);
    const auto mc_run =
        age::runtime::dynamic_dispatch::resolve_fn<std::uint32_t(std::uint32_t)>(
            read_u32(mc_vt + 0x1Cu));
    const auto mc_get_state =
        age::runtime::dynamic_dispatch::resolve_fn<std::uint32_t(
            std::uint32_t, std::uint32_t, std::uint32_t)>(read_u32(mc_vt + 0x28u));
    check(mc_run(mc) == 0u, "quartz: IMediaControl::Run == S_OK");
    write_u32(process, out_ea, 99u);
    check(mc_get_state(mc, 0u, out_ea) == 0u && read_u32(out_ea) == 2u,
          "quartz: IMediaControl::GetState reports running (2)");

    const std::uint32_t me_vt = read_u32(me);
    const auto me_wait =
        age::runtime::dynamic_dispatch::resolve_fn<std::uint32_t(
            std::uint32_t, std::uint32_t, std::uint32_t)>(read_u32(me_vt + 0x24u));
    write_u32(process, out_ea, 0u);
    check(me_wait(me, 0xFFFFFFFFu, out_ea) == 0u && read_u32(out_ea) == 1u,
          "quartz: IMediaEvent::WaitForCompletion returns EC_COMPLETE (1)");

    check(call_release(bv) == 0u, "quartz: release IBasicVideo");
    check(call_release(ba) == 0u, "quartz: release IBasicAudio");
    check(call_release(vw) == 0u, "quartz: release IVideoWindow");
    check(call_release(mp) == 0u, "quartz: release IMediaPosition");
    check(call_release(ms) == 0u, "quartz: release IMediaSeeking");
    check(call_release(me) == 0u, "quartz: release IMediaEvent");
    check(call_release(mc) == 0u, "quartz: release IMediaControl");
    check(call_release(graph) == 0u, "quartz: release IGraphBuilder");

    // 2. CLSID_AMMultiMediaStream + IID_IAMMultiMediaStream; unknown IID -> E_NOINTERFACE.
    put_guid(clsid_ea, kClsidAmMultiMediaStream);
    put_guid(iid_ea, kIidAmMultiMediaStream);
    write_u32(process, ppv_ea, 0u);
    check(age::runtime::win32::ole32::CoCreateInstance(
              *thread, clsid_ea, 0u, 1u, iid_ea, ppv_ea) == 0u,
          "quartz: CoCreateInstance(CLSID_AMMultiMediaStream) == S_OK");
    const std::uint32_t ams = read_u32(ppv_ea);
    check(ams != 0u, "quartz: IAMMultiMediaStream non-null");
    std::uint32_t bad_obj = 0xDEADBEEFu;
    check(call_qi(ams, kIidUnknownEngine, &bad_obj) == 0x80004002u &&
              bad_obj == 0u,
          "quartz: IAMMultiMediaStream unknown IID returns E_NOINTERFACE");
    check(call_release(ams) == 0u, "quartz: release IAMMultiMediaStream");

    // 3. CLSID_MemoryAllocator -> CLASS_E_CLASSNOTAVAILABLE.
    put_guid(clsid_ea, kClsidMemoryAllocator);
    put_guid(iid_ea, kIidGraphBuilder);
    write_u32(process, ppv_ea, 0xDEADBEEFu);
    check(age::runtime::win32::ole32::CoCreateInstance(
              *thread, clsid_ea, 0u, 1u, iid_ea, ppv_ea) == 0x80040111u &&
              read_u32(ppv_ea) == 0u,
          "quartz: CLSID_MemoryAllocator returns CLASS_E_CLASSNOTAVAILABLE");
}

void guard_batch2b_semaphore_wait(ProcessState& process, std::uint32_t base) {
    namespace k32 = age::runtime::win32::kernel32;
    auto* thread = age::runtime::try_current_thread();
    check(thread != nullptr, "batch2b: active thread");
    if (thread == nullptr) return;

    const std::uint32_t prev_ea = base + 0x100u;
    const std::uint32_t handles_ea = base + 0x110u;

    // WaitForSingleObject on SemaphoreState (HandleTag::Mutex).
    const std::uint32_t sem = k32::CreateSemaphoreA(*thread, 0u, 1u, 2u, 0u);
    check(sem != 0u, "batch2b: CreateSemaphoreA(1, 2) succeeds");
    check(k32::WaitForSingleObject(*thread, sem, 0u) == 0u,
          "batch2b: WaitForSingleObject(sem) acquires initial count");
    check(k32::WaitForSingleObject(*thread, sem, 0u) == 258u,
          "batch2b: WaitForSingleObject(sem, 0) times out when count == 0");

    write_u32(process, prev_ea, 99u);
    check(k32::ReleaseSemaphore(*thread, sem, 1u, prev_ea) == 1u &&
              process.memory().rd32(prev_ea).value_or(99u) == 0u,
          "batch2b: ReleaseSemaphore(1) writes prev count 0");
    check(k32::WaitForSingleObject(*thread, sem, 0u) == 0u,
          "batch2b: WaitForSingleObject(sem) acquires released count");

    // WaitForMultipleObjects (wait_all=FALSE) with event + semaphore.
    const std::uint32_t ev = k32::CreateEventA(*thread, 0u, 1u, 0u, 0u);
    check(ev != 0u, "batch2b: CreateEventA succeeds");
    check(k32::ReleaseSemaphore(*thread, sem, 1u, 0u) == 1u,
          "batch2b: ReleaseSemaphore(1) for WFMO any");
    write_u32(process, handles_ea + 0u, ev);
    write_u32(process, handles_ea + 4u, sem);
    check(k32::WaitForMultipleObjects(*thread, 2u, handles_ea, 0u, 0u) == 1u,
          "batch2b: WFMO(any) returns WAIT_OBJECT_0+1 for semaphore");
    check(k32::WaitForMultipleObjects(*thread, 2u, handles_ea, 0u, 0u) == 258u,
          "batch2b: WFMO(any) times out after semaphore consumed");

    // WaitForMultipleObjects (wait_all=TRUE) with duplicate semaphore handles.
    check(k32::SetEvent(*thread, ev) == 1u, "batch2b: SetEvent succeeds");
    write_u32(process, handles_ea + 0u, sem);
    write_u32(process, handles_ea + 4u, sem);
    check(k32::WaitForMultipleObjects(*thread, 2u, handles_ea, 1u, 0u) == 258u,
          "batch2b: WFMO(all) times out when count == 0");
    check(k32::ReleaseSemaphore(*thread, sem, 1u, 0u) == 1u,
          "batch2b: ReleaseSemaphore(1) for duplicate WFMO(all)");
    check(k32::WaitForMultipleObjects(*thread, 2u, handles_ea, 1u, 0u) == 258u,
          "batch2b: WFMO(all, [sem, sem]) requires count >= 2");
    check(k32::ReleaseSemaphore(*thread, sem, 1u, 0u) == 1u,
          "batch2b: ReleaseSemaphore(1) brings count to 2");
    check(k32::WaitForMultipleObjects(*thread, 2u, handles_ea, 1u, 0u) == 0u,
          "batch2b: WFMO(all, [sem, sem]) succeeds when count == 2");
    check(k32::WaitForSingleObject(*thread, sem, 0u) == 258u,
          "batch2b: WFMO(all, [sem, sem]) consumed both counts");

    check(k32::CloseHandle(*thread, ev) == 1u, "batch2b: CloseHandle(ev)");
    check(k32::CloseHandle(*thread, sem) == 1u, "batch2b: CloseHandle(sem)");
}

void guard_mmio_open_borrowed_handle(ProcessState& process,
                                     std::uint32_t base) {
    namespace k32 = age::runtime::win32::kernel32;
    namespace wmm = age::runtime::win32::winmm;
    auto* thread = age::runtime::try_current_thread();
    check(thread != nullptr, "mmio-borrowed: active thread");
    if (thread == nullptr) return;

    namespace fs = std::filesystem;
    const fs::path temp_dir =
        fs::temp_directory_path() / "age-engine-mmio-borrowed-guard";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir, ec);
    check(!ec, "mmio-borrowed: create temp overlay dir");

    // 4-byte prefix + RIFF/WAVE(fmt + data) + 4-byte tail.
    const std::uint8_t file_bytes[] = {
        'S',  'K',  'I',  'P',
        'R',  'I',  'F',  'F',  28u, 0u,  0u,  0u,
        'W',  'A',  'V',  'E',
        'f',  'm',  't',  ' ',  4u,  0u,  0u,  0u,
        0x01, 0x00, 0x01, 0x00,
        'd',  'a',  't',  'a',  4u,  0u,  0u,  0u,
        0xAA, 0xBB, 0xCC, 0xDD,
        'T',  'A',  'I',  'L',
    };
    const fs::path wav_path = temp_dir / "test.wav";
    {
        FILE* fp = std::fopen(wav_path.string().c_str(), "wb");
        check(fp != nullptr, "mmio-borrowed: create temp wav");
        if (fp == nullptr) return;
        const std::size_t put =
            std::fwrite(file_bytes, 1u, sizeof(file_bytes), fp);
        std::fclose(fp);
        check(put == sizeof(file_bytes), "mmio-borrowed: write temp wav");
    }

    const fs::path prev_appdata = process.vfs().appdata_root();
    process.vfs().set_appdata_root(temp_dir);

    const std::uint32_t path_ea = base + 0x100u;
    const std::uint32_t mmioinfo_ea = base + 0x140u;
    const std::uint32_t ck_riff_ea = base + 0x1A0u;
    const std::uint32_t ck_data_ea = base + 0x1C0u;
    const std::uint32_t buf_ea = base + 0x1E0u;
    const std::uint32_t read_ea = base + 0x1F0u;

    const char name[] = "test.wav";
    write_bytes(process, path_ea, name, sizeof(name));

    const std::uint32_t h_file = k32::CreateFileA(
        *thread, path_ea, 0x80000000u /*GENERIC_READ*/, 1u /*FILE_SHARE_READ*/,
        0u, 3u /*OPEN_EXISTING*/, 0u, 0u);
    check(h_file != 0xFFFFFFFFu && h_file != 0u,
          "mmio-borrowed: CreateFileA succeeds");

    const std::uint32_t seeked =
        k32::SetFilePointer(*thread, h_file, 4u, 0u, 0u /*FILE_BEGIN*/);
    check(seeked == 4u, "mmio-borrowed: SetFilePointer to offset 4");

    fill_bytes(process, mmioinfo_ea, 72u, 0u);
    write_u32(process, mmioinfo_ea + 48u /*adwInfo[0]*/, h_file);

    const std::uint32_t hmmio = wmm::mmioOpenA(*thread, 0u, mmioinfo_ea, 0u);
    check(hmmio != 0u, "mmio-borrowed: mmioOpenA(NULL, adwInfo[0]=hFile) succeeds");
    check(process.memory().rd32(mmioinfo_ea + 12u).value_or(99u) == 0u,
          "mmio-borrowed: wErrorRet == 0");
    check(process.memory().rd32(mmioinfo_ea + 68u).value_or(0u) == hmmio,
          "mmio-borrowed: mmioinfo.hmmio == hmmio");

    // MMIO_FINDRIFF (0x20) for 'WAVE'
    fill_bytes(process, ck_riff_ea, 20u, 0u);
    write_u32(process, ck_riff_ea + 8u, 0x45564157u /*'WAVE'*/);
    check(wmm::mmioDescend(*thread, hmmio, ck_riff_ea, 0u, 0x20u) == 0u,
          "mmio-borrowed: mmioDescend(RIFF/WAVE) succeeds");
    check(process.memory().rd32(ck_riff_ea + 0u).value_or(0u) ==
              0x46464952u /*'RIFF'*/,
          "mmio-borrowed: RIFF ckid");
    check(process.memory().rd32(ck_riff_ea + 4u).value_or(0u) == 24u,
          "mmio-borrowed: RIFF data size == 24");

    // MMIO_FINDCHUNK (0x10) for 'data'
    fill_bytes(process, ck_data_ea, 20u, 0u);
    write_u32(process, ck_data_ea + 0u, 0x61746164u /*'data'*/);
    check(wmm::mmioDescend(*thread, hmmio, ck_data_ea, ck_riff_ea, 0x10u) == 0u,
          "mmio-borrowed: mmioDescend(data) succeeds");
    check(process.memory().rd32(ck_data_ea + 4u).value_or(0u) == 4u,
          "mmio-borrowed: data size == 4");

    fill_bytes(process, buf_ea, 4u, 0u);
    check(wmm::mmioRead(*thread, hmmio, buf_ea, 4u) == 4u,
          "mmio-borrowed: mmioRead returns 4");
    check(read_byte(process, buf_ea + 0u) == 0xAAu &&
              read_byte(process, buf_ea + 1u) == 0xBBu &&
              read_byte(process, buf_ea + 2u) == 0xCCu &&
              read_byte(process, buf_ea + 3u) == 0xDDu,
          "mmio-borrowed: mmioRead payload matches");

    check(wmm::mmioClose(*thread, hmmio, 0u) == 0u,
          "mmio-borrowed: mmioClose succeeds");

    // Handle must still be open and positioned right before "TAIL".
    fill_bytes(process, buf_ea, 4u, 0u);
    write_u32(process, read_ea, 0u);
    check(k32::ReadFile(*thread, h_file, buf_ea, 4u, read_ea, 0u) == 1u &&
              process.memory().rd32(read_ea).value_or(0u) == 4u &&
              bytes_are(process, buf_ea, "TAIL", 4u),
          "mmio-borrowed: ReadFile after mmioClose still succeeds at TAIL");
    check(k32::CloseHandle(*thread, h_file) == 1u,
          "mmio-borrowed: CloseHandle succeeds");

    // Invalid handle returns NULL and MMIOERR_INVALIDFILE (272).
    fill_bytes(process, mmioinfo_ea, 72u, 0u);
    write_u32(process, mmioinfo_ea + 48u, 0xDEADBEEFu);
    check(wmm::mmioOpenA(*thread, 0u, mmioinfo_ea, 0u) == 0u &&
              process.memory().rd32(mmioinfo_ea + 12u).value_or(0u) == 272u,
          "mmio-borrowed: invalid handle returns MMIOERR_INVALIDFILE");

    process.vfs().set_appdata_root(prev_appdata);
    fs::remove_all(temp_dir, ec);
}

void guard_appdata_fs_and_find_cp932(ProcessState& process, std::uint32_t base) {
    namespace fs = std::filesystem;
    namespace k32 = age::runtime::win32::kernel32;
    namespace sh32 = age::runtime::win32::shell32;

    std::error_code ec;
    const fs::path temp_dir =
        fs::temp_directory_path(ec) / "age_engine_appdata_fs_guard";
    fs::remove_all(temp_dir, ec);
    const fs::path appdata_dir = temp_dir / "appdata";
    fs::create_directories(appdata_dir, ec);
    check(!ec, "appdata_fs: create temp appdata root");

    const fs::path prev_appdata = process.vfs().appdata_root();
    process.vfs().set_appdata_root(appdata_dir);

    auto& thread = age::runtime::current_thread();
    const std::uint32_t path_ea = base + 0x100u;
    const std::uint32_t path2_ea = base + 0x300u;
    const std::uint32_t data_ea = base + 0x500u;
    const std::uint32_t count_ea = base + 0x700u;
    const std::uint32_t find_ea = base + 0x800u;

    auto write_cstr = [&](std::uint32_t ea, std::string_view text) {
        write_bytes(process, ea, text.data(), text.size());
        write_byte(process, ea + static_cast<std::uint32_t>(text.size()), 0u);
    };

    // Materialize Local / Roaming / Documents via SHGetFolderPathA(..., CREATE).
    check(sh32::SHGetFolderPathA(thread, 0u, 0x801Cu, 0u, 0u, path_ea) == 0u,
          "appdata_fs: SHGetFolderPathA Local|CREATE succeeds");
    check(sh32::SHGetFolderPathA(thread, 0u, 0x801Au, 0u, 0u, path_ea) == 0u,
          "appdata_fs: SHGetFolderPathA Roaming|CREATE succeeds");
    check(sh32::SHGetFolderPathA(thread, 0u, 0x8005u, 0u, 0u, path_ea) == 0u,
          "appdata_fs: SHGetFolderPathA Documents|CREATE succeeds");

    // CreateDirectoryA + CreateFileA + GetFileAttributesA on all three special roots.
    write_cstr(path_ea, "C:\\Users\\Amayui\\AppData\\Local\\Save");
    check(k32::CreateDirectoryA(thread, path_ea, 0u) == 1u &&
              fs::is_directory(appdata_dir / "Local" / "Save", ec),
          "appdata_fs: CreateDirectoryA maps AppData\\Local\\Save -> Local/Save");

    write_cstr(path_ea, "c:/users/amayui/appdata/roaming/cfg.ini");
    const std::uint32_t h_roam =
        k32::CreateFileA(thread, path_ea, 0x40000000u, 0u, 0u, 2u, 0x80u, 0u);
    check(h_roam != 0xFFFFFFFFu && k32::CloseHandle(thread, h_roam) == 1u &&
              fs::exists(appdata_dir / "Roaming" / "cfg.ini", ec),
          "appdata_fs: CreateFileA maps lowercase AppData/Roaming -> Roaming");

    write_cstr(path_ea, "C:\\Users\\Amayui\\Documents\\note.txt");
    const std::uint32_t h_doc =
        k32::CreateFileA(thread, path_ea, 0x40000000u, 0u, 0u, 2u, 0x80u, 0u);
    check(h_doc != 0xFFFFFFFFu && k32::CloseHandle(thread, h_doc) == 1u &&
              fs::exists(appdata_dir / "Documents" / "note.txt", ec),
          "appdata_fs: CreateFileA maps Documents -> Documents");

    check(!fs::exists(appdata_dir / "Users", ec),
          "appdata_fs: no stray Users directory created under appdata");

    // Boundary check: AppData\LocalLow must NOT be rewritten to LocalLow.
    write_cstr(path_ea, "C:\\Users\\Amayui\\AppData\\LocalLow");
    check(k32::GetFileAttributesA(thread, path_ea) == 0xFFFFFFFFu,
          "appdata_fs: AppData\\LocalLow is not mapped to Local");

    // Write / Copy / Move / Delete under AppData\Local\Save.
    write_cstr(path_ea, "C:\\Users\\Amayui\\AppData\\Local\\Save\\slot01.sav");
    const std::uint32_t h_save =
        k32::CreateFileA(thread, path_ea, 0xC0000000u, 0u, 0u, 2u, 0x80u, 0u);
    check(h_save != 0xFFFFFFFFu, "appdata_fs: CreateFileA creates slot01.sav");
    write_bytes(process, data_ea, "SAVE", 4u);
    write_u32(process, count_ea, 0u);
    check(k32::WriteFile(thread, h_save, data_ea, 4u, count_ea, 0u) == 1u &&
              process.memory().rd32(count_ea).value_or(0u) == 4u &&
              k32::CloseHandle(thread, h_save) == 1u,
          "appdata_fs: WriteFile + CloseHandle succeeds");

    check(k32::GetFileAttributesA(thread, path_ea) != 0xFFFFFFFFu,
          "appdata_fs: GetFileAttributesA finds slot01.sav under Local");

    write_cstr(path2_ea, "C:\\Users\\Amayui\\AppData\\Local\\Save\\slot02.sav");
    check(k32::CopyFileA(thread, path_ea, path2_ea, 1u) == 1u &&
              fs::exists(appdata_dir / "Local" / "Save" / "slot02.sav", ec),
          "appdata_fs: CopyFileA works under AppData\\Local");

    write_cstr(path_ea, "C:\\Users\\Amayui\\AppData\\Local\\Save\\slot03.sav");
    check(k32::MoveFileA(thread, path2_ea, path_ea) == 1u &&
              !fs::exists(appdata_dir / "Local" / "Save" / "slot02.sav", ec) &&
              fs::exists(appdata_dir / "Local" / "Save" / "slot03.sav", ec),
          "appdata_fs: MoveFileA works under AppData\\Local");
    check(k32::DeleteFileA(thread, path_ea) == 1u &&
              !fs::exists(appdata_dir / "Local" / "Save" / "slot03.sav", ec),
          "appdata_fs: DeleteFileA works under AppData\\Local");

    // Seed UTF-8 Japanese files under Local/Save and enumerate via FindFirstFileA.
    check(process.vfs().write_file(
              k32::fs_path_from_utf8("Local/Save/表示.txt"), "HYOUJI"),
          "appdata_fs: seed UTF-8 表示.txt");
    check(process.vfs().write_file(
              k32::fs_path_from_utf8("Local/Save/能力.dat"), "NOURYOKU"),
          "appdata_fs: seed UTF-8 能力.dat");

    write_cstr(path_ea, "C:\\Users\\Amayui\\AppData\\Local\\Save\\*");
    std::vector<std::string> found_names;
    const std::uint32_t h_find = k32::FindFirstFileA(thread, path_ea, find_ea);
    check(h_find != 0xFFFFFFFFu,
          "appdata_fs: FindFirstFileA finds files under AppData\\Local\\Save");
    if (h_find != 0xFFFFFFFFu) {
        auto read_find_name = [&]() {
            std::string name;
            for (std::uint32_t i = 0u; i < 260u; ++i) {
                const auto ch = process.memory().rd8(find_ea + 0x2Cu + i);
                if (!ch.has_value() || *ch == 0u) break;
                name.push_back(static_cast<char>(*ch));
            }
            return name;
        };
        found_names.push_back(read_find_name());
        while (k32::FindNextFileA(thread, h_find, find_ea) != 0u) {
            found_names.push_back(read_find_name());
        }
        check(k32::FindClose(thread, h_find) == 1u,
              "appdata_fs: FindClose succeeds");
    }

    const std::string cp932_hyouji = "\x95\x5C\x8E\xA6.txt";
    const std::string cp932_nouryoku = "\x94\x5C\x97\xCD.dat";
    check(found_names.size() == 3u,
          "appdata_fs: FindFirstFileA/FindNextFileA yields all 3 files");
    check(std::find(found_names.begin(), found_names.end(), "slot01.sav") !=
              found_names.end(),
          "appdata_fs: FindNextFileA includes slot01.sav");
    check(std::find(found_names.begin(), found_names.end(), cp932_hyouji) !=
              found_names.end(),
          "appdata_fs: WIN32_FIND_DATAA.cFileName encodes 表示.txt as CP932");
    check(std::find(found_names.begin(), found_names.end(), cp932_nouryoku) !=
              found_names.end(),
          "appdata_fs: WIN32_FIND_DATAA.cFileName encodes 能力.dat as CP932");

    // Round-trip: open the CP932 cFileName returned by FindFirstFileA with CreateFileA.
    const std::string reopen_guest =
        "C:\\Users\\Amayui\\AppData\\Local\\Save\\" + cp932_hyouji;
    write_cstr(path_ea, reopen_guest);
    const std::uint32_t h_jp =
        k32::CreateFileA(thread, path_ea, 0x80000000u, 1u, 0u, 3u, 0x80u, 0u);
    check(h_jp != 0xFFFFFFFFu,
          "appdata_fs: CreateFileA reopens CP932 cFileName from FindFirstFileA");
    if (h_jp != 0xFFFFFFFFu) {
        fill_bytes(process, data_ea, 8u, 0u);
        write_u32(process, count_ea, 0u);
        check(k32::ReadFile(thread, h_jp, data_ea, 6u, count_ea, 0u) == 1u &&
                  process.memory().rd32(count_ea).value_or(0u) == 6u &&
                  bytes_are(process, data_ea, "HYOUJI", 6u),
              "appdata_fs: ReadFile reads 表示.txt contents after CP932 round-trip");
        check(k32::CloseHandle(thread, h_jp) == 1u,
              "appdata_fs: CloseHandle succeeds on Japanese save file");
    }

    process.vfs().set_appdata_root(prev_appdata);
    fs::remove_all(temp_dir, ec);
}

}  // namespace

int main() {
    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    const std::uint32_t base = process.memory().virtual_alloc(0x2000u);
    check(base != 0u, "arena: two-page allocation succeeds");

    guard_arena_ranges(process, base);
    guard_itoa_s(process, base);
    guard_crt_math(process, base);
    guard_crt_locale(process, base);
    guard_vfs_cp932_paths(process, base);
    guard_enum_font_families();
    guard_batch2a_win32_shims();
    guard_batch2b_semaphore_wait(process, base);
    guard_mmio_open_borrowed_handle(process, base);
    guard_appdata_fs_and_find_cp932(process, base);
    guard_quartz_dshow_com();
    guard_memset(process, base);
    guard_strlen(process, base);
    guard_initterm_e(process, base);
    guard_is_nonwritable_in_current_image(process);
    guard_cinit(process);
    guard_memcpy_impl("_memcpy: returns dst", &age::generated::guest_fn_004E74B0,
                      process, base);
    guard_memcpy_impl("_memcpy_0: returns dst",
                      &age::generated::guest_fn_004E78E0, process, base);
    {
        // CRT string host_overrides (crt_string.cpp)
        const auto put_bytes = [&](std::uint32_t addr,
                                   const std::vector<std::uint8_t>& bs) {
            for (std::size_t i = 0; i < bs.size(); ++i) {
                write_byte(process, addr + static_cast<std::uint32_t>(i),
                           bs[i]);
            }
        };
        const std::uint32_t s = base + 0x700u;
        const std::uint32_t t = base + 0x740u;

        // _strstr (0x004E6F30): empty needle returns haystack without reading
        // haystack memory.
        put_bytes(t, {0x00u});
        check(age::generated::guest_fn_004E6F30(0x00000000u, t) == 0x00000000u,
              "strstr: empty needle returns unmapped haystack untouched");
        put_bytes(s, {'a', 'a', 'a', 'b', 'c', 0x00u});
        put_bytes(t, {'a', 'a', 'b', 0x00u});
        check(age::generated::guest_fn_004E6F30(s, t) == s + 1u,
              "strstr: partial prefix overlap matches at +1");
        put_bytes(t, {'a', 'a', 'a', 0x00u});
        check(age::generated::guest_fn_004E6F30(s, t) == s,
              "strstr: match at start");
        put_bytes(t, {'b', 'c', 0x00u});
        check(age::generated::guest_fn_004E6F30(s, t) == s + 3u,
              "strstr: match at end");
        put_bytes(t, {'x', 'y', 0x00u});
        check(age::generated::guest_fn_004E6F30(s, t) == 0u,
              "strstr: missing needle returns 0");

        // _strcspn (0x004F7C70)
        put_bytes(s, {'a', 'b', 0xFEu, 'd', 0x00u});
        put_bytes(t, {0x00u});
        check(age::generated::guest_fn_004F7C70(s, t) == 4u,
              "strcspn: empty control returns full length");
        put_bytes(t, {0xFEu, 'z', 0x00u});
        check(age::generated::guest_fn_004F7C70(s, t) == 2u,
              "strcspn: matches high-bit unsigned byte");
        put_bytes(t, {'a', 0x00u});
        check(age::generated::guest_fn_004F7C70(s, t) == 0u,
              "strcspn: match at index 0");
        put_bytes(t, {'x', 'y', 0x00u});
        check(age::generated::guest_fn_004F7C70(s, t) == 4u,
              "strcspn: no match returns full length");
        put_bytes(s, {0x00u});
        check(age::generated::guest_fn_004F7C70(s, t) == 0u,
              "strcspn: empty string returns 0");

        // _strpbrk (0x004F9AB0)
        put_bytes(s, {'a', 'b', 0xFDu, 'd', 0x00u});
        put_bytes(t, {0x00u});
        check(age::generated::guest_fn_004F9AB0(s, t) == 0u,
              "strpbrk: empty control returns 0");
        put_bytes(t, {'z', 0xFDu, 0x00u});
        check(age::generated::guest_fn_004F9AB0(s, t) == s + 2u,
              "strpbrk: matches high-bit byte");
        put_bytes(t, {'x', 'y', 0x00u});
        check(age::generated::guest_fn_004F9AB0(s, t) == 0u,
              "strpbrk: no match returns 0");

        // _strrchr (0x00506A30)
        put_bytes(s, {'a', 'b', 'a', 0xFEu, 'c', 0x00u});
        check(age::generated::guest_fn_00506A30(s, 0x12340061u) == s + 2u,
              "strrchr: returns last match and masks ch to low byte");
        check(age::generated::guest_fn_00506A30(s, 0xFEu) == s + 3u,
              "strrchr: matches high-bit unsigned byte");
        check(age::generated::guest_fn_00506A30(s, 0u) == s + 5u,
              "strrchr: ch == 0 returns terminating NUL EA");
        check(age::generated::guest_fn_00506A30(s, 'z') == 0u,
              "strrchr: missing byte returns 0");
    }
    {
        // 64-bit divmod runtime helpers backing __alldvrm / __aulldvrm.
        const auto pack64 = [](std::uint32_t lo, std::uint32_t hi) {
            return (static_cast<std::uint64_t>(hi) << 32) | lo;
        };
        const auto check_s = [&](std::int64_t a, std::int64_t b,
                                 std::uint64_t q, std::uint64_t r,
                                 const char* label) {
            const auto au = static_cast<std::uint64_t>(a);
            const auto bu = static_cast<std::uint64_t>(b);
            const auto res = age::generated::rt::sdivmod64(
                static_cast<std::uint32_t>(au),
                static_cast<std::uint32_t>(au >> 32),
                static_cast<std::uint32_t>(bu),
                static_cast<std::uint32_t>(bu >> 32));
            check(pack64(res.q_lo, res.q_hi) == q &&
                      pack64(res.r_lo, res.r_hi) == r,
                  label);
        };
        const auto check_u = [&](std::uint64_t a, std::uint64_t b,
                                 std::uint64_t q, std::uint64_t r,
                                 const char* label) {
            const auto res = age::generated::rt::udivmod64(
                static_cast<std::uint32_t>(a),
                static_cast<std::uint32_t>(a >> 32),
                static_cast<std::uint32_t>(b),
                static_cast<std::uint32_t>(b >> 32));
            check(pack64(res.q_lo, res.q_hi) == q &&
                      pack64(res.r_lo, res.r_hi) == r,
                  label);
        };

        check_s(17, 5, 3u, 2u, "sdivmod64: +/+");
        check_s(-17, 5, static_cast<std::uint64_t>(-3),
                static_cast<std::uint64_t>(-2), "sdivmod64: -/+");
        check_s(17, -5, static_cast<std::uint64_t>(-3), 2u, "sdivmod64: +/-");
        check_s(-17, -5, 3u, static_cast<std::uint64_t>(-2), "sdivmod64: -/-");
        check_s(0x0000000500000007LL, 3LL, 0x00000001AAAAAAADULL, 0u,
                "sdivmod64: >32-bit quotient");
        check_s(-0x0000000500000007LL, 0x0000000200000000LL,
                static_cast<std::uint64_t>(-2),
                static_cast<std::uint64_t>(-0x0000000100000007LL),
                "sdivmod64: >32-bit remainder");
        check_s(std::numeric_limits<std::int64_t>::min(), -1LL,
                0x8000000000000000ULL, 0u, "sdivmod64: INT64_MIN / -1");

        check_u(std::numeric_limits<std::uint64_t>::max(), 10ULL,
                1844674407370955161ULL, 5ULL, "udivmod64: UINT64_MAX / 10");
        check_u(0x0000000700000009ULL, 0x0000000200000001ULL, 3ULL,
                0x0000000100000006ULL, "udivmod64: >32-bit remainder");
    }

    if (g_failures != 0) {
        std::printf("%d host-fns guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine-host-fns guard: all checks passed\n");
    return 0;
}
