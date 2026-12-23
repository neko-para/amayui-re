/** @env pure @kind gate @why C2-3 若把 `emitProtoStop` 的发射期副作用带进 D 中间 halt、D div 重新 push halt_labels_、把 div 门改回全拒 / 全放行（单根半开）、或删掉 D div 的 spill/reload + 完整 EFLAGS 物化，会静默跳过正常臂后续 guest 指令 / 丢 tick / 让 #DE 冷块取入口旧值（默认档无运行期判据能抓住 source 形状失效） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / CMake / 夹具的 **C2-3 D halt 出口 + div/idiv D 化源码守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - 唯一 `emitProtoHaltExit` helper：D closure 的 mid-block 冷块；**不**在 `emitDivIdiv` 里调
 *   `emitProtoStop` 内联复用（那会把 `trapped_ = true` / `flushTick()` 归零 `pending_ticks_` /
 *   计数污染带进正常臂）。
 * - helper 保存/恢复 `trapped_` / `pending_ticks_`；冷块内 tick 发完再恢复（两条路径各自计数）；
 *   冷块继续用 `@lift_proto_stop(ptr %host, …)`（⛔ 不是 `@lift_stop(ptr %cpu)` / `ret i32 -2`），
 *   写当前 9 槽（`loadReg`）+ eip，装 status 1 / detail ea 的 `%g_<root>_out` 后 `ret`；
 *   `st_store_lines_` / `stats_->proto_dabi_wrapper_stores` 照实计；`stats_->used_lift_stop` 不置。
 * - `protoHaltExitCommitsFault(kind)` 按 kind 显式决定 `@lift_proto_fault_commit`：div/idiv 真 fault
 *   要提交；atomic 不调。
 * - `protoDabiNeedsCpuReason` 的 div/idiv 门是 **closure-only 放行**（`!closure` 保留原拒因）；
 *   `dabiUnsupportedReason` 的委托保持一致。
 * - D `emitDivIdiv`：分支前 `materialize(kAllBits)`（当前 lazy flags）+ `spillAllRegsToCanonical()`
 *   （D closure；非 D 仍 `flushRegs()`）→ 三条 #DE 走 inline helper → 合并点 `invalidateRegs()` +
 *   `reloadAllRegsFromCanonical()` + `verifyProtoRepStoresCoverReload(..., "midblock")`（在后续
 *   store/flags 之前）；D 路径不 push `halt_labels_`（U 仍 push；`run()` 的 D 残留断言保留）。
 * - D 发射的 flags 活性把 div/idiv 视为"读全部 6 位"（专用 `dabi_block_flags`，旧 U 体仍用原表）；
 *   否则 `loadReg(8)` 只拿 base、`#DE` 的 EFLAGS 会缺 lazy 位。
 * - ⛔ 不锁定 C2-7 intrinsic。**C2-4/C2-5 交接**：本守卫锁定 helper 的 fault_commit 映射
 *   （div/idiv/SSE 真 fault 提交；atomic 不提交），C2-4 接入 atomic 时保持该映射；D full-flag
 *   观察现在要求 div/idiv 读全 6 位，C2-4 起同一条条件追加 `guestAtomicKindOf`（atomic 冷块也要
 *   当前 EFLAGS；C2-5 已把 SSE 追加到同一条件，见 `dabi-c2-sse` / `dabi-c2-atomic` 守卫）；
 *   也不断言旧 U 体形状
 *   （它仍在 `lift_old_*` 里保留 `@lift_stop(ptr %cpu)`）。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义 + 生成 IR 形状由 `tests/proto_c2_halt_lifted.cpp`（合成 PE CTest `proto-c2-halt-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const CMAKE = ['apps/emulator-lift/CMakeLists.txt', 'apps/emulator-lift/tests/CMakeLists.txt'];
const ROOTS = 'apps/emulator-lift/tests/ir/roots_c2_halt.txt';
const FIXTURE = 'apps/emulator-lift/tests/proto_c2_halt_lifted.cpp';
const STUB = 'apps/emulator-lift/tests/ir/lift_c2_halt_stub.cpp';
const PE_TOOL = 'tools/make-c2-halt-pe.mjs';

const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const cmakeSource = CMAKE.map((rel) => fs.readFileSync(new URL(rel, ROOT), 'utf8')).join('\n');
const rootsSource = fs.readFileSync(new URL(ROOTS, ROOT), 'utf8');
const fixtureSource = fs.readFileSync(new URL(FIXTURE, ROOT), 'utf8');
const stubSource = fs.readFileSync(new URL(STUB, ROOT), 'utf8');
const peTool = fs.readFileSync(new URL(PE_TOOL, ROOT), 'utf8');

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
  assert.notEqual(open, -1, `索引 ${at} 之后找不到块起始`);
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
  const from = signature.endsWith('{') ? at + signature.length - 1 : at + signature.length;
  return braceAt(text, from);
}

const code = stripComments(source);

test('唯一 emitProtoHaltExit helper；div 不内联 emitProtoStop；D 冷块只走 proto_stop', () => {
  assert.equal(
    (code.match(/void FnEmit::emitProtoHaltExit\(/g) ?? []).length,
    1,
    'emitProtoHaltExit 必须恰好一份定义',
  );
  const div = braceBody(code, 'void FnEmit::emitDivIdiv(const Insn& in) {');
  assert.doesNotMatch(div, /emitProtoStop\s*\(/, 'D div 的 #DE 出口不得直接内联复用 emitProtoStop');
  assert.doesNotMatch(div, /@lift_proto_stop\(/, 'emitDivIdiv 自身不得直接发 @lift_proto_stop（只经 helper）');
  assert.doesNotMatch(div, /ret i32 -2/, 'D div 路径不得发 U 的 ret i32 -2');
  const helper = braceBody(code, 'void FnEmit::emitProtoHaltExit(const std::string& label, std::uint32_t ea, std::uint32_t kind) {');
  assert.match(helper, /put\(label \+ ":/, 'helper 必须 put() 记账冷块标签（inline_owner_）');
  assert.match(helper, /@lift_proto_stop\(ptr %host, i32 /, '冷块必须走 @lift_proto_stop(%host, ea, kind)');
  assert.doesNotMatch(helper, /@lift_stop\(ptr %cpu/, '冷块不得发 U 的 @lift_stop(ptr %cpu)');
  assert.doesNotMatch(helper, /ret i32 -2/, '冷块不得发 U 的 ret i32 -2');
  assert.doesNotMatch(helper, /used_lift_stop\s*=\s*true/, 'D 冷块不得置 stats_->used_lift_stop');
  assert.match(helper, /loadReg\(s\)/, '冷块 9 槽必须用 loadReg 取当前 SSA/cache 值（⛔ 入口旧值）');
  assert.match(helper, /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out zeroinitializer, i32 1, 0/,
    '冷块必须返回 status 1 的 %g_<root>_out');
  assert.match(helper, /store i32 " \+ i32c\(ea\) \+ ", ptr " \+ eip_g/, '冷块必须把 eip 写成站点 EA');
  assert.match(helper, /\+\+st_store_lines_;/, '冷块 9 槽 store 照实计入 st_store_lines_');
  assert.match(helper, /\+\+stats_->proto_dabi_wrapper_stores;/, '冷块 9 槽 store 照实计入 wrapper stores');
});

test('helper 保存/恢复 trapped_ 与 pending_ticks_；冷块内 tick 发完后恢复', () => {
  const helper = braceBody(code, 'void FnEmit::emitProtoHaltExit(const std::string& label, std::uint32_t ea, std::uint32_t kind) {');
  assert.match(helper, /const bool saved_trapped = trapped_;/, '必须保存 trapped_');
  assert.match(helper, /const int saved_pending_ticks = pending_ticks_;/, '必须保存 pending_ticks_');
  const iSave = helper.indexOf('saved_pending_ticks = pending_ticks_');
  const iTick = helper.indexOf('flushTick();');
  const iRestore1 = helper.indexOf('pending_ticks_ = saved_pending_ticks;', iTick);
  const iEndTrapped = helper.indexOf('trapped_ = saved_trapped;');
  const iEndTicks = helper.lastIndexOf('pending_ticks_ = saved_pending_ticks;');
  assert.ok(iTick > iSave, 'flushTick 必须在保存 pending_ticks_ 之后');
  assert.ok(iRestore1 > iTick, '冷块 tick 后必须恢复 pending_ticks_（正常臂继续挂账）');
  assert.ok(iEndTrapped > iTick, '必须在 helper 末尾恢复 trapped_（正常臂后续 guest 指令继续发射）');
  assert.ok(iEndTicks > iEndTrapped, '结尾同样恢复 pending_ticks_');
  assert.doesNotMatch(helper, /trapped_\s*=\s*true/, 'helper 不得把 trapped_ 置 true');
});

test('fault_commit 按 kind 显式决定：div/idiv 真 fault 提交；atomic 不调', () => {
  const fn = braceBody(code, 'static bool protoHaltExitCommitsFault(std::uint32_t kind) {');
  const trueAt = fn.indexOf('return true;');
  const falseAt = fn.indexOf('return false;');
  assert.ok(trueAt > 0 && falseAt > trueAt, '需要显式 true/false 两支');
  const truePart = fn.slice(0, trueAt);
  const falsePart = fn.slice(trueAt, falseAt);
  for (const k of ['kLiftStopDivZero', 'kLiftStopDivOverflow', 'kLiftStopIdivOverflow', 'kLiftStopSseAlign']) {
    assert.match(truePart, new RegExp(`case ::${k}:`), `${k} 必须提交 fault_state`);
  }
  assert.doesNotMatch(truePart, /kLiftStopAtomic/, 'atomic 不得提交 fault_state（C2-4）');
  assert.match(falsePart, /case ::kLiftStopAtomic:/, 'atomic 必须显式落在不提交一支');
  const helper = braceBody(code, 'void FnEmit::emitProtoHaltExit(const std::string& label, std::uint32_t ea, std::uint32_t kind) {');
  assert.match(helper, /if \(protoHaltExitCommitsFault\(kind\)\)[\s\S]{0,80}@lift_proto_fault_commit\(ptr %host\)/,
    'helper 必须按 kind 决定是否发 fault_commit');
});

test('div 门 closure-only 放行；!closure 保留原拒因；dabiUnsupportedReason 委托一致', () => {
  const needsCpu = braceBody(code, 'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {');
  assert.match(needsCpu, /return closure \? nullptr : "div\/idiv #DE stop";/,
    'div/idiv 门必须 closure-only 放行、!closure 保留原拒因');
  assert.doesNotMatch(needsCpu, /return "div\/idiv #DE stop";/, '不得保留无条件 div 拒因（第二套门）');
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.match(dUnsupported, /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 必须继续委托 protoDabiNeedsCpuReason(in, closure)');
});

test('D div：spill → 三条 #DE inline helper → invalidate/reload + midblock IR 检查；不 push halt_labels_', () => {
  const div = braceBody(code, 'void FnEmit::emitDivIdiv(const Insn& in) {');
  const iMat = div.indexOf('materialize(kAllBits');
  const iSpill = div.indexOf('if (dabi_closure_) {');
  const iSpillCall = div.indexOf('spillAllRegsToCanonical()');
  const iInv = div.indexOf('invalidateRegs();', iSpillCall);
  const iReload = div.indexOf('reloadAllRegsFromCanonical()', iInv);
  const iVerify = div.indexOf('verifyProtoRepStoresCoverReload(', iReload);
  assert.ok(iMat !== -1 && iSpill !== -1, 'D div 分支前必须物化当前 flags 并 spill 9 槽');
  assert.ok(iMat < iSpillCall, 'flags 物化必须在 spill 之前（否则 loadReg(8) 只拿 base）');
  assert.ok(iSpillCall < iInv && iInv < iReload && iReload < iVerify,
    '顺序必须是 spill → invalidate → reload → verify');
  assert.match(div, /verifyProtoRepStoresCoverReload\(in\.ea, spill_begin, spill_end, reload_begin, reload_end,\s*"midblock"\)/,
    'D div 合并点必须用 "midblock" 做同形 IR 检查');
  assert.match(div, /else\s*\{\s*flushRegs\(\);/, '非 D 仍必须走 flushRegs()（不改 U 形状）');
  assert.match(div, /if \(dabi_closure_\) emitProtoHaltExit\(halt_zero/, 'zero #DE 必须走 inline helper');
  assert.match(div, /if \(dabi_closure_\) emitProtoHaltExit\(halt_special/, 'special #DE 必须走 inline helper');
  assert.match(div, /if \(dabi_closure_\)[\s\S]{0,120}emitProtoHaltExit\(halt_ovf/, 'ovf #DE 必须走 inline helper');
  const pushAt = div.indexOf('halt_labels_.push_back');
  assert.notEqual(pushAt, -1, 'U 的 halt_labels_ 路径必须保留');
  const beforePush = div.slice(0, pushAt);
  const guardAt = beforePush.lastIndexOf('if (!dabi_closure_) {');
  assert.notEqual(guardAt, -1, 'halt_labels_.push_back 必须在 !dabi_closure_ 分支内（D 不 push）');
  assert.ok(div.lastIndexOf('emitProtoHaltExit', guardAt) !== -1,
    'halt_labels_ push 之前必须已经发过 D inline halt');
});

test('D halt_labels_ 断言保留；不清 halt_labels_；D 发射专用完整 EFLAGS 活性表', () => {
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.match(run, /if \(!halt_labels_\.empty\(\)\)[\s\S]{0,160}unexpected halt site after block emission/,
    'run() 的 D 体 halt 残留断言必须保留');
  assert.doesNotMatch(code, /halt_labels_\.clear\(\)/, '⛔ 不得用 clear() 静默清掉 halt_labels_');
  // D-only flags 活性：div/idiv 视为读全部 6 位；D emit 用专用表，旧 U 体仍用 block_flags。
  // C2-4 已把 atomic、C2-5 已把 SSE 追加到同一条条件；本断言只要求 div/idiv 仍在条件里，
  // ⛔ 不做“恰好 div/idiv”的排他性锁定。
  assert.match(code, /full_flag_observe[^\n]*Op::Div[^\n]*Op::Idiv[^\n]*r = kAllBits;/,
    'D flags 活性必须把 div/idiv 当作读全部 6 位（C2-5 已追加 SSE，允许 future append）');
  assert.match(code, /dabi_full_flag_observe_blocks/,
    'emitBodies 必须构造 D 专用的 full-flag 观察块集合');
  assert.match(code, /const std::map<std::uint32_t, BlockFlags>& d_flags =[\s\S]{0,160}dabi_block_flags/,
    'D emit 必须使用专用 d_flags（旧 U 体继续 block_flags）');
});

test('夹具/CMake/PE/roots/stub 注册（顶层无条件 CTest；缺 clang/node SKIP 77）', () => {
  assert.match(cmakeSource, /add_executable\(lift-proto-c2-halt-lifted/, 'CMake 必须有 C2-3 夹具 target');
  assert.match(
    cmakeSource,
    /add_test\(NAME proto-c2-halt-lifted COMMAND lift-proto-c2-halt-lifted\)/,
    'CMake 必须有顶层 CTest proto-c2-halt-lifted',
  );
  assert.match(cmakeSource, /--proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401500/,
    'CMake --proto-dabi 必须列 6 个 root（>1 ⇒ closure）');
  assert.match(cmakeSource, /LIFT_C2_HALT_LL=/, '夹具编译期必须注入生成 IR 路径（IR 形状断言）');
  assert.match(cmakeSource, /lift_c2_halt_stub\.cpp/, '缺工具链时必须链 stub');
  for (const ea of ['0x401000', '0x401100', '0x401200', '0x401300', '0x401400', '0x401500']) {
    assert.match(rootsSource, new RegExp(`^${ea}$`, 'm'), `roots 文件必须含 ${ea}`);
  }
  assert.match(fixtureSource, /LIFT_SKIP\("synthetic PE C2-3 halt fixture not generated/, '缺工具链必须 SKIP(77)');
  assert.match(fixtureSource, /@lift_proto_stop\(ptr %host/, '夹具必须做生成 IR 的 proto_stop 形状断言');
  assert.match(fixtureSource, /@lift_stop\(ptr %cpu/, '夹具必须断言 D 体没有 U 的 lift_stop(ptr %cpu)');
  assert.match(fixtureSource, /ret i32 -2/, '夹具必须断言 D 体没有 ret i32 -2');
  for (const ea of ['0x401000', '0x401100', '0x401200', '0x401300', '0x401400', '0x401500']) {
    assert.match(stubSource, new RegExp(`g_${ea.slice(2)}`), `stub 必须提供 g_${ea.slice(2)}`);
  }
  assert.match(peTool, /make-c2-halt-pe\.mjs/, 'PE 工具必须自报名字');
  assert.match(peTool, /writeUInt32LE/);
});
