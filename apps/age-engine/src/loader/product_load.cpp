#include "loader/product_load.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "loader/module_roots.h"

namespace age::engine::loader {
namespace {

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

bool output_is_empty(const LoadedModule& out) {
    return out.image == nullptr && out.map.base == 0 && out.map.size == 0 &&
           out.map.module == 0 && out.roots.empty();
}

}  // namespace

bool load_module(mem::Arena& arena, const std::string& path, ModuleId module_id,
                 RootOwnerId owner, LoadedModule* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "load_module: output pointer is null");
    }
    if (!output_is_empty(*out)) {
        return fail(error, "load_module: output must be empty; release the previous "
                           "mapping before loading another module");
    }
    if (path.empty()) {
        return fail(error, "load_module: PE path is empty");
    }

    // Stage 1: L0a read/parse into the object that will own the parsed image.
    std::unique_ptr<PeImage> parsed = std::make_unique<PeImage>();
    std::string detail;
    if (!load_pe_file(path, *parsed, &detail)) {
        return fail(error, "load_module: read/parse '" + path + "' failed: " + detail);
    }

    // Stage 2: L0b roots, before any Arena mutation. A root failure therefore
    // leaves no image range behind and `*out` untouched.
    std::vector<ModuleFnDesc> roots;
    if (!collect_pe_roots(*parsed, module_id, owner, &roots, &detail)) {
        return fail(error, "load_module: root collection for '" + path + "' failed: " +
                               detail);
    }

    // Stage 3: L1 fixed-base mapping through the existing 04 Arena primitives.
    // map_pe_image leaves no range on its own validation failure and rolls
    // back a reserved range on a later failure; no fallback base is used.
    ImageMap map;
    if (!map_pe_image(arena, *parsed, module_id, &map, &detail)) {
        return fail(error, "load_module: image mapping for '" + path + "' failed: " +
                               detail);
    }

    // Commit the result only after every stage succeeded. These moves are
    // non-throwing and keep the PeImage allocation stable, so root export_name
    // pointers remain valid after `*out` takes ownership.
    out->image = std::move(parsed);
    out->map = map;
    out->roots = std::move(roots);
    return true;
}

}  // namespace age::engine::loader
