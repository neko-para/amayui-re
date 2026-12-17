// Module 01 (loader) L1 probe: fixed-base PE32 image mapping into the 04 arena.
//
// The run builds a minimal synthetic PE32 x86 fixture in memory (PE headers,
// an executable raw-backed section with raw padding beyond VirtualSize, a
// raw-backed writable data section with a zero tail, a zero-raw BSS section,
// one import slot and a present-but-never-applied .reloc directory), maps it
// at its fixed ImageBase, and verifies byte-for-byte headers/sections/BSS,
// the Arena region/page state and permissions, that the import slot keeps its
// file value, and that a second mapping at the same fixed base fails without
// disturbing the first. Nothing here reads the game assets.

#include "loader/image_map.h"
#include "loader/pe_image.h"
#include "memory/arena.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

namespace loader = age::engine::loader;
namespace mem = age::engine::mem;
using age::engine::ModuleId;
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

// ---- synthetic PE32 fixture layout ----------------------------------------

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;  // 0x178
constexpr u32 kFileSize = 0x900;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x4000;
constexpr u32 kEntryRva = 0x1000;

constexpr u32 kTextVa = 0x1000;
constexpr u32 kTextVsize = 0x200;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kTextRawSize = 0x300;  // > vsize: raw padding must not map

constexpr u32 kDataVa = 0x2000;
constexpr u32 kDataVsize = 0x400;
constexpr u32 kDataRawOffset = 0x700;
constexpr u32 kDataRawSize = 0x200;  // < vsize: tail must be zero

constexpr u32 kBssVa = 0x3000;
constexpr u32 kBssVsize = 0x800;

constexpr u32 kImportDirRva = 0x2000;
constexpr u32 kImportDirSize = 0x40;
constexpr u32 kImportSlotRva = 0x2040;
constexpr u32 kImportDllNameRva = 0x20A0;
constexpr u32 kImportHintNameRva = 0x20C0;
constexpr u32 kRelocDirRva = 0x2180;
constexpr u32 kRelocDirSize = 0x10;

