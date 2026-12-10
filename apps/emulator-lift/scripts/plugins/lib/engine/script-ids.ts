// scripts/plugins/lib/script-ids.ts —— **unified file id**（脚本标识）的唯一真源
//
// ★ 这里放的是 **unified file id**，⛔ **不是 guest global**：
//   · global 的 id / 位在 `./globals/*.ts`（`tick.edit.global.set` / `ctx.read.global.get` 的地址空间）；
//   · 本文件是 AGE **文件表**（`SYS4INI.BIN` 的 ALF entries 下标）里的 id —— 它标识"哪一个脚本文件"，
//     用在 `tick.scriptlet([{ op: "callScript", id }])` 这类**按脚本**的宿主操作里。
//   ⇒ 两者都是数字，但**不是同一套编号**：⛔ 不要把 script id 塞进 `lib/engine/globals/*`，反之亦然。
//
// ⚠ **随安装变**：下表是**本安装**（`links/install` = `dist/install`）的 `SYS4INI.BIN` 文件表下标。
//   换安装 / 换修订版后同一脚本的 id 可能不同 ⇒ 新安装要在 run 前用 ALF 重新核对（见下）。
//   怎么做机械核对（只读）：
//     node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(i.entries[0x51f1]?.filename)})"
//   ⇒ 应打印 `INFOIT.BIN`。⛔ 不按文件名模糊匹配、不按"上次的 id"复用。
//
// ★ 取值口径：十六进制宽度统一 8 位（与 ALF entries 下标 / 视图里的 hex 口径一致），
//   消费方只写常量名（守卫 `tools/test/script-map.test.mjs` 的 `HEX_ALLOWED` 把本文件列为真源）。

/** `INFOIT.BIN` 的 unified file id（本安装 `SYS4INI` 文件表下标 = `0x51F1`；随安装变）。 */
export const INFOIT_SCRIPT_ID: number = 0x000051F1;

/**
 * `INFO.BIN` 的 unified file id（本安装 `SYS4INI` 文件表下标 = **`0x35`**；随安装变）。
 *
 * 用于 `alchemy-helper` 的 INFO 按钮：`tick.scriptlet([{op:"callScript", id: INFO_SCRIPT_ID}])`
 * —— INFO 按普查是**自包含**的（直接 `call-script INFO` 不需要预置 global，见
 * `docs/03-emulator/scripts/INFO.md` 的 §身份 / §返回语义）。
 * ⚠ 这是**文件表下标**，⛔ 不是 guest global（那是 `INFO_INFOIT_ROW_GLOBAL_ID`）。
 * 核对（只读；应打印 `INFO.BIN`）：
 *   node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(i.entries[0x35]?.filename)})"
 */
export const INFO_SCRIPT_ID: number = 0x00000035;

/**
 * `SETSTAGE.BIN` 的 unified file id（本安装 `SYS4INI` 文件表下标 = **`0x510A`**；随安装变）。
 *
 * 消费方 = `./scriptlet-plans.ts` 的 `LOAD_STAGE_PLAN`（`call-script 0x510A`）：把 `0xB222`
 * 设成目标地图号之后调它，`SETSTAGE` 会清空并重填「每图驻留」表（`14Dxx` / `14DD40..` 单位槽，
 * 见 `dist/views/data/SETSTAGE.BIN.txt`）。
 * 核对（只读；应打印 `SETSTAGE.BIN`）：
 *   node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(i.entries[0x510a]?.filename)})"
 */
export const SETSTAGE_SCRIPT_ID: number = 0x0000510a;

/**
 * `STINIT.BIN` 的 unified file id（本安装 `SYS4INI` 文件表下标 = **`0x522A`**；随安装变）。
 *
 * 它是**单位槽的写者**（每个地图块 `eq (local-int 0) (global-int b222) <mapNo>` + 块体里的
 * `mov (global-int 14DD41..14DD5D) <unitId>`）；由 `SETSTAGE` 的 `708A56` 动态脚本表调起。
 * ★ 本轮的地图查询**不直接** `call-script` 它（否则会绕开 `SETSTAGE` 的清表 / 派生表）⇒
 *   本常量只用于「单位槽是谁写的」这条口径的引用，运行期没有调用点。
 * 核对（只读；应打印 `STINIT.BIN`）：
 *   node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(i.entries[0x522a]?.filename)})"
 */
export const STINIT_SCRIPT_ID: number = 0x0000522a;
