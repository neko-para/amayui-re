/**
 * tools/lib/adv-overlay.mjs — **ADV 日文 / 页 / 站点**反查索引的纯函数核（**无 I/O**）
 *
 * 分层（`tools/README.md` §0）：本文件不认识 argv、不打印、不读写文件；CLI 在
 * `tools/adv-overlay-index.mjs`。它只做三件事：
 *
 *   · **切页**：`wait-for-input`（opcode `0x72`，含在页尾）与 `0x71`（文本层请求：清空 + 复位文本游标，
 *     切在它之前）都是页边界；
 *   · **算 pos**：`pos = 0x3C + Σ(4 + argc*8)`，与 `dist/views/data/*.txt` 的 `label_%08x`
 *     和运行时 `Tick.now.pos` **同一个坐标系**；
 *   · **分组**：基线页 ⇄ 产物页按页对齐，产出"这一页的**有序片段 tokens**（`show-text` 字面量 /
 *     `display-furigana` 的 [主词, よみ]）+ 兼容视图 `japanese` / `furigana` + 产物侧 site
 *     （show-text / display-furigana / end-text-line 的 pos）"。
 *
 * ## 为什么要有 `tokens`（schema v2，v3 加 `line` / `font`）
 * v1 把 `show-text` 与 `display-furigana` 分成两个**独立数组**：插件 `japanese.join("")`
 * 就**丢掉了振り仮名的主词**（SN0000 第 0 页 ⇒ `二つの世界がして生まれた『』の…`，缺
 * `融合` / `ディル＝リフィーナ` / `三神戦争`）。`tokens` 是**基线页内行序**的单条序列：
 * `{kind:"text",text}`（show-text 字面量）与 `{kind:"ruby",word,reading}`（display-furigana）。
 * v3 再补两类：`{kind:"line"}`（`end-text-line` ⇒ 插件**按游戏原行**分行，⛔ 不再按宽度重排整串）
 * 与每页 / 每 script 的 `font` 元数据（字号 / 振り仮名字号 / 主色 / 副色的 raw 或 global 引用）。
 * `japanese` / `furigana` 保留为**兼容 / deprecated** 视图。
 *
 * ## 真源（⛔ 不在这里另造一套）
 * | 东西 | 真源 | 本文件怎么用 |
 * |---|---|---|
 * | 指令边界 / argc / 助记符 | `packages/age-format/src/asm/instruction-set.json`（经 `OPCODE_TABLE`） | `instructionForToken()` + `instructionByteLength()` |
 * | 行序空间 / 头 4 行 / label 定义 | `tools/lib/patch.mjs` 的 `rowsOf()` | 直接调用 |
 * | patch 顺序语义 | `tools/lib/patch.mjs` 的 `replay()` | **CLI** 调用；本文件只吃重放后的文本（测试里也会用 replay 造样本） |
 * | pos 原点 `0x3C` | `apps/emulator-lift/src/runtime/engine_marker.h` 的 `kScriptHeaderLen`（v4 = `0x20 + 0x1C`） | `SCRIPT_HEADER_LEN` |
 * | 页边界 opcode `0x72` | 指令表（`wait-for-input`）；调研 `research.md` §C.4.3 的 453/453 页数校验 | `WAIT_FOR_INPUT_OPCODE` |
 * | 页边界 opcode `0x71` | spec `62-adv-text.md` 的「文本层：矩形、原点、清空与画布」（清空画布 / 复位文本游标）；全量分布见 `.tmp/plugin-adv-overlay/adv-index-split-report.md` | `REQUEST_TEXT_OPCODE` |
 *
 * ## 为什么不用 `patch` 的 `i` 当日文键
 * `i` 是**行内容锚**（`diffRows` 的锚），译文合并 / 拆行时 diff 只能把"下一句"挂到当前 anchor
 * ⇒ `(i → 日文)` 会错位（实证见 `research.md` §C.4.2 的 SN0000 901–905 窗口）。
 * 页级对齐能吸收"页内行数变化"（自动折行 / 合并 / 插入），而"页数变化"会**诚实失败**（`mismatch`）。
 *
 * ## 本文件对"行"的假设（⛔ 变了就要改这里，不要在别处猜）
 * 1. `rows` 是 `rowsOf(text).raw` 的形态：**已去行尾注释、已 trim、不含 label 定义行**。
 * 2. 一行的第一个空白分隔 token 是助记符或 `iXXX`（`instructionForToken()` 两种都认）。
 * 3. 字符串字面量是**双引号**包起来的一段；反汇编器原样写出、不做转义（`disassemble.mts` 的
 *    `disassembleInstruction()`），但这里**额外**接受 `\\` / `\"` / `\n` / `\r` / `\t` / `\0` /
 *    `\xNN` / `\uNNNN` 转义（patch 载荷或手写行可能出现）。代价：一行里若真有"反斜杠 + 字母"
 *    的原文，会被当转义解释 —— 本语料的 ADV 正文没有这种字符（实测 453 支 patch 脚本的基线视图里
 *    没有含 `\` 的字面量；读数见 `.tmp/plugin-adv-overlay/index-report.md`）。
 */

