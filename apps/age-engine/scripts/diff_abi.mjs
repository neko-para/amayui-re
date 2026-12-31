#!/usr/bin/env node
/**
 * Zero-dependency read-only ABI diff script.
 * Compares existing manifest.tsv / indirect_calls.tsv / indirect-overrides.tsv
 * against unified constraint dataflow outputs (abi_summary.tsv / fn_ptrs.tsv / diagnostics.tsv).
 */

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const AGE_ENGINE_DIR = path.resolve(__dirname, '..');

// emit::RegArgMask 6-bit layout
const REG_BITS = [
  ['eax', 0x01],
  ['ecx', 0x02],
  ['edx', 0x04],
  ['ebx', 0x08],
  ['esi', 0x10],
  ['edi', 0x20],
];
const MASK_THISCALL_SUBSET = 0x06; // ecx | edx
const MASK_NON_THISCALL = 0x39;    // eax | ebx | esi | edi

function parseArgs(argv) {
  const args = {
    newDir: null,
    outDir: '/tmp/abi_diff',
    manifest: path.join(AGE_ENGINE_DIR, 'generated', 'manifest.tsv'),
    indirectCalls: path.join(AGE_ENGINE_DIR, 'generated', 'indirect_calls.tsv'),
    indirectOverrides: path.join(AGE_ENGINE_DIR, 'abi', 'indirect-overrides.tsv'),
  };
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--new-dir' && i + 1 < argv.length) args.newDir = argv[++i];
    else if (a === '--out-dir' && i + 1 < argv.length) args.outDir = argv[++i];
    else if (a === '--manifest' && i + 1 < argv.length) args.manifest = argv[++i];
    else if (a === '--indirect-calls' && i + 1 < argv.length) args.indirectCalls = argv[++i];
    else if (a === '--indirect-overrides' && i + 1 < argv.length) args.indirectOverrides = argv[++i];
    else {
      console.error(`Unknown or incomplete argument: ${a}`);
      process.exit(1);
    }
  }
  if (!args.newDir) {
    console.error(
      'Usage: node apps/age-engine/scripts/diff_abi.mjs --new-dir <dir> [--out-dir <dir>] [--manifest <file>] [--indirect-calls <file>] [--indirect-overrides <file>]'
    );
    process.exit(1);
  }
  return args;
}

function parseEa(raw) {
  if (raw == null) return null;
  const s = String(raw).trim();
  if (!s || s === '-') return null;
  const v = s.startsWith('0x') || s.startsWith('0X') ? parseInt(s, 16) : parseInt(s, 16);
  if (!Number.isFinite(v)) return null;
  return v >>> 0;
}

function fmtEa(ea) {
  if (ea == null) return '-';
  return '0x' + (ea >>> 0).toString(16).toUpperCase().padStart(8, '0');
}

function parseMask(raw) {
  if (raw == null) return 0;
  const s = String(raw).trim();
  if (!s || s === '-' || s === 'unset') return 0;
  const v = s.startsWith('0x') || s.startsWith('0X') ? parseInt(s, 16) : parseInt(s, 10);
  if (!Number.isFinite(v)) return 0;
  return v & 0x3f;
}

function fmtMask(mask) {
  return '0x' + (mask & 0x3f).toString(16).toUpperCase().padStart(2, '0');
}

function maskToNames(mask) {
  const names = [];
  for (const [name, bit] of REG_BITS) {
    if (mask & bit) names.push(name);
  }
  return names.length ? names.join(',') : '-';
}

function flagBit(val) {
  if (val == null) return 0;
  const s = String(val).trim().toLowerCase();
  return s === '1' || s === 'yes' || s === 'true' ? 1 : 0;
}

function rowToMask6(row) {
  let m = 0;
  if (flagBit(row.eax)) m |= 0x01;
  if (flagBit(row.ecx)) m |= 0x02;
  if (flagBit(row.edx)) m |= 0x04;
  if (flagBit(row.ebx)) m |= 0x08;
  if (flagBit(row.esi)) m |= 0x10;
  if (flagBit(row.edi)) m |= 0x20;
  return m;
}

