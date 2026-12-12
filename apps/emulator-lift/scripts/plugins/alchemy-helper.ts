// scripts/plugins/alchemy-helper.ts —— **ALCHEMY 常驻 HUD**（发行插件；`--plugin alchemy-helper`）
//
// 干什么：hover 到 ALCHEMY 的配方时，在右侧 `ALCHEMY_DEBUG_LAYER` 画一层 HUD ——
//   **每个材料一行**：`<材料名>` + 行尾一个 `[资料]` 按钮（用户口径 2026-12-06）。
//   ⛔ 不再画 need / held / rawId / expect / `item <id> row <n>`（HUD 只留"材料名 + 按钮"）。
//   点某个材料的 `[资料]` ⇒ 打开 **INFO**（背景 / 纹理 / 计数都由 INFO 装好）→ 自动点 INFO 第 4 行
//   （アイテム）⇒ **INFOIT** → 在 INFOIT 里把 tab / 滚动首行写成该材料所在的位置，再调它自己的
//   三个绘制函数重画 ⇒ 看到的是**完整背景 + 目标 tab + 目标行**；最后**点目标行**选中
//   （引擎写 `local 0xB3F6` ⇒ 右侧绿框 + 左侧该物品详情）。⛔ 不是"直接 callScript INFOIT"
//   那种黑底文字列表，理由见 `.tmp/infoit/render.md` §1.4 / §2）。
//
// ★ **面板与游戏自己的 hover 是两层东西**（这是本插件存在的理由）：
//   真机右上角的材料面板**只在 hover 时**显示，且鼠标**不能移过去操作**（移过去就离开列表行、
//   面板跟着消失）。⇒ 插件面板必须**独立于游戏 hover**：hover 一次就锁定、鼠标可以移开去看 / 去点。
//
// 触发 / 锁定语义（2026-12-05 用户口径；2026-12-10 采样点收窄）：
//   · **hover 到配方才出现**：`ctx.at({script:"ALCHEMY.BIN", pos: ALCHEMY_SCRIPTLET_JMP_POS})`
//     （主轮询体尾的 `jmp`，**每轮一次**）每次命中只读 1–2 个 global
//     （物品 id → 为 0 再施設 id），把 `pendingId/pendingKind` 记下来；真正的解析
//     （`resolveAlchemyHover`：线性扫 999 行配方表 + 读材料）放在 `ctx.task` 的 200 ms 轮询里
//     ⇒ ⛔ handler 里不扫表。
//     ★ 为什么不再是 `ctx.at({script:"ALCHEMY.BIN"})`（整本订阅）：那会在**每条** ALCHEMY 指令上
//       跑一次同步回调（在 FIELD 里未命中时还要每拍重新解析脚本名）—— SAVE23 点击尖峰的根因；
//       2026-12-10 起该形态在 API 上被拒绝（`AtWhereAt` 无 script-only，运行期 TypeError）。
//       "还在本屏" + "hover 变了"每轮看一次就够（主轮询体 `sleep 1`）。
//   · **锁定**：面板一旦显示，hover 离开配方（`0x546e03` 回 0）**不清** —— 只有下面两条会清 / 换。
//   · **hover 到别的物品自动刷新**：`pendingKind:pendingId` 变化 ⇒ 重新解析并换面板（同一 id 不重复扫）。
//   · **离开 ALCHEMY 才消失**：连续 `IDLE_LIMIT`（3）× `POLL_MS`（200 ms）没有本脚本的采样命中
//     （主轮询体尾 `jmp` + 输入读点）⇒ 判定离开本屏 ⇒ 清面板。⚠ 判据是"脚本还在执行"，不是"id 回 0"。
//   · **常驻**：⛔ 不调 `finish` / `quit` / `exit`；进程按 `--time-limit` / 关窗结束。
//
// ★ **模式门**：只在本屏的**製作**模式（`local 11ad3 === 0`）显示。
//   · `11ad3` 是当前模式（唯一写点 `ALCHEMY.BIN.txt:642`；`0 = 製作`、`1 = 分解`、`2 = 強化`）；
//     `3f7/3f5/3f6` 是鼠标 hover 下标，**每次移动都变** ⇒ ⛔ 不能当模式判据。
//   · 每轮主轮询体尾（`0xD50`）先读它：非製作 ⇒ **同拍**清 `panel` / 锁定 / pending /
//     `craftMode` 并打一行 `mode=0x… ≠ 製作 ⇒ hide`，**不再解析 hover、不再画 HUD**。
//   · 切回製作**不恢复旧面板**：列表 / 页码已被 `0x26CC` 重建、旧 row / 材料不再对应 ⇒
//     重新 hover 一行才显示（`lastKey` 已清 ⇒ 同一 id 也会重新解析）。
//   · `render` 只在 `craftMode && panel` 时画；模式切换当拍就生效，不等 3×200 ms 的离开判据。
//
// ★ **材料跳转状态机（2026-12-06）**：入口仍是四个同步 `at`（ALCHEMY 输入读点 / ALCHEMY 主轮询体尾
//   `jmp`（0xD50，兼状态采样）/ INFO 读输入 / INFOIT 主循环尾 jmp），**相位**（滚 tab、滚首行、点行、
//   验证）都在 INFOIT 那个 `at` 里按 `jumpPhase` 分拍推进。
//
//   phase 0 `IDLE`            —— 没有待跳材料。
//   phase 1 `INFO_MOVE`       —— ALCHEMY 的 `jmp`（0xD50）上发了 scriptlet：
//                                `callScript INFO` + `callGuest ALCHEMY_REGISTER_POS`（再回 0xD24）。
//                                INFO 一在屏（`at({script:"INFO.BIN", pos: INFO_READ_INPUT_LO})` 第一拍）⇒ `input.move(850,340)`。
//   phase 2 `INFO_CLICK`      —— INFO 的下一拍 ⇒ `input.click(850,340)`（INFO 第 4 行 = アイテム）。
//                                ⚠ 必须先 move 再 click：INFO 的 hover 只在**位置变化**时重算，点击分派用的
//                                是那一格 hover 读数（`scenario-title-room-info` 同一序列）。
//   phase 3 `INFOIT_SCAN`     —— INFOIT 主循环尾的 `jmp`（`INFOIT_SCRIPTLET_JMP_POS`）上：
//                                扫 `0x273C + 0xFA0*T + R`（T = 0..7，R < `0xA43C[T]`）找待跳材料 id；
//                                找到 ⇒ `tick.edit.local.set(a44c, T)` + `scriptlet([callGuest 0x24F4])`
//                                （页几何：清 `a444`、重算 `a446/a448/thumb/热区`）；找不到 ⇒ phase 9。
//   phase 4 `INFOIT_SCROLL`   —— 下一拍：`first = max(0, min(R, count − page))`；
//                                **滚到第 first 行 = 复用 INFOIT 自己的 page-step 例程**：
//                                `edit.local.set(a444, first−1)` + `edit.local.set(7EA, 0)` +
//                                `scriptlet([callGuest 0x1B14])` —— 它自己 `a444 += 1`、夹到 `[0, a448]`、
//                                **重算 `3f6`（thumb 顶 y）**、再重画 `0x6580/0x7760/0x7BFC`。
//                                ⛔ 不在 JS 里抄 thumb 公式（抄了迟早和引擎分叉）；单页（`a448==0`）不走这条。
//   phase 5 `INFOIT_SELECT`   —— 下一拍：**点目标行**（`off = R − first`，页内 0-based）：
//                                `input.click(INFOIT_LIST_CLICK_X, INFOIT_ROW_Y0 + INFOIT_ROW_H*off + INFOIT_ROW_H/2)`。
//                                行分派在**左键抬起**（`:201-206` → `0x2104` 段 `:565-574`）⇒ 写
//                                `local 0xB3F6 = 该行物品 id` 并调 `0x753C` 画选中条（绿框）。
//                                ⚠ `off` 不在 `[0, a446)` ⇒ 只 warn + 跳过选中（⛔ 不点别的行）。
//   phase 6 `INFOIT_SELECT_VERIFY` —— 之后每一个 jmp 读 `local 0xB3F6`：等于目标 item id ⇒
//                                `select=ok`；再 `scriptlet([callGuest 0x7BFC])` 补画**左详情**
//                                （点击分派只调 `0x753C`，`0x7BFC` 只在 hover 变化时被调，见 infoit-locals
//                                的 `INFOIT_SELECTED_LOCAL_ID` 注释）。约 1 s 仍不等 ⇒ warn（不静默）。
//                                点击后鼠标停在行上：hover 只会改高亮 / `0x7E0`，**不改 `b3f6`**（选中）。
//   phase 7 `DONE`            —— 日志 `material jump done …` / `material select=ok …`；之后不再动作。
//   phase 9 `MISS`            —— 该 id 不在 INFOIT 的任何 tab 里（不是物品 / 越界）⇒ 只记日志，不跳。
//
//   ★ **为什么是 `tick.edit.local.set` 而不是 `movLocal`**：`movLocal` 是 scriptlet 里的**一条指令**，
//     宿主在下一拍按 CAS **恢复**（one-shot）⇒ 要让"新 tab / 新首行"对后续的绘制 / 点击分派继续生效，
//     就得**每帧重写**，那既慢又会和引擎自己的 `a444` 写点打架。`edit.local.set` 是**直接写 guest、
//     不登记恢复**（`plugin.d.ts` 的 `EditApi.local`）⇒ 写一次就够。
//   ★ **为什么切 tab 不用重打表**：`0x2288` 建的列表**只建一次**，tab 只是选 `0x273C + 0xFA0*tab`
//     那一行 ⇒ 换 tab 只需 `0x24F4` 重算页几何 + 三个绘制函数。
//   ★ **为什么切 tab 不点、行却要点**：切 tab 会**把滚动清 0**（`0x24F4` 第一条 `a444 = 0`）、
//     行只在前 18 行可点 ⇒ "精确到行"只能靠写 local。而**选中**只有引擎的点击分派会写
//     `local 0xB3F6`（没有别的写点）⇒ 位置写对之后，再点那一行让引擎自己选中。
//   ★ ⛔ 不点 INFOIT 的 tab：那是"引擎自己的分派"，会把滚动清 0；选中行只在**已经定位好**之后点。
//
// 为什么采样点是**主轮询体尾的 `jmp`**（0xD50）而不是整本脚本订阅：ALCHEMY 的「显示 / 隐藏」没有
//   专属位置块（`docs/03-emulator/scripts/ALCHEMY.md` §位置区间：只能按值判），但"是否还在本屏"与
//   "hover 变了没有"只需要**每轮看一次** —— 0xD50 在主轮询体尾、`get-input-type` / `sleep 1` 之后
//   每轮都执行，语义上就是"本屏还在转"。⛔ 不用 `at({script})`：那是每条指令一次 JS 回调
//   （`--plugin-profile` 的 tick 桶会涨、宿主侧每拍派发更贵），且未命中时要每拍解析脚本名。
//
// ⛔ 不做的事：不读档（不 import `lib/save.ts` / `lib/boot-to-title.ts`）、不点鼠标、
//   不读配置域（面板位置 / 尺寸的唯一真源 = `lib/scene/ALCHEMY.ts`）。
//   guest 写只有 `tick.scriptlet`（callScript / callGuest）与 `tick.edit.local.set`（INFOIT 的 tab / 首行）。
//   "到 ALCHEMY + hover 首配方 + 点第一个材料按钮 + 验 INFOIT 的 tab/行"的自动化复现归
//   `routes/scenario-save17-alchemy-material-jump.ts`（测试驱动）。
//
// 用法（cwd = apps/emulator-lift；玩家自己读档进 ALCHEMY，插件不驱动输入）：
//   .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有 appdata> `
//     --present window --skip-logo --audio off --plugin alchemy-helper
//   与复现驱动叠加：`--plugin alchemy-helper --plugin scenario-save17-alchemy-material-jump`。
//
// 沙箱口径：⛔ 不用 `RegExp` / `JSON`（宿主 `JS_NewContextRaw` 没装它们）；日志走全局 `log`。

