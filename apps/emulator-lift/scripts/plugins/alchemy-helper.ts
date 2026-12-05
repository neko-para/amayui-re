// scripts/plugins/alchemy-helper.ts —— **ALCHEMY 常驻 HUD**（发行插件；`--plugin alchemy-helper`）
//
// 干什么：hover 到 ALCHEMY 的配方时，在右侧 `ALCHEMY_DEBUG_LAYER` 画一层调试面板 ——
//   标题 / 成品行（id · row · type）/ `素材名 | 必要 | 所持` 三列表格 / `rawId · name` / `expect` 行。
//   `所持 < 必要` 的数字用 `#FF3030`（与引擎自己的材料面板同一口径：`ALCHEMY.BIN.txt:2949-2950`）。
//
// ★ **面板与游戏自己的 hover 是两层东西**（这是本插件存在的理由）：
//   真机右上角的材料面板**只在 hover 时**显示，且鼠标**不能移过去操作**（移过去就离开列表行、
//   面板跟着消失）。⇒ 插件面板必须**独立于游戏 hover**：hover 一次就锁定、鼠标可以移开去看 / 去点，
//   后续才可能做成可交互的 HUD（切换页签 / 点击等），而不是"鼠标一移就没"。
//
// 触发 / 锁定语义（2026-12-05 用户口径）：
//   · **hover 到配方才出现**：`ctx.at({script:"ALCHEMY.BIN"})` 每次命中只读 1–2 个 global
//     （物品 id → 为 0 再施設 id），把 `pendingId/pendingKind` 记下来；真正的解析
//     （`resolveAlchemyHover`：线性扫 999 行配方表 + 读材料）放在 `ctx.task` 的 200 ms 轮询里
//     ⇒ ⛔ handler 里不扫表（那是每指令一次的同步回调）。
//   · **锁定**：面板一旦显示，hover 离开配方（`0x546e03` 回 0）**不清** —— 只有下面两条会清 / 换。
//   · **hover 到别的物品自动刷新**：`pendingKind:pendingId` 变化 ⇒ 重新解析并换面板（同一 id 不重复扫）。
//   · **离开 ALCHEMY 才消失**：连续 `IDLE_LIMIT`（3）× `POLL_MS`（200 ms）没有 ALCHEMY 的任何 `at`
//     命中 ⇒ 判定离开本屏 ⇒ 清面板。⚠ 判据是"脚本还在执行"，不是"id 回 0"（id 回 0 是离开列表行）。
//   · **常驻**：⛔ 不调 `finish` / `quit` / `exit`；进程按 `--time-limit` / 关窗结束。
//
// 为什么用 `at({script})` 而不是位置 / 值门：ALCHEMY 的「显示 / 隐藏」没有专属位置块
//   （`docs/03-emulator/scripts/ALCHEMY.md` §位置区间：只能按值判），而"是否还在本屏"最直接的
//   可观察量就是"本脚本的指令还在不在执行" ⇒ 一条脚本级订阅同时给出 hover 变化与离开本屏。
//
// ⛔ 不做的事：不读档（不 import `lib/save.ts` / `lib/boot-to-title.ts`）、不点鼠标、不写 guest、
//   不写盘、不读配置域（面板位置 / 尺寸的唯一真源 = `lib/scene/ALCHEMY.ts`）。
//   "到 ALCHEMY + hover 首配方"的自动化复现归 `routes/scenario-save17-alchemy.ts`（测试驱动）。
//
// 用法（cwd = apps/emulator-lift；玩家自己读档进 ALCHEMY，插件不驱动输入）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> `
//     --present window --skip-logo --audio off --plugin alchemy-helper
//   与复现驱动叠加：`--plugin alchemy-helper --plugin scenario-save17-alchemy`。
//
// 沙箱口径：⛔ 不用 `RegExp` / `JSON`（宿主 `JS_NewContextRaw` 没装它们）；日志走全局 `log`。