std::size_t file_offset_of_data_rva(u32 rva) {
    return kDataRawOffset + static_cast<std::size_t>(rva - kDataVa);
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

void put_cstr(std::vector<u8>& bytes, std::size_t offset, const char* text) {
    std::memcpy(bytes.data() + offset, text, std::strlen(text) + 1);
}

void set_directory(std::vector<u8>& bytes, u32 index, u32 rva, u32 size) {
    const std::size_t offset = kOptionalOffset + 96u + static_cast<std::size_t>(index) * 8u;
    put_u32(bytes, offset, rva);
    put_u32(bytes, offset + 4, size);
}

void put_section_header(std::vector<u8>& bytes, u32 index, const char* name, u32 vsize, u32 va,
                        u32 raw_size, u32 raw_offset, u32 characteristics) {
    const std::size_t offset = kSectionTableOffset + static_cast<std::size_t>(index) * 40u;
    std::memcpy(bytes.data() + offset, name, std::min<std::size_t>(std::strlen(name), 8));
    put_u32(bytes, offset + 8, vsize);
    put_u32(bytes, offset + 12, va);
    put_u32(bytes, offset + 16, raw_size);
    put_u32(bytes, offset + 20, raw_offset);
    put_u32(bytes, offset + 36, characteristics);
}

std::vector<u8> make_fixture() {
    std::vector<u8> bytes(kFileSize, 0);

    // DOS header + PE/COFF header.
    bytes[0] = 'M';
    bytes[1] = 'Z';
    put_u32(bytes, 0x3C, kPeOffset);
    bytes[kPeOffset + 0] = 'P';
    bytes[kPeOffset + 1] = 'E';
    bytes[kPeOffset + 2] = 0;
    bytes[kPeOffset + 3] = 0;
    put_u16(bytes, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
    put_u16(bytes, kPeOffset + 6, 3);       // NumberOfSections
    put_u32(bytes, kPeOffset + 8, 0x6D30314C);
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, 0x0102);  // EXECUTABLE_IMAGE | 32BIT_MACHINE

    // PE32 optional header.
    put_u16(bytes, kOptionalOffset + 0, 0x010B);
    put_u32(bytes, kOptionalOffset + 16, kEntryRva);
    put_u32(bytes, kOptionalOffset + 20, kTextVa);
    put_u32(bytes, kOptionalOffset + 24, kDataVa);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, 0x1000);  // SectionAlignment
    put_u32(bytes, kOptionalOffset + 36, 0x200);   // FileAlignment
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u16(bytes, kOptionalOffset + 68, 2);     // Subsystem
    put_u16(bytes, kOptionalOffset + 70, 0x0040);  // DYNAMIC_BASE (fact only)
    put_u32(bytes, kOptionalOffset + 72, 0x100000);
    put_u32(bytes, kOptionalOffset + 92, 16);  // NumberOfRvaAndSizes

    set_directory(bytes, 0, 0, 0);
    set_directory(bytes, 1, kImportDirRva, kImportDirSize);
    set_directory(bytes, 5, kRelocDirRva, kRelocDirSize);
    set_directory(bytes, 9, 0, 0);  // no TLS

    put_section_header(bytes, 0, ".text", kTextVsize, kTextVa, kTextRawSize, kTextRawOffset,
                       0x60000020);  // code | execute | read
    put_section_header(bytes, 1, ".data", kDataVsize, kDataVa, kDataRawSize, kDataRawOffset,
                       0xC0000040);  // initialized data | read | write
    put_section_header(bytes, 2, ".bss", kBssVsize, kBssVa, 0, 0,
                       0xC0000080);  // uninitialized data | read | write

    // Deterministic nonzero raw bytes for both raw-backed sections. The .text
    // raw padding [0x600, 0x700) is intentionally nonzero to prove it is not
    // mapped (VirtualSize is only 0x200).
    for (u32 i = 0; i < kTextRawSize; ++i) {
        bytes[kTextRawOffset + i] = static_cast<u8>((i * 7u + 0x11u) & 0xffu);
    }
    for (u32 i = 0; i < kDataRawSize; ++i) {
        bytes[kDataRawOffset + i] = static_cast<u8>((i * 13u + 0x5Au) & 0xffu);
    }

    // Import descriptor 0 at RVA 0x2000: OFT == 0 (FirstThunk is both the name
    // array and the slot array).
    const std::size_t descriptor = file_offset_of_data_rva(kImportDirRva);
    put_u32(bytes, descriptor + 0, 0);
    put_u32(bytes, descriptor + 4, 0);
    put_u32(bytes, descriptor + 8, 0);
    put_u32(bytes, descriptor + 12, kImportDllNameRva);
    put_u32(bytes, descriptor + 16, kImportSlotRva);
    // All-zero terminator descriptor at RVA 0x2014.
    const std::size_t terminator = file_offset_of_data_rva(kImportDirRva + 20);
    for (std::size_t i = 0; i < 20; ++i) {
        bytes[terminator + i] = 0;
    }
    put_u32(bytes, file_offset_of_data_rva(kImportSlotRva), kImportHintNameRva);
    put_u32(bytes, file_offset_of_data_rva(kImportSlotRva + 4), 0);
    put_cstr(bytes, file_offset_of_data_rva(kImportDllNameRva), "KERNEL32.dll");
    put_u16(bytes, file_offset_of_data_rva(kImportHintNameRva), 0x0042);
    put_cstr(bytes, file_offset_of_data_rva(kImportHintNameRva + 2), "ThingA");

    // A syntactically shaped base-relocation block (HIGHLOW at RVA 0x1000).
    // The L0a parser records the directory but never interprets it; mapping
    // must keep these bytes as stored and never apply them.
    const std::size_t reloc = file_offset_of_data_rva(kRelocDirRva);
    put_u32(bytes, reloc + 0, 0x00001000);
    put_u32(bytes, reloc + 4, 0x0000000C);
    put_u16(bytes, reloc + 8, 0x3000);  // IMAGE_REL_BASED_HIGHLOW, offset 0
    put_u16(bytes, reloc + 10, 0);

    // Entry byte (metadata only; nothing executes it).
    bytes[kTextRawOffset] = 0xC3;
    return bytes;
}

