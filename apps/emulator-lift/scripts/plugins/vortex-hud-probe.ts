// scripts/plugins/vortex-hud-probe.ts —— **可行性原型**：给魔物の渦（DRAWOBJ type 5）画一个跟随的半透明矩形 HUD
//
// ★ 本文件是**探针**（不是发行插件）：
//   · 只画矩形，内容（间隔 / 上限 / 单位名）后续再评估；
//   · 坐标**全部**来自宿主最终绘制快照 `rctx.game.draws()`（`D3DXSprite` 真的提交给后缓冲的四角，
//     引擎的相机 / 场景变换 —— FIELD 的 `0x229` `b22c/b22d` —— 已经在里面）；
//   · ⛔ 不读相机、⛔ 不算 `b22c/b22d`、⛔ 不缓存坐标 —— 每帧只画当前快照。
//
// ★ type 5 的来路：**宿主**在 `DRAWOBJ.BIN` 的动画 `draw-texture`（pos `0x0BA8`）读
//   `local-int 1`（类型）+ 运行期纹理槽，再把该纹理对象与最终 draw 的纹理身份对上 ⇒
//   `DrawSprite.type === 5`。插件只消费这个已打标的字段（⛔ 不按纹理尺寸/名字猜）。
//
// 用法（窗口档；`--plugin hud` 不是必须的）：
//   amayui-cli ... --present window --present-hidden \
//     --plugin scenario-save20-vortex-pan --plugin vortex-hud-probe \
//     --plugin-param '{"save":{"slot":20},"vortexPan":{"dx":96,"dy":48}}'

import type { DrawSprite, PluginModule, RenderCtx } from "@amayui/lift-plugin";

const VORTEX_TYPE = 5;
// HUD 矩形：旋涡右上角外 4 px、80×24；`#RRGGBBAA` 半透明黑。
const BOX_W = 80;
const BOX_H = 24;
const BOX_GAP = 4;

let announced = false;
let announcedHit = false;
// 每个旋涡位置各记一份"上次打过的矩形"（一个旋涡一条，避免两条互相覆盖 lastKey 而刷屏）。
const lastRects: Record<string, string> = {};
let loggedRects = 0;

function keyOf(s: DrawSprite): string {
    return `${s.x},${s.y},${s.w},${s.h}`;
}

const plugin = {
    name: "vortex-hud-probe",
    start(ctx): void {
        // ★ Run 常驻：`render` 在 Run 到终态后早退（`script_quickjs.cpp` 的 `runTerminal()` 早退）；
        //   FIELD 的主轮询体每帧都过 ⇒ 这条订阅让 Run 一直 `waiting`，render 每 Present 都跑。
        //   ⛔ 它不是坐标来源：只触发、不读、不写。
        ctx.at({ script: "FIELD.BIN", pos: 0x579c }, () => {});
        log.info("vortex-hud-probe: 只画矩形；坐标 = game.draws()（宿主最终 sprite 快照，含相机变换）");
    },
    render(rctx: RenderCtx): void {
        const snap = rctx.game.draws();
        if (!snap || !snap.ok) return;
        if (!announced) {
            announced = true;
            log.info(`vortex-hud-probe: draws ok frame=${snap.frame} sprites=${snap.sprites.length}`);
        }
        for (const s of snap.sprites) {
            if (s.type !== VORTEX_TYPE || !s.visible) continue;
            if (!announcedHit) {
                announcedHit = true;
                log.info(
                    `vortex-hud-probe: 命中 type 5 frame=${snap.frame} texture=${s.texture} ` +
                        `rect=(${s.x},${s.y},${s.w},${s.h}) src=(${s.srcX},${s.srcY},${s.srcW}x${s.srcH})`,
                );
            }
            const anchor = `${s.x},${s.y}`;
            const key = keyOf(s);
            if (lastRects[anchor] !== key && loggedRects < 40) {
                lastRects[anchor] = key;
                loggedRects += 1;
                log.info(`vortex-hud-probe: frame=${snap.frame} vortex rect=(${s.x},${s.y},${s.w},${s.h})`);
            }
            // 半透明矩形：旋涡右上角外 4 px（`#RRGGBBAA`：8 位 alpha，半透明黑）。
            rctx.draw.rect(s.x + s.w + BOX_GAP, s.y, BOX_W, BOX_H, {
                fill: "#00000080",
                key: "vortex-hud-probe",
            });
        }
    },
} satisfies PluginModule;

registerPlugin(plugin);
