// emulator-lift · **脚本指令位置钩子**（`runtime/instr_hook.*`）—— S0 的 pure 守卫
//
// ★ 判据（红了意味着什么）：
//   ① `instr-hook/patch-restore-cas`：覆盖窗口里**别人写了同一地址** ⇒ 恢复必须**不写回**
//      （当前值仍是别人的），并计 `restore_conflicts`（`restores` 不动）。红了 = 无条件写回
//      把别人的写静默抹掉（S0 缺陷 2 复发）。
//   ② `instr-hook/patch-restore-clean`：窗口里没人写 ⇒ 恢复成**原 raw**、`restores == 1`、
//      `restore_conflicts == 0`。红了 = CAS 把正常恢复也拒了（净变化不再是 0）。
//   ③ `instr-hook/no-injection`：`instrHookSetInjectionSites(0)`（= `--no-s7` / 闭包没覆盖派发 EA）
//      ⇒ `instrHookAddEx` **失败**且 `err == "no_injection"`；恢复非 0 后又能装。
//      红了 = 返回一个"永远 hits=0"的假句柄（S0 缺陷 3 复发：插件只看到"什么都没发生"）。
//   ④ `instr-hook/owner-release`：`instrHookReleaseOwner(a)` 只删 a 的（b 还在）；
//      `instrHookClear()` 全清。红了 = Run 收口无法只撤自己的 hook（S0 缺陷 1 的机制面）。
//   ⑤ `instr-hook/patch-edit-cancels-pending`：窗口里走**持久写**（`GuestEditSink::globalSet`，
//      即 `tick.edit.global.set` 的唯一实现）写同一地址 ⇒ pending 被**主动撤销**：下一拍既不写回、
//      也不记 `restores` / `restore_conflicts`，地址保持持久写的值。
//      红了 = 持久写被瞬时覆盖的恢复盖掉（"持久写赢过瞬时覆盖"只在 CAS 下"碰巧"成立）。
//   ⑥ `instr-hook/sink-hit-fields`（S2a）：命中后 `InstrHookSink::on_hits` 收到的
//      handle / script / pos / opcode / hits / local counts 逐项正确；pos 过滤仍有效；
//      注销 sink 之后不再分发、但 `stats().hits` 照旧（计数不依赖 sink）。
//      红了 = 指令点 → ui 的反向通道断了或字段漂（`ctx.at` 的 handler 永远不跑 / 参数错）。
//   ⑦ `instr-hook/sink-release-events`（S2a）：remove / releaseOwner / clear 摘条目时
//      `on_released` 各发**恰好一次**、按安装顺序、互不重复；不存在的句柄不发。
//      红了 = ui 层的 JS handler 泄漏（条目没了、JS 值还在）。
//   ⑧ `instr-hook/sink-hit-batch`（S2c）：同一点 3 条订阅 ⇒ 一次派发 `on_hits` **恰好一次**、
//      `count == 3`、顺序 = handle 升序、脚本名 = **本次派发名**；另一个 pos 不命中。
//      红了 = 分发退回逐条（链拿不到"这批就是全部"）或批量只发第一条。
//   ⑨ `instr-hook/add-ex-shared`（S2c）：同点多条 v2 订阅（Sub / Once）可共存、handle 互异；
//      `{Range}` + `{Pos}` 同拍各命中一次；`range_empty` / `bad_where` 两条形状校验。
//      红了 = v2 同点多订阅被去重拒掉（`at-multi-same-pos` 会连带红）或形状校验缺失。
//   ⑪ `instr-hook/add-ex-opcode`（S2c-1 复审 F6）：`{opcode}` 真按 opcode 匹配；撤掉 opcode 条目后
//      `has_opcode_entry` 归 false ⇒ 普通 probe **不读 pc**（用 `g_access` 判）。
//      红了 = opcode 匹配是假面 / 闸门恒 true（每拍多付一次 `rd32(pc)`）。
//   ⑫ `instr-hook/add-ex-range`（S2c-2）：`[lo,hi)` 四个边界（lo-1 / lo / hi-1 / hi）+ 脚本过滤。
//      红了 = Range 变闭区间 / 只判 lo / 不判脚本。
//   ⑬ `instr-hook/add-ex-script`（S2c-2）：`{script}` 命中整本脚本的任意指令、换脚本 ⇒ 0。
//      红了 = 脚本过滤被忽略（别的脚本也命中）。
//   ⑭ `instr-hook/add-ex-opcode-gate`（S2c-2）：`has_opcode_entry` 闸门的正/负控制（`g_access`）+
//      `{script,opcode}` 的脚本过滤 + 未提交 pc **不**命中（★ 用 `{opcode:0}` 订阅区分"编 0"）。
//      红了 = 闸门恒 true/false 或 opcode 编 0。
//   ⑮ `instr-hook/global-int-last-id`（S2c-2 复审 F7）：GlobalInt 的下标边界 = `index < count`
//      （`count` 是槽数）⇒ `index == count` 不许写。红了 = off-by-one 把覆盖写到池外一格。
//   ⑳ `instr-hook/scriptlet-build` / `scriptlet-entry` / `script-arg-raw`（scriptlet POC）：
//      `movGlobal`+`callScript`+尾条 jmp = 44 B 的逐字节编码；入口 `[pc+8]` 改成 `(slot−body)>>2`
//      且下一拍恢复原 raw；进入 scratch 不派发、离开后 active 层弹出；`ScriptArg` 写**裸 raw**
//      （⛔ 不 encodeInt）且操作数 type≠0 时不写。红了 = scriptlet 的编码/入口/隔离/恢复有一处失真。
//   ㉑ `instr-hook/scriptlet-mov-local`（`movLocal`）：`55 / 9 / id / 0 / value` 的 20 B 编码
//      （与 `movGlobal` 只差 operand 1 的 type：9 vs 3）；`id ≥ 帧的 int_count` ⇒ `bad_target`
//      （不写一个字节、不占槽）。红了 = local 形式编成 global（写错地址）或越界 id 静默写进池外。
//   ㉒ `instr-hook/edit-local-persistent`（`tick.edit.local.set`）：本拍写 ⇒ 读回新值（ENC 编码）；
//      **下一次派发后仍是新值**（⛔ 不登记恢复；与同址 `tick.patch` 的"下一拍恢复"对照）；
//      窗口外 / 越界 / 地址不可写 / 无 key ⇒ `not_hit` / `bad_target` / `bad_target` / `no_key`，
//      guest 不变。红了 = 持久写退化成 one-shot，或越界 / 无 key 静默写坏相邻槽。
//   ㉓ `instr-hook/local-ptr-int`（`LocalPtrInt`）：patch `local-ptr N` **指向**的 dword（int 语义 / ENC）；
//      指针槽本身不变；指针 0 / `index >= ptr_count` / `index > 63` ⇒ 不写 + `bad_target`。
//      红了 = 解引用退化（改成 patch 指针槽）或坏目标静默落地。
//   ㉔ `instr-hook/scriptlet-image`（`tick.scriptletImage`）：构建期**已编码**的 32 B 镜像
//      （`mov (global-int 0xB222) 0` + `call-script`）逐字节落槽；`paramValue` 写进 `paramOffset`
//      （裸 u32、⛔ 不 ENC）；宿主尾条 = `8C/0/入口原 raw`；入口 `[pc+8]` = slot delta 且下一拍恢复；
//      镜像内部派发对外不可见（active 进/出）；`bad_bytes` / `bad_param` / `bad_entry` /
//      `once_tick` / `not_hit` 都不写一个字节、不占槽。红了 = 构建期镜像被当作运行期 ops 重编 /
//      param 被 ENC / 入口/恢复/隔离与 `scriptlet(ops)` 不是同一套。
//
// ★ 夹具形状：一块假 `GuestMemory`（假 Engine / 帧记录 / 名字表 / int 池 / ptr local）+
//   一个只填了 `mem` 的 `X86` + 直接调 `instrHookProbe` —— ⛔ 不需要 AOT、不需要游戏安装 / LFS。
//   地址与 `tests/input_marker.cpp` / `tests/trigger_runner.cpp` 同一块 `[0x480000, 0x580000)`。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "check.h"
#include "ui/edit_sink.h"       // ★ tick.edit 的唯一实现（持久写那条判据）
#include "core/engine_marker.h"   // Engine 单例 / 帧记录 / 名字表（与实现同一份偏移）
#include "host/instr_hook.h"
#include "core/memory.h"
#include "ui/script_globals.h"  // GlobalValue（edit 的实参）
#include "host/value_codec.h"     // encodeInt（⛔ 不写死编码后的数）
#include "core/x86.h"

