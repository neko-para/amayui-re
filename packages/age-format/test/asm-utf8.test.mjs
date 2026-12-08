/** @env pure @kind contract @why U8HDR（u"…" / 首条 comment 元数据）的字节合同坏了：UTF-8 串会被静默按 CP932 编/解，或元数据失配不再响亮失败 */
/**
 * packages/age-format/test/asm-utf8.test.mjs —— **U8HDR：`u"…"` 与首条 comment 元数据**的纯函数判据
 *
 * 设计：`docs/03-emulator/plugin-script-bins.md` §2.4（U8HDR；§4 语法/算法 · §5 元数据 · §6 边界 · §7 T1–T15）。
 * 全部夹具都是**手写的小文本 / 小 BIN**，不依赖游戏文件（所以 `@env pure`）。
 *
 * ★ 每条都写成"改哪一处会让它红"的形状（设计 §7 的表格）；断言里尽量用**字面量**（哈希、偏移、字节），
 *   而不是从被测实现里抄一份期望值 —— 否则"实现改了、期望跟着改"仍然绿。
 *
 * ★ 插件指令 `0x3F0`（5 个操作数：槽/x/y/字号/文本）**不进** `instruction-set.json`（spec 冻结），
 *   测试自己 `buildOpcodeTable` 扩一张表（设计 §4.5「表扩展」）。`0x1A7` 必须仍是 argc 1。
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';

import {
  OPCODE_TABLE, assemble, buildOpcodeTable, bytesEqual, decodeUtf8, disassemble, encodeUtf8,
  fnv1a32, formatUtf8Metadata, parseUtf8Metadata, readHeader, readUtf8Metadata,
} from '../src/asm/index.mts';

// ─────────────────────────────────────────────────────────── 夹具

const HEAD = [
  '==Binary Information - do not edit==',
  'signature = SYS4450 ',
  'local_vars = { f 1 1 6 1 2 }',
  '====',
  '',
];
const HEAD_V5 = [
  '==Binary Information - do not edit==',
  'signature = SYS5501 ',
  'local_vars = { f 1 1 6 1 2 }',
  '====',
  '',
];

/** 插件工具链的表：本包自带的四列 + 私有 `0x3F0`（argc 5） */
const PLUGIN_TABLE = buildOpcodeTable(
  [...OPCODE_TABLE.entries, { opcode: 0x3f0, argc: 5, name: 'i3f0', aliases: [] }],
  'test-plugin',
);

const mk = (rows, opts = {}) => assemble([...HEAD, ...rows, ''].join('\n'), { table: PLUGIN_TABLE, ...opts });
const mkV5 = (rows) => assemble([...HEAD_V5, ...rows, ''].join('\n'), { table: PLUGIN_TABLE });

const u32 = (bin, off) => new DataView(bin.buffer, bin.byteOffset, bin.byteLength).getUint32(off, true);

/** 读一段 v4 字符串区字节（存储态 XOR 0xFF，0xFF 终止）→ 原始字节 */
function rawStringAt(bin, off) {
  const out = [];
  for (let i = off; i < bin.length && bin[i] !== 0xff; i += 1) out.push(bin[i] ^ 0xff);
  return Uint8Array.from(out);
}

/** 一个 v4 字符串在字符串区占的字节数（`len` 字节 + 终止符，补到 4 字节边界） */
const stringStorageBytes = (len) => Math.ceil((len + 1) / 4) * 4;

/** 第 0 条 comment 载荷的绝对偏移（`headerLen + raw*4`） */
const metaStringOffset = (bin) => 0x3c + u32(bin, 0x3c + 8) * 4;

/** 把一段 ASCII 载荷按 v4 存储态（XOR 0xFF）写回 BIN 的原地 */
function writeStoredAscii(bin, off, text) {
  for (let i = 0; i < text.length; i += 1) bin[off + i] = text.charCodeAt(i) ^ 0xff;
}

/**
 * 手搭一支最小的 v4 BIN（头 + 代码 + 若干 v4 字符串）。
 * 用来造 `assemble` 造不出来的坏 BIN（悬空条目 / 越界条目 / 元数据串不在第一串）。
 * `codeWords` 是代码区的 u32 序列（调用方自己填 `raw`）；`strings` 是 `{ atDword, text }`，
 * `atDword = (绝对偏移 - 0x3C) / 4`（自相矛盾/重叠的布局由调用方负责 —— 这里就是要造坏件）。
 */