std::vector<u8> expected_image(const loader::PeImage& image) {
    std::vector<u8> expected(image.size_of_image, 0);
    std::memcpy(expected.data(), image.bytes.data(), image.size_of_headers);
    for (const loader::PeSection& section : image.sections) {
        const u32 mapped_raw = std::min(section.raw_size, section.vsize);
        if (mapped_raw != 0) {
            std::memcpy(expected.data() + section.va,
                        image.bytes.data() + section.raw_offset, mapped_raw);
        }
    }
    return expected;
}

bool all_zero(const u8* bytes, std::size_t length) {
    for (std::size_t i = 0; i < length; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

const char* prot_name(mem::Prot prot) {
    switch (prot) {
        case mem::Prot::NoAccess:
            return "noaccess";
        case mem::Prot::Read:
            return "read";
        case mem::Prot::ReadWrite:
            return "readwrite";
        case mem::Prot::Execute:
            return "execute";
        case mem::Prot::ReadExecute:
            return "readexecute";
        case mem::Prot::ReadWriteExecute:
            return "readwriteexecute";
    }
    return "?";
}

// A rejected mapping must report a non-empty reason, leave the output
// descriptor untouched, and not reserve/commit anything in the Arena.
void expect_rejected(const loader::PeImage& image, const char* label, const char* mention,
                     u32 unchanged_base) {
    mem::Arena arena;
    std::string init_error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &init_error);
    if (!init.ok) {
        std::fprintf(stderr, "FAIL [%s]: arena init failed: %s\n", label, init_error.c_str());
        ++g_failures;
        return;
    }
    loader::ImageMap out;
    out.base = 0xDEADBEEFu;
    out.size = 0x1234u;
    out.module = 0x99u;
    std::string error = "sentinel";
    const bool ok = loader::map_pe_image(arena, image, 42, &out, &error);
    if (ok) {
        std::fprintf(stderr, "FAIL [%s]: invalid image was mapped\n", label);
        ++g_failures;
    }
    if (error.empty() || error == "sentinel") {
        std::fprintf(stderr, "FAIL [%s]: rejection has no error reason\n", label);
        ++g_failures;
    }
    if (mention != nullptr && error.find(mention) == std::string::npos) {
        std::fprintf(stderr, "FAIL [%s]: error '%s' does not mention '%s'\n", label,
                     error.c_str(), mention);
        ++g_failures;
    }
    if (out.base != 0xDEADBEEFu || out.size != 0x1234u || out.module != 0x99u) {
        std::fprintf(stderr, "FAIL [%s]: rejected mapping modified the output descriptor\n",
                     label);
        ++g_failures;
    }
    if (arena.regionOf(unchanged_base) != nullptr) {
        std::fprintf(stderr, "FAIL [%s]: rejected mapping left a region at 0x%08X\n", label,
                     static_cast<unsigned>(unchanged_base));
        ++g_failures;
    }
    const mem::PageInfo info = arena.page(unchanged_base);
    if (info.state != mem::PageState::Free) {
        std::fprintf(stderr, "FAIL [%s]: rejected mapping committed page at 0x%08X\n", label,
                     static_cast<unsigned>(unchanged_base));
        ++g_failures;
    }
}

}  // namespace

