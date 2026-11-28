// `control-script/config-overlay` 夹具：`--plugin-param <json>` 的覆盖层（真 `PluginHost` + 临时 appdata）
//
// 判据（红了意味着什么）：
//   · 覆盖值通过 `ctx.config.domain(d).get/has/all` **可见**（盖在 appdata 文件值上）；
//   · `ctx.params` 是覆盖值的扁平字符串视图（key = 域内 key）；
//   · 插件写自己的 key 仍按原逻辑生效（宿主在回调末 flush）；
//   · C++ 侧读回 `plugin-config.json`：文件里的基座值没变、覆盖值**没有**写进去。
const DOMAIN = "test.overlay";

const plugin = {
    name: "config-overlay",
    start(ctx) {
        const bad = [];
        if (ctx.config === undefined || ctx.config === null || ctx.config.available !== true) {
            ctx.fail("config-overlay", "config-unavailable");
            return;
        }
        const d = ctx.config.domain(DOMAIN);
        // 覆盖：pre 456（文件里是 123）、added 是新 key；keep 来自文件、未被覆盖。
        if (d.get("pre") !== 456) bad.push(`pre:${String(d.get("pre"))}`);
        if (d.get("keep") !== true) bad.push(`keep:${String(d.get("keep"))}`);
        if (d.get("added") !== "x") bad.push(`added:${String(d.get("added"))}`);
        if (d.has("added") !== true) bad.push("has:added");
        const all = d.all();
        if (all === undefined || all === null || all.pre !== 456 || all.keep !== true || all.added !== "x") {
            bad.push("all");
        }
        // 扁平测试视图：值统一 string（`456` / `x`）。
        if (ctx.params["pre"] !== "456") bad.push(`params.pre:${String(ctx.params["pre"])}`);
        if (ctx.params["added"] !== "x") bad.push(`params.added:${String(ctx.params["added"])}`);
        // 插件写自己的 key（不是覆盖 key）⇒ 回执 applied、本 Run 内读到新值。
        const receipt = d.set("written", 9);
        if (receipt === undefined || receipt === null || receipt.applied !== true) {
            bad.push("set.receipt");
        }
        if (d.get("written") !== 9) bad.push(`set.get:${String(d.get("written"))}`);
        if (bad.length !== 0) {
            ctx.fail("config-overlay", bad.join(","));
            return;
        }
        ctx.finish(0, "overlay ok");
    },
};

registerPlugin(plugin);
