// Simplified body-ABI skeleton generator driver (not a CTest, not part of the
// age-engine CLI).
//
// Usage: age_engine_body_skeleton_gen <PE> <functions.tsv> <outdir>
//                                     [manual-overrides.tsv]
//
// Input functions.tsv is the same tab-separated `.lst` proc list used by the
// older generator: EA <TAB> symbol <TAB> static_insns (no header).
//
// Flow per function: classify import thunk -> recover_function_extent ->
// build_hull -> scan_body_function (decode + simplified body ABI) ->
// complete_unused_registers from direct callers -> resolve_body_abi
// (manual group override wins). The output directory receives skeleton.cpp,
// manifest.tsv and unsupported.txt. All files are built in memory, checked,
// then replaced; output is deterministic (sorted by EA, binary LF, no
// timestamps or absolute paths).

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
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "abi/body_abi.h"
#include "age/contracts/types.h"
#include "analysis/thunk_classification.h"
#include "codegen/decode.h"
#include "codegen/function_extent.h"
#include "codegen/ir.h"
#include "loader/pe_image.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::analysis;
using namespace age::engine::codegen;
using namespace age::engine::loader;

constexpr ModuleId kModuleId = 1;

bool read_text_file(const std::string& path, std::string* out,
                    std::string* error);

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

