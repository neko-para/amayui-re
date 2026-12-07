// scripts/plugins/plugin-text-probe.ts —— **POC 驱动**：证明「插件私有脚本 opcode + 宿主 UTF-8 文本」
// 这条链路（需求单 REQ-01M98EPG7NBC2Q4JPKFHKSC2WB）。
//
// ★ 链路（插件只负责**提交字节**；派发与画字都在宿主）：
//   DRAWOBJ.BIN pos 0x0C90（一条 `0x8C jmp`，只在旋涡"可见"分支到达）
//     → tick.scriptletImage(PLAN)
//     → payload: 0x1F8 create-texture / 0x20B fill / **0x3F0**（宿主私有 opcode）/ 0x1FB draw-texture
//     → 0x3F0 的 guest 派发落到宿主 shim（`ShimRegistry::addRuntime` 发号的桩 EA）
//     → shim 把**固定 UTF-8 文本**（含 `龘` U+9F98）画进 0x1F8 刚建的纹理
//     → 0x1FB 按旋涡的 dst（local-int 0x0F/0x16）入队、上屏。
//
// ★ `0x3F0` 的常量真源 = `src/aot/aot_plugin_opcode.h` 的 `kPluginTextOpcode`。插件里写死这个数
//   是**允许**的（与 `lib/scriptlet-plans.ts` 里写死 opcode 字节同一性质：字节就是数据），
//   但语义/参数顺序以那个头为准 —— 若宿主换了 opcode，这里必须同步改。
//
// ★ 本轮**只做固定文本**；文本 ABI（从 BIN / arena 取串）、zone 6 AAI/ALF、`0x2 exit` 回程
//   都不在这里（见 `.tmp/plugin-script-opcode/poc-report.md` 的「下一轮建议」）。
//
// 用法（cwd = apps/emulator-lift；私有 appdata 从 `saves/` 复制，⛔ 不写 `saves/`）：
//   out/amayui-cli --game-dir ../../links/raw \
//     --appdata ../../.tmp/plugin-script-opcode/appdata \
//     --present headless --skip-logo --audio off --time-limit 120 --log-level info \
//     --plugin scenario-save20-vortex-turns --plugin plugin-text-probe \
//     --plugin-param '{"save":{"slot":20},"vortexTurns":{"turns":0}}'

import type { PluginModule } from "@amayui/lift-plugin";

import { DRAWOBJ_ANIM_TAIL } from "./lib/script-positions.ts";

// **私有 opcode**（宿主 `src/aot/aot_plugin_opcode.h` 的 `kPluginTextOpcode`；⛔ 别在别处再定义一份语义）。
// 参数（POC 版，全部 type 0 立即数）：1 = 纹理槽 id、2 = x、3 = y、4 = 像素字号。
const TEXT_OPCODE = 0x3f0;

// 常量引用（与宿主头对齐；这里只写注释锚，不 import C++）。
//   0x1F8 create-texture : (id, w, h, kind)
//   0x20B fill-texture   : (id, x, y, w, h, alpha, color)   —— 颜色高 8 位被引擎强制置 1
//   0x1FB draw-texture   : (key, tex, srcL, srcT, srcW, srcH, dstX, dstY)
const OPCODE_CREATE_TEXTURE = 0x1f8;
const OPCODE_FILL_TEXTURE = 0x20b;
const OPCODE_SET_DRAW_COLOR = 0x203;
const OPCODE_DRAW_TEXTURE = 0x1fb;

// 纹理槽 / 绘制键（`docs/03-emulator/plugin-script-bins/scriptlet-render.md` §2.5 / §4.5）：
//   0x29 = 41：字面语料未用、且落在 0x23D 每帧释放的 42..999 之外（不会被每帧释放）。
//   0x3B00 在旋涡键 0x3A98+ 之上、UI 0x4E20 之下（同文档 §4.5）。
//   ⚠ 本轮实测：换成 0x27 / 0x100 / 键 0x200 都不改变"面板不上屏"的结果（见 poc-report.md），
//     所以这里保留合同值；槽位/键位不是那条问题的原因。
const TEXTURE_SLOT = 0x29;
const DRAW_KEY = 0x3b00;
const TEX_W = 0x100;
const TEX_H = 0x40;
// 面板底色：深蓝黑（引擎的 0x20B 会把高 8 位强制置 1 ⇒ alpha 由第 6 个操作数给）。
const FILL_COLOR = 0x101820;
const FILL_ALPHA = 0xff;

