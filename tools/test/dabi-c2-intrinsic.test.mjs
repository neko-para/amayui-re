/** @env pure @kind gate @why C2-7 若把 intrinsic 根改回全拒 / 单根半开、D 入口不发 lintr_entry_ 分支、memmove 之前就读 [esp]、D 分支发 U ret i32 而不走 dabiCommitAndReturn、忘记置 used_intrinsic_memcpy 导致缺 llvm.memmove declare、或 D intrinsic 块不复位块状态，会静默生成错入口 / 缺 declare / 读到上一块缓存（默认档无运行期判据能抓住 source 形状失效） */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` / CMake / 夹具 / 入库件注释的
 * **C2-7 intrinsic `_memcpy` D 根入口源码守卫**（纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * - intrinsic 门：`dabiUnsupportedReason` 与 `run()` 的二次检查都是 **closure-only 放行**
 *   （`!closure` 保留原拒因 `intrinsic root is out of scope`）；⛔ 不变成新的非 root host entry。
 * - D 根入口：`finalizeProtoV1` 的 `entry_pdabi` 根分支对 intrinsic 根去 `lintr_entry_<root>`
 *   （不是 `bb_<root>`；guest 根块 `bb_<root>` 仍照发）；`emitProtoPhi` 不给它补
 *   `entry_pdabi → bb_<root>` 的假 incoming。
 * - D intrinsic 块：不是 `emitBlock` 的 guest 块 ⇒ 自己复位
 *   `trapped_` / `seeded_` / `written_this_block_` + `invalidateRegs()`（清 reg_cache_/st_gep_）；
 *   读 `[esp+4/8/12]` 做 `llvm.memmove`，**memmove 之后**才 `loadAt(esp)` 读返回地址；
 *   `storeReg(0, dst)` / `storeReg(4, esp+4)` + `dabiCommitAndReturn(resume)`；⛔ 不发 U `ret i32`。
 * - `stats_->used_intrinsic_memcpy` 在 D / U 两形都置位（不只在 U），并确认
 *   `declare void @llvm.memmove...` 只由该标志注入；D 形不得丢 O / `%g_out` 失败面。
 * - U 旧体形状不变（直接 store `%st` + `ret i32 resume`）。
 * - 入库件 `aot/intrinsics.txt`：注释更新为 U / D 两形（表条目 / 根清单不变：唯一 `pe-sha256`、
 *   唯一 `ea`）。
 * - 夹具 / CMake / 专属 intrinsics 表 / roots / stub / PE 工具注册（顶层无条件 CTest；缺 clang/node
 *   SKIP 77；PE 工具逐字节写，无 PE 签名字面量 / 无第二处节表解析；直接调 `@g_*` 前
 *   `lift_proto_host`）。
 * - ⛔ 不锁定 C1b / 其它未来门；本批不需要 full-flag 扩展（intrinsic 只改 EAX/ESP，EFLAGS 保持
 *   入口当前值，不 materialize）。
 *
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 * 运行期语义 + 生成 IR 形状由 `tests/proto_c2_intrinsic_lifted.cpp`（合成 PE CTest
 * `proto-c2-intrinsic-lifted`）验证。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const CMAKE = ['apps/emulator-lift/CMakeLists.txt', 'apps/emulator-lift/tests/CMakeLists.txt'];
const INTRINSICS = 'apps/emulator-lift/aot/intrinsics.txt';
const TABLE = 'apps/emulator-lift/tests/ir/intrinsics_c2_intrinsic.txt';
const ROOTS = 'apps/emulator-lift/tests/ir/roots_c2_intrinsic.txt';
const FIXTURE = 'apps/emulator-lift/tests/proto_c2_intrinsic_lifted.cpp';
const STUB = 'apps/emulator-lift/tests/ir/lift_c2_intrinsic_stub.cpp';
const PE_TOOL = 'tools/make-c2-intrinsic-pe.mjs';

const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const cmakeSource = CMAKE.map((rel) => fs.readFileSync(new URL(rel, ROOT), 'utf8')).join('\n');
const intrinsics = fs.readFileSync(new URL(INTRINSICS, ROOT), 'utf8');
const tableSource = fs.readFileSync(new URL(TABLE, ROOT), 'utf8');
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

test('intrinsic 门 closure-only 放行；!closure 保留原拒因；不变成非 root entry', () => {
  const dUnsupported = braceBody(code, 'std::string dabiUnsupportedReason(bool closure) const {');
  assert.match(
    dUnsupported,
    /if \(structure_\.intrinsic_roots\.count\(comp_\.root\) != 0 && !closure\)\s*return "intrinsic root is out of scope";/,
    'C2-7：intrinsic 根门必须 closure-only 放行、!closure 保留原拒因；⛔ 不半开单根',
  );
  assert.doesNotMatch(
    dUnsupported,
    /if \(structure_\.intrinsic_roots\.count\(comp_\.root\) != 0\) return "intrinsic root is out of scope";/,
    '不得保留无条件 intrinsic 拒因（单根半开 / 第二套门）',
  );
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.match(
    run,
    /if \(structure_\.intrinsic_roots\.count\(comp_\.root\) != 0 && !dabi_closure_\) \{\s*fail\("proto-dabi: intrinsic root is out of scope"\);/,
    'run() 二次检查必须同口径 closure-only（!closure 仍点名 fail）',
  );
  assert.doesNotMatch(
    run,
    /if \(structure_\.intrinsic_roots\.count\(comp_\.root\) != 0\) \{\s*fail\("proto-dabi: intrinsic root is out of scope"\);/,
    'run() 不得保留无条件 intrinsic 拒因',
  );
  // 根入口仍只靠一个内建块；不是新的 host entry：没有额外的 `@lift_intrinsic...` 定义。
  assert.doesNotMatch(code, /@"?lift_intrinsic/, '⛔ 不得造新 host entry（intrinsic 是 root-entry 内部快路径）');
});

test('D 根入口分支去 lintr_entry_<root>；guest 根块 bb_<root> 仍照发；phi incoming 不造假边', () => {
  const fin = braceBody(code, 'void FnEmit::finalizeProtoV1() {');
  assert.match(
    fin,
    /pre \+= "  br label %" \+ \(dabiIntrinsicRoot\(\) \? \("lintr_entry_" \+ hx\) : \("bb_" \+ hx\)\) \+ "\\n\\n";/,
    'D 根分支必须对 intrinsic 根去 `lintr_entry_<root>`、其它根仍 `bb_<root>`',
  );
  const helper = braceBody(code, 'bool dabiIntrinsicRoot() const {');
  assert.match(helper, /dabi_ && dabi_closure_ && structure_\.intrinsic_roots\.count\(comp_\.root\) != 0/,
    'dabiIntrinsicRoot 必须限定 D closure 的 intrinsic 单元根');
  const phi = braceBody(code, 'void FnEmit::emitProtoPhi(std::uint32_t block_ea) {');
  assert.match(
    phi,
    /if \(is_root && !dabiIntrinsicRoot\(\)\) incoming\.push_back\(Incoming\{0u, "entry_pdabi", true\}\);/,
    'intrinsic 根的 prelude 不去 bb_<root> ⇒ 不得补 entry_pdabi incoming（否则 LLVM 拒绝）',
  );
  // guest 根块仍按 EA 升序发射（`run()` 的 blocks 循环未删）。
  const run = braceBody(code, 'std::string FnEmit::run() {');
  assert.match(run, /for \(const auto& kv : comp_\.blocks\) \{\s*put\("\\n"\);\s*emitBlock\(kv\.second\);/,
    'guest 根块 bb_<root> 仍须照发（内部边 / 目标形态）');
});

test('D intrinsic 块状态复位；memmove 后读 [esp]；storeReg EAX/ESP + dabiCommitAndReturn；无 U ret i32', () => {
  const fn = braceBody(code, 'void FnEmit::emitIntrinsicMemcpyEntry(std::uint32_t root) {');
  // 块状态复位必须在 label + loadReg 之前（不是 emitBlock 的 guest 块）。
  const iReset = fn.indexOf('written_this_block_ = 0;');
  const iInv = fn.indexOf('invalidateRegs();');
  const iLabel = fn.indexOf('put("lintr_entry_" + hexEa(root) + ":\\n");');
  const iEsp = fn.indexOf('const std::string esp = loadReg(4);');
  assert.ok(iReset !== -1 && iInv !== -1 && iLabel !== -1 && iEsp !== -1,
    '缺少 D intrinsic 块状态复位 / label / loadReg');
  assert.ok(iReset < iInv && iInv < iLabel && iLabel < iEsp,
    '必须复位 trapped_/seeded_/written_this_block_ → invalidateRegs → label → loadReg');
  assert.match(fn, /if \(dabi_\) \{\s*trapped_ = false;\s*seeded_ = 0;\s*written_this_block_ = 0;\s*invalidateRegs\(\);/,
    'D intrinsic 块必须建立自己的块状态（不复用上一 guest 块的缓存 / 计数）');
  // memmove 调用之后才读 `[esp]`（两个分支都如此）。
  const iMove = fn.indexOf('call void @llvm.memmove.p0.p0.i32(ptr ');
  assert.notEqual(iMove, -1, '缺少 llvm.memmove 调用');
  const dBranchStart = fn.indexOf('if (dabi_) {', iMove);
  const dBranch = braceAt(fn, fn.indexOf('{', dBranchStart));
  const iStEax = dBranch.indexOf('storeReg(0, dst);');
  const iResume = dBranch.indexOf('const std::string resume = loadAt(esp);');
  const iStEsp = dBranch.indexOf('storeReg(4, esp2);');
  const iCommit = dBranch.indexOf('dabiCommitAndReturn(resume);');
  assert.ok(iStEax !== -1 && iResume !== -1 && iStEsp !== -1 && iCommit !== -1,
    'D 分支缺少 storeReg(0,dst) / loadAt(esp) / storeReg(4,esp2) / dabiCommitAndReturn(resume)');
  assert.ok(dBranchStart !== -1 && iMove < dBranchStart,
    'D 分支必须在 memmove 调用之后（resume 才能读 memmove 后的 [esp]）');
  assert.ok(iStEax < iStEsp && iStEsp < iCommit, '顺序必须是 EAX=dst → ESP+=4 → dabiCommitAndReturn');
  assert.doesNotMatch(dBranch, /ret i32 /, 'D 分支不得发 U 的 ret i32（D 体返回 %g_out）');
  // U 旧体保持：直接 store %st + ret i32 resume。
  assert.match(
    fn,
    /else \{\s*add\("store i32 " \+ dst \+ ", ptr " \+ stGep\(0\) \+ ", align 4"\);\s*\+\+st_store_lines_;\s*const std::string resume = loadAt\(esp\);\s*const std::string esp2 = bin\("add", "i32", esp, "4"\);\s*add\("store i32 " \+ esp2 \+ ", ptr " \+ stGep\(4\) \+ ", align 4"\);\s*\+\+st_store_lines_;\s*add\("ret i32 " \+ resume\);\s*\}/,
    'U 旧体形状必须保持（store %st + ret i32 resume）',
  );
});

test('used_intrinsic_memcpy 两形都置位；declare 只靠它；D 不丢 live-out / 失败面', () => {
  const fn = braceBody(code, 'void FnEmit::emitIntrinsicMemcpyEntry(std::uint32_t root) {');
  // 标志必须在 if/else 之后（两形共同）置位；D 分支内部不得只有它。
  const iIf = fn.indexOf('if (dabi_) {', fn.indexOf('call void @llvm.memmove'));
  const iFlag = fn.indexOf('stats_->used_intrinsic_memcpy = true;');
  assert.ok(iIf !== -1 && iFlag !== -1, '缺少 D/U 分支或 used_intrinsic_memcpy 置位');
  const iElse = fn.indexOf('} else {', iIf);
  assert.notEqual(iElse, -1, '缺少 U 旧体 else 分支');
  const elseBody = braceAt(fn, fn.indexOf('{', iElse + 4));
  const iElseEnd = fn.indexOf(elseBody, iElse) + elseBody.length;
  assert.ok(iFlag > iElseEnd,
    'used_intrinsic_memcpy 必须在 if/else 之后共同置位（D 路径不能只有 U 置位）');
  assert.match(code, /if \(stats->used_intrinsic_memcpy\) \{\s*text \+= "declare void @llvm\.memmove\.p0\.p0\.i32\(ptr, ptr, i32, i1 immarg\)\\n";/,
    'llvm.memmove declare 必须由 used_intrinsic_memcpy 驱动');
  // D 的 live-out / 失败面：commitAndReturn 保留（status 0/BAIL、%g_out 写全槽、slot 丢失 fail）。
  const commit = braceBody(code, 'void FnEmit::dabiCommitAndReturn(const std::string& target) {');
  assert.match(commit, /live-out value lost to mid-block invalidation/,
    'dabiCommitAndReturn 的丢失 fail 面必须保留');
  assert.match(commit, /%full_out|insertvalue %g_/, 'dabiCommitAndReturn 的 %g_out 写回必须保留');
  // 本批不需要 full-flag 扩展：D intrinsic 块不发 materialize / loadEflags。
  assert.doesNotMatch(fn, /materialize\(|loadEflags\(/,
    'C2-7 不需要 full-flag 扩展（intrinsic 不改 EFLAGS；不得在这里 materialize / 读 flags）');
});

test('aot/intrinsics.txt 注释更新为 U/D 两形；表条目 / 根清单不变', () => {
  assert.match(intrinsics, /D 形（`--proto-dabi` closure body）/, '说明必须写 D 形入口');
  assert.match(intrinsics, /U 旧体/, '说明必须写 U 旧体入口');
  assert.match(intrinsics, /dabiCommitAndReturn\(resume\)/, '说明必须写 D 的 dabiCommitAndReturn');
  assert.match(intrinsics, /不新建根 \/ 选择清单/,
    '说明必须明确不新建根 / 选择清单');
  assert.doesNotMatch(intrinsics, /只从 `switch`\s*$|发射形状只有一处/,
    '不得保留"只有 U switch 进点 / 发射形状只一处"的旧注释');
  // 表本身：唯一 pe-sha256 / 唯一 ea，且就是真实 `_memcpy` 根（条目不变）。
  assert.equal((intrinsics.match(/^pe-sha256 /gm) ?? []).length, 1, 'pe-sha256 必须唯一');
  assert.equal((intrinsics.match(/^ea /gm) ?? []).length, 1, 'ea 条目必须唯一（根清单不变）');
  assert.match(
    intrinsics,
    /^pe-sha256 1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134$/m,
    '真实 PE 的 pe-sha256 不得改动',
  );
  assert.match(
    intrinsics,
    /^ea 0x004E74B0 memcpy cdecl dst=esp\+4,src=esp\+8,n=esp\+12 eax$/m,
    '真实 `_memcpy` 根条目不得改动',
  );
});

test('夹具/CMake/专属表/roots/stub/PE 工具注册（顶层无条件 CTest；缺 clang/node SKIP 77）', () => {
  assert.match(cmakeSource, /add_executable\(lift-proto-c2-intrinsic-lifted/, 'CMake 必须有 C2-7 夹具 target');
  assert.match(
    cmakeSource,
    /add_test\(NAME proto-c2-intrinsic-lifted COMMAND lift-proto-c2-intrinsic-lifted\)/,
    'CMake 必须有顶层 CTest proto-c2-intrinsic-lifted',
  );
  assert.match(cmakeSource, /--proto-dabi 0x401000,0x401100,0x401200/,
    'CMake --proto-dabi 必须列 3 个 root（>1 ⇒ closure）');
  assert.match(cmakeSource, /--intrinsics "\$\{CMAKE_CURRENT_SOURCE_DIR\}\/tests\/ir\/intrinsics_c2_intrinsic\.txt"/,
    'CMake 必须用专属 intrinsics 表（不碰真实 aot/intrinsics.txt 条目）');
  assert.match(cmakeSource, /LIFT_C2_INTRINSIC_LL=/, '夹具编译期必须注入生成 IR 路径（IR 形状断言）');
  assert.match(cmakeSource, /lift_c2_intrinsic_stub\.cpp/, '缺工具链时必须链 stub');
  assert.match(tableSource, /^pe-sha256 [0-9a-f]{64}$/m, '专属表必须有 pe-sha256');
  assert.match(tableSource, /^ea 0x00401000 memcpy cdecl dst=esp\+4,src=esp\+8,n=esp\+12 eax$/m,
    '专属表的 EA 必须是合成 PE 的 root');
  assert.match(tableSource, /与入库件 `aot\/intrinsics.txt` 是两份表/, '专属表必须说明它是夹具表');
  for (const ea of ['0x401000', '0x401100', '0x401200']) {
    assert.match(rootsSource, new RegExp(`^${ea}$`, 'm'), `roots 文件必须含 ${ea}`);
  }
  assert.match(fixtureSource, /LIFT_SKIP\("synthetic PE C2-7 intrinsic fixture not generated/,
    '缺工具链必须 SKIP(77)');
  assert.match(fixtureSource, /lift_proto_host\(&cpu\)/, '直接调 @g_* 前必须 lift_proto_host 设 HostCtx.cpu');
  assert.match(fixtureSource, /LIFT_CHECK\(h->cpu == &cpu\)/, '夹具必须确认 HostCtx.cpu 已设');
  assert.match(fixtureSource, /overlap/, '夹具必须覆盖重叠');
  assert.match(fixtureSource, /return-address-overwritten/, '夹具必须覆盖返回地址被 dst 改写');
  assert.match(fixtureSource, /0x80000000u \| kBadRetEa/, '夹具必须断言重写后的 resume / BAIL status');
  assert.match(fixtureSource, /declare void @llvm\.memmove/, '夹具必须断言 memmove declare');
  assert.match(fixtureSource, /call void @llvm\.memmove\.p0\.p0\.i32/, '夹具必须断言 memmove 调用');
  assert.match(fixtureSource, /ret i32 /, '夹具必须断言 D 体没有 U 的 ret i32');
  assert.match(fixtureSource, /br label %lintr_entry_401000/, '夹具必须断言 D 根分支去 lintr_entry');
  assert.match(fixtureSource, /pd_v1_commit_/, '夹具必须断言走 dabiCommitAndReturn');
  for (const ea of ['0x401000', '0x401100', '0x401200']) {
    assert.match(stubSource, new RegExp(`g_${ea.slice(2)}`), `stub 必须提供 g_${ea.slice(2)}`);
  }
  assert.match(peTool, /make-c2-intrinsic-pe\.mjs/, 'PE 工具必须自报名字');
  assert.match(peTool, /writeUInt32LE/);
  assert.doesNotMatch(peTool, /'PE\\0\\0'/, 'PE 工具不得出现 PE 签名字面量（ledger.test.mjs 守卫）');
  assert.doesNotMatch(peTool, /readUInt32LE\(0x3c\)/, 'PE 工具不得出现第二处 PE 节表解析');
});
