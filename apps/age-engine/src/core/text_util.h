// Generic, dependency-free text, byte-reading, parsing and error helpers.
#pragma once

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::util {

inline u32 read_u32_le(const u8* p) noexcept {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

inline std::string_view trim_ascii(std::string_view view) noexcept {
    while (!view.empty()) {
        const unsigned char ch = static_cast<unsigned char>(view.front());
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') break;
        view.remove_prefix(1);
    }
    while (!view.empty()) {
        const unsigned char ch = static_cast<unsigned char>(view.back());
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') break;
        view.remove_suffix(1);
    }
    return view;
}

inline std::string_view trim_cr(std::string_view line) noexcept {
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

inline std::string_view strip_utf8_bom(std::string_view text) noexcept {
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    return text;
}

inline std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> cols;
    std::size_t pos = 0;
    while (true) {
        const std::size_t tab = line.find('\t', pos);
        if (tab == std::string_view::npos) {
            cols.push_back(line.substr(pos));
            break;
        }
        cols.push_back(line.substr(pos, tab - pos));
        pos = tab + 1;
    }
    return cols;
}

inline std::string sanitize_tsv_field(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (c == '\t' || c == '\n' || c == '\r') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

inline void replace_all(std::string& text, std::string_view needle,
                        std::string_view value) {
    if (needle.empty()) return;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        text.replace(pos, needle.size(), value);
        pos += value.size();
    }
}

inline bool parse_hex_u32(std::string_view text, u32& out) noexcept {
    if (text.size() >= 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
        text.remove_prefix(2);
    }
    if (text.empty()) {
        return false;
    }
    u32 val = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 16);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = val;
    return true;
}

inline bool parse_i32(std::string_view text, std::int32_t& out) noexcept {
    if (text.empty()) {
        return false;
    }
    std::int32_t val = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 10);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = val;
    return true;
}

inline bool parse_u8(std::string_view text, u8& out) noexcept {
    u32 val = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 10);
    if (ec != std::errc{} || ptr != end || val > 255u) {
        return false;
    }
    out = static_cast<u8>(val);
    return true;
}

inline bool parse_bool_text(std::string_view text, bool* out) noexcept {
    const std::string_view trimmed = trim_ascii(text);
    std::string s(trimmed);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (s == "1" || s == "true" || s == "yes" || s == "y") {
        *out = true;
        return true;
    }
    if (s == "0" || s == "false" || s == "no" || s == "n") {
        *out = false;
        return true;
    }
    return false;
}

inline bool read_file_text(const std::string& path, std::string& out, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "failed to open file: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

inline bool fail(std::string* error, const std::string& message) {
    if (error != nullptr) *error = message;
    return false;
}

}  // namespace age::engine::util
