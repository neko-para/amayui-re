// scripts/plugins/vortex-hud-probe.ts —— **可行性原型**：给魔物の渦（DRAWOBJ type 5）画一个跟随的半透明矩形 HUD
//
// ★ 本文件是**探针**（不是发行插件）：
//   · 只画矩形，内容（间隔 / 上限 / 单位名）后续再评估；
//   · 坐标**全部**来自宿主渲染元素快照 `rctx.game.render()` 的 `element.present.screen`
//     （`D3DXSprite` 真的提交给后缓冲的四角，引擎的相机 / 场景变换 —— FIELD 的 `0x229`
//     `b22c/b22d` —— 已经在里面）；
//   · ⛔ 不读相机、⛔ 不算 `b22c/b22d`、⛔ 不缓存坐标 —— 每帧只画当前快照。
//
// ★ type 5 / 点号是**插件侧**语义（宿主不再按 type 打标）：
//   · `ctx.at(DRAWOBJ.BIN, 0x0BA8)` 的 `tick.local.int(1)` = type、`tick.local.int(9)` = handle（绘制键）；
//   · 点号约定：`p = key − 0x3A98`（FIELD / DRAWOBJ 常数**只在本文件**；不进宿主）。
//
// 用法（窗口档；`--plugin hud` 不是必须的）：
//   amayui-cli ... --present window --present-hidden \
//     --plugin scenario-save20-vortex-pan --plugin vortex-hud-probe \
//     --plugin-param '{"save":{"slot":20},"vortexPan":{"dx":96,"dy":48}}'

import type { PluginModule, RenderCtx, RenderElement } from "@amayui/lift-plugin";

import { DRAWOBJ_ANIM_DRAW, FIELD_MAIN_LOOP_LO } from "./lib/script-positions.ts";
import { DRAWOBJ_ANIM_HANDLE_BASE, DRAWOBJ_SLOT_COUNT } from "./lib/drawobj.ts";

const VORTEX_TYPE = 5;
// HUD 矩形：旋涡右上角外 4 px、80×24；`#RRGGBBAA` 半透明黑。
const BOX_W = 80;
const BOX_H = 24;
const BOX_GAP = 4;

let announced = false;
let announcedHit = false;
// 每个旋涡点各记一份"上次打过的矩形"（避免刷屏）。
const lastRects: Record<number, string> = {};
let loggedRects = 0;
// DRAWOBJ 的 type 5 绘制键（ctx.at 的 Run 侧读数；render 只查这份缓存）。
// ★ 沙箱里没有 `Set` / `Map`（QJS 的内存上限 / 删除项）⇒ 用数组去重（32 槽量级）。
const vortexKeys: number[] = [];

function elementLog(el: RenderElement): string {
    const p = el.present;
    return `key=0x${el.key.toString(16)} p=${el.key - DRAWOBJ_ANIM_HANDLE_BASE} join=${el.join} ` +
        `rect=(${p?.screen.x ?? 0},${p?.screen.y ?? 0},${p?.screen.w ?? 0},${p?.screen.h ?? 0}) ` +
        `src=(${p?.srcX ?? 0},${p?.srcY ?? 0},${p?.srcW ?? 0}x${p?.srcH ?? 0}) ` +
        `srcDelta=(${p?.srcDeltaX ?? 0},${p?.srcDeltaY ?? 0})`;
}

const plugin = {
    name: "vortex-hud-probe",
    start(ctx): void {
        // ★ Run 常驻：`render` 在 Run 到终态后早退（`script_quickjs.cpp` 的 `runTerminal()` 早退）；
        //   FIELD 的主轮询体每帧都过 ⇒ 这条订阅让 Run 一直 `waiting`，render 每 Present 都跑。
        //   ⛔ 它不是坐标来源：只触发、不读、不写。
        ctx.at({ script: "FIELD.BIN", pos: FIELD_MAIN_LOOP_LO }, () => {});
        // ★ type 5 / 绘制键的**唯一**来源（插件侧语义）：DRAWOBJ 动画 draw-texture 那一拍。
        //   local-int 1 = type；local-int 9 = handle（= 0x3A98 + 槽下标）。
        ctx.at({ script: "DRAWOBJ.BIN", pos: DRAWOBJ_ANIM_DRAW }, (tick) => {
            const type = tick.local.int(1);
            const handle = tick.local.int(9);
            if (type === VORTEX_TYPE && handle !== undefined && vortexKeys.indexOf(handle) < 0) {
                vortexKeys.push(handle);
            }
        });
        log.info(
            "vortex-hud-probe: 只画矩形；坐标 = game.render()（宿主最终 sprite 元素，含相机变换）；" +
                "type 5 由 ctx.at(DRAWOBJ) 的 tick.local 映射",
        );
    },
    render(rctx: RenderCtx): void {
        const snap = rctx.game.render({ kind: "sprite" });
        if (!snap || !snap.ok) return;
        if (!announced) {
            announced = true;
            log.info(
                `vortex-hud-probe: render ok frame=${snap.frame} gen=${snap.generation} ` +
                    `drawSerial=${snap.drawSerial} stale=${snap.stale} epoch=${snap.epoch} ` +
                    `elements=${snap.elements.length} unmatched=${snap.unmatched ?? 0}`,
            );
        }
        for (const el of snap.elements) {
            if (el.kind !== "sprite") continue;
            const point = el.key - DRAWOBJ_ANIM_HANDLE_BASE;
            if (point < 0 || point >= DRAWOBJ_SLOT_COUNT) continue;
            if (vortexKeys.indexOf(el.key) < 0) continue;
            const p = el.present;
            if (!p || !p.visible) continue;
            if (!announcedHit) {
                announcedHit = true;
                log.info(`vortex-hud-probe: 命中 type 5 frame=${snap.frame} ${elementLog(el)}`);
            }
            const key = `${p.screen.x},${p.screen.y},${p.screen.w},${p.screen.h}`;
            if (lastRects[point] !== key && loggedRects < 40) {
                lastRects[point] = key;
                loggedRects += 1;
                log.info(`vortex-hud-probe: frame=${snap.frame} vortex ${elementLog(el)}`);
            }
            // 半透明矩形：旋涡右上角外 4 px（`#RRGGBBAA`：8 位 alpha，半透明黑）。
            rctx.draw.rect(p.screen.x + p.screen.w + BOX_GAP, p.screen.y, BOX_W, BOX_H, {
                fill: "#00000080",
                key: "vortex-hud-probe",
            });
        }
    },
} satisfies PluginModule;

registerPlugin(plugin);
