/** @env pure @kind safety @why 方向反了 / 9xx 自动档被带进 saves / 老覆盖新 ⇒ 用户存档被静默破坏 */
/**
 * tools/test/saves-sync.test.mjs — `tools/saves-sync.mjs` + `tools/lib/saves.mjs` 的**安全守卫**
 *
 * ★ 钉住的是"用户的存档不会被这个工具静默破坏"的 14 条判据（`saves/README.md` / `.tmp/saves-sync/analysis.md` §4）：
 *   方向互斥 · 白名单 · 只落选中项 · mtime 回写 · 幂等 · older/ambiguous/force · same ·
 *   dry-run 零写入 · 成对性 · 目标缺目录 / `--mkdir` · 层级 / 在途名 · 不删目标侧多余 · 符号链接。
 *
 * ★ **全部在 `os.tmpdir()` 的临时目录里**：⛔ 绝不读写真实的 `saves/` 与 `.appdata/`；
 *   体验锁用注入的 `experience`（⛔ 不依赖机器上有没有人正在玩）。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';

import { main } from '../saves-sync.mjs';
import {
  MTIME_TOLERANCE_MS,
  SELECT,
  SLOT,
  inFlightTempNames,
  isSelected,
  slotOf,
} from '../lib/saves.mjs';

/** `<--appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE` 的相对段（只此一份） */
const SAVE_REL = ['Local', 'Eushully', '天結いキャッスルマイスター', 'SAVE'];
const appdataSave = (root) => path.join(root, ...SAVE_REL);

/** 固定基准时刻（2026-01-01T00:00:00Z）：避开"当前时间"与容差边界 */
const T0 = Date.UTC(2026, 0, 1, 0, 0, 0);

function tmpRoot(t) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'amayui-saves-sync-test-'));
  assert.ok(dir.startsWith(os.tmpdir()), `测试根必须在 os.tmpdir() 下：${dir}`);
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  return dir;
}

function writeFile(file, content, mtimeMs = T0) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, content);
  fs.utimesSync(file, new Date(mtimeMs), new Date(mtimeMs));
  return file;
}

const bytes = (file) => fs.readFileSync(file).toString('hex');

/** 逐文件快照：字节 + mtime（不碰 atime；目录只记存在） */
function snapshot(dir) {
  const out = {};
  if (!fs.existsSync(dir)) return out;
  const walk = (d, rel) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory()) {
        out[`${r}/`] = 'dir';
        walk(p, r);
      } else if (e.isSymbolicLink()) {
        out[r] = { symlink: fs.readlinkSync(p) };
      } else if (e.isFile()) {
        const st = fs.lstatSync(p);
        out[r] = { hex: bytes(p), mtimeMs: st.mtimeMs };
      } else {
        out[r] = 'other';
      }
    }
  };
  walk(dir, '');
  return out;
}

function quietLog() {
  const lines = [];
  return {
    lines,
    log: (...a) => lines.push(a.join(' ')),
    error: (...a) => lines.push(a.join(' ')),
  };
}

/** 注入"没有体验实例"（⛔ 不依赖机器状态） */
const NO_EXPERIENCE = () => ({ active: false, pid: null, reason: '测试注入：无体验实例' });
const WITH_EXPERIENCE = () => ({ active: true, pid: 4242, reason: '测试注入：用户正在体验（pid=4242）' });

async function run(argv, { log = quietLog(), experience = NO_EXPERIENCE } = {}) {
  return { code: await main(argv, { log, experience }), log };
}

const ROOT_FLAGS = (appdata, saves) => ['--appdata', appdata, '--saves', saves];

/* ===================================================================================== */
/* T1 方向互斥                                                                           */
/* ===================================================================================== */

