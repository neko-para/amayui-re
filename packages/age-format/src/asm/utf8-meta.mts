/**
 * packages/age-format/src/asm/utf8-meta.mts —— **U8HDR：`u"…"` 的字节级元数据 + UTF-8 编解码**（★ 零 Node 依赖）
 *
 * ## 这一层解决什么
 * 一个 `type 2` 操作数指向的字符串区字节，**本身不自描述编码**：同一个字节串既可以按 CP932 解，
 * 也可以按 UTF-8 解。文本里的 `u"…"` 只是**创作侧的意图**；一旦离开文本，就没人知道该按哪种编码解。
 * ⇒ 本文件把「哪些 `(指令序号, 操作数下标)` 是 UTF-8」做成一条**纯 ASCII 的字符串**，由 `assemble` 写进
 * 第 0 条 `0x1A7 comment` 的载荷；`disassemble` 读它、逐条校验 `(insn, op, len, hash)`，对不上就**响亮失败**。
 *
 * ## 为什么载荷是纯 ASCII
 * CP932 与 UTF-8 对 ASCII 的解码逐字节一致 ⇒ 连"把所有 type 2 串按 CP932 预解码一遍"的消费者
 * 也只会看到 ASCII 原文。这是"BIN 自描述"能成立的前提，也是这条载荷**不许**出现非 ASCII 的原因。
 *
 * ## 为什么自己写 UTF-8（不用 `TextEncoder` / `TextDecoder('utf-8')`）
 * 1. 编码侧要**先拒绝**孤立代理 / `U+0000` / `U+FEFF`：`TextEncoder` 会把孤立代理**静默替换**成
 *    `U+FFFD`（那正是"静默降级"的一种）。手写一遍才拿得到"拒绝 + 指出是哪个码位"。
 * 2. 解码侧要**给出首坏字节偏移**，并且同样拒绝 `U+FEFF`（`ignoreBOM` 的歧义）；`fatal` 解码器只给
 *    "不是合法 UTF-8"，不给偏移。
 * 3. 本包要在 QuickJS 沙箱与 C++ 宿主里都成立：`TextDecoder('shift_jis')` 已经在用（CP932 路径），
 *    但 UTF-8 这一小段用纯算术写出来**不欠任何平台假设**，C++ 侧也能逐行照抄。
 *
 * ## 与 CP932 路径的关系
 * 本文件**不碰** `codec.mts`：v4 的普通 `"…"` 仍走 CP932，v5 仍走 UTF-16LE。`u"…"` 只对 v4 成立。
 */
import { ByteReader } from './bytes.mts';
import { readHeader } from './header.mts';

/** 元数据载荷的固定前缀（`isUtf8MetadataPayload` 的唯一判据；`u"…"` 的内容以它开头会被当成"手写魔法行"） */
export const UTF8_METADATA_MAGIC = '@amayui-utf8;';

/**
 * 元数据版本。★ 只有 `1`。
 * 升级它必须**同时**升级编号语义（例如"将来再加一条生成的 prologue 指令"会让 `insn` 的含义变），
 * ⛔ 不许在版本号不动的情况下改 v1 的解释。
 */
export const UTF8_METADATA_VERSION = 1;

/** 一条「这个操作数是 UTF-8」的声明。`insn` / `op` 都是 **0 基**（`insn` 含第 0 条元数据 comment 自己） */
export interface Utf8Entry {
  /** BIN 指令序号（0 基，含第 0 条元数据 comment）；`0` 不合法（那条是元数据自己） */
  insn: number;
  /** 该指令的操作数下标（0 基，= `Instr.args` 下标） */
  op: number;
  /** 原始 UTF-8 字节数（不是字符数、不是 CP932 字节数） */
  len: number;
  /** 对**原始 UTF-8 字节**（未 XOR）做的 FNV-1a 32 */
  hash: number;
}

/** 解析出来的元数据（`payload` 是 BIN 里那份 ASCII 原文，用于 canonical 逐字节比对） */
export interface Utf8Metadata {
  payload: string;
  entries: Utf8Entry[];
  /** 元数据串在文件里的绝对字节偏移（反汇编用它校验"必须是字符串区第一串"） */
  stringOffset: number;
}

