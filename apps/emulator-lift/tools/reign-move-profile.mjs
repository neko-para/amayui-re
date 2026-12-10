#!/usr/bin/env node
// apps/emulator-lift/tools/reign-move-profile.mjs —— 控制层驱动「SAVE17 → REIGN → 配置&移动 → 选建筑 → 移動 → 放置」
//
// ★ 为什么是**控制层**而不是 `routes/scenario-*.ts` 插件：
//   点「移動」之后，guest 的引擎主循环（`sub_412290` 形状）会忙等约 95 万回合：每回合 1 次
//   `timeGetTime` + ~0.33 次 `PeekMessageA` + 1 条脚本指令；这一帧只在末尾 Present 一次。
//   插件路由能载入、进入配置&移动、并等到 `PLANTMENU.BIN`；但把 ④⑤ 一次排队后实测没有产生
//   1.3 s 帧（run4/5/7；两条 click 被吞，注入时序 / 菜单命中未取证）。控制层逐步 pause/click
//   4/4 复现 ⇒ 用它当驱动面。
//   ⚠ 这**不是**宿主 native 阻塞，也不是"guest 在轮询 AsyncKeyState"：AsyncKeyState 只在输入
//   采样器（`poll-input 0x101` → `sub_419CC0` → `sub_478090`）里出现，本帧的 shim 余量只有
//   ~2,260 次，不是 95 万次的主循环（详见 `docs/03-emulator/perf-reign-move.md` §2.1）。
//   ⛔ 不要把它改写成插件路由来"统一"。
//
// 用法（两步；cwd = 仓根）：
//   1) 另起一个**带控制层 + profile** 的实例（appdata 里要有 SAVE17，且槽位可载入）：
//        apps/emulator-lift/out/emulator-lift-aot.exe \
//          --exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
//          --game-dir links/install --appdata <私有 appdata> \
//          --present window --present-hidden --skip-logo --audio off --time-limit 120 \
//          --control-root .tmp/reign-move/ctl --control-idle-timeout 1800 --control-orphan-timeout 1800 \
//          --log-level warn --profile --profile-slow-frames 1000
//   2) node apps/emulator-lift/tools/reign-move-profile.mjs --control-root .tmp/reign-move/ctl
//
// 读数：stdout 的 timeline（每一步的帧号 / 脚本 / pos）+ 实例日志里的 `frame-ms:` 与
//   `slow-frame:` 表。两个卡顿是**各一帧**（2026-11-29 实测：≈1.32 s / 281 M insns、
//   ≈1.33 s / 311 M insns）。口径与归因见 `docs/03-emulator/perf-reign-move.md`。
//
// ★ 坐标真源：1200,600 = `apps/emulator-lift/scripts/plugins/lib/engine/scene/REIGN.ts` 的
//   `configMove`（本文件**读它**，⛔ 不复写一份）；其余是本次场景的实测点，动态菜单位置
//   （160,210）**刻意不登记**到 `lib/engine/scene/`（用户口径 2026-11-29）。
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

const EMU_CTL = fileURLToPath(new URL("../../../tools/emu-ctl.mjs", import.meta.url));
const SCENE_TS = fileURLToPath(new URL("../scripts/plugins/lib/engine/scene/REIGN.ts", import.meta.url));

function parseArgs(argv) {
    const out = { controlRoot: null, slot: 17, quit: true };
    for (let i = 0; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === "--control-root") out.controlRoot = argv[++i];
        else if (a === "--slot") out.slot = Number(argv[++i]);
        else if (a === "--no-quit") out.quit = false;
        else if (a === "--help" || a === "-h") {
            console.log("用法: node apps/emulator-lift/tools/reign-move-profile.mjs --control-root <dir> [--slot 17] [--no-quit]");
            process.exit(0);
        } else throw new Error(`未知参数: ${a}`);
    }
    if (!out.controlRoot) throw new Error("缺 --control-root（必须与实例的 --control-root 同一个）");
    if (!Number.isInteger(out.slot) || out.slot < 0 || out.slot > 99) throw new Error("--slot 只支持 0..99");
    return out;
}

const args = parseArgs(process.argv.slice(2));
const ROOT = args.controlRoot;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function ctl(op, ...rest) {
    const argv = [EMU_CTL, "--control-root", ROOT, op, ...rest, "--json"];
    const out = execFileSync(process.execPath, argv, { encoding: "utf8", maxBuffer: 16 * 1024 * 1024 });
    return JSON.parse(out);
}
function must(r, what) {
    if (!r || r.ok !== true) throw new Error(`${what} failed: ${JSON.stringify(r)}`);
    return r;
}

