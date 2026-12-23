/** @env pure @kind gate @why C2-6 若把 D-D touched-canonical fail 加回来（或换名第二套）、删掉 loadReg 当前值-or-fail / closure/live-out 丢失判据、或让 D→D 的 `%g_in` 绕过 loadReg 直接用入口值，会把真正的 stale/丢失变成静默入口值（默认档无运行期判据能抓住 source 形状失效） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / CMake / 夹具的 **C2-6 D-D canonical 源码守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - **过宽 touched fail 已删**：`emitProtoCall` 的 D→D 分支不再按本块 `st_store_lines_` /
 *   `st_gep_lines_` 增量拒绝（旧文案 `D-D site ... touches canonical before the call` 不得出现，
 *   也⛔ 不许换名成第二套块内 canonical 计数器 / `canonical_touched_` 计门）。
 *   `st_store_lines_` / `st_gep_lines_` 字段本身保留（统计 / C2-2 使用）；只删块内基线字段。
 * - **判据 = `loadReg` 当前值-or-fail**：`loadReg` 先取缓存当前值；闭包未写过的槽才允许
 *   `v1EntryValue` 入口值；本块写过又被清掉的槽仍 `closure register value lost` 生成期 fail。
 *   `dabiCommitAndReturn` 的 `live-out value lost` / `live-out payload lost` 仍在。
 * - **D→D 的 9 槽 live-in 用 `loadReg(s)` 构造** `%g_<target>_in`（不得绕过 loadReg 直接取入口值）。
 * - 夹具：C2-6 合成 PE 的 3 个 D root（A1=rep movsd 后 call B / B 被调 D root / A2=shl invalidate
 *   后 call B）在顶层无条件 CTest `proto-c2-dcall-lifted` 里，缺 clang/node ⇒ stub + `SKIP 77`。
 * - ⛔ **不锁定** C2-3 / C2-4 / C2-5 / C2-7 的未来门（div/atomic/SSE/intrinsic）与 C1b 入口/resume 模型。
 *   ★ C1b 交接：本守卫不锁 S0 的 `direct-call resume 0x` 失败面；C1b 改为 `@lift_entry_miss`
 *     停站点时可直接改这段（产品代码不因此变）；但 C1b 必须保留本守卫的 `loadReg`
 *     当前值-or-fail、`closure register value lost`、`live-out value/payload lost` 判据。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义由 `tests/proto_c2_dcall_lifted.cpp`（合成 PE CTest `proto-c2-dcall-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const CMAKE = ['apps/emulator-lift/CMakeLists.txt', 'apps/emulator-lift/tests/CMakeLists.txt'];
const ROOTS = 'apps/emulator-lift/tests/ir/roots_c2_dcall.txt';
const ROOT_SRC = 'apps/emulator-lift/tests/proto_c2_dcall_lifted.cpp';
const STUB_SRC = 'apps/emulator-lift/tests/ir/lift_c2_dcall_stub.cpp';
const PE_TOOL = 'tools/make-c2-dcall-pe.mjs';

const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const cmakeSource = CMAKE.map((rel) => fs.readFileSync(new URL(rel, ROOT), 'utf8')).join('\n');
const rootsSource = fs.readFileSync(new URL(ROOTS, ROOT), 'utf8');
const rootSrc = fs.readFileSync(new URL(ROOT_SRC, ROOT), 'utf8');
const stubSrc = fs.readFileSync(new URL(STUB_SRC, ROOT), 'utf8');
const peTool = fs.readFileSync(new URL(PE_TOOL, ROOT), 'utf8');

/** 只剥 `//` / 块注释（保留字符串字面量：下面的匹配要看到 fail 文案与 IR 文本）。 */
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

test('D-D touched-canonical fail 已删，且无换名第二套（不按块内 canonical 计数计门）', () => {
  assert.doesNotMatch(
    code,
    /touches canonical before the call/,
    '旧 D-D touched-canonical fail 文案必须已删除（不得残留）',
  );
  assert.doesNotMatch(code, /D-D site in bb_/, 'emit 源不得留下 D-D site 的 fail 文案');
  assert.doesNotMatch(
    code,
    /st_store_lines_at_block_|st_gep_lines_at_block_/,
    '删掉的块内 touched 基线字段不得残留 / 复活',
  );
  assert.doesNotMatch(
    code,
    /canonical_touched_/,
    '⛔ 不得用 canonical_touched_ 计数器替代 touched 判据（判据是 loadReg 当前值-or-fail）',
  );
  const call = braceBody(code, 'void FnEmit::emitProtoCall(const Insn& in) {');
  const d2dAt = call.indexOf('if (d2d) {');
  assert.notEqual(d2dAt, -1, 'emitProtoCall 里找不到 D→D 分支');
  const d2d = braceAt(call, d2dAt);
  assert.doesNotMatch(
    d2d,
    /st_store_lines_|st_gep_lines_/,
    'D→D 分支不得再按 canonical 行数增量（st_store_lines_ / st_gep_lines_）拒绝',
  );
  assert.doesNotMatch(d2d, /touches canonical|canonical_touched_/, 'D→D 分支不得留下第二套 canonical 计门');
  // ★ 不锁 S0 的 `direct-call resume 0x` 失败文案：C1b 的 external-non-root/resume 模型
  //   会把它换成 `@lift_entry_miss` 停站点；C2-6 只锁“touched fail 已删 / loadReg 当前值-or-fail”。
});

