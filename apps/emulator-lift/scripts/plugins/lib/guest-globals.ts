// scripts/plugins/lib/guest-globals.ts —— **guest global** 的常量 + 操作（数字只在这里写一次）
//
// 口径（v2，2026-11-28）：
//   · `kind` 只有 `"int"` / `"uint"` / `"float"` 走 `ctx.read.global.get` / `tick.edit.global.set`
//     （`"string"` 型的 set 本实现未实现 ⇒ 调用即 TypeError；见 `scripts/plugins/plugin.d.ts`）。
//   · **读 = `ctx.read`**（RunCtx 上的只读口；`readWired()` 不绑 `in_callback_` ⇒ tick handler /
//     task continuation 里用存下来的 RunCtx 读**合法**）。⛔ 不要用 `Tick.local` 替代：那读的是
//     当前帧的 local，与全局池 id 不是同一个地址空间。
//   · **写 = `tick.edit`**（P0 起 `ctx.edit` / `ctx.input` 在 tick / continuation 里仍是 TypeError
//     ⇒ 写函数**收 Tick**，调用方传刚 `await` 到的那一拍）。
//   · 读**失败**在 API 里没有错误通道 ⇒ 宿主抛 TypeError（`script_quickjs.cpp` 的
//     `jsCtxReadGlobalGet`：⛔ 不返回 0 冒充读数）。所以本文件**不**吞读异常 —— 让它穿到宿主，
//     归因里带 `file:line`（吞掉就变成"静默地什么都没改"）。
//   · 写**失败**有回执：`{ accepted, queued, applied, seq, id, code? }`（Edit 立即 ⇒ `accepted == applied`）。
//     `applied === false` ⇒ **warn（带 code / accepted / before / after）并返回 false**；
//     ⛔ 本文件不 `ctx.fail`（是否致命由调用方决定），⛔ 不静默。日志走**全局 `log`**（v2；`ctx.log` 已弃用）。
//   · ⛔ 别处不许再裸写这些 id / 位（守卫 `tools/test/script-map.test.mjs` 与 `0x…` 字面量同一条规则）。
//
// 怎么查（控制层，同一条读法）：
//   `node tools/emu-ctl.mjs global-get --kind int --index 0xb1b6 --json`

import type { Receipt, RunCtx, Tick } from "@amayui/lift-plugin";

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
 *     页基（脚本局部 `61b`）= `138e*10`；见 `docs/03-emulator/save-format.md` §加载界面的列表与翻页。
 *
 * ⚠ 这是**页**，不是槽：槽 = 页 * 10 + 行（行 0..9）。槽 10 在第 1 页第 0 行。
 */
export const SAVE_PAGE_GLOBAL_ID: number = 0x138e;

/**
 * 读一页的页号（`SAVE.BIN` 的 int global）。
 *
 * 读失败在 API 里没有错误通道 ⇒ 宿主抛 TypeError（见文件头）⇒ 本函数**不吞**。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @returns 0..89（⛔ 不夹取：越界说明读数不是页号，调用方要响亮拒绝）。
 */
export function readSavePage(ctx: RunCtx): number {
    const page: unknown = ctx.read.global.get("int", SAVE_PAGE_GLOBAL_ID);
    if (typeof page !== "number" || !Number.isFinite(page)) {
        throw new TypeError(`readSavePage: global ${SAVE_PAGE_GLOBAL_ID} 不是数字（${typeof page}）`);
    }
    return page | 0;
}

/**
 * 十进制 → `0x…`（**日志用**；⛔ 不是位置常量 —— 位置只在 `./script-positions.ts`）。
 *
 * ★ 2026-11-25 起**导出**：`../field-point-visible.ts` 曾抄了一份逐字相同的实现（两份日志格式
 *   会各自漂）。⛔ 不要把它当"十六进制解析"用（`types` 的 hex 串是 `parseTypes` 的事）。
 *
 * @param value 非负 / 负数都按 32 位无符号打印（`>>> 0`）。
 */
export function hex(value: number): string {
    return "0x" + (value >>> 0).toString(16);
}

