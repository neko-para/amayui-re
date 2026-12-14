/** @env pure @kind gate @why 纯指针判空分支回到 lift_abi（`_Exit(4)` / `kLiftHalt` + 消息）、或 `assert` 前置条件被删 —— 生产装配恒非空 ⇒ 任何运行期用例都看不见，只有源码形态抓得住 */
/**
 * `apps/emulator-lift/src/aot/lift_abi.cpp` 的**源码形态**守卫（纯文本，不构建、不跑 exe）。
 *
 * 背景：`REQ-01M8P4WMQ19KF308X3044M6VET`（设计 `.tmp/lift-abi-cleanup/design.md`）把
 * `cpu_ptr` / `st` / `cpu.mem` / `cpu.shims` / `liftDynLookup` 的**纯指针判空**从诊断层
 * （整块 `fprintf` + `_Exit(4)`，或置停 + `kLiftHalt`）改成**前置条件 + `assert`**
 * （契约写在 `lift_abi.h` 文件头）。语义检查（`def == nullptr` / idx 越界 / 槽值 / `regv` /
 * `fn == nullptr` / `clock == nullptr` / 别名 / `take_control` / `kLiftHalt` 停机出口）**一条不动**。
 *
 * ## 为什么需要它
 * 生产装配恒非空（`aot_host.cpp:81-85` 的 `cpu_.mem` / `cpu_.shims`、`aot_run.cpp:268` 的
 * `liftDynLookup`）⇒ 把 `if (!cpu) return;` / `cpu.mem == nullptr ⇒ kLiftHalt` **加回去**时，
 * 任何运行期用例都不会红（那条分支永远不执行），只是热路径上白长一条分支 —— **完全静默**。
 * ⇒ 判据只能是源码形态：null 分支的两种落点计数 / 位置、null 片段 0 处、14 个入口有 `assert`。
 *
 * ## 它守不了什么（诚实边界）
 * ① 不判 `assert` 的**实参**语义（只判“这个入口有前置条件”）；
 * ② 不判运行期（那要 Debug 构建 + 故意违约，本单明确不做；`assert` 在 RelWithDebInfo 下不启用）；
 * ③ 不把 `def == nullptr` / `fn == nullptr` / `clock == nullptr` 等**语义检查**写成本文件的断言 ——
 *    它们已由既有用例兜底（`idx-out-of-range` / `unimplemented` / `direct-slow-clock-null`），
 *    重复守卫违反 `AGENTS.md` §10 的门槛；
 * ④ 按**字面量**判：`if (cpu == 0)` / `if (!(cpu))` 这类换写法能绕过 —— 有意取舍
 *    （同 `aot-token-shape` 的边界声明）。它挡的是“原样搬回来”这一类。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const LIFT_ABI = 'apps/emulator-lift/src/aot/lift_abi.cpp';

const source = fs.readFileSync(new URL(LIFT_ABI, ROOT), 'utf8');

/** 剥掉 `//` / 块注释与字符串 / 字符字面量（⛔ 不用 `line.split('//')`：字符串里可能出现 `//`）。 */
function stripCommentsAndStrings(src) {
  let out = '';
  let i = 0;
  while (i < src.length) {
    const c = src[i];
    const d = src[i + 1];
    if (c === '/' && d === '/') {
      while (i < src.length && src[i] !== '\n') i += 1;
    } else if (c === '/' && d === '*') {
      i += 2;
      while (i < src.length && !(src[i] === '*' && src[i + 1] === '/')) i += 1;
      i += 2;
    } else if (c === '"' || c === "'") {
      const quote = c;
      i += 1;
      while (i < src.length) {
        if (src[i] === '\\') {
          i += 2;
          continue;
        }
        if (src[i] === quote) {
          i += 1;
          break;
        }
        i += 1;
      }
      out += quote === '"' ? '""' : "''";
    } else {
      out += c;
      i += 1;
    }
  }
  return out;
}

/** 取一个函数体的 `{...}`（从签名后的第一个 `{` 做花括号配对）。 */
function bodyOf(code, signature) {
  const start = code.indexOf(signature);
  assert.notEqual(start, -1, `源文本里找不到签名：${signature}`);
  const open = code.indexOf('{', start);
  assert.notEqual(open, -1, `${signature} 没有函数体`);
  let depth = 0;
  for (let i = open; i < code.length; i += 1) {
    if (code[i] === '{') depth += 1;
    else if (code[i] === '}') {
      depth -= 1;
      if (depth === 0) return code.slice(open, i + 1);
    }
  }
  assert.fail(`${signature} 的花括号不平衡`);
}

const code = stripCommentsAndStrings(source);
const compact = code.replace(/\s+/g, ' ');

