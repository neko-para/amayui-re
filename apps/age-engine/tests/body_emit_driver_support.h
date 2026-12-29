// Shared low-cost helpers for the body-emitter driver and its synthetic
// guard: strict indirect-override TSV parsing and absolute-slot conflict
// grouping. Header-only so the CTest guard can lock the driver-side contract
// without running the corpus driver.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "age/contracts/types.h"
#include "codegen/emit/emit.h"

namespace body_emit_driver {

using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u8;
using age::engine::codegen::emit::EmitImportContract;
using age::engine::codegen::emit::ImportContractState;
using age::engine::codegen::emit::IndirectCallRecord;
using age::engine::codegen::emit::IndirectOverride;
using age::engine::codegen::emit::TargetResolution;

inline std::string hex_ea(guest_ea value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

inline std::string trim_field(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    const auto is_space = [](char ch) {
        return ch == ' ' || ch == '\t' || ch == '\r';
    };
    while (begin < end && is_space(text[begin])) ++begin;
    while (end > begin && is_space(text[end - 1])) --end;
    return text.substr(begin, end - begin);
}

inline bool parse_override_bit(const std::string& field, bool* out) {
    if (field == "0") {
        *out = false;
        return true;
    }
    if (field == "1") {
        *out = true;
        return true;
    }
    return false;
}

// Strict indirect-override TSV parser.
// Each data line is exactly 9 tab-separated columns:
//   call_ea ecx edx eax ebx esi edi stack_args note
// The trailing note column may be empty (a line ending in a tab still counts
// as 9 fields); 8-column lines are rejected. `#` comment lines and the
// optional header line (`call_ea<TAB>ecx...`) are accepted.
inline bool parse_indirect_overrides_text(
    const std::string& text, std::vector<IndirectOverride>* out,
    std::string* error) {
    out->clear();
    std::set<guest_ea> seen;
    std::size_t line_no = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        const std::size_t nl = text.find('\n', begin);
        const std::size_t end = nl == std::string::npos ? text.size() : nl;
        std::string line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++line_no;
        begin = nl == std::string::npos ? text.size() : nl + 1;

        const std::string trimmed = trim_field(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        // Split the raw line so a trailing empty note column is preserved.
        std::vector<std::string> fields;
        std::size_t pos = 0;
        while (true) {
            const std::size_t tab = line.find('\t', pos);
            if (tab == std::string::npos) {
                fields.push_back(trim_field(line.substr(pos)));
                break;
            }
            fields.push_back(trim_field(line.substr(pos, tab - pos)));
            pos = tab + 1;
        }
        if (fields.size() >= 2 && fields[0] == "call_ea" &&
            fields[1] == "ecx") {
            continue;  // optional header line
        }
        if (fields.size() != 9 && fields.size() != 10 &&
            fields.size() != 11) {
            *error = "indirect override line " + std::to_string(line_no) +
                     ": expected 9, 10, or 11 tab-separated fields "
                     "(call_ea ecx edx eax ebx esi edi stack_args note "
                     "[return_kind] [cleanup])";
            return false;
        }
        IndirectOverride ov;
        try {
            std::size_t parsed = 0;
            const std::string ea_text = fields[0];
            const unsigned long ea_value = std::stoul(ea_text, &parsed, 0);
            if (parsed != ea_text.size() || ea_value > 0xFFFFFFFFul) {
                *error = "indirect override line " +
                         std::to_string(line_no) + ": invalid call_ea " +
                         fields[0];
                return false;
            }
            ov.call_ea = static_cast<guest_ea>(ea_value);
        } catch (const std::exception&) {
            *error = "indirect override line " + std::to_string(line_no) +
                     ": invalid call_ea " + fields[0];
            return false;
        }
        if (!parse_override_bit(fields[1], &ov.ecx) ||
            !parse_override_bit(fields[2], &ov.edx) ||
            !parse_override_bit(fields[3], &ov.eax) ||
            !parse_override_bit(fields[4], &ov.ebx) ||
            !parse_override_bit(fields[5], &ov.esi) ||
            !parse_override_bit(fields[6], &ov.edi)) {
            *error = "indirect override line " + std::to_string(line_no) +
                     ": parameter flags must be 0 or 1";
            return false;
        }
        try {
            std::size_t parsed = 0;
            const std::string stack_text = fields[7];
            const unsigned long stack_value =
                std::stoul(stack_text, &parsed, 10);
            if (parsed != stack_text.size() || stack_value > 255) {
                *error = "indirect override line " +
                         std::to_string(line_no) +
                         ": invalid stack_args " + fields[7];
                return false;
            }
            ov.stack_args = static_cast<u8>(stack_value);
        } catch (const std::exception&) {
            *error = "indirect override line " + std::to_string(line_no) +
                     ": invalid stack_args " + fields[7];
            return false;
        }
        ov.note = fields[8];
        if (fields.size() >= 10 && !fields[9].empty() && fields[9] != "-") {
            const std::string& rk = fields[9];
            if (rk == "unknown") {
                ov.return_kind = age::engine::abi::ReturnKind::Unknown;
            } else if (rk == "void") {
                ov.return_kind = age::engine::abi::ReturnKind::Void;
            } else if (rk == "u32") {
                ov.return_kind = age::engine::abi::ReturnKind::U32;
            } else if (rk == "u64") {
                ov.return_kind = age::engine::abi::ReturnKind::U64;
            } else if (rk == "double") {
                ov.return_kind = age::engine::abi::ReturnKind::Double;
            } else {
                *error = "indirect override line " + std::to_string(line_no) +
                         ": invalid return_kind " + rk;
                return false;
            }
        }
        if (fields.size() == 11) {
            const std::string& cl = fields[10];
            if (cl == "unknown" || cl == "-") {
                ov.cleanup = age::engine::abi::CleanupOwner::Unknown;
            } else if (cl == "callee") {
                ov.cleanup = age::engine::abi::CleanupOwner::Callee;
            } else if (cl == "caller") {
                ov.cleanup = age::engine::abi::CleanupOwner::Caller;
            } else {
                *error = "indirect override line " + std::to_string(line_no) +
                         ": invalid cleanup " + cl;
                return false;
            }
        }
        if (!seen.insert(ov.call_ea).second) {
            *error = "indirect override line " + std::to_string(line_no) +
                     ": duplicate call_ea " + hex_ea(ov.call_ea);
            return false;
        }
        out->push_back(std::move(ov));
    }
    std::sort(out->begin(), out->end(),
              [](const IndirectOverride& a, const IndirectOverride& b) {
                  return a.call_ea < b.call_ea;
              });
    return true;
}

inline bool load_indirect_overrides_file(const std::string& path,
                                         std::vector<IndirectOverride>* out,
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
    return parse_indirect_overrides_text(text, out, error);
}

// S2c-r2: PE-side identity expected for one import contract row.
struct ExpectedImport {
    guest_ea slot_ea = 0;
    std::string dll;
    bool by_ordinal = false;
    u16 ordinal = 0;
    std::string name;
};

inline bool is_hex64(const std::string& text) {
    if (text.size() != 64) return false;
    for (const char ch : text) {
        const bool hex = (ch >= '0' && ch <= '9') ||
                         (ch >= 'a' && ch <= 'f') ||
                         (ch >= 'A' && ch <= 'F');
        if (!hex) return false;
    }
    return true;
}

inline std::string ascii_lower(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return text;
}

inline bool parse_decimal_uint(const std::string& text, unsigned long* out) {
    if (text.empty()) return false;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return false;
    }
    try {
        std::size_t parsed = 0;
        const unsigned long value = std::stoul(text, &parsed, 10);
        if (parsed != text.size()) return false;
        *out = value;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

inline bool parse_slot_ea_text(const std::string& text, guest_ea* out) {
    std::string digits = text;
    if (digits.size() >= 2 && digits[0] == '0' &&
        (digits[1] == 'x' || digits[1] == 'X')) {
        digits = digits.substr(2);
    }
    if (digits.empty()) return false;
    for (const char ch : digits) {
        const bool hex = (ch >= '0' && ch <= '9') ||
                         (ch >= 'a' && ch <= 'f') ||
                         (ch >= 'A' && ch <= 'F');
        if (!hex) return false;
    }
    try {
        std::size_t parsed = 0;
        const unsigned long value = std::stoul(digits, &parsed, 16);
        if (parsed != digits.size() || value > 0xFFFFFFFFul) return false;
        *out = static_cast<guest_ea>(value);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

inline bool parse_import_state(const std::string& token,
                               ImportContractState* state) {
    if (token == "ok") {
        *state = ImportContractState::Usable;
    } else if (token == "varargs") {
        *state = ImportContractState::VarArgs;
    } else if (token == "non_stdcall") {
        *state = ImportContractState::NonStdcall;
    } else if (token == "no_prototype") {
        *state = ImportContractState::NoPrototype;
    } else if (token == "parse_error") {
        *state = ImportContractState::ParseError;
    } else if (token == "wide_or_aggregate") {
        *state = ImportContractState::WideOrAggregate;
    } else if (token == "too_many_args") {
        *state = ImportContractState::TooManyArgs;
    } else if (token == "label_mismatch") {
        *state = ImportContractState::LabelMismatch;
    } else {
        return false;
    }
    return true;
}

// Strict S2c-r2 import-contract TSV parser/validator.
//   * required headers: # age-import-contracts v1, # pe_sha256, # lst_sha256
//   * strict 10 tab-separated columns (optional column-name line accepted)
//   * slot_ea strictly ascending and unique
//   * slot/dll/import_key must match the PE import table
//   * status whitelist + cross-field invariants + non-ok placeholder rules
//   * missing expected slots become state NotProvided
inline bool parse_import_contracts_text(
    const std::string& text, const std::vector<ExpectedImport>& expected,
    const std::string& expected_pe_sha256,
    std::vector<EmitImportContract>* out, std::size_t* missing_count,
    std::string* error) {
    out->clear();
    if (missing_count != nullptr) *missing_count = 0;
    std::vector<ExpectedImport> sorted_expected = expected;
    std::sort(sorted_expected.begin(), sorted_expected.end(),
              [](const ExpectedImport& a, const ExpectedImport& b) {
                  return a.slot_ea < b.slot_ea;
              });
    bool have_version = false;
    bool have_pe_sha = false;
    bool have_lst_sha = false;
    std::string pe_sha;
    std::string lst_sha;
    bool have_last_slot = false;
    guest_ea last_slot = 0;
    std::set<guest_ea> seen_slots;
    std::size_t line_no = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        const std::size_t nl = text.find('\n', begin);
        const std::size_t end = nl == std::string::npos ? text.size() : nl;
        std::string line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++line_no;
        begin = nl == std::string::npos ? text.size() : nl + 1;
        const std::string trimmed = trim_field(line);
        if (trimmed.empty()) continue;
        if (trimmed[0] == '#') {
            if (trimmed == "# age-import-contracts v1") {
                have_version = true;
            } else if (trimmed.rfind("# pe_sha256 ", 0) == 0) {
                pe_sha = trim_field(trimmed.substr(12));
                if (!is_hex64(pe_sha)) {
                    *error = "import contract line " +
                             std::to_string(line_no) +
                             ": pe_sha256 is not 64 hex characters";
                    return false;
                }
                have_pe_sha = true;
            } else if (trimmed.rfind("# lst_sha256 ", 0) == 0) {
                lst_sha = trim_field(trimmed.substr(13));
                if (!is_hex64(lst_sha)) {
                    *error = "import contract line " +
                             std::to_string(line_no) +
                             ": lst_sha256 is not 64 hex characters";
                    return false;
                }
                have_lst_sha = true;
            }
            continue;
        }
        std::vector<std::string> fields;
        std::size_t pos = 0;
        while (true) {
            const std::size_t tab = line.find('\t', pos);
            if (tab == std::string::npos) {
                fields.push_back(trim_field(line.substr(pos)));
                break;
            }
            fields.push_back(trim_field(line.substr(pos, tab - pos)));
            pos = tab + 1;
        }
        if (fields.size() == 10 && fields[0] == "slot_ea" &&
            fields[1] == "dll") {
            continue;  // optional column-name line
        }
        if (fields.size() != 10) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": expected 10 tab-separated fields (slot_ea dll "
                     "import_key listing_name proto_conv proto_nargs varargs "
                     "stack_slots status prototype), got " +
                     std::to_string(fields.size());
            return false;
        }
        guest_ea slot = 0;
        if (!parse_slot_ea_text(fields[0], &slot)) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": invalid slot_ea " + fields[0];
            return false;
        }
        if (have_last_slot) {
            if (slot == last_slot) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": duplicate slot_ea " + hex_ea(slot);
                return false;
            }
            if (slot < last_slot) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": slot_ea " + hex_ea(slot) +
                         " is not strictly ascending";
                return false;
            }
        }
        have_last_slot = true;
        last_slot = slot;
        if (!seen_slots.insert(slot).second) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": duplicate slot_ea " + hex_ea(slot);
            return false;
        }
        const auto expected_it = std::lower_bound(
            sorted_expected.begin(), sorted_expected.end(), slot,
            [](const ExpectedImport& entry, guest_ea value) {
                return entry.slot_ea < value;
            });
        if (expected_it == sorted_expected.end() ||
            expected_it->slot_ea != slot) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": slot_ea " + hex_ea(slot) +
                     " is not a PE import slot";
            return false;
        }
        const ExpectedImport& pe_import = *expected_it;
        if (fields[1] != pe_import.dll) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": dll '" + fields[1] + "' does not match PE '" +
                     pe_import.dll + "'";
            return false;
        }
        if (pe_import.by_ordinal) {
            if (fields[2].empty() || fields[2][0] != '#') {
                *error = "import contract line " + std::to_string(line_no) +
                         ": ordinal import_key must be #<ordinal>, got '" +
                         fields[2] + "'";
                return false;
            }
            unsigned long ordinal_value = 0;
            if (!parse_decimal_uint(fields[2].substr(1), &ordinal_value) ||
                ordinal_value > 0xFFFFul ||
                ordinal_value != pe_import.ordinal) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": ordinal import_key '" + fields[2] +
                         "' does not match PE ordinal " +
                         std::to_string(pe_import.ordinal);
                return false;
            }
        } else if (fields[2] != pe_import.name) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": import_key '" + fields[2] +
                     "' does not match PE name '" + pe_import.name + "'";
            return false;
        }
        const std::string& listing = fields[3];
        const std::string& proto_conv = fields[4];
        const std::string& proto_nargs = fields[5];
        const std::string& varargs = fields[6];
        const std::string& stack_slots = fields[7];
        const std::string& status = fields[8];
        const std::string& prototype = fields[9];
        (void)listing;
        ImportContractState state = ImportContractState::NotProvided;
        if (!parse_import_state(status, &state)) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": unknown status '" + status + "'";
            return false;
        }
        const bool known_conv =
            proto_conv == "__stdcall" || proto_conv == "__cdecl" ||
            proto_conv == "__fastcall" || proto_conv == "__thiscall" ||
            proto_conv == "__vectorcall";
        if (proto_conv != "-" && !known_conv) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": invalid proto_conv '" + proto_conv + "'";
            return false;
        }
        if (varargs != "0" && varargs != "1") {
            *error = "import contract line " + std::to_string(line_no) +
                     ": varargs must be 0 or 1";
            return false;
        }
        unsigned long nargs_value = 0;
        const bool nargs_digit =
            parse_decimal_uint(proto_nargs, &nargs_value);
        if (proto_nargs != "-" && !nargs_digit) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": invalid proto_nargs '" + proto_nargs + "'";
            return false;
        }
        unsigned long stack_value = 0;
        const bool stack_digit =
            parse_decimal_uint(stack_slots, &stack_value);
        if (stack_slots != "-" && !stack_digit) {
            *error = "import contract line " + std::to_string(line_no) +
                     ": invalid stack_slots '" + stack_slots + "'";
            return false;
        }
        if (state == ImportContractState::Usable) {
            if (proto_conv != "__stdcall" || varargs != "0" ||
                !stack_digit || stack_value > 16 || !nargs_digit ||
                nargs_value != stack_value) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": status=ok requires proto_conv=__stdcall, "
                         "varargs=0, stack_slots 0..16 and "
                         "proto_nargs==stack_slots";
                return false;
            }
        } else if (state == ImportContractState::NoPrototype) {
            if (proto_conv != "-" || proto_nargs != "-" || varargs != "0" ||
                stack_slots != "-" || !prototype.empty()) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": no_prototype placeholder rules violated";
                return false;
            }
        } else if (state == ImportContractState::ParseError) {
            if (proto_conv != "-" || proto_nargs != "-" || varargs != "0" ||
                stack_slots != "-" || prototype.empty()) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": parse_error placeholder rules violated";
                return false;
            }
        } else {
            if (prototype.empty()) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": non-ok row requires a non-empty prototype";
                return false;
            }
            if (proto_conv != "-" && !known_conv) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": invalid proto_conv placeholder";
                return false;
            }
            if (proto_nargs != "-" && !nargs_digit) {
                *error = "import contract line " + std::to_string(line_no) +
                         ": invalid proto_nargs placeholder";
                return false;
            }
            if (stack_slots != "-") {
                *error = "import contract line " + std::to_string(line_no) +
                         ": non-ok stack_slots must be '-'";
                return false;
            }
        }
        EmitImportContract contract;
        contract.slot_ea = slot;
        contract.dll = pe_import.dll;
        contract.by_ordinal = pe_import.by_ordinal;
        contract.ordinal = pe_import.ordinal;
        contract.name = pe_import.name;
        contract.state = state;
        contract.stack_slots =
            state == ImportContractState::Usable
                ? static_cast<u8>(stack_value)
                : static_cast<u8>(0);
        contract.detail = status;
        out->push_back(std::move(contract));
    }
    if (!have_version) {
        *error = "missing required header '# age-import-contracts v1'";
        return false;
    }
    if (!have_pe_sha || !have_lst_sha) {
        *error = "missing required # pe_sha256 / # lst_sha256 header";
        return false;
    }
    if (ascii_lower(pe_sha) != ascii_lower(expected_pe_sha256)) {
        *error = "pe_sha256 header does not match the loaded PE";
        return false;
    }
    std::size_t missing = 0;
    for (const ExpectedImport& pe_import : sorted_expected) {
        if (seen_slots.count(pe_import.slot_ea) != 0) continue;
        EmitImportContract contract;
        contract.slot_ea = pe_import.slot_ea;
        contract.dll = pe_import.dll;
        contract.by_ordinal = pe_import.by_ordinal;
        contract.ordinal = pe_import.ordinal;
        contract.name = pe_import.name;
        contract.state = ImportContractState::NotProvided;
        contract.stack_slots = 0;
        contract.detail = "not_provided";
        out->push_back(std::move(contract));
        ++missing;
    }
    std::sort(out->begin(), out->end(),
              [](const EmitImportContract& a, const EmitImportContract& b) {
                  return a.slot_ea < b.slot_ea;
              });
    if (missing_count != nullptr) *missing_count = missing;
    return true;
}

