// scripts/plugins/routes/scenario-save19-map-unit-query.ts —— **复现驱动**（⛔ 不是发行插件）
//
// 干什么：载入存档 19 → 停在 ALLMAP 世界地图 → 对该单位的**静态候选地图**逐张
//   `mov (global-int b222) <map>` + `call-script SETSTAGE`（用**构建期预编译的 scriptlet 镜像**
//   `LOAD_STAGE_PLAN`，⛔ 不是运行期 `tick.scriptlet(ops)`）→ 用当前存档的 **SELSTAGE 过滤链**
//   `label_000036D0` 判「这张图的出現ユニット列表里会不会出现它」→ 最后把 `b222` 还原。
//
// 形状：
//   ① `bootToTitle` → `loadSave(t, 19, { expect: ["ALLMAP.BIN"] })`（SAVE19 落在 ALLMAP）；
//   ② 等 1 s 让 ALLMAP 主轮询体转起来 → 在 `ALLMAP_SCRIPTLET_JMP_POS`（每轮都执行的 `jmp`）上
//      装**一条** `ctx.at`；每次命中 = 主循环又转了一圈；
//   ③ 命中 N 次 ⇒ 提交第 N 张候选图（`tick.scriptletImage(LOAD_STAGE_PLAN, {paramOffset, paramValue})`）；
//      命中 N+1 次 ⇒ SETSTAGE 已经返回（尾条 jmp 回到 `label_000015a8`），读该图的「每图驻留」表判过滤；
//   ④ 最后一张读完的那一拍：`tick.edit.global.set("int", 0xB222, oldB222)`（还原）→ `exit(0)`。
//
// ★ 为什么**必须**在 `ctx.at` 的 Tick 上提交：宿主 `tick.scriptlet` / `scriptletImage` 的入口门
//   要求"本拍命中的是 `0x8C jmp`"；`ctx.once` 的 Tick 拿不到那条入口（与 scriptlet POC 同一条口径）。
//   状态机整个跑在 at handler 里（同步），task 只等"最后一拍"的 promise —— 这样每次
//   `scriptletImage` 用的都是**产生它的那次入口**的 Tick，不会跨 entry 变成 stale。
//
// ★ 为什么入口是 `ALLMAP_SCRIPTLET_JMP_POS`（`jmp label_000015a8`，主轮询体尾）：
//   ALLMAP 进屏后只有这一条 `jmp` 每轮执行（`get-input-type` / 两个 `jcc` / `sleep 1` 之后）；
//   init 段的 `jmp` 只在进屏时走一次 ⇒ 用它们会静默空等。
//
// 过滤链（**逐条照 `SELSTAGE.BIN.txt:864-1012` 的原文**；读数对照 `.tmp/allmap/verify-ulgar.md` §4）：
//   A `14DD40[slot] > 0`；
//   B `529CCC[uid] != 0 && 54524C[uid] == 0`；
//   C `(14DCC8[slot] & (1 << A9BB)) == 1`；
//   D `(14DCE6[slot] & (1 << BA08[map])) == 0`；
//   E 否决当 `(14DCE6[slot] & 4) == 4` 且 `DF364[map][slot] > 0`；
//   F `14DE6C[slot][k] > 0`（k=0..6）⇒ `13D7[v-1] == 1`；
//   G `14DF3E[slot][k] > 0`（k=0..4）⇒ `13D7[v-1] != 1`。
//   ⇒ 任一槽全过 = visible；否则 reason = 第一个失败槽的第一条失败（`not-slotted` = SETSTAGE 没摆这个单位）。
//   ⚠ F 是 `== 1`、G 是 `!= 1`（方向相反）；D 与 E 读同一张 `14DCE6[slot]`。
//   ⚠ 这些表是 `SETSTAGE` 清 + `STINIT` 填的「每图驻留」表 ⇒ 每张图都必须先提交 SETSTAGE 再读。
//
// 位置锚：`ALLMAP_SCRIPTLET_JMP_POS`（`lib/engine/positions/ALLMAP.ts` 生成物；锚在
//   `tools/script-positions.json`）。⛔ 不在这里裸写 `pos` / global id（`tools/test/script-map.test.mjs`）。
//
// 用法（cwd = 仓库根；`--appdata` 必须是**副本**，⛔ 不写 `saves/`）：
//   # 私有 appdata：把 saves/SAVE19.DAT|.STH 复制到
//   #   <appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/ 下
//   apps\emulator-lift\out\amayui-cli.exe --game-dir links\install --appdata .tmp\map-unit\appdata `
//     --present headless --skip-logo --audio off --time-limit 240 `
//     --plugin scenario-save19-map-unit-query
//
// 判据（headless）：exit 0；stderr 有 `driver: unit=0x14a candidates=10 ...`、每个候选一行
//   `driver: map 0x… (…) "…" visible=… reason=…`、`driver: b222 restored`、`stop : plugin-exit`；
//   ⛔ 无 `gate timeout`。`applied=false` / 宿主缺 `tick.scriptletImage` ⇒ `exit(5)` 并点名。
//   ★ **活口判据**：`SETSTAGE` / `STINIT` 只读 `b222`、从不清它 ⇒ 下一次同点命中时 `b222` 必须
//     还等于我们提交的 map；不等 ⇒ 载荷没执行 / 镜像写错了目标 global ⇒ `exit(5)`
//     （`driver: scriptletImage 没有执行`），⛔ 不把空表误报成 `reason=not-slotted`。
//
// ⚠ 单位 id 是**硬编码**的（scenario 路由的既定口径：要换单位就复制本文件 / 改常量）：
//   `UNIT_ID = 330`（= `0x14A` 雷精獣ギルラム；候选表 = `lib/map-units.generated.ts` 的静态索引）。

