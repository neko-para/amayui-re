// scripts/plugins/routes/scenario-save17-alchemy-scriptlet.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：`载入存档 17 → REIGN 固定 UI 按钮 7（STUDIO）→ ALCHEMY → 在主轮询体的 jmp 上跑一次 scriptlet
//   （movGlobal + callScript INFOIT）→ INFOIT → 点 INFOIT 的戻る → 回到 ALCHEMY`。
//   ★ 本 POC **只验证帧返回**：scriptlet 把 ALCHEMY 主轮询体尾的 `jmp label_00000d24` 临时改成
//     `movGlobal 0x708001=3` + `callScript INFOIT` + 末尾 `jmp` 回原目标；INFOIT 退出后必须回到
//     **ALCHEMY**（而不是别处）。⛔ 不保证"输入恢复"（见 docs/03-emulator/scripts/ALCHEMY.md
//     §scriptlet POC）。
//
// 形状照 `routes/scenario-save17-alchemy.ts`：一条 `ctx.task` 的顺序 `await`；
//   读档段复用 `lib/save.ts`（`bootToTitle` → `loadSave`），点工坊复用 `lib/scene/ALCHEMY.ts` 的
//   `ALCHEMY_WORKSHOP_POINT` 与 `lib/engine/positions/REIGN.ts` 的 `REIGN_READ_INPUT_*`。
//
// ★ **入口为什么是主轮询体的 `jmp label_00000d24`（`pos 0xD50`，不是入口初始化段的 `0x0F0`）**：
//   `0x0F0` 是 `jcc (global-int 16dc) …` 的**条件支**；`16dc == 0` 时走 `0x0FC`、**跳过 `0x0F0`**。
//   save17 实测 `16dc = 0`（诊断 run：`first pos=0x3C global16dc=0x0`，随后 `0x48 → 0xFC → 0x110`，
//   整段没有 `0x0F0`）⇒ `0x0F0` 在这个存档下**从不执行**，`ctx.at` 会静默空等。
//   ⇒ 入口改成 `0xD50`：它每轮轮询都执行（`get-input-type` / `sleep 1` 之后），进屏后任何一拍注册都能命中；
//   尾部 `jmp` 回 `0xD24` ⇒ INFOIT 退出后 ALCHEMY 继续轮询。
//   ★ 带 `pos` 的 `ctx.at` 命中的是**指令点**；scriptlet 期间 `pos` 会暂时无效（宿主 patch 了这条
//     jmp）⇒ 不要在同一条 jmp 上再装第二个消费者。0xD50 每轮都命中，所以 handler 用
//     `scriptletSubmitted` 保证**只提交一次**（之后的命中只 `next()`）。
//
// ★ scriptlet 的宿主语义（另一 agent 实现，本文件只按固定 API 调用）：
//   · `tick.scriptlet(ops)` **只允许在 `ctx.at` 的 Tick 上**、当前命中指令必须是 `jmp`（0x8C）；
//   · `ops` = `[{op:"movGlobal", id, value}, {op:"callScript", id}]`（≤16 条）；宿主写 scratch
//     （0x39000000）并 patch 当前 jmp，末尾自动 `jmp` 回原目标；
//   · 返回 `{accepted, applied, code?}`；`applied=false` ⇒ 本驱动 `exit(5)`（响亮收口）。
//   ⚠ `INFOIT_SCRIPT_ID` 是 **unified file id**（`lib/script-ids.ts`；本安装 SYS4INI 文件表下标），
//     ⛔ 不是 guest global；`INFO_INFOIT_ROW_GLOBAL_ID` 才是 global（`lib/engine/globals/info.ts`）。
//
// 用法（cwd = apps/emulator-lift；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> --present headless `
//     --skip-logo --audio off --time-limit 180 --plugin scenario-save17-alchemy-scriptlet
//
// 判据（headless）：exit 0；stderr 依次出现
//   ① `driver: scriptlet accepted=true applied=true`（首次命中 jmp 时提交，只提交一次）；
//   ② `driver: INFOIT.BIN reached`；③ `driver: 回到 ALCHEMY（resume pos=0xD24）`；
//   ④ `stop : plugin-exit` + exit 0；⛔ 无 `gate timeout`。
//   ★ ③ 先看 INFOIT 退出后的**第一条** ALCHEMY 指令 pos（必须 == `0xD24`），再过 resume 窗口
//     `[0xD24, 0xD28)`（`ALCHEMY_SCRIPTLET_RESUME_POS`）。⛔ 只等窗口不够：尾条 resume raw 坏了会
//     从 `0x3C` 重跑、之后**仍会再走到 `0xD24`** ⇒ 窗口门会被"重跑后的主轮询体"骗过（M1 假绿）。
//   `applied=false` ⇒ 日志 + `exit(5)`（失败文案点名 `driver: scriptlet not applied`）；
//   INFOIT 到了但 resume 门不到 ⇒ `awaitPosition` 超时 `exit(5)`（`driver: scriptlet-resume`）。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition, awaitWhere } from "../lib/chains/gates.ts";
import { INFO_INFOIT_ROW_GLOBAL_ID } from "../lib/engine/globals/info.ts";
import { loadSave } from "../lib/chains/save.ts";
import { INFOIT_SCRIPT_ID } from "../lib/engine/script-ids.ts";
import { ALCHEMY_SCRIPTLET_JMP_POS, ALCHEMY_SCRIPTLET_RESUME_POS } from "../lib/engine/positions/ALCHEMY.ts";
import { INFOIT_READ_INPUT_HI, INFOIT_READ_INPUT_LO } from "../lib/engine/positions/INFOIT.ts";
import { REIGN_READ_INPUT_HI, REIGN_READ_INPUT_LO } from "../lib/engine/positions/REIGN.ts";
import { ALCHEMY_WORKSHOP_POINT } from "../lib/engine/scene/ALCHEMY.ts";
import { INFOIT_BACK } from "../lib/engine/scene/INFO.ts";

