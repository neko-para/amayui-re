#!/usr/bin/env node
/**
 * tools/requirements.mjs — **CLI**：`data/requirements/` 的查询与唯一编辑入口。
 *
 * 分层（`tools/README.md` §0）：
 *   · 模型（格式 / 不变量 / 树 / 读写 / 自描述）在 `lib/requirements.mjs`；路径在 `lib/paths.mjs`。
 *   · 本文件只做"参数 → 模型 → 输出 + 落盘计划（缺省 dry-run）"，不实现任何规则。
 *
 * 经派发器：`pnpm tools requirements <list|show|plan|validate|describe|add|set> [args…]`
 * 也可独立跑：`node tools/requirements.mjs --plan`
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

import {
  BUDGET,
  DEFAULT_REQUIREMENTS_DIR,
  DOMAIN,
  LIVE_STATUSES,
  OPERATIONS,
  STATUSES,
  STATUS_MARK,
  buildTree,
  budgeted,
  describe,
  describeText,
  flatten,
  loadNodes,
  nodeId,
  planAdd,
  rollup,
  saveNode,
  validateAll,
} from './lib/requirements.mjs';
import { REPO_ROOT } from './lib/paths.mjs';

export { DEFAULT_REQUIREMENTS_DIR, DOMAIN, OPERATIONS, describe, describeText };

// 状态标记表只有一份 —— 在领域模型里（网页页面的图例也用它）。
// 不再本地重定义：两处各写一份必然漂。

// ─────────────────────────────────────────────────────────── 子命令

/** `--list` 的筛选：`--live`（= open/doing/blocked）或 `--status a,b`；缺省全量。 */
function listFilter(args) {
  const hasLive = Object.hasOwn(args.flags, 'live');
  const hasStatus = Object.hasOwn(args.flags, 'status');
  if (hasLive && hasStatus) throw new Error('--live 与 --status 只能二选一');
  if (hasLive) return { label: '--live', statuses: new Set(LIVE_STATUSES) };
  if (!hasStatus) return null;
  const raw = args.flags.status;
  if (raw === undefined) throw new Error(`--status 需要逗号分隔的状态（${STATUSES.join(' / ')}）`);
  const parts = String(raw).split(',').map((s) => s.trim()).filter(Boolean);
  if (parts.length === 0) throw new Error(`--status 需要逗号分隔的状态（${STATUSES.join(' / ')}）`);
  const bad = parts.filter((s) => !STATUSES.includes(s));
  if (bad.length > 0) throw new Error(`--status 有不认识的状态：${bad.join(', ')}（只接受 ${STATUSES.join(' / ')}）`);
  return { label: `--status ${parts.join(',')}`, statuses: new Set(parts) };
}

function cmdList(args, nodes, tree) {
  const filter = listFilter(args);
  const shown = filter === null ? nodes : nodes.filter((n) => filter.statuses.has(n.fields.status));
  const rows = shown.map((n) => {
    const r = rollup(n, tree);
    return {
      id: n.fields.id ?? n.name,
      short: n.name.slice(-8),
      type: n.fields.type ?? '?',
      status: n.fields.status ?? '?',
      severity: n.fields.severity,
      derived: r.derivedStatus,
      parent: n.fields.parent === 'null' ? '（根）' : (n.fields.parent ?? '⚠缺'),
      kids: (tree.children.get(n.name) ?? []).length,
      live: r.live,
      title: n.title,
    };
  });
  if (args.json) return [JSON.stringify(rows, null, 2)];
  const head = ['type', 'id', 'status', '严重', '父', '子', '活', '标题'];
  const cells = rows.map((r) => [
    r.type === 'bug' ? '🐞缺陷' : r.type,
    r.id,
    `${STATUS_MARK[r.status] ?? ''}${r.status}`,
    r.severity === undefined ? '—' : r.severity,
    r.parent,
    String(r.kids),
    String(r.live),
    r.title,
  ]);
  const w = head.map((h, i) => Math.max(h.length, ...cells.map((c) => c[i].length)));
  const line = (c) => c.map((x, i) => x.padEnd(w[i])).join('  ');
  const live = budgeted(nodes).length;
  const summary = filter === null
    ? `${rows.length} 个节点（活 ${live} / 预算 ${BUDGET.maxNodes}；收口的 ${rows.length - live} 个不计）`
    : `${rows.length} 个节点（筛选：${filter.label}；全库 ${nodes.length}，活 ${live} / 预算 ${BUDGET.maxNodes}）`;
  return [
    line(head),
    line(w.map((n) => '-'.repeat(n))),
    ...cells.map(line),
    '',
    summary,
  ];
}

