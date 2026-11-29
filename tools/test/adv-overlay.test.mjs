/** @env pure @kind gate @why 切页 / pos 累加 / 页级分组一错，ADV 叠层会把日文配到错页或错 site（静默错位，不看屏幕发现不了） */
/**
 * tools/test/adv-overlay.test.mjs — `tools/lib/adv-overlay.mjs` 的纯函数合同
 *
 * 测什么（全部合成 rows，不读语料）：
 *   ① `splitPages()`：`wait-for-input`（0x72）是页尾（含）；`0x71`（清文本层 / 复位）切在它之前；
 *      末尾残余也算一页；连续切页符不吞页；
 *   ② `posOf()`：`0x3C + 4*(1+2*argc)`，argc 0/1/2 各一段；`from` 可平移；
 *   ③ 字面量：空格 / 日文 / 转义（`\"` `\\` `\xNN` `\uNNNN`）/ 多个字面量；
 *   ④ `groupOfScript()`：同页多 show-text、页尾 `end-text-line` 归本页、无字面量的 `show-text (global-string …)`；
 *      以及 `tokens`（**按基线页内行序**的 text / ruby / line 交错、只收字面量、SN0000 第 0 页 3 个 line）
 *      与 `font` 元数据（0x75 / 0x197 / 0x76 / 0x77 的扫描规则 + 缺省 24 / 8 / 白 / 黑）；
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

import { argc, groupOfScript, labelCheck, literal, literals, mnemonic, parseAdvLayout, parseColorOperand, posOf, splitPages, SCRIPT_HEADER_LEN } from '../lib/adv-overlay.mjs';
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

test('splitPages：wait-for-input 在页尾（含）且紧跟的 end-text-line 归本页，末尾残余也算一页，连续切页符不吞页', () => {
  const rows = [
    'show-text 0 "a"',
    'wait-for-input 0',
    'end-text-line 0',
    'show-text 0 "b"',
    'end-text-line 0',
    'wait-for-input 0',
    'end-text-line 0',
    'abort',
  ];
  const pages = splitPages(rows);
  assert.equal(pages.length, 3);
  assert.deepEqual(pages[0], ['show-text 0 "a"', 'wait-for-input 0', 'end-text-line 0']);
  assert.deepEqual(pages[1], ['show-text 0 "b"', 'end-text-line 0', 'wait-for-input 0', 'end-text-line 0']);
  assert.deepEqual(pages[2], ['abort']);

  // 连续两个切页符 = 两页（第二个后面没有 end-text-line ⇒ 第二页只有它自己），不许吞掉。
  const doubled = splitPages(['wait-for-input 0', 'wait-for-input 0']);
  assert.equal(doubled.length, 2, '连续两个切页符 = 两页（第二页只有它自己），不许吞掉');
  assert.deepEqual(doubled.map((p) => p.length), [1, 1]);
});

test('splitPages：0x71（清文本层 / 复位）切在它之前，页首的 0x71 不产空页', () => {
  // 两条消息之间没有 wait，只有一条 `0x71` ⇒ 必须切成两页（SG0012 的形状）。
  const two = splitPages([
    'show-text 0 "a"',
    'end-text-line 0',
    'i071 1',
    'show-text 0 "b"',
    'end-text-line 0',
    'wait-for-input 0',
  ]);
  assert.equal(two.length, 2);
  assert.deepEqual(two[0], ['show-text 0 "a"', 'end-text-line 0']);
  assert.deepEqual(two[1], ['i071 1', 'show-text 0 "b"', 'end-text-line 0', 'wait-for-input 0']);

  // 0x71 在页首（前面刚切过）⇒ 不与上一页合并、也不产开头的空页。
  const atStart = splitPages(['i071 1', 'show-text 0 "x"', 'wait-for-input 0']);
  assert.equal(atStart.length, 1);
  assert.deepEqual(atStart[0], ['i071 1', 'show-text 0 "x"', 'wait-for-input 0']);

  // wait 之后紧跟 0x71：wait 页关闭后 0x71 起新页，不许把两者之间算成空页。
  const afterWait = splitPages([
    'show-text 0 "a"',
    'wait-for-input 0',
    'i071 1',
    'show-text 0 "b"',
    'wait-for-input 0',
  ]);
  assert.equal(afterWait.length, 2);
  assert.deepEqual(afterWait[1], ['i071 1', 'show-text 0 "b"', 'wait-for-input 0']);

  // 连续多条 0x71（`i071 8 / 2 / 1`）：每条都起一页，中间的纯 0x71 页是空页（由 groupOfScript 跳过）。
  const triple = splitPages(['show-text 0 "a"', 'i071 8', 'i071 2', 'i071 1', 'show-text 0 "b"']);
  assert.equal(triple.length, 4);
  assert.deepEqual(triple.map((p) => p.length), [1, 1, 1, 2]);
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

test('groupOfScript：同页多 show-text / 页尾 end-text-line 归本页 / 无字面量的 global-string 页', () => {
  const base = textOf(
    // 第 0 页：两条 show-text + 一条振假名；`wait-for-input` 后面的 `end-text-line` 属于这一页。
    'show-text 0 "a"',
    'display-furigana 0 "融合" "ゆうごう"',
    'show-text 0 "b"',
    'wait-for-input 0',
    'end-text-line 0',
    // 第 1 页：只有一个 wait（没有文本指令）⇒ 空页，不建 group
    'wait-for-input 0',
    // 第 2 页：只有非字面量 show-text + 一条字面量
    'show-text 2 (global-string d5d)',
    'show-text 0 "c"',
    'wait-for-input 0',
    // 第 3 页：没有文本指令 ⇒ 空页
    'abort',
    'wait-for-input 0',
  );
  const g = groupOfScript({ baseText: base, resultText: base, script: 'T.BIN' });
  assert.equal(g.mismatch, false);
  assert.equal(g.basePages, 4);
  assert.equal(g.skippedPages, 2);
  assert.equal(g.pages.length, 2);

  assert.deepEqual(g.pages[0].japanese, ['a', 'b']);
  assert.deepEqual(g.pages[0].furigana, [['融合', 'ゆうごう']]);
  assert.deepEqual(
    g.pages[0].tokens,
    [
      { kind: 'text', text: 'a' },
      { kind: 'ruby', word: '融合', reading: 'ゆうごう' },
      { kind: 'text', text: 'b' },
      { kind: 'line' },
    ],
    'tokens 按基线页内行序（text / ruby 交错 + end-text-line 的 line），不是"先所有 text 再所有 ruby"',
  );
  assert.equal(g.pages[0].sites.length, 4, '两条 show-text + 一条 display-furigana + 页尾 end-text-line');

  assert.deepEqual(g.pages[1].japanese, ['c'], '无字面量的 show-text 不贡献日文，但不影响同页其它字面量');
  assert.deepEqual(
    g.pages[1].tokens,
    [{ kind: 'text', text: 'c' }],
    '无字面量的 show-text（global-string）不进 tokens',
  );
  assert.equal(g.pages[1].sites.length, 2, '无字面量的 show-text 仍是一个 site');

  // siteToGroup 与 pages[].sites 必须互相对得上
  for (const [id, page] of g.pages.entries()) {
    for (const p of page.sites) assert.equal(g.siteToGroup[String(p)], id);
  }
  assert.equal(Object.keys(g.siteToGroup).length, 6);
});

test('groupOfScript：同一 wait 页里的两条消息被中间的 0x71 分成两组（SG0012 形状）', () => {
  // 基线视图 SG0012.BIN.txt 1048–1100 的形状：两条消息之间只有 `i071 8 / 2 / 1`，没有 `0x72`。
  const base = textOf(
    'show-text 0 "グアラクーナ城砦の迷宮"',
    'end-text-line 0',
    'show-text 0 "『"',
    'display-furigana 0 "魔物" "まもの"',
    'show-text 0 "のいた"',
    'end-text-line 0',
    'i071 8',
    'i071 2',
    'i071 1',
    'show-text 0 "城砦が次のポイントまで移動可能になる為には"',
    'end-text-line 0',
    'show-text 0 "女神ランク５への上昇が必要です。"',
    'end-text-line 0',
    'wait-for-input 0',
  );
  const g = groupOfScript({ baseText: base, resultText: base, script: 'SG0012.BIN' });
  assert.equal(g.mismatch, false);
  assert.equal(g.basePages, 4, '0x71 前各切一刀（第一条 0x71 之前 / 8 / 2 各一页）');
  assert.equal(g.skippedPages, 2, '两条纯 0x71 的页没有 site ⇒ 跳过');
  assert.equal(g.pages.length, 2, '两条消息各一组，⛔ 不再并进同一个 hover group');
  assert.deepEqual(g.pages[0].japanese, ['グアラクーナ城砦の迷宮', '『', 'のいた']);
  assert.deepEqual(g.pages[1].japanese, [
    '城砦が次のポイントまで移動可能になる為には',
    '女神ランク５への上昇が必要です。',
  ]);
  assert.equal(g.pages[0].tokens.some((t) => t.kind === 'text' && t.text.includes('城砦が次の')), false);
  assert.equal(g.pages[1].tokens.some((t) => t.kind === 'text' && t.text.includes('グアラクーナ')), false);
  // site 只落在各自那一组（第一组 = 6 条文本指令，第二组 = 4 条）。
  assert.equal(g.pages[0].sites.length, 6);
  assert.equal(g.pages[1].sites.length, 4);
  for (const [id, page] of g.pages.entries()) {
    for (const p of page.sites) assert.equal(g.siteToGroup[String(p)], id);
  }
});

test('tokens：SN0000 第 0 页形状 —— 3 条 end-text-line 各一个 line token（含 wait 之后那条）', () => {
  // 这 12 条就是 SN0000.BIN 第 0 页的基线行（`dist/views/data/SN0000.BIN.txt` 1209–1227）：
  // 注意 1227 的 `end-text-line` 在 `wait-for-input`（1226）之后，仍属于第 0 页（见 splitPages）。
  const base = textOf(
    'show-text 0 "二つの世界が"',
    'display-furigana 0 "融合" "ゆうごう"',
    'show-text 0 "して生まれた『"',
    'display-furigana 0 "ディル＝リフィーナ" "二つの回廊の終わり"',
    'show-text 0 "』の"',
    'end-text-line 0',
    'show-text 0 "世界にてかつて、世界の命運を分ける『"',
    'display-furigana 0 "三神戦争" "さんじんせんそう"',
    'show-text 0 "』と"',
    'end-text-line 0',
    'show-text 0 "呼ばれる神々の戦いがあった。"',
    'wait-for-input 0',
    'end-text-line 0',
  );
  const g = groupOfScript({ baseText: base, resultText: base, script: 'SN0000.BIN' });
  assert.equal(g.mismatch, false);
  assert.equal(g.pages.length, 1);
  const page = g.pages[0];
  assert.equal(page.tokens.length, 12, '6 条 show-text + 3 条 display-furigana + 3 条 end-text-line = 12 条 tokens');
  assert.deepEqual(
    page.tokens.map((t) => (t.kind === 'text' ? t.text : t.kind === 'ruby' ? `${t.word}/${t.reading}` : '<line>')),
    [
      '二つの世界が',
      '融合/ゆうごう',
      'して生まれた『',
      'ディル＝リフィーナ/二つの回廊の終わり',
      '』の',
      '<line>',
      '世界にてかつて、世界の命運を分ける『',
      '三神戦争/さんじんせんそう',
      '』と',
      '<line>',
      '呼ばれる神々の戦いがあった。',
      '<line>',
    ],
    '顺序 = 基线页内行序；3 个 line = 3 个 end-text-line（1227 那条归第 0 页）',
  );
  const appended = page.tokens.map((t) => (t.kind === 'text' ? t.text : t.kind === 'ruby' ? t.word : '')).join('');
  assert.ok(
    appended.includes('二つの世界が融合して生まれた『ディル＝リフィーナ』の'),
    '照 tokens 追加能拼回原文（含 融合 / ディル＝リフィーナ）',
  );
  assert.ok(appended.includes('三神戦争'));
  // 兼容视图仍是"只有 show-text"的旧形状 —— 正是插件不再用它渲染的原因。
  assert.equal(page.japanese.length, 6);
  assert.ok(!page.japanese.join('').includes('融合'), 'japanese 不含振り仮名主词（旧 bug 的形状）');
  assert.equal(page.furigana.length, 3);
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
  assert.deepEqual(
    g.pages[0].tokens,
    [
      { kind: 'text', text: 'a' },
      { kind: 'text', text: 'b' },
    ],
    'tokens 取基线侧（合并前的两段），不跟着产物侧合并',
  );
  assert.equal(g.pages[0].sites.length, 1, 'site 取产物侧（合并后 1 条）');
  assert.deepEqual(g.pages[1].japanese, ['c']);
  assert.deepEqual(
    g.pages[1].tokens,
    [{ kind: 'text', text: 'c' }],
    '产物侧新插入的 display-furigana 不进 tokens（tokens 是基线日文）',
  );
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

test('parseColorOperand：字面量 / (global-int X) / 其它形态（不猜）', () => {
  assert.deepEqual(parseColorOperand('ffffff'), { kind: 'literal', value: 0xffffff });
  assert.deepEqual(parseColorOperand('0'), { kind: 'literal', value: 0 });
  assert.deepEqual(parseColorOperand('30ffff'), { kind: 'literal', value: 0x30ffff });
  assert.deepEqual(parseColorOperand('(global-int f807b)'), { kind: 'global', globalInt: 0xf807b });
  assert.equal(parseColorOperand('(local-int 1)'), null);
  assert.equal(parseColorOperand('(global-string bba)'), null);
  assert.equal(parseColorOperand(''), null);
});

test('font：页元数据 = 第一个文本那一刻（设置可在页前 / 页内之前）；script 级 = 第一个含文本的页', () => {
  const base = textOf(
    // 第 0 页：四条设置都在第一个 show-text 之前（SN0000 的形状）
    'i075 1e',
    'i076 ffffff',
    'i077 (global-int f807b)',
    'i197 a',
    'show-text 0 "a"',
    'end-text-line 0',
    'wait-for-input 0',
    'end-text-line 0',
    // 第 1 页：页内、第一个文本之前改字号
    'i075 1c',
    'show-text 0 "b"',
    'end-text-line 0',
    'wait-for-input 0',
    'end-text-line 0',
    // 第 2 页：第一个文本之后才改字号 ⇒ 本页仍取第一个文本那一刻，下一页才用新值
    'show-text 0 "c"',
    'i075 20',
    'end-text-line 0',
    'wait-for-input 0',
    'end-text-line 0',
  );
  const g = groupOfScript({ baseText: base, resultText: base, script: 'F.BIN' });
  assert.equal(g.mismatch, false);
  assert.equal(g.pages.length, 3);
  assert.deepEqual(g.font, {
    fontSize: 30,
    rubySize: 10,
    mainColor: { kind: 'literal', value: 0xffffff },
    subColor: { kind: 'global', globalInt: 0xf807b },
  });
  assert.equal(g.pages[0].font.fontSize, 30);
  assert.equal(g.pages[0].font.rubySize, 10);
  assert.deepEqual(g.pages[0].font.mainColor, { kind: 'literal', value: 0xffffff });
  assert.deepEqual(g.pages[0].font.subColor, { kind: 'global', globalInt: 0xf807b });
  assert.equal(g.pages[1].font.fontSize, 28, '页内、第一个文本之前的 i075 1c 生效');
  assert.equal(g.pages[1].font.rubySize, 10, '没有重设 ⇒ 继承上一页');
  assert.deepEqual(g.pages[1].font.subColor, { kind: 'global', globalInt: 0xf807b }, '颜色继承');
  assert.equal(g.pages[2].font.fontSize, 28, '第一个文本之后才改字号 ⇒ 本页仍取第一个文本那一刻');
  // 每个 page.font 与 script font 都是独立对象（⛔ 共享可变引用）。
  g.pages[0].font.fontSize = 99;
  assert.equal(g.pages[1].font.fontSize, 28);
  assert.equal(g.font.fontSize, 30);
});

test('font：整本没有设置 ⇒ 引擎缺省 24 / 8 / 白 / 黑', () => {
  const base = textOf('show-text 0 "a"', 'wait-for-input 0', 'end-text-line 0');
  const g = groupOfScript({ baseText: base, resultText: base, script: 'D.BIN' });
  assert.equal(g.mismatch, false);
  assert.deepEqual(g.font, {
    fontSize: 24,
    rubySize: 8,
    mainColor: { kind: 'literal', value: 0xffffff },
    subColor: { kind: 'literal', value: 0 },
  });
  assert.deepEqual(g.pages[0].font, g.font);
});

test('parseAdvLayout：层矩形 / 文本原点 / 对齐对 / 默认层两支（十六进制操作数）', () => {
  // SYSTEM4：层 1（下方窗口）与层 8（全屏居中）；层 8 的对齐模式 1 / 基准 0x1F4。
  const system4 = [
    'i070 1 370 94 be 22d',
    'i070 8 500 2d0 0 0',
    'i079 1 24 f',
    'i079 8 8c 10',
    'i303 8 1 1f4',
  ].join('\n');
  // CALLBACK_LOAD：`local1 = (global-int 0 == 6)`；假支跳 label，两支分别 `i080 8` / `i080 1`。
  const callback = [
    'eq (local-int 1) (global-int 0) 6',
    'jcc (local-int 1) ffffffff label_0000046c',
    'i080 8',
    'jmp label_00000494',
    'label_0000046c',
    'i080 1',
    'i303 1 0 0',
  ].join('\n');
  const layout = parseAdvLayout(system4, callback);
  assert.ok(layout);
  assert.deepEqual(layout.layerRule, { globalInt: 0, equals: 6, whenTrue: 8, whenFalse: 1 });
  // 操作数是十六进制：0x370 = 880、0x94 = 148、0xbe = 190、0x22d = 557。
  assert.deepEqual(layout.layers['1'], {
    layer: 1, x: 190, y: 557, w: 880, h: 148,
    originX: 0x24, originY: 0xf, alignMode: 0, alignBase: 0,
  });
  assert.equal(layout.layers['8'].w, 0x500);
  assert.equal(layout.layers['8'].h, 0x2d0);
  assert.equal(layout.layers['8'].originX, 0x8c);
  assert.equal(layout.layers['8'].originY, 0x10);
  assert.equal(layout.layers['8'].alignMode, 1);
  assert.equal(layout.layers['8'].alignBase, 0x1f4);
  // 缺视图 / 形状不符 ⇒ null（调用方不写 `advLayout`，插件退回 `adv.rect`）。
  assert.equal(parseAdvLayout('', ''), null);
});

test('parseAdvLayout：i1c1 的宽 / 高拷贝（常量折叠 add/sub；折叠不出来 ⇒ 不写字段）', () => {
  const noRule = 'label_00000000';
  // ① 与真语料同形：`local 0 = 24 + 32a`、`local 1 = f + 82` ⇒ 文本区 846 / 145。
  const folded = parseAdvLayout(
    [
      'i070 1 370 94 be 22d',
      'sub (local-int 0) 0 1',
      'i079 1 24 f',
      'add (local-int 0) 24 32a',
      'add (local-int 1) f 82',
      'i1c1 1 (local-int 0) (local-int 1)',
    ].join('\n'),
    noRule,
  );
  assert.ok(folded);
  assert.equal(folded.layers['1'].textRight, 0x24 + 0x32a);
  assert.equal(folded.layers['1'].textBottom, 0xf + 0x82);
  // 层矩形仍是 `0x70` 的 880 / 148（文本区是**另一份**拷贝，⛔ 不覆盖 w/h）。
  assert.equal(folded.layers['1'].w, 880);
  assert.equal(folded.layers['1'].h, 148);

  // ② 字面量操作数直接收（`i1c1 <层> <宽> <高>`）。
  const literal = parseAdvLayout(['i070 2 1ae 28 78 1fc', 'i1c1 2 1ae 28'].join('\n'), noRule);
  assert.ok(literal);
  assert.equal(literal.layers['2'].textRight, 0x1ae);
  assert.equal(literal.layers['2'].textBottom, 0x28);

  // ③ local 的值**未知**（没写过 / 被别的指令改过）⇒ ⛔ 不写字段（不把它当 0）。
  const unknown = parseAdvLayout(['i070 1 370 94 be 22d', 'i1c1 1 (local-int 5) (local-int 6)'].join('\n'), noRule);
  assert.ok(unknown);
  assert.equal('textRight' in unknown.layers['1'], false);
  assert.equal('textBottom' in unknown.layers['1'], false);
  // 写过的 local 又被人改掉 ⇒ 也变未知（`eq` 不是 add/sub）。
  const clobbered = parseAdvLayout(
    [
      'i070 1 370 94 be 22d',
      'add (local-int 0) 24 32a',
      'add (local-int 1) f 82',
      'eq (local-int 0) (global-int 0) 1',
      'i1c1 1 (local-int 0) (local-int 1)',
    ].join('\n'),
    noRule,
  );
  assert.ok(clobbered);
  assert.equal('textRight' in clobbered.layers['1'], false);
  assert.equal(clobbered.layers['1'].textBottom, 0xf + 0x82, '没被改的那个 local 仍然折得出来');

  // ④ 写到一个**不存在**的层 ⇒ ⛔ 不造幽灵层（只有 `0x70` 建的层才进 `layers`）。
  const ghost = parseAdvLayout(['i070 1 370 94 be 22d', 'i1c1 9 1ae 28'].join('\n'), noRule);
  assert.ok(ghost);
  assert.deepEqual(Object.keys(ghost.layers), ['1']);
});
