/** @env pure @kind gate @why D 体 HANDOFF 来源分类若被静默抹平（全落 Other）或计数不再 opt-in，S1 的"按来源看残差"与 S2 的环闸口计数就变成假读数，而默认档不会报错 */
/**
 * `apps/emulator-lift` 的 **D 体 HANDOFF 来源分类（S1）源码形态守卫**（纯文本，不构建、不跑 exe）。
 *
 * ## 它守什么
 * 父级裁决 S1：`emitProtoHandoffImpl` 是 D 体所有 HANDOFF 的**唯一 funnel**；每个站点按来源带
 * `HandoffKind`（hook / dyn / resume_d2d / resume_shell / resume_du / cycle_keep / other），
 * 在 funnel 处发一次 `@lift_proto_handoff(host, i32 kind)`；运行期只走 `LIFT_PROTO_DABI_STATS`
 * 的 opt-in 计数（默认 0 输出 / 0 原子写），生成期另有静态站点计数（一次性读数）。
 *
 * ## 改坏时为什么它会红
 * - 把任一调用点的 `HandoffKind::ResumeD2d` / `ResumeShell` / `ResumeDu` / `Dyn` / `Hook` 改回
 *   `Other` 或删掉 ⇒ 对应断言红（来源分桶被静默抹平）；
 * - 把 `@lift_proto_handoff` 挪出 funnel / 多发一次 / 直接写 `g_proto_ctr` ⇒ funnel 断言红；
 * - 删掉 `protoCount` 的 `stats` 门或把统计打印挪出 `protoStatsEnabled()` 门 ⇒ 默认档输出断言红。
 * ⚠ 这是**源码形状**判据；运行期真值以 `--stats` 读数与 ON 全闭包指纹为准。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const EMIT = 'apps/emulator-lift/src/gen/lift_gen_emit.cpp';
const EMIT_H = 'apps/emulator-lift/src/gen/lift_gen_emit.h';
const ABI = 'apps/emulator-lift/src/aot/lift_abi.cpp';
const APP = 'apps/emulator-lift/src/entry/run_app.cpp';
const emit = fs.readFileSync(new URL(EMIT, ROOT), 'utf8');
const emitH = fs.readFileSync(new URL(EMIT_H, ROOT), 'utf8');
const abi = fs.readFileSync(new URL(ABI, ROOT), 'utf8');
const app = fs.readFileSync(new URL(APP, ROOT), 'utf8');

/** 只剥 `//` / 块注释（保留字符串字面量：下面的匹配要看到 IR 文本与 printf 文案）。 */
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

const code = stripComments(emit);

test('S1：HandoffKind 7 类，生成期按类站点计数在唯一 funnel 里自增', () => {
  const enumBody = braceBody(emitH, 'enum class HandoffKind');
  for (const k of ['Hook', 'Dyn', 'ResumeD2d', 'ResumeShell', 'ResumeDu', 'CycleKeep', 'Other']) {
    assert.match(enumBody, new RegExp(`\\b${k}\\b`), `HandoffKind 缺少 ${k}`);
  }
  assert.match(emitH, /kHandoffKindCount\s*=\s*7/);
  assert.match(emitH, /proto_dabi_handoff_sites\[kHandoffKindCount\]/);
  const body = braceBody(code, 'void FnEmit::emitProtoHandoffImpl(');
  assert.match(code, /void FnEmit::emitProtoHandoffImpl\(const std::string& target_operand, HandoffKind kind\)/, 'funnel 必须接收 HandoffKind');
  assert.match(body, /proto_dabi_handoff_sites\[static_cast<int>\(kind\)\]/, '生成期站点计数必须按 kind 分桶');
  const iStore = body.indexOf('call void @lift_proto_handoff');
  const iRet = body.indexOf('ret %g_');
  assert.notEqual(iStore, -1, 'funnel 必须发 @lift_proto_handoff(host, kind)');
  assert.ok(iStore < iRet, '计数 call 必须在 ret 之前');
  assert.equal((code.match(/call void @lift_proto_handoff/g) || []).length, 1, 'emit 里 @lift_proto_handoff 只能有 1 条 call');
  assert.equal((code.match(/declare void @lift_proto_handoff/g) || []).length, 2, 'declare 必须恰有 support / 每份 header 两处文本');
});

