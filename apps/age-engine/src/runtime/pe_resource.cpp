#include "runtime/pe_resource.h"

#include <algorithm>
#include <cstring>

#include "runtime/memory_arena.h"
#include "runtime/os_state.h"

namespace age::runtime {
namespace {

constexpr std::uint16_t kExpectedMachine = 0x014Cu;  // IMAGE_FILE_MACHINE_I386
constexpr std::uint16_t kPe32Magic = 0x010Bu;
constexpr std::uint32_t kResourceDirectoryIndex = 2u;
constexpr std::uint32_t kMaxResourceBytes = 64u * 1024u * 1024u;
constexpr std::uint32_t kMaxResourceEntries = 4096u;
constexpr std::uint32_t kMaxResourceNameChars = 256u;

bool set_error(std::string* error, const std::string& text) {
    if (error != nullptr) *error = text;
    return false;
}

class ResourceReader {
public:
    ResourceReader(MemoryArena& memory, std::uint32_t image_base,
                   std::uint32_t resource_rva, std::uint32_t resource_size)
        : memory_(memory), image_base_(image_base), resource_rva_(resource_rva),
          resource_size_(resource_size) {}

    bool read_u16(std::uint32_t rva, std::uint16_t* out) const {
        if (rva > 0xFFFFFFFFu - image_base_) return false;
        const auto value = memory_.rd16(image_base_ + rva);
        if (!value.has_value()) return false;
        *out = *value;
        return true;
    }

    bool read_u32(std::uint32_t rva, std::uint32_t* out) const {
        if (rva > 0xFFFFFFFFu - image_base_) return false;
        const auto value = memory_.rd32(image_base_ + rva);
        if (!value.has_value()) return false;
        *out = *value;
        return true;
    }

    bool rel_valid(std::uint32_t rel, std::uint32_t bytes) const {
        if (rel > resource_size_ || bytes > resource_size_ - rel) return false;
        return true;
    }

    bool rel_u16(std::uint32_t rel, std::uint16_t* out) const {
        if (!rel_valid(rel, 2u)) return false;
        return read_u16(resource_rva_ + rel, out);
    }

    bool rel_u32(std::uint32_t rel, std::uint32_t* out) const {
        if (!rel_valid(rel, 4u)) return false;
        return read_u32(resource_rva_ + rel, out);
    }

    bool directory_counts(std::uint32_t dir_rel, std::uint16_t* named,
                          std::uint16_t* ids) const {
        if (!rel_valid(dir_rel, 16u)) return false;
        if (!rel_u16(dir_rel + 12u, named) ||
            !rel_u16(dir_rel + 14u, ids)) {
            return false;
        }
        const std::uint32_t total =
            static_cast<std::uint32_t>(*named) + static_cast<std::uint32_t>(*ids);
        if (total > kMaxResourceEntries) return false;
        return rel_valid(dir_rel + 16u, total * 8u);
    }

    bool entry_matches_name(std::uint32_t name_field,
                            const std::string& wanted) const {
        if ((name_field & 0x80000000u) == 0u) return false;
        const std::uint32_t name_rel = name_field & 0x7FFFFFFFu;
        std::uint16_t length = 0;
        if (!rel_u16(name_rel, &length)) return false;
        if (length == 0u || length > kMaxResourceNameChars) return false;
        if (!rel_valid(name_rel + 2u, static_cast<std::uint32_t>(length) * 2u)) {
            return false;
        }
        if (wanted.size() != length) return false;
        for (std::uint32_t i = 0; i < length; ++i) {
            std::uint16_t ch = 0;
            if (!rel_u16(name_rel + 2u + i * 2u, &ch)) return false;
            if (ch > 0x7Fu) return false;
            const char got = static_cast<char>(ch);
            const char want =
                (wanted[i] >= 'A' && wanted[i] <= 'Z')
                    ? static_cast<char>(wanted[i] - 'A' + 'a')
                    : wanted[i];
            const char lower = (got >= 'A' && got <= 'Z')
                                   ? static_cast<char>(got - 'A' + 'a')
                                   : got;
            if (lower != want) return false;
        }
        return true;
    }