test('T1 方向必须显式：都不给 / 同时给 ⇒ exit 2，两目录逐字节逐 mtime 不变', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(saves, { recursive: true });
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(saves, 'SAVE00.DAT'), 'SRC', T0);
  writeFile(path.join(target, 'SAVE00.DAT'), 'DST', T0 + 60000);
  const before = { saves: snapshot(saves), appdata: snapshot(appdata) };

  assert.equal((await run([])).code, 2, '没有方向必须 exit 2');
  assert.equal(
    (await run(['--to-appdata', '--to-saves', ...ROOT_FLAGS(appdata, saves)])).code,
    2,
    '两个方向同给必须 exit 2',
  );
  assert.deepEqual({ saves: snapshot(saves), appdata: snapshot(appdata) }, before, '被拒绝时零写入');
});

/* ===================================================================================== */
/* T2 白名单                                                                             */
/* ===================================================================================== */

test('T2 白名单整名锚定（大小写敏感）：正例全真，9xx 三位 / BAK / README / 在途名 / 小写全假', () => {
  const positives = ['SAVE.DAT', 'RT.DAT', 'SAVE00.DAT', 'SAVE00.STH', 'SAVE09.STH', 'SAVE99.DAT', 'SAVE99.STH'];
  for (const n of positives) assert.equal(isSelected(n), true, `应入选：${n}`);

  const negatives = [
    'SAVE980.DAT',
    'SAVE980.STH',
    'SAVE099.DAT',
    'SAVE100.DAT',
    'SAVE0.DAT',
    'SAVE.BAK',
    'RT.BAK',
    'README.md',
    '.DS_Store',
    'SAVE00.DAT.bak',
    'SAVE00.DAT ',
    'XSAVE00.DAT',
    'save00.dat',
    'SAVE00.sth',
    '$$SAVE.DAT',
    '.SAVE00.DAT.sync-123.tmp',
  ];
  for (const n of negatives) assert.equal(isSelected(n), false, `不应入选：${JSON.stringify(n)}`);

  assert.equal(slotOf('SAVE00.DAT'), '00');
  assert.equal(slotOf('SAVE99.STH'), '99');
  assert.equal(slotOf('SAVE.DAT'), null);
  assert.equal(slotOf('SAVE980.DAT'), null);
  assert.ok(SELECT instanceof RegExp && SLOT instanceof RegExp);
  assert.equal(MTIME_TOLERANCE_MS, 2000);
});

/* ===================================================================================== */
/* T3 复制                                                                               */
/* ===================================================================================== */

test('T3 --to-appdata 只落选中项，目标无多余文件，exit 0', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });

  const put = {
    'SAVE.DAT': 'system-save',
    'RT.DAT': 'runtime',
    'SAVE00.DAT': 'slot0-dat',
    'SAVE00.STH': 'slot0-sth',
    'SAVE01.DAT': 'slot1-dat',
    'SAVE01.STH': 'slot1-sth',
  };
  let i = 0;
  for (const [name, text] of Object.entries(put)) writeFile(path.join(saves, name), text, T0 + i++ * 60000);
  writeFile(path.join(saves, 'README.md'), 'not a save', T0);
  writeFile(path.join(saves, 'SAVE.BAK'), 'backup', T0);
  writeFile(path.join(saves, 'SAVE980.DAT'), 'auto-save', T0);
  writeFile(path.join(saves, 'save02.dat'), 'lowercase', T0);

  const { code, log } = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(code, 0);
  assert.deepEqual(fs.readdirSync(target).sort(), Object.keys(put).sort(), '目标只有白名单内文件');
  for (const [name, text] of Object.entries(put)) {
    assert.equal(fs.readFileSync(path.join(target, name), 'utf8'), text, `${name} 内容应等于源`);
  }
  assert.match(log.lines.join('\n'), /选中 6 个文件/);
});

/* ===================================================================================== */
/* T4 utimes                                                                             */
/* ===================================================================================== */

test('T4 复制后回写源 mtime（≤1 ms），源 mtime 不被改', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  const src = writeFile(path.join(saves, 'SAVE00.DAT'), 'content', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'thumb', T0);
  const srcBefore = fs.statSync(src);

  const { code } = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(code, 0);
  const dstStat = fs.statSync(path.join(target, 'SAVE00.DAT'));
  assert.ok(
    Math.abs(dstStat.mtimeMs - srcBefore.mtimeMs) <= 1,
    `目标 mtime 应回写为源的：src=${srcBefore.mtimeMs} dst=${dstStat.mtimeMs}`,
  );
  assert.equal(fs.statSync(src).mtimeMs, srcBefore.mtimeMs, '源 mtime 不应被本工具改动');
});

