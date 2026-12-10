// scripts/plugins/lib/infoit-locals.ts —— **INFOIT.BIN 的 guest local 槽号**（唯一真源）
//
// ★ 与 `lib/engine/globals/*.ts` **不是同一地址空间**：那边是全局池下标（`ctx.read.global.get`），
//   这边是**当前帧的 int local**（`tick.local.int` / `tick.edit.local.set`）——只在产生这个 Tick 的
//   那一拍、那一帧有效。⇒ ⛔ 不要拿本文件的常量去 `ctx.read.global.get`（会静默读到另一个池）。
//
// 取值出处（`dist/views/data/INFOIT.BIN.txt`；视图里的 `(local-int xxxx)` 一律按 **hex** 读）：
//   · `:625` `mov (local-int a44c) 0`（进屏清 tab）、`:558` `… a44c = 7e0 − 1`（点 tab 写它）
//     ⇒ **tab**；
//   · `:628` `mov (local-int a444) 0`（`0x24F4` 的第一条：进屏 / 切 tab 都清它）、`:493`（滚轮）/
//     `:535` / `:116-138`（拖槽）⇒ **滚动首行**（行级下标，⛔ 不是页号）；
//   · `:593` `fill-zero (local-int a43c) 8` + `:616-618` `a43c[tab] += 1` ⇒ **每 tab 项数**（8 槽）；
//   · `:613-615` / `:572` / `:1411` / `:1485` 的
//     `lookup-array-2d (…) 273c (a44c) fa0 (行号)` ⇒ **列表表体**（`0xFA0` 是**行宽**，不是元素大小）；
//   · `:630-634` / `:645-647` 的 `lte … 12` / `sub (local-int a448) … 12` ⇒ **每页行数上界**
//     （`0x12` = 18；`0xA446` = `count ≤ 0x12 ? count : 0x12`、`0xA448` = `count − 0x12`）。
//
// ★ **切 tab 不需要重打表**：列表由 `0x2288` 建**一次**（进屏时）；tab 只是选哪一行表
//   （`0x273C + 0xFA0*tab`）⇒ `tick.edit.local.set(INFOIT_TAB_LOCAL_ID, T)` 之后调一次 `0x24F4`
//   重算页几何（`a444`/`a446`/`a448`/thumb/热区）就够了。
// ★ ⛔ 不要用 `movLocal` scriptlet 做持久写：那是**一条指令的 one-shot**（下一拍按 CAS 恢复），
//   要每帧重写才能维持；`tick.edit.local.set` 是**直接写 guest、不登记恢复**（`plugin.d.ts` 的
//   `EditApi.local`）。这里的 tab / 首行都要在后续绘制 / 点击分派里继续生效 ⇒ 只能用后者。
//
// 怎么查（只读）：
//   Select-String -Path dist/views/data/INFOIT.BIN.txt -Pattern 'local-int (a44c|a444|a43c|273c)'

/**
 * 当前 **tab**（`0..7`）的 int local 槽号。
 * 写点：`:625`（进屏清 0）、`:558`（点击分派 `a44c = 7e0 − 1`）；读点：tab 条 / 列表 / 高亮 / 悬停。
 */
export const INFOIT_TAB_LOCAL_ID: number = 0xa44c;

/**
 * **列表滚动首行**（行级 0-based）的 int local 槽号。
 * 写点：`:628`（`0x24F4` 第一条，进屏 / 切 tab 清 0）、滚动条拖动 / 滚轮；读点：列表行 / 选中条 / 滚动条 thumb。
 */
export const INFOIT_SCROLL_LOCAL_ID: number = 0xa444;

/** 每 tab **项数**的 int local 基址（第 `T` 个 tab 的项数 = `INFOIT_TAB_COUNT_LOCAL_BASE + T`）。 */
export const INFOIT_TAB_COUNT_LOCAL_BASE: number = 0xa43c;

/** 列表表体的 int local 基址（元素 = **物品 id**）。 */
export const INFOIT_LIST_LOCAL_BASE: number = 0x273c;

/**
 * 列表表体的**行宽**（local-int 槽数）：第 `T` 个 tab 的第 `R` 项 =
 * `INFOIT_LIST_LOCAL_BASE + INFOIT_LIST_STRIDE * T + R`。⚠ 是**槽数**，不是字节数。
 */
export const INFOIT_LIST_STRIDE: number = 0xfa0;

