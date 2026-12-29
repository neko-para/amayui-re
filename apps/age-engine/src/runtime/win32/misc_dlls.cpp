// age-engine Win32 semantic layer: VERSION, OLEAUT32, SHLWAPI, SHELL32,
// IMM32 and imagehlp (the first batch of small modules with no UI/GPU
// dependency).
//
// Semantics follow the established emulator-lift behaviour for these imports
// (apps/emulator-lift/src/win32-shim/{kernel32_version,quartz_video,shlwapi,
// shell32,imagehlp}.cpp), re-expressed against the age-engine runtime:
//
//   * VERSION.dll: GetFileVersionInfoSizeA / GetFileVersionInfoA read the PE
//     RT_VERSION resource (type 16) of the guest path through the process Vfs
//     (overlay first, then the read-only install root) and expose the raw
//     VS_VERSIONINFO block.  VerQueryValueA answers "\" with the embedded
//     VS_FIXEDFILEINFO (52 bytes) and \StringFileInfo\<langcp>\<Field> with a
//     single-byte conversion of the UTF-16 value stored in the fixed guest
//     scratch page at 0x7FFF0000.  Missing file -> 2, missing/corrupt resource
//     -> 1813, short buffer -> 122, invalid pointer -> 87.
//   * OLEAUT32.dll: SysStringLen reads the 4-byte byte length in front of the
//     BSTR and divides by two; VariantInit/VariantClear zero the 16-byte
//     x86 VARIANTARG and return S_OK.  Complex VARIANT payloads are not freed
//     (the same deliberate simplification as emulator-lift).
//   * SHLWAPI.dll: PathRemoveFileSpecA is a pure guest-memory edit; roots
//     (drive, UNC share, leading separator) are preserved; TRUE only when a
//     file spec / trailing separator was actually removed.
//   * SHELL32.dll: SHGetSpecialFolderPathA serves the three emulator-lift
//     guest paths (CSIDL 0x1A AppData, 0x1C LocalAppData, 0x05 Personal) and
//     needs the Vfs appdata overlay (no host AppData fallback); fCreate makes
//     the overlay mapping directory (Roaming/Local/Documents).
//   * IMM32.dll: ImmAssociateContext(hIMC == 0) detaches and returns NULL (no
//     IME).  hIMC != 0 is deliberately a loud trap, not a fake success.
//   * imagehlp.dll: MakeSureDirectoryPathExists creates each separator-
//     terminated prefix in the Vfs overlay; already-present directories count
//     as success.
//
// Everything here is portable C++20 without windows.h.  Guest memory is only
// touched through MemoryArena's checked rd*/wr* helpers (no lock is held across
// host I/O, and no full-address-space scan is performed); host files are only
// reached through the process Vfs.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "kernel32_cp932.h"
#include "win32_shims.hpp"

namespace age::runtime::win32 {
namespace {

constexpr std::uint32_t kErrorFileNotFound = 2u;
constexpr std::uint32_t kErrorPathNotFound = 3u;
constexpr std::uint32_t kErrorAccessDenied = 5u;
constexpr std::uint32_t kErrorNotEnoughMemory = 8u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorInsufficientBuffer = 122u;
constexpr std::uint32_t kErrorResourceTypeNotFound = 1813u;
constexpr std::size_t kMaxGuestStringBytes = 4096u;

char ascii_lower(char ch) {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

bool ascii_iequals(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        if (ascii_lower(lhs[i]) != ascii_lower(rhs[i])) {
            return false;
        }
    }
    return true;
}

bool read_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                     std::string* out) {
    out->clear();
    if (address == 0u || thread.process == nullptr) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t limit =
        room < kMaxGuestStringBytes ? static_cast<std::size_t>(room)
                                    : kMaxGuestStringBytes;
    for (std::size_t offset = 0; offset < limit; ++offset) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(offset));
        if (!value.has_value()) {
            return false;
        }
        if (*value == 0u) {
            return true;
        }
        out->push_back(static_cast<char>(*value));
    }
    return false;
}

bool write_guest_bytes(ThreadCtx& thread, std::uint32_t address,
                       const void* data, std::size_t size) {
    if (thread.process == nullptr) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t index = 0; index < size; ++index) {
        if (!memory.wr8(address + static_cast<std::uint32_t>(index),
                        bytes[index])) {
            return false;
        }
    }
    return true;
}

bool write_guest_c_string(ThreadCtx& thread, std::uint32_t address,
                          std::string_view text) {
    if (thread.process == nullptr) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + text.size() + 1u >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (!memory.wr8(address + static_cast<std::uint32_t>(index),
                        static_cast<std::uint8_t>(text[index]))) {
            return false;
        }
    }
    return memory.wr8(address + static_cast<std::uint32_t>(text.size()), 0u);
}

