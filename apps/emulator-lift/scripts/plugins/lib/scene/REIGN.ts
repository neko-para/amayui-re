// scripts/plugins/lib/scene/REIGN.ts —— REIGN 界面按钮坐标的**唯一**真源（2026-11-29 · 2026-12-05 扩）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
// ★ 只登记**有来源**的点（读数 / 静态普查 + 复现命令），⛔ 不按"看起来对称"补：
//   · `configMove` = 右下角「配置&移動」（读数 = SAVE17 载入后逐点截图，见
//     `docs/03-emulator/perf-reign-move.md` 的「路径与坐标」）；点它是"进入配置&移动模式"的那一下，
//     之后点地图上的建筑才会弹 `PLANTMENU.BIN` 的 移動/保管/キャンセル。
//   · `bottomButtons` = 最下面那排**固定 UI**（按钮 6/7/8）的命中框。**不随相机移动**：
//     框表与两个基准平面是脚本入口写死的常量表，hittest 用的就是裸屏幕坐标
//     （机制 / 逐项读数 / 算术见 `docs/03-emulator/scripts/REIGN.md` §输入点）。
//     ⚠ 现状=**静态普查**（`dist/views/data/REIGN.BIN.txt:80-90` + §1.3 的算术），
//       **未过 run 判据** ⇒ 只登记为坐标真源，不声称"已实测命中"。
// ⛔ **不登记** `PLANTMENU.BIN` 里"移動"的坐标：那个菜单跟着建筑出现，位置是动态的
//   （用户口径 2026-11-29：不需要记录）。消费者用自己那次的实测点。
export const REIGN_BUTTONS = {
    /** 配置&移動（右下角）—— 进入"配置&移动"模式。 */
    configMove: { x: 1200, y: 600 },
} as const;

/**
 * 最下面那排**固定 UI** 的命中框（`REIGN.BIN` 的 hittest `i12e` 用的就是这张表）。
 *
 * 框表 = `local cc/d0/…/ec`（9 项，每项 `[left,right,top,bottom]`，**相对基准**）；
 * 横基准 = `local 4`、纵基准 = `local 68`、项数 = `local 25c`。`(1125,680)` 命中 `studio`：
 * `dx = 1125 − 1090 = 35 ∈ [0,0x4f]`、`dy = 680 − 651 = 29 ∈ [0,0x3b]`。
 *
 * ★ 几何口径：普查给的屏幕覆盖是**闭区间** `x[1090,1169] × y[651,710]`（宽 79 / 高 59 含端点）
 *   ⇒ 这里按**半开区间**写成 `w: 80` / `h: 60`（`[x, x+w)` = `[1090,1170)`）。两种写法指同一块像素。
 * ⚠ `25c` 现场可能是 `4`（纯地图漫游）⇒ 底排不画、这三个也不可命中；门用法见 `REIGN.md` §待核。
 */
export const REIGN_BOTTOM_BUTTONS = {
    /** 按钮 6：ALLMAP（`REIGN.BIN.txt:84` 的框 `e4`；点它写 `global 0 = 2`）。 */
    allmap: { index: 6, rect: { x: 1190, y: 651, w: 80, h: 60 } },
    /** 按钮 7：STUDIO / 工房（`REIGN.BIN.txt:85` 的框 `e8`；点它写 `global 0 = 7` ⇒ STUDIO ⇒ ALCHEMY）。 */
    studio: { index: 7, rect: { x: 1090, y: 651, w: 80, h: 60 } },
    /** 按钮 8：SELFORT（`REIGN.BIN.txt:86` 的框 `ec`；点它 `call-script 5184`）。 */
    selfort: { index: 8, rect: { x: 990, y: 651, w: 80, h: 60 } },
} as const;