/** FNV-1a 32：`h = 0x811C9DC5; for b: h ^= b; h = h * 0x01000193 (mod 2^32)`。空串 = `0x811C9DC5` */
export function fnv1a32(bytes: Uint8Array): number {
  let h = 0x811c9dc5;
  for (let i = 0; i < bytes.length; i += 1) {
    h ^= bytes[i];
    // ★ 必须 `Math.imul`：`h * 0x01000193` 会到 2^56 量级，普通 JS 乘法在这里**丢低位**
    h = Math.imul(h, 0x01000193) >>> 0;
  }
  return h >>> 0;
}

/** 8 位小写十六进制（hash 字段的规范写法；`toString(16)` 默认不带前导 0） */
export const hashHex = (v: number): string => (v >>> 0).toString(16).padStart(8, '0');

/** 无前导 0 的小写十六进制（`insn` / `op` / `len` 的规范写法） */
const hexNoPad = (v: number): string => (v >>> 0).toString(16);

/**
 * 这条字符串**看起来**是不是元数据载荷（只判前缀，不解析）。
 * ★ 前缀是保留命名空间：`u"@amayui-utf8;…"` 也会被认成"手写魔法行"（`assemble` 报错），这是有意的。
 */
export const isUtf8MetadataPayload = (text: string): boolean => text.startsWith(UTF8_METADATA_MAGIC);

/**
 * 把条目格式化成**唯一**的 canonical 载荷：`@amayui-utf8;1;<insn>/<op>/<len>/<hash>;…`
 * ★ 顺序就是传入顺序；本函数**校验**它按 `(insn, op)` 严格升序（否则不同消费者会写出不同字节）。
 * @throws 条目为空 / `insn < 1` / 顺序不是严格升序
 */
export function formatUtf8Metadata(entries: readonly Utf8Entry[]): string {
  if (entries.length === 0) throw new Error('utf8 元数据至少要有一条 (insn/op/len/hash) 条目');
  let out = UTF8_METADATA_MAGIC + String(UTF8_METADATA_VERSION);
  let prevInsn = 0;
  let prevOp = -1;
  for (const e of entries) {
    if (!Number.isInteger(e.insn) || e.insn < 1) throw new Error(`元数据条目的 insn 必须是 >= 1 的整数（收到 ${e.insn}）`);
    if (!Number.isInteger(e.op) || e.op < 0) throw new Error(`元数据条目的 op 必须是 >= 0 的整数（收到 ${e.op}）`);
    if (!Number.isInteger(e.len) || e.len < 0) throw new Error(`元数据条目的 len 必须是 >= 0 的整数（收到 ${e.len}）`);
    if (e.insn < prevInsn || (e.insn === prevInsn && e.op <= prevOp)) {
      throw new Error(`元数据条目必须按 (insn, op) 严格升序：(insn=${e.insn}, op=${e.op}) 排在 (insn=${prevInsn}, op=${prevOp}) 之后`);
    }
    prevInsn = e.insn;
    prevOp = e.op;
    out += `;${hexNoPad(e.insn)}/${hexNoPad(e.op)}/${hexNoPad(e.len)}/${hashHex(e.hash)}`;
  }
  return out;
}

/** 规范的 `insn` / `op` / `len` 写法：小写、无前导 0（`0` 本身写 `"0"`） */
const RE_HEX_CANON = /^(?:0|[1-9a-f][0-9a-f]*)$/;
/** hash：恰好 8 位小写十六进制 */
const RE_HASH_CANON = /^[0-9a-f]{8}$/;
/** 载荷的字符集：`[A-Za-z0-9@;/-]` —— 没有引号 / 反斜杠 / 空格 / 换行，且必须是 ASCII */
const RE_PAYLOAD_CHARSET = /^[A-Za-z0-9@;/-]+$/;

