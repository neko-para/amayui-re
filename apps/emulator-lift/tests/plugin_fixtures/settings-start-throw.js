// C1a 夹具：顶层 settings + `start` 里 throw。
// 判据：**不调 start** 的装载期就能拿到 schema；随后 `startAll` 失败且 err 含 `boom`。
// 也用于 `settings-schema-owner-rewrite`（旧盘缺 owner ⇒ sync 必须重写一次）。
const plugin = {
    name: "settings-start-throw",
    settings: {
        domain: "test.settings-throw",
        owner: "settings-start-throw",
        title: "Throw on start",
        live: "run",
        entries: {
            on: { type: "bool", label: "on", default: false },
        },
    },
    start() {
        throw new Error("boom");
    },
};

registerPlugin(plugin);
