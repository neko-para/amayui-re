#!/usr/bin/env node
/**
 * tools/adv-overlay-index.mjs — **ADV 日文 / 页 / 站点**反查索引的生成与校验（A 片 · 构建期工具）
 *
 * 经派发器：`pnpm tools adv-overlay-index <describe|gen|check> [args…]`
 * 也可独立跑：`node tools/adv-overlay-index.mjs gen --write`
 *
 * ## 它解决的那件事
 * 运行时只有 `(script, pos)`（`Tick.now`，见 `apps/emulator-lift/src/runtime/instr_hook.h:21`），
 * 而"这一屏的日文原文"在 patch 里是**基线行序**（`ops[].i`）。`i` 是 diff 的行内容锚、**不是语义对应**
 * （译文合并 / 拆行会错位，实证见 `.tmp/plugin-adv-overlay/research.md` §C.4.2）⇒ 本工具按**页**对齐：
 *
 * ```
 * 基线 BIN 的反汇编（dist/views/data/<脚本>.txt）
 *   + data/translations/patch.json
 *   ── replay()（tools/lib/patch.mjs，⛔ 本工具不复制 patch 语义）
 * 产物行序 → 页（`wait-for-input` 0x72 与文本层请求 0x71 切）→ 每页的 site pos → siteToGroup
 * ```
 *
 * ## 真源 / 分工（⛔ 不要在别处再写一套）
 * · 行序空间 / patch 顺序语义：`tools/lib/patch.mjs` 的 `rowsOf()` / `replay()`
 * · 指令边界 / argc：`packages/age-format` 的指令表（`instructionByteLength()`）
 * · pos 原点 `0x3C`：`engine_marker.h` 的 `kScriptHeaderLen`
 * · 纯函数（切页 / 累加 pos / 分组）：`tools/lib/adv-overlay.mjs`
 * 本文件只做：**读输入 → 调模型 → 写/比较生成物 → 打印**。
 *
 * ## 生成物（`dist/` 已被 `.gitignore` 覆盖 ⇒ 不入库）
 * · `dist/adv-overlay/<脚本>.json`：`{ script, pages:[{id,japanese,furigana,tokens,sites}], siteToGroup }`
 * · `dist/adv-overlay/manifest.json`：`{schemaVersion, generatedFrom, scripts, mismatches, totals}`
 * 字段语义 / 不变量 / 失败模式只有一份真源：`pnpm tools adv-overlay-index describe`（说明书 `tools/adv-overlay-index.md`）。
 *
 * ★ **输入前提**：`dist/views/data/` 必须在场。缺了就先生成（一次，约几秒）：
 *   `pnpm tools patch view --kind data` —— 本工具**不**自己去反汇编 941 支 BIN（那是 `patch view` 的活）。
 * ★ **页数不等 ⇒ 诚实失败**：该脚本进 `mismatches`，不产索引、不猜对齐。
 * ★ **label 校验**：`labelCheck()` 逐个比"label 地址 == 累加 pos"；任一不符 ⇒ 直接失败（pos 公式不成立，
 *   写出来的索引会把日文配到错位置）。
 */
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

import {
  DEFAULT_PATCH,
  DEFAULT_VIEW_DIR as PATCH_VIEW_DIR,
  REPO_ROOT,
  loadPatch,
  replay,
} from './lib/patch.mjs';
import { advLayoutFromViews, groupOfScript, labelCheck } from './lib/adv-overlay.mjs';

/** 生成物落点（`dist/` 已被 `.gitignore` 覆盖） */
export const OUT_DIR = path.join(REPO_ROOT, 'dist', 'adv-overlay');
export const MANIFEST = path.join(OUT_DIR, 'manifest.json');
/** 基线反汇编视图（生成物；由 `pnpm tools patch view --kind data` 写）。`DEFAULT_VIEW_DIR` 是 `dist/views`，本工具读它的 `data/`。 */
export const DEFAULT_VIEW_DIR = path.join(PATCH_VIEW_DIR, 'data');
/** 基线索引（生成物；`patch view` 顺手写，用来判"视图是不是这份基线"） */
export const DEFAULT_BASE_INDEX = path.join(REPO_ROOT, 'dist', 'index', 'base.json');

/** 清单 schema 版本；不匹配即拒读。v2 = 每页增 `tokens`；v3 = `tokens` 加 `{kind:"line"}` + 每页 / 每 script 的 `font`。 */
export const SCHEMA_VERSION = 3;

const MANIFEST_DOC =
  'ADV 日文/页/站点反查索引的**生成物清单**（不入库；`tools/adv-overlay-index.mjs gen --write` 重写）。' +
  'schemaVersion 3 起每页带 `tokens`（按基线页内行序，含 `{kind:"line"}`）与 `font`（字号 / 振り仮名字号 / 主色 / 副色）；' +
  '字段 / 不变量 / 失败模式见 `pnpm tools adv-overlay-index describe`。**不要手改**。';

/** 工具层自我声明：我动哪片数据、有哪些操作（`tools/cli.mjs` 的域地图从它派生） */
export const DOMAIN = {
  id: 'adv-overlay-index',
  title: 'ADV 日文 / 页 / 站点反查索引（基线反汇编 + patch ⇒ `dist/adv-overlay/**`）',
  data: [
    '`dist/adv-overlay/<脚本>.json` + `manifest.json`（**生成物**，不入库；唯一写入口 = `gen --write`）',
    '输入（只读）：`data/translations/patch.json`（唯一入库的变更叠加层）',
    '输入（只读）：`dist/views/data/<脚本>.txt`（基线反汇编视图，生成物；缺了就 `pnpm tools patch view --kind data`）',
    '输入（只读，可选）：`dist/index/base.json`（baselineKey / 逐支 baseSha ⇒ 判视图与 patch 是否同一份基线）',
  ],
  access: 'rw（生成物；缺省 dry-run，`--write` 才落盘）',
  tool: 'tools/adv-overlay-index.mjs',
};

