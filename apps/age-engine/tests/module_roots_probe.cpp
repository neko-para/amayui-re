// Module 01 (loader) L0b probe: PE entry/export roots -> ModuleFnDesc.
//
// The default run builds minimal PE32 fixtures in memory and asserts the root
// fields, EA/RVA, ordinals, owner/module id, order, priority and dedup rules,
// plus the failure paths. Nothing here reads the game assets; the optional
// `--pe <path>` mode prints readings for a real file.

#include "loader/module_roots.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

namespace loader = age::engine::loader;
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

constexpr ModuleId kModuleId = 7;
constexpr RootOwnerId kOwner = 42;

// ---- synthetic PE32 fixture layout ----------------------------------------

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;  // 0x178
constexpr u32 kFileSize = 0x1600;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kRdataRawOffset = 0x600;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kRdataRawSize = 0x1000;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kExportDirRva = 0x2000;
constexpr u32 kExportDirSize = 0x100;
constexpr u32 kExportFunctionsRva = 0x2040;
constexpr u32 kExportNamesRva = 0x2060;
constexpr u32 kExportOrdinalsRva = 0x2080;
constexpr u32 kExportModuleNameRva = 0x2090;
constexpr u32 kExportNameStringsRva = 0x20A0;
constexpr std::size_t kMaxExportEntries = 8;
constexpr u16 kExportOrdinalBase = 5;

