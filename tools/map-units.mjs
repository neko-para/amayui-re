#!/usr/bin/env node
/**
 * tools/map-units.mjs — 「单位 id → 它会出现的所有地图（静态）」索引的**唯一生成器**
 *
 * 也可独立跑：`node tools/map-units.mjs --unit 0x14a` / `--write` / `--check`
 *
 * 它解决的那件事：给定一个单位 id（例如 `0x14A` 雷精獣ギルラム），列出它在**静态数据**里
 * 会出现在哪些地图。数据本来就在 `STINIT` 的逐地图块里，但那是"按当前地图号执行"的脚本，
 * 运行期只能读到**当前这张图**（见 `.tmp/stinit-exec/eval.md`）⇒ 全量只能离线扫视图。
 *
 * 两个输入（都只读；⛔ 不改 `dist/views`）：
 *   · `dist/views/data/*STINIT.BIN.txt` —— 每张图一个块：
 *       `eq (local-int 0) (global-int b222) <mapNo>`（mapNo 是**十六进制**）
 *       块体里 `mov (global-int 14DD41..14DD5D) <unitId>` = 单位槽 1..29（0 = 空槽，跳过）。
 *     六份变体（base + `$1$..$5$`）是**并集**：同一张图可能只写其中几份的单位槽
 *     （实测 0x14A 的 8 张来自 base、2 张只来自 `$3$`）⇒ 少扫一份就会静默漏图。
 *   · `dist/views/data/*STINIT2.BIN.txt` —— 地图名：`set-string (global-string <raw>) "<name>"`，
 *     `raw = 0x121E2 + mapNo`。base + `$1$..$5$` 共用同一池空间（`gamedata-query.md` §97）；
 *     文件名带 `$N$` 的按"加装包（overlay）"处理：**同 mapNo 有不同名字时后扫到的（更高 `$N$`）优先**，
 *     并把冲突**报告**出来（⛔ 不静默取第一个）。
 *
 * 输出（入库件）：`apps/emulator-lift/scripts/plugins/lib/drivers/map-units.generated.ts`
 *   · `MAP_NAMES` = mapNo → 名字（按 id 排序）；
 *   · `UNIT_MAPS` = unitId → mapIds（按 unitId 排序；mapIds 升序）；
 *   · **全部十进制**（`script-map` 守卫不许 `lib/*.ts` 出现裸 `0x…` 字面量；注释里印池基址是允许的，
 *     守卫会先剥注释）。
 *
 * ★ 这是**静态候选**：只回答"这张图的 STINIT 初始化会摆这些单位"，**不应用**存档进度 /
 *   发现状态过滤（`13D7`、`14DF3E` 等）⇒ 真实是否刷出来、是否可见，还要运行期过滤。
 * ★ 名字是**池里的引擎文本**，不是界面字形（字形由宿主主 face 决定；本工具不做字符映射）。
 * ★ 收录判据 = 只收视图里能静态读出的（⛔ 不跑游戏、⛔ 不读存档）。
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

import { REPO_ROOT } from './lib/paths.mjs';

/** 视图目录（生成物，只读；`dist/` 是 gitignored 的本地产物）。 */
export const DATA_DIR = path.join(REPO_ROOT, 'dist', 'views', 'data');

/** 生成物（入库件；唯一写入口 = `--write`）。 */
export const GENERATED_TS = path.join(
    REPO_ROOT,
    'apps',
    'emulator-lift',
    'scripts',
    'plugins',
    'lib',
    'drivers',
    'map-units.generated.ts',
);

/** 单位槽表的基址：`mov (global-int 14DD40 + slot)`，slot 1..29（`0x14DD41..0x14DD5D`）。 */
export const UNIT_SLOT_BASE = 0x14dd40;
/** 单位槽 0 不用 / 29 个槽（`SELSTAGE` 的循环 `1..0x1D`；见 `.tmp/stinit-exec/eval.md` §1.3 G4）。 */
export const UNIT_SLOT_FIRST = 1;
export const UNIT_SLOT_LAST = 29;

