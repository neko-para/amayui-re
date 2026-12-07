// scripts/plugins/routes/scenario-save20-vortex-pan.ts —— **测试驱动**：载入存档 20（FIELD / 地图 0x2B）
// 之后（可选）平移地图，用于验证「旋涡 HUD 的矩形是否始终贴在旋涡右上角」。
//
// ★ 这是**可复跑的复现入口**，不是发行插件：
//   · 载入链 = `bootToTitle` → `loadSave(20, {expect:["FIELD.BIN"]})`（真翻页 / 真读档，⛔ 不改存档）；
//   · 平移 = **写 guest 全局 `b22c` / `b22d`**（FIELD 的相机；`0x229` 场景自身变换）——
//     ★ 这是**测试专用**的 guest 写（`tick.edit.global.set`），只在 FIELD 主轮询体到达之后写**一次**；
//     FIELD 自己的拖动处理才会把相机夹到 `b230..b233`，所以这一笔会一直生效到下一次拖动。
//   · 参数：`--plugin-param '{"save":{"slot":20},"vortexPan":{"dx":96,"dy":48}}'`
//     （`dx` / `dy` 不给 ⇒ 不写相机，只负责进 FIELD ⇒ 用来看"原位"截图）。
//
// 用法（cwd = apps/emulator-lift；私有 appdata 从 `saves/` 复制，⛔ 不写 `saves/`）：
//   apps/emulator-lift/out/amayui-cli --game-dir links/install \
//     --appdata .tmp/vortex-hud-proto/appdata \
//     --present window --present-hidden --skip-logo --audio off --time-limit 120 \
//     --plugin routes/scenario-save20-vortex-pan --plugin vortex-hud-probe \
//     --plugin-param '{"save":{"slot":20},"vortexPan":{"dx":96,"dy":48}}'
//
// ★ 与 HUD 探针的分工：本文件**不画**任何东西；矩形只由 `vortex-hud-probe` 从 `game.render()` 的元素画。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/boot-to-title.ts";
import { awaitPosition } from "../lib/gates.ts";
import { FIELD_MAIN_LOOP_HI, FIELD_MAIN_LOOP_LO } from "../lib/script-positions.ts";
import { loadSave } from "../lib/save.ts";

const SLOT = 20;
// FIELD 相机（`0x229` 场景自身变换的两个参数；写它是**测试驱动**，不是产品行为）。
const CAMERA_X_GLOBAL = 0xb22c;
const CAMERA_Y_GLOBAL = 0xb22d;
// 地图加载实测 ~10 s 级；主轮询体的等待上限给足。
const READY_TIMEOUT_MS = 60000;

function intParam(ctx: RunCtx, key: string): number | undefined {
    const raw = ctx.params[key];
    if (raw === undefined) return undefined;
    const v = Number(raw);
    if (!Number.isFinite(v)) return undefined;
    return Math.trunc(v);
}

const plugin = {
    name: "scenario-save20-vortex-pan",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: ["FIELD.BIN"] }, titleTick);
            log.info("scenario-save20-vortex-pan: FIELD.BIN 已载入 ⇒ 等主轮询体（地图就绪）");
            const tick = await awaitPosition(
                t,
                "FIELD.BIN",
                FIELD_MAIN_LOOP_LO,
                FIELD_MAIN_LOOP_HI,
                "scenario-save20:field-ready",
                READY_TIMEOUT_MS,
                "scenario-save20-vortex-pan",
                "timeout",
            );
            // ★ 诊断（测试用）：地图 / 类型 5 槽 / 运行期纹理槽的读数（`--log-level warn` 也看得到）。
            const map = ctx.read.global.get("int", 0xb222);
            const tex5 = ctx.read.global.get("int", 0x510439 + 5);
            let type5 = "";
            for (let slot = 0; slot < 32; slot += 1) {
                if (ctx.read.global.get("int", 0x14d7a0 + slot) !== 5) continue;
                type5 +=
                    ` s${slot}:flags=0x${ctx
                        .read.global.get("int", 0x50ff9f + slot)
                        .toString(16)}:cap=${ctx.read.global.get("int", 0x14d89a + slot)}` +
                    `:spawn=${ctx.read.global.get("int", 0x56944 + slot)}`;
            }
            log.warn(
                `scenario-save20-vortex-pan: FIELD ready b222=0x${map.toString(16)} ` +
                    `b236=${ctx.read.global.get("int", 0xb236)} ` +
                    `cam=(${ctx.read.global.get("int", 0xb22c)},${ctx.read.global.get("int", 0xb22d)}) ` +
                    `510439[5]=0x${tex5.toString(16)} type5:${type5 === "" ? " (none)" : type5}` +
                    ` camBounds=(${ctx.read.global.get("int", 0xb230)},${ctx.read.global.get("int", 0xb231)})` +
                    `,(${ctx.read.global.get("int", 0xb232)},${ctx.read.global.get("int", 0xb233)})`,
            );
            // ★ 测试驱动 C：**点小地图**（FIELD 的 minimap click 会写 b22c/b22d + i22f/i229；
            //   这条是真正的用户输入路径，比写全局可靠）。
            const mcx = intParam(ctx, "mclickx");
            const mcy = intParam(ctx, "mclicky");
            if (mcx !== undefined && mcy !== undefined) {
                log.warn(`scenario-save20-vortex-pan: 点小地图 (${mcx},${mcy})`);
                let tc = tick;
                tc.input.move(mcx, mcy);
                await t.delay(120);
                tc = await t.once({ script: "FIELD.BIN" }, { timeoutMs: 10000 });
                tc.input.click(mcx, mcy);
                await t.delay(1200);
                log.warn(
                    `scenario-save20-vortex-pan: post-minimap cam=(${ctx.read.global.get("int", CAMERA_X_GLOBAL)},` +
                        `${ctx.read.global.get("int", CAMERA_Y_GLOBAL)})`,
                );
                return;
            }
            const dx = intParam(ctx, "dx");
            const dy = intParam(ctx, "dy");
            if (dx === undefined && dy === undefined) {
                log.warn("scenario-save20-vortex-pan: dx/dy 未给 ⇒ 不写相机（原位）");
                return;
            }
            const curX = ctx.read.global.get("int", CAMERA_X_GLOBAL);
            const curY = ctx.read.global.get("int", CAMERA_Y_GLOBAL);
            const wantX = curX + (dx === undefined ? 0 : dx);
            const wantY = curY + (dy === undefined ? 0 : dy);
            const rx = tick.edit.global.set("int", CAMERA_X_GLOBAL, wantX);
            const ry = tick.edit.global.set("int", CAMERA_Y_GLOBAL, wantY);
            log.warn(
                `scenario-save20-vortex-pan: b22c ${curX} → ${wantX} ` +
                    `(${rx.applied ? "applied" : "rejected:" + rx.code})，` +
                    `b22d ${curY} → ${wantY} (${ry.applied ? "applied" : "rejected:" + ry.code})`,
            );
            // ★ 诊断：写后等一拍再读，确认 FIELD 没有把相机夹回去（它不是逐帧重算的）。
            await t.delay(1000);
            log.warn(
                `scenario-save20-vortex-pan: post-write cam=(${ctx.read.global.get("int", CAMERA_X_GLOBAL)},` +
                    `${ctx.read.global.get("int", CAMERA_Y_GLOBAL)})`,
            );
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
