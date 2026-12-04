// emulator-lift · **region B Phase 2 守卫**：`--gpr-ssa-join` 的 join/phi
// （`gpr_ssa_phi` 打开；`--no-gpr-ssa-phi` = 只做 Phase 1，本文件也钉住它的"不发 phi"）。
//
// ★ 判据（红了意味着什么）：
//   ① **phi 只在真需要它的 join 块发**：目标必须是 `bb_<EA>`、`preds_.size() > 1`、且该槽在
//      目标入口还活着（`live_true`）；发射集合 = `avail & live_true`（`avail` 是前驱出口快照的
//      保证下界）。少发 = join 没人接值（**静默读旧值**，B2 的 pass-through 形状）；多发 = 死 phi。
//   ② **incoming 逐 label 恰好等于已发射 IR 的**实际**前驱 label 集合**（B1）：label 可以是内联
//      续接块（`x87p_cont_*` / `sh_skip_*` / `st_*` / `dv_*`），⛔ 不能一律写 `%bb_<p>`；折回所属
//      guest 块后还必须等于 `preds_`。退化 jcc（`target == fall`）若按 `exit_targets` 列 incoming，
//      会给出同一 label 两条 —— 这里当场红。
//   ③ **phi 必须是块内第一条指令且连续**：`bb_<Q>:` 之后第一条非空行就是 phi；phi 与 label 之间
//      ⛔ 不能夹 load / GEP / flags 物化。
//   ④ **store 只减不增、load 只降不升**；join 的 phi 发射集合 = `avail & live_true`（B2）——
//      只要值在 join 入口活着就必须有 phi（哪怕没有直接前驱抑制过 store；pass-through 中间块
//      没有 store 可抑制，窄集合会静默丢值）。
//   ⑤ **除 store / load / GEP 删除与 phi 新增外，指令形状逐行相同**（SSA 临时名匿名后比较）：
//      phi/seed 让值跨块传播，A 里同一值可能换成一次新的 load；值名由 phi incoming 校验负责。
//   ⑥ 反例夹具（all-clean join / 入口或 hook 目标 / 回边 / 单前驱 / D21 入口作前驱的 avail 缺口）
//      必须**零变化或不发 phi**；`--no-gpr-ssa-phi`（Phase 1）在每条夹具上都不发 phi（`runCase`
//      公共检查）。⚠ "快照缺失必须 fail()"这一形状在**良构输入**上已结构性不可达：静态模型现在用
//      "前驱出口缓存的**保证下近似**（entry|def）"推 `avail`，avail 有位 ⇒ 每个前驱的实际快照都有
//      名字；fail() 只作真闭包 / 生成器内部不一致的兜底（真闭包门禁里实际触发过一次，见 impl-report）。
//
// ★ 为什么必须有这条（⛔ 不是风格检查）：前驱的 store 一旦被抑制，join 入口的值**只能**来自
//   phi；phi 少一条 / 入值错一条 = guest 寄存器静默错（运行期指纹全绿，只有 IR 形状抓得住）。
//
// ★ 夹具（全部合成 `GenComponent`，0 条真实数据指令，pure 档）：
//   #1 两前驱基本形（必须发 1 条 phi / 两条前驱 store 都删 / join 不再 load / phi 在块首）
//   #2 三前驱（phi 恰好 3 条 incoming、EA 升序）
//   #3 退化 jcc（`target == fall`）：`%bb_P` 只出现一次（⛔ 不能按 exit_targets 列两次）
//   #4 单前驱：不发 phi（A 的 seed 负责）
//   #5 入口 / hook 目标（`avail == 0`）：零变化、不发 phi
//   #6 all-clean join：`phi_mask` 把 `avail` 压成 0 ⇒ 零变化（钉住静态 deny）
//   #7 回边（某个前驱 EA > 目标）：`pos` 失败 ⇒ 零变化
//   #8 D21 入口作前驱、`avail(J)` 缺位：零变化、不发 phi（这正是真闭包早先触发硬错的形状；
//      现在是静态下近似把它挡住，fail() 仍是兜底）
//   #9 B1+B2（两个独立分量）：B2 的 R→B(pass-through)→J 必须有 phi、R 的 store 可删；
//      B1 的 mem-shift 续接 label（`sh_skip_*`）必须是 phi 的实际 incoming（⛔ 不是 `%bb_<P>`）
//
// ★ 档位 = **pure**（顶层无条件 `add_test`，AGENTS.md §12.4）：合成输入、毫秒级。
// ★ 变异条目：按父级 2026-12-02 裁决**不加**（`tools/mutate-check.mjs` 不动）；"夹具确实在断言
//   phi 存在"的证据 = 把 `gpr_ssa_phi` 临时置 false 跑一次（见 impl-report）。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gen/lift_gen_emit.h"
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

Insn mkCmpImm(std::uint32_t ea, Reg r, std::uint32_t imm) {
    Insn in = mkInsn(ea, 6, Op::Cmp);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    in.ops[1].kind = OpKind::Imm;
    in.ops[1].size = 4;
    in.ops[1].imm = imm;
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

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

// `shl dword [base], cl`（**寄存器计数**）：`emitShiftReg` 的 mem 目的 ⇒ 块内
// `invalidateRegs()`（非 host，`gprRWOf` 只读 base/ECX、不碰 EAX）＋ `sh_skip_*` 内联续接 label。
// 块尾的 `jcc` 因此发在这个内联 label 里（B1 的形状）。
Insn mkShiftMemCl(std::uint32_t ea, Reg base) {
    Insn in = mkInsn(ea, 3, Op::Shl);
    in.ops[0].kind = OpKind::Mem;
    in.ops[0].size = 4;
    in.ops[0].mem.base = base;
    in.ops[0].mem.size = 4;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].reg = Reg::ECX;
    in.ops[1].size = 1;
    return in;
}

void addBlock(GenComponent* c, std::uint32_t ea, std::vector<Insn> insns, bool terminated) {
    lift::aot::GenBlock b;
    b.ea = ea;
    b.insns = std::move(insns);
    b.terminated = terminated;
    c->blocks.emplace(ea, std::move(b));
}

