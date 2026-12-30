// CLI driver for Layer 1 vtable scan (stub).
//
// Usage: age_engine_vtable_scan <out_vtables_tsv> [<vtable_overrides_tsv>]

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "emit/codegen_ir_data.h"
#include "vtable/vtable_scan.h"

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: age_engine_vtable_scan <out_vtables_tsv> [<vtable_overrides_tsv>]\n";
        return 1;
    }

    const std::string out_path = argv[1];
    age::engine::vtable::VTableScanOptions opts;
    if (argc >= 3) {
        opts.overrides_path = argv[2];
    }

    const auto result = age::engine::vtable::run_vtable_scan(opts);
    if (!result.ok) {
        std::cerr << "vtable_scan error: " << result.error << "\n";
        return 1;
    }

    const fs::path p(out_path);
    if (p.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        if (ec) {
            std::cerr << "vtable_scan error: failed to create parent directory: "
                      << ec.message() << "\n";
            return 1;
        }
    }

    const std::string tsv = age::engine::codegen::emit::serialize_vtable_slots_tsv(result.slots);
    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "vtable_scan error: failed to write " << out_path << "\n";
        return 1;
    }
    out.write(tsv.data(), static_cast<std::streamsize>(tsv.size()));
    if (!out) {
        std::cerr << "vtable_scan error: short write to " << out_path << "\n";
        return 1;
    }

    std::cout << "vtable_scan: auto=" << result.auto_count
              << " overrides=" << result.override_count
              << " total=" << result.slots.size()
              << " -> " << out_path << "\n";
    return 0;
}
