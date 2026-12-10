// scripts/plugins/lib/scene/TITLE.ts —— TITLE 界面按钮坐标的**唯一**真源（v2 布局，2026-11-28）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
//   `input.click(x,y)` 收的就是这个参考系里的点，宿主负责映射到 guest。
// ★ **未取证的按钮不编**：只登记已经有实测读数的三个按钮（读数出处见各自的注释）；
//   其余按钮（Continue / Extra / Config …）留待核 —— ⛔ 不要按"看起来对称"补坐标。
//   ⇒ 消费方（`lib/save.ts` / `routes/quit-at-title.ts`）从这里取，⛔ 不再各写一份字面量：
//     坐标有两份时，改一处另一处会静默点到旧位置（点不中 ⇒ 门超时，没有任何"坐标错"的症状）。
export const TITLE_BUTTONS = {
    /** GameStart（"最初から"）—— 1280×720 参考系。 */
    gameStart: { x: 1186, y: 373 },
    /** Load（LoadData 入口）—— `lib/save.ts` 的载入链第一跳。 */
    load:      { x: 1070, y: 480 },
    /** Quit —— `routes/quit-at-title.ts` 的 e2e 退出点（guest 自己的退出路径）。 */
    quit:      { x: 1180, y: 640 },
} as const;