/** 地图名字符串池基址：`raw = 0x121E2 + mapNo`。 */
export const MAP_NAME_POOL_BASE = 0x121e2;

/** 地图块入口（mapNo 是十六进制；视图里的立即数一律按十六进制读）。 */
const MAP_BLOCK_RE = /^eq \(local-int 0\) \(global-int b222\) ([0-9a-fA-F]+)$/;
/** 单位槽写：`mov (global-int <addr>) <unitId>`（两者都是十六进制）。 */
const UNIT_WRITE_RE = /^mov \(global-int ([0-9a-fA-F]+)\) ([0-9a-fA-F]+)$/;
/** 地图名：`set-string (global-string <raw>) "<name>"`。 */
const MAP_NAME_RE = /^set-string \(global-string ([0-9a-fA-F]+)\) "(.*)"$/;

const HELP = `tools/map-units.mjs —— 单位 ↔ 地图（静态候选）索引的生成器

  node tools/map-units.mjs --write            重新生成 lib/drivers/map-units.generated.ts（唯一写入口）
  node tools/map-units.mjs --check            生成结果 vs 磁盘逐字比较（不写盘；红 = 忘了 --write）
  node tools/map-units.mjs --unit 0x14a       打印该单位会出现的所有地图（id / 名 / 数量）
  node tools/map-units.mjs --help             本帮助

输入（只读）：dist/views/data/*STINIT.BIN.txt（地图块 + 单位槽 14DD41..14DD5D）
              dist/views/data/*STINIT2.BIN.txt（地图名 0x121E2 + mapNo）
输出（入库件）：apps/emulator-lift/scripts/plugins/lib/drivers/map-units.generated.ts

★ 静态候选：不应用存档进度 / 发现状态过滤（13D7 / 14DF3E 等）。
`;

/** 视图文件名里的 `$N$` 优先级（base = 0，`$1$` = 1 …）；未知形态 = 0。 */
function variantOrder(fileName) {
    const m = /^\$(\d+)\$/.exec(fileName);
    return m === null ? 0 : Number.parseInt(m[1], 10);
}

/** `*STINIT.BIN.txt`（⛔ 不含 `*STINIT2.BIN.txt`；两者后缀不同，`endsWith` 已能区分）。 */
export function isStinitView(name) {
    return name.endsWith('STINIT.BIN.txt');
}

/** `*STINIT2.BIN.txt`（名字池）。 */
export function isStinit2View(name) {
    return name.endsWith('STINIT2.BIN.txt');
}

/** 按 `$N$` 升序（base 在前）排；同优先级按文件名稳定排序。 */
function byVariant(a, b) {
    return variantOrder(a) - variantOrder(b) || a.localeCompare(b);
}

/** 读一份视图并按行切开（视图是 LF；容忍 CRLF）。 */
function readLines(fileName) {
    return fs.readFileSync(path.join(DATA_DIR, fileName), 'utf8').split(/\r?\n/);
}

/**
 * 扫一份 `STINIT` 视图：把每个 map 块的单位槽收进 `maps`。
 *
 * ★ 块边界 = `label_…` / `exit`（块尾 `jmp` 之后就是下一个 `label`）⇒ 见到它们就把 `mapId` 清空，
 *   ⛔ 不让"下一块之前"的行算到上一张图。空块（`$3$` 里的 `eq/jcc/jmp` 三行）不写单位槽，自然无贡献。
 *
 * @param {string} fileName 视图文件名（相对 `DATA_DIR`）。
 * @param {Map<number, {units:Set<number>, blockSources:Set<string>, pairSources:Map<number, Set<string>>}>} maps
 * @returns {number} 本文件写出的（去重后的）map-块数
 */
