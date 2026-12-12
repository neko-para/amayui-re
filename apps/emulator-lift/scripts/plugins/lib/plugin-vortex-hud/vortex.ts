// scripts/plugins/lib/vortex.ts —— **魔物の渦（FIELD 点位类型 5）的数据读取 / 文本**（Run 侧）
//
// ★ 本文件只做**数据**：从 guest global 读点位表 / 候选槽 / 已出 / 上限 / 间隔 / 起点 / 当前回合，
//   并算 HUD 的三行文本。⛔ 不碰渲染、⛔ 不缓存坐标、⛔ 不读相机。
//   缓存 / 每回合重建由消费方（`vortex-hud.ts` 的 `ctx.at`、`routes/scenario-save20-vortex-turns.ts` 的
//   task）自己决定 —— 这样同一份读数在"画"和"记录"两侧不会各写一套。
//
// 语义出处（只读逆向 = `.tmp/vortex-spawn/report.md`）：
//   · 点 p 的候选池 = `{ 槽 s | 14DD22[s] != 0 且 14DC8C[s] == p }`，单位 = `14DD40[s]`；
//   · 已出 / 上限 = `56944[p]` / `14D89A[p]`；间隔 = `14D868[p]`；起点 = `585FF[p]`；当前回合 = `b236`；
//   · FIELD `0x30BB0` 的公式：应刷次数 = `(b236 − 585FF[p]) / 14D868[p]`，`56944[p] <= 应刷次数` ⇒ 刷一只。
//     ⇒ 下一次刷 = `585FF[p] + 56944[p] * 14D868[p]`（本文件 `nextSpawnLine` 的公式；实测校正在报告里）。
//   · 只有 `14D7A0[p] == 5` 的点才是魔物の渦。
//
// ★ 这里是**游戏语义常量**的消费方，不写数字：global id 全部来自 `../engine/globals/*.ts`。

import type { RunCtx } from "@amayui/lift-plugin";

import { lookup } from "../gamedata.ts";
import {
    FIELD_CURRENT_MAP_GLOBAL_ID,
    FIELD_POINT_TYPE_GLOBAL_ID,
    FIELD_POINT_TYPE_VORTEX,
    FIELD_TURN_GLOBAL_ID,
    FIELD_UNIT_SPAWN_POINT_GLOBAL_ID,
    FIELD_VORTEX_SPAWN_CAP_GLOBAL_ID,
    FIELD_VORTEX_SPAWN_INTERVAL_GLOBAL_ID,
    FIELD_VORTEX_SPAWN_START_GLOBAL_ID,
    FIELD_VORTEX_SPAWNED_GLOBAL_ID,
} from "../engine/globals/field.ts";
import {
    SELSTAGE_UNIT_SLOT_FIRST,
    SELSTAGE_UNIT_SLOT_GLOBAL_ID,
    SELSTAGE_UNIT_SLOT_LAST,
    SELSTAGE_UNIT_SPAWN_GLOBAL_ID,
} from "../engine/globals/selstage.ts";
import { readIntGlobal } from "../engine/read.ts";

/** 点位环的容量（`FIELD` / `DRAWOBJ` / `SETOBJ` 的循环都是 `lt … 32` = **0x32 = 50**，点号 1..49）。
 *  ★ 2026-12-12 订正：视图里的立即数是十六进制，旧注释把 `32` 当十进制 32（点号 1..31）；
 *    SAVE25 的 p48 证明 32..49 也是真实点位。0 号不用，但表有 50 项。 */
export const VORTEX_POINT_COUNT = 50;

/** 一个魔物の渦点位在**当前回合**的数据（只数据；坐标不在这里）。 */
export interface VortexPoint {
    /** 点位号（1..49；= `element.key − 0x3A98`（DRAWOBJ 的动效句柄基址））。 */
    readonly p: number;
    /** 候选单位名（去重；读不到名字时用 `#<hex id>` 占位并 warn 一次）。 */
    readonly names: readonly string[];
    /** `14D89A[p]`：累计刷新上限。 */
    readonly cap: number;
    /** `56944[p]`：已累计刷出数（从不递减）。 */
    readonly spawned: number;
    /** `585FF[p]`：计时起点（点变活那一回合的 `b236`）。 */
    readonly start: number;
    /** `14D868[p]`：刷新间隔（回合）。 */
    readonly interval: number;
    /** 读这份数据时的 `b236`（三行文本的"当前回合"）。 */
    readonly turn: number;
}

/** 一张地图在一次 `b236` 上的完整快照。 */
export interface VortexSnapshot {
    readonly map: number;
    readonly turn: number;
    /** 只含 `14D7A0[p] == 5` 的点。 */
    readonly points: readonly VortexPoint[];
}

/** 读名字时"池里没这条 / 记录坏"的占位（⛔ 不把读失败伪装成空名）。 */
function fallbackUnitName(id: number): string {
    return `#${id.toString(16)}`;
}