function cmdShow(args, nodes, tree) {
  const ref = args.rest[0];
  if (!ref) throw new Error('--show 需要 <id 或唯一前缀>');
  const n = tree.resolve(ref);
  if (!n) throw new Error(`找不到节点（或前缀不唯一）：${ref}`);
  const r = rollup(n, tree);
  const kids = tree.children.get(n.name) ?? [];
  const L = [`# ${n.title}`, ''];
  for (const [k, v] of Object.entries(n.fields)) L.push(`${k}: ${Array.isArray(v) ? `[${v.join(', ')}]` : v}`);
  L.push('', `文件: ${path.relative(REPO_ROOT, n.file)}  (${n.lines} 行 / 预算 ${BUDGET.maxLinesPerNode})`);
  L.push(`派生: 子树 ${r.total} 个节点，其中未收口 ${r.live} 个${r.derivedStatus !== n.fields.status ? `（聚合状态 ${r.derivedStatus}）` : ''}`);
  if (kids.length) {
    L.push('', '子节点：');
    for (const k of kids) L.push(`  ${STATUS_MARK[k.fields.status] ?? ''} ${k.fields.id}  ${k.title}`);
  }
  L.push('', '--- 正文 ---', n.body);
  return L;
}

/** ★ 进度视图（唯一的进度真源）：按树打印 + 聚合状态 */
function cmdPlan(args, nodes, tree) {
  const L = [];
  const totals = { open: 0, doing: 0, blocked: 0, done: 0, dropped: 0, superseded: 0 };
  let bugs = 0;
  for (const n of nodes) {
    if (n.fields.status in totals) totals[n.fields.status] += 1;
    if (n.fields.type === 'bug' && LIVE_STATUSES.includes(n.fields.status)) bugs += 1;
  }
  const liveCount = budgeted(nodes).length;
  const closedCount = nodes.length - liveCount;
  L.push(
    `进度（活节点 ${liveCount} / 预算 ${BUDGET.maxNodes}` +
      (closedCount ? `　·　已收口 ${closedCount} 不计预算` : '') +
      `）　` +
      `🔜 doing ${totals.doing} · ⛔ blocked ${totals.blocked} · ⬜ open ${totals.open} · ✅ done ${totals.done} · 🚫 dropped ${totals.dropped}` +
      (bugs ? `　｜　未收口缺陷 ${bugs} 🐞` : ''),
  );
  L.push('');
  for (const { node: n, depth, rollup: r, orphan } of flatten(nodes, tree)) {
    if (n.fields.type === 'decision') continue; // 决策不属进度树
    const mark = orphan ? '❓' : STATUS_MARK[n.fields.status] ?? '?';
    const kind = n.fields.type === 'bug' ? `🐞${n.fields.severity ?? ''} ` : '';
    const prog = r.total > 0 ? `  [${r.total - r.live}/${r.total}]` : '';
    const flag = r.derivedStatus !== n.fields.status ? `  ⚠ 聚合=${r.derivedStatus}` : '';
    L.push(`${'  '.repeat(Math.max(depth, 0))}${mark} ${n.fields.id}  ${kind}${n.title}${prog}${flag}`);
  }
  const decisions = nodes.filter((n) => n.fields.type === 'decision');
  if (decisions.length) {
    L.push('', `决策（${decisions.length}，不属进度树）：`);
    for (const d of decisions) L.push(`  · ${d.fields.id}  ${d.title}${d.fields.status === 'superseded' ? '（已被取代）' : ''}`);
  }
  return L;
}

