// scripts/plugins/routes/scenario-save17-alchemy-modes.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`SAVE17 → REIGN 固定 UI 按钮 7（STUDIO）→ ALCHEMY → hover 首配方（HUD 出现）
//   → 点「分解」→（HUD 应消失）→ 点「製作」→ 再 hover 首配方（HUD 应回来）`。
//   本文件只驱动输入 + 读**模式 local**；HUD 的显示 / 隐藏全归 `../alchemy-helper.ts`。
//
// ★ **模式判据 = guest local `11ad3`**（`lib/guest-input.ts` 的 `ALCHEMY_MODE_LOCAL_ID`）：
//   `0 = 製作`、`1 = 分解`、`2 = 強化`；全脚本唯一写点是 `0x26CC` 块的
//   `mov (local-int 11ad3) (local-int 3f7)`（`ALCHEMY.BIN.txt:642`）。
//   ⛔ **不要用 `3f7/3f5/3f6`**：它们是鼠标 hover 下标，每次移动都被改写（`:204-218`）。
//
// ★ 三个按钮 = ALCHEMY **唯一**一条 `i12e`（`label_0000d70`，`:210`）的第 0/1/2 项；
//   框表 / 基准平面 / 热区（比贴图内缩 2 px）的推导写在 `lib/scene/ALCHEMY.ts` 的
//   `ALCHEMY_MODE_BUTTONS`。命中 ⇒ 同一个 handler `0x26CC`：写 `11ad3` / `11ad4`、页码回 0、
//   重建列表 + 7 个 draw（`605C/6B0C/8E20/7518/9338/98E4/A7B0/D0F4`）后 `ret`；
//   **不 call `0x146C`、不 call-script、不写 `global 93465`** ⇒ 回调仍有效，返回后 hover 仍能重算。
//
// ★ **时序（复现的一部分，别省）**：
//   ① 进 ALCHEMY 后等 1 s（回调登记 + 列表可命中）；hover 首配方必须**持续 wiggle**
//      （位置变化才重算 `i12e`；进屏 ~1 s 内命中测试返回 -1 ⇒ 单次 move 可能永远等不到 id）。
//   ② helper 面板出现后再等 1 s（它的解析在 200 ms 轮询里，展示行留到下一条 ALCHEMY 指令打）。
//   ③ 点模式按钮：`move(中心) → 等 200 ms（下一次鼠标回调里重算 3f7）→ click 一次`。
//      点击在**抬起**那一拍分派（`3f7` 是刚 move 出来的模式项下标），一次 click 就够。
//   ④ 点完等 1 s 再读 `11ad3`（切换块自己会重建列表 / 重画，模式写入是同步的）。
//
// ★ **判据**：
//   · 进屏 / 切回製作后 `11ad3 === 0`；点分解后 `11ad3 === 1`（读不到 / 不符 ⇒ `exit(5)`）。
//   · helper 的 hide / show 由**它自己的日志**判（外部判据，逐字）：
//       分解后：`alchemy-helper: mode=0x1 ≠ 製作 ⇒ hide`；
//       切回製作 + 再 hover 后：第二条 `alchemy-helper: show/lock …`。
//     本文件在切回製作后**必须再读到物品 id**（= helper 能显示的前提）才 `exit(0)`，
//     否则点「製作」没生效 / hover 没重算都会被兜住（`exit(5)`）。
//   · ⛔ 不看截图当判据（窗口档截图只作归档）。
//
// 用法（cwd = apps/emulator-lift；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata `
//     --present headless --skip-logo --audio off --time-limit 180 `
//     --plugin alchemy-helper --plugin scenario-save17-alchemy-modes
//
// 窗口档（同命令 `--present window` + 每帧抓屏，事后取两帧）：
//   .\out\amayui-cli.exe ... --present window --present-screenshot "..\..\.tmp\alchemy-modes\frames\f-{frame}.bmp"
//
// 坐标 / local 的**唯一真源**：`../lib/scene/ALCHEMY.ts`（`ALCHEMY_MODE_BUTTONS` /
//   `ALCHEMY_FIRST_RECIPE` / `ALCHEMY_WORKSHOP_POINT`）与 `../lib/guest-input.ts`
//   （`ALCHEMY_MODE_LOCAL_ID` 等）。⛔ 本文件不写裸 `0x…` 位置 / global 字面量。

