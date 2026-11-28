/** @env pure @kind gate @why 切页 / pos 累加 / 页级分组一错，ADV 叠层会把日文配到错页或错 site（静默错位，不看屏幕发现不了） */
/**
 * tools/test/adv-overlay.test.mjs — `tools/lib/adv-overlay.mjs` 的纯函数合同
 *
 * 测什么（全部合成 rows，不读语料）：
 *   ① `splitPages()`：`wait-for-input`（0x72）是页尾（含）；末尾残余也算一页；连续切页符不吞页；
 *   ② `posOf()`：`0x3C + 4*(1+2*argc)`，argc 0/1/2 各一段；`from` 可平移；
 *   ③ 字面量：空格 / 日文 / 转义（`\"` `\\` `\xNN` `\uNNNN`）/ 多个字面量；
 *   ④ `groupOfScript()`：同页多 show-text、无 show-text 的页、无字面量的 `show-text (global-string …)`；
 *   ⑤ `replay()` 之后行数不等（合并 / 插入）仍按**页**对齐；页数不等 ⇒ `mismatch: true`；
 *   ⑥ `labelCheck()`：label 地址 == 该行累加 pos；错一个就报。
 *
 * 不测什么：真语料的页数 / 数量读数（那是 `pnpm tools adv-overlay-index gen/check` 的活；读数进
 * `.tmp/plugin-adv-overlay/index-report.md`，不进 test —— `AGENTS.md` §10）。
 *
 * 运行：`pnpm test`（本文件 `@env pure`，默认 contract 档）
 */
import assert from 'node:assert/strict';
import test from 'node:test';

import { argc, groupOfScript, labelCheck, literal, literals, mnemonic, posOf, splitPages, SCRIPT_HEADER_LEN } from '../lib/adv-overlay.mjs';
import { rowsOf, replay, sha8 } from '../lib/patch.mjs';

/** `rowsOf()` 的前 4 行是头部（不是指令）；后面接一条空行再放指令，与真实反汇编同形。 */
const header = [
  '==Binary Information - do not edit==',
  'signature = SYS4450 ',
  'local_vars = { 9 1 1 3 1 2 }',
  '====',
  '',
];
/** 合成一份反汇编文本（行尾换行，`rowsOf` 只吃前 4 行当头部）。 */
const textOf = (...rows) => `${header.concat(rows).join('\n')}\n`;

test('splitPages：wait-for-input 在页尾（含），末尾残余也算一页，连续切页符不吞页', () => {
  const rows = [
    'show-text 0 "a"',
    'wait-for-input 0',
    'show-text 0 "b"',
    'end-text-line 0',
    'wait-for-input 0',
    'abort',
  ];
  const pages = splitPages(rows);
  assert.equal(pages.length, 3);
  assert.deepEqual(pages[0], ['show-text 0 "a"', 'wait-for-input 0']);
  assert.deepEqual(pages[1], ['show-text 0 "b"', 'end-text-line 0', 'wait-for-input 0']);
  assert.deepEqual(pages[2], ['abort']);

  const doubled = splitPages(['wait-for-input 0', 'wait-for-input 0']);
  assert.equal(doubled.length, 2, '连续两个切页符 = 两页（第二页只有它自己），不许吞掉');
  assert.deepEqual(doubled.map((p) => p.length), [1, 1]);
});

test('posOf：0x3C + 4*(1+2*argc)，argc 0/1/2 各一段；from 可平移', () => {
  const rows = ['abort', 'end-text-line 0', 'show-text 0 "a"'];
  const got = posOf(rows);
  assert.deepEqual(
    got.map((x) => x.pos),
    [SCRIPT_HEADER_LEN, SCRIPT_HEADER_LEN + 4, SCRIPT_HEADER_LEN + 4 + 12],
  );
  assert.deepEqual(
    got.map((x) => x.argc),
    [0, 1, 2],
  );
  assert.equal(got[2].mnemonic, 'show-text');
  assert.equal(got[1].line, 'end-text-line 0');
  assert.equal(mnemonic('show-text 0 "x"'), 'show-text');
  assert.equal(mnemonic('i1f4'), 'i1f4', '未命名 opcode 退化成反汇编器写的 iXXX');
  assert.equal(argc('show-text 0 "x"'), 2, 'argc 只由指令表定（不数空格）');
  assert.equal(argc('abort'), 0);

  const shifted = posOf(rows, { from: 0x100 });
  assert.equal(shifted[0].pos, 0x100);
  assert.equal(shifted[2].pos, 0x100 + 4 + 12);
});

test('literal / literals：空格、日文、转义、多个字面量都按字面量边界取', () => {
  assert.equal(literal('show-text 0 "二つの世界が"'), '二つの世界が');
  assert.equal(literal('show-text 0 "世界 に かつて、世界の命運"'), '世界 に かつて、世界の命運');
  assert.deepEqual(literals('display-furigana 0 "融合" "ゆうごう"'), ['融合', 'ゆうごう']);
  assert.deepEqual(literals('display-furigana 0 "世界 の" "せかい の"'), ['世界 の', 'せかい の']);
  // 反汇编器本身不写转义；这里覆盖"patch 载荷 / 手写行可能出现"的那几种。
  assert.equal(
    literal(String.raw`show-text 0 "a\"b\\c\x41\u3042 d"`),
    'a"b\\cA\u3042 d',
    '支持 \\" / \\\\ / \\xNN / \\uNNNN；不认识的转义退化成被转义的字符',
  );
  assert.equal(literal('end-text-line 0'), null);
  assert.deepEqual(literals('end-text-line 0'), []);
});

