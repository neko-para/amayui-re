// emulator-lift · 操作码分类（S1a：从 `runtime/exec.cpp` 拆出的 `op_class` TU）
//
// ★ 为什么单独一份 TU：`opIsControl` / `opIsX87` / `opImplemented` / `opName` 同时被
//   **构建期**（`lift_gen*` / `closure_build.cpp`）、`decode.cpp` 与产品使用；它们原先住在
//   `exec.cpp`（那个 TU 是 hub：include `corpus/lst_index.h` / `host_services.h`，还定义
//   `unimplemented` / `dumpAtEa`）⇒ 构建期会为了一个纯函数把整个 exec hub 拖进闭包。
//   ⇒ 拆到 `core/op_class.cpp`，`exec.cpp` 只剩解释器调度器（`lift-interp` —— 那套档位已于
//     P0b 批次 4（2026-12-10）整体删除）。
// ★ 纯函数、零依赖（只认 `Op` 枚举）。
#include "core/op_class.h"

namespace lift {

bool opIsControl(Op op) {
    switch (op) {
        case Op::Jmp:
        case Op::Jcc:
        case Op::Call:
        case Op::Ret:
        case Op::Hlt:
        case Op::Int3:
        case Op::Int:
            return true;
        default:
            return false;
    }
}

bool opIsX87(Op op) { return op >= Op::Fld && op <= Op::F2xm1; }

bool opImplemented(Op op) {
    switch (op) {
        case Op::Invalid:
        case Op::Other:
            return false;
        default:
            return true;
    }
}

const char* opName(Op op) {
    switch (op) {
#define LIFT_OP_CASE(x) case Op::x: return #x;
        LIFT_OP_CASE(Invalid)
        LIFT_OP_CASE(Mov) LIFT_OP_CASE(Movzx) LIFT_OP_CASE(Movsx) LIFT_OP_CASE(Lea) LIFT_OP_CASE(Xchg)
        LIFT_OP_CASE(Push) LIFT_OP_CASE(Pop) LIFT_OP_CASE(Pushad) LIFT_OP_CASE(Popad) LIFT_OP_CASE(Pushfd)
        LIFT_OP_CASE(Popfd) LIFT_OP_CASE(Xadd) LIFT_OP_CASE(Cmpxchg)
        LIFT_OP_CASE(Add) LIFT_OP_CASE(Or) LIFT_OP_CASE(And) LIFT_OP_CASE(Sub) LIFT_OP_CASE(Xor)
        LIFT_OP_CASE(Cmp) LIFT_OP_CASE(Test) LIFT_OP_CASE(Inc) LIFT_OP_CASE(Dec) LIFT_OP_CASE(Neg)
        LIFT_OP_CASE(Not) LIFT_OP_CASE(Adc) LIFT_OP_CASE(Sbb)
        LIFT_OP_CASE(Shl) LIFT_OP_CASE(Shr) LIFT_OP_CASE(Sar) LIFT_OP_CASE(Rol) LIFT_OP_CASE(Ror)
        LIFT_OP_CASE(Rcl) LIFT_OP_CASE(Rcr) LIFT_OP_CASE(Shld) LIFT_OP_CASE(Shrd)
        LIFT_OP_CASE(Mul) LIFT_OP_CASE(Imul) LIFT_OP_CASE(Div) LIFT_OP_CASE(Idiv) LIFT_OP_CASE(Cdq)
        LIFT_OP_CASE(Cwd) LIFT_OP_CASE(Cwde) LIFT_OP_CASE(Cbw) LIFT_OP_CASE(Bswap)
        LIFT_OP_CASE(Bt) LIFT_OP_CASE(Bts) LIFT_OP_CASE(Btr) LIFT_OP_CASE(Btc) LIFT_OP_CASE(Bsf)
        LIFT_OP_CASE(Bsr)
        LIFT_OP_CASE(Jmp) LIFT_OP_CASE(Jcc) LIFT_OP_CASE(Call) LIFT_OP_CASE(Ret) LIFT_OP_CASE(Leave)
        LIFT_OP_CASE(Nop) LIFT_OP_CASE(Hlt) LIFT_OP_CASE(Int3) LIFT_OP_CASE(Int) LIFT_OP_CASE(Setcc)
        LIFT_OP_CASE(Cmovcc) LIFT_OP_CASE(Cpuid) LIFT_OP_CASE(Sahf) LIFT_OP_CASE(Lahf) LIFT_OP_CASE(Pause)
        LIFT_OP_CASE(Movs) LIFT_OP_CASE(Stos) LIFT_OP_CASE(Lods) LIFT_OP_CASE(Scas) LIFT_OP_CASE(Cmps)
        LIFT_OP_CASE(Fld) LIFT_OP_CASE(Fst) LIFT_OP_CASE(Fstp) LIFT_OP_CASE(Fild) LIFT_OP_CASE(Fist)
        LIFT_OP_CASE(Fistp) LIFT_OP_CASE(Fisttp) LIFT_OP_CASE(Fadd) LIFT_OP_CASE(Fsub) LIFT_OP_CASE(Fsubr)
        LIFT_OP_CASE(Fmul) LIFT_OP_CASE(Fdiv) LIFT_OP_CASE(Fdivr) LIFT_OP_CASE(Faddp) LIFT_OP_CASE(Fsubp)
        LIFT_OP_CASE(Fsubrp) LIFT_OP_CASE(Fmulp) LIFT_OP_CASE(Fdivp) LIFT_OP_CASE(Fdivrp) LIFT_OP_CASE(Fiadd)
        LIFT_OP_CASE(Fisub) LIFT_OP_CASE(Fisubr) LIFT_OP_CASE(Fimul) LIFT_OP_CASE(Fidiv) LIFT_OP_CASE(Fidivr)
        LIFT_OP_CASE(Fcom) LIFT_OP_CASE(Fcomp) LIFT_OP_CASE(Fcompp) LIFT_OP_CASE(Fucom) LIFT_OP_CASE(Fucomp)
        LIFT_OP_CASE(Fucompp) LIFT_OP_CASE(Fcomi) LIFT_OP_CASE(Fcomip) LIFT_OP_CASE(Fucomi) LIFT_OP_CASE(Fucomip)
        LIFT_OP_CASE(Fcmovb) LIFT_OP_CASE(Fcmove) LIFT_OP_CASE(Fcmovbe) LIFT_OP_CASE(Fcmovu)
        LIFT_OP_CASE(Fcmovnb) LIFT_OP_CASE(Fcmovne) LIFT_OP_CASE(Fcmovnbe) LIFT_OP_CASE(Fcmovnu)
        LIFT_OP_CASE(Fnstsw) LIFT_OP_CASE(Fldcw) LIFT_OP_CASE(Fnstcw) LIFT_OP_CASE(Fldenv)
        LIFT_OP_CASE(Fnstenv) LIFT_OP_CASE(Fsave) LIFT_OP_CASE(Fnsave) LIFT_OP_CASE(Frstor)
        LIFT_OP_CASE(Fxch) LIFT_OP_CASE(Ffree) LIFT_OP_CASE(Fdecstp) LIFT_OP_CASE(Fincstp) LIFT_OP_CASE(Fnop)
        LIFT_OP_CASE(Fld1) LIFT_OP_CASE(Fldz) LIFT_OP_CASE(Fldpi) LIFT_OP_CASE(Fldl2e) LIFT_OP_CASE(Fldl2t)
        LIFT_OP_CASE(Fldlg2) LIFT_OP_CASE(Fldln2) LIFT_OP_CASE(Fchs) LIFT_OP_CASE(Fabs) LIFT_OP_CASE(Fninit)
        LIFT_OP_CASE(Fclex) LIFT_OP_CASE(Fwait) LIFT_OP_CASE(Ftst) LIFT_OP_CASE(Fsqrt) LIFT_OP_CASE(Frndint)
        LIFT_OP_CASE(Fprem) LIFT_OP_CASE(Fprem1) LIFT_OP_CASE(Fscale) LIFT_OP_CASE(Fxam) LIFT_OP_CASE(Fxtract)
        LIFT_OP_CASE(Fsin) LIFT_OP_CASE(Fcos) LIFT_OP_CASE(Fsincos) LIFT_OP_CASE(Fptan) LIFT_OP_CASE(Fpatan)
        LIFT_OP_CASE(Fyl2x) LIFT_OP_CASE(Fyl2xp1) LIFT_OP_CASE(F2xm1)
        LIFT_OP_CASE(Packed)
        LIFT_OP_CASE(Sse)
        LIFT_OP_CASE(Other)
#undef LIFT_OP_CASE
        default: return "?";
    }
}

}  // namespace lift