import type { PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

import type { AlchemyHoverInfo } from "./lib/alchemy.ts";

import { resolveAlchemyHover } from "./lib/alchemy.ts";
import { hex, readAlchemyFacilityId, readAlchemyItemId } from "./lib/guest-globals.ts";
import { ALCHEMY_DEBUG_LAYER } from "./lib/scene/ALCHEMY.ts";

// ---- 订阅 / 轮询（数字是**本插件的时间口径**，不是脚本读数）-------------------------------
/** 本屏的 marker 文件名（宿主精确相等；带 `.BIN`）。 */
const ALCHEMY_SCRIPT = "ALCHEMY.BIN";
/** 轮询周期（解析 / 清屏的判据粒度）。 */
const POLL_MS = 200;
/** 连续多少个周期没有 ALCHEMY 的 `at` 命中 ⇒ 判定离开本屏。 */
const IDLE_LIMIT = 3;

// ---- 调试 layer 几何（1280×720 参考系；坐标真源 = scene/ALCHEMY.ts）----------------------
const LAYER = ALCHEMY_DEBUG_LAYER;
const LAYER_PAD = 10;
const LAYER_LINE = 18;
const TITLE_SIZE = 14;
const BODY_SIZE = 13;
const LAYER_BG = "#000000CC";
const LAYER_FG = "#F0F0F0";
/** 「所持 < 必要」时的红（引擎同款：`ALCHEMY.BIN.txt:2949-2950` 的 `i076`/`i077` = `ff3030`）。 */
const HELD_RED = "#FF3030";

// ---- 表格列（按右侧材料面板的格式：名 / 必要 / 所持；380 宽内）----------------------------
// 名左对齐（`+8`）、两个数字列**右对齐**（右边缘 `+250` / `+320`；`measure` 算宽度，不靠空格对齐）。
const COL_NAME_DX = 8;
const COL_NEED_DX = 250;
const COL_HELD_DX = 320;
/** 名字最多 6 个字符（380 宽放不下长名；⛔ 不溢出「必要」列）。 */
const NAME_MAX_CHARS = 6;

/**
 * 面板状态（task 填、render 每帧读）。`null` = 不画（还没 hover 到 / 已离开 ALCHEMY）。
 * ★ **模块级**：`start` 里清空；`render` 与 task 之间只靠它传。
 */
let panel: AlchemyHoverInfo | null = null;

/**
 * 把材料数组折成日志用的文本：`0x26f need=1 held=0, 0x220 need=1 held=5`。
 * ★ `need` = 必要数（脚本 `6c1c86`）、`held` = 当前持有（脚本 `8cebb[itemId]`）。
 * @param materials 材料槽（`AlchemyMaterialInfo` 的超集也接受）。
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

const plugin = {
    name: "alchemy-helper",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清掉上一次的面板（模块级状态；⛔ 不让旧结果留在窗口上）。
        panel = null;
        // 订阅侧只看"id 槽有没有变"（handler 里只读 1–2 个 global，⛔ 不扫 999 行配方表）。
        let seen = 0;
        let pendingId = 0;
        let pendingKind = 0;
        let lastKey = "";
        // 待打印的展示行。★ 为什么不直接在 task 里打：宿主对 task continuation 的日志归属是通用
        // `[plugin plugin]`（`src/plugin/plugin_host.cpp` 的 `log()`：入口外没有单一归属），只有
        // 入口内（`at` 回调）才带插件名 ⇒ 展示行留到**下一条 ALCHEMY 指令**的 handler 里打
        // （handler 只多一个字符串判空，guest 读仍是 1–2 个）。⚠ `hide` 行只能在 task 里打
        // （那时已经**没有** ALCHEMY 指令了），它出现时前缀是 `[plugin plugin]`。
        let announce: string | null = null;
        // ★ **同步回调**：只读 global + 记 pending，⛔ 不能 await / 不能扫表。
        ctx.at({ script: ALCHEMY_SCRIPT }, (_tick, next) => {
            seen += 1;
            const itemId = readAlchemyItemId(ctx);
            if (itemId !== 0) {
                pendingId = itemId;
                pendingKind = 1;
            } else {
                const facilityId = readAlchemyFacilityId(ctx);
                if (facilityId !== 0) {
                    pendingId = facilityId;
                    pendingKind = 2;
                }
            }
            if (announce !== null) {
                log.info(announce);
                announce = null;
            }
            next();
        });

        // ★ 常驻任务：解析 hover / 判"离开本屏"。⛔ 不 settle、⛔ 不 finish —— 进程按
        //   `--time-limit` / 关窗结束（常驻插件口径见 `../README.md`）。
        ctx.task(async (t) => {
            let lastSeen = -1;
            let idle = 0;
            while (true) {
                await t.delay(POLL_MS);
                // ① 本周期没有任何 ALCHEMY 指令命中 ⇒ 可能已离开本屏（累计到 3 个周期才判）。
                if (seen === lastSeen) {
                    idle += 1;
                    if (idle >= IDLE_LIMIT && panel !== null) {
                        panel = null;
                        lastKey = "";
                        pendingId = 0;
                        pendingKind = 0;
                        announce = null;
                        log.info("alchemy-helper: left ALCHEMY ⇒ hide");
                    }
                    continue;
                }
                idle = 0;
                lastSeen = seen;
                // ② 没有 hover / 还是同一条配方 ⇒ 不重新解析（避免每 200 ms 扫一次表）。
                if (pendingId === 0) continue;
                const key = pendingKind + ":" + pendingId;
                if (key === lastKey) continue;
                // ③ 解析在当前 RunCtx 上（`t`）：读失败原样抛给宿主（⛔ 不吞）。
                const info = resolveAlchemyHover(t);
                if (info === undefined) continue;
                panel = info;
                lastKey = key;
                // ④ 展示行交给下一次 `at` 命中打印（见 `announce` 的注释：日志归属）。
                announce =
                    `alchemy-helper: show/lock ${info.kind} ${hex(info.id)} row=${info.row} ` +
                    `type=${info.recipeType} materials=${materialsText(info.materials)}`;
            }
        });
    },
    render(rctx: RenderCtx): void {
        const state = panel;
        if (state === null) return;
        // ★ 只在 ALCHEMY 上画：清屏判据有 3×200 ms 的窗口，⛔ 不让面板短暂盖到别的屏上。
        if (rctx.game.script !== ALCHEMY_SCRIPT) return;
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
        // ① 标题（本层是**独立于游戏 hover 的常驻面板**，所以不写"首配方坐标"）。
        rctx.draw.text(LAYER.x + LAYER_PAD, y, "ALCHEMY hover · 配方材料", {
            font: "host",
            size: TITLE_SIZE,
            fill: LAYER_FG,
        });
        y += LAYER_LINE;
        // ② 成品：id / 行 / 类型
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `item ${hex(state.id)} (${state.id})  row ${state.row}  type ${state.recipeType}`,
            body,
        );
        y += LAYER_LINE;
        // ③ 表头（与右侧面板同列）
        rctx.draw.text(LAYER.x + COL_NAME_DX, y, "素材名", body);
        drawRight(LAYER.x + COL_NEED_DX, y, "必要", LAYER_FG);
        drawRight(LAYER.x + COL_HELD_DX, y, "所持", LAYER_FG);
        y += LAYER_LINE;
        // ④ 材料行：名 / 必要 / 所持（名字截到 6 字，⛔ 不溢出列；所持不足 ⇒ 红，与引擎一致）
        let short = 0;
        for (const m of state.materials) {
            if (m.held < m.count) short += 1;
            rctx.draw.text(LAYER.x + COL_NAME_DX, y, clipName(m.name === "" ? "(none)" : m.name), body);
            drawRight(LAYER.x + COL_NEED_DX, y, String(m.count), LAYER_FG);
            drawRight(LAYER.x + COL_HELD_DX, y, String(m.held), m.held < m.count ? HELD_RED : LAYER_FG);
            y += LAYER_LINE;
        }
        // ⑤ 成品池读数（名字是池里的引擎文本；字形由宿主主 face 决定）
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `rawId ${hex(state.rawId)}  name ${state.name === "" ? "(none)" : state.name}`,
            body,
        );
        y += LAYER_LINE;
        // ⑥ 期望：只判"所持够不够必要"（= 表格三列的直接推论，⛔ 不替引擎回答"这行可不可做"）。
        //    ⚠ 面板用 `√` / `×`（U+221A / U+00D7）：宿主主 face 没有 `✔`（U+2714）⇒ 会画成豆腐块。
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `expect held≥need ${short === 0 ? "√" : "×"}（不足 ${short} 槽）`,
            body,
        );
    },
} satisfies PluginModule;

registerPlugin(plugin);
