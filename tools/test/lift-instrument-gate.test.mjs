/** @env pure @kind gate @why `LIFT_INSTRUMENT` 的编译期门被删 / `frame_watch` 漏项 / OFF 档读数变回静默零表 —— OFF 不进默认门禁，删掉一处就是发布二进制静默回归 */
/**
 * `LIFT_INSTRUMENT` / `frame_watch` 的**源码形态守卫**（纯文本，不构建、不跑 exe）。
 *
 * ## 为什么需要它
 * `LIFT_INSTRUMENT=OFF` 不进默认 CTest（OFF 档按 CMake 缺省 `LIFT_BUILD_TESTS=OFF` 只构建产品），
 * 所以下面三类回归**没有任何运行期门禁**能发现：
 * ① 某个 `if constexpr (lift::kInstrument)` / `#if LIFT_INSTRUMENT` 被删 ⇒ release 二进制悄悄背上
 *    每派发 / 每 shim 仪器，**没有任何症状**；
 * ② `frame_watch` 漏了 `frame_log_on` / `vfsTimingOn()` ⇒ `--frame-log` / `LIFT_VFS_TIMING`
 *    被接受却 0 行（静默失效）；
 * ③ OFF 档 `--profile` / `--frame-log` 又变回“接受但给零表” ⇒ “以为在量、其实没量”。
 *
 * ## 它守不了什么（诚实边界）
 * ① 它不判 `lift::kInstrument` 的真实取值（那是构建宏，OFF 构建在 §门禁里另跑）；
 * ② 它不判函数体语义，只按**源码形状**判（改名 / 换写法能绕过 —— 但那是一次显式决定，不是静默回归）；
 * ③ 它不替代 `aot-token-summary` 的 `--frame-log` 行数断言（那是运行期证据）。
 *
 * 判据来源：`.tmp/lift-eff/shim-boundary-design.md` §3 / §4.3、`review-boundary.md` §4.1。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const read = (rel) => fs.readFileSync(new URL(rel, ROOT), 'utf8');

const HEADER = 'apps/emulator-lift/src/core/lift_instrument.h';
const CMAKE = 'apps/emulator-lift/CMakeLists.txt';
const AOT_RUN = 'apps/emulator-lift/src/aot/aot_run.cpp';
const AOT_APP = 'apps/emulator-lift/src/entry/run_app.cpp';
const AOT_HOST_CPP = 'apps/emulator-lift/src/aot/aot_host.cpp';
const LIFT_ABI = 'apps/emulator-lift/src/aot/lift_abi.cpp';
const SHIMS_H = 'apps/emulator-lift/src/core/shims.h';

/** [from, at) 里最后一次 `#if LIFT_INSTRUMENT` 是否晚于最后一次 `#endif`（= needle 在门内）。 */
function assertPreprocessorGated(text, needle, label) {
  const at = text.indexOf(needle);
  assert.ok(at >= 0, `${label}: 找不到 \`${needle}\``);
  const before = text.slice(0, at);
  const open = before.lastIndexOf('#if LIFT_INSTRUMENT');
  const close = before.lastIndexOf('#endif');
  assert.ok(open >= 0 && open > close, `${label}: \`${needle}\` 必须在 \`#if LIFT_INSTRUMENT\` 内`);
}

/** needle 之前 `window` 个字符里必须出现 gate（用于 `if constexpr` 包住的短块）。 */
function assertConstexprGated(text, needle, label, window = 600) {
  const at = text.indexOf(needle);
  assert.ok(at >= 0, `${label}: 找不到 \`${needle}\``);
  const before = text.slice(Math.max(0, at - window), at);
  assert.match(before, /if constexpr \(lift::kInstrument\)/, `${label}: \`${needle}\` 必须在 if constexpr (lift::kInstrument) 内`);
}

