// emulator-lift · **脚本期影子表（emit）** 的 pure 夹具（CTest `render/emit`）
//
// ★ 判据（红了意味着什么）：
//   ① `render/emit/draw`：`0x1fb` 的 8 个求值操作数 → 元素字段（key / texture / src / dst /
//      script / pos / textureGen / source）逐项正确；同一 key 后写覆盖先写。
//   ② `render/emit/detach`：`0x1f7` 的 `个数 ≤ 1` 删单键、`> 1` 删左闭右开区间；不碰别键。
//   ③ `render/emit/clear`：`0x1f6` 清空影子表 + `epoch++`（纹理索引不动）。
//   ④ `render/emit/number-strip`：`0x23b` 只做区间删除（`[start, start+digits)`），不展开数字项。
//   ⑤ `render/emit/operands`：操作数没解析出来（bit 清 0）⇒ **一个字段都不改**（⛔ 不编 0）。
//   ⑥ `render/emit/texture-bind`：`0x1f8/0x1f9/0x249` 的来源种类 / 代 + `0x1fa` / `0x23d` 释放。
//
// ★ 夹具形状：直接驱动 `RenderElementSource::applyOpcode`（不装 hook / 不建窗口 / 不读 guest）。
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "win32-obj/render_element_source.h"

namespace {

constexpr std::uint32_t kAll8 = 0xFFu;
constexpr std::uint32_t kAll7 = 0x7Fu;
constexpr std::uint32_t kAll4 = 0x0Fu;
constexpr std::uint32_t kAll3 = 0x07u;
constexpr std::uint32_t kAll2 = 0x03u;
constexpr std::uint32_t kAll1 = 0x01u;

bool emit(lift::RenderElementSource& src, std::uint32_t opcode, std::vector<std::uint32_t> ops,
          std::uint32_t ok, std::uint32_t script_id = 0x11u, const char* script = "DRAWOBJ.BIN",
          std::uint32_t pos = 0xBA8u) {
    return src.applyOpcode(opcode, ops, ok, script_id, script, pos);
}

void caseDraw() {
    lift_test::g_current_case = "render/emit/draw";
    lift::RenderElementSource src;
    // 纹理槽 105 先绑成 file 7（0x1f9：{文件号, 纹理 id, 颜色键}）。
    LIFT_CHECK(emit(src, 0x1f9u, {7u, 105u, 0u}, kAll3));
    const auto* binding = src.textureBinding(105u);
    LIFT_CHECK(binding != nullptr);
    if (binding == nullptr) return;
    LIFT_CHECK(binding->active);
    LIFT_CHECK_EQ_U32(binding->generation, 1u);
    LIFT_CHECK(binding->source.present);
    LIFT_CHECK_EQ_U32(binding->source.kind, 2u);  // file
    LIFT_CHECK_EQ_U32(binding->source.id, 7u);

    // 0x1fb：{key=0x3A9C, tex=105, srcL=0, srcT=0, srcW=100, srcH=100, x=799, y=74}
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Cu, 105u, 0u, 0u, 100u, 100u, 799u, 74u}, kAll8));
    const auto* el = src.element(0x3A9C);
    LIFT_CHECK(el != nullptr);
    if (el == nullptr) return;
    LIFT_CHECK(el->kind == lift::ui::UiRenderKind::Sprite);
    LIFT_CHECK(el->table == lift::ui::UiRenderTable::DrawItem);
    LIFT_CHECK_EQ_U32(el->opcode, 0x1fbu);
    LIFT_CHECK_EQ_U32(el->script_id, 0x11u);
    LIFT_CHECK(el->script == "DRAWOBJ.BIN");
    LIFT_CHECK_EQ_U32(el->pos, 0xBA8u);
    LIFT_CHECK(el->has_texture);
    LIFT_CHECK_EQ_U32(el->texture_id, 105u);
    LIFT_CHECK_EQ_U32(el->texture_gen, 1u);
    LIFT_CHECK(el->source.present);
    LIFT_CHECK_EQ_U32(el->source.kind, 2u);
    LIFT_CHECK_EQ_U32(el->source.id, 7u);
    LIFT_CHECK_EQ_I64(el->src.x, 0);
    LIFT_CHECK_EQ_I64(el->src.y, 0);
    LIFT_CHECK_EQ_I64(el->src.w, 100);
    LIFT_CHECK_EQ_I64(el->src.h, 100);
    LIFT_CHECK_EQ_I64(el->dst_x, 799);
    LIFT_CHECK_EQ_I64(el->dst_y, 74);
    LIFT_CHECK_EQ_I64(el->width, 100);
    LIFT_CHECK_EQ_I64(el->height, 100);

    // 同一 key 后写覆盖先写（src / pos 都换）。
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Cu, 105u, 10u, 20u, 30u, 40u, 5u, 6u}, kAll8, 0x22u,
                    "FIELD.BIN", 0x123u));
    el = src.element(0x3A9C);
    LIFT_CHECK(el != nullptr);
    if (el != nullptr) {
        LIFT_CHECK_EQ_I64(el->src.x, 10);
        LIFT_CHECK_EQ_I64(el->src.w, 30);
        LIFT_CHECK_EQ_I64(el->dst_x, 5);
        LIFT_CHECK_EQ_U32(el->pos, 0x123u);
        LIFT_CHECK(el->script == "FIELD.BIN");
    }
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.elements().size()), 1);
}

