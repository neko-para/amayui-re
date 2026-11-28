// emulator-lift · **内置自动依赖** `settings` module（插件 entry 之前由宿主预加载一次）
//
// 用户口径（2026-11-28 最终）：
//   · 宿主在入口之前预加载 `settings` module **一次**；它自己 `registerPlugin({name:"settings"})`
//     并提供标准设置协议；
//   · 插件 `import … from "./settings.ts"` 时由 JS（QJS module loader）去重 —— 不会二次求值；
//   · 依赖 = 普通 ESM import；host 不发明依赖声明 / 拓扑 / 循环检测。
//
// ★ 本文件是**薄壳**：全部实现仍在 `./lib/settings.ts`（唯一取配置入口；语义不变）。
//   ⛔ 不要在 lib 里再写一份；⛔ 不要给 settings 注册项加 render（它没有渲染面）。
export * from "./lib/settings.ts";

registerPlugin({
    name: "settings",
    start() {
        // ★ 自动依赖只负责"存在于同一个 context 并注册"；设置协议由 lib 的导出提供。
    },
});