namespace {

namespace L = lift;

// 假 Engine 落在 [0x00480000, 0x00580000)：覆盖单例全局 + cur + 帧记录 + FileDB + 名字表 + 池。
constexpr std::uint32_t kBase = 0x00480000u;
constexpr std::uint32_t kBaseSize = 0x00100000u;
constexpr std::uint32_t kEngineGlobal = 0x0055E1BCu;  // `kEngineSingletonGlobal`
constexpr std::uint32_t kEngine = kBase;
constexpr std::uint32_t kCurEa = kBase + L::kEngineCurOffset;   // 0x004DD880
constexpr std::uint32_t kFrameEa = kBase + L::kEngineFrameBase;  // 0x004DD894（第 0 条记录）

// 脚本体 / 名字表 / int 池 / ptr local。
constexpr std::uint32_t kBody = 0x004C0000u;      // `frame+0x00` 指向它（必须已提交）
constexpr std::uint32_t kNameBase = 0x004A0000u;  // 名字数组（80 字节一条）
constexpr std::uint32_t kIntPool = 0x004B0800u;   // int 池（`frame+0x20`）
constexpr std::uint32_t kIntCount = 0x100u;
constexpr std::uint32_t kPtrSlot = 0x004B0000u;   // `frame+0x2C`：local-ptr 0 的槽
constexpr std::uint32_t kTarget = 0x004B0100u;    // local-ptr 0 指向的 dword（被覆盖的地址）
constexpr std::uint32_t kKey = 0x1234ABCDu;       // 运行期 ENC/DEC key（⛔ 不是缺省 0）
constexpr std::uint32_t kScriptId = 3u;
// ★ S2c-2：第二个脚本身份（名字表 id 4）—— `{Script}` / `{Script,Opcode}` 的负控制。
constexpr std::uint32_t kOtherScriptId = 4u;
constexpr std::uint32_t kGlobalIndex = 4u;        // GlobalInt 的 id（池里第 4 个槽）
constexpr std::uint32_t kPosA = 0x0100u;          // 被 hook 的那条指令
constexpr std::uint32_t kPosB = 0x0108u;          // "下一条脚本指令"（⛔ 不命中 hook）

// `sampleFrame` 读的帧内偏移（真源 = `runtime/instr_hook.cpp` 的 kLocal*；这里照抄编号，
// ⛔ 不从被测实现里取：夹具要能独立判"我摆的格子对不对"）。
constexpr std::uint32_t kFrameBodyOff = 0x00u;
constexpr std::uint32_t kFramePcOff = 0x04u;
constexpr std::uint32_t kFrameIntCountOff = 0x08u;
constexpr std::uint32_t kFramePtrCountOff = 0x14u;
constexpr std::uint32_t kFrameIntBaseOff = 0x20u;
constexpr std::uint32_t kFramePtrBaseOff = 0x2Cu;
constexpr std::uint32_t kFrameIdentityOff = 0x3Cu;
// FileDB 根条目（`engine + kFileIndexOffset` 之后）。
constexpr std::uint32_t kFileDbEa = kBase + L::kFileIndexOffset;

const char kScript[] = "FIELD.BIN";

bool put32(L::GuestMemory& mem, std::uint32_t ea, std::uint32_t value) {
    if (!mem.committed(ea, 4u)) return false;
    mem.wr32(ea, value);
    return true;
}

std::uint32_t enc(std::uint32_t value) { return L::encodeInt(value, kKey); }

// 名字条目（80 字节 / 条，NUL 结尾）。
bool putName(L::GuestMemory& mem, std::uint32_t name_base, std::uint32_t id, const char* name) {
    const std::uint32_t entry = name_base + L::kFileNameStride * id;
    const std::size_t n = std::strlen(name);
    if (n >= L::kFileNameMaxBytes) return false;
    for (std::size_t i = 0; i <= n; ++i) {
        if (!mem.committed(entry + static_cast<std::uint32_t>(i), 1u)) return false;
        mem.wr8(entry + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(name[i]));
    }
    return true;
}

// 假 Engine：单例 + cur=0 的帧记录 + 名字表 + int 池 + local-ptr。
bool makeFakeEngine(L::GuestMemory& mem) {
    if (!mem.reserve()) return false;
    if (!mem.commitZeroed(kBase, kBaseSize, L::RegionKind::Heap, "instr-hook-fake-engine")) return false;
    if (!put32(mem, kEngineGlobal, kEngine)) return false;
    if (!put32(mem, kCurEa, 0u)) return false;
    const std::uint32_t frame = kFrameEa;
    if (!put32(mem, frame + kFrameBodyOff, kBody)) return false;
    if (!put32(mem, frame + kFrameIntCountOff, 8u)) return false;
    if (!put32(mem, frame + kFramePtrCountOff, 2u)) return false;
    if (!put32(mem, frame + kFrameIntBaseOff, kIntPool)) return false;
    if (!put32(mem, frame + kFramePtrBaseOff, kPtrSlot)) return false;
    if (!put32(mem, frame + kFrameIdentityOff, kScriptId)) return false;
    if (!put32(mem, kPtrSlot, kTarget)) return false;  // local-ptr 0 → kTarget
    // 名字表（根条目）：count / 基址 / 第 kScriptId 条的名字。
    if (!put32(mem, kFileDbEa + L::kFileRootCountOffset, 8u)) return false;
    if (!put32(mem, kFileDbEa + L::kFileRootNameBaseOffset, kNameBase)) return false;
    if (!putName(mem, kNameBase, kScriptId, kScript)) return false;
    if (!putName(mem, kNameBase, kOtherScriptId, "OTHER.BIN")) return false;
    // int 池 + ENC key（`tick.edit` 与 `GlobalInt` 覆盖共用这一份几何）。
    if (!put32(mem, kEngine + L::kScriptGlobalIntBaseOffset, kIntPool)) return false;
    if (!put32(mem, kEngine + L::kScriptGlobalIntCountOffset, kIntCount)) return false;
    if (!put32(mem, kEngine + L::kScriptGlobalIntKeyOffset, kKey)) return false;
    // 被覆盖的 dword 的初值：语义 3（⛔ 不是 0 —— 0 与"没写"分不开，CAS 判据会变弱）。
    return put32(mem, kTarget, enc(3u));
}

// 一次脚本派发（= AOT 在 3 个派发点注入的那次调用）：先把 PC 摆到 `pos`，再探测。
// `script_id`：帧 +0x3C 的 file id（缺省 = kScriptId；负控制换脚本身份用）。
void dispatchAt(L::GuestMemory& mem, L::X86& cpu, std::uint32_t pos,
                std::uint32_t script_id = kScriptId) {
    LIFT_CHECK(put32(mem, kFrameEa + kFramePcOff, kBody + (pos - L::kScriptHeaderLen)));
    LIFT_CHECK(put32(mem, kFrameEa + kFrameIdentityOff, script_id));
    L::instrHookProbe(cpu);
}

// 一次"另一条执行流直接写 guest"（模拟引擎自己 / 音频 feeder）。★ 故意**不走** `writeGlobal`：
// 那条路是**持久写**，会主动撤销 pending（见 case ⑤），而这条判的是 CAS 的"别人写"。
void foreignWrite(L::GuestMemory& mem, std::uint32_t ea, std::uint32_t raw) {
    LIFT_CHECK(put32(mem, ea, raw));
}

std::uint32_t addExHook(std::uint64_t owner, L::InstrHookForm form, const std::string& script,
                        std::uint32_t a, std::uint32_t b, L::InstrHookKind kind, bool* ok);

std::uint32_t addHook(std::uint64_t owner, std::uint32_t pos, bool* ok) {
    // v2 只有 Sub / Once 两种用途；`{script,pos}` 的纯观察订阅 = Sub。
    bool ex_ok = false;
    const std::uint32_t h =
        addExHook(owner, L::InstrHookForm::Pos, kScript, pos, 0, L::InstrHookKind::Sub, &ex_ok);
    if (ok != nullptr) *ok = ex_ok;
    return h;
}

// S2c：任意形状的订阅（Pos: a=pos / Range: a=lo,b=hi / Opcode: a=opcode / Script: script only）。
std::uint32_t addExHook(std::uint64_t owner, L::InstrHookForm form, const std::string& script,
                        std::uint32_t a, std::uint32_t b, L::InstrHookKind kind, bool* ok) {
    L::InstrHookWhere where;
    where.form = form;
    where.script = script;
    if (form == L::InstrHookForm::Pos) where.pos = a;
    if (form == L::InstrHookForm::Range) {
        where.lo = a;
        where.hi = b;
    }
    if (form == L::InstrHookForm::Opcode) where.opcode = a;
    const char* err = nullptr;
    const std::uint32_t h = L::instrHookAddEx(owner, where, kind, &err);
    if (ok != nullptr) *ok = (h != 0 && err == nullptr);
    if (h == 0) std::fprintf(stderr, "  instrHookAddEx err=%s\n", err != nullptr ? err : "(null)");
    return h;
}

std::uint32_t targetGlobalAddr() {
    return kIntPool + L::kScriptGlobalSlotBytes * kGlobalIndex;
}

// ★ S2c-2（多槽）：local-int N 的地址（`frame+0x20` = kIntPool、`4 * N`）。
std::uint32_t localIntAddr(std::uint32_t index) { return kIntPool + 4u * index; }

// ★ S2c-2 复审 F7：全局池 id 的地址（`engine + kScriptGlobalIntBase` = kIntPool、槽 = 4 字节）。
std::uint32_t globalIntAddr(std::uint32_t id) { return kIntPool + L::kScriptGlobalSlotBytes * id; }

// =====================================================================================
// ① 窗口里"别人写" ⇒ CAS 拒绝写回 + 记 restore_conflicts
// =====================================================================================
void casePatchRestoreCas() {
    lift_test::g_current_case = "instr-hook/patch-restore-cas";
    L::instrHookClear();
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(1u, kPosA, &added);
    LIFT_CHECK(added);
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::LocalPtrInt, 0u, 7u, 0u, &err));

    // 命中一次：地址变成我写进去的编码值。
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(7u));
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restores), 0);

    // 窗口内：另一条执行流把同一地址写成 9（明文 9 也行 —— CAS 只比 4 字节原样）。
    foreignWrite(mem, kTarget, 9u);
    // 下一条脚本指令派发 ⇒ 先恢复上一拍的覆盖。
    dispatchAt(mem, cpu, kPosB);
    // ★ 判据：别人的写还在，而且账上记的是"冲突"，不是"恢复"。
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), 9u);
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restores), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restore_conflicts), 1);
    L::instrHookReleaseOwner(1u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ② 窗口里没人写 ⇒ 恢复原 raw（净变化 0 的那一半）
// =====================================================================================
void casePatchRestoreClean() {
    lift_test::g_current_case = "instr-hook/patch-restore-clean";
    L::instrHookClear();
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(2u, kPosA, &added);
    LIFT_CHECK(added);
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::LocalPtrInt, 0u, 7u, 0u, &err));

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(7u));
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));  // 原 raw
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restores), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restore_conflicts), 0);
    L::instrHookReleaseOwner(2u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ③ 没有注入站点 ⇒ at() 当场失败（不是"永远 hits=0"）
// =====================================================================================
void caseNoInjection() {
    lift_test::g_current_case = "instr-hook/no-injection";
    L::instrHookClear();
    L::instrHookSetInjectionSites(0u);
    const char* err = nullptr;
    L::InstrHookWhere denial;
    denial.form = L::InstrHookForm::Pos;
    denial.script = kScript;
    denial.pos = kPosA;
    const std::uint32_t denied = L::instrHookAddEx(3u, denial, L::InstrHookKind::Sub, &err);
    LIFT_CHECK_EQ_U32(denied, 0u);
    LIFT_CHECK(err != nullptr && std::strcmp(err, "no_injection") == 0);
    LIFT_CHECK(L::instrHookList().empty());
    LIFT_CHECK(!L::instrHooksActive());

    // 恢复非 0 ⇒ 又能装（"默认视作可用"只在没人调时成立；调过 0 之后必须显式恢复）。
    L::instrHookSetInjectionSites(3u);
    bool added = false;
    const std::uint32_t h = addHook(3u, kPosA, &added);
    LIFT_CHECK(added);
    LIFT_CHECK(L::instrHooksActive());
    L::instrHookReleaseOwner(3u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ④ owner 释放：只撤自己那批；`instrHookClear()` 全清
// =====================================================================================
void caseOwnerRelease() {
    lift_test::g_current_case = "instr-hook/owner-release";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    bool a_ok = false;
    bool b_ok = false;
    const std::uint32_t a = addHook(0xAu, kPosA, &a_ok);
    const std::uint32_t b = addHook(0xBu, kPosB, &b_ok);
    LIFT_CHECK(a_ok);
    LIFT_CHECK(b_ok);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookList().size()), 2);

    L::instrHookReleaseOwner(0xAu);
    {
        const std::vector<L::InstrHookStatus> rows = L::instrHookList();
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rows.size()), 1);
        if (rows.size() == 1) {
            LIFT_CHECK_EQ_U32(rows[0].id, b);
            LIFT_CHECK(rows[0].id != a);
        }
    }
    LIFT_CHECK(L::instrHooksActive());  // b 还在 ⇒ 热路径闸门仍开

    // 幂等：再释放一次不会把 b 也带走。
    L::instrHookReleaseOwner(0xAu);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookList().size()), 1);

    L::instrHookClear();
    LIFT_CHECK(L::instrHookList().empty());
    LIFT_CHECK(!L::instrHooksActive());
}

// =====================================================================================
// ⑤ 持久写（`tick.edit.global.set`）赢过瞬时覆盖：pending 被主动撤销
// =====================================================================================
void caseEditCancelsPending() {
    lift_test::g_current_case = "instr-hook/patch-edit-cancels-pending";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(4u, kPosA, &added);
    LIFT_CHECK(added);
    const char* err = nullptr;
    // 目标 = `globalInt 4`（与 `tick.edit.global.set("int", 4, …)` 同一个 id 空间）。
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::GlobalInt, kGlobalIndex, 7u, 0u, &err));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(targetGlobalAddr()), enc(7u));

    // 窗口内走**持久写**（`tick.edit` 的唯一实现）写同一地址。
    L::plugin::GuestEditSink sink(mem);
    L::GlobalValue value;
    value.kind = L::GlobalKind::Int;
    value.u32 = 9u;
    const L::plugin::Receipt receipt = sink.globalSet(L::GlobalKind::Int, kGlobalIndex, value);
    LIFT_CHECK(receipt.accepted);
    LIFT_CHECK_EQ_U32(mem.rd32(targetGlobalAddr()), enc(9u));

    // 下一条脚本指令派发：恢复**不该**发生（持久写赢），也不该记 restore / conflict。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(targetGlobalAddr()), enc(9u));
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restores), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restore_conflicts), 0);
    L::instrHookReleaseOwner(4u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑥ S2a · sink 的命中字段（`instr-hook/sink-hit-fields`）
//
//   红 = 指令点命中后 ui 层收不到"现场"（或收到错的值）⇒ `ctx.at` 的 handler 永远不跑 / 参数漂。
//   判据：一次 dispatch ⇒ 恰好 1 条 hit，且 handle / script / pos / opcode / hits / counts 逐项相等；
//   再 dispatch ⇒ hits 递增；**另一个 pos** ⇒ 0 条新 hit（pos 过滤没被破坏）；
//   注销 sink 之后 ⇒ 0 条新 hit，但 `stats().hits` 照旧 +1（**计数不依赖 sink**）。
//   ★ opcode 必须摆在 `pc = kBody + (pos - 0x3C)` 上（`sampleFrame` 的 pc 公式）。
// =====================================================================================
constexpr std::uint32_t kOpcode = 114u;
constexpr std::uint32_t kPcA = kBody + (kPosA - L::kScriptHeaderLen);

struct RecordingSink {
    std::vector<L::InstrHit> hits;
    std::vector<std::uint32_t> released;
    std::vector<std::string> scripts;
    int batches = 0;         // `on_hits` 被调了几次（一次派发必须一次）
    std::size_t last_count = 0;  // 最近一次的 count
};

void recordingOnHits(void* user, const L::InstrHit* hits, std::size_t count) {
    auto* sink = static_cast<RecordingSink*>(user);
    sink->batches += 1;
    sink->last_count = count;
    for (std::size_t i = 0; i < count; ++i) {
        sink->hits.push_back(hits[i]);
        sink->scripts.push_back(hits[i].script != nullptr ? std::string(hits[i].script)
                                                         : std::string("<null>"));
    }
}

void recordingOnReleased(void* user, std::uint32_t handle) {
    static_cast<RecordingSink*>(user)->released.push_back(handle);
}

void caseSinkHitFields() {
    lift_test::g_current_case = "instr-hook/sink-hit-fields";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    RecordingSink sink;
    L::InstrHookSink hooks;
    hooks.user = &sink;
    hooks.on_hits = &recordingOnHits;
    hooks.on_released = &recordingOnReleased;
    L::instrHookAddSink(hooks);
    LIFT_CHECK(L::instrHookHasSink());

    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    LIFT_CHECK(put32(mem, kPcA, kOpcode));

    bool added = false;
    const std::uint32_t h = addHook(5u, kPosA, &added);
    LIFT_CHECK(added);

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits.size()), 1);
    if (sink.hits.size() == 1) {
        const L::InstrHit& hit = sink.hits[0];
        LIFT_CHECK_EQ_U32(hit.handle, h);
        LIFT_CHECK_EQ_U32(hit.script_id, kScriptId);
        LIFT_CHECK(hit.script != nullptr && std::strcmp(hit.script, kScript) == 0);
        LIFT_CHECK_EQ_U32(hit.pos, kPosA);
        LIFT_CHECK(hit.opcode_ok);
        LIFT_CHECK_EQ_U32(hit.opcode, kOpcode);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(hit.hits), 1);
        LIFT_CHECK_EQ_U32(hit.int_count, 8u);
        LIFT_CHECK_EQ_U32(hit.ptr_count, 2u);
        LIFT_CHECK_EQ_U32(hit.int_base, kIntPool);
        LIFT_CHECK_EQ_U32(hit.ptr_base, kPtrSlot);
        LIFT_CHECK_EQ_U32(hit.codec_key, kKey);
    }
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.scripts.size()), 1);

    // 第二次命中 ⇒ 累计命中随 `stats()` 一起涨。
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits.size()), 2);
    if (sink.hits.size() == 2) LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits[1].hits), 2);
    // 另一个位置 ⇒ 不命中（pos 过滤没坏）。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits.size()), 2);

    // 反向自检：sink 注销后不再分发，但 runtime 的计数照旧（计数不依赖 sink）。
    L::instrHookRemoveSink(&sink);
    LIFT_CHECK(!L::instrHookHasSink());
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits.size()), 2);
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 3);
    L::instrHookReleaseOwner(5u);
    LIFT_CHECK(L::instrHookList().empty());
    L::instrHookRemoveSink(&sink);  // 幂等（重复注销不炸）
}

