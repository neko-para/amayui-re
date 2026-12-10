// scripts/plugins/lib/engine/positions/ROOM.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `ROOM.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// ROOM.BIN（doc: `docs/03-emulator/scripts/INFO.md` §输入点；清单行 166-168）
// ===========================================================================

// 回调体 `label_00000a08` 的读输入段（`read-mouse-pos` + `read-mouse-button`）= 吃 click 的窗口。
// 2026-12-05 run 读数：进屏后 4 s 时脚本还停在回调登记行（pos=2500），这一步之前点会落进 `poll-input` 被丢掉。
export const ROOM_READ_INPUT_LO = 0x0a8c;
export const ROOM_READ_INPUT_HI = 0x0aac;
