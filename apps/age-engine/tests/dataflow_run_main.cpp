// CLI driver for Layer 2 indirect dataflow analysis.
//
// Usage:
//   age_engine_dataflow_run <out_dir> [<vtables_tsv>] [<dataflow_overrides_tsv>] [<prev_derived_facts_tsv>]
//                           [<pe_path>] [<entries_tsv>] [<group_ranges_tsv>]

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "analysis/cfg.h"
#include "analysis/classify_result.h"
#include "dataflow/fn_dataflow.h"
#include "dataflow/indirect_dataflow.h"
#include "dataflow/type_lattice.h"
#include "emit/codegen_ir_data.h"
#include "loader/pe_image.h"

namespace fs = std::filesystem;

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u8;
using age::engine::codegen::Cfg;
using age::engine::codegen::CfgDiagnosticForms;
using age::engine::codegen::ClassifyResult;
using age::engine::codegen::DecodedInsn;
using age::engine::codegen::InsnEffects;
using age::engine::dataflow::DataflowWarning;
using age::engine::dataflow::FnDataflowInput;
using age::engine::dataflow::Type;
using age::engine::dataflow::TypeId;
using age::engine::dataflow::WarningKind;
using age::engine::dataflow::analyze_function_dataflow;
using age::engine::dataflow::serialize_dataflow_warnings_tsv;
using age::engine::dataflow::serialize_types_tsv;
using age::engine::dataflow::warning_kind_name;
using age::engine::loader::PeImage;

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

bool should_load(const std::string& path) noexcept {
    return !path.empty() && path != "-";
}

bool parse_hex_ea(const std::string& s, guest_ea& out) {
    if (s.empty() || s == "-") {
        return false;
    }
    const char* p = s.c_str();
    char* end = nullptr;
    const unsigned long val = std::strtoul(p, &end, 16);
    if (end == p || *end != '\0') {
        return false;
    }
    out = static_cast<guest_ea>(val);
    return true;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (start <= line.size()) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    if (!fields.empty() && !fields.back().empty() && fields.back().back() == '\r') {
        fields.back().pop_back();
    }
    return fields;
}

bool load_entries_tsv(const std::string& path, std::set<guest_ea>& all_entries,
                      std::vector<guest_ea>& func_entries, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "failed to open entries TSV: " + path;
        return false;
    }
    std::string line;
    bool first = true;
    std::set<guest_ea> func_set;
    while (std::getline(in, line)) {
        if (first) {
            first = false;
            if (line.rfind("ea\t", 0) == 0) {
                continue;
            }
        }
        if (line.empty()) continue;
        const auto cols = split_tabs(line);
        if (cols.empty()) continue;
        guest_ea ea = 0;
        if (parse_hex_ea(cols[0], ea)) {
            all_entries.insert(ea);
            if (cols.size() >= 2 && cols[1] == "func") {
                func_set.insert(ea);
            }
        }
    }
    func_entries.assign(func_set.begin(), func_set.end());
    return true;
}

std::string serialize_types_ini(const std::vector<std::pair<guest_ea, Type>>& records) {
    std::string out;
    char buf[64];
    for (const auto& [func_ea, rec] : records) {
        if (rec.kind != age::engine::dataflow::TypeKind::Record || rec.fields.empty()) {
            continue;
        }
        std::snprintf(buf, sizeof(buf), "[fn_%08X::T%u]\n",
                      static_cast<unsigned>(func_ea),
                      static_cast<unsigned>(rec.record_id));
        out += buf;
        for (const auto& [off, entry] : rec.fields) {
            if (off < 0) {
                std::snprintf(buf, sizeof(buf), "-0x%08X = ",
                              static_cast<unsigned>(-off));
            } else {
                std::snprintf(buf, sizeof(buf), "+0x%08X = ",
                              static_cast<unsigned>(off));
            }
            out += buf;
            if (entry.has_type()) {
                out += age::engine::dataflow::format_type_summary(entry.type());
            } else {
                out += "unknown";
            }
            out += "\n";
        }
        out += "\n";
    }
    return out;
}

struct EaRange {
    guest_ea begin = 0;
    guest_ea end = 0;
};