// =====================================================================================
// ⑦ S2a · `on_released` 的三个调用点（`instr-hook/sink-release-events`）
//
//   红 = 摘条目时 ui 层收不到通知 ⇒ `Impl` 里的 JSValue 泄漏 / 一直跑到下一个 Run。
//   判据：remove / releaseOwner / clear 各发**恰好一次**、互不重复；不存在的句柄不发。
//   ★ 顺序也判：releaseOwner 与 clear 都是**安装顺序**（entries 顺序）。
// =====================================================================================
void caseSinkReleaseEvents() {
    lift_test::g_current_case = "instr-hook/sink-release-events";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    RecordingSink sink;
    L::InstrHookSink hooks;
    hooks.user = &sink;
    hooks.on_hits = &recordingOnHits;
    hooks.on_released = &recordingOnReleased;
    L::instrHookAddSink(hooks);

    bool a_ok = false;
    bool b_ok = false;
    const std::uint32_t a = addHook(0xAu, kPosA, &a_ok);
    const std::uint32_t b = addHook(0xBu, kPosB, &b_ok);
    LIFT_CHECK(a_ok);
    LIFT_CHECK(b_ok);
    LIFT_CHECK(sink.released.empty());

    L::instrHookReleaseOwner(0xAu);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.released.size()), 1);
    if (sink.released.size() == 1) LIFT_CHECK_EQ_U32(sink.released[0], a);
    // 不存在的句柄 ⇒ 不发（"摘不到"不是"释放了一个"）。
    LIFT_CHECK(!L::instrHookRemove(999u));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.released.size()), 1);

    LIFT_CHECK(L::instrHookRemove(b));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.released.size()), 2);
    if (sink.released.size() == 2) LIFT_CHECK_EQ_U32(sink.released[1], b);

    // clear：按安装顺序逐条发（两个不同 owner）。
    bool c_ok = false;
    bool d_ok = false;
    const std::uint32_t c = addHook(0xCu, kPosA, &c_ok);
    const std::uint32_t d = addHook(0xDu, kPosB, &d_ok);
    LIFT_CHECK(c_ok);
    LIFT_CHECK(d_ok);
    L::instrHookClear();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.released.size()), 4);
    if (sink.released.size() == 4) {
        LIFT_CHECK_EQ_U32(sink.released[2], c);
        LIFT_CHECK_EQ_U32(sink.released[3], d);
    }
    // 幂等：空表再 clear 不发。
    L::instrHookClear();
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.released.size()), 4);
    LIFT_CHECK(L::instrHookList().empty());
    L::instrHookRemoveSink(&sink);
}

// =====================================================================================
// ⑧ S2c · `instr-hook/sink-hit-batch`：一次派发**一次** `on_hits`，批次 = 全部命中
//
//   红 = 分发退回逐条（链拿不到"这批就是全部"）/ 批量只发第一条 / 顺序不是注册序。
//   判据：同点 3 条（Sub ×2 + Once）⇒ `batches==1`、`count==3`、handle 升序、脚本名 = 派发名；
//   另一个 pos ⇒ 不再调用。
// =====================================================================================
void caseSinkHitBatch() {
    lift_test::g_current_case = "instr-hook/sink-hit-batch";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    RecordingSink sink;
    L::InstrHookSink hooks;
    hooks.user = &sink;
    hooks.on_hits = &recordingOnHits;
    hooks.on_released = &recordingOnReleased;
    L::instrHookAddSink(hooks);

    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    LIFT_CHECK(put32(mem, kPcA, kOpcode));

    bool s1_ok = false;
    bool sub_ok = false;
    bool once_ok = false;
    const std::uint32_t s1 = addHook(0x21u, kPosA, &s1_ok);
    const std::uint32_t sub = addExHook(0x21u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                        L::InstrHookKind::Sub, &sub_ok);
    const std::uint32_t once = addExHook(0x21u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                         L::InstrHookKind::Once, &once_ok);
    LIFT_CHECK(s1_ok);
    LIFT_CHECK(sub_ok);
    LIFT_CHECK(once_ok);
    LIFT_CHECK(s1 < sub && sub < once);  // 注册序 = handle 升序（runtime 只 push_back）

    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.batches), 0);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.batches), 1);  // ★ 一次派发**一次**
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.last_count), 3);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits.size()), 3);
    if (sink.hits.size() == 3) {
        LIFT_CHECK_EQ_U32(sink.hits[0].handle, s1);
        LIFT_CHECK_EQ_U32(sink.hits[1].handle, sub);
        LIFT_CHECK_EQ_U32(sink.hits[2].handle, once);
        for (const L::InstrHit& hit : sink.hits) {
            // ★ `script` = **本次派发的脚本名**（不是"订阅注册名"；`{script,pos}` 下两者相等）。
            LIFT_CHECK(hit.script != nullptr && std::strcmp(hit.script, kScript) == 0);
            LIFT_CHECK_EQ_U32(hit.script_id, kScriptId);
            LIFT_CHECK_EQ_U32(hit.pos, kPosA);
            LIFT_CHECK(hit.opcode_ok);
            LIFT_CHECK_EQ_U32(hit.opcode, kOpcode);
            LIFT_CHECK(hit.codec_ok);
            LIFT_CHECK_EQ_U32(hit.codec_key, kKey);
        }
    }
    for (const std::uint32_t h : {s1, sub, once}) {
        L::InstrHookStatus st;
        LIFT_CHECK(L::instrHookStats(h, &st));
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 1);
    }
    // 另一个位置 ⇒ 不再调用（pos 过滤没坏）。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.batches), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(sink.hits.size()), 3);
    L::instrHookClear();
    L::instrHookRemoveSink(&sink);
}

// =====================================================================================
// ⑨ S2c · `instr-hook/add-ex-shared`：同点多条 v2 订阅可共存；四种 form 的准入
//
//   红 = v2 同点多订阅被去重拒掉（`at-multi-same-pos` 连带红）/ 形状校验缺失。
//   判据：同一 `{script,pos}` 上两条 Sub + 两条 Once 都成功且 handle 互异（v2 每条订阅独立）；
//         `{Range,[0x100,0x108)}` + `{Pos,0x100}` 同拍各命中一次；`lo==hi` ⇒ `range_empty`；
//         `{Script}` + 空 script ⇒ `bad_where`。
// =====================================================================================
void caseAddExShared() {
    lift_test::g_current_case = "instr-hook/add-ex-shared";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    LIFT_CHECK(put32(mem, kPcA, kOpcode));

    // ---- ① Sub / Once 同点可重复（各自 handle 互异；v2 没有 duplicate）----
    bool s1_ok = false;
    bool s2_ok = false;
    bool o1_ok = false;
    bool o2_ok = false;
    const std::uint32_t s1 = addExHook(0x31u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                       L::InstrHookKind::Sub, &s1_ok);
    const std::uint32_t s2 = addExHook(0x31u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                       L::InstrHookKind::Sub, &s2_ok);
    const std::uint32_t o1 = addExHook(0x31u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                       L::InstrHookKind::Once, &o1_ok);
    const std::uint32_t o2 = addExHook(0x31u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                       L::InstrHookKind::Once, &o2_ok);
    LIFT_CHECK(s1_ok && s2_ok && o1_ok && o2_ok);
    LIFT_CHECK(s1 != s2);
    LIFT_CHECK(o1 != o2);
    LIFT_CHECK(s1 < o2);  // 注册序 = handle 升序

    // ---- ③ Range + Pos 在同一拍各命中一次；hi 是开区间 ----
    L::instrHookClear();
    bool r_ok = false;
    bool p_ok = false;
    const std::uint32_t range_h = addExHook(0x32u, L::InstrHookForm::Range, kScript, kPosA,
                                            kPosA + 8u, L::InstrHookKind::Sub, &r_ok);
    const std::uint32_t pos_h = addExHook(0x32u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                          L::InstrHookKind::Sub, &p_ok);
    LIFT_CHECK(r_ok);
    LIFT_CHECK(p_ok);
    dispatchAt(mem, cpu, kPosA);
    L::InstrHookStatus rs;
    L::InstrHookStatus ps;
    LIFT_CHECK(L::instrHookStats(range_h, &rs));
    LIFT_CHECK(L::instrHookStats(pos_h, &ps));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rs.hits), 1);  // lo 命中
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ps.hits), 1);
    dispatchAt(mem, cpu, kPosA + 4u);
    LIFT_CHECK(L::instrHookStats(range_h, &rs));
    LIFT_CHECK(L::instrHookStats(pos_h, &ps));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rs.hits), 2);  // 区间内命中
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ps.hits), 1);
    dispatchAt(mem, cpu, kPosA + 8u);  // = kPosB：hi 是开区间 ⇒ 不命中
    LIFT_CHECK(L::instrHookStats(range_h, &rs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(rs.hits), 2);

    // ---- ④ 形状校验 ----
    const char* err = nullptr;
    L::InstrHookWhere bad;
    bad.form = L::InstrHookForm::Range;
    bad.script = kScript;
    bad.lo = 0x200u;
    bad.hi = 0x200u;
    LIFT_CHECK_EQ_U32(L::instrHookAddEx(0x33u, bad, L::InstrHookKind::Sub, &err), 0u);
    LIFT_CHECK(err != nullptr && std::strcmp(err, "range_empty") == 0);
    err = nullptr;
    bad = L::InstrHookWhere{};
    bad.form = L::InstrHookForm::Script;  // script 空 = "所有脚本每一拍" ⇒ 不是可用形状
    LIFT_CHECK_EQ_U32(L::instrHookAddEx(0x33u, bad, L::InstrHookKind::Sub, &err), 0u);
    LIFT_CHECK(err != nullptr && std::strcmp(err, "bad_where") == 0);
    // 反向自检：`{Script}` 带非空脚本是**合法**的（runtime 面写全，JS 面 S2c-2 才放开）。
    bool script_ok = false;
    const std::uint32_t script_h = addExHook(0x33u, L::InstrHookForm::Script, kScript, 0, 0,
                                             L::InstrHookKind::Sub, &script_ok);
    LIFT_CHECK(script_ok);
    dispatchAt(mem, cpu, kPosA + 0x10u);  // 整本脚本：任意 pos 都命中
    L::InstrHookStatus ss;
    LIFT_CHECK(L::instrHookStats(script_h, &ss));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ss.hits), 1);
    L::instrHookClear();
}

// =====================================================================================
// ⑩ S2c-1 复审 F6 · `instr-hook/add-ex-opcode`
//
//   红 = `{opcode}` 的匹配 / `has_opcode_entry` 闸门是"写了但永不生效"的假面：
//   · Opcode=X 的条目：pc 上是 X ⇒ 命中；换成 Y ⇒ 不命中（判据是**按 opcode 匹配**，不是"装上了"）；
//   · 没有 `{opcode}` 订阅时 probe **不读 pc**：用 `lift::g_access`（最近一次 guest 访存的 EA）判。
//     ② 里同一仪器读出"读了 pc"，③ 撤掉 opcode 条目之后读出"没读" ⇒ 这不是恒真断言：
//     闸门恒 true / `recomputeGates` 不维护，都会当场红。
// =====================================================================================
void caseAddExOpcode() {
    lift_test::g_current_case = "instr-hook/add-ex-opcode";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    constexpr std::uint32_t kOpcodeX = 0x72u;
    constexpr std::uint32_t kOpcodeY = 0x73u;
    LIFT_CHECK(put32(mem, kPcA, kOpcodeX));

    // ① 没有 opcode 订阅：普通 Pos 订阅先跑两拍（第二拍 script_id 已缓存 ⇒ 之后没有名字解析的读）。
    bool pos_ok = false;
    const std::uint32_t pos_h = addExHook(0x51u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                          L::InstrHookKind::Sub, &pos_ok);
    LIFT_CHECK(pos_ok);
    dispatchAt(mem, cpu, kPosA);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::g_access.ea != kPcA);  // ★ 无 `{opcode}` 订阅 ⇒ probe 不读 pc

    // ② `{opcode, X}`：pc 上是 X ⇒ 命中（同时证明闸门在"有 opcode 订阅"时真的读 pc）。
    bool opx_ok = false;
    const std::uint32_t op_x = addExHook(0x51u, L::InstrHookForm::Opcode, std::string(), kOpcodeX, 0,
                                         L::InstrHookKind::Sub, &opx_ok);
    LIFT_CHECK(opx_ok);
    dispatchAt(mem, cpu, kPosA);
    L::InstrHookStatus ox;
    L::InstrHookStatus ps;
    LIFT_CHECK(L::instrHookStats(op_x, &ox));
    LIFT_CHECK(L::instrHookStats(pos_h, &ps));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ox.hits), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ps.hits), 3);
    LIFT_CHECK(ox.form == L::InstrHookForm::Opcode);
    LIFT_CHECK_EQ_U32(ox.opcode, kOpcodeX);
    LIFT_CHECK_EQ_U32(L::g_access.ea, kPcA);  // ★ 正控制：同一仪器确实能看见 pc 读

    // ③ pc 换成 Y ⇒ 不命中（按 opcode 匹配，不是"装了就算"）。
    LIFT_CHECK(put32(mem, kPcA, kOpcodeY));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(op_x, &ox));
    LIFT_CHECK(L::instrHookStats(pos_h, &ps));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ox.hits), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ps.hits), 4);

    // ④ 撤掉 opcode 条目 ⇒ `has_opcode_entry` 归 false（`recomputeGates` 真维护）⇒ 不再读 pc。
    LIFT_CHECK(L::instrHookRemove(op_x));
    LIFT_CHECK(!L::instrHookStats(op_x, &ox));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::g_access.ea != kPcA);
    LIFT_CHECK(L::instrHookStats(pos_h, &ps));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ps.hits), 5);
    L::instrHookClear();
}

