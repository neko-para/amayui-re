// scripts/plugins/lib/engine/read.ts —— guest global 的**唯一读原语**（从 `lib/guest-globals.ts` 拆出，B3）
//
// 读失败在 API 里没有错误通道 ⇒ 宿主抛 TypeError；本文件⛔ 不吞（见 `readIntGlobal`）。

import type { RunCtx } from "@amayui/lift-plugin";

import { hex } from "../format.ts";

/**
 * 读一格 int global。读失败在 API 里没有错误通道 ⇒ 宿主抛 TypeError（⛔ 本文件不吞）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param id raw 池下标。
 */
export function readIntGlobal(ctx: RunCtx, id: number): number {
    const value: unknown = ctx.read.global.get("int", id);
    if (typeof value !== "number" || !Number.isFinite(value)) {
        throw new TypeError(`readIntGlobal: global ${hex(id)} 不是数字（${typeof value}）`);
    }
    return value | 0;
}
