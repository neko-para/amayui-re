// scripts/plugins/lib/engine/globals/alchemy.ts —— ALCHEMY 的 guest global id（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

// ===========================================================================
// ALCHEMY：右侧面板的两个 id 槽 + 配方表（int global）
// ===========================================================================
//
// ★ 2026-12-05 更正（用户两条口径 + 两份只读普查；裁决与读数见 `docs/03-emulator/scripts/ALCHEMY.md`）：
//   ① **`0x703e2e` 是施設 id，不是物品 id**。`ALCHEMY.BIN.txt:3161` 的 `jcc` 只在
//      `6ba756[row] == 2`（施設配方行）时落到 `:3163` `mov (global-int 703e2e) …`；消费它的是
//      **施設 footprint 预览** `label_0000f02c` @ `pos 0xF02C`（值门 `:3276`：`== 0` ⇒ 整段不画）。
//      名字表是 `0x1F5BA`（`DRAWPLANTTIP.BIN.txt:35` 用它查名）—— **不是**物品名表 `0x18E40`。
//   ② **`0x546e03` 是物品 id**：tab 0 且 `6ba756[row] != 2` 时 = `6bab3e[row]`（`:3167-3168`）；
//      tab≠0 时 = 列表元素（tab 0 时是物品 id；tab≠0 时是列表元素）。消费者 = `f02c` 的
//      **物品 tooltip** 分支（`:3241`）与 **tab≠0 的 `d0f4` 分支**（`:3033`/`:3054`/`:3060`）。
//      ⚠ tab 0 的**材料面板 `d0f4` 读的是 `b7f1`**（`:2893`/`:2941`），⛔ 不读本槽。
//   ③ 右侧是**两个**绘制：材料面板 `d0f4`（配方材料）≠ 施設预览 `f02c`（占地 footprint，不是配方树）。
//   · `:3156-3174` 的分叉（tab 0）：`6ba756[row]`（类型表）→ `==2` 写 `703e2e`、否则写 `546e03`；
//     两条查的是**同一张**成品表 `6bab3e[row]`。`:3174` 在 tab≠0 时把 `546e03` 写成**列表元素**
//     （`b7f6`；tab 0 时本槽是 `6bab3e[b7f1]` = 物品 id）。
//   · `label_0000efb0`（`:3226`）每次进 hover 分派都先清这两个槽 ⇒ 「显示 / 隐藏」只能**按值判**
//     （`== 0`），没有专属位置块。
//
// 首配方（hover `(370,205)`）的 run 读数（2026-12-05，SAVE17 → REIGN → ALCHEMY）：`b7f1=6`、
//   `6ba756[6]=1` ⇒ 走 `:3168`：**`703e2e` 保持 0、`546e03=0x33`**（= 城砦拡建圖紙Ⅰ）。
//   ⇒ 消费方**先读物品 id，为 0 再读施設 id**（`readAlchemyItemId` / `readAlchemyFacilityId`）。
//
// ⚠ 旧名（2026-12-05 前）`ALCHEMY_PRODUCT_ITEM_GLOBAL_ID` / `ALCHEMY_HOVER_ITEM_GLOBAL_ID` 已**作废**：
//   它们把 `703e2e` 叫成"配方树物品 id"、把 `546e03` 叫成"另一条分支"，正是上面①纠正的混用。
//
// ---- 配方表（ALINIT 启动期灌入；行 **1-based**、row 0 恒空、有效行有空洞）--------------------
//
// 逐数证据（`dist/views/data/ALINIT.BIN.txt`；提取步骤见 `ALCHEMY.md` §配方提取）：
//   · `:69` `6ba75c = 1`（row 6 = `6ba756 + 6`）、`:70` `6bab44 = 0x33`；
//   · `:76` `6c0cfe = 0x26f`、`:77` `6c1c9e = 1`、`:78` `6c0cff = 0x220`、`:79` `6c1c9f = 1`；
//   · 读侧：`ALCHEMY.BIN.txt:3159` 类型表、`:3162` 成品表、`:2893` / `:2941` 材料 id / 必要数；
//   · 行 1 落在 `+1`（`ALINIT.BIN.txt:6-7`）⇒ **row 0 永远不写**；材料槽宽 4，实际最多 3 个。

