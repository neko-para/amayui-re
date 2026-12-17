// Module 01 (loader) L0a probe: PE32 metadata extraction.
//
// The default run builds minimal PE32 fixtures in memory (valid headers,
// sections, imports with OriginalFirstThunk==0 and by-ordinal, exports with a
// named and an unnamed ordinal) and asserts both design invariants and the
// rejection reasons for bad inputs. Nothing here reads the game assets; the
// optional `--pe <path>` mode prints readings for a real file.

#include "loader/pe_image.h"
#include "loader/sha256.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace loader = age::engine::loader;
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
constexpr u32 kFileSize = 0x1600;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kRdataRawOffset = 0x600;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kRdataRawSize = 0x1000;
constexpr u32 kEntryRva = 0x1000;
constexpr u32 kImageBase = 0x400000;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;
constexpr u32 kExportDirRva = 0x2000;
constexpr u32 kExportDirSize = 0x100;
constexpr u32 kImportDirRva = 0x2100;
constexpr u32 kImportDirSize = 0x40;
constexpr u32 kResourceRva = 0x2400;
constexpr u32 kResourceSize = 0x10;
constexpr u32 kSecurityOffset = 0x200;
constexpr u32 kSecuritySize = 4;
constexpr u32 kBaseRelocRva = 0x2600;
constexpr u32 kBaseRelocSize = 0x10;
constexpr u32 kIatDirRva = 0x2500;
constexpr u32 kIatDirSize = 0x20;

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

// The loader path contract is UTF-8. These helpers mirror it for the probe's
// own file creation/removal and for feeding UTF-8 strings to load_pe_file.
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

void patch_descriptor_field(std::vector<u8>& bytes, u32 rva, u32 field_offset, u32 value) {
    put_u32(bytes, rdata_offset(rva) + field_offset, value);
}

void patch_section_field(std::vector<u8>& bytes, u32 index, u32 field_offset, u32 value) {
    const std::size_t offset =
        kSectionTableOffset + static_cast<std::size_t>(index) * 40u + field_offset;
    put_u32(bytes, offset, value);
}

void set_last_rdata_byte_nonzero(std::vector<u8>& bytes) {
    bytes[rdata_offset(kRdataRva + kRdataRawSize - 1u)] = static_cast<u8>('X');
}

