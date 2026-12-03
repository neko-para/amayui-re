// C1a 夹具：**只声明 settings**（没有 start / render）⇒ `registerPlugin` 仍然合法。
// 判据：装载成功；该 facet `has_settings` 且 `!has_start && !has_render`；`settingsSpec` 内容正确。
const plugin = {
    name: "settings-only",
    settings: {
        domain: "test.settings-only",
        owner: "settings-only",
        title: "Settings only",
        live: "run",
        entries: {
            alpha: { type: "bool", label: "alpha", default: true },
            beta: { type: "number", label: "beta", default: 3, min: 0, max: 10, step: 1 },
        },
    },
};

registerPlugin(plugin);
