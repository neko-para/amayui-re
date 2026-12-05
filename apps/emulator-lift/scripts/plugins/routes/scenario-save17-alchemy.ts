// scripts/plugins/routes/scenario-save17-alchemy.ts —— **复现**
//   「载入存档 17 → REIGN 点固定 UI 底排按钮 7（STUDIO）→ ALCHEMY → hover 首配方 (370,205)
//    → 读物品 id + 反查配方行 + 读材料 → 在右侧画调试 layer → hover 离开 → 收起」
// ★ 测试驱动，**不是发行插件**（分类见 README「目录里哪些是发行内容」）；只服务 CTest / 手工复现。
//
// 形状照 `routes/scenario-save10-field.ts` / `routes/gamedata-query.ts`：一条 `ctx.task` 的顺序 `await`。
// 三段组合：`bootToTitle(t)` → `loadSave(t, 17, { expect: ["REIGN.BIN"] }, titleTick)` → 本场景。
//
// 坐标 / 全局 id 的**唯一真源**（本文件不写裸 `0x…` 位置 / global 字面量 ——
// `tools/test/script-map.test.mjs` 扫 `routes/`）：
//   · 坐标 = `../lib/scene/ALCHEMY.ts`（1280×720 参考系）；
//   · global id / 配方表基址 = `../lib/guest-globals.ts`
//     （`ALCHEMY_ITEM_ID_GLOBAL_ID` = 物品、`ALCHEMY_FACILITY_ID_GLOBAL_ID` = 施設、
//      `ALCHEMY_RECIPE_*` = 配方表；反查 / 读材料的机械步骤也在那两个函数里）。
//
// ★ 十六进制口径（AGE 脚本里的数值一律按 hex 印在视图里）：首配方的物品 id = 脚本里的 **`0x33`**
//   = **51 十进制**（`0x18e40 + 0x33 = 0x18e73` ⇒ 池里的 `城砦拡建圖紙Ⅰ`）。⛔ 十进制 33（`0x21`）
//   是**另一个**物品（`封錬解呪書`）。⇒ 代码里判等只写 `51`（= `0x33`），日志里用 `hex()` 打 `0x33`。
//
// ★ **两个 id 槽是两套 id 空间**（2026-12-05 更正；`ALCHEMY.BIN.txt:3156-3174`）：
//   · `global 0x546e03` = **物品 id**（tab 0 且 `6ba756[row]!=2` 时 = `6bab3e[row]`；tab 1/2 的列表元素）；
//   · `global 0x703e2e` = **施設 id**（tab 0 且 `6ba756[row]==2` 时 = `6bab3e[row]`）。
//   两条查的是**同一张**成品表 `6bab3e[row]`，但 id 空间不同（数值会撞：`0x33` 两边都有）。
//   ⇒ 本路由**先读物品 id，为 0 再读施設 id**，并在日志里点名来源；反查行时用 type 筛 id 空间。
//   ⚠ 只适用于 **tab 0**：tab≠0 时 `546e03` 被写成**列表元素**（tab 0 时是物品 id；`ALCHEMY.BIN.txt:3174`）。
//
// ★ 配方表（ALINIT 灌入，行 1-based、row 0 恒空、有空洞）：`6ba756` 类型 / `6bab3e` 成品 /
//   `6c0ce6` 材料 id / `6c1c86` 必要数（4 槽/行，实际最多 3）。已核真值：
//   item `0x33` ⇒ row 6、type 1、材料 `0x26f×1`（植物の乾皮）+ `0x220×1`（茶の魔術糸）。
// ★ 「当前持有」= `8cebb[材料 id]`（global 持有池，item id 索引；证据 `ALCHEMY.BIN.txt:2943-2956`，
//   见 `lib/guest-globals.ts` 的 `ALCHEMY_STOCK_GLOBAL_ID`）。面板那列实际是 `8cebb − 10b2b`，
//   而 `10b2b` 是**local** 且全脚本恒 0（`:2160` 只 `fill-zero`）⇒ 插件只读 `8cebb`（读不到 local）。
//   ⚠ `held` **不作断言**（随存档变），只打印 / 画表面板。
//
// 时序（**复现的一部分**，别省）：
//   ① REIGN：等 `REIGN_READ_INPUT_LO/HI`（回调体尾的读输入段）→ move(1125,680) → 下一拍 click。
//      `(1125,680)` 是**固定 UI 底排按钮 7（STUDIO）**，**不随相机移动**、⛔ 不是地图格；脚本写
//      `global 0 = 7` ⇒ SYSTEM4 换屏 ⇒ STUDIO ⇒ ALCHEMY（机制见 `docs/03-emulator/scripts/REIGN.md`
//      §输入点 与 `ALCHEMY.md` §身份）。
//   ② ALCHEMY：`awaitWhere({script:"ALCHEMY.BIN"})` ⇒ move(370,205)，然后**持续**在行内 wiggle
//      （y 在 205/206 之间来回、每 200 ms 一次，≤25 轮 / 5 s）。★ hover 命中只在"鼠标位置变化"的
//      回调里重算（`ALCHEMY.BIN.txt:204-207`）；且进屏后 ~1 s 内命中测试会返回 -1、而"位置不再变"
//      就永远不重算 ⇒ 不能只 wiggle 一次（2026-12-05 实测：单次 wiggle 会停在 -1）。
//   ③ 每次 wiggle 后轮询两个 id 槽直到 ≠ 0 —— 这是**值门**（本轮没有位置门：面板显示 / 隐藏都没有
//      专属位置块，裁决见 `ALCHEMY.md` §位置区间）。
//   ④ 读到 id ⇒ 反查 row ⇒ 读材料 ⇒ **断言**（item/row/materials 与已核真值逐项相符，否则 `exit(5)`）
//      ⇒ 存模块级 `panel`（`render` 读）→ 3 s（窗口档看得见）→ move 到 `ALCHEMY_HOVER_AWAY`
//      → 轮询两个槽都回 0（≤3 s）→ 清 `panel` → `ctx.exit(0)`。
//
// 用法（cwd = apps/emulator-lift；存档 017 在**第 1 页**（槽/10 = 1），翻页由 `save.ts` 自己判断）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> --present headless `
//     --skip-logo --audio off --time-limit 180 --plugin scenario-save17-alchemy
//   ⚠ `--appdata` 必须是**副本**（`saves/` 是用户自维护素材；⛔ 不就地写、⛔ 不改存档）。
//
// 判据（headless）：exit 0；stderr 有
//   `alchemy: item=0x33 (dec 51) row=6 type=1 materials=0x26f need=1 held=0, 0x220 need=1 held=5`
//   与 `alchemy: hidden`；stdout `stop : plugin-exit`；⛔ 没有 `run=failed` / `gate timeout`。
//   ⚠ `held` 是**存档状态相关**（不硬断言，只打印）；item / row / 每槽 need 才是硬断言。
//   ⚠ headless **不调** `render` ⇒ 日志是 headless 判据；`--present window` 才能看到表格面板。