test('groupOfScript：同页多 show-text / 无 show-text 的页 / 无字面量的 global-string 页', () => {
  const base = textOf(
    // 第 0 页：两条 show-text + 一条振假名
    'show-text 0 "a"',
    'display-furigana 0 "融合" "ゆうごう"',
    'show-text 0 "b"',
    'wait-for-input 0',
    // 第 1 页：没有 show-text，但有 end-text-line（site 仍要收）
    'end-text-line 0',
    'wait-for-input 0',
    // 第 2 页：只有非字面量 show-text + 一条字面量
    'show-text 2 (global-string d5d)',
    'show-text 0 "c"',
    'wait-for-input 0',
    // 第 3 页：没有任何文本指令 ⇒ 空页，不建 group
    'abort',
    'wait-for-input 0',
  );
  const g = groupOfScript({ baseText: base, resultText: base, script: 'T.BIN' });
  assert.equal(g.mismatch, false);
  assert.equal(g.basePages, 4);
  assert.equal(g.skippedPages, 1);
  assert.equal(g.pages.length, 3);

  assert.deepEqual(g.pages[0].japanese, ['a', 'b']);
  assert.deepEqual(g.pages[0].furigana, [['融合', 'ゆうごう']]);
  assert.equal(g.pages[0].sites.length, 3);

  assert.deepEqual(g.pages[1].japanese, [], '无 show-text 的页仍要建 group（有 end-text-line site）');
  assert.equal(g.pages[1].sites.length, 1);

  assert.deepEqual(g.pages[2].japanese, ['c'], '无字面量的 show-text 不贡献日文，但不影响同页其它字面量');
  assert.equal(g.pages[2].sites.length, 2, '无字面量的 show-text 仍是一个 site');

  // siteToGroup 与 pages[].sites 必须互相对得上
  for (const [id, page] of g.pages.entries()) {
    for (const p of page.sites) assert.equal(g.siteToGroup[String(p)], id);
  }
  assert.equal(Object.keys(g.siteToGroup).length, 6);
});

test('replay 后行数不等（合并 / 插入）仍按页对齐；页数不等 ⇒ mismatch', () => {
  const base = textOf(
    'show-text 0 "a"',
    'show-text 0 "b"',
    'wait-for-input 0',
    'show-text 0 "c"',
    'wait-for-input 0',
  );
  const B = rowsOf(base);
  // 第 0 页：两行合并成一行（replace + delete）；第 1 页：在 show-text 后插一条振假名。
  const ops = [
    { op: 'replace-line', i: 0, sha8: sha8(B.masked[0]), line: 'show-text 0 "合并"' },
    { op: 'delete', i: 1, sha8: sha8(B.masked[1]) },
    { op: 'insert-after', i: 3, instr: 'display-furigana 0 "x" "y"' },
  ];
  const result = replay(base, ops).text;
  const g = groupOfScript({ baseText: base, resultText: result, script: 'T.BIN' });
  assert.equal(g.mismatch, false, '行数变了但页数没变 ⇒ 必须仍然对齐');
  assert.equal(g.basePages, 2);
  assert.equal(g.pages.length, 2);
  assert.deepEqual(g.pages[0].japanese, ['a', 'b'], '日文取基线侧（合并前）');
  assert.equal(g.pages[0].sites.length, 1, 'site 取产物侧（合并后 1 条）');
  assert.deepEqual(g.pages[1].japanese, ['c']);
  assert.equal(g.pages[1].sites.length, 2, 'show-text + display-furigana 两条 site');

  // 在末尾插一条 show-text + 一条 wait-for-input ⇒ 产物多一页 ⇒ mismatch
  const more = [
    { op: 'insert-after', i: 4, instr: 'show-text 0 "d"' },
    { op: 'insert-after', i: 4, instr: 'wait-for-input 0' },
  ];
  const result2 = replay(base, more).text;
  const g2 = groupOfScript({ baseText: base, resultText: result2, script: 'T.BIN' });
  assert.equal(g2.mismatch, true);
  assert.equal(g2.basePages, 2);
  assert.equal(g2.resultPages, 3);
  assert.deepEqual(g2.pages, []);
  assert.deepEqual(g2.siteToGroup, {});
});

test('labelCheck：label 地址 == 该行累加 pos（错一个就点名）', () => {
  const good = textOf(
    'label_0000003c',
    'abort',
    'label_00000040',
    'end-text-line 0',
    'label_0000004c',
    'wait-for-input 0',
  );
  const r = labelCheck(good);
  assert.equal(r.checked, 3);
  assert.equal(r.bad, 0);
  assert.equal(r.endPos, 0x4c + 12);

  const bad = textOf('label_00000044', 'end-text-line 0');
  const r2 = labelCheck(bad);
  assert.equal(r2.checked, 1);
  assert.equal(r2.bad, 1);
  assert.equal(r2.examples[0].addr, '00000044');
  assert.equal(r2.examples[0].pos, 0x3c);
});
