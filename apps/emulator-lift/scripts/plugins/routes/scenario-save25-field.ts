// scripts/plugins/routes/scenario-save25-field.ts —— **复现**「载入存档 23 → 进 FIELD → 点 (640,550) →
// 8 s 窗口采样 → 退出」，并顺带测**其余每个插件**的耗时（per-plugin profile，`--plugin-profile`）。
// ★ 测试驱动，**不是发行插件**（分类见 README「目录里哪些是发行内容」）。
//
// 三段组合（v2）：`bootToTitle(t)` → `loadSave(t, 23, …)` → 本文件的场景 —— 一条 `ctx.task` 的顺序
// `await`。翻页 / 读档全走 `loadSave` 的真路径（⛔ 没有 `.plan`、⛔ 没有把存档改名、⛔ 不写存档）。
//
// 时序（**这是复现的一部分**，别省；= `scenario-save10-field.ts` 的同一形状）：
//   `expect` 命中只代表 FIELD 脚本刚起来（地图还在加载）⇒ **先等 FIELD 的主轮询体
//   `[FIELD_MAIN_LOOP_LO,FIELD_MAIN_LOOP_HI)`**（= 地图就绪、在等输入），再 move → 一拍 → click。
//   直接点会被加载过程吞掉（save10 的实测）。"下一拍"用 `{script:"FIELD.BIN"}`：输入是**排队**的
//   （move 先入队、click 后入队，一读点最多落地一条）⇒ 顺序不变，这一拍只保证"move 之后隔一拍再点"。
//
// ★ per-plugin profile 窗口（**本文件的第二个用途**；口径见 `plugin.d.ts` 的 `ProfileApi`）：
//   · 地图就绪后、move 之前：`t.profile.resetPlugins()`（丢弃 TITLE / 读档阶段的账），随后打 `W0`
//     —— reset 之后**应为全 0**（跨清零点的半截样本被宿主丢弃）。
//   · click 之后进采样循环：**每 500 ms 一次、共 16 次（8 s）**，每次 `t.profile.plugins()`，打**一行
//     增量**（相对上一次快照；每个注册项一个 `#<i> <name> …` 段、` | ` 分隔）：
//     `…: +1500 #1 hud render=<c/ms/max> tick=… start=… | #2 field-point-visible …`
//     （`+<ms>` = **距 click 的累计偏移**，不是窗口长度；相邻两行差 = 500 ms）。
//     ★ 用增量而不是累计：`hud.render.calls` 的 500 ms 增量 ≈ 该窗口的帧数（`fps = 2 * delta`）——
//       这是"耗时间隔"的直接读数；某窗口 delta 掉到 0 / 很低就是卡顿窗口。
//     ★ 为什么标签用累计偏移：宿主日志对**连续完全相同的行**去重（`PluginHost::log` 的 `last_log_`）
//       ⇒ 标签恒为 `+500` 时，一串"这一窗口没有新样本"的行（calls / total / max 全不动）会被整段
//       吞掉，而那正是要看**掉帧窗口**。偏移让每行天然唯一，去重不会吃掉测点。
//     ★ 为什么一个窗口**只打一行**（不是每注册项一行）：插件日志有**全程 100 行**上限
//       （`PluginHost::kLogLineLimit`）。4 插件 × 16 窗口 = 64 行 + 载入链 / `ctx.at` / 其它插件
//       自己的行 ⇒ 实测 102 行、`已达上限 100 行`，**尾部窗口与 `W_ALL` 被静默丢弃**。
//       一行一窗口 = 16 行（实测整轮 ~55 行，留足余量）。
//     ★ `max` 列是**W0 起累计**的最大单次（`maxNs` 不可减；要窗口内极值只能看相邻窗口的增量变化）。
//   · 采样完打一次 `W_ALL`（= 16 个窗口增量之和 = 最后一次快照 − click 后基线），然后 `exit(0)`。
//   · ★ **没开 `--plugin-profile` 不抛**：`available === false` 时打一行 warn、跳过**所有** profile
//     调用（`plugins()` / `resetPlugins()` 会 TypeError），move / click / 8 s 存活照常 ⇒ exit 0
//     （这样路由不带 flag 也能当功能档用）。
//
// 用法（cwd = apps/emulator-lift；私有 appdata 从 `.appdata` 复制，⛔ 不写 `saves/` / `.appdata`）：
//   ./out/amayui-cli.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
//     --game-dir ../../links/install --appdata ../../.tmp/plugin-profile/appdata \
//     --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info \
//     --plugin-profile --plugin scenario-save25-field [--plugin hud] [--plugin field-point-visible] \
//     [--plugin vortex-hud]
//   ★ **本路由硬编码 slot 23 / expect `FIELD.BIN` / 点 (640,550)**；要换变体就**复制路由或改常量**
//     —— ⛔ 不读 `<--appdata>/plugin-config.json`、⛔ 不吃 `--plugin-param`（scenario 类型不需要参数；
//     HUD / fpv 的配置走 appdata）。
//
// 判据（"点击之后能继续"）：点完**再活 8 s（= 采样窗口）** ⇒ `ctx.exit(0)`；期间进程没了 ⇒ stderr 的
//   `stop :` 就是现场。关键日志行：
//     `load-save: reached FIELD.BIN (slot 23)` ·
//     `scenario-save25: FIELD 主轮询体到了 ⇒ move (640,550)` ·
//     `scenario-save25: click (640,550)` ·
//     `scenario-save25: 点击之后 +8000 ms 仍在跑` ⇒ `stop : plugin-exit` + 宿主 exit 0。
//   ⛔ 本路由**不**断言"点击被消费 / 触发了移动"（(640,550) 没有任何仓库内语义证据）：
//     判据只有"move/click 发出去了 + Run 没崩 + 活过窗口"。
//
// ★ **AOT 窗口 profile**（第三个用途，2026-12-12）：`ctx.profile.begin("save25-click")` 夹住
//   click → 8 s 采样 → `profile.end()`，给 IR/调度评估补"每回合的 AOT 派发数"。窗口表 =
//   `=== profile window: save25-click ===`（`iter` / `lift_dyn` / `coverage` 等）；**`--profile` 开档**时
//   紧跟 `window-dispatch-top:` 一块，头部那个 `C 次派发`（`dispatch_window_calls`）是**精确**计数，
//   每 EA 的 `派发=` 才是 stride 1/4096 的采样还原。⛔ 它**不是**任何性能判据（AGENTS §12.5）。

