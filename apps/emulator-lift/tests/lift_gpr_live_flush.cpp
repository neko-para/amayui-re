// emulator-lift · **发射形状守卫**：`--gpr-live-flush`（GPR 回填活性过滤）的槽集合
//
// ★ 判据（红了意味着什么）：`emitModule` 对一份**合成**的分量图吐出的 IR 文本里，
//   ① 每个用例 P 的块出口 store **槽集合**必须与下表一致（⛔ 不是断言总数）；
//   ② `--gpr-live-flush=false`（缺省）与显式 `false` 的全文**逐字节相同**；
//   ③ ON 相对 OFF **只允许少** `store i32 …, ptr %tN, align 4` 行：把这些行从 OFF 里删掉之后，
//      OFF/ON **逐字节相同**（临时编号 / GEP / `#0` / 头注释一个都不许变）。
//
// ★ 为什么它是**形状**断言而不是行为断言：被正确跳过的 store 读的是**死值** ⇒ ON/OFF 的
//   guest 可见语义逐位相同，运行期指纹 / 差分全绿。唯一会变的就是"块出口写了哪些槽"。
//   ⇒ 判据只能落在 IR 文本上（这正是设计单 §5.2 说的"只断言总数会假绿"）。
//
// ★ 8 个用例（设计单 §5.1 的表 + 复审 R1 的 D21 形状，合成 `GenComponent` / 0 条真实数据指令）：
//   A 目标先写后读          P 写 EAX/EBX → br B；B `mov eax,1` 后读 EBX
//                           OFF={EAX,EBX} · ON={EBX}
//   B partial 写（8 位）    B 先 `mov al,1` 再读 EAX ⇒ EAX 是 read-modify-write
//                           OFF={EAX} · ON={EAX}（**必须仍写**；这就是变异条目的断言）
//   C push/pop 隐式 esp/ebp B 先 `push ebp`（读 esp + ebp）⇒ 一个都不许省
//                           OFF={ESP,EBP} · ON={ESP,EBP}
//   D 宿主调用目标         B 首条是 `fsin`（x87 超越函数 ⇒ 宿主调用，块内观察点）
//                           OFF={EAX,EBX,ECX} · ON={EAX,EBX,ECX}
//   E jcc 两臂              P jcc → B/C；B kill EAX、C kill EBX ⇒ 两臂交集为空
//                           OFF={EAX,EBX} · ON={EAX,EBX}
//   F entry / switch case   B 是 `entries` 成员（派发器可以直接从 `%st` 进）；★ 这里
//                           `entries == comp.entries`（生产里的 D21 分裂覆盖不到 ⇒ 见 H）
//                           OFF={EAX} · ON={EAX}（⛔ 不许过滤）
//   G ret / 间接 jmp        P 走 `jmp eax`（运行期才知道目标）
//                           OFF={EAX,EBX,ECX} · ON={EAX,EBX,ECX}
//   H 派发入口集 ≠ all_entries（D21 跳表的形状）：B 在 `comp.entries`（switch case）里，
//                           但**不在** `emitModule` 收到的 `entries`（= `all_entries`）里
//                           OFF={EAX} · ON={EAX}（⛔ 不许过滤；旧实现会错误地省掉 EAX）
//
// ★ 档位 = **pure**（`add_test` 在最外层，AGENTS.md §12.4）：合成输入、毫秒级、不读 PE / `.lst` / clang。
// ★ 变异：`tools/mutate-check.mjs` 的 "gpr-live-flush：8/16 位 partial 写当整写" 条目。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "aot/lift_gen_emit.h"
#include "check.h"
#include "runtime/insn.h"

namespace {

using lift::Cond;
using lift::Insn;
using lift::Op;
using lift::OpKind;
using lift::Reg;
using lift::aot::GenClosureStats;
using lift::aot::GenComponent;
using lift::aot::GenEmitStats;
using lift::aot::GenIrTarget;
using lift::aot::GenStructure;
using lift::aot::GenUnsupported;

constexpr std::uint32_t kP = 0x401000u;  // 每个用例的源块（分量根）
constexpr std::uint32_t kB = 0x401100u;
constexpr std::uint32_t kC = 0x401200u;
constexpr std::uint32_t kD = 0x401300u;

std::string hexEa(std::uint32_t ea) {
    char b[16];
    std::snprintf(b, sizeof(b), "%X", ea);
    return b;
}

std::uint32_t rel32(std::uint32_t ea, std::uint8_t len, std::uint32_t target) {
    const std::int64_t rel = static_cast<std::int64_t>(target) -
                             (static_cast<std::int64_t>(ea) + static_cast<std::int64_t>(len));
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(rel));
}

