// scripts/plugins/routes/scenario-title-room-info.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`启动到 TITLE → TITLE 的 ROOM/资料按钮 → ROOM 的「情報」→ INFO 第 4 行（道具）→ INFOIT
//   → INFOIT 的戻る → INFO 的戻る → ROOM`。**父帧正对照**在最后一步：INFO 的 `exit` 必须回到
//   **ROOM.BIN**（不是 MENU / FELLOW），这条是"返回 = 帧链、父帧由 call-script 装帧时写"的
//   run 判据（静态口径见 `docs/03-emulator/scripts/INFO.md` §返回语义）。
//
// 为什么单独一条：静态研究（`docs/03-emulator/scripts/INFO.md` / `INFOIT.md`）**没有一次 run 读数**
//   ⇒ 本文件把"TITLE → ROOM → INFO → INFOIT → INFO → ROOM"整条链一次跑完，逐步打 `driver:` 日志。
//   每一步的判据 = 下一步的读输入窗口门；任一 await 超时由 `lib/gates.ts` 的 `exit(5)` 响亮收口
//   （停因 `plugin-exit`、宿主 exit 2），⛔ 不静默 done。
//
// 形状（与 `routes/scenario-save17-alchemy.ts` 同）：一条 `ctx.task` 的顺序 `await`。
//   每步 = **在「读输入窗口」上 move → 等 200 ms → 在同一窗口上 click**（两个读点各提交一条写）：
//   点击分派读的是 hover 下标（INFO 的 `local 106` / INFOIT 的 `local 7e0`），而它只在"鼠标位置
//   变化"的回调里重算（`INFO.BIN.txt:106-119`、`INFOIT.BIN.txt:105-108`）⇒ 点之前必须先 move；
//   ⛔ 不用 `down` / `up`（`intent_executor` 只施加 click / move，见 ALCHEMY 的教训）。
//
// ★ **门的教训（2026-12-05，三次 run）**：
//   ① 进屏后**不能**在"下一条指令"上直接点 —— ROOM / INFO 进屏先做暗转（`i24e 10001` + `wait` +
//      `poll-input`）与建表，`mouse-callback` 是**之后**才登记的（`ROOM.BIN.txt:132`、`INFO.BIN.txt:72`）。
//      第一次 run 在 `ROOM.BIN` 的 `pos=60`（首条指令）就点 ⇒ 输入落进 `poll-input` 被丢掉；
//      第二次 run 加 4 s 墙钟 settle，点击拍 `pos=2500`（= 回调登记行，还在暗转里）⇒ 同样丢。
//      ⇒ 门改成**读输入窗口**（`read-mouse-pos` / `read-mouse-button` 那一段）：它只在回调登记后
//      才出现，命中 = "这一屏真的在收输入"（区间真源 = `tools/script-positions.json`）。
//   ② **静态屏的"按下不放开"**：宿主的 click 抬起闸门除了"2 个按键电平读点 / 500 ms"之外，还要
//      **按下之后跨过 +2 个 Present 帧**（`PointerCore::kCallbackFramesBeforeRelease`；帧线 =
//      `presenter.frameCount()`）。ROOM / INFO / INFOIT 是**静态屏**：按下不改变画面 ⇒ 不重画 ⇒
//      Present 帧不前进 ⇒ **抬起永远不放行**。实测（2026-12-05 diag）：`local 6`（按钮电平）从
//      press 起一直是 1、跨 8 个回调不变；控制层的立即队列深度从 2 涨到 5（队首 click 永远不落地）。
//      旁证：`emu-ctl sample` 的 `screen.frame` 在 ROOM 稳态停在 525 不动。
//      ⇒ 每次 click 之后做一次 **frame kick**：把鼠标移到屏外空点 `(640,400)`、再移回目标 ——
//      hover 下标变化会触发重画（`ROOM.BIN.txt:180-191`）⇒ Present 帧 +2 ⇒ 抬起在**移回目标之后**
//      落地（此时 hover 仍指向目标）。实测：kick 之后 ROOM 立刻走 `0x1494 → 0x1508 → 0x1580 →
//      0x17F4`（`112=4`）⇒ `call-script 35` ⇒ `INFO.BIN`。TITLE 是**动画屏**（每帧 Present）⇒ 不需要 kick。
//
// 用法（cwd = apps/emulator-lift；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\info\appdata `
//     --present headless --skip-logo --audio off --time-limit 180 --plugin scenario-title-room-info
//
// 判据（headless）：exit 0；stderr 里依次出现
//   ① `driver: TITLE.BIN reached`；② `driver: ROOM.BIN reached`；③ `driver: INFO.BIN reached`；
//   ④ `driver: INFOIT.BIN reached`；⑤ `driver: INFO.BIN reached（returned from INFOIT`；
//   ⑥ `driver: ROOM.BIN reached（returned from INFO`（**父帧 = ROOM 的正对照**）；
//   stdout `stop : plugin-exit`；⛔ 无 `gate timeout`。
//   任一步点空 / 换错脚本 ⇒ 下一步的窗口门超时 ⇒ `exit(5)`（失败文案点名门：`driver: <tag>`）。

