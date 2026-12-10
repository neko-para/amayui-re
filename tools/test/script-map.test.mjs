/** @env pure @kind gate @why 插件的 lib 里又出现裸 `0x…` 位置字面量（常量表被绕过 / 新读数写死在消费方）—— 换一处取值就没人知道该改哪份，且门会静默不命中 */
/**
 * tools/test/script-map.test.mjs —— "脚本位置 / guest global 只有一个数字真源"的守卫
 *
 * 红了意味着什么（三件都是"变了就是 bug、而且变了**是静默的**）：
 *   ① `apps/emulator-lift/scripts/plugins/` 的根 / `lib/**`（递归）/ `routes/` 里
 *      出现了 `0x…` 字面量 —— 除了 `HEX_ALLOWED` 里列出的常量表
 *      （`lib/engine/positions/<SCRIPT>.ts` = 脚本内位置；`lib/engine/globals/*` = guest global 的 id / 位；
 *      `lib/gamedata.ts` = 游戏数据类别的基址 …）。
 *      危害不是"难读"：同一段区间被写死在两处之后，改一处读数另一处**照样跑**，只是门不命中 /
 *      点不进窗口 ⇒ 表现成"偶发 gate timeout"，没人能看出是哪份数字过期了。
 *   ② 常量表里的导出**重名**（ES module 同文件重名是语法错，但复制粘贴时很容易造成"以为用了新的、
 *      其实是旧的"的假象；这里按名字查一遍，报错时点名）。
 *   ③ 已知消费方（`lib/chains/save.ts` / `lib/chains/help-layer.ts` / `routes/scenario-save07-battle.ts`）不再
 *      import 常量表 —— 那意味着它们把值写成了十进制/字符串形式（钻字面量检查的空子）或者根本没接线。
 *
 * ★ **S1（2026-11-25）起扫两个目录**：入口搬到了 plugin 根，库留在 `lib/`。
 * ★ **2026-11-28（插件布局 v2）起扫 `routes/` + `lib/scene/`**：路由入口搬进 `routes/`（`--plugin`
 *   的 id 也按 `routes/` 找），TITLE 按钮坐标抽到 `lib/engine/scene/TITLE.ts`。只扫其中一个 ⇒ 另一个里的
 *   裸 `0x…` **静默漏检**（本文件的地板断言就是防这个）。`routes/` 只多这一层，⛔ 不递归更深。
 * ★ **2026-12-10（lib 清理 B1）起 `lib/` 递归（`lib/**`）**：常量表搬进 `lib/engine/locals/`、
 *   `lib/plugin-bin-poc/` 等子目录。只 `readdirSync` 一层 ⇒ 子目录里的裸 `0x…` 一个都不扫（静默变弱），
 *   所以白名单同时从**文件名**改成**相对 `scripts/plugins/` 的路径**（`lib/...`），同名文件不再互相免检。
 *   `routes/` 与 plugin 根仍只扫一层。
 * ★ **必须剥注释再扫**：`save.ts` / `scenario-save07-battle.ts` 的头注释里印着同一批区间
 *   （那是给人看的读数台账）—— 朴素扫描会在"已经改对了"的树上误报。`stripComments()` 同时
 *   认得字符串字面量（`//` 在字符串里不是注释），所以 `save.ts` 里 `"0x" + text` 这类写法不会被当成注释吃掉。
 * ★ 允许列表是**相对 `scripts/plugins/` 的路径**（⛔ 不是文件名 / glob）：新增一张常量表、或搬动
 *   已有的一张，都要显式改这里 —— 那正是希望有人停下来想一下的地方。
 *
 * 怎么加一条新位置：把值加进 `lib/engine/positions/<SCRIPT>.ts`（生成物；改锚表后 `gen --write`），消费方 `import`。
 *   guest global 的 id / 位 ⇒ 按子系统加进 `lib/engine/globals/<子系统>.ts`。
 * 运行：`node --test tools/test/script-map.test.mjs`（`@env pure` ⇒ 也在 `pnpm test` 里）。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';

import { REPO_ROOT } from '../lib/paths.mjs';

const PLUGIN_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'scripts', 'plugins');
const LIB_DIR = path.join(PLUGIN_DIR, 'lib');
const CHAINS_DIR = path.join(LIB_DIR, 'chains');
const ROUTES_DIR = path.join(PLUGIN_DIR, 'routes');

/**
 * 唯一允许出现 `0x…` 的文件 —— **相对 `scripts/plugins/` 的路径**（⛔ 不是文件名）。
 * ★ 2026-12-10（lib 清理 B1）从"文件名集合"改成路径键：`lib/` 递归后同 basename 的两张表
 *   （如 `lib/chains/save.ts` 与将来别处的 `save.ts`）不会再互相免检；文件搬家也必须显式改这里。
 *   原 9 项逐一映射，⛔ 不删项。
 */
