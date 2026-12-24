// age-engine Win32 semantic layer: AGERC.DLL guest module exports.
//
// AGERC.DLL is loaded on demand by the guest through LoadLibraryA.  The
// runtime owns a dedicated module base (layout::kAgercBase) instead of the PE
// ImageBase 0x10000000 (which collides with the guest heap) and does not
// apply relocations, so the four exported entry points are implemented as
// host semantics here instead of executing unrelocated AGERC machine code.
// Module handle routing lives in kernel32.cpp (GetModuleHandleA /
// GetProcAddress) and kernel32_locale_misc.cpp (LoadLibrary / FreeLibrary).
//
// Semantics follow the emulator-lift AGERC shim:
//   _GetInstance@0    -> module base while loaded, else 0
//   _ShowDialog@12    -> UI/dialog selector: always 1 in this runtime
//                        (id == -1 is a UI-state query, deliberately 1 so the
//                         unimplemented upper-menu path stays disabled; id == 3
//                         is the close confirmation, 1 in hidden mode; every
//                         other dialog id is a no-op success)
//   _OperateMenu@16   -> always 0 (menu operation is a no-op)
//   _SetNameLenMax@20 -> read *arg1 when readable into the host-side
//                        ProcessState::name_len_max model (initial 0x12) and
//                        return 0; the guest AGERC .data slot is never written

#include <cstdint>

#include "runtime/os_state.h"
#include "win32_dynamic_exports.hpp"

namespace age::runtime::win32::agerc {

std::uint32_t GetInstance(ThreadCtx& thread) {
    if (thread.process == nullptr || !thread.process->agerc_loaded) {
        return 0u;
    }
    return thread.process->agerc_base;
}

std::uint32_t ShowDialog(ThreadCtx& thread, std::uint32_t id,
                         std::uint32_t hwndOwner, std::uint32_t reserved) {
    (void)thread;
    (void)id;
    (void)hwndOwner;
    (void)reserved;
    return 1u;
}

std::uint32_t OperateMenu(ThreadCtx& thread, std::uint32_t hwnd,
                          std::uint32_t msg, std::uint32_t wparam,
                          std::uint32_t lparam) {
    (void)thread;
    (void)hwnd;
    (void)msg;
    (void)wparam;
    (void)lparam;
    return 0u;
}

std::uint32_t SetNameLenMax(ThreadCtx& thread, std::uint32_t arg0,
                            std::uint32_t arg1, std::uint32_t arg2,
                            std::uint32_t arg3, std::uint32_t arg4) {
    (void)arg0;
    (void)arg2;
    (void)arg3;
    (void)arg4;
    if (thread.process == nullptr) {
        return 0u;
    }
    // Uncommitted / unreadable pointers leave the stored value untouched (lift
    // warns and returns 0); a readable pointer models AGERC's name-length
    // global without touching the unmapped guest image.
    const auto value = thread.process->memory().rd32(arg1);
    if (value.has_value()) {
        thread.process->name_len_max = *value;
    }
    return 0u;
}

}  // namespace age::runtime::win32::agerc
