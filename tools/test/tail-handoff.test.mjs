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
  assert.match(
    body,
    /proto_dabi_handoff_sites\[static_cast<int>\(kind\)\]/,
    '生成期站点计数必须按 kind 分桶',
  );
  const iStore = body.indexOf('call void @lift_proto_handoff');
  const iRet = body.indexOf('ret %g_');
  assert.notEqual(iStore, -1, 'funnel 必须发 @lift_proto_handoff(host, kind)');
  assert.ok(iStore < iRet, '计数 call 必须在 ret 之前');
  // 全文件只有这一处**调用** `@lift_proto_handoff`（唯一 funnel；多发一次就重复计数）。
  // 允许 support / 每份 header 各有一条 declare 文本（split 跨份声明），但 call 只能有一条。
  const calls = (code.match(/call void @lift_proto_handoff/g) || []).length;
  assert.equal(calls, 1, 'emit 里 @lift_proto_handoff 只能有 1 条 call');
  const declares = (code.match(/declare void @lift_proto_handoff/g) || []).length;
  assert.equal(declares, 2, 'declare 必须恰有 support / 每份 header 两处文本');
});

test('S1：每个 HANDOFF 调用点按来源传 kind（hook / dyn / resume-*），不许全落 Other', () => {
  assert.match(code, /emitProtoHandoff\(\s*ret\s*,\s*HandoffKind::ResumeD2d\s*\)/);
  assert.match(code, /emitProtoHandoff\(\s*ret\s*,\s*HandoffKind::ResumeShell\s*\)/);
  assert.match(code, /emitProtoHandoff\(\s*ret\s*,\s*HandoffKind::ResumeDu\s*\)/);
  assert.match(code, /emitProtoHandoff\(\s*dyn_target\s*,\s*HandoffKind::Dyn\s*\)/);
  assert.match(code, /emitProtoHandoff\(\s*target\s*,\s*HandoffKind::Hook\s*\)/);
  // emitEdge 的闭包分支：钩子归 Hook，其余归 Other（S2 会把可转的 D-root 站点从这里拿走）。
  assert.match(
    code,
    /if\s*\(\s*dabi_closure_\s*&&\s*!localBlockEdge\(ea\)\s*\)\s*\{[\s\S]{0,400}?emitProtoHandoff\(\s*ea,\s*mustDispatchAt\(ea\)\s*\?\s*HandoffKind::Hook\s*:\s*HandoffKind::Other\s*\)/,
  );
});

test('S1：运行期计数 opt-in（LIFT_PROTO_DABI_STATS）；默认 0 输出、0 原子写', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoHandoffImpl(');
  assert.match(body, /call void @\s*lift_proto_handoff/);
  const helper = braceBody(abi, 'extern "C" void lift_proto_handoff(');
  assert.match(helper, /kind/);
  assert.match(helper, /protoCount\(/, '运行期分桶必须走 protoCount 的 stats 门');
  assert.doesNotMatch(helper, /g_proto_ctr\[/, '不许绕过 protoCount 直接写原子');
  assert.doesNotMatch(helper, /printf|fprintf|puts/, 'helper 不许输出');
  // protoCount 自身必须保留 stats 门（S1 的"默认 0 原子写"就是这一条）。
  const cnt = braceBody(abi, 'inline void protoCount(Ctr c)');
  assert.match(cnt, /if\s*\(\s*!g_proto_host\.stats\s*\)\s*return\s*;/);
  // 打印在 run_app 的 stats 门内，且整份文件只出现一次（⛔ 周期性输出）。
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
  // 只读（std::fprintf 一次），没有周期性计数。
  assert.equal((rep.match(/fprintf/g) || []).length, 1);
});

test('S2：D-root 尾转 = 直呼 @g_<t>_s(host, mem, %ret_ea, in) + callee out 重装成 caller out 后 ret', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoTailTransferDroot(');
  // 9 槽从当前 SSA 构 `%g_<t>_in`。
  assert.match(body, /for \(int s = 0; s < 9; \+\+s\)[\s\S]*?insertvalue %g_" \+ hexEa\(target\) \+ "_in /);
  assert.match(body, /loadReg\(s\)/);
  // 同帧真调用：`%ret_ea` 原样透传（⛔ jmp 不压栈）。
  assert.match(
    body,
    /call %g_" \+ hexEa\(target\) \+ "_out @g_" \+ hexEa\(target\) \+[\s\S]*?"_s\(ptr %host, ptr %mem, i32 %ret_ea, %g_"/,
  );
  // callee out 逐字段 extractvalue 后重装成 caller `%g_<root>_out`，最后 ret（尾转语义）。
  assert.match(body, /extractvalue %g_" \+ hexEa\(target\) \+ "_out " \+ r \+ ", 1"/);
  assert.match(
    body,
    /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out zeroinitializer, i32 " \+ st \+ ", 0"/,
  );
  assert.match(
    body,
    /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ o0 \+ ", i32 " \+ dt \+ ", 1"/,
  );
  assert.match(
    body,
    /for \(int s = 0; s < 9; \+\+s\)[\s\S]*?insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out/,
  );
  assert.match(body, /ret %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out\)/);
  // ⛔ 尾转不是 D→D：不压返回地址 / 不发 HANDOFF / 不造 status / 不续接本地块。
  assert.doesNotMatch(body, /pushValue/);
  assert.doesNotMatch(body, /HandoffKind/);
  assert.doesNotMatch(body, /1073741824/);
  assert.doesNotMatch(body, /bb_/);
  // 环闸口内目标必须被拒绝（防御性 fail，不是静默 emit）。
  assert.match(body, /if \(protoTailIsCycleSite\(target\)\)[\s\S]*?fail\("proto-dabi tail: target/);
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
  // SCC 算法必须真的算（Tarjan + 自环 + 非平凡分量）。
  const gate = braceBody(code, 'static std::set<std::uint64_t> computeProtoTailCycleSites(');
  assert.match(gate, /std::function<void\(int\)> strong/);
  assert.match(gate, /comp_size\[c\] > 1/);
  assert.match(gate, /self_loop/);
  assert.match(gate, /proto_tail_cycle_gate_sites = gate\.size\(\)/);
  // 后置条件：环上站点全落 skipped_cycle；站点账必须闭合。
  assert.match(code, /proto_tail_skipped_cycle_sites != stats->proto_tail_cycle_gate_sites/);
  assert.match(code, /proto_tail_droot_sites \+ stats->proto_tail_skipped_cycle_sites !=/);
  // 三条静态出口都接上同一份资格判定（jcc 臂用 jcc bucket，emitEdge/Op::Jmp 用 inline bucket）。
  const edge = braceBody(code, 'void FnEmit::emitEdge(');
  assert.match(edge, /tryProtoTailTransfer\(ea, false\)/);
  const jcc = braceBody(code, 'void FnEmit::emitJcc(');
  assert.match(jcc, /protoTailConvertible\(ea\)/);
  assert.match(jcc, /tryProtoTailTransfer\(x\.ea, true\)/);
  const term = braceBody(code, 'void FnEmit::emitTerminator(');
  assert.match(term, /tryProtoTailTransfer\(target, false\)/);
  // 生成期读数是一行式（一次性）：候选 / 转化 / 环保留 / SCC。
  const rep = braceBody(code, 'static void reportProtoDabiTailSites(');
  assert.match(rep, /proto-dabi-tail:/);
  for (const field of ['candidates-droot=', 'transferred-droot=', 'skipped-cycle=', 'cycle-sccs=']) {
    assert.match(rep, new RegExp(field));
  }
});

test('S2：split 跨份 declare 路线——@g_<EA>_s / @lift_old_ / thunk / lift_enter / shim 都按“未定义则 declare”', () => {
  const split = braceBody(code, 'bool emitModuleSplit(');
  // 旧“@g_<EA>_s 必须在同一份定义”的断言/文案已删除（跨份 declare 路线下它不再是错误）。
  assert.doesNotMatch(split, /part_roots_hex/);
  assert.doesNotMatch(split, /@g_%s_s referenced in part %zu but not /);
  assert.doesNotMatch(split, /proto-dabi selected roots must stay in one part/);
  // 新形状：addDecl 先扣本份定义、再按名字去重（每份未定义的符号补 declare，不重复 declare）。
  assert.match(split, /auto addDecl = \[&\]\(const std::string& name, const std::string& line\)/);
  assert.match(split, /if \(defined\.count\(name\) != 0\) return;/);
  assert.match(split, /if \(!declared\.insert\(name\)\.second\) return;/);
  // ① @lift_cc_ 保留原扫描（含地址引用子串）。
  assert.match(split, /body\.find\("@lift_cc_"\)/);
  // ② @lift_old_<EA> 扫描（原扫描完全没有）。
  assert.match(split, /scan_body\.find\(pfx\)/);
  assert.match(split, /const std::string pfx = "@lift_old_"/);
  assert.match(split, /"declare i32 @" \+ name \+ "\(ptr, ptr, i32\)\\n"/);
  // ③ @g_<EA>_s 跨份 declare 带目标 %g_*_in/_out；@g_<EA> thunk（取地址）declare。
  assert.match(split, /const bool is_s = end \+ 1 < scan_body\.size\(\) && scan_body\[end\] == '_' &&/);
  assert.match(split, /"declare %g_" \+ hx \+ "_out @" \+ name \+/);
  assert.match(split, /"\(ptr, ptr, i32, %g_" \+ hx \+ "_in\)\\n"/);
  assert.match(split, /"declare %GuestRet @" \+ name \+ "\(ptr, ptr, i32\)\\n"/);
  // support 份对不在本份定义的全部实际 selected root 发 thunk declare（显式 eff_selected 集合）。
  assert.match(split, /for \(const std::uint32_t ea : eff_selected\)/);
  // ⑤ @shim_p0_<slot> / ⑥ @lift_enter declare（split>1 壳外部化一次定义）。
  assert.match(split, /const std::string pfx = "@shim_p0_"/);
  assert.match(split, /"declare %ShimOut @" \+ name \+ "\(ptr, ptr, i32\)\\n"/);
  assert.match(split, /"declare %GuestRet @lift_enter\(ptr, ptr, i32, i32\)\\n"/);
  // support 拆 header/definitions（一次、part0、body 之前）+ 非 support 份最小 header；旧钉桶改 eff + LPT。
  assert.match(split, /const bool split_support = split > 1 && !eff_selected\.empty\(\);/);
  assert.match(split, /support\.runSupportOnly\(\)/);
  assert.match(split, /support_text\.find\("define "\)/);
  assert.match(split, /const bool support_part = \(b == 0\);/);
  assert.match(split, /if \(split_support\) \{/);
  assert.match(split, /eff_selected/);
  // 本份定义集合必须覆盖 selected root 的全部生成符号（含 g_/g_*_s/lift_old_）与 support 定义名。
  assert.match(split, /defined\.insert\("g_" \+ hx\);/);
  assert.match(split, /defined\.insert\("g_" \+ hx \+ "_s"\);/);
  assert.match(split, /if \(closure_mode\) defined\.insert\("lift_old_" \+ hx\);/);
  assert.match(split, /defined\.insert\("lookup_entry"\);/);
  assert.match(split, /defined\.insert\("lift_call_guest_sync_present"\);/);
  // `%g_*` 类型只在 closure 模式下由非 support 份 header 发。
  assert.match(split, /if \(closure_mode\) \{/);
  assert.match(split, /if \(loads\[b\] < loads\[best\]\) best = b;/);
  assert.match(split, /return chunks\[a\]\.size\(\) > chunks\[b\]\.size\(\);/);
  // OFF / split=1 / 实际 selected=0 仍走原分桶与原文拼装分支（保留原 @lift_cc_ 扫描）。
  assert.match(split, /std::set<std::string> referenced;/);
  assert.match(split, /if \(!extra\.empty\(\)\)/);
});

test('S3：非 root / U entry 尾转复用 @lift_call_guest，且必须写 canonical.eip = %nx', () => {
  const body = braceBody(code, 'void FnEmit::emitProtoTailTransferUref(');
  const iSync = body.indexOf('syncBeforeHostCall()');
  const iCall = body.indexOf('@lift_call_guest');
  assert.notEqual(iSync, -1, 'U-ref 尾转必须 syncBeforeHostCall()（helper 入向只拷 36 B）');
  assert.notEqual(iCall, -1, 'U-ref 尾转必须 call @lift_call_guest');
  assert.ok(iSync < iCall, 'syncBeforeHostCall() 必须在 helper 之前');
  // 调用形状：`%GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, %ret_ea)`。
  assert.match(body, /call %GuestOut @lift_call_guest\(ptr %host, ptr %mem, ptr @/);
  assert.match(body, /genFunctionName\(owner\)/);
  assert.match(body, /i32 " \+ i32c\(target\) \+ ", i32 %ret_ea/);
  // ★ 必须写 canonical.eip = %nx（U 体 ret 不更新 cpu.eip；删掉 ⇒ wrapper pd_ok 读到陈旧 eip）。
  const iNx = body.indexOf('nx + " = extractvalue %GuestOut ');
  const iEip = body.indexOf('protoGep("%st", 36)');
  const iStoreEip = body.indexOf('store i32 " + nx + ", ptr " + eip_g');
  assert.notEqual(iNx, -1, '必须 extractvalue %GuestOut 的 next 字段');
  assert.notEqual(iEip, -1, '必须取 canonical.eip 的 GEP');
  assert.notEqual(iStoreEip, -1, '必须写 canonical.eip = %nx');
  assert.ok(iNx < iStoreEip, 'next 必须先从 %GuestOut 取出再写 canonical.eip');
  // status 0 ⇒ detail 0；非 0（helper 只给 HANDOFF）⇒ detail = next。
  assert.match(body, /select i1 " \+ is0 \+ ", i32 0, i32 " \+ nx/);
  // 9 槽全部从 %GuestOut 落回（⛔ 不读 canonical）；重装 caller out 后 ret。
  assert.match(
    body,
    /for \(int s = 0; s < kShimOutSlots; \+\+s\) \{[\s\S]*?extractvalue %GuestOut[\s\S]*?payload\.push_back\(v\)/,
  );
  assert.match(
    body,
    /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out zeroinitializer, i32 " \+ st \+ ", 0"/,
  );
  assert.match(body, /insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ o0 \+ ", i32 " \+ dt \+ ", 1"/);
  assert.match(
    body,
    /for \(int s = 0; s < kShimOutSlots; \+\+s\)[\s\S]*?insertvalue %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out/,
  );
  assert.match(body, /ret %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out\)/);
  // ⛔ 尾转不是 D→U call：不压返回地址 / 不发 HANDOFF / 不造 status / 不续接本地块。
  assert.doesNotMatch(body, /pushValue/);
  assert.doesNotMatch(body, /HandoffKind/);
  assert.doesNotMatch(body, /1073741824/);
  assert.doesNotMatch(body, /pd_du_ok/);
  // 既有 D→U 直接调用（emitProtoCallGuest）的 esc 臂**不变**：不写 canonical.eip。
  const du = braceBody(code, 'void FnEmit::emitProtoCallGuest(');
  assert.doesNotMatch(du, /protoGep\(\s*"%st"\s*,\s*36\s*\)/);
  // URef 真正接上 tryProtoTailTransfer + 站点账后置条件。
  assert.match(code, /if \(k == ProtoTailKind::DRoot\) return !protoTailIsCycleSite\(target\);\s*return true;/);
  const tryBody = braceBody(code, 'bool FnEmit::tryProtoTailTransfer(');
  assert.match(tryBody, /if \(k == ProtoTailKind::URef\)[\s\S]*?emitProtoTailTransferUref\(target\)/);
  assert.match(code, /proto_tail_uref_sites != stats->proto_tail_candidates_uref/);
  // verify-split 对 `bb_tail_` 也做"目标可派发"检查（新增标签不绕开既有判据）。
  const gen = fs.readFileSync(new URL('apps/emulator-lift/src/gen/lift_gen.cpp', ROOT), 'utf8');
  assert.match(gen, /"bb_tail_"/);
  assert.match(gen, /bb_exit_\/bb_tail_<EA> target\(s\) are not dispatchable/);
});