const POSITION_SCRIPTS = [
    'TITLE', 'GAMESTART', 'FELLOW', 'SAVE', 'SBUNKI', 'FIELD', 'DRAWOBJ', 'REIGN',
    'SELACT', 'BTL', 'ROOM', 'INFO', 'INFOIT', 'ALCHEMY', 'MES', 'ALLMAP',
];
/** B4：位置表按脚本拆成 16 个生成物（`lib/engine/positions/<SCRIPT>.ts`）。 */
const POSITION_FILES = POSITION_SCRIPTS.map((script) => `lib/engine/positions/${script}.ts`);

const HEX_ALLOWED = new Set([
    ...POSITION_FILES, // 脚本内位置（`pos`；每脚本一个生成物，见 `lib/engine/positions/`）
    'lib/engine/globals/help-layer.ts', // ★ 「帮助 / 教程提示层」的 global id / 位
    'lib/engine/globals/save.ts', // ★ 存档界面（`SAVE.BIN`）的页号 global
    'lib/engine/globals/field.ts', // ★ FIELD 的 global id / 位 / 槽范围
    'lib/engine/globals/alchemy.ts', // ★ ALCHEMY 的 global id
    'lib/engine/globals/info.ts', // ★ INFO / INFOIT 的 global id
    'lib/engine/globals/fellow.ts', // ★ FELLOW / MENU 的 global id
    'lib/engine/globals/selstage.ts', // ★ SELSTAGE 过滤链的 global id / 位 / 行宽
    'lib/gamedata.ts', // ★ 游戏数据类别**基址的唯一真源**（item/building/unit/skill 的 base；上界是十进制）
    'lib/engine/script-ids.ts', // ★ **unified file id** 的唯一真源（ALF 文件表下标；⛔ 不是 guest global）
    'lib/engine/locals/alchemy-input.ts', // ★ **guest local** 输入槽号 / 按钮位的唯一真源（← `lib/guest-input.ts`；⛔ 与 global 池不是同一空间）
    'lib/engine/locals/infoit.ts', // ★ **INFOIT 的 guest local**（tab / 滚动首行 / 每 tab 项数 / 列表表体）的唯一真源（← `lib/infoit-locals.ts`）
    'lib/drivers/load-stage-plan.ts', // ★ **构建期预编译的 SETSTAGE 载入图字节**（`LOAD_STAGE_PLAN`；0x… 是**数据字节**，不是位置 / global）
    'lib/plugin-vortex-hud/plans.ts', // ★ **魔物の渦 HUD 的两段预编译字节**（`VORTEX_HUD_*`；0x… 是**数据字节**）
    'lib/plugin-bin-poc/bin-builder.ts', // ★ v4 BIN 的**格式常量**（签名 / 头长 / opcode / 字段偏移；← `lib/bin-builder.ts`；位置与 global 仍走各自真源）
    'plugin-bin-poc.ts', // ★ 脚本 BIN 注册探针：0x… 是 **opcode / scratch global / 魔数**（数据），入口 pos 已 import `DRAWOBJ_SCRIPTLET_JMP`
]);