/* ===================================================================================== */
/* T5 幂等                                                                               */
/* ===================================================================================== */

test('T5 幂等：第二次跑全 same、exit 0、目标 mtime 不变、无 temp 残留', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(saves, 'SAVE.DAT'), 'sys', T0);
  writeFile(path.join(saves, 'RT.DAT'), 'rt', T0 + 1);
  writeFile(path.join(saves, 'SAVE00.DAT'), 'dat', T0 + 2);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0 + 3);

  assert.equal((await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)])).code, 0);
  const afterFirst = snapshot(target);
  const second = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(second.code, 0);
  assert.match(second.log.lines.join('\n'), /复制 0 · 相同 4 · 跳过 0/);
  assert.deepEqual(snapshot(target), afterFirst, '第二次不应改动任何字节 / mtime');
  assert.deepEqual(
    fs.readdirSync(target).filter((n) => n.includes('.sync-')),
    [],
    '不应残留 temp',
  );
});

/* ===================================================================================== */
/* T6 older / --force                                                                    */
/* ===================================================================================== */

test('T6 源旧 60 s 且内容不同 ⇒ exit 1、目标不变；--force ⇒ exit 0、字节与 mtime == 源', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(saves, 'SAVE00.DAT'), 'SOURCE-OLD', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0);
  const dst = writeFile(path.join(target, 'SAVE00.DAT'), 'TARGET-NEW', T0 + 60000);
  const dstBefore = fs.statSync(dst);

  const blocked = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(blocked.code, 1);
  assert.match(blocked.log.lines.join('\n'), /older/, '警告里应点名 older');
  assert.equal(bytes(dst), Buffer.from('TARGET-NEW').toString('hex'), '目标字节不变');
  assert.equal(fs.statSync(dst).mtimeMs, dstBefore.mtimeMs, '目标 mtime 不变');

  const forced = await run(['--to-appdata', '--force', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(forced.code, 0);
  assert.equal(bytes(dst), Buffer.from('SOURCE-OLD').toString('hex'), '--force 后字节 == 源');
  assert.ok(Math.abs(fs.statSync(dst).mtimeMs - T0) <= 1, '--force 后 mtime == 源');
});

/* ===================================================================================== */
/* T7 容差边界                                                                           */
/* ===================================================================================== */

test('T7 容差边界：Δt≈1 s 内容不同 ⇒ ambiguous；Δt≈3 s ⇒ older；两种都要 --force 才写', async (t) => {
  const root = tmpRoot(t);
  const makeCase = (label, dstMtime) => {
    const saves = path.join(root, `${label}-saves`);
    const appdata = path.join(root, `${label}-appdata`);
    const target = appdataSave(appdata);
    fs.mkdirSync(target, { recursive: true });
    writeFile(path.join(saves, 'SAVE00.DAT'), 'SOURCE', T0);
    writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0);
    writeFile(path.join(target, 'SAVE00.DAT'), 'TARGET', dstMtime);
    return { saves, appdata, target };
  };

  const ambiguous = makeCase('ambiguous', T0 - 1000); // Δt = +1000 ms ⇒ |Δt| ≤ 2000
  const aBlocked = await run(['--to-appdata', ...ROOT_FLAGS(ambiguous.appdata, ambiguous.saves)]);
  assert.equal(aBlocked.code, 1);
  assert.match(aBlocked.log.lines.join('\n'), /ambiguous/);
  assert.equal(fs.readFileSync(path.join(ambiguous.target, 'SAVE00.DAT'), 'utf8'), 'TARGET', 'ambiguous 不写');
  assert.equal(
    (await run(['--to-appdata', '--force', ...ROOT_FLAGS(ambiguous.appdata, ambiguous.saves)])).code,
    0,
    'ambiguous 用 --force 才写',
  );
  assert.equal(fs.readFileSync(path.join(ambiguous.target, 'SAVE00.DAT'), 'utf8'), 'SOURCE');

  const older = makeCase('older', T0 + 3000); // Δt = -3000 ms ⇒ older
  const oBlocked = await run(['--to-appdata', ...ROOT_FLAGS(older.appdata, older.saves)]);
  assert.equal(oBlocked.code, 1);
  assert.match(oBlocked.log.lines.join('\n'), /older/);
  assert.equal(fs.readFileSync(path.join(older.target, 'SAVE00.DAT'), 'utf8'), 'TARGET', 'older 不写');
  assert.equal(
    (await run(['--to-appdata', '--force', ...ROOT_FLAGS(older.appdata, older.saves)])).code,
    0,
    'older 用 --force 才写',
  );
  assert.equal(fs.readFileSync(path.join(older.target, 'SAVE00.DAT'), 'utf8'), 'SOURCE');
});