import {
  OPCODE_TABLE,
  instructionByteLength,
  instructionForToken,
  opcodeLabel,
} from '@amayui/age-format/src/asm/index.mts';

import { rowsOf } from './patch.mjs';

/** `pos` 的坐标系原点 = 脚本头长度（`engine_marker.h` 的 `kScriptHeaderLen`；v5 的 `0x44` 在本语料零出现）。 */
export const SCRIPT_HEADER_LEN = 0x3c;

/** 切页符：`wait-for-input`（含在该页页尾；紧跟它的 `end-text-line` 也归该页，见 `splitPages()`）。 */
export const WAIT_FOR_INPUT_OPCODE = 0x72;

/**
 * 切页符：`0x71`（文本层请求：清空该层画布 + 把文本游标复位到原点；spec `62-adv-text.md` 的
 * 「文本层：矩形、原点、清空与画布」）。切在它**之前**：复位归下一条消息。指令表里它没有名字
 * （反汇编写 `i071`）。
 */
export const REQUEST_TEXT_OPCODE = 0x71;
export const SHOW_TEXT_OPCODE = 0x6e;
export const END_TEXT_LINE_OPCODE = 0x6f;
export const DISPLAY_FURIGANA_OPCODE = 0x196;

/** 字体对象的四个设置入口（元数据扫描用；见 `fontStateOf()`）。 */
export const FONT_SIZE_OPCODE = 0x75;
export const RUBY_SIZE_OPCODE = 0x197;
export const MAIN_COLOR_OPCODE = 0x76;
export const SUB_COLOR_OPCODE = 0x77;

/** 字体对象建立时的缺省（spec `60-ops-forward`：A 支 24 / B 支 8；`60-ops-render`：主色白 / 副色黑）。 */
export const DEFAULT_FONT_SIZE = 24;
export const DEFAULT_RUBY_SIZE = 8;
export const DEFAULT_MAIN_COLOR = Object.freeze({ kind: 'literal', value: 0xffffff });
export const DEFAULT_SUB_COLOR = Object.freeze({ kind: 'literal', value: 0x000000 });

/** 进 `sites` 的三条 ADV 文本指令（恰好是 patch 里被替换 / 插入的那些行）。 */
export const TEXT_MNEMONICS = Object.freeze(['show-text', 'display-furigana', 'end-text-line']);

const TEXT_SET = new Set(TEXT_MNEMONICS);

/** 一行里的 token（第一个空白分隔段）。 */
const tokenOf = (line) => String(line ?? '').trim().split(/\s+/, 1)[0];

/**
 * 一行 → 指令表条目；未知 token 直接抛（静默跳过会让 pos 整段错位）。
 * @param {string} line
 * @returns {import('@amayui/age-format/src/asm/opcodes.mts').OpcodeDef}
 */
export function instructionOf(line) {
  const token = tokenOf(line);
  if (token === '') throw new Error(`空行没有指令：${JSON.stringify(line)}`);
  const def = instructionForToken(OPCODE_TABLE, token);
  if (!def) throw new Error(`指令表里没有 \`${token}\`（行：${line}）—— 指令集换了？`);
  return def;
}

/** 助记符（未命名 opcode 退化成 `iXXX`，与反汇编输出一致）。 */
export function mnemonic(line) {
  return opcodeLabel(instructionOf(line));
}

/** opcode（十进制）。 */
export function opcodeOf(line) {
  return instructionOf(line).opcode;
}

/** argc（只由指令表定；⛔ 不数空格、不按字符串长度猜）。 */
export function argc(line) {
  return instructionOf(line).argc;
}

/**
 * 从**反汇编视图**解析 ADV 文本层的几何 + 默认层规则（构建期、纯函数）。
 *
 * 证据（只认这两份基线视图里的**指令**，⛔ 不按脚本名猜）：
 *   · `SYSTEM4.BIN` 的 `i070`（层矩形：层, 宽, 高, 左, 上）、`i079`（文本原点）、
 *     `i303`（对齐模式 / 基准）—— 全部是十六进制操作数（反汇编器不带 `0x`）。
 *   · `SYSTEM4.BIN` 的 `i1c1 <层> <宽> <高>` = 文本区的**宽 / 高拷贝**（折行的右界就是这份宽，
 *     不是 `i070` 的层宽）：操作数可以是字面量，也可以是前面 `add` / `sub` 算出来的
 *     `(local-int N)` ⇒ 这里做一次**常量折叠**（见下面的 `scanLocals`）。折叠不出来 ⇒ **不写**该字段
 *     （⛔ 不猜：插件那一侧会退回层宽 `w`）。
 *   · `CALLBACK_LOAD.BIN` 的 `i080 <层>` 两支：条件 = 前面最近的
 *     `eq (local-int N) (global-int G) V`，`jcc` 的「不跳」支写第一支、跳转支写第二支。
 *     ⇒ 运行期读 `global-int G` 与 `V` 比较即可选层（本作实测 SN0000 = 6 / 普通对话 = 1）。
 *   · `CALLBACK_LOAD.BIN` 的 `i303 1 0 0` 补上系统表没写的层 1 对齐对。
 *
 * 返回 `null`：两份视图缺一 / 形状不符（调用方**不写** `advLayout`，插件会退回 `adv.rect`）。
 *
 * @param {string} system4Text `SYSTEM4.BIN.txt` 全文
 * @param {string} callbackLoadText `CALLBACK_LOAD.BIN.txt` 全文
 * @returns {{layerRule: object|null, layers: Record<string, object>}|null}
 */
