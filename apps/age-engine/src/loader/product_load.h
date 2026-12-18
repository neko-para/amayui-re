#pragma once

// Module 01 (loader), product image-load slice: read a real PE32 (x86) file,
// parse it (L0a), collect Entry/Export roots (L0b), and map it at its fixed
// ImageBase into the 04 Arena (L1). This is the product path over the same
// L0a/L0b/L1 primitives used by the existing pe/roots/image-map probes; it is
// not a second parser, root collector, mapper, page table, or VA manager.
//
// This slice deliberately does not implement or imply: a module table /
// ModuleRecord / ModuleManifest / ModuleScope, module-id or root-owner
// allocation/normalization, IAT plan/materialization or import binding,
// relocation, AGERC/dynamic-module policy, startup wrapping, PEB/segments,
// entry/DllMain/WinMain execution, function discovery, ABI derivation,
// FunctionTable/02 registration, or a 03 invoker/codegen. No function is
// executed and the mapped bytes are not a claim that WinMain can run.
//
// Failure semantics: `*out` is written only after file read+parse, root
// collection, and fixed-base mapping all succeed. On failure `*out` is left
// unchanged and no image range/pages remain from this call (root collection
// runs before the Arena mutation; `map_pe_image` rolls back its own reserved
// range on a later failure). No alternate base/relocation is tried. The parsed
// image is owned by `LoadedModule`; the mapped range is owned by the
// caller/Arena until `Arena::releaseRegion(map.base)` (this API does not own
// the Arena and never auto-releases the mapping).
//
// SHA-256 is computed/recorded by the L0a parser but is not checked against a
// pin or any expected value here (no pin/forced verification in this slice).

#include <memory>
#include <string>
#include <vector>

#include "age/contracts/module.h"
#include "age/contracts/types.h"
#include "loader/image_map.h"
#include "loader/pe_image.h"
#include "memory/arena.h"

namespace age::engine::loader {

// Successful product image load: the parsed PE (owned), the fixed-base mapping
// descriptor, and PE Entry/Export roots. `image` owns the bytes and export
// names; each ModuleFnDesc::export_name in `roots` points into
// `image->exports` and is valid only while this LoadedModule is alive. Moving a
// LoadedModule keeps the PeImage allocation stable, so the names stay valid.
//
// This is not a ModuleManifest and contains no ABI/guest_fn32/module-table/
// IAT/scope fields. `map.module` and every root's module_id/owner are copied
// from the caller-supplied values; this slice assigns no module/owner ids.
struct LoadedModule {
    std::unique_ptr<PeImage> image;
    ImageMap map;
    std::vector<ModuleFnDesc> roots;

    LoadedModule() = default;
    ~LoadedModule() = default;
    LoadedModule(LoadedModule&&) noexcept = default;
    LoadedModule& operator=(LoadedModule&&) noexcept = default;
    LoadedModule(const LoadedModule&) = delete;
    LoadedModule& operator=(const LoadedModule&) = delete;
};

// Load one guest PE image into `arena` at its fixed PE ImageBase.
//
// `path` is a UTF-8 path to the read-only PE file. `module_id` and `owner` are
// written verbatim to the mapping descriptor and root descriptors (this slice
// does not allocate or validate module ids/root owners). `out` must be
// default-constructed/empty (no image, map, or roots); it is left untouched on
// failure. `error` may be null.
//
// Stages, in order:
//   1. L0a read+parse (file/PE/sections/imports/exports/entry validation).
//   2. L0b Entry/Export root collection (entry first, exports in PE order,
//      one root per EA; Entry wins over an export at the same EA).
//   3. L1 fixed-base mapping (reserve/commit headers+sections+BSS/tail and
//      apply guest page protection metadata through the existing Arena; no
//      IAT/reloc application).
//
// Returns true and fills `*out` only when all stages succeed. Returns false,
// writes a non-empty staged reason to `*error`, and leaves `*out` unchanged
// otherwise. Null `out` is rejected; a non-empty `*out` is rejected rather
// than silently overwriting (release its mapping first).
bool load_module(mem::Arena& arena, const std::string& path, ModuleId module_id,
                 RootOwnerId owner, LoadedModule* out, std::string* error);

}  // namespace age::engine::loader
