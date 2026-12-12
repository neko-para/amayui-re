// scripts/plugins/routes/scenario-save20-vortex-pan.ts —— **测试驱动**：载入存档 20（FIELD / 地图 0x2B）
// 之后（可选）平移地图，用于观察平移后的画面（不再有宿主矩形 HUD）。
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
//     --plugin routes/scenario-save20-vortex-pan \
//     --plugin-param '{"save":{"slot":20},"vortexPan":{"dx":96,"dy":48}}'
//
// ★ 本文件**不画**任何东西：只载入 + 写相机；观察用 `--plugin hud`（不是必须）。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition } from "../lib/chains/gates.ts";
import {
    FIELD_CAMERA_MAX_X_GLOBAL_ID,
    FIELD_CAMERA_MAX_Y_GLOBAL_ID,
    FIELD_CAMERA_MIN_X_GLOBAL_ID,
    FIELD_CAMERA_MIN_Y_GLOBAL_ID,
    FIELD_CAMERA_X_GLOBAL_ID,
    FIELD_CAMERA_Y_GLOBAL_ID,
    FIELD_CURRENT_MAP_GLOBAL_ID,
    FIELD_DYN_TEXTURE_SLOT_GLOBAL_ID,
    FIELD_OBJECT_FLAGS_GLOBAL_ID,
    FIELD_OBJECT_SLOT_LAST,
    FIELD_POINT_TYPE_GLOBAL_ID,
    FIELD_TURN_GLOBAL_ID,
    FIELD_VORTEX_SPAWN_CAP_GLOBAL_ID,
    FIELD_VORTEX_SPAWNED_GLOBAL_ID,
} from "../lib/engine/globals/field.ts";
import { FIELD_MAIN_LOOP_HI, FIELD_MAIN_LOOP_LO } from "../lib/engine/positions/FIELD.ts";
import { loadSave } from "../lib/chains/save.ts";

const SLOT = 20;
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
            const map = ctx.read.global.get("int", FIELD_CURRENT_MAP_GLOBAL_ID);
            const tex5 = ctx.read.global.get("int", FIELD_DYN_TEXTURE_SLOT_GLOBAL_ID + 5);
            let type5 = "";
            for (let slot = 0; slot <= FIELD_OBJECT_SLOT_LAST; slot += 1) {
                if (ctx.read.global.get("int", FIELD_POINT_TYPE_GLOBAL_ID + slot) !== 5) continue;
                type5 +=
                    ` s${slot}:flags=0x${ctx
                        .read.global.get("int", FIELD_OBJECT_FLAGS_GLOBAL_ID + slot)
                        .toString(16)}:cap=${ctx.read.global.get("int", FIELD_VORTEX_SPAWN_CAP_GLOBAL_ID + slot)}` +
                    `:spawn=${ctx.read.global.get("int", FIELD_VORTEX_SPAWNED_GLOBAL_ID + slot)}`;
            }
            log.warn(
                `scenario-save20-vortex-pan: FIELD ready b222=0x${map.toString(16)} ` +
                    `b236=${ctx.read.global.get("int", FIELD_TURN_GLOBAL_ID)} ` +
                    `cam=(${ctx.read.global.get("int", FIELD_CAMERA_X_GLOBAL_ID)},${ctx.read.global.get("int", FIELD_CAMERA_Y_GLOBAL_ID)}) ` +
                    `510439[5]=0x${tex5.toString(16)} type5:${type5 === "" ? " (none)" : type5}` +
                    ` camBounds=(${ctx.read.global.get("int", FIELD_CAMERA_MIN_X_GLOBAL_ID)},${ctx.read.global.get("int", FIELD_CAMERA_MIN_Y_GLOBAL_ID)})` +
                    `,(${ctx.read.global.get("int", FIELD_CAMERA_MAX_X_GLOBAL_ID)},${ctx.read.global.get("int", FIELD_CAMERA_MAX_Y_GLOBAL_ID)})`,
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
                    `scenario-save20-vortex-pan: post-minimap cam=(${ctx.read.global.get("int", FIELD_CAMERA_X_GLOBAL_ID)},` +
                        `${ctx.read.global.get("int", FIELD_CAMERA_Y_GLOBAL_ID)})`,
                );
                return;
            }
            const dx = intParam(ctx, "dx");
            const dy = intParam(ctx, "dy");
            if (dx === undefined && dy === undefined) {
                log.warn("scenario-save20-vortex-pan: dx/dy 未给 ⇒ 不写相机（原位）");
                return;
            }
            const curX = ctx.read.global.get("int", FIELD_CAMERA_X_GLOBAL_ID);
            const curY = ctx.read.global.get("int", FIELD_CAMERA_Y_GLOBAL_ID);
            const wantX = curX + (dx === undefined ? 0 : dx);
            const wantY = curY + (dy === undefined ? 0 : dy);
            const rx = tick.edit.global.set("int", FIELD_CAMERA_X_GLOBAL_ID, wantX);
            const ry = tick.edit.global.set("int", FIELD_CAMERA_Y_GLOBAL_ID, wantY);
            log.warn(
                `scenario-save20-vortex-pan: b22c ${curX} → ${wantX} ` +
                    `(${rx.applied ? "applied" : "rejected:" + rx.code})，` +
                    `b22d ${curY} → ${wantY} (${ry.applied ? "applied" : "rejected:" + ry.code})`,
            );
            // ★ 诊断：写后等一拍再读，确认 FIELD 没有把相机夹回去（它不是逐帧重算的）。
            await t.delay(1000);
            log.warn(
                `scenario-save20-vortex-pan: post-write cam=(${ctx.read.global.get("int", FIELD_CAMERA_X_GLOBAL_ID)},` +
                    `${ctx.read.global.get("int", FIELD_CAMERA_Y_GLOBAL_ID)})`,
            );
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