/** 必须 import 常量表的消费方（③）；`dir` 区分根上的入口 / `lib/` 的库 / `routes/` 的路由。 */
const CONSUMERS = [
    { dir: CHAINS_DIR, file: 'save.ts', table: '../engine/positions/SAVE.ts' },
    { dir: CHAINS_DIR, file: 'save.ts', table: '../engine/positions/SBUNKI.ts' },
    // ★ 2026-12-08：「关帮助层」从 scenario 挪进共享链（bootToTitle + loadSave 各一次）
    //   ⇒ guest global 的消费方是这两个 lib，不再是路由。
    { dir: CHAINS_DIR, file: 'save.ts', table: '../engine/globals/save.ts' },
    { dir: CHAINS_DIR, file: 'help-layer.ts', table: '../engine/globals/help-layer.ts' },
    { dir: ROUTES_DIR, file: 'scenario-save07-battle.ts', table: '../lib/engine/positions/FIELD.ts' },
    { dir: ROUTES_DIR, file: 'scenario-save07-battle.ts', table: '../lib/engine/positions/BTL.ts' },
    { dir: ROUTES_DIR, file: 'scenario-save07-battle.ts', table: '../lib/engine/positions/SELACT.ts' },
];

/**
 * 剥掉 `//…` 与 `/*…*\/` 注释，**保留字符串字面量原样**（包括字符串里的 `//`）。
 * @param {string} text
 * @returns {string} 与原文等长的代码骨架（换行保留 ⇒ 行号仍可算）
 */
export function stripComments(text) {
    let out = '';
    let i = 0;
    while (i < text.length) {
        const c = text[i];
        const d = i + 1 < text.length ? text[i + 1] : '';
        if (c === '/' && d === '/') {
            while (i < text.length && text[i] !== '\n') i += 1;
            continue;
        }
        if (c === '/' && d === '*') {
            i += 2;
            while (i < text.length && !(text[i] === '*' && text[i + 1] === '/')) {
                if (text[i] === '\n') out += '\n';  // 行号不漂
                i += 1;
            }
            i += 2;
            continue;
        }
        if (c === '"' || c === "'" || c === '`') {
            const quote = c;
            out += c;
            i += 1;
            while (i < text.length) {
                if (text[i] === '\\') {
                    out += text[i] + (i + 1 < text.length ? text[i + 1] : '');
                    i += 2;
                    continue;
                }
                out += text[i];
                if (text[i] === quote) {
                    i += 1;
                    break;
                }
                i += 1;
            }
            continue;
        }
        out += c;
        i += 1;
    }
    return out;
}

/** 扫一段代码里的 `0x…` 字面量（返回 `[{literal, line}]`；`code` 必须已剥注释）。 */
export function findHexLiterals(code) {
    const found = [];
    const re = /0[xX][0-9A-Fa-f]+/g;
    let m;
    while ((m = re.exec(code)) !== null) {
        const line = code.slice(0, m.index).split('\n').length;
        found.push({ literal: m[0], line });
    }
    return found;
}

/**
 * `lib/` **递归**下的全部 `.ts`（子目录 = 常量表的新落点，见 `lib/` 清理设计）：
 * 一层 `readdirSync` 会让新子目录里的裸 `0x…` **静默漏检**（本文件的地板断言就是防这个）。
 * @param {string} dir
 * @param {string} prefix 相对 `scripts/plugins/` 的前缀（以 `/` 结尾）
 * @param {{ rel: string, name: string, file: string }[]} entries
 */
function walkLib(dir, prefix, entries) {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
        const rel = prefix + ent.name;
        const file = path.join(dir, ent.name);
        if (ent.isDirectory()) {
            walkLib(file, rel + '/', entries);
        } else if (ent.name.endsWith('.ts')) {
            entries.push({ rel, name: ent.name, file });
        }
    }
}

