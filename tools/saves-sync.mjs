#!/usr/bin/env node
/**
 * tools/saves-sync.mjs — **存档同步**：`saves/` ↔ 用户 appdata 的 SAVE 目录（域 `saves`）
 *
 * 判据全部在 `tools/lib/saves.mjs`（白名单 / 成对 / mtime 守卫 / 计划 / 落盘）；
 * 本文件只做"参数 → 前置裁决 → 打印 → 退出码"。
 *
 * ## 方向（必须显式给**一个**）
 * - `--to-appdata`：`<repo>/saves/` → `<appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`
 * - `--to-saves`  ：反方向（写工作树；拷完**用户显式** `git add`，⛔ 本工具不 add、不 commit）
 * - 两者都给 / 都不给 ⇒ **exit 2 且一个字节都不写**（方向即唯一写意图）。
 *
 * ## 为什么默认不 dry-run
 * 现有工具多是"缺省 dry-run、`--write` 才落盘"；这里**方向 flag 本身就是写意图**
 * （否则要 `--to-appdata --write --dry-run` 三段）。先看计划仍然是一等公民：`--dry-run`。
 *
 * ## 退出码
 * `0` 全部到位 / 已是同一份 · `1` 跑完了但有跳过或警告（older / ambiguous / 成对缺失 /
 * 源在复制中变化 / I/O 失败）· `2` 拒绝开始（用法错、源不是目录、`--appdata` 层级给错、
 * 目标 SAVE 目录缺且无 `--mkdir`、源有 `$$*.DAT`、体验锁 ACTIVE 且 `--to-appdata`）。
 *
 * ## 铁律
 * ⛔ 从不删目标侧任何文件 · ⛔ 不 `git add` · ⛔ 不 kill 任何进程（体验锁**只读**）·
 * ⛔ 不写白名单外任何名字 · ⛔ 不把 LFS 指针当存档拷。
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

import { isExperienceActive } from './lib/experience.mjs';
import { REPO_ROOT } from './lib/paths.mjs';
import {
  MTIME_TOLERANCE_MS,
  SAVE_SUBPATH,
  applyPlan,
  inFlightTempNames,
  planSync,
  saveDirOfAppdata,
} from './lib/saves.mjs';
import { statKind } from './lib/fsx.mjs';

export const DOMAIN = {
  id: 'saves',
  title: '存档同步（`saves/` ↔ 用户 appdata 的 SAVE 目录）：**方向即写入口**，⛔ 从不删',
  data: [
    '`saves/`（入库复现素材；白名单只有 `SAVE.DAT` / `RT.DAT` / `SAVE<NN>.{DAT,STH}`）',
    '`<--appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`（用户体验 appdata；缺省 `<repo>/.appdata`）',
  ],
  access:
    '`to-appdata` / `to-saves` 是唯一写入口（必须显式给方向；`--dry-run` 零写入；⛔ 从不删目标侧多余文件、⛔ 不 `git add`）',
  tool: 'tools/saves-sync.mjs',
};

export const OPERATIONS = [
  { name: 'describe', argv: ['--describe'], mutates: false, summary: '方向 / 白名单 / mtime 守卫 / 成对 / 退出码' },
  { name: 'to-appdata', argv: ['--to-appdata'], mutates: true, summary: '`saves/` → appdata 的 SAVE 目录（先 `--dry-run` 看）' },
  { name: 'to-saves', argv: ['--to-saves'], mutates: true, summary: 'appdata 的 SAVE 目录 → `saves/`（拷完需用户显式 `git add`）' },
];

const WHITELIST_TEXT = '`SAVE.DAT` / `RT.DAT` / `SAVE<NN>.{DAT,STH}`（整名、大小写敏感）';

export function describeText() {
  return `saves —— 存档同步（\`saves/\` ↔ 用户 appdata 的 SAVE 目录）

方向（必须显式给**一个**；都不给 / 同时给 ⇒ exit 2、零写入）
  --to-appdata   <repo>/saves/ → <appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/
  --to-saves     反方向（写工作树；拷完需**用户显式** git add，⛔ 本工具不 add / 不 commit）

路径（每次都会打印解析后的绝对路径）
  --appdata <dir>   缺省 <repo>/.appdata；它指的是 %AppData% 这一层，**不是** SAVE 目录本身
  --saves <dir>     缺省 <repo>/saves

选项
  --dry-run   只算计划、零写入；决策类退出码与真跑一致
  --force     覆盖 older / ambiguous；放行"成对缺 .STH 只拷 .DAT"；放行在途名 / 体验锁前置
  --mkdir     目标 SAVE 目录缺失时递归创建（缺省拒绝开始）
  --verbose   逐文件行（相同 / 复制都打印）

白名单（唯一入选判据）
  /^(?:SAVE\\.DAT|RT\\.DAT|SAVE[0-9]{2}\\.(?:DAT|STH))$/
  ⇒ SAVE980*（三位自动档）/ SAVE.BAK / RT.BAK / README.md / $$SAVE.DAT / 小写名 全部落选；
    SAVE99 保留。⛔ 目标侧多出的文件永不删。

mtime 守卫（逐同名文件，容差 2000 ms）
  目标不存在 ⇒ 复制 · 字节相同 ⇒ same（不写、不碰 mtime）· 源新 > 2s ⇒ 复制并回写源 mtime
  |Δt| ≤ 2s 且内容不同 ⇒ ambiguous 跳过 · 源旧 > 2s ⇒ older 跳过；后两者要 --force 才覆盖。

成对 / 安全
  槽入选 = 源侧有 SAVE<NN>.DAT；源缺 .STH ⇒ 默认整槽跳过（--force 才只拷 .DAT）；
  源只有 .STH 没有 .DAT ⇒ 永不拷（--force 也不）；目标缺 .STH 不阻止补齐。
  ⛔ 从不删 / 不 prune；⛔ 不 git add；⛔ 不 kill（体验锁只读）；
  LFS 指针（未 smudge）⇒ 警告 + exit 1，不把它当存档拷。

退出码
  0  全部到位 / 已是同一份
  1  有跳过或警告（older / ambiguous / 成对缺失 / unstable / I/O 失败）
  2  拒绝开始（用法错 / 源不是目录 / --appdata 层级错 / 目标目录缺且无 --mkdir / 在途名 / 体验锁 ACTIVE）

例
  pnpm tools saves to-appdata --dry-run --verbose
  pnpm tools saves to-saves --dry-run
  node tools/saves-sync.mjs --to-appdata --appdata <appdata 根> --mkdir
`;
}

const HELP = `node tools/saves-sync.mjs <方向> [选项]

  方向（必给其一）  --to-appdata | --to-saves
  路径              --appdata <dir>（缺省 <repo>/.appdata） · --saves <dir>（缺省 <repo>/saves）
  选项              --dry-run · --force · --mkdir · --verbose · --describe · --help

  详细口径：node tools/saves-sync.mjs --describe
`;

/** 解析 flag（⛔ 不接受位置参数；未知 flag 一律拒绝）。 */
function parseFlags(argv) {
  const out = {
    toAppdata: false,
    toSaves: false,
    dryRun: false,
    force: false,
    mkdir: false,
    verbose: false,
    appdata: null,
    saves: null,
    errors: [],
    positionals: [],
  };
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (a === '--to-appdata') out.toAppdata = true;
    else if (a === '--to-saves') out.toSaves = true;
    else if (a === '--dry-run') out.dryRun = true;
    else if (a === '--force') out.force = true;
    else if (a === '--mkdir') out.mkdir = true;
    else if (a === '--verbose') out.verbose = true;
    else if (a === '--appdata' || a === '--saves') {
      const value = argv[i + 1];
      if (value === undefined || value === '' || value.startsWith('--')) {
        out.errors.push(`${a} 缺目录参数`);
      } else {
        if (a === '--appdata') out.appdata = value;
        else out.saves = value;
        i += 1;
      }
    } else if (a.startsWith('-')) {
      out.errors.push(`未知参数：${a}`);
    } else {
      out.positionals.push(a);
    }
  }
  for (const p of out.positionals) out.errors.push(`不接受位置参数：${p}`);
  return out;
}

