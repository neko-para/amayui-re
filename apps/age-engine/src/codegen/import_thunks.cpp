#include "codegen/import_thunks.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <utility>

#include "loader/pe_image.h"

namespace age::engine::codegen {
namespace {

std::string import_host_symbol(guest_ea slot_ea) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer),
                  "age::engine::generated::lift_import_%08x",
                  static_cast<unsigned>(slot_ea));
    return buffer;
}

}  // namespace

const ImportThunkTarget* ImportThunkTable::find(guest_ea thunk_ea) const {
    const auto it = std::lower_bound(
        targets.begin(), targets.end(), thunk_ea,
        [](const ImportThunkTarget& target, guest_ea ea) {
            return target.thunk_ea < ea;
        });
    return it != targets.end() && it->thunk_ea == thunk_ea ? &*it : nullptr;
}

const ImportSlotTarget* ImportThunkTable::find_slot(guest_ea slot_ea) const {
    const auto it = std::lower_bound(
        slots.begin(), slots.end(), slot_ea,
        [](const ImportSlotTarget& target, guest_ea ea) {
            return target.slot_ea < ea;
        });
    return it != slots.end() && it->slot_ea == slot_ea ? &*it : nullptr;
}

bool build_import_thunk_table(const loader::PeImage& image,
                              ImportThunkTable* out, std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "build_import_thunk_table requires a non-null output";
        }
        return false;
    }
    std::set<guest_ea> import_slots;
    std::vector<ImportSlotTarget> slots;
    for (const loader::ImportSlot& slot : image.imports) {
        import_slots.insert(slot.slot_ea);
        ImportSlotTarget target;
        target.slot_ea = slot.slot_ea;
        target.host_symbol = import_host_symbol(slot.slot_ea);
        slots.push_back(std::move(target));
    }
    std::sort(slots.begin(), slots.end(),
              [](const ImportSlotTarget& a, const ImportSlotTarget& b) {
                  return a.slot_ea < b.slot_ea;
              });
    slots.erase(std::unique(slots.begin(), slots.end(),
                            [](const ImportSlotTarget& a,
                               const ImportSlotTarget& b) {
                                return a.slot_ea == b.slot_ea;
                            }),
                slots.end());
    std::vector<ImportThunkTarget> targets;
    for (const loader::PeSection& section : image.sections) {
        if (!section.executable()) {
            continue;
        }
        const u32 raw_limit =
            section.vsize == 0 ? 0 : std::min(section.raw_size, section.vsize);
        if (raw_limit < 6) {
            continue;
        }
        const std::size_t raw_offset = section.raw_offset;
        const std::size_t raw_size = raw_limit;
        if (raw_offset > image.bytes.size() ||
            raw_size > image.bytes.size() - raw_offset) {
            if (error != nullptr) {
                *error = "executable section raw range is outside the PE bytes";
            }
            return false;
        }
        const u8* bytes = image.bytes.data() + raw_offset;
        for (std::size_t i = 0; i + 6 <= raw_size; ++i) {
            if (bytes[i] != 0xFF || bytes[i + 1] != 0x25) {
                continue;
            }
            const u32 slot_ea =
                static_cast<u32>(bytes[i + 2]) |
                (static_cast<u32>(bytes[i + 3]) << 8) |
                (static_cast<u32>(bytes[i + 4]) << 16) |
                (static_cast<u32>(bytes[i + 5]) << 24);
            if (import_slots.count(slot_ea) == 0) {
                continue;
            }
            const u64 thunk_ea =
                static_cast<u64>(image.image_base) + section.va + i;
            if (thunk_ea > 0xFFFFFFFFull) {
                if (error != nullptr) {
                    *error = "import thunk EA exceeds the 32-bit guest space";
                }
                return false;
            }
            ImportThunkTarget target;
            target.thunk_ea = static_cast<guest_ea>(thunk_ea);
            target.slot_ea = slot_ea;
            target.host_symbol = import_host_symbol(slot_ea);
            targets.push_back(std::move(target));
            i += 5;  // a thunk is exactly 6 bytes; continue at the next one
        }
    }
    std::sort(targets.begin(), targets.end(),
              [](const ImportThunkTarget& a, const ImportThunkTarget& b) {
                  return a.thunk_ea < b.thunk_ea;
              });
    targets.erase(
        std::unique(targets.begin(), targets.end(),
                    [](const ImportThunkTarget& a,
                       const ImportThunkTarget& b) {
                        return a.thunk_ea == b.thunk_ea;
                    }),
        targets.end());
    out->targets = std::move(targets);
    out->slots = std::move(slots);
    return true;
}

}  // namespace age::engine::codegen