import type { PluginModule, Receipt, RunCtx, Tick } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { FIELD_CURRENT_MAP_GLOBAL_ID } from "../lib/engine/globals/field.ts";
import {
    GOT_FLAG_GLOBAL_ID,
    SELSTAGE_UNIT_A_BIT_GLOBAL_ID,
    SELSTAGE_UNIT_A_MASK_GLOBAL_ID,
    SELSTAGE_UNIT_B_BLOCKED_GLOBAL_ID,
    SELSTAGE_UNIT_B_REQUIRED_GLOBAL_ID,
    SELSTAGE_UNIT_D_BIT_TABLE_GLOBAL_ID,
    SELSTAGE_UNIT_D_MASK_GLOBAL_ID,
    SELSTAGE_UNIT_E_ROW_WIDTH,
    SELSTAGE_UNIT_E_TABLE_GLOBAL_ID,
    SELSTAGE_UNIT_F_ROW_WIDTH,
    SELSTAGE_UNIT_F_TABLE_GLOBAL_ID,
    SELSTAGE_UNIT_G_ROW_WIDTH,
    SELSTAGE_UNIT_G_TABLE_GLOBAL_ID,
    SELSTAGE_UNIT_SLOT_FIRST,
    SELSTAGE_UNIT_SLOT_GLOBAL_ID,
    SELSTAGE_UNIT_SLOT_LAST,
    SELSTAGE_UNIT_SPAWN_GLOBAL_ID,
} from "../lib/engine/globals/selstage.ts";
import { readIntGlobal } from "../lib/engine/read.ts";
import { hex } from "../lib/format.ts";
import { candidateMapsForUnit } from "../lib/drivers/map-units.ts";
import type { MapRef } from "../lib/drivers/map-units.ts";
import { loadSave } from "../lib/chains/save.ts";
import { ALLMAP_SCRIPTLET_JMP_POS } from "../lib/engine/positions/ALLMAP.ts";
import { submitLoadStage } from "../lib/drivers/load-stage-plan.ts";

/** 存档槽 19（`SAVE19.DAT`）。 */
const SLOT = 19;
/** 载入**落点**（工具不猜）：SAVE19 落在 ALLMAP 世界地图。 */
const EXPECT: string[] = ["ALLMAP.BIN"];
/** 宿主 marker 的精确拼写（`ctx.at` 的 `script` 是精确 `==`）。 */
const SCRIPT_ALLMAP = "ALLMAP.BIN";
/** 目标单位：`0x14A` 雷精獣ギルラム（候选 = 静态索引里那 10 张图）。 */
const UNIT_ID = 330;
/** 载入完成 → 主轮询体稳定：给 ALLMAP 一拍墙钟再装订阅（进屏段的大表已建好）。 */
const ALLMAP_SETTLE_MS = 1000;
/** 单次 pass 的失败截止（一次 pass ≈ 一轮 `sleep 1` 轮询；SETSTAGE 是同步 `exit`，不会长跑）。 */
const PASS_TIMEOUT_MS = 60000;
/** E 条固定检查的位（`(14DCE6[slot] & 4) == 4` 才可能被 `DF364` 否决）。 */
const E_DENY_MASK = 4;

