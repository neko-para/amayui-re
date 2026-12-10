// scripts/plugins/vortex-hud.ts —— **魔物の渦 HUD**（FIELD 点位类型 5）：一个旋涡一块面板。
//
// ★ 本轮的形状（静态 BIN 方案，见 `scripts/plugin-bins/HUD.asm.txt`）：**逻辑全在静态 BIN 里**，插件只做两件事：
//   ① `start()` 用 `ctx.mountScriptFiles([...])` 把**分发文件** `HUD.BIN` 挂成 zone-6 脚本（拿 id）；
//   ② 两个入口各提交一段**固定字节**的 scriptlet payload：
//      · `DRAWOBJ.BIN 0x0064`（每批一次）—— `mov (global-int 0x700604) 0`（清 band）；
//      · `DRAWOBJ.BIN 0x0C90`（每个可见对象一次）—— 4 × `mov (global-int 0x7006xx) (local-int …)`
//        + `call-script <HUD.BIN id>`（把当拍槽号 / scene dst / 类型搬进 scratch）。
//
// ⛔ 本文件**不**读 guest（没有 `ctx.read` / `tick.local`）、**不**写 guest（没有 `tick.edit`）、
//   **不**画（没有 `render`）、**不**构造 BIN（字节在 `lib/scriptlet-plans.ts`，BIN 由
//   `node tools/plugin-bins.mjs` 从 `scripts/plugin-bins/HUD.asm.txt` 汇编）。
//   ★ 为什么"不读 local"：payload 在**父帧**执行 ⇒ `(local-int 0x0F/0x16/2/1)` 读到的就是 DRAWOBJ
//     当拍算好的值；插件侧连这个能力都不需要（§2.3 / §9）。
//   ★ 为什么"不重算投影"：面板 dst 直接是引擎给的 scene dst（BIN 的 `0x1FB` 第 7/8 操作数）。
//
// 用法（窗口档，distRoot = 构建产物树；BIN 要落在 `<distRoot>/plugin-bins/`）：
//   node tools/plugin-bins.mjs --out-dir apps/emulator-lift/out/plugin-bins
//   amayui-cli ... --present window --present-hidden \
//     --plugin scenario-save20-vortex-turns --plugin vortex-hud --plugin-param '{"save":{"slot":20}}'
//
// 怎么查：日志 `vortex-hud: mounted HUD.BIN id=0x06000000 …`（`start()` 一行）；
//   `vortex-hud: scriptletImage 未施加`（半响亮，**只报一次**）。

import type { PluginModule } from "@amayui/lift-plugin";

import { DRAWOBJ_ANIM_TAIL, DRAWOBJ_SCRIPTLET_JMP } from "./lib/engine/positions/DRAWOBJ.ts";
import { submitVortexHudDraw, submitVortexHudResetBand } from "./lib/plugin-vortex-hud/plans.ts";

const PLUGIN_NAME = "vortex-hud";
const DRAWOBJ_SCRIPT = "DRAWOBJ.BIN";

/** 分发文件的**逻辑名**（进 zone-6 文件表 = `$6$HUD.BIN`）与相对路径（宿主按 `<distRoot>/plugin-bins/`
 *  或插件模块目录的 `bins/` 解析；见 `plugin.d.ts` 的 `mountScriptFiles`）。 */
const HUD_BIN_NAME = "HUD.BIN";
const HUD_BIN_PATH = "HUD.BIN";

/** scriptlet 回执失败只报**一次**（⛔ 不逐拍刷：日志有 100 行上限）。 */
let receiptWarned = false;

/** 一次回执失败的处置（半响亮：面板不出现，但插件不失败）。 */
function reportReceipt(where: string, applied: boolean, code: string | undefined): void {
    if (applied || receiptWarned) return;
    receiptWarned = true;
    log.warn(
        `vortex-hud: ${where} 的 scriptletImage 未施加（code=${code ?? "?"}）⇒ 面板不会出现；` +
            "后续失败不再逐条上报",
    );
}

const plugin = {
    name: PLUGIN_NAME,
    start(ctx): void {
        // ① 挂载分发文件（宿主读字节、合成 zone-6 AAI/ALF、返回统一文件 id）。
        // ★ 后端 = `virtual`：不落盘（`auto` 有 `--appdata` 会走 shadow ⇒ 两次文件写 + 目录创建，
        //   实测把 `start` 的宿主段推到 ~20 ms，正好压在 10× 宿主安全网（2 ms × 10）上 ⇒ 装载失败）。
        //   产品语义不变：引擎只按 VFS 枚举 `*.AAI`，virtual 与 shadow 走同一条合成链。
        const ids = ctx.mountScriptFiles([{ name: HUD_BIN_NAME, path: HUD_BIN_PATH }], {
            backend: "virtual",
        });
        if (ids.length !== 1) {
            throw new TypeError(
                `vortex-hud: mountScriptFiles 返回 ${ids.length} 个 id（期望 1）—— 宿主挂载路径坏了`,
            );
        }
        const scriptId = ids[0];
        log.info(
            `vortex-hud: mounted ${HUD_BIN_NAME} id=0x${(scriptId >>> 0).toString(16)}；` +
                `入口 ${DRAWOBJ_SCRIPT} 0x${DRAWOBJ_SCRIPTLET_JMP.toString(16)}（清 band）/ ` +
                `0x${DRAWOBJ_ANIM_TAIL.toString(16)}（搬 scratch + call-script）`,
        );

        // ②-A 每批清零 band（`DRAWOBJ` 入口后的第一条无条件 jmp ⇒ 每个绘制批一次）。
        ctx.at({ script: DRAWOBJ_SCRIPT, pos: DRAWOBJ_SCRIPTLET_JMP }, (tick, next) => {
            const receipt = submitVortexHudResetBand(tick);
            reportReceipt("清 band 的 plan", receipt.applied, receipt.code);
            next();
        });

        // ②-B 每个可见对象一次：搬 scratch + 装载 / 执行 HUD.BIN（子帧 `0x2 exit` 回父帧）。
        ctx.at({ script: DRAWOBJ_SCRIPT, pos: DRAWOBJ_ANIM_TAIL }, (tick, next) => {
            const receipt = submitVortexHudDraw(tick, scriptId);
            reportReceipt("画面板的 plan", receipt.applied, receipt.code);
            next();
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
