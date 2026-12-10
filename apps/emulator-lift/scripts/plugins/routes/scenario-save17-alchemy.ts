// scripts/plugins/routes/scenario-save17-alchemy.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`载入存档 17 → REIGN 固定 UI 底排按钮 7（STUDIO）→ ALCHEMY → hover 首配方 → 日志断言`
//   然后给 `alchemy-helper` 的锁定语义留两段**可观察的停留**（窗口档 / 日志档都能看）。
//
// ★ **面板不在这里**（2026-12-05 拆分）：HUD 归**常驻发行插件** `../alchemy-helper.ts`
//   （`--plugin alchemy-helper`）。本路由只负责"到 ALCHEMY + hover 首配方"，并打印断言读数；
//   `render` / 面板状态 / `lookup` / 材料名字 / 颜色全部在 helper 里 —— ⛔ 本文件不再有这些。
//   两个插件一起跑：`--plugin alchemy-helper --plugin scenario-save17-alchemy`。
//
// 形状照 `routes/scenario-save10-field.ts`：一条 `ctx.task` 的顺序 `await`。
// 三段组合：`bootToTitle(t)` → `loadSave(t, 17, { expect: ["REIGN.BIN"] }, titleTick)` → 本场景。
//
// 坐标 / 全局 id 的**唯一真源**（本文件不写裸 `0x…` 位置 / global 字面量 ——
// `tools/test/script-map.test.mjs` 扫 `routes/`）：
//   · 坐标 = `../lib/scene/ALCHEMY.ts`（1280×720 参考系）；
//   · global id / 配方表基址 = `../lib/engine/globals/alchemy.ts`
//     （`ALCHEMY_ITEM_ID_GLOBAL_ID` = 物品、`ALCHEMY_FACILITY_ID_GLOBAL_ID` = 施設、
//      `ALCHEMY_RECIPE_*` = 配方表；反查 / 读材料的机械步骤也在那两个函数里）；
//   · 配方类型名 `1` / `2` = `../lib/alchemy.ts`（该文件同时是 hover 解析的共享逻辑）。
//
// ★ 十六进制口径（AGE 脚本里的数值一律按 hex 印在视图里）：首配方的物品 id = 脚本里的 **`0x33`**
//   = **51 十进制**（`0x18e40 + 0x33 = 0x18e73` ⇒ 池里的 `城砦拡建圖紙Ⅰ`）。⛔ 十进制 33（`0x21`）
//   是**另一个**物品（`封錬解呪書`）。⇒ 代码里判等只写 `51`（= `0x33`），日志里用 `hex()` 打 `0x33`。
//
// ★ **两个 id 槽是两套 id 空间**（`ALCHEMY.BIN.txt:3156-3174`）：
//   · `global 0x546e03` = **物品 id**（tab 0 且 `6ba756[row]!=2` 时 = `6bab3e[row]`；tab 1/2 的列表元素）；
//   · `global 0x703e2e` = **施設 id**（tab 0 且 `6ba756[row]==2` 时 = `6bab3e[row]`）。
//   两条查的是**同一张**成品表 `6bab3e[row]`，但 id 空间不同（数值会撞：`0x33` 两边都有）。
//   ⇒ 本路由只 hover 首配方（物品行）⇒ 只轮询**物品 id**；施設槽只在超时诊断里读一次。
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
//   ③ 每次 wiggle 后读**物品 id**，直到 = `0x33`（≤5 s）；读到 ⇒ 反查 row ⇒ 读材料 ⇒ **断言**
//      （item / row / 材料必要数 与已核真值逐项相符，否则 `exit(5)`）。
//   ④ **给 helper 的正对照**（本路由的验收面，日志逐字可判；⛔ 只驱动输入，不碰 helper 逻辑）：
//      a) `delay 4 s` —— helper 应显示并锁定（日志 `driver: hold 4s（helper 应显示）`）；
//      b) hover 列表**第 2 行** `(370,245)`（行高 `0x23`、行起点 `0xC0` ⇒ 第 2 行中心 ~245）+ `delay 4 s`
//         —— helper 应打**第二条** `show/lock` 且 id 不同于首行（换物品刷新正对照）；
//         第 2 行若空 / 同 id ⇒ 再试第 3 行 `(370,280)`；仍不行 ⇒ **如实记录**"该行没有配方"，不硬失败；
//      c) move 到列表外 `(640,650)` + `delay 3 s` —— helper **不应消失**（锁定语义）；
//      d) 点右下「戻る」`(1180,610)` = **本屏自己的按钮**（ALCHEMY 唯一一条 `i12e` 的第 4 项；
//         命中矩形 `[1145,1216] × [588,633]`）。move 到按钮 → 等 2 拍（hover 重算）→ click **一次**
//         → 等 4 s + 末尾 200 ms 判据。换屏链：`3f4=1` ⇒ 脚本 `exit` ⇒ 父脚本 STUDIO ⇒ REIGN。
//         ★ 判据取**窗口末尾 200 ms**，不取 4 s 累计（点击到真正换屏之间还有 1–2 s 的退出清理）。
//         ⛔ 不用 `down`/`up`（`intent_executor` 不施加，见 `.tmp/alchemy/back-button.md`）。
//         ⛔ `(1204,650)` 是**负对照**（在按钮下沿之外 15–17 px；`i12e` 返回 -1、点击只响一声）。
//         仍不换屏 ⇒ `exit(5)` **响亮收口**（不再用「装備変更」兜底：真命中点已实测能换屏）。
//   ⑤ `t.exit(0, "driver: done")`。
//
// 用法（cwd = apps/emulator-lift；存档 017 在**第 1 页**（槽/10 = 1），翻页由 `save.ts` 自己判断）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> --present headless `
//     --skip-logo --audio off --time-limit 180 `
//     --plugin alchemy-helper --plugin scenario-save17-alchemy
//   ⚠ `--appdata` 必须是**副本**（`saves/` 是用户自维护素材；⛔ 不就地写、⛔ 不改存档）。
//
// 判据（headless）：exit 0；stderr 里 helper 应依次出现
//   ① `show/lock item 0x33 …`（首行锁定）；② 第二条 `show/lock <other id>`（换行刷新正对照）；
//   ③ `moved away 3s` 之后**没有** hide（锁定）；④ 点「戻る」`(1180,610)` 换屏 ⇒
//   `driver: 换屏成功` + `left ALCHEMY ⇒ hide`。
//   本文件的行：`driver: hover 第 2 行 …` / `driver: click 戻る …` / `driver: 换屏成功 …`。
//   没换屏 ⇒ `exit(5)`（宿主 exit 2，停因 `plugin-exit`，文案点名 `back button did not leave ALCHEMY`）。
//   ⚠ `held` 是**存档状态相关**（helper 打印 / 画表，不在这里断言）；item / row / 每槽必要数才是硬断言。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import type { AlchemyMaterial } from "../lib/plugin-alchemy-helper/alchemy.ts";

