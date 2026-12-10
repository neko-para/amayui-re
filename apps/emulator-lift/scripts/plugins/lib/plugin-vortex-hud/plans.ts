// scripts/plugins/lib/plugin-vortex-hud/plans.ts —— 魔物の渦 HUD 的两段**固定字节**
//
// 与 `./vortex.ts`（读数 / 文本）同目录：两者都是 `vortex-hud.ts` 的业务；本文件只放
// **构建期已编码的 scriptlet 镜像**，提交机制在 `../scriptlet-image.ts`。
//
// 形状（由 `HUD.asm.txt` 的构建/触发约定固定）：
//   A. `DRAWOBJ.BIN 0x0064`（每批一次）：`mov (global-int 700604) 0` —— band 计数器每批从 0 起。
//   B. `DRAWOBJ.BIN 0x0C90`（每个可见对象一次）：4 × `mov (global-int 7006xx) (local-int …)`
//      + `call-script <HUD.BIN id>` —— payload 在**父帧**执行 ⇒ `(local-int …)` 读到的就是
//      DRAWOBJ 当拍给这个对象的槽号 / scene dst / 类型（`CORE-OPS-FRAME-CALL-SCRIPT` 的帧隔离
//      让子帧 BIN 读不到父帧 local，所以搬运必须在这里；§2.3 / §9）。
//
// ⛔ 这两段**没有分支**：`scriptletImage` 只回填一个裸 u32，不做跳转重定位 ⇒ 类型判断在 BIN 里。
//
// ⚠ 插件沙箱没有 `RegExp` / `JSON` ⇒ 本文件只做纯算术 / 数组。
// ⛔ 本文件是**字节镜像表**，所以 `0x…` 字面量是数据（`tools/test/script-map.test.mjs` 的
//    `HEX_ALLOWED` 显式放行本文件；⛔ 不要把它当"位置 / global 常量"表来用）。

import type { Receipt, Tick } from "@amayui/lift-plugin";

import { submitScriptletImage } from "../scriptlet-image.ts";

/**
 * A 段：`mov (global-int 0x700604) 0`（**20 B**）—— 清 band。
 *
 * ```
 * 偏移  0: 55 00 00 00   mov
 * 偏移  4: 03 00 00 00   操作数 1 type = 3（global-int）
 * 偏移  8: 04 06 70 00   操作数 1 raw  = 0x700604（u32 小端）
 * 偏移 12: 00 00 00 00   操作数 2 type = 0（立即数）
 * 偏移 16: 00 00 00 00   操作数 2 raw  = 0
 * ```
 */
export const VORTEX_HUD_RESET_BAND_PLAN: readonly number[] = [
    0x55, 0x00, 0x00, 0x00, // mov
    0x03, 0x00, 0x00, 0x00, // 操作数 1 type = global-int
    0x04, 0x06, 0x70, 0x00, // 操作数 1 raw = 0x700604（band）
    0x00, 0x00, 0x00, 0x00, // 操作数 2 type = raw
    0x00, 0x00, 0x00, 0x00, // 操作数 2 raw = 0
];

/**
 * B 段：4 × `mov (global-int …) (local-int …)` + `call-script <id>`（**92 B**）。
 *
 * | # | 指令 | 字节 |
 * |---|---|---|
 * | 1 | `mov (global-int 0x700600) (local-int 2)` | 槽号 |
 * | 2 | `mov (global-int 0x700601) (local-int 0x0F)` | scene dstX |
 * | 3 | `mov (global-int 0x700602) (local-int 0x16)` | scene dstY |
 * | 4 | `mov (global-int 0x700603) (local-int 1)` | 类型 |
 * | 5 | `call-script <id>` | id 在**偏移 88**（`paramOffset`） |
 */
export const VORTEX_HUD_DRAW_PLAN: readonly number[] = [
    // 1) mov (global-int 700600) (local-int 2)
    0x55, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00,
    0x00, 0x06, 0x70, 0x00,
    0x09, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00,
    // 2) mov (global-int 700601) (local-int 0F)
    0x55, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00,
    0x01, 0x06, 0x70, 0x00,
    0x09, 0x00, 0x00, 0x00,
    0x0f, 0x00, 0x00, 0x00,
    // 3) mov (global-int 700602) (local-int 16)
    0x55, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00,
    0x02, 0x06, 0x70, 0x00,
    0x09, 0x00, 0x00, 0x00,
    0x16, 0x00, 0x00, 0x00,
    // 4) mov (global-int 700603) (local-int 1)
    0x55, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00,
    0x03, 0x06, 0x70, 0x00,
    0x09, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00,
    // 5) call-script <id>（raw 由 paramValue 回填）
    0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
];

/** `VORTEX_HUD_DRAW_PLAN` 里 `call-script` 的 id 字段偏移（**92 B** 的最后 4 字节）。 */
export const VORTEX_HUD_DRAW_PARAM_OFFSET: number = 88;

/** 提交 A 段（清 band；入口 = `DRAWOBJ.BIN 0x0064` 的 `0x8C jmp`）。 */
export function submitVortexHudResetBand(tick: Tick): Receipt {
    return submitScriptletImage(tick, VORTEX_HUD_RESET_BAND_PLAN);
}

/**
 * 提交 B 段（把当拍对象的槽号 / dst / 类型搬进 scratch，再 `call-script HUD.BIN`）。
 *
 * @param tick 一个 `ctx.at` 命中 Tick（入口 = `DRAWOBJ.BIN 0x0C90` 的 `0x8C jmp`）。
 * @param scriptId `ctx.mountScriptFiles` 回执里的 HUD.BIN id（`0x06000000 + i`）。
 */
export function submitVortexHudDraw(tick: Tick, scriptId: number): Receipt {
    return submitScriptletImage(tick, VORTEX_HUD_DRAW_PLAN, {
        paramOffset: VORTEX_HUD_DRAW_PARAM_OFFSET,
        paramValue: scriptId,
    });
}
