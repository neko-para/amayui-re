// Standalone CLI driver for Unified Constraint Dataflow (v2.1).
//
// Usage:
//   age_engine_unified_dataflow_run --pe <path> --abi-dir <dir> --out-dir <dir> [--max-funcs <N>] [--max-iters <N>]
//
// Exports the 5 deterministic TSV tables:
//   regions.tsv, fields.tsv, fn_ptrs.tsv, abi_summary.tsv, diagnostics.tsv
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>

#include "dataflow/unified_export.h"
#include "dataflow/unified_extract.h"
#include "dataflow/unified_solver.h"
#include "loader/pe_image.h"

using namespace age::engine;
using namespace age::engine::dataflow::unified;

namespace {

bool write_text_file(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "error: failed to write %s\n", path.string().c_str());
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

void print_usage(const char* argv0) {
    std::fprintf(
        stderr,
        "Usage: %s --pe <path> --abi-dir <dir> --out-dir <dir> [--max-funcs <N>] [--max-iters <N>] [--allow-congruent-pe-data]\n",
        argv0);
}

}  // namespace

int main(int argc, char** argv) {
    std::string pe_path;
    std::string abi_dir;
    std::string out_dir;
    std::string dump_summaries_path;
    std::size_t max_funcs = 0;
    std::size_t max_iters = 0;
    bool allow_congruent_pe_data = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto next_val = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: missing value for %s\n", argv[i]);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--pe") {
            pe_path = next_val();
        } else if (arg == "--abi-dir") {
            abi_dir = next_val();
        } else if (arg == "--out-dir") {
            out_dir = next_val();
        } else if (arg == "--dump-summaries") {
            dump_summaries_path = next_val();
        } else if (arg == "--max-funcs") {
            max_funcs = static_cast<std::size_t>(std::strtoull(next_val().c_str(), nullptr, 10));
        } else if (arg == "--max-iters") {
            max_iters = static_cast<std::size_t>(std::strtoull(next_val().c_str(), nullptr, 10));
        } else if (arg == "--allow-congruent-pe-data") {
            allow_congruent_pe_data = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "error: unknown option %s\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (pe_path.empty() || abi_dir.empty() || out_dir.empty()) {
        print_usage(argv[0]);
        return 2;
    }

    const auto t0 = std::chrono::steady_clock::now();

    loader::PeImage image;
    std::string err;
    if (!loader::load_pe_file(pe_path, image, &err)) {
        std::fprintf(stderr, "error: failed to load PE %s: %s\n", pe_path.c_str(), err.c_str());
        return 1;
    }

    UnifiedProgram program;
    ExtractProgramOptions opts;
    opts.abi_dir = abi_dir;
    opts.max_funcs = max_funcs;
    ExtractProgramSummary ex_sum;
    if (!extract_program_from_pe(image, opts, program, &ex_sum, &err)) {
        std::fprintf(stderr, "error: extraction failed: %s\n", err.c_str());
        return 1;
    }

    const auto t1 = std::chrono::steady_clock::now();

    PeGlobalMemoryOracle oracle(image, ex_sum.code_entries);
    SolverConfig cfg;
    cfg.ignore_unbounded_for_pe_data = allow_congruent_pe_data;
    if (max_iters > 0) {
        cfg.max_worklist_iters = max_iters;
    } else {
        cfg.max_worklist_iters =
            std::max<std::size_t>(5000000, program.constraints.size() * 10);
    }
    if (ex_sum.code_entries.size() > cfg.max_fn_targets) {
        cfg.max_fn_targets = ex_sum.code_entries.size();
    }
    const SolverResult result = solve_unified(program, oracle, cfg);

    const auto t2 = std::chrono::steady_clock::now();

    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        std::fprintf(stderr, "error: cannot create out-dir %s: %s\n",
                     out_dir.c_str(), ec.message().c_str());
        return 1;
    }

    const std::filesystem::path od(out_dir);
    if (!write_text_file(od / "regions.tsv", export_regions_tsv(result)) ||
        !write_text_file(od / "fields.tsv", export_fields_tsv(result)) ||
        !write_text_file(od / "fn_ptrs.tsv", export_fn_ptrs_tsv(result)) ||
        !write_text_file(od / "abi_summary.tsv", export_abi_summary_tsv(result)) ||
        !write_text_file(od / "diagnostics.tsv", export_diagnostics_tsv(result))) {
        return 1;
    }
    if (!dump_summaries_path.empty()) {
        std::string text = "func_ea\tsummary\n";
        for (const auto& [ea, sum] : result.return_summaries) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "0x%08X", ea);
            text += buf;
            text.push_back('\t');
            text += format_return_summary(sum);
            text.push_back('\n');
        }
        if (!write_text_file(dump_summaries_path, text)) {
            return 1;
        }
    }

    const double extract_ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double solve_ms =
        std::chrono::duration<double, std::milli>(t2 - t1).count();

    std::map<std::string, std::size_t> diag_counts;
    for (const auto& d : result.diagnostics) {
        ++diag_counts[diagnostic_code_name(d.code)];
    }

    std::printf("unified_dataflow_run summary:\n");
    std::printf("  functions_loaded=%zu functions_extracted=%zu iat_preseeded=%zu\n",
                ex_sum.functions_loaded, ex_sum.functions_extracted,
                ex_sum.iat_slots_preseeded);
    std::printf("  blocks=%zu insns=%zu vars=%zu constraints=%zu switch_edges=%zu\n",
                ex_sum.total_blocks, ex_sum.total_insns, program.vars.size(),
                program.constraints.size(), ex_sum.total_switch_edges);
    std::printf("  converged=%s pass1_iters=%zu pass2_rounds=%zu pass2_iters=%zu\n",
                result.converged ? "true" : "false", result.pass1_iters,
                result.pass2_rounds, result.pass2_iters);
    std::printf("  regions=%zu call_sites=%zu func_abis=%zu written_global=%zu retracted=%zu\n",
                result.regions.size(), result.call_sites.size(),
                result.func_abis.size(), result.written_global_slots.size(),
                result.retracted_global_slots.size());
    std::printf("  diagnostics_total=%zu extract_ms=%.1f solve_ms=%.1f\n",
                result.diagnostics.size(), extract_ms, solve_ms);
    for (const auto& [code, cnt] : diag_counts) {
        std::printf("    diag %-26s %zu\n", code.c_str(), cnt);
    }
    return 0;
}
