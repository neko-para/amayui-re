#include "ui/present_ui.h"

#include <cstddef>
#include <utility>

#include "runtime/font.h"
#include "runtime/present.h"
#include "ui/canvas.h"
#include "ui/element.h"
#include "ui/raster.h"

namespace lift::ui {

bool presentUi(PresentSink* sink, FontEngine& font, UiScript& script, const UiFrameReadings& readings,
               UiPresentedFrame* frame, std::string* err) {
    // ★ `presented == false` = "这一帧没有新的成功呈现" ⇒ 调用方保留上一次的命中表。
    if (frame != nullptr) {
        frame->presented = false;
        frame->hits.clear();
    }
    if (sink == nullptr) return true;
    PresentGeometry geometry;
    if (!sink->presentGeometry(&geometry)) {
        // 没有几何（窗口还没建 / 最小化到 0）：这一帧不画，⛔ 不算合成失败。
        return true;
    }
    const CanvasOrigin canvas = uiCanvasOrigin(geometry.picture_w, geometry.picture_h);
    if (canvas.scale <= 0.0) return true;
    // ★ 脚本拿到的 builder 是**空的**（`UiScript::render` 的合同：它只管追加）。
    UiBuilder builder;
    builder.clear();
    if (!script.render(builder, readings, err)) return false;
    // ★ 空 list = "这一帧什么都不画"（脚本自己决定的，例如鼠标不在 ADV 矩形 / HUD 隐藏）。
    //   ⛔ 不是"保留上一帧"：GPU 直出路径的叠层纹理是**持久**的（`directOverlay` 只在
    //   `rgba == nullptr` 时清掉），不在这里清就会停在屏幕上（实测：hover 移出后叠层不还原）。
    //   ⇒ 用 sink 的 null 约定清一次，并把 `presented = true` + **空 hits** 交回去 ——
    //   屏幕与命中表同时变空（⛔ 留着旧按钮吃点击）。
    if (builder.elements().empty()) {
        std::string clear_err;
        if (!sink->presentOverlay(nullptr, 0, 0, 0, 0, &clear_err)) {
            if (err != nullptr) *err = "presentOverlay(clear) 失败：" + clear_err;
            return false;
        }
        if (frame != nullptr) {
            frame->presented = true;
            frame->hits.clear();
        }
        return true;
    }
    RasterImage image;
    if (!rasterize(builder.elements(), canvas, geometry.picture_x, geometry.picture_y, font, &image, err)) {
        return false;
    }
    if (image.rgba.empty()) return true;
    // ★ 接口契约：`rgba` 只在本次调用内有效（sink 自己取所需：SDL_UpdateTexture / GPU 上传）。
    const bool ok = sink->presentOverlay(image.rgba.data(), image.w, image.h, image.x, image.y, err);
    if (ok && frame != nullptr) {
        // ★ 命中表 = **这一帧真的画出去的** display list 的 resolved rect（绘制序）。
        //   与 `rasterize` 用同一份 `resolveRectPixels` / `drawsBefore`。
        frame->hits = buildHitRegions(builder.elements(), canvas, geometry.picture_x, geometry.picture_y);
        frame->presented = true;
    }
    return ok;
}

}  // namespace lift::ui
