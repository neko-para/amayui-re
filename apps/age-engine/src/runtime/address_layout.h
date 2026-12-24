#pragma once

// Single source of truth for the 32-bit guest address layout shared by the
// boot loader, the arena host stack, and MemoryArena's automatic allocator.
//
//   0x00400000 .. 0x10000000   PE image (fixed ImageBase 0x00400000)
//   0x10000000 .. 0x70000000   dynamic window: GuestHeap + virtual_alloc(0)
//   0x7E000000 .. 0x7E800000   main-thread arena host stack (guard + usable)
//   0x7E900000 .. 0x7E940000   COM vtable method thunk handles (opaque tokens)
//   0x7FFDC000 .. 0x7FFE0000   TEB / PEB / TLS array / GS pages
//   0x78000000 .. 0x78200000   AGERC.DLL guest module image (reserved slot)
//
// Only the dynamic window is used for hint == 0 automatic placement.  The
// stack and system pages are allocated with explicit hints at fixed addresses
// outside it.  Ranges must never overlap.

#include <cstdint>

namespace age::runtime::layout {

inline constexpr std::uint32_t kPageSize = 0x1000u;

// PE image: AGE.EXE is linked at 0x00400000 and may occupy everything up to
// the dynamic window.
inline constexpr std::uint32_t kImageBase = 0x00400000u;
inline constexpr std::uint32_t kImageRegionEnd = 0x10000000u;

// Dynamic window used by the GuestHeap reservation and by
// MemoryArena::virtual_alloc(hint = 0, ...) automatic placement.
inline constexpr std::uint32_t kDynamicBase = 0x10000000u;
inline constexpr std::uint32_t kDynamicEnd = 0x70000000u;

inline constexpr std::uint32_t kGuestHeapBase = kDynamicBase;
// 256 MiB: [0x10000000, 0x20000000), inside the dynamic window.
inline constexpr std::uint32_t kGuestHeapSize = 0x10000000u;

// AGERC.DLL is loaded as a real guest module on demand.  Its PE ImageBase is
// 0x10000000, which collides with kGuestHeapBase, and age-engine does not
// apply relocations; the runtime therefore owns a dedicated non-overlapping
// slot in the free gap between the dynamic window and the host stack.  The
// actual image is at most ~0x1AC000 bytes; 2 MiB leaves page-aligned slack.
// This is an opaque module handle range, never part of the hint-0 allocator.
inline constexpr std::uint32_t kAgercBase = 0x78000000u;
inline constexpr std::uint32_t kAgercSize = 0x00200000u;
inline constexpr std::uint32_t kAgercEnd = kAgercBase + kAgercSize;

// Win32-style high-user arena stack for the main guest thread.
inline constexpr std::uint32_t kHostStackHint = 0x7E000000u;
inline constexpr std::uint32_t kHostStackUsableBytes = 4u * 1024u * 1024u;
// 4 MiB usable plus at most one 16 KiB host OS guard page.
inline constexpr std::uint32_t kHostStackRegionEnd = 0x7E800000u;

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
static_assert(kImageRegionEnd <= kDynamicBase);
static_assert(kDynamicBase < kDynamicEnd);
static_assert(kDynamicEnd <= kHostStackHint);
static_assert(kDynamicEnd <= kAgercBase);
static_assert(kAgercBase < kAgercEnd);
static_assert(kAgercEnd <= kHostStackHint);
static_assert(!ranges_overlap(kDynamicBase, kDynamicEnd, kAgercBase, kAgercEnd));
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
