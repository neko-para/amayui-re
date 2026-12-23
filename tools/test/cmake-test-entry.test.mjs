#!/usr/bin/env node
/** @env pure @kind gate @suite toolchain @why add_test 声明的 flag 在目标源文件里没有分派 ⇒ 用例静默跑默认套件、ctest 假绿 */
/**
 * tools/test/cmake-test-entry.test.mjs —— **`add_test` 的实参必须被目标认识**
 *
 * ## 要防的故障形态（本会话撞到过一次）
 * `add_test(NAME x COMMAND <bin> --mode-x)` 里的 `--mode-x` 在目标源文件里**没有 argv 分派分支**
 * ⇒ 二进制照常跑它的**默认套件**、退出码 0 ⇒ **`ctest` 绿，但那条用例什么新东西都没断言**。
 * 这是最难发现的失败模式：它比红危险，因为没有信号。
 *
 * `conformance-rejects-hollow-case` 守的是**夹具空心**（前后快照逐位相同），抓不到"flag 没被认识"；
 * 所以这里另立一条，判据落在**注册面 ↔ 源文件**上：
 *
 *   1. `add_test(NAME … COMMAND <target> <args…>)` 里每个以 `--` 开头的**字面量** flag，
 *      必须作为**字符串字面量**出现在 `<target>` 的源文件里（`$<…>` 生成器表达式与
 *      `${…}` CMake 变量跳过：它们不是 flag 字面量）。
 *   2. 没有 flag 的条目：源文件里必须有 `main(`，且**注册名与用例名对得上** ——
 *      `finish("x")` 或 `g_current_case = "x"` 的 `x` 等于 CTest 名。
 *   3. 报错点名：哪条 `add_test`、哪个 flag、在哪个源文件里找不到。
 *
 * ## 解析口径（为什么不是 `if(...)` 正则拍脑袋）
 * - 先按 CMake 语法去注释（`#` 到行尾，**引号内不算**），再按括号取整条命令；
 * - 实参按引号/空白切词；多行 `add_test`、`WORKING_DIRECTORY` 等属性行天然不在同一条命令里；
 * - `add_executable(<target> <src…>)` 建立 target → 源文件映射；一个 target 多个源文件时逐个查。
 * - **脚本型** `add_test(NAME … COMMAND ${CMAKE_COMMAND} <DEFS…> -P <脚本>)` 也认识（见下节）：
 *   判据不落在 target 源文件上，而落在**证据链**上 —— 脚本在盘上 · 把**已注册 target** 的
 *   `$<TARGET_FILE:X>` 当 `-D<名>` 传进脚本 · 脚本正文真的引用那个变量。
 *   ⛔ 不是"解析不了就跳过"：证据缺一条，两条判据照样各自红。
 *
 * ## 脚本型 add_test 为什么合法（2026-12-02 定；`lift-aot-host-depth`）
 * `tests/host_depth_check.cmake` 要断言的正是**进程级的** loud stop：越限时 `lift_tick` 直接
 *   `std::_Exit(70)`（那一刻生成代码还在跑，进程内根本来不及断言退出码 / stderr）⇒ 只能用
 *   `cmake -P` 起子进程、在**进程外**判"退出码 = 70 且 stderr 点名 depth / EA / limit"。
 *   ⇒ 这是**一种合法的 `add_test` 形状**，不是"注册方式违约"：解析器认识它，判据一点没弱 ——
 *   脚本型条目必须同时满足 ① `-P` 后的脚本路径（`${CMAKE_CURRENT_SOURCE_DIR}` 按本 CMakeLists 所在目录展开）
 *   **在盘上存在**；② 至少一个 `-D<名>=$<TARGET_FILE:<target>>`（否则守卫无法判定它断言了哪个 target）；
 *   ③ 每个 `$<TARGET_FILE:<target>>` 的 target **是已注册的 `add_executable`**；
 *   ④ `-D<名>` 的变量**在脚本正文里被引用**（传进去没人读 ⇒ 空心）。任何一条不满足 ⇒ 红。
 *   档位不在此处判：注册位置（落 `if()` 里 = `assets`）由 `tools/lib/ledger.mjs` 的 `cmakeTestTier()` 判。
 *
 * ## 今天实测（2026-11-14，`node --test` 本文件）
 * - flag 判据：90 条 `add_test` / 0 条不满足（`--assets` / `--gpu` / `--stdout-quiet` /
 *   `--no-gpu-refuses-start` / `--expect-early-stop` 都在各自源文件里有字符串字面量）。
 * - 用例名判据：5 条**显式例外**（见 `NAME_DIVERGENCES`，逐条带"证据仍在"的断言，
 *   ⛔ 不是按模式放行）：命名不一致是历史事实（`proto-dabi` 的用例名是 `M45-*` 段、
 *   `sync-call` 的用例名是 `sync-call/*`、`d3dx9/x-parse` 是 `d3dx9-x/*`、
 *   `d3dx9/mesh-hierarchy` 是 `d3dx9/mesh-hierarchy · *`、`proto-rep-lifted` 的 finish 标签
 *   是 `lift-proto-rep-lifted`）。例外表里任何一条失去证据（源文件里的用例名字面量消失）
 *   都会让本守卫变红 —— 它不会"永远绿"。
 *
 * ★ 读取集合 = 顶层 `apps/emulator-lift/CMakeLists.txt` + `tests/CMakeLists.txt`（顶层 `include()` 引入，
 *   所以 `CMAKE_CURRENT_SOURCE_DIR` 仍是 `apps/emulator-lift` ⇒ 源路径 baseDir 也用 APP_DIR）
 *   + `src/` 各级子目录的 `CMakeLists.txt`（递归）：产品 target 定义在子目录，只在顶层读会漏掉它们、
 *   让守卫静默变弱。本文件不构建、不跑二进制。
 * 运行：`pnpm verify`
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';

import { REPO_ROOT } from '../lib/paths.mjs';

const APP_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift');
const CMAKE_REL = 'apps/emulator-lift/CMakeLists.txt';
const CMAKE_ABS = path.join(REPO_ROOT, CMAKE_REL);
const TESTS_CMAKE_REL = 'apps/emulator-lift/tests/CMakeLists.txt';
const TESTS_CMAKE_ABS = path.join(REPO_ROOT, TESTS_CMAKE_REL);

/**
 * CMake 源里的注释：`#` 到行尾，但**引号里的 `#` 不是注释**。
 * 去注释是为了不把"注释里提到的旧 flag"当成注册面（那样守卫会假绿）。
 */
