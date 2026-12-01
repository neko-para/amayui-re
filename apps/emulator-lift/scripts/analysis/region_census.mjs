// region_census.mjs —— 单入口 region 聚合普查：把 component 内的块聚成「单入口 region」后 `%st` 访问能吃多少。
// 算什么：以 `entry` 为根的支配子树切极大合法 region（闭包 + 无外来 ENTRY），再按块算 store/load 可删量、region 边界交接量、load 两档模型与逐槽分解。
// 判据用途：`docs/03-emulator/aot-region-ssa-design.md` §5（Gate 与桶）；store 侧上界（`st_removed` / GPR-only）是 `data/requirements/01M8RK24WM5Y6DS3HPT0Q3QN2X.md` 的 B 级分母。
// 怎么跑：`node apps/emulator-lift/scripts/analysis/region_census.mjs [--parts DIR] [--json] [--out DIR] [--entry-mode M]`；相对路径相对仓库根（⛔ 不依赖 cwd）。
// 等价性：归档 `region_census.py` 的逐位等价移植；`region_b_model.mjs` **复用本文件实现**（B 只是一层 `regionB` 过滤，两份读数不会各自漂）。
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

export const REPO_ROOT = findRepoRoot(HERE);
const DEFAULT_PARTS = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'out', 'aot');

const NSLOT = 9;                        // slot 0..7 = r0..r7, slot 8 = eflags@+32
const ALL = (1 << NSLOT) - 1;

