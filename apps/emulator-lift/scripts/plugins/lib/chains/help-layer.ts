// scripts/plugins/lib/chains/help-layer.ts —— 关闭「帮助 / 教程提示层」的共享流程（从 `lib/guest-globals.ts` 拆出，B3；逻辑/日志未改）

import type { Receipt, RunCtx, Tick } from "@amayui/lift-plugin";

import { BATTLE_HELP_GLOBAL_ID, BATTLE_HELP_HIDE_BIT } from "../engine/globals/help-layer.ts";
import { hex } from "../format.ts";

/**
 * 把「帮助 / 教程提示层」关掉（读 → 判位 → `| BATTLE_HELP_HIDE_BIT` → 写）。
 *
 * ★ 调用时机：**共享链无条件调用**（`bootToTitle` 命中 TITLE 后、`loadSave` 到终态后各一次）。
 *   `loadSave` 那一次才是真正生效的那次 —— 载入会还原脚本 / global 状态，TITLE 上置位会被随后的
 *   载入覆盖（两次都调同一个 helper，⛔ 不留第二份实现）。
 * ★ 已置位（`before & bit`）⇒ **不写、不刷日志**，直接返回 true。只有真的 **0 → 1** 才打一行 info。
 * ★ v2：读走 `ctx.read`，写走**这一拍的 Tick**（`tick.edit`）—— `ctx.edit` 在 task continuation 里
 *   是 TypeError（`inCallback` 门），只有 Tick 的写面被放开。
 *
 * @param ctx RunCtx（用 `ctx.read.global.get`）。
 * @param tick 刚 `await ctx.once(...)` / `waitFirst` 到的 Tick（用 `tick.edit.global.set`）。
 * @returns true = 已关（本来就是 / 这次写成功）；false = 写回执未生效（warn 后原值不变）。
 */
export function hideHelpLayer(ctx: RunCtx, tick: Tick): boolean {
    const before = ctx.read.global.get("int", BATTLE_HELP_GLOBAL_ID);
    if ((before & BATTLE_HELP_HIDE_BIT) !== 0) {
        // 已经是关的状态：不写、不打日志（每次载入刷一行没有信息量）。
        return true;
    }
    const after = (before | BATTLE_HELP_HIDE_BIT) >>> 0;
    const receipt: Receipt | null | undefined = tick.edit.global.set("int", BATTLE_HELP_GLOBAL_ID, after);
    const applied = receipt !== null && typeof receipt === "object" ? receipt.applied !== false : false;
    if (!applied) {
        const code = receipt !== null && typeof receipt === "object" && receipt.code !== undefined
            ? String(receipt.code)
            : "unknown";
        const accepted = receipt !== null && typeof receipt === "object" ? String(receipt.accepted) : "unknown";
        log.warn(
            `guest-globals: hideHelpLayer 未生效（帮助 / 教程提示层可能照旧出现）— ` +
                `global=${BATTLE_HELP_GLOBAL_ID} bit=${BATTLE_HELP_HIDE_BIT} ` +
                `before=${hex(before)} after=${hex(after)} accepted=${accepted} applied=${String(applied)} code=${code}`,
        );
        return false;
    }
    log.info(
        `guest-globals: hideHelpLayer ⇒ global=${BATTLE_HELP_GLOBAL_ID} ` +
            `before=${hex(before)} after=${hex(after)}（bit ${BATTLE_HELP_HIDE_BIT} 置位）`,
    );
    return true;
}

/**
 * 旧名（2026-12-08 泛化前的 `hideBattleHelp`）：**同一个实现**的别名，⛔ 不是第二份。
 * 新代码请用 `hideHelpLayer`（共享链已经无条件调用，场景通常不需要自己再调）。
 */
export const hideBattleHelp = hideHelpLayer;