import type { ProfileCounters, ProfilePlugin, PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitPosition, awaitWhere } from "../lib/chains/gates.ts";
import { FIELD_MAIN_LOOP_HI, FIELD_MAIN_LOOP_LO } from "../lib/engine/positions/FIELD.ts";
import { loadSave } from "../lib/chains/save.ts";

/** 本插件的注册名（也是 `plugins()` 里要**排除**的那一行：场景自己不参与分析）。 */
const PLUGIN_NAME = "scenario-save25-field";

// 槽 23 = 存档 `SAVE23.DAT`（页号由 `loadSave` 自己读 `0x138e` 判断；这份 `SAVE.DAT` 的持久页 = 2
// ⇒ slot 23 在进屏那页，一次翻页都不发生）。
const SLOT: number = 25;

// 载入**落点**（工具不猜）：SAVE23 落在 FIELD 地图。
const EXPECT: string[] = ["FIELD.BIN"];

// 点击点（用户报的坐标；1280×720 参考系，原样照抄 —— ⛔ 不要按"看起来像"改）。
const CLICK_X = 940;
const CLICK_Y = 360;

// 等"地图就绪"（FIELD 主轮询体）的上限；加载实测 ~10 s 级（SAVE23 7.4 MB，比 save10 大）。
const READY_TIMEOUT_MS = 60000;

// 采样窗口：16 × 500 ms = 8000 ms（窗长固定，4 组必须同值 ⇒ 增量读数可比）。
const SAMPLE_INTERVAL_MS = 500;
const SAMPLE_COUNT = 16;

/** 一个注册项某一类入口的计数快照（只留本文件用得到的三格）。 */
interface Counters {
    calls: number;
    totalNs: number;
    maxNs: number;
}

/** 一个注册项的**纯 JS 拷贝**（快照之间不共享宿主对象 ⇒ 增量可以做减法）。 */
interface Row {
    index: number;
    name: string;
    builtin: boolean;
    start: Counters;
    tick: Counters;
    render: Counters;
}

/** ns → ms 的 3 位小数（日志 / 报告同一格式；⛔ 不折算成 µs —— 小值会显示成 0）。 */
function ms3(ns: number): string {
    return (ns / 1e6).toFixed(3);
}