function normLower(val, fallback = 'unknown') {
  if (val == null) return fallback;
  const s = String(val).trim().toLowerCase();
  if (!s || s === '-') return fallback;
  return s;
}

function normStackSlots(val) {
  if (val == null) return 'unset';
  const s = String(val).trim().toLowerCase();
  if (!s) return 'unset';
  if (s === 'unset' || s === 'conflict' || s === 'unknown') return s;
  if (s === '-') return '0';
  const n = parseInt(s, 10);
  return Number.isFinite(n) ? String(n) : s;
}

function manifestStackSlots(stackOffsets) {
  if (stackOffsets == null) return '0';
  const s = String(stackOffsets).trim();
  if (!s || s === '-' || s.toLowerCase() === 'na') return '0';
  const parts = s.split(',').map((p) => p.trim()).filter(Boolean);
  return String(parts.length);
}

function parseTsv(filePath, { allowExtraCols = false } = {}) {
  const text = fs.readFileSync(filePath, 'utf8');
  const lines = text.split(/\r?\n/);
  let headers = null;
  const rows = [];
  for (const line of lines) {
    if (!line || line.startsWith('#')) continue;
    const cols = line.split('\t');
    if (!headers) {
      headers = cols.map((h) => h.trim());
      continue;
    }
    const obj = {};
    for (let i = 0; i < headers.length; i++) {
      obj[headers[i]] = i < cols.length ? cols[i] : '';
    }
    if (allowExtraCols && cols.length > headers.length) {
      obj._extraCols = cols.slice(headers.length);
    } else {
      obj._extraCols = [];
    }
    rows.push(obj);
  }
  return { headers: headers || [], rows };
}

function addDiag(map, ea, code) {
  if (ea == null || !code) return;
  let set = map.get(ea);
  if (!set) {
    set = new Set();
    map.set(ea, set);
  }
  set.add(code);
}

function fmtDiagSet(set) {
  if (!set || set.size === 0) return '-';
  return Array.from(set).sort().join(',');
}

function compareCountMap(map) {
  return Array.from(map.entries()).sort((a, b) => {
    if (b[1] !== a[1]) return b[1] - a[1];
    return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0;
  });
}

function inc(map, key) {
  map.set(key, (map.get(key) || 0) + 1);
}

function addSample(map, key, ea, limit = 5) {
  let arr = map.get(key);
  if (!arr) {
    arr = [];
    map.set(key, arr);
  }
  if (arr.length < limit) arr.push(fmtEa(ea));
}

function writeTsv(filePath, header, rows) {
  const lines = [header.join('\t')];
  for (const r of rows) lines.push(r.join('\t'));
  fs.writeFileSync(filePath, lines.join('\n') + '\n', 'utf8');
}

function classifyRegAndStack(ovrMask, newMask, ovrStack, newStack) {
  const missingBits = ovrMask & ~newMask;
  const extraBits = newMask & ~ovrMask;
  if (missingBits !== 0 && extraBits !== 0) return { status: 'reg_mixed', missingBits, extraBits };
  if (missingBits !== 0) return { status: 'reg_missing', missingBits, extraBits };
  if (extraBits !== 0) return { status: 'reg_extra', missingBits, extraBits };
  if (ovrStack !== newStack) return { status: 'stack_args_mismatch', missingBits: 0, extraBits: 0 };
  return { status: 'exact_match', missingBits: 0, extraBits: 0 };
}