/**
 * 把「帮助 / 教程提示层」关掉（读 → 判位 → `| BATTLE_HELP_HIDE_BIT` → 写）。
 *
 * ★ 调用时机：**共享链无条件调用**（`bootToTitle` 命中 TITLE 后、`loadSave` 到终态后各一次）。
 *   `loadSave` 那一次才是真正生效的那次 —— 载入会还原脚本 / global 状态，TITLE 上置位会被随后的
 *   载入覆盖（两次都调同一个 helper，⛔ 不留第二份实现）。
 * ★ 已置位（`before & bit`）⇒ **不写、不刷日志**，直接返回 true。只有真的 **0 → 1** 才打一行 info。
 * ★ v2：读走 `ctx.read`，写走**这一拍的 Tick**（`tick.edit`）—— `ctx.edit` 在 task continuation 里
 *   是 TypeError（`inCallback` 门），只有 Tick 的写面被放开。
 *
 * @param ctx RunCtx（用 `ctx.read.global.get`）。
 * @param tick 刚 `await ctx.once(...)` / `waitFirst` 到的 Tick（用 `tick.edit.global.set`）。
 * @returns true = 已关（本来就是 / 这次写成功）；false = 写回执未生效（warn 后原值不变）。
 */
export function hideHelpLayer(ctx: RunCtx, tick: Tick): boolean {
    const before = ctx.read.global.get("int", BATTLE_HELP_GLOBAL_ID);
    if ((before & BATTLE_HELP_HIDE_BIT) !== 0) {
        // 已经是关的状态：不写、不打日志（每次载入刷一行没有信息量）。
        return true;
    }
    const after = (before | BATTLE_HELP_HIDE_BIT) >>> 0;
    const receipt: Receipt | null | undefined = tick.edit.global.set("int", BATTLE_HELP_GLOBAL_ID, after);
    const applied = receipt !== null && typeof receipt === "object" ? receipt.applied !== false : false;
    if (!applied) {
        const code = receipt !== null && typeof receipt === "object" && receipt.code !== undefined
            ? String(receipt.code)
            : "unknown";
        const accepted = receipt !== null && typeof receipt === "object" ? String(receipt.accepted) : "unknown";
        log.warn(
            `guest-globals: hideHelpLayer 未生效（帮助 / 教程提示层可能照旧出现）— ` +
                `global=${BATTLE_HELP_GLOBAL_ID} bit=${BATTLE_HELP_HIDE_BIT} ` +
                `before=${hex(before)} after=${hex(after)} accepted=${accepted} applied=${String(applied)} code=${code}`,
        );
        return false;
    }
    log.info(
        `guest-globals: hideHelpLayer ⇒ global=${BATTLE_HELP_GLOBAL_ID} ` +
            `before=${hex(before)} after=${hex(after)}（bit ${BATTLE_HELP_HIDE_BIT} 置位）`,
    );
    return true;
}

/**
 * 旧名（2026-12-08 泛化前的 `hideBattleHelp`）：**同一个实现**的别名，⛔ 不是第二份。
 * 新代码请用 `hideHelpLayer`（共享链已经无条件调用，场景通常不需要自己再调）。
 */
export const hideBattleHelp = hideHelpLayer;

// ===========================================================================
// FIELD 地图点位精灵的**派生渲染位**（VM 自己每渲染帧重建；⛔ 不是持久值）
// ===========================================================================
//
// ★★ 2026-11-26 最终模型（真机探针 + `DRAWOBJ.SETOBJ` 逐条指令；详见
//   `docs/03-emulator/scripts/FIELD.md` §地块特效渲染模型）：
//   · 引擎**每渲染帧**自己重建这张表：`SETOBJ.BIN` #2 `0x00005C` `fill-zero (global-int 50ff9f) 32`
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

/** 地图点位**逐槽渲染标志**（int global，32 槽 × 1 dword；VM 每渲染帧重建）。 */
export const FIELD_OBJECT_FLAGS_GLOBAL_ID: number = 0x50ff9f;

/** 地图点位**逐槽类型**（int global，32 槽；`SETOBJ` #3 把它拷进 `14d7a0`，`DRAWOBJ` #9 用它选图）。 */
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
 * 点位环（int global，步长 1；32 槽，点号 1..31）：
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
/** 逐地图 × 逐点位的运行期状态（`3e2a0[b222][p]`；行宽 32）。 */
export const FIELD_POINT_MAP_STATE_GLOBAL_ID: number = 0x3e2a0;
export const FIELD_POINT_MAP_STATE_ROW: number = 32;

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

