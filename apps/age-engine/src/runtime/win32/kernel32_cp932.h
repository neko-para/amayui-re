#pragma once

// 共享 CP932 解码原语（实现与码表在 kernel32_locale_misc.cpp，唯一一份）。
// 供 gdi32 的 A 版 API（uChar / 文本字节）与 user32 对话框文本复用。

#include <cstdint>
#include <string>
#include <string_view>

namespace age::runtime::win32::kernel32 {

// A 版 API 的 `uChar`（CP932 单字节 ≤0xFF 或 `(lead<<8)|trail`）→ Unicode 码位。
// 非法序列按 lift 的兜底口径原样返回 uchar（调用方会进 .notdef，不崩）。
std::uint32_t cp932_uchar_to_unicode(std::uint32_t uchar);

// CP932 字节串 → UTF-8（非法序列输出 U+FFFD）。只用于宿主显示 / 诊断文本。
std::string cp932_text_to_utf8(std::string_view bytes);

}  // namespace age::runtime::win32::kernel32