std::string bool_known(bool known, bool value) {
    if (!known) return "NA";
    return value ? "true" : "false";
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

bool build_hull(const PeImage& image, guest_ea entry,
                const std::vector<CodeRange>& ranges,
                std::vector<u8>* out, std::string* error) {
    if (ranges.empty()) {
        *error = "no normal ranges";
        return false;
    }
    const guest_ea start = ranges.front().begin;
    const guest_ea end = ranges.back().end;
    if (start != entry) {
        *error = "first normal range does not begin at the function entry";
        return false;
    }
    if (end < start) {
        *error = "range end precedes entry";
        return false;
    }
    out->assign(static_cast<std::size_t>(end - start), 0);
    for (const CodeRange& range : ranges) {
        if (range.end <= range.begin || range.begin < start || range.end > end) {
            *error = "invalid normal range";
            return false;
        }
        for (u64 ea64 = range.begin; ea64 < range.end; ++ea64) {
            const guest_ea ea = static_cast<guest_ea>(ea64);
            if (ea < image.image_base) {
                *error = "range address below image base";
                return false;
            }
            const u64 rva64 = static_cast<u64>(ea) - image.image_base;
            if (rva64 >= static_cast<u64>(image.size_of_image) ||
                rva64 > 0xFFFFFFFFull) {
                *error = "range address outside image";
                return false;
            }
            const u32 rva = static_cast<u32>(rva64);
            const PeSection* section = image.section_of_rva(rva);
            if (section == nullptr || !section->executable()) {
                *error = "range address is not in an executable section";
                return false;
            }
            const u32 within = rva - section->va;
            const u32 visible = std::min(section->raw_size, section->vsize);
            if (within >= visible) {
                *error = "range address is not raw-backed";
                return false;
            }
            u32 file_offset = 0;
            if (!image.rva_to_file_offset(rva, &file_offset) ||
                file_offset >= image.bytes.size()) {
                *error = "cannot map range RVA to file bytes";
                return false;
            }
            (*out)[static_cast<std::size_t>(ea - start)] =
                image.bytes[file_offset];
        }
    }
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

bool build_group_ranges(const PeImage& image, guest_ea group_ea,
                        const GroupSidecar& sidecar,
                        std::vector<CodeRange>* ranges, std::vector<u8>* hull,
                        guest_ea* hull_base, std::string* error) {
    std::vector<SidecarRange> intervals;
    const auto base_it = sidecar.ranges.find(group_ea);
    if (base_it != sidecar.ranges.end()) {
        for (const SidecarRange& range : base_it->second) {
            if (range.end > range.begin) {
                intervals.push_back(range);
            }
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
            intervals.push_back(SidecarRange{ea, end});
        }
    }
    if (intervals.empty()) {
        *error = "sidecar has no ranges";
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
        *error = "sidecar ranges do not cover the group entry";
        return false;
    }
    // The entry range (beginning exactly at the group entry) must be first;
    // all other ranges remain after it, sorted by address.
    std::size_t entry_index = ordered.size();
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        if (ordered[i].begin == group_ea) {
            entry_index = i;
            break;
        }
    }
    if (entry_index == ordered.size()) {
        *error = "sidecar ranges do not begin at the group entry";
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
        if (!header_seen && field_begin != 0 &&
            fields.size() == 6 && fields[0] == "ea" &&
            fields[2] == "kind") {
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

struct Prepared {
    FunctionInput input;
    bool import_thunk = false;
    std::string import_reason;
    bool extent_attempted = false;
    bool extent_ok = false;
    bool extent_complete = false;
    bool hull_ok = false;
    bool scan_ok = false;
    std::string prep_reason;
    std::string prep_detail;
    std::string gap_detail;
    BodyFunctionScan scan;
};

std::string other_reg_names(u8 mask) {
    if (mask == 0) return "-";
    std::string names;
    const auto add = [&](Gpr32 reg, const char* name) {
        if ((mask & static_cast<u8>(1u << static_cast<u8>(reg))) == 0) return;
        if (!names.empty()) names += ";";
        names += name;
    };
    add(Gpr32::Ebx, "EBX");
    add(Gpr32::Esi, "ESI");
    add(Gpr32::Edi, "EDI");
    return names.empty() ? "-" : names;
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

std::string widths_text(const std::vector<u32>& widths) {
    if (widths.empty()) return "-";
    std::string text;
    for (std::size_t i = 0; i < widths.size(); ++i) {
        if (i != 0) text += ",";
        text += std::to_string(widths[i]);
    }
    return text;
}

std::string targets_text(const std::vector<guest_ea>& targets) {
    if (targets.empty()) return "-";
    std::string text;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (i != 0) text += ";";
        text += hex_ea(targets[i]);
    }
    return text;
}

u32 span_from_offsets(const std::vector<u32>& offsets) {
    u32 span = 0;
    for (const u32 offset : offsets) {
        const u32 end = offset + 4;
        if (end > span) span = end;
    }
    return span;
}

u32 span_from_params(const std::vector<BodyStackArg>& params) {
    u32 span = 0;
    for (const BodyStackArg& param : params) {
        const u32 width = param.width_bits == 0 ? 32u : param.width_bits;
        const u32 bytes = std::max<u32>(4u, (width + 7u) / 8u);
        const u32 end = param.stack_off + bytes;
        if (end > span) span = end;
    }
    return span;
}

std::string extra_regs_text(const BodyAbiResolution& resolution) {
    std::string names;
    const auto add = [&](bool present, const char* name) {
        if (!present) return;
        if (!names.empty()) names += ";";
        names += name;
    };
    add(resolution.eax, "EAX");
    add(resolution.ebx, "EBX");
    add(resolution.esi, "ESI");
    add(resolution.edi, "EDI");
    return names.empty() ? "-" : names;
}

std::string cleanup_name(CleanupOwner owner) {
    if (owner == CleanupOwner::Callee) return "Callee";
    if (owner == CleanupOwner::Caller) return "Caller";
    return "Unknown";
}

struct Result {
    guest_ea ea = 0;
    std::string symbol;
    std::string kind = "proc";
    std::string scope = "game";
    std::string parent = "-";
    std::string owner = "-";
    u64 static_insns = 0;
    std::string status;
    std::string manual_group = "none";

    std::string frame = "NA";
    bool extent_attempted = false;
    bool extent_ok = false;
    bool extent_complete = false;
    bool hull_ok = false;
    bool scan_ok = false;
    bool decoded_known = false;
    u32 decoded_insns = 0;

    bool reg_known = false;
    bool ecx = false;
    bool edx = false;
    std::string ecx_source = "NA";
    std::string edx_source = "NA";

    bool stack_known = false;
    std::vector<u32> stack_offsets;
    u32 stack_span_bytes = 0;

    bool cleanup_known = false;
    std::string cleanup = "NA";
    bool ret_known = false;
    u16 ret_imm = 0;
    bool ret_imm_unique = false;
    bool no_ret = false;
    bool return_known = false;
    bool return_unconfirmed = false;
    bool width_known = false;
    bool width_unconfirmed = false;
    bool type_known = false;
    bool type_unconfirmed = false;
    bool extra_known = false;
    std::string extra_regs = "NA";
    bool inherited_known = false;
    guest_ea inherited_from = 0;
    bool stack_widths_known = false;
    std::vector<u32> stack_widths;
    bool shape_known = false;
    bool esp_memory = false;
    bool indirect_tail = false;
    bool esp_tail = false;
    guest_ea esp_tail_target = 0;
    std::vector<guest_ea> direct_tail_targets;
    bool push_dummy_known = false;
    bool push_ecx_dummy_excluded = false;

    bool other_reg_known = false;
    std::string other_reg_params = "NA";
    bool flags_known = false;
    bool fp_stack_arg = false;
    bool wide_stack_arg = false;
    bool indexed_stack_arg = false;

    bool caller_known = false;
    u32 caller_count = 0;
    u32 caller_ecx_writes = 0;
    u32 caller_edx_writes = 0;
    bool conflict_known = false;
    bool ecx_conflict = false;
    bool edx_conflict = false;
    std::string unknown_reasons = "-";

    std::string unsupported_reason = "-";
    std::string unsupported_detail = "-";
};

std::string manifest_row(const Result& r) {
    std::string row;
    row += hex_ea(r.ea);
    row += '\t';
    row += escape_field(r.symbol);
    row += '\t';
    row += escape_field(r.kind);
    row += '\t';
    row += escape_field(r.scope);
    row += '\t';
    row += escape_field(r.parent);
    row += '\t';
    row += escape_field(r.owner);
    row += '\t';
    row += std::to_string(r.static_insns);
    row += '\t';
    row += r.status;
    row += '\t';
    row += escape_field(r.manual_group);
    row += '\t';
    row += r.frame;
    row += '\t';
    row += bool_known(r.extent_attempted, r.extent_ok);
    row += '\t';
    row += bool_known(r.extent_ok, r.extent_complete);
    row += '\t';
    row += bool_known(r.extent_ok, r.hull_ok);
    row += '\t';
    row += bool_known(r.extent_attempted, r.scan_ok);
    row += '\t';
    row += r.decoded_known ? std::to_string(r.decoded_insns) : std::string("NA");
    row += '\t';
    row += r.reg_known ? (r.ecx ? "yes" : "no") : std::string("NA");
    row += '\t';
    row += r.reg_known ? (r.edx ? "yes" : "no") : std::string("NA");
    row += '\t';
    row += escape_field(r.ecx_source);
    row += '\t';
    row += escape_field(r.edx_source);
    row += '\t';
    row += r.stack_known ? std::to_string(r.stack_offsets.size())
                        : std::string("NA");
    row += '\t';
    row += r.stack_known ? offsets_text(r.stack_offsets) : std::string("NA");
    row += '\t';
    row += r.stack_known ? std::to_string(r.stack_span_bytes)
                        : std::string("NA");
    row += '\t';
    row += r.cleanup_known ? r.cleanup : std::string("NA");
    row += '\t';
    row += r.ret_known ? std::to_string(r.ret_imm) : std::string("NA");
    row += '\t';
    row += r.ret_known ? std::string(r.ret_imm_unique ? "true" : "false")
                       : std::string("NA");
    row += '\t';
    row += r.ret_known ? std::string(r.no_ret ? "true" : "false")
                       : std::string("NA");
    row += '\t';
    row += r.return_known
               ? std::string(r.return_unconfirmed ? "true" : "false")
               : std::string("NA");
    row += '\t';
    row += r.width_known
               ? std::string(r.width_unconfirmed ? "true" : "false")
               : std::string("NA");
    row += '\t';
    row += bool_known(r.push_dummy_known, r.push_ecx_dummy_excluded);
    row += '\t';
    row += r.other_reg_known ? r.other_reg_params : std::string("NA");
    row += '\t';
    row += bool_known(r.flags_known, r.fp_stack_arg);
    row += '\t';
    row += bool_known(r.flags_known, r.wide_stack_arg);
    row += '\t';
    row += bool_known(r.flags_known, r.indexed_stack_arg);
    row += '\t';
    row += r.caller_known ? std::to_string(r.caller_count) : std::string("NA");
    row += '\t';
    row += r.caller_known ? std::to_string(r.caller_ecx_writes)
                          : std::string("NA");
    row += '\t';
    row += r.caller_known ? std::to_string(r.caller_edx_writes)
                          : std::string("NA");
    row += '\t';
    row += bool_known(r.conflict_known, r.ecx_conflict);
    row += '\t';
    row += bool_known(r.conflict_known, r.edx_conflict);
    row += '\t';
    row += escape_field(r.unknown_reasons);
    row += '\t';
    row += escape_field(r.unsupported_reason);
    row += '\t';
    row += escape_field(r.unsupported_detail);
    row += '\t';
    row += bool_known(r.type_known, r.type_unconfirmed);
    row += '\t';
    row += r.extra_known ? r.extra_regs : std::string("NA");
    row += '\t';
    row += r.stack_widths_known ? widths_text(r.stack_widths)
                                : std::string("NA");
    row += '\t';
    row += r.inherited_known
               ? (r.inherited_from != 0 ? hex_ea(r.inherited_from)
                                        : std::string("-"))
               : std::string("NA");
    row += '\t';
    row += bool_known(r.shape_known, r.esp_memory);
    row += '\t';
    row += bool_known(r.shape_known, r.indirect_tail);
    row += '\t';
    row += bool_known(r.shape_known, r.esp_tail);
    row += '\t';
    row += r.shape_known && r.esp_tail_target != 0
               ? hex_ea(r.esp_tail_target)
               : std::string("-");
    row += '\t';
    row += r.shape_known ? targets_text(r.direct_tail_targets)
                         : std::string("NA");
    row += '\n';
    return row;
}

std::string unsupported_detail(const Prepared& prep,
                               const BodyRegCompletion& completion,
                               const BodyAbiResolution& resolution) {
    if (prep.import_thunk) return prep.import_reason;
    if (!prep.extent_ok || !prep.hull_ok || !prep.scan_ok) {
        if (!prep.prep_detail.empty()) return prep.prep_detail;
        return prep.prep_reason;
    }
    if (resolution.unsupported_reason == "unsupported_control_flow" ||
        resolution.unsupported_reason == "extent_incomplete") {
        return prep.gap_detail.empty() ? "extent has gaps" : prep.gap_detail;
    }
    if (resolution.unsupported_reason == "other_reg_params") {
        return "other_reg=" + other_reg_names(prep.scan.abi.other_reg_mask);
    }
    if (resolution.unsupported_reason == "ret_imm_conflict") {
        return "ret_count=" + std::to_string(prep.scan.abi.ret_count);
    }
    if (resolution.unsupported_reason == "caller_conflict_ecx" ||
        resolution.unsupported_reason == "caller_conflict_edx") {
        return "callers=" + std::to_string(completion.total_callers) +
               " ecx_writes=" + std::to_string(completion.ecx_writing_callers) +
               " edx_writes=" + std::to_string(completion.edx_writing_callers);
    }
    if (resolution.unsupported_reason == "fp_stack_arg") {
        return "floating-point/vector stack argument";
    }
    if (resolution.unsupported_reason == "stack_arg_wide") {
        return "stack argument wider than 32 bits";
    }
    if (resolution.unsupported_reason == "indexed_stack_arg") {
        return "indexed positive EBP operand";
    }
    if (resolution.unsupported_reason == "frameless" ||
        resolution.unsupported_reason == "eh_partial" ||
        resolution.unsupported_reason == "unknown_frame") {
        return std::string("frame=") + body_frame_name(prep.scan.abi.frame);
    }
    return resolution.unsupported_reason;
}

Result make_result(const Prepared& prep, const BodyRegCompletion& completion,
                   const BodyAbiResolution& resolution) {
    Result r;
    r.ea = prep.input.ea;
    r.symbol = prep.input.symbol;
    r.kind = prep.input.kind;
    r.scope = prep.input.kind == "proc" ? "game" : "library";
    r.parent = prep.input.parent;
    r.owner = prep.input.owner;
    r.static_insns = prep.input.static_insns;
    r.extent_attempted = prep.extent_attempted;
    r.extent_ok = prep.extent_ok;
    r.extent_complete = prep.extent_complete;
    r.hull_ok = prep.hull_ok;
    r.scan_ok = prep.scan_ok;
    r.decoded_known = prep.scan_ok;
    r.decoded_insns = prep.scan.abi.decoded_insns;
    r.frame = prep.scan_ok ? body_frame_name(prep.scan.abi.frame) : "NA";
    r.caller_known = prep.scan_ok;
    r.caller_count = completion.total_callers;
    r.caller_ecx_writes = completion.ecx_writing_callers;
    r.caller_edx_writes = completion.edx_writing_callers;
    r.conflict_known = prep.scan_ok;
    r.ecx_conflict = completion.ecx_conflict;
    r.edx_conflict = completion.edx_conflict;
    r.flags_known = prep.scan_ok;
    r.fp_stack_arg = prep.scan.abi.fp_stack_arg;
    r.wide_stack_arg = prep.scan.abi.wide_stack_arg;
    r.indexed_stack_arg = prep.scan.abi.indexed_stack_arg;
    r.other_reg_known = prep.scan_ok;
    r.other_reg_params = prep.scan_ok
                             ? other_reg_names(prep.scan.abi.other_reg_mask)
                             : std::string("NA");
    r.push_dummy_known = prep.scan_ok;
    r.push_ecx_dummy_excluded = prep.scan.abi.ecx_push_dummy_excluded;
    r.shape_known = prep.scan_ok;
    if (prep.scan_ok) {
        const BodyAbiFacts& shape = prep.scan.abi;
        r.esp_memory = shape.has_esp_memory_access;
        r.indirect_tail = shape.has_indirect_jump;
        r.esp_tail = shape.esp_tail_pattern;
        r.esp_tail_target = shape.esp_tail_target;
        r.direct_tail_targets = shape.direct_jump_targets;
        r.extra_known = true;
        r.extra_regs = other_reg_names(shape.other_reg_mask);
    }

    if (resolution.generated) {
        r.status = resolution.manual ? "manual_group" : "auto_body";
        r.manual_group = resolution.manual ? resolution.manual_group : "none";
        r.reg_known = true;
        r.ecx = resolution.ecx;
        r.edx = resolution.edx;
        r.ecx_source = body_reg_source_name(resolution.ecx_source);
        r.edx_source = body_reg_source_name(resolution.edx_source);
        r.extra_known = true;
        r.extra_regs = extra_regs_text(resolution);
        r.stack_known = true;
        r.stack_offsets = resolution.stack_offsets;
        r.stack_widths_known = true;
        for (const BodyStackArg& arg : resolution.stack_params) {
            r.stack_widths.push_back(arg.width_bits == 0 ? 32u
                                                         : arg.width_bits);
        }
        r.stack_span_bytes = span_from_params(resolution.stack_params);
        if (resolution.stack_params.empty()) {
            r.stack_span_bytes = span_from_offsets(r.stack_offsets);
        }
        r.cleanup_known = true;
        r.cleanup = cleanup_name(resolution.cleanup);
        r.ret_known = true;
        r.ret_imm = resolution.ret_imm_bytes;
        r.ret_imm_unique = resolution.ret_imm_unique;
        r.no_ret = resolution.no_ret;
        r.return_known = true;
        r.return_unconfirmed = resolution.return_unconfirmed;
        r.width_known = true;
        r.width_unconfirmed = resolution.width_unconfirmed;
        r.type_known = true;
        r.type_unconfirmed = resolution.type_unconfirmed;
        r.inherited_known = true;
        r.inherited_from = resolution.inherited ? resolution.inherited_from : 0;
        r.unknown_reasons = resolution.unknown_reasons.empty()
                                ? std::string("-")
                                : resolution.unknown_reasons;
        r.unsupported_reason = "-";
        r.unsupported_detail = "-";
        return r;
    }

    r.status = "unsupported";
    r.manual_group = "none";
    r.unsupported_reason = prep.import_thunk
                               ? "import_thunk"
                               : (!prep.scan_ok ? prep.prep_reason
                                                : resolution.unsupported_reason);
    if (r.unsupported_reason.empty()) {
        r.unsupported_reason = "unsupported";
    }
    r.unsupported_detail =
        unsupported_detail(prep, completion, resolution);
    if (prep.scan_ok) {
        const BodyAbiFacts& body = prep.scan.abi;
        r.reg_known = true;
        r.ecx = body.ecx_param;
        r.edx = body.edx_param;
        r.ecx_source = body.ecx_param ? "body" : "none";
        r.edx_source = body.edx_param ? "body" : "none";
        r.stack_known = true;
        for (const BodyStackArg& arg : body.stack_args) {
            r.stack_offsets.push_back(arg.stack_off);
            r.stack_widths.push_back(arg.width_bits == 0 ? 32u
                                                         : arg.width_bits);
        }
        r.stack_widths_known = true;
        r.stack_span_bytes = body.stack_span_bytes;
        r.cleanup_known = true;
        r.cleanup = body.cleanup_callee ? "Callee" : "Caller";
        r.ret_known = true;
        r.ret_imm = body.ret_imm_bytes;
        r.ret_imm_unique = body.ret_imm_unique;
        r.no_ret = body.no_ret;
        r.return_known = true;
        r.return_unconfirmed = true;
        r.width_known = true;
        r.width_unconfirmed = body.width_unconfirmed;
        r.type_known = true;
        r.type_unconfirmed = body_type_unconfirmed(body);
        r.inherited_known = true;
        r.inherited_from = 0;
    }
    return r;
}

std::string unsupported_row(const Result& r) {
    std::string row;
    row += hex_ea(r.ea);
    row += '\t';
    row += escape_field(r.symbol);
    row += '\t';
    row += r.unsupported_reason;
    row += '\t';
    row += escape_field(r.unsupported_detail);
    row += '\n';
    return row;
}

void print_usage() {
    std::cerr << "Usage: age_engine_body_skeleton_gen <PE> <functions.tsv> "
                 "<outdir> [manual-overrides.tsv] [group-ranges.tsv]\n"
              << "  functions.tsv: 3-column procs TSV "
                 "(EA<TAB>symbol<TAB>static_insns) or 6-column group table "
                 "(EA<TAB>name<TAB>kind<TAB>static_insns<TAB>parent<TAB>owner).\n"
              << "  Use '-' for an omitted manual override. group-ranges.tsv "
                 "supplies RANGE/INSN records for collapsed/label groups.\n"
              << "  Writes skeleton.cpp, manifest.tsv, unsupported.txt into "
                 "outdir.\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 6) {
        print_usage();
        return 2;
    }
    const std::string exe_path = argv[1];
    const std::string tsv_path = argv[2];
    const std::string out_dir_text = argv[3];
    std::string override_path = argc >= 5 ? argv[4] : std::string();
    if (override_path == "-") override_path.clear();
    const std::string sidecar_path = argc == 6 ? argv[5] : std::string();
    if (out_dir_text.empty()) {
        std::cerr << "output directory is required\n";
        return 2;
    }

    std::string error;
    std::string tsv_text;
    if (!read_text_file(tsv_path, &tsv_text, &error)) {
        std::cerr << "[body-skeleton-gen] " << error << "\n";
        return 2;
    }
    std::vector<FunctionInput> inputs;
    if (!parse_functions_tsv(tsv_text, &inputs, &error)) {
        std::cerr << "[body-skeleton-gen] " << error << "\n";
        return 2;
    }

    ManualAbiOverride overrides;
    bool have_overrides = false;
    if (!override_path.empty()) {
        if (!load_manual_overrides_file(override_path, &overrides, &error)) {
            std::cerr << "[body-skeleton-gen] " << error << "\n";
            return 2;
        }
        have_overrides = true;
    }

    GroupSidecar sidecar;
    bool have_sidecar = false;
    if (!sidecar_path.empty()) {
        if (!load_group_sidecar(sidecar_path, &sidecar, &error)) {
            std::cerr << "[body-skeleton-gen] " << error << "\n";
            return 2;
        }
        have_sidecar = true;
    }

    PeImage image;
    std::string load_error;
    if (!load_pe_file(exe_path, image, &load_error)) {
        std::cerr << "[body-skeleton-gen] PE load failed: " << load_error << "\n";
        return 1;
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
    const auto has_sidecar_entry = [&](guest_ea ea) {
        return have_sidecar &&
               (sidecar.ranges.count(ea) != 0 ||
                sidecar.insns.count(ea) != 0);
    };

    std::vector<Prepared> prepared;
    prepared.reserve(inputs.size());
    for (const FunctionInput& input : inputs) {
        Prepared p;
        p.input = input;
        if (input.kind == "proc") {
            const ThunkClassification thunk =
                classify_import_thunk(image, input.ea);
            if (thunk.kind != ThunkKind::None) {
                p.import_thunk = true;
                const ImportThunkFact& fact = thunk.import;
                p.import_reason = "import thunk " + fact.dll_name + "!" +
                                  (fact.key.by_ordinal
                                       ? ("#" + std::to_string(fact.key.ordinal))
                                       : fact.key.name);
                prepared.push_back(std::move(p));
                continue;
            }
        }
        if (input.kind != "proc" && has_sidecar_entry(input.ea)) {
            p.extent_attempted = true;
            std::vector<CodeRange> group_ranges;
            std::vector<u8> hull;
            guest_ea hull_base = 0;
            std::string range_error;
            if (!build_group_ranges(image, input.ea, sidecar, &group_ranges,
                                    &hull, &hull_base, &range_error)) {
                p.prep_reason = "group_ranges_fail";
                p.prep_detail = range_error;
                prepared.push_back(std::move(p));
                continue;
            }
            p.extent_ok = true;
            p.extent_complete = true;
            p.hull_ok = true;
            BodyInput body_input;
            body_input.entry_ea = input.ea;
            body_input.hull_base_ea = hull_base;
            body_input.hull = std::span<const u8>(hull.data(), hull.size());
            body_input.ranges = std::span<const CodeRange>(
                group_ranges.data(), group_ranges.size());
            std::string scan_error;
            if (!scan_body_function(body_input, &p.scan, &scan_error)) {
                p.prep_reason = "scan_fail";
                p.prep_detail = scan_error.empty()
                                    ? "scan_body_function failed"
                                    : scan_error;
                prepared.push_back(std::move(p));
                continue;
            }
            p.scan_ok = true;
            prepared.push_back(std::move(p));
            continue;
        }

        const std::vector<guest_ea>& other_source =
            input.kind == "proc" ? proc_entries : all_entries;
        std::vector<guest_ea> others;
        others.reserve(other_source.size() - 1);
        for (const guest_ea other : other_source) {
            if (other != input.ea) others.push_back(other);
        }
        p.extent_attempted = true;
        FunctionExtentInputs extent_inputs;
        extent_inputs.other_function_entries =
            std::span<const guest_ea>(others.data(), others.size());
        std::vector<FunctionExtentWindow> no_windows;
        extent_inputs.non_normal_windows = std::span<const FunctionExtentWindow>(
            no_windows.data(), no_windows.size());
        FunctionExtent extent;
        std::string extent_error;
        if (!recover_function_extent(image, kModuleId, input.ea, extent_inputs,
                                     &extent, &extent_error)) {
            p.prep_reason = "extent_fail";
            p.prep_detail = extent_error.empty()
                                ? "recover_function_extent failed"
                                : extent_error;
            prepared.push_back(std::move(p));
            continue;
        }
        p.extent_ok = true;
        p.extent_complete = extent.complete;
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
        std::vector<u8> hull;
        std::string hull_error;
        if (!build_hull(image, input.ea, extent.normal_ranges, &hull,
                        &hull_error)) {
            p.prep_reason = "hull_fail";
            p.prep_detail = hull_error.empty() ? "build_hull failed" : hull_error;
            prepared.push_back(std::move(p));
            continue;
        }
        p.hull_ok = true;
        BodyInput body_input;
        body_input.entry_ea = input.ea;
        body_input.hull = std::span<const u8>(hull.data(), hull.size());
        body_input.ranges = std::span<const CodeRange>(
            extent.normal_ranges.data(), extent.normal_ranges.size());
        std::string scan_error;
        if (!scan_body_function(body_input, &p.scan, &scan_error)) {
            p.prep_reason = "scan_fail";
            p.prep_detail =
                scan_error.empty() ? "scan_body_function failed" : scan_error;
            prepared.push_back(std::move(p));
            continue;
        }
        p.scan_ok = true;
        prepared.push_back(std::move(p));
    }

    // Build target -> direct call site evidence (only calls to input EAs).
    std::map<guest_ea, std::vector<BodyCallSiteFact>> incoming;
    for (const Prepared& p : prepared) {
        if (!p.scan_ok) continue;
        for (const BodyCallSiteFact& call : p.scan.direct_calls) {
            if (entry_set.count(call.target_ea) == 0) continue;
            // Preserve the existing 3,813 game results: game targets use game
            // callers only. Library targets may see all callers.
            if (kind_by_ea[call.target_ea] == "proc" &&
                p.input.kind != "proc") {
                continue;
            }
            incoming[call.target_ea].push_back(call);
        }
    }

    std::string skeleton =
        "// Generated by age_engine_body_skeleton_gen. Do not edit.\n"
        "// Simplified body ABI placeholders only; return types are "
        "unconfirmed; no function logic.\n"
        "#include <cstdint>\n\n"
        "namespace age::generated {\n\n";

    std::map<std::string, std::size_t> override_member_counts;
    for (const auto& [ea, group] : overrides.members) {
        (void)ea;
        ++override_member_counts[group];
    }
    std::map<guest_ea, std::size_t> index_by_ea;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        index_by_ea[prepared[i].input.ea] = i;
    }

    struct Entry {
        BodyRegCompletion completion;
        BodyAbiResolution resolution;
        BodyAbiResolution own_resolution;
        const BodyAbiFacts* caller_facts = nullptr;
        guest_ea inherit_target = 0;
        bool pending = false;
        bool entry_stack_tail = false;
        std::string deny_reason;
    };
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
            continue;
        }
        if (entry.deny_reason.empty() && p.scan_ok) {
            const std::vector<guest_ea>& tail_entries =
                p.input.kind == "proc" ? proc_entries : all_entries;
            const BodyTailTarget tail =
                choose_tail_target(p.scan.abi, tail_entries, p.input.ea);
            if (tail.inherit) {
                entry.inherit_target = tail.target_ea;
                entry.entry_stack_tail = tail.entry_stack;
                if (tail.entry_stack) {
                    entry.own_resolution = resolve_body_abi(
                        body, entry.completion, nullptr, p.extent_ok,
                        p.extent_complete);
                    entry.caller_facts = &p.scan.abi;
                }
                entry.pending = true;
                continue;
            }
        }
        entry.resolution = resolve_body_abi(
            body, entry.completion, nullptr, p.extent_ok,
            p.extent_complete);
    }

    // Resolve tail inheritance dependencies to a fixed point. Targets may be
    // auto or manual; cycles stay pending and are reported as unresolved.
    bool tail_changed = true;
    std::size_t tail_iterations = 0;
    while (tail_changed && tail_iterations++ < prepared.size() + 2) {
        tail_changed = false;
        for (Entry& entry : entries) {
            if (!entry.pending) continue;
            const auto target = index_by_ea.find(entry.inherit_target);
            if (target == index_by_ea.end()) continue;
            const Entry& target_entry = entries[target->second];
            if (target_entry.pending || !target_entry.resolution.generated) {
                continue;
            }
            if (entry.entry_stack_tail) {
                BodyAbiResolution merged = complete_tail_stack_abi(
                    entry.own_resolution, target_entry.resolution,
                    entry.inherit_target, entry.caller_facts);
                if (!merged.generated && entry.own_resolution.generated) {
                    merged = entry.own_resolution;
                }
                entry.resolution = merged;
            } else {
                entry.resolution = inherit_tail_abi(
                    target_entry.resolution, entry.inherit_target);
            }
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

    std::vector<Result> results;
    results.reserve(prepared.size());
    std::size_t generated_definitions = 0;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const Prepared& p = prepared[i];
        const Entry& entry = entries[i];
        const BodyAbiFacts empty_facts;
        const BodyAbiFacts& body = p.scan_ok ? p.scan.abi : empty_facts;
        const BodyAbiResolution& resolution = entry.resolution;
        const bool deny =
            !entry.deny_reason.empty() && resolution.generated &&
            !resolution.manual;
        if (resolution.generated && !deny) {
            skeleton += render_body_skeleton_definition(
                p.input.ea, p.input.symbol, resolution, body);
            ++generated_definitions;
        }
        Result result = make_result(p, entry.completion, resolution);
        if (resolution.manual && result.status == "manual_group") {
            const auto members =
                override_member_counts.find(resolution.manual_group);
            if (members == override_member_counts.end() || members->second == 1) {
                result.status = "manual_func";
            }
        }
        if (deny) {
            result.status = "unsupported";
            result.manual_group = "none";
            result.unknown_reasons = "-";
            result.unsupported_reason = entry.deny_reason;
            result.unsupported_detail =
                "manual DENY (known other-register live-in)";
            if (p.scan_ok) {
                result.ecx = p.scan.abi.ecx_param;
                result.edx = p.scan.abi.edx_param;
                result.ecx_source = p.scan.abi.ecx_param ? "body" : "none";
                result.edx_source = p.scan.abi.edx_param ? "body" : "none";
            }
        }
        results.push_back(std::move(result));
    }
    skeleton += "}  // namespace age::generated\n";

    std::size_t generated_status = 0;
    std::size_t unsupported_count = 0;
    std::map<std::string, std::size_t> status_counts;
    std::map<std::string, std::size_t> reason_counts;
    std::map<std::string, std::size_t> source_counts;
    std::size_t ecx_params = 0;
    std::size_t edx_params = 0;
    std::size_t stack_functions = 0;
    std::size_t stack_slots = 0;
    std::size_t push_dummy_excluded = 0;
    std::size_t manual_members = 0;
    std::map<std::string, std::size_t> manual_group_counts;
    for (std::size_t i = 0; i < results.size(); ++i) {
        const Result& r = results[i];
        ++status_counts[r.status];
        if (r.status != "unsupported") {
            ++generated_status;
            if (r.ecx) ++ecx_params;
            if (r.edx) ++edx_params;
            if (!r.stack_offsets.empty()) ++stack_functions;
            stack_slots += r.stack_offsets.size();
            ++source_counts[r.ecx_source];
            ++source_counts[r.edx_source];
            if (r.manual_group != "none") {
                ++manual_members;
                ++manual_group_counts[r.manual_group];
            }
        } else {
            ++unsupported_count;
            ++reason_counts[r.unsupported_reason];
        }
        if (prepared[i].scan_ok &&
            prepared[i].scan.abi.ecx_push_dummy_excluded) {
            ++push_dummy_excluded;
        }
    }

    // Self-checks before any final file is touched.
    if (results.size() != inputs.size()) {
        std::cerr << "[body-skeleton-gen] manifest row count mismatch\n";
        return 1;
    }
    if (generated_status != generated_definitions) {
        std::cerr << "[body-skeleton-gen] status/definition count mismatch: "
                  << generated_status << " vs " << generated_definitions
                  << "\n";
        return 1;
    }
    std::size_t parsed_definitions = 0;
    {
        std::size_t begin = 0;
        while (begin < skeleton.size()) {
            std::size_t end = skeleton.find('\n', begin);
            if (end == std::string::npos) end = skeleton.size();
            const std::string_view line =
                std::string_view(skeleton).substr(begin, end - begin);
            if (line.rfind("std::uint32_t guest_fn_", 0) == 0) {
                ++parsed_definitions;
            }
            begin = end + 1;
        }
    }
    if (parsed_definitions != generated_definitions) {
        std::cerr << "[body-skeleton-gen] skeleton definition count mismatch: "
                  << parsed_definitions << " vs " << generated_definitions
                  << "\n";
        return 1;
    }
    if (generated_status + unsupported_count != inputs.size()) {
        std::cerr << "[body-skeleton-gen] generated + unsupported != input\n";
        return 1;
    }

    std::string manifest =
        "ea\tsymbol\tkind\tscope\tparent\towner\tstatic_insns\tstatus\t"
        "manual_group\tframe\textent_ok\t"
        "extent_complete\thull_ok\tscan_ok\tdecoded_insns\tecx\tedx\t"
        "ecx_source\tedx_source\tstack_param_count\tstack_offsets\t"
        "stack_span_bytes\tcleanup\tret_imm\tret_imm_unique\tno_ret\t"
        "return_unconfirmed\twidth_unconfirmed\tpush_ecx_dummy_excluded\t"
        "other_reg_params\tfp_stack_arg\twide_stack_arg\tindexed_stack_arg\t"
        "caller_count\t"
        "caller_ecx_writes\tcaller_edx_writes\tecx_conflict\tedx_conflict\t"
        "unknown_reasons\tunsupported_reason\tunsupported_detail\t"
        "type_unconfirmed\textra_regs\tstack_widths\tinherited_from\t"
        "esp_memory\tindirect_tail\tesp_tail\tesp_tail_target\t"
        "direct_tail_targets\n";
    for (const Result& r : results) {
        manifest += manifest_row(r);
    }
    std::string unsupported;
    for (const Result& r : results) {
        if (r.status == "unsupported") {
            unsupported += unsupported_row(r);
        }
    }
    if (unsupported_count !=
        static_cast<std::size_t>(
            std::count(unsupported.begin(), unsupported.end(), '\n'))) {
        std::cerr << "[body-skeleton-gen] unsupported line count mismatch\n";
        return 1;
    }

    std::error_code ec;
    std::filesystem::create_directories(out_dir_text, ec);
    if (ec) {
        std::cerr << "[body-skeleton-gen] cannot create output directory: "
                  << ec.message() << "\n";
        return 1;
    }
    const std::filesystem::path out_dir(out_dir_text);
    const std::filesystem::path skeleton_path = out_dir / "skeleton.cpp";
    const std::filesystem::path manifest_path = out_dir / "manifest.tsv";
    const std::filesystem::path unsupported_path = out_dir / "unsupported.txt";
    const std::filesystem::path skeleton_tmp = out_dir / "skeleton.cpp.tmp";
    const std::filesystem::path manifest_tmp = out_dir / "manifest.tsv.tmp";
    const std::filesystem::path unsupported_tmp =
        out_dir / "unsupported.txt.tmp";
    bool temp_ok = true;
    temp_ok = write_temp_file(skeleton_tmp, skeleton, &error) && temp_ok;
    temp_ok = write_temp_file(manifest_tmp, manifest, &error) && temp_ok;
    temp_ok = write_temp_file(unsupported_tmp, unsupported, &error) && temp_ok;
    if (!temp_ok) {
        std::cerr << "[body-skeleton-gen] " << error << "\n";
        std::filesystem::remove(skeleton_tmp, ec);
        std::filesystem::remove(manifest_tmp, ec);
        std::filesystem::remove(unsupported_tmp, ec);
        return 1;
    }
    const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>
        renames = {{skeleton_tmp, skeleton_path},
                   {manifest_tmp, manifest_path},
                   {unsupported_tmp, unsupported_path}};
    for (const auto& [temp, final] : renames) {
        std::filesystem::remove(final, ec);
        ec.clear();
        std::filesystem::rename(temp, final, ec);
        if (ec) {
            std::cerr << "[body-skeleton-gen] cannot replace output "
                      << final.string() << ": " << ec.message() << "\n";
            for (const auto& [remaining_temp, unused_final] : renames) {
                (void)unused_final;
                std::error_code cleanup_ec;
                std::filesystem::remove(remaining_temp, cleanup_ec);
            }
            return 1;
        }
    }

    std::cout << "input_rows=" << inputs.size() << "\n";
    for (const auto& [status, count] : status_counts) {
        std::cout << "status_" << status << "=" << count << "\n";
    }
    std::cout << "manifest_data_rows=" << results.size() << "\n";
    std::cout << "skeleton_definitions=" << generated_definitions << "\n";
    std::cout << "unsupported_lines=" << unsupported_count << "\n";
    for (const auto& [group, count] : manual_group_counts) {
        std::cout << "manual_group_" << group << "=" << count << "\n";
    }
    std::cout << "manual_members=" << manual_members << "\n";
    std::cout << "ecx_params=" << ecx_params << "\n";
    std::cout << "edx_params=" << edx_params << "\n";
    std::cout << "stack_param_functions=" << stack_functions << "\n";
    std::cout << "stack_param_slots=" << stack_slots << "\n";
    for (const auto& [source, count] : source_counts) {
        std::cout << "reg_source_" << source << "=" << count << "\n";
    }
    for (const auto& [reason, count] : reason_counts) {
        std::cout << "unsupported_reason_" << reason << "=" << count << "\n";
    }
    std::cout << "push_ecx_dummy_excluded=" << push_dummy_excluded << "\n";
    return 0;
}