inline bool load_import_contracts_file(
    const std::string& path, const std::vector<ExpectedImport>& expected,
    const std::string& expected_pe_sha256,
    std::vector<EmitImportContract>* out, std::size_t* missing_count,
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
    return parse_import_contracts_text(text, expected, expected_pe_sha256,
                                       out, missing_count, error);
}

// Win32 shim manifest identity (apps/age-engine/shim/generated/manifest.tsv)
// for one PE import slot. The checked-in manifest has a `disposition` column
// (`semantic` / `fixed_stdcall` / `cdecl_varargs`) and a `prototype` column
// but no explicit raw slot count; the count is the number of top-level
// prototype parameters (for a cdecl-varargs shim: the fixed prefix, ignoring
// the trailing `...`). A manifest that provides a `call_form` and/or
// `raw_slots` column is accepted as well.
struct EmitShimManifestEntry {
    guest_ea slot_ea = 0;
    std::string cpp_name;
    std::string disposition;
    u8 raw_slots = 0;
};

inline bool prototype_param_count(const std::string& prototype, u8* out) {
    *out = 0;
    if (prototype.empty()) return true;
    const std::size_t close = prototype.rfind(')');
    if (close == std::string::npos) return false;
    // Find the '(' matching the final ')' (the parameter list).
    int depth = 0;
    std::size_t open = std::string::npos;
    for (std::size_t i = close + 1; i-- > 0;) {
        const char ch = prototype[i];
        if (ch == ')') {
            ++depth;
        } else if (ch == '(') {
            --depth;
            if (depth == 0) {
                open = i;
                break;
            }
        }
    }
    if (open == std::string::npos) return false;
    const std::string params =
        trim_field(prototype.substr(open + 1, close - open - 1));
    if (params.empty() || params == "void") {
        *out = 0;
        return true;
    }
    unsigned long count = 0;
    int paren_depth = 0;
    std::size_t begin = 0;
    for (std::size_t i = 0; i <= params.size(); ++i) {
        const char ch = i < params.size() ? params[i] : ',';
        if (ch == '(' || ch == '[' || ch == '{') {
            ++paren_depth;
        } else if (ch == ')' || ch == ']' || ch == '}') {
            if (paren_depth > 0) --paren_depth;
        } else if (ch == ',' && paren_depth == 0) {
            const std::string part =
                trim_field(params.substr(begin, i - begin));
            if (!part.empty() && part != "...") ++count;
            begin = i + 1;
        }
    }
    if (count > 255) return false;
    *out = static_cast<u8>(count);
    return true;
}

