#!/usr/bin/env node
// Read-only statistics for apps/age-engine/generated/{manual,manifest}.tsv.
// Zero dependencies; run with: node apps/age-engine/scripts/manual_stats.mjs [--top N] [--reason NAME] [--json]

import { readFileSync } from 'node:fs';
import { dirname, resolve, relative } from 'node:path';
import { fileURLToPath } from 'node:url';

const SCRIPT_PATH = fileURLToPath(import.meta.url);
const ROOT = resolve(dirname(SCRIPT_PATH), '..');
const MANIFEST_PATH = resolve(ROOT, 'generated', 'manifest.tsv');
const MANUAL_PATH = resolve(ROOT, 'generated', 'manual.tsv');
const WORKSPACE = resolve(ROOT, '..', '..');

const STATUS_ORDER = [
  'emitted_auto',
  'emitted_local_manual',
  'manual_function',
  'host_override',
  'not_generated',
];

function usage() {
  return [
    'Usage: node apps/age-engine/scripts/manual_stats.mjs [options]',
    '',
    'Read-only distribution statistics for generated/manual.tsv and generated/manifest.tsv.',
    '',
    'Options:',
    '  --top N          Size of Top-N lists (default: 15)',
    '  --reason NAME    Drill down into one reason from manual.tsv',
    '  --json           Emit structured JSON instead of text',
    '  -h, --help       Show this help',
    '',
    'Notes:',
    '  * Shares in JSON are fractions in [0, 1]; text output renders percentages.',
    '  * "single_reason_to_auto" counts emitted_local_manual functions whose manifest',
    '    reasons set contains exactly the one reason in question.',
    '  * A detail prefix strips trailing pending_push=... state, concrete @0x/at 0x',
    '    address suffixes, and replaces remaining hex addresses with 0xADDR.',
  ].join('\n');
}

function parseArgs(argv) {
  const opts = { top: 15, reason: null, json: false, help: false };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '--json') {
      opts.json = true;
    } else if (arg === '--help' || arg === '-h') {
      opts.help = true;
    } else if (arg === '--top' || arg.startsWith('--top=')) {
      const value = arg === '--top' ? argv[++i] : arg.slice('--top='.length);
      if (value === undefined || value === '') {
        throw new Error('--top requires a positive integer');
      }
      if (!/^\d+$/.test(value) || Number(value) < 1) {
        throw new Error(`--top expects a positive integer, got: ${value}`);
      }
      opts.top = Number(value);
    } else if (arg === '--reason' || arg.startsWith('--reason=')) {
      const value = arg === '--reason' ? argv[++i] : arg.slice('--reason='.length);
      if (value === undefined || value === '') {
        throw new Error('--reason requires a reason name');
      }
      opts.reason = value;
    } else {
      throw new Error(`unknown argument: ${arg}`);
    }
  }
  return opts;
}

function parseTsv(path, requiredColumns) {
  const text = readFileSync(path, 'utf8').replace(/^\uFEFF/, '');
  const lines = text.split(/\r?\n/);
  if (lines.length === 0 || lines[0] === '') {
    throw new Error(`empty TSV: ${path}`);
  }
  const header = lines[0].split('\t');
  for (const col of requiredColumns) {
    if (!header.includes(col)) {
      throw new Error(`missing column "${col}" in ${path}`);
    }
  }
  const rows = [];
  for (let lineNo = 2; lineNo <= lines.length; lineNo++) {
    const line = lines[lineNo - 1];
    if (line === '') continue;
    const cells = line.split('\t');
    const row = {};
    for (let i = 0; i < header.length; i++) {
      row[header[i]] = cells[i] ?? '';
    }
    row.__line = lineNo;
    rows.push(row);
  }
  return { header, rows };
}

function round6(value) {
  return Math.round(value * 1e6) / 1e6;
}

function share(count, total) {
  return total > 0 ? round6(count / total) : 0;
}

function pct(shareValue) {
  return `${(shareValue * 100).toFixed(2)}%`;
}

function parseReasonSet(value) {
  const set = new Set();
  if (!value || value === '-') return set;
  for (const part of value.split(';')) {
    const name = part.split('=')[0].trim();
    if (name) set.add(name);
  }
  return set;
}

