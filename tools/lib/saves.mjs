/**
 * tools/lib/saves.mjs — **存档同步的判据**（白名单 / 成对性 / mtime 守卫 / 计划 / 落盘）
 *
 * 分层（`tools/README.md` §0）：本文件是**领域模型**（认识"存档 / 槽"），
 * CLI（`tools/saves-sync.mjs`）只做"参数 → 前置裁决 → 打印"。判据只有一份，住在这里。
 *
 * ## 为什么这么严
 * 目标是**用户的存档**：方向反了、9xx 自动档被带进 `saves/`、或"老覆盖新"，
 * 都是**静默的数据损坏**。⇒ 白名单整名锚定（大小写敏感）、mtime 守卫宁可不写、
 * ⛔ **从不删**目标侧任何文件、⛔ 不 import 任何 `tools/*.mjs`（分层守卫）。
 *
 * ## 白名单（唯一入选判据）
 * `/^(?:SAVE\.DAT|RT\.DAT|SAVE[0-9]{2}\.(?:DAT|STH))$/`
 * - `SAVE9xx` 三位自动 / 快速档因"恰好两位"天然落选（不另写否决 —— 那会是死代码）；
 * - `SAVE99` 保留；`SAVE.BAK` / `RT.BAK` / `README.md` / `$$SAVE.DAT` / 小写名全部落选。
 *
 * ## mtime 守卫（逐同名文件，容差 `MTIME_TOLERANCE_MS = 2000`）
 * | 条件 | 判定 | 动作 |
 * |---|---|---|
 * | 目标不存在 | `new` | 复制 |
 * | 字节相同（先比 size） | `same` | **不写、不碰 mtime** |
 * | 源 mtime > 目标 + 2s | `newer` | 复制 + `utimes` 回写源 mtime |
 * | `|Δt| ≤ 2s` 且内容不同 | `ambiguous` | 跳过（`--force` 才覆盖） |
 * | 源 mtime + 2s < 目标 | `older` | 跳过（`--force` 才覆盖） |
 * | 条目不是普通文件 | `blocked` | 跳过（⛔ 不写穿符号链接 / 目录） |
 * | 源是 LFS 指针 | `lfs` | 跳过（⛔ `--force` 也不拷） |
 *
 * ## 成对性
 * 槽入选条件 = **源侧有 `SAVE<NN>.DAT`**：
 * - 源缺 `.STH` ⇒ `incomplete`：默认整槽跳过，`--force` 才只拷 `.DAT`；
 * - 源只有 `.STH` 没有 `.DAT` ⇒ `orphan`：**永不拷**（`--force` 也不）；
 * - 目标缺 `.STH` 不阻止（复制即补齐）。
 *
 * ## 落盘
 * 同目录 `.<name>.sync-<pid>.tmp` → `renameSync`（同目录 ⇒ 同盘）；复制后
 * `utimesSync(dst, 复制前的 src.atime, src.mtime)`；再 re-stat 源，变了 ⇒ `unstable`（exit 1，已拷件保留）。
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';

import { statKind } from './fsx.mjs';

/** 唯一入选判据：整名锚定、大小写敏感。 */
export const SELECT = /^(?:SAVE\.DAT|RT\.DAT|SAVE[0-9]{2}\.(?:DAT|STH))$/;

/** 成对性用：槽号 = `$1`（`00`..`99`，含 `99`）。 */
export const SLOT = /^SAVE([0-9]{2})\.(DAT|STH)$/;

/** mtime 容差：2 s（FAT/exFAT 与 zip 的粒度就是 2 s）。 */
export const MTIME_TOLERANCE_MS = 2000;

/** 在途临时名（引擎写档时先写 `$$*.DAT` 再 `MoveFileA`）。 */
export const IN_FLIGHT_NAMES = ['$$SAVE.DAT', '$$RT.DAT'];

/** 系统级文件（不成对）：脚本键持久化池 / 引擎运行期数据。 */
export const SYSTEM_NAMES = ['SAVE.DAT', 'RT.DAT'];

/** `<--appdata>` → SAVE 目录的相对层（`--appdata` 是 `%AppData%` 这一层，不是存档目录本身）。 */
export const SAVE_SUBPATH = ['Local', 'Eushully', '天結いキャッスルマイスター', 'SAVE'];

/** LFS 指针的头（未 smudge 的存档不是存档）。 */
const LFS_POINTER_HEAD = Buffer.from('version https://git-lfs', 'utf8');
/** "很小"的界：指针文件约一百多字节。 */
const LFS_POINTER_MAX_BYTES = 200;

