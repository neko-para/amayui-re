// age-engine · 宿主字体 face 选择器（照搬 emulator-lift `host/font_face.h`）。
//
// `Host` = 宿主主字体（Amayui CN，GDI / 游戏文本的现状路径）；
// `Std`  = 可选的 UI / 插件标准字体（未配置或不可用时 FontEngine 退回 Host）。
#pragma once

#include <cstdint>

namespace age::runtime {

enum class FontFace : std::uint8_t {
    Host = 0,
    Std = 1,
    Jp = Std,
};

}  // namespace age::runtime