bool read_guest_bytes(ThreadCtx& thread, std::uint32_t address,
                      std::size_t size, std::vector<std::uint8_t>* out) {
    out->assign(size, 0u);
    if (thread.process == nullptr) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0; index < size; ++index) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(index));
        if (!value.has_value()) {
            return false;
        }
        (*out)[index] = *value;
    }
    return true;
}

// ---- guest path -> Vfs relative path -------------------------------------
//
// The age-engine Vfs only accepts paths relative to its install/appdata
// roots.  The guest sees Windows-shaped paths, so the shim strips the drive
// prefix and leading separators; the three emulator-lift AppData/Documents
// roots map onto the fixed overlay scaffold (Roaming / Local / Documents).

std::string to_forward_slashes(std::string_view text) {
    std::string result(text);
    for (char& ch : result) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    return result;
}

bool has_drive_prefix(std::string_view path) {
    return path.size() >= 2u && path[1] == ':' &&
           ((path[0] >= 'A' && path[0] <= 'Z') ||
            (path[0] >= 'a' && path[0] <= 'z'));
}

struct SpecialRoot {
    std::string_view guest;
    std::string_view sub;
    std::string_view canon;
};

constexpr SpecialRoot kSpecialRoots[] = {
    {"C:/Users/Amayui/AppData/Roaming", "Roaming",
     "users/amayui/appdata/roaming"},
    {"C:/Users/Amayui/AppData/Local", "Local",
     "users/amayui/appdata/local"},
    {"C:/Users/Amayui/Documents", "Documents",
     "users/amayui/documents"},
};

bool path_starts_with_directory(std::string_view path,
                                std::string_view prefix) {
    if (path.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (ascii_lower(path[i]) != ascii_lower(prefix[i])) {
            return false;
        }
    }
    return path.size() == prefix.size() || path[prefix.size()] == '/';
}

const SpecialRoot* find_special_root(std::string_view slashed_path) {
    for (const SpecialRoot& root : kSpecialRoots) {
        if (path_starts_with_directory(slashed_path, root.guest)) {
            return &root;
        }
    }
    return nullptr;
}

std::string canonical_case_fold(std::string_view slashed_path) {
    std::string result(slashed_path);
    if (has_drive_prefix(result)) {
        result.erase(0, 2);
    }
    std::size_t begin = 0;
    while (begin < result.size() && result[begin] == '/') {
        ++begin;
    }
    std::size_t end = result.size();
    while (end > begin && result[end - 1] == '/') {
        --end;
    }
    result = result.substr(begin, end - begin);
    for (char& ch : result) {
        ch = ascii_lower(ch);
    }
    return result;
}

bool is_same_or_ancestor(std::string_view ancestor,
                         std::string_view descendant) {
    if (ancestor.size() > descendant.size()) {
        return false;
    }
    for (std::size_t i = 0; i < ancestor.size(); ++i) {
        if (ancestor[i] != descendant[i]) {
            return false;
        }
    }
    return ancestor.size() == descendant.size() ||
           descendant[ancestor.size()] == '/';
}

bool guest_path_to_vfs_relative(std::string_view raw_path,
                                std::string* relative) {
    const std::string slashed = to_forward_slashes(raw_path);
    if (const SpecialRoot* root = find_special_root(slashed)) {
        *relative = std::string(root->sub);
        relative->append(slashed, root->guest.size(), std::string::npos);
        return true;
    }
    std::string result = slashed;
    if (has_drive_prefix(result)) {
        result.erase(0, 2);
    }
    std::size_t begin = 0;
    while (begin < result.size() && result[begin] == '/') {
        ++begin;
    }
    std::size_t end = result.size();
    while (end > begin && result[end - 1] == '/') {
        --end;
    }
    result = result.substr(begin, end - begin);
    if (result.empty()) {
        return false;
    }
    *relative = std::move(result);
    return true;
}

bool ensure_overlay_directory(ThreadCtx& thread,
                              std::string_view relative) {
    if (thread.process == nullptr) {
        return false;
    }
    auto& vfs = thread.process->vfs();
    const std::filesystem::path path = kernel32::fs_path_from_utf8(relative);
    if (vfs.is_directory(path)) {
        return true;
    }
    if (!vfs.overlay_enabled()) {
        return false;
    }
    return vfs.create_directories(path);
}

// ---- PE resource (RT_VERSION) reader --------------------------------------

bool load_u16(const std::uint8_t* data, std::size_t size, std::size_t offset,
              std::uint16_t* out) {
    if (offset > size || size - offset < 2u) {
        return false;
    }
    *out = static_cast<std::uint16_t>(
        static_cast<unsigned>(data[offset]) |
        (static_cast<unsigned>(data[offset + 1u]) << 8));
    return true;
}

bool load_u32(const std::uint8_t* data, std::size_t size, std::size_t offset,
              std::uint32_t* out) {
    if (offset > size || size - offset < 4u) {
        return false;
    }
    *out = static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1u]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2u]) << 16) |
           (static_cast<std::uint32_t>(data[offset + 3u]) << 24);
    return true;
}

