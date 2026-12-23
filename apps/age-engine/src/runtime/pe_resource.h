#pragma once

// Minimal mapped-PE resource reader (RT_RCDATA lookup by numeric id or name).
//
// The guest image is already mapped at its runtime base (layout::kImageBase);
// resource RVAs therefore translate directly to guest EAs as base + RVA
// without any section-table file-offset conversion.  Every directory, name,
// and payload read goes through MemoryArena's checked helpers, so a missing or
// uncommitted resource page fails closed instead of reading host memory.

#include <cstdint>
#include <string>
#include <vector>

namespace age::runtime {

class ProcessState;

struct PeResourceData {
    bool named = false;
    std::uint32_t id = 0;
    std::uint32_t language = 0;
    std::uint32_t data_rva = 0;
    std::vector<std::uint8_t> bytes;
};

// Reads resource `type` (e.g. 10 = RT_RCDATA) from the PE image mapped at
// `image_base`.  When `name` is null, `id` selects the resource by numeric id;
// otherwise the resource is selected by its case-insensitive ANSI name.
// Returns false and fills `error` (when non-null) on any malformed or missing
// header/directory/data.  `out` is reset before any work.
bool read_mapped_pe_resource(ProcessState& process, std::uint32_t image_base,
                             std::uint16_t type, std::uint32_t id,
                             const char* name, PeResourceData* out,
                             std::string* error);

}  // namespace age::runtime
