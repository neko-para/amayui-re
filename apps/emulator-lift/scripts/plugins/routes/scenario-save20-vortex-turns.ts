// scripts/plugins/routes/scenario-save20-vortex-turns.ts —— **测试驱动**：SAVE20 → FIELD → 连续「结束回合」，
// 逐回合记录 3 个魔物の渦（p4/p5/p6）的 名字 / 已出-上限 / 下次回合，并给 HUD 截图留窗口。
//
// ★ 这是**可复跑的复现入口**，不是发行插件：
//   · 载入链 = `bootToTitle` → `loadSave(20, {expect:["FIELD.BIN"]})`（真翻页 / 真读档，⛔ 不改存档）；
//   · 「结束回合」= **窗口右上角按钮**，坐标 `(1220,45)`（既有读数 = `routes/scenario-save07-battle.ts`
//     的 `TURN_END_X/Y`；本轮先用 `b236` 前后读数确认，再连点）。
//   · 每回合：click → 等 `FIELD.BIN` 主轮询体（`ctx.at`，**一条持久订阅**）→ 读 `b236`；
//     `b236` 真的变了才记下一回合。⛔ 不按墙钟猜"已经过了一回合"。
//   · 参数：`{"save":{"slot":20},"vortexTurns":{"turns":8,"clickx":1220,"clicky":45,"holdMs":900}}`
//     `turns` = 连点次数（0 = 只看初始回合 / 截图用）；`clickx/clicky` 只用于坐标校正；
//     `holdMs` = 最后一次回合变化后保持窗口的时间（给 `--present-screenshot` 留最后一帧）。
//
// ★ 三条**实测出来的**输入事实（2026-12-07）：
//   1. 宿主每条 hook 注册打一行 info，而插件日志有 **100 行**硬上限（`PluginHost::kLogLineLimit`）
//      ⇒ 逐拍 `ctx.once` 会在第一回合就烧掉上限、把后面的读数全吞掉。⇒ 两条**持久 `ctx.at`**
//      （FIELD 主轮询体 + MES 模态框）是唯一可行的采样方式。
//   2. SAVE20 的回合结束会弹 **MES.BIN** 消息框（`call-script 0x50e3`；「精霊の芽を占拠された!」等）。
//      它由 `MES.BIN` 的 `mouse-callback 10` 处理，**右键**才能关（左键点中心 5 次仍卡，实测）；
//      且 MES 打开期间 FIELD 主轮询体不跑 ⇒ 必须单独订阅 `MES.BIN`。
//   3. guest 的命中测试读 `read-mouse-pos` ⇒ 任何 retry 都必须 `move` **先于** `click`（只发 click
//      不会改光标位置，2026-12-07 的 4 次 retry 全失败）。
//
// ★ 逐回合读数与 HUD **同源**：都用 `lib/vortex.ts`（`readVortexSnapshot` / `vortexLogLine`）。
//
// 用法（cwd = apps/emulator-lift；私有 appdata 从 `saves/` 复制，⛔ 不写 `saves/`；
// ★ `--game-dir` 用 `links/raw` = 原版日文文本池：`links/install` 在本工作区是 CN 覆盖后的安装，
//   同一个 id 会读成中文名，与验收的日文名对不上）：
//   out/amayui-cli --game-dir ../../links/raw \
//     --appdata ../../.tmp/vortex-hud-data/appdata \
//     --present window --present-hidden --skip-logo --audio off --time-limit 900 --log-level warn \
//     --plugin scenario-save20-vortex-turns --plugin vortex-hud \
//     --plugin-param '{"save":{"slot":20},"vortexTurns":{"turns":8}}' \
//     --present-screenshot '../../.tmp/vortex-hud-data/frames/turn-8.bmp'

import type { PluginModule, RunCtx, Tick } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition } from "../lib/chains/gates.ts";
import { FIELD_CURRENT_MAP_GLOBAL_ID, FIELD_TURN_GLOBAL_ID } from "../lib/engine/globals/field.ts";
import { readIntGlobal } from "../lib/engine/read.ts";
import { loadSave } from "../lib/chains/save.ts";
import { FIELD_MAIN_LOOP_HI, FIELD_MAIN_LOOP_LO } from "../lib/engine/positions/FIELD.ts";
import { MES_MAIN_LOOP_JMP_POS } from "../lib/engine/positions/MES.ts";
import { readVortexSnapshot, vortexLogLine } from "../lib/plugin-vortex-hud/vortex.ts";