/** canonical 十六进制字段 → 数字；写法不是 canonical ⇒ 抛错（否则 `disassemble→assemble` 会改字节） */
function parseCanonicalHex(part: string, what: string): number {
  if (!RE_HEX_CANON.test(part)) {
    throw new Error(`${what} 不是规范的十六进制写法 "${part}"（只许小写、无前导 0、无空串）`);
  }
  return Number.parseInt(part, 16);
}

/**
 * 解析元数据载荷（**strict**：语法 / 版本 / 顺序任一不合 canonical 就抛错）。
 *
 * 为什么 strict：`disassemble` 会把这份载荷**原样理解**成编码表；若允许大写 hash / 前导 0 / 乱序，
 * 那么"重算后逐字节比对"这一关就形同虚设（重汇编会写出另一种写法 ⇒ 字节不再往返）。
 *
 * @throws 载荷非 ASCII / 前缀不对 / 版本不认识 / 条目不是四段 / 写法非 canonical / 顺序非严格升序
 */
export function parseUtf8Metadata(payload: string): Utf8Entry[] {
  if (typeof payload !== 'string' || !RE_PAYLOAD_CHARSET.test(payload)) {
    throw new Error('元数据载荷必须只含 [A-Za-z0-9@;/-] 的可打印 ASCII（⛔ 不许引号/空白/反斜杠/非 ASCII）');
  }
  if (!payload.startsWith(UTF8_METADATA_MAGIC)) {
    throw new Error(`元数据载荷缺前缀 ${JSON.stringify(UTF8_METADATA_MAGIC)}`);
  }
  const parts = payload.slice(UTF8_METADATA_MAGIC.length).split(';');
  if (parts[0] !== String(UTF8_METADATA_VERSION)) {
    throw new Error(`未知的元数据版本 "${parts[0]}"（本实现只认 ${UTF8_METADATA_VERSION}）`);
  }
  if (parts.length < 2) throw new Error('元数据至少要有 1 条 (insn/op/len/hash) 条目');

  const entries: Utf8Entry[] = [];
  let prevInsn = 0;
  let prevOp = -1;
  for (let k = 1; k < parts.length; k += 1) {
    const fields = parts[k].split('/');
    if (fields.length !== 4) throw new Error(`第 ${k} 条元数据不是 insn/op/len/hash 四段："${parts[k]}"`);
    const insn = parseCanonicalHex(fields[0], `第 ${k} 条的 insn`);
    const op = parseCanonicalHex(fields[1], `第 ${k} 条的 op`);
    const len = parseCanonicalHex(fields[2], `第 ${k} 条的 len`);
    if (!RE_HASH_CANON.test(fields[3])) throw new Error(`第 ${k} 条的 hash 必须是恰好 8 位小写十六进制："${fields[3]}"`);
    const hash = Number.parseInt(fields[3], 16);
    if (insn < 1) throw new Error(`第 ${k} 条的 insn 必须 >= 1（insn=0 是元数据 comment 自己）`);
    if (insn < prevInsn || (insn === prevInsn && op <= prevOp)) {
      throw new Error(`元数据条目必须按 (insn, op) 严格升序：第 ${k} 条 (${insn}, ${op}) 在 (${prevInsn}, ${prevOp}) 之后`);
    }
    prevInsn = insn;
    prevOp = op;
    entries.push({ insn, op, len, hash });
  }
  return entries;
}

/** 可打印 ASCII 字节 → 字符串（元数据载荷的读侧；`stored ^ 0xFF` 之后是原始 ASCII） */
function decodeAsciiBytes(bytes: Uint8Array): string {
  let out = '';
  for (let i = 0; i < bytes.length; i += 1) {
    const b = bytes[i];
    if (b < 0x20 || b > 0x7e) {
      throw new Error(`元数据载荷必须是可打印 ASCII（偏移 ${i} 的字节 0x${b.toString(16)} 不在 0x20..0x7e）`);
    }
    out += String.fromCharCode(b);
  }
  return out;
}

