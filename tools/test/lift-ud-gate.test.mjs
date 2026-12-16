/** @env pure @kind gate @why U 体 / D 体退回旧 ABI 符号（`@lift_cc_` / `@lift_old_` / `@lift_enter`）或 U→D 不走 `@lift_d_<root>` —— 目标入口模型被绕过，而默认夹具没有运行期断言能抓住 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **目标入口符号面 / U→D 源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么（C1b-2+3 目标形状）
 * - **U→D**：U 例外 U 体的静态 call / tail call 到 D root 必须走 `@lift_d_<root>`；
 *   U→U 走 `@u_<owner>`（`uCallCallee` 的唯一决策，⛔ 不再有 `@lift_old_` / `@lift_cc_` / 旧 gate）。
 * - **旧符号不得再发射**：emitter 的字符串字面量里不再出现 `lift_cc_` / `lift_old_` / `lift_enter`；
 *   也没有 `has_old_body_` / old-body 发射循环（D 分量只发 D body + host entry；U 例外发 `@u_`）。
 * - **D 控制流内化**：`emitProtoContinuation` 把 D root → `emitProtoTailTransferDroot`、U 例外 →
 *   `emitProtoTailTransferUref`、其余非本地目标 → `emitProtoEntryMissStop`（⛔ 不再一律 HANDOFF）。
 * - **ILP**：`emitProtoThunk` / `emitProtoHostEntry` 仍覆盖 D root 的 `@g_` / `@lift_d_`；
 *   D→U 真调用 `emitProtoCallGuest` 发 `@lift_call_guest` 且 fn 是 `@u_<owner>`。
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期 / IR 形状判据分别在 `lift-entry-abi` 与 `lift-entry-model`。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');

/** 只剥 `//` / 块注释（保留字符串字面量：下面的匹配要看到 IR 文本）。 */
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

test('旧 ABI 符号不再发射：无 lift_cc_ / lift_old_ / lift_enter 字面量，无 old-body 发射循环', () => {
  assert.equal((code.match(/lift_cc_/g) || []).length, 0, '⛔ emitter 仍发射 @lift_cc_');
  assert.equal((code.match(/lift_old_/g) || []).length, 0, '⛔ emitter 仍发射 @lift_old_');
  assert.equal((code.match(/lift_enter/g) || []).length, 0, '⛔ emitter 仍发射 @lift_enter');
  assert.equal((code.match(/has_old_body_/g) || []).length, 0, '⛔ has_old_body_ 必须已删除');
  const bodies = braceBody(code, 'bool emitBodies(');
  assert.doesNotMatch(bodies, /FnEmit old_emit\(/, '⛔ 不得再为闭包里的 D 分量发旧 ABI body');
});

test('uCallCallee：U→D 走 @lift_d_<root>，U→U 走 @u_<owner>，无旧 gate', () => {
  const helper = braceBody(code, 'std::string FnEmit::uCallCallee(');
  assert.match(helper, /isUExceptionRoot\(owner_root\)/);
  assert.match(helper, /genUEntryName\(owner_root\)/);
  assert.match(helper, /genHostDEntryName\(owner_root\)/);
  assert.doesNotMatch(helper, /lift_old_/);
  assert.doesNotMatch(helper, /lift_cc_/);
  assert.doesNotMatch(helper, /proto_dabi_eas\.count\(owner_root\)/, '⛔ 旧 selection gate 已删除');

  const tail = braceBody(code, 'void FnEmit::emitTailCallTo(');
  assert.match(tail, /uCallCallee\(owner_root,\s*target\)/);
  assert.match(tail, /" = tail call i32 @"\s*\+\s*callee/);
  assert.doesNotMatch(tail, /tail call i32 @"\s*\+\s*genFunctionName\(/);

  const call = braceBody(code, 'void FnEmit::emitCall(');
  assert.match(call, /uCallCallee\(owner,\s*target\)/);
  assert.match(call, /" = call i32 @"\s*\+\s*callee/);
  assert.doesNotMatch(call, /call i32 @"\s*\+\s*genFunctionName\(owner\)/);
});

test('D 控制流内化：续接按 DRoot / UException / Boundary / 其余停站点分流', () => {
  const cont = braceBody(code, 'void FnEmit::emitProtoContinuation(');
  assert.match(cont, /ProtoTailKind::DRoot[\s\S]*?emitProtoTailTransferDroot\(/);
  assert.match(cont, /ProtoTailKind::UException[\s\S]*?emitProtoTailTransferUref\(/);
  assert.match(cont, /ProtoTailKind::Boundary[\s\S]*?emitProtoHandoff\(/);
  assert.match(cont, /emitProtoEntryMissStop\(i32c\(ea\), 3\)/);
  // D→U 真调用只对 U 例外 entry，fn 是 @u_<owner>。
  const du = braceBody(code, 'void FnEmit::emitProtoCallGuest(');
  assert.match(du, /isUExceptionRoot\(owner\)/);
  assert.match(du, /genUEntryName\(owner\)/);
  assert.match(du, /@lift_call_guest\(ptr %host, ptr %mem, ptr @/);
  // D→D 尾转仍是 @g_<target>_s（D root 专用）；U ref 尾转只允许 U 例外 entry。
  const dre = braceBody(code, 'void FnEmit::emitProtoTailTransferDroot(');
  assert.match(dre, /"_out @g_" \+ hexEa\(target\) \+[\s\S]{0,80}"_s\(ptr %host, ptr %mem, i32 %ret_ea, %g_"/);
  const ure = braceBody(code, 'void FnEmit::emitProtoTailTransferUref(');
  assert.match(ure, /isUExceptionRoot\(owner\)/);
  assert.match(ure, /genUEntryName\(owner\)/);
  assert.doesNotMatch(ure, /@lift_cc_/);
});

test('目标模式字段与目标 D 集：emitBodies 覆盖 eff eas + closure，FnEmit 只在目标模式走 D 体', () => {
  const bodies = braceBody(code, 'bool emitBodies(');
  assert.match(bodies, /ir_target\.proto_dabi_target_mode/);
  assert.match(bodies, /isUExceptionRoot\(comp\.root\)/);
  assert.match(bodies, /eff_proto\.proto_dabi_eas = target_d;/);
  assert.match(bodies, /eff_proto\.proto_dabi_closure = true;/);
  const ctor = braceBody(code, 'FnEmit(');
  assert.match(ctor, /ir_target_\.proto_dabi_target_mode \|\| probe_mode/);
  assert.match(ctor, /!isUExceptionRoot\(comp\.root\)/);
  // 旧 skip-unsupported 不得在目标模式把非例外分量降级成 U 体。
  assert.match(ctor, /proto-dabi target coverage: /);
});
