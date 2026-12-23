/** @env pure @kind gate @why C2-4 若把 atomic 门改回无条件拒 / 全放行（单根半开）、在 D 体加了第二套 atomic 分类器、失败臂不走 `emitProtoHaltExit(kLiftStopAtomic)` / 错调 `fault_commit`、把 gate 放到 RMW 之后、D 重新 push `halt_labels_`、或丢掉 D full-flag 物化与 U 形状，会静默停在 RMW 之后 / 写错当前 EFLAGS / 让 winmm 第二上下文按单线程语义执行（默认档无运行期判据能抓住 source 形状失效） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / `core/guest_atomic.h` / CMake / 夹具的
 * **C2-4 atomic RMW D 化源码守卫**（纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - `protoDabiNeedsCpuReason` 的 atomic RMW 门是 **closure-only 放行**（`closure` 放行；
 *   `!closure` 保留原拒因 `guest atomic RMW (C2 gate)`）；`dabiUnsupportedReason` 委托一致；
 *   `protoDabiSkipCategory` 可保留 atomic 分类（自然降 0）。
 * - **唯一分类器**仍是 `core/guest_atomic.h` 的 `guestAtomicKindOf`（`in.lock` 表 + `xchg [mem]`）；
 *   emit 源不按 `Op::Xchg` / `Op::Xadd` / `Op::Cmpxchg` 另开小门；`emitAtomicGate` 只定义一处、
 *   `emitInsn` 只在 RMW 分派**之前**调用一次（C2-4 D gate 只有一处）。
 * - `emitAtomicGate`：读 `HostCtx.cpu → X86` 的两个 host-only bool（`cpuGep(kGuestThreadIsMain/
 *   kAudioFeeder)`）；D closure 分支前 `materialize(kAllBits)`（当前 lazy flags，⛔ 入口旧值）；
 *   失败臂走 C2-3 的 inline `emitProtoHaltExit(..., kLiftStopAtomic)`（D **不** push
 *   `halt_labels_`、不直接发 `@lift_proto_stop` / `@lift_proto_fault_commit`、无
 *   `@lift_stop(ptr %cpu)` / `ret i32 -2`）；成功臂 `put(ok_label)` 后继续既有 RMW。
 * - U / 旧体形状不变：`main || feeder`（`or i8`）、`icmp eq i8 …, 0`、`ag_ok_*` / `ag_halt_*` 与
 *   `halt_labels_.push_back` 仍在（`lift-atomic-inline` 的 IR 断言 / mutation `from` 行依赖）。
 * - D-only 完整 EFLAGS 活性：`backScanBlock` 把原子站点视为读全部 6 位，`emitBodies` 的
 *   `dabi_full_flag_observe_blocks` 也覆盖含 atomic 的 D 块。
 * - `protoHaltExitCommitsFault` 的 atomic 分支仍为 false（不提交 `fault_state`）。
 * - 夹具/CMake/PE/roots/stub 注册（顶层无条件 CTest；缺 clang/node SKIP 77；PE 工具逐字节写、
 *   无 PE 签名字面量 / 无第二处节表解析）；夹具覆盖 main 放行 / feeder 豁免 / 非主非 feeder
 *   在 RMW 之前 halt / 当前 9 槽（含 lazy flags）/ 无 RMW 副作用 / `fault_state_store` 不增。
 * - ⛔ 不锁定 C2-7 intrinsic / C1b。**C2-5 已交接**：SSE 已追加到同一条 D full-flag
 *   观察条件；本守卫 test 4 的两条条件已同步锁定 `Op::Sse`（追加 op 仍允许）；
 *   C2-3 guard 的 `kLiftStopSseAlign` true 由 C2-5 维护（仍 true）。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义 + 生成 IR 形状由 `tests/proto_c2_atomic_lifted.cpp`（合成 PE CTest
 * `proto-c2-atomic-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const GEN = 'apps/emulator-lift/src/gen/lift_gen.cpp';
const ATOMIC = 'apps/emulator-lift/src/core/guest_atomic.h';
const CMAKE = ['apps/emulator-lift/CMakeLists.txt', 'apps/emulator-lift/tests/CMakeLists.txt'];
const ROOTS = 'apps/emulator-lift/tests/ir/roots_c2_atomic.txt';
const FIXTURE = 'apps/emulator-lift/tests/proto_c2_atomic_lifted.cpp';
const STUB = 'apps/emulator-lift/tests/ir/lift_c2_atomic_stub.cpp';
const PE_TOOL = 'tools/make-c2-atomic-pe.mjs';

const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const genSource = fs.readFileSync(new URL(GEN, ROOT), 'utf8');
const atomicSource = fs.readFileSync(new URL(ATOMIC, ROOT), 'utf8');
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
const atomic = stripComments(atomicSource);

test('atomic 门 closure-only 放行；!closure 保留原拒因；委托一致；分类器仍是唯一一份', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  assert.match(
    needsCpu,
    /if \(guestAtomicKindOf\(in, nullptr\)\) return closure \? nullptr : "guest atomic RMW \(C2 gate\)";/,
    'C2-4：atomic 门必须 closure-only 放行、!closure 保留原拒因',
  );
  assert.doesNotMatch(
    needsCpu,
    /if \(guestAtomicKindOf\(in, nullptr\)\) return "guest atomic RMW \(C2 gate\)";/,
    '不得保留无条件 atomic 拒因（单根半开 / 第二套门）',
  );
  assert.doesNotMatch(needsCpu, /Op::Xchg|Op::Xadd|Op::Cmpxchg/,
    'protoDabiNeedsCpuReason 不得按 op 另开 atomic 小门（分类器只有 guestAtomicKindOf）');
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.match(
    dUnsupported,
    /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 必须继续委托 protoDabiNeedsCpuReason(in, closure)',
  );
  assert.doesNotMatch(dUnsupported, /Op::Cmpxchg|Op::Xadd|Op::Xchg/,
    'dabiUnsupportedReason 不得按 op 另开 atomic 小门');
  // 唯一分类器仍在 guest_atomic.h；不带任何 D closure 判据。
  const atomicKind = braceBody(atomic, 'inline bool guestAtomicKindOf(const Insn& in, GuestAtomicKind* out) {');
  assert.match(atomicKind, /if \(in\.lock\)/, 'guest_atomic.h 仍按 in.lock 判原子');
  assert.match(atomicKind, /case Op::Cmpxchg:/, 'lock cmpxchg 仍由唯一分类器接住');
  assert.match(atomicKind, /in\.op == Op::Xchg &&[\s\S]{0,120}OpKind::Mem/,
    'xchg 内存形仍由唯一分类器按隐式 lock 接住');
  assert.doesNotMatch(atomic, /dabi|protoDabi|closure|kLiftStop/i,
    'guest_atomic.h 不得掺 D closure / 停机 kind 判据（分类器只有一份）');
  // skip 分类可保留 atomic（自然降 0），但不得成为第二套判据。
  assert.match(gen, /if \(has\("atomic RMW"\)\) return "guest atomic RMW \(C2 gate\)";/,
    'protoDabiSkipCategory 的 atomic 分类可保留（诊断归类，不是放行判据）');
});

test('emitInsn 在 RMW 之前只调用一次 emitAtomicGate（C2-4 D gate 只有一处）', () => {
  const emitInsn = braceBody(code, 'void FnEmit::emitInsn(const Insn& in) {');
  const iCall = emitInsn.indexOf('if (guestAtomicKindOf(in, nullptr)) emitAtomicGate(in);');
  const iSwitch = emitInsn.indexOf('switch (in.op)');
  assert.notEqual(iCall, -1, 'emitInsn 必须在入口用唯一分类器调用 emitAtomicGate');
  assert.notEqual(iSwitch, -1, '找不到 emitInsn 的 RMW/指令分派 switch');
  assert.ok(iCall < iSwitch, 'atomic gate 必须在 RMW / 指令分派之前（emitInsn 开头）');
  assert.equal(
    (code.match(/void FnEmit::emitAtomicGate\(const Insn& in\)/g) ?? []).length,
    1,
    'emitAtomicGate 必须恰好一份定义',
  );
  assert.equal(
    (emitInsn.match(/emitAtomicGate\(in\)/g) ?? []).length,
    1,
    'emitInsn 只允许一处 emitAtomicGate 调用',
  );
});

test('D atomic gate：%cpu bool 读取、当前 flags 物化、失败走 emitProtoHaltExit(kLiftStopAtomic)、D 不 push', () => {
  const gate = braceBody(code, 'void FnEmit::emitAtomicGate(const Insn& in) {');
  // 两个 host-only bool 必须经 cpuGep 读活 X86（%host → HostCtx.cpu → X86 的局部 %cpu）。
  assert.match(gate, /load i8, ptr " \+ cpuGep\(x87l::kGuestThreadIsMain\) \+ ", align 1"/,
    'gate 必须读活 X86.guest_thread_is_main');
  assert.match(gate, /load i8, ptr " \+ cpuGep\(x87l::kAudioFeeder\) \+ ", align 1"/,
    'gate 必须读活 X86.audio_feeder');
  // D 分支前物化当前 lazy flags（⛔ 入口旧值）。
  assert.match(
    gate,
    /if \(dabi_closure_\) \{[\s\S]{0,400}materialize\(kAllBits/,
    'D closure 必须在 branch 之前 materialize(kAllBits)（当前 EFLAGS）',
  );
  const iMat = gate.indexOf('materialize(kAllBits');
  const iBr = gate.indexOf('add("br i1 " + bad');
  assert.ok(iMat !== -1 && iBr !== -1 && iMat < iBr, 'flags 物化必须在 gate 分支之前');
  // 冷块在 branch 后：`%st` GEP / 寄存器是块内缓存 ⇒ 分支前必须 spill 9 槽（当前值），
  // 否则冷块里新建的 GEP 被正常臂使用（不支配 ⇒ opt -passes=verify 红）。
  const iSpill = gate.indexOf('spillAllRegsToCanonical()', iMat);
  assert.ok(iSpill !== -1 && iSpill < iBr,
    'D atomic gate 必须在 branch 之前 spillAllRegsToCanonical()（当前 9 槽 + GEP 支配）');
  // 失败臂走 C2-3 helper（kLiftStopAtomic）；helper 之前不得发 U 的 stop / fault_commit。
  assert.match(
    gate,
    /if \(dabi_closure_\) \{[\s\S]{0,700}emitProtoHaltExit\(halt_label, in\.ea, static_cast<std::uint32_t>\(::kLiftStopAtomic\)\);[\s\S]{0,200}put\(ok_label/,
    'D 失败臂必须 emitProtoHaltExit(..., kLiftStopAtomic)，随后 put(ok_label) 继续 RMW',
  );
  assert.doesNotMatch(gate, /@lift_stop\(|@lift_proto_stop\(|@lift_proto_fault_commit/,
    'emitAtomicGate 不得直接发 U stop / proto_stop / fault_commit（只经 emitProtoHaltExit）');
  assert.doesNotMatch(gate, /ret i32 -2/, 'D atomic gate 不得发 U 的 ret i32 -2');
  // D 不 push halt_labels_：push 在 else（U / 旧体）分支里。
  assert.match(
    gate,
    /else \{[\s\S]{0,200}put\(ok_label \+ ":\\n"\);[\s\S]{0,200}halt_labels_\.push_back\(HaltSite\{halt_label, in\.ea, static_cast<std::uint32_t>\(::kLiftStopAtomic\)\}\);/,
    'halt_labels_ 只在 !dabi_closure_ 的 U 路径 push（D 不 push）',
  );
  // U / 旧体形状不变（lift-atomic-inline 的 IR 断言 / mutation from 行依赖）。
  assert.match(gate, /add\(either \+ " = or i8 " \+ main8 \+ ", " \+ feeder8\);/,
    'U 形状（or i8）不得改');
  assert.match(gate, /add\(bad \+ " = icmp eq i8 " \+ either \+ ", 0"\);/,
    'U 形状（icmp eq i8 …, 0）不得改');
  assert.match(gate, /add\("; atomic @ " \+ hexEa\(in\.ea\)/, 'U 站点注释不得改');
});

test('D-only full-flag 观察覆盖 atomic；atomic 冷块不提交 fault_commit', () => {
  assert.match(
    code,
    /full_flag_observe[^\n]*Op::Div[^\n]*Op::Idiv[^\n]*guestAtomicKindOf\(in, nullptr\)[^\n]*Op::Sse[^\n]*r = kAllBits;/,
    'D flags 活性必须把 atomic（以及 C2-5 SSE）站点视为读全部 6 位（冷块 EFLAGS 当前值）',
  );
  assert.match(
    code,
    /if \([\s\S]{0,80}Op::Div[\s\S]{0,80}Op::Idiv[\s\S]{0,80}guestAtomicKindOf\(in, nullptr\)[\s\S]{0,80}Op::Sse[\s\S]{0,80}\{[\s\S]{0,200}dabi_full_flag_observe_blocks\.insert/,
    'emitBodies 的 D full-flag 观察块集合必须覆盖含 atomic（以及 C2-5 SSE）的块',
  );
  const fn = braceBody(code, 'static bool protoHaltExitCommitsFault(std::uint32_t kind) {');
  const trueAt = fn.indexOf('return true;');
  const falseAt = fn.indexOf('return false;');
  assert.ok(trueAt > 0 && falseAt > trueAt, '需要显式 true/false 两支');
  assert.doesNotMatch(fn.slice(0, trueAt), /kLiftStopAtomic/,
    'atomic 不得提交 fault_state（C2-4 保持 C2-3 映射）');
  assert.match(fn.slice(trueAt, falseAt), /case ::kLiftStopAtomic:/,
    'atomic 必须显式落在不提交一支');
  const helper = braceBody(
    code,
    'void FnEmit::emitProtoHaltExit(const std::string& label, std::uint32_t ea, std::uint32_t kind) {',
  );
  assert.match(helper, /if \(protoHaltExitCommitsFault\(kind\)\)[\s\S]{0,80}@lift_proto_fault_commit\(ptr %host\)/,
    'helper 必须按 kind 决定是否发 fault_commit');
  // C2-3 的 D no-halt_labels/helper 断言不删（在 c2-halt 守卫里），这里只确认 run() 断言仍在。
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.match(run, /if \(!halt_labels_\.empty\(\)\)[\s\S]{0,160}unexpected halt site after block emission/,
    'run() 的 D 体 halt 残留断言必须保留（⛔ 不 clear halt_labels_）');
  assert.doesNotMatch(code, /halt_labels_\.clear\(\)/, '⛔ 不得用 clear() 静默清掉 halt_labels_');
});

test('夹具/CMake/PE/roots/stub 注册（顶层无条件 CTest；缺 clang/node SKIP 77）', () => {
  assert.match(cmakeSource, /add_executable\(lift-proto-c2-atomic-lifted/, 'CMake 必须有 C2-4 夹具 target');
  assert.match(
    cmakeSource,
    /add_test\(NAME proto-c2-atomic-lifted COMMAND lift-proto-c2-atomic-lifted\)/,
    'CMake 必须有顶层 CTest proto-c2-atomic-lifted',
  );
  assert.match(cmakeSource, /--proto-dabi 0x401000,0x401100,0x401200,0x401300/,
    'CMake --proto-dabi 必须列 4 个 root（>1 ⇒ closure）');
  assert.match(cmakeSource, /LIFT_C2_ATOMIC_LL=/, '夹具编译期必须注入生成 IR 路径（IR 形状断言）');
  assert.match(cmakeSource, /lift_c2_atomic_stub\.cpp/, '缺工具链时必须链 stub');
  for (const ea of ['0x401000', '0x401100', '0x401200', '0x401300']) {
    assert.match(rootsSource, new RegExp(`^${ea}$`, 'm'), `roots 文件必须含 ${ea}`);
  }
  assert.match(fixtureSource, /LIFT_SKIP\("synthetic PE C2-4 atomic fixture not generated/,
    '缺工具链必须 SKIP(77)');
  // 运行期夹具覆盖面：RMW 前 halt / 当前状态 / 无副作用 / 不提交 fault_state / bool 设置。
  assert.match(fixtureSource, /guest_thread_is_main/, '夹具必须设置 / 覆盖 guest_thread_is_main');
  assert.match(fixtureSource, /audio_feeder/, '夹具必须设置 / 覆盖 audio_feeder');
  assert.match(fixtureSource, /fault_state_store/, '夹具必须断言 fault_state_store 不增');
  assert.match(fixtureSource, /@lift_proto_stop\(ptr %host/, '夹具必须做生成 IR 的 proto_stop 形状断言');
  assert.match(fixtureSource, /@lift_proto_fault_commit/, '夹具必须断言 atomic 冷块无 fault_commit');
  assert.match(fixtureSource, /ret i32 -2/, '夹具必须断言 D 体没有 ret i32 -2');
  assert.match(fixtureSource, /i32 9\)/, '夹具必须断言 kLiftStopAtomic=9');
  assert.match(fixtureSource, /mov edi, ebp|kSentinelEdi/, '夹具必须覆盖 post-atomic guest 指令 / 哨兵');
  for (const ea of ['0x401000', '0x401100', '0x401200', '0x401300']) {
    assert.match(stubSource, new RegExp(`g_${ea.slice(2)}`), `stub 必须提供 g_${ea.slice(2)}`);
  }
  assert.match(peTool, /make-c2-atomic-pe\.mjs/, 'PE 工具必须自报名字');
  assert.match(peTool, /writeUInt32LE/);
  assert.doesNotMatch(peTool, /'PE\\0\\0'/, 'PE 工具不得出现 PE 签名字面量（ledger.test.mjs 守卫）');
});
