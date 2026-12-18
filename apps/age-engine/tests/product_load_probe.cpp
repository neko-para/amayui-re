// Module 01 (loader) product image-load probe: read the real AGE.EXE, parse it
// (L0a), map it at its fixed ImageBase into the 04 Arena (L1), and collect the
// Entry/Export roots (L0b). Asset-gated CTest; the file is read-only input.
//
// This probe checks the product load path (loader::load_module -> LoadedModule)
// against the existing L1 mapping semantics and the existing L0b root rules: the
// mapped headers/sections/BSS/tail bytes, fixed-base Arena region, guest page
// protections, VA/page state, and Entry/Export root list. It also checks that
// bad PE, out-of-window ImageBase, non-executable entry, and fixed-base conflict
// leave no half-loaded image and no modified Arena/output.
//
// It does not execute the PE entry or WinMain, does not register with 02, does
// not generate/lift 03 code, and does not implement or test IAT binding, AGERC,
// relocation, module-table/ModuleManifest, PEB, or startup. Mapping leaves IAT
// slots at their file values (asserted), exactly as the L1 slice does.

#include "loader/product_load.h"
#include "loader/pe_image.h"
#include "memory/arena.h"
#include "memory/va_manager.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace loader = age::engine::loader;
namespace mem = age::engine::mem;
using age::engine::ModuleFnDesc;
using age::engine::ModuleId;
using age::engine::RootKind;
using age::engine::RootOwnerId;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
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

std::filesystem::path native_path_from_utf8(const std::string& utf8) {
#if defined(__cpp_char8_t) && __cpp_char8_t >= 201811L
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
#else
    return std::filesystem::u8path(utf8);
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
#if defined(__cpp_char8_t) && __cpp_char8_t >= 201811L
    const std::u8string utf8 = path.u8string();
    return std::string(utf8.begin(), utf8.end());
#else
    return path.u8string();
#endif
}

u16 read_u16(const std::vector<u8>& bytes, std::size_t offset) {
    return static_cast<u16>(bytes[offset] | (static_cast<u16>(bytes[offset + 1]) << 8));
}

u32 read_u32(const std::vector<u8>& bytes, std::size_t offset) {
    return static_cast<u32>(bytes[offset]) |
           (static_cast<u32>(bytes[offset + 1]) << 8) |
           (static_cast<u32>(bytes[offset + 2]) << 16) |
           (static_cast<u32>(bytes[offset + 3]) << 24);
}

void put_u32(std::vector<u8>& bytes, std::size_t offset, u32 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
    bytes[offset + 2] = static_cast<u8>((value >> 16) & 0xffu);
    bytes[offset + 3] = static_cast<u8>((value >> 24) & 0xffu);
}

struct PeHeaderOffsets {
    std::size_t pe_offset = 0;
    std::size_t optional_offset = 0;
    std::size_t section_table_offset = 0;
};

PeHeaderOffsets pe_offsets(const std::vector<u8>& bytes) {
    PeHeaderOffsets offsets;
    offsets.pe_offset = read_u32(bytes, 0x3C);
    offsets.optional_offset = offsets.pe_offset + 24;
    offsets.section_table_offset =
        offsets.optional_offset + read_u16(bytes, offsets.pe_offset + 20);
    return offsets;
}

class TempFile {
public:
    TempFile(const char* tag, const std::vector<u8>& bytes) {
        const auto ticks =
            std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path directory = std::filesystem::temp_directory_path();
        path_ = directory / native_path_from_utf8(std::string("age-engine-product-load-") +
                                                 tag + "-" + std::to_string(ticks) +
                                                 ".exe");
        std::ofstream out(path_, std::ios::binary);
        if (out) {
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
            ok_ = static_cast<bool>(out);
        }
    }

