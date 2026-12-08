// emulator-lift · **Present 期 join** 的 pure 夹具（CTest `render/join`）
//
// ★ 判据（红了意味着什么）：
//   ① `render/join/single`：一个纹理一条元素 + 一条 fact ⇒ `exact`、screen/src/srcDelta/parts 逐项正确；
//      fact 的 `elementKey` / `textureId` 回填。
//   ② `render/join/divided`：一个 draw 跨两块（`page_w`）⇒ `ordered`、screen 是 bbox、src/srcDelta
//      取**第一条** fact（分块 src 是各自纹理内局部矩形，并集会从 0 开始 —— 这是设计 §4.1.5 的
//      "并集"在实测下要修正的一处）。
//   ③ `render/join/duplicate`：同 serial/src/screen 的连续 fact ⇒ `occurrences` 累加、只算一个 part。
//   ④ `render/join/ordered`：同纹理两条元素 ⇒ 按 key 升序配对、`ordered`。
//   ⑤ `render/join/ambiguous`：chunk 不相邻 ⇒ 只取 1 条、`ambiguous`。
//   ⑥ `render/join/stale`：元素 `texture_gen` 与索引当前代不符 ⇒ `stale`、不消费 fact（unmatched）。
//   ⑦ `render/join/unmatched`：没有 binding 的 serial ⇒ 进 unmatched、不关联。
//   ⑧ `render/join/geometry`：后缓冲 ≠ 1280×720 ⇒ screen 换算到参考系，srcDelta 不变。
//
// ★ 夹具形状：纯值（假元素 / 假 facts / 假纹理快照）；⛔ 不建窗口 / 不读 guest / 不跑 JS。
#include <cstdint>
#include <cstdio>
#include <vector>

#include "check.h"
#include "host/render_join.h"

namespace {

using lift::RenderJoinResult;
using lift::RenderTextureBinding;
using lift::RenderTextureSnapshot;
using lift::ui::UiRenderElement;
using lift::ui::UiRenderFact;
using lift::ui::UiRenderGeometry;
using lift::ui::UiRenderKind;
using lift::ui::UiRenderJoin;
using lift::ui::UiRenderRect;

RenderTextureSnapshot oneTexture(std::uint32_t id, std::uint32_t gen, std::uint32_t page_w,
                                 std::uint32_t page_h, std::vector<std::uint32_t> serials) {
    RenderTextureSnapshot snapshot;
    RenderTextureBinding binding;
    binding.id = id;
    binding.generation = gen;
    binding.page_w = page_w;
    binding.page_h = page_h;
    binding.serials = std::move(serials);
    snapshot.bindings.push_back(std::move(binding));
    return snapshot;
}

UiRenderElement spriteElement(std::int64_t key, std::uint32_t texture_id, std::uint32_t texture_gen) {
    UiRenderElement el;
    el.key = key;
    el.table = lift::ui::UiRenderTable::DrawItem;
    el.kind = UiRenderKind::Sprite;
    el.has_texture = true;
    el.texture_id = texture_id;
    el.texture_gen = texture_gen;
    el.src = UiRenderRect{0, 0, 100, 100};
    return el;
}

UiRenderFact fact(std::uint32_t serial, int x, int y, int w, int h, int sx, int sy, int sw, int sh,
                  std::uint32_t order) {
    UiRenderFact f;
    f.kind = UiRenderKind::Sprite;
    f.texture_serial = serial;
    f.screen = UiRenderRect{x, y, w, h};
    f.src_x = sx;
    f.src_y = sy;
    f.src_w = sw;
    f.src_h = sh;
    f.visible = true;
    f.draw_order = order;
    return f;
}

void join(const RenderTextureSnapshot& textures, const UiRenderGeometry& geom,
          std::vector<UiRenderElement>* elements, const std::vector<UiRenderFact>& facts,
          std::vector<UiRenderFact>* out_facts, RenderJoinResult* result) {
    lift::joinRenderFrame(textures, geom, /*frame=*/7, elements, facts, out_facts, result);
}

// ① 单元素 / 单 fact ⇒ exact
void caseSingle() {
    lift_test::g_current_case = "render/join/single";
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1)};
    std::vector<UiRenderFact> facts{fact(11, 799, 74, 101, 101, 0, 0, 100, 100, 0)};
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    join(oneTexture(105, 1, 100, 100, {11}), UiRenderGeometry{}, &els, facts, &out, &result);
    LIFT_CHECK(els[0].join == UiRenderJoin::Exact);
    LIFT_CHECK(els[0].present.present);
    LIFT_CHECK_EQ_I64(els[0].present.screen.x, 799);
    LIFT_CHECK_EQ_I64(els[0].present.screen.y, 74);
    LIFT_CHECK_EQ_I64(els[0].present.screen.w, 101);
    LIFT_CHECK_EQ_I64(els[0].present.src_w, 100);
    LIFT_CHECK_EQ_I64(els[0].present.src_delta_x, 0);
    LIFT_CHECK_EQ_I64(els[0].present.parts.size(), 1);
    LIFT_CHECK_EQ_I64(els[0].seen_frame, 7);
    LIFT_CHECK_EQ_U32(result.unmatched, 0u);
    LIFT_CHECK(out[0].has_element);
    LIFT_CHECK_EQ_I64(out[0].element_key, 0x3a9c);
    LIFT_CHECK(out[0].has_texture_id);
    LIFT_CHECK_EQ_U32(out[0].texture_id, 105u);
}

