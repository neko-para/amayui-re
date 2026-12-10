// scripts/plugins/lib/engine/positions/ALLMAP.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `ALLMAP.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// ALLMAP.BIN（doc: `docs/03-emulator/map-units.md`；世界地图 / SELSTAGE 的父帧）
// ===========================================================================

// ALLMAP **主轮询体**尾的 `jmp label_000015a8`（视图 `:349`；`pos 0x1628`）—— scriptlet 镜像的入口点。
// 它每轮轮询都执行（`get-input-type` / 两个 `jcc` / `sleep 1` 之后）⇒ 是「每图驻留」表
// （`14Dxx` / `14DD40..`）逐张装载后判定的唯一可重入点；init 段的 `jmp` 只走一次，⛔ 不能用。
// 消费方 = `routes/scenario-save19-map-unit-query.ts`：`scriptletImage(LOAD_STAGE_PLAN, param=mapNo)`
// 提交 `mov b222` + `call-script SETSTAGE`；下一次同点命中 = 子 SETSTAGE 已返回。
export const ALLMAP_SCRIPTLET_JMP_POS = 0x1628;
