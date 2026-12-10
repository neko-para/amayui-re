// scripts/plugins/lib/engine/positions/TITLE.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `TITLE.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// TITLE.BIN（doc: `docs/03-emulator/scripts/TITLE.md`）
// ===========================================================================

// 回调体的输入段 = **吃 click 的窗口**（门 15/15；区间上界到 `read-mouse-button` 末尾 `0x514`+3 字）。
export const TITLE_INPUT_CALLBACK_LO = 0x0460;
export const TITLE_INPUT_CALLBACK_HI = 0x0520;

// 主轮询体（`get-input-type` + `sleep 1` + `jmp`）：门会命中但**点击无效** —— "假阳性"的来源。
export const TITLE_POLL_LO = 0x039c;
export const TITLE_POLL_HI = 0x0460;

// 出口段（轮询期**永不执行**）⇒ 负对照门（3/3 `fired=0` + `pending=5` + exit 5）；⛔ 不要当正门。
export const TITLE_EXIT_NEVER_LO = 0x388c;
export const TITLE_EXIT_NEVER_HI = 0x38a4;

// 回调体第一句 `call` 的 `i20c` 块入口（稳态采样 23/40 落在这里；控制层 `pause` 用它）。
export const TITLE_I20C_POS = 0x3844;