export function parseAdvLayout(system4Text, callbackLoadText) {
  if (typeof system4Text !== 'string' || typeof callbackLoadText !== 'string') return null;
  /** @type {Map<number, object>} */
  const layers = new Map();
  const ensure = (layer) => {
    let item = layers.get(layer);
    if (!item) {
      item = { layer, x: 0, y: 0, w: 0, h: 0, originX: 0, originY: 0, alignMode: 0, alignBase: 0 };
      layers.set(layer, item);
    }
    return item;
  };
  // 反汇编操作数 = 十六进制、不带 0x；负数写 `-1`。
  const hex = (token) => {
    const n = Number.parseInt(String(token), 16);
    return Number.isFinite(n) ? n : null;
  };
  /**
   * `local-int` 的已知值（**每份视图各一张表**：两支脚本的 local 不是同一组格子）。
   *
   * 只认两种写法：`(local-int N)`（查表）与十六进制字面量。查不到 ⇒ `null`（⛔ 不当 0）。
   * ★ 为什么只在**本视图的行序**里折：`i1c1` 的三个操作数可以是前面 `add` / `sub` 的结果
   *   （本作 `SYSTEM4` 的 `local 0 = 24 + 32a` / `local 1 = f + 82`），而 `local` 是**运行时**格子；
   *   把它当常量需要"这几行之间没人改过它"这个前提 —— 下面 `applyLine` 用**写者清空**来守：
   *   任何以 `(local-int N)` 为目的地的其它指令 ⇒ 该格变**未知**（删表项），⛔ 不沿用旧值。
   * @type {Map<number, number>}
   */
  let scanLocals = new Map();
  const localRef = /^\(local-int\s+([0-9a-fA-F]+)\)$/;
  /**
   * 把一行拆成「助记符 + 操作数」。★ 反汇编的**间接操作数本身含空格**
   * （`(local-int 0)` / `(global-int 3f36)`）⇒ 不能只用 `split(/\s+/)`：那会把一个操作数拆成两段，
   * 于是 `i1c1 1 (local-int 0) (local-int 1)` 会被读成 4 个操作数。
   * @param {string} line
   * @returns {string[]}
   */
  const operandTokens = (line) => {
    const text = String(line);
    const out = [];
    let i = 0;
    while (i < text.length) {
      while (i < text.length && /\s/.test(text[i])) i += 1;
      if (i >= text.length) break;
      if (text[i] === '(') {
        const close = text.indexOf(')', i);
        if (close < 0) {
          out.push(text.slice(i));
          break;
        }
        out.push(text.slice(i, close + 1));
        i = close + 1;
        continue;
      }
      let j = i;
      while (j < text.length && !/\s/.test(text[j])) j += 1;
      out.push(text.slice(i, j));
      i = j;
    }
    return out;
  };
  /** 一个操作数的值：`(local-int N)` 查表、十六进制字面量直接解析，其余 ⇒ `null`。 */
  const operandValue = (token) => {
    const m = localRef.exec(String(token));
    if (!m) return hex(token);
    const id = Number.parseInt(m[1], 16);
    return scanLocals.has(id) ? scanLocals.get(id) : null;
  };
  const applyLine = (line, mergeOnly) => {
    const parts = operandTokens(line);
    const op = parts[0];
    // ── `local-int` 表：`add` / `sub` 是本作唯一的两种写形态；其余写形态 ⇒ 值变未知 ──
    const dst = parts.length >= 2 ? localRef.exec(parts[1]) : null;
    if (dst) {
      const id = Number.parseInt(dst[1], 16);
      const a = parts.length >= 4 ? operandValue(parts[2]) : null;
      const b = parts.length >= 4 ? operandValue(parts[3]) : null;
      if ((op === 'add' || op === 'sub') && a !== null && b !== null) {
        scanLocals.set(id, op === 'add' ? a + b : a - b);
      } else {
        scanLocals.delete(id);
      }
    }
    if (op === 'i1c1' && parts.length >= 4) {
      // 文本区的宽 / 高拷贝（层内坐标、未缩放）。只写到**已经存在**的层（⛔ 不造幽灵层）。
      const layer = hex(parts[1]);
      if (layer === null || !layers.has(layer)) return;
      const item = layers.get(layer);
      const textRight = operandValue(parts[2]);
      const textBottom = operandValue(parts[3]);
      if (textRight !== null) item.textRight = textRight;
      if (textBottom !== null) item.textBottom = textBottom;
    } else if (op === 'i070' && parts.length >= 6) {
      const layer = hex(parts[1]);
      const w = hex(parts[2]);
      const h = hex(parts[3]);
      const x = hex(parts[4]);
      const y = hex(parts[5]);
      if ([layer, w, h, x, y].some((v) => v === null)) return;
      if (mergeOnly && !layers.has(layer)) return;
      Object.assign(ensure(layer), { x, y, w, h });
    } else if (op === 'i079' && parts.length >= 4) {
      const layer = hex(parts[1]);
      const originX = hex(parts[2]);
      const originY = hex(parts[3]);
      if ([layer, originX, originY].some((v) => v === null)) return;
      if (mergeOnly && !layers.has(layer)) return;
      Object.assign(ensure(layer), { originX, originY });
    } else if (op === 'i303' && parts.length >= 4) {
      const layer = hex(parts[1]);
      const alignMode = hex(parts[2]);
      const alignBase = hex(parts[3]);
      if ([layer, alignMode, alignBase].some((v) => v === null)) return;
      if (mergeOnly && !layers.has(layer)) return;
      Object.assign(ensure(layer), { alignMode, alignBase });
    }
  };
  for (const line of system4Text.split(/\r?\n/)) applyLine(line, false);

  // `CALLBACK_LOAD` 是**另一支脚本**：它的 `local-int` 与 `SYSTEM4` 不是同一组格子 ⇒ 换表重来。
  scanLocals = new Map();

  // `CALLBACK_LOAD`：默认层两支 + 系统表没写的对齐对（只补已有的层，⛔ 不新建）。
  const cbLines = callbackLoadText.split(/\r?\n/);
  for (const line of cbLines) {
    if (/^\s*i303\s/.test(line)) applyLine(line, true);
  }
  const i080 = [];
  cbLines.forEach((line, index) => {
    if (/^\s*i080\s+\S+/.test(line)) i080.push({ index, layer: hex(line.trim().split(/\s+/)[1]) });
  });
  let layerRule = null;
  if (i080.length >= 2 && i080.every((it) => it.layer !== null)) {
    // 条件 = 第一条 i080 之前最近的 `eq (local-int …) (global-int G) V`。
    let cond = null;
    for (let i = i080[0].index - 1; i >= 0 && i >= i080[0].index - 8; --i) {
      const m = /^\s*eq\s+\(local-int\s+\d+\)\s+\(global-int\s+(\S+)\)\s+(\S+)\s*$/.exec(cbLines[i]);
      if (m) {
        const globalInt = hex(m[1]);
        const equals = hex(m[2]);
        if (globalInt !== null && equals !== null) cond = { globalInt, equals };
        break;
      }
    }
    if (cond) {
      layerRule = {
        globalInt: cond.globalInt,
        equals: cond.equals,
        // ★ `jcc cond -1 <label>` = 条件为假才跳 ⇒ 第一支 = 条件成立时的层。
        whenTrue: i080[0].layer,
        whenFalse: i080[1].layer,
      };
    }
  }
  if (layers.size === 0) return null;
  const out = {};
  for (const layer of [...layers.keys()].sort((a, b) => a - b)) out[String(layer)] = layers.get(layer);
  return { layerRule, layers: out };
}