import { ALCHEMY_RECIPE_TYPE_ITEM } from "../lib/plugin-alchemy-helper/alchemy.ts";
import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitWhere } from "../lib/chains/gates.ts";
import { ALCHEMY_FACILITY_ID_GLOBAL_ID, ALCHEMY_ITEM_ID_GLOBAL_ID } from "../lib/engine/globals/alchemy.ts";
import { hex } from "../lib/format.ts";
import {
    findAlchemyRecipeRow,
    readAlchemyFacilityId,
    readAlchemyItemId,
    readAlchemyMaterials,
} from "../lib/plugin-alchemy-helper/alchemy.ts";
import { loadSave } from "../lib/chains/save.ts";
import { ALCHEMY_SCRIPTLET_JMP_POS } from "../lib/engine/positions/ALCHEMY.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/engine/positions/REIGN.ts";
import {
    ALCHEMY_BACK_BUTTON,
    ALCHEMY_FIRST_RECIPE,
    ALCHEMY_HOVER_AWAY,
    ALCHEMY_WORKSHOP_POINT,
} from "../lib/engine/scene/ALCHEMY.ts";
// ★ 按钮 7（STUDIO）的**几何真源**（`lib/scene/REIGN.ts`）：本路由只断言"点落在 studio.rect 里"，
//   ⛔ 不把矩形抄第二份（`REIGN.md` §输入点 的框表 / 两个基准平面 / `(1125,680)` 算术）。
import { REIGN_BOTTOM_BUTTONS } from "../lib/engine/scene/REIGN.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;

// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏实测 ~10 s 级；与 `scenario-save10-field.ts` 同档）。
const GATE_TIMEOUT_MS = 60000;

// 读 id 的轮询上限（值门；见文件头 ③）：`HOVER_ROUNDS × HOVER_STEP_MS = 25×200 = 5000`。