    ~TempFile() {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;

    bool ok() const { return ok_; }
    std::string utf8_path() const { return path_to_utf8(path_); }

private:
    std::filesystem::path path_;
    bool ok_ = false;
};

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

// Expected per-page guest protection derived from the PE section flags: NX
// writable data is ReadWrite; headers, executable sections, and read-only data
// are Read. This mirrors the L1 mapping contract without calling the mapper.
std::vector<mem::Prot> expected_protections(const loader::PeImage& image) {
    const std::size_t page_count =
        (static_cast<std::size_t>(image.size_of_image) + mem::kGuestPageSize - 1) /
        mem::kGuestPageSize;
    std::vector<mem::Prot> prots(page_count, mem::Prot::Read);
    for (const loader::PeSection& section : image.sections) {
        if (section.vsize == 0) {
            continue;
        }
        const bool executable = (section.characteristics & 0x20000000u) != 0;
        const bool writable = (section.characteristics & 0x80000000u) != 0;
        const mem::Prot prot =
            (!executable && writable) ? mem::Prot::ReadWrite : mem::Prot::Read;
        if (prot != mem::Prot::ReadWrite) {
            continue;
        }
        const u64 first_page = section.va / mem::kGuestPageSize;
        const u64 last_page =
            (static_cast<u64>(section.va) + section.vsize + mem::kGuestPageSize - 1) /
            mem::kGuestPageSize;
        for (u64 page = first_page; page < last_page && page < page_count; ++page) {
            prots[static_cast<std::size_t>(page)] = mem::Prot::ReadWrite;
        }
    }
    return prots;
}

const char* kind_name(RootKind kind) {
    switch (kind) {
        case RootKind::Entry:
            return "Entry";
        case RootKind::DllEntry:
            return "DllEntry";
        case RootKind::Export:
            return "Export";
        case RootKind::InitTable:
            return "InitTable";
        case RootKind::AtexitTarget:
            return "AtexitTarget";
        case RootKind::OtherAddressTaken:
            return "OtherAddressTaken";
    }
    return "?";
}

// Independently build the root list expected from the parsed PE facts using
// the L0b rule (entry first, then PE export order, one root per EA, Entry wins
// over an export at the same EA). Export names compare by content here because
// the product roots point into the product-owned PeImage copy.
std::vector<ModuleFnDesc> expected_roots(const loader::PeImage& image,
                                         ModuleId module_id, RootOwnerId owner) {
    std::vector<ModuleFnDesc> roots;
    std::vector<u32> seen;
    if (image.entry_rva != 0) {
        ModuleFnDesc desc{};
        desc.ea = image.image_base + image.entry_rva;
        desc.module_id = module_id;
        desc.root_kind = image.is_dll ? RootKind::DllEntry : RootKind::Entry;
        desc.export_name = nullptr;
        desc.ordinal = 0;
        desc.has_ordinal = false;
        desc.owner = owner;
        desc.rva = image.entry_rva;
        roots.push_back(desc);
        seen.push_back(desc.ea);
    }
    for (const loader::ExportDesc& export_desc : image.exports) {
        const u32 ea = image.image_base + export_desc.rva;
        if (std::find(seen.begin(), seen.end(), ea) != seen.end()) {
            continue;
        }
        seen.push_back(ea);
        ModuleFnDesc desc{};
        desc.ea = ea;
        desc.module_id = module_id;
        desc.root_kind = RootKind::Export;
        desc.export_name = export_desc.name.empty() ? nullptr : export_desc.name.c_str();
        desc.ordinal = export_desc.ordinal;
        desc.has_ordinal = true;
        desc.owner = owner;
        desc.rva = export_desc.rva;
        roots.push_back(desc);
    }
    return roots;
}

bool root_name_equals(const ModuleFnDesc& root, const ModuleFnDesc& expected) {
    if (root.export_name == nullptr || expected.export_name == nullptr) {
        return root.export_name == nullptr && expected.export_name == nullptr;
    }
    return std::strcmp(root.export_name, expected.export_name) == 0;
}

void check_roots(const loader::LoadedModule& loaded, const loader::PeImage& image,
                 ModuleId module_id, RootOwnerId owner) {
    const std::vector<ModuleFnDesc> expected = expected_roots(image, module_id, owner);
    CHECK(loaded.roots.size() == expected.size());
    if (loaded.roots.size() != expected.size()) {
        std::fprintf(stderr, "FAIL roots size: got %zu expected %zu\n",
                     loaded.roots.size(), expected.size());
    }
    const std::size_t count = std::min(loaded.roots.size(), expected.size());
    for (std::size_t i = 0; i < count; ++i) {
        const ModuleFnDesc& root = loaded.roots[i];
        const ModuleFnDesc& want = expected[i];
        CHECK(root.ea == want.ea);
        CHECK(root.rva == want.rva);
        CHECK(static_cast<u64>(root.ea) ==
              static_cast<u64>(image.image_base) + root.rva);
        CHECK(root.module_id == module_id);
        CHECK(root.owner == owner);
        CHECK(root.root_kind == want.root_kind);
        CHECK(root.has_ordinal == want.has_ordinal);
        CHECK(root.ordinal == want.ordinal);
        CHECK(root_name_equals(root, want));
        std::printf("[product-load] root #%zu kind=%s ea=0x%08X rva=0x%08X "
                    "module=%u owner=%u ordinal=%u name='%s'\n",
                    i, kind_name(root.root_kind), static_cast<unsigned>(root.ea),
                    static_cast<unsigned>(root.rva),
                    static_cast<unsigned>(root.module_id),
                    static_cast<unsigned>(root.owner), static_cast<unsigned>(root.ordinal),
                    root.export_name != nullptr ? root.export_name : "");
    }
}

void check_mapping(const mem::Arena& arena, const loader::LoadedModule& loaded,
                   const loader::PeImage& image) {
    CHECK(loaded.map.base == image.image_base);
    CHECK(loaded.map.size == image.size_of_image);

    const mem::Region* region = arena.regionOf(loaded.map.base);
    CHECK(region != nullptr);
    if (region != nullptr) {
        CHECK(region->begin == loaded.map.base);
        CHECK(region->end == loaded.map.base + loaded.map.size);
        CHECK(region->kind == mem::RegionKind::Image);
    }

    const std::size_t page_count =
        (static_cast<std::size_t>(loaded.map.size) + mem::kGuestPageSize - 1) /
        mem::kGuestPageSize;
    const std::vector<mem::Prot> expected_prots = expected_protections(image);
    CHECK(expected_prots.size() == page_count);
    bool pages_ok = true;
    for (std::size_t page = 0; page < page_count; ++page) {
        const u32 ea =
            loaded.map.base + static_cast<u32>(page) * mem::kGuestPageSize;
        const mem::PageInfo info = arena.page(ea);
        if (info.state != mem::PageState::Committed ||
            info.region != mem::RegionKind::Image || info.guard ||
            info.prot != expected_prots[page]) {
            pages_ok = false;
            std::fprintf(stderr,
                         "FAIL page 0x%08X state=%u region=%u guard=%s prot=%u "
                         "expected_prot=%u\n",
                         static_cast<unsigned>(ea),
                         static_cast<unsigned>(info.state),
                         static_cast<unsigned>(info.region),
                         info.guard ? "yes" : "no",
                         static_cast<unsigned>(info.prot),
                         static_cast<unsigned>(expected_prots[page]));
            ++g_failures;
            break;
        }
    }
    CHECK(pages_ok);
    const u32 end_ea = loaded.map.base + loaded.map.size;
    CHECK(arena.regionOf(end_ea) == nullptr);
    CHECK(arena.page(end_ea).state == mem::PageState::Free);

    const u8* const host = arena.host(loaded.map.base);
    CHECK(host != nullptr);
    if (host == nullptr) {
        return;
    }
    const std::vector<u8> expected = expected_image(image);
    CHECK(expected.size() == loaded.map.size);
    bool bytes_ok = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (host[i] != expected[i]) {
            bytes_ok = false;
            std::fprintf(stderr, "FAIL mapped byte at RVA 0x%X: got 0x%02X expected 0x%02X\n",
                         static_cast<unsigned>(i), host[i], expected[i]);
            ++g_failures;
            break;
        }
    }
    CHECK(bytes_ok);
    CHECK(std::memcmp(host, image.bytes.data(), image.size_of_headers) == 0);