int main() {
    const std::vector<u8> fixture = make_fixture();
    loader::PeImage image;
    std::string error;
    const bool parsed = loader::parse_pe_image(fixture, image, &error);
    std::printf("[image-map] fixture parsed=%s error='%s'\n", parsed ? "yes" : "no",
                error.c_str());
    CHECK(parsed);
    if (!parsed) {
        std::printf("age-engine-image-map: FAIL (fixture did not parse)\n");
        return 1;
    }
    CHECK(error.empty());
    CHECK(image.machine == 0x014C);
    CHECK(image.magic == 0x010B);
    CHECK(image.image_base == kImageBase);
    CHECK(image.size_of_image == kSizeOfImage);
    CHECK(image.size_of_headers == kSizeOfHeaders);
    CHECK(image.sections.size() == 3);
    CHECK(image.sections[0].executable());
    CHECK(!image.sections[1].executable());
    CHECK(image.sections[2].raw_size == 0);
    CHECK(image.has_reloc);
    CHECK(image.base_reloc_rva == kRelocDirRva);
    CHECK(image.dynamic_base);
    CHECK(image.imports.size() == 1);
    if (image.imports.size() == 1) {
        CHECK(image.imports[0].slot_rva == kImportSlotRva);
        CHECK(image.imports[0].original_thunk_value == kImportHintNameRva);
    }
    std::printf("[image-map] fixture image_base=0x%08X size_of_image=0x%X "
                "size_of_headers=0x%X sections=%zu imports=%zu has_reloc=%s dynamic_base=%s\n",
                static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.size_of_image),
                static_cast<unsigned>(image.size_of_headers), image.sections.size(),
                image.imports.size(), image.has_reloc ? "yes" : "no",
                image.dynamic_base ? "yes" : "no");

    // ---- validation failures: no Arena mutation, output untouched ---------
    {
        mem::Arena arena;
        std::string init_error;
        CHECK(arena.init(mem::ArenaConfig{}, &init_error).ok);
        std::string null_error;
        CHECK(!loader::map_pe_image(arena, image, 1, nullptr, &null_error));
        CHECK(!null_error.empty());
        CHECK(arena.regionOf(kImageBase) == nullptr);
        CHECK(arena.page(kImageBase).state == mem::PageState::Free);
    }

    {
        loader::PeImage bad = image;
        bad.machine = 0x8664;
        expect_rejected(bad, "machine", "COFF machine", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.magic = 0x020B;
        expect_rejected(bad, "magic", "optional header magic", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.has_tls_directory = true;
        expect_rejected(bad, "tls-directory", "TLS is not supported", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.image_base = 0;
        expect_rejected(bad, "zero-base", "ImageBase is 0", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.image_base = kImageBase + 1;
        expect_rejected(bad, "unaligned-base", "not aligned", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.image_base = 0x7FFFF000;
        bad.size_of_image = 0x4000;
        expect_rejected(bad, "range-outside-user", "outside the arena user space", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.size_of_image = 0;
        expect_rejected(bad, "zero-image-size", "SizeOfImage is 0", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.size_of_headers = 0;
        expect_rejected(bad, "zero-headers-size", "SizeOfHeaders is 0", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.size_of_headers = kSizeOfImage + 0x1000;
        expect_rejected(bad, "headers-beyond-image", "exceeds SizeOfImage", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.size_of_headers = kFileSize + 0x100;
        expect_rejected(bad, "headers-beyond-file", "exceeds file size", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.sections[0].vsize = kSizeOfImage;
        expect_rejected(bad, "section-beyond-image", "exceeds SizeOfImage", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.sections[1].raw_offset = kFileSize - 0x100;
        bad.sections[1].raw_size = 0x200;
        expect_rejected(bad, "raw-beyond-file", "exceeds file size", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.sections[0].va = 0x200;
        bad.sections[0].vsize = 0x200;
        expect_rejected(bad, "section-overlaps-headers", "overlaps the PE headers", kImageBase);
    }
    {
        loader::PeImage bad = image;
        bad.sections[1].va = kTextVa + 0x100;
        bad.sections[1].vsize = 0x300;
        expect_rejected(bad, "sections-overlap", "overlaps section #0", kImageBase);
    }

    // ---- successful fixed-base mapping -------------------------------------
    mem::Arena arena;
    std::string arena_error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &arena_error);
    std::printf("[image-map] arena init=%s host_base=0x%llX error='%s'\n",
                init.ok ? "ok" : "failed",
                static_cast<unsigned long long>(arena.base()), arena_error.c_str());
    CHECK(init.ok);
    if (!init.ok) {
        std::printf("age-engine-image-map: FAIL (arena init)\n");
        return 1;
    }

    loader::ImageMap map;
    map.base = 0x11111111u;
    map.size = 0x2222u;
    map.module = 0x3333u;
    error = "sentinel";
    const bool mapped = loader::map_pe_image(arena, image, 0x1234u, &map, &error);
    std::printf("[image-map] mapped=%s base=0x%08X size=0x%X module=0x%X error='%s'\n",
                mapped ? "yes" : "no", static_cast<unsigned>(map.base),
                static_cast<unsigned>(map.size), static_cast<unsigned>(map.module),
                error.c_str());
    CHECK(mapped);
    CHECK(error.empty());
    CHECK(map.base == kImageBase);
    CHECK(map.size == kSizeOfImage);
    CHECK(map.module == 0x1234u);

    // Reserved region and committed pages.
    const mem::Region* region = arena.regionOf(map.base);
    CHECK(region != nullptr);
    if (region != nullptr) {
        std::printf("[image-map] region=0x%08X..0x%08X kind=image\n",
                    static_cast<unsigned>(region->begin), static_cast<unsigned>(region->end));
        CHECK(region->begin == kImageBase);
        CHECK(region->end == kImageBase + kSizeOfImage);
        CHECK(region->kind == mem::RegionKind::Image);
    }
    // 04 S1 has no image_code setter yet; this slice does not set the flag and
    // does not claim a product permission model. The image_code value below is
    // an informational read-out only, not an asserted invariant: a later 04
    // slice may add the setter and flip it.
    const mem::Prot expected_prots[4] = {mem::Prot::Read, mem::Prot::Read,
                                         mem::Prot::ReadWrite, mem::Prot::ReadWrite};
    for (u32 page = 0; page < 4; ++page) {
        const u32 ea = kImageBase + page * mem::kGuestPageSize;
        const mem::PageInfo info = arena.page(ea);
        std::printf("[image-map] page 0x%08X state=committed prot=%s region=image "
                    "guard=%s image_code=%s\n",
                    static_cast<unsigned>(ea), prot_name(info.prot),
                    info.guard ? "yes" : "no", info.image_code ? "yes" : "no");
        CHECK(info.state == mem::PageState::Committed);
        CHECK(info.prot == expected_prots[page]);
        CHECK(info.region == mem::RegionKind::Image);
        CHECK(!info.guard);
    }
    CHECK(arena.page(kImageBase + kSizeOfImage).state == mem::PageState::Free);

    const u8* const host = arena.host(map.base);
    CHECK(host != nullptr);
    if (host == nullptr) {
        std::printf("age-engine-image-map: FAIL (no host pointer)\n");
        return 1;
    }

    // Full byte comparison (headers, section raw, BSS, sections' tails and
    // image tail) against the PE's own expected image.
    const std::vector<u8> expected = expected_image(image);
    CHECK(expected.size() == image.size_of_image);
    bool bytes_match = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (host[i] != expected[i]) {
            bytes_match = false;
            std::fprintf(stderr, "FAIL byte at RVA 0x%X: mapped=0x%02X expected=0x%02X\n",
                         static_cast<unsigned>(i), host[i], expected[i]);
            ++g_failures;
            break;
        }
    }
    CHECK(bytes_match);
    std::printf("[image-map] whole image bytes match=%s size=0x%X\n",
                bytes_match ? "yes" : "no", static_cast<unsigned>(image.size_of_image));

    // Headers exactly as stored in the file (guest self-PE scan).
    const bool headers_match =
        std::memcmp(host, image.bytes.data(), image.size_of_headers) == 0;
    CHECK(headers_match);
    std::printf("[image-map] headers match=%s bytes=0x%X mz=%02X%02X\n",
                headers_match ? "yes" : "no", static_cast<unsigned>(image.size_of_headers),
                host[0], host[1]);

    // Section raw windows: min(raw_size, vsize) copied, the rest zero.
    for (std::size_t i = 0; i < image.sections.size(); ++i) {
        const loader::PeSection& section = image.sections[i];
        const u32 mapped_raw = std::min(section.raw_size, section.vsize);
        const bool raw_match =
            mapped_raw == 0 ||
            std::memcmp(host + section.va, image.bytes.data() + section.raw_offset,
                        mapped_raw) == 0;
        const bool tail_zero = all_zero(host + section.va + mapped_raw,
                                        section.vsize - mapped_raw);
        std::printf("[image-map] section #%zu '%s' va=0x%X vsize=0x%X raw=0x%X "
                    "mapped=%s tail_zero=%s\n",
                    i, section.name.c_str(), static_cast<unsigned>(section.va),
                    static_cast<unsigned>(section.vsize), static_cast<unsigned>(section.raw_size),
                    raw_match ? "yes" : "no", tail_zero ? "yes" : "no");
        CHECK(raw_match);
        CHECK(tail_zero);
    }

    // Raw padding beyond VirtualSize is not image content: the source bytes
    // are nonzero, but the mapped gap is zero.
    bool raw_padding_nonzero = false;
    for (u32 i = kTextRawSize - kTextVsize; i < kTextRawSize; ++i) {
        if (image.bytes[kTextRawOffset + i] != 0) {
            raw_padding_nonzero = true;
            break;
        }
    }
    CHECK(raw_padding_nonzero);
    CHECK(all_zero(host + kTextVa + kTextVsize, kTextRawSize - kTextVsize));
    std::printf("[image-map] text raw padding source_nonzero=%s mapped_zero=%s\n",
                raw_padding_nonzero ? "yes" : "no",
                all_zero(host + kTextVa + kTextVsize, kTextRawSize - kTextVsize) ? "yes" : "no");

    // BSS, .data tail and the tail up to SizeOfImage are zero.
    const bool data_tail_zero =
        all_zero(host + kDataVa + kDataRawSize, kDataVsize - kDataRawSize);
    const bool bss_zero = all_zero(host + kBssVa, kBssVsize);
    const bool image_tail_zero =
        all_zero(host + kBssVa + kBssVsize, kSizeOfImage - (kBssVa + kBssVsize));
    CHECK(data_tail_zero);
    CHECK(bss_zero);
    CHECK(image_tail_zero);
    std::printf("[image-map] zero regions data_tail=%s bss=%s image_tail=%s\n",
                data_tail_zero ? "yes" : "no", bss_zero ? "yes" : "no",
                image_tail_zero ? "yes" : "no");

    // IAT slot: the file's original thunk value stays as mapped (no IAT write,
    // no import binding in this slice).
    u32 mapped_slot = 0;
    std::memcpy(&mapped_slot, host + kImportSlotRva, sizeof(mapped_slot));
    std::printf("[image-map] iat slot rva=0x%X mapped=0x%08X expected=0x%08X\n",
                static_cast<unsigned>(kImportSlotRva), static_cast<unsigned>(mapped_slot),
                static_cast<unsigned>(image.imports[0].original_thunk_value));
    CHECK(mapped_slot == image.imports[0].original_thunk_value);
    CHECK(mapped_slot == kImportHintNameRva);

    // .reloc directory bytes are copied verbatim; nothing is relocated.
    const bool reloc_bytes_match =
        std::memcmp(host + kRelocDirRva,
                    image.bytes.data() + file_offset_of_data_rva(kRelocDirRva),
                    kRelocDirSize) == 0;
    CHECK(reloc_bytes_match);
    std::printf("[image-map] reloc directory bytes preserved=%s applied=no\n",
                reloc_bytes_match ? "yes" : "no");

    // A second mapping at the same fixed base must fail (Arena overlap), leave
    // the existing mapping intact, and not modify the output descriptor.
    {
        loader::ImageMap second;
        second.base = 0x11111111u;
        second.size = 0x2222u;
        second.module = 0x3333u;
        std::string second_error;
        const bool second_ok = loader::map_pe_image(arena, image, 777, &second, &second_error);
        std::printf("[image-map] second fixed-base map ok=%s error='%s'\n",
                    second_ok ? "yes" : "no", second_error.c_str());
        CHECK(!second_ok);
        CHECK(!second_error.empty());
        CHECK(second_error.find("RegionOverlap") != std::string::npos);
        CHECK(second.base == 0x11111111u && second.size == 0x2222u && second.module == 0x3333u);
        CHECK(arena.regionOf(map.base) != nullptr);
        const bool still_matches = std::memcmp(host, expected.data(), expected.size()) == 0;
        CHECK(still_matches);
        for (u32 page = 0; page < 4; ++page) {
            const u32 ea = kImageBase + page * mem::kGuestPageSize;
            const mem::PageInfo info = arena.page(ea);
            CHECK(info.state == mem::PageState::Committed);
            CHECK(info.prot == expected_prots[page]);
            CHECK(info.region == mem::RegionKind::Image);
        }
    }

    // The caller owns the mapping lifetime through the Arena.
    const mem::Result released = arena.releaseRegion(map.base);
    CHECK(released.ok);
    CHECK(arena.regionOf(map.base) == nullptr);
    CHECK(arena.page(map.base).state == mem::PageState::Free);

    if (g_failures != 0) {
        std::printf("age-engine-image-map: FAIL (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("age-engine-image-map: PASS (all mapping invariants)\n");
    return 0;
}