inline bool is_cpp_identifier(const std::string& text) {
    if (text.empty()) return false;
    const auto alpha = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               ch == '_';
    };
    if (!alpha(text[0])) return false;
    for (const char ch : text) {
        if (!alpha(ch) && !(ch >= '0' && ch <= '9')) return false;
    }
    return true;
}

inline bool parse_import_shim_manifest_text(
    const std::string& text, std::vector<EmitShimManifestEntry>* out,
    std::string* error) {
    out->clear();
    std::vector<std::string> header;
    bool have_header = false;
    std::set<guest_ea> seen;
    std::size_t line_no = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        const std::size_t nl = text.find('\n', begin);
        const std::size_t end = nl == std::string::npos ? text.size() : nl;
        std::string line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++line_no;
        begin = nl == std::string::npos ? text.size() : nl + 1;
        const std::string trimmed = trim_field(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        std::vector<std::string> fields;
        std::size_t pos = 0;
        while (true) {
            const std::size_t tab = line.find('\t', pos);
            if (tab == std::string::npos) {
                fields.push_back(trim_field(line.substr(pos)));
                break;
            }
            fields.push_back(trim_field(line.substr(pos, tab - pos)));
            pos = tab + 1;
        }
        if (!have_header) {
            header = fields;
            have_header = true;
            continue;
        }
        if (fields.size() != header.size()) {
            *error = "shim manifest line " + std::to_string(line_no) +
                     ": expected " + std::to_string(header.size()) +
                     " tab-separated fields, got " +
                     std::to_string(fields.size());
            return false;
        }
        std::map<std::string, std::size_t> columns;
        for (std::size_t i = 0; i < header.size(); ++i) {
            columns[header[i]] = i;
        }
        const auto need = [&](const char* name) -> const std::string* {
            const auto it = columns.find(name);
            if (it == columns.end()) return nullptr;
            return &fields[it->second];
        };
        const std::string* slot_text = need("slot_ea");
        const std::string* cpp_name = need("cpp_name");
        const std::string* disposition = need("disposition");
        if (disposition == nullptr) disposition = need("call_form");
        const std::string* prototype = need("prototype");
        const std::string* raw_slots_text = need("raw_slots");
        if (slot_text == nullptr || cpp_name == nullptr ||
            disposition == nullptr ||
            (prototype == nullptr && raw_slots_text == nullptr)) {
            *error = "shim manifest header must contain slot_ea, cpp_name, "
                     "disposition (or call_form), and prototype (or "
                     "raw_slots)";
            return false;
        }
        EmitShimManifestEntry entry;
        if (!parse_slot_ea_text(*slot_text, &entry.slot_ea)) {
            *error = "shim manifest line " + std::to_string(line_no) +
                     ": invalid slot_ea " + *slot_text;
            return false;
        }
        if (!seen.insert(entry.slot_ea).second) {
            *error = "shim manifest line " + std::to_string(line_no) +
                     ": duplicate slot_ea " + hex_ea(entry.slot_ea);
            return false;
        }
        if (!is_cpp_identifier(*cpp_name)) {
            *error = "shim manifest line " + std::to_string(line_no) +
                     ": invalid cpp_name '" + *cpp_name + "'";
            return false;
        }
        entry.cpp_name = *cpp_name;
        entry.disposition = *disposition;
        if (entry.disposition != "semantic" &&
            entry.disposition != "fixed_stdcall" &&
            entry.disposition != "cdecl_varargs" &&
            entry.disposition != "manual_trap") {
            *error = "shim manifest line " + std::to_string(line_no) +
                     ": unknown disposition '" + entry.disposition + "'";
            return false;
        }
        if (raw_slots_text != nullptr) {
            unsigned long raw_value = 0;
            if (!parse_decimal_uint(*raw_slots_text, &raw_value) ||
                raw_value > 255) {
                *error = "shim manifest line " + std::to_string(line_no) +
                         ": invalid raw_slots '" + *raw_slots_text + "'";
                return false;
            }
            entry.raw_slots = static_cast<u8>(raw_value);
        } else if (!prototype_param_count(*prototype, &entry.raw_slots)) {
            *error = "shim manifest line " + std::to_string(line_no) +
                     ": cannot parse prototype parameter list";
            return false;
        }
        out->push_back(std::move(entry));
    }
    if (!have_header) {
        *error = "shim manifest is missing its column header";
        return false;
    }
    std::sort(out->begin(), out->end(),
              [](const EmitShimManifestEntry& a,
                 const EmitShimManifestEntry& b) {
                  return a.slot_ea < b.slot_ea;
              });
    return true;
}

