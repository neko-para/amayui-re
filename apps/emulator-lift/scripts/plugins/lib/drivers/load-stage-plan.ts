// scripts/plugins/lib/drivers/load-stage-plan.ts —— **SETSTAGE 载入图**的构建期预编译 scriptlet 镜像
//
// 消费者 = 路由（`routes/scenario-save19-map-unit-query.ts`）；提交机制在 `../scriptlet-image.ts`。
//
// ★ 为什么是**已编码的字节镜像**：`tick.scriptlet(ops)` 是**运行期**把 ops 编码成 guest 字节；
//   本文件放的是**已经编码好的字节**，运行期只把 `paramValue` 写进 `paramOffset` 那一格（默认 0）
//   再提交 —— 编码逻辑不经过 JS，字节可 diff、可审、可离线反汇编。
//
// ★ 本轮**不把 `tick.scriptletImage` 写进 `plugin.d.ts`**：那份 d.ts 由宿主 agent 在实现 API 时
//   一起改（并行文件）。这里用 `../scriptlet-image.ts` 的 `submitScriptletImage` 提交。
//
// 怎么查：`node tools/script-positions.mjs explain ALLMAP_SCRIPTLET_JMP_POS`（入口 jmp 的锚）。
// 怎么改：改本文件的字节 ⇒ `pnpm typecheck` + `node --test tools/test/scriptlet-plans.test.mjs`；
//   ⛔ 不要在运行期用 `tick.scriptlet([...])` 重建这些字节（本文件的目的就是"静态 plan"）。
//
// ⚠ 插件沙箱没有 `RegExp` / `JSON`（宿主 `JS_NewContextRaw`）⇒ 本文件只做纯算术 / 数组。
// ⛔ 本文件是**字节镜像表**，所以 `0x…` 字面量是数据（`tools/test/script-map.test.mjs` 的
//    `HEX_ALLOWED` 显式放行本文件；⛔ 不要把它当"位置 / global 常量"表来用）。

import type { Receipt, Tick } from "@amayui/lift-plugin";

import { submitScriptletImage } from "../scriptlet-image.ts";

/**
 * `LOAD_STAGE_PLAN` = **`mov (global-int b222) <param>` + `call-script SETSTAGE`** 的 32 字节镜像。
 *
 * 逐字来源（视图操作数一律十六进制；编码口径 = `0x55 mov` 的 5 个 u32、`0x03 call-script` 的 3 个 u32）：
 *   · `0x55` = `mov`；`3` = 操作数 1 type `global-int`；`0xB222` = 操作数 1 id（当前/预览地图号）；
 *     `0` = 操作数 2 type `raw`；`0` = 操作数 2 value ⇒ **由 `paramValue` 覆盖**（`paramOffset = 16`）；
 *   · `0x03` = `call-script`；`0` = 操作数 1 type `raw`；`0x510A` = `SETSTAGE.BIN`（ALF 文件表下标）。
 *
 * 布局（32 B = 8 × u32 小端）：
 *   ```
 *   偏移  0: 55 00 00 00   mov
 *   偏移  4: 03 00 00 00   操作数 1 type = 3（global-int）
 *   偏移  8: 22 b2 00 00   操作数 1 id   = 0x0000B222（**u32 小端 = 最低字节在前**）
 *   偏移 12: 00 00 00 00   操作数 2 type = 0（raw）
 *   偏移 16: 00 00 00 00   操作数 2 value = 0 ⇒ paramValue 写这里（paramOffset）
 *   偏移 20: 03 00 00 00   call-script
 *   偏移 24: 00 00 00 00   操作数 1 type = 0（raw）
 *   偏移 28: 0a 51 00 00   SETSTAGE.BIN = 0x510A
 *   ```
 * ★ 与 `routes/scenario-save17-alchemy-scriptlet.ts` 的 `tick.scriptlet([movGlobal, callScript])`
 *   是同一台机器：`movGlobal` 20 B + `callScript` 12 B（宿主再追加 12 B 尾条 jmp）。
 */
export const LOAD_STAGE_PLAN: readonly number[] = [
    // [0] u32 0x00000055 = mov ⇒ 小端 55 00 00 00
    0x55, 0x00, 0x00, 0x00,
    // [1] u32 0x00000003 = 操作数 1 type：global-int ⇒ 03 00 00 00
    0x03, 0x00, 0x00, 0x00,
    // [2] u32 0x0000B222 = 操作数 1 id（b222 = 当前/预览地图号）⇒ **22 b2 00 00**
    //     ⚠ u32 小端 = **最低有效字节在前**（0xB222 ⇒ 22 b2，⛔ 不是 b2 22 —— 那是 0x22B2）
    0x22, 0xb2, 0x00, 0x00,
    // [3] u32 0 = 操作数 2 type：raw（立即数）⇒ 00 00 00 00
    0x00, 0x00, 0x00, 0x00,
    // [4] u32 0 = 操作数 2 value ⇒ **由 scriptletImage 的 paramValue 覆盖**（小端 4 B）
    0x00, 0x00, 0x00, 0x00,
    // [5] u32 0x00000003 = call-script ⇒ 03 00 00 00
    0x03, 0x00, 0x00, 0x00,
    // [6] u32 0 = 操作数 1 type：raw ⇒ 00 00 00 00
    0x00, 0x00, 0x00, 0x00,
    // [7] u32 0x0000510A = SETSTAGE.BIN（ALF 文件表下标）⇒ **0a 51 00 00**
    0x0a, 0x51, 0x00, 0x00,
];

/** `LOAD_STAGE_PLAN` 里 `<param>` 的字节偏移 = 第 5 个 u32（4 对齐）。 */
export const LOAD_STAGE_PARAM_OFFSET: number = 16;

/**
 * 提交一次 `LOAD_STAGE_PLAN`（把 `mapId` 写进参数格）。
 *
 * ★ 形状校验在 API 侧：`bytes` 不是 4 的倍数 / 长度不对 ⇒ 宿主 `TypeError`（本文件不猜）。
 * ★ `applied !== true` 是**响亮失败**（由调用方决定 `exit(5)`）：宿主 DLL 还没实现
 *   `tick.scriptletImage` 时这里 `typeof` 检查会先报一条可读消息，而不是 `undefined is not a function`。
 *
 * @param tick 一个 `ctx.at` 命中 Tick（入口 = 脚本里的 `0x8C jmp`；本 plan 的消费者是 ALLMAP 主轮询体）。
 * @param mapId 地图号（写进 `<param>`；`0xB222` 的值）。
 */
export function submitLoadStage(tick: Tick, mapId: number): Receipt {
    return submitScriptletImage(tick, LOAD_STAGE_PLAN, {
        paramOffset: LOAD_STAGE_PARAM_OFFSET,
        paramValue: mapId,
    });
}
