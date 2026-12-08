// emulator-lift · **纹理索引** 的 pure 夹具（CTest `render/texture-index`）
//
// ★ 判据（红了意味着什么）：
//   ① `render/texture-index/bind`：绑定 opcode 打开创建窗口；窗口内的创建事件按 serial 归属该槽，
//      `page_w/page_h` = 该代 parts 的最大宽/高；`textureSnapshot` 的 serials / 来源正确。
//   ② `render/texture-index/window`：下一条脚本指令派发（`closeTextureWindow`）之后创建的纹理
//      **不**归属任何槽（`bind` 之外创建的纹理没有脚本绑定 —— design §4.1.2 的失败模式）。
//   ③ `render/texture-index/rebind`：同一槽重绑 ⇒ `generation+1`、旧 parts / 旧 serial 全部作废。
//   ④ `render/texture-index/rt`：`usage & kUsageRenderTarget` 的创建不归属当前绑定窗口。
//   ⑤ `render/texture-index/release`：`releaseTexture` 删该槽；`releaseAllScriptBoundTextures`
//      只删 42..999（0..41 不动）。
//
// ★ 夹具形状：直接驱动 `RenderElementSource` 的纯簿记面；⛔ 不建窗口 / 不读 guest。
#include <cstdint>
#include <cstdio>
#include <vector>

#include "check.h"
#include "win32-obj/d3d9.h"
#include "win32-obj/render_element_source.h"

namespace {

using lift::RenderElementSource;

RenderElementSource::TexturePart part(std::uint32_t serial, std::uint32_t w, std::uint32_t h,
                                      std::uint32_t usage = 0u) {
    RenderElementSource::TexturePart p;
    p.serial = serial;
    p.width = w;
    p.height = h;
    p.usage = usage;
    p.state_ea = 0x1000u + serial;
    p.device_ea = 0x2000u;
    return p;
}

void caseBind() {
    lift_test::g_current_case = "render/texture-index/bind";
    RenderElementSource src;
    src.bindTexture(105u, /*has_source=*/true, 1u, 5u);
    LIFT_CHECK(src.pendingBind());
    src.noteTextureCreated(part(11u, 128u, 100u));
    src.noteTextureCreated(part(12u, 128u, 100u));
    src.closeTextureWindow();
    const auto* binding = src.textureBinding(105u);
    LIFT_CHECK(binding != nullptr);
    if (binding == nullptr) return;
    LIFT_CHECK(binding->active);
    LIFT_CHECK_EQ_U32(binding->generation, 1u);
    LIFT_CHECK(binding->source.present);
    LIFT_CHECK_EQ_U32(binding->source.kind, 1u);
    LIFT_CHECK_EQ_U32(binding->source.id, 5u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(binding->parts.size()), 2);
    const lift::RenderTextureSnapshot snap = src.textureSnapshot();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings.size()), 1);
    if (snap.bindings.empty()) return;
    LIFT_CHECK_EQ_U32(snap.bindings[0].id, 105u);
    LIFT_CHECK_EQ_U32(snap.bindings[0].generation, 1u);
    LIFT_CHECK_EQ_U32(snap.bindings[0].page_w, 128u);
    LIFT_CHECK_EQ_U32(snap.bindings[0].page_h, 100u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings[0].serials.size()), 2);
}

void caseWindow() {
    lift_test::g_current_case = "render/texture-index/window";
    RenderElementSource src;
    src.bindTexture(105u, true, 1u, 5u);
    src.noteTextureCreated(part(11u, 128u, 100u));
    src.closeTextureWindow();
    LIFT_CHECK(!src.pendingBind());
    // 窗口已关 ⇒ 这条创建不归属任何槽。
    src.noteTextureCreated(part(99u, 64u, 64u));
    const lift::RenderTextureSnapshot snap = src.textureSnapshot();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings.size()), 1);
    if (snap.bindings.empty()) return;
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings[0].serials.size()), 1);
    LIFT_CHECK_EQ_U32(snap.bindings[0].serials[0], 11u);
}

void caseRebind() {
    lift_test::g_current_case = "render/texture-index/rebind";
    RenderElementSource src;
    src.bindTexture(105u, true, 2u, 7u);
    src.noteTextureCreated(part(11u, 128u, 100u));
    src.closeTextureWindow();
    // 重绑：代 +1，旧 parts 清空。
    src.bindTexture(105u, true, 1u, 9u);
    LIFT_CHECK(src.pendingBind());
    const auto* binding = src.textureBinding(105u);
    LIFT_CHECK(binding != nullptr);
    if (binding == nullptr) return;
    LIFT_CHECK_EQ_U32(binding->generation, 2u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(binding->parts.size()), 0);
    src.noteTextureCreated(part(12u, 128u, 100u));
    src.closeTextureWindow();
    const lift::RenderTextureSnapshot snap = src.textureSnapshot();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings.size()), 1);
    if (snap.bindings.empty()) return;
    LIFT_CHECK_EQ_U32(snap.bindings[0].generation, 2u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings[0].serials.size()), 1);
    LIFT_CHECK_EQ_U32(snap.bindings[0].serials[0], 12u);  // 旧 serial 11 已作废
}

void caseRenderTarget() {
    lift_test::g_current_case = "render/texture-index/rt";
    RenderElementSource src;
    src.bindTexture(60u, false, 0u, 0u);
    src.noteTextureCreated(part(20u, 128u, 128u, lift::d3d9::kUsageRenderTarget));
    src.noteTextureCreated(part(21u, 64u, 64u));
    src.closeTextureWindow();
    const lift::RenderTextureSnapshot snap = src.textureSnapshot();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings.size()), 1);
    if (snap.bindings.empty()) return;
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings[0].serials.size()), 1);
    LIFT_CHECK_EQ_U32(snap.bindings[0].serials[0], 21u);
}

void caseRelease() {
    lift_test::g_current_case = "render/texture-index/release";
    RenderElementSource src;
    src.bindTexture(41u, false, 0u, 0u);
    src.noteTextureCreated(part(1u, 10u, 10u));
    src.closeTextureWindow();
    src.bindTexture(42u, false, 0u, 0u);
    src.noteTextureCreated(part(2u, 10u, 10u));
    src.closeTextureWindow();
    src.bindTexture(105u, false, 0u, 0u);
    src.noteTextureCreated(part(3u, 10u, 10u));
    src.closeTextureWindow();

    src.releaseTexture(105u);
    LIFT_CHECK(src.textureBinding(105u) == nullptr);
    LIFT_CHECK(src.textureBinding(41u) != nullptr);

    // 0x23d：42..999 释放；0..41 不动。
    src.releaseAllScriptBoundTextures();
    LIFT_CHECK(src.textureBinding(41u) != nullptr);
    LIFT_CHECK(src.textureBinding(42u) == nullptr);
    const lift::RenderTextureSnapshot snap = src.textureSnapshot();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings.size()), 1);
    if (!snap.bindings.empty()) {
        LIFT_CHECK_EQ_U32(snap.bindings[0].id, 41u);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(snap.bindings[0].serials.size()), 1);
        LIFT_CHECK_EQ_U32(snap.bindings[0].serials[0], 1u);
    }
}

}  // namespace

int main() {
    caseBind();
    caseWindow();
    caseRebind();
    caseRenderTarget();
    caseRelease();
    return lift_test::finish("render/texture-index");
}