    // Searches one directory level.  Returns the raw second DWORD of the
    // matching entry (subdirectory flag preserved) in *link.
    bool find_entry(std::uint32_t dir_rel, bool by_name,
                    std::uint32_t wanted_id, const std::string& wanted_name,
                    std::uint32_t* link, bool* found_any,
                    std::string* error) const {
        std::uint16_t named = 0, ids = 0;
        if (!directory_counts(dir_rel, &named, &ids)) {
            return set_error(error, "resource directory header is out of bounds");
        }
        const std::uint32_t total =
            static_cast<std::uint32_t>(named) + static_cast<std::uint32_t>(ids);
        for (std::uint32_t i = 0; i < total; ++i) {
            const std::uint32_t entry_rel = dir_rel + 16u + i * 8u;
            std::uint32_t name_field = 0, data_field = 0;
            if (!rel_u32(entry_rel, &name_field) ||
                !rel_u32(entry_rel + 4u, &data_field)) {
                return set_error(error, "resource directory entry is out of bounds");
            }
            const bool is_named = (name_field & 0x80000000u) != 0u;
            bool match = false;
            if (by_name) {
                match = is_named &&
                        entry_matches_name(name_field, wanted_name);
            } else {
                match = !is_named && name_field == wanted_id;
            }
            if (!match) continue;
            *link = data_field;
            *found_any = true;
            return true;
        }
        *found_any = false;
        return true;
    }

private:
    MemoryArena& memory_;
    std::uint32_t image_base_;
    std::uint32_t resource_rva_;
    std::uint32_t resource_size_;
};

}  // namespace

bool read_mapped_pe_resource(ProcessState& process, std::uint32_t image_base,
                             std::uint16_t type, std::uint32_t id,
                             const char* name, PeResourceData* out,
                             std::string* error) {
    if (out == nullptr) return set_error(error, "output resource is null");
    *out = PeResourceData{};
    if (image_base == 0u) return set_error(error, "image base is null");
    if (name == nullptr && id == 0u) {
        return set_error(error, "numeric resource id 0 is invalid");
    }
    if (name != nullptr && name[0] == '\0') {
        return set_error(error, "resource name is empty");
    }
    auto& memory = process.memory();

    // DOS header -> e_lfanew -> PE signature -> COFF -> PE32 optional header.
    auto mz = memory.rd16(image_base);
    if (!mz.has_value() || *mz != 0x5A4Du) {
        return set_error(error, "mapped image has no MZ header");
    }
    const auto pe_offset_opt = memory.rd32(image_base + 0x3Cu);
    if (!pe_offset_opt.has_value()) {
        return set_error(error, "PE e_lfanew is unreadable");
    }
    const std::uint32_t pe_offset = *pe_offset_opt;
    if (pe_offset < 0x40u || pe_offset > 0x0FFFFFF0u) {
        return set_error(error, "PE e_lfanew is out of range");
    }
    auto pe_sig = memory.rd32(image_base + pe_offset);
    if (!pe_sig.has_value() || *pe_sig != 0x00004550u) {
        return set_error(error, "mapped image has no PE signature");
    }
    const std::uint32_t coff = pe_offset + 4u;
    auto machine = memory.rd16(image_base + coff);
    auto optional_size = memory.rd16(image_base + coff + 16u);
    if (!machine.has_value() || !optional_size.has_value()) {
        return set_error(error, "PE COFF header is unreadable");
    }
    if (*machine != kExpectedMachine) {
        return set_error(error, "PE image is not i386 (machine mismatch)");
    }
    if (*optional_size < 96u + 3u * 8u) {
        return set_error(error, "PE optional header is too small for data directories");
    }
    const std::uint32_t optional = coff + 20u;
    auto magic = memory.rd16(image_base + optional);
    if (!magic.has_value() || *magic != kPe32Magic) {
        return set_error(error, "PE optional header is not PE32");
    }
    auto directory_count = memory.rd32(image_base + optional + 92u);
    if (!directory_count.has_value() || *directory_count < 3u) {
        return set_error(error, "PE image has no resource data directory");
    }
    const std::uint32_t resource_dir_off = optional + 96u + kResourceDirectoryIndex * 8u;
    auto resource_rva_opt = memory.rd32(image_base + resource_dir_off);
    auto resource_size_opt = memory.rd32(image_base + resource_dir_off + 4u);
    if (!resource_rva_opt.has_value() || !resource_size_opt.has_value()) {
        return set_error(error, "PE resource data directory is unreadable");
    }
    const std::uint32_t resource_rva = *resource_rva_opt;
    const std::uint32_t resource_size = *resource_size_opt;
    if (resource_rva == 0u || resource_size < 16u) {
        return set_error(error, "PE image has no resource section");
    }
    if (resource_rva > 0xFFFFFFFFu - resource_size ||
        resource_rva + resource_size > 0xFFFFFFFFu - image_base) {
        return set_error(error, "PE resource directory range wraps");
    }

    ResourceReader reader(memory, image_base, resource_rva, resource_size);
    const bool by_name = name != nullptr;
    const std::string wanted = by_name ? std::string(name) : std::string();

    // Level 1: type.
    std::uint32_t link = 0;
    bool found = false;
    if (!reader.find_entry(0u, false, type, std::string(), &link, &found, error)) {
        return false;
    }
    if (!found) return set_error(error, "resource type not found");
    if ((link & 0x80000000u) == 0u) {
        return set_error(error, "resource type entry is not a directory");
    }
    std::uint32_t dir_rel = link & 0x7FFFFFFFu;

    // Level 2: numeric id or name.
    if (!reader.find_entry(dir_rel, by_name, id, wanted, &link, &found, error)) {
        return false;
    }
    if (!found) {
        return set_error(error, by_name ? "named resource not found"
                                        : "numeric resource id not found");
    }
    if ((link & 0x80000000u) == 0u) {
        return set_error(error, "resource name entry is not a directory");
    }
    dir_rel = link & 0x7FFFFFFFu;

    // Level 3: language (take the first entry, preserving order).
    std::uint16_t named = 0, ids = 0;
    if (!reader.directory_counts(dir_rel, &named, &ids)) {
        return set_error(error, "resource language directory is out of bounds");
    }
    const std::uint32_t total =
        static_cast<std::uint32_t>(named) + static_cast<std::uint32_t>(ids);
    if (total == 0u) return set_error(error, "resource has no language entry");
    std::uint32_t language_id = 0, data_entry_field = 0;
    if (!reader.rel_u32(dir_rel + 16u, &language_id) ||
        !reader.rel_u32(dir_rel + 20u, &data_entry_field)) {
        return set_error(error, "resource language entry is unreadable");
    }
    if ((data_entry_field & 0x80000000u) != 0u) {
        return set_error(error, "resource language entry is not a data entry");
    }
    const std::uint32_t data_entry_rel = data_entry_field & 0x7FFFFFFFu;
    std::uint32_t data_rva = 0, data_size = 0;
    if (!reader.rel_u32(data_entry_rel, &data_rva) ||
        !reader.rel_u32(data_entry_rel + 4u, &data_size)) {
        return set_error(error, "resource data entry is unreadable");
    }
    if (data_size == 0u) return set_error(error, "resource data is empty");
    if (data_size > kMaxResourceBytes) {
        return set_error(error, "resource data is larger than the 64 MiB cap");
    }
    if (data_rva > 0xFFFFFFFFu - image_base ||
        data_rva + data_size > 0xFFFFFFFFu - image_base) {
        return set_error(error, "resource data RVA range wraps");
    }
    std::vector<std::uint8_t> bytes(data_size);
    for (std::uint32_t i = 0; i < data_size; ++i) {
        const auto byte = memory.rd8(image_base + data_rva + i);
        if (!byte.has_value()) {
            return set_error(error, "resource data page is not committed/readable");
        }
        bytes[i] = *byte;
    }
    out->named = by_name;
    out->id = by_name ? 0u : id;
    out->language = language_id;
    out->data_rva = data_rva;
    out->bytes = std::move(bytes);
    if (error != nullptr) error->clear();
    return true;
}

}  // namespace age::runtime