/** 点位槽号范围（`DRAWOBJ.BIN` instr#1/#4：`local 2 = 1 … < 32`）⇒ 1..31（0 号不用）。 */
export const FIELD_OBJECT_SLOT_FIRST: number = 1;
export const FIELD_OBJECT_SLOT_LAST: number = 31;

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
 * 每图一块的**格位图**（int global；行宽字面量 = 视图里的 `64` = **0x64 = 100** dword）。
 * ★ 视图里的立即数一律是**十六进制** —— 按十进制读会整块错位（2026-11-26 的教训）。
 */
export const FIELD_CELL_BITS_GLOBAL_ID: number = 0x25c00;

/** `510439[type]` = 该类型**动效**纹理槽（`0x68`/`0x69`；静态是 `0xFA+type`）。 */
export const FIELD_DYN_TEXTURE_SLOT_GLOBAL_ID: number = 0x510439;

/** `511080[type]` = 该类型的**类别**（静态门第一腿要 `== 3`）。 */
export const FIELD_TYPE_CLASS_GLOBAL_ID: number = 0x511080;

/**
 * 读一格 int global。读失败在 API 里没有错误通道 ⇒ 宿主抛 TypeError（⛔ 本文件不吞）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param id raw 池下标。
 */
export function readIntGlobal(ctx: RunCtx, id: number): number {
    const value: unknown = ctx.read.global.get("int", id);
    if (typeof value !== "number" || !Number.isFinite(value)) {
        throw new TypeError(`readIntGlobal: global ${hex(id)} 不是数字（${typeof value}）`);
    }
    return value | 0;
}

/** `forceFieldPointsVisible` 的逐槽读数（`applied=false` = bit0 本来就有 / 写回执失败）。 */
export interface FieldPointWrite {
    readonly slot: number;
    readonly type: number;
    readonly before: number;
    readonly after: number;
    readonly applied: boolean;
}

/** `forceFieldPointsVisible` 的选项：参与强制的类型（缺省 = 採集 + 発掘）。 */
export interface ForceFieldPointsOptions {
    readonly types?: readonly number[] | null;
}

/**
 * 把"有点位且类型命中"的槽的**派生渲染位**补上"要画"这一位：`flags |= 0x1`。
 *
 * ★ 为什么只写 bit0（2026-11-26 最终模型，取证见文件头）：
 *   · bit1 / bit2 **由引擎每渲染帧重算**（`SETOBJ` #2 `fill-zero` 之后逐槽 `bit-set`）⇒ 插件写它们
 *     只是在替引擎决定"这个点触发过没有"，而那是持久输入的事。`|= 0x5` 的旧写法必然让
 *     **未采集的点也放动效**（用户看到的正是这个）。
 *   · bit0 是"画不画"的**总闸**（`DRAWOBJ` #7：bit0=0 整段跳过）⇒ 补它才能让"未发现但本应存在"的
 *     点位画出来（引擎在未发现时可能不置 bit0）。
 *   · **只置位、不清位**（`after === before` 时连写回执都不发）；⛔ 不碰 bit1（`flags & 2` 被 A 链格表
 *     与 `FIELD` 的战利品抽取消费）、⛔ 不碰 bit2（静态 / 动效选择位）。
 *   · 作用面 = `50ff9f`（派生表）⇒ 不是改"这一点位发现过没有"的真值；持久输入一个都不写。
 *   · 只在 `on == 1` 时由调用方调用；`on == 0` ⇒ 连这个函数都不进（0 读 / 0 写）。
 * ★ v2：读走 `ctx.read`、写走**这一拍的 Tick**（`tick.edit.global.set`）。
 *
 * @param ctx RunCtx（用 `ctx.read.global.get`）。
 * @param tick 本拍的 Tick（用 `tick.edit.global.set`）。
 * @param options 参与强制的类型（缺省 = 採集 + 発掘）。
 * @returns 类型命中的槽的逐槽读数。
 */
