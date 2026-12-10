// scripts/plugins/lib/guest-input.ts —— **guest 输入面**的 local 槽号 / 按钮位（数字只在这里写一次）
//
// ★ 与 `lib/engine/globals/*.ts` **不是同一地址空间**：
//   · `lib/engine/globals/*.ts` = 全局池下标（`ctx.read.global.get` / `tick.edit.global.set`）；
//   · 本文件 = **当前帧的 local**（`tick.local.int`），只在产生它的那一拍有效。
//   ⇒ ⛔ 不要拿本文件的常量去 `ctx.read.global.get`（那会静默读到另一个池里的无关值）。
//
// 取值出处（脚本视图的 `(local-int …)` 一律按 hex 读；`dist/views/data/ALCHEMY.BIN.txt`）：
//   · `ALCHEMY.BIN.txt:194` `i2fc` 写 `3ed/3ee`（触点 / 光标 x / y）与 `3fd`；
//   · `:200` `read-mouse-pos (local-int 3ed) (local-int 3ee)`；
//   · `:201` `read-mouse-button (local-int 3f1)`；
//   · `:196` 在 `3fd != 0` 的那条支上把 `3f1` 写成 `1`（= 左键"按下"位；见下条位义）。
// ★ 位义真源 = `data/spec/chapters/60-ops-input.md` 的「读鼠标按钮位图（opcode 0x108）」：
//   位图用**引擎位 0 / 1** 表示左 / 右键，**置位 = 按下**（0x2fc 有触点时 ALCHEMY 直接把 `3f1`
//   写 1，也落在"按下"这一位）⇒ 边沿 `0 → 1` = 按下。
//
// 怎么查（只读；换安装 / 换脚本修订后重新核）：
//   Select-String -Path dist/views/data/ALCHEMY.BIN.txt -Pattern 'read-mouse-(pos|button)' -Context 0,1

/** ALCHEMY 输入回调里的光标 **x**（guest local；`read-mouse-pos` 的第 1 个操作数）。 */
export const ALCHEMY_MOUSE_X_LOCAL_ID: number = 0x3ed;

/** ALCHEMY 输入回调里的光标 **y**（guest local；`read-mouse-pos` 的第 2 个操作数）。 */
export const ALCHEMY_MOUSE_Y_LOCAL_ID: number = 0x3ee;

/** ALCHEMY 输入回调里的**按钮位图**（guest local；`read-mouse-button` 的操作数）。 */
export const ALCHEMY_MOUSE_BUTTON_LOCAL_ID: number = 0x3f1;

/**
 * 按钮位图的**引擎位 0 = 逻辑左键**（`60-ops-input.md` 的 0x108：置位 = 按下；左右交换只换两位
 * 的归属，位号恒为 0/1）。ALCHEMY 的点击分派也按 `and … 1` 读它（`:242`）。
 */
export const GUEST_MOUSE_LEFT_BIT: number = 0x1;

/**
 * ALCHEMY 的**模式 local**（`0 = 製作`；`1 = 分解`、`2 = 強化`）。
 *
 * 模式 local（唯一写点 `ALCHEMY.BIN.txt:642`）；0=製作。全脚本只有这一处写（`0x26CC` 块里的
 * `mov (local-int 11ad3) (local-int 3f7)`）⇒ 取值集合恰为 `{0,1,2}`。
 * ⛔ **不是**输入槽（虽然同在本文件的 local 空间）：不要拿它去 `ctx.read.global.get`；
 * 也不要用 `3f7` / `3f5` / `3f6` 判模式 —— 那三个是**鼠标 hover 下标**，每次移动都被改写。
 */
export const ALCHEMY_MODE_LOCAL_ID: number = 0x11ad3;

/** ALCHEMY 模式 local 的取值：`0` = **製作**（有配方表 / 成品+材料两套 id 的那一页）。 */
export const ALCHEMY_MODE_CRAFT: number = 0;

/** ALCHEMY 模式 local 的取值：`1` = **分解**。 */
export const ALCHEMY_MODE_DISMANTLE: number = 1;

/** ALCHEMY 模式 local 的取值：`2` = **強化**。 */
export const ALCHEMY_MODE_ENHANCE: number = 2;