/* ===================================================================================== */
/* T8 same                                                                               */
/* ===================================================================================== */

test('T8 内容相同但源 mtime 旧 ⇒ same、exit 0、目标 mtime 不被碰', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(saves, 'SAVE00.DAT'), 'SAME', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'SAME-STH', T0);
  const dstDat = writeFile(path.join(target, 'SAVE00.DAT'), 'SAME', T0 + 60000);
  const dstSth = writeFile(path.join(target, 'SAVE00.STH'), 'SAME-STH', T0 + 60000);
  const before = { dat: fs.statSync(dstDat).mtimeMs, sth: fs.statSync(dstSth).mtimeMs };

  const { code, log } = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(code, 0);
  assert.match(log.lines.join('\n'), /相同 2/);
  assert.equal(fs.statSync(dstDat).mtimeMs, before.dat, '内容相同 ⇒ 不碰目标 mtime');
  assert.equal(fs.statSync(dstSth).mtimeMs, before.sth, '内容相同 ⇒ 不碰目标 mtime');
});

/* ===================================================================================== */
/* T9 dry-run                                                                            */
/* ===================================================================================== */

test('T9 --dry-run：零写入；older 场景 exit 1 与真跑一致；--mkdir 也不建目录', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(saves, 'SAVE00.DAT'), 'SOURCE', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0);
  const dst = writeFile(path.join(target, 'SAVE00.DAT'), 'TARGET', T0 + 60000);
  const before = snapshot(target);

  const dry = await run(['--to-appdata', '--dry-run', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(dry.code, 1, 'older 场景 dry-run 也 exit 1（退出码与真跑一致）');
  assert.deepEqual(snapshot(target), before, 'dry-run 零写入');
  assert.equal(fs.statSync(dst).mtimeMs, before['SAVE00.DAT'].mtimeMs);

  // --mkdir + 目标缺失：dry-run 不建目录，退出码仍是"真跑会成功"的 0
  const emptyAppdata = path.join(root, 'empty-appdata');
  fs.mkdirSync(emptyAppdata, { recursive: true });
  const missing = appdataSave(emptyAppdata);
  const dryMkdir = await run(['--to-appdata', '--dry-run', '--mkdir', ...ROOT_FLAGS(emptyAppdata, saves)]);
  assert.equal(dryMkdir.code, 0);
  assert.equal(fs.existsSync(missing), false, 'dry-run + --mkdir 也不创建目录');
});

/* ===================================================================================== */
/* T10 成对                                                                              */
/* ===================================================================================== */