// =====================================================================================
// ⑫ S2c-2 · `instr-hook/add-ex-range`：`[lo,hi)` 的四个边界 + 脚本过滤
//
//   红 = Range 的 matcher 写成闭区间（hi 命中）/ 只比 lo / 不判脚本：
//   判据：lo-1 不中、lo 中、hi-1 中、hi 不中、区间内再中；换脚本 ⇒ 不中。
// =====================================================================================
void caseAddExRange() {
    lift_test::g_current_case = "instr-hook/add-ex-range";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool ok = false;
    const std::uint32_t h = addExHook(0x61u, L::InstrHookForm::Range, kScript, kPosA, kPosA + 8u,
                                      L::InstrHookKind::Sub, &ok);
    LIFT_CHECK(ok);
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK(st.form == L::InstrHookForm::Range);
    LIFT_CHECK_EQ_U32(st.lo, kPosA);
    LIFT_CHECK_EQ_U32(st.hi, kPosA + 8u);
    LIFT_CHECK_EQ_U32(st.pos, 0u);  // form != Pos ⇒ pos 保持 0

    dispatchAt(mem, cpu, kPosA - 1u);  // lo-1：不命中
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 0);
    dispatchAt(mem, cpu, kPosA);  // lo：命中
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 1);
    dispatchAt(mem, cpu, kPosA + 7u);  // hi-1：命中
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 2);
    dispatchAt(mem, cpu, kPosA + 8u);  // hi：**开区间** ⇒ 不命中
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 2);
    dispatchAt(mem, cpu, kPosA + 4u);  // 区间内：命中
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 3);
    // 换脚本（同一个 pos）⇒ 不命中（脚本过滤是 Range 的一部分）。
    dispatchAt(mem, cpu, kPosA + 4u, kOtherScriptId);
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 3);
    L::instrHookClear();
}

// =====================================================================================
// ⑬ S2c-2 · `instr-hook/add-ex-script`：`{Script}` = 整本脚本的每条指令
//
//   红 = `{Script}` 被当成"任意脚本都命中"（换脚本仍中）或只能命中一个 pos：
//   判据：同一脚本两条不同 pos 都中；换脚本 ⇒ 不中；回到原脚本 ⇒ 又中。
// =====================================================================================
void caseAddExScript() {
    lift_test::g_current_case = "instr-hook/add-ex-script";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool ok = false;
    const std::uint32_t h = addExHook(0x62u, L::InstrHookForm::Script, kScript, 0, 0,
                                      L::InstrHookKind::Sub, &ok);
    LIFT_CHECK(ok);
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK(st.form == L::InstrHookForm::Script);
    LIFT_CHECK(st.script == kScript);
    LIFT_CHECK_EQ_U32(st.pos, 0u);
    LIFT_CHECK_EQ_U32(st.lo, 0u);
    LIFT_CHECK_EQ_U32(st.hi, 0u);
    LIFT_CHECK_EQ_U32(st.opcode, 0u);

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 1);
    dispatchAt(mem, cpu, kPosA + 0x10u);  // 另一条指令（同一个脚本）
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 2);
    dispatchAt(mem, cpu, kPosA, kOtherScriptId);  // 换脚本 ⇒ 0 命中
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 2);
    dispatchAt(mem, cpu, kPosA + 0x20u);  // 回到原脚本 ⇒ 又命中（反面自检）
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.hits), 3);
    L::instrHookClear();
}