export function forceFieldPointsVisible(
    ctx: RunCtx,
    tick: Tick,
    options?: ForceFieldPointsOptions | null,
): FieldPointWrite[] {
    const types = options !== null && options !== undefined && Array.isArray(options.types)
        ? options.types
        : [FIELD_POINT_TYPE_GATHER, FIELD_POINT_TYPE_DIG];
    const changed: FieldPointWrite[] = [];
    for (let slot = FIELD_OBJECT_SLOT_FIRST; slot <= FIELD_OBJECT_SLOT_LAST; slot += 1) {
        const type = readIntGlobal(ctx, FIELD_OBJECT_TYPE_GLOBAL_ID + slot);
        if (type === 0 || !types.includes(type)) continue;
        const id = FIELD_OBJECT_FLAGS_GLOBAL_ID + slot;
        const before = readIntGlobal(ctx, id) >>> 0;
        // ★ 只补 bit0；⛔ bit1 / bit2 是引擎的（见文件头）。
        const after = (before | FIELD_OBJECT_DRAW_BIT) >>> 0;
        if (after === before) {
            changed.push({ slot, type, before, after, applied: false });
            continue;
        }
        const receipt: Receipt | null | undefined = tick.edit.global.set("int", id, after);
        const applied = receipt !== null && typeof receipt === "object" ? receipt.applied !== false : false;
        if (!applied) {
            const code = receipt !== null && typeof receipt === "object" && receipt.code !== undefined
                ? String(receipt.code)
                : "unknown";
            log.warn(`guest-globals: forceFieldPointsVisible 未生效 — slot=${slot} global=${hex(id)} ` +
                `before=${hex(before)} after=${hex(after)} code=${code}`);
        }
        changed.push({ slot, type, before, after, applied });
    }
    return changed;
}

// ===========================================================================
// ALCHEMY：右侧面板的两个 id 槽 + 配方表（int global）
// ===========================================================================
//
// ★ 2026-12-05 更正（用户两条口径 + 两份只读普查；裁决与读数见 `docs/03-emulator/scripts/ALCHEMY.md`）：
//   ① **`0x703e2e` 是施設 id，不是物品 id**。`ALCHEMY.BIN.txt:3161` 的 `jcc` 只在
//      `6ba756[row] == 2`（施設配方行）时落到 `:3163` `mov (global-int 703e2e) …`；消费它的是
//      **施設 footprint 预览** `label_0000f02c` @ `pos 0xF02C`（值门 `:3276`：`== 0` ⇒ 整段不画）。
//      名字表是 `0x1F5BA`（`DRAWPLANTTIP.BIN.txt:35` 用它查名）—— **不是**物品名表 `0x18E40`。
//   ② **`0x546e03` 是物品 id**：tab 0 且 `6ba756[row] != 2` 时 = `6bab3e[row]`（`:3167-3168`）；
//      tab≠0 时 = 列表元素（tab 0 时是物品 id；tab≠0 时是列表元素）。消费者 = `f02c` 的
//      **物品 tooltip** 分支（`:3241`）与 **tab≠0 的 `d0f4` 分支**（`:3033`/`:3054`/`:3060`）。
//      ⚠ tab 0 的**材料面板 `d0f4` 读的是 `b7f1`**（`:2893`/`:2941`），⛔ 不读本槽。
//   ③ 右侧是**两个**绘制：材料面板 `d0f4`（配方材料）≠ 施設预览 `f02c`（占地 footprint，不是配方树）。
//   · `:3156-3174` 的分叉（tab 0）：`6ba756[row]`（类型表）→ `==2` 写 `703e2e`、否则写 `546e03`；
//     两条查的是**同一张**成品表 `6bab3e[row]`。`:3174` 在 tab≠0 时把 `546e03` 写成**列表元素**
//     （`b7f6`；tab 0 时本槽是 `6bab3e[b7f1]` = 物品 id）。
//   · `label_0000efb0`（`:3226`）每次进 hover 分派都先清这两个槽 ⇒ 「显示 / 隐藏」只能**按值判**
//     （`== 0`），没有专属位置块。
//
// 首配方（hover `(370,205)`）的 run 读数（2026-12-05，SAVE17 → REIGN → ALCHEMY）：`b7f1=6`、
//   `6ba756[6]=1` ⇒ 走 `:3168`：**`703e2e` 保持 0、`546e03=0x33`**（= 城砦拡建圖紙Ⅰ）。
//   ⇒ 消费方**先读物品 id，为 0 再读施設 id**（`readAlchemyItemId` / `readAlchemyFacilityId`）。
//
// ⚠ 旧名（2026-12-05 前）`ALCHEMY_PRODUCT_ITEM_GLOBAL_ID` / `ALCHEMY_HOVER_ITEM_GLOBAL_ID` 已**作废**：
//   它们把 `703e2e` 叫成"配方树物品 id"、把 `546e03` 叫成"另一条分支"，正是上面①纠正的混用。
//
// ---- 配方表（ALINIT 启动期灌入；行 **1-based**、row 0 恒空、有效行有空洞）--------------------
//
// 逐数证据（`dist/views/data/ALINIT.BIN.txt`；提取步骤见 `ALCHEMY.md` §配方提取）：
//   · `:69` `6ba75c = 1`（row 6 = `6ba756 + 6`）、`:70` `6bab44 = 0x33`；
//   · `:76` `6c0cfe = 0x26f`、`:77` `6c1c9e = 1`、`:78` `6c0cff = 0x220`、`:79` `6c1c9f = 1`；
//   · 读侧：`ALCHEMY.BIN.txt:3159` 类型表、`:3162` 成品表、`:2893` / `:2941` 材料 id / 必要数；
//   · 行 1 落在 `+1`（`ALINIT.BIN.txt:6-7`）⇒ **row 0 永远不写**；材料槽宽 4，实际最多 3 个。

