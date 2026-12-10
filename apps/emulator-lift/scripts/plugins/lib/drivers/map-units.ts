// scripts/plugins/lib/map-units.ts —— **单位 ↔ 地图（静态候选）**的查询包装
//
// 数据本体只有一份：`./map-units.generated.ts`（由 `tools/map-units.mjs --write` 生成，⛔ 别手改）。
// 本文件只建索引 + 包装查询，⛔ **不复制任何数据**（改数据 = 改视图 + 重跑生成器）。
//
// 口径：
//   · **静态候选**：从 `dist/views/data/*STINIT.BIN.txt` 的地图块（`eq … b222 <mapNo>`）与单位槽
//     （`mov (global-int 14DD41..14DD5D) <unitId>`）读出"这张图的初始化会摆这些单位"。
//     **不应用**存档进度 / 发现状态过滤（`13D7` / `14DF3E` 等）⇒ 真实是否刷出来、是否可见，
//     还要运行期按进度过滤（见 `.tmp/allmap/static.md` §3.3 / `.tmp/stinit-exec/eval.md` §5）。
//   · 名字来自 `*STINIT2.BIN.txt` 的 `set-string (global-string 0x121E2 + mapNo)`；
//     它是**池里的引擎文本**，不是界面字形（字形由宿主主 face 决定）⇒ 本库不做字符映射。
//   · 六份 STINIT 变体取并集（少扫一份会漏图）；`$N$` 加装包按 overlay 优先（冲突由生成器报告）。
//
// 怎么查（构建期，不跑游戏）：
//   `node tools/map-units.mjs --unit 0x14a`
//   `node tools/map-units.mjs --check`（生成物是否过期）
//
// ⚠ 运行期沙箱**没有 `Map`**（也**没有 `RegExp` / `JSON`**；`quickts` 挡不住这类"沙箱缺内建"，只在
//   装载 / 首个 Run 回调时报 `Map is not defined` —— 2026-12-06 实测）⇒ 本文件只用**数组**做索引：
//   `NAME_BY_ID[id]` / `MAPS_BY_UNIT[id]` / `UNITS_BY_MAP[id]`（稀疏数组，id 直接当下标）。
// ⛔ 本文件不许出现裸 `0x…` 字面量（`tools/test/script-map.test.mjs` 会判红）。

import { MAP_NAMES, UNIT_MAPS } from "./map-units.generated.ts";

/** 一张地图：`id` = mapNo；`name` = 池里的引擎文本（可能为空串 = 没有名字记录）。 */
export interface MapRef {
    readonly id: number;
    readonly name: string;
}

/** `mapNo → 名字`（构建一次；生成物已按 id 排序）。稀疏数组：下标 = mapNo。 */
const NAME_BY_ID: (string | undefined)[] = [];
for (const entry of MAP_NAMES) NAME_BY_ID[entry.id] = entry.name;

/** `unitId → mapIds`（生成物已按 unitId / mapIds 排序）。稀疏数组：下标 = unitId。 */
const MAPS_BY_UNIT: (readonly number[] | undefined)[] = [];
for (const entry of UNIT_MAPS) MAPS_BY_UNIT[entry.unitId] = entry.mapIds;

/** `mapNo → unitIds`（反查索引；按生成物的 unitId 升序 push ⇒ 结果天然升序）。下标 = mapNo。 */
const UNITS_BY_MAP: (number[] | undefined)[] = [];
for (const entry of UNIT_MAPS) {
    for (const mapId of entry.mapIds) {
        const units = UNITS_BY_MAP[mapId];
        if (units === undefined) UNITS_BY_MAP[mapId] = [entry.unitId];
        else units.push(entry.unitId);
    }
}

/**
 * 该单位的**静态候选地图**（`STINIT` 初始化会把它摆进单位槽的所有图；`unitId` 没有记录 ⇒ 空数组，⛔ 不抛）。
 *
 * ★ 顺序 = `mapIds` 升序（生成物保证）；名字取不到时 `name` = `""`。
 * ★ ⛔ 这不是"当前存档里能看到"——进度 / 发现状态过滤是运行期的事：
 *   `SELSTAGE label_000036D0` 的 A–G 条会逐槽判（`routes/scenario-save19-map-unit-query.ts` 复刻它）。
 *   ⇒ 本函数返回的是**候选超集**（会用这些图逐个 `SETSTAGE` 后再过滤）。
 *
 * @param unitId 单位 id（池下标式 1-based id）。
 */
export function candidateMapsForUnit(unitId: number): readonly MapRef[] {
    const ids = MAPS_BY_UNIT[unitId];
    if (ids === undefined) return [];
    const out: MapRef[] = [];
    for (const id of ids) out.push({ id, name: NAME_BY_ID[id] ?? "" });
    return out;
}

/**
 * 该地图的 STINIT 单位槽里写了哪些单位（去重、升序；没有记录 ⇒ 空数组）。
 *
 * @param mapId 地图号（`b222` 的值）。
 */
export function unitsForMap(mapId: number): readonly number[] {
    return UNITS_BY_MAP[mapId] ?? [];
}

/**
 * 地图名（池里的引擎文本）；没有名字记录 ⇒ `undefined`（⛔ 不返回 `""` ——
 * 那与"名字是空串"不可区分，会把"没有这张图"伪装成"这张图没名字"）。
 *
 * @param mapId 地图号（`b222` 的值）。
 */
export function mapName(mapId: number): string | undefined {
    return NAME_BY_ID[mapId];
}