import type { PluginModule, RenderCtx, RunCtx, Tick } from "@amayui/lift-plugin";

import type { AlchemyHoverInfo } from "./lib/plugin-alchemy-helper/alchemy.ts";

import { resolveAlchemyHover } from "./lib/plugin-alchemy-helper/alchemy.ts";
import { hex } from "./lib/format.ts";
import { readAlchemyFacilityId, readAlchemyItemId } from "./lib/plugin-alchemy-helper/alchemy.ts";
import {
    ALCHEMY_MODE_CRAFT,
    ALCHEMY_MODE_LOCAL_ID,
    ALCHEMY_MOUSE_BUTTON_LOCAL_ID,
    ALCHEMY_MOUSE_X_LOCAL_ID,
    ALCHEMY_MOUSE_Y_LOCAL_ID,
    GUEST_MOUSE_LEFT_BIT,
} from "./lib/engine/locals/alchemy-input.ts";
import {
    INFOIT_LIST_LOCAL_BASE,
    INFOIT_LIST_STRIDE,
    INFOIT_MAX_FIRST_LOCAL_ID,
    INFOIT_PAGE_ROWS,
    INFOIT_PAGE_ROWS_LOCAL_ID,
    INFOIT_SCROLL_LOCAL_ID,
    INFOIT_SCROLL_STEP_LOCAL_ID,
    INFOIT_SELECTED_LOCAL_ID,
    INFOIT_TAB_COUNT,
    INFOIT_TAB_COUNT_LOCAL_BASE,
    INFOIT_TAB_LOCAL_ID,
    INFOIT_THUMB_LEN_LOCAL_ID,
    INFOIT_THUMB_Y_LOCAL_ID,
} from "./lib/engine/locals/infoit.ts";
import { ALCHEMY_INPUT_READ_POS, ALCHEMY_REGISTER_POS, ALCHEMY_SCRIPTLET_JMP_POS } from "./lib/engine/positions/ALCHEMY.ts";
import { INFO_READ_INPUT_LO } from "./lib/engine/positions/INFO.ts";
import {
    INFOIT_DRAW_HILITE_POS,
    INFOIT_GEOMETRY_POS,
    INFOIT_SCROLL_STEP_POS,
    INFOIT_SCRIPTLET_JMP_POS,
} from "./lib/engine/positions/INFOIT.ts";
import { INFO_SCRIPT_ID } from "./lib/engine/script-ids.ts";
import {
    ALCHEMY_DEBUG_LAYER,
    ALCHEMY_HELPER_MATERIAL_BUTTONS,
    ALCHEMY_HELPER_MATERIAL_LINE,
    ALCHEMY_HELPER_TITLE,
} from "./lib/engine/scene/ALCHEMY.ts";
import { INFOIT_LIST_CLICK_X, INFOIT_ROW_H, INFOIT_ROW_Y0, INFO_ITEM_ROW } from "./lib/engine/scene/INFO.ts";