    bool iat_unchanged = true;
    for (const loader::ImportSlot& slot : image.imports) {
        u32 value = 0;
        std::memcpy(&value, host + slot.slot_rva, sizeof(value));
        if (value != slot.original_thunk_value) {
            iat_unchanged = false;
            std::fprintf(stderr,
                         "FAIL import slot 0x%08X: mapped=0x%08X expected=0x%08X\n",
                         static_cast<unsigned>(slot.slot_rva),
                         static_cast<unsigned>(value),
                         static_cast<unsigned>(slot.original_thunk_value));
            ++g_failures;
            break;
        }
    }
    CHECK(iat_unchanged);

    std::printf("[product-load] image_base=0x%08X entry_rva=0x%08X entry_ea=0x%08X "
                "size_of_image=0x%X headers=0x%X sections=%zu exports=%zu imports=%zu "
                "roots=%zu pages=%zu\n",
                static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.entry_rva),
                static_cast<unsigned>(image.image_base + image.entry_rva),
                static_cast<unsigned>(image.size_of_image),
                static_cast<unsigned>(image.size_of_headers), image.sections.size(),
                image.exports.size(), image.imports.size(), loaded.roots.size(),
                page_count);
    std::printf("[product-load] map base=0x%08X size=0x%X module=%u bytes_match=%s "
                "iat_unchanged=%s pages_committed=%s\n",
                static_cast<unsigned>(loaded.map.base),
                static_cast<unsigned>(loaded.map.size),
                static_cast<unsigned>(loaded.map.module), bytes_ok ? "yes" : "no",
                iat_unchanged ? "yes" : "no", pages_ok ? "yes" : "no");
}