std::vector<u8> make_valid_fixture() {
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
    put_u16(bytes, kPeOffset + 6, 2);       // NumberOfSections
    put_u32(bytes, kPeOffset + 8, 0x5A17);  // TimeDateStamp (fixture value)
    put_u16(bytes, kPeOffset + 20, kOptionalSize);
    put_u16(bytes, kPeOffset + 22, 0x2102);  // EXECUTABLE_IMAGE | DLL

    // PE32 optional header.
    put_u16(bytes, kOptionalOffset + 0, 0x010B);
    put_u32(bytes, kOptionalOffset + 16, kEntryRva);
    put_u32(bytes, kOptionalOffset + 20, 0x1000);
    put_u32(bytes, kOptionalOffset + 24, 0x2000);
    put_u32(bytes, kOptionalOffset + 28, kImageBase);
    put_u32(bytes, kOptionalOffset + 32, 0x1000);
    put_u32(bytes, kOptionalOffset + 36, 0x200);
    put_u32(bytes, kOptionalOffset + 56, kSizeOfImage);
    put_u32(bytes, kOptionalOffset + 60, kSizeOfHeaders);
    put_u16(bytes, kOptionalOffset + 68, 2);  // Subsystem
    put_u16(bytes, kOptionalOffset + 70, 0x0040);  // DYNAMIC_BASE
    put_u32(bytes, kOptionalOffset + 72, 0x100000);
    put_u32(bytes, kOptionalOffset + 92, 16);  // NumberOfRvaAndSizes

    set_directory(bytes, 0, kExportDirRva, kExportDirSize);
    set_directory(bytes, 1, kImportDirRva, kImportDirSize);
    set_directory(bytes, 2, kResourceRva, kResourceSize);
    set_directory(bytes, 4, kSecurityOffset, kSecuritySize);
    set_directory(bytes, 5, kBaseRelocRva, kBaseRelocSize);
    set_directory(bytes, 9, 0, 0);  // no TLS
    set_directory(bytes, 12, kIatDirRva, kIatDirSize);

    put_section_header(bytes, 0, ".text", 0x200, 0x1000, 0x200, kTextRawOffset, 0x60000020);
    put_section_header(bytes, 1, ".rdata", kRdataRawSize, 0x2000, kRdataRawSize, kRdataRawOffset,
                       0x40000040);
    bytes[kTextRawOffset] = 0xC3;  // ret; the fixture is only metadata

    // Export directory: ordinal base 5, 3 functions, 2 names.
    const std::size_t export_offset = rdata_offset(kExportDirRva);
    put_u32(bytes, export_offset + 12, 0x2030);
    put_u32(bytes, export_offset + 16, 5);
    put_u32(bytes, export_offset + 20, 3);
    put_u32(bytes, export_offset + 24, 2);
    put_u32(bytes, export_offset + 28, 0x2040);
    put_u32(bytes, export_offset + 32, 0x2050);
    put_u32(bytes, export_offset + 36, 0x2060);
    put_cstr(bytes, 0x2030, "FIXTURE.DLL");
    put_u32(bytes, rdata_offset(0x2040) + 0, 0x1000);
    put_u32(bytes, rdata_offset(0x2040) + 4, 0x1010);
    put_u32(bytes, rdata_offset(0x2040) + 8, 0x1020);
    put_u32(bytes, rdata_offset(0x2050) + 0, 0x2070);
    put_u32(bytes, rdata_offset(0x2050) + 4, 0x2080);
    put_u16(bytes, rdata_offset(0x2060) + 0, 0);
    put_u16(bytes, rdata_offset(0x2060) + 2, 1);
    put_cstr(bytes, 0x2070, "Alpha");
    put_cstr(bytes, 0x2080, "Beta");

    // Import descriptor 0: OriginalFirstThunk == 0 (FirstThunk is both the
    // name array and the slot array), one by-name and one by-ordinal import.
    put_u32(bytes, rdata_offset(0x2100) + 0, 0);
    put_u32(bytes, rdata_offset(0x2100) + 4, 0x55667788);
    put_u32(bytes, rdata_offset(0x2100) + 8, 0);
    put_u32(bytes, rdata_offset(0x2100) + 12, 0x2230);
    put_u32(bytes, rdata_offset(0x2100) + 16, 0x2200);
    put_u32(bytes, rdata_offset(0x2200) + 0, 0x2250);
    put_u32(bytes, rdata_offset(0x2200) + 4, 0x80000007);
    put_u32(bytes, rdata_offset(0x2200) + 8, 0);
    put_cstr(bytes, 0x2230, "KERNEL32.dll");
    put_u16(bytes, rdata_offset(0x2250), 0x0042);
    put_cstr(bytes, 0x2252, "ThingA");

    // Import descriptor 1: separate OriginalFirstThunk and FirstThunk.
    put_u32(bytes, rdata_offset(0x2114) + 0, 0x2280);
    put_u32(bytes, rdata_offset(0x2114) + 4, 0);
    put_u32(bytes, rdata_offset(0x2114) + 8, 0);
    put_u32(bytes, rdata_offset(0x2114) + 12, 0x22B0);
    put_u32(bytes, rdata_offset(0x2114) + 16, 0x2300);
    put_u32(bytes, rdata_offset(0x2280) + 0, 0x22C0);
    put_u32(bytes, rdata_offset(0x2280) + 4, 0);
    put_cstr(bytes, 0x22B0, "USER32.dll");
    put_u16(bytes, rdata_offset(0x22C0), 0x0012);
    put_cstr(bytes, 0x22C2, "ThingB");

    // Descriptor 2 (at 0x2128) is the all-zero terminator.
    return bytes;
}

// A variant with no import/export directories, used to exercise section
// virtual-span / raw-window boundaries without data-directory side effects.
std::vector<u8> make_section_edge_fixture() {
    std::vector<u8> bytes = make_valid_fixture();
    set_directory(bytes, 0, 0, 0);
    set_directory(bytes, 1, 0, 0);
    return bytes;
}

void expect_parse_fail(const char* name, const std::vector<u8>& bytes, const char* expected) {
    loader::PeImage image;
    std::string error;
    const bool ok = loader::parse_pe_image(bytes, image, &error);
    if (ok) {
        std::fprintf(stderr, "FAIL [%s]: expected rejection but image parsed\n", name);
        ++g_failures;
        return;
    }
    if (error.find(expected) == std::string::npos) {
        std::fprintf(stderr, "FAIL [%s]: reason '%s' does not contain '%s'\n", name,
                     error.c_str(), expected);
        ++g_failures;
        return;
    }
    std::printf("[pe-probe] %-30s rejected: %s\n", name, error.c_str());
}