function printReport(report, { json }) {
  if (json) return [JSON.stringify(report, null, 2)];
  const L = [];
  for (const c of report.checks) {
    const tag = c.problems.length ? 'FAIL' : 'ok  ';
    L.push(`[${tag}] #${c.id} ${c.text}`);
    if (c.problems.length) for (const p of c.problems) L.push(`        · ${p}`);
  }
  L.push('', `${report.checks.length} 条不变量：${report.checks.length - report.failures} 通过 / ${report.failures} 失败`);
  return L;
}

function cmdValidate(args, nodes) {
  const report = validateAll(nodes, { repoRoot: REPO_ROOT });
  return { plan: printReport(report, args), code: report.failures > 0 ? 1 : 0 };
}

/** 把 flag 名 → 字段名的映射（`--status done`、`--tags a,b`、`--blocked-by x,y`、`--repro 路径#锚点`） */
const FIELD_FLAGS = {
  id: 'id',
  title: 'title',
  type: 'type',
  status: 'status',
  parent: 'parent',
  order: 'order',
  tags: 'tags',
  verify: 'verify',
  repro: 'repro',
  severity: 'severity',
  'done-reason': 'done_reason',
  'dropped-reason': 'dropped_reason',
  supersedes: 'supersedes',
  'blocked-by': 'blocked_by',
  body: 'body',
  body_file: 'body_file',
};

function collectFields(args) {
  const out = {};
  for (const [k, v] of Object.entries(args.flags)) {
    if (k === 'dir' || k === 'unset') continue; // 全局选项，不是节点字段
    const field = FIELD_FLAGS[k];
    if (field === undefined) throw new Error(`不认识的选项：--${k}`);
    out[field] = v;
  }
  return out;
}

function readBody(spec, fallback = null) {
  if (spec === undefined || spec === null) return fallback;
  if (spec === '-') return fs.readFileSync(0, 'utf8').replace(/\r\n/g, '\n').trim();
  const abs = path.resolve(spec);
  if (!fs.existsSync(abs)) throw new Error(`--body 指向的文件不存在：${abs}`);
  return fs.readFileSync(abs, 'utf8').replace(/\r\n/g, '\n').trim();
}

/**
 * ★ `--add` 只是**取参数的人**：建单的规则（id / parent / 缺省正文 / 写后守卫 + 回滚）全在
 * `lib/requirements.mjs` 的 `planAdd()` 里 —— 工作台的"新建需求单"调的是**同一个函数**，
 * 所以网页与 CLI 不可能建出两种形态的节点。
 */
function cmdAdd(args, nodes, tree) {
  const f = collectFields(args);
  const { body_file: bodyFile, ...rest } = f;
  const built = planAdd({ ...rest, body: readBody(bodyFile ?? f.body, undefined) }, { dir: args.dir, nodes, tree });
  return { plan: built.plan, apply: built.apply };
}

