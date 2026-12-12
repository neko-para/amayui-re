// scripts/plugins/lib/engine/globals/field.ts —— FIELD 的 guest global id / 位 / 槽范围（从 `lib/guest-globals.ts` 拆出，B3；数字未改）

// ===========================================================================
// FIELD 地图点位精灵的**派生渲染位**（VM 自己每渲染帧重建；⛔ 不是持久值）
// ===========================================================================
//
// ★★ 2026-11-26 最终模型（真机探针 + `DRAWOBJ.SETOBJ` 逐条指令；详见
//   `docs/03-emulator/scripts/FIELD.md` §地块特效渲染模型）：
//   · 引擎**每渲染帧**自己重建这张表：`SETOBJ.BIN` #2 `0x00005C` `fill-zero (global-int 50ff9f) 32`
//     （**视图立即数是十六进制：32 = 0x32 = 50 项**；2026-12-12 订正，旧注释按十进制 32 读）
//     之后逐槽按"发现 / 触发状态"重算（#34 `bit-set … 0` = 画、#84 `bit-set … 2` = 动效 alpha 正常、
//     #86 `bit-set … 1` = 还没用完；全部 `0x00037C` 起）。
//     ⇒ **bit1（静态门的一半）/ bit2（动效 alpha = 静态↔动效的选择位）由引擎决定，插件⛔ 不写。**
//   · 真机读数（2026-11-26 / win32 / **存档 012** / FIELD 就绪、**没有** field 插件参与，逐槽
//     `node tools/emu-ctl.mjs global-get --kind int --index 0x50ff9f+slot`）：
//       slot3 `type=0x1f flags=0x5`（= 已触发 / 已采集 ⇒ 动效）·
//       slot4 `type=0x1f flags=0x3` · slot5 `type=0x20 flags=0x3` · slot6 `type=0x20 flags=0x3`
//       （= 没采集过 ⇒ bit1=1 / bit2=0 ⇒ 静态）⇒ **引擎自己就是对的**。
//   · ⇒ 用户早先看到的"没采集过也在动"是**旧插件的错**：它写 `|= 0x5`，把 bit2 强加上去。
//   · `DRAWOBJ.BIN`：instr#7 `0x0000E0` `and (…) (50ff9f[slot]) 1` → `jcc`（**cond==0 才跳**）
//     ⇒ **bit0=0 才整段跳过**；instr#26 `and … 4` 为 0 → #29 `set-draw-color-alpha(0x3A98+slot, 0)`
//     ⇒ **bit2=0 ⇒ 动效不可见（静态才画）**。
//   · 纹理：instr#44 `add (local-int 11) fa (local-int 1)` ⇒ 槽 = `0xFA+类型` ⇒ 採集(0x1F) =
//     `0x119` = `MO031B.AGF`（ALF 20797，绿草）· 発掘(0x20) = `0x11A` = `MO032B.AGF`（20798，岩石）。
//
// ⇒ 插件**唯一的写 = `flags | 0x1`**（补"画"位：让"未发现但本应存在"的点也画出来）。
//   ⛔ 不碰 bit1：A 链格表（`FIELD.BIN` 的 `0x100000` 位）与 `FIELD` `label_00030E54` 的战利品抽取
//     都消费 `flags & 2`。
//   ⛔ 不碰 bit2：那是引擎的静态 / 动效选择位（写完这一位就等于替引擎决定"这个点动没动过"）。
//   ⇒ 已触发 = 动效、未触发 = 静态 —— 与引擎自己的读数逐位一致（`0x5` 保持 `0x5`、`0x3` 保持 `0x3`）。

/** 地图点位**逐槽渲染标志**（int global，50 槽 × 1 dword；VM 每渲染帧重建）。 */
export const FIELD_OBJECT_FLAGS_GLOBAL_ID: number = 0x50ff9f;

/** 地图点位**逐槽类型**（int global，50 槽；`SETOBJ` #3 把 `14d7a0`（持久表）拷进 `50ffd1`（每帧副本），`DRAWOBJ` #9 用它选图）。 */
export const FIELD_OBJECT_TYPE_GLOBAL_ID: number = 0x50ffd1;

