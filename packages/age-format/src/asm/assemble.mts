/**
 * packages/age-format/src/asm/assemble.mjs —— **反汇编文本 → AGE 脚本字节码**（纯函数，不碰文件系统）
 *
 * 来源（旧仓只读参照，逐行对照移植）：
 *   · `天結/scripts/asm/reassembler.mjs` —— `assemble` / `parseHeader` / `parseMultipleArguments` /
 *     `nextCodeLine`
 *   · `天結/scripts/asm/age-shared.mjs` —— `writeHeaderBytes` / `getType` / `utf16ToCp`
 *
 * ## 职责边界
 * 只做**格式层**：文本 ↔ 字节。本文件不解释指令含义，只按 `argc` 切参数、按文本形状分流参数种类。
 *
 * ## 非显然口径（与反汇编器逐条对应，改一边必须改另一边）
 * 1. **头部只回写 6 个 `local_vars` 字段**：`sub_header_length` 固定 0x1C，三张表的 length/offset
 *    由指令区**重新算**（它们本就是派生物）。所以"反汇编 → 重汇编"能逐字节相同的前提是：
 *    原文件的 `sub_header_length` 就是 0x1C、且三张表的内容确实是"用到的序号升序去重"。
 * 2. **`label_XXXXXXXX` 是绝对字节偏移**（= `headerLen + 指令序号*4`）。重汇编先收集 label →
 *    指令序号，再把 label 操作数从"绝对偏移"改写成"指令序号"；引用了不存在的 label ⇒ 抛错。
 * 3. **字符串区排版**（必须与反汇编器的读取方式互为逆）：
 *    v4：每字节 `b ^ 0xFF` 写入，`0xFF` 终止，然后按 4 字节对齐补 `0xFF`；
 *    v5：每 u16 `c ^ 0xFFFF` 写入，`0xFFFF` 终止 + 对齐。**补齐字节数是旧仓经验值**
 *    （终止后补到 4 字节边界），不要"优化"成别的数量 —— 那是逐字节相同的一部分。
 * 4. **数组块在 footer 最前面**：块 = `[长度][元素…]`，`raw_data` = 块起点相对 headerLen 的 u32 序号。
 *    随后是三张表（`0x71` / `0x03` / `0x8F` 三类指令的序号升序）；三张表的 offset 依次首尾相接。
 * 5. **参数分流靠文本形状，不靠指令名**：`(类型 值)` = 带标签变量；`"…"` = 字符串；
 *    `u"…"` = **UTF-8** 字符串（U8HDR）；`label_XXXX` = label；`[…]` = 数组；否则 = 裸十六进制标量。
 *    所以反汇编输出必须能被这个解析器吃回。
 * 6. **类型表里保留了 `unknown0x8003` 一族的历史别名**（旧仓口径）：反汇编只写出 `0x8003` 这种写法，
 *    但老文本里可能用 `unknown0x8003` ⇒ 两条都认。
 * 7. **参数之间的 gap 只许空白**（`u"…"` 这个前缀就是从这里封死静默降级的）：旧实现用一条全局正则
 *    "找得到就算参数"，于是 `u"天結"` 里的 `u` 被**静默丢掉**、剩下 `"天結"` 按 CP932 编。
 *    现在 `u` / `uu"…"` / `u "…"` / `xu"…"` 全部报错，不再有"看起来对、字节是另一种编码"的路径。
 * 8. **U8HDR（`u"…"`）的元数据由本文件生成/重算**：文本里第 0 条 `comment` 的载荷**不是真源**，
 *    真源只有 `u"…"`；没有 `u"…"` 就一条元数据都不写（既有 BIN 逐字节不变）。算法见 `utf8-meta.mts` 头注。
 */
import {
  instructionForOpCode, instructionForToken, instructionByteLength, OPCODE_TABLE,
} from './opcodes.mts';
import type { OpcodeDef, OpcodeTable } from './opcodes.mts';
import type { Header, Instr, InstrArg } from './disassemble.mts';
import { HEADER_LEN_V4, HEADER_LEN_V5 } from './header.mts';
import { defaultCodec, encodeUtf16Le } from './codec.mts';
import { ByteWriter, concatBytes, encodeLatin1 } from './bytes.mts';
import {
  getType, FIELD_NAMES, FIELD_OFFSETS, fieldBlockShift,
} from './types.mts';
import {
  encodeUtf8, fnv1a32, formatUtf8Metadata, isUtf8MetadataPayload,
} from './utf8-meta.mts';
import type { Utf8Entry } from './utf8-meta.mts';