import type { PluginModule, RunCtx, Tick } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitWhere } from "../lib/chains/gates.ts";
import { hex } from "../lib/format.ts";
import { readAlchemyItemId } from "../lib/plugin-alchemy-helper/alchemy.ts";
import {
    ALCHEMY_MODE_CRAFT,
    ALCHEMY_MODE_DISMANTLE,
    ALCHEMY_MODE_LOCAL_ID,
} from "../lib/engine/locals/alchemy-input.ts";
import { loadSave } from "../lib/chains/save.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/engine/positions/REIGN.ts";
import { ALCHEMY_FIRST_RECIPE, ALCHEMY_MODE_BUTTONS, ALCHEMY_WORKSHOP_POINT } from "../lib/engine/scene/ALCHEMY.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;
// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏实测 ~10 s 级；与其它 ALCHEMY 路由同档）。
const GATE_TIMEOUT_MS = 60000;
// 进 ALCHEMY 后的 settle（回调登记 + 列表可命中）。
const ENTRY_SETTLE_MS = 1000;
// hover 的墙钟步长 / 轮数（位置变化才重算；上限 25×200 = 5 s）。
const HOVER_STEP_MS = 200;
const HOVER_ROUNDS = 25;
// 面板出现后 / 每次模式切换后 / 切回製作再 hover 后：等 1 s（helper 200 ms 轮询 + 展示行）。
const SETTLE_MS = 1000;
// 点按钮前等 hover 重算的余量（位置变化 → 下一次鼠标回调跑 `i12e`；2 拍 ≈ 2 帧）。
const CLICK_HOVER_SETTLE_MS = 200;

/**
 * 读当前 ALCHEMY 模式（`tick.local.int(ALCHEMY_MODE_LOCAL_ID)`；读不到 ⇒ `-1`）。
 * @param tick 刚命中 `{script:"ALCHEMY.BIN"}` 的一拍。
 */
function modeOf(tick: Tick): number {
    return tick.local.int(ALCHEMY_MODE_LOCAL_ID) ?? -1;
}

/**
 * 等下一拍 ALCHEMY 并读模式（用 `tick` 的活读面；⛔ 不在 RunCtx 上假装读 local）。
 * @param t RunCtx。
 * @param tag 门名（失败文案）。
 */
async function nextMode(t: RunCtx, tag: string): Promise<number> {
    const tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, tag, GATE_TIMEOUT_MS, "driver");
    return modeOf(tick);
}

/**
 * 把鼠标移到列表某一行并**持续 wiggle**（`y` / `y+1` 每 200 ms 交替）直到读到物品 id。
 * @param t RunCtx。
 * @param tag 门名前缀。
 * @returns 读到的物品 id（0 = 没读到）。
 */
async function hoverFirstRecipe(t: RunCtx, tag: string): Promise<number> {
    let tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, `${tag}:move`, GATE_TIMEOUT_MS, "driver");
    tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y);
    let itemId = 0;
    for (let round = 0; round < HOVER_ROUNDS; round += 1) {
        await t.delay(HOVER_STEP_MS);
        itemId = readAlchemyItemId(t);
        if (itemId !== 0) break;
        tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, `${tag}:${round}`, GATE_TIMEOUT_MS, "driver");
        tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y + (round % 2));
    }
    return itemId;
}

/**
 * `move(中心) → 等 200 ms → click(中心)`（`i12e` 只在位置变化时重算 `3f7`；点击在抬起分派）。
 * @param t RunCtx。
 * @param button `ALCHEMY_MODE_BUTTONS` 里的一项。
 * @param tag 门名前缀。
 */
async function clickModeButton(
    t: RunCtx,
    button: { readonly center: { readonly x: number; readonly y: number } },
    tag: string,
): Promise<void> {
    let tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, `${tag}:move`, GATE_TIMEOUT_MS, "driver");
    tick.input.move(button.center.x, button.center.y);
    await t.delay(CLICK_HOVER_SETTLE_MS);
    tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, `${tag}:click`, GATE_TIMEOUT_MS, "driver");
    tick.input.click(button.center.x, button.center.y);
}