/**
 * 读**一个**点位的数据。调用方保证 `p` 是 type 5（本函数不再读 type）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param p 点位号。
 * @param turn 当前回合（调用方已读好，避免 `points × 1` 次重复读）。
 */
function readVortexPoint(ctx: RunCtx, p: number, turn: number): VortexPoint {
    const names: string[] = [];
    for (let slot = SELSTAGE_UNIT_SLOT_FIRST; slot <= SELSTAGE_UNIT_SLOT_LAST; slot += 1) {
        if (readIntGlobal(ctx, SELSTAGE_UNIT_SPAWN_GLOBAL_ID + slot) === 0) continue;
        if (readIntGlobal(ctx, FIELD_UNIT_SPAWN_POINT_GLOBAL_ID + slot) !== p) continue;
        const id = readIntGlobal(ctx, SELSTAGE_UNIT_SLOT_GLOBAL_ID + slot);
        let name = fallbackUnitName(id);
        try {
            const entry = lookup(ctx, "unit", id);
            if (entry !== undefined && entry.name !== "") name = entry.name;
            else log.warn(`vortex: unit id 0x${id.toString(16)} 在池里无名字（点位 ${p}）`);
        } catch (err) {
            // ⛔ 不吞成空串：名字池坏了要让日志看得见，但 HUD 仍可用 id 占位。
            log.warn(`vortex: 读单位名失败 unit=0x${id.toString(16)} p=${p}: ${String(err)}`);
        }
        if (names.indexOf(name) < 0) names.push(name);
    }
    return {
        p,
        names,
        cap: readIntGlobal(ctx, FIELD_VORTEX_SPAWN_CAP_GLOBAL_ID + p),
        spawned: readIntGlobal(ctx, FIELD_VORTEX_SPAWNED_GLOBAL_ID + p),
        start: readIntGlobal(ctx, FIELD_VORTEX_SPAWN_START_GLOBAL_ID + p),
        interval: readIntGlobal(ctx, FIELD_VORTEX_SPAWN_INTERVAL_GLOBAL_ID + p),
        turn,
    };
}

/**
 * 读**整张图**的魔物の渦快照（所有 type 5 点位）。
 *
 * ★ 只在 Run 侧（task / `ctx.at` 回调）调用；⛔ render 里没有 `read`。
 *
 * @param ctx RunCtx。
 */
export function readVortexSnapshot(ctx: RunCtx): VortexSnapshot {
    const map = readIntGlobal(ctx, FIELD_CURRENT_MAP_GLOBAL_ID);
    const turn = readIntGlobal(ctx, FIELD_TURN_GLOBAL_ID);
    const points: VortexPoint[] = [];
    for (let p = 0; p < VORTEX_POINT_COUNT; p += 1) {
        if (readIntGlobal(ctx, FIELD_POINT_TYPE_GLOBAL_ID + p) !== FIELD_POINT_TYPE_VORTEX) continue;
        points.push(readVortexPoint(ctx, p, turn));
    }
    return { map, turn, points };
}

/**
 * 「距离下一次产出」那一行。
 *
 * 公式（FIELD `0x30BB0`）：`next = start + spawned * interval`；`remaining = next − turn`。
 * · `spawned >= cap` ⇒ `已达上限`（先判，cap 已满时不再看回合）；
 * · `remaining <= 0` ⇒ `本回合`（本回合结束时应该刷；也可能因为没空格而顺延）；
 * · 否则 `次: <remaining> 回合`。
 *
 * @param point 点位数据（`point.turn` 必须 = 生成文本的当前回合）。
 */
export function nextSpawnLine(point: VortexPoint): string {
    if (point.spawned >= point.cap) return "已达上限";
    const next = point.start + point.spawned * point.interval;
    const remaining = next - point.turn;
    if (remaining <= 0) return "本回合";
    return `次: ${remaining} 回合`;
}

/** 数量行：`出 <已出> / 上限 <上限>`。 */
export function spawnCountLine(point: VortexPoint): string {
    return `出 ${point.spawned} / 上限 ${point.cap}`;
}

/** 名字行（单行；多个用 `、` 连接）。渲染侧会在超宽时按 `names[]` 换行。 */
export function unitNamesLine(point: VortexPoint): string {
    return point.names.length === 0 ? "（无候选）" : point.names.join("、");
}

/**
 * 一条日志用的完整读数（名字 + 数量 + 下次；三行用 ` | ` 连接）。
 *
 * ★ 与 HUD 的三行**同源**（HUD 用 `unitNamesLine` / `spawnCountLine` / `nextSpawnLine`）。
 *
 * @param point 点位数据。
 */
export function vortexLogLine(point: VortexPoint): string {
    return `p${point.p} names=${unitNamesLine(point)} ${spawnCountLine(point)} ${nextSpawnLine(point)}` +
        ` (start=${point.start} interval=${point.interval} turn=${point.turn})`;
}
