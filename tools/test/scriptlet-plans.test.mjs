/** @env pure @kind gate @why scriptlet 镜像的 u32 字节序写反（0xB222 写成 b2 22 ⇒ 0x22B2）：`mov` 会写到**另一个 global**，真 VM 上"回执 accepted/applied=true 但什么都没发生"—— 静默错，只有逐字节断言能抓 */
/**
 * tools/test/scriptlet-plans.test.mjs —— `lib/drivers/load-stage-plan.ts` 的**字节**判据
 *
 * 红了意味着什么（变了就是 bug、而且**静默**）：
 *   `LOAD_STAGE_PLAN` 是**构建期已编码**的 guest 指令镜像。它不像运行期 `tick.scriptlet(ops)`
 *   那样由宿主编码器兜底 —— 数组里任何一个字节写错，宿主都会照原样拷进 scratch 再执行：
 *   · **u32 小端写反**（`0xB222` 写成 `b2 22 00 00` = 0x22B2）⇒ `mov` 写进另一个 global，
 *     `b222` 不变 ⇒ `SETSTAGE` 没有目标图 ⇒ 每张图都 "没有单位"（2026-12-06 实测踩过）；
 *   · **偏移错**（param 写在别的 u32）⇒ 把操作数 type / id / opcode 覆盖掉，静默坏指令。
 *   ⇒ 本文件只钉**字节**：8 个 u32 的逐值 + 每个 u32 的小端字节 + param 偏移的位置
 *     （⛔ 不断言"跑起来会怎样"—— 那是 e2e 的事）。
 *
 * 怎么改：改 `lib/drivers/load-stage-plan.ts` 的 `LOAD_STAGE_PLAN` 后，本文件应**照旧绿**；
 *   若新的镜像确实换了指令，就同步改这里的 `WORDS`（并说明来源）。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';

import { REPO_ROOT } from '../lib/paths.mjs';

const SOURCE = path.join(
    REPO_ROOT,
    'apps',
    'emulator-lift',
    'scripts',
    'plugins',
    'lib',
    'drivers',
    'load-stage-plan.ts',
);

/**
 * 把源文件里的数组字面量切成数字（只处理 `LOAD_STAGE_PLAN` 的形态：块里只有数字与 `//` 注释）。
 * @param {string} text
 * @returns {number[]}
 */
function readPlanBytes(text) {
    const m = /export const LOAD_STAGE_PLAN: readonly number\[\] = \[([\s\S]*?)\n\];/.exec(text);
    assert.ok(m !== null, '`load-stage-plan.ts` 里找不到 `LOAD_STAGE_PLAN: readonly number[] = [...]`（形态变了？）');
    const body = m[1]
        .split('\n')
        .map((line) => line.replace(/\/\/.*$/, ''))
        .join('\n');
    const parts = body
        .split(',')
        .map((s) => s.trim())
        .filter((s) => s !== '');
    const bytes = parts.map((s) => {
        const n = Number(s);
        assert.ok(Number.isInteger(n) && n >= 0 && n <= 255, `LOAD_STAGE_PLAN 的元素不是 0..255 的整数：${s}`);
        return n;
    });
    return bytes;
}

/**
 * 从字节数组按 **u32 小端**读第 `index` 个字。
 * @param {readonly number[]} bytes
 * @param {number} index
 */
function u32le(bytes, index) {
    const o = index * 4;
    return (bytes[o] | (bytes[o + 1] << 8) | (bytes[o + 2] << 16) | (bytes[o + 3] << 24)) >>> 0;
}

/** 期望的 8 个 u32（**唯一真源** = 本测试；与 `lib/drivers/load-stage-plan.ts` 的注释同源）。 */
const WORDS = [0x55, 3, 0xb222, 0, 0, 0x03, 0, 0x510a];

test('scriptlet-plans/load-stage-le-u32：32 B 镜像的 8 个 u32 逐值正确（u32 小端）', () => {
    const bytes = readPlanBytes(fs.readFileSync(SOURCE, 'utf8'));
    assert.equal(bytes.length, 32, `LOAD_STAGE_PLAN 必须是 32 B（4 的倍数），实际 ${bytes.length}`);
    const actual = WORDS.map((_, i) => u32le(bytes, i));
    assert.deepEqual(
        actual.map((v) => `0x${v.toString(16)}`),
        WORDS.map((v) => `0x${v.toString(16)}`),
        '8 个 u32 与指令编码不符：0x55/3/0xB222/0/0 ‖ 0x03/0/0x510A（mov 20 B + call-script 12 B）',
    );
});

test('scriptlet-plans/load-stage-b222-bytes：0xB222 的**字节**是 22 b2 00 00（⛔ 不是 b2 22）', () => {
    const bytes = readPlanBytes(fs.readFileSync(SOURCE, 'utf8'));
    // 0x0000B222 的小端 = 最低有效字节在前 ⇒ 22 b2 00 00；写成 b2 22 就是 0x22B2（另一个 global）。
    assert.deepEqual(bytes.slice(8, 12), [0x22, 0xb2, 0x00, 0x00]);
    assert.equal(u32le(bytes, 2), 0xb222);
});

test('scriptlet-plans/param-offset：paramOffset 指向 `mov` 的 value 那个 u32（偏移 16 = 第 5 个 u32）', () => {
    const text = fs.readFileSync(SOURCE, 'utf8');
    const bytes = readPlanBytes(text);
    const m = /export const LOAD_STAGE_PARAM_OFFSET: number = (\d+);/.exec(text);
    assert.ok(m !== null, '找不到 `LOAD_STAGE_PARAM_OFFSET` 的数值字面量');
    const offset = Number(m[1]);
    assert.equal(offset, 16, 'paramOffset 必须是 16（`mov (global-int id) <value>` 的 value 字）');
    assert.equal(offset % 4, 0, 'paramOffset 必须 4 对齐');
    // 偏移 16 那个 u32 就是整份镜像唯一的"留空给 param"的字：这里原值是 0。
    assert.equal(u32le(bytes, offset / 4), 0);
    // 它的**前一个** u32 是操作数 2 的 type（0 = raw），后一个是 call-script 的 opcode。
    assert.equal(u32le(bytes, offset / 4 - 1), 0);
    assert.equal(u32le(bytes, offset / 4 + 1), 0x03);
});
