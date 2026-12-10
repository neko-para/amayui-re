/** @env pure @kind gate @why 汇编器的 cmd schema 与 C++ handler 表（cmd/argc）不一致、或非法 cmd 指令能汇编出 BIN 时，字节码长度与 handler 会静默错位 */
/**
 * tools/test/plugin-script-cmd-schema.test.mjs —— **`0x3F2` 的 cmd 表：汇编期 schema ↔ handler 表**
 *
 * 判据（两条，对应复核 I-1 / I-2）：
 *   ① **I-2 两表逐项一致**：`tools/plugin-bins.mjs` 的 HUD `cmdSchema`（`cmd → argc / kinds`）与
 *      `apps/emulator-lift/src/plugin/plugin_script_opcode.h` 的 `kPluginScriptCommands`（`cmd / argc / name`）
 *      必须逐项相同；`1 + 2*argc` 必须等于 S3 写进 `frame+0x60` 的长度（三个 cmd 都是 10 ⇒ 21）。
 *      **任一边单独改 ⇒ 红**（这就是设计 §2.1 的"一致性载体"）。
 *   ② **I-1 汇编期拒绝**：未知 `cmd` · `cmd` 不是 type 0 · `text` 位置给数字 · `cmd=1` 的 dst 给数字 ·
 *      操作数个数错 —— 都必须 `throw`，⛔ 不能"汇编出 BIN、运行期再静默 no-op"。
 *
 * ★ 有效样本 = HUD 的七条 `plugin-op`（cmd=1 ×2 format + cmd=2 ×5 render；cmd=0 冻结但在表里 ⇒ 0 条）。
 *   条数与分种类计数都钉住，防止校验被静默跳过。
 * ★ 只读仓库文本 / 纯函数；不读游戏 / LFS / 构建产物。
 *
 * 运行：`node --test tools/test/plugin-script-cmd-schema.test.mjs`（或 `pnpm test`）
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { BINS, validateCmdSchemas } from '../plugin-bins.mjs';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const HUD_ENTRY = BINS.find((e) => e.id === 'HUD');
const HUD_ASM = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'scripts', 'plugin-bins', 'HUD.asm.txt');
const OPCODE_HEADER = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'src', 'plugin', 'plugin_script_opcode.h');
const PLUGIN_OPCODE = 0x3f2;

/** C++ `kPluginScriptCommands[]` 的静态表（`{0u, 10u, "draw-text"}`）→ `{cmd, argc, name}`。 */
function readCppCommands() {
    const text = fs.readFileSync(OPCODE_HEADER, 'utf8');
    const block = /kPluginScriptCommands\[\]\s*=\s*\{([\s\S]*?)\};/.exec(text);
    assert.ok(block, `${OPCODE_HEADER} 里找不到 kPluginScriptCommands[] 静态表`);
    return [...block[1].matchAll(/\{\s*(\d+)u\s*,\s*(\d+)u\s*,\s*"([^"]*)"\s*\}/g)].map((m) => ({
        cmd: Number.parseInt(m[1], 10),
        argc: Number.parseInt(m[2], 10),
        name: m[3],
    }));
}

/** HUD 条目里 `0x3F2` 的 `cmdSchema`（JS 侧唯一真源）。 */
function readJsSchema() {
    const extra = (HUD_ENTRY.extraOpcodes ?? []).find((e) => e.opcode === PLUGIN_OPCODE);
    assert.ok(extra, `HUD 的 extraOpcodes 里没有 0x${PLUGIN_OPCODE.toString(16)}`);
    assert.ok(Array.isArray(extra.cmdSchema) && extra.cmdSchema.length > 0, 'HUD 的 0x3F2 缺 cmdSchema');
    return extra.cmdSchema;
}