function detailPrefix(detail) {
  const original = String(detail ?? '').trim();
  let s = original;
  s = s.replace(/\s+pending_push=.*$/, '');
  s = s.replace(/\s+@\s*0x[0-9a-fA-F]+.*$/, '');
  s = s.replace(/\s+at\s+0x[0-9a-fA-F]+.*$/, '');
  s = s.replace(/0x[0-9a-fA-F]+/g, '0xADDR');
  s = s.replace(/[\s@,;:=-]+$/, '').trim();
  return s || original;
}

function aggregate(rows, keyFn) {
  const groups = new Map();
  for (const row of rows) {
    const key = keyFn(row) || '(empty)';
    let group = groups.get(key);
    if (!group) {
      group = { key, rows: 0, functions: new Set() };
      groups.set(key, group);
    }
    group.rows++;
    group.functions.add(row.func_ea);
  }
  return [...groups.values()];
}

function sortGroups(groups) {
  return groups.sort((a, b) => b.rows - a.rows || a.key.localeCompare(b.key));
}

function groupJson(groups, total, nameField) {
  return sortGroups(groups).map((g) => ({
    [nameField]: g.key,
    rows: g.rows,
    share: share(g.rows, total),
    function_count: g.functions.size,
  }));
}

function collect(manifest, manual, opts) {
  const manualTotal = manual.rows.length;
  const uniqueManualFunctions = new Set(manual.rows.map((r) => r.func_ea)).size;

  const statusCounts = new Map();
  for (const row of manifest.rows) {
    statusCounts.set(row.status, (statusCounts.get(row.status) || 0) + 1);
  }
  const statusNames = [...STATUS_ORDER];
  for (const name of [...statusCounts.keys()].sort()) {
    if (!statusNames.includes(name)) statusNames.push(name);
  }
  const statuses = {};
  for (const name of statusNames) {
    const count = statusCounts.get(name) || 0;
    statuses[name] = {
      count,
      share: share(count, manifest.rows.length),
    };
  }

  // Per-reason rows from manual.tsv, plus single-reason high-leverage counts
  // derived from manifest.tsv's emitted_local_manual reasons field.
  const singleReasonFuncs = new Map();
  const singleFuncRows = new Map();
  for (const row of manifest.rows) {
    if (row.status !== 'emitted_local_manual') continue;
    const reasons = parseReasonSet(row.reasons);
    if (reasons.size !== 1) continue;
    const only = [...reasons][0];
    singleReasonFuncs.set(only, (singleReasonFuncs.get(only) || 0) + 1);
    if (!singleFuncRows.has(only)) singleFuncRows.set(only, []);
    singleFuncRows.get(only).push({
      func_ea: row.ea,
      symbol: row.symbol,
      status: row.status,
      primary_reason: row.primary_reason,
      manual_spots: Number(row.manual_spots) || 0,
    });
  }
  for (const list of singleFuncRows.values()) {
    list.sort((a, b) => b.manual_spots - a.manual_spots || a.func_ea.localeCompare(b.func_ea));
  }

  const reasonGroups = aggregate(manual.rows, (r) => r.reason);
  const reasons = sortGroups(reasonGroups).map((g) => ({
    reason: g.key,
    rows: g.rows,
    share: share(g.rows, manualTotal),
    unique_functions: g.functions.size,
    single_reason_to_auto: singleReasonFuncs.get(g.key) || 0,
  }));

  const topMnemonics = groupJson(
    aggregate(manual.rows, (r) => r.mnemonic),
    manualTotal,
    'mnemonic',
  ).slice(0, opts.top);

  const topForms = groupJson(
    aggregate(manual.rows, (r) => r.form),
    manualTotal,
    'form',
  ).slice(0, opts.top);

  const hotspots = manifest.rows
    .map((r) => ({
      func_ea: r.ea,
      symbol: r.symbol,
      status: r.status,
      primary_reason: r.primary_reason,
      manual_spots: Number(r.manual_spots) || 0,
    }))
    .filter((r) => r.manual_spots > 0)
    .sort((a, b) =>
      b.manual_spots - a.manual_spots ||
      a.func_ea.localeCompare(b.func_ea) ||
      a.symbol.localeCompare(b.symbol),
    )
    .slice(0, opts.top)
    .map((r, i) => ({ rank: i + 1, ...r }));

  let reasonDetail = null;
  if (opts.reason !== null) {
    const reasonRows = manual.rows.filter((r) => r.reason === opts.reason);
    const known = reasonGroups.some((g) => g.key === opts.reason);
    if (!known) {
      throw new Error(
        `unknown --reason "${opts.reason}". Available: ${sortGroups(reasonGroups)
          .map((g) => g.key)
          .join(', ')}`,
      );
    }
    const singleList = singleFuncRows.get(opts.reason) || [];
    reasonDetail = {
      reason: opts.reason,
      rows: reasonRows.length,
      share: share(reasonRows.length, manualTotal),
      unique_functions: new Set(reasonRows.map((r) => r.func_ea)).size,
      single_reason_to_auto: singleReasonFuncs.get(opts.reason) || 0,
      top_forms: groupJson(
        aggregate(reasonRows, (r) => r.form),
        reasonRows.length,
        'form',
      ).slice(0, opts.top),
      top_detail_prefixes: groupJson(
        aggregate(reasonRows, (r) => detailPrefix(r.detail)),
        reasonRows.length,
        'prefix',
      ).slice(0, opts.top),
      single_reason_functions_total: singleList.length,
      single_reason_functions: singleList.slice(0, opts.top),
    };
  }

  return {
    metadata: {
      generated_by: 'apps/age-engine/scripts/manual_stats.mjs',
      inputs: {
        manifest: relative(WORKSPACE, MANIFEST_PATH).split('\\').join('/'),
        manual: relative(WORKSPACE, MANUAL_PATH).split('\\').join('/'),
      },
      top: opts.top,
      reason: opts.reason,
    },
    overview: {
      manifest: {
        total: manifest.rows.length,
        statuses,
      },
      manual: {
        total_rows: manualTotal,
        unique_functions: uniqueManualFunctions,
      },
    },
    reasons,
    top_mnemonics: topMnemonics,
    top_forms: topForms,
    top_hotspots: hotspots,
    reason_detail: reasonDetail,
  };
}

