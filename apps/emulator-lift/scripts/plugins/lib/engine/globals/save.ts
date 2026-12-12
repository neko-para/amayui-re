// scripts/plugins/lib/engine/globals/save.ts —— 存档界面（`SAVE.BIN`）的 guest global id（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

/**
 * 读档 / 存档界面（`SAVE.BIN`）的**页号**（int global，0 基，0..89）。
 *
 * 读数（2026-11-22 / win32 / HEAD `adc4fe3` / `--present headless` + `emu-ctl`）：
 *   · 进屏时 `global-get --kind int --index 0x138e` = **1**，画面 = `LOAD 010..019`（页 1）；
 *     `emu-ctl click 1235 357`（右侧大箭头 = 下一页）后读回 **2**，画面 = `LOAD 020..029`；
 *     `click 45 357`（上一页）两次 + 一次 → 2→1→0→**89**（画面 `LOAD 890..899`）⇒ 页是**环形** 0..89。
 *   · 翻页用**左右大箭头**：左 `(45,357)` = 上一页、右 `(1235,357)` = 下一页（±1 页、环形 0..89）。
 *     ⛔ **顶部页签不是页号的写入口**：从页 1 点页签 0（x = 606 + 42k, y = 32），`0x138e` 连 60 个读点
 *     都还是 1（2026-11-22 实测，读数见 `docs/03-emulator/save-format.md` §翻页）⇒ 那排只影响"显示哪十年组"。
 *   · 进屏时脚本第 11 行 `load-int (global-int 138e)` 会把这个值**从 `SAVE.DAT` 重新读回**
 *     ⇒ 在进屏**之前**写它（例如插件在 TITLE 处 preset）会被覆盖（实测 `startPage=0` applied=true、进屏仍读回 1）。
 *   · 脚本侧同源读数：`SAVE.BIN.txt` 的 `global-int 138e` / `mul (global-int 138e) a`（行 553/766/1537/1899）；
 *     **顶栏十年组基**（脚本局部 `61b`）= `(138e / 10) * 10`（0,10,…,80）；`138e` 本身是页号（0..89），
 *     槽 = `138e*10 + 行`；见 `docs/03-emulator/save-format.md` §加载界面的列表与翻页。
 *
 * ⚠ 这是**页**，不是槽：槽 = 页 * 10 + 行（行 0..9）。槽 10 在第 1 页第 0 行。
 */
export const SAVE_PAGE_GLOBAL_ID: number = 0x138e;