function stripCmakeComments(text) {
  let out = '';
  let inQuote = false;
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (c === '"') inQuote = !inQuote;
    if (!inQuote && c === '#') {
      while (i < text.length && text[i] !== '\n') i++;
      out += '\n';
      continue;
    }
    out += c;
  }
  return out;
}

/** CMake 实参切词：双引号成组、去掉引号；`${…}` / `$<…>` 原样保留（调用方再判）。 */
function tokenizeCmakeArgs(body) {
  const tokens = [];
  let cur = '';
  let inQuote = false;
  for (let i = 0; i < body.length; i++) {
    const c = body[i];
    if (c === '"') {
      inQuote = !inQuote;
      continue;
    }
    if (!inQuote && /\s/.test(c)) {
      if (cur) {
        tokens.push(cur);
        cur = '';
      }
      continue;
    }
    cur += c;
  }
  if (cur) tokens.push(cur);
  return tokens;
}

/**
 * `add_executable(<target> <src…>)` → **声明列表** `[{target, sources}]`（一条命令一条）。
 * ★ 为什么不能直接 `Map(target → sources)`：同一个 target 可以在 `if(...)` / `else()` 两个互斥分支里
 *   各声明一次（`lift-x87-diff` / `lift-ops-diff` / `lift-s7-structured` 就是这样：AOT 开时多链一个
 *   `aot_dispatch.cpp`）。Map 会按 target 去重 ⇒ 声明数少了 3 条，于是"解析器不静默漏条"的完整性
 *   断言会误报。声明列表保留每一条 ⇒ 完整性判据照旧（解析到的声明数 == 文本里的 add_executable 数）。
 */