test('LIFT_INSTRUMENT 头：缺省 OFF（CMake 显式定义优先）+ kInstrument 的唯一判据', () => {
  const text = read(HEADER);
  assert.match(text, /#ifndef LIFT_INSTRUMENT\s*\n#\s*define LIFT_INSTRUMENT 0/);
  assert.match(text, /inline constexpr bool kInstrument = \(LIFT_INSTRUMENT != 0\);/);
});

test('CMake：目录级宏 + 缺省恒 OFF + 显式 -D 可覆盖 + LIFT_BUILD_TESTS 硬闸', () => {
  const text = read(CMAKE);
  // ★ 缺省**恒 OFF**：⛔ 不许再按 `CMAKE_BUILD_TYPE` 推断（体验构建也是 RelWithDebInfo）。
  assert.ok(!/CMAKE_BUILD_TYPE STREQUAL "Release"/.test(text), 'LIFT_INSTRUMENT 缺省不许再按 CMAKE_BUILD_TYPE 推');
  assert.match(text, /option\(LIFT_INSTRUMENT[\s\S]*?\n    OFF\)/);
  // ★ 目录级（不是某个 target 的 PUBLIC 定义）：覆盖 core / runtime / aot / gen / tests。
  assert.match(text, /add_compile_definitions\(LIFT_INSTRUMENT=\$<BOOL:\$\{LIFT_INSTRUMENT\}>\)/);
  // ★ OFF ⇒ 测试缺省 OFF（只构建产品）；显式 -DLIFT_BUILD_TESTS=ON 由 CMake 命令行覆盖。
  assert.match(text, /if\(LIFT_INSTRUMENT\)\s*\n\s*set\(_LIFT_BUILD_TESTS_DEFAULT ON\)\s*\nelse\(\)\s*\n\s*set\(_LIFT_BUILD_TESTS_DEFAULT OFF\)/);
  assert.match(text, /option\(LIFT_BUILD_TESTS[^\n]*\$\{_LIFT_BUILD_TESTS_DEFAULT\}\)/);
  // ★ 硬闸：测试需要仪器 ⇒ `LIFT_BUILD_TESTS=ON` + `LIFT_INSTRUMENT=OFF` 必须 configure 期红。
  assert.match(text, /if\(LIFT_BUILD_TESTS AND NOT LIFT_INSTRUMENT\)\s*\n\s*message\(FATAL_ERROR/);
  assert.match(text, /LIFT_BUILD_TESTS=ON requires LIFT_INSTRUMENT=ON/);
});

test('frame_watch 表达式 + 帧体位置（!running 之前，唯一一次调用）', () => {
  const text = read(AOT_RUN);
  const compact = text.replace(/\s+/g, ' ');
  assert.ok(
    compact.includes(
      'const bool frame_watch = frame_log_on || prof_.on || win_.on || frame_prof_.on || lift::ageInsnProfileActive() || lift::vfsTimingOn();',
    ),
    'frame_watch 必须含 frame_log_on / prof_.on / win_.on / frame_prof_.on / ageInsnProfileActive() / vfsTimingOn()',
  );
  const call = 'if (frame_readout_wanted_) logPresentedFrames();';
  const at = text.indexOf(call);
  assert.ok(at >= 0, '帧体调用必须是 `if (frame_readout_wanted_) logPresentedFrames();`');
  assertConstexprGated(text, call, '帧体');
  // 唯一一次 `logPresentedFrames();`（⛔ 不许再出现常开调用）。
  assert.equal((text.match(/logPresentedFrames\(\);/g) || []).length, 1);
  // 顺序：仍在 `!cpu_.running` 之前（末帧读数不能丢）。
  const notRunning = text.indexOf('if (!cpu_.running) {', at);
  assert.ok(notRunning > at, 'logPresentedFrames() 必须在 !cpu_.running 之前');
});

test('beginWindow 运行中开窗 ⇒ frame_readout_wanted_ = true', () => {
  const text = read(AOT_HOST_CPP);
  const start = text.indexOf('bool AotHost::beginWindow(const char* label) {');
  assert.ok(start >= 0);
  const body = text.slice(start, start + 3000);
  assert.ok(body.includes('frame_readout_wanted_ = true;'), 'beginWindow 成功后必须置 frame_readout_wanted_');
});

test('aot_app.cpp（runApp）：OFF 档 --profile / --frame-log 都 exit 2 并点名 LIFT_INSTRUMENT', () => {
  const text = read(AOT_APP);
  const start = text.indexOf('if constexpr (!lift::kInstrument) {');
  assert.ok(start >= 0);
  const block = text.slice(start, start + 3000);
  assert.ok(block.includes('run_opts.profile'), 'OFF 档必须拒绝 --profile');
  assert.ok(block.includes('run_opts.frame_log'), 'OFF 档必须拒绝 --frame-log');
  assert.ok(block.includes('return 2;'), 'OFF 档必须 exit 2');
  assert.ok(block.includes('LIFT_INSTRUMENT=ON'), '拒绝文案必须点名 LIFT_INSTRUMENT=ON');
  // 帮助文本也写清（人照它改；两行是相邻字符串字面量，允许跨行匹配）。
  assert.match(text, /--profile[\s\S]{0,160}?LIFT_INSTRUMENT=ON/);
  assert.match(text, /--frame-log[\s\S]{0,160}?LIFT_INSTRUMENT=ON/);
});

test('OFF 档读数打 n/a 并点名，不给零表', () => {
  const host = read(AOT_HOST_CPP);
  const app = read(AOT_APP);
  assert.match(host, /dispatch  : total=n\/a（LIFT_INSTRUMENT=OFF/);
  assert.match(app, /shim-import: generic=n\/a fallback=%llu clock_fast=n\/a peek_fast=n\/a/);
  assert.match(app, /（LIFT_INSTRUMENT=OFF）/);
});

test('热路径计数在门内；called / fallback / clockDirectSlow 恒开', () => {
  const run = read(AOT_RUN);
  assertConstexprGated(run, '++r.dispatches;', '每派发 dispatches');
  assertConstexprGated(run, '++r.shim_calls;', '每 shim shim_calls');
  assertConstexprGated(run, 'profileDispatchSample(ea);', '每派发 profileDispatchSample');

  const abi = read(LIFT_ABI);
  assertPreprocessorGated(abi, 'g_importGeneric.fetch_add(1u', 'g_importGeneric');
  assertPreprocessorGated(abi, 'g_clockFastCalls.fetch_add(1u', 'g_clockFastCalls');
  assertPreprocessorGated(abi, 'g_peekFastCalls.fetch_add(1u', 'g_peekFastCalls');
  assertPreprocessorGated(abi, 'g_clockDirect.fetch_add(1u', 'g_clockDirect');
  // ★ 冷路径**恒开**：不能在 #if 里（否则“闸门在生效”的唯一信号消失）。
  for (const [needle, label] of [
    ['g_importFallback.fetch_add(1u', 'g_importFallback'],
    ['g_clockDirectSlow.fetch_add(1u', 'g_clockDirectSlow'],
  ]) {
    const at = abi.indexOf(needle);
    assert.ok(at >= 0, `${label}: 找不到`);
    const before = abi.slice(0, at);
    assert.ok(
      before.lastIndexOf('#if LIFT_INSTRUMENT') <= before.lastIndexOf('#endif'),
      `${label} 必须恒开（⛔ 不在 #if LIFT_INSTRUMENT 内）`,
    );
  }

  const shims = read(SHIMS_H);
  assertPreprocessorGated(shims, 'call_count))', 'call_count fetch_add');
  // ★ `called` 的 store 必须在 #if 之外（OFF 档缺口清单靠它）。
  const calledAt = shims.indexOf('d.called)).store(true');
  assert.ok(calledAt >= 0, 'called store 不见了');
  const beforeCalled = shims.slice(0, calledAt);
  assert.ok(
    beforeCalled.lastIndexOf('#if LIFT_INSTRUMENT') <= beforeCalled.lastIndexOf('#endif'),
    'ShimDef::called 的 store 必须恒开（⛔ 不在 #if LIFT_INSTRUMENT 内）',
  );
});

test('lift-gen 不认 LIFT_INSTRUMENT / 不加新 flag', () => {
  for (const rel of [
    'apps/emulator-lift/src/gen/lift_gen.cpp',
    'apps/emulator-lift/src/gen/lift_gen_emit.cpp',
    'apps/emulator-lift/src/gen/lift_gen_emit.h',
  ]) {
    const text = read(rel);
    assert.ok(!text.includes('LIFT_INSTRUMENT'), `${rel} 不许出现 LIFT_INSTRUMENT（ON/OFF 的 .ll 必须逐字节相同）`);
    assert.ok(!text.includes('--instrument'), `${rel} 不许新增 instrument flag`);
  }
  const cmake = read(CMAKE);
  assert.ok(!/lift-gen[^\n]*--instrument/.test(cmake), 'CMake 不许给 lift-gen 加 instrument flag');
});