void check_va(mem::Arena& arena, const loader::LoadedModule& loaded) {
    mem::VaManager va(arena);
    const mem::VaQueryResult base_query = va.query(loaded.map.base);
    CHECK(base_query.ok);
    if (base_query.ok) {
        CHECK(base_query.info.base_address == loaded.map.base);
        CHECK(base_query.info.allocation_base == loaded.map.base);
        CHECK(base_query.info.state == mem::PageState::Committed);
        CHECK(base_query.info.type == mem::VaType::Image);
        CHECK(base_query.info.protect == mem::Prot::Read);
        CHECK(base_query.info.region_size != 0);
        CHECK(base_query.info.region_size % mem::kGuestPageSize == 0);
        std::printf("[product-load] va base=0x%08X alloc=0x%08X size=0x%llX state=committed "
                    "type=image prot=read\n",
                    static_cast<unsigned>(base_query.info.base_address),
                    static_cast<unsigned>(base_query.info.allocation_base),
                    static_cast<unsigned long long>(base_query.info.region_size));
    }
    const u32 end_ea = loaded.map.base + loaded.map.size;
    const mem::VaQueryResult end_query = va.query(end_ea);
    CHECK(end_query.ok);
    if (end_query.ok) {
        CHECK(end_query.info.state == mem::PageState::Free);
        CHECK(end_query.info.allocation_base == 0);
        CHECK(end_query.info.type == mem::VaType::None);
    }
}

bool arena_untouched(const mem::Arena& arena, u32 ea) {
    return arena.regionOf(ea) == nullptr &&
           arena.page(ea).state == mem::PageState::Free;
}

void test_real_load(const std::string& asset, const loader::PeImage& reference) {
    const ModuleId module_id = 7;
    const RootOwnerId owner = 42;
    mem::Arena arena;
    std::string arena_error;
    CHECK(arena.init(mem::ArenaConfig{}, &arena_error).ok);

    loader::LoadedModule loaded;
    std::string error = "sentinel";
    const bool ok =
        loader::load_module(arena, asset, module_id, owner, &loaded, &error);
    std::printf("[product-load] real load=%s error='%s'\n", ok ? "yes" : "no",
                error.c_str());
    CHECK(ok);
    CHECK(error.empty());
    if (!ok) {
        return;
    }
    CHECK(loaded.image != nullptr);
    if (loaded.image == nullptr) {
        return;
    }
    const loader::PeImage& image = *loaded.image;
    CHECK(image.path == asset);
    CHECK(image.sha256 == reference.sha256);
    CHECK(image.image_base == reference.image_base);
    CHECK(image.entry_rva == reference.entry_rva);
    CHECK(image.size_of_image == reference.size_of_image);
    CHECK(image.size_of_headers == reference.size_of_headers);
    CHECK(image.exports.size() == reference.exports.size());
    CHECK(image.sections.size() == reference.sections.size());
    CHECK(loaded.map.module == module_id);
    for (std::size_t i = 0; i < image.sections.size() && i < reference.sections.size(); ++i) {
        CHECK(image.sections[i].name == reference.sections[i].name);
        CHECK(image.sections[i].va == reference.sections[i].va);
        CHECK(image.sections[i].vsize == reference.sections[i].vsize);
        CHECK(image.sections[i].raw_size == reference.sections[i].raw_size);
        CHECK(image.sections[i].characteristics == reference.sections[i].characteristics);
    }

    check_roots(loaded, image, module_id, owner);
    check_mapping(arena, loaded, image);
    check_va(arena, loaded);

    const mem::Result released = arena.releaseRegion(loaded.map.base);
    CHECK(released.ok);
    CHECK(arena.regionOf(loaded.map.base) == nullptr);
    CHECK(arena.page(loaded.map.base).state == mem::PageState::Free);
}

