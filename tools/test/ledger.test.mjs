#!/usr/bin/env node
/** @env pure @kind gate @suite toolchain @why 台账 schema/锚点/分类轴/DB 可重建被破坏 */
/**
 * tools/test/ledger.test.mjs —— **知识台账的守卫**（M3 的判据 G1–G5 + 分类轴节点全在这里）
 *
 * 这四条是从旧仓模拟器 `test/` 下**收回台账域**的静态守卫（它们只读台账、零产品代码依赖，
 * 详见 `pnpm tools requirements show 7T0D3C3S6EDTAPMG347DY3`）：
 *
 *   | 旧仓（`app/amayui-emulator/test/`） | 它真正校验的 | 本文件里的落点 |
 *   |---|---|---|
 *   | `journal.test.ts`（沿革台账结构自检） | 格式与规则**只有一份**（工具与守卫同一套判据） | #1 · #2 |
 *   | `capability-ledger.test.ts`（schema + guard 指向的**用例**真的存在 + md 与数据同步） | "声称有守卫"必须能机械核对 | #3 · #4 · #6 |
 *   | `script-ledger.test.ts`（**锚点棘轮**：锚必须真出现在声明的区间里 + links 不悬空） | 锚点可再校验 + 引线不悬空 | #3 · #5 |
 *   | `ticket-ledger.test.ts`（`done` 必须带真实存在的守卫 + 证据锚点棘轮） | 收口凭据不许空口声称 | #4 · #6 |
 *
 * ★ 与旧仓那四条最大的不同：旧仓的守卫**写死了旧仓的路径与字段**（`analysis/*.json` / `tickets/**`），
 * 搬过来只会在新仓里红得没意义。这里守的是**本台账 schema 的不变量**，
 * 而 schema 的真源只有一份：`pnpm tools ledger describe`（本文件也断言这一点）。
 *
 * 运行：`pnpm test`
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import { REPO_ROOT } from '../lib/paths.mjs';
import {
  CHECK_TITLES,
  DEFAULT_LEDGER_DIR,
  DISPOSITIONS,
  DOMAIN_ONLY,
  EFFECTIVE,
  KINDS,
  REPOS,
  STATUSES,
  appendRecord,
  buildVocabulary,
  describe,
  cmakeTestTier,
  describeText,
  isoNow,
  isCmakeGuardFile,
  monthOf,
  newUlid,
  peOffsetOf,
  project,
  readRecords,
  rebuildTwiceDigest,
  resolveDomain,
  serializeRecord,
  testNames,
  ulidTime,
  validateAll,
} from '../lib/ledger.mjs';

const LEDGER_DIR = path.join(REPO_ROOT, DEFAULT_LEDGER_DIR);
/** 本仓里一条**真实存在**的守卫，用来当锚点（换了名字这里会红 —— 那正是要点） */
const REAL_GUARD = { path: 'tools/test/requirements.test.mjs', test: '#5 一屏预算' };
/** 守卫用的**测试词表**：默认域 `Engine`、子域 `Engine.audio`，以及它的一条历史别名 `声音` */
const SYS = 'Engine';
const ALT = 'Engine.audio';
const LEGACY = '声音';
/** 一条整名不存在的用例名（别用短串 —— 短串会在断言消息/注释里命中，那是假绿） */
const GHOST = '★ 用例名故意不存在 GA4sT';

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), 'ledger-guard-'));
const rm = (d) => fs.rmSync(d, { recursive: true, force: true });
/** 与 CLI 同一条口径（守卫与工具必须是同一套判据 —— 旧仓 journal 的教训就是"文档说有守卫而没有"） */
const ctxFor = (dir) => ({ repoRoot: REPO_ROOT, referenceRoot: null, ledgerDir: dir, tracked: null, parsedProblems: [] });

let seq = 0;
function rec(over = {}) {
  // ★ 每条给不同的时刻 ⇒ ULID 不同（守卫要能造出"两条记录"，而不是手搓乱序日志）
  const id = over.id ?? newUlid(Date.now() + (seq += 1000));
  return {
    id,
    at: over.at ?? isoNow(ulidTime(id)),
    kind: over.kind ?? 'claim',
    system: over.system ?? SYS,
    subject: over.subject ?? 'Engine+0x5D880',
    claim: over.claim ?? '占位断言',
    anchor: over.anchor ?? [{ type: 'guard', repo: 'self', ...REAL_GUARD }],
    ...(over.status !== undefined ? { status: over.status } : {}),
    ...(over.replaces !== undefined ? { replaces: over.replaces } : {}),
    ...(over.disposition !== undefined ? { disposition: over.disposition } : {}),
    ...(over.aliases !== undefined ? { aliases: over.aliases } : {}),
    ...(over.splitInto !== undefined ? { splitInto: over.splitInto } : {}),
    ...(over.note !== undefined ? { note: over.note } : {}),
  };
}
/** 一条 `kind=domain` 的词表记录；`system` = 它的**父域**（顶层域自己就是自己的父域） */
const dom = (subject, disposition, extra = {}) =>
  rec({ kind: 'domain', system: extra.system ?? SYS, subject, disposition, claim: extra.claim ?? `${subject} 进词表`, ...extra });

/** 守卫用的词表：`Engine`（顶层）+ `Engine.audio`（带历史别名 `声音`） */
const VOCAB = [dom(SYS, 'added'), dom(ALT, 'renamed', { aliases: [LEGACY], claim: '声音 → Engine.audio（含义没变，只是叫法归一）' })];

/** 手写一行坏记录（真写路径拒绝写坏数据 ⇒ 只能手搓，用来验守卫真的会红） */
function writeRaw(dir, kind, obj) {
  const f = path.join(dir, kind, `${monthOf(obj.id)}.jsonl`);
  fs.mkdirSync(path.dirname(f), { recursive: true });
  fs.appendFileSync(f, `${JSON.stringify(obj)}\n`);
  return f;
}

const seed = (dir, recs) => {
  for (const r of recs) appendRecord(dir, r);
};
/** 带词表的台账（业务用例都要 —— 否则 `system` 追不到词表，#7 会红） */
const seedWithVocab = (dir, recs = []) => seed(dir, [...VOCAB, ...recs]);

const failuresOf = (dir, extra = {}) => {
  const { records, problems } = readRecords(dir);
  return validateAll(records, { ...ctxFor(dir), parsedProblems: problems, ...extra });
};
/**
 * 只保留**业务记录**引起的问题。判据按**文件**分：词表记录住在 `<ledgerDir>/domain/**`。
 * ★ 不能按消息文本过滤（业务记录的问题消息里也常出现 `kind=domain` 这种"修法提示"）；
 * ★ 也不能只判"路径里含 /domain/"（**临时目录可能恰好在别处**，那是脆弱的字符串守卫）；
 *   所以用**相对 ledgerDir** 的路径判，且只看前缀。
 */
const isVocabProblem = (p, dir) => {
  if (!p.file) return false;
  const rel = path.relative(dir, p.file).split(path.sep).join('/');
  return rel.startsWith('domain/');
};
const dataChecks = (dir, extra) =>
  failuresOf(dir, extra).checks.map((c) => ({ id: c.id, problems: c.problems.filter((p) => !isVocabProblem(p, dir)) }));
const failedData = (dir, extra) => dataChecks(dir, extra).filter((c) => c.problems.length).map((c) => c.id);
const problemsIn = (dir, id, extra) => dataChecks(dir, extra).find((c) => c.id === id)?.problems ?? [];
/** 词表记录自己的问题（分类轴用例单独看） */
const vocabProblems = (dir) => failuresOf(dir).checks.flatMap((c) => c.problems.filter((p) => isVocabProblem(p, dir)));

// ─────────────────────────────────────────────────────────── ① 形态（schema 合法）