import type { PluginModule, RunCtx, Tick } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition, waitFirst } from "../lib/chains/gates.ts";
import { INFO_READ_INPUT_HI, INFO_READ_INPUT_LO } from "../lib/engine/positions/INFO.ts";
import { INFOIT_READ_INPUT_HI, INFOIT_READ_INPUT_LO } from "../lib/engine/positions/INFOIT.ts";
import { ROOM_READ_INPUT_HI, ROOM_READ_INPUT_LO } from "../lib/engine/positions/ROOM.ts";
import { TITLE_INPUT_CALLBACK_HI, TITLE_INPUT_CALLBACK_LO } from "../lib/engine/positions/TITLE.ts";
import {
    INFO_BACK,
    INFO_ENTRY_FROM_ROOM,
    INFO_ITEM_ROW,
    INFOIT_BACK,
    TITLE_ROOM,
} from "../lib/engine/scene/INFO.ts";

// 启动到 TITLE 的上限（与 `routes/quit-at-title.ts` 同档：`--skip-logo` 下实测几秒内到）。
const BOOT_TIMEOUT_MS = 120000;

// 每一步（换屏 / 子帧 / 返回）的门上限：点击到真正换脚本还有 1–2 s 的退出清理 / 闪白；ROOM 进屏
// 还有建表（SETMEMOIR 的 `fill-zero` 大循环）⇒ 30 s 足够，超时才是异常。
const GATE_TIMEOUT_MS = 30000;

// move 与 click 之间的墙钟：位置变化 → 下一次鼠标回调里重算 hover 下标；INFO 的回调间隔 = 50 ms、
// INFOIT = 16 ms ⇒ 200 ms 覆盖数个回调（与 ALCHEMY 路由同档）。
const HOVER_SETTLE_MS = 200;

// frame kick 的墙钟（见文件头 ②）：按下 → 等它真的被读进 guest → 探一下有没有已经换屏 →
// 还在本屏才移出 → 移回 → 等释放落地。
const KICK_SETTLE_MS = 400;

// "松开是否已经自己落地"的探测上限：起点是两臂（目标脚本 / 本屏读窗口），必有一臂马上命中；
// 5 s 只是兜底（真超时 = 两屏都不跑了，那是异常）。
const KICK_PROBE_TIMEOUT_MS = 5000;

// kick 的"屏外空点"（1280×720）：ROOM 的左侧立绘 / INFO / INFOIT 的列表左侧都命中不到任何框。
const KICK_AWAY = { x: 640, y: 400 } as const;

/** 1280×720 参考系里的一个点（场景表导出的形状）。 */
interface Point {
    readonly x: number;
    readonly y: number;
}

/**
 * 一步的**唯一形状**：在 `[lo,hi)` 读输入窗口上提交 `move`，等 `HOVER_SETTLE_MS` 让 guest 重算
 * hover，再在同一个窗口的下一次命中上提交 `click`（同一坐标）；`kick=true` 时补一次 frame kick。
 *
 * @param t RunCtx（`ctx.task` 的 continuation）。
 * @param script 当前脚本 marker 文件名（门）。
 * @param lo 读输入窗口下界（含）。
 * @param hi 读输入窗口上界（不含）。
 * @param point 目标点（`lib/scene/INFO.ts` 的常量）。
 * @param tag 门的名字前缀（失败文案 `driver: <tag>: gate timeout`）。
 * @param what 日志里的人话（哪个按钮）。
 * @param moveTick 已经拿到的 Tick（只有 boot 那一步用：`bootToTitle` 返回的就是 TITLE 的读点拍）。
 * @param kick 是否在 click 之后补 frame kick（静态屏要；TITLE 不用）。
 * @param to 这一下点击的**目标脚本**（kick 之前先探它：已经换屏 ⇒ 松开已落地 ⇒ 跳过 kick）。
 */
async function hoverThenClick(
    t: RunCtx,
    script: string,
    to: string,
    lo: number,
    hi: number,
    point: Point,
    tag: string,
    what: string,
    moveTick?: Tick,
    kick = true,
): Promise<void> {
    let tick = moveTick;
    if (tick === undefined) {
        tick = await awaitPosition(t, script, lo, hi, `${tag}:move`, GATE_TIMEOUT_MS, "driver");
    }
    tick.input.move(point.x, point.y);
    await t.delay(HOVER_SETTLE_MS);
    tick = await awaitPosition(t, script, lo, hi, `${tag}:click`, GATE_TIMEOUT_MS, "driver");
    tick.input.click(point.x, point.y);
    log.info(
        `driver: click ${what} @ (${point.x},${point.y})（窗口 [${lo},${hi})；move → 等 ` +
            `${HOVER_SETTLE_MS} ms → click）`,
    );
    if (!kick) return;

    // ★ frame kick：静态屏按下后不重画 ⇒ Present 帧不前进 ⇒ 抬起闸门不放行（文件头 ②）。
    //   先等一拍再探：有的屏（INFO 的行 / INFOIT 的戻る）按下就会重画 ⇒ 松开自己落地、根本不用 kick。
    await t.delay(KICK_SETTLE_MS);
    const probe = await waitFirst(
        t,
        [
            { where: { script: to }, tag: "to" },
            { where: { script, lo, hi }, tag: "from" },
        ],
        KICK_PROBE_TIMEOUT_MS,
        "driver",
    );
    if (probe.tag === "to") {
        log.info(`driver: 松开已自己落地（已换到 ${to}）⇒ 跳过 frame kick`);
        return;
    }
    probe.tick.input.move(KICK_AWAY.x, KICK_AWAY.y);
    await t.delay(KICK_SETTLE_MS);
    tick = await awaitPosition(t, script, lo, hi, `${tag}:kick-back`, GATE_TIMEOUT_MS, "driver");
    tick.input.move(point.x, point.y);
    await t.delay(KICK_SETTLE_MS);
    log.info("driver: frame kick 完成（移出 → 移回；Present 帧 +2 ⇒ 抬起已放行）");
}