/**
 * 从视图目录读两份基线反汇编并解析 `advLayout`（构建期 I/O；仅 CLI 调用）。
 * 缺文件 / 解析不出 ⇒ `null`（⛔ 不抛：索引其余部分仍然可用）。
 *
 * @param {string} viewDir `dist/views/data`
 * @param {(p:string)=>string} readFile 读文本的函数（由 CLI 传 `fs.readFileSync`）
 */
export function advLayoutFromViews(viewDir, readFile) {
  try {
    const system4 = readFile(`${viewDir}/SYSTEM4.BIN.txt`);
    const callback = readFile(`${viewDir}/CALLBACK_LOAD.BIN.txt`);
    return parseAdvLayout(system4, callback);
  } catch {
    return null;
  }
}
export function byteLength(line) {
  return instructionByteLength(instructionOf(line));
}

/** 字符串字面量的原文（含转义序列，未解码）。 */
const LITERAL_RE = /"((?:[^"\\]|\\.)*)"/g;

/**
 * 字面量转义的解码。只认下面这几类；其余 `\x` 原样保留**被转义的那个字符**
 * （例如 `\q` → `q`），因为反汇编器本来就不写转义，出现未知转义时更可能是人手写错而不是原文。
 * @param {string} raw
 */
export function unescapeLiteral(raw) {
  return String(raw).replace(/\\(x[0-9a-fA-F]{2}|u[0-9a-fA-F]{4}|[\s\S])/g, (m, e) => {
    if (e.length === 3 && (e[0] === 'x' || e[0] === 'X')) return String.fromCharCode(parseInt(e.slice(1), 16));
    if (e.length === 5 && (e[0] === 'u' || e[0] === 'U')) return String.fromCharCode(parseInt(e.slice(1), 16));
    switch (e) {
      case 'n': return '\n';
      case 'r': return '\r';
      case 't': return '\t';
      case '0': return '\0';
      case '\\': return '\\';
      case '"': return '"';
      default: return e;
    }
  });
}

/**
 * 一行里的**全部**字符串字面量（已解码）。字符串里的空格 / 日文 / 转义都按字面量边界处理。
 * @param {string} line
 * @returns {string[]}
 */
