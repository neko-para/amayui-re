// emulator-lift · **region B Phase 1 守卫**：`--gpr-ssa-join`（单前驱块出口 store 删除，不落 phi）
//
// ★ 判据（红了意味着什么）：
//   ① **B 的 diff 只许少 `store i32 …, ptr %tN, align 4` 行**：把 `%st` store 行从 A-only 与
//      A+B 两份 IR 里都摘掉之后，**其余文本逐字节相同**（临时名 / 标签序 / br / call / ret 一字不差）；
//      任何**新增**的行（含 phi / load / GEP / store）当场红。
//   ② **store 只减不增**：全局 `%st` store 行数 A+B ≤ A；且 slot 8（EFLAGS@+32）逐块条数相等
//      （**Phase 1 绝不碰 slot 8**）。
//   ③ **`S1B1 == S0B1` 逐字节相同**（S1 的删除集合是 B 的子集）：这条把"B 的判据不受 S1 mask 影响"
//      钉死；同时它也是 `S1 ⊆ B` 的定理检查。
//   ④ 每条夹具的逐块 `%st` store 槽集合与期望一致（删对了块 / 删对了槽 / 值在目标块从 seed 拿，
//      不是被静默丢掉）。
//   ⑤ 缺省（不传开关）与显式 OFF 逐字节相同；`--gpr-ssa-join` 不带 `--gpr-ssa` ⇒
//      `emitModule` 返回 false（CLI 侧是 exit 2，同一口径）。
//
// ★ 为什么必须有这条（⛔ 不是风格检查）：被删的 store 读的是"在下游死掉"的值 ⇒ guest 可见语义
//   逐位相同，运行期指纹全绿，唯一会变的就是"哪一块还写 `%st`"。而删错一条（值其实活着，
//   或下游从 `%st` 读旧值）是**静默**错，只能靠 IR 文本的槽集合与"只删行"判据抓。
//
// ★ 34 条夹具（21 个形状 + 13 个观察面核对；全部合成 `GenComponent`，0 条真实数据指令，pure 档）：
//   ① 基本链：P 出口的 store 消失、Q 入口不读 `%st`、store 行数只减不增
//   ② seed 链：P 跳过 → 值沿 seed 走两跳 → 在"自己整写"的 R 出口物化
//   ③ 后继块**中途**宿主调用（复审的静默反例：调用前必须有值）
//   ④ `stopped_mid` 作观察点
//   ⑤ 后继是 hook / shim / intrinsic / dropped
//   ⑥ 前驱屏障之后的 def（`predef` / `postdef` 两个方向）
//   ⑦ 后向边（`pos[p] > pos[q]`）⇒ 零变化
//   ⑧ 入口块（D21 形状）/ `--no-s7` ⇒ 零变化
//   ⑨/⑩ 菱形：值在 join 处死掉 ⇒ 可删且**不得 1→2**；值在 join 处活着 ⇒ 零变化
//   ⑪ join 不带 ssa ⇒ `emitModule` 返回 false
//   ⑫/⑬/⑭ **invalidate 类**（div / mem-shift（**寄存器计数**）/ cmpxchg）⇒ 零变化（`exit_cache`）
//   ⑮ div 的 **`#DE`** 作块内观察点（div 之后整写）⇒ 零变化
//   ⑯ 宿主调用在 Q 的**后继**（`esc` 逐级回传）⇒ 零变化
//   ⑰ **≥3 跳 seed 链**（P→Q→R→S）⇒ P 删 1 条、S 物化
//   ⑱ **`rep` 块**（`@lift_rep_bulk` 读整份 `%st`）⇒ 零变化
//   ⑲ **invalidate + 先读后写**（`cmpxchg [ecx],edx; add ebx,1`）⇒ 零变化（位置语义 blocker）
//   ⑳ 对照：同 invalidate 但 **先整写** EBX ⇒ P 的 store 可删（不能一律 deny）
//   ㉑ **SSE 对齐 base + 后置 def**（`movdqa xmm0,[ebx]`）⇒ 零变化（观察面表：Sse）
//   ㉒ **观察面核对表**：div / atomic-gate / x87-helper / rep×4 / shl-mem-cl / shld-mem-cl /
//      cmpxchg-mem / sse / hlt / call 各一个最小形状 ⇒ P 的 store 必须保留
//      （★ 2026-12-04：`lift_one(rcl)` 换成 `xchg [mem]` 的 C2 闸 —— 两者都是"块中途停机"观察点）
//
// ★ 档位 = **pure**（顶层无条件 `add_test`，AGENTS.md §12.4）：合成输入、毫秒级。
// ★ 变异：`tools/mutate-check.mjs` 的两条
//   「region-B：free 的 join 活性放宽（去掉 `live_true` 检查）」⇒ ⑩ 红并点名 bb_409000；
//   「region-B：esc 的块内观察点（obs_all）不按 ALL」⇒ ③/④ 红并点名 bb_403000。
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
#include "core/insn.h"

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

Insn mkHlt(std::uint32_t ea) { return mkInsn(ea, 1, Op::Hlt); }

Insn mkRet(std::uint32_t ea) { return mkInsn(ea, 1, Op::Ret); }

// x87 超越函数 ⇒ `emitX87HelperCall`：块**中途**的宿主调用（`syncBeforeHostCall`）。
Insn mkFsin(std::uint32_t ea) { return mkInsn(ea, 2, Op::Fsin); }

// ★ 2026-12-04：`xchg [mem], reg` 的 **C2 原子闸**（`emitAtomicGate` ⇒ 块中途
//   `lift_stop(kLiftStopAtomic)`）—— 替换原来的 `rcl`（`lift_one`）观察点：
//   `lift_one` 与 `Rcl` 都已拆除，而"块中途停机观察点"这个形状仍然存在（闸的就是它）。
Insn mkXchgMem(std::uint32_t ea, Reg base) {
    Insn in = mkInsn(ea, 2, Op::Xchg);
    in.ops[0].kind = OpKind::Mem;
    in.ops[0].size = 4;
    in.ops[0].mem.base = base;
    in.ops[0].mem.size = 4;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].reg = base;
    in.ops[1].size = 4;
    return in;
}