test('S1：目标形状只保留真正的宿主边界 HANDOFF（Hook / Other / CycleKeep）；普通动态/续接不再 HANDOFF', () => {
  // C1b-2+3：D 控制流内化后，普通动态目标走 in-frame ladder、call resume 走
  // local/root/U/stop；这些旧的普通 HANDOFF 种类不再有调用点。
  assert.doesNotMatch(code, /emitProtoHandoff\([^)]*HandoffKind::Dyn/, '普通路径不得再发 Dyn HANDOFF');
  assert.doesNotMatch(code, /emitProtoHandoff\([^)]*HandoffKind::ResumeD2d/);
  assert.doesNotMatch(code, /emitProtoHandoff\([^)]*HandoffKind::ResumeShell/);
  assert.doesNotMatch(code, /emitProtoHandoff\([^)]*HandoffKind::ResumeDu/);
  // 仍必须有的边界 HANDOFF：
  const edge = braceBody(code, 'void FnEmit::emitEdge(');
  assert.match(edge, /emitProtoHandoff\(\s*ea,\s*mustDispatchAt\(ea\)\s*\?\s*HandoffKind::Hook\s*:\s*HandoffKind::Other\s*\)/);
  const cont = braceBody(code, 'void FnEmit::emitProtoContinuation(');
  assert.match(cont, /ProtoTailKind::Boundary[\s\S]*?emitProtoHandoff\(\s*ea,\s*mustDispatchAt\(ea\)\s*\?\s*HandoffKind::Hook\s*:\s*HandoffKind::Other\s*\)/);
  const tryBody = braceBody(code, 'bool FnEmit::tryProtoTailTransfer(');
  assert.match(tryBody, /emitProtoHandoff\(target, HandoffKind::CycleKeep\)/);
  const term = braceBody(code, 'void FnEmit::emitTerminator(');
  assert.match(term, /emitProtoHandoff\(target, HandoffKind::Hook\)/);
});

