// scripts/plugins/routes/scenario-title-option.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`启动到 TITLE → TITLE 的 OPTION/Config 按钮 → CONFIG.BIN → CONFIG1.BIN 输入环`。
//   这条 route 是 BUG-24（菜单 switch 的 case 14 `0x41B92D` 从未被抬升 ⇒ 点 OPTION 响亮停）
//   的 **e2e 复现 / 回归驱动**：
//   · 静态侧：`bb_41B92D` 现在在 `lift_cc_41B640` 的 switch 里（`i32 4307245 → bb_41B92D`，
//     `out/aot/lift_aot.part00.ll`；派发表 `lift_table.inc` 的 `LIFT_AOT_ENTRY(0x0041B92Du,
//     lift_cc_41B640)`）；`lift_cc_41B92D` 不再是独立函数；
//   · 动态侧：本文件点一次 OPTION，并要求落到 CONFIG.BIN / CONFIG1.BIN 的读输入环。
//   ★ 这条链就是 BUG-24 的触发路径：CONFIG1.BIN 的 `0x204` 文本操作数是 type 14 ⇒ 走
//     `sub_41B640` 的 case 14（= `0x41B92D`）。⛔ 若 case 14 没被抬升，进程会停在
//     `decode-error @ eip=0041B92D`，本 route 的 CONFIG 门永远命中不到 ⇒ `exit(5)`（不静默）。
//
// 坐标：`TITLE_BUTTONS.option` = (807,621)（1280×720 参考系；形状推断 + 2026-12-13 run 验证）。
//   命中 = TITLE 的 5 个 156×156 矩形里 0 基下标 3 的那个（左上角 729,543）；点它 ⇒
//   `call-script 34`（ALF 条目 0x34 = CONFIG.BIN；`call-script` 的编号随安装变，
//   本文件只写"落到哪个**脚本名**"，⛔ 不把编号当锚）。
//   TITLE 是**动画屏**（每帧 Present）⇒ 点击按下后**不需要** frame kick（静态屏才要，
//   见 `routes/scenario-title-room-info.ts` 文件头 ②）。⛔ 不要照抄那边的 kick 段。
//
// 为什么先 move 再 click：TITLE 的 hittest（`i12e`）只在"鼠标位置变化"的回调里重算
//   （`dist/views/data/TITLE.BIN.txt:95-103`），`menu-dispatch` 读的是 hover 下标 ⇒
//   点之前必须先把光标移到同一坐标（与 room-info 同形：move → 等 200 ms → click）。
//
// 用法（cwd = apps/emulator-lift；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\e2-option\appdata `
//     --present headless --skip-logo --audio off --time-limit 180 --log-level info `
//     --plugin scenario-title-option
//
// 判据（headless）：exit 0；stderr 里依次出现
//   ① `driver: TITLE.BIN reached`；② `driver: click TITLE OPTION`；③ `driver: CONFIG.BIN reached`；
//   ④ `driver: CONFIG1.BIN reached`；⑤ `driver: CONFIG1.BIN input loop reached`；
//   stdout `stop      : plugin-exit @ eip=...（正常结局）`；⛔ 无 `gate timeout` / `decode-error`。
//   点空 / 换错脚本 ⇒ ③ 的 `await script` 门超时 ⇒ `exit(5)`（失败文案点名门：`driver:config`）。
//
// ★ 测试钩子（`--plugin-param` 的扁平测试视图，见 `plugin.d.ts` 的 `RunCtx.params`）：
//   `{"option":{"x":<n>,"y":<n>}}` 可覆盖点击坐标（负对照：改成 ROOM 的 (947,563) ⇒ 落
//   ROOM.BIN ⇒ ③ 超时 exit 5；⛔ 不改变默认坐标，也不进 config 域）。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition, awaitScript, awaitWhere } from "../lib/chains/gates.ts";
import { TITLE_INPUT_CALLBACK_HI, TITLE_INPUT_CALLBACK_LO } from "../lib/engine/positions/TITLE.ts";
import { TITLE_BUTTONS } from "../lib/engine/scene/TITLE.ts";

// 启动到 TITLE 的上限（与 `routes/quit-at-title.ts` 同档：`--skip-logo` 下实测几秒内到）。
const BOOT_TIMEOUT_MS = 120000;