/** 文件名是否入选（白名单唯一判据）。 */
export function isSelected(name) {
  return typeof name === 'string' && SELECT.test(name);
}

/** `SAVE<NN>.<EXT>` ⇒ `'00'`..`'99'`；其它（含 `SAVE.DAT` / `SAVE980.DAT`）⇒ `null`。 */
export function slotOf(name) {
  const m = typeof name === 'string' ? SLOT.exec(name) : null;
  return m ? m[1] : null;
}

/** `<--appdata>` → `<--appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE`。 */
export function saveDirOfAppdata(appdataDir) {
  return path.join(appdataDir, ...SAVE_SUBPATH);
}

/** 源目录里存在的在途临时名（只读；⛔ 不删、不改）。 */
export function inFlightTempNames(dir) {
  return IN_FLIGHT_NAMES.filter((n) => {
    try {
      return fs.existsSync(path.join(dir, n));
    } catch {
      return false;
    }
  });
}

/* ───────────────────────────── 内部：小工具 ───────────────────────────── */

function readHead(file, n) {
  const fd = fs.openSync(file, 'r');
  try {
    const buf = Buffer.alloc(n);
    const got = fs.readSync(fd, buf, 0, n, 0);
    return buf.subarray(0, got);
  } finally {
    fs.closeSync(fd);
  }
}

function looksLikeLfsPointer(file, size) {
  if (!(size < LFS_POINTER_MAX_BYTES)) return false;
  const head = readHead(file, LFS_POINTER_HEAD.length);
  return head.length === LFS_POINTER_HEAD.length && head.equals(LFS_POINTER_HEAD);
}

/** 字节比较：先比 size，再逐字节比内容（⛔ 不按大小推"空槽 / 有内容"）。 */
function bytesEqual(a, b) {
  const x = fs.readFileSync(a);
  const y = fs.readFileSync(b);
  return x.equals(y);
}

const skip = (base, decision, reason) => ({ ...base, decision, action: 'skip', reason });
const copy = (base, decision, reason) => ({ ...base, decision, action: 'copy', reason });

/* ───────────────────────────── 判决：一个同名条目 ───────────────────────────── */

/**
 * 判决一个**候选**文件（源条目已确认入选；目标/源的安全与 mtime 判据都在这里）。
 * @returns {{name:string, slot:string|null, srcPath:string, dstPath:string,
 *            decision:string, action:'copy'|'skip', reason:string,
 *            srcStat?:fs.Stats, dstStat?:fs.Stats|null}}
 */
function classifyFile({ name, slot, srcDir, dstDir, toleranceMs, force }) {
  const base = { name, slot, srcPath: path.join(srcDir, name), dstPath: path.join(dstDir, name) };

  let srcStat;
  try {
    srcStat = fs.lstatSync(base.srcPath);
  } catch (err) {
    return skip(base, 'blocked', `源条目读不出来：${err?.message ?? err}`);
  }
  if (srcStat.isSymbolicLink() || !srcStat.isFile()) {
    return skip(base, 'blocked', '源条目不是普通文件（符号链接 / 目录）⇒ 不写');
  }

  try {
    if (looksLikeLfsPointer(base.srcPath, srcStat.size)) {
      return skip(base, 'lfs', `源是 LFS 指针（内容以 ${LFS_POINTER_HEAD.toString()} 开头且很小）⇒ 不当作存档拷`);
    }
  } catch (err) {
    return skip(base, 'blocked', `源条目读不出来：${err?.message ?? err}`);
  }

  let dstStat = null;
  try {
    dstStat = fs.lstatSync(base.dstPath, { throwIfNoEntry: false }) ?? null;
  } catch (err) {
    return skip(base, 'blocked', `目标条目读不出来：${err?.message ?? err}`);
  }
  if (dstStat && (dstStat.isSymbolicLink() || !dstStat.isFile())) {
    return skip(base, 'blocked', '目标条目不是普通文件（符号链接 / 目录）⇒ 不写穿');
  }
  if (!dstStat) {
    return { ...copy(base, 'new', '目标不存在 ⇒ 复制'), srcStat, dstStat: null };
  }

  let same;
  try {
    same = srcStat.size === dstStat.size && bytesEqual(base.srcPath, base.dstPath);
  } catch (err) {
    return skip(base, 'blocked', `内容比较失败：${err?.message ?? err}`);
  }
  if (same) {
    return { ...skip(base, 'same', '字节相同 ⇒ 不写、不碰 mtime'), srcStat, dstStat };
  }

  const delta = srcStat.mtimeMs - dstStat.mtimeMs;
  const seconds = (Math.abs(delta) / 1000).toFixed(2);
  if (delta > toleranceMs) {
    return { ...copy(base, 'newer', `源更新 ${seconds}s ⇒ 复制并回写源 mtime`), srcStat, dstStat };
  }
  if (delta < -toleranceMs) {
    return force
      ? { ...copy(base, 'forced-older', `源比目标旧 ${seconds}s，--force 覆盖`), srcStat, dstStat }
      : { ...skip(base, 'older', `源比目标旧 ${seconds}s ⇒ 老覆盖新，跳过（--force 才覆盖）`), srcStat, dstStat };
  }
  return force
    ? { ...copy(base, 'forced-ambiguous', `|Δt|=${seconds}s ≤ 容差且内容不同，--force 覆盖`), srcStat, dstStat }
    : { ...skip(base, 'ambiguous', `|Δt|=${seconds}s ≤ 容差且内容不同 ⇒ 无法判序（--force 才覆盖）`), srcStat, dstStat };
}