import type { GamedataEntry } from "../lib/gamedata.ts";
import type { AlchemyMaterial } from "../lib/guest-globals.ts";
import type { PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/boot-to-title.ts";
import { lookup } from "../lib/gamedata.ts";
import { awaitWhere } from "../lib/gates.ts";
import {
    ALCHEMY_FACILITY_ID_GLOBAL_ID,
    ALCHEMY_ITEM_ID_GLOBAL_ID,
    findAlchemyRecipeRow,
    hex,
    readAlchemyFacilityId,
    readAlchemyItemId,
    readAlchemyMaterials,
} from "../lib/guest-globals.ts";
import { loadSave } from "../lib/save.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/script-positions.ts";
import {
    ALCHEMY_DEBUG_LAYER,
    ALCHEMY_FIRST_RECIPE,
    ALCHEMY_HOVER_AWAY,
    ALCHEMY_WORKSHOP_POINT,
} from "../lib/scene/ALCHEMY.ts";
// ★ 按钮 7（STUDIO）的**几何真源**（`lib/scene/REIGN.ts`）：本路由只断言"点落在 studio.rect 里"，
//   ⛔ 不把矩形抄第二份（`REIGN.md` §输入点 的框表 / 两个基准平面 / `(1125,680)` 算术）。
import { REIGN_BOTTOM_BUTTONS } from "../lib/scene/REIGN.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;

// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏实测 ~10 s 级；与 `scenario-save10-field.ts` 同档）。
const GATE_TIMEOUT_MS = 60000;

// 读 id 的轮询上限（值门；见文件头 ③）。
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

// ---- 已核真值（**验收断言**；⛔ 不是"猜的期望值"）------------------------------------------
// 首配方期望的物品 id：脚本里的 `0x33` = **51 十进制**（不是十进制 33 —— 见文件头）。
const EXPECTED_ITEM_ID = 51;
// 该 item 的配方行（`ALINIT.BIN.txt:69-70`：`6ba75c=1`、`6bab44=0x33` ⇒ row 6）。
const EXPECTED_ROW = 6;
// 配方类型：`1` = 物品配方（`6ba756[row]`）。
const RECIPE_TYPE_ITEM = 1;
// 配方类型：`2` = 施設配方。
const RECIPE_TYPE_FACILITY = 2;
// 该行的材料（`ALINIT.BIN.txt:76-79`）：`0x26f`（= 623 十进制，植物の乾皮）×1、
// `0x220`（= 544 十进制，茶の魔術糸）×1。⛔ 代码里写十进制，日志 / 面板里印 hex。
const EXPECTED_MATERIAL_IDS: readonly number[] = [623, 544];

// ---- 调试 layer 几何（1280×720 参考系；坐标真源 = scene/ALCHEMY.ts）----------------------
const LAYER = ALCHEMY_DEBUG_LAYER;
const LAYER_PAD = 10;
const LAYER_LINE = 18;
const TITLE_SIZE = 14;
const BODY_SIZE = 13;
const LAYER_BG = "#000000CC";
const LAYER_FG = "#F0F0F0";
// 「所持 < 必要」时的红（引擎同款：`ALCHEMY.BIN.txt:2949-2950` 的 `i076`/`i077` = `ff3030`）。
const HELD_RED = "#FF3030";

// ---- 表格列（按右侧材料面板的格式：名 / 必要 / 所持；380 宽内）----------------------------
// 名左对齐（`+8`）、两个数字列**右对齐**（右边缘 `+250` / `+320`；`measure` 算宽度，不靠空格对齐）。
const COL_NAME_DX = 8;
const COL_NEED_DX = 250;
const COL_HELD_DX = 320;
// 名字最多 6 个字符：380 宽放不下长名（例 `茶の魔術糸` 6 字已接近「必要」列）。
const NAME_MAX_CHARS = 6;

/** 材料的一行显示数据（id / 必要数 / 当前持有 / 池里的名字）。 */
interface MaterialView {
    readonly itemId: number;
    readonly count: number;
    /** `8cebb[itemId]`（当前持有；见 `guest-globals.ts` 的 `ALCHEMY_STOCK_GLOBAL_ID`）。 */
    readonly held: number;
    /** `lookup("item", id)` 没命中 ⇒ `(none)`。 */
    readonly name: string;
}

/** 面板状态（task 填、render 每帧读）。`null` = 不画（还没读到 / 已收起）。 */
interface PanelState {
    /** 脚本写进 global 的成品 id（十进制；本例 = 51 = `0x33`）。 */
    readonly itemId: number;
    /** 实际承载 id 的 global（物品 / 施設 两个槽之一；见文件头）。 */
    readonly sourceId: number;
    /** 配方类型（`1` 物品 / `2` 施設）。 */
    readonly recipeType: number;
    /** 反查到的配方行（1-based）。 */
    readonly row: number;
    /** `lookup` 返回的池下标；没命中 ⇒ 0。 */
    readonly rawId: number;
    /** 池里的引擎文本；没命中 ⇒ `(none)`。 */
    readonly name: string;
    /** 材料（按槽序）。 */
    readonly materials: readonly MaterialView[];
    /** 全部断言通过（item / row / type / materials）。 */
    readonly ok: boolean;
}

let panel: PanelState | null = null;

/**
 * 把材料数组折成日志 / 断言用的文本：`0x26f need=1 held=0, 0x220 need=1 held=5`。
 * ★ `need` = 必要数（脚本 `6c1c86`）、`held` = 当前持有（脚本 `8cebb[itemId]`）。
 * @param materials 材料槽。
 */
function materialsText(
    materials: readonly { readonly itemId: number; readonly count: number; readonly held: number }[],
): string {
    return materials.map((m) => `${hex(m.itemId)} need=${m.count} held=${m.held}`).join(", ");
}

/**
 * 名字最多 `NAME_MAX_CHARS` 个字符（⛔ 不溢出「必要」列；380 宽放不下长名）。
 * 用 `Array.from` 按码点切，⛔ 不用 `slice` 切代理对。
 */
function clipName(name: string): string {
    const chars = Array.from(name);
    if (chars.length <= NAME_MAX_CHARS) return name;
    return chars.slice(0, NAME_MAX_CHARS).join("");
}

/**
 * 读一行材料（含每槽「当前持有」`8cebb[itemId]`）；**读失败 ⇒ 响亮失败**并返回 `null`。
 *
 * ★ 为什么必须在这里 catch：宿主口径是"task 里抛到最外层 = `log error` + 忽略，不杀 Run"
 *   （`src/ui/script_quickjs.cpp` 的 `settleTasks`）⇒ 不 catch 的话"`8cebb` 读不到"只会让任务
 *   静默死掉、最后变成 gate / time-limit，而不是一条点名的失败。⛔ 仍然不吞成 0（`guest-globals`
 *   的 `readIntGlobal` 照旧抛，这里只负责把它变成退出码）。
 */
function readMaterialsOrExit(t: RunCtx, row: number): AlchemyMaterial[] | null {
    try {
        return readAlchemyMaterials(t, row);
    } catch (err) {
        log.warn(
            `alchemy: 读材料 / 当前持有失败（row=${row}；持有池 = guest-globals 的 ` +
                `ALCHEMY_STOCK_GLOBAL_ID）：${String(err)}`,
        );
        t.exit(5, "alchemy: material read failed");
        return null;
    }
}

const plugin = {
    name: "scenario-save17-alchemy",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清掉上一次的面板（模块级状态；⛔ 不让旧结果留在窗口上）。
        panel = null;

        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(
                `alchemy: REIGN.BIN reached (slot ${SLOT}) ⇒ 点固定 UI 底排按钮 7（STUDIO，` +
                    `${ALCHEMY_WORKSHOP_POINT.x},${ALCHEMY_WORKSHOP_POINT.y}；不是地图格）`,
            );

            // ①' 点的几何自检：`ALCHEMY_WORKSHOP_POINT` 必须落在 `REIGN_BOTTOM_BUTTONS.studio.rect` 里
            //    （矩形真源在 `lib/scene/REIGN.ts`；⛔ 不在这里抄第二份）。不在 ⇒ 响亮失败，
            //    ⛔ 不带着错坐标去点。
            const studio = REIGN_BOTTOM_BUTTONS.studio;
            const studioRect = studio.rect;
            const inStudio =
                ALCHEMY_WORKSHOP_POINT.x >= studioRect.x &&
                ALCHEMY_WORKSHOP_POINT.x < studioRect.x + studioRect.w &&
                ALCHEMY_WORKSHOP_POINT.y >= studioRect.y &&
                ALCHEMY_WORKSHOP_POINT.y < studioRect.y + studioRect.h;
            if (!inStudio) {
                log.warn(
                    `alchemy: 点的坐标 (${ALCHEMY_WORKSHOP_POINT.x},${ALCHEMY_WORKSHOP_POINT.y}) 不在 ` +
                        `按钮 index=${studio.index} 的 rect (${studioRect.x},${studioRect.y}) ` +
                        `${studioRect.w}×${studioRect.h} 里（` +
                        `x∈[${studioRect.x},${studioRect.x + studioRect.w})、` +
                        `y∈[${studioRect.y},${studioRect.y + studioRect.h})）`,
                );
                t.exit(5, "alchemy: workshop point outside studio button");
                return;
            }
            log.info(
                `alchemy: 按钮 index=${studio.index} rect=(${studioRect.x},${studioRect.y}) ` +
                    `${studioRect.w}×${studioRect.h} 含点 (${ALCHEMY_WORKSHOP_POINT.x},${ALCHEMY_WORKSHOP_POINT.y})`,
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
            log.info("alchemy: click submitted（按钮 7 = STUDIO）⇒ 等 ALCHEMY.BIN");

            // ② 换屏链（REIGN → SYSTEM4 → STUDIO → ALCHEMY）走完 = 当前脚本变成 ALCHEMY.BIN。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "alchemy:alchemy", GATE_TIMEOUT_MS, "alchemy");
            log.info(`alchemy: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ② hover 首配方：位置**必须真的变**（脚本在位置没变时整段跳过命中判定），
            //    而进屏后 ~1 s 内命中测试还会返回 -1（列表尚未可命中）⇒ **持续**在行内 wiggle
            //    （y 在 205/206 之间来回，始终落在同一行），直到读到 id 或轮次用尽。
            tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y);
            let itemId = 0;
            let facilityId = 0;
            let waited = 0;
            let round = 0;
            for (;;) {
                await t.delay(HOVER_STEP_MS);
                waited += HOVER_STEP_MS;
                itemId = readAlchemyItemId(t);
                facilityId = readAlchemyFacilityId(t);
                if (itemId !== 0 || facilityId !== 0 || waited >= ITEM_WAIT_MS || round >= HOVER_ROUNDS) break;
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

            // ③ 值门：两个 id 槽直到 ≠ 0（≤5 s）。
            if (itemId === 0 && facilityId === 0) {
                // ⛔ 不拿"读不到"当通过：值门超时 = 响亮收口（贴 pos / 读数，方便排查）。
                const last = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "alchemy:diag", GATE_TIMEOUT_MS, "alchemy");
                log.warn(
                    `alchemy: 轮询 ${waited} ms 读不到成品 id（script=${last.now.script} ` +
                        `pos=0x${last.now.pos.toString(16)}；${hex(ALCHEMY_ITEM_ID_GLOBAL_ID)} / ` +
                        `${hex(ALCHEMY_FACILITY_ID_GLOBAL_ID)} 都是 ${hex(0)}）`,
                );
                t.exit(5, "alchemy: item id not found");
                return;
            }

            // ④ 取 id → 反查配方行 → 读材料：**先物品、为 0 再施設**（见文件头）。
            const sourceIsItem = itemId !== 0;
            const sourceId = sourceIsItem ? ALCHEMY_ITEM_ID_GLOBAL_ID : ALCHEMY_FACILITY_ID_GLOBAL_ID;
            const recipeId = sourceIsItem ? itemId : facilityId;
            const recipeType = sourceIsItem ? RECIPE_TYPE_ITEM : RECIPE_TYPE_FACILITY;
            log.info(
                `alchemy: 成品 id 来源 = ${hex(sourceId)} (${sourceIsItem ? "物品 id" : "施設 id"})` +
                    ` = ${hex(recipeId)}（另一槽 ${hex(sourceIsItem ? ALCHEMY_FACILITY_ID_GLOBAL_ID : ALCHEMY_ITEM_ID_GLOBAL_ID)}` +
                    ` = ${hex(sourceIsItem ? facilityId : itemId)}）`,
            );

            const row = findAlchemyRecipeRow(t, recipeId, recipeType);
            if (row === 0) {
                log.warn(
                    `alchemy: 反查配方行失败（id=${hex(recipeId)} type=${recipeType}；` +
                        `扫成品表 1..999 无命中 ⇒ 先确认 tab 0 与 id 空间）`,
                );
                t.exit(5, "alchemy: recipe row not found");
                return;
            }
            const materials = readMaterialsOrExit(t, row);
            if (materials === null) return;
            const kind = sourceIsItem ? "item" : "building";
            const entry: GamedataEntry | undefined = lookup(t, kind, recipeId);
            const name = entry !== undefined ? entry.name : "(none)";
            const rawId = entry !== undefined ? entry.rawId : 0;

            // 面板用的材料视图（名字走物品名表；材料恒为物品 id；`held` 来自持有池）。
            const materialViews: MaterialView[] = materials.map((m) => {
                const matEntry: GamedataEntry | undefined = lookup(t, "item", m.itemId);
                return {
                    itemId: m.itemId,
                    count: m.count,
                    held: m.held,
                    name: matEntry !== undefined ? matEntry.name : "(none)",
                };
            });

            // ★ 主日志行（headless 判据，格式逐字固定）。
            log.info(
                `alchemy: item=${hex(recipeId)} (dec ${recipeId}) row=${row} type=${recipeType} ` +
                    `materials=${materialsText(materials)}`,
            );

            // ⑤ 断言：item == 0x33、row == 6、材料含 0x26f×1 / 0x220×1（type 必须是物品配方）。
            const mat0 = materials[0];
            const mat1 = materials[1];
            const materialOk =
                materials.length === EXPECTED_MATERIAL_IDS.length &&
                mat0 !== undefined &&
                mat1 !== undefined &&
                mat0.itemId === EXPECTED_MATERIAL_IDS[0] &&
                mat0.count === 1 &&
                mat1.itemId === EXPECTED_MATERIAL_IDS[1] &&
                mat1.count === 1;
            const ok =
                sourceIsItem &&
                recipeType === RECIPE_TYPE_ITEM &&
                recipeId === EXPECTED_ITEM_ID &&
                row === EXPECTED_ROW &&
                materialOk;
            if (!ok) {
                log.warn(
                    `alchemy: 与已核真值不符（期望 item=${hex(EXPECTED_ITEM_ID)} type=${RECIPE_TYPE_ITEM} ` +
                        `row=${EXPECTED_ROW} materials=` +
                        `${EXPECTED_MATERIAL_IDS.map((id) => `${hex(id)}×1`).join(",")}；读到 ` +
                        `item=${hex(recipeId)} type=${recipeType} row=${row} materials=${materialsText(materials)}）`,
                );
                t.exit(5, "alchemy: recipe mismatch");
                return;
            }
            if (entry === undefined) {
                log.warn(`alchemy: lookup(${kind}, ${recipeId}) 没命中（池里没有这条记录）`);
                t.exit(5, "alchemy: id lookup missed");
                return;
            }
            panel = { itemId: recipeId, sourceId, recipeType, row, rawId, name, materials: materialViews, ok };

            // 窗口档：面板留 3 s 给人看 / 给抓屏。
            await t.delay(PANEL_HOLD_MS);

            // ⑥ 收起：hover 离开（移到列表之外）⇒ 脚本对行未命中 ⇒ 清选择 ⇒ 面板不画。
            //    同样要保证"位置真的变了"：离开点再 ±1 px 重试几轮（≤3 s）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "alchemy:away", GATE_TIMEOUT_MS, "alchemy");
            tick.input.move(ALCHEMY_HOVER_AWAY.x, ALCHEMY_HOVER_AWAY.y);
            let itemAfter = readAlchemyItemId(t);
            let facilityAfter = readAlchemyFacilityId(t);
            let hideWaited = 0;
            let hideRound = 0;
            while ((itemAfter !== 0 || facilityAfter !== 0) && hideWaited < HIDE_WAIT_MS) {
                await t.delay(HIDE_STEP_MS);
                hideWaited += HIDE_STEP_MS;
                itemAfter = readAlchemyItemId(t);
                facilityAfter = readAlchemyFacilityId(t);
                if ((itemAfter === 0 && facilityAfter === 0) || hideRound >= HIDE_ROUNDS) break;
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
            if (itemAfter !== 0 || facilityAfter !== 0) {
                // ⛔ 没隐藏 = 失败（⛔ 不 warn 完 exit 0）。
                log.warn(
                    `alchemy: hide timeout（仍显示）` +
                        `${hex(ALCHEMY_ITEM_ID_GLOBAL_ID)}=${hex(itemAfter)} / ` +
                        `${hex(ALCHEMY_FACILITY_ID_GLOBAL_ID)}=${hex(facilityAfter)}`,
                );
                t.exit(5, "alchemy: hide timeout");
                return;
            }
            log.info(
                `alchemy: hidden (${hex(ALCHEMY_ITEM_ID_GLOBAL_ID)}=${hex(itemAfter)} / ` +
                    `${hex(ALCHEMY_FACILITY_ID_GLOBAL_ID)}=${hex(facilityAfter)})`,
            );

            t.exit(0, "alchemy: done");
        });
    },
    render(rctx: RenderCtx): void {
        const state = panel;
        if (state === null) return;
        rctx.draw.rect(LAYER.x, LAYER.y, LAYER.w, LAYER.h, { fill: LAYER_BG });

        // ★ 表格格式 = **右侧材料面板的列**（素材名 / 必要 / 所持）。
        //   名左对齐 `+8`；两个数字列**右对齐**（`measure` 算宽度 ⇒ 不靠空格对）。
        const body = { font: "host", size: BODY_SIZE, fill: LAYER_FG } as const;
        /** 右对齐画一段文本（`rightX` = 右边缘；`fill` 选颜色）。 */
        const drawRight = (rightX: number, y: number, text: string, fill: string): void => {
            const style = { font: "host", size: BODY_SIZE, fill } as const;
            const width = rctx.draw.measure(text, style).width;
            rctx.draw.text(rightX - width, y, text, style);
        };

        let y = LAYER.y + LAYER_PAD;
        // ① 标题（hover 点）
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `ALCHEMY hover · 首配方 (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y})`,
            { font: "host", size: TITLE_SIZE, fill: LAYER_FG },
        );
        y += LAYER_LINE;
        // ② 成品：id / 行 / 类型
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `item ${hex(state.itemId)} (${state.itemId})  row ${state.row}  type ${state.recipeType}`,
            body,
        );
        y += LAYER_LINE;
        // ③ 表头（与右侧面板同列）
        rctx.draw.text(LAYER.x + COL_NAME_DX, y, "素材名", body);
        drawRight(LAYER.x + COL_NEED_DX, y, "必要", LAYER_FG);
        drawRight(LAYER.x + COL_HELD_DX, y, "所持", LAYER_FG);
        y += LAYER_LINE;
        // ④ 材料行：名 / 必要 / 所持（名字截到 6 字，⛔ 不溢出列；所持不足 ⇒ 红，与引擎一致）
        for (const m of state.materials) {
            rctx.draw.text(LAYER.x + COL_NAME_DX, y, clipName(m.name), body);
            drawRight(LAYER.x + COL_NEED_DX, y, String(m.count), LAYER_FG);
            drawRight(LAYER.x + COL_HELD_DX, y, String(m.held), m.held < m.count ? HELD_RED : LAYER_FG);
            y += LAYER_LINE;
        }
        // ⑤ 成品池读数（名字是池里的引擎文本；字形由宿主主 face 决定）
        rctx.draw.text(LAYER.x + LAYER_PAD, y, `rawId ${hex(state.rawId)}  name ${state.name}`, body);
        y += LAYER_LINE;
        // ⑥ 已核真值（⚠ 面板用 `√` / `×`（U+221A / U+00D7）：宿主主 face 没有 `✔`（U+2714）⇒ 会画成豆腐块）
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `expect ${hex(EXPECTED_ITEM_ID)} + ` +
                `${EXPECTED_MATERIAL_IDS.map((id) => `${hex(id)}×1`).join(" + ")} ${state.ok ? "√" : "×"}`,
            body,
        );
    },
} satisfies PluginModule;

registerPlugin(plugin);