const SLOT = 20;
// 右上角「ターン終了」（结束回合）。与 `scenario-save07-battle.ts` 同一坐标；本轮用 b236 前后读数确认。
const TURN_END_X_DEFAULT = 1220;
const TURN_END_Y_DEFAULT = 45;
// 读档后等地图就绪的上限。
const READY_TIMEOUT_MS = 60000;
// 主轮询体连续多少拍 b236 不变才重试一次「结束回合」（≈10 s @60 fps；只处理"点击被吞"，
// 模态框另有 MES.BIN 订阅，不靠这个）。
const TURN_RETRY_TICKS = 600;
// 每回合变化后保持 **输入静止** 的拍数（≈2 s @60 fps）—— 给 `--present-screenshot` / 观察留窗口。
const TURN_COOLDOWN_TICKS = 120;
// MES 消息框中心（1280×720）。SAVE20 的「精霊の芽を占拠された！」是**可点击关闭的 hint**：
// 点中心 → hint 关闭 → 回到 FIELD 后再点右上角「结束回合」（lead 2026-12-07 口径）。
// 首次点击延迟 = 120 个 MES 主轮询体轮次（每轮一次、主循环带 `sleep 1`），避免点在 hint 还没画出来的时候。
const DIALOG_X = 640;
const DIALOG_Y = 360;
// 每 120 个 MES **主轮询体轮次**（`MES_MAIN_LOOP_JMP_POS`，每轮一次）重试一次：2026-12-10 起
// `ctx.at` 拒绝 `{script}` 整本订阅（`AtWhereAt`），而逐指令计数换成了逐轮采样 ⇒ 同常数下节拍
// 比原来稀（主循环带 `sleep 1`），对"对话框还在就多等一会儿再点"是安全方向。
const MES_RETRY_TICKS = 120;
// 整轮看门狗（墙钟；只用于响亮失败，不参与回合判定）。
const WATCHDOG_MS = 600000;
// 最后一次回合变化后保持窗口的时间（给 --present-screenshot 覆盖写留最后一帧）。
const HOLD_MS_DEFAULT = 900;

/** 一次「点结束回合 → 等 b236 变」的运行状态（两条 `ctx.at` 共用）。 */
interface TurnState {
    remaining: number;
    prev: number;
    lastTurn: number;
    clicks: number;
    waiting: boolean;
    cooldown: number;
    stalled: number;
    finished: boolean;
}

function intParam(ctx: RunCtx, key: string): number | undefined {
    const raw = ctx.params[key];
    if (raw === undefined) return undefined;
    const v = Number(raw);
    if (!Number.isFinite(v)) return undefined;
    return Math.trunc(v);
}

/** 打一份当前快照（单行：b236 / 地图 / 每个 type5 点的三行文本）。 */
function snapshotLine(ctx: RunCtx, tag: string): string {
    const snap = readVortexSnapshot(ctx);
    return (
        `scenario-save20-vortex-turns: ${tag} b236=${snap.turn} map=0x${snap.map.toString(16)} ` +
        `points=${snap.points.length} ` +
        snap.points.map((point) => vortexLogLine(point)).join(" | ")
    );
}

/** move + click（guest 的命中测试读 `read-mouse-pos` ⇒ move 必须先发）。 */
function moveClick(tick: Tick, x: number, y: number, button?: "left" | "right" | "middle"): void {
    tick.input.move(x, y);
    tick.input.click(x, y, button);
}

