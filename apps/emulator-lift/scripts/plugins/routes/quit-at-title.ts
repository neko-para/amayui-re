// scripts/plugins/routes/quit-at-title.ts —— **TITLE → Quit** 的 e2e 驱动器（CTest `aot-quit-exit` 用；v2）
// ★ 测试驱动，**不是发行插件**（分类见 README「目录里哪些是发行内容」）。
//
// 判据（红了意味着什么）：TITLE 的输入回调段门命中之后，点一次 **Quit**（坐标 = `TITLE_BUTTONS.quit`，
//   1280×720 参考系），guest 自己的退出路径（`Command_Exit_Exception` 的 catch 续延 → `ExitProcess`）
//   必须走完 ⇒ 宿主进程 **exit 0**、`stop      : stopped`、派发表 `misses=0`，
//   并且**不是** `--time-limit` 打的圆场。
//   ⛔ 本文件**不许**用 `ctx.quit()` / `ctx.finish()` 收口：那测到的就是"插件叫停"，
//   不是"guest 自己的 Quit 路径"（判据会变成恒真）。
//
// 为什么在 `scripts/plugins/routes/`（⛔ 不是 `tests/plugin_fixtures/`）：QJS 的相对 import
//   按**文件自身路径**解析，允许边界 = **plugin 根**（`scripts/plugins`，见
//   `src/ui/script_quickjs.cpp` 的 `moduleNormalize`）⇒ `routes/` 里的入口可以用 `../lib/...`；
//   越出 plugin 根仍会被拒。`tests/plugin_fixtures/*` 往 `../../scripts/plugins/lib` 的 import
//   不在 plugin 根之下（那是另一个根）⇒ 仍是"越出根"。
//
// ★ v2 形状（2026-11-28）：一条 `ctx.task` —— `await bootToTitle(t)` 拿到命中那一拍的 `Tick`，
//   在**同一个 continuation** 里 `tick.input.click(TITLE_BUTTONS.quit.x, TITLE_BUTTONS.quit.y)`
//   （Tick 的写面只在产生它的那次入口内有效）。⛔ 不用 `ctx.input`（RunCtx 的写面在 task
//   continuation 里是 TypeError）。
//   task 返回 ⇒ Run 自然收口（`run=done`），**不是** `finish` / `quit`。
// ★ 坐标是 1280×720 参考系（唯一真源 = `../lib/scene/TITLE.ts`；`input::*` 的映射在
//   `cursor_map.h`，⛔ 本文件不做第二套换算）。
// ★ ⛔ 全篇零 `wait` / 零 `delay`：等的就是 guest 可见状态（门）。
import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { TITLE_BUTTONS } from "../lib/engine/scene/TITLE.ts";

const plugin = {
    name: "quit-at-title",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            const tick = await bootToTitle(t, { timeoutMs: 120000 });
            tick.input.click(TITLE_BUTTONS.quit.x, TITLE_BUTTONS.quit.y);
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