export const OPERATIONS = [
  {
    name: 'describe',
    argv: ['--describe'],
    mutates: false,
    summary: '自描述：字段 / 不变量（含谁在守）/ 操作 / 真源 / 失败模式（schema 的唯一真源）',
  },
  {
    name: 'gen',
    argv: ['--gen'],
    mutates: true,
    summary:
      '按基线视图 + patch 逐脚本重放并分组 ⇒ 写 `dist/adv-overlay/<脚本>.json` + `manifest.json`（缺省 dry-run；' +
      '页数不等进 `mismatches`、label 不符直接失败）`[--write] [--name <脚本>]… [--patch <文件>] [--view <目录>] [--out <目录>]`',
  },
  {
    name: 'check',
    argv: ['--check'],
    mutates: false,
    summary:
      '重算并**逐结构**（+ 字节数）比较磁盘上的逐脚本 JSON 与 manifest；报缺失 / 多余 / 内容不同 / ' +
      'patchSha / baseKey 变了（红 = 忘了 `gen --write`，或基线视图换了）`[--patch <文件>] [--view <目录>] [--out <目录>]`',
  },
];

const HELP = `tools/adv-overlay-index.mjs —— ADV 日文 / 页 / 站点反查索引

  node tools/adv-overlay-index.mjs describe                自描述：字段 / 不变量 / 失败模式（schema 真源）
  node tools/adv-overlay-index.mjs gen [--write]           全量重算（缺省 dry-run）⇒ dist/adv-overlay/**
  node tools/adv-overlay-index.mjs check                   重算并逐结构比较磁盘生成物（不写盘）

公共选项（诊断用；缺省就是仓里的真源）
  --patch <文件>   换一份 patch（只读；例如 .tmp 里的临时副本）
  --view  <目录>   换一份基线反汇编视图目录（缺省 dist/views/data）
  --out   <目录>   换一个生成物落点（缺省 dist/adv-overlay）
  --name  <脚本>   gen 只处理这一支（可重复；partial 不重写 manifest）

真源
  行序 / patch 语义  tools/lib/patch.mjs（rowsOf / replay）
  指令边界 / argc    packages/age-format 的指令表（instructionByteLength）
  pos 原点 0x3C      apps/emulator-lift/src/runtime/engine_marker.h（kScriptHeaderLen）
  切页（0x72 / 0x71） wait-for-input + 文本层请求（research.md §C.4.3 的 453/453 页数校验；0x71 见 describe）

★ 先决条件：dist/views/data/ 在场；缺了就 pnpm tools patch view --kind data（一次几秒）。
★ check 红 = 忘了 gen --write / 基线视图换了 / patch 改了但索引没重算。
`;

/** 相对仓库根的 POSIX 路径（写进 manifest，跨平台稳定；不写绝对路径） */
const rel = (p) => path.relative(REPO_ROOT, p).split(path.sep).join('/');

const sha256 = (buf) => createHash('sha256').update(buf).digest('hex');

function loadJsonMaybe(p) {
  try {
    return JSON.parse(fs.readFileSync(p, 'utf8'));
  } catch {
    return null;
  }
}

/** 基线索引（可选）：只用来判"视图与 patch 是否同一份基线"。 */
function loadBaseIndex() {
  const idx = loadJsonMaybe(DEFAULT_BASE_INDEX);
  if (!idx || !idx.entries) return null;
  return idx;
}

/** 当前 patch 的 sha256（生成物要能被"patch 改过"显式判红）。 */
function patchSha(patchPath) {
  return sha256(fs.readFileSync(patchPath));
}

/**
 * 读一支脚本的基线反汇编视图。缺视图 = 真错误（不静默跳过；跳过会让索引少一支而没人发现）。
 * @param {string} name
 * @param {string} viewDir
 */
function baseTextOf(name, viewDir) {
  const p = path.join(viewDir, `${name}.txt`);
  if (!fs.existsSync(p)) {
    throw new Error(
      `缺基线视图：${p}\n` +
        `  ⇒ 先跑 \`pnpm tools patch view --kind data\`（941 支约几秒；视图是生成物、不入库）`,
    );
  }
  return fs.readFileSync(p, 'utf8');
}

/**
 * 建一支脚本的索引。
 * @param {string} name
 * @param {object} doc patch 文档
 * @param {string} viewDir
 */
export function buildScript(name, doc, viewDir = DEFAULT_VIEW_DIR) {
  const entry = doc.scripts?.[name];
  if (!entry) throw new Error(`patch 里没有 \`${name}\`（--name 拼错了？）`);
  const baseText = baseTextOf(name, viewDir);
  // ★ 唯一允许的 patch 顺序语义来自 lib/patch.mjs；这里不复制 replace/insert/delete。
  const { text: resultText } = replay(baseText, entry.ops, { header: entry.header });
  const group = groupOfScript({ baseText, resultText, script: name });
  return { name, baseText, resultText, group };
}

/** 生成物文档（逐脚本 JSON 的**精确**形状；B 片的宿主按它读）。 */
export function indexDocOf(name, group) {
  return { script: name, font: group.font, pages: group.pages, siteToGroup: group.siteToGroup };
}

function textOfDoc(doc) {
  return `${JSON.stringify(doc)}\n`;
}

/** 中位数（偶数取中间两个的平均；返回整数） */
function median(xs) {
  if (!xs.length) return 0;
  const s = [...xs].sort((a, b) => a - b);
  const m = s.length >> 1;
  return s.length % 2 ? s[m] : Math.round((s[m - 1] + s[m]) / 2);
}

/**
 * 计算全量（或指定子集）的索引，**不写盘**。
 * @param {{patchPath:string, viewDir:string, names?:string[]}} opts
 */
