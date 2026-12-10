// scripts/plugins/routes/scenario-save21-vortex-seal.ts —— **测试驱动**：SAVE21 → FIELD → 封锁中心旋涡 → 选第 5 人 → 回原位
//
// ★ 用户口径（2026-12-07）：SAVE21 进 FIELD 后，hover/click `(740,460)` 可**封锁/消除**一个旋涡；
//   点击后先出 hint「魔物旋涡已封锁」，镜头自动切到下一个人；点 `(280,680)` 选第 5 个人
//   （FIELD 左下角从 `(40,680)` 起向右 9 个槽），回到刚才的位置；预期中心旋涡不再显示。
//
// ★ 这是**可复跑的复现入口**，不是发行插件：
//   · `stage=before`：只载入 + 保持窗口（给"清理前"截图）；`stage=seal`：点旋涡 + 选人 + 保持（"清理后"）。
//   · 参数：`{"save":{"slot":21},"vortexSeal":{"stage":"seal","holdMs":1500}}`
//
// ★ 不给死坐标之外的判断：每一步都打 `b236` / 地图 / 三个 type5 点的数据（`lib/vortex.ts`），
//   "p 不再被画"由引擎自己的绘制日志比对判断（宿主渲染元素快照已删除）。
//   ⛔ 不改存档；私有 appdata 从 `saves/SAVE21.*` 复制。

import type { PluginModule, RunCtx, Tick } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition } from "../lib/chains/gates.ts";
import {
    FIELD_CURRENT_MAP_GLOBAL_ID,
    FIELD_OBJECT_FLAGS_GLOBAL_ID,
    FIELD_OBJECT_TYPE_GLOBAL_ID,
    FIELD_POINT_MAP_STATE_GLOBAL_ID,
    FIELD_POINT_MAP_STATE_ROW,
    FIELD_POINT_STATE_GLOBAL_ID,
    FIELD_POINT_TYPE_GLOBAL_ID,
    FIELD_TURN_GLOBAL_ID,
} from "../lib/engine/globals/field.ts";
import { readIntGlobal } from "../lib/engine/read.ts";
import { loadSave } from "../lib/chains/save.ts";
import { FIELD_MAIN_LOOP_HI, FIELD_MAIN_LOOP_LO } from "../lib/engine/positions/FIELD.ts";
import { readVortexSnapshot, vortexLogLine } from "../lib/plugin-vortex-hud/vortex.ts";

const SLOT = 21;
const READY_TIMEOUT_MS = 60000;
// 用户给的坐标（1280×720）。
const VORTEX_X = 740;
const VORTEX_Y = 460;
const PERSON_X = 280;
const PERSON_Y = 680;
const HOLD_MS_DEFAULT = 1500;

function strParam(ctx: RunCtx, key: string): string | undefined {
    const raw = ctx.params[key];
    return raw === undefined ? undefined : String(raw);
}

function intParam(ctx: RunCtx, key: string): number | undefined {
    const raw = ctx.params[key];
    if (raw === undefined) return undefined;
    const v = Number(raw);
    if (!Number.isFinite(v)) return undefined;
    return Math.trunc(v);
}

function rawPointLine(ctx: RunCtx, tag: string): string {
    const map = readIntGlobal(ctx, FIELD_CURRENT_MAP_GLOBAL_ID);
    let out = "";
    for (const p of [6, 7, 8]) {
        out += ` p${p}: type=${readIntGlobal(ctx, FIELD_POINT_TYPE_GLOBAL_ID + p)}` +
            ` objType=${readIntGlobal(ctx, FIELD_OBJECT_TYPE_GLOBAL_ID + p)}` +
            ` flags=0x${readIntGlobal(ctx, FIELD_OBJECT_FLAGS_GLOBAL_ID + p).toString(16)}` +
            ` state=${readIntGlobal(ctx, FIELD_POINT_STATE_GLOBAL_ID + p)}` +
            ` mapState=${readIntGlobal(ctx, FIELD_POINT_MAP_STATE_GLOBAL_ID + map * FIELD_POINT_MAP_STATE_ROW + p)};`;
    }
    return `scenario-save21-vortex-seal: ${tag} raw${out}`;
}

function snapshotLine(ctx: RunCtx, tag: string): string {
    const snap = readVortexSnapshot(ctx);
    return (
        `scenario-save21-vortex-seal: ${tag} b236=${snap.turn} map=0x${snap.map.toString(16)} ` +
        `points=${snap.points.length} ` +
        snap.points.map((point) => vortexLogLine(point)).join(" | ")
    );
}

