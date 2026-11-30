// emulator-lift · S7（D53）：结构翻译判据的实现（见 `lift_struct.h` 的口径与理由）
//
// ★ 这里是"**按函数性质**"的机械判定：每一条都只看 `Insn` 的 op / 操作数形态与 CFG 数据流，
//   ⛔ 不看 EA 的数值、⛔ 不看助记符字符串、⛔ 不查 `.lst`。⇒ 换一份 PE 也只按同一套判据跑。
// ★ 单调性：判据只回答"能不能证明"，证明不了就**不结构化**（回退成今天的 `ret i32` 派发语义）。
#include "aot/lift_struct.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace lift {
namespace aot {
namespace {

// esp / ebp 相对**入口**的偏移（字节）。`UNKNOWN` = 证明不了（保守）。
constexpr std::int32_t kUnknown = 0x7FFFFFFF;

// ★ D4（2026-11-24）：`LIFT_S7_RELAX_INDIRECT` —— 判据 4（"无间接 `call`"）的放宽开关。
//   缺省 **ON**；`-DLIFT_S7_RELAX_INDIRECT=OFF` 回退到"有间接 `call` ⇒ 整单元判死"的旧判据
//   （风格对齐 AGENTS §12.8 的"回退 = 一行 flag"）。语义与理由见 `analyzeStructure` 的 ②-a / ②-b。
#ifndef LIFT_S7_RELAX_INDIRECT
#define LIFT_S7_RELAX_INDIRECT 1
#endif

// ★ S7-IAT（REQ-01M86NMT0YJ9V78XS2DZZV364Q）：`call *<IAT 槽>` 的清理字节按**生成期**的表
//   （`aot/lift_iat.h`：PE 导入表 × `ShimRegistry`，与运行期 `stdcall_bytes` 同一条式子）记账。
//   **缺省 OFF**（宏没定义也当 OFF —— 单独编译本文件的夹具不会意外打开它）。
//   OFF ⇒ 间接 `call` 仍然把 esp 标成未知（D4 的今天行为，逐字节不变）。
#ifndef LIFT_S7_IAT
#define LIFT_S7_IAT 0
#endif

// ★ X（REQ-01M8N2437D0YK0S3YMR0PCQCSP）：运行期 ESP 守卫 + 周期 checkpoint 的编译期开关。
//   **缺省 OFF**（宏没定义也当 OFF —— 单独编译本文件的夹具不会意外打开它）。
//   OFF ⇒ `ret` 处 `esp == kUnknown` 照旧判死、两张表恒空 ⇒ 与今天逐字节等价。
#ifndef LIFT_S7_RUNTIME_GUARD
#define LIFT_S7_RUNTIME_GUARD 0
#endif

// ★ D4 的前提（**不是装饰**）：`kUnknown` 参与算术**必须仍是"未知"**。
//   两条理由：① `kUnknown + 4` 会变成一个**看着已知**的偏移（把判据变成假绿）；
//   ② `0x7FFFFFFF + d` 是有符号溢出（UB）。间接 `call` 会把 esp 标成未知（见 ②-b），
//   之后紧跟 `push` / `add esp,imm` 是常见形态 ⇒ 这条守卫必须先有。
//   ★ 它是**无条件**的：与开关无关 —— 合并（join）产生 `kUnknown` 的旧路径同样会撞上它。
inline std::int32_t espAdd(std::int32_t esp, std::int32_t d) {
    if (esp == kUnknown) return kUnknown;
    const std::int64_t sum = static_cast<std::int64_t>(esp) + static_cast<std::int64_t>(d);
    // 偏移是"相对入口的字节数"，真实函数不可能接近 int32 边界；越界 ⇒ 证明不了，保守取未知。
    if (sum < -0x40000000ll || sum > 0x40000000ll) return kUnknown;
    return static_cast<std::int32_t>(sum);
}

struct EspState {
    std::int32_t esp = 0;
    std::int32_t ebp = kUnknown;
    // ★ X（`LIFT_S7_RUNTIME_GUARD`）：自"最近一次 esp 基准重置"以来压入的**实参字节**。
    //   -1 = 证不出（合并冲突 / 遇见过 pop 之类）。它**只**服务于站点守卫的 `C_expected`
    //   推导（`expectedEspAfterCall`），⛔ 不参与任何 esp 判据（所以 OFF 档算不算都无所谓 ——
    //   这里无条件维护，值不落进任何输出）。
    std::int32_t args = 0;
};

bool isEsp32(const Operand& o) {
    return o.kind == OpKind::Reg && regSpec(o.reg).cls == RegClass::Gpr32 &&
           regSpec(o.reg).index == kEsp;
}
bool isEbp32(const Operand& o) {
    return o.kind == OpKind::Reg && regSpec(o.reg).cls == RegClass::Gpr32 &&
           regSpec(o.reg).index == kEbp;
}
// 16 位的 SP / BP 也动同一格（只改低 16 位）⇒ 一律当"不可静态跟踪"（保守）。
bool isSpOrBp16(const Operand& o) {
    if (o.kind != OpKind::Reg || regSpec(o.reg).cls != RegClass::Gpr16) return false;
    const std::uint8_t i = regSpec(o.reg).index;
    return i == kEsp || i == kEbp;
}

// 这条指令会不会**写** op0（op0 是内存操作数时才是"写返回槽"的候选）。
// 判据 = 该 op 的目的操作数是 op0 且可以落到内存上。⛔ 不按助记符字符串判。
bool writesOp0Memory(Op op) {
    switch (op) {
        case Op::Mov:
        case Op::Movzx:
        case Op::Movsx:
        case Op::Add:
        case Op::Or:
        case Op::And:
        case Op::Sub:
        case Op::Xor:
        case Op::Inc:
        case Op::Dec:
        case Op::Neg:
        case Op::Not:
        case Op::Adc:
        case Op::Sbb:
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror:
        case Op::Rcl:
        case Op::Rcr:
        case Op::Shld:
        case Op::Shrd:
        case Op::Xadd:
        case Op::Cmpxchg:
        case Op::Bt:  // `bt` 只读；这里保守算写（bt 不写内存，但 `bts/btr/btc` 写）
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
        case Op::Pop:
        case Op::Packed:
        case Op::Sse:
        case Op::Movs:
        case Op::Stos:
            return true;
        default: return false;
    }
}

// =====================================================================================
// ★ A（2026-11-30）：8 GPR 的 **must 格** —— `mov r32, [<纯绝对地址>]` 之后的 `call r`
//   站点识别（需求单 REQ-01M8N242A698RN3A46W3YECXKZ）。
//
//   格子：每个 32 位 GPR 一格 = `kMustUndef` 或"该寄存器此刻**可证**等于那个绝对地址处的值"。
//   ⛔ 只看"寄存器里装的是哪个槽"，不看槽里是什么（槽值 / 桩 EA 只有运行期闸门知道）。
//   ★ 正确性：静态分析**只决定候选**；运行期 `lift_shim_reg` 的闸门
//     （`regv == rd32(slot_ea) == def->stub_ea`）才是语义兜底 ⇒ 多认是性能问题、不是正确性问题。
//     但站点表仍按"宁可少认"写（多认 = 多一次闸门调用）。
// =====================================================================================
constexpr std::uint32_t kMustUndef = 0xFFFFFFFFu;

struct MustGrid {
    std::uint32_t slot[8] = {kMustUndef, kMustUndef, kMustUndef, kMustUndef,
                             kMustUndef, kMustUndef, kMustUndef, kMustUndef};
};

bool mustSame(const MustGrid& a, const MustGrid& b) {
    for (int r = 0; r < 8; ++r)
        if (a.slot[r] != b.slot[r]) return false;
    return true;
}
void mustClearIndex(MustGrid* g, std::uint8_t i) { g->slot[i & 7u] = kMustUndef; }
// 8/16 位写按 GPR 别名归并（`al` / `ax` / `eax` 是同一只）。
void mustClearReg(MustGrid* g, Reg r) {
    const RegSpec s = regSpec(r);
    if (s.cls == RegClass::Gpr8 || s.cls == RegClass::Gpr16 || s.cls == RegClass::Gpr32)
        mustClearIndex(g, s.index);
}
void mustClearAll(MustGrid* g) {
    for (auto& s : g->slot) s = kMustUndef;
}

// ★ 白名单 + 默认清位（保守）。判据 / 理由见需求单 §4.3：
//   · 生成只有一条：`Mov r32, [纯绝对地址]`（`absoluteSlotEa` 同一判据；8/16 位目的不生成）；
//   · 任何**可能写** r 的指令 ⇒ 清 r（隐式写按 op 分类展开；`call` 清 eax/ecx/edx = guest ABI 假设）；
//   · ⛔ 不认识的 op / 形态 ⇒ 清全部 8 格（宁可少认）。
void mustApply(const Insn& in, MustGrid* g) {
    // ---- 生成（唯一）：`mov r32, [纯绝对地址]` ----
    if (in.op == Op::Mov && in.op0().kind == OpKind::Reg && isGpr32(in.op0().reg)) {
        std::uint32_t abs = 0;
        if (absoluteSlotEa(in.op1(), &abs)) {
            g->slot[regSpec(in.op0().reg).index] = abs;
            return;  // 唯一目的 = op0：新事实替换旧的
        }
    }
    // ---- x87：不动 GPR（唯一例外 `fnstsw ax` 写 eax）----
    if (in.op >= Op::Fld && in.op <= Op::F2xm1) {
        if (in.op == Op::Fnstsw) mustClearIndex(g, kEax);
        return;
    }
    switch (in.op) {
        // ---- 写 op0（目的寄存器）：一律清；`pop` 还动 esp ----
        case Op::Mov:
        case Op::Movzx:
        case Op::Movsx:
        case Op::Lea:  // ⛔ `lea r,[r+0]` **不**建模为恒等（单文口径：丢 2 站，值得）
        case Op::Add:
        case Op::Adc:
        case Op::Sub:
        case Op::Sbb:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Inc:
        case Op::Dec:
        case Op::Neg:
        case Op::Not:
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror:
        case Op::Rcl:
        case Op::Rcr:
        case Op::Shld:
        case Op::Shrd:
        case Op::Bswap:
        case Op::Setcc:
        case Op::Cmovcc:
        case Op::Bsf:
        case Op::Bsr:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
            if (in.op0().kind == OpKind::Reg) mustClearReg(g, in.op0().reg);
            break;
        // ---- 乘除 / 符号扩展（隐式写）----
        case Op::Imul:  // 1 操作数写 edx:eax；2/3 操作数写 op0
            if (in.op0().kind == OpKind::Reg) mustClearReg(g, in.op0().reg);
            mustClearIndex(g, kEax);
            mustClearIndex(g, kEdx);
            break;
        case Op::Mul:
        case Op::Div:
        case Op::Idiv:
            mustClearIndex(g, kEax);
            mustClearIndex(g, kEdx);
            break;
        case Op::Cdq:
        case Op::Cwd: mustClearIndex(g, kEdx); break;
        case Op::Cwde:
        case Op::Cbw: mustClearIndex(g, kEax); break;
        case Op::Lahf: mustClearIndex(g, kEax); break;
        // ---- 读写两只 ----
        case Op::Xchg:
            if (in.op0().kind == OpKind::Reg) mustClearReg(g, in.op0().reg);
            if (in.op1().kind == OpKind::Reg) mustClearReg(g, in.op1().reg);
            break;
        case Op::Cmpxchg:  // op0 条件写、eax 总是被写（比较值 / 旧值）
            if (in.op0().kind == OpKind::Reg) mustClearReg(g, in.op0().reg);
            mustClearIndex(g, kEax);
            break;
        case Op::Xadd:  // op0 / op1 两边都被写
            if (in.op0().kind == OpKind::Reg) mustClearReg(g, in.op0().reg);
            if (in.op1().kind == OpKind::Reg) mustClearReg(g, in.op1().reg);
            break;
        // ---- 栈 ----
        case Op::Pushad: mustClearIndex(g, kEsp); break;
        case Op::Push:
        case Op::Pushfd: mustClearIndex(g, kEsp); break;
        case Op::Popfd: mustClearIndex(g, kEsp); break;
        case Op::Pop:
            if (in.op0().kind == OpKind::Reg) mustClearReg(g, in.op0().reg);
            mustClearIndex(g, kEsp);
            break;
        case Op::Popad: mustClearAll(g); break;
        case Op::Leave:
            mustClearIndex(g, kEsp);
            mustClearIndex(g, kEbp);
            break;
        // ---- 其它隐式写 ----
        case Op::Cpuid:
            mustClearIndex(g, kEax);
            mustClearIndex(g, kEbx);
            mustClearIndex(g, kEcx);
            mustClearIndex(g, kEdx);
            break;
        // ---- 串操作：esi/edi 总动；`rep` 再动 ecx；stos/lods/scas/cmps 还动 eax ----
        case Op::Movs:
        case Op::Stos:
        case Op::Lods:
        case Op::Scas:
        case Op::Cmps:
            mustClearIndex(g, kEsi);
            mustClearIndex(g, kEdi);
            if (in.rep != 0) mustClearIndex(g, kEcx);
            if (in.op != Op::Movs) mustClearIndex(g, kEax);
            break;
        // ---- `call`：guest ABI 假设（caller-saved = eax/ecx/edx）+ esp（压了返回地址）----
        //   ★ 承重假设：把它放宽成"清全部 8 个"会把可证站点从 319 砍到 111（−65%）。
        //     ⇒ 运行期闸门**不是**优化，是这套静态分析的唯一正确性兜底。
        case Op::Call:
            mustClearIndex(g, kEax);
            mustClearIndex(g, kEcx);
            mustClearIndex(g, kEdx);
            mustClearIndex(g, kEsp);
            break;
        // ---- 明确不写 GPR 的（`cmp/test/bt` 不是写；控制流不写）----
        case Op::Cmp:
        case Op::Test:
        case Op::Bt:
        case Op::Jmp:
        case Op::Jcc:
        case Op::Ret:
        case Op::Nop:
        case Op::Hlt:
        case Op::Int3:
        case Op::Int:
        case Op::Cld:
        case Op::Std:
        case Op::Pause:
        case Op::Sahf:
            break;
        // ---- 没列到的：默认清全部 8 格（保守）----
        //   `Op::Other` / `Op::Invalid` / `Packed` / `Sse` / `Enter`… 都走这里。
        default: mustClearAll(g); break;
    }
}

// 返回地址那一格（**语法**判据，D53 §3）：`[esp+0]`（esp 尚未被本函数改动时）或 `[ebp+4]`。
// ⚠ `[esp+0]` 在函数中段可能只是"刚 push 的实参槽"（D54 §2.1 的 false positive 正例）⇒ 保守：
//   只要**任何**一条写 `[esp+0]` 就把整函数降级（单调、可回退）。
bool isReturnSlotForm(const MemOperand& m) {
    if (m.absolute || m.seg_fs || m.seg_gs) return false;
    if (m.index != Reg::None) return false;
    if (m.base == Reg::ESP && m.disp == 0) return true;
    if (m.base == Reg::EBP && m.disp == 4) return true;
    return false;
}

// 一条指令对 esp/ebp 的转移。返回 false = 证明不了（该函数不可结构化），`why` 给首因。
bool transferEsp(const Insn& in, EspState* s, StructReason* why) {
    // ---- 写 SP / BP 的 16 位形态：一律不可跟踪 ----
    if (isSpOrBp16(in.op0())) {
        *why = StructReason::VarStack;
        return false;
    }
    // ---- xchg 碰到 esp/ebp ----
    if (in.op == Op::Xchg && (isEsp32(in.op0()) || isEsp32(in.op1()))) {
        *why = StructReason::VarStack;
        return false;
    }
    // ---- 目的操作数是 ESP 的各种形态 ----
    if (isEsp32(in.op0())) {
        switch (in.op) {
            case Op::Mov:
                if (in.op1().kind == OpKind::Reg && regSpec(in.op1().reg).cls == RegClass::Gpr32) {
                    const std::uint8_t src = regSpec(in.op1().reg).index;
                    if (src == kEsp) return true;  // mov esp,esp = 恒等（`lea esp,[esp+0]` 的兄弟）
                    if (src == kEbp) {             // 帧恢复：esp = ebp
                        if (s->ebp == kUnknown) {
                            *why = StructReason::DynamicReturn;
                            return false;
                        }
                        s->esp = s->ebp;
                        s->args = 0;  // ★ X：基准重置（帧恢复之后没有"已压的实参"）
                        return true;
                    }
                }
                *why = StructReason::VarStack;  // mov esp, imm / [mem] / 其它寄存器
                return false;
            case Op::Lea: {
                const MemOperand& m = in.op1().mem;
                if (m.absolute || m.seg_fs || m.seg_gs || m.index != Reg::None) {
                    *why = StructReason::VarStack;
                    return false;
                }
                const std::int32_t d = static_cast<std::int32_t>(m.disp);
                if (m.base == Reg::ESP) {
                    s->esp = espAdd(s->esp, d);
                    s->args = 0;  // ★ X：基准重置（`lea esp,[esp+d]` 是一次显式的栈调整）
                    return true;
                }
                if (m.base == Reg::EBP) {
                    if (s->ebp == kUnknown) {
                        *why = StructReason::DynamicReturn;
                        return false;
                    }
                    s->esp = static_cast<std::int32_t>(s->ebp + d);
                    s->args = 0;
                    return true;
                }
                *why = StructReason::VarStack;  // lea esp,[其它寄存器+…]
                return false;
            }
            case Op::Add:
            case Op::Sub:
                if (in.op1().kind == OpKind::Imm) {
                    const std::int32_t d = static_cast<std::int32_t>(
                        static_cast<std::uint32_t>(in.op1().imm));
                    s->esp = espAdd(s->esp, in.op == Op::Add ? d : -d);
                    s->args = 0;  // ★ X：基准重置（prologue 的 `sub esp,N` / cdecl 的 `add esp,N`）
                    return true;
                }
                *why = StructReason::VarStack;  // add/sub esp,reg / [mem]
                return false;
            default:
                // and/or/xor/inc/dec/shl/… 写 esp ⇒ esp 不再可静态跟踪（对齐 / 运行期大小）
                *why = StructReason::VarStack;
                return false;
        }
    }
    // ---- 目的操作数是 EBP（只为帧恢复跟踪）----
    if (isEbp32(in.op0())) {
        switch (in.op) {
            case Op::Mov:
                if (in.op1().kind == OpKind::Reg && regSpec(in.op1().reg).cls == RegClass::Gpr32 &&
                    regSpec(in.op1().reg).index == kEsp) {
                    s->ebp = s->esp;
                    return true;
                }
                break;
            case Op::Lea: {
                const MemOperand& m = in.op1().mem;
                if (!m.absolute && !m.seg_fs && !m.seg_gs && m.index == Reg::None) {
                    const std::int32_t d = static_cast<std::int32_t>(m.disp);
                    if (m.base == Reg::ESP) {
                        s->ebp = espAdd(s->esp, d);
                        return true;
                    }
                    if (m.base == Reg::EBP && s->ebp != kUnknown) {
                        s->ebp = static_cast<std::int32_t>(s->ebp + d);
                        return true;
                    }
                }
                break;
            }
            default: break;
        }
        s->ebp = kUnknown;  // 其它写 EBP 的形态 ⇒ 帧基准没了（保守）
        return true;
    }
    // ---- 隐式改 esp 的形态 ----
    switch (in.op) {
        case Op::Push: s->esp = espAdd(s->esp, -4); s->args = (s->args < 0) ? -1 : s->args + 4; return true;
        case Op::Pushfd: s->esp = espAdd(s->esp, -4); s->args = (s->args < 0) ? -1 : s->args + 4; return true;
        case Op::Pushad: s->esp = espAdd(s->esp, -32); s->args = (s->args < 0) ? -1 : s->args + 32; return true;
        case Op::Pop: {
            if (isEsp32(in.op0())) {  // pop esp：值来自栈 ⇒ 不可跟踪
                *why = StructReason::VarStack;
                return false;
            }
            s->esp = espAdd(s->esp, 4);
            s->args = 0;  // ★ X：pop 把基准挪了 ⇒ 这条路上的"已压实参"不再可证
            if (isEbp32(in.op0())) s->ebp = kUnknown;
            return true;
        }
        case Op::Popfd: s->esp = espAdd(s->esp, 4); s->args = 0; return true;
        case Op::Popad: s->esp = espAdd(s->esp, 32); s->args = 0; return true;
        case Op::Leave: {
            // leave = mov esp,ebp; pop ebp（D53 明确：帧恢复不算失效）
            if (s->ebp == kUnknown) {
                *why = StructReason::DynamicReturn;
                return false;
            }
            s->esp = s->ebp;
            s->ebp = kUnknown;
            s->args = 0;
            return true;
        }
        default: return true;
    }
}

// ★ X（`LIFT_S7_RUNTIME_GUARD`）：一条静态 `call` 的**期望返回后 esp 增量**（`C_expected`）。
//
//   口径（design §3.3(b)，从**调用者自己的**栈调整推，⛔ 不假设 callee 的实现）：
//     · `args` = 调用者自最近一次"基准重置"以来压入的实参字节（`EspState::args`）；
//     · `call` 的**下一条**（= resume 块的首条，块一定在 call 处断开）是 `add esp,args`
//       ⇒ cdecl：调用者自己弹参 ⇒ `C = 0`；
//     · 否则 ⇒ 调用者不弹 ⇒ 只能由 callee 弹（stdcall/thiscall 形态）⇒ `C = args`。
//   交叉核对（单调、可回退）：callee 的 `retn imm16` **唯一**时（`!multi`）它必须与 `C` 一致；
//   不一致 ⇒ 这个站点**证不出**（⛔ 不许猜），发射器在那里发今天的 `ret i32 <target>`。
//   ⚠ `multi`（多出口 / 共享 epilogue）时 `ret_cleanup` 只是 0 的兜底值、**不是知识**
//     ⇒ 不做交叉核对，C 由调用者一侧给（错了只会在运行期被守卫判否 ⇒ 退回派发，不会错语义）。
bool expectedEspAfterCall(const GenComponent& c, std::uint32_t ret_ea, std::int32_t args,
                          bool callee_multi, std::int32_t callee_cleanup, std::int32_t* out_c) {
    if (args < 0) return false;  // 实参区证不出（合并冲突 / 见过 pop）
    // `call` 的下一条：resume 块的首条指令（call 是块的终结指令 ⇒ 一定在下一块开头）。
    bool clean_here = false;
    const auto it = c.blocks.find(ret_ea);
    if (it != c.blocks.end() && !it->second.insns.empty()) {
        const Insn& next = it->second.insns.front();
        if (next.op == Op::Add && isEsp32(next.op0()) && next.op1().kind == OpKind::Imm) {
            const std::int32_t d = static_cast<std::int32_t>(
                static_cast<std::uint32_t>(next.op1().imm));
            clean_here = (d == args);
        }
    }
    const std::int32_t cand = clean_here ? 0 : args;
    if (cand < 0 || (cand & 3) != 0) return false;  // esp 一定是 4 的倍数
    if (!callee_multi && callee_cleanup != cand) return false;  // 与 callee 的唯一 retn imm 矛盾
    *out_c = cand;
    return true;
}

// 被调方 `retn imm16` 的立即数（= caller 在 `call` 之后要多加的字节）。
// 口径：该单元里所有 `ret` 的立即数**唯一** ⇒ 用它；不唯一（共享 epilogue / 多个退出点）
// ⇒ 0（cdecl 口径）—— 函数序言/尾声的 `mov esp,ebp` 会把偏移**重新对齐**，所以 0 是安全的
// 兜底（错了只会让"证明不了"落在 ret 处 ⇒ 降级，⛔ 不会把它判成可结构化）。
const char* structReasonNameImpl(StructReason r) {
    switch (r) {
        case StructReason::None: return "none";
        case StructReason::VarStack: return "可变长栈";
        case StructReason::ReturnSlotWrite: return "写返回槽";
        case StructReason::IndirectCall: return "间接 call";
        case StructReason::DynamicReturn: return "动态返回（ret 的 esp 偏移不可知/非 0）";
        case StructReason::UnknownCallee: return "静态 call 目标不是已发射单元";
        case StructReason::CalleeCascade: return "调用图传染";
    }
    return "?";
}

}  // namespace

const char* structReasonName(StructReason r) { return structReasonNameImpl(r); }

StructResult analyzeStructure(const std::vector<GenComponent>& comps,
                              const std::map<std::uint32_t, std::uint32_t>& entry_owner,
                              const std::set<std::uint32_t>& dropped, std::uint32_t shim_begin,
                              std::uint32_t shim_end, const IatModel* iat) {
    StructResult out;
    StructStats& st = out.stats;
#if !LIFT_S7_IAT
    // OFF 档：模型**不被查询**（连代码都不在）⇒ 传进来的指针无关，显式吃掉避免"未使用参数"。
    // （`LIFT_S7_RELAX_INDIRECT=OFF` 的档同理；那一档不在本单的门禁里。）
    (void)iat;
#endif
    // `dropped` 目前只用于"跨单元边"的语义（`c.blocks.count(t) == 0` 已覆盖）；
    // 显式留参是为了让调用方**必须**把"哪些 EA 没有块"这份事实递进来（将来收严判据时用）。
    (void)dropped;

    // ---- ① 每个单元的 `retn imm16`（call 清理建模的输入）----
    //   口径（与 `lift_struct.h` 的 ① 一致）：该单元里所有 `ret` 的立即数**唯一** ⇒ 用它；
    //   不唯一（共享 epilogue / 多个退出点）⇒ 0（cdecl 口径）—— 函数序言/尾声的 `mov esp,ebp`
    //   会把偏移**重新对齐**，所以 0 是安全的兜底（错了只会让"证明不了"落在 ret 处 ⇒ 降级，
    //   ⛔ 不会把它判成可结构化）。
    //
    // ★ ①-b（design §2.3）：**`ret_cleanup` 沿"尾跳壳"传递**。为什么需要：
    //   `004B60C0` 在 `004B60F7` 有一条静态 `call 0x4034C0`，而 `004034C0` 自己**没有 `ret`**
    //   （`push ebp / mov ebp,esp / mov ecx,[ecx+4] / pop ebp / jmp 0x497620`）—— 真正的返回在
    //   `0x497620` 那一侧（`497655` / `497665` 两条 `retl $0x4`）。旧口径给 `004034C0` 记 0，
    //   于是模型算到调用者的 `retn 4` 时 esp = −4 ⇒ 永远"动态返回"。
    //   判据（单调、可回退，错了只会降级，⛔ 不会假绿）：
    //     cleanup(C) = 唯一 `ret imm`(C)                      若 C 有 `ret`
    //                = cleanup(owner(T))                      若 C **没有 `ret`** 且**全部**静态出口
    //                                                         是同一条跨分量 `jmp → T`（T 在入口集里）
    //                = 0                                      其余（多出口 / 间接出口 / 环 / 表外）
    //   ⛔ 不改判据的其余部分：这里只补"这个单元的**返回清理字节**是多少"，esp 数据流一字未动。
    struct UnitRet {
        bool has_ret = false;
        bool multi = false;
        std::int32_t imm = 0;
        bool thunk = false;          // true ⇒ 无 `ret` 且全部静态出口是同一条跨分量 jmp
        std::uint32_t thunk_target = 0;
    };
    std::map<std::uint32_t, UnitRet> unit_ret;
    std::map<std::uint32_t, std::int32_t> ret_cleanup;
    for (const GenComponent& c : comps) {
        UnitRet u;
        std::optional<std::uint16_t> uniq;
        for (const auto& kv : c.blocks) {
            for (const Insn& in : kv.second.insns) {
                if (in.op != Op::Ret) continue;
                u.has_ret = true;
                const std::uint16_t imm =
                    in.op0().kind == OpKind::Imm
                        ? static_cast<std::uint16_t>(static_cast<std::uint32_t>(in.op0().imm) & 0xFFFFu)
                        : 0u;
                if (!uniq.has_value()) uniq = imm;
                else if (*uniq != imm) u.multi = true;
            }
        }
        u.imm = uniq.has_value() ? static_cast<std::int32_t>(*uniq) : 0;
#if LIFT_S7_IAT
        if (!u.has_ret) {
            // "尾跳壳"判据：分量内**所有**块的所有静态出口，要么落在本分量里，要么是同一条
            // 跨分量 `jmp`。任何一条 `dynamic` 边（`jmp reg/mem`）或"离开分量的 `call` resume"
            // ⇒ 不可建模（保守 0）。⛔ 不按助记符判：判据只有 `genBlockEdges` 的边形态。
            bool ok = true;
            std::optional<std::uint32_t> target;
            for (const auto& kv : c.blocks) {
                for (const GenEdge& e : genBlockEdges(kv.second)) {
                    if (e.dynamic) {
                        ok = false;
                        break;
                    }
                    if (c.blocks.count(e.ea) != 0) continue;  // 分量内边：不是出口
                    if (e.call_ret) {  // 离开分量的 `call` 续延 ⇒ 不是"唯一 jmp 出口"
                        ok = false;
                        break;
                    }
                    if (!target.has_value()) target = e.ea;
                    else if (*target != e.ea) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
            }
            if (ok && target.has_value()) {
                u.thunk = true;
                u.thunk_target = *target;
            }
        }
#endif
        unit_ret[c.root] = u;
    }
#if LIFT_S7_IAT
    // ①-b 的不动点：先给"有 `ret`"与"连出口都没有"的单元定值，`thunk` 候选留给传递。
    //   收敛性：每一轮至少解决一个候选，否则退出（环 / 全部未解 ⇒ 剩下的记 0）。
    std::set<std::uint32_t> unresolved;
    for (const auto& kv : unit_ret) {
        const UnitRet& u = kv.second;
        if (u.has_ret) {
            ret_cleanup[kv.first] = u.multi ? 0 : u.imm;
        } else if (u.thunk) {
            unresolved.insert(kv.first);
        } else {
            ret_cleanup[kv.first] = 0;
        }
    }
    for (;;) {
        bool changed = false;
        for (auto it = unresolved.begin(); it != unresolved.end();) {
            const std::uint32_t root = *it;
            const auto oi = entry_owner.find(unit_ret[root].thunk_target);
            if (oi == entry_owner.end()) {  // 目标不在入口集（表外 / 被丢弃 / 桩页）
                ret_cleanup[root] = 0;
                it = unresolved.erase(it);
                changed = true;
                continue;
            }
            const auto ci = ret_cleanup.find(oi->second);
            if (ci == ret_cleanup.end()) {  // 目标自己还没解 ⇒ 下一轮
                ++it;
                continue;
            }
            ret_cleanup[root] = ci->second;  // ← 沿 jmp 壳传递（design §2.3）
            it = unresolved.erase(it);
            changed = true;
        }
        if (!changed) break;
    }
    for (const std::uint32_t root : unresolved) ret_cleanup[root] = 0;  // 环 / 未解 ⇒ 保守 0
#else
    // 缺省档（`LIFT_S7_IAT=OFF`）：**与改动前逐字等价**的式子（⛔ 不许在这里偷加传递：
    // 那会让默认构建的 8 份 `.ll` 变掉 —— "回退 = 一行 flag" 的前提）。
    for (const auto& kv : unit_ret) {
        const UnitRet& u = kv.second;
        ret_cleanup[kv.first] = (u.has_ret && !u.multi) ? u.imm : 0;
    }
#endif

    // =====================================================================================
    // ---- ② 自身分析：esp 数据流 + 返回槽写 + 间接 call + 调用图边 ----
    //   ★ X（`LIFT_S7_RUNTIME_GUARD=ON`，REQ-01M8N2437D0YK0S3YMR0PCQCSP）：`ret` 处
    //     `esp == kUnknown` 不再判死 —— 它进 `ret_esp_unknown`，改为**在每一个宿主 `call`
    //     到它的站点上**由运行期守卫验证（`%r == resume` ∧ `%st.esp == 调用前 esp + C_expected`）。
    //     守卫的期望值 `C_expected` 由**调用者自己的**栈调整推出（`expectedEspAfterCall`），
    //     所以"这个 callee 是不是 `ret_esp_unknown`"必须先知道 ⇒ 这里对 U 求单调不动点：
    //       ① 用当前 U 跑一遍自身分析：callee ∈ U 的站点要么进守卫表并把继续态钉成
    //          `s.esp + C_expected`（守卫通过 ⇔ esp 就是这个值），要么继续态 = kUnknown
    //          且**该站点不进表**（发射器那时发今天的 `ret i32 <target>`）；
    //       ② 记下这一遍里"ret 处 esp 未知"的根 ⇒ U′；
    //       ③ U′ ⊆ U ⇒ 收敛；否则 U ∪= U′ 再跑一趟。
    //     U 只增 ⇒ 必收敛。收敛后 U 就是 `ret_esp_unknown`；发射器按它逐站点要求守卫
    //     （**没有守卫就必须回退派发** —— 这条是正确性硬线，⛔ 不许省）。
    //     OFF 档（缺省）：U 恒空、只跑一趟、判据与今天**逐字节等价**。
    // =====================================================================================
    std::map<std::uint32_t, std::set<std::uint32_t>> callees;  // root → 静态 callee roots
    std::map<std::uint32_t, StructReason> self_reason;
    std::set<std::uint32_t> unknown_new;  // 本趟"ret 处 esp 未知"的根（ON）

#if LIFT_S7_RUNTIME_GUARD
    std::set<std::uint32_t> guard_roots;                   // U
    std::map<std::uint32_t, std::int32_t> guard_sites;      // 站点 EA → C_expected
    std::uint64_t guard_skip_noesp = 0;      // 站点在 caller esp 未知处 ⇒ 推不出
    std::uint64_t guard_skip_noderive = 0;   // esp 已知但 C_expected 证不出 / 与 callee 的 retn imm 矛盾
    std::uint64_t guard_skip_indirect = 0;   // 间接 call 站点（callee 根未知 ⇒ 无法守卫）
#endif

    // 一趟自身分析。`unknown_rets` 只在 ON 档非空：其中的 callee 的宿主 call 站点要带守卫。
    auto runSelfPass = [&](const std::set<std::uint32_t>& unknown_rets) {
        callees.clear();
        self_reason.clear();
        out.reason_ea.clear();
        unknown_new.clear();
#if LIFT_S7_RUNTIME_GUARD
        guard_sites.clear();
        guard_skip_noesp = guard_skip_noderive = guard_skip_indirect = 0;
#endif

        for (const GenComponent& c : comps) {
            StructReason why = StructReason::None;
            std::uint32_t why_ea = 0;
            std::set<std::uint32_t> cs;
            bool self_ok = true;
            // ★ X：本单元是否有 `ret` 在 esp == kUnknown 处退出（⇒ 调用它的站点必须守卫）。
            bool ret_unknown = false;

            // ---- ②-a 语法判据（返回槽写 / 间接 call / 识别不了的 esp 形态）----
            //   注意：`ret` 的 esp 偏移由 ②-b 的数据流判，不在这里。
            //   ★ D4：间接 `call` 不再**直接判死**（见下面的 `LIFT_S7_RELAX_INDIRECT`）。
#if LIFT_S7_RELAX_INDIRECT
            //   旧判据（D53 第 4 条）的理由是"caller 的宿主帧在那次尾调用里就没了"。但发射器的
            //   **事实**是：间接 `call` 发 `%r = call i32 @lift_dyn(...)`（**普通 call**，D3 已把误标的
            //   `tail` 撤回；`%r` 被 `emitCallReturnCheck` 的 `icmp` 使用 ⇒ 该点不在尾位置），
            //   `lift_dyn` 内部的 `return fn(...)` 才是真尾调用 ⇒ 目标的 `ret` 直接回到**本调用点**，
            //   `%r` 就是它 `ret` 弹出的 guest EA；一旦 `%r != resume`，兜底 `ret i32 %r` 原样上抛给
            //   调用链 / trampoline，语义与今天的 `ret i32` 出口逐位相同。
            //   真正拦着的是**静态证明**：间接 callee 的 `ret imm16` 清理字节数运行期才知道 ⇒ 之后
            //   esp 不可静态跟踪（②-b 把 esp 标成未知）。⇒ 只放宽到"函数必须自己把 esp **可证明地**
            //   重建回入口值"（帧恢复 `mov esp,ebp` / `leave`，且 ebp 自入口起可跟踪）。
            //   ⛔ 这里**不假设**任何 callee 的清理字节数（那才是不能证的东西）。
            bool has_indirect_call = false;
            std::uint32_t first_indirect_ea = 0;
#endif
            for (const auto& kv : c.blocks) {
                for (const Insn& in : kv.second.insns) {
                    if (!self_ok) break;
                    if (in.op == Op::Call && in.op0().kind != OpKind::Imm) {
#if LIFT_S7_RELAX_INDIRECT
                        if (!has_indirect_call) {
                            has_indirect_call = true;
                            first_indirect_ea = in.ea;
                        }
#else
                        self_ok = false;
                        why = StructReason::IndirectCall;
                        why_ea = in.ea;
                        break;
#endif
                    }
                    if (!self_ok) break;
                    // 写返回地址那一格（op0 是内存目的操作数；`xchg` 的 op1 也算）
                    if (writesOp0Memory(in.op) && in.op0().kind == OpKind::Mem &&
                        isReturnSlotForm(in.op0().mem)) {
                        self_ok = false;
                        why = StructReason::ReturnSlotWrite;
                        why_ea = in.ea;
                        break;
                    }
                    if (in.op == Op::Xchg && in.op1().kind == OpKind::Mem &&
                        isReturnSlotForm(in.op1().mem)) {
                        self_ok = false;
                        why = StructReason::ReturnSlotWrite;
                        why_ea = in.ea;
                        break;
                    }
                }
                if (!self_ok) break;
            }

            // ---- ②-b esp / ebp 数据流（CFG；块按 `genBlockEdges` 连边）----
            if (self_ok) {
                std::map<std::uint32_t, EspState> state;
                std::vector<std::uint32_t> work;
                const auto root_it = c.blocks.find(c.root);
                if (root_it == c.blocks.end()) {
                    // 根没有块（不该发生：`claim(root)` 成功才成单元）⇒ 保守降级
                    self_ok = false;
                    why = StructReason::DynamicReturn;
                    why_ea = c.root;
                } else {
                    state[c.root] = EspState{0, kUnknown, 0};
                    work.push_back(c.root);
                }
                while (self_ok && !work.empty()) {
                    const std::uint32_t ea = work.back();
                    work.pop_back();
                    const auto bit = c.blocks.find(ea);
                    if (bit == c.blocks.end()) continue;
                    EspState s = state[ea];
                    bool block_ok = true;
                    // 顺序执行块内指令；遇到 `call` 时把它的栈清理并进状态（D54 §1 的方法学）。
                    for (const Insn& in : bit->second.insns) {
                        if (in.op == Op::Call) {
                            if (in.op0().kind == OpKind::Imm) {
                                const std::uint32_t target = genBranchTarget(in);
                                // shim 桩：清理由宿主 shim 做，静态看不见 ⇒ 0（帧恢复兜底）
                                if (!(target >= shim_begin && target < shim_end)) {
                                    const auto oi = entry_owner.find(target);
                                    if (oi == entry_owner.end()) {
                                        self_ok = false;
                                        why = StructReason::UnknownCallee;
                                        why_ea = in.ea;
                                        block_ok = false;
                                        break;
                                    }
                                    cs.insert(oi->second);
                                    const auto cl = ret_cleanup.find(oi->second);
                                    const std::int32_t cleanup =
                                        cl != ret_cleanup.end() ? cl->second : 0;
#if LIFT_S7_RUNTIME_GUARD
                                    // ★ X：callee 带 `ret_esp_unknown` ⇒ 这个站点的继续态**必须**
                                    //   由运行期守卫钉住；推不出 C_expected 就把继续态打成未知，
                                    //   并让发射器在该站点回退成今天的 `ret i32 <target>`。
                                    if (unknown_rets.count(oi->second) != 0) {
                                        const auto ui = unit_ret.find(oi->second);
                                        const bool callee_multi =
                                            ui != unit_ret.end() && ui->second.multi;
                                        std::int32_t cand = 0;
                                        if (s.esp == kUnknown) {
                                            ++guard_skip_noesp;
                                            s.esp = kUnknown;
                                        } else if (!expectedEspAfterCall(
                                                       c, in.ea + in.length, s.args, callee_multi,
                                                       cleanup, &cand)) {
                                            ++guard_skip_noderive;
                                            s.esp = kUnknown;
                                        } else {
                                            guard_sites[in.ea] = cand;
                                            s.esp = espAdd(s.esp, cand);
                                        }
                                        s.args = 0;
                                        continue;
                                    }
#endif
                                    s.esp = espAdd(s.esp, cleanup);
                                }
                                // shim 桩 / 静态 call：实参区已被 callee（或 shim）弹掉 ⇒ 基准重置。
                                s.args = 0;
#if LIFT_S7_RELAX_INDIRECT
                            } else {
                                // ★ D4：间接 `call` 的**栈清理**（callee 的 `ret imm16`）运行期才知道
                                //   ⇒ 静态上**不假设任何字节数**，把 esp 标成未知；之后必须由函数自己
                                //   用**可跟踪的帧基准**重建 esp（`mov esp,ebp` / `leave`；ebp 从入口起
                                //   可跟踪）⇒ 只有那时 `ret` 的 "esp == 0" 判据才成立。
                                //   ⛔ 不许写 `s.esp += 0`：那等于假设 cdecl，是**不能证**的东西。
                                //   ⛔ 也不许"按 callee 的 ret_cleanup 建模"：间接 callee 是谁运行期才知道。
                                //
                                // ★ S7-IAT（REQ-01M86NMT0YJ9V78XS2DZZV364Q）：上面两条说的都是"运行期
                                //   才知道"。`call *<IAT 槽>` 是一个**例外**：槽里是宿主 shim，它的清理
                                //   字节由 `ShimDef::conv/argc` 决定 —— 生成期就能从同一份注册表得到
                                //   （`iatOf()` 只认纯绝对地址；⛔ 不看助记符 / 不看 `.lst`）。
                                //   仍然未知的：寄存器 / 基址 / 段前缀目标、表里没有的绝对地址、
                                //   `modelled == false`（未实现导入 ⇒ 执行即 trap；会 take_control 的
                                //   shim ⇒ 自己安排 esp/eip）。⇒ 那条路保持 kUnknown，⛔ 不许兜底成 0。
#if LIFT_S7_IAT
                                const IatRow* row =
                                    (iat != nullptr) ? iatOf(in.op0(), *iat) : nullptr;
                                if (row != nullptr && row->modelled) {
                                    // 与静态 `call` 同一条记账（见上面的 `ret_cleanup`）：模型记的是
                                    // "callee 在返回地址之外多弹了多少字节"（= `ShimCall::stdcall_bytes`）。
                                    s.esp = espAdd(s.esp, static_cast<std::int32_t>(row->cleanup));
                                } else {
                                    (void)first_indirect_ea;
                                    s.esp = kUnknown;
                                }
#else
                                (void)first_indirect_ea;
                                s.esp = kUnknown;
#if LIFT_S7_RUNTIME_GUARD
                                // ★ X 的读数（⛔ 不进判据）：间接站点**无法**守卫 —— callee 根
                                //   运行期才知道，`ret_esp_unknown` 查不到。
                                ++guard_skip_indirect;
#endif
#endif
                                s.args = 0;
                            }
#else
                            }
#endif
                            continue;
                        }
                        if (in.op == Op::Ret) {
#if LIFT_S7_RUNTIME_GUARD
                            if (s.esp == kUnknown) {
                                // ★ X：**允许**。语义由"每一个宿主 call 到本单元的站点"上的
                                //   运行期 ESP 守卫兜住（`ret_esp_unknown` + `guarded_call_sites`）。
                                //   ⛔ 不要再加"必须帧恢复"之类的前提：那会把这条放宽变成死码。
                                ret_unknown = true;
                                continue;
                            }
#endif
                            if (s.esp == kUnknown || s.esp != 0) {
                                self_ok = false;
#if LIFT_S7_RELAX_INDIRECT
                                // ★ 归因（只影响报告）：带间接 `call` 的单元里 esp 未知 ⇒ 首因就是那条
                                //   间接 `call`（它与"动态返回"在读数上分开，才能看出放宽命中了多少）。
                                why = (has_indirect_call && s.esp == kUnknown)
                                          ? StructReason::IndirectCall
                                          : StructReason::DynamicReturn;
#else
                                why = StructReason::DynamicReturn;
#endif
                                why_ea = in.ea;
                                block_ok = false;
                                break;
                            }
                            continue;
                        }
                        if (!transferEsp(in, &s, &why)) {
                            self_ok = false;
                            why_ea = in.ea;
                            block_ok = false;
                            break;
                        }
                    }
                    if (!self_ok || !block_ok) break;
                    // 后继：块图的静态边（`genBlockEdges` = 分区与发射共用的唯一判据）。
                    std::vector<std::uint32_t> succ;
                    if (!bit->second.terminated) {
                        const Insn& last = bit->second.insns.back();
                        succ.push_back(last.ea + last.length);
                    } else {
                        for (const GenEdge& e : genBlockEdges(bit->second)) {
                            if (e.dynamic) continue;
                            succ.push_back(e.ea);
                        }
                    }
                    for (const std::uint32_t t : succ) {
                        if (c.blocks.count(t) == 0) continue;  // 入口 / dropped：跨单元（ret i32 / 尾巴调用）
                        const auto si = state.find(t);
                        if (si == state.end()) {
                            state[t] = s;
                            work.push_back(t);
                        } else {
                            // 合并：不一致 ⇒ UNKNOWN（不做路径特判）
                            const std::int32_t esp = (si->second.esp != kUnknown && si->second.esp == s.esp)
                                                         ? s.esp
                                                         : kUnknown;
                            const std::int32_t ebp = (si->second.ebp != kUnknown && si->second.ebp == s.ebp)
                                                         ? s.ebp
                                                         : kUnknown;
                            // ★ X：实参区也按同一条合并规则（不一致 ⇒ 证不出 ⇒ -1）。
                            const std::int32_t args =
                                (si->second.args >= 0 && si->second.args == s.args) ? s.args : -1;
                            if (esp != si->second.esp || ebp != si->second.ebp ||
                                args != si->second.args) {
                                si->second.esp = esp;
                                si->second.ebp = ebp;
                                si->second.args = args;
                                work.push_back(t);
                            }
                        }
                    }
                }
            }

            callees[c.root] = std::move(cs);
            if (ret_unknown) unknown_new.insert(c.root);
            if (self_ok) {
                // 读数在收敛之后统一算（见下面 ③ 之前的 `st.*` 汇总）。
            } else {
                self_reason[c.root] = why;
                out.reason_ea[c.root] = why_ea;
            }
        }
    };

#if LIFT_S7_RUNTIME_GUARD
    // U 的单调不动点（最多 64 轮；不收敛 = 生成期硬错，⛔ 不许静默发出没有守卫的宿主 call）。
    for (std::uint64_t round = 1;; ++round) {
        runSelfPass(guard_roots);
        bool grown = false;
        for (const std::uint32_t r : unknown_new)
            if (guard_roots.insert(r).second) grown = true;
        st.guard_fixpoint_rounds = round;
        if (!grown) break;
        if (round >= 64) {
            std::fprintf(stderr,
                         "lift-gen: [S7 guard] `ret_esp_unknown` fixpoint did not converge in 64 rounds"
                         " (internal inconsistency; refusing to emit unguarded host calls)\n");
            std::exit(1);
        }
    }
    out.ret_esp_unknown = guard_roots;
    out.guarded_call_sites = guard_sites;
    st.guard_ret_unknown = guard_roots.size();
    st.guard_sites = guard_sites.size();
    st.guard_sites_skipped_noesp = guard_skip_noesp;
    st.guard_sites_skipped_noderive = guard_skip_noderive;
    st.guard_sites_skipped_indirect = guard_skip_indirect;
#else
    runSelfPass({});
#endif

    // ---- ②-b′ 8 GPR must 格（A：`mov r32,[纯绝对槽]` → `call r` 的站点事实）----
    //   与 ②-b **同一套 CFG / 同一套 worklist 形态**（`genBlockEdges` 是唯一判据）：
    //   · 入口块的 IN = 全 `kMustUndef`（**不**参与 meet：调用方可以带任意寄存器进来）；
    //   · 其余块的 IN = 已算出的前驱 OUT 的交；**未定义 / 不可达的前驱不参与 meet**。
    //     ⛔ 不要初始化成空集再求交：那会在回边上收敛到"永远没有事实"（实测 319 → 263，
    //       丢的正是循环携带的忙等形态）。
    //   · 终止性：格子高度有限（8×槽数）、meet 只减 ⇒ 单调 + worklist 必收敛（实测 2.5 s Python）。
    //   · 站点事实按**不动点的 IN** 记（与参照实现同口径）。
    //   ★ 这一段**不**挂 `self_ok` / `structured`：事实表只回答"寄存器里装的是哪个槽"，
    //     热点 `0x412496` 所在单元即使 S7 降级也必须能记到（判据 = must 格本身）。
    //   ★ X：与 `ret_esp_unknown` 的不动点**无关**（它不读 esp），⇒ 收敛之后只跑一次。
    for (const GenComponent& c : comps) {
        {
            std::map<std::uint32_t, std::vector<std::uint32_t>> mg_succ;
            std::map<std::uint32_t, std::vector<std::uint32_t>> mg_pred;
            for (const auto& kv : c.blocks) {
                std::vector<std::uint32_t> succ;
                const GenBlock& b = kv.second;
                if (b.insns.empty()) {
                    // 空块：没有可发射的边（保守：不给后继事实）
                } else if (!b.terminated) {
                    const Insn& last = b.insns.back();
                    succ.push_back(last.ea + last.length);
                } else {
                    for (const GenEdge& e : genBlockEdges(b)) {
                        if (e.dynamic) continue;
                        succ.push_back(e.ea);
                    }
                }
                for (const std::uint32_t t : succ) {
                    if (c.blocks.count(t) == 0) continue;  // 单元外（入口 / dropped / shim）
                    mg_pred[t].push_back(kv.first);
                    mg_succ[kv.first].push_back(t);
                }
            }
            std::map<std::uint32_t, MustGrid> mg_in;
            std::map<std::uint32_t, MustGrid> mg_out;
            std::vector<std::uint32_t> work;
            std::set<std::uint32_t> queued;
            work.push_back(c.root);
            queued.insert(c.root);
            while (!work.empty()) {
                const std::uint32_t ea = work.back();
                work.pop_back();
                queued.erase(ea);
                const auto bit = c.blocks.find(ea);
                if (bit == c.blocks.end()) continue;
                MustGrid inb;
                if (ea != c.root) {
                    bool have = false;
                    const auto pit = mg_pred.find(ea);
                    if (pit != mg_pred.end()) {
                        for (const std::uint32_t p : pit->second) {
                            const auto oi = mg_out.find(p);
                            if (oi == mg_out.end()) continue;  // ★ 未定义前驱不参与 meet
                            if (!have) {
                                inb = oi->second;
                                have = true;
                            } else {
                                for (int r = 0; r < 8; ++r)
                                    if (inb.slot[r] != oi->second.slot[r]) inb.slot[r] = kMustUndef;
                            }
                        }
                    }
                    if (!have) continue;  // 不可达 / 前驱都还没算 ⇒ 不给事实
                }
                mg_in[ea] = inb;
                MustGrid outg = inb;
                for (const Insn& in : bit->second.insns) mustApply(in, &outg);
                const auto oi = mg_out.find(ea);
                if (oi == mg_out.end() || !mustSame(oi->second, outg)) {
                    mg_out[ea] = outg;
                    const auto sit = mg_succ.find(ea);
                    if (sit != mg_succ.end()) {
                        for (const std::uint32_t t : sit->second)
                            if (queued.insert(t).second) work.push_back(t);
                    }
                }
            }
            for (const auto& kv : c.blocks) {
                const auto ii = mg_in.find(kv.first);
                if (ii == mg_in.end()) continue;  // 不可达块没有事实
                MustGrid g = ii->second;
                for (const Insn& in : kv.second.insns) {
                    if (in.op == Op::Call && in.op0().kind == OpKind::Reg &&
                        isGpr32(in.op0().reg)) {
                        const std::uint32_t slot = g.slot[regSpec(in.op0().reg).index];
                        if (slot != kMustUndef) out.import_call_sites.emplace(in.ea, slot);
                    }
                    mustApply(in, &g);
                }
            }
        }
    }

    // ---- ②-c 读数：自身分析的汇总（收敛后算一次；OFF 档数值与今天相同）----
    st.functions = comps.size();
    st.downgraded_self = self_reason.size();
    st.self_ok = comps.size() - st.downgraded_self;
    for (const auto& kv : self_reason) {
        switch (kv.second) {
            case StructReason::VarStack: ++st.reason_varstack; break;
            case StructReason::ReturnSlotWrite: ++st.reason_return_slot; break;
            case StructReason::IndirectCall: ++st.reason_indirect_call; break;
            case StructReason::DynamicReturn: ++st.reason_dynamic_ret; break;
            case StructReason::UnknownCallee: ++st.reason_unknown_callee; break;
            default: break;
        }
    }

    // ---- ②-d 站点读数（判据不需要，但覆盖率要按**发射形状**给出；只数一次，⛔ 不放在数据流里）----
    for (const GenComponent& c : comps) {
        for (const auto& kv : c.blocks) {
            for (const Insn& in : kv.second.insns) {
                if (in.op == Op::Ret) {
                    ++st.ret_sites;
                    continue;
                }
                if (in.op == Op::Call) {
                    ++st.call_sites;
                    if (in.op0().kind == OpKind::Imm) ++st.call_sites_static;
                    else ++st.call_sites_indirect;
                    continue;
                }
                if (in.op == Op::Jmp) {
                    ++st.jmp_sites;
                    if (in.op0().kind == OpKind::Imm) ++st.jmp_sites_static;
                    else ++st.jmp_sites_indirect;
                }
            }
        }
    }

    // ---- ③ 传递闭包（fixpoint）：自身通过 && 所有 callee 都可结构化 ----
    std::set<std::uint32_t> structured;
    for (const GenComponent& c : comps) {
        if (self_reason.count(c.root) == 0) structured.insert(c.root);
    }
    for (;;) {
        bool changed = false;
        for (const std::uint32_t root : std::vector<std::uint32_t>(structured.begin(), structured.end())) {
            const auto it = callees.find(root);
            if (it == callees.end()) continue;
            for (const std::uint32_t callee : it->second) {
                if (structured.count(callee) != 0) continue;
                structured.erase(root);
                out.reason[root] = StructReason::CalleeCascade;
                out.contagious_from[root] = callee;
                changed = true;
                break;
            }
        }
        if (!changed) break;
    }
    // 首因优先：自身不过的原因保留（传染只在"自身过"的根上记）
    for (const auto& kv : self_reason) out.reason[kv.first] = kv.second;
    st.structured = structured.size();
    st.downgraded_callee = comps.size() - st.structured - st.downgraded_self;
    out.structured = std::move(structured);

    // ---- ④ 站点账（按发射形状）----
    //   ret：在可结构化单元里 ⇒ 宿主 ret；否则 ⇒ 回派发器。
    //   call：可结构化 caller + 静态目标 + 目标可结构化 ⇒ 宿主 call；间接 ⇒ lift_dyn；
    //         shim 桩 ⇒ ret i32；其余 ⇒ ret i32。
    //   jmp：跨单元 + 目标可结构化 ⇒ 尾巴调用；间接 ⇒ lift_dyn；其余 ⇒ ret i32。
    for (const GenComponent& c : comps) {
        const bool is_struct = out.structured.count(c.root) != 0;
        for (const auto& kv : c.blocks) {
            for (const Insn& in : kv.second.insns) {
                if (in.op == Op::Ret) {
                    if (is_struct) ++st.ret_sites_structured;
                    continue;
                }
                if (in.op == Op::Call) {
                    if (in.op0().kind != OpKind::Imm) {
                        ++st.call_sites_lift_dyn;
                        continue;
                    }
                    const std::uint32_t target = genBranchTarget(in);
                    if (target >= shim_begin && target < shim_end) {
                        ++st.call_sites_shim;
                        continue;
                    }
                    const auto oi = entry_owner.find(target);
                    if (is_struct && oi != entry_owner.end() &&
                        out.structured.count(oi->second) != 0) {
                        ++st.call_sites_host;
                    } else {
                        ++st.call_sites_dispatch;
                    }
                    continue;
                }
                if (in.op == Op::Jmp) {
                    if (in.op0().kind != OpKind::Imm) {
                        ++st.jmp_sites_lift_dyn;
                        continue;
                    }
                    const std::uint32_t target = genBranchTarget(in);
                    if (c.blocks.count(target) != 0) continue;  // 单元内 ⇒ br（不算跨函数）
                    const auto oi = entry_owner.find(target);
                    if (oi != entry_owner.end() && out.structured.count(oi->second) != 0)
                        ++st.jmp_sites_tail;
                    else
                        ++st.jmp_sites_dispatch;
                }
            }
        }
    }
    // 降级清单由调用方（`lift-gen`）按 `reason` / `reason_ea` / `contagious_from` 打印（确定性顺序）。
    return out;
}

}  // namespace aot
}  // namespace lift
