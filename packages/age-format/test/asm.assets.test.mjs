/** @env assets @kind contract @why 脚本反汇编→重汇编不再逐字节相同（原始游戏文件被换/坏了，或字符串布局/前缀判据被改坏） */
/**
 * packages/age-format/test/asm.assets.test.mjs —— ASM 的**往返判据**（要原始游戏文件 / 生成物，不入库）
 *
 * ★ 样本不入库：`loadSample` 拿不到就**如实 skip**（`{ skip }`，不是裸 return —— 那会被记成 pass）。
 *   来源与哈希口径见 `corpus/assets/samples.md`。
 * ★ 从 `asm.test.mjs` 拆出来的原因（本轮测试分级）：这几条要**游戏文件 / dist 生成物**在场，属 `@env assets`。
 *
 * 判据一句话：`assemble(disassemble(bin))` 必须与 `bin` **逐字节相同** —— 这是"BIN 是文本的可逆像"的证人。
 * 外加一条 U8HDR 的反面判据：**没有 `u"…"` 的既有 BIN，反汇编文本里不许出现 `u"…"`、重汇编也不许插元数据**
 * （否则"旧 BIN 走原路径"就被静默改写了）。
 *
 * 运行：`pnpm test:assets`
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';

import { disassemble, assemble, bytesEqual, readHeader, readUtf8Metadata } from '../src/asm/index.mts';
import { loadSample, fileOf, sha256, REPO_ROOT } from './samples.mjs';

const sample = loadSample('assets/samples-asm');
if (!sample) console.log('[ASM] 跳过：样本不在场（原始游戏文件不入库，见 corpus/assets/samples.md）');
const skip = sample ? false : '样本不在场（游戏文件不入库）';

const NAMES = ['$1$OFINIT.BIN', 'READICON.BIN', 'PLINIT.BIN', 'INFOFA.BIN'];

/** `dist/install` 里的全部 `.BIN`（递归；生成物，不在场就跳过） */
const INSTALL = path.join(REPO_ROOT, 'dist', 'install');
/** `dist/views/data` 的基线反汇编视图（生成物；生成命令见 `tools/patch.mjs` 的 `view`） */
const VIEWS = path.join(REPO_ROOT, 'dist', 'views', 'data');

/** 递归列出目录下的 `*.BIN`（大小写不敏感；排序保证确定性） */
function listBins(dir) {
  const out = [];
  const walk = (d) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) walk(p);
      else if (/\.BIN$/i.test(e.name)) out.push(p);
    }
  };
  walk(dir);
  return out.sort();
}