// =====================================================================================
// ⑭ S2c-2 · `instr-hook/add-ex-opcode-gate`：`{opcode}` 的匹配 + `has_opcode_entry` 闸门
//
//   红 = ① 没有 `{opcode}` 订阅时仍每拍读 `rd32(pc)`（闸门恒 true）；② 有订阅时**不**读
//        （闸门恒 false / `recomputeGates` 不维护）；③ 不判 opcode / 不判脚本；
//        ④ 读不到 opcode 时编 0（未提交 pc 被当成 opcode 0 命中）。
//   ★ 仪器 = `lift::g_access`（最近一次 guest 访存的 EA）；②的正控制证明"没读"不是仪器坏了。
// =====================================================================================
void caseAddExOpcodeGate() {
    lift_test::g_current_case = "instr-hook/add-ex-opcode-gate";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    constexpr std::uint32_t kOpX = 0x72u;
    constexpr std::uint32_t kOpY = 0x73u;
    LIFT_CHECK(put32(mem, kPcA, kOpX));

    // 一条普通 Pos 订阅（无 `{opcode}`）：跑两拍把 `script_id` 缓存下来 ⇒ 之后没有名字解析的读。
    bool pos_ok = false;
    const std::uint32_t pos_h = addExHook(0x63u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                          L::InstrHookKind::Sub, &pos_ok);
    LIFT_CHECK(pos_ok);
    dispatchAt(mem, cpu, kPosA);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::g_access.ea != kPcA);  // ① 没有 {opcode} 订阅 ⇒ 不读 pc

    // ② `{script,opcode,X}`：pc=X ⇒ 命中；同一个仪器读出"读了 pc"（正控制）。
    //   ★ 跑两拍：第一拍 `matchEntry` 要解析脚本名（`frameName`，最后访问的是名字表），
    //     第二拍 `Entry::script_id` 已缓存 ⇒ 本拍最后一次访存就是闸门读的 `rd32(pc)`。
    bool op_ok = false;
    const std::uint32_t op_h = addExHook(0x63u, L::InstrHookForm::Opcode, kScript, kOpX, 0,
                                         L::InstrHookKind::Sub, &op_ok);
    LIFT_CHECK(op_ok);
    dispatchAt(mem, cpu, kPosA);
    dispatchAt(mem, cpu, kPosA);
    L::InstrHookStatus os;
    LIFT_CHECK(L::instrHookStats(op_h, &os));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(os.hits), 2);
    LIFT_CHECK(os.form == L::InstrHookForm::Opcode);
    LIFT_CHECK(os.script == kScript);
    LIFT_CHECK_EQ_U32(os.opcode, kOpX);
    LIFT_CHECK_EQ_U32(L::g_access.ea, kPcA);  // ★ 闸门为真时确实读 pc

    // ③ pc=Y ⇒ 不命中（按 opcode 匹配）。
    LIFT_CHECK(put32(mem, kPcA, kOpY));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(op_h, &os));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(os.hits), 2);

    // ④ `{script,opcode}` 的 script 过滤：同一个 opcode、换脚本 ⇒ 不命中。
    LIFT_CHECK(put32(mem, kPcA, kOpX));
    dispatchAt(mem, cpu, kPosA, kOtherScriptId);
    LIFT_CHECK(L::instrHookStats(op_h, &os));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(os.hits), 2);

    // ⑤ 未提交 pc（`rd32` 读不到）⇒ **不命中**（⛔ 不编 0：0 是合法 opcode）。
    //   ★ 复审 F3（S3）：只订 0x72 的形态区分不出"读失败编 0"（0 ≠ 0x72 照样不命中）⇒ 这里再装
    //     一条 **opcode == 0** 的订阅：正确实现在未提交 pc 上一拍都不命中，编 0 会假命中。
    bool zero_ok = false;
    const std::uint32_t zero_h = addExHook(0x63u, L::InstrHookForm::Opcode, std::string(), 0u, 0,
                                           L::InstrHookKind::Sub, &zero_ok);
    LIFT_CHECK(zero_ok);
    constexpr std::uint32_t kUncommittedPos = L::kScriptHeaderLen + 0xC0000u;
    dispatchAt(mem, cpu, kUncommittedPos);
    LIFT_CHECK(L::instrHookStats(op_h, &os));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(os.hits), 2);
    L::InstrHookStatus zs;
    LIFT_CHECK(L::instrHookStats(zero_h, &zs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(zs.hits), 0);  // ★ 编 0 ⇒ 这里红

    // ⑤b 正控制：**真读到 0** 时那条订阅必须命中（证明 ⑤ 的 0 不是"订阅是死的"）。
    LIFT_CHECK(put32(mem, kPcA, 0u));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(zero_h, &zs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(zs.hits), 1);
    LIFT_CHECK(L::instrHookStats(op_h, &os));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(os.hits), 2);  // 0 ≠ 0x72
    LIFT_CHECK(put32(mem, kPcA, kOpX));
    // 撤掉 opcode==0 的订阅（否则 ⑥ 的"没有 {opcode} 条目 ⇒ 不读 pc"判不了）。
    LIFT_CHECK(L::instrHookRemove(zero_h));

    // ⑥ 撤掉 `{opcode}` 条目 ⇒ `has_opcode_entry` 归 false（`recomputeGates` 真维护）⇒ 不再读 pc。
    LIFT_CHECK(L::instrHookRemove(op_h));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::g_access.ea != kPcA);
    L::InstrHookStatus ps;
    LIFT_CHECK(L::instrHookStats(pos_h, &ps));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ps.hits), 7);  // ①2 + ②2 + ③1 + ⑤b1 + ⑥1（④⑤不中）

    // ⑦ `releaseOwner` 也要重算：装一条全局 `{opcode}`（空 script ⇒ 不解析名字，正控制干净）⇒ 读 pc；
    //   释放 owner ⇒ 归 false ⇒ 不再读。
    bool rel_ok = false;
    addExHook(0x63u, L::InstrHookForm::Opcode, std::string(), kOpX, 0, L::InstrHookKind::Sub, &rel_ok);
    LIFT_CHECK(rel_ok);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(L::g_access.ea, kPcA);
    L::instrHookReleaseOwner(0x63u);
    LIFT_CHECK(L::instrHookList().empty());  // pos_h 也是这个 owner
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::g_access.ea != kPcA);

    // ⑧ `clear()` 也要重算：再装一条 `{opcode}` ⇒ 读 pc；`instrHookClear()` ⇒ 不再读。
    bool clr_ok = false;
    addExHook(0x64u, L::InstrHookForm::Opcode, std::string(), kOpX, 0, L::InstrHookKind::Sub, &clr_ok);
    LIFT_CHECK(clr_ok);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(L::g_access.ea, kPcA);
    L::instrHookClear();
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::g_access.ea != kPcA);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑮ S2c-2 · `instr-hook/pending-multi-slot`：同拍两条订阅各 patch 一个**不同**地址
//
//   红 = pending 仍是单槽（第二条把第一条的 raw 覆盖 / 提前写回）⇒ 下一拍只恢复一条、
//        另一条的值留在 guest 里（净变化不再 0），或两条的 `restores` 不是各 1。
//   判据：两条都生效 → 下一拍两条都恢复成**各自最初**的 raw、各 `restores == 1`、`conflicts == 0`。
// =====================================================================================
void casePendingMultiSlot() {
    lift_test::g_current_case = "instr-hook/pending-multi-slot";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    // 第二个地址的初值（local-int 1）：语义 5（⛔ 不是 0）。
    LIFT_CHECK(put32(mem, localIntAddr(1u), enc(5u)));

    bool a_ok = false;
    bool b_ok = false;
    const std::uint32_t a = addExHook(0x71u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &a_ok);
    const std::uint32_t b = addExHook(0x71u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &b_ok);
    LIFT_CHECK(a_ok);
    LIFT_CHECK(b_ok);
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookSetPatch(a, true, L::InstrPatchKind::LocalPtrInt, 0u, 7u, 0u, &err));
    LIFT_CHECK(L::instrHookSetPatch(b, true, L::InstrPatchKind::LocalInt, 1u, 9u, 0u, &err));

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(7u));         // 第一条生效
    LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(1u)), enc(9u));  // ★ 第二条也生效（修前被单槽吞掉）

    // 下一条脚本指令派发：恢复**全部**槽（各自 CAS）。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));
    LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(1u)), enc(5u));
    L::InstrHookStatus as;
    L::InstrHookStatus bs;
    LIFT_CHECK(L::instrHookStats(a, &as));
    LIFT_CHECK(L::instrHookStats(b, &bs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(as.restores), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(bs.restores), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(as.restore_conflicts), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(bs.restore_conflicts), 0);
    L::instrHookReleaseOwner(0x71u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑯ S2c-2 · `instr-hook/pending-same-addr`：同址两次写 ⇒ 一个槽、恢复回**最初** raw
//
//   红 = 每条写各挂一个槽 ⇒ 恢复时第一条 CAS 冲突（当前值是第二条的 written）、只写回第二个 raw
//        （= 第一次改后的值），净变化不再是 0；或 `written` 不是最后一次。
//   判据：guest 最后一次 = enc(9)（后注册者）；下一拍 = enc(3)（**最初** raw，不是 enc(7)）；
//        第一个开窗者 `restores == 1`，第二个 0（同址合并：一个窗口一个 owner），`conflicts == 0`。
// =====================================================================================
void casePendingSameAddr() {
    lift_test::g_current_case = "instr-hook/pending-same-addr";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool a_ok = false;
    bool b_ok = false;
    const std::uint32_t a = addExHook(0x72u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &a_ok);
    const std::uint32_t b = addExHook(0x72u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &b_ok);
    LIFT_CHECK(a_ok);
    LIFT_CHECK(b_ok);
    LIFT_CHECK(a < b);
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookSetPatch(a, true, L::InstrPatchKind::LocalPtrInt, 0u, 7u, 0u, &err));
    LIFT_CHECK(L::instrHookSetPatch(b, true, L::InstrPatchKind::LocalPtrInt, 0u, 9u, 0u, &err));

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(9u));  // written = 最后一次
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));  // ★ 最初 raw（若两个槽 ⇒ 会剩 enc(7)）
    L::InstrHookStatus as;
    L::InstrHookStatus bs;
    LIFT_CHECK(L::instrHookStats(a, &as));
    LIFT_CHECK(L::instrHookStats(b, &bs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(as.restores), 1);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(bs.restores), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(as.restore_conflicts), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(bs.restore_conflicts), 0);
    L::instrHookReleaseOwner(0x72u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑰ S2c-2 · `instr-hook/pending-remove-isolation`：摘一条只结算**它开的**槽
//
//   红 = `instrHookRemove(a)` 调 `restorePendingLocked()`（把 b 的槽也提前写回）⇒ b 的地址在
//        remove 之后就变回原值（b 的那次覆盖被静默取消）。
//   判据：remove(a) 之后 a 的地址 = 最初 raw、b 的地址仍是 enc(9)；下一次派发才恢复 b
//        （`b.restores == 1`）。**归属**：同址合并的槽归第一个开窗者 ⇒ 这里两条不同地址、各自开窗。
// =====================================================================================
void casePendingRemoveIsolation() {
    lift_test::g_current_case = "instr-hook/pending-remove-isolation";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    LIFT_CHECK(put32(mem, localIntAddr(1u), enc(5u)));

    bool a_ok = false;
    bool b_ok = false;
    const std::uint32_t a = addExHook(0x73u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &a_ok);
    const std::uint32_t b = addExHook(0x73u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &b_ok);
    LIFT_CHECK(a_ok);
    LIFT_CHECK(b_ok);
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookSetPatch(a, true, L::InstrPatchKind::LocalPtrInt, 0u, 7u, 0u, &err));
    LIFT_CHECK(L::instrHookSetPatch(b, true, L::InstrPatchKind::LocalInt, 1u, 9u, 0u, &err));

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(7u));
    LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(1u)), enc(9u));

    LIFT_CHECK(L::instrHookRemove(a));
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));          // a 的槽：结算
    LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(1u)), enc(9u)); // ★ b 的槽：一个字节都不动

    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(1u)), enc(5u));
    L::InstrHookStatus bs;
    LIFT_CHECK(L::instrHookStats(b, &bs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(bs.restores), 1);
    L::instrHookReleaseOwner(0x73u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑱ S2c-2 · `instr-hook/pending-slot-limit`：槽上限 8 ⇒ 第 9 条 `skips += 1`（⛔ 不静默丢）
//
//   红 = 槽上限不存在 / 超限静默丢 ⇒ 第 9 条写了却没有恢复（净变化非 0），或 `skips` 不涨。
//   判据：8 条各写一个不同地址 → 都生效；第 9 条**不写**、`skips == 1`；下一拍 8 条都恢复、
//        各 `restores == 1`，第 9 条的地址保持最初 raw。
// =====================================================================================
void casePendingSlotLimit() {
    lift_test::g_current_case = "instr-hook/pending-slot-limit";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    // local-int 0..7 的初值 = 语义 0x20+i（8 个不同地址，int_count = 8）。
    for (std::uint32_t i = 0; i < 8u; ++i) {
        LIFT_CHECK(put32(mem, localIntAddr(i), enc(0x20u + i)));
    }

    std::uint32_t handles[9] = {};
    for (std::uint32_t i = 0; i < 9u; ++i) {
        bool ok = false;
        handles[i] = addExHook(0x74u, L::InstrHookForm::Pos, kScript, kPosA, 0, L::InstrHookKind::Sub, &ok);
        LIFT_CHECK(ok);
        const char* err = nullptr;
        // 第 9 条 patch 的是 localPtrInt 0（= kTarget，第 9 个不同地址）。
        const bool set = i < 8u
                             ? L::instrHookSetPatch(handles[i], true, L::InstrPatchKind::LocalInt, i, 0x30u + i, 0u, &err)
                             : L::instrHookSetPatch(handles[i], true, L::InstrPatchKind::LocalPtrInt, 0u, 0x30u + i, 0u, &err);
        LIFT_CHECK(set);
    }
    dispatchAt(mem, cpu, kPosA);
    for (std::uint32_t i = 0; i < 8u; ++i) {
        LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(i)), enc(0x30u + i));  // 前 8 条生效
    }
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));  // ★ 第 9 条：没写（没有槽可恢复）
    L::InstrHookStatus ninth;
    LIFT_CHECK(L::instrHookStats(handles[8], &ninth));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(ninth.skips), 1);

    dispatchAt(mem, cpu, kPosB);
    for (std::uint32_t i = 0; i < 8u; ++i) {
        LIFT_CHECK_EQ_U32(mem.rd32(localIntAddr(i)), enc(0x20u + i));  // 全部恢复
        L::InstrHookStatus st;
        LIFT_CHECK(L::instrHookStats(handles[i], &st));
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restores), 1);
    }
    L::instrHookReleaseOwner(0x74u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑲ S2c-2 复审 F7 · `instr-hook/global-int-last-id`：GlobalInt 的下标边界（count 是槽数）
//
//   红 = 判据写成 `index > count`（off-by-one）⇒ `{globalInt: count}` 通过校验并写到**池外一格**。
//   判据：`index == count-1` 命中（写到最后一个合法槽）；`index == count` **不命中**（skips += 1、
//        池外那一格一个字节都不动）；下一拍合法槽恢复回最初 raw。
// =====================================================================================
void caseGlobalIntLastId() {
    lift_test::g_current_case = "instr-hook/global-int-last-id";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    // 池的槽数 = kIntCount（`makeFakeEngine` 摆的 `kScriptGlobalIntCountOffset`）⇒ 合法 id 0..kIntCount-1。
    const std::uint32_t last = kIntCount - 1u;
    LIFT_CHECK(put32(mem, globalIntAddr(last), enc(3u)));
    // 池外一格：放一个可辨认的初值 ⇒ 越界写会被看见（⛔ 不靠"读到 0"判）。
    LIFT_CHECK(put32(mem, globalIntAddr(kIntCount), enc(11u)));

    bool a_ok = false;
    bool b_ok = false;
    const std::uint32_t a = addExHook(0x75u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &a_ok);
    const std::uint32_t b = addExHook(0x75u, L::InstrHookForm::Pos, kScript, kPosA, 0,
                                      L::InstrHookKind::Sub, &b_ok);
    LIFT_CHECK(a_ok);
    LIFT_CHECK(b_ok);
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookSetPatch(a, true, L::InstrPatchKind::GlobalInt, last, 7u, 0u, &err));
    LIFT_CHECK(L::instrHookSetPatch(b, true, L::InstrPatchKind::GlobalInt, kIntCount, 13u, 0u, &err));

    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(globalIntAddr(last)), enc(7u));       // 最后一个合法 id：命中
    LIFT_CHECK_EQ_U32(mem.rd32(globalIntAddr(kIntCount)), enc(11u)); // ★ 池外一格：不动
    L::InstrHookStatus as;
    L::InstrHookStatus bs;
    LIFT_CHECK(L::instrHookStats(a, &as));
    LIFT_CHECK(L::instrHookStats(b, &bs));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(as.skips), 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(bs.skips), 1);  // 越界 ⇒ skip（有回执、不静默）
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(globalIntAddr(last)), enc(3u));  // 恢复最初 raw
    L::instrHookReleaseOwner(0x75u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ⑳ scriptlet（POC）：编码 / 入口 jmp 覆盖 / ScriptArg 裸 raw / active 栈
//
//   红 = ① `scriptletBuild` 的 44 B 例错位（一条错，后面全错，而且不报错）；
//        ② 入口 `[pc+8]` 没被改成 `(slot−body)>>2` / 恢复时没回原 raw；
//        ③ `ScriptArg` 被当成语义值做了 ENC（type 0 的 raw 不该过编码）；
//        ④ 进入 scratch 仍派发插件 / 离开后 active 层不弹（槽泄漏 + scriptlet 内部对外可见）。
// =====================================================================================
constexpr std::uint32_t kPosJmp = 0x0200u;
constexpr std::uint32_t kJmpPc = kBody + (kPosJmp - L::kScriptHeaderLen);
constexpr std::uint32_t kResumeRaw = 0x53u;

std::uint32_t le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool putJmp(L::GuestMemory& mem, std::uint32_t pc, std::uint32_t raw) {
    return put32(mem, pc, 0x8Cu) && put32(mem, pc + 4, 0u) && put32(mem, pc + 8, raw);
}

struct ScriptletCall {
    const L::ScriptletOp* ops = nullptr;
    std::size_t count = 0;
    bool called = false;
    bool ok = false;
    const char* err = nullptr;
};

void scriptletSinkOnHits(void* user, const L::InstrHit* hits, std::size_t count) {
    auto* call = static_cast<ScriptletCall*>(user);
    if (call == nullptr || count == 0) return;
    call->called = true;
    call->ok = L::instrHookScriptlet(hits[0].handle, call->ops, call->count, &call->err);
}

void caseScriptletBuild() {
    lift_test::g_current_case = "instr-hook/scriptlet-build";
    L::ScriptletOp ops[2];
    ops[0].kind = L::ScriptletOpKind::MovGlobal;
    ops[0].id = 0x708001u;
    ops[0].value = 3u;
    ops[1].kind = L::ScriptletOpKind::CallScript;
    ops[1].id = 0x51F1u;
    std::uint8_t buf[64] = {};
    std::size_t len = 0;
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookScriptletBuild(ops, 2, kResumeRaw, buf, sizeof buf, &len, &err));
    LIFT_CHECK(err == nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(len), 44);
    static const std::uint32_t kExpected[11] = {
        0x55u, 3u, 0x708001u, 0u, 3u,          // mov (global-int 0x708001) 3
        0x03u, 0u, 0x51F1u,                    // call-script 0x51F1
        0x8Cu, 0u, kResumeRaw,                 // 尾条 jmp <原 raw>
    };
    for (int i = 0; i < 11; ++i) LIFT_CHECK_EQ_U32(le32(buf + 4 * i), kExpected[i]);
    // 白名单是结构性的：>16 条 / 未知 op 都被编码器拒（⛔ 不静默写半条）。
    L::ScriptletOp many[static_cast<std::size_t>(L::kScriptletMaxOps) + 1] = {};
    LIFT_CHECK(!L::instrHookScriptletBuild(
        many, static_cast<std::size_t>(L::kScriptletMaxOps) + 1, 0u, buf, sizeof buf, &len, &err));
    LIFT_CHECK(err != nullptr && std::strcmp(err, "too_many_ops") == 0);
    L::ScriptletOp bad = ops[0];
    bad.kind = static_cast<L::ScriptletOpKind>(7);
    LIFT_CHECK(!L::instrHookScriptletBuild(&bad, 1, 0u, buf, sizeof buf, &len, &err));
    LIFT_CHECK(err != nullptr && std::strcmp(err, "bad_op") == 0);
}

// `callGuest`（= AGE `call`，opcode 0x8F）：编码 / 越界 / 栈平衡（编码层）。
// ★ 两个位置都钉：`0x2814` 是任务书给的字面量（实测在 ALCHEMY.BIN 里是 `call-script 5111`），
//   `0x283C` 才是 `sub 3f7 1` 的**下一条** `call label_0000146c`（消费方用这个）。
constexpr std::uint32_t kCallGuestTaskPos = 0x2814u;
constexpr std::uint32_t kCallGuestRealPos = 0x283Cu;

