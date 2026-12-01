// ir_census.mjs —— 静态 IR 普查：`%st` 访问 / 出口分类 / 逐 component / 边级 / live_in 模型。
// 算什么：每个 `lift_cc_*` 的 `%st` store/load、出口 store 归属（宿主调用 / 终结符）、逐 component 计数、TARGET 组件逐边表、4 档 live_in 上界。
// 判据用途：`docs/03-emulator/aot-gpr-ssa-evaluation.md` §2（静态 / IR 基线）· §7/§8；region B 的 Gate 0 分母（`store` 总数）也取自这里。
// 怎么跑：`node apps/emulator-lift/scripts/analysis/ir_census.mjs [--parts DIR] [--json] [--out DIR]`；相对路径相对仓库根（⛔ 不依赖 cwd）。
// 输出：缺省 = 与归档 python 逐字相同的 stdout；`--json` 只打 summary；`--out` 才落盘（确定性：无时间戳 / 无随机）。
// 等价性：归档 `aot-gpr-analysis-2026-12/ir_census.py` 的逐位等价移植（同一输入 ⇒ 同一读数）；归档已于 2026-12-02 移除。只用 node stdlib。
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));

/** 从脚本位置向上找 `pnpm-workspace.yaml`（= 仓库根）；找不到就按固定深度退回。⛔ 不用 cwd。 */
function findRepoRoot(start) {
    let d = start;
    for (;;) {
        if (fs.existsSync(path.join(d, 'pnpm-workspace.yaml'))) return d;
        const up = path.dirname(d);
        if (up === d) return path.resolve(HERE, '..', '..', '..', '..');
        d = up;
    }
}

const REPO_ROOT = findRepoRoot(HERE);
const DEFAULT_PARTS = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'out', 'aot');
const DEFAULT_OUT = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'out', 'analysis');