void test_bad_pe() {
    mem::Arena arena;
    std::string arena_error;
    CHECK(arena.init(mem::ArenaConfig{}, &arena_error).ok);
    const std::vector<u8> bad = {'n', 'o', 't', ' ', 'a', ' ', 'P', 'E'};
    TempFile file("bad", bad);
    CHECK(file.ok());
    if (!file.ok()) {
        return;
    }
    loader::LoadedModule out;
    std::string error = "sentinel";
    const bool ok = loader::load_module(arena, file.utf8_path(), 1, 1, &out, &error);
    std::printf("[product-load] bad PE rejected=%s error='%s'\n", !ok ? "yes" : "no",
                error.c_str());
    CHECK(!ok);
    CHECK(error.find("load_module: read/parse") != std::string::npos);
    CHECK(out.image == nullptr && out.map.base == 0 && out.map.size == 0 &&
          out.roots.empty());
    CHECK(arena_untouched(arena, 0x400000));

    loader::LoadedModule missing_out;
    std::string missing_error;
    CHECK(!loader::load_module(arena, file.utf8_path() + ".missing", 1, 1,
                               &missing_out, &missing_error));
    CHECK(missing_error.find("load_module: read/parse") != std::string::npos);
    CHECK(missing_error.find("cannot open") != std::string::npos);
    CHECK(missing_out.image == nullptr && missing_out.roots.empty());
    CHECK(arena_untouched(arena, 0x400000));
}

void test_unmappable(const loader::PeImage& reference) {
    std::vector<u8> patched = reference.bytes;
    const PeHeaderOffsets offsets = pe_offsets(patched);
    // Keep the PE parseable but move ImageBase so the fixed range leaves the
    // Arena user window: mapping must fail without an alternate base.
    put_u32(patched, offsets.optional_offset + 28, 0x90000000u);
    TempFile file("unmappable", patched);
    CHECK(file.ok());
    if (!file.ok()) {
        return;
    }
    mem::Arena arena;
    std::string arena_error;
    CHECK(arena.init(mem::ArenaConfig{}, &arena_error).ok);
    loader::LoadedModule out;
    std::string error = "sentinel";
    const bool ok = loader::load_module(arena, file.utf8_path(), 3, 4, &out, &error);
    std::printf("[product-load] unmappable rejected=%s error='%s'\n", !ok ? "yes" : "no",
                error.c_str());
    CHECK(!ok);
    CHECK(error.find("load_module: image mapping") != std::string::npos);
    CHECK(error.find("outside the arena user space") != std::string::npos);
    CHECK(out.image == nullptr && out.map.base == 0 && out.map.size == 0 &&
          out.roots.empty());
    CHECK(arena_untouched(arena, reference.image_base));
}

void test_non_executable_entry(const loader::PeImage& reference) {
    std::vector<u8> patched = reference.bytes;
    const PeHeaderOffsets offsets = pe_offsets(patched);
    const loader::PeSection* data_section = nullptr;
    for (const loader::PeSection& section : reference.sections) {
        if (!section.executable() && section.vsize != 0 && section.raw_size != 0) {
            data_section = &section;
            break;
        }
    }
    CHECK(data_section != nullptr);
    if (data_section == nullptr) {
        return;
    }
    put_u32(patched, offsets.optional_offset + 16, data_section->va);
    TempFile file("nonexec-entry", patched);
    CHECK(file.ok());
    if (!file.ok()) {
        return;
    }
    mem::Arena arena;
    std::string arena_error;
    CHECK(arena.init(mem::ArenaConfig{}, &arena_error).ok);
    loader::LoadedModule out;
    std::string error = "sentinel";
    const bool ok = loader::load_module(arena, file.utf8_path(), 3, 4, &out, &error);
    std::printf("[product-load] non-executable entry rejected=%s error='%s'\n",
                !ok ? "yes" : "no", error.c_str());
    CHECK(!ok);
    CHECK(error.find("load_module: read/parse") != std::string::npos);
    CHECK(error.find("not in an executable") != std::string::npos);
    CHECK(out.image == nullptr && out.map.base == 0 && out.map.size == 0 &&
          out.roots.empty());
    CHECK(arena_untouched(arena, reference.image_base));
}