/**
 * 各目录下的全部 `.ts`：`{ rel, name, file }`（`rel` 是相对 `scripts/plugins/` 的展示路径）。
 * ★ `lib/` 递归（`lib/**`）；`routes/` 与 plugin 根仍只扫一层（`--plugin` 的 id 也只查这两层）。
 * ★ 读不到目录 ⇒ 直接抛 —— 路径错了不许变成"0 个文件 ⇒ 恒绿"。
 */
function pluginFiles() {
    const entries = [];
    walkLib(LIB_DIR, 'lib/', entries);
    for (const [dir, prefix] of [
        [ROUTES_DIR, 'routes/'],
        [PLUGIN_DIR, ''],
    ]) {
        for (const name of fs.readdirSync(dir)) {
            if (!name.endsWith('.ts')) continue;
            entries.push({ rel: prefix + name, name, file: path.join(dir, name) });
        }
    }
    return entries.sort((a, b) => a.rel.localeCompare(b.rel));
}

test('script-map/scanner-strips-comments：注释里的 0x 不算，代码里的 0x 一定算（否则本守卫会恒绿或误报）', () => {
    const snippet = [
        '// 注释里的 0x0B18 与 /* 0x1234 */ 都不该算',
        'const a = "not a literal 0x";',  // 后面没有十六进制位 ⇒ 不是字面量
        'const b = 0x0b18;',
        'const url = "http://example.invalid/x";',  // 字符串里的 // 不是注释
        'const c = 0xFF; // 行尾注释 0x999',
    ].join('\n');
    const code = stripComments(snippet);
    const found = findHexLiterals(code).map((x) => x.literal);
    assert.deepEqual(found, ['0x0b18', '0xFF'], `剥注释后的扫描结果不对：${JSON.stringify(found)}`);
    // 字符串没被当成注释吃掉（否则上面 `const url` 之后的代码会整段消失）
    assert.ok(code.includes('const c = 0xFF;'), '剥注释把字符串里的 // 当成了注释');
    assert.ok(!code.includes('0x999'), '行尾注释没被剥掉');
});

