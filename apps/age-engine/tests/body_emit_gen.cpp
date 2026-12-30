// Body C++ emitter driver (S1a). Not a CTest and not part of the age-engine
// CLI.
//
// Usage: age_engine_body_emit_gen <PE> <groups.tsv> <outdir>
//                                  <manual-overrides.tsv|-> <group-ranges.tsv|->
//                                  <indirect-overrides.tsv|->
//                                  <import-contracts.tsv|->
//                                  <shim-manifest.tsv|->
//                                  <host-overrides.tsv|->
//                                  <eh-runtime.tsv|->
//                                  <entries-v2.tsv>
//
// All positional arguments are required (pass "-" to disable an optional TSV).
// entries-v2.tsv is required from Stage 3 on: only its `ea` and `fence`
// columns are read, and the EAs with fence=="yes" form the body extent fence
// F (disposition is not consulted). ownership-v2.tsv and
// shared-tail-chunk-v2.tsv are not read by this driver.
//
// Two passes over the frozen group table:
//   1) import-thunk classification -> ranges (extent for proc, union with the
//      sidecar RANGE/INSN expansion; sidecar for collapsed/label) -> hull ->
//      scan_body_function -> caller completion / manual override / tail
//      inheritance -> resolve_body_abi;
//   2) emit functions in EA order and write functions_00..15.cpp,
//      functions.hpp, support.hpp, manifest.tsv, manual.tsv,
//      incompatible.tsv and indirect_calls.tsv.
// Output is deterministic (LF, no timestamps or absolute paths).

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "analysis/thunk_classification.h"
#include "codegen/decode.h"
#include "codegen/emit/codegen_ir_data.h"
#include "codegen/emit/emit.h"
#include "codegen/emit/eh_runtime.h"
#include "codegen/emit/host_overrides.h"
#include "codegen/function_extent.h"
#include "codegen/ir.h"
#include "loader/pe_image.h"

#include "body_emit_driver_support.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::analysis;
using namespace age::engine::codegen;
using namespace age::engine::loader;
using namespace age::engine::codegen::emit;

constexpr ModuleId kModuleId = 1;
constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

std::string hex_ea(guest_ea value) { return hex32(static_cast<u32>(value)); }

std::string hex8(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

std::string escape_field(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        if (ch == '\t' || ch == '\n' || ch == '\r') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool read_text_file(const std::string& path, std::string* out,
                    std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *error = "cannot open input file: " + path;
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) {
        *error = "failed while reading input file: " + path;
        return false;
    }
    *out = std::move(text);
    return true;
}

bool read_pe_byte(const PeImage& image, guest_ea ea, u8* out,
                  std::string* error) {
    if (ea < image.image_base) {
        *error = "address below image base";
        return false;
    }
    const u64 rva64 = static_cast<u64>(ea) - image.image_base;
    if (rva64 >= static_cast<u64>(image.size_of_image) ||
        rva64 > 0xFFFFFFFFull) {
        *error = "address outside image";
        return false;
    }
    const u32 rva = static_cast<u32>(rva64);
    const PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        *error = "address not in an executable section";
        return false;
    }
    const u32 within = rva - section->va;
    const u32 visible = std::min(section->raw_size, section->vsize);
    if (within >= visible) {
        *error = "address not raw-backed";
        return false;
    }
    u32 file_offset = 0;
    if (!image.rva_to_file_offset(rva, &file_offset) ||
        file_offset >= image.bytes.size()) {
        *error = "cannot map address to file bytes";
        return false;
    }
    *out = image.bytes[file_offset];
    return true;
}

bool read_pe_window(const PeImage& image, guest_ea ea, std::size_t max_len,
                    std::vector<u8>* out, std::string* error) {
    out->clear();
    out->reserve(max_len);
    for (std::size_t i = 0; i < max_len; ++i) {
        u8 byte = 0;
        if (!read_pe_byte(image, static_cast<guest_ea>(ea + i), &byte, error)) {
            break;
        }
        out->push_back(byte);
    }
    return !out->empty();
}

struct SidecarRange {
    guest_ea begin = 0;
    guest_ea end = 0;
};

struct GroupSidecar {
    std::map<guest_ea, std::vector<SidecarRange>> ranges;
    std::map<guest_ea, std::vector<guest_ea>> insns;
};

bool parse_hex_u32(std::string_view text, u32* out) {
    if (text.size() > 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
        text.remove_prefix(2);
    }
    if (text.empty()) return false;
    const std::string s(text);
    char* end = nullptr;
    const unsigned long long value = std::strtoull(s.c_str(), &end, 16);
    if (end == nullptr || *end != '\0' || value > 0xFFFFFFFFull) {
        return false;
    }
    *out = static_cast<u32>(value);
    return true;
}

bool load_group_sidecar(const std::string& path, GroupSidecar* out,
                        std::string* error) {
    std::string text;
    if (!read_text_file(path, &text, error)) return false;
    GroupSidecar parsed;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        std::size_t end = text.find('\n', begin);
        const bool last = end == std::string::npos;
        if (last) end = text.size();
        ++line_number;
        std::string line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] != '#' && line.rfind("record\t", 0) != 0) {
            std::vector<std::string> fields;
            std::size_t field_begin = 0;
            while (true) {
                const std::size_t tab = line.find('\t', field_begin);
                if (tab == std::string::npos) {
                    fields.push_back(line.substr(field_begin));
                    break;
                }
                fields.push_back(line.substr(field_begin, tab - field_begin));
                field_begin = tab + 1;
            }
            if (fields.size() < 3) {
                *error = "sidecar line " + std::to_string(line_number) +
                         " has too few fields";
                return false;
            }
            u32 group_ea = 0;
            u32 a = 0;
            if (!parse_hex_u32(fields[1], &group_ea) ||
                !parse_hex_u32(fields[2], &a)) {
                *error = "sidecar line " + std::to_string(line_number) +
                         " has an invalid EA";
                return false;
            }
            if (fields[0] == "RANGE") {
                if (fields.size() < 4) {
                    *error = "sidecar RANGE line has no end";
                    return false;
                }
                u32 b = 0;
                if (!parse_hex_u32(fields[3], &b)) {
                    *error = "sidecar RANGE line has an invalid end";
                    return false;
                }
                parsed.ranges[group_ea].push_back(
                    SidecarRange{static_cast<guest_ea>(a),
                                 static_cast<guest_ea>(b)});
            } else if (fields[0] == "INSN") {
                parsed.insns[group_ea].push_back(static_cast<guest_ea>(a));
            } else {
                *error = "sidecar line has unknown record type";
                return false;
            }
        }
        if (last) break;
        begin = end + 1;
    }
    for (auto& [ea, ranges] : parsed.ranges) {
        (void)ea;
        std::sort(ranges.begin(), ranges.end(),
                  [](const SidecarRange& x, const SidecarRange& y) {
                      return x.begin < y.begin ||
                             (x.begin == y.begin && x.end < y.end);
                  });
    }
    for (auto& [ea, insns] : parsed.insns) {
        (void)ea;
        std::sort(insns.begin(), insns.end());
        insns.erase(std::unique(insns.begin(), insns.end()), insns.end());
    }
    *out = std::move(parsed);
    return true;
}

bool collect_sidecar_intervals(const PeImage& image, guest_ea group_ea,
                               const GroupSidecar& sidecar,
                               std::vector<SidecarRange>* intervals,
                               std::string* error) {
    const auto base_it = sidecar.ranges.find(group_ea);
    if (base_it != sidecar.ranges.end()) {
        for (const SidecarRange& range : base_it->second) {
            if (range.end > range.begin) intervals->push_back(range);
        }
    }
    const auto insn_it = sidecar.insns.find(group_ea);
    if (insn_it != sidecar.insns.end()) {
        const std::vector<guest_ea>& insns = insn_it->second;
        for (std::size_t i = 0; i < insns.size(); ++i) {
            const guest_ea ea = insns[i];
            guest_ea end = 0;
            std::vector<u8> window;
            std::string read_error;
            if (read_pe_window(image, ea, 15, &window, &read_error)) {
                const DecodeResult decoded = decode_instruction(
                    std::span<const u8>(window.data(), window.size()), ea);
                if (decoded.ok() && decoded.insn->length != 0) {
                    end = static_cast<guest_ea>(ea + decoded.insn->length);
                }
            }
            if (end == 0 && i + 1 < insns.size() && insns[i + 1] > ea &&
                insns[i + 1] - ea <= 15) {
                end = insns[i + 1];
            }
            if (end == 0) {
                *error = "cannot decode sidecar instruction " + hex_ea(ea);
                return false;
            }
            intervals->push_back(SidecarRange{ea, end});
        }
    }
    return true;
}

// Normalize intervals (sort, merge overlapping/touching, dedupe), ensure the
// entry is covered, order an entry range first for scan_body_function, and
// read the hull bytes.
bool build_ranges(const PeImage& image, guest_ea group_ea,
                  std::vector<SidecarRange> intervals,
                  std::vector<CodeRange>* ranges, std::vector<u8>* hull,
                  guest_ea* hull_base, std::string* error) {
    intervals.erase(
        std::remove_if(intervals.begin(), intervals.end(),
                       [](const SidecarRange& range) {
                           return range.end <= range.begin;
                       }),
        intervals.end());
    if (intervals.empty()) {
        *error = "no ranges";
        return false;
    }
    std::sort(intervals.begin(), intervals.end(),
              [](const SidecarRange& a, const SidecarRange& b) {
                  return a.begin < b.begin ||
                         (a.begin == b.begin && a.end < b.end);
              });
    std::vector<SidecarRange> merged;
    for (const SidecarRange& interval : intervals) {
        if (!merged.empty() && interval.begin <= merged.back().end) {
            if (interval.end > merged.back().end) {
                merged.back().end = interval.end;
            }
        } else {
            merged.push_back(interval);
        }
    }
    std::vector<SidecarRange> ordered;
    bool entry_found = false;
    for (const SidecarRange& interval : merged) {
        if (interval.begin <= group_ea && group_ea < interval.end) {
            if (interval.begin < group_ea) {
                ordered.push_back(SidecarRange{interval.begin, group_ea});
            }
            ordered.push_back(SidecarRange{group_ea, interval.end});
            entry_found = true;
        } else {
            ordered.push_back(interval);
        }
    }
    if (!entry_found) {
        *error = "ranges do not cover the group entry";
        return false;
    }
    std::size_t entry_index = ordered.size();
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        if (ordered[i].begin == group_ea) {
            entry_index = i;
            break;
        }
    }
    if (entry_index == ordered.size()) {
        *error = "ranges do not begin at the group entry";
        return false;
    }
    const SidecarRange entry_range = ordered[entry_index];
    ordered.erase(ordered.begin() + static_cast<std::ptrdiff_t>(entry_index));
    std::sort(ordered.begin(), ordered.end(),
              [](const SidecarRange& a, const SidecarRange& b) {
                  return a.begin < b.begin;
              });
    ordered.insert(ordered.begin(), entry_range);
    guest_ea min_begin = ordered.front().begin;
    guest_ea max_end = ordered.front().end;
    for (const SidecarRange& range : ordered) {
        min_begin = std::min(min_begin, range.begin);
        max_end = std::max(max_end, range.end);
    }
    hull->assign(static_cast<std::size_t>(max_end - min_begin), 0);
    ranges->clear();
    for (const SidecarRange& range : ordered) {
        CodeRange code;
        code.module = 1;
        code.role = RangeRole::NormalBody;
        code.begin = range.begin;
        code.end = range.end;
        ranges->push_back(code);
        for (guest_ea ea = range.begin; ea < range.end; ++ea) {
            u8 byte = 0;
            if (!read_pe_byte(image, ea, &byte, error)) return false;
            (*hull)[static_cast<std::size_t>(ea - min_begin)] = byte;
        }
    }
    *hull_base = min_begin;
    return true;
}

struct FunctionInput {
    guest_ea ea = 0;
    std::string symbol;
    u64 static_insns = 0;
    std::string kind = "proc";
    std::string parent = "-";
    std::string owner = "-";
};

bool parse_ea(const std::string& text, guest_ea* out) {
    if (text.empty()) return false;
    const bool hex = text.size() > 2 && text[0] == '0' &&
                     (text[1] == 'x' || text[1] == 'X');
    const int base = hex ? 16 : 10;
    const std::string digits = hex ? text.substr(2) : text;
    if (digits.empty()) return false;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(digits.c_str(), &end, base);
    if (end == nullptr || *end != '\0' || value == 0 ||
        value > 0xFFFFFFFFull) {
        return false;
    }
    *out = static_cast<guest_ea>(value);
    return true;
}

bool parse_u64(const std::string& text, u64* out) {
    if (text.empty()) return false;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') return false;
    *out = static_cast<u64>(value);
    return true;
}

bool parse_functions_tsv(const std::string& text,
                         std::vector<FunctionInput>* out, std::string* error) {
    std::string_view view(text);
    if (view.size() >= 3 &&
        static_cast<unsigned char>(view[0]) == 0xEF &&
        static_cast<unsigned char>(view[1]) == 0xBB &&
        static_cast<unsigned char>(view[2]) == 0xBF) {
        view.remove_prefix(3);
    }
    if (view.empty()) {
        *error = "input TSV is empty";
        return false;
    }
    std::vector<FunctionInput> rows;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    bool header_seen = false;
    while (begin <= view.size()) {
        std::size_t end = view.find('\n', begin);
        const bool last = end == std::string_view::npos;
        if (last) end = view.size();
        ++line_number;
        std::string_view line = view.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) {
            if (last && begin == view.size()) break;
            *error = "empty line at input line " + std::to_string(line_number);
            return false;
        }
        std::vector<std::string_view> fields;
        std::size_t field_begin = 0;
        while (true) {
            const std::size_t tab = line.find('\t', field_begin);
            if (tab == std::string_view::npos) {
                fields.push_back(line.substr(field_begin));
                break;
            }
            fields.push_back(line.substr(field_begin, tab - field_begin));
            field_begin = tab + 1;
        }
        if (!header_seen && field_begin != 0 && fields.size() == 6 &&
            fields[0] == "ea" && fields[2] == "kind") {
            header_seen = true;
            if (last) break;
            begin = end + 1;
            continue;
        }
        if (fields.size() != 3 && fields.size() != 6) {
            *error = "input line " + std::to_string(line_number) + " has " +
                     std::to_string(fields.size()) +
                     " tab-separated fields (expected 3 or 6)";
            return false;
        }
        FunctionInput input;
        if (!parse_ea(std::string(fields[0]), &input.ea)) {
            *error = "input line " + std::to_string(line_number) +
                     " has an invalid/non-zero EA: " +
                     std::string(fields[0]);
            return false;
        }
        input.symbol = std::string(fields[1]);
        if (input.symbol.empty()) {
            *error = "input line " + std::to_string(line_number) +
                     " has an empty symbol";
            return false;
        }
        const std::string_view static_field =
            fields.size() == 6 ? fields[3] : fields[2];
        if (fields.size() == 6) {
            input.kind = std::string(fields[2]);
            input.parent = std::string(fields[4]);
            input.owner = std::string(fields[5]);
            if (input.kind != "proc" && input.kind != "collapsed" &&
                input.kind != "label") {
                *error = "input line " + std::to_string(line_number) +
                         " has an invalid kind: " + input.kind;
                return false;
            }
        }
        if (!parse_u64(std::string(static_field), &input.static_insns)) {
            *error = "input line " + std::to_string(line_number) +
                     " has an invalid static_insns: " +
                     std::string(static_field);
            return false;
        }
        rows.push_back(std::move(input));
        if (last) break;
        begin = end + 1;
    }
    if (rows.empty()) {
        *error = "input TSV has no data rows";
        return false;
    }
    std::sort(rows.begin(), rows.end(),
              [](const FunctionInput& a, const FunctionInput& b) {
                  return a.ea < b.ea;
              });
    for (std::size_t i = 1; i < rows.size(); ++i) {
        if (rows[i - 1].ea == rows[i].ea) {
            *error = "duplicate input EA " + hex_ea(rows[i].ea);
            return false;
        }
    }
    *out = std::move(rows);
    return true;
}

struct EntryV2Meta {
    guest_ea ea = 0;
    std::string role;
    std::string disposition;
    guest_ea owner_ea = 0;
    bool has_owner_ea = false;
    guest_ea tail_target_ea = 0;
    bool has_tail_target_ea = false;
    std::string evidence_class;
    std::string seed_class;
    std::string seed_strong;
    bool fence = false;
};

