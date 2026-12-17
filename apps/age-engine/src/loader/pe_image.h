#pragma once

// Module 01 (loader), slice L0a: PE32 (x86) read-only metadata extraction.
// Design 01 §2.1-§2.4, §3.1 (ModuleManifest/ExportDesc/ImportKey/ImportBinding
// data types), §8.4 L0; plan §1.3, §2.2, §3 B0/B1, §6.2.
//
// This slice reads and validates PE metadata only. It does not map the image
// into the arena, build a full ModuleManifest, register roots, resolve imports
// against a shim catalog, plan/materialize IAT slots, apply relocations, decode
// code, or start a process.

#include <string>
#include <string_view>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::loader {

// A PE section image (design 01 §2.2). The mapped virtual span is `vsize`
// (design 01 §3.2): raw bytes are visible only up to `min(raw_size, vsize)`,
// raw padding beyond `vsize` is not addressable as image content, and a zero
// `vsize` contributes no virtual span. A zero `raw_size` is a normal BSS-style
// section (virtual span without file bytes).
struct PeSection {
    std::string name;
    u32 va = 0;                 // VirtualAddress (RVA)
    u32 vsize = 0;              // VirtualSize
    u32 raw_offset = 0;         // PointerToRawData (file offset)
    u32 raw_size = 0;           // SizeOfRawData
    u32 characteristics = 0;    // IMAGE_SCN_*

    [[nodiscard]] bool executable() const {
        return (characteristics & 0x20000000u) != 0;  // IMAGE_SCN_MEM_EXECUTE
    }
};

// Import key (design 01 §3.1): exactly one of name / ordinal is set.
struct ImportKey {
    std::string name;
    u16 ordinal = 0;
    bool by_ordinal = false;
};

// One static import slot from the import descriptor walk (design 01 §2.3).
// This is not ImportBinding: there is no target kind, shim symbol, guest_fn32,
// ABI id, or IatSlotPlan here. The binding/materialization decision belongs to
// later slices (10 catalog, 03 analysis, 02/12).
//
// Duplicate DLL names across import descriptors are rejected (ASCII
// case-insensitive match); this slice chooses the design's explicit-error
// option rather than merging descriptors.
struct ImportSlot {
    u32 slot_rva = 0;             // FirstThunk + 4 * thunk_index
    u32 slot_ea = 0;              // image_base + slot_rva (guest address)
    u32 descriptor_index = 0;     // import descriptor ordinal (0-based)
    u32 slot_index = 0;           // thunk index within the descriptor
    std::string dll_name;         // IMAGE_IMPORT_DESCRIPTOR.Name (as stored)
    ImportKey key;                // by name or by ordinal
    u16 hint = 0;                 // diagnosis only; 0 for by-ordinal imports
    u32 original_thunk_value = 0; // OriginalFirstThunk/FirstThunk entry value
    u32 original_first_thunk = 0; // descriptor +0x00 raw value (may be 0)
    u32 first_thunk = 0;          // descriptor +0x10 raw value
    u32 time_date_stamp = 0;      // descriptor +0x04, recorded only
    u32 forwarder_chain = 0;      // descriptor +0x08, recorded only
    bool name_array_from_first_thunk = false;  // OriginalFirstThunk == 0
};

// Export descriptor (design 01 §3.1). One entry per PE export name, plus one
// entry with an empty name for a function-array ordinal that has no name.
// `forwarder` is recorded, but this version rejects forwarders on parse.
//
// This slice additionally requires every non-forwarder export RVA to lie in an
// executable, raw-backed section (AGE and AGERC satisfy this). Data exports and
// non-code exports are not supported by this slice; design 01 §2.2 only states
// the executable-section rule explicitly for the entry point.
struct ExportDesc {
    std::string name;
    u16 ordinal = 0;
    u32 rva = 0;
    bool forwarder = false;
};

// Parsed PE image (design 01 §2.2-§2.4, §3.1). Fields are the read-only
// metadata facts used later by manifest/mapping/analysis slices.
struct PeImage {
    std::string path;
    std::vector<u8> bytes;
    std::string sha256;  // lowercase hex of `bytes`

    u16 machine = 0;         // COFF Machine (must be 0x014C for this slice)
    u16 magic = 0;           // Optional header Magic (must be 0x010B for PE32)
    u32 image_base = 0;
    u32 entry_rva = 0;
    u32 size_of_image = 0;
    u32 size_of_headers = 0;
    u32 size_of_stack_reserve = 0;
    u32 number_of_rva_and_sizes = 0;

    bool is_dll = false;        // Characteristics & IMAGE_FILE_DLL
    bool has_reloc = false;     // DataDirectory[5] (BaseReloc) present; never applied
    bool dynamic_base = false;  // DllCharacteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE
    bool has_tls_directory = false;  // DataDirectory[9]; TLS is rejected in this slice

    // DataDirectory records (design 01 §2.2). Only Export/Import/Resource and
    // the recorded facts below are interpreted; Security is a file offset.
    u32 export_directory_rva = 0;
    u32 export_directory_size = 0;
    u32 import_directory_rva = 0;
    u32 import_directory_size = 0;
    u32 resource_rva = 0;
    u32 resource_size = 0;
    u32 security_offset = 0;  // DataDirectory[4] is a file offset, not an RVA
    u32 security_size = 0;
    u32 base_reloc_rva = 0;
    u32 base_reloc_size = 0;
    u32 tls_rva = 0;
    u32 tls_size = 0;
    u32 iat_directory_rva = 0;  // recorded only; never the import slot source
    u32 iat_directory_size = 0;
    std::string export_module_name;

    std::vector<PeSection> sections;
    std::vector<ImportSlot> imports;
    std::vector<ExportDesc> exports;

    // Read-only RVA queries (for later mapping/decoding slices).
    [[nodiscard]] const PeSection* section_of_rva(u32 rva) const;
    [[nodiscard]] bool rva_to_file_offset(u32 rva, u32* file_offset) const;

    // Name comparisons are case-sensitive (GetProcAddress semantics).
    // With duplicate names/ordinals the first PE table entry wins.
    [[nodiscard]] const ExportDesc* find_export_by_name(std::string_view name) const;
    [[nodiscard]] const ExportDesc* find_export_by_ordinal(u16 ordinal) const;
};

// Parse a PE32 (x86) image already read into memory. `sha256` and the metadata
// facts are filled in; bad input returns false with a reason in `*error`.
// On failure `out` is partially populated for diagnostics only and must not be
// used as a valid image. Null `error` is allowed.
bool parse_pe_image(const std::vector<u8>& bytes, PeImage& out, std::string* error);

// Read a file and parse it. `path` is a UTF-8 encoded path on every platform;
// Windows converts it to the native wide path before opening, while POSIX
// passes the UTF-8 bytes through. Empty files, files larger than 32-bit address
// space, and unreadable files fail with a reason.
bool load_pe_file(const std::string& path, PeImage& out, std::string* error);

}  // namespace age::engine::loader
