#!/usr/bin/env node
// =====================================================================================
// st-abi.mjs —— `%st`（= D-ABI 的 canonical guest-state 指针）静态读数的**机械判定**脚本
//
//   node .tmp/v13-onmac/st-abi.mjs                       # 读 apps/emulator-lift/out/aot
//   node .tmp/v13-onmac/st-abi.mjs --dir <aot目录> --json out.json
//   node .tmp/v13-onmac/st-abi.mjs --top 40              # 非边界条目最多打 40 条（缺省 200）
//
//   ⛔ 前提：产物必须是 **ON**（`LIFT_AOT_PROTO_DABI_FILE` 非空）。OFF 档没有 `@g_<EA>_s`（D 体）
//      ⇒ 这份读数在 OFF 上没有意义（脚本会直接报错退出，不产出一张“看起来有数”的表）。
//
//   ★ 为什么**不用** LLVM 工具做分类（完整论证见 st-abi-plan.md §3）：
//     分类判据是“这条访问由哪个**发射点**产生”（prelude / commit / HANDOFF / 薄壳 / rep / fault），
//     那是**生成器的结构知识**，IR 层没有这个概念（`opt` 只能看数据流）。
//     而 `%st` 的拼写面是发射器写死的 `getelementptr i8, ptr %st, i64 N`（N ∈ 0..36，一行一条指令）
//     ⇒ 文本扫描**完整且可复核**。LLVM 工具在这里只有两个正当用途，都不做分类：
//     ① IR 合法 ⇒ 构建已经用 `clang -c -O2 -flto` 证明过（8/8 份）；② 符号表 ⇒ `llvm-nm` 读 obj。
//
//   ★ 判据（任务 §4 原话）：`%st` 是 D-ABI 的 **canonical guest-state 指针**（不是 x87 栈），
//     出现在 prelude / commit / handoff / 薄壳 / rep / fault 这些**边界**是合法的；
//     **调用点不出现 `%st`**（调用点只 `extractvalue %ShimOut`）。
//     ⇒ 每条访问归到一个**边界类别**；归不进去的 = `non_boundary`，逐条点名。
//
//   ★ 三个“canonical base”的拼写（三种都要认，否则读数会漏掉一大块）：
//     ① D 体：  `%st = getelementptr i8, ptr %host, i64 0`（prelude，`finalizeProtoV1`）
//     ② U 体：  `%st = getelementptr i8, ptr %cpu,  i64 0`（旧 ABI 的寄存器面就是它）
//     ③ thunk： `%tN = getelementptr i8, ptr %host, i64 0`（`emitProtoThunk` 用**临时名**，⛔ 不是 `%st`）
//     ④ P2b wrapper： `%tN = call ptr @lift_proto_host(ptr %cpu)` 再 `%tM = gep i8, ptr %tN, i64 4*slot`
//     ⚠ 所以“`%st` 的计数”**天然不含 thunk / wrapper** —— 不认 ③④ 就会得出“边界只有 D 体”的错结论。
// =====================================================================================

import fs from 'node:fs';
import path from 'node:path';

const args = process.argv.slice(2);
function opt(name, dflt) {
  const i = args.indexOf(name);
  if (i < 0) return dflt;
  return args[i + 1] ?? dflt;
}
const here = path.dirname(new URL(import.meta.url).pathname);
const repo = path.resolve(here, '../..');
const dir = path.resolve(opt('--dir', path.join(repo, 'apps/emulator-lift/out/aot')));
const jsonOut = opt('--json', '');
const topN = Number(opt('--top', '200'));

if (!fs.existsSync(dir)) { console.error(`st-abi: 目录不存在：${dir}`); process.exit(2); }
const parts = fs.readdirSync(dir).filter((f) => /^lift_aot\.part\d+\.ll$/.test(f)).sort();
if (parts.length === 0) { console.error(`st-abi: ${dir} 里没有 lift_aot.part*.ll（AOT 生成物不在？）`); process.exit(2); }