/** ALCHEMY 的**施設 id**（int global；`0` = 不画施設预览）。 */
export const ALCHEMY_FACILITY_ID_GLOBAL_ID: number = 0x703e2e;

/**
 * ALCHEMY 的**物品 id**（int global；`0` = 不画物品 tooltip）。
 *
 * ⚠ tab 0 的**材料面板 `d0f4` 读的是 `b7f1`**（`:2893`/`:2941`），⛔ 不是本槽；本槽的消费者 =
 *   `f02c` 的物品 tooltip（`:3241`）+ tab≠0 的 `d0f4` 分支（`:3033`/`:3054`/`:3060`）。
 */
export const ALCHEMY_ITEM_ID_GLOBAL_ID: number = 0x546e03;

/** 配方**类型**表（int global 数组；`1` = 物品配方、`2` = 施設配方）。 */
export const ALCHEMY_RECIPE_TYPE_GLOBAL_ID: number = 0x6ba756;

/** 配方**成品 id** 表（int global 数组；按 `ALCHEMY_RECIPE_TYPE_GLOBAL_ID[row]` 解释成物品 / 施設 id）。 */
export const ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID: number = 0x6bab3e;

/** 配方**材料 id** 表（int global 数组；`4` 槽/行 ⇒ `base + row*4 + k`）。 */
export const ALCHEMY_RECIPE_MATERIAL_GLOBAL_ID: number = 0x6c0ce6;

/** 配方**材料必要数**表（int global 数组；与材料 id 表同形、同下标）。 */
export const ALCHEMY_RECIPE_COUNT_GLOBAL_ID: number = 0x6c1c86;

/**
 * **持有数**池（int global 数组，**按 item id 索引**）：`8cebb[itemId]` = 该物品当前持有个数。
 *
 * 读侧（材料面板 `label_0000d0f4` @ `pos 0xD0F4` 的「所持」列；`dist/views/data/ALCHEMY.BIN.txt`）：
 *   · `:2943` / `:2953` `lookup-array (local-ptr 3) (global-int 8cebb) (local-int b7ed)`（`b7ed` = 材料 id）；
 *   · `:2944` / `:2954` 再读 `lookup-array (local-ptr 1) (local-int 10b2b) (local-int b7ed)` 并 `sub`
 *     ⇒ `:2956` `i205 … 141 …` 把差画成「所持」；
 *   · `:2947` `lt … (local-ptr 0)`（差 < 必要数）⇒ `:2949-2950` 把颜色改成 `ff3030`（红）。
 * 写侧（`ADDSTOCK.BIN.txt`）：`:6-8` 是**读 + 封顶检查**（`add` 出候选值、`gr … 63` 判上限），
 *   **真写点**在 `:57-58`（`mov (local-ptr 1) 63`，封顶写回）与 `:65-67`（`add (local-ptr 1)
 *   (local-ptr 0) (global-int 546e04)`，累加写回）——`lookup-array` 返回**地址** ⇒ 对指针赋值即写池。
 *   ⇒ 池宽 `0xFA0`（= 4000 格；`FIELD.BIN.txt:12202` 的 `memcpy (global-int 8cebb) … fa0` 同宽）。
 *
 * ⚠ 面板的「所持」是 `8cebb[matId] − 10b2b[matId]`，但 **`10b2b` 在本脚本里恒 0**：
 *   `ALCHEMY.BIN.txt:2160` 只有 `fill-zero (local-int 10b2b) fa0`，全脚本没有一处写它。
 *   ⇒ 插件读 `8cebb[matId]` 就是面板那个数（⚠ `10b2b` 是 **local**，插件读不到 ⇒ ⛔ 不要假装减过它）。
 */