function scanStinitView(fileName, maps) {
    const seen = new Set();
    let mapId = null;
    for (const raw of readLines(fileName)) {
        const line = raw.trim();
        if (line.startsWith('label_') || line === 'exit') {
            mapId = null;
            continue;
        }
        const block = MAP_BLOCK_RE.exec(line);
        if (block !== null) {
            const id = Number.parseInt(block[1], 16);
            // mapNo 0 不是地图（1..0x3E8 才是）⇒ 不建条目。
            mapId = id > 0 ? id : null;
            if (mapId === null) continue;
            let entry = maps.get(mapId);
            if (entry === undefined) {
                entry = { units: new Set(), blockSources: new Set(), pairSources: new Map() };
                maps.set(mapId, entry);
            }
            entry.blockSources.add(fileName);
            seen.add(mapId);
            continue;
        }
        if (mapId === null) continue;
        const write = UNIT_WRITE_RE.exec(line);
        if (write === null) continue;
        const slot = Number.parseInt(write[1], 16) - UNIT_SLOT_BASE;
        if (slot < UNIT_SLOT_FIRST || slot > UNIT_SLOT_LAST) continue;
        const unitId = Number.parseInt(write[2], 16);
        if (unitId === 0) continue; // 0 = 空槽
        const entry = maps.get(mapId);
        entry.units.add(unitId);
        let sources = entry.pairSources.get(unitId);
        if (sources === undefined) {
            sources = new Set();
            entry.pairSources.set(unitId, sources);
        }
        sources.add(fileName);
    }
    return seen.size;
}

/**
 * 扫一份 `STINIT2` 视图，把地图名收进 `names`（overlay 优先；冲突记进 `conflicts`）。
 *
 * @param {string} fileName
 * @param {Map<number, {name:string, source:string}>} names
 * @param {{mapId:number, winner:{name:string, source:string}, loser:{name:string, source:string}}[]} conflicts
 * @returns {number} 本文件写出的名字条数
 */
function scanStinit2View(fileName, names, conflicts) {
    let count = 0;
    for (const raw of readLines(fileName)) {
        const m = MAP_NAME_RE.exec(raw.trim());
        if (m === null) continue;
        const mapId = Number.parseInt(m[1], 16) - MAP_NAME_POOL_BASE;
        if (!Number.isInteger(mapId) || mapId < 1) continue;
        const name = m[2];
        const existing = names.get(mapId);
        if (existing === undefined) {
            names.set(mapId, { name, source: fileName });
        } else if (existing.name !== name) {
            // 后扫到的 = 更高 `$N$`（overlay）⇒ 采用它，但把冲突显式报出来。
            conflicts.push({
                mapId,
                winner: { name, source: fileName },
                loser: { name: existing.name, source: existing.source },
            });
            names.set(mapId, { name, source: fileName });
        }
        count += 1;
    }
    return count;
}

/**
 * 全量扫描六份 `STINIT` + 六份 `STINIT2`，建静态索引。
 *
 * @returns {{
 *   unitMaps: Map<number, number[]>,
 *   mapUnits: Map<number, number[]>,
 *   mapBlockSources: Map<number, string[]>,
 *   pairSources: Map<number, Map<number, string[]>>,
 *   names: Map<number, {name:string, source:string}>,
 *   conflicts: {mapId:number, winner:{name:string, source:string}, loser:{name:string, source:string}}[],
 *   files: {stinit: string[], stinit2: string[]},
 *   counts: {mapBlocks:number, namedMaps:number, units:number, pairs:number},
 * }}
 */
