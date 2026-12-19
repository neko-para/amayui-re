// Module 03: neutral operand-shape predicates.
//
// Implementations moved verbatim from the legacy classifier in R4a-1
// (identical predicate and boundary checks). This module is the single
// implementation after the legacy probe implementations were removed in
// R4b-1a.
#include "codegen/operand_shape.h"

#include <cstdint>

namespace age::engine::codegen {
namespace {

// General guest memory access shape: [base+disp] with a non-frame
// 32-bit GPR base, no index register, 32-bit address width, a signed 32-bit
// displacement (0 when absent), and the requested element width (32 for
// mov/arithmetic and the general 32-bit store, 8 for the byte-only movzx
// form). The displacement is returned normalized as a u32 so generated code
// does 32-bit wrapping EA arithmetic.
bool v2_memory_read_operand_width(const Operand& operand, u32* out_disp,
                                  u8 element_width_bits) {
    if (operand.kind != OperandKind::Mem ||
        operand.width_bits != element_width_bits) {
        return false;
    }
    const MemOperand& mem = operand.mem;
    if (!mem.has_base || mem.has_index) {
        return false;
    }
    if (mem.base.cls != RegClass::Gpr32 || mem.base.index >= 8) {
        return false;
    }
    if (mem.base.index == static_cast<u8>(Gpr32::Esp) ||
        mem.base.index == static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    if (mem.address_width_bits != 32) {
        return false;
    }
    const std::int64_t disp = mem.has_disp ? mem.disp : 0;
    if (disp < -2147483648LL || disp > 2147483647LL) {
        return false;
    }
    if (out_disp != nullptr) {
        *out_disp = static_cast<u32>(static_cast<std::int32_t>(disp));
    }
    return true;
}

}  // namespace

// Simple-frame memory operand: 32-bit [ebp+disp] read with a
// positive, 4-byte-aligned displacement >= 8 (EBP+4 is the return address and
// EBP+0 is the saved frame pointer), no index register, 32-bit addressing.
bool v2_simple_frame_arg_slot(const Operand& operand, u32* ebp_disp) {
    if (operand.kind != OperandKind::Mem || operand.width_bits != 32) {
        return false;
    }
    const MemOperand& mem = operand.mem;
    if (!mem.has_base || mem.has_index) {
        return false;
    }
    if (mem.base.cls != RegClass::Gpr32 ||
        mem.base.index != static_cast<u8>(Gpr32::Ebp)) {
        return false;
    }
    if (mem.address_width_bits != 32 || !mem.has_disp) {
        return false;
    }
    if (mem.disp < 8 || mem.disp > 0x7FFFFFFF) {
        return false;
    }
    if ((mem.disp % 4) != 0) {
        return false;
    }
    if (ebp_disp != nullptr) {
        *ebp_disp = static_cast<u32>(mem.disp);
    }
    return true;
}

bool v2_memory_read_operand(const Operand& operand, u32* disp) {
    return v2_memory_read_operand_width(operand, disp, 32);
}

bool v2_memory_read8_operand(const Operand& operand, u32* disp) {
    return v2_memory_read_operand_width(operand, disp, 8);
}

bool v2_memory_write_operand(const Operand& operand, u32* disp) {
    return v2_memory_read_operand_width(operand, disp, 32);
}

bool v2_memory_write_source_operand(const Operand& operand) {
    if (operand.kind == OperandKind::Reg) {
        return operand.width_bits == 32 && operand.reg.cls == RegClass::Gpr32 &&
               operand.reg.index < 8 &&
               operand.reg.index != static_cast<u8>(Gpr32::Esp) &&
               operand.reg.index != static_cast<u8>(Gpr32::Ebp);
    }
    if (operand.kind == OperandKind::Imm) {
        return operand.width_bits == 32;
    }
    return false;
}

}  // namespace age::engine::codegen