// ② 分块 2 条 ⇒ ordered / bbox / srcDelta 取第一条
void caseDivided() {
    lift_test::g_current_case = "render/join/divided";
    // 两条元素共享同一纹理（单元素会被 join 的 B1 分支整包收走，走不到分块覆盖）。
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1), spriteElement(0x3a9d, 105, 1)};
    // 帧窗口 [100,200)，page=128 ⇒ 两块：28 + 72（D3DX -0.5 让屏幕重叠 1 px）。
    std::vector<UiRenderFact> facts{
        fact(11, 800, 74, 29, 101, 100, 0, 28, 100, 0),
        fact(12, 829, 74, 73, 101, 0, 0, 72, 100, 1),
    };
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    join(oneTexture(105, 1, 128, 128, {11, 12}), UiRenderGeometry{}, &els, facts, &out, &result);
    LIFT_CHECK(els[0].join == UiRenderJoin::Ordered);
    LIFT_CHECK(els[0].present.present);
    LIFT_CHECK_EQ_I64(els[0].present.screen.x, 800);
    LIFT_CHECK_EQ_I64(els[0].present.screen.y, 74);
    LIFT_CHECK_EQ_I64(els[0].present.screen.w, 102);
    LIFT_CHECK_EQ_I64(els[0].present.screen.h, 101);
    // ★ 第一条 fact 的 src（100）− base（0）= 动画帧偏移 100 ⇒ srcDeltaX / 100 = 1。
    LIFT_CHECK_EQ_I64(els[0].present.src_x, 100);
    LIFT_CHECK_EQ_I64(els[0].present.src_delta_x, 100);
    LIFT_CHECK_EQ_I64(els[0].present.parts.size(), 2);
    LIFT_CHECK_EQ_I64(els[0].present.parts[1].src_x, 0);
    LIFT_CHECK_EQ_U32(els[0].present.occurrences, 2u);
    LIFT_CHECK_EQ_U32(result.unmatched, 0u);
    LIFT_CHECK_EQ_I64(out[0].element_key, 0x3a9c);
    LIFT_CHECK_EQ_I64(out[1].element_key, 0x3a9c);
}

// ③ 连续重复 fact ⇒ occurrences
void caseDuplicate() {
    lift_test::g_current_case = "render/join/duplicate";
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1)};
    std::vector<UiRenderFact> facts{
        fact(11, 799, 74, 101, 101, 0, 0, 100, 100, 0),
        fact(11, 799, 74, 101, 101, 0, 0, 100, 100, 1),
    };
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    join(oneTexture(105, 1, 128, 128, {11}), UiRenderGeometry{}, &els, facts, &out, &result);
    LIFT_CHECK(els[0].join == UiRenderJoin::Exact);
    LIFT_CHECK_EQ_U32(els[0].present.occurrences, 2u);
    LIFT_CHECK_EQ_I64(els[0].present.parts.size(), 1);
    LIFT_CHECK_EQ_U32(result.unmatched, 0u);
}

// ④ 同纹理两条元素 ⇒ 按键序配对
void caseOrdered() {
    lift_test::g_current_case = "render/join/ordered";
    std::vector<UiRenderElement> els{spriteElement(0x3a9d, 105, 1), spriteElement(0x3a9c, 105, 1)};
    std::vector<UiRenderFact> facts{
        fact(11, 10, 10, 101, 101, 0, 0, 100, 100, 0),
        fact(12, 500, 10, 101, 101, 0, 0, 100, 100, 1),
    };
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    join(oneTexture(105, 1, 128, 128, {11, 12}), UiRenderGeometry{}, &els, facts, &out, &result);
    // els 按 key 升序：0x3a9c 先拿第一条，0x3a9d 拿第二条。
    const UiRenderElement* first = nullptr;
    const UiRenderElement* second = nullptr;
    for (const UiRenderElement& el : els) {
        if (el.key == 0x3a9c) first = &el;
        if (el.key == 0x3a9d) second = &el;
    }
    LIFT_CHECK(first != nullptr && second != nullptr);
    if (first == nullptr || second == nullptr) return;
    LIFT_CHECK(first->join == UiRenderJoin::Ordered);
    LIFT_CHECK(second->join == UiRenderJoin::Ordered);
    LIFT_CHECK_EQ_I64(first->present.screen.x, 10);
    LIFT_CHECK_EQ_I64(second->present.screen.x, 500);
    LIFT_CHECK_EQ_U32(result.unmatched, 0u);
}

