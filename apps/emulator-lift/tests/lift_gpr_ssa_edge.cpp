// emulator-lift · **发射形状守卫**：region 内 SSA 第一级（`--gpr-ssa`）—— **只做 load 侧**的 seed
//
// ★ 判据（红了意味着什么）：`emitModule` 对一份**合成**的分量图吐出的 IR 文本里，
//   ① 每个用例的每个块 **三组量**必须与下表一致：`%st` **store 槽集合** / `%st` **load 槽集合** /
//      **slot-8 store 条数**（slot 8 = EFLAGS@+32，**不在** 0..7 的槽集合里，必须单独断言"没被跳过"）。
//      ⛔ 不断言总数（总数会让"跳错槽 / 把 store 搬到不该搬的块"假绿）。
//   ② 缺省（两个开关都不传）与显式 OFF **逐字节相同**。
//   ③ 2×2 矩阵（S0A0 / S1A0 / S0A1 / S1A1）判字节差：**先把 `%tN` 按定义出现顺序规范化**（A 删 load
//      会整体重编号临时名，⛔ 不能照抄阶段 1 的"删 store 行后逐字节相同"），然后
//        · 把 `store` 行两边都摘掉之后，ON 必须是 OFF 的**子序列**，且删掉的只能是
//          `%st` 的 load / 变死的 `%st` GEP；
//        · ON 的 store 行数不得多于 OFF（A 的 store 只允许**减少**；契约 §2.3 的"合并"会让个别块
//          多写一条、同时在链上少写更多条 —— 逐块的槽集合由 ① 钉住）。
//      ⇒ 任何**新增/改写**的非 store 行（含 load / br / call / ret / 标签序）当场红。
//   ④ 契约 §4.3 的结构性前提由 `lift_gen_emit.cpp` 的 `verifySsaPredsAgainstIr()` 兜底（A ON 时
//      从已发射文本独立数 `bb_<EA>` 的 distinct 前驱 label），不一致 ⇒ `emitModule` 返回 false。
//
// ★ A 级 = **纯 load 侧**（父级裁决 2026-12-01）：seed 只让目标块入口不读 `%st`，
//   **flush 照发** ⇒ `%st` store 一条都不许变（下面 `runCase` 有一条全局断言钉这件事）。
//   guest 可见语义逐位相同 ⇒ 运行期指纹全绿；唯一会变的就是"哪一块还从 `%st` 读"。
// ⇒ 判据只能落在 IR 文本上。
//
// ★ 9 个用例（契约 §4.1 的表；合成 `GenComponent` / 0 条真实数据指令）：
//   #1 3 块链 P→Q→R 全单前驱/单后继 + 入口 sink E
//      store **四个块全部与 OFF 相同**（P={EAX,EBX} Q={EAX} R={EBX} E={ESP}）· Q/R 的 entry load 归零
//   #2 多前驱 P1→Q、P2→Q ⇒ 一个字节都不变（Q 的 load 仍在）
//   #3 entry / D21（`c.entries` 含 Q 但 `emitModule` 的 entries 不含）⇒ 零变化
//   #4 菱形 P jcc Q/R、Q/R 各单前驱、汇到多前驱 S ⇒ store 全不变；Q/R 只省 load
//   #5 jcc 单臂（Q 单前驱、R 是 entry）⇒ 只有 Q 吃缓存；R 不变；store 全不变
//   #6 退化 jcc `jcc Q,Q` ⇒ Q 单前驱 ⇒ 仍只省 load（store 不变）
//   #7 发射序反例 Q.ea < P.ea ⇒ 零变化
//   #8 中途停机 P: mov eax,1; hlt; jmp Q ⇒ `stopped_mid(P)` ⇒ 零变化（Q 的 load 仍在）
//   #9 `--no-s7`（同 #1 的图，`structure.enabled=false`）⇒ A off
//   #11 内联子块归一化（R2）：P = mov eax,1; fld st(0); jcc Q,R ⇒ `x87Push` 把 jcc 发在
//       `x87p_cont_N` 里 ⇒ IR 里是 `x87p_cont_N: br i1 …, label %bb_Q`。Q/R 的 **guest 级**前驱
//       仍只有 P ⇒ 可 seed；验器必须把 `x87p_cont_N` 折回 P（否则生成期硬错）。
//   #10 call 终结（R1）：P 以**静态 call** 终结、Q 是 call 的 resume 且在 `comp.entries` 里
//       ⇒ `cacheFree(P→Q)` 必须 false（P 的快照是 pre-call 的 EAX/ESP：callee 可能已经改过）
//       ⇒ Q 一条 load 都不许省（这条钉的是 `gpr_entries_` 的 entry deny，别处没有夹具）
//
// ★ 档位 = **pure**（`add_test` 在最外层，AGENTS.md §12.4）：合成输入、毫秒级、不读 PE / `.lst` / clang。
// ★ 变异：`tools/mutate-check.mjs` 的「region-SSA：多前驱被当单前驱」与
//   「region-SSA：入口块也 seed（漏 D21/派发入口 deny）」。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <regex>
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

Insn mkCallImm(std::uint32_t ea, std::uint32_t target) {
    Insn in = mkInsn(ea, 5, Op::Call);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, 5, target);
    return in;
}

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

Insn mkAdcImm(std::uint32_t ea, Reg r, std::uint32_t imm) {
    Insn in = mkInsn(ea, 6, Op::Adc);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    in.ops[1].kind = OpKind::Imm;
    in.ops[1].size = 4;
    in.ops[1].imm = imm;
    return in;
}

Insn mkFldSt(std::uint32_t ea, Reg st) {
    Insn in = mkInsn(ea, 2, Op::Fld);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = st;
    in.ops[0].size = 10;
    return in;
}

Insn mkHlt(std::uint32_t ea) { return mkInsn(ea, 1, Op::Hlt); }

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

void addBlock(GenComponent* c, std::uint32_t ea, std::vector<Insn> insns, bool terminated) {
    lift::aot::GenBlock b;
    b.ea = ea;
    b.insns = std::move(insns);
    b.terminated = terminated;
    c->blocks.emplace(ea, std::move(b));
}

