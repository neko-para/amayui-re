#include "loader/pe_image.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "loader/sha256.h"

namespace age::engine::loader {
namespace {

constexpr u32 kDosHeaderSize = 0x40;
constexpr u16 kPe32Magic = 0x010Bu;
constexpr u16 kMachineI386 = 0x014Cu;
constexpr u16 kFileDll = 0x2000u;
constexpr u16 kDllDynamicBase = 0x0040u;
constexpr u32 kImportDescriptorSize = 20;
constexpr u32 kSectionHeaderSize = 40;
constexpr u32 kExportDirectorySize = 40;

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
    return buffer;
}

// DLL names are compared ASCII case-insensitively (module-name semantics;
// design 01 §2.4/§3.1). Only ASCII letters are folded; other bytes stay.
std::string ascii_fold_dll_name(std::string name) {
    for (char& c : name) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return name;
}

// The public path contract is UTF-8 on every platform. std::filesystem::path
// built from a char8_t sequence is interpreted as UTF-8 and converted to the
// native wide path on Windows; POSIX keeps the UTF-8 bytes.
std::filesystem::path native_path_from_utf8(const std::string& utf8) {
#if defined(__cpp_char8_t) && __cpp_char8_t >= 201811L
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
#else
    return std::filesystem::u8path(utf8);
#endif
}

bool read_u16(const std::vector<u8>& bytes, u64 offset, u16* value) {
    if (offset > bytes.size() || bytes.size() - static_cast<std::size_t>(offset) < 2) {
        return false;
    }
    const u8* p = bytes.data() + static_cast<std::size_t>(offset);
    *value = static_cast<u16>(p[0] | (static_cast<u16>(p[1]) << 8));
    return true;
}

bool read_u32(const std::vector<u8>& bytes, u64 offset, u32* value) {
    if (offset > bytes.size() || bytes.size() - static_cast<std::size_t>(offset) < 4) {
        return false;
    }
    const u8* p = bytes.data() + static_cast<std::size_t>(offset);
    *value = static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
             (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
    return true;
}

u64 virtual_span(const PeSection& section) {
    // Design 01 §3.2: only min(SizeOfRawData, VirtualSize) raw bytes are mapped
    // and the section fills to VirtualSize. There is no fallback to
    // SizeOfRawData when VirtualSize is 0.
    return section.vsize;
}

// Locate the file offset of `rva` when it is backed by PE header bytes or by
// raw bytes of one section, and report how many contiguous raw bytes are
// available from there.
bool map_raw_at(const PeImage& image, u32 rva, u64* offset, u64* available) {
    const u64 file_size = image.bytes.size();
    const u64 header_limit = std::min<u64>(image.size_of_headers, file_size);
    if (rva < image.size_of_headers) {
        if (static_cast<u64>(rva) >= header_limit) {
            return false;
        }
        *offset = rva;
        *available = header_limit - rva;
        return true;
    }
    for (const PeSection& section : image.sections) {
        if (rva < section.va) {
            continue;
        }
        const u64 delta = static_cast<u64>(rva) - section.va;
        if (delta >= virtual_span(section)) {
            continue;
        }
        if (delta >= section.raw_size) {
            return false;
        }
        *offset = static_cast<u64>(section.raw_offset) + delta;
        *available = static_cast<u64>(section.raw_size) - delta;
        return true;
    }
    return false;
}

// Ensure [rva, rva + length) is contiguous raw data in the PE header or in one
// section (never crossing a boundary).
bool map_raw_span(const PeImage& image, u32 rva, u64 length, u64* offset) {
    if (length == 0) {
        *offset = 0;
        return true;
    }
    u64 start = 0;
    u64 available = 0;
    if (!map_raw_at(image, rva, &start, &available)) {
        return false;
    }
    if (available < length) {
        return false;
    }
    *offset = start;
    return true;
}

bool read_ascii(const PeImage& image, u32 rva, std::string* out, std::string* why) {
    u64 offset = 0;
    u64 available = 0;
    if (!map_raw_at(image, rva, &offset, &available)) {
        *why = "RVA " + hex32(rva) + " is not backed by PE header or section raw data";
        return false;
    }
    const u8* p = image.bytes.data() + static_cast<std::size_t>(offset);
    for (u64 i = 0; i < available; ++i) {
        if (p[i] == 0) {
            out->assign(reinterpret_cast<const char*>(p), static_cast<std::size_t>(i));
            return true;
        }
    }
    *why = "RVA " + hex32(rva) + " has no NUL terminator within " +
            std::to_string(available) + " mapped raw byte(s)";
    return false;
}

bool is_code_rva(const PeImage& image, u32 rva) {
    const PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    return static_cast<u64>(rva) - section->va < section->raw_size;
}

bool parse_imports(PeImage& image, std::string* error) {
    if (image.import_directory_rva == 0) {
        return true;
    }

    std::set<u32> seen_slots;
    std::map<std::string, std::pair<u64, std::string>> seen_dll_names;
    for (u64 descriptor_index = 0;; ++descriptor_index) {
        if (descriptor_index > std::numeric_limits<u32>::max()) {
            return fail(error, "import descriptor index exceeds 32 bits");
        }
        const u64 descriptor_rva64 =
            static_cast<u64>(image.import_directory_rva) + descriptor_index * kImportDescriptorSize;
        if (descriptor_rva64 > 0xFFFFFFFFull) {
            return fail(error, "import descriptor table is not terminated by an all-zero descriptor "
                               "(descriptor #" + std::to_string(descriptor_index) + " runs past 4 GiB)");
        }
        u64 descriptor_offset = 0;
        if (!map_raw_span(image, static_cast<u32>(descriptor_rva64), kImportDescriptorSize,
                          &descriptor_offset)) {
            return fail(error, "import descriptor #" + std::to_string(descriptor_index) +
                                   " at RVA " + hex32(static_cast<u32>(descriptor_rva64)) +
                                   " is not backed by raw data; the descriptor table is not "
                                   "terminated by an all-zero descriptor");
        }
        u32 original_first_thunk = 0;
        u32 time_date_stamp = 0;
        u32 forwarder_chain = 0;
        u32 name_rva = 0;
        u32 first_thunk = 0;
        (void)read_u32(image.bytes, descriptor_offset + 0, &original_first_thunk);
        (void)read_u32(image.bytes, descriptor_offset + 4, &time_date_stamp);
        (void)read_u32(image.bytes, descriptor_offset + 8, &forwarder_chain);
        (void)read_u32(image.bytes, descriptor_offset + 12, &name_rva);
        (void)read_u32(image.bytes, descriptor_offset + 16, &first_thunk);
        if (original_first_thunk == 0 && time_date_stamp == 0 && forwarder_chain == 0 &&
            name_rva == 0 && first_thunk == 0) {
            break;
        }

        const std::string where =
            "import descriptor #" + std::to_string(descriptor_index);
        if (name_rva == 0) {
            return fail(error, where + " has Name RVA 0");
        }
        if (first_thunk == 0) {
            return fail(error, where + " has FirstThunk 0 (no IAT slot location)");
        }
        std::string dll_name;
        std::string why;
        if (!read_ascii(image, name_rva, &dll_name, &why)) {
            return fail(error, where + " module name: " + why);
        }
        if (dll_name.empty()) {
            return fail(error, where + " has an empty module name (Name RVA " + hex32(name_rva) + ")");
        }
        const std::string folded_dll_name = ascii_fold_dll_name(dll_name);
        const auto seen_dll = seen_dll_names.find(folded_dll_name);
        if (seen_dll != seen_dll_names.end()) {
            return fail(error, "duplicate import descriptor DLL name '" + dll_name +
                                   "' at descriptor #" + std::to_string(descriptor_index) +
                                   "; descriptor #" + std::to_string(seen_dll->second.first) +
                                   " already used '" + seen_dll->second.second +
                                   "' (DLL names match ASCII case-insensitively)");
        }
        seen_dll_names.emplace(folded_dll_name, std::make_pair(descriptor_index, dll_name));

        // OriginalFirstThunk == 0 is a normal form: FirstThunk carries both the
        // name array and the slot array.
        const u32 name_array_rva = original_first_thunk != 0 ? original_first_thunk : first_thunk;
        for (u64 thunk_index = 0;; ++thunk_index) {
            if (thunk_index > std::numeric_limits<u32>::max()) {
                return fail(error, where + " (" + dll_name + ") thunk index exceeds 32 bits");
            }
            const u64 thunk_rva64 = static_cast<u64>(name_array_rva) + thunk_index * 4u;
            if (thunk_rva64 > 0xFFFFFFFFull) {
                return fail(error, where + " (" + dll_name +
                                       ") thunk table has no zero terminator within 32-bit RVA space");
            }
            const u32 thunk_rva = static_cast<u32>(thunk_rva64);
            u64 thunk_offset = 0;
            if (!map_raw_span(image, thunk_rva, 4, &thunk_offset)) {
                return fail(error, where + " (" + dll_name + ") thunk #" +
                                       std::to_string(thunk_index) + " at RVA " + hex32(thunk_rva) +
                                       " is not backed by raw data; the thunk table has no zero "
                                       "terminator");
            }
            u32 thunk_value = 0;
            (void)read_u32(image.bytes, thunk_offset, &thunk_value);
            if (thunk_value == 0) {
                break;
            }

            const u64 slot_rva64 = static_cast<u64>(first_thunk) + thunk_index * 4u;
            if (slot_rva64 > 0xFFFFFFFFull) {
                return fail(error, where + " (" + dll_name + ") IAT slot #" +
                                       std::to_string(thunk_index) + " RVA overflows 32 bits");
            }
            const u32 slot_rva = static_cast<u32>(slot_rva64);
            if (image.section_of_rva(slot_rva) == nullptr) {
                return fail(error, where + " (" + dll_name + ") IAT slot #" +
                                       std::to_string(thunk_index) + " RVA " + hex32(slot_rva) +
                                       " is not in any mapped section");
            }
            const u64 slot_ea64 = static_cast<u64>(image.image_base) + slot_rva;
            if (slot_ea64 > 0xFFFFFFFFull) {
                return fail(error, where + " (" + dll_name + ") IAT slot #" +
                                       std::to_string(thunk_index) + " EA overflows 32 bits");
            }
            const u32 slot_ea = static_cast<u32>(slot_ea64);
            if (!seen_slots.insert(slot_ea).second) {
                return fail(error, "duplicate IAT slot EA " + hex32(slot_ea) + " (slot RVA " +
                                       hex32(slot_rva) + ") at " + where + " (" + dll_name +
                                       ") slot #" + std::to_string(thunk_index));
            }

            ImportSlot slot;
            slot.slot_rva = slot_rva;
            slot.slot_ea = slot_ea;
            slot.descriptor_index = static_cast<u32>(descriptor_index);
            slot.slot_index = static_cast<u32>(thunk_index);
            slot.dll_name = dll_name;
            slot.original_thunk_value = thunk_value;
            slot.original_first_thunk = original_first_thunk;
            slot.first_thunk = first_thunk;
            slot.time_date_stamp = time_date_stamp;
            slot.forwarder_chain = forwarder_chain;
            slot.name_array_from_first_thunk = original_first_thunk == 0;

            if ((thunk_value & 0x80000000u) != 0) {
                // High bit set: by-ordinal. Only bit 31 and the low 16 bits
                // are meaningful; all other bits must be clear.
                if ((thunk_value & 0x7FFF0000u) != 0) {
                    return fail(error, where + " (" + dll_name + ") thunk #" +
                                           std::to_string(thunk_index) + " value " +
                                           hex32(thunk_value) +
                                           " has invalid high bits for an ordinal import");
                }
                slot.key.by_ordinal = true;
                slot.key.ordinal = static_cast<u16>(thunk_value & 0xFFFFu);
                slot.hint = 0;
            } else {
                u64 hint_name_offset = 0;
                u64 hint_name_available = 0;
                if (!map_raw_at(image, thunk_value, &hint_name_offset, &hint_name_available)) {
                    return fail(error, where + " (" + dll_name + ") thunk #" +
                                           std::to_string(thunk_index) + " hint/name RVA " +
                                           hex32(thunk_value) + " is not backed by raw data");
                }
                if (hint_name_available < 2) {
                    return fail(error, where + " (" + dll_name + ") thunk #" +
                                           std::to_string(thunk_index) + " hint/name RVA " +
                                           hex32(thunk_value) + " has fewer than 2 bytes for hint");
                }
                (void)read_u16(image.bytes, hint_name_offset, &slot.hint);
                if (static_cast<u64>(thunk_value) + 2u > 0xFFFFFFFFull) {
                    return fail(error, where + " (" + dll_name + ") thunk #" +
                                           std::to_string(thunk_index) + " hint/name RVA " +
                                           hex32(thunk_value) + " overflows 32 bits");
                }
                std::string function_name;
                std::string name_why;
                if (!read_ascii(image, thunk_value + 2u, &function_name, &name_why)) {
                    return fail(error, where + " (" + dll_name + ") thunk #" +
                                           std::to_string(thunk_index) + " function name: " +
                                           name_why);
                }
                if (function_name.empty()) {
                    return fail(error, where + " (" + dll_name + ") thunk #" +
                                           std::to_string(thunk_index) +
                                           " has an empty imported function name (hint/name RVA " +
                                           hex32(thunk_value) + ")");
                }
                slot.key.by_ordinal = false;
                slot.key.ordinal = 0;
                slot.key.name = std::move(function_name);
            }
            image.imports.push_back(std::move(slot));
        }
    }
    return true;
}

bool parse_exports(PeImage& image, std::string* error) {
    if (image.export_directory_rva == 0) {
        return true;
    }

    u64 directory_offset = 0;
    if (!map_raw_span(image, image.export_directory_rva, kExportDirectorySize,
                      &directory_offset)) {
        return fail(error, "export directory at RVA " + hex32(image.export_directory_rva) +
                               " is not backed by raw data");
    }

    u32 name_rva = 0;
    u32 ordinal_base = 0;
    u32 number_of_functions = 0;
    u32 number_of_names = 0;
    u32 functions_rva = 0;
    u32 names_rva = 0;
    u32 ordinals_rva = 0;
    (void)read_u32(image.bytes, directory_offset + 12, &name_rva);
    (void)read_u32(image.bytes, directory_offset + 16, &ordinal_base);
    (void)read_u32(image.bytes, directory_offset + 20, &number_of_functions);
    (void)read_u32(image.bytes, directory_offset + 24, &number_of_names);
    (void)read_u32(image.bytes, directory_offset + 28, &functions_rva);
    (void)read_u32(image.bytes, directory_offset + 32, &names_rva);
    (void)read_u32(image.bytes, directory_offset + 36, &ordinals_rva);

    if (name_rva != 0) {
        std::string why;
        if (!read_ascii(image, name_rva, &image.export_module_name, &why)) {
            return fail(error, "export module name: " + why);
        }
    }
    if (number_of_names != 0 && number_of_functions == 0) {
        return fail(error, "export directory has names but no functions");
    }

    u64 functions_offset = 0;
    if (number_of_functions != 0) {
        if (functions_rva == 0) {
            return fail(error, "export address table RVA is 0 with NumberOfFunctions " +
                                   std::to_string(number_of_functions));
        }
        if (!map_raw_span(image, functions_rva, static_cast<u64>(number_of_functions) * 4u,
                          &functions_offset)) {
            return fail(error, "export address table at RVA " + hex32(functions_rva) +
                                   " is not fully backed by raw data");
        }
    }
    u64 names_offset = 0;
    u64 ordinals_offset = 0;
    if (number_of_names != 0) {
        if (names_rva == 0) {
            return fail(error, "export name pointer table RVA is 0 with NumberOfNames " +
                                   std::to_string(number_of_names));
        }
        if (ordinals_rva == 0) {
            return fail(error, "export ordinal table RVA is 0 with NumberOfNames " +
                                   std::to_string(number_of_names));
        }
        if (!map_raw_span(image, names_rva, static_cast<u64>(number_of_names) * 4u,
                          &names_offset)) {
            return fail(error, "export name pointer table at RVA " + hex32(names_rva) +
                                   " is not fully backed by raw data");
        }
        if (!map_raw_span(image, ordinals_rva, static_cast<u64>(number_of_names) * 2u,
                          &ordinals_offset)) {
            return fail(error, "export ordinal table at RVA " + hex32(ordinals_rva) +
                                   " is not fully backed by raw data");
        }
    }

    std::vector<u32> function_rvas(number_of_functions, 0);
    for (u32 i = 0; i < number_of_functions; ++i) {
        (void)read_u32(image.bytes, functions_offset + static_cast<u64>(i) * 4u,
                      &function_rvas[i]);
    }
    std::vector<bool> named(number_of_functions, false);

    auto is_forwarder = [&image](u32 rva) {
        if (image.export_directory_size == 0) {
            return false;
        }
        const u64 start = image.export_directory_rva;
        const u64 end = start + image.export_directory_size;
        return static_cast<u64>(rva) >= start && static_cast<u64>(rva) < end;
    };
    auto validate_export_rva = [&image, &is_forwarder](u32 rva, const std::string& label,
                                                       std::string* reason) {
        if (rva == 0) {
            *reason = label + " has RVA 0";
            return false;
        }
        if (is_forwarder(rva)) {
            *reason = label + " RVA " + hex32(rva) +
                      " lies inside the export directory (forwarder); forwarders are not "
                      "supported in this slice";
            return false;
        }
        if (!is_code_rva(image, rva)) {
            *reason = label + " RVA " + hex32(rva) +
                      " is not in an executable, raw-backed section";
            return false;
        }
        return true;
    };

    for (u32 name_index = 0; name_index < number_of_names; ++name_index) {
        u32 name_pointer = 0;
        (void)read_u32(image.bytes, names_offset + static_cast<u64>(name_index) * 4u,
                      &name_pointer);
        if (name_pointer == 0) {
            return fail(error, "export name #" + std::to_string(name_index) + " has RVA 0");
        }
        std::string export_name;
        std::string why;
        if (!read_ascii(image, name_pointer, &export_name, &why)) {
            return fail(error, "export name #" + std::to_string(name_index) + ": " + why);
        }
        if (export_name.empty()) {
            return fail(error, "export name #" + std::to_string(name_index) + " is empty (RVA " +
                                   hex32(name_pointer) + ")");
        }
        u16 ordinal_index = 0;
        (void)read_u16(image.bytes, ordinals_offset + static_cast<u64>(name_index) * 2u,
                      &ordinal_index);
        if (ordinal_index >= number_of_functions) {
            return fail(error, "export name '" + export_name + "' ordinal index " +
                                   std::to_string(ordinal_index) +
                                   " is out of range (NumberOfFunctions=" +
                                   std::to_string(number_of_functions) + ")");
        }
        const u64 ordinal64 = static_cast<u64>(ordinal_base) + ordinal_index;
        if (ordinal64 > 0xFFFFull) {
            return fail(error, "export name '" + export_name +
                                   "' ordinal exceeds the 16-bit range");
        }
        const u16 ordinal = static_cast<u16>(ordinal64);
        const u32 rva = function_rvas[ordinal_index];
        std::string reason;
        if (!validate_export_rva(rva, "export '" + export_name + "' (ordinal " +
                                          std::to_string(ordinal) + ")",
                                 &reason)) {
            return fail(error, reason);
        }
        named[ordinal_index] = true;
        ExportDesc desc;
        desc.name = std::move(export_name);
        desc.ordinal = ordinal;
        desc.rva = rva;
        desc.forwarder = false;
        image.exports.push_back(std::move(desc));
    }

    for (u32 function_index = 0; function_index < number_of_functions; ++function_index) {
        if (named[function_index]) {
            continue;
        }
        const u32 rva = function_rvas[function_index];
        if (rva == 0) {
            continue;  // unused ordinal slot
        }
        const u64 ordinal64 = static_cast<u64>(ordinal_base) + function_index;
        if (ordinal64 > 0xFFFFull) {
            return fail(error, "export ordinal slot #" + std::to_string(function_index) +
                                   " exceeds the 16-bit range");
        }
        const u16 ordinal = static_cast<u16>(ordinal64);
        std::string reason;
        if (!validate_export_rva(rva, "export ordinal " + std::to_string(ordinal) +
                                          " (unnamed)",
                                 &reason)) {
            return fail(error, reason);
        }
        ExportDesc desc;
        desc.ordinal = ordinal;
        desc.rva = rva;
        desc.forwarder = false;
        image.exports.push_back(std::move(desc));
    }
    return true;
}

}  // namespace

const PeSection* PeImage::section_of_rva(u32 rva) const {
    for (const PeSection& section : sections) {
        if (rva < section.va) {
            continue;
        }
        if (static_cast<u64>(rva) - section.va < virtual_span(section)) {
            return &section;
        }
    }
    return nullptr;
}

bool PeImage::rva_to_file_offset(u32 rva, u32* file_offset) const {
    u64 offset = 0;
    u64 available = 0;
    if (!map_raw_at(*this, rva, &offset, &available)) {
        return false;
    }
    if (offset > 0xFFFFFFFFull) {
        return false;
    }
    *file_offset = static_cast<u32>(offset);
    return true;
}

const ExportDesc* PeImage::find_export_by_name(std::string_view name) const {
    for (const ExportDesc& export_desc : exports) {
        if (!export_desc.name.empty() && export_desc.name == name) {
            return &export_desc;
        }
    }
    return nullptr;
}

const ExportDesc* PeImage::find_export_by_ordinal(u16 ordinal) const {
    for (const ExportDesc& export_desc : exports) {
        if (export_desc.ordinal == ordinal) {
            return &export_desc;
        }
    }
    return nullptr;
}

bool parse_pe_image(const std::vector<u8>& bytes, PeImage& out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    out = PeImage{};
    out.bytes = bytes;
    out.sha256 = sha256_hex(bytes.data(), bytes.size());
    const std::vector<u8>& b = out.bytes;
    const u64 file_size = b.size();

    if (file_size < kDosHeaderSize) {
        return fail(error, "not a PE: file is smaller than the 64-byte DOS header (size " +
                               std::to_string(file_size) + ")");
    }
    if (b[0] != 'M' || b[1] != 'Z') {
        return fail(error, "not a PE: missing MZ signature");
    }
    u32 pe_offset = 0;
    (void)read_u32(b, 0x3C, &pe_offset);
    if (static_cast<u64>(pe_offset) + 24u > file_size) {
        return fail(error, "PE header truncated: e_lfanew " + hex32(pe_offset) +
                               " does not leave 24 bytes for the PE/COFF header (file size " +
                               std::to_string(file_size) + ")");
    }
    if (b[pe_offset] != 'P' || b[pe_offset + 1] != 'E' || b[pe_offset + 2] != 0 ||
        b[pe_offset + 3] != 0) {
        return fail(error, "not a PE: missing PE\\0\\0 signature at " + hex32(pe_offset));
    }

    u16 machine = 0;
    u16 number_of_sections = 0;
    u16 size_of_optional_header = 0;
    u16 characteristics = 0;
    (void)read_u16(b, static_cast<u64>(pe_offset) + 4, &machine);
    (void)read_u16(b, static_cast<u64>(pe_offset) + 6, &number_of_sections);
    (void)read_u16(b, static_cast<u64>(pe_offset) + 20, &size_of_optional_header);
    (void)read_u16(b, static_cast<u64>(pe_offset) + 22, &characteristics);
    out.machine = machine;
    out.is_dll = (characteristics & kFileDll) != 0;
    if (machine != kMachineI386) {
        return fail(error, "unsupported COFF machine " + hex32(machine) +
                               "; this slice only reads x86 (IMAGE_FILE_MACHINE_I386 0x014C)");
    }
    if (number_of_sections == 0) {
        return fail(error, "PE has NumberOfSections 0");
    }
    if (size_of_optional_header < 96) {
        return fail(error, "PE32 optional header is smaller than 96 bytes (SizeOfOptionalHeader " +
                               std::to_string(size_of_optional_header) + ")");
    }

    const u64 optional_offset = static_cast<u64>(pe_offset) + 24u;
    if (optional_offset + size_of_optional_header > file_size) {
        return fail(error, "PE optional header is truncated (offset " + hex32(static_cast<u32>(optional_offset)) +
                               ", size " + std::to_string(size_of_optional_header) + ")");
    }
    u16 magic = 0;
    (void)read_u16(b, optional_offset, &magic);
    out.magic = magic;
    if (magic != kPe32Magic) {
        if (magic == 0x020Bu) {
            return fail(error, "unsupported optional header magic 0x020B (PE32+); this slice "
                               "only reads PE32 (0x010B)");
        }
        return fail(error, "unsupported optional header magic " + hex32(magic) +
                               "; expected PE32 (0x010B)");
    }

    (void)read_u32(b, optional_offset + 16, &out.entry_rva);
    (void)read_u32(b, optional_offset + 28, &out.image_base);
    (void)read_u32(b, optional_offset + 56, &out.size_of_image);
    (void)read_u32(b, optional_offset + 60, &out.size_of_headers);
    (void)read_u32(b, optional_offset + 72, &out.size_of_stack_reserve);
    u16 dll_characteristics = 0;
    (void)read_u16(b, optional_offset + 70, &dll_characteristics);
    out.dynamic_base = (dll_characteristics & kDllDynamicBase) != 0;
    (void)read_u32(b, optional_offset + 92, &out.number_of_rva_and_sizes);
    const u64 maximum_directories =
        (static_cast<u64>(size_of_optional_header) - 96u) / 8u;
    if (static_cast<u64>(out.number_of_rva_and_sizes) > maximum_directories) {
        return fail(error, "NumberOfRvaAndSizes " + std::to_string(out.number_of_rva_and_sizes) +
                               " exceeds the " + std::to_string(maximum_directories) +
                               " data directories that fit in SizeOfOptionalHeader " +
                               std::to_string(size_of_optional_header));
    }

    if (out.size_of_image == 0) {
        return fail(error, "PE SizeOfImage is 0");
    }
    if (out.size_of_headers == 0) {
        return fail(error, "PE SizeOfHeaders is 0");
    }
    if (out.size_of_headers > file_size) {
        return fail(error, "PE SizeOfHeaders " + hex32(out.size_of_headers) +
                               " exceeds file size " + std::to_string(file_size));
    }
    if (out.size_of_headers > out.size_of_image) {
        return fail(error, "PE SizeOfHeaders " + hex32(out.size_of_headers) +
                               " exceeds SizeOfImage " + hex32(out.size_of_image));
    }
    if (static_cast<u64>(out.image_base) + out.size_of_image > (1ull << 32)) {
        return fail(error, "PE image base " + hex32(out.image_base) + " plus SizeOfImage " +
                               hex32(out.size_of_image) + " exceeds the 32-bit guest space");
    }

    const u64 section_table_offset = optional_offset + size_of_optional_header;
    const u64 section_table_size = static_cast<u64>(number_of_sections) * kSectionHeaderSize;
    if (section_table_size > file_size - section_table_offset) {
        return fail(error, "PE section table is truncated: " + std::to_string(number_of_sections) +
                               " section header(s) at offset " +
                               hex32(static_cast<u32>(section_table_offset)) + " exceed file");
    }
    if (section_table_offset + section_table_size > out.size_of_headers) {
        return fail(error, "PE section table extends beyond SizeOfHeaders");
    }

    out.sections.clear();
    out.sections.reserve(number_of_sections);
    for (u32 i = 0; i < number_of_sections; ++i) {
        const u64 offset = section_table_offset + static_cast<u64>(i) * kSectionHeaderSize;
        PeSection section;
        section.name.assign(reinterpret_cast<const char*>(b.data() + offset), 8);
        const std::size_t nul = section.name.find('\0');
        if (nul != std::string::npos) {
            section.name.resize(nul);
        }
        (void)read_u32(b, offset + 8, &section.vsize);
        (void)read_u32(b, offset + 12, &section.va);
        (void)read_u32(b, offset + 16, &section.raw_size);
        (void)read_u32(b, offset + 20, &section.raw_offset);
        (void)read_u32(b, offset + 36, &section.characteristics);
        // The mapped virtual span is VirtualSize (design 01 §3.2); raw padding
        // beyond it is not part of the image (its file range is still checked
        // below). VirtualSize == 0 contributes no virtual span.
        const u64 span = section.vsize;
        if (static_cast<u64>(section.va) + span > out.size_of_image) {
            return fail(error, "section #" + std::to_string(i) + " ('" + section.name +
                                   "') virtual range " + hex32(section.va) + " + " +
                                   hex32(static_cast<u32>(span)) + " exceeds SizeOfImage " +
                                   hex32(out.size_of_image));
        }
        if (section.raw_size != 0 &&
            static_cast<u64>(section.raw_offset) + section.raw_size > file_size) {
            return fail(error, "section #" + std::to_string(i) + " ('" + section.name +
                                   "') raw range " + hex32(section.raw_offset) + " + " +
                                   hex32(section.raw_size) + " exceeds file size " +
                                   std::to_string(file_size));
        }
        out.sections.push_back(std::move(section));
    }

    const u64 usable_directories =
        std::min<u64>({static_cast<u64>(out.number_of_rva_and_sizes), 16u, maximum_directories});
    auto read_directory = [&b, optional_offset](u64 index, u32* rva, u32* size) {
        const u64 offset = optional_offset + 96u + index * 8u;
        (void)read_u32(b, offset, rva);
        (void)read_u32(b, offset + 4, size);
    };
    if (usable_directories > 0) {
        read_directory(0, &out.export_directory_rva, &out.export_directory_size);
    }
    if (usable_directories > 1) {
        read_directory(1, &out.import_directory_rva, &out.import_directory_size);
    }
    if (usable_directories > 2) {
        read_directory(2, &out.resource_rva, &out.resource_size);
    }
    if (usable_directories > 4) {
        read_directory(4, &out.security_offset, &out.security_size);
    }
    if (usable_directories > 5) {
        read_directory(5, &out.base_reloc_rva, &out.base_reloc_size);
    }
    if (usable_directories > 9) {
        read_directory(9, &out.tls_rva, &out.tls_size);
    }
    if (usable_directories > 12) {
        read_directory(12, &out.iat_directory_rva, &out.iat_directory_size);
    }
    out.has_reloc = out.base_reloc_rva != 0;
    out.has_tls_directory = out.tls_rva != 0 || out.tls_size != 0;
    if (out.has_tls_directory) {
        return fail(error, "static TLS directory is present (DataDirectory[9] RVA " +
                               hex32(out.tls_rva) + ", size " + hex32(out.tls_size) +
                               ") but TLS is not supported in this slice");
    }

    if (out.entry_rva != 0 && !is_code_rva(out, out.entry_rva)) {
        return fail(error, "entry RVA " + hex32(out.entry_rva) +
                               " is not in an executable, raw-backed section");
    }

    if (!parse_imports(out, error)) {
        return false;
    }
    if (!parse_exports(out, error)) {
        return false;
    }

    if (out.entry_rva == 0) {
        if (!out.exports.empty()) {
            return fail(error, "module has exports but no entry point (AddressOfEntryPoint is 0)");
        }
        if (!out.is_dll) {
            return fail(error, "executable image has no entry point (AddressOfEntryPoint is 0)");
        }
    }
    return true;
}

bool load_pe_file(const std::string& path, PeImage& out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    out = PeImage{};
    std::ifstream file(native_path_from_utf8(path), std::ios::binary | std::ios::ate);
    if (!file) {
        return fail(error, "cannot open PE file: " + path);
    }
    const std::streamoff end = file.tellg();
    if (end < 0) {
        return fail(error, "cannot determine PE file size: " + path);
    }
    const u64 size = static_cast<u64>(end);
    if (size == 0) {
        return fail(error, "PE file is empty: " + path);
    }
    if (size > 0xFFFFFFFFull) {
        return fail(error, "PE file is larger than 4 GiB: " + path + " (" +
                               std::to_string(size) + " bytes)");
    }
    std::vector<u8> bytes(static_cast<std::size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()))) {
        return fail(error, "failed to read PE file completely: " + path);
    }
    if (!parse_pe_image(bytes, out, error)) {
        out.path = path;
        return false;
    }
    out.path = path;
    return true;
}

}  // namespace age::engine::loader
