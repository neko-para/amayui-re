#!/usr/bin/env node
// Scan generated functions_00.cpp..functions_15.cpp for candidate
// uninitialized register reads (registers initialized to 0 as locals rather
// than passed as function parameters, e.g. missed usercall inputs).
//
// Zero external dependencies. Read-only.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const APP_DIR = path.resolve(__dirname, '..');

const TRACKED_REGS = ['eax', 'ebx', 'ecx', 'edx', 'esi', 'edi'];
const CALLEE_SAVED_REGS = new Set(['ebx', 'esi', 'edi']);
const LEVEL_RANK = { HIGH: 0, MED: 1, LOW: 2 };

function parseArgs(argv) {
  const opts = {
    minLevel: 'HIGH',
    regs: new Set(TRACKED_REGS),
    abi: 'all',
    includeReturnEax: false,
    includePushEcx: false,
    includeCalleeSave: false,
    summary: false,
    json: false,
  };
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (a === '--min-level') {
      const v = String(argv[++i] ?? '').toUpperCase();
      if (!(v in LEVEL_RANK)) throw new Error(`invalid --min-level: ${v}`);
      opts.minLevel = v;
    } else if (a === '--reg') {
      const parts = String(argv[++i] ?? '')
        .split(',')
        .map((s) => s.trim().toLowerCase())
        .filter(Boolean);
      for (const r of parts) {
        if (!TRACKED_REGS.includes(r)) throw new Error(`invalid --reg: ${r}`);
      }
      opts.regs = new Set(parts);
    } else if (a === '--abi') {
      const v = String(argv[++i] ?? '').toLowerCase();
      if (!['auto', 'manual', 'all'].includes(v)) {
        throw new Error(`invalid --abi: ${v}`);
      }
      opts.abi = v;
    } else if (a === '--include-return-eax') {
      opts.includeReturnEax = true;
    } else if (a === '--include-push-ecx') {
      opts.includePushEcx = true;
    } else if (a === '--include-callee-save') {
      opts.includeCalleeSave = true;
    } else if (a === '--summary') {
      opts.summary = true;
    } else if (a === '--json') {
      opts.json = true;
    } else if (a === '--help' || a === '-h') {
      console.log(
        'Usage: node apps/age-engine/scripts/check_uninitialized_reg_reads.mjs ' +
          '[--min-level HIGH|MED|LOW] [--reg eax,ebx,...] [--abi auto|manual|all] ' +
          '[--include-return-eax] [--include-push-ecx] [--include-callee-save] ' +
          '[--summary] [--json]'
      );
      process.exit(0);
    } else {
      throw new Error(`unknown argument: ${a}`);
    }
  }
  return opts;
}

function stripCommentsAndStrings(line) {
  let out = '';
  let inStr = false;
  for (let i = 0; i < line.length; i += 1) {
    const ch = line[i];
    const next = line[i + 1];
    if (inStr) {
      if (ch === '\\') {
        i += 1;
      } else if (ch === '"') {
        inStr = false;
      }
      out += ' ';
      continue;
    }
    if (ch === '/' && next === '/') break;
    if (ch === '"') {
      inStr = true;
      out += ' ';
      continue;
    }
    out += ch;
  }
  return out;
}

function listFunctionFiles(genDir) {
  return fs
    .readdirSync(genDir)
    .filter((name) => /^functions_\d+\.cpp$/.test(name))
    .sort()
    .map((name) => path.join(genDir, name));
}

function findRegReads(expr, candidateRegs) {
  const reads = [];
  const re = /\b(eax|ebx|ecx|edx|esi|edi)\b/g;
  let m;
  while ((m = re.exec(expr)) !== null) {
    const idx = m.index;
    // Skip struct member names such as t1.ebx / t1->edx.
    if (idx > 0 && expr[idx - 1] === '.') continue;
    if (idx > 1 && expr[idx - 2] === '-' && expr[idx - 1] === '>') continue;
    const r = m[1];
    if (candidateRegs.has(r)) reads.push(r);
  }
  return reads;
}

// MSVC frequently emits `push ecx` instead of `sub esp, 4` to reserve a
// 4-byte stack slot (often materialized in generated C++ as `pN = ecx;` or
// `pr_XXXXXXXX_N = ecx;` with no other read of ecx).
function isPushEcxPlaceholder(rawCode, reg) {
  if (reg !== 'ecx') return false;
  const trimmed = rawCode.trim();
  return /^(?:std::uint32_t\s+)?(?:p\d+|pr_[0-9A-Fa-f]+_\d+)\s*=\s*ecx\s*;$/.test(
    trimmed
  );
}

