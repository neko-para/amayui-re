// age-engine · 系统剪贴板（SDL-free 声明；唯一 include <SDL3/SDL_clipboard.h>
// 的 TU 是 clipboard.cpp）。
//
// 照搬 emulator-lift `host/clipboard.{h,cpp}` 的口径：写入 / 读取系统剪贴板，
// 失败时把 SDL_GetError() 填进 *err（不静默假装成功）。SDL 文档要求主线程；
// 该模块只提供叶子函数，调用方负责在主线程调用。
#pragma once

#include <string>
#include <string_view>

namespace age::runtime {

// true = 已写入；false = 未写（*err 填 "SDL_SetClipboardText: <error>"）。
bool setSystemClipboard(std::string_view text, std::string* err = nullptr);

// true = 已读取并写入 *text；false = 失败（*err 填
// "SDL_GetClipboardText: <error>"）。空剪贴板 ⇒ 成功且 *text 为空。
bool getSystemClipboard(std::string* text, std::string* err = nullptr);

}  // namespace age::runtime