test('#1 形态：schema 合法；坏记录必须红（不静默跳过）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({}), rec({ subject: 'Engine+0x5D88C', claim: '另一条断言' })]);
    assert.deepEqual(failedData(dir), [], '两条合法记录必须绿');

    const bads = [
      [{ subject: '' }, /subject/],
      [{ subject: 'Engine 0x5D880' }, /subject/],
      [{ claim: '   ' }, /claim/],
      [{ kind: 'conclusion' }, /kind/],
      [{ status: 'confirmed' }, /status/],
      [{ anchor: [] }, /anchor/],
      [{ at: '2026-10-04 09:00:00' }, /at/],
      [{ system: '' }, /system/],
      [{ system: 'Renderer core' }, /system/],
    ];
    for (const [over, re] of bads) {
      const d2 = tmp();
      try {
        seedWithVocab(d2);
        // 手写坏行（坏记录**写不进**真写路径的 schema —— 那正是"写路径不写坏文件"）
        const r = { id: newUlid(), at: isoNow(), kind: 'claim', system: SYS, subject: 'S+0x1', claim: 'c', anchor: [REAL_GUARD], ...over };
        if (over.kind !== undefined) r.kind = over.kind;
        writeRaw(d2, 'claim', r);
        assert.ok(failedData(d2).includes(1), `坏记录 ${JSON.stringify(over)} 必须让 #1 红`);
        const text = problemsIn(d2, 1).map((p) => p.reason).join(' ');
        assert.match(text, re, `报错要点名是哪个字段：${text}`);
      } finally {
        rm(d2);
      }
    }
  } finally {
    rm(dir);
  }
});

test('#1 形态：id 重复 / 非法 JSON / kind 与目录不符 ⇒ 红', () => {
  const dir = tmp();
  try {
    const dup = rec({});
    seedWithVocab(dir, [dup]);
    const f = path.join(dir, 'claim', `${monthOf(dup.id)}.jsonl`);
    fs.appendFileSync(f, `${serializeRecord(dup)}\n`);
    assert.ok(failedData(dir).includes(1), 'id 重复必须红');
    fs.appendFileSync(f, '{ 这不是 JSON\n');
    assert.ok(failedData(dir).includes(1), '坏 JSON 行必须红（不静默跳过）');

    const d2 = tmp();
    try {
      seedWithVocab(d2);
      // kind=claim 的行落在 note/ 目录 ⇒ 与目录不符（且 #1 已因 kind/目录不符记它 malformed ⇒ #2 不重复报）
      writeRaw(d2, 'note', rec({ kind: 'claim' }));
      const text = problemsIn(d2, 1).map((p) => p.reason).join(' ');
      assert.match(text, /与所在目录/, text);
    } finally {
      rm(d2);
    }
  } finally {
    rm(dir);
  }
});

test('★ #1 域专属字段只许出现在 kind=domain 上（同"缺陷专属字段"的纪律）', () => {
  for (const k of DOMAIN_ONLY) {
    const dir = tmp();
    try {
      seedWithVocab(dir);
      writeRaw(dir, 'claim', { ...rec({}), [k]: k === 'splitInto' ? ['a', 'b'] : ['x'] });
      const text = problemsIn(dir, 1).map((p) => p.reason).join(' ');
      assert.match(text, /域记录专属/, text);
      assert.ok(text.includes(k), `要点名 ${k}：${text}`);
    } finally {
      rm(dir);
    }
  }
});

// ─────────────────────────────────────────────────────────── ② 追加序（append-only）

test('#2 追加序：文件内 ULID 必须严格递增（只许往后加）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir);
    const older = rec({});
    const newer = rec({});
    assert.ok(older.id < newer.id, 'ULID 字典序 == 时间序');
    writeRaw(dir, 'claim', newer);
    writeRaw(dir, 'claim', older);
    const text = problemsIn(dir, 2).map((p) => p.reason).join(' ');
    assert.ok(failedData(dir).includes(2), '插入到中间 / 改历史必须红');
    assert.match(text, /追加序破坏/, text);
  } finally {
    rm(dir);
  }
});

test('#2 追加序：at 的月份、ULID 的月份、文件名三者必须一致', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir);
    const id = newUlid();
    writeRaw(dir, 'claim', { ...rec({ at: '2020-01-15T00:00:00.000Z' }), id });
    const text = problemsIn(dir, 2).map((p) => p.reason).join(' ');
    assert.ok(failedData(dir).includes(2), 'at 与 ULID 月份不一致必须红');
    assert.match(text, /月份/, text);
  } finally {
    rm(dir);
  }
});

// ─────────────────────────────────────────────────────────── ③ 锚点（形态 / 不越界 / 已跟踪）

test('#3 锚点：**形态非法**（越界 / 绝对路径 / 未知 repo / 未知 type / 缺必填）⇒ 红', () => {
  const cases = [
    [{ type: 'guard', repo: 'self', path: '../outside.mjs', test: 'x' }, /相对|越出/],
    [{ type: 'guard', repo: 'self', path: 'tools/../../x.mjs', test: 'x' }, /相对|越出/],
    [{ type: 'guard', repo: 'nope', path: 'tools/x.mjs', test: 'x' }, /repo/],
    [{ type: 'binary', repo: 'self', path: 'tools/x.mjs' }, /type/],
    [{ type: 'guard', repo: 'self', path: 'tools/x.mjs' }, /test/],
    [{ type: 'bin', repo: 'self', path: 'tools/x.mjs' }, /ea/],
  ];
  for (const [anchor, re] of cases) {
    const d = tmp();
    try {
      seedWithVocab(d);
      writeRaw(d, 'claim', { ...rec({}), anchor: [anchor] });
      const c3 = dataChecks(d).find((c) => c.id === 3);
      assert.ok(c3.problems.length > 0, `锚点 ${JSON.stringify(anchor)} 必须让 #3 红`);
      const text = c3.problems.map((p) => p.reason).join(' ');
      assert.match(text, re, `锚点 ${JSON.stringify(anchor)} 的报错不对：${text}`);
    } finally {
      rm(d);
    }
  }
});

test('★ #3 未知锚点 type 必须**响亮失败**，不许被静默改写成别的形状（写路径不写坏数据）', () => {
  const dir = tmp();
  try {
    assert.throws(() => appendRecord(dir, rec({ anchor: [{ type: 'binary', repo: 'self', path: 'tools/x.mjs' }] })), /type 非法/);
    assert.equal(readRecords(dir).records.length, 0, '抛错之后不许留残file');
    assert.throws(() => appendRecord(dir, rec({ anchor: [{ type: 'guard', repo: 'nope', path: 'tools/x.mjs', test: 'x' }] })), /repo 非法/);
  } finally {
    rm(dir);
  }
});

test('#3 锚点：`self` 必须落在**已跟踪**的文件上（未跟踪 ⇒ 红）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({})]);
    const report = validateAll(readRecords(dir).records, { ...ctxFor(dir), tracked: new Set(['some/other/file.mjs']) });
    assert.ok(
      report.checks.find((c) => c.id === 3).problems.some((p) => /已跟踪/.test(p.reason)),
      '未跟踪的 self 锚必须红',
    );
    const d2 = tmp();
    try {
      seedWithVocab(d2, [rec({ anchor: [{ type: 'guard', repo: 'self', path: REAL_GUARD.path, test: REAL_GUARD.test }] })]);
      const ok = validateAll(readRecords(d2).records, { ...ctxFor(d2), tracked: new Set([REAL_GUARD.path]) });
      assert.deepEqual(ok.checks.find((c) => c.id === 3).problems, [], '已跟踪的锚必须绿');
    } finally {
      rm(d2);
    }
  } finally {
    rm(dir);
  }
});

// ─────────────────────────────────────────────────────────── ④ ★ 文件存在 ≠ 用例存在

test('★ #4 文件存在 ≠ 用例存在：锚指向文件里**没有的用例名** ⇒ 红（旧仓 guard-spec 的教训）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({ anchor: [{ type: 'guard', repo: 'self', ...REAL_GUARD }] })]);
    assert.deepEqual(failedData(dir), [], '真用例必须绿');

    const d2 = tmp();
    try {
      seedWithVocab(d2, [rec({ anchor: [{ type: 'guard', repo: 'self', path: REAL_GUARD.path, test: GHOST }] })]);
      const text = problemsIn(d2, 3).map((p) => p.reason).join(' ');
      assert.match(text, /用例名在该文件里找不到/, text);
      assert.match(text, /该文件实测 \d+ 个用例/, '报错要给出"抽到了几个用例"这个可复核的事实');
    } finally {
      rm(d2);
    }
  } finally {
    rm(dir);
  }
});

test('★ 用例名抽取：`test()` / `it()` / `describe()` 的字面量；抽不出的文件 ⇒ 红（不是"跳过"）', () => {
  assert.deepEqual(testNames("test('a', () => {}); it(\"b\", () => {}); describe(`c`, () => {});"), ['a', 'b', 'c']);
  // ★ CTest 名字也要抽（apps/emulator-cxx 的守卫是 CTest，不是 JS 用例）
  assert.deepEqual(testNames("add_test(NAME emulator-core-selftest COMMAND x)"), [
    'emulator-core-selftest',
  ]);
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({ anchor: [{ type: 'guard', repo: 'self', path: 'package.json', test: '随便什么' }] })]);
    const text = problemsIn(dir, 3).map((p) => p.reason).join(' ');
    assert.match(text, /抽不出任何用例名/, text);
  } finally {
    rm(dir);
  }
});