export function computeAll({ patchPath = DEFAULT_PATCH, viewDir = DEFAULT_VIEW_DIR, names = null } = {}) {
  const doc = loadPatch(patchPath);
  const allNames = Object.keys(doc.scripts ?? {}).sort();
  const picked = names && names.length ? names : allNames;
  for (const n of picked) if (!doc.scripts[n]) throw new Error(`patch 里没有 \`${n}\`（--name 拼错了？）`);

  // ★ 只有用缺省视图时，`dist/index/base.json` 的逐支 baseSha 才担保"这份视图是这份基线"。
  //   `--view` 指向别处时它是**另一个目录**的账，不能拿来判。
  const baseIndex = viewDir === DEFAULT_VIEW_DIR ? loadBaseIndex() : null;
  const stale = [];
  if (baseIndex) {
    for (const n of picked) {
      const want = doc.scripts[n].baseSha;
      const got = baseIndex.entries?.[n]?.baseSha;
      if (got && want && got !== want) stale.push(`${n}（patch ${want.slice(0, 12)}… / 索引 ${got.slice(0, 12)}…）`);
    }
  }
  if (stale.length) {
    throw new Error(
      `基线视图与 patch 不是同一份基线（${stale.length} 支）：\n  - ${stale.slice(0, 5).join('\n  - ')}\n` +
        `  ⇒ 重跑 \`pnpm tools patch view --kind data\`（或确认 patch 的 baseSha 是当前安装树）`,
    );
  }

  const files = [];
  const mismatches = [];
  const perScript = [];
  let labelChecked = 0;
  let labelBad = 0;
  let labelEndChecked = 0;
  let labelEndBad = 0;
  const labelBadSamples = [];

  for (const name of picked) {
    const { baseText, group } = buildScript(name, doc, viewDir);
    const lc = labelCheck(baseText);
    labelChecked += lc.checked;
    labelBad += lc.bad;
    labelEndChecked += lc.endChecked;
    labelEndBad += lc.endBad;
    if (lc.bad && labelBadSamples.length < 5) labelBadSamples.push({ script: name, ...lc.examples[0] });
    if (group.mismatch) {
      mismatches.push({
        script: name,
        basePages: group.basePages,
        resultPages: group.resultPages,
        reason: 'page-count',
      });
      perScript.push({ name, pages: group.basePages, groups: 0, sites: 0, lines: 0, bytes: 0, skippedPages: 0, mismatch: true });
      continue;
    }
    const outDoc = indexDocOf(name, group);
    const text = textOfDoc(outDoc);
    const bytes = Buffer.byteLength(text);
    const sites = Object.keys(outDoc.siteToGroup).length;
    const lines = outDoc.pages.reduce(
      (n, p) => n + p.tokens.reduce((m, t) => m + (t.kind === 'line' ? 1 : 0), 0),
      0,
    );
    perScript.push({
      name,
      pages: group.basePages,
      groups: outDoc.pages.length,
      sites,
      lines,
      bytes,
      skippedPages: group.skippedPages,
    });
    files.push({ name, text, doc: outDoc, bytes });
  }

  if (labelBad > 0) {
    throw new Error(
      `label 校验失败：${labelBad}/${labelChecked} 个 label 地址 ≠ 累加 pos —— pos 公式不成立，拒绝写索引\n` +
        `  例：${JSON.stringify(labelBadSamples)}`,
    );
  }

  const bytesList = perScript.filter((s) => !s.mismatch).map((s) => s.bytes);
  const groups = perScript.reduce((a, s) => a + s.groups, 0);
  const sites = perScript.reduce((a, s) => a + s.sites, 0);
  const lines = perScript.reduce((a, s) => a + (s.lines ?? 0), 0);
  const totalBytes = bytesList.reduce((a, b) => a + b, 0);
  const totals = {
    scripts: perScript.length,
    pages: perScript.reduce((a, s) => a + s.pages, 0),
    groups,
    sites,
    lines,
    bytes: totalBytes,
    medianBytes: median(bytesList),
    maxBytes: bytesList.length ? Math.max(...bytesList) : 0,
    labelChecked,
    labelBad,
    labelEndChecked,
    labelEndBad,
    skippedPages: perScript.reduce((a, s) => a + (s.skippedPages ?? 0), 0),
  };

  // ★ ADV 文本层几何（构建期从视图解析一次；与逐脚本页分组无关）。
  //   缺 `SYSTEM4.BIN.txt` / `CALLBACK_LOAD.BIN.txt` ⇒ null（不写字段，⛔ 不猜）。
  const advLayout = advLayoutFromViews(viewDir, (file) => fs.readFileSync(file, 'utf8'));

  const manifest = {
    schemaVersion: SCHEMA_VERSION,
    _doc: MANIFEST_DOC,
    generatedFrom: {
      patchSha: patchSha(patchPath),
      patch: rel(patchPath),
      viewDir: rel(viewDir),
      baseKey: baseIndex?.baselineKey ?? null,
      codecSha: baseIndex?.codecSha ?? null,
    },
    // ★ `advLayout`（可选，schema 仍是 2）：ADV 文本层的**几何 + 默认层规则**，由
    //   `SYSTEM4.BIN` / `CALLBACK_LOAD.BIN` 的 `i070` / `i079` / `i303` / `i080` 解析而来。
    //   插件用 `ctx.patch.layout()` 读；缺它（视图不全）⇒ 插件退回 `adv.rect` 显式覆盖。
    ...(advLayout ? { advLayout } : {}),
    scripts: perScript.map(({ name, pages, groups: g, sites: n, lines: ln, bytes }) => ({
      name,
      pages,
      groups: g,
      sites: n,
      lines: ln,
      bytes,
    })),
    mismatches,
    totals,
  };
  return { doc, files, mismatches, perScript, totals, manifest };
}

/** 写文件并回读逐字节比对（写坏就抛；不静默留下半份生成物）。 */
function writeChecked(file, text) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text, 'utf8');
  const back = fs.readFileSync(file, 'utf8');
  if (back !== text) throw new Error(`写后回读不一致：${file}`);
}

function formatStats(r, outDir) {
  const { totals } = r;
  const L = [];
  L.push(`生成脚本     ${totals.scripts} 支（patch 里有变更的）`);
  L.push(`页数校验     ${totals.scripts - r.mismatches.length}/${totals.scripts} 页数相等 · mismatch ${r.mismatches.length}`);
  L.push(
    `label 校验   ${totals.labelChecked - totals.labelBad}/${totals.labelChecked} label 地址 == 累加 pos` +
      `（文件末尾 label：${totals.labelEndChecked - totals.labelEndBad}/${totals.labelEndChecked}）`,
  );
  L.push(`group / site ${totals.groups} / ${totals.sites}（物理页 ${totals.pages}；空页跳过 ${totals.skippedPages}）`);
  L.push(`行结束      ${totals.lines} 个 \`{kind:"line"}\` token（= 基线页内 \`end-text-line\` 数，含页尾等待后的那一条）`);
  L.push(
    `逐脚本字节   ${totals.bytes} B（中位 ${totals.medianBytes} · 最大 ${totals.maxBytes}）`,
  );
  if (r.mismatches.length) {
    L.push(`mismatch     ${r.mismatches.map((m) => `${m.script}(${m.basePages}→${m.resultPages})`).slice(0, 10).join(' · ')}`);
    if (r.mismatches.length > 10) L.push(`             … 还有 ${r.mismatches.length - 10} 支，见 manifest.mismatches`);
  }
  L.push(`落点         ${outDir}（生成物；.gitignore 已覆盖）`);
  return L;
}