test('T10 成对：仅 DAT ⇒ 默认不落、--force 才只落 DAT；仅 STH ⇒ --force 也不落', async (t) => {
  const root = tmpRoot(t);
  // a) 仅有 SAVE05.DAT
  const savesA = path.join(root, 'a-saves');
  const appdataA = path.join(root, 'a-appdata');
  const targetA = appdataSave(appdataA);
  fs.mkdirSync(targetA, { recursive: true });
  writeFile(path.join(savesA, 'SAVE05.DAT'), 'only-dat', T0);
  const a = await run(['--to-appdata', ...ROOT_FLAGS(appdataA, savesA)]);
  assert.equal(a.code, 1, '缺 .STH 默认整槽跳过 ⇒ exit 1');
  assert.equal(fs.existsSync(path.join(targetA, 'SAVE05.DAT')), false, '默认不落盘');
  const aForced = await run(['--to-appdata', '--force', ...ROOT_FLAGS(appdataA, savesA)]);
  assert.equal(aForced.code, 0);
  assert.deepEqual(fs.readdirSync(targetA), ['SAVE05.DAT'], '--force 才只拷 DAT');

  // b) 仅有 SAVE06.STH
  const savesB = path.join(root, 'b-saves');
  const appdataB = path.join(root, 'b-appdata');
  const targetB = appdataSave(appdataB);
  fs.mkdirSync(targetB, { recursive: true });
  writeFile(path.join(savesB, 'SAVE06.STH'), 'only-sth', T0);
  const b = await run(['--to-appdata', ...ROOT_FLAGS(appdataB, savesB)]);
  assert.equal(b.code, 1, '只有 STH ⇒ exit 1');
  assert.deepEqual(fs.readdirSync(targetB), []);
  const bForced = await run(['--to-appdata', '--force', ...ROOT_FLAGS(appdataB, savesB)]);
  assert.equal(bForced.code, 1, '只有 STH ⇒ --force 也 exit 1');
  assert.deepEqual(fs.readdirSync(targetB), [], '只有 STH ⇒ 永不拷');
});

/* ===================================================================================== */
/* T11 目标缺目录 / --mkdir                                                              */
/* ===================================================================================== */

test('T11 目标 SAVE 目录缺失：无 --mkdir ⇒ exit 2 且不创建；--mkdir ⇒ exit 0 且嵌套路径精确', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  fs.mkdirSync(appdata, { recursive: true });
  writeFile(path.join(saves, 'SAVE00.DAT'), 'dat', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0);
  const target = appdataSave(appdata);
  assert.equal(fs.existsSync(target), false);

  assert.equal((await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)])).code, 2);
  assert.equal(fs.existsSync(target), false, '无 --mkdir 不创建目标目录');

  assert.equal((await run(['--to-appdata', '--mkdir', ...ROOT_FLAGS(appdata, saves)])).code, 0);
  assert.equal(fs.existsSync(path.join(target, 'SAVE00.DAT')), true, '嵌套路径必须精确');
  assert.equal(fs.existsSync(path.join(target, 'SAVE00.STH')), true);
  assert.deepEqual(fs.readdirSync(appdata), ['Local'], 'appdata 根下只多了 Local');
});

/* ===================================================================================== */
/* T12 层级 / 在途名                                                                     */
/* ===================================================================================== */

