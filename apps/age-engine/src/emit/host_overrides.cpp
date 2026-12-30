#include "emit/host_overrides.h"
#include "analysis/emit_util.h"
#include "core/text_util.h"

#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>

namespace age::engine::codegen::emit {
namespace {

using util::fail;

}  // namespace

bool parse_host_overrides(std::string_view text, HostBodyOverrides* out,
                          std::string* error) {
    if (out == nullptr) return fail(error, "host overrides output is null");
    text = util::strip_utf8_bom(text);
    HostBodyOverrides parsed;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        const bool last = end == std::string_view::npos;
        if (last) end = text.size();
        ++line_number;
        std::string_view line = util::trim_cr(text.substr(begin, end - begin));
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
        if (!util::parse_hex_u32(fields[1], entry.ea) || entry.ea == 0) {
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
                                   detail::format_ea_upper(entry.ea));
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
    result.definition = "// host-implemented: " + detail::format_ea_upper(entry.ea) + " " +
                        util::sanitize_tsv_field(entry.reason) + " - " +
                        util::sanitize_tsv_field(entry.note) + "\n";
    result.detail = entry.note;
    return result;
}

bool validate_host_override_abi(const HostBodyOverride& entry,
                                const abi::BodyAbiResolution& resolution,
                                std::string* error) {
    if (resolution.generated) return true;
    return fail(error,
                "host override " + detail::format_ea_upper(entry.ea) +
                    " has no generated ABI; provide a confirmed ABI in "
                    "manual-overrides.tsv (GROUP/MEMBER plus RET/RETEA)");
}

}  // namespace age::engine::codegen::emit