void caseScriptletCallGuest() {
    lift_test::g_current_case = "instr-hook/scriptlet-call-guest";
    L::ScriptletOp op;
    op.kind = L::ScriptletOpKind::CallGuest;
    op.pos = kCallGuestTaskPos;
    std::uint8_t buf[64] = {};
    std::size_t len = 0;
    const char* err = nullptr;
    // ① 12 B：`0x8F / 0 / (pos − 0x3C) >>> 2`（任务书给的字面量）。
    LIFT_CHECK(L::instrHookScriptletBuild(&op, 1, kResumeRaw, buf, sizeof buf, &len, &err));
    LIFT_CHECK(err == nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(len), 24);  // 12 B call + 12 B 尾条 jmp
    LIFT_CHECK_EQ_U32(le32(buf + 0), 0x8Fu);
    LIFT_CHECK_EQ_U32(le32(buf + 4), 0u);
    LIFT_CHECK_EQ_U32(le32(buf + 8), (kCallGuestTaskPos - L::kScriptHeaderLen) >> 2);
    LIFT_CHECK_EQ_U32(le32(buf + 8), 0x09F6u);
    // ② 真实目标（`call label_0000146c` @ ALCHEMY.BIN `0x283C`）：raw = 0xA00。
    op.pos = kCallGuestRealPos;
    LIFT_CHECK(L::instrHookScriptletBuild(&op, 1, kResumeRaw, buf, sizeof buf, &len, &err));
    LIFT_CHECK_EQ_U32(le32(buf + 0), 0x8Fu);
    LIFT_CHECK_EQ_U32(le32(buf + 4), 0u);
    LIFT_CHECK_EQ_U32(le32(buf + 8), 0x0A00u);
    LIFT_CHECK_EQ_U32(le32(buf + 12), 0x8Cu);  // 尾条 jmp 从 +12 开始
    LIFT_CHECK_EQ_U32(le32(buf + 16), 0u);
    LIFT_CHECK_EQ_U32(le32(buf + 20), kResumeRaw);
    // ③ ★ 栈平衡（编码层）：`call` 只有 1 个操作数 ⇒ 压入的返回位置 = 本 op 的位置 + 3 个 dword；
    //   尾条 jmp 正好从 payload +12（= 3 dword）开始 ⇒ 被调块最后那条 `ret` 弹回的**就是尾条 jmp**。
    //   （0x6058 = `ret` 由语料保证；编码层只需这条位置等式，真机语义由 60-ops-frame 的 0x8f/0x5 规定。）
    const std::uint32_t call_dwords = 12u / 4u;
    LIFT_CHECK_EQ_U32(call_dwords, 1u + 2u * 1u);
    const std::uint32_t call_pos = (L::kScriptletArenaEa - kBody) >> 2;
    const std::uint32_t trailer_pos = (L::kScriptletArenaEa + 12u - kBody) >> 2;
    LIFT_CHECK_EQ_U32(trailer_pos, call_pos + call_dwords);
    // ④ 越界 / 未对齐 ⇒ `bad_target`（⛔ 不写半条、⛔ 不静默截断）。
    const std::uint32_t bad_pos[] = {
        L::kScriptHeaderLen - 1u,                       // 0x3B：位置空间之外
        L::kScriptHeaderLen + 0x01000000u,              // 恰好 16 MiB（脚本体上界，开区间）
        0xFFFFFFFFu,                                    // 大数（raw 会被截断）
        kCallGuestRealPos + 1u,                         // 未 4 字节对齐
    };
    for (std::size_t i = 0; i < sizeof bad_pos / sizeof bad_pos[0]; ++i) {
        op.pos = bad_pos[i];
        LIFT_CHECK(!L::instrHookScriptletBuild(&op, 1, kResumeRaw, buf, sizeof buf, &len, &err));
        LIFT_CHECK(err != nullptr && std::strcmp(err, "bad_target") == 0);
    }
}

// `callGuest` 的 **body 相关**校验：目标落在 scriptlet arena ⇒ `bad_target`，且入口一个字节都不写。
void caseScriptletCallGuestTarget() {
    lift_test::g_current_case = "instr-hook/scriptlet-call-guest-target";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    // 自造一个"脚本体紧邻 arena"的帧 ⇒ 让 arena 检查可达（正常 body 离 arena 很远）。
    constexpr std::uint32_t kArenaBody = L::kScriptletArenaEa - 0x1000u;
    LIFT_CHECK(mem.commitZeroed(kArenaBody, 0x1000u, L::RegionKind::Other, "instr-hook-arena-body"));
    LIFT_CHECK(put32(mem, kFrameEa + kFrameBodyOff, kArenaBody));
    LIFT_CHECK(putJmp(mem, kArenaBody, kResumeRaw));
    LIFT_CHECK(put32(mem, kFrameEa + kFramePcOff, kArenaBody));

    bool added = false;
    const std::uint32_t h = addHook(0x93u, L::kScriptHeaderLen, &added);
    LIFT_CHECK(added);
    LIFT_CHECK(h != 0);
    L::ScriptletOp op;
    op.kind = L::ScriptletOpKind::CallGuest;
    op.pos = L::kScriptHeaderLen + 0x1000u;  // body + 0x1000 = arena 起点
    ScriptletCall call;
    call.ops = &op;
    call.count = 1;
    L::InstrHookSink sink;
    sink.user = &call;
    sink.on_hits = &scriptletSinkOnHits;
    L::instrHookAddSink(sink);

    L::instrHookProbe(cpu);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "bad_target") == 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);
    LIFT_CHECK_EQ_U32(mem.rd32(kArenaBody), 0x8Cu);        // 入口 jmp 没被改写
    LIFT_CHECK_EQ_U32(mem.rd32(kArenaBody + 8), kResumeRaw);

    L::instrHookRemoveSink(&call);
    L::instrHookReleaseOwner(0x93u);
    LIFT_CHECK(L::instrHookList().empty());
}

void caseScriptletEntry() {
    lift_test::g_current_case = "instr-hook/scriptlet-entry";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    LIFT_CHECK(putJmp(mem, kJmpPc, kResumeRaw));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(0x91u, kPosJmp, &added);
    LIFT_CHECK(added);
    L::ScriptletOp ops[2];
    ops[0].kind = L::ScriptletOpKind::MovGlobal;
    ops[0].id = 0x708001u;
    ops[0].value = 3u;
    ops[1].kind = L::ScriptletOpKind::CallScript;
    ops[1].id = 0x51F1u;
    ScriptletCall call;
    call.ops = ops;
    call.count = 2;
    L::InstrHookSink sink;
    sink.user = &call;
    sink.on_hits = &scriptletSinkOnHits;
    L::instrHookAddSink(sink);

    // ① 入口那一拍：payload 写进 slot 0、`[pc+8]` 改成 delta。
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK(call.err == nullptr);
    static const std::uint32_t kExpected[11] = {
        0x55u, 3u, 0x708001u, 0u, 3u, 0x03u, 0u, 0x51F1u, 0x8Cu, 0u, kResumeRaw};
    for (int i = 0; i < 11; ++i) {
        LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 4u * static_cast<std::uint32_t>(i)),
                          kExpected[i]);
    }
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8),
                      (L::kScriptletArenaEa - kBody) >> 2);  // delta = (slot − body)/4
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 1);

    // ② 进入 scratch：不派发任何 handler；入口 raw 在派发前已恢复。
    call.called = false;
    dispatchAt(mem, cpu, L::kScriptHeaderLen + (L::kScriptletArenaEa - kBody));
    LIFT_CHECK(!call.called);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 1);

    // ③ 离开 scratch（同一帧回到 body）⇒ active 栈弹出。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK(!call.called);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    // ④ 入口 type ≠ 0 ⇒ 回执 bad_entry，payload / 入口一个字节都不写。
    LIFT_CHECK(put32(mem, kJmpPc + 4, 5u));
    call.called = false;
    call.ok = false;
    call.err = nullptr;
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "bad_entry") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);
    LIFT_CHECK(put32(mem, kJmpPc + 4, 0u));

    L::instrHookRemoveSink(&call);
    L::instrHookReleaseOwner(0x91u);
    LIFT_CHECK(L::instrHookList().empty());
}

