/** @env pure @kind gate @why D 体根块有自环/回边时若不走 proto phi（仍按"根块无前驱"读入口值），回边读到的是入口值 ⇒ 0x4942C0 的字符串扫描挂死，且生成期不会报错 */
/**
 * `apps/emulator-lift/src/gen/lift_gen_emit.cpp` 的 **D 体根块 proto phi 源码形态守卫**
 * （纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * 父级裁决的不变量：`--proto-dabi` 闭包（D 体）里，根块若有 guest 前驱（自环 / 回边），
 * 它除 synthetic entry（`entry_pdabi` → `bb_<root>`）外还有真实入边 ⇒ 必须有本块 proto phi，
 * 且 phi 的 incoming 必须包含来自 `entry_pdabi` 的边（值为 `%g_<root>_in` 的抽取）。
 * C2-7 intrinsic 根例外：`entry_pdabi` 分支去 `lintr_entry_<root>`，`bb_<root>` 没有这条真实
 * 入边 ⇒ **不能**补 `entry_pdabi → bb_<root>` 假 incoming（否则 LLVM 拒绝）。
 * 旧代码按"根块没有前驱、块首永远用入口值"发射（`block.ea != comp_.root` 才发 proto phi），
 * 根块自环时回边读到的是入口值而不是上一轮出口值（0x4942C0 = 字符串长度扫描，挂死）。
 *
 * ## 改回 / 关掉根块 phi 时为什么它会红
 * - 把 `emitBlock` 的条件改回 `dabi_closure_ && block.ea != comp_.root`（根块走 `emitJoinPhi`）
 *   ⇒ 测试 1 红；生成期 `ROOT-PHI` 检查也会在 `--proto-dabi` 生成时 fail；
 * - 把根块的 `entry_pdabi` 入边删掉 / 不给根块强制进多前驱分支
 *   ⇒ 测试 2 的 `is_root` / `entry_pdabi` / `v1EntryValue(s)` 断言红（LLVM 也会因缺 incoming 拒绝）；
 * - 删掉生成期 `ROOT-PHI` 点名 ⇒ 测试 3 红。
 * ⚠ 这是**源码形状**判据（按标识符与字面量），换写法能绕过；那是一次显式改写，不是静默回归。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const source = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');

/** 只剥 `//` / 块注释（保留字符串字面量：下面的匹配要看到 fail 文案）。 */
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

/** 取签名之后第一对配对 `{}` 的原文（跳过字符串 / 字符字面量里的花括号）。 */
function braceBody(text, signature) {
  const at = text.indexOf(signature);
  assert.notEqual(at, -1, `源文本里找不到签名：${signature}`);
  const open = text.indexOf('{', at + signature.length);
  assert.notEqual(open, -1, `${signature} 没有函数体`);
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
  assert.fail(`${signature} 的花括号不平衡`);
}

const code = stripComments(source);

test('根块也必须走 emitProtoPhi（不再按 block.ea != comp_.root 跳过）', () => {
  const block = braceBody(code, 'void FnEmit::emitBlock(');
  assert.match(
    block,
    /if\s*\(\s*dabi_closure_\s*\)\s*\n\s*emitProtoPhi\(\s*block\.ea\s*\)\s*;\s*\n\s*else\s*\n\s*emitJoinPhi\(\s*block\.ea\s*\)\s*;/,
    'dabi_closure_ 下所有块（含根块）都必须调 emitProtoPhi',
  );
  assert.doesNotMatch(
    block,
    /dabi_closure_\s*&&\s*block\.ea\s*!=\s*comp_\.root/,
    '不许把根块从 proto phi 发射面里排除（根块有回边时这就是静默错值）',
  );
});

test('普通根块 phi 是 9 槽 phi 且含 entry_pdabi 入口值；intrinsic 根不补假 incoming', () => {
  const phi = braceBody(code, 'void FnEmit::emitProtoPhi(');
  assert.match(phi, /const bool is_root = \(block_ea == comp_\.root\);/);
  assert.match(
    phi,
    /preds\.size\(\)\s*==\s*1\s*&&\s*!is_root/,
    '单前驱捷径必须排除根块（根块另有 entry_pdabi 边）',
  );
  assert.match(
    phi,
    /if\s*\(\s*is_root\s*&&\s*!dabiIntrinsicRoot\(\)\s*\)\s*incoming\.push_back\(Incoming\{0u, "entry_pdabi", true\}\);/,
    '普通根块的 entry_pdabi incoming 保留；C2-7 intrinsic 根必须被排除',
  );
  assert.match(phi, /if\s*\(\s*inc\.entry\s*\)\s*\{\s*v\s*=\s*v1EntryValue\(\s*s\s*\)\s*;/);
  assert.match(phi, /proto_phi_blocks_\.insert\(block_ea\);/);
});

test('生成期守卫：根块有前驱却没发 proto phi 必须 fail 点名', () => {
  assert.match(
    code,
    /std::set<std::uint32_t>\s+proto_phi_blocks_;/,
    '必须记录实际发过 proto phi 的块',
  );
  const run = braceBody(code, 'std::string FnEmit::run()');
  assert.match(run, /rpit\s*!=\s*preds_\.end\(\)\s*&&\s*!rpit->second\.empty\(\)/);
  assert.match(run, /proto_phi_blocks_\.count\(comp_\.root\)\s*==\s*0/);
  assert.match(run, /fail\("proto-dabi v1: ROOT-PHI: root bb_/);
});