// 文本原点与像素字号（操作数 2/3/4）。
const TEXT_X = 8;
const TEXT_Y = 8;
const TEXT_SIZE = 20;

// ★ 屏幕锚定（**可选诊断档**，不影响默认 plan）：
// `--plugin-param '{"save":{"slot":20},"vortexPan":{},"textProbeAnchor":{"anchorX":120,"anchorY":260}}'`
// （`ctx.params` 是**扁平**视图，key = 域内 key ⇒ `anchorX` / `anchorY`，不带域名）。
// 背景：0x1FB 的第 7/8 操作数是**场景坐标**（消费者再加场景偏移 = 相机）；`0x0C90` 命中的对象
// 可能在视野外（本次实测 dst=(500,80)、相机=(740,565) ⇒ 屏幕 (-240,-485)）⇒ 面板画在屏幕外，
// 截不到。这个档在当前拍把 `local-int 0x0F/0x16` 重写成 `相机 + (anchorX,anchorY)`
// （`tick.edit.local.set`，宿主按 ENC 编码），于是 0x1FB 落到屏幕 `(anchorX,anchorY)`。
// 默认（不给 anchorX/anchorY）**不改**这两个 local ⇒ plan 与合同逐字一致。
const FIELD_CAMERA_X_GLOBAL = 0xb22c;
const FIELD_CAMERA_Y_GLOBAL = 0xb22d;
const DST_X_LOCAL = 0x0f;
const DST_Y_LOCAL = 0x16;

/** 小端 u32 追加（POC 的指令布局 = `[u32 opcode][u32 type][u32 raw] × argc`）。 */
function pushU32(out: number[], value: number): void {
    out.push(value & 0xff, (value >>> 8) & 0xff, (value >>> 16) & 0xff, (value >>> 24) & 0xff);
}

/** 一条指令：opcode + 若干 `(type, raw)` 操作数。 */
function pushInsn(out: number[], opcode: number, operands: readonly (readonly [number, number])[]): void {
    pushU32(out, opcode);
    for (let i = 0; i < operands.length; i += 1) {
        pushU32(out, operands[i][0]);
        pushU32(out, operands[i][1]);
    }
}

/**
 * PLAN = 5 条指令、236 B（≤ `kScriptletImageMaxBytes` 的 500 B；宿主再追加 12 B 尾条 jmp）：
 *   0x1F8(36) + 0x20B(60) + 0x3F0(36) + 0x203(36) + 0x1FB(68) = 236。
 * ★ 0x203（设该项当前颜色 = 不透明白）是为了排除"默认记录无颜色 ⇒ 全透明"（本轮实测不是主因，
 *   但保留它更接近游戏自己的用法；见 poc-report.md）。
 * ★ 0x1FB 的 dst 用 `type 9`（local-int）：DST_X_LOCAL / DST_Y_LOCAL = 旋涡 dst 左上角。
 * ★ 0x3F0 的 x/y/size 只是**画进纹理**的坐标，不是屏幕坐标。
 */