// Pure callee-saved save/restore: `std::uint32_t pN = reg;` or `pN = reg;`
// where `reg` is a callee-saved register (ebx/esi/edi) and `pN` is never used
// anywhere else in the function except saving or restoring `reg = pN;`.
const RE_CALLEE_SAVE_STMT =
  /^(?:std::uint32_t\s+)?(p\d+|pr_[0-9A-Fa-f]+_\d+)\s*=\s*(ebx|esi|edi)\s*;$/;

function findPureCalleeSaveStmts(blocks) {
  const saves = [];
  for (const b of blocks) {
    for (const stmt of b.stmts) {
      const m = RE_CALLEE_SAVE_STMT.exec(stmt.code.trim());
      if (m) {
        saves.push({ line: stmt.line, varName: m[1], reg: m[2] });
      }
    }
  }
  if (saves.length === 0) return new Set();

  const pureSaveLines = new Set();
  for (const save of saves) {
    const varRe = new RegExp(`\\b${save.varName}\\b`);
    const saveRe = new RegExp(
      `^(?:std::uint32_t\\s+)?${save.varName}\\s*=\\s*${save.reg}\\s*;$`
    );
    const restoreRe = new RegExp(`^${save.reg}\\s*=\\s*${save.varName}\\s*;$`);
    let hasOtherUse = false;
    for (const b of blocks) {
      for (const stmt of b.stmts) {
        const trimmed = stmt.code.trim();
        if (!varRe.test(trimmed)) continue;
        if (saveRe.test(trimmed) || restoreRe.test(trimmed)) continue;
        hasOtherUse = true;
        break;
      }
      if (hasOtherUse) break;
    }
    if (!hasOtherUse) {
      pureSaveLines.add(`${save.line}:${save.reg}`);
    }
  }
  return pureSaveLines;
}

function analyzeFunction(fn, opts) {
  if (opts.abi !== 'all' && fn.abi !== opts.abi) return [];
  const initRegs = new Set();
  for (const r of fn.initRegs) {
    if (opts.regs.has(r) && !fn.paramRegs.has(r)) initRegs.add(r);
  }
  if (initRegs.size === 0 || fn.blocks.length === 0) return [];

  const pureCalleeSaves = findPureCalleeSaveStmts(fn.blocks);

  // Build CFG edges and per-block summaries.
  const blockIndex = new Map();
  for (let i = 0; i < fn.blocks.length; i += 1) {
    blockIndex.set(fn.blocks[i].label, i);
  }

  const preds = fn.blocks.map(() => []);
  const succs = fn.blocks.map(() => []);
  for (let i = 0; i < fn.blocks.length; i += 1) {
    const b = fn.blocks[i];
    for (const target of b.gotos) {
      const ti = blockIndex.get(target);
      if (ti !== undefined && !succs[i].includes(ti)) {
        succs[i].push(ti);
        preds[ti].push(i);
      }
    }
  }

  // Forward fixed-point may-uninit analysis.
  // gen/kill: for each block, compute which regs are definitely written (kill).
  const kill = fn.blocks.map((b) => {
    const k = new Set();
    for (const stmt of b.stmts) {
      if (stmt.lhsWrite && initRegs.has(stmt.lhsWrite)) {
        k.add(stmt.lhsWrite);
      }
    }
    return k;
  });

  const inSet = fn.blocks.map((_, i) =>
    i === 0 ? new Set(initRegs) : new Set()
  );
  const outSet = fn.blocks.map(() => new Set());

  let changed = true;
  let iter = 0;
  while (changed && iter < 64) {
    changed = false;
    iter += 1;
    for (let i = 0; i < fn.blocks.length; i += 1) {
      const nextIn = new Set(i === 0 ? initRegs : []);
      for (const p of preds[i]) {
        for (const r of outSet[p]) nextIn.add(r);
      }
      if (nextIn.size !== inSet[i].size) {
        inSet[i] = nextIn;
        changed = true;
      }
      const nextOut = new Set();
      for (const r of inSet[i]) {
        if (!kill[i].has(r)) nextOut.add(r);
      }
      if (nextOut.size !== outSet[i].size) {
        outSet[i] = nextOut;
        changed = true;
      }
    }
  }

  const hits = [];
  const reported = new Set();

  for (let i = 0; i < fn.blocks.length; i += 1) {
    const b = fn.blocks[i];
    const uninit = new Set(inSet[i]);
    for (const stmt of b.stmts) {
      // Strictly scan RHS reads before marking LHS writes.
      for (const r of stmt.reads) {
        if (!uninit.has(r)) continue;
        const isRetEax = r === 'eax' && stmt.isReturnEax;
        const isPushEcx = isPushEcxPlaceholder(stmt.code, r);
        const isCalleeSave =
          CALLEE_SAVED_REGS.has(r) && pureCalleeSaves.has(`${stmt.line}:${r}`);
        if (isRetEax && !opts.includeReturnEax) continue;
        if (isPushEcx && !opts.includePushEcx) continue;
        if (isCalleeSave && !opts.includeCalleeSave) continue;

        let level = i === 0 ? 'HIGH' : 'MED';
        if (isRetEax || isPushEcx || isCalleeSave) level = 'LOW';

        const key = `${r}:${level}`;
        if (reported.has(key)) continue;
        reported.add(key);

        hits.push({
          level,
          file: fn.file,
          line: stmt.line,
          fnEa: fn.ea,
          fnName: fn.name,
          abi: fn.abi,
          reg: r,
          block: b.label,
          kind: isRetEax
            ? 'return_eax'
            : isPushEcx
              ? 'push_ecx_placeholder'
              : isCalleeSave
                ? 'callee_save'
                : 'read_before_write',
          code: stmt.code.trim(),
        });
      }
      if (stmt.lhsWrite && uninit.has(stmt.lhsWrite)) {
        uninit.delete(stmt.lhsWrite);
      }
    }
  }

  return hits;
}

