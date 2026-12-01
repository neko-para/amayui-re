#!/usr/bin/env node
/**
 * tools/crash-report.mjs — macOS 崩溃报告（`.ips`）的**只读**收集器：列出 / 复制 / 粗解
 *
 * ## 它解决什么
 * 用户正常体验时的 host fault 是**随机**的，给不出复现步骤（`REQ-01M7SAHRTGZ760B35CQXASXT0R`）。
 * `--user-run` 会在 host fault 时把 SIGSEGV / SIGBUS 交回系统（`runtime/memory.h`），于是 macOS 写：
 *
 *     ~/Library/Logs/DiagnosticReports/emulator-lift-aot-YYYY-MM-DD-HHMMSS.ips
 *
 * 本工具把"哪一份是最新的 / 它说了什么 / 怎么拿过来"变成一条命令（⛔ 不做进产品构建、⛔ 不改模拟语义）。
 *
 * ## 用法
 * ```bash
 * node tools/crash-report.mjs list                 # 最新一份的摘要（缺省 app = emulator-lift-aot）
 * node tools/crash-report.mjs list --all           # 列出目录里所有匹配的 .ips（新的在前）
 * node tools/crash-report.mjs copy                 # 复制最新一份到 .tmp/crash-reports/（gitignored）
 * node tools/crash-report.mjs list --app lift-fault-report --binary out/tests/lift-fault-report
 * ```
 * 经派发器同样可用：`pnpm tools crash-report list|copy`。
 *
 * ## 口径（⛔ 别改）
 * ① **只读**系统的 DiagnosticReports；唯一写 = `copy` 落 `.tmp/crash-reports/`（`--out` 可改，仍建议 .tmp）。
 * ② `.ips` = **首行 header JSON + 余下 body JSON**（bug_type 309）。字段语义不在本工具里猜：只读
 *    `header.app_name/timestamp` 与 body 的 `faultingThread` / `threads[].frames` / `usedImages[]`
 *    （`imageOffset` 相对 `usedImages[].base`；运行期地址 = base + imageOffset）。
 * ③ `.ips` 里通常**已经有** `symbol` / `sourceFile:line`（系统用二进制里的符号表解析）；本工具只把它们
 *    摊平打印，并**额外**尝试 `atos -o <binary> -arch <arch> -l <base> <addr…>` 做交叉核对
 *    （binary 缺省 `apps/emulator-lift/out-user/emulator-lift-aot`；不存在就只打印命令，不失败）。
 * ④ 找不到匹配的 `.ips` ⇒ 退出码 0 + 说明（那是"还没有崩溃"，不是工具坏了）；文件读不懂 ⇒ 退出码 2。
 */
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export const DEFAULT_APP = 'emulator-lift-aot';
export const DEFAULT_DIR = path.join(os.homedir(), 'Library', 'Logs', 'DiagnosticReports');
export const DEFAULT_OUT = path.join(REPO_ROOT, '.tmp', 'crash-reports');
export const DEFAULT_BINARY = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'out-user', 'emulator-lift-aot');

export const DOMAIN = {
  id: 'crash-report',
  title: 'macOS 崩溃报告（.ips）：列出 / 复制 / 粗解（只读；`--copy` 只写 .tmp）',
  data: [
    '输入（只读）：`~/Library/Logs/DiagnosticReports/<app>-*.ips`（系统写；`--user-run` 的 host fault 会自动生成）',
    '输出（`copy`）：`.tmp/crash-reports/<最新 .ips>`（gitignored，不入库；`--out` 可改）',
  ],
  access: 'rw（只写 .tmp/crash-reports；⛔ 不碰游戏 / 构建 / 需求台账）',
  tool: 'tools/crash-report.mjs',
};

export const OPERATIONS = [
  {
    name: 'list',
    argv: ['--list'],
    mutates: false,
    summary:
      '找最新（或 `--all` 全部）`<app>-*.ips`，打印崩溃摘要 + faulting thread 的帧（含 atos 交叉核对）' +
      '`[--app <名>] [--dir <DiagnosticReports>] [--binary <exe>] [--all] [--frames N] [--json]`',
  },
  {
    name: 'copy',
    argv: ['--copy'],
    mutates: true,
    summary: '把最新一份 `.ips` 复制到 `.tmp/crash-reports/`（gitignored）并打印摘要 `[--app <名>] [--out <目录>]`',
  },
];