function actionGen(args) {
  const outDir = args.outDir;
  const partial = args.names.length > 0;
  if (args.write && partial) {
    // ★ partial 不接受 --write：manifest 的 totals / patchSha 是全量的账，部分重写会变成一份
    //   "看起来新、其实旧"的账 —— 那正是生成的清单最坏的形状。
    fs.writeSync(process.stderr.fd, '✖ --name 只能 dry-run（partial）；要落盘请跑全量 gen --write\n');
    return 2;
  }
  const t0 = Date.now();
  const r = computeAll({ patchPath: args.patchPath, viewDir: args.viewDir, names: args.names });
  const L = formatStats(r, outDir);
  L.push(`用时         ${((Date.now() - t0) / 1000).toFixed(1)}s`);
  if (!args.write) {
    L.push('');
    L.push('（dry-run）加 --write 落盘。');
    fs.writeSync(process.stdout.fd, `${L.join('\n')}\n`);
    return 0;
  }
  const expected = new Set(r.files.map((f) => `${f.name}.json`));
  for (const f of r.files) writeChecked(path.join(outDir, `${f.name}.json`), f.text);
  // 清掉不再产出的旧文件（只清 *.json，且保留 manifest.json）——否则 check 会看到"多余文件"。
  // ★ 只在**缺省落点**或"上一份 manifest 自己记账的文件"上清：`--out` 是诊断口，不能把调用方
  //   目录里无关的 JSON 删掉。
  const prevManifest = loadJsonMaybe(path.join(outDir, 'manifest.json'));
  const previouslyOwned = new Set([
    ...(prevManifest?.scripts ?? []).map((s) => `${s.name}.json`),
    ...(prevManifest?.mismatches ?? []).map((m) => `${m.script}.json`),
  ]);
  fs.mkdirSync(outDir, { recursive: true });
  for (const ent of fs.readdirSync(outDir, { withFileTypes: true })) {
    if (!ent.isFile() || !ent.name.endsWith('.json') || ent.name === 'manifest.json') continue;
    if (expected.has(ent.name)) continue;
    if (outDir === OUT_DIR || previouslyOwned.has(ent.name)) fs.rmSync(path.join(outDir, ent.name), { force: true });
  }
  writeChecked(path.join(outDir, 'manifest.json'), textOfDoc(r.manifest));
  L.push('');
  L.push(`写出         逐脚本 ${r.files.length} 个 JSON + manifest.json（回读逐字节复验通过）`);
  fs.writeSync(process.stdout.fd, `${L.join('\n')}\n`);
  return 0;
}

/** 深比较（key 顺序由生成器固定；失败时给出第一条不同的路径） */
function firstDiff(a, b, at = '$') {
  if (a === b) return null;
  const ta = Array.isArray(a) ? 'array' : a === null ? 'null' : typeof a;
  const tb = Array.isArray(b) ? 'array' : b === null ? 'null' : typeof b;
  if (ta !== tb) return `${at}: ${ta} ≠ ${tb}`;
  if (ta === 'object') {
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    if (ka.join('\u0000') !== kb.join('\u0000')) {
      return `${at}: 键不同（${ka.slice(0, 6).join(',')} vs ${kb.slice(0, 6).join(',')}）`;
    }
    for (const k of ka) {
      const d = firstDiff(a[k], b[k], `${at}.${k}`);
      if (d) return d;
    }
    return null;
  }
  if (ta === 'array') {
    if (a.length !== b.length) return `${at}: 数组长度 ${a.length} ≠ ${b.length}`;
    for (let i = 0; i < a.length; i += 1) {
      const d = firstDiff(a[i], b[i], `${at}[${i}]`);
      if (d) return d;
    }
    return null;
  }
  return `${at}: ${JSON.stringify(a)} ≠ ${JSON.stringify(b)}`;
}

