#!/usr/bin/env node
// Scan generated functions_*.cpp for direct cross-function entry absorption
// (a function containing L_XXXXXXXX: or rt::manual_trap(..., 0xXXXXXXXX, ...)
// belonging to another entry in abi/v2/entries-v2.tsv).
//
// Zero external dependencies. Read-only.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const APP_DIR = path.resolve(__dirname, '..');

const LEVEL_RANK = { P0: 0, P1: 1, P2: 2, P3: 3 };

function parseHexEa(text) {
  const n = Number.parseInt(text, 16);
  return Number.isFinite(n) ? (n >>> 0) : null;
}

function fmtEa(ea) {
  return '0x' + (ea >>> 0).toString(16).toUpperCase().padStart(8, '0');
}

function parseArgs(argv) {
  const opts = {
    minLevel: 'P2',
    json: false,
    summary: false,
    failOn: null,
  };
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (a === '--min-level') {
      const v = String(argv[++i] ?? '').toUpperCase();
      if (!(v in LEVEL_RANK)) throw new Error(`invalid --min-level: ${v}`);
      opts.minLevel = v;
    } else if (a === '--include-label') {
      opts.minLevel = 'P3';
    } else if (a === '--json') {
      opts.json = true;
    } else if (a === '--summary') {
      opts.summary = true;
    } else if (a === '--fail-on') {
      const v = String(argv[++i] ?? '').toUpperCase();
      if (!(v in LEVEL_RANK)) throw new Error(`invalid --fail-on: ${v}`);
      opts.failOn = v;
    } else if (a === '--help' || a === '-h') {
      console.log(
        'Usage: node apps/age-engine/scripts/check_cross_fn_inline.mjs ' +
          '[--min-level P0|P1|P2|P3] [--include-label] [--summary] [--json] [--fail-on P0|P1|P2|P3]'
      );
      process.exit(0);
    } else {
      throw new Error(`unknown argument: ${a}`);
    }
  }
  return opts;
}

function loadGroups(filePath) {
  const byEa = new Map();
  const lines = fs.readFileSync(filePath, 'utf8').split(/\r?\n/);
  for (const line of lines) {
    if (!line || line.startsWith('#') || line.startsWith('ea\t')) continue;
    const cols = line.split('\t');
    if (cols.length < 12) continue;
    const ea = parseHexEa(cols[0]);
    if (ea === null) continue;
    byEa.set(ea, {
      ea,
      name: `sub_${cols[0].replace(/^0x/i, '')}`,
      kind: cols[8] === '-' ? cols[1] : cols[8],
      staticInsns: Number(cols[10]) || 0,
      parent: cols[3] === '-' ? null : parseHexEa(cols[3]),
      owner: cols[5] === '-' ? null : cols[5],
    });
  }
  return byEa;
}

function loadHostOverrides(filePath) {
  const set = new Map();
  const lines = fs.readFileSync(filePath, 'utf8').split(/\r?\n/);
  for (const line of lines) {
    if (!line || line.startsWith('#')) continue;
    const cols = line.split('\t');
    if (cols[0] !== 'HOST' || cols.length < 2) continue;
    const ea = parseHexEa(cols[1]);
    if (ea === null) continue;
    set.set(ea, {
      ea,
      reason: cols[2] ?? '',
      note: cols[3] ?? '',
    });
  }
  return set;
}

function listFunctionFiles(genDir) {
  return fs
    .readdirSync(genDir)
    .filter((name) => /^functions_\d+\.cpp$/.test(name))
    .sort()
    .map((name) => path.join(genDir, name));
}