/** 等两条臂中第一条命中（FIELD 主轮询体 / MES 提示框 / 任意 FIELD 指令兜底）。 */
async function waitFieldOrMes(t: RunCtx, name: string): Promise<Tick> {
    const hit = await t.waitAny(
        [
            { script: "FIELD.BIN", pos: FIELD_MAIN_LOOP_LO },
            { script: "MES.BIN" },
            { script: "FIELD.BIN" },
        ],
        { timeoutMs: 30000 },
    );
    log.warn(`scenario-save21-vortex-seal: ${name} 命中 arm=${hit.index}`);
    return hit.tick;
}

const plugin = {
    name: "scenario-save21-vortex-seal",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            const stage = (strParam(ctx, "stage") ?? "seal").toLowerCase();
            const holdMs = intParam(ctx, "holdMs") ?? HOLD_MS_DEFAULT;

            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: ["FIELD.BIN"] }, titleTick);
            log.warn("scenario-save21-vortex-seal: FIELD.BIN 已载入 ⇒ 等主轮询体（地图就绪）");
            let tick = await awaitPosition(
                t,
                "FIELD.BIN",
                FIELD_MAIN_LOOP_LO,
                FIELD_MAIN_LOOP_HI,
                "scenario-save21:field-ready",
                READY_TIMEOUT_MS,
                "scenario-save21-vortex-seal",
            );
            const turn = readIntGlobal(t, FIELD_TURN_GLOBAL_ID);
            log.warn(
                `scenario-save21-vortex-seal: FIELD ready b236=${turn} ` +
                    `map=0x${readIntGlobal(t, FIELD_CURRENT_MAP_GLOBAL_ID).toString(16)} stage=${stage}`,
            );
            log.warn(snapshotLine(t, "before"));

            if (stage !== "seal") {
                await t.delay(holdMs);
                ctx.exit(0, `scenario-save21-vortex-seal: before-only b236=${turn}`);
                return;
            }

            // ① 点中心旋涡（先 move；命中测试读 read-mouse-pos）。
            tick.input.move(VORTEX_X, VORTEX_Y);
            tick = await waitFieldOrMes(t, "seal-move");
            const sealReceipt = tick.input.click(VORTEX_X, VORTEX_Y);
            log.warn(
                `scenario-save21-vortex-seal: click vortex (${VORTEX_X},${VORTEX_Y}) ` +
                    `queued=${String(sealReceipt.queued)} id=${String(sealReceipt.id)}`,
            );
            // ② 等 hint / 镜头切换（最多 30 s；MES 提示框出现也算命中）。
            await t.delay(1200);
            tick = await waitFieldOrMes(t, "seal-after");
            log.warn(snapshotLine(t, "after-seal"));
            log.warn(rawPointLine(t, "after-seal"));

            // ★ hint「魔物の渦を封鎖した！」是 MES 模态框：先点中心关掉，镜头才会切人。
            tick.input.move(640, 360);
            const hintReceipt = tick.input.click(640, 360);
            log.warn(
                `scenario-save21-vortex-seal: dismiss hint (640,360) ` +
                    `queued=${String(hintReceipt.queued)}`,
            );
            await t.delay(1000);
            tick = await waitFieldOrMes(t, "seal-hint-closed");

            // ③ 选第 5 个人（`(40,680)` 起每个 60 px ⇒ x=40+4*60=280）。
            tick.input.move(PERSON_X, PERSON_Y);
            const personReceipt = tick.input.click(PERSON_X, PERSON_Y);
            log.warn(
                `scenario-save21-vortex-seal: click person5 (${PERSON_X},${PERSON_Y}) ` +
                    `queued=${String(personReceipt.queued)} id=${String(personReceipt.id)}`,
            );
            // ★ 选完第 5 人后镜头停在"下一个人"；再点一次同一个人 = 确认并回到原位
            //   （用户口径：点 (280,680) 选第 5 个人，回到刚才的位置）。
            await t.delay(1200);
            tick = await waitFieldOrMes(t, "person-confirm");
            tick.input.move(PERSON_X, PERSON_Y);
            const confirmReceipt = tick.input.click(PERSON_X, PERSON_Y);
            log.warn(
                `scenario-save21-vortex-seal: confirm person5 (${PERSON_X},${PERSON_Y}) ` +
                    `queued=${String(confirmReceipt.queued)}`,
            );
            await t.delay(holdMs);
            log.warn(snapshotLine(t, "after-person"));
            log.warn(rawPointLine(t, "after-person"));
            ctx.exit(0, `scenario-save21-vortex-seal: seal sequence done b236=${readIntGlobal(t, FIELD_TURN_GLOBAL_ID)}`);
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