void caseScriptArgPatch() {
    lift_test::g_current_case = "instr-hook/script-arg-raw";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    LIFT_CHECK(putJmp(mem, kJmpPc, kResumeRaw));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(0x92u, kPosJmp, &added);
    LIFT_CHECK(added);
    const char* err = nullptr;
    // ★ 故意用与 ENC 可区分的一个值：如果实现走 encodeInt，下面这一条会红。
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::ScriptArg, 1u, 0xDEADBEEFu, 0u, &err));
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), 0xDEADBEEFu);  // 裸 raw（⛔ 不 encode）
    // 下一拍派发 ⇒ CAS 恢复入口原 raw。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);

    // 操作数 type ≠ 0 ⇒ 目标不成立 ⇒ skips += 1、一个字节都不写。
    LIFT_CHECK(put32(mem, kJmpPc + 4, 5u));
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::ScriptArg, 1u, 0x11111111u, 0u, &err));
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.skips), 1);
    LIFT_CHECK(put32(mem, kJmpPc + 4, 0u));

    L::instrHookReleaseOwner(0x92u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ㉓ `instr-hook/local-ptr-int`：`LocalPtrInt` = "**解引用 + int 语义**"（⛔ 不是指针槽）
//
//   判据：
//   ① `{LocalPtrInt:0}` 写 ⇒ raw = `ENC(7,key)`、`DEC(raw) == 7`；下一拍恢复最初 raw；
//   ② 下标上界：`index > 63` ⇒ `instrHookSetPatch` 回 `bad_target`；
//   ③ 目标解析：指针 0 / `index >= ptr_count` ⇒ 本拍 `skips += 1`、guest 一个字节都不写
//      （⛔ 不静默改相邻槽，也不写指针槽本身）。
//   红了 = 解引用退化 / 写错地址 / 坏目标静默落地。
// =====================================================================================
void caseLocalPtrIntTargets() {
    lift_test::g_current_case = "instr-hook/local-ptr-int";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(0x96u, kPosA, &added);
    LIFT_CHECK(added);
    const char* err = nullptr;
    // ② 下标上界（失败不改已有覆盖状态：此时还没装过）。
    LIFT_CHECK(!L::instrHookSetPatch(h, true, L::InstrPatchKind::LocalPtrInt, 64u, 1u, 0u, &err));
    LIFT_CHECK(err != nullptr && std::strcmp(err, "bad_target") == 0);

    // ① LocalPtrInt：写语义值 7 ⇒ 目标 dword = ENC(7)；下一拍恢复最初 raw。
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::LocalPtrInt, 0u, 7u, 0u, &err));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(7u));
    LIFT_CHECK_EQ_U32(L::decodeInt(mem.rd32(kTarget), kKey), 7u);
    LIFT_CHECK_EQ_U32(mem.rd32(kPtrSlot), kTarget);  // ★ 指针槽本身没被改
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));  // 最初 raw

    // ③ 指针 0（ptr 1 = 0）⇒ 本拍不写、`skips += 1`。
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::LocalPtrInt, 1u, 9u, 0u, &err));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.skips), 1);

    // ③ 越界（`index == ptr_count` = 2）⇒ 同样 `skips += 1`。
    LIFT_CHECK(L::instrHookSetPatch(h, true, L::InstrPatchKind::LocalPtrInt, 2u, 9u, 0u, &err));
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_U32(mem.rd32(kTarget), enc(3u));
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.skips), 2);

    L::instrHookReleaseOwner(0x96u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ㉑ `movLocal`（= `mov (local-int id) value`，opcode 0x55、operand 1 type **9**）
//
//   判据：
//   ① 编码 = `55 / 9 / id / 0 / value`（20 B）+ 尾条 jmp；与 `movGlobal` **同构**，只有 operand 1
//      的 type 不同（9 vs 3）。红了 = local 形式编成 global / float（引擎去写全局池 / 写一个
//      float 立即数 ⇒ 目标 local 一个字节都没变，静默不生效）。
//   ② `id` 必须 `< 当前帧 int_count`（夹具 = 8）：`0xA44C`（INFOIT 的 tab 槽）与边界 `8` ⇒
//      `bad_target`，入口一个字节都不写、不占槽；合法槽（3 < 8）⇒ 接受、payload 逐 u32 落地。
//      红了 = 越界 id 写进相邻 local / 池外，或校验把合法槽也拒了。
// =====================================================================================
void caseScriptletMovLocal() {
    lift_test::g_current_case = "instr-hook/scriptlet-mov-local";
    // ① 编码：`55 / 9 / id / 0 / value`（20 B）+ 尾条 `8C / 0 / resume`（12 B）。
    L::ScriptletOp op;
    op.kind = L::ScriptletOpKind::MovLocal;
    op.id = 0xA44Cu;
    op.value = 1u;
    std::uint8_t buf[64] = {};
    std::size_t len = 0;
    const char* err = nullptr;
    LIFT_CHECK(L::instrHookScriptletBuild(&op, 1, kResumeRaw, buf, sizeof buf, &len, &err));
    LIFT_CHECK(err == nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(len), 32);
    static const std::uint32_t kExpected[8] = {
        0x55u, 9u, 0xA44Cu, 0u, 1u,  // mov (local-int 0xA44C) 1
        0x8Cu, 0u, kResumeRaw,       // 尾条 jmp <原 raw>
    };
    for (int i = 0; i < 8; ++i) LIFT_CHECK_EQ_U32(le32(buf + 4 * i), kExpected[i]);
    // ② 与 `movGlobal` 的 **type 字节**不同（9 vs 3）；同 id/value 下其余 24 B 逐字节相同。
    std::uint8_t gbuf[64] = {};
    std::size_t glen = 0;
    L::ScriptletOp gop = op;
    gop.kind = L::ScriptletOpKind::MovGlobal;
    LIFT_CHECK(L::instrHookScriptletBuild(&gop, 1, kResumeRaw, gbuf, sizeof gbuf, &glen, &err));
    LIFT_CHECK(err == nullptr);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(glen), 32);
    LIFT_CHECK_EQ_U32(le32(buf + 4), 9u);   // local-int ⇒ type 9
    LIFT_CHECK_EQ_U32(le32(gbuf + 4), 3u);  // global-int ⇒ type 3
    LIFT_CHECK(std::memcmp(buf + 8, gbuf + 8, 24) == 0);

    // ③ 帧内上界（`instrHookScriptlet` 查；编码器是纯函数、不查）。
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    LIFT_CHECK(putJmp(mem, kJmpPc, kResumeRaw));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(0x94u, kPosJmp, &added);
    LIFT_CHECK(added);
    LIFT_CHECK(h != 0);
    ScriptletCall call;
    call.ops = &op;
    call.count = 1;
    L::InstrHookSink sink;
    sink.user = &call;
    sink.on_hits = &scriptletSinkOnHits;
    L::instrHookAddSink(sink);

    // 0xA44C ≥ int_count（8）⇒ `bad_target`；入口 raw 不动、active 不压栈（没占槽、没写 payload）。
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "bad_target") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    // 边界：`id == int_count` 也不许（判据是 `<`，⛔ 不是 `<=`）。
    op.id = 8u;
    call.called = false;
    call.ok = false;
    call.err = nullptr;
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "bad_target") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    // 正控制：合法槽（3 < 8）⇒ 接受，payload 逐 u32 落在入口指向的那个槽里。
    op.id = 3u;
    op.value = 0x2Au;
    call.called = false;
    call.ok = false;
    call.err = nullptr;
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK(call.err == nullptr);
    const std::uint32_t slot = kBody + (mem.rd32(kJmpPc + 8) << 2);
    static const std::uint32_t kLocal[8] = {
        0x55u, 9u, 3u, 0u, 0x2Au,  // mov (local-int 3) 0x2A
        0x8Cu, 0u, kResumeRaw,
    };
    for (int i = 0; i < 8; ++i) {
        LIFT_CHECK_EQ_U32(mem.rd32(slot + 4u * static_cast<std::uint32_t>(i)), kLocal[i]);
    }
    // 离开 scratch（同帧回到 body）⇒ 入口 raw 恢复、active 弹出。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    L::instrHookRemoveSink(&call);
    L::instrHookReleaseOwner(0x94u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ㉔ `tick.scriptletImage(bytes, opts?)`：构建期**已编码**的镜像（+ 可选 param）
//
//   判据（红了意味着什么）：
//   ① 32 B 镜像（`mov (global-int 0xB222) 0` + `call-script 0x51F1`）**逐字节**落进槽；
//      `paramValue` 写进 `paramOffset`（**裸 u32**，⛔ 不 ENC）；宿主自动追加的尾条 =
//      `8C / 0 / 入口原 raw`（镜像本体**不含**尾条 —— resume_raw 只有运行期才知道）；
//   ② 入口 `[PC+8]` = `(slot−body)>>2`；下一拍派发按 CAS 恢复原 raw；
//   ③ 镜像内部派发对外不可见（active 栈进入 / 退出）—— 与 `scriptlet(ops)` 是**同一套**；
//   ④ `bad_bytes`（长度非 4 倍数 / 超过 0x1F4）/ `bad_param`（越界 / 未对齐 / 只有 paramValue）/
//      `bad_entry`（入口不是 jmp）/ `once_tick` / `not_hit`（窗口外）都不写一个字节、不占槽；
//   ⑤ 边界：500 B（0x1F4）恰好装满一个槽；0 B = 只有尾条（与 `scriptlet(ops=[])` 同形）。
//   红了 = 构建期镜像被当作运行期 ops 重编 / param 过了 ENC / 入口·恢复·隔离与 ops 入口不是同一套。
// =====================================================================================
struct ScriptletImageCall {
    const std::uint8_t* bytes = nullptr;
    std::size_t len = 0;
    L::ScriptletImageParam param;
    bool called = false;
    bool ok = false;
    const char* err = nullptr;
};

void scriptletImageSinkOnHits(void* user, const L::InstrHit* hits, std::size_t count) {
    auto* call = static_cast<ScriptletImageCall*>(user);
    if (call == nullptr || count == 0) return;
    call->called = true;
    call->ok = L::instrHookScriptletImage(hits[0].handle, call->bytes, call->len, call->param,
                                          &call->err);
}

// u32 → 小端字节（测试**自己摆字节**；⛔ 不从被测实现取，否则"逐字节"判据会自我循环）。
void putLeBytes(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>(value & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void caseScriptletImage() {
    lift_test::g_current_case = "instr-hook/scriptlet-image";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    LIFT_CHECK(putJmp(mem, kJmpPc, kResumeRaw));
    L::X86 cpu;
    cpu.mem = &mem;

    bool added = false;
    const std::uint32_t h = addHook(0x97u, kPosJmp, &added);
    LIFT_CHECK(added);
    LIFT_CHECK(h != 0);

    // 32 B 镜像 = `mov (global-int 0xB222) 0`（20 B）+ `call-script 0x51F1`（12 B）。
    //   dword: 55 / 3 / B222 / 0 / 0 ‖ 3 / 0 / 51F1 —— value 那个 dword（下标 4 = 偏移 16）留给 param。
    const std::uint32_t kImage[8] = {0x55u, 3u, 0xB222u, 0u, 0u, 0x03u, 0u, 0x51F1u};
    std::uint8_t bytes[32];
    for (int i = 0; i < 8; ++i) putLeBytes(bytes + 4 * i, kImage[i]);
    ScriptletImageCall call;
    call.bytes = bytes;
    call.len = sizeof bytes;
    call.param.present = true;
    call.param.offset = 16u;       // `mov` 的 value dword
    call.param.value = 0x708001u;  // mapId（**裸 u32**；⛔ 不 encode）
    L::InstrHookSink sink;
    sink.user = &call;
    sink.on_hits = &scriptletImageSinkOnHits;
    L::instrHookAddSink(sink);

    // 窗口外（没有 probe 现场）⇒ `not_hit`，一个字节都不写。
    {
        const char* outside = nullptr;
        LIFT_CHECK(!L::instrHookScriptletImage(h, bytes, sizeof bytes, call.param, &outside));
        LIFT_CHECK(outside != nullptr && std::strcmp(outside, "not_hit") == 0);
        LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);
    }

    // ① 入口那一拍：payload 逐字节（偏移 16 已被 param 覆盖）+ 尾条。
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK(call.err == nullptr);
    for (int i = 0; i < 8; ++i) {
        const std::uint32_t want = i == 4 ? 0x708001u : kImage[i];
        LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 4u * static_cast<std::uint32_t>(i)), want);
    }
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 32u), 0x8Cu);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 36u), 0u);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 40u), kResumeRaw);  // 尾条 = 入口原 raw
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), (L::kScriptletArenaEa - kBody) >> 2);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 1);

    // ② 进入 scratch：不派发任何 handler；入口 raw 在派发前按 CAS 恢复。
    call.called = false;
    dispatchAt(mem, cpu, L::kScriptHeaderLen + (L::kScriptletArenaEa - kBody));
    LIFT_CHECK(!call.called);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 1);

    // ③ 离开 scratch（同一帧回到 body）⇒ active 弹出。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK(!call.called);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    // 失败回执：不写 payload、不改入口、不占槽、不压 active。
    const auto expect_fail = [&](const char* want_code, std::size_t len,
                                 const L::ScriptletImageParam& param) {
        call.called = false;
        call.ok = false;
        call.err = nullptr;
        call.len = len;
        call.param = param;
        dispatchAt(mem, cpu, kPosJmp);
        LIFT_CHECK(call.called);
        LIFT_CHECK(!call.ok);
        LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, want_code) == 0);
        LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);
    };

    // ④ `bad_bytes`：长度非 4 的倍数 / 超过"槽 − 尾条"（0x1F4 = 500）。
    expect_fail("bad_bytes", 33u, L::ScriptletImageParam{});
    expect_fail("bad_bytes", static_cast<std::size_t>(L::kScriptletImageMaxBytes) + 4u,
                L::ScriptletImageParam{});

    // ⑤ `bad_param`：越界（offset == len）/ 未对齐 / 只有 `paramValue`。
    L::ScriptletImageParam bad = L::ScriptletImageParam{};
    bad.present = true;
    bad.offset = 32u;
    bad.value = 1u;
    expect_fail("bad_param", 32u, bad);
    bad.offset = 17u;
    expect_fail("bad_param", 32u, bad);
    L::ScriptletImageParam only_value = L::ScriptletImageParam{};
    only_value.malformed = true;
    only_value.value = 1u;
    expect_fail("bad_param", 32u, only_value);

    // ⑥ 入口不是 `0x8C jmp` ⇒ `bad_entry`（镜像本身合法也没用）。
    LIFT_CHECK(put32(mem, kJmpPc, 0x55u));
    expect_fail("bad_entry", 32u, L::ScriptletImageParam{});
    LIFT_CHECK(put32(mem, kJmpPc, 0x8Cu));

    // ⑦ 边界：500 B（0x1F4）恰好装满一个槽（+ 12 B 尾条 = 0x200）。
    std::vector<std::uint8_t> max_image(L::kScriptletImageMaxBytes, 0u);
    call.called = false;
    call.ok = false;
    call.err = nullptr;
    call.bytes = max_image.data();
    call.len = max_image.size();
    call.param = L::ScriptletImageParam{};
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK(call.err == nullptr);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), (L::kScriptletArenaEa - kBody) >> 2);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + L::kScriptletImageMaxBytes), 0x8Cu);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + L::kScriptletImageMaxBytes + 8u), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 1);
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    // ⑧ 0 B 镜像 = 只有尾条（与 `scriptlet(ops = [])` 同形；由上一段已覆盖"槽被复用"）。
    call.called = false;
    call.ok = false;
    call.err = nullptr;
    call.bytes = nullptr;
    call.len = 0;
    call.param = L::ScriptletImageParam{};
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa), 0x8Cu);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 4u), 0u);
    LIFT_CHECK_EQ_U32(mem.rd32(L::kScriptletArenaEa + 8u), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 1);
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    // ⑨ `ctx.once` 的 Tick ⇒ `once_tick`（临时条目 resolve 后立刻撤 ⇒ 没有落地的地方）。
    L::instrHookRemoveSink(&call);
    L::instrHookReleaseOwner(0x97u);
    LIFT_CHECK(L::instrHookList().empty());
    bool once_added = false;
    const std::uint32_t once_h = addExHook(0x98u, L::InstrHookForm::Pos, kScript, kPosJmp, 0,
                                           L::InstrHookKind::Once, &once_added);
    LIFT_CHECK(once_added);
    LIFT_CHECK(once_h != 0);
    L::instrHookAddSink(sink);
    call.called = false;
    call.ok = false;
    call.err = nullptr;
    call.bytes = bytes;
    call.len = sizeof bytes;
    call.param = L::ScriptletImageParam{};
    dispatchAt(mem, cpu, kPosJmp);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "once_tick") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(kJmpPc + 8), kResumeRaw);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(L::instrHookScriptletActiveDepth()), 0);

    L::instrHookRemoveSink(&call);
    L::instrHookReleaseOwner(0x98u);
    LIFT_CHECK(L::instrHookList().empty());
}

// =====================================================================================
// ㉒ `tick.edit.local.set`（**持久写**：只当前帧、立即生效、⛔ 不登记恢复）
//
//   判据：
//   ① 本拍写入 ⇒ 读回新值（`decodeInt(raw,key) == value`），且不进 pending；
//   ② **下一次派发**（另一条指令）⇒ 值仍是新值（与同址 `tick.patch` 对照：那条下一拍按 CAS
//      恢复成写入前的 raw —— 本用例把两者摆在同一个槽上，先持久写、再 one-shot 覆盖）；
//   ③ 越界下标（== 帧 int_count，判据是 `<`）/ 地址不可写 / 帧没有 key ⇒ 回执
//      `bad_target` / `bad_target` / `no_key`，guest 一个字节都不变。
//   红了 = local 的"持久写"退化成 one-shot（下一拍被恢复），或越界 / 无 key 静默写坏相邻槽。
// =====================================================================================
struct TickWriteCall {
    std::uint32_t handle = 0;
    std::uint32_t index = 0;
    std::uint32_t value = 0;
    bool use_patch = false;  // false = `tick.edit.local.set`；true = `tick.patch`（对照）
    bool called = false;
    bool ok = false;
    const char* err = nullptr;
};

// 在 `on_hits` 窗口里调（`instrHookEditLocal` 只在那一拍有效）。
void tickWriteSinkOnHits(void* user, const L::InstrHit*, std::size_t) {
    TickWriteCall& c = *static_cast<TickWriteCall*>(user);
    c.called = true;
    c.err = nullptr;
    if (c.use_patch) {
        c.ok = L::instrHookSetTickPatch(c.handle, L::InstrPatchKind::LocalInt, c.index, c.value, &c.err);
    } else {
        c.ok = L::instrHookEditLocal(c.index, c.value, &c.err);
    }
}