test('T12 前置：--appdata 指到 SAVE 目录本身 ⇒ exit 2 + 命中"复制错一层"；在途名 / 体验锁 ACTIVE 也拒绝；反向只警告', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  writeFile(path.join(saves, 'SAVE00.DAT'), 'dat', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0);

  // a) --appdata 指到 SAVE 目录本身（有 SAVE.DAT、无 Local/）
  const fakeAppdata = path.join(root, 'fake-appdata');
  fs.mkdirSync(fakeAppdata, { recursive: true });
  writeFile(path.join(fakeAppdata, 'SAVE.DAT'), 'looks-like-save-dir', T0);
  const wrongLevel = await run(['--to-appdata', ...ROOT_FLAGS(fakeAppdata, saves)]);
  assert.equal(wrongLevel.code, 2);
  assert.match(wrongLevel.log.lines.join('\n'), /复制错一层/, '必须命中 saves/README.md 的层级坑提示');
  assert.equal(fs.existsSync(path.join(fakeAppdata, 'Local')), false, '拒绝时零写入');

  // b) 源目录有在途名 $$SAVE.DAT
  const savesInFlight = path.join(root, 'in-flight-saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(savesInFlight, 'SAVE00.DAT'), 'dat', T0);
  writeFile(path.join(savesInFlight, 'SAVE00.STH'), 'sth', T0);
  writeFile(path.join(savesInFlight, '$$SAVE.DAT'), 'in-flight', T0);
  assert.deepEqual(inFlightTempNames(savesInFlight), ['$$SAVE.DAT']);

  const blocked = await run(['--to-appdata', ...ROOT_FLAGS(appdata, savesInFlight)]);
  assert.equal(blocked.code, 2);
  assert.deepEqual(fs.readdirSync(target), [], '拒绝时零写入');

  const forced = await run(['--to-appdata', '--force', ...ROOT_FLAGS(appdata, savesInFlight)]);
  assert.equal(forced.code, 0);
  assert.deepEqual(fs.readdirSync(target).sort(), ['SAVE00.DAT', 'SAVE00.STH'], '在途名本身永不入选');

  // c) 体验锁 ACTIVE + --to-appdata ⇒ exit 2（--force 才放行；⛔ 不 kill）
  const appdataLock = path.join(root, 'lock-appdata');
  const targetLock = appdataSave(appdataLock);
  fs.mkdirSync(targetLock, { recursive: true });
  const locked = await run(['--to-appdata', ...ROOT_FLAGS(appdataLock, saves)], { experience: WITH_EXPERIENCE });
  assert.equal(locked.code, 2, '体验锁 ACTIVE 且 --to-appdata ⇒ 拒绝开始');
  assert.deepEqual(fs.readdirSync(targetLock), [], '拒绝时零写入');
  const lockedForced = await run(['--to-appdata', '--force', ...ROOT_FLAGS(appdataLock, saves)], {
    experience: WITH_EXPERIENCE,
  });
  assert.equal(lockedForced.code, 0, '体验锁可用 --force 放行（⛔ 不 kill）');

  // d) 体验锁 ACTIVE + --to-saves ⇒ 只警告、照常写（同时覆盖反向）
  const reverseAppdata = path.join(root, 'reverse-appdata');
  const reverseSaves = path.join(root, 'reverse-saves');
  fs.mkdirSync(reverseSaves, { recursive: true });
  writeFile(path.join(appdataSave(reverseAppdata), 'SAVE07.DAT'), 'reverse-dat', T0);
  writeFile(path.join(appdataSave(reverseAppdata), 'SAVE07.STH'), 'reverse-sth', T0);
  const reverse = await run(['--to-saves', ...ROOT_FLAGS(reverseAppdata, reverseSaves)], {
    experience: WITH_EXPERIENCE,
  });
  assert.equal(reverse.code, 0, '--to-saves 遇体验锁只警告，不拒绝（⛔ 不 kill）');
  assert.equal(fs.readFileSync(path.join(reverseSaves, 'SAVE07.DAT'), 'utf8'), 'reverse-dat', '反向应真的写进工作树');
  assert.match(reverse.log.lines.join('\n'), /git add/, '--to-saves 必须提示由用户显式 git add');
});

/* ===================================================================================== */
/* T13 目标多余不删                                                                      */
/* ===================================================================================== */

test('T13 目标侧多出的 SAVE980.DAT / SAVE.BAK 跑完仍在；空源目录 ⇒ exit 0 + "0 个可同步"', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  writeFile(path.join(saves, 'SAVE00.DAT'), 'dat', T0);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0);
  const auto = writeFile(path.join(target, 'SAVE980.DAT'), 'AUTO', T0 + 5000);
  const bak = writeFile(path.join(target, 'SAVE.BAK'), 'BAK', T0 + 5000);
  const autoBefore = snapshot(target);

  const { code } = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(code, 0);
  assert.equal(bytes(auto), Buffer.from('AUTO').toString('hex'), 'SAVE980.DAT 不被删 / 不被改');
  assert.equal(bytes(bak), Buffer.from('BAK').toString('hex'), 'SAVE.BAK 不被删 / 不被改');
  assert.equal(fs.statSync(auto).mtimeMs, autoBefore['SAVE980.DAT'].mtimeMs);

  // 空源目录
  const emptySaves = path.join(root, 'empty-saves');
  const appdata2 = path.join(root, 'appdata2');
  const target2 = appdataSave(appdata2);
  fs.mkdirSync(emptySaves, { recursive: true });
  fs.mkdirSync(target2, { recursive: true });
  const emptyRun = await run(['--to-appdata', ...ROOT_FLAGS(appdata2, emptySaves)]);
  assert.equal(emptyRun.code, 0);
  assert.match(emptyRun.log.lines.join('\n'), /0 个可同步文件/);
});