std::size_t rdata_offset(u32 rva) {
    return kRdataRawOffset + static_cast<std::size_t>(rva - kRdataRva);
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

void put_cstr(std::vector<u8>& bytes, u32 rva, const char* text) {
    const std::size_t length = std::strlen(text);
    std::memcpy(bytes.data() + rdata_offset(rva), text, length + 1);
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

struct NamedExportSpec {
    const char* name;
    u16 function_index;  // index into function_rvas (ordinal = base + index)
};

struct FixtureSpec {
    bool is_dll = false;
    u32 entry_rva = 0x1030;  // 0 = no PE entry
    std::vector<u32> function_rvas;  // ordinal_base + index -> RVA
    std::vector<NamedExportSpec> named;
    bool with_exports = true;
};

std::vector<u8> make_pe(const FixtureSpec& spec) {
    std::vector<u8> bytes(kFileSize, 0);

    bytes[0] = 'M';
    bytes[1] = 'Z';
    put_u32(bytes, 0x3C, kPeOffset);
    bytes[kPeOffset + 0] = 'P';
    bytes[kPeOffset + 1] = 'E';
    put_u16(bytes, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
    put_u16(bytes, kPeOffset + 6, 2);       // NumberOfSections
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, spec.is_dll ? 0x2102 : 0x0102);  // DLL | EXECUTABLE

    put_u16(bytes, kOptionalOffset + 0, 0x010B);  // PE32
    put_u32(bytes, kOptionalOffset + 16, spec.entry_rva);
    put_u32(bytes, kOptionalOffset + 24, 0x2000);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, 0x1000);
    put_u32(bytes, kOptionalOffset + 36, 0x200);
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u16(bytes, kOptionalOffset + 68, 2);  // Subsystem
    put_u16(bytes, kOptionalOffset + 70, 0);
    put_u32(bytes, kOptionalOffset + 72, 0x100000);
    put_u32(bytes, kOptionalOffset + 92, 16);  // NumberOfRvaAndSizes

    if (spec.with_exports) {
        set_directory(bytes, 0, kExportDirRva, kExportDirSize);
    }

    put_section_header(bytes, 0, ".text", 0x200, kTextRva, 0x200, kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".rdata", kRdataRawSize, kRdataRva, kRdataRawSize,
                       kRdataRawOffset, 0x40000040);
    bytes[kTextRawOffset] = 0xC3;  // ret; the fixture is only metadata

    if (!spec.with_exports) {
        return bytes;
    }
    if (spec.function_rvas.size() > kMaxExportEntries ||
        spec.named.size() > kMaxExportEntries) {
        std::fprintf(stderr, "fixture has too many export entries\n");
        std::abort();
    }
    if (!spec.named.empty() && spec.function_rvas.empty()) {
        std::fprintf(stderr, "fixture has named exports without functions\n");
        std::abort();
    }
    for (const NamedExportSpec& named : spec.named) {
        if (named.function_index >= spec.function_rvas.size()) {
            std::fprintf(stderr, "fixture named export index out of range\n");
            std::abort();
        }
    }

    const std::size_t export_offset = rdata_offset(kExportDirRva);
    put_u32(bytes, export_offset + 12, kExportModuleNameRva);
    put_u32(bytes, export_offset + 16, kExportOrdinalBase);
    put_u32(bytes, export_offset + 20, static_cast<u32>(spec.function_rvas.size()));
    put_u32(bytes, export_offset + 24, static_cast<u32>(spec.named.size()));
    put_u32(bytes, export_offset + 28, kExportFunctionsRva);
    put_u32(bytes, export_offset + 32, kExportNamesRva);
    put_u32(bytes, export_offset + 36, kExportOrdinalsRva);
    put_cstr(bytes, kExportModuleNameRva, spec.is_dll ? "FIXTURE.DLL" : "FIXTURE.EXE");

    for (std::size_t i = 0; i < spec.function_rvas.size(); ++i) {
        put_u32(bytes, rdata_offset(kExportFunctionsRva) + i * 4u, spec.function_rvas[i]);
    }
    u32 next_name_rva = kExportNameStringsRva;
    for (std::size_t i = 0; i < spec.named.size(); ++i) {
        const NamedExportSpec& named = spec.named[i];
        const std::size_t name_length = std::strlen(named.name);
        if (next_name_rva + name_length + 1u > kExportDirRva + kExportDirSize) {
            std::fprintf(stderr, "fixture export names do not fit\n");
            std::abort();
        }
        put_u32(bytes, rdata_offset(kExportNamesRva) + i * 4u, next_name_rva);
        put_u16(bytes, rdata_offset(kExportOrdinalsRva) + i * 2u, named.function_index);
        put_cstr(bytes, next_name_rva, named.name);
        next_name_rva += static_cast<u32>(name_length + 1u);
    }
    return bytes;
}

bool make_image(const FixtureSpec& spec, loader::PeImage* image, std::string* error) {
    const std::vector<u8> bytes = make_pe(spec);
    return loader::parse_pe_image(bytes, *image, error);
}

loader::ExportDesc make_export_desc(const char* name, u16 ordinal, u32 rva,
                                    bool forwarder = false) {
    loader::ExportDesc desc;
    desc.name = name;
    desc.ordinal = ordinal;
    desc.rva = rva;
    desc.forwarder = forwarder;
    return desc;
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

bool roots_of(const FixtureSpec& spec, loader::PeImage* image,
              std::vector<ModuleFnDesc>* roots, std::string* error) {
    if (!make_image(spec, image, error)) {
        return false;
    }
    return loader::collect_pe_roots(*image, kModuleId, kOwner, roots, error);
}

void check_ea_invariant(const loader::PeImage& image, const ModuleFnDesc& desc) {
    CHECK(static_cast<u64>(desc.ea) == static_cast<u64>(image.image_base) + desc.rva);
}

void test_exe_entry_and_exports() {
    FixtureSpec spec;
    spec.entry_rva = 0x1030;
    spec.function_rvas = {0x1000, 0x1010, 0x1020};
    spec.named = {{"Alpha", 0}, {"Beta", 1}};

    loader::PeImage image;
    std::vector<ModuleFnDesc> roots;
    std::string error;
    const bool ok = roots_of(spec, &image, &roots, &error);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "exe fixture collect failed: %s\n", error.c_str());
        return;
    }
    CHECK(image.exports.size() == 3);
    CHECK(roots.size() == 4);
    if (roots.size() != 4) {
        return;
    }

    const ModuleFnDesc& entry = roots[0];
    CHECK(entry.root_kind == RootKind::Entry);
    CHECK(entry.ea == kImageBase + 0x1030);
    CHECK(entry.rva == 0x1030);
    CHECK(entry.export_name == nullptr);
    CHECK(!entry.has_ordinal);
    CHECK(entry.ordinal == 0);

    const ModuleFnDesc& alpha = roots[1];
    CHECK(alpha.root_kind == RootKind::Export);
    CHECK(alpha.ea == kImageBase + 0x1000);
    CHECK(alpha.rva == 0x1000);
    CHECK(alpha.export_name != nullptr);
    CHECK(alpha.export_name == image.exports[0].name.c_str());
    CHECK(std::string(alpha.export_name) == "Alpha");
    CHECK(alpha.has_ordinal);
    CHECK(alpha.ordinal == 5);

    const ModuleFnDesc& beta = roots[2];
    CHECK(beta.root_kind == RootKind::Export);
    CHECK(beta.ea == kImageBase + 0x1010);
    CHECK(beta.rva == 0x1010);
    CHECK(beta.export_name != nullptr);
    CHECK(beta.export_name == image.exports[1].name.c_str());
    CHECK(std::string(beta.export_name) == "Beta");
    CHECK(beta.has_ordinal);
    CHECK(beta.ordinal == 6);

    const ModuleFnDesc& unnamed = roots[3];
    CHECK(unnamed.root_kind == RootKind::Export);
    CHECK(unnamed.ea == kImageBase + 0x1020);
    CHECK(unnamed.rva == 0x1020);
    CHECK(unnamed.export_name == nullptr);
    CHECK(unnamed.has_ordinal);
    CHECK(unnamed.ordinal == 7);
    CHECK(image.exports[2].name.empty());

    for (const ModuleFnDesc& desc : roots) {
        CHECK(desc.module_id == kModuleId);
        CHECK(desc.owner == kOwner);
        check_ea_invariant(image, desc);
    }

    std::printf("[roots-probe] exe entry + 3 exports (named/unnamed): roots=%zu PASS\n",
                roots.size());
}