bool load_group_ranges_tsv(const std::string& path,
                           std::map<guest_ea, std::vector<EaRange>>& out,
                           std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "failed to open group-ranges TSV: " + path;
        return false;
    }
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first) {
            first = false;
            if (line.rfind("record\t", 0) == 0) {
                continue;
            }
        }
        if (line.empty()) continue;
        const auto cols = split_tabs(line);
        if (cols.size() < 4 || cols[0] != "RANGE") continue;
        guest_ea group_ea = 0;
        guest_ea begin_ea = 0;
        guest_ea end_ea = 0;
        if (parse_hex_ea(cols[1], group_ea) && parse_hex_ea(cols[2], begin_ea) &&
            parse_hex_ea(cols[3], end_ea) && end_ea > begin_ea) {
            out[group_ea].push_back(EaRange{begin_ea, end_ea});
        }
    }
    return true;
}

std::optional<u32> read_pe_u32(const PeImage& pe, guest_ea va) {
    if (va < pe.image_base) {
        return std::nullopt;
    }
    const u32 rva = va - pe.image_base;
    u32 off = 0;
    if (!pe.rva_to_file_offset(rva, &off)) {
        return std::nullopt;
    }
    if (static_cast<std::size_t>(off) + 4 > pe.bytes.size()) {
        return std::nullopt;
    }
    const u8* p = pe.bytes.data() + off;
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

ClassifyResult permissive_classifier(const DecodedInsn& insn, std::string,
                                     std::optional<guest_ea>) {
    ClassifyResult r;
    age::engine::codegen::InsnFacts f;
    f.role = age::engine::codegen::InsnRole::Direct;
    if (insn.op == age::engine::codegen::Op::Ret) {
        f.role = age::engine::codegen::InsnRole::Structural;
        f.structure = age::engine::codegen::StructuralKind::Ret;
    }
    r.facts = f;
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 8) {
        std::cerr << "Usage: age_engine_dataflow_run <out_dir> "
                  << "[<vtables_tsv>] [<dataflow_overrides_tsv>] [<prev_derived_facts_tsv>] "
                  << "[<pe_path>] [<entries_tsv>] [<group_ranges_tsv>]\n";
        return 1;
    }

    const fs::path out_dir(argv[1]);
    age::engine::dataflow::DataflowOptions opts;
    if (argc >= 3) opts.vtables_path = argv[2];
    if (argc >= 4) opts.overrides_path = argv[3];
    if (argc >= 5) opts.derived_facts_path = argv[4];

    const std::string pe_path = (argc >= 6) ? argv[5] : "";
    const std::string entries_path = (argc >= 7) ? argv[6] : "";
    const std::string ranges_path = (argc >= 8) ? argv[7] : "";

    const auto result = age::engine::dataflow::run_dataflow_pass(opts);
    if (!result.ok) {
        std::cerr << "dataflow_run error: " << result.error << "\n";
        return 1;
    }

    std::size_t funcs_ok = 0;
    std::size_t cfg_failed = 0;
    std::size_t indirect_calls = 0;
    std::size_t record_fields = 0;
    std::vector<DataflowWarning> all_warnings;
    std::vector<Type> all_records;
    std::vector<std::pair<guest_ea, Type>> all_records_with_func;
    std::map<WarningKind, std::size_t> warning_counts;

    constexpr guest_ea kMaxFuncBytes = 0x10000;

    if (should_load(pe_path) && should_load(entries_path)) {
        PeImage pe;
        std::string pe_err;
        if (!age::engine::loader::load_pe_file(pe_path, pe, &pe_err)) {
            std::cerr << "dataflow_run error: failed to load PE: " << pe_err << "\n";
            return 1;
        }

        std::set<guest_ea> known_entries;
        std::vector<guest_ea> func_entries;
        std::string load_err;
        if (!load_entries_tsv(entries_path, known_entries, func_entries, load_err)) {
            std::cerr << "dataflow_run error: " << load_err << "\n";
            return 1;
        }

        const std::vector<guest_ea> all_sorted_entries(known_entries.begin(),
                                                       known_entries.end());

        TypeId next_record_id = 1;
        const auto read_u32_cb = [&pe](guest_ea va) -> std::optional<u32> {
            return read_pe_u32(pe, va);
        };

        for (const guest_ea entry_ea : func_entries) {
            if (entry_ea < pe.image_base) {
                ++cfg_failed;
                continue;
            }
            const auto next_it = std::upper_bound(all_sorted_entries.begin(),
                                                  all_sorted_entries.end(), entry_ea);
            guest_ea end_ea = (next_it != all_sorted_entries.end())
                                  ? *next_it
                                  : (entry_ea + kMaxFuncBytes);
            if (end_ea <= entry_ea) {
                ++cfg_failed;
                continue;
            }
            if (end_ea - entry_ea > kMaxFuncBytes) {
                end_ea = entry_ea + kMaxFuncBytes;
            }

            const u32 rva = entry_ea - pe.image_base;
            u32 file_off = 0;
            const std::size_t len = static_cast<std::size_t>(end_ea - entry_ea);
            if (!pe.rva_to_file_offset(rva, &file_off) ||
                static_cast<std::size_t>(file_off) + len > pe.bytes.size()) {
                ++cfg_failed;
                continue;
            }

            Cfg cfg;
            Diagnostic diag;
            CfgDiagnosticForms forms;
            std::span<const u8> code(pe.bytes.data() + file_off, len);
            if (!age::engine::codegen::build_cfg(code, entry_ea, permissive_classifier,
                                                 forms, &cfg, &diag)) {
                ++cfg_failed;
                continue;
            }

            FnDataflowInput df_in;
            df_in.cfg = &cfg;
            df_in.known_entries = &known_entries;
            df_in.read_u32_at_va = read_u32_cb;
            df_in.func_ea = entry_ea;
            df_in.initial_record_id = next_record_id;

            const auto df_res = analyze_function_dataflow(df_in);
            ++funcs_ok;
            indirect_calls += df_res.indirect_calls.size();
            record_fields += df_res.record_fields.size();

            TypeId max_id = next_record_id;
            std::map<TypeId, Type> local_records;
            for (const auto& [key, ft] : df_res.record_fields) {
                const TypeId tid = key.first;
                const std::int32_t off = key.second;
                if (tid >= max_id) {
                    max_id = tid + 1;
                }
                auto& rec = local_records[tid];
                if (rec.kind != age::engine::dataflow::TypeKind::Record) {
                    rec = Type::make_record(tid);
                }
                rec.set_field(off, off + 4, ft);
            }
            next_record_id = max_id;
            for (auto& [tid, rec] : local_records) {
                all_records_with_func.emplace_back(entry_ea, rec);
                all_records.push_back(std::move(rec));
            }

            for (const auto& w : df_res.warnings) {
                all_warnings.push_back(w);
                ++warning_counts[w.kind];
            }
        }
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
    const fs::path types_path = out_dir / "types.auto.tsv";
    const fs::path types_ini_path = out_dir / "types.ini";
    const fs::path warnings_path = out_dir / "dataflow_warnings.auto.tsv";

    std::string err;
    if (!write_file_text(
            targets_path,
            age::engine::codegen::emit::serialize_dataflow_facts_tsv(result.dataflow_targets),
            err) ||
        !write_file_text(
            derived_path,
            age::engine::codegen::emit::serialize_dataflow_facts_tsv(result.derived_facts),
            err) ||
        !write_file_text(types_path, serialize_types_tsv(all_records), err) ||
        !write_file_text(types_ini_path, serialize_types_ini(all_records_with_func), err) ||
        !write_file_text(warnings_path, serialize_dataflow_warnings_tsv(all_warnings), err)) {
        std::cerr << "dataflow_run error: " << err << "\n";
        return 1;
    }

    std::cout << "dataflow_run: funcs_ok=" << funcs_ok
              << " cfg_failed=" << cfg_failed
              << " indirect_calls=" << indirect_calls
              << " record_fields=" << record_fields
              << " warnings_total=" << all_warnings.size();
    for (const auto& [kind, count] : warning_counts) {
        std::cout << " " << warning_kind_name(kind) << "=" << count;
    }
    std::cout << " -> " << out_dir.string() << "\n";
    return 0;
}
