// scripts/plugins/routes/scenario-save17-alchemy.ts —— **复现**
//   「载入存档 17 → REIGN 点工坊格 (1125,680) → ALCHEMY → hover 首配方 (370,205) → 读物品 id
//    → 在右侧 (840,260)~(1220,440) 画调试 layer → hover 离开 → 收起」
// ★ 测试驱动，**不是发行插件**（分类见 README「目录里哪些是发行内容」）；只服务 CTest / 手工复现。
//
// 形状照 `routes/scenario-save10-field.ts` / `routes/gamedata-query.ts`：一条 `ctx.task` 的顺序 `await`。
// 三段组合：`bootToTitle(t)` → `loadSave(t, 17, { expect: ["REIGN.BIN"] }, titleTick)` → 本场景。
//
// 坐标 / 全局 id 的**唯一真源**（本文件不写裸 `0x…` 位置 / global 字面量 ——
// `tools/test/script-map.test.mjs` 扫 `routes/`）：
//   · 坐标 = `../lib/scene/ALCHEMY.ts`（1280×720 参考系）；
//   · 物品 id 的 global = `../lib/guest-globals.ts` 的 `ALCHEMY_PRODUCT_ITEM_GLOBAL_ID` /
//     `ALCHEMY_HOVER_ITEM_GLOBAL_ID`。
//
// ★ 十六进制口径（AGE 脚本里的数值一律按 hex 印在视图里）：首配方的物品 id = 脚本里的 **`0x33`**
//   = **51 十进制**（`0x18e40 + 0x33 = 0x18e73` ⇒ 池里的 `城砦拡建圖紙Ⅰ`）。⛔ 十进制 33（`0x21`）
//   是**另一个**物品（`封錬解呪書`）。⇒ 代码里判等只写 `51`（= `0x33`），日志里用 `hex()` 打 `0x33`。
//
// ★ **两条取值分支**（2026-12-05 实测；`ALCHEMY.BIN.txt:3156-3174`）：hover 命中列表行后，bot
//   - `6ba756[row] == 2` ⇒ `:3163` 写 `global-int 703e2e`（f02c 画**右侧配方树**，`:3276` 的值门）；
//   - 否则（含首行 `row=6`，`6ba756[6]==1`）⇒ `:3168` 写 `global-int 546e03`（f02c 走**底部文本 tooltip**）。
//   两条分支读的是**同一张** id 表 `6bab3e[row]`（首行 = `0x33`）。⇒ 本路由**每轮两条都读、优先
//   `703e2e`**（见 `guest-globals.ts` 的注释与读数）；日志里点名实际取自哪一个 global。
//   ⚠ 只适用于 **tab 0**：tab≠0 时 `546e03` 被写成行 id（`ALCHEMY.BIN.txt:3174`），不是物品 id。
//
// 时序（**复现的一部分**，别省）：
//   ① REIGN：等 `REIGN_READ_INPUT_LO/HI`（回调体尾的读输入段）→ move(1125,680) → 下一拍 click；
//      (1125,680) 在 REIGN 里是**地图格**（工坊建筑），不是 UI 按钮 ⇒ 命中后脚本写 `global 0 = 7`
//      ⇒ SYSTEM4 换屏 ⇒ STUDIO ⇒ ALCHEMY（机制见 `docs/03-emulator/scripts/ALCHEMY.md` §身份）。
//   ② ALCHEMY：`awaitWhere({script:"ALCHEMY.BIN"})` ⇒ move(370,205)，然后**持续**在行内 wiggle
//      （y 在 205/206 之间来回、每 200 ms 一次，≤12 轮 / 5 s）。★ hover 命中只在"鼠标位置变化"的
//      回调里重算（`ALCHEMY.BIN.txt:204-207`）；且进屏后 ~1 s 内命中测试会返回 -1、而"位置不再变"
//      就永远不重算 ⇒ 不能只 wiggle 一次（2026-12-05 实测：单次 wiggle 会停在 -1）。
//   ③ 每次 wiggle 后轮询 `readAlchemyProductItem` / `readAlchemyHoverItem` 直到 ≠ 0 —— 这是**值门**
//      （本轮没有位置门：面板显示 / 隐藏都没有专属位置块，裁决见 `ALCHEMY.md` §位置区间）。
//   ④ 存模块级 `panel`（`render` 读）→ 3 s（窗口档看得见）→ move 到 `ALCHEMY_HOVER_AWAY`
//      → 轮询两个 global 都回 0（≤3 s）→ 清 `panel` → `ctx.exit(0)`。
//
// 用法（cwd = apps/emulator-lift；存档 017 在**第 1 页**（槽/10 = 1），翻页由 `save.ts` 自己判断）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> --present headless `
//     --skip-logo --audio off --time-limit 180 --plugin scenario-save17-alchemy
//   ⚠ `--appdata` 必须是**副本**（`saves/` 是用户自维护素材；⛔ 不就地写、⛔ 不改存档）。
//
// 判据（headless）：exit 0；stderr 有 `alchemy: item=0x33 (dec 51)`（`name="…"` 是池里的**运行期**文本）
//   与 `alchemy: hidden`；stdout `stop : plugin-exit`；⛔ 没有 `run=failed` / `gate timeout`。
//   ⚠ headless **不调** `render` ⇒ 日志是 headless 判据；`--present window` 才能看到 6 行面板。

