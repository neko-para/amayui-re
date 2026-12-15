#!/usr/bin/env node
// C1a analysis only: turn the generator audit logs into report tables.
// Reads: audit-all.log / audit-1332.log (written by --c1a-audit).
// The callback EA list is analysis-only (copied from docs/03-emulator/v13/cb-target/t0.md / design §1.3-1.4).
import fs from 'node:fs';
import path from 'node:path';

const dir = 'E:\\Projects\\amayui-re\\.tmp\\v13-c1a';
const allLog = fs.readFileSync(path.join(dir, 'audit-all.log'), 'utf8');
const ctrlLog = fs.readFileSync(path.join(dir, 'audit-1332.log'), 'utf8');
const lines = allLog.split(/\r?\n/);

function parseRootOrigins(text) {
  const m = new Map();
  for (const line of text.split(/\r?\n/)) {
    const x = /^c1a-audit: root-origin root=0x([0-9A-Fa-f]{8}) origin=(\S+) u-exception=(\S+) entries=(\d+)$/.exec(line);
    if (x) m.set(x[1].toUpperCase(), { origin: x[2], u: x[3], entries: Number(x[4]) });
  }
  return m;
}
function parseProbe(text) {
  const m = new Map();
  for (const line of text.split(/\r?\n/)) {
    const x = /^proto-dabi-probe: root=0x([0-9A-Fa-f]{8}) closure-root=(\S+) entries=(\d+) result=(\w+)(?: reason=(.*))?$/.exec(line);
    if (x) m.set(x[1].toUpperCase(), { closureRoot: x[2], entries: Number(x[3]), result: x[4], reason: x[5] || '' });
  }
  return m;
}
const rootOrigin = parseRootOrigins(allLog);
const probe = parseProbe(allLog);

console.log('# C1a analysis tables\n');

// ---- origin histogram ----
console.log('## Entry-origin histogram (all 8,331 components / 34,161 entries)\n');
console.log('| origin flag | entries | distinct EAs |');
console.log('|---|---:|---:|');
for (const line of lines) {
  const m = /^c1a-audit: origin-flag (\S+) entries=(\d+) distinct-eas=(\d+)$/.exec(line);
  if (m) console.log(`| ${m[1]} | ${m[2]} | ${m[3]} |`);
}
for (const line of lines) {
  if (/^c1a-audit: (origin-basis|origin-overlap-hist|origin-primary|root-origin-hist|role-flags) /.test(line)) {
    console.log('\n`' + line + '`');
  }
}
console.log('\n### Root origin (live component roots)\n');
console.log('| root origin | components |');
console.log('|---|---:|');
const ro = {};
for (const line of lines) {
  const m = /^c1a-audit: root-origin-hist:(.*)$/.exec(line);
  if (!m) continue;
  for (const pair of m[1].trim().split(/\s+/)) {
    const [k, v] = pair.split('=');
    if (k) ro[k] = Number(v);
  }
}
for (const [k, v] of Object.entries(ro)) console.log(`| ${k} | ${v} |`);

// ---- inventory ----
console.log('\n## External target inventory (all-component audit)\n');
const inv = [];
for (const line of lines) {
  const m = /^c1a-audit: inv key=(\S+) sites=(\d+) distinct=(\d+)$/.exec(line);
  if (m) inv.push({ key: m[1], sites: Number(m[2]), distinct: Number(m[3]) });
}
function invTable(prefixes, title) {
  console.log(`\n### ${title}\n`);
  console.log('| key | sites | distinct EAs |');
  console.log('|---|---:|---:|');
  for (const r of inv) {
    if (prefixes.some((p) => r.key.startsWith(p))) console.log(`| ${r.key} | ${r.sites} | ${r.distinct} |`);
  }
}
invTable(['target.'], 'Static control-flow edges (target.<edge>.<src>.<class>)');
invTable(['dyncall.'], 'Call operands not statically resolved / IAT-shaped');
invTable(['dynjmp.'], 'Indirect jmp sites');
invTable(['jmptab.'], 'Jump-table / devirt inventory');
invTable(['known.'], 'Known host / exception entries');
invTable(['calltarget.import-thunk'], 'Static calls into import thunks');