struct Switches {
    bool live_flush = false;
    bool ssa = false;
    bool explicit_off = false;  // 只用于"缺省 == 显式 OFF"
};

struct EmitOut {
    bool ok = false;
    std::string text;
};

EmitOut emitCase(const std::vector<GenComponent>& comps, std::set<std::uint32_t> entries,
                 const GenStructure& structure, const Switches& sw) {
    EmitOut r;
    GenClosureStats closure;
    GenEmitStats stats;
    std::vector<GenUnsupported> unsupported;
    GenIrTarget target;
    target.gpr_live_flush = sw.live_flush;
    target.gpr_ssa = sw.ssa;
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

// `bb_<ea>:` 块里 `%st` 的 GEP 别名（函数级唯一；本块内建立）。
struct BlockScan {
    std::map<std::string, int> gep;  // 本块内定义过的 / 引用的 GEP 名 → 槽
};

std::size_t blockStart(const std::vector<std::string>& lines, std::uint32_t ea) {
    const std::string label = "bb_" + hexEa(ea) + ":";
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i] == label) return i;
    return std::string::npos;
}

// 块内 `store i32 …, ptr %tN, align 4` 的槽集合（slot 0..7；slot 8 单独数）。
std::uint8_t storeSlotsOfLabel(const std::string& text, const std::string& label) {
    std::uint8_t slots = 0;
    const std::vector<std::string> lines = splitLines(text);
    std::size_t start = std::string::npos;
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i] == label) { start = i; break; }
    if (start == std::string::npos) return slots;
    std::map<std::string, int> gep;
    for (std::size_t i = start + 1; i < lines.size(); ++i) {
        const std::string& L = lines[i];
        if (L.empty()) continue;
        if (L[0] != ' ') break;  // 下一个标签 / `}` —— 本块结束
        const std::string needle = " = getelementptr i8, ptr %st, i64 ";
        const std::size_t at = L.find(needle);
        if (at != std::string::npos) {
            const std::size_t b = L.find_first_not_of(" \t");
            const std::string name = L.substr(b, at - b);
            const std::string off_s = L.substr(at + needle.size());
            char* endp = nullptr;
            const long long off = std::strtoll(off_s.c_str(), &endp, 10);
            if (endp != off_s.c_str() && off >= 0 && off % 4 == 0 && off / 4 < 9) gep[name] = static_cast<int>(off / 4);
            continue;
        }
        if (L.compare(0, 11, "  store i32") != 0) continue;
        if (L.find(", align 4") == std::string::npos) continue;
        const std::size_t p = L.find(", ptr ");
        if (p == std::string::npos) continue;
        const std::size_t lo = p + 6;
        const std::size_t hi = L.find(',', lo);
        const std::string name = L.substr(lo, hi == std::string::npos ? hi : hi - lo);
        const auto it = gep.find(name);
        if (it != gep.end() && it->second < 8) slots = static_cast<std::uint8_t>(slots | (1u << it->second));
    }
    return slots;
}

std::uint8_t storeSlotsOfBlock(const std::string& text, std::uint32_t ea) {
    return storeSlotsOfLabel(text, "bb_" + hexEa(ea) + ":");
}

// 块内 `%tN = load i32, ptr %tM, align 4` 的槽集合（slot 0..7）。
std::uint8_t loadSlotsOfBlock(const std::string& text, std::uint32_t ea) {
    std::uint8_t slots = 0;
    const std::vector<std::string> lines = splitLines(text);
    std::size_t start = blockStart(lines, ea);
    if (start == std::string::npos) return slots;
    std::map<std::string, int> gep;
    for (std::size_t i = start + 1; i < lines.size(); ++i) {
        const std::string& L = lines[i];
        if (L.empty()) continue;
        if (L[0] != ' ') break;
        const std::string needle = " = getelementptr i8, ptr %st, i64 ";
        const std::size_t at = L.find(needle);
        if (at != std::string::npos) {
            const std::size_t b = L.find_first_not_of(" \t");
            const std::string name = L.substr(b, at - b);
            const std::string off_s = L.substr(at + needle.size());
            char* endp = nullptr;
            const long long off = std::strtoll(off_s.c_str(), &endp, 10);
            if (endp != off_s.c_str() && off >= 0 && off % 4 == 0 && off / 4 < 9) gep[name] = static_cast<int>(off / 4);
            continue;
        }
        if (L.find(" = load i32, ptr ") == std::string::npos || L.find(", align 4") == std::string::npos)
            continue;
        const std::size_t p = L.find(", ptr ");
        if (p == std::string::npos) continue;
        const std::size_t lo = p + 6;
        const std::size_t hi = L.find(',', lo);
        const std::string name = L.substr(lo, hi == std::string::npos ? hi : hi - lo);
        const auto it = gep.find(name);
        if (it != gep.end() && it->second < 8) slots = static_cast<std::uint8_t>(slots | (1u << it->second));
    }
    return slots;
}

// 块内 slot-8（EFLAGS@+32）的 store 条数。★ 必须**单独**断言：slot 8 不在 0..7 的槽集合里，
//   A 跳整条 GPR 回填时它必须仍然写（契约 §1.2-4）。
int slot8StoresOfLabel(const std::string& text, const std::string& label) {
    int n = 0;
    const std::vector<std::string> lines = splitLines(text);
    std::size_t start = std::string::npos;
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i] == label) { start = i; break; }
    if (start == std::string::npos) return n;
    std::map<std::string, int> gep;
    for (std::size_t i = start + 1; i < lines.size(); ++i) {
        const std::string& L = lines[i];
        if (L.empty()) continue;
        if (L[0] != ' ') break;
        const std::string needle = " = getelementptr i8, ptr %st, i64 ";
        const std::size_t at = L.find(needle);
        if (at != std::string::npos) {
            const std::size_t b = L.find_first_not_of(" \t");
            const std::string name = L.substr(b, at - b);
            const std::string off_s = L.substr(at + needle.size());
            char* endp = nullptr;
            const long long off = std::strtoll(off_s.c_str(), &endp, 10);
            if (endp != off_s.c_str() && off >= 0 && off % 4 == 0) gep[name] = static_cast<int>(off / 4);
            continue;
        }
        if (L.compare(0, 11, "  store i32") != 0) continue;
        if (L.find(", align 4") == std::string::npos) continue;
        const std::size_t p = L.find(", ptr ");
        if (p == std::string::npos) continue;
        const std::size_t lo = p + 6;
        const std::size_t hi = L.find(',', lo);
        const std::string name = L.substr(lo, hi == std::string::npos ? hi : hi - lo);
        const auto it = gep.find(name);
        if (it != gep.end() && it->second == 8) ++n;
    }
    return n;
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