// ---- 订阅 / 轮询（数字是**本插件的时间口径**，不是脚本读数）-------------------------------
/** ALCHEMY 的 marker 文件名（宿主精确相等；带 `.BIN`）。 */
const ALCHEMY_SCRIPT = "ALCHEMY.BIN";
/** INFO 的 marker 文件名（`callScript INFO` 之后当前脚本换成它）。 */
const INFO_SCRIPT = "INFO.BIN";
/** INFOIT 的 marker 文件名（INFO 第 4 行 `call-script` 起的子帧）。 */
const INFOIT_SCRIPT = "INFOIT.BIN";
/** 轮询周期（解析 / 清屏的判据粒度）。 */
const POLL_MS = 200;
/** 连续多少个周期没有 ALCHEMY 的 `at` 命中 ⇒ 判定离开本屏。 */
const IDLE_LIMIT = 3;

// ---- 材料行 HUD 几何（1280×720 参考系；坐标真源 = scene/ALCHEMY.ts）----------------------
const LAYER = ALCHEMY_DEBUG_LAYER;
const LAYER_PAD = 10;
const TITLE_SIZE = 14;
const BODY_SIZE = 13;
const LAYER_BG = "#000000CC";
const LAYER_FG = "#F0F0F0";
/** 材料名截断上限（用户口径 20 字符；`Array.from` 按码点切，⛔ 不切代理对）。 */
const NAME_MAX_CHARS = 20;

// ---- 材料行的 `[资料]` 按钮（矩形真源 = scene/ALCHEMY.ts）---------------------------------
const BTN_BG = "#101820E6";
/** 「已按下、等下一次 `jmp` 提交」的高亮（很短，仅作可观察的反馈）。 */
const BTN_BG_ARMED = "#FFD040";
const BTN_FG = "#F0F0F0";
const BTN_FG_ARMED = "#101010";
const BTN_PAD_X = 8;
const BTN_PAD_Y = 5;
const BTN_LABEL = "[资料]";

// ---- 材料跳转状态机（phase）--------------------------------------------------------------
/** 没有待跳材料。 */
const PHASE_IDLE = 0;
/** INFO 已加载：下一次 INFO 指令把鼠标移到第 4 行。 */
const PHASE_INFO_MOVE = 1;
/** 已排队 move：下一拍排队 click。 */
const PHASE_INFO_CLICK = 2;
/** 已点 INFO 第 4 行：等 INFOIT，在它的主循环尾扫表 + 写 tab + 调页几何。 */
const PHASE_INFOIT_SCAN = 3;
/** tab 已写、页几何已重算：下一拍写首行 + 调三个绘制函数。 */
const PHASE_INFOIT_SCROLL = 4;
/** 已滚动：下一拍点目标行（让引擎自己的行分派写 `local 0xB3F6`）。 */
const PHASE_INFOIT_SELECT = 5;
/** 已点行：每个 jmp 读 `0xB3F6`，等它等于目标 item id。 */
const PHASE_INFOIT_SELECT_VERIFY = 6;
/** 跳转 + 选中完成（日志已打）。 */
const PHASE_DONE = 7;
/** 该材料不在 INFOIT 的任何 tab 里（不是物品 / 越界）⇒ 不跳。 */
const PHASE_MISS = 9;

/**
 * 点行之后最多等**几个 200 ms 轮询**才判"选中没生效"。
 * ★ 释放闸门 = 按下后跨过 KeyLevel 读点（`INFOIT` 的 `mouse-callback 10` = 16 ms）+ 兜底 500 ms
 *   ⇒ 正常在 1–2 个轮询内看到 `0xB3F6`；5 × 200 ms = 1 s 留 5 倍余量，超时只 warn。
 */
const SELECT_WAIT_POLLS = 5;

/**
 * INFO 的 `move` → `click` 之间隔**几个 guest 回调**。
 * ★ INFO 的鼠标回调间隔 = `mouse-callback 32`（视图 `INFO.BIN.txt:72`，`0x32` = **50 ms**）⇒ 4 拍 ≈ 200 ms。
 * ★ 为什么不能"先 move 再下一拍就 click"（2026-12-06 实测踩过）：`input.move` 只改宿主的注入位置，
 *   guest 看到的坐标要等**引擎自己**下一次 `GetCursorPos` 刷新；INFO 的 hover（`i12e` 命中下标
 *   `103/104/106`）只在**位置变化**那一拍算。间隔太短 ⇒ 点击落在"命中下标还没算出来"的回调里，
 *   `106` 还是旧值（点不中）。200 ms = 4 个回调，稳。
 */
const INFO_CLICK_DELAY_HITS = 4;

/**
 * 面板状态（task 填、render 每帧读、输入读点读）。`null` = 不画（还没 hover 到 / 已离开 ALCHEMY）。
 * ★ **模块级**：`start` 里清空；`render` / 输入读点与 task 之间只靠它传。
 */
let panel: AlchemyHoverInfo | null = null;

/**
 * 本拍是否在 ALCHEMY 的**製作模式**（`local 11ad3 === 0`）。
 * ★ **模块级**：`{script:"ALCHEMY.BIN"}` handler 每次命中刷新；`render` 只它 + `panel` 都满足才画。
 */