function buildV4Bin(codeWords, strings) {
  const codeLen = codeWords.length * 4;
  let end = codeLen;
  for (const s of strings) end = Math.max(end, s.atDword * 4 + stringStorageBytes(s.text.length));
  const total = 0x3c + end;
  const bin = new Uint8Array(total);
  bin.set([0x53, 0x59, 0x53, 0x34, 0x20, 0x20, 0x20, 0x20], 0); // 'SYS4    '
  const dv = new DataView(bin.buffer);
  dv.setUint32(0x20, 0x1c, true); // sub_header_length
  const tableOffsetDwords = end / 4;
  dv.setUint32(0x28, tableOffsetDwords, true); // table_1_offset
  dv.setUint32(0x30, tableOffsetDwords, true); // table_2_offset
  dv.setUint32(0x38, tableOffsetDwords, true); // table_3_offset
  for (let i = 0; i < codeWords.length; i += 1) dv.setUint32(0x3c + i * 4, codeWords[i], true);
  for (let i = 0x3c + codeLen; i < total; i += 1) bin[i] = 0xff; // 字符串区初值 = 终止符/对齐字节
  for (const s of strings) writeStoredAscii(bin, 0x3c + s.atDword * 4, s.text);
  return bin;
}

// ─────────────────────────────────────────────────────────── T1：文本语法 → UTF-8 字节

test('ASM-UTF8：u"…" 写成 UTF-8 字节（不是 CP932），首条是生成的 comment 元数据', () => {
  const bin = mk(['i3f0 29 8 8 14 u"天結"']);

  // ① 第 0 条是 `0x1A7 comment`，argc 1 的 type 2 操作数
  assert.equal(u32(bin, 0x3c), 0x1a7, '第 0 条必须是生成的 comment');
  assert.equal(u32(bin, 0x40), 2, '它的第一个操作数必须是 type 2（字符串区引用）');

  // ② 载荷是**字面量**（设计 §4.2 的示例；hash 变了说明 FNV-1a32 或条目语义改坏）
  const meta = readUtf8Metadata(bin);
  assert.ok(meta, 'generated BIN must carry metadata');
  assert.equal(meta.payload, '@amayui-utf8;1;1/4/6/3b3a6035');
  assert.deepEqual(meta.entries, [{ insn: 1, op: 4, len: 6, hash: 0x3b3a6035 }]);

  // ③ 元数据串是字符串区第一串（`raw = codeLen >> 2`；codeLen = 12 + 44 = 56）
  assert.equal(meta.stringOffset, 0x3c + 56);

  // ④ u"天結" 的字节是 UTF-8，**不是** CP932（0x93 0x56 0x8c 0x8b）
  assert.equal(u32(bin, 0x6c), 2, 'i3f0 的第 5 个操作数（下标 4）是 type 2');
  const textOffset = 0x3c + u32(bin, 0x70) * 4;
  assert.deepEqual([...rawStringAt(bin, textOffset)], [0xe5, 0xa4, 0xa9, 0xe7, 0xb5, 0x90]);
  assert.notDeepEqual([...rawStringAt(bin, textOffset)], [0x93, 0x56, 0x8c, 0x8b], '⛔ 不许静默编成 CP932');

  // ⑤ 反汇编把它还原成 `u"…"`，且重汇编逐字节相同
  const text = disassemble(bin, { table: PLUGIN_TABLE });
  assert.ok(text.includes('i3f0 29 8 8 14 u"天結"'), text);
  assert.ok(bytesEqual(assemble(text, { table: PLUGIN_TABLE }), bin), 'canonical 往返必须逐字节相同');
});

// ─────────────────────────────────────────────────────────── T2：前缀判据在**开引号前**

