// Function skeleton generator driver (not a CTest, not part of the age-engine
// CLI).
//
// Input:  <PE> <functions.tsv> <outdir>
//   functions.tsv is a tab-separated list of 3,813-style `.lst` proc entries:
//   EA <TAB> symbol <TAB> static_insns (no header; the row count is derived
//   from the input, never hard-coded).
//
// Flow per function (one function at a time; the full FunctionAnalysis is not
// retained):
//   classify_import_thunk -> recover_function_extent (other_function_entries =
//   every other input EA) -> build_hull -> analyze_function (normal_ranges from
//   the extent, even when extent.complete is false) -> abi_facts_from_analysis
//   -> infer_generic_abi_from_facts(AutoFromFacts, NotAParameter,
//   allow_tail_jump=false).
//
// Outputs in <outdir> (created if missing):
//   skeleton.cpp     only ABI-success functions (placeholder bodies);
//   manifest.tsv     one header line + one data line per input function;
//   unsupported.txt  one line per non-skeleton function (no header).
//
// Determinism: sorted by numeric EA, binary-mode LF writes, no timestamps,
// no absolute paths, no pointer/iteration-order dependence. All output is
// built in memory and self-checked before any final file is replaced; failure
// exits non-zero and does not leave a partially written temp file.
//
// build_hull below is a copy of the boundary checks in
// tests/abi_only_prototype.cpp:build_hull (that file has an anonymous
// namespace and a main, so it cannot be linked/reused). Every check is kept:
// non-empty ranges, entry at the first range, ordered bounds, executable and
// raw-backed sections, file-offset mapping. No prototype fallback decoding or
// direct-target discovery is copied.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "analysis/thunk_classification.h"
#include "analysis/abi_facts.h"
#include "analysis/analysis_projection.h"
#include "analysis/function_extent.h"
#include "analysis/validator.h"
#include "loader/pe_image.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::analysis;
using namespace age::engine::codegen;
using namespace age::engine::loader;

constexpr ModuleId kModuleId = 1;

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

struct FunctionInput {
    guest_ea ea = 0;
    std::string symbol;
    u64 static_insns = 0;
};

// Manifest-only result. The full FunctionAnalysis and AbiFacts are released at
// the end of each function's processing; only the fields needed by the
// manifest/skeleton survive.
struct Result {
    guest_ea ea = 0;
    std::string symbol;
    u64 static_insns = 0;
    std::string status;

    bool extent_attempted = false;
    bool extent_ok = false;
    bool extent_complete = false;
    bool hull_ok = false;
    bool analysis_ok = false;

    std::string analysis_code = "NA";
    std::string analysis_form = "NA";
    std::string analysis_mnemonic = "NA";

    bool abi_ok = false;
    std::string abi_code = "NA";
    std::string abi_form = "NA";
    std::string abi_reason;

    bool facts_present = false;
    bool stack_slot_analysis_unknown = false;
    u32 wbr_reads = 0;
    u32 frame_local_aliases = 0;
    u32 stack_arg_lea_eas = 0;
    u32 read_span_bytes = 0;
    u32 fact_stack_arg_read_slots = 0;
    bool ret_imm_unique = false;
    u16 ret_imm_bytes = 0;
    bool ret_imm_gt_read_span = false;

    bool params_count_known = false;
    u32 params_count = 0;
    bool cleanup_known = false;
    std::string cleanup_owner = "NA";

    std::string reason;
};

const char* cleanup_owner_name(CleanupOwner owner) {
    switch (owner) {
        case CleanupOwner::Caller: return "Caller";
        case CleanupOwner::Callee: return "Callee";
        case CleanupOwner::Unknown: break;
    }
    return "Unknown";
}

std::string context_name(const Diagnostic& diagnostic) {
    std::string out = diagnostic.code;
    if (diagnostic.form.has_value()) {
        out += "[" + *diagnostic.form + "]";
    }
    return out;
}