struct Switches {
    bool ssa = false;
    bool join = false;
    bool phi = false;
};

struct EmitOut {
    bool ok = false;
    std::string text;
};

EmitOut emitCase(const std::vector<GenComponent>& comps, std::set<std::uint32_t> entries,
                 const GenStructure& structure, const Switches& sw,
                 const std::set<std::uint32_t>& dropped = std::set<std::uint32_t>()) {
    EmitOut r;
    GenClosureStats closure;
    GenEmitStats stats;
    std::vector<GenUnsupported> unsupported;
    GenIrTarget target;
    target.gpr_ssa = sw.ssa;
    target.gpr_ssa_join = sw.join;
    target.gpr_ssa_phi = sw.phi;
    r.ok = lift::aot::emitModule(comps, entries, dropped, closure, structure, &r.text, &stats,
                                 &unsupported, target);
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

// ---------------------------------------------------------------------------------------
// `%st` 槽访问扫描（与 `tests/lift_gpr_ssa_join.cpp` 同一份形状；本文件独立，⛔ 不 include 它）
// ---------------------------------------------------------------------------------------
struct LabelScan {
    std::uint8_t stores = 0;
    std::uint8_t loads = 0;
    int slot8 = 0;
};

std::map<std::string, LabelScan> scanSt(const std::string& text) {
    std::map<std::string, LabelScan> out;
    std::map<std::string, int> gep;
    std::string cur;
    for (const std::string& L : splitLines(text)) {
        if (L.empty()) continue;
        if (L[0] != ' ' && L.back() == ':') {
            cur = L.substr(0, L.size() - 1);
            if (cur.compare(0, 3, "bb_") == 0) gep.clear();
            out.emplace(cur, LabelScan{});
            continue;
        }
        if (cur.empty()) continue;
        const std::string gneedle = " = getelementptr i8, ptr %st, i64 ";
        const std::size_t at = L.find(gneedle);
        if (at != std::string::npos) {
            const std::size_t b = L.find_first_not_of(" \t");
            const std::string name = L.substr(b, at - b);
            char* endp = nullptr;
            const long long off = std::strtoll(L.c_str() + at + gneedle.size(), &endp, 10);
            if (endp != L.c_str() + at + gneedle.size() && off >= 0)
                gep[name] = static_cast<int>(off / 4);
            continue;
        }
        if (L.compare(0, 11, "  store i32") == 0 && L.find(", align 4") != std::string::npos) {
            const std::size_t p = L.find(", ptr ");
            if (p == std::string::npos) continue;
            const std::size_t lo = p + 6;
            const std::size_t hi = L.find(',', lo);
            const auto it = gep.find(L.substr(lo, hi == std::string::npos ? hi : hi - lo));
            if (it == gep.end()) continue;
            if (it->second == 8) ++out[cur].slot8;
            else if (it->second < 8)
                out[cur].stores = static_cast<std::uint8_t>(out[cur].stores | (1u << it->second));
            continue;
        }
        if (L.find(" = load i32, ptr ") != std::string::npos && L.find(", align 4") != std::string::npos) {
            const std::size_t p = L.find(", ptr ");
            if (p == std::string::npos) continue;
            const std::size_t lo = p + 6;
            const std::size_t hi = L.find(',', lo);
            const auto it = gep.find(L.substr(lo, hi == std::string::npos ? hi : hi - lo));
            if (it == gep.end() || it->second >= 8) continue;
            out[cur].loads = static_cast<std::uint8_t>(out[cur].loads | (1u << it->second));
        }
    }
    return out;
}

std::uint8_t storeSlots(const std::map<std::string, LabelScan>& m, std::uint32_t ea) {
    const auto it = m.find("bb_" + hexEa(ea));
    return it == m.end() ? 0 : it->second.stores;
}

std::uint8_t loadSlots(const std::map<std::string, LabelScan>& m, std::uint32_t ea) {
    const auto it = m.find("bb_" + hexEa(ea));
    return it == m.end() ? 0 : it->second.loads;
}

int popcount8(std::uint8_t m) {
    int n = 0;
    for (int i = 0; i < 8; ++i) n += (m >> i) & 1;
    return n;
}

int countStStores(const std::string& text) {
    int n = 0;
    for (const auto& kv : scanSt(text)) n += kv.second.slot8 + popcount8(kv.second.stores);
    return n;
}

int countStLoads(const std::string& text) {
    int n = 0;
    for (const auto& kv : scanSt(text)) n += popcount8(kv.second.loads);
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

// 摘掉 `%st` 的 store / load / GEP 行（地址别名按块内 GEP 判定）。
std::string stripStAccesses(const std::string& text) {
    std::string out;
    std::map<std::string, int> gep;
    std::string cur;
    for (const std::string& L : splitLines(text)) {
        if (!L.empty() && L[0] != ' ' && L.back() == ':') {
            cur = L.substr(0, L.size() - 1);
            if (cur.compare(0, 3, "bb_") == 0) gep.clear();
            out += L;
            out += '\n';
            continue;
        }
        const std::string gneedle = " = getelementptr i8, ptr %st, i64 ";
        if (L.find(gneedle) != std::string::npos) {
            // GEP 行整行摘掉，但**先记账**（后面 store/load 的指针别名判定要用）。
            const std::size_t at = L.find(gneedle);
            const std::size_t b = L.find_first_not_of(" \t");
            const std::string name = L.substr(b, at - b);
            char* endp = nullptr;
            const long long off = std::strtoll(L.c_str() + at + gneedle.size(), &endp, 10);
            if (endp != L.c_str() + at + gneedle.size() && off >= 0)
                gep[name] = static_cast<int>(off / 4);
            continue;
        }
        bool drop = false;
        if (L.compare(0, 11, "  store i32") == 0 && L.find(", align 4") != std::string::npos) {
            const std::size_t p = L.find(", ptr ");
            if (p != std::string::npos) {
                const std::size_t lo = p + 6;
                const std::size_t hi = L.find(',', lo);
                drop = gep.count(L.substr(lo, hi == std::string::npos ? hi : hi - lo)) != 0;
            }
        } else if (L.find(" = load i32, ptr ") != std::string::npos &&
                   L.find(", align 4") != std::string::npos) {
            const std::size_t p = L.find(", ptr ");
            if (p != std::string::npos) {
                const std::size_t lo = p + 6;
                const std::size_t hi = L.find(',', lo);
                drop = gep.count(L.substr(lo, hi == std::string::npos ? hi : hi - lo)) != 0;
            }
        }
        if (drop) {
            continue;
        }
        // 非 drop 的 GEP 不会到这里（上面整行跳过），这里只维护 gep。
        out += L;
        out += '\n';
    }
    // 第二遍：删掉非 `%st` 的 GEP 之后，`%tN` 编号会位移 ⇒ 由 normalizeTmpNames 处理。
    return out;
}

// 摘掉 `%pN = phi i32 …` 行。
std::string stripJoinPhis(const std::string& text) {
    std::string out;
    for (const std::string& L : splitLines(text)) {
        const std::size_t b = L.find_first_not_of(" \t");
        if (b != std::string::npos && L.compare(b, 2, "%p") == 0 &&
            L.find(" = phi i32 ", b) != std::string::npos)
            continue;
        out += L;
        out += '\n';
    }
    return out;
}

// 把所有 SSA 临时名（`%tN` / `%pN`）匿名成 `%v`：phi/seed 让值跨块传播，A 里同一个值可能换成
// 一次新的 load，因此"首次出现编号"在复杂 CFG 上仍会漂；匿名后比较的是**指令形状/常量/标签序**，
// 值名由构造（phi incoming = 前驱出口快照）与 label 级校验负责。
std::string normalizeTmpNames(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '%' && i + 2 < text.size() && (text[i + 1] == 't' || text[i + 1] == 'p') &&
            text[i + 2] >= '0' && text[i + 2] <= '9') {
            std::size_t j = i + 2;
            while (j < text.size() && text[j] >= '0' && text[j] <= '9') ++j;
            out += "%v";
            i = j;
            continue;
        }
        out += text[i++];
    }
    return out;
}