const plugin = {
    name: "scenario-save17-alchemy-modes",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            // ① 启动到 TITLE → 读档 17（落点 REIGN）。
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(`driver: REIGN.BIN reached (slot ${SLOT}) ⇒ 点固定 UI 底排按钮 7（STUDIO）`);

            // ② REIGN：读输入窗口上 move，下一拍 click（与既有 ALCHEMY 路由同一序列）。
            let tick = await awaitWhere(
                t,
                { script: "REIGN.BIN", lo: REIGN_READ_INPUT_LO, hi: REIGN_READ_INPUT_HI },
                "driver:reign-read",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.move(ALCHEMY_WORKSHOP_POINT.x, ALCHEMY_WORKSHOP_POINT.y);
            tick = await awaitWhere(t, { script: "REIGN.BIN" }, "driver:reign-next", GATE_TIMEOUT_MS, "driver");
            tick.input.click(ALCHEMY_WORKSHOP_POINT.x, ALCHEMY_WORKSHOP_POINT.y);
            log.info("driver: click submitted（按钮 7 = STUDIO）⇒ 等 ALCHEMY.BIN");

            // ③ 进 ALCHEMY → settle → hover 首配方（面板出现）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:alchemy", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)})`);
            await t.delay(ENTRY_SETTLE_MS);
            const firstItem = await hoverFirstRecipe(t, "driver:hover1");
            if (firstItem === 0) {
                log.warn(
                    `driver: hover (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y}) ` +
                        `${HOVER_ROUNDS} 轮没读到物品 id ⇒ exit(5)`,
                );
                t.exit(5, "driver: alchemy hover");
                return;
            }
            log.info(`driver: hover 首配方 ⇒ item=${hex(firstItem)}（等 helper 面板）`);
            await t.delay(SETTLE_MS);

            // ④ 进屏模式必须是製作（0）。这是后面"切回製作"的对照基线。
            const entryMode = await nextMode(t, "driver:mode-entry");
            log.info(`driver: mode=${hex(entryMode)}（${entryMode === ALCHEMY_MODE_CRAFT ? "製作" : "非製作"}）`);
            if (entryMode !== ALCHEMY_MODE_CRAFT) {
                log.warn(`driver: 进屏模式=${hex(entryMode)} ≠ 製作（${hex(ALCHEMY_MODE_CRAFT)}）⇒ exit(5)`);
                t.exit(5, "driver: entry mode is not craft");
                return;
            }

            // ⑤ 点「分解」中心 ⇒ 模式应变 1；helper 同时应打 `mode=0x1 ≠ 製作 ⇒ hide`。
            log.info(
                `driver: click 分解 @ (${ALCHEMY_MODE_BUTTONS.dismantle.center.x},` +
                    `${ALCHEMY_MODE_BUTTONS.dismantle.center.y})`,
            );
            await clickModeButton(t, ALCHEMY_MODE_BUTTONS.dismantle, "driver:dismantle");
            await t.delay(SETTLE_MS);
            const dismantleMode = await nextMode(t, "driver:mode-dismantle");
            log.info(
                `driver: mode=${hex(dismantleMode)}` +
                    `（${dismantleMode === ALCHEMY_MODE_DISMANTLE ? "分解" : "非分解"}）` +
                    ` ⇒ helper 应已 hide（外部判据 = stderr 的 "mode=${hex(ALCHEMY_MODE_DISMANTLE)} ≠ 製作 ⇒ hide"）`,
            );
            if (dismantleMode !== ALCHEMY_MODE_DISMANTLE) {
                log.warn(
                    `driver: 点「分解」后模式=${hex(dismantleMode)} ≠ ${hex(ALCHEMY_MODE_DISMANTLE)}` +
                        "（门 `708ad8 == 0 && 1ba9 == 0` 会拒绝三键，见 ALCHEMY.md）⇒ exit(5)",
                );
                t.exit(5, "driver: dismantle mode not applied");
                return;
            }

            // ⑥ 点「製作」中心 ⇒ 模式应变回 0（helper 不恢复旧面板，等下一次 hover）。
            log.info(
                `driver: click 製作 @ (${ALCHEMY_MODE_BUTTONS.craft.center.x},` +
                    `${ALCHEMY_MODE_BUTTONS.craft.center.y})`,
            );
            await clickModeButton(t, ALCHEMY_MODE_BUTTONS.craft, "driver:craft");
            await t.delay(SETTLE_MS);
            const craftMode = await nextMode(t, "driver:mode-craft");
            log.info(
                `driver: mode=${hex(craftMode)}（${craftMode === ALCHEMY_MODE_CRAFT ? "製作" : "非製作"}）`,
            );
            if (craftMode !== ALCHEMY_MODE_CRAFT) {
                log.warn(`driver: 点「製作」后模式=${hex(craftMode)} ≠ ${hex(ALCHEMY_MODE_CRAFT)} ⇒ exit(5)`);
                t.exit(5, "driver: craft mode not applied");
                return;
            }

            // ⑦ 切回製作后**重新 hover** ⇒ helper 必须能再次解析（= 第二条 `show/lock` 的前提）。
            const secondItem = await hoverFirstRecipe(t, "driver:hover2");
            if (secondItem === 0) {
                log.warn(
                    `driver: 切回製作后 hover (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y}) ` +
                        `${HOVER_ROUNDS} 轮仍读不到物品 id ⇒ helper 不可能 show ⇒ exit(5)`,
                );
                t.exit(5, "driver: hover not restored after craft");
                return;
            }
            await t.delay(SETTLE_MS);
            log.info(
                `driver: mode=${hex(ALCHEMY_MODE_CRAFT)}（製作）+ hover item=${hex(secondItem)}` +
                    " ⇒ 期望 helper 第二条 show/lock",
            );
            t.exit(0, "driver: alchemy mode gate roundtrip");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