void caseDetach() {
    lift_test::g_current_case = "render/emit/detach";
    lift::RenderElementSource src;
    for (std::uint32_t key = 100; key < 110; ++key) {
        LIFT_CHECK(emit(src, 0x1fbu, {key, 1u, 0u, 0u, 10u, 10u, 0u, 0u}, kAll8));
    }
    // 个数 ≤ 1 ⇒ 单键。
    LIFT_CHECK(emit(src, 0x1f7u, {100u, 1u}, kAll2));
    LIFT_CHECK(src.element(100) == nullptr);
    LIFT_CHECK(src.element(101) != nullptr);
    // 个数 > 1 ⇒ [102, 105)。
    LIFT_CHECK(emit(src, 0x1f7u, {102u, 3u}, kAll2));
    LIFT_CHECK(src.element(101) != nullptr);
    LIFT_CHECK(src.element(102) == nullptr);
    LIFT_CHECK(src.element(104) == nullptr);
    LIFT_CHECK(src.element(105) != nullptr);
    LIFT_CHECK(src.element(109) != nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.elements().size()), 6);
}

void caseClear() {
    lift_test::g_current_case = "render/emit/clear";
    lift::RenderElementSource src;
    LIFT_CHECK(emit(src, 0x1fbu, {1u, 1u, 0u, 0u, 1u, 1u, 0u, 0u}, kAll8));
    LIFT_CHECK(emit(src, 0x1fbu, {2u, 1u, 0u, 0u, 1u, 1u, 0u, 0u}, kAll8));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.epoch()), 0);
    LIFT_CHECK(emit(src, 0x1f6u, {}, 0u));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.elements().size()), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.epoch()), 1);
    // 纹理索引不清（0x1f6 只清场景对象表）。
    // 新元素的 epoch = 新代。
    LIFT_CHECK(emit(src, 0x1fbu, {3u, 1u, 0u, 0u, 1u, 1u, 0u, 0u}, kAll8));
    const auto* el = src.element(3);
    LIFT_CHECK(el != nullptr && el->epoch == 1);
}

