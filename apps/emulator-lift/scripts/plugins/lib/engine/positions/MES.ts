// scripts/plugins/lib/engine/positions/MES.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `MES.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// MES.BIN（无 doc；读数 = 静态指令网格，见 `MES_MAIN_LOOP_JMP_POS` 的 note）
// ===========================================================================

// **MES.BIN 主轮询体尾的 `jmp`**（@`0x2188`，`jmp label_00002140`）：`get-input-type` / `eq` /
// `jcc` / `sleep 1` 之后**每轮都走**（视图 `:362-367`）。消费方 =
// `routes/scenario-save20-vortex-turns.ts`：MES 消息框在屏时用它当"本屏还在"的采样点
// （替代已删除的 `ctx.at({script:"MES.BIN"})`）。
// ⚠ 这是**每轮一次**的点，不是"每条指令"；重试常数按轮次计（见消费方注释）。
export const MES_MAIN_LOOP_JMP_POS = 0x2188;