void test_dll_entry() {
    FixtureSpec spec;
    spec.is_dll = true;
    spec.entry_rva = 0x1000;
    spec.function_rvas = {0x1010, 0x1020};
    spec.named = {{"DllExport", 0}};

    loader::PeImage image;
    std::vector<ModuleFnDesc> roots;
    std::string error;
    const bool ok = roots_of(spec, &image, &roots, &error);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "dll fixture collect failed: %s\n", error.c_str());
        return;
    }
    CHECK(roots.size() == 3);
    if (roots.size() == 3) {
        CHECK(roots[0].root_kind == RootKind::DllEntry);
        CHECK(roots[0].ea == kImageBase + 0x1000);
        CHECK(roots[0].rva == 0x1000);
        CHECK(roots[0].export_name == nullptr);
        CHECK(!roots[0].has_ordinal);
        CHECK(roots[0].ordinal == 0);
        CHECK(roots[1].root_kind == RootKind::Export);
        CHECK(roots[1].ea == kImageBase + 0x1010);
        CHECK(roots[1].has_ordinal);
        CHECK(roots[1].ordinal == 5);
        CHECK(roots[1].export_name != nullptr);
        CHECK(std::string(roots[1].export_name) == "DllExport");
        CHECK(roots[2].root_kind == RootKind::Export);
        CHECK(roots[2].ea == kImageBase + 0x1020);
        CHECK(roots[2].export_name == nullptr);
        CHECK(roots[2].has_ordinal);
        CHECK(roots[2].ordinal == 6);
    }
    std::printf("[roots-probe] dll entry + 2 exports: DllEntry PASS\n");
}

void test_dll_without_entry() {
    FixtureSpec spec;
    spec.is_dll = true;
    spec.entry_rva = 0;
    spec.with_exports = false;

    loader::PeImage image;
    std::vector<ModuleFnDesc> roots;
    std::string error;
    const bool ok = roots_of(spec, &image, &roots, &error);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "entry-less dll collect failed: %s\n", error.c_str());
        return;
    }
    CHECK(image.entry_rva == 0);
    CHECK(image.is_dll);
    CHECK(image.exports.empty());
    CHECK(roots.empty());
    CHECK(error.empty());
    std::printf("[roots-probe] dll without entry/exports: no entry root PASS\n");
}

