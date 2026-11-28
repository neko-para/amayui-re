// C 片反证夹具 · `style.font` 的**未知值**必须 TypeError（⛔ 静默当 std / 静默忽略）。
//
// 判据（C++ 侧，`plugin/ui-draw-font-bogus`）：`render` 返回 false，err 里点名 `style.font`
// 与 `"std"` / `"host"` / `"jp"` 三个合法值。
const plugin = {
    name: "draw-font-bogus",
    render(ctx) {
        ctx.draw.text(0, 0, "x", { font: "bogus" });
    },
};

registerPlugin(plugin);
