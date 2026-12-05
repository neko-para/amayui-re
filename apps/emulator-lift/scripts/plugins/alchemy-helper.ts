// scripts/plugins/alchemy-helper.ts —— **ALCHEMY 常驻 HUD**（发行插件；`--plugin alchemy-helper`）
//
// 干什么：hover 到 ALCHEMY 的配方时，在右侧 `ALCHEMY_DEBUG_LAYER` 画一层调试面板 ——
//   标题 / 成品行（id · row · type）/ `素材名 | 必要 | 所持` 三列表格 / `rawId · name` / `expect` 行。
//   `所持 < 必要` 的数字用 `#FF3030`（与引擎自己的材料面板同一口径：`ALCHEMY.BIN.txt:2949-2950`）。
//
// ★ **面板与游戏自己的 hover 是两层东西**（这是本插件存在的理由）：
//   真机右上角的材料面板**只在 hover 时**显示，且鼠标**不能移过去操作**（移过去就离开列表行、
//   面板跟着消失）。⇒ 插件面板必须**独立于游戏 hover**：hover 一次就锁定、鼠标可以移开去看 / 去点，
//   后续才可能做成可交互的 HUD（切换页签 / 点击等），而不是"鼠标一移就没"。
//
// 触发 / 锁定语义（2026-12-05 用户口径）：
//   · **hover 到配方才出现**：`ctx.at({script:"ALCHEMY.BIN"})` 每次命中只读 1–2 个 global
//     （物品 id → 为 0 再施設 id），把 `pendingId/pendingKind` 记下来；真正的解析
//     （`resolveAlchemyHover`：线性扫 999 行配方表 + 读材料）放在 `ctx.task` 的 200 ms 轮询里
//     ⇒ ⛔ handler 里不扫表（那是每指令一次的同步回调）。
//   · **锁定**：面板一旦显示，hover 离开配方（`0x546e03` 回 0）**不清** —— 只有下面两条会清 / 换。
//   · **hover 到别的物品自动刷新**：`pendingKind:pendingId` 变化 ⇒ 重新解析并换面板（同一 id 不重复扫）。
//   · **离开 ALCHEMY 才消失**：连续 `IDLE_LIMIT`（3）× `POLL_MS`（200 ms）没有 ALCHEMY 的任何 `at`
//     命中 ⇒ 判定离开本屏 ⇒ 清面板。⚠ 判据是"脚本还在执行"，不是"id 回 0"（id 回 0 是离开列表行）。
//   · **常驻**：⛔ 不调 `finish` / `quit` / `exit`；进程按 `--time-limit` / 关窗结束。
//
// ★ **模式门（2026-12-06 加）**：只在本屏的**製作**模式（`local 11ad3 === 0`）显示。
//   · `11ad3` 是当前模式（唯一写点 `ALCHEMY.BIN.txt:642`；`0 = 製作`、`1 = 分解`、`2 = 強化`）；
//     `3f7/3f5/3f6` 是鼠标 hover 下标，**每次移动都变** ⇒ ⛔ 不能当模式判据。
//   · 每次 `{script:"ALCHEMY.BIN"}` 命中先读它：非製作 ⇒ **当拍**清 `panel` / 锁定 / pending /
//     `craftMode` 并打一行 `mode=0x… ≠ 製作 ⇒ hide`，**不再解析 hover、不再画 HUD**。
//   · 切回製作**不恢复旧面板**：列表 / 页码已被 `0x26CC` 重建、旧 row / 材料不再对应 ⇒
//     重新 hover 一行才显示（`lastKey` 已清 ⇒ 同一 id 也会重新解析）。
//   · `render` 只在 `craftMode && panel` 时画；模式切换当拍就生效，不等 3×200 ms 的离开判据。
//
// ★ **INFO 按钮（2026-12-05 加）**：面板显示时在它下方画 `情报` 按钮（`ALCHEMY_HELPER_INFO_BUTTON`），
//   在 ALCHEMY **输入回调的读点之后**读三格 guest local（`lib/guest-input.ts`：光标 x/y + 按钮位图），
//   左键 `0 → 1` 且点落在按钮矩形内 ⇒ 记 `pendingInfo`；下一次走到主轮询体尾的 `jmp`（0xD50）时
//   用 `tick.scriptlet([callScript INFO, callGuest 0x283C])` **在 ALCHEMY 内部**换出 INFO 子帧
//   （不退出 ALCHEMY）。INFO 的 `exit` 回到 scriptlet 的下一条 op，即 `callGuest`：
//     · `0x283C` = FELLOW 清理块里 `sub (local-int 3f7) 0 1` 的**下一条** `call label_0000146c`
//       （重登记 joy / mouse callback）→ 7 个 draw → `jmp label_00006058`（`0x6058` = `ret`）；
//     · ⛔ **跳过** `sub 3f7 1`：它把当前 tab 减一，是 FELLOW 支的专用语义（本按钮从任意 tab 都能点）；
//     · 块尾的 `ret` 弹回 `callGuest` 压入的返回位置 = payload +12（宿主自动加的尾条 `jmp`），
//       再由尾条 `jmp` 回 ALCHEMY 主轮询体入口 `0xD24` ⇒ **输入回调已恢复**，hover / 点击继续更新。
//   ⚠ 锚必须是 `read-mouse-button` **之后**的第一条（`ALCHEMY_INPUT_READ_POS = 0xE14`）：
//     `lift_instr_hook` 在**指令执行前**触发，锚在读指令本身上读到的是上一拍的值。
//   ⚠ 本步**只做重登记**：清理块里那 7 个 draw 按当前状态重绘（不做 FELLOW 的换 tab）。
//   ⚠ INFO 是**自包含**的（直接 `call-script INFO`，⛔ 不需要预置 global；`docs/.../INFO.md`）。
//
// 为什么用 `at({script})` 而不是位置 / 值门：ALCHEMY 的「显示 / 隐藏」没有专属位置块
//   （`docs/03-emulator/scripts/ALCHEMY.md` §位置区间：只能按值判），而"是否还在本屏"最直接的
//   可观察量就是"本脚本的指令还在不在执行" ⇒ 一条脚本级订阅同时给出 hover 变化与离开本屏。
//
// ⛔ 不做的事：不读档（不 import `lib/save.ts` / `lib/boot-to-title.ts`）、不点鼠标、不写盘、
//   不读配置域（面板位置 / 尺寸的唯一真源 = `lib/scene/ALCHEMY.ts`）。
//   guest 写只有一条：INFO 按钮触发的 `tick.scriptlet`（`callScript INFO` + `callGuest 0x283C`，见上）。
//   "到 ALCHEMY + hover 首配方 + 点 INFO 按钮"的自动化复现归
//   `routes/scenario-save17-alchemy-helper-info.ts`（测试驱动）。
//
// 用法（cwd = apps/emulator-lift；玩家自己读档进 ALCHEMY，插件不驱动输入）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> `
//     --present window --skip-logo --audio off --plugin alchemy-helper
//   与复现驱动叠加：`--plugin alchemy-helper --plugin scenario-save17-alchemy`。
//
// 沙箱口径：⛔ 不用 `RegExp` / `JSON`（宿主 `JS_NewContextRaw` 没装它们）；日志走全局 `log`。