const HELP = `tools/crash-report.mjs — macOS 崩溃报告（.ips）的只读收集器

用法：
  node tools/crash-report.mjs list [--app <名>] [--dir <目录>] [--binary <exe>] [--all] [--frames N] [--json]
  node tools/crash-report.mjs copy [--app <名>] [--dir <目录>] [--out <目录>] [--binary <exe>]

缺省：app = ${DEFAULT_APP}，dir = ${DEFAULT_DIR}，out = .tmp/crash-reports/
拿到的 .ips 直接发给人 / 附到缺陷单即可（首行 header + body JSON 都是原文）；符号化见 list 的输出。
`;

/** 解析一个 `.ips`（首行 header JSON，余下 body JSON）。坏文件 ⇒ throw（调用方给退出码 2）。 */
export function parseIps(text) {
  const nl = text.indexOf('\n');
  if (nl < 0) throw new Error('.ips 只有一行（首行应是 header JSON，后面应有 body JSON）');
  const header = JSON.parse(text.slice(0, nl));
  const body = JSON.parse(text.slice(nl + 1));
  return { header, body };
}

/** `.ips` 的 base 有时是数字、有时是十六进制串（版本差异）⇒ 统一成 Number。 */
function toInt(v) {
  if (typeof v === 'number' && Number.isFinite(v)) return v;
  if (typeof v === 'string' && v.length > 0) {
    const s = v.trim();
    const n = /^0x/i.test(s) ? Number.parseInt(s.slice(2), 16) : Number.parseInt(s, 10);
    return Number.isFinite(n) ? n : null;
  }
  return null;
}

/** faulting thread 的帧：运行期地址 = usedImages[imageIndex].base + imageOffset。 */
export function faultingFrames({ body }) {
  const images = Array.isArray(body.usedImages) ? body.usedImages : [];
  const ti = Number.isInteger(body.faultingThread) ? body.faultingThread : 0;
  const thread = (Array.isArray(body.threads) ? body.threads[ti] : null) ?? {};
  const out = [];
  for (const f of Array.isArray(thread.frames) ? thread.frames : []) {
    const img = images[f.imageIndex] ?? {};
    const base = toInt(img.base);
    const offset = toInt(f.imageOffset);
    out.push({
      image: img.name ?? (img.path ? path.basename(img.path) : '?'),
      arch: img.arch ?? '',
      base,
      offset,
      addr: base != null && offset != null ? base + offset : null,
      symbol: f.symbol ?? '',
      sourceFile: f.sourceFile ?? '',
      sourceLine: f.sourceLine ?? '',
    });
  }
  return out;
}

/** 目录里匹配 `<app>-*.ips` 的文件（新 → 旧）。 */
export function findReports(dir, app) {
  let names = [];
  try {
    names = fs.readdirSync(dir);
  } catch {
    return [];
  }
  const prefix = `${app}-`;
  return names
    .filter((n) => n.startsWith(prefix) && n.endsWith('.ips'))
    .map((n) => {
      const file = path.join(dir, n);
      return { file, mtime: fs.statSync(file).mtimeMs };
    })
    .sort((a, b) => b.mtime - a.mtime);
}

function hex(n) {
  return typeof n === 'number' ? `0x${n.toString(16)}` : '?';
}

function printReport(file, { frames, json, binary }) {
  const text = fs.readFileSync(file, 'utf8');
  const parsed = parseIps(text);
  const { header, body } = parsed;
  const framesAll = faultingFrames(parsed);
  const shown = framesAll.slice(0, frames);
  if (json) {
    process.stdout.write(
      `${JSON.stringify(
        {
          file,
          app: header.app_name,
          timestamp: header.timestamp,
          exception: body.exception ?? null,
          faultingThread: body.faultingThread ?? 0,
          frames: shown,
        },
        null,
        2,
      )}\n`,
    );
    return 0;
  }
  const threads = Array.isArray(body.threads) ? body.threads : [];
  const ti = Number.isInteger(body.faultingThread) ? body.faultingThread : 0;
  const thread = threads[ti] ?? {};
  process.stdout.write(`崩溃报告 : ${file}\n`);
  process.stdout.write(`  app       : ${header.app_name ?? '?'}（${header.timestamp ?? '?'}）\n`);
  if (body.exception) {
    process.stdout.write(
      `  exception : ${body.exception.type ?? '?'} signal=${body.exception.signal ?? '?'}` +
        `${body.exception.subtype ? ` subtype=${body.exception.subtype}` : ''}\n`,
    );
  }
  process.stdout.write(
    `  thread    : #${ti}${thread.name ? ` (${thread.name})` : ''} frames=${thread.frames?.length ?? 0}` +
      `${thread.queue ? ` queue=${thread.queue}` : ''}\n`,
  );
  const pc = shown[0]?.addr;
  if (pc != null) process.stdout.write(`  pc        : ${hex(pc)}\n`);
  process.stdout.write('  frames    :\n');
  shown.forEach((f, i) => {
    const where = f.addr != null ? hex(f.addr) : '?';
    const off = f.offset != null ? `+0x${f.offset.toString(16)}` : '';
    const src = f.sourceFile ? `  ${f.sourceFile}:${f.sourceLine}` : '';
    process.stdout.write(
      `    #${String(i).padEnd(2)} ${where}  ${f.image}${off}  ${f.symbol || '(无 symbol)'}${src}\n`,
    );
  });
  if (framesAll.length > shown.length) {
    process.stdout.write(`  …（共 ${framesAll.length} 帧；--frames 调大）\n`);
  }

  // atos 交叉核对：只有 binary 存在才跑；⛔ 跑不动不算失败（.ips 里通常已有 symbol）。
  const img0 = shown[0];
  const addrs = shown.filter((f) => f.addr != null).map((f) => hex(f.addr));
  if (img0?.base != null && addrs.length > 0) {
    const arch = img0.arch || 'arm64';
    const cmd = ['-o', binary, '-arch', arch, '-l', hex(img0.base), ...addrs];
    if (!fs.existsSync(binary)) {
      process.stdout.write(`  atos      : binary 不存在，跳过（命令：atos ${cmd.join(' ')}）\n`);
    } else {
      const r = spawnSync('atos', cmd, { encoding: 'utf8' });
      if (r.status === 0 && r.stdout.trim()) {
        process.stdout.write(`  atos      : atos ${cmd.join(' ')}\n`);
        for (const line of r.stdout.trimEnd().split('\n')) process.stdout.write(`    ${line}\n`);
      } else {
        process.stdout.write(`  atos      : 失败（status=${r.status}），命令：atos ${cmd.join(' ')}\n`);
      }
    }
  }
  return 0;
}