/** `50ff9f[slot]` 位：**置位 ⇒ 该槽参与绘制**（`DRAWOBJ.BIN` #7 `and … 1` → `jcc` 的 cond 为 0 才跳 ⇒ bit0=0 才跳过）。 */
export const FIELD_OBJECT_DRAW_BIT: number = 0x1;

/** 点位类型：**採集点**（`DRAWOBJ` 槽 = 0xFA+type ⇒ `0x119` = `MO031B.AGF`）。 */
export const FIELD_POINT_TYPE_GATHER: number = 0x1f;

/** 点位类型：**発掘点**（`DRAWOBJ` 槽 = 0xFA+type ⇒ `0x11A` = `MO032B.AGF`）。 */
export const FIELD_POINT_TYPE_DIG: number = 0x20;

/** 点位类型：**魔物の渦**（OBINIT 类型下标 5；`FIELD` 按它把刷怪槽挂到点位上）。 */
export const FIELD_POINT_TYPE_VORTEX: number = 5;

/**
 * 点位环（int global，步长 1；50 槽，点号 1..49；0 号不用）：
 * · `FIELD_POINT_TYPE_GLOBAL_ID + p` = 点位类型（`SETOBJ` 从 `0x14D7A0` 拷到 `0x50FFD1`）；
 * · `FIELD_VORTEX_SPAWN_INTERVAL_GLOBAL_ID + p` = 刷新间隔（回合）；
 * · `FIELD_VORTEX_SPAWN_CAP_GLOBAL_ID + p` = 累计刷新上限。
 *
 * 出处 = `.tmp/vortex-spawn/report.md` §2.3（`FIELD` `0x305A8` / `0x3090C` / `0x30BB0`）。
 */
export const FIELD_POINT_TYPE_GLOBAL_ID: number = 0x14d7a0;
export const FIELD_VORTEX_SPAWN_INTERVAL_GLOBAL_ID: number = 0x14d868;
export const FIELD_VORTEX_SPAWN_CAP_GLOBAL_ID: number = 0x14d89a;
/** 点位状态 / 跟随字段（多数 = 7；SEAL 验证时看它是否变化）。 */
export const FIELD_POINT_STATE_GLOBAL_ID: number = 0x14d8cc;
/** 逐地图 × 逐点位的运行期状态（`3e2a0[b222][p]`；行宽 **0x32 = 50**）。 */
export const FIELD_POINT_MAP_STATE_GLOBAL_ID: number = 0x3e2a0;
export const FIELD_POINT_MAP_STATE_ROW: number = 50;

/**
 * 魔物の渦的运行期计数（int global）：
 * · `FIELD_TURN_GLOBAL_ID` = 当前回合（`FIELD` `0x198CC` 每回合结束 `+1`）；
 * · `FIELD_VORTEX_SPAWNED_GLOBAL_ID + p` = 该点**已刷出**的累计数（`0x30E54` 每刷一只 `+1`，从不递减）；
 * · `FIELD_VORTEX_SPAWN_START_GLOBAL_ID + p` = 计时起点（`SETOBJ` 把点变活那一拍的 `b236` 写进去）。
 */
export const FIELD_TURN_GLOBAL_ID: number = 0xb236;
export const FIELD_VORTEX_SPAWNED_GLOBAL_ID: number = 0x56944;
export const FIELD_VORTEX_SPAWN_START_GLOBAL_ID: number = 0x585ff;

/**
 * 逐槽的**刷怪点位号**（int global，槽 1..29）：`!= 0` 时该槽是该点位的候选池；
 * 候选单位 id = `SELSTAGE_UNIT_SLOT_GLOBAL_ID + s`（见下）。
 *
 * 出处 = `.tmp/vortex-spawn/report.md` §2.2 / §4 Q2（`FIELD` `0x2C3C` / `0x305A8`）。
 */
export const FIELD_UNIT_SPAWN_POINT_GLOBAL_ID: number = 0x14dc8c;

