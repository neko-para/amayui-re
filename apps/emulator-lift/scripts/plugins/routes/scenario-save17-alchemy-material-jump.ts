// scripts/plugins/routes/scenario-save17-alchemy-material-jump.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`载入存档 17 → REIGN 固定 UI 按钮 7（STUDIO）→ ALCHEMY → hover 首配方（HUD 出现）
//   → 点**第一个材料行**的 `[资料]` 按钮 → INFO.BIN（helper 在 ALCHEMY 内部用 `tick.scriptlet` 加载）
//   → helper 自动点 INFO 第 4 行（アイテム）→ INFOIT.BIN → helper 写 tab / 滚动首行 / 点目标行 →
//   本驱动在 INFOIT 的拍上读 `tick.local` 并把读数与**独立的 tab 判据**（全局表）对账`。
//
// ★ **一次 run 同时覆盖两个插件**：`--plugin alchemy-helper --plugin scenario-save17-alchemy-material-jump`。
//   · 跳转**不在本文件里**：`alchemy-helper.ts` 在 ALCHEMY 的输入读点读 local（光标 / 按钮位），
//     边沿 `0 → 1` 且落在第 `i` 个材料按钮矩形 ⇒ 记 `pendingJumpMaterial = materials[i].itemId`，
//     下一次 ALCHEMY 主轮询体尾 `jmp`（0xD50）用 `tick.scriptlet([callScript INFO, callGuest 0x283C])`
//     提交；本文件只负责把鼠标**点上去**。
//   · 本驱动的判据（stderr，逐字）：
//       ① `driver: INFO.BIN reached (pos=0x…)`；
//       ② `driver: INFOIT.BIN reached (pos=0x…)`；
//       ③ `driver: material jump verified tab=T row=R first=F visible=1`；
//       ④ `driver: material select verified selected=0x… row=R first=F item=0x…`（`local 0xB3F6` == 材料 id）；
//     ⛔ 无 `gate timeout`、⛔ 无 `Depth が不正です` / `MessageBoxA`。
//
// ★ **为什么 tab 的判据是"全局表"而不是 helper 的日志**：本驱动的 `ctx.at` 与 helper 的
//   `ctx.at` 是同一条链上的两个 handler（helper 先注册），本驱动看不到 helper 的日志。⇒ 用
//   **引擎自己的算法**独立算一遍：`tabOf(id) = 6ff5ac[55a685[id]]`（先判 `55b625[id] != 0`，
//   见 `lib/engine/globals/info.ts` 的 INFOIT 段 + `INFOIT.BIN.txt:602-618`）。它和 helper 的
//   "扫 INFOIT 的 local 列表"是**两条不同的路**：两者对得上，才说明 helper 扫到的是同一个 tab。
//
// ★ **为什么读 local 要放在 `at` handler 里**：`Tick.local` 只在产生它的那次入口内有效
//   （`plugin.d.ts`：跨入口读 `local` ⇒ `stale_tick`）⇒ handler 里把读数搬进模块级变量，
//   task 侧只读那些变量。
//
// 用法（cwd = apps/emulator-lift；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata `
//     --present headless --skip-logo --audio off --time-limit 240 `
//     --plugin alchemy-helper --plugin scenario-save17-alchemy-material-jump
//   窗口档抓屏（`{frame}` 省略 = 每帧覆盖同一张 BMP，最后一张就是退出前的画面）：
//   … --present window --present-screenshot ..\..\.tmp\infoit\jump.bmp …
//
// 失败 ⇒ `exit(5)`（门超时走 `lib/gates.ts`；对账失败 / 没读到材料 / 找不到行都显式 `exit(5)`）。

import type { PluginModule, RunCtx, Tick } from "@amayui/lift-plugin";

import type { AlchemyHoverInfo } from "../lib/plugin-alchemy-helper/alchemy.ts";