function parseFlags(argv) {
  const opts = { app: DEFAULT_APP, dir: DEFAULT_DIR, binary: DEFAULT_BINARY, out: DEFAULT_OUT, all: false, frames: 16, json: false };
  for (let i = 0; i < argv.length; ++i) {
    const a = argv[i];
    const val = () => {
      const v = argv[++i];
      if (v === undefined) throw new Error(`${a} 需要值`);
      return v;
    };
    if (a === '--app') opts.app = val();
    else if (a === '--dir') opts.dir = val();
    else if (a === '--binary') opts.binary = path.resolve(val());
    else if (a === '--out') opts.out = path.resolve(val());
    else if (a === '--frames') opts.frames = Number.parseInt(val(), 10);
    else if (a === '--all') opts.all = true;
    else if (a === '--json') opts.json = true;
    else throw new Error(`未知参数：${a}`);
  }
  if (!Number.isInteger(opts.frames) || opts.frames <= 0) throw new Error('--frames 需要正整数');
  return opts;
}

function cmdList(argv) {
  const opts = parseFlags(argv);
  const reports = findReports(opts.dir, opts.app);
  if (reports.length === 0) {
    process.stdout.write(`没有 \`${opts.app}-*.ips\`：${opts.dir}\n（还没崩过 / 目录不对 ⇒ 用 --dir 指过去）\n`);
    return 0;
  }
  if (!opts.all) return printReport(reports[0].file, opts);
  for (const r of reports) {
    process.stdout.write(`${r.file}\n`);
  }
  return 0;
}

function cmdCopy(argv) {
  const opts = parseFlags(argv);
  const reports = findReports(opts.dir, opts.app);
  if (reports.length === 0) {
    process.stdout.write(`没有 \`${opts.app}-*.ips\`：${opts.dir}（没有可复制的）\n`);
    return 0;
  }
  fs.mkdirSync(opts.out, { recursive: true });
  const dst = path.join(opts.out, path.basename(reports[0].file));
  fs.copyFileSync(reports[0].file, dst);
  process.stdout.write(`已复制 : ${reports[0].file}\n      → ${dst}\n`);
  return printReport(dst, opts);
}

export async function main(argv = process.argv.slice(2)) {
  const args = argv.filter((a) => a !== '');
  const first = args[0];
  if (first === undefined || first === '--help' || first === '-h' || first === 'help') {
    process.stdout.write(HELP);
    return 0;
  }
  const op = String(first).replace(/^--/, '');
  const rest = args.slice(1);
  try {
    if (op === 'list') return cmdList(rest);
    if (op === 'copy') return cmdCopy(rest);
    process.stderr.write(`未知动作：${first}（可用：list / copy）\n\n${HELP}`);
    return 2;
  } catch (err) {
    process.stderr.write(`ERROR: ${err.message}\n`);
    return 2;
  }
}

const isDirectRun = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isDirectRun) {
  main().then((code) => {
    process.exitCode = code ?? 0;
  });
}