function actionCheck(args) {
  const outDir = args.outDir;
  if (args.names.length) {
    fs.writeSync(process.stderr.fd, '✖ check 只做全量比较（`--name` 只对 gen 有意义）\n');
    return 2;
  }
  const manifestPath = path.join(outDir, 'manifest.json');
  const problems = [];
  const manifest = loadJsonMaybe(manifestPath);
  if (!manifest) {
    fs.writeSync(process.stderr.fd, `✖ 没有清单：${manifestPath}\n  ⇒ 先跑 \`pnpm tools adv-overlay-index gen --write\`\n`);
    return 1;
  }
  if (manifest.schemaVersion !== SCHEMA_VERSION) {
    problems.push(`manifest.schemaVersion = ${JSON.stringify(manifest.schemaVersion)}，期望 ${SCHEMA_VERSION}`);
  }
  const r = computeAll({ patchPath: args.patchPath, viewDir: args.viewDir });

  // ① 全量的账：scripts 名单 / totals
  const manifestNames = (manifest.scripts ?? []).map((s) => s.name).join('\u0000');
  const nowNames = r.perScript.map((s) => s.name).join('\u0000');
  if (manifestNames !== nowNames) {
    problems.push(`manifest.scripts 的名单与现在不一致（清单 ${(manifest.scripts ?? []).length} 支 / 现在 ${r.perScript.length} 支）`);
  }
  const tDiff = firstDiff(r.totals, manifest.totals ?? {});
  if (tDiff) problems.push(`manifest.totals 不符：${tDiff}`);
  // ★ `advLayout`（可选块）也要比：它不在逐脚本 JSON 里，只在这里 —— 视图换了 / 手改过
  //   ⇒ 只有"重算 vs 磁盘"能发现（少了这一条，`advLayout` 就是 check 唯一的盲区）。
  const aDiff = firstDiff(r.manifest.advLayout ?? null, manifest.advLayout ?? null);
  if (aDiff) problems.push(`manifest.advLayout 不符：${aDiff} ⇒ 重跑 gen --write`);

  // ① 输入指纹：patchSha / baseKey
  if (manifest.generatedFrom?.patchSha !== r.manifest.generatedFrom.patchSha) {
    problems.push(
      `patchSha 变了（清单 ${String(manifest.generatedFrom?.patchSha).slice(0, 12)}… / 现在 ${r.manifest.generatedFrom.patchSha.slice(0, 12)}…）` +
        ' ⇒ 重跑 gen --write',
    );
  }
  if (
    r.manifest.generatedFrom.baseKey &&
    manifest.generatedFrom?.baseKey &&
    manifest.generatedFrom.baseKey !== r.manifest.generatedFrom.baseKey
  ) {
    problems.push(
      `baseKey 变了（清单 ${String(manifest.generatedFrom.baseKey).slice(0, 12)}… / 现在 ${r.manifest.generatedFrom.baseKey.slice(0, 12)}…）` +
        ' ⇒ 基线换过，重跑 patch view --kind data + gen --write',
    );
  }

  // ② 逐支 JSON：语义深比较 + 清单字节数
  const byName = new Map(r.perScript.map((s) => [s.name, s]));
  const expectedFiles = new Set();
  for (const f of r.files) {
    const file = path.join(outDir, `${f.name}.json`);
    expectedFiles.add(`${f.name}.json`);
    if (!fs.existsSync(file)) {
      problems.push(`缺逐脚本 JSON：${f.name}.json`);
      continue;
    }
    let disk;
    try {
      disk = JSON.parse(fs.readFileSync(file, 'utf8'));
    } catch (err) {
      problems.push(`${f.name}.json 不是合法 JSON：${err.message}`);
      continue;
    }
    const d = firstDiff(f.doc, disk);
    if (d) problems.push(`${f.name}.json 内容不同：${d}`);
    const want = byName.get(f.name);
    const m = (manifest.scripts ?? []).find((s) => s.name === f.name);
    if (!m) problems.push(`manifest.scripts 里缺 ${f.name}`);
    else if (m.groups !== want.groups || m.sites !== want.sites || m.bytes !== f.bytes) {
      problems.push(
        `manifest 里 ${f.name} 的计数/字节不符（groups ${m.groups}/${want.groups} · sites ${m.sites}/${want.sites} · bytes ${m.bytes}/${f.bytes}）`,
      );
    }
  }

  // ③ mismatch 清单 + 不应存在的文件
  const mismatchNames = new Set(r.mismatches.map((m) => m.script));
  const manifestMismatch = new Set((manifest.mismatches ?? []).map((m) => m.script));
  for (const n of mismatchNames) if (!manifestMismatch.has(n)) problems.push(`manifest.mismatches 里缺 ${n}`);
  for (const n of manifestMismatch) if (!mismatchNames.has(n)) problems.push(`manifest.mismatches 多出 ${n}（现在页数相等了？）`);

  // ④ 目录里多余 / 缺失
  if (fs.existsSync(outDir)) {
    for (const ent of fs.readdirSync(outDir, { withFileTypes: true })) {
      if (!ent.isFile() || !ent.name.endsWith('.json') || ent.name === 'manifest.json') continue;
      if (!expectedFiles.has(ent.name) && !mismatchNames.has(ent.name.slice(0, -'.json'.length))) {
        problems.push(`多余文件：${ent.name}（现在不该产出它）`);
      }
    }
  }
  for (const n of mismatchNames) {
    const file = path.join(outDir, `${n}.json`);
    if (fs.existsSync(file)) problems.push(`mismatch 脚本不该有索引：${n}.json`);
  }

  const L = [];
  L.push(`清单         ${rel(manifestPath)}（schema ${manifest.schemaVersion} · patch ${String(r.manifest.generatedFrom.patchSha).slice(0, 12)}…）`);
  L.push(`脚本         ${r.perScript.length} 支（逐脚本 JSON ${r.files.length} · mismatch ${r.mismatches.length}）`);
  L.push(`group / site ${r.totals.groups} / ${r.totals.sites} · 字节 ${r.totals.bytes}`);
  if (problems.length) {
    L.push(`结果         ✖ ${problems.length} 条不一致`);
    for (const p of problems.slice(0, 30)) L.push(`  - ${p}`);
    if (problems.length > 30) L.push(`  … 还有 ${problems.length - 30} 条`);
    fs.writeSync(process.stdout.fd, `${L.join('\n')}\n`);
    return 1;
  }
  L.push('结果         ✔ 逐结构（+ 字节数）与磁盘一致');
  fs.writeSync(process.stdout.fd, `${L.join('\n')}\n`);
  return 0;
}