void test_entry_wins_over_export_at_same_ea() {
    {
        FixtureSpec spec;
        spec.entry_rva = 0x1000;
        spec.function_rvas = {0x1000, 0x1010};
        spec.named = {{"EntryExport", 0}, {"Other", 1}};

        loader::PeImage image;
        std::vector<ModuleFnDesc> roots;
        std::string error;
        const bool ok = roots_of(spec, &image, &roots, &error);
        CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "entry/export collision fixture failed: %s\n", error.c_str());
            return;
        }
        CHECK(roots.size() == 2);
        if (roots.size() == 2) {
            CHECK(roots[0].root_kind == RootKind::Entry);
            CHECK(roots[0].ea == kImageBase + 0x1000);
            CHECK(roots[0].export_name == nullptr);
            CHECK(!roots[0].has_ordinal);
            CHECK(roots[0].ordinal == 0);
            CHECK(roots[1].root_kind == RootKind::Export);
            CHECK(roots[1].ea == kImageBase + 0x1010);
            CHECK(roots[1].export_name != nullptr);
            CHECK(std::string(roots[1].export_name) == "Other");
            CHECK(roots[1].ordinal == 6);
        }
        std::printf("[roots-probe] EXE entry beats export at same EA PASS\n");
    }
    {
        FixtureSpec spec;
        spec.is_dll = true;
        spec.entry_rva = 0x1000;
        spec.function_rvas = {0x1000, 0x1010};
        spec.named = {{"EntryExport", 0}, {"Other", 1}};

        loader::PeImage image;
        std::vector<ModuleFnDesc> roots;
        std::string error;
        const bool ok = roots_of(spec, &image, &roots, &error);
        CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "dll entry/export collision fixture failed: %s\n",
                         error.c_str());
            return;
        }
        CHECK(roots.size() == 2);
        if (roots.size() == 2) {
            CHECK(roots[0].root_kind == RootKind::DllEntry);
            CHECK(roots[0].ea == kImageBase + 0x1000);
            CHECK(roots[0].export_name == nullptr);
            CHECK(!roots[0].has_ordinal);
            CHECK(roots[1].root_kind == RootKind::Export);
            CHECK(roots[1].ea == kImageBase + 0x1010);
            CHECK(roots[1].export_name != nullptr);
            CHECK(std::string(roots[1].export_name) == "Other");
            CHECK(roots[1].ordinal == 6);
        }
        std::printf("[roots-probe] DLL entry beats export at same EA PASS\n");
    }
}

void test_export_dedup_same_rva() {
    FixtureSpec spec;
    spec.entry_rva = 0x1020;
    spec.function_rvas = {0x1000, 0x1000, 0x1010};
    spec.named = {{"First", 0}, {"Alias", 1}, {"Last", 2}};

    loader::PeImage image;
    std::vector<ModuleFnDesc> roots;
    std::string error;
    const bool ok = roots_of(spec, &image, &roots, &error);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "export alias fixture failed: %s\n", error.c_str());
        return;
    }
    CHECK(image.exports.size() == 3);
    CHECK(roots.size() == 3);
    if (roots.size() != 3) {
        return;
    }
    CHECK(roots[0].root_kind == RootKind::Entry);
    CHECK(roots[0].ea == kImageBase + 0x1020);

    CHECK(roots[1].root_kind == RootKind::Export);
    CHECK(roots[1].ea == kImageBase + 0x1000);
    CHECK(roots[1].export_name != nullptr);
    CHECK(roots[1].export_name == image.exports[0].name.c_str());
    CHECK(std::string(roots[1].export_name) == "First");
    CHECK(roots[1].has_ordinal);
    CHECK(roots[1].ordinal == 5);

    CHECK(roots[2].root_kind == RootKind::Export);
    CHECK(roots[2].ea == kImageBase + 0x1010);
    CHECK(roots[2].export_name != nullptr);
    CHECK(std::string(roots[2].export_name) == "Last");
    CHECK(roots[2].ordinal == 7);

    for (std::size_t i = 0; i < roots.size(); ++i) {
        for (std::size_t j = i + 1; j < roots.size(); ++j) {
            CHECK(roots[i].ea != roots[j].ea);
        }
    }
    std::printf("[roots-probe] duplicate export RVA keeps first (First over Alias) PASS\n");
}