/** 一条解析出来的参数（只是"文本形状"，还不是 `InstrArg`） */
type ParsedArg =
  | { kind: 'typed'; label: string; value: number }
  | { kind: 'string'; text: string; utf8: boolean }
  | { kind: 'label'; value: number }
  | { kind: 'array'; data: number[] }
  | { kind: 'scalar'; value: number };

/** 空白判据（参数之间只允许它；见文件头第 7 条） */
const isSpaceChar = (ch: string): boolean => /\s/.test(ch);

/**
 * 把一行参数串切成若干参数（顺序即 `Instr.args` 顺序）。
 *
 * ★ 与旧仓那条全局正则的**唯一**区别：两个参数之间除空白外不许有别的字符。
 *   旧写法"找得到就算参数"会把 `u"…"` 的 `u` 当成 gap 静默丢掉，这是本设计要封掉的静默降级。
 *
 * @param argStr 指令 token 之后的那一截（含前导空白）
 * @param where  出错消息里的定位（`line N`）
 */
function parseArguments(argStr: string, where: string): ParsedArg[] {
  const out: ParsedArg[] = [];
  const n = argStr.length;
  let i = 0;
  while (true) {
    while (i < n && isSpaceChar(argStr[i])) i += 1;
    if (i >= n) break;
    const rest = argStr.slice(i);
    let m: RegExpExecArray | null;
    if (argStr[i] === 'u' && argStr[i + 1] === '"') {
      // ★ `u` 紧贴开引号（前面已被空白/串首隔开）—— `u "…"` / `uu"…"` / `xu"…"` 都在这里落空并报错
      const close = argStr.indexOf('"', i + 2);
      if (close < 0) throw new Error(`${where}: u"…" 缺少闭引号（字符串不能跨行）`);
      out.push({ kind: 'string', text: argStr.slice(i + 2, close), utf8: true });
      i = close + 1;
    } else if (argStr[i] === '"') {
      const close = argStr.indexOf('"', i + 1);
      if (close < 0) throw new Error(`${where}: 字符串缺少闭引号（字符串不能跨行）`);
      out.push({ kind: 'string', text: argStr.slice(i + 1, close), utf8: false });
      i = close + 1;
    } else if (argStr[i] === '(') {
      m = /^\((\w+?-?\w+?-?\w+?) ([0-9a-fA-F]+)\)/.exec(rest);
      if (!m) throw new Error(`${where}: 带标签变量必须是 "(类型 十六进制)" 形状：${JSON.stringify(rest)}`);
      out.push({ kind: 'typed', label: m[1], value: Number.parseInt(m[2], 16) });
      i += m[0].length;
    } else if (argStr[i] === '[') {
      m = /^\[([^\]]*)\]/.exec(rest);
      if (!m) throw new Error(`${where}: 数组必须是 "[…]" 形状：${JSON.stringify(rest)}`);
      const data: number[] = [];
      for (const part of m[1].split(' ')) if (part !== '') data.push(Number.parseInt(part, 16));
      out.push({ kind: 'array', data });
      i += m[0].length;
    } else {
      m = /^label_([0-9a-fA-F]+)/.exec(rest);
      if (m) {
        out.push({ kind: 'label', value: Number.parseInt(m[1], 16) });
        i += m[0].length;
      } else {
        m = /^[0-9a-fA-F]+/.exec(rest);
        if (!m) throw new Error(`${where}: 无法解析参数：${JSON.stringify(rest)}`);
        out.push({ kind: 'scalar', value: Number.parseInt(m[0], 16) });
        i += m[0].length;
      }
    }
    if (i < n && !isSpaceChar(argStr[i])) {
      throw new Error(
        `${where}: 两个参数之间只许空白（在 ${JSON.stringify(argStr.slice(i - 16, i + 16))} 处遇到非空白字符）` +
        ' —— `u` 必须是开引号前的紧贴前缀、且前面是空白/参数串开头'
      );
    }
  }
  return out;
}

/** 元数据槽的 opcode（`comment`；argc 1 由指令表钉住） */
const COMMENT_OPCODE = 0x1a7;