const DEF = /^define i32 @(lift_cc_[0-9A-F]+)\(ptr %st, ptr %mem, i32 %ea, ptr %cpu\)/;
const LABEL = /^([A-Za-z_][A-Za-z0-9_]*):$/;
const GEP_ST = /^\s+(%[\w.]+) = getelementptr i8, ptr %st, i64 (\d+)\s*$/;
const LD = /^\s+(%[\w.]+) = load i32, ptr (%[\w.]+), align 4\s*$/;
const ST = /^\s+store i32 (?:%[\w.]+|-?\d+), ptr (%[\w.]+), align 4\s*$/;
const CALL = /^\s+(?:%[\w.]+ = )?(?:tail )?call [^@]*@([A-Za-z0-9_.]+)\(/;
const CALLRES = /^\s+(%[\w.]+) = (?:tail )?call i32 @[A-Za-z0-9_]+\([^)]*\)\s*$/;
const PUSH = /^\s+store i32 (\d+), ptr %[\w.]+, align 1\s*$/;
const ICMPC = /^\s+(?:%[\w.]+) = icmp (?:eq|ne) i32 (%[\w.]+), (-?\d+)\s*$/;
const SW_OPEN = /^\s+switch i32 %ea, label %([A-Za-z_][A-Za-z0-9_.]*) \[\s*$/;
const CASE = /^\s+i32 (-?\d+), label %([A-Za-z_][A-Za-z0-9_.]*)\s*$/;
const BR1 = /^\s+br label %([A-Za-z_][A-Za-z0-9_.]*)\s*$/;
const BR2 = /^\s+br i1 [^,]+, label %([A-Za-z_][A-Za-z0-9_.]*), label %([A-Za-z_][A-Za-z0-9_.]*)\s*$/;
const RET = /^\s+ret i32 (.+?)\s*$/;

const GUEST_RE = /^bb_[0-9A-F]+$/;

/** 宿主可观察 / 可改写 `%st` 的调用。`lift_tick` 只碰 cpu_.insns；`llvm.*` 是内建。 */
function isBarrier(fn) {
    return fn !== 'lift_tick' && !fn.startsWith('llvm.');
}

function isGuest(lab) { return GUEST_RE.test(lab); }

function fam(lab) {
    if (isGuest(lab)) return 'bb_guest';
    if (lab.startsWith('bb_exit_')) return 'bb_exit';
    if (lab.startsWith('x87p_')) return 'x87p';
    if (lab.startsWith('s7_')) return 's7';
    if (lab.startsWith('dv_')) return 'dv';
    if (lab.startsWith('lo')) return 'lo';
    if (lab.startsWith('st')) return 'st';
    if (lab.startsWith('cx')) return 'cx';
    if (lab.startsWith('sse')) return 'sse';
    if (lab.startsWith('lintr')) return 'lintr';
    if (lab === 'entry') return 'entry';
    if (lab === 'bad') return 'bad';
    return 'other';
}

/** Python `Counter` 的语义：缺键读到 0 **不插入**；`+=`（含 `+= 0`）**插入**；可存非数值（列表）。 */
class Counter {
    constructor() { this.m = new Map(); }
    get(k) { const v = this.m.get(k); return v === undefined ? 0 : v; }
    has(k) { return this.m.has(k); }
    set(k, v) { this.m.set(k, v); }
    add(k, v = 1) { this.m.set(k, this.get(k) + v); }
    items() { return this.m.entries(); }
    /** `Counter.most_common()`：计数降序、并列保持插入序。 */
    mostCommon() { return [...this.m.entries()].sort((a, b) => b[1] - a[1]); }
}

function splitLines(text) { return text.split(/\r\n|\r|\n/); }

function popcount32(n) {
    let v = n - ((n >>> 1) & 0x55555555);
    v = (v & 0x33333333) + ((v >>> 2) & 0x33333333);
    v = (v + (v >>> 4)) & 0x0f0f0f0f;
    return (v * 0x01010101) >>> 24;
}

function popcountBig(x) {
    let n = 0;
    let v = x;
    while (v > 0n) {
        n += popcount32(Number(v & 0xffffffffn));
        v >>= 32n;
    }
    return n;
}

function bitLenPow2(b) { return b.toString(2).length - 1; }

// ---------------------------------------------------------------------------
// 解析
// ---------------------------------------------------------------------------
function eachComponent(text, cb) {
    let name = null;
    let cur = null;
    for (const ln of splitLines(text)) {
        const m = DEF.exec(ln);
        if (m) {
            if (name !== null) cb(name, cur);
            name = m[1];
            cur = [];
            continue;
        }
        if (name === null) continue;
        if (ln === '}') {
            cb(name, cur);
            name = null;
            cur = null;
            continue;
        }
        cur.push(ln);
    }
    if (name !== null) cb(name, cur);
}

/** `-> [cases, order, ev]`；cases = `[[ea|null, label], …]`，ev = Map(label → events)。 */
function parseBody(lines) {
    const order = [];
    const ev = new Map();
    const cases = [];
    let cur = null;
    let sw = false;
    let swt = [];
    for (const ln of lines) {
        if (sw) {
            let m = CASE.exec(ln);
            if (m) {
                cases.push([Number(m[1]), m[2]]);
                swt.push(m[2]);
                continue;
            }
            if (ln.trim() === ']') {
                sw = false;
                ev.get(cur).push(['term', ['switch', swt]]);
                swt = [];
            }
            continue;
        }
        let m = LABEL.exec(ln);
        if (m) {
            cur = m[1];
            order.push(cur);
            ev.set(cur, []);
            continue;
        }
        if (cur === null) continue;
        m = SW_OPEN.exec(ln);
        if (m) {
            cases.push([null, m[1]]);              // default（bad）
            swt.push(m[1]);
            sw = true;
            continue;
        }
        m = GEP_ST.exec(ln);
        if (m) { ev.get(cur).push(['gep', [m[1], Math.trunc(Number(m[2]) / 4)]]); continue; }
        m = LD.exec(ln);
        if (m) { ev.get(cur).push(['ld', [m[1], m[2]]]); continue; }
        m = ST.exec(ln);
        if (m) { ev.get(cur).push(['st', [m[1]]]); continue; }
        m = CALL.exec(ln);
        if (m) { ev.get(cur).push(['call', m[1]]); continue; }
        m = CALLRES.exec(ln);
        if (m) { ev.get(cur).push(['callres', m[1]]); continue; }
        m = ICMPC.exec(ln);
        if (m) { ev.get(cur).push(['icmpc', [m[1], Number(m[2])]]); continue; }
        m = BR1.exec(ln);
        if (m) { ev.get(cur).push(['term', ['br', [m[1]]]]); continue; }
        m = BR2.exec(ln);
        if (m) { ev.get(cur).push(['term', ['br2', [m[1], m[2]]]]); continue; }
        m = RET.exec(ln);
        if (m) {
            const v = m[1];
            ev.get(cur).push(['term', v.startsWith('%') ? ['ret_var', []] : ['ret_const', [Number(v)]]]);
            continue;
        }
        if (ln.trim() === 'unreachable') ev.get(cur).push(['term', ['unreachable', []]]);
    }
    return [cases, order, ev];
}

/**
 * 全 IR：`ret i32 <imm>` 立即数集 · 「调用结果被 icmp 比对的立即数」集 ·
 * 「被 `store i32 <imm>`（align 1）压进 guest 栈的立即数」集（= 返回地址）· 单元根 EA 集。
 */
function scanGlobals(paths) {
    const retset = new Set();
    const callset = new Set();
    const roots = new Set();
    const pushset = new Set();
    for (const p of paths) {
        for (const ln of splitLines(fs.readFileSync(p, 'utf8'))) {
            let m = DEF.exec(ln);
            if (m) { roots.add(parseInt(m[1].slice(8), 16)); continue; }
            m = RET.exec(ln);
            if (m) {
                const v = m[1];
                if (!v.startsWith('%') && /^[+-]?\d+$/.test(v)) retset.add(Number(v));
            }
            m = PUSH.exec(ln);
            if (m) pushset.add(Number(m[1]));
        }
    }
    for (const p of paths) {
        let callres = new Set();
        for (const ln of splitLines(fs.readFileSync(p, 'utf8'))) {
            if (DEF.test(ln)) { callres = new Set(); continue; }
            let m = CALLRES.exec(ln);
            if (m) { callres.add(m[1]); continue; }
            m = ICMPC.exec(ln);
            if (m && callres.has(m[1])) callset.add(Number(m[2]));
        }
    }
    return [retset, callset, pushset, roots];
}

// ---------------------------------------------------------------------------
// 支配 / region 划分
// ---------------------------------------------------------------------------
function rpoFrom(root, succ, reach) {
    const seen = new Set([root]);
    const post = [];
    const stack = [[root, 0]];
    while (stack.length > 0) {
        const top = stack[stack.length - 1];
        const n = top[0];
        const succs = succ.get(n) || [];
        if (top[1] < succs.length) {
            top[1] += 1;
            const w = succs[top[1] - 1];
            if (reach.has(w) && !seen.has(w)) {
                seen.add(w);
                stack.push([w, 0]);
            }
        } else {
            post.push(n);
            stack.pop();
        }
    }
    post.reverse();
    return post;
}

function computeDom(order, succ, pred, reach, root) {
    const idx = new Map();
    order.forEach((l, i) => idx.set(l, i));
    const rpo = rpoFrom(root, succ, reach);
    const full = (1n << BigInt(order.length)) - 1n;
    const dom = new Map();
    for (const l of reach) dom.set(l, full);
    dom.set(root, 1n << BigInt(idx.get(root)));
    let it = 0;
    let changed = true;
    while (changed) {
        changed = false;
        it += 1;
        for (const l of rpo) {
            if (l === root) continue;
            let nw = full;
            for (const p of pred.get(l)) if (reach.has(p)) nw &= dom.get(p);
            nw |= 1n << BigInt(idx.get(l));
            if (nw !== dom.get(l)) {
                dom.set(l, nw);
                changed = true;
            }
        }
    }
    const idom = new Map([[root, null]]);
    for (const l of rpo) {
        if (l === root) continue;
        let best = null;
        let bd = -1;
        let d = dom.get(l) & ~(1n << BigInt(idx.get(l)));
        while (d) {
            const b = d & -d;
            const p = order[bitLenPow2(b)];
            const c = popcountBig(dom.get(p));
            if (c > bd) { best = p; bd = c; }
            d ^= b;
        }
        idom.set(l, best);
    }
    return [dom, idom, rpo, it];
}

function analyse(name, lines, keep) {
    const [cases, order, ev] = parseBody(lines);
    const f = new Map();
    const fnAlias = new Map();
    for (const lab of order) {
        for (const [kind, pl] of ev.get(lab)) {
            if (kind === 'gep') fnAlias.set(pl[0], pl[1]);
        }
    }
    const alias = new Map();
    for (const lab of order) {
        let defs = 0;
        const st = [];
        let ldN = 0;
        let lastBar = -1;
        let nbar = 0;
        let term = null;
        const evs = ev.get(lab);
        for (let i = 0; i < evs.length; i += 1) {
            const [kind, pl] = evs[i];
            if (kind === 'gep') fnAlias.set(pl[0], pl[1]);
            else if (kind === 'ld') { if (fnAlias.has(pl[1])) ldN += 1; }
            else if (kind === 'st') {
                if (fnAlias.has(pl[0])) {
                    const s = fnAlias.get(pl[0]);
                    defs |= 1 << s;
                    st.push([i, s]);
                }
            } else if (kind === 'call') {
                if (isBarrier(pl)) { nbar += 1; lastBar = i; }
            } else if (kind === 'term') term = pl;
        }
        if (term === null) term = ['none', []];
        let predef = 0;
        for (const [i, s] of st) if (i < lastBar) predef |= 1 << s;
        let postdef = 0;
        for (const [i, s] of st) if (i > lastBar) postdef |= 1 << s;
        f.set(lab, {
            defs, st, ld_n: ldN, nbar, last_bar: lastBar, predef, postdef,
            term,
            edges: (term[0] === 'br' || term[0] === 'br2' || term[0] === 'switch') ? term[1] : [],
        });
        alias.set(lab, fnAlias);
    }
    const succ = new Map();
    for (const l of order) succ.set(l, f.get(l).edges.filter((w) => f.has(w)));
    const root0 = f.has('entry') ? 'entry' : order[0];
    if (keep !== null && keep !== undefined) {
        // 收窄 entry 集 = **同时删掉 dispatcher 到那些 case 的边**（否则图没变、partition 也不会变）
        const kept = new Set();
        for (const [ea, lab] of cases) if (ea === null || keep(ea, lab)) kept.add(lab);
        succ.set(root0, succ.get(root0).filter((w) => kept.has(w)));
    }
    const pred = new Map();
    for (const l of order) pred.set(l, []);
    for (const l of order) for (const w of succ.get(l)) pred.get(w).push(l);
    const root = f.has('entry') ? 'entry' : order[0];
    const reach = new Set();
    const stack = [root];
    while (stack.length > 0) {
        const n = stack.pop();
        if (reach.has(n)) continue;
        reach.add(n);
        for (const w of succ.get(n)) if (!reach.has(w)) stack.push(w);
    }
    const [dom, idom, rpo, iters] = computeDom(order, succ, pred, reach, root);
    const children = new Map();
    for (const l of rpo) {
        const p = idom.get(l);
        if (p !== null && p !== undefined) {
            if (!children.has(p)) children.set(p, []);
            children.get(p).push(l);
        }
    }
    // use（块级 upward-exposed，屏障调用按 ALL 折入）—— live_in 用
    const use = new Map();
    for (const lab of order) {
        let dfn = 0;
        let m = 0;
        for (const [kind, pl] of ev.get(lab)) {
            if (kind === 'ld') {
                if (fnAlias.has(pl[1])) {
                    const s = fnAlias.get(pl[1]);
                    if (!((dfn >> s) & 1)) m |= 1 << s;
                }
            } else if (kind === 'st') {
                if (fnAlias.has(pl[0])) dfn |= 1 << fnAlias.get(pl[0]);
            } else if (kind === 'call') {
                if (isBarrier(pl)) { m |= ALL & ~dfn; dfn = ALL; }
            }
        }
        use.set(lab, m);
    }
    const caseEas = cases.filter(([, lab]) => f.has(lab));
    return {
        name, root, order, ev, alias, f, succ, pred, reach,
        unreach: order.length - reach.size, dom, idom, rpo, children, use, case_eas: caseEas,
        dom_iters: iters, root_ea: parseInt(name.slice(8), 16),
    };
}

/** 在给定 ENTRY 下切 region。返回 `[regionOf, heads, uncovered, cls, viol, rs, rsg]`。 */
function partition(comp, ENTRY) {
    const { rpo, children, reach, pred, idom } = comp;
    const ecnt = new Map();
    for (let i = rpo.length - 1; i >= 0; i -= 1) {
        const l = rpo[i];
        let c = ENTRY.has(l) ? 1 : 0;
        for (const ch of (children.get(l) || [])) c += ecnt.get(ch);
        ecnt.set(l, c);
    }
    const valid = new Map();
    for (const l of reach) valid.set(l, ecnt.get(l) === (ENTRY.has(l) ? 1 : 0));
    const heads = rpo.filter((l) => valid.get(l)
        && (idom.get(l) === null || idom.get(l) === undefined || !valid.get(idom.get(l))));
    const regionOf = new Map();
    for (const h of heads) {
        const st = [h];
        while (st.length > 0) {
            const n = st.pop();
            regionOf.set(n, h);
            for (const ch of (children.get(n) || [])) st.push(ch);
        }
    }
    const uncovered = new Set();
    for (const l of reach) if (!regionOf.has(l)) uncovered.add(l);
    const blocked = new Set();
    for (const e of ENTRY) {
        if (!comp.f.has(e)) continue;
        const st = [...(children.get(e) || [])];
        while (st.length > 0) {
            const n = st.pop();
            if (blocked.has(n)) continue;
            blocked.add(n);
            for (const ch of (children.get(n) || [])) st.push(ch);
        }
    }
    const cls = new Counter();
    for (const l of uncovered) {
        if (l === comp.root) cls.add('dispatch-root');
        else if (blocked.has(l)) cls.add('dominated-by-foreign-entry');
        else cls.add('other');
    }
    let viol = 0;
    for (const h of heads) {
        const st = [...(children.get(h) || [])];
        while (st.length > 0) {
            const n = st.pop();
            for (const p of pred.get(n)) {
                if (reach.has(p) && regionOf.get(p) !== h) viol += 1;
            }
            for (const ch of (children.get(n) || [])) st.push(ch);
        }
    }
    const rsize = new Counter();
    const rsizeGuest = new Counter();
    for (const [l, h] of regionOf) {
        rsize.add(h);
        if (isGuest(l)) rsizeGuest.add(h);
    }
    return [regionOf, heads, uncovered, cls, viol, rsize, rsizeGuest];
}

// ---------------------------------------------------------------------------
// 流量 / 边界 / 净收益
// ---------------------------------------------------------------------------
function flow(comp, regionOf, heads, rs, rsg, ENTRY0, acc, slots, regionB) {
    const { order, f, succ, pred, alias, ev } = comp;
    const use = comp.use;
    let liveIn = new Map();
    let liveOut = new Map();
    for (const l of order) { liveIn.set(l, 0); liveOut.set(l, 0); }
    const cap = 4 * order.length + 8;
    let it = 0;
    for (;;) {
        let ch = false;
        it += 1;
        for (let i = order.length - 1; i >= 0; i -= 1) {
            const l = order[i];
            const t = f.get(l).term;
            let lo;
            if (t[0] === 'ret_const' || t[0] === 'ret_var' || t[0] === 'none' || t[0] === 'unreachable') {
                lo = ALL;
            } else {
                lo = 0;
                for (const w of succ.get(l)) lo |= liveIn.get(w);
            }
            const li = use.get(l) | (lo & ~f.get(l).defs);
            if (lo !== liveOut.get(l)) { liveOut.set(l, lo); ch = true; }
            if (li !== liveIn.get(l)) { liveIn.set(l, li); ch = true; }
        }
        if (!ch || it > cap) break;
    }
    // avail：region 内「值已在 SSA」的前向 must 分析（屏障调用清空）
    const avail = new Map();
    for (const l of order) avail.set(l, (regionOf.has(l) && regionOf.get(l) !== l) ? ALL : 0);
    it = 0;
    for (;;) {
        let ch = false;
        it += 1;
        for (const l of order) {
            if (!regionOf.has(l)) continue;
            const h = regionOf.get(l);
            let nv;
            if (l === h) nv = 0;
            else {
                nv = ALL;
                let first = true;
                for (const p of pred.get(l)) {
                    if (regionOf.get(p) !== h) continue;
                    const fp = f.get(p);
                    const pv = fp.nbar ? fp.postdef : (avail.get(p) | fp.defs);
                    nv = first ? pv : (nv & pv);
                    first = false;
                }
                if (first) nv = 0;
            }
            if (nv !== avail.get(l)) { avail.set(l, nv); ch = true; }
        }
        if (!ch || it > cap) break;
    }
    // esc：值是否必须在 region 外（或屏障 / ret）可见
    const esc = new Map();
    for (const l of order) esc.set(l, 0);
    it = 0;
    for (;;) {
        let ch = false;
        it += 1;
        for (let i = order.length - 1; i >= 0; i -= 1) {
            const l = order[i];
            const t = f.get(l).term;
            let nv;
            if (t[0] === 'ret_const' || t[0] === 'ret_var' || t[0] === 'none' || t[0] === 'unreachable') {
                nv = ALL;
            } else {
                nv = 0;
                for (const w of succ.get(l)) {
                    let e;
                    if (regionOf.has(l) && regionOf.get(w) === regionOf.get(l)) {
                        const fw = f.get(w);
                        if (fw.nbar) e = (ALL & ~fw.predef) | (esc.get(w) & ~fw.defs);
                        else e = esc.get(w) & ~fw.defs;
                    } else {
                        e = liveIn.get(w);
                    }
                    nv |= e;
                }
            }
            if (nv !== esc.get(l)) { esc.set(l, nv); ch = true; }
        }
        if (!ch || it > cap) break;
    }

    const pos = new Map();
    order.forEach((l, i) => { if (!pos.has(l)) pos.set(l, i); });

    // ---- region B 可实现性判据（见 store 段）----
    const FAR = 1 << 30;
    const readerOk = (w, s) => {
        if (!((use.get(w) >> s) & 1)) return true;      // w 不先读 ⇒ 不用管
        if (ENTRY0.has(w)) return false;                // 派发入口从 %st 进 ⇒ 必须有 store
        const ps = pred.get(w);
        if (ps.length === 1) {                           // A 式 seed：P 已发射 + avail 有位
            return (pos.has(ps[0]) ? pos.get(ps[0]) : FAR) < pos.get(w)
                && Boolean((avail.get(w) >> s) & 1);
        }
        // 多前驱 ⇒ phi：所有前驱都必须已发射；值必须由 avail 保证每个前驱都供得上
        if (ps.some((p) => (pos.has(p) ? pos.get(p) : FAR) >= pos.get(w))) return false;
        return Boolean((avail.get(w) >> s) & 1);
    };
    const stRemovableImpl = (l, s, h) => {
        if (s >= 8) return false;                        // slot 8（EFLAGS）不跨块
        for (const w of succ.get(l)) {
            if (!regionOf.has(w)) continue;              // 出 region：由 esc 管
            if (regionOf.get(w) !== h) continue;
            if (!readerOk(w, s)) return false;
        }
        return true;
    };

    const exitLive = new Map();
    // barrier-free：region 入口到该块的**所有**路径上都没有障碍调用。
    // 只有这种块才允许吃「region 入口一次性 load」（屏障调用可能改写 %st ⇒ 不能跨它 hoist）。
    const bf = new Map();
    for (const l of order) bf.set(l, false);
    for (const l of order) {
        const h = regionOf.get(l);
        if (h !== undefined && l === h) bf.set(l, f.get(l).nbar === 0);
    }
    it = 0;
    const capBf = 4 * order.length + 8;
    for (;;) {
        let ch = false;
        it += 1;
        for (const l of order) {
            const h = regionOf.get(l);
            if (h === undefined || l === h) continue;
            const ps = pred.get(l);
            const nv = f.get(l).nbar === 0
                && ps.every((p) => regionOf.get(p) !== h || bf.get(p))
                && ps.some((p) => regionOf.get(p) === h);
            if (nv !== bf.get(l)) { bf.set(l, nv); ch = true; }
        }
        if (!ch || it > capBf) break;
    }
    // region 入口必须从内存 load 的槽 = ⋃_v (块内先读的槽 \ avail[v])，只算 barrier-free 块
    const need = new Map();
    for (const l of order) {
        const h = regionOf.get(l);
        if (h === undefined) continue;
        if (bf.get(l)) need.set(h, (need.get(h) || 0) | (use.get(l) & ~avail.get(l)));
    }
    const hoist = new Map();
    for (const l of order) {
        const h = regionOf.get(l);
        const A = acc;
        A.add('blocks');
        A.add('st_total', f.get(l).st.length);
        A.add('ld_total', f.get(l).ld_n);
        // -------- 与实现者同口径（8 槽 / 仅 guest 块 / 每块一次） --------
        if (isGuest(l)) {
            const lb0 = f.get(l).last_bar;
            const ex8 = f.get(l).st.filter(([i, s]) => i >= lb0 && s < 8).map(([, s]) => s);
            const t0 = f.get(l).term;
            A.add('gen_blocks');
            const tg = [...succ.get(l)];
            const brLike = t0[0] === 'br' || t0[0] === 'br2';
            if (brLike && tg.every((w) => f.has(w) && isGuest(w))) {
                if (tg.some((w) => ENTRY0.has(w))) {
                    A.add('gen_entry_blocked_blocks');
                    A.add('gen_entry_blocked_stores', ex8.length);
                } else {
                    A.add('gen_filter_blocks');
                    A.add('gen_pool_stores', ex8.length);
                    if (t0[0] === 'br') {
                        const p = pos.get(l) + 1;
                        const nxt = p < order.length ? order[p] : null;
                        if (tg.length > 0 && tg[0] === nxt) A.add('gen_fall');
                        else A.add('gen_br');
                    } else {
                        A.add('gen_jcc');
                    }
                }
            } else if (brLike && tg.some((w) => ENTRY0.has(w))) {
                A.add('gen_entry_blocked_blocks');
                A.add('gen_entry_blocked_stores', ex8.length);
            } else {
                A.add('gen_boundary_blocks');
                A.add('gen_boundary_stores', ex8.length);
            }
        }
        if (h === undefined) {
            A.add('st_model', f.get(l).st.length);
            A.add('ld_model', f.get(l).ld_n);
            A.add('st_out', f.get(l).st.length);
            A.add('ld_out', f.get(l).ld_n);
            continue;
        }
        // ---------- store ----------
        // ★ region B 变体：把 st_removed 再按实现判据过滤。
        //   b1 slot 8 不跨块 ⇒ 只能删 slot 0..7。
        //   b2 目标块要能拿到值：单前驱 ⇒ A 式 seed；多前驱 ⇒ phi。
        //   b3 目标块块内先读该槽时必须由上面两条满足（否则它会从 %st reload ⇒ 需要这条 store）。
        const lb = f.get(l).last_bar;
        const pre = f.get(l).st.filter(([i]) => i < lb);
        const ex = f.get(l).st.filter(([i]) => i >= lb).map(([, s]) => s);
        A.add('st_pre_barrier', pre.length);
        A.add('st_model', pre.length);
        const t = f.get(l).term;
        const ext = succ.get(l).filter((w) => regionOf.get(w) !== h);
        const allInt = (t[0] === 'br' || t[0] === 'br2') && ext.length === 0;
        if (t[0] === 'ret_const' || t[0] === 'ret_var') {
            A.add('st_ret_full', ex.length);
            A.add('st_model', ex.length);
            for (const s of ex) slots.add('st_ret');
        } else if (t[0] === 'none' || t[0] === 'unreachable') {
            A.add('st_model', ex.length);
        } else {
            for (const s of ex) {
                if ((esc.get(l) >> s) & 1) {
                    A.add('st_model');
                    A.add('st_retained_esc');
                    if (allInt) {
                        A.add('st_retained_esc_internal');
                        slots.add('st_ret_esc');
                    }
                } else {
                    A.add('st_removed');
                    slots.add('st_rm');
                    A.add('st_rm_slot_' + s);
                    if (regionB && s < 8) {
                        A.add('b_st_removed_gpr');
                        if (stRemovableImpl(l, s, h)) {
                            A.add('b_st_removed_impl');
                            slots.add('b_st_rm');
                            A.add('b_st_rm_slot_' + s);
                            // 这一段是不是**阶段 1（--gpr-live-flush）本来就能删**的：
                            // S1 = 所有目标都 killable 且 s 不在任何目标的 live_in。
                            const s1Dead = succ.get(l).every((w) => !ENTRY0.has(w) && !((liveIn.get(w) >> s) & 1));
                            if (s1Dead) A.add('b_st_removed_s1_dead');
                            else A.add('b_st_removed_needs_ssa');
                            if (succ.get(l).some((w) => regionOf.get(w) === h && pred.get(w).length > 1)) {
                                A.add('b_st_removed_impl_join');
                            } else {
                                A.add('b_st_removed_impl_free');
                            }
                        } else {
                            A.add('b_st_removed_impl_denied');
                        }
                    }
                }
            }
        }
        for (const w of succ.get(l)) {
            if (regionOf.get(w) === h) {
                A.add('int_edges');
                if (pred.get(w).length === 1) A.add('int_edges_free');
                else A.add('int_edges_join');
            }
        }
        if (allInt) {
            A.add('st_int_naive', ex.length);
            if (succ.get(l).every((w) => pred.get(w).length === 1)) {
                A.add('st_int_naive_free', ex.length);
                slots.add('st_naive_free', ex.length);
            } else {
                A.add('st_int_naive_join', ex.length);
                slots.add('st_naive_join', ex.length);
            }
            for (const w of succ.get(l)) {
                A.add('st_edge_naive', ex.length);
                if (pred.get(w).length === 1) A.add('st_edge_naive_free', ex.length);
                else A.add('st_edge_naive_join', ex.length);
            }
        }
        // ---------- load ----------
        let av = avail.get(l);
        if (l !== h && bf.get(l)) av |= (need.get(h) || 0);   // region 入口一次性 load 的槽 = SSA 可用
        let rm = 0;
        let rmh = 0;
        for (const [kind, pl] of ev.get(l)) {
            if (kind === 'ld') {
                if (alias.get(l).has(pl[1])) {
                    const s = alias.get(l).get(pl[1]);
                    if ((av >> s) & 1) {
                        rm += 1;
                        slots.add('ld_rm');
                        A.add('ld_rm_slot_' + s);
                        if (!((avail.get(l) >> s) & 1)) {
                            rmh += 1;
                            if (!hoist.has(h)) hoist.set(h, new Set());
                            hoist.get(h).add(s);
                        }
                    } else {
                        av |= 1 << s;
                    }
                }
            } else if (kind === 'st') {
                if (alias.get(l).has(pl[0])) av |= 1 << alias.get(l).get(pl[0]);
            } else if (kind === 'call') {
                if (isBarrier(pl)) av = 0;
            }
        }
        A.add('ld_model', f.get(l).ld_n - rm);
        A.add('ld_removed', rm);
        A.add('ld_removed_hoist', rmh);
        if (l !== h) {
            A.add('ld_scope', f.get(l).ld_n);
            A.add('ld_scope_rm', rm);
            if (pred.get(l).length === 1) {
                A.add('ld_rm_free', rm);
                slots.add('ld_rm_free', rm);
            } else {
                A.add('ld_rm_join', rm);
                slots.add('ld_rm_join', rm);
            }
        }
        // ---------- 边界 ----------
        for (const w of ext) {
            A.add('exit_edges');
            A.add('exit_need_live', popcount32(liveIn.get(w)));
            exitLive.set(h, (exitLive.get(h) || 0) + popcount32(liveIn.get(w)));
            A.add('exit_base', ex.filter((s) => (liveIn.get(w) >> s) & 1).length);
            const fl = f.get(l);
            const avx = fl.nbar ? fl.postdef : (avail.get(l) | fl.defs);
            A.add('exit_model_handoff', popcount32(liveIn.get(w) & avx));
        }
        if (l === h) {
            A.add('region_headers');
            A.add('header_ld', f.get(l).ld_n);
            A.add('header_ld_livein', popcount32(liveIn.get(l)));
        }
    }
    for (const h of heads) {
        if (h !== 'bad') {
            if (!acc.has('exit_live_list')) acc.set('exit_live_list', []);
            acc.get('exit_live_list').push(exitLive.get(h) || 0);
        }
        if (h === 'bad') {                       // 每个 component 一个 trap 叶子，不算「现实 region」
            acc.add('regions_bad');
            continue;
        }
        acc.add(ENTRY0.has(h) ? 'regions_head_entry' : 'regions_head_nonentry');
        const n = rs.get(h);
        acc.add(n <= 1 ? 'hist_le1' : (n <= 2 ? 'hist_le2' : (n <= 4 ? 'hist_le4'
            : (n <= 8 ? 'hist_le8' : (n <= 16 ? 'hist_le16' : (n <= 32 ? 'hist_le32' : 'hist_gt32'))))));
        const newSlots = [...(hoist.get(h) || [])].filter((s) => !((use.get(h) >> s) & 1));
        acc.add('hoist_add', newSlots.length);
        acc.add('hoist_add_gpr', newSlots.filter((s) => s < 8).length);
        acc.add('entry_need', popcount32(need.get(h) || 0));
        acc.add('regions');
        acc.add('region_blocks', rs.get(h));
        acc.add('region_blocks_guest', rsg.get(h));
        acc.get('rsize_list').push(rs.get(h));
        acc.get('rsize_guest_list').push(rsg.get(h));
    }
    acc.add('unreach', comp.unreach);
}

function bits(m) {
    const out = [];
    for (let i = 0; i < NSLOT; i += 1) if ((m >> i) & 1) out.push(i);
    return out;
}

function pct(n, d) { return d ? (100.0 * n) / d : 0.0; }

function q(lst, p) {
    if (lst.length === 0) return 0;
    const s = [...lst].sort((a, b) => a - b);
    const k = Math.trunc(s.length * p);
    return s[Math.min(k, s.length - 1)];
}

/** `%.<d>f`（半舍入到偶，按 double 精确值；`toFixed` 是半舍入到 +∞）。 */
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
    let qn;
    if (e >= 0) qn = num << BigInt(e);
    else {
        const den = 1n << BigInt(-e);
        qn = num / den;
        const twice = (num % den) * 2n;
        if (twice > den) qn += 1n;
        else if (twice === den && (qn & 1n)) qn += 1n;
    }
    const frac = qn % scale;
    const intPart = qn / scale;
    const body = digits > 0
        ? intPart.toString() + '.' + frac.toString().padStart(digits, '0')
        : intPart.toString();
    return (neg && qn !== 0n ? '-' : '') + body;
}

