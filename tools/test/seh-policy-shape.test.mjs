/** @env pure @kind gate @why 非已知路径又把同步回调 status 3 接成 take_control / SEH 派发（或字体回调 SEH 不再 shimAbort、B5b 的 status3→HANDOFF 被改成 in-place pump）—— 用户 2026-12-16 的 SEH 政策会静默失效 */
/**
 * `apps/emulator-lift/src` 的 **SEH 政策源码形态守卫**（纯文本，不构建、不跑 exe）。
 *
 * ## 用户裁决（2026-12-16，最高优先）
 *   · **已知 SEH 业务路径只有一条**：`user32_window.cpp` 的 WndProc（`GuestSyncKind::Seh`）与
 *     `kernel32_bootstrap.cpp` 的 `RaiseException` / `RtlUnwind`（直接 SEH：`take_control` +
 *     `cpu.eip = kSehDispatchEa`）。
 *   · **其余任何情况直接 abort**：`gdi32_font.cpp` 的 `EnumFontFamiliesExA` 回调 Seh 不是已知
 *     路径 ⇒ `shimAbort`（⛔ `take_control` / ⛔ `kSehDispatchEa`）。
 *   · B5b 的 `RaiseException` / `RtlUnwind` 沿用现有 D 壳 `emitProtoCallShell` 的
 *     **status3→HANDOFF**（SEH 仅退出 / 不改语义，**不做 in-place pump**）；`stop_why` 分类不变。
 *
 * ## 为什么配一条源守卫
 * 这三件事的失效都是**静默**的：新写一个回调生产者把 status 3 接回 `take_control`，或把字体回调
 * 的 Seh 改回"交给 SEH 泵"，或把 B5b 的 status3→HANDOFF 改成壳内泵 —— 现有产品用例未必经过这些
 * 分支，进程 abort 的运行期用例也不是唯一证据（且会直接杀掉测试进程）。所以钉住**源码形状**：
 * 生产点只在两个已知文件、font 的 Seh 分支是 `shimAbort`、壳仍翻 HANDOFF。
 *
 * ## 边界（诚实）
 * 只扫 `apps/emulator-lift/src`。它抓的是"把已知形状改坏"，不证明运行期 SEH 语义（那由
 * `seh` / `seh-boundary` / `sync-call` / `proto-dabi` 等具名 CTest 负责）；也不替代 C3 的
 * `shimShellMigrated` 清单删除 / 槽数守卫。
 * 生产点按**文件白名单**钉：任何文件出现 `GuestSyncKind::Seh`（不只 `case`，也包括
 * `r.kind == ...` 这类无 case 写法）都必须先更新这里的白名单 —— 新增一条 **abort-only** 的
 * 未知路径 case 也会红，这是有意的"新 SEH 路径先人工裁决"闸门，不是漏判。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const SRC = new URL('apps/emulator-lift/src/', ROOT);
const REL = 'apps/emulator-lift/src/';

/** 剥 C++ 注释、**保留字符串 / 字符字面量**（模板抄 `aot-boundary-shape` / `core-shape`）。 */
function stripComments(text) {
  const isDigit = (ch) => ch !== undefined && ch >= '0' && ch <= '9';
  let out = '';
  let i = 0;
  while (i < text.length) {
    const c = text[i];
    if (c === "'" && isDigit(text[i - 1]) && isDigit(text[i + 1])) {
      out += c;
      i += 1;
      continue;
    }
    if (c === '"' || c === "'") {
      const quote = c;
      out += c;
      i += 1;
      while (i < text.length) {
        const d = text[i];
        out += d;
        i += 1;
        if (d === '\\') {
          if (i < text.length) {
            out += text[i];
            i += 1;
          }
          continue;
        }
        if (d === quote) break;
      }
      continue;
    }
    if (c === '/' && text[i + 1] === '/') {
      while (i < text.length && text[i] !== '\n') i += 1;
      continue;
    }
    if (c === '/' && text[i + 1] === '*') {
      i += 2;
      while (i < text.length && !(text[i] === '*' && text[i + 1] === '/')) {
        if (text[i] === '\n') out += '\n';
        i += 1;
      }
      i += 2;
      continue;
    }
    out += c;
    i += 1;
  }
  return out;
}

function readCode(rel) {
  return stripComments(fs.readFileSync(new URL(rel, ROOT), 'utf8'));
}