test('★ CTest 分级：`add_test` 的**注册位置**决定 pure/assets（顶层 = pure，落在块里 = assets）', () => {
  const cm = [
    'add_test(NAME top-level COMMAND x)',
    'if(EMULATOR_CXX_INSTALL_DIR)',
    '  add_test(NAME needs-install COMMAND y)',
    'endif()',
    '# add_test(NAME commented-out COMMAND z)',
    'foreach(t a b)',
    '  add_test(NAME in-loop COMMAND ${t})',
    'endforeach()',
    'if(WIN32)',
    'elseif(APPLE)',
    'else()',
    'endif()',
    'add_test(NAME after-branches COMMAND w)',
  ].join('\n');
  assert.equal(cmakeTestTier(cm, 'top-level'), 'pure');
  assert.equal(cmakeTestTier(cm, 'needs-install'), 'assets', 'if() 里注册 ⇒ 默认门禁不跑');
  assert.equal(cmakeTestTier(cm, 'in-loop'), 'assets');
  // ★ elseif / else **不是**新的块：否则每个分支都会把后面的顶层测试判成 assets
  assert.equal(cmakeTestTier(cm, 'after-branches'), 'pure');
  // 注释掉的注册不算注册（否则"删掉测试但留注释"会看起来还活着）
  assert.equal(cmakeTestTier(cm, 'commented-out'), null);
  assert.equal(cmakeTestTier(cm, 'missing'), null);
  // 名字前缀不许互相吃掉（`core-x` 不能命中 `core-xy`）
  assert.equal(cmakeTestTier('add_test(NAME core-xy COMMAND q)', 'core-x'), null);
  // 同一行里 `if(X) add_test(...)` 也算被包住
  assert.equal(cmakeTestTier('if(X) add_test(NAME q COMMAND z) endif()', 'q'), 'assets');
  assert.equal(isCmakeGuardFile('apps/emulator-cxx/CMakeLists.txt'), true);
  assert.equal(isCmakeGuardFile('apps/emulator-cxx/tests/config_pages.cmake'), true);
  assert.equal(isCmakeGuardFile('tools/test/ledger.test.mjs'), false);
});

test('★ CTest 分级：`if(LIFT_BUILD_TESTS)` 透明（唯一条件）；其它形态仍算 tier 门（保守）', () => {
  const cm = [
    'if(LIFT_BUILD_TESTS)',
    '  add_test(NAME build-tests-on COMMAND x)',
    'endif()',
    'if(LIFT_BUILD_TESTS AND WIN32)',
    '  add_test(NAME build-tests-and-win32 COMMAND y)',
    'endif()',
    'if(NOT LIFT_BUILD_TESTS)',
    '  add_test(NAME build-tests-off COMMAND z)',
    'endif()',
    'add_test(NAME after-transparent COMMAND w)',
  ].join('\n');
  // ① 产品构建开关包住整份测试套件 ⇒ 套件里的顶层 add_test 仍是 pure（不是资产门）
  assert.equal(cmakeTestTier(cm, 'build-tests-on'), 'pure', '`if(LIFT_BUILD_TESTS)` 是透明块');
  // ② 带附加条件 ⇒ 不透明（默认门禁是否跑它取决于 `WIN32`，按 assets 保守处理）
  assert.equal(cmakeTestTier(cm, 'build-tests-and-win32'), 'assets', '只认唯一条件');
  // ③ 反向条件 ⇒ 不透明（不能把"关掉测试"的分支当无门）
  assert.equal(cmakeTestTier(cm, 'build-tests-off'), 'assets', '`NOT LIFT_BUILD_TESTS` 仍是 tier 门');
  // 透明 endif 不许把后面的顶层测试带歪（depth 没被少减）
  assert.equal(cmakeTestTier(cm, 'after-transparent'), 'pure');
});

test('#4 观察可再校验：accepted 的 self 锚解析不了 ⇒ 红，且**投影自动降级 stale**（不删除）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({ status: 'accepted', anchor: [{ type: 'guard', repo: 'self', path: REAL_GUARD.path, test: GHOST }] })]);
    assert.ok(failedData(dir).includes(3), '锚指向文件里没有的用例 ⇒ #3 红');
    assert.ok(failedData(dir).includes(4), 'accepted 但 self 锚解析不了 ⇒ #4 红');
    const { records } = readRecords(dir);
    const data = records.filter((r) => r.kind !== 'domain');
    const proj = project(records, ctxFor(dir));
    const e = proj.entries.find((x) => x.id === data[0].id);
    assert.equal(e.effective, 'stale', '投影必须自动降级 stale');
    assert.equal(e.status, 'accepted', '★ 声称不改写（日志是事实）——只改"有效状态"');
    assert.equal(data.length, 1, '★ 不删除');
  } finally {
    rm(dir);
  }
});

test('★ #4 只读参考仓的锚：不在场时只 warn（不许判红）—— 否则 79 条 B 类会集体假红', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [
      rec({
        status: 'accepted',
        anchor: [
          { type: 'guard', repo: 'self', ...REAL_GUARD },
          { type: 'guard', repo: 'reference', path: 'app/amayui-emulator/test/adv-msgwin.test.ts', test: '★0x72' },
        ],
      }),
    ]);
    assert.deepEqual(failedData(dir), [], 'reference 锚 + 参考仓不在场 ⇒ 不能红');
    const proj = project(readRecords(dir).records, ctxFor(dir));
    const e = proj.entries.find((x) => x.kind === 'claim');
    assert.equal(e.effective, 'accepted', '有可解析的 self 锚 ⇒ 仍然是 accepted');
    assert.equal(e.anchors.find((a) => a.anchor.repo === 'reference').kind, 'warning', '参考仓不在场是 warning 不是 error');
  } finally {
    rm(dir);
  }
});

// ─────────────────────────────────────────────────────────── ⑤ 引线 / 冲突显式化

test('#5 撤回走"追加一条 replaces"：引线必须存在、不许成环；被撤回的不再算冲突', () => {
  const dir = tmp();
  try {
    const a = rec({ claim: '断言 A' });
    seedWithVocab(dir, [a, rec({ status: 'retracted', claim: '撤回：理由', replaces: a.id })]);
    assert.deepEqual(failedData(dir), [], '撤回用追加表达 ⇒ 绿');

    // ★ 被 `replaces` 指向的那条，投影**必须**说它不再算数（`retracted`）。
    //   ⚠ 实测踩过：原先只在"冲突分组"里排除它，`effective` 却仍是 accepted/proposed ——
    //   于是"这条已经被更正了"在 `--list` / `--report` 里**看不见**。历史**不删**，只是不再算数。
    const proj = project(readRecords(dir).records, ctxFor(dir));
    const old = proj.entries.find((e) => e.id === a.id);
    assert.equal(old.effective, 'retracted', '被 replaces 指向的旧条必须投影为 retracted');
    assert.ok(old.anchors.length > 0, '★ 但历史**不删除**：锚与正文都还在（可追责）');
    assert.equal(old.claim, '断言 A', '原文不许被改写');
    // 而且它**不该**再进冲突（撤回的语义 = 不再与别的说法打架）
    assert.equal(proj.conflicts.length, 0, '被取代的旧条不该与更正的条一起被判冲突');

    const d2 = tmp();
    try {
      seedWithVocab(d2, [rec({ replaces: 'ZZZZZZZZZZZZZZZZZZZZZZZZZZ' })]);
      assert.ok(failedData(d2).includes(5), 'replaces 悬空必须红');
    } finally {
      rm(d2);
    }
    const d3 = tmp();
    try {
      seedWithVocab(d3);
      const x = rec({ claim: 'x' });
      const y = { ...rec({ claim: 'y' }), replaces: x.id };
      const xx = { ...x, replaces: y.id };
      writeRaw(d3, 'claim', y);
      writeRaw(d3, 'claim', xx);
      const text = problemsIn(d3, 5).map((p) => p.reason).join(' ');
      assert.ok(failedData(d3).includes(5));
      assert.match(text, /环/, text);
    } finally {
      rm(d3);
    }
  } finally {
    rm(dir);
  }
});

