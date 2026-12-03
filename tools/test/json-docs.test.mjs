/** @env pure @kind gate @suite toolchain @why 结构化数据没有说明书、或自描述失效 */
/**
 * tools/test/json-docs.test.mjs — 两条**约定**的守卫
 *
 * ① **同名说明书**（`docs/00-origin/decisions.md` §6）：`foo.json` 旁边必须有 `foo.md`，
 *    且那份 `.md` 必须提到这个 JSON、含 `## 怎么查` / `## 怎么改`、并**指向脚本的自描述**（`--describe`）。
 * ② **脚本自描述可用**：JSON 被当作**不透明数据**，schema 的真源是控制脚本 ⇒ `describe()` 必须真的给得出东西
 *    （字段表、枚举、不变量、操作）。这条把"自描述"从口号变成可检查的东西。
 *
 * 范围：只覆盖**本仓自有**的结构化文件；**生态文件**（`package.json` 等）显式排除。
 *
 * 运行：`pnpm test`
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';

import { KINDS, ROLES, STORAGES, describe as describeManifest } from '../lib/manifest.mjs';
import { REPO_ROOT } from '../lib/paths.mjs';
import { describe as describeSamples } from '../lib/samples.mjs';

/**
 * 外部工具定义的 JSON（说明书不在本仓）—— 保持这份判据短且显式。
 * `tsconfig*.json` 与 `package.json` 同类：由 TypeScript / npm 定义，不是本仓的"结构化数据"。
 */
const isEcosystem = (name) => name === 'package.json' || name === 'vcpkg.json' || name === 'CMakePresets.json' || /^tsconfig[.-].*\.json$/.test(name) || name === 'tsconfig.json';
/**
 * **本机私有配置**：`*.local.json`（`.gitignore` 命中 ⇒ 不入库）—— 它是**这台机器**的事实
 * （平台相关的绝对路径等），不是仓库的结构化数据 ⇒ 不该被要求配说明书。
 * 机制见 `pnpm tools corpus describe` 的 `roots.localOverride`（`corpus/assets.local.json`）。
 */
const isLocalPrivate = (name) => /\.local\.json$/.test(name);
/**
 * 不扫的目录：**本地派生区与工具目录**（与 `.gitignore` 同一批理由 —— 它们本来就不入库，
 * 或者里面的 JSON 由别的工具拥有，不是本仓的结构化数据）。漏一个就会像这样红得莫名其妙：
 * `.pnpm-store/v10/index/*.json` 缺同名 `.md`。
 * `.vscode` 属后者：里面的 `settings.json` 是**编辑器**的配置（本仓那份只做 `files.exclude`），
 * 与 `package.json` 同类，不该被要求配说明书。
 */
const SKIP_DIRS = new Set([
  '.git',
  'node_modules',
  '.tmp',
  '.staging',
  'files',
  '.pnpm-store',
  '.npm-cache',
  'dist',
  'tmp',
  '.cache',
  '.vscode',
  // 本机体验存档 / 运行时 AppData（用户 2026-12-03 从 `.tmp` 迁到这里，避免被错误清理）：
  // 里面的 JSON 是**这台机器**的运行期产物，不是本仓自有结构化数据 ⇒ 不要求同名说明书。
  '.appdata',
  // 第三方依赖树（vcpkg submodule）：里面的 JSON 不属于本仓自有结构化数据。
  'vcpkg',
]);

/**
 * 派生构建目录的判据：`out` / `out-<x>` / `out_<x>`。
 * ★ 判据写成**前缀**而不是字面量 `out`：`apps/emulator-lift/.gitignore` 忽略的是 `out-*`，
 *   多开一条构建线（如 `out-debt`）时，字面量会把里面 `vcpkg_installed` 下的 vcpkg JSON
 *   当成"本仓自有结构化数据"而红 —— 那和这条守卫要守的东西无关（实测：加一个 out-debt 就 20 条红）。
 */
const isDerivedBuildDir = (name) => name === 'out' || name.startsWith('out-') || name.startsWith('out_');

/** 说明书必须覆盖的三件事（正是"只讲查询不讲编辑"的反面）；最后一项是"指向脚本自描述" */
const REQUIRED = ['## 怎么查', '## 怎么改', 'describe'];