// ---- 等端点 ----------------------------------------------------------------------
let session = null;
for (let i = 0; i < 120; i += 1) {
    try {
        const l = ctl("list");
        if (l.alive === 1 && Array.isArray(l.entries) && l.entries.length === 1) {
            session = l.entries[0].session;
            break;
        }
        if (l.alive > 1) throw new Error(`控制根有 ${l.alive} 个实例；先清到 1 个再跑（不要猜）`);
    } catch {
        /* 还没起来 */
    }
    await sleep(1000);
}
if (!session) throw new Error(`等不到控制端点: ${ROOT}`);
console.log(`session=${session}`);

const c = (op, ...rest) => ctl(op, "--session", session, ...rest);
const pause = () => must(c("pause"), "pause");
const click = (x, y) => must(c("click", String(x), String(y)), `click ${x},${y}`);
const wait = (ms) => must(c("wait", String(ms)), `wait ${ms}`);
const sample = () => must(c("sample"), "sample").data.sample;
const page = () => parseInt(must(c("global-get", "--kind", "int", "--index", "0x138e"), "page").data.global.value, 16);
const script = () => sample().script.script;

// ---- 读坐标真源（REIGN.ts 的 configMove）------------------------------------------
const sceneText = readFileSync(SCENE_TS, "utf8");
const m = sceneText.match(/configMove:\s*\{\s*x:\s*(\d+)\s*,\s*y:\s*(\d+)\s*\}/);
if (!m) throw new Error(`读不到 REIGN.ts 的 configMove: ${SCENE_TS}`);
const MODE = { x: Number(m[1]), y: Number(m[2]) };

// 场景实测点（⛔ 160,210 是动态菜单项，刻意不进 lib/scene）。
const BUILDING = { x: 190, y: 320 };
const MOVE = { x: 160, y: 210 };
const PLACE = { x: 240, y: 360 };
const ROW_Y = [91, 150, 209, 269, 328, 388, 447, 507, 567, 626];

const timeline = { slot: args.slot, session, mode: MODE, steps: [] };
function mark(label) {
    const s = sample();
    const row = { label, frame: s.screen.frame, script: s.script.script, pos: s.script.pos_hex };
    timeline.steps.push(row);
    console.log(JSON.stringify(row));
    return row;
}

// ---- 载入 ------------------------------------------------------------------------
// ★ 不能太早点 Load：frame 0 左右的点击会被吞（实测会直接进 GAMESTART）。
await sleep(12000);
pause();
for (let i = 0; i < 40 && script() !== "TITLE.BIN"; i += 1) wait(500);
mark("title");
let save = false;
for (let attempt = 0; attempt < 6 && !save; attempt += 1) {
    click(1070, 480);
    wait(2500);
    const s = script();
    if (s === "SAVE.BIN") save = true;
    else if (s !== "TITLE.BIN") break;
}
if (!save) throw new Error(`LoadData not reached (script=${script()})`);
mark("save-screen");

const targetPage = Math.floor(args.slot / 10);
for (let i = 0; i < 40 && page() !== targetPage; i += 1) {
    click(page() > targetPage ? 45 : 1235, 357);
    wait(600);
}
if (page() !== targetPage) throw new Error(`page not reached: ${targetPage}`);
click(300, ROW_Y[args.slot % 10]);
wait(1500);
mark("row-selected");
click(640, 323); // 确认「是」
wait(7000);
for (let i = 0; i < 40 && script() !== "REIGN.BIN"; i += 1) wait(1000);
if (script() !== "REIGN.BIN") throw new Error(`REIGN not reached (script=${script()})`);
mark("reign");

// ---- 用户序列 --------------------------------------------------------------------
click(MODE.x, MODE.y);
wait(2500);
mark("config-move-clicked");
click(BUILDING.x, BUILDING.y);
wait(2500);
mark("building-clicked");
click(MOVE.x, MOVE.y);
wait(3500);
mark("move-clicked");
click(PLACE.x, PLACE.y);
wait(3500);
mark("place-clicked");

timeline.done = true;
console.log("TIMELINE " + JSON.stringify(timeline));
if (args.quit) must(c("quit"), "quit");
