#!/usr/bin/env node
/**
 * tools/plugin-bins.mjs —— **静态插件脚本 BIN 的构建**（汇编源 → 插件目录 `scripts/plugins/bins/*.BIN`）
 *
 * 经派发器：`pnpm tools plugin-bins`（也可独立跑：`node tools/plugin-bins.mjs`）。
 *
 * 做什么（一件事）：读 `apps/emulator-lift/scripts/plugin-bins/<NAME>.asm.txt`（**与
 * `dist/views/data/*.BIN.txt` 同形**的反汇编文本），用 `packages/age-format` 的 `assemble()` 生成 BIN，
 * 做**往返自检**（`disassemble(assemble(src))` → `assemble(…)` 逐字节相同），再写产物 + `manifest.json`。
 *
 * ★ 为什么有它（而不是运行期 `lib/bin-builder.ts`）：BIN 是**分发物**，必须可 diff、可审、可离线反汇编；
 *   运行期拼字节等于把"脚本逻辑"搬进 JS（`bin-builder.ts` 的注释已经这么写了）。产品路径上插件只
 *   `ctx.mountScriptFiles([{name, path}])` 交个**路径**，宿主自己读文件（`plugin.d.ts`）。
 *
 * ★ 判据（缺一条就**响亮失败**、退出码 1）：
 *   ① 源文件在、非空；② `assemble()` 成功；③ 头是 v4（`SYS4450 `）且长度 = `0x3C + …`；
 *   ④ 长度 ≤ 64 KiB（宿主 `mountScriptFiles` 的上限）；⑤ `assemble(disassemble(bytes))` 逐字节相同；
 *   ⑥ 产物落盘后回读与内存字节相同。
 *
 * ★ **插件私有 opcode 由本表扩展登记，不进引擎指令集**：`packages/age-format` 的 `instruction-set.json`
 *   是**格式层四列**（引擎指令集）的唯一真源，⛔ 不往那里加插件专用 opcode。私有 opcode 写在条目的
 *   `extraOpcodes` 上（`{opcode, argc, name, cmdSchema?}`），`buildOne()` 用
 *   `buildOpcodeTable([...OPCODE_TABLE.entries, ...extra], 'plugin-bins')` 建一份**本条目的表**，并**同时**
 *   传给 `assemble()` 与 `disassemble()` —— 少传一处，往返自检就会在该 opcode 上抛 `Unknown instruction`。
 *
 * ★ **`cmdSchema` 是 `cmd` 分发的静态真源**（设计 `utf8-text-bridge-design.md` §2.0 / §2.1 / §2.5）：
 *   形状 `[{ cmd, argc, kinds, name? }]`，`argc` 含 `cmd` 本身，`kinds[i]` ∈ `'int' | 'str'`。
 *   `buildOne()` 在 `assemble()` **之前**逐条校验使用该 opcode 的指令：`cmd` 必须是 `type 0` 立即数、
 *   值必须在表里、操作数个数 = `argc`、其余每个操作数的种类必须与 `kinds` 一致；**不符 ⇒ throw、不生成 BIN**
 *   （⛔ 不是运行期 no-op）。`argc` 与 `OpcodeDef.argc` 必须相同 —— 本轮汇编器只有固定 `argc`；
 *   HUD 的 `0x3F2` 三个 cmd（0/1/2）都用满 10 个参数 ⇒ 不需要 per-cmd argc（per-cmd 不同 `argc` 仍是将来能力）。
 *   `cmd → argc / 种类` 的 handler 侧镜像由
 *   `tools/test/plugin-script-cmd-schema.test.mjs` 与 C++ 表逐项比对。
 *
 * ★ ⛔ 产物不入库（`apps/emulator-lift/scripts/plugins/bins/` 已 gitignore）。`--check` 只核对在场产物与源一致（发布前置用）。
 *
 * 怎么查：`node tools/plugin-bins.mjs --list`（有哪些条目 / 源 / 产物）
 * 怎么改：加一个 BIN ⇒ 往下面的 `BINS` 表加一条（`id` 只做显示，`name` 是宿主文件表名）。
 *
 * 用法：
 *   node tools/plugin-bins.mjs                      # 构建全部 → 插件目录 `scripts/plugins/bins/`
 *   node tools/plugin-bins.mjs --out-dir <dir>      # 换产物目录（缺省 = 插件目录 `bins/`）
 *   node tools/plugin-bins.mjs --check               # 只核对（不写盘；不一致 ⇒ 退出码 1）
 *   node tools/plugin-bins.mjs --list                # 打印条目
 *   node tools/plugin-bins.mjs HUD                  # 只构建某个 id
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { createHash } from 'node:crypto';
import { fileURLToPath } from 'node:url';

import {
    assemble,
    bytesEqual,
    buildOpcodeTable,
    disassemble,
    getType,
    OPCODE_TABLE,
    readHeader,
} from '@amayui/age-format/src/asm/index.mts';

import { REPO_ROOT } from './lib/paths.mjs';

/** BIN 的长度上限（与宿主 `mountScriptFiles` 的 64 KiB 保护一致）。 */
export const MAX_BIN_BYTES = 64 * 1024;