void test_sha256() {
    struct Vector {
        const char* text;
        const char* digest;
    };
    const Vector vectors[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };
    for (const Vector& vector : vectors) {
        const std::string text(vector.text);
        CHECK(loader::to_hex(loader::sha256(text.data(), text.size())) == vector.digest);
        CHECK(loader::sha256_hex(text.data(), text.size()) == vector.digest);
        const std::vector<u8> bytes(text.begin(), text.end());
        CHECK(loader::to_hex(loader::sha256(bytes)) == vector.digest);
    }
    std::printf("[pe-probe] sha256 known vectors: PASS\n");
}

void test_valid_fixture() {
    const std::vector<u8> bytes = make_valid_fixture();
    loader::PeImage image;
    std::string error;
    const bool ok = loader::parse_pe_image(bytes, image, &error);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "valid fixture failed: %s\n", error.c_str());
        return;
    }

    CHECK(image.path.empty());
    CHECK(image.bytes == bytes);
    CHECK(image.sha256.size() == 64);
    for (char c : image.sha256) {
        CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }
    CHECK(image.sha256 == loader::sha256_hex(bytes.data(), bytes.size()));

    CHECK(image.machine == 0x014C);
    CHECK(image.magic == 0x010B);
    CHECK(image.image_base == kImageBase);
    CHECK(image.entry_rva == kEntryRva);
    CHECK(image.size_of_image == kSizeOfImage);
    CHECK(image.size_of_headers == kSizeOfHeaders);
    CHECK(image.size_of_stack_reserve == 0x100000);
    CHECK(image.is_dll);
    CHECK(image.dynamic_base);
    CHECK(image.has_reloc);
    CHECK(!image.has_tls_directory);
    CHECK(image.export_directory_rva == kExportDirRva);
    CHECK(image.export_directory_size == kExportDirSize);
    CHECK(image.import_directory_rva == kImportDirRva);
    CHECK(image.import_directory_size == kImportDirSize);
    CHECK(image.resource_rva == kResourceRva);
    CHECK(image.resource_size == kResourceSize);
    CHECK(image.security_offset == kSecurityOffset);
    CHECK(image.security_size == kSecuritySize);
    CHECK(image.base_reloc_rva == kBaseRelocRva);
    CHECK(image.base_reloc_size == kBaseRelocSize);
    CHECK(image.tls_rva == 0);
    CHECK(image.tls_size == 0);
    CHECK(image.iat_directory_rva == kIatDirRva);
    CHECK(image.iat_directory_size == kIatDirSize);
    CHECK(image.export_module_name == "FIXTURE.DLL");

    CHECK(image.sections.size() == 2);
    CHECK(image.sections[0].name == ".text");
    CHECK(image.sections[0].va == 0x1000);
    CHECK(image.sections[0].vsize == 0x200);
    CHECK(image.sections[0].raw_offset == kTextRawOffset);
    CHECK(image.sections[0].raw_size == 0x200);
    CHECK(image.sections[0].executable());
    CHECK(image.sections[1].name == ".rdata");
    CHECK(image.sections[1].va == 0x2000);
    CHECK(image.sections[1].vsize == kRdataRawSize);
    CHECK(image.sections[1].raw_offset == kRdataRawOffset);
    CHECK(image.sections[1].raw_size == kRdataRawSize);
    CHECK(!image.sections[1].executable());

    u32 file_offset = 0;
    CHECK(image.section_of_rva(0x1000) == &image.sections[0]);
    CHECK(image.section_of_rva(0x2000) == &image.sections[1]);
    CHECK(image.section_of_rva(0x1200) == nullptr);
    CHECK(image.section_of_rva(0x3000) == nullptr);
    CHECK(image.rva_to_file_offset(0x1000, &file_offset));
    CHECK(file_offset == 0x400);
    CHECK(image.rva_to_file_offset(0x2000, &file_offset));
    CHECK(file_offset == kRdataRawOffset);
    CHECK(image.rva_to_file_offset(0x2FFF, &file_offset));
    CHECK(file_offset == kFileSize - 1);
    CHECK(image.rva_to_file_offset(0x50, &file_offset));
    CHECK(file_offset == 0x50);
    CHECK(!image.rva_to_file_offset(0x1200, &file_offset));
    CHECK(!image.rva_to_file_offset(0x3000, &file_offset));

    CHECK(image.imports.size() == 3);
    if (image.imports.size() == 3) {
        const loader::ImportSlot& first = image.imports[0];
        CHECK(first.slot_rva == 0x2200);
        CHECK(first.slot_ea == kImageBase + 0x2200);
        CHECK(first.descriptor_index == 0);
        CHECK(first.slot_index == 0);
        CHECK(first.dll_name == "KERNEL32.dll");
        CHECK(!first.key.by_ordinal);
        CHECK(first.key.name == "ThingA");
        CHECK(first.key.ordinal == 0);
        CHECK(first.hint == 0x0042);
        CHECK(first.original_thunk_value == 0x2250);
        CHECK(first.original_first_thunk == 0);
        CHECK(first.first_thunk == 0x2200);
        CHECK(first.time_date_stamp == 0x55667788);
        CHECK(first.forwarder_chain == 0);
        CHECK(first.name_array_from_first_thunk);

        const loader::ImportSlot& second = image.imports[1];
        CHECK(second.slot_rva == 0x2204);
        CHECK(second.slot_ea == kImageBase + 0x2204);
        CHECK(second.descriptor_index == 0);
        CHECK(second.slot_index == 1);
        CHECK(second.dll_name == "KERNEL32.dll");
        CHECK(second.key.by_ordinal);
        CHECK(second.key.name.empty());
        CHECK(second.key.ordinal == 7);
        CHECK(second.hint == 0);
        CHECK(second.original_thunk_value == 0x80000007);
        CHECK(second.name_array_from_first_thunk);

        const loader::ImportSlot& third = image.imports[2];
        CHECK(third.slot_rva == 0x2300);
        CHECK(third.slot_ea == kImageBase + 0x2300);
        CHECK(third.descriptor_index == 1);
        CHECK(third.slot_index == 0);
        CHECK(third.dll_name == "USER32.dll");
        CHECK(!third.key.by_ordinal);
        CHECK(third.key.name == "ThingB");
        CHECK(third.hint == 0x0012);
        CHECK(third.original_thunk_value == 0x22C0);
        CHECK(third.original_first_thunk == 0x2280);
        CHECK(third.first_thunk == 0x2300);
        CHECK(!third.name_array_from_first_thunk);
    }

    CHECK(image.exports.size() == 3);
    if (image.exports.size() == 3) {
        CHECK(image.exports[0].name == "Alpha");
        CHECK(image.exports[0].ordinal == 5);
        CHECK(image.exports[0].rva == 0x1000);
        CHECK(!image.exports[0].forwarder);
        CHECK(image.exports[1].name == "Beta");
        CHECK(image.exports[1].ordinal == 6);
        CHECK(image.exports[1].rva == 0x1010);
        CHECK(!image.exports[1].forwarder);
        CHECK(image.exports[2].name.empty());
        CHECK(image.exports[2].ordinal == 7);
        CHECK(image.exports[2].rva == 0x1020);
        CHECK(!image.exports[2].forwarder);
    }
    const loader::ExportDesc* by_name = image.find_export_by_name("Alpha");
    CHECK(by_name != nullptr);
    if (by_name != nullptr) {
        CHECK(by_name->ordinal == 5);
        CHECK(by_name->rva == 0x1000);
    }
    const loader::ExportDesc* by_name_lower = image.find_export_by_name("alpha");
    CHECK(by_name_lower == nullptr);
    const loader::ExportDesc* by_ordinal = image.find_export_by_ordinal(7);
    CHECK(by_ordinal != nullptr);
    if (by_ordinal != nullptr) {
        CHECK(by_ordinal->rva == 0x1020);
        CHECK(by_ordinal->name.empty());
    }
    CHECK(image.find_export_by_ordinal(4) == nullptr);

    // Valid EXE variant: not a DLL, no dynamic base, no reloc directory.
    std::vector<u8> exe_bytes = make_valid_fixture();
    put_u16(exe_bytes, kPeOffset + 22, 0x0102);
    put_u16(exe_bytes, kOptionalOffset + 70, 0);
    set_directory(exe_bytes, 5, 0, 0);
    loader::PeImage exe_image;
    std::string exe_error;
    CHECK(loader::parse_pe_image(exe_bytes, exe_image, &exe_error));
    if (exe_error.empty()) {
        CHECK(!exe_image.is_dll);
        CHECK(!exe_image.dynamic_base);
        CHECK(!exe_image.has_reloc);
    }

    std::printf("[pe-probe] valid fixture: sections=%zu imports=%zu exports=%zu sha256=%s\n",
                image.sections.size(), image.imports.size(), image.exports.size(),
                image.sha256.c_str());
}