/** 拷一格计数（`plugins()` 每次调用新建对象，直接存住也行；显式拷贝只为了形状固定）。 */
function copyCounters(c: ProfileCounters): Counters {
    return { calls: c.calls, totalNs: c.totalNs, maxNs: c.maxNs };
}

/**
 * `ctx.profile.plugins()` 的快照（**按 index 对齐**的纯 JS 数组；不在这里过滤 —— 过滤在打印处做，
 * 这样 `prev[row.index]` 的下标 == `index`，不会因为少一行而错位）。
 *
 * @param rows `t.profile.plugins()` 的返回值（已结算样本的累计）。
 */
function snapshot(rows: readonly ProfilePlugin[]): Row[] {
    const out: Row[] = [];
    for (const r of rows) {
        out.push({
            index: r.index,
            name: r.name,
            builtin: r.builtin,
            start: copyCounters(r.start),
            tick: copyCounters(r.tick),
            render: copyCounters(r.render),
        });
    }
    return out;
}

/**
 * 一行的三类入口增量：`<calls_delta>/<total_ms_delta>/<max_ms累计>`。
 *
 * @param cur 本窗口的计数。
 * @param prev 上一次快照的计数；`undefined` = 基线是"全 0"（W0）。
 */
function countersText(cur: Counters, prev: Counters | undefined): string {
    const dc = prev === undefined ? cur.calls : cur.calls - prev.calls;
    const dt = prev === undefined ? cur.totalNs : cur.totalNs - prev.totalNs;
    return `${dc}/${ms3(dt)}/${ms3(cur.maxNs)}`;
}

/**
 * 打一个窗口的**一行**（每个注册项一个 `#<i> <name> …` 段，用 ` | ` 分隔；**排除场景自己**，
 * `settings` 照打并带 `builtin` 标记 —— 分析时两者都排除）。
 *
 * 行形（`label` = `W0` / `+1500` / `W_ALL`）：
 *   `scenario-save25: <label> #<i> <name>[ builtin] render=<c>/<ms>/<max> tick=… start=… | #<j> …`
 *
 * ★ 为什么一个窗口**只打一行**（而不是每注册项一行）：宿主的插件日志有**全程 100 行**上限
 *   （`PluginHost::kLogLineLimit`）且**连续重复去重**。4 个插件 × 16 窗口 = 64 行，加上载入链 /
 *   `ctx.at` / 其它插件自己的行就顶满 100 ⇒ 尾部窗口与 `W_ALL` 会被**静默丢弃**
 *   （实测：每注册项一行的版本 = 102 行，`已达上限 100 行`，`W_ALL` 没了）。一行一窗口 = 16 行。
 *
 * @param label 窗口标签（`W0` / `+<距 click 的累计 ms>` / `W_ALL`）。
 * @param rows 本窗口快照。
 * @param prev 上一次快照（**同一时间基线**；空数组 = 从 0 起算）。
 */
function logProfileWindow(label: string, rows: readonly Row[], prev: readonly Row[]): void {
    const parts: string[] = [];
    for (const row of rows) {
        if (row.name === PLUGIN_NAME) continue; // 场景自己：分析时排除
        let p: Row | undefined;
        if (row.index < prev.length) p = prev[row.index];
        const builtin = row.builtin ? " builtin" : "";
        parts.push(
            `#${row.index} ${row.name}${builtin}` +
                ` render=${countersText(row.render, p === undefined ? undefined : p.render)}` +
                ` tick=${countersText(row.tick, p === undefined ? undefined : p.tick)}` +
                ` start=${countersText(row.start, p === undefined ? undefined : p.start)}`,
        );
    }
    if (parts.length === 0) {
        log.info(`scenario-save25: ${label} （除场景自身外没有其它注册项）`);
        return;
    }
    log.info(`scenario-save25: ${label} ${parts.join(" | ")}`);
}

