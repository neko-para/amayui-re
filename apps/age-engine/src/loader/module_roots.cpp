#include "loader/module_roots.h"

#include <cstdio>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace age::engine::loader {
namespace {

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
    return buffer;
}

std::string export_label(const ExportDesc& export_desc) {
    if (export_desc.name.empty()) {
        return "export ordinal " + std::to_string(export_desc.ordinal) + " (unnamed)";
    }
    return "export '" + export_desc.name + "' (ordinal " +
           std::to_string(export_desc.ordinal) + ")";
}

// ea = image_base + rva must fit the 32-bit guest space.
bool check_ea(const PeImage& image, u32 rva, const std::string& label, u32* ea,
              std::string* error) {
    const u64 ea64 = static_cast<u64>(image.image_base) + rva;
    if (ea64 > 0xFFFFFFFFull) {
        return fail(error, label + " RVA " + hex32(rva) + " plus image base " +
                               hex32(image.image_base) + " exceeds the 32-bit guest space");
    }
    *ea = static_cast<u32>(ea64);
    return true;
}

}  // namespace

bool collect_pe_roots(const PeImage& image, ModuleId module_id, RootOwnerId owner,
                      std::vector<ModuleFnDesc>* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "root output pointer is null");
    }
    out->clear();

    // The L0a parser enforces the same shapes. A manually built PeImage that
    // violates them is rejected here rather than producing a fabricated entry
    // root or silently omitting one.
    if (image.entry_rva == 0) {
        if (!image.exports.empty()) {
            return fail(error, "module has exports but no entry point "
                               "(AddressOfEntryPoint is 0); cannot collect roots");
        }
        if (!image.is_dll) {
            return fail(error, "executable image has no entry point "
                               "(AddressOfEntryPoint is 0); cannot collect roots");
        }
    }

    std::vector<ModuleFnDesc> roots;
    std::unordered_set<u32> seen_eas;
    roots.reserve(1 + image.exports.size());

    if (image.entry_rva != 0) {
        u32 ea = 0;
        if (!check_ea(image, image.entry_rva,
                      image.is_dll ? "DLL entry" : "PE entry", &ea, error)) {
            return false;
        }
        ModuleFnDesc desc{};
        desc.ea = ea;
        desc.module_id = module_id;
        desc.root_kind = image.is_dll ? RootKind::DllEntry : RootKind::Entry;
        desc.export_name = nullptr;
        desc.ordinal = 0;
        desc.has_ordinal = false;
        desc.owner = owner;
        desc.rva = image.entry_rva;
        roots.push_back(desc);
        seen_eas.insert(ea);
    }

    for (const ExportDesc& export_desc : image.exports) {
        const std::string label = export_label(export_desc);
        if (export_desc.forwarder) {
            return fail(error, label + " is a forwarder; forwarders are not supported");
        }
        if (export_desc.rva == 0) {
            return fail(error, label + " has RVA 0");
        }
        u32 ea = 0;
        if (!check_ea(image, export_desc.rva, label, &ea, error)) {
            return false;
        }
        // Duplicate export alias/same RVA: keep the first export in
        // `image.exports` order; the entry root was already emitted above.
        if (!seen_eas.insert(ea).second) {
            continue;
        }
        ModuleFnDesc desc{};
        desc.ea = ea;
        desc.module_id = module_id;
        desc.root_kind = RootKind::Export;
        desc.export_name = export_desc.name.empty() ? nullptr : export_desc.name.c_str();
        desc.ordinal = export_desc.ordinal;
        desc.has_ordinal = true;
        desc.owner = owner;
        desc.rva = export_desc.rva;
        roots.push_back(desc);
    }

    *out = std::move(roots);
    return true;
}

}  // namespace age::engine::loader
