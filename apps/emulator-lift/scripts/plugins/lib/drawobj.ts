// scripts/plugins/lib/drawobj.ts —— `DRAWOBJ.BIN` 的**句柄常量**（游戏语义；⛔ 不是宿主偏移）
//
// ★ 唯一真源：`DRAWOBJ.BIN` 的 `add (local-int 9) 3a98 (local-int 2)`（#23；静态句柄是 `3afc`）。
//   `handle = base + slot`（32 槽）⇒ 插件侧 `p = key − base` 用的是这里。
// ★ 为什么单独一张表：`tools/test/script-map.test.mjs` 只允许常量表里出现 `0x…` 字面量；
//   这个基址是**游戏数据**（脚本指令的立即数），既不是 `pos`（`script-positions.ts`）也不是
//   guest global（`guest-globals.ts`）⇒ 单独一张小表，消费方 `import`。
// ★ 收录判据 = 当前有消费方（`vortex-hud-probe.ts`）；没有消费方就删掉，⛔ 不留"备用"常量。

/** `DRAWOBJ` 的动画句柄基址：`key = 0x3A98 + 32 槽下标`（#23 `add (local-int 9) 3a98 (local-int 2)`）。 */
export const DRAWOBJ_ANIM_HANDLE_BASE = 0x3a98;

/** `DRAWOBJ` 的槽数（#7 `lt (local-int a) (local-int 2) 32`）。 */
export const DRAWOBJ_SLOT_COUNT = 32;
