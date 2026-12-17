#pragma once

// Module 01 (loader), slice L1: map a validated PE32 (x86) image at its fixed
// ImageBase into the module 04 arena (headers, sections, BSS/tail zeros).
// Design 01 §2.2 (fixed base, PE header bytes, header preservation), §3.2
// (mapping content, permissions, no half-loaded image), §8.4 L1; design 04
// §3.1/§3.2/§3.3/§3.9 and S1 (Arena reserveRegion/commit/protect).
//
// This slice deliberately does not implement: root/module registration, the
// module table, IAT materialization or import binding, relocation, pinning,
// startup wrapping, threads, or function discovery. It never parses or applies
// .reloc and never writes IAT slots (file IAT values stay as mapped).
//
// Failure semantics: all input validation runs before the Arena is touched.
// A failed validation leaves the Arena and `*out` unchanged. If the fixed
// range is reserved and a later step (commit/write/protect) fails, the
// reserved range is released on a best-effort basis; a release failure is
// reported in `*error` and is never hidden. No alternate base is tried and no
// relocation is performed: the map either succeeds exactly at
// `image.image_base` or fails.
//
// Ownership: the mapped range is owned by the Arena (and the caller) until
// released with `Arena::releaseRegion(image.image_base)`. `ImageMap` is a
// value describing the mapping and does not own the range or keep the Arena
// alive. No host pointer is exposed in `ImageMap`; host-side verification
// uses `Arena::host(base)`.

#include <string>

#include "age/contracts/types.h"
#include "loader/pe_image.h"
#include "memory/arena.h"

namespace age::engine::loader {

// Successful fixed-base mapping descriptor (design 01 §3.1 guest values stay
// 32-bit). `base` is the guest EA of the fixed ImageBase; `size` is
// SizeOfImage.
struct ImageMap {
    guest_ea base = 0;
    u32 size = 0;
    ModuleId module = 0;
};

// Map `image` at its fixed ImageBase into `arena`.
//
// Validation (all before any Arena mutation): PE32/x86; non-zero page-aligned
// ImageBase; non-zero SizeOfImage/SizeOfHeaders; mapping range inside the 04
// user window and the 32-bit guest space; headers within the file and within
// SizeOfImage; every section's virtual span inside SizeOfImage; section virtual
// ranges neither overlap the PE headers nor each other; every non-empty raw
// range inside the file; mapped raw bytes are `min(SizeOfRawData, VirtualSize)`.
// TLS is already rejected by the L0a parser and is not handled here.
//
// Mapping order: reserve `[ImageBase, ImageBase + SizeOfImage)` with
// RegionKind::Image, fixed=true, fixedBase=ImageBase (alignment = guest page);
// commit the full range as writable with zero-new pages; copy the PE headers
// (`SizeOfHeaders`) and each section's `min(raw_size, vsize)` raw bytes; BSS
// and all tail/gap bytes remain zero (already zeroed by commit); then apply
// page protection metadata: executable or read-only content (headers,
// executable sections, non-writable data) is `Prot::Read`, writable data
// sections are `Prot::ReadWrite`. Host pages are never mapped executable. This
// slice does not set the 04 `image_code` page flag (04 S1 has no setter; this
// is a not-done item, not an invariant) and does not claim a product permission
// model. PE headers/section headers/directories
// are copied verbatim; the L0a parser has already validated the directories.
//
// No IAT writes, no import binding, no relocation application, no root
// registration.
//
// Returns true on success and writes `*out`. On failure returns false, writes
// a non-empty reason to `*error` (if non-null), and leaves `*out` unchanged.
// `out` must not be null. `error` may be null.
bool map_pe_image(mem::Arena& arena, const PeImage& image, ModuleId module,
                  ImageMap* out, std::string* error);

}  // namespace age::engine::loader
