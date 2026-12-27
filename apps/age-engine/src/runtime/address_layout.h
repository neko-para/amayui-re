#pragma once

// Single source of truth for the 32-bit guest address layout shared by the
// boot loader, the arena host stack, and MemoryArena's automatic allocator.
//
//   0x00400000 .. 0x10000000   PE image (fixed ImageBase 0x00400000)
//   0x10000000 .. 0x10200000   AGERC.DLL guest module image (reserved slot)
//   0x10200000 .. 0x20000000   free classic-DLL module base area
//   0x20000000 .. 0x70000000   dynamic window: virtual_alloc(0) window
//     0x28000000 .. 0x38000000 GuestHeap carve-out inside the dynamic window
//   0x7E000000 .. 0x7E800000   main-thread arena host stack (guard + usable)
//   0x7E900000 .. 0x7E940000   COM vtable method thunk handles (opaque tokens)
//   0x7FFDC000 .. 0x7FFE0000   TEB / PEB / TLS array / GS pages
//
// Only the dynamic window is used for hint == 0 automatic placement.  The
// stack and system pages are allocated with explicit hints at fixed addresses
// outside it.  Named ranges are disjoint except that the GuestHeap is an
// explicit reservation inside the dynamic window; the automatic allocator
// skips already-reserved regions.

#include <cstdint>

