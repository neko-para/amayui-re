// Structural guard for the frozen v2 entry/ownership tables (Stage 2).
//
// Reads only tracked files: the three v2 data tables plus v1 groups / ranges /
// EH / host / manual override tables. Never reads .tmp, the generated manifest
// or the emitter. The tables are a declaration, not an emitter body extent.
//
// Checked: format + determinism + SHA256SUMS (I7); v1<->v2 EA coverage and
// role/disposition relations (I1); HOST/DENY/EH domain reconciliation (I6);
// ownership uniqueness, per-owner counts and declared shared-instruction
// registry (I2/I3 declared part, I10). Not checked: real CFG reachability,
// direct-edge/TailEdge ABI, runtime references, or whether v1_status/seed_class
// could be recomputed from v1 (those need gitignored inputs / Stage 4).
//
// Tail-target exception (host-only precision fix): 0x004F34CE and 0x004F3528
// are v1 label crt_math_dead entries whose host body wins over the Stage 1
// role_candidate=thunk.tail and whose tail_target is '-'. A thunk.tail or
// thunk.adjustor entry must carry a tail target unless its disposition is
// host_override.
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "loader/sha256.h"

namespace {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct LoadResult {
    enum class Status { ok, missing, bad } status = Status::bad;
    std::string error;
    std::string raw;
    std::vector<std::string> lines;
};

LoadResult load_strict(const std::string& path) {
    LoadResult r;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        r.status = LoadResult::Status::missing;
        return r;
    }
    r.raw.assign(std::istreambuf_iterator<char>(in),
                 std::istreambuf_iterator<char>());
    if (r.raw.empty()) {
        r.status = LoadResult::Status::bad;
        r.error = "empty file";
        return r;
    }
    if (r.raw.back() != '\n') {
        r.status = LoadResult::Status::bad;
        r.error = "missing final newline";
        return r;
    }
    if (r.raw.find('\r') != std::string::npos) {
        r.status = LoadResult::Status::bad;
        r.error = "contains CR";
        return r;
    }
    std::size_t start = 0;
    while (start < r.raw.size()) {
        const std::size_t nl = r.raw.find('\n', start);
        std::string line = r.raw.substr(start, nl - start);
        if (line.empty()) {
            r.status = LoadResult::Status::bad;
            r.error = "empty line at byte " + std::to_string(start);
            return r;
        }
        r.lines.push_back(std::move(line));
        start = nl + 1;
    }
    r.status = LoadResult::Status::ok;
    return r;
}

LoadResult load_loose(const std::string& path) {
    LoadResult r;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        r.status = LoadResult::Status::missing;
        return r;
    }
    r.raw.assign(std::istreambuf_iterator<char>(in),
                 std::istreambuf_iterator<char>());
    std::size_t start = 0;
    while (start < r.raw.size()) {
        const std::size_t nl = r.raw.find('\n', start);
        std::string line = (nl == std::string::npos)
                               ? r.raw.substr(start)
                               : r.raw.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        r.lines.push_back(std::move(line));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    r.status = LoadResult::Status::ok;
    return r;
}

int fail(const std::string& message) {
    std::cerr << "FAIL " << message << "\n";
    return 1;
}

int missing_file(const std::string& path) {
    std::cerr << "missing required file: " << path << "\n";
    return 2;
}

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

std::string hx(u32 value) {
    static const char* digits = "0123456789ABCDEF";
    std::string out = "0x00000000";
    for (int i = 0; i < 8; ++i) {
        out[9 - i] = digits[value & 0xF];
        value >>= 4;
    }
    return out;
}

