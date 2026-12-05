// scripts/plugins/lib/scene/ALCHEMY.ts —— ALCHEMY 界面坐标的**唯一**真源（2026-12-05）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
// ★ 只登记有来源的点（读数 / 用户口径），⛔ 不按"看起来对称"补：
//   · `workshopPoint` = SAVE17 载入 REIGN 后点它 ⇒ 选中**工坊建筑**（那是**地图格**，不是 UI 按钮）
//     ⇒ 脚本写 `global 0 = 7` ⇒ SYSTEM4 换屏 ⇒ STUDIO ⇒ ALCHEMY。机制见
//     `docs/03-emulator/scripts/ALCHEMY.md` §身份。
//   · `firstRecipe` = 主列表**当页第 0 行**的命中框（ALCHEMY 的鼠标回调命中测试；行高 / 行 y 起点
//     的读数见 `ALCHEMY.md` §输入点）。⚠ 它只证明"页内第 0 行"，不证明"列表全局第 1 条"
//     （页号由 `local b7e0` 决定；换页后同一坐标是另一条）。
//   · `debugLayer` = 本轮调试 layer 的框（用户口径：在右侧配方展示区画一层，填读到的成品物品 id）。
//   · `recipeTreePanel` = ALCHEMY 自己画的**配方树框**（静态普查读数）。`debugLayer` 只与它重合；
//     右侧另有材料面板（不是本 layer 的目标）。
//   · `hoverAway` = hover 离开点（**本路由选点**：列表外；引擎没有 leave 边沿，未命中才清选择）。
// ⛔ 本文件不写位置 / global 的数字字面量（真源在 `../script-positions.ts` / `../guest-globals.ts`）。

/** 工坊建筑的地图格（SAVE17 · REIGN）：点它 ⇒ 工坊 ⇒ `global 0 = 7` ⇒ STUDIO ⇒ ALCHEMY。 */
export const ALCHEMY_WORKSHOP_POINT = { x: 1125, y: 680 } as const;

/** 主列表当页第 0 行的命中框（hover 一条配方；成品物品 id 由脚本写进 global）。 */
export const ALCHEMY_FIRST_RECIPE = { x: 370, y: 205 } as const;

/** 调试 layer 的框（右侧配方展示区；`render` 只画在窗口档）。 */
export const ALCHEMY_DEBUG_LAYER = { x: 840, y: 260, w: 380, h: 180 } as const;

/** hover 离开点（移走后脚本对列表行做未命中 ⇒ 面板收起）。 */
export const ALCHEMY_HOVER_AWAY = { x: 640, y: 650 } as const;

/** ALCHEMY 自己画的**配方树框**（静态普查读数；不是调试 layer）。 */
export const ALCHEMY_RECIPE_TREE_PANEL = { x: 886, y: 292, w: 316, h: 165 } as const;