// 每次 wiggle 之间 / 之后的墙钟：ALCHEMY 进屏后 ~1 s 内列表才可命中（实测：早于此的
// 命中测试返回 -1，且"位置不变就不再重算" ⇒ 必须继续动鼠标，见文件头 ②）。
// ★ 轮数 × 步长 = 上限（25×200 = 5000 = ITEM_WAIT_MS），两个上界一致、不会提前截断。
const HOVER_STEP_MS = 200;
const HOVER_ROUNDS = 25;

// ④ 给 helper 的停留（窗口档抓屏 / 日志档看 helper 的 show-lock-refresh-hide 行）。
const HOLD_MS = 4000;
const AWAY_MS = 3000;
// 离开：点完等这么久判"换没换屏"（退出清理有 1–2 s 的尾巴，判据取末尾 200 ms）。
const BACK_WAIT_MS = 4000;
// 「戻る」点之前等 hover 重算的余量（位置变化才跑 `i12e`；2 拍 ≈ 2 帧）。
const BACK_HOVER_SETTLE_MS = 200;

// 列表第 2 / 3 行的 hover 目标 y（**驱动侧的扫描目标**，⛔ 不当成 scene 的已取证坐标）：
// 行高 = `0x23`（35）、行起点 = `0xC0`（192）⇒ 第 2 行中心 ≈ 192+35+17 = 244、第 3 行 ≈ 192+70+17 = 279。
const SECOND_ROW_Y = 245;
const THIRD_ROW_Y = 280;

// 「戻る」按钮的命中点 = **`lib/scene/ALCHEMY.ts` 的 `ALCHEMY_BACK_BUTTON`**（那里有框表 + 绘制读数）。
// ★ 负对照（不写进代码）：旧驱动试的 `(1204,650)` 在按钮下沿之外，`i12e` 返回 -1、点击只响一声。
//   读数见 `docs/03-emulator/scripts/ALCHEMY.md` §输入点。

// ---- 已核真值（**验收断言**；⛔ 不是"猜的期望值"）------------------------------------------
// 首配方期望的物品 id：脚本里的 `0x33` = **51 十进制**（不是十进制 33 —— 见文件头）。
const EXPECTED_ITEM_ID = 51;
// 该 item 的配方行（`ALINIT.BIN.txt:69-70`：`6ba75c=1`、`6bab44=0x33` ⇒ row 6）。
const EXPECTED_ROW = 6;
// 该行的材料（`ALINIT.BIN.txt:76-79`）：`0x26f`（= 623 十进制，植物の乾皮）×1、
// `0x220`（= 544 十进制，茶の魔術糸）×1。⛔ 代码里写十进制，日志里印 hex。
const EXPECTED_MATERIAL_IDS: readonly number[] = [623, 544];

/**
 * 把材料数组折成**断言日志**用的文本：`0x26f need=1 held=0, 0x220 need=1 held=5`。
 * ★ `need` = 必要数（脚本 `6c1c86`）、`held` = 当前持有（脚本 `8cebb[itemId]`；只打印，不断言）。
 * @param materials 材料槽。
 */
function materialsText(
    materials: readonly { readonly itemId: number; readonly count: number; readonly held: number }[],
): string {
    return materials.map((m) => `${hex(m.itemId)} need=${m.count} held=${m.held}`).join(", ");
}

/** 一行 hover 的读数（两个 id 槽；`0` = 该槽没写 = 这一行不是对应的配方类型）。 */
interface HoveredRow {
    readonly itemId: number;
    readonly facilityId: number;
}

/**
 * 把鼠标移到列表某一行的 `y`，并**持续 wiggle**（y 在 `y` / `y+1` 之间来回，每 200 ms 一次，
 * ≤`HOVER_ROUNDS` 轮）直到读到一个 id 或轮次用尽。
 *
 * ★ 为什么必须动：hover 命中只在"鼠标位置变化"的回调里重算（文件头 ②、`ALCHEMY.BIN.txt:204-207`）；
 *   停在同一点不会重算。
 *
 * @param t RunCtx（任务里用 `ctx.once` 拿下一拍提交 move）。
 * @param y 目标行的 y（1280×720；第 1 行 = `ALCHEMY_FIRST_RECIPE.y`）。
 * @param tag 门名前缀（`driver:row2` 等；失败文案里能看出是哪一行）。
 */
