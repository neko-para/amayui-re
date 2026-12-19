#pragma once

// Module 05 (stack/threads/TLS): minimal "run a host thunk on a guest
// thread's arena stack" primitive (design 05 §4.3, R0). It is the 05 entry
// used later by 01's EntryInvoker; this slice does NOT implement 01 startup,
// a guest entry ABI, typed guest arguments, or guest thread entry.
//
// run_on_guest_stack(context, entry, arg) runs a single HostStackEntry thunk
// (the minimal void*-argument host callback) on the arena stack described by
// context->stack, after validating the bound thread context and stack. It
// never binds/acquires a main context itself: the caller must already have
// bound the context (acquireMain or the worker callback) and must be on the
// context's host thread. It never writes the guest x86 TEB; the win64 switch
// stub only saves/writes/restores the host TEB stack fields around the call.
//
// State machine (design 05 §5.3):
//   unsupported platform                     -> Unsupported
//   null/incomplete context                  -> InvalidContext
//   null entry                               -> InvalidEntry
//   malformed StackDesc                      -> InvalidStack
//   bound to another ctx on its arena stack  -> NestedSwitch
//   unbound / bound to another ctx on OS stk -> WrongThread
//   same ctx and current host SP on its stack-> Ok (direct call, no switch)
//   same ctx and current host SP off it      -> Ok via HostStackSwitch::enter
// Any non-Ok result never calls entry, never changes the binding and never
// writes a TEB. The entry is a terminate boundary: an exception/longjmp must
// not cross the switch, and this function is noexcept.

#include <cstdint>

#include "threads/host_stack_switch.h"

namespace age::engine::threads {

struct GuestThreadCtx;

enum class RunOnGuestStackStatus : std::uint8_t {
    Ok = 0,
    Unsupported = 1,     // platform has no host stack switch
    InvalidContext = 2,  // null or incomplete/uninitialized context identity
    InvalidEntry = 3,    // null host thunk
    InvalidStack = 4,    // malformed StackDesc (structure/bounds/alignment)
    WrongThread = 5,     // unbound, or bound to another ctx off its arena stack
    NestedSwitch = 6,    // bound to another ctx while on that ctx's arena stack
};

struct RunOnGuestStackResult {
    RunOnGuestStackStatus status = RunOnGuestStackStatus::Unsupported;
    std::uintptr_t value = 0;
};

// Minimal ABI primitive: runs entry(arg) on context's arena stack. Only the
// single void* HostStackEntry thunk is supported (no 02 GuestCallFrame/typed
// multi-argument guest ABI in this slice). Returns Ok with entry's value, or
// a non-Ok status without calling entry. Does not bind/unbind/release the
// context, does not touch TLS/FLS/PTD, and does not propagate C++ exceptions.
RunOnGuestStackResult run_on_guest_stack(GuestThreadCtx* context,
                                         HostStackEntry entry,
                                         void* arg) noexcept;

}  // namespace age::engine::threads