function cmdSet(args, nodes, tree) {
  const ref = args.rest[0];
  if (!ref) throw new Error('--set 需要 <id 或唯一前缀>');
  const n = tree.resolve(ref);
  if (!n) throw new Error(`找不到节点（或前缀不唯一）：${ref}`);
  if (args.rest.length > 1) throw new Error(`--set 只改一个节点，多了：${args.rest.slice(1).join(' ')}`);
  const f = collectFields(args);
  // ★ `--unset <字段>`：把字段**删掉**（"改成空值"不是同一件事 —— 空值会被守卫判非法）
  const unset = String(args.flags.unset ?? '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean)
    .map((k) => {
      const field = FIELD_FLAGS[k];
      if (field === undefined || field === 'body' || field === 'body_file' || field === 'title') {
        throw new Error(`--unset 只接受字段名（不能 unset body/title）：${k}`);
      }
      return field;
    });
  const fields = { ...n.fields };
  const plan = [];
  const next = { ...n, fields };
  let bodyTouched = false;
  for (const [k, v] of Object.entries(f)) {
    if (k === 'title') {
      plan.push(`title: ${n.title} → ${v}`);
      next.title = v;
      continue;
    }
    if (k === 'body') {
      next.body = readBody(v, next.body);
      bodyTouched = true;
      plan.push(`body: 替换（${next.body.split('\n').length} 行）`);
      continue;
    }
    if (k === 'body_file') continue;
    if (k === 'parent' && v !== 'null') {
      const p = tree.resolve(v);
      if (!p) throw new Error(`--parent 指向的节点不存在：${v}`);
      if (p.name === n.name) throw new Error('parent 不能是自己');
      if (reachable(p, n, tree)) throw new Error(`会把 ${n.name} 挂到自己的子孙下（成环）`);
      fields.parent = p.fields.id;
    } else if (k === 'parent') {
      fields.parent = 'null';
    } else if (['tags', 'blocked_by', 'supersedes'].includes(k)) {
      fields[k] = String(v).split(',').map((s) => s.trim()).filter(Boolean);
    } else if (k === 'order') {
      fields.order = String(v);
    } else {
      fields[k] = v;
    }
    plan.push(`${k}: ${JSON.stringify(n.fields[k] ?? null)} → ${JSON.stringify(fields[k])}`);
  }
  for (const k of unset) {
    if (fields[k] === undefined) {
      plan.push(`${k}: （本来就没有）`);
      continue;
    }
    plan.push(`${k}: ${JSON.stringify(fields[k])} → 删除`);
    delete fields[k];
  }
  // 收口/重开时把互相矛盾的字段清掉，免得守卫报"写了 done_reason 但 status=doing"
  if (fields.status !== undefined && fields.status !== n.fields.status) {
    if (fields.status !== 'done') delete fields.done_reason;
    if (fields.status !== 'dropped') delete fields.dropped_reason;
    if (fields.status !== 'blocked') delete fields.blocked_by;
  }
  if (!bodyTouched && plan.length === 0) throw new Error('--set 没有给出任何改动');
  return {
    plan,
    apply: () => {
      const res = saveNode(next, args.dir);
      if (!res.ok) throw new Error(res.reason);
      const report = validateAll(loadNodes(args.dir), { repoRoot: REPO_ROOT });
      if (report.failures > 0) {
        // ★ 写后守卫没过 ⇒ 把**原节点原样写回**（不是"回滚报告"了事）
        const back = saveNode(n, args.dir);
        if (!back.ok) throw new Error(`回滚失败（节点 ${n.name} 现在是脏的）：${back.reason}`);
        return { rollback: true, report, restored: nodeId(n.name) };
      }
      return { report };
    },
  };
}

/** p 是不是 n 的祖先（用来拒绝把 n 挂到自己的子孙下） */
function reachable(p, n, tree) {
  let cur = p;
  const seen = new Set();
  while (cur) {
    if (cur.name === n.name) return true;
    if (seen.has(cur.name)) return false;
    seen.add(cur.name);
    const parentRef = cur.fields.parent;
    if (parentRef === undefined || parentRef === 'null') return false;
    cur = tree.resolve(parentRef);
  }
  return false;
}

// ─────────────────────────────────────────────────────────── CLI

/**
 * ★ 位置参数动作词：`pnpm tools requirements show <id>` 与 `--show <id>` 等价。
 *
 * 文档 / 技能里一直写的是 `pnpm tools requirements show <id>`，而旧版 `parseArgs()` 把**所有**位置参数
 * 都丢进 `rest`、只认 `--show` / `--set` / `--add` ⇒ `show <id>` 静默退回 `plan`（exit 0）。
 * 这里让"实际用法"成立：第一个裸词若是动作词就设 action，其余裸词进 `rest`（`show` / `set` 的 id）。
 */
const ACTIONS = ['plan', 'list', 'show', 'validate', 'describe', 'add', 'set', 'serve'];
const ACTION_SET = new Set(ACTIONS);

function parseArgs(argv) {
  const out = { action: null, write: false, json: false, rest: [], flags: {}, dir: DEFAULT_REQUIREMENTS_DIR };
  const takesValue = new Set(['id', 'title', 'type', 'status', 'parent', 'order', 'tags', 'verify', 'repro', 'severity', 'done-reason', 'dropped-reason', 'supersedes', 'blocked-by', 'unset', 'body', 'body_file', 'dir', 'port']);
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (['--list', '--plan', '--validate', '--describe', '--serve'].includes(a)) out.action = a.slice(2);
    else if (a === '--show' || a === '--add' || a === '--set') {
      out.action = a.slice(2);
      if (a !== '--add') out.rest.push(argv[++i]);
    } else if (a === '--write') out.write = true;
    else if (a === '--json') out.json = true;
    else if (a === '--live') out.flags.live = true;
    else if (a === '--help' || a === '-h') out.action = 'help';
    else if (a.startsWith('--')) {
      const key = a.slice(2);
      if (!takesValue.has(key)) throw new Error(`不认识的选项：${a}`);
      out.flags[key] = argv[++i];
    } else if (out.action === null && ACTION_SET.has(a)) out.action = a;
    else out.rest.push(a);
  }
  if (out.flags.dir) out.dir = path.resolve(out.flags.dir);
  if (!out.action) {
    // ★ 第一次裸词不是动作词（如 `shwo <id>`）⇒ 响亮报错，⛔ 不再"静默退回 plan"
    if (out.rest.length > 0) {
      throw new Error(
        `未知动作：${out.rest[0]}（合法动作：${ACTIONS.join(' / ')}；` +
          '位置参数形式是 `show <id|前缀>` / `set <id|前缀> …` / `add …`）',
      );
    }
    out.action = 'plan';
  }
  return out;
}

