// Asset guard for the frozen 5,550-group denominator and its RANGE/INSN
// sidecar. Verifies CHUNK ranges are merged into collapsed owners (no CHUNK
// group rows) and that the 61 label-only regions stay label groups.
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "abi/body_abi.h"
#include "codegen/emit/eh_runtime.h"

namespace {

struct GroupRow {
    std::uint32_t ea = 0;
    std::string name;
    std::string kind;
    std::uint64_t static_insns = 0;
};

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> out;
    std::size_t begin = 0;
    while (true) {
        const std::size_t tab = line.find('\t', begin);
        if (tab == std::string::npos) {
            out.push_back(line.substr(begin));
            break;
        }
        out.push_back(line.substr(begin, tab - begin));
        begin = tab + 1;
    }
    return out;
}

bool parse_hex(const std::string& text, std::uint32_t* out) {
    try {
        std::size_t used = 0;
        const unsigned long long value =
            std::stoull(text, &used, 16);
        if (used != text.size() || value > 0xFFFFFFFFull) return false;
        *out = static_cast<std::uint32_t>(value);
        return true;
    } catch (...) {
        return false;
    }
}

int fail(const std::string& message) {
    std::cerr << "FAIL " << message << "\n";
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3 && argc != 6) {
        std::cerr << "usage: group_corpus_guard <groups.tsv> <group-ranges.tsv>"
                     " [<eh-runtime.tsv> <host-overrides.tsv> "
                     "<manual-overrides.tsv>]\n";
        return 2;
    }
    std::ifstream groups_in(argv[1]);
    if (!groups_in) return fail(std::string("cannot open ") + argv[1]);
    std::map<std::uint32_t, GroupRow> groups;
    std::string line;
    std::size_t group_rows = 0;
    std::size_t proc_rows = 0, collapsed_rows = 0, label_rows = 0;
    bool header = true;
    while (std::getline(groups_in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (header) {
            header = false;
            if (line.rfind("ea\t", 0) == 0) continue;
        }
        if (line.empty()) continue;
        const std::vector<std::string> fields = split_tabs(line);
        if (fields.size() != 6) {
            return fail("group row does not have 6 fields");
        }
        GroupRow row;
        if (!parse_hex(fields[0], &row.ea)) {
            return fail("invalid group EA " + fields[0]);
        }
        row.name = fields[1];
        row.kind = fields[2];
        try {
            row.static_insns = std::stoull(fields[3]);
        } catch (...) {
            return fail("invalid static_insns for " + row.name);
        }
        if (row.kind != "proc" && row.kind != "collapsed" &&
            row.kind != "label") {
            return fail("invalid kind '" + row.kind + "' for " + row.name);
        }
        if (groups.count(row.ea) != 0) {
            return fail("duplicate group EA " + fields[0]);
        }
        groups.emplace(row.ea, row);
        ++group_rows;
        if (row.kind == "proc") ++proc_rows;
        if (row.kind == "collapsed") ++collapsed_rows;
        if (row.kind == "label") ++label_rows;
    }
    if (group_rows != 5550 || proc_rows != 3813 ||
        collapsed_rows != 1676 || label_rows != 61) {
        std::ostringstream message;
        message << "group counts total=" << group_rows
                << " proc=" << proc_rows
                << " collapsed=" << collapsed_rows
                << " label=" << label_rows;
        return fail(message.str());
    }
    if (proc_rows + collapsed_rows + label_rows != group_rows) {
        return fail("kind sum does not equal group rows");
    }

    std::ifstream ranges_in(argv[2]);
    if (!ranges_in) return fail(std::string("cannot open ") + argv[2]);
    std::size_t range_records = 0;
    std::size_t label_insn_records = 0;
    std::size_t collapsed_range_records = 0;
    bool had_header = false;
    std::map<std::uint32_t, std::size_t> collapsed_range_counts;
    std::map<std::uint32_t, std::vector<std::uint32_t>>
        collapsed_range_begins;
    while (std::getline(ranges_in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (!had_header) {
            had_header = true;
            if (line.rfind("record\t", 0) == 0) continue;
        }
        const std::vector<std::string> fields = split_tabs(line);
        if (fields.size() < 3) return fail("sidecar row has too few fields");
        std::uint32_t group_ea = 0;
        std::uint32_t value = 0;
        if (!parse_hex(fields[1], &group_ea) ||
            !parse_hex(fields[2], &value)) {
            return fail("invalid sidecar EA/range");
        }
        const auto found = groups.find(group_ea);
        if (found == groups.end()) {
            return fail("sidecar references an unknown group");
        }
        if (fields[0] == "RANGE") {
            std::uint32_t end = 0;
            if (fields.size() < 4 || !parse_hex(fields[3], &end) ||
                end <= value) {
                return fail("invalid sidecar RANGE");
            }
            if (found->second.kind == "label") {
                return fail("label-only group must not have a RANGE record");
            }
            ++range_records;
            if (found->second.kind == "collapsed") {
                ++collapsed_range_records;
                ++collapsed_range_counts[group_ea];
                collapsed_range_begins[group_ea].push_back(value);
                if (value != group_ea && groups.count(value) != 0) {
                    return fail("chunk range begins at a separate group EA");
                }
            }
        } else if (fields[0] == "INSN") {
            if (found->second.kind == "label") ++label_insn_records;
        } else {
            return fail("unknown sidecar record type");
        }
    }
    if (collapsed_range_records <= collapsed_rows) {
        return fail("collapsed RANGE records do not show merged chunks/owners");
    }
    if (collapsed_range_records != 1801) {
        return fail("unexpected collapsed RANGE record count");
    }
    if (label_insn_records != 705) {
        return fail("unexpected label-only INSN record count");
    }
    bool merged_owner = false;
    for (const auto& [ea, count] : collapsed_range_counts) {
        (void)ea;
        if (count >= 2) merged_owner = true;
    }
    if (!merged_owner) {
        return fail("no collapsed owner has merged FUNCTION/CHUNK ranges");
    }
    // `_memcpy` is a concrete collapsed FUNCTION owner with two CHUNK entries
    // (0x4F111F and 0x4F113F); all three ranges must be attached to its
    // primary group and neither chunk may be a separate group.
    bool memcpy_found = false;
    for (const auto& [ea, row] : groups) {
        if (row.name != "_memcpy" || row.kind != "collapsed") continue;
        memcpy_found = true;
        if (collapsed_range_counts[ea] != 3) {
            return fail("_memcpy owner does not have 3 merged ranges");
        }
        bool chunk_a = false, chunk_b = false;
        for (const std::uint32_t begin : collapsed_range_begins[ea]) {
            if (begin == 0x4F111Fu) chunk_a = true;
            if (begin == 0x4F113Fu) chunk_b = true;
        }
        if (!chunk_a || !chunk_b) {
            return fail("_memcpy CHUNK ranges are not attached to the owner");
        }
    }
    if (!memcpy_found) {
        return fail("_memcpy collapsed owner group is missing");
    }
    if (argc == 6) {
        age::engine::codegen::emit::EhRuntimePlan plan;
        std::string error;
        if (!age::engine::codegen::emit::load_eh_runtime_file(
                argv[3], &plan, &error)) {
            return fail(error);
        }
        age::engine::codegen::emit::HostBodyOverrides hosts;
        if (!age::engine::codegen::emit::load_host_overrides_file(
                argv[4], &hosts, &error)) {
            return fail(error);
        }
        age::engine::abi::ManualAbiOverride manual;
        if (!age::engine::abi::load_manual_overrides_file(
                argv[5], &manual, &error)) {
            return fail(error);
        }
        std::vector<age::engine::guest_ea> group_eas;
        group_eas.reserve(groups.size());
        for (const auto& [ea, row] : groups) {
            (void)row;
            group_eas.push_back(ea);
        }
        age::engine::codegen::emit::EhRuntimeCrossCheck cross;
        cross.group_eas = std::span<const age::engine::guest_ea>(group_eas.data(),
                                                     group_eas.size());
        cross.host_overrides = &hosts;
        cross.manual_overrides = &manual;
        if (!age::engine::codegen::emit::validate_eh_runtime_plan(
                plan, cross, &error)) {
            return fail(error);
        }
        std::cout << "eh runtime table: " << plan.entries.size()
                  << " entries cross-checked against groups/host-overrides/"
                     "manual-overrides\n";
    }
    std::cout << "group corpus guard: " << group_rows << " groups ("
              << proc_rows << " proc + " << collapsed_rows << " collapsed + "
              << label_rows << " label), " << collapsed_range_records
              << " collapsed RANGE records, " << label_insn_records
              << " label INSN records\n";
    return 0;
}