export function literals(line) {
  const out = [];
  const text = String(line ?? '');
  LITERAL_RE.lastIndex = 0;
  let m;
  while ((m = LITERAL_RE.exec(text)) !== null) out.push(unescapeLiteral(m[1]));
  return out;
}

/**
 * 一行里的第一个字符串字面量（已解码）；没有 ⇒ `null`。
 * `show-text` / `display-furigana` 的正文都用它取。
 * @param {string} line
 * @returns {string|null}
 */
export function literal(line) {
  return literals(line)[0] ?? null;
}

/** 这条指令是不是 ADV 文本指令（`sites` 的取数集合）。 */
export function isTextMnemonic(name) {
  return TEXT_SET.has(name);
}

/** 一行里助记符之后的**整段操作数原文**（去首尾空白；没有 ⇒ 空串）。 */
function operandTextOf(line) {
  const text = String(line ?? '').trim();
  const space = text.search(/\s/);
  return space < 0 ? '' : text.slice(space).trim();
}

/**
 * 解析一个**字面量整型**操作数（反汇编器写十六进制、不带 `0x`；`0` 也是十六进制）。
 * 不是纯十六进制 ⇒ `null`。
 *
 * @param {string} raw
 * @returns {number|null}
 */
function hexOperand(raw) {
  const text = String(raw).trim();
  if (!/^[0-9a-fA-F]+$/.test(text)) return null;
  const value = Number.parseInt(text, 16);
  return Number.isFinite(value) ? value : null;
}

/**
 * 解析 `0x76` / `0x77` 的颜色操作数（spec `60-ops-scalar`：操作数可以是字面量，也可以是
 * `(global-int X)`）。**构建期只保留 raw / global 引用，不猜最终 RGB**：
 *
 *   · `i076 ffffff`         ⇒ `{kind:"literal", value:0xffffff}`
 *   · `i076 (global-int f807b)` ⇒ `{kind:"global", globalInt:0xf807b}`
 *
 * 其它形态（理论不可达：全量 941 支视图 0 例）⇒ `null`（调用方保留旧值，⛔ 不猜）。
 *
 * @param {string} raw
 * @returns {{kind:'literal',value:number}|{kind:'global',globalInt:number}|null}
 */
export function parseColorOperand(raw) {
  const text = String(raw).trim();
  const global = /^\(global-int\s+([0-9a-fA-F]+)\)$/.exec(text);
  if (global) {
    const globalInt = Number.parseInt(global[1], 16);
    return Number.isFinite(globalInt) ? { kind: 'global', globalInt } : null;
  }
  const value = hexOperand(text);
  return value === null ? null : { kind: 'literal', value };
}

/** 字体元数据的初始状态（引擎建立字体对象时的缺省；见上面的常量）。 */
function defaultFontState() {
  return {
    fontSize: DEFAULT_FONT_SIZE,
    rubySize: DEFAULT_RUBY_SIZE,
    mainColor: { ...DEFAULT_MAIN_COLOR },
    subColor: { ...DEFAULT_SUB_COLOR },
  };
}

/** 深拷贝一份字体元数据（页 / 脚本各存一份，⛔ 不共享可变对象）。 */
function cloneFont(font) {
  return {
    fontSize: font.fontSize,
    rubySize: font.rubySize,
    mainColor: { ...font.mainColor },
    subColor: { ...font.subColor },
  };
}

/**
 * 把一行**字体设置指令**应用到 `font`（原地）；不是四条之一 / 操作数无法表示 ⇒ 不动。
 *
 * @param {{fontSize:number,rubySize:number,mainColor:object,subColor:object}} font
 * @param {string} line
 * @returns {boolean} 是否真的改了一项
 */
function applyFontLine(font, line) {
  const opcode = instructionOf(line).opcode;
  if (opcode === FONT_SIZE_OPCODE) {
    const value = hexOperand(operandTextOf(line));
    if (value === null) return false;
    font.fontSize = value;
    return true;
  }
  if (opcode === RUBY_SIZE_OPCODE) {
    const value = hexOperand(operandTextOf(line));
    if (value === null) return false;
    font.rubySize = value;
    return true;
  }
  if (opcode === MAIN_COLOR_OPCODE) {
    const color = parseColorOperand(operandTextOf(line));
    if (color === null) return false;
    font.mainColor = color;
    return true;
  }
  if (opcode === SUB_COLOR_OPCODE) {
    const color = parseColorOperand(operandTextOf(line));
    if (color === null) return false;
    font.subColor = color;
    return true;
  }
  return false;
}

/** 一行是不是四条字体设置指令之一（不看操作数是否能表示）。 */
function isFontLine(line) {
  const opcode = instructionOf(line).opcode;
  return (
    opcode === FONT_SIZE_OPCODE ||
    opcode === RUBY_SIZE_OPCODE ||
    opcode === MAIN_COLOR_OPCODE ||
    opcode === SUB_COLOR_OPCODE
  );
}