/**
 * 位置参数的边界：`show` / `set` 恰好一个 id；其余动作不接受位置参数（`add` 的字段一律走 flag）。
 * ⛔ 不再静默忽略 —— 老行为"多写了位置参数也 exit 0"正是这个缺陷单要消灭的东西。
 */
function validatePositional(args) {
  const { action, rest } = args;
  if (action === 'show') {
    if (rest.length === 0) throw new Error('show（--show）需要 <id 或唯一前缀>');
    if (rest.length > 1) throw new Error(`show 只接受一个 <id 或唯一前缀>，多了：${rest.slice(1).join(' ')}`);
    return;
  }
  if (action === 'set') {
    if (rest.length === 0) throw new Error('set（--set）需要 <id 或唯一前缀>');
    if (rest.length > 1) throw new Error(`set 只改一个节点，多了：${rest.slice(1).join(' ')}`);
    return;
  }
  if (rest.length > 0) {
    throw new Error(
      `${action} 不接受位置参数：${rest.join(' ')}（位置参数只用于 \`show <id>\` / \`set <id> …\`）`,
    );
  }
}

/** `--live` / `--status` 的动作边界：别让"给 `--set` 的字段参数"在 `--list` 上静默失效。 */
function validateQueryFlags(args) {
  const hasLive = Object.hasOwn(args.flags, 'live');
  const hasStatus = Object.hasOwn(args.flags, 'status');
  if (hasLive && args.action !== 'list') throw new Error('--live 只用于 --list');
  if (hasStatus && !['list', 'add', 'set'].includes(args.action)) {
    throw new Error('--status 只用于 --list（筛选）或 --add / --set（字段）');
  }
  if (hasLive && hasStatus) throw new Error('--live 与 --status 只能二选一');
}