function pyJson(obj, indent) { return JSON.stringify(obj, null, indent); }

/** `json.dump(..., sort_keys=True)`：递归按 key 排序（只用于 `{}`）。 */
function sortDeep(v) {
    if (Array.isArray(v)) return v.map(sortDeep);
    if (v && typeof v === 'object') {
        const out = {};
        for (const k of Object.keys(v).sort()) out[k] = sortDeep(v[k]);
        return out;
    }
    return v;
}

// ---------------------------------------------------------------------------
function run(paths, mode, retset, callset, pushset, roots, regionB) {
    const acc = new Counter();
    acc.set('rsize_list', []);
    acc.set('rsize_guest_list', []);
    acc.set('exit_live_list', []);
    const slots = new Counter();
    const entryCls = new Counter();

    const keepFor = (ea, lab, rootEa) => {
        if (mode === 'ceiling') return false;             // 天花板：连单元根也不当入口（图不变）
        if (ea === rootEa) return true;                   // 单元根恒保留
        if (mode === 'ret') return retset.has(ea);
        if (mode === 'call') return callset.has(ea);
        if (mode === 'callpush') return callset.has(ea) || pushset.has(ea);
        if (mode === 'root') return ea === rootEa;
        return true;
    };

    for (const p of paths) {
        eachComponent(fs.readFileSync(p, 'utf8'), (name, lines) => {
            const rootEa = parseInt(name.slice(8), 16);
            const kf = (mode === 'all' || mode === 'ceiling') ? null : ((ea) => keepFor(ea, null, rootEa));
            const comp = analyse(name, lines, kf);
            const ENTRY = new Set(['entry']);
            for (const [ea, lab] of comp.case_eas) {
                if (ea === null) continue;                // switch default = bad（trap），不算入口
                if (ea === comp.root_ea) entryCls.add('unit-root(self)');
                else if (roots.has(ea)) entryCls.add('unit-root(other)');
                else if (callset.has(ea)) entryCls.add('call-resume(cmp)');
                else if (pushset.has(ea)) entryCls.add('call-resume(push)');
                else if (retset.has(ea)) entryCls.add('ret-target(only)');
                else entryCls.add('other(unexplained)');
                if (mode === 'all' || keepFor(ea, lab, comp.root_ea)) ENTRY.add(lab);
            }
            const [regionOf, heads, uncovered, cls, viol, rs, rsg] = partition(comp, ENTRY);
            acc.add('components');
            acc.add('closure_viol', viol);
            acc.add('dom_iters', comp.dom_iters);
            acc.set('dom_iters_max', Math.max(acc.get('dom_iters_max'), comp.dom_iters));
            acc.add('entries', ENTRY.size);
            for (const [k, v] of cls.items()) acc.add('unc_' + k, v);
            for (const l of comp.order) {
                acc.add('blk_fam_' + fam(l));
                acc.add('blk_fam_' + (regionOf.has(l) ? 'in_' : 'out_') + fam(l));
                if (uncovered.has(l)) {
                    acc.add('unc_blocks');
                    if (isGuest(l)) acc.add('unc_blocks_guest');
                }
                if (!comp.reach.has(l)) acc.add('unreachable_blocks');
            }
            flow(comp, regionOf, heads, rs, rsg, ENTRY, acc, slots, regionB);
        });
    }
    return [acc, slots, entryCls];
}