function classify(target, hostOverrides) {
  if (hostOverrides.has(target.ea)) return 'P0';
  if (target.kind === 'collapsed') return 'P1';
  if (target.kind === 'proc') return 'P2';
  return 'P3';
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const groupsPath = path.join(APP_DIR, 'abi', 'v2', 'entries-v2.tsv');
  const hostPath = path.join(APP_DIR, 'abi', 'host-overrides.tsv');
  const genDir = path.join(APP_DIR, 'generated');

  const groupByEa = loadGroups(groupsPath);
  const hostOverrides = loadHostOverrides(hostPath);
  const files = listFunctionFiles(genDir);

  const reHeader = /^\/\/\s+(0x[0-9a-fA-F]{8})\s+(\S+)\s+kind=(\S+)/;
  const reLabel = /^L_([0-9a-fA-F]{8}):/;
  const reTrap = /rt::manual_trap\(\s*0x([0-9a-fA-F]+)u\s*,\s*0x([0-9a-fA-F]+)u\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)/;

  const hits = [];
  const counts = { P0: 0, P1: 0, P2: 0, P3: 0 };
  const byFile = {};
  const seenKey = new Set();

  for (const filePath of files) {
    const fileName = path.basename(filePath);
    const lines = fs.readFileSync(filePath, 'utf8').split(/\r?\n/);
    let cur = null;

    for (let i = 0; i < lines.length; i += 1) {
      const line = lines[i];
      const hm = reHeader.exec(line);
      if (hm) {
        const ea = parseHexEa(hm[1]);
        cur = {
          ea,
          name: hm[2],
          kind: hm[3],
          file: fileName,
          line: i + 1,
        };
        continue;
      }
      if (!cur) continue;

      let targetEa = null;
      let sourceKind = null;
      let detail = '';

      const lm = reLabel.exec(line);
      if (lm) {
        targetEa = parseHexEa(lm[1]);
        sourceKind = 'label';
      } else {
        const tm = reTrap.exec(line);
        if (tm) {
          targetEa = parseHexEa(tm[2]);
          sourceKind = 'manual_trap';
          detail = `${tm[3]}:${tm[4]}`;
        }
      }

      if (targetEa === null || targetEa === cur.ea) continue;
      const target = groupByEa.get(targetEa);
      if (!target) continue;
      if (target.parent === cur.ea || target.owner === cur.name) continue;

      const dedupKey = `${cur.ea}:${targetEa}:${sourceKind}`;
      if (seenKey.has(dedupKey)) continue;
      seenKey.add(dedupKey);

      const level = classify(target, hostOverrides);
      counts[level] += 1;
      byFile[fileName] = (byFile[fileName] ?? 0) + 1;

      const host = hostOverrides.get(targetEa);
      hits.push({
        level,
        file: fileName,
        line: i + 1,
        fnEa: fmtEa(cur.ea),
        fnName: cur.name,
        fnKind: cur.kind,
        targetEa: fmtEa(targetEa),
        targetName: target.name,
        targetKind: target.kind,
        sourceKind,
        detail: host ? `${host.reason} ${host.note}`.trim() : detail,
      });
    }
  }

  const maxRank = LEVEL_RANK[opts.minLevel];
  const filtered = hits
    .filter((h) => LEVEL_RANK[h.level] <= maxRank)
    .sort((a, b) => {
      const r = LEVEL_RANK[a.level] - LEVEL_RANK[b.level];
      if (r !== 0) return r;
      if (a.fnEa !== b.fnEa) return a.fnEa.localeCompare(b.fnEa);
      return a.targetEa.localeCompare(b.targetEa);
    });

  if (opts.json) {
    console.log(
      JSON.stringify(
        {
          total: hits.length,
          counts,
          minLevel: opts.minLevel,
          filteredCount: filtered.length,
          hits: opts.summary ? [] : filtered,
        },
        null,
        2
      )
    );
  } else {
    console.log(
      `cross_fn_inline_total=${hits.length} P0=${counts.P0} P1=${counts.P1} P2=${counts.P2} P3=${counts.P3}`
    );
    if (!opts.summary) {
      for (const h of filtered) {
        console.log(
          `${h.level}\t${h.file}:${h.line}\t${h.fnEa}\t${h.fnName}\t->\t${h.targetEa}\t${h.targetName}(${h.targetKind})\t${h.sourceKind}\t${h.detail}`
        );
      }
    }
  }

  if (opts.failOn !== null) {
    const failRank = LEVEL_RANK[opts.failOn];
    const failCount = hits.filter((h) => LEVEL_RANK[h.level] <= failRank).length;
    if (failCount > 0) process.exit(1);
  }
}

main();
