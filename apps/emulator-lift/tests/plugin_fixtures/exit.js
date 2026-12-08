// v2 夹具 · `plugin/exit-stops`（e2e）：显式退出（`ctx.exit(0, reason)`）真的把宿主停掉
//
// 判据（红了意味着什么）：`ctx.exit` 只收 Run、**没接到共享 stop 位** ⇒ 进程一路跑到
//   `--max-frames`（或 `--time-limit`）才收口：摘要里没有 `stop      : plugin-exit`，
//   且 `frames` 会撞上限。⛔ 不断言墙钟 —— 可判面只有 stop 名字 / exit code / frames 计数。
//
// ★ 为什么先等 `once({script:"TITLE.BIN"})`：让 exit 发生在 guest 已经跑起来之后（而不是
//   启动第一拍），这样"停得比 `--max-frames 1000` 早"是一条有意义的帧计数判据。
//   TITLE 门在 `--skip-logo` 之后很早（既有读数：frame 51）⇒ 1000 有 ~20x 余量。
const plugin = {
    name: "exit",
    start(ctx) {
        ctx.task(async (t) => {
            await t.once({ script: "TITLE.BIN" }, { timeoutMs: 60000 });
            t.exit(0, "guard: exit at title");
        });
    },
};

registerPlugin(plugin);
