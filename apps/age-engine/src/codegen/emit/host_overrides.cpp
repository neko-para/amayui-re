#include "codegen/emit/host_overrides.h"

#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>

namespace age::engine::codegen::emit {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32;

std::string hex_ea(guest_ea value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

bool parse_host_ea(std::string_view text, guest_ea* out) {
    if (text.size() > 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
        text.remove_prefix(2);
    }
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (const char ch : text) {
        unsigned digit = 0;
        if (ch >= '0' && ch <= '9') {
            digit = static_cast<unsigned>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            digit = static_cast<unsigned>(ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
            digit = static_cast<unsigned>(ch - 'A' + 10);
        } else {
            return false;
        }
        value = value * 16u + digit;
        if (value >= kAddressSpaceEnd) return false;
    }
    if (value == 0) return false;
    *out = static_cast<guest_ea>(value);
    return true;
}

std::string comment_safe(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(ch == '\t' || ch == '\n' || ch == '\r' ? ' ' : ch);
    }
    return out;
}

bool fail(std::string* error, const std::string& message) {
    if (error != nullptr) *error = message;
    return false;
}

}  // namespace

bool parse_host_overrides(std::string_view text, HostBodyOverrides* out,
                          std::string* error) {
    if (out == nullptr) return fail(error, "host overrides output is null");
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    HostBodyOverrides parsed;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        const bool last = end == std::string_view::npos;
        if (last) end = text.size();
        ++line_number;
        std::string_view line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.find('\r') != std::string_view::npos) {
            return fail(error, "host overrides line " +
                                   std::to_string(line_number) +
                                   ": contains a bare CR");
        }
        if (line.empty() || line.front() == '#') {
            if (last) break;
            begin = end + 1;
            continue;
        }
        std::array<std::string_view, 4> fields{};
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
            return fail(error,
                        "host overrides line " +
                            std::to_string(line_number) + ": expected 4 " +
                            "tab-separated fields (HOST, ea, reason, note), got " +
                            std::to_string(field_count));
        }
        if (fields[0] != "HOST") {
            return fail(error, "host overrides line " +
                                   std::to_string(line_number) +
                                   ": unknown record type '" +
                                   std::string(fields[0]) + "'");
        }
        HostBodyOverride entry;
        if (!parse_host_ea(fields[1], &entry.ea)) {
            return fail(error, "host overrides line " +
                                   std::to_string(line_number) +
                                   ": invalid or zero EA '" +
                                   std::string(fields[1]) + "'");
        }
        if (fields[2].empty()) {
            return fail(error, "host overrides line " +
                                   std::to_string(line_number) +
                                   ": empty reason");
        }
        if (fields[3].empty()) {
            return fail(error, "host overrides line " +
                                   std::to_string(line_number) +
                                   ": empty note");
        }
        entry.reason = std::string(fields[2]);
        entry.note = std::string(fields[3]);
        if (parsed.entries.count(entry.ea) != 0) {
            return fail(error, "host overrides line " +
                                   std::to_string(line_number) +
                                   ": duplicate host override EA " +
                                   hex_ea(entry.ea));
        }
        parsed.entries.emplace(entry.ea, std::move(entry));
        if (last) break;
        begin = end + 1;
    }
    *out = std::move(parsed);
    return true;
}

bool load_host_overrides_file(const std::string& path,
                              HostBodyOverrides* out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return fail(error, "cannot open host overrides file: " + path);
    }
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) {
        return fail(error, "failed while reading host overrides file: " +
                               path);
    }
    std::string local_error;
    if (!parse_host_overrides(text, out, &local_error)) {
        return fail(error, path + ": " + local_error);
    }
    return true;
}

EmitResult make_host_override_result(const HostBodyOverride& entry) {
    EmitResult result;
    result.status = EmitStatus::HostOverride;
    result.definition = "// host-implemented: " + hex_ea(entry.ea) + " " +
                        comment_safe(entry.reason) + " - " +
                        comment_safe(entry.note) + "\n";
    result.detail = entry.note;
    return result;
}

bool validate_host_override_abi(const HostBodyOverride& entry,
                                const abi::BodyAbiResolution& resolution,
                                std::string* error) {
    if (resolution.generated) return true;
    return fail(error,
                "host override " + hex_ea(entry.ea) +
                    " has no generated ABI; provide a confirmed ABI in "
                    "manual-overrides.tsv (GROUP/MEMBER plus RET/RETEA)");
}

}  // namespace age::engine::codegen::emit