function walk(dir) {
  const out = [];
  for (const e of fs.readdirSync(dir, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))) {
    if (e.isDirectory()) out.push(...walk(new URL(`${e.name}/`, dir)));
    else if (e.isFile() && /\.(cpp|h)$/.test(e.name)) out.push(new URL(e.name, dir));
  }
  return out;
}

function relOf(url) {
  return decodeURIComponent(url.href).replace(/^file:\/\/.*?\/apps\/emulator-lift\/src\//, REL);
}

/** 取函数体（从签名后的第一个 `{` 做花括号配对；跳过字符串 / 字符字面量里的括号与数字分隔符）。 */
function bodyOf(code, signature) {
  const start = code.indexOf(signature);
  if (start === -1) return null;
  const open = code.indexOf('{', start);
  if (open === -1) return null;
  const isDigit = (ch) => ch !== undefined && ch >= '0' && ch <= '9';
  let depth = 0;
  for (let i = open; i < code.length; i += 1) {
    const c = code[i];
    if (c === "'" && isDigit(code[i - 1]) && isDigit(code[i + 1])) continue;
    if (c === '"' || c === "'") {
      const quote = c;
      i += 1;
      while (i < code.length) {
        if (code[i] === '\\') {
          i += 1;
          if (i < code.length) i += 1;
          continue;
        }
        if (code[i] === quote) break;
        i += 1;
      }
      continue;
    }
    if (c === '{') depth += 1;
    else if (c === '}') {
      depth -= 1;
      if (depth === 0) return code.slice(open, i + 1);
    }
  }
  return null;
}

/** 从 `case proto::GuestSyncKind::Seh:` 切到下一个 switch case（只用于 font / user32 的 sync 分支）。 */
function sehCaseSegment(body) {
  const start = body.indexOf('case proto::GuestSyncKind::Seh:');
  if (start === -1) return null;
  const rest = body.slice(start);
  const next = rest.slice(1).search(/\n\s*case\s+proto::GuestSyncKind::/);
  if (next === -1) return rest;
  return rest.slice(0, next + 1);
}

const FONT = `${REL}win32-shim/gdi32_font.cpp`;
const WND = `${REL}win32-shim/user32_window.cpp`;
const BOOT = `${REL}win32-shim/kernel32_bootstrap.cpp`;
const ABI = `${REL}aot/lift_abi.cpp`;
const EMIT = `${REL}gen/lift_gen_emit.cpp`;
const SHIMS = `${REL}core/shims.cpp`;

test('seh-policy-shape/producers-only-known-paths：SEH 派发只从 WndProc 与 RaiseException/RtlUnwind 产生', () => {
  const files = walk(SRC);
  assert.ok(files.length > 100, `扫到的 src 文件只有 ${files.length} 个（路径搬走会扫空集合而恒绿）`);

  const eipAssignments = [];
  const sehCases = [];
  const sehKindAssignments = [];
  const sehRefs = [];
  for (const url of files) {
    const rel = relOf(url);
    const code = stripComments(fs.readFileSync(url, 'utf8'));
    const eip = code.match(/cpu\.eip\s*=\s*kSehDispatchEa\s*;/g) ?? [];
    if (eip.length) eipAssignments.push([rel, eip.length]);
    const cases = code.match(/case\s+proto::GuestSyncKind::Seh\s*:/g) ?? [];
    if (cases.length) sehCases.push([rel, cases.length]);
    const kind = code.match(/=\s*GuestSyncKind::Seh\s*;/g) ?? [];
    if (kind.length) sehKindAssignments.push([rel, kind.length]);
    // `take_control`-only 的新生产者（`if (r.kind == GuestSyncKind::Seh)`、不写
    // `kSehDispatchEa`）不会被上面的形状扫到 ⇒ 这里连"谁提到过这个枚举值"也按文件白名单钉。
    const refs = code.match(/GuestSyncKind::Seh/g) ?? [];
    if (refs.length) sehRefs.push([rel, refs.length]);
  }

  assert.deepEqual(
    eipAssignments.sort((a, b) => a[0].localeCompare(b[0])),
    [
      [BOOT, 2],
      [WND, 1],
    ],
    '`cpu.eip = kSehDispatchEa` 的生产点只许在 user32_window.cpp（WndProc 1 处）与 kernel32_bootstrap.cpp（RaiseException/RtlUnwind 各 1 处）',
  );
  assert.deepEqual(
    sehCases.sort((a, b) => a[0].localeCompare(b[0])),
    [
      [FONT, 1],
      [WND, 1],
    ],
    '`case proto::GuestSyncKind::Seh` 只许在 user32_window.cpp（已知 WndProc）与 gdi32_font.cpp（必须 shimAbort）；其它 shim 出现 Seh 分支就是新的未裁决 SEH 路径',
  );
  assert.deepEqual(
    sehRefs.sort((a, b) => a[0].localeCompare(b[0])),
    [
      [ABI, 1],
      [FONT, 1],
      [WND, 1],
    ],
    '`GuestSyncKind::Seh` 的任何引用只许在已知白名单（WndProc / font abort / lift_abi 分类）；新的 Seh 生产者一律先人工裁决（文件白名单有意从严）',
  );
  // `GuestSyncKind::Seh` 的**分类**点（status 3 逃出同步调用）仍只在 lift_abi.cpp，且必须保留（B5b 已知路径）。
  assert.deepEqual(
    sehKindAssignments.sort((a, b) => a[0].localeCompare(b[0])),
    [[ABI, 1]],
    '`= GuestSyncKind::Seh` 只许在 aot/lift_abi.cpp（callGuestSync 的 status 3 分类），且必须保留',
  );
});

test('seh-policy-shape/font-seh-aborts：font 回调 Seh 只 shimAbort，不 take_control / 不写 kSehDispatchEa', () => {
  const code = readCode(FONT);
  assert.equal(
    code.includes('kSehDispatchEa'),
    false,
    'gdi32_font.cpp 不得再引用 kSehDispatchEa（font 回调 SEH 不是已知业务路径：按 2026-12-16 用户裁决直接 shimAbort）',
  );
  assert.equal(
    code.includes('core/seh.h'),
    false,
    'gdi32_font.cpp 已不再使用 kSehDispatchEa ⇒ 不应再 include core/seh.h',
  );
  const body = bodyOf(code, 'void shimEnumFontFamiliesExA(');
  assert.notEqual(body, null, '找不到 shimEnumFontFamiliesExA 的函数体');
  const segment = sehCaseSegment(body);
  assert.notEqual(segment, null, 'shimEnumFontFamiliesExA 里没有 case proto::GuestSyncKind::Seh（政策分支被删了？）');
  assert.match(
    segment,
    /shimAbort\(\s*"gdi32"\s*,\s*"EnumFontFamiliesExA"/,
    'font Seh 分支必须调用 shimAbort("gdi32", "EnumFontFamiliesExA", ...)（用户 2026-12-16 裁决）',
  );
  assert.equal(
    /take_control/.test(segment),
    false,
    'font Seh 分支不得设置 call.take_control（必须直接 abort，⛔ 交给 SEH 泵）',
  );
  assert.equal(
    /\.eip/.test(segment),
    false,
    'font Seh 分支不得写 cpu.eip（必须直接 abort）',
  );
  assert.ok(
    segment.includes('不是已知业务路径'),
    'font Seh 的 shimAbort 文案必须点明"不是已知业务路径"（给下一次裁决留可读的现场）',
  );
});

test('seh-policy-shape/known-seh-paths-intact：WndProc 与 RaiseException/RtlUnwind 的已知路径保留', () => {
  const wnd = readCode(WND);
  const wndBody = bodyOf(wnd, 'bool wndProcSyncCall(');
  assert.notEqual(wndBody, null, '找不到 wndProcSyncCall 的函数体');
  const wndSeg = sehCaseSegment(wndBody);
  assert.match(wndSeg, /call\.take_control\s*=\s*true\s*;/, 'WndProc 的已知 SEH 路径必须保留 take_control');
  assert.match(wndSeg, /cpu\.eip\s*=\s*kSehDispatchEa\s*;/, 'WndProc 的已知 SEH 路径必须保留显式派发哨兵');

  const boot = readCode(BOOT);
  for (const [sig, begin, label] of [
    ['void shimRaiseException(', 'beginRaise', 'RaiseException'],
    ['void shimRtlUnwind(', 'beginUnwind', 'RtlUnwind'],
  ]) {
    const body = bodyOf(boot, sig);
    assert.notEqual(body, null, `找不到 ${label} 的函数体`);
    assert.ok(body.includes(begin), `${label} 必须仍走 SEH 状态机（${begin}）`);
    assert.match(body, /call\.take_control\s*=\s*true\s*;/, `${label} 必须保留 take_control`);
    assert.match(body, /cpu\.eip\s*=\s*kSehDispatchEa\s*;/, `${label} 必须保留显式派发哨兵`);
  }
});

test('seh-policy-shape/shell-status3-handoff-kept：D 壳 status3→HANDOFF、不做 in-place pump、stop_why 不变', () => {
  const emit = readCode(EMIT);
  const shell = bodyOf(emit, 'void FnEmit::emitProtoCallShell(');
  assert.notEqual(shell, null, '找不到 emitProtoCallShell（B5b 已知 SEH 路径的 D 壳出口）');
  assert.ok(
    shell.includes('", 3"'),
    'emitProtoCallShell 必须保留 `status == 3` 判定（B5b 已知 SEH 路径）',
  );
  assert.ok(
    shell.includes('1073741824'),
    'emitProtoCallShell 必须保留 status3 → HANDOFF（0x40000000 = 1073741824）',
  );
  assert.equal(
    /seh_pump|pumpSeh|kSehDispatchEa/.test(shell),
    false,
    'D 壳不得改成 in-place pump（用户裁决：B5b 已知路径沿用 status3→HANDOFF，SEH 仅退出 / 不改语义）',
  );

  const shims = readCode(SHIMS);
  const trap = bodyOf(shims, 'void trapUnimplemented(');
  assert.notEqual(trap, null, '找不到 trapUnimplemented（stop_why 的唯一来源）');
  assert.ok(
    trap.includes('cpu.stop_why = "unimplemented import";'),
    'trapUnimplemented 的 stop_why 字面量必须保持 "unimplemented import"（既有断言依赖）',
  );
  assert.ok(
    trap.includes('cpu.stop_kind = HostStopKind::Trap;'),
    'trapUnimplemented 的 stop_kind 必须保持 Trap',
  );
});

test('seh-policy-shape/self-probe：代码里的 SEH 生产点会命中、注释里的不命中', () => {
  const codeProbe = 'void probe() { call.take_control = true; cpu.eip = kSehDispatchEa; }\n';
  assert.ok(
    /cpu\.eip\s*=\s*kSehDispatchEa\s*;/.test(stripComments(codeProbe)),
    '自探针失败：代码里的 `cpu.eip = kSehDispatchEa;` 没有被检测到',
  );
  const commentProbe =
    '// cpu.eip = kSehDispatchEa;\n/* call.take_control = true; case proto::GuestSyncKind::Seh: */\nint keep = 0;\n';
  const stripped = stripComments(commentProbe);
  assert.equal(/cpu\.eip\s*=\s*kSehDispatchEa\s*;/.test(stripped), false, '自探针失败：注释里的生产点被当成代码');
  assert.equal(/take_control/.test(stripped), false, '自探针失败：块注释里的 take_control 没被剥掉');

  const seg = sehCaseSegment('case proto::GuestSyncKind::Seh:\n  shimAbort("gdi32", "EnumFontFamiliesExA");\ncase proto::GuestSyncKind::Redirect:\n  return;');
  assert.match(seg, /shimAbort\(\s*"gdi32"\s*,\s*"EnumFontFamiliesExA"/, '自探针失败：Seh 分支切片没找到 shimAbort');
  assert.equal(seg.includes('Redirect'), false, '自探针失败：Seh 分支切片越过了下一个 case');

  // 无 case 的 take_control-only producer：枚举引用扫描必须命中（注释里的不算）。
  const refProbe = 'void probe() { if (r.kind == proto::GuestSyncKind::Seh) { call.take_control = true; cpu.eip = r.next; } }\n';
  assert.ok(
    /GuestSyncKind::Seh/.test(stripComments(refProbe)),
    '自探针失败：`if (r.kind == GuestSyncKind::Seh)` 没被枚举引用扫描命中',
  );
  const refComment = '// if (r.kind == proto::GuestSyncKind::Seh) { call.take_control = true; }\n';
  assert.equal(
    /GuestSyncKind::Seh/.test(stripComments(refComment)),
    false,
    '自探针失败：注释里的 GuestSyncKind::Seh 枚举引用被当成代码',
  );
});
