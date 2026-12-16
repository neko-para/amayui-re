/** @env pure @kind gate @why D→U 静态调用退回 HANDOFF / 误对 D 非 root 发 @u_ / 漏 9 槽落回 / BAIL-HANDOFF detail 打包错 / 把 next 写回 canonical.eip —— 目标入口模型下的 D→U 桥静默退化，默认档没有运行期断言能抓住 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **D→U 直接调用源码形态守卫**（纯文本）。
 *
 * ## 它守什么（C1b-2+3）
 * - D 体里的静态 guest call **只对 4 个 U 例外组件的 entry** 走 `emitProtoCallGuest`：
 *   `syncBeforeHostCall()` → `call %GuestOut @lift_call_guest(host, mem, ptr @u_<owner>, target, ret)`
 *   → status 0 **或** BAIL 匹配 ret ⇒ 9 槽全部 `extractvalue %GuestOut` 落回 + `emitProtoContinuation`；
 *   非 0 且不匹配 ⇒ 按 status 打包 detail（BAIL ⇒ 0，HANDOFF ⇒ next）后上抛。
 * - ⛔ D 非 root / dropped / 未知目标不得走 `emitProtoCallGuest`：必须停站点（点名 EA）。
 * - ⛔ 不再用 `@lift_cc_<owner>` / `@lift_old_` / 单根 HANDOFF。
 * ## 改坏时为什么它会红
 * - 把 U 分支改回无条件 `emitProtoHandoff` ⇒ 测试 1 红；
 * - 删掉 `isUExceptionRoot(owner)` / 让普通目标也进 `emitProtoCallGuest` ⇒ 测试 1 红；
 * - 删成功臂 9 槽 / 改 `reg_cache_` 落回 / 去掉 BAIL 匹配 ⇒ 测试 2 红；
 * - 把所有非 0 都写 detail=next ⇒ 测试 2 的 detail 打包断言红；
 * - 把 declare 挪到 `%GuestOut` 类型定义之前 ⇒ 测试 3 红。
 * ⚠ 源码形状判据；运行期/IR 形状分别在 `lift-entry-abi` / `lift-entry-model`。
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

test('D 静态 guest call：U 例外 entry ⇒ emitProtoCallGuest；其余 ⇒ 停站点 / 边界 HANDOFF（⛔ 非 root 不发 @u_）', () => {
  const call = braceBody(code, 'void FnEmit::emitProtoCall(');
  const iU = call.indexOf('isUExceptionRoot(owner)');
  assert.notEqual(iU, -1, '必须按 U 例外组件 owner 判 D→U');
  const uBranch = braceBody(call.slice(iU - 120), 'if (owner != 0 && isUExceptionRoot(owner))');
  assert.match(uBranch, /emitProtoCallGuest\(\s*in\s*,\s*target\s*\)/);
  assert.match(uBranch, /pushValue\(i32c\(ret\)\)/);
  // ⛔ 旧的“单根 / 所有 dispatchable 目标都 HANDOFF”必须消失。
  assert.doesNotMatch(call, /emitProtoHandoff\(\s*i32c\(target\)\s*\)/);
  assert.doesNotMatch(call, /genFunctionName\(owner\)/);
  // 静态外部非 root / 未知 ⇒ 停站点。
  assert.match(call, /emitProtoEntryMissStop\(i32c\(target\), 3\)/);
  // 动态目标 ⇒ in-frame ladder。
  assert.match(call, /emitProtoDynamicDispatch\(dyn_target, true, ret, pair\)/);
});

test('emitProtoCallGuest：sync → 真调用(@u_) → status0/BAIL 匹配 / 9 槽 / detail 打包', () => {
  assert.match(code, /constexpr int kShimOutSlots = 9;/);
  const body = braceBody(code, 'void FnEmit::emitProtoCallGuest(');
  const iSync = body.indexOf('syncBeforeHostCall()');
  const iCall = body.indexOf('@lift_call_guest');
  assert.notEqual(iSync, -1, '必须先 syncBeforeHostCall()（物化 9 槽）');
  assert.notEqual(iCall, -1, '必须 call @lift_call_guest');
  assert.ok(iSync < iCall, 'syncBeforeHostCall() 必须在 @lift_call_guest 之前');
  assert.match(body, /call %GuestOut @lift_call_guest\(ptr %host, ptr %mem, ptr @/);
  assert.match(body, /genUEntryName\(owner\)/, 'fn 必须是 @u_<owner>（不是 @lift_cc_）');
  assert.match(body, /isUExceptionRoot\(owner\)/, '只对 U 例外 entry 合法');
  assert.match(body, /i32 " \+ i32c\(target\) \+ ", i32 " \+ i32c\(ret\)/);
  // status 0 或 BAIL 匹配 ret 都续接。
  assert.match(body, /icmp eq i32 " \+ st \+ ", 0"/);
  assert.match(body, /low \+ " = and i32 " \+ st \+ ", 2147483647"/);
  assert.match(body, /emitProtoContinuation\(ret, "pd_du_ok_"/);
  // 成功臂：9 个槽全部 extractvalue %GuestOut 落回 reg_cache_。
  assert.match(
    body,
    /for \(int s = 0; s < kShimOutSlots; \+\+s\) \{[\s\S]*?extractvalue %GuestOut[\s\S]*?reg_cache_\[s\] = v;[\s\S]*?reg_dirty_\[s\] = false;/,
  );
  // 非 0 臂：detail = status>0（HANDOFF）? next : 0（BAIL 的 target 在 status 低位）。
  assert.match(body, /icmp sgt i32 " \+ st \+ ", 0"/);
  assert.match(body, /select i1 " \+ is_pos \+ ", i32 " \+ nx \+ ", i32 0/);
  assert.match(body, /emitProtoOutRet\(st, dt, slots\)/);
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
