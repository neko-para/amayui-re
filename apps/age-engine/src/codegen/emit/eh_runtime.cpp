#include "codegen/emit/eh_runtime.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>

namespace age::engine::codegen::emit {
namespace {

std::string hex_ea(guest_ea value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

bool fail(std::string* error, const std::string& message) {
    if (error != nullptr) *error = message;
    return false;
}

constexpr const char* kEhClasses[] = {
    "seh_prolog_helper", "seh_epilog_helper", "eh_prolog_helper",
    "eh_epilog_helper",   "seh_unwind_helper", "eh_unwind_helper",
    "cxx_handler",        "exception_ptr",     "alloca_probe",
    "seh_misc",           "epilog_fragment",   "continuation_thunk",
    "label_chunk",        "continuation_stub", "throw_trigger",
};

// Strict 0x%08X: exactly ten characters, lowercase 0x prefix, eight uppercase
// hex digits, non-zero.
bool parse_eh_ea(std::string_view text, guest_ea* out) {
    if (text.size() != 10 || text[0] != '0' || text[1] != 'x') return false;
    std::uint64_t value = 0;
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char ch = text[i];
        unsigned digit = 0;
        if (ch >= '0' && ch <= '9') {
            digit = static_cast<unsigned>(ch - '0');
        } else if (ch >= 'A' && ch <= 'F') {
            digit = static_cast<unsigned>(ch - 'A' + 10);
        } else {
            return false;
        }
        value = value * 16u + digit;
    }
    if (value == 0) return false;
    *out = static_cast<guest_ea>(value);
    return true;
}

bool is_valid_class(std::string_view name) {
    for (const char* known : kEhClasses) {
        if (name == known) return true;
    }
    return false;
}

bool parse_disposition(std::string_view name, EhDisposition* out) {
    if (name == "host_override") {
        *out = EhDisposition::HostOverride;
        return true;
    }
    if (name == "not_generated") {
        *out = EhDisposition::NotGenerated;
        return true;
    }
    return false;
}

}  // namespace

const EhRuntimeEntry* EhRuntimePlan::find(guest_ea ea) const {
    const auto it = std::lower_bound(
        entries.begin(), entries.end(), ea,
        [](const EhRuntimeEntry& entry, guest_ea value) {
            return entry.ea < value;
        });
    if (it == entries.end() || it->ea != ea) return nullptr;
    return &*it;
}

bool is_eh_runtime_class(std::string_view name) {
    return is_valid_class(name);
}

bool is_eh_runtime_disposition(std::string_view name) {
    EhDisposition disposition;
    return parse_disposition(name, &disposition);
}

const char* eh_disposition_name(EhDisposition disposition) {
    switch (disposition) {
        case EhDisposition::HostOverride: return "host_override";
        case EhDisposition::NotGenerated: return "not_generated";
    }
    return "host_override";
}

EhTarget eh_target_for_disposition(EhDisposition disposition) {
    switch (disposition) {
        case EhDisposition::HostOverride: return EhTarget::AbortTrigger;
        case EhDisposition::NotGenerated: return EhTarget::Forbidden;
    }
    return EhTarget::None;
}

bool parse_eh_runtime(std::string_view text, EhRuntimePlan* out,
                      std::string* error) {
    if (out == nullptr) return fail(error, "eh-runtime output is null");
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    EhRuntimePlan parsed;
    std::size_t line_number = 0;
    bool first_content = true;
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        const bool last = end == std::string_view::npos;
        if (last) end = text.size();
        ++line_number;
        std::string_view line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.find('\r') != std::string_view::npos) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": contains a bare CR");
        }
        if (line.empty() || line.front() == '#') {
            if (last) break;
            begin = end + 1;
            continue;
        }
        std::array<std::string_view, 5> fields{};
        std::size_t field_count = 0;
        std::size_t field_begin = 0;
        while (true) {
            const std::size_t tab = line.find('\t', field_begin);
            const std::string_view field =
                line.substr(field_begin, (tab == std::string_view::npos
                                              ? line.size()
                                              : tab) -
                                             field_begin);
            if (field_count < fields.size()) {
                fields[field_count] = field;
            }
            ++field_count;
            if (tab == std::string_view::npos) break;
            field_begin = tab + 1;
        }
        if (field_count != fields.size()) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": expected 5 tab-separated fields "
                                   "(EH, ea, class, disposition, note), got " +
                                   std::to_string(field_count));
        }
        if (first_content && fields[0] == "EH" && fields[1] == "ea" &&
            fields[2] == "class" && fields[3] == "disposition" &&
            fields[4] == "note") {
            // Optional exact header on the first non-comment line.
            first_content = false;
            if (last) break;
            begin = end + 1;
            continue;
        }
        first_content = false;
        if (fields[0] != "EH") {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": unknown record type '" +
                                   std::string(fields[0]) + "'");
        }
        EhRuntimeEntry entry;
        if (!parse_eh_ea(fields[1], &entry.ea)) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": invalid EA '" +
                                   std::string(fields[1]) +
                                   "' (expected 0x%08X, 32-bit, non-zero)");
        }
        if (!is_valid_class(fields[2])) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": unknown class '" +
                                   std::string(fields[2]) + "'");
        }
        if (!parse_disposition(fields[3], &entry.disposition)) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": unknown disposition '" +
                                   std::string(fields[3]) +
                                   "' (expected host_override or "
                                   "not_generated)");
        }
        if (fields[4].empty()) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": empty note");
        }
        entry.eh_class = std::string(fields[2]);
        entry.note = std::string(fields[4]);
        if (parsed.find(entry.ea) != nullptr) {
            return fail(error, "eh-runtime line " +
                                   std::to_string(line_number) +
                                   ": duplicate EA " +
                                   hex_ea(entry.ea));
        }
        parsed.entries.push_back(std::move(entry));
        if (last) break;
        begin = end + 1;
    }
    std::sort(parsed.entries.begin(), parsed.entries.end(),
              [](const EhRuntimeEntry& a, const EhRuntimeEntry& b) {
                  return a.ea < b.ea;
              });
    *out = std::move(parsed);
    return true;
}

