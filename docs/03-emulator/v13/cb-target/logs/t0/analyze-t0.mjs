#!/usr/bin/env node
// T0 analysis only: extract the known callback EAs / U exceptions from the probe log.
// The EA list lives HERE (analysis), NOT in the generator / product selection.
import fs from 'node:fs';

const logPath = process.argv[2] || 'E:\\Projects\\amayui-re\\.tmp\\v13-t0\\all-components.log';
const text = fs.readFileSync(logPath, 'utf8');
const rows = new Map();
for (const line of text.split(/\r?\n/)) {
  const m = /^proto-dabi-probe: root=0x([0-9A-Fa-f]{8}) closure-root=(\S+) entries=(\d+) result=(\w+)(?: reason=(.*))?$/.exec(line);
  if (!m) continue;
  const ea = m[1].toUpperCase();
  rows.set(ea, { ea, closureRoot: m[2], entries: Number(m[3]), result: m[4], reason: m[5] || '' });
}

// 51 statically-enumerated callback EAs (2 already-D + 49 remaining). Source: docs/03-emulator/v13/cb-target/design.md §1.3/§1.4.
const callbacks = [
  ['font EnumFontFamiliesExA', '45EAC0'],
  ['WndProc / DispatchMessageA', '4B92F0'],
  ['DDraw EnumDisplayModes', '43BEA0'],
  ['winmm timeSetEvent fptc', '4D5E40'],
  ['locale EnumSystemLocalesA', '4F80E0'],
  ['mesh CreateFrame', '47A1B0'],
  ['mesh CreateMeshContainer', '47A620'],
  ['mesh DestroyFrame', '479290'],
  ['mesh DestroyContainer', '47A220'],
  // dshow: renderer filter 0x52F43C
  ['dshow renderer', '4D23F0'],
  ['dshow renderer', '4D2410'],
  ['dshow renderer', '487BC0'],
  ['dshow renderer', '4CFCF0'],
  ['dshow renderer', '4D5780'],
  ['dshow renderer', '4D5860'],
  ['dshow renderer', '4D5980'],
  ['dshow renderer', '4D3BB0'],
  ['dshow renderer', '4CFD60'],
  ['dshow renderer', '4D30A0'],
  ['dshow renderer', '4D02B0'],
  // dshow: source filter 0x51D9A4
  ['dshow source', '4CFE70'],
  ['dshow source', '4CFF20'],
  ['dshow source', '4CFFF0'],
  ['dshow source', '4CFD30'],
  // dshow: IPin 0x52F57C
  ['dshow IPin', '4D2C70'],
  ['dshow IPin', '4D0D00'],
  ['dshow IPin', '4D1060'],
  // dshow: IMemInputPin 0x52F53C
  ['dshow IMemInputPin', '4D55E0'],
  ['dshow IMemInputPin', '4D5610'],
  ['dshow IMemInputPin', '4D5600'],
  ['dshow IMemInputPin', '4D1250'],
  ['dshow IMemInputPin', '4D1310'],
  ['dshow IMemInputPin', '4D4730'],
  // dshow: IAsyncReader 0x51D95C
  ['dshow IAsyncReader', '402970'],
  ['dshow IAsyncReader', '402990'],
  ['dshow IAsyncReader', '4D6E20'],
  ['dshow IAsyncReader', '402C70'],
  ['dshow IAsyncReader', '402DA0'],
  ['dshow IAsyncReader', '403030'],
  ['dshow IAsyncReader', '402EE0'],
  ['dshow IAsyncReader', '403090'],
  ['dshow IAsyncReader', '4030C0'],
  ['dshow IAsyncReader', '4030E0'],
  ['dshow IAsyncReader', '403100'],
  // dshow: CEnumPins 0x52F2C0
  ['dshow CEnumPins', '4D0460'],
  ['dshow CEnumPins', '4D04C0'],
  ['dshow CEnumPins', '4D04E0'],
  ['dshow CEnumPins', '4D2920'],
  ['dshow CEnumPins', '4D0510'],
  ['dshow CEnumPins', '4D0560'],
  ['dshow CEnumPins', '4D2870'],
];
const uExceptions = [
  ['U-seh (5 entry)', '41389A'],
  ['U-seh (3 entry)', '513B90'],
  ['U-hook (17 entry)', '4BA6B0'],
  ['U-hook (143 entry)', '4BA890'],
];

function emitTable(title, list) {
  console.log(`\n## ${title}\n`);
  console.log('| EA | producer/role | component root? | entries | closure-root | result | skip reason |');
  console.log('|---|---|---|---:|---|---|---|');
  for (const [role, hex] of list) {
    const r = rows.get(hex.toUpperCase().padStart(8, '0'));
    if (!r) {
      console.log(`| 0x${hex} | ${role} | MISSING FROM LOG | - | - | - | - |`);
      continue;
    }
    console.log(`| 0x${r.ea} | ${role} | yes | ${r.entries} | ${r.closureRoot} | ${r.result} | ${r.reason.replace(/\|/g, '\\|') || '-'} |`);
  }
}

emitTable('Known callback EAs (51 = 2 already-D + 49 remaining)', callbacks);
emitTable('4 U-function exceptions', uExceptions);

const counts = new Map();
for (const r of rows.values()) {
  const key = `${r.closureRoot}|${r.result}`;
  counts.set(key, (counts.get(key) || 0) + 1);
}
console.log('\n## Row counts from log\n');
console.log('total rows:', rows.size);
for (const [k, v] of [...counts.entries()].sort()) console.log(`${k}: ${v}`);
console.log('callback rows found:', callbacks.filter(([, ea]) => rows.has(ea.toUpperCase().padStart(8, '0'))).length, '/', callbacks.length);