// ⑤ chunk 不相邻 ⇒ ambiguous（只取 1 条）
void caseAmbiguous() {
    lift_test::g_current_case = "render/join/ambiguous";
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1), spriteElement(0x3a9d, 105, 1)};
    std::vector<UiRenderFact> facts{
        fact(11, 0, 0, 29, 101, 100, 0, 28, 100, 0),
        fact(12, 900, 500, 73, 101, 0, 0, 72, 100, 1),
    };
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    join(oneTexture(105, 1, 128, 128, {11, 12}), UiRenderGeometry{}, &els, facts, &out, &result);
    for (const UiRenderElement& el : els) {
        if (el.key == 0x3a9c) LIFT_CHECK(el.join == UiRenderJoin::Ambiguous);
    }
    // 第一条因 chunk 不相邻只取 1（ambiguous）；第二条取剩下的一条（单条 ⇒ ordered）。
    LIFT_CHECK(els[0].present.present);
    LIFT_CHECK(els[1].present.present);
    LIFT_CHECK(els[1].join == UiRenderJoin::Ordered);
    LIFT_CHECK_EQ_U32(result.unmatched, 0u);
}

// ⑥ 代不符 ⇒ stale
void caseStale() {
    lift_test::g_current_case = "render/join/stale";
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1)};
    std::vector<UiRenderFact> facts{fact(11, 799, 74, 101, 101, 0, 0, 100, 100, 0)};
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    // 索引当前代 = 2（元素是 1）⇒ stale；fact 不消费。
    join(oneTexture(105, 2, 128, 128, {11}), UiRenderGeometry{}, &els, facts, &out, &result);
    LIFT_CHECK(els[0].join == UiRenderJoin::Stale);
    LIFT_CHECK(!els[0].present.present);
    LIFT_CHECK_EQ_U32(result.unmatched, 1u);
}

// ⑦ 未绑定的 serial ⇒ unmatched
void caseUnmatched() {
    lift_test::g_current_case = "render/join/unmatched";
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1)};
    std::vector<UiRenderFact> facts{fact(99, 799, 74, 101, 101, 0, 0, 100, 100, 0)};
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    join(oneTexture(105, 1, 128, 128, {11}), UiRenderGeometry{}, &els, facts, &out, &result);
    LIFT_CHECK(!els[0].present.present);
    LIFT_CHECK_EQ_U32(result.unmatched, 1u);
    LIFT_CHECK(!out[0].has_element);
    LIFT_CHECK(!out[0].has_texture_id);
}

// ⑨ fact 可见判据：alpha / 零尺寸 / 屏外交集
void caseVisible() {
    lift_test::g_current_case = "render/join/visible";
    // 正常不透明 + 非空 + 与目标相交
    LIFT_CHECK(lift::ui::uiRenderFactVisible(0, 0, 101, 101, 0xFFFFFFFFu, 1280, 720));
    // alpha = 0（D3DCOLOR 0x00RRGGBB）⇒ 不可见
    LIFT_CHECK(!lift::ui::uiRenderFactVisible(0, 0, 101, 101, 0x00FFFFFFu, 1280, 720));
    // 零尺寸 quad ⇒ 不可见
    LIFT_CHECK(!lift::ui::uiRenderFactVisible(10, 10, 10, 10, 0xFFFFFFFFu, 1280, 720));
    // 完全在目标外 ⇒ 不可见
    LIFT_CHECK(!lift::ui::uiRenderFactVisible(-101, 0, 0, 101, 0xFFFFFFFFu, 1280, 720));
    // 边界：左上角接触 (0,0) 但面积为正 / 目标内 ⇒ 可见
    LIFT_CHECK(lift::ui::uiRenderFactVisible(0, 0, 1, 1, 0xFFFFFFFFu, 1280, 720));
}

// ⑧ 后缓冲 1920×1080 → 1280×720 换算
void caseGeometry() {
    lift_test::g_current_case = "render/join/geometry";
    std::vector<UiRenderElement> els{spriteElement(0x3a9c, 105, 1)};
    std::vector<UiRenderFact> facts{fact(11, 960, 540, 150, 150, 0, 0, 100, 100, 0)};
    std::vector<UiRenderFact> out;
    RenderJoinResult result;
    UiRenderGeometry geom;
    geom.source_w = 1920;
    geom.source_h = 1080;
    geom.ref_w = 1280;
    geom.ref_h = 720;
    join(oneTexture(105, 1, 128, 128, {11}), geom, &els, facts, &out, &result);
    LIFT_CHECK_EQ_I64(els[0].present.screen.x, 640);
    LIFT_CHECK_EQ_I64(els[0].present.screen.y, 360);
    LIFT_CHECK_EQ_I64(els[0].present.screen.w, 100);
    LIFT_CHECK_EQ_I64(els[0].present.screen.h, 100);
    // src 是纹理像素，不换算 ⇒ srcDelta 仍是动画偏移。
    LIFT_CHECK_EQ_I64(els[0].present.src_delta_x, 0);
}

}  // namespace

int main() {
    caseSingle();
    caseDivided();
    caseDuplicate();
    caseOrdered();
    caseAmbiguous();
    caseStale();
    caseUnmatched();
    caseGeometry();
    caseVisible();
    return lift_test::finish("render/join");
}
