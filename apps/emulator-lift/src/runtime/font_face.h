// emulator-lift · 主 face 选择器（**宿主字体模型**的极小一部分）
//
// ★ 为什么单独一个头：`Element`（`ui/element.h`）要能声明"这条文本用哪个主 face"，而
//   `ui/` 层不想为了一个枚举把整个 `runtime/font.h`（FreeType 桥 / GDI 常量 / 句柄表）拉进来。
//   本头**零依赖**（只要 `<cstdint>`）⇒ `ui/element.h` 与 `runtime/font.h` 都能 include。
//
// ★ 语义：
//   · `Host` = 宿主主 face（Amayui CN；GDI 路径 / HUD / 缺省文本**恒**用它）；
//   · `Jp`   = 第二主 face（`--jp-font <绝对路径>`；只给插件绘制面 `ctx.draw.*` 的 `style.font:"jp"`）。
//   ⛔ 不是"按 lfFaceName 路由"：`Jp` 只在调用方**显式**选择时生效；缺省永远是 `Host`。
//   ⇒ 不传 `--jp-font` / 不写 `font` 时，路径、缓存与基线补偿与改动前逐字节相同。
#pragma once

#include <cstdint>

namespace lift {

enum class FontFace : std::uint8_t {
    Host = 0,
    Jp = 1,
};

}  // namespace lift