/** 逐文件行（verbose）+ 所有非 same 的跳过行（**永远**打印：那是警告）。 */
function printItems(plan, { verbose, dryRun, log }) {
  for (const item of plan.items) {
    if (item.action === 'copy' && verbose) {
      log.log(`  ${dryRun ? '会复制' : '复制'} ${item.name}  [${item.decision}]`);
    }
  }
  for (const item of plan.items) {
    if (item.action === 'skip' && item.decision !== 'same') {
      log.log(`  ⚠ 跳过 ${item.name}  [${item.decision}] ${item.reason}`);
    } else if (item.decision === 'same' && verbose) {
      log.log(`  = 相同 ${item.name}`);
    }
  }
}

function logResolvedPaths({ toAppdata, dryRun, srcDir, dstDir, log }) {
  log.log(
    `[saves-sync] 方向：${toAppdata ? '--to-appdata（saves/ → appdata SAVE）' : '--to-saves（appdata SAVE → saves/）'}` +
      `${dryRun ? ' · dry-run（零写入）' : ''}`,
  );
  log.log(`[saves-sync] 源目录  ：${srcDir}`);
  log.log(`[saves-sync] 目标目录：${dstDir}`);
}

/**
 * @param {string[]} argv
 * @param {{ log?: {log:Function, error:Function}, experience?: () => object }} [opts]
 *   `experience` 只为测试注入（缺省 = 只读判活 `isExperienceActive()`；⛔ 从不 kill）。
 */
