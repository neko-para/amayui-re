#pragma once

// Host -> guest callback bridge for synchronous re-entry.
//
// age-engine has no interpreter to "switch into" guest code: the generated
// guest functions are ordinary C++ functions with explicit 32-bit parameters.
// What the bridge adds is the function-pointer lookup + ABI signature check
// that the generated dispatch table owns (lookup_guest_fn is defined in
// age_engine_generated).  The shim libraries must not reference generated
// symbols directly, so ProcessState carries a GuestFnLookup pointer installed
// by the executable (boot_main / runtime_l0_guard) or by a synthetic resolver
// in a pure guard.
//
// The guest prototype is NOT "COM this is always the first stack slot":
// generated functions omit ecx when the body never reads it (for example
// DestroyFrame / DestroyMeshContainer have U32(U32), CreateMeshContainer skips
// arg4).  Callers therefore pass exactly the generated argument list via
// call_guest_callback<Fn>(thread, ea, args...).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

#include "dynamic_dispatch.h"
#include "shim_profile.h"
#include "os_state.h"

namespace age::runtime {

[[noreturn]] inline void abort_guest_callback(const char* what,
                                              std::uint32_t ea,
                                              dynamic_dispatch::SignatureTag expected) {
    std::fprintf(stderr,
                 "age-engine guest callback: %s "
                 "(ea=0x%08X expected_sig=0x%016llX%016llX)\n",
                 what, static_cast<unsigned>(ea),
                 static_cast<unsigned long long>(expected[1]),
                 static_cast<unsigned long long>(expected[0]));
    std::fflush(stderr);
    std::abort();
}

template <class Fn>
Fn* resolve_guest_callback(ThreadCtx& thread, std::uint32_t ea) {
    static_assert(std::is_function_v<Fn>,
                  "resolve_guest_callback<Fn> requires a function type");
    constexpr auto expected = dynamic_dispatch::fn_traits<Fn>::signature;
    if (thread.process == nullptr) {
        abort_guest_callback("thread has no process state", ea, expected);
    }
    const auto lookup = thread.process->guest_fn_lookup();
    if (lookup == nullptr) {
        abort_guest_callback(
            "guest callback resolver not installed (ProcessState::set_guest_fn_lookup)",
            ea, expected);
    }
    std::uintptr_t addr = 0;
    const char* module = nullptr;
    const char* name = nullptr;
    if (!lookup(ea, expected, &addr, &module, &name)) {
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "guest callback lookup failed (module=%s name=%s; unknown "
                      "EA or ABI signature mismatch)",
                      module == nullptr ? "?" : module,
                      name == nullptr ? "?" : name);
        abort_guest_callback(buf, ea, expected);
    }
    if (addr == 0) abort_guest_callback("lookup returned a null function", ea, expected);
    return reinterpret_cast<Fn*>(addr);
}

template <class Fn, class... Args>
decltype(auto) call_guest_callback(ThreadCtx& thread, std::uint32_t ea,
                                   Args... args) {
    Fn* fn = resolve_guest_callback<Fn>(thread, ea);
    GuestProfScope prof_scope;
    return fn(args...);
}

}  // namespace age::runtime