test('script-map/no-bare-hex：plugins 根 + lib/**（递归）+ routes/ 里除常量表外不许出现 `0x…` 字面量（剥注释后）', () => {
    const files = pluginFiles();
    // 地板：三个扫描面（`lib/**` / `routes/` / plugin 根）都真的扫到了（路径错 / 后缀变 / 漏扫 ⇒ 不许空扫描变绿）。
    assert.ok(files.length >= 10, `只扫到 ${files.length} 个 .ts（${PLUGIN_DIR}）—— 路径 / 后缀变了？`);
    const names = new Set(files.map((f) => f.rel));
    assert.ok(names.has('lib/chains/save.ts'), `lib/chains/ 里没有 save.ts：${[...names].join(', ')}`);
    assert.ok(
        POSITION_FILES.every((rel) => names.has(rel)) &&
            names.has('lib/engine/globals/field.ts') &&
            names.has('lib/engine/globals/alchemy.ts') &&
            names.has('lib/engine/globals/help-layer.ts') &&
            names.has('lib/engine/globals/save.ts') &&
            names.has('lib/engine/globals/info.ts') &&
            names.has('lib/engine/globals/fellow.ts') &&
            names.has('lib/engine/globals/selstage.ts'),
        `lib/ 里没有常量表：${[...names].join(', ')}`,
    );
    assert.ok(names.has('lib/engine/scene/TITLE.ts'), `lib/engine/scene/ 里没有 TITLE.ts：${[...names].join(', ')}`);
    // ★ 2026-12-10（lib 清理 B1）：`lib/` 递归。新子目录必须真的被扫到 —— 一层 readdir 会漏掉
    //   被搬走的常量表（`bin-builder` / `infoit` / `alchemy-input`），而它们正是 `0x…` 的真源。
    assert.ok(
        names.has('lib/plugin-bin-poc/bin-builder.ts') &&
            names.has('lib/engine/locals/infoit.ts') &&
            names.has('lib/engine/locals/alchemy-input.ts'),
        `lib/ 递归没扫到 B1 搬走的文件（仍是只扫一层？）：${[...names].join(', ')}`,
    );
    // ★ 2026-12-10（lib 清理 B2）：基建目录 / 引擎目录 / 驱动目录也必须真的被扫到。
    assert.ok(
        names.has('lib/chains/gates.ts') &&
            names.has('lib/chains/boot-to-title.ts') &&
            names.has('lib/engine/script-ids.ts') &&
            names.has('lib/engine/scene/ALCHEMY.ts') &&
            names.has('lib/drivers/map-units.ts') &&
            names.has('lib/drivers/map-units.generated.ts') &&
            names.has('lib/drivers/load-stage-plan.ts') &&
            names.has('lib/plugin-vortex-hud/plans.ts') &&
            names.has('lib/scriptlet-image.ts'),
            names.has('lib/format.ts') &&
            names.has('lib/engine/read.ts') &&
            names.has('lib/chains/help-layer.ts') &&
            names.has('lib/plugin-field-point-visible/apply.ts'),
        `lib/ 递归没扫到 B2 目录化的文件：${[...names].join(', ')}`,
    );
    // ★ 路由入口必须真的被扫到（v2 的移动就是把入口搬到这里；漏扫 ⇒ 整个 routes/ 目录静默失守）。
    assert.ok(
        names.has('routes/scenario-save07-battle.ts') && names.has('routes/load-save.ts'),
        `routes/ 里没扫到已知入口：${[...names].join(', ')}`,
    );

    const violations = [];
    for (const entry of files) {
        if (HEX_ALLOWED.has(entry.rel)) continue;
        const code = stripComments(fs.readFileSync(entry.file, 'utf8'));
        for (const hit of findHexLiterals(code)) {
            violations.push(`${entry.rel}:${hit.line}  ${hit.literal}`);
        }
    }
    assert.deepEqual(
        violations,
        [],
        '插件脚本里出现了裸 `0x…` 字面量（位置 / global 只有一个数字真源）：\n  ' +
            `${violations.join('\n  ')}\n` +
            '要么 `import { … } from "./lib/engine/positions/<SCRIPT>.ts"`（guest global 走 "./lib/engine/globals/<子系统>.ts"；' +
            '`lib/` 内部按自身位置写相对路径），' +
            '要么把新值加进锚表并 `pnpm tools script-positions gen --write`。⛔ 不要为了方便就地写死 —— 换个读数时另一份会静默过期。',
    );
});

test('script-map/consumers-import-table：已知消费方必须 import 常量表（防止把值写成十进制绕过字面量检查）', () => {
    const missing = [];
    for (const { dir, file, table } of CONSUMERS) {
        const text = fs.readFileSync(path.join(dir, file), 'utf8');
        if (!text.includes(`from "${table}"`)) missing.push(`${path.basename(dir)}/${file} 没有 import ${table}`);
    }
    assert.deepEqual(missing, [], missing.join('\n'));
});

test('script-map/positions-export-names-unique：`engine/positions/*.ts` 的导出常量名全局不重复', () => {
    const seen = new Set();
    const dup = [];
    let total = 0;
    for (const rel of POSITION_FILES) {
        const text = fs.readFileSync(path.join(PLUGIN_DIR, rel), 'utf8');
        const re = /^\s*export\s+const\s+([A-Za-z_$][\w$]*)\s*=/gm;
        let m;
        while ((m = re.exec(text)) !== null) {
            total += 1;
            const n = m[1];
            if (seen.has(n)) dup.push(`${n}（${rel}）`);
            seen.add(n);
        }
    }
    assert.ok(total > 0, '`engine/positions/*.ts` 里一个 `export const` 都没解析到（形态变了？）');
    assert.deepEqual(dup, [], '`engine/positions/*.ts` 里重复导出了：' + dup.join(', '));
});
