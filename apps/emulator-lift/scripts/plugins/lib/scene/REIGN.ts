// scripts/plugins/lib/scene/REIGN.ts —— REIGN 界面按钮坐标的**唯一**真源（2026-11-29）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
// ★ 只登记**已实测**的点（读数 = SAVE17 载入后逐点截图，见
//   `docs/03-emulator/perf-reign-move.md` 的「路径与坐标」）：
//   `configMove` = 右下角「配置&移動」。点它是"进入配置&移动模式"的那一下；
//   之后点地图上的建筑才会弹 `PLANTMENU.BIN` 的 移動/保管/キャンセル。
// ⛔ **不登记** `PLANTMENU.BIN` 里"移動"的坐标：那个菜单跟着建筑出现，位置是动态的
//   （用户口径 2026-11-29：不需要记录）。消费者用自己那次的实测点，⛔ 不要按"看起来对称"补。
export const REIGN_BUTTONS = {
    /** 配置&移動（右下角）—— 进入"配置&移动"模式。 */
    configMove: { x: 1200, y: 600 },
} as const;