let craftMode = false;

/**
 * 已按下、等 ALCHEMY 主轮询体尾 `jmp` 提交的材料 id（`0` = 没有）。
 * ★ **模块级**：输入读点置位、`0xD50` 的 handler 消费；`render` 用它把对应按钮画成"已按下"。
 */
let pendingJumpMaterial = 0;

/** 上一拍的左键位（**边沿检测**用；`0` = 未按、`1` = 按下）。★ 模块级，`start` 清空。 */
let lastButtonDown = 0;

/** 跳转状态机的相位（见文件头的 phase 表）。★ 模块级，`start` 清空。 */
let jumpPhase = 0;

/** 本次跳转的中间读数（phase 3 填、phase 4 用、日志用）。★ 模块级，`start` 清空。 */
let jumpItem = 0;
let jumpTab = 0;
let jumpRow = 0;
let jumpCount = 0;
/** phase 4 实际滚到的首行（phase 5 用它算页内 offset = `jumpRow − jumpFirst`）。 */
let jumpFirst = 0;
/** phase 5 点行用的页内 offset / y（phase 6 的日志用；越界时不点）。 */
let jumpSelectOff = -1;
let jumpSelectY = -1;
/** phase 6 已经等过的 200 ms 轮询数（`ctx.task` 每轮 +1；`SELECT_WAIT_POLLS` 超时）。 */
let selectWaitPolls = 0;

/** INFO 回调（`INFO_READ_INPUT_LO`）在本次跳转里命中了几次 —— move → click 的间隔靠它（见 `INFO_CLICK_DELAY_HITS`）。 */
let infoReadHits = 0;
/**
 * 「按下已看见」—— 之后才开始数"连续 `down==0` 的输入读点"。
 * ★ 为什么必须等抬起（2026-12-06 实测踩过）：`input.click` 的**抬起**有宿主闸门（按下后 +2 个
 *     guest 回调 / 500 ms 兜底）。若在抬起之前就 `callScript INFO` 换脚本，那条**待抬起**会在
 *     **INFO 的**回调里落地 ⇒ INFO 把它当成"第 4 行的一次点击"（行分派发生在**抬起**：
 *     `0x9F4` → `0x10F4` → `sub 708001 = 106−1` → `call-script INFOIT`）⇒ INFOIT **提前**打开、
 *     本插件的 click 反而落空。等 `down` 回到 0 再提交，那个抬起就落在 ALCHEMY 里（无害）。
 * ★ 为什么"见过一次 `down==0`"还不够（用户手测踩过）：`mouse-callback 32` 是按时间闸的周期泵
 *     （`0xcd`），读点**不依赖** `WM_LBUTTONUP` 已被 guest 派发 ⇒ 宿主已消费 SDL up 的那一瞬，
 *     周期读点就能读到 0，而那条 up 还躺在 guest 队列里（随后落进 INFO）。⇒ 必须等**连续 2 个**
 *     读点都 `down==0`（≈ 一个 32-tick 泵周期），给那条 up 一个在 ALCHEMY 里被派发的机会。
 */
let jumpPressSeen = false;
/**
 * 连续读到 `down==0` 的输入读点数（`jumpPressSeen` 之后才数；`down!=0` 清零）。
 * ★ **提交闸门 = `pendingJumpMaterial != 0 && jumpUpReads >= 2`**（见 `jumpPressSeen` 的注释）。
 */
let jumpUpReads = 0;
/**
 * "INFOIT 早于 INFO 点击出现"这条诊断是否已经打过（one-shot）。
 * ★ 为什么需要它：INFOIT 的主循环尾 `jmp` 每轮都执行，而重置后 `jumpPhase` 是 `IDLE`（仍不在
 *     `SCAN/SCROLL/DONE/MISS` 里）⇒ 不加这个闸门会每个读点刷一条 warn。
 */
let jumpStrayWarned = false;

/**
 * `render` 最近一帧**实际画出**的材料按钮（`itemId` + 行序）。
 * ★ 只用于日志 / 诊断：⛔ 命中判定**不依赖它** —— `--present headless` 下 `render` 不跑，
 *   而点击必须照样成立（命中 = `panel.materials[i]` + 固定矩形，见 `materialButtonAt`）。
 */
let drawnMaterials: readonly { readonly itemId: number; readonly index: number }[] = [];