/** 从反汇编文本的第 2/3 行读签名与 `local_vars` */
function parseHeader(lines: string[]): Header {
  const sigLine = lines[1] || '';
  const sigStart = sigLine.indexOf('= ') + 2;
  const signature = sigLine.slice(sigStart, sigStart + 8).padEnd(8, ' ');
  const isVer5 = (signature[3] || '') === '5';
  const length = isVer5 ? HEADER_LEN_V5 : HEADER_LEN_V4;

  const lvLine = lines[2] || '';
  const lvMatch = lvLine.match(/local_vars\s*=\s*\{\s*([^}]*)/);
  const tokens = (lvMatch ? lvMatch[1].trim().split(/\s+/) : []).filter(Boolean);
  if (tokens.length < 6) {
    throw new Error(`Header is corrupted, there should be 6 local_vars, but could only read ${tokens.length}`);
  }

  return {
    fields: {
      local_integer_1: parseInt(tokens[0], 16),
      local_floats: parseInt(tokens[1], 16),
      local_strings_1: parseInt(tokens[2], 16),
      local_integer_2: parseInt(tokens[3], 16),
      unknown_data: parseInt(tokens[4], 16),
      local_strings_2: parseInt(tokens[5], 16),
      sub_header_length: 0x1c,
      table_1_length: 0,
      table_1_offset: 0,
      table_2_length: 0,
      table_2_offset: 0,
      table_3_length: 0,
      table_3_offset: 0,
    },
    isVer5,
    length,
    signature,
  };
}

/**
 * 组装头部字节（`readHeader` 的逆）。
 * v4 写 0x3C 字节、v5 写 0x44 字节；签名优先用 `header.sigBytes`（原样回写，避免 NUL 往返出偏差），
 * 没有 `sigBytes` 时按 `header.signature` 字符串编（v5 = UTF-16LE，v4 = latin1）。
 * 13 个数值字段的顺序 / 偏移 / v5 位移全部来自 `types.mjs`（与读侧共用同一张表）。
 */
export function writeHeaderBytes(header: Header): Uint8Array {
  const { fields, isVer5, signature, sigBytes } = header;
  const w = new ByteWriter(isVer5 ? HEADER_LEN_V5 : HEADER_LEN_V4);
  const out = w.bytes;
  if (isVer5) {
    const raw: Uint8Array = sigBytes instanceof Uint8Array && sigBytes.length >= 16
      ? sigBytes.subarray(0, 16)
      : encodeUtf16Le((String(signature || 'SYS5501 ').replace(/\u0000+$/, '') || 'SYS5501 ').padEnd(8, ' '));
    for (let k = 0; k < Math.min(16, raw.length); k += 1) out[k] = raw[k];
  } else {
    const raw: Uint8Array = sigBytes instanceof Uint8Array && sigBytes.length >= 8
      ? sigBytes.subarray(0, 8)
      : encodeLatin1(String(signature || '        ').padEnd(8, ' '));
    // ★ `set` 是拷贝语义（与旧仓 `raw.copy(out, 0, 0, n)` 一致）；`Uint8Array` 的 `slice` 才是拷贝，
    //   而这里要的是"把 raw 的前 n 字节写进 out" ⇒ 用 `subarray` + `set`
    out.set(raw.subarray(0, Math.min(8, raw.length)), 0);
  }
  const shift = fieldBlockShift(isVer5);
  for (let i = 0; i < FIELD_NAMES.length; i++) w.u32(shift + FIELD_OFFSETS[i], fields[FIELD_NAMES[i]] >>> 0);
  return out;
}

/** 跳过空行 / `//` 行注释 / 成对块注释，返回下一条要处理的指令行 */
function nextCodeLine(lines: readonly string[], i: number): { line: string; next: number } | null {
  while (i < lines.length) {
    let line = lines[i];
    if (line === '' || line.startsWith('//')) { i++; continue; }
    if (line.startsWith('/*')) {
      while (i < lines.length && !line.includes('*/')) { i++; line = lines[i]; }
      if (i >= lines.length) return null;
      line = line.slice(line.indexOf('*/') + 2);
      if (line === '') { i++; continue; }
      return { line, next: i + 1 };
    }
    return { line, next: i + 1 };
  }
  return null;
}

/**
 * 反汇编文本 → AGE 脚本字节码，返回 `Uint8Array`。
 * ★ 需要 `Buffer` 专有方法（`.equals` / `.toString('hex')`）的调用方请自己包一层
 *   `Buffer.from(bytes)` —— 本包**不绑 Node**（见 `bytes.mts` 头注的三条静默陷阱）。
 *
 * `text` 是反汇编文本（UTF-8 读入的字符串）。
 * `opts.codec` 缺省 CP932（脚本 v5 的字符串走 UTF-16LE，与此无关）；
 * `opts.table` 缺省在本目录加载 `instruction-set.json`（格式层四列；由 `pnpm tools opcodes derive` 派生）。
 */