bool parse_ea(const std::string& text, guest_ea* out) {
    if (text.empty()) {
        return false;
    }
    const bool hex = text.size() > 2 && text[0] == '0' &&
                     (text[1] == 'x' || text[1] == 'X');
    const int base = hex ? 16 : 10;
    const std::string digits = hex ? text.substr(2) : text;
    if (digits.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long value =
        std::strtoull(digits.c_str(), &end, base);
    if (end == nullptr || *end != '\0' || value == 0 ||
        value > 0xFFFFFFFFull) {
        return false;
    }
    *out = static_cast<guest_ea>(value);
    return true;
}

bool parse_u64(const std::string& text, u64* out) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        return false;
    }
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

bool parse_functions_tsv(const std::string& text, std::vector<FunctionInput>* out,
                         std::string* error) {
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
    while (begin <= view.size()) {
        std::size_t end = view.find('\n', begin);
        const bool last = end == std::string_view::npos;
        if (last) {
            end = view.size();
        }
        ++line_number;
        std::string_view line = view.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            // Only a trailing newline may produce an empty final piece.
            if (last && begin == view.size()) {
                break;
            }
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
        if (fields.size() != 3) {
            *error = "input line " + std::to_string(line_number) +
                     " has " + std::to_string(fields.size()) +
                     " tab-separated fields (expected 3)";
            return false;
        }
        FunctionInput input;
        if (!parse_ea(std::string(fields[0]), &input.ea)) {
            *error = "input line " + std::to_string(line_number) +
                     " has an invalid/non-zero EA: " + std::string(fields[0]);
            return false;
        }
        input.symbol = std::string(fields[1]);
        if (input.symbol.empty()) {
            *error = "input line " + std::to_string(line_number) +
                     " has an empty symbol";
            return false;
        }
        if (!parse_u64(std::string(fields[2]), &input.static_insns)) {
            *error = "input line " + std::to_string(line_number) +
                     " has an invalid static_insns: " +
                     std::string(fields[2]);
            return false;
        }
        for (const FunctionInput& existing : rows) {
            if (existing.ea == input.ea) {
                *error = "duplicate input EA " + hex_ea(input.ea) +
                         " at line " + std::to_string(line_number);
                return false;
            }
        }
        rows.push_back(std::move(input));
        if (last) {
            break;
        }
        begin = end + 1;
    }
    if (rows.empty()) {
        *error = "input TSV has no data rows";
        return false;
    }
    *out = std::move(rows);
    return true;
}

struct SkeletonCounts {
    std::size_t wbr_reads = 0;
    std::size_t frame_local_aliases = 0;
    std::size_t stack_arg_lea_eas = 0;
    u32 read_span_bytes = 0;
    bool stack_slot_analysis_unknown = false;
    u16 ret_imm_bytes = 0;
    bool ret_imm_gt_read_span = false;
};