import { resolveAlchemyHover } from "../lib/plugin-alchemy-helper/alchemy.ts";
import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition, awaitWhere } from "../lib/chains/gates.ts";
import { INFOIT_CATEGORY_TAB_GLOBAL_ID, INFOIT_ITEM_CATEGORY_GLOBAL_ID, INFOIT_ITEM_FLAG_GLOBAL_ID } from "../lib/engine/globals/info.ts";
import { readIntGlobal } from "../lib/engine/read.ts";
import { hex } from "../lib/format.ts";
import { readAlchemyFacilityId, readAlchemyItemId } from "../lib/plugin-alchemy-helper/alchemy.ts";
import {
    INFOIT_LIST_LOCAL_BASE,
    INFOIT_LIST_STRIDE,
    INFOIT_PAGE_ROWS,
    INFOIT_SCROLL_LOCAL_ID,
    INFOIT_SELECTED_LOCAL_ID,
    INFOIT_TAB_COUNT,
    INFOIT_TAB_COUNT_LOCAL_BASE,
    INFOIT_TAB_LOCAL_ID,
    INFOIT_THUMB_Y_LOCAL_ID,
} from "../lib/engine/locals/infoit.ts";
import { ALCHEMY_INPUT_READ_POS } from "../lib/engine/positions/ALCHEMY.ts";
import { INFO_READ_INPUT_HI, INFO_READ_INPUT_LO } from "../lib/engine/positions/INFO.ts";
import { INFOIT_READ_INPUT_HI, INFOIT_READ_INPUT_LO, INFOIT_SCRIPTLET_JMP_POS } from "../lib/engine/positions/INFOIT.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/engine/positions/REIGN.ts";
import { loadSave } from "../lib/chains/save.ts";
import { ALCHEMY_FIRST_RECIPE, ALCHEMY_HELPER_MATERIAL_BUTTONS, ALCHEMY_WORKSHOP_POINT } from "../lib/engine/scene/ALCHEMY.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;

// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏 / INFO / INFOIT 实测 ~10 s 级）。
const GATE_TIMEOUT_MS = 60000;

// 进 ALCHEMY 后的 settle：回调登记 + 列表可命中（`ALCHEMY.md` §输入点：进屏 ~1 s 内命中测试返回 -1）。
const ENTRY_SETTLE_MS = 1000;

// hover 与 click 之间的墙钟：位置变化 → 下一次鼠标回调里重算；200 ms 覆盖数个 50 ms 回调。
const HOVER_SETTLE_MS = 200;

// hover 首配方的 wiggle：每 200 ms 改一次 y（位置变化才重算），≤25 轮 / 5 s。
const HOVER_STEP_MS = 200;
const HOVER_ROUNDS = 25;

// 读到 id 后再等 helper 的 200 ms 解析 / 下一个 `at`（`POLL_MS`）⇒ 给它四拍。
const PANEL_SETTLE_MS = 800;

// INFOIT 到屏后等 helper 的两拍（phase 3 扫表 + phase 4 写首行/重画），再留出点行的释放闸门
// （phase 5 click → phase 6 读 0xB3F6；正常 <400 ms）：2 s 富余。
const JUMP_SETTLE_MS = 2000;

// 等"在 INFOIT 拍上采样到 tab/scroll + 扫到材料行"的轮询（100 ms × 40 = 4 s）。
const SAMPLE_POLL_MS = 100;
const SAMPLE_POLL_ROUNDS = 40;

// 窗口档抓屏留窗（静态屏只在重画时 Present；3 s 足够覆盖若干帧，也不拖长 headless 判据）。
const SHOT_HOLD_MS = 3000;

/**
 * thumb 轨道顶部 y（`local 0x3F6` 的初始值：`0x24F4` 在 `a444 = 0` / 单页时写 `0x7A`）。
 * ★ **只用来断言"不贴顶"**：`first > 0` 时 thumb 必须已经离开顶部（引擎在 `0x1B14` 里自己算），
 *   ⛔ 不在这里抄 thumb 公式，也不判具体百分比。
 * ★ 写十进制 122：`routes/` 里不许出现裸 `0x…`（`tools/test/script-map.test.mjs`），十六进制只在注释里。
 */
const INFOIT_THUMB_TOP_Y = 122;

/** 第一个材料按钮的中心（矩形真源 = `lib/scene/ALCHEMY.ts`；这里只算中心，⛔ 不另抄坐标）。 */
const MATERIAL_BUTTON_CENTER = {
    x: ALCHEMY_HELPER_MATERIAL_BUTTONS[0].x + Math.trunc(ALCHEMY_HELPER_MATERIAL_BUTTONS[0].w / 2),
    y: ALCHEMY_HELPER_MATERIAL_BUTTONS[0].y + Math.trunc(ALCHEMY_HELPER_MATERIAL_BUTTONS[0].h / 2),
} as const;

