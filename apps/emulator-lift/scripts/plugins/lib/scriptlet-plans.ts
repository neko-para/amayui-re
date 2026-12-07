// scripts/plugins/lib/scriptlet-plans.ts —— **构建期预编译的 scriptlet 镜像**（字节真源）
//
// ★ 为什么在这里：`tick.scriptlet(ops)` 是**运行期**把 ops 编码成 guest 字节；本文件放的是
//   **已经编码好的字节镜像**，运行期只把 `paramValue` 写进 `paramOffset` 那一格（默认 0）再提交
//   —— 编码逻辑不经过 JS，字节可 diff、可审、可离线反汇编。
//
// 固定 API（宿主实现；本文件只按签名调用）：
//   `tick.scriptletImage(bytes: readonly number[], opts?: { paramOffset?: number; paramValue?: number }): Receipt`
//   · `bytes` 是**字节**数组（长度必须是 4 的倍数）；
//   · **不含尾条 `jmp`**：宿主拷到 scratch 页之后自己追加 `jmp <入口 jmp 的原 raw>`；
//   · `paramOffset` 是字节偏移（4 对齐），宿主在那里写**裸 u32**（⛔ 不 ENC）。
//
// ★ 本轮**不把 `tick.scriptletImage` 写进 `plugin.d.ts`**：那份 d.ts 由宿主 agent 在实现 API 时
//   一起改（并行文件）。这里用一个结构类型收窄（`ScriptletImageHost`）让 tsc 现在就能过；
//   等 d.ts 落地后，`submitScriptletImage` 可以直接改回 `tick.scriptletImage(...)`（行为不变）。
//
// 怎么查：`node tools/script-positions.mjs explain ALLMAP_SCRIPTLET_JMP_POS`（入口 jmp 的锚）。
// 怎么改：改本文件的字节 ⇒ `pnpm typecheck` + `node --test tools/test/script-map.test.mjs`；
//   ⛔ 不要在运行期用 `tick.scriptlet([...])` 重建这些字节（本文件的目的就是"静态 plan"）。
//
// ⚠ 插件沙箱没有 `RegExp` / `JSON`（宿主 `JS_NewContextRaw`）⇒ 本文件只做纯算术 / 数组。
// ⛔ 本文件是**字节镜像表**，所以 `0x…` 字面量是数据（`tools/test/script-map.test.mjs` 的
//    `HEX_ALLOWED` 显式放行本文件；⛔ 不要把它当"位置 / global 常量"表来用）。

import type { Receipt, Tick } from "@amayui/lift-plugin";

/**
 * `tick.scriptletImage` 的宿主面（**固定签名**；与任务书 / 宿主实现逐字一致）。
 *
 * ★ 结构类型 = 过渡层：`plugin.d.ts` 的 `Tick` 由宿主 agent 补上 `scriptletImage` 之后，
 *   本接口与 `submitScriptletImage` 里的 cast 都可以删。
 */
export interface ScriptletImageHost {
    scriptletImage(
        bytes: readonly number[],
        opts?: { readonly paramOffset?: number; readonly paramValue?: number },
    ): Receipt;
}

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
 * 取 `tick.scriptletImage` 的宿主面；宿主没实现 ⇒ **响亮** TypeError（⛔ 不静默 no-op）。
 *
 * @param tick 一个 `ctx.at` 命中 Tick。
 */
function scriptletImageHost(tick: Tick): ScriptletImageHost {
    const host = tick as unknown as Partial<ScriptletImageHost>;
    if (typeof host.scriptletImage !== "function") {
        throw new TypeError(
            "scriptlet-plans: 宿主 Tick 上没有 scriptletImage（宿主 DLL 还没实现该 API？" +
                " 先等宿主 agent 构建，⛔ 不要用运行期 tick.scriptlet 替代静态 plan）",
        );
    }
    return host as ScriptletImageHost;
}

// ===========================================================================
// 魔物の渦 HUD（`vortex-hud.ts`）的两段**固定字节**
//
// 形状（`.tmp/plugin-script-opcode/hud-bin-design.md` §5.2）：
//   A. `DRAWOBJ.BIN 0x0064`（每批一次）：`mov (global-int 700604) 0` —— band 计数器每批从 0 起。
//   B. `DRAWOBJ.BIN 0x0C90`（每个可见对象一次）：4 × `mov (global-int 7006xx) (local-int …)`
//      + `call-script <HUD.BIN id>` —— payload 在**父帧**执行 ⇒ `(local-int …)` 读到的就是
//      DRAWOBJ 当拍给这个对象的槽号 / scene dst / 类型（`CORE-OPS-FRAME-CALL-SCRIPT` 的帧隔离
//      让子帧 BIN 读不到父帧 local，所以搬运必须在这里；§2.3 / §9）。
//
// ⛔ 这两段**没有分支**：`scriptletImage` 只回填一个裸 u32，不做跳转重定位 ⇒ 类型判断在 BIN 里。
// ===========================================================================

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
    return scriptletImageHost(tick).scriptletImage(VORTEX_HUD_RESET_BAND_PLAN);
}

/**
 * 提交 B 段（把当拍对象的槽号 / dst / 类型搬进 scratch，再 `call-script HUD.BIN`）。
 *
 * @param tick 一个 `ctx.at` 命中 Tick（入口 = `DRAWOBJ.BIN 0x0C90` 的 `0x8C jmp`）。
 * @param scriptId `ctx.mountScriptFiles` 回执里的 HUD.BIN id（`0x06000000 + i`）。
 */
export function submitVortexHudDraw(tick: Tick, scriptId: number): Receipt {
    return scriptletImageHost(tick).scriptletImage(VORTEX_HUD_DRAW_PLAN, {
        paramOffset: VORTEX_HUD_DRAW_PARAM_OFFSET,
        paramValue: scriptId,
    });
}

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
    return scriptletImageHost(tick).scriptletImage(LOAD_STAGE_PLAN, {
        paramOffset: LOAD_STAGE_PARAM_OFFSET,
        paramValue: mapId,
    });
}
