// scripts/plugins/lib/engine/positions/INFOIT.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `INFOIT.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// INFOIT.BIN（doc: `docs/03-emulator/scripts/INFOIT.md` §位置区间）
//
// ★ 2026-12-06 新增五个锚，服务 `alchemy-helper` 的「材料行 → 跳到该材料的 tab/行」：
//   `INFOIT_SCRIPTLET_JMP_POS` = 主循环尾的 `jmp label_000005ac`（scriptlet 的唯一入口；每轮都走），
//   然后是三个**绘制函数入口** + 一个**页几何函数入口** —— 全部按 `callGuest` 直接调（它们各自以 `ret` 结束）。
//   ⛔ 它们的相邻关系是**静态网格**读数（视图 `:86` / `:627` / `:1302` / `:1508` / `:1553`），不是 run 读数。
// ===========================================================================

// 回调体的读输入段（`i2fc` → `read-mouse-button`）= 吃 click 的窗口；`INFOIT.md` §位置区间 A 的同一区间。
export const INFOIT_READ_INPUT_LO = 0x0670;
export const INFOIT_READ_INPUT_HI = 0x06f8;

// INFOIT **主轮询体**尾的 `jmp label_000005ac`（视图 `:86`；`pos 0x62C`）—— scriptlet POC 的入口点。
// 它是 `0x8C jmp` + 操作数 type 0（raw）⇒ 宿主可以把它改写成"跳到 scratch 页"，payload 尾条再
// `jmp` 回**原目标** `label_000005ac`（主轮询体入口）⇒ 本脚本的循环照旧。
// ★ 每轮轮询都执行（`get-input-type` / `eq,jcc` ×2 / `sleep 0` 之后）⇒ `ctx.at` 在 INFOIT 在屏期间
//   任何一拍注册都能命中；消费方 = `alchemy-helper.ts` 的材料跳转状态机（phase 3 / 4 各用一次）。
// ⚠ `sleep 0` ⇒ 这个循环转得**很快**：handler 只在 `jumpPhase` 的两拍里做事，其余拍只 `next()`。
export const INFOIT_SCRIPTLET_JMP_POS = 0x062c;

// `label_000024F4`（视图 `:627`；`pos 0x24F4`）= **页几何 + 热区重排**函数入口：
// 第一条就 `mov (local-int a444) 0`（**切 tab / 进屏都清滚动**），随后按 `a43c[a44c]` 重算
// `a446`（本页行数）/ `a448`（最大首行）/ `a447`（thumb 长）/ `3f6`（thumb y）与 29 项热区
// （含把选中 tab 的命中带拔高）。函数以 `ret` 结束（视图 `:732`）⇒ 可直接 `call`。
// ★ 消费方 = `alchemy-helper.ts` 的材料跳转 phase 3：`edit.local.set(a44c, T)` 之后 `callGuest` 它，
//   让页几何按新 tab 重算（⛔ 不写 `movLocal`：那是单拍 one-shot，几何不会留到下一步）。
export const INFOIT_GEOMETRY_POS = 0x24f4;

// `label_00006580`（视图 `:1302`；`pos 0x6580`）= **右侧总绘**（tab 条 + 列表行 + 计数行 + 详情）函数入口。
// 输入只有 `a44c`（画 tab 条）/ `a444`+`a446`（画行）/ `a44e`（详情）⇒ 换 tab 后重画一次即可。
// ★ 消费方 = `0x1B14`（page-step 例程）在 `:498` 内部 `call` 它；`alchemy-helper.ts` **不直接调**。
export const INFOIT_DRAW_TAB_POS = 0x6580;

// `label_00007760`（视图 `:1508`；`pos 0x7760`）= **滚动条**函数入口。
// `a448 == 0`（单页）⇒ 整段直接 `ret`（不画）；否则按 `a447`（thumb 长）/ `3f6`（thumb y，由 `a444` 算）画。
// ★ 消费方 = `0x1B14` 在 `:499` 内部 `call` 它（写 `a444`/`3f6` 之后）；`alchemy-helper.ts` **不直接调**。
export const INFOIT_DRAW_SCROLL_POS = 0x7760;

// `label_00007BFC`（视图 `:1553`；`pos 0x7BFC`）= **选中条 / 悬停态 / 详情刷新**函数入口：
// 先把 `b3f6`（已选物品 id）搬进 `a44e`，再判悬停项、必要时 `call 0x2CFC` 重画左面板，
// 并清 `e7852` 的"新着"标（`:1615-1618`）。
// ★ 消费方 = `0x1B14` 在 `:500` 内部 `call` 它；`alchemy-helper.ts` **不直接调**。
export const INFOIT_DRAW_HILITE_POS = 0x7bfc;

// `label_00001b14`（视图 `:467`；`pos 0x1B14`）= INFOIT **自己的 page-step 例程** —— 引擎怎么滚一页，
// 插件就怎么滚一页（⛔ 不要在 JS 里再抄一遍 thumb 公式）。调用形状（调用者 = 滚轮 `:214` / 摇杆 `:452`、`:464`）：
//   ① `7ea`（= `INFOIT_SCROLL_STEP_LOCAL_ID`）放**方向**：`<= 0` ⇒ `+1`、`> 0` ⇒ `−1`（`:475-481` 用 `gr` 取 `7ea > 0`、`jcc` 在条件为 0 时跳到 `7eb = 1` 那支；⚠ 与直觉相反，实测见 `docs/03-emulator/scripts/INFOIT.md` §材料跳转）；
//   ② `call 0x1B14` ⇒ 它把 `a444 += 方向`（夹在 `[0, a448]` 里）、**重算 `3f6`（thumb 顶 y）**、
//      再 `call 0x6580 / 0x7760 / 0x7BFC` 重画三个块，最后 `ret`（`:492-502`）。
// ★ 所以"滚到第 first 行"= `edit.local.set(a444, first−1)` + `edit.local.set(7ea, 0)` + `callGuest 这里`：
//   一行 JS 公式都不抄，`3f6` 由引擎自己算 ⇒ thumb 与列表永远同源。
// ⚠ 单页（`a448 == 0`）/ 拖动中（`a449 >= 0`）它会**提前返回**（`:468-472`）⇒ 单页时不要走这条路
//   （`0x24F4` 那时已经把 `a444 = 0`、`3f6 = 0x7A` 设好了）。
export const INFOIT_SCROLL_STEP_POS = 0x1b14;
