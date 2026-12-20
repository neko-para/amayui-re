// Import-thunk and import-slot targets for T1 call lowering.
//
// The scanner recognizes the canonical x86 import thunk bytes
//
//     FF 25 <imm32>        jmp dword ptr [import slot]
//
// in executable PE sections and maps each thunk EA to its import slot and a
// stable generated host symbol. It also exposes every parsed import slot for
// direct `call dword ptr [slot]` (IAT memory indirect) lowering. The resolver
// uses this table only when a direct/indirect call target is not a usable
// FunctionTable entry. This is a local analysis input; it does not materialize
// IAT slots, build a shim catalog, or replace the FunctionTable for ordinary
// guest functions.
#pragma once

#include <string>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::loader {
struct PeImage;
}

namespace age::engine::codegen {

struct ImportThunkTarget {
    guest_ea thunk_ea = 0;
    guest_ea slot_ea = 0;
    std::string host_symbol;
};

struct ImportSlotTarget {
    guest_ea slot_ea = 0;
    std::string host_symbol;
};

struct ImportThunkTable {
    std::vector<ImportThunkTarget> targets;  // sorted by thunk_ea, unique
    std::vector<ImportSlotTarget> slots;     // sorted by slot_ea, unique

    const ImportThunkTarget* find(guest_ea thunk_ea) const;
    const ImportSlotTarget* find_slot(guest_ea slot_ea) const;
};

// Scan executable PE sections for `jmp dword ptr [import_slot]` thunks. A
// matching thunk must jump through an EA that is a parsed import slot. The
// returned table is sorted and deduplicated; an empty table is a success.
// Failure leaves *out untouched and fills *error when non-null.
bool build_import_thunk_table(const loader::PeImage& image,
                              ImportThunkTable* out, std::string* error);

}  // namespace age::engine::codegen
