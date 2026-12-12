// scripts/plugins/lib/scene/INFO.ts —— INFO / INFOIT 界面坐标的**唯一**真源（2026-12-05）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
//   `input.click(x,y)` 收的就是这个参考系里的点，宿主负责映射到 guest。
// ★ 只登记有来源的点（`dist/views/data/INFO.BIN.txt` / `INFOIT.BIN.txt` 的框表 + 基准平面 +
//   网格算术，2026-12-05 只读普查）。⚠ 这些点**没有一次 run 读数** ⇒ 它们只是**静态候选坐标**，
//   ⛔ 不要当成"已验证的门"；转正判据（门命中 / 动作被消费 / 负对照）见
//   `docs/03-emulator/scripts/INFO.md` 与 `INFOIT.md` 的 §待核。
// ★ 本文件只放坐标（十进制）；脚本内位置 / guest global 的数字字面量在
//   `../positions/INFO.ts` / `../globals/*.ts`，⛔ 这里不写十六进制字面量
//   （守卫 `tools/test/script-map.test.mjs`）。INFOIT 的 tab / 滚动都是 guest **local**
//   （当前 tab / 滚动首行是 INFOIT 的 local，在 `lib/engine/globals/*` 里**没有**对应常量，也不该有：
//   插件只能 `tick.local.int` 读）。

/**
 * FELLOW 左菜单「情报」：点它 ⇒ FELLOW 写 `global f801a = 1`（菜单码）+ 退出 FELLOW
 * ⇒ `MENU.BIN` 的 `menu-dispatch` 重分派 ⇒ 调起 `INFO.BIN`。
 *
 * 命中项是左菜单第 2 项（菜单码表里那一条的码 = 1 = 情报）：框 `[0, 154, 0, 32]`、基准 `(26, 93)`
 * ⇒ 屏上 **26..180 × 93..125**（闭区间），`(100,110)` 在带内。
 * ★ 这条**要求菜单覆盖层开着**（`FELLOW_MENU_OPEN_GLOBAL_ID != 0`）：菜单关时 FELLOW 的
 *   hittest 只有 66 项，`(100,110)` 不命中任何框。⛔ 不是"任何存档下都能点"。
 */
export const INFO_ENTRY_FROM_FELLOW = { x: 100, y: 110 } as const;

/**
 * ROOM 的「情報」项（hittest 的 0 基下标 4）：框 `[0, 271, 0, 76]`、基准 `(875, 523)`
 * ⇒ 屏上 **875..1146 × 523..599**（闭区间），`(950,560)` 在带内 ⇒ 调起 `INFO.BIN`。
 * ★ 与 FELLOW 的路径是**同一个脚本入口**，但 ROOM 这条没有 `f801a`、没有参数通道；
 *   因此"返回目的地"只能是帧链（`INFO` 的 `exit` 回 ROOM）。
 */
export const INFO_ENTRY_FROM_ROOM = { x: 950, y: 560 } as const;

/**
 * TITLE 的「ROOM / 资料」按钮（hittest 的 0 基下标 2）：框 `[0, 0x9C, 0, 0x9C]`（**0x9C = 156**，闭区间）、
 * 基准 `(869, 485)` ⇒ 屏上 **869..1025 × 485..641**（闭区间），`(945,565)` 在带内 ⇒ 进 `ROOM.BIN`。
 * ⚠ 这是 ROOM 的入口（不是 INFO 的），放在本文件只为让"TITLE → ROOM → INFO"这条链的坐标同源；
 *   `TITLE.BIN` / `ROOM.BIN` 的二进制不在 `dist/install/`，坐标来自视图 `label` 网格算术（待 run）。
 */
export const TITLE_ROOM = { x: 945, y: 565 } as const;

/**
 * INFO 的**道具行第 4 行**：框 `[0, 407, 0, 56]`、基准 `(804, 144+56k)`
 * ⇒ 屏上 x 804..1211、y `[144+56k, 200+56k)`；`(850,340)` 落在 k = 3（第 4 行，y 312..368）。
 * 点它 ⇒ `INFO` 写 `global 708001 = 3` 并 `call-script` 起 **`INFOIT.BIN`** 子帧。
 */
export const INFO_ITEM_ROW = { x: 850, y: 340 } as const;