export async function main(argv = process.argv.slice(2), { log = console, experience = isExperienceActive } = {}) {
  const args = argv.filter((a) => a !== '');

  if (args.includes('--help') || args.includes('-h') || args[0] === 'help') {
    log.log(HELP);
    return 0;
  }
  if (args.includes('--describe')) {
    log.log(describeText());
    return 0;
  }

  const f = parseFlags(args);
  if (f.errors.length > 0) {
    for (const e of f.errors) log.error(`⛔ ${e}`);
    log.error(HELP);
    return 2;
  }

  const directionCount = [f.toAppdata, f.toSaves].filter(Boolean).length;
  if (directionCount !== 1) {
    log.error('⛔ 必须显式给出**一个**方向：--to-appdata 或 --to-saves。');
    log.error('   （两者都给 / 都不给都拒绝开始 —— 方向就是唯一的写意图，且一个字节都不写。）');
    log.error(HELP);
    return 2;
  }

  const savesDir = path.resolve(f.saves ?? path.join(REPO_ROOT, 'saves'));
  const appdataDir = path.resolve(f.appdata ?? path.join(REPO_ROOT, '.appdata'));
  const appdataSave = saveDirOfAppdata(appdataDir);
  const srcDir = f.toAppdata ? savesDir : appdataSave;
  const dstDir = f.toAppdata ? appdataSave : savesDir;
  logResolvedPaths({ toAppdata: f.toAppdata, dryRun: f.dryRun, srcDir, dstDir, log });

  // ── 前置（任一不满足 ⇒ exit 2，零写入）────────────────────────────────────────
  if (statKind(srcDir) !== 'dir') {
    log.error(`⛔ 源目录不是目录：${srcDir}`);
    log.error('   ⇒ 检查 --saves / --appdata；源目录必须已经存在（本工具不替你造来源）。');
    return 2;
  }

  // `--appdata` 指到了 SAVE 目录本身：saves/README.md 的"复制错一层"坑。
  const appdataIsSaveDir =
    statKind(path.join(appdataDir, 'SAVE.DAT')) === 'file' && statKind(path.join(appdataDir, 'Local')) !== 'dir';
  if (appdataIsSaveDir) {
    log.error(`⛔ --appdata 指到了 SAVE 目录本身：${appdataDir}`);
    log.error('   它里面有 SAVE.DAT、却没有 Local/ ⇒ 命中了 saves/README.md 里"复制错一层 = 读档界面点行没反应"的那个坑。');
    log.error(`   ⇒ --appdata 要的是 %AppData% 这一层；SAVE 目录是 ${path.join('<--appdata>', ...SAVE_SUBPATH)}。`);
    return 2;
  }

  const dstKind = statKind(dstDir);
  if (dstKind === 'file' || dstKind === 'other') {
    log.error(`⛔ 目标存在但不是目录：${dstDir}`);
    return 2;
  }
  if (dstKind === 'missing' && !f.mkdir) {
    log.error(`⛔ 目标 SAVE 目录不存在：${dstDir}`);
    log.error('   ⇒ 确认路径正确后加 --mkdir（本工具不替你建目录，除非你明确要）。');
    return 2;
  }

  const inFlight = inFlightTempNames(srcDir);
  if (inFlight.length > 0 && !f.force) {
    log.error(`⛔ 源目录有在途临时名：${inFlight.join(' / ')}（${srcDir}）`);
    log.error('   引擎写档时会先写 $$*.DAT 再 MoveFileA ⇒ 现在同步可能拷到半件。');
    log.error('   ⇒ 等游戏写完；确认无碍后用 --force（这些名字本身永不入选、永不拷贝）。');
    return 2;
  }
  if (inFlight.length > 0) {
    log.log(`⚠ 源目录有在途临时名：${inFlight.join(' / ')} —— --force 放行（它们不入选、不拷）。`);
  }

  // 体验锁：只读判活；--to-appdata 拒绝开始（游戏正握着那份目录），--to-saves 只警告（⛔ 不 kill）。
  const exp = experience();
  if (exp?.active) {
    if (f.toAppdata && !f.force) {
      log.error(`⛔ 用户正在体验（${exp.reason ?? `pid=${exp.pid}`}）⇒ 游戏可能正握着 appdata 的 SAVE 目录。`);
      log.error('   ⇒ 等用户退出后再同步；确认无碍后用 --force（⛔ 本工具不会 kill 任何进程）。');
      return 2;
    }
    log.log(
      `⚠ 用户正在体验（${exp.reason ?? `pid=${exp.pid}`}）⇒ ` +
        `${f.toAppdata ? '--force 放行' : '--to-saves 继续（只写工作树）'}；⛔ 不 kill、不打断。`,
    );
  }

  // ── 计划（只读；放在 --mkdir 之前：结构性拒绝必须零写入）────────────────────────
  const plan = planSync({ srcDir, dstDir, toleranceMs: MTIME_TOLERANCE_MS, force: f.force });
  if (!plan.ok) {
    log.error(`⛔ ${plan.message}`);
    return 2;
  }

  if (dstKind === 'missing' && f.mkdir && !f.dryRun) {
    try {
      fs.mkdirSync(dstDir, { recursive: true });
      log.log(`[saves-sync] 已创建目标目录：${dstDir}`);
    } catch (err) {
      log.error(`⛔ 目标目录建不出来（${dstDir}）：${err?.message ?? err}`);
      return 2;
    }
  }

  printItems(plan, { verbose: f.verbose, dryRun: f.dryRun, log });

  const s = plan.summary;
  if (s.selectedFiles === 0) {
    log.log(
      `⚠ 0 个可同步文件（白名单只有 ${WHITELIST_TEXT}；SAVE980* / SAVE.BAK / RT.BAK / README.md 等一律不同步）。`,
    );
    log.log(`[saves-sync] ${f.dryRun ? 'dry-run 完成' : '完成'}：复制 0 · 相同 0 · 跳过 0 · exit 0`);
    return 0;
  }

  log.log(
    `[saves-sync] 选中 ${s.selectedFiles} 个文件：复制 ${s.toCopy} · 相同 ${s.same} · 跳过 ${s.skipped}` +
      `${f.dryRun ? '（dry-run，未写入）' : ''}`,
  );

  if (f.dryRun) {
    if (s.exitCode === 1) log.log('[saves-sync] 有跳过 / 警告 ⇒ 真跑也是 exit 1（先处理警告，或确认后用 --force）。');
    if (f.toSaves && s.toCopy > 0) {
      log.log('[saves-sync] 真跑会写工作树：写完需**用户显式** `git add saves/…`（⛔ 本工具不 add、不 commit）。');
    }
    return s.exitCode;
  }

  const applied = applyPlan(plan);
  if (!applied.ok) {
    log.error(`⛔ ${applied.message}`);
    return 2;
  }
  for (const r of applied.results) {
    if (r.unstable) log.error(`  ⚠ unstable：${r.name} —— ${r.reason}`);
    if (r.action === 'failed') log.error(`  ⛔ 写失败：${r.name}：${r.error}`);
  }
  log.log(
    `[saves-sync] 完成：复制 ${applied.summary.copied} · 相同 ${applied.summary.same} · 跳过 ${applied.summary.skipped}` +
      `${applied.summary.unstable ? ` · unstable ${applied.summary.unstable}` : ''}` +
      `${applied.summary.failed ? ` · 失败 ${applied.summary.failed}` : ''} · exit ${applied.exitCode}`,
  );
  if (f.toSaves && applied.summary.copied > 0) {
    log.log('[saves-sync] 已写入工作树：需要时由**用户显式** `git add saves/…`（⛔ 本工具不会自动 add，也不会 commit）。');
  }
  return applied.exitCode;
}

const isDirectRun = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isDirectRun) {
  main().then(
    (code) => {
      process.exitCode = code ?? 0;
    },
    (err) => {
      console.error(`ERROR: ${err?.stack ?? err}`);
      process.exitCode = 2;
    },
  );
}
