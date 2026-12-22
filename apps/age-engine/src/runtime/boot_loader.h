#pragma once

// M0 boot loader: fixed-base PE image mapping and the minimal guest TEB/PEB.
//
// Mapping uses the existing MemoryArena::map_image_section API (headers and
// all sections at the PE's fixed image_base; BSS/tail zero-filled; per-page
// protection merged with max(ReadOnly, ReadWrite) and mapped in contiguous
// runs).  No relocation is applied: a DYNAMIC_BASE image is rejected loudly.

#include <cstdint>
#include <string>

#include "loader/pe_image.h"
#include "runtime/address_layout.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"

namespace age::engine::boot {

// Fixed guest layout.  All values come from runtime/address_layout.h so the
// boot loader, the arena host stack and MemoryArena's automatic allocator
// share one non-overlapping definition.
inline constexpr std::uint32_t kGuestImageBase = runtime::layout::kImageBase;
inline constexpr std::uint32_t kGuestHeapBase = runtime::layout::kGuestHeapBase;
inline constexpr std::uint32_t kGuestHeapSize = runtime::layout::kGuestHeapSize;
inline constexpr std::uint32_t kGuestTebEa = runtime::layout::kTebEa;
inline constexpr std::uint32_t kGuestPebEa = runtime::layout::kPebEa;
inline constexpr std::uint32_t kGuestTlsArrayEa = runtime::layout::kTlsArrayEa;
inline constexpr std::uint32_t kGuestGsEa = runtime::layout::kGsEa;
inline constexpr std::uint32_t kHostStackHint = runtime::layout::kHostStackHint;

// Guest x86 TEB field offsets (public x86 TEB layout; not the host x64 TEB).
inline constexpr std::uint32_t kTebExceptionList = 0x00u;
inline constexpr std::uint32_t kTebStackBase = 0x04u;
inline constexpr std::uint32_t kTebStackLimit = 0x08u;
inline constexpr std::uint32_t kTebSelf = 0x18u;
inline constexpr std::uint32_t kTebClientIdProcess = 0x20u;
inline constexpr std::uint32_t kTebClientIdThread = 0x24u;
inline constexpr std::uint32_t kTebTlsPointer = 0x2Cu;
inline constexpr std::uint32_t kTebPeb = 0x30u;
inline constexpr std::uint32_t kTebLastError = 0x34u;
inline constexpr std::uint32_t kTebDeallocationStack = 0xE0Cu;
inline constexpr std::uint32_t kTebGuaranteedStackBytes = 0xF78u;

struct MappedPeImage {
    std::uint32_t image_base = 0;
    std::uint32_t entry_ea = 0;
    std::uint32_t entry_rva = 0;
    std::uint32_t size_of_image = 0;
    std::uint32_t size_of_headers = 0;
};

struct GuestTebInit {
    std::uint32_t teb_ea = 0;
    std::uint32_t peb_ea = 0;
    std::uint32_t tls_array_ea = 0;
    std::uint32_t gs_ea = 0;
};

// Maps PE headers + every section into the arena at image.image_base.
// Rejects (without mapping anything): non-PE32/x86 input, missing/odd image
// base, DYNAMIC_BASE (no relocation is implemented), static TLS, DLL images,
// and any range that does not fit the 32-bit address space.
bool map_pe_image(const loader::PeImage& image, runtime::MemoryArena& memory,
                  MappedPeImage* out, std::string* error);

// Allocates and initializes the minimal guest TEB, PEB, TLS array and GS page
// at their fixed layout addresses, then binds `thread` to them (fs_base,
// gs_base, seh_chain_head, last_error).
bool initialize_guest_teb(runtime::MemoryArena& memory,
                          const MappedPeImage& image,
                          std::uint32_t stack_base_ea,
                          std::uint32_t stack_limit_ea,
                          std::uint32_t stack_guard_ea,
                          runtime::ThreadCtx& thread,
                          GuestTebInit* out, std::string* error);

}  // namespace age::engine::boot
