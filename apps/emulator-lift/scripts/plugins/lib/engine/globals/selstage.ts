// scripts/plugins/lib/engine/globals/selstage.ts —— SELSTAGE 过滤链的 guest global id / 位 / 行宽（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

// ===========================================================================
// SELSTAGE：单位列表（出現ユニット）的**过滤链输入**（`label_000036D0`，`SELSTAGE.BIN.txt:864-1012`）
// ===========================================================================
//
// ★ 用途：给定单位 id，判「当前存档 / 当前安装下，这张图的出現ユニット列表里**会不会出现**它」。
//   数据本体是 `SETSTAGE`（+ 它调起的 `STINIT`）写出的「每图驻留」表；过滤链是 `SELSTAGE` 的
//   `label_000036D0(slot)`（入参 = 单位槽号 `519afa`，1..29）。
// ★ 判据逐条（**以视图原文为准**；`.tmp/allmap/verify-ulgar.md` §4 有 run 读数对照）：
//   A `14DD40[slot] > 0`（空槽直接排除）
//   B `529CCC[uid] != 0 && 54524C[uid] == 0`（uid = `14DD40[slot]`）
//   C `(14DCC8[slot] & (1 << A9BB)) == 1`（`A9BB` 是**位号**，不是位掩码）
//   D `(14DCE6[slot] & (1 << BA08[map])) == 0`（`BA08` 是**逐地图的位号表**）
//   E **否决**当 `(14DCE6[slot] & 4) == 4` **且** `DF364[map][slot] > 0`
//   F `14DE6C[slot][k] > 0`（k=0..6）⇒ 要求 `13D7[v-1] == 1`
//   G `14DF3E[slot][k] > 0`（k=0..4）⇒ 要求 `13D7[v-1] != 1`
//   ⇒ 全过 = `406 = 1` = 该单位进 `local 7A19`（出现在列表里）。
// ⚠ D 与 E 读的是**同一张** `14DCE6[slot]`（D 取 `BA08[map]` 位、E 固定 bit2）；F 是 `== 1`、
//   G 是 `!= 1`（两者方向相反 —— 抄错方向会让排除 / 通过整片反过来）。
// ⚠ 这些表由 `SETSTAGE` 用 `fill-zero` 清 + `STINIT` 逐图块填 ⇒ **必须先 `SETSTAGE`（b222 = 目标图）**
//   再读；直接读上一张图的残值会得到看似合理的错答案。

/** 单位槽号范围（`label_000036D0` 的调用循环 `519afa = 1..0x1D`；0 号不用）。 */
export const SELSTAGE_UNIT_SLOT_FIRST: number = 1;
export const SELSTAGE_UNIT_SLOT_LAST: number = 29;

/** `14DD40[slot]` = 该槽的单位 id（0 = 空槽）。★ 也是 `STINIT` 逐图块 `mov (global-int 14dd41..14dd5d)` 的目标。 */
export const SELSTAGE_UNIT_SLOT_GLOBAL_ID: number = 0x14dd40;

/**
 * `14DD22[slot]` = 单位槽的伴随 1（`STINIT` 里少数地图块写 `14DD23 = 1`）；本轮只当**读数旁证**
 * （`14DD23` = slot 1），⛔ 不参与 `label_000036D0` 的过滤。
 */
export const SELSTAGE_UNIT_SPAWN_GLOBAL_ID: number = 0x14dd22;

/** C 条：`14DCC8[slot]` 是位掩码，检查的位号 = `A9BB`（int global，值本身是 0..31）。 */
export const SELSTAGE_UNIT_A_MASK_GLOBAL_ID: number = 0x14dcc8;
export const SELSTAGE_UNIT_A_BIT_GLOBAL_ID: number = 0xa9bb;

/** D / E 条：`14DCE6[slot]`（D 用 `BA08[map]` 位号；E 固定 bit2）。 */
export const SELSTAGE_UNIT_D_MASK_GLOBAL_ID: number = 0x14dce6;
export const SELSTAGE_UNIT_D_BIT_TABLE_GLOBAL_ID: number = 0xba08;

/** E 条：`DF364[map][slot]`（行宽 = 视图里的 `1e` = **0x1e = 30** dword/行）。 */
export const SELSTAGE_UNIT_E_TABLE_GLOBAL_ID: number = 0xdf364;
export const SELSTAGE_UNIT_E_ROW_WIDTH: number = 0x1e;

/** F 条：`14DE6C[slot][k]`（k=0..6，行宽 7；值 > 0 ⇒ `13D7[v-1] == 1`）。 */
export const SELSTAGE_UNIT_F_TABLE_GLOBAL_ID: number = 0x14de6c;
export const SELSTAGE_UNIT_F_ROW_WIDTH: number = 7;

/** G 条：`14DF3E[slot][k]`（k=0..4，行宽 5；值 > 0 ⇒ `13D7[v-1] != 1`）。 */
export const SELSTAGE_UNIT_G_TABLE_GLOBAL_ID: number = 0x14df3e;
export const SELSTAGE_UNIT_G_ROW_WIDTH: number = 5;

/** B 条：`529CCC[uid]` 必须 **!= 0**。 */
export const SELSTAGE_UNIT_B_REQUIRED_GLOBAL_ID: number = 0x529ccc;
/** B 条：`54524C[uid]` 必须 **== 0**。 */
export const SELSTAGE_UNIT_B_BLOCKED_GLOBAL_ID: number = 0x54524c;

/**
 * 「已取得 / 已达成」旗数组（int global，**按 `id − 1` 索引**）：`13D7[v-1] == 1` = 该 id 的旗已置。
 *
 * 消费方两处（同一张表）：
 *   · `SELSTAGE label_000036D0` 的 F / G 条（单位过滤；`14DE6C` 要求 `== 1`、`14DF3E` 要求 `!= 1`）；
 *   · `SELSTAGE label_0000256C` 的掉落条件支（`13D7[c−1]`，见 `.tmp/allmap/static.md` §3.2）。
 * ⚠ `v` 是 1-based 的**旗 id**（`v > 0` 才查）；`v == 0` 表示该格没有条件。
 */
export const GOT_FLAG_GLOBAL_ID: number = 0x13d7;