/**
 * ★ `--serve` 的**薄启动器**。
 *
 * 网页是**独立项目** `apps/workbench/`（服务端 `server.ts` 由 Node 直跑 + 客户端 Vue/Vite），
 * 不是 `tools/` 的一份子：`test/layering.test.mjs` 要求每个 `tools/*.mjs` 只 import `./lib/*`，
 * 所以这里**不能** import 那个项目 —— 只能 spawn 它，并把端口原样转发。
 *
 * `stdio: 'inherit'` 而不是捕获：受限沙箱里捕获子进程输出要开命名管道 ⇒ `spawn EPERM`。
 * 于是"启动时打印端口"这件事由服务自己写进这个终端，本文件不代抄一遍。
 * `server.ts` 交给 `process.execPath` 直跑（Node v24 的原生 type stripping ⇒ 服务端无构建）。
 */
function serveWeb(args) {
  const server = path.join(REPO_ROOT, 'apps', 'workbench', 'server.ts');
  if (!fs.existsSync(server)) {
    process.stderr.write(`找不到网页服务：${server}\n（apps/workbench/ 就是这个项目）\n`);
    return 2;
  }
  const argv = [server];
  const port = args.flags.port;
  if (port !== undefined) {
    if (!/^\d+$/.test(String(port))) {
      process.stderr.write(`--port 必须是端口号（0-65535），实际：${port}\n`);
      return 2;
    }
    argv.push('--port', String(port));
  }
  const child = spawn(process.execPath, argv, { stdio: 'inherit', cwd: REPO_ROOT });
  return new Promise((resolve) => {
    child.on('error', (err) => {
      process.stderr.write(`启动网页服务失败：${err.message}\n`);
      resolve(2);
    });
    child.on('exit', (code, signal) => {
      if (signal) {
        process.stderr.write(`\n网页服务被 ${signal} 结束。\n`);
        resolve(0);
        return;
      }
      resolve(code ?? 0);
    });
  });
}

const HELP = `tools/requirements.mjs — data/requirements/ 的查询与唯一编辑入口（缺省动作 plan；缺省 dry-run）

  node tools/requirements.mjs --plan                  # ★ 进度视图（唯一的进度真源）
  node tools/requirements.mjs --list [--json] [--live | --status open,doing]  # 一览（可筛选）
  node tools/requirements.mjs --show <id|前缀>         # 一个节点：字段 + 子树 + 正文
  node tools/requirements.mjs --validate [--json]     # 全部不变量（红 = 退出码 1）
  node tools/requirements.mjs --serve [--port 7788]   # 本地只读网页（需求 + AGE 脚本），项目在 apps/workbench/
  node tools/requirements.mjs --add --title <标题> [--parent <id>] [--type req] [--status open]
                                       [--order n] [--tags a,b] [--verify 路径#测试名] [--body <md 文件>] [--write]
  node tools/requirements.mjs --set <id|前缀> [--status doing] [--verify …] [--parent …] [--title …]
                                       [--tags a,b] [--unset tags,blocked_by] [--body <md 文件>] [--write]
  pnpm tools requirements describe                    # 自描述：字段 / 不变量 / 预算 / 操作

★ 位置参数形式 \`show <id|前缀>\` / \`set <id|前缀> …\` 与 \`--show\` / \`--set\` 等价（\`plan\` / \`list\` / \`validate\` / \`describe\` 不接受位置参数）。
★ 字段与不变量只有一份真源：本文件的 --describe（文档 data/requirements/README.md 只写口径与指向）。
★ --list 的筛选：--live = 活节点（${LIVE_STATUSES.join(' / ')}）；--status a,b = 任选状态（${STATUSES.join(' / ')}）。二者互斥。
★ 层次：parent 只写在子节点上；children 一律派生。预算：单节点 ≤ ${BUDGET.maxLinesPerNode} 行、**活节点** ≤ ${BUDGET.maxNodes}（收口的 done/dropped/superseded **不计**）。
`;

