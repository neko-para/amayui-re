// scripts/plugins/lib/scriptlet-image.ts —— `tick.scriptletImage` 的**机制层**（预编译 plan 的提交口）
//
// ★ 为什么单独一层：`tick.scriptletImage` 是宿主 API；两个 plan 文件
//   （`drivers/load-stage-plan.ts` / `plugin-vortex-hud/plans.ts`）只提供**构建期已编码的字节**，
//   提交路径（宿主面检查 + 响亮 TypeError）在这里写一次。⛔ 不把 plan 字节搬进本文件。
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
// 怎么查：plan 字节与 paramOffset 的落点 =
//   `lib/drivers/load-stage-plan.ts`（`LOAD_STAGE_PLAN`）/ `lib/plugin-vortex-hud/plans.ts`（`VORTEX_HUD_*`）。
// 怎么改：本文件只管提交路径 ⇒ `pnpm typecheck` + `node --test tools/test/script-map.test.mjs`。
//
// ⚠ 插件沙箱没有 `RegExp` / `JSON`（宿主 `JS_NewContextRaw`）⇒ 本文件只做纯检查 / 转发。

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
 * 取 `tick.scriptletImage` 的宿主面；宿主没实现 ⇒ **响亮** TypeError（⛔ 不静默 no-op）。
 *
 * @param tick 一个 `ctx.at` 命中 Tick。
 */
function scriptletImageHost(tick: Tick): ScriptletImageHost {
    const host = tick as unknown as Partial<ScriptletImageHost>;
    if (typeof host.scriptletImage !== "function") {
        throw new TypeError(
            "scriptlet-image: 宿主 Tick 上没有 scriptletImage（宿主 DLL 还没实现该 API？" +
                " 先等宿主 agent 构建，⛔ 不要用运行期 tick.scriptlet 替代静态 plan）",
        );
    }
    return host as ScriptletImageHost;
}

/**
 * 提交一份构建期预编译的 plan 字节。
 *
 * ★ 形状校验在 API 侧：`bytes` 不是 4 的倍数 / 长度不对 ⇒ 宿主 `TypeError`（本文件不猜）。
 * ★ `applied !== true` 是**响亮失败**（由调用方决定 `exit(5)`）：宿主 DLL 还没实现
 *   `tick.scriptletImage` 时这里 `typeof` 检查会先报一条可读消息，而不是 `undefined is not a function`。
 *
 * @param tick 一个 `ctx.at` 命中 Tick（入口 = 脚本里的 `0x8C jmp`）。
 * @param bytes 已编码的指令镜像（4 字节对齐；不含尾条 `jmp`）。
 * @param opts `paramOffset` / `paramValue`（缺省 = 不回填）。
 */
export function submitScriptletImage(
    tick: Tick,
    bytes: readonly number[],
    opts?: { readonly paramOffset?: number; readonly paramValue?: number },
): Receipt {
    return scriptletImageHost(tick).scriptletImage(bytes, opts);
}