export function describe() {
  return {
    file: 'tools/adv-overlay-index.mjs',
    purpose:
      '把"运行时 (script,pos)"反查回"这一页的日文原文 + 振假名"：基线反汇编 + patch 重放 ⇒ 页级分组索引（生成物）。',
    notHere:
      '这里不是 patch 的写入面：patch 的唯一写入口是 tools/patch.mjs。本工具只读 patch、只写 dist/adv-overlay/**。',
    topLevel: {
      'dist/adv-overlay/<脚本>.json':
        '{script, font, pages[{id,japanese,furigana,tokens,font,sites}], siteToGroup} —— 一支脚本一份，宿主按脚本懒加载（`tokens` = 按基线页内行序的日文片段 / 行结束；`font` = 该页字体设置）',
      'dist/adv-overlay/manifest.json':
        '{schemaVersion, generatedFrom, scripts[], mismatches[], totals, advLayout?}（`advLayout` = ADV 文本层几何 + 默认层规则，可选）',
    },
    fields: [
      ['script', '✅', 'string', '脚本文件名（如 `SN0000.BIN`；含 `.BIN`，与 patch 的键同形）'],
      [
        'font',
        '✅',
        '`{fontSize,rubySize,mainColor,subColor}`',
        '★ **script 级字体元数据**（v3）：取**第一个含文本的页**的页元数据；整本没有文本 ⇒ 用走完后的状态。缺省 = 引擎建字体对象时的 24 / 8 / 白 / 黑',
      ],
      ['pages[].id', '✅', 'number', 'group id（= `pages` 数组下标；**不是**物理页号：空页会被跳过）'],
      [
        'pages[].tokens',
        '✅',
        '`({kind:"text",text} | {kind:"ruby",word,reading} | {kind:"line"})[]`',
        '★ **按基线页内行序**的有序片段（v2 起的主字段；v3 加 `line`）：`text` = `show-text` 字面量；`ruby` = `display-furigana` 的 `word`（主词）/ `reading`（よみ）；`line` = `end-text-line`（行封口，**没有**其它字段）。插件照序追加 / 遇到 `line` 换行即可拼回原文与**游戏原行**。只收字面量（无字面量的 `show-text … (global-string …)` 不进）',
      ],
      ['pages[].japanese', '✅', 'string[]', '**兼容 / deprecated**：基线该页 `show-text` 的字符串字面量（按行序；= `tokens` 里 `kind:"text"` 的序列）。⚠ 只有它 `join("")` 会丢振り仮名主词 ⇒ 插件请用 `tokens`'],
      ['pages[].furigana', '✅', 'string[][]', '**兼容 / deprecated**：基线该页 `display-furigana` 的 `[主词, よみ]`（按行序；= `tokens` 里 `kind:"ruby"` 的序列；两个字面量齐全才收）'],
      [
        'pages[].font',
        '✅',
        '`{fontSize,rubySize,mainColor,subColor}`',
        '★ **该页字体元数据**（v3）：= 该页**第一个 `show-text` / `display-furigana` 那一刻**的字体对象状态（设置可在页前或页内、第一个文本之前；没有文本的页取页首状态）。`fontSize` ← `0x75` 操作数；`rubySize` ← `0x197` 操作数；`mainColor` / `subColor` ← `0x76` / `0x77` 操作数（见 `mainColor`）',
      ],
      [
        'font.mainColor / subColor',
        '✅',
        '`{kind:"literal",value}` | `{kind:"global",globalInt}`',
        '★ **不做构建期 RGB 猜测**：`0x76` / `0x77` 的操作数可能是字面量（反汇编里是十六进制、不带 `0x`）或 `(global-int X)` ⇒ 分别存 `value`（原值，0..0xFFFFFF）/ `globalInt`（guest global id）。运行期再按 spec 的字节序解析（见 `pnpm tools adv-overlay-index describe` 的 `fontColor` 说明与插件实现）',
      ],
      ['pages[].sites', '✅', 'number[]', '产物该页 `show-text` / `display-furigana` / `end-text-line` 的 pos（按行序，升序）'],
      ['siteToGroup', '✅', '对象：pos(十进制字符串) → id', '宿主查询用的扁平 map（`lookup(script,pos)`）'],
      ['manifest.schemaVersion', '✅', '3', 'schema 版本；不匹配即拒读（v1 没有 `tokens`；v2 没有 `line` / `font`）'],
      ['manifest.generatedFrom', '✅', 'object', '`patchSha`（patch 字节 sha256）· `patch` / `viewDir`（仓库相对路径）· `baseKey` / `codecSha`（来自基线索引；没有索引时为 null）'],
      ['manifest.scripts[]', '✅', '`{name,pages,groups,sites,lines,bytes}`', '逐脚本计数；`pages` = 物理页数，`groups` = 产出的 group 数（空页跳过），`lines` = `{kind:"line"}` token 数，`bytes` = 该 JSON 文件字节数（含结尾换行）'],
      ['manifest.mismatches[]', '✅', '`{script,basePages,resultPages,reason}`', '页数不等 ⇒ 该脚本不产索引（`reason: "page-count"`）'],
      ['manifest.totals', '✅', 'object', '全量读数：scripts / pages / groups / sites / lines / bytes / medianBytes / maxBytes / labelChecked / labelBad / labelEndChecked / labelEndBad / skippedPages'],
      [
        'manifest.advLayout',
        '可选',
        '`{layerRule?, layers{}}`',
        '★ ADV 文本层的**几何 + 默认层规则**（2026-11-28）：`layers[<层号>] = {layer,x,y,w,h,originX,originY,alignMode,alignBase,textRight?,textBottom?}` 来自 `SYSTEM4.BIN` 的 `0x70` / `0x79` / `0x303` / `0x1c1`；`layerRule = {globalInt,equals,whenTrue,whenFalse}` 来自 `CALLBACK_LOAD.BIN` 的 `i080` 两支。插件用 `ctx.patch.layout()` 读；缺该字段 = 视图不全 ⇒ 插件退回 `adv.rect` 显式覆盖',
      ],
      ['advLayout.layerRule', '可选', '`{globalInt,equals,whenTrue,whenFalse}`', '运行期 `global[globalInt] == equals` ⇒ 用 `whenTrue` 层，否则 `whenFalse` 层（实测 SN0000：`global-int 0 = 6 ⇒ 层 8`；普通对话 `= 1 ⇒ 层 1`）'],
      ['advLayout.layers[]', '可选', '`{layer,x,y,w,h,originX,originY,alignMode,alignBase,textRight?,textBottom?}`', '1280×720 参考系；`x/y/w/h` = 层矩形（`0x70`），`originX/originY` = 文本原点（`0x79`），`alignMode/alignBase` = 逐行对齐对（`0x303`；模式 1 = 居中）'],
      [
        'advLayout.layers[].textRight / textBottom',
        '可选',
        'number（层内坐标、未缩放）',
        '★ **文本区的宽 / 高拷贝**（`SYSTEM4.BIN` 的 `i1c1 <层> <宽> <高>`；本作只有层 1 一处，= 846 / 145）。折行的**右界**就是 `textRight`（相对文本原点），⛔ 不是层宽 `w`（880）。★ **可选**：该层没被 `0x1c1` 写过（如层 8）⇒ **没有这两个键**，消费方退回 `w` / `h`。★ 操作数可以是 `add` / `sub` 算出来的 `(local-int N)` ⇒ `parseAdvLayout()` 按行序做**常量折叠**；折叠不出来（没写过 / 被别的指令改过）⇒ **不写字段**（⛔ 不当 0）',
      ],
    ],
    invariants: [
      {
        id: 1,
        text: '`pages[].sites` 的每个 pos ∈ `siteToGroup`，且 `siteToGroup[pos] = pages[].id`；两个 group 不共用 pos',
        enforcedBy: '`groupOfScript()` 检测重复 pos；`check` 做逐结构比较',
      },
      {
        id: 2,
        text: '`pos = 0x3C + Σ(4 + argc*8)`；`argc` 只由指令表定；每个基线 label 地址 == 该行累加 pos',
        enforcedBy: '`labelCheck()`（gen 失败即拒写；实测 SN0000 436/436）',
      },
      {
        id: 3,
        text: '页数（`wait-for-input` 0x72 与文本层请求 0x71 切，含页尾）在基线与产物两侧必须相等；不等 ⇒ `mismatch`，不按 min 截断',
        enforcedBy: '`groupOfScript()` + manifest.mismatches',
      },
      {
        id: 4,
        text: '`tokens` / `japanese` / `furigana` 取**基线**侧、`sites` 取**产物**侧（这是"日文原文 ↔ 中文译文"配对的定义）',
        enforcedBy: '`groupOfScript()`（两侧分别 `splitPages`）；研究 §C.4.3',
      },
      {
        id: 5,
        text: '`tokens` 的顺序 = **基线页内行序**（`show-text` / `display-furigana` / `end-text-line` 交错，⛔ 不是"先所有 show-text 再所有 ruby"）；`japanese` / `furigana` 是它的兼容投影（分别等于 `kind:"text"` / `kind:"ruby"` 的序列，`line` 不进这两个投影）',
        enforcedBy: '`pageText()` 单趟扫页 + `tools/test/adv-overlay.test.mjs`（顺序 / 字面量 / 空页 / line）；SN0000 第 0 页实测对照见 `.tmp/plugin-adv-overlay/tokens-report.md` / `adv-font-break-report.md`',
      },
      {
        id: 6,
        text: '`tokens` 只收**字面量**：`show-text` 无字面量（`(global-string …)` 操作数）时不贡献 token、但 site 照收；`display-furigana` 只收两个字的齐全对；`end-text-line` 恒产出一个 `{kind:"line"}`',
        enforcedBy: '`pageText()`（全量扫描的计数见 `.tmp/plugin-adv-overlay/index-report.md`；不进 test）',
      },
      {
        id: 7,
        text: '页边界 = `wait-for-input`（含）**加上紧跟它的 `end-text-line`**，**加上 `0x71`（切在它之前）**（`0x72` 是行内等待，下一拍 `0x6f` 才封这一行；全量 30,204/30,204 条 `wait-for-input` 的下一条都是 `end-text-line`。`0x71` 清文本层 + 复位文本游标 ⇒ 它之后是新的消息；全量 941 支里 340 支含 `0x71`，453 支 patch 脚本两侧页数 453/453 相等）。页数在基线与产物两侧仍必须相等',
        enforcedBy: '`splitPages()` 的 `0x71` 切点 + 收尾 `while` + `tools/test/adv-overlay.test.mjs` 的 splitPages 用例 + `groupOfScript()` 的页数校验',
      },
      {
        id: 8,
        text: '页 `font` = 该页**第一个文本指令**那一刻的字体状态（`0x75` / `0x197` / `0x76` / `0x77` 按整本行序累积；初值 = 24 / 8 / 白 / 黑）；script `font` = 第一个含文本的页；颜色只存 raw / global 引用，⛔ 不在构建期折算 RGB',
        enforcedBy: '`groupOfScript()` 的 `fontState` / `pageFont()` + `tools/test/adv-overlay.test.mjs` 的字体元数据用例',
      },
      {
        id: 9,
        text: '同一份 patch + 基线视图 ⇒ 生成物**逐字节确定**（不含时间戳 / 绝对路径）；`check` 才能当判据',
        enforcedBy: '`gen` 的固定 key 顺序 + `check` 的逐结构比较',
      },
      {
        id: 10,
        text: '`--name`（partial）只允许 dry-run：manifest 是全量的账，部分重写会造出"看起来新、其实旧"的清单',
        enforcedBy: '`actionGen()` 对 `--name --write` 直接 exit 2',
      },
    ],
    operations: OPERATIONS.map((o) => ({ name: o.name, mutates: o.mutates, summary: o.summary })),
    writePath:
      '`gen --write` → 逐支 `dist/adv-overlay/<脚本>.json` + `manifest.json`（写后回读逐字节复验）；' +
      '全量重写时清掉不再产出的 `*.json`。`check` 永不写盘。',
    howToCheck:
      '`pnpm tools adv-overlay-index check`（重算 + 逐结构比较；红 = 忘了 gen --write / 视图或 patch 换了）；' +
      '页数 / label / 计数读数看 `gen` 的打印或 `manifest.totals`。',
    howToChange:
      '改 patch 或基线视图后跑 `pnpm tools adv-overlay-index gen --write`；⛔ 不要手改 `dist/adv-overlay/**`。' +
      '改分组语义 ⇒ 改 `tools/lib/adv-overlay.mjs`（纯函数）+ 它的 pure 测试 + 同步 `--describe`。',
    sources: {
      rowsAndReplay: 'tools/lib/patch.mjs（rowsOf / replay）',
      instructionTable: 'packages/age-format/src/asm/instruction-set.json（经 OPCODE_TABLE / instructionByteLength）',
      posOrigin: 'apps/emulator-lift/src/runtime/engine_marker.h 的 kScriptHeaderLen = 0x3C',
      pageBoundary:
        'opcode 0x72 wait-for-input（research.md §C.4.3 的 453/453 页数校验；尾随 0x6f 归本页见 invariant 7）' +
        ' + opcode 0x71 文本层请求（清空 / 复位文本游标；spec 62-adv-text.md，切在它之前；读数见 .tmp/plugin-adv-overlay/adv-index-split-report.md）',
      runtimeConsumer: 'apps/emulator-lift/src/runtime/instr_hook.h:21（pos = 0x3C + (pc − 体基址)）',
      fontMetadata:
        '0x75 / 0x197 / 0x76 / 0x77 的操作数（spec 60-ops-forward / 60-ops-scalar）；颜色只存 raw / (global-int X)，不折算 RGB',
      advTextArea:
        '0x1c1 的宽 / 高拷贝（spec 62-adv-text 的「超右界」条：右界 = 0x70 初始化、0x1c1 覆盖的那份宽拷贝）；' +
        '`i1c1` 的操作数可以是 `add` / `sub` 出来的 `(local-int N)` ⇒ 建索引时按行序常量折叠，折叠不出来就不写字段',
    },
    /**
     * 颜色字节序的唯一口径（构建期与运行期都按它；⛔ 不要在插件里凭"看起来像"再换一次）。
     *
     * spec `60-ops-render.md` §颜色：**脚本侧写进来的是 `0xRRGGBB`（高字节红、低字节蓝）；
     * 写入字体对象时按 COLORREF 的 BGR 序存放**（低字节红、高字节蓝）。⇒ 脚本操作数（本索引的
     * `value` / `globalInt` 读到的 raw）**已经是 `#RRGGBB`**；`bswap24` 是"脚本侧 → 存储侧"的
     * 变换，**不要**再对操作数做一次（那会把红蓝对调）。
     */
    fontColor: {
      literal:
        '`{kind:"literal",value}`：`value` 是 0x76/0x77 的操作数原值（0..0xFFFFFF），即 0xRRGGBB ⇒ 插件直接格式化成 `#RRGGBB`',
      global:
        '`{kind:"global",globalInt}`：运行期 `ctx.read.global.get("int", globalInt)` 读到的 raw 同样是 0xRRGGBB ⇒ 同样直接格式化成 `#RRGGBB`',
      bswap24:
        '`bswap24(v) = ((v & 0xFF) << 16) | (v & 0xFF00) | ((v >> 16) & 0xFF)` —— 这是**写进字体对象那两格**时的变换（`0x76`/`0x77` 的写形态），目标值是 COLORREF（低字节红）。要拿回 `#RRGGBB` 就必须再 bswap24 一次 ⇒ 净效果 = 操作数原值。⛔ 不要只做一次',
      evidence:
        'spec `60-ops-render.md` 的「颜色」条（脚本侧 0xRRGGBB / 存储侧 COLORREF BGR）+ `data/ledger/observation/2026-10.jsonl` 的 0x76/0x77 条（bswap24 逐字 + 存储格被当 COLORREF 送绘制原语）；运行期像素核验见 `.tmp/plugin-adv-overlay/adv-font-break-report.md`',
    },
    failureModes: [
      '缺 `dist/views/data/<脚本>.txt` ⇒ gen 报错并给出 `pnpm tools patch view --kind data`（不静默少一支）',
      'patch 的 `baseSha` 与基线索引不符 ⇒ gen 报错（视图与 patch 不是同一份基线；避免用旧视图算新 patch）',
      '某脚本页数在基线与产物两侧不等 ⇒ 进 `mismatches`、不产索引（诚实失败；不猜对齐）',
      'label 地址 ≠ 累加 pos ⇒ gen 直接失败（pos 公式不成立；写出去会全错）',
      '磁盘生成物与重算不符 / 缺文件 / 多文件 ⇒ `check` exit 1 并点名',
      '`--name --write` ⇒ exit 2（partial 不写 manifest）',
      '宿主读到 `schemaVersion != 3` 的旧索引（v1 没有 `tokens`；v2 没有 `line` / `font`）⇒ `attach` 失败、`ctx.patch.available=false`；重跑 `gen --write`',
    ],
  };
}

