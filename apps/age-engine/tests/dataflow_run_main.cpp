// CLI driver for Layer 2 indirect dataflow analysis (stub).
//
// Usage:
//   age_engine_dataflow_run <out_dir> [<vtables_tsv>] [<dataflow_overrides_tsv>] [<prev_derived_facts_tsv>]

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "dataflow/indirect_dataflow.h"
#include "emit/codegen_ir_data.h"

namespace fs = std::filesystem;

namespace {

bool write_file_text(const fs::path& path, const std::string& content, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "failed to write " + path.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) {
        error = "short write to " + path.string();
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 5) {
        std::cerr << "Usage: age_engine_dataflow_run <out_dir> "
                  << "[<vtables_tsv>] [<dataflow_overrides_tsv>] [<prev_derived_facts_tsv>]\n";
        return 1;
    }

    const fs::path out_dir(argv[1]);
    age::engine::dataflow::DataflowOptions opts;
    if (argc >= 3) opts.vtables_path = argv[2];
    if (argc >= 4) opts.overrides_path = argv[3];
    if (argc >= 5) opts.derived_facts_path = argv[4];

    const auto result = age::engine::dataflow::run_dataflow_pass(opts);
    if (!result.ok) {
        std::cerr << "dataflow_run error: " << result.error << "\n";
        return 1;
    }

    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (ec) {
        std::cerr << "dataflow_run error: failed to create output directory: "
                  << ec.message() << "\n";
        return 1;
    }

    const fs::path targets_path = out_dir / "dataflow_targets.auto.tsv";
    const fs::path derived_path = out_dir / "derived_facts.auto.tsv";

    std::string err;
    if (!write_file_text(
            targets_path,
            age::engine::codegen::emit::serialize_dataflow_facts_tsv(result.dataflow_targets),
            err) ||
        !write_file_text(
            derived_path,
            age::engine::codegen::emit::serialize_dataflow_facts_tsv(result.derived_facts),
            err)) {
        std::cerr << "dataflow_run error: " << err << "\n";
        return 1;
    }

    std::cout << "dataflow_run: vtables=" << result.vtable_slot_count
              << " prev_derived=" << result.prev_derived_count
              << " overrides=" << result.override_count
              << " targets=" << result.dataflow_targets.size()
              << " derived=" << result.derived_facts.size()
              << " -> " << out_dir.string() << "\n";
    return 0;
}