// ---- tail candidates ----
console.log('\n## Tail candidates (protoTailKindOf rules; sites vs distinct)\n');
console.log('| selection | selected roots | droot sites | droot distinct | uref sites | uref distinct | uref classes |');
console.log('|---|---:|---:|---:|---:|---:|---|');
const tails = {};
for (const line of lines) {
  let m = /^c1a-audit: tail (\S+) selected=(\d+) droot-sites=(\d+) droot-distinct=(\d+) uref-sites=(\d+) uref-distinct=(\d+)$/.exec(line);
  if (m) {
    tails[m[1]] = { selected: Number(m[2]), ds: Number(m[3]), dd: Number(m[4]), us: Number(m[5]), ud: Number(m[6]), cls: [] };
    continue;
  }
  m = /^c1a-audit: tail (\S+) uref-class=(\S+) sites=(\d+) distinct=(\d+)$/.exec(line);
  if (m && tails[m[1]]) tails[m[1]].cls.push(`${m[2]} sites=${m[3]} distinct=${m[4]}`);
}
for (const [k, v] of Object.entries(tails)) {
  console.log(`| ${k} | ${v.selected} | ${v.ds} | ${v.dd} | ${v.us} | ${v.ud} | ${v.cls.join('; ')} |`);
}
console.log('\nControl (1,332 requested / 1,003 survivors):');
for (const line of ctrlLog.split(/\r?\n/)) {
  if (/^c1a-audit: tail /.test(line)) console.log('\n`' + line + '`');
}

// ---- N list ----
console.log('\n## N initial (76 distinct non-root D entries)\n');
console.log('| EA | owner | reasons |');
console.log('|---|---|---|');
const nrows = [];
for (const line of lines) {
  const m = /^c1a-audit: N-ea 0x([0-9A-Fa-f]{8}) owner=0x([0-9A-Fa-f]{8}) reasons=(\S+)$/.exec(line);
  if (m) nrows.push(m);
}
for (const m of nrows) console.log(`| 0x${m[1]} | 0x${m[2]} | ${m[3]} |`);
console.log(`\nN rows in log: ${nrows.length}`);
for (const line of lines) {
  if (/^c1a-audit: (N-initial|N-reason|promotion-sim baseline|promotion round|promotion-sim result)/.test(line)) {
    console.log('\n`' + line + '`');
  }
}

