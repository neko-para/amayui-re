// scripts/plugins/lib/engine/positions/FELLOW.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `FELLOW.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// FELLOW.BIN（doc: `docs/03-emulator/scripts/FELLOW.md`）
// ===========================================================================

// 输入读段（`read-mouse-pos`@0x1684 + `read-mouse-button`@0x1698）★ **推荐门**：窄、点得进去（4/4）。
export const FELLOW_READ_INPUT_LO = 0x1684;
export const FELLOW_READ_INPUT_HI = 0x16a4;

// 整个回调体（入口 → `read-mouse-button` 末尾）：门可用、点击也生效（1/1）。
export const FELLOW_CALLBACK_LO = 0x15a8;
export const FELLOW_CALLBACK_HI = 0x16a4;

// 回调体前半（`call 0x1600` / `eq,jcc` / `call-frame 1c` / `i20c`）：也能吃 click（1/1，反直觉）。
export const FELLOW_CALLBACK_HEAD_LO = 0x15a8;
export const FELLOW_CALLBACK_HEAD_HI = 0x1600;

// 主轮询体：门命中、click 也施加，但**点击不生效** ⇒ 负对照（exit 5）。
export const FELLOW_POLL_LO = 0x1570;
export const FELLOW_POLL_HI = 0x15a8;

// 回调体末尾 `i20c` 单点（稳态采样 16/45；控制层 `pause` 用它）。
export const FELLOW_I20C_POS = 0x15f8;
