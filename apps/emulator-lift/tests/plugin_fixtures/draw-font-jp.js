// C 片夹具 · `ctx.draw.text/measure` 的 `style.font`（`host` / `jp` 旧名别名）。
//
// 判据（C++ 侧，`plugin/ui-draw-font-jp`）：
//   ① 第一条 text 的 `Element.font_face == Jp`（= `Std`，旧名别名）、第二条（`font:"host"`）== Host；
//   ② `measure(...,{font:"jp"})` 的 w/h 与宿主 `measureText(..., FontFace::Jp)` 交叉一致
//      （⛔ 不是把 JS 算出来的数抄进断言）；
//   ③ 这份 display list 能被 `ui::rasterize` 真的栅格化（标准 face 能画、不崩）。
// ★ 测试用**现有宿主字体路径**冒充 std（`fontSetConfig().std_path = regular_path`），
//   ⛔ 不依赖 Sarasa 的解压产物在场（pure 档可跑）。
const plugin = {
    name: "draw-font-jp",
    render(ctx) {
        ctx.draw.text(0, 0, "日本語", { size: 16, font: "jp", fill: "#FFFFFF" });
        ctx.draw.text(0, 24, "abc", { size: 16, font: "host", fill: "#FFFFFF" });
        const m = ctx.draw.measure("日本語", { size: 16, font: "jp" });
        ctx.draw.rect(0, 48, m.width, m.height, { fill: "#000000" });
    },
};

registerPlugin(plugin);
