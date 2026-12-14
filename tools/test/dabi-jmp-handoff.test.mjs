/** @env pure @kind gate @why D 体对间接 jmp 若退回 fail("computed jump") 或不再发动态 HANDOFF，含 jmp reg/mem/跳表的 D 根会被静默 skip（退回普通 thunk / 退化为 U 旧体），默认档没有生成物运行期断言能抓住这个形状丢失 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **D 体间接 `jmp` → 动态 HANDOFF 源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * D 体（`dabi_`）遇到非立即数目标的 `jmp`（`jmp reg` / `jmp [mem]` / 跳表）时，必须走**已有的动态
 * HANDOFF 出口**：`readValue(op)` 取运行期 target SSA → `emitProtoHandoff(target, HandoffKind::Dyn)`
 * （9 槽 + eip = target 提交 canonical，返回 `{0x40000000, target}`，本帧放弃）。
 * 以前这里是 `fail("proto-dabi v1: computed jump is out of scope")`，探针把它记成 skip，于是 74 个根
 * （含 62 个 IAT import thunk、8 个跳表、2 个 `jmp reg`、2 个 `jmp [reg+disp]`）整根退回普通 thunk。
 * 该形状的静态判据面确认：`dabiUnsupportedReason` / `protoDabiNeedsCpuReason` 都**不看** `Op::Jmp`
 * （⛔ 不要为了"放行"给它们加分支 —— 挡住 computed jump 的只是发射器这条 fail）。
 *
 * ## 改坏时为什么它会红
 * - 把分支改回 `fail(...)`（或删掉 `emitProtoHandoff(..., HandoffKind::Dyn)`、改成非动态 kind）⇒ 测试 1 红；
 * - 让 `readValue(op)` 挪到 `emitProtoHandoff` 之后（运行期 target 未定义）⇒ 测试 1 的次序断言红；
 * - 在 `dabiUnsupportedReason` / `protoDabiNeedsCpuReason` 里新增 `Op::Jmp` 判据（把根静态挡掉，
 *   探针都到不了发射器）⇒ 测试 2 红。
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期真值以 ON 全闭包 `proto-dabi: specialized/skipped` 与 skip 直方图为准（`.tmp/cjmp/report.md`）。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');

/** 只剥 `//` / 块注释（保留字符串字面量：下面的匹配要看到 IR 文本与 fail 文案）。 */
function stripComments(src) {
  let out = '';
  let i = 0;
  while (i < src.length) {
    const c = src[i];
    const d = src[i + 1];
    if (c === '"' || c === "'") {
      const quote = c;
      out += c;
      i += 1;
      while (i < src.length) {
        if (src[i] === '\\') {
          out += src.slice(i, i + 2);
          i += 2;
          continue;
        }
        out += src[i];
        if (src[i] === quote) {
          i += 1;
          break;
        }
        i += 1;
      }
      continue;
    }
    if (c === '/' && d === '/') {
      while (i < src.length && src[i] !== '\n') i += 1;
      continue;
    }
    if (c === '/' && d === '*') {
      i += 2;
      while (i < src.length && !(src[i] === '*' && src[i + 1] === '/')) i += 1;
      i += 2;
      continue;
    }
    out += c;
    i += 1;
  }
  return out;
}

/** 从 `text[at]` 起取第一对配对 `{}` 的原文（跳过字符串 / 字符字面量里的花括号）。 */
function braceAt(text, at) {
  const open = text.indexOf('{', at);
  assert.notEqual(open, -1, `索引 ${at} 之后找不到函数体/块起始`);
  let depth = 0;
  for (let i = open; i < text.length; i += 1) {
    const c = text[i];
    if (c === '"' || c === "'") {
      const quote = c;
      i += 1;
      while (i < text.length) {
        if (text[i] === '\\') {
          i += 2;
          continue;
        }
        if (text[i] === quote) break;
        i += 1;
      }
      continue;
    }
    if (c === '{') depth += 1;
    else if (c === '}') {
      depth -= 1;
      if (depth === 0) return text.slice(open, i + 1);
    }
  }
  assert.fail('花括号不平衡');
}

/** 取签名之后第一对配对 `{}` 的原文。找不到 ⇒ 断言失败。 */
function braceBody(text, signature) {
  const at = text.indexOf(signature);
  assert.notEqual(at, -1, `源文本里找不到签名：${signature}`);
  return braceAt(text, at + signature.length);
}

const code = stripComments(source);

test('D 体间接 jmp 发动态 HANDOFF（Dyn），不再 fail 为 computed jump', () => {
  const term = braceBody(code, 'FnEmit::emitTerminator(');
  const at = term.indexOf('if (dabi_ && op.kind != OpKind::Imm) {');
  assert.notEqual(at, -1, 'emitTerminator 里找不到 D 体间接 jmp 分支');
  const branch = braceAt(term, at);
  // 运行期 target 必须先读出来。
  const iRead = branch.indexOf('readValue(op)');
  assert.notEqual(iRead, -1, 'D 体间接 jmp 必须用 readValue(op) 取运行期 target');
  assert.match(branch, /const std::string target = readValue\(op\);/);
  // 必走已有的动态 HANDOFF 形状（HandoffKind::Dyn = 1）。
  const iHandoff = branch.indexOf('emitProtoHandoff(target, HandoffKind::Dyn)');
  assert.notEqual(
    iHandoff,
    -1,
    'D 体间接 jmp 必须走 emitProtoHandoff(target, HandoffKind::Dyn)（动态 HANDOFF 出口）',
  );
  assert.ok(iRead < iHandoff, 'readValue(op) 必须在 emitProtoHandoff 之前');
  // ⛔ 不许退回 computed-jump 的 fail（探针会把它记成 skip）。
  assert.doesNotMatch(branch, /fail\(/, 'D 体间接 jmp 分支不得再 fail()');
  assert.doesNotMatch(
    code,
    /computed jump is out of scope/,
    '源文本里不得再有 computed jump 的 fail 文案',
  );
});

test('静态判据面不看 Op::Jmp（挡住 computed jump 的只有发射器）', () => {
  const reason = braceBody(code, 'dabiUnsupportedReason(bool closure) const');
  assert.doesNotMatch(reason, /Op::Jmp/, 'dabiUnsupportedReason 不得加 Op::Jmp 判据');
  const needsCpu = braceBody(code, 'protoDabiNeedsCpuReason(');
  assert.doesNotMatch(needsCpu, /Op::Jmp/, 'protoDabiNeedsCpuReason 不得加 Op::Jmp 判据');
});