inline bool load_import_shim_manifest_file(
    const std::string& path, std::vector<EmitShimManifestEntry>* out,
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
    return parse_import_shim_manifest_text(text, out, error);
}

// Inject manifest identities into the already-parsed import contracts.
// semantic rows keep the import-contract state/arity; fixed_stdcall rows
// become Usable with raw_slots stack slots; cdecl_varargs rows keep the
// fixed-prefix count in stack_slots and mark the varargs call form.
inline bool apply_import_shim_manifest(
    const std::vector<EmitShimManifestEntry>& entries,
    std::vector<EmitImportContract>* contracts, std::size_t* applied,
    std::string* error) {
    if (applied != nullptr) *applied = 0;
    for (const EmitShimManifestEntry& entry : entries) {
        const auto it = std::lower_bound(
            contracts->begin(), contracts->end(), entry.slot_ea,
            [](const EmitImportContract& contract, guest_ea slot) {
                return contract.slot_ea < slot;
            });
        if (it == contracts->end() || it->slot_ea != entry.slot_ea) continue;
        EmitImportContract& contract = *it;
        if (entry.disposition == "semantic") {
            contract.shim_name = entry.cpp_name;
            continue;
        }
        if (entry.disposition == "manual_trap") continue;
        if (entry.raw_slots > 16) {
            *error = "shim manifest slot " + hex_ea(entry.slot_ea) +
                     ": more than 16 fixed stack slots";
            return false;
        }
        contract.shim_name = entry.cpp_name;
        if (entry.disposition == "fixed_stdcall") {
            contract.state = ImportContractState::Usable;
            contract.stack_slots = entry.raw_slots;
            contract.is_cdecl_varargs = false;
        } else if (entry.disposition == "cdecl_varargs") {
            contract.state = ImportContractState::VarArgs;
            contract.stack_slots = entry.raw_slots;
            contract.is_cdecl_varargs = true;
        }
        if (applied != nullptr) ++*applied;
    }
    return true;
}