export const ALCHEMY_STOCK_GLOBAL_ID: number = 0x8cebb;

/** 配方行号下界（**1-based**；row 0 恒空，见上面的表布局）。 */
export const ALCHEMY_RECIPE_ROW_MIN: number = 1;

/** 配方行号上界（`0x3e7` = 999；表容量 1000 行）。 */
export const ALCHEMY_RECIPE_ROW_MAX: number = 0x3e7;

/**
 * 一行配方的一个材料槽：`itemId` = 物品 id、`count` = 必要数（脚本 `6c1c86`）、
 * `held` = 当前持有（脚本 `8cebb[itemId]`；见 `ALCHEMY_STOCK_GLOBAL_ID`）。
 */
export interface AlchemyMaterial {
    readonly itemId: number;
    readonly count: number;
    readonly held: number;
}

/**
 * 读 ALCHEMY 的**物品 id**（`0` = 当前 hover 不是物品配方 / 没有 hover）。
 *
 * ★ tab 0 的 type-1 行（以及 tab 1/2 的列表元素）上它才是物品 id；tab 0 的 type-2 行里它恒为 0
 *   （那一行走 `ALCHEMY_FACILITY_ID_GLOBAL_ID`）。读失败不吞（见文件头）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 */
export function readAlchemyItemId(ctx: RunCtx): number {
    return readIntGlobal(ctx, ALCHEMY_ITEM_ID_GLOBAL_ID);
}

/**
 * 读 ALCHEMY 的**施設 id**（`0` = 当前 hover 不是施設配方 / 没有 hover）。
 *
 * ★ 它索引的是施設名表 `0x1F5BA` / 占地表 `0x704665`·`0x704539`，⛔ 不是物品 id（两套 id 空间数值会撞）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 */
export function readAlchemyFacilityId(ctx: RunCtx): number {
    return readIntGlobal(ctx, ALCHEMY_FACILITY_ID_GLOBAL_ID);
}

/**
 * 反查配方行：线性扫 `ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID[1..0x3E7]`，同时用类型表筛 id 空间。
 *
 * ★ 为什么必须线性扫：表里**没有反查表**，而且同一 id 可能同时是物品与施設的成品
 *   （例 `0x33` 命中 row 6 / type 1 与 row 110 / type 2）⇒ `wantType` 是 id 空间的一部分。
 * ★ 行号是 **1-based**、有效行有空洞 ⇒ 返回 `0` 表示"没找到"（不是"第 0 行"）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param itemId 成品 id（物品或施設，按 `wantType` 解释）。
 * @param wantType `1` = 物品配方、`2` = 施設配方（`ALCHEMY_RECIPE_TYPE_GLOBAL_ID[row]` 的取值）。
 * @returns 命中行号（1..0x3E7）；`0` = 没找到。
 */
export function findAlchemyRecipeRow(ctx: RunCtx, itemId: number, wantType: number): number {
    if (!Number.isInteger(itemId) || itemId <= 0) return 0;
    for (let row = ALCHEMY_RECIPE_ROW_MIN; row <= ALCHEMY_RECIPE_ROW_MAX; row += 1) {
        if (readIntGlobal(ctx, ALCHEMY_RECIPE_TYPE_GLOBAL_ID + row) !== wantType) continue;
        if (readIntGlobal(ctx, ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID + row) === itemId) return row;
    }
    return 0;
}