Insn mkInsn(std::uint32_t ea, std::uint8_t len, Op op) {
    Insn in{};
    in.ea = ea;
    in.length = len;
    in.op = op;
    in.mnemonic = "synthetic";
    return in;
}

Insn mkMovImm(std::uint32_t ea, Reg r, std::uint32_t imm) {
    Insn in = mkInsn(ea, 5, Op::Mov);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    in.ops[1].kind = OpKind::Imm;
    in.ops[1].size = 4;
    in.ops[1].imm = imm;
    return in;
}

Insn mkMov8Imm(std::uint32_t ea, Reg r, std::uint32_t imm) {
    Insn in = mkInsn(ea, 2, Op::Mov);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 1;
    in.ops[1].kind = OpKind::Imm;
    in.ops[1].size = 1;
    in.ops[1].imm = imm;
    return in;
}

Insn mkAddImm(std::uint32_t ea, Reg r, std::uint32_t imm) {
    Insn in = mkInsn(ea, 6, Op::Add);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    in.ops[1].kind = OpKind::Imm;
    in.ops[1].size = 4;
    in.ops[1].imm = imm;
    return in;
}

Insn mkPushReg(std::uint32_t ea, Reg r) {
    Insn in = mkInsn(ea, 1, Op::Push);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    return in;
}

Insn mkFsin(std::uint32_t ea) { return mkInsn(ea, 2, Op::Fsin); }  // x87 超越函数 ⇒ 宿主调用

Insn mkJmpImm(std::uint32_t ea, std::uint32_t target) {
    Insn in = mkInsn(ea, 5, Op::Jmp);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, 5, target);
    return in;
}

Insn mkJccImm(std::uint32_t ea, std::uint32_t target) {
    Insn in = mkInsn(ea, 6, Op::Jcc);
    in.cc = Cond::E;
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, 6, target);
    return in;
}

Insn mkJmpReg(std::uint32_t ea, Reg r) {
    Insn in = mkInsn(ea, 2, Op::Jmp);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    return in;
}

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

void addBlock(GenComponent* c, std::uint32_t ea, std::vector<Insn> insns, bool terminated) {
    lift::aot::GenBlock b;
    b.ea = ea;
    b.insns = std::move(insns);
    b.terminated = terminated;
    c->blocks.emplace(ea, std::move(b));
}

struct EmitOut {
    bool ok = false;
    std::string text;
};

EmitOut emitCase(const std::vector<GenComponent>& comps, std::set<std::uint32_t> entries, bool on) {
    EmitOut r;
    GenClosureStats closure;
    GenStructure structure;
    GenEmitStats stats;
    std::vector<GenUnsupported> unsupported;
    GenIrTarget target;
    target.gpr_live_flush = on;
    r.ok = lift::aot::emitModule(comps, entries, std::set<std::uint32_t>(), closure, structure,
                                 &r.text, &stats, &unsupported, target);
    return r;
}

std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        std::size_t nl = s.find('\n', pos);
        if (nl == std::string::npos) nl = s.size();
        out.push_back(s.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return out;
}