function parseExecutableDeclarations(cmakeText, baseDir = APP_DIR) {
  const declarations = [];
  for (const m of cmakeText.matchAll(/\badd_executable\s*\(\s*([A-Za-z0-9_.-]+)\s+([^)]*)\)/g)) {
    declarations.push({
      target: m[1],
      // 源路径按**声明它的** CMakeLists 所在目录解析（产品 target 在 src/ 子目录里声明）。
      sources: tokenizeCmakeArgs(m[2])
        .filter((t) => !t.startsWith('$<') && !t.startsWith('${'))
        .map((s) =>
          path.isAbsolute(s)
            ? s
            : path.relative(APP_DIR, path.resolve(baseDir, s)).split(path.sep).join('/'),
        ),
    });
  }
  return declarations;
}

/** 声明列表 → Map(target → 源文件并集)。互斥分支的两条声明合并成并集（判 flag/用例名时是超集，不会假绿）。 */
function executableSources(declarations) {
  const executables = new Map();
  for (const { target, sources } of declarations) {
    const prev = executables.get(target) ?? [];
    executables.set(target, [...prev, ...sources.filter((s) => !prev.includes(s))]);
  }
  return executables;
}

/**
 * `COMMAND ${CMAKE_COMMAND} <DEFS…> -P <脚本>` 的**证据链**（脚本型注册，见文件头注）。
 *
 * 判据（缺一条 ⇒ 进 `problems`，两条判据各自把它当红）：
 *   ① `-P` 后的脚本路径解析得到**且在盘上存在**（`${CMAKE_CURRENT_SOURCE_DIR}` / `${CMAKE_SOURCE_DIR}`
 *      按本 CMakeLists 所在目录展开：它就是 `APP_DIR`）；
 *   ② 至少一个 `-D<名>=$<TARGET_FILE:<target>>` —— 没有它就没有"断言了哪个 target"这条链；
 *   ③ 每个 `$<TARGET_FILE:<target>>` 的 target 都是**已注册的 `add_executable`**；
 *   ④ `<名>` 在脚本正文（**去 CMake 注释**）里被引用 —— 传进去没人读 ⇒ 脚本可以是任意空壳。
 *
 * ⛔ 这里不判档位：档位 = 注册位置，归 `tools/lib/ledger.mjs` 的 `cmakeTestTier()`。
 *
 * @returns {{pathExpr:string|null, abs:string|null, defs:Array<{variable:string,target:string,registered:boolean}>, problems:string[]}}
 */
function scriptEntryEvidence(name, argv, executables) {
  const problems = [];
  const at = argv.indexOf('-P');
  if (at === -1) {
    problems.push(
      `add_test \`${name}\`：COMMAND 是 \`\${CMAKE_COMMAND}\` 但没有 \`-P <脚本>\`（解析器只认识脚本型这种形状）`,
    );
    return { pathExpr: null, abs: null, defs: [], problems };
  }
  const pathExpr = argv[at + 1] ?? '';
  let resolvedPath = pathExpr;
  for (const variable of ['${CMAKE_CURRENT_SOURCE_DIR}', '${CMAKE_SOURCE_DIR}']) {
    resolvedPath = resolvedPath.split(variable).join(APP_DIR);
  }
  if (resolvedPath.includes('${') || resolvedPath.includes('$<')) {
    problems.push(
      `add_test \`${name}\`（-P \`${pathExpr}\`）：路径含未展开的变量 / 生成器表达式 ⇒ 无法确认脚本在盘上`,
    );
    return { pathExpr, abs: null, defs: [], problems };
  }
  const abs = path.isAbsolute(resolvedPath) ? resolvedPath : path.resolve(APP_DIR, resolvedPath);
  if (!fs.existsSync(abs)) {
    problems.push(
      `add_test \`${name}\`（-P \`${pathExpr}\`）：脚本 \`${path.relative(REPO_ROOT, abs)}\` 不在盘上`,
    );
    return { pathExpr, abs, defs: [], problems };
  }
  const fixtureDef = /^-D([A-Za-z0-9_]+)=\$<TARGET_FILE:([A-Za-z0-9_.-]+)>$/;
  const defs = [];
  for (const token of argv) {
    const m = fixtureDef.exec(token);
    if (m) defs.push({ variable: m[1], target: m[2], registered: executables.has(m[2]) });
  }
  if (defs.length === 0) {
    problems.push(
      `add_test \`${name}\`（-P \`${path.relative(REPO_ROOT, abs)}\`）：没有 \`-D<名>=$<TARGET_FILE:<target>>\` ⇒ ` +
        `没把被测 target 传给脚本，守卫无法判定它断言了什么`,
    );
  }
  const body = scriptText(abs);
  for (const def of defs) {
    if (!def.registered) {
      problems.push(
        `add_test \`${name}\`：-D${def.variable}=$<TARGET_FILE:${def.target}> 的 \`${def.target}\` ` +
          `不是已注册的 add_executable target`,
      );
    }
    if (!body.includes(def.variable)) {
      problems.push(
        `add_test \`${name}\`：-D${def.variable}=… 在脚本 \`${path.relative(REPO_ROOT, abs)}\` 正文里没被引用 ` +
          `（传进去没人读 ⇒ 脚本可以是任意空壳）`,
      );
    }
  }
  return { pathExpr, abs, defs, problems };
}

