/**
 * tools/lib/adv-overlay.mjs — **ADV 日文 / 页 / 站点**反查索引的纯函数核（**无 I/O**）
 *
 * 分层（`tools/README.md` §0）：本文件不认识 argv、不打印、不读写文件；CLI 在
 * `tools/adv-overlay-index.mjs`。它只做三件事：
 *
 *   · **切页**：`wait-for-input`（opcode `0x72`）是页边界（含在页尾）；
 *   · **算 pos**：`pos = 0x3C + Σ(4 + argc*8)`，与 `dist/views/data/*.txt` 的 `label_%08x`
 *     和运行时 `Tick.now.pos` **同一个坐标系**；
 *   · **分组**：基线页 ⇄ 产物页按页对齐，产出"这一页的**有序片段 tokens**（`show-text` 字面量 /
 *     `display-furigana` 的 [主词, よみ]）+ 兼容视图 `japanese` / `furigana` + 产物侧 site
 *     （show-text / display-furigana / end-text-line 的 pos）"。
 *
 * ## 为什么要有 `tokens`（schema v2）
 * v1 把 `show-text` 与 `display-furigana` 分成两个**独立数组**：插件 `japanese.join("")`
 * 就**丢掉了振り仮名的主词**（SN0000 第 0 页 ⇒ `二つの世界がして生まれた『』の…`，缺
 * `融合` / `ディル＝リフィーナ` / `三神戦争`）。`tokens` 是**基线页内行序**的单条序列：
 * `{kind:"text",text}`（show-text 字面量）与 `{kind:"ruby",word,reading}`（display-furigana），
 * 插件照序追加即可拼回原文。`japanese` / `furigana` 保留为**兼容 / deprecated** 视图。
 *
 * ## 真源（⛔ 不在这里另造一套）
 * | 东西 | 真源 | 本文件怎么用 |
 * |---|---|---|
 * | 指令边界 / argc / 助记符 | `packages/age-format/src/asm/instruction-set.json`（经 `OPCODE_TABLE`） | `instructionForToken()` + `instructionByteLength()` |
 * | 行序空间 / 头 4 行 / label 定义 | `tools/lib/patch.mjs` 的 `rowsOf()` | 直接调用 |
 * | patch 顺序语义 | `tools/lib/patch.mjs` 的 `replay()` | **CLI** 调用；本文件只吃重放后的文本（测试里也会用 replay 造样本） |
 * | pos 原点 `0x3C` | `apps/emulator-lift/src/runtime/engine_marker.h` 的 `kScriptHeaderLen`（v4 = `0x20 + 0x1C`） | `SCRIPT_HEADER_LEN` |
 * | 页边界 opcode `0x72` | 指令表（`wait-for-input`）；调研 `research.md` §C.4.3 的 453/453 页数校验 | `WAIT_FOR_INPUT_OPCODE` |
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

/** 切页符：`wait-for-input`（含在该页页尾）。 */
export const WAIT_FOR_INPUT_OPCODE = 0x72;
export const SHOW_TEXT_OPCODE = 0x6e;
export const END_TEXT_LINE_OPCODE = 0x6f;
export const DISPLAY_FURIGANA_OPCODE = 0x196;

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
  const applyLine = (line, mergeOnly) => {
    const parts = String(line).trim().split(/\s+/);
    const op = parts[0];
    if (op === 'i070' && parts.length >= 6) {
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
 * 切页：页 = 从上一页结束到**下一个 `wait-for-input`（含）**。
 * 末尾没有切页符的残余行也算一页（只有非空才 push）；连续两个 `wait-for-input` 会产生两页
 * （第二页只有它自己）—— 这是有意的：页数必须**逐页对齐**，不许把空页吞掉。
 *
 * @param {string[]} rows `rowsOf(text).raw` 的形态
 * @returns {string[][]}
 */
export function splitPages(rows) {
  const pages = [];
  let cur = [];
  for (const line of rows) {
    cur.push(line);
    if (instructionOf(line).opcode === WAIT_FOR_INPUT_OPCODE) {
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
 * @param {string[]} pageRows
 * @returns {{japanese:string[], furigana:string[][], tokens:Array<{kind:'text',text:string}|{kind:'ruby',word:string,reading:string}>}}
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
 *              display-furigana 两字面量 → {kind:"ruby",word,reading}
 *   japanese = 基线该页 show-text 的字面量（按行序；兼容 / deprecated，= tokens 里 kind=text 的序列）
 *   furigana = 基线该页 display-furigana 的 [主词, よみ]（兼容 / deprecated，= tokens 里 kind=ruby 的序列）
 *   sites    = 产物该页 show-text / display-furigana / end-text-line 的 pos（按行序）
 * ```
 *
 * ★ 产物页的 pos 由**整本** `posOf(resultRows)` 算出来再按页切片（页起点依赖前面的页）。
 * ★ 空页（既无 japanese/furigana/tokens 也无 sites）**不建 group**：它们没有可查的 site，留在索引里只是
 *   充数。group id 因此可能比物理页号小（`--describe` 里写明"id 是 group 序，不是物理页号"）。
 *
 * @param {{baseText:string, resultText:string, script:string}} ctx
 * @returns {{
 *   script:string, mismatch:boolean, basePages:number, resultPages:number,
 *   pages:Array<{id:number, japanese:string[], furigana:string[][],
 *                tokens:Array<{kind:'text',text:string}|{kind:'ruby',word:string,reading:string}>,
 *                sites:number[]}>,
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
  for (let k = 0; k < basePages.length; k += 1) {
    const where = `${script} 第 ${k} 页`;
    const { japanese, furigana, tokens } = pageText(basePages[k]);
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
    pages.push({ id, japanese, furigana, tokens, sites });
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
    pages,
    siteToGroup,
    skippedPages,
  };
}
