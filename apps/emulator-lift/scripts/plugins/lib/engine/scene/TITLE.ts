// scripts/plugins/lib/scene/TITLE.ts —— TITLE 界面按钮坐标的**唯一**真源（v2 布局，2026-11-28）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
//   `input.click(x,y)` 收的就是这个参考系里的点，宿主负责映射到 guest。
// ★ **未取证的按钮不编**：只登记有实测读数 / 已跑通验证的按钮（读数出处见各自的注释）；
//   `option` 是"形状推断 + 2026-12-13 run 验证"（点它 ⇒ CONFIG.BIN），其余按钮
//   （Continue / Extra …）留待核 —— ⛔ 不要按"看起来对称"补坐标。
//   ⇒ 消费方（`lib/save.ts` / `routes/quit-at-title.ts` / `routes/scenario-title-option.ts`）
//     从这里取，⛔ 不再各写一份字面量：坐标有两份时，改一处另一处会静默点到旧位置
//     （点不中 ⇒ 门超时，没有任何"坐标错"的症状）。
export const TITLE_BUTTONS = {
    /** GameStart（"最初から"）—— 1280×720 参考系。 */
    gameStart: { x: 1186, y: 373 },
    /** Load（LoadData 入口）—— `lib/save.ts` 的载入链第一跳。 */
    load:      { x: 1070, y: 480 },
    /**
     * OPTION / Config（"設定"）—— TITLE 的 **5 个 156×156 命中矩形里 0 基下标 3** 的那个
     * （左上角 729,543；中心 = 左上角 + 78,+78 ⇒ 807,621）。
     * ★ 来源 = **形状推断**（`docs/03-emulator/scripts/TITLE.md` 的 5 矩形：横基准第 4 项 729、
     *   纵基准第 4 项 543、框 156×156），**不是**按对称猜的；2026-12-13 用
     *   `routes/scenario-title-option.ts` 跑通验证：点它 ⇒ `CONFIG.BIN` → `CONFIG1.BIN` 输入环。
     *   框在屏上 = 729..885 × 543..699（闭区间）；⛔ 不要把 ROOM 的 (945,565) 当它（那是下标 2）。
     */
    option:    { x: 807, y: 621 },
    /** Quit —— `routes/quit-at-title.ts` 的 e2e 退出点（guest 自己的退出路径）。 */
    quit:      { x: 1180, y: 640 },
} as const;