/**
 * 给一串**连续指令行**算绝对 `pos`。
 *
 * `pos[0] = from`（缺省 `0x3C`）；之后每行加 `4 + argc*8`。返回的数组与输入**等长、同序**，
 * 每项 `{ pos, line, opcode, argc, mnemonic }`。
 *
 * ★ 一次算**整本**，不要按页调用：页的起点依赖前面所有页（按页调用会要求调用方自己维护 `from`）。
 *   想按页取，用返回数组的切片（`groupOfScript` 就是这么做的）。
 *
 * @param {string[]} rows `rowsOf(text).raw` 的形态
 * @param {{from?:number}} [opts]
 */
export function posOf(rows, opts = {}) {
  const from = opts.from ?? SCRIPT_HEADER_LEN;
  let pos = from;
  const out = [];
  for (const line of rows) {
    const def = instructionOf(line);
    out.push({ pos, line, opcode: def.opcode, argc: def.argc, mnemonic: opcodeLabel(def) });
    pos += instructionByteLength(def);
  }
  return out;
}

/**
 * 切页：页 = 从上一页结束到**下一个 `wait-for-input`（含）**，或者到**下一个 `0x71`（不含）**，
 * 并且**把紧跟 `wait-for-input` 的 `end-text-line` 也收进这一页**。
 *
 * ★ 为什么要收 `0x72` 的尾巴（2026-11-28 实证）：`0x72` 是**行内**的等待，下一拍的 `0x6f` 才结束这一行。
 *   全量 941 支基线视图里 `wait-for-input` 出现 **30,204 次，30,204 次的下一条都是
 *   `end-text-line`**（0 条例外）。若把 `end-text-line` 留给下一页，SN0000 第 0 页就只剩
 *   2 个行结束（第三行的 `0x6f` 在下一页），叠层会少一行 / 多一个空行。
 *   把尾巴收进来后：页数不变，`sites` 只把那个 `end-text-line` 的 pos 从第 k+1 页挪到第 k 页
 *   （它是屏幕上第 k 页那一行的结束，本来就属于第 k 页）。
 *
 * ★ 为什么 `0x71` 也是页边界（2026-11-29 实证）：`0x71` 清空文本层并把文本游标复位到原点
 *   ⇒ 它之后的第一条 `show-text` 是**新的消息**，不可能和它之前的正文同屏。同一份 `wait` 页里
 *   可以有多条消息（SG0012：两条消息之间没有 `0x72`，但有 `i071 8 / 2 / 1`），只按 `0x72` 切会把
 *   它们并成一个 hover group。切在 `0x71` **之前**（复位跟着新消息），空页照旧被 `groupOfScript()`
 *   跳过。全量读数：941 支里 340 支含 `0x71`（90,713 条，层号 1 / 2 / 8 各约 30,2xx）；453 支有
 *   patch 的脚本基线 / 产物两侧页数 **453/453 相等**（含 patch 自己插入 `0x71` 的 SG0132 / SG1625）。
 *   19 个"首末文本之间夹 0x71"的旧页**全部**是 `end-text-line` 之后接 `i071`（= 两条消息的分界），
 *   没有一条是同一行内部（证据见 `.tmp/plugin-adv-overlay/adv-index-split-report.md`）。
 *
 * 末尾没有切页符的残余行也算一页（只有非空才 push）；连续两个 `wait-for-input` 会产生两页
 * （第二个若是页尾、后面没有 `end-text-line`，第二页只有它自己）。页数必须**逐页对齐**。
 *
 * @param {string[]} rows `rowsOf(text).raw` 的形态
 * @returns {string[][]}
 */
export function splitPages(rows) {
  const pages = [];
  let cur = [];
  for (let i = 0; i < rows.length; i += 1) {
    const line = rows[i];
    const opcode = instructionOf(line).opcode;
    // `0x71` 切在它之前（清空 / 复位归下一条消息）；已经在页首 ⇒ 不产空页。
    if (opcode === REQUEST_TEXT_OPCODE && cur.length) {
      pages.push(cur);
      cur = [];
    }
    cur.push(line);
    if (opcode === WAIT_FOR_INPUT_OPCODE) {
      // `0x72` 之后的 `0x6f` 属于同一行（见上）；只吞紧跟的 `end-text-line`，别的不动。
      while (i + 1 < rows.length && instructionOf(rows[i + 1]).opcode === END_TEXT_LINE_OPCODE) {
        i += 1;
        cur.push(rows[i]);
      }
      pages.push(cur);
      cur = [];
    }
  }
  if (cur.length) pages.push(cur);
  return pages;
}

/**
 * 基线 label 校验：**每个 label 定义行紧邻的下一条指令的累加 pos 必须等于该 label 的地址**
 * （`dist/views/data/*.txt` 的 `label_%08x` 与 `instr_hook.h` 的 pos 同坐标）。
 *
 * 文件末尾的 label（`defsBefore[rows]`）单独计数：它没有"下一条指令"，只能对 `endPos`。
 * 研究读数（`research.md` §C.4.3）只算前者：SN0000 = 436/436。
 *
 * @param {string} text 反汇编文本（`disassemble()` 的输出）
 * @returns {{checked:number, bad:number, examples:Array<object>, endChecked:number, endBad:number, endPos:number}}
 */