void test_conflict(const std::string& asset, const loader::PeImage& reference) {
    mem::Arena arena;
    std::string arena_error;
    CHECK(arena.init(mem::ArenaConfig{}, &arena_error).ok);

    const u32 base = reference.image_base;
    mem::ReserveRequest request;
    request.size = mem::kGuestPageSize;
    request.align = mem::kGuestPageSize;
    request.kind = mem::RegionKind::Other;
    request.fixed = true;
    request.fixedBase = base;
    request.preferHigh = false;
    u32 reserved = 0;
    const mem::Result reserve = arena.reserveRegion(request, &reserved);
    CHECK(reserve.ok);
    CHECK(reserved == base);
    const mem::Result commit =
        arena.commit(base, mem::kGuestPageSize, mem::Prot::ReadWrite, /*zero_new=*/true);
    CHECK(commit.ok);
    u8* const existing_host = arena.host(base);
    CHECK(existing_host != nullptr);
    if (existing_host != nullptr) {
        existing_host[0] = 0xA5;
        existing_host[mem::kGuestPageSize - 1] = 0x5A;
    }

    loader::LoadedModule out;
    std::string error = "sentinel";
    const bool ok = loader::load_module(arena, asset, 5, 6, &out, &error);
    std::printf("[product-load] fixed-base conflict rejected=%s error='%s'\n",
                !ok ? "yes" : "no", error.c_str());
    CHECK(!ok);
    CHECK(error.find("load_module: image mapping") != std::string::npos);
    CHECK(error.find("RegionOverlap") != std::string::npos);
    CHECK(out.image == nullptr && out.map.base == 0 && out.map.size == 0 &&
          out.roots.empty());

    const mem::Region* region = arena.regionOf(base);
    CHECK(region != nullptr);
    if (region != nullptr) {
        CHECK(region->begin == base);
        CHECK(region->end == base + mem::kGuestPageSize);
        CHECK(region->kind == mem::RegionKind::Other);
    }
    const mem::PageInfo page = arena.page(base);
    CHECK(page.state == mem::PageState::Committed);
    CHECK(page.prot == mem::Prot::ReadWrite);
    CHECK(arena.regionOf(base + mem::kGuestPageSize) == nullptr);
    CHECK(arena.page(base + mem::kGuestPageSize).state == mem::PageState::Free);
    if (existing_host != nullptr) {
        CHECK(existing_host[0] == 0xA5);
        CHECK(existing_host[mem::kGuestPageSize - 1] == 0x5A);
    }

    const mem::Result released = arena.releaseRegion(base);
    CHECK(released.ok);
    CHECK(arena.regionOf(base) == nullptr);
    CHECK(arena.page(base).state == mem::PageState::Free);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <AGE.EXE>\n", argc > 0 ? argv[0] : "probe");
        return 2;
    }
    const std::string asset = argv[1];

    loader::PeImage reference;
    std::string error;
    const bool reference_ok = loader::load_pe_file(asset, reference, &error);
    if (!reference_ok) {
        std::fprintf(stderr, "FAIL: cannot load reference PE '%s': %s\n", asset.c_str(),
                     error.c_str());
        return 1;
    }
    std::printf("[product-load] asset=%s sha256=%s image_base=0x%08X entry_rva=0x%08X "
                "exports=%zu sections=%zu imports=%zu\n",
                asset.c_str(), reference.sha256.c_str(),
                static_cast<unsigned>(reference.image_base),
                static_cast<unsigned>(reference.entry_rva), reference.exports.size(),
                reference.sections.size(), reference.imports.size());

    test_real_load(asset, reference);
    test_bad_pe();
    test_unmappable(reference);
    test_non_executable_entry(reference);
    test_conflict(asset, reference);

    if (g_failures != 0) {
        std::printf("age-engine-01-product-load: FAIL (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("age-engine-01-product-load: PASS (real AGE loaded at fixed base, roots and "
                "failure paths verified)\n");
    return 0;
}