/* ───────────────────────────── 计划（只读） ───────────────────────────── */

function summarize(items, { srcDir, dstDir, toleranceMs, force, selectedFiles }) {
  const toCopy = items.filter((i) => i.action === 'copy');
  const same = items.filter((i) => i.decision === 'same');
  const skipped = items.filter((i) => i.action === 'skip' && i.decision !== 'same');
  return {
    srcDir,
    dstDir,
    toleranceMs,
    force,
    selectedFiles,
    items: items.length,
    toCopy: toCopy.length,
    same: same.length,
    skipped: skipped.length,
    warnings: skipped.map((i) => `[${i.decision}] ${i.name}: ${i.reason}`),
    exitCode: skipped.length > 0 ? 1 : 0,
  };
}

/**
 * **只读**：算同步计划（⛔ 不建目录、不写 temp、不 utimes）。
 *
 * 结构性问题（源不是目录 / 目标存在但不是目录）返回 `{ok:false, code, message}`；
 * 其余一切都进 `items` + `summary`。`summary.exitCode` 就是这次同步的"判决退出码"
 * （`--dry-run` 与真跑的**决策类**退出码一致；真跑额外的 I/O 失败由 `applyPlan` 补）。
 *
 * @param {{srcDir:string, dstDir:string, toleranceMs?:number, force?:boolean}} opts
 */
export function planSync({ srcDir, dstDir, toleranceMs = MTIME_TOLERANCE_MS, force = false } = {}) {
  if (statKind(srcDir) !== 'dir') {
    return { ok: false, code: 'src-not-dir', message: `源目录不是目录：${srcDir}` };
  }
  const dstKind = statKind(dstDir);
  if (dstKind !== 'missing' && dstKind !== 'dir') {
    return { ok: false, code: 'dst-not-dir', message: `目标存在但不是目录：${dstDir}` };
  }

  let names;
  try {
    names = fs.readdirSync(srcDir);
  } catch (err) {
    return { ok: false, code: 'src-unreadable', message: `源目录读不出来（${srcDir}）：${err?.message ?? err}` };
  }

  const selected = names.filter(isSelected).sort();
  const present = new Set(selected);

  /** 槽 → { dat, sth }（只收源侧入选的名字） */
  const slots = new Map();
  for (const name of selected) {
    const slot = slotOf(name);
    if (slot === null) continue;
    if (!slots.has(slot)) slots.set(slot, { dat: null, sth: null });
    if (name.endsWith('.DAT')) slots.get(slot).dat = name;
    else slots.get(slot).sth = name;
  }

  const items = [];
  const opts = { srcDir, dstDir, toleranceMs, force };

  // ① 系统级文件（SAVE.DAT / RT.DAT）：固定顺序，不成对。
  for (const name of SYSTEM_NAMES) {
    if (present.has(name)) items.push(classifyFile({ name, slot: null, ...opts }));
  }

  // ② 槽：按槽号升序，DAT 在 STH 前。
  for (const slot of [...slots.keys()].sort((a, b) => Number(a) - Number(b))) {
    const { dat, sth } = slots.get(slot);
    if (!dat) {
      // 只有 .STH 没有 .DAT ⇒ 永不拷（--force 也不）。
      const orphan = classifyFile({ name: sth, slot, ...opts });
      items.push({ ...orphan, decision: 'orphan', action: 'skip', reason: '源只有 .STH、没有同名 .DAT ⇒ 永不拷贝（--force 也不）' });
      continue;
    }
    const datItem = classifyFile({ name: dat, slot, ...opts });
    if (!sth) {
      // 成对缺 .STH：默认整槽跳过；--force 才只拷 .DAT（LFS / blocked 不受 --force 影响）。
      if (datItem.decision === 'lfs' || datItem.decision === 'blocked') {
        items.push(datItem);
      } else if (!force) {
        items.push({ ...datItem, decision: 'incomplete', action: 'skip', reason: '源缺同名 .STH ⇒ 整槽跳过（成对复制；--force 才只拷 .DAT）' });
      } else if (datItem.decision === 'same') {
        items.push(datItem);
      } else {
        items.push({ ...datItem, decision: 'forced-incomplete', action: 'copy', reason: '源缺同名 .STH，--force 只拷 .DAT' });
      }
      continue;
    }
    items.push(datItem);
    items.push(classifyFile({ name: sth, slot, ...opts }));
  }

  const summary = summarize(items, { srcDir, dstDir, toleranceMs, force, selectedFiles: selected.length });
  return { ok: true, srcDir, dstDir, toleranceMs, force, items, summary };
}