void test_section_edges() {
    // VirtualSize < SizeOfRawData: raw padding beyond VirtualSize is not
    // addressable as image content; raw bytes inside VirtualSize are.
    {
        std::vector<u8> bytes = make_section_edge_fixture();
        patch_section_field(bytes, 1, 8, 0x100);  // .rdata vsize 0x100 < raw 0x1000
        loader::PeImage image;
        std::string error;
        CHECK(loader::parse_pe_image(bytes, image, &error));
        if (error.empty()) {
            u32 file_offset = 0;
            CHECK(image.section_of_rva(0x20FF) == &image.sections[1]);
            CHECK(image.section_of_rva(0x2100) == nullptr);
            CHECK(image.section_of_rva(0x2FFF) == nullptr);
            CHECK(image.rva_to_file_offset(0x20FF, &file_offset));
            CHECK(file_offset == kRdataRawOffset + 0xFF);
            CHECK(!image.rva_to_file_offset(0x2100, &file_offset));
        }
    }

    // VirtualSize == 0: this slice follows design 01 §3.2 (no fallback to
    // SizeOfRawData); the section contributes no virtual span.
    {
        std::vector<u8> bytes = make_section_edge_fixture();
        patch_section_field(bytes, 1, 8, 0);  // .rdata vsize 0
        loader::PeImage image;
        std::string error;
        CHECK(loader::parse_pe_image(bytes, image, &error));
        if (error.empty()) {
            u32 file_offset = 0;
            CHECK(image.section_of_rva(0x2000) == nullptr);
            CHECK(image.section_of_rva(0x2100) == nullptr);
            CHECK(!image.rva_to_file_offset(0x2000, &file_offset));
            CHECK(image.section_of_rva(0x1000) == &image.sections[0]);
        }
    }

    // SizeOfRawData == 0 (BSS-style): the section has a virtual span but no
    // file bytes, so RVA-to-file mapping fails.
    {
        std::vector<u8> bytes = make_section_edge_fixture();
        patch_section_field(bytes, 1, 16, 0);  // .rdata raw_size 0
        loader::PeImage image;
        std::string error;
        CHECK(loader::parse_pe_image(bytes, image, &error));
        if (error.empty()) {
            u32 file_offset = 0;
            CHECK(image.section_of_rva(0x2000) == &image.sections[1]);
            CHECK(image.section_of_rva(0x2FFF) == &image.sections[1]);
            CHECK(!image.rva_to_file_offset(0x2000, &file_offset));
        }
    }

    // DLL with no exports may omit AddressOfEntryPoint.
    {
        std::vector<u8> bytes = make_section_edge_fixture();
        put_u32(bytes, kOptionalOffset + 16, 0);
        put_u16(bytes, kPeOffset + 22, 0x2102);
        loader::PeImage image;
        std::string error;
        CHECK(loader::parse_pe_image(bytes, image, &error));
        if (error.empty()) {
            CHECK(image.entry_rva == 0);
            CHECK(image.is_dll);
        }
    }

    std::printf("[pe-probe] section edges (vsize/raw_size): PASS\n");
}

