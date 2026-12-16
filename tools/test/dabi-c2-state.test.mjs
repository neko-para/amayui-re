/** @env pure @kind gate @why C2-1 若把 Packed / 段寄存器操作数的 D 门加回来，或把 D 状态访问退回 `HostCtx.state` 的陈旧 canonical（不读活 `X86`），会静默退回 U 旧体 / 读错段选择子与 XMM/MMX 状态；这类源码形状失效在默认档没有运行期判据能抓住（boot-240 走旧 U 体也照样绿） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / `lift_gen.cpp` 的 **C2-1 D 状态访问去门源码守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - `protoDabiNeedsCpuReason` 不再把 `Op::Packed` 拒成 `"MMX/SSE packed"`（全 emit 源不得再出现该拒因字符串），
 *   `lift_gen.cpp` 的 `--proto-dabi-skip-unsupported` help 不再把 `Packed` 列为 selected-but-unsupported 例子。
 * - `dabiUnsupportedReason` 不再有 `RegClass::Seg` 段寄存器操作数门 / `"segment register access is out of scope"`
 *   文案（`run()` 里也不得重新拒）；它仍把形状判定委托给 `protoDabiNeedsCpuReason`；1/2/4 字节内存大小门
 *   留在 `unsupportedReasonOf`（该门由 `dabi-fsgs.test.mjs` 逐条断言，这里不重复造第二套）。
 * - 共享 prelude 仍是 **x87 已落的同一套**：唯一 flag `dabi_cpu_needed_` + `noteDabiCpuUse()` +
 *   `finalizeProtoV1` 按需从 `offsetof(HostCtx, cpu)` 派生一个 `%cpu`（⛔ 第二套 flag / prelude）；
 *   段寄存器读/写仍走 `cpuGep`（因此置位），packed 经 `vecLoad`/`vecStore` → `cpuGep` 读/写活 `X86`
 *   （⛔ `%host` / `HostCtx.state.x` / `HostCtx.state.f`）。
 * - ⛔ 本守卫**不锁定** SSE / div / atomic / shift / cmpxchg 等其它 C2 批次的未来门。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义由 `tests/proto_c2_state_lifted.cpp`（合成 PE CTest `proto-c2-state-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const GEN = 'apps/emulator-lift/src/gen/lift_gen.cpp';
const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const genSource = fs.readFileSync(new URL(GEN, ROOT), 'utf8');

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

test('Packed D 门已删（protoDabiNeedsCpuReason 不再拒 Op::Packed），无第二处门', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  assert.doesNotMatch(needsCpu, /Op::Packed/, 'protoDabiNeedsCpuReason 不得再按 Op::Packed 拒');
  assert.doesNotMatch(needsCpu, /MMX\/SSE packed/, 'protoDabiNeedsCpuReason 不得再有 Packed 拒因');
  // 全局：不得留下第二套 `"MMX/SSE packed"` 拒因（含 run() / dabiUnsupportedReason / 其它分支）。
  assert.doesNotMatch(
    code,
    /return\s+"MMX\/SSE packed"/,
    'emit 源不得再有 "MMX/SSE packed" 拒因字符串（第二套门）',
  );
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.doesNotMatch(run, /MMX\/SSE packed|Op::Packed/, 'run() 不得重新拒 Packed');

  // CLI help：selected-but-unsupported 的例子不再列 Packed（SSE 仍归 C2-5）。
  const helpAt = gen.indexOf('--proto-dabi-skip-unsupported  P3.5');
  assert.notEqual(helpAt, -1, 'lift_gen.cpp 里找不到 --proto-dabi-skip-unsupported 的 help 文案');
  const help = gen.slice(helpAt, helpAt + 400);
  assert.doesNotMatch(help, /Packed/, 'CLI help 不得再把 Packed 列为 selected-but-unsupported 的例子');
});

test('段寄存器操作数 D 门已删（dabiUnsupportedReason 不再拒 RegClass::Seg），仍委托、无第二套门', () => {
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.doesNotMatch(
    dUnsupported,
    /RegClass::Seg/,
    'dabiUnsupportedReason 不得再保留 RegClass::Seg 段寄存器操作数门',
  );
  assert.doesNotMatch(
    dUnsupported,
    /segment register access is out of scope/,
    'dabiUnsupportedReason 不得再保留段寄存器拒绝文案',
  );
  assert.match(
    dUnsupported,
    /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 仍应把其余形状交给 protoDabiNeedsCpuReason',
  );
  // 全局：段寄存器拒因字符串不得留在 emit 源里（第二套门）；run() 里也不得重新检查 RegClass::Seg。
  assert.doesNotMatch(
    code,
    /return\s+"segment register access is out of scope"/,
    'emit 源不得再有 segment register 拒因字符串（第二套门）',
  );
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.doesNotMatch(run, /RegClass::Seg/, 'run() 不得重新拒段寄存器操作数');
});

test('共享 prelude 仍是 x87 同一 flag/offsetof 路径；段读写与 packed 经 cpuGep 读/写活 X86', () => {
  // 唯一 flag + 唯一 prelude（与 dabi-x87.test.mjs 同一事实，不另造第二套）。
  assert.match(code, /bool dabi_cpu_needed_ = false;/, 'FnEmit 必须有共享的 dabi_cpu_needed_ flag');
  assert.match(
    code,
    /void noteDabiCpuUse\(\) \{[\s\S]*?dabi_cpu_needed_ = true;[\s\S]*?\}/,
    'flag 置位必须走共享 helper（按 dabi_ 门控）',
  );
  const fin = braceBody(code, 'void FnEmit::finalizeProtoV1() {');
  const preStart = fin.indexOf('std::string pre;');
  assert.notEqual(preStart, -1, 'finalizeProtoV1 里找不到 prelude 构造段');
  const preEnd = fin.indexOf('body_.replace(at,', preStart);
  assert.notEqual(preEnd, -1, 'finalizeProtoV1 里找不到 marker 替换');
  const pre = fin.slice(preStart, preEnd);
  assert.match(pre, /if \(dabi_cpu_needed_\)/, 'prelude 必须按 dabi_cpu_needed_ 按需派生');
  assert.match(
    pre,
    /offsetof\(lift::proto::HostCtx, cpu\)/,
    'D prelude 必须用 offsetof(lift::proto::HostCtx, cpu) 作 HostCtx.cpu 的偏移来源（⛔ 裸 272）',
  );
  assert.equal((pre.match(/%cpu = load ptr, ptr /g) ?? []).length, 1, 'D prelude 必须只 load 一次 %cpu');
  assert.doesNotMatch(pre, /\b272\b/, 'D prelude 不得裸写 272');

  // 段寄存器读/写走 cpuGep（→ noteDabiCpuUse 置位），不是 %host / HostCtx.state.s。
  const cpuGep = braceBody(code, 'std::string FnEmit::cpuGep(std::uint64_t off) {');
  assert.match(cpuGep, /noteDabiCpuUse\(\);/, 'cpuGep 必须置位共享 flag');
  const readReg = braceBody(code, 'std::string FnEmit::readRegValue(Reg reg) {');
  assert.match(
    readReg,
    /if \(spec\.cls == RegClass::Seg\) \{[\s\S]*?cpuGep\(/,
    'readRegValue 的段分支必须仍走 cpuGep（读活 X86.seg）',
  );
  const writeReg = braceBody(code, 'void FnEmit::writeRegValue(Reg reg, const std::string& v) {');
  assert.match(
    writeReg,
    /if \(spec\.cls == RegClass::Seg\) \{[\s\S]*?cpuGep\(/,
    'writeRegValue 的段分支必须仍走 cpuGep（写活 X86.seg）',
  );

  // packed：emitPacked 经 vecLoad/vecStore → cpuGep 读/写活 X86（⛔ HostCtx.state 的陈旧 x / f）。
  const packed = braceBody(code, 'void FnEmit::emitPacked(const Insn& in) {');
  assert.match(packed, /vecLoad\(/, 'emitPacked 必须经 vecLoad 读状态');
  assert.match(packed, /vecStore\(/, 'emitPacked 必须经 vecStore 写状态');
  const vecLoad = braceBody(code, 'std::string FnEmit::vecLoad(const Operand& op, int* bytes) {');
  const vecStore = braceBody(
    code,
    'void FnEmit::vecStore(const Operand& op, const std::string& v, int bytes) {',
  );
  assert.match(vecLoad, /cpuGep\(/, 'vecLoad 必须经 cpuGep 读活 X86（XMM / MMX）');
  assert.match(vecStore, /cpuGep\(/, 'vecStore 必须经 cpuGep 写活 X86（XMM / MMX）');
  assert.doesNotMatch(vecLoad, /%host|HostCtx|state\.x|state\.f/, 'vecLoad 不得读 HostCtx / HostCtx.state');
  assert.doesNotMatch(vecStore, /%host|HostCtx|state\.x|state\.f/, 'vecStore 不得读 HostCtx / HostCtx.state');
});