bool load_entries_v2_fence(
    const std::string& path, const std::vector<FunctionInput>& inputs,
    std::vector<guest_ea>* out,
    std::map<std::uint32_t, std::uint32_t>* tail_targets_out,
    std::vector<EntryV2Meta>* meta_out,
    std::string* error) {
    constexpr std::string_view kHeaderV2 =
        "ea\trole\tdisposition\towner_ea\ttail_target_ea\tevidence_class\t"
        "seed_class\tseed_strong\tv1_kind\tv1_status\tv1_static_insns\tfence";
    constexpr std::string_view kHeaderV21 =
        "ea\trole\tdisposition\towner_ea\ttail_target_ea\tevidence_class\t"
        "seed_class\tseed_strong\tv1_kind\tv1_status\tv1_static_insns\tfence\t"
        "origin\tv2_insns";
    std::string text;
    if (!read_text_file(path, &text, error)) return false;
    if (text.find('\r') != std::string::npos) {
        *error = "entries-v2 " + path + " contains CR (expected LF)";
        return false;
    }
    if (text.empty() || text.back() != '\n') {
        *error = "entries-v2 " + path + " does not end with a newline";
        return false;
    }
    std::set<guest_ea> input_eas;
    for (const FunctionInput& input : inputs) input_eas.insert(input.ea);
    std::set<guest_ea> seen;
    std::set<guest_ea> fence;
    std::map<std::uint32_t, std::uint32_t> tail_targets;
    std::size_t expected_cols = 0;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        const std::size_t end = text.find('\n', begin);
        const std::string line = text.substr(begin, end - begin);
        ++line_number;
        if (line.empty()) {
            *error = "entries-v2 " + path + " has an empty line at line " +
                     std::to_string(line_number);
            return false;
        }
        if (line_number == 1) {
            if (line == kHeaderV2) {
                expected_cols = 12;
            } else if (line == kHeaderV21) {
                expected_cols = 14;
            } else {
                *error = "entries-v2 " + path + " has an unexpected header";
                return false;
            }
        } else {
            std::vector<std::string_view> fields;
            std::string_view view(line);
            std::size_t field_begin = 0;
            while (true) {
                const std::size_t tab = view.find('\t', field_begin);
                if (tab == std::string_view::npos) {
                    fields.push_back(view.substr(field_begin));
                    break;
                }
                fields.push_back(
                    view.substr(field_begin, tab - field_begin));
                field_begin = tab + 1;
            }
            if (fields.size() != expected_cols) {
                *error = "entries-v2 " + path + " line " +
                         std::to_string(line_number) + " has " +
                         std::to_string(fields.size()) +
                         " tab-separated fields (expected " +
                         std::to_string(expected_cols) + ")";
                return false;
            }
            u32 ea32 = 0;
            if (!parse_hex_u32(fields[0], &ea32)) {
                *error = "entries-v2 " + path + " line " +
                         std::to_string(line_number) + " has an invalid EA: " +
                         std::string(fields[0]);
                return false;
            }
            const guest_ea ea = static_cast<guest_ea>(ea32);
            if (fields[11] != "yes" && fields[11] != "no") {
                *error = "entries-v2 " + path + " line " +
                         std::to_string(line_number) +
                         " has an invalid fence value: " +
                         std::string(fields[11]);
                return false;
            }
            if (expected_cols == 12) {
                if (input_eas.count(ea) == 0) {
                    *error = "entries-v2 " + path + " has EA " + hex_ea(ea) +
                             " not present in the input group table";
                    return false;
                }
            } else {
                const std::string_view origin = fields[12];
                if (origin != "v1_group" && origin != "new_seed") {
                    *error = "entries-v2 " + path + " line " +
                             std::to_string(line_number) +
                             " has an invalid origin value: " +
                             std::string(origin);
                    return false;
                }
                if (origin == "v1_group" && input_eas.count(ea) == 0) {
                    *error = "entries-v2 " + path + " line " +
                             std::to_string(line_number) +
                             " has v1_group EA " + hex_ea(ea) +
                             " not present in the input group table";
                    return false;
                }
            }
            if (!seen.insert(ea).second) {
                *error = "entries-v2 " + path + " has duplicate EA " +
                         hex_ea(ea);
                return false;
            }
            if (fields[11] == "yes") fence.insert(ea);
            EntryV2Meta meta;
            meta.ea = ea;
            meta.role = std::string(fields[1]);
            meta.disposition = std::string(fields[2]);
            if (fields[3] != "-") {
                u32 owner_ea32 = 0;
                if (!parse_hex_u32(fields[3], &owner_ea32)) {
                    *error = "entries-v2 " + path + " line " +
                             std::to_string(line_number) +
                             " has an invalid owner_ea: " +
                             std::string(fields[3]);
                    return false;
                }
                meta.owner_ea = static_cast<guest_ea>(owner_ea32);
                meta.has_owner_ea = true;
            }
            meta.evidence_class = std::string(fields[5]);
            meta.seed_class = std::string(fields[6]);
            meta.seed_strong = std::string(fields[7]);
            meta.fence = (fields[11] == "yes");
            if (fields[4] != "-") {
                u32 tail_ea32 = 0;
                if (!parse_hex_u32(fields[4], &tail_ea32)) {
                    *error = "entries-v2 " + path + " line " +
                             std::to_string(line_number) +
                             " has an invalid tail_target_ea: " +
                             std::string(fields[4]);
                    return false;
                }
                meta.tail_target_ea = static_cast<guest_ea>(tail_ea32);
                meta.has_tail_target_ea = true;
                u64 static_insns = 0;
                const bool is_small_tail =
                    parse_u64(std::string(fields[10]), &static_insns) &&
                    static_insns > 0 && static_insns <= 8;
                if (fields[1] == "thunk.tail" ||
                    fields[1] == "thunk.adjustor" || is_small_tail) {
                    tail_targets[ea32] = tail_ea32;
                }
            }
            if (meta_out != nullptr) meta_out->push_back(std::move(meta));
        }
        begin = end + 1;
    }
    for (const guest_ea ea : input_eas) {
        if (seen.count(ea) == 0) {
            *error = "entries-v2 " + path + " is missing input group EA " +
                     hex_ea(ea);
            return false;
        }
    }
    out->assign(fence.begin(), fence.end());
    if (tail_targets_out != nullptr) {
        *tail_targets_out = std::move(tail_targets);
    }
    return true;
}

bool write_temp_file(const std::filesystem::path& path,
                     const std::string& content, std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        *error = "cannot open temporary output: " + path.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out) {
        *error = "failed while writing temporary output: " + path.string();
        return false;
    }
    return true;
}

std::string gap_kind_name(FunctionExtentGapKind kind) {
    switch (kind) {
        case FunctionExtentGapKind::IndirectJmp: return "IndirectJmp";
        case FunctionExtentGapKind::UnsupportedControlFlow:
            return "UnsupportedControlFlow";
        case FunctionExtentGapKind::DecodeFailed: return "DecodeFailed";
        case FunctionExtentGapKind::OverlappingInstruction:
            return "OverlappingInstruction";
        case FunctionExtentGapKind::TargetNotExecutable:
            return "TargetNotExecutable";
        case FunctionExtentGapKind::FallthroughNotExecutable:
            return "FallthroughNotExecutable";
        case FunctionExtentGapKind::TargetBeforeEntry:
            return "TargetBeforeEntry";
        case FunctionExtentGapKind::EdgeIntoNonNormalWindow:
            return "EdgeIntoNonNormalWindow";
        case FunctionExtentGapKind::ConditionalBranchToOtherFunction:
            return "ConditionalBranchToOtherFunction";
        case FunctionExtentGapKind::FallthroughIntoOtherFunction:
            return "FallthroughIntoOtherFunction";
    }
    return "?";
}

std::string offsets_text(const std::vector<u32>& offsets) {
    if (offsets.empty()) return "-";
    std::string text;
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        if (i != 0) text += ",";
        text += std::to_string(offsets[i]);
    }
    return text;
}

std::string cleanup_name(CleanupOwner owner) {
    if (owner == CleanupOwner::Callee) return "Callee";
    if (owner == CleanupOwner::Caller) return "Caller";
    return "Unknown";
}

struct Prepared {
    FunctionInput input;
    bool import_thunk = false;
    // Entry is exactly `FF 25 <iat_slot>` (pure IAT thunk), regardless of the
    // group kind. Proc entries are classified before decoding and set
    // import_thunk; collapsed/label entries still decode their 6-byte body.
    bool iat_thunk_entry = false;
    guest_ea iat_thunk_slot = 0;
    std::string import_reason;
    guest_ea import_slot = 0;
    bool extent_attempted = false;
    bool extent_ok = false;
    bool extent_complete = false;
    bool hull_ok = false;
    bool scan_ok = false;
    std::string prep_reason;
    std::string prep_detail;
    std::string gap_detail;
    BodyFunctionScan scan;
    // Ranges/hull used for the ABI scan and the caller-evidence pass (the
    // skeleton flow: extent for proc, sidecar for collapsed/label).
    std::vector<CodeRange> scan_ranges;
    std::vector<u8> scan_hull;
    guest_ea scan_hull_base = 0;
    // Ranges/hull handed to the emitter. For proc groups these are the extent
    // ranges unioned with the sidecar RANGE/INSN expansion, so function
    // chunks are never dropped from the lowering.
    std::vector<CodeRange> ranges;
    std::vector<u8> hull;
    guest_ea hull_base = 0;
    // Switch jump-table facts recovered alongside the proc extent. Kept in
    // Prepared so the BodyInput/EmitInput spans stay valid for both passes.
    std::vector<SwitchTableFact> switch_tables;
};

struct Entry {
    BodyRegCompletion completion;
    BodyAbiResolution resolution;
    // Tail candidates store their own resolved ABI so the entry-stack merge
    // (complete_tail_stack_abi) can keep the caller register ABI/body facts.
    BodyAbiResolution own_resolution;
    const BodyAbiFacts* caller_facts = nullptr;
    guest_ea inherit_target = 0;
    bool pending = false;
    bool entry_stack_tail = false;
    std::string deny_reason;
};

// True when the entry basic block overwrites `reg` (explicit write without
// reading it first) before any control-flow boundary. Used when inheriting a
// tail-jump target's ABI so a forwarder that sets ECX/EDX itself (e.g. an
// atexit destructor thunk `mov ecx, imm; jmp dtor`) does not inherit a bogus
// incoming register parameter from the target.
bool entry_block_overwrites_reg_before_use(const Prepared& p, Gpr32 reg) {
    if (!p.scan_ok || p.scan_hull.empty() ||
        p.input.ea < p.scan_hull_base) {
        return false;
    }
    const u8 bit = static_cast<u8>(1u << static_cast<unsigned>(reg));
    guest_ea ea = p.input.ea;
    const guest_ea hull_end =
        p.scan_hull_base + static_cast<guest_ea>(p.scan_hull.size());
    for (int step = 0; step < 16 && ea < hull_end; ++step) {
        const std::size_t off = static_cast<std::size_t>(ea - p.scan_hull_base);
        const DecodeResult dr = decode_instruction(
            std::span<const u8>(p.scan_hull.data() + off,
                                p.scan_hull.size() - off),
            ea);
        if (!dr.ok() || dr.insn->length == 0) return false;
        const DecodedInsn& insn = *dr.insn;
        if ((insn.gpr_read_mask & bit) != 0) return false;
        if ((insn.visible_gpr_write_mask & bit) != 0) return true;
        if (insn.flow != FlowClass::None) return false;
        ea += insn.length;
    }
    return false;
}

struct ManualRow {
    guest_ea func_ea = 0;
    std::string symbol;
    guest_ea spot_ea = 0;
    u8 spot_len = 0;
    std::string mnemonic;
    std::string reason;
    std::string op_class;
    std::string form;
    std::string action;
    std::string detail;
};

struct NotGeneratedRow {
    const FunctionInput* input = nullptr;
    std::string eh_class;
    std::string note;
};

void print_usage() {
    std::cerr << "Usage: age_engine_body_emit_gen <PE> <groups.tsv> <outdir> "
                 "[manual-overrides.tsv|-] [group-ranges.tsv|-] "
                 "[indirect-overrides.tsv|-] [import-contracts.tsv|-] "
                 "[shim-manifest.tsv|-] [host-overrides.tsv|-] "
                 "[eh-runtime.tsv|-] <entries-v2.tsv>\n"
              << "  Writes functions_00..15.cpp, functions.hpp, "
                 "guest_dispatch_table.cpp, host_link_anchor.cpp, support.hpp, "
                 "manifest.tsv, manual.tsv, incompatible.tsv and "
                 "indirect_calls.tsv into outdir.\n"
              << "  Indirect overrides TSV: strictly 9 tab-separated columns "
                 "(call_ea ecx edx eax ebx esi edi stack_args note); a "
                 "trailing empty note is allowed.\n"
              << "  Import contracts TSV: strict 10 tab-separated columns "
                 "(slot_ea dll import_key listing_name proto_conv proto_nargs "
                 "varargs stack_slots status prototype); '-' keeps the S2c "
                 "call-site-inference behavior.\n"
              << "  Shim manifest TSV: optional Win32 shim identities "
                 "(slot_ea ... cpp_name ... disposition ... prototype ...); "
                 "'-' disables it; otherwise an explicit path is used.\n"
              << "  Host overrides TSV: HOST<TAB>ea<TAB>reason<TAB>note; those "
                 "bodies are hand-written (no emitted body) but keep their "
                 "prototype and dispatch-table entry. Requires "
                 "resolution.generated == true for every listed EA.\n"
              << "  EH runtime TSV: EH<TAB>ea<TAB>class<TAB>disposition<TAB>"
                 "note (optional exact header line); '-': no EH plan (legacy "
                 "behavior). host_override entries abort on direct call/"
                 "tail-jmp; not_generated entries are filtered out of the "
                 "emitted output and a direct reference is a build error "
                 "(exit 2). Cross-checked against groups/host-overrides/"
                 "manual-overrides.\n"
              << "  Entries v2 TSV (required from Stage 3 on): exact 12-column "
                 "header; only `ea` and `fence` are read. EAs with fence=yes "
                 "form the extent fence set F; every group EA must appear "
                 "exactly once. disposition is not consulted, and "
                 "ownership-v2.tsv / shared-tail-chunk-v2.tsv are not read. "
                 "The ABI tail target whitelist is unchanged.\n";
}

}  // namespace