bool parse_ea_strict(const std::string& text, u32* out) {
    if (text.size() != 10 || text[0] != '0' || text[1] != 'x') return false;
    u32 value = 0;
    for (std::size_t i = 2; i < 10; ++i) {
        const char c = text[i];
        u32 d = 0;
        if (c >= '0' && c <= '9') {
            d = static_cast<u32>(c - '0');
        } else if (c >= 'A' && c <= 'F') {
            d = static_cast<u32>(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | d;
    }
    *out = value;
    return true;
}

bool parse_ea_loose(const std::string& text, u32* out) {
    if (text.size() < 3 || text[0] != '0' ||
        (text[1] != 'x' && text[1] != 'X')) {
        return false;
    }
    if (text.size() > 10) return false;
    u32 value = 0;
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char c = text[i];
        u32 d = 0;
        if (c >= '0' && c <= '9') {
            d = static_cast<u32>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = static_cast<u32>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            d = static_cast<u32>(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | d;
    }
    *out = value;
    return true;
}

bool parse_hex8_bare(const std::string& text, u32* out) {
    if (text.size() != 8) return false;
    u32 value = 0;
    for (const char c : text) {
        u32 d = 0;
        if (c >= '0' && c <= '9') {
            d = static_cast<u32>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = static_cast<u32>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            d = static_cast<u32>(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | d;
    }
    *out = value;
    return true;
}

bool parse_u64_dec(const std::string& text, u64* out) {
    if (text.empty()) return false;
    u64 value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        const u64 d = static_cast<u64>(c - '0');
        if (value > (UINT64_MAX - d) / 10) return false;
        value = value * 10 + d;
    }
    *out = value;
    return true;
}

bool one_of(const std::string& text, std::initializer_list<const char*> values) {
    for (const char* v : values) {
        if (text == v) return true;
    }
    return false;
}

bool is_lower_hex(const std::string& text) {
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

struct Entry {
    u32 ea = 0;
    std::string role;
    std::string disposition;
    bool has_owner = false;
    u32 owner = 0;
    bool has_tail = false;
    u32 tail = 0;
    std::string evidence_class;
    std::string seed_class;
    std::string seed_strong;
    std::string v1_kind;
    std::string v1_status;
    u64 v1_static = 0;
    std::string fence;
    std::string origin;
    u64 v2_insns = 0;
};

struct GroupRow {
    u32 ea = 0;
    std::string kind;
    u64 static_insns = 0;
};

struct OwnRow {
    u32 ins = 0;
    u32 owner = 0;
    std::string kind;
};

struct SharedRow {
    u32 ins = 0;
    std::vector<u32> owners;
};

struct RangeRec {
    u32 begin = 0;
    u32 end = 0;
    u32 group = 0;
};

struct EhRow {
    u32 ea = 0;
    std::string klass;
    std::string disposition;
};

const char* kEhOwnerHeader = "ea\towner_kind\towner_ea\towner_set\tsource";
const char* kEntriesHeader =
    "ea\trole\tdisposition\towner_ea\ttail_target_ea\tevidence_class\t"
    "seed_class\tseed_strong\tv1_kind\tv1_status\tv1_static_insns\tfence\t"
    "origin\tv2_insns";
const char* kOwnershipHeader = "instruction_ea\towner_ea\tkind";
const char* kSharedHeader = "instruction_ea\towners\tsource";

bool valid_role(const std::string& r) {
    return r == "func" || r == "thunk.import" || r == "thunk.tail" ||
           r == "thunk.adjustor" || r == "continuation" ||
           r == "label_chunk" || r == "epilog_fragment" || r == "unresolved";
}

bool entry_role(const std::string& r) {
    return r == "func" || r == "thunk.import" || r == "thunk.tail" ||
           r == "thunk.adjustor";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 7) {
        std::cerr << "usage: entry_ownership_v2_guard <v2_dir> <groups.tsv> "
                     "<group-ranges.tsv> <eh-runtime.tsv> <host-overrides.tsv> "
                     "<manual-overrides.tsv>\n";
        return 2;
    }
    std::string v2dir = argv[1];
    if (v2dir.empty() || v2dir.back() != '/') v2dir += '/';

    const std::vector<std::string> names = {
        "eh-owner-v2.tsv", "entries-v2.tsv", "ownership-v2.tsv",
        "shared-tail-chunk-v2.tsv"};
    std::map<std::string, LoadResult> files;
    for (const std::string& name : names) {
        const std::string path = v2dir + name;
        LoadResult r = load_strict(path);
        if (r.status == LoadResult::Status::missing) {
            return missing_file(path);
        }
        if (r.status == LoadResult::Status::bad) {
            return fail(name + ": " + r.error);
        }
        files.emplace(name, std::move(r));
    }
    LoadResult sha_file = load_strict(v2dir + "SHA256SUMS");
    if (sha_file.status == LoadResult::Status::missing) {
        return missing_file(v2dir + "SHA256SUMS");
    }
    if (sha_file.status == LoadResult::Status::bad) {
        return fail("SHA256SUMS: " + sha_file.error);
    }

    // ---- I7: exact headers ----
    if (files["eh-owner-v2.tsv"].lines[0] != kEhOwnerHeader) {
        return fail("eh-owner-v2.tsv: header does not match the frozen schema");
    }
    if (files["entries-v2.tsv"].lines[0] != kEntriesHeader) {
        return fail("entries-v2.tsv: header does not match the frozen schema");
    }
    if (files["ownership-v2.tsv"].lines[0] != kOwnershipHeader) {
        return fail("ownership-v2.tsv: header does not match the frozen schema");
    }
    if (files["shared-tail-chunk-v2.tsv"].lines[0] != kSharedHeader) {
        return fail("shared-tail-chunk-v2.tsv: header does not match the frozen schema");
    }

    // ---- I7: SHA256SUMS covers exactly the four data tables, fixed order ----
    if (sha_file.lines.size() != 4) {
        return fail("SHA256SUMS: expected exactly 4 data-table lines, got " +
                    std::to_string(sha_file.lines.size()));
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::string& line = sha_file.lines[i];
        const std::string& name = names[i];
        if (line.size() != 64 + 2 + name.size()) {
            return fail("SHA256SUMS: malformed line " + std::to_string(i + 1));
        }
        const std::string digest = line.substr(0, 64);
        if (!is_lower_hex(digest) || line.compare(64, 2, "  ") != 0 ||
            line.substr(66) != name) {
            return fail("SHA256SUMS: line " + std::to_string(i + 1) +
                        " is not '<64 lowercase hex>  " + name + "'");
        }
        const LoadResult& data = files[name];
        const std::string actual =
            age::engine::loader::sha256_hex(data.raw.data(), data.raw.size());
        if (digest != actual) {
            return fail("SHA256SUMS mismatch for " + name + ": listed=" +
                        digest + " actual=" + actual);
        }
    }

    // ---- Parse eh-owner-v2.tsv (strict) ----
    {
        const auto& eh_owner_lines = files["eh-owner-v2.tsv"].lines;
        if (eh_owner_lines.size() != 5) {
            return fail("eh-owner-v2.tsv: expected 4 data rows, got " +
                        std::to_string(eh_owner_lines.size() - 1));
        }
        bool eo_prev = false;
        u32 eo_prev_ea = 0;
        for (std::size_t i = 1; i < eh_owner_lines.size(); ++i) {
            const std::vector<std::string> f = split_tabs(eh_owner_lines[i]);
            const std::string where = "eh-owner-v2.tsv line " + std::to_string(i + 1);
            if (f.size() != 5) {
                return fail(where + ": expected 5 columns, got " +
                            std::to_string(f.size()));
            }
            u32 ea = 0;
            if (!parse_ea_strict(f[0], &ea)) {
                return fail(where + ": invalid ea " + f[0]);
            }
            if (eo_prev && ea <= eo_prev_ea) {
                return fail(where + ": ea " + hx(ea) +
                            " is not strictly ascending / duplicated");
            }
            eo_prev = true;
            eo_prev_ea = ea;
            if (f[1].empty()) return fail(where + ": empty owner_kind");
            if (f[2] != "-") {
                u32 owner = 0;
                if (!parse_ea_strict(f[2], &owner)) {
                    return fail(where + ": invalid owner_ea " + f[2]);
                }
            }
            if (f[3].empty()) return fail(where + ": empty owner_set");
            if (f[4].empty()) return fail(where + ": empty source");
        }
    }

    // ---- Parse entries-v2.tsv (strict) ----
    std::vector<Entry> entries;
    const auto& entry_lines = files["entries-v2.tsv"].lines;
    bool have_prev = false;
    u32 prev_ea = 0;
    for (std::size_t i = 1; i < entry_lines.size(); ++i) {
        const std::vector<std::string> f = split_tabs(entry_lines[i]);
        const std::string where = "entries-v2.tsv line " + std::to_string(i + 1);
        if (f.size() != 14) {
            return fail(where + ": expected 14 columns, got " +
                        std::to_string(f.size()));
        }
        Entry e;
        if (!parse_ea_strict(f[0], &e.ea)) return fail(where + ": invalid ea " + f[0]);
        e.role = f[1];
        e.disposition = f[2];
        if (f[3] == "-") {
            e.has_owner = false;
        } else if (parse_ea_strict(f[3], &e.owner)) {
            e.has_owner = true;
        } else {
            return fail(where + ": invalid owner_ea " + f[3]);
        }
        if (f[4] == "-") {
            e.has_tail = false;
        } else if (parse_ea_strict(f[4], &e.tail)) {
            e.has_tail = true;
        } else {
            return fail(where + ": invalid tail_target_ea " + f[4]);
        }
        e.evidence_class = f[5];
        e.seed_class = f[6];
        e.seed_strong = f[7];
        e.v1_kind = f[8];
        e.v1_status = f[9];
        if (!parse_u64_dec(f[10], &e.v1_static)) {
            return fail(where + ": invalid v1_static_insns " + f[10]);
        }
        e.fence = f[11];
        e.origin = f[12];
        if (!parse_u64_dec(f[13], &e.v2_insns)) {
            return fail(where + ": invalid v2_insns " + f[13]);
        }
        if (e.origin != "v1_group" && e.origin != "new_seed") {
            return fail(where + ": invalid origin " + e.origin);
        }
        if (!valid_role(e.role)) return fail(where + ": invalid role " + e.role);
        if (!one_of(e.disposition, {"emit_guest", "host_override",
                                    "not_generated", "legacy_provisional",
                                    "manual_deny"})) {
            return fail(where + ": invalid disposition " + e.disposition);
        }
        if (!one_of(e.evidence_class, {"s1_pe", "s1_export", "s2_call",
                                       "s3_data_ptr_table", "host", "deny",
                                       "eh_override", "weak", "none"})) {
            return fail(where + ": invalid evidence_class " + e.evidence_class);
        }
        if (!one_of(e.seed_class, {"s1_pe", "s1_export", "s2_call",
                                   "s3_data_ptr_table", "s3_data_ptr_isolated",
                                   "s3_code_imm", "s2_direct_jmp",
                                   "s2_direct_jcc", "none", "host", "deny"})) {
            return fail(where + ": invalid seed_class " + e.seed_class);
        }
        if (e.seed_strong != "yes" && e.seed_strong != "no") {
            return fail(where + ": invalid seed_strong " + e.seed_strong);
        }
        if (e.origin == "v1_group") {
            if (!one_of(e.v1_kind, {"proc", "collapsed", "label"})) {
                return fail(where + ": invalid v1_kind " + e.v1_kind);
            }
            if (!one_of(e.v1_status, {"emitted_auto", "emitted_local_manual",
                                      "host_override", "not_generated"})) {
                return fail(where + ": invalid v1_status " + e.v1_status);
            }
        } else {
            if (e.v1_kind != "-") {
                return fail(where + ": new_seed must have v1_kind '-', got " + e.v1_kind);
            }
            if (e.v1_status != "-") {
                return fail(where + ": new_seed must have v1_status '-', got " + e.v1_status);
            }
            if (e.v1_static != 0) {
                return fail(where + ": new_seed must have v1_static_insns 0");
            }
            if (e.fence != "yes") {
                return fail(where + ": new_seed must have fence 'yes'");
            }
        }
        if (e.fence != "yes" && e.fence != "no") {
            return fail(where + ": invalid fence " + e.fence);
        }
        if (have_prev && e.ea <= prev_ea) {
            return fail(where + ": ea " + hx(e.ea) +
                        " is not strictly ascending / duplicated");
        }
        prev_ea = e.ea;
        have_prev = true;
        entries.push_back(std::move(e));
    }
    if (entries.empty()) return fail("entries-v2.tsv: no data rows");

    std::map<u32, const Entry*> entry_by;
    for (const Entry& e : entries) entry_by.emplace(e.ea, &e);

    // ---- groups.tsv ----
    LoadResult groups_file = load_loose(argv[2]);
    if (groups_file.status == LoadResult::Status::missing) return missing_file(argv[2]);
    std::map<u32, GroupRow> groups;
    bool groups_header = false;
    for (std::size_t i = 0; i < groups_file.lines.size(); ++i) {
        const std::string& line = groups_file.lines[i];
        if (line.empty()) continue;
        if (!groups_header) {
            groups_header = true;
            if (line.rfind("ea\t", 0) == 0) continue;
        }
        const std::vector<std::string> f = split_tabs(line);
        if (f.size() != 6) return fail("groups.tsv: row does not have 6 columns");
        GroupRow g;
        if (!parse_ea_loose(f[0], &g.ea)) return fail("groups.tsv: invalid ea " + f[0]);
        g.kind = f[2];
        if (!one_of(g.kind, {"proc", "collapsed", "label"})) {
            return fail("groups.tsv: invalid kind " + g.kind);
        }
        if (!parse_u64_dec(f[3], &g.static_insns)) {
            return fail("groups.tsv: invalid static_insns " + f[3]);
        }
        if (!groups.emplace(g.ea, g).second) {
            return fail("groups.tsv: duplicate ea " + hx(g.ea));
        }
    }
    std::size_t v1_group_count = 0;
    for (const Entry& e : entries) {
        if (e.origin == "v1_group") ++v1_group_count;
    }
    if (groups.size() != v1_group_count) {
        std::ostringstream m;
        m << "entries-v2.tsv v1_group EA count " << v1_group_count
          << " != groups.tsv EA count " << groups.size();
        return fail(m.str());
    }
    for (const Entry& e : entries) {
        if (e.origin != "v1_group") continue;
        const auto it = groups.find(e.ea);
        if (it == groups.end()) {
            return fail("entries-v2.tsv EA " + hx(e.ea) +
                        " is missing from groups.tsv");
        }
        if (e.v1_kind != it->second.kind) {
            return fail("v1_kind mismatch for " + hx(e.ea) + ": entries=" +
                        e.v1_kind + " groups=" + it->second.kind);
        }
        if (e.v1_static != it->second.static_insns) {
            return fail("v1_static_insns mismatch for " + hx(e.ea) +
                        ": entries=" + std::to_string(e.v1_static) +
                        " groups=" + std::to_string(it->second.static_insns));
        }
    }

    // ---- group-ranges.tsv: RANGE structure + INSN owner sets ----
    LoadResult ranges_file = load_loose(argv[3]);
    if (ranges_file.status == LoadResult::Status::missing) return missing_file(argv[3]);
    std::map<u32, std::set<u32>> insn_owners;
    std::vector<RangeRec> ranges;
    bool ranges_header = false;
    for (const std::string& line : ranges_file.lines) {
        if (line.empty()) continue;
        if (!ranges_header) {
            ranges_header = true;
            if (line.rfind("record\t", 0) == 0) continue;
        }
        const std::vector<std::string> f = split_tabs(line);
        if (f.size() < 3) return fail("group-ranges.tsv: row has too few columns");
        u32 group = 0;
        u32 value = 0;
        if (!parse_hex8_bare(f[1], &group) || !parse_hex8_bare(f[2], &value)) {
            return fail("group-ranges.tsv: invalid EA/range field");
        }
        if (groups.find(group) == groups.end()) {
            return fail("group-ranges.tsv: unknown group EA " + hx(group));
        }
        if (f[0] == "RANGE") {
            u32 end = 0;
            if (f.size() < 4 || !parse_hex8_bare(f[3], &end) || end <= value) {
                return fail("group-ranges.tsv: invalid RANGE for group " + hx(group));
            }
            ranges.push_back(RangeRec{value, end, group});
        } else if (f[0] == "INSN") {
            insn_owners[value].insert(group);
        } else {
            return fail("group-ranges.tsv: unknown record type " + f[0]);
        }
    }
    {
        std::vector<RangeRec> sorted = ranges;
        std::sort(sorted.begin(), sorted.end(),
                  [](const RangeRec& a, const RangeRec& b) {
                      if (a.begin != b.begin) return a.begin < b.begin;
                      return a.end < b.end;
                  });
        for (std::size_t i = 1; i < sorted.size(); ++i) {
            if (sorted[i].begin < sorted[i - 1].end) {
                return fail("group-ranges.tsv: overlapping RANGE " +
                            hx(sorted[i - 1].begin) + ".." +
                            hx(sorted[i - 1].end) + " (" +
                            hx(sorted[i - 1].group) + ") and " +
                            hx(sorted[i].begin) + ".." + hx(sorted[i].end) +
                            " (" + hx(sorted[i].group) + ")");
            }
        }
        std::vector<u32> group_eas;
        group_eas.reserve(groups.size());
        for (const auto& [ea, row] : groups) {
            (void)row;
            group_eas.push_back(ea);
        }
        for (const RangeRec& r : ranges) {
            auto it = std::lower_bound(group_eas.begin(), group_eas.end(), r.begin);
            for (; it != group_eas.end() && *it < r.end; ++it) {
                if (*it != r.group) {
                    return fail("group-ranges.tsv: RANGE " + hx(r.begin) + ".." +
                                hx(r.end) + " of group " + hx(r.group) +
                                " contains another group EA " + hx(*it));
                }
            }
        }
    }

    // ---- host-overrides.tsv ----
    LoadResult host_file = load_loose(argv[5]);
    if (host_file.status == LoadResult::Status::missing) return missing_file(argv[5]);
    std::set<u32> hosts;
    for (const std::string& line : host_file.lines) {
        if (line.empty() || line[0] == '#') continue;
        const std::vector<std::string> f = split_tabs(line);
        if (f[0] != "HOST") return fail("host-overrides.tsv: unknown record " + f[0]);
        if (f.size() < 2) return fail("host-overrides.tsv: HOST row lacks EA");
        u32 ea = 0;
        if (!parse_ea_loose(f[1], &ea)) {
            return fail("host-overrides.tsv: invalid EA " + f[1]);
        }
        if (!hosts.insert(ea).second) {
            return fail("host-overrides.tsv: duplicate HOST EA " + hx(ea));
        }
    }

    // ---- manual-overrides.tsv: DENY rows only (other records ignored) ----
    LoadResult manual_file = load_loose(argv[6]);
    if (manual_file.status == LoadResult::Status::missing) return missing_file(argv[6]);
    std::set<u32> denies;
    for (const std::string& line : manual_file.lines) {
        if (line.empty() || line[0] == '#') continue;
        const std::vector<std::string> f = split_tabs(line);
        if (f[0] != "DENY") continue;
        if (f.size() != 3) return fail("manual-overrides.tsv: DENY needs 3 fields");
        u32 ea = 0;
        if (!parse_ea_loose(f[2], &ea)) {
            return fail("manual-overrides.tsv: invalid DENY EA " + f[2]);
        }
        if (!denies.insert(ea).second) {
            return fail("manual-overrides.tsv: duplicate DENY EA " + hx(ea));
        }
    }
    for (const u32 ea : denies) {
        if (hosts.count(ea) != 0) {
            return fail("manual DENY intersects HOST for " + hx(ea));
        }
    }

    // ---- eh-runtime.tsv (optional header) ----
    LoadResult eh_file = load_loose(argv[4]);
    if (eh_file.status == LoadResult::Status::missing) return missing_file(argv[4]);
    std::vector<EhRow> eh_rows;
    std::set<u32> eh_host;
    std::set<u32> eh_notgen;
    std::set<u32> eh_all;
    bool eh_header = false;
    for (const std::string& line : eh_file.lines) {
        if (line.empty() || line[0] == '#') continue;
        const std::vector<std::string> f = split_tabs(line);
        if (!eh_header) {
            eh_header = true;
            if (f.size() >= 2 && f[0] == "EH" && f[1] == "ea") continue;
        }
        if (f[0] != "EH" || f.size() < 4) {
            return fail("eh-runtime.tsv: bad row");
        }
        u32 ea = 0;
        if (!parse_ea_loose(f[1], &ea)) {
            return fail("eh-runtime.tsv: invalid EA " + f[1]);
        }
        if (!eh_all.insert(ea).second) {
            return fail("eh-runtime.tsv: duplicate EA " + hx(ea));
        }
        EhRow row;
        row.ea = ea;
        row.klass = f[2];
        row.disposition = f[3];
        if (row.disposition == "host_override") {
            eh_host.insert(ea);
        } else if (row.disposition == "not_generated") {
            eh_notgen.insert(ea);
        } else {
            return fail("eh-runtime.tsv: invalid disposition " + row.disposition +
                        " for " + hx(ea));
        }
        eh_rows.push_back(std::move(row));
    }
    for (const u32 ea : eh_notgen) {
        if (hosts.count(ea) != 0) {
            return fail("EH not_generated EA " + hx(ea) + " is also a HOST override");
        }
        if (entry_by.find(ea) == entry_by.end()) {
            return fail("EH not_generated EA " + hx(ea) + " is missing from entries-v2.tsv");
        }
    }
    for (const u32 ea : eh_host) {
        if (hosts.count(ea) == 0) {
            return fail("EH host_override EA " + hx(ea) +
                        " has no HOST row in host-overrides.tsv");
        }
    }

    // ---- §5.1 per-entry relations ----
    for (const Entry& e : entries) {
        if (e.origin == "new_seed") {
            continue;
        }
        const bool in_host = hosts.count(e.ea) != 0;
        const bool in_deny = denies.count(e.ea) != 0;
        const bool in_eh_notgen = eh_notgen.count(e.ea) != 0;
        const std::string who = hx(e.ea);
        const bool emitted_status =
            e.v1_status == "emitted_auto" || e.v1_status == "emitted_local_manual";

        // disposition priority: DENY > HOST > EH not_generated >
        // legacy_provisional (no seed + v1 emitted) > emit_guest.
        std::string expected_disposition = "emit_guest";
        if (in_deny) {
            expected_disposition = "manual_deny";
        } else if (in_host) {
            expected_disposition = "host_override";
        } else if (in_eh_notgen) {
            expected_disposition = "not_generated";
        } else if (e.seed_strong == "no" && emitted_status) {
            expected_disposition = "legacy_provisional";
        }
        if (e.disposition != expected_disposition) {
            if (in_host && e.disposition != "host_override") {
                return fail("HOST override set mismatch: entries-v2 disposition=" +
                            e.disposition + " (expected host_override) for " + who);
            }
            return fail("disposition mismatch for " + who + ": entries=" +
                        e.disposition + " expected=" + expected_disposition +
                        " (HOST=" + (in_host ? "yes" : "no") + " DENY=" +
                        (in_deny ? "yes" : "no") + " EH_not_generated=" +
                        (in_eh_notgen ? "yes" : "no") + ")");
        }
        if ((e.v1_status == "host_override") != in_host) {
            return fail("HOST override set mismatch for " + who +
                        ": v1_status=" + e.v1_status +
                        " in_HOST=" + (in_host ? "yes" : "no"));
        }
        if ((e.v1_status == "not_generated") != in_eh_notgen) {
            return fail("EH not_generated set mismatch for " + who +
                        ": v1_status=" + e.v1_status +
                        " in_EH_not_generated=" + (in_eh_notgen ? "yes" : "no"));
        }
        if ((e.seed_class == "host") != in_host) {
            return fail("seed_class host mismatch for " + who + ": seed_class=" +
                        e.seed_class + " in_HOST=" + (in_host ? "yes" : "no"));
        }
        if ((e.seed_class == "deny") != in_deny) {
            return fail("seed_class deny mismatch for " + who + ": seed_class=" +
                        e.seed_class + " in_DENY=" + (in_deny ? "yes" : "no"));
        }
        if (in_deny) {
            if (e.evidence_class != "deny" || e.seed_class != "deny" ||
                e.seed_strong != "yes" || e.fence != "yes") {
                return fail("DENY row " + who +
                            " must have evidence_class=deny seed_class=deny "
                            "seed_strong=yes fence=yes");
            }
        }

        // evidence_class derivation (also covers the seed_strong=yes relation).
        std::string expected_evidence = "none";
        if (in_deny) {
            expected_evidence = "deny";
        } else if (in_host) {
            expected_evidence = "host";
        } else if (e.seed_strong == "yes") {
            expected_evidence = e.seed_class;
        } else if (e.v1_status == "not_generated") {
            expected_evidence = "eh_override";
        } else {
            expected_evidence = (e.seed_class == "none") ? "none" : "weak";
        }
        if (e.evidence_class != expected_evidence) {
            return fail("evidence_class mismatch for " + who + ": entries=" +
                        e.evidence_class + " expected=" + expected_evidence);
        }

        if (e.seed_strong == "yes") {
            if (!one_of(e.evidence_class, {"s1_pe", "s1_export", "s2_call",
                                           "s3_data_ptr_table", "host", "deny"})) {
                return fail("seed_strong=yes row " + who +
                            " has evidence_class " + e.evidence_class);
            }
            if (e.role == "unresolved") {
                return fail("seed_strong=yes row " + who + " must not be unresolved");
            }
        } else {
            if (!one_of(e.evidence_class, {"eh_override", "weak", "none"})) {
                return fail("seed_strong=no row " + who +
                            " has evidence_class " + e.evidence_class);
            }
            if ((e.evidence_class == "eh_override") !=
                (e.v1_status == "not_generated")) {
                return fail("seed_strong=no eh_override relation failed for " + who);
            }
            const bool weak_or_none =
                e.evidence_class == "weak" || e.evidence_class == "none";
            if (weak_or_none != (e.disposition == "legacy_provisional")) {
                return fail("seed_strong=no weak/none relation failed for " + who);
            }
        }

        // The three seed_strong=yes / (seed_strong=no & eh_override) /
        // legacy_provisional buckets must partition the table exactly once.
        int buckets = 0;
        if (e.seed_strong == "yes") ++buckets;
        if (e.seed_strong == "no" && e.evidence_class == "eh_override") ++buckets;
        if (e.disposition == "legacy_provisional") ++buckets;
        if (buckets != 1) {
            return fail("seed bucket partition failed for " + who +
                        ": membership=" + std::to_string(buckets));
        }

        if (e.disposition == "legacy_provisional" &&
            !(e.role == "unresolved" || e.role == "continuation")) {
            return fail("legacy_provisional row " + who + " has role " + e.role);
        }
        if ((e.disposition == "legacy_provisional") !=
            (e.seed_strong == "no" && emitted_status)) {
            return fail("legacy_provisional equivalence failed for " + who);
        }
        if (e.role == "unresolved" && e.disposition != "legacy_provisional") {
            return fail("unresolved row " + who +
                        " must have disposition legacy_provisional");
        }
        if (in_host && (!e.has_owner || e.owner != e.ea)) {
            return fail("HOST override entry " + who +
                        " must have owner_ea == ea");
        }

        // role -> owner rules.
        if (entry_role(e.role) || e.role == "unresolved") {
            if (!e.has_owner || e.owner != e.ea) {
                return fail("role " + e.role + " row " + who +
                            " must have owner_ea == ea");
            }
        } else if (e.role == "continuation") {
            if (!e.has_owner) return fail("continuation row " + who + " has owner '-'");
            const auto it = entry_by.find(e.owner);
            if (it == entry_by.end() || !entry_role(it->second->role)) {
                return fail("continuation row " + who + " owner " + hx(e.owner) +
                            " is not an entry role");
            }
        } else {
            // label_chunk / epilog_fragment: owner may be '-' or an entry role.
            if (e.has_owner) {
                const auto it = entry_by.find(e.owner);
                if (it == entry_by.end() || !entry_role(it->second->role)) {
                    return fail(e.role + " row " + who + " owner " +
                                hx(e.owner) + " is not an entry role");
                }
            }
        }
        if (!e.has_owner && e.disposition != "not_generated") {
            return fail("owner_ea='-' is only allowed for not_generated, got " +
                        e.disposition + " for " + who);
        }
        if (e.has_owner && e.owner != e.ea && e.role != "continuation") {
            // Only continuation entries may be owned by another entry; label /
            // epilog have no owner row. Structural fallthrough check.
            if (e.role == "unresolved" || entry_role(e.role)) {
                return fail("self-owner role " + e.role + " row " + who +
                            " is owned by " + hx(e.owner));
            }
        }

        if (e.has_tail) {
            if (entry_by.find(e.tail) == entry_by.end()) {
                return fail("tail_target_ea " + hx(e.tail) + " of " + who +
                            " is not an entries-v2.tsv EA");
            }
        } else if ((e.role == "thunk.tail" || e.role == "thunk.adjustor") &&
                   e.disposition != "host_override") {
            return fail("role " + e.role + " row " + who +
                        " requires a tail_target_ea (only host_override may use '-')");
        }

        const bool expected_fence =
            e.v1_kind == "proc" || in_host || in_deny || entry_role(e.role);
        if ((e.fence == "yes") != expected_fence) {
            return fail("fence formula mismatch for " + who + ": fence=" +
                        e.fence + " expected=" +
                        (expected_fence ? "yes" : "no"));
        }
    }

    // ---- HOST / DENY / EH set reconciliation ----
    {
        std::set<u32> from_entries;
        for (const Entry& e : entries) {
            if (e.disposition == "host_override") from_entries.insert(e.ea);
        }
        if (from_entries != hosts) {
            std::set<u32> diff = from_entries;
            for (const u32 ea : hosts) diff.erase(ea);
            for (const u32 ea : hosts) {
                if (from_entries.count(ea) == 0) diff.insert(ea);
            }
            const u32 first = diff.empty() ? 0 : *diff.begin();
            return fail("HOST override set mismatch: entries.disposition=host_override "
                        "vs host-overrides.tsv differs at " + hx(first));
        }
    }
    {
        std::set<u32> from_entries;
        for (const Entry& e : entries) {
            if (e.disposition == "manual_deny") from_entries.insert(e.ea);
        }
        if (from_entries != denies) {
            return fail("manual DENY set mismatch: entries.disposition=manual_deny "
                        "vs manual-overrides.tsv DENY rows");
        }
    }
    {
        std::set<u32> from_entries;
        for (const Entry& e : entries) {
            if (e.disposition == "not_generated") from_entries.insert(e.ea);
        }
        if (from_entries != eh_notgen) {
            std::set<u32> diff = from_entries;
            for (const u32 ea : eh_notgen) diff.erase(ea);
            for (const u32 ea : eh_notgen) {
                if (from_entries.count(ea) == 0) diff.insert(ea);
            }
            const u32 first = diff.empty() ? 0 : *diff.begin();
            return fail("EH not_generated set mismatch: entries.disposition="
                        "not_generated vs eh-runtime.tsv differs at " + hx(first));
        }
        std::set<u32> eh_host_in_entries;
        for (const u32 ea : eh_host) {
            const auto it = entry_by.find(ea);
            if (it != entry_by.end() &&
                it->second->disposition == "host_override") {
                eh_host_in_entries.insert(ea);
            }
        }
        if (eh_host_in_entries != eh_host) {
            return fail("EH host_override set mismatch: eh-runtime.tsv host_override "
                        "vs entries.disposition=host_override intersect EH");
        }
    }
    for (const EhRow& row : eh_rows) {
        const auto it = entry_by.find(row.ea);
        if (it == entry_by.end()) {
            return fail("EH EA " + hx(row.ea) + " is missing from entries-v2.tsv");
        }
        const Entry& e = *it->second;
        if (row.disposition == "not_generated") {
            if (!(e.role == "continuation" || e.role == "label_chunk" ||
                  e.role == "epilog_fragment")) {
                return fail("EH not_generated EA " + hx(row.ea) +
                            " has unexpected role " + e.role);
            }
        }
        if (e.has_owner) {
            const auto owner_it = entry_by.find(e.owner);
            if (owner_it == entry_by.end() ||
                owner_it->second->owner != e.owner) {
                return fail("EH EA " + hx(row.ea) + " owner " + hx(e.owner) +
                            " is not a self-owner entry");
            }
        } else if (e.disposition != "not_generated") {
            return fail("EH EA " + hx(row.ea) +
                        " has owner '-' but disposition != not_generated");
        }
    }

    // ---- Parse ownership-v2.tsv (strict) ----
    std::vector<OwnRow> own_rows;
    std::map<u32, std::vector<const OwnRow*>> own_by_ins;
    std::map<std::pair<u32, u32>, std::string> own_kind;
    const auto& own_lines = files["ownership-v2.tsv"].lines;
    bool own_prev = false;
    std::pair<u32, u32> own_prev_key{0, 0};
    for (std::size_t i = 1; i < own_lines.size(); ++i) {
        const std::vector<std::string> f = split_tabs(own_lines[i]);
        const std::string where = "ownership-v2.tsv line " + std::to_string(i + 1);
        if (f.size() != 3) {
            return fail(where + ": expected 3 columns, got " + std::to_string(f.size()));
        }
        OwnRow row;
        if (!parse_ea_strict(f[0], &row.ins)) return fail(where + ": invalid instruction_ea " + f[0]);
        if (!parse_ea_strict(f[1], &row.owner)) return fail(where + ": invalid owner_ea " + f[1]);
        row.kind = f[2];
        if (!one_of(row.kind, {"normal", "satellite", "switch"})) {
            return fail(where + ": invalid kind " + row.kind);
        }
        const std::pair<u32, u32> key{row.ins, row.owner};
        if (own_prev && !(own_prev_key < key)) {
            return fail(where + ": (instruction_ea, owner_ea) is not strictly "
                        "ascending / duplicated at " + hx(row.ins) + " " + hx(row.owner));
        }
        own_prev = true;
        own_prev_key = key;
        own_kind.emplace(key, row.kind);
        own_rows.push_back(row);
    }
    if (own_rows.empty()) return fail("ownership-v2.tsv: no data rows");
    for (const OwnRow& row : own_rows) {
        own_by_ins[row.ins].push_back(&row);
    }

    // owner validity: owner is a self-owner entry (entry role or unresolved).
    for (const OwnRow& row : own_rows) {
        const auto it = entry_by.find(row.owner);
        if (it == entry_by.end()) {
            return fail("ownership-v2.tsv: owner " + hx(row.owner) +
                        " is not an entries-v2.tsv EA (instruction " +
                        hx(row.ins) + ")");
        }
        const Entry& e = *it->second;
        if (!e.has_owner || e.owner != row.owner) {
            return fail("ownership-v2.tsv: owner " + hx(row.owner) +
                        " is not a self-owner entry (instruction " +
                        hx(row.ins) + ")");
        }
        if (!(entry_role(e.role) || e.role == "unresolved")) {
            return fail("ownership-v2.tsv: owner " + hx(row.owner) +
                        " has non-owner role " + e.role);
        }
        const auto inst_it = entry_by.find(row.ins);
        if (inst_it != entry_by.end()) {
            const Entry& inst = *inst_it->second;
            if (inst.origin == "new_seed") {
                if (!inst.has_owner || row.owner != inst.owner) {
                    return fail("ownership-v2.tsv: new_seed entry " +
                                hx(row.ins) + " owner " + hx(row.owner) +
                                " does not match entries-v2.tsv owner " +
                                (inst.has_owner ? hx(inst.owner) : std::string("-")));
                }
            } else {
                const bool self_owner =
                    entry_role(inst.role) ||
                    (inst.has_owner && inst.owner == inst.ea);
                if (self_owner && row.owner != row.ins) {
                    return fail("ownership-v2.tsv: entry-role instruction " +
                                hx(row.ins) + " is assigned to another owner " +
                                hx(row.owner));
                }
            }
        }
    }

    // Self-owner entries must own their own entry instruction with kind=normal.
    for (const Entry& e : entries) {
        if (!e.has_owner || e.owner != e.ea) continue;
        const auto it = own_kind.find({e.ea, e.ea});
        if (it == own_kind.end()) {
            return fail("missing self-owner ownership row for entry " + hx(e.ea));
        }
        if (it->second != "normal") {
            return fail("self-owner ownership row for entry " + hx(e.ea) +
                        " must be kind=normal");
        }
    }

    // ---- Parse shared-tail-chunk-v2.tsv (strict) ----
    std::vector<SharedRow> shared_rows;
    std::map<u32, std::set<u32>> registry;
    const auto& shared_lines = files["shared-tail-chunk-v2.tsv"].lines;
    bool shared_prev = false;
    u32 shared_prev_ea = 0;
    for (std::size_t i = 1; i < shared_lines.size(); ++i) {
        const std::vector<std::string> f = split_tabs(shared_lines[i]);
        const std::string where =
            "shared-tail-chunk-v2.tsv line " + std::to_string(i + 1);
        if (f.size() != 3) {
            return fail(where + ": expected 3 columns");
        }
        SharedRow row;
        if (!parse_ea_strict(f[0], &row.ins)) {
            return fail(where + ": invalid instruction_ea " + f[0]);
        }
        std::vector<std::string> tokens;
        {
            std::size_t begin = 0;
            while (true) {
                const std::size_t comma = f[1].find(',', begin);
                if (comma == std::string::npos) {
                    tokens.push_back(f[1].substr(begin));
                    break;
                }
                tokens.push_back(f[1].substr(begin, comma - begin));
                begin = comma + 1;
            }
        }
        if (tokens.size() < 2) {
            return fail(where + ": owners must list at least 2 owners");
        }
        u32 prev = 0;
        bool have = false;
        for (const std::string& token : tokens) {
            u32 owner = 0;
            if (!parse_ea_strict(token, &owner)) {
                return fail(where + ": invalid owner " + token);
            }
            if (have && owner <= prev) {
                return fail(where + ": owners are not ascending / duplicated");
            }
            prev = owner;
            have = true;
            row.owners.push_back(owner);
        }
        if (f[2] != "v1-declared-insn") {
            return fail(where + ": source must be v1-declared-insn, got " + f[2]);
        }
        if (shared_prev && row.ins <= shared_prev_ea) {
            return fail(where + ": instruction_ea is not strictly ascending / duplicated");
        }
        shared_prev = true;
        shared_prev_ea = row.ins;
        if (entry_by.find(row.ins) != entry_by.end()) {
            return fail("shared instruction " + hx(row.ins) +
                        " must not be an entries-v2.tsv EA");
        }
        for (const u32 owner : row.owners) {
            const auto it = entry_by.find(owner);
            if (it == entry_by.end()) {
                return fail("shared instruction " + hx(row.ins) + " owner " +
                            hx(owner) + " is not an entries-v2.tsv EA");
            }
            if (!(entry_role(it->second->role) || it->second->owner == owner)) {
                return fail("shared instruction " + hx(row.ins) + " owner " +
                            hx(owner) + " is neither an entry role nor self-owner");
            }
        }
        registry[row.ins] = std::set<u32>(row.owners.begin(), row.owners.end());
        shared_rows.push_back(std::move(row));
    }
    if (shared_rows.empty()) return fail("shared-tail-chunk-v2.tsv: no data rows");

    // ---- I10: registry == group-ranges INSN multi-owner == ownership multi-owner ----
    {
        std::map<u32, std::set<u32>> range_multi;
        for (const auto& [ins, owners] : insn_owners) {
            if (owners.size() > 1) range_multi[ins] = owners;
        }
        for (const auto& [ins, owners] : registry) {
            const auto it = range_multi.find(ins);
            if (it == range_multi.end()) {
                return fail("shared registry instruction " + hx(ins) +
                            " is not a multi-owner INSN in group-ranges.tsv");
            }
            if (it->second != owners) {
                return fail("shared registry owners mismatch for " + hx(ins) +
                            " vs group-ranges.tsv INSN records");
            }
        }
        for (const auto& [ins, owners] : range_multi) {
            (void)owners;
            if (registry.find(ins) == registry.end()) {
                return fail("group-ranges.tsv INSN multi-owner instruction " +
                            hx(ins) + " is missing from shared-tail-chunk-v2.tsv");
            }
        }
    }
    {
        std::map<u32, std::set<u32>> own_multi;
        for (const auto& [ins, rows] : own_by_ins) {
            if (rows.size() > 1) {
                std::set<u32> owners;
                for (const OwnRow* r : rows) owners.insert(r->owner);
                own_multi[ins] = owners;
            }
        }
        for (const auto& [ins, owners] : registry) {
            const auto it = own_multi.find(ins);
            if (it == own_multi.end() || it->second != owners) {
                return fail("shared registry owners mismatch for " + hx(ins) +
                            " vs ownership-v2.tsv");
            }
        }
        for (const auto& [ins, owners] : own_multi) {
            if (registry.find(ins) == registry.end()) {
                std::ostringstream m;
                m << "unregistered multi-owner instruction " << hx(ins) << " owners=";
                bool first = true;
                for (const u32 o : owners) {
                    if (!first) m << ",";
                    m << hx(o);
                    first = false;
                }
                return fail(m.str());
            }
        }
        // Shared-registry instruction rows must all be kind=normal.
        for (const auto& [ins, owners] : registry) {
            (void)owners;
            const auto it = own_by_ins.find(ins);
            if (it == own_by_ins.end()) continue;
            for (const OwnRow* row : it->second) {
                if (row->kind != "normal") {
                    return fail("shared instruction " + hx(ins) +
                                " has non-normal ownership kind " + row->kind);
                }
            }
        }
    }

    // ---- I2: per-owner row count == sum of v1_static_insns of its entries ----
    {
        std::map<u32, u64> expected;
        for (const Entry& e : entries) {
            if (e.origin == "v1_group" && e.has_owner) {
                expected[e.owner] += e.v1_static;
            }
        }
        std::map<u32, u64> actual;
        for (const OwnRow& row : own_rows) ++actual[row.owner];
        if (actual != expected) {
            // find the first differing owner deterministically
            std::set<u32> keys;
            for (const auto& [k, v] : expected) {
                (void)v;
                keys.insert(k);
            }
            for (const auto& [k, v] : actual) {
                (void)v;
                keys.insert(k);
            }
            for (const u32 k : keys) {
                const u64 a = actual.count(k) ? actual[k] : 0;
                const u64 e = expected.count(k) ? expected[k] : 0;
                if (a != e) {
                    return fail("per-owner ownership count mismatch for " + hx(k) +
                                ": ownership=" + std::to_string(a) +
                                " sum(v1_static_insns)=" + std::to_string(e));
                }
            }
            return fail("per-owner ownership count mismatch");
        }
    }

    std::cout << "entry ownership v2 guard: " << entries.size()
              << " entries, " << own_rows.size() << " ownership rows, "
              << shared_rows.size() << " shared instructions, "
              << eh_rows.size() << " EH rows, " << hosts.size()
              << " HOST overrides, " << denies.size() << " DENY rows\n";
    return 0;
}