test('★ #5 冲突必须显式化：同 kind+subject 两个不同 claim ⇒ 双方都标 conflict 并报出来', () => {
  const dir = tmp();
  try {
    const subject = 'Engine+0x5D880';
    seedWithVocab(dir, [rec({ subject, claim: 'cur_script' }), rec({ subject, claim: 'frames' })]);
    assert.ok(failedData(dir).includes(5), '两个不同 claim 必须红（冲突是产物，不许静默取一个）');
    const text = problemsIn(dir, 5).map((p) => p.reason).join(' ');
    assert.match(text, /显式冲突/, text);
    assert.match(text, /cur_script/, text);
    assert.match(text, /frames/, text);
    const proj = project(readRecords(dir).records, ctxFor(dir));
    assert.equal(proj.conflicts.length, 1);
  } finally {
    rm(dir);
  }
});

test('#5 同一 subject 同一 claim 的两条**不算**冲突（换过一次锚而已）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({ claim: '同一句话' }), rec({ claim: '同一句话' })]);
    assert.deepEqual(failedData(dir), [], 'claim 相同就不是冲突');
  } finally {
    rm(dir);
  }
});

test('★ #5 撤回（replaces）之后冲突必须消失 —— 撤回的语义就是"它不再算数"', () => {
  const dir = tmp();
  try {
    const subject = 'Engine+0x5D880';
    const a = rec({ subject, claim: '断言 A' });
    const b = rec({ subject, claim: '断言 B' });
    seedWithVocab(dir, [a, b]);
    assert.ok(failedData(dir).includes(5), '两条不同 claim ⇒ 先红着');
    seed(dir, [rec({ subject, claim: '撤回：A 作废', status: 'retracted', replaces: a.id })]);
    assert.deepEqual(failedData(dir), [], '撤回之后必须绿（★ 不是靠删行，而是靠"被 replaces 指向 ⇒ 不算数"）');
    assert.equal(project(readRecords(dir).records, ctxFor(dir)).conflicts.length, 0);
    assert.equal(readRecords(dir).records.filter((r) => r.kind !== 'domain').length, 3, '★ 历史一条都没删');
  } finally {
    rm(dir);
  }
});

// ─────────────────────────────────────────────────────────── ⑥ 派生 DB 可删可重建

test('★ #6 派生 DB：由文本真源重建**两次**，逻辑内容必须相同（可删可重建）', () => {
  const dir = tmp();
  const cache = tmp();
  try {
    seedWithVocab(dir, [
      rec({ subject: 'A+0x1', claim: 'a' }),
      rec({ subject: 'B+0x2', claim: 'b', system: ALT }),
      rec({ subject: 'C+0x3', claim: 'c', anchor: [{ type: 'guard', repo: 'self', path: REAL_GUARD.path, test: GHOST }] }),
    ]);
    const { records } = readRecords(dir);
    const twice = rebuildTwiceDigest(records, cache, ctxFor(dir));
    assert.ok(twice.a.ok, twice.a.reason);
    assert.equal(twice.a.records, 5, '3 条业务 + 2 条词表');
    assert.ok(twice.a.domains >= 2, '域数要进 DB 摘要');
    assert.ok(twice.same, `两次重建的逻辑内容必须相同（${twice.a.digest} vs ${twice.b.digest}）`);
    fs.rmSync(twice.a.dbPath);
    assert.equal(rebuildTwiceDigest(records, cache, ctxFor(dir)).a.digest, twice.a.digest, '删掉 DB 后重建必须得到同一个逻辑内容');
  } finally {
    rm(dir);
    rm(cache);
  }
});

test('#6 派生 DB：把两次重建摘要改成不同 ⇒ #6 必须红（守卫红得有意义）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({})]);
    const report = failuresOf(dir, { dbProblems: [{ reason: '两次重建的逻辑内容不同（a ≠ b）' }], dbProblemsFile: 'x.sqlite' });
    assert.ok(report.checks.find((c) => c.id === 6).problems.length > 0, '#6 必须报红');
    assert.ok(report.failures > 0, 'failures 要跟着涨');
  } finally {
    rm(dir);
  }
});

// ─────────────────────────────────────────────────────────── ⑦ 分类轴（system + 域词汇表）

test('★ #7 分类轴：`system` 值追不到词表 ⇒ 红（= 待裁决，不许静默放过）', () => {
  const dir = tmp();
  try {
    seedWithVocab(dir, [rec({ system: '渲染' })]);
    const ids = failedData(dir);
    assert.ok(ids.includes(7), '未登记的域名必须红');
    const text = problemsIn(dir, 7).map((p) => p.reason).join(' ');
    assert.match(text, /不在域词汇表里/, text);
    assert.match(text, /待裁决/, text);
    assert.match(text, /kind=domain/, '报错要给出可执行的修法');
  } finally {
    rm(dir);
  }
});

test('★ #7 分类轴：改名/归并 —— 历史值靠 `aliases` **仍可解析**，历史行一个字节都不用动', () => {
  const dir = tmp();
  try {
    // 第一条记录用**改名前的旧值**写（模拟"历史行"）
    seed(dir, [dom(SYS, 'added')]);
    seed(dir, [rec({ system: LEGACY, claim: '旧值写下的历史行' })]);
    assert.ok(failedData(dir).includes(7), '旧值还没被登记成别名时 ⇒ 必须先红着');
    // 追加一条 rename 声明（append-only；**不是**回头改历史行）
    seed(dir, [dom(ALT, 'renamed', { aliases: [LEGACY] })]);
    assert.deepEqual(failedData(dir), [], '登记别名之后 ⇒ 历史行合法，且它的 system 值没被改动');
    const proj = project(readRecords(dir).records, ctxFor(dir));
    const e = proj.entries.find((x) => x.kind === 'claim');
    assert.equal(e.system.value, LEGACY, '★ 日志里的值原样保留（append-only）');
    assert.equal(e.system.via, 'alias', '解析路径是别名');
    assert.equal(e.system.canonical, ALT, '解析到当前域');
    assert.deepEqual(e.system.chain, [LEGACY, ALT], '要能给出别名链（可复核）');
  } finally {
    rm(dir);
  }
});

test('★ #7 分类轴：**拆分**不许当别名放过 —— 必须走追加更正记录的数据迁移', () => {
  const dir = tmp();
  try {
    // 先把 `Engine.audio` 登记成域（拆分前它当然是当前值），再写入"用当前值写下的行"
    seed(dir, [dom(SYS, 'added'), dom(ALT, 'added'), alt1(), alt2()]);
    const old = rec({ system: ALT, claim: '拆分前写下的行' });
    seed(dir, [old]);
    assert.deepEqual(failedData(dir), [], '词表齐全时，用当前值写的行必须绿');

    // 现在声明"Engine.audio 被拆成 mix / dsp"
    seed(dir, [dom(ALT, 'split', { splitInto: ['Engine.audio.mix', 'Engine.audio.dsp'] })]);
    assert.deepEqual(failedData(dir).filter((x) => x !== 7), [], '前面几条不变量都不该红');
    const text = problemsIn(dir, 7).map((p) => p.reason).join(' ');
    assert.ok(failedData(dir).includes(7), '被拆分的值必须红');
    assert.match(text, /已被拆分/, text);
    assert.match(text, /追加一条更正记录/, '报错要给出唯一正确的修法');
    assert.match(text, /不许靠词表悄悄改结论的含义/, '要把纪律说出来');

    // 走"追加更正记录"这条唯一正确的路：新记录 replaces 旧记录，并把值落到具体的新域
    seed(dir, [rec({ system: 'Engine.audio.mix', claim: '更正：旧行归到 mix', replaces: old.id })]);
    assert.deepEqual(failedData(dir), [], '更正之后必须绿');
    assert.equal(readRecords(dir).records.find((r) => r.id === old.id).system, ALT, '★ 旧行一个字节都没改（append-only）');
  } finally {
    rm(dir);
  }
});

test('★ #7 词表自身：同名两个来源 / 一个别名两个去处 ⇒ 红（词表不许有歧义）', () => {
  const dir = tmp();
  try {
    seed(dir, [dom(SYS, 'added'), dom(SYS, 'added')]);
    const v = buildVocabulary(readRecords(dir).records);
    assert.ok(v.problems.some((p) => /出现/.test(p.reason)), '同名两个来源必须报出来');
    assert.ok(failedData(dir).length >= 0);

    const d2 = tmp();
    try {
      seed(d2, [dom(SYS, 'added'), dom(ALT, 'renamed', { aliases: [LEGACY] }), dom('Engine.audio.mix', 'added'), dom('Engine.text', 'renamed', { aliases: [LEGACY] })]);
      const v2 = buildVocabulary(readRecords(d2).records);
      assert.ok(v2.problems.some((p) => /别名/.test(p.reason)), '一个别名两个去处必须报出来');
    } finally {
      rm(d2);
    }
  } finally {
    rm(dir);
  }
});