export function describeText(d = describe()) {
  const L = [];
  L.push(`# ${d.file} —— 自描述（由控制脚本给出，文档不复述 schema）`);
  L.push('');
  L.push(`用途：${d.purpose}`);
  L.push(`★ ${d.notHere}`);
  L.push('');
  L.push('## 顶层');
  for (const [k, v] of Object.entries(d.topLevel)) L.push(`* \`${k}\`: ${v}`);
  L.push('');
  L.push('## 字段');
  L.push('| 字段 | 必填 | 类型 / 枚举 | 说明 |');
  L.push('|---|---|---|---|');
  for (const [name, req, type, desc] of d.fields) L.push(`| \`${name}\` | ${req} | ${type} | ${desc} |`);
  L.push('');
  L.push('## 不变量（含谁在守）');
  for (const inv of d.invariants) L.push(`${inv.id}. ${inv.text}\n   → 守：${inv.enforcedBy}`);
  L.push('');
  L.push('## 操作');
  for (const op of d.operations) L.push(`* \`${op.name}\`${op.mutates ? '（会写）' : ''}：${op.summary}`);
  L.push('');
  L.push('## 真源');
  for (const [k, v] of Object.entries(d.sources)) L.push(`* ${k}: ${v}`);
  L.push('');
  L.push('## 颜色字节序（`font.mainColor` / `subColor`）');
  for (const [k, v] of Object.entries(d.fontColor)) L.push(`* **${k}**：${v}`);
  L.push('');
  L.push('## 写路径');
  L.push(d.writePath);
  L.push('');
  L.push(`## 怎么查`);
  L.push(d.howToCheck);
  L.push('');
  L.push(`## 怎么改`);
  L.push(d.howToChange);
  L.push('');
  L.push('## 失败模式');
  for (const f of d.failureModes) L.push(`* ${f}`);
  return `${L.join('\n')}\n`;
}