function buildPlan(): number[] {
    const out: number[] = [];
    // ① 建一张 0x100×0x40 的空纹理（kind 0 = 无来源文件 ⇒ 像素内容未定义，必须马上刷）。
    pushInsn(out, OPCODE_CREATE_TEXTURE, [
        [0, TEXTURE_SLOT],
        [0, TEX_W],
        [0, TEX_H],
        [0, 0],
    ]);
    // ② 整张刷成面板底色（0x20B 夹到纹理自己的逻辑矩形，不碰屏幕）。
    pushInsn(out, OPCODE_FILL_TEXTURE, [
        [0, TEXTURE_SLOT],
        [0, 0],
        [0, 0],
        [0, TEX_W],
        [0, TEX_H],
        [0, FILL_ALPHA],
        [0, FILL_COLOR],
    ]);
    // ③ 私有 opcode：宿主 shim 用 Amayui CN 把固定文本画进**这张**纹理。
    pushInsn(out, TEXT_OPCODE, [
        [0, TEXTURE_SLOT],
        [0, TEXT_X],
        [0, TEXT_Y],
        [0, TEXT_SIZE],
    ]);
    // ④ 把该项的**当前颜色**设成不透明白（0x203：编号 / 整数 / 透明度 / 颜色）。
    //   ★ 默认记录的当前颜色是"无颜色"；不设色时 0x1FB 画出的可能是全透明（实测候选原因）。
    pushInsn(out, OPCODE_SET_DRAW_COLOR, [
        [0, DRAW_KEY],
        [0, 1],
        [0, 0xff],
        [0, 0xffffff],
    ]);
    // ⑤ 把纹理按旋涡的 dst 入队（type 9 = local-int；0x1FB 的 7/8 操作数按 int 读再转 float）。
    pushInsn(out, OPCODE_DRAW_TEXTURE, [
        [0, DRAW_KEY],
        [0, TEXTURE_SLOT],
        [0, 0],
        [0, 0],
        [0, TEX_W],
        [0, TEX_H],
        [9, 0x0f],  // local-int 0x0F = dstX（DRAWOBJ.BIN 当拍 = 旋涡左上角 x）
        [9, 0x16],  // local-int 0x16 = dstY
    ]);
    return out;
}

const PLAN: readonly number[] = buildPlan();
// `ctx.at` 的入口：DRAWOBJ.BIN 的 `0xC90` 是一条 `8c 00 00 00 00 00 00 00 21 03 00 00`
// （`jmp 0xCC0 ret`），只在"旋涡可见"分支到达（`0x0C34 jcc` 的 local7 != 0）。
const ENTRY_SCRIPT = "DRAWOBJ.BIN";
const ENTRY_POS = DRAWOBJ_ANIM_TAIL;

const plugin = {
    name: "plugin-text-probe",
    start(ctx): void {
        log.info(
            `plugin-text-probe: opcode=0x${TEXT_OPCODE.toString(16)} plan=${PLAN.length}B ` +
                `entry=${ENTRY_SCRIPT}@0x${ENTRY_POS.toString(16)} slot=0x${TEXTURE_SLOT.toString(16)}`,
        );
        const anchorXraw = ctx.params["anchorX"];
        const anchorYraw = ctx.params["anchorY"];
        const anchorX = anchorXraw === undefined ? undefined : Math.trunc(Number(anchorXraw));
        const anchorY = anchorYraw === undefined ? undefined : Math.trunc(Number(anchorYraw));
        const anchored =
            anchorX !== undefined && anchorY !== undefined && Number.isFinite(anchorX) &&
            Number.isFinite(anchorY);
        if (anchored) {
            log.info(`plugin-text-probe: screen-anchor dst=(${anchorX},${anchorY})（诊断档）`);
        }
        let warned = false;
        let loggedLocals = false;
        ctx.at({ script: ENTRY_SCRIPT, pos: ENTRY_POS }, (tick, next) => {
            if (anchored) {
                const ax = anchorX as number;
                const ay = anchorY as number;
                // 把 0x1FB 的 dst local 重写成 `相机 + 屏幕坐标`（0x1FB 的 7/8 是**场景坐标**）。
                const camX = ctx.read.global.get("int", FIELD_CAMERA_X_GLOBAL);
                const camY = ctx.read.global.get("int", FIELD_CAMERA_Y_GLOBAL);
                tick.edit.local.set(DST_X_LOCAL, camX + ax);
                tick.edit.local.set(DST_Y_LOCAL, camY + ay);
            }
            if (!loggedLocals) {
                loggedLocals = true;
                // 诊断（一次性）：0x1FB 的 dst 就是这两个 local；type/flags 用来说明"这条分支为什么到达"。
                log.info(
                    `plugin-text-probe: hit locals local0F=${tick.local.int(0x0f)} ` +
                        `local16=${tick.local.int(0x16)} type=${tick.local.int(1)} flags7=${tick.local.int(7)}`,
                );
            }
            const receipt = tick.scriptletImage(PLAN);
            if (!receipt.applied && !warned) {
                warned = true;
                log.warn(
                    `plugin-text-probe: scriptletImage 未施加（code=${receipt.code ?? "?"}；` +
                        `accepted=${receipt.accepted}）`,
                );
            }
            next();
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
