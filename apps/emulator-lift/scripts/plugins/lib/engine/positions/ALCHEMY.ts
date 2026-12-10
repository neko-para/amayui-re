// scripts/plugins/lib/engine/positions/ALCHEMY.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `ALCHEMY.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// ALCHEMY.BIN（doc: `docs/03-emulator/scripts/ALCHEMY.md`）
// ===========================================================================

// ALCHEMY **主轮询体**尾的 `jmp label_00000d24`（`pos 0xD50`）—— scriptlet POC 的入口点。
// 它每轮轮询都执行（`get-input-type` / `sleep 1` 之后），所以 `ctx.at` 在进屏后任何一拍注册都能命中。
// ⚠ 入口初始化段的 `pos 0x0F0`（`jmp label_00000188`）**不能**用：它是 `jcc (global-int 16dc)`
//   的条件支（16dc==0 走 `0x0FC`，跳过 0x0F0；save17 实测 16dc=0 ⇒ 0x0F0 从不执行）。
// 宿主 scriptlet 的 ops：`movGlobal 0x708001=3` + `callScript 0x51F1`（INFOIT）；
// INFOIT 退出后宿主自动 `jmp` 回本 jmp 的原目标（`label_00000d24`，继续轮询）。
export const ALCHEMY_SCRIPTLET_JMP_POS = 0x0d50;

// ALCHEMY 主轮询体入口 `label_00000d24`（`pos 0xD24`）—— scriptlet 尾条 `jmp` 的**原目标**。
// POC 的最终判据：INFOIT 退出后必须落在 `0xD24`；仅"脚本名还是 ALCHEMY"不够
// （尾条 resume raw 坏了会从 `0x3C` 重跑、脚本名照样是 ALCHEMY ⇒ 假绿）。
export const ALCHEMY_SCRIPTLET_RESUME_POS = 0x0d24;

// ALCHEMY 输入回调的**读点之后第一条指令**（`pos 0xE14`；`ALCHEMY.BIN.txt:204`）。
// ★ 为什么不是 `read-mouse-button` 那一条（`pos 0xE08`）：`lift_instr_hook` 在**指令执行前**
//   触发 ⇒ 在 0xE08 上 `3f1` 还是上一次的值；0xE14 是 `read-mouse-pos`（0xDF4）/
//   `read-mouse-button`（0xE08）之后的第一条 ⇒ 这一拍读到的 `3ed/3ee/3f1` 才是当前值。
// 回调的两条分支（`3fd != 0` 的 `mov 3f1=1` + `jmp` 0xE14，与 `3fd == 0` 的读段）都汇到这里
// ⇒ 一个点覆盖整段输入读；消费方 = `alchemy-helper.ts`（INFO 按钮的边沿检测）。
export const ALCHEMY_INPUT_READ_POS = 0x0e14;

// ALCHEMY.BIN 的 FELLOW 清理块（`label_00002794` 的 `3f7 == 3` 支）里，`sub (local-int 3f7) 0 1`
// 的**下一条**：`call label_0000146c`（重登记 joy / mouse callback）→ 7 个 draw →
// `jmp label_00006058`（`0x6058` = `ret`）。消费方 = `alchemy-helper.ts` 的 INFO ops 第 2 条
// `callGuest`：INFO 返回后**跳过** `sub 3f7 1`（它把当前 tab 减一，是 FELLOW 专用语义），
// 直接走 ALCHEMY 自己的重登记 + 重绘；块尾 `jmp 0x6058` 的 `ret` 弹回 scriptlet 尾条 jmp
//（payload +12 = call 压入的返回位置）。
// ⚠ 任务书写的 `0x2814` 实测是 `call-script 5111`（`sub` 之前一条）；真正的 `call 0x146C` 是
//   `0x283C`（直接读 `dist/install/ALCHEMY.BIN` 的 `0x283C` = `8F 00 00 00 00 00 00 00 0C 05 00 00`，
//   raw 0x50C × 4 + 0x3C = 0x146C）。
// ⚠ `window` 取该 call 起 **8 条**（call + 7 draw）：任务书说的 3 条版在 ALCHEMY.BIN 里命中
//   33 次（`call label_?` 连排不唯一）⇒ 按工具的「窗口不够唯一就加宽」取到 8 条（唯一 1 次）。
export const ALCHEMY_REGISTER_POS = 0x283c;