/**
 * 右下「戻る」的**命中点**（INFO 与 INFOIT 共用同一矩形；热区 [1210,1270)×[651,711)）：
 *   · 框 `[0, 59, 0, 59]`、基准 `(1210, 651)` ⇒ 闭区间 1210..1269 × 651..710；
 *   · 绘制是 `(1203, 644)` 起、尺寸 73×73 的贴图 ⇒ 命中框 = 贴图每边内缩 7 px；
 *   · 取中心 `(1240, 681)`（半开区间 [1210,1270)×[651,711) 的中心）。
 * 点它 ⇒ `INFO` 的 `local 2 = 1` ⇒ 主轮询退出 ⇒ `exit` 回**父帧**（`INFOIT` 同形：回 `INFO`）。
 * ⚠ 旧口径 `(1204,650)` 落在本框**之外**（x 差 6、y 差 1）⇒ 点不中；⛔ 不要拿它当"戻る"。
 */
export const INFO_BACK = { x: 1240, y: 681 } as const;

/** `INFOIT.BIN` 的右下「戻る」：与 `INFO_BACK` **同一矩形**（[1210,1270)×[651,711)，取中心）。 */
export const INFOIT_BACK = { x: 1240, y: 681 } as const;

/**
 * `INFOIT.BIN` 顶部 8 个 tab 的点击中心（`y = 71`）。
 *
 * 每个 tab 的框是 `[0, 59, 0, 28]`、基准 `(733 + 59T, 53)`（T = 0..6）；
 * **第 8 个（T=7）基准是视图里的 `0x47A` = 1142**（`INFOIT.BIN.txt:36`；比 `733+59×7` 少 4 px），
 * 中心 = 1142 + 29 = **1171**。前 7 个 x = 733+59T+29；最后一个是 1171，⛔ 不要用公式外推成 1175。
 * ⇒ 屏上 x `[733+59T, 792+59T]`、y 53..81；下面的 8 个 x 是各格中心。
 * ★ 当前选中的 tab 热区会**加高**（y 43..81），但点击中心 71 在两个带内都成立。
 * ★ 点 tab 是**同脚本重画**（不换脚本）；它还会把列表滚动清 0 —— 但**必须点击**，
 *   因为当前 tab / 滚动是 guest local，插件没有 local 写口（见文件头）。
 * ★ 顺序 = `INFOIT.BIN` 的 tab 下标 0..7（与用户给的 760 / 820 / 880 / 940 / 1000 / 1060 / 1120 / 1170 一一对应）。
 */
export const INFOIT_TABS = [
    { x: 762, y: 71 },
    { x: 821, y: 71 },
    { x: 880, y: 71 },
    { x: 939, y: 71 },
    { x: 998, y: 71 },
    { x: 1057, y: 71 },
    { x: 1116, y: 71 },
    { x: 1171, y: 71 },
] as const;

/**
 * `INFOIT.BIN` 列表**第 0 行的上沿 y**（`dist/views/data/INFOIT.BIN.txt:39` 的热区表首项 `0x74` = 116）。
 * 第 `off` 行（页内 0-based）的中心 y = `INFOIT_ROW_Y0 + INFOIT_ROW_H*off + INFOIT_ROW_H/2`。
 * ★ 行**画**在 `0x78 + 0x1C*off`（`:1413-1414` 的 `7f4`），**热区**在 `0x74 + 0x1C*off`（`:39` 的
 *   `[74 90 ac …]`）⇒ 点行用**热区**起点 + 半个行高 = 行中心（`0x74 + 0x0E` = 130），它同时落在
 *   两者的带内（热区 `116..144`、绘制 `120..148`）。
 */
export const INFOIT_ROW_Y0 = 116;

/** `INFOIT.BIN` 列表**行高**（视图 `0x1C` = 28；行热区框 `[0,0x197,0,0x1C]`，见 `:18`）。 */
export const INFOIT_ROW_H = 28;

/**
 * `INFOIT.BIN` 列表行的**点击 x**（1280×720 参考系）。
 *
 * 行热区半开区间 `x ∈ [0x324, 0x4BB)` = **[804, 1211)**（`INFOIT.BIN.txt:18` 的框 `[0,0x197,…]` +
 * 基准 `0x324`，`:167-169`）：1000 在带内、且离两侧边界都远（不碰左边的详情面板与右边的滚动条）。
 * ⚠ `i12e` 的命中只在**鼠标位置变化**时重算（`:105-108`）⇒ 点之前必须先把光标移到同一行
 * （`input.click` 自带 move，但 hover 下标在**按下**那一拍才读到，见 `INFOIT.md` §待核）。
 */
export const INFOIT_LIST_CLICK_X = 1000;