function report(acc, slots, entryCls, mode, outDir, emitJson, regionB, prog) {
    const ST = acc.get('st_total');
    const LD = acc.get('ld_total');
    const TOT = ST + LD;
    const lines = [];
    lines.push('='.repeat(78));
    lines.push(`entry-mode = ${mode}`);
    lines.push('='.repeat(78));
    lines.push(`components              ${acc.get('components')}`);
    lines.push(`blocks(all)             ${acc.get('blocks')}   (unreachable ${acc.get('unreachable_blocks')})`);
    lines.push(`blocks(guest bb_<HEX>)  ${acc.get('blk_fam_bb_guest')}`);
    lines.push(`ENTRY 总数              ${acc.get('entries')}`);
    lines.push(`regions                 ${acc.get('regions')}`);
    lines.push(`regions size>1          ${acc.get('rsize_list').filter((x) => x > 1).length}`);
    lines.push(`blocks in region(all)   ${acc.get('region_blocks')}  (${pyFixed(pct(acc.get('region_blocks'), acc.get('blocks')))}% of ${acc.get('blocks')})`);
    lines.push(`blocks in region(guest) ${acc.get('region_blocks_guest')}  (${pyFixed(pct(acc.get('region_blocks_guest'), acc.get('blk_fam_bb_guest')))}% of ${acc.get('blk_fam_bb_guest')})`);
    const uncKeys = [...acc.m.keys()].filter((k) => k.startsWith('unc_')
        && k !== 'unc_blocks' && k !== 'unc_blocks_guest').sort();
    lines.push(`uncovered blocks(all)   ${acc.get('unc_blocks')}  [${uncKeys.map((k) => k.slice(4) + '=' + acc.get(k)).join(', ')}]`);
    lines.push(`uncovered blocks(guest) ${acc.get('unc_blocks_guest')}`);
    lines.push(`closure violations      ${acc.get('closure_viol')}`);
    lines.push(`支配不动点迭代          Σ=${acc.get('dom_iters')}  max/component=${acc.get('dom_iters_max')}`);
    lines.push('');
    lines.push('--- region 规模（块数） ---');
    for (const [tag, lst] of [['all', acc.get('rsize_list')], ['guest', acc.get('rsize_guest_list')]]) {
        if (lst.length === 0) continue;
        const mean = lst.reduce((a, b) => a + b, 0) / lst.length;
        lines.push('  ' + tag.padEnd(6) + ` n=${lst.length} p50=${q(lst, 0.5)} p90=${q(lst, 0.9)} p99=${q(lst, 0.99)}`
            + ` max=${maxOf(lst)} mean=${pyFixed(mean)}  size1=${lst.filter((x) => x === 1).length}`);
    }
    lines.push('');
    lines.push(`  trap 叶子 region(bad) = ${acc.get('regions_bad')}（已从下列统计中剔除）`);
    lines.push(`  region header: ENTRY=${acc.get('regions_head_entry')}  非 ENTRY=${acc.get('regions_head_nonentry')}`);
    lines.push(`  size hist(all blocks): =1:${acc.get('hist_le1')}  2:${acc.get('hist_le2')}  3-4:${acc.get('hist_le4')}  5-8:${acc.get('hist_le8')}  9-16:${acc.get('hist_le16')}  17-32:${acc.get('hist_le32')}  >32:${acc.get('hist_gt32')}`);
    lines.push('');
    lines.push('--- %st 总量 ---');
    lines.push(`  store ${ST}   load ${LD}   合计 ${TOT}`);
    lines.push(`  st_model ${acc.get('st_model')}  ld_model(hoist) ${acc.get('ld_model') + acc.get('hoist_add')}`
        + `  合计 ${acc.get('st_model') + acc.get('ld_model') + acc.get('hoist_add')}`);
    lines.push(`  raw 可删（load 未计 hoist 新增）: st=${acc.get('st_removed')} ld=${acc.get('ld_removed')}`);
    const net = acc.get('st_removed') + acc.get('ld_removed') - acc.get('hoist_add');
    lines.push(`  net（见下「净收益」）           : st=${acc.get('st_removed')} ld=${acc.get('ld_removed') - acc.get('hoist_add')}`
        + ` => ${net}  (${pyFixed(pct(net, TOT))}% of ${TOT})`);
    lines.push('');
    const STn = acc.get('st_removed');
    const LDc = acc.get('ld_removed');
    const strictNet = STn + (LDc - acc.get('ld_removed_hoist'));
    const hoistNet = STn + (LDc - acc.get('hoist_add'));
    lines.push('--- 净收益（模型 · 与实测分开）---');
    lines.push(`  [模型] strict: st -${STn}  ld -${LDc - acc.get('ld_removed_hoist')}  => -${strictNet}  (${pyFixed(pct(strictNet, TOT))}% of ${TOT})`);
    lines.push(`  [模型] hoist : st -${STn}  ld -(${LDc}-${acc.get('hoist_add')})=${LDc - acc.get('hoist_add')}  => -${hoistNet}  (${pyFixed(pct(hoistNet, TOT))}% of ${TOT})`);
    const st8rm = sumSlots(acc, 'st_rm_slot_', 8);
    const ld8rm = sumSlots(acc, 'ld_rm_slot_', 8);
    lines.push(`  [模型] 其中 GPR-only (slot0..7): st -${st8rm}  ld -${ld8rm - acc.get('hoist_add_gpr')}`
        + `  => -${st8rm + ld8rm - acc.get('hoist_add_gpr')}`);
    lines.push('  [模型] 边界新增物化 = 0（被删的 store 恰好是"值不可能在 region 外被读"的那些;');
    lines.push(`          逃逸 store 就地保留 ${acc.get('st_retained_esc')} 条，其中内部边 ${acc.get('st_retained_esc_internal')} 条）`);
    lines.push('');
    lines.push('--- load 模型两档 ---');
    lines.push(`  strict(只算 region 内已定义的): removed=${acc.get('ld_removed') - acc.get('ld_removed_hoist')}`
        + `  model=${LD - acc.get('ld_removed') + acc.get('ld_removed_hoist')}`);
    lines.push(`  hoist (region 入口一次性 load need[R]): covered=${acc.get('ld_removed')}`
        + ` hoist_add=${acc.get('hoist_add')}  model=${LD - acc.get('ld_removed') + acc.get('hoist_add')}`);
    lines.push(`  entry_need(Σ|need[h]|)=${acc.get('entry_need')}  header_ld=${acc.get('header_ld')}  ld_removed_hoist=${acc.get('ld_removed_hoist')}`);
    lines.push('');
    lines.push('--- 与实现者同口径（8 槽 · 仅 guest 块 · 每块一次）---');
    lines.push(`  gen_blocks            ${acc.get('gen_blocks')}`);
    lines.push(`  gen_filter_blocks     ${acc.get('gen_filter_blocks')}   [= 实现者的 filter-edges/edges]`);
    lines.push(`  gen_pool_stores       ${acc.get('gen_pool_stores')}   [filter 路径上的出口 store 池]`);
    lines.push(`  gen_entry_blocked     ${acc.get('gen_entry_blocked_blocks')} blocks / ${acc.get('gen_entry_blocked_stores')} exit-stores`);
    lines.push(`  gen_boundary_blocked  ${acc.get('gen_boundary_blocks')} blocks / ${acc.get('gen_boundary_stores')} exit-stores`);
    lines.push(`  blocks 分区校验: ${acc.get('gen_filter_blocks')} + ${acc.get('gen_entry_blocked_blocks')} + ${acc.get('gen_boundary_blocks')}`
        + ` = ${acc.get('gen_filter_blocks') + acc.get('gen_entry_blocked_blocks') + acc.get('gen_boundary_blocks')}`
        + ` (应 = ${acc.get('gen_blocks')})`);
    lines.push(`  gen_br=${acc.get('gen_br')} gen_jcc=${acc.get('gen_jcc')} gen_fall=${acc.get('gen_fall')} (fall ⊂ br)`);
    lines.push('');
    lines.push('--- 内部边 ---');
    lines.push(`  int_edges=${acc.get('int_edges')} (free=${acc.get('int_edges_free')} join=${acc.get('int_edges_join')})`);
    lines.push(`  st_int_naive=${acc.get('st_int_naive')} (free=${acc.get('st_int_naive_free')} join=${acc.get('st_int_naive_join')})`
        + '   [上界:所有内部边出口 store]');
    lines.push(`  st_edge_naive=${acc.get('st_edge_naive')} (free=${acc.get('st_edge_naive_free')} join=${acc.get('st_edge_naive_join')})`
        + '   [逐边计,双计两臂]');
    lines.push(`  ld_scope=${acc.get('ld_scope')}  ld_scope_rm=${acc.get('ld_scope_rm')} (free=${acc.get('ld_rm_free')} join=${acc.get('ld_rm_join')})`);
    lines.push('');
    lines.push('--- 模型 store 构成 ---');
    lines.push(`  out_of_region   ${acc.get('st_out')}`);
    lines.push(`  pre_barrier     ${acc.get('st_pre_barrier')}`);
    lines.push(`  ret_full        ${acc.get('st_ret_full')}`);
    lines.push(`  retained_escape ${acc.get('st_retained_esc')}  (其中内部边 ${acc.get('st_retained_esc_internal')})`);
    lines.push(`  removed         ${acc.get('st_removed')}`);
    const sSum = acc.get('st_out') + acc.get('st_pre_barrier') + acc.get('st_ret_full')
        + acc.get('st_retained_esc') + acc.get('st_removed');
    lines.push(`  合计 ${sSum} (应 = ${ST})`);
    lines.push('');
    lines.push('--- region 边界 ---');
    lines.push(`  exit_edges           ${acc.get('exit_edges')}`);
    lines.push(`  exit_need_live(Σ)    ${acc.get('exit_need_live')}   [离开 region 时仍 live 的槽数]`);
    lines.push(`  exit_base(Σ)         ${acc.get('exit_base')}   [基线在同一批边上已有的 store]`);
    lines.push(`  exit_model_handoff   ${acc.get('exit_model_handoff')}   [模型必须交接的槽数]`);
    lines.push(`  header_ld ${acc.get('header_ld')}  header_livein ${acc.get('header_ld_livein')}  (region 入口必须 load 的槽数)`);
    const el = acc.get('exit_live_list');
    if (el.length > 0) {
        const mean = el.reduce((a, b) => a + b, 0) / el.length;
        lines.push(`  每 region 的 Σ(离开时 live 槽数): p50=${q(el, 0.5)} p90=${q(el, 0.9)} p99=${q(el, 0.99)}`
            + ` max=${maxOf(el)} mean=${pyFixed(mean)}`);
    }
    lines.push('');
    lines.push('--- entry 构成 ---');
    for (const [k, v] of entryCls.mostCommon()) lines.push('  ' + k.padEnd(22) + ' ' + v);
    lines.push('');
    lines.push('--- 逐槽（0..7=r0..r7, 8=eflags）---');
    lines.push(`  st_removed : [${range(NSLOT).map((i) => acc.get('st_rm_slot_' + i)).join(', ')}]`);
    lines.push(`  ld_removed : [${range(NSLOT).map((i) => acc.get('ld_rm_slot_' + i)).join(', ')}]`);
    // 8 槽（GPR only）口径
    const st8 = sumSlots(acc, 'st_rm_slot_', 8);
    const ld8 = sumSlots(acc, 'ld_rm_slot_', 8);
    lines.push(`  GPR-only(slot0..7) raw: st=${st8} ld=${ld8}`);
    if (regionB) {
        lines.push('');
        lines.push('--- region B 可实现集（本脚本新增的过滤口径）---');
        lines.push(`  st_removed(原模型)            ${acc.get('st_removed')}   [全槽]`);
        lines.push(`  b1 GPR-only(slot0..7)         ${acc.get('b_st_removed_gpr')}   [slot 8 不能跨块]`);
        lines.push(`  b2 目标可 seed/phi            ${acc.get('b_st_removed_impl')}   （= b1 − 目标拿不到值）`);
        lines.push(`      其中 全单前驱(A 式)       ${acc.get('b_st_removed_impl_free')}`);
        lines.push(`      其中 至少一个 join(phi)   ${acc.get('b_st_removed_impl_join')}`);
        lines.push(`      denied（目标会 reload）   ${acc.get('b_st_removed_impl_denied')}`);
        lines.push(`      其中 S1(dead-in-target)本来就能删 ${acc.get('b_st_removed_s1_dead')}`
            + ` | 必须靠 B 的 SSA/phi ${acc.get('b_st_removed_needs_ssa')}`);
        lines.push(`  逐槽(slot0..7): [${range(8).map((i) => acc.get('b_st_rm_slot_' + i)).join(', ')}]`);
    }
    // JSON：`--out` ⇒ 落盘；`--json` ⇒ 只打 JSON（两者可以同时给）。
    if (emitJson || outDir !== null) {
        const out = {};
        for (const [k, v] of acc.items()) if (!k.endsWith('_list')) out[k] = v;
        out.regions_size_p50 = q(acc.get('rsize_list'), 0.5);
        out.regions_size_p90 = q(acc.get('rsize_list'), 0.9);
        out.regions_size_p99 = q(acc.get('rsize_list'), 0.99);
        out.regions_size_max = acc.get('rsize_list').length ? maxOf(acc.get('rsize_list')) : 0;
        out.exit_live_p50 = q(acc.get('exit_live_list'), 0.5);
        out.exit_live_p90 = q(acc.get('exit_live_list'), 0.9);
        out.exit_live_p99 = q(acc.get('exit_live_list'), 0.99);
        out.exit_live_max = acc.get('exit_live_list').length ? maxOf(acc.get('exit_live_list')) : 0;
        const ec = {};
        for (const [k, v] of entryCls.items()) ec[k] = v;
        out.entry_class = ec;
        out.entry_mode = mode;
        const text = pyJson(sortDeep(out), 1);
        if (outDir !== null) {
            fs.mkdirSync(outDir, { recursive: true });
            fs.writeFileSync(path.join(outDir, `region-census-${mode}.json`), text);
        }
        if (emitJson) {
            process.stdout.write(text + '\n');
            return;
        }
    }
    process.stdout.write(lines.join('\n') + '\n');
}

