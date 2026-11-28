// emulator-lift · 主 face 选择器（**宿主字体模型**的极小一部分）
//
// ★ 为什么单独一个头：`Element`（`ui/element.h`）要能声明"这条文本用哪个主 face"，而
//   `ui/` 层不想为了一个枚举把整个 `runtime/font.h`（FreeType 桥 / GDI 常量 / 句柄表）拉进来。
//   本头**零依赖**（只要 `<cstdint>`）⇒ `ui/element.h` 与 `runtime/font.h` 都能 include。
//
// ★ 语义（用户口径 2026-11-28）：**UI 默认标准字体**，Amayui CN 只服务游戏文本。
//   · `Std`  = 标准字体（`--std-font <绝对路径>` / `LIFT_STD_FONT_PATH` / 系统中日字体）：
//     插件 `ctx.draw.*` 与经典 `ui.text` / `ui.measure` 的**缺省** face；
//     未配置 / 文件坏了 ⇒ **退回 `Host`**（同字宽、不崩）。
//   · `Host` = 宿主主 face（Amayui CN）：GDI / 游戏文本路径**恒**用它，以及显式
//     `style.font:"host"` 的插件文本。
//   · `Jp`   = `Std` 的**旧名别名**（保留以免一次性打断已有调用 / 已有插件写 `font:"jp"`）。
//   ⛔ 不是"按 lfFaceName 路由"：face 只在调用方**显式**选择时生效；GDI 缺省恒 `Host`。
#pragma once

#include <cstdint>

namespace lift {

enum class FontFace : std::uint8_t {
    Host = 0,
    Std = 1,
    Jp = Std,  // 兼容别名：旧名 `Jp` 与 `Std` 是同一个选择器（同一个缓存键 / 同一份 face）
};

}  // namespace lift