/** 点是否落在矩形内（半开区间 `[x, x+w) × [y, y+h)`；与 `cursor_map` 的 1280×720 同系）。 */
function insideRect(
    rect: { readonly x: number; readonly y: number; readonly w: number; readonly h: number },
    x: number,
    y: number,
): boolean {
    return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

/**
 * 命中"第几个材料按钮"：`panel.materials[i]` ↔ `ALCHEMY_HELPER_MATERIAL_BUTTONS[i]`（下标 = 材料槽序）。
 * ★ 用 `panel` 而不是 `drawnMaterials`：headless 没有 `render`，命中必须在两种呈现下都成立。
 * @param x 光标 x（guest 参考系）。
 * @param y 光标 y（guest 参考系）。
 */
function materialButtonAt(x: number, y: number): { readonly itemId: number; readonly index: number } | undefined {
    const state = panel;
    if (state === null) return undefined;
    const limit = Math.min(state.materials.length, ALCHEMY_HELPER_MATERIAL_BUTTONS.length);
    for (let i = 0; i < limit; i += 1) {
        if (!insideRect(ALCHEMY_HELPER_MATERIAL_BUTTONS[i], x, y)) continue;
        return { itemId: state.materials[i].itemId, index: i };
    }
    return undefined;
}

/**
 * 材料数组的日志文本：`0x26f need=1 held=0, 0x220 need=1 held=5`（只进日志；HUD 不再画这些数）。
 * @param materials 材料槽。
 */
function materialsText(
    materials: readonly { readonly itemId: number; readonly count: number; readonly held: number }[],
): string {
    return materials.map((m) => `${hex(m.itemId)} need=${m.count} held=${m.held}`).join(", ");
}

/** 名字最多 `NAME_MAX_CHARS` 个字符（`Array.from` 按码点切，⛔ 不用 `slice` 切代理对）。 */
function clipName(name: string): string {
    const chars = Array.from(name);
    if (chars.length <= NAME_MAX_CHARS) return name;
    return chars.slice(0, NAME_MAX_CHARS).join("");
}

/**
 * 在 INFOIT 的**当前** tab 列表里找物品 id（`T = 0..7`、`R < 0xA43C[T]`）。
 * ★ 只在 INFOIT 的 Tick 上可用（`tick.local.int` 读的是那一拍的当前帧）。
 * @param tick INFOIT 主循环尾 `jmp` 那一拍的 Tick。
 * @param itemId 要跳到的物品 id。
 * @returns `{tab,row,count}`；没有 ⇒ `undefined`。
 */
function findInInfoit(
    tick: Tick,
    itemId: number,
): { readonly tab: number; readonly row: number; readonly count: number } | undefined {
    for (let tab = 0; tab < INFOIT_TAB_COUNT; tab += 1) {
        const count = tick.local.int(INFOIT_TAB_COUNT_LOCAL_BASE + tab);
        if (count === undefined || count <= 0) continue;
        const base = INFOIT_LIST_LOCAL_BASE + INFOIT_LIST_STRIDE * tab;
        for (let row = 0; row < count; row += 1) {
            if (tick.local.int(base + row) === itemId) return { tab, row, count };
        }
    }
    return undefined;
}

/**
 * 让某行在列表里可见的**滚动首行**：`max(0, min(row, count − page))`。
 * @param row 该行（0-based）。
 * @param count 该 tab 项数。
 */
function firstRowFor(row: number, count: number): number {
    const page = count <= INFOIT_PAGE_ROWS ? count : INFOIT_PAGE_ROWS;
    return Math.max(0, Math.min(row, count - page));
}

const plugin = {
    name: "alchemy-helper",
    start(ctx: RunCtx): void {
        // ★ 每次 Run 开头清掉上一次的面板 / 按钮 / 跳转状态（模块级；⛔ 不让旧结果留在窗口上）。
        panel = null;
        craftMode = false;
        pendingJumpMaterial = 0;
        lastButtonDown = 0;
        jumpPhase = PHASE_IDLE;
        jumpItem = 0;
        jumpTab = 0;
        jumpRow = 0;
        jumpCount = 0;
        jumpFirst = 0;
        jumpSelectOff = -1;
        jumpSelectY = -1;
        selectWaitPolls = 0;
        infoReadHits = 0;
        jumpPressSeen = false;
        jumpUpReads = 0;
        jumpStrayWarned = false;
        drawnMaterials = [];
        // 订阅侧只看"id 槽有没有变"（handler 里只读 1–2 个 global，⛔ 不扫 999 行配方表）。
        let seen = 0;
        let pendingId = 0;
        let pendingKind = 0;
        let lastKey = "";
        // 待打印的展示行。★ 为什么不直接在 task 里打：宿主对 task continuation 的日志归属是通用
        // `[plugin plugin]`（`src/plugin/plugin_host.cpp` 的 `log()`：入口外没有单一归属），只有
        // 入口内（`at` 回调）才带插件名 ⇒ 展示行留到**下一轮主轮询体尾（0xD50）**的 handler 里打
        // （handler 只多一个字符串判空，guest 读仍是 1–2 个）。⚠ `hide` 行只能在 task 里打
        // （那时已经**没有** ALCHEMY 指令了），它出现时前缀是 `[plugin plugin]`。
        let announce: string | null = null;
        // ★ **每轮一次的状态采样**（mode / hover 读 / `seen` / `announce`）：调用点 = ALCHEMY **主轮询体尾**
        //   的 `jmp`（`ALCHEMY_SCRIPTLET_JMP_POS` = 0xD50，每轮都走）与输入读点。⛔ 不再用
        //   `ctx.at({script:"ALCHEMY.BIN"})` 整本订阅：那会在**每条** ALCHEMY 指令上跑一次同步回调
        //   （且在 FIELD 里未命中时每拍重新解析脚本名 —— SAVE23 卡顿的根因）；2026-12-10 起该形态
        //   在 API 上被拒绝（`AtWhereAt` 没有 script-only；运行期 TypeError）。
        //   **模式门在最前**：`local 11ad3` 是当前模式（唯一写点 `ALCHEMY.BIN.txt:642`；
        //   0 = 製作、1 = 分解、2 = 強化）。非製作 ⇒ **同拍**把 HUD 状态清干净并**不再解析 hover**。
        // @returns `false` = 本拍不在製作模式（调用方必须直接 `next()`，本拍不做别的事）。
        const sampleRound = (tick: Tick): boolean => {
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
                pendingJumpMaterial = 0;
                jumpPressSeen = false;
                jumpUpReads = 0;
                jumpStrayWarned = false;
                drawnMaterials = [];
                announce = null;
                craftMode = false;
                return false;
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
            return true;
        };

        // ★ **材料行按钮 · 输入读点**（同步回调；只读 3 格 local + 边沿检测，⛔ 不写 guest）。
        //   锚 = `read-mouse-button` 之后的第一条（`ALCHEMY_INPUT_READ_POS`）：`lift_instr_hook` 在
        //   **指令执行前**触发 ⇒ 锚在读指令本身上读到的是上一拍的值（见 `../lib/guest-input.ts`）。
        ctx.at({ script: ALCHEMY_SCRIPT, pos: ALCHEMY_INPUT_READ_POS }, (tick, next) => {
            // ★ 输入读点也是"ALCHEMY 还在跑"的证据 ⇒ 一起喂 `seen`（`ctx.task` 的离开判据）。
            seen += 1;
            const buttons = tick.local.int(ALCHEMY_MOUSE_BUTTON_LOCAL_ID) ?? 0;
            const down = buttons & GUEST_MOUSE_LEFT_BIT;
            // ★ 非製作模式：面板不画 ⇒ 按钮也不接受边沿（只维护边沿基线，⛔ 不置 pendingJumpMaterial）。
            const mode = tick.local.int(ALCHEMY_MODE_LOCAL_ID) ?? -1;
            if (mode !== ALCHEMY_MODE_CRAFT) {
                lastButtonDown = down;
                next();
                return;
            }
            const x = tick.local.int(ALCHEMY_MOUSE_X_LOCAL_ID) ?? 0;
            const y = tick.local.int(ALCHEMY_MOUSE_Y_LOCAL_ID) ?? 0;
            // 边沿：左键 `0 → 1`（按下）且点落在**某个材料行**的按钮矩形内 ⇒ 记待跳材料。
            // ★ 之后要盯住"连续 2 个读点 `down==0`"（提交闸门，见 `jumpPressSeen` / `jumpUpReads`）。
            if (down !== 0 && lastButtonDown === 0) {
                const hit = materialButtonAt(x, y);
                if (hit !== undefined) {
                    pendingJumpMaterial = hit.itemId;
                    jumpPressSeen = true;
                    jumpUpReads = 0;
                    jumpStrayWarned = false;
                    log.info(
                        `alchemy-helper: material jump item=${hex(hit.itemId)} material=${hit.index} ` +
                            `@ (${x},${y}) drawn=${drawnMaterials.length}（等连续 2 个 down==0 读点后再提交脚本）`,
                    );
                }
            }
            if (pendingJumpMaterial !== 0) {
                if (down !== 0) {
                    jumpPressSeen = true;
                    jumpUpReads = 0;
                } else if (jumpPressSeen) {
                    jumpUpReads += 1;
                }
            }
            lastButtonDown = down;
            next();
        });

        // ★ **材料行按钮 · 提交**：主轮询体尾的 `jmp`（`0xD50`，每轮都执行）。这一拍才是 `0x8C jmp`
        //   ⇒ 只有这里能用 `tick.scriptlet`。**闸门 = 连续 2 个输入读点 `down==0`**（`jumpUpReads >= 2`；
        //   理由见 `jumpPressSeen` 的注释：否则滞留的 up 会落进 INFO、被当成"点了第 4 行"）。
        //   提交 = `callScript INFO` + `callGuest 0x283C`：
        //   INFO 退出后**先**走 ALCHEMY 自己的 `call label_0000146c`（重登记 joy / mouse callback）
        //   + 7 个 draw，再由块尾 `jmp 0x6058`（`ret`）回到 payload +12 的尾条 jmp ⇒ 回 `0xD24`。
        //   ⛔ 不调 `sub 3f7 1`（FELLOW 专用：会把当前 tab 减一）。
        //   scriptlet 期的 `pos` 无效 ⇒ 宿主不会把 scratch 里的指令派发回来（本插件不会在 INFO 帧里
        //   命中任何 ALCHEMY 的 `at`，所以状态采样也不会被 INFO 的帧污染）。
        ctx.at({ script: ALCHEMY_SCRIPT, pos: ALCHEMY_SCRIPTLET_JMP_POS }, (tick, next) => {
            // ★ 每轮一次的状态采样（mode / hover 读 / `seen` / `announce` 的**主采样点**）：这条
            //   `jmp` 在主轮询体尾、**每轮都走** ⇒ 它替代了已删除的 `ctx.at({script:"ALCHEMY.BIN"})`。
            //   非製作模式：面板已在 `sampleRound` 里清掉，本拍**不做提交**（与旧的整本订阅同一条）。
            if (!sampleRound(tick)) {
                next();
                return;
            }
            if (pendingJumpMaterial !== 0 && jumpUpReads >= 2) {
                jumpItem = pendingJumpMaterial;
                jumpFirst = 0;
                jumpSelectOff = -1;
                jumpSelectY = -1;
                selectWaitPolls = 0;
                const upReads = jumpUpReads;
                pendingJumpMaterial = 0;
                jumpPressSeen = false;
                jumpUpReads = 0;
                const result = tick.scriptlet([
                    { op: "callScript", id: INFO_SCRIPT_ID },
                    { op: "callGuest", pos: ALCHEMY_REGISTER_POS },
                ]);
                if (result.applied) {
                    jumpPhase = PHASE_INFO_MOVE;
                    infoReadHits = 0;
                    log.info(
                        `alchemy-helper: material jump item=${hex(jumpItem)} jumpUpReads=${upReads} ` +
                            `⇒ callScript INFO accepted=${result.accepted} applied=${result.applied} ` +
                            `code=${result.code ?? "none"}`,
                    );
                } else {
                    jumpPhase = PHASE_IDLE;
                    log.warn(
                        `alchemy-helper: material jump item=${hex(jumpItem)} 的 INFO scriptlet 未施加` +
                            `（accepted=${result.accepted} code=${result.code ?? "none"}）⇒ 本拍不加载 INFO`,
                    );
                }
            }
            next();
        });

        // ★ **INFO · 把鼠标挪到第 4 行（アイテム）再点**（同步回调；只排队 input，不写 guest 状态）。
        //   ★ 门 = `INFO_READ_INPUT_LO`（INFO 回调体的读输入段第一条 = `i2fc`，视图 `:95`）：
        //     ⛔ 不要用 `{script:"INFO.BIN"}` —— 那会在 INFO **进场**的头几条指令上就排队，而那时
        //     INFO 的 `mouse-callback` 还没登记，注入的 move/click 会被引擎自己的读点提前消费掉
        //     （2026-12-06 实测：INFO 起来了、INFOIT 永不出现）。
        //   ★ move 与 click **分在两个回调**里：`InputApi` 是串行队列（一读点最多一条 guest 写），
        //     而且 guest 看到的坐标要等引擎下一次 `GetCursorPos` ⇒ 见 `INFO_CLICK_DELAY_HITS`。
        //   ★ INFO 的行点击在**抬起**才分派（`0x9F4` → `bit-reset 105 0` → `jmp 0x10F4` →
        //     `sub 708001 = 106 − 1` → `call-script`）⇒ 按下与抬起必须落在**不同回调**里。
        ctx.at({ script: INFO_SCRIPT, pos: INFO_READ_INPUT_LO }, (tick, next) => {
            if (jumpPhase === PHASE_INFO_MOVE) {
                infoReadHits += 1;
                if (infoReadHits === 1) {
                    const receipt = tick.input.move(INFO_ITEM_ROW.x, INFO_ITEM_ROW.y);
                    jumpPhase = PHASE_INFO_CLICK;
                    log.info(
                        `alchemy-helper: INFO 第 4 行 move @ (${INFO_ITEM_ROW.x},${INFO_ITEM_ROW.y}) ` +
                            `queued=${receipt.queued} applied=${receipt.applied} ⇒ ${INFO_CLICK_DELAY_HITS} 个回调后 click`,
                    );
                }
            } else if (jumpPhase === PHASE_INFO_CLICK) {
                infoReadHits += 1;
                if (infoReadHits > INFO_CLICK_DELAY_HITS) {
                    const receipt = tick.input.click(INFO_ITEM_ROW.x, INFO_ITEM_ROW.y);
                    jumpPhase = PHASE_INFOIT_SCAN;
                    log.info(
                        `alchemy-helper: INFO 第 4 行 click @ (${INFO_ITEM_ROW.x},${INFO_ITEM_ROW.y}) ` +
                            `queued=${receipt.queued} applied=${receipt.applied}（第 ${infoReadHits} 个回调）⇒ 等 INFOIT`,
                    );
                }
            }
            next();
        });

        // ★ **INFOIT · 写 tab / 首行 + 重画**（两拍；入口 = 主循环尾的 `jmp`）。
        //   phase 3：扫表找 id → `edit.local.set(a44c, T)`（**持久写**）+ `callGuest 0x24F4`（页几何）。
        //   phase 4：`edit.local.set(a444, first)`（**持久写**）+ 三个绘制函数（tab 条/列表、滚动条、选中条）。
        //   ⚠ 顺序是"先写 local、再 scriptlet"：`edit.local.set` 立即生效，scriptlet 在 handler 返回后
        //     才执行 ⇒ `0x24F4` 看到的一定是新 tab。
        //   ★ **INFOIT 早于 INFO 点击出现 ⇒ 放弃本次跳转**（用户手测 symptom 的根因诊断）：`jumpPhase`
        //     还停在 `INFO_MOVE/INFO_CLICK`（或 `IDLE`）说明 helper 的 INFO 点击**还没发**，INFOIT 却开了
        //     —— 那是滞留的 `WM_LBUTTONUP` 落进 INFO、被当成"点了第 4 行"（分派在抬起）。这时写 tab/scroll
        //     会写错一屏（而且原实现是**静默**的：两个 `if` 都不匹配）⇒ 只 warn + 清状态，⛔ 不动 guest。
        ctx.at({ script: INFOIT_SCRIPT, pos: INFOIT_SCRIPTLET_JMP_POS }, (tick, next) => {
            const jumpStageReached =
                jumpPhase === PHASE_INFOIT_SCAN ||
                jumpPhase === PHASE_INFOIT_SCROLL ||
                jumpPhase === PHASE_INFOIT_SELECT ||
                jumpPhase === PHASE_INFOIT_SELECT_VERIFY ||
                jumpPhase === PHASE_DONE ||
                jumpPhase === PHASE_MISS;
            if (!jumpStageReached) {
                if (!jumpStrayWarned) {
                    jumpStrayWarned = true;
                    log.warn("alchemy-helper: INFOIT 早于 INFO 点击出现（stray up?）⇒ 放弃本次跳转");
                }
                jumpPhase = PHASE_IDLE;
                pendingJumpMaterial = 0;
                jumpPressSeen = false;
                jumpUpReads = 0;
                jumpItem = 0;
                next();
                return;
            }
            if (jumpPhase === PHASE_INFOIT_SCAN) {
                const found = findInInfoit(tick, jumpItem);
                if (found === undefined) {
                    jumpPhase = PHASE_MISS;
                    log.warn(
                        `alchemy-helper: material jump item=${hex(jumpItem)} 不在 INFOIT 任何 tab 里` +
                            ` ⇒ 不跳（tab 保持引擎默认）`,
                    );
                    next();
                    return;
                }
                jumpTab = found.tab;
                jumpRow = found.row;
                jumpCount = found.count;
                const setTab = tick.edit.local.set(INFOIT_TAB_LOCAL_ID, found.tab);
                const geometry = tick.scriptlet([{ op: "callGuest", pos: INFOIT_GEOMETRY_POS }]);
                jumpPhase = PHASE_INFOIT_SCROLL;
                log.info(
                    `alchemy-helper: material jump item=${hex(jumpItem)} tab=${found.tab} row=${found.row} ` +
                        `count=${found.count} setTab=${setTab.applied ? "ok" : (setTab.code ?? "fail")} ` +
                        `geometry=${geometry.applied ? "ok" : (geometry.code ?? "fail")}`,
                );
                next();
                return;
            }
            if (jumpPhase === PHASE_INFOIT_SCROLL) {
                const first = firstRowFor(jumpRow, jumpCount);
                // ★ **滚到第 first 行 = 复用 INFOIT 自己的 page-step 例程 `0x1B14`**（⛔ 不在 JS 里抄
                //   thumb 公式）：先写 `a444 = first − 1`，再写方向 `7EA = 0`（= +1），再 `callGuest 0x1B14`。
                //   它做 `a444 += 方向`（夹在 `[0, a448]`）→ **自己重算 `3f6`** → `call 0x6580/0x7760/0x7BFC`
                //   重画三个块 → `ret`。⇒ 列表与 thumb 永远同源（抄公式迟早和引擎分叉）。
                //   ⚠ 单页（`a448 == 0`）它会提前返回（`:468-472`）⇒ 那时 `0x24F4` 已经把 `a444 = 0` 设好，
                //   不需要也不应该走 step（写 `first − 1 = −1` 会留下负的首行）。
                const maxFirst = tick.local.int(INFOIT_MAX_FIRST_LOCAL_ID) ?? 0;
                const thumbLen = tick.local.int(INFOIT_THUMB_LEN_LOCAL_ID) ?? 0;
                let setScroll: { readonly applied: boolean; readonly code?: string } | undefined;
                let setStep: { readonly applied: boolean; readonly code?: string } | undefined;
                let step: { readonly applied: boolean; readonly code?: string } | undefined;
                let stepRoute = 0;
                if (maxFirst > 0) {
                    setScroll = tick.edit.local.set(INFOIT_SCROLL_LOCAL_ID, first > 0 ? first - 1 : -1);
                    // ★ 方向：`7EA <= 0` ⇒ `a444 += 1`、`> 0` ⇒ `−1`（`0x1B14` 的 `:475-481`；
                    //   实测：写 1 ⇒ 159→158，写 0 ⇒ 159→160 —— 与直觉相反，见 `INFOIT_SCROLL_STEP_LOCAL_ID`）。
                    setStep = tick.edit.local.set(INFOIT_SCROLL_STEP_LOCAL_ID, 0);
                    step = tick.scriptlet([{ op: "callGuest", pos: INFOIT_SCROLL_STEP_POS }]);
                    stepRoute = INFOIT_SCROLL_STEP_POS;
                }
                jumpPhase = PHASE_INFOIT_SELECT;
                jumpFirst = first;
                const thumbY = tick.local.int(INFOIT_THUMB_Y_LOCAL_ID) ?? -1;
                log.info(
                    `alchemy-helper: material jump done tab=${jumpTab} row=${jumpRow} first=${first} ` +
                        `setScroll=${setScroll === undefined ? "single-page" : setScroll.applied ? "ok" : (setScroll.code ?? "fail")} ` +
                        `stepRoute=${stepRoute === 0 ? "none" : `0x${stepRoute.toString(16)}`} ` +
                        `step=${step === undefined ? "none" : step.applied ? "ok" : (step.code ?? "fail")} ` +
                        `setStep=${setStep === undefined ? "none" : setStep.applied ? "ok" : (setStep.code ?? "fail")} ` +
                        `max=${maxFirst} len=${thumbLen} thumbYBefore=${thumbY}`,
                );
                next();
                return;
            }
            // ---- phase 5：点目标行（页内 offset = row − first）-----------------------------------
            // ★ **选中只有一条写路**：点行 ⇒ 引擎 `0x2104` 段写 `local 0xB3F6` + `call 0x753C`
            //   （`:565-574`）。⚠ 行分派在**左键抬起**（`:201-206`，`7d9 & 1 == 0` 那支）⇒ click
            //   之后要等释放闸门，不能在同一个 jmp 上读结果（见 phase 6）。
            // ★ `input.click` 自带 move（`pointer_core` 的 `armClickAt` 先 `armMoveAt`）⇒ 光标会先到
            //   本行、hover 下标在按下前重算；⛔ 不需要额外 `input.move`。
            // ★ 越界（`off ∉ [0, a446)`）⇒ **只 warn 不点**：点别的行会把选中写到错的物品上。
            if (jumpPhase === PHASE_INFOIT_SELECT) {
                const pageRows = tick.local.int(INFOIT_PAGE_ROWS_LOCAL_ID) ?? 0;
                const off = jumpRow - jumpFirst;
                if (pageRows <= 0 || off < 0 || off >= pageRows) {
                    jumpPhase = PHASE_DONE;
                    log.warn(
                        `alchemy-helper: material select 跳过 —— row=${jumpRow} first=${jumpFirst} ` +
                            `off=${off} 不在可见页 [0, ${pageRows})`,
                    );
                    next();
                    return;
                }
                const y = INFOIT_ROW_Y0 + INFOIT_ROW_H * off + Math.trunc(INFOIT_ROW_H / 2);
                const receipt = tick.input.click(INFOIT_LIST_CLICK_X, y);
                jumpSelectOff = off;
                jumpSelectY = y;
                selectWaitPolls = 0;
                jumpPhase = PHASE_INFOIT_SELECT_VERIFY;
                log.info(
                    `alchemy-helper: material select click @ (${INFOIT_LIST_CLICK_X},${y}) row=${jumpRow} ` +
                        `off=${off} queued=${receipt.queued} applied=${receipt.applied}`,
                );
                next();
                return;
            }
            // ---- phase 6：读 `local 0xB3F6` 验证选中，并补画左详情 -------------------------------
            // ★ 点击分派只调 `0x753C`（选中条 / 绿框），**不调 `0x7BFC`**；`0x7BFC` 只在 hover 变化 /
            //   键转移时被调（`:158-172`）⇒ 左详情（`0x2CFC`，由 `a44e = b3f6` 触发）不会自己刷新。
            //   所以验证成功后补一次 `callGuest 0x7BFC`（`0x753C` 已由点击分派画过，不重复调）。
            // ★ 超时（`SELECT_WAIT_POLLS` × 200 ms）⇒ warn 后进 DONE，⛔ 不无限等。
            if (jumpPhase === PHASE_INFOIT_SELECT_VERIFY) {
                const selected = tick.local.int(INFOIT_SELECTED_LOCAL_ID);
                if (selected === jumpItem) {
                    const detail = tick.scriptlet([{ op: "callGuest", pos: INFOIT_DRAW_HILITE_POS }]);
                    jumpPhase = PHASE_DONE;
                    log.info(
                        `alchemy-helper: material select=ok selected=${hex(selected)} row=${jumpRow} ` +
                            `off=${jumpSelectOff} y=${jumpSelectY} detail=${detail.applied ? "ok" : (detail.code ?? "fail")}`,
                    );
                } else if (selectWaitPolls >= SELECT_WAIT_POLLS) {
                    jumpPhase = PHASE_DONE;
                    log.warn(
                        `alchemy-helper: material select 未生效 —— local ${hex(INFOIT_SELECTED_LOCAL_ID)}=` +
                            `${selected === undefined ? "none" : hex(selected)} ≠ 目标 ${hex(jumpItem)}` +
                            `（row=${jumpRow} off=${jumpSelectOff}；click 没被行分派消费？）`,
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
                // ★ phase 6 的超时计数：读 local 只能在 `at` handler 里，所以这里只按 200 ms 计数，
                //   到 `SELECT_WAIT_POLLS` 由下一个 jmp 的 handler 判超时（warn）。
                if (jumpPhase === PHASE_INFOIT_SELECT_VERIFY) selectWaitPolls += 1;
                // ① 本周期没有任何采样命中（0xD50 主轮询体尾 / 输入读点）⇒ 可能已离开本屏（3 个周期才判）。
                if (seen === lastSeen) {
                    idle += 1;
                    if (idle >= IDLE_LIMIT && panel !== null) {
                        panel = null;
                        lastKey = "";
                        pendingId = 0;
                        pendingKind = 0;
                        drawnMaterials = [];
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
        const body = { font: "host", size: BODY_SIZE, fill: LAYER_FG } as const;

        // ① 标题（可选；HUD 只剩"材料名 + [资料]"两样东西，标题只是这一层的名字）。
        rctx.draw.text(ALCHEMY_HELPER_TITLE.x, ALCHEMY_HELPER_TITLE.y, "配方材料 · 跳转", {
            font: "host",
            size: TITLE_SIZE,
            fill: LAYER_FG,
        });

        // ② 每个材料一行：名字（左）+ `[资料]` 按钮（右端固定矩形）。
        //    ⚠ 名字为空 ⇒ `(none)`（`lookup` 没命中，见 `lib/alchemy.ts` 的口径）；超 20 字符截断。
        const drawn: { itemId: number; index: number }[] = [];
        const limit = Math.min(state.materials.length, ALCHEMY_HELPER_MATERIAL_BUTTONS.length);
        for (let i = 0; i < limit; i += 1) {
            const material = state.materials[i];
            const btn = ALCHEMY_HELPER_MATERIAL_BUTTONS[i];
            const y = btn.y + BTN_PAD_Y;
            rctx.draw.text(LAYER.x + LAYER_PAD, y, clipName(material.name === "" ? "(none)" : material.name), body);
            // ★ 按钮的"已按下"高亮只跟**同一个材料**（`pendingJumpMaterial`）走。
            const armed = pendingJumpMaterial !== 0 && pendingJumpMaterial === material.itemId;
            rctx.draw.rect(btn.x, btn.y, btn.w, btn.h, { fill: armed ? BTN_BG_ARMED : BTN_BG });
            rctx.draw.text(btn.x + BTN_PAD_X, y, BTN_LABEL, {
                font: "host",
                size: BODY_SIZE,
                fill: armed ? BTN_FG_ARMED : BTN_FG,
            });
            drawn.push({ itemId: material.itemId, index: i });
        }
        // ③ 记录这一帧画了什么（只有日志用；命中判定用 `panel` + 固定矩形，见文件头）。
        drawnMaterials = drawn;
        // ④ 第 3 个材料之后如果还有（数据层没有，防御式）⇒ 只画名字、不给按钮，别溢出面板。
        for (let i = limit; i < state.materials.length; i += 1) {
            const material = state.materials[i];
            const y = ALCHEMY_HELPER_TITLE.y + ALCHEMY_HELPER_MATERIAL_LINE * (i + 1);
            rctx.draw.text(LAYER.x + LAYER_PAD, y, clipName(material.name === "" ? "(none)" : material.name), body);
        }
    },
} satisfies PluginModule;

registerPlugin(plugin);