bool load_eh_runtime_file(const std::string& path, EhRuntimePlan* out,
                          std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return fail(error, "cannot open eh-runtime file: " + path);
    }
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) {
        return fail(error, "failed while reading eh-runtime file: " + path);
    }
    std::string local_error;
    if (!parse_eh_runtime(text, out, &local_error)) {
        return fail(error, path + ": " + local_error);
    }
    return true;
}

bool validate_eh_runtime_plan(const EhRuntimePlan& plan,
                              const EhRuntimeCrossCheck& cross,
                              std::string* error) {
    if (plan.entries.empty()) {
        return fail(error,
                    "eh-runtime plan is empty (eh-runtime.tsv has no EH "
                    "entries); refusing to silently disable the EH rules");
    }
    const std::set<guest_ea> group_set(cross.group_eas.begin(),
                                       cross.group_eas.end());
    for (const EhRuntimeEntry& entry : plan.entries) {
        if (group_set.count(entry.ea) == 0) {
            return fail(error, "eh-runtime EA " + hex_ea(entry.ea) +
                                   " is not present in the input group "
                                   "table");
        }
        const bool has_host =
            cross.host_overrides != nullptr &&
            cross.host_overrides->entries.count(entry.ea) != 0;
        if (entry.disposition == EhDisposition::HostOverride) {
            if (!has_host) {
                return fail(error, "eh-runtime host_override EA " +
                                       hex_ea(entry.ea) +
                                       " has no HOST record in "
                                       "host-overrides.tsv");
            }
            const std::string& reason =
                cross.host_overrides->entries.at(entry.ea).reason;
            if (reason != "crt_eh_runtime") {
                return fail(error, "eh-runtime host_override EA " +
                                       hex_ea(entry.ea) +
                                       " has HOST reason '" + reason +
                                       "', expected crt_eh_runtime");
            }
        } else {
            if (has_host) {
                return fail(error, "eh-runtime not_generated EA " +
                                       hex_ea(entry.ea) +
                                       " must not have a HOST record in "
                                       "host-overrides.tsv");
            }
        }
        if (cross.manual_overrides != nullptr &&
            cross.manual_overrides->denied.count(entry.ea) != 0) {
            const auto denied = cross.manual_overrides->denied.find(entry.ea);
            return fail(error, "eh-runtime EA " + hex_ea(entry.ea) +
                                   " conflicts with manual DENY (" +
                                   denied->second + ")");
        }
    }
    if (cross.host_overrides != nullptr) {
        for (const auto& [ea, host] : cross.host_overrides->entries) {
            if (host.reason != "crt_eh_runtime") continue;
            const EhRuntimeEntry* entry = plan.find(ea);
            if (entry == nullptr) {
                return fail(error, "HOST crt_eh_runtime EA " + hex_ea(ea) +
                                       " is not present in eh-runtime.tsv");
            }
            if (entry->disposition != EhDisposition::HostOverride) {
                return fail(error, "HOST crt_eh_runtime EA " + hex_ea(ea) +
                                       " must be host_override in "
                                       "eh-runtime.tsv");
            }
        }
    }
    return true;
}

}  // namespace age::engine::codegen::emit