// ---- callbacks ----
console.log('\n## Known callback EAs (51 = 2 already-D + 49 remaining)\n');
console.log('| EA | producer/role | component root | root origin | entries | closure-root | T0 probe result | skip reason | U exception |');
console.log('|---|---|---|---|---:|---|---|---|---|');
const callbacks = [
  ['font EnumFontFamiliesExA', '45EAC0'], ['WndProc / DispatchMessageA', '4B92F0'],
  ['DDraw EnumDisplayModes', '43BEA0'], ['winmm timeSetEvent fptc', '4D5E40'],
  ['locale EnumSystemLocalesA', '4F80E0'], ['mesh CreateFrame', '47A1B0'],
  ['mesh CreateMeshContainer', '47A620'], ['mesh DestroyFrame', '479290'],
  ['mesh DestroyContainer', '47A220'],
  ['dshow renderer', '4D23F0'], ['dshow renderer', '4D2410'], ['dshow renderer', '487BC0'],
  ['dshow renderer', '4CFCF0'], ['dshow renderer', '4D5780'], ['dshow renderer', '4D5860'],
  ['dshow renderer', '4D5980'], ['dshow renderer', '4D3BB0'], ['dshow renderer', '4CFD60'],
  ['dshow renderer', '4D30A0'], ['dshow renderer', '4D02B0'],
  ['dshow source', '4CFE70'], ['dshow source', '4CFF20'], ['dshow source', '4CFFF0'],
  ['dshow source', '4CFD30'],
  ['dshow IPin', '4D2C70'], ['dshow IPin', '4D0D00'], ['dshow IPin', '4D1060'],
  ['dshow IMemInputPin', '4D55E0'], ['dshow IMemInputPin', '4D5610'],
  ['dshow IMemInputPin', '4D5600'], ['dshow IMemInputPin', '4D1250'],
  ['dshow IMemInputPin', '4D1310'], ['dshow IMemInputPin', '4D4730'],
  ['dshow IAsyncReader', '402970'], ['dshow IAsyncReader', '402990'],
  ['dshow IAsyncReader', '4D6E20'], ['dshow IAsyncReader', '402C70'],
  ['dshow IAsyncReader', '402DA0'], ['dshow IAsyncReader', '403030'],
  ['dshow IAsyncReader', '402EE0'], ['dshow IAsyncReader', '403090'],
  ['dshow IAsyncReader', '4030C0'], ['dshow IAsyncReader', '4030E0'],
  ['dshow IAsyncReader', '403100'],
  ['dshow CEnumPins', '4D0460'], ['dshow CEnumPins', '4D04C0'],
  ['dshow CEnumPins', '4D04E0'], ['dshow CEnumPins', '4D2920'],
  ['dshow CEnumPins', '4D0510'], ['dshow CEnumPins', '4D0560'],
  ['dshow CEnumPins', '4D2870'],
];
let cbCounts = { total: 0, roots: 0, nonRoots: 0, eligible: 0, skip: 0, u: 0 };
for (const [role, hex] of callbacks) {
  const ea = hex.toUpperCase().padStart(8, '0');
  const o = rootOrigin.get(ea);
  const p = probe.get(ea);
  ++cbCounts.total;
  if (o) ++cbCounts.roots; else { ++cbCounts.nonRoots; }
  if (p) { if (p.result === 'eligible') ++cbCounts.eligible; else ++cbCounts.skip; }
  if (o && o.u === 'yes') ++cbCounts.u;
  console.log(`| 0x${ea} | ${role} | ${o ? 'yes' : 'NO'} | ${o ? o.origin : '-'} | ${o ? o.entries : '-'} | ${p ? p.closureRoot : '-'} | ${p ? p.result : '-'} | ${p ? (p.reason || '-') : '-'} | ${o ? o.u : '-'} |`);
}
console.log('\n`' + JSON.stringify(cbCounts) + '`');

// ---- C1 dependency summary ----
console.log('\n## C1 dependency summary (audit-all)\n');
console.log('| dependency key | sites | distinct |');
console.log('|---|---:|---:|');
for (const line of lines) {
  let m = /^c1a-audit: dep-edge type=(\S+) src=(\S+) target-class=(\S+) sites=(\d+) distinct=(\d+)$/.exec(line);
  if (m) { console.log(`| edge ${m[1]} src=${m[2]} target=${m[3]} | ${m[4]} | ${m[5]} |`); continue; }
  m = /^c1a-audit: dep-dyncall kind=(\S+) sites=(\d+)$/.exec(line);
  if (m) { console.log(`| dyncall ${m[1]} | ${m[2]} | - |`); continue; }
  m = /^c1a-audit: dep-dynjmp kind=(\S+) sites=(\d+)$/.exec(line);
  if (m) { console.log(`| dynjmp ${m[1]} | ${m[2]} | - |`); continue; }
  m = /^c1a-audit: dep-jmptab key=(\S+) sites=(\d+) distinct=(\d+)$/.exec(line);
  if (m) { console.log(`| jmptab ${m[1]} | ${m[2]} | ${m[3]} |`); continue; }
  m = /^c1a-audit: dep-jmptab-summary (.*)$/.exec(line);
  if (m) { console.log(`\n\`${line}\``); continue; }
  m = /^c1a-audit: dep-import-thunks (.*)$/.exec(line);
  if (m) { console.log(`\n\`${line}\``); continue; }
  m = /^c1a-audit: dep-calltarget\.(\S+) sites=(\d+) distinct=(\d+)$/.exec(line);
  if (m && m[1] !== 'import-thunk') { console.log(`| calltarget ${m[1]} | ${m[2]} | ${m[3]} |`); continue; }
}
console.log('\n## Raw audit summary lines\n');
for (const line of lines) {
  if (/^c1a-audit: (selection|components total|role-def|entry-origin-limits|check|done)/.test(line)) console.log('\n`' + line + '`');
}