export function labelCheck(text) {
  const R = rowsOf(text);
  const pos = posOf(R.raw);
  let checked = 0;
  let bad = 0;
  const examples = [];
  for (let i = 0; i < R.raw.length; i += 1) {
    for (const id of R.defsBefore[i]) {
      const want = parseInt(R.idToAddr.get(id), 16);
      const got = pos[i].pos;
      checked += 1;
      if (got !== want) {
        bad += 1;
        if (examples.length < 3) examples.push({ row: i, addr: R.idToAddr.get(id), pos: got, line: R.raw[i] });
      }
    }
  }
  let endPos = SCRIPT_HEADER_LEN;
  if (pos.length) endPos = pos[pos.length - 1].pos + byteLength(R.raw[R.raw.length - 1]);
  let endChecked = 0;
  let endBad = 0;
  for (const id of R.defsBefore[R.raw.length]) {
    endChecked += 1;
    if (parseInt(R.idToAddr.get(id), 16) !== endPos) endBad += 1;
  }
  return { checked, bad, examples, endChecked, endBad, endPos };
}

/**
 * 从一页的基线行里取**有序片段**（tokens）与兼容视图（japanese / furigana）。
 *
 * ★ **顺序 = 基线页内行序**（⛔ 不是"先所有 show-text 再所有 display-furigana"）：SN0000 第 0 页
 *   是 text("二つの世界が") → ruby("融合","ゆうごう") → text("して生まれた『") → …
 * ★ **只收字面量**：存在 `show-text <layer> (global-string d5d)` 这种"正文来自全局字符串、
 *   这一行没有字面量"的形态。这类行不贡献 token / `japanese`（索引只承诺"这一页的日文**字面量**"），
 *   但它的 site 仍进 `sites` —— 宿主命中它时能拿到本页其余字面量，不会因为一条全局串把整页吞掉。
 *   `display-furigana` 不足 2 个字面量的按"无法表示"跳过（既不进 tokens，也不进 furigana）。
 * ★ **`end-text-line` 进一个 `{kind:"line"}` token**（schema v3）：它不贡献任何字符，只把当前行
 *   封口；插件据此**按游戏原行**分行，⛔ 不再按宽度把整串重排。连续多个 `end-text-line` ⇒ 多个
 *   line token（空行也是行，⛔ 不合并）。
 *
 * @param {string[]} pageRows
 * @returns {{japanese:string[], furigana:string[][], tokens:Array<
 *   {kind:'text',text:string}|{kind:'ruby',word:string,reading:string}|{kind:'line'}>}}
 */
function pageText(pageRows) {
  const japanese = [];
  const furigana = [];
  const tokens = [];
  for (const line of pageRows) {
    const name = mnemonic(line);
    if (name === 'show-text') {
      const s = literal(line);
      if (s !== null) {
        japanese.push(s);
        tokens.push({ kind: 'text', text: s });
      }
    } else if (name === 'display-furigana') {
      const pair = literals(line);
      // 半个振假名（主词或读音是全局串）无法用 [主词,よみ] 表示 ⇒ 跳过（不抛错：一条坏行不该
      // 让整本索引产不出来；页数 / site 仍然有效）。本语料零出现。
      if (pair.length === 2) {
        furigana.push([pair[0], pair[1]]);
        tokens.push({ kind: 'ruby', word: pair[0], reading: pair[1] });
      }
    } else if (name === 'end-text-line') {
      tokens.push({ kind: 'line' });
    }
  }
  return { japanese, furigana, tokens };
}