/** 点位槽号范围（`DRAWOBJ.BIN` instr#1/#4：`local 2 = 1 … < 0x32` = 50）⇒ 1..49（0 号不用）。 */
export const FIELD_OBJECT_SLOT_FIRST: number = 1;
export const FIELD_OBJECT_SLOT_LAST: number = 49;

/**
 * 当前**地图号**（int global）：`STINIT` / `FIELD` / `SETOBJ` 的门都是 `eq … (global-int b222) <mapNo>`，
 * 逐地图的表一律 `lookup-array-2d (base) (global-int b222) …`（例 `SETOBJ.BIN` instr#16/#68 的 `3e2a0`、
 * `DRAWOBJ.BIN` instr#18 的 `4a5f0`）。只用于读数/日志，⛔ 不写。
 */
export const FIELD_CURRENT_MAP_GLOBAL_ID: number = 0xb222;

/**
 * 运行期**地图实例下标**（int global）：逐地图表运行时按它索引（`62d72[61c72][…]` / `71cb4[61c72]` /
 * `62ab6[61c72]`）。只用于读数/日志，⛔ 不写。
 */
export const FIELD_MAP_INSTANCE_GLOBAL_ID: number = 0x61c72;

/**
 * FIELD **相机**（int global）：`FIELD` 的 `i229 0 0x10D88 b22c b22d 0` 把相机作为额外变换乘给
 * sprite 的 dst；拖动 / 小地图点击写 `b22c`/`b22d`，FIELD 自己的拖动处理再把它们夹到 `b230..b233`
 * 四界（x/y 最小、x/y 最大）。只用于读数 / 测试驱动，⛔ 产品插件不写。
 *
 * 出处：`docs/03-emulator/plugin-script-bins.md` :124、`docs/03-emulator/plugin-script-bins/scriptlet-render.md`
 * :295-302；读数复现入口 = `routes/scenario-save20-vortex-pan.ts`。
 */
export const FIELD_CAMERA_X_GLOBAL_ID: number = 0xb22c;
export const FIELD_CAMERA_Y_GLOBAL_ID: number = 0xb22d;
export const FIELD_CAMERA_MIN_X_GLOBAL_ID: number = 0xb230;
export const FIELD_CAMERA_MIN_Y_GLOBAL_ID: number = 0xb231;
export const FIELD_CAMERA_MAX_X_GLOBAL_ID: number = 0xb232;
export const FIELD_CAMERA_MAX_Y_GLOBAL_ID: number = 0xb233;

/**
 * 逐槽**行号 / 列号**（int global；`DRAWOBJ` #21/#23 把它们读进 `local 4/5`，
 * 再拿 `25c00[图像素行][行]` 的第 `列` 位做"这一格有地块要素"的门）。
 */
export const FIELD_POINT_ROW_GLOBAL_ID: number = 0x14d76e;
export const FIELD_POINT_COL_GLOBAL_ID: number = 0x14d73c;

/**
 * 每图一块的**格位图**（int global；`lookup-array-2d … 64` 的 `64` = **0x64 = 每图 100 行**；
 * **每行 1 个 dword**，列是 `check-bit` 的位下标 —— ⛔ 不是"100 dword/行"）。
 * ★ 视图里的立即数一律是**十六进制** —— 按十进制读会整块错位（2026-11-26 的教训）。
 */
export const FIELD_CELL_BITS_GLOBAL_ID: number = 0x25c00;
/** `25c00` 的每图行跨度（dword）：视图 `lookup-array-2d … 64` = 0x64 = 100。 */
export const FIELD_CELL_BITS_ROW_STRIDE: number = 100;

/** `510439[type]` = 该类型**动效**纹理槽（示例 `0x68`/`0x69`；`SETMAPTEX` 实际按 `0x66+序号` 随地图变，⛔ 不可当固定值）。 */
export const FIELD_DYN_TEXTURE_SLOT_GLOBAL_ID: number = 0x510439;

/** `511080[type]` = 该类型的**类别**（静态门第一腿要 `== 3`）。 */
export const FIELD_TYPE_CLASS_GLOBAL_ID: number = 0x511080;
