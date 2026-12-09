// emulator-lift · guest 寄存器 / 有效地址 的公共实现
//
// ★ 8 位高半（AH/CH/DH/BH）与 16 位的**合并规则**只在这里写一次：
//   写 AL 保留高 24 位，写 AH 只改 bits 8..15，写 AX 保留高 16 位。
//   ⛔ 语义层（exec_*.cpp）不要自己拼字节 —— 那样六条路径会各错一次。
// ★ 有效地址 = base + index*scale + disp（`fs:` / `gs:` 前缀加的是 fs_base / gs_base，
//   ⛔ 不是宿主段寄存器：guest 的 fs 指向 guest TEB）。
// ★ 2026-12-10（P0 产品面清理）：`readMem/writeMem/readOp/writeOp/readOpS32/readMemS32/
//   push32/pop32/pushFlags/popFlags` 与 `noteGuestWrite` 的 SMC 记账已删 —— 它们只服务解释器
//   语义层（批次 4A 已退役）。本文件只剩 `readReg` / `writeReg` / `eaOf` 三条产品原语。
#include "core/x86.h"

#include <cstdio>
#include <cstring>

namespace lift {

void X87State::reset() {
    std::memset(regs, 0, sizeof(regs));
    control = 0x037Fu;
    status = 0;
    top = 0;
    tag = 0xFFFFu;
}

std::uint32_t X86::readReg(Reg reg) const {
    const RegSpec spec = regSpec(reg);
    switch (spec.cls) {
        case RegClass::Gpr32: return r[spec.index];
        case RegClass::Gpr16: return r[spec.index] & 0xFFFFu;
        case RegClass::Gpr8: return (r[spec.index] >> (8 * spec.byte_off)) & 0xFFu;
        case RegClass::Seg: return seg[spec.index];
        case RegClass::X87: {
            // 只有 fstsw / fxch 之类会读 x87 寄存器的"整数值"；这里返回槽位**低 4 字节的原始位**
            // （D49 之后槽里是 `double`；真正需要浮点值的语义在 exec_fpu.cpp 里走 fpu_bridge）。
            const double d = fpu.regs[fpu.phys(spec.index)];
            std::uint32_t v = 0;
            std::memcpy(&v, &d, 4);
            return v;
        }
        case RegClass::None:
        default: return 0;
    }
}

void X86::writeReg(Reg reg, std::uint32_t value) {
    const RegSpec spec = regSpec(reg);
    switch (spec.cls) {
        case RegClass::Gpr32: r[spec.index] = value; break;
        case RegClass::Gpr16: r[spec.index] = (r[spec.index] & 0xFFFF0000u) | (value & 0xFFFFu); break;
        case RegClass::Gpr8: {
            const unsigned shift = 8u * spec.byte_off;
            r[spec.index] = (r[spec.index] & ~(0xFFu << shift)) | ((value & 0xFFu) << shift);
            break;
        }
        case RegClass::Seg: seg[spec.index] = static_cast<std::uint16_t>(value & 0xFFFFu); break;
        case RegClass::X87: {
            // 只覆盖槽位**低 32 位**（D49 之后槽里是 `double`；调用方要用浮点值时走 fpu_bridge）
            double d = fpu.regs[fpu.phys(spec.index)];
            std::memcpy(&d, &value, 4);
            fpu.regs[fpu.phys(spec.index)] = d;
            break;
        }
        case RegClass::None:
        default: break;
    }
}

std::uint32_t X86::eaOf(const MemOperand& m) const {
    std::uint32_t ea = m.disp;
    if (m.base != Reg::None) ea += r[regSpec(m.base).index];
    if (m.index != Reg::None) ea += r[regSpec(m.index).index] * static_cast<std::uint32_t>(m.scale);
    if (m.seg_fs && fs_base) ea += fs_base;
    if (m.seg_gs && gs_base) ea += gs_base;
    return ea;
}

}  // namespace lift
