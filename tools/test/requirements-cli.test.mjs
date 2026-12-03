/** @env pure @kind gate @suite toolchain @why `--list` 的筛选静默失效、或位置参数动作词（`show <id>`）静默退回 plan 时要红 */
/**
 * tools/test/requirements-cli.test.mjs —— `--list` 查询面 + 位置参数动作词的 CLI 契约
 *
 * 测三件事：
 *   ① `--live` / `--status a,b` 真的**筛掉了**不该出现的状态（与全量基线对账，不写死节点数）；
 *   ② 用错动作 / 写错状态时**响亮报错**（⛔ 不许像旧版那样"静默全量"）；
 *   ③ `show <id>` / `set <id> …` 与 `--show` / `--set` **逐字节等价**（⛔ 不许静默退回 plan）。
 *
 * 不做：spawn 子进程（受限沙箱里捕获输出会 EPERM）；直接调导出的 `main`，临时接管 stdout。
 */
import fs from 'node:fs';
import path from 'node:path';
import { test } from 'node:test';
import assert from 'node:assert/strict';

import { main } from '../requirements.mjs';
import { LIVE_STATUSES } from '../lib/requirements.mjs';
import { DEFAULT_REQUIREMENTS_DIR } from '../lib/paths.mjs';

/** 真实节点：这份测试就是为它记的缺陷单（位置参数形式静默退回 plan）。 */
const NODE = 'REQ-01M7W2WKFA21NJ0YRYRP950V5X';
const NODE_FILE = path.join(DEFAULT_REQUIREMENTS_DIR, `${NODE.slice('REQ-'.length)}.md`);

// show 的"不含进度树"断言用缺陷单 repro 里引用的那个节点：缺陷单正文自己就复述了 `进度（`
// （复现读数），拿它做全量 `!includes` 会误伤。
const SHOW_NODE = 'REQ-01M7CZQZ5RR0WV8CQE2ZEKJHHQ';
const SHOW_NODE_FILE = path.join(DEFAULT_REQUIREMENTS_DIR, `${SHOW_NODE.slice('REQ-'.length)}.md`);
const SHOW_NODE_TITLE = fs.readFileSync(SHOW_NODE_FILE, 'utf8').split('\n')[0]; // `# <标题>`

/** 跑一次 `main`，把 stdout 收成字符串。 */
function run(argv) {
  const chunks = [];
  const original = process.stdout.write;
  process.stdout.write = (chunk) => {
    chunks.push(String(chunk));
    return true;
  };
  try {
    const code = main(argv);
    return { code, text: chunks.join('') };
  } finally {
    process.stdout.write = original;
  }
}

const listJson = (argv) => JSON.parse(run([...argv, '--json']).text);

test('--list --live 只返回活节点，且真的少于全量', () => {
  const all = listJson(['--list']);
  const live = listJson(['--list', '--live']);
  const expected = all.filter((r) => LIVE_STATUSES.includes(r.status));
  assert.equal(live.length, expected.length);
  assert.ok(live.length > 0, '全库应当至少有一个活节点');
  assert.ok(live.length < all.length, '--live 必须筛掉 done / dropped，不能等于全量');
  assert.ok(live.every((r) => LIVE_STATUSES.includes(r.status)));
});

test('--list --status done 只返回 done（数量与全量里的 done 对账）', () => {
  const all = listJson(['--list']);
  const done = listJson(['--list', '--status', 'done']);
  assert.equal(done.length, all.filter((r) => r.status === 'done').length);
  assert.ok(done.every((r) => r.status === 'done'));
});

test('--list --status open,doing 按显式列表筛选', () => {
  const all = listJson(['--list']);
  const mix = listJson(['--list', '--status', 'open,doing']);
  assert.equal(mix.length, all.filter((r) => ['open', 'doing'].includes(r.status)).length);
  assert.ok(mix.every((r) => ['open', 'doing'].includes(r.status)));
});

test('文本摘要写明筛选口径与全库规模', () => {
  const { code, text } = run(['--list', '--live']);
  assert.equal(code, 0);
  assert.match(text, /筛选：--live/);
  assert.match(text, /全库 \d+/);
});

test('错误用法响亮报错（不许静默全量）', () => {
  assert.throws(() => main(['--list', '--status', 'nope']), /不认识的状态/);
  assert.throws(() => main(['--list', '--status']), /需要逗号分隔的状态/);
  assert.throws(() => main(['--list', '--live', '--status', 'open']), /只能二选一/);
  assert.throws(() => main(['--plan', '--status', 'open']), /只用于 --list/);
  assert.throws(() => main(['--plan', '--live']), /只用于 --list/);
});

test('位置参数 show <id> 等价于 --show <id>（逐字节相同，不是进度树）', () => {
  const positional = run(['show', SHOW_NODE]);
  const flagged = run(['--show', SHOW_NODE]);
  assert.equal(positional.code, 0);
  assert.equal(flagged.code, 0);
  assert.equal(positional.text, flagged.text, 'show <id> 与 --show <id> 必须逐字节相同');
  assert.ok(positional.text.includes(SHOW_NODE_TITLE), 'show <id> 必须打印该节点的标题');
  assert.ok(positional.text.includes('--- 正文 ---'), 'show <id> 必须打印节点正文');
  assert.ok(!positional.text.includes('进度（'), 'show <id> 不许静默退回 plan');
});

test('位置参数用法错误一律响亮报错（不许静默忽略）', () => {
  assert.throws(() => main(['show']), /需要 <id 或唯一前缀>/);
  assert.throws(() => main(['show', NODE, 'extra']), /只接受一个/);
  assert.throws(() => main(['shwo', 'x']), /未知动作：shwo/);
  assert.throws(() => main(['list', 'stray']), /不接受位置参数/);
  assert.throws(() => main(['plan', 'stray']), /不接受位置参数/);
  assert.throws(() => main(['set', NODE, 'extra']), /只改一个节点/);
});

test('位置参数 set <id> … 与 --set <id> … 走同一条 dry-run（不落盘）', () => {
  const before = fs.readFileSync(NODE_FILE, 'utf8');
  // 不带字段时两个入口都响亮报错（不是"什么都不做"）
  assert.throws(() => main(['set', NODE]), /没有给出任何改动/);
  assert.throws(() => main(['--set', NODE]), /没有给出任何改动/);
  // 带字段时：dry-run 计划逐字节相同，且文件内容不变
  const positional = run(['set', NODE, '--status', 'open']);
  const flagged = run(['--set', NODE, '--status', 'open']);
  assert.equal(positional.code, 0);
  assert.equal(flagged.code, 0);
  assert.equal(positional.text, flagged.text, 'set <id> … 与 --set <id> … 必须逐字节相同');
  assert.match(positional.text, /（dry-run）/);
  assert.equal(fs.readFileSync(NODE_FILE, 'utf8'), before, 'dry-run 不许落盘');
});