// -------------------------------------------------------------------------------------
// 2×2 的字节差检查：**感知临时名重命名的子序列**。
//
// ★ 为什么不是"规范化 `%tN` 后逐字节比"：A 删掉 `%tN = load …` 之后，(a) 后面的临时编号整体前移，
//   (b) **使用**那条 load 结果的每一行必须换成一个别的 SSA 名（前驱 seed 进来的值）⇒ 光"重编号"
//   不够，use 行本来就会被改写。契约 §3.3 的"⛔ 不许改写任何一行"只对**阶段 1**（只删 store）成立。
//
// ⇒ 判据写成"结构匹配 + 允许的删除/替换"：
//   · store 行两边都摘掉（A 允许把 store 移到链尾；逐块槽集合由断言 ① 钉住）；
//   · 其余行按顺序匹配：字面量必须逐字相同；`%tN` 允许通过**绑定表**改名；
//   · 唯一允许的"改写"= 某个 OFF 名字已被判为**删掉的 load/GEP** ⇒ 它的 use 可以绑到 ON 的任意名字
//     （这正是 A 的 seed 直传；绑定只在第一次出现时建立，同一槽的后续 use 必须一致）；
//   · 删除只允许 `%st` 的 load / `%st` 的 GEP（地址计算，删掉语义惰性）；
//   · ON 的临时名必须**先定义后使用**（A 的产物自洽性；不支配的值在这里就会红）。
// ⇒ 新增行 / 改写非"被删 load 的 use" / 换块序 / 多写 store 全部当场红。
// -------------------------------------------------------------------------------------
struct DiffCounts {
    int removed_stores = 0;
    int removed_loads = 0;
    int off_geps = 0;
    int on_geps = 0;
    int on_stores = 0;
    int off_stores = 0;
};