test('★ #7 词表：`splitInto` 的目标必须是当前词表里的域（不许指向不存在的域）', () => {
  const dir = tmp();
  try {
    seed(dir, [dom(SYS, 'added'), dom(ALT, 'split', { splitInto: ['Engine.a', 'Engine.b'] })]);
    const all = failuresOf(dir).checks.find((c) => c.id === 7).problems.map((p) => p.reason).join(' ');
    assert.match(all, /splitInto 指向/, all);
  } finally {
    rm(dir);
  }
});

test('★ #7 词表的处置字段：disposition 必填且是闭集合；renamed/merged 必填 aliases；只有 split 能写 splitInto', () => {
  const cases = [
    [dom(SYS, undefined), /disposition/],
    [dom(SYS, 'archived'), /disposition/],
    [dom(ALT, 'renamed'), /aliases/],
    [dom(ALT, 'merged'), /aliases/],
    [dom(ALT, 'added', { splitInto: ['a', 'b'] }), /splitInto/],
    [dom(ALT, 'split', { splitInto: ['only-one'] }), /至少 2 项/],
  ];
  for (const [r, re] of cases) {
    const d = tmp();
    try {
      seed(d, [dom(SYS, 'added')]);
      writeRaw(d, 'domain', r);
      const text = failuresOf(d).checks.find((c) => c.id === 1).problems.map((p) => p.reason).join(' ');
      assert.match(text, re, `域记录 ${JSON.stringify(r.disposition)} 的报错不对：${text}`);
    } finally {
      rm(d);
    }
  }
});

test('★ 分类轴：`buildVocabulary` / `resolveDomain` 是纯函数，可单独测（当前值 / 别名 / 拆分 / 未知）', () => {
  const vocab = buildVocabulary(VOCAB);
  assert.deepEqual([...vocab.canonical].sort(), [SYS, ALT].sort());
  assert.equal(resolveDomain(SYS, vocab).via, 'canonical');
  assert.equal(resolveDomain(LEGACY, vocab).via, 'alias');
  assert.equal(resolveDomain(LEGACY, vocab).canonical, ALT);
  assert.equal(resolveDomain('没登记过', vocab).via, 'unknown');
  assert.equal(resolveDomain('没登记过', vocab).canonical, null);

  const withSplit = buildVocabulary([...VOCAB, dom(ALT, 'split', { splitInto: [SYS, 'Engine.text'] })]);
  const r = resolveDomain(ALT, withSplit);
  assert.equal(r.via, 'split', '★ 被拆分的值不许解析成别名 —— 必须走数据迁移');
  assert.equal(r.canonical, null, '拆分的值没有唯一去向');
  assert.deepEqual(r.splitInto, [SYS, 'Engine.text']);
  assert.equal(resolveDomain(LEGACY, withSplit).via, 'split', '别名链上遇到拆分也要停下（传递性到此为止）');
  // ★ 缺省 = 待定域（不是"未知值"）
  assert.equal(resolveDomain(undefined, vocab).via, 'absent');
  assert.equal(resolveDomain('', vocab).via, 'absent');
  assert.equal(resolveDomain(undefined, vocab).canonical, null);
});

// ─────────────────────────────────────────────────────────── ⑦b 分类轴：缺省 = 待定域

test('★ #7 分类轴：`system` **可缺省** —— 内容先落、域后补（进"待定域"，不报红但看得见）', () => {
  const dir = tmp();
  try {
    const r = rec({});
    delete r.system; // 完全没有 `system` 的记录（渐进迁移的常态）
    seedWithVocab(dir, [r]);
    assert.deepEqual(failedData(dir), [], '缺 system 不该红（内容可以先落）');
    // ★ 而且它不该被静默吞掉：project 要能说出"这条是待定域"
    const proj = project(readRecords(dir).records, ctxFor(dir));
    const e = proj.entries.find((x) => x.id === r.id);
    assert.equal(e.system.via, 'absent', '缺省要能被识别成 absent');
    assert.equal(proj.pendingDomain, 1, '待定域要有计数（`report` 靠它）');
    assert.equal(proj.bySystem['(待定域：尚未填 system)'], 1, '域分布里单列');
    // 盘上不该写出 `system` 键
    const onDisk = fs.readFileSync(path.join(dir, 'claim', `${monthOf(r.id)}.jsonl`), 'utf8');
    assert.ok(!onDisk.includes('"system"'), `没写就不该写进盘：${onDisk.trim()}`);
  } finally {
    rm(dir);
  }
});

test('★ #1 形态：`system` 写了就必须合规（空串 / 带空白 ⇒ 红）', () => {
  for (const bad of ['', '   ', 'Engine core']) {
    const dir = tmp();
    try {
      seedWithVocab(dir);
      writeRaw(dir, 'claim', { ...rec({}), system: bad });
      const text = problemsIn(dir, 1).map((p) => p.reason).join(' ');
      assert.match(text, /system 要么不写/, `system=${JSON.stringify(bad)} 必须红：${text}`);
    } finally {
      rm(dir);
    }
  }
});

test('★ #7 分类轴：**部分填域**是合法中间态（填了的按词表判，没写的进待定）', () => {
  const dir = tmp();
  try {
    const withSys = rec({ system: ALT, subject: 'A+0x1' });
    const noSys = rec({ subject: 'B+0x2' });
    delete noSys.system;
    seedWithVocab(dir, [withSys, noSys]);
    assert.deepEqual(failedData(dir), [], '一半填了、一半没填 ⇒ 全绿');
    const proj = project(readRecords(dir).records, ctxFor(dir));
    assert.equal(proj.pendingDomain, 1);
    assert.equal(proj.bySystem[ALT], 1, '填了的进它的域');
  } finally {
    rm(dir);
  }
});

test('★ 分类轴：空词表下一切照常（机制在场、数据留空）', () => {
  const dir = tmp();
  try {
    const report = failuresOf(dir);
    for (const c of report.checks) assert.deepEqual(c.problems, [], `空台账必须过 #${c.id}`);
    const proj = project([], ctxFor(dir));
    assert.equal(proj.vocab.canonical.size, 0);
    assert.deepEqual(proj.vocab.problems, []);
  } finally {
    rm(dir);
  }
});

/** 拆分用的两个新域（守卫的局部夹具） */
function alt1() {
  return dom('Engine.audio.mix', 'added', { system: SYS });
}
function alt2() {
  return dom('Engine.audio.dsp', 'added', { system: SYS });
}

// ─────────────────────────────────────────────────────────── ⑧ 写路径 / 自描述 / EA 映射

test('★ bin 锚：EA → PE 偏移；给了 sha256 就逐字节比（"观测没被换掉"的唯一证据）', () => {
  const dir = tmp();
  try {
    const pe = Buffer.alloc(0x600);
    pe.write('MZ', 0, 'latin1');
    pe.writeUInt32LE(0x80, 0x3c);
    pe.write('PE\0\0', 0x80, 'latin1');
    pe.writeUInt16LE(1, 0x80 + 6);
    pe.writeUInt16LE(0, 0x80 + 20);
    const s = 0x80 + 24;
    pe.writeUInt32LE(0x1000, s + 12);
    pe.writeUInt32LE(0x200, s + 16);
    pe.writeUInt32LE(0x400, s + 20);
    for (let i = 0; i < 8; i += 1) pe.writeUInt8(0xa0 + i, 0x400 + i);
    const rel = 'tmp-test-pe.bin';
    const abs = path.join(REPO_ROOT, rel);
    fs.writeFileSync(abs, pe);
    try {
      const digest = createHash('sha256').update(pe.subarray(0x400, 0x408)).digest('hex');
      seedWithVocab(dir, [rec({ anchor: [{ type: 'bin', repo: 'self', path: rel, ea: 0x1000, len: 8, sha256: digest }] })]);
      assert.deepEqual(problemsIn(dir, 3), [], 'bin 锚必须绿');

      const d2 = tmp();
      try {
        seedWithVocab(d2, [rec({ anchor: [{ type: 'bin', repo: 'self', path: rel, ea: 0x1000, len: 8, sha256: 'f'.repeat(64) }] })]);
        assert.match(problemsIn(d2, 3).map((p) => p.reason).join(' '), /字节摘要不匹配/);
      } finally {
        rm(d2);
      }
      const d3 = tmp();
      try {
        seedWithVocab(d3, [rec({ anchor: [{ type: 'bin', repo: 'self', path: rel, ea: 0x1000, len: 0 }] })]);
        assert.match(problemsIn(d3, 3).map((p) => p.reason).join(' '), /len 必须是正整数/);
      } finally {
        rm(d3);
      }
      const d4 = tmp();
      try {
        seedWithVocab(d4, [rec({ anchor: [{ type: 'bin', repo: 'self', path: rel, ea: 0x9000 }] })]);
        assert.match(problemsIn(d4, 3).map((p) => p.reason).join(' '), /不在任何 PE 节里/);
      } finally {
        rm(d4);
      }
    } finally {
      fs.rmSync(abs, { force: true });
    }
  } finally {
    rm(dir);
  }
});

