#pragma once

// Arena-backed host stack for generated guest code.
//
// The generated C++ takes the address of host locals and args
// (rt::addr32(&local_xx)); those low-32-bit values are only valid guest EAs
// when the host stack itself lives inside the 4 GiB-aligned MemoryArena.
//
// Layout of the reservation (all addresses are guest EAs):
//
//   guard_ea                    lo_ea                         hi_ea
//      |------ guard -----|--------- usable bytes ---------|
//      | uncommitted       | committed ReadWrite             |
//
// guard_bytes is exactly one OS page (16 KiB on macOS arm64, 4 KiB on
// Windows x64) so the OS-page-granular host protection cannot leak across
// into the usable range.  The usable range is page aligned to the OS page.
//
// POSIX (macOS/Linux): run() creates a pthread whose stack is the arena range
// via pthread_attr_setstack + pthread_attr_setguardsize(0), binds a
// ThreadActivation on that worker, calls the entry, joins, and returns.
//
// Windows x64: run() switches the current thread's RSP into the arena range
// with a small RtlCaptureContext/RtlRestoreContext context switch and updates
// the host TEB stack bounds (StackBase/StackLimit/DeallocationStack) around
// the call.  The implementation is compiled only on _WIN32.

#include <cstdint>
#include <optional>

#include "address_layout.h"

namespace age::runtime {

class MemoryArena;
struct ThreadCtx;

// Default usable stack size (4 MiB).  The guard page is added on top.
inline constexpr std::uint32_t kDefaultHostStackUsableBytes =
    layout::kHostStackUsableBytes;

struct HostStackSpec {
    std::uint32_t guard_ea = 0;   // first page (uncommitted guard)
    std::uint32_t lo_ea = 0;      // first usable byte (StackLimit)
    std::uint32_t hi_ea = 0;      // one past the last usable byte (StackBase)
    std::uint32_t guard_bytes = 0;
    std::uint32_t usable_bytes = 0;
};

using HostStackEntry = void (*)(void*);

class HostStack {
public:
    // Reserves and commits an arena stack at `hint`.  `hint` must be non-zero
    // and aligned to the host OS page size; usable_bytes must be a non-zero
    // multiple of the OS page size.  Returns std::nullopt on any validation or
    // arena failure (nothing is left reserved on failure).
    [[nodiscard]] static std::optional<HostStack> create(
        MemoryArena& arena, std::uint32_t hint,
        std::uint32_t usable_bytes = kDefaultHostStackUsableBytes);

    // Releases the reservation.  Safe to call more than once.
    void release(MemoryArena& arena) noexcept;

    [[nodiscard]] HostStackSpec spec() const noexcept { return spec_; }
    [[nodiscard]] bool valid() const noexcept { return spec_.guard_ea != 0; }

    // Runs `entry(context)` on this arena stack with `thread` bound as the
    // active guest thread (ThreadActivation) for the duration of the call.
    // Synchronous: returns after the entry returns and the activation has been
    // restored.  Aborts on invalid state / platform failure.
    void run(ThreadCtx& thread, HostStackEntry entry, void* context);

private:
    MemoryArena* arena_ = nullptr;
    HostStackSpec spec_{};
};

}  // namespace age::runtime