test('ASM-UTF8：字符串内容以 u 结尾（"…u"）不得被误认成 u" 前缀', () => {
  // MENU.BIN.txt:17 的真实形状：`comment " menu"` —— `u` 在引号**里面**
  const bin = mk(['comment " menu"']);
  assert.equal(readUtf8Metadata(bin), null, '内容里出现 u 不是前缀 ⇒ 不生成元数据');
  assert.equal(u32(bin, 0x3c), 0x1a7, '第一条还是文本里那条普通 comment（没有被插入元数据）');
  const text = disassemble(bin);
  assert.ok(text.includes('comment " menu"'), text);
  assert.ok(!/(^|\s)u"/.test(text), '⛔ 不许被改写成 u"…"');

  // 其它同形状：内容以 u 结尾 / 内容只有一个 u
  for (const s of ['u', 'x u', 'menu']) {
    const b = mk([`comment "${s}"`]);
    assert.equal(readUtf8Metadata(b), null, `"${s}" 不是 UTF-8 串`);
    assert.equal(disassemble(b), disassemble(mk([`comment "${s}"`])));
  }

  // 正对照：真正的 u"…" 必须生效
  const ok = mk(['comment u"menu"']);
  assert.deepEqual(readUtf8Metadata(ok).entries, [{ insn: 1, op: 0, len: 4, hash: fnv1a32(encodeUtf8('menu')) }]);

  // `u` 必须紧贴开引号、且前面是空白/参数串开头 ⇒ 这三种都必须报错（⛔ 不许静默吞掉 u）
  assert.throws(() => mk(['comment u "x"']), /line \d+|无法解析参数/);
  assert.throws(() => mk(['comment uu"x"']), /无法解析参数/);
  assert.throws(() => mk(['comment xu"x"']), /无法解析参数/);
  // 紧贴前一个参数也不行（`u` 前面必须是空白）
  assert.throws(() => mk(['comment 1u"x"']), /参数之间只许空白|无法解析参数/);
});

// ─────────────────────────────────────────────────────────── T3：混合编码的渲染

test('ASM-UTF8：disassemble 把元数据覆盖的串还原成 u"…"，未覆盖的仍按 CP932', () => {
  const bin = mk([
    'i3f0 29 8 8 14 u"天結"',
    'comment "note"',
    'i3f0 29 8 14 14 "POC"',
  ]);
  const text = disassemble(bin, { table: PLUGIN_TABLE });
  assert.ok(text.includes('i3f0 29 8 8 14 u"天結"'), text);
  assert.ok(/\ncomment "note"\n/.test(text), '普通 comment 保持原样（不带 u）');
  assert.ok(/i3f0 29 8 14 14 "POC"\n/.test(text), 'ASCII 的普通串仍按 CP932 渲染（不带 u）');
  assert.ok(text.includes('comment "@amayui-utf8;1;1/4/6/3b3a6035"'), '元数据行照常显示（占位对齐 BIN 的 pos/label）');
  // 再往返一次仍是 canonical
  assert.ok(bytesEqual(assemble(text, { table: PLUGIN_TABLE }), bin));
});

// ─────────────────────────────────────────────────────────── T4：canonical 往返

test('ASM-UTF8：带元数据的 BIN 反汇编→重汇编逐字节相同（canonical）', () => {
  const bin = mk(['comment u"いち"', 'i3f0 29 8 8 14 u"天結"']);
  const text = disassemble(bin, { table: PLUGIN_TABLE });
  const back = assemble(text, { table: PLUGIN_TABLE });
  assert.equal(back.length, bin.length);
  assert.ok(bytesEqual(back, bin));
  // 反汇编是确定性的；第二次也相同
  assert.equal(disassemble(back, { table: PLUGIN_TABLE }), text);
});

// ─────────────────────────────────────────────────────────── T5：失配必须响亮

test('ASM-UTF8：元数据 hash/len/insn/op 与串失配 ⇒ 默认抛错，⛔ 不按 CP932 静默', () => {
  const bin = mk(['comment u"天結"']);
  const meta = readUtf8Metadata(bin);
  const stringOffset = meta.stringOffset + stringStorageBytes(meta.payload.length);

  // ① 改了串的内容（同长度）⇒ hash 失配
  const changed = Uint8Array.from(bin);
  changed[stringOffset] ^= 0x01;
  assert.throws(
    () => disassemble(changed),
    /utf8 元数据失配：\(insn=1, op=0\) 期望 len=6 hash=3b3a6035/,
    '改一个字节必须当场红，并点名 (insn, op)',
  );

  // ② 改 len 字段
  const badLen = Uint8Array.from(bin);
  writeStoredAscii(badLen, meta.stringOffset + meta.payload.indexOf('6'), '5');
  assert.throws(() => disassemble(badLen), /utf8 元数据失配：.*期望 len=5 hash=3b3a6035，实际 len=6/);

  // ③ 改 hash 字段
  const badHash = Uint8Array.from(bin);
  writeStoredAscii(badHash, meta.stringOffset + meta.payload.indexOf('3b3a6035'), '4b3a6035');
  assert.throws(() => disassemble(badHash), /utf8 元数据失配：.*实际 len=6 hash=3b3a6035/);

  // ④ 条目的 insn 悬空（指向不存在的指令）⇒ 同样响亮。手搭：元数据 comment + 一条 i258
  const dangling = buildV4Bin(
    [0x1a7, 2, 8, 0x258, 0, 3, 0, 1], // 0x1a7(raw=8=codeLen/4) + i258 3 1
    [{ atDword: 8, text: '@amayui-utf8;1;3/0/6/3b3a6035' }],
  );
  assert.throws(() => disassemble(dangling), /元数据不合法：条目指向不存在的指令（insn=3/);

  // ⑤ 条目的 op 越界（i258 只有 2 个操作数，条目写 op=2）⇒ 响亮
  const badOp = buildV4Bin(
    [0x1a7, 2, 8, 0x258, 0, 3, 0, 1],
    [{ atDword: 8, text: '@amayui-utf8;1;1/2/6/3b3a6035' }],
  );
  assert.throws(() => disassemble(badOp), /元数据不合法：条目操作数下标越界/);

  // ⑥ 条目指向第 0 条自己（insn=0）在**解析**那一步就被拒（`insn >= 1`）
  assert.throws(() => parseUtf8Metadata('@amayui-utf8;1;0/0/6/3b3a6035'), /insn 必须 >= 1/);

  // ⑦ 元数据串必须**是字符串区第一串**：手搭一条指向第一串的注释在 0，
  //    但元数据载荷被放在第二串（`codeLen+4`）⇒ canonical 校验必须红。
  //    ★ 条目本身要与第一串的字节对得上（否则先触发 hash 失配，测不到这条）
  const xHash = (fnv1a32(encodeUtf8('x')) >>> 0).toString(16).padStart(8, '0');
  const payload = `@amayui-utf8;1;1/0/1/${xHash}`;
  const notFirst = buildV4Bin(
    // insn0 = 元数据 comment（raw=7 → 指向第二串）；insn1 = 普通 comment（raw=6 → 第一串 "x"）
    [0x1a7, 2, 7, 0x1a7, 2, 6],
    [{ atDword: 6, text: 'x' }, { atDword: 7, text: payload }],
  );
  assert.throws(() => disassemble(notFirst), /元数据不合法：元数据串必须是字符串区第一串/);
});

// ─────────────────────────────────────────────────────────── T6：非法 UTF-8 / 禁用码位

test('ASM-UTF8：非法 UTF-8 / 孤立代理 / U+0000 / U+FEFF 必须响亮失败', () => {
  // 写侧：三种"会静默写坏"的码位
  assert.throws(() => mk(['comment u"\uD800"']), /孤立代理 U\+D800/);
  assert.throws(() => mk(['comment u"a\u0000b"']), /U\+0000/);
  assert.throws(() => mk(['comment u"\uFEFF"']), /U\+FEFF/);
  // v4 普通串也拒绝 U+0000（0x00 异或后是终止符 0xFF）
  assert.throws(() => mk(['comment "a\u0000b"']), /U\+0000/);

  // 读侧：非法 UTF-8 的各种形态（overlong / 孤立后继 / 代理 / 越界 / BOM）
  for (const bad of [[0x80], [0xc0, 0xaf], [0xed, 0xa0, 0x80], [0xf5, 0x80, 0x80, 0x80], [0xef, 0xbb, 0xbf]]) {
    assert.throws(() => decodeUtf8(Uint8Array.from(bad)), /不是合法 UTF-8|U\+FEFF/, `0x${bad[0].toString(16)} 必须被拒`);
  }

  // BIN 级：len/hash 都对（元数据跟着改），但字节不是合法 UTF-8 ⇒ 解码那一步必须红
  const bin = mk(['comment u"天結"']);
  const meta = readUtf8Metadata(bin);
  const stringOffset = meta.stringOffset + stringStorageBytes(meta.payload.length);
  const invalid = Uint8Array.of(0x80, 0x80, 0x80, 0x80, 0x80, 0x80);
  const bad = Uint8Array.from(bin);
  for (let i = 0; i < invalid.length; i += 1) bad[stringOffset + i] = invalid[i] ^ 0xff;
  const payload = formatUtf8Metadata([{ insn: 1, op: 0, len: 6, hash: fnv1a32(invalid) }]);
  assert.equal(payload.length, meta.payload.length, '夹具前提：新载荷与旧载荷同长（原地改写）');
  writeStoredAscii(bad, meta.stringOffset, payload);
  assert.throws(() => disassemble(bad), /utf8 串不是合法 UTF-8（insn=1, op=0）：.*偏移 0/);
});

// ─────────────────────────────────────────────────────────── T7：v5 明确排除

test('ASM-UTF8：v5 出现 u"…" 必须拒绝', () => {
  // v5 的字符串区是 UTF-16LE（u16 取反 + 0xFFFF 终止），与 U8HDR 的 v4 字节 XOR 布局不同 ⇒ 不支持
  assert.throws(() => mkV5(['comment u"天結"']), /只对 v4（SYS4）成立/);
  // v5 的普通串仍走原路径
  assert.doesNotThrow(() => mkV5(['comment "天結"']));
});

// ─────────────────────────────────────────────────────────── T8：无 u"…" ⇒ 零改动

test('ASM-UTF8：没有 u"…" 的文本不生成元数据（既有行为不变）', () => {
  const bin = mk(['i258 3 1', 'comment "note"']);
  assert.equal(u32(bin, 0x3c), 0x258, '第 0 条必须还是文本里的第一条指令（没有被插入 comment）');
  assert.equal(readUtf8Metadata(bin), null);
  const text = disassemble(bin);
  assert.ok(!text.includes('@amayui-utf8'), '没有 u"…" 就不许出现元数据行');
  assert.ok(!/(^|\s)u"/.test(text));
  assert.ok(bytesEqual(assemble(text), bin));
});

// ─────────────────────────────────────────────────────────── T9：唯一文本真源 = u"…"

test('ASM-UTF8：挪位的元数据 comment / 有元数据行但没有 u"…" 必须拒绝（唯一文本真源是 u"…"）', () => {
  const MAGIC_LINE = 'comment "@amayui-utf8;1;1/4/6/3b3a6035"';

  // ① 有魔法行、没有 u"…" ⇒ 拒绝（旧反汇编器的产物：它会保留魔法行、把 UTF-8 当 CP932 写出来）
  assert.throws(() => mk([MAGIC_LINE, 'i258 3 1']), /没有任何 u"…"/);

  // ② 魔法行不是第 0 条 ⇒ 拒绝（反汇编器只预扫第 0 条）
  assert.throws(
    () => mk(['i258 3 1', 'comment u"x"', MAGIC_LINE]),
    /必须是第 0 条指令（现在在第 2 条）/,
  );

  // ③ 第 0 条魔法行写成 u"…" ⇒ 拒绝（它自己是被重算的 ASCII 载荷，不能自指）
  assert.throws(
    () => mk(['comment u"@amayui-utf8;1;1/4/6/3b3a6035"']),
    /不能写成 u"…"/,
  );

  // ④ 两条魔法行 ⇒ 拒绝
  assert.throws(
    () => mk([MAGIC_LINE, 'comment u"x"', MAGIC_LINE]),
    /最多 1 条/,
  );

  // ⑤ 第 0 条魔法行的旧载荷**不被信任**：哪怕它不可解析，也被 u"…" 重算
  const bin = mk(['comment "@amayui-utf8;9;junk"', 'comment u"天結"']);
  assert.equal(readUtf8Metadata(bin).payload, '@amayui-utf8;1;1/0/6/3b3a6035');

  // ⑥ 反汇编侧：**非第 0 条**的魔法行 ⇒ 抛错（预扫只看第 0 条；别处的魔法行不许被当普通 comment 留下）
  const payload = '@amayui-utf8;1;1/0/6/3b3a6035';
  const magicAtOne = buildV4Bin(
    // insn0 = 普通 comment（字符串 "x"）；insn1 = 载荷以魔法开头的普通 comment
    [0x1a7, 2, 6, 0x1a7, 2, 7],
    [{ atDword: 6, text: 'x' }, { atDword: 7, text: payload }],
  );
  assert.throws(() => disassemble(magicAtOne), /元数据 comment 必须在第 0 条（这里是第 1 条）/);
});

// ─────────────────────────────────────────────────────────── T10：插入的偏移规则

test('ASM-UTF8：元数据插入使后续 pos/label/表 offset 按 12 B 规则整体后移', () => {
  // 两份文本只差一个 `u` 前缀（ASCII 串在 CP932 与 UTF-8 下字节相同 ⇒ 唯一差别就是"要不要元数据"）
  const rows = (u) => ['label_0000003c', `comment ${u}"x"`, 'jmp label_0000003c', 'i71 3', 'i258 3 1'];
  const b0 = mk(rows(''));
  const b1 = mk(rows('u'));
  const meta = readUtf8Metadata(b1);

  // ① 文件长度差 = 12 B（插入的 comment）+ 元数据串的存储字节
  assert.equal(b1.length - b0.length, 12 + stringStorageBytes(meta.payload.length));

  // ② 指令 pos：b0 的第 1 条在 0x3C；b1 的第 1 条程序指令（u"x" 的 comment）在 0x3C+12
  assert.equal(u32(b0, 0x3c), 0x1a7, 'b0 第一条是文本里的 comment "x"');
  assert.equal(u32(b1, 0x3c), 0x1a7, 'b1 第一条是生成的元数据 comment');
  assert.equal(u32(b1, 0x48), 0x1a7, 'b1 第二条（文本第一条）整体后移 12 B');

  // ③ label：文本写的是插入前的绝对偏移 0x3C；插入后它必须被整体 +12（指向同一批指令）
  assert.equal(u32(b0, 0x48 + 8), 0, 'b0 的 jmp 目标是 dword 0（comment "x" 在 0x3C）');
  assert.equal(u32(b1, 0x54 + 8), 3, 'b1 的 jmp 目标是 dword 3（comment u"x" 在 0x48）');
  assert.equal(u32(b1, 0x3c + 3 * 4), 0x1a7, '目标确实是那条 u"x" 的 comment');
  const t0 = disassemble(b0);
  const t1 = disassemble(b1);
  assert.ok(t0.includes('label_0000003c') && t0.includes('jmp label_0000003c'), t0);
  assert.ok(t1.includes('label_00000048') && t1.includes('jmp label_00000048'), t1);

  // ④ 表 offset（dword 下标）：代码区 +3，元数据串再占 `stringStorageBytes/4` ⇒ 合计 +3 + 该值
  const h0 = readUtf8Header(b0);
  const h1 = readUtf8Header(b1);
  const metaDwords = stringStorageBytes(meta.payload.length) / 4;
  assert.equal(h1.table_1_offset - h0.table_1_offset, 3 + metaDwords);
  assert.equal(h1.table_2_offset - h0.table_2_offset, 3 + metaDwords);
  assert.equal(h1.table_3_offset - h0.table_3_offset, 3 + metaDwords);

  // ⑤ 字符串区**起点**（= 元数据串自己的 raw）恰好 +3 dword（代码区多了 12 B）；
  //    既有串的 raw 还要再加元数据串自己的存储长度（设计 §4.2 里那个 "+3" 描述的是**区起点**，
  //    不是每个既有串 —— §4.2 的字节 dump 与本断言一致：既有串 `raw` +3 + 元数据串 dword 数）
  assert.equal(u32(b1, 0x3c + 8) - u32(b0, 0x3c + 8), 3, '字符串区起点 +3 dword');
  assert.equal(u32(b1, 0x48 + 8) - u32(b0, 0x3c + 8), 3 + metaDwords, '既有串的 raw = 区起点 + 元数据串长度');

  // ⑥ canonical：带 label 的带元数据 BIN 反汇编→重汇编必须逐字节相同（复用第 0 条槽 ⇒ 不再平移）
  assert.ok(bytesEqual(assemble(t1), b1));
});

/** 只取头里三张表的 offset（`readHeader` 的 13 个字段里挑这三个；顺序见 `types.mts` 的 `FIELD_NAMES`） */
function readUtf8Header(bin) {
  const { fields } = readHeader(bin);
  return {
    table_1_offset: fields.table_1_offset,
    table_2_offset: fields.table_2_offset,
    table_3_offset: fields.table_3_offset,
  };
}

// ─────────────────────────────────────────────────────────── T11：失效只影响命中的那条

test('ASM-UTF8：逐条 hash ⇒ 只改第 2 个串时第 1 个串仍按 UTF-8（strict:false 下 report 只记 1 条）', () => {
  const bin = mk(['comment u"いち"', 'i3f0 29 8 8 14 u"に"']);
  const meta = readUtf8Metadata(bin);
  assert.equal(meta.entries.length, 2);

  // 第 2 个串（i3f0 的 op 4）第一个字节改掉；长度不变
  const first = meta.stringOffset + stringStorageBytes(meta.payload.length);
  const second = first + stringStorageBytes(meta.entries[0].len);
  const bad = Uint8Array.from(bin);
  bad[second] ^= 0x01;

  const report = [];
  const text = disassemble(bad, { table: PLUGIN_TABLE, strict: false, report });
  assert.equal(report.length, 1, `只该记 1 条失配，实际：${JSON.stringify(report)}`);
  assert.equal(report[0].kind, 'utf8-metadata');
  assert.equal(report[0].insn, 2);
  assert.equal(report[0].op, 4);
  assert.ok(text.includes('comment u"いち"'), '第 1 个串没被改 ⇒ 仍按 UTF-8 解，不许整张表丢弃');

  // 严格档必须抛（默认行为）
  assert.throws(() => disassemble(bad, { table: PLUGIN_TABLE }), /utf8 元数据失配：\(insn=2, op=4\)/);
});

// ─────────────────────────────────────────────────────────── T12：空串 / 重复串 / 非 BMP

test('ASM-UTF8：空串 / 重复串 / 非 BMP 串可往返（各写一份、各一条 entry，⛔ 不去重）', () => {
  const emoji = '\u{1F600}';
  const bin = mk([`comment u""`, `comment u""`, `comment u"${emoji}"`]);
  const meta = readUtf8Metadata(bin);

  assert.deepEqual(meta.entries, [
    { insn: 1, op: 0, len: 0, hash: 0x811c9dc5 },
    { insn: 2, op: 0, len: 0, hash: 0x811c9dc5 },
    { insn: 3, op: 0, len: 4, hash: fnv1a32(encodeUtf8(emoji)) },
  ]);
  // 空串的哈希 = FNV offset basis（设计 §5.2）
  assert.equal(meta.entries[0].hash, 0x811c9dc5);
  // 重复串不去重：条目数 = 出现次数（若按内容去重，这里会变成 2）
  assert.equal(meta.entries.length, 3);

  const text = disassemble(bin);
  assert.ok(text.includes('comment u""'));
  assert.ok(text.includes(`comment u"${emoji}"`));
  assert.ok(bytesEqual(assemble(text), bin), '空串 / 重复串 / 4 字节 UTF-8 都必须逐字节往返');
  assert.equal(decodeUtf8(encodeUtf8(emoji)), emoji);
});

// ─────────────────────────────────────────────────────────── T13：载荷必须 ASCII

test('ASM-UTF8：元数据串必须 ASCII（非 ASCII 载荷 ⇒ 拒绝）', () => {
  // 语法层
  assert.throws(() => parseUtf8Metadata('@amayui-utf8;1;1/4/6/3b3a6035\u00e9'), /ASCII|非法字符/);
  assert.throws(() => parseUtf8Metadata('@amayui-utf8;1;1/4/6/3b3a6035 '), /ASCII|非法字符/);

  // BIN 级：前缀仍然命中，但把条目里一个字节改成 0x80（存储态 0x7F）⇒ 载荷不再是 ASCII
  // ★ 必须改**前缀之后**的字节（前缀里的任何字节变了就不再是魔法行，会被当普通 comment）
  const bin = mk(['comment u"天結"']);
  const off = metaStringOffset(bin);
  const bad = Uint8Array.from(bin);
  bad[off + 20] = 0x80 ^ 0xff;
  assert.throws(() => disassemble(bad), /utf8 元数据不合法（第 0 条 comment 的载荷）：.*ASCII/);

  // 非 ASCII 但**前缀没命中**的普通首条 comment 不受影响（例如日文注释）
  const plain = mk(['comment "天結"']);
  assert.equal(readUtf8Metadata(plain), null);
  assert.doesNotThrow(() => disassemble(plain));
});
