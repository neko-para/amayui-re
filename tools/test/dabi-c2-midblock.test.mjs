/** @env pure @kind gate @why C2-2 若把 non-lock cmpxchg / mem-dest shift / mem-dest shld/shrd 的 D 门加回来、重新放行 lock cmpxchg、或删掉 D invalidate 站点的 9 槽 spill/reload 与既有 fail 面，会静默退回 U 旧体或让块出口/下一块取到入口旧值（默认档无运行期判据能抓住 source 形状失效） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / `lift_gen.cpp` 的 **C2-2 D mid-block canonical 源码守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - `protoDabiNeedsCpuReason` 不再拒 mem-dest shift（寄存器计数）、mem-dest shld/shrd（寄存器计数）、
 *   非 lock `cmpxchg [mem]`；emit 源不得留下这三条拒因的第二套；`run()` 不得重新拒。
 * - **lock cmpxchg 仍归 atomic**：`guestAtomicKindOf` 仍在分类器里，且分类器/`run()` 不按 `Op::Cmpxchg`
 *   开小门；`src/core/guest_atomic.h` 的 `in.lock` 表仍含 `Op::Cmpxchg`。
 * - 唯一一套 `spillAllRegsToCanonical()` / `reloadAllRegsFromCanonical()`：spill 用 `loadReg` 取 9 槽
 *   （⛔ 不是只写 dirty 的 `flushRegs` / 会发宿主 tick 的 `syncBeforeHostCall`），reload 清 `st_gep_`
 *   后从 canonical 读回 cache；⛔ 不清 `written_this_block_`。
 * - 四个 D invalidate 站点（`emitShiftReg` / `emitShldShrd` / `emitCmpxchg` / `emitString` 的
 *   scas-cmps）都有 spill → invalidate → reload 的顺序，并调用同形 IR 检查
 *   `verifyProtoRepStoresCoverReload(..., "midblock")`；原 rep 站点仍传 `"rep"`，检查本体
 *   （store ⊇ reload + 空 reload fail）不得弱化/删除。
 * - 既有丢失判据保留：`loadReg` 的 `closure register value lost`、`dabiCommitAndReturn` 的
 *   `live-out value lost` / `live-out payload lost`；9 槽 live-out 与 EIP（`%st+36`）语义不变。
 * - 夹具侧：`lock cmpxchg` 根（0x401500）只进 probe roots 供 probe，不在夹具 roots / CMake 的 `--proto-dabi` 列表里。
 * - ⛔ 本守卫**锁定** lock cmpxchg 仍归 atomic（C2-4 移除 atomic 门时必须同步更新本守卫）；
 *   不锁定 SSE / div / C2-5 等其它未来门。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义由 `tests/proto_c2_midblock_lifted.cpp`（合成 PE CTest `proto-c2-midblock-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const GEN = 'apps/emulator-lift/src/gen/lift_gen.cpp';
const ATOMIC = 'apps/emulator-lift/src/core/guest_atomic.h';
const CMAKE = 'apps/emulator-lift/CMakeLists.txt';
const ROOTS = 'apps/emulator-lift/tests/ir/roots_c2_midblock.txt';
const ROOTS_PROBE = 'apps/emulator-lift/tests/ir/roots_c2_midblock_probe.txt';

const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const genSource = fs.readFileSync(new URL(GEN, ROOT), 'utf8');
const atomicSource = fs.readFileSync(new URL(ATOMIC, ROOT), 'utf8');
const cmakeSource = fs.readFileSync(new URL(CMAKE, ROOT), 'utf8');
const rootsSource = fs.readFileSync(new URL(ROOTS, ROOT), 'utf8');
const rootsProbeSource = fs.readFileSync(new URL(ROOTS_PROBE, ROOT), 'utf8');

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

test('三个 D 门已删（protoDabiNeedsCpuReason 不再拒 shift/shld/cmpxchg），无第二套门', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  for (const pat of [
    [/non-lock cmpxchg/, 'non-lock cmpxchg'],
    [/mem-dest shift/, 'mem-dest shift'],
    [/mem-dest shld/, 'mem-dest shld/shrd'],
    [/Op::Cmpxchg/, 'Op::Cmpxchg 专门门'],
  ]) {
    assert.doesNotMatch(needsCpu, pat[0], `protoDabiNeedsCpuReason 不得再拒 ${pat[1]}`);
  }
  for (const pat of [
    /return\s+"non-lock cmpxchg/,
    /return\s+"mem-dest shift/,
    /return\s+"mem-dest shld/,
  ]) {
    assert.doesNotMatch(code, pat, 'emit 源不得留下这三条拒因字符串（第二套门）');
  }
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.doesNotMatch(run, /non-lock cmpxchg|mem-dest shift|mem-dest shld|Op::Cmpxchg/,
    'run() 不得重新拒 shift/shld/cmpxchg');
});

test('lock cmpxchg 仍归 atomic（未被误放行）；分类器/委托关系不变', () => {
  const needsCpu = braceBody(
    code,
    'static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {',
  );
  assert.match(
    needsCpu,
    /if \(guestAtomicKindOf\(in, nullptr\)\) return "guest atomic RMW \(C2 gate\)";/,
    'atomic 门必须仍在（lock cmpxchg 由 guestAtomicKindOf 接住；C2-4 才删这行）',
  );
  // 不按 Op::Cmpxchg 开小门：否则 lock cmpxchg 会绕过 atomic。
  assert.doesNotMatch(needsCpu, /Op::Cmpxchg/, '不得在 atomic 门之前/之后按 Op::Cmpxchg 单独放行');
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.doesNotMatch(dUnsupported, /Op::Cmpxchg/, 'dabiUnsupportedReason 不得按 Op::Cmpxchg 开小门');
  assert.match(
    dUnsupported,
    /if \(const char\* why = protoDabiNeedsCpuReason\(in, closure\)\)/,
    'dabiUnsupportedReason 仍应把形状判定委托给 protoDabiNeedsCpuReason',
  );
  const atomicKind = braceBody(atomic, 'inline bool guestAtomicKindOf(const Insn& in, GuestAtomicKind* out) {');
  assert.match(atomicKind, /if \(in\.lock\)/, 'guest_atomic.h 仍按 in.lock 判原子');
  assert.match(atomicKind, /case Op::Cmpxchg:/, 'lock cmpxchg 仍必须落到 atomic 桶');
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.doesNotMatch(run, /Op::Cmpxchg/, 'run() 不得按 Op::Cmpxchg 放行');
});

test('唯一一套 spill/reload helper；spill 用 loadReg 取 9 槽、reload 清 GEP 后读 canonical', () => {
  assert.equal(
    (code.match(/void FnEmit::spillAllRegsToCanonical\(\)/g) ?? []).length,
    1,
    'spillAllRegsToCanonical 必须恰好一份定义',
  );
  assert.equal(
    (code.match(/void FnEmit::reloadAllRegsFromCanonical\(\)/g) ?? []).length,
    1,
    'reloadAllRegsFromCanonical 必须恰好一份定义',
  );
  const spill = braceBody(code, 'void FnEmit::spillAllRegsToCanonical() {');
  assert.match(spill, /for \(int s = 0; s < 9; \+\+s\)/, 'spill 必须覆盖全部 9 槽');
  assert.match(spill, /loadReg\(s\)/, 'spill 必须用 loadReg 取当前 9 槽（⛔ 只写 dirty）');
  assert.match(spill, /store i32 /, 'spill 必须写 canonical');
  assert.doesNotMatch(spill, /flushRegs|syncBeforeHostCall|written_this_block_/,
    'spill 不得退化成 flushRegs / syncBeforeHostCall，也不得清 written_this_block_');
  const reload = braceBody(code, 'void FnEmit::reloadAllRegsFromCanonical() {');
  assert.match(reload, /for \(int s = 0; s < 9; \+\+s\)/, 'reload 必须覆盖全部 9 槽');
  assert.match(reload, /stGep\(s\)/, 'reload 必须重新发 %st GEP（invalidate 清过 st_gep_）');
  assert.match(reload, /load i32, ptr /, 'reload 必须从 canonical 读回');
  assert.match(reload, /reg_cache_\[s\] = v/, 'reload 必须写回 SSA cache');
  assert.doesNotMatch(reload, /written_this_block_/, 'reload 不得清 written_this_block_');
  // invalidateRegs 仍是清 cache/GEP/dirty；不得顺手清 written_this_block_。
  const inv = braceBody(code, 'void FnEmit::invalidateRegs() {');
  assert.match(inv, /reg_cache_\[i\]\.clear\(\)/, 'invalidateRegs 仍清 cache');
  assert.match(inv, /st_gep_\[i\]\.clear\(\)/, 'invalidateRegs 仍清 st_gep_');
  assert.doesNotMatch(inv, /written_this_block_/, 'invalidateRegs 不得清 written_this_block_（M2 丢失判据）');
});

test('四个 D invalidate 站点：spill → invalidate → reload + 同形 IR 检查（reload 在后续写之前）', () => {
  const siteOrder = (signature, label) => {
    const body = braceBody(code, signature);
    const iSpill = body.indexOf('spillAllRegsToCanonical()');
    const iInv = body.indexOf('invalidateRegs()');
    const iReload = body.indexOf('reloadAllRegsFromCanonical()');
    const iVerify = body.indexOf('verifyProtoRepStoresCoverReload(');
    assert.notEqual(iSpill, -1, `${label} 缺少 spillAllRegsToCanonical`);
    assert.notEqual(iInv, -1, `${label} 缺少 invalidateRegs`);
    assert.notEqual(iReload, -1, `${label} 缺少 reloadAllRegsFromCanonical`);
    assert.notEqual(iVerify, -1, `${label} 缺少 verifyProtoRepStoresCoverReload`);
    assert.ok(iSpill < iInv, `${label}: spill 必须在 invalidate 之前`);
    assert.ok(iInv < iReload, `${label}: reload 必须在 invalidate 之后`);
    assert.ok(iReload < iVerify, `${label}: verify 必须在 reload 之后`);
    return body;
  };
  for (const [sig, label] of [
    ['void FnEmit::emitShiftReg(const Insn& in) {', 'emitShiftReg'],
    ['void FnEmit::emitShldShrd(const Insn& in) {', 'emitShldShrd'],
    ['void FnEmit::emitCmpxchg(const Insn& in) {', 'emitCmpxchg'],
  ]) {
    const body = siteOrder(sig, label);
    // D 分支前 spill、非 D 仍 flushRegs（不改变 U/old 形状）。
    assert.match(body, /if \(dabi_\)\s*spillAllRegsToCanonical\(\);\s*else\s*flushRegs\(\);/,
      `${label}: 必须是 D spill / 非 D flushRegs 二选一`);
    assert.match(body, /verifyProtoRepStoresCoverReload\(in\.ea, spill_begin, spill_end, reload_begin, reload_end,\s*"midblock"\)/,
      `${label}: 新站点必须带 "midblock" 标签做同形 IR 检查`);
  }

  // emitString：scas/cmps D 路径（从 `st_pre_s` 标记起；rep movs/stos 的 D 合并点另走既有 reload）。
  const str = braceBody(code, 'void FnEmit::emitString(const Insn& in) {');
  const scasAt = str.indexOf('const std::string pre = "st_pre_s" + id');
  assert.notEqual(scasAt, -1, 'emitString 里找不到 scas/cmps 段');
  const scas = str.slice(scasAt);
  const sSpill = scas.indexOf('spillAllRegsToCanonical()');
  const sInv = scas.indexOf('invalidateRegs()');
  const sReload = scas.indexOf('reloadAllRegsFromCanonical()');
  const sVerify = scas.indexOf('verifyProtoRepStoresCoverReload(');
  const sStore = scas.indexOf('storeReg(1,');
  assert.notEqual(sSpill, -1, 'scas/cmps 缺少 spillAllRegsToCanonical');
  assert.notEqual(sInv, -1, 'scas/cmps 缺少 invalidateRegs');
  assert.notEqual(sReload, -1, 'scas/cmps 缺少 reloadAllRegsFromCanonical');
  assert.notEqual(sVerify, -1, 'scas/cmps 缺少 verifyProtoRepStoresCoverReload');
  assert.ok(sSpill < sInv, 'scas/cmps: spill 必须在 invalidate 之前');
  assert.ok(sInv < sReload, 'scas/cmps: reload 必须在 invalidate 之后');
  assert.ok(sReload < sVerify, 'scas/cmps: verify 必须在 reload 之后');
  assert.ok(sVerify < sStore, 'scas/cmps: reload/verify 必须在后续 storeReg(ECX/ESI/EDI) 之前');
  assert.match(scas, /verifyProtoRepStoresCoverReload\(in\.ea, spill_begin, spill_end, reload_begin, reload_end,\s*"midblock"\)/,
    'scas/cmps 必须带 "midblock" 标签做同形 IR 检查');
  assert.equal((code.match(/"midblock"/g) ?? []).length, 4,
    '新 midblock 调用点应恰好 4 处（shift / shld / cmpxchg / scas-cmps）');

  // 原有 rep 守卫保留、未删弱：仍传 "rep"，仍做 store ⊇ reload / 空 reload fail。
  assert.match(code, /verifyProtoRepStoresCoverReload\(in\.ea, rep_store_begin, rep_store_end,\s*rep_load_begin, rep_load_end, "rep"\)/,
    'rep 站点的既有同形检查必须保留（tag="rep"）');
  const verify = braceBody(
    code,
    'void FnEmit::verifyProtoRepStoresCoverReload(std::uint32_t ea, std::size_t store_begin,',
  );
  assert.match(verify, /load_mask == 0/, '空 reload 集必须继续 fail');
  assert.match(verify, /load_mask & ~store_mask/, 'store ⊇ reload 的判据不得删除');
});

test('既有丢失 fail / 9 槽 live-out / EIP 语义未删', () => {
  const load = braceBody(code, 'std::string FnEmit::loadReg(int index) {');
  assert.match(load, /closure register value lost/, 'loadReg 的 closure register value lost fail 必须保留');
  const commit = braceBody(code, 'void FnEmit::dabiCommitAndReturn(const std::string& target) {');
  assert.match(commit, /live-out value lost to mid-block invalidation/, 'live-out value lost fail 必须保留');
  assert.match(commit, /live-out payload lost to mid-block invalidation/, 'live-out payload lost fail 必须保留');
  const outs = braceBody(code, 'std::vector<int> FnEmit::protoLiveOutSlots() const {');
  assert.match(outs, /if \(dabi_closure_\)\s*\{\s*for \(int i = 0; i < 9; \+\+i\) outs\.push_back\(i\);/,
    'D closure 的 live-out 仍是固定 9 槽');
  assert.match(commit, /protoGep\("%st", 36\)/, 'EIP 仍写 canonical 的 %st+36');
  assert.match(commit, /store i32 " \+ target \+ ", ptr " \+ eip_g/, 'EIP 写入仍是 target');
});

test('lock cmpxchg 根不进 CMake 的 --proto-dabi 列表（只在 roots 里给 probe）', () => {
  assert.match(cmakeSource, /add_executable\(lift-proto-c2-midblock-lifted/, 'CMake 必须有 C2-2 夹具 target');
  assert.match(
    cmakeSource,
    /add_test\(NAME proto-c2-midblock-lifted COMMAND lift-proto-c2-midblock-lifted\)/,
    'CMake 必须有顶层 CTest proto-c2-midblock-lifted',
  );
  const listAt = cmakeSource.lastIndexOf(
    '--proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401600,0x401700',
  );
  assert.notEqual(listAt, -1, '找不到 C2-2 夹具的 --proto-dabi 根列表');
  assert.doesNotMatch(
    cmakeSource.slice(listAt, listAt + 120),
    /0x401500/,
    '--proto-dabi 列表不得含 lock cmpxchg 根 0x401500（C2-4 之前必须仍归 atomic）',
  );
  assert.doesNotMatch(rootsSource, /^0x401500$/m, '夹具 roots 文件不得含 lock cmpxchg 根 0x401500');
  assert.match(rootsProbeSource, /^0x401500$/m, 'probe roots 文件必须含 0x401500（probe 才能演示 atomic skip）');
});
