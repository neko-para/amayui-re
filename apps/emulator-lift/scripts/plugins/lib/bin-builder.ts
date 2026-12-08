// scripts/plugins/lib/bin-builder.ts —— **最小 AGE v4 脚本 BIN 构造器**（纯算术，不碰码表）
//
// 用途：插件在 `start()` 里现场拼一个引擎可装载的 BIN（`SYS4450 ` / 头 `0x3C`），交给
// `ctx.mountScriptBins(...)` 注册成 zone-6 扩展索引里的一个条目；之后用 `call-script <id>` 装载。
//
// 口径（已核，改之前先读 `packages/age-format/src/asm/assemble.mts` 与 `header.mts`）：
//   · 头 `0x3C`：`"SYS4450 "`（8 B）+ 13 个 u32（字段偏移 8,12,…,56）。
//   · 代码区从 `0x3C` 起：`[u32 opcode][u32 type][u32 raw] × argc`。
//   · 字符串区在代码之后：v4 = 每字节 `b ^ 0xFF`，`0xFF` 终止，按 4 字节对齐补 `0xFF`；
//     type 2 内联串的 raw = `(字符串偏移 − 0x3C) >> 2`。
//   · 三张表（opcode `0x71` / `0x03` / `0x8F` 的指令偏移）在 footer；本构造器的调用方目前不产生
//     这三类 opcode ⇒ 表长度 0、三个 offset 依次相接（= 字符串区末尾的 dword 序号）。
//   · 子 BIN 末尾必须自己写 `0x2 exit`（回到父帧）。
//
// ★ **CP932 码表在宿主**（`ctx.encodeCp932` → `core/cp932.*`）；本文件只接收 `codec` 回调。
//   ⛔ 不在 TS 里维护码表 / 编码表。
// ★ 插件沙箱没有 `RegExp` / `JSON`（`JS_NewContextRaw`）⇒ 本文件只用纯算术 / 数组。
//
// 怎么查：`node tools/disasm.mjs --at --ea 0x41BF50 --lines 40`（操作数读法）；BIN 头字段见
//   `packages/age-format/src/asm/types.mts` 的 `FIELD_NAMES` / `FIELD_OFFSETS`。
// 怎么改：改本文件的布局 ⇒ `node --test tools/test/script-map.test.mjs`（十六进制字面量白名单）。

/** 操作数：`type` = AGE 的 type 字段（0 = 立即数 / 3 = global-int / 9 = local-int / 2 = 内联串）。 */
export interface BinArg {
    readonly type: number;
    /** 立即数 / 池下标（`type !== 2` 时必填）。 */
    readonly raw?: number;
    /** 内联串（`type === 2` 时必填）；由 `codec` / `utf8` 编成字节（缺省 `ctx.encodeCp932`）。 */
    readonly text?: string;
    /**
     * type 2 串的编码（缺省 `"cp932"`）：
     * · `"cp932"` ⇒ `options.codec`（生产 = `ctx.encodeCp932`；给**引擎自己的** `0x204 draw-string` 用）；
     * · `"utf8"` ⇒ `options.utf8`（缺省 = 本文件的纯算术 UTF-8 编码；给**私有 `0x3F0`** 的宿主 shim 用）。
     * ⛔ 别混用：`0x204` 按 CP932 解，收到 UTF-8 字节会乱码（反过来同理）。
     */
    readonly encoding?: "cp932" | "utf8";
}

export interface BinInstruction {
    readonly opcode: number;
    readonly args?: readonly BinArg[];
}

export interface BuildBinOptions {
    /** UTF-8 → 目标字节（生产 = `ctx.encodeCp932`；测试可注入 ASCII 直通）。 */
    readonly codec?: (text: string) => readonly number[];
    /** `encoding:"utf8"` 的编码器（缺省 = 本文件的 `encodeUtf8`）。 */
    readonly utf8?: (text: string) => readonly number[];
}

const HEADER_BYTES = 0x3c;
const V4_SIGNATURE = "SYS4450 ";

/** opcode 对应的操作数个数（本构造器只用到这几条；未知 opcode 必须显式给 `argc`）。 */
const OPCODE_ARGC: Readonly<Record<number, number>> = {
    0x02: 0, // exit
    0x03: 1, // call-script
    0x55: 2, // mov
    // ---- 绘制族（插件 HUD 用；argc 与 `data/spec/format/opcode-table.json` 一致）----
    0x75: 1, // 字体字号
    0x76: 1, // 主色
    0x77: 1, // 副色
    0x1f8: 4, // create-texture（槽 / 宽 / 高 / 种类）
    0x1fb: 8, // draw-texture（键 / 槽 / 源四边 / dst x / dst y）
    0x203: 4, // set-draw-color-alpha（键 / 整数 / 透明度 / 颜色）
    0x204: 4, // draw-string（槽 / x / y / 文本）——引擎自己的字体链（CP932）
    0x20b: 7, // fill-texture（槽 / x / y / 宽 / 高 / 透明度 / 颜色）
    0x3f0: 5, // 私有 opcode：槽 / x / y / 像素字号 / 文本（type 2 = UTF-8；ABI v2）
};