// ---------------------------------------------------------------------------------------
// phi 扫描 / 形状校验
// ---------------------------------------------------------------------------------------
struct PhiLine {
    std::uint32_t block = 0;
    std::vector<std::string> labels;  // 不含 `%`
    std::vector<std::string> values;  // 不含 `%`
};

struct PhiScan {
    std::vector<PhiLine> lines;
    bool in_bb = false;
    bool shape_ok = true;
    std::string shape_why;
};

PhiScan scanPhis(const std::string& text) {
    PhiScan out;
    std::string cur_label;
    bool cur_bb = false;
    int instr_since_label = 0;
    std::map<std::uint32_t, std::vector<std::string>> first;
    for (const std::string& L : splitLines(text)) {
        if (L.empty()) continue;
        if (L[0] != ' ' && L[0] != '\t') {
            if (L.back() == ':') {
                cur_label = L.substr(0, L.size() - 1);
                cur_bb = cur_label.compare(0, 3, "bb_") == 0;
                instr_since_label = 0;
            }
            continue;
        }
        const std::size_t b = L.find_first_not_of(" \t");
        if (b == std::string::npos) continue;
        const std::string ins = L.substr(b);
        const bool is_join_phi = ins.size() > 2 && ins[0] == '%' && ins[1] == 'p' &&
                                 ins[2] >= '0' && ins[2] <= '9' &&
                                 ins.find(" = phi i32 ", 2) != std::string::npos;
        if (!is_join_phi) {
            ++instr_since_label;
            continue;
        }
        PhiLine pl;
        if (!cur_bb) {
            out.shape_ok = false;
            out.shape_why = "phi outside a bb_ block";
            continue;
        }
        if (instr_since_label != 0) {
            out.shape_ok = false;
            out.shape_why = "phi is not the first instruction of bb_" + hexEa(0) + " (blocked by " +
                            std::to_string(instr_since_label) + " earlier instruction(s))";
        }
        pl.block = static_cast<std::uint32_t>(
            std::strtoul(cur_label.c_str() + 3, nullptr, 16));
        // 解析 `[ %v, %bb_P ], [ %w, %bb_Q ]`。
        std::size_t p = 0;
        while ((p = ins.find("[ ", p)) != std::string::npos) {
            p += 2;
            std::size_t e = ins.find(',', p);
            if (e == std::string::npos) break;
            pl.values.push_back(ins.substr(p, e - p));
            std::size_t l = ins.find("%", e + 1);
            if (l == std::string::npos) break;
            ++l;
            std::size_t le = l;
            while (le < ins.size() && ins[le] != ']' && ins[le] != ',' && ins[le] != ' ' &&
                   ins[le] != '\t')
                ++le;
            const std::string lab = ins.substr(l, le - l);
            pl.labels.push_back(lab);
            p = le;
        }
        if (pl.values.size() != pl.labels.size() || pl.labels.empty()) {
            out.shape_ok = false;
            out.shape_why = "cannot parse phi incoming pairs";
        }
        for (const std::string& lab : pl.labels) {
            // ★ B1：incoming 可以是**内联续接 label**（`x87p_cont_*` / `st_done_*` / …），
            //   ⛔ 不再强制 `bb_<EA>`；与"实际 IR 前驱集合"的对账见 `checkPhiAgainstIr`。
            if (lab.empty()) {
                out.shape_ok = false;
                out.shape_why = "empty incoming label";
            }
        }
        {
            std::set<std::string> uniq(pl.labels.begin(), pl.labels.end());
            if (uniq.size() != pl.labels.size()) {
                out.shape_ok = false;
                out.shape_why = "duplicate incoming label in one phi line";
            }
        }
        const auto it = first.find(pl.block);
        if (it == first.end()) {
            first.emplace(pl.block, pl.labels);
        } else if (it->second != pl.labels) {
            out.shape_ok = false;
            out.shape_why = "phi lines of the same block disagree on incoming labels";
        }
        out.lines.push_back(std::move(pl));
    }
    return out;
}