const plugin = {
    name: "scenario-save20-vortex-turns",
    start(ctx: RunCtx): void {
        const turns = intParam(ctx, "turns") ?? 8;
        const x = intParam(ctx, "clickx") ?? TURN_END_X_DEFAULT;
        const y = intParam(ctx, "clicky") ?? TURN_END_Y_DEFAULT;
        const holdMs = intParam(ctx, "holdMs") ?? HOLD_MS_DEFAULT;

        let state: TurnState | null = null;
        let resolveDone: (() => void) | null = null;
        let mesCooldown = 0;

        // ---- ① FIELD 主轮询体：点结束回合 / 等 b236 变 / 被吞后重试 ----
        ctx.at({ script: "FIELD.BIN", pos: FIELD_MAIN_LOOP_LO }, (tick, next) => {
            const st = state;
            if (st === null) {
                next();
                return;
            }
            const turn = readIntGlobal(ctx, FIELD_TURN_GLOBAL_ID);
            if (st.cooldown > 0) {
                st.cooldown -= 1;
                next();
                return;
            }
            if (!st.waiting && st.remaining > 0) {
                moveClick(tick, x, y);
                st.clicks += 1;
                st.waiting = true;
                st.prev = turn;
                st.stalled = 0;
                mesCooldown = MES_RETRY_TICKS;
                log.warn(
                    `scenario-save20-vortex-turns: click #${st.clicks} at (${x},${y}) — 等 b236 从 ${st.prev} 变化`,
                );
            } else if (st.waiting) {
                st.stalled += 1;
                if (turn !== st.prev) {
                    st.lastTurn = turn;
                    st.prev = turn;
                    st.remaining -= 1;
                    st.waiting = false;
                    st.stalled = 0;
                    st.cooldown = TURN_COOLDOWN_TICKS;
                    mesCooldown = 0;
                    log.warn(`scenario-save20-vortex-turns: click #${st.clicks} 生效 — b236=${turn}`);
                    log.warn(snapshotLine(ctx, `after-click:${st.clicks}`));
                    if (st.remaining <= 0 && !st.finished) {
                        st.finished = true;
                        if (resolveDone !== null) resolveDone();
                    }
                } else if (st.stalled >= TURN_RETRY_TICKS) {
                    // 点击被吞（不在模态框里；MES 的情况由下面的订阅处理）。
                    st.stalled = 0;
                    st.clicks += 1;
                    moveClick(tick, x, y);
                    log.warn(
                        `scenario-save20-vortex-turns: b236 仍=${st.prev} ⇒ 重试结束回合 ` +
                            `(${x},${y})（第 ${st.clicks} 次点击）`,
                    );
                }
            }
            next();
        });

        // ---- ② MES.BIN hint：左键点中心（每 120 个 MES 主轮询体轮次重试一次；不提前放下 waiting）----
        //   ★ 采样点 = MES 主轮询体尾的 `jmp`（`MES_MAIN_LOOP_JMP_POS`，每轮一次）。⛔ 不用
        //     `ctx.at({script:"MES.BIN"})` 整本订阅：2026-12-10 起该形态被 API 拒绝（`AtWhereAt`）。
        ctx.at({ script: "MES.BIN", pos: MES_MAIN_LOOP_JMP_POS }, (tick, next) => {
            const st = state;
            if (st !== null && st.waiting) {
                if (mesCooldown === 0) {
                    mesCooldown = MES_RETRY_TICKS;
                    log.warn(
                        `scenario-save20-vortex-turns: MES hint（b236 仍=${st.prev}）⇒ ` +
                            `右键中心 (${DIALOG_X},${DIALOG_Y}) 关闭`,
                    );
                    // ★ MES.BIN 的 `mouse-callback 10` 实测右键能关（左键中心 5 次仍卡）。
                    moveClick(tick, DIALOG_X, DIALOG_Y, "right");
                } else {
                    mesCooldown -= 1;
                }
            }
            next();
        });

        // ---- ③ 整轮看门狗（从 start 注册；`ctx.task` 在 task continuation 里会报"没有当前 RunCtx"）----
        ctx.task(async (w) => {
            await w.delay(WATCHDOG_MS);
            if (state !== null && !state.finished) {
                ctx.exit(5, `scenario-save20-vortex-turns: ${WATCHDOG_MS / 1000} s 看门狗超时（b236=${state.prev}）`);
            }
        });

        // ---- ④ 主链 ----
        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: ["FIELD.BIN"] }, titleTick);
            log.warn("scenario-save20-vortex-turns: FIELD.BIN 已载入 ⇒ 等主轮询体（地图就绪）");
            await awaitPosition(
                t,
                "FIELD.BIN",
                FIELD_MAIN_LOOP_LO,
                FIELD_MAIN_LOOP_HI,
                "scenario-save20:field-ready",
                READY_TIMEOUT_MS,
                "scenario-save20-vortex-turns",
            );
            const turn = readIntGlobal(t, FIELD_TURN_GLOBAL_ID);
            log.warn(
                `scenario-save20-vortex-turns: FIELD ready b236=${turn} ` +
                    `map=0x${readIntGlobal(t, FIELD_CURRENT_MAP_GLOBAL_ID).toString(16)} click=(${x},${y}) ` +
                    `turns=${turns}`,
            );
            log.warn(snapshotLine(t, "initial"));
            if (turns > 0) {
                state = {
                    remaining: turns,
                    prev: turn,
                    lastTurn: turn,
                    clicks: 0,
                    waiting: false,
                    cooldown: TURN_COOLDOWN_TICKS,
                    stalled: 0,
                    finished: false,
                };
                const done = new Promise<void>((resolve) => {
                    resolveDone = resolve;
                });
                await done;
                const finalTurn = state.lastTurn;
                log.warn(`scenario-save20-vortex-turns: ${turns} 次结束回合完成 ⇒ b236=${finalTurn}`);
                // 给 screenshot（每帧覆盖写同一张）留最后一帧；再正常收口。
                await t.delay(holdMs);
                ctx.exit(0, `scenario-save20-vortex-turns: ${turns} end-turn click(s), b236=${finalTurn}`);
            } else {
                await t.delay(holdMs);
                ctx.exit(0, `scenario-save20-vortex-turns: initial only, b236=${turn}`);
            }
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
