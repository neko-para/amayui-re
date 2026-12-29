#pragma once

// 共享 CP932 解码原语（实现与码表在 kernel32_locale_misc.cpp，唯一一份）。
// 供 gdi32 的 A 版 API（uChar / 文本字节）、user32 对话框文本及所有 -A 路径
// shim 复用（CP932 → UTF-8 → std::u8string → std::filesystem::path）。

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace age::runtime::win32::kernel32 {

// A 版 API 的 `uChar`（CP932 单字节 ≤0xFF 或 `(lead<<8)|trail`）→ Unicode 码位。
// 非法序列按 lift 的兜底口径原样返回 uchar（调用方会进 .notdef，不崩）。
std::uint32_t cp932_uchar_to_unicode(std::uint32_t uchar);

// CP932 字节串 → UTF-8（非法序列输出 U+FFFD）。用于宿主显示 / 诊断文本
// 以及 -A 路径 shim 在按 `/` / `\` 归一化之前的解码。
std::string cp932_text_to_utf8(std::string_view bytes);

// UTF-8 字节串 → CP932（非法序列或无法映射字符替换为 '?'）。
// 用于 FindFirstFileA / FindNextFileA 写回 WIN32_FIND_DATAA.cFileName 等 -A 输出。
std::string utf8_text_to_cp932(std::string_view utf8);

// UTF-8 字节串 → std::filesystem::path（经 std::u8string，避免宿主 CP_ACP）。
inline std::filesystem::path fs_path_from_utf8(std::string_view utf8) {
    return std::filesystem::path{std::u8string(
        reinterpret_cast<const char8_t*>(utf8.data()), utf8.size())};
}

// CP932 字节串 → UTF-8 → std::filesystem::path（经 std::u8string）。
inline std::filesystem::path fs_path_from_cp932(std::string_view bytes) {
    return fs_path_from_utf8(cp932_text_to_utf8(bytes));
}

}  // namespace age::runtime::win32::kernel32