void test_negative_cases() {
    {
        std::vector<u8> bytes = make_valid_fixture();
        bytes[0] = 'X';
        expect_parse_fail("bad-mz", bytes, "MZ");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        bytes[kPeOffset + 2] = 1;
        expect_parse_fail("bad-pe-signature", bytes, "signature");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u16(bytes, kOptionalOffset, 0x020B);
        expect_parse_fail("pe32-plus", bytes, "PE32+");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u16(bytes, kPeOffset + 4, 0x8664);
        expect_parse_fail("bad-machine", bytes, "machine");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        bytes.resize(0x30);
        expect_parse_fail("truncated-dos-header", bytes, "DOS header");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_section_field(bytes, 1, 20, 0x1000);  // .rdata raw offset past file
        expect_parse_fail("bad-section-raw", bytes, "raw range");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_section_field(bytes, 1, 8, 0x2000);  // .rdata virtual size past SizeOfImage
        expect_parse_fail("bad-section-virtual", bytes, "virtual range");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_descriptor_field(bytes, 0x2100, 16, 0);
        expect_parse_fail("import-first-thunk-zero", bytes, "FirstThunk 0");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_descriptor_field(bytes, 0x2100, 12, 0x2FFF);
        set_last_rdata_byte_nonzero(bytes);
        expect_parse_fail("import-name-not-nul", bytes, "NUL");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2200), 0x80010007);
        expect_parse_fail("import-ordinal-high-bits", bytes, "high bits");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2200), 0x2FFD);
        set_last_rdata_byte_nonzero(bytes);
        expect_parse_fail("import-thunk-name-not-nul", bytes, "NUL");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_descriptor_field(bytes, 0x2114, 16, 0x5000);
        expect_parse_fail("import-slot-out-of-mapped", bytes, "not in any mapped section");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_descriptor_field(bytes, 0x2114, 16, 0x2200);
        expect_parse_fail("import-duplicate-slot", bytes, "duplicate IAT slot");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2128) + 4, 1);  // timestamp only, not all zero
        expect_parse_fail("import-nonzero-terminator", bytes, "Name RVA 0");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_descriptor_field(bytes, 0x2100, 16, 0x2FFC);
        put_u32(bytes, rdata_offset(0x2FFC), 0x80000007);
        expect_parse_fail("import-thunk-not-terminated", bytes, "zero terminator");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2040), 0x2500);  // export RVA in .rdata
        expect_parse_fail("export-rva-not-code", bytes, "not in an executable");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(kExportDirRva) + 28, 0);  // AddressOfFunctions
        expect_parse_fail("export-functions-rva-zero", bytes, "address table RVA is 0");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2050), 0);  // first name pointer
        expect_parse_fail("export-name-pointer-zero", bytes, "has RVA 0");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2050), 0x2FFF);
        set_last_rdata_byte_nonzero(bytes);
        expect_parse_fail("export-name-not-nul", bytes, "NUL");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u16(bytes, rdata_offset(0x2060), 3);  // NumberOfFunctions == 3
        expect_parse_fail("export-ordinal-index-oob", bytes, "out of range");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(0x2044), kExportDirRva + 8);  // inside export dir
        expect_parse_fail("export-forwarder", bytes, "forwarder");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        set_directory(bytes, 9, 0x2700, 0x10);
        loader::PeImage image;
        std::string error;
        const bool ok = loader::parse_pe_image(bytes, image, &error);
        CHECK(!ok);
        CHECK(error.find("TLS") != std::string::npos);
        CHECK(image.has_tls_directory);
        if (!ok) {
            std::printf("[pe-probe] %-30s rejected: %s\n", "tls-directory", error.c_str());
        }
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_cstr(bytes, 0x22D0, "kernel32.DLL");
        patch_descriptor_field(bytes, 0x2114, 12, 0x22D0);
        loader::PeImage image;
        std::string error;
        const bool ok = loader::parse_pe_image(bytes, image, &error);
        CHECK(!ok);
        CHECK(error.find("duplicate import descriptor DLL name") != std::string::npos);
        CHECK(error.find("descriptor #0") != std::string::npos);
        CHECK(error.find("descriptor #1") != std::string::npos);
        CHECK(error.find("KERNEL32.dll") != std::string::npos);
        CHECK(error.find("kernel32.DLL") != std::string::npos);
        if (!ok) {
            std::printf("[pe-probe] %-30s rejected: %s\n", "import-duplicate-dll-case", error.c_str());
        }
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 92, 17);  // only 16 fit in 224 bytes
        expect_parse_fail("number-of-rva-and-sizes-overflow", bytes, "NumberOfRvaAndSizes");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 16, 0x2000);  // entry in non-executable .rdata
        expect_parse_fail("entry-rva-not-code", bytes, "not in an executable");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 16, 0);  // entry 0 with exports present
        expect_parse_fail("entry-missing-with-exports", bytes, "module has exports but no entry point");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 16, 0);
        put_u16(bytes, kPeOffset + 22, 0x0102);  // EXE, not DLL
        set_directory(bytes, 0, 0, 0);           // no exports
        expect_parse_fail("entry-missing-executable", bytes, "executable image has no entry point");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        patch_section_field(bytes, 1, 8, 0x100);  // imports at 0x2100 are raw padding
        expect_parse_fail("import-in-raw-padding", bytes, "not backed by raw data");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u16(bytes, kPeOffset + 6, 0);
        expect_parse_fail("no-sections", bytes, "NumberOfSections 0");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u16(bytes, kPeOffset + 20, 0xFF00);  // optional header claims past EOF
        expect_parse_fail("optional-header-truncated", bytes, "optional header is truncated");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 60, 0x1C0);  // SizeOfHeaders
        bytes.resize(0x1C0);                          // 2 section headers need 0x1C8
        expect_parse_fail("section-table-truncated", bytes, "section table is truncated");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 60, 0x2000);  // SizeOfHeaders past file
        expect_parse_fail("size-of-headers-past-file", bytes, "exceeds file size");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, kOptionalOffset + 28, 0xFFFFF000);  // ImageBase + SizeOfImage > 4 GiB
        expect_parse_fail("image-base-overflow", bytes, "exceeds the 32-bit guest space");
    }
    {
        std::vector<u8> bytes = make_valid_fixture();
        put_u32(bytes, rdata_offset(kExportDirRva) + 16, 0xFFFF);  // ordinal base
        expect_parse_fail("export-ordinal-16bit-overflow", bytes, "16-bit range");
    }
}