const scriptCache = new Map();

/** `cmake -P` 脚本正文（**去 CMake 注释**：注释里提到变量名不算"被引用"）。 */
function scriptText(abs) {
  if (scriptCache.has(abs)) return scriptCache.get(abs);
  const text = stripCmakeComments(fs.readFileSync(abs, 'utf8'));
  scriptCache.set(abs, text);
  return text;
}

/**
 * `add_test(NAME <名字> COMMAND <target> <args…>)` → 注册条目。
 * `WORKING_DIRECTORY` / `ENVIRONMENT` 等属性在**另一条** `set_tests_properties` 里，
 * 不会混进实参；这里单独解析 ENVIRONMENT（按测试名），供"选臂靠 env"的例外核证据。
 * ★ `COMMAND ${CMAKE_COMMAND} … -P <脚本>`（脚本型）⇒ `script` 带证据链（见 `scriptEntryEvidence`）。
 */
function parseTests(cmakeText, executables) {
  const tests = [];
  for (const m of cmakeText.matchAll(/\badd_test\s*\(\s*NAME\s+([^\s)]+)\s+COMMAND\s+([^)]*)\)/g)) {
    const argv = tokenizeCmakeArgs(m[2]);
    const target = argv[0] ?? '';
    const entry = {
      name: m[1],
      target,
      args: argv.slice(1),
      sources: executables.get(target) ?? [],
      env: [],
      script: null,
    };
    if (target === '${CMAKE_COMMAND}') entry.script = scriptEntryEvidence(m[1], argv, executables);
    tests.push(entry);
  }
  for (const m of cmakeText.matchAll(/\bset_tests_properties\s*\(\s*([^\s)]+)\s+PROPERTIES\s+([^)]*)\)/g)) {
    const tokens = tokenizeCmakeArgs(m[2]);
    const envIndex = tokens.indexOf('ENVIRONMENT');
    if (envIndex === -1) continue;
    const spec = tokens[envIndex + 1] ?? '';
    const names = spec
      .split(';')
      .map((s) => s.split('=')[0])
      .filter(Boolean);
    const entry = tests.find((t) => t.name === m[1]);
    if (entry) entry.env.push(...names);
  }
  return tests;
}

/** 字面量 flag：`--` 开头，且不是生成器表达式 / CMake 变量（那些不是"字面量"）。 */
function literalFlags(args) {
  return args.filter((a) => a.startsWith('--') && !a.includes('$<') && !a.includes('${'));
}

const sourceCache = new Map();