// 槽 17 = 存档 `SAVE17.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 7）。
const SLOT: number = 17;

// 载入**落点**（工具不猜）：SAVE17 落在 REIGN。
const EXPECT: string[] = ["REIGN.BIN"];

// 门超时（载入 / 进屏实测 ~10 s 级；与 `scenario-save17-alchemy.ts` 同档）。
const GATE_TIMEOUT_MS = 60000;

// move 与 click 之间的墙钟：位置变化 → 下一次鼠标回调里重算 hover 下标（与既有驱动同档）。
const HOVER_SETTLE_MS = 200;

// scriptlet 写入 INFOIT 的行号：`3` = INFO 的第 4 行（道具）⇒ `INFOIT.BIN` 起子帧（见
// `docs/03-emulator/scripts/INFO.md`；`INFO_BACK` 的同一条链）。⛔ 这里写十进制，不改 global id。
const INFOIT_ROW: number = 3;

const plugin = {
    name: "scenario-save17-alchemy-scriptlet",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            // ① 启动到 TITLE → 读档 17（落点 REIGN）。
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(`driver: REIGN.BIN reached (slot ${SLOT}) ⇒ 点固定 UI 底排按钮 7（STUDIO）`);

            // ② REIGN：在**读输入段**提交 move，下一拍提交 click（与既有 ALCHEMY 路由同一序列）。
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

            // ③ 进 ALCHEMY（门命中首条指令 0x03C）。入口 jmp 在**主轮询体**（0xD50，每轮都走），
            //    所以这里注册 `ctx.at` 不会晚；注册后等第一轮轮询到 0xD50 即可（见文件头）。
            tick = await awaitWhere(t, { script: "ALCHEMY.BIN" }, "driver:alchemy", GATE_TIMEOUT_MS, "driver");
            log.info(
                `driver: ALCHEMY.BIN reached (pos=0x${tick.now.pos.toString(16)}) ⇒ 在主轮询体 jmp ` +
                    `pos=0x${ALCHEMY_SCRIPTLET_JMP_POS.toString(16)} 上注册 scriptlet（只提交一次）`,
            );

            // ④ 主轮询体 jmp 上的 scriptlet：首次命中时提交 `movGlobal 0x708001=3` + `callScript INFOIT`。
            //    ★ handler 同步执行；`next()` 继续链（本 Run 只有这一条订阅）。之后每一轮轮询都会再命中
            //    0xD50，`scriptletSubmitted` 让后续命中只 `next()`（不重复注入）。
            let scriptletSubmitted = false;
            ctx.at({ script: "ALCHEMY.BIN", pos: ALCHEMY_SCRIPTLET_JMP_POS }, (atTick, next) => {
                if (!scriptletSubmitted) {
                    scriptletSubmitted = true;
                    const result = atTick.scriptlet([
                        { op: "movGlobal", id: INFO_INFOIT_ROW_GLOBAL_ID, value: INFOIT_ROW },
                        { op: "callScript", id: INFOIT_SCRIPT_ID },
                    ]);
                    log.info(
                        `driver: scriptlet accepted=${result.accepted} applied=${result.applied} ` +
                            `code=${result.code ?? "none"}`,
                    );
                    if (!result.applied) {
                        log.warn(
                            `driver: scriptlet 未施加（accepted=${result.accepted} ` +
                                `code=${result.code ?? "none"}）⇒ exit(5)`,
                        );
                        t.exit(5, "driver: scriptlet not applied");
                    }
                }
                next();
            });

            // ⑤ 等 INFOIT 子帧起来（scriptlet 的 `callScript` 生效 ⇒ 当前脚本换成 INFOIT.BIN）。
            tick = await awaitWhere(t, { script: "INFOIT.BIN" }, "driver:infoit", GATE_TIMEOUT_MS, "driver");
            log.info(`driver: INFOIT.BIN reached (pos=0x${tick.now.pos.toString(16)})`);

            // ⑥ INFOIT 的戻る：在**读输入窗口**上 move → 等 200 ms → 同一窗口上 click 一次。
            //    ⛔ 不用 down / up（`intent_executor` 不施加）；命中点 = `lib/scene/INFO.ts` 的 `INFOIT_BACK`。
            tick = await awaitPosition(
                t,
                "INFOIT.BIN",
                INFOIT_READ_INPUT_LO,
                INFOIT_READ_INPUT_HI,
                "driver:infoit-move",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.move(INFOIT_BACK.x, INFOIT_BACK.y);
            await t.delay(HOVER_SETTLE_MS);
            tick = await awaitPosition(
                t,
                "INFOIT.BIN",
                INFOIT_READ_INPUT_LO,
                INFOIT_READ_INPUT_HI,
                "driver:infoit-back",
                GATE_TIMEOUT_MS,
                "driver",
            );
            // ★ **先装"INFOIT 退出后的第一条 ALCHEMY 指令"探针**（注册是同步的；`input.click` 只是入队
            //   ⇒ 探针一定先于 guest 处理点击）。它不是最终门，只用来**拒绝"从 0x3C 重跑"**：
            //   尾条 resume raw 坏了以后，脚本会从 0x3C 重跑、**之后仍会再走到 0xD24** ⇒ 只等
            //   `[0xD24,0xD28)` 的窗口门会被"重跑后的主轮询体"骗过（复审 M1 的假绿）。先看**第一条**
            //   指令的 pos，才能把"原帧 resume"与"从头重跑"分开。
            const firstReturn = awaitWhere(
                t,
                { script: "ALCHEMY.BIN" },
                "driver:scriptlet-first-return",
                GATE_TIMEOUT_MS,
                "driver",
            );
            tick.input.click(INFOIT_BACK.x, INFOIT_BACK.y);
            log.info(
                `driver: click INFOIT 戻る @ (${INFOIT_BACK.x},${INFOIT_BACK.y})` +
                    `（move → 等 ${HOVER_SETTLE_MS} ms → click 一次）`,
            );

            // ⑦-a **原帧判别**：INFOIT 退出后的**第一条** ALCHEMY 指令必须是 `0xD24`
            //    （scriptlet 尾条 `jmp` 的原目标）。是 `0x3C` ⇒ 脚本从头重跑 ⇒ 响亮失败。
            const returned = await firstReturn;
            if (returned.now.pos !== ALCHEMY_SCRIPTLET_RESUME_POS) {
                log.warn(
                    `driver: INFOIT 退出后第一条 ALCHEMY 指令 pos=0x${returned.now.pos.toString(16)} ` +
                        `≠ resume pos=0x${ALCHEMY_SCRIPTLET_RESUME_POS.toString(16)}` +
                        "（尾条 resume raw 坏了 ⇒ 从脚本头重跑）⇒ exit(5)",
                );
                t.exit(5, "driver: scriptlet did not resume");
                return;
            }

            // ⑦-b **最终门 = resume 窗口**：INFOIT 的 `exit` 必须落回 scriptlet 尾条 `jmp` 的原目标
            //    `label_00000d24`（`pos 0xD24`）。⛔ 不能只用 `{script:"ALCHEMY.BIN"}`：尾条 resume raw
            //    坏了会从 `0x3C` 重跑、脚本名照样是 ALCHEMY ⇒ 那是**假绿**（本次复审 M1 变异就是这样）。
            //    窗口 = `[0xD24, 0xD28)`（该处只有一条 `get-input-type`）；超时由 `awaitPosition` 的
            //    `failOnTimeout` 负责 `exit(5)`（文案点名 `driver: scriptlet-resume`）。
            tick = await awaitPosition(
                t,
                "ALCHEMY.BIN",
                ALCHEMY_SCRIPTLET_RESUME_POS,
                ALCHEMY_SCRIPTLET_RESUME_POS + 4,
                "driver:scriptlet-resume",
                GATE_TIMEOUT_MS,
                "driver",
            );
            log.info(
                `driver: 回到 ALCHEMY（resume pos=0x${ALCHEMY_SCRIPTLET_RESUME_POS.toString(16).toUpperCase()}）`,
            );

            t.exit(0, "driver: scriptlet roundtrip");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