bool string_u16(const std::string& bytes, std::size_t offset,
                std::uint16_t* out) {
    return load_u16(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                    bytes.size(), offset, out);
}

bool string_u32(const std::string& bytes, std::size_t offset,
                std::uint32_t* out) {
    return load_u32(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                    bytes.size(), offset, out);
}

struct PeSectionSpan {
    std::uint32_t rva = 0;
    std::uint32_t raw_size = 0;
    std::uint32_t raw_offset = 0;
};

bool rva_to_file_offset(std::uint32_t rva,
                        const std::vector<PeSectionSpan>& sections,
                        std::size_t file_size, std::size_t* out) {
    for (const PeSectionSpan& section : sections) {
        if (rva < section.rva) {
            continue;
        }
        const std::uint64_t delta =
            static_cast<std::uint64_t>(rva) - section.rva;
        if (delta >= section.raw_size) {
            continue;
        }
        const std::uint64_t offset =
            static_cast<std::uint64_t>(section.raw_offset) + delta;
        if (offset >= file_size) {
            return false;
        }
        *out = static_cast<std::size_t>(offset);
        return true;
    }
    return false;
}

bool resource_entries(const std::string& bytes, std::size_t dir_offset,
                      std::uint16_t* named, std::uint16_t* ids) {
    if (!string_u16(bytes, dir_offset + 12u, named) ||
        !string_u16(bytes, dir_offset + 14u, ids)) {
        return false;
    }
    const std::uint64_t entries_offset =
        static_cast<std::uint64_t>(dir_offset) + 16u;
    const std::uint64_t total =
        static_cast<std::uint64_t>(*named) + static_cast<std::uint64_t>(*ids);
    return entries_offset + total * 8u <= bytes.size();
}

bool resource_find_id(const std::string& bytes, std::size_t dir_offset,
                      std::uint32_t wanted_id, std::uint32_t* link,
                      bool* is_dir) {
    std::uint16_t named = 0;
    std::uint16_t ids = 0;
    if (!resource_entries(bytes, dir_offset, &named, &ids)) {
        return false;
    }
    for (std::uint32_t index = 0; index < ids; ++index) {
        const std::size_t entry =
            dir_offset + 16u +
            (static_cast<std::size_t>(named) +
             static_cast<std::size_t>(index)) *
                8u;
        std::uint32_t id = 0;
        std::uint32_t field = 0;
        if (!string_u32(bytes, entry, &id) ||
            !string_u32(bytes, entry + 4u, &field)) {
            return false;
        }
        if (id == wanted_id) {
            *link = field;
            *is_dir = (field & 0x80000000u) != 0u;
            return true;
        }
    }
    return false;
}

bool resource_first_entry(const std::string& bytes, std::size_t dir_offset,
                          std::uint32_t* link, bool* is_dir) {
    std::uint16_t named = 0;
    std::uint16_t ids = 0;
    if (!resource_entries(bytes, dir_offset, &named, &ids)) {
        return false;
    }
    if (named == 0 && ids == 0) {
        return false;
    }
    std::uint32_t field = 0;
    if (!string_u32(bytes, dir_offset + 16u + 4u, &field)) {
        return false;
    }
    *link = field;
    *is_dir = (field & 0x80000000u) != 0u;
    return true;
}