import type { PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

import type { AlchemyHoverInfo } from "./lib/alchemy.ts";

import { resolveAlchemyHover } from "./lib/alchemy.ts";
import { hex, readAlchemyFacilityId, readAlchemyItemId } from "./lib/guest-globals.ts";
import {
    ALCHEMY_MODE_CRAFT,
    ALCHEMY_MODE_LOCAL_ID,
    ALCHEMY_MOUSE_BUTTON_LOCAL_ID,
    ALCHEMY_MOUSE_X_LOCAL_ID,
    ALCHEMY_MOUSE_Y_LOCAL_ID,
    GUEST_MOUSE_LEFT_BIT,
} from "./lib/guest-input.ts";
import { ALCHEMY_INPUT_READ_POS, ALCHEMY_REGISTER_POS, ALCHEMY_SCRIPTLET_JMP_POS } from "./lib/script-positions.ts";
import { INFO_SCRIPT_ID } from "./lib/script-ids.ts";
import { ALCHEMY_DEBUG_LAYER, ALCHEMY_HELPER_INFO_BUTTON } from "./lib/scene/ALCHEMY.ts";

// ---- 订阅 / 轮询（数字是**本插件的时间口径**，不是脚本读数）-------------------------------
/** 本屏的 marker 文件名（宿主精确相等；带 `.BIN`）。 */
const ALCHEMY_SCRIPT = "ALCHEMY.BIN";
/** 轮询周期（解析 / 清屏的判据粒度）。 */
const POLL_MS = 200;
/** 连续多少个周期没有 ALCHEMY 的 `at` 命中 ⇒ 判定离开本屏。 */
const IDLE_LIMIT = 3;

// ---- 调试 layer 几何（1280×720 参考系；坐标真源 = scene/ALCHEMY.ts）----------------------
const LAYER = ALCHEMY_DEBUG_LAYER;
const LAYER_PAD = 10;
const LAYER_LINE = 18;
const TITLE_SIZE = 14;
const BODY_SIZE = 13;
const LAYER_BG = "#000000CC";
const LAYER_FG = "#F0F0F0";
/** 「所持 < 必要」时的红（引擎同款：`ALCHEMY.BIN.txt:2949-2950` 的 `i076`/`i077` = `ff3030`）。 */
const HELD_RED = "#FF3030";

// ---- INFO 按钮（画在面板下方；矩形真源 = scene/ALCHEMY.ts）---------------------------------
const INFO_BTN_BG = "#101820E6";
/** 「已按下、等下一次 `jmp` 提交」的高亮（很短，仅作可观察的反馈）。 */
const INFO_BTN_BG_ARMED = "#FFD040";
const INFO_BTN_FG = "#F0F0F0";
const INFO_BTN_FG_ARMED = "#101010";
const INFO_BTN_PAD_X = 10;
const INFO_BTN_PAD_Y = 7;

// ---- 表格列（按右侧材料面板的格式：名 / 必要 / 所持；380 宽内）----------------------------
// 名左对齐（`+8`）、两个数字列**右对齐**（右边缘 `+250` / `+320`；`measure` 算宽度，不靠空格对齐）。
const COL_NAME_DX = 8;
const COL_NEED_DX = 250;
const COL_HELD_DX = 320;
/** 名字最多 6 个字符（380 宽放不下长名；⛔ 不溢出「必要」列）。 */
const NAME_MAX_CHARS = 6;

/**
 * 面板状态（task 填、render 每帧读）。`null` = 不画（还没 hover 到 / 已离开 ALCHEMY）。
 * ★ **模块级**：`start` 里清空；`render` 与 task 之间只靠它传。
 */
let panel: AlchemyHoverInfo | null = null;

/**
 * 本拍是否在 ALCHEMY 的**製作模式**（`local 11ad3 === 0`）。
 * ★ **模块级**：`{script:"ALCHEMY.BIN"}` handler 每次命中刷新；`render` 只它 + `panel` 都满足才画。
 *   ⇔ 切到分解 / 強化当拍就置 `false`（面板同时清空），`render` 下一帧立即不画。
 */
let craftMode = false;

/**
 * 「INFO 按钮已按下、等下一次 `jmp` 提交 scriptlet」。
 * ★ **模块级**：`at` handler（输入读点）置位、另一个 `at` handler（主轮询体尾 `jmp`）消费；
 *   `render` 用它把按钮画成"已按下"的高亮；`start` 清空。
 */
let pendingInfo = false;

/** 上一拍的左键位（**边沿检测**用；`0` = 未按、`1` = 按下）。★ 模块级，`start` 清空。 */
let lastInfoDown = 0;

/**
 * 点是否落在 INFO 按钮矩形内（半开区间 `[x, x+w) × [y, y+h)`；与 `cursor_map` 的 1280×720 同系）。
 * @param x 光标 x（guest 参考系）。
 * @param y 光标 y（guest 参考系）。
 */
function insideInfoButton(x: number, y: number): boolean {
    const b = ALCHEMY_HELPER_INFO_BUTTON;
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

/**
 * 把材料数组折成日志用的文本：`0x26f need=1 held=0, 0x220 need=1 held=5`。
 * ★ `need` = 必要数（脚本 `6c1c86`）、`held` = 当前持有（脚本 `8cebb[itemId]`）。
 * @param materials 材料槽（`AlchemyMaterialInfo` 的超集也接受）。
 */
function materialsText(
    materials: readonly { readonly itemId: number; readonly count: number; readonly held: number }[],
): string {
    return materials.map((m) => `${hex(m.itemId)} need=${m.count} held=${m.held}`).join(", ");
}

/**
 * 名字最多 `NAME_MAX_CHARS` 个字符（⛔ 不溢出「必要」列；380 宽放不下长名）。
 * 用 `Array.from` 按码点切，⛔ 不用 `slice` 切代理对。
 */
function clipName(name: string): string {
    const chars = Array.from(name);
    if (chars.length <= NAME_MAX_CHARS) return name;
    return chars.slice(0, NAME_MAX_CHARS).join("");
}

const plugin = {
    name: "alchemy-helper",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清掉上一次的面板 / 按钮状态（模块级；⛔ 不让旧结果留在窗口上）。
        panel = null;
        craftMode = false;
        pendingInfo = false;
        lastInfoDown = 0;
        // 订阅侧只看"id 槽有没有变"（handler 里只读 1–2 个 global，⛔ 不扫 999 行配方表）。
        let seen = 0;
        let pendingId = 0;
        let pendingKind = 0;
        let lastKey = "";
        // 待打印的展示行。★ 为什么不直接在 task 里打：宿主对 task continuation 的日志归属是通用
        // `[plugin plugin]`（`src/plugin/plugin_host.cpp` 的 `log()`：入口外没有单一归属），只有
        // 入口内（`at` 回调）才带插件名 ⇒ 展示行留到**下一条 ALCHEMY 指令**的 handler 里打
        // （handler 只多一个字符串判空，guest 读仍是 1–2 个）。⚠ `hide` 行只能在 task 里打
        // （那时已经**没有** ALCHEMY 指令了），它出现时前缀是 `[plugin plugin]`。
        let announce: string | null = null;
        // ★ **同步回调**：只读 local / global + 记 pending，⛔ 不能 await / 不能扫表。
        //   **模式门在最前**：`local 11ad3` 是当前模式（唯一写点 `ALCHEMY.BIN.txt:642`；
        //   0 = 製作、1 = 分解、2 = 強化）。非製作 ⇒ **同拍**把 HUD 状态清干净并**不再解析 hover**
        //   （分解 / 強化的列表 id 与製作不是同一套，旧面板的 row / 材料也不再对应）。
        //   ⚠ 不要用 `3f7/3f5/3f6` 判模式：它们是 hover 下标，每次鼠标移动都会被改写。
        ctx.at({ script: ALCHEMY_SCRIPT }, (tick, next) => {
            seen += 1;
            const mode = tick.local.int(ALCHEMY_MODE_LOCAL_ID) ?? -1;
            if (mode !== ALCHEMY_MODE_CRAFT) {
                if (panel !== null) {
                    log.info(`alchemy-helper: mode=${hex(mode)} ≠ 製作 ⇒ hide`);
                }
                panel = null;
                lastKey = "";
                pendingId = 0;
                pendingKind = 0;
                pendingInfo = false;
                announce = null;
                craftMode = false;
                next();
                return;
            }
            craftMode = true;
            const itemId = readAlchemyItemId(ctx);
            if (itemId !== 0) {
                pendingId = itemId;
                pendingKind = 1;
            } else {
                const facilityId = readAlchemyFacilityId(ctx);
                if (facilityId !== 0) {
                    pendingId = facilityId;
                    pendingKind = 2;
                }
            }
            if (announce !== null) {
                log.info(announce);
                announce = null;
            }
            next();
        });

        // ★ **INFO 按钮 · 输入读点**（同步回调；只读 3 格 local + 边沿检测，⛔ 不写 guest）。
        //   锚 = `read-mouse-button` 之后的第一条（`ALCHEMY_INPUT_READ_POS`）：`lift_instr_hook` 在
        //   **指令执行前**触发 ⇒ 锚在读指令本身上读到的是上一拍的值（见 `../lib/guest-input.ts`）。
        ctx.at({ script: ALCHEMY_SCRIPT, pos: ALCHEMY_INPUT_READ_POS }, (tick, next) => {
            const buttons = tick.local.int(ALCHEMY_MOUSE_BUTTON_LOCAL_ID) ?? 0;
            const down = buttons & GUEST_MOUSE_LEFT_BIT;
            // ★ 非製作模式：面板不画 ⇒ 按钮也不接受边沿（只维护边沿基线，⛔ 不置 pendingInfo）。
            const mode = tick.local.int(ALCHEMY_MODE_LOCAL_ID) ?? -1;
            if (mode !== ALCHEMY_MODE_CRAFT) {
                lastInfoDown = down;
                next();
                return;
            }
            const x = tick.local.int(ALCHEMY_MOUSE_X_LOCAL_ID) ?? 0;
            const y = tick.local.int(ALCHEMY_MOUSE_Y_LOCAL_ID) ?? 0;
            // 边沿：左键 `0 → 1`（按下）且点落在按钮矩形内 ⇒ 记待提交。
            if (down !== 0 && lastInfoDown === 0 && insideInfoButton(x, y)) {
                pendingInfo = true;
                log.info(`alchemy-helper: INFO button down @ (${x},${y})`);
            }
            lastInfoDown = down;
            next();
        });

        // ★ **INFO 按钮 · 提交**：主轮询体尾的 `jmp`（`0xD50`，每轮都执行）。这一拍才是 `0x8C jmp`
        //   ⇒ 只有这里能用 `tick.scriptlet`。提交 = `callScript INFO` + `callGuest 0x283C`：
        //   INFO 退出后**先**走 ALCHEMY 自己的 `call label_0000146c`（重登记 joy / mouse callback）
        //   + 7 个 draw，再由块尾 `jmp 0x6058`（`ret`）回到 payload +12 的尾条 jmp ⇒ 回 `0xD24`。
        //   ⛔ 不调 `sub 3f7 1`（FELLOW 专用：会把当前 tab 减一）。
        //   scriptlet 期的 `pos` 无效 ⇒ 宿主不会把 scratch 里的指令派发回来（`alchemy-helper` 不会
        //   在 INFO 帧里命中任何 `at`）。
        ctx.at({ script: ALCHEMY_SCRIPT, pos: ALCHEMY_SCRIPTLET_JMP_POS }, (tick, next) => {
            if (pendingInfo) {
                const result = tick.scriptlet([
                    { op: "callScript", id: INFO_SCRIPT_ID },
                    { op: "callGuest", pos: ALCHEMY_REGISTER_POS },
                ]);
                pendingInfo = false;
                log.info(
                    `alchemy-helper: INFO button ⇒ accepted=${result.accepted} ` +
                        `applied=${result.applied} code=${result.code ?? "none"}`,
                );
                if (!result.applied) {
                    log.warn(
                        `alchemy-helper: INFO scriptlet 未施加（accepted=${result.accepted} ` +
                            `code=${result.code ?? "none"}）⇒ 本拍不加载 INFO`,
                    );
                }
            }
            next();
        });

        // ★ 常驻任务：解析 hover / 判"离开本屏"。⛔ 不 settle、⛔ 不 finish —— 进程按
        //   `--time-limit` / 关窗结束（常驻插件口径见 `../README.md`）。
        ctx.task(async (t) => {
            let lastSeen = -1;
            let idle = 0;
            while (true) {
                await t.delay(POLL_MS);
                // ① 本周期没有任何 ALCHEMY 指令命中 ⇒ 可能已离开本屏（累计到 3 个周期才判）。
                if (seen === lastSeen) {
                    idle += 1;
                    if (idle >= IDLE_LIMIT && panel !== null) {
                        panel = null;
                        lastKey = "";
                        pendingId = 0;
                        pendingKind = 0;
                        announce = null;
                        log.info("alchemy-helper: left ALCHEMY ⇒ hide");
                    }
                    continue;
                }
                idle = 0;
                lastSeen = seen;
                // ② 没有 hover / 还是同一条配方 ⇒ 不重新解析（避免每 200 ms 扫一次表）。
                if (pendingId === 0) continue;
                const key = pendingKind + ":" + pendingId;
                if (key === lastKey) continue;
                // ③ 解析在当前 RunCtx 上（`t`）：读失败原样抛给宿主（⛔ 不吞）。
                const info = resolveAlchemyHover(t);
                if (info === undefined) continue;
                panel = info;
                lastKey = key;
                // ④ 展示行交给下一次 `at` 命中打印（见 `announce` 的注释：日志归属）。
                announce =
                    `alchemy-helper: show/lock ${info.kind} ${hex(info.id)} row=${info.row} ` +
                    `type=${info.recipeType} materials=${materialsText(info.materials)}`;
            }
        });
    },
    render(rctx: RenderCtx): void {
        // ★ **模式门**：只有製作模式且面板非空才画（分解 / 強化 当拍已把两者清掉）。
        if (!craftMode) return;
        const state = panel;
        if (state === null) return;
        // ★ 只在 ALCHEMY 上画：清屏判据有 3×200 ms 的窗口，⛔ 不让面板短暂盖到别的屏上。
        if (rctx.game.script !== ALCHEMY_SCRIPT) return;
        rctx.draw.rect(LAYER.x, LAYER.y, LAYER.w, LAYER.h, { fill: LAYER_BG });

        // ★ 表格格式 = **右侧材料面板的列**（素材名 / 必要 / 所持）。
        //   名左对齐 `+8`；两个数字列**右对齐**（`measure` 算宽度 ⇒ 不靠空格对）。
        const body = { font: "host", size: BODY_SIZE, fill: LAYER_FG } as const;
        /** 右对齐画一段文本（`rightX` = 右边缘；`fill` 选颜色）。 */
        const drawRight = (rightX: number, y: number, text: string, fill: string): void => {
            const style = { font: "host", size: BODY_SIZE, fill } as const;
            const width = rctx.draw.measure(text, style).width;
            rctx.draw.text(rightX - width, y, text, style);
        };

        let y = LAYER.y + LAYER_PAD;
        // ① 标题（本层是**独立于游戏 hover 的常驻面板**，所以不写"首配方坐标"）。
        rctx.draw.text(LAYER.x + LAYER_PAD, y, "ALCHEMY hover · 配方材料", {
            font: "host",
            size: TITLE_SIZE,
            fill: LAYER_FG,
        });
        y += LAYER_LINE;
        // ② 成品：id / 行 / 类型
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `item ${hex(state.id)} (${state.id})  row ${state.row}  type ${state.recipeType}`,
            body,
        );
        y += LAYER_LINE;
        // ③ 表头（与右侧面板同列）
        rctx.draw.text(LAYER.x + COL_NAME_DX, y, "素材名", body);
        drawRight(LAYER.x + COL_NEED_DX, y, "必要", LAYER_FG);
        drawRight(LAYER.x + COL_HELD_DX, y, "所持", LAYER_FG);
        y += LAYER_LINE;
        // ④ 材料行：名 / 必要 / 所持（名字截到 6 字，⛔ 不溢出列；所持不足 ⇒ 红，与引擎一致）
        let short = 0;
        for (const m of state.materials) {
            if (m.held < m.count) short += 1;
            rctx.draw.text(LAYER.x + COL_NAME_DX, y, clipName(m.name === "" ? "(none)" : m.name), body);
            drawRight(LAYER.x + COL_NEED_DX, y, String(m.count), LAYER_FG);
            drawRight(LAYER.x + COL_HELD_DX, y, String(m.held), m.held < m.count ? HELD_RED : LAYER_FG);
            y += LAYER_LINE;
        }
        // ⑤ 成品池读数（名字是池里的引擎文本；字形由宿主主 face 决定）
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `rawId ${hex(state.rawId)}  name ${state.name === "" ? "(none)" : state.name}`,
            body,
        );
        y += LAYER_LINE;
        // ⑥ 期望：只判"所持够不够必要"（= 表格三列的直接推论，⛔ 不替引擎回答"这行可不可做"）。
        //    ⚠ 面板用 `√` / `×`（U+221A / U+00D7）：宿主主 face 没有 `✔`（U+2714）⇒ 会画成豆腐块。
        rctx.draw.text(
            LAYER.x + LAYER_PAD,
            y,
            `expect held≥need ${short === 0 ? "√" : "×"}（不足 ${short} 槽）`,
            body,
        );

        // ⑦ **INFO 按钮**（1280×720；面板非空才画；矩形真源 = `ALCHEMY_HELPER_INFO_BUTTON`）。
        //    点击判据不在这里 —— 它由输入读点的 `at` 读 local + 边沿决定（见 `start`）。
        const btn = ALCHEMY_HELPER_INFO_BUTTON;
        const armed = pendingInfo;
        rctx.draw.rect(btn.x, btn.y, btn.w, btn.h, { fill: armed ? INFO_BTN_BG_ARMED : INFO_BTN_BG });
        rctx.draw.text(btn.x + INFO_BTN_PAD_X, btn.y + INFO_BTN_PAD_Y, "情报", {
            font: "host",
            size: BODY_SIZE,
            fill: armed ? INFO_BTN_FG_ARMED : INFO_BTN_FG,
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