/** 原始（已 `^0xFF` 还原的）字节是否以元数据前缀开头 */
function startsWithMagic(raw: Uint8Array): boolean {
  if (raw.length < UTF8_METADATA_MAGIC.length) return false;
  for (let i = 0; i < UTF8_METADATA_MAGIC.length; i += 1) {
    if (raw[i] !== UTF8_METADATA_MAGIC.charCodeAt(i)) return false;
  }
  return true;
}

/**
 * 原始（未 XOR 的）字符串字节 → 元数据；不是 `@amayui-utf8;…` ⇒ `null`。
 * ★ 这是 `disassemble` 预扫与 `readUtf8Metadata` 共用的那道门：前缀命中之后**整条载荷都必须是 ASCII**，
 *   否则抛错（那是"看起来像元数据、其实是坏数据"，⛔ 不许退化成普通 comment）。
 * @throws 前缀命中但载荷不是 canonical ASCII / 语法或版本不合法
 */
export function parseUtf8MetadataBytes(raw: Uint8Array): { payload: string; entries: Utf8Entry[] } | null {
  if (!startsWithMagic(raw)) return null;
  const payload = decodeAsciiBytes(raw);
  return { payload, entries: parseUtf8Metadata(payload) };
}

/**
 * 从 BIN 读第 0 条 comment 的元数据（**纯函数**，给工具 / 测试 / C++ 侧对照用）。
 *
 * 判据：v4 头之后第一条指令必须是 `0x1A7`、`argc 1`、`type 2`，且它的字符串载荷以 `@amayui-utf8;` 开头。
 * 任一不成立 ⇒ `null`（普通 BIN / 普通首条 comment）；**前缀命中但载荷不合法** ⇒ 抛错。
 *
 * @throws 文件太短 / 头不认识 / 字符串区越界 / 没有 `0xFF` 终止符 / 载荷不是 canonical ASCII 元数据
 */
export function readUtf8Metadata(bin: Uint8Array): Utf8Metadata | null {
  if (!(bin instanceof Uint8Array)) throw new Error('readUtf8Metadata: bin 必须是 Uint8Array（Buffer 是它的子类）');
  const header = readHeader(bin);
  if (header.isVer5) return null;
  const headerLen = header.length;
  if (bin.length < headerLen + 12) return null;
  const rd = new ByteReader(bin);
  if (rd.u32(headerLen) !== 0x1a7 || rd.u32(headerLen + 4) !== 2) return null;
  const stringOffset = headerLen + rd.u32(headerLen + 8) * 4;
  if (stringOffset >= bin.length) {
    throw new Error(`元数据 comment 的字符串偏移 0x${stringOffset.toString(16)} 越界（文件 ${bin.length} 字节）`);
  }
  const term = bin.indexOf(0xff, stringOffset);
  if (term < 0) throw new Error('元数据 comment 的字符串没有 0xFF 终止符（文件被截断，或 offset 指向了别处）');
  const stored = bin.subarray(stringOffset, term);
  const raw = new Uint8Array(stored.length);
  for (let i = 0; i < stored.length; i += 1) raw[i] = stored[i] ^ 0xff;
  const parsed = parseUtf8MetadataBytes(raw);
  if (parsed === null) return null;
  return { payload: parsed.payload, entries: parsed.entries, stringOffset };
}

// ───────────────────────────────────────────────────────── UTF-8 编解码（两个方向都自持）

/**
 * 字符串 → UTF-8 字节。
 *
 * ★ 拒绝三件事（都是"静默写坏"的来源）：
 * 1. **孤立代理**（`U+D800–U+DFFF`）：`TextEncoder` 会静默替换成 `U+FFFD` ⇒ 编出来的字节不是原文。
 * 2. `U+0000`：UTF-8 的 `0x00` 异或后是 `0xFF`，那是 v4 字符串区的**终止符** ⇒ 写进去会截断。
 * 3. `U+FEFF`：不可见、且解码侧对 BOM 有歧义 ⇒ 拒绝比"猜"安全。
 *
 * @throws 上述三种码位
 */
