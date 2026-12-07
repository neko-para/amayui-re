// scripts/plugins/vortex-hud.ts —— **魔物の渦 HUD**（FIELD 点位类型 5）：名字 / 已出-上限 / 下次回合
//
// ★ 用户面数据三项（每个 type=5 旋涡一行面板）：
//   ① 该点可能产出的单位名（候选槽 `14DD22[s] != 0 且 14DC8C[s] == p`，单位 id `14DD40[s]`）；
//   ② `出 <已出> / 上限 <上限>`（`56944[p]` / `14D89A[p]`）；
//   ③ `次: <n> 回合` / `本回合` / `已达上限`（公式见 `lib/vortex.ts`；来源 = `b236` + `585FF[p]` + `14D868[p]`）。
//
// ★ 两条硬线：
//   · **render 只查缓存**：本轮 `read` 全部发生在 `ctx.at(FIELD 主轮询体)` 的回调里；
//     `render(rctx)` 里只有 `rctx.game.render()`（宿主快照，不是 guest 读）与绘制。
//   · **坐标只来自 `present.screen`**：不读相机、不算 `b22c/b22d`、不缓存坐标（每帧现查）。
//
// ★ 渲染元素身份：`key = DRAWOBJ_ANIM_HANDLE_BASE + p`（`0x3A98 + p`，常数在 `lib/drawobj.ts`）；
//   只画 `key ∈ [0x3A98, 0x3A98+32)` 且 `element.present.visible` 的元素。type 5 的点位由
//   `14D7A0[p]` 判定（缓存里只留 type 5）⇒ 与点位类型绑定，不靠"画了就是旋涡"。
//
// 用法（窗口档；HUD 需要宿主字体）：
//   amayui-cli ... --present window --present-hidden \
//     --plugin scenario-save20-vortex-turns --plugin vortex-hud \
//     --plugin-param '{"save":{"slot":20}}'

import type { PluginModule, RenderCtx, RenderRect, RunCtx } from "@amayui/lift-plugin";

import { DRAWOBJ_ANIM_HANDLE_BASE, DRAWOBJ_SLOT_COUNT } from "./lib/drawobj.ts";
import { FIELD_CURRENT_MAP_GLOBAL_ID, FIELD_TURN_GLOBAL_ID, readIntGlobal } from "./lib/guest-globals.ts";
import { FIELD_MAIN_LOOP_LO } from "./lib/script-positions.ts";
import {
    nextSpawnLine,
    readVortexSnapshot,
    spawnCountLine,
    VORTEX_POINT_COUNT,
    vortexLogLine,
    type VortexPoint,
} from "./lib/vortex.ts";

const HUD_KEY = "vortex-hud";
const TEXT_SIZE = 15;
const LINE_GAP = 2;
const PAD = 5;
const GAP = 4;
/** 名字折行的最大文本宽（像素）；超了把后续名字放下一行（单个名字不拆）。 */
const NAME_WRAP_W = 230;
const SCREEN_W = 1280;
const SCREEN_H = 720;

/** 名字 / 数量 / 下次三行用同一份字体与字号（`font:"host"` = 宿主主 face，日文名可用）。 */
const TEXT_STYLE = { font: "host" as const, size: TEXT_SIZE, fill: "#FFFFFF" };
const MEASURE_STYLE = { font: "host" as const, size: TEXT_SIZE };

// ---------------------------------------------------------------------------
// 缓存：p → 数据（只数据；坐标不进缓存）
// ---------------------------------------------------------------------------
/** 32 槽（点号 1..31）；`null` / 缺键 = 不是 type 5 或本回合不画。 */
let cache: (VortexPoint | null)[] = [];
let cacheReady = false;
let cacheTurn = Number.NaN;
let cacheMap = Number.NaN;

let announced = false;
/** SAVE21 封锁诊断：`--plugin-param '{"probe":1}'` 时打印 p7 的元素 / fact（只在签名变化时一行）。 */
let probeP7 = false;
let lastProbeSig = "";
/** 每回合只打**一条** HUD 矩形读数（证明它跟随 `present.screen`）；⛔ 不逐帧刷。 */
let logRectOnNextDraw = true;
/** 上一帧真的画了面板的点（用于"清理后 HUD 消失"的判据；只在 1→0 时打一行）。 */
const drawnLast: boolean[] = [];