// 每一步（换屏 / 子帧）的门上限：点击到真正换脚本还有退出清理 / 建表 ⇒ 30 s 足够。
const GATE_TIMEOUT_MS = 30000;

// move 与 click 之间的墙钟：位置变化 → 下一次鼠标回调里重算 hover 下标（TITLE 的回调每帧跑）。
const HOVER_SETTLE_MS = 200;

// `get-input-type` 的脚本 opcode（`packages/age-format/src/asm/instruction-set.json`：205）。
// ★ 十进制写：本目录的 `0x…` 会被 `tools/test/script-map.test.mjs` 拒（常量表只认 positions/*）。
const CONFIG1_INPUT_LOOP_OPCODE = 205;

/** `ctx.params` 的坐标覆盖（测试钩子）：x / y 都是整数才生效，否则用 `TITLE_BUTTONS.option`。 */
function optionPoint(params: RunCtx["params"]): { x: number; y: number } {
    const x = Number.parseInt(params.x ?? "", 10);
    const y = Number.parseInt(params.y ?? "", 10);
    if (Number.isInteger(x) && Number.isInteger(y)) return { x, y };
    return { x: TITLE_BUTTONS.option.x, y: TITLE_BUTTONS.option.y };
}

const plugin = {
    name: "scenario-title-option",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            const point = optionPoint(ctx.params);

            // ① 启动到 TITLE（门 = TITLE 的吃 click 窗口；返回的那一拍 Tick 写面仍有效）。
            const titleTick = await bootToTitle(t, { timeoutMs: BOOT_TIMEOUT_MS });
            log.info(`driver: TITLE.BIN reached（boot:title 门；pos=${titleTick.now.pos}）`);

            // ② 在 TITLE 的输入回调窗口上 move → 等 hover 重算 → click OPTION。
            //    TITLE 是动画屏 ⇒ 不需要 frame kick（文件头）。
            titleTick.input.move(point.x, point.y);
            await t.delay(HOVER_SETTLE_MS);
            const clickTick = await awaitPosition(
                t,
                "TITLE.BIN",
                TITLE_INPUT_CALLBACK_LO,
                TITLE_INPUT_CALLBACK_HI,
                "driver:title-option:click",
                GATE_TIMEOUT_MS,
                "driver",
            );
            clickTick.input.click(point.x, point.y);
            log.info(
                `driver: click TITLE OPTION @ (${point.x},${point.y})（TITLE 输入回调窗口 ` +
                    `[${TITLE_INPUT_CALLBACK_LO},${TITLE_INPUT_CALLBACK_HI})；move → 等 ` +
                    `${HOVER_SETTLE_MS} ms → click）`,
            );

            // ③ TITLE 的菜单下标 3 是 `call-script CONFIG.BIN`（ALF 条目 0x34）。
            //    落不到 ⇒ 点空 / 点错矩形（③ 的门超时点名 `driver:config`）。
            const cfgTick = await awaitScript(t, "CONFIG.BIN", "driver:config", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: CONFIG.BIN reached（click 后换屏；pos=${cfgTick.now.pos}）`);

            // ④ CONFIG.BIN 的标签循环里第一支是 `call-script CONFIG1.BIN`（ALF 0x51cc；默认 tab 0）。
            const cfg1Tick = await awaitScript(t, "CONFIG1.BIN", "driver:config1", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: CONFIG1.BIN reached（OPTION 的设定页；pos=${cfg1Tick.now.pos}）`);

            // ⑤ CONFIG1 的读输入环 = `get-input-type`（`label_000003a8`，初绘**之后**才出现）⇒
            //    命中即证：初绘里的 type-14 文本读（`sub_41B640` case 14 = `0x41B92D`）已跑完，
            //    而且没有停在 `decode-error @ 0041B92D`。
            const loopTick = await awaitWhere(
                t,
                { script: "CONFIG1.BIN", opcode: CONFIG1_INPUT_LOOP_OPCODE },
                "driver:config1-input",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(
                `driver: CONFIG1.BIN input loop reached（get-input-type；pos=${loopTick.now.pos}）` +
                    `⇒ OPTION 屏初绘完成`,
            );

            t.exit(0, "driver: title→option→CONFIG.BIN→CONFIG1.BIN 输入环");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