int phiCount(const std::string& text) { return static_cast<int>(scanPhis(text).lines.size()); }

std::vector<std::string> phiLabelsOf(const std::string& text, std::uint32_t ea) {
    for (const PhiLine& pl : scanPhis(text).lines)
        if (pl.block == ea) return pl.labels;
    return {};
}

// ---------------------------------------------------------------------------------------
// B1：phi 的 incoming label 必须等于**已发射 IR 的实际前驱**（可能是内联续接 label）。
// ---------------------------------------------------------------------------------------
struct PhiIrCheck {
    bool ok = true;
    std::string why;
};

PhiIrCheck checkPhiAgainstIr(const std::string& text) {
    PhiIrCheck r;
    std::map<std::uint32_t, std::set<std::string>> ir_preds;
    std::string cur_label;
    auto parse_bb = [](const std::string& tok, std::uint32_t* ea) -> bool {
        if (tok.compare(0, 3, "bb_") != 0 || tok.size() <= 3) return false;
        for (std::size_t i = 3; i < tok.size(); ++i) {
            const char c = tok[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                return false;
        }
        *ea = static_cast<std::uint32_t>(std::strtoul(tok.c_str() + 3, nullptr, 16));
        return true;
    };
    for (const std::string& L : splitLines(text)) {
        if (L.empty()) continue;
        if (L[0] != ' ' && L[0] != '\t') {
            if (L.back() == ':') cur_label = L.substr(0, L.size() - 1);
            continue;
        }
        const std::size_t b = L.find_first_not_of(" \t");
        if (b == std::string::npos) continue;
        const std::string ins = L.substr(b);
        if (ins.compare(0, 2, "br") == 0) {
            std::size_t q = 0;
            while ((q = ins.find("label %", q)) != std::string::npos) {
                q += 7;
                std::size_t e = q;
                while (e < ins.size() && ins[e] != ',' && ins[e] != ']' && ins[e] != ' ' &&
                       ins[e] != '\t')
                    ++e;
                std::uint32_t dst = 0;
                if (parse_bb(ins.substr(q, e - q), &dst)) ir_preds[dst].insert(cur_label);
                q = e;
            }
        }
    }
    for (const PhiLine& pl : scanPhis(text).lines) {
        std::set<std::string> got(pl.labels.begin(), pl.labels.end());
        const auto it = ir_preds.find(pl.block);
        const std::set<std::string> real =
            it == ir_preds.end() ? std::set<std::string>() : it->second;
        if (got != real) {
            r.ok = false;
            r.why = "bb_" + hexEa(pl.block) + " phi={";
            bool first = true;
            for (const std::string& x : got) {
                r.why += (first ? "" : ",") + x;
                first = false;
            }
            r.why += "} IR={";
            first = true;
            for (const std::string& x : real) {
                r.why += (first ? "" : ",") + x;
                first = false;
            }
            r.why += "}";
            return r;
        }
    }
    return r;
}

// ---------------------------------------------------------------------------------------
// 每条夹具的公共检查
// ---------------------------------------------------------------------------------------
struct CaseOut {
    bool ok = false;
    std::string a1;     // `--gpr-ssa`（A only）
    std::string b1;     // `--gpr-ssa --gpr-ssa-join`（Phase 1+2）
    std::string b1nop;  // `--gpr-ssa --gpr-ssa-join --no-gpr-ssa-phi`（Phase 1）
};

CaseOut runCase(const char* tag, const std::vector<GenComponent>& comps,
                const std::set<std::uint32_t>& entries, const GenStructure& structure,
                const std::set<std::uint32_t>& dropped = std::set<std::uint32_t>()) {
    using namespace lift_test;
    CaseOut r;
    Switches a;
    a.ssa = true;
    Switches b;
    b.ssa = true;
    b.join = true;
    b.phi = true;
    Switches bn;
    bn.ssa = true;
    bn.join = true;
    bn.phi = false;
    const EmitOut oa = emitCase(comps, entries, structure, a, dropped);
    const EmitOut ob = emitCase(comps, entries, structure, b, dropped);
    const EmitOut on = emitCase(comps, entries, structure, bn, dropped);
    if (!oa.ok || !ob.ok || !on.ok) {
        std::fprintf(stderr, "FAIL [%s] emitModule 返回 false（生成期硬错；见上面的 GPRSSA-PHI 行）\n",
                     tag);
        LIFT_CHECK(false);
        return r;
    }
    r.ok = true;
    r.a1 = oa.text;
    r.b1 = ob.text;
    r.b1nop = on.text;

    // ⑥ phi OFF（Phase 1）一条 phi 都没有；它不应比 A-only 多 store / 多 load。
    LIFT_CHECK(phiCount(r.b1nop) == 0);
    if (phiCount(r.b1nop) != 0)
        std::fprintf(stderr, "FAIL [%s] --no-gpr-ssa-phi 发了 phi\n", tag);
    LIFT_CHECK(countStStores(r.b1nop) <= countStStores(r.a1));
    LIFT_CHECK(countStLoads(r.b1nop) <= countStLoads(r.a1));

    // ④ store 只减不增 / load 只降不升。
    const int s_off = countStStores(r.a1);
    const int s_on = countStStores(r.b1);
    if (s_on > s_off)
        std::fprintf(stderr, "FAIL [%s] store 行数 ON=%d > OFF=%d\n", tag, s_on, s_off);
    LIFT_CHECK(s_on <= s_off);
    const int l_off = countStLoads(r.a1);
    const int l_on = countStLoads(r.b1);
    if (l_on > l_off)
        std::fprintf(stderr, "FAIL [%s] load 行数 ON=%d > OFF=%d\n", tag, l_on, l_off);
    LIFT_CHECK(l_on <= l_off);

    // ③ phi 形状：块首 / 连续 / incoming 非空。
    const PhiScan ps = scanPhis(r.b1);
    if (!ps.shape_ok)
        std::fprintf(stderr, "FAIL [%s] phi 形状：%s（共 %d 条 phi）\n", tag, ps.shape_why.c_str(),
                     static_cast<int>(ps.lines.size()));
    LIFT_CHECK(ps.shape_ok);
    // ③b B1：phi 的 incoming label 集合必须等于**实际 IR 前驱**（含内联续接 label）。
    const PhiIrCheck pic = checkPhiAgainstIr(r.b1);
    if (!pic.ok)
        std::fprintf(stderr, "FAIL [%s] phi label 与实际 IR 前驱不一致：%s\n", tag,
                     pic.why.c_str());
    LIFT_CHECK(pic.ok);

    // ⑤ 除 store / load / GEP 删除与 phi 新增外逐字节相同（`%tN` 规范化后）。
    const std::string na = normalizeTmpNames(stripJoinPhis(stripStAccesses(r.a1)));
    const std::string nb = normalizeTmpNames(stripJoinPhis(stripStAccesses(r.b1)));
    if (na != nb) {
        std::fprintf(stderr, "FAIL [%s] 除 store/load/GEP 删除与 phi 新增外，IR 变了\n", tag);
        // 调试：打印第一处不同。
        const auto la = splitLines(na);
        const auto lb = splitLines(nb);
        for (std::size_t i = 0; i < la.size() || i < lb.size(); ++i) {
            const std::string x = i < la.size() ? la[i] : "<EOF>";
            const std::string y = i < lb.size() ? lb[i] : "<EOF>";
            if (x != y) {
                std::fprintf(stderr, "  first diff line %zu:\n    A: %s\n    B: %s\n", i,
                             x.c_str(), y.c_str());
                break;
            }
        }
    }
    LIFT_CHECK(na == nb);
    return r;
}

GenStructure noS7() {
    GenStructure s;
    s.enabled = false;
    return s;
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "lift-gpr-ssa-phi";
    bool ok = true;
    const GenStructure s7;

    // =====================================================================================
    // #1 两前驱基本形（必须发 phi）：R jcc A / fall B；A: add eax,1; jmp J；B: jmp J；
    //    J: cmp eax,0; jmp K；K: mov eax,7; ret（值在 J 之后被整写覆盖 ⇒ 不需要在 J 出口物化）。
    //    红了 = J 没有 phi（前驱 store 已删、值无处接）/ incoming 不是 {B,A} / A、R 的 EAX store
    //    没删（收益没到）/ J 入口仍 load EAX（phi 没接住）/ phi 不在块首。
    // =====================================================================================
    {
        const std::uint32_t R = 0x420000u, B = R + 11u, A = 0x420100u, J = 0x420200u,
                            K = 0x420300u;
        GenComponent c;
        c.root = R;
        c.entries = {R};
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 1), mkJccImm(R + 5, A)}, true);
        addBlock(&c, B, {mkJmpImm(B, J)}, true);
        addBlock(&c, A, {mkAddImm(A, Reg::EAX, 1), mkJmpImm(A + 6, J)}, true);
        addBlock(&c, J, {mkCmpImm(J, Reg::EAX, 0), mkJmpImm(J + 6, K)}, true);
        addBlock(&c, K, {mkMovImm(K, Reg::EAX, 7), mkRet(K + 5)}, true);
        const CaseOut o = runCase("#1 two-pred", {c}, {R}, s7);
        ok &= o.ok;
        if (o.ok) {
            const auto so = scanSt(o.a1);
            const auto sn = scanSt(o.b1);
            std::printf("#1 bb_%s: OFF store=%s | ON store=%s load=%s | phi=%d\n",
                        hexEa(J).c_str(), slotNames(storeSlots(so, J)).c_str(),
                        slotNames(storeSlots(sn, J)).c_str(), slotNames(loadSlots(sn, J)).c_str(),
                        phiCount(o.b1));
            // R 与 A 的 EAX store：OFF 有、ON 无。
            LIFT_CHECK((storeSlots(so, R) & (1u << 0)) != 0);
            LIFT_CHECK((storeSlots(sn, R) & (1u << 0)) == 0);
            LIFT_CHECK((storeSlots(so, A) & (1u << 0)) != 0);
            LIFT_CHECK((storeSlots(sn, A) & (1u << 0)) == 0);
            // J 只有一条 phi，incoming 恰好两条、按 preds_ 升序。
            LIFT_CHECK(phiCount(o.b1) == 1);
            const std::vector<std::string> labs = phiLabelsOf(o.b1, J);
            const std::set<std::string> want = {"bb_" + hexEa(B), "bb_" + hexEa(A)};
            LIFT_CHECK(std::set<std::string>(labs.begin(), labs.end()) == want);
            if (labs.size() == 2)
                LIFT_CHECK(labs[0] == "bb_" + hexEa(B) && labs[1] == "bb_" + hexEa(A));
            else
                LIFT_CHECK(false);
            // J 的 EAX 入口 load 在 OFF 里存在、ON 里消失（phi 接住）。
            LIFT_CHECK((loadSlots(so, J) & (1u << 0)) != 0);
            LIFT_CHECK((loadSlots(sn, J) & (1u << 0)) == 0);
            // phi 必须是 `bb_J:` 的下一行。
            const auto lines = splitLines(o.b1);
            bool found = false;
            for (std::size_t i = 0; i + 1 < lines.size(); ++i) {
                if (lines[i] == "bb_" + hexEa(J) + ":") {
                    found = true;
                    LIFT_CHECK(lines[i + 1].find(" = phi i32 ") != std::string::npos);
                    break;
                }
            }
            LIFT_CHECK(found);
        }
    }

    // =====================================================================================
    // #2 三前驱：R jcc A / fall B；A jcc C / fall F；F jmp D；C jmp J；D jmp J；B jmp J；
    //    J: cmp eax,0; ret。preds(J) = {B, C, D}。
    //    红了 = phi 不是 3 条 incoming / 用了某个折叠后的 owner / 顺序不是 EA 升序。
    // =====================================================================================
    {
        const std::uint32_t R = 0x421000u, B = R + 11u, A = 0x421100u, F = A + 6u,
                            C = 0x421110u, D = 0x421120u, J = 0x421300u, K = 0x421400u;
        GenComponent c;
        c.root = R;
        c.entries = {R};
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 1), mkJccImm(R + 5, A)}, true);
        addBlock(&c, B, {mkJmpImm(B, J)}, true);
        addBlock(&c, A, {mkJccImm(A, C)}, true);
        addBlock(&c, F, {mkJmpImm(F, D)}, true);
        addBlock(&c, C, {mkJmpImm(C, J)}, true);
        addBlock(&c, D, {mkAddImm(D, Reg::EAX, 7), mkJmpImm(D + 6, J)}, true);
        addBlock(&c, J, {mkCmpImm(J, Reg::EAX, 0), mkJmpImm(J + 6, K)}, true);
        addBlock(&c, K, {mkMovImm(K, Reg::EAX, 7), mkRet(K + 5)}, true);
        const CaseOut o = runCase("#2 three-pred", {c}, {R}, s7);
        ok &= o.ok;
        if (o.ok) {
            const auto sn = scanSt(o.b1);
            std::printf("#2 bb_%s: ON store=%s | phi=%d\n", hexEa(J).c_str(),
                        slotNames(storeSlots(sn, J)).c_str(), phiCount(o.b1));
            LIFT_CHECK(phiCount(o.b1) == 1);
            const std::vector<std::string> labs = phiLabelsOf(o.b1, J);
            const std::set<std::string> want = {"bb_" + hexEa(B), "bb_" + hexEa(C),
                                                "bb_" + hexEa(D)};
            LIFT_CHECK(std::set<std::string>(labs.begin(), labs.end()) == want);
            LIFT_CHECK(labs.size() == 3);
            if (labs.size() == 3)
                LIFT_CHECK(labs[0] == "bb_" + hexEa(B) && labs[1] == "bb_" + hexEa(C) &&
                           labs[2] == "bb_" + hexEa(D));
            LIFT_CHECK((storeSlots(scanSt(o.a1), R) & (1u << 0)) != 0);
            LIFT_CHECK((storeSlots(sn, R) & (1u << 0)) == 0);
        }
    }

    // =====================================================================================
    // #3 退化 jcc（`target == fall`）：P2 是派发入口、P 是 root，两者都 mov eax; jcc/jmp Q；
    //    P 的 jcc 退化（Q == P 的 fall）。`preds_(Q) = {P2, P}` **去重后只有两个**。
    //    红了 = phi 的 incoming 出现 `%bb_P` 两次（按 `exit_targets` 而不是 `preds_` 列）/
    //    label 级校验没有点名 bb_42210B / 生成器直接报 LLVM 非法 phi。
    // =====================================================================================
    {
        const std::uint32_t P2 = 0x422000u, P = 0x422100u, Q = P + 11u;
        GenComponent c;
        c.root = P;
        c.entries = {P, P2};
        addBlock(&c, P2, {mkMovImm(P2, Reg::EAX, 2), mkJmpImm(P2 + 5, Q)}, true);
        // 退化 jcc：target == fall == Q（emitJcc 走 emitEdge ⇒ 只有一条 `br`）。
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJccImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        const CaseOut o = runCase("#4 degenerate-jcc", {c}, {P, P2}, s7);
        ok &= o.ok;
        if (o.ok) {
            const std::vector<std::string> labs = phiLabelsOf(o.b1, Q);
            std::printf("#4 bb_%s: phi=%d incoming:", hexEa(Q).c_str(), phiCount(o.b1));
            for (const std::string& l : labs) std::printf(" %%%s", l.c_str());
            std::printf("\n");
            LIFT_CHECK(phiCount(o.b1) == 1);
            LIFT_CHECK(labs.size() == 2);
            std::set<std::string> uniq(labs.begin(), labs.end());
            LIFT_CHECK(uniq.size() == 2);
            LIFT_CHECK(uniq == std::set<std::string>({"bb_" + hexEa(P2), "bb_" + hexEa(P)}));
            // 两个前驱的 EAX store 都被删（phi 接住）。
            const auto sn = scanSt(o.b1);
            LIFT_CHECK((storeSlots(sn, P2) & (1u << 0)) == 0);
            LIFT_CHECK((storeSlots(sn, P) & (1u << 0)) == 0);
        }
    }

    // =====================================================================================
    // #4 单前驱不发 phi：R: mov eax,1; jmp Q · Q: add eax,1; ret。
    //    红了 = 单前驱块也发 phi（死 phi / 与 A 的 seed 抢入口）。
    // =====================================================================================
    {
        const std::uint32_t R = 0x423000u, Q = 0x423100u;
        GenComponent c;
        c.root = R;
        c.entries = {R};
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 1), mkJmpImm(R + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        const CaseOut o = runCase("#5 single-pred", {c}, {R}, s7);
        ok &= o.ok;
        if (o.ok) {
            LIFT_CHECK(phiCount(o.b1) == 0);
            LIFT_CHECK((loadSlots(scanSt(o.b1), Q) & (1u << 0)) == 0);  // A 的 seed 命中
            LIFT_CHECK((storeSlots(scanSt(o.b1), R) & (1u << 0)) == 0);  // Phase 1 的删除仍在
        }
    }

    // =====================================================================================
    // #5 入口 / hook 目标（`avail == 0`）：P 的 EAX 不能为了 Q 删掉（dispatcher 能从 `%st` 直接
    //    进 Q / 钩子边界）。两种形状都必须零变化、不发 phi。
    //    红了 = P 的 EAX store 被删（直接入口 / 钩子读到旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x424000u, Q = 0x424100u;
        GenComponent c;
        c.root = P;
        c.entries = {P, Q};  // Q 是 D21 形状的派发入口（emit 的 entries 里没有）
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        const CaseOut o = runCase("#6a entry", {c}, {P}, s7);
        ok &= o.ok;
        if (o.ok) {
            LIFT_CHECK(phiCount(o.b1) == 0);
            LIFT_CHECK(o.a1 == o.b1);  // 零变化（逐字节）
            LIFT_CHECK((storeSlots(scanSt(o.b1), P) & (1u << 0)) != 0);
        }
        GenStructure hook = s7;
        hook.hook_eas.insert(Q);
        const CaseOut oh = runCase("#6b hook", {c}, {P, Q}, hook);
        ok &= oh.ok;
        if (oh.ok) {
            LIFT_CHECK(phiCount(oh.b1) == 0);
            LIFT_CHECK(oh.a1 == oh.b1);
            LIFT_CHECK((storeSlots(scanSt(oh.b1), P) & (1u << 0)) != 0);
        }
    }

    // =====================================================================================
    // #6 all-clean join：两臂只 jmp、不写 EAX ⇒ `phi_mask = 0` 把 `avail(J)` 压成 0 ⇒
    //    **零变化**（P 的 EAX store 必须还在、一条 phi 都没有）。
    //    红了 = P 的 store 被删而 J 没有 phi ⇒ J 读到旧值（`--gpr-ssa-join` 上最危险的静默错）。
    //    ★ 变异「phiable 不看 avail」会在这里红（生成期硬错点名 bb_425200）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x425000u, B = P + 11u, A = 0x425100u, J = 0x425200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJccImm(P + 5, A)}, true);
        addBlock(&c, B, {mkJmpImm(B, J)}, true);
        addBlock(&c, A, {mkJmpImm(A, J)}, true);
        addBlock(&c, J, {mkCmpImm(J, Reg::EAX, 0), mkRet(J + 6)}, true);
        const CaseOut o = runCase("#7 all-clean", {c}, {P}, s7);
        ok &= o.ok;
        if (o.ok) {
            LIFT_CHECK(phiCount(o.b1) == 0);
            LIFT_CHECK(o.a1 == o.b1);
            LIFT_CHECK((storeSlots(scanSt(o.b1), P) & (1u << 0)) != 0);
        }
    }

    // =====================================================================================
    // #7 回边（某个前驱 EA > 目标）：R jcc P(root 之后的高地址) / fall P2；两者都到 Q；
    //    Q 的 `pos` 不成立 ⇒ `avail(Q) = 0` ⇒ 零变化、无 phi。
    //    红了 = 只查了"某个前驱 < Q"就发 phi（引用还没发射的名字）。
    // =====================================================================================
    {
        const std::uint32_t R = 0x426000u, P2 = R + 11u, Q = 0x426100u, P = 0x426200u;
        GenComponent c;
        c.root = R;
        c.entries = {R};
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 1), mkJccImm(R + 5, P)}, true);
        addBlock(&c, P2, {mkJmpImm(P2, Q)}, true);
        addBlock(&c, P, {mkJmpImm(P, Q)}, true);
        addBlock(&c, Q, {mkCmpImm(Q, Reg::EAX, 0), mkRet(Q + 6)}, true);
        const CaseOut o = runCase("#8 back-edge", {c}, {R}, s7);
        ok &= o.ok;
        if (o.ok) {
            LIFT_CHECK(phiCount(o.b1) == 0);
            LIFT_CHECK(o.a1 == o.b1);
            LIFT_CHECK((storeSlots(scanSt(o.b1), R) & (1u << 0)) != 0);
        }
    }

    // =====================================================================================
    // #8 `avail(J)` 缺位的 join（另一前驱是 D21 入口、根本没有 EAX）：
    //     R: mov eax,1; jcc B / fall W；W（派发入口）: jmp J；B: add eax,1; jmp J；
    //     J: add eax,2; ret。
    //     `avail(J)` 的 EAX 被"W 的出口没有 EAX"清零 ⇒ B 的 store **不许**删（J 的另一条路
    //     从 `%st` 读到的是旧值，phi 也不许发）。`phi_mask` 会给出 EAX（B/J 都 def），所以这条
    //     专门钉住 **`avail` 本身**，而不是 all-clean。
    //     ★ 变异「phiable 不看 `avail`」在这里当场红：B 的 store 被删、J 需要 phi 但 avail 没有
    //     ⇒ 生成期硬错 `GPRSSA-PHI: bb_42C200 needs a phi for slot 0 but avail has no value`。
    // =====================================================================================
    {
        const std::uint32_t R = 0x42C000u, W = R + 11u, B = 0x42C100u, J = 0x42C200u;
        GenComponent c;
        c.root = R;
        c.entries = {R, W};  // W 是 D21 形状的派发入口（emit 的 entries 里没有）
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 1), mkJccImm(R + 5, B)}, true);
        addBlock(&c, W, {mkJmpImm(W, J)}, true);
        addBlock(&c, B, {mkAddImm(B, Reg::EAX, 1), mkJmpImm(B + 6, J)}, true);
        addBlock(&c, J, {mkAddImm(J, Reg::EAX, 2), mkRet(J + 6)}, true);
        const CaseOut o = runCase("#14 avail-missing", {c}, {R}, s7);
        ok &= o.ok;
        if (o.ok) {
            LIFT_CHECK(phiCount(o.b1) == 0);
            LIFT_CHECK(o.a1 == o.b1);
            LIFT_CHECK((storeSlots(scanSt(o.b1), B) & (1u << 0)) != 0);
            LIFT_CHECK((storeSlots(scanSt(o.b1), R) & (1u << 0)) != 0);
        }
    }

    // =====================================================================================
    // #9 B1 + B2（两个独立分量，同一个夹具）：
    //
    //   ── B2（plain CFG）：R1(root): mov eax,1; jcc P1 / fall B1 · B1: jmp J1 ·
    //      P1: mov eax,2; jcc W1 / fall J1 · Q1(entry): jmp W1 · W1: add eax,3; ret ·
    //      J1: cmp eax,0; jmp U1 · U1: mov eax,7; ret。
    //      B1 是纯 pass-through（没有 store 可抑制）⇒ 旧 `phi_needed_` 永远不会给 J1 置位；
    //      `want = avail & live_true` 必须让 J1 发 phi，否则 R1 删掉的 EAX store 在 R1→B1→J1
    //      这条路上读到旧值。P1 的 store 必须保留（W1 的另一前驱 Q1 是入口、没有 EAX ⇒ avail[W1]=0）。
    //
    //   ── B1（内联续接 label）：R2(root): mov eax,1; jcc P2 / fall B2 · B2: jmp J2 ·
    //      P2: shl [ebx],cl; mov eax,2; jcc W2 / fall J2 · Q2(entry): jmp W2 ·
    //      W2: add eax,3; ret · J2: cmp eax,0; jmp U2 · U2: mov eax,7; ret。
    //      P2→J2 的 `br` 发在 `sh_skip_*` 内联 label 里 ⇒ J2 的 phi incoming 必须是该 label，
    //      ⛔ 不是 `%bb_432200`（后者会让 opt 报 `PHI node entries do not match predecessors`）。
    //      mem-shift 是 observation point ⇒ R2/P2 的 EAX store 都保留（零变化），但 phi 仍要发
    //      （`avail & live_true`），J2 入口不再 load EAX。
    //
    //     红了 = J1 没有 phi（B2 静默丢值）/ J2 的 phi label 是 bb_<P2>（B1 非法 IR）/
    //     R1 的 store 没删 / P1 的 store 被删（W1 读旧值）/ J1/J2 仍 load EAX。
    // =====================================================================================
    {
        const std::uint32_t R1 = 0x430000u, B1 = R1 + 11u, Q1 = 0x430100u, P1 = 0x430200u,
                            J1 = P1 + 11u, U1 = 0x430300u, W1 = 0x430400u;
        const std::uint32_t R2 = 0x432000u, B2 = R2 + 11u, Q2 = 0x432100u, P2 = 0x432200u,
                            J2 = P2 + 14u, U2 = 0x432300u, W2 = 0x432400u;
        GenComponent c1;
        c1.root = R1;
        c1.entries = {R1};
        addBlock(&c1, R1, {mkMovImm(R1, Reg::EAX, 1), mkJccImm(R1 + 5, P1)}, true);
        addBlock(&c1, B1, {mkJmpImm(B1, J1)}, true);
        addBlock(&c1, Q1, {mkJmpImm(Q1, W1)}, true);
        addBlock(&c1, P1, {mkMovImm(P1, Reg::EAX, 2), mkJccImm(P1 + 5, W1)}, true);
        addBlock(&c1, W1, {mkAddImm(W1, Reg::EAX, 3), mkRet(W1 + 6)}, true);
        addBlock(&c1, J1, {mkCmpImm(J1, Reg::EAX, 0), mkJmpImm(J1 + 6, U1)}, true);
        addBlock(&c1, U1, {mkMovImm(U1, Reg::EAX, 7), mkRet(U1 + 5)}, true);
        GenComponent c2;
        c2.root = R2;
        c2.entries = {R2, Q2};
        addBlock(&c2, R2, {mkMovImm(R2, Reg::EAX, 1), mkJccImm(R2 + 5, P2)}, true);
        addBlock(&c2, B2, {mkJmpImm(B2, J2)}, true);
        addBlock(&c2, Q2, {mkJmpImm(Q2, W2)}, true);
        addBlock(&c2, P2, {mkShiftMemCl(P2, Reg::EBX), mkMovImm(P2 + 3, Reg::EAX, 2),
                           mkJccImm(P2 + 8, W2)},
                 true);
        addBlock(&c2, W2, {mkAddImm(W2, Reg::EAX, 3), mkRet(W2 + 6)}, true);
        addBlock(&c2, J2, {mkCmpImm(J2, Reg::EAX, 0), mkJmpImm(J2 + 6, U2)}, true);
        addBlock(&c2, U2, {mkMovImm(U2, Reg::EAX, 7), mkRet(U2 + 5)}, true);
        const CaseOut o = runCase("#9 b1+b2", {c1, c2}, {R1, R2, Q2}, s7);
        ok &= o.ok;
        if (o.ok) {
            // B2：J1 必须有 phi（B1 是 pass-through、没人抑制 store）。
            const std::vector<std::string> l1 = phiLabelsOf(o.b1, J1);
            LIFT_CHECK(phiCount(o.b1) == 2);  // J1 + J2
            LIFT_CHECK(std::set<std::string>(l1.begin(), l1.end()) ==
                       std::set<std::string>({"bb_" + hexEa(B1), "bb_" + hexEa(P1)}));
            LIFT_CHECK((storeSlots(scanSt(o.a1), R1) & (1u << 0)) != 0);
            LIFT_CHECK((storeSlots(scanSt(o.b1), R1) & (1u << 0)) == 0);
            LIFT_CHECK((storeSlots(scanSt(o.b1), P1) & (1u << 0)) != 0);
            LIFT_CHECK((loadSlots(scanSt(o.a1), J1) & (1u << 0)) != 0);
            LIFT_CHECK((loadSlots(scanSt(o.b1), J1) & (1u << 0)) == 0);
            // B1：J2 的 phi 里必须有一条实际内联 label（sh_skip_*），⛔ 不能是 bb_<P2>。
            const std::vector<std::string> l2 = phiLabelsOf(o.b1, J2);
            bool has_inline = false, has_bb_p2 = false;
            for (const std::string& l : l2) {
                if (l.compare(0, 8, "sh_skip_") == 0) has_inline = true;
                if (l == "bb_" + hexEa(P2)) has_bb_p2 = true;
            }
            std::printf("#9 J2 incoming:");
            for (const std::string& l : l2) std::printf(" %%%s", l.c_str());
            std::printf("\n");
            LIFT_CHECK(std::set<std::string>(l2.begin(), l2.end()) ==
                       std::set<std::string>({"bb_" + hexEa(B2), "sh_skip_0"}));
            LIFT_CHECK(has_inline);
            LIFT_CHECK(!has_bb_p2);
            LIFT_CHECK((storeSlots(scanSt(o.a1), R2) & (1u << 0)) != 0);
            LIFT_CHECK((storeSlots(scanSt(o.b1), R2) & (1u << 0)) != 0);  // 观察点 ⇒ 保留
            LIFT_CHECK((loadSlots(scanSt(o.a1), J2) & (1u << 0)) != 0);
            LIFT_CHECK((loadSlots(scanSt(o.b1), J2) & (1u << 0)) == 0);
        }
    }

    LIFT_CHECK(ok);
    return lift_test::finish("lift-gpr-ssa-phi");
}
