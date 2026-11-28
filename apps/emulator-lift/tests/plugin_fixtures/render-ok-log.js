// v2 夹具 · render 隔离的**对照**：它必须在前一个 render 抛错之后仍被调用。
const plugin = {
    name: "render-ok-log",
    render() {
        log.info("render-ok-log: called");
    },
};

registerPlugin(plugin);