namespace age::runtime::layout {

inline constexpr std::uint32_t kPageSize = 0x1000u;

// PE image: AGE.EXE is linked at 0x00400000 and may occupy everything up to
// the dedicated AGERC.DLL slot at 0x10000000.
inline constexpr std::uint32_t kImageBase = 0x00400000u;
inline constexpr std::uint32_t kImageRegionEnd = 0x10000000u;

// Dynamic window used by MemoryArena::virtual_alloc(hint = 0, ...) automatic
// placement.  The GuestHeap is an explicit reservation inside this window.
inline constexpr std::uint32_t kDynamicBase = 0x20000000u;
inline constexpr std::uint32_t kDynamicEnd = 0x70000000u;

// 256 MiB: [0x28000000, 0x38000000), an explicit carve-out inside the dynamic
// window.  Boot reserves it before any automatic allocation, so hint-0
// placement starts at kDynamicBase.
inline constexpr std::uint32_t kGuestHeapBase = 0x28000000u;
inline constexpr std::uint32_t kGuestHeapSize = 0x10000000u;

// AGERC.DLL is loaded as a real guest module on demand.  Its PE ImageBase is
// 0x10000000 and age-engine does not apply relocations, so the runtime
// reserves that address as the module's dedicated slot: above the main image
// region and below the dynamic window, leaving [kAgercEnd, kDynamicBase) for
// other classic DLL modules.  The actual image is at most ~0x1AC000 bytes;
// 2 MiB leaves page-aligned slack.  This is an opaque module handle range,
// never part of the hint-0 allocator.
inline constexpr std::uint32_t kAgercBase = 0x10000000u;
inline constexpr std::uint32_t kAgercSize = 0x00200000u;
inline constexpr std::uint32_t kAgercEnd = kAgercBase + kAgercSize;

// Win32-style high-user arena stack for the main guest thread.
inline constexpr std::uint32_t kHostStackHint = 0x7E000000u;
inline constexpr std::uint32_t kHostStackUsableBytes = 4u * 1024u * 1024u;
// 4 MiB usable plus at most one 16 KiB host OS guard page.
inline constexpr std::uint32_t kHostStackRegionEnd = 0x7E800000u;

// Arena-backed host stack for the winmm timer callback guest thread.  The
// callback runs on a dedicated host thread (WinmmTimerService) whose guest
// code takes the address of frame locals (rt::addr32) and therefore needs its
// host stack inside the 4 GiB guest arena.  Fixed hint so the layout is
// deterministic; the region lies between the dynamic window and the main
// thread stack.
inline constexpr std::uint32_t kWinmmStackHint = 0x7D000000u;
inline constexpr std::uint32_t kWinmmStackUsableBytes = 4u * 1024u * 1024u;
// 4 MiB usable plus at most one 16 KiB host OS guard page.
inline constexpr std::uint32_t kWinmmStackRegionEnd = 0x7D800000u;

// COM vtable method thunk handles: opaque 32-bit code-pointer-shaped tokens
// decoded back to a generated flat boundary wrapper by rt::resolve_fn<Fn>.
// Never dereferenced as guest memory.
inline constexpr std::uint32_t kComThunkBase = 0x7E900000u;
inline constexpr std::uint32_t kComThunkStride = 16u;      // power of two
inline constexpr std::uint32_t kComThunkCapacity = 0x4000u;  // 16384 methods
inline constexpr std::uint32_t kComThunkEnd =
    kComThunkBase + kComThunkCapacity * kComThunkStride;   // 0x7E940000

// Win32-style system structure pages (TEB 0x7FFDE000, PEB 0x7FFDF000).
inline constexpr std::uint32_t kSystemRegionBase = 0x7FF00000u;
inline constexpr std::uint32_t kSystemRegionEnd = 0x7FFE0000u;
inline constexpr std::uint32_t kTebEa = 0x7FFDE000u;
inline constexpr std::uint32_t kPebEa = 0x7FFDF000u;
inline constexpr std::uint32_t kTlsArrayEa = 0x7FFDD000u;
inline constexpr std::uint32_t kGsEa = 0x7FFDC000u;

// Dynamic GetProcAddress shim handles: one opaque code-pointer-shaped value per
// registered dynamic export.  These addresses are never dereferenced as guest
// memory; they are decoded back to a table index by rt::resolve_fn<Fn>.
inline constexpr std::uint32_t kDynamicShimBase = 0x7FFE0000u;
inline constexpr std::uint32_t kDynamicShimStride = 16u;  // power of two
inline constexpr std::uint32_t kDynamicShimCapacity = 0x2000u;  // 8192 exports
inline constexpr std::uint32_t kDynamicShimEnd =
    kDynamicShimBase + kDynamicShimCapacity * kDynamicShimStride;

[[nodiscard]] constexpr bool ranges_overlap(std::uint32_t a_begin,
                                            std::uint32_t a_end,
                                            std::uint32_t b_begin,
                                            std::uint32_t b_end) noexcept {
    return a_begin < b_end && b_begin < a_end;
}

static_assert(kImageBase < kImageRegionEnd);
static_assert(kImageRegionEnd <= kAgercBase);
static_assert(kAgercBase < kAgercEnd);
static_assert(kAgercEnd <= kDynamicBase);
static_assert(kDynamicBase < kDynamicEnd);
static_assert(kDynamicBase <= kGuestHeapBase);
static_assert(kGuestHeapBase < kDynamicEnd);
static_assert(static_cast<std::uint64_t>(kGuestHeapBase) + kGuestHeapSize <=
              kDynamicEnd);
static_assert(static_cast<std::uint64_t>(kGuestHeapBase) + kGuestHeapSize <=
              (std::uint64_t{1} << 32));
static_assert(!ranges_overlap(kImageBase, kImageRegionEnd, kAgercBase,
                              kAgercEnd));
static_assert(!ranges_overlap(kAgercBase, kAgercEnd, kDynamicBase,
                              kDynamicEnd));
static_assert(!ranges_overlap(kAgercBase, kAgercEnd, kGuestHeapBase,
                              kGuestHeapBase + kGuestHeapSize));
static_assert(!ranges_overlap(kImageBase, kImageRegionEnd, kDynamicBase,
                              kDynamicEnd));
static_assert(!ranges_overlap(kImageBase, kImageRegionEnd, kGuestHeapBase,
                              kGuestHeapBase + kGuestHeapSize));
static_assert(kDynamicEnd <= kHostStackHint);
static_assert(kAgercEnd <= kHostStackHint);
static_assert(kDynamicEnd <= kWinmmStackHint);
static_assert(kWinmmStackHint + kWinmmStackUsableBytes < kWinmmStackRegionEnd);
static_assert(kWinmmStackRegionEnd <= kHostStackHint);
static_assert(!ranges_overlap(kAgercBase, kAgercEnd, kHostStackHint,
                              kHostStackRegionEnd));
static_assert(kHostStackHint + kHostStackUsableBytes < kHostStackRegionEnd);
static_assert(kHostStackRegionEnd <= kComThunkBase);
static_assert(kComThunkEnd <= kSystemRegionBase);
static_assert(kHostStackRegionEnd <= kSystemRegionBase);
static_assert(kSystemRegionBase <= kGsEa);
static_assert(kGsEa + kPageSize <= kTlsArrayEa);
static_assert(kTlsArrayEa + kPageSize <= kTebEa);
static_assert(kTebEa + kPageSize <= kPebEa);
static_assert(kPebEa + kPageSize <= kSystemRegionEnd);
static_assert(kSystemRegionEnd <= kDynamicShimBase);
static_assert(kDynamicShimEnd <= 0x80000000u);
static_assert((kDynamicShimStride & (kDynamicShimStride - 1u)) == 0u);
static_assert((kDynamicShimBase & (kDynamicShimStride - 1u)) == 0u);
static_assert((kComThunkStride & (kComThunkStride - 1u)) == 0u);
static_assert((kComThunkBase & (kComThunkStride - 1u)) == 0u);

}  // namespace age::runtime::layout