/**
 * 读一行配方的材料（槽宽 4；**读到 id <= 0 停** —— 0 = 该槽空，不是"物品 0"）。
 *
 * ★ 数据层实际最多 3 个材料（**六份 ALINIT 并集**的 458 条有效行里 slot3 0 次使用；单份
 *   `ALINIT.BIN.txt` 是 346 行、slot 346/323/219/0 ⇒ 单存档可能只加载一部分），但表宽是 4 ⇒ 上界写 4。
 *   `d0f4` 是逐槽判 `0` 后跳过（`ALCHEMY.BIN.txt:2894`），对"前缀连续"的数据与 break 等价。
 * ★ **每个材料顺带读「持有」** `8cebb[itemId]`（见 `ALCHEMY_STOCK_GLOBAL_ID` 的注释）：
 *   面板那列是 `8cebb − 10b2b`，但 `10b2b` 恒 0 ⇒ 只读 `8cebb`。读失败照旧向上抛（⛔ 不吞成 0）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param row 配方行号（1-based；越界 ⇒ TypeError，⛔ 不夹取）。
 * @returns 材料槽数组（可能为空）。
 */
export function readAlchemyMaterials(ctx: RunCtx, row: number): AlchemyMaterial[] {
    if (!Number.isInteger(row) || row < ALCHEMY_RECIPE_ROW_MIN || row > ALCHEMY_RECIPE_ROW_MAX) {
        throw new TypeError(
            `readAlchemyMaterials: row 越界（${String(row)}；合法 ${ALCHEMY_RECIPE_ROW_MIN}..${ALCHEMY_RECIPE_ROW_MAX}）`,
        );
    }
    const materials: AlchemyMaterial[] = [];
    for (let k = 0; k < 4; k += 1) {
        const itemId = readIntGlobal(ctx, ALCHEMY_RECIPE_MATERIAL_GLOBAL_ID + row * 4 + k);
        // 0 = 空槽（⛔ 不是"物品 0"）；负数没有观察，但它不能当池下标 ⇒ 同样停。
        if (itemId <= 0) break;
        const count = readIntGlobal(ctx, ALCHEMY_RECIPE_COUNT_GLOBAL_ID + row * 4 + k);
        const held = readIntGlobal(ctx, ALCHEMY_STOCK_GLOBAL_ID + itemId);
        materials.push({ itemId, count, held });
    }
    return materials;
}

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

// ===========================================================================
// SELSTAGE：单位列表（出現ユニット）的**过滤链输入**（`label_000036D0`，`SELSTAGE.BIN.txt:864-1012`）
// ===========================================================================
//
// ★ 用途：给定单位 id，判「当前存档 / 当前安装下，这张图的出現ユニット列表里**会不会出现**它」。
//   数据本体是 `SETSTAGE`（+ 它调起的 `STINIT`）写出的「每图驻留」表；过滤链是 `SELSTAGE` 的
//   `label_000036D0(slot)`（入参 = 单位槽号 `519afa`，1..29）。
// ★ 判据逐条（**以视图原文为准**；`.tmp/allmap/verify-ulgar.md` §4 有 run 读数对照）：
//   A `14DD40[slot] > 0`（空槽直接排除）
//   B `529CCC[uid] != 0 && 54524C[uid] == 0`（uid = `14DD40[slot]`）
//   C `(14DCC8[slot] & (1 << A9BB)) == 1`（`A9BB` 是**位号**，不是位掩码）
//   D `(14DCE6[slot] & (1 << BA08[map])) == 0`（`BA08` 是**逐地图的位号表**）
//   E **否决**当 `(14DCE6[slot] & 4) == 4` **且** `DF364[map][slot] > 0`
//   F `14DE6C[slot][k] > 0`（k=0..6）⇒ 要求 `13D7[v-1] == 1`
//   G `14DF3E[slot][k] > 0`（k=0..4）⇒ 要求 `13D7[v-1] != 1`
//   ⇒ 全过 = `406 = 1` = 该单位进 `local 7A19`（出现在列表里）。
// ⚠ D 与 E 读的是**同一张** `14DCE6[slot]`（D 取 `BA08[map]` 位、E 固定 bit2）；F 是 `== 1`、
//   G 是 `!= 1`（两者方向相反 —— 抄错方向会让排除 / 通过整片反过来）。
// ⚠ 这些表由 `SETSTAGE` 用 `fill-zero` 清 + `STINIT` 逐图块填 ⇒ **必须先 `SETSTAGE`（b222 = 目标图）**
//   再读；直接读上一张图的残值会得到看似合理的错答案。