function parseStatements(lines, start, end) {
  const blocks = [];
  let cur = null;

  const reLabel = /^L_([0-9A-Fa-f]{8}):\s*\{/;
  const reGoto = /\bgoto\s+(L_[0-9A-Fa-f]{8})\s*;/g;
  const reAssign = /^\s*(?:std::uint32_t\s+[A-Za-z_]\w*\s*=|(eax|ebx|ecx|edx|esi|edi)\s*=)(.*)$/;
  const reReturnEax = /^\s*return\s+eax\s*;/;
  const reLocalInit = /^\s*std::uint32_t\s+(eax|ebx|ecx|edx|esi|edi)\s*=\s*0\s*;/;
  const reSig = /^\s*std::uint32_t\s+guest_fn_[0-9A-Fa-f]{8}\s*\(([^)]*)\)/;
  const reRegParam = /\b(eax|ebx|ecx|edx|esi|edi)\b/g;

  const initRegs = [];
  const paramRegs = new Set();
  const allRegs = new Set(TRACKED_REGS);
  let seenFirstLabel = false;

  for (let i = start; i < end; i += 1) {
    const raw = lines[i];
    const code = stripCommentsAndStrings(raw);
    const trimmed = code.trim();
    if (!trimmed) continue;

    if (!seenFirstLabel && !cur) {
      const sm = reSig.exec(code);
      if (sm) {
        let pm;
        reRegParam.lastIndex = 0;
        while ((pm = reRegParam.exec(sm[1])) !== null) {
          paramRegs.add(pm[1]);
        }
        continue;
      }
      const lmInit = reLocalInit.exec(code);
      if (lmInit) {
        initRegs.push(lmInit[1]);
        continue;
      }
    }

    const lm = reLabel.exec(trimmed);
    if (lm) {
      seenFirstLabel = true;
      cur = { label: `L_${lm[1]}`, stmts: [], gotos: [] };
      blocks.push(cur);
      continue;
    }
    if (!cur) continue;

    if (trimmed === '}') {
      cur = null;
      continue;
    }

    let gm;
    reGoto.lastIndex = 0;
    while ((gm = reGoto.exec(code)) !== null) {
      cur.gotos.push(gm[1]);
    }

    const isReturnEax = reReturnEax.test(code);
    const am = reAssign.exec(code);
    if (am) {
      const lhsWrite = am[1] ?? null;
      const rhs = am[2] ?? '';
      // Exclude idioms whose result does not depend on the incoming register
      // value (treated as pure writes): xor r,r / sub r,r / or r,-1 / and r,0 /
      // sbb r,r (r = (r - r - ...)).
      const trimmedRhs = rhs.trim();
      const isSelfDefIdiom =
        lhsWrite !== null &&
        (trimmedRhs === `(${lhsWrite} ^ ${lhsWrite});` ||
          trimmedRhs === `(${lhsWrite} - ${lhsWrite});` ||
          trimmedRhs === `(${lhsWrite} | 0xffffffffu);` ||
          trimmedRhs === `(${lhsWrite} & 0x00000000u);` ||
          trimmedRhs.startsWith(`(${lhsWrite} - ${lhsWrite} - `));
      // Ignore partial-register writes (al/cl/dl/bl, ax/cx/dx/bx incl. fnstsw ax, ah/ch/dh/bh):
      //   r = (r & 0xffffff00u) | ...
      //   r = (r & 0xffff0000u) | ...
      //   r = (r & 0xffff00ffu) | ...
      const isPartialWrite =
        lhsWrite !== null &&
        new RegExp(
          `^\\(${lhsWrite}\\s*&\\s*0x(?:ffffff00|ffff0000|ffff00ff)u\\)\\s*\\|`
        ).test(trimmedRhs);
      cur.stmts.push({
        line: i + 1,
        code,
        lhsWrite,
        reads: isSelfDefIdiom || isPartialWrite ? [] : findRegReads(rhs, allRegs),
        isReturnEax: false,
      });
    } else {
      cur.stmts.push({
        line: i + 1,
        code,
        lhsWrite: null,
        reads: findRegReads(code, allRegs),
        isReturnEax,
      });
    }
  }

  return { initRegs, paramRegs, blocks };
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const genDir = path.join(APP_DIR, 'generated');
  const files = listFunctionFiles(genDir);

  const reHeader = /^\/\/\s+(0x[0-9A-Fa-f]{8})\s+(.+?)\s+kind=(\S+)/;
  const reStatus = /^\/\/\s+status=(\S+)\s+abi=(\S+)/;

  const allHits = [];
  const counts = { HIGH: 0, MED: 0, LOW: 0 };
  const byReg = {};
  for (const r of TRACKED_REGS) byReg[r] = 0;

  let fnCount = 0;
  for (const filePath of files) {
    const fileName = path.basename(filePath);
    const lines = fs.readFileSync(filePath, 'utf8').split(/\r?\n/);

    let i = 0;
    while (i < lines.length) {
      const hm = reHeader.exec(lines[i]);
      if (!hm) {
        i += 1;
        continue;
      }
      const ea = hm[1];
      const name = hm[2];
      let abi = 'unknown';
      if (i + 1 < lines.length) {
        const sm = reStatus.exec(lines[i + 1]);
        if (sm) abi = sm[2];
      }
      let end = i + 1;
      while (end < lines.length && !reHeader.test(lines[end])) end += 1;

      const parsed = parseStatements(lines, i + 1, end);
      fnCount += 1;
      const hits = analyzeFunction(
        {
          file: fileName,
          ea,
          name,
          abi,
          initRegs: parsed.initRegs,
          paramRegs: parsed.paramRegs,
          blocks: parsed.blocks,
        },
        opts
      );
      for (const h of hits) {
        counts[h.level] += 1;
        byReg[h.reg] = (byReg[h.reg] ?? 0) + 1;
        allHits.push(h);
      }
      i = end;
    }
  }

  const maxRank = LEVEL_RANK[opts.minLevel];
  const filtered = allHits
    .filter((h) => LEVEL_RANK[h.level] <= maxRank)
    .sort((a, b) => {
      const r = LEVEL_RANK[a.level] - LEVEL_RANK[b.level];
      if (r !== 0) return r;
      if (a.fnEa !== b.fnEa) return a.fnEa.localeCompare(b.fnEa);
      return a.reg.localeCompare(b.reg);
    });

  if (opts.json) {
    console.log(
      JSON.stringify(
        {
          functionsScanned: fnCount,
          total: allHits.length,
          counts,
          byReg,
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
      `uninit_reg_reads_total=${allHits.length} HIGH=${counts.HIGH} MED=${counts.MED} LOW=${counts.LOW} fns=${fnCount}`
    );
    console.log(
      `by_reg ` + TRACKED_REGS.map((r) => `${r}=${byReg[r] ?? 0}`).join(' ')
    );
    if (!opts.summary) {
      for (const h of filtered) {
        console.log(
          `${h.level}\t${h.file}:${h.line}\t${h.fnEa}\t${h.fnName}\tabi=${h.abi}\treg=${h.reg}\t${h.kind}\t${h.code}`
        );
      }
    }
  }
}

main();
