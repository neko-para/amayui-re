// Small scope-neutral helpers shared by the unified analysis/generation path.
// They describe decoding values, GPR names and the u32 wrapping arithmetic
// spelling; none of them selects a function shape, ABI, EA or byte pattern.
#pragma once

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "age/contracts/types.h"
#include "analysis/ir.h"
#include "core/text_util.h"

namespace age::engine::codegen::detail {

inline constexpr std::size_t kGprCount = 8;

inline std::string format_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x",
                  static_cast<unsigned>(ea));
    return buffer;
}

inline std::string format_ea_upper(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(ea));
    return buffer;
}

inline std::string format_ea_bare(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08X",
                  static_cast<unsigned>(ea));
    return buffer;
}

inline std::string format_ea_list(std::span<const guest_ea> eas) {
    if (eas.empty()) {
        return "-";
    }
    std::string out;
    for (std::size_t i = 0; i < eas.size(); ++i) {
        if (i != 0) {
            out.push_back(',');
        }
        out += format_ea_upper(eas[i]);
    }
    return out;
}

inline bool parse_ea_list(std::string_view text, std::vector<guest_ea>& out) {
    out.clear();
    if (text.empty() || text == "-") {
        return true;
    }
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t comma = text.find(',', pos);
        const std::string_view item =
            (comma == std::string_view::npos) ? text.substr(pos)
                                              : text.substr(pos, comma - pos);
        u32 ea = 0;
        if (!util::parse_hex_u32(item, ea)) {
            return false;
        }
        out.push_back(ea);
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return true;
}

inline u8 gpr_bit(u8 index) noexcept {
    return static_cast<u8>(1u << (index & 7u));
}

inline u32 width_mask(u8 bits) noexcept {
    if (bits == 32) return 0xFFFFFFFFu;
    if (bits == 0 || bits >= 32) return 0u;
    return (1u << bits) - 1u;
}

inline bool is_save_reg(u8 index) noexcept {
    return index == 3 || index == 5 || index == 6 || index == 7;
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

inline const char* gpr32_name_lower(u8 index) {
    static constexpr const char* kNames[kGprCount] = {
        "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    };
    return index < kGprCount ? kNames[index] : "";
}

// Returns lowercase name for value GPRs ("eax","ecx","edx","ebx","esi","edi"),
// and "" for frame registers (esp=4, ebp=5) or out-of-range (>= 8).
inline const char* value_gpr32_name(u8 index) {
    static constexpr const char* kNames[kGprCount] = {
        "eax", "ecx", "edx", "ebx", "", "", "esi", "edi",
    };
    return index < kGprCount ? kNames[index] : "";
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

inline bool is_value_gpr_index(u8 index) noexcept {
    return index < kGprCount && !is_frame_gpr(index);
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
