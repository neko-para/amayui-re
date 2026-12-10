// scripts/plugins/lib/engine/positions/FIELD.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `FIELD.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// FIELD.BIN（doc: `docs/03-emulator/scripts/FIELD.md`；主轮询体的读数 = `save07-battle.plan` 头的 `--input-plan-trace`，每 100 ms 采样）
//
// ★ `FIELD_MAIN_LOOP` = 进图完成、开始等输入（`field-point-visible` **不用它**；仍归
//   `scenario-save07-battle.js` / `scenario-save10-field.js` 那两个复现入口）。
// ★ setmap 的两个返回点（`call-script 511a` = SETOBJ 之后）**不在本表**：它们写在
//   SETOBJ 之后、但同一渲染帧的 `RENDERMAP` 里 `SETOBJ` 会 `fill-zero 50ff9f` 重算 ⇒
//   在那里补的位必被抹掉（`field-point-visible` 的钩子因此挂在 `DRAWOBJ` 入口，见 DRAWOBJ 段）。
// ===========================================================================

// 主轮询体（地图就绪、在等输入）。门 = 读档完成后"地图在跑"（无 3× 独立读数）。
export const FIELD_MAIN_LOOP_LO = 0x579c;
export const FIELD_MAIN_LOOP_HI = 0x5860;
