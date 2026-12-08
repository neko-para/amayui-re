// 夹具 · `ctx.draw.text/measure` 的**缺省标准 face**（用户口径 2026-11-28）：
//   · 不写 `font`           ⇒ 标准 face `Std`；
//   · `font:"std"`          ⇒ 同一个标准 face；
//   · `font:"host"`         ⇒ Amayui CN（显式选择仍可用）；
//   · `measure` 不写 `font` ⇒ 标准 face 的度量。
// 判据（C++ 侧，`plugin/ui-draw-font-std`）：四条 text/rect 的 `Element.font_face` 与度量
// 交叉一致；display list 能真栅格化。
// ★ 测试用**现有宿主字体路径**冒充 std（`fontSetConfig().std_path = regular_path`），
//   ⛔ 不依赖 Sarasa 的解压产物在场（pure 档可跑）。
const plugin = {
    name: "draw-font-std",
    render(ctx) {
        ctx.draw.text(0, 0, "日本語", { size: 16, fill: "#FFFFFF" });  // 缺省 = Std
        ctx.draw.text(0, 24, "abc", { size: 16, font: "std", fill: "#FFFFFF" });
        ctx.draw.text(0, 48, "abc", { size: 16, font: "host", fill: "#FFFFFF" });
        const m = ctx.draw.measure("日本語", { size: 16 });  // 缺省 = Std
        ctx.draw.rect(0, 72, m.width, m.height, { fill: "#000000" });
    },
};

registerPlugin(plugin);
