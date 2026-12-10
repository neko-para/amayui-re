// scripts/plugins/lib/engine/globals/help-layer.ts —— 「帮助 / 教程提示层」的 guest global id / 位（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

/**
 * 「游戏内帮助 / 教程提示层」那一位（int global）。
 * 旁证两处：`docs/03-emulator/plugin-runtime.md` §C1（`global.get(0xb1b6)` → `set(0xb1b6, v|0x10)`）、
 * `docs/03-emulator/save05-black-rect.md`（`global-get --index 0xb1b6` 的 "SO033A 覆盖图那位"）。
 * ★ 共享链（`./boot-to-title.ts` 的 `bootToTitle` + `./save.ts` 的 `loadSave`）**无条件**置这一位
 *   ⇒ 场景 / 路由不需要各自配置「关帮助」（用户口径：没有需要这个层的场景）。
 */
export const BATTLE_HELP_GLOBAL_ID: number = 0xb1b6;

/** 置位 = **不再展示**「帮助 / 教程提示层」（战斗教学气泡、FIELD 的青色 callout 等；极性是反的）。 */
export const BATTLE_HELP_HIDE_BIT: number = 0x10;