function maxOf(lst) {
    let m = 0;
    for (const x of lst) if (x > m) m = x;
    return m;
}

function sumSlots(acc, prefix, n) {
    let s = 0;
    for (let i = 0; i < n; i += 1) s += acc.get(prefix + i);
    return s;
}

function range(n) { return [...Array(n).keys()]; }

// ---------------------------------------------------------------------------
function usage(msg, prog) {
    process.stderr.write(`${prog}: ${msg}\n`);
    process.stderr.write(`用法: node apps/emulator-lift/scripts/analysis/${prog}.mjs `
        + '[--parts DIR] [--json] [--out DIR] [--entry-mode all|ret|call|callpush|root|ceiling]\n');
    process.exit(2);
}

function resolvePath(p) { return path.isAbsolute(p) ? path.normalize(p) : path.resolve(REPO_ROOT, p); }

function listParts(dir, prog) {
    let names;
    try {
        names = fs.readdirSync(dir);
    } catch {
        usage(`打不开 --parts 目录：${dir}`, prog);
    }
    return names
        .filter((n) => /^lift_aot\.part0.*\.ll$/.test(n) && fs.statSync(path.join(dir, n)).isFile())
        .sort()
        .map((n) => path.join(dir, n));
}

/**
 * 统一入口。`regionB` = 是否叠加 region B 可实现性过滤（`region_b_model.mjs` 用同一份实现）。
 * @returns {number} 退出码
 */