/** 产物缺省目录 = **插件目录的 `bins/`**（与插件同目录；该目录 gitignore）。 */
export const DEFAULT_OUT_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'scripts', 'plugins', 'bins');

/** 源目录（入库的**文本**；⛔ 不放 `.BIN`）。 */
const SOURCE_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'scripts', 'plugin-bins');

/** v4 签名（AGENTS / `packages/age-format` 的口径：插件 BIN 只允许 v4）。 */
const V4_SIGNATURE = 'SYS4450 ';

/**
 * 已登记的 BIN（**唯一清单**）。
 *
 * · `id` = 命令行选择 / `manifest.json` 的键；
 * · `asm` = 相对 `apps/emulator-lift/scripts/plugin-bins/` 的汇编源；
 * · `out` = 产物文件名（宿主 `mountScriptFiles` 的 `path` 相对 `<distRoot>/plugin-bins/` 或插件目录 `bins/`）；
 * · `name` = 挂进 zone-6 文件表的条目名（宿主加 `$6$` 前缀）；
 * · `extraOpcodes` = **插件私有 opcode**（可选；只对本条目生效，不进引擎指令集）。形状同
 *   `OpcodeDef`（`{ opcode, argc, name, cmdSchema? }`），由 `buildOne()` 追加到自带表之后建一份本条目专用表；
 *   `cmdSchema`（可选）见文件头注的 cmd 表口径。
 */
