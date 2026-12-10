// scripts/plugins/lib/engine/globals/fellow.ts —— FELLOW / MENU 的 guest global id（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

/**
 * 「FELLOW / MENU 的菜单覆盖层是否打开」（int global）。FELLOW 的 hittest **项数**由它决定：
 * `0` ⇒ 66 项（`FELLOW.BIN.txt:192` 的 `mov (local-int 0) 42` + `:193` 的 `jcc f8075` 跳过加项），
 * `!= 0` ⇒ 80 项（`:194` / `:200-201` 的 `50f=[8 1 2 3 4 7 5 6]` + `add (local-int 0) 48 8`）。
 * 写：`MENU.BIN` 打开时置 1（`MENU.BIN.txt:26`）、关闭时清 0（`:199`）。读：FELLOW 的 hittest。
 * ⚠ 要在"菜单开着"时点 `INFO_ENTRY_FROM_FELLOW` 才能命中「情报」（否则 66 项表里没有这一项）。
 */
export const FELLOW_MENU_OPEN_GLOBAL_ID: number = 0xf8075;

/**
 * 「左菜单选中的菜单码 / 去路」（int global；`1` = 情报、`2` = 存檔 …）。
 * 写：FELLOW 命中框后 `mov (global-int f801a) (local-int 51a)`（`FELLOW.BIN.txt:1368`，`51a` = 菜单码），
 * 并 `mov (local-int 3f4) 1`（`:1369`）退出 FELLOW。
 * 读：`MENU.BIN` 的 `menu-dispatch (global-int f801a)`（`MENU.BIN.txt:52`）——它按 menu-bind 表重分派
 * （`1` ⇒ 调起 `INFO.BIN`，`MENU.BIN.txt:59`）；MENU 各项随后把它清 0（`:60`）。
 * ⚠ 这是**去路**，不是返回目的地；`-1` = 关菜单（`FELLOW.BIN.txt:688` 等）。
 */
export const FELLOW_MENU_ITEM_GLOBAL_ID: number = 0xf801a;