void caseNumberStrip() {
    lift_test::g_current_case = "render/emit/number-strip";
    lift::RenderElementSource src;
    for (std::uint32_t key = 0x200; key < 0x210; ++key) {
        LIFT_CHECK(emit(src, 0x1fbu, {key, 1u, 0u, 0u, 10u, 10u, 0u, 0u}, kAll8));
    }
    // 0x23b：{startKey, cg, value, x, y, digits, flags}；digits = 4 ⇒ 删 [0x202, 0x206)。
    LIFT_CHECK(emit(src, 0x23bu, {0x202u, 0u, 1234u, 10u, 20u, 4u, 0u}, kAll7));
    LIFT_CHECK(src.element(0x201) != nullptr);
    LIFT_CHECK(src.element(0x202) == nullptr);
    LIFT_CHECK(src.element(0x205) == nullptr);
    LIFT_CHECK(src.element(0x206) != nullptr);
    // digits = 0 ⇒ 不删。
    LIFT_CHECK(emit(src, 0x23bu, {0x206u, 0u, 0u, 0u, 0u, 0u, 0u}, kAll7));
    LIFT_CHECK(src.element(0x206) != nullptr);
    // 操作数没解析出来（缺第 6 位）⇒ 不删、返回 false。
    LIFT_CHECK(!emit(src, 0x23bu, {0x206u, 0u, 0u, 0u, 0u, 0u, 0u}, kAll2));
    LIFT_CHECK(src.element(0x206) != nullptr);
}

void caseOperands() {
    lift_test::g_current_case = "render/emit/operands";
    lift::RenderElementSource src;
    // 0x1fb 缺第 8 个操作数 ⇒ 不建元素。
    LIFT_CHECK(!emit(src, 0x1fbu, {1u, 1u, 0u, 0u, 10u, 10u, 0u, 0u}, 0x7Fu));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.elements().size()), 0);
    // 0x1f9 缺第 2 个 ⇒ 不绑定。
    LIFT_CHECK(!emit(src, 0x1f9u, {7u, 105u, 0u}, 0x01u));
    LIFT_CHECK(src.textureBinding(105u) == nullptr);
}

void caseTextureBind() {
    lift_test::g_current_case = "render/emit/texture-bind";
    lift::RenderElementSource src;
    // 0x1f8 空白创建（没有来源）。
    LIFT_CHECK(emit(src, 0x1f8u, {10u, 32u, 32u, 0u}, kAll4));
    const auto* b = src.textureBinding(10u);
    LIFT_CHECK(b != nullptr);
    if (b != nullptr) {
        LIFT_CHECK_EQ_U32(b->generation, 1u);
        LIFT_CHECK(!b->source.present);
    }
    // 0x249 ALF entry 5 → 槽 11。
    LIFT_CHECK(emit(src, 0x249u, {5u, 11u, 0u}, kAll3));
    b = src.textureBinding(11u);
    LIFT_CHECK(b != nullptr);
    if (b != nullptr) {
        LIFT_CHECK(b->source.present);
        LIFT_CHECK_EQ_U32(b->source.kind, 1u);  // alf
        LIFT_CHECK_EQ_U32(b->source.id, 5u);
    }
    // 重绑同一槽 ⇒ gen+1、来源换新。
    LIFT_CHECK(emit(src, 0x1f9u, {9u, 11u, 0u}, kAll3));
    b = src.textureBinding(11u);
    LIFT_CHECK(b != nullptr);
    if (b != nullptr) {
        LIFT_CHECK_EQ_U32(b->generation, 2u);
        LIFT_CHECK_EQ_U32(b->source.kind, 2u);
        LIFT_CHECK_EQ_U32(b->source.id, 9u);
    }
    // 0x1fa 释放槽 10；槽 11 不动。
    LIFT_CHECK(emit(src, 0x1fau, {10u}, kAll1));
    LIFT_CHECK(src.textureBinding(10u) == nullptr);
    LIFT_CHECK(src.textureBinding(11u) != nullptr);
    // 0x23d 释放 42..999，且 epoch++；槽 11 不动。
    LIFT_CHECK(emit(src, 0x1f9u, {9u, 77u, 0u}, kAll3));
    LIFT_CHECK(src.textureBinding(77u) != nullptr);
    const std::uint64_t epoch_before = src.epoch();
    LIFT_CHECK(emit(src, 0x23du, {}, 0u));
    LIFT_CHECK(src.textureBinding(77u) == nullptr);
    LIFT_CHECK(src.textureBinding(11u) != nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(src.epoch()),
                      static_cast<std::int64_t>(epoch_before + 1u));
}

}  // namespace

int main() {
    caseDraw();
    caseDetach();
    caseClear();
    caseNumberStrip();
    caseOperands();
    caseTextureBind();
    return lift_test::finish("render/emit");
}
