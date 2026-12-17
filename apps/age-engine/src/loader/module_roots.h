#pragma once

// Module 01 (loader), slice L0b: PE entry/export roots -> ModuleFnDesc.
// Design 01 §2.4 (export roots), §3.1 (ModuleKind/ExportDesc/FunctionRoot/
// ModuleFnDesc mapping and root priority), §8.4 L0; design 02 §4.1
// (ModuleFnDesc fields); plan §1.3, §2.2, §3 B1, §6.2.
//
// This slice only derives the PE entry and PE export roots of one already
// parsed module. It does not build a ModuleManifest, evaluate ModuleScope,
// discover InitTable/AtexitTarget/OtherAddressTaken roots, allocate guest_fn32,
// derive ABI, register functions, map the image, plan/materialize IAT slots,
// pin files, or implement the runtime loader.

#include <string>
#include <vector>

#include "age/contracts/module.h"
#include "loader/pe_image.h"

namespace age::engine::loader {

// Collect the roots that this slice can derive from a parsed PE image:
//
//  - Entry: a non-DLL PE entry (image.entry_rva != 0) becomes
//    RootKind::Entry. A DLL PE entry becomes RootKind::DllEntry. Entry roots
//    have export_name = nullptr, has_ordinal = false, ordinal = 0, and
//    rva = entry_rva.
//  - Export: one RootKind::Export root per `image.exports` entry, in
//    `image.exports` order. ea = image_base + rva, rva = export rva,
//    export_name points into the corresponding `image.exports[i].name`
//    (nullptr for an unnamed export), has_ordinal = true, and
//    ordinal = export ordinal.
//  - An entry-less DLL with no exports (the only entry-less shape the L0a
//    parser accepts) yields no entry root. An entry-less executable, or a
//    module with exports but no entry point, is rejected.
//
// One root per guest EA. Root priority (design 01 §3.1) is
// Entry > DllEntry > Export > InitTable/AtexitTarget > OtherAddressTaken;
// this slice only produces Entry/DllEntry/Export, and the entry root is
// emitted before exports, so an entry wins over an export at the same EA.
// When two exports have the same EA, the first in `image.exports` order wins
// (general per-EA deduplication; no per-export or per-EA special cases).
//
// Failure semantics: on any inconsistency the function returns false, writes
// a reason to `*error` (if non-null), and leaves `*out` empty (no partial
// root list, no silently skipped root). `image_base + rva` is checked against
// the 32-bit guest space so `ea == image_base + rva` always holds for every
// returned descriptor.
//
// Lifetime: `ModuleFnDesc::export_name` is non-owning, so every returned
// descriptor's `export_name` points into `image.exports`. `image` (including
// its `exports` vector) must outlive the returned descriptors; if the caller
// registers roots after `image` is gone, it must copy the name first.
//
// `module_id` is the 01 module id and `owner` is the 01 root owner; both are
// stored verbatim in every descriptor (this slice uses one root owner for the
// PE entry and the exports).
//
// Null `error` is allowed. `out` must not be null.
bool collect_pe_roots(const PeImage& image, ModuleId module_id, RootOwnerId owner,
                      std::vector<ModuleFnDesc>* out, std::string* error);

}  // namespace age::engine::loader