test('null 路径的两种响亮停只剩 lift_stop 自己的 2 处 _Exit(4)', () => {
  // 改造前 = 13 处（每个入口一块 `fprintf` + `_Exit(4)`）；清理后只剩 `lift_stop` 的
  // `default:`（未知 kind）与 `kLiftStopAtomic` 闸放行（宿主自身 bug 的闭集合判据）。
  const total = (code.match(/std::_Exit\(4\)/g) ?? []).length;
  assert.equal(total, 2, `std::_Exit(4) 应恰好 2 处（都在 lift_stop），实际 ${total} 处`);
  const stopBody = bodyOf(code, 'void lift_stop(');
  const inStop = (stopBody.match(/std::_Exit\(4\)/g) ?? []).length;
  assert.equal(inStop, 2, `lift_stop 的 _Exit(4) 应恰好 2 处，实际 ${inStop} 处`);

  // `::kLiftHalt` 的合法出现只剩两个**生成物停机出口**（`return cpu.running ? … : ::kLiftHalt;`），
  // 不再有“诊断层置停 + kLiftHalt”的纯指针分支。
  // ★ 为什么不数 `::kLiftHalt` 的总出现次数：`protoStepOnce` 的
  //   `next != ::kLiftHalt && next != kProtoNotDispatched …` 是在**读哨兵**（比较），
  //   不是“置停 + 返回 kLiftHalt”的出口。把总数钉成 2 会把比较也算进去 ⇒ 判据形式比意图窄，
  //   还会逼人改写比较（正常语义代码被守卫逼着变形）。⇒ 判据 = **非比较**的出现次数：
  //   显式排除 `==` / `!=` 的引用，剩下的必须恰好是 2 个 `return cpu.running ? … : ::kLiftHalt;` 出口。
  //   新增一处诊断层 `return ::kLiftHalt;` 或第 3 个三元出口 ⇒ 非比较计数变 3 ⇒ 照样红。
  const haltRefs = (code.match(/::kLiftHalt/g) ?? []).length;
  const haltComparisons = (code.match(/[!=]=\s*::kLiftHalt/g) ?? []).length;
  const haltExits = haltRefs - haltComparisons;
  assert.equal(
    haltExits,
    2,
    `::kLiftHalt 作为停机出口应恰好 2 处（不计 == / != 比较），实际 ${haltExits} 处（总引用 ${haltRefs}，比较 ${haltComparisons}）`,
  );
  const exitSites = code.match(/return cpu\.running \? [^;]+: ::kLiftHalt;/g) ?? [];
  assert.equal(exitSites.length, 2, `两个 kLiftHalt 都必须是 \`running ? … : …\` 出口，实际 ${exitSites.length} 处`);
});

test('纯指针 null 分支片段 0 处（只留语义检查 / 定义 / assert 实参）', () => {
  // ★ 先删掉**真** `assert(...)` 整句（`\b` 不会命中 `static_assert`）⇒ 只剩“活代码”。
  const live = compact.replace(/\bassert\s*\([^;]*\)\s*;/g, '');
  // ★ `!cpu.shims` / `!cpu.mem` 要排除**成员调用**：`!cpu.shims->invokeById(...)` 是 S6 语义检查
  //   （桩不在注册表 / id 失效 ⇒ trapUnimplemented），不是判空 —— 设计 §6.2 明令“不误伤语义检查”。
  const fragments = [
    'cpu_ptr == nullptr',
    'cpu_ptr != nullptr',
    '!cpu_ptr',
    'cpu == nullptr',
    'cpu != nullptr',
    '!cpu)',
    'st == nullptr',
    'st != nullptr',
    '!st)',
    'cpu.mem == nullptr',
    'cpu.mem != nullptr',
    'cpu.mem ? ',
    'cpu.shims == nullptr',
    'cpu.shims != nullptr',
    'lookup == nullptr',
    'lookup != nullptr',
    'liftDynLookup == nullptr',
    'liftDynLookup != nullptr',
  ];
  for (const fragment of fragments) {
    const hits = live.split(fragment).length - 1;
    assert.equal(hits, 0, `纯指针 null 片段又长回来了：${JSON.stringify(fragment)}（${hits} 处）`);
  }
  for (const fragment of ['!cpu.mem', '!cpu.shims']) {
    const pattern = new RegExp(`${fragment.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}(?!\\s*->)`, 'g');
    const hits = (live.match(pattern) ?? []).length;
    assert.equal(hits, 0, `纯指针 null 片段又长回来了：${JSON.stringify(fragment)}（${hits} 处，已排除 -> 成员调用）`);
  }
});

test('14 个入口体各含前置条件 assert(', () => {
  // 与设计 §3.2 末尾的清单逐字对应；`lift_tick` 的 assert 是 2026-11-17 就位的参照系。
  const entries = [
    'void lift_note_write(',
    'bool lift_rep_bulk(',
    'void lift_tick(',
    'void lift_stop(',
    'void lift_x87_sem(',
    'std::uint32_t liftShimCommon(',
    'ImportGateResult importGate(',
    'std::uint32_t lift_shim_import(',
    'std::uint32_t lift_shim_reg(',
    'std::uint32_t lift_clock_ms_direct(',
    'std::uint32_t lift_peek_direct(',
    'std::uint32_t liftClockMsShimFast(',
    'std::uint32_t liftPeekShimFast(',
    'std::uint32_t lift_dyn(',
  ];
  assert.equal(entries.length, 14, '入口清单必须恰好 14 个');
  for (const signature of entries) {
    const body = bodyOf(code, signature);
    // ⛔ 用 `\bassert\(`：裸 `assert(` 会被 `static_assert(` 命中（本文件有 22 处）⇒ 假绿。
    assert.match(body, /\bassert\(/, `${signature} 的入口顶部没有前置条件 \`assert(...)\``);
  }
});