/** 一个单位槽的完整读数 + 判定（`firstFail = ""` = 全过）。 */
interface SlotVerdict {
    readonly slot: number;
    readonly unitId: number;
    readonly passed: boolean;
    /** `"A".."G"`；`""` = 全过。 */
    readonly firstFail: string;
    readonly aUnit: number;
    readonly bRequired: number;
    readonly bBlocked: number;
    readonly cMask: number;
    readonly aBit: number;
    readonly dMask: number;
    readonly dBits: number;
    readonly eTable: number;
    readonly f: readonly number[];
    readonly fFlags: readonly number[];
    readonly g: readonly number[];
    readonly gFlags: readonly number[];
}

/** 一张候选图的判定。 */
interface MapVerdict {
    readonly map: MapRef;
    readonly visible: boolean;
    /** `"all"` = 有槽全过；`"not-slotted"` = SETSTAGE 没把该单位摆进槽；否则 = 第一个失败槽的失败条。 */
    readonly reason: string;
    /** `14DD23`（= `14DD22[1]`）：`STINIT` 少数地图块会写 1；只作读数旁证。 */
    readonly spawn1: number;
    /** 持有该单位的槽（升序）。 */
    readonly slots: readonly number[];
    readonly details: readonly SlotVerdict[];
}

/**
 * 取 `value` 的第 `bit` 位（位号来自 guest global，值必须是 0..31）。
 *
 * ★ 位号越界 ⇒ **TypeError**（读数不是位号 / 表没装好）：⛔ 不按 JS 的 `>>>` 取模静默算错。
 *
 * @param value 位掩码。
 * @param bit 位号（0..31）。
 * @param what 报错文案里的来源。
 */
function bitAt(value: number, bit: number, what: string): boolean {
    if (!Number.isInteger(bit) || bit < 0 || bit > 31) {
        throw new TypeError(`map-unit-query: ${what} 的位号越界（${bit}；合法 0..31）`);
    }
    return ((value >>> bit) & 1) === 1;
}

/**
 * 判一个持有目标单位的槽（`SELSTAGE label_000036D0` 的 A–G 条）。
 *
 * ★ 全部读数**先读齐**再判（日志里要能看见每一格的数）；判定顺序 = 脚本顺序，取**第一条失败**。
 *
 * @param ctx RunCtx（只读 global）。
 * @param mapId 当前已 `SETSTAGE` 的地图号（`b222`）。
 * @param slot 单位槽号（1..29）。
 */