/**
 * **页级分组**（核心纯函数）。
 *
 * ```
 * baseRows   = rowsOf(baseText).raw     # 基线反汇编
 * resultRows = rowsOf(resultText).raw   # 重放后的反汇编（CLI 用 replay() 得到）
 * P_base = splitPages(baseRows); P_res = splitPages(resultRows)
 * len(P_base) != len(P_res) ⇒ mismatch（诚实失败；不按 min 截断）
 * page k:
 *   tokens   = 基线该页**按行序**的片段：show-text 字面量 → {kind:"text",text}；
 *              display-furigana 两字面量 → {kind:"ruby",word,reading}；
 *              end-text-line → {kind:"line"}（v3：按游戏原行分行）
 *   japanese = 基线该页 show-text 的字面量（按行序；兼容 / deprecated，= tokens 里 kind=text 的序列）
 *   furigana = 基线该页 display-furigana 的 [主词, よみ]（兼容 / deprecated，= tokens 里 kind=ruby 的序列）
 *   font     = 该页**第一个文本指令那一刻**的字体对象状态（见下）
 *   sites    = 产物该页 show-text / display-furigana / end-text-line 的 pos（按行序）
 * ```
 *
 * ★ **字体元数据的扫描规则**（v3；`0x75` / `0x197` / `0x76` / `0x77`）：
 *   1. 按**基线整本行序**走一遍，维护一份字体状态（初值 = 引擎缺省 24 / 8 / 白 / 黑）；
 *   2. 每进一页，先记下"页首状态"；页内遇到四条字体指令就更新状态；
 *   3. **页的元数据 = 该页第一个 `show-text` / `display-furigana` 那一刻的状态** ——
 *      这正是引擎"追加那一刻取字形样式"的口径（spec `62-adv-text` 的逐格条）。设置可能出现在
 *      页前（前面的页）或**页内、第一个文本之前**；SN0000 的 `i075 1e` / `i197 a` 就在第 0 页
 *      第 486 / 494 行，而第 0 页第一个 `show-text` 在 1209 行 ⇒ 页元数据取 30 / 10。
 *   4. 没有文本的页 ⇒ 元数据 = **页首状态**（没有可显示的字，取哪一刻都一样；只为字段齐全）。
 *   5. 第一个含文本的页的页元数据 = script 级元数据；整本没有文本 ⇒ script 级 = 走完后的状态。
 *   ★ **限制**：一页内若在第一个文本之后又改字体，本 schema 只有一个页级值（取第一个文本那一刻）；
 *     这类页会把"后半段的字体"记在下一页（若设置发生在页尾、下一文本在下一页）。全量读数见
 *     `.tmp/plugin-adv-overlay/adv-font-break-report.md`。
 *
 * ★ 产物页的 pos 由**整本** `posOf(resultRows)` 算出来再按页切片（页起点依赖前面的页）。
 * ★ 空页（既无 japanese/furigana/tokens 也无 sites）**不建 group**：它们没有可查的 site，留在索引里只是
 *   充数。group id 因此可能比物理页号小（`--describe` 里写明"id 是 group 序，不是物理页号"）。
 *
 * @param {{baseText:string, resultText:string, script:string}} ctx
 * @returns {{
 *   script:string, mismatch:boolean, basePages:number, resultPages:number, font:object,
 *   pages:Array<{id:number, japanese:string[], furigana:string[][],
 *                tokens:Array<{kind:'text',text:string}|{kind:'ruby',word:string,reading:string}|{kind:'line'}>,
 *                font:object, sites:number[]}>,
 *   siteToGroup:Record<string, number>, skippedPages:number
 * }}
 */
export function groupOfScript({ baseText, resultText, script }) {
  const B = rowsOf(baseText);
  const R = rowsOf(resultText);
  const basePages = splitPages(B.raw);
  const resultPages = splitPages(R.raw);
  const empty = {
    script,
    mismatch: true,
    basePages: basePages.length,
    resultPages: resultPages.length,
    font: defaultFontState(),
    pages: [],
    siteToGroup: {},
    skippedPages: 0,
  };
  if (basePages.length !== resultPages.length) return empty;

  const resultPos = posOf(R.raw);
  const pages = [];
  const siteToGroup = {};
  let skippedPages = 0;
  let cursor = 0;

  /** 字体状态（跨页累积；初值 = 引擎缺省）。 */
  const fontState = defaultFontState();
  /** script 级元数据：第一个含文本的页的页元数据。 */
  let scriptFont = null;

  /**
   * 走一页的行：更新字体状态，返回该页的元数据（第一个文本那一刻 / 页首）。
   *
   * @param {string[]} pageRows
   * @returns {{font:object, hasText:boolean}}
   */
  const pageFont = (pageRows) => {
    const start = cloneFont(fontState);
    let snapshot = null;
    let hasText = false;
    for (const line of pageRows) {
      if (!hasText && isTextMnemonic(mnemonic(line))) {
        hasText = true;
        snapshot = cloneFont(fontState);
      }
      if (isFontLine(line)) applyFontLine(fontState, line);
    }
    return { font: snapshot ?? start, hasText };
  };

  for (let k = 0; k < basePages.length; k += 1) {
    const where = `${script} 第 ${k} 页`;
    const { japanese, furigana, tokens } = pageText(basePages[k]);
    const font = pageFont(basePages[k]);
    if (scriptFont === null && font.hasText) scriptFont = cloneFont(font.font);
    const rowCount = resultPages[k].length;
    const slice = resultPos.slice(cursor, cursor + rowCount);
    cursor += rowCount;
    const sites = [];
    for (const item of slice) {
      if (!isTextMnemonic(item.mnemonic)) continue;
      if (Object.prototype.hasOwnProperty.call(siteToGroup, String(item.pos))) {
        throw new Error(`${where}：site pos 重复（${item.pos}）—— 两页共用同一个 pos？`);
      }
      sites.push(item.pos);
    }
    if (!japanese.length && !furigana.length && !sites.length) {
      skippedPages += 1;
      continue;
    }
    const id = pages.length;
    pages.push({ id, japanese, furigana, tokens, font: font.font, sites });
    for (const p of sites) siteToGroup[String(p)] = id;
  }
  if (cursor !== R.raw.length) {
    throw new Error(`${script}：产物页行数与结果行数不一致（${cursor} / ${R.raw.length}）—— 切页漏行`);
  }
  return {
    script,
    mismatch: false,
    basePages: basePages.length,
    resultPages: resultPages.length,
    font: scriptFont ?? cloneFont(fontState),
    pages,
    siteToGroup,
    skippedPages,
  };
}