using IndirectSignatureKey =
    std::tuple<bool, bool, bool, bool, bool, bool, u8>;

// Conservative conflict grouping: every absolute-target site participates
// (including manual candidates and override definitions; decision §26.1).
// Returns the sorted absolute slots that carry more than one signature.
inline std::vector<guest_ea> group_indirect_conflict_slots(
    const std::vector<IndirectCallRecord>& records) {
    std::map<guest_ea, std::set<IndirectSignatureKey>> signatures;
    for (const IndirectCallRecord& rec : records) {
        if (!rec.has_abs_target) continue;
        // S2c-r2: a resolved target (or an explicit multi-candidate result) no
        // longer participates in the fallback same-slot conflict rule.
        if (rec.target_resolution == TargetResolution::Import ||
            rec.target_resolution == TargetResolution::GroupFunction ||
            rec.target_resolution == TargetResolution::CodeOutsideGroups ||
            rec.target_resolution == TargetResolution::MultipleCandidates) {
            continue;
        }
        signatures[rec.target_ea].insert(IndirectSignatureKey{
            rec.ecx, rec.edx, rec.eax, rec.ebx, rec.esi, rec.edi,
            rec.stack_args});
    }
    std::vector<guest_ea> slots;
    for (const auto& [slot, set] : signatures) {
        if (set.size() > 1) slots.push_back(slot);
    }
    return slots;
}

}  // namespace body_emit_driver