/** 源文件去 C++ 注释（行注释 / 块注释，尊重字符/字符串字面量与转义）后的文本。 */
function cleanSource(rel) {
  if (sourceCache.has(rel)) return sourceCache.get(rel);
  const abs = path.join(APP_DIR, rel);
  const raw = fs.readFileSync(abs, 'utf8');
  let out = '';
  let i = 0;
  while (i < raw.length) {
    const c = raw[i];
    if (c === '"' || c === "'") {
      const quote = c;
      out += c;
      i++;
      while (i < raw.length) {
        const d = raw[i];
        out += d;
        i++;
        if (d === '\\') {
          if (i < raw.length) {
            out += raw[i];
            i++;
          }
          continue;
        }
        if (d === quote) break;
      }
      continue;
    }
    if (c === '/' && raw[i + 1] === '/') {
      while (i < raw.length && raw[i] !== '\n') i++;
      out += '\n';
      continue;
    }
    if (c === '/' && raw[i + 1] === '*') {
      i += 2;
      while (i < raw.length && !(raw[i] === '*' && raw[i + 1] === '/')) i++;
      i += 2;
      continue;
    }
    out += c;
    i++;
  }
  sourceCache.set(rel, out);
  return out;
}

function sourcesText(sources) {
  return sources.map(cleanSource).join('\n');
}

/**
 * 一条 `add_test` 的"被测文本"：普通条目 = target 的源文件；脚本型条目 = `-P` 脚本正文。
 * 两条判据（flag 分派 / 空心）对两种形状用**同一个**口径，只是文本来源不同。
 */
function entryText(entry) {
  if (entry.script) {
    // 脚本不在盘上 ⇒ 没有"被测文本"可查；那条证据由 `scriptEntryEvidence` 自己报（⛔ 别在这里抛 ENOENT）。
    return entry.script.abs && fs.existsSync(entry.script.abs) ? scriptText(entry.script.abs) : '';
  }
  return sourcesText(entry.sources);
}

/** 报错文案里的"在哪里找"：普通条目列源文件，脚本型列脚本路径。 */
function entryWhere(entry) {
  if (entry.script) return entry.script.abs ? path.relative(REPO_ROOT, entry.script.abs) : '(脚本路径解析不了)';
  return entry.sources.join(' / ');
}

/** 源文件里注册过的用例名（`finish("x")` 与 `g_current_case = "x"` 两种写法）。 */
function registeredCases(sources) {
  const text = sourcesText(sources);
  const names = new Set();
  for (const m of text.matchAll(/\bfinish\s*\(\s*"([^"]*)"\s*\)/g)) names.add(m[1]);
  for (const m of text.matchAll(/\bg_current_case\s*=\s*"([^"]*)"/g)) names.add(m[1]);
  return names;
}

function hasMain(sources) {
  return sources.some((s) => /\bmain\s*\(/.test(cleanSource(s)));
}

/** 整个 app 的源文本（target 源文件 + `src/**`）：用于"ENVIRONMENT 选臂"例外的 env 读取证据。 */
let appSourceCache;
function appSourceText() {
  if (appSourceCache !== undefined) return appSourceCache;
  const parts = [];
  const walk = (dir) => {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
      const abs = path.join(dir, ent.name);
      if (ent.isDirectory()) {
        walk(abs);
      } else if (/\.(c|cc|cpp|h|hpp)$/.test(ent.name)) {
        parts.push(cleanSource(path.relative(APP_DIR, abs).split(path.sep).join('/')));
      }
    }
  };
  walk(path.join(APP_DIR, 'src'));
  appSourceCache = parts.join('\n');
  return appSourceCache;
}

/**
 * 用例名对不上的**显式例外**（5 条，逐条带证据断言）。
 * ⛔ 这不是"按模式永远放行"：每条都必须在源文件里找到对应证据，否则本守卫红。
 * 命名不一致是历史事实（需求单的 `verify` 锚的是这些字面量，改名会断链）。
 * ★ 2026-12-14：删掉 `conformance` / `conformance-safe` / `conformance-rejects-hollow-case` 三条
 *   （CMake 里已没有这些 `add_test`；本表自己的判据"过期例外 ⇒ 红"要求删）。
 * ★ 2026-11-16 删掉 5 条（`feeder-seg-e2e` / `stress-boot` / `stress-title-steady` / `stress-adv-audio` /
 *   `stress-gpu-coverage`）：那 6 条 `LIFT_STRESS` 压力用例随解释器臂退役删除，例外表跟着过期
 *   （这张表自己的判据就是"过期例外 ⇒ 红"，见 `tools/test` 的 `usedDivergences` 检查）。
 */
const NAME_DIVERGENCES = new Map([
  [
    'proto-dabi',
    {
      expectCase: 'M45-1/setup',
      why: '用例名是表驱动的 `M45-*` 段；`tests/proto_dabi.cpp` 逐 case 设 `g_current_case`，从 M45-1/setup 起步',
    },
  ],
  [
    'sync-call',
    {
      expectCase: 'sync-call/seh-escape-keeps-boundary',
      why: '用例名是 `sync-call/<case>`（不是 CTest 名 `sync-call`）；第一个注册的是 seh-escape-keeps-boundary',
    },
  ],
  [
    'd3dx9/x-parse',
    {
      expectCase: 'd3dx9-x/bin',
      why: '用例名是 `d3dx9-x/<case>`（连字符，不是斜杠）；第一个注册的是 d3dx9-x/bin',
    },
  ],
  [
    'd3dx9/mesh-hierarchy',
    {
      expectCase: 'd3dx9/mesh-hierarchy · load-synthetic',
      why: '用例名带 ` · <case>` 后缀；第一个注册的是 d3dx9/mesh-hierarchy · load-synthetic',
    },
  ],
  [
    'proto-rep-lifted',
    {
      expectCase: 'lift-proto-rep-lifted',
      why: '`tests/proto_rep_lifted.cpp` 的 finish 标签是 lift-proto-rep-lifted（不是 CTest 名 proto-rep-lifted）',
    },
  ],
]);

/**
 * 读取集合 = 顶层 + `tests/CMakeLists.txt` + `src/` 各级子目录的 CMakeLists.txt（递归，不含 third_party）。
 * ★ `tests/CMakeLists.txt` 由顶层 `include()` 引入：`include()` 不改 `CMAKE_CURRENT_SOURCE_DIR`
 *   ⇒ 其中的 `tests/...` 相对路径仍按 `APP_DIR` 解析，baseDir 必须也是 `APP_DIR`（⛔ 不是它自己的目录）。
 */
function cmakeSources() {
  const files = [
    { abs: CMAKE_ABS, dir: APP_DIR },
    { abs: TESTS_CMAKE_ABS, dir: APP_DIR },
  ];
  const walk = (dir) => {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
      const abs = path.join(dir, ent.name);
      if (ent.isDirectory()) walk(abs);
      else if (ent.name === 'CMakeLists.txt') files.push({ abs, dir: path.dirname(abs) });
    }
  };
  walk(path.join(APP_DIR, 'src'));
  return files;
}

