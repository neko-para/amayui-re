// scripts/plugins/lib/scene/ALCHEMY.ts —— ALCHEMY 界面坐标的**唯一**真源（2026-12-05）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
// ★ 只登记有来源的点（读数 / 普查），⛔ 不按"看起来对称"补：
//   · `workshopPoint` = REIGN **最下面那排固定 UI 的按钮 7（STUDIO / 工房）**。它是**固定 UI**，
//     **不随相机移动**（hittest `i12e` 用的是裸屏幕坐标 + 脚本入口写死的框表），⛔ **不是地图格**。
//     点它 ⇒ 脚本写 `global 0 = 7` ⇒ SYSTEM4 换屏 ⇒ STUDIO ⇒ ALCHEMY
//     （机制 / 按钮几何 / `(1125,680)` 命中 7 的算术见 `docs/03-emulator/scripts/REIGN.md` §输入点）。
//   · `firstRecipe` = 主列表**当页第 0 行**的命中框（ALCHEMY 的鼠标回调命中测试；行高 / 行 y 起点
//     的读数见 `ALCHEMY.md` §输入点）。⚠ 它只证明"页内第 0 行"，不证明"列表全局第 1 条"
//     （页号由 `local b7e0` 决定；换页后同一坐标是另一条）。
//   · `debugLayer` = 本轮调试 layer 的框（用户口径：在右侧画一层，填读到的成品 id / 行号 / 材料）。
//     它与 ALCHEMY 自己画的两个右侧块**都不是同一个东西**（见下两条）。
//   · `materialPanel` / `facilityPreview` = ALCHEMY **自己画**的两个右侧块（静态普查读数）：
//     材料面板 `d0f4` `(830,46) 411×200`（配方材料）与施設 footprint 预览 `f02c` `(886,292) 316×165`
//     （**不是配方树**）。见 `ALCHEMY.md` §输入点。
//   · `hoverAway` = hover 离开点（**本路由选点**：列表外；引擎没有 leave 边沿，未命中才清选择）。
// ⛔ 本文件不写位置 / global 的数字字面量（真源在 `../script-positions.ts` / `../guest-globals.ts`）。

/** REIGN 固定 UI 底排**按钮 7（STUDIO）**：点它 ⇒ `global 0 = 7` ⇒ STUDIO ⇒ ALCHEMY。**不是地图格。** */
export const ALCHEMY_WORKSHOP_POINT = { x: 1125, y: 680 } as const;

/** 主列表当页第 0 行的命中框（hover 一条配方；成品物品 id 由脚本写进 global）。 */
export const ALCHEMY_FIRST_RECIPE = { x: 370, y: 205 } as const;

/** 调试 layer 的框（右侧；`render` 只画在窗口档；**不是** ALCHEMY 自己的面板）。 */
export const ALCHEMY_DEBUG_LAYER = { x: 840, y: 260, w: 380, h: 180 } as const;

/** hover 离开点（移走后脚本对列表行做未命中 ⇒ 面板收起）。 */
export const ALCHEMY_HOVER_AWAY = { x: 640, y: 650 } as const;

/**
 * ALCHEMY 的**材料面板**（`label_0000d0f4` @ `pos 0xD0F4`；tab 0 的矩形，画 3 个材料槽）。
 * ★ 用途 = **文档 / 后续消费者的坐标真源**（当前无运行期消费：本路由的 layer 是独立覆盖层，
 *   不读也不画 ALCHEMY 自己的面板）。
 */
export const ALCHEMY_MATERIAL_PANEL = { x: 830, y: 46, w: 411, h: 200 } as const;

/**
 * ALCHEMY 的**施設 footprint 预览**（`label_0000f02c` @ `pos 0xF02C`；菱形格 = 占地 W×H）。
 * ⛔ **不是配方树**：配方材料在 `d0f4` 的材料面板里。
 * ★ 用途 = **文档 / 后续消费者的坐标真源**（当前无运行期消费）。
 */
export const ALCHEMY_FACILITY_PREVIEW_PANEL = { x: 886, y: 292, w: 316, h: 165 } as const;
