#!/usr/bin/env node
/**
 * tools/plugin-bins.mjs —— **静态插件脚本 BIN 的分发前构建**（汇编源 → `dist/plugin-bins/*.BIN`）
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
 * ★ ⛔ 产物不入库（`dist/` 整棵被 `.gitignore` 忽略）。`--check` 只核对在场产物与源一致（发布前置用）。
 * ★ 默认**再写一份**到 `apps/emulator-lift/scripts/plugins/bins/`（开发期运行宿主的第二搜索路径；
 *   该目录也 gitignored）—— 这样 `out/` 与 `out-user/` 都不用再手动 `--out-dir`。
 *
 * 怎么查：`node tools/plugin-bins.mjs --list`（有哪些条目 / 源 / 产物）
 * 怎么改：加一个 BIN ⇒ 往下面的 `BINS` 表加一条（`id` 只做显示，`name` 是宿主文件表名）。
 *
 * 用法：
 *   node tools/plugin-bins.mjs                      # 构建全部 → dist/plugin-bins/（并写 dev 副本）
 *   node tools/plugin-bins.mjs --out-dir <dir>      # 换产物目录（⭐ 跑模拟器时用 <distRoot>/plugin-bins）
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
    disassemble,
    readHeader,
} from '@amayui/age-format/src/asm/index.mts';

import { REPO_ROOT } from './lib/paths.mjs';

/** BIN 的长度上限（与宿主 `mountScriptFiles` 的 64 KiB 保护一致）。 */
export const MAX_BIN_BYTES = 64 * 1024;

/** 产物缺省目录（设计 §4；`dist/` 整棵 gitignore）。 */
export const DEFAULT_OUT_DIR = path.join(REPO_ROOT, 'dist', 'plugin-bins');
/** 开发期运行（`out/` / `out-user/`）的宿主**第二个**搜索路径：插件模块目录的 `bins/`（gitignored）。 */
export const DEV_OUT_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'scripts', 'plugins', 'bins');

/** 源目录（入库的**文本**；⛔ 不放 `.BIN`）。 */
const SOURCE_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'scripts', 'plugin-bins');

/** v4 签名（AGENTS / `packages/age-format` 的口径：插件 BIN 只允许 v4）。 */
const V4_SIGNATURE = 'SYS4450 ';

/**
 * 已登记的 BIN（**唯一清单**）。
 *
 * · `id` = 命令行选择 / `manifest.json` 的键；
 * · `asm` = 相对 `apps/emulator-lift/scripts/plugin-bins/` 的汇编源；
 * · `out` = 产物文件名（宿主 `mountScriptFiles` 的 `path` 相对 `<distRoot>/plugin-bins/`）；
 * · `name` = 挂进 zone-6 文件表的条目名（宿主加 `$6$` 前缀）。
 */
export const BINS = [
    {
        id: 'HUD',
        asm: 'HUD.asm.txt',
        out: 'HUD.BIN',
        name: 'HUD.BIN',
    },
];

/** 域声明（`tools/cli.mjs` 的地图从各工具的 `DOMAIN` / `OPERATIONS` 派生）。 */
export const DOMAIN = {
    id: 'plugin-bins',
    title: '插件脚本 BIN：汇编源 → `dist/plugin-bins/*.BIN`（分发前构建 + 往返自检）',
    data: [
        '`apps/emulator-lift/scripts/plugin-bins/*.asm.txt`（**入库的汇编源** = 唯一真源；⛔ 不入库 `.BIN`）',
        '`dist/plugin-bins/*.BIN` + `manifest.json`（**生成物**；`dist/` 整棵 gitignore）',
        '消费方：插件的 `ctx.mountScriptFiles([{ name, path }])`（宿主按 `<distRoot>/plugin-bins/` 读）',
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
function buildOne(entry) {
    const asmPath = path.join(SOURCE_DIR, entry.asm);
    if (!fs.existsSync(asmPath)) {
        throw new Error(`[${entry.id}] 汇编源不在场：${asmPath}`);
    }
    const text = fs.readFileSync(asmPath, 'utf8');
    if (text.trim() === '') throw new Error(`[${entry.id}] 汇编源是空文件：${asmPath}`);

    const bytes = assemble(text);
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

    // 往返自检：disassemble → assemble 必须**逐字节**相同。
    const back = disassemble(bytes);
    const again = assemble(back);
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
    // ★ 开发期运行的宿主**第二搜索路径** = 插件模块目录的 `bins/`（`plugin_script_bins.cpp` 的
    //   `pluginBinsDir`）。默认再写一份，免得每次跑模拟器前手动 `--out-dir`；`dist/` 仍是发布件。
    if (path.resolve(args.outDir) !== path.resolve(DEV_OUT_DIR)) {
        for (const r of results) writeOne(r, DEV_OUT_DIR);
        writeManifest(DEV_OUT_DIR, results);
        process.stdout.write(`dev: ${DEV_OUT_DIR}\n`);
    }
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