export function censusMain(argv, { regionB = false, prog = 'region_census' } = {}) {
    const opts = { parts: null, out: null, json: false, help: false, mode: 'all' };
    for (let i = 0; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === '--parts') {
            if (i + 1 >= argv.length) usage('--parts 需要一个目录参数', prog);
            opts.parts = argv[(i += 1)];
        } else if (a === '--out') {
            if (i + 1 >= argv.length) usage('--out 需要一个目录参数', prog);
            opts.out = argv[(i += 1)];
        } else if (a === '--entry-mode') {
            if (i + 1 >= argv.length) usage('--entry-mode 需要一个值', prog);
            opts.mode = argv[(i += 1)];
        } else if (a === '--json') opts.json = true;
        else if (a === '-h' || a === '--help') opts.help = true;
        else usage(`unknown arg ${JSON.stringify(a)}`, prog);
    }
    if (opts.help) {
        process.stdout.write(`用法: node apps/emulator-lift/scripts/analysis/${prog}.mjs `
            + '[--parts DIR] [--json] [--out DIR] [--entry-mode M]\n'
            + '  --parts       8 份 .ll 所在目录（缺省 apps/emulator-lift/out/aot；相对仓库根）\n'
            + '  --json        只打 JSON（机器读；默认打人类可读报告，与 python 逐字相同）\n'
            + '  --out         把 region-census-<mode>.json 写到这里（缺省不落盘）\n'
            + '  --entry-mode  all（缺省）· ret · call · callpush · root · ceiling\n');
        return 0;
    }
    const partsDir = opts.parts ? resolvePath(opts.parts) : DEFAULT_PARTS;
    const parts = listParts(partsDir, prog);
    if (parts.length === 0) {
        process.stderr.write(`${prog}: no parts under ${partsDir}\n`);
        return 1;
    }
    const [retset, callset, pushset, roots] = scanGlobals(parts);
    process.stdout.write(`# ret-const immediates: ${retset.size}   call-compare immediates: ${callset.size}`
        + `   pushed ret-addrs: ${pushset.size}   unit roots: ${roots.size}\n`);
    const [acc, slots, entryCls] = run(parts, opts.mode, retset, callset, pushset, roots, regionB);
    report(acc, slots, entryCls, opts.mode, opts.out ? resolvePath(opts.out) : null,
        opts.json, regionB);
    return 0;
}

// `| head` 会提前关管道：EPIPE 走干净退出（⛔ 不要把栈打给人看）。
process.stdout.on('error', (e) => { if (e && e.code === 'EPIPE') process.exit(0); });

if (process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url))) {
    process.exitCode = censusMain(process.argv.slice(2));
}
