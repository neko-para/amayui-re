#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine {

// Root category of a module root (design 02 §4.1; 01 §3.1 uses the same set).
enum class RootKind : u8 {
    Entry,              // PE entry of an executable image (not a DLL entry)
    DllEntry,           // DLL PE entry / DllMain-related (design 01 §3.1)
    Export,             // PE export RVA (name/ordinal optional)
    InitTable,          // C/C++ init table / initterm target
    AtexitTarget,       // atexit/onexit/pre-termination target
    OtherAddressTaken,  // other address-taken root in the 01 root list
};

// 01 -> 02 root seed (design 02 §4.1, P6). Fields match the 02 definition;
// no ABI and no guest_fn32: 02 derives ABI from machine facts and allocates
// guest_fn32/FunctionEntry from data.
struct ModuleFnDesc {
    guest_ea ea;              // 01: fixed base + rva; not relocated in this version
    ModuleId module_id;       // 01 module id (module in ModuleScope)
    RootKind root_kind;
    const char* export_name;  // optional, non-owning; nullptr for non-Export
    u16 ordinal;              // optional, valid only when has_ordinal
    bool has_ordinal;
    RootOwnerId owner;        // 01 root owner; 02 uses it for ownership/diagnostics
    u32 rva;                  // optional; 0 means "not provided"
};

// Generation scope (design 01 §3.1, A29/M12): the set of modules for which
// 03 bodies/roots are generated. Value equality compares lifted_modules as an
// ordered sequence.
struct ModuleScope {
    std::vector<std::string> lifted_modules;

    // Membership test used until 01's ModuleManifest exists (the design
    // signature is includes(const ModuleManifest&); that overload belongs to
    // 01 once ModuleManifest lands in this project).
    [[nodiscard]] bool includes(std::string_view module_name) const {
        for (const std::string& lifted : lifted_modules) {
            if (lifted == module_name) {
                return true;
            }
        }
        return false;
    }

    // Value containment: every module lifted by `other` is also lifted here.
    [[nodiscard]] bool includes(const ModuleScope& other) const {
        for (const std::string& lifted : other.lifted_modules) {
            if (!includes(lifted)) {
                return false;
            }
        }
        return true;
    }

    friend bool operator==(const ModuleScope&, const ModuleScope&) = default;
};

}  // namespace age::engine
