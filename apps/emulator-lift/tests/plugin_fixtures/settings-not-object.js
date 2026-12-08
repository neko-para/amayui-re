// C1a 夹具：`settings` 不是对象 ⇒ **装载失败**（唯一的失败面；点名插件与 `settings`）。
// `start` 合法存在 ⇒ 失败只可能来自 settings 形状校验（⛔ 不是"没有 start"）。
const plugin = {
    name: "settings-not-object",
    settings: 42,
    start() {},
};

registerPlugin(plugin);
