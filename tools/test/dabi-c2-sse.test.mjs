/** @env pure @kind gate @why C2-5 若把 SSE 门改回全拒 / 全放行（单根半开）、D 对齐失败臂走 U lift_stop / ret -2 而不是 emitProtoHaltExit(kLiftStopSseAlign)、漏掉分支前 9 槽 spill + 当前 EFLAGS 物化或成功臂 invalidate/reload、D push halt_labels_、或 XMM 改读 HostCtx.state.x，会静默停错 / 写错当前现场 / 让后续指令跳过（默认档无运行期判据能抓住 source 形状失效） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / CMake / 夹具的 **C2-5 SSE D 化源码守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - `protoDabiNeedsCpuReason` 的 SSE 门是 **closure-only 放行**（`closure` 放行；`!closure`
 *   保留原拒因 `SSE`）；`dabiUnsupportedReason` 继续委托；div / atomic / call / stop 的门不动；
 *   `protoDabiSkipCategory` 的 SSE 分类可保留（自然降 0，诊断归类不是放行判据）。
 * - `emitSse` 的 `movdqa/movaps + mem` 对齐分支：D closure 在 `br` 之前
 *   `materialize(kAllBits)` + `spillAllRegsToCanonical()`（当前 9 槽 / 当前 EFLAGS，⛔ 入口旧值），
 *   失败臂只走 C2-3 的 `emitProtoHaltExit(..., kLiftStopSseAlign)`（helper 按 SseAlign=true 提交
 *   `fault_commit`；`emitSse` 自身不直接发 `@lift_proto_stop` / `@lift_proto_fault_commit` /
 *   `@lift_stop` / `ret i32 -2`），成功臂 `put(ok)` 后 `invalidateRegs()` →
 *   `reloadAllRegsFromCanonical()` → `verifyProtoRepStoresCoverReload(..., "midblock")`
 *   （在搬移 / 后续 storeReg / 退出之前）；D 不 push `halt_labels_`。
 * - 非 D（U / 旧体）形状不变：`flushRegs()` + `sse_bad` → `@lift_stop(ptr %cpu, …)` +
 *   `stats_->used_lift_stop = true` + `ret i32 kLiftHalt`；对齐检查仍在，⛔ 不降级成 MOVUPS。
 * - XMM 状态经 `cpuGep(x87l::kXmm…)`（活 `X86.xmm`，`%cpu` prelude 由 `noteDabiCpuUse` 触发），
 *   ⛔ 不读 `HostCtx.state.x`（emit 源里没有 `state.x`）。
 * - D-only 完整 EFLAGS 活性把 SSE 站点视为读全部 6 位（`backScanBlock` + `emitBodies` 的
 *   `dabi_full_flag_observe_blocks` 同一条件），否则失败冷块写入口旧 flags / Poison。
 * - `protoHaltExitCommitsFault` 的 SseAlign 仍为 true、atomic 仍为 false（C2-3/C2-4 映射保留）。
 * - 夹具 / CMake / PE / roots / stub 注册（顶层无条件 CTest；缺 clang/node SKIP 77；PE 工具
 *   逐字节写，无 PE 签名字面量 / 无第二处节表解析）。
 * - ⛔ **不锁定 C2-7 intrinsic / C1b** 等未来门；本守卫只守 SSE 这一批。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义 + 生成 IR 形状由 `tests/proto_c2_sse_lifted.cpp`（合成 PE CTest
 * `proto-c2-sse-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const GEN = 'apps/emulator-lift/src/gen/lift_gen.cpp';
const CMAKE = ['apps/emulator-lift/CMakeLists.txt', 'apps/emulator-lift/tests/CMakeLists.txt'];
const ROOTS = 'apps/emulator-lift/tests/ir/roots_c2_sse.txt';
const FIXTURE = 'apps/emulator-lift/tests/proto_c2_sse_lifted.cpp';
const STUB = 'apps/emulator-lift/tests/ir/lift_c2_sse_stub.cpp';
const PE_TOOL = 'tools/make-c2-sse-pe.mjs';

const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const genSource = fs.readFileSync(new URL(GEN, ROOT), 'utf8');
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
const gen = stripComments(genSource);

test('SSE 门 closure-only 放行；!closure 保留原拒因；委托一致；div/atomic/call 门不动', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  assert.match(
    needsCpu,
    /if \(in\.op == Op::Sse\) return closure \? nullptr : "SSE";/,
    'C2-5：SSE 门必须 closure-only 放行、!closure 保留原拒因 `SSE`',
  );
  assert.doesNotMatch(
    needsCpu,
    /if \(in\.op == Op::Sse\) return "SSE";/,
    '不得保留无条件 SSE 拒因（单根半开 / 第二套门）',
  );
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.match(
    dUnsupported,
    /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 必须继续委托 protoDabiNeedsCpuReason(in, closure)',
  );
  assert.doesNotMatch(dUnsupported, /Op::Sse/, 'dabiUnsupportedReason 不得另开 SSE 第二套门');
  // 其它 C2 门不动。
  assert.match(needsCpu, /return closure \? nullptr : "div\/idiv #DE stop";/,
    'div/idiv 门（C2-3）不得被本批改动');
  assert.match(
    needsCpu,
    /if \(guestAtomicKindOf\(in, nullptr\)\) return closure \? nullptr : "guest atomic RMW \(C2 gate\)";/,
    'atomic 门（C2-4）不得被本批改动',
  );
  assert.match(
    needsCpu,
    /if \(in\.op == Op::Call\) \{\s*if \(!closure\) return "guest call \/ shim \/ host call";/,
    'call 门不得被本批改动',
  );
  // skip 分类可保留（诊断归类，自然降 0），不得成为第二套判据。
  assert.match(gen, /if \(has\("SSE"\)\) return "SSE";/,
    'protoDabiSkipCategory 的 SSE 分类可保留（诊断归类，不是放行判据）');
});

test('emitSse 的 D 对齐分支：当前 flags 物化 + spill → helper(SseAlign) → ok/invalidate/reload/midblock', () => {
  const sse = braceBody(code, 'void FnEmit::emitSse(const Insn& in) {');
  // 对齐检查仍在（⛔ 不降级成 MOVUPS）。
  assert.match(sse, /const bool aligned = \(in\.sse == SseOp::Movdqa \|\| in\.sse == SseOp::Movaps\);/,
    'movdqa/movaps 的对齐分类不得改（不降级 MOVUPS）');
  assert.match(sse, /if \(aligned && mop\.kind == OpKind::Mem\) \{/,
    '对齐分支仍必须只对 `aligned && mem` 触发');
  assert.match(sse, /const std::string bad = bin\("icmp ne", "i32", andv\(ea, 15u\), "0"\);/,
    '15 字节掩码的对齐判据不得删除');
  // D 分支前：materialize(kAllBits) 在 spill 之前、spill 在 br 之前。
  const iMat = sse.indexOf('materialize(kAllBits');
  const iSpill = sse.indexOf('spillAllRegsToCanonical()', iMat);
  const iBr = sse.indexOf('add("br i1 " + bad', iSpill);
  assert.ok(iMat !== -1 && iSpill !== -1 && iBr !== -1,
    'D SSE 分支前必须 materialize(kAllBits) + spillAllRegsToCanonical() + br');
  assert.ok(iMat < iSpill && iSpill < iBr,
    '顺序必须是 flags 物化 → 9 槽 spill → br（当前 EFLAGS/9 槽 + GEP 由父块支配）');
  assert.match(sse, /if \(dabi_closure_\) \{\s*materialize\(kAllBits[^;]*;\s*spillAllRegsToCanonical\(\);\s*\} else \{\s*flushRegs\(\);/,
    'D closure 才 spill；非 D 仍 flushRegs()（U / 旧体形状不变）');
  // 失败臂：D 只经 C2-3 helper（kLiftStopSseAlign），emitSse 不直接发 proto_stop / fault_commit。
  assert.match(
    sse,
    /emitProtoHaltExit\("sse_bad_" \+ id, in\.ea,\s*static_cast<std::uint32_t>\(::kLiftStopSseAlign\)\);/,
    'D 失败臂必须 emitProtoHaltExit("sse_bad_"…, in.ea, kLiftStopSseAlign)',
  );
  assert.doesNotMatch(sse, /@lift_proto_stop\(|@lift_proto_fault_commit/,
    'emitSse 不得直接发 proto_stop / fault_commit（只经 emitProtoHaltExit）');
  assert.doesNotMatch(sse, /halt_labels_\.push_back|halt_labels_/,
    'D 对齐失败臂不 push halt_labels_（也不得用 clear 掩盖）');
  const iHalt = sse.indexOf('emitProtoHaltExit("sse_bad_"');
  const iOk = sse.indexOf('put(ok + ":\\n");', iHalt);
  const iInv = sse.indexOf('invalidateRegs();', iOk);
  const iReload = sse.indexOf('reloadAllRegsFromCanonical()', iInv);
  const iVerify = sse.indexOf('verifyProtoRepStoresCoverReload(', iReload);
  assert.ok(iHalt !== -1 && iOk !== -1 && iInv !== -1 && iReload !== -1 && iVerify !== -1,
    '缺少 helper → ok → invalidate → reload → verify 的顺序');
  assert.ok(iHalt < iOk && iOk < iInv && iInv < iReload && iReload < iVerify,
    '顺序必须是 halt 冷块 → put(ok) → invalidate → reload → verify');
  assert.match(
    sse,
    /verifyProtoRepStoresCoverReload\(in\.ea, spill_begin, spill_end, reload_begin,\s*reload_end, "midblock"\)/,
    '成功臂必须用 "midblock" 做同形 IR 检查（spill store ⊇ reload load）',
  );
  // 成功臂的 reload 必须在 SSE 搬移 / 后续 storeReg / 出口之前（由 put(ok) 后立即 invalidate 保证）。
  const iMove = sse.indexOf('if (dst.kind == OpKind::Xmm)', iVerify);
  assert.ok(iMove === -1 || iVerify < iMove,
    'D 合并点 reload/verify 必须在搬移之前（reload 早于后续使用）');
});

test('U / 旧体 SSE 非对齐形状未改：flushRegs + U @lift_stop + used_lift_stop + ret i32 kLiftHalt', () => {
  const sse = braceBody(code, 'void FnEmit::emitSse(const Insn& in) {');
  assert.match(
    sse,
    /else \{\s*put\("sse_bad_" \+ id \+ ":\\n"\);\s*add\("call void @lift_stop\(ptr %cpu, i32 " \+ i32c\(in\.ea\) \+ ", i32 " \+\s*std::to_string\(::kLiftStopSseAlign\) \+ "\)"\);\s*stats_->used_lift_stop = true;\s*add\("ret i32 " \+ i32c\(::kLiftHalt\)\);/,
    'U / 旧体的 `sse_bad` 必须保持 @lift_stop(ptr %cpu) + used_lift_stop + ret i32 kLiftHalt',
  );
  assert.match(sse, /else \{\s*invalidateRegs\(\);\s*\}/,
    '非 D 成功臂仍是 invalidateRegs()（不加 spill/reload）');
  // U 路径没有 spill / reload / helper；全函数里 U 的 @lift_stop 只出现一次。
  assert.equal((sse.match(/@lift_stop\(ptr %cpu/g) ?? []).length, 1,
    'emitSse 里 U 形状的 @lift_stop(ptr %cpu) 只允许一处');
  assert.equal((sse.match(/stats_->used_lift_stop = true/g) ?? []).length, 1,
    'emitSse 里 used_lift_stop 只允许 U 路径置位一次');
});

test('D-only full-flag 活性覆盖 SSE；XMM 经 %cpu/cpuGep（不读 HostCtx.state.x）', () => {
  assert.match(
    code,
    /full_flag_observe[^\n]*Op::Div[^\n]*Op::Idiv[^\n]*guestAtomicKindOf\(in, nullptr\)[^\n]*Op::Sse[^\n]*r = kAllBits;/,
    'D flags 活性必须把 SSE 站点也视为读全部 6 位（失败冷块 EFLAGS 当前值）',
  );
  assert.match(
    code,
    /if \([\s\S]{0,80}Op::Div[\s\S]{0,80}Op::Idiv[\s\S]{0,80}guestAtomicKindOf\(in, nullptr\)[\s\S]{0,80}\{[\s\S]{0,200}dabi_full_flag_observe_blocks\.insert/,
    'emitBodies 的 D full-flag 观察块集合必须覆盖含 SSE 的块',
  );
  assert.match(code, /guestAtomicKindOf\(in, nullptr\) \|\| in\.op == Op::Sse\) \{[\s\S]{0,120}dabi_full_flag_observe_blocks\.insert/,
    'D full-flag 观察块条件必须含 SSE 并插入观察块集合');
  const vecLoad = braceBody(code, 'std::string FnEmit::vecLoad(const Operand& op, int* bytes) {');
  const vecStore = braceBody(code, 'void FnEmit::vecStore(const Operand& op, const std::string& v, int bytes) {');
  assert.match(vecLoad, /cpuGep\(x87l::kXmm \+ x87l::kXmmStride/,
    'vecLoad 的 XMM 读必须经 cpuGep(活 X86.xmm)（%cpu）');
  assert.match(vecStore, /cpuGep\(x87l::kXmm \+ x87l::kXmmStride/,
    'vecStore 的 XMM 写必须经 cpuGep(活 X86.xmm)（%cpu）');
  const sse = braceBody(code, 'void FnEmit::emitSse(const Insn& in) {');
  assert.match(sse, /cpuGep\(x87l::kXmm \+ x87l::kXmmStride/,
    'movsd 的 XMM 读写必须经 cpuGep(活 X86.xmm)');
  // ⛔ 不读陈旧 HostCtx.state.x。
  assert.doesNotMatch(code, /HostCtx[^\n]*\.x\b|state\.x\b|->state\.x/,
    'emit 源不得读取 HostCtx.state.x（陈旧 canonical）；XMM 只能经 %cpu 的 X86.xmm');
});

test('helper fault_commit 映射保留：SseAlign 真 fault / atomic 不提交；D 无 halt_labels_ 残留断言', () => {
  const fn = braceBody(code, 'static bool protoHaltExitCommitsFault(std::uint32_t kind) {');
  const trueAt = fn.indexOf('return true;');
  const falseAt = fn.indexOf('return false;');
  assert.ok(trueAt > 0 && falseAt > trueAt, '需要显式 true/false 两支');
  assert.match(fn.slice(0, trueAt), /case ::kLiftStopSseAlign:/,
    'SseAlign 必须提交 fault_state（C2-3 映射保留）');
  assert.match(fn.slice(trueAt, falseAt), /case ::kLiftStopAtomic:/,
    'atomic 必须显式落在不提交一支（C2-4 映射保留）');
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.match(run, /if \(!halt_labels_\.empty\(\)\)[\s\S]{0,160}unexpected halt site after block emission/,
    'run() 的 D 体 halt 残留断言必须保留');
  assert.doesNotMatch(code, /halt_labels_\.clear\(\)/, '⛔ 不得用 clear() 静默清掉 halt_labels_');
});

test('夹具/CMake/PE/roots/stub 注册（顶层无条件 CTest；缺 clang/node SKIP 77）', () => {
  assert.match(cmakeSource, /add_executable\(lift-proto-c2-sse-lifted/, 'CMake 必须有 C2-5 夹具 target');
  assert.match(
    cmakeSource,
    /add_test\(NAME proto-c2-sse-lifted COMMAND lift-proto-c2-sse-lifted\)/,
    'CMake 必须有顶层 CTest proto-c2-sse-lifted',
  );
  assert.match(cmakeSource, /--proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400/,
    'CMake --proto-dabi 必须列 5 个 root（>1 ⇒ closure）');
  assert.match(cmakeSource, /LIFT_C2_SSE_LL=/, '夹具编译期必须注入生成 IR 路径（IR 形状断言）');
  assert.match(cmakeSource, /lift_c2_sse_stub\.cpp/, '缺工具链时必须链 stub');
  for (const ea of ['0x401000', '0x401100', '0x401200', '0x401300', '0x401400']) {
    assert.match(rootsSource, new RegExp(`^${ea}$`, 'm'), `roots 文件必须含 ${ea}`);
  }
  assert.match(fixtureSource, /LIFT_SKIP\("synthetic PE C2-5 SSE fixture not generated/,
    '缺工具链必须 SKIP(77)');
  assert.match(fixtureSource, /fault_state_store/, '夹具必须断言 fault_state_store 的口径');
  assert.match(fixtureSource, /@lift_proto_stop\(ptr %host/, '夹具必须做生成 IR 的 proto_stop 形状断言');
  assert.match(fixtureSource, /@lift_proto_fault_commit/, '夹具必须断言 SSE 对齐冷块有 fault_commit');
  assert.match(fixtureSource, /@lift_stop\(ptr %cpu/, '夹具必须断言 D 体没有 U 的 lift_stop(ptr %cpu)');
  assert.match(fixtureSource, /ret i32 -2/, '夹具必须断言 D 体没有 ret i32 -2');
  assert.match(fixtureSource, /i32 8\)/, '夹具必须断言 kLiftStopSseAlign=8');
  assert.match(fixtureSource, /mov edi, ebp|kSentinelEdi/, '夹具必须覆盖 post-SSE guest 指令 / 哨兵');
  assert.match(fixtureSource, /state\.x/, '夹具必须区分 stale HostCtx.state.x 与活 X86.xmm');
  assert.match(fixtureSource, /cpu\.xmm/, '夹具必须断言活 X86.xmm');
  for (const ea of ['0x401000', '0x401100', '0x401200', '0x401300', '0x401400']) {
    assert.match(stubSource, new RegExp(`g_${ea.slice(2)}`), `stub 必须提供 g_${ea.slice(2)}`);
  }
  assert.match(peTool, /make-c2-sse-pe\.mjs/, 'PE 工具必须自报名字');
  assert.match(peTool, /writeUInt32LE/);
  assert.doesNotMatch(peTool, /'PE\\0\\0'/, 'PE 工具不得出现 PE 签名字面量（ledger.test.mjs 守卫）');
  assert.doesNotMatch(peTool, /readUInt32LE\(0x3c\)/, 'PE 工具不得出现第二处 PE 节表解析');
});