bool extract_version_resource(const std::string& bytes,
                              std::vector<std::uint8_t>* out) {
    out->clear();
    std::uint16_t mz = 0;
    if (!string_u16(bytes, 0, &mz) || mz != 0x5A4Du) {
        return false;
    }
    std::uint32_t pe_offset = 0;
    if (!string_u32(bytes, 0x3Cu, &pe_offset)) {
        return false;
    }
    std::uint32_t signature = 0;
    if (!string_u32(bytes, pe_offset, &signature) ||
        signature != 0x00004550u) {
        return false;
    }
    const std::size_t coff = static_cast<std::size_t>(pe_offset) + 4u;
    std::uint16_t machine = 0;
    std::uint16_t section_count = 0;
    std::uint16_t optional_size = 0;
    if (!string_u16(bytes, coff, &machine) || machine != 0x014Cu) {
        return false;
    }
    if (!string_u16(bytes, coff + 2u, &section_count) ||
        section_count == 0u) {
        return false;
    }
    if (!string_u16(bytes, coff + 16u, &optional_size)) {
        return false;
    }
    const std::size_t optional = static_cast<std::size_t>(pe_offset) + 24u;
    if (optional_size < 120u || optional > bytes.size() ||
        bytes.size() - optional < optional_size) {
        return false;
    }
    std::uint16_t magic = 0;
    if (!string_u16(bytes, optional, &magic) || magic != 0x010Bu) {
        return false;
    }
    std::uint32_t rva_count = 0;
    if (!string_u32(bytes, optional + 92u, &rva_count) || rva_count <= 2u) {
        return false;
    }
    std::uint32_t resource_rva = 0;
    std::uint32_t resource_size = 0;
    if (!string_u32(bytes, optional + 96u + 16u, &resource_rva) ||
        !string_u32(bytes, optional + 96u + 20u, &resource_size) ||
        resource_rva == 0u || resource_size == 0u) {
        return false;
    }
    const std::size_t section_table =
        optional + static_cast<std::size_t>(optional_size);
    const std::uint64_t section_table_end =
        static_cast<std::uint64_t>(section_table) +
        static_cast<std::uint64_t>(section_count) * 40u;
    if (section_table_end > bytes.size()) {
        return false;
    }
    std::vector<PeSectionSpan> sections;
    sections.reserve(section_count);
    for (std::uint32_t index = 0; index < section_count; ++index) {
        const std::size_t header =
            section_table + static_cast<std::size_t>(index) * 40u;
        PeSectionSpan section;
        if (!string_u32(bytes, header + 12u, &section.rva) ||
            !string_u32(bytes, header + 16u, &section.raw_size) ||
            !string_u32(bytes, header + 20u, &section.raw_offset)) {
            return false;
        }
        sections.push_back(section);
    }
    std::size_t resource_offset = 0;
    if (!rva_to_file_offset(resource_rva, sections, bytes.size(),
                            &resource_offset)) {
        return false;
    }
    std::uint32_t link = 0;
    bool is_dir = false;
    if (!resource_find_id(bytes, resource_offset, 16u, &link, &is_dir) ||
        !is_dir) {
        return false;
    }
    const std::size_t type_dir =
        resource_offset + static_cast<std::size_t>(link & 0x7FFFFFFFu);
    if (!resource_first_entry(bytes, type_dir, &link, &is_dir) || !is_dir) {
        return false;
    }
    const std::size_t name_dir =
        resource_offset + static_cast<std::size_t>(link & 0x7FFFFFFFu);
    if (!resource_first_entry(bytes, name_dir, &link, &is_dir) || is_dir) {
        return false;
    }
    const std::size_t data_entry =
        resource_offset + static_cast<std::size_t>(link);
    std::uint32_t data_rva = 0;
    std::uint32_t data_size = 0;
    if (!string_u32(bytes, data_entry, &data_rva) ||
        !string_u32(bytes, data_entry + 4u, &data_size) ||
        data_size == 0u) {
        return false;
    }
    std::size_t data_offset = 0;
    if (!rva_to_file_offset(data_rva, sections, bytes.size(),
                            &data_offset)) {
        return false;
    }
    if (static_cast<std::uint64_t>(data_offset) + data_size >
        bytes.size()) {
        return false;
    }
    out->resize(data_size);
    std::memcpy(out->data(), bytes.data() + data_offset, data_size);
    return true;
}

// ---- VS_VERSIONINFO node parsing ------------------------------------------

constexpr std::size_t align4(std::size_t value) {
    return (value + 3u) & ~std::size_t{3u};
}

struct VerNode {
    std::size_t offset = 0;
    std::uint16_t length = 0;
    std::uint16_t value_length = 0;
    std::uint16_t type = 0;
    std::string key;
    std::size_t value_offset = 0;
    std::size_t value_bytes = 0;
    std::size_t child_offset = 0;
};

bool read_ver_node(const std::vector<std::uint8_t>& block,
                   std::size_t offset, std::size_t limit, VerNode* node) {
    if (offset > limit || limit > block.size() || limit - offset < 6u) {
        return false;
    }
    std::uint16_t length = 0;
    std::uint16_t value_length = 0;
    std::uint16_t type = 0;
    if (!load_u16(block.data(), block.size(), offset, &length) ||
        !load_u16(block.data(), block.size(), offset + 2u, &value_length) ||
        !load_u16(block.data(), block.size(), offset + 4u, &type)) {
        return false;
    }
    if (length < 6u ||
        static_cast<std::uint64_t>(offset) + length > limit) {
        return false;
    }
    const std::size_t end = offset + length;
    std::size_t key_offset = offset + 6u;
    std::string key;
    while (key_offset + 1u < end) {
        std::uint16_t code = 0;
        if (!load_u16(block.data(), block.size(), key_offset, &code)) {
            return false;
        }
        key_offset += 2u;
        if (code == 0u) {
            break;
        }
        if (code > 0x7Eu) {
            return false;
        }
        key.push_back(static_cast<char>(code));
    }
    node->offset = offset;
    node->length = length;
    node->value_length = value_length;
    node->type = type;
    node->key = std::move(key);
    node->value_offset = align4(key_offset);
    if (node->value_offset > end) {
        return false;
    }
    node->value_bytes =
        node->type == 1u
            ? static_cast<std::size_t>(value_length) * 2u
            : static_cast<std::size_t>(value_length);
    if (node->value_offset + node->value_bytes > end) {
        node->value_bytes = end - node->value_offset;
    }
    node->child_offset = align4(node->value_offset + node->value_bytes);
    return true;
}

