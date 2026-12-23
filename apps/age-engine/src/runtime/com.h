#pragma once

// Guest-visible COM object infrastructure for age-engine.
//
// A COM object is a committed guest-heap block with the layout
//   [obj+0] = vtable EA
//   [obj+4] = refcount (DWORD, mirrored from this registry)
//   [obj+8] = optional user/state EA (present only when user != 0)
// The vtable is a separate committed guest-heap array of 32-bit tokens.  Each
// token is an opaque code-pointer-shaped handle decoded by rt::resolve_fn<Fn>
// (see dynamic_dispatch.h); it is never dereferenced as guest memory.
//
// The host-side registry metadata is authoritative.  Locks are never held
// across a guest/on_zero callback: release() removes the object and writes the
// guest refcount under its lock, runs on_zero outside the lock, then returns
// the vtable and object blocks to the ProcessState heap.

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace age::runtime {

class ProcessState;
struct ThreadCtx;

struct ComVtableSlot {
    std::uint32_t offset;  // byte offset inside the vtable (4-aligned)
    std::uint32_t token;   // opaque rt::resolve_fn handle
};

struct ComVtableSpec {
    const char* iface;
    const ComVtableSlot* slots;
    std::uint32_t slot_count;
};

using ComOnZero = void (*)(ThreadCtx& thread, std::uint32_t user);

class ComRegistry {
public:
    ComRegistry() = default;
    ~ComRegistry();

    ComRegistry(const ComRegistry&) = delete;
    ComRegistry& operator=(const ComRegistry&) = delete;

    // Allocates committed guest-heap vtable + object header, writes the vtable
    // tokens and [obj]=vtable, [obj+4]=1, [obj+8]=user (when user != 0).
    // Returns 0 on allocation/commit failure or an invalid spec (diagnostic
    // printed to stderr; never silently succeeds).
    std::uint32_t create_object(ThreadCtx& thread, const ComVtableSpec* spec,
                                std::uint32_t user = 0,
                                ComOnZero on_zero = nullptr);

    // Increments the reference count (and mirrors it to guest [obj+4]).
    // Returns the new count, or 0 for an unknown object.
    std::uint32_t add_ref(ThreadCtx& thread, std::uint32_t obj);

    // Decrements the reference count and returns the remaining count.  On the
    // last reference the object metadata is removed and [obj+4] written as 0
    // under the lock, on_zero(thread, user) runs outside the lock, and only
    // then are the vtable and object blocks released.
    std::uint32_t release(ThreadCtx& thread, std::uint32_t obj);

    bool find(std::uint32_t obj) const;
    std::uint32_t ref_count(std::uint32_t obj) const;
    std::uint32_t user_of(std::uint32_t obj) const;
    std::uint32_t vtable_of(std::uint32_t obj) const;
    // Returns a copy so the caller never observes a string that other threads
    // can free after the registry lock is released.  Empty when unknown.
    std::string iface_of(std::uint32_t obj) const;
    std::uint32_t generation_of(std::uint32_t obj) const;
    bool is_interface(std::uint32_t obj, const char* iface) const;

private:
    struct Object {
        std::uint32_t vtable = 0;
        std::uint32_t slot_count = 0;
        std::uint32_t refcount = 0;
        std::uint32_t bytes = 0;
        std::uint32_t user = 0;
        std::uint32_t generation = 0;
        ComOnZero on_zero = nullptr;
        std::string iface;
    };

    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, Object> objects_;
    std::uint32_t next_generation_ = 1;
};

}  // namespace age::runtime