// Render one ABI-success definition. Returns false (and sets *error) when the
// ABI contains a shape this round does not model; callers must record it as
// unsupported instead of silently defaulting a type/name.
bool render_skeleton_definition(const Result& result, const GuestAbi& abi,
                                const SkeletonCounts& counts, std::string* out,
                                std::string* error) {
    if (abi.params_count != abi.params.size()) {
        *error = "GuestAbi.params_count does not equal params.size()";
        return false;
    }
    std::string ret_type;
    switch (abi.ret.kind) {
        case RetKind::I32:
            if (abi.ret.value_cls != AbiClass::I32 ||
                abi.ret.width_bits != 32) {
                *error = "I32 return has a non-I32/32-bit value class/width";
                return false;
            }
            ret_type = "std::uint32_t";
            break;
        case RetKind::Void:
            ret_type = "void";
            break;
        default:
            *error = "unsupported RetKind (only I32/Void are modeled)";
            return false;
    }

    std::vector<std::string> names;
    std::string mappings;
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& param = abi.params[i];
        if (param.cls != AbiClass::I32 || param.size != 4) {
            *error = "unsupported parameter AbiClass/size (only 4-byte I32 is "
                     "modeled)";
            return false;
        }
        std::string name;
        std::string mapping;
        if (param.loc.kind == Location::Kind::Reg) {
            if (param.loc.reg != abi::Reg::ECX || !param.is_this) {
                *error = "unsupported register parameter (only ECX this_arg is "
                         "modeled)";
                return false;
            }
            name = "this_arg";
            mapping = "this_arg=ECX";
        } else if (param.loc.kind == Location::Kind::Stack) {
            if (param.loc.stack_off % 4 != 0) {
                *error = "stack parameter offset is not 4-byte aligned";
                return false;
            }
            const unsigned slot = param.loc.stack_off / 4;
            name = "arg" + std::to_string(slot);
            mapping = name + "=[ebp+" +
                      std::to_string(8u + param.loc.stack_off) + "]";
        } else {
            *error = "unsupported parameter location kind (only ECX this and "
                     "stack slots are modeled)";
            return false;
        }
        for (const std::string& existing : names) {
            if (existing == name) {
                *error = "duplicate parameter name " + name;
                return false;
            }
        }
        if (!mappings.empty()) {
            mappings += "; ";
        }
        mappings += mapping;
        names.push_back(std::move(name));
    }

    std::string& text = *out;
    text += "// " + hex_ea(result.ea) + " " + result.symbol + "\n";
    text += "// Body-inferred ABI (not call-site confirmed); placeholder only, "
            "no logic.\n";
    text += "// cleanup=" + result.cleanup_owner +
            " ret_imm=" + std::to_string(counts.ret_imm_bytes) +
            " stack_slot_analysis_unknown=" +
            (counts.stack_slot_analysis_unknown ? "true" : "false") +
            " wbr_reads=" + std::to_string(counts.wbr_reads) +
            " frame_local_aliases=" +
            std::to_string(counts.frame_local_aliases) +
            " stack_arg_lea_eas=" +
            std::to_string(counts.stack_arg_lea_eas) +
            " read_span_bytes=" + std::to_string(counts.read_span_bytes) +
            " ret_imm_gt_read_span=" +
            (counts.ret_imm_gt_read_span ? "true" : "false") + "\n";
    text += "// params: " +
            (mappings.empty() ? std::string("none") : mappings) + "\n";
    text += "// byval/varargs: not modeled; parameters are 4-byte I32 "
            "placeholders.\n";
    text += ret_type + " guest_fn_" + hex8(static_cast<u32>(result.ea)) + "(";
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i != 0) {
            text += ", ";
        }
        text += "std::uint32_t " + names[i];
    }
    text += ")\n{\n";
    if (abi.ret.kind != RetKind::Void) {
        text += "    return {};\n";
    }
    text += "}\n\n";
    return true;
}

std::string bool_text(bool known, bool value) {
    if (!known) {
        return "NA";
    }
    return value ? "true" : "false";
}