bool find_ver_child(const std::vector<std::uint8_t>& block,
                    const VerNode& parent, std::string_view key,
                    VerNode* out) {
    std::size_t offset = parent.child_offset;
    const std::size_t end = parent.offset + parent.length;
    while (offset + 6u <= end && offset + 6u <= block.size()) {
        VerNode child;
        if (!read_ver_node(block, offset, end, &child)) {
            return false;
        }
        if (child.length == 0u) {
            break;
        }
        if (ascii_iequals(child.key, key)) {
            *out = std::move(child);
            return true;
        }
        const std::size_t next = align4(offset + child.length);
        if (next <= offset) {
            return false;
        }
        offset = next;
    }
    return false;
}

bool find_version_string(const std::vector<std::uint8_t>& block,
                         std::string_view sub_block, VerNode* field) {
    std::vector<std::string> parts;
    std::string current;
    for (char ch : sub_block) {
        if (ch == '\\') {
            if (!current.empty()) {
                parts.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        parts.push_back(std::move(current));
    }
    if (parts.size() != 3u ||
        !ascii_iequals(parts[0], "StringFileInfo")) {
        return false;
    }
    VerNode root;
    if (!read_ver_node(block, 0, block.size(), &root)) {
        return false;
    }
    VerNode string_file_info;
    if (!find_ver_child(block, root, "StringFileInfo", &string_file_info)) {
        return false;
    }
    VerNode table;
    if (!find_ver_child(block, string_file_info, parts[1], &table)) {
        return false;
    }
    return find_ver_child(block, table, parts[2], field);
}

constexpr std::uint32_t kAnsiScratchEa = 0x7FFF0000u;
constexpr std::uint32_t kAnsiScratchSize = 0x1000u;

bool ensure_ansi_scratch(ThreadCtx& thread) {
    if (thread.process == nullptr) {
        return false;
    }
    auto& memory = thread.process->memory();
    if (memory.rd8(kAnsiScratchEa).has_value()) {
        return true;
    }
    if (memory.virtual_alloc(kAnsiScratchEa, kAnsiScratchSize,
                             MemoryArena::AllocMode::ReserveCommit,
                             MemoryProtection::ReadWrite) == kAnsiScratchEa) {
        return true;
    }
    return memory.virtual_alloc(kAnsiScratchEa, kAnsiScratchSize,
                                MemoryArena::AllocMode::Commit,
                                MemoryProtection::ReadWrite) ==
           kAnsiScratchEa;
}

bool load_version_block(ThreadCtx& thread, const std::string& guest_path,
                        std::vector<std::uint8_t>* out) {
    out->clear();
    std::string relative;
    if (!guest_path_to_vfs_relative(kernel32::cp932_text_to_utf8(guest_path),
                                    &relative)) {
        thread.last_error = kErrorFileNotFound;
        return false;
    }
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return false;
    }
    const auto bytes = thread.process->vfs().read_file(
        kernel32::fs_path_from_utf8(relative));
    if (!bytes.has_value()) {
        thread.last_error = kErrorFileNotFound;
        return false;
    }
    if (!extract_version_resource(*bytes, out)) {
        thread.last_error = kErrorResourceTypeNotFound;
        return false;
    }
    return true;
}

}  // namespace