/* ───────────────────────────── 落盘 ───────────────────────────── */

/**
 * 落盘：复制 `action === 'copy'` 的条目（同目录 temp + rename + utimes）。
 * - 只写 plan 明确要复制的文件；`same` / 跳过的条目一个字节都不碰；
 * - 目标目录已由 CLI 的前置（`--mkdir`）把过关；这里 `mkdirSync(recursive)` 只是幂等兜底；
 * - 复制后 re-stat 源，`size` / `mtime` 变了 ⇒ `unstable`（exit 1，⛔ **不删**已拷件）。
 *
 * @returns {{ok:true, results:object[], summary:object, exitCode:0|1}}
 */
export function applyPlan(plan) {
  if (!plan || plan.ok !== true) {
    return {
      ok: false,
      code: plan?.code ?? 'invalid-plan',
      message: plan?.message ?? '不是一份有效的同步计划',
      results: [],
      summary: plan?.summary ?? null,
      exitCode: 2,
    };
  }

  const { dstDir } = plan;
  const results = [];
  try {
    fs.mkdirSync(dstDir, { recursive: true });
  } catch (err) {
    return {
      ok: false,
      code: 'dst-unwritable',
      message: `目标目录建不出来（${dstDir}）：${err?.message ?? err}`,
      results: [],
      summary: plan.summary,
      exitCode: 2,
    };
  }

  let copied = 0;
  let unstable = 0;
  let failed = 0;

  for (const item of plan.items) {
    if (item.action !== 'copy') {
      results.push({ name: item.name, decision: item.decision, action: 'skipped', reason: item.reason });
      continue;
    }
    const tmp = path.join(dstDir, `.${item.name}.sync-${process.pid}.tmp`);
    try {
      fs.copyFileSync(item.srcPath, tmp);
      fs.renameSync(tmp, item.dstPath);
      // 用**复制前**的 stat 回写 mtime（下次比较才有意义）。
      fs.utimesSync(item.dstPath, item.srcStat.atime, item.srcStat.mtime);
      const after = fs.statSync(item.srcPath);
      const changed =
        after.size !== item.srcStat.size || Math.abs(after.mtimeMs - item.srcStat.mtimeMs) > 1;
      if (changed) {
        unstable += 1;
        results.push({
          name: item.name,
          decision: item.decision,
          action: 'copied',
          unstable: true,
          reason: '复制后源发生变化（unstable）⇒ 已拷件保留、请复查',
        });
      } else {
        copied += 1;
        results.push({ name: item.name, decision: item.decision, action: 'copied' });
      }
    } catch (err) {
      failed += 1;
      results.push({ name: item.name, decision: item.decision, action: 'failed', error: err?.message ?? String(err) });
    } finally {
      try {
        fs.rmSync(tmp, { force: true });
      } catch {
        /* temp 清不掉也只是残留；不掩盖真实结果 */
      }
    }
  }

  const exitCode = failed > 0 || unstable > 0 || plan.summary.exitCode === 1 ? 1 : 0;
  return {
    ok: true,
    results,
    summary: { ...plan.summary, copied, unstable, failed, exitCode },
    exitCode,
  };
}