export function buildIndex() {
    let entries;
    try {
        entries = fs.readdirSync(DATA_DIR);
    } catch (err) {
        throw new Error(`读不了视图目录 ${DATA_DIR}（先跑 \`pnpm tools disasm\` 之类把 dist/views 建出来？）：${err.message}`);
    }
    const stinitFiles = entries.filter(isStinitView).sort(byVariant);
    const stinit2Files = entries.filter(isStinit2View).sort(byVariant);
    if (stinitFiles.length === 0) throw new Error(`${DATA_DIR} 下没有 *STINIT.BIN.txt`);
    if (stinit2Files.length === 0) throw new Error(`${DATA_DIR} 下没有 *STINIT2.BIN.txt`);

    const maps = new Map();
    let mapBlocks = 0;
    for (const file of stinitFiles) mapBlocks += scanStinitView(file, maps);

    const names = new Map();
    const conflicts = [];
    for (const file of stinit2Files) scanStinit2View(file, names, conflicts);

    // map → 单位（排序、去重）、unit → 地图（排序、去重）
    const mapUnits = new Map();
    const unitMaps = new Map();
    const mapBlockSources = new Map();
    const pairSources = new Map();
    let pairs = 0;
    for (const [mapId, entry] of [...maps].sort((a, b) => a[0] - b[0])) {
        const units = [...entry.units].sort((a, b) => a - b);
        mapUnits.set(mapId, units);
        mapBlockSources.set(mapId, [...entry.blockSources].sort(byVariant));
        const perUnit = new Map();
        for (const unitId of units) {
            const sources = entry.pairSources.get(unitId) ?? new Set();
            perUnit.set(unitId, [...sources].sort(byVariant));
            let ids = unitMaps.get(unitId);
            if (ids === undefined) {
                ids = [];
                unitMaps.set(unitId, ids);
            }
            ids.push(mapId);
            pairs += 1;
        }
        pairSources.set(mapId, perUnit);
    }
    // unitMaps 的值按 mapId 升序（上面按 mapId 升序遍历 ⇒ 已是升序；这里再排一次只为显式的合同）
    const sortedUnitMaps = new Map([...unitMaps].sort((a, b) => a[0] - b[0]));
    for (const ids of sortedUnitMaps.values()) ids.sort((a, b) => a - b);

    return {
        unitMaps: sortedUnitMaps,
        mapUnits,
        mapBlockSources,
        pairSources,
        names,
        conflicts,
        files: { stinit: stinitFiles, stinit2: stinit2Files },
        counts: {
            mapBlocks,
            namedMaps: names.size,
            units: sortedUnitMaps.size,
            pairs,
        },
    };
}

/** 生成物的文件头（工具拥有）。数值只出现在 body，且**一律十进制**。 */
const HEADER = [
    '// GENERATED by tools/map-units.mjs --write; do not edit.',
    '//',
    '// 单位 ↔ 地图（**静态候选**）的唯一生成物。真源 = `dist/views/data/*STINIT.BIN.txt` + `*STINIT2.BIN.txt`。',
    '// 怎么查：`node tools/map-units.mjs --unit 0x14a`；怎么改：改视图之后跑 `--write`。',
    '//',
    '// 数据怎么读出来的（视图里的立即数一律是**十六进制**）：',
    '//   1. 地图块入口 `eq (local-int 0) (global-int b222) <mapNo>`；',
    '//   2. 块体里的单位槽 `mov (global-int 14DD41..14DD5D) <unitId>`（槽 1..29；0 = 空槽，跳过）；',
    '//   3. 地图名 `set-string (global-string <raw>) "<name>"`，`raw = 0x121E2 + mapNo`。',
    '//   ★ 六份 STINIT 变体（base + `$1$..$5$`）取**并集**：同一张图可能只写其中几份的单位槽',
    '//     （少扫一份会静默漏图）；地图名同样取并集，`$N$` 加装包按 overlay 优先，冲突由生成器报告。',
    '//',
    '// 口径：',
    '//   · 这是**静态候选** —— 只回答"这张图的 STINIT 初始化会摆这些单位"，',
    '//     **不应用**存档进度 / 发现状态过滤（`13D7` / `14DF3E` 等）⇒ 真实是否刷出来还要运行时过滤。',
    '//   · `name` 是**池里的引擎文本**，不是界面字形（字形由宿主主 face 决定；⛔ 本文件不做字符映射）。',
    '//   · **所有数值都是十进制**：`lib/*.ts` 里出现裸 `0x…` 字面量会被 `tools/test/script-map.test.mjs` 判红',
    '//     （它先剥注释再扫，所以本头注释里印池基址是允许的）。',
    '//',
    '// 消费方：`./map-units.ts`（`candidateMapsForUnit` / `unitsForMap` / `mapName`）—— ⛔ 不要在消费方复制数据。',
];