test('loadReg：缓存当前值优先；未写过的槽才允许入口值；本块写过又被清掉仍 fail', () => {
  const load = braceBody(code, 'std::string FnEmit::loadReg(int index) {');
  assert.match(
    load,
    /if \(!reg_cache_\[index\]\.empty\(\)\)\s*\{[\s\S]*?return reg_cache_\[index\];/,
    'loadReg 必须先返回缓存里的当前值（块内写过 / 前驱 phi / reload 回的值）',
  );
  assert.match(
    load,
    /if \(\(written_this_block_ & \(1u << index\)\) != 0\)\s*\{[\s\S]*?closure register value lost/,
    '本块写过又被 invalidate 清掉的槽必须仍命中 closure register value lost',
  );
  assert.match(
    load,
    /reg_cache_\[index\] = v1EntryValue\(index\);/,
    '只有块内未写过的槽才允许用入口值（合法 live-in）',
  );
  assert.match(
    load,
    /closure register value lost \(slot /,
    'loadReg 的 closure register value lost 文案必须保留',
  );
});

test('dabiCommitAndReturn：live-out value lost / payload lost 判据仍在', () => {
  const commit = braceBody(code, 'void FnEmit::dabiCommitAndReturn(const std::string& target) {');
  assert.match(
    commit,
    /live-out value lost to mid-block invalidation/,
    'dabiCommitAndReturn 的 live-out value lost fail 必须保留',
  );
  assert.match(
    commit,
    /live-out payload lost to mid-block invalidation/,
    'dabiCommitAndReturn 的 live-out payload lost fail 必须保留',
  );
  assert.match(
    commit,
    /protoLiveOutSlots\(\)/,
    'live-out payload 仍由 protoLiveOutSlots（D closure = 9 槽）决定',
  );
});

test('D→D 用 loadReg(s) 构造 %g_<target>_in 的 9 槽 live-in（不绕过 loadReg）', () => {
  const call = braceBody(code, 'void FnEmit::emitProtoCall(const Insn& in) {');
  const d2dAt = call.indexOf('if (d2d) {');
  assert.notEqual(d2dAt, -1, 'emitProtoCall 里找不到 D→D 分支');
  const d2d = braceAt(call, d2dAt);
  assert.match(
    d2d,
    /for \(int s = 0; s < 9; \+\+s\)\s*\{\s*const std::string n = tmp\(\);\s*add\(n \+ " = insertvalue %g_" \+ hexEa\(target\) \+ "_in " \+ cur \+ ", i32 " \+ loadReg\(s\) \+/,
    'D→D 的 9 槽 live-in 必须逐个由 loadReg(s) 取当前值并 insertvalue 进 %g_<target>_in',
  );
  assert.match(
    d2d,
    /call %g_" \+ hexEa\(target\) \+ "_out @g_" \+ hexEa\(target\) \+[\s\S]{0,40}?"_s/,
    'D→D 仍是直接调用另一个 D root 的 specialized body',
  );
  // 反证：live-in 循环里不得直接取入口值 / 直接读 reg_cache_ 绕过 loadReg。
  const loopAt = d2d.indexOf('insertvalue %g_" + hexEa(target) + "_in');
  const loopSlice = d2d.slice(Math.max(0, loopAt - 120), loopAt + 400);
  assert.doesNotMatch(
    loopSlice,
    /v1EntryValue|v1_in_\[|reg_cache_\[/,
    'D→D live-in 不得绕过 loadReg 直接取入口值 / reg_cache_',
  );
});

test('夹具：3 个 D root + 顶层无条件 CTest；缺 clang/node 走 stub + SKIP 77', () => {
  assert.match(cmakeSource, /add_executable\(lift-proto-c2-dcall-lifted/, 'CMake 必须有 C2-6 夹具 target');
  assert.match(
    cmakeSource,
    /add_test\(NAME proto-c2-dcall-lifted COMMAND lift-proto-c2-dcall-lifted\)/,
    'CMake 必须有顶层 CTest proto-c2-dcall-lifted',
  );
  assert.match(
    cmakeSource,
    /--proto-dabi 0x401000,0x401100,0x401200/,
    'C2-6 夹具的 --proto-dabi 必须选 A1(0x401000)/B(0x401100)/A2(0x401200) 三个 root',
  );
  for (const ea of ['0x401000', '0x401100', '0x401200']) {
    assert.match(rootsSource, new RegExp(`^${ea}$`, 'm'), `roots 文件必须含 ${ea}`);
  }
  assert.match(rootSrc, /LIFT_SKIP/, '缺工具链时夹具必须 LIFT_SKIP(77)');
  assert.match(rootSrc, /g_401000\(/, '夹具必须调用 A1');
  assert.match(rootSrc, /g_401200\(/, '夹具必须调用 A2');
  assert.match(stubSrc, /g_401100\(/, 'stub 必须提供 B 的替身符号');
  // PE 工具逐字节写（无 PE 签名字面量 / 无第二处节表解析）。
  assert.doesNotMatch(peTool, /'PE\\0\\0'/, 'PE 工具不得出现 PE 签名字面量（ledger.test.mjs 守卫）');
  assert.doesNotMatch(peTool, /readUInt32LE\(\s*0x3c\s*\)/, 'PE 工具不得解析 PE 节表');
});