// ---- INFOIT 的 local 采样（`at` handler 写、task 读；见文件头"为什么读 local 要放在 at handler 里"）--
/** 最近一拍 INFOIT 的 tab（`local 0xA44C`）。 */
let sampledTab = -1;
/** 最近一拍 INFOIT 的滚动首行（`local 0xA444`）。 */
let sampledScroll = -1;
/** 最近一拍 INFOIT 的 thumb 顶 y（`local 0x3F6`；**只记录**，位置对不对看截图 —— 引擎自己算它）。 */
let sampledThumbY = -1;
/** 最近一拍 INFOIT 的**选中物品 id**（`local 0xB3F6`；点行由引擎写，进屏清 0）。 */
let sampledSelected = -1;
/** 请求 handler 在下一次命中时扫一遍列表（one-shot）。 */
let introspectRequest = false;
/** 扫描结果：材料在哪个 tab / 行、该 tab 项数（`-1` = 还没扫到 / 不在列表里）。 */
let foundTab = -1;
let foundRow = -1;
let foundCount = -1;
/** 扫描用的目标 id（task 填；`0` = 不扫）。 */
let introspectItem = 0;

/** 在 INFOIT 当前 local 里找 `id`（T = 0..7、R < `0xA43C[T]`）。只在 `at` handler 里调用。 */
function scanInfoitFor(tick: Tick, id: number): void {
    foundTab = -1;
    foundRow = -1;
    foundCount = -1;
    for (let tab = 0; tab < INFOIT_TAB_COUNT; tab += 1) {
        const count = tick.local.int(INFOIT_TAB_COUNT_LOCAL_BASE + tab);
        if (count === undefined || count <= 0) continue;
        const base = INFOIT_LIST_LOCAL_BASE + INFOIT_LIST_STRIDE * tab;
        for (let row = 0; row < count; row += 1) {
            if (tick.local.int(base + row) !== id) continue;
            foundTab = tab;
            foundRow = row;
            foundCount = count;
            return;
        }
    }
}

/** 某行可见所需的滚动首行（与 `alchemy-helper` 同一公式，但这里只用于**判可见**）。 */
function firstRowFor(row: number, count: number): number {
    const page = count <= INFOIT_PAGE_ROWS ? count : INFOIT_PAGE_ROWS;
    return Math.max(0, Math.min(row, count - page));
}

/**
 * 引擎自己的 tab 判据：`tabOf(id) = 6ff5ac[55a685[id]]`（先判 `55b625[id] != 0`）。
 * @returns tab（`0..7`）；不是物品 / 分类码越界 ⇒ `-1`。
 */
function expectedTabOf(ctx: RunCtx, itemId: number): number {
    if (readIntGlobal(ctx, INFOIT_ITEM_FLAG_GLOBAL_ID + itemId) === 0) return -1;
    const category = readIntGlobal(ctx, INFOIT_ITEM_CATEGORY_GLOBAL_ID + itemId);
    if (category < 0) return -1;
    return readIntGlobal(ctx, INFOIT_CATEGORY_TAB_GLOBAL_ID + category);
}