void test_load_file() {
    const std::vector<u8> bytes = make_valid_fixture();
    const std::filesystem::path directory = std::filesystem::temp_directory_path();
    const std::string unique =
        "age-engine-pe-probe-" +
        std::to_string(static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::filesystem::path path = directory / native_path_from_utf8(unique + ".bin");
    const std::string path_utf8 = path_to_utf8(path);
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    loader::PeImage image;
    std::string error;
    const bool ok = loader::load_pe_file(path_utf8, image, &error);
    CHECK(ok);
    if (ok) {
        CHECK(image.path == path_utf8);
        CHECK(image.bytes == bytes);
        CHECK(image.sha256 == loader::sha256_hex(bytes.data(), bytes.size()));
    } else {
        std::fprintf(stderr, "load_pe_file failed: %s\n", error.c_str());
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    // Non-ASCII UTF-8 file name: the public path contract is UTF-8 on every
    // platform (Windows converts to native wide before opening). This runs on
    // POSIX here; the Windows branch is unverified on this host.
    {
        const std::string non_ascii_name =
            "age-engine-pe-\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E-" + unique + ".bin";
        const std::filesystem::path non_ascii_path =
            directory / native_path_from_utf8(non_ascii_name);
        const std::string non_ascii_utf8 = path_to_utf8(non_ascii_path);
        {
            std::ofstream out(non_ascii_path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        loader::PeImage non_ascii_image;
        std::string non_ascii_error;
        const bool non_ascii_ok =
            loader::load_pe_file(non_ascii_utf8, non_ascii_image, &non_ascii_error);
        CHECK(non_ascii_ok);
        if (non_ascii_ok) {
            CHECK(non_ascii_image.path == non_ascii_utf8);
            CHECK(non_ascii_image.bytes == bytes);
        } else {
            std::fprintf(stderr, "load_pe_file non-ASCII path failed: %s\n",
                         non_ascii_error.c_str());
        }
        std::filesystem::remove(non_ascii_path, ignored);
    }

    loader::PeImage missing;
    std::string missing_error;
    const std::filesystem::path missing_path = directory / native_path_from_utf8(unique + ".missing");
    CHECK(!loader::load_pe_file(path_to_utf8(missing_path), missing, &missing_error));
    CHECK(missing_error.find("cannot open") != std::string::npos);

    const std::filesystem::path empty_path = directory / native_path_from_utf8(unique + ".empty");
    {
        std::ofstream empty(empty_path, std::ios::binary);
    }
    loader::PeImage empty_image;
    std::string empty_error;
    CHECK(!loader::load_pe_file(path_to_utf8(empty_path), empty_image, &empty_error));
    CHECK(empty_error.find("empty") != std::string::npos);
    std::filesystem::remove(empty_path, ignored);

    std::printf("[pe-probe] load_pe_file fixture (UTF-8 paths): PASS\n");
}

int run_real_pe(const std::string& path) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(path, image, &error)) {
        std::fprintf(stderr, "[pe] FAILED path=%s reason=%s\n", path.c_str(), error.c_str());
        return 1;
    }
    std::printf("[pe] path=%s\n", image.path.c_str());
    std::printf("[pe] sha256=%s\n", image.sha256.c_str());
    std::printf("[pe] machine=0x%04X magic=0x%04X image_base=0x%08X entry_rva=0x%08X "
                "size_of_image=0x%08X size_of_headers=0x%08X stack_reserve=0x%08X "
                "is_dll=%s dynamic_base=%s has_reloc=%s has_tls=%s\n",
                static_cast<unsigned>(image.machine), static_cast<unsigned>(image.magic),
                static_cast<unsigned>(image.image_base), static_cast<unsigned>(image.entry_rva),
                static_cast<unsigned>(image.size_of_image),
                static_cast<unsigned>(image.size_of_headers),
                static_cast<unsigned>(image.size_of_stack_reserve),
                image.is_dll ? "yes" : "no", image.dynamic_base ? "yes" : "no",
                image.has_reloc ? "yes" : "no", image.has_tls_directory ? "yes" : "no");
    std::printf("[pe] directories: export=0x%08X/0x%X import=0x%08X/0x%X "
                "resource=0x%08X/0x%X security=0x%08X/0x%X base_reloc=0x%08X/0x%X "
                "tls=0x%08X/0x%X iat=0x%08X/0x%X\n",
                static_cast<unsigned>(image.export_directory_rva),
                static_cast<unsigned>(image.export_directory_size),
                static_cast<unsigned>(image.import_directory_rva),
                static_cast<unsigned>(image.import_directory_size),
                static_cast<unsigned>(image.resource_rva),
                static_cast<unsigned>(image.resource_size),
                static_cast<unsigned>(image.security_offset),
                static_cast<unsigned>(image.security_size),
                static_cast<unsigned>(image.base_reloc_rva),
                static_cast<unsigned>(image.base_reloc_size), static_cast<unsigned>(image.tls_rva),
                static_cast<unsigned>(image.tls_size),
                static_cast<unsigned>(image.iat_directory_rva),
                static_cast<unsigned>(image.iat_directory_size));
    std::printf("[pe] sections=%zu\n", image.sections.size());
    for (const loader::PeSection& section : image.sections) {
        std::printf("[pe]   section name='%s' va=0x%08X vsize=0x%08X raw_offset=0x%08X "
                    "raw_size=0x%08X chars=0x%08X executable=%s\n",
                    section.name.c_str(), static_cast<unsigned>(section.va),
                    static_cast<unsigned>(section.vsize), static_cast<unsigned>(section.raw_offset),
                    static_cast<unsigned>(section.raw_size),
                    static_cast<unsigned>(section.characteristics),
                    section.executable() ? "yes" : "no");
    }

    u32 descriptor_count = 0;
    std::map<std::string, std::size_t> per_dll;
    std::set<u32> oft_zero_descriptors;
    for (const loader::ImportSlot& slot : image.imports) {
        if (slot.descriptor_index + 1u > descriptor_count) {
            descriptor_count = slot.descriptor_index + 1u;
        }
        ++per_dll[slot.dll_name];
        if (slot.name_array_from_first_thunk) {
            oft_zero_descriptors.insert(slot.descriptor_index);
        }
    }
    std::printf("[pe] imports: function_slots=%zu descriptors=%u dlls=%zu oft0_descriptors=%zu\n",
                image.imports.size(), static_cast<unsigned>(descriptor_count), per_dll.size(),
                oft_zero_descriptors.size());
    for (const auto& entry : per_dll) {
        std::printf("[pe]   import-dll %s function_slots=%zu\n", entry.first.c_str(), entry.second);
    }
    std::size_t named_exports = 0;
    for (const loader::ExportDesc& export_desc : image.exports) {
        if (!export_desc.name.empty()) {
            ++named_exports;
        }
    }
    std::printf("[pe] exports: count=%zu named=%zu\n", image.exports.size(), named_exports);
    for (const loader::ExportDesc& export_desc : image.exports) {
        std::printf("[pe]   export name='%s' ordinal=%u rva=0x%08X forwarder=%s\n",
                    export_desc.name.c_str(), static_cast<unsigned>(export_desc.ordinal),
                    static_cast<unsigned>(export_desc.rva), export_desc.forwarder ? "yes" : "no");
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

    test_sha256();
    test_valid_fixture();
    test_section_edges();
    test_negative_cases();
    test_load_file();

    if (g_failures == 0) {
        std::printf("age-engine-loader-pe: PASS (all probe checks)\n");
        return 0;
    }
    std::printf("age-engine-loader-pe: FAIL (%d failed checks)\n", g_failures);
    return 1;
}
