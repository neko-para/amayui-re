/** @env pure @kind gate @why D→U 静态调用退回 HANDOFF（ON 全闭包 table lookups 静默退化）、漏 9 槽落回（返回值丢失）、或把 next 写回 canonical.eip（停机/SEH 停点写坏）—— 默认档没有生成物运行期断言能抓住这些形状退化 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **D→U 直接调用源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * 父级裁决（`.tmp/du-call/design.md`，方案 A′）：D 体里的静态 guest call（S5/B，目标不是 D root）
 * 在**闭包档**不再无条件 HANDOFF，而是走 `emitProtoCallGuest` 的一次真调用：
 *   `syncBeforeHostCall()`（9 槽物化）→ `call %GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea)`
 *   → `status == 0` ⇒ 9 槽全部 `extractvalue` 落回 `reg_cache_` + 本地 `br bb_<ret>`；
 *   非 0 ⇒ 原样把 helper 的 status/next/9 槽装进 `%g_<root>_out` 上抛。
 * 单根模式（`!dabi_closure_`）保留 HANDOFF（没有闭包 U 体可直调）。
 *
 * ## 改回 handoff / 删槽时为什么它会红
 * - 把 `emitProtoCallGuest(in, target)` 换回 `emitProtoHandoff(target)` ⇒ 测试 1 的
 *   "S5/B 不得出现 `emitProtoHandoff(target)`" + "必须出现 `emitProtoCallGuest(in, target)`" 红；
 * - 删掉成功臂的 9 槽 `extractvalue` 落回（或把 `reg_cache_[s]` 写入删掉）⇒ 测试 2 的
 *   9 槽循环断言红；
 * - 把 `next` 写进 canonical.eip（`protoGep("%st", 36)`）⇒ 测试 2 的"不许写 canonical eip"红；
 * - 去掉 `snapshotExit` / `edge_src_label_` 登记或把 `preds_` 清理改回无条件 ⇒ 测试 1/2 红；
 * - 把 declare 挪到 `%GuestOut` 类型定义之前 ⇒ 测试 3 红。
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 它不判运行期（helper 的单测在 `tests/proto_dabi.cpp` 的 G2；ON 全闭包读数在 `.tmp/du-call/report.md`）。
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

test('S5/B：闭包档走 emitProtoCallGuest，不再 emitProtoHandoff(target)；单根保留 HANDOFF', () => {
  const b = source.indexOf('// ---- ★ AOT v13 / S5 前置 B');
  const d = source.indexOf('// ---- ★ AOT v13 / S5 前置 D', b);
  assert.notEqual(b, -1, '找不到 S5 前置 B 的标记');
  assert.notEqual(d, -1, '找不到 S5 前置 D 的标记');
  const branch = stripComments(source.slice(b, d));
  // 闭包档必须真调新发射函数。
  assert.match(branch, /emitProtoCallGuest\(\s*in\s*,\s*target\s*\)/);
  // 旧的无条件 HANDOFF 必须消失（⛔ 改回去 = ON 全闭包收益面静默退化）。
  assert.doesNotMatch(branch, /emitProtoHandoff\(\s*target\s*\)/);
  // 单根模式（!dabi_closure_）仍走 HANDOFF（SSA 重载；语义同旧静态版）。
  assert.match(branch, /emitProtoHandoff\(\s*i32c\(\s*target\s*\)\s*\)/);
  // 只在闭包档启用。
  assert.match(branch, /if\s*\(\s*dabi_closure_\s*\)\s*\{[\s\S]*?emitProtoCallGuest\(\s*in\s*,\s*target\s*\)/);
  // `preds_` 清理必须按 local 条件化（本地成功臂是真实 IR 边 ⇒ 不能删前驱）。
  assert.match(branch, /local_resume\s*=\s*dabi_closure_\s*&&\s*comp_\.blocks\.count\(\s*ret\s*\)\s*!=\s*0/);
  assert.match(branch, /!local_resume\s*&&\s*comp_\.blocks\.count\(\s*ret\s*\)\s*!=\s*0/);
});

test('emitProtoCallGuest：syncBeforeHostCall → 真调用 → status 0 / 9 槽 / 非 0 原样上抛', () => {
  assert.match(code, /constexpr int kShimOutSlots = 9;/, '9 槽常量必须仍是 9');
  const body = braceBody(code, 'FnEmit::emitProtoCallGuest(');
  const iSync = body.indexOf('syncBeforeHostCall()');
  const iCall = body.indexOf('@lift_call_guest');
  assert.notEqual(iSync, -1, '新发射函数必须先 syncBeforeHostCall()（物化 9 槽）');
  assert.notEqual(iCall, -1, '新发射函数必须 call @lift_call_guest');
  assert.ok(iSync < iCall, 'syncBeforeHostCall() 必须在 @lift_call_guest 之前');
  // 调用形状：`%GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea)`。
  assert.match(body, /call %GuestOut @lift_call_guest\(ptr %host, ptr %mem, ptr @/);
  assert.match(body, /genFunctionName\(owner\)/);
  assert.match(body, /i32 " \+ i32c\(target\) \+ ", i32 " \+ i32c\(ret\)/);
  // status 0 判定 + 两臂。
  assert.match(body, /icmp eq i32 " \+ \w+ \+ ", 0"/);
  assert.match(body, /br i1 " \+ \w+ \+ ", label %pd_du_ok_/);
  // 成功臂：9 个槽全部 `extractvalue %GuestOut` 落回 `reg_cache_`（循环上限 = kShimOutSlots）。
  assert.match(
    body,
    /for \(int s = 0; s < kShimOutSlots; \+\+s\) \{[\s\S]*?extractvalue %GuestOut[\s\S]*?reg_cache_\[s\] = v;[\s\S]*?reg_dirty_\[s\] = false;/,
    '成功臂必须 9 槽全部从 %GuestOut 落回 SSA（⛔ 漏槽 / ⛔ 从 canonical load）',
  );
  // 成功臂的本地续接：snapshotExit + 登记 edge_src_label_ + br bb_<ret>；非本地 HANDOFF(ret)。
  assert.match(body, /snapshotExit\(cur_block_ea_\)/);
  assert.match(body, /edge_src_label_\[cur_block_ea_\]\[ret\]\.insert\("pd_du_ok_" \+ pair\)/);
  assert.match(body, /br label %bb_/);
  assert.match(body, /emitProtoHandoff\(ret, HandoffKind::ResumeDu\)/);
  // 非 0 臂：原样传播 status / next + 9 槽到 `%g_<root>_out`。
  assert.match(body, /std::to_string\(kShimOutNext\)/);
  assert.match(
    body,
    /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out zeroinitializer, i32 " \+ st \+ ", 0"/,
  );
  assert.match(
    body,
    /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ o0 \+ ", i32 " \+ nx \+ ", 1"/,
  );
  assert.match(
    body,
    /for \(int s = 0; s < kShimOutSlots; \+\+s\) \{[\s\S]*?insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out[\s\S]*?std::to_string\(2 \+ s\)/,
  );
  // ⛔ 不许把 next 写进 canonical.eip（helper 已把 callee 最终 eip 拷回 canonical）。
  assert.doesNotMatch(body, /protoGep\(\s*"%st"\s*,\s*36\s*\)/);
  assert.doesNotMatch(body, /store i32 \S+, ptr \S+, align 4/);
});

test('declare %GuestOut @lift_call_guest 必须在 %GuestOut 类型定义之后', () => {
  const body = braceBody(code, 'FnEmit::emitProtoCallGuestSync(');
  const ty = body.indexOf('%GuestOut = type');
  const dc = body.indexOf('declare %GuestOut @lift_call_guest');
  assert.notEqual(ty, -1, 'support chunk 必须定义 %GuestOut');
  assert.notEqual(dc, -1, 'support chunk 必须 declare @lift_call_guest');
  assert.ok(ty < dc, '%GuestOut 类型定义必须在使用它的 declare 之前');
  assert.match(body, /declare %GuestOut @lift_call_guest\(ptr, ptr, ptr, i32, i32\)/);
});