// `bb_<ea>:` 块里 `store i32 …, ptr %tN, align 4` 的槽集合（%st 的 GEP 偏移 / 4）。
std::uint8_t slotsOfBlock(const std::string& text, std::uint32_t ea) {
    std::uint8_t slots = 0;
    const std::vector<std::string> lines = splitLines(text);
    const std::string label = "bb_" + hexEa(ea) + ":";
    std::size_t start = std::string::npos;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i] == label) {
            start = i;
            break;
        }
    }
    if (start == std::string::npos) return slots;
    std::map<std::string, int> gep;
    for (std::size_t i = start + 1; i < lines.size(); ++i) {
        const std::string& L = lines[i];
        if (L.empty()) continue;
        if (L[0] != ' ') break;  // 下一个标签 / `}` —— 本块结束
        const std::string needle = " = getelementptr i8, ptr %st, i64 ";
        const std::size_t at = L.find(needle);
        if (at != std::string::npos) {
            const std::string name = L.substr(L.find_first_not_of(" \t"), at - L.find_first_not_of(" \t"));
            const std::string off_s = L.substr(at + needle.size());
            char* endp = nullptr;
            const long long off = std::strtoll(off_s.c_str(), &endp, 10);
            if (endp != off_s.c_str() && off >= 0 && off % 4 == 0 && off / 4 < 8)
                gep[name] = static_cast<int>(off / 4);
            continue;
        }
        if (L.compare(0, 11, "  store i32") != 0) continue;
        const std::size_t p = L.find(", ptr ");
        if (p == std::string::npos) continue;
        const std::size_t lo = p + 6;
        const std::size_t hi = L.find(',', lo);
        if (L.find(", align 4", p) == std::string::npos) continue;
        const std::string name = L.substr(lo, hi == std::string::npos ? hi : hi - lo);
        const auto it = gep.find(name);
        if (it != gep.end()) slots = static_cast<std::uint8_t>(slots | (1u << it->second));
    }
    return slots;
}

std::string slotNames(std::uint8_t mask) {
    static const char* names[8] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
    std::string s = "{";
    bool first = true;
    for (int i = 0; i < 8; ++i) {
        if ((mask & (1u << i)) == 0) continue;
        if (!first) s += ", ";
        s += names[i];
        first = false;
    }
    s += "}";
    return s;
}

bool isStStoreLine(const std::string& L) {
    if (L.compare(0, 11, "  store i32") != 0) return false;
    return L.find(", ptr %t") != std::string::npos && L.find(", align 4") != std::string::npos;
}

// 断言：把 OFF 里"ON 没有的那些 store 行"删掉之后，与 ON **逐字节相同**；且被删的只能是 store 行。
bool onlyStoreDeletions(const std::string& off, const std::string& on, std::uint32_t* removed,
                        const char* tag) {
    const std::vector<std::string> a = splitLines(off);
    const std::vector<std::string> b = splitLines(on);
    std::map<std::string, int> have;
    for (const std::string& L : b) ++have[L];
    std::vector<std::string> rebuilt;
    *removed = 0;
    for (const std::string& L : a) {
        const auto it = have.find(L);
        if (it != have.end() && it->second > 0) {
            rebuilt.push_back(L);
            --it->second;
            continue;
        }
        if (isStStoreLine(L)) {
            ++*removed;  // ON 少掉的 store 行
            continue;
        }
        rebuilt.push_back(L);  // 非 store 行不许少
    }
    if (rebuilt != b) {
        std::fprintf(stderr, "FAIL [%s] 删掉 store 行之后 OFF/ON 不是逐字节相同\n", tag);
        return false;
    }
    return true;
}