/** 从 guest global 重建缓存（**只在 Run 侧调用**：`ctx.at` 回调）。 */
function rebuildCache(ctx: RunCtx): void {
    const snap = readVortexSnapshot(ctx);
    const next: (VortexPoint | null)[] = [];
    for (let p = 0; p < VORTEX_POINT_COUNT; p += 1) next.push(null);
    for (const point of snap.points) next[point.p] = point;
    cache = next;
    cacheReady = true;
    cacheTurn = snap.turn;
    cacheMap = snap.map;
    logRectOnNextDraw = true;
    log.warn(
        `vortex-hud: turn=${snap.turn} map=0x${snap.map.toString(16)} points=${snap.points.length} ` +
            snap.points.map((point) => vortexLogLine(point)).join(" | "),
    );
}

/**
 * 把候选名按 `NAME_WRAP_W` 折成若干行（单个名字整词放行，不拆）。
 *
 * @param rctx RenderCtx（用 `draw.measure`）。
 * @param names 候选名（已去重）。
 */
function wrapNames(rctx: RenderCtx, names: readonly string[]): string[] {
    if (names.length === 0) return ["（无候选）"];
    const lines: string[] = [];
    let current = "";
    for (const name of names) {
        const candidate = current === "" ? name : `${current}、${name}`;
        if (current !== "" && rctx.draw.measure(candidate, MEASURE_STYLE).width > NAME_WRAP_W) {
            lines.push(current);
            current = name;
        } else {
            current = candidate;
        }
    }
    if (current !== "") lines.push(current);
    return lines;
}

/** 一条旋涡的面板（三行起：名字 / 数量 / 下次）。 */
function drawHud(rctx: RenderCtx, anchor: RenderRect, point: VortexPoint, frame: number): void {
    const lines: string[] = [];
    for (const nameLine of wrapNames(rctx, point.names)) lines.push(nameLine);
    lines.push(spawnCountLine(point));
    lines.push(nextSpawnLine(point));

    let maxW = 0;
    let lineH = 0;
    for (const line of lines) {
        const m = rctx.draw.measure(line, MEASURE_STYLE);
        if (m.width > maxW) maxW = m.width;
        if (m.height > lineH) lineH = m.height;
    }
    lineH += LINE_GAP;
    const w = Math.ceil(maxW) + PAD * 2;
    const h = lines.length * lineH - LINE_GAP + PAD * 2;

    // 默认贴旋涡右上角外 4 px；右边放不下就翻到左侧，再 clamp 进 1280×720。
    let x = anchor.x + anchor.w + GAP;
    if (x + w > SCREEN_W) x = anchor.x - w - GAP;
    if (x < 0) x = 0;
    if (x + w > SCREEN_W) x = SCREEN_W - w;
    let y = anchor.y;
    if (y < 0) y = 0;
    if (y + h > SCREEN_H) y = SCREEN_H - h;
    if (y < 0) y = 0;

    // 日志：**每回合只打第一条**（矩形 + 三行文本），证明 HUD 用的是 present.screen。
    if (logRectOnNextDraw) {
        logRectOnNextDraw = false;
        const rectKey = `${x},${y},${Math.ceil(w)},${Math.ceil(h)}`;
        log.info(
            `vortex-hud: frame=${frame} p=${point.p} vortex=(${anchor.x},${anchor.y},${anchor.w},${anchor.h}) ` +
                `hud=(${rectKey}) lines=[${lines.join(" | ")}]`,
        );
    }

    rctx.draw.rect(x, y, w, h, { fill: "#000000B0", key: HUD_KEY });
    for (let i = 0; i < lines.length; i += 1) {
        rctx.draw.text(x + PAD, y + PAD + i * lineH, lines[i], TEXT_STYLE);
    }
}