/** INFOIT 的 tab 个数（`fill-zero (local-int a43c) 8`；tab 条也是 8 格）。 */
export const INFOIT_TAB_COUNT: number = 8;

/**
 * 每**页**行数上界（`0xA446` = `count ≤ 0x12 ? count : 0x12`，`0xA448` = `count − 0x12`）。
 * ★ 视图里的 `12` 是**十六进制** ⇒ 18；「最大首行」= `count − 18`（⛔ 不是 `count − 12`）。
 */
export const INFOIT_PAGE_ROWS: number = 0x12;

/** **本页行数**（`0xA446`：`count ≤ 0x12 ? count : 0x12`；`0x24F4` 写）。int local 槽号。 */
export const INFOIT_PAGE_ROWS_LOCAL_ID: number = 0xa446;

/** **最大首行**（= `count − INFOIT_PAGE_ROWS`；`0` = 单页 ⇒ 滚动条不画）。int local 槽号。 */
export const INFOIT_MAX_FIRST_LOCAL_ID: number = 0xa448;

/** **thumb 长**（`a447 = max(0x1F0*0x12 / count, 0x2F)`；只在多页时算）。int local 槽号。 */
export const INFOIT_THUMB_LEN_LOCAL_ID: number = 0xa447;

/**
 * **thumb 顶 y**（`0x3F6`）。int local 槽号。★ **只读**（日志 / 断言用）：
 * 它由引擎自己算 —— `0x24F4`（`:668-671`）与 page-step 例程 `0x1B14`（`:494-497`）各写一次；
 * ⛔ 插件**不要**自己抄那个公式（`0x7A + ((0x1F0 − a447) * a444) / a448`），要滚就调 `0x1B14`。
 */
export const INFOIT_THUMB_Y_LOCAL_ID: number = 0x3f6;

/**
 * **page-step 方向**（`0x7EA`）。写点 = 滚轮（`:212` `read-mouse-wheel`）/ 摇杆（`:451` `mov 1`、`:463` `sub 0 1`）；
 * 消费 = `0x1B14`（`:475-481`：`7eb = (7ea > 0) ? −1 : +1`）。
 *
 * ★ **极性（实测，2026-12-06）**：`7EA <= 0` ⇒ `a444 += 1`；`7EA > 0` ⇒ `a444 −= 1`。
 *   两次 run：写 `1` ⇒ `first` 从 159 变 **158**；写 `0` ⇒ 变 **160**。
 *   ⚠ 与"1 = 向下/进一"的直觉相反（滚轮那一路的符号约定与这里不同）⇒ 要"进一行"就写 **0**。
 * ★ 插件复用它来"精确滚到第 N 行"：`edit.local.set(a444, N−1)` → `edit.local.set(7EA, 0)` →
 *   `callGuest 0x1B14`（它自己重算 `3f6` 并重画列表 / 滚动条 / 选中条）。
 */
export const INFOIT_SCROLL_STEP_LOCAL_ID: number = 0x7ea;

/**
 * **选中物品 id**（`0xB3F6`）。int local 槽号。
 *
 * ★ 语义与读写点（`dist/views/data/INFOIT.BIN.txt`）：
 *   · 进屏 / 重置清 0：`:50` `mov (local-int b3f6) 0`；
 *   · **唯一写点 = 点列表行**：`0x2104` 段 `:570-573`（`行号 = a444 + (7e0 − 0xB)` → `lookup-array-2d 273c`
 *     → `mov (local-int b3f6) (local-ptr 0)`）；行分派发生在**左键抬起**（`:201-206` 的 `7d9 & 1 == 0`
 *     分支），所以点完要等回落之后的 `jmp` 才读得到；
 *   · 读点：选中条 `0x753C`（`:1486` 用 `b3f6` 比 `273C` 的行）与左详情 `0x7BFC`
 *     （`:1555` `a44e = b3f6` → `0x2CFC` 画左面板）。★ 点击分派**只调 `0x753C`**（`:574`），
 *     `0x7BFC` 只在 hover 变化 / 键转移时被调（`:158-172`）⇒ 点完行**左详情不会自己刷新**，
 *     要补一次 `callGuest 0x7BFC`。
 *   · 滚动条拖动**不写**它（`:579-584` 只动 `a449` / `a44b`）⇒ 滚动不会改选中。
 *
 * 怎么查（只读）：
 *   Select-String -Path dist/views/data/INFOIT.BIN.txt -Pattern 'b3f6'
 */
export const INFOIT_SELECTED_LOCAL_ID: number = 0xb3f6;
