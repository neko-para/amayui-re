#pragma once

// Module 01-S1 (01 product layer): typed entry invocation facade over module
// 05's run_on_guest_stack. It is the 01 counterpart of the generated typed
// entry adapter: 01 passes the host arena base and the adapter's opaque args,
// and the adapter (owned by 03/12-E in the product, or tests-only in the
// 01-S1 probe) performs the exact guest-ABI call and returns a guest u32.
//
// Scope and boundaries:
//   - The caller must already have obtained and bound the guest thread context
//     (05 acquireMain or the worker callback) on this host thread. EntryInvoker
//     never calls acquireMain, never binds/unbinds, and never creates a
//     context, stack, TEB or TLS page. A valid but unbound context is rejected
//     with WrongThread by 05's binding check.
//   - The only execution path is 05::run_on_guest_stack. EntryInvoker does not
//     read the guest stack, does not read/interpret the guest ABI or the
//     opaque adapter args, and does not compute ret n / cleanup bytes. Those
//     belong to the typed adapter (03/12-E) or the tests-only fixture adapter.
//   - EntryInvoker does not provide a product adapter, does not generate or
//     load guest code, and is not a WinMain/PE-entry/CRT implementation. It
//     does not import 02/03/10/11 or link age_engine_gen.
//   - The adapter entry is invoked at most once, and only after 05 validates
//     the ctx/stack/binding and enters the guest stack. The returned u32 is
//     passed through exactly; no truncation of a wider host value is assumed
//     (an out-of-range 05 value is treated as a host invariant failure).
//
// Failure semantics (fail closed; guest_return is 0 on every non-Ok status):
//   - entry.invoke == nullptr              -> InvalidEntry (adapter not called)
//   - arena not initialized (base() == 0)  -> HostInvariantFailure
//   - ctx->owner is non-null and not &arena -> HostInvariantFailure
//   - 05 status mapping:
//       Ok             -> Ok (status validated, see below)
//       InvalidContext -> InvalidContext
//       InvalidEntry   -> InvalidEntry
//       InvalidStack   -> InvalidStack
//       WrongThread    -> WrongThread
//       NestedSwitch   -> NestedSwitch
//       Unsupported    -> StackSwitchUnsupported
//       anything else  -> HostInvariantFailure
//   - A host C++ exception thrown by the adapter is caught inside the switched
//     stack boundary frame and mapped to HostInvariantFailure; it never
//     unwinds across the manual stack switch. longjmp/terminate remain outside
//     C++ exception handling and are not converted to a status.
//   - HostInvariantFailure means a host-side invariant/environment failure
//     (not a guest result). This slice has no 07/FatalSink; the later startup
//     orchestration maps it to the product's host-failure exit (4), never to
//     guest success. Guest trap/fatal is handled by 07/10 and does not return.
//
// The main-thread acquireMain happens before the call, in the caller/startup
// orchestration; EntryInvoker must not be treated as acquiring or restoring
// that state.

#include <cstdint>

namespace age::engine::mem {
class Arena;
}

namespace age::engine::threads {
struct GuestThreadCtx;
}

namespace age::engine::startup {

// A generated typed entry call (owned by 03/12-E in the product). `invoke`
// receives the arena host base (not a guest value) and the caller-owned opaque
// args; `args` lifetime is the caller's responsibility and EntryInvoker never
// dereferences it. No product adapter is defined in this slice.
struct EntryCall {
    // The adapter is expected not to throw in the product; the tests-only
    // adapter exercises the exception containment boundary. Assigning a
    // noexcept function to this pointer is allowed.
    std::uint32_t (*invoke)(std::uint8_t* base, const void* args) = nullptr;
    const void* args = nullptr;
};

enum class EntryInvokeStatus : std::uint8_t {
    Ok = 0,
    InvalidContext = 1,
    InvalidEntry = 2,
    InvalidStack = 3,
    WrongThread = 4,
    NestedSwitch = 5,
    StackSwitchUnsupported = 6,
    HostInvariantFailure = 7,
};

// Default status is a failure, never Ok. guest_return is meaningful only for
// Ok and is 0 for every non-Ok status.
struct EntryInvokeResult {
    EntryInvokeStatus status = EntryInvokeStatus::HostInvariantFailure;
    std::uint32_t guest_return = 0;
};

// Design-suggested free-function spelling of the 01-S1 facade. Runs the typed
// entry adapter on ctx's guest stack through 05::run_on_guest_stack. Does not
// acquire/bind/create anything; leaves the binding and guest TEB/TLS/stack
// state unchanged on every return path. See the header comment for the exact
// validation/status semantics.
EntryInvokeResult invoke_generated_entry(threads::GuestThreadCtx* ctx,
                                         mem::Arena& arena,
                                         EntryCall entry) noexcept;

// The 01 EntryInvoker facade. Stateless: invoke() delegates to
// invoke_generated_entry and has the same semantics.
struct EntryInvoker {
    [[nodiscard]] static EntryInvokeResult invoke(threads::GuestThreadCtx* ctx,
                                                  mem::Arena& arena,
                                                  EntryCall entry) noexcept {
        return invoke_generated_entry(ctx, arena, entry);
    }
};

}  // namespace age::engine::startup