function judgeSlot(ctx: RunCtx, mapId: number, slot: number): SlotVerdict {
    const aUnit = readIntGlobal(ctx, SELSTAGE_UNIT_SLOT_GLOBAL_ID + slot);
    const bRequired = readIntGlobal(ctx, SELSTAGE_UNIT_B_REQUIRED_GLOBAL_ID + aUnit);
    const bBlocked = readIntGlobal(ctx, SELSTAGE_UNIT_B_BLOCKED_GLOBAL_ID + aUnit);
    const cMask = readIntGlobal(ctx, SELSTAGE_UNIT_A_MASK_GLOBAL_ID + slot);
    const aBit = readIntGlobal(ctx, SELSTAGE_UNIT_A_BIT_GLOBAL_ID);
    const dMask = readIntGlobal(ctx, SELSTAGE_UNIT_D_MASK_GLOBAL_ID + slot);
    const dBits = readIntGlobal(ctx, SELSTAGE_UNIT_D_BIT_TABLE_GLOBAL_ID + mapId);
    const eTable = readIntGlobal(
        ctx,
        SELSTAGE_UNIT_E_TABLE_GLOBAL_ID + mapId * SELSTAGE_UNIT_E_ROW_WIDTH + slot,
    );
    // F 条：14DE6C[slot][k]（行宽 7）—— 每个 v > 0 要求 13D7[v-1] == 1。
    const f: number[] = [];
    const fFlags: number[] = [];
    for (let k = 0; k < SELSTAGE_UNIT_F_ROW_WIDTH; k += 1) {
        const v = readIntGlobal(ctx, SELSTAGE_UNIT_F_TABLE_GLOBAL_ID + slot * SELSTAGE_UNIT_F_ROW_WIDTH + k);
        f.push(v);
        fFlags.push(v > 0 ? readIntGlobal(ctx, GOT_FLAG_GLOBAL_ID + v - 1) : -1);
    }
    // G 条：14DF3E[slot][k]（行宽 5）—— 每个 v > 0 要求 13D7[v-1] != 1。
    const g: number[] = [];
    const gFlags: number[] = [];
    for (let k = 0; k < SELSTAGE_UNIT_G_ROW_WIDTH; k += 1) {
        const v = readIntGlobal(ctx, SELSTAGE_UNIT_G_TABLE_GLOBAL_ID + slot * SELSTAGE_UNIT_G_ROW_WIDTH + k);
        g.push(v);
        gFlags.push(v > 0 ? readIntGlobal(ctx, GOT_FLAG_GLOBAL_ID + v - 1) : -1);
    }

    let firstFail = "";
    if (aUnit <= 0) {
        firstFail = "A";
    } else if (!(bRequired !== 0 && bBlocked === 0)) {
        firstFail = "B";
    } else if (!bitAt(cMask, aBit, "14DCC8/A9BB")) {
        firstFail = "C";
    } else if (bitAt(dMask, dBits, "14DCE6/BA08")) {
        firstFail = "D";
    } else if ((dMask & E_DENY_MASK) === E_DENY_MASK && eTable > 0) {
        firstFail = "E";
    } else {
        for (let k = 0; k < f.length; k += 1) {
            if (f[k] > 0 && fFlags[k] !== 1) {
                firstFail = "F";
                break;
            }
        }
        if (firstFail === "") {
            for (let k = 0; k < g.length; k += 1) {
                if (g[k] > 0 && gFlags[k] === 1) {
                    firstFail = "G";
                    break;
                }
            }
        }
    }
    return {
        slot,
        unitId: aUnit,
        passed: firstFail === "",
        firstFail,
        aUnit,
        bRequired,
        bBlocked,
        cMask,
        aBit,
        dMask,
        dBits,
        eTable,
        f,
        fFlags,
        g,
        gFlags,
    };
}

/**
 * 判一张**已 `SETSTAGE` 过**的图：扫 29 个槽，只对持有目标单位的槽跑过滤链。
 *
 * @param ctx RunCtx。
 * @param map 静态候选（id / 名字）。
 */
function judgeMap(ctx: RunCtx, map: MapRef): MapVerdict {
    const spawn1 = readIntGlobal(ctx, SELSTAGE_UNIT_SPAWN_GLOBAL_ID + SELSTAGE_UNIT_SLOT_FIRST);
    const slots: number[] = [];
    const details: SlotVerdict[] = [];
    for (let slot = SELSTAGE_UNIT_SLOT_FIRST; slot <= SELSTAGE_UNIT_SLOT_LAST; slot += 1) {
        const unitId = readIntGlobal(ctx, SELSTAGE_UNIT_SLOT_GLOBAL_ID + slot);
        if (unitId !== UNIT_ID) continue;
        slots.push(slot);
        details.push(judgeSlot(ctx, map.id, slot));
    }
    let visible = false;
    for (const detail of details) {
        if (detail.passed) {
            visible = true;
            break;
        }
    }
    const reason = visible
        ? "all"
        : details.length === 0
          ? "not-slotted"
          : details[0].firstFail;
    return { map, visible, reason, spawn1, slots, details };
}