export function main(argv = process.argv.slice(2)) {
  const args = parseArgs(argv);
  if (args.action === 'help') {
    process.stdout.write(HELP);
    return 0;
  }
  validatePositional(args);
  if (args.action === 'describe') {
    process.stdout.write(args.json ? `${JSON.stringify(describe(), null, 2)}\n` : describeText());
    return 0;
  }
  validateQueryFlags(args);
  if (args.action === 'add' && !args.write) {
    // dry-run：也要先算一遍，才能报告"要是写会怎样"
  }

  // ★ 网页服务：这是个**长驻进程**，而且是独立项目（`apps/workbench/`）。
  //   本文件只做"薄启动器"——spawn 它、原样转发，不实现任何 HTTP / 渲染规则
  //   （否则 CLI 就要 import 模型之外的东西，`test/layering.test.mjs` 会红）。
  if (args.action === 'serve') return serveWeb(args);

  const nodes = loadNodes(args.dir);
  const tree = buildTree(nodes);

  if (args.action === 'validate') {
    const { plan, code } = cmdValidate(args, nodes);
    for (const l of plan) process.stdout.write(`${l}\n`);
    return code;
  }
  if (args.action === 'list') {
    for (const l of cmdList(args, nodes, tree)) process.stdout.write(`${l}\n`);
    return 0;
  }
  if (args.action === 'show') {
    for (const l of cmdShow(args, nodes, tree)) process.stdout.write(`${l}\n`);
    return 0;
  }
  if (args.action === 'plan') {
    for (const l of cmdPlan(args, nodes, tree)) process.stdout.write(`${l}\n`);
    return 0;
  }
  const cmds = { add: () => cmdAdd(args, nodes, tree), set: () => cmdSet(args, nodes, tree) };
  const cmd = cmds[args.action];
  if (!cmd) {
    process.stderr.write(`未知动作：${args.action}\n${HELP}`);
    return 2;
  }
  const { plan, apply } = cmd();
  if (!args.write) {
    for (const l of plan) process.stdout.write(`${l}\n`);
    process.stdout.write('\n（dry-run）加 --write 落盘。\n');
    return 0;
  }
  const res = apply();
  if (res?.rollback) {
    // ★ **被拒时 stdout 上只留一行"没有落盘"**。
    //   原来那三行计划（含 `→ …md`）是先于写盘打印的，于是"写进去又被写后守卫删掉"在终端上
    //   长得跟"成功"一模一样 —— 实测症状：打印了落点、`Test-Path` 却是 False（最坏的一种：报成功没落盘）。
    //   ⇒ 计划改成**落盘成功之后**才打印；被拒时改挂 stderr（"我到底递了什么参数"仍然看得到，只是不再与成功同流）。
    const what = res.removed ? `新节点已删除：${res.removed}` : `原文件已还原：${res.restored ?? '(未知)'}`;
    process.stdout.write(`\n⛔ 未落盘（写后守卫未过，已回滚）—— ${what}\n`);
    for (const l of plan) process.stderr.write(`被拒的计划  ${l}\n`);
    process.stderr.write(`写后守卫未过 —— 已回滚（节点文件恢复原状）：\n`);
    for (const l of printReport(res.report, {})) process.stderr.write(`${l}\n`);
    return 1;
  }
  for (const l of plan) process.stdout.write(`${l}\n`);
  process.stdout.write('\n已落盘。\n');
  for (const l of printReport(res.report, {})) process.stdout.write(`${l}\n`);
  return res.report.failures > 0 ? 1 : 0;
}

const isDirectRun = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isDirectRun) {
  // ★ `--serve` 是**长驻**的：它返回 Promise（等子进程退出）。同步 `process.exitCode = main()` 会把
  //   一个 Promise 赋给 exitCode ⇒ `ERR_INVALID_ARG_TYPE`（起得来服务、但终端上多一条莫名其妙的错）。
  Promise.resolve()
    .then(() => main())
    .then((code) => {
      process.exitCode = code ?? 0;
    })
    .catch((err) => {
      process.stderr.write(`ERROR: ${err.message}\n`);
      process.exitCode = 2;
    });
}
