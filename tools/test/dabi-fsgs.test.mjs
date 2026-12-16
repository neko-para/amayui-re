/** @env pure @kind gate @why D 体的 fs:/gs: lowering 若退回 `%host+52/56`（HostCtx.state.s 的陈旧 canonical 值）、引用不存在的 `%cpu`，或把 fs:/gs 拒因加回 gate，234 个 fs:0 根会静默退回 U 旧体 / 读错段基址；这类静默失效在默认档没有运行期语义判据能抓住（boot-240 走旧 U 体也照样绿） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **D-ABI fs:/gs: 内存操作数源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - `FnEmit::eaOf` 的 fs/gs 分支：D 体（`dabi_`）必须走两级取址
 *   `%host` → `HostCtx.cpu`（偏移来源是 `offsetof(lift::proto::HostCtx, cpu)`，⛔ 裸 272）→
 *   `X86.fs_base/gs_base`（`x87l::kFsBase/kGsBase`）→ `load i32`；D 分支里**不得**出现 `cpuGep(` /
 *   `%cpu`（fs/gs 不依赖 C2-x87 可能派生的局部 `%cpu`），也**不得**把 `%host` 直接按 52/56 取址
 *   （`HostCtx+52/56` = `HostCtx.state.s.fs_base/gs_base`，不是活镜像）。U 体仍走 `cpuGep(xoff)`。
 * - 段基址加到 EA 的加法仍必须是 i32（32 位回绕，与 `X86::eaOf` 逐位一致）。
 * - `protoDabiNeedsCpuReason` **不再**按 `seg_fs/seg_gs` 拒 fs:/gs 内存操作数（否则 234 根静默 skip）。
 * - 保留的门：`unsupportedReasonOf` 的 1/2/4 字节内存大小门；`emitProtoBody` 的 fail 文案不再声称
 *   `fs-gs` / `x87` 不支持。
 * - ★ C2-1：删掉 `dabiUnsupportedReason` 的段寄存器**操作数**门（`RegClass::Seg`）与
 *   `"segment register access is out of scope"` 文案；D 状态访问走 `%host → HostCtx.cpu → X86`
 *   （x87 已落的共享 `%cpu` prelude / `dabi_cpu_needed_`），段寄存器读/写仍经 `cpuGep`。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义由 `tests/proto_fsgs_lifted.cpp`（合成 PE CTest `proto-fsgs-lifted`）与 ON 生成物验证。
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
  // 签名以 `{` 结尾时从该 `{` 起取（否则从签名之后找第一个 `{`）。
  const from = signature.endsWith('{') ? at + signature.length - 1 : at + signature.length;
  return braceAt(text, from);
}

const code = stripComments(source);

test('D 体 fs/gs base：%host → HostCtx.cpu（offsetof）→ X86.fs_base/gs_base 两级取址', () => {
  const eaOf = braceBody(code, 'std::string FnEmit::eaOf(const MemOperand& m) {');
  assert.match(eaOf, /if \(m\.seg_fs \|\| m\.seg_gs\) \{/, 'eaOf 里找不到 fs/gs 分支');
  const segAt = eaOf.indexOf('if (m.seg_fs || m.seg_gs) {');
  const seg = braceAt(eaOf, segAt);
  // 段偏移选择仍只来自共享常量 kFsBase/kGsBase（x87_layout.h）。
  assert.match(
    seg,
    /const std::uint64_t xoff = m\.seg_fs \? x87l::kFsBase : x87l::kGsBase;/,
    'fs/gs 偏移必须来自 x87l::kFsBase / kGsBase',
  );
  const dAt = seg.indexOf('if (dabi_) {');
  assert.notEqual(dAt, -1, 'fs/gs 分支必须有 dabi_ 分叉（D 体 fs/gs 走两级取址）');
  const d = braceAt(seg, dAt);

  // ① 常量来源：必须是 offsetof(lift::proto::HostCtx, cpu)，⛔ 裸 272。
  assert.match(
    d,
    /offsetof\(lift::proto::HostCtx, cpu\)/,
    'D 分支必须用 offsetof(lift::proto::HostCtx, cpu) 作 HostCtx.cpu 的偏移来源（⛔ 裸 272）',
  );
  assert.doesNotMatch(d, /\b272\b/, 'D 分支不得裸写 272（布局漂移会静默读错字段）');

  // ② 两级取址链：%host + offsetof → load ptr (HostCtx.cpu) → + xoff → load i32。
  //    ⛔ 不能把 %host 直接 GEP 52/56（那是 HostCtx.state.s.fs_base/gs_base，不是活镜像）。
  assert.match(
    d,
    /getelementptr i8, ptr %host, i64 " \+\s*std::to_string\(offsetof\(lift::proto::HostCtx, cpu\)\)/,
    'D 分支必须对 %host 用 offsetof(HostCtx, cpu) 做 GEP',
  );
  assert.match(
    d,
    /add\(hp \+ " = getelementptr i8, ptr %host, i64 " \+/,
    'D 分支必须先从 %host 取 HostCtx.cpu 字段地址',
  );
  assert.match(
    d,
    /add\(cpup \+ " = load ptr, ptr " \+ hp \+ ", align 8"\);/,
    'D 分支必须 load ptr 取 HostCtx.cpu（X86*）',
  );
  assert.match(
    d,
    /add\(bp \+ " = getelementptr i8, ptr " \+ cpup \+ ", i64 " \+ std::to_string\(xoff\)\);/,
    'D 分支必须对 X86* 用 kFsBase/kGsBase（xoff）做第二级 GEP',
  );
  assert.match(
    d,
    /add\(b \+ " = load i32, ptr " \+ bp \+ ", align 4"\);/,
    'D 分支必须 load i32 取 X86.fs_base/gs_base',
  );
  const iHostGep = d.indexOf('getelementptr i8, ptr %host, i64 ');
  const iLoadPtr = d.indexOf('load ptr, ptr ');
  const iSegGep = d.indexOf('getelementptr i8, ptr " + cpup');
  const iLoadI32 = d.indexOf('load i32, ptr ');
  assert.ok(
    iHostGep >= 0 && iHostGep < iLoadPtr && iLoadPtr < iSegGep && iSegGep < iLoadI32,
    '两级取址次序必须是 %host GEP → load ptr → X86 GEP → load i32',
  );

  // ③ ⛔ D 分支不得引用 %cpu / cpuGep（fs/gs 不依赖 C2-x87 可能派生的局部 %cpu）。
  assert.doesNotMatch(d, /cpuGep\(/, 'D 分支不得用 cpuGep（fs/gs 两级取址不依赖局部 %cpu）');
  assert.doesNotMatch(d, /%cpu\b/, 'D 分支不得引用 %cpu');

  // ④ ⛔ 不得把 %host 直接按 52/56 取址（HostCtx+52/56 = 陈旧 canonical，不是 live X86）。
  assert.doesNotMatch(
    d,
    /getelementptr i8, ptr %host, i64 (?:52|56)\b/,
    'D 分支不得直接对 %host 用 52/56（那是 HostCtx.state.s.fs_base/gs_base，不是活镜像）',
  );
  assert.equal(
    (d.match(/getelementptr i8, ptr %host\b/g) ?? []).length,
    1,
    'D 分支对 %host 只允许一次 GEP（取 HostCtx.cpu 字段）',
  );
  assert.doesNotMatch(d, /\b(?:52|56)\b/, 'D 分支不得出现 52/56 字面量');

  // ⑤ U 体路径保持不变：仍走 cpuGep(xoff)；且 fs/gs 加法仍是 i32（32 位回绕）。
  assert.match(
    seg,
    /add\(b \+ " = load i32, ptr " \+ cpuGep\(xoff\) \+ ", align 4"\);/,
    'U 体必须保持 cpuGep(xoff) 路径',
  );
  assert.match(
    seg,
    /ea = ea\.empty\(\) \? b : bin\("add", "i32", ea, b\);/,
    'fs/gs 段基址加到 EA 必须是 i32 add（32 位回绕）',
  );
});

test('protoDabiNeedsCpuReason 不再拒 fs:/gs 内存操作数（gate 删除）', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  // 确认取到的是目标函数体（而不是前置声明之后别处的块）。
  // ★ C2-x87：原定位锚 `if (opIsX87(in.op)) return "x87";` 已随 x87 门删除；C2-5 又把 SSE
  //   改为 closure-only 放行 ⇒ 定位锚换成函数内唯一的 SSE gate 行。
  assert.match(needsCpu, /if \(in\.op == Op::Sse\) return closure \? nullptr : "SSE";/,
    '取到的不是 protoDabiNeedsCpuReason 函数体');
  assert.doesNotMatch(needsCpu, /seg_fs|seg_gs/, 'protoDabiNeedsCpuReason 不得再按 seg_fs/seg_gs 拒 fs/gs');
  assert.doesNotMatch(needsCpu, /fs:\/gs|fs-gs/, 'protoDabiNeedsCpuReason 不得再有 fs:/gs 拒绝文案');
  assert.doesNotMatch(
    needsCpu,
    /op\.mem\.seg_fs/,
    'protoDabiNeedsCpuReason 不得再检查内存操作数的 seg_fs/seg_gs',
  );
});

test('D 状态访问走 %host → HostCtx.cpu / cpuGep（无段门），1/2/4 字节内存大小门保留', () => {
  // ★ C2-1：段寄存器**操作数**（mov ax, fs / mov [mem], sreg）不再拒 —— D 体的 readRegValue /
  //   writeRegValue 走 cpuGep，共用 x87 已落的按需 %cpu prelude（dabi_cpu_needed_ /
  //   offsetof(HostCtx, cpu)）；⛔ 段门与旧返回文案不得回加。
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.doesNotMatch(
    dUnsupported,
    /RegClass::Seg/,
    'dabiUnsupportedReason 不得再有 RegClass::Seg 段寄存器操作数门（C2-1 已删）',
  );
  assert.doesNotMatch(
    dUnsupported,
    /segment register access is out of scope/,
    'dabiUnsupportedReason 不得再有段寄存器拒绝文案（C2-1 已删）',
  );
  assert.match(
    dUnsupported,
    /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 仍应把其余形状交给 protoDabiNeedsCpuReason',
  );

  // 内存大小门（1/2/4 字节）仍在 unsupportedReasonOf；误删会让 loadMemAt 把 8/16/32 字节静默当 i32。
  const inlineOk = braceBody(code, 'const char* unsupportedReasonOf(const Insn& in) {');
  assert.match(
    inlineOk,
    /if \(op\.mem\.size != 1 && op\.mem\.size != 2 && op\.mem\.size != 4\)/,
    'unsupportedReasonOf 必须保留 1/2/4 字节内存大小门',
  );
  assert.match(
    inlineOk,
    /return "64\/80\/128 位内存操作数（只有 Packed\/Sse 会用，见各自的发射器）";/,
    'unsupportedReasonOf 的大小门拒绝文案必须仍在',
  );
});

test('emitProtoBody 的 fail 文案不再声称 fs-gs / x87 不支持', () => {
  // 这两处 fail 是产品行为输出（哪些形状 needs full P2），不能留过时口径。
  assert.doesNotMatch(code, /guest call\/shim\/stop\/SSE\/fs-gs\/x87 is out of scope/);
  assert.equal(
    (code.match(/guest call\/shim\/stop\/SSE is out of scope /g) ?? []).length,
    2,
    'emitProtoBody 的两处 fail 文案必须去掉 fs-gs / x87（且仍覆盖 guest call/shim/stop/SSE）',
  );
});
