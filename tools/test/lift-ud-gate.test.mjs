/** @env pure @kind gate @why U 分量 in-frame 的 U→D 调用退回 `@lift_cc_<D-root>`（会经 `pd_go` 进 D 体并覆盖 U caller 的 in-frame 寄存器）或单 entry D 分量没有 `@lift_old_` 体 —— 两者在 ON 全闭包里都是崩溃级回归，而夹具没有 U→D 调用点、默认档抓不住 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **U→D gate 源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * 父级裁决的不变量：**in-frame 的 U→D 调用必须执行 callee 的 U 体（`@lift_old_<root>`）；
 * 只有 trampoline 派发（派发表 root entry → `@lift_cc_<root>` 的 `pd_go`）才允许进 D 体。**
 * 今天的夹具 `tests/ir/roots_rep.txt` 两个 root 都是 D 分量、彼此没有调用（也没有 U→D
 * 调用点）⇒ 生成物形状里观察不到这条不变量。能红的检查只能是：
 * ① 发射器里的 `fail()`：U 分量要发 `@lift_cc_<D-root>` 时点名硬错（主判据）；
 * ② 这份源码形态守卫：①的判据与两处调用点真的接线（防止有人把 fail 留在那里、把 gate 改回
 *    `@lift_cc_`，或者把 U 体补全改回只发多 entry）。
 *
 * ## 改回 gate 时为什么它会红
 * - `uCallCallee` 的闭包分支被删成恒返 `genFunctionName` ⇒ 测试 2 的
 *   `name = "lift_old_" + hexEa(owner_root)` / `dabi_closure_` 断言红；
 * - 两个调用点绕过 helper 直发 `genFunctionName` ⇒ 测试 2 的"不许直发"断言红；
 * - `fail()` 自检被删 ⇒ 测试 2 的 `name.compare(0, 8, "lift_cc_")` + fail 文案断言红；
 * - `has_old_body_` / old-body 发射循环退回只看多 entry ⇒ 测试 1 红。
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 它不判运行期（那要全闭包 ON 生成 + 跑，⛔ 本单不做）。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');

/** 只剥 `//` / 块注释（保留字符串字面量：下面的匹配要看到 fail 文案）。 */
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

/** 取签名之后第一对配对 `{}` 的原文（跳过字符串里的花括号）。找不到 ⇒ 断言失败。 */
function braceBody(text, signature) {
  const at = text.indexOf(signature);
  assert.notEqual(at, -1, `源文本里找不到签名：${signature}`);
  const open = text.indexOf('{', at + signature.length);
  assert.notEqual(open, -1, `${signature} 没有函数体`);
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
  assert.fail(`${signature} 的花括号不平衡`);
}

const code = stripComments(source);

test('U 体补全：闭包里每个 D 分量都发 @lift_old_（不再只发多 entry）', () => {
  // 判据放宽到 dabi_ && dabi_closure_。
  assert.ok(/has_old_body_\s*=\s*dabi_\s*&&\s*dabi_closure_\s*;/.test(code), 'has_old_body_ 必须放宽到 dabi_ && dabi_closure_');
  assert.ok(
    !/has_old_body_\s*=\s*dabi_\s*&&\s*dabi_closure_\s*&&\s*comp_\.entries\.size\(\)\s*>\s*1\s*;/.test(code),
    'has_old_body_ 不许再按 comp_.entries.size() > 1 收窄',
  );
  const bodies = braceBody(code, 'bool emitBodies(');
  assert.match(bodies, /if\s*\(\s*closure_comp\s*\)\s*\{/, 'old body 发射循环必须对闭包里所有 D 分量发');
  assert.doesNotMatch(
    bodies,
    /closure_comp\s*&&\s*comp\.entries\.size\(\)\s*>\s*1/,
    'old body 发射循环不许再只看多 entry',
  );
  assert.match(bodies, /FnEmit old_emit\(/);
  assert.match(bodies, /oldone\s*=\s*old_emit\.run\(\);/);
});

test('U→D gate：U 体本体的 call / tail call 必须走 uCallCallee 且不直发 lift_cc', () => {
  const helper = braceBody(code, 'std::string FnEmit::uCallCallee(');
  // 判据：U 分量（!dabi_）+ 目标是 D 分量 root（target == owner_root 且 owner 在 D 选择集）。
  assert.match(helper, /!dabi_/);
  assert.match(helper, /target\s*==\s*owner_root/);
  assert.match(helper, /ir_target_\.proto_dabi_eas\.count\(owner_root\)\s*!=\s*0/);
  // 闭包档里改发 U 体（用全局闭包开关：U 分量的成员 dabi_closure_ 恒 false）。
  assert.match(
    helper,
    /!dabi_\s*&&\s*d_root\s*&&\s*ir_target_\.proto_dabi_closure\s*\)\s*\n\s*name\s*=\s*"lift_old_"\s*\+\s*hexEa\(owner_root\)\s*;/,
  );
  assert.ok(!/\bdabi_closure_\b/.test(helper), 'uCallCallee 不许用本分量的 dabi_closure_（U 分量上恒 false）');
  // 生成期自检：若仍要发 lift_cc_ 就点名 fail（防 gate 被改回 / 无 U 体时静默进 D 体）。
  assert.match(helper, /name\.compare\(\s*0\s*,\s*8\s*,\s*"lift_cc_"\s*\)\s*==\s*0/);
  assert.match(helper, /fail\("proto-dabi gate: U in-frame call\/tail call to D root 0x"/);

  const tail = braceBody(code, 'void FnEmit::emitTailCallTo(');
  assert.match(tail, /uCallCallee\(owner_root,\s*target\)/);
  assert.match(tail, /" = tail call i32 @"\s*\+\s*callee/);
  assert.doesNotMatch(
    tail,
    /tail call i32 @"\s*\+\s*genFunctionName\(/,
    'emitTailCallTo 不许直接发 genFunctionName（会绕过 gate）',
  );

  const call = braceBody(code, 'void FnEmit::emitCall(');
  assert.match(call, /uCallCallee\(owner,\s*target\)/);
  assert.match(call, /" = call i32 @"\s*\+\s*callee/);
  assert.doesNotMatch(
    call,
    /call i32 @"\s*\+\s*genFunctionName\(owner\)/,
    'emitCall 的静态目标分支不许直接发 genFunctionName（会绕过 gate）',
  );
});