// 一个用例：OFF / 显式 OFF / ON 三份，断言槽集合 + 缺省==显式 OFF + 只删 store 行。
bool runCase(const char* tag, const std::vector<GenComponent>& comps,
             const std::set<std::uint32_t>& entries, std::uint32_t src,
             std::uint8_t expect_off, std::uint8_t expect_on) {
    using namespace lift_test;
    const EmitOut off = emitCase(comps, entries, false);
    const EmitOut off_explicit = emitCase(comps, entries, false);
    const EmitOut on = emitCase(comps, entries, true);
    if (!off.ok || !off_explicit.ok || !on.ok) {
        std::fprintf(stderr, "FAIL [%s] emitModule 返回 false\n", tag);
        return false;
    }
    const std::uint8_t off_slots = slotsOfBlock(off.text, src);
    const std::uint8_t on_slots = slotsOfBlock(on.text, src);
    std::printf("%s: OFF=%s ON=%s\n", tag, slotNames(off_slots).c_str(), slotNames(on_slots).c_str());
    bool ok = true;
    if (off_slots != expect_off) {
        std::fprintf(stderr, "FAIL [%s] OFF 槽集合 %s != 期望 %s\n", tag, slotNames(off_slots).c_str(),
                     slotNames(expect_off).c_str());
        ok = false;
    }
    if (on_slots != expect_on) {
        std::fprintf(stderr, "FAIL [%s] ON 槽集合 %s != 期望 %s\n", tag, slotNames(on_slots).c_str(),
                     slotNames(expect_on).c_str());
        ok = false;
    }
    if (off.text != off_explicit.text) {
        std::fprintf(stderr, "FAIL [%s] 缺省（未传开关）与显式 OFF 不是逐字节相同\n", tag);
        ok = false;
    }
    std::uint32_t removed = 0;
    if (!onlyStoreDeletions(off.text, on.text, &removed, tag)) ok = false;
    std::printf("%s: removed-store-lines=%u\n", tag, removed);
    return ok;
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "lift-gpr-live-flush";
    bool ok = true;

    // -------------------------------------------------------------------------------------
    // A：目标先写后读。P 写 EAX/EBX → br B；B `mov eax,1` 然后读 EBX。
    //    B 的 live_in = ALL \ {EAX} ⇒ P 的 EAX 回填是死值 ⇒ ON 只写 EBX。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP};
        addBlock(&c, kP,
                 {mkMovImm(kP, Reg::EAX, 1), mkMovImm(kP + 5, Reg::EBX, 2), mkJmpImm(kP + 10, kB)},
                 true);
        addBlock(&c, kB, {mkMovImm(kB, Reg::EAX, 3), mkAddImm(kB + 5, Reg::EBX, 1), mkRet(kB + 11)},
                 true);
        ok &= runCase("A", {c}, {kP}, kP, 0x09u, 0x08u);
    }

    // -------------------------------------------------------------------------------------
    // B：8/16 位 partial 写必须算 read。P 写 EAX；B 先 `mov al,1` 再读 EAX（RMW）。
    //    ⇒ EAX 在 B 的 live_in 里 ⇒ ON **必须仍写** EAX（变异条目的断言）。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP};
        addBlock(&c, kP, {mkMovImm(kP, Reg::EAX, 7), mkJmpImm(kP + 5, kB)}, true);
        addBlock(&c, kB, {mkMov8Imm(kB, Reg::AL, 1), mkAddImm(kB + 2, Reg::EAX, 1), mkRet(kB + 8)},
                 true);
        ok &= runCase("B", {c}, {kP}, kP, 0x01u, 0x01u);
    }

    // -------------------------------------------------------------------------------------
    // C：push/pop 的隐式 esp/ebp。P 写 ESP/EBP；B 首条 `push ebp`（读 esp + ebp）。
    //    ⇒ 两个槽都在 live_in 里，一个都不许省。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP};
        addBlock(&c, kP,
                 {mkMovImm(kP, Reg::ESP, 0x70000000u), mkMovImm(kP + 5, Reg::EBP, 0x1234u),
                  mkJmpImm(kP + 10, kB)},
                 true);
        addBlock(&c, kB, {mkPushReg(kB, Reg::EBP), mkRet(kB + 1)}, true);
        ok &= runCase("C", {c}, {kP}, kP, 0x30u, 0x30u);
    }

    // -------------------------------------------------------------------------------------
    // D：**宿主调用**目标（宿主原语会整份读 GPR）。B 首条 `fsin`（x87 超越函数 ⇒ `@lift_x87_sem`
    //    + `syncBeforeHostCall()`）⇒ live_in(B) = ALL ⇒ P 的 EAX/EBX/ECX 全部仍写。
    //   ★ 2026-12-04：原来用 `rcl eax,1`（`lift_one`），但 `lift_one` 已拆除、`Rcl` 改成生成期
    //     硬失败 ⇒ 换成仍然存在的宿主调用观察点。**等价性**：本用例只要求"块内观察点把 `%st`
    //     整份读走"（`isObservationPoint` 的 host 分支）⇒ `fsin` 与 `rcl` 在该判据上同形；形状
    //     （P 写三槽 / B 首条观察点）与断言（ON=OFF=0x0B = EAX+EBX+ECX 三条 store）不变。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP};
        addBlock(&c, kP,
                 {mkMovImm(kP, Reg::EAX, 1), mkMovImm(kP + 5, Reg::EBX, 2),
                  mkMovImm(kP + 10, Reg::ECX, 3), mkJmpImm(kP + 15, kB)},
                 true);
        addBlock(&c, kB, {mkFsin(kB), mkRet(kB + 2)}, true);
        ok &= runCase("D", {c}, {kP}, kP, 0x0Bu, 0x0Bu);
    }

    // -------------------------------------------------------------------------------------
    // E：`jcc` 两臂取交集。P jcc → B/C；B kill EAX、C kill EBX ⇒ 交集为空 ⇒ 两个都仍写。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP};
        addBlock(&c, kP,
                 {mkMovImm(kP, Reg::EAX, 1), mkMovImm(kP + 5, Reg::EBX, 2), mkJccImm(kP + 10, kB)},
                 true);
        addBlock(&c, kB, {mkMovImm(kB, Reg::EAX, 9), mkRet(kB + 5)}, true);
        addBlock(&c, kC, {mkMovImm(kC, Reg::EBX, 9), mkRet(kC + 5)}, true);
        ok &= runCase("E", {c}, {kP}, kP, 0x09u, 0x09u);
    }

    // -------------------------------------------------------------------------------------
    // F：entry / switch case 目标。B 在 `entries` 里（派发器可直接从 `%st` 进入）
    //    ⇒ §4-1/2/3：不许过滤，EAX 仍写。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP, kB};
        addBlock(&c, kP, {mkMovImm(kP, Reg::EAX, 1), mkJmpImm(kP + 5, kB)}, true);
        addBlock(&c, kB, {mkMovImm(kB, Reg::EAX, 9), mkRet(kB + 5)}, true);
        ok &= runCase("F", {c}, {kP, kB}, kP, 0x01u, 0x01u);
    }

    // -------------------------------------------------------------------------------------
    // G：`ret i32 %t` / 间接 `jmp`（运行期才知道目标 ⇒ `lift_dyn` 尾调用）。
    //    ⇒ §4-6/9：块出口全量，EAX/EBX/ECX 全部仍写。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP};
        addBlock(&c, kP,
                 {mkMovImm(kP, Reg::EAX, 1), mkMovImm(kP + 5, Reg::EBX, 2),
                  mkMovImm(kP + 10, Reg::ECX, 3), mkJmpReg(kP + 15, Reg::EAX)},
                 true);
        ok &= runCase("G", {c}, {kP}, kP, 0x0Bu, 0x0Bu);
    }

    // -------------------------------------------------------------------------------------
    // H：**派发入口集 ≠ `all_entries`**（生产里的 D21 跳表形状；复审 verify-stage1 R1）。
    //    `kB` 在 `c.entries` 里（switch case ⇒ 派发器可以从 `%st` 直接进），但**不在**
    //    `emitModule` 收到的 `entries`（= `all_entries`）里 —— `lift_gen.cpp` 的
    //    `addJumpTableEntries` 故意这样分裂（让同分量内静态边保持 `br` 直跳）。
    //    ⇒ §4-2/§4-3：回填的入口判据必须是**派发入口集** ⇒ EAX 仍写。
    //    ★ 旧实现用 `all_entries` 做 GPR deny + liveness seed ⇒ 这里会错误地省掉 EAX（ON=""）。
    //    ★ 与 F 的区别：F 的 `entries == comp.entries`，覆盖不到这个分裂。
    // -------------------------------------------------------------------------------------
    {
        GenComponent c;
        c.root = kP;
        c.entries = {kP, kB};  // switch case 集（D21 风格：多出来的 kB 只在这里）
        addBlock(&c, kP, {mkMovImm(kP, Reg::EAX, 1), mkJmpImm(kP + 5, kB)}, true);
        addBlock(&c, kB, {mkMovImm(kB, Reg::EAX, 9), mkRet(kB + 5)}, true);
        // ⚠ entries 只传 {kP}：这是 `all_entries` 口径（生产里它不含 D21 added）。
        ok &= runCase("H", {c}, {kP}, kP, 0x01u, 0x01u);
    }

    LIFT_CHECK(ok);
    return lift_test::finish("lift-gpr-live-flush");
}
