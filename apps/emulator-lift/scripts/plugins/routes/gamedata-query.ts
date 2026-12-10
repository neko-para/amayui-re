// scripts/plugins/routes/gamedata-query.ts —— **测试驱动**：读档后按 id 查询游戏数据（v2）
// ★ **不是发行插件**（分类见 README「目录里哪些是发行内容」）；只服务 CTest / 手工复现。
//
// 口径（用户 2026-12-05 新口径，见 `.tmp/gamedata-query/design-v2.md`）：
//   · 只按 **id** 查（`"<kind>:<id>"`），**不做名称反查 / 字符映射**（日 ↔ 中不是双射）；
//   · 读出来的 `name` 是**池里的引擎文本**；玩家看到的简体字形由宿主主 face 决定
//     ⇒ `render` 用 `font: "host"`（Amayui CN，与 GDI / 游戏文本同一份）画面板；
//   · headless **不会调 render**（宿主 `run_app.cpp` 的 headless 分支）⇒ **日志是 headless 判据**，
//     render 只是"窗口档的完备性"：`--present window` 时人能看到同一批文本。
//
// 形状照 `routes/scenario-save10-field.ts`：一条 `ctx.task` 的
//   `bootToTitle(t)` → `loadSave(t, slot, { expect: ["FIELD.BIN"] }, titleTick)` → 逐条查询
//   → 存模块状态（供 render 画）→ `await t.delay(PANEL_HOLD_MS)` → `ctx.exit(0)`。
//
// 配置（唯一取配置入口 = `../settings.ts`；⛔ 不在这里自己解析 config / params）：
//   · `save.slot`（number；config 域 `save`）—— 与 `routes/load-save.ts` 同一个 `slotSetting`；
//   · `gamedata.queries`（`string[]` 或逗号串；config 域 `gamedata`）—— 元素 = `"<kind>:<id>"`，
//     `kind ∈ item | building | unit | skill`；按 **kind 前缀之后的第一个 `:`** 切。
//   · 命令模板（外层必须是"域 → key"，⛔ 不能直接写 `{"queries":[…]}`）：
//       --plugin-param '{"save":{"slot":10},"gamedata":{"queries":["item:1","skill:1","skill:10"]}}'
//
// 日志（宿主一行一条、有界 100 行 ⇒ `queries` 上限 `MAX_QUERIES`）：
//   `gamedata: item id=1 raw=0x18e41 name="青銅導鍵"`
//   `gamedata: skill id=10 => (none)`            ← 空槽 / 越界 / building `【` 标签都走这条
//   `gamedata: done queries=N misses=M`
// ★ 读池失败（宿主 `TypeError`，如 `bad_record` / `id_out_of_range`）**不 catch**：
//   让它把 Run 打成 failed（响亮），⛔ 不伪装成"这一格没有名字"。