test('★ I-2：C++ kPluginScriptCommands 与 HUD cmdSchema 逐项一致（cmd / argc / name / 长度）', () => {
    const cpp = readCppCommands();
    const js = readJsSchema();
    assert.equal(cpp.length, js.length, `cmd 条数不一致：C++ ${cpp.length} 条 / JS ${js.length} 条`);

    for (const spec of js) {
        const mirror = cpp.find((c) => c.cmd === spec.cmd);
        assert.ok(mirror, `C++ 表缺少 cmd=${spec.cmd}（JS 有）`);
        assert.equal(mirror.argc, spec.argc, `cmd=${spec.cmd} 的 argc 不一致：C++ ${mirror.argc} / JS ${spec.argc}`);
        assert.equal(spec.kinds.length, spec.argc, `cmd=${spec.cmd} 的 kinds 长度必须等于 argc`);
        assert.equal(mirror.name, spec.name, `cmd=${spec.cmd} 的名字不一致：C++ ${mirror.name} / JS ${spec.name}`);
        // S3 的长度 = `1 + 2*argc` dwords（4 B opcode + 8 B/操作数）。
        assert.equal(1 + 2 * spec.argc, 21, `cmd=${spec.cmd} 的长度应为 21 dwords（= 1 + 2*10）`);
    }
    for (const mirror of cpp) {
        assert.ok(js.some((s) => s.cmd === mirror.cmd), `JS cmdSchema 缺少 C++ 表里的 cmd=${mirror.cmd}`);
    }

    // `cmd=0 draw-text-legacy`（冻结）：前 9 个 int（含 cmd）+ 最后 1 个 str。
    const legacy = js.find((s) => s.cmd === 0);
    assert.deepEqual(legacy.kinds, ['int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'str']);
    // `cmd=1 format-text`：dst 是 **str**（type 11），中间 5 个保留 int，text 是 str（type 2）。
    const format = js.find((s) => s.cmd === 1);
    assert.deepEqual(format.kinds, ['int', 'str', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'str']);
    // `cmd=2 draw-text`：与 cmd0 同形（不做模板；r0/r1 必须 0 —— schema 管不到"必须 0"，只判种类）。
    const draw = js.find((s) => s.cmd === 2);
    assert.deepEqual(draw.kinds, ['int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'int', 'str']);
});

test('★ I-1：有效 HUD 通过，且七条 plugin-op 都真的被校验到', () => {
    const text = fs.readFileSync(HUD_ASM, 'utf8');
    const report = validateCmdSchemas(text, HUD_ENTRY);
    assert.equal(report.instructions, 7, `HUD 应有 7 条 plugin-op 通过 schema 校验，实际 ${report.instructions} 条`);
    assert.equal(report.counts.get(1), 2, 'cmd=1 format-text 应有 2 条（第一段 / `, %d 回合后`）');
    assert.equal(report.counts.get(2), 5, 'cmd=2 draw-text 应有 5 条（名字 ×1 + 第一段 ×1 + 第二段三分支）');
    assert.equal(report.counts.get(0), 0, 'cmd=0 仍是冻结兼容项，但 HUD 不再使用');
});

test('★ I-1：未知 cmd / cmd 非 type0 / text 给数字 / cmd1 dst 给数字 / argc 错 —— 都在汇编期抛', () => {
    const text = fs.readFileSync(HUD_ASM, 'utf8');
    const cases = [
        {
            label: '未知 cmd',
            source: text.replace('plugin-op 2 29 8', 'plugin-op 9 29 8'),
            pattern: /未知 cmd=9/,
        },
        {
            label: 'cmd 不是 type 0',
            source: text.replace('plugin-op 2 29 8', 'plugin-op (local-int 8) 29 8'),
            pattern: /cmd 必须是 type 0 立即数/,
        },
        {
            label: 'cmd1 dst 给数字',
            source: text.replace('plugin-op 1 (local-string 0) (local-int 8)', 'plugin-op 1 5 (local-int 8)'),
            pattern: /第 2 个操作数要求 str/,
        },
        {
            label: 'text 位置给数字',
            source: text.replace('u", 本回合"', '123'),
            pattern: /第 10 个操作数要求 str/,
        },
        {
            label: 'argc 少一个',
            source: text.replace('u", 本回合"', ''),
            pattern: /需要 10 个操作数（含 cmd）/,
        },
        {
            label: 'argc 多一个',
            source: text.replace('u", 本回合"', 'u", 本回合" 0'),
            pattern: /需要 10 个操作数（含 cmd）/,
        },
    ];
    for (const c of cases) {
        assert.notEqual(c.source, text, `${c.label} 的样本没改动到文本（替换锚点失效）`);
        assert.throws(() => validateCmdSchemas(c.source, HUD_ENTRY), c.pattern, `${c.label} 应当抛错`);
    }
});
