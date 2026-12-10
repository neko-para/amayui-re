// scripts/plugins/routes/scenario-save17-alchemy-helper-info.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`载入存档 17 → REIGN 固定 UI 按钮 7（STUDIO）→ ALCHEMY → hover 首配方（alchemy-helper
//   面板出现）→ 点 helper 面板下方的「情报」按钮 → INFO.BIN（由 helper 的 `tick.scriptlet` 在
//   ALCHEMY **内部**加载，不退出 ALCHEMY）→ 点 INFO 戻る → callGuest → 回 ALCHEMY `0xD24`
//   → **输入恢复**（hover 再次读到物品 id / helper 再打一条 `show/lock`）`。
//
// ★ **一次 run 同时覆盖两个插件**：`--plugin alchemy-helper --plugin scenario-save17-alchemy-helper-info`。
//   · INFO 的加载**不在本文件里**：`alchemy-helper.ts` 在 ALCHEMY 的输入读点读 local（光标 / 按钮位），
//     边沿 `0 → 1` 且落在按钮矩形 ⇒ 记 `pendingInfo`，下一次主轮询体尾 `jmp`（0xD50）用
//     `tick.scriptlet([callScript INFO, callGuest 0x283C])` 提交。本文件只负责把鼠标**点上去**。
//   · `callGuest 0x283C` = FELLOW 清理块里 `sub 3f7 1` 的**下一条** `call 0x146C`：重登记
//     joy / mouse callback → 7 个 draw → `jmp 0x6058`（= `ret`）⇒ 回 payload +12 的尾条 jmp
//     ⇒ 回 `0xD24`。⛔ 跳过 `sub 3f7 1`（FELLOW 专用：会把当前 tab 减一）。
//   · 本驱动的日志判据：`alchemy-helper: INFO button ⇒ accepted=true applied=true`（helper 打）、
//     `driver: INFO.BIN reached`、`driver: INFO 退出 ⇒ callGuest 命中 ALCHEMY register 块`、
//     `driver: ALCHEMY hover 已恢复（item=…）⇒ 输入回调重登记生效`。
//
// ★ **时序**（与 `routes/scenario-save17-alchemy.ts` / `-scriptlet.ts` 同一套）：
//   · 进 ALCHEMY 后等 1 s：回调登记 + 列表可命中；再 `move(370,205)`（位置变化才会重算 hover）。
//   · helper 面板锁定后再移开去点按钮（面板**不跟 hover 走** —— 这正是它存在的理由，见插件头）。
//   · INFO 是**静态屏**：点戻る后按下不重画 ⇒ 抬起闸门不放行（`INFO.md` §运行读数 ②）⇒ 复制
//     `scenario-title-room-info.ts` 的 **frame kick**（移出 → 移回）让 Present 帧 +2。
//   · ★ **不再在 `0xD24` 当场 exit**：本步要验"输入恢复"，所以让 `get-input-type` 真的执行
//     （callback 若没恢复 ⇒ 引擎弹 `Depth が不正です`，外部判据 = stderr 0 条）；回到 `0xD24`
//     后再等 1 s、把鼠标移回首配方 wiggle，读到非 0 物品 id（= hover 重算，只有 ALCHEMY 的
//     mouse callback 在跑才可能）才 `exit(0)`。
//
// ⚠ **本步只验"重登记"**：`callGuest` 跳过了 `sub 3f7 1`，所以 tab 不变；7 个 draw 按当前状态重绘。
//
// 用法（cwd = apps/emulator-lift；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata `
//     --present headless --skip-logo --audio off --time-limit 180 `
//     --plugin alchemy-helper --plugin scenario-save17-alchemy-helper-info
//
// 判据（headless）：exit 0；stderr 依次出现
//   ① `alchemy-helper: INFO button ⇒ accepted=true applied=true code=none`（helper 的 scriptlet 回执）；
//   ② `driver: INFO.BIN reached`；③ `driver: INFO 退出 ⇒ callGuest 命中 ALCHEMY register 块`；
//   ④ `driver: ALCHEMY hover 已恢复（item=0x…）`；⑤ **第二条** `alchemy-helper: show/lock …`；
//   ⛔ 无 `gate timeout`、⛔ 无 `Depth が不正です` / `MessageBoxA`。
//   scriptlet `applied=false` 不会由本文件兜底（helper 是发行插件、⛔ 不 exit）⇒ 本文件的 INFO 门会
//   超时 `exit(5)`（文案点名 `driver:info`）；输入没恢复同样 `exit(5)`（`driver:info-restored`）。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition, awaitWhere, waitFirst } from "../lib/chains/gates.ts";
import { hex } from "../lib/format.ts";
import { readAlchemyFacilityId, readAlchemyItemId } from "../lib/plugin-alchemy-helper/alchemy.ts";
import { ALCHEMY_INPUT_READ_POS, ALCHEMY_REGISTER_POS, ALCHEMY_SCRIPTLET_RESUME_POS } from "../lib/engine/positions/ALCHEMY.ts";
import { INFO_READ_INPUT_HI, INFO_READ_INPUT_LO } from "../lib/engine/positions/INFO.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/engine/positions/REIGN.ts";
import { loadSave } from "../lib/chains/save.ts";
import { ALCHEMY_FIRST_RECIPE, ALCHEMY_HELPER_INFO_BUTTON, ALCHEMY_WORKSHOP_POINT } from "../lib/engine/scene/ALCHEMY.ts";
import { INFO_BACK } from "../lib/engine/scene/INFO.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;

// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏 / INFO 实测 ~10 s 级；与 `scenario-save17-alchemy.ts` 同档）。
const GATE_TIMEOUT_MS = 60000;

// 进 ALCHEMY 后的 settle：回调登记 + 列表可命中（`ALCHEMY.md` §输入点：进屏 ~1 s 内命中测试返回 -1）。
const ENTRY_SETTLE_MS = 1000;

// hover 与 click 之间的墙钟：位置变化 → 下一次鼠标回调里重算；200 ms 覆盖数个 50 ms 回调。
const HOVER_SETTLE_MS = 200;

// hover 首配方的 wiggle：每 200 ms 改一次 y（位置变化才重算），≤25 轮 / 5 s（同 `scenario-save17-alchemy`）。
const HOVER_STEP_MS = 200;
const HOVER_ROUNDS = 25;

// 读到 id 后再等 helper 的 200 ms 解析 / 下一个 `at`（`POLL_MS`）⇒ 给它三拍。
const PANEL_SETTLE_MS = 600;

// INFO 到达后的**抓屏留窗**（窗口档用 `--present-screenshot "…\f-{frame}.bmp"` 按帧取；静态屏
// 只在入口 / 点击时 Present，3 s 足够覆盖若干帧，也不拖长 headless 判据）。
const INFO_HOLD_MS = 3000;

// frame kick（复制 `scenario-title-room-info.ts`）：按下 → 等它被读进 guest → 探一下是否已换屏 →
// 还在本屏才移出 → 移回 → 等释放落地。INFO 的戻る按下不重画 ⇒ 必须靠这两次 hover 变化推 Present。
const KICK_SETTLE_MS = 400;
const KICK_PROBE_TIMEOUT_MS = 5000;
const KICK_AWAY = { x: 640, y: 400 } as const;

/** INFO 按钮中心（矩形真源 = `lib/scene/ALCHEMY.ts`；这里只算中心，⛔ 不另抄坐标）。 */
const INFO_BUTTON_CENTER = {
    x: ALCHEMY_HELPER_INFO_BUTTON.x + Math.trunc(ALCHEMY_HELPER_INFO_BUTTON.w / 2),
    y: ALCHEMY_HELPER_INFO_BUTTON.y + Math.trunc(ALCHEMY_HELPER_INFO_BUTTON.h / 2),
} as const;