import type { PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { KIND_INFO, lookup } from "../lib/gamedata.ts";
import type { GamedataKind } from "../lib/gamedata.ts";
import { loadSave, validateLoadSave } from "../lib/chains/save.ts";
import { openConfigDomain, slotSetting, textListSetting } from "../settings.ts";

/** 载入**落点**（工具不猜）：存档落在 FIELD 地图。 */
const EXPECT: string[] = ["FIELD.BIN"];

/** 配置域（`<--appdata>/plugin-config.json` 的 `domains.<id>`；`--plugin-param` 同域覆盖）。 */
const SAVE_DOMAIN = "save";
const GAMEDATA_DOMAIN = "gamedata";

/** 一次 run 最多几条查询（宿主日志 100 行上限）。 */
const MAX_QUERIES = 20;

/** 查询完到退出之间留的时间（窗口档给玩家看面板；headless 也会走这段墙钟）。 */
const PANEL_HOLD_MS = 4000;

// ---- 面板几何（1280×720 参考系；render 只在窗口档跑）----------------------------
const PANEL_X = 40;
const PANEL_Y = 40;
const PANEL_W = 760;
const PANEL_PAD = 12;
const PANEL_LINE = 22;
const PANEL_FONT = 16;
const PANEL_TITLE_FONT = 18;
const PANEL_BG = "#000000CC";
const PANEL_FG = "#F0F0F0";

/** 面板状态（task 填；render 每帧读）。`null` = 还没查完 / 本轮没跑起来。 */
interface PanelState {
    readonly title: string;
    readonly lines: readonly string[];
}

let panel: PanelState | null = null;

/** 一条解析好的查询。 */
interface Query {
    /** 日志里原样回放的查询串。 */
    readonly text: string;
    readonly kind: GamedataKind;
    /** `:<id>` 的 id（`Number(raw)`；非整数 / 越界由 `lookup` 判 `undefined`）。 */
    readonly id: number;
    /** `:<id>` 的原样文本（日志用，错误输入时不至于打成 `NaN`）。 */
    readonly idText: string;
}

/**
 * 类别校验（运行时；类型层只有四个值，但查询串来自配置）。
 * @param text 查询串里的类别部分。
 */
function isKind(text: string): text is GamedataKind {
    return Object.prototype.hasOwnProperty.call(KIND_INFO, text);
}

/**
 * 解析一条查询串（**参数非法 ⇒ throw**；不猜、不跳过）。
 *
 * ★ 用 `indexOf` + `slice` 手切，⛔ **不要正则字面量**：宿主沙箱的 `JS_NewContextRaw`
 *   没有装 `RegExp`（用了会在**运行期装载**时报 `RegExp are not supported`，`quickts` 挡不住）。
 * @param text `"<kind>:<id>"`。
 */
function parseQuery(text: string): Query {
    const colon = text.indexOf(":");
    if (colon <= 0) {
        // ★ ⛔ 不用 `JSON.stringify`：宿主沙箱没有 `JSON`（用了会在装载 / 首个 Run 回调时报
        //   `JSON is not defined`）。模板串的 ToString 就够。
        throw new Error(`gamedata.queries 的元素必须是 "<kind>:<id>"（收到 "${text}"）`);
    }
    const kindText = text.slice(0, colon);
    const rest = text.slice(colon + 1);
    if (!isKind(kindText)) {
        throw new Error(
            `gamedata.queries 里的类别「${kindText}」不认识（可用：${Object.keys(KIND_INFO).join(" / ")}）`,
        );
    }
    if (rest.trim() === "") {
        throw new Error(`gamedata.queries 里的查询「${text}」缺 id`);
    }
    // ★ 坏 id（非整数 / 负数）**响亮**报错，⛔ 不让它变成 `lookup` 的 `(none)`（那是"这一格没名字"）。
    //   越界（`0` / `> hardMax`）仍交给 `lookup` 判 `undefined`（合同：越界 = 没命中，不是参数错）。
    const id = Number(rest);
    if (!Number.isInteger(id) || id < 0) {
        throw new Error(`gamedata.queries 里的查询「${text}」id 必须是整数（收到 "${rest}"）`);
    }
    return { text, kind: kindText, id, idText: rest };
}

const plugin = {
    name: "gamedata-query",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清掉上一次的面板（模块级状态；⛔ 不让旧结果留在窗口上）。
        panel = null;
        // ★ 同步首段先把参数校验跑掉（与 `routes/load-save.ts` 同一条时序：坏参数在**第一个 Run 回调**
        //   里就 throw，⛔ 不放任它跑到 TITLE 之后才报"参数非法"）。
        const slot = slotSetting(ctx, openConfigDomain(ctx, SAVE_DOMAIN), undefined, SAVE_DOMAIN);
        validateLoadSave(slot, { expect: EXPECT });

        const queries = textListSetting(
            ctx,
            openConfigDomain(ctx, GAMEDATA_DOMAIN),
            "queries",
            GAMEDATA_DOMAIN,
        );
        if (queries === null || queries.length === 0) {
            throw new Error(
                "gamedata-query: 需要 gamedata.queries（例：--plugin-param " +
                    '\'{"save":{"slot":10},"gamedata":{"queries":["item:1","skill:1"]}}\'）',
            );
        }
        if (queries.length > MAX_QUERIES) {
            throw new Error(
                `gamedata-query: queries 最多 ${MAX_QUERIES} 条（宿主日志 100 行上限），收到 ${queries.length} 条`,
            );
        }
        const parsed = queries.map(parseQuery);

        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, slot, { expect: EXPECT }, titleTick);
            log.info(`gamedata: FIELD.BIN reached (slot ${slot}) ⇒ 查询 ${parsed.length} 条`);

            const lines: string[] = [];
            let misses = 0;
            for (const query of parsed) {
                const hit = lookup(t, query.kind, query.id);
                if (hit === undefined) {
                    misses += 1;
                    log.info(`gamedata: ${query.kind} id=${query.idText} => (none)`);
                    lines.push(`${query.kind} ${query.idText}  (none)`);
                    continue;
                }
                log.info(
                    `gamedata: ${query.kind} id=${hit.id} raw=0x${hit.rawId.toString(16)} name="${hit.name}"`,
                );
                lines.push(`${query.kind} ${hit.id}  ${hit.name}`);
            }
            // ★ 先存面板再等：窗口档这 4 s 能看见；headless 不调 render（见文件头）。
            panel = { title: `gamedata-query · slot ${slot}`, lines };
            log.info(`gamedata: done queries=${parsed.length} misses=${misses}`);
            log.info("gamedata: 面板只画在窗口档（headless 不调 render；日志是 headless 判据）");
            await t.delay(PANEL_HOLD_MS);
            t.exit(0, "gamedata-query: done");
        });
    },
    render(rctx: RenderCtx): void {
        const state = panel;
        if (state === null) return;
        const height = PANEL_PAD * 2 + PANEL_LINE * (state.lines.length + 1);
        rctx.draw.rect(PANEL_X, PANEL_Y, PANEL_W, height, { fill: PANEL_BG });
        rctx.draw.text(PANEL_X + PANEL_PAD, PANEL_Y + PANEL_PAD, state.title, {
            font: "host",
            size: PANEL_TITLE_FONT,
            fill: PANEL_FG,
        });
        let y = PANEL_Y + PANEL_PAD + PANEL_LINE + 4;
        for (const line of state.lines) {
            rctx.draw.text(PANEL_X + PANEL_PAD, y, line, {
                font: "host",
                size: PANEL_FONT,
                fill: PANEL_FG,
            });
            y += PANEL_LINE;
        }
    },
} satisfies PluginModule;

registerPlugin(plugin);