/**
 * 渲染整份生成物（逐字；`--check` 与 `--write` 共用）。
 * @param {ReturnType<typeof buildIndex>} index
 */
export function renderGenerated(index) {
    const lines = [...HEADER, ''];
    const nameIds = [...index.names.keys()].sort((a, b) => a - b);
    lines.push('export const MAP_NAMES: readonly { readonly id: number; readonly name: string }[] = [');
    for (const id of nameIds) {
        const entry = index.names.get(id);
        lines.push(`    { id: ${id}, name: ${JSON.stringify(entry.name)} },`);
    }
    lines.push('];', '');

    const unitIds = [...index.unitMaps.keys()].sort((a, b) => a - b);
    lines.push('export const UNIT_MAPS: readonly { readonly unitId: number; readonly mapIds: readonly number[] }[] = [');
    for (const unitId of unitIds) {
        const mapIds = index.unitMaps.get(unitId);
        lines.push(`    { unitId: ${unitId}, mapIds: [${mapIds.join(', ')}] },`);
    }
    lines.push('];', '');
    return lines.join('\n');
}

/** `0x` + 大写十六进制（只用于**人读输出 / 日志**；生成物里不写 hex）。 */
export function hexId(value) {
    return `0x${(value >>> 0).toString(16).toUpperCase()}`;
}

/** 把 `--unit` 的值解析成非负整数（十进制或 `0x` 前缀）。 */
export function parseUnitId(text) {
    const raw = String(text).trim();
    if (!/^(?:0[xX][0-9a-fA-F]+|[0-9]+)$/.test(raw)) {
        throw new Error(`--unit 需要十进制或 0x 前缀的整数（收到 "${text}"）`);
    }
    const value = /^0[xX]/.test(raw) ? Number.parseInt(raw.slice(2), 16) : Number.parseInt(raw, 10);
    if (!Number.isInteger(value) || value < 0) throw new Error(`--unit 不是非负整数（收到 "${text}"）`);
    return value;
}

function writeOut(stream, text) {
    stream.write(text.endsWith('\n') ? text : `${text}\n`);
}

function reportConflicts(index) {
    if (index.conflicts.length === 0) return;
    writeOut(
        process.stderr,
        `map-units: STINIT2 名字冲突 ${index.conflicts.length} 处（按 overlay 优先取后者；下列是实现口径，不是错误）：`,
    );
    for (const c of index.conflicts) {
        writeOut(
            process.stderr,
            `  map ${hexId(c.mapId)}: 采用 "${c.winner.name}"（${c.winner.source}），` +
                `丢弃 "${c.loser.name}"（${c.loser.source}）`,
        );
    }
}

/** `--unit`：打印该单位会出现的所有地图（id / 名 / 数量）。 */
function actionUnit(index, unitId) {
    const ids = index.unitMaps.get(unitId);
    const maps = ids === undefined ? [] : [...ids].sort((a, b) => a - b);
    writeOut(
        process.stdout,
        `unit ${hexId(unitId)} (${unitId}) ⇒ ${maps.length} 张地图（静态候选；不应用进度过滤）`,
    );
    if (maps.length === 0) {
        writeOut(process.stdout, '  （没有任何 STINIT 变体的单位槽写这个 id）');
        return 0;
    }
    for (const id of maps) {
        const entry = index.names.get(id);
        const name = entry === undefined ? '(无名)' : entry.name;
        writeOut(process.stdout, `  ${hexId(id)}  (${id})  ${name}`);
    }
    return 0;
}

