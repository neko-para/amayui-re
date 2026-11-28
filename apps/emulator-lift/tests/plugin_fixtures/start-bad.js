// v2 夹具 · `start` 抛错 ⇒ 整个装载失败（调用方 exit 2；⛔ 不强行启动）。
const plugin = {
    name: "start-bad",
    start() {
        throw new Error("start boom");
    },
};

registerPlugin(plugin);