/**
 * UTF-8 编码（纯算术，不查表、不用 `TextEncoder` —— 插件沙箱没有它）。
 *
 * 只处理 BMP 与 4 字节扩展（孤立代理 ⇒ U+FFFD）；`0x3F0` 的宿主 shim 用同一套 UTF-8 解码规则。
 *
 * @param text 任意 JS 字符串
 */
export function encodeUtf8(text: string): number[] {
    const out: number[] = [];
    for (let i = 0; i < text.length; i += 1) {
        let cp = text.charCodeAt(i);
        if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < text.length) {
            const lo = text.charCodeAt(i + 1);
            if (lo >= 0xdc00 && lo <= 0xdfff) {
                cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                i += 1;
            } else {
                cp = 0xfffd;
            }
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            cp = 0xfffd;
        }
        if (cp < 0x80) {
            out.push(cp);
        } else if (cp < 0x800) {
            out.push(0xc0 | (cp >> 6), 0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            out.push(0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
        } else {
            out.push(
                0xf0 | (cp >> 18),
                0x80 | ((cp >> 12) & 0x3f),
                0x80 | ((cp >> 6) & 0x3f),
                0x80 | (cp & 0x3f),
            );
        }
    }
    return out;
}

function pushU32(out: number[], value: number): void {
    out.push(value & 0xff, (value >>> 8) & 0xff, (value >>> 16) & 0xff, (value >>> 24) & 0xff);
}

function writeU32(bytes: number[], offset: number, value: number): void {
    bytes[offset + 0] = value & 0xff;
    bytes[offset + 1] = (value >>> 8) & 0xff;
    bytes[offset + 2] = (value >>> 16) & 0xff;
    bytes[offset + 3] = (value >>> 24) & 0xff;
}

/**
 * 构造一个 v4 BIN（返回字节数组）。
 *
 * `argc` 由 `OPCODE_ARGC` 决定；因此新增 opcode 时必须同时补那张表 —— 那是有意的：
 * 拼错 argc 会让引擎的 pc 前进错位（表现是「このコマンドはサポートされていません」），
 * 而这里宁可**立刻抛**。
 */
export function buildScriptBin(
    instructions: readonly BinInstruction[],
    options: BuildBinOptions = {},
): number[] {
    if (!Array.isArray(instructions) || instructions.length === 0) {
        throw new TypeError("buildScriptBin: instructions 不能为空");
    }
    if (instructions[instructions.length - 1].opcode !== 0x02) {
        throw new TypeError("buildScriptBin: 最后一条必须是 0x2 exit（子 BIN 要回父帧）");
    }

    const code: number[] = [];
    // 字符串按**参数出现顺序**排；先收集（需要知道每条指令的 dword 偏移）。
    const stringArgs: { readonly bytes: readonly number[] }[] = [];
    const stringRefs: { readonly codeOffset: number; readonly argIndex: number }[] = [];
    const codeOffsets: number[] = [];

    for (const insn of instructions) {
        const argc = OPCODE_ARGC[insn.opcode];
        if (argc === undefined) {
            throw new TypeError(`buildScriptBin: 未知 opcode 0x${insn.opcode.toString(16)}（补 OPCODE_ARGC）`);
        }
        const args = insn.args ?? [];
        if (args.length !== argc) {
            throw new TypeError(
                `buildScriptBin: opcode 0x${insn.opcode.toString(16)} 需要 ${argc} 个操作数（收到 ${args.length}）`,
            );
        }
        const instrOffset = code.length / 4; // 相对 0x3C 的 dword 序号
        codeOffsets.push(instrOffset);
        pushU32(code, insn.opcode);
        for (let i = 0; i < args.length; i += 1) {
            const arg = args[i];
            if (arg.type === 2) {
                if (typeof arg.text !== "string") {
                    throw new TypeError("buildScriptBin: type 2 必须给 text");
                }
                let bytes: readonly number[];
                if (arg.encoding === "utf8") {
                    bytes = (options.utf8 ?? encodeUtf8)(arg.text);
                } else {
                    const codec = options.codec;
                    if (typeof codec !== "function") {
                        throw new TypeError(
                            "buildScriptBin: type 2 文本需要 codec（生产 = ctx.encodeCp932）",
                        );
                    }
                    bytes = codec(arg.text);
                }
                for (let k = 0; k < bytes.length; k += 1) {
                    const b = bytes[k];
                    if (!Number.isInteger(b) || b < 0 || b > 255) {
                        throw new TypeError("buildScriptBin: codec 必须返回 0..255 的字节");
                    }
                }
                stringRefs.push({ codeOffset: code.length, argIndex: i });
                stringArgs.push({ bytes });
                pushU32(code, arg.type);
                pushU32(code, 0); // 稍后回填
            } else {
                if (typeof arg.raw !== "number" || !Number.isFinite(arg.raw)) {
                    throw new TypeError("buildScriptBin: type !== 2 时必须给 raw（数字）");
                }
                pushU32(code, arg.type);
                pushU32(code, arg.raw >>> 0);
            }
        }
    }

    // 代码末尾（相对 0x3C 的绝对字节位置）
    let cursor = HEADER_BYTES + code.length;
    const stringData: number[] = [];
    for (let i = 0; i < stringArgs.length; i += 1) {
        const bytes = stringArgs[i].bytes;
        const rel = cursor - HEADER_BYTES;
        if ((rel & 3) !== 0) {
            throw new TypeError("buildScriptBin: 字符串起点没有 4 字节对齐（内部错误）");
        }
        const ref = stringRefs[i];
        // 回填 type 2 的 raw：`(字符串偏移 − 0x3C) >> 2`。
        writeU32(code, ref.codeOffset + 4, (rel >>> 2) >>> 0);
        for (let k = 0; k < bytes.length; k += 1) stringData.push(bytes[k] ^ 0xff);
        cursor += bytes.length + 1;
        const padding = 4 - (cursor % 4);
        for (let k = 0; k < padding + 1; k += 1) stringData.push(0xff);
        cursor += padding;
    }

    // 三张表（本构造器不产生 0x71 / 0x03 / 0x8F 之外的分类；`0x03` 是 call-script，需要进 table_2）。
    const table1: number[] = [];
    const table2: number[] = [];
    const table3: number[] = [];
    for (let i = 0; i < instructions.length; i += 1) {
        const op = instructions[i].opcode;
        if (op === 0x71) table1.push(codeOffsets[i]);
        else if (op === 0x03) table2.push(codeOffsets[i]);
        else if (op === 0x8f) table3.push(codeOffsets[i]);
    }
    // 表 offset = 字符串之后的 dword 序号（字符串区已 4 对齐）。
    const table1Offset = (cursor - HEADER_BYTES) >>> 2;
    const table2Offset = (table1Offset + table1.length) >>> 0;
    const table3Offset = (table2Offset + table2.length) >>> 0;

    const header: number[] = [];
    header.length = HEADER_BYTES;
    for (let i = 0; i < header.length; i += 1) header[i] = 0;
    for (let i = 0; i < V4_SIGNATURE.length; i += 1) header[i] = V4_SIGNATURE.charCodeAt(i);
    // 13 个 u32：local_* 全 0（本 BIN 无 local）；sub_header_length = 0x1C；三张表。
    writeU32(header, 32, 0x1c);
    writeU32(header, 36, table1.length);
    writeU32(header, 40, table1Offset);
    writeU32(header, 44, table2.length);
    writeU32(header, 48, table2Offset);
    writeU32(header, 52, table3.length);
    writeU32(header, 56, table3Offset);

    const out: number[] = [];
    for (let i = 0; i < header.length; i += 1) out.push(header[i]);
    for (let i = 0; i < code.length; i += 1) out.push(code[i]);
    for (let i = 0; i < stringData.length; i += 1) out.push(stringData[i]);
    const tables = [...table1, ...table2, ...table3];
    for (let i = 0; i < tables.length; i += 1) pushU32(out, tables[i]);
    return out;
}

/**
 * `call-script <id>` 的 12 字节镜像（宿主会追加尾条 `jmp <入口原 raw>`）。
 *
 * 布局：`03 00 00 00 | 00 00 00 00 | <id LE 4B>`。`id` = `0x06000000 + fileIndex`（zone 6）。
 */
export function buildCallScriptPlan(scriptId: number): number[] {
    if (!Number.isInteger(scriptId) || scriptId < 0 || scriptId > 0xffffffff) {
        throw new TypeError("buildCallScriptPlan: scriptId 必须是 u32");
    }
    const out: number[] = [];
    pushU32(out, 0x03); // call-script
    pushU32(out, 0); // 操作数 1 type = 0（raw）
    pushU32(out, scriptId >>> 0);
    return out;
}