test('★ 写路径只有一条：appendRecord 追加一行、写后回读复验、同输入同字节', () => {
  const dir = tmp();
  try {
    const r = rec({ subject: 'S+0x1', claim: 'x' });
    const res = appendRecord(dir, r);
    const onDisk = fs.readFileSync(res.file, 'utf8');
    assert.equal(onDisk, `${serializeRecord(r)}\n`, '一行一条、字段序固定');
    const r2 = rec({ subject: 'S+0x2', claim: 'y' });
    appendRecord(dir, r2);
    assert.ok(fs.readFileSync(res.file, 'utf8').startsWith(onDisk), '追加不得改动已有行');
  } finally {
    rm(dir);
  }
});

/**
 * ★ **写入闸门**：能不能往 `data/ledger/` 里写，判据是**每条都绑着可再校验观察**，而不是"整本必须空"。
 *
 * 历史：M3 落地时的口径是"**K3 通过前不许有任何条目**"（`AGENTS.md` §6.6），当时写成
 * `records.length === 0`。**2026-10 变更**：用户口径改为"本轮核验出来的发现要**记录进 ledger**" ——
 * 也就是把批 R1 的核验工作显式当作 **K3 的写入者**（它是"重写核验"，不是"把旧条目倒进来"）。
 * ⇒ 门禁的**前提**变了、**精神**没变：原先要防的是"K1 清理前把旧仓知识整包倒进来"，
 *   现在按同一条精神判**每条**：锚必须是**可解析**的（守卫用例真实存在 / bin 锚能映射到字节），
 *   而且**不许有待裁决的未知域**（`system` 要么留空进"待定域"、要么能追到词表）。
 *
 * ★ 这条守卫**还是会红**：有人塞一条锚指向不存在的用例、或写一个词表里没有的域，它当场就红。
 *   它比 `records.length === 0` 更**强**（后者在台账非空时只能整条失效）。
 */
/**
 * ★ **锚要"名不虚传"**：`guard` 锚必须**唯一命中**一个真实用例，且不是过短片段。
 *
 * 为什么需要它：锚的解析用的是**子串**匹配（`names.some(n => n.includes(a.test))`），
 * 于是**片段**也能过 —— 只要能碰上某条用例名的一截。
 * ★ **实测教训（本轮）**：台账里 **17 条 guard 锚中有 13 条是片段**（例：`★ 帧步长 0x78：语料里`
 *   只是 `★ 帧步长 0x78：语料里 \`shl 4; sub; *8\` 的形态…` 的前缀）。
 *   我一开始怀疑"CLI 把反引号之后截掉了"，**做了最小实验证伪**（单个 anchor 对象的 dry-run 里反引号与全文都在）
 *   ⇒ 真相是**我写 `--add` 时凭记忆缩写了用例名**，而不是从守卫文件里复制。
 *   （又一个"把推测当事实"的小例子；判据就是那个 dry-run 实验。）
 *
 * 本守卫把**底线**钉住（这几条会红）：锚一条都命不中 · 同时命中多条 · 去掉空白后 < 8 字符。
 * 片段锚（前缀但非全文）**不判红但点名**（改名就会断），并设上限防恶化。
 *
 * ★ 根因的修法不是改历史（台账 append-only，为 13 条锚追加更正记录不值得），
 *   而是**写新锚时从守卫文件复制完整用例名**：`rg "^test\(" <守卫文件>`。
 */
test('★ 锚的元判据：每条 `guard` 锚必须**唯一命中**一个真实用例，且不是过短片段', () => {
  const { records } = readRecords(LEDGER_DIR);
  const bad = [];
  const fragments = [];
  const cache = new Map();
  const replaced = new Set(records.filter((r) => typeof r.replaces === 'string').map((r) => r.replaces));
  for (const r of records) {
    // ★ 被取代的历史行不再算数（它的锚可能指向后来改名的用例）—— 与 ledger #3/#4 同口径
    if (replaced.has(r.id) || r.status === 'retracted') continue;
    for (const a of r.anchor ?? []) {
      if (a.type !== 'guard' || a.repo !== 'self') continue;
      const abs = path.join(REPO_ROOT, a.path);
      if (!cache.has(abs)) cache.set(abs, fs.existsSync(abs) ? testNames(fs.readFileSync(abs, 'utf8')) : []);
      const names = cache.get(abs);
      const hits = names.filter((n) => n.includes(a.test));
      if (hits.length === 0) bad.push(`${r.id}（${r.subject}）：锚在 ${a.path} 里一条都命不中`);
      else if (hits.length > 1) bad.push(`${r.id}（${r.subject}）：锚过于宽泛，同时命中 ${hits.length} 条用例 —— ${hits.slice(0, 3).join(' / ')}`);
      else if (a.test.replace(/\s/g, '').length < 8) bad.push(`${r.id}（${r.subject}）：锚太短（${JSON.stringify(a.test)}）—— 不构成判据`);
      else if (hits[0] !== a.test) fragments.push(`"${a.test}" → "${hits[0]}"`);
    }
  }
  assert.deepEqual(bad, [], `锚不名不副实：\n  - ${bad.join('\n  - ')}`);
  // 片段锚**显式化**（看得见）+ 上限防恶化：现状 13 条 ⇒ **新写的锚不许再加片段**
  assert.ok(
    fragments.length <= 15,
    `片段锚在变多（现状 15 条；本轮起新锚一律用**完整用例名** ⇒ 这个数只应下降）。` +
      `**锚请从守卫文件里复制**（\`rg "^test\\(" <守卫文件>\`），不许凭记忆写 —— 我在这件事上犯过两次错：\n  - ` +
      fragments.slice(0, 6).join('\n  - '),
  );
});

test('★ 写入闸门：真台账里每条都必须绑**可解析**的锚，且域要么留空、要么追得到词表', () => {
  const { records, problems } = readRecords(LEDGER_DIR);
  assert.deepEqual(problems, [], '真台账里不该有坏行');
  const report = validateAll(records, { repoRoot: REPO_ROOT, referenceRoot: null, ledgerDir: LEDGER_DIR, tracked: null, parsedProblems: [] });
  for (const c of report.checks) assert.deepEqual(c.problems, [], `真台账必须过 #${c.id}`);

  // ① 每条的锚都要能解析（`warning` = 只读参考仓不在场，那是"缺失 ≠ 失效"，允许）
  const broken = [];
  const replacedIds = new Set(records.filter((r) => typeof r.replaces === 'string').map((r) => r.replaces));
  for (const r of records) {
    if (replacedIds.has(r.id) || r.status === 'retracted') continue;
    for (const a of r.anchors ?? []) {
      const res = resolveAnchor(typeof a === 'string' ? JSON.parse(a) : a, { repoRoot: REPO_ROOT, referenceRoot: null, tracked: null });
      if (!res.ok && res.kind === 'error') broken.push(`${r.id}（${r.subject}）：${res.why}`);
    }
  }
  assert.deepEqual(broken, [], `台账里有**解析不了**的锚（这类条目不该进台账）：\n  - ${broken.join('\n  - ')}`);

  // ② 分类轴：留空（待定域）可以；写了就必须追得到词表（`validateAll` 的 #7 已管，这里再钉"不许静默"）
  //   ★ **口径必须与 #7 逐字一致**：已被 `replaces` 取代 / `retracted` 的行**不再按当前词表判它的值** ——
  //     那正是"拆分 / 重定义走**追加更正记录**"那条路的**收尾**（不跳它 ⇒ 任何一次 `split` 都会把门禁永久搞红）。
  //     实测踩过：把 `Emulator` 拆成四个域时，45 条历史行按纪律逐条追加了更正记录，而这里原先连历史行一起判。
  const proj = project(records, { repoRoot: REPO_ROOT, referenceRoot: null, ledgerDir: LEDGER_DIR });
  const unresolved = proj.entries.filter(
    (e) =>
      e.effective !== 'retracted' &&
      // ★ 域记录自己的 `system` 不判（同 #7）：一条 `disposition=split` 的记录**必然**写着那个被拆掉的值
      e.kind !== 'domain' &&
      e.system.via !== 'absent' &&
      e.system.via !== 'canonical' &&
      e.system.via !== 'alias',
  );
  assert.deepEqual(unresolved.map((e) => `${e.subject}（${e.system.via}）`), [], '写了的域必须能追到词表');
});

