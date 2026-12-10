// scripts/plugins/lib/engine/positions/REIGN.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `REIGN.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// REIGN.BIN（无 doc；读数 = `scripts/recipes/fellow-switch.plan` 的 ④ + 该文件头的取证口径）
//
// ★ 两段，都有消费方（`../scenario-fellow-switch.js` 的右键那一步）：
//   回调体 → **它这一趟的读输入段** 才是点的那一拍（`[0x2214,0x2234)`）——
//   按下落在**回调尾**，抬起要等之后两个 KeyLevel 读点 ⇒ 按下跨过了一个完整回调
//   （这正是 `.plan` 当年 `mouse_down` → 门 → 门 → `mouse_up` 想要的那个形状）。
// · 主轮询体 `[0x1FF4,0x2048)` **不在本表**：`.plan` 用它当"按下已经跨过一整帧"的中间门，
//   而插件这条路上没有"按下 / 抬起"两个可分开的接口（`ctx.input.down/up` 不施加 ——
//   `src/ui/intent_executor.cpp` 的 `MouseDown`/`MouseUp` 是 C1 的不施加档）
//   ⇒ 中间门没有消费方 ⇒ 按本文件头的收录判据不导出。
// ===========================================================================

// 回调体（入口 → 它那一段输入读完）：目录屏就绪 = 右键那一步的**前置**门（不是点的那一拍）。
export const REIGN_CALLBACK_LO = 0x2048;
export const REIGN_CALLBACK_HI = 0x2234;

// 回调体尾的**读输入段**：★ 右键就在这一拍提交（见上：让按下跨过回调边界；实测读数见消费方文件头）。
export const REIGN_READ_INPUT_LO = 0x2214;
export const REIGN_READ_INPUT_HI = 0x2234;