function main() {
  const args = parseArgs(process.argv);
  fs.mkdirSync(args.outDir, { recursive: true });

  const abiSummaryPath = path.join(args.newDir, 'abi_summary.tsv');
  const fnPtrsPath = path.join(args.newDir, 'fn_ptrs.tsv');
  const diagnosticsPath = path.join(args.newDir, 'diagnostics.tsv');

  const manifestData = parseTsv(args.manifest);
  const indirectCallsData = parseTsv(args.indirectCalls);
  const indirectOverridesData = parseTsv(args.indirectOverrides, { allowExtraCols: true });
  const abiSummaryData = parseTsv(abiSummaryPath);
  const fnPtrsData = parseTsv(fnPtrsPath);
  const diagnosticsData = parseTsv(diagnosticsPath);

  // Index new outputs by unsigned 32-bit EA
  const abiByEa = new Map();
  for (const row of abiSummaryData.rows) {
    const ea = parseEa(row.func_ea);
    if (ea != null) abiByEa.set(ea, row);
  }

  const fnPtrByEa = new Map();
  for (const row of fnPtrsData.rows) {
    const ea = parseEa(row.site_ea);
    if (ea != null) fnPtrByEa.set(ea, row);
  }

  const diagByEa = new Map();
  const diagByFunc = new Map();
  for (const row of diagnosticsData.rows) {
    const code = (row.code || '').trim();
    addDiag(diagByEa, parseEa(row.ea), code);
    addDiag(diagByFunc, parseEa(row.func_ea), code);
  }

  // ==================== AXIS A: indirect-overrides.tsv vs fn_ptrs.tsv ====================
  const axisARows = [];
  const axisACounts = new Map();
  const axisAAttr = new Map();
  const axisASamples = new Map();

  const sortedOverrides = indirectOverridesData.rows
    .map((r) => ({ ea: parseEa(r.call_ea), r }))
    .filter((x) => x.ea != null)
    .sort((a, b) => a.ea - b.ea);

  for (const { ea, r } of sortedOverrides) {
    const ovrMask = rowToMask6(r);
    const ovrStack = normStackSlots(r.stack_args);
    const ovrRetKind = r._extraCols.length >= 1 ? normLower(r._extraCols[0], '-') : '-';
    const ovrCleanup = r._extraCols.length >= 2 ? normLower(r._extraCols[1], '-') : '-';
    const note = (r.note || '').replace(/\t|\r|\n/g, ' ');

    const fp = fnPtrByEa.get(ea);
    const diagSet = diagByEa.get(ea);
    const diagStr = fmtDiagSet(diagSet);
    const hasDiag = diagSet && diagSet.size > 0 ? 'yes' : 'no';

    let status = 'exact_match';
    let missingBits = 0;
    let extraBits = 0;
    let newMask = 0;
    let newStack = '-';
    let newRetKind = '-';
    let newCleanup = '-';
    let newTargetKind = '-';
    let newTargets = '-';
    let newSource = '-';

    if (!fp) {
      status = 'missing_site';
    } else {
      newTargetKind = normLower(fp.target_kind, '-');
      newTargets = (fp.targets || '-').trim() || '-';
      newMask = parseMask(fp.abi_reg_mask);
      newStack = normStackSlots(fp.stack_args);
      newRetKind = normLower(fp.return_kind, 'unset');
      newCleanup = normLower(fp.cleanup, 'unset');
      newSource = normLower(fp.source, '-');

      if (newTargets === '-') {
        status = 'unresolved_target';
      } else {
        const cmp = compareOverrideWithFnPtr(ovrMask, newMask, ovrStack, newStack, ovrRetKind, newRetKind, ovrCleanup, newCleanup);
        status = cmp.status;
        missingBits = cmp.missingBits;
        extraBits = cmp.extraBits;
      }
    }

    inc(axisACounts, status);
    const attrKey = `${newTargetKind}|has_diag=${hasDiag}|${status}`;
    inc(axisAAttr, attrKey);
    addSample(axisASamples, status, ea);

    axisARows.push([
      fmtEa(ea),
      status,
      fmtMask(ovrMask),
      fp ? fmtMask(newMask) : '-',
      maskToNames(missingBits),
      maskToNames(extraBits),
      ovrStack,
      newStack,
      ovrRetKind,
      newRetKind,
      ovrCleanup,
      newCleanup,
      newTargetKind,
      newTargets,
      newSource,
      diagStr,
      note,
    ]);
  }

  writeTsv(
    path.join(args.outDir, 'diff_indirect_overrides.tsv'),
    [
      'call_ea',
      'status',
      'ovr_mask',
      'new_mask',
      'missing_regs',
      'extra_regs',
      'ovr_stack',
      'new_stack',
      'ovr_ret_kind',
      'new_ret_kind',
      'ovr_cleanup',
      'new_cleanup',
      'new_target_kind',
      'new_targets',
      'new_source',
      'diag_codes',
      'note',
    ],
    axisARows
  );

  // ==================== AXIS B: generated/indirect_calls.tsv vs fn_ptrs.tsv ====================
  const axisBMatrix = new Map(); // target_kind -> { both, oldOnly, newOnly, neither, missingSite }
  const axisBAbiCounts = new Map();
  const axisBSamples = new Map();
  const axisBRows = [];

  const sortedIndirectCalls = indirectCallsData.rows
    .map((r) => ({ ea: parseEa(r.call_ea), r }))
    .filter((x) => x.ea != null)
    .sort((a, b) => a.ea - b.ea);

  for (const { ea, r } of sortedIndirectCalls) {
    const targetKind = normLower(r.target_kind, 'unknown');
    const oldNote = (r.note || '').trim();
    const oldHasTarget =
      /(?:^|;\s*)target=(?!(?:not_attempted|unresolved|none|-)(?:;|\s|$))\S|^import\s+/i.test(
        oldNote
      );
    const fp = fnPtrByEa.get(ea);
    const newHasTarget = fp != null && (fp.targets || '-').trim() !== '-' && (fp.targets || '').trim() !== '';

    let cell = axisBMatrix.get(targetKind);
    if (!cell) {
      cell = { both: 0, oldOnly: 0, newOnly: 0, neither: 0, missingSite: 0 };
      axisBMatrix.set(targetKind, cell);
    }

    let resolution = '';
    if (!fp) cell.missingSite++;
    if (oldHasTarget && newHasTarget) {
      cell.both++;
      resolution = 'both_resolved';
    } else if (oldHasTarget && !newHasTarget) {
      cell.oldOnly++;
      resolution = fp ? 'old_only_unresolved' : 'old_only_missing_site';
    } else if (!oldHasTarget && newHasTarget) {
      cell.newOnly++;
      resolution = 'new_only';
    } else {
      cell.neither++;
      resolution = fp ? 'neither_unresolved' : 'neither_missing_site';
    }

    const oldMask = rowToMask6(r);
    const oldStack = normStackSlots(r.stack_args);
    const newMask = fp ? parseMask(fp.abi_reg_mask) : 0;
    const newStack = fp ? normStackSlots(fp.stack_args) : '-';
    const newTargets = fp ? (fp.targets || '-').trim() : '-';
    const diagStr = fmtDiagSet(diagByEa.get(ea));

    let abiStatus = '-';
    let missingBits = 0;
    let extraBits = 0;
    if (resolution === 'both_resolved') {
      const cmp = classifyRegAndStack(oldMask, newMask, oldStack, newStack);
      abiStatus = cmp.status;
      missingBits = cmp.missingBits;
      extraBits = cmp.extraBits;
      inc(axisBAbiCounts, abiStatus);
      addSample(axisBSamples, `abi:${abiStatus}`, ea);
    }

    const isDiff = resolution !== 'both_resolved' || abiStatus !== 'exact_match';
    if (isDiff) {
      axisBRows.push([
        fmtEa(ea),
        targetKind,
        resolution,
        abiStatus,
        oldHasTarget ? '1' : '0',
        newHasTarget ? '1' : '0',
        fmtMask(oldMask),
        fp ? fmtMask(newMask) : '-',
        maskToNames(missingBits),
        maskToNames(extraBits),
        oldStack,
        newStack,
        newTargets,
        fp ? normLower(fp.source, '-') : '-',
        diagStr,
        oldNote.replace(/\t|\r|\n/g, ' '),
      ]);
    }
  }

  writeTsv(
    path.join(args.outDir, 'diff_indirect_calls.tsv'),
    [
      'call_ea',
      'target_kind',
      'resolution',
      'abi_status',
      'old_has_target',
      'new_has_target',
      'old_mask',
      'new_mask',
      'missing_regs',
      'extra_regs',
      'old_stack',
      'new_stack',
      'new_targets',
      'new_source',
      'diag_codes',
      'old_note',
    ],
    axisBRows
  );

  // ==================== AXIS C: manifest.tsv (auto) vs abi_summary.tsv ====================
  const axisCCounts = new Map();
  const axisCSamples = new Map();
  const axisCManualCounts = new Map();
  const axisCOtherSourceCounts = new Map();
  const axisCDiffItems = [];

  const AXIS_C_WEIGHT = {
    new_found_conflict: 7,
    cleanup_or_ret_mismatch: 6,
    new_drops_ecx_or_edx: 5,
    new_adds_ecx_or_edx: 4,
    new_extra_non_thiscall_regs: 3,
    new_unset_where_auto_known: 2,
    missing_in_new: 1,
  };

  for (const r of manifestData.rows) {
    const ea = parseEa(r.ea);
    if (ea == null) continue;
    const abiSource = normLower(r.abi_source, 'none');
    const abi = abiByEa.get(ea);

    const oldMask = (flagBit(r.ecx) ? 0x02 : 0) | (flagBit(r.edx) ? 0x04 : 0);
    const oldStack = manifestStackSlots(r.stack_offsets);
    const oldCleanup = normLower(r.cleanup, 'unknown');
    const oldRetRaw = (r.ret_imm || '').trim();
    const oldRet = oldRetRaw && oldRetRaw !== '-' && oldRetRaw.toLowerCase() !== 'na' ? oldRetRaw : '';

    const status = classifyManifestRow(abi, oldMask, oldCleanup, oldRet);

    if (abiSource === 'manual') {
      inc(axisCManualCounts, status);
      continue;
    }
    if (abiSource !== 'auto') {
      inc(axisCOtherSourceCounts, `${abiSource}:${status}`);
      continue;
    }

    inc(axisCCounts, status);
    addSample(axisCSamples, status, ea);

    if (status !== 'agree_ecx_edx_cleanup_ret') {
      const newMask = abi ? parseMask(abi.reg_arg_mask) : 0;
      const newStack = abi ? normStackSlots(abi.stack_args) : '-';
      const newCleanup = abi ? normLower(abi.cleanup, 'unset') : '-';
      const newRet = abi ? normLower(abi.ret_bytes, 'unset') : '-';
      const newRetKind = abi ? normLower(abi.return_kind, 'unset') : '-';
      const newSource = abi ? normLower(abi.source, '-') : '-';
      const extraRegs = maskToNames(newMask & MASK_NON_THISCALL);
      const diagStr = fmtDiagSet(diagByFunc.get(ea));

      axisCDiffItems.push({
        weight: AXIS_C_WEIGHT[status] || 0,
        ea,
        cols: [
          fmtEa(ea),
          r.symbol || '-',
          status,
          fmtMask(oldMask),
          abi ? fmtMask(newMask) : '-',
          extraRegs,
          oldStack,
          newStack,
          oldCleanup,
          newCleanup,
          oldRet || '-',
          newRet,
          normLower(r.return_kind, 'unknown'),
          newRetKind,
          newSource,
          diagStr,
        ],
      });
    }
  }

  axisCDiffItems.sort((a, b) => {
    if (b.weight !== a.weight) return b.weight - a.weight;
    return a.ea - b.ea;
  });

  writeTsv(
    path.join(args.outDir, 'diff_manifest_auto.tsv'),
    [
      'ea',
      'symbol',
      'status',
      'old_ecx_edx_mask',
      'new_mask',
      'new_non_thiscall_regs',
      'old_stack_slots',
      'new_stack_slots',
      'old_cleanup',
      'new_cleanup',
      'old_ret_imm',
      'new_ret_bytes',
      'old_return_kind',
      'new_return_kind',
      'new_source',
      'diag_codes',
    ],
    axisCDiffItems.map((x) => x.cols)
  );

  // ==================== summary.md ====================
  const md = [];
  md.push('# ABI 对比基线报告');
  md.push('');
  md.push(`- **新分析目录**: \`${args.newDir}\``);
  md.push(`- **输出目录**: \`${args.outDir}\``);
  md.push(
    `- **输入规模**: manifest=${manifestData.rows.length}, indirect_calls=${indirectCallsData.rows.length}, indirect_overrides=${sortedOverrides.length}, abi_summary=${abiSummaryData.rows.length}, fn_ptrs=${fnPtrsData.rows.length}, diagnostics=${diagnosticsData.rows.length}`
  );
  md.push('');

  // Axis A
  md.push('## 轴 A：`indirect-overrides.tsv` vs `fn_ptrs.tsv`');
  md.push('');
  md.push('| 分类 | 计数 | 占比 | 样例 EA |');
  md.push('|---|---:|---:|---|');
  const aTotal = sortedOverrides.length || 1;
  for (const [k, v] of compareCountMap(axisACounts)) {
    const pct = ((v / aTotal) * 100).toFixed(1) + '%';
    const samples = (axisASamples.get(k) || []).join(', ');
    md.push(`| \`${k}\` | ${v} | ${pct} | ${samples} |`);
  }
  md.push('');
  md.push('### 轴 A 归因聚合（Top 20: `target_kind|has_diag|status`）');
  md.push('');
  md.push('| 维度 | 计数 |');
  md.push('|---|---:|');
  for (const [k, v] of compareCountMap(axisAAttr).slice(0, 20)) {
    md.push(`| \`${k}\` | ${v} |`);
  }
  md.push('');

  // Axis B
  md.push('## 轴 B：`generated/indirect_calls.tsv` vs `fn_ptrs.tsv`');
  md.push('');
  md.push('### 目标解析覆盖矩阵（2×2）');
  md.push('');
  md.push('| `target_kind` | 双方均解出 | 仅旧有目标 | 仅新有目标 | 双方均未解出 | 其中新缺失 site |');
  md.push('|---|---:|---:|---:|---:|---:|');
  const kinds = Array.from(axisBMatrix.keys()).sort();
  let sumBoth = 0, sumOld = 0, sumNew = 0, sumNeither = 0, sumMiss = 0;
  for (const kind of kinds) {
    const c = axisBMatrix.get(kind);
    sumBoth += c.both; sumOld += c.oldOnly; sumNew += c.newOnly; sumNeither += c.neither; sumMiss += c.missingSite;
    md.push(`| \`${kind}\` | ${c.both} | ${c.oldOnly} | ${c.newOnly} | ${c.neither} | ${c.missingSite} |`);
  }
  md.push(`| **合计** | **${sumBoth}** | **${sumOld}** | **${sumNew}** | **${sumNeither}** | **${sumMiss}** |`);
  md.push('');
  md.push('### 双方均解出时的 ABI 分类');
  md.push('');
  md.push('| 分类 | 计数 | 样例 EA |');
  md.push('|---|---:|---|');
  for (const [k, v] of compareCountMap(axisBAbiCounts)) {
    const samples = (axisBSamples.get(`abi:${k}`) || []).join(', ');
    md.push(`| \`${k}\` | ${v} | ${samples} |`);
  }
  md.push('');

  // Axis C
  md.push('## 轴 C：`generated/manifest.tsv` (`abi_source=auto`) vs `abi_summary.tsv`');
  md.push('');
  const cAutoTotal = Array.from(axisCCounts.values()).reduce((a, b) => a + b, 0) || 1;
  md.push('| 分类 | 计数 | 占比 | 样例 EA |');
  md.push('|---|---:|---:|---|');
  for (const [k, v] of compareCountMap(axisCCounts)) {
    const pct = ((v / cAutoTotal) * 100).toFixed(1) + '%';
    const samples = (axisCSamples.get(k) || []).join(', ');
    md.push(`| \`${k}\` | ${v} | ${pct} | ${samples} |`);
  }
  md.push('');
  md.push('### 对照：`manifest.tsv` (`abi_source=manual`)');
  md.push('');
  md.push('| 分类 | 计数 |');
  md.push('|---|---:|');
  for (const [k, v] of compareCountMap(axisCManualCounts)) {
    md.push(`| \`${k}\` | ${v} |`);
  }
  if (axisCOtherSourceCounts.size > 0) {
    md.push('');
    md.push('其他 `abi_source` 计数：' + compareCountMap(axisCOtherSourceCounts).map(([k, v]) => `\`${k}\`=${v}`).join(', '));
  }
  md.push('');

  fs.writeFileSync(path.join(args.outDir, 'summary.md'), md.join('\n') + '\n', 'utf8');
  console.log(`Done. Wrote 4 files to ${args.outDir}`);
}