/** `--check`：生成结果与磁盘逐字比较（不写盘）。 */
function actionCheck(index) {
    const want = renderGenerated(index);
    let have;
    try {
        have = fs.readFileSync(GENERATED_TS, 'utf8');
    } catch {
        writeOut(process.stderr, `check 红：生成物不存在 ${path.relative(REPO_ROOT, GENERATED_TS)}（先跑 --write）`);
        return 1;
    }
    if (have !== want) {
        const a = have.split('\n');
        const b = want.split('\n');
        let line = 0;
        while (line < a.length && line < b.length && a[line] === b[line]) line += 1;
        writeOut(
            process.stderr,
            `check 红：生成物与磁盘不一致（第 ${line + 1} 行起；忘了 --write？）\n` +
                `  磁盘：${a[line] === undefined ? '(EOF)' : a[line]}\n` +
                `  生成：${b[line] === undefined ? '(EOF)' : b[line]}`,
        );
        return 1;
    }
    writeOut(
        process.stdout,
        `check 绿：MAP_NAMES=${index.counts.namedMaps} / UNIT_MAPS=${index.counts.units} ` +
            `（${index.counts.pairs} 对）与磁盘逐字一致`,
    );
    return 0;
}

/** `--write`：唯一写入口（逐字相同则不落盘）。 */
function actionWrite(index) {
    const text = renderGenerated(index);
    const target = path.relative(REPO_ROOT, GENERATED_TS);
    let previous = null;
    try {
        previous = fs.readFileSync(GENERATED_TS, 'utf8');
    } catch {
        previous = null;
    }
    if (previous === text) {
        writeOut(process.stdout, `write：与磁盘逐字相同，未改动 ${target}`);
        return 0;
    }
    fs.writeFileSync(GENERATED_TS, text);
    writeOut(
        process.stdout,
        `write：MAP_NAMES=${index.counts.namedMaps} / UNIT_MAPS=${index.counts.units} ` +
            `（${index.counts.pairs} 对）⇒ ${target}`,
    );
    return 0;
}

function parseArgs(argv) {
    const out = { write: false, check: false, unit: null, help: false };
    for (let i = 0; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === '--write') out.write = true;
        else if (a === '--check') out.check = true;
        else if (a === '--help' || a === '-h') out.help = true;
        else if (a === '--unit') {
            const value = argv[i + 1];
            if (value === undefined || value.startsWith('--')) throw new Error('--unit 需要一个值');
            out.unit = parseUnitId(value);
            i += 1;
        } else if (a.startsWith('--unit=')) {
            out.unit = parseUnitId(a.slice('--unit='.length));
        } else {
            throw new Error(`未知参数：${a}`);
        }
    }
    return out;
}

export async function main(argv = process.argv.slice(2)) {
    let args;
    try {
        args = parseArgs(argv);
    } catch (err) {
        writeOut(process.stderr, `${err.message}\n\n${HELP}`);
        return 2;
    }
    if (args.help || (!args.write && !args.check && args.unit === null)) {
        writeOut(process.stdout, HELP);
        return 0;
    }

    let index;
    try {
        index = buildIndex();
    } catch (err) {
        writeOut(process.stderr, `map-units: ${err.message}`);
        return 2;
    }
    reportConflicts(index);

    let code = 0;
    if (args.write) {
        const c = actionWrite(index);
        if (c !== 0) code = c;
    }
    if (args.check) {
        const c = actionCheck(index);
        if (c !== 0) code = c;
    }
    if (args.unit !== null) {
        const c = actionUnit(index, args.unit);
        if (c !== 0) code = c;
    }
    return code;
}

const isDirectRun =
    process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isDirectRun) {
    main()
        .then((code) => {
            process.exitCode = code ?? 0;
        })
        .catch((err) => {
            process.stderr.write(`ERROR: ${err.stack ?? err.message}\n`);
            process.exitCode = 2;
        });
}