// `div r`：块内 `flushRegs()` + `invalidateRegs()`（**非 host**），三条 `#DE` 出口是块中途
// `lift_stop`（dump `cpu.r`；`%st` 是它的别名）⇒ 复审 blocker 的形状。
Insn mkDivReg(std::uint32_t ea, Reg r) {
    Insn in = mkInsn(ea, 2, Op::Div);
    in.ops[0].kind = OpKind::Reg;
    in.ops[0].reg = r;
    in.ops[0].size = 4;
    return in;
}

// `shl dword [base], cl`（**寄存器计数**）：`emitShiftReg` 的 mem 目的 ⇒ 块内
// `invalidateRegs()`（非 host，不进 `esc`）。★ 立即数计数 `c==0` 早退、`emitShift` 走 `writeDest`
// **不** invalidate（那是模型过近似）；要测真 invalidate 必须用寄存器计数。
Insn mkShiftMemCl(std::uint32_t ea, Reg base) {
    Insn in = mkInsn(ea, 3, Op::Shl);
    in.ops[0].kind = OpKind::Mem;
    in.ops[0].size = 4;
    in.ops[0].mem.base = base;
    in.ops[0].mem.size = 4;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].reg = Reg::ECX;  // CL
    in.ops[1].size = 1;
    return in;
}

// `cmpxchg dword [base], src`：mem 目的 ⇒ 块内 `invalidateRegs()`（非 host）。
Insn mkCmpxchgMem(std::uint32_t ea, Reg base, Reg src) {
    Insn in = mkInsn(ea, 3, Op::Cmpxchg);
    in.ops[0].kind = OpKind::Mem;
    in.ops[0].size = 4;
    in.ops[0].mem.base = base;
    in.ops[0].mem.size = 4;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].reg = src;
    in.ops[1].size = 4;
    return in;
}

// `rep stos`：`emitString` 先 `syncBeforeHostCall()` 再 `call @lift_rep_bulk(…, ptr %cpu, …)`
// ⇒ 块内"读全部"的观察点（宿主 helper 读整份 `cpu.r[]` = `%st`）。
Insn mkRepStos(std::uint32_t ea) {
    Insn in = mkInsn(ea, 2, Op::Stos);
    in.rep = 0xF3;
    in.opsz = 4;
    return in;
}

Insn mkRepOp(std::uint32_t ea, Op op) {
    Insn in = mkInsn(ea, 2, op);
    in.rep = 0xF3;
    in.opsz = 4;
    return in;
}

// `shld dword [base], ecx, cl`（寄存器计数）⇒ `emitShldShrd` 的 mem 目的分支 + invalidate。
// ⚠ emitter 把 op1 同时当 count 与 source 读（既有实现；夹具只关心观察面形状）。
Insn mkShldMemCl(std::uint32_t ea, Reg base) {
    Insn in = mkInsn(ea, 3, Op::Shld);
    in.ops[0].kind = OpKind::Mem;
    in.ops[0].size = 4;
    in.ops[0].mem.base = base;
    in.ops[0].mem.size = 4;
    in.ops[1].kind = OpKind::Reg;
    in.ops[1].reg = Reg::ECX;
    in.ops[1].size = 1;
    return in;
}

Insn mkCallImm(std::uint32_t ea, std::uint32_t target) {
    Insn in = mkInsn(ea, 5, Op::Call);
    in.ops[0].kind = OpKind::Imm;
    in.ops[0].size = 4;
    in.ops[0].imm = rel32(ea, 5, target);
    return in;
}