namespace version {

std::uint32_t GetFileVersionInfoSizeA(ThreadCtx& thread,
                                      std::uint32_t arg0,
                                      std::uint32_t arg1) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string path;
    if (!read_guest_ansi(thread, arg0, &path) || path.empty()) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::vector<std::uint8_t> block;
    if (!load_version_block(thread, path, &block)) {
        return 0u;
    }
    if (arg1 != 0u &&
        !thread.process->memory().wr32(arg1, 0u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return static_cast<std::uint32_t>(block.size());
}

std::uint32_t GetFileVersionInfoA(ThreadCtx& thread, std::uint32_t arg0,
                                  std::uint32_t arg1, std::uint32_t arg2,
                                  std::uint32_t arg3) {
    (void)arg1;  // dwHandle is reserved / ignored
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string path;
    if (!read_guest_ansi(thread, arg0, &path) || path.empty()) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::vector<std::uint8_t> block;
    if (!load_version_block(thread, path, &block)) {
        return 0u;
    }
    if (arg3 == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (static_cast<std::uint64_t>(arg2) < block.size()) {
        thread.last_error = kErrorInsufficientBuffer;
        return 0u;
    }
    if (!write_guest_bytes(thread, arg3, block.data(), block.size())) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t VerQueryValueA(ThreadCtx& thread, std::uint32_t arg0,
                             std::uint32_t arg1, std::uint32_t arg2,
                             std::uint32_t arg3) {
    if (thread.process == nullptr || arg0 == 0u || arg1 == 0u ||
        arg2 == 0u || arg3 == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& memory = thread.process->memory();
    // On failure *lplpBuffer is NULL and *puLen is 0 (documented contract).
    if (!memory.wr32(arg2, 0u) || !memory.wr32(arg3, 0u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string sub_block;
    if (!read_guest_ansi(thread, arg1, &sub_block)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const auto length_value = memory.rd16(arg0);
    if (!length_value.has_value() || *length_value < 6u) {
        thread.last_error = kErrorResourceTypeNotFound;
        return 0u;
    }
    std::vector<std::uint8_t> block;
    if (!read_guest_bytes(thread, arg0, *length_value, &block)) {
        thread.last_error = kErrorResourceTypeNotFound;
        return 0u;
    }
    if (sub_block == "\\") {
        VerNode root;
        std::uint32_t signature = 0;
        if (!read_ver_node(block, 0, block.size(), &root) ||
            root.value_bytes < 52u ||
            !load_u32(block.data(), block.size(), root.value_offset,
                      &signature) ||
            signature != 0xFEEF04BDu ||
            static_cast<std::uint64_t>(arg0) + root.value_offset >
                0xFFFFFFFFull) {
            thread.last_error = kErrorResourceTypeNotFound;
            return 0u;
        }
        if (!memory.wr32(
                arg2,
                arg0 + static_cast<std::uint32_t>(root.value_offset)) ||
            !memory.wr32(arg3, 52u)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        return 1u;
    }
    VerNode field;
    if (!find_version_string(block, sub_block, &field)) {
        thread.last_error = kErrorResourceTypeNotFound;
        return 0u;
    }
    std::string converted;
    const std::size_t unit_count = field.value_bytes / 2u;
    converted.reserve(unit_count);
    for (std::size_t index = 0; index < unit_count; ++index) {
        std::uint16_t code = 0;
        if (!load_u16(block.data(), block.size(),
                      field.value_offset + index * 2u, &code)) {
            thread.last_error = kErrorResourceTypeNotFound;
            return 0u;
        }
        if (code == 0u) {
            break;
        }
        converted.push_back(code < 0x80u ? static_cast<char>(code) : '?');
    }
    if (converted.size() + 1u > kAnsiScratchSize) {
        thread.last_error = kErrorInsufficientBuffer;
        return 0u;
    }
    if (!ensure_ansi_scratch(thread)) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    if (!write_guest_c_string(thread, kAnsiScratchEa, converted)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!memory.wr32(arg2, kAnsiScratchEa) ||
        !memory.wr32(arg3,
                     static_cast<std::uint32_t>(converted.size() + 1u))) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

}  // namespace version

namespace oleaut32 {

std::uint32_t ordinal_0007(ThreadCtx& thread, std::uint32_t arg0) {
    // BSTR points just past a 4-byte byte-count header; SysStringLen returns
    // the number of UTF-16 code units.  NULL / unreadable -> 0.
    if (arg0 < 4u || thread.process == nullptr) {
        return 0u;
    }
    const auto length = thread.process->memory().rd32(arg0 - 4u);
    if (!length.has_value()) {
        return 0u;
    }
    return *length / 2u;
}

std::uint32_t ordinal_0008(ThreadCtx& thread, std::uint32_t arg0) {
    if (arg0 != 0u && thread.process != nullptr) {
        auto& memory = thread.process->memory();
        for (std::uint32_t offset = 0u; offset < 16u; ++offset) {
            (void)memory.wr8(arg0 + offset, 0u);
        }
    }
    return 0u;
}

std::uint32_t ordinal_0009(ThreadCtx& thread, std::uint32_t arg0) {
    // Simple clear only: complex VARIANT payloads are not released (same
    // deliberate limitation as emulator-lift's VariantClear).
    if (arg0 != 0u && thread.process != nullptr) {
        auto& memory = thread.process->memory();
        for (std::uint32_t offset = 0u; offset < 16u; ++offset) {
            (void)memory.wr8(arg0 + offset, 0u);
        }
    }
    return 0u;
}

std::uint32_t LoadTypeLib(ThreadCtx& thread, std::uint32_t szFile,
                          std::uint32_t pptlib) {
    constexpr std::uint32_t kEPointer = 0x80004003u;
    constexpr std::uint32_t kEInvalidArg = 0x80070057u;
    constexpr std::uint32_t kTypeELibNotRegistered = 0x8002801Du;
    if (pptlib == 0u) {
        return kEPointer;
    }
    if (thread.process == nullptr ||
        !thread.process->memory().wr32(pptlib, 0u)) {
        return kEInvalidArg;
    }
    if (szFile == 0u) {
        return kEInvalidArg;
    }
    return kTypeELibNotRegistered;
}

std::uint32_t LoadRegTypeLib(ThreadCtx& thread, std::uint32_t rguid,
                             std::uint32_t wVerMajor,
                             std::uint32_t wVerMinor, std::uint32_t lcid,
                             std::uint32_t pptlib) {
    (void)wVerMajor;
    (void)wVerMinor;
    (void)lcid;
    constexpr std::uint32_t kEPointer = 0x80004003u;
    constexpr std::uint32_t kEInvalidArg = 0x80070057u;
    constexpr std::uint32_t kTypeELibNotRegistered = 0x8002801Du;
    if (pptlib == 0u) {
        return kEPointer;
    }
    if (thread.process == nullptr ||
        !thread.process->memory().wr32(pptlib, 0u)) {
        return kEInvalidArg;
    }
    if (rguid == 0u) {
        return kEInvalidArg;
    }
    return kTypeELibNotRegistered;
}

}  // namespace oleaut32

namespace shlwapi {

namespace {

bool is_path_separator(char ch) {
    return ch == '\\' || ch == '/';
}

// Length of the path root, including the root's own trailing separator:
//   "C:" -> 2, "C:\" -> 3, "\" -> 1, "\\server\share" -> whole string,
//   "\\server\share\" -> whole string, relative path -> 0.
std::size_t path_root_length(const std::string& text) {
    const std::size_t size = text.size();
    if (size >= 2u && is_path_separator(text[0]) &&
        is_path_separator(text[1])) {
        std::size_t index = 2;
        while (index < size && !is_path_separator(text[index])) {
            ++index;
        }
        if (index == size) {
            return size;
        }
        ++index;
        while (index < size && !is_path_separator(text[index])) {
            ++index;
        }
        if (index < size && is_path_separator(text[index])) {
            ++index;
        }
        return index;
    }
    if (size >= 2u && text[1] == ':' &&
        ((text[0] >= 'A' && text[0] <= 'Z') ||
         (text[0] >= 'a' && text[0] <= 'z'))) {
        std::size_t index = 2;
        if (index < size && is_path_separator(text[index])) {
            ++index;
        }
        return index;
    }
    if (size >= 1u && is_path_separator(text[0])) {
        return 1;
    }
    return 0;
}

}  // namespace

std::uint32_t PathRemoveFileSpecA(ThreadCtx& thread, std::uint32_t arg0) {
    if (arg0 == 0u) {
        return 0u;
    }
    std::string original;
    if (!read_guest_ansi(thread, arg0, &original)) {
        return 0u;
    }
    std::string updated = original;
    const std::size_t size = updated.size();
    std::size_t last_separator = std::string::npos;
    for (std::size_t index = 0; index < size; ++index) {
        if (is_path_separator(updated[index])) {
            last_separator = index;
        }
    }
    bool removed = false;
    const std::size_t root = path_root_length(updated);
    if (last_separator == std::string::npos) {
        // The whole string is a file name: it becomes empty and FALSE.
        updated.clear();
    } else if (root >= size) {
        // The whole string is a root: leave it untouched.
        removed = false;
    } else if (last_separator + 1u == size) {
        // Trailing separator (root case already handled): drop it.
        updated.resize(last_separator);
        removed = true;
    } else if (last_separator + 1u <= root) {
        // The separator belongs to the root: keep it, drop the file name.
        updated.resize(last_separator + 1u);
        removed = true;
    } else {
        // Separator in the middle: drop it together with the file name.
        updated.resize(last_separator);
        removed = true;
    }
    if (updated != original) {
        if (static_cast<std::uint64_t>(arg0) + updated.size() + 1u >
            (std::uint64_t{1} << 32)) {
            return 0u;
        }
        auto& memory = thread.process->memory();
        for (std::size_t index = 0; index < updated.size(); ++index) {
            if (!memory.wr8(arg0 + static_cast<std::uint32_t>(index),
                            static_cast<std::uint8_t>(updated[index]))) {
                return 0u;
            }
        }
        if (!memory.wr8(arg0 + static_cast<std::uint32_t>(updated.size()),
                        0u)) {
            return 0u;
        }
    }
    return removed ? 1u : 0u;
}

}  // namespace shlwapi

namespace shell32 {

namespace {

constexpr std::uint32_t kSOK = 0x00000000u;
constexpr std::uint32_t kEFail = 0x80004005u;
constexpr std::uint32_t kEAccessDenied = 0x80070005u;
constexpr std::uint32_t kEInvalidArg = 0x80070057u;
constexpr std::uint32_t kCsidlFlagCreate = 0x00008000u;

bool resolve_special_folder(std::uint32_t csidl, const char** out_guest,
                            const char** out_subdir) {
    switch (csidl & 0x00FFu) {
        case 0x001Au:
            *out_guest = "C:\\Users\\Amayui\\AppData\\Roaming";
            *out_subdir = "Roaming";
            return true;
        case 0x001Cu:
            *out_guest = "C:\\Users\\Amayui\\AppData\\Local";
            *out_subdir = "Local";
            return true;
        case 0x0005u:
            *out_guest = "C:\\Users\\Amayui\\Documents";
            *out_subdir = "Documents";
            return true;
        default:
            *out_guest = nullptr;
            *out_subdir = nullptr;
            return false;
    }
}

}  // namespace

std::uint32_t SHGetSpecialFolderPathA(ThreadCtx& thread,
                                      std::uint32_t arg0,
                                      std::uint32_t arg1,
                                      std::uint32_t arg2,
                                      std::uint32_t arg3) {
    (void)arg0;  // hwnd is ignored by the API
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const char* guest = nullptr;
    const char* subdir = nullptr;
    if (!resolve_special_folder(arg2, &guest, &subdir)) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (arg1 == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!thread.process->vfs().overlay_enabled()) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (arg3 != 0u &&
        !ensure_overlay_directory(thread, subdir)) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (!write_guest_c_string(thread, arg1, guest)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t SHGetFolderPathA(ThreadCtx& thread,
                               std::uint32_t arg0,
                               std::uint32_t arg1,
                               std::uint32_t arg2,
                               std::uint32_t arg3,
                               std::uint32_t arg4) {
    (void)arg0;  // hwndOwner
    (void)arg2;  // hToken
    (void)arg3;  // dwFlags (SHGFP_TYPE_CURRENT / DEFAULT)
    const char* guest = nullptr;
    const char* subdir = nullptr;
    if (!resolve_special_folder(arg1, &guest, &subdir)) {
        return kEFail;
    }
    if (thread.process == nullptr || !thread.process->vfs().overlay_enabled()) {
        thread.last_error = kErrorAccessDenied;
        return kEAccessDenied;
    }
    if (arg4 == 0u) {
        return kEInvalidArg;
    }
    if ((arg1 & kCsidlFlagCreate) != 0u &&
        !ensure_overlay_directory(thread, subdir)) {
        return kEFail;
    }
    if (!write_guest_c_string(thread, arg4, guest)) {
        return kEInvalidArg;
    }
    return kSOK;
}

}  // namespace shell32

namespace imm32 {

namespace {

[[noreturn]] void unsupported_input_context(std::uint32_t hwnd,
                                            std::uint32_t himc) {
    std::fprintf(stderr,
                 "age-engine win32 shim: imm32!ImmAssociateContext: "
                 "hwnd=0x%08X hIMC=0x%08X is not supported (IME input "
                 "contexts are out of scope)\n",
                 static_cast<unsigned>(hwnd),
                 static_cast<unsigned>(himc));
    std::fflush(stderr);
    std::abort();
}

}  // namespace

std::uint32_t ImmAssociateContext(ThreadCtx& thread, std::uint32_t arg0,
                                  std::uint32_t arg1) {
    (void)thread;
    if (arg1 != 0u) {
        unsupported_input_context(arg0, arg1);
    }
    // Detaching the input context returns the previous context; with no IME
    // modelled there never was one, so the answer is NULL.
    return 0u;
}

}  // namespace imm32

namespace imagehlp {

std::uint32_t MakeSureDirectoryPathExists(ThreadCtx& thread,
                                          std::uint32_t arg0) {
    if (arg0 == 0u || thread.process == nullptr) {
        return 0u;
    }
    std::string path;
    if (!read_guest_ansi(thread, arg0, &path)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (path.empty()) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& vfs = thread.process->vfs();
    // Decode CP932 -> UTF-8 before byte-wise slash normalization so Shift-JIS
    // 0x5C trail bytes (e.g. 表 = 95 5C, 能 = 94 5C) are not turned into '/'.
    const std::string slashed =
        to_forward_slashes(kernel32::cp932_text_to_utf8(path));
    if (const SpecialRoot* root = find_special_root(slashed)) {
        if (!ensure_overlay_directory(thread, root->sub)) {
            thread.last_error = kErrorAccessDenied;
            return 0u;
        }
    }
    const std::size_t start = has_drive_prefix(slashed) ? 2u : 0u;
    for (std::size_t index = start; index < slashed.size(); ++index) {
        if (slashed[index] != '/') {
            continue;
        }
        const std::string directory = slashed.substr(0, index);
        const std::string canon = canonical_case_fold(directory);
        if (canon.empty()) {
            continue;  // drive root / leading-separator root
        }
        bool at_or_above_special_root = false;
        for (const SpecialRoot& root : kSpecialRoots) {
            if (is_same_or_ancestor(canon, root.canon)) {
                at_or_above_special_root = true;
                break;
            }
        }
        if (at_or_above_special_root) {
            continue;  // roots and their ancestors already exist
        }
        std::string relative;
        if (!guest_path_to_vfs_relative(directory, &relative)) {
            continue;
        }
        const std::filesystem::path rel_path =
            kernel32::fs_path_from_utf8(relative);
        if (vfs.is_directory(rel_path)) {
            continue;  // already present counts as success
        }
        if (!vfs.overlay_enabled()) {
            thread.last_error = kErrorAccessDenied;
            return 0u;
        }
        if (!vfs.create_directories(rel_path)) {
            thread.last_error = kErrorPathNotFound;
            return 0u;
        }
    }
    return 1u;
}

}  // namespace imagehlp

}  // namespace age::runtime::win32
