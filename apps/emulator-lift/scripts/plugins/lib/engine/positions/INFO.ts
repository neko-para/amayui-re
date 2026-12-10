// scripts/plugins/lib/engine/positions/INFO.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `INFO.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// INFO.BIN（doc: `docs/03-emulator/scripts/INFO.md` §位置区间）
// ===========================================================================

// 回调体的读输入段（`i2fc` → `read-mouse-button`）= 吃 click 的窗口；`INFO.md` §位置区间 A 的同一区间。
export const INFO_READ_INPUT_LO = 0x0684;
export const INFO_READ_INPUT_HI = 0x070c;