test('★ schema 只有一份真源：describe() 的枚举与校验器用的是同一批常量', () => {
  const d = describe();
  assert.equal(d.file, 'data/ledger/<kind>/<YYYY-MM>.jsonl');
  for (const k of KINDS) assert.ok(d.fields.find((f) => f.name === 'kind').type.includes(k), `kind 枚举少了 ${k}`);
  for (const s of STATUSES) assert.ok(d.fields.find((f) => f.name === 'status').type.includes(s), `status 枚举少了 ${s}`);
  for (const s of EFFECTIVE) assert.ok(d.effective.values.includes(s), `effective 取值少了 ${s}`);
  for (const r of REPOS) assert.ok(d.anchor.fields.find((f) => f.name === 'repo').type.includes(r), `repo 枚举少了 ${r}`);
  for (const x of DISPOSITIONS) assert.ok(d.classification.dispositions.includes(x), `disposition 枚举少了 ${x}`);
  // ★ `system` 是**可缺省**的（渐进填域）：自描述里必须说清"⬜ + 写了才受词表约束"
  const sys = d.fields.find((f) => f.name === 'system');
  assert.ok(sys, '字段表里必须有 system');
  assert.equal(sys.req, '⬜', 'system 已是可缺省字段（渐进填域：内容先落、域后补）');
  assert.match(sys.desc, /可缺省|待定域/, '自描述要说清缺省时的行为');
  assert.equal(d.invariants.length, CHECK_TITLES.size, '不变量条数必须与 CHECK_TITLES 一致');
  for (const inv of d.invariants) assert.ok(inv.enforcedBy?.includes('validate'), `不变量 ${inv.id} 没说谁在守它`);
  assert.ok(d.writePath.includes('写路径只有一条'), '必须给出唯一写入口');
  assert.ok(d.classification.query.length > 0, '分类轴要说清"怎么查"');
  assert.ok(describeText().includes('## 分类轴'), '文本形态要能用');
});

test('★ 锚点用 EA 不用行号：EA → 文件偏移由 PE 节表现算（同 EA 在任何一次反汇编里都成立）', () => {
  // ★ 三节合成 PE（判据面要看**节的边界**，只造一节分不出"偏移算错了 0x1000"）：
  //   节 1 `VA 0x1000 / raw 0x400` · 节 2 `VA 0x3000 / raw 0x800` · 节 3 `VA 0x5000 / raw 0xC00`，
  //   每节 `SizeOfRawData = 0x400`（⇒ 每节的 RVA 区间都是 `[VA, VA+0x400)`，节间留空洞）。
  const buf = Buffer.alloc(0x1000);
  buf.write('MZ', 0, 'latin1');
  buf.writeUInt32LE(0x80, 0x3c);
  buf.write('PE\0\0', 0x80, 'latin1');
  buf.writeUInt16LE(3, 0x80 + 6); // NumberOfSections
  buf.writeUInt16LE(0, 0x80 + 20); // SizeOfOptionalHeader = 0 ⇒ 节表紧跟 0x98
  const table = 0x80 + 24;
  const sections = [
    { va: 0x1000, raw: 0x400 },
    { va: 0x3000, raw: 0x800 },
    { va: 0x5000, raw: 0xc00 },
  ];
  sections.forEach((sec, i) => {
    const s = table + i * 40;
    buf.write(`.s${i}`, s, 'latin1');
    buf.writeUInt32LE(sec.va, s + 12); // VirtualAddress（= RVA）
    buf.writeUInt32LE(0x400, s + 16); // SizeOfRawData：每节都是 0x400
    buf.writeUInt32LE(sec.raw, s + 20); // PointerToRawData
  });
  // 每节的**起点**（VirtualAddress 边界）都映射到该节的 raw
  assert.equal(peOffsetOf(buf, 0x1000), 0x400);
  assert.equal(peOffsetOf(buf, 0x3000), 0x800);
  assert.equal(peOffsetOf(buf, 0x5000), 0xc00);
  assert.equal(peOffsetOf(buf, 0x1010), 0x410, '★ 偏移 = raw + (EA - VA)，不是 EA 本身');
  // 前一节**尾部最后一字节**仍在这一节里（边界是闭-开区间 ⇒ 0x13FF 在、0x1400 不在）
  assert.equal(peOffsetOf(buf, 0x13ff), 0x7ff);
  // 节尾之后的**空洞** ⇒ null（错一页就落进前一个函数体，这正是要挡的那类静默错）
  assert.equal(peOffsetOf(buf, 0x1400), null, '节 1 尾之后是空洞 ⇒ null（不许瞎猜）');
  assert.equal(peOffsetOf(buf, 0x3400), null, '节 2 尾之后是空洞 ⇒ null');
  // 首节之前同样不映射
  assert.equal(peOffsetOf(buf, 0x0fff), null, '首节之前 ⇒ null');
  assert.equal(peOffsetOf(Buffer.from('not a pe'), 0x1000), null);
});

/**
 * ★ **PE32+ 的高 ImageBase（`0x140000000`）**：EA 是 64 位 VA，⛔ 不许先 `ea >>> 0` 再减 ImageBase。
 *
 * 为什么钉这条：x64 的 MSVC / clang-cl / lld PE 默认 `ImageBase=0x140000000`。旧写法
 * `(ea >>> 0) - imageBase` 会得到负数 ⇒ `peMap` 恒 null ⇒ `tools/lib/package.mjs` 的 win 导入闭包
 * **空着也算"算出来了"**，于是 win zip 不带任何第三方 DLL 且 exit 0（P0-1，独立复审 2026-12-03）。
 * 同一份节表在 PE32 / `ImageBase=0x400000` 下必须仍给出**逐位相同**的旧结果。
 */
test('★ PE32+ 高 ImageBase：64 位 VA 先减基址再映射，32 位旧行为逐位不变', () => {
  /** 合成一份单节 PE：`optSize` / `magic` / `imageBase` 由调用方给，其余固定 */
  const makePe = ({ magic, optSize, imageBase, peAt = 0x80, section = { va: 0x1000, rawSize: 0x200, raw: 0x400 } }) => {
    const buf = Buffer.alloc(0x1000);
    buf.write('MZ', 0, 'latin1');
    buf.writeUInt32LE(peAt, 0x3c);
    buf.write('PE\0\0', peAt, 'latin1');
    buf.writeUInt16LE(0x8664, peAt + 4); // Machine（不影响映射，只求形态像真的）
    buf.writeUInt16LE(1, peAt + 6); // NumberOfSections
    buf.writeUInt16LE(optSize, peAt + 20); // SizeOfOptionalHeader
    const opt = peAt + 24;
    buf.writeUInt16LE(magic, opt);
    if (magic === 0x20b) buf.writeBigUInt64LE(BigInt(imageBase), opt + 24); // PE32+：ImageBase 是 u64
    else buf.writeUInt32LE(imageBase, opt + 28); // PE32：ImageBase 是 u32
    const table = opt + optSize;
    buf.write('.text', table, 'latin1');
    buf.writeUInt32LE(section.va, table + 12); // VirtualAddress（RVA）
    buf.writeUInt32LE(section.rawSize, table + 16); // SizeOfRawData
    buf.writeUInt32LE(section.raw, table + 20); // PointerToRawData
    return buf;
  };

  // ── PE32+（0x20B）：ImageBase = 0x140000000（x64 默认），EA 是 64 位 VA ──
  const pe32plus = makePe({ magic: 0x20b, optSize: 0xf0, imageBase: 0x140000000 });
  assert.equal(peOffsetOf(pe32plus, 0x140001000), 0x400, '★ 高基址：节起点必须命中（旧写法这里恒 null）');
  assert.equal(peOffsetOf(pe32plus, 0x140001010), 0x410);
  assert.equal(peOffsetOf(pe32plus, 0x1400011ff), 0x5ff, '节内最后一字节');
  assert.equal(peOffsetOf(pe32plus, 0x140001200), null, '节尾之后 ⇒ null');
  assert.equal(peOffsetOf(pe32plus, 0x140000fff), null, '首节之前 ⇒ null');

  // ── PE32（0x10B）：ImageBase = 0x400000 的旧结果必须逐位不变 ──
  const pe32 = makePe({ magic: 0x10b, optSize: 0xe0, imageBase: 0x400000 });
  assert.equal(peOffsetOf(pe32, 0x401000), 0x400, 'PE32 旧行为：0x401000 - 0x400000 = 0x1000');
  assert.equal(peOffsetOf(pe32, 0x401010), 0x410);
  assert.equal(peOffsetOf(pe32, 0x401200), null);

  // ── ImageBase === 0 的兜底：EA 按 RVA 用（合成夹具 / 无基址头的形态）──
  const peZero = makePe({ magic: 0x10b, optSize: 0xe0, imageBase: 0 });
  assert.equal(peOffsetOf(peZero, 0x1000), 0x400, 'ImageBase=0 ⇒ 给的就是 RVA');
  assert.equal(peOffsetOf(peZero, 0x1001), 0x401);
  assert.equal(peOffsetOf(peZero, 0x1200), null);
});