void test_failures() {
    // Null output pointer.
    {
        FixtureSpec spec;
        spec.function_rvas = {0x1000};
        spec.named = {{"Alpha", 0}};
        loader::PeImage image;
        std::string error;
        const bool parsed = make_image(spec, &image, &error);
        CHECK(parsed);
        if (parsed) {
            error.clear();
            CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, nullptr, &error));
            CHECK(error.find("output") != std::string::npos);
        }
    }

    // Entry RVA plus image base overflows the 32-bit guest space.
    {
        loader::PeImage image;
        image.is_dll = true;
        image.image_base = 0xFFFFFF00u;
        image.entry_rva = 0x200;
        std::vector<ModuleFnDesc> roots;
        std::string error;
        CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error));
        CHECK(error.find("DLL entry") != std::string::npos);
        CHECK(error.find("32-bit") != std::string::npos);
        CHECK(roots.empty());
    }

    // Export RVA plus image base overflows the 32-bit guest space (entry is
    // still representable; the failure must not leave a partial root list).
    {
        loader::PeImage image;
        image.is_dll = false;
        image.image_base = 0xFFFFFF00u;
        image.entry_rva = 0x10;
        image.exports.push_back(make_export_desc("Over", 5, 0x200));
        std::vector<ModuleFnDesc> roots;
        roots.push_back(ModuleFnDesc{});  // pre-existing content must be cleared
        std::string error;
        CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error));
        CHECK(error.find("export 'Over'") != std::string::npos);
        CHECK(error.find("32-bit") != std::string::npos);
        CHECK(roots.empty());
    }

    // Entry-less executable.
    {
        loader::PeImage image;
        image.is_dll = false;
        image.entry_rva = 0;
        std::vector<ModuleFnDesc> roots;
        std::string error;
        CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error));
        CHECK(error.find("executable image has no entry point") != std::string::npos);
        CHECK(roots.empty());
    }

    // Exports without a PE entry.
    {
        loader::PeImage image;
        image.is_dll = true;
        image.entry_rva = 0;
        image.exports.push_back(make_export_desc("E", 5, 0x10));
        std::vector<ModuleFnDesc> roots;
        std::string error;
        CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error));
        CHECK(error.find("exports but no entry point") != std::string::npos);
        CHECK(roots.empty());
    }

    // Forwarder export (the L0a parser rejects these; direct construction
    // checks the root collector does not silently skip one).
    {
        loader::PeImage image;
        image.is_dll = false;
        image.image_base = kImageBase;
        image.entry_rva = 0x10;
        image.exports.push_back(make_export_desc("Fwd", 5, 0x20, true));
        std::vector<ModuleFnDesc> roots;
        std::string error;
        CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error));
        CHECK(error.find("forwarder") != std::string::npos);
        CHECK(roots.empty());
    }

    // Export with RVA 0.
    {
        loader::PeImage image;
        image.is_dll = false;
        image.image_base = kImageBase;
        image.entry_rva = 0x10;
        image.exports.push_back(make_export_desc("Zero", 5, 0));
        std::vector<ModuleFnDesc> roots;
        std::string error;
        CHECK(!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error));
        CHECK(error.find("has RVA 0") != std::string::npos);
        CHECK(roots.empty());
    }

    std::printf("[roots-probe] failure paths (null out, overflow, entry-less, forwarder, rva 0) "
                "PASS\n");
}

int run_real_pe(const std::string& path) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(path, image, &error)) {
        std::fprintf(stderr, "[roots] FAILED path=%s reason=%s\n", path.c_str(), error.c_str());
        return 1;
    }
    std::vector<ModuleFnDesc> roots;
    if (!loader::collect_pe_roots(image, kModuleId, kOwner, &roots, &error)) {
        std::fprintf(stderr, "[roots] FAILED path=%s reason=%s\n", path.c_str(), error.c_str());
        return 1;
    }
    std::printf("[roots] path=%s sha256=%s is_dll=%s entry_rva=0x%08X root_count=%zu\n",
                image.path.c_str(), image.sha256.c_str(), image.is_dll ? "yes" : "no",
                static_cast<unsigned>(image.entry_rva), roots.size());
    for (const ModuleFnDesc& desc : roots) {
        std::printf("[roots]   ea=0x%08X rva=0x%08X kind=%s name=%s ordinal=%s%u\n",
                    static_cast<unsigned>(desc.ea), static_cast<unsigned>(desc.rva),
                    kind_name(desc.root_kind),
                    desc.export_name != nullptr ? desc.export_name : "(none)",
                    desc.has_ordinal ? "" : "n/a:",
                    static_cast<unsigned>(desc.ordinal));
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--pe") {
        return run_real_pe(argv[2]);
    }
    if (argc != 1) {
        std::fprintf(stderr, "usage: %s [--pe <path>]\n", argv[0]);
        return 2;
    }

    test_exe_entry_and_exports();
    test_dll_entry();
    test_dll_without_entry();
    test_entry_wins_over_export_at_same_ea();
    test_export_dedup_same_rva();
    test_failures();

    if (g_failures == 0) {
        std::printf("age-engine-loader-roots: PASS (all probe checks)\n");
        return 0;
    }
    std::printf("age-engine-loader-roots: FAIL (%d failed checks)\n", g_failures);
    return 1;
}
