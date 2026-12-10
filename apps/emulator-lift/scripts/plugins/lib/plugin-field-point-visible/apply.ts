// scripts/plugins/lib/plugin-field-point-visible/apply.ts —— FIELD 点位「要画」位的施加（从 `lib/guest-globals.ts` 拆出，B3；逻辑/日志未改）

import type { Receipt, RunCtx, Tick } from "@amayui/lift-plugin";

import {
    FIELD_OBJECT_DRAW_BIT,
    FIELD_OBJECT_FLAGS_GLOBAL_ID,
    FIELD_OBJECT_SLOT_FIRST,
    FIELD_OBJECT_SLOT_LAST,
    FIELD_OBJECT_TYPE_GLOBAL_ID,
    FIELD_POINT_TYPE_DIG,
    FIELD_POINT_TYPE_GATHER,
} from "../engine/globals/field.ts";
import { readIntGlobal } from "../engine/read.ts";
import { hex } from "../format.ts";

/** `forceFieldPointsVisible` 的逐槽读数（`applied=false` = bit0 本来就有 / 写回执失败）。 */
export interface FieldPointWrite {
    readonly slot: number;
    readonly type: number;
    readonly before: number;
    readonly after: number;
    readonly applied: boolean;
}

/** `forceFieldPointsVisible` 的选项：参与强制的类型（缺省 = 採集 + 発掘）。 */
export interface ForceFieldPointsOptions {
    readonly types?: readonly number[] | null;
}

/**
 * 把"有点位且类型命中"的槽的**派生渲染位**补上"要画"这一位：`flags |= 0x1`。
 *
 * ★ 为什么只写 bit0（2026-11-26 最终模型，取证见文件头）：
 *   · bit1 / bit2 **由引擎每渲染帧重算**（`SETOBJ` #2 `fill-zero` 之后逐槽 `bit-set`）⇒ 插件写它们
 *     只是在替引擎决定"这个点触发过没有"，而那是持久输入的事。`|= 0x5` 的旧写法必然让
 *     **未采集的点也放动效**（用户看到的正是这个）。
 *   · bit0 是"画不画"的**总闸**（`DRAWOBJ` #7：bit0=0 整段跳过）⇒ 补它才能让"未发现但本应存在"的
 *     点位画出来（引擎在未发现时可能不置 bit0）。
 *   · **只置位、不清位**（`after === before` 时连写回执都不发）；⛔ 不碰 bit1（`flags & 2` 被 A 链格表
 *     与 `FIELD` 的战利品抽取消费）、⛔ 不碰 bit2（静态 / 动效选择位）。
 *   · 作用面 = `50ff9f`（派生表）⇒ 不是改"这一点位发现过没有"的真值；持久输入一个都不写。
 *   · 只在 `on == 1` 时由调用方调用；`on == 0` ⇒ 连这个函数都不进（0 读 / 0 写）。
 * ★ v2：读走 `ctx.read`、写走**这一拍的 Tick**（`tick.edit.global.set`）。
 *
 * @param ctx RunCtx（用 `ctx.read.global.get`）。
 * @param tick 本拍的 Tick（用 `tick.edit.global.set`）。
 * @param options 参与强制的类型（缺省 = 採集 + 発掘）。
 * @returns 类型命中的槽的逐槽读数。
 */
export function forceFieldPointsVisible(
    ctx: RunCtx,
    tick: Tick,
    options?: ForceFieldPointsOptions | null,
): FieldPointWrite[] {
    const types = options !== null && options !== undefined && Array.isArray(options.types)
        ? options.types
        : [FIELD_POINT_TYPE_GATHER, FIELD_POINT_TYPE_DIG];
    const changed: FieldPointWrite[] = [];
    for (let slot = FIELD_OBJECT_SLOT_FIRST; slot <= FIELD_OBJECT_SLOT_LAST; slot += 1) {
        const type = readIntGlobal(ctx, FIELD_OBJECT_TYPE_GLOBAL_ID + slot);
        if (type === 0 || !types.includes(type)) continue;
        const id = FIELD_OBJECT_FLAGS_GLOBAL_ID + slot;
        const before = readIntGlobal(ctx, id) >>> 0;
        // ★ 只补 bit0；⛔ bit1 / bit2 是引擎的（见文件头）。
        const after = (before | FIELD_OBJECT_DRAW_BIT) >>> 0;
        if (after === before) {
            changed.push({ slot, type, before, after, applied: false });
            continue;
        }
        const receipt: Receipt | null | undefined = tick.edit.global.set("int", id, after);
        const applied = receipt !== null && typeof receipt === "object" ? receipt.applied !== false : false;
        if (!applied) {
            const code = receipt !== null && typeof receipt === "object" && receipt.code !== undefined
                ? String(receipt.code)
                : "unknown";
            log.warn(`guest-globals: forceFieldPointsVisible 未生效 — slot=${slot} global=${hex(id)} ` +
                `before=${hex(before)} after=${hex(after)} code=${code}`);
        }
        changed.push({ slot, type, before, after, applied });
    }
    return changed;
}