/* ===================================================================================== */
/* T14 符号链接                                                                          */
/* ===================================================================================== */

test('T14 符号链接：源链接跳过（不拷）；目标是链接时拒绝写穿、链接目标字节不变', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  const outside = path.join(root, 'outside');
  const realTarget = writeFile(path.join(outside, 'REAL.DAT'), 'REAL-BYTES', T0);

  const link = (src, dst) => {
    try {
      fs.symlinkSync(src, dst);
      return true;
    } catch {
      return false;
    }
  };
  if (!link(realTarget, path.join(target, 'SAVE00.DAT'))) {
    return t.skip('本平台无权限建符号链接（win32 需要开发者模式 / 特权）');
  }
  writeFile(path.join(saves, 'SAVE00.DAT'), 'SOURCE', T0 + 60000);
  writeFile(path.join(saves, 'SAVE00.STH'), 'sth', T0 + 60000);

  const dstLink = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(dstLink.code, 1, '目标是链接 ⇒ 跳过 + exit 1');
  assert.match(dstLink.log.lines.join('\n'), /blocked/);
  assert.equal(bytes(realTarget), Buffer.from('REAL-BYTES').toString('hex'), '链接目标未被写穿');
  assert.ok(fs.lstatSync(path.join(target, 'SAVE00.DAT')).isSymbolicLink(), '链接本身仍在');

  // 源是链接 ⇒ 跳过（不拷），但同槽的 .STH 仍可补齐；使用新的目标目录
  const appdata2 = path.join(root, 'appdata2');
  const target2 = appdataSave(appdata2);
  fs.mkdirSync(target2, { recursive: true });
  writeFile(path.join(saves, 'SAVE01.STH'), 'sth1', T0 + 60000);
  if (!link(realTarget, path.join(saves, 'SAVE01.DAT'))) {
    return t.skip('本平台无权限建符号链接（win32 需要开发者模式 / 特权）');
  }
  const srcLink = await run(['--to-appdata', ...ROOT_FLAGS(appdata2, saves)]);
  assert.equal(srcLink.code, 1, '源链接 ⇒ 跳过 + exit 1');
  assert.equal(fs.existsSync(path.join(target2, 'SAVE01.DAT')), false, '源链接不被复制');
  assert.equal(fs.existsSync(path.join(target2, 'SAVE01.STH')), true, '同槽 STH 仍补齐');
});

/* ===================================================================================== */
/* T15 LFS 指针（分析 §4 的 14 条之外补一条：ruling 7 的"不把它当存档拷"否则无守卫）          */
/* ===================================================================================== */

test('T15 LFS 指针：警告 + exit 1、不把它当存档拷（--force 也不）', async (t) => {
  const root = tmpRoot(t);
  const saves = path.join(root, 'saves');
  const appdata = path.join(root, 'appdata');
  const target = appdataSave(appdata);
  fs.mkdirSync(target, { recursive: true });
  const pointer = 'version https://git-lfs.github.com/spec/v1\noid sha256:0123456789abcdef\nsize 12345\n';
  assert.ok(Buffer.byteLength(pointer) < 200, '指针必须"很小"才会被识别');
  writeFile(path.join(saves, 'SAVE03.DAT'), pointer, T0);
  writeFile(path.join(saves, 'SAVE03.STH'), 'real-thumb', T0);

  const first = await run(['--to-appdata', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(first.code, 1, 'LFS 指针 ⇒ 警告 + exit 1');
  assert.match(first.log.lines.join('\n'), /lfs/);
  assert.equal(fs.existsSync(path.join(target, 'SAVE03.DAT')), false, 'LFS 指针不拷');

  const forced = await run(['--to-appdata', '--force', ...ROOT_FLAGS(appdata, saves)]);
  assert.equal(forced.code, 1, '--force 也不拷 LFS 指针');
  assert.equal(fs.existsSync(path.join(target, 'SAVE03.DAT')), false, '--force 后仍未落盘');
});