const plugin = {
    name: PLUGIN_NAME,
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info("scenario-save25: FIELD.BIN reached ⇒ 等主轮询体（地图就绪）");
            let tick = await awaitPosition(
                t,
                "FIELD.BIN",
                FIELD_MAIN_LOOP_LO,
                FIELD_MAIN_LOOP_HI,
                "scenario:field-ready",
                READY_TIMEOUT_MS,
                "scenario-save25",
                "timeout",
            );

            // ---- profiler 窗口从这里开始：丢弃 TITLE / 读档阶段的账 ----
            // ★ `available === false`（没开 `--plugin-profile`）⇒ 打一行 warn 后**跳过所有** profile
            //   调用（`plugins()` / `resetPlugins()` 会 TypeError），功能路径照常。
            const profileOn = t.profile.available;
            let base: Row[] = [];
            if (profileOn) {
                t.profile.resetPlugins();
                const zero = snapshot(t.profile.plugins());
                log.info(
                    "scenario-save25: W0 = reset 之后、move 之前（应为全 0；max 列是 W0 起累计，" +
                        `采样窗口 = ${SAMPLE_COUNT} × ${SAMPLE_INTERVAL_MS} ms）`,
                );
                logProfileWindow("W0", zero, []);
            } else {
                log.warn(
                    "scenario-save25: per-plugin profile 没开（缺 --plugin-profile）⇒ 跳过所有 profile 读数；" +
                        "move / click / 8 s 存活照常执行",
                );
            }

            log.info(`scenario-save25: FIELD 主轮询体到了 ⇒ move (${CLICK_X},${CLICK_Y})`);
            tick.input.move(CLICK_X, CLICK_Y);
            tick = await awaitWhere(
                t,
                { script: "FIELD.BIN" },
                "scenario:hovered",
                READY_TIMEOUT_MS,
                "scenario-save25",
                "timeout",
            );
            // ---- 窗口 profile（AOT 派发计数）：click → exit 这一段，标签固定 `save25-click` ----
            // ★ 口径：`ctx.profile.begin/end` 夹住的窗口由宿主记账（`src/aot/window_prof.*`）。
            //   `iter`（trampoline 块边界迭代）与 `window-dispatch-top` 的 `C`（`dispatch_window_calls`）
            //   都是**精确**计数；`C` 只在 `--profile` 开档时才有（关档不追加那一块，⛔ 不输出假 0）。
            //   ⛔ 本窗口只量"每回合的 AOT 派发数"，不按它给任何性能判据。
            log.info("scenario-save25: 窗口 profile_begin(save25-click) ⇒ click 到 exit");
            t.profile.begin("save25-click");
            log.info(`scenario-save25: click (${CLICK_X},${CLICK_Y})`);
            tick.input.click(CLICK_X, CLICK_Y);

            // ---- click 之后的采样窗口（基线 = click 那一拍刚过的累计）----
            let prev: Row[] = [];
            if (profileOn) {
                base = snapshot(t.profile.plugins());
                prev = base;
                log.info(
                    `scenario-save25: 采样开始（${SAMPLE_COUNT} 次 × ${SAMPLE_INTERVAL_MS} ms；` +
                        "每行 = 相对上一次快照的增量）",
                );
                // W_CLICK = W0 → click 这一段的累计（move + 一拍 + click 的代价；不属于 8 s 窗口）。
                logProfileWindow("W_CLICK", base, []);
            }
            for (let i = 0; i < SAMPLE_COUNT; i += 1) {
                // ★ 8 s 的墙钟延迟**总是**走（没开 profile 时也一样）——那是"点完还活着"的判据。
                await t.delay(SAMPLE_INTERVAL_MS);
                if (!profileOn) continue;
                const cur = snapshot(t.profile.plugins());
                // 标签 = 距 click 的**累计偏移**（`+500` / `+1000` / …；相邻两行差 = 窗口长度）。
                logProfileWindow(`+${(i + 1) * SAMPLE_INTERVAL_MS}`, cur, prev);
                prev = cur;
            }
            if (profileOn) {
                // W_ALL = 16 个窗口增量之和（= 最后一次快照 − click 后基线）。
                logProfileWindow("W_ALL", snapshot(t.profile.plugins()), base);
            }
            log.info(
                `scenario-save25: 点击之后 +${SAMPLE_COUNT * SAMPLE_INTERVAL_MS} ms 仍在跑` +
                    `（${SAMPLE_COUNT} × ${SAMPLE_INTERVAL_MS} ms 采样完）`,
            );
            // 收口窗口（click → 这里）；窗口表直接打到 stdout（`=== profile window: save25-click ===`）。
            log.info("scenario-save25: 窗口收口 profile_end(save25-click)");
            t.profile.end();
            t.exit(0, "scenario-save25: survived");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