function clip(text, max) {
  const s = String(text);
  return s.length <= max ? s : `${s.slice(0, max - 3)}...`;
}

function table(headers, rows, rightAlign = new Set()) {
  const widths = headers.map((h, i) =>
    Math.max(String(h).length, ...rows.map((r) => String(r[i] ?? '').length)),
  );
  const fmt = (cells) =>
    cells
      .map((cell, i) => {
        const s = String(cell ?? '');
        return rightAlign.has(i) ? s.padStart(widths[i]) : s.padEnd(widths[i]);
      })
      .join('  ')
      .replace(/\s+$/, '');
  const lines = [fmt(headers), widths.map((w) => '-'.repeat(w)).join('  ')];
  for (const row of rows) lines.push(fmt(row));
  return lines.join('\n');
}

function renderText(result) {
  const out = [];
  const { overview, metadata } = result;
  out.push('AGE manual stats');
  out.push(`manifest: ${metadata.inputs.manifest}`);
  out.push(`manual:   ${metadata.inputs.manual}`);
  out.push('');

  out.push('[Manifest status]');
  out.push(
    table(
      ['status', 'funcs', 'share'],
      Object.entries(overview.manifest.statuses).map(([name, v]) => [
        name,
        v.count,
        pct(v.share),
      ]),
      new Set([1, 2]),
    ),
  );
  out.push(`total manifest rows: ${overview.manifest.total}`);
  out.push('');

  out.push('[Manual overview]');
  out.push(
    table(
      ['metric', 'value'],
      [
        ['manual rows', overview.manual.total_rows],
        ['unique functions', overview.manual.unique_functions],
      ],
      new Set([1]),
    ),
  );
  out.push('');

  out.push(`[Reason distribution] (${result.reasons.length} reasons, sorted by rows)`);
  out.push(
    table(
      ['reason', 'rows', 'share', 'funcs', 'single-reason->auto'],
      result.reasons.map((r) => [
        r.reason,
        r.rows,
        pct(r.share),
        r.unique_functions,
        r.single_reason_to_auto,
      ]),
      new Set([1, 2, 3, 4]),
    ),
  );
  out.push('');

  out.push(`[Top ${metadata.top} mnemonics]`);
  out.push(
    table(
      ['mnemonic', 'rows', 'share', 'funcs'],
      result.top_mnemonics.map((m) => [m.mnemonic, m.rows, pct(m.share), m.function_count]),
      new Set([1, 2, 3]),
    ),
  );
  out.push('');

  out.push(`[Top ${metadata.top} forms]`);
  out.push(
    table(
      ['form', 'rows', 'share', 'funcs'],
      result.top_forms.map((f) => [f.form, f.rows, pct(f.share), f.function_count]),
      new Set([1, 2, 3]),
    ),
  );
  out.push('');

  out.push(`[Top ${metadata.top} manual hotspots by manual_spots]`);
  out.push(
    table(
      ['rank', 'manual_spots', 'ea', 'symbol', 'status', 'primary_reason'],
      result.top_hotspots.map((h) => [
        h.rank,
        h.manual_spots,
        h.func_ea,
        clip(h.symbol, 56),
        h.status,
        h.primary_reason,
      ]),
      new Set([0, 1]),
    ),
  );

  if (result.reason_detail) {
    const d = result.reason_detail;
    out.push('');
    out.push(`[Reason drilldown: ${d.reason}]`);
    out.push(
      table(
        ['metric', 'value'],
        [
          ['manual rows', d.rows],
          ['share of manual rows', pct(d.share)],
          ['unique functions', d.unique_functions],
          ['single-reason->auto functions', d.single_reason_to_auto],
        ],
      ),
    );
    out.push('');
    out.push(`Top ${metadata.top} forms for ${d.reason}`);
    out.push(
      table(
        ['form', 'rows', 'share', 'funcs'],
        d.top_forms.map((f) => [f.form, f.rows, pct(f.share), f.function_count]),
        new Set([1, 2, 3]),
      ),
    );
    out.push('');
    out.push(`Top ${metadata.top} detail prefixes for ${d.reason}`);
    out.push(
      table(
        ['detail_prefix', 'rows', 'share', 'funcs'],
        d.top_detail_prefixes.map((p) => [
          clip(p.prefix, 72),
          p.rows,
          pct(p.share),
          p.function_count,
        ]),
        new Set([1, 2, 3]),
      ),
    );
    out.push('');
    out.push(
      `Single-reason->auto functions for ${d.reason} ` +
        `(showing ${d.single_reason_functions.length} of ${d.single_reason_functions_total})`,
    );
    if (d.single_reason_functions.length === 0) {
      out.push('(none)');
    } else {
      out.push(
        table(
          ['rank', 'manual_spots', 'ea', 'symbol', 'status', 'primary_reason'],
          d.single_reason_functions.map((h, i) => [
            i + 1,
            h.manual_spots,
            h.func_ea,
            clip(h.symbol, 56),
            h.status,
            h.primary_reason,
          ]),
          new Set([0, 1]),
        ),
      );
    }
  }

  return `${out.join('\n')}\n`;
}

function main() {
  let opts;
  try {
    opts = parseArgs(process.argv.slice(2));
    if (opts.help) {
      process.stdout.write(`${usage()}\n`);
      return 0;
    }
    const manifest = parseTsv(MANIFEST_PATH, [
      'ea',
      'symbol',
      'status',
      'primary_reason',
      'manual_spots',
      'reasons',
    ]);
    const manual = parseTsv(MANUAL_PATH, [
      'func_ea',
      'symbol',
      'mnemonic',
      'reason',
      'form',
      'detail',
    ]);
    const result = collect(manifest, manual, opts);
    if (opts.json) {
      process.stdout.write(`${JSON.stringify(result, null, 2)}\n`);
    } else {
      process.stdout.write(renderText(result));
    }
    return 0;
  } catch (err) {
    process.stderr.write(`manual_stats: ${err instanceof Error ? err.message : String(err)}\n`);
    process.stderr.write('Run with --help for usage.\n');
    return 2;
  }
}

process.exitCode = main();