const plugin = {
    name: "scenario-save17-alchemy-material-jump",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清模块级采样（⛔ 不让上一次的读数冒充这一次）。
        sampledTab = -1;
        sampledScroll = -1;
        sampledThumbY = -1;
        sampledSelected = -1;
        introspectRequest = false;
        foundTab = -1;
        foundRow = -1;
        foundCount = -1;
        introspectItem = 0;

        // ★ INFOIT 的 local 采样点 = 主循环尾的 `jmp`（每轮一次；与 helper 的跳转入口同一个点）。
        //   只读 2 格 local；`introspectRequest` 时多扫一遍列表（739 次读，最多一次）。
        ctx.at({ script: "INFOIT.BIN", pos: INFOIT_SCRIPTLET_JMP_POS }, (tick, next) => {
            sampledTab = tick.local.int(INFOIT_TAB_LOCAL_ID) ?? -1;
            sampledScroll = tick.local.int(INFOIT_SCROLL_LOCAL_ID) ?? -1;
            sampledThumbY = tick.local.int(INFOIT_THUMB_Y_LOCAL_ID) ?? -1;
            sampledSelected = tick.local.int(INFOIT_SELECTED_LOCAL_ID) ?? -1;
            if (introspectRequest) {
                introspectRequest = false;
                if (introspectItem !== 0) scanInfoitFor(tick, introspectItem);
            }
            next();
        });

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

            // ③ 进 ALCHEMY：settle 1 s 再 hover 首配方（必须 wiggle：只在位置变化时重算 hover）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:alchemy", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)})`);
            // ★ `tick.now` 是快照（允许跨入口读）；guest 读走 RunCtx。
            await t.delay(ENTRY_SETTLE_MS);
            let itemId = 0;
            let facilityId = 0;
            for (let round = 0; round < HOVER_ROUNDS; round += 1) {
                tick = await awaitWhere(
                    t,
                    { script: "ALCHEMY.BIN" },
                    `driver:alchemy-hover:${round}`,
                    GATE_TIMEOUT_MS,
                    "driver",
                );
                tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y + (round % 2));
                await t.delay(HOVER_STEP_MS);
                itemId = readAlchemyItemId(t);
                facilityId = readAlchemyFacilityId(t);
                if (itemId !== 0 || facilityId !== 0) break;
            }
            if (itemId === 0 && facilityId === 0) {
                log.warn(
                    `driver: hover (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y}) ` +
                        `${HOVER_ROUNDS} 轮没读到 id ⇒ exit(5)`,
                );
                t.exit(5, "driver: alchemy hover");
                return;
            }
            log.info(`driver: hover 首配方 ⇒ item=${hex(itemId)} facility=${hex(facilityId)}（等 helper HUD）`);
            await t.delay(PANEL_SETTLE_MS);

            // ④ 解析首配方的**材料**（与 helper 同一份读法）：第一个材料 = 第一个按钮的目标。
            const hover: AlchemyHoverInfo | undefined = resolveAlchemyHover(t);
            if (hover === undefined || hover.materials.length === 0) {
                log.warn(
                    `driver: hover 解析不到材料（row=${hover === undefined ? "none" : String(hover.row)}）⇒ exit(5)`,
                );
                t.exit(5, "driver: no material");
                return;
            }
            const materialId = hover.materials[0].itemId;
            log.info(
                `driver: 首材料 = ${hex(materialId)}（row=${hover.row} materials=${hover.materials.length}）` +
                    ` ⇒ 点第一个 [资料] 按钮`,
            );

            // ⑤ 点 helper 的材料按钮：在**输入读点**上 move → 200 ms → 同一个点上 click。
            tick = await awaitWhere(
                t,
                { script: "ALCHEMY.BIN", pos: ALCHEMY_INPUT_READ_POS },
                "driver:material-button-move",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.move(MATERIAL_BUTTON_CENTER.x, MATERIAL_BUTTON_CENTER.y);
            await t.delay(HOVER_SETTLE_MS);
            tick = await awaitWhere(
                t,
                { script: "ALCHEMY.BIN", pos: ALCHEMY_INPUT_READ_POS },
                "driver:material-button-click",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.click(MATERIAL_BUTTON_CENTER.x, MATERIAL_BUTTON_CENTER.y);
            log.info(
                `driver: click [资料] @ (${MATERIAL_BUTTON_CENTER.x},${MATERIAL_BUTTON_CENTER.y})` +
                    "（helper 在下一轮主轮询体尾的 jmp 提交 scriptlet）⇒ 等 INFO.BIN",
            );

            // ⑥ 等 INFO 子帧（helper 的 scriptlet `callScript INFO` 生效 ⇒ 当前脚本换成 INFO.BIN）。
            tick = await awaitPosition(
                t,
                "INFO.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                "driver:info",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: INFO.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ⑦ 等 INFOIT（helper 自动点了 INFO 第 4 行 ⇒ INFO `call-script` 起子帧）。
            tick = await awaitPosition(
                t,
                "INFOIT.BIN",
                INFOIT_READ_INPUT_LO,
                INFOIT_READ_INPUT_HI,
                "driver:infoit",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: INFOIT.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ⑧ 等 helper 的三拍（phase 3 扫表 + phase 4 写首行/重画 + phase 5/6 点行/读 0xB3F6），
            //   再在 INFOIT 拍上采样。
            await t.delay(JUMP_SETTLE_MS);
            introspectItem = materialId;
            introspectRequest = true;
            for (let round = 0; round < SAMPLE_POLL_ROUNDS; round += 1) {
                if (
                    foundTab >= 0 &&
                    sampledTab >= 0 &&
                    sampledScroll >= 0 &&
                    sampledSelected === materialId
                ) {
                    break;
                }
                await t.delay(SAMPLE_POLL_MS);
            }
            if (sampledTab < 0 || sampledScroll < 0) {
                log.warn(`driver: 在 INFOIT 拍上读不到 local（tab=${sampledTab} scroll=${sampledScroll}）⇒ exit(5)`);
                t.exit(5, "driver: infoit locals");
                return;
            }
            if (foundTab < 0) {
                log.warn(`driver: INFOIT 的 8 个 tab 列表里找不到材料 ${hex(materialId)} ⇒ exit(5)`);
                t.exit(5, "driver: material not in infoit");
                return;
            }
            // ⑨ 三个对账：helper 扫到的 tab == 全局表的 tab；本地 tab == 那个；首行 == 公式值。
            const wantTab = expectedTabOf(t, materialId);
            const wantFirst = firstRowFor(foundRow, foundCount);
            const visible = foundRow >= sampledScroll && foundRow < sampledScroll + INFOIT_PAGE_ROWS;
            if (wantTab < 0 || wantTab !== foundTab) {
                log.warn(
                    `driver: tab 对账失败 —— 全局表 6ff5ac[55a685[${hex(materialId)}]]=${wantTab}` +
                        ` / INFOIT 列表=${foundTab} ⇒ exit(5)`,
                );
                t.exit(5, "driver: tab mismatch");
                return;
            }
            if (sampledTab !== foundTab) {
                log.warn(
                    `driver: INFOIT 的 tab local=${sampledTab} ≠ 材料所在 tab ${foundTab}` +
                        "（helper 没写进 tab？）⇒ exit(5)",
                );
                t.exit(5, "driver: tab local mismatch");
                return;
            }
            if (sampledScroll !== wantFirst) {
                log.warn(
                    `driver: INFOIT 的滚动 local=${sampledScroll} ≠ 期望首行 ${wantFirst}` +
                        `（row=${foundRow} count=${foundCount}）⇒ exit(5)`,
                );
                t.exit(5, "driver: scroll mismatch");
                return;
            }
            if (!visible) {
                log.warn(
                    `driver: row=${foundRow} 不在可见窗 [${sampledScroll}, ${sampledScroll + INFOIT_PAGE_ROWS}) ⇒ exit(5)`,
                );
                t.exit(5, "driver: row not visible");
                return;
            }
            // ★ **thumb 不贴顶**：`first > 0`（列表已滚过）而 `0x3F6` 还是顶部值 ⇒ "只写 a444、没让引擎
            //   重算 3f6" 的那种实现会在这里红。⛔ 不重抄公式（与 `alchemy-helper` 同一口径：只调 0x1B14）。
            if (sampledScroll > 0 && sampledThumbY <= INFOIT_THUMB_TOP_Y) {
                log.warn(
                    `driver: first=${sampledScroll} > 0 但 thumb 贴在轨道顶部（local ${hex(INFOIT_THUMB_Y_LOCAL_ID)}=${sampledThumbY}` +
                        ` ≤ 0x${INFOIT_THUMB_TOP_Y.toString(16)}）⇒ 引擎没有重算 thumb ⇒ exit(5)`,
                );
                t.exit(5, "driver: thumb at top");
                return;
            }
            log.info(
                `driver: material jump verified tab=${sampledTab} row=${foundRow} first=${sampledScroll} ` +
                    `visible=1 count=${foundCount} item=${hex(materialId)} thumbY=${sampledThumbY}`,
            );
            // ⑨' **选中**：helper 点的是这一行 ⇒ 引擎的点击分派（抬起时）把 `local 0xB3F6` 写成该行
            //    的物品 id。判据 = 独立采样值 == 材料 id（helper 自己的读数是另一条路：同一个 local）。
            if (sampledSelected !== materialId) {
                log.warn(
                    `driver: 选中对账失败 —— local ${hex(INFOIT_SELECTED_LOCAL_ID)}=${sampledSelected < 0 ? "none" : hex(sampledSelected)}` +
                        ` ≠ 材料 ${hex(materialId)}（row=${foundRow}）⇒ exit(5)`,
                );
                t.exit(5, "driver: selected mismatch");
                return;
            }
            log.info(
                `driver: material select verified selected=${hex(sampledSelected)} row=${foundRow} ` +
                    `first=${sampledScroll} item=${hex(materialId)}`,
            );

            // ⑩ 窗口档抓屏留窗（`--present-screenshot` 每帧覆盖同一张 BMP ⇒ 最后一张就是这一屏）。
            await t.delay(SHOT_HOLD_MS);
            t.exit(0, "driver: alchemy material jump");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
