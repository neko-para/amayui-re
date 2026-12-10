// scripts/plugins/lib/engine/positions/SBUNKI.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `SBUNKI.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// SBUNKI.BIN（无 doc；正文散见 `docs/03-emulator/scripts/SC0000.md` 第 2–3 轮 / `plugin-runtime.md` §4.6）
//
// ★ 确认框「要读取吗？」上有**三个相邻但语义不同**的段，别再把它们混成一个"点击窗口"：
//     [0x09A4,0x09F8) 轮询体        —— 对话框已起来、等输入，**点击在这里被吞**
//     [0x0AF8,0x0B18) 读输入段      —— 在**读段里**点也被吞 ⇒ 只适合当"第二道确认"的回环门
//     [0x0B18,0x0C58) 读段之后      —— ★ **吃 click 的窗口**（trace 3/3 被消费）
//   ⚠ 已被取代的"旧窗口" `[0x09F8,0x0B18)`：落点多数在 `0x0AF8`（读段首）⇒ 点击被吞、链停在那里
//     （`REQ-01M7W2X81F1ASB488EJFQGMQSH` 的签名：`gate timeout (load:field-2)`）。
//     它**不在本文件**（`<待核>` 且没有 lib 消费方；3 份 `.plan` 仍以字面量用它 —— provenance §4 第 1 条）。
// ===========================================================================

// 主轮询体（对话框已起来、在等输入）：**点击在这里被吞**。
export const SBUNKI_POLL_LO = 0x09a4;
export const SBUNKI_POLL_HI = 0x09f8;

// 确认框的**读输入段**（`read-mouse-pos`@0x0AF8 / `read-mouse-button`@0x0B0C）：在读段里点**也被吞**。
// `save.js` 拿它当"第二道确认"回环门（`load:confirm2`：落在这里 ⇒ 再点 690,323）。
export const SBUNKI_CONFIRM_READ_SEG_LO = 0x0af8;
export const SBUNKI_CONFIRM_READ_SEG_HI = 0x0b18;

// **读段之后** = 吃 click 的窗口（`save07-battle.plan` 的 trace：3/3 被消费，落点 0xB18/0xB34/0xB70）。
// ★ 与旧窗口 `[0x09F8,0x0B18)` 的关系：旧窗口**跨进**读段 ⇒ 落点常在 0x0AF8 被吞；本条整体在读段之后。
export const SBUNKI_CONFIRM_CLICK_LO = 0x0b18;
export const SBUNKI_CONFIRM_CLICK_HI = 0x0c58;

// 第三次回调里"抬起那一拍"走到的块（`b&1` 清、`b&4` 过 ⇒ 进 0x0F60；`0x1040` 是跳转目标）。
export const SBUNKI_BUTTON_UP_LO = 0x0f60;
export const SBUNKI_BUTTON_UP_HI = 0x1040;

// 确认动作块（"はい"真正生效那一段）：第 3 轮 `load24` 通过（`steps=12 fired=4 pending=0`）。
// ⚠ 第 2 轮 8 s 到期 ≠ 矛盾：那时"输入施加形状"还没修好（`SC0000.md`）。
export const SBUNKI_CONFIRM_ACTION_LO = 0x30ac;
export const SBUNKI_CONFIRM_ACTION_HI = 0x32e8;
