// scripts/plugins/lib/engine/globals/info.ts —— INFO / INFOIT 的 guest global id（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

// ===========================================================================
// INFO / INFOIT（情报页）：进入 / 返回链上的 4 个 global
// ===========================================================================
//
// ★ 2026-12-05 只读普查（`docs/03-emulator/scripts/INFO.md` / `INFOIT.md`）：
//   · **INFO 不是 `SYSTEM4` 的屏号表成员**（`SYSTEM4.BIN.txt:426-467` 只有 `2/3/4/6/7/8` + `1`=ADV）
//     ⇒ 进 INFO 只有**脚本调用**，没有"写某个屏号换过去"这条路。
//   · 进来之后**没有任何"返回目的地"变量**：返回 = 帧链（`exit` ⇒ 父帧），脚本侧没有 push/pop 第二槽。
//     ⇒ 本段只收"谁写 / 谁读"能静态点名的 4 个；⛔ 不要指望用它们指定返回目的地。
//   · 与 INFOIT 的 tab / 滚动无关（那些是 guest **local**：当前 tab / 列表首行 / 页行数 / thumb；
//     插件只能 `tick.local.int` 读）⇒ ⛔ 不要塞进本文件。

/**
 * 「INFO → INFOIT 的**行号 − 1**」（int global；`0..7` = INFO 的 8 行，`3` = `INFOIT.BIN`）。
 * 写：`INFO.BIN` 在分派前 `sub (global-int 708001) (local-int 106) 1`（`INFO.BIN.txt:327`；
 * `106` = 命中行号，`0` = 戻る）⇒ 再由 `:346-348` 的 `eq … 3` `call-script` 起 `INFOIT.BIN` 子帧。
 * 读：8 个 `INFOxx.BIN` 子脚本（如 `INFOIT.BIN.txt:1346` 的 `lookup-array (global-int 70800c) (global-int 708001)`）。
 */
export const INFO_INFOIT_ROW_GLOBAL_ID: number = 0x708001;

/**
 * 「回 INFO 时的光标行」（int global）：`INFOIT` 退出前按"命中项是否 0"写
 * `0`（`INFOIT.BIN.txt:1663`，停在戻る）或 `-1`（`:1667`，其它），然后 `exit` 回 `INFO`；
 * `INFO` 回归后用 `mov (local-int 106) (global-int 708002)` 恢复光标（`INFO.BIN.txt:376`）。
 * ⚠ 只影响"回 INFO 后停在哪一行"，不换屏、不是返回目的地（返回 = 帧链）。
 */
export const INFO_CURSOR_RESTORE_GLOBAL_ID: number = 0x708002;

// ---- INFOIT 的**建表输入**（三张 int global 数组；2026-12-06 加，只读）--------------------
//
// 用途：给"某个物品 id → INFOIT 的 tab"提供**引擎自己的**算法（不用 INFOIT 的 local 列表），
// 供复现驱动当**独立判据**（`routes/scenario-save17-alchemy-material-jump.ts`）。
// 建表链（`INFOIT.BIN.txt:602-618`，`label_00002288` @ `pos 0x2288`）：
//   `55b625[id] == 0` ⇒ 跳过（唯一过滤器）→ `55a685[id]` = 分类码 `C` → `6ff5ac[C]` = **tab**。
// ★ 这三张表全语料**没有 `mov` 写点**（`rg '6ff5ac'` 只有读）⇒ 启动期 / 原生填，读一次即可。
// ⚠ `E7852`（"新着"镜像）**不参与**分类：建表循环里 `load-int` 的值没有分支 ⇒ ⛔ 不要拿它当过滤。

/** 「该 id 是不是物品」（int global，**按物品 id 索引**）：`0` = 空槽 / 非物品（建表唯一过滤器）。 */
export const INFOIT_ITEM_FLAG_GLOBAL_ID: number = 0x55b625;

/** 「物品 id → **分类码 `C`**」（int global，按物品 id 索引；`0..0x1a` = 27 个二级分类）。 */
export const INFOIT_ITEM_CATEGORY_GLOBAL_ID: number = 0x55a685;

/**
 * 「分类码 `C` → **tab `T`**」（int global，按分类码索引；`T` = `0..7`）。
 * ⇒ `tabOf(id) = 6ff5ac[55a685[id]]`（先判 `55b625[id] != 0`）。消费方 = 材料跳转驱动的独立判据。
 */
export const INFOIT_CATEGORY_TAB_GLOBAL_ID: number = 0x6ff5ac;