import type { PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/boot-to-title.ts";
import type { GamedataEntry } from "../lib/gamedata.ts";
import { lookup } from "../lib/gamedata.ts";
import { awaitWhere } from "../lib/gates.ts";
import {
    ALCHEMY_HOVER_ITEM_GLOBAL_ID,
    ALCHEMY_PRODUCT_ITEM_GLOBAL_ID,
    hex,
    readAlchemyHoverItem,
    readAlchemyProductItem,
} from "../lib/guest-globals.ts";
import { loadSave } from "../lib/save.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/script-positions.ts";
import {
    ALCHEMY_DEBUG_LAYER,
    ALCHEMY_FIRST_RECIPE,
    ALCHEMY_HOVER_AWAY,
    ALCHEMY_WORKSHOP_POINT,
} from "../lib/scene/ALCHEMY.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;

// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏实测 ~10 s 级；与 `scenario-save10-field.ts` 同档）。
const GATE_TIMEOUT_MS = 60000;

// 读物品 id 的轮询上限（值门；见文件头 ③）。
const ITEM_WAIT_MS = 5000;

// 每次 wiggle 之间 / 之后的墙钟：ALCHEMY 进屏后 ~1 s 内列表才可命中（实测：早于此的
// 命中测试返回 -1，且"位置不变就不再重算" ⇒ 必须继续动鼠标，见文件头 ②）。
// ★ 轮数 × 步长 = 上限（25×200 = 5000 = ITEM_WAIT_MS），两个上界一致、不会提前截断。
const HOVER_STEP_MS = 200;
const HOVER_ROUNDS = 25;

// 面板留多久（窗口档抓屏；headless 只是多走这段墙钟）。
const PANEL_HOLD_MS = 3000;

// hover 离开后等面板收起的上限（值门；见文件头 ④）。
// ★ 15×200 = 3000 = HIDE_WAIT_MS（同上，两个上界一致）。
const HIDE_WAIT_MS = 3000;
const HIDE_STEP_MS = 200;
const HIDE_ROUNDS = 15;

// 首配方期望的物品 id：脚本里的 `0x33` = **51 十进制**（不是十进制 33 —— 见文件头）。
const EXPECTED_ITEM_ID = 51;

// ---- 调试 layer 几何（1280×720 参考系；坐标真源 = scene/ALCHEMY.ts）----------------------
const LAYER = ALCHEMY_DEBUG_LAYER;
const LAYER_PAD = 10;
const LAYER_LINE = 19;
const TITLE_SIZE = 16;
const BODY_SIZE = 15;
const LAYER_BG = "#000000CC";
const LAYER_FG = "#F0F0F0";

/** 面板状态（task 填、render 每帧读）。`null` = 不画（还没读到 / 已收起）。 */
interface PanelState {
    /** 脚本写进 global 的物品 id（十进制；本例 = 51 = `0x33`）。 */
    readonly itemId: number;
    /** 实际承载 id 的 global（两条分支之一；见文件头）。 */
    readonly sourceId: number;
    /** `lookup` 返回的池下标；没命中 ⇒ 0。 */
    readonly rawId: number;
    /** 池里的引擎文本；没命中 ⇒ `(none)`。 */
    readonly name: string;
    /** `itemId === EXPECTED_ITEM_ID`。 */
    readonly ok: boolean;
}

let panel: PanelState | null = null;

const plugin = {
    name: "scenario-save17-alchemy",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清掉上一次的面板（模块级状态；⛔ 不让旧结果留在窗口上）。
        panel = null;

        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(
                `alchemy: REIGN.BIN reached (slot ${SLOT}) ⇒ 点工坊格 ` +
                    `(${ALCHEMY_WORKSHOP_POINT.x},${ALCHEMY_WORKSHOP_POINT.y})`,
            );

            // ① REIGN：在**读输入段**提交 move，下一拍提交 click（输入排队、一读点最多落地一条）。
            let tick = await awaitWhere(
                t,
                { script: "REIGN.BIN", lo: REIGN_READ_INPUT_LO, hi: REIGN_READ_INPUT_HI },
                "alchemy:reign-read",
                GATE_TIMEOUT_MS,
                "alchemy",
            );
            tick.input.move(ALCHEMY_WORKSHOP_POINT.x, ALCHEMY_WORKSHOP_POINT.y);
            tick = await awaitWhere(t, { script: "REIGN.BIN" }, "alchemy:reign-next", GATE_TIMEOUT_MS, "alchemy");
            tick.input.click(ALCHEMY_WORKSHOP_POINT.x, ALCHEMY_WORKSHOP_POINT.y);
            log.info("alchemy: click submitted ⇒ 等 ALCHEMY.BIN");

            // ② 换屏链（REIGN → SYSTEM4 → STUDIO → ALCHEMY）走完 = 当前脚本变成 ALCHEMY.BIN。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "alchemy:alchemy", GATE_TIMEOUT_MS, "alchemy");
            log.info(`alchemy: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ② hover 首配方：位置**必须真的变**（脚本在位置没变时整段跳过命中判定），
            //    而进屏后 ~1 s 内命中测试还会返回 -1（列表尚未可命中）⇒ **持续**在行内 wiggle
            //    （y 在 205/206 之间来回，始终落在同一行），直到读到 id 或轮次用尽。
            tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y);
            let product = 0;
            let other = 0;
            let waited = 0;
            let round = 0;
            for (;;) {
                await t.delay(HOVER_STEP_MS);
                waited += HOVER_STEP_MS;
                product = readAlchemyProductItem(t);
                other = readAlchemyHoverItem(t);
                if (product !== 0 || other !== 0 || waited >= ITEM_WAIT_MS || round >= HOVER_ROUNDS) break;
                round += 1;
                tick = await awaitWhere(
                    t,
                    { script: "ALCHEMY.BIN" },
                    `alchemy:hover-${round}`,
                    GATE_TIMEOUT_MS,
                    "alchemy",
                );
                const wiggleY = ALCHEMY_FIRST_RECIPE.y + (round % 2);
                tick.input.move(ALCHEMY_FIRST_RECIPE.x, wiggleY);
            }

            // ③ 值门：两条分支的 global 直到 ≠ 0（≤5 s）。
            if (product === 0 && other === 0) {
                // ⛔ 不拿"读不到"当通过：值门超时 = 响亮收口（贴 pos / global 读数，方便排查）。
                const last = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "alchemy:diag", GATE_TIMEOUT_MS, "alchemy");
                log.warn(
                    `alchemy: 轮询 ${waited} ms 读不到物品 id（script=${last.now.script} ` +
                        `pos=0x${last.now.pos.toString(16)}；${hex(ALCHEMY_PRODUCT_ITEM_GLOBAL_ID)} / ` +
                        `${hex(ALCHEMY_HOVER_ITEM_GLOBAL_ID)} 都是 ${hex(0)}）`,
                );
                t.exit(5, "alchemy: item id not found");
                return;
            }

            // ④ 读 id → 查池里的名字 → 存面板（一行日志就是 headless 判据）。
            const sourceId = product !== 0 ? ALCHEMY_PRODUCT_ITEM_GLOBAL_ID : ALCHEMY_HOVER_ITEM_GLOBAL_ID;
            const itemId = product !== 0 ? product : other;
            if (product === 0) {
                log.warn(
                    `alchemy: ${hex(ALCHEMY_PRODUCT_ITEM_GLOBAL_ID)} 为 0 ⇒ 本条列表行不是 type==2 分支；` +
                        `物品 id 取自 ${hex(ALCHEMY_HOVER_ITEM_GLOBAL_ID)}（同一张 id 表 6bab3e）`,
                );
            }
            const entry: GamedataEntry | undefined = lookup(t, "item", itemId);
            const ok = itemId === EXPECTED_ITEM_ID;
            const name = entry !== undefined ? entry.name : "(none)";
            const rawId = entry !== undefined ? entry.rawId : 0;
            log.info(
                `alchemy: item=${hex(itemId)} (dec ${itemId}) rawId=${entry !== undefined ? hex(rawId) : "(none)"} ` +
                    `name="${name}" expect=${hex(EXPECTED_ITEM_ID)} ${ok ? "✔" : "✘"}`,
            );
            // ⛔ 错 id / 查不到池文本 = **响亮失败**（⛔ 不 warn 完 exit 0）。
            if (!ok) {
                log.warn(
                    `alchemy: 物品 id 与预期不符（期望 ${hex(EXPECTED_ITEM_ID)} = ${EXPECTED_ITEM_ID}，` +
                        `读到 ${hex(itemId)} = ${itemId}）`,
                );
                t.exit(5, "alchemy: unexpected item id");
                return;
            }
            if (entry === undefined) {
                log.warn(`alchemy: lookup(item, ${itemId}) 没命中（池里没有这条记录）`);
                t.exit(5, "alchemy: item lookup missed");
                return;
            }
            panel = { itemId, sourceId, rawId, name, ok };

            // 窗口档：面板留 3 s 给人看 / 给抓屏。
            await t.delay(PANEL_HOLD_MS);

            // ⑤ 收起：hover 离开（移到列表之外）⇒ 脚本对行未命中 ⇒ 清选择 ⇒ 面板不画。
            //    同样要保证"位置真的变了"：离开点再 ±1 px 重试几轮（≤3 s）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "alchemy:away", GATE_TIMEOUT_MS, "alchemy");
            tick.input.move(ALCHEMY_HOVER_AWAY.x, ALCHEMY_HOVER_AWAY.y);
            let productAfter = readAlchemyProductItem(t);
            let otherAfter = readAlchemyHoverItem(t);
            let hideWaited = 0;
            let hideRound = 0;
            while ((productAfter !== 0 || otherAfter !== 0) && hideWaited < HIDE_WAIT_MS) {
                await t.delay(HIDE_STEP_MS);
                hideWaited += HIDE_STEP_MS;
                productAfter = readAlchemyProductItem(t);
                otherAfter = readAlchemyHoverItem(t);
                if ((productAfter === 0 && otherAfter === 0) || hideRound >= HIDE_ROUNDS) break;
                hideRound += 1;
                tick = await awaitWhere(
                    t,
                    { script: "ALCHEMY.BIN" },
                    `alchemy:away-${hideRound}`,
                    GATE_TIMEOUT_MS,
                    "alchemy",
                );
                tick.input.move(ALCHEMY_HOVER_AWAY.x + (hideRound % 2), ALCHEMY_HOVER_AWAY.y);
            }
            panel = null;
            if (productAfter !== 0 || otherAfter !== 0) {
                // ⛔ 没隐藏 = 失败（⛔ 不 warn 完 exit 0）。
                log.warn(
                    `alchemy: hide timeout（仍显示）` +
                        `${hex(ALCHEMY_PRODUCT_ITEM_GLOBAL_ID)}=${hex(productAfter)} / ` +
                        `${hex(ALCHEMY_HOVER_ITEM_GLOBAL_ID)}=${hex(otherAfter)}`,
                );
                t.exit(5, "alchemy: hide timeout");
                return;
            }
            log.info(`alchemy: hidden (global=${hex(productAfter)})`);

            t.exit(0, "alchemy: done");
        });
    },
    render(rctx: RenderCtx): void {
        const state = panel;
        if (state === null) return;
        rctx.draw.rect(LAYER.x, LAYER.y, LAYER.w, LAYER.h, { fill: LAYER_BG });
        // 6 行：标题 / global / item / rawId / name / expect（全部宿主主 face）。
        const lines: readonly string[] = [
            `ALCHEMY hover · 首配方 (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y})`,
            `global ${hex(state.sourceId)} = ${hex(state.itemId)} (${state.itemId})`,
            `item ${hex(state.itemId)} (dec ${state.itemId})`,
            `rawId ${hex(state.rawId)}`,
            `name ${state.name}`,
            // ⚠ 面板用 `√` / `×`（U+221A / U+00D7）：宿主主 face 没有 `✔`（U+2714）⇒ 会画成豆腐块。
            `expect ${hex(EXPECTED_ITEM_ID)} ${state.ok ? "√" : "×"}`,
        ];
        let y = LAYER.y + LAYER_PAD;
        for (let i = 0; i < lines.length; i += 1) {
            rctx.draw.text(LAYER.x + LAYER_PAD, y, lines[i], {
                font: "host",
                size: i === 0 ? TITLE_SIZE : BODY_SIZE,
                fill: LAYER_FG,
            });
            y += LAYER_LINE;
        }
    },
} satisfies PluginModule;

registerPlugin(plugin);