export function encodeUtf8(text: string): Uint8Array {
  if (typeof text !== 'string') throw new Error('encodeUtf8: text 必须是 string');
  const out: number[] = [];
  for (let i = 0; i < text.length;) {
    const cp = text.codePointAt(i) as number;
    if (cp >= 0xd800 && cp <= 0xdfff) {
      throw new Error(`u"…" 含孤立代理 U+${cp.toString(16).toUpperCase()}（UTF-16 半对，必须先配成代理对；⛔ 不静默替换成 U+FFFD）`);
    }
    if (cp === 0) throw new Error('u"…" 含 U+0000（0x00 异或后是 0xFF = 字符串终止符，会截断字符串区）');
    if (cp === 0xfeff) throw new Error('u"…" 含 U+FEFF（BOM / 零宽不换行，不可见且解码有歧义）');
    if (cp < 0x80) {
      out.push(cp);
    } else if (cp < 0x800) {
      out.push(0xc0 | (cp >> 6), 0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      out.push(0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
    } else {
      out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
    }
    i += cp > 0xffff ? 2 : 1;
  }
  return Uint8Array.from(out);
}

/** 解一个码位；不是合法 UTF-8 首字节 / 截断 / 非后继 / overlong / 越界 / 代理 ⇒ `null` */
function decodeCodePoint(bytes: Uint8Array, at: number): { cp: number; size: number } | null {
  const b0 = bytes[at];
  let cp: number;
  let size: number;
  if (b0 < 0x80) return { cp: b0, size: 1 };
  if (b0 >= 0xc2 && b0 <= 0xdf) { cp = b0 & 0x1f; size = 2; }
  else if (b0 >= 0xe0 && b0 <= 0xef) { cp = b0 & 0x0f; size = 3; }
  else if (b0 >= 0xf0 && b0 <= 0xf4) { cp = b0 & 0x07; size = 4; }
  else return null;
  if (at + size > bytes.length) return null;
  for (let k = 1; k < size; k += 1) {
    const b = bytes[at + k];
    if ((b & 0xc0) !== 0x80) return null;
    cp = (cp << 6) | (b & 0x3f);
  }
  // overlong（最短形式）与码位上界 / 代理区
  if (size === 2 && cp < 0x80) return null;
  if (size === 3 && cp < 0x800) return null;
  if (size === 4 && cp < 0x10000) return null;
  if (cp > 0x10ffff) return null;
  if (cp >= 0xd800 && cp <= 0xdfff) return null;
  return { cp, size };
}

/**
 * UTF-8 字节 → 字符串（**strict**：非法 UTF-8 / `U+0000` / `U+FEFF` 都抛错，并带字节偏移）。
 * @throws 非法 UTF-8（含 overlong / 截断 / 代理 / 越界）或禁用的码位
 */
export function decodeUtf8(bytes: Uint8Array): string {
  let out = '';
  let p = 0;
  while (p < bytes.length) {
    const one = decodeCodePoint(bytes, p);
    if (one === null) {
      throw new Error(`u"…" 不是合法 UTF-8：偏移 ${p} 的字节 0x${bytes[p].toString(16)} 起不是一个合法码位`);
    }
    if (one.cp === 0) throw new Error(`u"…" 含 U+0000（偏移 ${p}）`);
    if (one.cp === 0xfeff) throw new Error(`u"…" 含 U+FEFF（偏移 ${p}；BOM / 零宽不换行）`);
    out += String.fromCodePoint(one.cp);
    p += one.size;
  }
  return out;
}

/**
 * UTF-8 字节 → 字符串（**诊断档**：非法处替换成 `U+FFFD`，不抛错）。
 * ★ 只在 `disassemble({strict:false})` 里用 —— 产出的文本**不保证可往返**，所以必须同时记 `report`。
 */
export function decodeUtf8Lossy(bytes: Uint8Array): string {
  let out = '';
  let p = 0;
  while (p < bytes.length) {
    const one = decodeCodePoint(bytes, p);
    if (one === null) {
      out += '\uFFFD';
      p += 1;
      continue;
    }
    out += one.cp === 0 || one.cp === 0xfeff ? '\uFFFD' : String.fromCodePoint(one.cp);
    p += one.size;
  }
  return out;
}
