// emulator-lift · **Present 期 join**（纯函数；`render_element_source` 的唯一 join 实现）
//
// ★ 输入：脚本期影子表的元素 + 本 Present 的 sprite facts + 宿主纹理索引的**当前一代**快照。
//   输出：元素的 `present`（最终屏幕矩形 / 源矩形 / srcDelta / parts）与 facts 的
//   `texture_id` / `element_key` 回填。
//
// ★ 关联键**不是** Engine 偏移：
//   1. `serial → 纹理槽 id`（宿主 `TextureInfo::serial`，由 `textureCreate` 观察者 + 绑定 opcode 的
//      `on_dispatch` 窗口建立）；
//   2. 同一纹理内 facts 的提交序 = 元素 key 升序（spec `CORE-SCENE-DRAW-ORDER`）；
//   3. 分块覆盖（分割纹理 一个 draw 拆成 1..N 条 sprite）用该纹理 part 的最大宽/高推。
//
// ★ 本文件**只做纯计算**：不读 guest、不碰 SDL / D3D、不跑 JS。夹具直接喂假元素 / 假 facts。
#pragma once

#include <cstdint>
#include <vector>

#include "host/render_types.h"

namespace lift {

// 宿主纹理索引在**本 Present** 的一代快照（source 从 TextureIndex 拍平给 join）。
struct RenderTextureBinding {
    std::uint32_t id = 0;          // 运行期纹理槽（0x1f8/0x1f9/0x1fb/0x249 的纹理 id）
    std::uint32_t generation = 0;  // 该槽的绑定代号（重绑 +1）
    std::uint32_t page_w = 0;      // 分块边长 = 该代 parts 的最大宽（0 = 不分块）
    std::uint32_t page_h = 0;
    ui::UiRenderTextureSource source{};
    std::vector<std::uint32_t> serials;  // 该代创建的纹理 serial
};

struct RenderTextureSnapshot {
    std::vector<RenderTextureBinding> bindings;
};

struct RenderJoinResult {
    std::uint32_t unmatched = 0;  // 没有关联到元素的 facts 数
};

// 原地写 `elements[].present` / `elements[].join`，并产出回填过的 facts。
// ★ `geometry` 只用于**屏幕坐标换算**（source 后缓冲像素 → UI 参考系）；src 矩形不换算
//   （它是纹理像素，`srcDelta` 因此保持精确）。`source_w/h == 0` ⇒ 不换算。
void joinRenderFrame(const RenderTextureSnapshot& textures, const ui::UiRenderGeometry& geometry,
                     std::uint64_t frame, std::vector<ui::UiRenderElement>* elements,
                     const std::vector<ui::UiRenderFact>& facts,
                     std::vector<ui::UiRenderFact>* out_facts, RenderJoinResult* result);

}  // namespace lift