const cmakeFiles = cmakeSources().map(({ abs, dir }) => ({
  dir,
  text: stripCmakeComments(fs.readFileSync(abs, 'utf8')),
}));
const cmakeText = cmakeFiles.map((f) => f.text).join('\n');
const executableDeclarations = cmakeFiles.flatMap((f) =>
  parseExecutableDeclarations(f.text, f.dir),
);
const executables = executableSources(executableDeclarations);
const tests = parseTests(cmakeText, executables);

test('CMakeLists 的每条 add_test / add_executable 都被解析到（解析器不静默漏条）', () => {
  const rawAddTest = cmakeFiles.reduce(
    (n, f) => n + [...f.text.matchAll(/\badd_test\s*\(/g)].length,
    0,
  );
  const rawAddExecutable = cmakeFiles.reduce(
    (n, f) => n + [...f.text.matchAll(/\badd_executable\s*\(/g)].length,
    0,
  );
  assert.equal(tests.length, rawAddTest, `解析到 ${tests.length} 条 add_test，但文本里有 ${rawAddTest} 条`);
  assert.equal(
    executableDeclarations.length,
    rawAddExecutable,
    `解析到 ${executableDeclarations.length} 条 add_executable 声明，但文本里有 ${rawAddExecutable} 条`,
  );
  // 同一 target 在互斥分支里的重复声明是合法的；但每个声明都必须被解析出 target + 至少一个源文件。
  for (const d of executableDeclarations) {
    assert.ok(d.sources.length > 0, `add_executable \`${d.target}\` 没有解析出源文件（解析器漏了这条声明）`);
  }
  // 每个 add_test 都必须**判得了**：
  //   普通条目 ⇒ COMMAND target 有 add_executable 源文件映射；
  //   脚本型条目（`COMMAND ${CMAKE_COMMAND} … -P <脚本>`）⇒ 证据链齐全（脚本在盘上 · 被测 target 已注册 · 脚本真的读了它）。
  for (const t of tests) {
    if (t.script) {
      assert.deepEqual(t.script.problems, [], t.script.problems.join('\n'));
      continue;
    }
    assert.ok(
      t.sources.length > 0,
      `add_test \`${t.name}\` 的 COMMAND target \`${t.target}\` 没有 add_executable 源文件映射（解析不了 ⇒ 守卫无法判定）`,
    );
  }
});

test('每个字面量 --flag 都作为字符串字面量出现在目标源文件里', () => {
  const problems = [];
  for (const t of tests) {
    const text = entryText(t);
    for (const flag of literalFlags(t.args)) {
      if (!text.includes(`"${flag}"`)) {
        problems.push(
          `add_test \`${t.name}\`（target \`${t.target}\`）：flag \`${flag}\` 在 ${entryWhere(t)} 里找不到字符串字面量 ` +
            `⇒ 二进制不认识它、会跑默认套件（ctest 仍可能绿）`,
        );
      }
    }
  }
  assert.deepEqual(problems, [], problems.join('\n'));
});

test('没有 flag 的 add_test 与源文件里的用例名对得上（或落在显式例外表里且证据仍在）', () => {
  const problems = [];
  const usedDivergences = new Set();
  for (const t of tests) {
    if (t.script) {
      // 脚本型条目没有"源文件里的用例名"这个判别子（脚本由 `cmake -P` 跑，没有 `main(` / `finish(...)`）；
      // 等价的"不是空壳"证据 = 脚本型证据链（见 `scriptEntryEvidence`）。⛔ 不是"放过它"：
      // 证据缺一条，`t.script.problems` 非空 ⇒ 本条照样红。
      problems.push(...t.script.problems);
      continue;
    }
    if (literalFlags(t.args).length > 0) continue;
    if (!hasMain(t.sources)) {
      problems.push(`add_test \`${t.name}\`（target \`${t.target}\`）：源文件 ${t.sources.join(' / ')} 里没有 main(`);
      continue;
    }
    const cases = registeredCases(t.sources);
    if (cases.has(t.name)) continue;

    const divergence = NAME_DIVERGENCES.get(t.name);
    if (!divergence) {
      problems.push(
        `add_test \`${t.name}\`（target \`${t.target}\`）：没有 flag，但源文件 ${t.sources.join(' / ')} 里既没有 ` +
          `finish("${t.name}") 也没有 g_current_case = "${t.name}"（注册名与用例名对不上 ⇒ 这条用例可能什么都不验）`,
      );
      continue;
    }
    usedDivergences.add(t.name);
    if (divergence.expectCase) {
      if (!cases.has(divergence.expectCase)) {
        problems.push(
          `add_test \`${t.name}\` 的例外证据失效：源文件里找不到用例名 \`${divergence.expectCase}\`（${divergence.why}）`,
        );
      }
    } else if (divergence.table) {
      if (!sourcesText(t.sources).includes('conformanceCases')) {
        problems.push(`add_test \`${t.name}\` 的例外证据失效：源文件里没有 conformanceCases（${divergence.why}）`);
      }
    } else if (divergence.env) {
      if (!t.env.includes(divergence.env)) {
        problems.push(
          `add_test \`${t.name}\` 的例外证据失效：CMake 的 ENVIRONMENT 里没有 ${divergence.env}（${divergence.why}）`,
        );
      } else if (
        !(sourcesText(t.sources) + '\n' + appSourceText()).includes(`getenv("${divergence.env}")`)
      ) {
        problems.push(
          `add_test \`${t.name}\` 的例外证据失效：目标源文件与 src/** 里都没有 getenv("${divergence.env}")（${divergence.why}）`,
        );
      }
    }
  }
  for (const name of NAME_DIVERGENCES.keys()) {
    if (!usedDivergences.has(name)) {
      problems.push(`例外表过期：\`${name}\` 今天已经不需要例外（或 CMake 里没有这条 add_test）⇒ 删掉它`);
    }
  }
  assert.deepEqual(problems, [], problems.join('\n'));
});