/** ALCHEMY 的**施設 id**（int global；`0` = 不画施設预览）。 */
export const ALCHEMY_FACILITY_ID_GLOBAL_ID: number = 0x703e2e;

/**
 * ALCHEMY 的**物品 id**（int global；`0` = 不画物品 tooltip）。
 *
 * ⚠ tab 0 的**材料面板 `d0f4` 读的是 `b7f1`**（`:2893`/`:2941`），⛔ 不是本槽；本槽的消费者 =
 *   `f02c` 的物品 tooltip（`:3241`）+ tab≠0 的 `d0f4` 分支（`:3033`/`:3054`/`:3060`）。
 */
export const ALCHEMY_ITEM_ID_GLOBAL_ID: number = 0x546e03;

/** 配方**类型**表（int global 数组；`1` = 物品配方、`2` = 施設配方）。 */
export const ALCHEMY_RECIPE_TYPE_GLOBAL_ID: number = 0x6ba756;

/** 配方**成品 id** 表（int global 数组；按 `ALCHEMY_RECIPE_TYPE_GLOBAL_ID[row]` 解释成物品 / 施設 id）。 */
export const ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID: number = 0x6bab3e;

/** 配方**材料 id** 表（int global 数组；`4` 槽/行 ⇒ `base + row*4 + k`）。 */
export const ALCHEMY_RECIPE_MATERIAL_GLOBAL_ID: number = 0x6c0ce6;

/** 配方**材料必要数**表（int global 数组；与材料 id 表同形、同下标）。 */
export const ALCHEMY_RECIPE_COUNT_GLOBAL_ID: number = 0x6c1c86;

/**
 * **持有数**池（int global 数组，**按 item id 索引**）：`8cebb[itemId]` = 该物品当前持有个数。
 *
 * 读侧（材料面板 `label_0000d0f4` @ `pos 0xD0F4` 的「所持」列；`dist/views/data/ALCHEMY.BIN.txt`）：
 *   · `:2943` / `:2953` `lookup-array (local-ptr 3) (global-int 8cebb) (local-int b7ed)`（`b7ed` = 材料 id）；
 *   · `:2944` / `:2954` 再读 `lookup-array (local-ptr 1) (local-int 10b2b) (local-int b7ed)` 并 `sub`
 *     ⇒ `:2956` `i205 … 141 …` 把差画成「所持」；
 *   · `:2947` `lt … (local-ptr 0)`（差 < 必要数）⇒ `:2949-2950` 把颜色改成 `ff3030`（红）。
 * 写侧（`ADDSTOCK.BIN.txt`）：`:6-8` 是**读 + 封顶检查**（`add` 出候选值、`gr … 63` 判上限），
 *   **真写点**在 `:57-58`（`mov (local-ptr 1) 63`，封顶写回）与 `:65-67`（`add (local-ptr 1)
 *   (local-ptr 0) (global-int 546e04)`，累加写回）——`lookup-array` 返回**地址** ⇒ 对指针赋值即写池。
 *   ⇒ 池宽 `0xFA0`（= 4000 格；`FIELD.BIN.txt:12202` 的 `memcpy (global-int 8cebb) … fa0` 同宽）。
 *
 * ⚠ 面板的「所持」是 `8cebb[matId] − 10b2b[matId]`，但 **`10b2b` 在本脚本里恒 0**：
 *   `ALCHEMY.BIN.txt:2160` 只有 `fill-zero (local-int 10b2b) fa0`，全脚本没有一处写它。
 *   ⇒ 插件读 `8cebb[matId]` 就是面板那个数（⚠ `10b2b` 是 **local**，插件读不到 ⇒ ⛔ 不要假装减过它）。
 */
export const ALCHEMY_STOCK_GLOBAL_ID: number = 0x8cebb;

/** 配方行号下界（**1-based**；row 0 恒空，见上面的表布局）。 */
export const ALCHEMY_RECIPE_ROW_MIN: number = 1;

/** 配方行号上界（`0x3e7` = 999；表容量 1000 行）。 */
export const ALCHEMY_RECIPE_ROW_MAX: number = 0x3e7;