// `movdqa xmm0, [base]`：`emitSse` 的对齐闸门 → 对齐时 `invalidateRegs()`、不对齐 `sse_bad`
// → `lift_stop`（dump `cpu.r`）。复审 probe H 的形状。
Insn mkMovdqaLoad(std::uint32_t ea, Reg base) {
    Insn in = mkInsn(ea, 4, Op::Sse);
    in.sse = lift::SseOp::Movdqa;
    in.ops[0].kind = OpKind::Xmm;
    in.ops[0].vec = 0;
    in.ops[0].size = 16;
    in.ops[1].kind = OpKind::Mem;
    in.ops[1].size = 16;
    in.ops[1].mem.base = base;
    in.ops[1].mem.size = 16;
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
    bool live_flush = false;
    bool ssa = false;
    bool join = false;
    bool explicit_off = false;  // 只用于"缺省 == 显式 OFF"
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
    target.gpr_live_flush = sw.live_flush;
    target.gpr_ssa = sw.ssa;
    target.gpr_ssa_join = sw.join;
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

// 逐 label 的 `%st` 槽集合。★ GEP 表只在**块首**（`bb_*`）清 —— 内联子块
// （`x87p_*` / `s7_*` / `dv_*` / `st_*` / `cx*` …）共享所属 guest 块的 `st_gep_`。
struct LabelScan {
    std::uint8_t stores = 0;  // slot 0..7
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
            if (endp != L.c_str() + at + gneedle.size() && off >= 0) gep[name] = static_cast<int>(off / 4);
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
            else if (it->second < 8) out[cur].stores = static_cast<std::uint8_t>(out[cur].stores | (1u << it->second));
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

int countStStores(const std::string& text) {
    int n = 0;
    for (const auto& kv : scanSt(text)) n += kv.second.slot8;
    for (const auto& kv : scanSt(text)) {
        const std::uint8_t m = kv.second.stores;
        for (int i = 0; i < 8; ++i)
            if (m & (1u << i)) ++n;
    }
    return n;
}

int countStLoads(const std::string& text) {
    int n = 0;
    for (const auto& kv : scanSt(text)) {
        for (int i = 0; i < 8; ++i)
            if (kv.second.loads & (1u << i)) ++n;
    }
    return n;
}

// 摘掉所有 `%st` 的 `store i32 …, align 4` 行（地址可以是 `%tN`；用同一份 scan 的 GEP 判定）。
std::string stripStStores(const std::string& text) {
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
        bool drop = false;
        if (L.compare(0, 11, "  store i32") == 0 && L.find(", align 4") != std::string::npos) {
            const std::size_t p = L.find(", ptr ");
            if (p != std::string::npos) {
                const std::size_t lo = p + 6;
                const std::size_t hi = L.find(',', lo);
                drop = gep.count(L.substr(lo, hi == std::string::npos ? hi : hi - lo)) != 0;
            }
        }
        if (!drop) {
            const std::string gneedle = " = getelementptr i8, ptr %st, i64 ";
            const std::size_t at = L.find(gneedle);
            if (at != std::string::npos) {
                const std::size_t b = L.find_first_not_of(" \t");
                const std::string name = L.substr(b, at - b);
                char* endp = nullptr;
                const long long off = std::strtoll(L.c_str() + at + gneedle.size(), &endp, 10);
                if (endp != L.c_str() + at + gneedle.size() && off >= 0)
                    gep[name] = static_cast<int>(off / 4);
            }
        }
        if (!drop) {
            out += L;
            out += '\n';
        }
    }
    return out;
}

struct Expect {
    std::uint32_t ea = 0;
    int off_store = -1;  // A-only 的 store 槽数（-1 = 不检查）
    int on_store = -1;   // A+B 的 store 槽数
    int on_load = -1;    // A+B 的 load 槽数
};

bool runBi(const char* tag, const std::vector<GenComponent>& comps,
           const std::set<std::uint32_t>& entries, const GenStructure& structure,
           const std::vector<Expect>& expects, bool expect_join_removals,
           const std::set<std::uint32_t>& dropped = std::set<std::uint32_t>()) {
    using namespace lift_test;
    bool ok = true;
    const Switches s00;
    Switches s00x;
    s00x.explicit_off = true;
    Switches a1;
    a1.ssa = true;
    Switches a1b1;
    a1b1.ssa = true;
    a1b1.join = true;
    Switches sw_s1a1;
    sw_s1a1.live_flush = true;
    sw_s1a1.ssa = true;
    Switches sw_s1a1b1;
    sw_s1a1b1.live_flush = true;
    sw_s1a1b1.ssa = true;
    sw_s1a1b1.join = true;

    const EmitOut s0a0 = emitCase(comps, entries, structure, s00, dropped);
    const EmitOut s0a0x = emitCase(comps, entries, structure, s00x, dropped);
    const EmitOut s0a1 = emitCase(comps, entries, structure, a1, dropped);
    const EmitOut s0b1 = emitCase(comps, entries, structure, a1b1, dropped);
    const EmitOut s1a1 = emitCase(comps, entries, structure, sw_s1a1, dropped);
    const EmitOut s1b1 = emitCase(comps, entries, structure, sw_s1a1b1, dropped);
    if (!s0a0.ok || !s0a0x.ok || !s0a1.ok || !s0b1.ok || !s1a1.ok || !s1b1.ok) {
        std::fprintf(stderr, "FAIL [%s] emitModule 返回 false（生成期硬错）\n", tag);
        return false;
    }
    LIFT_CHECK(s0a0.text == s0a0x.text);
    if (s0a0.text != s0a0x.text)
        std::fprintf(stderr, "FAIL [%s] 缺省与显式 OFF 不是逐字节相同\n", tag);
    // ③ S1B1 == S0B1（逐字节）
    LIFT_CHECK(s1b1.text == s0b1.text);
    if (s1b1.text != s0b1.text)
        std::fprintf(stderr, "FAIL [%s] S1B1 与 S0B1 不是逐字节相同（B 的判据被 S1 mask 影响了）\n",
                     tag);
    // ① B 只删 `%st` store 行：摘掉 store 行之后逐字节相同
    const std::string a1_wo = stripStStores(s0a1.text);
    const std::string b1_wo = stripStStores(s0b1.text);
    LIFT_CHECK(a1_wo == b1_wo);
    if (a1_wo != b1_wo)
        std::fprintf(stderr, "FAIL [%s] B ON 的非 store 行变了（只许删 store 行）\n", tag);
    // ② store 只减不增 + slot-8 不变 + load 不增
    const int sa1 = countStStores(s0a1.text);
    const int sb1 = countStStores(s0b1.text);
    if (expect_join_removals) {
        LIFT_CHECK(sb1 < sa1);
        if (sb1 >= sa1)
            std::fprintf(stderr, "FAIL [%s] 期望 B 删掉 store，但 OFF=%d ON=%d\n", tag, sa1, sb1);
    } else {
        LIFT_CHECK(sb1 == sa1);
        if (sb1 != sa1)
            std::fprintf(stderr, "FAIL [%s] 期望零变化，但 store 行 OFF=%d ON=%d\n", tag, sa1, sb1);
    }
    LIFT_CHECK(countStLoads(s0b1.text) <= countStLoads(s0a1.text));
    if (countStLoads(s0b1.text) > countStLoads(s0a1.text))
        std::fprintf(stderr, "FAIL [%s] B 新增了 `%%st` load 行\n", tag);
    // slot 8 逐标签条数相等
    {
        const auto ma = scanSt(s0a1.text);
        const auto mb = scanSt(s0b1.text);
        std::set<std::string> labels;
        for (const auto& kv : ma) labels.insert(kv.first);
        for (const auto& kv : mb) labels.insert(kv.first);
        for (const std::string& lab : labels) {
            const int a = ma.count(lab) ? ma.at(lab).slot8 : 0;
            const int b = mb.count(lab) ? mb.at(lab).slot8 : 0;
            if (a != b)
                std::fprintf(stderr, "FAIL [%s] %s slot-8 store 条数变了：OFF=%d ON=%d\n", tag,
                             lab.c_str(), a, b);
            LIFT_CHECK(a == b);
        }
    }
    // ④ 逐块槽集合
    const auto ma = scanSt(s0a1.text);
    const auto mb = scanSt(s0b1.text);
    for (const Expect& e : expects) {
        const int os = [&] {
            const std::uint8_t m = storeSlots(ma, e.ea);
            int n = 0;
            for (int i = 0; i < 8; ++i) n += (m >> i) & 1;
            return n;
        }();
        const int ns = [&] {
            const std::uint8_t m = storeSlots(mb, e.ea);
            int n = 0;
            for (int i = 0; i < 8; ++i) n += (m >> i) & 1;
            return n;
        }();
        const int nl = [&] {
            const std::uint8_t m = loadSlots(mb, e.ea);
            int n = 0;
            for (int i = 0; i < 8; ++i) n += (m >> i) & 1;
            return n;
        }();
        std::printf("%s bb_%s: OFF store=%s | ON store=%s load=%s\n", tag, hexEa(e.ea).c_str(),
                    slotNames(storeSlots(ma, e.ea)).c_str(),
                    slotNames(storeSlots(mb, e.ea)).c_str(),
                    slotNames(loadSlots(mb, e.ea)).c_str());
        if (e.off_store >= 0 && os != e.off_store) {
            std::fprintf(stderr, "FAIL [%s] bb_%s OFF store 槽数 %d != %d\n", tag,
                         hexEa(e.ea).c_str(), os, e.off_store);
            ok = false;
        }
        if (e.on_store >= 0 && ns != e.on_store) {
            std::fprintf(stderr, "FAIL [%s] bb_%s ON store 槽数 %d != %d（删错块/漏删）\n", tag,
                         hexEa(e.ea).c_str(), ns, e.on_store);
            ok = false;
        }
        if (e.on_load >= 0 && nl != e.on_load) {
            std::fprintf(stderr, "FAIL [%s] bb_%s ON load 槽数 %d != %d（seed 没接住/值被丢）\n",
                         tag, hexEa(e.ea).c_str(), nl, e.on_load);
            ok = false;
        }
    }
    LIFT_CHECK(ok);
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
    g_current_case = "lift-gpr-ssa-join";
    bool ok = true;
    const GenStructure s7;  // 缺省 = structure.enabled = true

    // =====================================================================================
    // ① 基本链：P→Q→R（全单前驱）+ 入口 sink E。
    //    P = mov eax,1; mov ebx,2; jmp Q · Q = add eax,1; jmp R · R = add ebx,1; jmp E · E = ret
    //    B：P 的 EAX/EBX 两条 exit store 消失；Q 的 EAX（自己的新值）与 R 的 EBX、E 的 ESP 照旧。
    //    红了 = P 没删（收益没到）/ Q 的 EAX store 丢了（值死）/ 新增行 / slot-8 变了。
    // =====================================================================================
    {
        const std::uint32_t P = 0x401000u, Q = 0x401100u, R = 0x401200u, E = 0x401300u;
        GenComponent c;
        c.root = P;
        c.entries = {P, E};
        addBlock(&c, P,
                 {mkMovImm(P, Reg::EAX, 1), mkMovImm(P + 5, Reg::EBX, 2), mkJmpImm(P + 10, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkJmpImm(Q + 6, R)}, true);
        addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkJmpImm(R + 6, E)}, true);
        addBlock(&c, E, {mkRet(E)}, true);
        std::vector<Expect> ex = {
            {P, 2, 0, 0},   // P：{EAX,EBX} → {}（B 的两条删除）
            {Q, 1, 1, 0},   // Q：EAX（自己的新值）保留；EBX 的 seed 值在 Q 出口死掉
            {R, 1, 1, 0},   // R：EBX（自己的新值）
            {E, 1, 1, 1},   // E：ESP（ret 弹返回地址）
        };
        ok &= runBi("#1 chain", {c}, {P, E}, s7, ex, true);
    }

    // =====================================================================================
    // ② dirty / seed 链：P 跳过 EAX · Q 不碰它 · R 自己整写 EAX。
    //    B 后 P 的 EAX store 消失；Q **不**读 `%st`（值从 P 的出口快照沿 seed 传到 R）；
    //    R 的 EAX store 照旧（它自己的新值必须在 ret 前物化）。
    //    红了 = R 出现 EAX 的 `%st` load（seed 链断 / 快照没带值）/ R 的 store 丢了（值被丢）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x402000u, Q = 0x402100u, R = 0x402200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkJmpImm(Q, R)}, true);
        addBlock(&c, R, {mkAddImm(R, Reg::EAX, 1), mkRet(R + 6)}, true);
        std::vector<Expect> ex = {
            {P, 1, 0, 0},   // P：EAX 删除
            {Q, 0, 0, 0},   // Q：无 store、**无 load**（seed 命中）
            {R, 2, 2, 1},   // R：EAX store + ret 的 ESP store；只剩 ESP load
        };
        ok &= runBi("#2 seed-chain", {c}, {P}, s7, ex, true);
    }

    // =====================================================================================
    // ③ 后继块**中途宿主调用**（复审的静默反例）：Q 的 `fsin` 是 `syncBeforeHostCall()`；
    //    宿主读整份 `%st`。P 的 EAX 必须在调用前就已经在 `%st` 里 ⇒ **B 一条都不许删**。
    //    红了 = P 的 EAX store 消失 ⇒ 宿主调用读到旧值（静默错）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x403000u, Q = 0x403100u, R = 0x403200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkFsin(Q), mkJmpImm(Q + 2, R)}, true);
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 7), mkRet(R + 5)}, true);
        std::vector<Expect> ex = {
            {P, 1, 1, 0},   // ★ 零变化：P 的 EAX store 必须还在
            {Q, 0, 0, -1},
            {R, 2, 2, -1},
        };
        ok &= runBi("#3 mid-host-call", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ④ `stopped_mid` 作观察点：P 的非末条是 hlt ⇒ `emitStop` 的 `syncBeforeHostCall()` 读
    //    整份 `%st`；X 的 EAX 必须在 stop 之前落盘 ⇒ 零变化。
    //    红了 = X 的 EAX store 消失 ⇒ 停机现场读到旧值。
    // =====================================================================================
    {
        const std::uint32_t X = 0x404000u, P = 0x404100u, Q = 0x404200u;
        GenComponent c;
        c.root = X;
        c.entries = {X};
        addBlock(&c, X, {mkMovImm(X, Reg::EAX, 1), mkJmpImm(X + 5, P)}, true);
        addBlock(&c, P, {mkHlt(P), mkJmpImm(P + 1, Q)}, true);
        addBlock(&c, Q, {mkRet(Q)}, true);
        std::vector<Expect> ex = {
            {X, 1, 1, 0},  // ★ 零变化
            {P, -1, -1, -1},
            {Q, -1, -1, -1},
        };
        ok &= runBi("#4 stopped-mid", {c}, {X}, s7, ex, false);
    }

    // =====================================================================================
    // ⑤ 后继是 hook / shim / intrinsic / dropped：都不能 seed/phi ⇒ 零变化。
    //    （hook Q 在 `c.entries` 里 —— `emitBodies` 要求钩子 EA 是派发入口。）
    // =====================================================================================
    {
        const std::uint32_t P = 0x405000u, Q = 0x405100u;
        GenComponent c;
        c.root = P;
        c.entries = {P, Q};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkRet(Q)}, true);
        GenStructure hook = s7;
        hook.hook_eas.insert(Q);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {Q, 1, 1, 1}};
        ok &= runBi("#5a hook", {c}, {P, Q}, hook, ex, false);
        GenStructure shim = s7;
        shim.shim_begin = Q;
        shim.shim_end = Q + 0x10;
        ok &= runBi("#5b shim", {c}, {P, Q}, shim, ex, false);
        // intrinsic 根必须是**单元根**（`lintr_entry_<root>` 只从派发边界的根进：U switch 根 case /
        // D entry_pdabi 根分支）。
        GenComponent ci;
        ci.root = Q;
        ci.entries = {P, Q};
        addBlock(&ci, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&ci, Q, {mkRet(Q)}, true);
        GenStructure intr = s7;
        intr.intrinsic_roots.emplace(Q, "memcpy");
        std::vector<Expect> exi = {{P, 1, 1, 0}, {Q, -1, -1, -1}};
        ok &= runBi("#5c intrinsic", {ci}, {P, Q}, intr, exi, false);
        // dropped：Q 没有块（边落空 ⇒ 保守 deny boundary）。
        GenComponent cd;
        cd.root = P;
        cd.entries = {P};
        addBlock(&cd, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        std::vector<Expect> exd = {{P, 1, 1, 0}};
        ok &= runBi("#5d dropped", {cd}, {P}, s7, exd, false, {Q});
    }

    // =====================================================================================
    // ⑥ 前驱屏障之后的 def：
    //   (a) `predef`：P 的**第一个**宿主调用之前没有写 EAX，EAX 在调用**之后**才被写 ⇒
    //       屏障要看见的是 X 的旧值 ⇒ X 的 store 必须保留（零变化）。
    //   (b) `postdef`：P 在屏障**之前**整写 EAX（`predef` 含它）⇒ 屏障看见的是新值、旧 store 死 ⇒
    //       X 的 EAX store 可以删（正向删除）。
    //   红了 = (a) 删了 X 的 store（屏障读旧值）/(b) 没删（白丢收益）。
    //   ★ 2026-12-04：原来 (b) 的屏障用 `rcl`（`lift_one`：宿主调用 + `invalidateRegs`）。`lift_one`
    //     已拆除、`Rcl` 改成生成期硬失败 ⇒ 换成 `rep stos`（`emitString`：`syncBeforeHostCall()` +
    //     `@lift_rep_bulk` + `invalidateRegs()`）。**等价性**：本用例要的是"屏障既把 `%st` 交出去、
    //     又把块内寄存器缓存作废"（Q 因此必须重新 load EAX，期望 `{Q,2,2,2}`）；`rep` 与 `lift_one`
    //     在这两条判据上同形，`fsin` 只满足前者（不 invalidate）⇒ 用 `rep` 才保持原断言形状。
    // =====================================================================================
    {
        const std::uint32_t X = 0x406000u, P = 0x406100u, Q = 0x406200u;
        {
            GenComponent c;
            c.root = X;
            c.entries = {X};
            addBlock(&c, X, {mkMovImm(X, Reg::EAX, 1), mkJmpImm(X + 5, P)}, true);
            addBlock(&c, P, {mkFsin(P), mkMovImm(P + 2, Reg::EAX, 2), mkJmpImm(P + 7, Q)}, true);
            addBlock(&c, Q, {mkMovImm(Q, Reg::EAX, 7), mkRet(Q + 5)}, true);
            std::vector<Expect> ex = {{X, 1, 1, 0}};
            ok &= runBi("#6a predef", {c}, {X}, s7, ex, true);
        }
        {
            GenComponent c;
            c.root = X;
            c.entries = {X};
            addBlock(&c, X, {mkMovImm(X, Reg::EAX, 1), mkJmpImm(X + 5, P)}, true);
            addBlock(&c, P, {mkMovImm(P, Reg::EAX, 2), mkRepStos(P + 5), mkJmpImm(P + 7, Q)}, true);
            addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
            std::vector<Expect> ex = {{X, 1, 0, 0}, {P, -1, -1, -1}, {Q, 2, 2, 2}};
            ok &= runBi("#6b postdef", {c}, {X}, s7, ex, true);
        }
    }

    // =====================================================================================
    // ⑦ 后向边（`pos[p] > pos[q]`）：P（root，EA 大）跳到更早的 Q ⇒ 快照还不存在 / 不能 seed
    //    ⇒ **零变化**（P 的 EAX store 必须还在）。
    // =====================================================================================
    {
        const std::uint32_t Q = 0x407100u, P = 0x407200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {Q, 2, 2, 2}};
        ok &= runBi("#7 backward", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ⑧ 入口块（D21 形状：Q 在 `comp.entries`、不在 `emitModule` 的 entries）⇒ 派发器能直接
    //    进 Q ⇒ 不许 seed / 不许删；`--no-s7` ⇒ 整段 B 关。
    // =====================================================================================
    {
        const std::uint32_t P = 0x408000u, Q = 0x408100u;
        GenComponent c;
        c.root = P;
        c.entries = {P, Q};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkAddImm(Q, Reg::EAX, 1), mkRet(Q + 6)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {Q, 2, 2, 2}};
        ok &= runBi("#8a d21-entry", {c}, {P}, s7, ex, false);
        ok &= runBi("#8b no-s7", {c}, {P}, noS7(), ex, false);
    }

    // =====================================================================================
    // ⑨ 菱形（值在 join 处**死掉**）：P jcc Q/Z，两臂都到多前驱 J；J 先整写 EAX 再 ret。
    //    ⇒ P 的 EAX store 可以删（J 的整写覆盖它），且**不得 1→2**（两臂各写一次）。
    //    红了 = P 没删 / 新出现 store（菱形复制）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x409000u, Q = 0x409100u, Z = 0x40900Bu, J = 0x409200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJccImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkJmpImm(Q, J)}, true);
        addBlock(&c, Z, {mkJmpImm(Z, J)}, true);
        addBlock(&c, J, {mkMovImm(J, Reg::EAX, 2), mkRet(J + 5)}, true);
        std::vector<Expect> ex = {{P, 1, 0, 0}, {Q, 0, 0, 0}, {Z, 0, 0, 0}, {J, 2, 2, 1}};
        ok &= runBi("#9 diamond-dead", {c}, {P}, s7, ex, true);
    }

    // =====================================================================================
    // ⑩ 菱形（值在 join 处**活着**）：J 先读 EAX、再经 K 整写 ⇒ 值必须进 J 的入口。
    //    J 多前驱 ⇒ Phase 1 不落 phi ⇒ **零变化**（P 的 EAX store 必须还在）。
    //    红了 = P 的 store 被删（J 入口会从 `%st` 读旧值；或两臂各物化一次 = 1→2）。
    //    ★ 变异「free 的 join 活性放宽（去掉 live_true 检查）」会在这里红并点名 bb_409000。
    // =====================================================================================
    {
        const std::uint32_t P = 0x409000u, Q = 0x409100u, Z = 0x40900Bu, J = 0x409200u,
                         K = 0x409300u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJccImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkJmpImm(Q, J)}, true);
        addBlock(&c, Z, {mkJmpImm(Z, J)}, true);
        addBlock(&c, J, {mkCmpImm(J, Reg::EAX, 0), mkJmpImm(J + 6, K)}, true);
        addBlock(&c, K, {mkMovImm(K, Reg::EAX, 7), mkRet(K + 5)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {Q, 0, 0, -1}, {Z, 0, 0, -1}, {J, 0, 0, -1}, {K, 2, 2, 1}};
        ok &= runBi("#10 diamond-live", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ⑫ **invalidate 类**（复审 blocker）：Q 里 `div` 的 `flushRegs()+invalidateRegs()` 不是 host、
    //    不进 `esc`；clean seed 的 EBX 既不在 `%st`、也不在 Q 的出口缓存 ⇒ R 的 `add ebx` 会 load
    //    旧值。修法 = `free` 的链条件必须有 `exit_cache(t,s)`。
    //    红了 = P 的 EAX/EBX store 被删（R 读到旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x40B000u, Q = 0x40B100u, R = 0x40B200u;
        {
            GenComponent c;
            c.root = P;
            c.entries = {P};
            addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
            addBlock(&c, Q, {mkDivReg(Q, Reg::ECX), mkJmpImm(Q + 2, R)}, true);
            addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkRet(R + 6)}, true);
            std::vector<Expect> ex = {{P, 1, 1, 0}, {R, 2, 2, 2}};
            ok &= runBi("#12 div-invalidate", {c}, {P}, s7, ex, false);
        }
        {
            GenComponent c;
            c.root = P;
            c.entries = {P};
            addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
            addBlock(&c, Q, {mkShiftMemCl(Q, Reg::EBX), mkJmpImm(Q + 3, R)}, true);
            addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkRet(R + 6)}, true);
            std::vector<Expect> ex = {{P, 1, 1, 0}, {R, 2, 2, -1}};
            ok &= runBi("#13 mem-shift-invalidate", {c}, {P}, s7, ex, false);
        }
        {
            GenComponent c;
            c.root = P;
            c.entries = {P};
            addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
            addBlock(&c, Q, {mkCmpxchgMem(Q, Reg::EBX, Reg::ECX), mkJmpImm(Q + 3, R)}, true);
            addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkRet(R + 6)}, true);
            std::vector<Expect> ex = {{P, 1, 1, 0}, {R, 2, 2, 2}};
            ok &= runBi("#14 cmpxchg-invalidate", {c}, {P}, s7, ex, false);
        }
    }

    // =====================================================================================
    // ⑬ **div 的 `#DE`** 作块内观察点：Q 在 div 之后整写 EBX（`def[Q]` 为真，f`ree` 会以为
    //    "值已被覆盖、上游可删"），但三条 `#DE` 出口是块中途 `lift_stop`（dump `cpu.r`）⇒
    //    P 的 EBX store 必须在 div **之前**落盘。红了 = P 的 store 被删（#DE 现场读旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x40C000u, Q = 0x40C100u, R = 0x40C200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkDivReg(Q, Reg::ECX), mkMovImm(Q + 2, Reg::EBX, 2), mkJmpImm(Q + 7, R)}, true);
        addBlock(&c, R, {mkRet(R)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {Q, -1, -1, -1}};
        ok &= runBi("#15 div-de", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ⑭ 宿主调用在 Q 的**后继**（不是 Q 本身）：W 的 `fsin` 是块内观察点，`esc` 必须逐级回传到 P。
    //    红了 = P 的 EAX store 被删（W 的宿主调用读到旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x40D000u, Q = 0x40D100u, W = 0x40D200u, R = 0x40D300u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkJmpImm(Q, W)}, true);
        addBlock(&c, W, {mkFsin(W), mkJmpImm(W + 2, R)}, true);
        addBlock(&c, R, {mkMovImm(R, Reg::EAX, 7), mkRet(R + 5)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {W, 0, 0, 0}, {R, 2, 2, 1}};
        ok &= runBi("#16 host-in-successor", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ⑮ **≥3 跳 seed 链**：P→Q→R→S（全单前驱），值在 S 才被整写。
    //    B 后 P 的 EAX store 消失；Q/R 无 store、无 EAX load（值沿快照走到 S）；S 的 EAX store 照旧。
    //    红了 = 中间某跳出现 EAX 的 `%st` load（链断）或 S 的 store 丢了。
    // =====================================================================================
    {
        const std::uint32_t P = 0x40E000u, Q = 0x40E100u, R = 0x40E200u, S = 0x40E300u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkJmpImm(Q, R)}, true);
        addBlock(&c, R, {mkJmpImm(R, S)}, true);
        addBlock(&c, S, {mkAddImm(S, Reg::EAX, 1), mkRet(S + 6)}, true);
        std::vector<Expect> ex = {
            {P, 1, 0, 0}, {Q, 0, 0, 0}, {R, 0, 0, 0}, {S, 2, 2, 1},
        };
        ok &= runBi("#17 three-hop-chain", {c}, {P}, s7, ex, true);
    }

    // =====================================================================================
    // ⑯ **`rep` 块**：`rep stos` 先 `syncBeforeHostCall()` 再 `@lift_rep_bulk(…, ptr %cpu, …)`
    //    （宿主 helper 读整份 `cpu.r[]` = `%st`）⇒ 块内观察点；P 的 EBX 必须在它之前落盘。
    //    红了 = P 的 EBX store 被删（rep 的宿主调用读到旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x40F000u, Q = 0x40F100u, R = 0x40F200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkRepStos(Q), mkJmpImm(Q + 2, R)}, true);
        addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkRet(R + 6)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {Q, -1, -1, -1}, {R, 2, 2, 2}};
        ok &= runBi("#18 rep-block", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ⑲ **真 invalidate + Q 内先读后写**（复审 blocker，probe3 Case E）：
    //    `cmpxchg [ecx],edx` 是 mem 目的 ⇒ `invalidateRegs()`（非 host）；Q 紧接着 `add ebx,1`
    //    （**先读旧 EBX** 再写）。`def[Q]` 与 `postdef[Q]` 都含 EBX ⇒ `exit_cache` 真、旧 `def` 放行
    //    ⇒ P 的 store 被删、add 读旧值。修法 = `first_write`/`first_read_early` 位置语义。
    //    红了 = P 的 EBX store 被删（add 读到旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x410000u, Q = 0x410100u, R = 0x410200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkCmpxchgMem(Q, Reg::ECX, Reg::EDX), mkAddImm(Q + 3, Reg::EBX, 1),
                         mkJmpImm(Q + 9, R)},
                 true);
        addBlock(&c, R, {mkAddImm(R, Reg::EBX, 2), mkRet(R + 6)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}, {R, 2, 2, -1}};
        ok &= runBi("#19 cmpxchg-read-then-write", {c}, {P}, s7, ex, true);
    }

    // =====================================================================================
    // ⑳ 对照：同样的 `cmpxchg [ecx],edx` + invalidate，但 Q **先整写** EBX（`mov ebx,2`）⇒
    //    首访是写、来源值死 ⇒ P 的 EBX store **可以**删（⛔ 不能因为 blocker 就把这一类也 deny）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x410300u, Q = 0x410400u, R = 0x410500u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkMovImm(Q, Reg::EBX, 2), mkCmpxchgMem(Q + 5, Reg::ECX, Reg::EDX),
                         mkJmpImm(Q + 8, R)},
                 true);
        addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkRet(R + 6)}, true);
        std::vector<Expect> ex = {{P, 1, 0, 0}, {R, 2, 2, -1}};
        ok &= runBi("#20 cmpxchg-write-first", {c}, {P}, s7, ex, true);
    }

    // =====================================================================================
    // ㉑ **SSE 对齐 base + 后置 def**（复审 probe H）：`movdqa xmm0,[ebx]` 的对齐闸门在
    //    `invalidateRegs()` **之后**重算 EA（再次 `loadReg(EBX)`）⇒ 若 P 的 store 被删，读错地址；
    //    不对齐路径的 `sse_bad` `lift_stop` dump 旧 EBX。修法 = 观察面表把 `Sse` 标 host。
    //    红了 = P 的 EBX store 被删（sse_ok 用旧 EBX / sse_bad dump 旧值）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x411000u, Q = 0x411100u, R = 0x411200u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EBX, 16), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkMovdqaLoad(Q, Reg::EBX), mkMovImm(Q + 4, Reg::EBX, 2),
                         mkJmpImm(Q + 9, R)},
                 true);
        addBlock(&c, R, {mkRet(R)}, true);
        std::vector<Expect> ex = {{P, 1, 1, 0}};
        ok &= runBi("#21 sse-align-base", {c}, {P}, s7, ex, false);
    }

    // =====================================================================================
    // ㉒ **观察面核对表**：`isObservationPoint` 的每个入口各一个最小形状。
    //    统一形状：P: mov ebx,1; jmp Q · Q: <obs>; mov ebx,2; jmp R · R: add ebx,1; ret
    //    断言 P 的 EBX store 保留（观察点之前必须已经物化到 `%st`）。
    //    入口来源 = emitter 的 `invalidateRegs()` / `lift_stop()` / 宿主调用（见 emit.cpp 的表）。
    //    `hlt` / `Call` 形状不同，单独列在后面。
    // =====================================================================================
    {
        struct ObsCase {
            const char* tag;
            Insn obs;
            bool pre_read = false;  // Q 在观察点之前先读 EBX（让 S1 的 live_in 也含它）
        };
        const std::vector<ObsCase> cases = {
            {"#22a div", mkDivReg(0, Reg::ECX), false},
            {"#22b atomic-gate(xchg[mem])", mkXchgMem(0, Reg::EBX), false},
            {"#22c x87-helper(fsin)", mkFsin(0), false},
            {"#22d rep-stos", mkRepOp(0, Op::Stos), false},
            {"#22e rep-movs", mkRepOp(0, Op::Movs), false},
            {"#22f rep-scas", mkRepOp(0, Op::Scas), false},
            {"#22g rep-cmps", mkRepOp(0, Op::Cmps), false},
            {"#22h shl-mem-cl", mkShiftMemCl(0, Reg::EBX), false},
            {"#22i shld-mem-cl", mkShldMemCl(0, Reg::EBX), false},
            {"#22j cmpxchg-mem", mkCmpxchgMem(0, Reg::ECX, Reg::EDX), true},
            {"#22k sse-movdqa", mkMovdqaLoad(0, Reg::EBX), false},
        };
        for (std::size_t i = 0; i < cases.size(); ++i) {
            const std::uint32_t P = 0x413000u + static_cast<std::uint32_t>(i) * 0x1000u;
            const std::uint32_t Q = P + 0x100u, R = P + 0x200u;
            GenComponent c;
            c.root = P;
            c.entries = {P};
            addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
            Insn obs = cases[i].obs;
            obs.ea = Q;
            obs.length = 4;
            obs.mnemonic = "synthetic";
            std::vector<Insn> q;
            if (cases[i].pre_read) q.push_back(mkCmpImm(Q, Reg::EBX, 0));
            q.push_back(obs);
            q.push_back(mkMovImm(Q + 0x10, Reg::EBX, 2));
            q.push_back(mkJmpImm(Q + 0x15, R));
            addBlock(&c, Q, std::move(q), true);
            addBlock(&c, R, {mkAddImm(R, Reg::EBX, 1), mkRet(R + 6)}, true);
            std::vector<Expect> ex = {{P, 1, 1, 0}};
            ok &= runBi(cases[i].tag, {c}, {P}, s7, ex, true);
        }
        // `hlt`：停机面（lift_stop）；Q 的 hlt 之后声明的 jmp 不可达。
        {
            const std::uint32_t P = 0x414000u, Q = 0x414100u, R = 0x414200u;
            GenComponent c;
            c.root = P;
            c.entries = {P};
            addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
            addBlock(&c, Q, {mkHlt(Q), mkJmpImm(Q + 1, R)}, true);
            addBlock(&c, R, {mkRet(R)}, true);
            std::vector<Expect> ex = {{P, 1, 1, 0}};
            ok &= runBi("#22l hlt", {c}, {P}, s7, ex, false);
        }
        // `Call`（终结符 / escape）：块出口 flush 恒全量；P 的 store 保留。
        {
            const std::uint32_t P = 0x415000u, Q = 0x415100u, CALLEE = 0x415500u,
                             RESUME = Q + 5u;
            GenComponent c;
            c.root = P;
            c.entries = {P, RESUME, CALLEE};
            addBlock(&c, P, {mkMovImm(P, Reg::EBX, 1), mkJmpImm(P + 5, Q)}, true);
            addBlock(&c, Q, {mkCallImm(Q, CALLEE)}, true);
            addBlock(&c, RESUME, {mkAddImm(RESUME, Reg::EBX, 1), mkRet(RESUME + 6)}, true);
            addBlock(&c, CALLEE, {mkRet(CALLEE)}, true);
            std::vector<Expect> ex = {{P, 1, 1, 0}};
            ok &= runBi("#22m call", {c}, {P, RESUME, CALLEE}, s7, ex, false);
        }
    }

    // =====================================================================================
    // ⑪ 开关依赖：`gpr_ssa_join` 不带 `gpr_ssa` ⇒ `emitModule` 返回 false（CLI 是 exit 2）。
    // =====================================================================================
    {
        const std::uint32_t P = 0x40A000u, Q = 0x40A100u;
        GenComponent c;
        c.root = P;
        c.entries = {P};
        addBlock(&c, P, {mkMovImm(P, Reg::EAX, 1), mkJmpImm(P + 5, Q)}, true);
        addBlock(&c, Q, {mkRet(Q)}, true);
        Switches sw;
        sw.join = true;  // 故意不给 ssa
        const EmitOut out = emitCase({c}, {P}, s7, sw);
        LIFT_CHECK(!out.ok);
        if (out.ok) std::fprintf(stderr, "FAIL [#11 dep] join 没有 ssa 也返回了 ok\n");
    }

    LIFT_CHECK(ok);
    return lift_test::finish("lift-gpr-ssa-join");
}