async function hoverListRow(t: RunCtx, y: number, tag: string): Promise<HoveredRow> {
    let tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, `${tag}:move`, GATE_TIMEOUT_MS, "driver");
    tick.input.move(ALCHEMY_FIRST_RECIPE.x, y);
    let itemId = 0;
    let facilityId = 0;
    for (let round = 0; round < HOVER_ROUNDS; round += 1) {
        await t.delay(HOVER_STEP_MS);
        itemId = readAlchemyItemId(t);
        facilityId = readAlchemyFacilityId(t);
        if (itemId !== 0 || facilityId !== 0) break;
        tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, `${tag}:${round}`, GATE_TIMEOUT_MS, "driver");
        tick.input.move(ALCHEMY_FIRST_RECIPE.x, y + (round % 2));
    }
    return { itemId, facilityId };
}

const plugin = {
    name: "scenario-save17-alchemy",
    start(ctx: RunCtx): void {
        // ★ 只用来判「点完 back 这 400 ms 里 ALCHEMY 还有没有在跑」：handler 只 `++`（⛔ 不读 global、
        //   不扫表）。判据 = 一次 click 之后命中计数是否**还在涨** ⇒ 没换屏才补第二次 click；
        //   若第一次就换屏（计数停住），绝不拿 `awaitWhere(ALCHEMY)` 去等一个不会来的 Tick（那会 exit 5）。
        //   ★ 采样点 = ALCHEMY **主轮询体尾的 `jmp`**（`ALCHEMY_SCRIPTLET_JMP_POS` = 0xD50，每轮一次）。
        //     ⛔ 不用 `ctx.at({script:"ALCHEMY.BIN"})` 整本订阅：2026-12-10 起该形态被 API 拒绝
        //     （`AtWhereAt` 无 script-only）；而且它会让宿主在每条 ALCHEMY 指令上跑一次 JS 回调。
        let alchemyHits = 0;
        ctx.at({ script: "ALCHEMY.BIN", pos: ALCHEMY_SCRIPTLET_JMP_POS }, (_tick, next) => {
            alchemyHits += 1;
            next();
        });

        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(
                `driver: REIGN.BIN reached (slot ${SLOT}) ⇒ 点固定 UI 底排按钮 7（STUDIO，` +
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
                    `driver: 点的坐标 (${ALCHEMY_WORKSHOP_POINT.x},${ALCHEMY_WORKSHOP_POINT.y}) 不在 ` +
                        `按钮 index=${studio.index} 的 rect (${studioRect.x},${studioRect.y}) ` +
                        `${studioRect.w}×${studioRect.h} 里（` +
                        `x∈[${studioRect.x},${studioRect.x + studioRect.w})、` +
                        `y∈[${studioRect.y},${studioRect.y + studioRect.h})）`,
                );
                t.exit(5, "driver: workshop point outside studio button");
                return;
            }

            // ① REIGN：在**读输入段**提交 move，下一拍提交 click（输入排队、一读点最多落地一条）。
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

            // ② 换屏链（REIGN → SYSTEM4 → STUDIO → ALCHEMY）走完 = 当前脚本变成 ALCHEMY.BIN。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:alchemy", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ② hover 首配方：位置**必须真的变**（脚本在位置没变时整段跳过命中判定），
            //    而进屏后 ~1 s 内命中测试还会返回 -1（列表尚未可命中）⇒ 在行内**持续** wiggle
            //    （y 在 205/206 之间来回，始终落在同一行），直到读到 id 或轮次用尽。
            const first = await hoverListRow(t, ALCHEMY_FIRST_RECIPE.y, "driver:hover1");
            const itemId = first.itemId;

            // ③ 值门：**物品 id** 直到 = 首配方的 `0x33`（≤5 s）；超时 = 响亮收口（贴读数）。
            if (itemId !== EXPECTED_ITEM_ID) {
                log.warn(
                    `driver: 没读到首配方的物品 id（期望 ${hex(EXPECTED_ITEM_ID)}；读 ` +
                        `${hex(ALCHEMY_ITEM_ID_GLOBAL_ID)}=${hex(itemId)}、` +
                        `${hex(ALCHEMY_FACILITY_ID_GLOBAL_ID)}=${hex(first.facilityId)}）`,
                );
                t.exit(5, "driver: item id not found");
                return;
            }

            // ④ 反查配方行 → 读材料：**读失败响亮收口**（宿主对 task 未捕获异常只 log+忽略，
            //    ⛔ 不 catch 会静默死任务、最后变成 time-limit；仍然不把失败吞成 0）。
            let row = 0;
            let materials: AlchemyMaterial[] = [];
            try {
                row = findAlchemyRecipeRow(t, itemId, ALCHEMY_RECIPE_TYPE_ITEM);
                if (row !== 0) materials = readAlchemyMaterials(t, row);
            } catch (err) {
                log.warn(`driver: 读配方 / 材料失败（item=${hex(itemId)}）：${String(err)}`);
                t.exit(5, "driver: recipe read failed");
                return;
            }

            // ★ 主日志行（headless 判据，格式逐字固定）。
            log.info(
                `driver: item=${hex(itemId)} (dec ${itemId}) row=${row} type=${ALCHEMY_RECIPE_TYPE_ITEM} ` +
                    `materials=${materialsText(materials)}`,
            );

            // ⑤ 断言：item == 0x33、row == 6、材料含 0x26f×1 / 0x220×1。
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
            const ok = itemId === EXPECTED_ITEM_ID && row === EXPECTED_ROW && materialOk;
            if (!ok) {
                log.warn(
                    `driver: 与已核真值不符（期望 item=${hex(EXPECTED_ITEM_ID)} type=` +
                        `${ALCHEMY_RECIPE_TYPE_ITEM} row=${EXPECTED_ROW} materials=` +
                        `${EXPECTED_MATERIAL_IDS.map((id) => `${hex(id)}×1`).join(",")}；读到 ` +
                        `item=${hex(itemId)} row=${row} materials=${materialsText(materials)}）`,
                );
                t.exit(5, "driver: recipe mismatch");
                return;
            }

            // ⑥ 给 helper 的正对照（**本路由的验收面**；面板 / 刷新 / 清屏全是 helper 的事）。
            //    a) 停 4 s：helper 应在这段时间里显示并锁定（hover 已命中首配方）。
            log.info("driver: hold 4s（helper 应显示）");
            await t.delay(HOLD_MS);

            //    b) **换物品刷新**正对照：hover 列表第 2 行 ⇒ helper 应打**第二条** show/lock 且 id 不同。
            //       第 2 行空 / 同 id ⇒ 再试第 3 行；仍不行 ⇒ 如实记录"该行没有配方"（⛔ 不硬失败）。
            log.info(
                `driver: hover 第 2 行 (${ALCHEMY_FIRST_RECIPE.x},${SECOND_ROW_Y}) ⇒ ` +
                    `期望 helper 刷新（id ≠ ${hex(itemId)}）`,
            );
            let second = await hoverListRow(t, SECOND_ROW_Y, "driver:row2");
            log.info(`driver: 第 2 行读数 item=${hex(second.itemId)} facility=${hex(second.facilityId)}`);
            let refreshed = second.facilityId !== 0 || (second.itemId !== 0 && second.itemId !== itemId);
            if (refreshed) {
                await t.delay(HOLD_MS);
            } else {
                log.info(
                    `driver: 第 2 行没有新配方（item=${hex(second.itemId)} facility=${hex(second.facilityId)}）` +
                        ` ⇒ 试第 3 行 (${ALCHEMY_FIRST_RECIPE.x},${THIRD_ROW_Y})`,
                );
                second = await hoverListRow(t, THIRD_ROW_Y, "driver:row3");
                log.info(`driver: 第 3 行读数 item=${hex(second.itemId)} facility=${hex(second.facilityId)}`);
                refreshed = second.facilityId !== 0 || (second.itemId !== 0 && second.itemId !== itemId);
                if (refreshed) {
                    await t.delay(HOLD_MS);
                } else {
                    log.info("driver: 第 2/3 行都没有可 hover 的配方（如实记录，不硬失败）");
                }
            }
            if (refreshed) {
                log.info("driver: 换行刷新正对照就绪（helper 应已打第二条 show/lock）");
            }

            //    c) 移到列表外：id 回 0，但 helper **不应消失**（锁定语义）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:away", GATE_TIMEOUT_MS, "driver");
            tick.input.move(ALCHEMY_HOVER_AWAY.x, ALCHEMY_HOVER_AWAY.y);
            await t.delay(AWAY_MS);
            log.info("driver: moved away 3s（helper 应仍锁定）");

            //    d) **离开 ALCHEMY**：点右下「戻る」（**本屏自己的按钮**，不是公共 UI）。
            //
            //       ★ 处理点（静态）：ALCHEMY 唯一的一条 `i12e`（`label_0000d70`，`ALCHEMY.BIN.txt:210`）
            //         的**第 4 项**；点击分派 `label_00002534` → `label_000028a8`（`3f7==4`）
            //         ⇒ `3f4=1`（主轮询体退出）⇒ 脚本 `exit` ⇒ 父脚本 `STUDIO.BIN` ⇒ 换屏回 REIGN。
            //         命中矩形 `[1145,1216] × [588,633]`（框表 `[0,0x47,0,0x2d]` + 基准 `(0x479,0x24c)`）。
            //       ★ 旧点 `(1204,650)` 的教训（2026-12-05 A–D 实测）：它在按钮**下沿之外**，
            //         `i12e` 返回 -1（`local 3f7 = 0xffffffff`）⇒ 点击只响一声提示音，不换屏。
            //         加"再点一次 / 按住 / 先等 2 拍"都没用（都是同一个 -1）⇒ **是坐标错，不是时序**。
            //       ★ 序列（E/F 实测，两者都能换屏）：`move 到按钮 → 等 2 拍 → click 一次`。
            //         · hover 不是可选项：点击分派读的是 `3f7`（hover 下标），而它只在"鼠标位置变化"
            //           的回调里重算（`ALCHEMY.BIN.txt:204-210`）⇒ 必须先 move 到按钮；
            //         · 按下时长不用管：`input.click` 由 executor 拆成"臂上 → ≥1 个 CursorPos 读点后按下
            //           → ≥2 个 KeyLevel 读点（+2 个 guest 回调）后抬起"（`pointer_core.h:115-141`）；
            //         · ⛔ 不用 `down`/`up`：`intent_executor.cpp:85-89` **不施加**它们（停队首、不丢），
            //           实测状态永远停在 `queued`（D 实验）⇒ 还会把后面的 click 一起堵住。
            //           ④ 不装 `{script:"REIGN.BIN"}` / `{script:"STUDIO.BIN"}` 的计数订阅了：2026-12-10 起
            //              `ctx.at` 拒绝 script-only 形态（`AtWhereAt`）；这两条只是诊断计数，换屏判据
            //              = ALCHEMY 主轮询体尾 `jmp` 的命中是否停住（见上）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:back-move", GATE_TIMEOUT_MS, "driver");
            tick.input.move(ALCHEMY_BACK_BUTTON.x, ALCHEMY_BACK_BUTTON.y);
            // 位置变化 → 下一次鼠标回调里 `i12e` 重算；留 2 拍余量（A/B 实测：点前不等也能换屏，
            // 这一步只是把"命中已重算"的余量留足）。
            await t.delay(BACK_HOVER_SETTLE_MS);
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:back-click", GATE_TIMEOUT_MS, "driver");
            const hitsBeforeBack = alchemyHits;
            tick.input.click(ALCHEMY_BACK_BUTTON.x, ALCHEMY_BACK_BUTTON.y);
            log.info(
                `driver: click 戻る @ (${ALCHEMY_BACK_BUTTON.x},${ALCHEMY_BACK_BUTTON.y})` +
                    `（move → 等 ${BACK_HOVER_SETTLE_MS} ms → click 一次；下一步等 ${BACK_WAIT_MS / 1000}s）`,
            );
            await t.delay(BACK_WAIT_MS);
            // ★ 换没换屏看**末尾 200 ms** 的命中，不看 4 s 累计：点下去到真正换屏之间还有 1–2 s 的
            //   退出清理（2026-12-05 实测：E/F 的 4 s 内 ALCHEMY 命中 +46600 级；那是**每条指令**的
            //   旧计数口径 —— 现在采样点是主轮询体尾的 `jmp`，量级小得多，但"停 / 没停"判据不变）。
            const hitsEnd = alchemyHits;
            await t.delay(200);
            if (alchemyHits !== hitsEnd) {
                log.warn(
                    `driver: 戻る 没换屏（${BACK_WAIT_MS} ms 内 ${alchemyHits - hitsBeforeBack} 次 ` +
                        "ALCHEMY 主轮询体命中、末尾 200 ms 仍在跑）" +
                        " ⇒ 命中点 / 序列退化，响亮收口",
                );
                t.exit(5, "driver: back button did not leave ALCHEMY");
                return;
            }
            log.info(
                `driver: 换屏成功（末尾 200 ms 没有 ALCHEMY 命中；${BACK_WAIT_MS} ms 内 ` +
                    `${alchemyHits - hitsBeforeBack} 次 = 退出清理的尾巴）⇒ helper 应已 hide`,
            );
            const itemAfter = readAlchemyItemId(t);
            log.info(
                `driver: 离开尝试结束，物品槽=${hex(itemAfter)}` +
                    `${itemAfter === 0 ? "（已清）" : "（仍在 ALCHEMY、hover 仍在？）"}` +
                    "；helper 的 hide 行由它自己判",
            );
            t.exit(0, "driver: done");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