/** `assemble` 的选项（只声明函数体真正读的那几个键） */
export interface AssembleOptions {
  /** 码页编解码器；缺省 `codec.mts` 的 `defaultCodec`（CP932） */
  codec?: { decode(b: Uint8Array): string; encode(s: string): Uint8Array } | null;
  /** 指令表；缺省用本包自带的 `OPCODE_TABLE` */
  table?: OpcodeTable;
}

export function assemble(text: string, { codec = defaultCodec, table }: AssembleOptions = {}): Uint8Array {
  if (typeof text !== 'string') throw new Error('assemble: text 必须是 string');
  const tbl = table || OPCODE_TABLE;
  const cp = codec || defaultCodec;
  const lines = text.split(/\r?\n/);
  const header = parseHeader(lines);
  const headerLen = header.length;

  const instructions: Instr[] = [];
  const labelToOffset = new Map<number, number>();
  const labelArguments = [];
  const stringArguments = [];
  const arrayArguments = [];
  const instr3Offsets = new Set<number>();
  const instr71Offsets = new Set<number>();
  const instr8fOffsets = new Set<number>();

  let dataArrayEnd = headerLen;
  let lineCount = 6;

  let i = 4;
  let nxt;
  while ((nxt = nextCodeLine(lines, i)) !== null) {
    const { line, next } = nxt;
    i = next;

    const m = line.match(/^[\w\-_]+/);
    if (!m) throw new Error(`Failed to parse line ${lineCount}: ${line}`);
    const instrToken = m[0];

    if (instrToken.startsWith('label_')) {
      labelToOffset.set(parseInt(instrToken.slice(6), 16), dataArrayEnd);
      continue;
    }

    const def = instructionForToken(tbl, instrToken);
    if (!def) throw new Error(`Unknown instruction : ${instrToken} on line ${lineCount}`);
    if (def.argc === null) throw new Error(`Unknown argc for instruction ${instrToken}`);

    const instr: Instr = { def, args: [] as InstrArg[], offset: (dataArrayEnd - headerLen) >> 2 };

    if (def.argc > 0) {
      const argStr = line.substring(instrToken.length + 1);
      const parsed = parseArguments(argStr, `line ${lineCount}`);
      if (def.argc !== parsed.length) {
        throw new Error(
          `Argument mismatch for ${instrToken} on line ${lineCount}. ` +
          `Expected ${def.argc} args but found ${parsed.length}.`
        );
      }
      for (const a of parsed) {
        const arg: InstrArg = { type: 0, raw_data: 0 };
        const idx = [instructions.length, instr.args.length];
        if (a.kind === 'typed') {
          arg.type = getType(a.label);
          arg.raw_data = a.value;
        } else if (a.kind === 'string') {
          arg.type = 2;
          arg.text = a.text;
          arg.utf8 = a.utf8;
          if (a.utf8) {
            // ★ U8HDR 只对 v4 成立：v5 的字符串区是 UTF-16LE（u16 取反 + 0xFFFF 终止），与字节 XOR 布局不同
            if (header.isVer5) {
              throw new Error(`line ${lineCount}: u"…" 只对 v4（SYS4）成立；v5 的字符串区是 UTF-16LE`);
            }
            arg.bytes = encodeUtf8(a.text);
          } else if (header.isVer5) {
            arg.bytes = encodeUtf16Le(a.text);
          } else {
            // ★ v4 的 0x00 异或后是 0xFF（终止符）⇒ 会静默截断；v5（u16 区）不受此限
            if (a.text.includes('\u0000')) {
              throw new Error(`line ${lineCount}: v4 字符串含 U+0000（0x00 异或后是 0xFF = 终止符，会截断字符串区）`);
            }
            arg.bytes = cp!.encode(a.text);
          }
          stringArguments.push(idx);
        } else if (a.kind === 'label') {
          arg.type = 0;
          arg.raw_data = a.value;
          labelArguments.push(idx);
        } else if (a.kind === 'array') {
          arg.type = 0;
          arg.data_array = { length: a.data.length, data: a.data };
          arrayArguments.push(idx);
        } else {
          arg.type = 0;
          arg.raw_data = a.value;
        }
        instr.args.push(arg);
      }
    }

    if (def.opcode === 0x3) instr3Offsets.add(dataArrayEnd);
    else if (def.opcode === 0x71) instr71Offsets.add(dataArrayEnd);
    else if (def.opcode === 0x8f) instr8fOffsets.add(dataArrayEnd);

    dataArrayEnd += instructionByteLength(def);
    lineCount++;
    instructions.push(instr);
  }

  // ────────────────────────────────────────── U8HDR：生成/重算首条 comment 的 UTF-8 元数据
  // 识别"魔法行"（`comment "@amayui-utf8;…"`）。它只是**槽位**：载荷由 `u"…"` 重算，文本里的旧值不读。
  const magicSlots: number[] = [];
  for (let k = 0; k < instructions.length; k += 1) {
    if (instructions[k].def.opcode !== COMMENT_OPCODE) continue;
    for (const arg of instructions[k].args) {
      if (arg.type === 2 && isUtf8MetadataPayload(arg.text ?? '')) { magicSlots.push(k); break; }
    }
  }
  if (magicSlots.length > 1) {
    throw new Error(`文本里有 ${magicSlots.length} 条 "@amayui-utf8;…" comment；最多 1 条（由 u"…" 生成/重算）`);
  }
  if (magicSlots.length === 1 && magicSlots[0] !== 0) {
    throw new Error(
      `"@amayui-utf8;…" comment 必须是第 0 条指令（现在在第 ${magicSlots[0]} 条）——` +
      '反汇编器只预扫第 0 条，放别处没有读者'
    );
  }
  if (magicSlots.length === 1) {
    const slotArgs = instructions[0].args;
    if (slotArgs.length !== 1 || slotArgs[0].type !== 2) {
      throw new Error('第 0 条的 "@amayui-utf8;…" 必须是 comment（argc 1）的第一个字符串操作数');
    }
    if (slotArgs[0].utf8) {
      throw new Error('第 0 条的元数据 comment 不能写成 u"…" —— 它的载荷是生成的 ASCII，不是 UTF-8 串');
    }
  }

  const hasUtf8 = stringArguments.some(([k, o]) => instructions[k].args[o].utf8 === true);
  if (hasUtf8) {
    if (magicSlots.length === 0) {
      // 插入 12 B 的 `0x1A7`（argc 1，type 2）。★ 它把**所有**后续位置整体后移 12 B = 3 dword：
      //   指令 offset / label 绝对值 / 三张表的 offset 集合 / 字符串区起点（`dataArrayEnd`）全部 +3 dword。
      const commentDef = instructionForOpCode(tbl, COMMENT_OPCODE);
      if (!commentDef || commentDef.argc !== 1) {
        throw new Error('指令表里 0x1A7（comment）必须是 argc 1 —— U8HDR 的元数据槽 12 字节布局依赖它');
      }
      const slot: Instr = {
        def: commentDef,
        args: [{ type: 2, raw_data: 0, text: '', utf8: false, bytes: new Uint8Array(0) }],
        offset: 0,
      };
      for (const instr of instructions) instr.offset += 3;
      for (const [key, value] of labelToOffset) labelToOffset.set(key, value + 12);
      for (const set of [instr3Offsets, instr71Offsets, instr8fOffsets]) {
        const values = [...set];
        set.clear();
        for (const value of values) set.add(value + 12);
      }
      dataArrayEnd += 12;
      // ★ 三个"下标"列表存的是 `instructions` 下标 ⇒ 插入后整体 +1；元数据槽自己的字符串参数放到**首位**
      //   （保证它是字符串区第一串，`raw = codeLen >> 2`）。
      for (const list of [stringArguments, labelArguments, arrayArguments]) for (const pair of list) pair[0] += 1;
      instructions.unshift(slot);
      stringArguments.unshift([0, 0]);
    }

    // 条目按 (insn, op) 升序 = `stringArguments` 的顺序（它就是按指令/操作数出现顺序 push 的）
    const entries: Utf8Entry[] = [];
    for (const [k, o] of stringArguments) {
      const arg = instructions[k].args[o];
      if (!arg.utf8) continue;
      const bytes = arg.bytes ?? new Uint8Array(0);
      entries.push({ insn: k, op: o, len: bytes.length, hash: fnv1a32(bytes) });
    }
    if (entries.length === 0) throw new Error('内部不一致：识别到 u"…" 但没有生成任何元数据条目');
    const payload = formatUtf8Metadata(entries);
    const slotArg = instructions[0].args[0];
    slotArg.type = 2;
    slotArg.raw_data = 0; // 真实 raw 由下面的字符串布局算出（不手写）
    slotArg.utf8 = false;
    slotArg.text = payload;
    slotArg.bytes = encodeLatin1(payload); // 载荷是纯 ASCII
  } else if (magicSlots.length === 1) {
    throw new Error(
      '文本里有 "@amayui-utf8;…" 元数据 comment，但没有任何 u"…" —— 元数据的唯一真源是 u"…"，' +
      '这条 comment 只会被丢弃；这多半是旧反汇编器的产物：请用支持 u"…" 的反汇编器重新生成文本'
    );
  }

  // label 操作数：绝对字节偏移 → 指令序号
  for (const [instrIdx, argIdx] of labelArguments) {
    const arg = instructions[instrIdx].args[argIdx];
    const target = labelToOffset.get(arg.raw_data);
    if (target === undefined) throw new Error(`Unknown label reference 0x${arg.raw_data.toString(16)}`);
    arg.raw_data = (target - headerLen) >> 2;
  }

  // 字符串区
  const stringData = [];
  let currentStringOffset = dataArrayEnd;
  for (const [instrIdx, argIdx] of stringArguments) {
    const arg = instructions[instrIdx].args[argIdx];
    const bytes = arg.bytes || new Uint8Array(0);
    if (header.isVer5) {
      const charCount = bytes.length / 2;
      arg.raw_data = (currentStringOffset - headerLen) >> 2;
      currentStringOffset += (charCount + 1) * 2;
      for (let b = 0; b < bytes.length; b++) stringData.push(bytes[b] ^ 0xff);
      const padding = 4 - (currentStringOffset % 4);
      for (let k = 0; k < padding + 2; k++) stringData.push(0xff);
      currentStringOffset += padding;
    } else {
      arg.raw_data = (currentStringOffset - headerLen) >> 2;
      currentStringOffset += bytes.length + 1;
      for (const b of bytes) stringData.push(b ^ 0xff);
      const padding = 4 - (currentStringOffset % 4);
      for (let k = 0; k < padding + 1; k++) stringData.push(0xff);
      currentStringOffset += padding;
    }
  }

  // footer：数组块 + 三张表
  const footerData = [];
  let currentArrayOffset = (currentStringOffset - headerLen) >> 2;
  for (const [instrIdx, argIdx] of arrayArguments) {
    const arg = instructions[instrIdx].args[argIdx];
    arg.raw_data = currentArrayOffset;
    footerData.push(arg.data_array!.length);
    currentArrayOffset += arg.data_array!.length + 1;
    footerData.push(...arg.data_array!.data);
  }

  const toIndex = (off: number): number => (off - headerLen) >> 2;
  const sorted = (set: Iterable<number>): number[] => [...set].map(toIndex).sort((a, b) => a - b);

  const instr71Vec = sorted(instr71Offsets);
  footerData.push(...instr71Vec);
  header.fields.table_1_length = instr71Vec.length;
  header.fields.table_1_offset = currentArrayOffset;

  const instr3Vec = sorted(instr3Offsets);
  footerData.push(...instr3Vec);
  header.fields.table_2_length = instr3Vec.length;
  header.fields.table_2_offset = header.fields.table_1_offset + header.fields.table_1_length;

  const instr8fVec = sorted(instr8fOffsets);
  footerData.push(...instr8fVec);
  header.fields.table_3_length = instr8fVec.length;
  header.fields.table_3_offset = header.fields.table_2_offset + header.fields.table_2_length;

  // 写字节
  const parts: Uint8Array[] = [writeHeaderBytes(header)];
  const code = new ByteWriter(dataArrayEnd - headerLen);
  let pos = 0;
  for (const instr of instructions) {
    code.u32(pos, instr.def.opcode); pos += 4;
    for (const arg of instr.args) {
      code.u32(pos, arg.type >>> 0); pos += 4;
      code.u32(pos, arg.raw_data >>> 0); pos += 4;
    }
  }
  parts.push(code.bytes);
  parts.push(Uint8Array.from(stringData));
  const footer = new ByteWriter(footerData.length * 4);
  for (let k = 0; k < footerData.length; k++) footer.u32(k * 4, footerData[k] >>> 0);
  parts.push(footer.bytes);

  return concatBytes(parts);
}
