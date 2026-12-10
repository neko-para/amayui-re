// scripts/plugins/lib/engine/positions/GAMESTART.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `GAMESTART.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// GAMESTART.BIN（doc: `docs/03-emulator/scripts/GAMESTART.md`）
// ===========================================================================

// 回调体的输入读段（回调入口 + `call 0x0680` 整条读输入链）= 吃 click 的窗口（门 7/7 + 配方侧 15/15）。
export const GAMESTART_INPUT_READ_LO = 0x0664;
export const GAMESTART_INPUT_READ_HI = 0x0724;

// 主轮询体：采样最常落在这里（24/47），但它**不是**输入读段。
export const GAMESTART_POLL_LO = 0x05d8;
export const GAMESTART_POLL_HI = 0x0664;

// 回调体第一句 `call 0x50b0` 的 `i20c` 块：**备选**点击门（门 1/1 + 控制层直投 2/2；1 次 run 不够）。
export const GAMESTART_I20C_LO = 0x50b0;
export const GAMESTART_I20C_HI = 0x50b4;
