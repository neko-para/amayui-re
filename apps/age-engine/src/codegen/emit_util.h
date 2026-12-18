// Small scope-neutral helpers shared by the legacy generators and the
// straight-line emitter (P4a). They describe decoding values, GPR names and
// the u32 wrapping arithmetic spelling; none of them selects a function shape,
// ABI, EA or byte pattern.
#pragma once

#include <cstddef>
#include <cstdio>
#include <string>

#include "age/contracts/types.h"
#include "codegen/ir.h"

namespace age::engine::codegen::detail {

inline constexpr std::size_t kGprCount = 8;

inline std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x",
                  static_cast<unsigned>(ea));
    return buffer;
}

inline std::string format_u32_literal(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08xu",
                  static_cast<unsigned>(value));
    return buffer;
}

inline const char* gpr32_name(u8 index) {
    static constexpr const char* kNames[kGprCount] = {
        "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI",
    };
    return index < kGprCount ? kNames[index] : "?";
}

inline bool is_leaf_writable_gpr(u8 index) {
    return index == static_cast<u8>(Gpr32::Eax) ||
           index == static_cast<u8>(Gpr32::Ecx) ||
           index == static_cast<u8>(Gpr32::Edx);
}

inline bool is_frame_gpr(u8 index) {
    return index == static_cast<u8>(Gpr32::Esp) ||
           index == static_cast<u8>(Gpr32::Ebp);
}

inline bool is_value_gpr32(const Operand& operand, u8* index) {
    if (operand.kind != OperandKind::Reg ||
        operand.reg.cls != RegClass::Gpr32 || operand.reg.index >= kGprCount) {
        return false;
    }
    if (is_frame_gpr(operand.reg.index)) {
        return false;
    }
    if (index != nullptr) {
        *index = operand.reg.index;
    }
    return true;
}

// xor r,r and sub r,r with the same non-ESP/EBP 32-bit GPR are zeroing
// idioms (design 02 §2.4.3; same predicate as abi_facts' is_zeroing_idiom).
// They read neither operand and define the destination as zero. Different
// registers (xor eax,ecx) and immediate forms remain read-modify-write.
inline bool is_zeroing_idiom(const DecodedInsn& insn, const Operand& dst,
                             const Operand& src) {
    if (insn.op != Op::Xor && insn.op != Op::Sub) {
        return false;
    }
    if (src.kind != OperandKind::Reg) {
        return false;
    }
    u8 dst_index = 0;
    u8 src_index = 0;
    if (!is_value_gpr32(dst, &dst_index) ||
        !is_value_gpr32(src, &src_index)) {
        return false;
    }
    return dst_index == src_index;
}

}  // namespace age::engine::codegen::detail