const plugin = {
    name: "scenario-title-room-info",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            // ① 启动到 TITLE（门 = TITLE 的输入回调段；命中拍的 Tick 直接用来提交第一次 move）。
            const titleTick = await bootToTitle(t, { timeoutMs: BOOT_TIMEOUT_MS });
            log.info("driver: TITLE.BIN reached（boot:title 门）");

            // ② TITLE → ROOM：点 TITLE 的 ROOM/资料按钮（hittest 下标 2 的框中心）。
            //    TITLE 是动画屏（每帧 Present）⇒ 不需要 kick。
            await hoverThenClick(
                t,
                "TITLE.BIN",
                "ROOM.BIN",
                TITLE_INPUT_CALLBACK_LO,
                TITLE_INPUT_CALLBACK_HI,
                TITLE_ROOM,
                "driver:title-room",
                "TITLE 的 ROOM/资料",
                titleTick,
                false,
            );
            // ROOM 的读输入窗口只在回调登记后出现（暗转期间没有）⇒ 命中 = ROOM 真的在收输入。
            let tick = await awaitPosition(
                t,
                "ROOM.BIN",
                ROOM_READ_INPUT_LO,
                ROOM_READ_INPUT_HI,
                "driver:room",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: ROOM.BIN reached（读输入窗口；pos=${tick.now.pos}）`);

            // ③ ROOM → INFO：点 ROOM 的「情報」项（hittest 下标 4；同一个 call-script 入口，无参数通道）。
            await hoverThenClick(
                t,
                "ROOM.BIN",
                "INFO.BIN",
                ROOM_READ_INPUT_LO,
                ROOM_READ_INPUT_HI,
                INFO_ENTRY_FROM_ROOM,
                "driver:room-info",
                "ROOM 的「情報」",
            );
            tick = await awaitPosition(
                t,
                "INFO.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                "driver:info",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: INFO.BIN reached（读输入窗口；pos=${tick.now.pos}）`);

            // ④ INFO → INFOIT：点第 4 行（道具）⇒ 708001 = 3 ⇒ call-script 起 INFOIT 子帧。
            await hoverThenClick(
                t,
                "INFO.BIN",
                "INFOIT.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                INFO_ITEM_ROW,
                "driver:info-item",
                "INFO 第 4 行（道具）",
            );
            tick = await awaitPosition(
                t,
                "INFOIT.BIN",
                INFOIT_READ_INPUT_LO,
                INFOIT_READ_INPUT_HI,
                "driver:infoit",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: INFOIT.BIN reached（读输入窗口；pos=${tick.now.pos}）`);

            // ⑤ INFOIT → INFO：点子帧的戻る ⇒ exit 回父帧 INFO（回填 708002 = 0）。
            await hoverThenClick(
                t,
                "INFOIT.BIN",
                "INFO.BIN",
                INFOIT_READ_INPUT_LO,
                INFOIT_READ_INPUT_HI,
                INFOIT_BACK,
                "driver:infoit-back",
                "INFOIT 的戻る",
            );
            tick = await awaitPosition(
                t,
                "INFO.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                "driver:info-returned",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: INFO.BIN reached（returned from INFOIT；pos=${tick.now.pos}）`);

            // ⑥ INFO → ROOM：**父帧正对照** —— INFO 的 exit 必须回到当初 call-script 它的 ROOM，
            //   而不是 MENU / FELLOW（这两条是别的入口，见 INFO.md §返回语义）。
            await hoverThenClick(
                t,
                "INFO.BIN",
                "ROOM.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                INFO_BACK,
                "driver:info-back",
                "INFO 的戻る",
            );
            tick = await awaitPosition(
                t,
                "ROOM.BIN",
                ROOM_READ_INPUT_LO,
                ROOM_READ_INPUT_HI,
                "driver:room-returned",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: ROOM.BIN reached（returned from INFO；pos=${tick.now.pos}）`);

            t.exit(0, "driver: room-info roundtrip");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