bool isStStoreLine(const std::string& L, std::string* gepname) {
    if (L.compare(0, 11, "  store i32") != 0) return false;
    if (L.find(", align 4") == std::string::npos) return false;
    const std::size_t p = L.find(", ptr ");
    if (p == std::string::npos) return false;
    const std::size_t lo = p + 6;
    const std::size_t hi = L.find(',', lo);
    *gepname = L.substr(lo, hi == std::string::npos ? hi : hi - lo);
    return true;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// `  %tN = …` ⇒ 定义名（否则空）。
std::string defNameOf(const std::string& line) {
    std::size_t b = line.find_first_not_of(" \t");
    if (b == std::string::npos || line[b] != '%') return std::string();
    std::size_t e = b;
    while (e < line.size() && line[e] != ' ' && line[e] != '\t') ++e;
    std::size_t q = line.find_first_not_of(" \t", e);
    if (q == std::string::npos || line[q] != '=') return std::string();
    const std::string name = line.substr(b, e - b);
    return name.size() > 2 && name[0] == '%' && name[1] == 't' ? name : std::string();
}

// 这一行是不是 `%st` 的 GEP 定义（本仓 emit 里 slot→%st GEP 的**唯一**形态）。
bool isStGepDef(const std::string& line) {
    if (defNameOf(line).empty()) return false;
    return line.find(" = getelementptr i8, ptr %st, i64 ") != std::string::npos;
}

// 这一行是不是对 `%st` 槽的 load（指针必须是本函数某个 `%st` GEP）。
bool isStLoadDef(const std::string& line, const std::set<std::string>& st_geps) {
    if (defNameOf(line).empty()) return false;
    if (line.find(" = load i32, ptr ") == std::string::npos) return false;
    if (line.find(", align 4") == std::string::npos) return false;
    const std::size_t lo = line.find(", ptr ") + 6;
    const std::size_t hi = line.find(',', lo);
    return st_geps.count(line.substr(lo, hi - lo)) != 0;
}

struct Matcher {
    std::map<std::string, std::string> off2on;  // OFF 临时名 → ON 的值写法（`%tN` 或字面量）
    std::set<std::string> dead;                 // 被删掉的 load / GEP 结果（允许 use 换值）
    std::set<std::string> on_defs;              // ON 里已经定义过的临时名
    // `%st` GEP 名 → slot。GEP 行两边都摘掉（它们跟着 store 搬），但 slot 必须对得上：
    // ⛔ 否则"slot0 的 load"会跟"slot8 的 load"互相匹配（所有 `%st` load 长得一模一样）。
    const std::map<std::string, int>* off_gep_slot = nullptr;
    const std::map<std::string, int>* on_gep_slot = nullptr;
};

std::string regexEscape(const std::string& s) {
    static const char* kMeta = R"(\^$.|?*+()[]{})";
    std::string out;
    for (char c : s) {
        if (std::strchr(kMeta, c) != nullptr) out += '\\';
        out += c;
    }
    return out;
}

// 把 OFF 的一行翻译成正则：字面量逐字、绑定的名字用 ON 的写法、被删名字的 use 用通配捕获（`%tN`
// 或整数字面量）、定义行的 LHS 用捕获（绑定）。任何"未绑定且未删"的名字 ⇒ 不是同一个值 ⇒ false。
bool bodyMatches(const std::string& a, const std::string& b, Matcher* m) {
    const std::string da = defNameOf(a);
    const std::string db = defNameOf(b);
    if (da.empty() != db.empty()) return false;  // 一边是定义、一边不是 ⇔ 改写了
    std::string pat = "^";
    std::vector<std::pair<int, std::string>> caps;  // (group, OFF 名)
    std::map<std::string, int> local_group;         // 本行内已经捕获过的 OFF 名 → group
    int group = 0;
    bool first_name = true;
    std::size_t i = 0;
    while (i < a.size()) {
        if (a[i] == '%' && i + 2 < a.size() && a[i + 1] == 't' && isDigit(a[i + 2])) {
            std::size_t e = i + 2;
            while (e < a.size() && isDigit(a[e])) ++e;
            const std::string name = a.substr(i, e - i);
            if (first_name && !da.empty() && name == da) {
                pat += "(%t[0-9]+)";
                caps.emplace_back(++group, name);
            } else {
                const auto bound = m->off2on.find(name);
                const auto local = local_group.find(name);
                if (bound != m->off2on.end()) {
                    pat += regexEscape(bound->second);
                } else if (local != local_group.end()) {
                    pat += "\\" + std::to_string(local->second);  // 同行第二次出现 ⇒ 反向引用
                } else if (m->dead.count(name) != 0) {
                    // 被删的 load/GEP 的 use ⇒ 允许换成 ON 里的一个值（SSA 名或常量）。
                    pat += "(%t[0-9]+|-?[0-9]+)";
                    caps.emplace_back(++group, name);
                    local_group[name] = group;
                } else {
                    return false;
                }
            }
            first_name = false;
            i = e;
            continue;
        }
        if (a[i] != ' ' && a[i] != '\t') first_name = first_name && false;
        pat += regexEscape(std::string(1, a[i]));
        ++i;
    }
    pat += "$";
    std::smatch sm;
    try {
        if (!std::regex_match(b, sm, std::regex(pat, std::regex::ECMAScript))) return false;
    } catch (const std::regex_error&) {
        return false;
    }
    // GEP 名必须映射到**同 slot** 的 GEP（所有 `%st` load 的行形状一样，光靠通配会把
    // "读 EAX"和"读 EFLAGS"对消）。
    for (const auto& c : caps) {
        if (m->off_gep_slot == nullptr || m->off_gep_slot->count(c.second) == 0) continue;
        const std::string got = sm[c.first].str();
        const auto it = m->on_gep_slot->find(got);
        if (it == m->on_gep_slot->end() || it->second != m->off_gep_slot->at(c.second)) return false;
    }
    // ⛔ 只有**匹配成功**才提交绑定（失败会留下半截映射，下一行就拿错值去比）。
    for (const auto& c : caps) m->off2on.emplace(c.second, sm[c.first].str());
    return true;
}

bool normalizedDiff(const std::string& off_text, const std::string& on_text, const char* tag,
                    DiffCounts* counts) {
    struct Seg {
        std::string label;
        std::vector<std::string> lines;
    };
    auto splitSegs = [](const std::string& text) {
        std::vector<Seg> segs;
        segs.push_back(Seg{std::string(), {}});
        for (const std::string& L : splitLines(text)) {
            if (!L.empty() && L[0] != ' ' && L.back() == ':') {
                segs.push_back(Seg{L, {}});
                continue;
            }
            segs.back().lines.push_back(L);
        }
        return segs;
    };
    const std::vector<Seg> a_segs = splitSegs(off_text);
    const std::vector<Seg> b_segs = splitSegs(on_text);
    if (a_segs.size() != b_segs.size()) {
        std::fprintf(stderr, "FAIL [%s] 块的个数不同（OFF %zu / ON %zu）⇔ 标签序变了\n", tag,
                     a_segs.size(), b_segs.size());
        return false;
    }
    // 函数级的 `%st` GEP 名 → slot（`load` 要认它才算是"寄存器文件 load"；GEP 的 slot 也用来
    // 防止"读 EAX"和"读 EFLAGS"在通配下互相匹配）。
    std::set<std::string> st_geps;
    std::map<std::string, int> off_gep_slot;
    std::map<std::string, int> on_gep_slot;
    auto collectGep = [](const std::vector<Seg>& segs, std::set<std::string>* names,
                         std::map<std::string, int>* slots) {
        for (const Seg& sg : segs)
            for (const std::string& L : sg.lines) {
                if (!isStGepDef(L)) continue;
                const std::string n = defNameOf(L);
                names->insert(n);
                const std::size_t at = L.find("i64 ");
                (*slots)[n] = static_cast<int>(std::strtoll(L.c_str() + at + 4, nullptr, 10) / 4);
            }
    };
    collectGep(a_segs, &st_geps, &off_gep_slot);
    collectGep(b_segs, &st_geps, &on_gep_slot);

    Matcher m;
    m.off_gep_slot = &off_gep_slot;
    m.on_gep_slot = &on_gep_slot;
    bool ok = true;
    counts->off_stores = 0;
    counts->on_stores = 0;
    counts->removed_loads = 0;
    counts->off_geps = 0;
    counts->on_geps = 0;
    for (std::size_t si = 0; si < a_segs.size() && ok; ++si) {
        if (a_segs[si].label != b_segs[si].label) {
            std::fprintf(stderr, "FAIL [%s] 第 %zu 段的标签不同：OFF '%s' / ON '%s'\n", tag, si,
                         a_segs[si].label.c_str(), b_segs[si].label.c_str());
            return false;
        }
        std::vector<std::string> a_keep;
        std::vector<std::string> b_keep;
        for (const std::string& L : a_segs[si].lines) {
            std::string g;
            if (isStStoreLine(L, &g)) {
                ++counts->off_stores;
                continue;  // store 行允许**位移**到链尾（逐块槽集合由断言 ① 钉住）
            }
            if (isStGepDef(L)) {
                // `%st` 的 GEP 是地址计算、且与 store 同寿命：A 把 store 搬到下游时它也跟着搬
                // ⇒ 两边都摘掉（它的 use 通过 `dead` 通配）。"新增 GEP"不是语义问题。
                ++counts->off_geps;
                m.dead.insert(defNameOf(L));
                continue;
            }
            a_keep.push_back(L);
        }
        for (const std::string& L : b_segs[si].lines) {
            std::string g;
            if (isStStoreLine(L, &g)) {
                ++counts->on_stores;
                continue;
            }
            if (isStGepDef(L)) {
                ++counts->on_geps;
                m.on_defs.insert(defNameOf(L));  // ON 侧的定义（后面的 load/store 会引用它）
                continue;
            }
            b_keep.push_back(L);
        }
        std::size_t j = 0;
        for (std::size_t i = 0; i < a_keep.size(); ++i) {
            const std::string& A = a_keep[i];
            if (j < b_keep.size() && bodyMatches(A, b_keep[j], &m)) {
                // ON 的自洽性：这一行的 use 必须**已经定义过**（A 的产物不允许前向引用）。
                const std::string db = defNameOf(b_keep[j]);
                bool def_first = !db.empty();
                std::size_t p = 0;
                while (p < b_keep[j].size()) {
                    if (b_keep[j][p] != '%' || p + 2 >= b_keep[j].size() || b_keep[j][p + 1] != 't' ||
                        !isDigit(b_keep[j][p + 2])) {
                        ++p;
                        continue;
                    }
                    std::size_t e = p + 2;
                    while (e < b_keep[j].size() && isDigit(b_keep[j][e])) ++e;
                    const std::string name = b_keep[j].substr(p, e - p);
                    if (def_first && name == db) {
                        def_first = false;
                        m.on_defs.insert(db);
                        p = e;
                        continue;
                    }
                    def_first = false;
                    if (m.on_defs.count(name) == 0) {
                        std::fprintf(stderr, "FAIL [%s] ON 的临时名 %s 未定义就使用：%s\n", tag,
                                     name.c_str(), b_keep[j].c_str());
                        ok = false;
                        break;
                    }
                    p = e;
                }
                if (!ok) break;
                ++j;
                continue;
            }
            // 删除候选：`%st` 的 load / `%st` 的 GEP。
            if (isStLoadDef(A, st_geps)) {
                const std::string d = defNameOf(A);
                if (!d.empty()) m.dead.insert(d);
                ++counts->removed_loads;
                continue;
            }
            std::fprintf(stderr, "FAIL [%s] 段 '%s' 有非法的删除/改写行：%s   <->   %s\n", tag,
                         a_segs[si].label.c_str(), A.c_str(),
                         j < b_keep.size() ? b_keep[j].c_str() : "(ON 已结束)");
            ok = false;
            break;
        }
        if (ok && j != b_keep.size()) {
            std::fprintf(stderr, "FAIL [%s] 段 '%s' 有 OFF 没有的（或顺序变了的）行：%s\n", tag,
                         a_segs[si].label.c_str(), b_keep[j].c_str());
            ok = false;
        }
    }
    counts->removed_stores = counts->off_stores - counts->on_stores;
    if (counts->on_stores != counts->off_stores) {
        std::fprintf(stderr, "FAIL [%s] store 行数变了：OFF=%d ON=%d（A 只许删 load）\n", tag,
                     counts->off_stores, counts->on_stores);
        ok = false;
    }
    return ok;
}

struct BlockExpect {
    std::uint32_t ea = 0;
    int off_store = -1;  // -1 = 不检查
    int on_store = -1;
    int off_load = -1;
    int on_load = -1;
    int off_s8 = -1;
    int on_s8 = -1;
};

// `inline_prefix*` 标签的块里是否有一条 `label %bb_<target>` 的 br（= 内联子块直接指向 guest 块）。
bool hasInlineBranchTo(const std::string& text, const std::string& inline_prefix, std::uint32_t target) {
    std::string cur;
    const std::string tgt = "label %bb_" + hexEa(target);
    for (const std::string& L : splitLines(text)) {
        if (!L.empty() && L[0] != ' ' && L.back() == ':') {
            cur = L.substr(0, L.size() - 1);
            continue;
        }
        if (cur.compare(0, inline_prefix.size(), inline_prefix) == 0 &&
            L.find(tgt) != std::string::npos)
            return true;
    }
    return false;
}

int popcount8(std::uint8_t v) {
    int n = 0;
    while (v != 0) {
        v = static_cast<std::uint8_t>(v & static_cast<std::uint8_t>(v - 1));
        ++n;
    }
    return n;
}

struct CaseResult {
    bool ok = true;
    EmitOut s0a0, s0a1, s1a0, s1a1;
};

int slot8StoresOfBlock(const std::string& text, std::uint32_t ea) {
    return slot8StoresOfLabel(text, "bb_" + hexEa(ea) + ":");
}

int countStoreLines(const std::string& text) {
    int n = 0;
    std::string g;
    for (const std::string& L : splitLines(text))
        if (isStStoreLine(L, &g)) ++n;
    return n;
}

// ★ A 只做 load 侧 ⇒ **store 一条都不许变**：逐块 `%st` store 槽集合、slot-8 条数、全局 store 行数。
bool storeInvariant(const std::string& off, const std::string& on, const char* tag) {
    bool ok = true;
    // ★ 比**每一个标签**（`bb_*` 与内联子块 `x87p_*` / `s7_*` / …）：含内联子块的块，store 可能
    //   落在 `x87p_cont_N` 里，只比 `bb_` 标签会漏。
    std::set<std::string> labels;
    for (const std::string& L : splitLines(off))
        if (!L.empty() && L[0] != ' ' && L.back() == ':') labels.insert(L);
    for (const std::string& L : splitLines(on))
        if (!L.empty() && L[0] != ' ' && L.back() == ':') labels.insert(L);
    for (const std::string& lab : labels) {
        const std::uint8_t so = storeSlotsOfLabel(off, lab);
        const std::uint8_t sn = storeSlotsOfLabel(on, lab);
        const int s8o = slot8StoresOfLabel(off, lab);
        const int s8n = slot8StoresOfLabel(on, lab);
        if (so != sn) {
            std::fprintf(stderr, "FAIL [%s] %s store 槽集合被 A 改了：OFF=%s ON=%s\n", tag,
                         lab.c_str(), slotNames(so).c_str(), slotNames(sn).c_str());
            ok = false;
        }
        if (s8o != s8n) {
            std::fprintf(stderr, "FAIL [%s] %s slot-8 store 条数被 A 改了：OFF=%d ON=%d\n", tag,
                         lab.c_str(), s8o, s8n);
            ok = false;
        }
    }
    const int co = countStoreLines(off);
    const int cn = countStoreLines(on);
    if (co != cn) {
        std::fprintf(stderr, "FAIL [%s] 全局 store 行数被 A 改了：OFF=%d ON=%d\n", tag, co, cn);
        ok = false;
    }
    return ok;
}

bool runCase(const char* tag, const std::vector<GenComponent>& comps,
             const std::set<std::uint32_t>& entries, const GenStructure& structure,
             const std::vector<BlockExpect>& expects) {
    using namespace lift_test;
    bool ok = true;
    Switches s00;
    Switches s00x;
    s00x.explicit_off = true;
    Switches s10;
    s10.live_flush = true;
    Switches s01;
    s01.ssa = true;
    Switches s11;
    s11.live_flush = true;
    s11.ssa = true;

    const EmitOut s0a0 = emitCase(comps, entries, structure, s00);
    const EmitOut s0a0x = emitCase(comps, entries, structure, s00x);
    const EmitOut s1a0 = emitCase(comps, entries, structure, s10);
    const EmitOut s0a1 = emitCase(comps, entries, structure, s01);
    const EmitOut s1a1 = emitCase(comps, entries, structure, s11);
    if (!s0a0.ok || !s0a0x.ok || !s1a0.ok || !s0a1.ok || !s1a1.ok) {
        std::fprintf(stderr, "FAIL [%s] emitModule 返回 false（生成期硬错）\n", tag);
        return false;
    }
    if (s0a0.text != s0a0x.text) {
        std::fprintf(stderr, "FAIL [%s] 缺省（未传开关）与显式 OFF 不是逐字节相同\n", tag);
        ok = false;
    }
    // ① 逐块三组量
    for (const BlockExpect& e : expects) {
        const int os = popcount8(storeSlotsOfBlock(s0a0.text, e.ea));
        const int ns = popcount8(storeSlotsOfBlock(s0a1.text, e.ea));
        const int ol = popcount8(loadSlotsOfBlock(s0a0.text, e.ea));
        const int nl = popcount8(loadSlotsOfBlock(s0a1.text, e.ea));
        const int o8 = slot8StoresOfBlock(s0a0.text, e.ea);
        const int n8 = slot8StoresOfBlock(s0a1.text, e.ea);
        std::printf("%s bb_%s: OFF store=%s load=%s s8=%d | ON store=%s load=%s s8=%d\n", tag,
                    hexEa(e.ea).c_str(), slotNames(storeSlotsOfBlock(s0a0.text, e.ea)).c_str(),
                    slotNames(loadSlotsOfBlock(s0a0.text, e.ea)).c_str(), o8,
                    slotNames(storeSlotsOfBlock(s0a1.text, e.ea)).c_str(),
                    slotNames(loadSlotsOfBlock(s0a1.text, e.ea)).c_str(), n8);
        if (e.off_store >= 0 && os != e.off_store) {
            std::fprintf(stderr, "FAIL [%s] bb_%s OFF store 槽数 %d != 期望 %d\n", tag,
                         hexEa(e.ea).c_str(), os, e.off_store);
            ok = false;
        }
        if (e.on_store >= 0 && ns != e.on_store) {
            std::fprintf(stderr, "FAIL [%s] bb_%s ON store 槽数 %d != 期望 %d\n", tag,
                         hexEa(e.ea).c_str(), ns, e.on_store);
            ok = false;
        }
        if (e.off_load >= 0 && ol != e.off_load) {
            std::fprintf(stderr, "FAIL [%s] bb_%s OFF load 槽数 %d != 期望 %d\n", tag,
                         hexEa(e.ea).c_str(), ol, e.off_load);
            ok = false;
        }
        if (e.on_load >= 0 && nl != e.on_load) {
            std::fprintf(stderr, "FAIL [%s] bb_%s ON load 槽数 %d != 期望 %d\n", tag,
                         hexEa(e.ea).c_str(), nl, e.on_load);
            ok = false;
        }
        if (e.off_s8 >= 0 && o8 != e.off_s8) {
            std::fprintf(stderr, "FAIL [%s] bb_%s OFF slot-8 store %d != 期望 %d\n", tag,
                         hexEa(e.ea).c_str(), o8, e.off_s8);
            ok = false;
        }
        if (e.on_s8 >= 0 && n8 != e.on_s8) {
            std::fprintf(stderr, "FAIL [%s] bb_%s ON slot-8 store %d != 期望 %d\n", tag,
                         hexEa(e.ea).c_str(), n8, e.on_s8);
            ok = false;
        }
    }
    // ② ★ 全局：store 一条不变（A = 纯 load 侧）
    if (!storeInvariant(s0a0.text, s0a1.text, tag)) ok = false;
    if (!storeInvariant(s1a0.text, s1a1.text, tag)) ok = false;
    if (!storeInvariant(s0a1.text, s1a1.text, tag)) ok = false;
    // ③ 2×2 矩阵（规范化 temp 的只删行检查）
    const struct {
        const char* name;
        const EmitOut* off;
        const EmitOut* on;
    } pairs[3] = {{"S0A1/S0A0", &s0a0, &s0a1},
                  {"S1A1/S1A0", &s1a0, &s1a1},
                  {"S1A1/S0A1", &s0a1, &s1a1}};
    for (const auto& p : pairs) {
        DiffCounts c;
        char sub[128];
        std::snprintf(sub, sizeof(sub), "%s %s", tag, p.name);
        if (!normalizedDiff(p.off->text, p.on->text, sub, &c)) ok = false;
        std::printf("%s: removed-stores=%d removed-loads=%d (gep OFF=%d ON=%d)\n", sub,
                    c.removed_stores, c.removed_loads, c.off_geps, c.on_geps);
    }
    return ok;
}

GenStructure noS7() {
    GenStructure s;
    s.enabled = false;
    return s;
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "lift-gpr-ssa-edge";
    bool ok = true;
    const GenStructure s7;  // 缺省 = structure.enabled = true

    // -------------------------------------------------------------------------------------
    // #1 3 块链 P→Q→R（全单前驱/单后继）+ 入口 sink E。
    //    P = mov eax,1; mov ebx,2; add ebx,1; jmp Q   · Q = add eax,1; jmp R
    //    R = add ebx,1; jmp E                          · E = ret（入口 sink）
    //    OFF/ON 的 store **四个块完全相同**（P={EAX,EBX} Q={EAX} R={EBX} E={ESP}）——A 不动 flush；
    //    ON 只让 Q/R 的 entry load 归零（slot-8 store 也照旧）。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x401100u, R = 0x401200u, E = 0x401300u;
        GenComponent c;
        c.root = P;
        c.entries = {P, E};
        addBlock(&c, P,
                 {mkMovImm(P, Reg::EAX, 1), mkMovImm(P + 5, Reg::EBX, 2), mkAddImm(P + 10, Reg::EBX, 1),
                  mkJmpImm(P + 16, Q)},
                 true);
        // Q/R 用 `adc`（CF 是输入）⇒ P/Q 出口的 EFLAGS **活着** ⇒ slot-8 store 必须发。
        addBlock(&c, Q, {mkAdcImm(Q, Reg::EAX, 1), mkJmpImm(Q + 6, R)}, true);
        addBlock(&c, R, {mkAdcImm(R, Reg::EBX, 1), mkJmpImm(R + 6, E)}, true);
        addBlock(&c, E, {mkRet(E)}, true);
        // store 四个块**全部与 OFF 相同**（A 不动 flush）；Q/R 的 entry load 归零。
        // P={EAX,EBX} · Q={EAX} · R={EBX} · E={ESP}（OFF == ON）
        std::vector<BlockExpect> ex = {
            {P, 2, 2, 0, 0, 1, 1},
            {Q, 1, 1, 1, 0, 1, 1},  // ★ 只省 load；slot-8 store 照旧由 flushRegs 发出
            {R, 1, 1, 1, 0, 1, 1},
            {E, 1, 1, 1, 1, 0, 0},
        };
        ok &= runCase("#1 chain", {c}, {P, E}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #2 多前驱反例：P1 jcc → Q / P2（fall），P2 jmp Q ⇒ preds(Q)={P1,P2} ⇒ 一个字节都不变。
    //    ⚠ jcc 的 fall = ea+length ⇒ P2 必须落在 0x401005+6 = 0x40100B。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P1 = 0x401000u, P2 = 0x40100Bu, Q = 0x401100u;
        GenComponent c;
        c.root = P1;
        c.entries = {P1};
        addBlock(&c, P1, {mkMovImm(P1, Reg::EAX, 1), mkJccImm(P1 + 5, Q)}, true);
        addBlock(&c, P2, {mkMovImm(P2, Reg::EAX, 2), mkJmpImm(P2 + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P1, 1, 1, 0, 0, 0, 0},
            {P2, 1, 1, 0, 0, 0, 0},
            {Q, 2, 2, 2, 2, 1, 1},  // ★ Q 的 entry load 必须仍在（EAX + ESP）
        };
        ok &= runCase("#2 multi-pred", {c}, {P1}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #3 entry / D21（H 形状）：Q 在 `c.entries`（switch case）里、但**不在** `emitModule`
    //    收到的 entries（= all_entries）里 ⇒ 派发器能直接进 Q ⇒ 不许 seed。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x401100u;
        GenComponent c;
        c.root = P;
        c.entries = {P, Q};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P, 1, 1, 0, 0, 0, 0},
            {Q, 2, 2, 2, 2, 1, 1},  // ★ D21 case 目标：load 必须仍在（EAX + ESP）
        };
        ok &= runCase("#3 d21-entry", {c}, {P}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #4 菱形多写反例：P jcc Q/R，Q/R 各单前驱、都汇到多前驱 S。
    //    ⇒ `flushFree(P)` false（P 有 2 个 distinct 后继）⇒ P 的 store 一条不少；
    //      Q/R 吃 clean seed ⇒ 只省 load，store 集合不变。
    //    ⚠ R 必须在 P 的 jcc fall = 0x40100A+6 = 0x401010。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, R = 0x401010u, Q = 0x401100u, S = 0x401200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P,
                 {mkMovImm(P, Reg::EAX, 1), mkMovImm(P + 5, Reg::EBX, 2), mkJccImm(P + 10, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkJmpImm(Q + 6, S)}, true);
        addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkJmpImm(R + 6, S)}, true);
        addBlock(&c, S, {mkAddImm(S, Reg::ECX, 1), mkRet(S + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P, 2, 2, 0, 0, 0, 0},  // ★ P 的 store 一条不少（变异条目红在这里）
            {Q, 1, 1, 1, 0, 0, 0},  // Q 只省 load
            {R, 1, 1, 1, 0, 0, 0},  // R 只省 load
            {S, 2, 2, 2, 2, 1, 1},
        };
        ok &= runCase("#4 diamond", {c}, {P}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #5 jcc 单臂：Q 单前驱（吃缓存）、R 是 entry（另一臂照旧 `invalidateRegs()`）。
    //    ⇒ P 的 flush 保留（一条 flush 服务两臂）；R 不变。
    //    ⚠ R 在 fall = 0x401005+6 = 0x40100B。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, R = 0x40100Bu, Q = 0x401100u;
        GenComponent c;
        c.root = P;
        c.entries = {P, R};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJccImm(P + 5, Q)}, true);
        addBlock(&c, R, {mkRet(R)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P, 1, 1, 0, 0, 0, 0},
            {Q, 2, 2, 2, 1, 1, 1},  // 只有 Q 吃缓存（EAX 的 load 归零，ESP 的仍在）
            {R, 1, 1, 1, 1, 0, 0},  // R 是 entry：照旧从 %st 读
        };
        ok &= runCase("#5 jcc-one-arm", {c}, {P, R}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #6 退化 jcc：`jcc Q,Q`（target == fall）⇒ distinct succ = 1 ⇒ P 可 flush-free。
    //    ⚠ target 必须 = ea + length = 0x401005+6 = 0x40100B ⇒ Q 就在 0x40100B。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x40100Bu;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJccImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAdcImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P, 1, 1, 0, 0, 0, 0},  // ★ store 不变（A 不跳 flush）
            {Q, 2, 2, 2, 1, 1, 1},  // Q = adc eax（+ ESP）；entry load 只剩 ESP
        };
        ok &= runCase("#6 degenerate-jcc", {c}, {P}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #7 发射序反例：Q.ea < P.ea（P 是 root，发射序 = EA 升序 ⇒ Q 先发）⇒ `P.ea < Q.ea` 不成立
    //    ⇒ 不许 seed / 不许跳 flush（快照还不存在）。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t Q = 0x401100u, P = 0x401200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P, 1, 1, 0, 0, 0, 0},
            {Q, 2, 2, 2, 2, 1, 1},  // ★ Q 的 load 仍在（EAX + ESP）
        };
        ok &= runCase("#7 order", {c}, {P}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #8 中途停机：P 的**非末条**是 hlt ⇒ `stopped_mid(P)`（声明的 `jmp Q` 不可达）⇒ 零变化。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x401100u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P,
                 {mkMovImm(P, Reg::EAX, 1), mkHlt(P + 5), mkJmpImm(P + 6, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {Q, 2, 2, 2, 2, 1, 1},  // ★ Q 的 load 仍在（A 必须整条 off）
        };
        ok &= runCase("#8 stopped-mid", {c}, {P}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #9 `--no-s7`：同 #1 的图，`structure.enabled=false` ⇒ 没有内部直连边 ⇒ A off。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x401100u, R = 0x401200u, E = 0x401300u;
        GenComponent c;
        c.root = P;
        c.entries = {P, E};
        addBlock(&c, P,
                 {mkMovImm(P, Reg::EAX, 1), mkMovImm(P + 5, Reg::EBX, 2), mkAddImm(P + 10, Reg::EBX, 1),
                  mkJmpImm(P + 16, Q)},
                 true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkJmpImm(Q + 6, R)}, true);
        addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkJmpImm(R + 6, E)}, true);
        addBlock(&c, E, {mkRet(E)}, true);
        std::vector<BlockExpect> ex = {
            {P, 2, 2, 0, 0, 0, 0},
            {Q, 1, 1, 1, 1, 0, 0},
            {R, 1, 1, 1, 1, 1, 1},
            {E, 1, 1, 1, 1, 0, 0},
        };
        ok &= runCase("#9 no-s7", {c}, {P, E}, noS7(), ex);
    }

    // -------------------------------------------------------------------------------------
    // #10 call 终结（R1，复审点名的最高残留）：P 以**静态 call** 终结、Q 是 resume EA 且是
    //     `comp.entries` 之一（现实里 `lift_gen.cpp` 把每个 call_ret 目标塞进 comp.entries）。
    //     P 的块出口快照是 **pre-call 的 EAX + push 之后的 ESP**（callee 可能已经改过它们）
    //     ⇒ Q **绝不许**吃 seed。今天全靠 `gpr_entries_` 的 entry deny 挡住（全闭包 19,087 条
    //     `s7_ok_* → bb_*` 的 resume 都在 case 集里）—— 这条夹具就是钉它的。
    //     Q 的 load {EAX,ESP} 与 store {EAX,ESP} 必须与 OFF 逐槽相同。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x40100Au, CALLEE = 0x401500u;
        GenComponent c;
        c.root = P;
        c.entries = {P, Q};  // ★ call 的 resume 是入口（与 `lift_gen.cpp` 的 call_ret 目标一致）
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkCallImm(P + 5, CALLEE)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<BlockExpect> ex = {
            {P, 2, 2, 1, 1, 0, 0},  // store {EAX,ESP}（mov + push 返回地址）；push 读一次 ESP
            {Q, 2, 2, 2, 2, 1, 1},  // ★ resume 块：EAX/ESP 两条 load 一条都不许少
        };
        ok &= runCase("#10 call-resume", {c}, {P, Q}, s7, ex);
    }

    // -------------------------------------------------------------------------------------
    // #11 内联子块归一化（R2）：`fld st(0)` 会发 `x87p_ok/ovf/cont` 三个内联子块，**后续指令**
    //     （这里是块的终结 jcc）落在 `x87p_cont_N` 里 ⇒ IR 里 Q/R 的前驱 label 是 `x87p_cont_N`，
    //     **不是** `bb_P`。guest 级前驱仍是 {P} ⇒ 可 seed；生成期的 IR 对账必须把它折回 P。
    //     这条夹具确保"归一化"不是只有全闭包生成时才被覆盖。
    // -------------------------------------------------------------------------------------
    {
        const std::uint32_t P = 0x401000u, Q = 0x401100u, R = 0x40100Du;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkFldSt(P + 5, Reg::ST0), mkJccImm(P + 7, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        addBlock(&c, R, {mkRet(R)}, true);
        // ⚠ P 的 store 落在 `x87p_cont_N`（jcc 与块出口 flush 都在那里面）⇒ 逐块槽集合对 P 不适用；
        //   它由 `storeInvariant()` 的**全标签**比较兜住（见 runCase ②）。
        std::vector<BlockExpect> ex = {
            {P, -1, -1, -1, -1, -1, -1},
            {Q, 2, 2, 2, 1, 1, 1},  // ★ EAX 的 load 被 seed 掉；ESP 仍在
            {R, 1, 1, 1, 1, 0, 0},
        };
        ok &= runCase("#11 inline-owner", {c}, {P}, s7, ex);
        // ★ 夹具自证：IR 里必须真的存在 `x87p_cont_* → bb_Q` 这条边（否则这条用例没覆盖归一化）。
        const EmitOut off = emitCase({c}, {P}, s7, Switches{});
        const EmitOut on = emitCase({c}, {P}, s7, Switches{false, true, false});
        ok &= off.ok && on.ok && hasInlineBranchTo(off.text, "x87p_cont_", Q) &&
              hasInlineBranchTo(on.text, "x87p_cont_", Q);
        if (!ok) std::fprintf(stderr, "FAIL [#11 inline-owner] 没有 x87p_cont_N -> bb_Q 的内联边\n");
    }

    LIFT_CHECK(ok);
    return lift_test::finish("lift-gpr-ssa-edge");
}
