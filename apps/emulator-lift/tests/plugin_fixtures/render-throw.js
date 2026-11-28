// v2 夹具 · 同 context 的两个 module：一个 render 抛错，另一个照常画（错误隔离）。
const plugin = {
    name: "render-throw",
    render() {
        throw new Error("render boom");
    },
};

registerPlugin(plugin);
