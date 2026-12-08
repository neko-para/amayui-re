// v2 夹具 · **run-only** 插件（只有 start，没有 render）。
//
// 判据（`tests/aot_overlay.cpp` 的 `plugin-hud-with-run-only-plugin`）：`--plugin hud` + 这个
// 插件仍要画 HUD（`(0,360)=#0D131A`）—— ⛔ 不许因为"第二个插件没有 render"就静默丢 HUD。
const plugin = {
    name: "overlay-run-only",
    start() {},
};

registerPlugin(plugin);