/**
 * **缓存目录**（标准 `CACHEDIR.TAG`，https://bford.info/cachedir/）：工具自己的派生缓存，
 * 由工具解释、不是本仓的结构化数据。判据不写具体工具名 —— 实测 2026-11-12：`clice`（C++ LSP）
 * 在仓根建了 `.clice/cache/v15/manifest.json` + `.clice/server.json`，它自带 `CACHEDIR.TAG`
 * 与 `.gitignore`（`*`），但 `git status` 看不见 ⇒ 被这条守卫当成本仓自有 JSON 而红。
 */
const isCacheDir = (dir) => {
  try {
    return fs.existsSync(path.join(dir, 'CACHEDIR.TAG'));
  } catch {
    return false;
  }
};

function walkJson(dir, out = []) {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    if (e.isDirectory()) {
      if (SKIP_DIRS.has(e.name) || isDerivedBuildDir(e.name) || isCacheDir(path.join(dir, e.name))) continue;
      walkJson(path.join(dir, e.name), out);
    } else if (e.isFile() && e.name.endsWith('.json')) {
      out.push(path.join(dir, e.name));
    }
  }
  return out;
}

const rel = (p) => path.relative(REPO_ROOT, p).split(path.sep).join('/');

test('每个自有 JSON 都有同名 .md，且覆盖「怎么查」「怎么改」并指向脚本自描述', () => {
  const files = walkJson(REPO_ROOT).filter((p) => !isEcosystem(path.basename(p)) && !isLocalPrivate(path.basename(p)));
  assert.ok(files.length > 0, '至少应当扫到 corpus/assets.json 与 corpus/fixtures/samples.json');

  const problems = [];
  for (const jsonPath of files) {
    const r = rel(jsonPath);
    const docPath = jsonPath.replace(/\.json$/, '.md');
    if (!fs.existsSync(docPath)) {
      problems.push(`${r} 旁边缺同名说明书 ${path.basename(docPath)}`);
      continue;
    }
    const doc = fs.readFileSync(docPath, 'utf8');
    if (!doc.includes(path.basename(jsonPath))) problems.push(`${rel(docPath)} 里没提到 ${path.basename(jsonPath)}`);
    for (const need of REQUIRED) {
      if (!doc.includes(need)) problems.push(`${rel(docPath)} 缺「${need}」`);
    }
  }
  assert.deepEqual(problems, [], `说明书约定被破坏：\n  - ${problems.join('\n  - ')}`);
});

test('★ 脚本自描述可用：assets.json 的 schema/枚举/不变量/操作都由 corpus.mjs 给出', () => {
  const d = describeManifest();
  assert.equal(d.file, 'corpus/assets.json');
  assert.ok(d.entry.fields.length >= 8, '字段表不能空');
  // 枚举必须与校验器**用的是同一批常量**（不是文档里另抄一份）
  const kinds = d.entry.fields.find((f) => f.name === 'kind');
  for (const k of KINDS) assert.ok(kinds.type.includes(k), `kind 枚举少了 ${k}`);
  const storages = d.entry.fields.find((f) => f.name === 'storage');
  for (const s of STORAGES) assert.ok(storages.type.includes(s), `storage 枚举少了 ${s}`);
  assert.ok(ROLES.length > 0 && d.entry.fields.find((f) => f.name === 'role'));
  assert.equal(d.invariants.length, 9, '9 条不变量必须都能自描述出来');
  assert.ok(d.operations.length >= 4 && d.writePath.length > 0, '必须给出"怎么查/怎么改"与唯一写入口');
});

test('★ 脚本自描述可用：samples.json 的字段/不变量（含谁在守）/操作都由 fixtures.mjs 给出', () => {
  const d = describeSamples();
  assert.equal(d.file, 'corpus/fixtures/samples.json');
  for (const need of ['slot', 'where', 'files[].mtimeMs', 'files[].tzOffsetMinutes']) {
    assert.ok(d.fields.some((f) => f.name === need), `字段表少了 ${need}`);
  }
  assert.ok(d.invariants.length >= 4, '不变量不能空');
  for (const inv of d.invariants) assert.ok(inv.enforcedBy && inv.enforcedBy.length > 0, `不变量 ${inv.id} 没说"谁在守它"`);
  assert.ok(d.operations.length >= 4 && d.writePath.includes('唯一'));
});
