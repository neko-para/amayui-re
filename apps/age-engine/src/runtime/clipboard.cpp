// age-engine · 系统剪贴板实现（唯一 include SDL_clipboard.h 的 TU）。
#include "clipboard.h"

#include <SDL3/SDL_clipboard.h>

namespace age::runtime {

bool setSystemClipboard(std::string_view text, std::string* err) {
    // SDL 要 NUL 结尾 ⇒ 必须有一次拷贝。
    const std::string owned(text);
    if (SDL_SetClipboardText(owned.c_str())) return true;
    if (err != nullptr) {
        *err = std::string("SDL_SetClipboardText: ") + SDL_GetError();
    }
    return false;
}

bool getSystemClipboard(std::string* text, std::string* err) {
    if (text == nullptr) {
        if (err != nullptr) *err = "SDL_GetClipboardText: null output";
        return false;
    }
    char* raw = SDL_GetClipboardText();
    if (raw == nullptr) {
        if (err != nullptr) {
            *err = std::string("SDL_GetClipboardText: ") + SDL_GetError();
        }
        return false;
    }
    text->assign(raw);
    SDL_free(raw);
    return true;
}

}  // namespace age::runtime