const RE_FN = /^define\s+.*?@([A-Za-z0-9_.$-]+)\s*\(/;
const RE_LABEL = /^([A-Za-z0-9_.$-]+):\s*$/;
const RE_GEP = /^\s*(%[A-Za-z0-9_.$-]+)\s*=\s*getelementptr\s+i8,\s*ptr\s+(%[A-Za-z0-9_.$-]+),\s*i64\s+(-?\d+)\s*$/;
const RE_PROTO_HOST = /^\s*(%[A-Za-z0-9_.$-]+)\s*=\s*call\s+ptr\s+@lift_proto_host\(/;
const RE_LOAD = /^\s*(%[A-Za-z0-9_.$-]+)\s*=\s*load\s+[^,]+,\s*ptr\s+(%[A-Za-z0-9_.$-]+)/;
const RE_STORE = /^\s*store\s+[^,]+,\s*ptr\s+(%[A-Za-z0-9_.$-]+)/;
const RE_NAME = /%[A-Za-z0-9_.$-]+/g;
const D_BODY = /^g_[0-9A-F]+_s$/;
const THUNK = /^g_[0-9A-F]+$/;
const LIFT_CC = /^lift_cc_/;
const SHIM = /^shim_/;

function boundaryEvent(line) {
  if (/^\s*ret\s+%g_[0-9A-F]+_out\s/.test(line)) return 'ret';
  if (/\bcall\b.*@shim_[A-Za-z0-9_]+\(/.test(line)) return 'shim';
  if (/\bcall\b.*@lift_call_guest_sync[A-Za-z0-9_]*\(/.test(line)) return 'callback';
  if (/\bcall\b.*@lift_proto_rep_bulk\(/.test(line)) return 'rep';
  if (/\bcall\b.*@lift_proto_fault_commit\(/.test(line)) return 'fault';
  if (/\bcall\b.*@lift_proto_[A-Za-z0-9_]+\(/.test(line)) return 'proto_helper';
  if (/\bcall\b.*@g_[0-9A-F]+_s\(/.test(line)) return 'guest_call';
  if (/\bcall\b.*@lift_dyn\(/.test(line)) return 'indirect';
  return '';
}
function retCategory(blockLines, retIdx) {
  for (let k = retIdx - 1; k >= 0; k--) {
    const m = blockLines[k].match(/insertvalue\s+%g_[0-9A-F]+_out\s+.*?,\s*i32\s+(-?\d+|%[A-Za-z0-9_.$-]+),\s*0\s*$/);
    if (m) {
      if (m[1] === '1073741824') return 'handoff';
      if (m[1] === '1') return 'stop';
      return 'exit_commit';
    }
  }
  return 'exit_commit';
}
function classify(shape, block, blockLines, idx) {
  if (shape === 'd_body') {
    if (block === 'entry_pdabi') return 'prelude';
    if (/^pd_v1_(ok|commit|out)_/.test(block)) return 'exit_commit';
    if (/^pd_sh_(ok|esc)_/.test(block)) return 'shim_shell_exit';
    if (/^pd_d2d_(ok|esc)_/.test(block)) return 'd2d_exit';
    if (/^st_/.test(block)) return 'rep_region';
    if (/^bb_/.test(block)) {
      for (let k = idx + 1; k < blockLines.length; k++) {
        const ev = boundaryEvent(blockLines[k]);
        if (!ev) continue;
        if (ev === 'ret') return retCategory(blockLines, k);
        if (ev === 'shim') return 'host_boundary_shim';
        if (ev === 'callback') return 'host_boundary_callback';
        if (ev === 'rep') return 'rep_region';
        if (ev === 'fault') return 'fault_cold';
        if (ev === 'proto_helper') return 'host_boundary_helper';
        if (ev === 'guest_call') return 'guest_call_site';
        if (ev === 'indirect') return 'indirect_dispatch';
      }
      return 'non_boundary';
    }
    return 'non_boundary';
  }
  if (shape === 'thunk') return block === 'entry' ? 'thunk_in' : block === 'th_live' ? 'thunk_out' : 'non_boundary';
  if (shape === 'dabi_wrapper') return block === 'pd_go' ? 'wrapper_sync' : 'wrapper_out';
  if (shape === 'u_body') return 'u_body';
  if (shape === 'shim_shell') return 'shim_shell';
  return 'other';
}

// ---- 账本 ---------------------------------------------------------------------------
const cats = new Map();
const shapes = new Map();
const problems = [];
const problemSeen = new Set();
let baseDefs = 0;
let skippedNonCanonical = 0;
let totalGep = 0, totalLoad = 0, totalStore = 0;
let totalLines = 0, totalBytes = 0, fnCount = 0;

const bump = (m, k, kind) => {
  if (!m.has(k)) m.set(k, { fns: 0, gep: 0, load: 0, store: 0 });
  m.get(k)[kind]++;
};

// ★ 修正（2026-12-14）：`blk.start` 是**函数内**相对行号 ⇒ 原来 `file:line` 报的是相对行
//   （实测：`lift_cc_401000` 的 `@lift_enter` 调用被报成 part00.ll:50，真实在 :1877）。
//   `fnBase` = 本函数第一行正文在文件里的 0-based 行号 ⇒ `abs()` 给出文件内 1-based 行号。
function processFunction(fileName, fn, fnLines, fnBase) {
  const abs = (rel) => fnBase + rel + 1;
  fnCount++;
  let shape;
  if (D_BODY.test(fn)) shape = 'd_body';
  else if (THUNK.test(fn)) shape = 'thunk';
  else if (LIFT_CC.test(fn)) shape = fnLines.some((l) => /@lift_proto_host\(/.test(l)) ? 'dabi_wrapper' : 'u_body';
  else if (SHIM.test(fn)) shape = 'shim_shell';
  else shape = 'other';
  bump(shapes, shape, 'fns');

  // ① 本函数的所有 canonical base（跨块有效）
  const bases = new Set(['%cpu', '%host']); // 隐式 base（旧 ABI 直接 GEP %cpu/%host）
  const baseLine = new Map();               // 名字 -> 定义它的行（**不是访问**）
  let thunk_base_fixed = false;
  for (let i = 0; i < fnLines.length; i++) {
    const mh = fnLines[i].match(RE_PROTO_HOST);
    if (mh) { bases.add(mh[1]); baseLine.set(mh[1], i); continue; }
    const mg = fnLines[i].match(RE_GEP);
    if (!mg || (mg[2] !== '%host' && mg[2] !== '%cpu') || Number(mg[3]) !== 0) continue;
    // ① D 体 / U 体：`%st` 就是 canonical base（发射器写死的名字）。
    // ② thunk：`emitProtoThunk` 用的是临时名 ⇒ 取函数里第一个 `%host+0`。
    // ③ P2b wrapper 的 slot0 `gep %cpu, 0` **不是** base（它是 offset 0 的访问）。
    if (mg[1] === '%st' || (shape === 'thunk' && !thunk_base_fixed)) {
      bases.add(mg[1]); baseLine.set(mg[1], i);
      if (shape === 'thunk') thunk_base_fixed = true;
    }
  }

  // ② 切块
  const blocks = [];
  let cur = { label: '', start: 0, lines: [] };
  for (let i = 0; i < fnLines.length; i++) {
    const ml = fnLines[i].match(RE_LABEL);
    if (ml) { blocks.push(cur); cur = { label: ml[1], start: i + 1, lines: [] }; continue; }
    cur.lines.push({ text: fnLines[i], idx: i });
  }
  blocks.push(cur);

  for (const blk of blocks) {
    const lines = blk.lines.map((x) => x.text);
    const gepOf = new Map();   // 本块 gep 临时名 -> {offset, cat, at}
    const role = new Map();    // 名字 -> 本块里合法出现过的行下标
    const mark = (n, i) => { if (!role.has(n)) role.set(n, new Set()); role.get(n).add(i); };
    for (const [n, i] of baseLine) {
      if (i >= blk.start && i < blk.start + lines.length) mark(n, i - blk.start);
    }

    for (let i = 0; i < lines.length; i++) {
      const line = lines[i];
      if (line.trim() === '' || line.trimStart().startsWith(';')) continue;

      const mg = line.match(RE_GEP);
      if (mg && bases.has(mg[2])) {
        const res = mg[1], off = Number(mg[3]);
        const isBaseDef = baseLine.get(res) === blk.start + i;
        if (isBaseDef) { baseDefs++; mark(res, i); mark(mg[2], i); continue; }
        mark(mg[2], i);   // base 作为 GEP 的操作数 = 合法用法
        if ((mg[2] === '%cpu' || mg[2] === '%host') && (off < 0 || off > 36)) {
          // 旧 ABI 直接 GEP `%cpu+52`（fs_base）/ `+128..134`（x87）/ `+1656`（insns）等：**不是**
          // canonical GPR 面（0..36）⇒ 不计入本读数（单列计数，保证“没静默丢”）。
          skippedNonCanonical++;
          mark(res, i);
          continue;
        }
        const cat = classify(shape, blk.label, lines, i);
        gepOf.set(res, { offset: off, cat, at: i });
        mark(res, i);
        bump(cats, cat, 'gep'); bump(shapes, shape, 'gep'); totalGep++;
        if (off < 0 || off > 36 || off % 4 !== 0) {
          const key = `${fileName}:${abs(blk.start + i)}`;
          if (!problemSeen.has(key)) {
            problemSeen.add(key);
            problems.push({ kind: 'offset-outside-spelling-surface', file: fileName, line: abs(blk.start + i),
                            fn, block: blk.label, detail: `offset=${off}（生成器的拼写面只覆盖 0,4,…,36）`,
                            text: line.trim() });
          }
        }
        if (cat === 'non_boundary') {
          const key = `${fileName}:${abs(blk.start + i)}`;
          if (!problemSeen.has(key)) {
            problemSeen.add(key);
            problems.push({ kind: 'non-boundary', file: fileName, line: abs(blk.start + i),
                            fn, block: blk.label, detail: `offset=${off}（该块里之后没有边界调用/终结子）`,
                            text: line.trim() });
          }
        }
        continue;
      }

      const ml = line.match(RE_LOAD);
      if (ml && gepOf.has(ml[2])) {
        const g = gepOf.get(ml[2]);
        mark(ml[1], i); mark(ml[2], i);
        bump(cats, g.cat, 'load'); bump(shapes, shape, 'load'); totalLoad++;
        if (g.cat === 'non_boundary') {
          const key = `${fileName}:${abs(blk.start + i)}`;
          if (!problemSeen.has(key)) {
            problemSeen.add(key);
            problems.push({ kind: 'non-boundary-load', file: fileName, line: abs(blk.start + i),
                            fn, block: blk.label, detail: `经 ${ml[2]}（offset=${g.offset}）`,
                            text: line.trim() });
          }
        }
        continue;
      }
      const ms = line.match(RE_STORE);   // ⚠ 只有 1 个捕获组（结果值不由 store 定义）
      if (ms && gepOf.has(ms[1])) {
        const g = gepOf.get(ms[1]);
        mark(ms[1], i);
        bump(cats, g.cat, 'store'); bump(shapes, shape, 'store'); totalStore++;
        if (g.cat === 'non_boundary') {
          const key = `${fileName}:${abs(blk.start + i)}`;
          if (!problemSeen.has(key)) {
            problemSeen.add(key);
            problems.push({ kind: 'non-boundary-store', file: fileName, line: abs(blk.start + i),
                            fn, block: blk.label, detail: `经 ${ms[1]}（offset=${g.offset}）`,
                            text: line.trim() });
          }
        }
        continue;
      }
    }

    // ③ 拼写面之外的用法（base / gep 临时值出现在非角色行）——这就是“直接碰 canonical”的那类
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i];
      if (line.trim() === '' || line.trimStart().startsWith(';')) continue;
      for (const n of (line.match(RE_NAME) ?? [])) {
        const isBase = bases.has(n) && n !== '%cpu' && n !== '%host';
        const g = gepOf.get(n);
        if (!isBase && !g) continue;
        const r = role.get(n);
        if (r && r.has(i)) continue;
        const key = `${fileName}:${abs(blk.start + i)}`;
        if (problemSeen.has(key)) continue;
        problemSeen.add(key);
        problems.push({ kind: isBase ? 'direct-base-use' : 'unexpected-gep-use', file: fileName,
                        line: abs(blk.start + i), fn, block: blk.label,
                        detail: isBase ? 'canonical base 被非 GEP 方式使用（调参 / bitcast / 向量索引…）'
                                       : 'offset GEP 的结果被用于 load/store 之外',
                        text: line.trim() });
      }
    }
  }
}

for (const part of parts) {
  const file = path.join(dir, part);
  const text = fs.readFileSync(file, 'utf8');
  totalBytes += Buffer.byteLength(text);
  const lines = text.split('\n');
  totalLines += lines.length;
  let fn = null, buf = [], fnBase = 0;
  for (let li = 0; li < lines.length; li++) {
    const line = lines[li];
    if (fn === null) {
      const mf = line.match(RE_FN);
      // buf[0] 是 define 行之后那一行 ⇒ 0-based 行号 = li + 1
      if (mf) { fn = mf[1]; buf = []; fnBase = li + 1; }
      continue;
    }
    if (/^}\s*$/.test(line)) { processFunction(part, fn, buf, fnBase); fn = null; buf = []; continue; }
    buf.push(line);
  }
  if (fn !== null) processFunction(part, fn, buf, fnBase); // 理论不可达（.ll 必须闭合）
}

// ---- 报告 ---------------------------------------------------------------------------
// ⛔ 硬前提：必须是 ON 档产物（有 D 体 `@g_<EA>_s`）。OFF 档里 `%st` 只有 U 臂含义 ⇒ 读数无意义。
if (!shapes.get('d_body') && !args.includes('--allow-off')) {
  console.error('st-abi: 这份产物里**没有** `@g_<EA>_s`（D 体）⇒ 当前 out/ 是 OFF 档。');
  console.error('st-abi: `%st` ABI=0 的读数只在 ON 档（LIFT_AOT_PROTO_DABI_FILE 非空）有意义。');
  console.error('st-abi: 先跑一次 ON 迭代：bash .tmp/v13-onmac/iterate.sh --roots .../prefix-50.txt --label x50');
  console.error('st-abi: （只想验证脚本本身不崩：加 --allow-off；那种读数**不要记录**。）');
  process.exit(3);
}
const shapeOrder = ['d_body', 'thunk', 'dabi_wrapper', 'u_body', 'shim_shell', 'other'];
const catOrder = [
  'prelude', 'exit_commit', 'handoff', 'stop',
  'host_boundary_shim', 'host_boundary_callback', 'host_boundary_helper',
  'rep_region', 'fault_cold', 'indirect_dispatch', 'guest_call_site',
  'd2d_exit', 'shim_shell_exit', 'thunk_in', 'thunk_out', 'wrapper_sync', 'wrapper_out',
  'u_body', 'shim_shell', 'non_boundary', 'other',
];
const pad = (s, n) => String(s).padEnd(n);
const padl = (s, n) => String(s).padStart(n);

const out = [];
out.push(`# st-abi reading —— ${new Date().toISOString()}`);
out.push(`# dir=${dir}`);
out.push(`# parts=${parts.length} functions=${fnCount} lines=${totalLines} bytes=${totalBytes}`);
out.push('# canonical base = `%st` / `getelementptr i8, ptr {%host|%cpu}, i64 0` 的结果 / `call ptr @lift_proto_host` 的结果');
out.push('# 访问 = 由 base 派生的 `getelementptr i8, ptr <base>, i64 N`（0..36）及其经同块临时值的 load/store');
out.push(`# base 定义行（不是访问，单列）：${baseDefs}`);
out.push(`# 跳过：直接 GEP \`%cpu|%host\` 但 offset 不在 0..36（fs_base / x87 / insns 等，不是 GPR 面）：${skippedNonCanonical}`);
out.push('');
out.push('## 1. 按函数形状（⚠ ABI=0 判据只对 d_body 成立；u_body 的 %st 就是它的寄存器面）');
out.push(`${pad('shape', 14)} ${padl('functions', 10)} ${padl('gep', 10)} ${padl('load', 10)} ${padl('store', 10)}`);
for (const s of shapeOrder) {
  const v = shapes.get(s);
  if (!v) continue;
  out.push(`${pad(s, 14)} ${padl(v.fns, 10)} ${padl(v.gep, 10)} ${padl(v.load, 10)} ${padl(v.store, 10)}`);
}
out.push('');
out.push('## 2. 按边界类别');
out.push(`${pad('category', 24)} ${padl('gep', 8)} ${padl('load', 8)} ${padl('store', 8)}`);
let sumG = 0, sumL = 0, sumS = 0;
const emitRow = (c) => {
  const v = cats.get(c);
  if (!v) return;
  sumG += v.gep; sumL += v.load; sumS += v.store;
  out.push(`${pad(c, 24)} ${padl(v.gep, 8)} ${padl(v.load, 8)} ${padl(v.store, 8)}`);
};
for (const c of catOrder) emitRow(c);
for (const c of cats.keys()) if (!catOrder.includes(c)) { emitRow(c); out[out.length - 1] += '   ← 未归类（必须报）'; }
out.push('');
out.push('## 3. 非边界 / 异常条目（逐条点名 = “判据红”的唯一落点）');
const nb = problems.filter((p) => p.kind.startsWith('non-boundary'));
if (problems.length === 0) {
  out.push('（空 —— 每条访问都落在边界类别里，且没有拼写面之外的用法）');
} else {
  out.push(`non-boundary 条数=${nb.length}   其它异常条数=${problems.length - nb.length}`);
  out.push(`${pad('kind', 30)} ${pad('file:line', 32)} ${pad('fn', 16)} ${pad('block', 30)} detail`);
  for (const p of problems.slice(0, topN)) {
    out.push(`${pad(p.kind, 30)} ${pad(`${p.file}:${p.line}`, 32)} ${pad(p.fn, 16)} ${pad(p.block, 30)} ${p.detail}`);
    if (p.text) out.push(`    ${p.text}`);
  }
  if (problems.length > topN) out.push(`… 还有 ${problems.length - topN} 条（--top 调整）`);
}
out.push('');
out.push('## 4. 封闭性自检（不闭合 = 扫描漏了东西，读数不可用）');
out.push(`scanned  gep=${totalGep} load=${totalLoad} store=${totalStore}`);
out.push(`sum-cats gep=${sumG} load=${sumL} store=${sumS}`);
const closed = sumG === totalGep && sumL === totalLoad && sumS === totalStore;
out.push(`closed=${closed ? 'yes' : 'NO'}`);
if (!closed) process.exitCode = 5;

console.log(out.join('\n'));
if (jsonOut) {
  fs.writeFileSync(jsonOut, JSON.stringify({
    dir, parts, functions: fnCount, baseDefs, skippedNonCanonical,
    totals: { gep: totalGep, load: totalLoad, store: totalStore },
    shapes: Object.fromEntries(shapes), categories: Object.fromEntries(cats), problems, closed,
  }, null, 2));
  console.log(`\n(json 已写 ${jsonOut})`);
}
