// scripts/plugins/lib/engine/positions/SAVE.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `SAVE.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// SAVE.BIN（doc: `docs/03-emulator/scripts/SAVE.md`）
// ===========================================================================

// 回调体（入口 → `read-mouse-button` 末尾）。★ **保存屏与加载屏共用这一条**（门 3/3：保存 2/2 + 加载 1/1）
// ⇒ 位置谓词区分不了"保存屏 / 加载屏"，那要靠 `(global-int a9cb)`（REQ-01M7J97QY66KMP5SBPCTR0S3TP）。
export const SAVE_INPUT_CALLBACK_LO = 0x1104;
export const SAVE_INPUT_CALLBACK_HI = 0x11c4;

// 主轮询体（`get-input-type` / `sleep 1`@0x10EC / `jmp 0xFF4`）：采样 75/75 落在这里；**没当过门**。
export const SAVE_POLL_LO = 0xff4;
export const SAVE_POLL_HI = 0x1104;

// 回调体第二句 `call` 的被调方块入口（`emu-ctl screenshot` frame=523 · `script=SAVE.BIN pos=0xB39C`）。
// 稳态采样常落在它；**不是门**。
export const SAVE_B39C_BLOCK_POS = 0xb39c;