export const BINS = [
    {
        id: 'HUD',
        asm: 'HUD.asm.txt',
        out: 'HUD.BIN',
        name: 'HUD.BIN',
        // ★ 桥接：`0x3F2 plugin-op`（`docs/03-emulator/utf8-text-bridge-design.md` §2）。
        //   三个 cmd 的 `argc` **全是 10**（`OpcodeDef.argc` 固定 10 ⇒ 不需要 per-cmd argc）：
        //     cmd=0 `draw-text-legacy`（逐字节冻结，旧 BIN 兼容；HUD 不再使用）
        //     cmd=1 `format-text`（模板 + UTF-8 写 local string 记录；不碰纹理）
        //     cmd=2 `draw-text`（纯渲染，不做模板）
        //   `cmdSchema` = 汇编期静态真源（I-1）：未知 cmd / cmd 非 type 0 / 个数 / 种类不符都 **在汇编期 throw**。
        extraOpcodes: [
            {
                opcode: 0x3f2,
                argc: 10,
                name: 'plugin-op',
                cmdSchema: [
                    {
                        cmd: 0,
                        argc: 10,
                        name: 'draw-text-legacy',
                        // cmd · tex · x · y · size · color · style · int0 · int1 = int；text = str
                        kinds: ['int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'str'],
                    },
                    {
                        cmd: 1,
                        argc: 10,
                        name: 'format-text',
                        // cmd:int · dst:str(type 11) · int0/int1:int · r0..r4:int(必须 0) · text:str(type 2)
                        kinds: ['int', 'str', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'str'],
                    },
                    {
                        cmd: 2,
                        argc: 10,
                        name: 'draw-text',
                        // cmd · tex · x · y · size · color · style · r0 · r1 = int（r0/r1 必须 0）；text = str
                        kinds: ['int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'str'],
                    },
                ],
            },
        ],
    },
];

/** 域声明（`tools/cli.mjs` 的地图从各工具的 `DOMAIN` / `OPERATIONS` 派生）。 */
export const DOMAIN = {
    id: 'plugin-bins',
    title: '插件脚本 BIN：汇编源 → 插件目录 `bins/*.BIN`（构建 + 往返自检）',
    data: [
        '`apps/emulator-lift/scripts/plugin-bins/*.asm.txt`（**入库的汇编源** = 唯一真源；⛔ 不入库 `.BIN`）',
        '`apps/emulator-lift/scripts/plugins/bins/*.BIN` + `manifest.json`（**生成物**；该目录 gitignore）',
        '引擎指令集 `packages/age-format/src/asm/instruction-set.json`（**只读**；插件私有 opcode 由本表扩展登记，不进引擎指令集）',
        '消费方：插件的 `ctx.mountScriptFiles([{ name, path }])`（宿主按 `<distRoot>/plugin-bins/` 或 `<插件模块目录>/bins/` 读）',
    ],
    access: 'rw（唯一写入口 = 本文件；源是人工编辑的文本）',
    tool: 'tools/plugin-bins.mjs',
};

export const OPERATIONS = [
    {
        name: 'build',
        argv: ['--build'],
        mutates: true,
        summary: '汇编全部登记条目 → 产物 + `manifest.json`（`assemble()` + disassemble→assemble 逐字节自检）',
    },
    {
        name: 'check',
        argv: ['--check'],
        mutates: false,
        summary: '重新汇编并与**盘上产物**逐字节比较（不一致 exit 1；发布前置用）',
    },
    {
        name: 'list',
        argv: ['--list'],
        mutates: false,
        summary: '打印登记条目（id / 源 / 产物）',
    },
];

/** 一条产物：字节 + 自检读数。 */

// ─────────────────────────────────────────────────────────── cmd schema（I-1）
//
// ★ 为什么在**工具侧**做：`cmd` 是插件私有 ABI，不进引擎指令集；`packages/age-format` 只认
//   `argc` 切参数。这里按条目的 `cmdSchema` 把"哪些 cmd / 各要几个参数 / int 还是 str"校验一遍，
//   让非法指令在**汇编期**失败（设计 §2.5-3），而不是运行期静默 no-op。
// ★ 种类判据来自引擎的操作数表（设计 §3.1 / §3.2）：
//   · int 表接受 type 0/1/2/3/4/5/6/7/9/10/11/12/13/0x8003/0x8009；
//   · 文本表接受 type 2/5/8/11/14。
//   一个字面量字符串在汇编里是 type 2，两张表都接受它（int 表对 type 2 做 atoi）。
const CMD_KINDS = new Set(['int', 'str']);
const INT_CAPABLE_TYPES = new Set([0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 0x8003, 0x8009]);
const STR_CAPABLE_TYPES = new Set([2, 5, 8, 11, 14]);

/** 该私有 opcode 在汇编文本里可能出现的 token（助记符 / 别名 / 规范名 `iXXX`）。 */
function schemaTokenNames(extra) {
    const names = new Set();
    if (extra.name) names.add(extra.name);
    for (const alias of extra.aliases ?? []) names.add(alias);
    names.add(`i${(extra.opcode >>> 0).toString(16).padStart(3, '0')}`);
    return names;
}

/** 操作数种类（与 `assemble()` 的 `ParsedArg` 形状同义；这里只需要判 kind / type）。 */
function operandCaps(arg) {
    if (arg.kind === 'array') return { int: false, str: false, type: null };
    if (arg.kind === 'string') return { int: true, str: true, type: 2 };
    // `label_…` 在重汇编时被改写成指令序号，语义上是 type 0 的裸值。
    const type = arg.kind === 'typed' ? getType(arg.label) : 0;
    return { int: INT_CAPABLE_TYPES.has(type), str: STR_CAPABLE_TYPES.has(type), type };
}

function describeArg(arg) {
    if (arg.kind === 'typed') return `${arg.label}（type ${getType(arg.label)}）`;
    if (arg.kind === 'string') return arg.utf8 ? 'u"…"（type 2）' : '"…"（type 2）';
    if (arg.kind === 'array') return '[…]（数组块）';
    if (arg.kind === 'label') return 'label_…（type 0 的变体）';
    return `${arg.value}（type 0）`;
}

/**
 * 切参数：与 `packages/age-format/src/asm/assemble.mts` 的 `parseArguments` **同一条语法**
 * （参数之间只许空白；`u"…"` 是 UTF-8 串、`"…"` 是 CP932 串、`(类型 十六进制)` 是带标签变量、
 * `[…]` 是数组、`label_…` 是 label、裸十六进制是标量）。
 *
 * ⚠ 这是**校验用的**第二份切分器（不导出给 assemble 用）；`assemble()` 仍是唯一编码器。
 *   两边语法一旦分叉，`validateCmdSchemas()` 会在合法源上报错或漏报 —— 所以测试里既跑
 *   "HUD 五条通过"，也跑"四类非法样例必须抛"。
 */
function scanOperands(argStr, where) {
    const out = [];
    const n = argStr.length;
    let i = 0;
    while (true) {
        while (i < n && /\s/.test(argStr[i])) i += 1;
        if (i >= n) break;
        const rest = argStr.slice(i);
        let m;
        if (argStr[i] === 'u' && argStr[i + 1] === '"') {
            const close = argStr.indexOf('"', i + 2);
            if (close < 0) throw new Error(`${where}: u"…" 缺少闭引号（字符串不能跨行）`);
            out.push({ kind: 'string', utf8: true, text: argStr.slice(i + 2, close) });
            i = close + 1;
        } else if (argStr[i] === '"') {
            const close = argStr.indexOf('"', i + 1);
            if (close < 0) throw new Error(`${where}: 字符串缺少闭引号（字符串不能跨行）`);
            out.push({ kind: 'string', utf8: false, text: argStr.slice(i + 1, close) });
            i = close + 1;
        } else if (argStr[i] === '(') {
            m = /^\((\w+?-?\w+?-?\w+?) ([0-9a-fA-F]+)\)/.exec(rest);
            if (!m) throw new Error(`${where}: 带标签变量必须是 "(类型 十六进制)" 形状：${JSON.stringify(rest)}`);
            out.push({ kind: 'typed', label: m[1], value: Number.parseInt(m[2], 16) });
            i += m[0].length;
        } else if (argStr[i] === '[') {
            m = /^\[([^\]]*)\]/.exec(rest);
            if (!m) throw new Error(`${where}: 数组必须是 "[…]" 形状：${JSON.stringify(rest)}`);
            out.push({ kind: 'array' });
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
        if (i < n && !/\s/.test(argStr[i])) {
            throw new Error(`${where}: 两个参数之间只许空白（在 ${JSON.stringify(argStr.slice(i - 16, i + 16))} 处）`);
        }
    }
    return out;
}

/** 读条目里每个带 `cmdSchema` 的私有 opcode；同时校验 schema 自身形态。 */
function cmdSchemaGroups(entry) {
    const groups = [];
    for (const extra of entry.extraOpcodes ?? []) {
        if (extra.cmdSchema === undefined) continue;
        const tag = `0x${(extra.opcode >>> 0).toString(16)}`;
        if (!Array.isArray(extra.cmdSchema) || extra.cmdSchema.length === 0) {
            throw new Error(`[${entry.id}] ${tag} 的 cmdSchema 必须是非空数组`);
        }
        const byCmd = new Map();
        for (const spec of extra.cmdSchema) {
            if (!Number.isInteger(spec.cmd) || spec.cmd < 0) {
                throw new Error(`[${entry.id}] ${tag} 的 cmdSchema 有非法 cmd：${JSON.stringify(spec.cmd)}`);
            }
            if (!Number.isInteger(spec.argc) || spec.argc < 1) {
                throw new Error(`[${entry.id}] ${tag} cmd=${spec.cmd} 的 argc 必须是 ≥1 的整数`);
            }
            if (!Array.isArray(spec.kinds) || spec.kinds.length !== spec.argc) {
                throw new Error(
                    `[${entry.id}] ${tag} cmd=${spec.cmd} 的 kinds 必须是长度 ${spec.argc} 的数组（kinds[0] 是 cmd 自己）`,
                );
            }
            for (const kind of spec.kinds) {
                if (!CMD_KINDS.has(kind)) {
                    throw new Error(`[${entry.id}] ${tag} cmd=${spec.cmd} 的 kinds 只许 'int' / 'str'，实际 ${JSON.stringify(kind)}`);
                }
            }
            if (byCmd.has(spec.cmd)) throw new Error(`[${entry.id}] ${tag} 的 cmdSchema 重复 cmd=${spec.cmd}`);
            if (spec.argc !== extra.argc) {
                throw new Error(
                    `[${entry.id}] ${tag} cmd=${spec.cmd} 的 argc=${spec.argc} ≠ OpcodeDef.argc=${extra.argc}：` +
                        '本轮汇编器只有固定 argc（per-cmd argc 是设计 §2.1 的将来能力）',
                );
            }
            byCmd.set(spec.cmd, spec);
        }
        groups.push({ extra, byCmd, tokens: schemaTokenNames(extra) });
    }
    return groups;
}

/**
 * 按条目的 `cmdSchema` 校验汇编文本里**所有**使用该私有 opcode 的指令。
 *
 * 判据（任一条不满足 ⇒ throw，不生成 BIN）：
 *   ① 第 1 个操作数必须是 **type 0 立即数**（`cmd`）；
 *   ② `cmd` 值必须在表里（未知 `cmd` = 汇编期错误）；
 *   ③ 操作数个数（含 `cmd`）= `argc(cmd)`；
 *   ④ 其余操作数种类必须与 `kinds` 一致（`int` ⇒ 引擎 int 表能取；`str` ⇒ 文本表能取）。
 *
 * @returns {{instructions: number, counts: Map<number, number>}} 通过校验的指令数 / 各 cmd 条数
 */
export function validateCmdSchemas(text, entry) {
    const groups = cmdSchemaGroups(entry);
    const counts = new Map();
    let instructions = 0;
    if (groups.length === 0) return { instructions, counts };
    // ★ 已登记但**本条源里没出现**的 cmd 也留 0：这样调用方能直接断言
    //   `counts.get(<冻结 cmd>) === 0`（cmd=0 仍在表里 = 兼容，但 HUD 不再用它）。
    for (const group of groups) {
        for (const cmd of group.byCmd.keys()) counts.set(cmd, 0);
    }

    let lineNo = 0;
    let inBlock = false;
    for (const raw of text.split(/\r?\n/)) {
        lineNo += 1;
        let line = raw;
        if (inBlock) {
            const end = line.indexOf('*/');
            if (end < 0) continue;
            line = line.slice(end + 2);
            inBlock = false;
        }
        while (line.startsWith('/*')) {
            const end = line.indexOf('*/');
            if (end < 0) {
                inBlock = true;
                line = '';
                break;
            }
            line = line.slice(end + 2);
        }
        line = line.trim();
        if (line === '' || line.startsWith('//')) continue;
        const m = /^([\w\-_]+)/.exec(line);
        if (!m) continue;
        const token = m[1];
        const group = groups.find((g) => g.tokens.has(token));
        if (!group) continue;

        const where = `${entry.asm}:${lineNo}`;
        const args = scanOperands(line.slice(token.length + 1), where);
        const cmdArg = args[0];
        if (!cmdArg) throw new Error(`[${entry.id}] ${where}: ${token} 缺少 cmd（操作数 1）`);
        if (cmdArg.kind !== 'scalar') {
            throw new Error(
                `[${entry.id}] ${where}: ${token} 的 cmd 必须是 type 0 立即数，实际是 ${describeArg(cmdArg)}`,
            );
        }
        const spec = group.byCmd.get(cmdArg.value);
        if (!spec) {
            const known = [...group.byCmd.keys()].map((c) => `cmd=${c}`).join(' / ');
            throw new Error(
                `[${entry.id}] ${where}: ${token} 的未知 cmd=${cmdArg.value}（本条目只登记 ${known || '（空表）'}）`,
            );
        }
        if (args.length !== spec.argc) {
            throw new Error(
                `[${entry.id}] ${where}: ${token} cmd=${spec.cmd} 需要 ${spec.argc} 个操作数（含 cmd），` +
                    `实际 ${args.length} 个`,
            );
        }
        for (let i = 1; i < args.length; i += 1) {
            const want = spec.kinds[i];
            const caps = operandCaps(args[i]);
            if (want === 'int' && !caps.int) {
                throw new Error(
                    `[${entry.id}] ${where}: ${token} cmd=${spec.cmd} 的第 ${i + 1} 个操作数要求 int，` +
                        `实际是 ${describeArg(args[i])}`,
                );
            }
            if (want === 'str' && !caps.str) {
                throw new Error(
                    `[${entry.id}] ${where}: ${token} cmd=${spec.cmd} 的第 ${i + 1} 个操作数要求 str，` +
                        `实际是 ${describeArg(args[i])}`,
                );
            }
        }
        instructions += 1;
        counts.set(spec.cmd, (counts.get(spec.cmd) ?? 0) + 1);
    }
    return { instructions, counts };
}

function buildOne(entry) {
    const asmPath = path.join(SOURCE_DIR, entry.asm);
    if (!fs.existsSync(asmPath)) {
        throw new Error(`[${entry.id}] 汇编源不在场：${asmPath}`);
    }
    const text = fs.readFileSync(asmPath, 'utf8');
    if (text.trim() === '') throw new Error(`[${entry.id}] 汇编源是空文件：${asmPath}`);

    // ★ 本条目的指令表 = 引擎指令集 + 插件私有 opcode（`extraOpcodes`）。
    //   同一份表必须**同时**喂 `assemble()` 与 `disassemble()`（否则往返自检在私有 opcode 上抛 unknown）。
    const extra = entry.extraOpcodes ?? [];

    // ★ I-1：`cmdSchema` 校验**先于** assemble —— 未知 cmd / cmd 非 type 0 / 个数 / 种类不符都在汇编期失败。
    validateCmdSchemas(text, entry);

    const table = buildOpcodeTable([...OPCODE_TABLE.entries, ...extra], 'plugin-bins');

    const bytes = assemble(text, { table });
    if (bytes.length === 0) throw new Error(`[${entry.id}] assemble() 产出 0 字节`);
    if (bytes.length > MAX_BIN_BYTES) {
        throw new Error(
            `[${entry.id}] 产物 ${bytes.length} B 超过上限 ${MAX_BIN_BYTES} B（宿主 mountScriptFiles 会拒绝）`,
        );
    }
    // 头：签名必须是 v4（插件 BIN 走 zone-6 ALF，`call-script` 只认 v4 的字符串区布局）。
    const header = readHeader(bytes);
    if (header.signature !== V4_SIGNATURE) {
        throw new Error(
            `[${entry.id}] 头的签名是 ${JSON.stringify(header.signature)}（要求 ${JSON.stringify(V4_SIGNATURE)}）`,
        );
    }
    if (header.isVer5) throw new Error(`[${entry.id}] 产物是 v5（要求 v4）`);

    // 往返自检：disassemble → assemble 必须**逐字节**相同（两处都传同一份表）。
    const back = disassemble(bytes, { table });
    // 反汇编输出也必须过同一份 schema（否则"能反汇编、不能再汇编"的私有 opcode 会漏出去）。
    validateCmdSchemas(back, entry);
    const again = assemble(back, { table });
    if (!bytesEqual(again, bytes)) {
        let where = 0;
        while (where < bytes.length && where < again.length && bytes[where] === again[where]) where += 1;
        throw new Error(
            `[${entry.id}] 往返自检失败（disassemble → assemble 与原字节不同）：` +
                `原 ${bytes.length} B / 回 ${again.length} B，第一处差异在偏移 0x${where.toString(16)}`,
        );
    }

    // 指令条数（读数用；`label_` 行不是指令）。
    let instructions = 0;
    for (const line of back.split('\n')) {
        const trimmed = line.trim();
        if (trimmed === '' || trimmed.startsWith('//')) continue;
        if (/^label_[0-9a-fA-F]+$/.test(trimmed)) continue;
        instructions += 1;
    }

    return {
        id: entry.id,
        name: entry.name,
        asm: path.relative(REPO_ROOT, asmPath).split(path.sep).join('/'),
        out: entry.out,
        bytes,
        disassembly: back,
        size: bytes.length,
        instructions,
        sha256: createHash('sha256').update(Buffer.from(bytes)).digest('hex'),
    };
}

/** 写一个产物 + `manifest.json`；返回写出的路径。 */
function writeOne(result, outDir) {
    fs.mkdirSync(outDir, { recursive: true });
    const target = path.join(outDir, result.out);
    fs.writeFileSync(target, Buffer.from(result.bytes));
    const back = fs.readFileSync(target);
    if (!bytesEqual(back, result.bytes)) {
        throw new Error(`[${result.id}] 落盘回读与内存字节不同：${target}`);
    }
    return target;
}

/** 合并写 `manifest.json`（保留其它条目的读数）。 */
function writeManifest(outDir, results) {
    const manifestPath = path.join(outDir, 'manifest.json');
    let previous = {};
    if (fs.existsSync(manifestPath)) {
        try {
            previous = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
        } catch {
            previous = {};
        }
    }
    const bins = { ...(previous.bins ?? {}) };
    for (const r of results) {
        bins[r.id] = {
            out: r.out,
            name: r.name,
            asm: r.asm,
            size: r.size,
            instructions: r.instructions,
            sha256: r.sha256,
        };
    }
    const manifest = {
        // ⛔ 自动生成，不要手改；字段语义见 tools/plugin-bins.mjs 的头注。
        generatedBy: 'tools/plugin-bins.mjs',
        headerSignature: V4_SIGNATURE,
        maxBytes: MAX_BIN_BYTES,
        bins,
    };
    fs.writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`, 'utf8');
    return manifestPath;
}

function parseArgs(argv) {
    const out = { outDir: DEFAULT_OUT_DIR, check: false, list: false, ids: [] };
    for (let i = 0; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === '--build') out.build = true;
        else if (a === '--check') out.check = true;
        else if (a === '--list') out.list = true;
        else if (a === '--out-dir') {
            const value = argv[i + 1];
            if (!value) throw new Error('--out-dir 需要一个目录');
            out.outDir = path.isAbsolute(value) ? value : path.resolve(REPO_ROOT, value);
            i += 1;
        } else if (a === '--help' || a === '-h') {
            out.help = true;
        } else if (a.startsWith('-')) {
            throw new Error(`不认识的选项：${a}`);
        } else {
            out.ids.push(a);
        }
    }
    return out;
}

export function main(argv = process.argv.slice(2)) {
    const args = parseArgs(argv);
    if (args.help) {
        process.stdout.write(
            'node tools/plugin-bins.mjs [--out-dir <dir>] [--check] [--list] [<id>…]\n',
        );
        return 0;
    }
    if (args.list) {
        for (const e of BINS) {
            process.stdout.write(
                `${e.id}\t${path.posix.join('apps/emulator-lift/scripts/plugin-bins', e.asm)}\t→ ${e.out}\n`,
            );
        }
        return 0;
    }

    const wanted = args.ids.length > 0 ? BINS.filter((e) => args.ids.includes(e.id)) : BINS;
    if (wanted.length === 0) {
        throw new Error(`没有匹配的条目：${args.ids.join(', ')}（--list 看清单）`);
    }

    const results = [];
    for (const entry of wanted) {
        const result = buildOne(entry);
        results.push(result);
    }

    if (args.check) {
        let failed = 0;
        for (const r of results) {
            const target = path.join(args.outDir, r.out);
            if (!fs.existsSync(target)) {
                process.stdout.write(`✖ ${r.id}: 产物不在场（${target}）\n`);
                failed += 1;
                continue;
            }
            const onDisk = fs.readFileSync(target);
            if (!bytesEqual(onDisk, r.bytes)) {
                process.stdout.write(
                    `✖ ${r.id}: 产物与源不一致（盘上 ${onDisk.length} B / 源 ${r.size} B）—— 重跑构建\n`,
                );
                failed += 1;
                continue;
            }
            process.stdout.write(`✔ ${r.id}: ${r.size} B（${r.instructions} 条指令，sha256 ${r.sha256.slice(0, 12)}…）\n`);
        }
        return failed > 0 ? 1 : 0;
    }

    for (const r of results) {
        const target = writeOne(r, args.outDir);
        process.stdout.write(
            `✔ ${r.id}: ${r.size} B（${r.instructions} 条指令，往返自检逐字节相同）→ ${target}\n`,
        );
    }
    const manifestPath = writeManifest(args.outDir, results);
    process.stdout.write(`manifest: ${manifestPath}\n`);
    return 0;
}

const isDirectRun =
    process.argv[1] !== undefined && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isDirectRun) {
    try {
        process.exitCode = main();
    } catch (err) {
        process.stderr.write(`ERROR: ${err instanceof Error ? err.message : String(err)}\n`);
        process.exitCode = 1;
    }
}