test('S1：运行期计数 opt-in（LIFT_PROTO_DABI_STATS）；默认 0 输出、0 原子写', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoHandoffImpl(');
  assert.match(body, /call void @\s*lift_proto_handoff/);
  const helper = braceBody(abi, 'extern "C" void lift_proto_handoff(');
  assert.match(helper, /kind/);
  assert.match(helper, /protoCount\(/, '运行期分桶必须走 protoCount 的 stats 门');
  assert.doesNotMatch(helper, /g_proto_ctr\[/, '不许绕过 protoCount 直接写原子');
  assert.doesNotMatch(helper, /printf|fprintf|puts/, 'helper 不许输出');
  const cnt = braceBody(abi, 'inline void protoCount(Ctr c)');
  assert.match(cnt, /if\s*\(\s*!g_proto_host\.stats\s*\)\s*return\s*;/);
  assert.equal((app.match(/proto-dabi-handoff:/g) || []).length, 1, 'proto-dabi-handoff 只许一次性打印');
  const iPrint = app.indexOf('proto-dabi-handoff:');
  const iGate = app.lastIndexOf('if (readout_detail && lift::proto::protoStatsEnabled())', iPrint);
  assert.notEqual(iGate, -1, '打印必须在 protoStatsEnabled() 门内');
  assert.ok(iGate < iPrint);
});

test('S1：生成期静态站点计数是一次性报告（emitModule / emitModuleSplit 都调）', () => {
  assert.match(code, /static void reportProtoDabiHandoffSites\(/);
  const occ = (code.match(/reportProtoDabiHandoffSites\(\*stats\)/g) || []).length;
  assert.equal(occ, 2, 'emitModule 与 emitModuleSplit 都必须调用静态计数报告');
  const rep = braceBody(code, 'static void reportProtoDabiHandoffSites(');
  assert.match(rep, /proto-dabi-handoff-sites:/);
  assert.match(rep, /if\s*\(\s*!stats\.proto_dabi_mode\s*\)\s*return\s*;/);
  assert.equal((rep.match(/fprintf/g) || []).length, 1);
});

test('S2：D-root 尾转 = 直呼 @g_<t>_s(host, mem, %ret_ea, in) + callee out 重装成 caller out 后 ret', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoTailTransferDroot(');
  assert.match(body, /for \(int s = 0; s < 9; \+\+s\)[\s\S]*?insertvalue %g_" \+ hexEa\(target\) \+ "_in /);
  assert.match(body, /loadReg\(s\)/);
  assert.match(body, /"_out @g_" \+ hexEa\(target\) \+[\s\S]{0,80}"_s\(ptr %host, ptr %mem, i32 %ret_ea, %g_"/);
  assert.match(body, /extractvalue %g_" \+ hexEa\(target\) \+ "_out " \+ r \+ ", 1"/);
  assert.match(body, /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out zeroinitializer, i32 " \+ st \+ ", 0"/);
  assert.match(body, /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ o0 \+ ", i32 " \+ dt \+ ", 1"/);
  assert.match(body, /for \(int s = 0; s < 9; \+\+s\)[\s\S]*?insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out/);
  assert.match(body, /ret %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out\)/);
  // ⛔ 尾转不是 D→D：不压返回地址 / 不发 HANDOFF / 不造 status / 不续接本地块。
  assert.doesNotMatch(body, /pushValue/);
  assert.doesNotMatch(body, /HandoffKind/);
  assert.doesNotMatch(body, /1073741824/);
  assert.doesNotMatch(body, /bb_/);
  // 环闸口内目标必须被拒绝（静态边）；call resume 传 check_cycle=false。
  assert.match(body, /if \(check_cycle && protoTailIsCycleSite\(target\)\)[\s\S]*?fail\("proto-dabi tail: target/);
  assert.match(code, /void FnEmit::emitProtoTailTransferDroot\(std::uint32_t target, bool check_cycle\)/);
});

test('S2：环闸口——SCC 集合内站点仍 HANDOFF(CycleKeep)；SCC 图 + 站点账后置条件', () => {
  const tryBody = braceBody(code, 'bool FnEmit::tryProtoTailTransfer(');
  const iCycle = tryBody.indexOf('if (protoTailIsCycleSite(target))');
  const iTail = tryBody.indexOf('emitProtoTailTransferDroot(target)');
  assert.notEqual(iCycle, -1, 'tryProtoTailTransfer 必须先判环闸口');
  assert.notEqual(iTail, -1, 'tryProtoTailTransfer 必须能发 D-root 真转移');
  assert.ok(iCycle < iTail, '环判断必须在真转移之前（否则环站点被转走）');
  assert.match(tryBody, /emitProtoHandoff\(target, HandoffKind::CycleKeep\)/);
  assert.match(tryBody, /proto_tail_skipped_cycle_sites/);
  const convertible = braceBody(code, 'bool FnEmit::protoTailConvertible(');
  assert.match(convertible, /ProtoTailKind::DRoot/);
  assert.match(convertible, /ProtoTailKind::UException/);
  const gate = braceBody(code, 'static std::set<std::uint64_t> computeProtoTailCycleSites(');
  assert.match(gate, /std::function<void\(int\)> strong/);
  assert.match(gate, /comp_size\[c\] > 1/);
  assert.match(gate, /self_loop/);
  assert.match(gate, /proto_tail_cycle_gate_sites = gate\.size\(\)/);
  assert.match(code, /proto_tail_skipped_cycle_sites != stats->proto_tail_cycle_gate_sites/);
  assert.match(code, /proto_tail_droot_sites \+ stats->proto_tail_skipped_cycle_sites !=/);
  const edge = braceBody(code, 'void FnEmit::emitEdge(');
  assert.match(edge, /tryProtoTailTransfer\(ea, false\)/);
  const jcc = braceBody(code, 'void FnEmit::emitJcc(');
  assert.match(jcc, /protoTailTargetKind\(ea\)/);
  assert.match(jcc, /tryProtoTailTransfer\(x\.ea, true\)/);
  const term = braceBody(code, 'void FnEmit::emitTerminator(');
  assert.match(term, /tryProtoTailTransfer\(target, false\)/);
  const rep = braceBody(code, 'static void reportProtoDabiTailSites(');
  assert.match(rep, /proto-dabi-tail:/);
  for (const field of ['candidates-droot=', 'transferred-droot=', 'skipped-cycle=', 'cycle-sccs=']) {
    assert.match(rep, new RegExp(field));
  }
});

test('S2：split 跨份 declare 路线——@lift_d_ / @u_ / @g_ / shim；删除旧符号扫描', () => {
  const split = braceBody(code, 'bool emitModuleSplit(');
  assert.doesNotMatch(split, /part_roots_hex/);
  assert.doesNotMatch(split, /@g_%s_s referenced in part %zu but not /);
  assert.doesNotMatch(split, /proto-dabi selected roots must stay in one part/);
  // 旧 ABI 符号的扫描 / define 集合全部移除。
  assert.doesNotMatch(split, /@lift_cc_/);
  assert.doesNotMatch(split, /@lift_old_/);
  assert.doesNotMatch(split, /@lift_enter/);
  assert.doesNotMatch(split, /lift_old_/);
  assert.doesNotMatch(split, /lift_enter/);
  assert.match(split, /auto addDecl = \[&\]\(const std::string& name, const std::string& line\)/);
  assert.match(split, /if \(defined\.count\(name\) != 0\) return;/);
  assert.match(split, /if \(!declared\.insert\(name\)\.second\) return;/);
  // ① 新扫描：`@lift_d_<hex>` / `@u_<hex>`（i32 ABI）。
  assert.match(split, /for \(const char\* pfx : \{"@lift_d_", "@u_"\}\)/);
  assert.match(split, /scan_body\.find\(prefix\)/);
  assert.match(split, /"declare i32 @" \+ name \+ "\(ptr, ptr, i32\)\\n"/);
  // @g_<EA>_s 跨份 declare 带目标 %g_*_in/_out；@g_<EA> thunk（取地址）declare。
  assert.match(split, /const bool is_s = end \+ 1 < scan_body\.size\(\) && scan_body\[end\] == '_' &&/);
  assert.match(split, /"declare %g_" \+ hx \+ "_out @" \+ name \+/);
  assert.match(split, /"\(ptr, ptr, i32, %g_" \+ hx \+ "_in\)\\n"/);
  assert.match(split, /"declare %GuestRet @" \+ name \+ "\(ptr, ptr, i32\)\\n"/);
  assert.match(split, /for \(const std::uint32_t ea : eff_selected\)/);
  assert.match(split, /const std::string pfx = "@shim_p0_"/);
  assert.match(split, /"declare %ShimOut @" \+ name \+ "\(ptr, ptr, i32\)\\n"/);
  assert.match(split, /const bool split_support = split > 1 && !eff_selected\.empty\(\);/);
  assert.match(split, /support\.runSupportOnly\(\)/);
  assert.match(split, /support_text\.find\("define "\)/);
  assert.match(split, /const bool support_part = \(b == 0\);/);
  assert.match(split, /if \(split_support\) \{/);
  assert.match(split, /eff_selected/);
  // 定义集合：D root 的 g_ / g_*_s / host entry；support 的 lookup / sync / present / shim。
  assert.match(split, /defined\.insert\("g_" \+ hx\);/);
  assert.match(split, /defined\.insert\("g_" \+ hx \+ "_s"\);/);
  assert.match(split, /defined\.insert\("lookup_entry"\);/);
  assert.match(split, /defined\.insert\("lift_call_guest_sync_present"\);/);
  assert.match(split, /if \(closure_mode\) \{/);
  assert.match(split, /if \(loads\[b\] < loads\[best\]\) best = b;/);
  assert.match(split, /return chunks\[a\]\.size\(\) > chunks\[b\]\.size\(\);/);
  assert.match(split, /std::set<std::string> referenced;/);
  assert.match(split, /if \(!extra\.empty\(\)\)/);
});

test('S3：U 例外尾转复用 @lift_call_guest(@u_<owner>)，detail 按 BAIL/HANDOFF 打包；D 非 root 走停站点', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoTailTransferUref(');
  const iSync = body.indexOf('syncBeforeHostCall()');
  const iCall = body.indexOf('@lift_call_guest');
  assert.notEqual(iSync, -1, 'U-ref 尾转必须 syncBeforeHostCall()（helper 入向只拷 36 B）');
  assert.notEqual(iCall, -1, 'U-ref 尾转必须 call @lift_call_guest');
  assert.ok(iSync < iCall, 'syncBeforeHostCall() 必须在 helper 之前');
  assert.match(body, /call %GuestOut @lift_call_guest\(ptr %host, ptr %mem, ptr @/);
  assert.match(body, /genUEntryName\(owner\)/);
  assert.match(body, /isUExceptionRoot\(owner\)/, 'S3 只对 4 个 U 例外组件的 entry');
  assert.match(body, /i32 " \+ i32c\(target\) \+ ", i32 %ret_ea/);
  const iNx = body.indexOf('nx + " = extractvalue %GuestOut ');
  const iEip = body.indexOf('protoGep("%st", 36)');
  const iStoreEip = body.indexOf('store i32 " + nx + ", ptr " + eip_g');
  assert.notEqual(iNx, -1, '必须 extractvalue %GuestOut 的 next 字段');
  assert.notEqual(iEip, -1, '必须取 canonical.eip 的 GEP');
  assert.notEqual(iStoreEip, -1, '必须写 canonical.eip = %nx');
  assert.ok(iNx < iStoreEip, 'next 必须先从 %GuestOut 取出再写 canonical.eip');
  // C1b-2+3 M4：BAIL（status < 0）⇒ detail 0；HANDOFF（正数）⇒ next。
  assert.match(body, /icmp sgt i32 " \+ st \+ ", 0"/);
  assert.match(body, /select i1 " \+ is_pos \+ ", i32 " \+ nx \+ ", i32 0/);
  assert.match(body, /for \(int s = 0; s < kShimOutSlots; \+\+s\) \{[\s\S]*?extractvalue %GuestOut[\s\S]*?payload\.push_back\(v\)/);
  assert.match(body, /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out zeroinitializer, i32 " \+ st \+ ", 0"/);
  assert.match(body, /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ o0 \+ ", i32 " \+ dt \+ ", 1"/);
  assert.match(body, /for \(int s = 0; s < kShimOutSlots; \+\+s\)[\s\S]*?insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out/);
  assert.match(body, /ret %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out\)/);
  assert.doesNotMatch(body, /pushValue/);
  assert.doesNotMatch(body, /HandoffKind/);
  assert.doesNotMatch(body, /1073741824/);
  assert.doesNotMatch(body, /pd_du_ok/);
  // D→U esc 臂不写 canonical.eip（helper 已拷回）。
  const du = braceBody(code, 'void FnEmit::emitProtoCallGuest(');
  assert.doesNotMatch(du, /protoGep\(\s*"%st"\s*,\s*36\s*\)/);
  const tryBody = braceBody(code, 'bool FnEmit::tryProtoTailTransfer(');
  assert.match(tryBody, /if \(k == ProtoTailKind::UException\)[\s\S]*?emitProtoTailTransferUref\(target\)/);
  assert.match(code, /proto_tail_uref_sites != stats->proto_tail_candidates_uref/);
  // D 非 root 目标必须走停站点 / 本地，不再进 URef 尾转。
  const cont = braceBody(code, 'void FnEmit::emitProtoContinuation(');
  assert.match(cont, /emitProtoEntryMissStop\(i32c\(ea\), 3\)/);
  const gen = fs.readFileSync(new URL('apps/emulator-lift/src/gen/lift_gen.cpp', ROOT), 'utf8');
  assert.match(gen, /"bb_tail_"/);
  assert.match(gen, /bb_exit_\/bb_tail_<EA> target\(s\) are not dispatchable/);
});