function compareOverrideWithFnPtr(ovrMask, newMask, ovrStack, newStack, ovrRetKind, newRetKind, ovrCleanup, newCleanup) {
  const cmp = classifyRegAndStack(ovrMask, newMask, ovrStack, newStack);
  if (cmp.status !== 'exact_match') return cmp;
  const checkRet = ovrRetKind !== '-' && ovrRetKind !== 'unknown';
  const checkCleanup = ovrCleanup !== '-' && ovrCleanup !== 'unknown';
  if ((checkRet && ovrRetKind !== newRetKind) || (checkCleanup && ovrCleanup !== newCleanup)) {
    return { status: 'cleanup_or_ret_mismatch', missingBits: 0, extraBits: 0 };
  }
  return { status: 'exact_match', missingBits: 0, extraBits: 0 };
}

function classifyManifestRow(abi, oldMask, oldCleanup, oldRet) {
  if (!abi) return 'missing_in_new';
  const newSource = normLower(abi.source, '-');
  const newCleanup = normLower(abi.cleanup, 'unset');
  const newRet = normLower(abi.ret_bytes, 'unset');
  const newRetKind = normLower(abi.return_kind, 'unset');
  const newMask = parseMask(abi.reg_arg_mask);

  if (
    newSource === 'conflict' ||
    newCleanup === 'conflict' ||
    newRet === 'conflict' ||
    newRetKind === 'conflict'
  ) {
    return 'new_found_conflict';
  }

  const oldCxDx = oldMask & MASK_THISCALL_SUBSET;
  const newCxDx = newMask & MASK_THISCALL_SUBSET;
  const addsCxDx = newCxDx & ~oldCxDx;
  const dropsCxDx = oldCxDx & ~newCxDx;
  if (dropsCxDx !== 0) return 'new_drops_ecx_or_edx';
  if (addsCxDx !== 0) return 'new_adds_ecx_or_edx';

  const oldCleanupKnown = oldCleanup !== 'unknown' && oldCleanup !== 'na' && oldCleanup !== 'unset';
  const newCleanupKnown = newCleanup !== 'unset' && newCleanup !== 'unknown';
  const oldRetKnown = oldRet !== '';
  const newRetKnown = newRet !== 'unset' && newRet !== 'unknown' && newRet !== '-';

  if ((oldCleanupKnown && newCleanupKnown && oldCleanup !== newCleanup) ||
      (oldRetKnown && newRetKnown && oldRet !== newRet)) {
    return 'cleanup_or_ret_mismatch';
  }

  if ((oldCleanupKnown && !newCleanupKnown) || (oldRetKnown && !newRetKnown)) {
    return 'new_unset_where_auto_known';
  }

  if ((newMask & MASK_NON_THISCALL) !== 0) {
    return 'new_extra_non_thiscall_regs';
  }

  return 'agree_ecx_edx_cleanup_ret';
}

main();