// ─────────────────────────────────────────────────────────── CLI

function parseArgs(argv) {
  const out = {
    action: null,
    write: false,
    names: [],
    patchPath: DEFAULT_PATCH,
    viewDir: DEFAULT_VIEW_DIR,
    outDir: OUT_DIR,
  };
  const actions = {
    describe: 'describe',
    '--describe': 'describe',
    gen: 'gen',
    '--gen': 'gen',
    check: 'check',
    '--check': 'check',
    '--help': 'help',
    '-h': 'help',
    help: 'help',
  };
  const takesValue = new Set(['--patch', '--view', '--out', '--name']);
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (actions[a]) {
      out.action = actions[a];
      continue;
    }
    if (a === '--write') {
      out.write = true;
      continue;
    }
    if (takesValue.has(a)) {
      const v = argv[i + 1];
      if (v === undefined || v.startsWith('--')) throw new Error(`${a} 需要一个值`);
      if (a === '--patch') out.patchPath = path.resolve(v);
      else if (a === '--view') out.viewDir = path.resolve(v);
      else if (a === '--out') out.outDir = path.resolve(v);
      else out.names.push(v);
      i += 1;
      continue;
    }
    if (a.startsWith('--')) throw new Error(`未知参数：${a}`);
    throw new Error(`多余的位置参数：${a}（动作只有 describe / gen / check）`);
  }
  return out;
}

export async function main(argv = process.argv.slice(2)) {
  let args;
  try {
    args = parseArgs(argv);
  } catch (err) {
    fs.writeSync(process.stderr.fd, `${err.message}\n\n${HELP}`);
    return 2;
  }
  try {
    if (args.action === null || args.action === 'describe') {
      fs.writeSync(process.stdout.fd, describeText());
      return 0;
    }
    if (args.action === 'help') {
      fs.writeSync(process.stdout.fd, HELP);
      return 0;
    }
    if (args.action === 'gen') return actionGen(args);
    if (args.action === 'check') return actionCheck(args);
    fs.writeSync(process.stderr.fd, `未知动作。\n\n${HELP}`);
    return 2;
  } catch (err) {
    fs.writeSync(process.stderr.fd, `ERROR: ${err.message}\n`);
    return 2;
  }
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
