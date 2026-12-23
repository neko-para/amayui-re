// Signature-checking GuestFnLookup implementation for executables that link
// the generated guest function table.  This file is compiled into
// age_engine_generated (see CMakeLists.txt) so the runtime/shim libraries stay
// independent of generated symbols.

#include <cstdint>

#include "dynamic_dispatch.h"

namespace age::generated::dispatch {

bool resolve_guest_call(std::uint32_t ea,
                        ::age::runtime::dynamic_dispatch::SignatureTag expected,
                        std::uintptr_t* out_addr, const char** out_module,
                        const char** out_name) noexcept {
    if (out_module != nullptr) *out_module = nullptr;
    if (out_name != nullptr) *out_name = nullptr;
    const ::age::runtime::dynamic_dispatch::GuestFnEntry* entry =
        lookup_guest_fn(ea);
    if (entry == nullptr) return false;
    if (out_module != nullptr) *out_module = "guest";
    if (out_name != nullptr) *out_name = "guest_fn";
    if (entry->signature != expected) return false;
    if (out_addr == nullptr) return false;
    *out_addr = entry->fn_addr;
    return true;
}

}  // namespace age::generated::dispatch