/** 单位槽号范围（`label_000036D0` 的调用循环 `519afa = 1..0x1D`；0 号不用）。 */
export const SELSTAGE_UNIT_SLOT_FIRST: number = 1;
export const SELSTAGE_UNIT_SLOT_LAST: number = 29;

/** `14DD40[slot]` = 该槽的单位 id（0 = 空槽）。★ 也是 `STINIT` 逐图块 `mov (global-int 14dd41..14dd5d)` 的目标。 */
export const SELSTAGE_UNIT_SLOT_GLOBAL_ID: number = 0x14dd40;

/**
 * `14DD22[slot]` = 单位槽的伴随 1（`STINIT` 里少数地图块写 `14DD23 = 1`）；本轮只当**读数旁证**
 * （`14DD23` = slot 1），⛔ 不参与 `label_000036D0` 的过滤。
 */
export const SELSTAGE_UNIT_SPAWN_GLOBAL_ID: number = 0x14dd22;

/** C 条：`14DCC8[slot]` 是位掩码，检查的位号 = `A9BB`（int global，值本身是 0..31）。 */
export const SELSTAGE_UNIT_A_MASK_GLOBAL_ID: number = 0x14dcc8;
export const SELSTAGE_UNIT_A_BIT_GLOBAL_ID: number = 0xa9bb;

/** D / E 条：`14DCE6[slot]`（D 用 `BA08[map]` 位号；E 固定 bit2）。 */
export const SELSTAGE_UNIT_D_MASK_GLOBAL_ID: number = 0x14dce6;
export const SELSTAGE_UNIT_D_BIT_TABLE_GLOBAL_ID: number = 0xba08;

/** E 条：`DF364[map][slot]`（行宽 = 视图里的 `1e` = **0x1e = 30** dword/行）。 */
export const SELSTAGE_UNIT_E_TABLE_GLOBAL_ID: number = 0xdf364;
export const SELSTAGE_UNIT_E_ROW_WIDTH: number = 0x1e;

/** F 条：`14DE6C[slot][k]`（k=0..6，行宽 7；值 > 0 ⇒ `13D7[v-1] == 1`）。 */
export const SELSTAGE_UNIT_F_TABLE_GLOBAL_ID: number = 0x14de6c;
export const SELSTAGE_UNIT_F_ROW_WIDTH: number = 7;

/** G 条：`14DF3E[slot][k]`（k=0..4，行宽 5；值 > 0 ⇒ `13D7[v-1] != 1`）。 */
export const SELSTAGE_UNIT_G_TABLE_GLOBAL_ID: number = 0x14df3e;
export const SELSTAGE_UNIT_G_ROW_WIDTH: number = 5;

/** B 条：`529CCC[uid]` 必须 **!= 0**。 */
export const SELSTAGE_UNIT_B_REQUIRED_GLOBAL_ID: number = 0x529ccc;
/** B 条：`54524C[uid]` 必须 **== 0**。 */
export const SELSTAGE_UNIT_B_BLOCKED_GLOBAL_ID: number = 0x54524c;

/**
 * 「已取得 / 已达成」旗数组（int global，**按 `id − 1` 索引**）：`13D7[v-1] == 1` = 该 id 的旗已置。
 *
 * 消费方两处（同一张表）：
 *   · `SELSTAGE label_000036D0` 的 F / G 条（单位过滤；`14DE6C` 要求 `== 1`、`14DF3E` 要求 `!= 1`）；
 *   · `SELSTAGE label_0000256C` 的掉落条件支（`13D7[c−1]`，见 `.tmp/allmap/static.md` §3.2）。
 * ⚠ `v` 是 1-based 的**旗 id**（`v > 0` 才查）；`v == 0` 表示该格没有条件。
 */
export const GOT_FLAG_GLOBAL_ID: number = 0x13d7;
