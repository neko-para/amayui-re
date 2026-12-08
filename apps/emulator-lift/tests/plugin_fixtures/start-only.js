// v2 夹具 · **`start` 单独存在**（没有 `onTrigger`）⇒ 合法
const plugin = {
    name: "start-only",
    start() {
        log.info("start-only: registered");
    },
};

registerPlugin(plugin);