/** 一条槽的日志（含逐格读数；hex 只用于 0x 项，十进制位号原样）。 */
function describeSlot(detail: SlotVerdict): string {
    const f = detail.f
        .map((v, k) => (v > 0 ? `${hex(v)}→${detail.fFlags[k] === 1 ? "1" : "0"}` : "0"))
        .join(",");
    const g = detail.g
        .map((v, k) => (v > 0 ? `${hex(v)}→${detail.gFlags[k] === 1 ? "1" : "0"}` : "0"))
        .join(",");
    return (
        `slot=${detail.slot} uid=${hex(detail.unitId)} ` +
        `B=${detail.bRequired}/blocked=${detail.bBlocked} ` +
        `C=${hex(detail.cMask)}&bit${detail.aBit} ` +
        `D=${hex(detail.dMask)}&bit${detail.dBits} E=${detail.eTable} ` +
        `F=[${f}] G=[${g}] fail=${detail.firstFail === "" ? "ok" : detail.firstFail}`
    );
}

/** 一条图的日志（`visible` / `reason` / 槽表 / `14DD23`）。 */
function describeMap(verdict: MapVerdict): string {
    const slots = verdict.slots.length === 0 ? "[]" : `[${verdict.slots.join(",")}]`;
    return (
        `map ${hex(verdict.map.id)} (${verdict.map.id}) "${verdict.map.name}" ` +
        `visible=${String(verdict.visible)} reason=${verdict.reason} slots=${slots} ` +
        `14DD23=${hex(verdict.spawn1)}`
    );
}

/** `Receipt` 的失败码（日志用）。 */
function receiptCode(receipt: Receipt | null | undefined): string {
    if (receipt === null || receipt === undefined || typeof receipt !== "object") return "no_receipt";
    return receipt.code === undefined ? "none" : String(receipt.code);
}