const plugin = {
    name: "vortex-hud",
    start(ctx: RunCtx): void {
        probeP7 = ctx.params["probe"] === "1";
        // ★ Run 常驻：FIELD 主轮询体每帧一条。⛔ 这里只读（b236 / b222 / 点位表），不画、不写。
        //   缓存空 / b236 变 / 换图（b222 变）⇒ 重建 per-point 数据；render 只查这份缓存。
        ctx.at({ script: "FIELD.BIN", pos: FIELD_MAIN_LOOP_LO }, (_tick, next) => {
            const turn = readIntGlobal(ctx, FIELD_TURN_GLOBAL_ID);
            const map = readIntGlobal(ctx, FIELD_CURRENT_MAP_GLOBAL_ID);
            if (!cacheReady || turn !== cacheTurn || map !== cacheMap) rebuildCache(ctx);
            next();
        });
        log.info(
            "vortex-hud: 三行 HUD（名字 / 出-上限 / 次）— 数据只在 ctx.at(FIELD 主轮询体) 里读，" +
                "坐标只来自 game.render() 的 present.screen",
        );
    },
    render(rctx: RenderCtx): void {
        const snap = rctx.game.render({ kind: "sprite", includeFacts: probeP7 });
        if (!snap || !snap.ok) return;
        if (probeP7) {
            // ★ 只在 p7 的"元素 / fact 签名"变化时打一行（诊断 SAVE21 封锁：alpha / 零尺寸 / 换纹理）。
            const key = DRAWOBJ_ANIM_HANDLE_BASE + 7;
            let el = null as typeof snap.elements[number] | null;
            for (const e of snap.elements) if (e.key === key) el = e;
            let facts = "";
            for (const f of snap.facts ?? []) {
                if (f.elementKey !== key) continue;
                facts += ` fact(color=0x${(f.color >>> 0).toString(16)} visible=${String(f.visible)}` +
                    ` tex=${f.texture}/${String(f.textureId)} rect=(${f.x},${f.y},${f.w},${f.h})`;
            }
            let elText = "element=none";
            if (el !== null) {
                const p = el.present;
                elText = `element join=${el.join} color=${String(el.color)} tex=${String(el.textureId)}` +
                    ` src=${el.source ? `${el.source.kind}:${el.source.id}` : "none"}` +
                    ` seen=${el.seenFrame}`;
                if (p) {
                    elText += ` present(vis=${String(p.visible)} screen=(${p.screen.x},${p.screen.y},${p.screen.w},${p.screen.h})` +
                        ` src=(${p.srcX},${p.srcY},${p.srcW},${p.srcH}) join=${el.join})`;
                } else {
                    elText += " present=none";
                }
            }
            // 签名只取"粗粒度"字段：src 每动画帧都变，不能拿它当变化（否则 100 行上限很快烧掉）。
            const coarse = el === null
                ? "none"
                : `join=${el.join} vis=${String(el.present?.visible)} ` +
                    `tex=${String(el.textureId)} color=${String(el.color)}`;
            const factCoarse = (snap.facts ?? [])
                .filter((f) => f.elementKey === key)
                .map((f) => `${(f.color >>> 0).toString(16)}/${String(f.visible)}/${String(f.textureId)}/${f.w}x${f.h}`)
                .join("|");
            const sig = `${coarse}#${factCoarse}`;
            if (sig !== lastProbeSig || snap.frame % 120 === 0) {
                lastProbeSig = sig;
                log.warn(
                    `vortex-hud: probe frame=${snap.frame} key=0x${key.toString(16)} ` +
                        `${elText}${facts}`,
                );
            }
        }
        if (!announced) {
            announced = true;
            log.info(
                `vortex-hud: render ok frame=${snap.frame} gen=${snap.generation} ` +
                    `drawSerial=${snap.drawSerial} stale=${snap.stale} epoch=${snap.epoch} ` +
                    `elements=${snap.elements.length} unmatched=${snap.unmatched ?? 0}`,
            );
        }
        if (!cacheReady) return;
        const drawnNow: boolean[] = [];
        for (let p = 0; p < DRAWOBJ_SLOT_COUNT; p += 1) drawnNow.push(false);
        for (const el of snap.elements) {
            if (el.kind !== "sprite") continue;
            const p = el.key - DRAWOBJ_ANIM_HANDLE_BASE;
            if (p < 0 || p >= DRAWOBJ_SLOT_COUNT) continue;
            const point = cache[p];
            if (!point) continue;
            const present = el.present;
            if (!present || !present.visible) continue;
            // ★ 只给**完整在屏内**的旋涡画面板：边缘只露一半时，面板会被 clamp 到屏内，
            //   压住底部指令栏 / 侧栏（2026-12-07 的 SAVE20 截图：p5 在左下只露一角）。
            //   把相机移过去、旋涡完整可见时才画。
            const anchor = present.screen;
            if (anchor.x < 0 || anchor.y < 0 ||
                anchor.x + anchor.w > SCREEN_W || anchor.y + anchor.h > SCREEN_H) continue;
            drawHud(rctx, anchor, point, snap.frame);
            drawnNow[p] = true;
        }
        // ★ 清理验证（SAVE21）：某个原本画着的 type5 面板本帧不再画（元素消失 / 不在屏内）
        //   ⇒ 一行读数。只在 1→0 时打，避免每帧刷。
        for (let p = 0; p < DRAWOBJ_SLOT_COUNT; p += 1) {
            const before = drawnLast[p] === true;
            if (before && !drawnNow[p]) {
                log.warn(`vortex-hud: p=${p} 本帧不再画（元素消失 / present 缺 / 不在屏内） frame=${snap.frame}`);
            }
            drawnLast[p] = drawnNow[p];
        }
    },
} satisfies PluginModule;

registerPlugin(plugin);