const plugin = {
    name: "scenario-save17-alchemy-helper-info",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            // ① 启动到 TITLE → 读档 17（落点 REIGN）。
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(`driver: REIGN.BIN reached (slot ${SLOT}) ⇒ 点固定 UI 底排按钮 7（STUDIO）`);

            // ② REIGN：读输入窗口上 move，下一拍 click（与既有 ALCHEMY / scriptlet 路由同一序列）。
            let tick = await awaitWhere(
                t,
                { script: "REIGN.BIN", lo: REIGN_READ_INPUT_LO, hi: REIGN_READ_INPUT_HI },
                "driver:reign-read",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.move(ALCHEMY_WORKSHOP_POINT.x, ALCHEMY_WORKSHOP_POINT.y);
            tick = await awaitWhere(t, { script: "REIGN.BIN" }, "driver:reign-next", GATE_TIMEOUT_MS, "driver");
            tick.input.click(ALCHEMY_WORKSHOP_POINT.x, ALCHEMY_WORKSHOP_POINT.y);
            log.info("driver: click submitted（按钮 7 = STUDIO）⇒ 等 ALCHEMY.BIN");

            // ③ 进 ALCHEMY：先 settle 1 s 再 hover 首配方。★ 必须 **wiggle**（y 每 200 ms 在 y / y+1
            //    之间变）：ALCHEMY 只在"鼠标位置变化"时重算 hover（`ALCHEMY.md` §输入点），而且进屏后
            //    ~1 s 内命中测试返回 -1 ⇒ 单次 move 可能永远等不到 id（`scenario-save17-alchemy` 同法）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:alchemy", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)})`);
            await t.delay(ENTRY_SETTLE_MS);
            let itemId = 0;
            let facilityId = 0;
            for (let round = 0; round < HOVER_ROUNDS; round += 1) {
                tick = await awaitWhere(
                    t,
                    { script: "ALCHEMY.BIN" },
                    `driver:alchemy-hover:${round}`,
                    GATE_TIMEOUT_MS,
                    "driver",
                );
                tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y + (round % 2));
                await t.delay(HOVER_STEP_MS);
                itemId = readAlchemyItemId(t);
                facilityId = readAlchemyFacilityId(t);
                if (itemId !== 0 || facilityId !== 0) break;
            }
            if (itemId === 0 && facilityId === 0) {
                log.warn(
                    `driver: hover (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y}) ` +
                        `${HOVER_ROUNDS} 轮没读到 id ⇒ exit(5)`,
                );
                t.exit(5, "driver: alchemy hover");
                return;
            }
            log.info(`driver: hover 首配方 ⇒ item=${hex(itemId)} facility=${hex(facilityId)}（等 helper 面板）`);
            await t.delay(PANEL_SETTLE_MS);

            // ④ 点 helper 的 INFO 按钮：在**输入读点**上 move → 200 ms → 同一个点上 click。
            //    （helper 在读点之后读 local 并做边沿检测；这里不需要 ALCHEMY 自己的 hover。）
            tick = await awaitWhere(
                t,
                { script: "ALCHEMY.BIN", pos: ALCHEMY_INPUT_READ_POS },
                "driver:info-button-move",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.move(INFO_BUTTON_CENTER.x, INFO_BUTTON_CENTER.y);
            await t.delay(HOVER_SETTLE_MS);
            tick = await awaitWhere(
                t,
                { script: "ALCHEMY.BIN", pos: ALCHEMY_INPUT_READ_POS },
                "driver:info-button-click",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.click(INFO_BUTTON_CENTER.x, INFO_BUTTON_CENTER.y);
            log.info(
                `driver: click INFO 按钮 @ (${INFO_BUTTON_CENTER.x},${INFO_BUTTON_CENTER.y})` +
                    "（helper 在下一轮主轮询体尾的 jmp 提交 scriptlet）⇒ 等 INFO.BIN",
            );

            // ⑤ 等 INFO 子帧（helper 的 scriptlet `callScript INFO` 生效 ⇒ 当前脚本换成 INFO.BIN）。
            tick = await awaitPosition(
                t,
                "INFO.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                "driver:info",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(`driver: INFO.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ★ **返回探针（同步）**：INFO 的 `exit` 回到 scriptlet 的**下一条 op**（`callGuest`），
            //   它的目标 `0x283C` 是 INFO 退出后**第一条被派发的 ALCHEMY 指令**（scratch 里的
            //   `callGuest` 自己对外不可见）。断言它 == `ALCHEMY_REGISTER_POS`：
            //   · 若不是 ⇒ 尾条 / callGuest 的编码坏了（`exit(5)`）；
            //   · 是 `0x283C` 也就证明**跳过了** `sub 3f7 1`（`0x2820`）。
            //   ⚠ 不再像上一版那样在 `0xD24` 当场 `exit`：本步要让它**真的执行** `get-input-type`，
            //   由 `call 0x146C` 恢复的 callback 来证明输入已回来（无 callback 恢复 ⇒ 引擎会弹
            //   `Depth が不正です`；外部判据 = stderr 里 0 条）。
            // ★ **返回探针**：`ctx.once({script})` 的语义 = **该脚本的下一条指令**（`once` / `waitAny`
            //   保留 script-only 形态；`ctx.at` 2026-12-10 起拒绝它 —— `AtWhereAt` 无 script-only）。
            //   它给的 Tick 的 `now.pos` 就是"INFO 退出后第一条被派发的 ALCHEMY 指令"，与旧版整本
            //   订阅的第一拍逐条等价。断言它 == `ALCHEMY_REGISTER_POS`：
            //   · 若不是 ⇒ 尾条 / callGuest 的编码坏了（`exit(5)`）；
            //   · 是 `0x283C` 也就证明**跳过了** `sub 3f7 1`（`0x2820`）。
            //   ⚠ 不再像上一版那样在 `0xD24` 当场 `exit`：本步要让它**真的执行** `get-input-type`，
            //   由 `call 0x146C` 恢复的 callback 来证明输入已回来（无 callback 恢复 ⇒ 引擎会弹
            //   `Depth が不正です`；外部判据 = stderr 里 0 条）。
            const atTick = await awaitWhere(
                t,
                { script: "ALCHEMY.BIN" },
                "driver:alchemy-return",
                GATE_TIMEOUT_MS,
                "driver",
            );
            if (atTick.now.pos !== ALCHEMY_REGISTER_POS) {
                log.warn(
                    `driver: INFO 退出后第一条 ALCHEMY 指令 pos=0x${atTick.now.pos.toString(16)} ` +
                        `≠ callGuest 目标 pos=0x${ALCHEMY_REGISTER_POS.toString(16)}` +
                        "（callGuest / 尾条编码坏了）⇒ exit(5)",
                );
                t.exit(5, "driver: info did not reach callGuest");
            } else {
                log.info(
                    `driver: INFO 退出 ⇒ callGuest 命中 ALCHEMY register 块（pos=0x` +
                        `${ALCHEMY_REGISTER_POS.toString(16).toUpperCase()}，已跳过 sub 3f7 1）`,
                );
            }

            // **输入恢复门 = resume 窗口** `[0xD24,0xD28)`：callGuest 的块尾 `jmp 0x6058`（= `ret`）
            // 先弹回 payload +12 的尾条 jmp，再由它回到 `0xD24`；超时 ⇒ `awaitPosition` 的 `exit(5)`。
            const resumeGate = awaitPosition(
                t,
                "ALCHEMY.BIN",
                ALCHEMY_SCRIPTLET_RESUME_POS,
                ALCHEMY_SCRIPTLET_RESUME_POS + 4,
                "driver:info-resume",
                GATE_TIMEOUT_MS,
                "driver",
            );

            // 窗口档抓屏窗（静态屏：留 3 s，按帧截图归档 `.tmp/scriptlet/info-full.png`）。
            await t.delay(INFO_HOLD_MS);

            // ⑥ INFO 的戻る：读输入窗口上 move → 200 ms → 同一窗口 click；再按 INFO 的静态屏时序
            //    补 frame kick（见文件头 / `INFO.md` §运行读数 ②）。
            tick = await awaitPosition(
                t,
                "INFO.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                "driver:info-back-move",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.move(INFO_BACK.x, INFO_BACK.y);
            await t.delay(HOVER_SETTLE_MS);
            tick = await awaitPosition(
                t,
                "INFO.BIN",
                INFO_READ_INPUT_LO,
                INFO_READ_INPUT_HI,
                "driver:info-back-click",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.click(INFO_BACK.x, INFO_BACK.y);
            log.info(
                `driver: click INFO 戻る @ (${INFO_BACK.x},${INFO_BACK.y})` +
                    `（move → 等 ${HOVER_SETTLE_MS} ms → click 一次）`,
            );

            // ⑥-a frame kick：先等一拍再探"是否已经换屏"；还在 INFO 就移出 → 移回，推 Present 帧。
            await t.delay(KICK_SETTLE_MS);
            const probe = await waitFirst(
                t,
                [
                    { where: { script: "ALCHEMY.BIN" }, tag: "to" },
                    { where: { script: "INFO.BIN", lo: INFO_READ_INPUT_LO, hi: INFO_READ_INPUT_HI }, tag: "from" },
                ],
                KICK_PROBE_TIMEOUT_MS,
                "driver",
            );
            if (probe.tag === "from") {
                probe.tick.input.move(KICK_AWAY.x, KICK_AWAY.y);
                await t.delay(KICK_SETTLE_MS);
                tick = await awaitPosition(
                    t,
                    "INFO.BIN",
                    INFO_READ_INPUT_LO,
                    INFO_READ_INPUT_HI,
                    "driver:info-back-kick",
                    GATE_TIMEOUT_MS,
                    "driver",
                );
                tick.input.move(INFO_BACK.x, INFO_BACK.y);
                await t.delay(KICK_SETTLE_MS);
                log.info("driver: frame kick 完成（移出 → 移回；Present 帧 +2 ⇒ 抬起已放行）");
            } else {
                log.info("driver: 松开已自己落地（已换到 ALCHEMY）⇒ 跳过 frame kick");
            }

            // ⑦ **输入恢复的判据**：等回到 `0xD24`，再等 1 s，然后把鼠标移回首配方并 wiggle。
            //    hover 只有"位置变化"才重算，而重算只在 ALCHEMY 的 mouse callback 里发生 ⇒
            //    这里读到非 0 物品 id 就说明 `call 0x146C` 的**重登记生效**（否则 id 永远是 0）。
            await resumeGate;
            await t.delay(ENTRY_SETTLE_MS);
            let restoredId = 0;
            for (let round = 0; round < HOVER_ROUNDS; round += 1) {
                tick = await awaitWhere(
                    t,
                    { script: "ALCHEMY.BIN" },
                    `driver:info-restored:${round}`,
                    GATE_TIMEOUT_MS,
                    "driver",
                );
                tick.input.move(ALCHEMY_FIRST_RECIPE.x, ALCHEMY_FIRST_RECIPE.y + (round % 2));
                await t.delay(HOVER_STEP_MS);
                restoredId = readAlchemyItemId(t);
                if (restoredId !== 0) break;
            }
            if (restoredId === 0) {
                log.warn(
                    `driver: INFO 返回后 hover (${ALCHEMY_FIRST_RECIPE.x},${ALCHEMY_FIRST_RECIPE.y}) ` +
                        `${HOVER_ROUNDS} 轮仍读不到物品 id ⇒ 输入回调没恢复 ⇒ exit(5)`,
                );
                t.exit(5, "driver: info input not restored");
                return;
            }
            // 再等 helper 的 200 ms 解析 / 下一拍 `at` ⇒ 外部判据里应出现第二条 `show/lock`。
            await t.delay(PANEL_SETTLE_MS);
            log.info(
                `driver: ALCHEMY hover 已恢复（item=${hex(restoredId)}）⇒ 输入回调重登记生效`,
            );
            t.exit(0, "driver: INFO roundtrip + input restored");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