const plugin = {
    name: "scenario-save19-map-unit-query",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            // ① 启动到 TITLE → 读档 19（落点 ALLMAP）。
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(`driver: ALLMAP.BIN reached (slot ${SLOT}) ⇒ 等 ${ALLMAP_SETTLE_MS} ms 主轮询体`);
            await t.delay(ALLMAP_SETTLE_MS);

            const candidates = candidateMapsForUnit(UNIT_ID);
            const oldB222 = readIntGlobal(t, FIELD_CURRENT_MAP_GLOBAL_ID);
            log.info(
                `driver: unit=${hex(UNIT_ID)} candidates=${candidates.length} ` +
                    `maps=[${candidates.map((m) => hex(m.id)).join(",")}] oldB222=${hex(oldB222)}`,
            );

            // ② 每轮 pass 的状态机（**全部同步**跑在 at handler 里；task 只等最后一拍）。
            //    pass 0 = 提交第 0 张；pass k = 读第 k-1 张 + 提交第 k 张；最后一张读完的那一拍 = 收口。
            const results: MapVerdict[] = [];
            let nextIndex = 0;
            let evaluating: MapRef | null = null;
            let failure: string | null = null;
            let subscription = -1;
            let settle: (() => void) | null = null;
            const finished = new Promise<void>((resolve) => {
                settle = resolve;
            });

            /** 收口（幂等）：把 task 从 `await Promise.race` 里放出来。 */
            const complete = (): void => {
                const resolve = settle;
                settle = null;
                if (resolve !== null) resolve();
            };

            /** 一次主循环到达 `jmp` 时的推进（同步）。 */
            const step = (tick: Tick): void => {
                if (settle === null || failure !== null) return;
                // 上一张图已 SETSTAGE 完毕（尾条 jmp 回到了主轮询体）⇒ 现在读到的就是它的表。
                if (evaluating !== null) {
                    // ★ **活口判据**：SETSTAGE（以及它调起的 STINIT）只**读** b222、从不清它 ⇒
                    //   载荷若真的按预期执行了，这一拍 b222 必须还等于我们提交的 map。不等 ⇒
                    //   载荷没执行 / 镜像写错了目标 global（2026-12-06 的实例：`0xB222` 的 u32 小端
                    //   写成 `b2 22` = 0x22B2 ⇒ mov 写到另一个 global，b222 一直是 0）⇒ 响亮失败，
                    //   ⛔ 不把空表误报成 `not-slotted`（那会把"镜像写错"伪装成"进度过滤"）。
                    const liveB222 = readIntGlobal(t, FIELD_CURRENT_MAP_GLOBAL_ID);
                    if (liveB222 !== evaluating.id) {
                        log.error(
                            `driver: scriptletImage 没有执行：b222=${hex(liveB222)} ≠ 期望 ${hex(evaluating.id)}` +
                                " ⇒ exit(5)",
                        );
                        failure = "driver: scriptletImage did not execute";
                        t.exit(5, failure);
                        complete();
                        return;
                    }
                    const verdict = judgeMap(t, evaluating);
                    results.push(verdict);
                    log.info(`driver: ${describeMap(verdict)}`);
                    for (const detail of verdict.details) log.info(`driver:   ${describeSlot(detail)}`);
                    evaluating = null;
                }
                if (nextIndex < candidates.length) {
                    const map = candidates[nextIndex];
                    nextIndex += 1;
                    let receipt: Receipt | null | undefined;
                    try {
                        receipt = submitLoadStage(tick, map.id);
                    } catch (err) {
                        const message = err instanceof Error ? err.message : String(err);
                        log.error(`driver: scriptletImage 提交失败 map=${hex(map.id)}：${message}`);
                        failure = "driver: scriptletImage unavailable";
                        t.exit(5, failure);
                        complete();
                        return;
                    }
                    const applied =
                        receipt !== null && typeof receipt === "object" && receipt.applied === true;
                    if (!applied) {
                        const code = receiptCode(receipt);
                        log.error(
                            `driver: scriptletImage 未施加 map=${hex(map.id)} code=${code}` +
                                `（accepted=${receipt !== null && typeof receipt === "object" ? String(receipt.accepted) : "?"}）`,
                        );
                        failure = `driver: scriptletImage not applied (map=${hex(map.id)}, code=${code})`;
                        t.exit(5, failure);
                        complete();
                        return;
                    }
                    evaluating = map;
                    return;
                }
                // 全部读完：还原 b222（写必须发生在**产生这个 Tick 的入口**内）。
                const receipt = tick.edit.global.set("int", FIELD_CURRENT_MAP_GLOBAL_ID, oldB222);
                const applied =
                    receipt !== null && typeof receipt === "object" && receipt.applied !== false;
                log.info(
                    `driver: b222 restored old=${hex(oldB222)} applied=${String(applied)}` +
                        (receipt !== null && typeof receipt === "object" && receipt.code !== undefined
                            ? ` code=${String(receipt.code)}`
                            : ""),
                );
                complete();
            };

            subscription = t.at(
                { script: SCRIPT_ALLMAP, pos: ALLMAP_SCRIPTLET_JMP_POS },
                (tick, next) => {
                    try {
                        step(tick);
                    } catch (err) {
                        // 读数 / 判定失败（global 读不到、位号越界…）⇒ 响亮收口；⛔ 不静默等超时。
                        const message = err instanceof Error ? err.message : String(err);
                        log.error(`driver: 读数 / 判定失败：${message}`);
                        if (failure === null) {
                            failure = "driver: judge failed";
                            t.exit(5, failure);
                        }
                        complete();
                    } finally {
                        next();
                    }
                },
            );

            // ③ 等最后一拍（或失败截止）。
            const timeout = t.delay(PASS_TIMEOUT_MS).then(() => "timeout");
            const winner = await Promise.race([finished.then(() => "done"), timeout]);
            t.off(subscription);
            if (failure !== null) return; // 已 exit(5)（宿主在块边界停）
            if (winner === "timeout") {
                log.warn(
                    `driver: gate timeout (allmap-passes)：${nextIndex}/${candidates.length} 张已提交，` +
                        `${results.length} 张已判`,
                );
                t.exit(5, "driver: gate timeout (allmap-passes)");
                return;
            }

            // ④ 汇总（逐图名 + 候选/可见计数；日志行预算：候选 ≤ 10、每图 ≤ 6 槽）。
            const visible = results.filter((r) => r.visible);
            log.info(
                `driver: unit=${hex(UNIT_ID)} candidates=${candidates.length} ` +
                    `visible=${visible.length} maps=[${visible.map((r) => hex(r.map.id)).join(",")}]`,
            );
            for (const verdict of results) {
                log.info(
                    `driver: result map ${hex(verdict.map.id)} (${verdict.map.id}) ` +
                        `"${verdict.map.name}" visible=${String(verdict.visible)} reason=${verdict.reason}`,
                );
            }
            t.exit(0, "scenario-save19-map-unit-query: done");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