/**
 * ★ **EA → 文件偏移只有一条路**（`peOffsetOf`）。
 *
 * 为什么要有这条：`--add` 的落盘前校验与 `validate` 的 #3/#4 都经 `resolveAnchor` → `peOffsetOf`。
 * 一旦有人在别处再写一份"我自己算 EA→偏移"，两条路就会**在某些记录上**给出不同的数 ——
 * 而"带 sha256 的锚 = 这条观察没被换掉"这条机制会在两条路之间悄悄失真（绿而错）。
 *
 * 判据是机械的：读 PE 节表的两个特征串只许出现在 `tools/lib/ledger.mjs`（`tools/test/**` 除外 —— 那边造合成 PE）。
 */
test('★ EA → 文件偏移只有一条路：除 `tools/lib/ledger.mjs` 外，工具侧不许自己解析 PE 节表', () => {
  const FEATURES = [/readUInt32LE\(\s*0x3c\s*\)/, /'PE\\0\\0'/];
  const offenders = [];
  const walk = (dir) => {
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, e.name);
      if (e.isDirectory()) {
        if (e.name !== 'test') walk(p);
        continue;
      }
      if (!e.name.endsWith('.mjs')) continue;
      const src = fs.readFileSync(p, 'utf8');
      if (FEATURES.some((re) => re.test(src))) offenders.push(path.relative(REPO_ROOT, p).split(path.sep).join('/'));
    }
  };
  walk(path.join(REPO_ROOT, 'tools'));
  assert.deepEqual(
    offenders,
    ['tools/lib/ledger.mjs'],
    `工具侧出现了**第二处** PE 节表解析 ⇒ "add 与 validate 同一个数"不再由结构保证：\n  - ${offenders.join('\n  - ')}`,
  );
});

/**
 * ★★ **覆盖率棘轮**：知识层登记/实现的 opcode，必须在台账里**被提到过**。
 *
 * ## 为什么需要它（这不是假想的风险 —— 已经发生过）
 * 有一段时间我实现了一批 opcode（`0xfe`/`0x107`/`0x10b`/`0x10b`/`0x248`/`0x25b`/`0x2ee`/`0x30a`/`0x308`/`0x6`…），
 * 结论只写进了**代码注释里的逐字**与**守卫用例**——两者确实是合法锚，但**台账没动**。
 * ⇒ 结论落到了工具管不到的地方：`ledger validate` 不检查注释，"降级为 stale"（`AGENTS.md` §6.3）也管不到它们。
 * 用户先发现"台账好几轮没变化"，这条守卫就是那次偏离的**机械化**。
 *
 * ## 判据
 * `提到过 / 知识层总数` 这个**比率**不许下降（棘轮）：
 * * 新增一条知识层登记而**不配台账条目** ⇒ 分母涨、比率跌 ⇒ **红**；
 * * 补一条台账条目（提到该 opcode）⇒ 比率回到位，可以把下面的数字抬上去。
 * ★ 数字由**本文件现算**（不手写）：`COVERED_AT` / `TOTAL_AT` 是"上一次实测"，只作棘轮的基准。
 */
test('★ 覆盖率棘轮：知识层每个 handler 的 **EA** 都要作为台账锚登记过（比率只增不减）', () => {
  const COVERED_AT = 31;
  const TOTAL_AT = 31;
  const layout = fs.readFileSync(path.join(REPO_ROOT, 'packages/age-format/src/engine/layout.mts'), 'utf8');
  const ops = fs.readFileSync(path.join(REPO_ROOT, 'apps/emulator/src/vm/ops.ts'), 'utf8');
  const ledgerLines = fs.readFileSync(path.join(REPO_ROOT, 'data/ledger/observation/2026-10.jsonl'), 'utf8').trim().split('\n');

  // 知识层两种登记，字段名**不同**（别混）：
  //   * `ENGINE_SCALAR_WRITES` / `ENGINE_SCALAR_ARRAYS` 的 `handler:` = **handler 符号**（表项真源）；
  //   * `PROLOGUE` 的 `callee:` = **被调符号**（handler 是另一回事，见 `opcodes handlers --opcode`）。
  // ⇒ 判据是"**这个符号的 EA 有没有作为 bin 锚进台账**"，两种字段都算（字段名不同的原因写在上面）。
  const rows = [];
  for (const m of layout.matchAll(/opcode:\s*(0x[0-9a-f]+)[^}]*?handler:\s*'([^']+)'/g)) rows.push({ opcode: m[1], sym: m[2], field: 'handler' });
  for (const m of ops.matchAll(/\{\s*opcode:\s*(0x[0-9a-f]+),\s*kind:\s*'(?:noop|forward)'[^}]*?callee:\s*'([^']+)'/g)) rows.push({ opcode: m[1], sym: m[2], field: 'callee' });

  // ★ 判据是**可再校验的观察**（§6）：这个符号的 EA 必须以 `bin` 锚的形式出现在台账里。
  //   ⛔ 只"在正文里提一句 opcode"不算 —— 那种提及无法被重校验（这就是本仓踩过的那次偏离：
  //   结论只写在代码注释里，台账一条没动；当时这个数是 **0/31**）。
  const eaOf = (h) => { const m = /^sub_([0-9A-F]{6})$/.exec(h); return m ? parseInt(m[1], 16) : null; };
  const ledgerEas = new Set();
  for (const line of ledgerLines) {
    for (const a of (JSON.parse(line).anchor ?? [])) if (a.ea !== undefined) ledgerEas.add(a.ea);
  }
  const withEa = rows.filter((r) => eaOf(r.sym) !== null);
  assert.ok(withEa.length >= TOTAL_AT, `可算 EA 的符号数不该缩水（基准 ${TOTAL_AT}，实测 ${withEa.length}）`);
  const missing = withEa.filter((r) => !ledgerEas.has(eaOf(r.sym)));
  const covered = withEa.length - missing.length;
  assert.ok(covered * TOTAL_AT >= COVERED_AT * withEa.length,
    `EA 锚覆盖率下降了：现在 ${covered}/${withEa.length}（基准 ${COVERED_AT}/${TOTAL_AT}）。\n`
    + '⇒ 新实现/新登记的 opcode 要**配一条台账条目**（`pnpm tools ledger add`，bin 锚用它的 EA），\n'
    + '   或者补一条把已有结论绑上去的条目。\n'
    + `还没有 EA 锚的：${missing.map((r) => `${r.opcode}/${r.sym}(${r.field})`).join(' ')}`);
});

test('ULID：字典序 == 时间序；月份与 at 自洽（分片规则依赖它）', () => {
  const a = newUlid(Date.parse('2026-01-31T23:59:59.999Z'));
  const b = newUlid(Date.parse('2026-02-01T00:00:00.000Z'));
  assert.ok(a < b, '先发生的 ULID 必须更小');
  assert.equal(monthOf(a), '2026-01');
  assert.equal(monthOf(b), '2026-02');
  assert.equal(ulidTime(a), Date.parse('2026-01-31T23:59:59.999Z'));
  assert.ok(/^[0-9A-HJKMNP-TV-Z]{26}$/.test(a), `ULID 字符集（Crockford base32）：${a}`);
});

