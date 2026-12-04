// emulator-lift · 解释器调度器（`execInsn`）
//
// ★ S1a：本文件原先还是"标志位公共部分 + 响亮失败诊断 + 操作码分类"的 hub；那三块已拆到
//   `core/`（`semantics.cpp` / `diag.cpp` / `op_class.cpp`），因为构建期工具与产品都要用它们，
//   而 `execInsn` **只属于解释器**（`lift-interp`）。⛔ 不要把 helper 再搬回来 ——
//   那会把整个解释器调度器拖进产品 / `lift-gen` 的闭包（架构 §2）。
// ★ 返回值：`false` = **停止执行**（已经打印了诊断）。控制流指令**不算**停止 ——
//   它们只改 `eip` 并让 dispatcher 重新取块（README §2.2）。
#include "runtime/exec.h"

#include "runtime/x86.h"

namespace lift {

bool execInsn(X86& cpu, const Insn& in) {
    if (in.op == Op::Invalid) return unimplemented(cpu, in, "解码得到 Invalid");
    if (in.op == Op::Other) return unimplemented(cpu, in, "助记符认识但 M1a 没有实现这条语义");
    if (opIsControl(in.op)) return execControl(cpu, in);
    switch (in.op) {
        case Op::Movs:
        case Op::Stos:
        case Op::Lods:
        case Op::Scas:
        case Op::Cmps:
            return execString(cpu, in);
        default:
            break;
    }
    if (opIsX87(in.op)) return execFpu(cpu, in);
    if (in.op == Op::Packed) return execPacked(cpu, in);
    // ★ SSE 浮点 / 128 位搬移是**独立一族**（`Op::Sse`），⛔ 不塞进 `Op::Packed` 的整数 lane 语义。
    if (in.op == Op::Sse) return execSse(cpu, in);
    return execInteger(cpu, in);
}

}  // namespace lift