const DEF = /^define i32 @(lift_cc_[0-9A-F]+)\(ptr %st, ptr %mem, i32 %ea, ptr %cpu\) #0 \{$/;
const LABEL = /^([A-Za-z_][A-Za-z0-9_]*):$/;
const GEP_ST = /^  (%t\d+) = getelementptr i8, ptr %st, i64 (\d+)$/;
const LOAD = /^  (%t\d+) = load i32, ptr (%t\d+), align 4$/;
const STORE = /^  store i32 (?:%t\d+|-?\d+), ptr (%t\d+), align 4$/;
const SWITCH_OPEN = /^  switch i32 %ea, label %bad \[$/;
const CASE = /^    i32 (\d+), label %([A-Za-z_][A-Za-z0-9_]*)$/;
const BR1 = /^  br label %([A-Za-z_][A-Za-z0-9_]*)$/;
const BR2 = /^  br i1 %t\d+, label %([A-Za-z_][A-Za-z0-9_]*), label %([A-Za-z_][A-Za-z0-9_]*)$/;
const RET = /^  ret i32 (.+)$/;
const CALL = /^  (?:%t\d+ = )?(?:tail )?call [^@]*@([A-Za-z0-9_.]+)\(/;

const ALL = (1 << 9) - 1;
const TARGET = ['lift_cc_4122E0', 'lift_cc_42C5E0', 'lift_cc_42C605', 'lift_cc_42C610',
    'lift_cc_42C61C', 'lift_cc_401080', 'lift_cc_48B4FC'];

/** Python `Counter` 的语义：缺键读到 0 **不插入**；`+=`（含 `+= 0`）**插入**。 */
class Counter {
    constructor() { this.m = new Map(); }
    get(k) { const v = this.m.get(k); return v === undefined ? 0 : v; }
    has(k) { return this.m.has(k); }
    set(k, v) { this.m.set(k, v); }
    add(k, v = 1) { this.m.set(k, this.get(k) + v); }
    items() { return this.m.entries(); }
    /** `Counter.most_common()`：按计数降序、**并列保持插入序**（Array#sort 稳定）。 */
    mostCommon() { return [...this.m.entries()].sort((a, b) => b[1] - a[1]); }
}

/** 行迭代：等价于 Python 文本模式的 universal newlines（`\r\n` / `\r` 都当行界）。 */
function splitLines(text) {
    return text.split(/\r\n|\r|\n/);
}

/** 逐个 `define ... {` … `}` 吐出 `(name, bodyLines)`，与 python `parse_functions` 同序。 */
function eachFunction(text, cb) {
    let name = null;
    let body = null;
    for (const ln of splitLines(text)) {
        const m = DEF.exec(ln);
        if (m) {
            if (name !== null) cb(name, body);
            name = m[1];
            body = [];
            continue;
        }
        if (name === null) continue;
        if (ln === '}') {
            cb(name, body);
            name = null;
            body = null;
            continue;
        }
        body.push(ln);
    }
    if (name !== null) cb(name, body);
}

/** `-> [cases, blocks, alias]`；blocks = `[label, bodyLines][]`，alias = 名字 → slot。 */
function parseFn(lines) {
    const cases = [];
    const blocks = [];
    const alias = new Map();
    let curLabel = null;
    let curBody = null;
    let inSwitch = false;
    for (const ln of lines) {
        let m = GEP_ST.exec(ln);
        if (m) alias.set(m[1], Math.trunc(Number(m[2]) / 4));
        if (inSwitch) {
            m = CASE.exec(ln);
            if (m) { cases.push(m[2]); continue; }
            if (ln.trim() === ']') inSwitch = false;
            continue;
        }
        if (SWITCH_OPEN.test(ln)) { inSwitch = true; continue; }
        m = LABEL.exec(ln);
        if (m) {
            if (curLabel !== null) blocks.push([curLabel, curBody]);
            curLabel = m[1];
            curBody = [];
            continue;
        }
        if (curBody !== null) curBody.push(ln);
    }
    if (curLabel !== null) blocks.push([curLabel, curBody]);
    return [cases, blocks, alias];
}

/** 单遍：loads / stores / 出口 store / 宿主调用 / 终结符 / 首访 / 入口 load。 */
function analyzeBlock(body, alias, caseset) {
    const loads = [];
    const stores = [];
    const hostIdx = [];
    const hostNames = [];
    const first = new Map();
    let term = null;
    let entryLd = 0;
    let prefix = true;
    for (let i = 0; i < body.length; i += 1) {
        const ln = body[i];
        let m = GEP_ST.exec(ln);
        if (m) continue;
        m = LOAD.exec(ln);
        if (m && alias.has(m[2])) {
            const slot = alias.get(m[2]);
            loads.push([slot, i]);
            if (!first.has(slot)) first.set(slot, 'read');
            if (prefix) { entryLd += 1; continue; }
            prefix = false;
            continue;
        }
        prefix = false;
        m = STORE.exec(ln);
        if (m && alias.has(m[1])) {
            const slot = alias.get(m[1]);
            stores.push([slot, i]);
            if (!first.has(slot)) first.set(slot, 'write');
            continue;
        }
        m = CALL.exec(ln);
        if (m) {
            const fn = m[1];
            if (fn !== 'lift_tick' && !fn.startsWith('llvm.')) {
                hostIdx.push(i);
                hostNames.push(fn);
                for (let s = 0; s < 9; s += 1) if (!first.has(s)) first.set(s, 'read');
            }
            continue;
        }
        m = BR1.exec(ln);
        if (m) { term = ['br1', [m[1]]]; continue; }
        m = BR2.exec(ln);
        if (m) { term = ['br2', [m[1], m[2]]]; continue; }
        m = RET.exec(ln);
        if (m) { term = m[1].startsWith('%t') ? ['ret_var', []] : ['ret_const', []]; continue; }
        if (ln.trim() === 'unreachable') term = ['unreachable', []];
    }
    if (term === null) term = ['none', []];
    // 出口 store = 下一个 sink 是终结符的那些
    const sinks = hostIdx.map((i) => [i, 'host']);
    sinks.push([10 ** 18, 'term']);
    const exitSlots = [];
    const buckets = new Counter();
    let si = 0;
    for (const [slot, idx] of stores) {
        while (sinks[si][0] <= idx) si += 1;
        const nxt = sinks[si];
        if (nxt[1] === 'host') {
            buckets.add('host_call');
            buckets.add('host:' + hostNames[hostIdx.indexOf(nxt[0])]);
        } else {
            exitSlots.push(slot);
            if (term[0] === 'ret_const') buckets.add('ret_const');
            else if (term[0] === 'ret_var') buckets.add('ret_var');
            else if (term[0] === 'unreachable') buckets.add('unreachable');
            else if (term[0] === 'none') buckets.add('no_term');
            else {
                const casey = term[1].some((t) => caseset.has(t));
                buckets.add(term[0] + (casey ? '_case' : '_nocase'));
            }
        }
    }
    return {
        loads, stores, exit_slots: exitSlots, buckets, term,
        entry_loads: entryLd, first, host_names: hostNames, host_idx: hostIdx,
    };
}

/** live_in 不动点（`barrierFn` 决定哪些块 = ALL 屏障）。 */
function makeLive(order, succ, use, dfn, barrierFn) {
    const L = new Map();
    for (const l of order) L.set(l, barrierFn(l) ? ALL : 0);
    for (let iter = 0; iter < 500; iter += 1) {
        let changed = false;
        for (let i = order.length - 1; i >= 0; i -= 1) {
            const l = order[i];
            if (barrierFn(l)) continue;
            let out = 0;
            for (const su of (succ.get(l) || [])) out |= L.get(su);
            const nv = use.get(l) | (out & ~dfn.get(l));
            if (nv !== L.get(l)) { L.set(l, nv); changed = true; }
        }
        if (!changed) break;
    }
    return L;
}

// ---------------------------------------------------------------------------
// Python 兼容的 `%.<d>f`（半舍入到偶，按 double 的精确值；`toFixed` 是半舍入到 +∞）
// ---------------------------------------------------------------------------
function pyFixed(x, digits = 2) {
    if (!Number.isFinite(x)) return String(x);
    const neg = x < 0 || Object.is(x, -0);
    const ax = Math.abs(x);
    const buf = new DataView(new ArrayBuffer(8));
    buf.setFloat64(0, ax);
    const hi = buf.getUint32(0);
    const lo = buf.getUint32(4);
    const expBits = (hi >>> 20) & 0x7ff;
    let mant = (BigInt(hi & 0xfffff) << 32n) | BigInt(lo);
    let e;
    if (expBits === 0) e = -1074;
    else { mant |= 1n << 52n; e = expBits - 1075; }
    const scale = 10n ** BigInt(digits);
    const num = mant * scale;
    let q;
    if (e >= 0) q = num << BigInt(e);
    else {
        const den = 1n << BigInt(-e);
        q = num / den;
        const twice = (num % den) * 2n;
        if (twice > den) q += 1n;
        else if (twice === den && (q & 1n)) q += 1n;
    }
    const frac = q % scale;
    const intPart = q / scale;
    const body = digits > 0
        ? intPart.toString() + '.' + frac.toString().padStart(digits, '0')
        : intPart.toString();
    return (neg && q !== 0n ? '-' : '') + body;
}

/** `json.dumps(obj, indent=<n>)` 的等价物（对象键序 = 插入序；调用方保证顺序）。 */
function pyJson(obj, indent) {
    return JSON.stringify(obj, null, indent);
}

function parseArgs(argv) {
    const opts = { parts: null, out: null, json: false, help: false };
    for (let i = 0; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === '--parts') {
            if (i + 1 >= argv.length) usage('--parts 需要一个目录参数');
            opts.parts = argv[(i += 1)];
        } else if (a === '--out') {
            if (i + 1 >= argv.length) usage('--out 需要一个目录参数');
            opts.out = argv[(i += 1)];
        } else if (a === '--json') opts.json = true;
        else if (a === '-h' || a === '--help') opts.help = true;
        else usage(`unknown arg ${JSON.stringify(a)}`);
    }
    return opts;
}

function usage(msg) {
    process.stderr.write(`ir_census: ${msg}\n`);
    process.stderr.write('用法: node apps/emulator-lift/scripts/analysis/ir_census.mjs '
        + '[--parts DIR] [--json] [--out DIR]\n');
    process.exit(2);
}

function resolvePath(p) {
    return path.isAbsolute(p) ? path.normalize(p) : path.resolve(REPO_ROOT, p);
}

function listParts(dir) {
    let names;
    try {
        names = fs.readdirSync(dir);
    } catch {
        usage(`打不开 --parts 目录：${dir}`);
    }
    return names
        .filter((n) => /^lift_aot\.part0.*\.ll$/.test(n) && fs.statSync(path.join(dir, n)).isFile())
        .sort()
        .map((n) => path.join(dir, n));
}

function main(argv) {
    const opts = parseArgs(argv);
    if (opts.help) {
        process.stdout.write('用法: node apps/emulator-lift/scripts/analysis/ir_census.mjs '
            + '[--parts DIR] [--json] [--out DIR]\n'
            + '  --parts  8 份 .ll 所在目录（缺省 apps/emulator-lift/out/aot；相对仓库根）\n'
            + '  --json   只打 summary 的 JSON（机器读；默认打与 python 逐字相同的摘要 + edges/liveness）\n'
            + '  --out    把 components.json / summary.json / edges-*.csv 写到这里（缺省不落盘）\n');
        return 0;
    }
    const partsDir = opts.parts ? resolvePath(opts.parts) : DEFAULT_PARTS;
    const outDir = opts.out ? resolvePath(opts.out) : null;
    const parts = listParts(partsDir);
    if (parts.length === 0) {
        process.stderr.write(`ir_census: no parts under ${partsDir}\n`);
        return 1;
    }

    const perPart = new Map();          // part index -> Counter
    const comps = {};                   // 名字 -> 逐 component 计数（插入序 = 函数序）
    const bySlotSt = new Counter();
    const bySlotLd = new Counter();
    const buckets = new Counter();
    const hostSub = new Counter();
    const globalEntry = new Set();
    const liveStats = new Counter();
    const edgeRows = new Map();         // TARGET 名 -> rows（dst_is_global_entry 稍后补）
    let nFuncs = 0;
    let nBb = 0;
    let nBlocks = 0;
    let nCases = 0;

    for (let pi = 0; pi < parts.length; pi += 1) {
        const text = fs.readFileSync(parts[pi], 'utf8');
        const pc = perPart.get(pi) || new Counter();
        perPart.set(pi, pc);
        eachFunction(text, (name, bodyLines) => {
            const [cases, blocks, alias] = parseFn(bodyLines);
            const caseset = new Set(cases);
            for (const c of cases) globalEntry.add(c);
            const order = blocks.map((b) => b[0]);
            const binfo = new Map();
            for (const [label, b] of blocks) binfo.set(label, analyzeBlock(b, alias, caseset));

            nFuncs += 1;
            pc.add('funcs', 1);
            let bb = 0;
            for (const l of order) if (l.startsWith('bb_')) bb += 1;
            pc.add('bb', bb);
            pc.add('blocks', order.length);
            pc.add('cases', cases.length);

            // 全量计数
            let st = 0;
            let ld = 0;
            for (const l of order) {
                const info = binfo.get(l);
                st += info.stores.length;
                ld += info.loads.length;
                for (const [slot] of info.stores) bySlotSt.add(slot);
                for (const [slot] of info.loads) bySlotLd.add(slot);
                for (const [k, v] of info.buckets.items()) {
                    if (k.startsWith('host:')) hostSub.add(k.slice(5), v);
                    else buckets.add(k, v);
                }
            }
            pc.add('stores', st);
            pc.add('loads', ld);

            // 逐 component
            let edges = 0;
            let edgesBb = 0;
            let exitStores = 0;
            let entryLoads = 0;
            for (const l of order) {
                const info = binfo.get(l);
                for (const t of info.term[1]) if (binfo.has(t)) { edges += 1; if (t.startsWith('bb_')) edgesBb += 1; }
                exitStores += info.exit_slots.length;
                entryLoads += info.entry_loads;
            }
            comps[name] = {
                part: pi, cases: cases.length, blocks: order.length, bb,
                ir_store: st, ir_load: ld, edges, edges_bb: edgesBb,
                exit_stores: exitStores, entry_loads: entryLoads,
            };

            // ---- live_in 两档 + 边级表 ----
            const preds = new Map();
            const succs = new Map();
            for (const l of order) {
                const t = binfo.get(l).term;
                if (t[0] === 'br1' || t[0] === 'br2') {
                    for (const tg of t[1]) {
                        if (!binfo.has(tg)) continue;
                        if (!preds.has(tg)) preds.set(tg, new Set());
                        preds.get(tg).add(l);
                        if (!succs.has(l)) succs.set(l, []);
                        succs.get(l).push(tg);
                    }
                }
            }
            const use = new Map();
            const dfn = new Map();
            for (const l of order) {
                let u = 0;
                let d = 0;
                for (const [slot] of binfo.get(l).loads) u += 1 << slot;
                for (const [slot] of binfo.get(l).stores) d += 1 << slot;
                use.set(l, u);
                dfn.set(l, d);
            }
            const retblk = new Map();
            for (const l of order) {
                const t = binfo.get(l).term;
                retblk.set(l, t[0] === 'ret_const' || t[0] === 'ret_var');
            }
            const barrierFn = (l) => (binfo.get(l).host_names.length > 0 || caseset.has(l)
                || l === 'entry' || l === 'bad' || retblk.get(l));
            const LIVE = makeLive(order, succs, use, dfn, barrierFn);
            const LV_B2 = makeLive(order, succs, use, dfn,
                (l) => binfo.get(l).host_names.length > 0 || l === 'entry' || l === 'bad');
            const LV_B3 = makeLive(order, succs, use, dfn,
                (l) => binfo.get(l).host_names.length > 0);
            const LV_NORET = makeLive(order, succs, use, dfn,
                (l) => binfo.get(l).host_names.length > 0 || caseset.has(l) || l === 'entry' || l === 'bad');
            const useP = new Map();
            for (const l of order) {
                let u = 0;
                for (const [slot, kind] of binfo.get(l).first) if (kind === 'read') u += 1 << slot;
                useP.set(l, u);
            }
            const LV_P = makeLive(order, succs, useP, dfn, (l) => retblk.get(l));

            const isTarget = TARGET.includes(name);
            for (const l of order) {
                const info = binfo.get(l);
                const t = info.term;
                if (t[0] !== 'br1' && t[0] !== 'br2') continue;
                const tg = t[1].filter((x) => binfo.has(x));
                if (tg.length === 0) continue;
                const exitSlots = info.exit_slots;
                if (isTarget) {
                    if (!edgeRows.has(name)) edgeRows.set(name, []);
                    const rows = edgeRows.get(name);
                    for (const x of tg) {
                        rows.push({
                            src: l, dst: x,
                            src_exit_stores: exitSlots.length,
                            dst_entry_loads: binfo.get(x).entry_loads,
                            dst_case: caseset.has(x),
                            dst_preds: preds.has(x) ? preds.get(x).size : 0,
                            dst_is_global_entry: false,     // 全量 case 集齐后回填
                            src_exit_slots: exitSlots.join('|'),
                        });
                    }
                }
                if (exitSlots.length === 0) continue;
                liveStats.add('edge_exit_stores', exitSlots.length);
                let allMask = 0;
                for (const [slot] of info.stores) allMask += 1 << slot;
                for (let s = 0; s < 9; s += 1) {
                    if ((allMask >> s) & 1 && tg.every((x) => !((LIVE.get(x) >> s) & 1))) {
                        liveStats.add('live_save_allstores');
                    }
                }
                const ncase = tg.every((x) => !caseset.has(x));
                for (const s of exitSlots) {
                    if (tg.every((x) => !((LIVE.get(x) >> s) & 1))) {
                        liveStats.add('live_save');
                        if (ncase) liveStats.add('live_save_noncase');
                        liveStats.add('live_save_' + t[0]);
                        if (tg.every((x) => (preds.has(x) ? preds.get(x).size : 0) === 1)) {
                            liveStats.add('live_save_sp');
                        }
                    }
                    for (const x of tg) {
                        if (!((LIVE.get(x) >> s) & 1)) {
                            liveStats.add('live_save_per_edge');
                            if (ncase) liveStats.add('live_save_per_edge_noncase');
                            liveStats.add('live_save_per_edge_' + t[0]);
                            if ((preds.has(x) ? preds.get(x).size : 0) === 1) liveStats.add('live_save_per_edge_sp');
                            if (ncase && (preds.has(x) ? preds.get(x).size : 0) === 1) {
                                liveStats.add('live_save_per_edge_sp_noncase');
                            }
                        }
                    }
                    if (tg.every((x) => !((LV_B2.get(x) >> s) & 1))) liveStats.add('live_save_B2');
                    if (tg.every((x) => !((LV_B3.get(x) >> s) & 1))) liveStats.add('live_save_B3');
                    if (tg.every((x) => !((LV_NORET.get(x) >> s) & 1))) liveStats.add('live_save_noret');
                    if (tg.every((x) => !((LV_P.get(x) >> s) & 1))) liveStats.add('live_save_precise');
                    for (const x of tg) {
                        if (!((LV_P.get(x) >> s) & 1)) liveStats.add('live_save_precise_per_edge');
                    }
                    if (tg.every((x) => binfo.get(x).first.get(s) === 'write')) {
                        liveStats.add('kill_save');
                        if (ncase) liveStats.add('kill_save_noncase');
                    }
                    for (const x of tg) {
                        if (binfo.get(x).first.get(s) === 'write') liveStats.add('kill_save_per_edge');
                    }
                }
            }
        });
    }

    nBb = 0;
    nBlocks = 0;
    nCases = 0;
    for (const c of perPart.values()) {
        nBb += c.get('bb');
        nBlocks += c.get('blocks');
        nCases += c.get('cases');
    }

    const sortedBySlot = (c) => {
        const out = {};
        for (const k of [...c.m.keys()].sort((a, b) => a - b)) out[String(k)] = c.get(k);
        return out;
    };
    const sortedObj = (c) => {
        const out = {};
        for (const k of [...c.m.keys()].sort()) out[k] = c.get(k);
        return out;
    };
    const hostSubObj = {};
    for (const [k, v] of hostSub.mostCommon()) hostSubObj[k] = v;

    const summary = {
        funcs: nFuncs,
        bb: nBb,
        blocks: nBlocks,
        cases: nCases,
        global_entries: globalEntry.size,
        stores: [...bySlotSt.items()].reduce((a, [, v]) => a + v, 0),
        loads: [...bySlotLd.items()].reduce((a, [, v]) => a + v, 0),
        by_slot_st: sortedBySlot(bySlotSt),
        by_slot_ld: sortedBySlot(bySlotLd),
        buckets: sortedObj(buckets),
        host_sub: hostSubObj,
        per_part: (() => {
            const out = {};
            for (const k of [...perPart.keys()].sort((a, b) => a - b)) {
                const c = perPart.get(k);
                const o = {};
                for (const [kk, vv] of c.items()) o[kk] = vv;
                out[String(k)] = o;
            }
            return out;
        })(),
    };

    // 回填 dst_is_global_entry（此时 globalEntry 已齐）
    for (const rows of edgeRows.values()) {
        for (const r of rows) r.dst_is_global_entry = globalEntry.has(r.dst);
    }

    const edgesLive = {};
    for (const k of [...liveStats.m.keys()].sort()) edgesLive[k] = liveStats.get(k);
    summary.edges_liveness = edgesLive;

    if (outDir !== null) {
        fs.mkdirSync(outDir, { recursive: true });
        fs.writeFileSync(path.join(outDir, 'components.json'), pyJson(comps, 1));
        fs.writeFileSync(path.join(outDir, 'summary.json'), pyJson(summary, 2));
        for (const [name, rows] of edgeRows) {
            const fn = path.join(outDir, `edges-${name.replace('lift_cc_', '')}.csv`);
            fs.writeFileSync(fn, csvText(rows));
        }
    }

    if (opts.json) {
        process.stdout.write(pyJson(summary, 2) + '\n');
        return 0;
    }
    process.stdout.write(pyJson(summary, 2) + '\n');
    process.stdout.write('== edges/liveness ==\n');
    for (const [k, v] of Object.entries(edgesLive)) {
        process.stdout.write(' ' + k.padEnd(20) + ' ' + v + '\n');
    }
    return 0;
}

/** `csv.DictWriter`（excel 方言）的等价输出：`\r\n` 行界、最小引号、布尔写成 True/False。 */
function csvText(rows) {
    if (rows.length === 0) return '';
    const fields = Object.keys(rows[0]);
    const esc = (v) => {
        let s;
        if (typeof v === 'boolean') s = v ? 'True' : 'False';
        else s = String(v);
        if (/[",\r\n]/.test(s)) return '"' + s.replace(/"/g, '""') + '"';
        return s;
    };
    const lines = [fields.map(esc).join(',')];
    for (const r of rows) lines.push(fields.map((f) => esc(r[f])).join(','));
    return lines.join('\r\n') + '\r\n';
}

// `| head` 会提前关管道：EPIPE 走干净退出（⛔ 不要把栈打给人看）。
process.stdout.on('error', (e) => { if (e && e.code === 'EPIPE') process.exit(0); });

if (process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url))) {
    process.exitCode = main(process.argv.slice(2));
}