test('ASM：四个样本 反汇编 → 重汇编 逐字节相同，且文本里没有 U8HDR 元数据', { skip }, () => {
  for (const name of NAMES) {
    const f = fileOf(sample, name);
    const text = disassemble(f.buf);
    assert.ok(text.length > 0, `${name} 反汇编不该为空`);
    // ★ U8HDR 的反面判据：既有 BIN 没有 `u"…"` ⇒ 文本里既没有元数据行、也没有 `u"` 前缀
    assert.ok(!text.includes('@amayui-utf8'), `${name} 的文本里不该出现元数据行`);
    assert.ok(!/(^|\s)u"/.test(text), `${name} 的文本里不该出现 token 边界的 u"`);
    const back = assemble(text);
    assert.equal(back.length, f.buf.length, `${name} 重汇编长度必须一致（原始 ${f.buf.length}）`);
    assert.ok(bytesEqual(back, f.buf), `${name} 重汇编必须逐字节相同`);
    assert.equal(sha256(back), f.sha256, `${name} 与清单登记 sha256 一致`);
    assert.equal(readUtf8Metadata(back), null, `${name} 重汇编后不该有元数据`);
  }
});

test('ASM：反汇编是确定性的（同输入两次 ⇒ 同文本）', { skip }, () => {
  const f = fileOf(sample, 'PLINIT.BIN');
  assert.equal(disassemble(f.buf), disassemble(Buffer.from(f.buf)));
  const t1 = disassemble(f.buf);
  // ★ 这里原先写的是 `assemble(t1).toString('hex')` —— `assemble()` 现在返回 **`Uint8Array`**，
  //   而 `Uint8Array.prototype.toString()` 是 `"1,2,3"`（不是 hex）⇒ 那样写会**静默退化**成
  //   "自己和自己比逗号串"（仍然绿，但不再是比较字节）。见 `src/asm/bytes.mts` 头注陷阱 1。
  const hexOf = (b) => Buffer.from(b).toString('hex');
  assert.equal(hexOf(assemble(t1)), hexOf(assemble(t1)));
});

test('ASM：极短脚本也不崩（最小的那个样本只有 14 行反汇编）', { skip }, () => {
  const f = fileOf(sample, '$1$OFINIT.BIN');
  const text = disassemble(f.buf);
  assert.ok(text.split('\n').length >= 1);
  assert.ok(bytesEqual(assemble(text), f.buf));
});

// ─────────────────────────────────────────────────────────── U8HDR 的"既有 BIN 零改动"判据

test('ASM：dist/install 的全部真实 BIN（非脚本除外）反汇编→重汇编逐字节相同', {
  skip: fs.existsSync(INSTALL) ? false : 'dist/install 不在场（生成物；由安装链产出）',
}, () => {
  const bins = listBins(INSTALL);
  assert.ok(bins.length > 0, `dist/install 下一个 .BIN 都没找到：${INSTALL}`);
  let scripts = 0;
  for (const file of bins) {
    const buf = fs.readFileSync(file);
    try {
      readHeader(buf);
    } catch (err) {
      // 非脚本（`SYS4INI.BIN` 这类：签名不是 SYS4/SYS5）—— `asm.test.mjs` 另有"必须被拒绝"的判据
      assert.match(
        String(err.message),
        /Could not determine header version|file too small/,
        `${file} 的头读不出来，且不是"非脚本"那种原因：${err.message}`,
      );
      continue;
    }
    scripts += 1;
    const text = disassemble(buf);
    assert.ok(!/(^|\s)u"/.test(text), `${file} 的文本里出现了 token 边界的 u"（前缀判据误判）`);
    assert.ok(!text.includes('@amayui-utf8'), `${file} 的文本里出现了元数据行（无 u"…" 时不许生成）`);
    const back = assemble(text);
    assert.equal(back.length, buf.length, `${file} 重汇编长度必须一致（原始 ${buf.length}）`);
    assert.ok(bytesEqual(back, buf), `${file} 重汇编必须逐字节相同`);
    assert.equal(readUtf8Metadata(back), null, `${file} 重汇编后不该有元数据`);
  }
  assert.ok(scripts > 100, `dist/install 里识别出的脚本数异常：${scripts}（应当有几百支）`);
});

test('ASM：dist/views/data 的现有视图 → assemble → disassemble 文本不变', {
  skip: fs.existsSync(VIEWS) ? false : 'dist/views/data 不在场（生成物；`pnpm tools patch view --kind data`）',
}, () => {
  const files = fs.readdirSync(VIEWS).filter((f) => f.endsWith('.BIN.txt')).sort();
  assert.ok(files.length > 0, `dist/views/data 里一个视图都没有：${VIEWS}`);
  for (const f of files) {
    const text = fs.readFileSync(path.join(VIEWS, f), 'utf8');
    // ★ 前缀误判会立刻在这里炸：`"…u"` 被当成 `u"…"` ⇒ 重汇编的字节变了 ⇒ 再反汇编的文本也变了
    const bin = assemble(text);
    assert.equal(readUtf8Metadata(bin), null, `${f}：现有视图（无 u"…"）不许被生成元数据`);
    assert.equal(disassemble(bin), text, `${f}：assemble→disassemble 必须还原同一份文本`);
  }
});
