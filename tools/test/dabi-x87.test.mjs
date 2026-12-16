/** @env pure @kind gate @why D 体 x87 若回退成“生成期拒绝”（opIsX87 → "x87"）或 D 入口不按需从 offsetof(HostCtx,cpu) 派生局部 %cpu，先前 170 个闭包 x87 root 会静默退回 U 旧体 / 读错状态基址（HostCtx.state.f 陈旧 canonical 而不是活 X86.fpu）；note_write 的 D 体（emitString / storeMemAt）若漏置共享 flag 则生成引用未定义 %cpu 的 IR；这类失效在默认档没有运行期语义判据能抓住（boot-240 走旧 U 体也照样绿） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / `lift_gen.cpp` 的 **D-ABI x87 源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - `protoDabiNeedsCpuReason` 不再把 x87 当拒因（`opIsX87 → "x87"` 已删）。
 *   其它 C2 类别（SSE / Packed / div / 原子 / shift / cmpxchg / rep 等）的门由各自守卫负责，
 *   **本守卫不锁定它们**（否则每个 C2 批次都要改 x87 守卫、把类别 owner 搅乱）。
 * - `finalizeProtoV1` 的 D prelude 只在 `dabi_cpu_needed_` 时按需派生**局部** `%cpu`：
 *   `getelementptr i8, ptr %host, i64 offsetof(lift::proto::HostCtx, cpu)` + `load ptr`，
 *   只 load 一次；⛔ 裸 272；⛔ 不是 `%host+64`（`HostCtx.state.f`）。
 * - 共享 flag `dabi_cpu_needed_` 在**实际发射 `%cpu` 使用**的地方置位（不靠形状猜测）：
 *   `emitX87` 入口（覆盖 inline / helper / raw GEP）、`cpuGep`（段寄存器等）、`storeMemAt`
 *   与 `emitString` 的 `noteWriteAt`（两处 `@lift_note_write(ptr %cpu)`，`LIFT_AOT_NOTE_WRITE=ON`）。
 * - `emitX87HelperCall` 仍传 X86 指针（`ptr %cpu`）、⛔ 不读 `HostCtx.state`；helper 签名 /
 *   9 槽 ABI 不变。
 * - `dabiUnsupportedReason` 仍把形状判定委托给 `protoDabiNeedsCpuReason`，且**没有第二套
 *   x87 门**；`emitProtoBody` 的两处 fail 文案与 `lift_gen.cpp` CLI help 不再含 x87 残留。
 * - verifier 根因：proto-phi 的回边 / self-edge label 不再用 `bb_<p>` 猜，延迟 token 在全部块
 *   发完后从真实 `edge_src_label_` 解析；含停机 op（Hlt/Int3/Int/Other/Invalid）的块在
 *   `buildSsaGraph` / `computeGprLiveness`（GPR 活性 / join 图）里都不贡献声明边，与发射器一致。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义由 `tests/proto_x87_lifted.cpp`（合成 PE CTest `proto-x87-lifted`）与 ON 生成物验证。
 * 本文件里“门已放行 / prelude 存在 / flag 置位 / 延迟 label 修复”是改前红；helper 传 X86 指针、
 * 委托关系等是**保留性**断言（改前已绿）。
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

test('protoDabiNeedsCpuReason 不再拒 x87（opIsX87 门已删）', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  // 确认取到的是目标函数体（用形状，不拿其它类别的门当锚）。
  assert.ok(needsCpu.startsWith('{') && needsCpu.endsWith('}'), '取到的不是 protoDabiNeedsCpuReason 函数体');
  assert.match(needsCpu, /return nullptr;/, 'protoDabiNeedsCpuReason 函数体缺少返回值');
  assert.doesNotMatch(needsCpu, /opIsX87/, 'protoDabiNeedsCpuReason 不得再有 opIsX87 拒因 / 临时 helper 子门');
  assert.doesNotMatch(needsCpu, /return "x87"/, 'protoDabiNeedsCpuReason 不得再有 x87 拒因');
});

test('finalizeProtoV1 的 D prelude 按需从 offsetof(HostCtx, cpu) 派生局部 %cpu', () => {
  const fin = braceBody(code, 'void FnEmit::finalizeProtoV1() {');
  const preStart = fin.indexOf('std::string pre;');
  assert.notEqual(preStart, -1, 'finalizeProtoV1 里找不到 prelude 构造段');
  const preEnd = fin.indexOf('body_.replace(at,', preStart);
  assert.notEqual(preEnd, -1, 'finalizeProtoV1 里找不到 marker 替换');
  const pre = fin.slice(preStart, preEnd);

  assert.match(pre, /if \(dabi_cpu_needed_\)/, 'prelude 必须按 dabi_cpu_needed_ 按需派生（不是每份 D body 都发）');
  assert.match(
    pre,
    /getelementptr i8, ptr %host, i64 " \+\s*std::to_string\(offsetof\(lift::proto::HostCtx, cpu\)\)/,
    'D prelude 必须用 offsetof(lift::proto::HostCtx, cpu) 对 %host 做 GEP（⛔ 裸 272）',
  );
  assert.match(pre, /%cpu = load ptr, ptr /, 'D prelude 必须只 load 一次 HostCtx.cpu 并命名为 %cpu');
  assert.equal((pre.match(/%cpu = load ptr, ptr /g) ?? []).length, 1, 'D prelude 必须只 load 一次 %cpu');
  assert.doesNotMatch(pre, /\b272\b/, 'D prelude 不得裸写 272（布局漂移会静默读错字段）');
  assert.doesNotMatch(pre, /getelementptr i8, ptr %host, i64 64\b/, 'D prelude 不得把 %host+64（HostCtx.state.f）当 X86');

  // 共享 flag 必须存在；且 no-load 之外的 prelude 不得再定义第二个 %cpu 来源。
  const cls = code.slice(code.indexOf('class FnEmit'), code.lastIndexOf('};'));
  assert.match(cls, /bool dabi_cpu_needed_ = false;/, 'FnEmit 必须有共享的 dabi_cpu_needed_ flag');
  assert.match(cls, /void noteDabiCpuUse\(\) \{[\s\S]*?dabi_cpu_needed_ = true;[\s\S]*?\}/, 'flag 置位必须走共享 helper（按 dabi_ 门控）');
});

test('dabi_cpu_needed_ 在实际发射 %cpu 的使用点置位（emitX87 入口 / cpuGep / note_write）', () => {
  const emitX87 = braceBody(code, 'void FnEmit::emitX87(const Insn& in) {');
  assert.match(emitX87, /noteDabiCpuUse\(\);/, 'emitX87 入口必须置位（覆盖 inline / helper / raw GEP）');

  const cpuGep = braceBody(code, 'std::string FnEmit::cpuGep(std::uint64_t off) {');
  assert.match(cpuGep, /noteDabiCpuUse\(\);/, 'cpuGep（段寄存器等路径）必须置位');

  const storeMemAt = braceBody(
    code,
    'void FnEmit::storeMemAt(const std::string& ea, unsigned size, const std::string& v) {',
  );
  assert.match(
    storeMemAt,
    /if \(ir_target_\.note_write\) \{[\s\S]*?noteDabiCpuUse\(\);[\s\S]*?call void @lift_note_write\(ptr %cpu/,
    'storeMemAt 的 note_write 分支必须在发 %cpu 之前置位',
  );

  // ★ 变更复审 must-fix：emitString 的 noteWriteAt 是第二个直接 `ptr %cpu` 的 note_write 路径
  //   （非 rep movs/stos 与 D 闭包 rep 慢路径）；漏置会让 D body 引用未定义 `%cpu`。
  const emitString = braceBody(code, 'void FnEmit::emitString(const Insn& in) {');
  assert.match(
    emitString,
    /if \(!ir_target_\.note_write\) return;[\s\S]*?noteDabiCpuUse\(\);[\s\S]*?call void @lift_note_write\(ptr %cpu/,
    'emitString 的 noteWriteAt 必须在发 %cpu 之前置位（非 rep movs/stos 与 rep 慢路径）',
  );

  // 段寄存器读 / 写仍走 cpuGep（其置位由上面的断言覆盖）；⛔ 不能绕过它直写 %cpu。
  const readReg = braceBody(code, 'std::string FnEmit::readRegValue(Reg reg) {');
  assert.match(readReg, /if \(spec\.cls == RegClass::Seg\) \{[\s\S]*?cpuGep\(/, 'readRegValue 的段分支必须仍走 cpuGep');
  const writeReg = braceBody(code, 'void FnEmit::writeRegValue(Reg reg, const std::string& v) {');
  assert.match(writeReg, /if \(spec\.cls == RegClass::Seg\) \{[\s\S]*?cpuGep\(/, 'writeRegValue 的段分支必须仍走 cpuGep');
});

test('emitX87HelperCall 仍传 X86 指针、不读 HostCtx.state；helper 签名不变', () => {
  const helper = braceBody(code, 'void FnEmit::emitX87HelperCall(const Insn& in) {');
  assert.match(helper, /call void @lift_x87_sem\(ptr %cpu, i32 /, 'helper 第一个实参必须仍是 X86 指针（%cpu）');
  assert.doesNotMatch(helper, /%host|HostCtx|state\.f/, 'helper 调用不得改读 HostCtx / HostCtx.state.f');
  assert.match(code, /declare void @lift_x87_sem\(ptr, i32\)/, 'lift_x87_sem 声明形态必须仍在（签名不变）');
});

test('dabiUnsupportedReason 仍委托 protoDabiNeedsCpuReason，且没有第二套 x87 门', () => {
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.match(
    dUnsupported,
    /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 仍应把形状判定委托给 protoDabiNeedsCpuReason',
  );
  assert.doesNotMatch(dUnsupported, /opIsX87/, 'dabiUnsupportedReason 不得有第二套 x87 门');
  assert.doesNotMatch(dUnsupported, /return "x87"/, 'dabiUnsupportedReason 不得有 x87 拒因');
  // 全 emit 源里不得再有“opIsX87 决定 x87 是否可进 D 体”的形状门。
  assert.doesNotMatch(code, /if \(opIsX87\(in\.op\)\) return "x87";/, 'x87 D 门不得回加');
  assert.doesNotMatch(code, /return "x87";/, '不得再有 x87 拒因字符串');
});

test('fail 文案 / CLI help 不再有 x87 残留', () => {
  assert.doesNotMatch(code, /x87 is out of scope/, 'emitProtoBody 的 fail 文案不得再声称 x87 out of scope');
  // x87 owner 只盯“无 x87 残留”；其它类别（SSE 等）的 fail 文案计数由各自 owner 负责。
  assert.doesNotMatch(
    code,
    /guest call\/shim\/stop[^"\n]*x87/,
    'emitProtoBody 的 fail 文案不得再包含 x87',
  );

  const helpAt = gen.indexOf('--proto-dabi-skip-unsupported  P3.5');
  assert.notEqual(helpAt, -1, 'lift_gen.cpp 里找不到 --proto-dabi-skip-unsupported 的 help 文案');
  const help = gen.slice(helpAt, helpAt + 400);
  assert.doesNotMatch(help, /x87/, 'CLI help 不得再把 x87 列为 selected-but-unsupported 的例子');
  assert.doesNotMatch(gen, /has\("x87"\) return "x87"/, '探针直方图的 x87 分类残留必须移除');
  assert.doesNotMatch(gen, /SSE\/x87/, '探针直方图的 x87 分类字符串残留必须移除');
});

test('proto phi 延迟 label 不猜 bb_<p>；含停机 op 的块不向 SSA 图贡献边', () => {
  // 修法 1：回边 / self-edge 的 IR 源 label 在发射时还没登记 ⇒ 用占位 token，全部块发完后
  // 从 `edge_src_label_` 解析；⛔ 不能回退成 `bb_<p>`（x87 内联续接块真实 label 是 x87p_cont_*）。
  const protoPhi = braceBody(code, 'void FnEmit::emitProtoPhi(std::uint32_t block_ea) {');
  assert.doesNotMatch(protoPhi, /std::string guess = "bb_" \+ hexEa\(p\);/, 'emitProtoPhi 不得再用 bb_<p> 猜回边 label');
  assert.doesNotMatch(protoPhi, /guess = "pd_d2d_ok_"/, 'emitProtoPhi 不得再用 pd_d2d_ok_ 猜调用续接 label');
  assert.match(protoPhi, /proto_phi_label_fills_/, 'emitProtoPhi 必须记录延迟 label token');
  assert.match(protoPhi, /\$PDABI_PLABEL_/, 'emitProtoPhi 的延迟 label 必须是可解析 token');

  const labelResolve = braceBody(code, 'void FnEmit::resolveProtoPhiLabelTokens() {');
  assert.match(labelResolve, /edge_src_label_/, '延迟 label 必须从实际 edge_src_label_ 解析');
  assert.match(labelResolve, /fail\(/, '延迟 label 缺失 / 多义必须生成期硬失败（⛔ 静默猜）');
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.match(run, /resolveProtoPhiLabelTokens\(\);/, 'run() 必须在块发完后调用延迟 label 解析');

  // 修法 2：含停机 op 的块在发射器里是 emitStop 早退 ⇒ buildSsaGraph 不得把 genBlockEdges
  // 的声明边收进 preds_/succs_（否则 phi 多出幽灵前驱）。判据 = 与发射器同一组停机 op。
  const stopHelper = braceBody(code, 'static bool blockHasStopOp(const GenBlock& block) {');
  for (const op of ['Op::Hlt', 'Op::Int3', 'Op::Int', 'Op::Other', 'Op::Invalid']) {
    assert.ok(stopHelper.includes(op), `blockHasStopOp 必须覆盖 ${op}`);
  }
  const build = braceBody(code, 'void FnEmit::buildSsaGraph() {');
  assert.match(
    build,
    /if \(!blockHasStopOp\(b\)\) \{[\s\S]*?genBlockEdges\(b\)/,
    'buildSsaGraph 必须跳过含停机 op 的块（不得向 preds_/succs_ 贡献 genBlockEdges 边）',
  );

  // ★ GPR 活性 / join 图（另一份边构造）必须用同一个停机判据，否则 join_flow 的 avail/live
  //   与新的 preds_ 失配（实测 bb_510F63 slot 1 无 exit snapshot）。
  const gprLive = braceBody(code, 'bool computeGprLiveness(const std::vector<GenComponent>& comps,');
  assert.match(gprLive, /else if \(blockHasStopOp\(b\)\) \{/, 'computeGprLiveness 的停机块必须不走 fallthrough 边');
  assert.ok(
    (gprLive.match(/blockHasStopOp/g) ?? []).length >= 3,
    'computeGprLiveness 的 succs/preds 与 reachability/static_preds 必须共用 blockHasStopOp',
  );
});