int main(int argc, char** argv) {
    bool optimistic_indirect_pending = false;
    if (const char* env = std::getenv("AGE_ENGINE_OPTIMISTIC_PENDING")) {
        if (std::string_view(env) == "1") {
            optimistic_indirect_pending = true;
        }
    }
    std::vector<char*> pos_argv;
    pos_argv.reserve(static_cast<std::size_t>(argc));
    pos_argv.push_back(argv[0]);
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--optimistic-indirect-pending") {
            optimistic_indirect_pending = true;
        } else {
            pos_argv.push_back(argv[i]);
        }
    }
    argc = static_cast<int>(pos_argv.size());
    argv = pos_argv.data();
    if (argc != 12) {
        print_usage();
        return 2;
    }
    const std::string exe_path = argv[1];
    const std::string tsv_path = argv[2];
    const std::string out_dir_text = argv[3];
    std::string override_path = argc >= 5 ? argv[4] : std::string();
    if (override_path == "-") override_path.clear();
    std::string sidecar_path = argc >= 6 ? argv[5] : std::string();
    if (sidecar_path == "-") sidecar_path.clear();
    std::string indirect_override_path = argc >= 7 ? argv[6] : std::string();
    if (indirect_override_path == "-") indirect_override_path.clear();
    std::string import_contract_path = argc >= 8 ? argv[7] : std::string();
    if (import_contract_path == "-") import_contract_path.clear();
    bool auto_shim_manifest = argc < 9;
    std::string shim_manifest_path = argc >= 9 ? argv[8] : std::string();
    if (shim_manifest_path == "-") {
        shim_manifest_path.clear();
        auto_shim_manifest = false;
    }
    std::string host_override_path = argc >= 10 ? argv[9] : std::string();
    if (host_override_path == "-") host_override_path.clear();
    std::string eh_runtime_path = argc >= 11 ? argv[10] : std::string();
    if (eh_runtime_path == "-") eh_runtime_path.clear();
    std::string entries_v2_path = argc >= 12 ? argv[11] : std::string();
    if (out_dir_text.empty()) {
        std::cerr << "output directory is required\n";
        return 2;
    }

    std::string error;
    std::string tsv_text;
    if (!read_text_file(tsv_path, &tsv_text, &error)) {
        std::cerr << "[body-emit-gen] " << error << "\n";
        return 2;
    }
    std::vector<FunctionInput> inputs;
    if (!parse_functions_tsv(tsv_text, &inputs, &error)) {
        std::cerr << "[body-emit-gen] " << error << "\n";
        return 2;
    }
    std::vector<guest_ea> fence_entries;
    std::map<std::uint32_t, std::uint32_t> tail_targets_v2;
    std::vector<EntryV2Meta> entries_v2_meta;
    if (!load_entries_v2_fence(entries_v2_path, inputs, &fence_entries,
                               &tail_targets_v2, &entries_v2_meta, &error)) {
        std::cerr << "[body-emit-gen] " << error << "\n";
        return 2;
    }

    ManualAbiOverride overrides;
    bool have_overrides = false;
    if (!override_path.empty()) {
        if (!load_manual_overrides_file(override_path, &overrides, &error)) {
            std::cerr << "[body-emit-gen] " << error << "\n";
            return 2;
        }
        have_overrides = true;
    }

    HostBodyOverrides host_overrides;
    bool have_host_overrides = false;
    if (!host_override_path.empty()) {
        if (!load_host_overrides_file(host_override_path, &host_overrides,
                                      &error)) {
            std::cerr << "[body-emit-gen] " << error << "\n";
            return 2;
        }
        have_host_overrides = true;
    }

    EhRuntimePlan eh_runtime_plan;
    bool have_eh_runtime = false;
    if (!eh_runtime_path.empty()) {
        if (!load_eh_runtime_file(eh_runtime_path, &eh_runtime_plan, &error)) {
            std::cerr << "[body-emit-gen] " << error << "\n";
            return 2;
        }
        have_eh_runtime = true;
    }

    GroupSidecar sidecar;
    bool have_sidecar = false;
    if (!sidecar_path.empty()) {
        if (!load_group_sidecar(sidecar_path, &sidecar, &error)) {
            std::cerr << "[body-emit-gen] " << error << "\n";
            return 2;
        }
        have_sidecar = true;
    }

    std::vector<IndirectOverride> indirect_overrides;
    if (!indirect_override_path.empty()) {
        if (!body_emit_driver::load_indirect_overrides_file(
                indirect_override_path, &indirect_overrides, &error)) {
            std::cerr << "[body-emit-gen] " << error << "\n";
            return 2;
        }
    }

    PeImage image;
    std::string load_error;
    if (!load_pe_file(exe_path, image, &load_error)) {
        std::cerr << "[body-emit-gen] PE load failed: " << load_error << "\n";
        return 1;
    }

    // S2c-r2: optional frozen import-contract TSV -> EmitTargetIndex. Omitted
    // or '-' keeps target_index == nullptr (S2c-compatible behavior).
    std::vector<EmitImportContract> import_contracts;
    std::vector<EmitAbsSlot> abs_slots;
    std::vector<EmitCodeRange> code_ranges;
    EmitTargetIndex target_index;
    bool target_enabled = false;
    if (!import_contract_path.empty()) {
        std::vector<body_emit_driver::ExpectedImport> expected;
        expected.reserve(image.imports.size());
        for (const ImportSlot& slot : image.imports) {
            body_emit_driver::ExpectedImport item;
            item.slot_ea = slot.slot_ea;
            item.dll = slot.dll_name;
            item.by_ordinal = slot.key.by_ordinal;
            item.ordinal = slot.key.ordinal;
            item.name = slot.key.name;
            expected.push_back(std::move(item));
        }
        std::size_t missing_contracts = 0;
        if (!body_emit_driver::load_import_contracts_file(
                import_contract_path, expected, image.sha256,
                &import_contracts, &missing_contracts, &error)) {
            std::cerr << "[body-emit-gen] " << error << "\n";
            return 2;
        }
        // Win32 shim manifest: attach the cpp_name identity and fixed stack
        // shape to the parsed import contracts. The argument is optional;
        // when omitted the checked-in manifest is auto-detected from the repo
        // cwd or the executable location. '-' disables manifest consumption.
        std::string shim_manifest_file = shim_manifest_path;
        if (shim_manifest_file.empty() && auto_shim_manifest) {
            std::vector<std::string> candidates = {
                "apps/age-engine/shim/generated/manifest.tsv",
                "shim/generated/manifest.tsv",
            };
            std::error_code ec;
            const std::filesystem::path exe_dir =
                std::filesystem::path(argv[0]).parent_path();
            candidates.push_back(
                (exe_dir / ".." / ".." / "shim" / "generated" / "manifest.tsv")
                    .lexically_normal()
                    .string());
            candidates.push_back(
                (exe_dir / ".." / "shim" / "generated" / "manifest.tsv")
                    .lexically_normal()
                    .string());
            for (const std::string& candidate : candidates) {
                if (std::filesystem::is_regular_file(candidate, ec)) {
                    shim_manifest_file = candidate;
                    break;
                }
            }
        }
        if (!shim_manifest_file.empty()) {
            std::vector<body_emit_driver::EmitShimManifestEntry> manifest;
            if (!body_emit_driver::load_import_shim_manifest_file(
                    shim_manifest_file, &manifest, &error)) {
                std::cerr << "[body-emit-gen] " << error << "\n";
                return 2;
            }
            std::size_t applied = 0;
            if (!body_emit_driver::apply_import_shim_manifest(
                    manifest, &import_contracts, &applied, &error)) {
                std::cerr << "[body-emit-gen] " << error << "\n";
                return 2;
            }
        }
        std::set<guest_ea> iat_slots;
        for (const ImportSlot& slot : image.imports) {
            iat_slots.insert(slot.slot_ea);
        }
        for (const PeSection& section : image.sections) {
            const u64 span = std::min<u64>(section.vsize, section.raw_size);
            if (span == 0) continue;
            if (static_cast<u64>(section.raw_offset) + span >
                static_cast<u64>(image.bytes.size())) {
                std::cerr << "[body-emit-gen] section " << section.name
                          << " raw span exceeds the PE file\n";
                return 2;
            }
            const u64 base =
                static_cast<u64>(image.image_base) + section.va;
            if (base > 0xFFFFFFFFull || base + span > 0x100000000ull) {
                std::cerr << "[body-emit-gen] section " << section.name
                          << " EA span exceeds 32 bits\n";
                return 2;
            }
            if (section.executable()) {
                EmitCodeRange range;
                range.begin = static_cast<guest_ea>(base);
                range.end = static_cast<guest_ea>(base + span);
                code_ranges.push_back(range);
                continue;
            }
            u64 first = 0;
            while (first < span && ((base + first) % 4u) != 0) ++first;
            for (u64 offset = first; offset + 4 <= span; offset += 4) {
                const guest_ea ea =
                    static_cast<guest_ea>(base + offset);
                if (iat_slots.count(ea) != 0) continue;
                const u64 file_offset =
                    static_cast<u64>(section.raw_offset) + offset;
                const u8* bytes = image.bytes.data() + file_offset;
                const u32 value =
                    static_cast<u32>(bytes[0]) |
                    (static_cast<u32>(bytes[1]) << 8) |
                    (static_cast<u32>(bytes[2]) << 16) |
                    (static_cast<u32>(bytes[3]) << 24);
                abs_slots.push_back(EmitAbsSlot{ea, value});
            }
        }
        std::sort(abs_slots.begin(), abs_slots.end(),
                  [](const EmitAbsSlot& a, const EmitAbsSlot& b) {
                      return a.ea < b.ea;
                  });
        abs_slots.erase(
            std::unique(abs_slots.begin(), abs_slots.end(),
                        [](const EmitAbsSlot& a, const EmitAbsSlot& b) {
                            return a.ea == b.ea;
                        }),
            abs_slots.end());
        std::sort(code_ranges.begin(), code_ranges.end(),
                  [](const EmitCodeRange& a, const EmitCodeRange& b) {
                      return a.begin < b.begin ||
                             (a.begin == b.begin && a.end < b.end);
                  });
        target_index.imports = std::span<const EmitImportContract>(
            import_contracts.data(), import_contracts.size());
        target_index.abs_slots =
            std::span<const EmitAbsSlot>(abs_slots.data(), abs_slots.size());
        target_index.code_ranges = std::span<const EmitCodeRange>(
            code_ranges.data(), code_ranges.size());
        target_enabled = true;
    }

    std::vector<guest_ea> all_entries;
    std::vector<guest_ea> proc_entries;
    std::set<guest_ea> entry_set;
    std::map<guest_ea, std::string> kind_by_ea;
    for (const FunctionInput& input : inputs) {
        all_entries.push_back(input.ea);
        if (input.kind == "proc") proc_entries.push_back(input.ea);
        entry_set.insert(input.ea);
        kind_by_ea[input.ea] = input.kind;
    }
    std::vector<guest_ea> proc_and_host_entries = proc_entries;
    if (have_host_overrides) {
        for (const auto& [ea, host] : host_overrides.entries) {
            if (entry_set.count(ea) == 0) {
                std::cerr << "[body-emit-gen] host override EA " << hex_ea(ea)
                          << " is not present in the input group table\n";
                return 2;
            }
            if (have_overrides) {
                const auto denied = overrides.denied.find(ea);
                if (denied != overrides.denied.end()) {
                    std::cerr << "[body-emit-gen] host override EA "
                              << hex_ea(ea)
                              << " conflicts with manual DENY (" << denied->second
                              << ")\n";
                    return 2;
                }
            }
            proc_and_host_entries.push_back(ea);
            (void)host;
        }
    }
    std::sort(proc_and_host_entries.begin(), proc_and_host_entries.end());
    proc_and_host_entries.erase(
        std::unique(proc_and_host_entries.begin(), proc_and_host_entries.end()),
        proc_and_host_entries.end());
    if (have_eh_runtime) {
        EhRuntimeCrossCheck cross;
        cross.group_eas =
            std::span<const guest_ea>(all_entries.data(), all_entries.size());
        cross.host_overrides =
            have_host_overrides ? &host_overrides : nullptr;
        cross.manual_overrides = have_overrides ? &overrides : nullptr;
        std::string eh_error;
        if (!validate_eh_runtime_plan(eh_runtime_plan, cross, &eh_error)) {
            std::cerr << "[body-emit-gen] " << eh_error << "\n";
            return 2;
        }
    }
    const auto has_sidecar_entry = [&](guest_ea ea) {
        return have_sidecar &&
               (sidecar.ranges.count(ea) != 0 ||
                sidecar.insns.count(ea) != 0);
    };

    // ---- pass 1: ranges, hull, body ABI scan ----
    std::vector<Prepared> prepared;
    prepared.reserve(inputs.size());
    std::vector<NotGeneratedRow> not_generated_rows;
    for (const FunctionInput& input : inputs) {
        if (have_eh_runtime) {
            const EhRuntimeEntry* eh = eh_runtime_plan.find(input.ea);
            if (eh != nullptr &&
                eh->disposition == EhDisposition::NotGenerated) {
                NotGeneratedRow row;
                row.input = &input;
                row.eh_class = eh->eh_class;
                row.note = eh->note;
                not_generated_rows.push_back(std::move(row));
                continue;
            }
        }
        Prepared p;
        p.input = input;
        {
            const ThunkClassification thunk =
                classify_import_thunk(image, input.ea);
            if (thunk.kind != ThunkKind::None) {
                p.iat_thunk_entry = true;
                p.iat_thunk_slot = thunk.import.iat_slot_ea;
            }
            if (input.kind == "proc" && thunk.kind != ThunkKind::None) {
                p.import_thunk = true;
                const ImportThunkFact& fact = thunk.import;
                p.import_reason = "import thunk " + fact.dll_name + "!" +
                                  (fact.key.by_ordinal
                                       ? ("#" + std::to_string(fact.key.ordinal))
                                       : fact.key.name);
                p.import_slot = fact.iat_slot_ea;
                prepared.push_back(std::move(p));
                continue;
            }
        }
        const bool sidecar_group = input.kind != "proc" &&
                                   has_sidecar_entry(input.ea);
        std::vector<SidecarRange> scan_intervals;
        std::vector<SidecarRange> emit_intervals;
        p.extent_attempted = true;
        if (sidecar_group) {
            if (!collect_sidecar_intervals(image, input.ea, sidecar,
                                           &scan_intervals, &error)) {
                p.prep_reason = "group_ranges_fail";
                p.prep_detail = error.empty()
                                    ? "cannot expand sidecar ranges"
                                    : error;
                prepared.push_back(std::move(p));
                continue;
            }
            emit_intervals = scan_intervals;
            p.extent_ok = true;
            p.extent_complete = true;
        } else {
            const std::vector<guest_ea>& other_source = fence_entries;
            std::vector<guest_ea> others;
            others.reserve(other_source.size() - 1);
            for (const guest_ea other : other_source) {
                if (other != input.ea) others.push_back(other);
            }
            FunctionExtentInputs extent_inputs;
            extent_inputs.other_function_entries =
                std::span<const guest_ea>(others.data(), others.size());
            std::vector<FunctionExtentWindow> no_windows;
            extent_inputs.non_normal_windows =
                std::span<const FunctionExtentWindow>(no_windows.data(),
                                                      no_windows.size());
            FunctionExtent extent;
            std::string extent_error;
            if (!recover_function_extent(image, kModuleId, input.ea,
                                         extent_inputs, &extent,
                                         &extent_error)) {
                p.prep_reason = "extent_fail";
                p.prep_detail =
                    extent_error.empty() ? "recover_function_extent failed"
                                         : extent_error;
                prepared.push_back(std::move(p));
                continue;
            }
            p.extent_ok = true;
            p.extent_complete = extent.complete;
            p.switch_tables = extent.switch_tables;
            {
                std::map<std::string, std::size_t> gap_counts;
                for (const FunctionExtentGap& gap : extent.gaps) {
                    ++gap_counts[gap_kind_name(gap.kind)];
                }
                for (const auto& [name, count] : gap_counts) {
                    if (!p.gap_detail.empty()) p.gap_detail += ",";
                    p.gap_detail += name + "=" + std::to_string(count);
                }
            }
            for (const CodeRange& range : extent.normal_ranges) {
                scan_intervals.push_back(SidecarRange{range.begin, range.end});
            }
            emit_intervals = scan_intervals;
            if (input.kind == "proc" && has_sidecar_entry(input.ea)) {
                if (!collect_sidecar_intervals(image, input.ea, sidecar,
                                               &emit_intervals, &error)) {
                    p.prep_reason = "sidecar_fail";
                    p.prep_detail = error.empty()
                                        ? "cannot expand sidecar ranges"
                                        : error;
                    prepared.push_back(std::move(p));
                    continue;
                }
            }
        }
        if (!build_ranges(image, input.ea, scan_intervals, &p.scan_ranges,
                          &p.scan_hull, &p.scan_hull_base, &error)) {
            p.prep_reason = sidecar_group ? "group_ranges_fail" : "hull_fail";
            p.prep_detail = error.empty() ? "cannot build ranges" : error;
            prepared.push_back(std::move(p));
            continue;
        }
        if (!build_ranges(image, input.ea, emit_intervals, &p.ranges,
                          &p.hull, &p.hull_base, &error)) {
            p.prep_reason = sidecar_group ? "group_ranges_fail" : "hull_fail";
            p.prep_detail = error.empty() ? "cannot build ranges" : error;
            prepared.push_back(std::move(p));
            continue;
        }
        p.hull_ok = true;
        BodyInput body_input;
        body_input.entry_ea = input.ea;
        body_input.hull_base_ea = p.scan_hull_base;
        body_input.hull =
            std::span<const u8>(p.scan_hull.data(), p.scan_hull.size());
        body_input.ranges = std::span<const CodeRange>(p.scan_ranges.data(),
                                                       p.scan_ranges.size());
        body_input.switch_tables = std::span<const SwitchTableFact>(
            p.switch_tables.data(), p.switch_tables.size());
        std::string scan_error;
        if (!scan_body_function(body_input, &p.scan, &scan_error)) {
            p.prep_reason = "scan_fail";
            p.prep_detail =
                scan_error.empty() ? "scan_body_function failed" : scan_error;
            prepared.push_back(std::move(p));
            continue;
        }
        // Sidecar (collapsed/label) groups keep their sidecar code ranges,
        // but an indirect jmp may still be a proved switch table. Recover the
        // extent in that rare case only to obtain switch_tables, then rescan
        // the body with the facts (any unmatched fact is ignored fail-closed).
        if (sidecar_group && p.scan.abi.has_indirect_jump &&
            p.switch_tables.empty()) {
            std::vector<guest_ea> others;
            others.reserve(fence_entries.size() > 0
                               ? fence_entries.size() - 1
                               : 0);
            for (const guest_ea other : fence_entries) {
                if (other != input.ea) others.push_back(other);
            }
            FunctionExtentInputs extent_inputs;
            extent_inputs.other_function_entries =
                std::span<const guest_ea>(others.data(), others.size());
            std::vector<FunctionExtentWindow> no_windows;
            extent_inputs.non_normal_windows =
                std::span<const FunctionExtentWindow>(no_windows.data(),
                                                      no_windows.size());
            FunctionExtent extent;
            std::string extent_error;
            if (recover_function_extent(image, kModuleId, input.ea,
                                        extent_inputs, &extent,
                                        &extent_error) &&
                !extent.switch_tables.empty()) {
                std::vector<SwitchTableFact> recovered =
                    std::move(extent.switch_tables);
                body_input.switch_tables =
                    std::span<const SwitchTableFact>(recovered.data(),
                                                     recovered.size());
                BodyFunctionScan rescan;
                std::string rescan_error;
                if (scan_body_function(body_input, &rescan, &rescan_error)) {
                    p.scan = std::move(rescan);
                    p.switch_tables = std::move(recovered);
                } else {
                    body_input.switch_tables = {};
                }
            }
        }
        p.scan_ok = true;
        prepared.push_back(std::move(p));
    }

    // ---- absorb zero-reference continuations already covered by owner ----
    // Uses entries-v2 metadata (never eh-runtime.tsv, so owners traversing
    // the continuation do not trip eh_forbidden_reached).
    {
        std::map<guest_ea, const EntryV2Meta*> v2_by_ea;
        std::set<guest_ea> v2_tail_targets;
        std::set<guest_ea> v2_child_owners;
        for (const EntryV2Meta& m : entries_v2_meta) {
            v2_by_ea[m.ea] = &m;
            if (m.has_tail_target_ea) v2_tail_targets.insert(m.tail_target_ea);
            if (m.has_owner_ea && m.owner_ea != m.ea) {
                v2_child_owners.insert(m.owner_ea);
            }
        }
        std::map<guest_ea, std::size_t> prep_index;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            prep_index[prepared[i].input.ea] = i;
        }
        std::set<guest_ea> direct_branch_targets;
        bool all_scanned = true;
        for (const Prepared& p : prepared) {
            if (!p.scan_ok) {
                if (!p.import_thunk) all_scanned = false;
                continue;
            }
            for (const BodyCallSiteFact& call : p.scan.direct_calls) {
                direct_branch_targets.insert(call.target_ea);
            }
            for (const guest_ea jt : p.scan.abi.direct_jump_targets) {
                direct_branch_targets.insert(jt);
            }
        }
        std::set<guest_ea> absorbed_set;
        std::map<guest_ea, std::string> absorbed_notes;
        auto owner_decodes_ea = [&](const Prepared& owner, guest_ea target) {
            if (!owner.scan_ok || owner.import_thunk) return false;
            const std::span<const u8> hull(owner.scan_hull.data(),
                                           owner.scan_hull.size());
            const std::span<const CodeRange> ranges(owner.scan_ranges.data(),
                                                    owner.scan_ranges.size());
            for (const CodeRange& r : ranges) {
                if (target < r.begin || target >= r.end) continue;
                if (r.begin < owner.scan_hull_base) return false;
                guest_ea cur = r.begin;
                while (cur < r.end) {
                    if (cur == target) return true;
                    const std::size_t off =
                        static_cast<std::size_t>(cur - owner.scan_hull_base);
                    if (off >= hull.size()) return false;
                    const std::size_t rem =
                        static_cast<std::size_t>(r.end - cur);
                    const std::size_t avail = std::min(rem, hull.size() - off);
                    const DecodeResult dec =
                        decode_instruction(hull.subspan(off, avail), cur);
                    if (!dec.ok() || !dec.insn.has_value() ||
                        dec.insn->length == 0) {
                        return false;
                    }
                    cur += dec.insn->length;
                }
                return false;
            }
            return false;
        };
        std::set<guest_ea> owner_needed;
        for (const Prepared& p : prepared) {
            const guest_ea g = p.input.ea;
            const auto v2_it = v2_by_ea.find(g);
            if (v2_it == v2_by_ea.end()) continue;
            const EntryV2Meta& m = *v2_it->second;
            if (m.role != "continuation" || m.fence ||
                m.disposition != "legacy_provisional" ||
                !m.has_owner_ea || m.owner_ea == g ||
                m.evidence_class != "none" || m.seed_class != "none" ||
                m.seed_strong != "no") {
                continue;
            }
            if (!all_scanned) continue;
            if (v2_tail_targets.count(g) != 0 ||
                v2_child_owners.count(g) != 0) {
                continue;
            }
            if (direct_branch_targets.count(g) != 0) continue;
            if (have_host_overrides &&
                host_overrides.entries.count(g) != 0) {
                continue;
            }
            if (have_overrides &&
                (find_manual_signature(overrides, g) != nullptr ||
                 overrides.denied.count(g) != 0 ||
                 overrides.varargs_min_fixed_slots.count(g) != 0)) {
                continue;
            }
            if (have_eh_runtime && eh_runtime_plan.find(g) != nullptr) {
                continue;
            }
            const auto owner_it = prep_index.find(m.owner_ea);
            if (owner_it == prep_index.end()) continue;
            const Prepared& owner = prepared[owner_it->second];
            if (have_host_overrides &&
                host_overrides.entries.count(owner.input.ea) != 0) {
                continue;
            }
            if (!owner_decodes_ea(owner, g)) continue;
            absorbed_set.insert(g);
            owner_needed.insert(m.owner_ea);
            absorbed_notes[g] = "absorbed by owner " + hex_ea(m.owner_ea) +
                                "; entries-v2 continuation with "
                                "evidence_class=none";
        }
        // Owner itself must never be absorbed.
        for (const guest_ea ow : owner_needed) {
            absorbed_set.erase(ow);
            absorbed_notes.erase(ow);
        }
        if (!absorbed_set.empty()) {
            std::vector<Prepared> kept;
            kept.reserve(prepared.size());
            for (Prepared& p : prepared) {
                if (absorbed_set.count(p.input.ea) != 0) {
                    auto in_it = std::lower_bound(
                        inputs.begin(), inputs.end(), p.input.ea,
                        [](const FunctionInput& a, guest_ea ea) {
                            return a.ea < ea;
                        });
                    if (in_it != inputs.end() && in_it->ea == p.input.ea) {
                        NotGeneratedRow row;
                        row.input = &(*in_it);
                        row.eh_class = "absorbed_continuation";
                        row.note = absorbed_notes[p.input.ea];
                        not_generated_rows.push_back(std::move(row));
                    }
                    continue;
                }
                kept.push_back(std::move(p));
            }
            std::sort(not_generated_rows.begin(), not_generated_rows.end(),
                      [](const NotGeneratedRow& a, const NotGeneratedRow& b) {
                          return a.input->ea < b.input->ea;
                      });
            prepared = std::move(kept);
        }
    }

    // Direct caller evidence (same filter as the skeleton driver).
    std::map<guest_ea, std::vector<BodyCallSiteFact>> incoming;
    for (const Prepared& p : prepared) {
        if (!p.scan_ok) continue;
        for (const BodyCallSiteFact& call : p.scan.direct_calls) {
            if (entry_set.count(call.target_ea) == 0) continue;
            if (kind_by_ea[call.target_ea] == "proc" &&
                p.input.kind != "proc") {
                continue;
            }
            incoming[call.target_ea].push_back(call);
        }
    }
    std::map<guest_ea, CallerReturnUse> caller_return_use;
    for (const auto& [target_ea, calls] : incoming) {
        CallerReturnUse use;
        for (const BodyCallSiteFact& call : calls) {
            use.eax_consumed = use.eax_consumed || call.eax_consumed;
            use.edx_consumed = use.edx_consumed || call.edx_consumed;
            use.st0_consumed = use.st0_consumed || call.st0_consumed;
        }
        caller_return_use[target_ea] = use;
    }

    std::map<guest_ea, std::size_t> index_by_ea;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        index_by_ea[prepared[i].input.ea] = i;
    }

    // ---- ABI resolution (manual override + caller completion + tail) ----
    std::vector<std::pair<guest_ea, std::string>> redundant_overrides;
    std::vector<Entry> entries(prepared.size());
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const Prepared& p = prepared[i];
        const auto found = incoming.find(p.input.ea);
        static const std::vector<BodyCallSiteFact> kNoCalls;
        const std::vector<BodyCallSiteFact>& calls =
            found == incoming.end() ? kNoCalls : found->second;
        const BodyAbiFacts empty_facts;
        const BodyAbiFacts& body = p.scan_ok ? p.scan.abi : empty_facts;
        Entry& entry = entries[i];
        entry.completion = complete_unused_registers(
            body,
            std::span<const BodyCallSiteFact>(calls.data(), calls.size()));
        std::string manual_group;
        const ManualAbiSignature* manual =
            have_overrides
                ? find_manual_signature(overrides, p.input.ea, &manual_group)
                : nullptr;
        if (manual == nullptr && have_overrides) {
            const auto denied = overrides.denied.find(p.input.ea);
            if (denied != overrides.denied.end()) {
                entry.deny_reason = denied->second;
            }
        }
        if (manual != nullptr) {
            entry.resolution = resolve_body_abi(
                body, entry.completion, manual, p.extent_ok,
                p.extent_complete);
            const bool is_host =
                have_host_overrides &&
                host_overrides.entries.count(p.input.ea) != 0;
            if (!is_host) {
                const BodyAbiResolution auto_res = resolve_body_abi(
                    body, entry.completion, nullptr, p.extent_ok,
                    p.extent_complete);
                if (auto_res.generated == entry.resolution.generated &&
                    auto_res.ecx == entry.resolution.ecx &&
                    auto_res.edx == entry.resolution.edx &&
                    auto_res.eax == entry.resolution.eax &&
                    auto_res.ebx == entry.resolution.ebx &&
                    auto_res.esi == entry.resolution.esi &&
                    auto_res.edi == entry.resolution.edi &&
                    auto_res.stack_offsets == entry.resolution.stack_offsets &&
                    auto_res.cleanup == entry.resolution.cleanup &&
                    auto_res.ret_imm_bytes == entry.resolution.ret_imm_bytes &&
                    auto_res.return_unconfirmed ==
                        entry.resolution.return_unconfirmed) {
                    redundant_overrides.push_back(
                        {p.input.ea, manual_group});
                }
            }
            continue;
        }
        const bool has_varargs_override =
            have_overrides &&
            overrides.varargs_min_fixed_slots.count(p.input.ea) != 0;
        if (entry.deny_reason.empty() && p.scan_ok && !has_varargs_override) {
            const auto v2_it =
                tail_targets_v2.find(static_cast<std::uint32_t>(p.input.ea));
            if (v2_it != tail_targets_v2.end()) {
                const bool target_is_host =
                    have_host_overrides &&
                    host_overrides.entries.count(
                        static_cast<guest_ea>(v2_it->second)) != 0;
                if (!target_is_host) {
                    entry.inherit_target = static_cast<guest_ea>(v2_it->second);
                    entry.entry_stack_tail = false;
                    entry.pending = true;
                    continue;
                }
            }
        }
        entry.resolution = resolve_body_abi(
            body, entry.completion, nullptr, p.extent_ok, p.extent_complete);
        if (entry.resolution.generated && !entry.resolution.manual &&
            !body.decode_failed && !body.liveness_unknown &&
            (body.eax_param != entry.resolution.eax ||
             (body.ecx_param && !entry.resolution.ecx) ||
             (body.edx_param && !entry.resolution.edx))) {
            std::fprintf(stderr,
                         "abi_scan_mismatch=0x%08X scan=(eax=%d ecx=%d edx=%d) "
                         "auto=(eax=%d ecx=%d edx=%d)\n",
                         static_cast<unsigned>(p.input.ea),
                         body.eax_param ? 1 : 0, body.ecx_param ? 1 : 0,
                         body.edx_param ? 1 : 0, entry.resolution.eax ? 1 : 0,
                         entry.resolution.ecx ? 1 : 0,
                         entry.resolution.edx ? 1 : 0);
        }
    }

    // Callee+caller return-kind inference. Runs before the tail fixed point so
    // inherit_tail_abi() copies the already-inferred return kind/source.
    // Manual overrides keep their explicit return kind/source from the TSV
    // (including a manual Unknown kind, which is not upgraded here; e.g. the
    // manual_function _ceil/_floor group members stay unchanged).
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const Prepared& p = prepared[i];
        Entry& entry = entries[i];
        if (!p.scan_ok) continue;
        const bool infer_own = entry.pending && entry.entry_stack_tail &&
                               entry.own_resolution.generated &&
                               !entry.own_resolution.manual;
        const auto use_it = caller_return_use.find(p.input.ea);
        const CallerReturnUse use =
            use_it == caller_return_use.end() ? CallerReturnUse{}
                                              : use_it->second;
        if (!infer_own &&
            (entry.pending || !entry.resolution.generated ||
             entry.resolution.manual)) {
            // Even when a function has a non-x87 manual reason (e.g.
            // pop_without_push) that prevents full body generation, a
            // statically determined x87 exit depth of +1 with an ST0-consuming
            // caller still establishes ReturnKind::Double for callers.
            if (!entry.pending && !entry.resolution.generated &&
                !entry.resolution.manual && p.scan_ok &&
                p.scan.abi.returns.x87_net_depth_all_rets_plus1 &&
                use.st0_consumed) {
                entry.resolution.return_kind = ReturnKind::Double;
                entry.resolution.return_source = ReturnSource::Inferred;
                entry.resolution.return_unconfirmed = false;
            }
            continue;
        }
        BodyAbiResolution& resolution =
            infer_own ? entry.own_resolution : entry.resolution;
        auto [kind, source] = infer_return_kind(p.scan.abi.returns, use,
                                                ReturnKind::Unknown);
        if (kind == ReturnKind::U64 && source == ReturnSource::Inferred) {
            // First-version fail-closed: U64 signatures come only from an
            // explicit manual RET (e.g. `RET manual_047 u64`). Automatic U64
            // inference stays disabled until the pair abstract domain is
            // validated; degrade to the U32 signature when EAX is confirmed,
            // otherwise stay Unknown/Unconfirmed.
            if (p.scan.abi.returns.eax_must_defined_all_rets) {
                kind = ReturnKind::U32;
                source = ReturnSource::Inferred;
            } else {
                kind = ReturnKind::Unknown;
                source = ReturnSource::Unconfirmed;
            }
        }
        resolution.return_kind = kind;
        resolution.return_source = source;
        if (kind != ReturnKind::Unknown &&
            source != ReturnSource::Unconfirmed) {
            resolution.return_unconfirmed = false;
        }
    }

    bool tail_changed = true;
    std::size_t tail_iterations = 0;
    while (tail_changed && tail_iterations++ < prepared.size() + 2) {
        tail_changed = false;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            Entry& entry = entries[i];
            if (!entry.pending) continue;
            const auto target = index_by_ea.find(entry.inherit_target);
            if (target == index_by_ea.end()) continue;
            const Entry& target_entry = entries[target->second];
            if (target_entry.pending || !target_entry.resolution.generated) {
                continue;
            }
            const Prepared& p = prepared[i];
            const BodyAbiResolution& tres = target_entry.resolution;
            if (p.scan_ok && tres.stack_offsets.empty() &&
                tres.cleanup == CleanupOwner::Caller &&
                tres.ret_imm_bytes == 0 && !p.scan.abi.stack_args.empty() &&
                p.scan.direct_calls.empty() &&
                !p.scan.abi.has_indirect_jump &&
                !p.scan.abi.indexed_stack_arg &&
                !p.scan.abi.unaligned_stack_arg &&
                !p.scan.abi.width_unconfirmed &&
                !p.scan.abi.fp_stack_arg_unconfirmed &&
                !p.scan.abi.wide_stack_arg && !p.scan.abi.liveness_unknown &&
                !p.scan.abi.decode_failed &&
                p.scan.abi.unsupported_control_flow_count == 0) {
                BodyAbiResolution result = resolve_body_abi(
                    p.scan.abi, entry.completion, nullptr, p.extent_ok,
                    p.extent_complete);
                result.return_kind = tres.return_kind;
                result.return_source = tres.return_source;
                result.return_unconfirmed = tres.return_unconfirmed;
                entry.resolution = result;
                entry.pending = false;
                tail_changed = true;
                continue;
            }
            BodyAbiResolution result = target_entry.resolution;
            if (result.ecx &&
                entry_block_overwrites_reg_before_use(p, Gpr32::Ecx)) {
                result.ecx = false;
            }
            if (result.edx &&
                entry_block_overwrites_reg_before_use(p, Gpr32::Edx)) {
                result.edx = false;
            }
            result.generated = true;
            result.manual = false;
            result.manual_group.clear();
            result.inherited = true;
            result.inherited_from = entry.inherit_target;
            result.ecx_source =
                result.ecx ? BodyRegSource::Inherited : BodyRegSource::None;
            result.edx_source =
                result.edx ? BodyRegSource::Inherited : BodyRegSource::None;
            entry.resolution = result;
            entry.pending = false;
            tail_changed = true;
        }
    }
    for (Entry& entry : entries) {
        if (entry.pending) {
            entry.resolution = BodyAbiResolution{};
            entry.resolution.unsupported_reason = "tail_target_unresolved";
        }
    }

    // Bounded fixed-point propagation of direct-call ReturnKind::Double (and
    // st0_inputs) into caller x87 exit-depth scans so wrapper functions that
    // forward ST0 from a direct call can infer ReturnKind::Double.
    for (int x87_iter = 0; x87_iter < 8; ++x87_iter) {
        std::map<guest_ea, CalleeX87Effect> callee_x87_effects;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            const BodyAbiResolution& res = entries[i].resolution;
            if (res.return_kind == ReturnKind::Double || res.st0_inputs != 0) {
                callee_x87_effects[prepared[i].input.ea] = CalleeX87Effect{
                    res.st0_inputs,
                    res.return_kind == ReturnKind::Double,
                };
            }
        }
        if (callee_x87_effects.empty()) break;
        bool x87_changed = false;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            Entry& entry = entries[i];
            if (entry.resolution.manual ||
                entry.resolution.return_kind == ReturnKind::Double) {
                continue;
            }
            Prepared& p = prepared[i];
            if (!p.scan_ok || !p.scan.abi.returns.has_normal_ret ||
                p.scan.direct_calls.empty()) {
                continue;
            }
            bool calls_known_x87 = false;
            for (const BodyCallSiteFact& call : p.scan.direct_calls) {
                if (callee_x87_effects.count(call.target_ea) != 0) {
                    calls_known_x87 = true;
                    break;
                }
            }
            if (!calls_known_x87) continue;
            BodyInput body_input;
            body_input.entry_ea = p.input.ea;
            body_input.hull_base_ea = p.scan_hull_base;
            body_input.hull =
                std::span<const u8>(p.scan_hull.data(), p.scan_hull.size());
            body_input.ranges = std::span<const CodeRange>(
                p.scan_ranges.data(), p.scan_ranges.size());
            body_input.switch_tables = std::span<const SwitchTableFact>(
                p.switch_tables.data(), p.switch_tables.size());
            BodyFunctionScan rescan;
            std::string rescan_error;
            if (!scan_body_function(body_input, &rescan, &rescan_error,
                                    &callee_x87_effects)) {
                continue;
            }
            if (rescan.abi.returns.x87_net_depth_all_rets_plus1) {
                p.scan.abi.returns.x87_net_depth_all_rets_plus1 = true;
                p.scan.abi.returns.ret_sites_consistent =
                    rescan.abi.returns.ret_sites_consistent;
                const auto use_it = caller_return_use.find(p.input.ea);
                const CallerReturnUse use =
                    use_it == caller_return_use.end() ? CallerReturnUse{}
                                                      : use_it->second;
                auto [kind, source] = infer_return_kind(
                    p.scan.abi.returns, use, ReturnKind::Unknown);
                if (kind == ReturnKind::Double) {
                    entry.resolution.return_kind = ReturnKind::Double;
                    entry.resolution.return_source = source;
                    entry.resolution.return_unconfirmed = false;
                    x87_changed = true;
                }
            }
        }
        if (!x87_changed) break;
    }

    // Verified variadic minimum-fixed-arity annotations (VARARGS records).
    // Applied after tail inheritance so an annotated target's inherited tail
    // caller keeps the same relaxation; the declared body signature is left
    // untouched. Any inconsistent annotation fails the generator.
    if (have_overrides && !overrides.varargs_min_fixed_slots.empty()) {
        for (const auto& [ea, min_fixed] :
             overrides.varargs_min_fixed_slots) {
            const auto found = index_by_ea.find(ea);
            if (found == index_by_ea.end()) {
                std::cerr << "[body-emit-gen] VARARGS EA " << hex_ea(ea)
                          << " is missing from the prepared group list\n";
                return 2;
            }
            BodyAbiResolution& resolution = entries[found->second].resolution;
            std::string why;
            if (!validate_varargs_min_fixed(resolution, min_fixed, &why)) {
                std::cerr << "[body-emit-gen] VARARGS EA " << hex_ea(ea)
                          << " is invalid: " << why << "\n";
                return 2;
            }
            resolution.varargs_min_fixed_slots = min_fixed;
        }
    }

    // Pure IAT thunk entries (entry bytes are exactly `FF 25 <slot>`) take
    // their effective signature from the Win32 shim manifest: a fixed_stdcall
    // disposition supplies the stack parameter shape and stdcall cleanup, so
    // the thunk can be emitted as a direct rt::shim_<name>(arg0, ...) forward.
    if (target_enabled) {
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            const Prepared& p = prepared[i];
            if (!p.iat_thunk_entry) continue;
            const auto it = std::lower_bound(
                import_contracts.begin(), import_contracts.end(),
                p.iat_thunk_slot,
                [](const EmitImportContract& contract, guest_ea slot) {
                    return contract.slot_ea < slot;
                });
            if (it == import_contracts.end() ||
                it->slot_ea != p.iat_thunk_slot) {
                continue;
            }
            if (it->shim_name.empty() || it->is_cdecl_varargs ||
                it->state != ImportContractState::Usable ||
                it->stack_slots > 16) {
                continue;
            }
            BodyAbiResolution& resolution = entries[i].resolution;
            resolution.generated = true;
            resolution.ecx = false;
            resolution.edx = false;
            resolution.eax = false;
            resolution.ebx = false;
            resolution.esi = false;
            resolution.edi = false;
            resolution.ecx_source = BodyRegSource::None;
            resolution.edx_source = BodyRegSource::None;
            resolution.stack_offsets.clear();
            resolution.stack_params.clear();
            for (u8 k = 0; k < it->stack_slots; ++k) {
                const u32 offset = static_cast<u32>(k) * 4u;
                resolution.stack_offsets.push_back(offset);
                BodyStackArg arg;
                arg.stack_off = offset;
                arg.ebp_disp = 8u + offset;
                arg.width_bits = 32;
                arg.read = true;
                resolution.stack_params.push_back(arg);
            }
            resolution.cleanup = CleanupOwner::Callee;
            resolution.ret_imm_bytes =
                static_cast<u16>(it->stack_slots) * 4u;
            resolution.ret_imm_unique = true;
            resolution.return_kind = ReturnKind::U32;
            resolution.return_unconfirmed = false;
            resolution.width_unconfirmed = false;
            resolution.type_unconfirmed = false;
            resolution.unknown_reasons.clear();
            resolution.unsupported_reason.clear();
            resolution.unsupported_detail.clear();
            resolution.inherited = false;
            resolution.inherited_from = 0;
        }
    }

    // ---- indirect-register tail-forwarder arity closure ----
    // For each entry_stack_forward_ok thunk (call-free StandardEbp/EhEbp body
    // ending in a single reachable `jmp r32` at entry ESP == 0), test whether
    // a unique stack arity k in [1, 16] with Callee cleanup, ret_imm = 4k, and
    // no_ret = true cleanly satisfies every reachable direct call site without
    // growing the global manual spot, incompatible, override, or fatal sets.
    {
        std::vector<std::size_t> candidates;
        std::set<guest_ea> candidate_eas;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            const Prepared& p = prepared[i];
            const BodyAbiResolution& res = entries[i].resolution;
            if (!p.scan_ok || p.import_thunk || !p.scan.abi.entry_stack_forward_ok) {
                continue;
            }
            if (res.manual || res.inherited || !res.generated || res.st0 ||
                res.st0_inputs != 0 || res.eax || res.ebx || res.esi ||
                res.edi || !res.stack_offsets.empty()) {
                continue;
            }
            if (have_host_overrides &&
                host_overrides.entries.count(p.input.ea) != 0) {
                continue;
            }
            if (res.return_kind != ReturnKind::Unknown &&
                res.return_kind != ReturnKind::U32) {
                continue;
            }
            // Reject candidates referenced by any direct jmp/jcc or
            // entries-v2 tail_target_ea (only clean direct-call targets are
            // eligible).
            bool non_call_ref = false;
            for (const EntryV2Meta& m : entries_v2_meta) {
                if (m.has_tail_target_ea && m.tail_target_ea == p.input.ea) {
                    non_call_ref = true;
                    break;
                }
            }
            for (const Prepared& other : prepared) {
                if (non_call_ref) break;
                if (!other.scan_ok || other.input.ea == p.input.ea) continue;
                for (const guest_ea jt : other.scan.abi.direct_jump_targets) {
                    if (jt == p.input.ea) non_call_ref = true;
                }
            }
            if (non_call_ref) continue;
            candidates.push_back(i);
            candidate_eas.insert(p.input.ea);
        }

        if (!candidates.empty()) {
            // Map each candidate thunk EA to all caller indices that directly
            // call it (plus callers for baseline evidence).
            std::map<guest_ea, std::vector<std::size_t>> callers_by_thunk;
            for (std::size_t i = 0; i < prepared.size(); ++i) {
                if (!prepared[i].scan_ok) continue;
                std::set<guest_ea> seen_t;
                for (const BodyCallSiteFact& call :
                     prepared[i].scan.direct_calls) {
                    if (candidate_eas.count(call.target_ea) != 0 &&
                        seen_t.insert(call.target_ea).second) {
                        callers_by_thunk[call.target_ea].push_back(i);
                    }
                }
            }

            // Build a lightweight emit helper for a subset of caller indices.
            const auto emit_single = [&](std::size_t idx,
                                         const EmitIndex& eidx) {
                const Prepared& p = prepared[idx];
                const Entry& entry = entries[idx];
                const bool deny = !entry.deny_reason.empty() &&
                                  entry.resolution.generated &&
                                  !entry.resolution.manual;
                EmitInput input;
                input.entry_ea = p.input.ea;
                input.hull_base_ea = p.hull_base;
                input.hull = std::span<const u8>(p.hull.data(), p.hull.size());
                input.ranges = std::span<const CodeRange>(p.ranges.data(),
                                                          p.ranges.size());
                input.facts = p.scan_ok ? &p.scan.abi : nullptr;
                input.abi = &entry.resolution;
                input.index = &eidx;
                input.symbol = p.input.symbol;
                input.kind = p.input.kind;
                input.parent = p.input.parent;
                input.owner = p.input.owner;
                input.import_thunk = p.import_thunk;
                input.extent_complete = p.extent_complete;
                input.abi_denied = deny;
                input.deny_reason = entry.deny_reason;
                input.indirect_overrides = std::span<const IndirectOverride>(
                    indirect_overrides.data(), indirect_overrides.size());
                input.target_index = target_enabled ? &target_index : nullptr;
                input.switch_tables = std::span<const SwitchTableFact>(
                    p.switch_tables.data(), p.switch_tables.size());
                EmitOptions opts;
                opts.optimistic_indirect_pending = optimistic_indirect_pending;
                return emit_function(input, opts);
            };

            const auto apply_candidate_k = [](BodyAbiResolution res, u32 k) {
                res.stack_offsets.clear();
                res.stack_params.clear();
                for (u32 slot = 0; slot < k; ++slot) {
                    const u32 off = slot * 4u;
                    res.stack_offsets.push_back(off);
                    BodyStackArg arg;
                    arg.stack_off = off;
                    arg.ebp_disp = 8u + off;
                    arg.width_bits = 32;
                    arg.read = true;
                    res.stack_params.push_back(arg);
                }
                res.cleanup = CleanupOwner::Callee;
                res.ret_imm_bytes = static_cast<u16>(k * 4u);
                res.ret_imm_unique = true;
                res.no_ret = true;
                res.width_unconfirmed = false;
                res.type_unconfirmed = false;
                return res;
            };

            // Build baseline EmitIndex referencing entries[].resolution.
            std::vector<EmitAbiEntry> closure_abis;
            closure_abis.reserve(prepared.size());
            for (std::size_t i = 0; i < prepared.size(); ++i) {
                EmitAbiEntry ae;
                ae.ea = prepared[i].input.ea;
                ae.abi = &entries[i].resolution;
                ae.label_only = prepared[i].input.kind == "label";
                ae.symbol = prepared[i].input.symbol;
                closure_abis.push_back(ae);
            }
            std::vector<EmitImportThunk> closure_imports;
            for (const Prepared& p : prepared) {
                if (!p.import_thunk) continue;
                closure_imports.push_back(
                    EmitImportThunk{p.input.ea, p.import_slot});
            }
            EmitIndex closure_index;
            closure_index.abis = std::span<const EmitAbiEntry>(
                closure_abis.data(), closure_abis.size());
            closure_index.imports = std::span<const EmitImportThunk>(
                closure_imports.data(), closure_imports.size());

            // Pre-compute baseline results only for callers of candidate thunks.
            std::set<std::size_t> affected_callers;
            for (const auto& [tea, cs] : callers_by_thunk) {
                affected_callers.insert(cs.begin(), cs.end());
            }
            std::map<std::size_t, EmitResult> base_results;
            for (const std::size_t cidx : affected_callers) {
                base_results[cidx] = emit_single(cidx, closure_index);
            }

            std::set<std::size_t> resolved;
            bool closure_changed = true;
            std::size_t closure_iter = 0;
            while (closure_changed && closure_iter++ < candidates.size() + 1) {
                closure_changed = false;
                for (const std::size_t tidx : candidates) {
                    if (resolved.count(tidx) != 0) continue;
                    const guest_ea tea = prepared[tidx].input.ea;
                    const auto cit = callers_by_thunk.find(tea);
                    if (cit == callers_by_thunk.end() || cit->second.empty()) {
                        continue;
                    }
                    const BodyAbiResolution saved_abi =
                        entries[tidx].resolution;
                    u32 unique_k = 0;
                    std::size_t matches = 0;
                    for (u32 k = 1; k <= 16; ++k) {
                        entries[tidx].resolution =
                            apply_candidate_k(saved_abi, k);
                        bool ok = true;
                        std::size_t total_sites = 0;
                        for (const std::size_t cidx : cit->second) {
                            const EmitResult& base = base_results[cidx];
                            const EmitResult trial =
                                emit_single(cidx, closure_index);
                            if (!trial.override_errors.empty() ||
                                !trial.fatal_errors.empty()) {
                                ok = false;
                                break;
                            }
                            if (trial.incompatible.size() >
                                base.incompatible.size()) {
                                ok = false;
                                break;
                            }
                            std::set<std::pair<guest_ea, Reason>> base_spots;
                            for (const ManualSpot& s : base.spots) {
                                base_spots.insert({s.ea, s.reason});
                            }
                            std::set<guest_ea> tea_sites;
                            for (const BodyCallSiteFact& cf :
                                 prepared[cidx].scan.direct_calls) {
                                if (cf.target_ea == tea) {
                                    tea_sites.insert(cf.site_ea);
                                }
                            }
                            for (const ManualSpot& s : trial.spots) {
                                if (tea_sites.count(s.ea) != 0 ||
                                    base_spots.count({s.ea, s.reason}) == 0) {
                                    ok = false;
                                    break;
                                }
                            }
                            if (!ok) break;
                            if (trial.whole_reason.has_value() &&
                                !base.whole_reason.has_value()) {
                                ok = false;
                                break;
                            }
                            for (const DirectCallStackEvidence& ev :
                                 trial.direct_call_evidence) {
                                if (ev.target_ea != tea) continue;
                                ++total_sites;
                                if (!ev.live_typed || ev.pending_lost ||
                                    !ev.all32 || ev.pending_slots != k ||
                                    ev.has_post_add_esp) {
                                    ok = false;
                                    break;
                                }
                            }
                            if (!ok) break;
                        }
                        if (ok && total_sites > 0) {
                            unique_k = k;
                            ++matches;
                            if (matches > 1) break;
                        }
                    }
                    if (matches == 1) {
                        entries[tidx].resolution =
                            apply_candidate_k(saved_abi, unique_k);
                        for (const std::size_t cidx : cit->second) {
                            base_results[cidx] =
                                emit_single(cidx, closure_index);
                        }
                        resolved.insert(tidx);
                        closure_changed = true;
                        std::cout << "tail_forward_stack=" << hex_ea(tea)
                                  << " slots=" << unique_k << "\n";
                    } else {
                        entries[tidx].resolution = saved_abi;
                    }
                }
            }
        }
    }

    if (have_host_overrides) {
        for (const auto& [ea, host] : host_overrides.entries) {
            const auto found = index_by_ea.find(ea);
            if (found == index_by_ea.end()) {
                std::cerr << "[body-emit-gen] host override EA " << hex_ea(ea)
                          << " is missing from the prepared group list\n";
                return 2;
            }
            std::string host_error;
            if (!validate_host_override_abi(host, entries[found->second].resolution,
                                            &host_error)) {
                std::cerr << "[body-emit-gen] " << host_error << "\n";
                return 2;
            }
        }
    }

    // ---- emit index (sorted by EA) ----
    std::vector<EmitAbiEntry> abi_entries;
    abi_entries.reserve(prepared.size());
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        EmitAbiEntry entry;
        entry.ea = prepared[i].input.ea;
        entry.abi = &entries[i].resolution;
        entry.label_only = prepared[i].input.kind == "label";
        entry.symbol = prepared[i].input.symbol;
        abi_entries.push_back(entry);
    }
    std::vector<EmitImportThunk> import_entries;
    for (const Prepared& p : prepared) {
        if (!p.import_thunk) continue;
        import_entries.push_back(
            EmitImportThunk{p.input.ea, p.import_slot});
    }
    EmitIndex emit_index;
    emit_index.abis =
        std::span<const EmitAbiEntry>(abi_entries.data(), abi_entries.size());
    emit_index.imports = std::span<const EmitImportThunk>(
        import_entries.data(), import_entries.size());
    std::vector<EmitEhTarget> eh_entries;
    if (have_eh_runtime) {
        std::map<guest_ea, std::string_view> input_symbols;
        for (const FunctionInput& input : inputs) {
            input_symbols[input.ea] = input.symbol;
        }
        eh_entries.reserve(eh_runtime_plan.entries.size());
        std::size_t forbidden_count = 0;
        for (const EhRuntimeEntry& eh : eh_runtime_plan.entries) {
            EmitEhTarget entry;
            entry.ea = eh.ea;
            entry.target = eh_target_for_disposition(eh.disposition);
            const auto symbol_it = input_symbols.find(eh.ea);
            if (symbol_it == input_symbols.end() ||
                symbol_it->second.empty()) {
                std::cerr << "[body-emit-gen] eh runtime EA "
                          << hex_ea(eh.ea)
                          << " is missing from the input group table or has "
                             "an empty symbol\n";
                return 2;
            }
            entry.symbol = symbol_it->second;
            entry.eh_class = eh.eh_class;
            if (entry.target == EhTarget::Forbidden) ++forbidden_count;
            eh_entries.push_back(entry);
        }
        std::size_t input_eh_matches = 0;
        for (const FunctionInput& input : inputs) {
            if (eh_runtime_plan.find(input.ea) != nullptr) {
                ++input_eh_matches;
            }
        }
        if (input_eh_matches != eh_runtime_plan.entries.size()) {
            std::cerr << "[body-emit-gen] eh runtime table has "
                      << eh_runtime_plan.entries.size()
                      << " entries but only " << input_eh_matches
                      << " match the input group table\n";
            return 2;
        }
        if (eh_entries.size() != eh_runtime_plan.entries.size()) {
            std::cerr << "[body-emit-gen] eh target span size mismatch\n";
            return 1;
        }
        for (std::size_t i = 1; i < eh_entries.size(); ++i) {
            if (eh_entries[i].ea <= eh_entries[i - 1].ea) {
                std::cerr << "[body-emit-gen] eh target span is not strictly "
                             "EA-ascending at "
                          << hex_ea(eh_entries[i].ea) << "\n";
                return 1;
            }
        }
        std::size_t plan_forbidden = 0;
        for (const EhRuntimeEntry& eh : eh_runtime_plan.entries) {
            if (eh.disposition == EhDisposition::NotGenerated) {
                ++plan_forbidden;
            }
        }
        if (forbidden_count != plan_forbidden) {
            std::cerr << "[body-emit-gen] eh target span is missing a "
                         "not_generated EA\n";
            return 1;
        }
    }
    emit_index.eh_targets =
        std::span<const EmitEhTarget>(eh_entries.data(), eh_entries.size());

    // ---- prototypes (same signature source as definitions) ----
    std::string prototypes;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const BodyAbiResolution& resolution = entries[i].resolution;
        const abi::BodyAbiResolution* signature_abi =
            resolution.generated ? &resolution : nullptr;
        prototypes += render_prototype(prepared[i].input.ea, signature_abi);
        prototypes += "\n";
    }

    // ---- pass 2: emit ----
    std::vector<EmitResult> results;
    std::vector<ImportUse> all_imports;
    const auto run_emit = [&](const std::vector<guest_ea>& conflict_slots) {
        results.clear();
        all_imports.clear();
        results.reserve(prepared.size());
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            const Prepared& p = prepared[i];
            const Entry& entry = entries[i];
    if (have_host_overrides) {
                const auto host_it =
                    host_overrides.entries.find(p.input.ea);
                if (host_it != host_overrides.entries.end()) {
                    // Body is hand-written: never call emit_function(), and
                    // emit no body/manual row. The prototype/dispatch entry
                    // still come from the resolved ABI below.
                    results.push_back(make_host_override_result(host_it->second));
                    continue;
                }
            }
            const bool deny =
                !entry.deny_reason.empty() && entry.resolution.generated &&
                !entry.resolution.manual;
            EmitInput input;
            input.entry_ea = p.input.ea;
            input.hull_base_ea = p.hull_base;
            input.hull = std::span<const u8>(p.hull.data(), p.hull.size());
            input.ranges =
                std::span<const CodeRange>(p.ranges.data(), p.ranges.size());
            input.facts = p.scan_ok ? &p.scan.abi : nullptr;
            input.abi = &entry.resolution;
            input.index = &emit_index;
            input.symbol = p.input.symbol;
            input.kind = p.input.kind;
            input.parent = p.input.parent;
            input.owner = p.input.owner;
            input.import_thunk = p.import_thunk;
            input.extent_complete = p.extent_complete;
            input.abi_denied = deny;
            input.deny_reason = entry.deny_reason;
            input.indirect_overrides = std::span<const IndirectOverride>(
                indirect_overrides.data(), indirect_overrides.size());
            input.indirect_conflict_slots =
                std::span<const guest_ea>(conflict_slots.data(),
                                          conflict_slots.size());
            input.target_index = target_enabled ? &target_index : nullptr;
            input.switch_tables = std::span<const SwitchTableFact>(
                p.switch_tables.data(), p.switch_tables.size());
            EmitOptions emit_options;
            emit_options.optimistic_indirect_pending =
                optimistic_indirect_pending;
            EmitResult result = emit_function(input, emit_options);
            for (const ImportUse& use : result.imports) {
                all_imports.push_back(use);
            }
            results.push_back(std::move(result));
        }
    };
    const auto check_override_errors = [&]() {
        bool ok = true;
        for (const EmitResult& result : results) {
            for (const std::string& message : result.override_errors) {
                std::cerr << "[body-emit-gen] indirect " << message << "\n";
                ok = false;
            }
        }
        return ok;
    };
    const auto check_fatal_errors = [&]() {
        bool ok = true;
        for (const EmitResult& result : results) {
            for (const std::string& message : result.fatal_errors) {
                std::cerr << "[body-emit-gen] fatal: " << message << "\n";
                ok = false;
            }
        }
        return ok;
    };

    run_emit({});
    if (!check_fatal_errors()) return 2;
    if (!check_override_errors()) return 2;

    // S2c/Task5: every override call_ea must name an emitted indirect call or
    // indirect tail-jump site.
    {
        std::set<guest_ea> indirect_sites;
        for (const EmitResult& result : results) {
            for (const IndirectCallRecord& rec : result.indirect) {
                indirect_sites.insert(rec.call_ea);
            }
            for (const IndirectCallRecord& rec : result.indirect_jumps) {
                indirect_sites.insert(rec.call_ea);
            }
        }
        bool ok = true;
        for (const IndirectOverride& ov : indirect_overrides) {
            if (indirect_sites.count(ov.call_ea) != 0) continue;
            std::cerr << "[body-emit-gen] indirect override call_ea "
                      << hex_ea(ov.call_ea)
                      << " is not an emitted indirect branch site\n";
            ok = false;
        }
        if (!ok) return 2;
    }

    // S2c: group call(m_abs32) sites by absolute target slot. The signature
    // set includes manual candidates and override definitions (conservative
    // §26.1). A slot with more than one signature forces all non-overridden
    // sites at that slot to manual (the emitter receives the slot list and
    // marks them).
    std::vector<IndirectCallRecord> all_indirect_records;
    for (const EmitResult& result : results) {
        all_indirect_records.insert(all_indirect_records.end(),
                                    result.indirect.begin(),
                                    result.indirect.end());
    }
    const std::vector<guest_ea> conflict_slots =
        body_emit_driver::group_indirect_conflict_slots(
            all_indirect_records);
    if (!conflict_slots.empty()) {
        run_emit(conflict_slots);
        if (!check_fatal_errors()) return 2;
        if (!check_override_errors()) return 2;
    }

    // P0.3: every manual.tsv spot (local and whole-function) must have a
    // matching // MANUAL @<spot_ea> marker in its function text.
    for (std::size_t i = 0; i < results.size(); ++i) {
        const EmitResult& result = results[i];
        for (const ManualSpot& spot : result.spots) {
            if (result.definition.find("// MANUAL @" + hex_ea(spot.ea)) ==
                std::string::npos) {
                std::cerr << "[body-emit-gen] manual marker missing at "
                          << hex_ea(spot.ea) << " in function "
                          << hex_ea(prepared[i].input.ea) << "\n";
                return 1;
            }
        }
        if (result.whole_reason.has_value() &&
            result.definition.find("// MANUAL @" +
                                   hex_ea(prepared[i].input.ea)) ==
                std::string::npos) {
            std::cerr << "[body-emit-gen] whole-function manual marker missing "
                      << "at " << hex_ea(prepared[i].input.ea) << "\n";
            return 1;
        }
    }

    std::map<guest_ea, std::string> symbol_by_ea;
    for (const Prepared& p : prepared) {
        symbol_by_ea[p.input.ea] = p.input.symbol;
    }
    struct IncompatibleRow {
        guest_ea func_ea = 0;
        std::string symbol;
        guest_ea site_ea = 0;
        std::string kind;
        guest_ea target_ea = 0;
        std::string target_symbol;
        std::string form;
        std::string reason;
        std::string detail;
    };
    std::vector<IncompatibleRow> incompatible_rows;
    for (std::size_t i = 0; i < results.size(); ++i) {
        for (const IncompatibleCall& rec : results[i].incompatible) {
            bool has_call_spot = false;
            for (const ManualSpot& spot : results[i].spots) {
                if (spot.ea == rec.site_ea && spot.action == "call_skipped") {
                    has_call_spot = true;
                    break;
                }
            }
            if (!has_call_spot) {
                std::cerr << "[body-emit-gen] incompatible call site has no "
                          << "call_skipped manual spot at "
                          << hex_ea(rec.site_ea) << " in function "
                          << hex_ea(prepared[i].input.ea) << "\n";
                return 1;
            }
            IncompatibleRow row;
            row.func_ea = prepared[i].input.ea;
            row.symbol = prepared[i].input.symbol;
            row.site_ea = rec.site_ea;
            row.kind = rec.tail ? "tail_jmp"
                                : (rec.indirect ? "indirect_call" : "call");
            row.target_ea = rec.target_ea;
            const auto target = symbol_by_ea.find(rec.target_ea);
            row.target_symbol =
                target == symbol_by_ea.end() ? "-" : target->second;
            row.form = rec.form;
            row.reason = reason_name(rec.reason);
            row.detail = rec.detail;
            incompatible_rows.push_back(std::move(row));
        }
    }
    std::sort(incompatible_rows.begin(), incompatible_rows.end(),
              [](const IncompatibleRow& a, const IncompatibleRow& b) {
                  if (a.func_ea != b.func_ea) return a.func_ea < b.func_ea;
                  if (a.site_ea != b.site_ea) return a.site_ea < b.site_ea;
                  if (a.kind != b.kind) return a.kind < b.kind;
                  if (a.target_ea != b.target_ea) {
                      return a.target_ea < b.target_ea;
                  }
                  if (a.form != b.form) return a.form < b.form;
                  if (a.reason != b.reason) return a.reason < b.reason;
                  return a.detail < b.detail;
              });
    std::string incompatible =
        "func_ea\tsymbol\tsite_ea\tkind\ttarget_ea\ttarget_symbol\tform\t"
        "reason\tdetail\n";
    for (const IncompatibleRow& row : incompatible_rows) {
        incompatible += hex_ea(row.func_ea);
        incompatible += '\t'; incompatible += escape_field(row.symbol);
        incompatible += '\t'; incompatible += hex_ea(row.site_ea);
        incompatible += '\t'; incompatible += escape_field(row.kind);
        incompatible += '\t'; incompatible += hex_ea(row.target_ea);
        incompatible += '\t'; incompatible += escape_field(row.target_symbol);
        incompatible += '\t'; incompatible += escape_field(row.form);
        incompatible += '\t'; incompatible += row.reason;
        incompatible += '\t'; incompatible += escape_field(row.detail);
        incompatible += '\n';
    }

    struct IndirectRow {
        guest_ea func_ea = 0;
        std::string symbol;
        guest_ea call_ea = 0;
        std::string form;
        std::string target_kind;
        bool ecx = false;
        bool edx = false;
        bool eax = false;
        bool ebx = false;
        bool esi = false;
        bool edi = false;
        u8 stack_args = 0;
        std::string status;
        std::string reason;
        std::string note;
    };
    std::vector<IndirectRow> indirect_rows;
    for (std::size_t i = 0; i < results.size(); ++i) {
        const Prepared& p = prepared[i];
        const auto add_row = [&](const IndirectCallRecord& rec) {
            IndirectRow row;
            row.func_ea = p.input.ea;
            row.symbol = p.input.symbol;
            row.call_ea = rec.call_ea;
            row.form = rec.form;
            row.target_kind = rec.target_kind;
            row.ecx = rec.ecx;
            row.edx = rec.edx;
            row.eax = rec.eax;
            row.ebx = rec.ebx;
            row.esi = rec.esi;
            row.edi = rec.edi;
            row.stack_args = rec.stack_args;
            row.status = indirect_status_name(rec.status);
            row.reason = (rec.status == IndirectStatus::AutoInferred ||
                          rec.status == IndirectStatus::AutoOverride)
                             ? std::string("-")
                             : std::string(reason_name(rec.reason));
            row.note = rec.note;
            indirect_rows.push_back(std::move(row));
        };
        for (const IndirectCallRecord& rec : results[i].indirect) {
            add_row(rec);
        }
        // Task5: indirect tail-jump sites share the indirect_calls.tsv row
        // shape (form=jmp(...)); call conflict grouping still uses only
        // result.indirect.
        for (const IndirectCallRecord& rec : results[i].indirect_jumps) {
            add_row(rec);
        }
    }
    std::sort(indirect_rows.begin(), indirect_rows.end(),
              [](const IndirectRow& a, const IndirectRow& b) {
                  if (a.func_ea != b.func_ea) return a.func_ea < b.func_ea;
                  return a.call_ea < b.call_ea;
              });
    std::string indirect_calls =
        "func_ea\tsymbol\tcall_ea\tform\ttarget_kind\tecx\tedx\teax\tebx\t"
        "esi\tedi\tstack_args\tstatus\treason\tnote\n";
    for (const IndirectRow& row : indirect_rows) {
        indirect_calls += hex_ea(row.func_ea);
        indirect_calls += '\t'; indirect_calls += escape_field(row.symbol);
        indirect_calls += '\t'; indirect_calls += hex_ea(row.call_ea);
        indirect_calls += '\t'; indirect_calls += escape_field(row.form);
        indirect_calls += '\t'; indirect_calls += escape_field(row.target_kind);
        indirect_calls += '\t'; indirect_calls += row.ecx ? "1" : "0";
        indirect_calls += '\t'; indirect_calls += row.edx ? "1" : "0";
        indirect_calls += '\t'; indirect_calls += row.eax ? "1" : "0";
        indirect_calls += '\t'; indirect_calls += row.ebx ? "1" : "0";
        indirect_calls += '\t'; indirect_calls += row.esi ? "1" : "0";
        indirect_calls += '\t'; indirect_calls += row.edi ? "1" : "0";
        indirect_calls += '\t';
        indirect_calls += std::to_string(row.stack_args);
        indirect_calls += '\t'; indirect_calls += row.status;
        indirect_calls += '\t'; indirect_calls += row.reason;
        indirect_calls += '\t'; indirect_calls += escape_field(row.note);
        indirect_calls += '\n';
    }

    const std::string support = render_support_header(
        std::span<const ImportUse>(all_imports.data(), all_imports.size()));

    // ---- 16-way contiguous EA split, balanced by cumulative decoded_insns ----
    std::vector<int> part_of(prepared.size(), 0);
    {
        std::size_t total_decoded = 0;
        for (const EmitResult& result : results) {
            total_decoded += result.decoded_insns;
        }
        std::size_t cumulative = 0;
        int part = 0;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            if (part < 15 &&
                cumulative >=
                    (total_decoded * static_cast<std::size_t>(part + 1)) / 16u &&
                (prepared.size() - i) > static_cast<std::size_t>(15 - part)) {
                ++part;
            }
            part_of[i] = part;
            cumulative += results[i].decoded_insns;
        }
    }

    // ---- manifest ----
    std::string manifest =
        "ea\tsymbol\tkind\tparent\towner\tstatus\tprimary_reason\t"
        "manual_spots\treasons\tdecoded_insns\tlowered_insns\t"
        "extent_complete\tabi_source\tecx\tedx\tstack_offsets\tcleanup\t"
        "ret_imm\treturn_unconfirmed\tstatic_insns\tnotes\tdetail\tpart\t"
        "return_kind\treturn_source\n";
    std::vector<ManualRow> manual_rows;
    std::size_t total_spots = 0;
    std::size_t status_auto = 0;
    std::size_t status_local = 0;
    std::size_t status_whole = 0;
    std::size_t status_host = 0;
    std::size_t status_not_generated = 0;
    std::map<std::string, std::size_t> primary_reason_counts;
    const auto append_not_generated_row = [&](const NotGeneratedRow& ng) {
        const FunctionInput& input = *ng.input;
        std::string row;
        row += hex_ea(input.ea);
        row += '\t'; row += escape_field(input.symbol);
        row += '\t'; row += escape_field(input.kind);
        row += '\t'; row += escape_field(input.parent);
        row += '\t'; row += escape_field(input.owner);
        row += '\t'; row += emit_status_name(EmitStatus::NotGenerated);
        row += '\t'; row += escape_field(ng.eh_class);
        row += '\t'; row += "0";
        row += '\t'; row += "-";
        row += '\t'; row += "0";
        row += '\t'; row += "0";
        row += '\t'; row += "false";
        row += '\t'; row += "none";
        row += '\t'; row += "NA";
        row += '\t'; row += "NA";
        row += '\t'; row += "NA";
        row += '\t'; row += "NA";
        row += '\t'; row += "NA";
        row += '\t'; row += "NA";
        row += '\t'; row += std::to_string(input.static_insns);
        row += '\t'; row += "-";
        row += '\t'; row += escape_field(ng.note);
        row += '\t'; row += "-";
        row += '\t'; row += "NA";
        row += '\t'; row += "NA";
        row += '\n';
        manifest += row;
        ++status_not_generated;
    };
    std::size_t next_not_generated = 0;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        while (next_not_generated < not_generated_rows.size() &&
               not_generated_rows[next_not_generated].input->ea <
                   prepared[i].input.ea) {
            append_not_generated_row(not_generated_rows[next_not_generated]);
            ++next_not_generated;
        }
        const Prepared& p = prepared[i];
        const BodyAbiResolution& resolution = entries[i].resolution;
        const EmitResult& result = results[i];
        std::map<std::string, std::size_t> reason_counts;
        for (const ManualSpot& spot : result.spots) {
            ++reason_counts[reason_name(spot.reason)];
        }
        std::string reasons;
        for (const auto& [name, count] : reason_counts) {
            if (!reasons.empty()) reasons += ";";
            reasons += name + "=" + std::to_string(count);
        }
        if (reasons.empty()) reasons = "-";
        std::string primary = "-";
        const bool is_host = result.status == EmitStatus::HostOverride;
        if (is_host) {
            primary = host_overrides.entries.at(p.input.ea).reason;
        } else if (result.whole_reason) {
            primary = reason_name(*result.whole_reason);
        } else if (!reason_counts.empty()) {
            std::size_t best = 0;
            for (const auto& [name, count] : reason_counts) {
                if (count > best ||
                    (count == best && (primary == "-" || name < primary))) {
                    best = count;
                    primary = name;
                }
            }
        }
        std::string notes;
        for (const std::string& note : result.notes) {
            if (!notes.empty()) notes += ";";
            notes += note;
        }
        if (notes.empty()) notes = "-";
        const bool generated = resolution.generated;
        std::string row;
        row += hex_ea(p.input.ea);
        row += '\t'; row += escape_field(p.input.symbol);
        row += '\t'; row += escape_field(p.input.kind);
        row += '\t'; row += escape_field(p.input.parent);
        row += '\t'; row += escape_field(p.input.owner);
        row += '\t'; row += emit_status_name(result.status);
        row += '\t'; row += primary;
        row += '\t'; row += std::to_string(result.spots.size());
        row += '\t'; row += reasons;
        row += '\t'; row += std::to_string(result.decoded_insns);
        row += '\t'; row += std::to_string(result.lowered_insns);
        row += '\t'; row += p.extent_complete ? "true" : "false";
        row += '\t';
        row += generated ? (resolution.manual ? "manual" : "auto") : "none";
        row += '\t';
        row += generated ? (resolution.ecx ? "yes" : "no") : "NA";
        row += '\t';
        row += generated ? (resolution.edx ? "yes" : "no") : "NA";
        row += '\t';
        row += generated ? offsets_text(resolution.stack_offsets) : "NA";
        row += '\t';
        row += generated ? cleanup_name(resolution.cleanup) : "NA";
        row += '\t';
        row += generated ? std::to_string(resolution.ret_imm_bytes) : "NA";
        row += '\t';
        row += generated
                   ? (resolution.return_unconfirmed ? "true" : "false")
                   : "NA";
        row += '\t'; row += std::to_string(p.input.static_insns);
        row += '\t'; row += notes;
        row += '\t';
        row += (result.whole_reason || is_host) ? escape_field(result.detail)
                                                : "-";
        row += '\t';
        {
            char part_name[32];
            std::snprintf(part_name, sizeof(part_name), "functions_%02d.cpp",
                          part_of[i]);
            row += part_name;
        }
        row += '\t';
        row += generated ? return_kind_name(resolution.return_kind) : "NA";
        row += '\t';
        row += generated ? return_source_name(resolution.return_source) : "NA";
        row += '\n';
        manifest += row;

        if (result.status == EmitStatus::EmittedAuto) ++status_auto;
        if (result.status == EmitStatus::EmittedLocalManual) ++status_local;
        if (result.status == EmitStatus::ManualFunction) {
            ++status_whole;
            ++primary_reason_counts[primary];
        }
        if (result.status == EmitStatus::HostOverride) ++status_host;
        total_spots += result.spots.size();
        if (result.whole_reason) {
            ManualRow manual;
            manual.func_ea = p.input.ea;
            manual.symbol = p.input.symbol;
            manual.spot_ea = p.input.ea;
            manual.spot_len = 0;
            manual.mnemonic = "-";
            manual.reason = reason_name(*result.whole_reason);
            manual.op_class = "whole";
            manual.form = "whole_function";
            manual.action = "whole_function";
            manual.detail = result.detail;
            manual_rows.push_back(std::move(manual));
        }
        for (const ManualSpot& spot : result.spots) {
            ManualRow manual;
            manual.func_ea = p.input.ea;
            manual.symbol = p.input.symbol;
            manual.spot_ea = spot.ea;
            manual.spot_len = spot.length;
            manual.mnemonic = spot.mnemonic;
            manual.reason = reason_name(spot.reason);
            manual.op_class = spot.op_class;
            manual.form = spot.form;
            manual.action = spot.action;
            manual.detail = spot.detail;
            manual_rows.push_back(std::move(manual));
        }
    }
    while (next_not_generated < not_generated_rows.size()) {
        append_not_generated_row(not_generated_rows[next_not_generated]);
        ++next_not_generated;
    }
    std::sort(manual_rows.begin(), manual_rows.end(),
              [](const ManualRow& a, const ManualRow& b) {
                  return std::tie(a.func_ea, a.spot_ea, a.reason, a.mnemonic,
                                  a.op_class, a.form, a.action, a.detail) <
                         std::tie(b.func_ea, b.spot_ea, b.reason, b.mnemonic,
                                  b.op_class, b.form, b.action, b.detail);
              });
    std::string manual =
        "func_ea\tsymbol\tspot_ea\tspot_len\tmnemonic\treason\tclass\tform\t"
        "action\tdetail\n";
    for (const ManualRow& row : manual_rows) {
        manual += hex_ea(row.func_ea);
        manual += '\t'; manual += escape_field(row.symbol);
        manual += '\t'; manual += hex_ea(row.spot_ea);
        manual += '\t'; manual += std::to_string(row.spot_len);
        manual += '\t'; manual += escape_field(row.mnemonic);
        manual += '\t'; manual += row.reason;
        manual += '\t'; manual += escape_field(row.op_class);
        manual += '\t'; manual += escape_field(row.form);
        manual += '\t'; manual += escape_field(row.action);
        manual += '\t'; manual += escape_field(row.detail);
        manual += '\n';
    }

    // ---- self-checks ----
    if (results.size() != prepared.size() ||
        prepared.size() + not_generated_rows.size() != inputs.size()) {
        std::cerr << "[body-emit-gen] result count mismatch\n";
        return 1;
    }
    if (status_auto + status_local + status_whole + status_host +
            status_not_generated != inputs.size()) {
        std::cerr << "[body-emit-gen] status total mismatch\n";
        return 1;
    }
    const auto is_host_at = [&](std::size_t i) {
        return have_host_overrides &&
               host_overrides.entries.count(prepared[i].input.ea) != 0;
    };
    std::vector<std::string> expected_prototypes;
    std::vector<std::string> expected_signatures;
    expected_prototypes.reserve(prepared.size());
    expected_signatures.reserve(prepared.size());
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const BodyAbiResolution& resolution = entries[i].resolution;
        const abi::BodyAbiResolution* signature_abi =
            resolution.generated ? &resolution : nullptr;
        expected_prototypes.push_back(
            render_prototype(prepared[i].input.ea, signature_abi));
        expected_signatures.push_back(
            render_signature(prepared[i].input.ea, signature_abi));
    }
    const auto collect_guest_lines =
        [](const std::string& text, std::vector<std::string>* lines) {
            std::size_t pos = 0;
            while (pos < text.size()) {
                const std::size_t nl = text.find('\n', pos);
                const std::size_t line_end =
                    nl == std::string::npos ? text.size() : nl;
                const std::string line = text.substr(pos, line_end - pos);
                if (line.rfind("std::uint32_t guest_fn_", 0) == 0 ||
                    line.rfind("std::uint64_t guest_fn_", 0) == 0 ||
                    line.rfind("double guest_fn_", 0) == 0 ||
                    line.rfind("void guest_fn_", 0) == 0) {
                    lines->push_back(line);
                }
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
        };

    // Shared prototype header: all prototypes in EA order, no definitions.
    std::string functions_header;
    functions_header +=
        "// Generated by age_engine_body_emit_gen. Do not edit.\n"
        "#pragma once\n"
        "#include <cstdint>\n\n"
        "namespace age::generated {\n\n"
        "// Prototypes.\n";
    functions_header += prototypes;
    functions_header += "\n}  // namespace age::generated\n";
    {
        std::vector<std::string> lines;
        collect_guest_lines(functions_header, &lines);
        if (lines.size() != prepared.size()) {
            std::cerr << "[body-emit-gen] functions.hpp prototype count "
                      << "mismatch: " << lines.size() << " vs "
                      << prepared.size() << "\n";
            return 1;
        }
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].empty() || lines[i].back() != ';') {
                std::cerr << "[body-emit-gen] functions.hpp contains a "
                          << "definition at " << hex_ea(prepared[i].input.ea)
                          << "\n";
                return 1;
            }
            if (lines[i] != expected_prototypes[i]) {
                std::cerr << "[body-emit-gen] functions.hpp prototype mismatch "
                          << "at " << hex_ea(prepared[i].input.ea) << "\n";
                return 1;
            }
        }
    }

    // Static guest dispatch table: every guest_fn_* prototype/definition gets
    // one entry keyed by its guest EA with the canonical ABI signature tag of
    // the emitted prototype.  EA order matches functions.hpp (strictly
    // ascending); lookup_guest_fn is a binary search over this table.
    std::string guest_dispatch;
    guest_dispatch +=
        "// Generated by age_engine_body_emit_gen. Do not edit.\n"
        "// Static guest function dispatch table: EA -> host function pointer +\n"
        "// ABI signature tag (rt::resolve_fn<Fn> lookup).\n"
        "#include <cstddef>\n"
        "#include <cstdint>\n\n"
        "#include \"functions.hpp\"\n"
        "#include \"runtime/dynamic_dispatch.h\"\n\n"
        "namespace age::generated::dispatch {\n\n"
        "const ::age::runtime::dynamic_dispatch::GuestFnEntry "
        "kGuestFnEntries[] = {\n";
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        if (i > 0 && prepared[i].input.ea <= prepared[i - 1].input.ea) {
            std::cerr << "[body-emit-gen] guest dispatch table EA order "
                         "is not strictly ascending at "
                      << hex_ea(prepared[i].input.ea) << "\n";
            return 1;
        }
        const BodyAbiResolution& resolution = entries[i].resolution;
        const abi::BodyAbiResolution* signature_abi =
            resolution.generated ? &resolution : nullptr;
        std::uint8_t reg_mask = 0u;
        if (signature_abi != nullptr) {
            if (signature_abi->ecx) reg_mask |= (1u << 0);
            if (signature_abi->edx) reg_mask |= (1u << 1);
            if (signature_abi->eax) reg_mask |= (1u << 2);
            if (signature_abi->ebx) reg_mask |= (1u << 3);
            if (signature_abi->esi) reg_mask |= (1u << 4);
            if (signature_abi->edi) reg_mask |= (1u << 5);
        }
        char reg_mask_buf[8];
        std::snprintf(reg_mask_buf, sizeof(reg_mask_buf), "0x%02Xu",
                      static_cast<unsigned>(reg_mask));
        guest_dispatch += "    {" + hex_ea(prepared[i].input.ea) + "u, "
                          "reinterpret_cast<std::uintptr_t>("
                          "&::age::generated::guest_fn_" +
                          hex8(static_cast<u32>(prepared[i].input.ea)) + "), " +
                          render_signature_tag(signature_abi) + ", " +
                          reg_mask_buf + "},\n";
    }
    guest_dispatch +=
        "};\n"
        "constexpr std::size_t kGuestFnEntryCount =\n"
        "    sizeof(kGuestFnEntries) / sizeof(kGuestFnEntries[0]);\n\n"
        "const ::age::runtime::dynamic_dispatch::GuestFnEntry*\n"
        "lookup_guest_fn(std::uint32_t ea) noexcept {\n"
        "    std::size_t lo = 0;\n"
        "    std::size_t hi = kGuestFnEntryCount;\n"
        "    while (lo < hi) {\n"
        "        const std::size_t mid = lo + (hi - lo) / 2;\n"
        "        if (kGuestFnEntries[mid].ea < ea) {\n"
        "            lo = mid + 1;\n"
        "        } else {\n"
        "            hi = mid;\n"
        "        }\n"
        "    }\n"
        "    if (lo < kGuestFnEntryCount && kGuestFnEntries[lo].ea == ea) {\n"
        "        return &kGuestFnEntries[lo];\n"
        "    }\n"
        "    return nullptr;\n"
        "}\n\n"
        "}  // namespace age::generated::dispatch\n";
    {
        const std::string dispatch_needle = "&::age::generated::guest_fn_";
        std::size_t dispatch_count = 0;
        std::size_t pos = 0;
        while ((pos = guest_dispatch.find(dispatch_needle, pos)) !=
               std::string::npos) {
            ++dispatch_count;
            pos += dispatch_needle.size();
        }
        if (dispatch_count != prepared.size()) {
            std::cerr << "[body-emit-gen] guest dispatch entry count mismatch: "
                      << dispatch_count << " vs " << prepared.size() << "\n";
            return 1;
        }
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            const std::string prefix =
                "    {" + hex_ea(prepared[i].input.ea) + "u, ";
            const std::string bind =
                "&::age::generated::guest_fn_" +
                hex8(static_cast<u32>(prepared[i].input.ea));
            const std::size_t begin = guest_dispatch.find(prefix);
            const std::size_t end =
                begin == std::string::npos
                    ? std::string::npos
                    : guest_dispatch.find("},\n", begin);
            if (begin == std::string::npos || end == std::string::npos ||
                guest_dispatch.find(bind, begin) > end) {
                std::cerr << "[body-emit-gen] guest dispatch entry missing for "
                          << hex_ea(prepared[i].input.ea) << "\n";
                return 1;
            }
            const BodyAbiResolution& resolution = entries[i].resolution;
            const abi::BodyAbiResolution* signature_abi =
                resolution.generated ? &resolution : nullptr;
            if (guest_dispatch.substr(begin, end - begin)
                    .find(render_signature_tag(signature_abi)) ==
                std::string::npos) {
                std::cerr << "[body-emit-gen] guest dispatch signature tag "
                          << "mismatch for " << hex_ea(prepared[i].input.ea)
                          << "\n";
                return 1;
            }
        }
    }

    // Link-time anchor for host-implemented bodies. This file is compiled
    // directly into every consumer of age_engine_generated (INTERFACE source
    // in CMakeLists.txt), so its dynamic initializer forces every
    // host_override guest_fn_* symbol to be present at link time.
    std::string host_link_anchor;
    host_link_anchor +=
        "// Generated by age_engine_body_emit_gen. Do not edit.\n"
        "// Link-time anchor: taking the address of every host-overridden\n"
        "// guest_fn_* forces the hand-written definition to participate in\n"
        "// the link (a missing definition is an undefined symbol).\n"
        "#include \"functions.hpp\"\n"
        "#include <cstdint>\n\n"
        "namespace age::generated {\n"
        "namespace {\n\n"
        "struct HostLinkAnchor {\n"
        "    HostLinkAnchor() noexcept {\n";
    {
        std::size_t anchor_index = 0;
        for (const auto& [ea, host] : host_overrides.entries) {
            (void)host;
            host_link_anchor += "        auto* volatile p" +
                                std::to_string(anchor_index) +
                                " = &guest_fn_" +
                                hex8(static_cast<u32>(ea)) + ";\n";
            host_link_anchor += "        (void)p" +
                                std::to_string(anchor_index) + ";\n";
            ++anchor_index;
        }
    }
    host_link_anchor +=
        "    }\n"
        "};\n\n"
        "const HostLinkAnchor host_link_anchor_instance;\n\n"
        "}  // namespace\n"
        "}  // namespace age::generated\n";

    // 16 part files: contiguous EA ranges, one part per group, no prototypes.
    std::array<std::string, 16> part_texts;
    std::array<std::size_t, 16> part_groups{};
    std::array<std::size_t, 16> part_decoded{};
    std::array<guest_ea, 16> part_first{};
    std::array<guest_ea, 16> part_last{};
    for (std::size_t i = 1; i < prepared.size(); ++i) {
        if (part_of[i] < part_of[i - 1]) {
            std::cerr << "[body-emit-gen] part assignment is not EA-ordered\n";
            return 1;
        }
    }
    if (!prepared.empty() && (part_of.front() != 0 || part_of.back() != 15)) {
        std::cerr << "[body-emit-gen] part range does not span 00..15\n";
        return 1;
    }
    for (int p = 0; p < 16; ++p) {
        std::size_t first = kNoIndex;
        std::size_t last = kNoIndex;
        std::size_t groups = 0;
        std::size_t decoded = 0;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            if (part_of[i] != p) continue;
            if (first == kNoIndex) first = i;
            last = i;
            ++groups;
            decoded += results[i].decoded_insns;
        }
        char part_name[32];
        std::snprintf(part_name, sizeof(part_name), "functions_%02d.cpp", p);
        if (groups == 0) {
            std::cerr << "[body-emit-gen] part " << part_name
                      << " has no groups\n";
            return 1;
        }
        part_groups[static_cast<std::size_t>(p)] = groups;
        part_decoded[static_cast<std::size_t>(p)] = decoded;
        part_first[static_cast<std::size_t>(p)] = prepared[first].input.ea;
        part_last[static_cast<std::size_t>(p)] = prepared[last].input.ea;
        std::string& text = part_texts[static_cast<std::size_t>(p)];
        text += "// Generated by age_engine_body_emit_gen. Do not edit.\n";
        char part_header[160];
        std::snprintf(part_header, sizeof(part_header),
                      "// part %02d/16 EA [0x%08X, 0x%08X] groups=%zu "
                      "decoded_insns=%zu\n",
                      p, static_cast<unsigned>(part_first[static_cast<std::size_t>(p)]),
                      static_cast<unsigned>(part_last[static_cast<std::size_t>(p)]),
                      groups, decoded);
        text += part_header;
        text += "#include \"functions.hpp\"\n";
        text += "#include \"support.hpp\"\n\n";
        text += "namespace age::generated {\n\n";
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            if (part_of[i] == p) text += results[i].definition;
        }
        text += "}  // namespace age::generated\n";
    }
    std::size_t total_definition_lines = 0;
    for (int p = 0; p < 16; ++p) {
        const std::string& text = part_texts[static_cast<std::size_t>(p)];
        if (text.find("#include \"functions.hpp\"") == std::string::npos ||
            text.find("#include \"support.hpp\"") == std::string::npos ||
            text.find("// part ") == std::string::npos) {
            std::cerr << "[body-emit-gen] part header/include self-check "
                      << "failed for part " << p << "\n";
            return 1;
        }
        std::vector<std::string> lines;
        collect_guest_lines(text, &lines);
        std::vector<std::string> expected;
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            if (part_of[i] == p && !is_host_at(i)) {
                expected.push_back(expected_signatures[i]);
            }
        }
        if (lines.size() != expected.size()) {
            std::cerr << "[body-emit-gen] part " << p
                      << " definition count mismatch: " << lines.size()
                      << " vs " << expected.size() << "\n";
            return 1;
        }
        for (std::size_t k = 0; k < lines.size(); ++k) {
            if (!lines[k].empty() && lines[k].back() == ';') {
                std::cerr << "[body-emit-gen] part " << p
                          << " contains a prototype line\n";
                return 1;
            }
            if (lines[k] != expected[k]) {
                std::cerr << "[body-emit-gen] part " << p
                          << " definition signature mismatch at index " << k
                          << "\n";
                return 1;
            }
        }
        total_definition_lines += lines.size();
    }
    std::size_t host_count = 0;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        if (is_host_at(i)) ++host_count;
    }
    if (total_definition_lines != prepared.size() - host_count) {
        std::cerr << "[body-emit-gen] definitions across parts do not equal "
                  << "the non-host group count: " << total_definition_lines
                  << " vs " << prepared.size() - host_count << "\n";
        return 1;
    }
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        if (!is_host_at(i)) continue;
        const std::string& definition = results[i].definition;
        const std::string marker =
            "// host-implemented: " + hex_ea(prepared[i].input.ea) + " ";
        if (definition.rfind(marker, 0) != 0) {
            std::cerr << "[body-emit-gen] host marker missing for "
                      << hex_ea(prepared[i].input.ea) << "\n";
            return 1;
        }
        if (definition.find("guest_fn_") != std::string::npos ||
            definition.find("manual_trap") != std::string::npos ||
            definition.find("// MANUAL @") != std::string::npos) {
            std::cerr << "[body-emit-gen] host override emitted a body for "
                      << hex_ea(prepared[i].input.ea) << "\n";
            return 1;
        }
        if (!results[i].spots.empty() || results[i].whole_reason.has_value()) {
            std::cerr << "[body-emit-gen] host override produced manual rows "
                      << "for " << hex_ea(prepared[i].input.ea) << "\n";
            return 1;
        }
    }
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const std::string& part = part_texts[static_cast<std::size_t>(part_of[i])];
        if (part.find(results[i].definition) == std::string::npos) {
            std::cerr << "[body-emit-gen] definition missing from its part for "
                      << hex_ea(prepared[i].input.ea) << "\n";
            return 1;
        }
    }

    std::error_code ec;
    std::filesystem::create_directories(out_dir_text, ec);
    if (ec) {
        std::cerr << "[body-emit-gen] cannot create output directory: "
                  << ec.message() << "\n";
        return 1;
    }
    const std::filesystem::path out_dir(out_dir_text);
    std::vector<std::pair<std::string, std::string>> files;
    for (int p = 0; p < 16; ++p) {
        char part_name[32];
        std::snprintf(part_name, sizeof(part_name), "functions_%02d.cpp", p);
        files.push_back(
            {part_name, part_texts[static_cast<std::size_t>(p)]});
    }
    files.push_back({"functions.hpp", functions_header});
    files.push_back({"guest_dispatch_table.cpp", guest_dispatch});
    files.push_back({"host_link_anchor.cpp", host_link_anchor});
    files.push_back({"support.hpp", support});
    files.push_back({"manifest.tsv", manifest});
    files.push_back({"manual.tsv", manual});
    files.push_back({"incompatible.tsv", incompatible});
    files.push_back({"indirect_calls.tsv", indirect_calls});
    {
        auto reg_mask_from_bools = [](bool eax, bool ecx, bool edx, bool ebx,
                                      bool esi, bool edi) noexcept {
            RegArgMask mask = RegArgMask::None;
            if (eax) mask = mask | RegArgMask::Eax;
            if (ecx) mask = mask | RegArgMask::Ecx;
            if (edx) mask = mask | RegArgMask::Edx;
            if (ebx) mask = mask | RegArgMask::Ebx;
            if (esi) mask = mask | RegArgMask::Esi;
            if (edi) mask = mask | RegArgMask::Edi;
            return mask;
        };

        std::vector<FunctionAbiRecord> fn_abi_records;
        fn_abi_records.reserve(prepared.size());
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            const BodyAbiResolution& res = entries[i].resolution;
            FunctionAbiRecord rec;
            rec.entry_ea = prepared[i].input.ea;
            rec.symbol = prepared[i].input.symbol;
            rec.generated = res.generated;
            rec.reg_args = reg_mask_from_bools(res.eax, res.ecx, res.edx,
                                               res.ebx, res.esi, res.edi);
            rec.stack_args = static_cast<u8>(
                std::min<std::size_t>(res.stack_offsets.size(), 255));
            rec.return_kind = res.return_kind;
            rec.cleanup = res.cleanup;
            rec.noreturn = res.no_ret;
            rec.source = res.manual
                             ? RecordSource::Override
                             : (res.inherited ? RecordSource::Derived
                                              : RecordSource::Auto);
            rec.note = res.manual
                           ? res.manual_group
                           : (res.generated ? std::string()
                                            : res.unsupported_reason);
            fn_abi_records.push_back(std::move(rec));
        }
        std::sort(fn_abi_records.begin(), fn_abi_records.end(),
                  [](const FunctionAbiRecord& a, const FunctionAbiRecord& b) {
                      return a.entry_ea < b.entry_ea;
                  });

        std::vector<IndirectCallAbiRecord> indirect_abi_records;
        auto push_indirect_abi = [&](const IndirectCallRecord& src) {
            IndirectCallAbiRecord rec;
            rec.call_ea = src.call_ea;
            rec.target_kind = src.target_kind;
            rec.target_ea =
                src.resolved_ea != 0
                    ? src.resolved_ea
                    : (src.has_abs_target ? src.target_ea : guest_ea{0});
            if (rec.target_ea != 0) rec.candidates.push_back(rec.target_ea);
            rec.reg_args = reg_mask_from_bools(src.eax, src.ecx, src.edx,
                                               src.ebx, src.esi, src.edi);
            rec.stack_args = src.stack_args;
            if (src.status == IndirectStatus::AutoOverride) {
                rec.source = RecordSource::Override;
            } else if (src.status == IndirectStatus::ManualAmbiguous ||
                       src.status == IndirectStatus::ManualUnsupported) {
                rec.source = RecordSource::Conflict;
            } else {
                rec.source = RecordSource::Auto;
            }
            rec.note = src.note;
            indirect_abi_records.push_back(std::move(rec));
        };
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            for (const IndirectCallRecord& rec : results[i].indirect) {
                push_indirect_abi(rec);
            }
            for (const IndirectCallRecord& rec : results[i].indirect_jumps) {
                push_indirect_abi(rec);
            }
        }
        std::sort(indirect_abi_records.begin(), indirect_abi_records.end(),
                  [](const IndirectCallAbiRecord& a,
                     const IndirectCallAbiRecord& b) {
                      return a.call_ea < b.call_ea;
                  });

        files.push_back({"function_abi.auto.tsv",
                         serialize_function_abis_tsv(fn_abi_records)});
        files.push_back({"indirect_abi.auto.tsv",
                         serialize_indirect_abis_tsv(indirect_abi_records)});
    }
    {
        std::size_t refs = 0;
        std::size_t pos = 0;
        const std::string needle = "&guest_fn_";
        while ((pos = host_link_anchor.find(needle, pos)) !=
               std::string::npos) {
            ++refs;
            pos += needle.size();
        }
        if (refs != host_overrides.entries.size()) {
            std::cerr << "[body-emit-gen] host link anchor reference count "
                      << "mismatch: " << refs << " vs "
                      << host_overrides.entries.size() << "\n";
            return 1;
        }
    }
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> renames;
    bool temp_ok = true;
    for (const auto& [name, content] : files) {
        const std::filesystem::path final_path = out_dir / name;
        const std::filesystem::path temp_path = out_dir / (name + ".tmp");
        temp_ok = write_temp_file(temp_path, content, &error) && temp_ok;
        renames.push_back({temp_path, final_path});
    }
    if (!temp_ok) {
        std::cerr << "[body-emit-gen] " << error << "\n";
        for (const auto& [temp, unused] : renames) {
            (void)unused;
            std::filesystem::remove(temp, ec);
        }
        return 1;
    }
    for (const auto& [temp, final] : renames) {
        std::filesystem::remove(final, ec);
        ec.clear();
        std::filesystem::rename(temp, final, ec);
        if (ec) {
            std::cerr << "[body-emit-gen] cannot replace output "
                      << final.string() << ": " << ec.message() << "\n";
            for (const auto& [remaining_temp, unused] : renames) {
                (void)unused;
                std::error_code cleanup_ec;
                std::filesystem::remove(remaining_temp, cleanup_ec);
            }
            return 1;
        }
    }

    std::cout << "input_rows=" << inputs.size() << "\n";
    std::cout << "status_emitted_auto=" << status_auto << "\n";
    std::cout << "status_emitted_local_manual=" << status_local << "\n";
    std::cout << "status_manual_function=" << status_whole << "\n";
    std::cout << "status_host_override=" << status_host << "\n";
    std::cout << "status_not_generated=" << status_not_generated << "\n";
    std::cout << "manual_spots_local=" << total_spots << "\n";
    std::cout << "manual_rows=" << manual_rows.size() << "\n";
    std::cout << "output_parts=16\n";
    std::cout << "incompatible_calls=" << incompatible_rows.size() << "\n";
    std::map<std::string, std::size_t> indirect_status_counts;
    for (const IndirectRow& row : indirect_rows) {
        ++indirect_status_counts[row.status];
    }
    std::cout << "indirect_calls=" << indirect_rows.size() << "\n";
    for (const auto& [status, count] : indirect_status_counts) {
        std::cout << "indirect_" << status << "=" << count << "\n";
    }
    std::cout << "indirect_slot_conflicts=" << conflict_slots.size() << "\n";
    if (target_enabled) {
        std::map<TargetResolution, std::size_t> target_counts;
        std::size_t source_target_auto = 0;
        std::size_t source_target_manual = 0;
        std::size_t source_infer_auto = 0;
        std::size_t source_infer_manual = 0;
        std::size_t source_override = 0;
        std::size_t target_abi_unavailable = 0;
        std::size_t target_args_mismatch = 0;
        std::size_t worklist_failed_functions = 0;
        std::size_t worklist_failed_sites = 0;
        for (const EmitResult& result : results) {
            if (result.target_worklist_failed) {
                ++worklist_failed_functions;
            }
            for (const IndirectCallRecord& rec : result.indirect) {
                ++target_counts[rec.target_resolution];
                const bool automatic =
                    rec.status == IndirectStatus::AutoInferred ||
                    rec.status == IndirectStatus::AutoOverride;
                const bool override_source =
                    rec.abi_source == TargetAbiSource::Override;
                const bool target_source =
                    rec.abi_source == TargetAbiSource::GroupAbi ||
                    rec.abi_source == TargetAbiSource::ImportContract ||
                    (rec.abi_source == TargetAbiSource::None &&
                     rec.target_resolution != TargetResolution::NotAttempted);
                if (override_source) {
                    ++source_override;
                } else if (target_source) {
                    if (automatic) {
                        ++source_target_auto;
                    } else {
                        ++source_target_manual;
                    }
                } else {
                    if (automatic) {
                        ++source_infer_auto;
                    } else {
                        ++source_infer_manual;
                    }
                }
                if (rec.reason == Reason::IndirectTargetAbiUnavailable) {
                    ++target_abi_unavailable;
                }
                if (rec.reason == Reason::IndirectTargetArgsMismatch) {
                    ++target_args_mismatch;
                }
                if (result.target_worklist_failed &&
                    rec.target_resolution == TargetResolution::Unresolved) {
                    ++worklist_failed_sites;
                }
            }
        }
        std::cout << "indirect_target_import="
                  << target_counts[TargetResolution::Import] << "\n";
        std::cout << "indirect_target_group="
                  << target_counts[TargetResolution::GroupFunction] << "\n";
        std::cout << "indirect_target_code="
                  << target_counts[TargetResolution::CodeOutsideGroups] << "\n";
        std::cout << "indirect_target_multiple="
                  << target_counts[TargetResolution::MultipleCandidates] << "\n";
        std::cout << "indirect_target_unresolved="
                  << target_counts[TargetResolution::Unresolved] << "\n";
        std::cout << "indirect_target_not_attempted="
                  << target_counts[TargetResolution::NotAttempted] << "\n";
        std::cout << "indirect_source_target_auto=" << source_target_auto
                  << "\n";
        std::cout << "indirect_source_target_manual=" << source_target_manual
                  << "\n";
        std::cout << "indirect_source_infer_auto=" << source_infer_auto
                  << "\n";
        std::cout << "indirect_source_infer_manual=" << source_infer_manual
                  << "\n";
        std::cout << "indirect_source_override=" << source_override << "\n";
        std::cout << "indirect_target_abi_unavailable="
                  << target_abi_unavailable << "\n";
        std::cout << "indirect_target_args_mismatch=" << target_args_mismatch
                  << "\n";
        std::cout << "indirect_target_worklist_failed_functions="
                  << worklist_failed_functions << "\n";
        std::cout << "indirect_target_worklist_failed_sites="
                  << worklist_failed_sites << "\n";
    }
    for (int p = 0; p < 16; ++p) {
        char label[32];
        std::snprintf(label, sizeof(label), "part_%02d", p);
        std::cout << label << "_groups="
                  << part_groups[static_cast<std::size_t>(p)] << "\n";
        std::cout << label << "_decoded="
                  << part_decoded[static_cast<std::size_t>(p)] << "\n";
    }
    for (const auto& [reason, count] : primary_reason_counts) {
        std::cout << "whole_reason_" << reason << "=" << count << "\n";
    }
    for (const auto& [ea, group] : redundant_overrides) {
        std::cout << "redundant_override=" << hex_ea(ea)
                  << " group=" << group << "\n";
    }
    std::cout << "redundant_overrides=" << redundant_overrides.size() << "\n";
    return 0;
}