std::size_t count_skeleton_definitions(const std::string& skeleton) {
    std::size_t count = 0;
    std::size_t begin = 0;
    while (begin < skeleton.size()) {
        std::size_t end = skeleton.find('\n', begin);
        if (end == std::string::npos) {
            end = skeleton.size();
        }
        const std::string_view line =
            std::string_view(skeleton).substr(begin, end - begin);
        if (line.rfind("std::uint32_t guest_fn_", 0) == 0 ||
            line.rfind("void guest_fn_", 0) == 0) {
            ++count;
        }
        begin = end + 1;
    }
    return count;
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

Result process_function(const PeImage& image,
                        const std::vector<guest_ea>& all_entries,
                        const FunctionInput& input, std::string* skeleton) {
    Result result;
    result.ea = input.ea;
    result.symbol = input.symbol;
    result.static_insns = input.static_insns;

    const ThunkClassification thunk =
        classify_import_thunk(image, input.ea);
    if (thunk.kind != ThunkKind::None) {
        result.status = "import_thunk";
        const ImportThunkFact& fact = thunk.import;
        result.reason = "import thunk " + fact.dll_name + "!" +
                        (fact.key.by_ordinal
                             ? ("#" + std::to_string(fact.key.ordinal))
                             : fact.key.name);
        return result;
    }

    std::vector<guest_ea> others;
    others.reserve(all_entries.size() - 1);
    for (const guest_ea other : all_entries) {
        if (other != input.ea) {
            others.push_back(other);
        }
    }

    result.extent_attempted = true;
    FunctionExtentInputs inputs;
    inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    std::vector<FunctionExtentWindow> no_windows;
    inputs.non_normal_windows =
        std::span<const FunctionExtentWindow>(no_windows.data(), no_windows.size());

    FunctionExtent extent;
    std::string extent_error;
    if (!recover_function_extent(image, kModuleId, input.ea, inputs, &extent,
                                 &extent_error)) {
        result.status = "extent_fail";
        result.reason = extent_error.empty()
                            ? "recover_function_extent failed"
                            : extent_error;
        return result;
    }
    result.extent_ok = true;
    result.extent_complete = extent.complete;

    std::vector<u8> hull;
    std::string hull_error;
    if (!build_hull(image, input.ea, extent.normal_ranges, &hull,
                    &hull_error)) {
        result.status = "hull_fail";
        result.reason = hull_error.empty() ? "build_hull failed" : hull_error;
        return result;
    }
    result.hull_ok = true;

    FunctionAnalysis analysis;
    Diagnostic analysis_diag;
    FunctionAnalysisOptions options;
    options.normal_ranges = std::span<const CodeRange>(
        extent.normal_ranges.data(), extent.normal_ranges.size());
    options.non_normal_ranges = std::span<const EhFactsExclusion>();
    if (!analyze_function(std::span<const u8>(hull.data(), hull.size()),
                          input.ea, options, &analysis, &analysis_diag)) {
        result.status = "analysis_fail";
        result.analysis_code = analysis_diag.code;
        if (analysis_diag.form.has_value()) {
            result.analysis_form = *analysis_diag.form;
        }
        if (analysis_diag.mnemonic.has_value()) {
            result.analysis_mnemonic = *analysis_diag.mnemonic;
        }
        result.reason = analysis_diag.reason.empty()
                            ? context_name(analysis_diag)
                            : analysis_diag.reason;
        return result;
    }
    result.analysis_ok = true;

    AbiFacts facts = abi_facts_from_analysis(analysis);
    result.facts_present = true;
    result.stack_slot_analysis_unknown = facts.stack_slot_analysis_unknown;
    result.fact_stack_arg_read_slots =
        static_cast<u32>(facts.stack_arg_reads.size());
    u32 max_read_end = 0;
    for (const StackArgRead& read : facts.stack_arg_reads) {
        if (read.written_before_read) {
            ++result.wbr_reads;
        }
        const u32 width_bytes =
            (static_cast<u32>(read.width_bits) + 7u) / 8u;
        u32 end = read.ebp_disp + width_bytes;
        end = (end + 3u) & ~3u;
        if (end > max_read_end) {
            max_read_end = end;
        }
    }
    result.read_span_bytes =
        max_read_end > 8u ? max_read_end - 8u : 0u;
    result.frame_local_aliases =
        static_cast<u32>(facts.frame_local_aliases.size());
    for (const FrameLocalAlias& alias : facts.frame_local_aliases) {
        if (alias.stack_arg) {
            result.stack_arg_lea_eas +=
                static_cast<u32>(alias.lea_eas.size());
        }
    }
    if (!facts.normal_returns.empty()) {
        result.ret_imm_unique = true;
        result.ret_imm_bytes = facts.normal_returns.front().ret_imm_bytes;
        for (const NormalReturn& normal_return : facts.normal_returns) {
            if (normal_return.ret_imm_bytes != result.ret_imm_bytes) {
                result.ret_imm_unique = false;
            }
        }
        if (result.ret_imm_unique) {
            result.ret_imm_gt_read_span =
                result.ret_imm_bytes > result.read_span_bytes;
        }
    }

    GuestAbi abi;
    Diagnostic abi_diag;
    if (!infer_generic_abi_from_facts(
            facts, input.ea, EcxRolePolicy::AutoFromFacts,
            EcxRole::NotAParameter, &abi, &abi_diag, false)) {
        result.status = "abi_fail";
        result.abi_code = abi_diag.code;
        if (abi_diag.form.has_value()) {
            result.abi_form = *abi_diag.form;
        }
        result.abi_reason = abi_diag.reason;
        result.reason = abi_diag.reason.empty() ? context_name(abi_diag)
                                                : abi_diag.reason;
        return result;
    }
    result.abi_ok = true;
    result.params_count_known = true;
    result.params_count = abi.params_count;
    result.cleanup_known = true;
    result.cleanup_owner = cleanup_owner_name(abi.cleanup.owner);
    result.ret_imm_bytes = abi.cleanup.ret_imm_bytes;
    result.ret_imm_unique = abi.cleanup.unique_ret;
    result.ret_imm_gt_read_span =
        result.ret_imm_bytes > result.read_span_bytes;

    SkeletonCounts counts;
    counts.wbr_reads = result.wbr_reads;
    counts.frame_local_aliases = result.frame_local_aliases;
    counts.stack_arg_lea_eas = result.stack_arg_lea_eas;
    counts.read_span_bytes = result.read_span_bytes;
    counts.stack_slot_analysis_unknown =
        result.stack_slot_analysis_unknown;
    counts.ret_imm_bytes = result.ret_imm_bytes;
    counts.ret_imm_gt_read_span = result.ret_imm_gt_read_span;

    std::string definition;
    std::string render_error;
    if (!render_skeleton_definition(result, abi, counts, &definition,
                                    &render_error)) {
        result.status = "abi_unsupported";
        result.reason = "unsupported ABI shape for skeleton: " + render_error;
        return result;
    }
    *skeleton += definition;
    result.status = "skeleton";
    return result;
}

std::string manifest_row(const Result& result) {
    std::string row;
    row += hex_ea(result.ea);
    row += '\t';
    row += escape_field(result.symbol);
    row += '\t';
    row += std::to_string(result.static_insns);
    row += '\t';
    row += result.status;
    row += '\t';
    row += bool_text(result.extent_attempted, result.extent_ok);
    row += '\t';
    row += bool_text(result.extent_ok, result.extent_complete);
    row += '\t';
    row += bool_text(result.extent_ok, result.hull_ok);
    row += '\t';
    row += bool_text(result.extent_ok && result.hull_ok, result.analysis_ok);
    row += '\t';
    row += escape_field(result.analysis_code);
    row += '\t';
    row += escape_field(result.analysis_form);
    row += '\t';
    row += escape_field(result.analysis_mnemonic);
    row += '\t';
    row += escape_field(result.abi_code);
    row += '\t';
    row += escape_field(result.abi_form);
    row += '\t';
    row += result.params_count_known ? std::to_string(result.params_count)
                                     : std::string("NA");
    row += '\t';
    row += result.facts_present
               ? std::to_string(result.fact_stack_arg_read_slots)
               : std::string("NA");
    row += '\t';
    row += result.cleanup_known ? result.cleanup_owner : std::string("NA");
    row += '\t';
    row += (result.facts_present || result.cleanup_known) &&
                   (result.cleanup_known || result.ret_imm_unique)
               ? std::to_string(result.ret_imm_bytes)
               : std::string("NA");
    row += '\t';
    row += bool_text(result.facts_present, result.ret_imm_unique);
    row += '\t';
    row += bool_text(result.facts_present,
                     result.stack_slot_analysis_unknown);
    row += '\t';
    row += result.facts_present ? std::to_string(result.wbr_reads)
                                : std::string("NA");
    row += '\t';
    row += result.facts_present
               ? std::to_string(result.frame_local_aliases)
               : std::string("NA");
    row += '\t';
    row += result.facts_present ? std::to_string(result.stack_arg_lea_eas)
                                : std::string("NA");
    row += '\t';
    row += result.facts_present ? std::to_string(result.read_span_bytes)
                                : std::string("NA");
    row += '\t';
    row += bool_text(result.facts_present && result.ret_imm_unique,
                     result.ret_imm_gt_read_span);
    row += '\t';
    row += escape_field(result.reason);
    row += '\n';
    return row;
}

std::string unsupported_row(const Result& result) {
    const bool analysis_failure = result.status == "analysis_fail";
    const std::string& code =
        analysis_failure ? result.analysis_code : result.abi_code;
    const std::string& form =
        analysis_failure ? result.analysis_form : result.abi_form;
    std::string row;
    row += hex_ea(result.ea);
    row += '\t';
    row += escape_field(result.symbol);
    row += '\t';
    row += result.status;
    row += '\t';
    row += escape_field(code);
    row += '\t';
    row += escape_field(form);
    row += '\t';
    row += escape_field(result.reason);
    row += '\n';
    return row;
}

void print_usage() {
    std::cerr << "Usage: age_engine_function_skeleton_gen <PE> <functions.tsv> "
                 "<outdir>\n"
              << "  functions.tsv: tab-separated EA<TAB>symbol<TAB>static_insns "
                 "(no header).\n"
              << "  Writes skeleton.cpp, manifest.tsv, unsupported.txt into "
                 "outdir.\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        print_usage();
        return 2;
    }
    const std::string exe_path = argv[1];
    const std::string tsv_path = argv[2];
    const std::string out_dir_text = argv[3];
    if (out_dir_text.empty()) {
        std::cerr << "output directory is required\n";
        return 2;
    }

    std::string tsv_text;
    std::string error;
    if (!read_text_file(tsv_path, &tsv_text, &error)) {
        std::cerr << "[skeleton-gen] " << error << "\n";
        return 2;
    }
    std::vector<FunctionInput> inputs;
    if (!parse_functions_tsv(tsv_text, &inputs, &error)) {
        std::cerr << "[skeleton-gen] " << error << "\n";
        return 2;
    }
    std::sort(inputs.begin(), inputs.end(),
              [](const FunctionInput& a, const FunctionInput& b) {
                  return a.ea < b.ea;
              });
    for (std::size_t i = 1; i < inputs.size(); ++i) {
        if (inputs[i - 1].ea == inputs[i].ea) {
            std::cerr << "[skeleton-gen] duplicate input EA "
                      << hex_ea(inputs[i].ea) << "\n";
            return 2;
        }
    }
    std::vector<guest_ea> all_entries;
    all_entries.reserve(inputs.size());
    for (const FunctionInput& input : inputs) {
        all_entries.push_back(input.ea);
    }

    PeImage image;
    std::string load_error;
    if (!load_pe_file(exe_path, image, &load_error)) {
        std::cerr << "[skeleton-gen] PE load failed: " << load_error << "\n";
        return 1;
    }

    std::string skeleton;
    skeleton =
        "// Generated by age_engine_function_skeleton_gen. Do not edit.\n"
        "// Body-inferred ABI placeholders only; not call-site confirmed.\n"
        "#include <cstdint>\n\n"
        "namespace age::generated {\n\n";

    std::vector<Result> results;
    results.reserve(inputs.size());
    std::size_t skeleton_definitions = 0;
    for (const FunctionInput& input : inputs) {
        std::string definition;
        Result result =
            process_function(image, all_entries, input, &definition);
        if (!definition.empty()) {
            skeleton += definition;
            ++skeleton_definitions;
        }
        if (result.status != "skeleton" && result.abi_ok &&
            result.status != "abi_unsupported") {
            // abi_ok with a non-skeleton status can only be abi_unsupported;
            // keep the invariant explicit.
            std::cerr << "[skeleton-gen] internal status mismatch for "
                      << hex_ea(input.ea) << ": " << result.status << "\n";
            return 1;
        }
        results.push_back(std::move(result));
    }
    skeleton += "}  // namespace age::generated\n";

    // Self-checks before any final file is touched.
    if (results.size() != inputs.size()) {
        std::cerr << "[skeleton-gen] manifest row count mismatch\n";
        return 1;
    }
    std::size_t skeleton_status_count = 0;
    std::size_t unsupported_count = 0;
    std::map<std::string, std::size_t> status_counts;
    std::map<std::string, std::size_t> abi_fail_forms;
    for (const Result& result : results) {
        ++status_counts[result.status];
        if (result.status == "skeleton") {
            ++skeleton_status_count;
        } else {
            ++unsupported_count;
        }
        if (!result.abi_ok && result.analysis_ok) {
            ++abi_fail_forms[result.abi_form];
        }
    }
    const std::size_t definition_count =
        count_skeleton_definitions(skeleton);
    if (skeleton_status_count != definition_count ||
        skeleton_definitions != definition_count) {
        std::cerr << "[skeleton-gen] skeleton definition count mismatch: "
                  << "status=" << skeleton_status_count
                  << " tracked=" << skeleton_definitions
                  << " parsed=" << definition_count << "\n";
        return 1;
    }
    if (skeleton_status_count + unsupported_count != inputs.size()) {
        std::cerr << "[skeleton-gen] skeleton + unsupported != input rows\n";
        return 1;
    }

    std::string manifest =
        "ea\tsymbol\tstatic_insns\tstatus\textent_ok\textent_complete\t"
        "hull_ok\tanalysis_ok\tanalysis_code\tanalysis_form\t"
        "analysis_mnemonic\tabi_code\tabi_form\tparams_count\t"
        "fact_stack_arg_read_slots\tcleanup_owner\tret_imm_bytes\t"
        "ret_imm_unique\tstack_slot_analysis_unknown\twbr_reads\t"
        "frame_local_aliases\tstack_arg_lea_eas\tread_span_bytes\t"
        "ret_imm_gt_read_span\treason\n";
    std::size_t manifest_data_rows = 0;
    for (const Result& result : results) {
        manifest += manifest_row(result);
        ++manifest_data_rows;
    }
    if (manifest_data_rows != inputs.size()) {
        std::cerr << "[skeleton-gen] manifest data row count mismatch\n";
        return 1;
    }
    std::string unsupported;
    for (const Result& result : results) {
        if (result.status == "skeleton") {
            continue;
        }
        unsupported += unsupported_row(result);
    }
    if (unsupported_count !=
        static_cast<std::size_t>(
            std::count(unsupported.begin(), unsupported.end(), '\n'))) {
        std::cerr << "[skeleton-gen] unsupported line count mismatch\n";
        return 1;
    }

    std::error_code ec;
    std::filesystem::create_directories(out_dir_text, ec);
    if (ec) {
        std::cerr << "[skeleton-gen] cannot create output directory: "
                  << ec.message() << "\n";
        return 1;
    }
    const std::filesystem::path out_dir(out_dir_text);
    const std::filesystem::path skeleton_path = out_dir / "skeleton.cpp";
    const std::filesystem::path manifest_path = out_dir / "manifest.tsv";
    const std::filesystem::path unsupported_path = out_dir / "unsupported.txt";
    const std::filesystem::path skeleton_tmp =
        out_dir / "skeleton.cpp.tmp";
    const std::filesystem::path manifest_tmp = out_dir / "manifest.tsv.tmp";
    const std::filesystem::path unsupported_tmp =
        out_dir / "unsupported.txt.tmp";
    bool temp_ok = true;
    temp_ok = write_temp_file(skeleton_tmp, skeleton, &error) && temp_ok;
    temp_ok = write_temp_file(manifest_tmp, manifest, &error) && temp_ok;
    temp_ok = write_temp_file(unsupported_tmp, unsupported, &error) && temp_ok;
    if (!temp_ok) {
        std::cerr << "[skeleton-gen] " << error << "\n";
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
            std::cerr << "[skeleton-gen] cannot replace output " << final.string()
                      << ": " << ec.message() << "\n";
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
    std::cout << "manifest_data_rows=" << manifest_data_rows << "\n";
    std::cout << "skeleton_definitions=" << definition_count << "\n";
    std::cout << "unsupported_lines=" << unsupported_count << "\n";
    for (const auto& [form, count] : abi_fail_forms) {
        std::cout << "abi_fail_form_" << form << "=" << count << "\n";
    }
    return 0;
}
