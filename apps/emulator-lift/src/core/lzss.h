// emulator-lift · S4IC / LZSS 解压（纯函数，**宿主 helper**）
//
// ★ 算法逐字照 guest `sub_436A80` 的 `.lst`：N=4096（环形字典）、F=18、初始 r=4078、
//   length = 低半字节 + 3；`comp_size == out_size` 直通（未压缩存储）。
// ★ 只为**读 S4 归档目录**这类纯解码任务保留：测试侧（`tests/gdi_font_fallback.cpp` /
//   `tests/mpeg1_layer1.cpp`）复用这一份生产实现，⛔ 不各写一份算法。
// ★ 它**不是** native override：没有 EA 表、不读写 `X86` / `GuestMemory`、不参与 guest 执行。
//   native override 整套机制已于 2026-12-04 按用户裁决整体删除。
//
// ★ 返回 false = **输入提前耗尽**（压缩流被截断 / `comp_size` 给错）。`out_size == 0` ⇒ true。
#pragma once

#include <cstdint>

namespace lift {

// `ring` 由调用方提供（4096 B），函数内清零并作为环形字典使用。
// `src` / `dst` / `ring` 任一为 nullptr ⇒ false。
bool lzssDecode(const std::uint8_t* src, std::uint32_t comp_size, std::uint8_t* dst, std::uint32_t out_size,
                std::uint8_t ring[4096]);

}  // namespace lift
