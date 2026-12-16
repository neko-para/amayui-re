/** @env pure @kind gate @why D 体间接 jmp / 跳表 default 若退回 fail("computed jump") 或旧 Dyn HANDOFF，目标 D 集里的动态跳转就静默丢形状/丢目标分类，默认档没有生成物运行期断言能抓住 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **D 体动态目标（间接 jmp / 跳表 default）源码形态守卫**
 *
 * ## 它守什么（C1b-2+3 / M2 / M5）
 * - D 体遇到非立即数目标 `jmp`：先 `readValue(op)`，再走 **in-frame ladder**
 *   `emitProtoDynamicDispatch(target, false, ...)`：stub 页判断 → `@lookup_entry`
 *   （kind0 `@g_` / kind1 `@lift_call_guest(@u_)` / miss `@lift_entry_miss`）。
 *   ⛔ 不再 `emitProtoHandoff(..., HandoffKind::Dyn)`；⛔ 不再 `fail("computed jump")`。
 * - **mixed 跳表**：local case 已发函数内 `switch`（保留）；default 块走同一 ladder。
 * - ladder 内部顺序固定：stub 判断 → lookup → kind0/kind1/miss；kind0 后从 canonical reload 9 槽、
 *   kind1 取 `%GuestOut`；`kSehDispatchEa`（正数哨兵）显式 HANDOFF，不能落进 BAIL。
 * - 静态判据面不看 `Op::Jmp`（挡住 computed jump 的只有发射器）。
 * ⚠ 这是**源码形状**判据；换写法能绕过（显式改写，不是静默回归）。IR 顺序在 `lift-entry-model` 里实测。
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

function braceBody(text, signature) {
  const at = text.indexOf(signature);
  assert.notEqual(at, -1, `源文本里找不到签名：${signature}`);
  return braceAt(text, at + signature.length);
}

const code = stripComments(source);

test('D 体间接 jmp 走 in-frame ladder，不再 fail / 不再 Dyn HANDOFF', () => {
  const term = braceBody(code, 'FnEmit::emitTerminator(');
  const at = term.indexOf('if (dabi_ && op.kind != OpKind::Imm) {');
  assert.notEqual(at, -1, 'emitTerminator 里找不到 D 体间接 jmp 分支');
  const branch = braceAt(term, at);
  const iRead = branch.indexOf('readValue(op)');
  assert.notEqual(iRead, -1, 'D 体间接 jmp 必须用 readValue(op) 取运行期 target');
  const iDispatch = branch.indexOf('emitProtoDynamicDispatch(target, false');
  assert.notEqual(iDispatch, -1, 'D 体间接 jmp 必须走 emitProtoDynamicDispatch(...false...)');
  assert.ok(iRead < iDispatch, 'readValue(op) 必须在 ladder 之前');
  assert.doesNotMatch(branch, /fail\(/, 'D 体间接 jmp 分支不得 fail()');
  assert.doesNotMatch(branch, /HandoffKind::Dyn/, '普通动态目标不得再发 Dyn HANDOFF');
  assert.doesNotMatch(code, /computed jump is out of scope/);
});

test('静态判据面不看 Op::Jmp（挡住 computed jump 的只有发射器）', () => {
  const reason = braceBody(code, 'dabiUnsupportedReason(bool closure) const');
  assert.doesNotMatch(reason, /Op::Jmp/, 'dabiUnsupportedReason 不得加 Op::Jmp 判据');
  const needsCpu = braceBody(code, 'protoDabiNeedsCpuReason(');
  assert.doesNotMatch(needsCpu, /Op::Jmp/, 'protoDabiNeedsCpuReason 不得加 Op::Jmp 判据');
});

test('mixed 跳表：local case switch 保留；default 走动态 ladder（⛔ fail / ⛔ HANDOFF）', () => {
  const term = braceBody(code, 'FnEmit::emitTerminator(');
  const at = term.indexOf('if (dabi_ && op.kind != OpKind::Imm) {');
  const branch = braceAt(term, at);
  const ifAt = branch.indexOf(
    'if (const std::vector<std::uint32_t>* cases = protoDevirtCases(in.ea)) {',
  );
  assert.notEqual(ifAt, -1, '必须先用 protoDevirtCases(in.ea) 查全 local 的 jmptab_devirt 表');
  const devirt = braceAt(branch, ifAt);
  assert.match(devirt, /switch i32 /, 'local case 仍必须发函数内 switch');
  assert.match(devirt, /i32 " \+ i32c\(item\) \+ ", label %bb_" \+ hexEa\(item\)/);
  assert.match(devirt, /noteGuestEdge\(item\)/, 'switch 的每条 case 必须 noteGuestEdge(item)');
  const iSwitch = devirt.indexOf('switch i32 ');
  const iDefaultDef = devirt.lastIndexOf(':\\n");');
  const iDispatch = devirt.indexOf('emitProtoDynamicDispatch(target, false');
  assert.notEqual(iDispatch, -1, 'switch 的 default 块必须走动态 ladder');
  assert.ok(iSwitch < iDefaultDef && iDefaultDef < iDispatch, 'default 块 label 在 switch 之后、ladder 之前');
  assert.doesNotMatch(devirt, /fail\(/);
  assert.doesNotMatch(devirt, /HandoffKind::Dyn/);
  // 未命中 devirt 时也走同一 ladder。
  const tail = branch.slice(branch.indexOf(devirt) + devirt.length);
  assert.match(tail, /emitProtoDynamicDispatch\(target, false/);
});

test('D 体跳表 devirt 判据：case 全在 comp_.blocks 且可直连', () => {
  const helper = braceBody(code, 'FnEmit::protoDevirtCases(');
  assert.match(helper, /structure_\.jmptab_devirt\.find\(site\)/);
  assert.match(helper, /jt == structure_\.jmptab_devirt\.end\(\)/);
  assert.match(helper, /comp_\.blocks\.count\(item\) == 0/);
  assert.match(helper, /localBlockEdge\(item\)/);
});

test('buildSsaGraph 把 devirt 的 local case 边补进 preds_/succs_', () => {
  const graph = braceBody(code, 'FnEmit::buildSsaGraph()');
  const at = graph.indexOf('if (dabi_ && !b.insns.empty()');
  assert.notEqual(at, -1);
  const block = braceAt(graph, at);
  assert.match(block, /protoDevirtCases\(b\.insns\.back\(\)\.ea\)/);
  assert.match(block, /succs_\[ea\]\.insert\(item\)/);
  assert.match(block, /preds_\[item\]\.insert\(ea\)/);
});

test('ladder 内部：stub 页判断 → lookup；kind0 reload canonical / kind1 GuestOut / miss 停站点', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoDynamicDispatch(');
  const iStub = body.indexOf('@lift_proto_in_stub_page');
  const iLook = body.indexOf('@lookup_entry');
  const iD = body.indexOf('call %GuestRet ');
  const iU = body.indexOf('@lift_call_guest');
  const iMiss = body.indexOf('emitProtoEntryMissStop(target_operand, 2)');
  assert.notEqual(iStub, -1, 'ladder 必须先判 stub 页');
  assert.notEqual(iLook, -1);
  assert.notEqual(iD, -1, 'kind0 必须调 lookup 返回的 fn');
  assert.notEqual(iU, -1, 'kind1 必须调 @lift_call_guest');
  assert.notEqual(iMiss, -1, 'miss 必须发停站点（kind 2）');
  assert.ok(iStub < iLook && iLook < iD && iD < iU && iU < iMiss, 'ladder 顺序固定');
  // kind0 从 canonical reload 9 槽；kind1 用 %GuestOut 字段。
  assert.match(body, /reloadAllRegsFromCanonical\(\)/, 'kind0 后必须从 canonical reload 9 槽');
  assert.match(body, /extractvalue %GuestOut /, 'kind1 必须取 %GuestOut 的 9 槽');
  // SEH 正数哨兵显式 HANDOFF（不能落进 BAIL）。
  assert.match(body, /kSehDispatchEa/, 'SEH 哨兵必须显式比较');
  assert.match(body, /is_seh[\s\S]*?is_handoff/, 'SEH 哨兵必须并入 HANDOFF 分支');
  // 动态 call 用调用点静态 ret，动态 jmp 用 %ret_ea。
  assert.match(body, /is_call \? i32c\(call_ret\) : std::string\("%ret_ea"\)/);
  // call 结果分类：status 0 或 BAIL 匹配 ret ⇒ 续接。
  assert.match(body, /low \+ " = and i32 " \+ jst \+ ", 2147483647"/);
  assert.match(body, /emitProtoContinuation\(call_ret, /);
});

test('ladder kind1（dyn_u_*）：U 体返回后必须把 next 写回 canonical.eip', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoDynamicDispatch(');
  const start = body.indexOf('put("dyn_u_" + tag + ":\\n");');
  const end = body.indexOf('put("dyn_miss_" + tag + ":\\n");');
  assert.notEqual(start, -1, '找不到 dyn_u_* 分支');
  assert.notEqual(end, -1, '找不到 dyn_miss_* 分支');
  assert.ok(start < end, 'dyn_u_* 必须在 dyn_miss_* 之前');
  const u = body.slice(start, end);
  // U 体 ret 不更新 cpu.eip；helper 出向拷回的 canonical.eip 是入向保留下来的旧值。
  assert.match(u, /u_nx \+ " = extractvalue %GuestOut /, 'kind1 必须从 %GuestOut 取 next');
  const gep = u.match(/const std::string (\w+) = protoGep\("%st", 36\);/);
  assert.ok(gep, 'kind1 必须取 canonical.eip（%st+36）的 GEP');
  const store = `add("store i32 " + u_nx + ", ptr " + ${gep[1]} + ", align 4");`;
  assert.ok(u.includes(store), 'kind1 必须把 u_nx 写进 canonical.eip（U 体 ret 不更新 cpu.eip）');
  assert.ok(
    u.indexOf('u_nx + " = extractvalue %GuestOut ') < u.indexOf('store i32 " + u_nx'),
    'next 必须先取出再写 canonical.eip',
  );
  // 与 Uref 静态尾转同一不变量。
  const uref = braceBody(code, 'FnEmit::emitProtoTailTransferUref(');
  assert.match(uref, /protoGep\("%st", 36\)/);
});
