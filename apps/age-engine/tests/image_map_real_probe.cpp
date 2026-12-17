// Module 01 (loader) L1 real-asset probe: map the real AGE.EXE PE32 image at
// its fixed 0x400000 base into the 04 arena and verify the mapped bytes.
//
// Build/register only when AGE_ENGINE_REAL_AGE_PATH points at an existing
// asset (asset-gated CTest). The file is read-only input; nothing is written
// to corpus/**. This probe only validates mapping bytes (headers, sections,
// BSS/tail, import slots left at their file values); it does not discover
// functions, generate code, or claim any lift.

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

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <AGE.EXE>\n", argc > 0 ? argv[0] : "probe");
        return 1;
    }
    const std::string path = argv[1];
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(path, image, &error);
    std::printf("[image-map-real] path=%s loaded=%s error='%s'\n", path.c_str(),
                loaded ? "yes" : "no", error.c_str());
    if (!loaded) {
        return 1;
    }
    std::printf("[image-map-real] sha256=%s image_base=0x%08X size_of_image=0x%X "
                "size_of_headers=0x%X sections=%zu imports=%zu has_reloc=%s dynamic_base=%s\n",
                image.sha256.c_str(), static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.size_of_image),
                static_cast<unsigned>(image.size_of_headers), image.sections.size(),
                image.imports.size(), image.has_reloc ? "yes" : "no",
                image.dynamic_base ? "yes" : "no");
    CHECK(image.machine == 0x014C);
    CHECK(image.magic == 0x010B);
    if (image.image_base != 0x400000u) {
        std::fprintf(stderr,
                     "FAIL: real AGE probe expects ImageBase 0x400000, got 0x%08X\n",
                     static_cast<unsigned>(image.image_base));
        ++g_failures;
        return 1;
    }

    mem::Arena arena;
    std::string arena_error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &arena_error);
    std::printf("[image-map-real] arena init=%s host_base=0x%llX error='%s'\n",
                init.ok ? "ok" : "failed",
                static_cast<unsigned long long>(arena.base()), arena_error.c_str());
    CHECK(init.ok);
    if (!init.ok) {
        return 1;
    }

    loader::ImageMap map;
    error = "sentinel";
    const bool mapped = loader::map_pe_image(arena, image, /*module=*/1u, &map, &error);
    std::printf("[image-map-real] mapped=%s base=0x%08X size=0x%X module=%u error='%s'\n",
                mapped ? "yes" : "no", static_cast<unsigned>(map.base),
                static_cast<unsigned>(map.size), static_cast<unsigned>(map.module),
                error.c_str());
    CHECK(mapped);
    CHECK(error.empty());
    CHECK(map.base == 0x400000u);
    CHECK(map.size == image.size_of_image);
    if (!mapped) {
        return 1;
    }

    const mem::Region* region = arena.regionOf(map.base);
    CHECK(region != nullptr);
    if (region != nullptr) {
        std::printf("[image-map-real] region=0x%08X..0x%08X kind=image\n",
                    static_cast<unsigned>(region->begin), static_cast<unsigned>(region->end));
        CHECK(region->begin == map.base);
        CHECK(region->end == map.base + map.size);
        CHECK(region->kind == mem::RegionKind::Image);
    }

    const u32 image_pages = (map.size + mem::kGuestPageSize - 1) / mem::kGuestPageSize;
    bool all_committed = true;
    for (u32 page = 0; page < image_pages; ++page) {
        const mem::PageInfo info = arena.page(map.base + page * mem::kGuestPageSize);
        if (info.state != mem::PageState::Committed || info.region != mem::RegionKind::Image) {
            all_committed = false;
            break;
        }
    }
    CHECK(all_committed);
    const loader::PeSection* text_section = nullptr;
    const loader::PeSection* data_section = nullptr;
    const loader::PeSection* poly_section = nullptr;
    for (const loader::PeSection& section : image.sections) {
        if (section.name == ".text") text_section = &section;
        if (section.name == ".data") data_section = &section;
        if (section.name == "poly") poly_section = &section;
    }
    CHECK(text_section != nullptr);
    CHECK(data_section != nullptr);
    CHECK(poly_section != nullptr);
    CHECK(arena.page(map.base).prot == mem::Prot::Read);  // headers
    if (text_section != nullptr) {
        CHECK(text_section->executable());
        CHECK(arena.page(map.base + text_section->va).prot == mem::Prot::Read);
    }
    if (data_section != nullptr) {
        CHECK(!data_section->executable());
        CHECK(arena.page(map.base + data_section->va).prot == mem::Prot::ReadWrite);
    }
    if (poly_section != nullptr) {
        CHECK(poly_section->executable());
        CHECK(arena.page(map.base + poly_section->va).prot == mem::Prot::Read);
    }
    std::printf("[image-map-real] pages committed=%s count=%u\n",
                all_committed ? "yes" : "no", static_cast<unsigned>(image_pages));
    std::printf("[image-map-real] prot header=read text=read data=readwrite poly=read\n");

    const u8* const host = arena.host(map.base);
    CHECK(host != nullptr);
    if (host == nullptr) {
        return 1;
    }

    const std::vector<u8> expected = expected_image(image);
    CHECK(expected.size() == image.size_of_image);
    bool whole_match = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (host[i] != expected[i]) {
            whole_match = false;
            std::fprintf(stderr, "FAIL real byte at RVA 0x%X: mapped=0x%02X expected=0x%02X\n",
                         static_cast<unsigned>(i), host[i], expected[i]);
            ++g_failures;
            break;
        }
    }
    CHECK(whole_match);
    std::printf("[image-map-real] whole image bytes match=%s size=0x%X\n",
                whole_match ? "yes" : "no", static_cast<unsigned>(image.size_of_image));

    const bool headers_match =
        std::memcmp(host, image.bytes.data(), image.size_of_headers) == 0;
    CHECK(headers_match);
    std::printf("[image-map-real] headers match=%s bytes=0x%X mz=%02X%02X\n",
                headers_match ? "yes" : "no", static_cast<unsigned>(image.size_of_headers),
                host[0], host[1]);

    for (std::size_t i = 0; i < image.sections.size(); ++i) {
        const loader::PeSection& section = image.sections[i];
        const u32 mapped_raw = std::min(section.raw_size, section.vsize);
        const bool raw_match =
            mapped_raw == 0 ||
            std::memcmp(host + section.va, image.bytes.data() + section.raw_offset,
                        mapped_raw) == 0;
        const bool tail_zero =
            all_zero(host + section.va + mapped_raw, section.vsize - mapped_raw);
        CHECK(raw_match);
        CHECK(tail_zero);
        std::printf("[image-map-real] section #%zu '%s' va=0x%X vsize=0x%X raw=0x%X "
                    "mapped=%s tail_zero=%s\n",
                    i, section.name.c_str(), static_cast<unsigned>(section.va),
                    static_cast<unsigned>(section.vsize),
                    static_cast<unsigned>(section.raw_size), raw_match ? "yes" : "no",
                    tail_zero ? "yes" : "no");
    }

    // Tail up to SizeOfImage is zero.
    u32 covered_end = 0;
    for (const loader::PeSection& section : image.sections) {
        covered_end = std::max(covered_end, section.va + section.vsize);
    }
    const bool tail_zero = all_zero(host + covered_end, map.size - covered_end);
    CHECK(tail_zero);
    std::printf("[image-map-real] image tail zero=%s rva=0x%X..0x%X\n",
                tail_zero ? "yes" : "no", static_cast<unsigned>(covered_end),
                static_cast<unsigned>(map.size));

    // Every static import slot keeps the file's original thunk value: mapping
    // performs no IAT write/import binding.
    bool iat_unchanged = true;
    for (const loader::ImportSlot& slot : image.imports) {
        u32 value = 0;
        std::memcpy(&value, host + slot.slot_rva, sizeof(value));
        if (value != slot.original_thunk_value) {
            iat_unchanged = false;
            std::fprintf(stderr,
                         "FAIL import slot 0x%08X: mapped=0x%08X expected=0x%08X\n",
                         static_cast<unsigned>(slot.slot_rva), static_cast<unsigned>(value),
                         static_cast<unsigned>(slot.original_thunk_value));
            ++g_failures;
            break;
        }
    }
    CHECK(iat_unchanged);
    std::printf("[image-map-real] import slots unchanged=%s count=%zu\n",
                iat_unchanged ? "yes" : "no", image.imports.size());

    // Observation only: print the first 16 bytes at RVA 0x1000, the start of
    // the .text section. This is not the PE entry, and nothing here identifies
    // a function or emits code for these bytes.
    std::printf("[image-map-real] bytes@0x%08X:", static_cast<unsigned>(map.base + 0x1000));
    for (u32 i = 0; i < 16; ++i) {
        std::printf(" %02X", host[0x1000 + i]);
    }
    std::printf("\n");

    const mem::Result released = arena.releaseRegion(map.base);
    CHECK(released.ok);
    CHECK(arena.regionOf(map.base) == nullptr);
    CHECK(arena.page(map.base).state == mem::PageState::Free);

    if (g_failures != 0) {
        std::printf("age-engine-image-map-real: FAIL (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("age-engine-image-map-real: PASS (real AGE mapped at 0x400000, bytes verified)\n");
    return 0;
}