void caseEditLocalSet() {
    lift_test::g_current_case = "instr-hook/edit-local-persistent";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    const std::uint32_t local1 = localIntAddr(1u);
    LIFT_CHECK(put32(mem, local1, enc(5u)));  // 初值：int local 1 = 语义 5

    bool added = false;
    const std::uint32_t h = addHook(0x95u, kPosA, &added);
    LIFT_CHECK(added);

    // 窗口外（没有 probe 现场）⇒ `not_hit`，一个字节都不写。
    const char* out_of_window = nullptr;
    LIFT_CHECK(!L::instrHookEditLocal(1u, 9u, &out_of_window));
    LIFT_CHECK(out_of_window != nullptr && std::strcmp(out_of_window, "not_hit") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(5u));

    TickWriteCall call;
    call.handle = h;
    L::InstrHookSink sink;
    sink.user = &call;
    sink.on_hits = &tickWriteSinkOnHits;
    L::instrHookAddSink(sink);

    // ① 本拍写 → 立即生效（ENC 编码后的位模式，不是裸值）。
    call.index = 1u;
    call.value = 9u;
    call.use_patch = false;
    call.called = false;
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK(call.err == nullptr);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(9u));
    LIFT_CHECK_EQ_U32(L::decodeInt(mem.rd32(local1), kKey), 9u);
    L::InstrHookStatus st;
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.restores), 0);  // ⛔ 没登记 pending

    // ② 下一次派发（另一条指令）⇒ **不恢复**（仍是 9）。
    call.called = false;
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(9u));

    // ★ 对照：同一个槽上的 `tick.patch`（one-shot）下一拍按 CAS 恢复成写入前的 raw（= enc(9)）。
    call.use_patch = true;
    call.value = 7u;
    call.called = false;
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(call.called);
    LIFT_CHECK(call.ok);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(7u));  // 本拍覆盖生效
    call.called = false;
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(9u));  // 下一拍恢复（回到持久写的值）

    // ③ 越界下标（== int_count）⇒ `bad_target`，guest 不变。
    call.use_patch = false;
    call.index = 8u;
    call.value = 0x33u;
    call.called = false;
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "bad_target") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(9u));

    // ④ 地址不可写（把本帧 int 池指到未提交的地址）⇒ `bad_target`，guest 不变。
    LIFT_CHECK(put32(mem, kFrameEa + kFrameIntBaseOff, 0x30000000u));
    call.index = 1u;
    call.called = false;
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "bad_target") == 0);
    LIFT_CHECK(put32(mem, kFrameEa + kFrameIntBaseOff, kIntPool));

    // ⑤ 帧没有 key（key 那一页退提交）⇒ `no_key`，guest 不变。
    mem.decommit(kEngine + L::kScriptGlobalIntKeyOffset, 4u);
    LIFT_CHECK(!mem.committed(kEngine + L::kScriptGlobalIntKeyOffset, 4u));
    call.index = 1u;
    call.called = false;
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(call.called);
    LIFT_CHECK(!call.ok);
    LIFT_CHECK(call.err != nullptr && std::strcmp(call.err, "no_key") == 0);
    LIFT_CHECK_EQ_U32(mem.rd32(local1), enc(9u));

    L::instrHookRemoveSink(&call);
    L::instrHookReleaseOwner(0x95u);
    LIFT_CHECK(L::instrHookList().empty());
}

}  // namespace

// =====================================================================================
// ㉕ Phase 1 · 通用**操作数求值**（`instr-hook/operand-capture`）
//
//   红 = 影子表读错 key / 纹理槽 / src（`draw-texture` 的 8 个操作数可以是立即数 / local-int /
//   local-ptr / global-int）。判据 = `sub_41BF50` 的 case 集：0/1/3/4/9/0xA/0xC/0xD；
//   DEC（int 语义）与 local-ptr 的**解引用**各一条；解析失败 ⇒ `last_ops_ok` 清位（⛔ 不编 0）。
// =====================================================================================
struct DispatchSink {
    int dispatch = 0;
    int hits = 0;
    bool dispatch_before_hits = true;
};

void dispatchOnly(void* user) {
    auto* sink = static_cast<DispatchSink*>(user);
    sink->dispatch += 1;
    if (sink->hits > 0) sink->dispatch_before_hits = false;
}

void dispatchHit(void* user, const L::InstrHit* /*hits*/, std::size_t count) {
    auto* sink = static_cast<DispatchSink*>(user);
    if (count > 0) sink->hits += 1;
}

void putOperand(L::GuestMemory& mem, std::uint32_t pc, std::uint32_t index, std::uint32_t type,
                std::uint32_t raw) {
    LIFT_CHECK(put32(mem, pc + 4u + 8u * index, type));
    LIFT_CHECK(put32(mem, pc + 8u + 8u * index, raw));
}

void caseOperandCapture() {
    lift_test::g_current_case = "instr-hook/operand-capture";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;

    // 指令 = 0x1FB + 8 个操作数。
    LIFT_CHECK(put32(mem, kPcA, 0x1FBu));
    // local-int 1 = 105（ENC）；local-int 2 = float 位型 1.0。
    LIFT_CHECK(put32(mem, kIntPool + 4u, enc(105u)));
    LIFT_CHECK(put32(mem, kIntPool + 8u, 0x3F800000u));
    // global-int kGlobalIndex = 7（ENC）。
    LIFT_CHECK(put32(mem, kIntPool + 4u * kGlobalIndex, enc(7u)));
    // global-float 池：base 指 kIntPool + 0x800，count = 4，槽 0 = 2.0f 的位型。
    constexpr std::uint32_t kFloatBase = kIntPool + 0x800u;
    LIFT_CHECK(put32(mem, kEngine + 0x0005D808u, kFloatBase));
    LIFT_CHECK(put32(mem, kEngine + 0x0005D7ECu, 4u));
    LIFT_CHECK(put32(mem, kFloatBase, 0x40000000u));
    // local-ptr 1 → kTarget2，指向的 dword = 语义 9（ENC）。
    constexpr std::uint32_t kTarget2 = kIntPool + 0x40u;
    LIFT_CHECK(put32(mem, kPtrSlot + 4u, kTarget2));
    LIFT_CHECK(put32(mem, kTarget2, enc(9u)));

    putOperand(mem, kPcA, 0u, 0u, 0x3A9Cu);      // 立即数
    putOperand(mem, kPcA, 1u, 9u, 1u);           // local-int 1
    putOperand(mem, kPcA, 2u, 3u, kGlobalIndex); // global-int
    putOperand(mem, kPcA, 3u, 0xCu, 1u);         // local-ptr 1（解引用 + DEC）
    putOperand(mem, kPcA, 4u, 0xDu, 1u);         // local-float-ptr
    putOperand(mem, kPcA, 5u, 0xAu, 2u);         // local-float
    putOperand(mem, kPcA, 6u, 4u, 0u);           // global-float
    putOperand(mem, kPcA, 7u, 1u, 0x3F800000u);  // float 立即数

    bool added = false;
    const std::uint32_t h =
        addExHook(0x71u, L::InstrHookForm::Opcode, std::string(), 0x1FBu, 0, L::InstrHookKind::Sub,
                  &added);
    LIFT_CHECK(added);
    LIFT_CHECK(L::instrHookSetOperandCapture(h, 8u));
    L::InstrHookStatus st;
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(st.last_ops.size()), 8);
    LIFT_CHECK_EQ_U32(st.last_ops_ok, 0xFFu);
    if (st.last_ops.size() == 8) {
        LIFT_CHECK_EQ_U32(st.last_ops[0], 0x3A9Cu);
        LIFT_CHECK_EQ_U32(st.last_ops[1], 105u);
        LIFT_CHECK_EQ_U32(st.last_ops[2], 7u);
        LIFT_CHECK_EQ_U32(st.last_ops[3], 9u);
        // local-float-ptr 1 指向的 dword 就是上面为 local-ptr 写的 enc(9)（裸位型，不 DEC）。
        LIFT_CHECK_EQ_U32(st.last_ops[4], enc(9u));
        LIFT_CHECK_EQ_U32(st.last_ops[5], 0x3F800000u);
        LIFT_CHECK_EQ_U32(st.last_ops[6], 0x40000000u);
        LIFT_CHECK_EQ_U32(st.last_ops[7], 0x3F800000u);
    }

    // 负控制：local-ptr 下标越界（ptr_count = 2）⇒ 只清那一位，其余仍解析成功。
    putOperand(mem, kPcA, 4u, 0xCu, 5u);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_U32(st.last_ops_ok, 0xEFu);  // bit4 清 0

    // 负控制：字符串 / 未覆盖 type ⇒ 清位（⛔ 不猜 0）。
    putOperand(mem, kPcA, 4u, 2u, 0u);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK(L::instrHookStats(h, &st));
    LIFT_CHECK_EQ_U32(st.last_ops_ok, 0xEFu);

    L::instrHookReleaseOwner(0x71u);
}

// =====================================================================================
// ㉖ Phase 1 · `on_dispatch`（`instr-hook/on-dispatch`）
//
//   红 = 纹理创建窗口永不关闭（下一条指令建的纹理被错归到上一条绑定）或每条指令白付回调。
//   判据：`wants_dispatch=true` 的 sink 在**每条**脚本指令派发前各调一次（没有命中也会调），
//   且**先于** `on_hits`；`wants_dispatch=false` ⇒ 一次都不调。
// =====================================================================================
void caseOnDispatch() {
    lift_test::g_current_case = "instr-hook/on-dispatch";
    L::instrHookClear();
    L::instrHookSetInjectionSites(1u);
    L::GuestMemory mem;
    LIFT_CHECK(makeFakeEngine(mem));
    L::X86 cpu;
    cpu.mem = &mem;
    LIFT_CHECK(put32(mem, kPcA, kOpcode));

    DispatchSink sink;
    L::InstrHookSink hooks;
    hooks.user = &sink;
    hooks.on_hits = &dispatchHit;
    hooks.on_dispatch = &dispatchOnly;
    hooks.wants_dispatch = true;
    L::instrHookAddSink(hooks);

    bool added = false;
    const std::uint32_t h = addHook(0x72u, kPosA, &added);
    LIFT_CHECK(added);
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_I64(sink.dispatch, 1);
    LIFT_CHECK_EQ_I64(sink.hits, 1);
    LIFT_CHECK(sink.dispatch_before_hits);
    // 没有命中的指令也调（窗口必须关）。
    dispatchAt(mem, cpu, kPosB);
    LIFT_CHECK_EQ_I64(sink.dispatch, 2);
    LIFT_CHECK_EQ_I64(sink.hits, 1);

    // wants_dispatch=false ⇒ 不付费。
    L::InstrHookSink lazy;
    lazy.user = &sink;
    lazy.on_dispatch = &dispatchOnly;
    lazy.wants_dispatch = false;
    L::instrHookAddSink(lazy);  // 同一 user ⇒ 替换成 lazy
    dispatchAt(mem, cpu, kPosA);
    LIFT_CHECK_EQ_I64(sink.dispatch, 2);  // 没涨
    L::instrHookReleaseOwner(0x72u);
    L::instrHookRemoveSink(&sink);
}

int main() {
    // 缺省 = 视作可用（纯 runtime 场景）；① 之后把它摆回原状，避免用例间串味。
    lift::instrHookSetInjectionSites(1u);
    casePatchRestoreCas();
    casePatchRestoreClean();
    caseNoInjection();
    caseOwnerRelease();
    caseEditCancelsPending();
    // ---- S2a（反向 sink：指令点命中 → ui 层；摘条目 → on_released）----
    caseSinkHitFields();
    caseSinkReleaseEvents();
    // ---- S2c（批量 sink；addEx 的 kind / form 准入）----
    caseSinkHitBatch();
    caseAddExShared();
    // ---- S2c-1 复审收口（F6 的 opcode 路径）----
    caseAddExOpcode();
    // ---- S2c-2（where 过滤的 C++ 面：Range / Script / opcode 闸门）----
    caseAddExRange();
    caseAddExScript();
    caseAddExOpcodeGate();
    // ---- S2c-2b（多槽 pending：CAS 多槽 / 同址合并 / 摘条目隔离 / 槽上限）----
    casePendingMultiSlot();
    casePendingSameAddr();
    casePendingRemoveIsolation();
    casePendingSlotLimit();
    // ---- S2c-2 复审收口（GlobalInt 下标边界 / opcode 0 的"编 0"判据见 add-ex-opcode-gate ⑤）----
    caseGlobalIntLastId();
    // ---- scriptlet（jmp 版 POC：编码 / 入口覆盖 / active 栈 / ScriptArg 裸 raw）----
    caseScriptletBuild();
    caseScriptletCallGuest();
    caseScriptletCallGuestTarget();
    caseScriptletEntry();
    caseScriptArgPatch();
    caseLocalPtrIntTargets();
    caseScriptletMovLocal();
    caseScriptletImage();
    // ---- `tick.edit.local.set`（持久写：只当前帧、不还原；与 tick.patch 对照）----
    caseEditLocalSet();
    // ---- Phase 1（渲染元素）：通用操作数求值 + on_dispatch ----
    caseOperandCapture();
    caseOnDispatch();
    return lift_test::finish("instr-hook");
}
